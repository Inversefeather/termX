#pragma once

namespace tx {

// Command IDs shared by the menu bar, accelerators and menu-availability test.
enum MenuId {
    IDM_NEW = 1001, IDM_MANAGER, IDM_DISCONNECT, IDM_CLOSE_TAB, IDM_EXIT,
    IDM_COPY, IDM_PASTE, IDM_SELECT_ALL, IDM_FIND, IDM_CLEAR,
    IDM_THEME_DARK, IDM_THEME_LIGHT, IDM_THEME_SOLARIZED, IDM_FONT, IDM_FULLSCREEN,
    IDM_BROADCAST, IDM_PALETTE, IDM_LOG, IDM_SNIPPETS, IDM_ABOUT,
    IDM_LOCAL, IDM_EDIT_TAB, IDM_RECONNECT_TAB, IDM_DUPLICATE_TAB,
    IDM_SCRIPT_MANAGER, IDM_SCRIPT_RUN, IDM_SCRIPT_STOP, IDM_OSC52
};

// Pure policy: whether a menu command is applicable in the current state.
// hasTab == false means no session window exists, so any command that acts on
// the active session must be disabled (grayed out).
inline bool menuItemEnabled(int id, bool hasTab) {
    switch (id) {
    // Commands that operate on the active session / terminal.
    case IDM_EDIT_TAB:
    case IDM_RECONNECT_TAB:
    case IDM_DUPLICATE_TAB:
    case IDM_DISCONNECT:
    case IDM_CLOSE_TAB:
    case IDM_COPY:
    case IDM_PASTE:
    case IDM_SELECT_ALL:
    case IDM_FIND:
    case IDM_CLEAR:
    case IDM_BROADCAST:
    case IDM_LOG:
    case IDM_SCRIPT_RUN:
    case IDM_SCRIPT_STOP:
        return hasTab;
    // Global commands that are always meaningful.
    default:
        return true;
    }
}

// What the "Run script" command should show. It must always ask the user
// which script to run - silently reusing the first entry would run the wrong
// script on a different tab.
enum class ScriptRunDialog { None, Manager, Picker };
inline ScriptRunDialog scriptRunDialog(bool hasTab, bool hasScripts) {
    if (!hasTab) return ScriptRunDialog::None;
    return hasScripts ? ScriptRunDialog::Picker : ScriptRunDialog::Manager;
}

} // namespace tx
