<#
.SYNOPSIS
  Configures, builds and tests Panopticontrol with the newest Visual Studio that has C++ tools.

.DESCRIPTION
  Finds Visual Studio (any edition, including Build Tools) with the MSVC compiler using vswhere,
  loads its developer environment (compiler, CMake, Ninja on PATH) into this PowerShell session,
  then runs CMake with the chosen preset. Nothing is installed or changed outside the build folder.

.EXAMPLE
  .\scripts\build.ps1              # debug build + tests
  .\scripts\build.ps1 -Preset ci   # release build, warnings are errors
  .\scripts\build.ps1 -NoTest
#>
[CmdletBinding()]
param(
    [ValidateSet('debug', 'release', 'ci')]
    [string]$Preset = 'debug',
    [switch]$NoTest
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot

function Import-VsDevEnvironment {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { throw "vswhere.exe not found; is Visual Studio installed?" }

    $vsPath = & $vswhere -latest -products * `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
        -property installationPath
    if (-not $vsPath) { throw "No Visual Studio installation with C++ tools was found." }

    $devCmd = Join-Path $vsPath 'Common7\Tools\VsDevCmd.bat'
    Write-Host "Using Visual Studio at $vsPath"

    # VsDevCmd looks for vswhere on PATH. Then run it in cmd.exe, print the resulting environment,
    # and copy that into this session. Its harmless stderr chatter is dropped (PowerShell 5.1
    # would otherwise turn it into a terminating error).
    $env:PATH = (Split-Path -Parent $vswhere) + ';' + $env:PATH
    $envLines = & cmd.exe /c "`"$devCmd`" -arch=amd64 -host_arch=amd64 -no_logo 2>nul && set"
    if ($LASTEXITCODE -ne 0) { throw "VsDevCmd.bat failed." }
    foreach ($line in $envLines) {
        $eq = $line.IndexOf('=')
        if ($eq -gt 0) {
            Set-Item -Path "env:$($line.Substring(0, $eq))" -Value $line.Substring($eq + 1)
        }
    }
}

if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    Import-VsDevEnvironment
}

Push-Location $repoRoot
try {
    cmake --preset $Preset
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed." }

    cmake --build --preset $Preset
    if ($LASTEXITCODE -ne 0) { throw "Build failed." }

    if (-not $NoTest) {
        ctest --preset $Preset
        if ($LASTEXITCODE -ne 0) { throw "Tests failed." }
    }
}
finally {
    Pop-Location
}
