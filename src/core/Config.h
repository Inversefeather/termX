#pragma once

#include <string>
#include <vector>

#include "Types.h"

namespace tx {

struct ScriptProfile {
    std::string id;
    std::string name;         // display name
    std::string path;         // absolute path to the script file
};

struct AppConfig {
    std::vector<SessionProfile> sessions;
    std::vector<ScriptProfile> scripts; // imported automation scripts
    std::string theme = "dark";        // dark / light / solarized
    std::string fontName = "Cascadia Mono";
    int fontSize = 16;
    bool showStatusBar = true;
    bool broadcastInput = false;
    bool allowOsc52 = false;           // OSC 52 clipboard writes are off by default
    std::vector<std::string> snippets; // quick commands for the command palette
    int windowX = 80, windowY = 80, windowW = 1180, windowH = 780;
};

// %APPDATA%\TermX, created on demand. Returned as a UTF-8 path.
std::string configDir();
// configDir() + sessions.json
std::string configPath();

bool loadConfig(AppConfig& cfg, std::string& err);
bool saveConfig(const AppConfig& cfg, std::string& err);

// Both formats are accepted: a config-like object (with a "sessions" array)
// or a bare array of sessions. Imported sessions get fresh ids and are
// appended to cfg.sessions.
bool importSessions(const std::string& path, AppConfig& cfg, std::string& err);
// Writes the complete configuration to an arbitrary UTF-8 path.
bool exportSessions(const std::string& path, const AppConfig& cfg, std::string& err);

} // namespace tx
