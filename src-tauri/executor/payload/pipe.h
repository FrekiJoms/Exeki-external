#pragma once

#include <Windows.h>

#include <mutex>
#include <string>

namespace exeki {

class Pipe {
public:
    Pipe() = default;
    ~Pipe() { close(); }

    Pipe(const Pipe&) = delete;
    Pipe& operator=(const Pipe&) = delete;

    bool create(const std::wstring& name, std::string& error);
    bool connect(std::string& error);
    void disconnect();
    void close();

    // Returns 1 for a line, 0 for a clean disconnect, and -1 for an error.
    int read_line(std::string& line, size_t limit, std::string& error);
    bool write_line(const std::string& line, std::string& error);

private:
    bool fill(std::string& error);

    HANDLE handle_ = INVALID_HANDLE_VALUE;
    std::string buffer_;
    std::mutex write_mutex_;
};

}  // namespace exeki
