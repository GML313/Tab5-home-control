<#
.SYNOPSIS
    Build the Tab5 Native HMI firmware with the EIM-installed ESP-IDF 6.1.1.

.DESCRIPTION
    This is the repository-local build entry point. It resolves ESP-IDF and its
    toolchain through tools\idf-env.ps1 (environment, EIM metadata, or an
    explicit profile) and builds into a directory inside this repository. The
    repository's tracked source files are not modified and the board is not
    flashed.

.PARAMETER BuildDirectory
    Build directory relative to the repository root. Defaults to build_bsp_smoke.

.PARAMETER Jobs
    Number of parallel compile jobs. Defaults to 8.

.PARAMETER Reconfigure
    Force an ESP-IDF/CMake reconfigure before compiling. The script also
    reconfigures automatically when sdkconfig.defaults is newer than sdkconfig.

.PARAMETER UseProxy
    Keep inherited HTTP/HTTPS proxy settings. By default the script bypasses
    the system proxy for Component Manager downloads.

.PARAMETER IdfProfile
    Optional EIM/IDF PowerShell activation profile. Defaults to
    TAB5_IDF_PROFILE, then environment/EIM discovery.

.PARAMETER IdfVersion
    EIM IDF version to select when using EIM metadata. Defaults to 6.1.1.

.PARAMETER EimConfig
    Optional path to eim_idf.json. Defaults to EIM_IDF_JSON, then standard EIM
    locations.

.PARAMETER ComponentCachePath
    Optional Component Manager cache directory. Defaults to
    IDF_COMPONENT_CACHE_PATH, then an existing ../.idf-component-cache, then a
    cache inside this repository.
#>
[CmdletBinding()]
param(
    [string]$BuildDirectory = 'build_bsp_smoke',
    [ValidateRange(1, 64)]
    [int]$Jobs = 8,
    [switch]$Reconfigure,
    [switch]$UseProxy,
    [string]$IdfProfile = $env:TAB5_IDF_PROFILE,
    [string]$IdfVersion = $(if ($env:TAB5_IDF_VERSION) { $env:TAB5_IDF_VERSION } else { '6.1.1' }),
    [string]$EimConfig = $env:EIM_IDF_JSON,
    [string]$ComponentCachePath = $env:IDF_COMPONENT_CACHE_PATH
)

$ErrorActionPreference = 'Stop'
$projectRoot = [System.IO.Path]::GetFullPath($PSScriptRoot)
$buildPath = [System.IO.Path]::GetFullPath((Join-Path $projectRoot $BuildDirectory))
$buildPrefix = $projectRoot.TrimEnd('\') + '\'
if (-not $buildPath.StartsWith($buildPrefix, [System.StringComparison]::OrdinalIgnoreCase)) {
    throw "Build directory must stay inside the repository: $buildPath"
}

# Resolve ESP-IDF and the compiler toolchain. No machine-specific ESP-IDF path
# is stored in this script.
. (Join-Path $PSScriptRoot 'tools\idf-env.ps1') `
    -IdfProfile $IdfProfile -IdfVersion $IdfVersion -EimConfig $EimConfig

Write-Host "[build] ESP-IDF: $env:IDF_PATH"
Write-Host "[build] Python:  $env:IDF_PYTHON_ENV_PATH"

if ([string]::IsNullOrWhiteSpace($ComponentCachePath)) {
    $parentCache = Join-Path (Split-Path -Parent $projectRoot) '.idf-component-cache'
    $repoCache = Join-Path $projectRoot '.idf-component-cache'
    if (Test-Path -LiteralPath $parentCache -PathType Container) {
        $ComponentCachePath = $parentCache
    } else {
        $ComponentCachePath = $repoCache
    }
}
$ComponentCachePath = [System.IO.Path]::GetFullPath($ComponentCachePath)
$env:IDF_COMPONENT_CACHE_PATH = $ComponentCachePath
Write-Host "[build] Component cache: $ComponentCachePath"

$env:PYTHONUTF8 = '1'
$env:PYTHONIOENCODING = 'utf-8'
chcp 65001 | Out-Null
$env:IDF_COMPONENT_MANAGER = '1'

if (-not $UseProxy) {
    foreach ($name in 'HTTP_PROXY', 'HTTPS_PROXY', 'http_proxy', 'https_proxy', 'ALL_PROXY', 'all_proxy') {
        Remove-Item "Env:$name" -ErrorAction SilentlyContinue
    }
    $env:NO_PROXY = '*'
}

$sdkconfigPath = Join-Path $projectRoot 'sdkconfig'
$defaultsPath = Join-Path $projectRoot 'sdkconfig.defaults'
$needsConfigure = $Reconfigure -or
    -not (Test-Path -LiteralPath (Join-Path $buildPath 'build.ninja')) -or
    -not (Test-Path -LiteralPath $sdkconfigPath)
if (-not $needsConfigure -and (Test-Path -LiteralPath $defaultsPath)) {
    if ((Get-Item -LiteralPath $defaultsPath).LastWriteTimeUtc -gt
        (Get-Item -LiteralPath $sdkconfigPath).LastWriteTimeUtc) {
        Write-Host '[build] sdkconfig.defaults is newer than sdkconfig; reconfiguring.'
        $needsConfigure = $true
    }
}

$idfPy = Join-Path $env:IDF_PATH 'tools\idf.py'
$idfPython = Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts\python.exe'

if ($needsConfigure) {
    Write-Host "[build] Configuring $BuildDirectory for esp32p4 ..."
    $ErrorActionPreference = 'Continue'
    & $idfPython $idfPy -C $projectRoot -B $buildPath -DIDF_TARGET=esp32p4 reconfigure
    $configureExit = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'
    if ($configureExit -ne 0) {
        throw "ESP-IDF reconfigure failed with exit code $configureExit"
    }
}

Write-Host '[build] Compiling ...'
$ErrorActionPreference = 'Continue'
& cmake --build $buildPath --parallel $Jobs
$buildExit = $LASTEXITCODE
$ErrorActionPreference = 'Stop'
if ($buildExit -ne 0) {
    throw "CMake build failed with exit code $buildExit"
}

$appBin = Join-Path $buildPath 'tab5_native_hmi.bin'
if (-not (Test-Path -LiteralPath $appBin -PathType Leaf)) {
    throw "Build finished without producing $appBin"
}

$hash = (Get-FileHash -LiteralPath $appBin -Algorithm SHA256).Hash
$size = (Get-Item -LiteralPath $appBin).Length
Write-Host "[build] Firmware: $appBin"
Write-Host ("[build] Size: {0} bytes  SHA-256: {1}" -f $size, $hash)
