#include "pipe.h"

#include <vector>

namespace exeki {
namespace {

std::string win32_message(const char* prefix) {
    return std::string(prefix) + " failed with error " + std::to_string(GetLastError()) + ".";
}

}  // namespace

bool Pipe::create(const std::wstring& name, std::string& error) {
    close();
    handle_ = CreateNamedPipeW(
        name.c_str(),
        PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1,
        1024 * 1024,
        1024 * 1024,
        0,
        nullptr);
    if (handle_ == INVALID_HANDLE_VALUE) {
        error = win32_message("CreateNamedPipeW");
        return false;
    }
    buffer_.clear();
    return true;
}

bool Pipe::connect(std::string& error) {
    if (handle_ == INVALID_HANDLE_VALUE) {
        error = "Pipe is not open.";
        return false;
    }
    if (ConnectNamedPipe(handle_, nullptr)) return true;
    const DWORD code = GetLastError();
    if (code == ERROR_PIPE_CONNECTED) return true;
    error = win32_message("ConnectNamedPipe");
    return false;
}

void Pipe::disconnect() {
    if (handle_ != INVALID_HANDLE_VALUE) DisconnectNamedPipe(handle_);
    buffer_.clear();
}

void Pipe::close() {
    if (handle_ != INVALID_HANDLE_VALUE) {
        DisconnectNamedPipe(handle_);
        CloseHandle(handle_);
        handle_ = INVALID_HANDLE_VALUE;
    }
    buffer_.clear();
}

bool Pipe::fill(std::string& error) {
    char chunk[4096];
    DWORD read = 0;
    if (!ReadFile(handle_, chunk, sizeof(chunk), &read, nullptr)) {
        const DWORD code = GetLastError();
        if (code == ERROR_BROKEN_PIPE || code == ERROR_PIPE_NOT_CONNECTED) return false;
        error = win32_message("ReadFile(pipe)");
        return false;
    }
    if (read == 0) return false;
    buffer_.append(chunk, read);
    return true;
}

int Pipe::read_line(std::string& line, size_t limit, std::string& error) {
    for (;;) {
        const size_t newline = buffer_.find('\n');
        if (newline != std::string::npos) {
            line.assign(buffer_.data(), newline);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            buffer_.erase(0, newline + 1);
            return 1;
        }
        if (buffer_.size() > limit) {
            error = "Pipe frame exceeded the configured limit.";
            return -1;
        }
        if (!fill(error)) {
            if (!error.empty()) return -1;
            return 0;
        }
    }
}

bool Pipe::write_line(const std::string& line, std::string& error) {
    std::lock_guard<std::mutex> lock(write_mutex_);
    std::string frame = line;
    frame.push_back('\n');
    size_t written = 0;
    while (written < frame.size()) {
        DWORD chunk = 0;
        if (!WriteFile(handle_, frame.data() + written, static_cast<DWORD>(frame.size() - written), &chunk, nullptr)) {
            const DWORD code = GetLastError();
            if (code == ERROR_BROKEN_PIPE || code == ERROR_PIPE_NOT_CONNECTED) {
                error = "Client disconnected.";
            } else {
                error = win32_message("WriteFile(pipe)");
            }
            return false;
        }
        if (chunk == 0) {
            error = "Pipe write returned zero bytes.";
            return false;
        }
        written += chunk;
    }
    return true;
}

}  // namespace exeki
