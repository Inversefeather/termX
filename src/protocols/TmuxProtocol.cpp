#include "TmuxProtocol.h"

#include "SSHProtocol.h"
#include "ShellProtocol.h"

#include <cctype>

namespace tx {

namespace {

// Keep the session name to a conservative safe character set, then wrap it
// in quotes appropriate for the shell that will parse the command line.
std::string safeSessionName(const std::string& name)
{
    std::string result;
    for (unsigned char c : name) {
        if (std::isalnum(c) || c == '_' || c == '-' || c == '.')
            result.push_back(static_cast<char>(c));
    }
    return result.empty() ? std::string("main") : result;
}

} // namespace

bool TmuxProtocol::sendLine(const std::string& line, std::string& err)
{
    if (!inner_) {
        err = "tmux backend is not connected";
        return false;
    }
    const std::string payload = line + "\r\n";
    if (!inner_->writeAll(payload.data(), payload.size())) {
        err = "failed to send tmux command";
        return false;
    }
    return true;
}

bool TmuxProtocol::connect(const SessionProfile& profile, std::string& err)
{
    close();
    profile_ = profile;

    const bool useSsh = profile.tmuxTransport == "ssh";
    std::shared_ptr<Protocol> backend;

    if (useSsh) {
        auto ssh = std::make_shared<SSHProtocol>();
        ssh->setInitialSize(cols_, rows_);
        SessionProfile sub;
        sub.host = profile.host;
        sub.port = profile.port == 0 ? 22 : profile.port;
        sub.username = profile.username;
        sub.password = profile.password;
        sub.privateKeyPath = profile.privateKeyPath;
        sub.privateKeyPassphrase = profile.privateKeyPassphrase;
        if (!ssh->connect(sub, err))
            return false;
        backend = ssh;
        transportLabel_ = "ssh";
    } else {
        auto shell = std::make_shared<ShellProtocol>();
        shell->setInitialSize(cols_, rows_);
        SessionProfile sub;
        sub.useConPty = profile.useConPty;
        sub.workingDir = profile.workingDir;
        sub.shellPath = profile.shellPath.empty()
                            ? "C:\\Windows\\System32\\cmd.exe"
                            : profile.shellPath;
        if (!shell->connect(sub, err))
            return false;
        backend = shell;
        transportLabel_ = "local";
    }

    inner_ = backend;
    closed_.store(false);

    const std::string session = safeSessionName(profile.tmuxSession);
    const std::string quoted = useSsh ? "'" + session + "'" : "\"" + session + "\"";

    std::string command = "tmux ";
    if (profile.tmuxControlMode)
        command += "-CC ";
    command += "new-session -A -s " + quoted;
    if (!sendLine(command, err))
        return false;

    if (!profile.initialCommand.empty() && !sendLine(profile.initialCommand, err))
        return false;

    return true;
}

void TmuxProtocol::close()
{
    bool expected = false;
    if (!closed_.compare_exchange_strong(expected, true))
        return;
    if (inner_)
        inner_->close();
    inner_.reset();
}

bool TmuxProtocol::isOpen() const
{
    return !closed_.load() && inner_ && inner_->isOpen();
}

int TmuxProtocol::readSome(char* buf, size_t len, int timeoutMs)
{
    if (!isOpen())
        return -1;
    return inner_->readSome(buf, len, timeoutMs);
}

bool TmuxProtocol::writeAll(const char* data, size_t len)
{
    if (!isOpen())
        return false;
    return inner_->writeAll(data, len);
}

void TmuxProtocol::setInitialSize(int cols, int rows)
{
    if (cols > 0 && rows > 0) {
        cols_ = cols;
        rows_ = rows;
    }
}

bool TmuxProtocol::resize(int cols, int rows)
{
    if (cols > 0 && rows > 0) {
        cols_ = cols;
        rows_ = rows;
    }
    if (!isOpen())
        return false;
    // The inner backend updates its own PTY (ConPTY / SSH pty / NAWS), which
    // is the terminal size tmux needs to see.
    return inner_->resize(cols, rows);
}

std::string TmuxProtocol::status() const
{
    if (!isOpen())
        return "Tmux: not connected";
    return "Tmux (" + transportLabel_ + ") -> " + inner_->status();
}

} // namespace tx
