$ErrorActionPreference = "Stop"

$required = @("node", "npm", "cargo", "rustc", "cmake", "git")
foreach ($tool in $required) {
  if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
    throw "Required build tool '$tool' was not found. Install Node.js 22, Rust stable, CMake, and Visual Studio C++ Build Tools."
  }
}

$root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$workerSource = Join-Path $root "src-tauri\worker"
$workerBuild = Join-Path $workerSource "build"

cmake -S $workerSource -B $workerBuild -A x64 -DCMAKE_CONFIGURATION_TYPES=Release
if ($LASTEXITCODE -ne 0) { throw "Luau worker configuration failed." }
cmake --build $workerBuild --config Release --parallel
if ($LASTEXITCODE -ne 0) { throw "Luau worker build failed." }

Push-Location $root
try {
  npm ci
  if ($LASTEXITCODE -ne 0) { throw "Frontend dependency installation failed." }
  npm run tauri -- build
  if ($LASTEXITCODE -ne 0) { throw "Tauri Windows packaging failed." }
} finally {
  Pop-Location
}
