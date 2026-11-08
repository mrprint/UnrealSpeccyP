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

#include "../platform.h"

#ifdef USE_SDL2_DESKTOP

#include "sdl2_desktop_filedialog.h"
#include "sdl2_desktop_dirwatch.h"
#include "sdl2_desktop_fs.h"
#include "imgui_shared.h"
#include "imgui.h"
#include <algorithm>
#include <cctype>
#include <cstring>

namespace xPlatform {
namespace xImGui {

namespace {

// Every path here is an xFs::path: a plain UTF-8 string - the encoding Dear ImGui works in, and the one
// the callers of the browser use - which sdl2_desktop_fs.h converts to the native one only at the
// operating system's door. Nothing below depends on the system code page (Windows 7 has no UTF-8 one).
using xFs::path;
using xFs::exists;
using xFs::is_directory;
using xFs::list_directory;
using xFs::current_path;
using xFs::is_drive_root;
using xFs::drive_roots;
using xFs::resolve;

std::string ToLower(std::string s) {
    // Only fold plain ASCII letters. std::tolower(unsigned char) is only
    // well-defined for values the current locale's "C"/basic character set
    // covers; applying it byte-by-byte to a UTF-8 string would feed it the
    // individual continuation/lead bytes of any multi-byte character
    // (Cyrillic filenames, in particular, are exactly what this is used to
    // sort and filter) with no defined, correct result. Leaving those bytes
    // untouched keeps the sort merely case-sensitive for non-ASCII names
    // instead of silently mangling them.
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return (c < 0x80) ? (char)std::tolower(c) : (char)c;
    });
    return s;
}

std::string Trim(const std::string& s) {
    // Strip ASCII whitespace from both ends. Used for type-to-search so a user
    // who accidentally spaces out the query still gets results, matching how a
    // native address bar behaves. Only touches bytes < 0x80 (ASCII), so multi-byte
    // UTF-8 characters in filenames are left untouched.
    const char* ws = " \t\n\r\v\f";
    size_t begin = s.find_first_not_of(ws);
    if (begin == std::string::npos)
        return "";
    size_t end = s.find_last_not_of(ws);
    return s.substr(begin, end - begin + 1);
}

// True if `name` starts with `lower_prefix`, ignoring ASCII case. The prefix
// must already be ToLower()ed - RefreshEntries() folds the search text once,
// not once per file. An empty prefix matches everything.
bool HasPrefixNoCase(const std::string& name, const std::string& lower_prefix) {
    return name.size() >= lower_prefix.size() &&
        ToLower(name.substr(0, lower_prefix.size())) == lower_prefix;
}

// Source of search_epoch values (see FileDialog::m_search_epoch); never reset,
// so an epoch is not reused by a later Open() either.
int g_search_epoch = 0;

// ---------------------------------------------------------------------------
// FileDialog - owns every piece of the browser's state and every function
// that reads or writes it. Only one instance of this ever exists (g_dialog
// below); the point of the class isn't multiple browsers, it's that
// RefreshEntries()/NavigateTo()/Confirm()/MatchesFilter() stay the only
// places that touch this state.
// ---------------------------------------------------------------------------

class FileDialog {
public:
    // Opens the browser overlay (closes any previous instance) - see
    // FileDialogRequest in the header for the parameter contract.
    void Open(FileDialogRequest request);

    // Draws the browser if one is open. No-op if nothing is open.
    void Draw();

    bool IsActive() const { return m_open; }

private:
    struct Entry {
        std::string name;
        bool is_dir;
    };

    bool m_open = false;
    bool m_save_mode = false;
    std::string m_title;
    path m_current_dir;
    std::vector<FileDialogFilter> m_filters;
    int m_filter_index = 0; // index into m_filters; "All files" (if present) is just a normal
                             // entry in m_filters with an empty extension list, not a sentinel value
    std::function<void(const std::string&)> m_on_confirm;

    std::vector<Entry> m_entries;
    int m_selected = -1; // index into m_entries
    // One-shot "bring the selected row into view" request, consumed by Draw()
    // on the frame that submits that row. Set by Open() (the remembered
    // file) and OnSearchEdited() (the match type-to-search picked).
    // RefreshEntries() drops it when the selection is gone, so it can never
    // fire later for an unrelated click. Once consumed, user scrolling wins.
    bool m_need_scroll = false;
    // How the pending scroll is done: the row goes to this fraction of the
    // list's height (0 = top, 1 = bottom), and - for keyboard stepping - only if
    // it is not fully in view already, so the list does not jump on every
    // arrow press. Reset to the defaults once the scroll has been applied.
    float m_scroll_ratio = 0.25f;
    bool m_scroll_if_hidden = false;
    int m_page_rows = 10;             // visible rows of the list, for PageUp/PageDown (set by Draw())
    bool m_refocus_search = false;    // put the keyboard focus back into the search field next frame
    // Characters typed while the focus was elsewhere in the dialog (the list, a
    // button): they are handed to the search field as soon as it has the focus.
    // m_forward_wait counts the frames left to wait for that before giving up.
    std::vector<unsigned int> m_forward_chars;
    int m_forward_wait = 0;

