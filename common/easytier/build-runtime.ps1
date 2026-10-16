# Build the pinned Windows IP-VPN runtime; capture/streaming code is untouched.
param(
  [Parameter(Mandatory=$true)][string]$EasyTierSource,
  [Parameter(Mandatory=$true)][string]$PnetSource,
  [Parameter(Mandatory=$true)][string]$Protoc,
  [Parameter(Mandatory=$true)][string]$LibClangDirectory
)
$ErrorActionPreference = 'Stop'
foreach ($name in @('VCToolsInstallDir','UniversalCRTSdkDir','UCRTVersion','WindowsSdkDir','WindowsSDKVersion')) {
  if (![Environment]::GetEnvironmentVariable($name)) { throw 'Run from an initialized Visual Studio x64 Developer PowerShell' }
}
if (!(Get-Command 7z -ErrorAction SilentlyContinue)) { throw 'Add 7-Zip to PATH before building YY-Thunks' }
$easyTierRoot = (Resolve-Path -LiteralPath $EasyTierSource).Path
$pnetRoot = (Resolve-Path -LiteralPath $PnetSource).Path
if (!(Test-Path -LiteralPath (Join-Path $easyTierRoot 'easytier/Cargo.toml')) -or
    !(Select-String -LiteralPath (Join-Path $easyTierRoot 'easytier/Cargo.toml') -SimpleMatch 'version = "2.6.4"')) { throw 'Expected EasyTier v2.6.4 source' }
if (!(Select-String -LiteralPath (Join-Path $pnetRoot 'Cargo.toml') -SimpleMatch 'version = "0.35.0"')) { throw 'Expected pnet_datalink 0.35.0 source' }
$vendor = Join-Path $easyTierRoot 'vendor/pnet_datalink'
if (Test-Path -LiteralPath $vendor) { throw 'Use a fresh source tree; vendor/pnet_datalink already exists' }
New-Item -ItemType Directory -Path $vendor -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $pnetRoot 'src') -Destination $vendor -Recurse
Get-ChildItem -LiteralPath $pnetRoot -File | Copy-Item -Destination $vendor
Push-Location $vendor
try {
  & git apply --check (Join-Path $PSScriptRoot 'pnet-no-npcap.patch')
  if ($LASTEXITCODE -ne 0) { throw 'pnet source differs from the pinned version' }
  & git apply (Join-Path $PSScriptRoot 'pnet-no-npcap.patch')
  if ($LASTEXITCODE -ne 0) { throw 'Could not apply pnet adapter patch' }
} finally { Pop-Location }
Push-Location $easyTierRoot
try {
  & git apply --check (Join-Path $PSScriptRoot 'beam-readonly-rpc.patch')
  if ($LASTEXITCODE -ne 0) { throw 'EasyTier RPC source differs from the pinned version' }
  & git apply (Join-Path $PSScriptRoot 'beam-readonly-rpc.patch')
  if ($LASTEXITCODE -ne 0) { throw 'Could not restrict the local RPC portal' }
  & git apply --check (Join-Path $PSScriptRoot 'beam-udp-buffer.patch')
  if ($LASTEXITCODE -ne 0) { throw 'EasyTier UDP source differs from the pinned version' }
  & git apply (Join-Path $PSScriptRoot 'beam-udp-buffer.patch')
  if ($LASTEXITCODE -ne 0) { throw 'Could not configure the UDP receive buffer' }
  # Module 0.1.6: keep one data path per peer (UDP first, switch only on a clear gain) and
  # never build tunnels over other VPN adapters, Teredo, 6to4 or link-local addresses.
  & git apply --check (Join-Path $PSScriptRoot 'beam-path-stability.patch')
  if ($LASTEXITCODE -ne 0) { throw 'EasyTier peer/connector source differs from the pinned version' }
  & git apply (Join-Path $PSScriptRoot 'beam-path-stability.patch')
  if ($LASTEXITCODE -ne 0) { throw 'Could not apply the path stability patch' }
} finally { Pop-Location }
Add-Content -LiteralPath (Join-Path $easyTierRoot 'Cargo.toml') -Value "`n[patch.crates-io]`npnet_datalink = { path = `"vendor/pnet_datalink`" }`n" -Encoding utf8
$env:PROTOC = (Resolve-Path -LiteralPath $Protoc).Path
$env:PROTOC_INCLUDE = Join-Path (Split-Path (Split-Path $env:PROTOC -Parent) -Parent) 'include'
$env:LIBCLANG_PATH = (Resolve-Path -LiteralPath $LibClangDirectory).Path
$env:BINDGEN_EXTRA_CLANG_ARGS = '--target=x86_64-pc-windows-msvc -fms-extensions -fms-compatibility ' +
  '-isystem "' + $env:VCToolsInstallDir + 'include" ' +
  '-isystem "' + $env:UniversalCRTSdkDir + 'Include/' + $env:UCRTVersion + '/ucrt" ' +
  '-isystem "' + $env:WindowsSdkDir + 'Include/' + $env:WindowsSDKVersion + 'um" ' +
  '-isystem "' + $env:WindowsSdkDir + 'Include/' + $env:WindowsSDKVersion + 'shared"'
$env:CARGO_BUILD_JOBS = '3'
# Static MSVC CRT avoids a new runtime installation on the server.
$env:RUSTFLAGS = '-C target-feature=+crt-static'
Push-Location $easyTierRoot
try {
  & cargo '+1.95.0' build -p easytier --release --bin easytier-core --bin easytier-cli
  if ($LASTEXITCODE -ne 0) { throw 'EasyTier build failed' }
} finally { Pop-Location }
Write-Output 'Built EasyTier IP VPN runtime. Verify the PE import table before packaging: Packet.dll must be absent.'
