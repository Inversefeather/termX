#pragma once

#include "SocketBase.h"

namespace tx {

class TCPProtocol : public SocketBase {
public:
    bool connect(const SessionProfile& profile, std::string& err) override;

    std::string status() const override;
};

} // namespace tx
