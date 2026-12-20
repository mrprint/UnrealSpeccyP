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
//  platform/sdl2_desktop/sdl2_desktop.cpp
//
//  Entry point + single-threaded main loop for the "sdl2_desktop" platform.
//   - every SDL event is fed to Dear ImGui and, for keyboard/mouse events,
//     buffered; only *after* xImGui::BeginFrame() has processed the whole
//     batch (so io.WantCaptureKeyboard/Mouse are current) are the buffered
//     events routed to ProcessKey()/ProcessMouse() or swallowed by the UI -
//     see the comment in Loop1() for why the order matters,
//   - there is no SDL_AddEventWatch()/WINDOWEVENT_EXPOSED redraw hook (see
//     the comment in Init()): it would call back into Dear ImGui's
//     NewFrame()/Render() reentrantly, which Dear ImGui does not tolerate.
//
//  Everything - event polling, emulator tick, video+UI render, audio - runs
//  on this one thread. There is no render thread and no cross-thread GL
//  context hand-off to synchronize.
// =============================================================================

#include "../platform.h"

#ifdef USE_SDL2_DESKTOP

#include <SDL.h>
#include <vector>
#include "imgui_shared.h"
#include "sdl2_desktop_frame_sched.h"
#include "sdl2_desktop_pacing.h"
#include "sdl2_desktop_emulation.h"
#include "sdl2_desktop_fullborder.h"
#include "sdl2_desktop_gamepad.h"
#include "sdl2_desktop_input.h"
#include "../../options_common.h"
#include "../../tools/options.h"
#include "../../tools/tick.h"
#include "../io.h"

#ifdef _WINAPI
#include <windows.h>
#endif//_WINAPI

namespace xPlatform
{

// If launched from a console (e.g. FAR Manager, cmd.exe) rather than by
// double-clicking, we inherit that console's standard input handle even
// though we never read from it. The console host (conhost.exe/Windows
// Terminal) keeps its own ENABLE_MOUSE_INPUT tracking active regardless of
// which process is attached, queuing a MOUSE_EVENT_RECORD for every click
// that lands on it - and while our window is on top and focused, clicks
// meant for the emulator still land on the console positionally, so they
// get queued there too, even though nothing here ever calls
// ReadConsoleInput() to consume them. The console only processes that
// backlog once we exit and it resumes reading its own input, at which point
// it can replay a bare button-down with no matching button-up (the pair was
// split across our own window's grab-driven handling and the console's
// blind queuing) - looking exactly like a stuck mouse button. Suppressing
// ENABLE_MOUSE_INPUT for the lifetime of our process stops any of this from
// being queued in the first place; see ConsoleModeGuard below.

#ifdef _WINAPI
// RAII guard: saves the console input mode on construction, disables
// ENABLE_MOUSE_INPUT (see comment above), and restores it + flushes stale
// events on destruction — so whatever launched us (FAR Manager, cmd.exe)
// resumes reading its console input from a clean slate instead of replaying
// a stray, unmatched button transition. The destructor runs automatically
// at scope exit or program termination.
class ConsoleModeGuard {
public:
    ConsoleModeGuard() : handle_(INVALID_HANDLE_VALUE), mode_(0), saved_(false) {
        handle_ = GetStdHandle(STD_INPUT_HANDLE);
        if (handle_ != INVALID_HANDLE_VALUE && GetConsoleMode(handle_, &mode_)) {
            saved_ = true;
            SetConsoleMode(handle_, mode_ & ~ENABLE_MOUSE_INPUT);
        }
    }

