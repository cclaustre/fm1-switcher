# Activates ESP-IDF v6.1 (default install D:\esp), then runs idf.py.
#   .\build.ps1 build
#   .\build.ps1 -p COM5 flash monitor
# The location can be changed with the ESP_ROOT environment variable.
#
# No param() block on purpose: PowerShell would read `-p` as its own
# -PipelineVariable. $args passes every argument to idf.py untouched.
$espRoot = if ($env:ESP_ROOT) { $env:ESP_ROOT } else { 'D:\esp' }
$tools = Join-Path $espRoot 'tools'
$idfPath = Join-Path $espRoot 'v6.1\esp-idf'
$pythonEnv = Join-Path $tools 'python\v6.1\venv'

if (-not (Test-Path (Join-Path $idfPath 'tools\idf.py'))) {
    Write-Error "ESP-IDF v6.1 not found in $idfPath"
    exit 1
}

$env:IDF_PATH = $idfPath
$env:ESP_IDF_VERSION = '6.1'
$env:IDF_TOOLS_PATH = $tools
$env:IDF_PYTHON_ENV_PATH = $pythonEnv
$env:IDF_COMPONENT_LOCAL_STORAGE_URL = "file://$tools"
$env:ESP_ROM_ELF_DIR = "$tools\esp-rom-elfs\20241011/"
$env:IDF_TARGET = 'esp32s3'

$env:Path = @(
    "$tools\idf-exe\1.0.3",
    "$pythonEnv\Scripts",
    "$tools\cmake\4.0.3\bin",
    "$tools\ninja\1.12.1",
    "$tools\ccache\4.12.1\ccache-4.12.1-windows-x86_64",
    "$tools\xtensa-esp-elf\esp-15.2.0_20251204\xtensa-esp-elf\bin",
    "$tools\riscv32-esp-elf\esp-15.2.0_20251204\riscv32-esp-elf\bin",
    $idfPath,
    $env:Path
) -join ';'

Push-Location $PSScriptRoot
try {
    # The app description's build date and time (__DATE__ / __TIME__ in IDF's esp_app_desc.c, shown by the
    # updater) only change when that file is compiled again, which ninja never does on its own: drop its object.
    # (The chip tells builds apart by app_elf_sha256, not by this date.)
    Remove-Item -ErrorAction SilentlyContinue 'build\esp-idf\esp_app_format\CMakeFiles\__idf_esp_app_format.dir\esp_app_desc.c.obj'

    idf.py @args
    exit $LASTEXITCODE
} finally {
    Pop-Location
}
