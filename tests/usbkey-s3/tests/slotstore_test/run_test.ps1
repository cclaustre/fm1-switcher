# Builds and runs the slot store's PC test.
#   .\run_test.ps1 -Zig <path to python.exe of a venv with the ziglang package> -Miniz <folder holding miniz.c v1.14>
# Optional: -Apps <FM-1 app .bin files> to measure the compression on real code.
param(
  [Parameter(Mandatory)] [string] $Zig,
  [Parameter(Mandatory)] [string] $Miniz,
  [string[]] $Apps = @()
)
$here = $PSScriptRoot
$out = Join-Path $env:TEMP 'slotstore_test.exe'
& $Zig -m ziglang cc -O2 -std=c11 -Wall -Wextra -Wno-unused-function `
  -I $here -I $Miniz `
  (Join-Path $here 'test.c') (Join-Path $here '..\..\main\slotstore.c') (Join-Path $here 'miniz_impl.c') `
  -o $out
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& $out @Apps
exit $LASTEXITCODE
