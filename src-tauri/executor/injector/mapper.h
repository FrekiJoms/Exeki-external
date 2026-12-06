#pragma once

#include <Windows.h>

#include <string>
#include <vector>

#include "exeki_launch.h"
#include "pe.h"
#include "process.h"

namespace exeki {

struct InjectOptions {
    std::wstring payload_path;
    std::wstring pipe_name;
    LaunchArgs args;
    bool suspend_all = false;
    bool erase_headers = true;
};

// Maps payload_path into the target, resolves imports and relocations, installs
// TLS, hijacks a target thread for the bootstrap, and waits for ExekiStart to
// report success. No remote thread is created.
bool inject(HANDLE process, const std::vector<RemoteModule>& modules, const InjectOptions& options, std::string& error);

}  // namespace exeki
