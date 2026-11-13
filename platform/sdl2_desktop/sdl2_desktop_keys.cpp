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

// F-keys/Ctrl+.../Ctrl+Shift+... are intercepted before TranslateKey() by
// HandleMenuShortcut() (sdl2_desktop_menu.cpp) - the menu accelerator table.

#include "../platform.h"

#ifdef USE_SDL2_DESKTOP

#include <SDL.h>
#include <map>
#include "../../tools/options.h"
#include "../../options_common.h"
#include "sdl2_desktop_input.h"

namespace xPlatform
{

#ifdef SDL_USE_MOUSE
bool ProcessMouseGrab(SDL_Event& e); // sdl2_mouse.cpp
#endif//SDL_USE_MOUSE

// sdl2_desktop_menu.cpp - menu accelerators (File/View/Device/Window).
// Returns true if this event was consumed as a shortcut and must
// not also reach the ZX keyboard emulation below.
namespace xImGui { bool HandleMenuShortcut(SDL_Event& e); }

static bool PreProcessKey(SDL_Event& e)
{
#ifdef SDL_USE_MOUSE
	if(ProcessMouseGrab(e))
		return true;
#endif//SDL_USE_MOUSE
	if(xImGui::HandleMenuShortcut(e))
		return true;
	return false;
}

static byte TranslateKey(SDL_Keycode _key, dword& _flags, bool& _implicit_shift, bool& _implicit_alt)
{
	_implicit_shift = false;
	_implicit_alt = false;
	switch(_key)
	{
	case SDLK_BACKQUOTE:
	case SDLK_ESCAPE:	return 'm';
	case SDLK_LSHIFT:	return 'c';
	case SDLK_RSHIFT:	return 'c';
	case SDLK_LALT:		return 's';
	case SDLK_RALT:		return 's';
	case SDLK_RETURN:	return 'e';
	case SDLK_BACKSPACE:
		_flags |= KF_SHIFT;
		_implicit_shift = true;
		return '0';
	case SDLK_QUOTE:
		_flags |= KF_ALT;
		_implicit_alt = true;
		if(_flags&KF_SHIFT)
		{
			_flags &= ~KF_SHIFT;
			return 'P';
		}
		else
			return '7';
	case SDLK_COMMA:
		_flags |= KF_ALT;
		_implicit_alt = true;
		if(_flags&KF_SHIFT)
		{
			_flags &= ~KF_SHIFT;
			return 'R';
		}
		else
			return 'N';
	case SDLK_PERIOD:
		_flags |= KF_ALT;
		_implicit_alt = true;
		if(_flags&KF_SHIFT)
		{
			_flags &= ~KF_SHIFT;
			return 'T';
		}
		else
			return 'M';
	case SDLK_SEMICOLON:
		_flags |= KF_ALT;
		_implicit_alt = true;
		if(_flags&KF_SHIFT)
		{
			_flags &= ~KF_SHIFT;
			return 'Z';
		}
		else
			return 'O';
	case SDLK_SLASH:
		_flags |= KF_ALT;
		_implicit_alt = true;
		if(_flags&KF_SHIFT)
		{
			_flags &= ~KF_SHIFT;
			return 'C';
		}
		else
			return 'V';
	case SDLK_MINUS:
		_flags |= KF_ALT;
		_implicit_alt = true;
		if(_flags&KF_SHIFT)
		{
			_flags &= ~KF_SHIFT;
			return '0';
		}
		else
			return 'J';
	case SDLK_EQUALS:
		_flags |= KF_ALT;
		_implicit_alt = true;
		if(_flags&KF_SHIFT)
		{
			_flags &= ~KF_SHIFT;
			return 'K';
		}
		else
			return 'L';
	case SDLK_TAB:
		_flags |= KF_ALT;
		_flags |= KF_SHIFT;
		_implicit_alt = true;
		_implicit_shift = true;
		return 0;
	case SDLK_LEFT:		return 'l';
	case SDLK_RIGHT:	return 'r';
	case SDLK_UP:		return 'u';
	case SDLK_DOWN:		return 'd';
	case SDLK_INSERT:
	case SDLK_RCTRL:
	case SDLK_LCTRL:	return 'f';
	default:
		break;
	}
	if(_key >= SDLK_0 && _key <= SDLK_9)
		return _key;
	if(_key >= SDLK_a && _key <= SDLK_z)
		return 'A' + _key - SDLK_a;
	if(_key == SDLK_SPACE)
		return _key;
	return 0;
}

// What the emulator was actually told when a physical key went down, keyed by
// the physical key (scancode), not by SDL_Keycode: the matching key-up must
// undo exactly that, no matter what the modifiers, the layout or the selected
// joystick type (OpJoyKeyFlags()) look like by the time the key comes up.
// Re-deriving the ZX key from the key-up event itself can release a different
// ZX key than the one that was pressed, and - the bigger problem - it relies
// on the key-up being delivered at all.
// An emulated key that is never released is auto-repeated by the Spectrum ROM
// with a click on every repeat: an endless row of key clicks.
struct PressedKey
{
	byte key;
	dword joy_flags;
	bool implicit_shift;
	bool implicit_alt;
	bool physical_shift;
	bool physical_alt;
	bool cursor_dir;
};
static std::map<SDL_Scancode, PressedKey> pressed_keys;

// ---------------------------------------------------------------------------
// The counting behind PressKeySource()/ReleaseKeySource() (why it is needed:
// sdl2_desktop_input.h). A key and the caps/symbol shift bits are counted per
// source, so Handler()->OnKey() hears about the first down and the last up of
// each of them only.
// ---------------------------------------------------------------------------

struct KeyGroup
{
	int refs = 0;
	int implicit_shift_refs = 0;
	int implicit_alt_refs = 0;
};

static std::map<std::pair<unsigned char, dword>, KeyGroup> key_groups;
static int physical_shift_refs = 0;
static int physical_alt_refs = 0;
static int implicit_shift_refs = 0;
static int implicit_alt_refs = 0;
static int cursor_dir_refs = 0;

bool IsCursorDirection(char key, dword joy_flags)
{
	if(!(joy_flags & (KF_CURSOR | KF_CURSORENTER)))
		return false;
	return key == 'l' || key == 'r' || key == 'u' || key == 'd';
}

static dword CurrentModifiers()
{
	dword flags = 0;
	if(physical_shift_refs || implicit_shift_refs || cursor_dir_refs)
		flags |= KF_SHIFT;
	if(physical_alt_refs || implicit_alt_refs)
		flags |= KF_ALT;
	return flags;
}

// Tells the handler about one event, then puts caps shift back when that event
// turned it off while another source still holds it: in Cursor/CursorEnter a
// direction sets shift=down and 'f' (fire) sets shift=false, so a single one of
// them can clear the shared 'c' bit that something else still needs.
static void ForwardKey(char key, dword flags, dword modifiers)
{
	Handler()->OnKey(key, flags);
	if((modifiers & KF_SHIFT) &&
		(flags & (KF_CURSOR | KF_CURSORENTER)) &&
		(key == 'f' || IsCursorDirection(key, flags)))
		Handler()->OnKey('c', KF_DOWN | KF_SHIFT);
}

void PressKeySource(const KeySource& source)
{
	const dword before = CurrentModifiers();
	if(source.physical_shift)
		++physical_shift_refs;
	if(source.physical_alt)
		++physical_alt_refs;

	const std::pair<unsigned char, dword> id((unsigned char)source.key, source.joy_flags);
	KeyGroup& group = key_groups[id];
	if(group.refs == 0)
	{
		if(source.implicit_shift)
		{
			group.implicit_shift_refs = 1;
			++implicit_shift_refs;
		}
		if(source.implicit_alt)
		{
			group.implicit_alt_refs = 1;
			++implicit_alt_refs;
		}
		if(source.cursor_dir)
			++cursor_dir_refs;
	}
	else
	{
		if(source.implicit_shift)
		{
			++group.implicit_shift_refs;
			++implicit_shift_refs;
		}
		if(source.implicit_alt)
		{
			++group.implicit_alt_refs;
			++implicit_alt_refs;
		}
	}
	++group.refs;

	const dword after = CurrentModifiers();
	if(group.refs == 1 || before != after)
		ForwardKey(source.key, KF_DOWN | source.joy_flags | after, after);
}

void ReleaseKeySource(const KeySource& source)
{
	const std::pair<unsigned char, dword> id((unsigned char)source.key, source.joy_flags);
	std::map<std::pair<unsigned char, dword>, KeyGroup>::iterator it = key_groups.find(id);
	if(it == key_groups.end() || it->second.refs <= 0)
		return;

	const dword before = CurrentModifiers();
	KeyGroup& group = it->second;

	if(source.physical_shift)
		--physical_shift_refs;
	if(source.physical_alt)
		--physical_alt_refs;
	if(source.implicit_shift && group.implicit_shift_refs > 0)
	{
		--group.implicit_shift_refs;
		--implicit_shift_refs;
	}
	if(source.implicit_alt && group.implicit_alt_refs > 0)
	{
		--group.implicit_alt_refs;
		--implicit_alt_refs;
	}
	if(group.refs == 1 && source.cursor_dir)
		--cursor_dir_refs;
	--group.refs;

	const dword after = CurrentModifiers();
	if(group.refs == 0)
	{
		ForwardKey(source.key, source.joy_flags | after, after);
		key_groups.erase(it);
	}
	else if(before != after)
	{
		// The key stays held, but its modifiers changed. Re-assert the key so
		// the handler updates caps/symbol shift without clearing the key.
		ForwardKey(source.key, KF_DOWN | source.joy_flags | after, after);
	}
}

static void ReleaseKey(SDL_Scancode sc)
{
	std::map<SDL_Scancode, PressedKey>::iterator it = pressed_keys.find(sc);
	if(it == pressed_keys.end())
		return;
	KeySource source;
	source.key = (char)it->second.key;
	source.joy_flags = it->second.joy_flags;
	source.implicit_shift = it->second.implicit_shift;
	source.implicit_alt = it->second.implicit_alt;
	source.physical_shift = it->second.physical_shift;
	source.physical_alt = it->second.physical_alt;
	source.cursor_dir = it->second.cursor_dir;
	ReleaseKeySource(source);
	pressed_keys.erase(it);
}

// Releases every key this file has pressed in the emulator. Called whenever
// key-ups may never arrive: the window lost focus (an exclusive-fullscreen
// mode switch - "Native refresh" - does exactly that, and the key-ups
// SDL synthesizes for it are not guaranteed to reach us).
void ReleaseAllKeys()
{
	while(!pressed_keys.empty())
		ReleaseKey(pressed_keys.begin()->first);
}

void ProcessKey(SDL_Event& e)
{
	switch(e.type)
	{
	case SDL_KEYDOWN:
		if(PreProcessKey(e))
		{
			// A shortcut (Ctrl+F, Ctrl+1.., Ctrl+Shift+R, ...) consumed this
			// key, but Ctrl itself already went down into the emulator
			// before the second key of the chord arrived (Ctrl is the
			// joystick "fire" key: Ctrl -> '0' in Cursor mode). The chord is
			// ours, not the Spectrum's - take Ctrl back, so that it can't
			// stay down if its key-up gets lost in the window/mode change
			// the shortcut itself may cause.
			if(!e.key.repeat && (e.key.keysym.mod&KMOD_CTRL))
			{
				ReleaseKey(SDL_SCANCODE_LCTRL);
				ReleaseKey(SDL_SCANCODE_RCTRL);
			}
			break;
		}
		// OS auto-repeat means nothing to the emulated keyboard (the ROM does
		// its own repeating), and a repeat of a key whose down we have
		// already released (the Ctrl above) must not press it again.
		if(e.key.repeat)
			break;
		{
			dword flags = KF_DOWN|OpJoyKeyFlags();
			if(e.key.keysym.mod&KMOD_ALT)
				flags |= KF_ALT;
			if(e.key.keysym.mod&KMOD_SHIFT)
				flags |= KF_SHIFT;

			bool implicit_shift = false;
			bool implicit_alt = false;
			byte key = TranslateKey(e.key.keysym.sym, flags, implicit_shift, implicit_alt);

			PressedKey pk;
			pk.key = key;
			pk.joy_flags = OpJoyKeyFlags();
			pk.implicit_shift = implicit_shift;
			pk.implicit_alt = implicit_alt;
			pk.physical_shift = (e.key.keysym.sym == SDLK_LSHIFT || e.key.keysym.sym == SDLK_RSHIFT);
			pk.physical_alt = (e.key.keysym.sym == SDLK_LALT || e.key.keysym.sym == SDLK_RALT);
			pk.cursor_dir = IsCursorDirection((char)key, pk.joy_flags);
			pressed_keys[e.key.keysym.scancode] = pk;

			KeySource source;
			source.key = (char)key;
			source.joy_flags = pk.joy_flags;
			source.implicit_shift = implicit_shift;
			source.implicit_alt = implicit_alt;
			source.physical_shift = pk.physical_shift;
			source.physical_alt = pk.physical_alt;
			source.cursor_dir = pk.cursor_dir;
			PressKeySource(source);
		}
		break;
	case SDL_KEYUP:
		// No PreProcessKey() here: shortcuts act on key-down only, and a
		// key-up must always get through to whatever it is releasing.
		ReleaseKey(e.key.keysym.scancode);
		break;
	default:
		break;
	}
}

}
//namespace xPlatform

#endif//USE_SDL2_DESKTOP
