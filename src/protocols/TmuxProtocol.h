#pragma once

#include "../core/Types.h"

#include <atomic>
#include <memory>

namespace tx {

// Composition backend: a local shell or an SSH session that drives tmux.
class TmuxProtocol : public Protocol {
public:
    TmuxProtocol() = default;
    ~TmuxProtocol() override { close(); }

    bool connect(const SessionProfile& profile, std::string& err) override;
    void close() override;
    bool isOpen() const override;
    int readSome(char* buf, size_t len, int timeoutMs) override;
    bool writeAll(const char* data, size_t len) override;
    void setInitialSize(int cols, int rows) override;
    bool resize(int cols, int rows) override;
    std::string status() const override;

private:
    bool sendLine(const std::string& line, std::string& err);

    std::shared_ptr<Protocol> inner_;
    SessionProfile profile_;
    std::string transportLabel_;
    int cols_ = 80;
    int rows_ = 24;
    std::atomic<bool> closed_{true};
};

} // namespace tx
