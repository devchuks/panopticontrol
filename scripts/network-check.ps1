<#
.SYNOPSIS
  Batch 8 smoke check: runs the service with an isolated data folder and checks the passive
  network readings, persistence across a restart, the monthly cap alert and the consent gates.

.DESCRIPTION
  Starts nothing that sends traffic: no ping, LAN discovery, Wi-Fi scan or M-Lab test. It only
  confirms the M-Lab start is refused without the opt-in and the fresh acknowledgement.

  Steps:
    1. Refuses to run if any Panopticontrol service is already running (only one may run).
    2. Starts the service with LOCALAPPDATA pointed at build\network-check\<run>\.
    3. Passive totals over -Seconds, next to Windows' own adapter counters for the same interval.
       Note NetWorx's counter at the printed start and end times to compare with it too.
    4. Connections, DNS/hosts and SRUM: states and counts only (no addresses, names or hosts text).
    5. Cap alert: sets a 1-byte cap, which must raise exactly one alert for this month.
    6. Restart: stops with Ctrl+Break, starts again, checks usage, settings and the alert survived.
    7. Optional idle check (-IdleMinutes): CPU, memory, handles and threads every 15 s.
  Writes only build\network-check\ (the fixture data folder and the report). Remove the fixture
  afterwards with the off switch:
    $env:LOCALAPPDATA = '<printed fixture>'; .\scripts\stop-everything.ps1 -WhatIf

.EXAMPLE
  .\scripts\network-check.ps1 -Preset ci -Seconds 120
  .\scripts\network-check.ps1 -Preset ci -Seconds 120 -IdleMinutes 20