    // Windows-only virtual level above every real drive root, listing drive
    // letters as pseudo-directories (m_entries filled by ShowDriveList()
    // rather than RefreshEntries() while this is true) - a path has
    // no notion of "My Computer"/"This PC" above "C:\" and friends, so Up
    // from a drive root needs somewhere to go that isn't just a no-op. See
    // GoUp(). m_current_dir is empty while this is true - nothing else may
    // read it in that state (NavigateTo() clears the flag again before it
    // sets a real m_current_dir).
    bool m_showing_drives = false;

    char m_path_buf[1024] = {};
    char m_name_buf[512] = {};   // save-mode only
    char m_search_buf[512] = {}; // type-to-search box (Explorer-style) - empty = show everything
    // Part of the search field's widget ID. Dear ImGui keeps the text of an edited
    // InputText on its own and writes it back into the caller's buffer when the
    // field loses the focus - so clearing m_search_buf behind its back (what
    // NavigateTo() does) would be undone on the next frame, and the old filter
    // would reappear in the new folder. A new epoch is a new widget, with no
    // such memory.
    int m_search_epoch = 0;

    // Auto-refreshes m_entries when something outside this process changes
    // m_current_dir - see Watch() call in NavigateTo() and the PollChanged()
    // check at the top of Draw().
    DirWatcher m_watcher;
    // Set from the path-bar InputText's own ImGui::IsItemActive() at the end
    // of every Draw(); read back at the *start* of the next Draw() to skip
    // that frame's auto-refresh while the user still has the path bar
    // focused, so a background change can't clobber text they're mid-typing
    // (RefreshEntries() below always overwrites m_path_buf from
    // m_current_dir).
    bool m_path_bar_was_active = false;

    bool m_show_overwrite_confirm = false;
    bool m_overwrite_popup_pending_open = false; // OpenPopup() must fire exactly once per confirm request, not every frame - see Draw()
    std::string m_overwrite_path;

    std::string m_error_text;

