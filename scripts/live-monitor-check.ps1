<#
.SYNOPSIS
  Checks the Batch 14 named pipe and ETW lifecycle with isolated local data.

.DESCRIPTION
  Run from Windows PowerShell 5.1 as administrator after arranging the project's live-test slot
  and restore point. Traffic stays on loopback. Only the test service is deliberately crashed.
  The report records state, counts and resource use without process names or file paths.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)] [string]$HandoffPath,
    [ValidateSet('ci', 'debug')] [string]$Preset = 'ci',
    [ValidateRange(10, 1200)] [int]$IdleSeconds = 60
)

$ErrorActionPreference = 'Stop'
$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
if (-not ([Security.Principal.WindowsPrincipal]$identity).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Administrator Windows PowerShell is required.'
}
$root = Split-Path -Parent $PSScriptRoot
$exe = (Resolve-Path -LiteralPath (Join-Path $root "build\$Preset\panopticontrol-service.exe")).ProviderPath
$client = (Resolve-Path -LiteralPath (Join-Path $root "build\$Preset\panopticontrol-pipe-client.exe")).ProviderPath
$handoff = (Resolve-Path -LiteralPath $HandoffPath).ProviderPath
$run = [Guid]::NewGuid().ToString('N')
$base = Join-Path $root 'build\live-monitor-check'
$fixture = Join-Path $base $run
$dataDir = Join-Path $fixture 'Panopticontrol'
$traceName = 'Panopticontrol-Live'
$slotPattern = '(?m)^\*\*Live-test slot: [^\r\n]+'
$held = "**Live-test slot: held by Batch 14 service check** (run $run)."
$previousLocal = $env:LOCALAPPDATA
$service = $null
$serviceStarted = $null
$subscriber = $null
$prepared = $false

function Change-Slot([string]$expected, [string]$line) {
    $body = [IO.File]::ReadAllText($handoff)
    $current = [regex]::Match($body, $slotPattern)
    if (-not $current.Success -or -not $current.Value.StartsWith($expected, [StringComparison]::Ordinal)) {
        throw 'The shared live-test slot has a different owner.'
    }
    $next = $body.Substring(0, $current.Index) + $line + $body.Substring($current.Index + $current.Length)
    [IO.File]::WriteAllText($handoff, $next, [Text.UTF8Encoding]::new($false))
}

function Assert-Slot {
    $current = [regex]::Match([IO.File]::ReadAllText($handoff), $slotPattern)
    if (-not $current.Success -or $current.Value -cne $held) { throw 'The shared slot was lost.' }
}

function Assert-ServiceOwnership($owned, $started) {
    foreach ($process in @(Get-Process -Name panopticontrol-service,panopticontrol_window -ErrorAction SilentlyContinue)) {
        if ($null -eq $owned -or $process.Id -ne $owned.Id -or $process.StartTime -ne $started -or $process.Path -ne $exe) {
            throw 'A different Panopticontrol process is running.'
        }
    }
    if (Get-Service -Name Panopticontrol -ErrorAction SilentlyContinue) {
        throw 'An installed Panopticontrol service is present.'
    }
}

function Trace-Exists {
    & logman.exe query $traceName -ets 2>$null | Out-Null
    $status = $LASTEXITCODE
    # logman returns this code when no session owns the exact name.
    if ($status -eq -2144337918) { return $false }
    if ($status -ne 0) { throw "ETW lookup failed during $phase (exit $status)." }
    return $true
}

function Launch([string]$file, [string]$arguments, [bool]$capture) {
    $spec = [Diagnostics.ProcessStartInfo]::new()
    $spec.FileName = $file
    $spec.WorkingDirectory = $root
    $spec.Arguments = $arguments
    $spec.UseShellExecute = $false
    $spec.CreateNoWindow = $true
    if ($capture) {
        $spec.RedirectStandardOutput = $true
        $spec.RedirectStandardError = $true
        $spec.StandardOutputEncoding = [Text.Encoding]::UTF8
    }
    $process = [Diagnostics.Process]::Start($spec)
    if (-not $capture) { return $process }
    return [pscustomobject]@{ Process = $process; Output = $process.StandardOutput.ReadToEndAsync();
                              Errors = $process.StandardError.ReadToEndAsync() }
}

function Finish-Client($job, [int]$timeout) {
    try {
        if (-not $job.Process.WaitForExit($timeout)) { $job.Process.Kill(); throw 'Pipe client timed out.' }
        if ($job.Process.ExitCode -ne 0) { return }
        foreach ($line in ($job.Output.Result -split '\r?\n')) {
            if ($line) { $line | ConvertFrom-Json }
        }
    } finally {
        $job.Process.Dispose()
    }
}