    ~ConsoleModeGuard() {
        if (!saved_) return;
        // Restore the console's own mouse-tracking mode exactly as we found it,
        // then discard anything that queued up regardless (e.g. from a click
        // right at the Init()/Done() edge, before/after the mode change above
        // took effect) - so whatever launched us resumes reading its console
        // input from a clean slate instead of replaying a stray, unmatched
        // button transition. No-op if we were never attached to a real console.
        SetConsoleMode(handle_, mode_);
        FlushConsoleInputBuffer(handle_);
    }

private:
    HANDLE handle_;
    DWORD mode_;
    bool saved_;
};
#endif//_WINAPI

static struct eOptionSpeed : public xOptions::eOptionInt
{
	const char* Name() const override { return "speed"; }
	const char** Values() const override
	{
		static const char* values[] = { "1x", "2x", "3x", "4x", "5x", "6x", "7x", "8x", "9x", "10x", nullptr };
		return values;
	}
	void Change(bool next = true) override
	{
		eOptionInt::Change(0, 10, next);
	}
	int Order() const override { return 69; }
} op_speed;

int OpSpeed() { return op_speed; }
void OpSpeed(int v) { op_speed.Set(v); }

static bool sdl_inited = false;

bool InitVideo();
bool InitAudio();
void DoneVideo();
void DoneAudio();
void UpdateAudio();
void UpdateScreen();
double EmulatedFieldRateHz(); // sdl2_desktop_video.cpp: the selected emulation preset's field rate
int DisplayNominalHz();       // sdl2_desktop_video.cpp
void ProcessKey(SDL_Event& e);
void ReleaseAllKeys(); // sdl2_desktop_keys.cpp

namespace xImGui
{
void FeedEvent(const SDL_Event& e);
void BeginFrame();
bool WantCaptureKeyboard();
bool WantCaptureMouse();
void InitMenu();
}
//namespace xImGui

#ifdef SDL_USE_MOUSE
void ProcessMouse(SDL_Event& e);
// Non-owning access to the GLWindow's window handle (owned by sdl2_desktop_video.cpp).
// Used here only to watch grab state for the status bar message.
SDL_Window* GetVideoWindow();
#endif//SDL_USE_MOUSE

namespace xImGui
{
bool FileBrowserActive();
}
//namespace xImGui

#ifndef SDL_DEFAULT_FOLDER
// Standard platform config paths:
// Windows: %APPDATA%/unreal_speccy_portable/
// Linux:   ~/.config/unreal_speccy_portable/
// macOS:   ~/Library/Application Support/unreal_speccy_portable/
static const char* USP_HomePath()
{
	static char usp_home_path[xIo::MAX_PATH_LEN];

#ifdef _WINAPI
	// %APPDATA% as UTF-16, then UTF-8 like every path in the program: getenv() gives the ANSI
	// code page, in which a user name with letters the page lacks turns into '?' (and Windows 7
	// has no UTF-8 page). The folder itself is created by xIo::PathCreate() below - see
	// sdl2_desktop_winutf8_mkdir.h.
	wchar_t wappdata[xIo::MAX_PATH_LEN];
	DWORD wlen = GetEnvironmentVariableW(L"APPDATA", wappdata, xIo::MAX_PATH_LEN);
	char appdata[xIo::MAX_PATH_LEN];
	if(wlen > 0 && wlen < xIo::MAX_PATH_LEN &&
		WideCharToMultiByte(CP_UTF8, 0, wappdata, -1, appdata, (int)sizeof(appdata), NULL, NULL) > 0)
	{
		snprintf(usp_home_path, sizeof(usp_home_path), "%s/unreal_speccy_portable/", appdata);
		return usp_home_path;
	}
#elif defined(__APPLE__)
	const char* home = getenv("HOME");
	if(home)
	{
		snprintf(usp_home_path, sizeof(usp_home_path), "%s/Library/Application Support/unreal_speccy_portable/", home);
		return usp_home_path;
	}
#else // Linux and other Unix-like systems
	const char* home = getenv("HOME");
	if(home)
	{
		snprintf(usp_home_path, sizeof(usp_home_path), "%s/.config/unreal_speccy_portable/", home);
		return usp_home_path;
	}
#endif
	return nullptr;
}
#endif//SDL_DEFAULT_FOLDER

bool Init()
{
	// Before anything else, in particular before Handler()->OnInit() below
	// (which runs xOptions::Load(), restoring a previously-saved "language"
	// choice via eOptionLanguage::Apply() in sdl2_desktop_i18n.cpp) - that
	// Apply() call needs res/lang/ already scanned and English already
	// loaded as the fallback layer, or it has nothing to resolve "auto" or
	// a saved language code against. Init() itself needs to locate
	// res/lang/ (via SDL_GetBasePath()) and, for "auto", the system locale
	// (via SDL_GetPreferredLocales()) - neither needs any SDL subsystem
	// initialized first.
	xI18n::Init();

#ifndef SDL_DEFAULT_FOLDER
	const char* usp_home_path = USP_HomePath();
	if(usp_home_path)
	{
		xIo::PathCreate(usp_home_path);
		xIo::SetProfilePath(usp_home_path);
		OpLastFile(usp_home_path);
	}
#else//SDL_DEFAULT_FOLDER
	xIo::SetProfilePath(SDL_DEFAULT_FOLDER);
	OpLastFile(SDL_DEFAULT_FOLDER);
#endif//SDL_DEFAULT_FOLDER
	Handler()->OnInit();
	// The saved emulation preset goes in before the video is set up: the fullscreen
	// display mode is picked for the emulated field rate. (The audio device, opened
	// later, times the sound devices by the core's own clock: OnEmulationAudioOpened().)
	ApplyEmulationPreset();

	// Must be set before SDL_Init(SDL_INIT_VIDEO): on Windows, an app with no
	// manifest is DPI-unaware by default, and the OS bitmap-stretches its
	// output to match the physical display - imperceptible on most content,
	// but very visible on fine periodic detail like the CRT phosphor-mask
	// columns, and Windows applies it most aggressively to fullscreen/
	// maximized windows (matching the "fullscreen only, any windowed size is
	// fine" symptom). This platform's manifest (sdl2_desktop.manifest, embedded
	// by sdl2_desktop.rc) declares PerMonitorV2 too; the hint is kept here so
	// the declaration also holds for builds without that resource. It must be
	// per-monitor, not system-aware: a system-aware process virtualizes its
	// window on a monitor whose scale differs from the primary's, and the
	// coordinates SDL hands to ClipCursor (from GetClientScreenRect) then no
	// longer describe the rectangle Windows actually uses - the cursor grab
	// can be left clipped after it is released. "permonitorv2" doesn't switch
	// SDL to a virtualized
	// coordinate system (unlike SDL_HINT_WINDOWS_DPI_SCALING), so it stays a
	// no-op for every raw-pixel size/position value already used elsewhere in
	// this file (op_window_state, SDL_GL_GetDrawableSize, ...). Ignored on
	// non-Windows platforms.
	SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");

	// Relative mode confines the cursor to a 1x1 rect at the window's centre by
	// default. For this 2D emulator that rect is unnecessary, and on a
	// secondary monitor it is what makes a release failure leave the cursor
	// visible but stuck: Windows clamps/ignores a centre outside the visible
	// area, SDL's saved clip rect no longer matches the real one, and its
	// "ungrab" check then does not call ClipCursor(NULL). Clipping to the whole
	// client area instead keeps SDL's saved rect containing the real one, so
	// releasing always clears the clip, and the cursor comes back where it was
	// when the grab started.
	SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_MODE_CENTER, "0");

#ifdef _WINAPI
	// RAII: ConsoleModeGuard saves the console mode on construction (disabling
	// ENABLE_MOUSE_INPUT) and restores it + flushes stale events on destruction.
	// Placed in a function-local static so its destructor runs at program exit.
	static ConsoleModeGuard g_console_mode_guard;
#endif//_WINAPI

