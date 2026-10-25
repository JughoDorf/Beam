$ErrorActionPreference = 'Stop'
$helper = Join-Path $PSScriptRoot 'scripts/beam/dependencies.py'
if (Get-Command python -ErrorAction SilentlyContinue) {
    & python $helper --platform windows
} elseif (Get-Command py -ErrorAction SilentlyContinue) {
    & py -3 $helper --platform windows
} else {
    throw 'Python 3.11+ is required. Existing dependencies have not been changed.'
}
if ($LASTEXITCODE -ne 0) { throw 'Dependency verification/installation failed; see output above.' }
