<#
.SYNOPSIS
  Stops Panopticontrol and recycles its data: the off switch.

.DESCRIPTION
  1. Stops any running Panopticontrol process.
  2. Stops and deletes the Panopticontrol Windows service, if one is installed (needs admin).
  3. Stops any event-tracing (ETW) sessions named "Panopticontrol-Live".
  4. Moves the data folder (%LOCALAPPDATA%\Panopticontrol) to the Recycle Bin.
  5. Checks the app is stopped and reports the result.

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
$processNames = @('panopticontrol_window', 'panopticontrol-service')
$serviceName = 'Panopticontrol'
$traceName = 'Panopticontrol-Live'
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
    if ($name -eq $traceName) {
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
# Safety: only ever move a folder that is exactly <LOCALAPPDATA>\Panopticontrol.
if ((Split-Path -Leaf $dataDir) -ne 'Panopticontrol' -or (Split-Path -Parent $dataDir) -ne $env:LOCALAPPDATA.TrimEnd('\')) {
    throw "Unexpected data folder path '$dataDir'; refusing to move it."
}
if (-not $KeepData -and (Test-Path -LiteralPath $dataDir)) {
    if ($PSCmdlet.ShouldProcess($dataDir, 'Move data folder to the Recycle Bin')) {
        try {
            $directory = Get-Item -LiteralPath $dataDir -Force
            if (-not $directory.PSIsContainer -or ($directory.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                throw 'Expected an ordinary Panopticontrol data directory.'
            }

            $shell = New-Object -ComObject Shell.Application
            $recycleBin = $shell.NameSpace(10) # ssfBITBUCKET
            if ($null -eq $recycleBin) { throw 'The Recycle Bin is unavailable.' }
            $existingPaths = @($recycleBin.Items() | Where-Object Name -eq $directory.Name | ForEach-Object Path)

            # Suppress progress and error dialogs. Keep warnings about permanent deletion enabled.
            $recycleBin.MoveHere($directory.FullName, 0x4404) # FOF_SILENT | FOF_NOERRORUI | FOF_WANTNUKEWARNING

            # MoveHere has no return value and can complete asynchronously.
            $recycled = $null
            for ($attempt = 0; $attempt -lt 50; $attempt++) {
                if (-not (Test-Path -LiteralPath $dataDir)) {
                    $recycled = $recycleBin.Items() | Where-Object {
                        $_.Name -eq $directory.Name -and
                        $existingPaths -notcontains $_.Path -and
                        $_.ExtendedProperty('System.Recycle.DeletedFrom') -eq $directory.Parent.FullName
                    } | Select-Object -First 1
                    if ($null -ne $recycled) { break }
                }
                Start-Sleep -Milliseconds 100
            }
            if ($null -eq $recycled) { throw 'Windows did not confirm a recoverable Recycle Bin entry.' }
            Write-Host "Moved $dataDir to the Recycle Bin."
        } catch {
            $problems += "Could not recycle '$dataDir'. $($_.Exception.Message)"
        }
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
$remainingTraces = @()
try { $remainingTraces = @(& logman.exe query -ets 2>$null) } catch { }
if ($remainingTraces -match ('^\s*' + [regex]::Escape($traceName) + '\s')) {
    $problems += "tracing session '$traceName' still exists"
}
if ($problems.Count -gt 0) {
    $problems | ForEach-Object { Write-Warning $_ }
    exit 1
}
if ($KeepData) {
    Write-Host 'Panopticontrol is stopped. Data cleanup skipped.'
} else {
    Write-Host 'Panopticontrol is stopped. Its data folder is clear.'
}
exit 0
