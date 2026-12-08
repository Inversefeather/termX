#include "TCPProtocol.h"

namespace tx {

bool TCPProtocol::connect(const SessionProfile& profile, std::string& err)
{
    return connectTo(profile.host, profile.port, 8000, err);
}

std::string TCPProtocol::status() const
{
    if (!isOpen())
        return "TCP: not connected";
    return "TCP " + host_ + ":" + std::to_string(port_);
}

} // namespace tx
