#pragma once

#include <windows.h>

#include <string>
#include <vector>

#include "core/Config.h"
#include "core/Types.h"

namespace tx {

enum class SessionAction {
    None, Connect, New, Edit, Delete, Import, Export, Close
};

// Modal dialogs. All of them disable `parent` while open.
bool showConnectionDialog(HINSTANCE hInst, HWND parent, SessionProfile& profile,
                          bool editing, const std::vector<std::string>& serialPorts);

SessionAction showSessionManager(HINSTANCE hInst, HWND parent,
                                 const std::vector<SessionProfile>& sessions,
                                 int& selectedIndex, std::string& err);

// Imported automation script manager. Adds/removes scripts; `run` executes the
// selected one on the active terminal.
enum class ScriptAction { None, Import, Delete, Run, Close };
ScriptAction showScriptManager(HINSTANCE hInst, HWND parent,
                               std::vector<ScriptProfile>& scripts,
                               int& selectedIndex, std::string& err);

// Lightweight picker used by the "Run script" command: same list, only
// Run / Cancel buttons so a script must be chosen on every invocation.
ScriptAction showScriptPicker(HINSTANCE hInst, HWND parent,
                              std::vector<ScriptProfile>& scripts,
                              int& selectedIndex, std::string& err);

bool showFindDialog(HINSTANCE hInst, HWND parent, std::wstring& query, bool& forward);

// Interactive login credentials (used when SSH authentication fails).
// username is prefilled and returned; password and savePassword are outputs.
bool showCredentialsDialog(HINSTANCE hInst, HWND parent,
                           const std::wstring& prompt,
                           std::wstring& username, std::wstring& password,
                           bool& savePassword);

std::wstring showPalette(HINSTANCE hInst, HWND parent,
                         const std::vector<std::wstring>& commands);

bool showFontDialog(HINSTANCE hInst, HWND parent, std::string& fontName, int& fontSize);

void showAbout(HINSTANCE hInst, HWND parent);

} // namespace tx
