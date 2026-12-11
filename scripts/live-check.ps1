# Batch 4 check: build the C: file list (read-only), then make, grow, rename and delete one
# 128 MB test file in build\live-check\ and time how fast each change shows up through the
# drive's change journal. Also measures 30 s of idle CPU with live updates on.
# Run from an administrator PowerShell (raw drive reads need administrator rights):
#   .\scripts\live-check.ps1
# It stops by itself (about a minute) and saves its output to build\live-check.txt.
# Writes: the test file (deleted at the end), that text file, the app's usual log and a scratch
# database in %LOCALAPPDATA%\Panopticontrol\temp\ (emptied on the next start).

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root 'build\ci\panopticontrol-service.exe'
$out = Join-Path $root 'build\live-check.txt'
$folder = Join-Path $root 'build\live-check'

$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) {
    Write-Host 'Run this from an administrator PowerShell (right-click PowerShell, Run as administrator).'
    exit 1
}
if (-not (Test-Path $exe)) {
    Write-Host "Not built yet: $exe. Run .\scripts\build.ps1 -Preset ci first."
    exit 1
}
if (Get-Process panopticontrol-service -ErrorAction SilentlyContinue) {
    Write-Host 'The service is running. Quit it from its tray icon first (only one copy can run).'
    exit 1
}

"Live check, $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')" | Set-Content -Encoding utf8 $out
& $exe --live-check $folder --no-tray 2>&1 | ForEach-Object { "$_" } | ForEach-Object { Write-Host $_; $_ } |
    Out-File -FilePath $out -Append -Encoding utf8
"Exit code: $LASTEXITCODE" | ForEach-Object { Write-Host $_; $_ } | Out-File -FilePath $out -Append -Encoding utf8
Write-Host "Saved to $out"
