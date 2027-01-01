#ifndef JES68K_GENESIS_BOOT_H
#define JES68K_GENESIS_BOOT_H

/*
 * Where a Sega Genesis game lies in the console's SDRAM (byte addresses). The loader (jes68k_dock.c for a cartridge in
 * the dock, jes68k_menu.c for a file on the microSD card) and the Genesis bitstream both keep to this.
 * Byte N of the cartridge is byte N of SDRAM; words are big-endian, as CMD_WRITE_STREAM stores them.
 */

/* Cartridge ROM, up to 8 MB */
#define JES68K_GEN_ROM_ADDR        0x00000000u
#define JES68K_GEN_ROM_MAX         0x00800000u

/* Battery RAM image, 64 KB: byte N = cartridge address 0x200000 + N, 0xFF where nothing is fitted */
#define JES68K_GEN_RAM_ADDR        0x00800000u
#define JES68K_GEN_RAM_SIZE        0x00010000u
#define JES68K_GEN_RAM_CART_BASE   0x00200000u

/* Parameter block: 8 32-bit big-endian words. Written last, so the magic is only there when the game is complete. */
#define JES68K_GEN_PARAM_ADDR      0x00810000u
#define JES68K_GEN_PARAM_WORDS     8u
#define JES68K_GEN_PARAM_MAGIC     0x4A47454Eu /* word 0: "JGEN" */
#define JES68K_GEN_PARAM_VERSION   1u          /* word 1 */
                                              /* word 2: ROM size in bytes */
                                              /* word 3: battery RAM first address, 0 if none */
                                              /* word 4: battery RAM last address, 0 if none */
                                              /* word 5: flags */
                                              /* words 6 and 7: reserved, 0 */
#define JES68K_GEN_FLAG_RAM        0x00000001u /* battery RAM present */
#define JES68K_GEN_FLAG_PAL        0x00000002u /* PAL cartridge only */
#define JES68K_GEN_FLAG_JAPAN      0x00000004u /* Japanese cartridge only */

#endif /* JES68K_GENESIS_BOOT_H */
