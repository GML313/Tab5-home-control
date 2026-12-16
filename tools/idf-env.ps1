# Dot-source this file to prepare the ESP-IDF 6.1.1 toolchain for this repo.
#
# Resolution order (no machine-specific paths are stored in this file):
#   1. -IdfProfile / TAB5_IDF_PROFILE, when supplied by the caller.
#   2. Existing IDF_PATH + IDF_PYTHON_ENV_PATH with cmake/ninja on PATH.
#   3. EIM's eim_idf.json (or -EimConfig / EIM_IDF_JSON), whose selected
#      installation points at the generated activation script.
#
# The EIM-generated activation script is used only after it is located. This
# keeps the repository independent of the drive/directory where ESP-IDF lives.
param(
    [string]$IdfVersion = $(if ($env:TAB5_IDF_VERSION) { $env:TAB5_IDF_VERSION } else { '6.1.1' }),
    [string]$IdfProfile = $env:TAB5_IDF_PROFILE,
    [string]$EimConfig = $env:EIM_IDF_JSON
)

function Test-Tab5IdfEnvironment {
    if ([string]::IsNullOrWhiteSpace($env:IDF_PATH)) { return $false }
    if ([string]::IsNullOrWhiteSpace($env:IDF_PYTHON_ENV_PATH)) { return $false }
    if (-not (Test-Path -LiteralPath (Join-Path $env:IDF_PATH 'tools\idf.py'))) { return $false }
    if (-not (Test-Path -LiteralPath (Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts\python.exe'))) { return $false }
    if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) { return $false }
    if (-not (Get-Command ninja -ErrorAction SilentlyContinue)) { return $false }
    return $true
}

function Find-Tab5EimConfig {
    param([string]$ExplicitPath)
    $candidates = @()
    if (-not [string]::IsNullOrWhiteSpace($ExplicitPath)) { $candidates += $ExplicitPath }
    if (-not [string]::IsNullOrWhiteSpace($env:EIM_IDF_JSON)) { $candidates += $env:EIM_IDF_JSON }
    if (-not [string]::IsNullOrWhiteSpace($env:IDF_TOOLS_PATH)) {
        $candidates += (Join-Path $env:IDF_TOOLS_PATH 'eim_idf.json')
        $parent = Split-Path -Parent $env:IDF_TOOLS_PATH
        if (-not [string]::IsNullOrWhiteSpace($parent)) {
            $candidates += (Join-Path $parent 'eim_idf.json')
        }
    }
    if ($env:SystemDrive) { $candidates += (Join-Path $env:SystemDrive 'Espressif\tools\eim_idf.json') }
    if ($env:ProgramData) { $candidates += (Join-Path $env:ProgramData 'Espressif\tools\eim_idf.json') }
    if ($env:ProgramFiles) { $candidates += (Join-Path $env:ProgramFiles 'Espressif\tools\eim_idf.json') }
    if ($env:LOCALAPPDATA) {
        $candidates += (Join-Path $env:LOCALAPPDATA 'Espressif\tools\eim_idf.json')
        $candidates += (Join-Path $env:LOCALAPPDATA 'eim\eim_idf.json')
    }
    if ($env:APPDATA) {
        $candidates += (Join-Path $env:APPDATA 'eim\eim_idf.json')
        $candidates += (Join-Path $env:APPDATA 'Espressif\tools\eim_idf.json')
    }
    if ($env:USERPROFILE) { $candidates += (Join-Path $env:USERPROFILE '.espressif\eim_idf.json') }
    foreach ($candidate in ($candidates | Select-Object -Unique)) {
        if (-not [string]::IsNullOrWhiteSpace($candidate) -and
            (Test-Path -LiteralPath $candidate -PathType Leaf)) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }
    return $null
}

function Get-Tab5EimActivationProfile {
    param([string]$ConfigPath, [string]$Version)
    $config = Get-Content -LiteralPath $ConfigPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $installed = @($config.idfInstalled | Where-Object { $_ -and $_.status -ne 'failed' })
    $entry = $installed | Where-Object { $_.name -eq $Version } | Select-Object -First 1
    if (-not $entry) {
        $entry = $installed | Where-Object { $_.id -eq $config.idfSelectedId } | Select-Object -First 1
    }
    if (-not $entry -and $installed.Count -eq 1) { $entry = $installed[0] }
    if (-not $entry) {
        $available = ($installed | ForEach-Object { $_.name }) -join ', '
        throw "No ESP-IDF '$Version' installation found in '$ConfigPath' (available: $available)."
    }
    if ([string]::IsNullOrWhiteSpace($entry.activationScript) -or
        -not (Test-Path -LiteralPath $entry.activationScript -PathType Leaf)) {
        throw "EIM activation script for '$($entry.name)' was not found: $($entry.activationScript)"
    }
    return $entry.activationScript
}

$tab5ProfilePath = $null
if (-not [string]::IsNullOrWhiteSpace($IdfProfile)) {
    if (-not (Test-Path -LiteralPath $IdfProfile -PathType Leaf)) {
        throw "ESP-IDF activation profile not found: $IdfProfile"
    }
    $tab5ProfilePath = (Resolve-Path -LiteralPath $IdfProfile).Path
} elseif (Test-Tab5IdfEnvironment) {
    $tab5ProfilePath = $null
} else {
    $tab5EimConfig = Find-Tab5EimConfig -ExplicitPath $EimConfig
    if (-not $tab5EimConfig) {
        throw "ESP-IDF was not found. Run from an EIM-activated shell, set IDF_PATH/IDF_PYTHON_ENV_PATH, pass -IdfProfile, or set EIM_IDF_JSON to eim_idf.json."
    }
    $tab5ProfilePath = Get-Tab5EimActivationProfile -ConfigPath $tab5EimConfig -Version $IdfVersion
}

if ($tab5ProfilePath) {
    Set-ExecutionPolicy -Scope Process -ExecutionPolicy Bypass -Force -ErrorAction SilentlyContinue
    $tab5PreviousErrorAction = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    . $tab5ProfilePath *> $null
    $ErrorActionPreference = $tab5PreviousErrorAction
}

if (-not (Test-Path -LiteralPath (Join-Path $env:IDF_PATH 'tools\idf.py'))) {
    throw "ESP-IDF checkout was not found. Set IDF_PATH or use an EIM activation profile."
}
if (-not (Test-Path -LiteralPath (Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts\python.exe'))) {
    throw "ESP-IDF Python environment was not found. Set IDF_PYTHON_ENV_PATH or use an EIM activation profile."
}
if (-not (Get-Command cmake -ErrorAction SilentlyContinue) -or
    -not (Get-Command ninja -ErrorAction SilentlyContinue)) {
    throw "cmake/ninja were not found on PATH. Activate the EIM shell or use its activation profile."
}

$env:PYTHON = Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts\python.exe'
$env:PYTHONUTF8 = '1'
$env:PYTHONIOENCODING = 'utf-8'

function global:Invoke-Tab5IdfPy {
    & $env:PYTHON (Join-Path $env:IDF_PATH 'tools\idf.py') @args
}
Set-Alias -Name idf.py -Value Invoke-Tab5IdfPy -Force -Scope Global
