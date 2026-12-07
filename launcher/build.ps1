# Builds an FM-1 firmware with fm1-base on Windows, natively, with the open
# pi32v2-llvm toolchain (no WSL, no Docker).
#   .\build.ps1 fm1-base\template --no-ble
#   .\build.ps1 launcher_app
# Every argument goes to fm1-base/tools/build.py.
$root = $PSScriptRoot
$env:FM1B_TOOLCHAIN = 'open'
$env:FM1B_OPEN_TC = Join-Path $root 'pi32v2-llvm\pi32v2-llvm-23.1.6-2-windows-x64\bin'
$env:AC79_SDK = Join-Path $root 'ac79-sdk'
$py = Join-Path $root '.venv\Scripts\python.exe'
& $py (Join-Path $root 'fm1-base\tools\build.py') @args
exit $LASTEXITCODE
