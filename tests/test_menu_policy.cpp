#include <cstdio>

#include "ui/MenuPolicy.h"

using namespace tx;

static int failures = 0;

static void check(bool ok, const char* name) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) ++failures;
}

int main() {
    // Without a session window, commands that act on the active session must
    // be disabled; global commands stay enabled.
    const int sessionOnly[] = {
        IDM_EDIT_TAB, IDM_RECONNECT_TAB, IDM_DUPLICATE_TAB, IDM_DISCONNECT,
        IDM_CLOSE_TAB, IDM_COPY, IDM_PASTE, IDM_SELECT_ALL, IDM_FIND,
        IDM_CLEAR, IDM_BROADCAST, IDM_LOG, IDM_SCRIPT_RUN, IDM_SCRIPT_STOP
    };
    bool allDisabled = true;
    for (int id : sessionOnly)
        if (menuItemEnabled(id, false)) allDisabled = false;
    check(allDisabled, "session-only commands are disabled when no tab exists");

    bool allEnabled = true;
    for (int id : sessionOnly)
        if (!menuItemEnabled(id, true)) allEnabled = false;
    check(allEnabled, "session-only commands are enabled when a tab exists");

    const int alwaysOn[] = {
        IDM_NEW, IDM_LOCAL, IDM_MANAGER, IDM_EXIT, IDM_THEME_DARK,
        IDM_THEME_LIGHT, IDM_THEME_SOLARIZED, IDM_FONT, IDM_FULLSCREEN,
        IDM_PALETTE, IDM_SNIPPETS, IDM_ABOUT, IDM_SCRIPT_MANAGER
    };
    bool globalAlways = true;
    for (int id : alwaysOn) {
        if (!menuItemEnabled(id, false) || !menuItemEnabled(id, true))
            globalAlways = false;
    }
    check(globalAlways, "global commands stay enabled regardless of tab state");

    check(menuItemEnabled(IDM_NEW - 1, false), "unknown commands default to enabled (global)");

    // Run-script must never silently reuse the first imported script: with no
    // tab there is nothing to run, with scripts it always shows a chooser.
    check(scriptRunDialog(false, true) == ScriptRunDialog::None,
          "run script does nothing when no tab exists");
    check(scriptRunDialog(true, false) == ScriptRunDialog::Manager,
          "run script opens manager when no script is imported");
    check(scriptRunDialog(true, true) == ScriptRunDialog::Picker,
          "run script opens chooser even when scripts already exist");
    if (failures) {
        std::printf("\n%d menu policy test(s) failed.\n", failures);
        return 1;
    }
    std::printf("\nAll menu policy tests passed.\n");
    return 0;
}
