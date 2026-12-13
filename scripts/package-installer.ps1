$ErrorActionPreference = "Stop"

$root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$tauriConfigPath = Join-Path $root "src-tauri\tauri.conf.json"
$tauriConfig = Get-Content -Raw -Path $tauriConfigPath | ConvertFrom-Json
$version = $tauriConfig.version
if ([string]::IsNullOrWhiteSpace($version)) {
  throw "Could not read app version from $tauriConfigPath."
}

$installerManifest = Join-Path $root "installer\src-tauri\Cargo.toml"
$installerStubExe = Join-Path $root "installer\src-tauri\target\release\exeki-installer.exe"

$payloadFiles = @(
  @{ Source = (Join-Path $root "src-tauri\target\release\exeki-external.exe"); Entry = "exeki-external.exe" },
  @{ Source = (Join-Path $root "src-tauri\executor\exeki-injector.exe"); Entry = "executor/exeki-injector.exe" },
  @{ Source = (Join-Path $root "src-tauri\executor\exeki-payload.dll"); Entry = "executor/exeki-payload.dll" },
  @{ Source = (Join-Path $root "src-tauri\executor\roblox-0.749.json"); Entry = "executor/roblox-0.749.json" },
  @{ Source = (Join-Path $root "src-tauri\executor\roblox-0.750.json"); Entry = "executor/roblox-0.750.json" }
)

foreach ($item in $payloadFiles) {
  if (-not (Test-Path $item.Source -PathType Leaf)) {
    throw "Missing required runtime file for installer payload: $($item.Source)"
  }
}

Write-Host "Building Exeki External installer stub (v$version)..."
cargo build --release --manifest-path $installerManifest
if ($LASTEXITCODE -ne 0) {
  throw "Installer stub build failed."
}
if (-not (Test-Path $installerStubExe -PathType Leaf)) {
  throw "Expected installer stub executable was not produced: $installerStubExe"
}

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$bundleDir = Join-Path $root "src-tauri\target\release\bundle\installer"
New-Item -ItemType Directory -Force -Path $bundleDir | Out-Null

$tempDir = Join-Path ([System.IO.Path]::GetTempPath()) ("exeki-pkg-" + [System.Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force -Path $tempDir | Out-Null

$zipPath = Join-Path $tempDir "payload.zip"
$outputExe = Join-Path $bundleDir "Exeki-External_${version}_x64-setup.exe"

try {
  $archive = [System.IO.Compression.ZipFile]::Open($zipPath, [System.IO.Compression.ZipArchiveMode]::Create)
  try {
    foreach ($item in $payloadFiles) {
      [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
        $archive,
        $item.Source,
        $item.Entry,
        [System.IO.Compression.CompressionLevel]::Optimal
      ) | Out-Null
    }
  } finally {
    $archive.Dispose()
  }

  $outStream = [System.IO.File]::Open($outputExe, [System.IO.FileMode]::Create, [System.IO.FileAccess]::Write)
  try {
    $stubStream = [System.IO.File]::OpenRead($installerStubExe)
    try {
      $stubStream.CopyTo($outStream)
    } finally {
      $stubStream.Dispose()
    }

    $zipStream = [System.IO.File]::OpenRead($zipPath)
    try {
      $zipStream.CopyTo($outStream)
    } finally {
      $zipStream.Dispose()
    }
  } finally {
    $outStream.Dispose()
  }

  # Verify the combined SFX executable opens cleanly as a ZIP archive
  $verifyZip = [System.IO.Compression.ZipFile]::OpenRead($outputExe)
  try {
    $entryNames = @($verifyZip.Entries | ForEach-Object { $_.FullName })
    foreach ($item in $payloadFiles) {
      if ($entryNames -notcontains $item.Entry) {
        throw "SFX verification failed: missing entry '$($item.Entry)' in $outputExe"
      }
      $entryObj = $verifyZip.GetEntry($item.Entry)
      if ($null -eq $entryObj -or $entryObj.Length -le 0) {
        throw "SFX verification failed: empty entry '$($item.Entry)' in $outputExe"
      }
    }
  } finally {
    $verifyZip.Dispose()
  }

  $sizeMb = [Math]::Round((Get-Item $outputExe).Length / 1MB, 2)
  Write-Host "Packaged custom installer: $outputExe ($sizeMb MB)"
} finally {
  if (Test-Path $tempDir) {
    Remove-Item -Path $tempDir -Recurse -Force -ErrorAction SilentlyContinue
  }
}
