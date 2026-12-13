$ErrorActionPreference = "Stop"

$required = @("node", "npm", "cargo", "rustc", "cmake", "git")
foreach ($tool in $required) {
  if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
    throw "Required build tool '$tool' was not found. Install Node.js 22, Rust stable, CMake, and Visual Studio C++ Build Tools."
  }
}

$root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$executorSource = Join-Path $root "src-tauri\executor"
$executorBuild = Join-Path $executorSource "build"

# Build the Roblox executor (injector + payload). The Tauri bundle expects
# exeki-injector.exe, exeki-payload.dll, and the profile JSON files next to
# CMakeLists.txt in src-tauri/executor (see bundle.resources in
# tauri.conf.json); CI copies the same four artifacts after building.
# The standalone Luau worker under src-tauri/worker is not built: the host
# does not invoke it (every run goes through the executor).
cmake -S $executorSource -B $executorBuild -A x64 -DCMAKE_CONFIGURATION_TYPES=Release
if ($LASTEXITCODE -ne 0) { throw "Executor configuration failed." }
cmake --build $executorBuild --config Release --parallel
if ($LASTEXITCODE -ne 0) { throw "Executor build failed." }
ctest --test-dir $executorBuild -C Release --output-on-failure
if ($LASTEXITCODE -ne 0) { throw "Executor self-test failed." }

Copy-Item (Join-Path $executorBuild "Release\exeki-injector.exe") (Join-Path $executorSource "exeki-injector.exe") -Force
Copy-Item (Join-Path $executorBuild "Release\exeki-payload.dll") (Join-Path $executorSource "exeki-payload.dll") -Force
Copy-Item (Join-Path $executorSource "profiles\roblox-0.749.json") (Join-Path $executorSource "roblox-0.749.json") -Force
Copy-Item (Join-Path $executorSource "profiles\roblox-0.750.json") (Join-Path $executorSource "roblox-0.750.json") -Force

Push-Location $root
try {
  npm ci
  if ($LASTEXITCODE -ne 0) { throw "Frontend dependency installation failed." }
  npm run tauri -- build
  if ($LASTEXITCODE -ne 0) { throw "Tauri Windows packaging failed." }
  & (Join-Path $PSScriptRoot "package-installer.ps1")
  if ($LASTEXITCODE -ne 0) { throw "Custom Windows installer packaging failed." }
} finally {
  Pop-Location
}