	Uint32 init_flags = SDL_INIT_VIDEO|SDL_INIT_AUDIO;
#ifdef SDL_USE_JOYSTICK
	init_flags |= SDL_INIT_GAMECONTROLLER;
#endif//SDL_USE_JOYSTICK
	if(SDL_Init(init_flags) < 0)
		return false;

#ifdef SDL_USE_JOYSTICK
	SDL_GameControllerEventState(SDL_ENABLE);
	// Actually open every gamepad already plugged in at startup - a
	// controller connected before the app starts would otherwise only be
	// picked up once SDL happens to deliver a queued
	// SDL_CONTROLLERDEVICEADDED, which HandleControllerEvent() already
	// guards against double-opening.
	GamepadBackend().Initialize();
#endif//SDL_USE_JOYSTICK

	sdl_inited = true;

	if(!InitVideo())
		return false;
	if(!InitAudio())
		return false;
	OnEmulationAudioOpened();

	xImGui::InitMenu();

	// No SDL_AddEventWatch()/SDL_WINDOWEVENT_EXPOSED redraw handler here.
	// That handler runs synchronously *from inside* SDL_PollEvent()/
	// SDL_PumpEvents() - on Windows, SDL_WINDOWEVENT_EXPOSED fires liberally
	// while the window is being interacted with (including an interactive
	// resize-drag, or just clicking a menu), which would call back into this
	// same frame's in-progress event handling. Dear ImGui's
	// NewFrame()/Render() pairing must never nest or repeat without a fresh
	// NewFrame() in between - doing so corrupts its popup/ID stack (menus
	// stop closing on outside click, overlay text can render twice in the
	// same spot). The trade-off is a window that can go blank for the brief
	// duration of an actual live resize-drag on Windows (SDL's own nested
	// modal loop blocks regular SDL_PollEvent() during that drag either
	// way) - correctness of the UI state machine matters more than smooth
	// repaint during that one interaction.
	return true;
}

