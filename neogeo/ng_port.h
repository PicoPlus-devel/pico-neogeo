/*
 * Build glue shared by the Neo-Geo core. The core has no Pico dependencies,
 * so the same sources build for the board and for the host harness in
 * hosttest/. On the board the hot paths go to SRAM.
 *
 * So do the tables they read: NG_RAM_DATA, the SDK's __not_in_flash (not
 * merely leaving out const: GCC puts a table that is never written in flash
 * all the same). Flash is read through the XIP cache, which the ROMs in
 * flash and PSRAM compete for; a table there misses all the time.
 *
 * From pico-cps1's cps_port.h.
 */
#ifndef NG_PORT_H
#define NG_PORT_H

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
#include "pico.h"
#define NG_HOT(f) __not_in_flash_func(f)
#define NG_RAM_DATA __not_in_flash("ra")
#define NG_RAM_CONST __not_in_flash("raro")
/* the copy GCC makes of an inline helper where it does not inline it */
#define NG_INLINE_HOT __attribute__((section(".time_critical.ng_inline")))
#include "hardware/sync.h"
#define ng_memory_barrier() __dmb()
#define ng_core_num() ((int)get_core_num())
#else
#define NG_HOT(f) f
#define NG_RAM_DATA
#define NG_RAM_CONST
#define NG_INLINE_HOT
#define ng_memory_barrier() ((void)0)
#define ng_core_num() 0
#endif

/* The Z80 core (z80.c, 93 KB of code) runs from flash unless the build asks
 * for SRAM (NG_Z80_IN_SRAM=1), or for its loop with the cases the games run
 * most in SRAM and the rest in flash (NG_Z80_SPLIT=1, tools/z80_hot.txt). */
#if NG_Z80_IN_SRAM || NG_Z80_SPLIT
#define NG_Z80_HOT(f) NG_HOT(f)
#else
#define NG_Z80_HOT(f) f
#endif

#endif
