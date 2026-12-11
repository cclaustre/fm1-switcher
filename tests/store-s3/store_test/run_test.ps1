# Builds and runs the store's PC test (catalog.c, shop.c, fwsc.c).
#   .\run_test.ps1 -Zig <path to python.exe of a venv with the ziglang package> -Catalog catalog.json [-Packages a.fwsc, b.fwsc]
param(
  [Parameter(Mandatory)] [string] $Zig,
  [Parameter(Mandatory)] [string] $Catalog,
  [string[]] $Packages = @()
)
$here = $PSScriptRoot
$main = Join-Path $here '..\main'
$out = Join-Path $env:TEMP 'store_test.exe'
& $Zig -m ziglang cc -O2 -std=c11 -Wall -Wextra -fsanitize=undefined -fno-sanitize-recover=all `
  -I $main (Join-Path $here 'test.c') (Join-Path $main 'catalog.c') (Join-Path $main 'shop.c') (Join-Path $main 'fwsc.c') -o $out
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& $out $Catalog @Packages
exit $LASTEXITCODE