void Done()
{
#ifdef SDL_USE_JOYSTICK
	GamepadBackend().Shutdown();
#endif//SDL_USE_JOYSTICK
	DoneAudio();
	DoneVideo();
	if(sdl_inited)
		SDL_Quit();
	Handler()->OnDone();
}

static bool quit = false;

// Decides, once per presented frame, how many emulated frames to run: see
// sdl2_desktop_frame_sched.h.
static xPacing::FrameScheduler frame_sched;

#ifdef SDL_USE_JOYSTICK
static JoystickMapper joystick_mapper;

// The flags a gamepad key went down with, kept per player and key so that a
// release after the joystick type was switched still undoes the key that was
// actually pressed. This has to outlive a single frame - it used to be a
// function-local static - so that a profile change can release it on purpose.
struct GamepadHeldKey
{
	bool held = false;
	dword flags = 0;
};
static GamepadHeldKey gamepad_held[2][256];

void ResetGamepadPlayer(int player_index)
{
	if(player_index < 0 || player_index >= 2)
		return;

	const std::vector<JoystickMapper::EmulatedKeyEvent> events = joystick_mapper.ReleaseAll(player_index);
	for(const auto& ke : events)
	{
		GamepadHeldKey& hk = gamepad_held[player_index][(unsigned char)ke.key];
		const dword flags = hk.held ? hk.flags : OpJoyKeyFlags();
		KeySource source;
		source.key = ke.key;
		source.joy_flags = flags;
		source.cursor_dir = IsCursorDirection(ke.key, flags);
		ReleaseKeySource(source);
		hk.held = false;
	}

	// A last pass over the table: ReleaseAll() should have reported every key
	// the player held, and whatever is still marked held here is released too,
	// so that nothing of the old mapping survives the change.
	for(int i = 0; i < 256; ++i)
	{
		GamepadHeldKey& hk = gamepad_held[player_index][i];
		if(!hk.held)
			continue;
		const char key = (char)i;
		KeySource source;
		source.key = key;
		source.joy_flags = hk.flags;
		source.cursor_dir = IsCursorDirection(key, hk.flags);
		ReleaseKeySource(source);
		hk.held = false;
	}
}
#endif//SDL_USE_JOYSTICK

// SDL events that might be consumed by Dear ImGui (keyboard/mouse) are
// buffered here during the poll loop instead of being routed immediately -
// see the big comment in Loop1() for why.
static std::vector<SDL_Event> game_input_events;

