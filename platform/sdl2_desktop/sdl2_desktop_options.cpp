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
//  platform/sdl2_desktop/sdl2_desktop_options.cpp
//
//  Options dialog - 7 tabs (Appearance / Emulation / Audio / Video / Input / Gamepads /
//  Disk Drives)
//  as an ImGui overlay. Tab list is a manual left-side selectable list
//  rather than ImGui's own top tab bar, so the tab captions read the same
//  way as in the classic dialog.
//
//  Buffered-until-OK model: OpenOptionsDialog() snapshots every option into
//  local state when the dialog opens; every widget below reads/writes that
//  local snapshot, not xOptions directly; OK commits it all via Set()+Apply();
//  Cancel discards it. The per-tab "Restore Defaults" buttons only touch the
//  local snapshot too.
//
//  Gamepad capture/device-list state is a distinct concern from the rest of
//  the dialog's buffered settings - it has its own GamepadMappingPanel class
//  further down, which OptionsDialog owns as a member rather than folding
//  into itself.
//
//  Gamepads tab: GUID-identified device combo + live capture-by-input, using
//  sdl2_desktop_gamepad.h. No separate timer is needed for either the
//  capture poll or the device-hotplug poll: this whole dialog already
//  redraws every real frame (see sdl2_desktop.cpp's single-threaded loop),
//  so both are just checked once per GamepadMappingPanel::Draw() call.
// =============================================================================

#include "../platform.h"

#ifdef USE_SDL2_DESKTOP

#include <SDL.h>
#include <cstring>
#include <cstdio>
#include "imgui.h"
#include "imgui_shared.h"
#include "sdl2_desktop_gamepad.h"
#include "sdl2_desktop_input.h"
#include "sdl2_desktop_emulation.h"
#include "../../tools/options.h"
#include "../../options_common.h"

#ifndef DEFAULT_LIGHTWEIGHT_SHADER
#define DEFAULT_LIGHTWEIGHT_SHADER false   // (normally defined with the other DEFAULT_* values)
#endif

namespace xPlatform
{
namespace xImGui
{

namespace {

// Values of OptionsDialog::m_active_tab; the order matches tab_names[] in
// OptionsDialog::Draw(). (The Gamepads tab is only in the list when
// SDL_USE_JOYSTICK is defined, so only that entry is ever referenced by
// name; everything else treats m_active_tab as a plain list index.)
enum class EOptionsTab { Appearance, Emulation, Audio, Video, Input, Gamepads, Drives };

#ifdef SDL_USE_JOYSTICK

JoystickProfile LoadProfileFromOptions(int player_idx)
{
	JoystickProfile profile;
	DeserializeProfile(OpJoystickMappingData(player_idx), profile);
	profile.device_key = ResolveProfileKey(profile.device_key, OpHostGamepadDevice(player_idx));
	return profile;
}

void SaveProfileToOptions(int player_idx, const JoystickProfile& profile)
{
	OpJoystickMappingData(player_idx, SerializeProfile(profile));
}

// ---------------------------------------------------------------------------
// GamepadMappingPanel - the Gamepads tab's own state and drawing: device
// enumeration, per-player profiles, and the live capture-by-input flow. A
// distinct concern from the rest of OptionsDialog's buffered settings (see
// the file comment above), so it's its own class rather than more fields
// and methods on OptionsDialog itself; OptionsDialog owns one as a member.
// ---------------------------------------------------------------------------

class GamepadMappingPanel
{
public:
	// Snapshots both players' profiles from xOptions and refreshes the
	// device list - called when the dialog opens.
	void Load()
	{
		for(int i = 0; i < 2; ++i)
		{
			m_profiles[i] = LoadProfileFromOptions(i);
			m_loaded_profiles[i] = m_profiles[i];
		}
		RefreshDeviceList();
		StopCapture();
	}

	// Writes both players' profiles back to xOptions - called from OK.
	void Commit()
	{
		for(int i = 0; i < 2; ++i)
		{
			// The mapping of this player changed: let go of what the old one
			// held before the new one starts producing events, otherwise a
			// direction or a fire button held across the change stays down.
			if(SerializeProfile(m_loaded_profiles[i]) != SerializeProfile(m_profiles[i]))
				ResetGamepadPlayer(i);

			SaveProfileToOptions(i, m_profiles[i]);
			if(!m_profiles[i].device_key.empty())
				GamepadBackend().RefreshDeviceState(m_profiles[i].device_key);
			m_loaded_profiles[i] = m_profiles[i];
		}
	}

	void StopCapture()
	{
		m_capturing_player = -1;
	}

