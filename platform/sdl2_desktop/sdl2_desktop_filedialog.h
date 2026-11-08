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

#ifndef __SDL2_DESKTOP_FILEDIALOG_H__
#define __SDL2_DESKTOP_FILEDIALOG_H__

#pragma once

// =============================================================================
//  platform/sdl2_desktop/sdl2_desktop_filedialog.h
//
//  In-engine, non-native file browser overlay, drawn by Dear ImGui like
//  every other window on this platform - no OS modal dialog, no second
//  thread needed to keep the emulator alive while it's open.
//
//  Covers two use cases: Open (wildcard-filtered) and Save (with overwrite
//  prompt).
// =============================================================================

#include <string>
#include <vector>
#include <functional>

namespace xPlatform {
namespace xImGui {

struct FileDialogFilter {
    std::string label;                    // e.g. "Snapshot files (*.sna;*.z80;*.szx)"
    std::vector<std::string> extensions;  // lowercase, no dot: {"sna","z80","szx"} - empty = match anything
};

// Everything OpenFileBrowser() needs to know. A struct instead of a long
// positional list: default_name and start_file are both plain strings, and
// swapping them compiles without a murmur.
struct FileDialogRequest {
    std::string title;
    std::string start_dir;                 // empty or missing folder = the current directory
    std::vector<FileDialogFilter> filters; // the first one is active when the browser opens
    bool save_mode = false;                // Save-style (name field + overwrite prompt) instead of Open-style
    // Save mode only: pre-fills the name field. When the confirmed name has no
    // extension of a known type (none of the filters' extensions), the active
    // filter's first extension is appended - so "game" and "game.v1.0" both
    // become "<name>.sna" under the snapshot filter.
    std::string default_name;
    // Open mode only: if non-empty and present in start_dir's listing, that
    // file is pre-selected, scrolled into view on first appearance, and made
    // the keyboard nav's starting point; otherwise silently ignored (file
    // renamed/deleted since last open, or filtered out by the active filter).
    std::string start_file;
    // Invoked once, with the chosen absolute path, when the user accepts;
    // never invoked if they cancel.
    std::function<void(const std::string& path)> on_confirm;
};

// Opens the browser overlay (closes any previous instance).
void OpenFileBrowser(FileDialogRequest request);

// Draws the browser if one is open. Call once per frame, alongside the other
// EndFrame()-time windows. No-op if nothing is open.
void DrawFileBrowser();

// True while a browser (or its overwrite-confirm sub-prompt) is open - used
// to decide whether keyboard shortcuts like F3/F2 should be swallowed.
bool FileBrowserActive();

}//namespace xImGui
}//namespace xPlatform

#endif//__SDL2_DESKTOP_FILEDIALOG_H__
