# Batch 3 check: build the C: file list once (read-only) and save the timings to
# build\index-check.txt, so the result can be read without copying it from the console.
# Run from an administrator PowerShell (Windows only allows raw drive reads to administrators):
#   .\scripts\index-check.ps1
# It stops by itself. It reads C:'s file table and writes nothing on C: except that text file
# and the app's usual log in %LOCALAPPDATA%\Panopticontrol\.

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root 'build\debug\panopticontrol-service.exe'
$out = Join-Path $root 'build\index-check.txt'

$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) {
    Write-Host 'Run this from an administrator PowerShell (right-click PowerShell, Run as administrator).'
    exit 1
}
if (-not (Test-Path $exe)) {
    Write-Host "Not built yet: $exe. Run .\scripts\build.ps1 first."
    exit 1
}
if (Get-Process panopticontrol-service -ErrorAction SilentlyContinue) {
    Write-Host 'The service is running. Quit it from its tray icon first (only one copy can run).'
    exit 1
}

"Index check, $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')" | Set-Content -Encoding utf8 $out
& $exe --index --no-tray 2>&1 | ForEach-Object { "$_" } | Tee-Object -FilePath $out -Append
"Exit code: $LASTEXITCODE" | Tee-Object -FilePath $out -Append
Write-Host "Saved to $out"
