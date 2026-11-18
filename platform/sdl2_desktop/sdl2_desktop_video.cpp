/*
Portable ZX-Spectrum emulator.
Copyright (C) 2001-2026 SMT, Dexus, Alone Coder, deathsoft, djdron, scor

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

// =============================================================================
//  platform/sdl2_desktop/sdl2_desktop_video.cpp
//
//  Window + desktop OpenGL context for the "sdl2_desktop" platform. Draws
//  the emulator screen through platform/gl/draw.cpp (DrawGL(), the shared
//  shader-based renderer - gigascreen / scanlines / PAL effects),
//  and renders the Dear ImGui overlay (menu, About window, ...)
//  on top, after the emulator frame, still inside the single call to
//  UpdateScreen() - one thread, one SDL_GL_SwapWindow() per frame.
// =============================================================================

#include "../platform.h"
#include "../gl/gl_version.h"

#ifdef USE_SDL2_DESKTOP

#include <GL/glew.h> // must come before SDL.h/any gl.h-including header, per GLEW's own requirement
#include <SDL.h>
#include <cmath>
#include <memory>
#include <string>
#include <vector>
#include "imgui.h"
#include "imgui_shared.h"
#include "sdl2_desktop_pacing.h"
#include "sdl2_desktop_emulation.h"
#include "sdl2_desktop_fullborder.h"
#include "../../devices/sound/device_sound.h"
#include "../../tools/options.h"
#include "../../tools/point.h"
#include "../../devices/video_snapshot.h"
#include "../../speccy.h"
#include "../../z80/z80.h"

#ifdef _WINAPI
#include <SDL_syswm.h>
#include <shellapi.h> // ExtractIconExA()
#include <cwchar> // wcscmp() - GetStableDisplayIdWindows()
#endif//_WINAPI

namespace xPlatform
{

// Implemented in platform/gl/draw.cpp (USE_GL) - the shared desktop GL
// renderer.
void initGlew();
void initGraphics(int scr_width, int scr_height);
void cleanupGraphics();
bool DrawGL(int vport_x, int vport_y, int vport_width, int vport_height, const VideoSnapshot& snap);
void SetExtendedRaster(const byte* data, int w, int h); // platform/gl/draw.cpp: a bigger picture than the snapshot's, or nullptr

namespace xImGui
{
void Init(SDL_Window* window, SDL_GLContext context);
void Done();
void EndFrame();
}

// sdl2_mouse.cpp declares `extern SDL_Window* window;` and uses it
// directly, so this global pointer always mirrors the current GLWindow's
// window handle — kept in sync by GLWindow::Create() and GLWindow::Destroy().
// When no window exists (before InitVideo or after DoneVideo), this is
// nullptr, matching sdl2_mouse.cpp's null-check expectations.
SDL_Window* window = nullptr;

// RAII wrapper for the SDL_Window + OpenGL context pair. The destructor
// destroys them in the correct order (context before window — see DoneVideo()'s
// comment about capture still being active when SDL_DestroyWindow() runs):
// if InitVideo() returns false partway through, the GLWindow's destructor
// simply never runs (the object was never fully constructed), and no cleanup
// of partially-initialized state can happen.
class GLWindow {
public:
    GLWindow() = default;
    SDL_Window* window = nullptr;

    // graphics_inited tracks whether initGlew()/initGraphics()/xImGui::Init()
    // were reached — i.e. both CreateWindow *and* CreateContext succeeded. If
    // InitVideo() returns false before that point (e.g. no OpenGL 3.3 support),
    // those subsystems were never touched, and calling their Done()/cleanup
    // functions anyway means ImGui_ImplOpenGL3_Shutdown()/ImGui_ImplSDL2_Shutdown()
    // run without a matching Init() (undefined: they read state Init() would have
    // set up), and cleanupGraphics() runs without GLEW's function pointers ever
    // having been loaded (calling through a NULL pointer). Both are real crash
    // paths on any system where context creation fails, not just theoretical.
    bool graphics_inited = false;

    ~GLWindow() {
        Destroy();
    }

    // Owns raw SDL handles: copying would destroy the window and GL context
    // twice. The user-declared destructor already suppresses the implicit
    // move operations, so this object is neither copyable nor movable.
    GLWindow(const GLWindow&) = delete;
    GLWindow& operator=(const GLWindow&) = delete;

    void Destroy() {
        if (!window) return;
        // Release mouse grab/relative-mode before tearing down the window —
        // see DoneVideo()'s comment for why this must happen first.
        SDL_SetWindowGrab(window, SDL_FALSE);
        SDL_SetRelativeMouseMode(SDL_FALSE);

        if (graphics_inited) {
            xImGui::Done();
            cleanupGraphics();
            graphics_inited = false;
        }
        // Destroy context before window — the GL context may still hold
        // references to window-bound resources.
        if (context_) SDL_GL_DeleteContext(context_);
        context_ = nullptr;
        SDL_DestroyWindow(window);
        window = nullptr;
        xPlatform::window = nullptr;  // keep extern alias in sync for sdl2_mouse.cpp
    }

    bool Create(const char* title, int x, int y, int w, int h, Uint32 flags) {
        // If a previous window exists (e.g. re-init after DoneVideo), clean it up first.
        Destroy();
        window = SDL_CreateWindow(title, x, y, w, h, flags);
        if (!window) return false;
        xPlatform::window = window;  // keep extern alias in sync for sdl2_mouse.cpp
        context_ = SDL_GL_CreateContext(window);
        if (!context_) {
            // Window created but no GL context — destructor will clean up the
            // window. Don't set graphics_inited (nothing to undo there).
            return false;
        }
        return true;
    }

    // Non-owning access to the GL context (needed by xImGui::Init and
    // SDL_GL_MakeCurrent). The context is owned and destroyed by this class.
    SDL_GLContext context() const { return context_; }

private:
    SDL_GLContext context_ = nullptr;
};

static GLWindow g_gl_window;

#ifdef _WINAPI
// SDL_GetDisplayName() on Windows comes from EnumDisplayDevices()'s
// DeviceString field - for the overwhelming majority of monitors (anything
// without its own vendor INF driver, which is nearly everything) that
// field is just the generic Plug-and-Play class name, "Generic PnP
// Monitor", for every single display. Fine for telling "a display" from
// "no display", useless for telling *which* one.
//
// The identity Windows itself actually uses (what Settings > Display
// shows, what a monitor-management tool reads) comes from a different,
// Vista+ API instead: QueryDisplayConfig() walks active display *paths*
// (source = a GPU output, target = the monitor wired to it) down to the
// target's own EDID data. SDL doesn't expose a display's GDI device name
// ("\\.\DISPLAY1") to bridge to that path table directly, so this finds it
// independently: locate the HMONITOR at the SDL display's bounds, read its
// GDI device name via GetMonitorInfoW(), then find the QueryDisplayConfig
// path whose *source* reports that same GDI name, and read that path's
// *target* device name - monitorDevicePath there is manufacturer+product+
// connector-instance derived from EDID (e.g.
// "\\?\DISPLAY#SAM0304#5&9a89472&0&UID33554704#{...}"), stable across
// reboots for the same physical monitor on the same port - unlike the
// string SDL_GetDisplayName() gives on this platform.
//
// Any failure along the way (remote desktop session, a forced/virtual
// display with no EDID, an unexpected API error) returns an empty string;
// GetDisplayIdentity() below falls back to SDL_GetDisplayName() when that
// happens rather than recording nothing.
static std::string GetStableDisplayIdWindows(int sdl_display_index)
{
	SDL_Rect bounds;
	if(SDL_GetDisplayBounds(sdl_display_index, &bounds) != 0)
		return std::string();

	RECT rect{ bounds.x, bounds.y, bounds.x + bounds.w, bounds.y + bounds.h };
	HMONITOR hmon = MonitorFromRect(&rect, MONITOR_DEFAULTTONULL);
	if(!hmon)
		return std::string();

	MONITORINFOEXW mi;
	mi.cbSize = sizeof(mi);
	if(!GetMonitorInfoW(hmon, &mi))
		return std::string();

	UINT32 path_count = 0, mode_count = 0;
	if(GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS)
		return std::string();

	std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
	std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
	if(QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(), nullptr) != ERROR_SUCCESS)
		return std::string();

	for(UINT32 i = 0; i < path_count; ++i)
	{
		DISPLAYCONFIG_SOURCE_DEVICE_NAME source_name = {};
		source_name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
		source_name.header.size = sizeof(source_name);
		source_name.header.adapterId = paths[i].sourceInfo.adapterId;
		source_name.header.id = paths[i].sourceInfo.id;
		if(DisplayConfigGetDeviceInfo(&source_name.header) != ERROR_SUCCESS)
			continue;
		if(wcscmp(source_name.viewGdiDeviceName, mi.szDevice) != 0)
			continue;

		DISPLAYCONFIG_TARGET_DEVICE_NAME target_name = {};
		target_name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
		target_name.header.size = sizeof(target_name);
		target_name.header.adapterId = paths[i].targetInfo.adapterId;
		target_name.header.id = paths[i].targetInfo.id;
		// Matched the source but couldn't read the target, or it has no
		// EDID (empty monitorDevicePath) - stop rather than keep scanning
		// into another, wrong path; GetDisplayIdentity() falls back to
		// SDL_GetDisplayName() either way.
		if(DisplayConfigGetDeviceInfo(&target_name.header) != ERROR_SUCCESS)
			break;
		if(target_name.monitorDevicePath[0] == L'\0')
			break;

		// Narrow via WideCharToMultiByte rather than a naive char-by-char
		// cast - this string is US-ASCII by construction (hex IDs and a
		// GUID, per Microsoft's documented format for it), but being
		// explicit here costs nothing and doesn't rely on that never
		// changing.
		int len = WideCharToMultiByte(CP_UTF8, 0, target_name.monitorDevicePath, -1, nullptr, 0, nullptr, nullptr);
		if(len <= 0)
			break;
		std::string result(len - 1, '\0'); // len includes the null terminator
		WideCharToMultiByte(CP_UTF8, 0, target_name.monitorDevicePath, -1, &result[0], len, nullptr, nullptr);
		return result;
	}
	return std::string();
}
#endif//_WINAPI

// Best available stable-ish identity string for a display, used both when
// saving (eOptionWindowDisplay::Update() below) and resolving
// (ResolveDisplayIndexForName()) - the two must agree on what "the same
// display" means, or a restore would silently never match. SDL_GetDisplayName()
// already returns a connector-based name on Linux (X11/Wayland, e.g. "DP-1")
// and a real product name via CGDisplay on macOS, so only Windows needs its
// own path - see GetStableDisplayIdWindows() above for why.
static std::string GetDisplayIdentity(int display_index)
{
#ifdef _WINAPI
	std::string stable_id = GetStableDisplayIdWindows(display_index);
	if(!stable_id.empty())
		return stable_id;
#endif//_WINAPI
	const char* name = SDL_GetDisplayName(display_index);
	return name ? name : std::string();
}

class eOptionWindowState : public xOptions::eOptionString
{
public:
	eOptionWindowState() { customizable = false; }
	const char* Name() const override { return "window state"; }

	bool Get(ePoint* position, ePoint* size, bool* maximized) const
	{
		ePoint p(SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED);
		ePoint s(640, 480); // org_size (320x240) * 2
		int m = 0;
		bool ok = sscanf(Value(), FormatStr(), &p.x, &p.y, &s.x, &s.y, &m) == 5;
		if(position)
			*position = p;
		if(size)
			*size = s;
		if(maximized)
			*maximized = m != 0;
		return ok;
	}
	void Set(const ePoint* position, const ePoint* size, const bool* maximized)
	{
		ePoint p, s;
		bool m;
		Get(&p, &s, &m);
		if(position)
			p = *position;
		if(size)
			s = *size;
		if(maximized)
			m = *maximized;
		char buf[512];
		snprintf(buf, sizeof(buf), FormatStr(), p.x, p.y, s.x, s.y, m ? 1 : 0);
		Value(buf);
	}
	void Update()
	{
		Uint32 flags = SDL_GetWindowFlags(g_gl_window.window);
		if(flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP))
			return;
		if(!(flags&SDL_WINDOW_MAXIMIZED) && !(flags&SDL_WINDOW_MINIMIZED))
		{
			ePoint p;
			SDL_GetWindowPosition(g_gl_window.window, &p.x, &p.y);
			ePoint s;
			SDL_GetWindowSize(g_gl_window.window, &s.x, &s.y);
			bool m = false;
			Set(&p, &s, &m);
		}
		else
		{
			bool m = (flags&SDL_WINDOW_MAXIMIZED) != 0;
			Set(nullptr, nullptr, &m);
		}
	}

private:
	const char* FormatStr() const { return "position(%d, %d); size(%d, %d); maximized(%d)"; }
} op_window_state;

// Which display op_window_state's position was captured on, saved
// alongside it (not merged into the same field-count sscanf format above -
// SDL display names are free-form and can contain spaces/parentheses,
// which isn't safe to pack into that fixed positional format without
// inventing an escaping scheme). Absolute desktop coordinates alone survive
// a plain resolution change on the *same* display fine (SDL just places
// the window as given), but not a removed display, and not a rearranged
// multi-monitor layout where the old coordinates now happen to land on a
// different, wrong display. Recording which display they were relative to
// lets InitVideo() tell those cases apart - the same reasoning
// JoystickProfile::device_key in sdl2_desktop_gamepad.h already applies to
// gamepad profiles, just for monitors instead of controllers.
//
// Empty (never saved - fresh config) is deliberately treated as "nothing to
// validate against" by InitVideo(), not "display gone" - see the comment there.
static struct eOptionWindowDisplay : public xOptions::eOptionString
{
	eOptionWindowDisplay() { customizable = false; }
	const char* Name() const override { return "window display"; }

	void Update()
	{
		// Same guard as eOptionWindowState::Update(), independently, not
		// shared - this only ever means anything paired with a position
		// that update captures too.
		Uint32 flags = SDL_GetWindowFlags(g_gl_window.window);
		if(flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP))
			return;
		if(flags & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED))
			return;
		int display_index = SDL_GetWindowDisplayIndex(g_gl_window.window);
		if(display_index < 0)
			return;
		std::string identity = GetDisplayIdentity(display_index);
		if(!identity.empty())
			Value(identity.c_str());
	}
} op_window_display;

// --- Fullscreen + real field-rate sync -----------------------------------
//
// The emulated machine runs at the field rate of the selected emulation
// preset (sdl2_desktop_emulation.h): its CPU clock over its frame length in
// T-states, which is also what sets its real-time speed through the sound
// engine (one frame is frame_tacts / clock seconds of samples). The default
// entry is the speed this emulator has always had: a 71680-T-state frame at
// 71680 * 50 Hz (devices/sound/device_sound.h, SNDR_DEFAULT_SYSTICK_RATE) is
// 20.000 ms, 882 samples at 44100 Hz, exactly 50.000 frames per second - not
// 48.828 Hz, which is what that frame comes to at 3.5 MHz. The presets for the
// known computers give 50.08 (ZX Spectrum 48K), 50.02 (ZX Spectrum 128K),
// 48.83 (Pentagon 48K) and 49.87 Hz (Pentagon 128K). Measured on real displays
// with the default: 50.00 emulated frames per second.
//
// How that rate meets the display is the frame scheduler's business
// (sdl2_desktop_frame_sched.h, used from Loop1()): it locks the machine to the
// display when that runs at 1x, 2x, 3x ... 50 Hz to within 0.8 %, and
// otherwise releases frames from a 50.000 Hz clock, spreading the repeats
// as evenly as the display allows. What this file adds is getting the
// display into a mode where it can lock: in fullscreen it switches to the
// mode whose refresh rate is closest to the machine's.
//
// Windowed mode cannot change the display's mode, so there the scheduler just
// copes with whatever rate the desktop runs at.

// Whether the display is currently showing a verified exclusive-fullscreen
// mode picked to match the emulator's real field rate - see
// ApplyFullScreen() below.
static bool g_field_rate_synced = false;

// Exposed to platform/gl/draw.cpp (DrawGL()) so it can ignore the
// "gigascreen" option for as long as this holds: true only while fullscreen,
// "Native refresh" is on, AND a matching display mode was actually
// found and applied - exactly the condition g_field_rate_synced already
// tracks, so this is a plain read of it rather than a separate flag that
// could drift out of sync.
bool FieldRateSyncActive()
{
	return g_field_rate_synced;
}

// The rate (in Hz) the machine runs at in real time: the emulated CPU clock
// over the frame length (see the comment at the top of this section). Read out
// of the running core, not hardcoded, so it follows the emulation preset. The
// main loop's frame scheduler paces by this.
double EmulatedFieldRateHz()
{
	return EmulationPreset(RunningEmulationPreset()).FieldRateHz(); // the default entry (50 Hz) before the first apply
}

// The refresh rate SDL reports for the display the window is on, in whole Hz
// (59.94 shows up as 59 or 60; a variable-refresh panel reports its maximum);
// 0 if unknown. Only ever used to bound how fast the main loop may spin when
// vsync is not pacing it - never as the display's real rate, which the frame
// scheduler measures.
int DisplayNominalHz()
{
	SDL_Window* w = g_gl_window.window;
	if(!w)
		return 0;
	const int display = SDL_GetWindowDisplayIndex(w);
	SDL_DisplayMode mode;
	if(display >= 0 && SDL_GetCurrentDisplayMode(display, &mode) == 0)
		return mode.refresh_rate;
	return 0;
}

// The largest rate deviation still treated as "close enough" to count as a
// usable sync target, expressed as a fraction of the target rather than a
// flat Hz number - flat Hz doesn't scale (5Hz is a huge fraction of a slow
// target, a tiny one of a fast one).
//
// What a mismatch costs is picture, not tempo: the machine's speed does not
// depend on the display (the frame scheduler releases frames from its own
// clock, or follows the display by under 1 % when it locks - see
// sdl2_desktop_frame_sched.h). A display running d Hz away from the machine
// repeats or drops d frames a second, against 10 a second on a 60 Hz desktop;
// so this window is how far off a mode may be and still be a clear improvement
// on the desktop's own rate. A semitone's width (frequency ratio 2^(1/12),
// +-5.9 %, about +-3 Hz at 50 Hz) keeps that to at most 3 a second. Ratio, not
// a hardcoded Hz spread, so this keeps making sense if EmulatedFieldRateHz()
// ever returns something else.
static double FieldRateToleranceHz(double target)
{
	static const double SEMITONE_RATIO = 1.0594630943592953; // 2 ^ (1/12)
	return target * (SEMITONE_RATIO - 1.0);
}

// Ranks a candidate rate's fitness as a stand-in for `target`, for picking
// among modes that are already within FieldRateToleranceHz(target) of it: a
// rate at or above target always ranks ahead of every rate below it, and
// within each of those two bands, closer to target is better. A plain
// fabs(rate - target) would instead just pick whichever side is a hair
// closer in raw Hz, treating "1Hz low" and "1Hz high" as equally good. On
// cost alone they are: a mismatch in either direction costs the same - a
// frame repeated per Hz above the machine's rate, a frame dropped per Hz
// below it (see FieldRateToleranceHz() above), which is why that function
// bounds how far off "usable" is allowed to mean in the first place. For what
// this sync exists for, though, they aren't, within that bound: the actual
// reason to prefer high over low is the multicolor/gigascreen effect itself:
// it's a persistence-of-vision trick (rapidly alternating two colours until
// the eye blends them), and unlike the CRTs this technique was designed for, modern LCD panels
// have no phosphor afterglow of their own to lean on - the blend is carried
// entirely by how fast the panel itself is actually flickering. A faster
// alternation only ever helps that illusion; a slower one only ever risks
// the two colours reading as separate flicker instead of a blend, and real
// monitors can also just handle an oddball low rate like 48Hz worse in
// their own internal processing (overdrive/response-time compensation,
// backlight PWM, ...) than a closer-to-standard 50Hz, independently of
// anything on our end. Either way, there's no upside to
// preferring "below" just for being marginally closer, so this ranking
// removes that preference entirely rather than only nudging it.
static double FieldRateRank(double rate, double target)
{
	double diff = rate - target;
	if(diff >= 0.0)
		return diff;
	// Pushed behind every possible at-or-above candidate (those are capped
	// at FieldRateToleranceHz(target) by the caller's own filter) while
	// still ordering below-target candidates by closeness among themselves,
	// for the fallback case where nothing at or above target is available.
	return (target - rate) + FieldRateToleranceHz(target) + 1.0;
}

// Looks for the exclusive-fullscreen video mode on 'display_index' to run
// the emulator at, in two stages:
//
// 1. Primary: any of the display's modes whose refresh rate is within
//    FieldRateToleranceHz() of EmulatedFieldRateHz() (display modes are
//    integer-Hz and a driver may round 49.99 down to 49, so this is a window,
//    not an exact match), with the desktop's own aspect ratio (so
//    the picture's shape/letterbox is unchanged) and not larger than the
//    desktop's current resolution in either dimension. Among those, the
//    rate FieldRateRank() ranks best wins - i.e. the closest rate that is
//    at or above the target, and only a below-target rate if nothing at or
//    above it qualifies - with rate having priority over resolution; the
//    larger resolution only breaks an exact rate tie.
// 2. Fallback: the desktop's own resolution at whatever rate
//    FieldRateRank() ranks best.
//
// A mode only wins if it's a strict improvement over the desktop's own
// current rate: with nothing better available than what's already running,
// switching mode would just add the disruption of a modeset for no
// accuracy gain. (The desktop mode itself satisfies the stage-1 filters
// trivially, so the strict comparison is what keeps it from winning when
// it's already the best option.)
// Returns false if neither stage finds anything - the caller then falls
// back to borderless fullscreen at the desktop's own rate.
static bool FindBestFieldRateDisplayMode(int display_index, SDL_DisplayMode* out)
{
	SDL_DisplayMode desktop_mode;
	if(SDL_GetDesktopDisplayMode(display_index, &desktop_mode) != 0)
		return false;

	double target = EmulatedFieldRateHz();
	double tolerance = FieldRateToleranceHz(target);
	// Strict-improvement guard shared by both stages: a candidate must beat
	// the desktop's own rank, not merely match it. Ranked (not fabs()) so a
	// desktop already running below target is just as beatable by an
	// at-or-above candidate as the ranking below would pick in general.
	double limit = (desktop_mode.refresh_rate > 0) ? FieldRateRank(desktop_mode.refresh_rate, target) : 1e9;

	bool found = false;
	double best_rank = 1e9;
	int best_area = 0;

	int num_modes = SDL_GetNumDisplayModes(display_index);
	// --- Stage 1: the desktop's aspect ratio, <= the desktop resolution,
	// rate within tolerance of the target. ---
	for(int i = 0; i < num_modes; ++i)
	{
		SDL_DisplayMode mode;
		if(SDL_GetDisplayMode(display_index, i, &mode) != 0)
			continue;
		if(mode.refresh_rate <= 0) // unknown/variable rate - nothing to compare against
			continue;
		if(fabs(mode.refresh_rate - target) > tolerance) // hard usefulness bound, either direction
			continue;
		double rank = FieldRateRank(mode.refresh_rate, target);
		if(rank >= limit) // not a strict improvement over the desktop's own rate
			continue;
		// Same aspect ratio as the desktop's current mode - cross-multiply
		// rather than divide, so the comparison stays exact for integer
		// sizes.
		if((long long)mode.w * desktop_mode.h != (long long)desktop_mode.w * mode.h)
			continue;
		if(mode.w > desktop_mode.w || mode.h > desktop_mode.h)
			continue;
		if(rank < best_rank || (rank == best_rank && mode.w * mode.h > best_area))
		{
			best_rank = rank;
			best_area = mode.w * mode.h;
			*out = mode;
			found = true;
		}
	}
	if(found)
		return true;

	// --- Stage 2: fallback - the desktop's own resolution
	// at whatever rate ranks best. ---
	for(int i = 0; i < num_modes; ++i)
	{
		SDL_DisplayMode mode;
		if(SDL_GetDisplayMode(display_index, i, &mode) != 0)
			continue;
		if(mode.w != desktop_mode.w || mode.h != desktop_mode.h)
			continue;
		if(mode.refresh_rate <= 0)
			continue;
		if(fabs(mode.refresh_rate - target) > tolerance)
			continue;
		double rank = FieldRateRank(mode.refresh_rate, target);
		if(rank >= limit)
			continue;
		if(rank < best_rank)
		{
			best_rank = rank;
			*out = mode;
			found = true;
		}
	}
	return found;
}

// Roughly how many seconds the panel stays black when a display mode is
// actually applied. It is an estimate rather than a measurement: SDL's
// fullscreen call returns before the panel has re-synced, and SDL has no "the
// display came back" event to wait for, so there is nothing to time here. A
// typical panel/driver pair takes 1-4 s for a modeset, so ~3 s is the middle of
// that. The point of knowing it is the status message: a message posted at the
// modeset would have spent its whole window on a black screen and be gone
// before the picture returns, so this is taken off the time the message counts
// as already displayed (see xImGui::SubtractStatusMessageShownTime()) and left
// for after the picture is there again.
static constexpr unsigned int kModesetBlackoutMs = 3000;

// Tries to enter *exclusive* fullscreen (SDL_WINDOW_FULLSCREEN, not
// _DESKTOP - only the exclusive mode actually lets SDL change the display's
// refresh rate at all) at the mode FindBestFieldRateDisplayMode() finds, if
// any.
//
// `mode_changed` reports whether a mode *other than the one already running*
// was actually applied, which is what costs the black screen above:
// FindBestFieldRateDisplayMode() never returns a mode equal to the one already
// running, so in practice it is true whenever a mode is found. It is checked
// explicitly because the caller needs the distinction - a candidate that was
// already in effect means no modeset, so no blackout to compensate for.
static bool TryEnableFieldRateSyncFullscreen(bool& mode_changed)
{
	mode_changed = false;
	int display_index = SDL_GetWindowDisplayIndex(g_gl_window.window);
	if(display_index < 0)
		return false;

	SDL_DisplayMode mode;
	if(!FindBestFieldRateDisplayMode(display_index, &mode))
		return false;

	// What the panel is running at right now, before anything is applied.
	SDL_DisplayMode before;
	const bool differs = (SDL_GetCurrentDisplayMode(display_index, &before) == 0)
		&& (before.w != mode.w || before.h != mode.h || before.refresh_rate != mode.refresh_rate);

	if(SDL_SetWindowDisplayMode(g_gl_window.window, &mode) != 0)
		return false;
	if(SDL_SetWindowFullscreen(g_gl_window.window, SDL_WINDOW_FULLSCREEN) != 0)
		return false;

	// From here on the panel really did change mode, so the black screen is
	// already happening regardless of whether the change verifies.
	mode_changed = differs;

	// Verify what actually got applied rather than trusting the return codes
	// alone: some backends (Wayland in particular - SDL2 has no real
	// exclusive-fullscreen modesetting there) accept both calls above
	// without error but silently keep running at the compositor's own rate,
	// which would otherwise look like a successful sync that isn't one.
	SDL_DisplayMode current;
	if(SDL_GetCurrentDisplayMode(display_index, &current) != 0 || current.refresh_rate != mode.refresh_rate)
	{
		SDL_SetWindowFullscreen(g_gl_window.window, 0); // undo; caller falls back
		return false;
	}
	return true;
}

// Forward declaration - eOptionPreferPalRefresh::Apply() below re-applies
// the current fullscreen state, and ApplyFullScreen() (defined right after
// the option) reads the option to decide whether to try the field-rate-
// synced exclusive mode at all.
static void ApplyFullScreen(bool enable);

static struct eOptionPreferPalRefresh : public xOptions::eOptionBool
{
	// Off by default - a fresh config starts with plain borderless
	// fullscreen at the desktop's own rate, and only switches display modes
	// once the person explicitly opts in.
	eOptionPreferPalRefresh() { Set(false); }
	// Shown as "Native refresh". The key is what saved configs call it (it used to be
	// shown as "PAL refresh"), so it stays.
	const char* Name() const override { return "Prefer PAL refresh"; }
	int Order() const override { return 33; }
	void Set(const bool& v) override
	{
		eOptionBool::Set(v);
		Apply();
	}
	void Apply() override
	{
		// Re-apply the current fullscreen state so a toggle takes effect
		// immediately while fullscreen is active (off -> plain borderless at
		// the desktop's own rate, on -> try the field-rate-synced mode).
		// No-op while windowed, and no-op at Load() time, when the window
		// doesn't exist yet - InitVideo() applies the state itself after
		// window creation.
		if(!g_gl_window.window)
			return;
		Uint32 flags = SDL_GetWindowFlags(g_gl_window.window);
		if(!(flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP)))
			return;
		// Already in the state this option wants - re-entering fullscreen
		// would just add a redundant modeset for no visible change (this is
		// what makes the Options dialog's OK button, which calls Set()+
		// Apply() in that order, a no-op when nothing changed).
		if((*this) ? g_field_rate_synced : !g_field_rate_synced)
			return;
		ApplyFullScreen(true);
	}
} op_prefer_pal_refresh;

// Shared by eOptionFullScreen::Apply() (runtime toggle, via the menu/F11/Ctrl+F/
// double-click) and InitVideo()'s launch-already-fullscreen path - both need
// the exact same try-sync/fall-back-to-desktop-rate behaviour, not two
// copies of it that could drift apart.
static void ApplyFullScreen(bool enable)
{
	if(!enable)
	{
		SDL_SetWindowFullscreen(g_gl_window.window, 0);
		g_field_rate_synced = false;
		return;
	}

	// Native refresh is off - plain borderless fullscreen at the
	// desktop's own refresh rate, no modesetting at all.
	if(!op_prefer_pal_refresh)
	{
		SDL_SetWindowFullscreen(g_gl_window.window, SDL_WINDOW_FULLSCREEN_DESKTOP);
		g_field_rate_synced = false;
		xImGui::SetStatusText(xImGui::Tr("status.fullscreen.pal_refresh_off"));
		return;
	}

	bool mode_changed = false;
	if(TryEnableFieldRateSyncFullscreen(mode_changed))
	{
		g_field_rate_synced = true;
		SDL_DisplayMode applied;
		int display_index = SDL_GetWindowDisplayIndex(g_gl_window.window);
		if(display_index >= 0 && SDL_GetCurrentDisplayMode(display_index, &applied) == 0)
		{
			const std::string msg = xImGui::TrFormat("status.fullscreen.sync_enabled",
				{std::to_string(applied.refresh_rate), xImGui::FormatFixed(EmulatedFieldRateHz(), 2)});
			xImGui::SetStatusText(msg.c_str());
		}
		else
			xImGui::SetStatusText(xImGui::Tr("status.fullscreen.frame_sync_enabled"));
	}
	else
	{
		// No display mode here beats the desktop's own current rate, or the
		// platform doesn't support exclusive fullscreen mode-setting at all
		// (e.g. Wayland) - fall back to plain borderless fullscreen at the
		// desktop's own refresh rate; frame/interrupt cadence then simply
		// follows whatever rate the desktop itself runs at.
		SDL_SetWindowFullscreen(g_gl_window.window, SDL_WINDOW_FULLSCREEN_DESKTOP);
		g_field_rate_synced = false;
		xImGui::SetStatusText(xImGui::Tr("status.fullscreen.no_better_rate"));
	}

	// The message above was posted while the panel was still black, and its
	// window has been counting down through that time - so without this the
	// person would read nothing but a blank screen, and by the time the picture
	// comes back the message is already gone. Taking the estimated blackout off
	// the time it counts as already displayed leaves that message (and any
	// message posted later) its window for after the picture is there again.
	// Only for a mode that was actually applied: borderless fullscreen, and a
	// candidate already in effect, never black the screen.
	if(mode_changed)
		xImGui::SubtractStatusMessageShownTime(kModesetBlackoutMs);
}

// A new emulation preset moves the rate the display mode is picked for. Only
// matters in fullscreen with "Native refresh" on: re-pick, but leave the running
// mode alone if it is still the best one (a modeset blinks the screen).
void OnEmulatedFieldRateChanged()
{
	if(!g_gl_window.window || !op_prefer_pal_refresh)
		return;
	Uint32 flags = SDL_GetWindowFlags(g_gl_window.window);
	if(!(flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP)))
		return;
	int display_index = SDL_GetWindowDisplayIndex(g_gl_window.window);
	if(g_field_rate_synced && display_index >= 0)
	{
		SDL_DisplayMode best, current;
		if(FindBestFieldRateDisplayMode(display_index, &best)
			&& SDL_GetCurrentDisplayMode(display_index, &current) == 0
			&& best.w == current.w && best.h == current.h && best.refresh_rate == current.refresh_rate)
			return;
	}
	ApplyFullScreen(true);
}

static struct eOptionFullScreen : public xOptions::eOptionBool
{
	const char* Name() const override { return "full screen"; }
	int Order() const override { return 32; }
	void Set(const bool& v) override
	{
		eOptionBool::Set(v);
		Apply();
	}
	void Apply() override
	{
		ApplyFullScreen(*this);
	}
	void Update()
	{
		bool fs = (SDL_GetWindowFlags(g_gl_window.window) & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP)) != 0;
		if(*this != fs)
			Set(fs);
	}
} op_full_screen;

// Non-owning access to the GLWindow's window handle, for sdl2_desktop.cpp's
// grab-state status bar message. The window is owned and destroyed by g_gl_window.
SDL_Window* GetVideoWindow() { return g_gl_window.window; }

// Maps window coordinates to the emulator's 320x240 screen space for
// sdl2_mouse.cpp's Kempston mouse - plain 4:3 aspect-ratio scaling via the
// shared xPlatform::GetScaleWithAspectRatio43().
void OpZoomGet(float* sx, float* sy, const ePoint& org_size, const ePoint& size)
{
	(void)org_size;
	int pw = 0, ph = 0;
	if(FullBorderSize(&pw, &ph))
	{
		// The picture is bigger than 320x240 then, and not 4:3. sdl2_mouse.cpp turns
		// window pixels into those of 320x240, so hand it the share of the window that
		// the picture takes in the units of the 320x240 one.
		const float a_src = (float)pw / ph;
		const float a = (float)size.x / size.y;
		*sx = 1.0f;
		*sy = 1.0f;
		if(a > a_src)
			*sx = a_src / a;
		else
			*sy = a / a_src;
		*sx *= 320.0f / pw;
		*sy *= 240.0f / ph;
		return;
	}
	GetScaleWithAspectRatio43(sx, sy, size.x, size.y);
}

// Two identical monitor models can still legitimately produce the same
// identity (GetDisplayIdentity() narrows this a lot on Windows compared to
// SDL_GetDisplayName() alone, but doesn't eliminate it - two identical
// monitors do have the same EDID manufacturer/product too) - this returns
// the first match. Unlike gamepads, where picking the wrong one of two
// identical controllers matters for gameplay, this only matters when
// InitVideo() has *already* decided the saved position is unusable on any
// current display (see PositionIsOnSomeDisplay() there) - the recovery
// landing on the wrong one of two identical, equally-sized screens is a
// minor inconvenience, not the kind of "window unreachable" failure this
// exists to prevent.
static int ResolveDisplayIndexForName(const std::string& name)
{
	int count = SDL_GetNumVideoDisplays();
	for(int i = 0; i < count; ++i)
	{
		if(GetDisplayIdentity(i) == name)
			return i;
	}
	return -1;
}

// True if pos (a window's top-left corner) falls within display_index's
// current bounds. Deliberately just the corner, not a full rect/size
// check - size alone spilling past a shrunk display isn't "unreachable"
// the way a stray top-left corner is (nothing to grab with the mouse to
// drag it back), and either way the recovery in InitVideo() is the same:
// re-center on some display.
static bool PositionFitsDisplay(const ePoint& pos, int display_index)
{
	SDL_Rect bounds;
	if(SDL_GetDisplayBounds(display_index, &bounds) != 0)
		return false;
	return pos.x >= bounds.x && pos.x < bounds.x + bounds.w
		&& pos.y >= bounds.y && pos.y < bounds.y + bounds.h;
}

// True if pos falls within *any* currently connected display's bounds -
// checked before InitVideo() ever consults op_window_display/
// ResolveDisplayIndexForName() below, and deliberately independent of
// which display pos happens to be on. A saved position that's still
// visible on some display, right now, is left alone no matter what the
// saved display name resolves to - resolving to the wrong one of two
// same-named displays (see ResolveDisplayIndexForName()'s comment) must
// never be able to drag an already-fine window off to a different,
// "corrected" monitor. Name resolution below only ever runs as a recovery
// path for when this is false - a position that's actually unusable
// everywhere - never as a trigger for relocating a working one.
static bool PositionIsOnSomeDisplay(const ePoint& pos)
{
	int count = SDL_GetNumVideoDisplays();
	for(int i = 0; i < count; ++i)
		if(PositionFitsDisplay(pos, i))
			return true;
	return false;
}

bool InitVideo()
{
#ifdef _LINUX
	// NVIDIA's proprietary GL driver waits (for vsync, for the GPU) by spinning
	// unless told otherwise - a whole core for nothing. Must be set before the
	// context is created; an explicit setting of the user's is left alone.
	// Mesa and other drivers do not read it.
	SDL_setenv("__GL_YIELD", "USLEEP", 0);
#endif//_LINUX
	// The OpenGL version to ask for - 3.0 (3.2 core on macOS): see gl/gl_version.h. The
	// driver may give a newer context than that, which is fine.
#if RENDERER_GL_CORE_PROFILE
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
#endif
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, RENDERER_GL_MAJOR);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, RENDERER_GL_MINOR);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG); // required for a core-profile context on macOS; harmless elsewhere
	SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

	ePoint pos, size;
	bool maximized;
	op_window_state.Get(&pos, &size, &maximized);

	// A monitor unplugged, or a multi-monitor layout rearranged,
	// since the last run can leave the saved position opening off every
	// currently connected display, with nothing on-screen to drag it back
	// by. Only reached for a position that's already broken this way - see
	// PositionIsOnSomeDisplay()'s comment for why a position that's still
	// valid anywhere is never touched, regardless of op_window_display.
	if(!PositionIsOnSomeDisplay(pos))
	{
		std::string saved_display = op_window_display.Value();
		int resolved_display = saved_display.empty() ? -1 : ResolveDisplayIndexForName(saved_display);
		pos = (resolved_display >= 0)
			// Recover onto the display it was last on, rather than an
			// arbitrary default.
			? ePoint(SDL_WINDOWPOS_CENTERED_DISPLAY(resolved_display), SDL_WINDOWPOS_CENTERED_DISPLAY(resolved_display))
			// Never recorded (fresh config, or one from before this option
			// existed) or that display genuinely isn't connected anymore -
			// let the OS/WM place the window, same default a first-ever
			// launch gets.
			: ePoint(SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED);
	}

	Uint32 flags = SDL_WINDOW_OPENGL|SDL_WINDOW_RESIZABLE|SDL_WINDOW_ALLOW_HIGHDPI;
	if(maximized)
		flags |= SDL_WINDOW_MAXIMIZED;
	// Fullscreen (if op_full_screen was saved on from a previous run) is
	// applied below via ApplyFullScreen(), *after* creation, rather than as
	// a SDL_WINDOW_FULLSCREEN_DESKTOP creation flag here - so launching
	// straight into fullscreen gets the same field-rate-sync-if-available/
	// desktop-rate-otherwise handling that toggling it at runtime does (see
	// ApplyFullScreen()'s comment above), instead of unconditionally
	// landing on the desktop's own refresh rate.
	if(!g_gl_window.Create(Handler()->WindowCaption(), pos.x, pos.y, size.x, size.y, flags))
		return false;
	// Drag'n'drop needs no opt-in here: SDL2 delivers SDL_DROPFILE automatically
	// (Windows via WM_DROPFILES -> SDL_SendDropFile(), X11 likewise), and Loop1()
	// in sdl2_desktop.cpp already routes each one to Handler()->OnOpenFile().
	// Wayland needs nothing either: SDL2's Wayland backend (data-device protocol)
	// turns a dropped text/uri-list into the same SDL_DROPFILE events - provided
	// the SDL2 in use is new enough to have that code and the compositor offers
	// the list.
	SDL_SetWindowMinimumSize(g_gl_window.window, 320, 240); // org_size
	SDL_GL_MakeCurrent(g_gl_window.window, g_gl_window.context());
	SDL_GL_SetSwapInterval(1); // vsync - single thread, no render-thread hand-off needed
	if(op_full_screen)
		ApplyFullScreen(true);

	// SDL's default window has no icon of its own on Windows (unlike a
	// standard Win32/wx window, which normally picks one up from the
	// module's resources) - the title bar, system-menu (top-left corner),
	// taskbar button, and Alt+Tab all end up with a blank/generic icon.
#ifdef _LINUX
	#include "../../build/linux/icon.c"
	// RAII wrapper for SDL_Surface: auto-frees via SDL_FreeSurface on scope exit,
	// so the surface is cleaned up even if an exception or early return occurs
	// between CreateRGBSurfaceFrom and SetWindowIcon (currently safe — no such
	// path exists — but this removes the need to prove it remains safe).
	std::unique_ptr<SDL_Surface, decltype(&SDL_FreeSurface)> icon_surface(
		SDL_CreateRGBSurfaceFrom((void*)icon.pixel_data, icon.width, icon.height,
			icon.bytes_per_pixel * 8, icon.bytes_per_pixel*icon.width, 0x000000ff, 0x0000ff00, 0x00ff0000, 0xff000000),
		SDL_FreeSurface);
	SDL_SetWindowIcon(g_gl_window.window, icon_surface.get());
#endif//_LINUX
#ifdef _WINAPI
	// Unlike _LINUX above, this doesn't go through SDL_SetWindowIcon() with a
	// decoded pixel buffer - it pulls the icon CMakeLists.txt embeds into the
	// .exe as a Win32 resource and applies it directly via the native HWND,
	// which is what actually drives the title bar / system-menu / taskbar /
	// Alt+Tab icon on Windows. ExtractIconExA() reads whichever icon resource
	// comes first in the exe's resource table (index 0) - the same thing
	// Explorer does to show a .exe's own icon - so this doesn't need to know
	// the specific numeric resource ID the .rc happens to declare it under,
	// and the .exe itself also shows the right icon in Explorer/the taskbar
	// before it's even running.
	char exe_path[MAX_PATH] = {};
	GetModuleFileNameA(nullptr, exe_path, MAX_PATH);
	HICON icon_big = nullptr, icon_small = nullptr;
	if(ExtractIconExA(exe_path, 0, &icon_big, &icon_small, 1) > 0)
	{
		SDL_SysWMinfo wm_info;
		SDL_VERSION(&wm_info.version);
		if(SDL_GetWindowWMInfo(g_gl_window.window, &wm_info))
		{
			HWND hwnd = wm_info.info.win.window;
			if(icon_big)
				SendMessage(hwnd, WM_SETICON, ICON_BIG, (LPARAM)icon_big);
			if(icon_small)
				SendMessage(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)icon_small);
		}
	}
	// ExtractIconExA() hands the caller two HICONs; WM_SETICON does not take
	// ownership of them, so both must be destroyed after the send. Without
	// this, every InitVideo() leaks a large and a small icon.
	if(icon_big)
		DestroyIcon(icon_big);
	if(icon_small)
		DestroyIcon(icon_small);
#endif//_WINAPI

	initGlew();
	ePoint drawable;
	SDL_GL_GetDrawableSize(g_gl_window.window, &drawable.x, &drawable.y);

	initGraphics(drawable.x, drawable.y);
	g_gl_window.graphics_inited = true;

	xImGui::Init(g_gl_window.window, g_gl_window.context());
	return true;
}

// Window menu's "Size 100%/200%/300%" + Ctrl+1/2/3: leaves
// fullscreen/maximized state first (a resize request while either is active
// would otherwise be a no-op, or worse, silently ignored), then sets the
// client area to org_size * mult.
void ResizeToOrgSizeMultiple(int mult)
{
	if(op_full_screen)
		op_full_screen.Set(false);
	if(SDL_GetWindowFlags(g_gl_window.window) & SDL_WINDOW_MAXIMIZED)
		SDL_RestoreWindow(g_gl_window.window);
	SDL_SetWindowSize(g_gl_window.window, 320 * mult, 240 * mult);
}

void DoneVideo()
{
	g_gl_window.Destroy();
}

void UpdateScreen()
{
	xPacing::OnRenderBegin(); // the frame's own CPU work ends here; what follows may wait in the driver
	op_window_state.Update();
	op_window_display.Update();
	op_full_screen.Update();

	// Drawing resolution. In exclusive fullscreen (see
	// TryEnableFieldRateSyncFullscreen()) the drawable is exactly the
	// selected display mode's resolution, which may now differ from the
	// desktop's own (FindBestFieldRateDisplayMode()'s stage 1 may pick a
	// smaller one) - this is what passes the correct resolution to
	// DrawGL() below.
	ePoint s;
	SDL_GL_GetDrawableSize(g_gl_window.window, &s.x, &s.y);

	// --- Exclude ImGui menu/status bar from the emulator viewport ---
	// DrawGL renders to fill its entire (vport_x, vport_y, width, height)
	// region. When not fullscreen, ImGui draws a menu bar at the top and a
	// status bar ("notification footer") at the bottom on top of whatever
	// DrawGL produced — with semi-transparent backgrounds, this causes the
	// bars to visually overlap / cover part of the ZX screen image.
	//
	// Fix: compute the menu/status bar heights (each ≈ ImGui::GetFrameHeight()
	// at the current DPI scale) and pass an offset + reduced dimensions so
	// DrawGL only renders into the non-UI region between them. The areas
	// outside are cleared by glClear above, leaving clean space for ImGui.
	int vport_x = 0;
	int vport_y = 0;
	int vport_w = s.x;
	int vport_h = s.y;
	bool fullscreen = false;
	{
		xOptions::eOption<bool>* op = xOptions::eOption<bool>::Find("full screen");
		if(op)
			fullscreen = *op;
	}
	if(!fullscreen && vport_w > 0 && vport_h > 0)
	{
		float ui_h = (float)ImGui::GetFrameHeight(); // menu bar and status bar use the same height
		int ui_total = (int)(ui_h * 2.0f);
		if(ui_total < vport_h)
		{
			vport_y = (int)ui_h;
			vport_h = vport_h - ui_total;
		}
	}

	// platform/gl/draw.cpp only clears the color buffer when the viewport/zoom
	// layout changes (an optimization: the emulator's own textured quad
	// repaints its area every frame anyway). That quad does not necessarily
	// cover the whole window (e.g. the top strip under the menu bar, or any
	// letterboxing), and Dear ImGui's overlay only *adds* draw commands for
	// whatever is currently open - when a menu closes, ImGui simply stops
	// drawing there, it doesn't erase what was there before. Combined, a
	// menu could close while the layout stays the same size, leaving its
	// last-drawn pixels un-overwritten by either subsystem. An unconditional
	// clear here (cheap on any real GPU) keeps this platform's own frame
	// self-contained without needing to touch or replicate draw.cpp's
	// layout-change tracking.
	glClear(GL_COLOR_BUFFER_BIT);

	// Single-threaded, so the snapshot needs no mutex/atomics. A VideoSnapshot
	// is ~76 KiB and UpdateScreen() runs every frame, so keep it out of the
	// stack frame (MSVC C6262): a static buffer, rewritten in full each call.
	static VideoSnapshot snap;
	snap.frame = Handler()->VideoFrame();
	// "Fill screen" and "overscan" show more border: the ULA draws a bigger raster
	// then, and the GL code is given that one (this also brings the 320x240 one, below, up to
	// date - it is the middle of the big one).
	int extended_w = 0, extended_h = 0;
	const byte* extended = FullBorderRaster(&extended_w, &extended_h);
	memcpy(snap.video, Handler()->VideoData(), sizeof(snap.video));
	SetExtendedRaster(extended, extended_w, extended_h);

	DrawGL(vport_x, vport_y, vport_w, vport_h, snap);
	xImGui::EndFrame(); // menu/About/toast overlay, drawn on top, same GL context, same thread
	// (xImGui::BeginFrame() already ran earlier in Loop1(), right after this
	// frame's SDL events were fed in and before they were routed - see there)

	// The only swap for the whole frame (video + UI). The post-SwapWindow
	// timestamp is the clean signal the frame scheduler needs (see
	// LastPresentTime()).
	SDL_GL_SwapWindow(g_gl_window.window);
	xPacing::OnPresent(xPacing::NowSeconds());
}

}//namespace xPlatform

#endif//USE_SDL2_DESKTOP