	// Draws both player panes and the Restore Defaults button - called once
	// per frame while the Gamepads tab is selected.
	void Draw()
	{
		PollCapture();
		PollDeviceChanges();

		float half_w = ImGui::GetContentRegionAvail().x * 0.5f - 8.0f;
		ImGui::BeginChild("##p1", ImVec2(half_w, 260), true);
		DrawPlayerSection(0);
		ImGui::EndChild();
		ImGui::SameLine();
		ImGui::BeginChild("##p2", ImVec2(half_w, 260), true);
		DrawPlayerSection(1);
		ImGui::EndChild();

		ImGui::Spacing();
		if(ImGui::Button(Tr("gamepad.restore_defaults")))
		{
			StopCapture();
			for(int i = 0; i < 2; ++i)
				m_profiles[i] = JoystickProfile();
			RefreshDeviceList();
		}
		ItemTooltip("tip.gamepad.restore_defaults");
	}

private:
	JoystickProfile m_profiles[2];
	// The profiles as the dialog read them: the mapping that can be holding
	// keys right now, as opposed to m_profiles, which is being edited.
	JoystickProfile m_loaded_profiles[2];
	std::vector<WxGamepadBackend::DeviceInfo> m_devices;
	int m_capturing_player = -1;
	EEmulatedJoystickInput m_capturing_input = EEmulatedJoystickInput::UP;

	void RefreshDeviceList()
	{
		m_devices = GamepadBackend().EnumerateDevices();
		for(int player = 0; player < 2; ++player)
			if(PlayerHasDevice(player))
				GamepadBackend().RefreshDeviceState(m_profiles[player].device_key);
	}

	// Whether the player's device (identified by key) is in the current
	// device list snapshot, i.e. plugged in.
	bool PlayerHasDevice(int player_idx) const
	{
		const std::string& key = m_profiles[player_idx].device_key;
		if(key.empty())
			return false;
		for(const auto& dev : m_devices)
			if(dev.key == key)
				return true;
		return false;
	}

	// Controllers of the same model report the same name; when more than one
	// of them is plugged in, number them so the list can tell them apart.
	std::string DeviceLabel(const WxGamepadBackend::DeviceInfo& dev) const
	{
		int same_model = 0;
		for(const auto& d : m_devices)
			if(d.guid == dev.guid)
				++same_model;
		if(same_model < 2)
			return dev.name;
		return dev.name + " (" + std::to_string(dev.ordinal) + ")";
	}

	// If the assigned device is not connected, show a short placeholder
	// instead of stale mapping data that belongs to a different controller.
	const char* MappingLabelText(int player_idx, EEmulatedJoystickInput input) const
	{
		if(!PlayerHasDevice(player_idx))
			return Tr("gamepad.no_device");

		auto it = m_profiles[player_idx].input_map.find(input);
		if(it == m_profiles[player_idx].input_map.end())
			return Tr("gamepad.not_set");
		return SourceTypeDisplayString(it->second.source_type);
	}

	void StartCapture(int player_idx, EEmulatedJoystickInput input)
	{
		m_capturing_player = player_idx;
		m_capturing_input = input;
	}

	// Checked once per frame while a capture is pending, at the main
	// loop's own frame rate.
	void PollCapture()
	{
		if(m_capturing_player < 0)
			return;

		if(!PlayerHasDevice(m_capturing_player))
			return; // nothing plugged in for this player - nothing to capture from yet

		const std::string& assigned = m_profiles[m_capturing_player].device_key;
		GamepadBackend().RefreshDeviceState(assigned);
		const GamepadState& s = GamepadBackend().GetState(assigned);

		struct Check { EHostSourceType type; bool active; };
		const Check checks[] = {
			{EHostSourceType::BUTTON_A, s.a}, {EHostSourceType::BUTTON_B, s.b},
			{EHostSourceType::BUTTON_X, s.x}, {EHostSourceType::BUTTON_Y, s.y},
			{EHostSourceType::BUTTON_BACK, s.back}, {EHostSourceType::BUTTON_START, s.start},
			{EHostSourceType::BUTTON_LEFTSTICK, s.leftstick}, {EHostSourceType::BUTTON_RIGHTSTICK, s.rightstick},
			{EHostSourceType::BUTTON_LEFTSHOULDER, s.leftshoulder}, {EHostSourceType::BUTTON_RIGHTSHOULDER, s.rightshoulder},
			{EHostSourceType::HAT_UP, s.IsHatUp()}, {EHostSourceType::HAT_DOWN, s.IsHatDown()},
			{EHostSourceType::HAT_LEFT, s.IsHatLeft()}, {EHostSourceType::HAT_RIGHT, s.IsHatRight()},
			{EHostSourceType::AXIS_LEFT_X_POS, s.GetAxisWithDeadzone(s.leftX) > 0.5f},
			{EHostSourceType::AXIS_LEFT_X_NEG, s.GetAxisWithDeadzone(s.leftX) < -0.5f},
			{EHostSourceType::AXIS_LEFT_Y_POS, s.GetAxisWithDeadzone(s.leftY) > 0.5f},
			{EHostSourceType::AXIS_LEFT_Y_NEG, s.GetAxisWithDeadzone(s.leftY) < -0.5f},
			{EHostSourceType::AXIS_RIGHT_X_POS, s.GetAxisWithDeadzone(s.rightX) > 0.5f},
			{EHostSourceType::AXIS_RIGHT_X_NEG, s.GetAxisWithDeadzone(s.rightX) < -0.5f},
			{EHostSourceType::AXIS_RIGHT_Y_POS, s.GetAxisWithDeadzone(s.rightY) > 0.5f},
			{EHostSourceType::AXIS_RIGHT_Y_NEG, s.GetAxisWithDeadzone(s.rightY) < -0.5f},
			{EHostSourceType::TRIGGER_LEFT, s.triggerLeft > 0.5f},
			{EHostSourceType::TRIGGER_RIGHT, s.triggerRight > 0.5f},
		};
		for(const auto& c : checks)
		{
			if(!c.active)
				continue;
			JoystickMappingEntry entry;
			entry.source_type = c.type;
			if(c.type >= EHostSourceType::AXIS_LEFT_X_POS && c.type <= EHostSourceType::TRIGGER_RIGHT)
				entry.threshold = 0.5f;
			m_profiles[m_capturing_player].input_map[m_capturing_input] = entry;
			StopCapture();
			return;
		}
	}

