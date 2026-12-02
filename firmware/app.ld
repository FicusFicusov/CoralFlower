/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* FELUCCA memory map.
 * Code + constants execute in place from XIP. app.bin offset 0 = 0x02000120 is the boot stub (firmware/stub,
 * 0xEE0 bytes: flash 0x4120..0x4FFF); the app is linked from the next sector, XIP 0x02001000 = flash 0x5000, up
 * to the commit marker's sector at flash 0x91000 (docs/BOOT-SAFETY.md "As built").
 * 0x01C00000..0x01C06000 holds .ram_text (code that must run while the flash
 * is busy: the flash driver); 0x01C06000..0x01C08000 stays for RAM-run debug.
 * RAM  : .data/.bss (96 KiB)
 * POOL : big zero-initialised buffers (FX lines, canvases), section .pool
 * STACKS with 256-byte guard bands; NOINIT survives resets and UBOOT entry.
 * 0x01C7C000..0x01C7C01F is the boot stub's (its rescue word and mailbox, firmware/stub/stub.c): NOINIT starts
 * after it.
 * 0x01C7FD50.. is reserved: boot_info, boot-state mailbox, vector table. */
MEMORY
{
    XIP    (rx)  : ORIGIN = 0x02001000, LENGTH = 0x8C000
    RAMTEXT (rwx): ORIGIN = 0x01C00000, LENGTH = 0x6000
    RAM    (rwx) : ORIGIN = 0x01C08000, LENGTH = 96K
    POOL   (rw)  : ORIGIN = 0x01C20000, LENGTH = 0x54000
    NOINIT (rw)  : ORIGIN = 0x01C7C020, LENGTH = 0x3D30
}
SECTIONS
{
    .text : { KEEP(*(.text.crt0)) *(.text*) *(.rodata*) . = ALIGN(4); _etext = .; } > XIP
    .ram_text : { _rt_start = .; KEEP(*(.ram_text*)) . = ALIGN(4); } > RAMTEXT AT > XIP
    _rt_load = LOADADDR(.ram_text);
    /* the second core's waiting loop (hal/fm1_cpu1.h, docs/DUALCORE.md): right after .ram_text, in RAM and in the
     * image; main.c copies both in one run and the guard's RAM code window (fm1_guard.h) covers both */
    .c1_text : { _c1_start = .; KEEP(*(.c1_text*)) . = ALIGN(4); _c1_end = .; } > RAMTEXT AT > XIP
    _c1_load = LOADADDR(.c1_text);
    _rt_end = _c1_end;
    /* Stack data is not copied from XIP and is not in the executable RAM
     * window (_rt_end). The HAL initializes it before starting core1. */
    .c1_stack (NOLOAD) : { . = ALIGN(8); _c1_stack_start = .; *(.c1_stack*) . = ALIGN(8); _c1_stack_end = .; } > RAMTEXT
    /* Transient kick diagnosis. Each row initialized before publication, outside
     * executable RAM, the copied image, core1 stacks and the normal pool. */
    .kick_trace (NOLOAD) : { . = ALIGN(4); *(.kick_trace) } > RAMTEXT
    .data : { . = ALIGN(4); _data_start = .; *(.data*) *(.sdata*) . = ALIGN(4); _data_end = .; } > RAM AT > XIP
    _data_load = LOADADDR(.data);
    .bss (NOLOAD) : { _bss_start = .; *(.bss*) *(.sbss*) *(COMMON) . = ALIGN(4); _bss_end = .; } > RAM
    .pool (NOLOAD) : { _pool_start = .; *(.pool*) . = ALIGN(4); _pool_end = .; } > POOL
    .noinit (NOLOAD) : { *(.noinit*) } > NOINIT
    /* Volatile snare diagnostics. Keep the existing reset records in place
     * and the protected boot mailbox above this region out of reach. */
    .snare_trace (NOLOAD) : { . = ALIGN(4); *(.snare_trace) } > NOINIT
    .kick_hits (NOLOAD) : { . = ALIGN(4); *(.kick_hits) } > NOINIT
    /* Radio state uses SRAM freed by the opt-in historical audio traces.
     * Unlike the crash records above, this section is zeroed on EVERY boot. */
    .ble_bss (NOLOAD) : {
        . = ALIGN(4); _ble_bss_start = .; *(.ble_bss*)
        . = ALIGN(4); _ble_bss_end = .;
    } > NOINIT
    _guard0 = 0x01C74000; _ustack_lo = 0x01C74100; _ustack_top = 0x01C7A000;
    _guard1 = 0x01C7A000; _sstack_lo = 0x01C7A100; _sstack_top = 0x01C7C000;
    /DISCARD/ : { *(.comment) *(.note*) }
}
