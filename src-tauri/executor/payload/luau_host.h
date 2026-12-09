#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "exeki_launch.h"

namespace exeki {

class Pipe;

// kind is one of: status, output, warning, error, compile_error, completed,
// stopped. The payload's pipe layer turns these into protocol lines.
using HostEmitter = std::function<void(const std::string& kind, const std::string& run_id, const std::string& text)>;

// Validates the runtime profile and installs the VM sentinels. Returns
// false when the profile is unusable. Does NOT run the locate loop: the
// caller schedules HostRunWarmup on a separate worker so the pipe service
// loop stays free to handle detach/execute during the (up to 60s) warmup.
bool HostInitialize(const LaunchArgs& args, std::shared_ptr<Pipe> pipe, HostEmitter emitter, std::string& error);

// Runs the ScriptContext/Lua-state locate loop and schedules the in-client
// pump. Must be called on a threadpool/timer-queue worker (trusted start
// address), never on a raw std::thread started in mapped memory. Blocks
// until ready, error, timeout, or HostShutdown.
void HostRunWarmup();

// Stops the locator/pump bookkeeping. The mapped image is intentionally never
// unloaded; Roblox may still reference code allocated in this module.
void HostShutdown();

bool HostReady();

// Queues a run. The Roblox scheduler thread performs everything that touches
// the Lua state, so this function never calls into Luau itself.
bool HostEnqueue(const std::string& run_id, const std::string& source, std::string& error);

// Cooperative cancellation. Output and completion shims observe the flag.
void HostCancel(const std::string& run_id);

}  // namespace exeki
