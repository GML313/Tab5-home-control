param(
    [string]$BuildDirectory = 'build_bsp_smoke',
    [ValidateRange(1, 64)]
    [int]$ParallelJobs = 8,
    [switch]$ReconfigureOnly
)

$ErrorActionPreference = 'Stop'
$projectRoot = [System.IO.Path]::GetFullPath(
    (Join-Path $PSScriptRoot '..'))
$buildPath = [System.IO.Path]::GetFullPath(
    (Join-Path $projectRoot $BuildDirectory))
$buildPrefix = $projectRoot.TrimEnd('\') + '\'
if (-not $buildPath.StartsWith($buildPrefix,
        [System.StringComparison]::OrdinalIgnoreCase)) {
    throw "Build directory must stay inside the project: $buildPath"
}

. (Join-Path $PSScriptRoot 'idf-env.ps1')
$previousComponentManagerSetting = $env:IDF_COMPONENT_MANAGER
$env:IDF_COMPONENT_MANAGER = '1'

try {
idf.py -C $projectRoot -B $buildPath -DIDF_TARGET=esp32p4 `
    -DEXTRA_COMPONENT_DIRS= reconfigure
if ($LASTEXITCODE -ne 0) {
    throw "ESP-IDF reconfigure failed with exit code $LASTEXITCODE"
}

if ($ReconfigureOnly) {
    return
}

cmake --build $buildPath --parallel $ParallelJobs
if ($LASTEXITCODE -ne 0) {
    throw "CMake build failed with exit code $LASTEXITCODE"
}
} finally {
    if ($null -eq $previousComponentManagerSetting) {
        Remove-Item Env:IDF_COMPONENT_MANAGER -ErrorAction SilentlyContinue
    } else {
        $env:IDF_COMPONENT_MANAGER = $previousComponentManagerSetting
    }
}
