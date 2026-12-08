#include "core/Config.h"
#include "core/Crypto.h"
#include "core/Log.h"
#include "core/StringUtil.h"
#include "core/Types.h"

#include <windows.h>

#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const std::string& name) {
    if (condition) {
        std::cout << "PASS: " << name << "\n";
    } else {
        std::cout << "FAIL: " << name << "\n";
        ++g_failures;
    }
}

bool readBytes(const std::string& path, std::string& out) {
    FILE* fp = _wfopen(tx::utf8ToWide(path).c_str(), L"rb");
    if (fp == nullptr) return false;
    out.clear();
    char buffer[4096];
    size_t n = 0;
    while ((n = std::fread(buffer, 1, sizeof(buffer), fp)) > 0) {
        out.append(buffer, n);
    }
    const bool ok = std::ferror(fp) == 0;
    std::fclose(fp);
    return ok;
}

bool writeBytes(const std::string& path, const std::string& data) {
    FILE* fp = _wfopen(tx::utf8ToWide(path).c_str(), L"wb");
    if (fp == nullptr) return false;
    const bool ok = std::fwrite(data.data(), 1, data.size(), fp) == data.size();
    std::fclose(fp);
    return ok;
}

void removeFile(const std::string& path) {
    _wremove(tx::utf8ToWide(path).c_str());
}

tx::SessionProfile makeSession(const std::string& id, const std::string& name) {
    tx::SessionProfile p;
    p.id = id;
    p.name = name;
    p.protocol = tx::ProtocolType::Telnet;
    p.host = "example.com";
    p.port = 2323;
    p.username = "tester";
    p.password = "pw123";
    p.savePassword = true;
    p.privateKeyPath = "C:\\keys\\id_rsa";
    p.privateKeyPassphrase = "keypass";
    p.shellPath = "C:\\Windows\\System32\\cmd.exe";
    p.workingDir = "C:\\work";
    p.useConPty = false;
    p.comPort = "COM7";
    p.baudRate = 9600;
    p.dataBits = 7;
    p.stopBits = 2;
    p.parity = "even";
    p.flowControl = "rtscts";
    p.tmuxTransport = "local";
    p.tmuxSession = "dev";
    p.tmuxControlMode = true;
    p.initialCommand = "enable";
    p.macros = {"show version", "show ip int brief"};
    p.logPath = "C:\\logs\\session.log";
    p.encoding = "gbk";
    p.colorScheme = 3;
    p.fontSize = 20;
    return p;
}

void testBase64() {
    const std::vector<std::string> samples = {
        "", "f", "fo", "foo", "foob", "foobar", "TermX \xe4\xb8\xad\xe6\x96\x87 \x01\x02\xff"
    };
    for (size_t i = 0; i < samples.size(); ++i) {
        check(tx::base64Decode(tx::base64Encode(samples[i])) == samples[i],
              "Base64 roundtrip sample " + std::to_string(i));
    }
    check(tx::base64Encode("foobar") == "Zm9vYmFy", "Base64 known vector");
}

void testCrypto() {
    const std::string secret = "s3cr3t-\xe4\xb8\xad\xe6\x96\x87";
    const std::string cipher = tx::encryptSecret(secret);
    check(!cipher.empty() && cipher != secret, "DPAPI encrypt produces ciphertext");
    check(tx::decryptSecret(cipher) == secret, "DPAPI decrypt roundtrip");
    check(tx::decryptSecret("@@@not-valid!!!").empty(), "DPAPI rejects garbage ciphertext");
    check(tx::decryptSecret(tx::base64Encode("garbage data")).empty(),
          "DPAPI rejects random blob");
    check(tx::decryptSecret("").empty(), "DPAPI empty input returns empty");
}

