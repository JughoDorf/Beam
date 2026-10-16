param([Parameter(Mandatory=$true)][string]$ClientExe)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Get-BeamUpgradeCandidates([string]$Target) {
    foreach ($candidate in @(Get-CimInstance Win32_Process -Filter "Name='Beam.exe'" -ErrorAction Stop)) {
        if ([string]::IsNullOrWhiteSpace($candidate.ExecutablePath)) {
            throw 'Cannot inspect a running Beam process. Close Beam before updating.'
        }
        if ([string]::Equals([IO.Path]::GetFullPath($candidate.ExecutablePath), $Target, [StringComparison]::OrdinalIgnoreCase)) {
            $candidate
        }
    }
}

function Invoke-BeamClientClose([string]$Target) {
    try {
        if (![IO.Path]::IsPathRooted($Target) -or [IO.Path]::GetFileName($Target) -ine 'Beam.exe') {
            throw 'Expected an absolute path to the installed Beam.exe.'
        }
        $Target = [IO.Path]::GetFullPath($Target)
        $watch = [Diagnostics.Stopwatch]::StartNew()
        foreach ($candidate in @(Get-BeamUpgradeCandidates $Target)) {
            $process = Get-Process -Id $candidate.ProcessId -ErrorAction SilentlyContinue
            if ($null -eq $process -or $process.HasExited) { continue }
            # Recheck the executable on the process object before sending WM_CLOSE.
            if (![string]::Equals([IO.Path]::GetFullPath($process.Path), $Target, [StringComparison]::OrdinalIgnoreCase)) { continue }
            [Console]::WriteLine('Closing the Beam client being updated...')
            if (!$process.CloseMainWindow()) {
                [Console]::WriteLine('Beam has no closable window. Exit Beam and retry the update.')
                return 2
            }
            $remaining = [Math]::Max(0, 10000 - [int]$watch.ElapsedMilliseconds)
            if (!$process.WaitForExit($remaining)) {
                [Console]::WriteLine('Beam is still running. Exit Beam and retry the update.')
                return 2
            }
        }
        if (@(Get-BeamUpgradeCandidates $Target).Count -ne 0) {
            [Console]::WriteLine('Beam restarted during the update. Exit Beam and retry.')
            return 2
        }
        return 0
    } catch {
        [Console]::WriteLine('Cannot prepare the client update: ' + $_.Exception.Message)
        return 3
    }
}

# Tests dot-source the policy with fake process objects. An installer runs this entry.
if ($MyInvocation.InvocationName -ne '.') { exit (Invoke-BeamClientClose $ClientExe) }
