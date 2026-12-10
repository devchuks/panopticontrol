<#
.SYNOPSIS
  Opens the Panopticontrol window (and builds it first if needed).

.DESCRIPTION
  The window is a Flutter app in ui\. It talks to a running panopticontrol-service.exe over the
  named pipe; start the service first (or the window will say it isn't running and keep retrying).
  The window must never run as administrator. If this PowerShell is elevated, the window is started
  through Explorer, which runs it as the normal signed-in user.

  Building needs Flutter on PATH. Flutter downloads packages to PUB_CACHE (default
  %LOCALAPPDATA%\Pub\Cache); pass -PubCache to keep them somewhere else.

.EXAMPLE
  .\scripts\run-window.ps1            # build if missing, then open
  .\scripts\run-window.ps1 -Build     # always rebuild first
  .\scripts\run-window.ps1 -Build -PubCache D:\somewhere\pub-cache
#>
[CmdletBinding()]
param(
    [switch]$Build,
    [string]$PubCache = $env:PUB_CACHE
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$ui = Join-Path $repoRoot 'ui'
$exe = Join-Path $ui 'build\windows\x64\runner\Release\panopticontrol_window.exe'

if ($Build -or -not (Test-Path $exe)) {
    $flutter = Get-Command flutter -ErrorAction SilentlyContinue
    if (-not $flutter) { throw 'Flutter is not on PATH; install it or open a new terminal after adding it.' }
    if ($PubCache) { $env:PUB_CACHE = $PubCache }
    Push-Location $ui
    try {
        & $flutter.Source build windows --release
        if ($LASTEXITCODE -ne 0) { throw "flutter build failed (exit code $LASTEXITCODE)" }
    } finally {
        Pop-Location
    }
}

$identity = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if ($identity.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Host 'This PowerShell runs as administrator; starting the window as the normal user through Explorer.'
    Start-Process explorer.exe -ArgumentList "`"$exe`""
} else {
    Start-Process -FilePath $exe
}