    static bool MatchesFilter(const std::string& filename, const FileDialogFilter& filter);
    // Re-lists m_current_dir under the active filter and search text. The
    // selection is kept (by name) if that entry is still listed.
    void RefreshEntries();
    // Type-to-search follow-up: re-list, and make sure something sensible is
    // selected and in view.
    void OnSearchEdited();
    // Keyboard stepping of the selection (Up/Down/PageUp/PageDown), used while
    // the search field has the focus: the field forwards these keys to the list.
    void MoveSelection(int delta);
    // Enter in the search field: do to the selected entry what a double click
    // would - enter a folder, or (Open mode) confirm the file. Sets do_confirm
    // for the latter, so it goes through the Open button's own code.
    void ActivateSelected(bool& do_confirm);
    void NavigateTo(const path& dir);
    void GoUp(); // "Up" button - handles the drive-root -> virtual drive list step itself
    void GoRoot(); // "Root" button - jumps straight to the top in one click
#ifdef _WINAPI
    void ShowDriveList(); // populates m_entries with drive letters - see m_showing_drives
#endif
    std::string CurrentFilterFirstExtension() const;
    // `ext` is an extension with its dot (".tap"), already lowercase.
    bool IsKnownExtension(const std::string& ext) const;
    // Save mode: `name` as typed, plus the active filter's first extension
    // unless it already ends in a known one.
    std::string WithDefaultExtension(const std::string& name) const;
    void Confirm(const std::string& p);
};

bool FileDialog::MatchesFilter(const std::string& filename, const FileDialogFilter& filter) {
    if (filter.extensions.empty())
        return true; // "All files"-style entry
    std::string ext = ToLower(path(filename).extension());
    if (!ext.empty() && ext[0] == '.')
        ext = ext.substr(1);
    for (const auto& e : filter.extensions)
        if (ToLower(e) == ext)
            return true;
    return false;
}

void FileDialog::RefreshEntries() {
    // The listing is rebuilt from scratch - a watcher event, a filter change, a
    // search edit - but the selection is the user's, not the listing's. Entries
    // come and go, so an index would end up pointing at some other file:
    // remember the selection by name and look it up again once the new listing
    // is sorted. (NavigateTo() empties the list first - a different folder has
    // nothing to carry over.)
    std::string keep_name;
    bool keep_is_dir = false;
    if (m_selected >= 0 && m_selected < (int)m_entries.size()) {
        keep_name = m_entries[m_selected].name;
        keep_is_dir = m_entries[m_selected].is_dir;
    }
    m_entries.clear();
    m_selected = -1;
    m_error_text.clear();

    if (!exists(m_current_dir) || !is_directory(m_current_dir)) {
        m_error_text = Tr("filedialog.error.cannot_open");
        m_need_scroll = false;
        return;
    }

    const FileDialogFilter* active_filter = nullptr;
    if (!m_filters.empty() && m_filter_index >= 0 &&
        m_filter_index < (int)m_filters.size())
        active_filter = &m_filters[m_filter_index];

    // list_directory() hands out the names already in UTF-8 and never throws: a folder that cannot be
    // read is just `false` (a file removed or a permission changed mid-listing is skipped, not fatal).
    std::vector<std::string> files, dirs;
    if (!list_directory(m_current_dir, files, dirs)) {
        m_error_text = Tr("filedialog.error.read_failed");
        m_need_scroll = false;
        return;
    }
    // Type-to-search: trim and lowercase the search text once, so every file can
    // be tested against it case-insensitively (prefix match). Directories are
    // never filtered, so folders can still be browsed. Empty = the full listing.
    const std::string lower_search = ToLower(Trim(m_search_buf));

    // Hide dotfiles/hidden entries, same spirit as a native picker's default view.
    for (const auto& name : dirs) {
        if (!name.empty() && name[0] != '.')
            m_entries.push_back({ name, true });
    }
    for (const auto& name : files) {
        if (name.empty() || name[0] == '.')
            continue;
        if (active_filter && !MatchesFilter(name, *active_filter))
            continue;
        if (!HasPrefixNoCase(name, lower_search))
            continue;
        m_entries.push_back({ name, false });
    }

    std::sort(m_entries.begin(), m_entries.end(), [](const Entry& a, const Entry& b) {
        if (a.is_dir != b.is_dir) return a.is_dir > b.is_dir; // dirs first
        return ToLower(a.name) < ToLower(b.name);
    });

    if (!keep_name.empty()) {
        for (int i = 0; i < (int)m_entries.size(); ++i) {
            if (m_entries[i].is_dir == keep_is_dir && m_entries[i].name == keep_name) {
                m_selected = i;
                break;
            }
        }
    }
    if (m_selected < 0)
        m_need_scroll = false; // nothing left to scroll to

    CopyToBuffer(m_path_buf, sizeof(m_path_buf), m_current_dir.string());
}

void FileDialog::OnSearchEdited() {
    RefreshEntries(); // keeps the selection if its file still matches the prefix
    if (m_selected < 0 || m_entries[m_selected].is_dir) {
        // Nothing selected, or a folder (which survives every prefix, being
        // always listed - but typing means "take me to the match"): jump to the
        // first file the prefix leaves. Directories are not search targets; if
        // no file matches, the selection stays as it was.
        for (int i = 0; i < (int)m_entries.size(); ++i) {
            if (!m_entries[i].is_dir) {
                m_selected = i;
                break;
            }
        }
    }
    if (m_selected >= 0)
        m_need_scroll = true;
}

void FileDialog::MoveSelection(int delta) {
    const int n = (int)m_entries.size();
    if (n == 0)
        return;
    int i;
    if (m_selected < 0)
        i = delta > 0 ? 0 : n - 1;
    else
        i = std::max(0, std::min(n - 1, m_selected + delta));
    m_selected = i;
    if (m_save_mode && !m_entries[i].is_dir)
        CopyToBuffer(m_name_buf, sizeof(m_name_buf), m_entries[i].name); // same as a click
    m_need_scroll = true;
    m_scroll_if_hidden = true;
    m_scroll_ratio = delta > 0 ? 1.0f : 0.0f;
}

void FileDialog::ActivateSelected(bool& do_confirm) {
    if (m_selected < 0 || m_selected >= (int)m_entries.size())
        return;
    const Entry e = m_entries[m_selected]; // a copy: NavigateTo() rewrites m_entries
    if (e.is_dir) {
        NavigateTo(m_current_dir / path(e.name));
        m_refocus_search = true; // keep typing in the new folder
    } else if (m_save_mode) {
        CopyToBuffer(m_name_buf, sizeof(m_name_buf), e.name);
    } else {
        do_confirm = true;
    }
}

void FileDialog::NavigateTo(const path& dir) {
    m_showing_drives = false; // always navigating to a real, concrete directory
    // Like weakly_canonical(): the "." and ".." of what was typed into the path bar are folded away
    // and symbolic links and junctions are followed to where they lead. It matters on Windows: the
    // old compatibility junctions ("C:\Users\All Users", its "Desktop", "Application Data" and the
    // like) forbid listing to everyone, but the folder each points to is readable - so a folder is
    // always entered by its real path, never through the link.
    m_current_dir = resolve(dir);
    // Moving to a new folder clears any in-flight search (Windows Explorer drops
    // its type-ahead filter when you go Up/Down or double-click into another
    // folder). RefreshEntries() then rebuilds the full, unfiltered listing.
    m_search_buf[0] = '\0';
    m_search_epoch = ++g_search_epoch;
    // A different folder (or at least a fresh look at one): nothing selected
    // before carries over - see RefreshEntries().
    m_entries.clear();
    m_selected = -1;
    RefreshEntries();
    // (Re)start watching whatever we actually ended up showing - harmless,
    // and cheap, even if it's the same directory as before (Watch() just
    // tears down and re-creates the native watch).
    m_watcher.Watch(m_current_dir.string());
}

void FileDialog::GoUp() {
    if (m_showing_drives)
        return; // already at the top - nothing above the virtual drive list
#ifdef _WINAPI
    // A drive root (e.g. "C:\") has no parent of its own (parent_path() of
    // a root just returns itself) - is_drive_root() detects that directly
    // rather than relying on that self-referential quirk. Surface one more,
    // virtual level here (mirroring Explorer's "This PC") instead of Up
    // silently doing nothing once you reach a drive's root.
    if (is_drive_root(m_current_dir)) {
        ShowDriveList();
        return;
    }
#endif
    path parent = m_current_dir.parent_path();
    if (!parent.empty() && parent != m_current_dir)
        NavigateTo(parent);
}

void FileDialog::GoRoot() {
    if (m_showing_drives)
        return; // already at the top
#ifdef _WINAPI
    // No single "/" on Windows - the nearest equivalent to "jump to the top
    // in one click" is the virtual drive list itself (see ShowDriveList()),
    // the same place repeatedly pressing Up would eventually land on.
    ShowDriveList();
#else
    NavigateTo(path("/"));
#endif
}

#ifdef _WINAPI
void FileDialog::ShowDriveList() {
    m_showing_drives = true;
    m_current_dir = path();
    m_selected = -1;
    m_error_text.clear();
    m_entries.clear();
    m_watcher.Reset(); // nothing real to watch at this virtual level

    // drive_roots() is GetLogicalDrives() underneath - doesn't distinguish an
    // empty optical drive from a populated one, but neither does Explorer's
    // "This PC" list, and RefreshEntries()'s exists()/list_directory() handling
    // already copes fine with a drive that turns out to be inaccessible once
    // actually entered (the sdl2_desktop_fs.h calls fail quietly, without
    // Windows putting up its "no disk in the drive" box).
    for (const auto& root : drive_roots())
        m_entries.push_back({ root.string(), true });
    // Already in A -> Z order - no sort needed.

    // Cosmetic only - m_showing_drives (not this text) is what the rest of
    // the class actually checks.
    CopyToBuffer(m_path_buf, sizeof(m_path_buf), Tr("filedialog.this_pc"));
}
#endif//_WINAPI

std::string FileDialog::CurrentFilterFirstExtension() const {
    if (m_filters.empty()) return "";
    if (m_filter_index < 0 || m_filter_index >= (int)m_filters.size()) return "";
    const auto& exts = m_filters[m_filter_index].extensions;
    return exts.empty() ? "" : exts[0];
}

bool FileDialog::IsKnownExtension(const std::string& ext) const {
    if (ext.size() < 2 || ext[0] != '.')
        return false;
    const std::string bare = ext.substr(1);
    for (const auto& f : m_filters)
        for (const auto& e : f.extensions)
            if (ToLower(e) == bare)
                return true;
    return false;
}

std::string FileDialog::WithDefaultExtension(const std::string& name) const {
    const std::string default_ext = CurrentFilterFirstExtension();
    if (default_ext.empty())
        return name; // "All files"-style filter: nothing to add
    const std::string ext = ToLower(path(name).extension());
    if (IsKnownExtension(ext))
        return name; // already a type of ours (typed, or taken from a listed file)
    // No extension, a trailing dot, or a dot that is just part of the name
    // ("game.v1.0" has the "extension" ".0"): none of those is a file type.
    return (ext == ".") ? name + default_ext : name + "." + default_ext;
}

void FileDialog::Confirm(const std::string& p) {
    auto cb = m_on_confirm;
    m_open = false;
    m_show_overwrite_confirm = false;
    if (cb) cb(p);
}

void FileDialog::Open(FileDialogRequest req) {
    // Reset every field to its default before applying the new request.
    *this = FileDialog();
    m_open = true;
    m_save_mode = req.save_mode;
    m_title = std::move(req.title);
    m_filters = std::move(req.filters);
    m_filter_index = 0;
    m_on_confirm = std::move(req.on_confirm);

    // Start in start_dir, or in the nearest folder above it that really exists
    // (it may have been deleted or renamed, or may not be a folder at all);
    // the current directory is the last resort.
    path dir = req.start_dir.empty() ? current_path() : path(req.start_dir);
    for (int i = 0; i < 64 && !dir.empty() && !(exists(dir) && is_directory(dir)); ++i) {
        path parent = dir.parent_path();
        if (parent == dir)
            break;
        dir = parent;
    }
    if (dir.empty() || !exists(dir) || !is_directory(dir))
        dir = current_path();

    if (m_save_mode) {
        CopyToBuffer(m_name_buf, sizeof(m_name_buf), req.default_name);
    }

    NavigateTo(dir); // also leaves the search box empty

    // Point at the remembered file itself: if it made the listing (not filtered
    // out by the first filter and still on disk), pre-select it so that "Open"
    // re-loads exactly what was last opened, and flag a one-shot scroll so the
    // first frame draws it in view. A renamed/deleted file simply doesn't match:
    // the browser then opens normally in start_dir with nothing selected.
    if (!m_save_mode && !req.start_file.empty()) {
        // Case-insensitive: the remembered name may come from the command
        // line / a drop, not from this very listing.
        const std::string wanted = ToLower(req.start_file);
        for (int i = 0; i < (int)m_entries.size(); ++i) {
            if (!m_entries[i].is_dir && ToLower(m_entries[i].name) == wanted) {
                m_selected = i;
                m_need_scroll = true;
                break;
            }
        }
    }
}

void FileDialog::Draw() {
    if (!m_open)
        return;

    // Pick up changes made outside this process (another app touching the
    // folder we're showing) before drawing anything else this frame - see
    // m_path_bar_was_active's comment for why this is skipped while the
    // path bar is focused. The selection survives the re-list (it is kept by
    // name in RefreshEntries()).
    if (!m_path_bar_was_active && m_watcher.PollChanged())
        RefreshEntries();

    ImGui::SetNextWindowSize(ImVec2(620, 440), ImGuiCond_FirstUseEver);
    bool open = m_open;
    if (!ImGui::Begin(m_title.c_str(), &open, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        m_open = open;
        return;
    }

    // --- path bar ---
    if (!m_showing_drives) {
        if (ImGui::Button(Tr("filedialog.up")))
            GoUp();
        ItemTooltip("tip.filedialog.up");
        ImGui::SameLine();
        if (ImGui::Button(Tr("filedialog.root")))
            GoRoot();
        ItemTooltip("tip.filedialog.root");
        ImGui::SameLine();
    }
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputText("##path", m_path_buf, sizeof(m_path_buf), ImGuiInputTextFlags_EnterReturnsTrue)) {
        // m_path_buf holds UTF-8 (it's what RefreshEntries() wrote into it,
        // and what Dear ImGui's InputText itself works in) - and so does
        // xFs::path, so it goes in as it is.
        NavigateTo(path(m_path_buf));
    }
    m_path_bar_was_active = ImGui::IsItemActive();

    // --- filter combo ---
    if (!m_filters.empty()) {
        std::string preview = m_filter_index >= 0 && m_filter_index < (int)m_filters.size()
            ? m_filters[m_filter_index].label : Tr("filedialog.filter.all");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##filter", preview.c_str())) {
            for (int i = 0; i < (int)m_filters.size(); ++i) {
                bool sel = (i == m_filter_index);
                if (ImGui::Selectable(m_filters[i].label.c_str(), sel)) {
                    m_filter_index = i;
                    // Filters only affect real directory listings - the
                    // virtual drive list has no files to filter, and
                    // RefreshEntries() would just misread the empty
                    // m_current_dir as "can't open this folder" and wipe it.
                    if (!m_showing_drives)
                        RefreshEntries();
                }
                if (sel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
    }

    // --- entry list ---
    // Rows reserved under the list: the search field (not shown on the virtual
    // drive list), the save-mode filename field and the button row - each a
    // frame-height widget plus spacing. This is the footer pattern of Dear
    // ImGui's own demo; unlike a pixel constant it follows the font size and
    // the DPI scale. show_search is read once, so the field drawn below always
    // matches the rows reserved here even if NavigateTo() flips
    // m_showing_drives later in the frame.
    bool entry_activated = false; // the list itself acted on an Enter/Space this frame
    const bool show_search = !m_showing_drives;
    const int footer_rows = 1 + (m_save_mode ? 1 : 0) + (show_search ? 1 : 0);
    const float footer_h = ImGui::GetStyle().ItemSpacing.y + footer_rows * ImGui::GetFrameHeightWithSpacing();
    ImGui::BeginChild("##entries", ImVec2(-1.0f, -footer_h), true);
    m_page_rows = std::max(1, (int)(ImGui::GetContentRegionAvail().y / ImGui::GetTextLineHeightWithSpacing()) - 1);

    if (!m_error_text.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.5f, 1.0f), "%s", m_error_text.c_str());
    }
    // NavigateTo()/Confirm() below both end up rewriting m_entries (via
    // RefreshEntries()) - calling either one *while* this loop is still
    // iterating over m_entries and holding `e` as a reference into it is
    // undefined behaviour (the vector's old storage can be freed from under
    // us mid-loop). Instead, just record what the user asked for here, and
    // act on it once after the loop (and after EndChild()) has finished
    // touching m_entries for this frame.
    path pending_navigate;
    bool has_pending_navigate = false;
    std::string pending_confirm;
    bool has_pending_confirm = false;
    for (int i = 0; i < (int)m_entries.size(); ++i) {
        const Entry& e = m_entries[i];
        std::string label = (e.is_dir ? "[dir] " : "       ") + e.name;
        bool selected = (m_selected == i);
        if (ImGui::Selectable(label.c_str(), selected, ImGuiSelectableFlags_AllowDoubleClick)) {
            m_selected = i;
            if (!e.is_dir && m_save_mode) {
                CopyToBuffer(m_name_buf, sizeof(m_name_buf), e.name);
            }
            // Activation means "do what this entry does": double-click for the
            // mouse, Enter/Space via keyboard nav. IsItemActivated() covers both
            // (click and keyboard); any of io.MouseClicked[] excludes plain
            // single left/right clicks, which only select (existing behaviour).
            const bool any_mouse_clicked =
                ImGui::GetIO().MouseClicked[0] || ImGui::GetIO().MouseClicked[1] ||
                ImGui::GetIO().MouseClicked[2] || ImGui::GetIO().MouseClicked[3] ||
                ImGui::GetIO().MouseClicked[4];
            const bool activated_by_keyboard =
                ImGui::IsItemActivated() && !any_mouse_clicked;
            if (activated_by_keyboard)
                entry_activated = true;
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) || activated_by_keyboard) {
                if (e.is_dir) {
                    // e.name is UTF-8 (from list_directory() in RefreshEntries) -
                    // same reasoning as the path bar above. While showing the
                    // virtual drive list, e.name ("C:\\" etc.) is already an
                    // absolute root on its own, not something to join under
                    // m_current_dir (which is empty there).
                    pending_navigate = path(e.name);
                    if (!m_showing_drives)
                        pending_navigate = m_current_dir / pending_navigate;
                    has_pending_navigate = true;
                } else if (!m_save_mode) {
                    pending_confirm = (m_current_dir / e.name).string();
                    has_pending_confirm = true;
                }
            }
        }
        if (i == m_selected) {
            // One-shot: bring this row into view - the remembered file on first
            // appearance, or the match type-to-search just picked. ImGui applies
            // the scroll at the child's next Begin() (one frame later, clamped
            // to the list's real range) wherever it is requested from; what
            // SetScrollHereY() adds over a hand-computed offset is that it uses
            // the row's actual position instead of guessing a row height. Consumed
            // here, so it never fights the user's own scrolling afterwards.
            if (m_need_scroll) {
                bool in_view = false;
                if (m_scroll_if_hidden) {
                    const float top = ImGui::GetWindowPos().y;
                    const float bottom = top + ImGui::GetWindowHeight() - ImGui::GetStyle().WindowPadding.y;
                    in_view = ImGui::GetItemRectMin().y >= top && ImGui::GetItemRectMax().y <= bottom;
                }
                if (!in_view)
                    ImGui::SetScrollHereY(m_scroll_ratio);
                m_need_scroll = false;
                m_scroll_ratio = 0.25f;
                m_scroll_if_hidden = false;
            }
            // Make the selected entry the window's default focus target so that,
            // when keyboard nav is active on first appearance, arrow keys/Enter
            // start from it. Safe to call every frame: it only takes effect while
            // the window is first appearing (same pattern as OptionCombo in
            // sdl2_desktop_imgui.cpp).
            ImGui::SetItemDefaultFocus();
        }
    }

    ImGui::EndChild();

    // Safe now: the loop above is done with m_entries for this frame.
    if (has_pending_navigate)
        NavigateTo(pending_navigate);
    else if (has_pending_confirm)
        Confirm(pending_confirm);

    // --- search box (type-to-search, Explorer-style) ---
    // Placed after the list to keep it visually grouped with the file entries.
    // A real InputText: while it has focus, typed characters are consumed by
    // it, so they never reach the emulated ZX keyboard. Every edit re-lists the
    // current folder, keeping files whose name starts with the text
    // (case-insensitive); directories always stay visible and an empty box is
    // the full listing. The search is cleared whenever NavigateTo() changes the
    // folder.
    bool do_confirm = false;
    if (show_search) {
        // Typing anywhere in the dialog goes to the search field. A printable
        // character that arrives while nothing wants text (no other text field
        // is being edited, no widget is held, no sub-prompt is up) is kept back
        // and the field is focused; it is typed into the field once that has
        // happened (the frame's input queue is already spent by then). Space is
        // left alone: it activates the focused button or list entry. Shift needs
        // no handling - the queue holds the characters the OS typed.
        ImGuiIO& io = ImGui::GetIO();
        // (Not in Save mode: there the typing is most likely a file name, and the
        // search field is not where that belongs.)
        if (!m_save_mode && !m_show_overwrite_confirm && !io.WantTextInput && !ImGui::IsAnyItemActive() &&
            ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
            for (int i = 0; i < io.InputQueueCharacters.Size; ++i) {
                const unsigned int c = (unsigned int)io.InputQueueCharacters[i];
                if (c > 32 && c != 127 && !(c >= 0x80 && c < 0xA0))
                    m_forward_chars.push_back(c);
            }
            if (!m_forward_chars.empty()) {
                m_refocus_search = true;
                m_forward_wait = 4;
            }
        }
        // Enter takes the selected entry - right after the dialog opens, too, so
        // "open the dialog, press Enter" re-loads the remembered file. Dear ImGui
        // does not do that on its own: the selected row is only the default
        // focus, and Enter on it is not acted on until keyboard navigation has
        // been used. Not on the frame the dialog appears (the Enter that chose
        // File > Open from the menu is still in that frame), and only when
        // nothing else could be the target of the key: no text field being
        // edited, no widget held or visibly focused (a focused button takes its
        // own Enter), no sub-prompt, and the list has not acted on it already.
        if (!m_save_mode && !entry_activated && !ImGui::IsWindowAppearing() && !m_show_overwrite_confirm &&
            !io.WantTextInput && !ImGui::IsAnyItemActive() && !ImGui::IsAnyItemFocused() &&
            ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
            (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)))
            ActivateSelected(do_confirm);
        ImGui::SetNextItemWidth(-1.0f);
        if (m_refocus_search) {
            ImGui::SetKeyboardFocusHere();
            m_refocus_search = false;
        }
        // No EnterReturnsTrue: InputText() has to report every edit, so the list
        // filters live as the user types, as in Explorer.
        ImGui::PushID(m_search_epoch);
        const bool search_changed = ImGui::InputText("##search", m_search_buf, sizeof(m_search_buf));
        ImGui::PopID();
        ItemTooltip("tip.filedialog.search");
        if (!m_forward_chars.empty()) {
            if (ImGui::IsItemActive()) {
                for (size_t i = 0; i < m_forward_chars.size(); ++i)
                    io.AddInputCharacter(m_forward_chars[i]);
                m_forward_chars.clear();
            } else if (!m_refocus_search && --m_forward_wait <= 0) {
                m_forward_chars.clear(); // the field never got the focus: drop them
            }
        }
        // The field forwards the list keys to the list, so the user never has to
        // leave it: Up/Down step the selection, PageUp/PageDown step by a page.
        // (Home/End stay with the text cursor.) The keys are claimed for the
        // field first, so keyboard navigation does not also move the focus away.
        if (ImGui::IsItemActive()) {
            ImGui::SetItemKeyOwner(ImGuiKey_UpArrow);
            ImGui::SetItemKeyOwner(ImGuiKey_DownArrow);
            ImGui::SetItemKeyOwner(ImGuiKey_PageUp);
            ImGui::SetItemKeyOwner(ImGuiKey_PageDown);
            int step = 0;
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))        step = -1;
            else if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) step = 1;
            else if (ImGui::IsKeyPressed(ImGuiKey_PageUp))    step = -m_page_rows;
            else if (ImGui::IsKeyPressed(ImGuiKey_PageDown))  step = m_page_rows;
            if (step != 0)
                MoveSelection(step);
        }
        // Enter ends the edit of a single-line field (the item is deactivated
        // that same frame) and then acts on the selected entry, as a double
        // click would: type a prefix, arrow to the file, press Enter.
        if (ImGui::IsItemDeactivated() &&
            (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)))
            ActivateSelected(do_confirm);
        if (search_changed)
            OnSearchEdited();
    }

    // --- save-mode filename field ---
    if (m_save_mode) {
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputText("##filename", m_name_buf, sizeof(m_name_buf));
    }

    // --- buttons ---
    if (ImGui::Button(m_save_mode ? Tr("filedialog.save") : Tr("filedialog.open"))) {
        do_confirm = true;
    }
    ItemTooltip(m_save_mode ? "tip.filedialog.save" : "tip.filedialog.open");
    ImGui::SameLine();
    if (ImGui::Button(Tr("filedialog.cancel"))) {
        m_open = false;
    }
    ItemTooltip("tip.filedialog.cancel");

    if (do_confirm) {
        if (m_save_mode) {
            // m_name_buf is UTF-8 (Dear ImGui's InputText works in UTF-8) -
            // as every path in this file is. Nothing to
            // save into yet while m_current_dir is the empty, virtual drive
            // list - m_current_dir / name would silently produce a bogus
            // *relative* path instead.
            std::string name = m_name_buf;
            if (!name.empty() && !m_showing_drives) {
                name = WithDefaultExtension(name);
                path full = m_current_dir / name;
                if (exists(full)) {
                    m_show_overwrite_confirm = true;
                    m_overwrite_popup_pending_open = true;
                    m_overwrite_path = full.string();
                } else {
                    Confirm(full.string());
                }
            }
        } else if (m_selected >= 0 && m_selected < (int)m_entries.size() &&
                   !m_entries[m_selected].is_dir) {
            Confirm((m_current_dir / m_entries[m_selected].name).string());
        }
    }

    ImGui::End();
    m_open = m_open && open;

    // OpenPopup() must only fire on the frame the request was made - calling
    // it unconditionally every frame while m_show_overwrite_confirm is true
    // fights ImGui's own popup-close
    // handling: Escape/click-outside/the window's own close button all work
    // by making BeginPopupModal() stop returning true, but with OpenPopup()
    // re-armed every single frame regardless, the very next frame just
    // reopens it immediately - the popup could only ever be dismissed via
    // its own Cancel button.
    if (m_overwrite_popup_pending_open) {
        ImGui::OpenPopup(TrTitle("filedialog.overwrite_title", "OverwriteFile").c_str());
        m_overwrite_popup_pending_open = false;
    }
    if (m_show_overwrite_confirm) {
        // Modal-in-the-same-frame overlay - still non-native, still no OS
        // event loop, still safe alongside the single-threaded main loop.
        bool popup_still_open = true;
        if (ImGui::BeginPopupModal(TrTitle("filedialog.overwrite_title", "OverwriteFile").c_str(), &popup_still_open, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Text("%s", Tr("filedialog.overwrite_body"));
            ImGui::Spacing();
            if (ImGui::Button(Tr("filedialog.overwrite"))) {
                ImGui::CloseCurrentPopup();
                m_show_overwrite_confirm = false;
                Confirm(m_overwrite_path);
            }
            ItemTooltip("tip.filedialog.overwrite");
            ImGui::SameLine();
            if (ImGui::Button(Tr("filedialog.cancel"))) {
                ImGui::CloseCurrentPopup();
                m_show_overwrite_confirm = false;
            }
            ItemTooltip("tip.filedialog.cancel");
            ImGui::EndPopup();
        }
        // popup_still_open goes false when ImGui closed it on its own -
        // Escape, a click outside, or the titlebar close button - keep our
        // own state in sync so it doesn't spuriously reopen next frame.
        if (!popup_still_open)
            m_show_overwrite_confirm = false;
    }
}

FileDialog g_dialog;

} // anonymous namespace

// ---------------------------------------------------------------------------
// Public API - thin facades over the one FileDialog instance above.
// ---------------------------------------------------------------------------

void OpenFileBrowser(FileDialogRequest request) {
    g_dialog.Open(std::move(request));
}

bool FileBrowserActive() { return g_dialog.IsActive(); }

void DrawFileBrowser() { g_dialog.Draw(); }

}//namespace xImGui
}//namespace xPlatform

#endif//USE_SDL2_DESKTOP