	// True if the set of connected controllers changed since the last
	// RefreshDeviceList() call (compares m_devices against a fresh
	// enumeration). Used by PollDeviceChanges() to avoid rebuilding the
	// comboboxes - and disturbing whatever the user is doing with them -
	// every single frame when nothing actually changed.
	bool DeviceListChanged() const
	{
		auto current = GamepadBackend().EnumerateDevices();
		if(current.size() != m_devices.size()) return true;
		for(size_t i = 0; i < current.size(); ++i) {
			if(current[i].key != m_devices[i].key || current[i].name != m_devices[i].name) {
				return true;
			}
		}
		return false;
	}

	// Live hot-plug detection: called every frame while the Gamepads tab is
	// visible (see Draw() - this is only ever reached while that's true, so
	// no separate open/active-tab guard is needed here), but only does real
	// work roughly once a second. Notifies when a controller was plugged in
	// or unplugged
	// since the last check, and refreshes the device list if so - without
	// the user having to close and reopen the dialog to see the new device.
	// Keeps running during an active capture too: if the capturing player
	// has no device assigned yet, a controller that appears mid-capture is
	// auto-assigned to them so pressing Capture before plugging anything in
	// still works - but only when exactly one new device appeared; if
	// that's ambiguous, or if the device the capturing player already had
	// gets unplugged mid-capture, the capture is cancelled rather than
	// guessing or being left stuck forever.
	void PollDeviceChanges()
	{
		static Uint32 last_device_poll_ms = 0;
		Uint32 now = SDL_GetTicks();
		if (now - last_device_poll_ms < 1000)
			return;
		last_device_poll_ms = now;

		if (!DeviceListChanged())
			return;

		std::vector<WxGamepadBackend::DeviceInfo> old_devices = m_devices;
		RefreshDeviceList();

		if (m_capturing_player < 0) return;
		JoystickProfile& capturing_profile = m_profiles[m_capturing_player];

		if (capturing_profile.device_key.empty()) {
			// No device was assigned to the capturing player at all (combo
			// still on "None"). If exactly one new controller appeared,
			// assign it and let the capture carry on waiting for the actual
			// button press - this is what makes "press Capture, then plug
			// the controller in" work. If none appeared (something
			// unrelated changed in the device set) or more than one
			// appeared at once, there's nothing safe to guess: cancel the
			// capture rather than silently binding it to a possibly wrong
			// device, or leaving it stuck forever waiting on nothing.
			const WxGamepadBackend::DeviceInfo* new_device = nullptr;
			int new_count = 0;

			for (const auto& dev : m_devices) {
				bool is_new = true;
				for (const auto& old_dev : old_devices) {
					if (old_dev.key == dev.key) { is_new = false; break; }
				}
				if (!is_new) continue;
				++new_count;
				if (new_count == 1) new_device = &dev;
			}

			if (new_count == 1) {
				capturing_profile.device_key = new_device->key;
				GamepadBackend().RefreshDeviceState(new_device->key);
			} else {
				StopCapture();
			}
		} else if (!PlayerHasDevice(m_capturing_player)) {
			// A device *was* assigned, but RefreshDeviceList() just
			// couldn't find it among the currently connected devices - it
			// was unplugged mid-capture. The capture can never complete
			// against a device that isn't there; cancel it instead of
			// leaving the button stuck showing "Capturing..." forever.
			StopCapture();
		}
		// else: still capturing against a device that's still connected -
		// nothing to do, PollCapture() keeps polling it normally.
	}

