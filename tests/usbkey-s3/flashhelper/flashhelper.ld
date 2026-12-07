/* SPDX-License-Identifier: MPL-2.0 */
/* The flash helper in RAM, where JieLi's loader went (0x01C02000): the mailbox first (the chip writes it at
 * 0x01C02000), the entry at 0x01C02100 (the ROM's JUMP calls it), the code up to 0x01C03000, then the 4 KiB buffer
 * (not in the image: the chip reads and writes it with READ_MEMORY / WRITE_MEMORY). */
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
    .buffer 0x01C03000 (NOLOAD) : { KEEP(*(.buffer)) } > RAM
    /DISCARD/ : { *(.comment) *(.note*) }
}
ASSERT(_bss_end <= 0x01C03000, "the helper's code and data must end below its buffer")
