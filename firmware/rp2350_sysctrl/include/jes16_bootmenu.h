#ifndef JES16_BOOTMENU_H
#define JES16_BOOTMENU_H

#include "jes16_dock.h"
#include "jes16_fat32.h"
#include "jes16_hotkey.h"
#include "jes16_menu.h"
#include "jes16_saves.h"
#include "jes16_mac_boot.h"
#include "jes16_ti.h"

/*
 * The boot menu as the user meets it: opening it from any running system, a card that comes and goes, the cartridge in
 * the dock, and starting an entry. jes16_menu.c has the list, the drawing and the loader below it.
 */
#define JES16_BOOTMENU_CARD_MS  300u   /* contacts of the microSD slot bounce */
#define JES16_BOOTMENU_DOCK_MS  1000u  /* how often the dock is asked for a cartridge */

typedef struct {
    /* Set once by the owner */
    jes16_menu_t           *menu;
    jes16_sys_state_t      *sys;
    const jes16_sys_hal_t  *hal;
    const jes16_ipc_hal_t  *ipc;
    const jes16_dock_io_t  *dock;                                   /* NULL = no dock */
    int  (*mount)(void *ctx, jes16_fat32_t *fs);                    /* microSD; SPI0 is claimed already */
    bool (*busy)(void *ctx);                                        /* during a long copy; false = stop it. May be NULL */
    jes16_block_write_fn write_sector;                              /* microSD, with the ctx that mount() gives; NULL = no saves */
    void (*idle)(void *ctx);                                        /* called between any two sectors of a save: keyboard, gamepads */
    void  *ctx;

    /* State */
    bool             open;
    jes16_debounce_t card;
    uint32_t         tick_ms;
    uint32_t         dock_ms;
    uint32_t         dock_seen;                                     /* polls in a row with a cartridge */
    jes16_dock_cart_t cart;
    uint32_t         shown_percent;
    jes16_saves_t    saves;                                         /* battery RAM of the game that runs, or ran last */
    uint32_t         started_ms;
    jes16_mac_settings_t mac;                                       /* of the Macintosh that runs, or ran last */
    jes16_ti_input_t ti;                                            /* .active: keys and gamepads go to a TI calculator */
} jes16_bootmenu_t;

/* Holds the CPU and shows the menu. by_hand = the user asked for it, so nothing starts by itself after a few seconds.
 * An FPGA design that does not answer is replaced with VIRT68K.BIT first.
 * 0 = the menu is on the screen (without a card it says so); < 0 = no screen to show it on. */
int  jes16_bootmenu_open(jes16_bootmenu_t *bm, uint32_t now_ms, bool by_hand);

/* Everything the menu does by itself: countdown, card in or out, cartridge in or out */
void jes16_bootmenu_poll(jes16_bootmenu_t *bm, uint32_t now_ms);

/* What jes16_menu_handle_byte() and jes16_menu_handle_gamepad() asked for (all but JES16_MENU_ACT_BT_PAIR) */
void jes16_bootmenu_action(jes16_bootmenu_t *bm, uint32_t now_ms, jes16_menu_action_t act);

/* Is there a usable bitstream for this system on the card? Asked before the running one is given up; a system that goes on
 * because there is none has not been disturbed. 0 = yes, or there is nothing to lose; -2 no card, -12 card not readable,
 * -13 file missing, -4 not a bitstream */
int  jes16_bootmenu_check_bitstream(jes16_bootmenu_t *bm, jes16_mode_t mode);

/* Call it all the time while a system runs: battery RAM of a Genesis game or a calculator's archive to the microSD card, a
 * little work each time */
void jes16_bootmenu_autosave(jes16_bootmenu_t *bm, uint32_t now_ms);

/* The game is about to be stopped by something else than the menu (reset button, sys->leaving): holds the CPU, which resets
 * the console too, saves, and forgets the game */
void jes16_bootmenu_leave_game(jes16_bootmenu_t *bm, uint32_t now_ms);

#endif /* JES16_BOOTMENU_H */
