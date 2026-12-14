# Dot-source this script from PowerShell to prepare the installed ESP-IDF 6.1.1
# toolchain used for the Tab5 native HMI project.

$env:IDF_PATH = 'C:\esp\v6.1.1\esp-idf'
$env:IDF_TOOLS_PATH = 'C:\Espressif'
$env:IDF_PYTHON_ENV_PATH = 'C:\Espressif\tools\python\v6.1.1\venv'
$env:PYTHON = 'C:\Espressif\tools\python\v6.1.1\venv\Scripts\python.exe'
$env:PYTHONUTF8 = '1'
$env:IDF_PYTHON_CHECK_CONSTRAINTS = 'no'
$env:ESP_IDF_VERSION = '6.1.1'
$env:IDF_COMPONENT_CACHE_PATH = 'C:\cmc'

$romElfRoot = Join-Path $env:IDF_TOOLS_PATH 'tools\esp-rom-elfs'
$romElfDirectories = @(Get-ChildItem $romElfRoot -Directory -ErrorAction SilentlyContinue |
    Sort-Object Name)
if ($romElfDirectories.Count -gt 0) {
    $env:ESP_ROM_ELF_DIR = $romElfDirectories[-1].FullName
}

$idfToolPaths = @(
    'C:\Espressif\tools\ninja\1.12.1',
    'C:\Espressif\tools\cmake\4.0.3\bin',
    'C:\Espressif\tools\riscv32-esp-elf\esp-15.2.0_20251204\riscv32-esp-elf\bin'
)
$env:PATH = ($idfToolPaths -join ';') + ';' + $env:PATH

function Invoke-Tab5IdfPy {
    & $env:PYTHON (Join-Path $env:IDF_PATH 'tools\idf.py') @args
}
Set-Alias -Name idf.py -Value Invoke-Tab5IdfPy

if (-not (Test-Path $env:PYTHON)) {
    throw "ESP-IDF Python executable was not found: $env:PYTHON"
}
if (-not (Test-Path (Join-Path $env:IDF_PATH 'tools\idf.py'))) {
    throw "ESP-IDF checkout was not found: $env:IDF_PATH"
}
