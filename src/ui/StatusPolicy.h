#pragma once

#include <algorithm>
#include <cctype>
#include <string>

namespace tx {

// Build the compact left-hand status label for an active session.
//   protoName: display name, e.g. "Shell", "SSH"
//   status:    protocol status; for the built-in Shell it is
//              "TermX Virtual Shell - <logical path>"
//   host:      session host, used for network protocols
// Examples: "shell · /home/admin", "ssh · 10.40.21.2"
inline std::string statusLabel(const std::string& protoName,
                               const std::string& status,
                               const std::string& host) {
    std::string proto = protoName;
    std::transform(proto.begin(), proto.end(), proto.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (proto.empty()) proto = "session";

    std::string where;
    if (proto == "shell") {
        const std::string marker = " - ";
        const std::string::size_type p = status.rfind(marker);
        where = (p == std::string::npos) ? status : status.substr(p + marker.size());
        if (where.empty()) where = "/";
    } else {
        where = host.empty() ? std::string("-") : host;
    }
    return proto + " \xc2\xb7 " + where;
}

} // namespace tx
