#ifndef JES68K_BOOTMENU_H
#define JES68K_BOOTMENU_H

#include "jes68k_dock.h"
#include "jes68k_fat32.h"
#include "jes68k_hotkey.h"
#include "jes68k_menu.h"
#include "jes68k_saves.h"
#include "jes68k_mac_boot.h"
#include "jes68k_ti.h"

/*
 * The boot menu as the user meets it: opening it from any running system, a card that comes and goes, the cartridge in
 * the dock, and starting an entry. jes68k_menu.c has the list, the drawing and the loader below it.
 */
#define JES68K_BOOTMENU_CARD_MS  300u   /* contacts of the microSD slot bounce */
#define JES68K_BOOTMENU_DOCK_MS  1000u  /* how often the dock is asked for a cartridge */

typedef struct {
    /* Set once by the owner */
    jes68k_menu_t           *menu;
    jes68k_sys_state_t      *sys;
    const jes68k_sys_hal_t  *hal;
    const jes68k_ipc_hal_t  *ipc;
    const jes68k_dock_io_t  *dock;                                   /* NULL = no dock */
    int  (*mount)(void *ctx, jes68k_fat32_t *fs);                    /* microSD; SPI0 is claimed already */
    bool (*busy)(void *ctx);                                        /* during a long copy; false = stop it. May be NULL */
    jes68k_block_write_fn write_sector;                              /* microSD, with the ctx that mount() gives; NULL = no saves */
    void (*idle)(void *ctx);                                        /* called between any two sectors of a save: keyboard, gamepads */
    void  *ctx;

    /* State */
    bool             open;
    jes68k_debounce_t card;
    uint32_t         tick_ms;
    uint32_t         dock_ms;
    uint32_t         dock_seen;                                     /* polls in a row with a cartridge */
    jes68k_dock_cart_t cart;
    uint32_t         shown_percent;
    jes68k_saves_t    saves;                                         /* battery RAM of the game that runs, or ran last */
    uint32_t         started_ms;
    jes68k_mac_settings_t mac;                                       /* of the Macintosh that runs, or ran last */
    jes68k_ti_input_t ti;                                            /* .active: keys and gamepads go to a TI calculator */
} jes68k_bootmenu_t;

/* Holds the CPU and shows the menu. by_hand = the user asked for it, so nothing starts by itself after a few seconds.
 * An FPGA design that does not answer is replaced with VIRT68K.BIT first.
 * 0 = the menu is on the screen (without a card it says so); < 0 = no screen to show it on. */
int  jes68k_bootmenu_open(jes68k_bootmenu_t *bm, uint32_t now_ms, bool by_hand);

/* Everything the menu does by itself: countdown, card in or out, cartridge in or out */
void jes68k_bootmenu_poll(jes68k_bootmenu_t *bm, uint32_t now_ms);

/* What jes68k_menu_handle_byte() and jes68k_menu_handle_gamepad() asked for (all but JES68K_MENU_ACT_BT_PAIR) */
void jes68k_bootmenu_action(jes68k_bootmenu_t *bm, uint32_t now_ms, jes68k_menu_action_t act);

/* Is there a usable bitstream for this system on the card? Asked before the running one is given up; a system that goes on
 * because there is none has not been disturbed. 0 = yes, or there is nothing to lose; -2 no card, -12 card not readable,
 * -13 file missing, -4 not a bitstream */
int  jes68k_bootmenu_check_bitstream(jes68k_bootmenu_t *bm, jes68k_mode_t mode);

/* Call it all the time while a system runs: battery RAM of a Genesis game or a calculator's archive to the microSD card, a
 * little work each time */
void jes68k_bootmenu_autosave(jes68k_bootmenu_t *bm, uint32_t now_ms);

/* The game is about to be stopped by something else than the menu (reset button, sys->leaving): holds the CPU, which resets
 * the console too, saves, and forgets the game */
void jes68k_bootmenu_leave_game(jes68k_bootmenu_t *bm, uint32_t now_ms);

#endif /* JES68K_BOOTMENU_H */
