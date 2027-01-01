#ifndef JES68K_TI_H
#define JES68K_TI_H

#include "jes68k_fat32.h"
#include "jes68k_menu.h"
#include "jes68k_ti_boot.h"
#include "jes68k_ti_keys.h"

/*
 * TI-89, TI-89 Titanium, TI-92 Plus and Voyage 200 on the console: their software from the microSD card into SDRAM, and
 * the calculator's keys on a keyboard or gamepad. What the user archives goes back to the card in jes68k_saves.c.
 */

/* A ROM dump, one of TI's upgrade files (.89u .9xu .v2u .tib) or our own program, into the layout of jes68k_ti_boot.h.
 * The file itself says which calculator it is for. CPU held, SPI0 claimed.
 * 0 = done; -1 = not found, -2 = read error, -3 = SDRAM read back wrong, -7 = not the software of a TI calculator */
int jes68k_ti_load_file(const jes68k_fat32_t *fs, const jes68k_ipc_hal_t *ipc, const char *path, uint32_t *out_bytes);
/* Are the 512 bytes of the flash memory at this offset empty (FF) in what was loaded last? */
bool jes68k_ti_loaded_empty(uint32_t offset);

typedef struct {
    bool              active;   /* a calculator runs and gets the keys */
    jes68k_ti_keys_t   keys;
    jes68k_ti_matrix_t sent;     /* the keys that are down in the FPGA */
    uint8_t           report[8];
    uint16_t          pads;
} jes68k_ti_input_t;

/* After a calculator was started: its FPGA design has no key down yet. The model is in the parameter block. */
void jes68k_ti_input_start(jes68k_ti_input_t *in, const jes68k_ipc_hal_t *ipc);
/* One key of a keyboard (HID usage, 0xE0..0xE7 = Ctrl, Shift, Alt), as jes68k_bt.h reports it */
void jes68k_ti_input_key(jes68k_ti_input_t *in, const jes68k_ipc_hal_t *ipc, uint8_t hid_usage, uint8_t modifiers, bool down);
/* Both gamepads: arrows, A = ENTER, B = ESC, C = 2nd, X = diamond, Y = shift, Z = ALPHA (HAND on the large ones), Start = ON */
void jes68k_ti_input_pads(jes68k_ti_input_t *in, const jes68k_ipc_hal_t *ipc, uint16_t pad1, uint16_t pad2);

#endif /* JES68K_TI_H */
