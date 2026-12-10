<#
.SYNOPSIS
  Removes every trace of Panopticontrol from this PC: the off switch.

.DESCRIPTION
  1. Stops any running Panopticontrol process.
  2. Stops and deletes the Panopticontrol Windows service, if one is installed (needs admin).
  3. Stops any event-tracing (ETW) sessions whose name starts with "Panopticontrol".
  4. Deletes the data folder (%LOCALAPPDATA%\Panopticontrol): logs, temp files, history.
  5. Checks that nothing is left and reports it.

  Asks before each step by default. -WhatIf shows what it would do without doing anything.
  -Confirm:$false runs without asking (for scripts and tests).

.EXAMPLE
  .\scripts\stop-everything.ps1 -WhatIf
  .\scripts\stop-everything.ps1
  .\scripts\stop-everything.ps1 -Confirm:$false
#>
[CmdletBinding(SupportsShouldProcess = $true, ConfirmImpact = 'High')]
param(
    # Keep the data folder (only stop processes, the service and tracing sessions).
    [switch]$KeepData
)

$ErrorActionPreference = 'Stop'
$processNames = @('panopticontrol-service')
$serviceName = 'Panopticontrol'
$etwPrefix = 'Panopticontrol'
$problems = @()

# ---- 1. Processes
foreach ($p in @(Get-Process -Name $processNames -ErrorAction SilentlyContinue)) {
    if ($PSCmdlet.ShouldProcess("$($p.Name) (PID $($p.Id))", 'Stop process')) {
        Stop-Process -Id $p.Id -Force
        try { Wait-Process -Id $p.Id -Timeout 10 -ErrorAction Stop } catch { }
        Write-Host "Stopped $($p.Name) (PID $($p.Id))"
    }
}

# ---- 2. Windows service (none exists before batch 10)
$service = Get-Service -Name $serviceName -ErrorAction SilentlyContinue
if ($service) {
    if ($PSCmdlet.ShouldProcess("service '$serviceName'", 'Stop and delete')) {
        if ($service.Status -ne 'Stopped') { Stop-Service -Name $serviceName -Force }
        & sc.exe delete $serviceName | Out-Null
        if ($LASTEXITCODE -ne 0) { $problems += "could not delete service '$serviceName' (run as administrator)" }
        else { Write-Host "Deleted service '$serviceName'" }
    }
}

# ---- 3. Event-tracing sessions (none exist before batch 14)
$etwLines = @()
try { $etwLines = @(& logman.exe query -ets 2>$null) } catch { }
foreach ($line in $etwLines) {
    $name = ($line.Trim() -split '\s+')[0]
    if ($name -like "$etwPrefix*") {
        if ($PSCmdlet.ShouldProcess("tracing session '$name'", 'Stop')) {
            & logman.exe stop $name -ets | Out-Null
            if ($LASTEXITCODE -ne 0) { $problems += "could not stop tracing session '$name' (run as administrator)" }
            else { Write-Host "Stopped tracing session '$name'" }
        }
    }
}

# ---- 4. Data folder
if (-not $env:LOCALAPPDATA) { throw 'LOCALAPPDATA is not set; refusing to guess the data folder.' }
$dataDir = Join-Path $env:LOCALAPPDATA 'Panopticontrol'
# Safety: only ever delete a folder that is exactly <LOCALAPPDATA>\Panopticontrol.
if ((Split-Path -Leaf $dataDir) -ne 'Panopticontrol' -or (Split-Path -Parent $dataDir) -ne $env:LOCALAPPDATA.TrimEnd('\')) {
    throw "Unexpected data folder path '$dataDir'; refusing to delete."
}
if (-not $KeepData -and (Test-Path -LiteralPath $dataDir)) {
    if ($PSCmdlet.ShouldProcess($dataDir, 'Delete folder and everything in it (permanent)')) {
        Remove-Item -LiteralPath $dataDir -Recurse -Force
        Write-Host "Deleted $dataDir"
    }
}

# ---- 5. Check
if (-not $WhatIfPreference) {
    if (Get-Process -Name $processNames -ErrorAction SilentlyContinue) { $problems += 'a Panopticontrol process is still running' }
    if (Get-Service -Name $serviceName -ErrorAction SilentlyContinue) { $problems += "service '$serviceName' still exists" }
    if (-not $KeepData -and (Test-Path -LiteralPath $dataDir)) { $problems += "$dataDir still exists" }
}

if ($WhatIfPreference) {
    Write-Host 'WhatIf: nothing was changed.'
    exit 0
}
if ($problems.Count -gt 0) {
    $problems | ForEach-Object { Write-Warning $_ }
    exit 1
}
Write-Host 'Panopticontrol: nothing left running or stored.'
exit 0