#ifdef SDL_USE_MOUSE
// Recomputes and applies OS cursor visibility from every reason it might
// need to be hidden, in one authoritative place, rather than letting each
// reason toggle SDL_ShowCursor() independently - which is exactly how a
// naive "hide it in fullscreen" would otherwise fight sdl2_mouse.cpp's own
// grab/release cursor handling (each thinking it alone owns cursor state,
// the last one to run each frame winning by accident).
//
// Hidden when either:
//  - the window has an active Kempston-mouse grab (sdl2_mouse.cpp,
//    SDL_SetWindowGrab()) - unrelated to fullscreen;
//  - fullscreen with nothing on screen for the cursor to point at: the menu
//    bar and the permanent status line aren't drawn while fullscreen - only
//    the transient message text over the picture, which is nothing to point at
//    (see EndFrame() in sdl2_desktop_imgui.cpp), and none of the floating
//    windows (Options, About, file browser) can be newly opened without the menu bar
//    to click them from - so once none of those already happen to be open (carried
//    over from before the fullscreen toggle), there is genuinely nothing
//    left to point at.
// Visible otherwise - including fullscreen with a floating window still
// open from before the toggle, so it doesn't become unreachable.
static void UpdateCursorVisibility()
{
	bool grabbed = SDL_GetWindowGrab(GetVideoWindow()) != SDL_FALSE;

	bool fullscreen = false;
	{
		xOptions::eOption<bool>* op = xOptions::eOption<bool>::Find("full screen");
		if(op)
			fullscreen = *op;
	}
	bool dialog_open = xImGui::AnyMenuDialogActive() || xImGui::FileBrowserActive();

	SDL_ShowCursor((grabbed || (fullscreen && !dialog_open)) ? SDL_DISABLE : SDL_ENABLE);
}

// Gives the mouse back to the user: the same two calls sdl2_mouse.cpp makes on Escape.
static void ReleaseMouseGrab()
{
	SDL_SetWindowGrab(GetVideoWindow(), SDL_FALSE);
	SDL_SetRelativeMouseMode(SDL_FALSE);
	xImGui::SetStatusText(xImGui::Tr("status.mouse_released"));
}
#endif//SDL_USE_MOUSE

// Everything that is derived from the emulated field rate, after it changed.
static void PaceByEmulatedFieldRate()
{
	const double hz = EmulatedFieldRateHz();
	frame_sched.SetMachineHz(hz);
	xPacing::AudioSetMachineHz(hz);
}

// One emulated frame. The machine is put on the selected emulation preset first
// (a change of the selection, between two frames) and when the preset has just
// changed everything that is derived from the field rate follows it: the frame
// scheduler, the audio controller and (fullscreen, "Native refresh") the display mode.
static void EmulateFrame()
{
	if(ApplyEmulationPreset())
	{
		PaceByEmulatedFieldRate();
		OnEmulatedFieldRateChanged();
	}
	SyncFullBorder(); // the raster the ULA draws follows the zoom mode ("fill screen", "overscan": more border)
	Handler()->OnLoop();
}

