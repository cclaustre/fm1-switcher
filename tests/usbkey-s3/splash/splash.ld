/* SPDX-License-Identifier: MPL-2.0 */
/* The copy screen in RAM, where JieLi's flash loader goes next (0x01C02000, 24064 bytes): the mailbox first (the
 * devkit writes it at 0x01C02000), the entry at 0x01C02100 (the ROM's JUMP calls it), then the rest. */
MEMORY
{
    RAM (rwx) : ORIGIN = 0x01C02000, LENGTH = 0x5E00
}
SECTIONS
{
    .mailbox 0x01C02000 : { KEEP(*(.mailbox)) } > RAM
    .text 0x01C02100 : {
        KEEP(*(.text.entry)) *(.text*) *(.rodata*) *(.data*) *(.sdata*)
        . = ALIGN(4); _image_end = .;
    } > RAM
    .bss (NOLOAD) : { _bss_start = .; *(.bss*) *(.sbss*) *(COMMON) . = ALIGN(4); _bss_end = .; } > RAM
    /DISCARD/ : { *(.comment) *(.note*) }
}
