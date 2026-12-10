[CmdletBinding()]
param(
    [string]$Dotnet = 'dotnet',
    [string]$Packages,
    [ValidateSet('debug', 'release', 'ci')]
    [string]$Preset = 'debug'
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$buildRoot = Join-Path $repoRoot "build/$Preset"
$project = Join-Path $repoRoot 'src/sensors/panopticontrol-sensors.csproj'
$artifacts = Join-Path $buildRoot 'dotnet'
$output = Join-Path $buildRoot 'sensors'
$configuration = if ($Preset -eq 'debug') { 'Debug' } else { 'Release' }

$restoreArgs = @('restore', $project, '--locked-mode', '--artifacts-path', $artifacts)
if ($Packages) {
    $restoreArgs += @('--packages', $Packages)
}
& $Dotnet @restoreArgs
if ($LASTEXITCODE -ne 0) { throw "Sensor helper restore failed." }

& $Dotnet publish $project --configuration $configuration --no-restore --artifacts-path $artifacts --output $output
if ($LASTEXITCODE -ne 0) { throw "Sensor helper publish failed." }
