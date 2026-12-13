#include <Windows.h>

#include <process.h>

#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "exeki_launch.h"
#include "json.h"
#include "luau_host.h"
#include "pipe.h"

namespace {

constexpr size_t kMaxFrame = 2 * 1024 * 1024 + 4096;
constexpr int kProtocolVersion = 1;

std::mutex g_status_mutex;
std::string g_last_status;

void remember_status(const std::string& text) {
    std::lock_guard<std::mutex> lock(g_status_mutex);
    g_last_status = text;
}

std::string current_status() {
    std::lock_guard<std::mutex> lock(g_status_mutex);
    return g_last_status;
}

// Temporary attach diagnostics: appends milestone lines to
// %TEMP%\exeki-payload.log so a stuck attach can be traced stage by stage
// (ExekiStart -> service thread -> connect/hello -> warmup scheduling ->
// timer entry -> emits) without a debugger attached to Roblox.
std::mutex g_log_mutex;

void payload_log(const std::string& message) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    wchar_t path[MAX_PATH]{};
    const DWORD len = GetTempPathW(MAX_PATH, path);
    if (!len || len >= MAX_PATH) return;
    std::wstring full(path, len);
    full += L"exeki-payload.log";
    HANDLE file = CreateFileW(full.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    const std::string line = "[" + std::to_string(GetTickCount64()) + " tid=" +
                             std::to_string(GetCurrentThreadId()) + "] " + message + "\r\n";
    DWORD written = 0;
    WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    CloseHandle(file);
}

bool write_event(const std::shared_ptr<exeki::Pipe>& pipe, const std::string& kind, const std::string& run_id,
                 const std::string& text) {
    if (!pipe) return false;
    std::string line;
    if (kind == "status") {
        line = "{\"kind\":\"status\",\"status\":\"" + exeki::json::escape(text) + "\"}";
    } else {
        line = "{\"kind\":\"" + exeki::json::escape(kind) + "\",\"run_id\":\"" +
               exeki::json::escape(run_id) + "\",\"text\":\"" + exeki::json::escape(text) + "\"}";
    }
    std::string error;
    return pipe->write_line(line, error);
}

struct ServiceContext {
    std::shared_ptr<exeki::Pipe> pipe;
    exeki::LaunchArgs args;
    HANDLE timer_queue = nullptr;
    HANDLE timer = nullptr;
};

void service_loop(ServiceContext context);

// Runs on a threadpool worker (ntdll TppWorkerThread start address), which
// Hyperion treats as trusted. A raw std::thread start in unwhitelisted
// mapped memory is terminated by the LdrInitializeThunk instrumentation
// callback, so the pipe service must not use std::thread.
void CALLBACK timer_service_entry(PVOID parameter, BOOLEAN) {
    payload_log("timer_service_entry entered");
    service_loop(*static_cast<ServiceContext*>(parameter));
    payload_log("timer_service_entry returned");
}

unsigned __stdcall fallback_service_entry(void* parameter) {
    payload_log("fallback_service_entry entered");
    service_loop(*static_cast<ServiceContext*>(parameter));
    payload_log("fallback_service_entry returned");
    return 0;
}

// Warmup (up to 60s) runs on its own timer-queue worker so the service loop
// below is free to read pipe commands — notably detach — the whole time.
void CALLBACK timer_warmup_entry(PVOID, BOOLEAN) {
    payload_log("timer_warmup_entry entered");
    exeki::HostRunWarmup();
    payload_log("timer_warmup_entry returned");
}

unsigned __stdcall fallback_warmup_entry(void*) {
    payload_log("fallback_warmup_entry entered");
    exeki::HostRunWarmup();
    payload_log("fallback_warmup_entry returned");
    return 0;
}

void destroy_service_context(ServiceContext* context) {
    if (!context) return;
    if (context->timer) {
        DeleteTimerQueueTimer(context->timer_queue, context->timer, INVALID_HANDLE_VALUE);
        context->timer = nullptr;
    }
    if (context->timer_queue) {
        DeleteTimerQueueEx(context->timer_queue, INVALID_HANDLE_VALUE);
        context->timer_queue = nullptr;
    }
    delete context;
}

void send_hello(const std::shared_ptr<exeki::Pipe>& pipe, const exeki::LaunchArgs& args) {
    const bool ready = exeki::HostReady();
    std::string status = ready ? "ready" : "initializing";
    std::string detail;
    {
        std::lock_guard<std::mutex> lock(g_status_mutex);
        detail = g_last_status;
    }
    if (!ready && detail.rfind("error:", 0) == 0) status = "error";
    std::string line = "{\"kind\":\"hello\",\"protocol\":" + std::to_string(kProtocolVersion) +
                       ",\"pid\":" + std::to_string(args.target_pid) +
                       ",\"client\":\"" + exeki::json::escape(args.client_version) +
                       "\",\"status\":\"" + exeki::json::escape(status) +
                       "\",\"text\":\"" + exeki::json::escape(detail) + "\"}";
    std::string error;
    pipe->write_line(line, error);
}

void send_command_error(const std::shared_ptr<exeki::Pipe>& pipe, const std::string& run_id,
                        const std::string& text) {
    write_event(pipe, "error", run_id, text);
    if (!run_id.empty()) write_event(pipe, "completed", run_id, "");
}

std::string field_string(const std::map<std::string, exeki::json::Value>& object, const char* key) {
    const auto it = object.find(key);
    return it == object.end() ? std::string() : it->second.string;
}

bool has_field(const std::map<std::string, exeki::json::Value>& object, const char* key) {
    return object.find(key) != object.end();
}

// Returns true when the client asked to detach.
bool handle_command(const std::shared_ptr<exeki::Pipe>& pipe, const std::string& line) {
    std::map<std::string, exeki::json::Value> object;
    std::string error;
    if (!exeki::json::parse_object(line, object, error)) {
        write_event(pipe, "error", "", "Malformed command: " + error);
        return false;
    }

    const std::string command = field_string(object, "command");
    if (command == "execute") {
        const std::string run_id = field_string(object, "run_id");
        if (run_id.empty() || run_id.size() > 128) {
            send_command_error(pipe, "", "The run identifier is invalid.");
            return false;
        }
        if (!has_field(object, "source")) {
            send_command_error(pipe, run_id, "The execute command has no source.");
            return false;
        }
        std::string enqueue_error;
        if (!exeki::HostEnqueue(run_id, field_string(object, "source"), enqueue_error)) {
            send_command_error(pipe, run_id, enqueue_error);
        }
        return false;
    }

    if (command == "cancel") {
        const std::string run_id = field_string(object, "run_id");
        if (run_id.empty()) {
            send_command_error(pipe, "", "The cancel command has no run identifier.");
            return false;
        }
        exeki::HostCancel(run_id);
        return false;
    }

    if (command == "ping") {
        uint64_t id = 0;
        const auto it = object.find("id");
        if (it != object.end() && it->second.is_number) id = it->second.number;
        std::string ping_error;
        pipe->write_line("{\"kind\":\"pong\",\"id\":" + std::to_string(id) + "}", ping_error);
        return false;
    }

    if (command == "detach") {
        exeki::HostShutdown();
        write_event(pipe, "status", "", "detached");
        return true;
    }

    write_event(pipe, "error", "", "Unknown executor command.");
    return false;
}

void service_loop(ServiceContext context) {
    const auto pipe = context.pipe;
    const exeki::LaunchArgs& args = context.args;
    payload_log("service_loop entered, timer_queue=" +
                std::to_string(reinterpret_cast<uintptr_t>(context.timer_queue)));

    // Accept the host connection BEFORE warmup. Warmup runs on a separate
    // timer-queue worker below; doing it before ConnectNamedPipe would
    // deadlock progress reporting (the UI waits for hello, the payload
    // waits for warmup, and emit() inside warmup writes to a pipe with no
    // reader). Connect first, say hello (initializing), then warm up
    // while this loop reads commands.
    for (;;) {
        std::string connect_error;
        if (!pipe->connect(connect_error)) {
            Sleep(250);
            continue;
        }
        payload_log("pipe connected");
        send_hello(pipe, args);
        payload_log("hello sent");
        break;
    }

    std::string init_error;
    const bool initialized = exeki::HostInitialize(
        args, pipe,
        [pipe](const std::string& kind, const std::string& run_id, const std::string& text) {
            if (kind == "status") {
                remember_status(text);
                const bool ok = write_event(pipe, kind, run_id, text);
                payload_log(std::string("emit status ok=") + (ok ? "1" : "0") + ": " + text.substr(0, 512));
                return;
            }
            write_event(pipe, kind, run_id, text);
        },
        init_error);
    payload_log(std::string("HostInitialize -> ") + (initialized ? "ok" : "FAIL: ") +
                (initialized ? std::string() : init_error));
    if (!initialized) {
        remember_status("error: " + init_error);
        send_hello(pipe, args);
    } else {
        send_hello(pipe, args);
        // Schedule warmup on a timer-queue worker (trusted thread start)
        // and fall through to the read loop immediately, so detach is
        // honored during the locate loop instead of after it.
        bool warmup_scheduled = false;
        HANDLE warmup_queue = context.timer_queue;
        if (!warmup_queue) {
            // Context copy raced the queue publication (or the _beginthreadex
            // service fallback is in use). A fresh queue is leaked for the
            // process lifetime, like the service context itself.
            warmup_queue = CreateTimerQueue();
        }
        if (warmup_queue) {
            HANDLE warmup_timer = nullptr;
            warmup_scheduled = CreateTimerQueueTimer(&warmup_timer, warmup_queue,
                                                     timer_warmup_entry, nullptr, 0, 0,
                                                     WT_EXECUTELONGFUNCTION) != FALSE;
        }
        payload_log(std::string("warmup timer scheduled=") + (warmup_scheduled ? "1" : "0") +
                    " queue=" + std::to_string(reinterpret_cast<uintptr_t>(warmup_queue)) +
                    " gle=" + std::to_string(GetLastError()));
        if (!warmup_scheduled) {
            const uintptr_t fallback =
                _beginthreadex(nullptr, 0, fallback_warmup_entry, nullptr, 0, nullptr);
            payload_log(std::string("warmup fallback thread=") + std::to_string(fallback));
            if (fallback) CloseHandle(reinterpret_cast<HANDLE>(fallback));
        }
    }

    // The pipe is already connected (and hello already sent) at this point.
    // Do NOT ConnectNamedPipe again here: the redundant connect+hello on an
    // already-connected pipe is suspected of wedging pipe state (observed:
    // after it, writes in both directions blocked in NtWriteFile while the
    // opposite ends sat in NtReadFile). Only reconnect after a disconnect.
    bool connected = true;
    for (;;) {
        if (!connected) {
            std::string connect_error;
            if (!pipe->connect(connect_error)) {
                Sleep(250);
                continue;
            }
            send_hello(pipe, args);
            connected = true;
        }
        bool detach_requested = false;
        for (;;) {
            std::string line;
            std::string read_error;
            const int result = pipe->read_line(line, kMaxFrame, read_error);
            if (result <= 0) break;
            payload_log("command received: " + line.substr(0, 80));
            if (handle_command(pipe, line)) {
                detach_requested = true;
                break;
            }
        }
        if (detach_requested) {
            // End the service loop and close the pipe handle so the
            // pipe name frees up and the same PID can be re-injected
            // without restarting Roblox. The pump chunk exits via
            // __exeki_alive() on its next tick.
            payload_log("detach: closing pipe and ending service loop");
            pipe->close();
            return;
        }
        pipe->disconnect();
        connected = false;
    }
}

}  // namespace