void Loop1()
{
	// Sleep out the first part of the vsync interval here, before input is
	// polled, rather than let the GL driver spin through it (and input also
	// gets sampled that much later, i.e. closer to the frame it affects).
	xPacing::FrameDelayBegin(OpSpeed() > 0 || Handler()->FullSpeed());

	game_input_events.clear();

	SDL_Event e;
	while(SDL_PollEvent(&e))
	{
		xImGui::FeedEvent(e); // accumulate raw input only, no capture-flag decision here yet

		switch(e.type)
		{
		case SDL_QUIT:
			quit = true;
			break;
		case SDL_KEYDOWN:
		case SDL_KEYUP:
#ifdef SDL_USE_MOUSE
		case SDL_MOUSEBUTTONDOWN:
		case SDL_MOUSEBUTTONUP:
		case SDL_MOUSEMOTION:
#endif//SDL_USE_MOUSE
			// Routing decision (emulator vs Dear ImGui) is deferred until
			// after xImGui::BeginFrame() below. io.WantCaptureKeyboard/Mouse
			// are only correct for *this* batch of events once ImGui has
			// processed them via NewFrame() - checking them earlier, per
			// event as it's polled, makes the very first click on a
			// still-unseen menu item read as
			// "not over the UI" and leak through to the emulator. That
			// matters here specifically because sdl2_mouse.cpp
			// has no bounds check of its own: it grabs the mouse
			// unconditionally on any click it receives while the window
			// isn't already grabbed, trusting the caller to have already
			// filtered out clicks meant for the UI.
			game_input_events.push_back(e);
			break;
#ifdef SDL_USE_JOYSTICK
		case SDL_CONTROLLERBUTTONDOWN:
		case SDL_CONTROLLERBUTTONUP:
		case SDL_CONTROLLERAXISMOTION:
		case SDL_CONTROLLERDEVICEADDED:
		case SDL_CONTROLLERDEVICEREMOVED:
			// Per-player button mapping/gameplay translation happens once a
			// frame below (see the JoystickMapper polling loop after this
			// switch) -
			// this only needs to keep GamepadBackend's raw per-device state
			// (open/closed, button/axis values) current.
			GamepadBackend().HandleControllerEvent(e);
			break;
#endif//SDL_USE_JOYSTICK
		case SDL_WINDOWEVENT:
			// Focus loss (alt-tab, and the exclusive-fullscreen mode switch of
			// "Native refresh") can swallow key-ups; nothing the user was
			// holding in the emulator may outlive it - ReleaseAllKeys() for the
			// keyboard, ResetGamepadPlayer() for what the gamepads hold, which
			// ReleaseAllKeys() does not cover.
			if(e.window.event == SDL_WINDOWEVENT_FOCUS_LOST || e.window.event == SDL_WINDOWEVENT_MINIMIZED)
			{
				ReleaseAllKeys();
#ifdef SDL_USE_JOYSTICK
				ResetGamepadPlayer(0);
				ResetGamepadPlayer(1);
#endif//SDL_USE_JOYSTICK
			}
			break;
		case SDL_DROPFILE:
			if(e.drop.file)
			{
				// The same path as File > Open: status bar text, and Quick Save
				// becomes available. A dropped unsupported file or a folder
				// just reports FAILED.
				xImGui::OpenFileWithFeedback(e.drop.file);
				SDL_free(e.drop.file);
			}
			break;
		default:
			break;
		}
	}

	xImGui::BeginFrame(); // io.WantCapture* now reflect this whole batch, incl. the events buffered above

	bool ui_want_keyboard = xImGui::WantCaptureKeyboard();
	bool ui_want_mouse = xImGui::WantCaptureMouse();
#ifdef SDL_USE_MOUSE
	// A captured mouse is the emulator's: the UI is deaf to it (see ImGuiBackend::BeginFrame()) and must not take it away
	// either - io.WantCaptureMouse can still be set by a button held or a popup open.
	if(SDL_GetWindowGrab(GetVideoWindow()) != SDL_FALSE)
		ui_want_mouse = false;
#endif//SDL_USE_MOUSE
	for(size_t i = 0; i < game_input_events.size(); ++i)
	{
		SDL_Event& ge = game_input_events[i];
		switch(ge.type)
		{
		case SDL_KEYDOWN:
			if(!ui_want_keyboard)
			{
#ifdef SDL_USE_MOUSE
				// ProcessKey() -> PreProcessKey() -> ProcessMouseGrab() is
				// where Escape releases the grab. That path has no grab-change
				// notification of its own (the mouse-event case below derives
				// its message around ProcessMouse()), so the status message
				// would otherwise stay at "Mouse captured".
				const bool was_grabbed = SDL_GetWindowGrab(GetVideoWindow()) != SDL_FALSE;
				ProcessKey(ge);
				if(was_grabbed && SDL_GetWindowGrab(GetVideoWindow()) == SDL_FALSE)
					xImGui::SetStatusText(xImGui::Tr("status.mouse_released"));
#else
				ProcessKey(ge);
#endif//SDL_USE_MOUSE
			}
			break;
		case SDL_KEYUP:
			// Always, even while the UI has the keyboard: a key-up can only
			// release a key ProcessKey() pressed earlier (it keeps track), so
			// it is harmless otherwise - while dropping it left that key
			// pressed in the emulator for good if the UI grabbed the keyboard
			// between the key's down and up.
			ProcessKey(ge);
			break;
#ifdef SDL_USE_MOUSE
		case SDL_MOUSEBUTTONDOWN:
		case SDL_MOUSEBUTTONUP:
			if(!ui_want_mouse)
			{
				// The file browser stays open through an outside click (see CloseMenuDialogs()), and with it open the
				// mouse is not captured: that would hide the pointer the browser needs, and leave it unreachable.
				if(ge.type == SDL_MOUSEBUTTONDOWN && xImGui::FileBrowserActive() && SDL_GetWindowGrab(GetVideoWindow()) == SDL_FALSE)
					break;
				// A click that lands on the running emulator view while
				// About/Options is still open elsewhere is a clear "I want
				// to interact with the game now" signal - honour that by
				// dismissing the open dialog(s) instead of also letting
				// this same click reach sdl2_mouse.cpp's Kempston-mouse
				// grab below, which would otherwise hide/capture the
				// cursor while leaving the dialog visible but unreachable
				// until Escape. Only the button-down needs this: with
				// nothing grabbed, the matching button-up falls through to
				// ProcessMouse() same as always, where its own
				// SDL_GetWindowGrab() check makes it a no-op.
				if(ge.type == SDL_MOUSEBUTTONDOWN && xImGui::AnyMenuDialogActive())
				{
					xImGui::CloseMenuDialogs();
					break;
				}
				// sdl2_mouse.cpp has no grab-change notification of its
				// own, so the "Mouse captured/released" status message is
				// derived here from the grab state before/after the call
				// that might change it.
				SDL_Window* win = GetVideoWindow();
				bool grabbed_before = SDL_GetWindowGrab(win) != SDL_FALSE;
				ProcessMouse(ge);
				bool grabbed_after = SDL_GetWindowGrab(win) != SDL_FALSE;
				if(grabbed_after != grabbed_before)
					xImGui::SetStatusText(grabbed_after ? xImGui::Tr("status.mouse_captured") : xImGui::Tr("status.mouse_released"));
			}
			break;
		case SDL_MOUSEMOTION:
			if(!ui_want_mouse)
				ProcessMouse(ge);
			break;
#endif//SDL_USE_MOUSE
		default:
			break;
		}
	}

#ifdef SDL_USE_MOUSE
	// A dialog open while the mouse is captured (it can only have been opened from the keyboard: the menu bar cannot be
	// clicked while the mouse is captured) could not be reached with the mouse - the UI is deaf to a captured one. So
	// opening a dialog hands the mouse back.
	if(SDL_GetWindowGrab(GetVideoWindow()) != SDL_FALSE && (xImGui::AnyMenuDialogActive() || xImGui::FileBrowserActive()))
		ReleaseMouseGrab();

	// After this frame's input is fully settled (including any fullscreen
	// toggle from a shortcut just above, and any grab change from the
	// ProcessMouse() calls above) - see UpdateCursorVisibility()'s own
	// comment for why this one call is the only thing allowed to touch
	// SDL_ShowCursor().
	UpdateCursorVisibility();
#endif//SDL_USE_MOUSE

#ifdef SDL_USE_JOYSTICK
	// Per-player gamepad -> ZX-keyboard translation, once a frame.
	// Profiles are re-read from xOptions every frame rather than cached:
	// parsing a short string is free next to everything else this loop
	// already does each frame, and it means the Options dialog's OK handler
	// doesn't need to separately poke this file to pick up a change.
	for(int player = 0; player < 2; ++player)
	{
		JoystickProfile profile;
		DeserializeProfile(OpJoystickMappingData(player), profile);
		profile.device_key = ResolveProfileKey(profile.device_key, OpHostGamepadDevice(player));

		std::vector<JoystickMapper::EmulatedKeyEvent> key_events;
		if(profile.IsEnabled())
		{
			GamepadBackend().RefreshDeviceState(profile.device_key);
			const GamepadState& state = GamepadBackend().GetState(profile.device_key);
			key_events = joystick_mapper.ProcessEvent(profile, player, state);
		}
		else
		{
			// Device just vanished for this player (unplugged, or its GUID no
			// longer resolves to a live one) - release anything still held so
			// it doesn't get stuck down. See ReleaseAll()'s comment.
			key_events = joystick_mapper.ReleaseAll(player);
		}

		// The joystick type may be switched while a button/stick is held. The
		// release must then still undo the ZX key that the press actually
		// produced (Cursor '5' vs QAOP 'O'...), so the flags a key went down
		// with are remembered per player and key, as ProcessKey() does for the
		// keyboard.
		for(const auto& ke : key_events)
		{
			GamepadHeldKey& hk = gamepad_held[player][(unsigned char)ke.key];
			KeySource source;
			source.key = ke.key;
			if(ke.is_down)
			{
				source.joy_flags = OpJoyKeyFlags();
				hk.held = true;
				hk.flags = source.joy_flags;
			}
			else
			{
				source.joy_flags = hk.held ? hk.flags : OpJoyKeyFlags();
				hk.held = false;
			}
			source.cursor_dir = IsCursorDirection(ke.key, source.joy_flags);
			if(ke.is_down)
				PressKeySource(source);
			else
				ReleaseKeySource(source);
		}
	}
#endif//SDL_USE_JOYSTICK

	// How many emulated frames this present gets. At a display running at the
	// machine's rate (or a multiple of it) that is exactly one every N presents;
	// on any other display a clock releases them, 1 1 1 1 2 on a 60 Hz one. Fast
	// forward and fast tape loading are exempt: one frame per present, as ever.
	{
		const bool bypass = OpSpeed() > 0 || Handler()->FullSpeed();
		// The clean signal for the scheduler is the wall-clock time of the
		// previous present (right after SDL_GL_SwapWindow() returned), stored
		// by OnPresent(). Using it - rather than NowSeconds() here, which is
		// polluted by event handling, ImGui setup and audio lock - lets the
		// scheduler measure the display's real refresh rate and lock to it.
		const double now = xPacing::LastPresentTime();
		int steps = frame_sched.Steps(now, bypass);
		// The audio mixer ran empty (a pause, a stall, the end of a tape load):
		// one frame more per present until its cushion is back, instead of seconds
		// of dropouts while the controller slowly rebuilds it.
		const bool refill = !bypass && xPacing::AudioRefillWanted();
		if(refill && steps < xPacing::FrameScheduler::kMaxSteps)
			++steps;
		const int frame_before = Handler()->VideoFrame();
		for(int i = 0; i < steps; ++i)
			EmulateFrame();
		if(refill && Handler()->VideoFrame() != frame_before) // frames really were emulated
			xPacing::AudioRefillDone();
	}
	UpdateScreen(); // DrawGL() + xImGui::EndFrame() (draws the menu/About/toast + Render) + SwapWindow
	UpdateAudio();
}