void testConfigRoundTrip() {
    tx::AppConfig cfg;
    cfg.sessions.push_back(makeSession("session-1", "Telnet router"));
    cfg.theme = "light";
    cfg.fontName = "Consolas";
    cfg.fontSize = 18;
    cfg.showStatusBar = false;
    cfg.broadcastInput = true;
    cfg.snippets = {"show version", "ping 1.1.1.1"};
    cfg.windowX = 10;
    cfg.windowY = 20;
    cfg.windowW = 1024;
    cfg.windowH = 768;

    std::string err;
    check(tx::saveConfig(cfg, err), "saveConfig succeeds");

    std::string raw;
    check(readBytes(tx::configPath(), raw), "config file readable");
    check(raw.find("passwordEncrypted") != std::string::npos,
          "config contains passwordEncrypted field");
    check(raw.find("pw123") == std::string::npos,
          "config does not contain plaintext password");
    check(raw.find("keypass") == std::string::npos,
          "config does not contain plaintext private key passphrase");
    check(raw.find("passphraseEncrypted") != std::string::npos,
          "config stores encrypted key passphrase");

    // Atomic write keeps the previous good copy and leaves no temp file.
    check(tx::saveConfig(cfg, err), "second saveConfig succeeds");
    std::string backupRaw;
    check(readBytes(tx::configPath() + ".bak", backupRaw), "atomic write creates .bak");
    check(backupRaw == raw, "backup holds the previous config");
    removeFile(tx::configPath() + ".bak");

    tx::AppConfig loaded;
    check(tx::loadConfig(loaded, err), "loadConfig succeeds");
    check(loaded.theme == "light" && loaded.fontName == "Consolas" &&
              loaded.fontSize == 18 && !loaded.showStatusBar && loaded.broadcastInput,
          "global config fields roundtrip");
    check(loaded.snippets == cfg.snippets, "snippets roundtrip");
    check(loaded.windowX == 10 && loaded.windowY == 20 &&
              loaded.windowW == 1024 && loaded.windowH == 768,
          "window geometry roundtrip");
    check(loaded.sessions.size() == 1, "session count roundtrip");

    const tx::SessionProfile& p = loaded.sessions.at(0);
    check(p.id == "session-1" && p.name == "Telnet router", "session id/name roundtrip");
    check(p.protocol == tx::ProtocolType::Telnet, "protocol roundtrip");
    check(p.host == "example.com" && p.port == 2323 && p.username == "tester",
          "host/port/username roundtrip");
    check(p.password == "pw123" && p.savePassword, "encrypted password restored");
    check(p.privateKeyPath == "C:\\keys\\id_rsa" && p.privateKeyPassphrase == "keypass",
          "private key fields roundtrip");
    check(p.shellPath == "C:\\Windows\\System32\\cmd.exe" &&
              p.workingDir == "C:\\work" && !p.useConPty,
          "shell fields roundtrip");
    check(p.comPort == "COM7" && p.baudRate == 9600 && p.dataBits == 7 &&
              p.stopBits == 2 && p.parity == "even" && p.flowControl == "rtscts",
          "serial fields roundtrip");
    check(p.tmuxTransport == "local" && p.tmuxSession == "dev" && p.tmuxControlMode,
          "tmux fields roundtrip");
    check(p.initialCommand == "enable" && p.macros.size() == 2 &&
              p.macros[0] == "show version" && p.macros[1] == "show ip int brief",
          "macros roundtrip");
    check(p.logPath == "C:\\logs\\session.log" && p.encoding == "gbk" &&
              p.colorScheme == 3 && p.fontSize == 20,
          "common session fields roundtrip");
}