#>
param(
    [ValidateSet('debug', 'ci', 'release')] [string]$Preset = 'ci',
    [ValidateRange(70, 3600)] [int]$Seconds = 120,
    [ValidateRange(0, 60)] [int]$IdleMinutes = 0
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root "build\$Preset\panopticontrol-service.exe"
$client = Join-Path $root "build\$Preset\panopticontrol-pipe-client.exe"
foreach ($file in $exe, $client) { if (-not (Test-Path $file)) { throw "Not built yet: $file" } }

$running = @(Get-Process panopticontrol-service -ErrorAction SilentlyContinue)
if ($running) {
    Write-Host "A Panopticontrol service is already running (PID $($running.Id -join ', ')). Only one may run; stopping here."
    exit 1
}

$run = Get-Date -Format 'yyyyMMdd-HHmmss'
$fixture = Join-Path $root "build\network-check\$run"
New-Item -ItemType Directory -Force $fixture | Out-Null
$report = Join-Path $root "build\network-check\report-$run.txt"
function Say([string]$text) { Write-Host $text; Add-Content -Encoding utf8 -Path $report -Value $text }
$elevated = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
Say "Network check $run, preset $Preset, elevated $elevated, fixture $fixture"

# CreateProcess with its own process group, so Ctrl+Break reaches only the service.
Add-Type -Namespace Panopticontrol -Name Console -MemberDefinition @'
[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
public struct STARTUPINFO { public int cb; public string r1, desktop, title; public int x, y, w, h, cx, cy, fill, flags;
  public short show, r2; public IntPtr r3, stdIn, stdOut, stdErr; }
[StructLayout(LayoutKind.Sequential)]
public struct PROCESS_INFORMATION { public IntPtr process, thread; public int pid, tid; }
[DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
public static extern bool CreateProcess(string app, System.Text.StringBuilder cmd, IntPtr pa, IntPtr ta, bool inherit,
  uint flags, IntPtr env, string dir, ref STARTUPINFO si, out PROCESS_INFORMATION pi);
[DllImport("kernel32.dll")] public static extern bool GenerateConsoleCtrlEvent(uint ev, uint group);
[DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr h);
[DllImport("kernel32.dll")] public static extern uint GetConsoleProcessList(uint[] list, uint count);
[DllImport("kernel32.dll", SetLastError = true)] public static extern bool AttachConsole(uint pid);
[DllImport("kernel32.dll")] public static extern bool FreeConsole();
[DllImport("kernel32.dll")] public static extern bool SetConsoleCtrlHandler(IntPtr handler, bool add);
'@

# A console without a window (as agents use) is inherited and stays hidden; only no console at all
# would make Windows open a visible one for the service.
$noConsole = [Panopticontrol.Console]::GetConsoleProcessList((New-Object uint32[] 4), 4) -eq 0

function Start-AppService {
    $saved = $env:LOCALAPPDATA
    $env:LOCALAPPDATA = $fixture   # the child inherits the isolated data folder
    try {
        $si = New-Object Panopticontrol.Console+STARTUPINFO
        $si.cb = [Runtime.InteropServices.Marshal]::SizeOf($si)
        $pi = New-Object Panopticontrol.Console+PROCESS_INFORMATION
        $cmd = New-Object Text.StringBuilder "`"$exe`" --no-tray"
        # Its own process group, so Ctrl+Break reaches only the service. With no console of our own,
        # give the service a console without a window instead of a new visible one.
        $flags = 0x200   # CREATE_NEW_PROCESS_GROUP
        if ($noConsole) { $flags = $flags -bor 0x08000000 }   # CREATE_NO_WINDOW
        if (-not [Panopticontrol.Console]::CreateProcess($exe, $cmd, [IntPtr]::Zero, [IntPtr]::Zero, $false,
                $flags, [IntPtr]::Zero, $root, [ref]$si, [ref]$pi)) {
            $code = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
            throw "Could not start the Batch 8 service (Windows error $code)."
        }
        [void][Panopticontrol.Console]::CloseHandle($pi.thread)
        [void][Panopticontrol.Console]::CloseHandle($pi.process)
    } finally { $env:LOCALAPPDATA = $saved }
    $process = Get-Process -Id $pi.pid
    $null = $process.Handle   # open it now: .NET can read ExitCode later only if it held a handle before the exit
    for ($i = 0; $i -lt 60; $i++) {
        if ((Ask 'status') -ne $null) { return $process }
        Start-Sleep -Milliseconds 500
    }
    throw 'The service did not answer on its pipe within 30 s'
}

function Stop-AppService($process) {
    if ($noConsole) {
        # Join the service's hidden console just long enough to send Ctrl+Break, ignoring it ourselves.
        if (-not [Panopticontrol.Console]::AttachConsole([uint32]$process.Id)) {
            throw "Could not reach the service's console (Windows error $([Runtime.InteropServices.Marshal]::GetLastWin32Error()))."
        }
        [void][Panopticontrol.Console]::SetConsoleCtrlHandler([IntPtr]::Zero, $true)
        [void][Panopticontrol.Console]::GenerateConsoleCtrlEvent(1, [uint32]$process.Id)  # CTRL_BREAK_EVENT
        Start-Sleep -Milliseconds 200
        [void][Panopticontrol.Console]::FreeConsole()
        [void][Panopticontrol.Console]::SetConsoleCtrlHandler([IntPtr]::Zero, $false)
    } else {
        [void][Panopticontrol.Console]::GenerateConsoleCtrlEvent(1, [uint32]$process.Id)  # CTRL_BREAK_EVENT
    }
    if (-not $process.WaitForExit(30000)) { throw "Service PID $($process.Id) did not stop within 30 s" }
    return $process.ExitCode
}

# One request; returns the response data, or the error object for a refused request.
function Ask([string]$method, [hashtable]$params = @{}) {
    $json = ($params | ConvertTo-Json -Compress -Depth 5)
    # Pass JSON as one Windows argument without PowerShell 5.1 reinterpreting its quotes.
    $quotedJson = $json -replace '(\\*)"', '$1$1\"'
    $launch = [Diagnostics.ProcessStartInfo]::new()
    $launch.FileName = $client
    $launch.Arguments = "--request $method --params `"$quotedJson`""
    $launch.UseShellExecute = $false
    $launch.CreateNoWindow = $true
    $launch.RedirectStandardOutput = $true
    $launch.StandardOutputEncoding = [Text.Encoding]::UTF8
    $launch.RedirectStandardError = $true
    $process = [Diagnostics.Process]::Start($launch)
    try {
        # The client writes its server identification to stderr on success.
        $process.BeginErrorReadLine()
        $response = $process.StandardOutput.ReadToEnd()
        $process.WaitForExit()
    } finally {
        $process.Dispose()
    }
    foreach ($line in ($response -split '\r?\n')) {
        if ([string]::IsNullOrWhiteSpace($line)) { continue }
        $message = $line | ConvertFrom-Json
        if ($message.type -eq 'response') { if ($message.ok) { return $message.data } else { return $message.error } }
    }
    return $null
}

function Adapter-Bytes {
    $totals = @{}
    foreach ($a in Get-NetAdapter -ErrorAction SilentlyContinue | Where-Object Status -eq 'Up') {
        $s = Get-NetAdapterStatistics -Name $a.Name -ErrorAction SilentlyContinue
        if ($s) { $totals[$a.InterfaceGuid.Trim('{}').ToLower()] = [uint64]$s.ReceivedBytes + [uint64]$s.SentBytes }
    }
    return $totals
}

$failures = 0
function Check([bool]$ok, [string]$what) {
    if ($ok) { Say "  PASS $what" } else { Say "  FAIL $what"; $script:failures++ }
}

$service = Start-AppService
Say "Service PID $($service.Id) answering."

# 3. Passive totals versus Windows' own counters over the same interval.
Start-Sleep -Seconds 6   # first sample sets the baseline
$windowsStart = Adapter-Bytes
$usageStart = Ask 'network.usage'
Say "Passive interval start $(Get-Date -Format 'HH:mm:ss') (note NetWorx's total now)"
Start-Sleep -Seconds $Seconds
$windowsEnd = Adapter-Bytes
$usageEnd = Ask 'network.usage'
Say "Passive interval end   $(Get-Date -Format 'HH:mm:ss') (note NetWorx's total now)"
$ours = 0; $theirs = 0
foreach ($adapter in $usageEnd.adapters) {
    $before = @($usageStart.adapters | Where-Object id -eq $adapter.id)
    $start = if ($before) { [uint64]$before[0].month_received_bytes + [uint64]$before[0].month_sent_bytes } else { 0 }
    $delta = [uint64]$adapter.month_received_bytes + [uint64]$adapter.month_sent_bytes - $start
    $key = "$($adapter.id)".Trim('{}').ToLower()
    $win = if ($windowsStart.ContainsKey($key) -and $windowsEnd.ContainsKey($key)) { $windowsEnd[$key] - $windowsStart[$key] } else { $null }
    Say ("  adapter {0}: Panopticontrol {1:N0} bytes, Windows counters {2}" -f $adapter.name, $delta, $(if ($null -ne $win) { '{0:N0} bytes' -f $win } else { 'n/a' }))
    if ($null -ne $win) { $ours += $delta; $theirs += $win }
}
if ($theirs -gt 0) {
    $diff = [math]::Abs($ours - $theirs) / $theirs * 100
    Say ("  total: Panopticontrol {0:N0}, Windows {1:N0}, difference {2:N1}% (the service samples every 5 s, so up to one sample at each edge differs)" -f $ours, $theirs, $diff)
}
$snapshot = Ask 'network.snapshot'
Check ($snapshot.complete -eq $true -and @($snapshot.adapters).Count -gt 0) 'snapshot has adapters and a baseline'

# 4. States and counts only.
[void](Ask 'network.connections'); Start-Sleep -Seconds 6
$connections = Ask 'network.connections'
Say "  connections: state $($connections.state), $(@($connections.rows).Count) rows, truncated $($connections.truncated)"
Check ($connections.state -in 'ok', 'partial') 'connection table read on demand'
$config = Ask 'network.configuration'
Say "  configuration: DNS $($config.dns_state), hosts $($config.hosts.state), LAN adapters $(@($config.lan_adapters).Count)"
$srumStart = Ask 'network.srum_refresh'
$srum = $null
for ($i = 0; $i -lt 60 -and $srumStart.id; $i++) {
    Start-Sleep -Seconds 2
    $state = Ask 'network.diagnostic' @{ kind = 'srum' }
    if ($state.state -ne 'running') { $srum = $state.result; break }
}
if ($srum) {
    $days = @($srum.battery.days)
    $top = if ($days.Count -and @($days[0].apps).Count) { $days[0].apps[0].share_percent } else { 'n/a' }
    Say "  SRUM: overall $($srum.state); network $($srum.network.state) ($(@($srum.network.rows).Count) rows); battery $($srum.battery.state) ($($days.Count) days, top app share today $top%)"
} else { Say '  SRUM: no result within 2 minutes' }

# Consent gates: these are refused before any traffic.
$refused = Ask 'network.speed_start' @{ consent = 'mlab_public_ip_v1' }
Check ($refused.code -eq 'disabled') "M-Lab start refused while the opt-in is off ($($refused.code))"
[void](Ask 'network.settings' @{ allow_speed_test = $true })
$refused = Ask 'network.speed_start'
Check ($refused.code -eq 'consent_required') "M-Lab start refused without the fresh acknowledgement ($($refused.code))"
[void](Ask 'network.settings' @{ allow_speed_test = $false })

# 5. Cap alert: written with the next once-a-minute save.
[void](Ask 'network.settings' @{ cap_bytes = 1 })
Start-Sleep -Seconds 70
$alerted = Ask 'network.usage'
Check ($null -ne $alerted.cap_alert) 'a 1-byte cap raised this month''s alert'

# 6. Restart: totals, settings and alert survive.
$before = [uint64]$alerted.month_received_bytes + [uint64]$alerted.month_sent_bytes
$code = Stop-AppService $service
Check ($code -eq 0) "clean stop with Ctrl+Break (exit code $code)"
$service = Start-AppService
Say "Restarted, PID $($service.Id)."
$after = Ask 'network.usage'
$afterBytes = [uint64]$after.month_received_bytes + [uint64]$after.month_sent_bytes
Check ($afterBytes -ge $before) ("month total kept across the restart ({0:N0} -> {1:N0} bytes)" -f $before, $afterBytes)
Check (($after.cap_alert | ConvertTo-Json -Compress) -eq ($alerted.cap_alert | ConvertTo-Json -Compress)) 'the same single alert after the restart'
$settings = Ask 'network.settings'
Check ($settings.cap_bytes -eq 1 -and $settings.allow_speed_test -eq $false) 'settings kept across the restart'

# 7. Optional idle check with the window closed.
if ($IdleMinutes -gt 0) {
    Say "Idle check for $IdleMinutes minutes (every 15 s): CPU % of the whole PC, private MiB, handles, threads"
    $cores = [Environment]::ProcessorCount
    $end = (Get-Date).AddMinutes($IdleMinutes)
    $service.Refresh(); $lastCpu = $service.TotalProcessorTime; $lastAt = Get-Date
    $samples = @()
    while ((Get-Date) -lt $end) {
        Start-Sleep -Seconds 15
        $service.Refresh()
        $now = Get-Date
        $cpu = ($service.TotalProcessorTime - $lastCpu).TotalSeconds / ($now - $lastAt).TotalSeconds / $cores * 100
        $lastCpu = $service.TotalProcessorTime; $lastAt = $now
        $samples += [pscustomobject]@{ cpu = $cpu; mib = $service.PrivateMemorySize64 / 1MB; handles = $service.HandleCount; threads = $service.Threads.Count }
        Say ("  {0:HH:mm:ss} cpu {1:N3}% private {2:N1} MiB handles {3} threads {4}" -f $now, $cpu, ($service.PrivateMemorySize64 / 1MB), $service.HandleCount, $service.Threads.Count)
    }
    $avg = ($samples | Measure-Object cpu -Average).Average
    $mem = $samples | Measure-Object mib -Minimum -Maximum
    $han = $samples | Measure-Object handles -Minimum -Maximum
    Say ("  idle summary: CPU average {0:N3}%, private {1:N1}-{2:N1} MiB, handles {3}-{4}" -f $avg, $mem.Minimum, $mem.Maximum, $han.Minimum, $han.Maximum)
    Check ($avg -lt 1) 'idle CPU under 1%'
    # The service's own Job Object limit: 150 MB plus 200 MB while the file list is held in memory.
    Check ($mem.Maximum -lt 350) 'private memory under the service''s 350 MB limit (150 + 200 for the file list)'
}

$code = Stop-AppService $service
Check ($code -eq 0) "clean final stop (exit code $code)"
Say "Done: $failures failure(s). Report: $report"
Say "Remove the fixture with: `$env:LOCALAPPDATA = '$fixture'; .\scripts\stop-everything.ps1 -WhatIf"
exit $failures
