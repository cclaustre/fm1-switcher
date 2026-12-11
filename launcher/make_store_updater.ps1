# Builds the store updater (store_updater_app\build\*.fwsc) from the store program's build.
#   .\make_store_updater.ps1                      (image: ..\tests\store-s3\build\fm1_store.bin)
#   .\make_store_updater.ps1 path\to\fm1_store.bin
# Build the store program first (tests\store-s3: .\build.ps1 build). The chip must already run a firmware that
# knows store packages (storeprog_impl.c): install that chip update first.
$root = $PSScriptRoot
$py = Join-Path $root '.venv\Scripts\python.exe'
$img = if ($args.Count) { $args[0] } else { Join-Path $root '..\tests\store-s3\build\fm1_store.bin' }
& $py (Join-Path $root 'make_updater.py') $img
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& (Join-Path $root 'build.ps1') (Join-Path $root 'store_updater_app') --no-ble
exit $LASTEXITCODE