void testImportIds() {
    const std::string configFile = tx::configDir() + "\\test_import_config.json";
    const std::string arrayFile = tx::configDir() + "\\test_import_array.json";

    tx::AppConfig source;
    source.sessions.push_back(makeSession("FROM-FILE", "Imported router"));
    std::string err;
    check(tx::exportSessions(configFile, source, err), "exportSessions succeeds");

    tx::AppConfig target;
    target.sessions.push_back(makeSession("EXISTING", "Existing"));
    check(tx::importSessions(configFile, target, err), "import config object succeeds");
    check(target.sessions.size() == 2, "imported session appended");
    check(target.sessions[0].id == "EXISTING", "existing session unchanged");
    check(target.sessions[1].id != "FROM-FILE" && !target.sessions[1].id.empty(),
          "imported session gets a new id");
    check(target.sessions[1].name == "Imported router", "imported session data preserved");
    check(target.sessions[0].id != target.sessions[1].id, "imported ids do not conflict");

    check(writeBytes(arrayFile, "[{\"id\":\"ARRAY-ID\",\"name\":\"Bare array\","
                                "\"protocol\":\"ssh\",\"port\":2222}]"),
          "write bare array import file");
    check(tx::importSessions(arrayFile, target, err), "import bare array succeeds");
    check(target.sessions.size() == 3 && target.sessions[2].id != "ARRAY-ID" &&
              target.sessions[2].name == "Bare array" &&
              target.sessions[2].protocol == tx::ProtocolType::SSH &&
              target.sessions[2].port == 2222,
          "bare array sessions imported with fresh ids");

    // Old configs written before passphrase encryption must still import.
    const std::string legacyFile = tx::configDir() + "\\test_legacy_passphrase.json";
    check(writeBytes(legacyFile, "[{\"id\":\"LEGACY\",\"name\":\"Legacy\","
                                 "\"protocol\":\"ssh\",\"privateKeyPassphrase\":\"oldphrase\"}]"),
          "write legacy config with plaintext passphrase");
    tx::AppConfig legacyTarget;
    check(tx::importSessions(legacyFile, legacyTarget, err),
          "legacy config imports successfully");
    check(legacyTarget.sessions.size() == 1 &&
              legacyTarget.sessions[0].privateKeyPassphrase == "oldphrase",
          "legacy plaintext passphrase still readable");

    removeFile(configFile);
    removeFile(configFile + ".bak");
    removeFile(arrayFile);
    removeFile(arrayFile + ".bak");
    removeFile(legacyFile);
    removeFile(legacyFile + ".bak");
}

void testEncoding() {
    const std::string utf8 = u8"中文测试 TermX";
    const std::string gbk = tx::utf8ToGbk(utf8);
    check(!gbk.empty() && tx::gbkToUtf8(gbk) == utf8, "UTF-8 <-> GBK roundtrip");
    check(tx::gbkToUtf8("\xd6\xd0\xce\xc4") == u8"中文", "GBK known vector");
    check(tx::wideToUtf8(tx::utf8ToWide(utf8)) == utf8, "UTF-8 <-> wide roundtrip");
}

void testLog() {
    const std::string path = tx::configDir() + "\\logs\\nested\\session.log";
    removeFile(path);

    tx::SessionLog log;
    std::string err;
    check(!log.isOpen(), "log initially closed");
    check(log.open(path, err), "log opens and creates parent directories");
    check(log.isOpen() && log.path() == path, "log reports open state and path");
    const std::string first = "hello \xe4\xb8\xad\xe6\x96\x87\n";
    log.write(first.data(), first.size());
    log.close();
    check(!log.isOpen(), "log closes");

    check(log.open(path, err), "log reopens in append mode");
    const std::string second = "second line\n";
    log.write(second.data(), second.size());
    log.close();

    std::string content;
    check(readBytes(path, content), "log file readable");
    check(content == first + second, "log file contains appended content in order");
    removeFile(path);
}

void testMisc() {
    check(tx::uniqueId() != tx::uniqueId(), "uniqueId returns distinct values");
    check(tx::trim("  \t hi \r\n") == "hi", "trim removes whitespace");
    check(tx::lower("AbC-123") == "abc-123", "lower converts ASCII");
    check(!tx::formatTime("%Y-%m-%d %H:%M:%S").empty(), "formatTime produces output");
}

} // namespace

int main() {
    // Preserve any real user config and restore it after the tests.
    const std::string configPath = tx::configPath();
    std::string backup;
    const bool hadBackup = readBytes(configPath, backup);
    removeFile(configPath);

    std::string err;
    tx::AppConfig defaults;
    const bool defaultsOk = tx::loadConfig(defaults, err) &&
                            defaults.sessions.empty() && defaults.theme == "dark" &&
                            defaults.fontSize == 16 && defaults.showStatusBar;
    check(defaultsOk, "loadConfig with missing file returns defaults");

    testBase64();
    testCrypto();
    testConfigRoundTrip();
    testImportIds();
    testEncoding();
    testLog();
    testMisc();

    removeFile(configPath);
    if (hadBackup) writeBytes(configPath, backup);

    if (g_failures == 0) {
        std::cout << "ALL TESTS PASSED\n";
    } else {
        std::cout << "TEST FAILURES: " << g_failures << "\n";
    }
    return g_failures == 0 ? 0 : 1;
}
