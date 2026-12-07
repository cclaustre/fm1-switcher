# Builds splash.bin (the copy screen, a RAM image for the FM-1's ROM) with the open pi32v2-llvm toolchain that the
# launcher build uses (launcher\pi32v2-llvm, or FM1B_OPEN_TC). The chip firmware embeds splash.bin.
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$tc = if ($env:FM1B_OPEN_TC) { $env:FM1B_OPEN_TC } else { Join-Path $here '..\..\..\launcher\pi32v2-llvm\pi32v2-llvm-23.1.6-2-windows-x64\bin' }
Push-Location $here
try {
    & "$tc\clang.exe" -target pi32v2 -Os -ffunction-sections -fno-builtin -ffreestanding -Wall -c splash.c -o splash.o
    if ($LASTEXITCODE) { exit 1 }
    & "$tc\ld.lld.exe" --gc-sections -e splash_entry -T splash.ld splash.o -o splash.elf
    if ($LASTEXITCODE) { exit 1 }
    & "$tc\llvm-objcopy.exe" -O binary -j .mailbox -j .text splash.elf splash.bin
    if ($LASTEXITCODE) { exit 1 }
    & "$tc\llvm-nm.exe" -n splash.elf | Select-String -Pattern ' (mailbox|splash_entry|_image_end|_bss_end)$'
    "splash.bin: $((Get-Item splash.bin).Length) bytes"
} finally {
    Pop-Location
}
