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
    // FILE_FLAG_OVERLAPPED: write_line imposes a timeout (see below) so a
    // wedged/full pipe can never stall the warmup or service threads in an
    // unbounded WriteFile. Reads still wait indefinitely (they must).
    handle_ = CreateNamedPipeW(
        name.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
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
    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!overlapped.hEvent) {
        error = win32_message("CreateEventW(connect)");
        return false;
    }
    if (ConnectNamedPipe(handle_, &overlapped)) {
        CloseHandle(overlapped.hEvent);
        return true;
    }
    const DWORD code = GetLastError();
    if (code == ERROR_PIPE_CONNECTED) {
        CloseHandle(overlapped.hEvent);
        return true;
    }
    if (code != ERROR_IO_PENDING) {
        CloseHandle(overlapped.hEvent);
        error = win32_message("ConnectNamedPipe");
        return false;
    }
    // Overlapped connect pending: wait for the client (host opens promptly
    // after injection; blocking here is the service thread's normal idle).
    WaitForSingleObject(overlapped.hEvent, INFINITE);
    CloseHandle(overlapped.hEvent);
    return true;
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
    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!overlapped.hEvent) {
        error = win32_message("CreateEventW(read)");
        return false;
    }
    BOOL ok = ReadFile(handle_, chunk, sizeof(chunk), &read, &overlapped);
    DWORD code = ok ? ERROR_SUCCESS : GetLastError();
    if (!ok && code == ERROR_IO_PENDING) {
        WaitForSingleObject(overlapped.hEvent, INFINITE);
        ok = GetOverlappedResult(handle_, &overlapped, &read, FALSE);
        code = ok ? ERROR_SUCCESS : GetLastError();
    }
    CloseHandle(overlapped.hEvent);
    if (!ok) {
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
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!event) {
        error = win32_message("CreateEventW(write)");
        return false;
    }
    size_t written = 0;
    bool success = true;
    while (written < frame.size()) {
        OVERLAPPED overlapped{};
        overlapped.hEvent = event;
        DWORD chunk = 0;
        BOOL ok = WriteFile(handle_, frame.data() + written,
                            static_cast<DWORD>(frame.size() - written), &chunk, &overlapped);
        DWORD code = ok ? ERROR_SUCCESS : GetLastError();
        if (!ok && code == ERROR_IO_PENDING) {
            // Bounded wait: a wedged/full pipe must drop this event instead
            // of stalling the calling thread (warmup/service) forever.
            // Observed live: unbounded WriteFile blocked indefinitely in
            // both directions after the hellos, freezing attach progress.
            if (WaitForSingleObject(event, 1000) != WAIT_OBJECT_0) {
                CancelIoEx(handle_, &overlapped);
                WaitForSingleObject(event, 250);
                error = "Pipe write timed out.";
                success = false;
                break;
            }
            ok = GetOverlappedResult(handle_, &overlapped, &chunk, FALSE);
            code = ok ? ERROR_SUCCESS : GetLastError();
        }
        if (!ok) {
            if (code == ERROR_BROKEN_PIPE || code == ERROR_PIPE_NOT_CONNECTED) {
                error = "Client disconnected.";
            } else {
                error = win32_message("WriteFile(pipe)");
            }
            success = false;
            break;
        }
        if (chunk == 0) {
            error = "Pipe write returned zero bytes.";
            success = false;
            break;
        }
        written += chunk;
        ResetEvent(event);
    }
    CloseHandle(event);
    return success;
}

}  // namespace exeki