function Request([string]$method, [hashtable]$params = @{}) {
    $json = $params | ConvertTo-Json -Compress
    # Keep each quoted JSON argument intact in Windows PowerShell 5.1.
    $quoted = $json -replace '(\\*)"', '$1$1\"'
    $argsText = '--request {0} --params "{1}"' -f $method, $quoted
    $messages = @(Finish-Client (Launch $client $argsText $true) 8000)
    $response = $messages | Where-Object type -eq 'response' | Select-Object -First 1
    if ($response.ok) { return $response.data }
    return $null
}

function Wait-For([scriptblock]$condition, [string]$message) {
    $deadline = [Diagnostics.Stopwatch]::StartNew()
    do {
        if (& $condition) { return }
        Start-Sleep -Milliseconds 250
    } while ($deadline.Elapsed.TotalSeconds -lt 20)
    throw $message
}

function Send-Loopback {
    $loopback = [Net.IPAddress]::Loopback
    $listener = [Net.Sockets.TcpListener]::new($loopback, 0)
    $sender = [Net.Sockets.TcpClient]::new()
    $receiver = $null
    $packet = New-Object byte[] 8192
    try {
        $listener.Start()
        $sender.Connect($loopback, $listener.LocalEndpoint.Port)
        $receiver = $listener.AcceptTcpClient()
        $receiver.ReceiveTimeout = 3000
        $sender.GetStream().Write($packet, 0, $packet.Length)
        $read = $receiver.GetStream().Read($packet, 0, $packet.Length)
        if ($read -le 0) { throw 'TCP loopback did not deliver bytes.' }
    } finally {
        if ($null -ne $receiver) { $receiver.Dispose() }
        $sender.Dispose()
        $listener.Stop()
    }

    $endpoint = [Net.IPEndPoint]::new($loopback, 0)
    $udpSender = [Net.Sockets.UdpClient]::new($endpoint)
    $udpReceiver = [Net.Sockets.UdpClient]::new($endpoint)
    try {
        $udpReceiver.Client.ReceiveTimeout = 3000
        [void]$udpSender.Send($packet, 512, $udpReceiver.Client.LocalEndPoint)
        if ($udpReceiver.Receive([ref]$endpoint).Length -ne 512) { throw 'UDP loopback did not deliver bytes.' }
    } finally {
        $udpSender.Dispose()
        $udpReceiver.Dispose()
    }
}

function Write-DummyFile([string]$target) {
    $buffer = New-Object byte[] (1024 * 1024)
    $stream = [IO.FileStream]::new($target, [IO.FileMode]::Create, [IO.FileAccess]::Write,
                                   [IO.FileShare]::Read, 65536, [IO.FileOptions]::WriteThrough)
    try {
        $stream.Write($buffer, 0, $buffer.Length)
        $stream.Flush($true)
    } finally {
        $stream.Dispose()
    }
}