	void DrawPlayerSection(int player_idx)
	{
		ImGui::PushID(player_idx);
		const std::string header = TrFormat("gamepad.player_n", {std::to_string(player_idx + 1)});
		ImGui::SeparatorText(header.c_str());

		// Device combo: "None" + every currently connected SDL_GameController.
		int selection = 0;
		for(size_t i = 0; i < m_devices.size(); ++i)
			if(m_devices[i].key == m_profiles[player_idx].device_key)
				{ selection = (int)i + 1; break; }
		const std::string preview_label = selection == 0 ? std::string() : DeviceLabel(m_devices[selection - 1]);
		const char* preview = selection == 0 ? Tr("gamepad.device_none") : preview_label.c_str();
		ImGui::SetNextItemWidth(-1.0f);
		if(ImGui::BeginCombo("##device", preview))
		{
			bool sel_none = (selection == 0);
			if(ImGui::Selectable(Tr("gamepad.device_none"), sel_none))
			{
				m_profiles[player_idx].device_key.clear();
			}
			for(size_t i = 0; i < m_devices.size(); ++i)
			{
				bool sel = ((int)i + 1 == selection);
				ImGui::PushID((int)i);
				if(ImGui::Selectable(DeviceLabel(m_devices[i]).c_str(), sel))
				{
					m_profiles[player_idx].device_key = m_devices[i].key;
					GamepadBackend().RefreshDeviceState(m_devices[i].key);
				}
				if(sel) ImGui::SetItemDefaultFocus();
				ImGui::PopID();
			}
			ImGui::EndCombo();
		}
		ItemTooltip("tip.gamepad.device");

		ImGui::Spacing();
		static const EEmulatedJoystickInput inputs[6] = {
			EEmulatedJoystickInput::UP, EEmulatedJoystickInput::DOWN,
			EEmulatedJoystickInput::LEFT, EEmulatedJoystickInput::RIGHT,
			EEmulatedJoystickInput::FIRE1, EEmulatedJoystickInput::FIRE2
		};
		static const char* input_names[6] = {
			"gamepad.input.up", "gamepad.input.down", "gamepad.input.left",
			"gamepad.input.right", "gamepad.input.fire1", "gamepad.input.fire2"
		};

		if(ImGui::BeginTable("##mapping", 3, ImGuiTableFlags_SizingFixedFit))
		{
			for(int i = 0; i < 6; ++i)
			{
				ImGui::TableNextRow();
				ImGui::TableSetColumnIndex(0);
				ImGui::TextUnformatted(Tr(input_names[i]));
				ImGui::TableSetColumnIndex(1);
				ImGui::TextUnformatted(MappingLabelText(player_idx, inputs[i]));
				ImGui::TableSetColumnIndex(2);
				ImGui::PushID(i);
				bool capturing = (m_capturing_player == player_idx && m_capturing_input == inputs[i]);
				bool no_device = !PlayerHasDevice(player_idx);

				if(capturing)
				{
					ImGui::BeginDisabled();
					ImGui::Button(Tr("gamepad.capturing"));
					ImGui::EndDisabled();
					ItemTooltip("tip.gamepad.capturing");
				}
				else if(no_device)
				{
					ImGui::BeginDisabled();
					ImGui::Button(Tr("gamepad.capture"));
					ImGui::EndDisabled();
					ItemTooltip("tip.gamepad.capture");
				}
				else
				{
					if(ImGui::Button(Tr("gamepad.capture")))
						StartCapture(player_idx, inputs[i]);
					ItemTooltip("tip.gamepad.capture");
				}
				ImGui::PopID();
			}
			ImGui::EndTable();
		}
		ImGui::PopID();
	}
};

#endif//SDL_USE_JOYSTICK

// ---------------------------------------------------------------------------
// Small layout helper: label + slider + live value on one row. Stateless, so
// it stays a free function rather than an OptionsDialog method.
//
// Takes a translation *key*, not already-translated text: the slider's own
// ImGui id is built from that same string (see the "##" below - unlike
// "###" elsewhere in this file, a plain "##" still folds the text before it
// into the id hash, it just isn't displayed), so if the visible label were
// passed straight through, the slider's id would change every time the
// active language changed. Untranslated keys never change, so the id
// stays stable across a live language switch.
// ---------------------------------------------------------------------------

void SliderRow(const char* label_key, int* value, int lo, int hi, const char* value_fmt_is_percent, const char* tooltip_key)
{
	ImGui::TextUnformatted(Tr(label_key));
	ImGui::SetNextItemWidth(220.0f);
	ImGui::SliderInt((std::string("##") + label_key).c_str(), value, lo, hi, value_fmt_is_percent);
	ItemTooltip(tooltip_key);
}

// ---------------------------------------------------------------------------
// OptionsDialog - owns every piece of the dialog's buffered state (see the
// file comment above) and every function that reads or writes it. Only one
// instance of this ever exists (g_dialog below); imgui_shared.h's four
// free functions (OpenOptionsDialog/CloseOptionsDialog/DrawOptionsDialog/
// OptionsDialogActive) are thin facades over it.
// ---------------------------------------------------------------------------

class OptionsDialog
{
public:
	void Open();
	void Close();
	void Draw();
	bool IsOpen() const { return m_open; }

private:
	bool m_open = false;
	int m_active_tab = 0; // see EOptionsTab / tab_names[] in Draw()

	int m_sound_chip = SC_AY;
	int m_ay_stereo = AS_ABC;

	bool m_gigascreen = false;
	bool m_scanlines = false;
	bool m_pal_effects = true;
	int m_pal_strength = 50;
	int m_beam_spread = 30;
	bool m_lightweight_shader = DEFAULT_LIGHTWEIGHT_SHADER;
	bool m_soft_pixels = DEFAULT_SOFT_PIXELS;
	int m_mask_scale = 1;
	bool m_prefer_pal_refresh = false;
	int m_theme_mode = (int)eThemeMode::Auto; // index into theme_keys[] in DrawAppearanceTab()
	int m_emu_preset = 0; // index into the emulation presets (sdl2_desktop_emulation.h); 0 is the default entry

