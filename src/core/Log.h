#pragma once

#include <cstddef>
#include <cstdio>
#include <string>

namespace tx {

class SessionLog {
public:
    ~SessionLog();

    // Open in append mode, creating parent directories when needed.
    bool open(const std::string& path, std::string& err);
    void write(const char* data, size_t len);
    void close();
    bool isOpen() const;
    std::string path() const;

private:
    FILE* fp_ = nullptr;
    std::string path_;
};

} // namespace tx
