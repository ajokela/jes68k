#ifndef JES68K_TI_BOOT_H
#define JES68K_TI_BOOT_H

/*
 * Where a TI calculator lies in the console's SDRAM (byte addresses). The loader (src/jes68k_ti.c) and the calculator's
 * bitstream (rtl/ti/jes68k_ti_core.v) both keep to this. Words are big-endian, as CMD_WRITE_STREAM stores them.
 */

/* Flash memory, 2 or 4 MB: the operating system and everything the user has archived */
#define JES68K_TI_FLASH_ADDR       0x00000000u
#define JES68K_TI_FLASH_MAX        0x00400000u
#define JES68K_TI_FLASH_BLOCK      0x00010000u

/* RAM, 256 KB. The bitstream clears it at every start. */
#define JES68K_TI_RAM_ADDR         0x00400000u

/* Parameter block: 32-bit words. Written last, so the magic is only there when the flash memory is complete. */
#define JES68K_TI_PARAM_ADDR       0x00810000u
#define JES68K_TI_PARAM_WORDS      11u
#define JES68K_TI_PARAM_MAGIC      0x4A544943u /* word 0: "JTIC" */
#define JES68K_TI_PARAM_VERSION    1u          /* word 1 */
                                              /* word 2: model: 0 TI-92 Plus, 1 TI-89, 2 TI-89 Titanium, 3 Voyage 200 */
                                              /* word 3: first stack pointer */
                                              /* word 4: first program counter */
                                              /* word 5: flags */
#define JES68K_TI_PARAM_FILE       6u          /* words 6 and 7: a number made from the whole file, so that a save finds its software */
#define JES68K_TI_PARAM_CHANGED    8u          /* words 8 and 9: bit n of word 8 + n / 32: 64 KB block n of the flash memory was
                                               * changed. Written by the bitstream, 0 at first */
#define JES68K_TI_PARAM_COUNT      10u         /* word 10: goes up with every such change */
#define JES68K_TI_PARAM_BLOCK_NO   16u         /* words 16 to 79: the count at the last change of block n, 0 = none. The bitstream
                                               * writes them, too: first the flash memory, then this, the list, the count */
#define JES68K_TI_PARAM_ALL        80u
#define JES68K_TI_FLAG_OWN         0x00000001u /* our own demo program: no TI name on the screen's frame */
#define JES68K_TI_OWN_MARK_AT      0xF0u       /* it says "JES-68K!" here, in processor vectors that nothing uses */
#define JES68K_TI_OWN_MARK         "JES-68K!"

/* Keys: CMD_HID_EVENT with this type. code = column 0..9 and value = its rows that are down (as in jes68k_ti_keys.h),
 * or code = JES68K_TI_EVT_ON and value = 1 while the ON key is down */
#define JES68K_TI_EVT_TYPE         0xAu
#define JES68K_TI_EVT_ON           10u

#endif /* JES68K_TI_BOOT_H */
