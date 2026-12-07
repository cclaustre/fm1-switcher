# Builds the chip updater (updater_app\build\chip_update.fwsc) from the chip's current build.
#   .\make_updater.ps1                      (image: ..\tests\usbkey-s3\build\fm1_usbkey.bin)
#   .\make_updater.ps1 path\to\fm1_usbkey.bin
# Build the chip first (tests\usbkey-s3: .\build.ps1 build). Install the .fwsc on the FM-1 from a computer, like the
# launcher: the chip updates itself when the updater starts, then opens the library.
$root = $PSScriptRoot
$py = Join-Path $root '.venv\Scripts\python.exe'
& $py (Join-Path $root 'make_updater.py') @args
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& (Join-Path $root 'build.ps1') (Join-Path $root 'updater_app') --no-ble
exit $LASTEXITCODE
