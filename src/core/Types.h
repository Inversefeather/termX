#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tx {

enum class ProtocolType {
    SSH = 0,
    Telnet = 1,
    TCP = 2,
    Shell = 3,
    Serial = 4,
    Tmux = 5
};

const char* protocolName(ProtocolType t);
ProtocolType protocolFromName(const std::string& name);

struct SessionProfile {
    std::string id;
    std::string name;

    ProtocolType protocol = ProtocolType::SSH;

    // SSH / Telnet / TCP / Tmux(remote)
    std::string host;
    uint16_t port = 22;
    std::string username;
    std::string password;            // decrypted in memory only
    bool savePassword = false;       // stored encrypted with Windows DPAPI
    std::string privateKeyPath;
    std::string privateKeyPassphrase;

    // Shell
    // Empty / "TermX" / "builtin" => in-process TermX Virtual Shell.
    // Any other value is treated as an explicit external shell executable.
    std::string shellPath;
    std::string workingDir;          // empty => %USERPROFILE%
    bool useConPty = true;

    // Serial
    std::string comPort = "COM3";
    uint32_t baudRate = 115200;
    int dataBits = 8;
    int stopBits = 1;                // 1 or 2
    std::string parity = "none";     // none/odd/even/mark/space
    std::string flowControl = "none";// none/rtscts/xonxoff

    // Tmux
    std::string tmuxTransport = "ssh"; // "ssh" or "local"
    std::string tmuxSession = "main";
    bool tmuxControlMode = false;

    // Common
    std::string initialCommand;      // first command sent after connection
    std::vector<std::string> macros; // sent sequentially after login
    std::string logPath;             // empty => logging disabled
    std::string encoding = "utf-8";  // utf-8 / gbk
    int colorScheme = 0;
    int fontSize = 16;
};

// Terminal-side protocol contract. All methods may be called from different
// threads, but never concurrently for writeAll/resize (the UI serializes them).
class Protocol {
public:
    virtual ~Protocol() = default;

    // Establish connection. Returns true on success, otherwise fills err.
    virtual bool connect(const SessionProfile& profile, std::string& err) = 0;

    // Close connection; must be idempotent and safe to call from UI thread.
    virtual void close() = 0;

    virtual bool isOpen() const = 0;

    // Blocking read with timeout in milliseconds.
    //  >0  number of bytes read
    //   0  timeout / no data available
    //  -1  connection closed or fatal error
    virtual int readSome(char* buf, size_t len, int timeoutMs) = 0;

    // Write all bytes; returns false on failure.
    virtual bool writeAll(const char* data, size_t len) = 0;

    // Capture the terminal grid before connect() so the PTY is created at the
    // correct size. Default calls resize(); protocols whose resize() needs a
    // live channel may override to just remember the size.
    virtual void setInitialSize(int cols, int rows) { resize(cols, rows); }

    // Terminal window size change (PTY / NAWS / ConPTY).
    virtual bool resize(int cols, int rows) = 0;

    virtual std::string status() const = 0;
};

std::shared_ptr<Protocol> makeProtocol(ProtocolType type);
// Chooses the implementation based on the profile: Shell sessions without an
// explicit executable use the built-in virtual shell instead of cmd.exe.
std::shared_ptr<Protocol> makeProtocolFor(const SessionProfile& profile);

} // namespace tx
