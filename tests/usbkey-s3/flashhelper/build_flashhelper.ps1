# Builds flashhelper.bin (our own flash loader, a RAM image for the FM-1's ROM) with the open pi32v2-llvm toolchain
# that the launcher build uses (launcher\pi32v2-llvm, or FM1B_OPEN_TC). The chip firmware embeds flashhelper.bin.
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$tc = if ($env:FM1B_OPEN_TC) { $env:FM1B_OPEN_TC } else { Join-Path $here '..\..\..\launcher\pi32v2-llvm\pi32v2-llvm-23.1.6-2-windows-x64\bin' }
Push-Location $here
try {
    & "$tc\clang.exe" -target pi32v2 -Os -ffunction-sections -fno-builtin -ffreestanding -Wall -c flashhelper.c -o flashhelper.o
    if ($LASTEXITCODE) { exit 1 }
    & "$tc\ld.lld.exe" --gc-sections -e helper_entry -T flashhelper.ld flashhelper.o -o flashhelper.elf
    if ($LASTEXITCODE) { exit 1 }
    & "$tc\llvm-objcopy.exe" -O binary -j .mailbox -j .text flashhelper.elf flashhelper.bin
    if ($LASTEXITCODE) { exit 1 }
    & "$tc\llvm-nm.exe" -n flashhelper.elf | Select-String -Pattern ' (mailbox|helper_entry|buffer|_image_end|_bss_end)$'
    "flashhelper.bin: $((Get-Item flashhelper.bin).Length) bytes"
} finally {
    Pop-Location
}