	int m_joystick = J_KEMPSTON;

	int m_drive = D_A;

#ifdef SDL_USE_JOYSTICK
	GamepadMappingPanel m_gamepad;
#endif//SDL_USE_JOYSTICK

	void LoadCurrentSettings();
	void CommitToOptions();

	void DrawAppearanceTab();
	void DrawEmulationTab();
	void DrawAudioTab();
	void DrawVideoTab();
	void DrawInputTab();
	void DrawDriveTab();
#ifdef SDL_USE_JOYSTICK
	void DrawGamepadsTab();
#endif//SDL_USE_JOYSTICK
};

void OptionsDialog::LoadCurrentSettings()
{
	xOptions::eOption<int>* op;
	xOptions::eOption<bool>* opb;

	op = xOptions::eOption<int>::Find("sound chip");   if(op) m_sound_chip = *op;
	op = xOptions::eOption<int>::Find("ay stereo");    if(op) m_ay_stereo = *op;

	opb = xOptions::eOption<bool>::Find("gigascreen");   if(opb) m_gigascreen = *opb;
	opb = xOptions::eOption<bool>::Find("scanlines");    if(opb) m_scanlines = *opb;
	opb = xOptions::eOption<bool>::Find("pal effects");  if(opb) m_pal_effects = *opb;
	op = xOptions::eOption<int>::Find("pal strength");   if(op) m_pal_strength = *op;
	op = xOptions::eOption<int>::Find("beam spread");    if(op) m_beam_spread = *op;
	opb = xOptions::eOption<bool>::Find("lightweight shader"); m_lightweight_shader = opb ? (bool)*opb : DEFAULT_LIGHTWEIGHT_SHADER;
	opb = xOptions::eOption<bool>::Find("soft pixels"); m_soft_pixels = opb ? (bool)*opb : DEFAULT_SOFT_PIXELS;
	op = xOptions::eOption<int>::Find("mask scale");     m_mask_scale = op ? *op : DEFAULT_MASK_SCALE;
	opb = xOptions::eOption<bool>::Find("Prefer PAL refresh"); m_prefer_pal_refresh = opb ? (bool)*opb : DEFAULT_PAL_REFRESH_RATE;

	m_theme_mode = (int)GetThemeMode();
	m_emu_preset = SelectedEmulationPreset();

	m_drive = OpDrive();
	m_joystick = OpJoystick();
}

void OptionsDialog::CommitToOptions()
{
	xOptions::eOption<int>* op;
	xOptions::eOption<bool>* opb;

	op = xOptions::eOption<int>::Find("sound chip"); if(op) { op->Set(m_sound_chip); op->Apply(); }
	op = xOptions::eOption<int>::Find("ay stereo");  if(op) { op->Set(m_ay_stereo); op->Apply(); }
	op = xOptions::eOption<int>::Find("drive");      if(op) { op->Set(m_drive); op->Apply(); }
	op = xOptions::eOption<int>::Find("joystick");   if(op) { op->Set(m_joystick); op->Apply(); }

	opb = xOptions::eOption<bool>::Find("gigascreen");  if(opb) { opb->Set(m_gigascreen); opb->Apply(); }
	opb = xOptions::eOption<bool>::Find("scanlines");   if(opb) { opb->Set(m_scanlines); opb->Apply(); }
	opb = xOptions::eOption<bool>::Find("pal effects"); if(opb) { opb->Set(m_pal_effects); opb->Apply(); }
	op = xOptions::eOption<int>::Find("pal strength");  if(op) { op->Set(m_pal_strength); op->Apply(); }
	op = xOptions::eOption<int>::Find("beam spread");   if(op) { op->Set(m_beam_spread); op->Apply(); }
	opb = xOptions::eOption<bool>::Find("lightweight shader"); if(opb) { opb->Set(m_lightweight_shader); opb->Apply(); }
	opb = xOptions::eOption<bool>::Find("soft pixels"); if(opb) { opb->Set(m_soft_pixels); opb->Apply(); }
	op = xOptions::eOption<int>::Find("mask scale");    if(op) { op->Set(m_mask_scale); op->Apply(); }
	opb = xOptions::eOption<bool>::Find("Prefer PAL refresh"); if(opb) { opb->Set(m_prefer_pal_refresh); opb->Apply(); }

	SetThemeMode((eThemeMode)m_theme_mode);
	// Only the choice is stored here; the main loop pushes it into the emulated
	// machine between frames (ApplyEmulationPreset()).
	SelectEmulationPreset(m_emu_preset);

#ifdef SDL_USE_JOYSTICK
	m_gamepad.Commit();
#endif//SDL_USE_JOYSTICK
}

// ---------------------------------------------------------------------------
// Tabs
// ---------------------------------------------------------------------------

void OptionsDialog::DrawAppearanceTab()
{
	// The UI's own colour scheme - how the menus and dialogs are drawn, not
	// the emulated picture. It now has a tab of its own (the first one, since
	// it is what the user sees before anything else). Labels go through Tr()
	// at draw time; the list is indexed by eThemeMode, so keep the order in
	// step with it.
	ImGui::SeparatorText(Tr("options.appearance.ui_theme"));
	static const char* const theme_keys[] = {
		"options.appearance.ui_theme.auto", "options.appearance.ui_theme.light", "options.appearance.ui_theme.dark" };
	const int theme_count = (int)(sizeof(theme_keys) / sizeof(theme_keys[0]));
	ImGui::SetNextItemWidth(160.0f);
	if(ImGui::BeginCombo("##ui_theme", Tr(theme_keys[m_theme_mode >= 0 && m_theme_mode < theme_count ? m_theme_mode : 0])))
	{
		for(int i = 0; i < theme_count; ++i)
		{
			bool sel = (i == m_theme_mode);
			if(ImGui::Selectable(Tr(theme_keys[i]), sel)) m_theme_mode = i;
			if(sel) ImGui::SetItemDefaultFocus();
		}
		ImGui::EndCombo();
	}
	ItemTooltip("tip.options.appearance.ui_theme");

	ImGui::Spacing();
	ImGui::Spacing();
	if(ImGui::Button(Tr("options.appearance.restore_defaults")))
		m_theme_mode = (int)eThemeMode::Auto;
	ItemTooltip("tip.options.appearance.restore_defaults");
}

void OptionsDialog::DrawEmulationTab()
{
	// Emulation *speed*: the CPU clock and the video frame timing of a known
	// computer. It changes how fast the emulated machine runs and nothing else -
	// not the ROMs, not the memory model (Device -> Mode 48k), not the hardware
	// behaviour - so it is not an emulation of that computer, and the note below
	// the combo says so. The figures of each entry are in its tooltip (and in
	// the tooltip of the combo, for the selected one).
	ImGui::SeparatorText(Tr("options.emulation.speed_header"));
	ImGui::TextUnformatted(Tr("options.emulation.speed_preset"));

	const int count = EmulationPresetCount();
	const int cur = (m_emu_preset >= 0 && m_emu_preset < count) ? m_emu_preset : 0;
	char details[512];

	ImGui::SetNextItemWidth(260.0f);
	if(ImGui::BeginCombo("##emu_preset", EmulationPresetName(EmulationPreset(cur))))
	{
		for(int i = 0; i < count; ++i)
		{
			const eEmulationPreset& p = EmulationPreset(i);
			const bool sel = (i == cur);
			if(ImGui::Selectable(EmulationPresetName(p), sel)) m_emu_preset = i;
			if(sel) ImGui::SetItemDefaultFocus();
			if(TooltipDue(ImGui::IsItemHovered()))
			{
				EmulationPresetDetails(p, details, sizeof(details));
				ImGui::SetTooltip("%s", details);
			}
		}
		ImGui::EndCombo();
	}
	if(TooltipDue(ImGui::IsItemHovered()))
	{
		EmulationPresetDetails(EmulationPreset(cur), details, sizeof(details));
		ImGui::SetTooltip("%s\n\n%s", Tr("tip.options.emulation.speed_preset"), details);
	}

	ImGui::Spacing();
	ImGui::TextWrapped("%s", Tr("options.emulation.speed_note"));
	ImGui::Spacing();
	ImGui::TextWrapped("%s", Tr("options.emulation.speed_reset_note"));

	ImGui::Spacing();
	ImGui::Spacing();
	if(ImGui::Button(Tr("options.emulation.restore_defaults")))
		m_emu_preset = 0;
	ItemTooltip("tip.options.emulation.restore_defaults");
}

void OptionsDialog::DrawAudioTab()
{
	ImGui::SeparatorText(Tr("options.audio.sound_chip"));
	ImGui::RadioButton("AY-3-8910", &m_sound_chip, SC_AY);
	ItemTooltip("tip.options.audio.ay");
	ImGui::RadioButton("YM2149F", &m_sound_chip, SC_YM);
	ItemTooltip("tip.options.audio.ym");

	ImGui::Spacing();
	ImGui::SeparatorText(Tr("options.audio.stereo_mode"));
	// ABC/ACB/.../Mono are the established, universal names for these AY
	// channel-routing modes across the ZX Spectrum scene (same reasoning as
	// leaving "AY-3-8910"/"Kempston" untranslated below) - left as-is.
	static const char* stereo_names[] = { "ABC", "ACB", "BAC", "BCA", "CAB", "CBA", "Mono" };
	ImGui::SetNextItemWidth(160.0f);
	if(ImGui::BeginCombo("##stereo", stereo_names[m_ay_stereo >= 0 && m_ay_stereo < 7 ? m_ay_stereo : 0]))
	{
		for(int i = 0; i < 7; ++i)
		{
			bool sel = (i == m_ay_stereo);
			if(ImGui::Selectable(stereo_names[i], sel)) m_ay_stereo = i;
			if(sel) ImGui::SetItemDefaultFocus();
		}
		ImGui::EndCombo();
	}
	ItemTooltip("tip.options.audio.stereo_mode");

	ImGui::Spacing();
	ImGui::Spacing();
	if(ImGui::Button(Tr("options.audio.restore_defaults")))
	{
		m_sound_chip = DEFAULT_SOUND_CHIP;
		m_ay_stereo = DEFAULT_STEREO;
	}
	ItemTooltip("tip.options.audio.restore_defaults");
}

void OptionsDialog::DrawVideoTab()
{
	ImGui::Checkbox(Tr("options.video.lightweight_shader"), &m_lightweight_shader);
	ItemTooltip("tip.options.video.lightweight_shader");
	ImGui::Checkbox(Tr("options.video.gigascreen"), &m_gigascreen);
	ItemTooltip("tip.options.video.gigascreen");
	ImGui::Checkbox(Tr("options.video.scanlines"), &m_scanlines);
	ItemTooltip("tip.options.video.scanlines");
	// The lightweight shader has no soft pixels (they are part of the full-quality shader).
	ImGui::BeginDisabled(m_lightweight_shader);
	ImGui::Checkbox(Tr("options.video.soft_pixels"), &m_soft_pixels);
	ItemTooltip("tip.options.video.soft_pixels");
	ImGui::EndDisabled();
	ImGui::Checkbox(Tr("options.video.prefer_pal_refresh"), &m_prefer_pal_refresh);
	ItemTooltip("tip.options.video.prefer_pal_refresh");

	ImGui::Spacing();
	SliderRow("options.video.crt_mask_scale", &m_mask_scale, 0, 4, "%d", "tip.options.video.crt_mask_scale");

	ImGui::Spacing();
	ImGui::SeparatorText(Tr("options.video.pal_effects_header"));
	// The lightweight shader has no PAL effects: nothing to set here while it is on.
	ImGui::BeginDisabled(m_lightweight_shader);
	ImGui::Checkbox(Tr("options.video.pal_effects"), &m_pal_effects);
	ItemTooltip("tip.options.video.pal_effects");
	SliderRow("options.video.pal_strength", &m_pal_strength, 0, 100, "%d%%", "tip.options.video.pal_strength");
	SliderRow("options.video.beam_spread", &m_beam_spread, 0, 200, "%d", "tip.options.video.beam_spread");
	ImGui::EndDisabled();

	ImGui::Spacing();
	ImGui::Spacing();
	if(ImGui::Button(Tr("options.video.restore_defaults")))
	{
		m_gigascreen = DEFAULT_GIGASCREEN;
		m_scanlines = DEFAULT_SCANLINES;
		m_pal_effects = DEFAULT_PAL_EFFECTS;
		m_pal_strength = DEFAULT_PAL_STRENGTH;
		m_beam_spread = DEFAULT_BEAM_SPREAD;
		m_lightweight_shader = DEFAULT_LIGHTWEIGHT_SHADER;
		m_soft_pixels = DEFAULT_SOFT_PIXELS;
		m_mask_scale = DEFAULT_MASK_SCALE;
		m_prefer_pal_refresh = DEFAULT_PAL_REFRESH_RATE;
	}
	ItemTooltip("tip.options.video.restore_defaults");
}

void OptionsDialog::DrawInputTab()
{
	ImGui::SeparatorText(Tr("options.input.joystick_type"));
	ImGui::RadioButton("Kempston", &m_joystick, J_KEMPSTON);
	ItemTooltip("tip.options.input.kempston");
	ImGui::RadioButton("Cursor", &m_joystick, J_CURSOR);
	ItemTooltip("tip.options.input.cursor");
	ImGui::RadioButton("CursorEnter", &m_joystick, J_CURSORENTER);
	ItemTooltip("tip.options.input.cursor_enter");
	ImGui::RadioButton("QAOPSpace", &m_joystick, J_QAOPSPACE);
	ItemTooltip("tip.options.input.qaop");
	ImGui::RadioButton("QAOPM", &m_joystick, J_QAOPM);
	ItemTooltip("tip.options.input.qaop_m");
	ImGui::RadioButton("Sinclair 2", &m_joystick, J_SINCLAIR2);
	ItemTooltip("tip.options.input.sinclair");

	ImGui::Spacing();
	ImGui::Spacing();
	if(ImGui::Button(Tr("options.input.restore_defaults")))
		m_joystick = DEFAULT_JOYSTICK;
	ItemTooltip("tip.options.input.restore_defaults");
}

void OptionsDialog::DrawDriveTab()
{
	ImGui::RadioButton("A", &m_drive, D_A);
	ItemTooltip("tip.options.drives.a");
	ImGui::RadioButton("B", &m_drive, D_B);
	ItemTooltip("tip.options.drives.b");
	ImGui::RadioButton("C", &m_drive, D_C);
	ItemTooltip("tip.options.drives.c");
	ImGui::RadioButton("D", &m_drive, D_D);
	ItemTooltip("tip.options.drives.d");

	ImGui::Spacing();
	ImGui::Spacing();
	if(ImGui::Button(Tr("options.drives.restore_defaults")))
		m_drive = DEFAULT_DRIVE;
	ItemTooltip("tip.options.drives.restore_defaults");
}

#ifdef SDL_USE_JOYSTICK
void OptionsDialog::DrawGamepadsTab()
{
	m_gamepad.Draw();
}
#endif//SDL_USE_JOYSTICK

// ---------------------------------------------------------------------------
// Open/Close/Draw
// ---------------------------------------------------------------------------

void OptionsDialog::Open()
{
	m_open = true;
	m_active_tab = (int)EOptionsTab::Appearance;
	LoadCurrentSettings();
#ifdef SDL_USE_JOYSTICK
	m_gamepad.Load();
#endif//SDL_USE_JOYSTICK
}

// Same cleanup as the user-driven close in Draw() (its own 'if(!open)'
// branch below), so a forced close from outside behaves identically.
void OptionsDialog::Close()
{
	if(!m_open)
		return;
#ifdef SDL_USE_JOYSTICK
	m_gamepad.StopCapture();
#endif//SDL_USE_JOYSTICK
	m_open = false;
}

void OptionsDialog::Draw()
{
	if(!m_open)
		return;

	ImGui::SetNextWindowSize(ImVec2(620, 460), ImGuiCond_FirstUseEver);
	bool open = m_open;
	if(!ImGui::Begin(TrTitle("options.title", "Options").c_str(), &open, ImGuiWindowFlags_NoCollapse))
	{
		ImGui::End();
		m_open = open;
		return;
	}
	if(!open)
	{
#ifdef SDL_USE_JOYSTICK
		m_gamepad.StopCapture();
#endif
		m_open = false;
		ImGui::End();
		return;
	}

	// Esc closes the topmost dialog while UI has keyboard focus (see
	// Loop1()'s ui_want_keyboard gate in sdl2_desktop.cpp - Esc is only even
	// offered to this window when the UI genuinely wants the keyboard right
	// now, not e.g. while the emulated ZX keyboard has it with this window
	// merely sitting open in the background). RootAndChildWindows so this
	// still fires no matter which tab/child pane currently has focus, not
	// only the window's exact root.
	if(ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsKeyPressed(ImGuiKey_Escape))
	{
		Close();
		ImGui::End();
		return;
	}

	struct TabEntry { EOptionsTab id; const char* label_key; };
	static const TabEntry tabs[] = {
		{ EOptionsTab::Appearance, "options.tab.appearance" },
		{ EOptionsTab::Emulation, "options.tab.emulation" },
		{ EOptionsTab::Audio, "options.tab.audio" },
		{ EOptionsTab::Video, "options.tab.video" },
		{ EOptionsTab::Input, "options.tab.input" },
#ifdef SDL_USE_JOYSTICK
		{ EOptionsTab::Gamepads, "options.tab.gamepads" },
#endif
		{ EOptionsTab::Drives, "options.tab.drives" },
	};
	int tab_count = (int)(sizeof(tabs) / sizeof(tabs[0]));

	// Left-side vertical tab list (see the file comment for why).
	ImGui::BeginChild("##tabs", ImVec2(140, -ImGui::GetFrameHeightWithSpacing()), true);
	for(int i = 0; i < tab_count; ++i)
	{
		bool selected = (m_active_tab == (int)tabs[i].id);
		if(ImGui::Selectable(Tr(tabs[i].label_key), selected))
			m_active_tab = (int)tabs[i].id;
	}
	ImGui::EndChild();

	ImGui::SameLine();

	ImGui::BeginChild("##tabcontent", ImVec2(0, -ImGui::GetFrameHeightWithSpacing()));
	// Dispatches on the enum value m_active_tab already holds directly -
	// deliberately *not* by matching against a (translated) tab label text.
	switch((EOptionsTab)m_active_tab)
	{
	case EOptionsTab::Appearance: DrawAppearanceTab(); break;
	case EOptionsTab::Emulation: DrawEmulationTab(); break;
	case EOptionsTab::Audio: DrawAudioTab(); break;
	case EOptionsTab::Video: DrawVideoTab(); break;
	case EOptionsTab::Input: DrawInputTab(); break;
#ifdef SDL_USE_JOYSTICK
	case EOptionsTab::Gamepads: DrawGamepadsTab(); break;
#endif
	case EOptionsTab::Drives: DrawDriveTab(); break;
	}
	ImGui::EndChild();

	ImGui::Separator();
	if(ImGui::Button(Tr("options.ok"), ImVec2(90, 0)))
	{
		CommitToOptions();
#ifdef SDL_USE_JOYSTICK
		m_gamepad.StopCapture();
#endif
		m_open = false;
	}
	ImGui::SameLine();
	if(ImGui::Button(Tr("options.cancel"), ImVec2(90, 0)))
	{
#ifdef SDL_USE_JOYSTICK
		m_gamepad.StopCapture();
#endif
		m_open = false;
	}

	ImGui::End();
}

OptionsDialog g_dialog;

} // anonymous namespace

// ---------------------------------------------------------------------------
// Public API - thin facades over the one OptionsDialog instance above.
// ---------------------------------------------------------------------------

void OpenOptionsDialog() { g_dialog.Open(); }

bool OptionsDialogActive() { return g_dialog.IsOpen(); }

void CloseOptionsDialog() { g_dialog.Close(); }

void DrawOptionsDialog() { g_dialog.Draw(); }

}//namespace xImGui
}//namespace xPlatform

#endif//USE_SDL2_DESKTOP