void Loop()
{
	// The machine runs at the field rate of the selected emulation preset - 50.000
	// frames per second by default (see the comment above EmulatedFieldRateHz()
	// in sdl2_desktop_video.cpp), and it may change between iterations (see
	// ApplyEmulationPreset() below). How many emulated
	// frames each iteration gets is decided in Loop1() by frame_sched, from the
	// real time between iterations, and audio follows the machine, not the
	// other way round (platform/sdl2/sdl2_audio.cpp).
	//
	// Iterations are meant to be paced by vsync: SDL_GL_SwapWindow() in Loop1()
	// blocks for one display refresh (SDL_GL_SetSwapInterval(1) in
	// sdl2_desktop_video.cpp's InitVideo()). The wait below is only a safety net
	// for when it doesn't (a driver that ignores the swap interval, a minimized
	// window): it stops the loop from spinning faster than 1/0.9 of the
	// display's nominal rate.
	eTick last_tick;
	last_tick.SetCurrent();
	int floor_ms = 15;
	int iteration = 0;
	PaceByEmulatedFieldRate();
	while(!quit)
	{
		for(int i = OpSpeed(); --i >= 0;)
			EmulateFrame();
		Loop1();
		if((iteration++ & 63) == 0)
		{
			const int hz = DisplayNominalHz();
			floor_ms = (hz > 0) ? (int)(900.0 / hz) : 15;
			if(floor_ms < 3) floor_ms = 3;
			if(floor_ms > 15) floor_ms = 15;
		}
		while(last_tick.Passed().Ms() < floor_ms)
		{
			SDL_Delay(1);
		}
		last_tick.SetCurrent();
		if(OpQuit())
			quit = true;
	}
}

}
//namespace xPlatform

int main(int argc, char* argv[])
{
	if(!xPlatform::Init())
	{
		xPlatform::Done();
		return -1;
	}
	if(argc > 1)
		xPlatform::xImGui::OpenFileWithFeedback(argv[1]);
	xPlatform::Loop();
	xPlatform::Done();
	return 0;
}

#endif//USE_SDL2_DESKTOP
