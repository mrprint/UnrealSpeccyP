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

#ifndef __SDL2_DESKTOP_INPUT_H__
#define __SDL2_DESKTOP_INPUT_H__

#pragma once

// =============================================================================
//  One press and one release per key, whatever holds it (sdl2_desktop).
//
//  The emulated keyboard is a set of bits: eKeyboard::OnKey() sets or clears a
//  bit, and one ZX key can be held by two different sources at the same time -
//  the left and the right Shift, a keyboard key and a gamepad button, a Cursor
//  direction and caps shift. The first of them to release clears the bit the
//  others still hold, so the key lets go in the emulated machine while the
//  person is still holding it. The platform therefore counts the sources of
//  every key and sends the down and the up event for the first and the last
//  one only.
//
//  The Shift and the Alt of the Spectrum are shared bits of the same kind, and
//  each of them has more than one source too: caps shift ('c') is held by the
//  physical Shift keys, by the characters typed with Shift and by the Cursor
//  directions, symbol shift ('s') by the physical Alt and by the characters
//  typed with Alt. A KeySource says which of them one press holds down, so the
//  last one to let go is the one that clears them.
//
//  Nothing of this is in the core: the handler is told about a key exactly once
//  down and once up, as it has always been.
// =============================================================================

#include "../platform.h"

namespace xPlatform
{

// One key held by one source: the key of the emulated keyboard, the joystick
// flags the handler saw it under (KF_CURSOR and friends), and the modifiers
// that this very press holds down by itself.
struct KeySource
{
	char key = 0;
	dword joy_flags = 0;
	bool implicit_shift = false;	// the press sets caps shift by itself
	bool implicit_alt = false;		// the press sets symbol shift by itself
	bool physical_shift = false;	// LSHIFT / RSHIFT
	bool physical_alt = false;		// LALT / RALT
	bool cursor_dir = false;		// l / r / u / d in a Cursor joystick mode
};

// True when the source is one of the four Cursor directions: the down event of
// such a key applies caps shift, the up event takes it away.
bool IsCursorDirection(char key, dword joy_flags);

void PressKeySource(const KeySource& source);
void ReleaseKeySource(const KeySource& source);

#ifdef SDL_USE_JOYSTICK
// The mapping of a player changed, or the window lost the focus: let go of
// every key the player holds now, before anything looks at the new state.
void ResetGamepadPlayer(int player_index);
#endif//SDL_USE_JOYSTICK

}//namespace xPlatform

#endif//__SDL2_DESKTOP_INPUT_H__
