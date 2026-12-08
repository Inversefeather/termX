#include "Types.h"

#include "../protocols/SSHProtocol.h"
#include "../protocols/TelnetProtocol.h"
#include "../protocols/TCPProtocol.h"
#include "../protocols/ShellProtocol.h"
#include "../protocols/SerialProtocol.h"
#include "../protocols/TmuxProtocol.h"
#include "../protocols/VirtualShellProtocol.h"

#include "StringUtil.h"

#include <algorithm>
#include <cctype>

namespace tx {

const char* protocolName(ProtocolType t)
{
    switch (t) {
    case ProtocolType::SSH:   return "SSH";
    case ProtocolType::Telnet: return "Telnet";
    case ProtocolType::TCP:   return "TCP";
    case ProtocolType::Shell: return "Shell";
    case ProtocolType::Serial: return "Serial";
    case ProtocolType::Tmux:  return "Tmux";
    default:                  return "Unknown";
    }
}

ProtocolType protocolFromName(const std::string& name)
{
    std::string lower(name);
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    if (lower == "ssh")    return ProtocolType::SSH;
    if (lower == "telnet") return ProtocolType::Telnet;
    if (lower == "tcp")    return ProtocolType::TCP;
    if (lower == "shell")  return ProtocolType::Shell;
    if (lower == "serial") return ProtocolType::Serial;
    if (lower == "tmux")   return ProtocolType::Tmux;

    // No dedicated "unknown" value exists; SSH is the historical default.
    return ProtocolType::SSH;
}

std::shared_ptr<Protocol> makeProtocol(ProtocolType type)
{
    switch (type) {
    case ProtocolType::SSH:    return std::make_shared<SSHProtocol>();
    case ProtocolType::Telnet: return std::make_shared<TelnetProtocol>();
    case ProtocolType::TCP:    return std::make_shared<TCPProtocol>();
    case ProtocolType::Shell:  return std::make_shared<ShellProtocol>();
    case ProtocolType::Serial: return std::make_shared<SerialProtocol>();
    case ProtocolType::Tmux:   return std::make_shared<TmuxProtocol>();
    default:                   return nullptr;
    }
}

namespace {

bool usesVirtualShell(const std::string& shellPath)
{
    const std::string value = lower(trim(shellPath));
    return value.empty() || value == "termx" || value == "builtin" ||
           value == "internal" || value == "virtual" ||
           value == "termx virtual shell";
}

} // namespace

std::shared_ptr<Protocol> makeProtocolFor(const SessionProfile& profile)
{
    if (profile.protocol == ProtocolType::Shell && usesVirtualShell(profile.shellPath))
        return std::make_shared<VirtualShellProtocol>();
    return makeProtocol(profile.protocol);
}

} // namespace tx
