# Test the production upgrade guard using fake processes; never query/close real apps.
param([Parameter(Mandatory=$true)][string]$Helper)
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
$script:target='C:\Temp\beam2-client-upgrade-test\Client\Beam.exe'
$script:foreign='C:\Temp\beam2-other-portable\Beam.exe'
$script:candidates=@()
$script:processes=@{}
$script:closed=@()
$script:queryFails=$false
function Get-CimInstance {
    param($ClassName,$Filter,$ErrorAction)
    if($script:queryFails){throw 'Mock query failed'}
    $script:candidates | Where-Object { !$script:processes.ContainsKey($_.ProcessId) -or !$script:processes[$_.ProcessId].HasExited }
}
function Get-Process {param($Id,$ErrorAction) $script:processes[$Id]}
. $Helper -ClientExe $script:target
function Assert-Upgrade($Condition,[string]$Message) {if(!$Condition){throw $Message}}
function New-FakeClient([int]$Id,[string]$Path,[bool]$Accept,[bool]$Exit) {
    $p=[pscustomobject]@{Id=$Id;Path=$Path;HasExited=$false;Accept=$Accept;Exit=$Exit;Wait=-1}
    $p | Add-Member ScriptMethod CloseMainWindow { $script:closed+= $this.Id;return $this.Accept }
    $p | Add-Member ScriptMethod WaitForExit {param($Milliseconds) $this.Wait=$Milliseconds;$this.HasExited=$this.Exit;return $this.Exit}
    $script:processes[$Id]=$p
    $script:candidates+= [pscustomobject]@{ProcessId=$Id;ExecutablePath=$Path}
    return $p
}
Assert-Upgrade ((Invoke-BeamClientClose $script:target) -eq 0) 'Fresh install must not close anything'
$other=New-FakeClient 1 $script:foreign $true $true
Assert-Upgrade ((Invoke-BeamClientClose $script:target) -eq 0) 'Portable client must not block this installation'
Assert-Upgrade ($script:closed.Count -eq 0) 'Unrelated client was closed'
$own=New-FakeClient 2 $script:target.ToUpperInvariant() $true $true
Assert-Upgrade ((Invoke-BeamClientClose $script:target) -eq 0) 'Selected client must close before copying'
Assert-Upgrade ($script:closed.Count -eq 1 -and $script:closed[0] -eq 2) 'Wrong process was closed'
Assert-Upgrade ($own.Wait -ge 0 -and $own.Wait -le 10000) 'Exit wait is not bounded'
$tray=New-FakeClient 3 $script:target $false $false
Assert-Upgrade ((Invoke-BeamClientClose $script:target) -eq 2) 'A refused close must block replacement'
Assert-Upgrade (!$tray.HasExited) 'A refused close was forcibly terminated'
$tray.HasExited=$true
$hung=New-FakeClient 4 $script:target $true $false
Assert-Upgrade ((Invoke-BeamClientClose $script:target) -eq 2) 'A client that stays alive must block replacement'
Assert-Upgrade (!$hung.HasExited) 'A hung client was forcibly terminated'
$hung.HasExited=$true
$script:queryFails=$true
Assert-Upgrade ((Invoke-BeamClientClose $script:target) -eq 3) 'An inspection failure must not claim success'
$script:queryFails=$false
Assert-Upgrade ((Invoke-BeamClientClose 'C:\Temp\other.exe') -eq 3) 'Unexpected executable accepted'
$reused=New-FakeClient 5 $script:target $true $true
$reused.Path=$script:foreign
Assert-Upgrade ((Invoke-BeamClientClose $script:target) -eq 2) 'A changed process identity must block replacement'
Assert-Upgrade (!($script:closed -contains 5)) 'A changed process identity was closed'
Write-Host 'PASS: client upgrade scope, graceful exit, bounded waits, refusal, inspection errors and changed identity; no real apps touched'
