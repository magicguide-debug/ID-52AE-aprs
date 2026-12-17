/* Linker script for ICOM ID-52 (v1.27) APRS RX Firmware Injection
 *
 * CRITICAL RX600 BIG-ENDIAN RULE:
 *   - .text   contains ONLY executable RX instructions -> MUST be 32-bit word-swapped
 *             before writing into image1.bin!
 *   - .rodata contains ONLY read-only Big-Endian data  -> MUST be written VERBATIM
 *             (NOT word-swapped) into image1.bin!
 *   - .bss    lives in verified unused Internal SRAM 0x00070000..0x00077FFF (32 KiB)
 *   - .data   MUST be empty (all runtime state is self-initialized via magic sentinel)
 *   - Bootloader at 0xFFFFE000..0xFFFFFFFF (image1 0x1FE000..0x1FFFFF) is NEVER touched!
 */

MEMORY
{
    FLASH (rx)  : ORIGIN = 0xFFF90000, LENGTH = 0x00060000  /* 384 KiB free 0xFF region */
    RAM   (rw)  : ORIGIN = 0x00070000, LENGTH = 0x0000B000  /* 44 KiB verified unused SRAM (0x70000..0x7AFFF; stock starts 0x7D300) */
}

SECTIONS
{
    .text 0xFFF90000 : ALIGN(4)
    {
        _text_start = .;
        *(.text .text.*)
        . = ALIGN(4);
        _text_end = .;
    } > FLASH

    .rodata : ALIGN(4)
    {
        _rodata_start = .;
        *(.rodata .rodata.*)
        . = ALIGN(4);
        _rodata_end = .;
    } > FLASH

    .data : ALIGN(4)
    {
        _data_start = .;
        *(.data .data.*)
        . = ALIGN(4);
        _data_end = .;
    } > RAM AT > FLASH

    .bss (NOLOAD) : ALIGN(4)
    {
        _bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4);
        _bss_end = .;
    } > RAM

    /DISCARD/ :
    {
        *(.comment)
        *(.eh_frame)
        *(.note*)
    }
}

ASSERT(_data_start == _data_end, "ERROR: .data section must be empty (use const or .bss + magic init)")
ASSERT(_rodata_end <= 0xFFFEFF00, "ERROR: Flash payload exceeds safe free Flash region!")
ASSERT(_bss_end <= 0x0007B000, "ERROR: SRAM .bss exceeds 44 KiB safe window!")
