#include "Config.h"

#include "Crypto.h"
#include "StringUtil.h"

#include <json/json.h>

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <set>

namespace tx {
namespace {

bool makeDir(const std::wstring& dir) {
    if (dir.empty()) return true;
    if (CreateDirectoryW(dir.c_str(), nullptr)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

bool ensureDirAll(const std::wstring& dir) {
    if (dir.empty()) return true;
    for (size_t i = 0; i < dir.size(); ++i) {
        if (dir[i] != L'\\' && dir[i] != L'/') continue;
        if (i == 0) continue;
        const std::wstring part = dir.substr(0, i);
        if (part.size() <= 2) continue;       // drive specifier / UNC prefix
        if (part.back() == L':') continue;
        if (!makeDir(part)) return false;
    }
    return makeDir(dir);
}

bool ensureParentDir(const std::wstring& filePath) {
    const size_t pos = filePath.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return true;
    return ensureDirAll(filePath.substr(0, pos));
}

bool readJsonFile(const std::string& path, Json::Value& root, std::string& err) {
    const std::wstring wide = utf8ToWide(path);
    if (wide.empty()) {
        err = "invalid UTF-8 file path";
        return false;
    }
    FILE* fp = _wfopen(wide.c_str(), L"rb");
    if (fp == nullptr) {
        err = "cannot open file: " + path;
        return false;
    }
    if (std::fseek(fp, 0, SEEK_END) != 0) {
        std::fclose(fp);
        err = "cannot seek file: " + path;
        return false;
    }
    const long length = std::ftell(fp);
    std::rewind(fp);
    if (length < 0) {
        std::fclose(fp);
        err = "cannot determine file size: " + path;
        return false;
    }
    std::string text(static_cast<size_t>(length), '\0');
    if (!text.empty() &&
        std::fread(&text[0], 1, text.size(), fp) != text.size()) {
        std::fclose(fp);
        err = "cannot read file: " + path;
        return false;
    }
    std::fclose(fp);

    Json::CharReaderBuilder builder;
    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    std::string parseError;
    if (!reader->parse(text.data(), text.data() + text.size(), &root, &parseError)) {
        err = "JSON parse error in " + path + ": " + parseError;
        return false;
    }
    return true;
}

bool writeJsonFile(const std::string& path, const Json::Value& root, std::string& err) {
    const std::wstring wide = utf8ToWide(path);
    if (wide.empty()) {
        err = "invalid UTF-8 file path";
        return false;
    }
    if (!ensureParentDir(wide)) {
        err = "cannot create directory for: " + path;
        return false;
    }
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    const std::string text = Json::writeString(writer, root);

    // Atomic replace: write to a sibling temp file, flush it to disk, keep a
    // one-generation backup, then MoveFileExW over the original. A crash
    // mid-write can no longer leave sessions.json truncated or empty.
    const std::wstring tmp = wide + L".tmp";
    const std::wstring bak = wide + L".bak";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = "cannot write temp file: " + path + ".tmp";
        return false;
    }
    DWORD written = 0;
    bool ok = true;
    if (!text.empty())
        ok = WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
             written == text.size();
    if (ok) ok = FlushFileBuffers(h) != 0;
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(tmp.c_str());
        err = "failed while writing file: " + path + ".tmp";
        return false;
    }

    if (GetFileAttributesW(wide.c_str()) != INVALID_FILE_ATTRIBUTES)
        CopyFileW(wide.c_str(), bak.c_str(), FALSE); // keep the previous good copy

    if (!MoveFileExW(tmp.c_str(), wide.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        err = "cannot replace file: " + path;
        return false;
    }
    return true;
}

std::string jstr(const Json::Value& v, const char* key,
                 const std::string& fallback = std::string()) {
    if (v.isObject() && v.isMember(key) && v[key].isString()) {
        return v[key].asString();
    }
    return fallback;
}

int jint(const Json::Value& v, const char* key, int fallback = 0) {
    if (v.isObject() && v.isMember(key) && v[key].isNumeric()) {
        return v[key].asInt();
    }
    return fallback;
}

bool jbool(const Json::Value& v, const char* key, bool fallback = false) {
    if (v.isObject() && v.isMember(key) && v[key].isBool()) {
        return v[key].asBool();
    }
    return fallback;
}

int clampInt(int value, int lo, int hi) {
    return std::max(lo, std::min(hi, value));
}

Json::Value sessionToJson(const SessionProfile& p) {
    Json::Value obj(Json::objectValue);
    obj["id"] = p.id;
    obj["name"] = p.name;
    obj["protocol"] = protocolName(p.protocol);

    obj["host"] = p.host;
    obj["port"] = static_cast<int>(p.port);
    obj["username"] = p.username;
    obj["savePassword"] = p.savePassword;
    // Plaintext passwords are never written to disk.
    if (p.savePassword && !p.password.empty()) {
        obj["passwordEncrypted"] = encryptSecret(p.password);
    }
    obj["privateKeyPath"] = p.privateKeyPath;
    // Key passphrases are secrets too: never write them in clear text.
    if (!p.privateKeyPassphrase.empty())
        obj["passphraseEncrypted"] = encryptSecret(p.privateKeyPassphrase);

    obj["shellPath"] = p.shellPath;
    obj["workingDir"] = p.workingDir;
    obj["useConPty"] = p.useConPty;

    obj["comPort"] = p.comPort;
    obj["baudRate"] = static_cast<Json::UInt>(p.baudRate);
    obj["dataBits"] = p.dataBits;
    obj["stopBits"] = p.stopBits;
    obj["parity"] = p.parity;
    obj["flowControl"] = p.flowControl;

    obj["tmuxTransport"] = p.tmuxTransport;
    obj["tmuxSession"] = p.tmuxSession;
    obj["tmuxControlMode"] = p.tmuxControlMode;

    obj["initialCommand"] = p.initialCommand;
    Json::Value macros(Json::arrayValue);
    for (const std::string& m : p.macros) macros.append(m);
    obj["macros"] = macros;

    obj["logPath"] = p.logPath;
    obj["encoding"] = p.encoding;
    obj["colorScheme"] = p.colorScheme;
    obj["fontSize"] = p.fontSize;
    return obj;
}

SessionProfile jsonToSession(const Json::Value& obj) {
    SessionProfile p;
    p.id = jstr(obj, "id");
    p.name = jstr(obj, "name");
    p.protocol = protocolFromName(jstr(obj, "protocol", protocolName(ProtocolType::SSH)));

    p.host = jstr(obj, "host");
    p.port = static_cast<uint16_t>(clampInt(jint(obj, "port", 22), 0, 65535));
    p.username = jstr(obj, "username");
    p.savePassword = jbool(obj, "savePassword", false);
    const std::string encrypted = jstr(obj, "passwordEncrypted");
    if (!encrypted.empty()) p.password = decryptSecret(encrypted);

    p.privateKeyPath = jstr(obj, "privateKeyPath");
    const std::string encPassphrase = jstr(obj, "passphraseEncrypted");
    if (!encPassphrase.empty()) p.privateKeyPassphrase = decryptSecret(encPassphrase);
    else p.privateKeyPassphrase = jstr(obj, "privateKeyPassphrase"); // legacy config

    p.shellPath = jstr(obj, "shellPath");
    p.workingDir = jstr(obj, "workingDir");
    p.useConPty = jbool(obj, "useConPty", true);

    p.comPort = jstr(obj, "comPort", "COM3");
    p.baudRate = static_cast<uint32_t>(clampInt(jint(obj, "baudRate", 115200), 0, 0x7FFFFFFF));
    p.dataBits = clampInt(jint(obj, "dataBits", 8), 1, 8);
    p.stopBits = clampInt(jint(obj, "stopBits", 1), 1, 2);
    p.parity = jstr(obj, "parity", "none");
    p.flowControl = jstr(obj, "flowControl", "none");

    p.tmuxTransport = jstr(obj, "tmuxTransport", "ssh");
    p.tmuxSession = jstr(obj, "tmuxSession", "main");
    p.tmuxControlMode = jbool(obj, "tmuxControlMode", false);

    p.initialCommand = jstr(obj, "initialCommand");
    if (obj.isObject() && obj.isMember("macros") && obj["macros"].isArray()) {
        for (const Json::Value& m : obj["macros"]) {
            if (m.isString()) p.macros.push_back(m.asString());
        }
    }

    p.logPath = jstr(obj, "logPath");
    p.encoding = jstr(obj, "encoding", "utf-8");
    p.colorScheme = jint(obj, "colorScheme", 0);
    p.fontSize = clampInt(jint(obj, "fontSize", 16), 1, 256);
    return p;
}

Json::Value scriptToJson(const ScriptProfile& sp) {
    Json::Value obj(Json::objectValue);
    obj["id"] = sp.id;
    obj["name"] = sp.name;
    obj["path"] = sp.path;
    return obj;
}

ScriptProfile jsonToScript(const Json::Value& obj) {
    ScriptProfile sp;
    sp.id = jstr(obj, "id");
    sp.name = jstr(obj, "name");
    sp.path = jstr(obj, "path");
    return sp;
}

Json::Value configToJson(const AppConfig& cfg) {
    Json::Value root(Json::objectValue);
    Json::Value sessions(Json::arrayValue);
    for (const SessionProfile& p : cfg.sessions) {
        sessions.append(sessionToJson(p));
    }
    root["sessions"] = sessions;

    Json::Value scripts(Json::arrayValue);
    for (const ScriptProfile& sp : cfg.scripts) {
        scripts.append(scriptToJson(sp));
    }
    root["scripts"] = scripts;

    root["theme"] = cfg.theme;
    root["fontName"] = cfg.fontName;
    root["fontSize"] = cfg.fontSize;
    root["showStatusBar"] = cfg.showStatusBar;
    root["broadcastInput"] = cfg.broadcastInput;
    root["allowOsc52"] = cfg.allowOsc52;
    Json::Value snippets(Json::arrayValue);
    for (const std::string& s : cfg.snippets) snippets.append(s);
    root["snippets"] = snippets;

    root["windowX"] = cfg.windowX;
    root["windowY"] = cfg.windowY;
    root["windowW"] = cfg.windowW;
    root["windowH"] = cfg.windowH;
    return root;
}

void jsonToConfig(const Json::Value& root, AppConfig& cfg) {
    cfg = AppConfig();
    if (root.isObject() && root.isMember("sessions") && root["sessions"].isArray()) {
        for (const Json::Value& s : root["sessions"]) {
            cfg.sessions.push_back(jsonToSession(s));
        }
    }
    if (root.isObject() && root.isMember("scripts") && root["scripts"].isArray()) {
        for (const Json::Value& sp : root["scripts"]) {
            cfg.scripts.push_back(jsonToScript(sp));
        }
    }
    cfg.theme = jstr(root, "theme", cfg.theme);
    cfg.fontName = jstr(root, "fontName", cfg.fontName);
    cfg.fontSize = clampInt(jint(root, "fontSize", cfg.fontSize), 1, 256);
    cfg.showStatusBar = jbool(root, "showStatusBar", cfg.showStatusBar);
    cfg.broadcastInput = jbool(root, "broadcastInput", cfg.broadcastInput);
    cfg.allowOsc52 = jbool(root, "allowOsc52", cfg.allowOsc52);
    if (root.isObject() && root.isMember("snippets") && root["snippets"].isArray()) {
        for (const Json::Value& s : root["snippets"]) {
            if (s.isString()) cfg.snippets.push_back(s.asString());
        }
    }
    cfg.windowX = jint(root, "windowX", cfg.windowX);
    cfg.windowY = jint(root, "windowY", cfg.windowY);
    cfg.windowW = jint(root, "windowW", cfg.windowW);
    cfg.windowH = jint(root, "windowH", cfg.windowH);
}

} // namespace

std::string configDir() {
    std::string appData;
    const char* env = std::getenv("APPDATA");
    if (env != nullptr && *env != '\0') {
        appData = env;
    } else {
        wchar_t buffer[MAX_PATH] = {0};
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, buffer))) {
            appData = wideToUtf8(buffer);
        }
    }
    if (appData.empty()) appData = "C:\\Temp";

    while (!appData.empty() && (appData.back() == '\\' || appData.back() == '/')) {
        appData.pop_back();
    }
    const std::string dir = appData + "\\TermX";
    ensureDirAll(utf8ToWide(dir));
    return dir;
}