extern "C" __declspec(dllexport) int __stdcall ExekiStart(exeki::LaunchArgs* args) {
    if (!args || args->magic != exeki::kLaunchMagic || args->version != exeki::kLaunchVersion) {
        return static_cast<int>(exeki::PayloadStatus::MissingStart);
    }

    std::wstring pipe_name = args->pipe_name;
    if (pipe_name.empty()) {
        pipe_name = L"\\\\.\\pipe\\exeki-" + std::to_wstring(args->target_pid);
    }

    payload_log("ExekiStart pid=" + std::to_string(args->target_pid));
    try {
        auto pipe = std::make_shared<exeki::Pipe>();
        std::string error;
        if (!pipe->create(pipe_name, error)) {
            payload_log("pipe create FAILED: " + error);
            return static_cast<int>(exeki::PayloadStatus::PipeFailure);
        }
        payload_log("pipe created");

        // .pdata already registered in bootstrap before CRT entry (single owner).

        auto* context = new ServiceContext();
        context->pipe = pipe;
        context->args = *args;

        HANDLE queue = CreateTimerQueue();
        if (queue) {
            // Publish the queue BEFORE creating the (due-immediately) service
            // timer: service_loop copies the context by value on entry and
            // uses timer_queue to schedule warmup. Storing it afterwards
            // raced the callback — the copy could see nullptr, warmup fell
            // back to a raw thread start in mapped memory, Hyperion killed
            // it, and attach sat at bare "initializing" forever with the
            // warmup loop (and its deadline error) never running.
            context->timer_queue = queue;
            HANDLE timer = nullptr;
            if (CreateTimerQueueTimer(&timer, queue, timer_service_entry, context, 0, 0, WT_EXECUTELONGFUNCTION)) {
                context->timer = timer;
                payload_log("service timer created");
                return 0;
            }
            payload_log("service timer FAILED gle=" + std::to_string(GetLastError()));
            context->timer_queue = nullptr;
            DeleteTimerQueueEx(queue, INVALID_HANDLE_VALUE);
        }

        const uintptr_t fallback = _beginthreadex(nullptr, 0, fallback_service_entry, context, 0, nullptr);
        payload_log("service fallback thread=" + std::to_string(fallback));
        if (!fallback) {
            delete context;
            return static_cast<int>(exeki::PayloadStatus::ThreadFailure);
        }
        CloseHandle(reinterpret_cast<HANDLE>(fallback));
        // Context is intentionally leaked for process lifetime (detached service).
    } catch (...) {
        return static_cast<int>(exeki::PayloadStatus::ThreadFailure);
    }
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}
