#ifndef JES68K_CLI_H
#define JES68K_CLI_H

#include "jes68k_bt.h"
#include "jes68k_hw.h"
#include <stddef.h>

/*
 * JES-68K — USB-CDC Port 1 & Wireless BT SPP/NUS System Controller CLI (C11)
 * Commands:
 *   help                       - Show command list
 *   status                     - Show active mode, FPGA DONE, USB power/fault, BT, CRC32
 *   mode netbsd|mac|genesis|ti|openbsd - Switch ECP5 bitstream from microSD (/JES68K/BIT/<MODE>.BIT)
 *   menu                       - Stop the running system and open the boot menu
 *   usb on|off                 - Manually toggle J_USBA + J_ACC host power
 *   bt status|list|scan|pair|on|off|clear|unpair - Manage built-in RM2 Bluetooth 5.2 (Classic+BLE)
 */

int jes68k_cli_exec(
    jes68k_sys_state_t      *st,
    const jes68k_sys_hal_t  *hal,
    const char             *line,
    char                   *resp,
    size_t                  resp_cap
);

int jes68k_cli_exec_ext(
    jes68k_sys_state_t      *st,
    const jes68k_sys_hal_t  *hal,
    jes68k_bt_t             *bt,
    const char             *line,
    char                   *resp,
    size_t                  resp_cap
);


#endif /* JES68K_CLI_H */