std::string configPath() {
    return configDir() + "\\sessions.json";
}

bool loadConfig(AppConfig& cfg, std::string& err) {
    cfg = AppConfig();
    const std::string path = configPath();
    const std::wstring wide = utf8ToWide(path);
    if (GetFileAttributesW(wide.c_str()) == INVALID_FILE_ATTRIBUTES) {
        // No config yet: defaults are a valid result.
        return true;
    }

    Json::Value root;
    if (!readJsonFile(path, root, err)) return false;
    jsonToConfig(root, cfg);
    return true;
}

bool saveConfig(const AppConfig& cfg, std::string& err) {
    return writeJsonFile(configPath(), configToJson(cfg), err);
}

bool importSessions(const std::string& path, AppConfig& cfg, std::string& err) {
    Json::Value root;
    if (!readJsonFile(path, root, err)) return false;

    const Json::Value* sessions = nullptr;
    if (root.isArray()) {
        sessions = &root;
    } else if (root.isObject() && root.isMember("sessions") && root["sessions"].isArray()) {
        sessions = &root["sessions"];
    } else {
        err = "import file must be a session array or an object with a sessions array";
        return false;
    }

    std::set<std::string> usedIds;
    for (const SessionProfile& p : cfg.sessions) usedIds.insert(p.id);
    for (const Json::Value& item : *sessions) {
        SessionProfile p = jsonToSession(item);
        std::string id = uniqueId();
        while (usedIds.find(id) != usedIds.end()) id = uniqueId();
        usedIds.insert(id);
        p.id = id;
        cfg.sessions.push_back(p);
    }
    return true;
}

bool exportSessions(const std::string& path, const AppConfig& cfg, std::string& err) {
    return writeJsonFile(path, configToJson(cfg), err);
}

} // namespace tx
