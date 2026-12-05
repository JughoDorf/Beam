param(
    [Parameter(Mandatory)] [string] $ClientBuild,
    [Parameter(Mandatory)] [string] $RuntimeDirectory,
    [Parameter(Mandatory)] [string] $Destination,
    [switch] $Installer
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$source = (Resolve-Path -LiteralPath $ClientBuild).Path
$runtime = (Resolve-Path -LiteralPath $RuntimeDirectory).Path
$stage = (Resolve-Path -LiteralPath $Destination).Path
if (@(Get-ChildItem -LiteralPath $stage -Force).Count) { throw 'Expected an empty client stage' }

$app = if ($Installer) { 'Beam.exe' } else { 'beam-rust-client.exe' }
$exe = Join-Path $stage $app
Copy-Item -LiteralPath (Join-Path $source 'beam-rust-client.exe') -Destination $exe
$libraries = Join-Path $root 'client/libs/windows/lib/x64'
foreach ($name in @('avcodec-63.dll', 'avutil-61.dll', 'dav1d.dll', 'libcrypto-3-x64.dll',
                    'libssl-3-x64.dll', 'opus.dll', 'SDL3.dll')) {
    Copy-Item -LiteralPath (Join-Path $libraries $name) -Destination $stage
}
foreach ($name in @('vcruntime140.dll', 'vcruntime140_1.dll')) {
    Copy-Item -LiteralPath (Join-Path $runtime $name) -Destination $stage
}
Copy-Item -LiteralPath (Join-Path $root 'client/app/res/fonts/Onest-OFL.txt') -Destination $stage

$version = & $exe --version
if ($LASTEXITCODE -ne 0 -or $version -notmatch '^beam-rust-client (\d+\.\d+\.\d+(?:-dev\.\d+)?)$') {
    throw 'Expected a runnable Rust client with a Beam version'
}
$Matches[1]