$phase = 'preflight'
Assert-ServiceOwnership $null $null
if (Trace-Exists) { throw 'An existing Batch 14 trace already owns the live target.' }
Change-Slot '**Live-test slot: free**' $held
try {
    if (Test-Path -LiteralPath $fixture) { throw 'The fixture already exists.' }
    New-Item -ItemType Directory -Path $fixture -Force | Out-Null
    foreach ($path in @((Join-Path $root 'build'), $base, $fixture)) {
        $item = Get-Item -LiteralPath $path -Force
        if ($item.FullName -ne $path -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw 'The fixture is outside its expected worktree.'
        }
    }
    $env:LOCALAPPDATA = $fixture
    $prepared = $true
    Assert-Slot
    Assert-ServiceOwnership $null $null
    $service = Launch $exe '--no-tray' $false
    $serviceStarted = $service.StartTime
    Wait-For { $null -ne (Request 'status') } 'The isolated service did not answer.'
    $phase = 'service idle before subscription'
    if (Trace-Exists) { throw 'A trace was running without subscribers.' }

    $phase = 'first subscription'
    $subscriber = Launch $client '--subscribe live.activity --seconds 18' $true
    Wait-For { Trace-Exists } 'No trace started for the live subscriber.'
    $target = Join-Path $dataDir 'live-check-target.bin'
    $watch = Request 'live.watch_file' @{ path = $target }
    # Give the service a complete publication interval after the trace becomes available.
    Start-Sleep -Seconds 2
    Send-Loopback
    Write-DummyFile $target
    $frames = @(Finish-Client $subscriber 24000 | Where-Object { $_.type -eq 'event' -and $_.topic -eq 'live.activity' })
    $subscriber = $null
    $phase = 'last unsubscribe'
    Wait-For { -not (Trace-Exists) } 'Trace survived the last unsubscribe.'

    $rows = @($frames | ForEach-Object { $_.data.rows } | Where-Object pid -eq $PID)
    $writers = @($frames | ForEach-Object { $_.data.file_watch.writers } | Where-Object pid -eq $PID)
    $sent = [bool]($rows | Where-Object { $_.sent_bytes_per_second -gt 0 })
    $received = [bool]($rows | Where-Object { $_.received_bytes_per_second -gt 0 })
    $network = $sent -and $received
    $disk = [bool]($rows | Where-Object { $_.disk_write_bytes_per_second -gt 0 })
    $gpuSamples = @($frames | Where-Object { $_.data.gpus.Count -gt 0 }).Count
    $gpuReadingFrames = @($frames | Where-Object {
        @($_.data.rows | Where-Object { $null -ne $_.gpu_percent -and @($_.gpu_percent).Count -gt 0 }).Count -gt 0
    }).Count

    $phase = 'crash and restart'
    $subscriber = Launch $client '--subscribe live.activity --seconds 7' $true
    Wait-For { Trace-Exists } 'The second subscriber did not start a trace.'
    Assert-Slot
    Assert-ServiceOwnership $service $serviceStarted
    $service.Kill()
    if (-not $service.WaitForExit(12000)) { throw 'The fixture service did not exit.' }
    $orphanObserved = Trace-Exists
    $null = Finish-Client $subscriber 10000
    $subscriber = $null
    $service.Dispose()
    $service = $null
    Assert-ServiceOwnership $null $null
    $service = Launch $exe '--no-tray' $false
    $serviceStarted = $service.StartTime
    Wait-For { $null -ne (Request 'status') } 'The isolated service did not restart.'
    if (Trace-Exists) { throw 'The restarted service left the orphan trace running.' }

    $cpuStart = $service.TotalProcessorTime.TotalSeconds
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $peakPrivate = [int64]0
    while ($clock.Elapsed.TotalSeconds -lt $IdleSeconds) {
        $service.Refresh()
        if ($service.HasExited) { throw 'The service exited during idle verification.' }
        $peakPrivate = [Math]::Max($peakPrivate, $service.PrivateMemorySize64)
        Start-Sleep -Seconds 1
    }
    $report = [ordered]@{
        network = $network
        disk_write = $disk
        file_watch_state = $watch.state
        file_watch_win32_error = $watch.win32_error
        confirmed_writer = $watch.state -eq 'watching' -and $writers.Count -gt 0
        gpu_samples = $gpuSamples
        gpu_reading_frames = $gpuReadingFrames
        recovered_after_crash = -not (Trace-Exists)
        orphan_observed = $orphanObserved
        idle_cpu_percent = [Math]::Round(100 * ($service.TotalProcessorTime.TotalSeconds - $cpuStart) /
            ($clock.Elapsed.TotalSeconds * [Environment]::ProcessorCount), 3)
        idle_peak_private_bytes = $peakPrivate
    }
    $json = $report | ConvertTo-Json -Compress
    [IO.File]::WriteAllText((Join-Path $fixture 'summary.json'), $json)
    Write-Output $json
    if (-not $network -or -not $disk -or -not $report.confirmed_writer -or -not $report.recovered_after_crash) {
        throw 'One or more required live readings did not verify.'
    }
} finally {
    if ($null -ne $subscriber) {
        try {
            if (-not $subscriber.Process.HasExited) { $subscriber.Process.Kill() }
        } catch [ObjectDisposedException] {
            # Finish-Client can dispose the process while propagating a timeout.
        } finally { $subscriber.Process.Dispose() }
    }
    try {
        if ($prepared) {
            $phase = 'fixture cleanup'
            Assert-Slot
            Assert-ServiceOwnership $service $serviceStarted
            & (Join-Path $PSScriptRoot 'stop-everything.ps1') -WhatIf
            if ($LASTEXITCODE -ne 0) { throw 'Off-switch preview failed.' }
            Assert-ServiceOwnership $service $serviceStarted
            & (Join-Path $PSScriptRoot 'stop-everything.ps1') -Confirm:$false
            if ($LASTEXITCODE -ne 0 -or (Test-Path -LiteralPath $dataDir) -or (Trace-Exists)) {
                throw 'The isolated service, trace, or data was not cleaned up.'
            }
        }
        Change-Slot $held '**Live-test slot: free** (Batch 14 isolated check finished and the off switch verified cleanup).'
    } finally {
        $env:LOCALAPPDATA = $previousLocal
        if ($null -ne $service) { $service.Dispose() }
    }
}
