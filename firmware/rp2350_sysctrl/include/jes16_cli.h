#ifndef JES16_CLI_H
#define JES16_CLI_H

#include "jes16_bt.h"
#include "jes16_hw.h"
#include <stddef.h>

/*
 * JES-16 (jes68k) — USB-CDC Port 1 & Wireless BT SPP/NUS System Controller CLI (C11)
 * Commands:
 *   help                       - Show command list
 *   status                     - Show active mode, FPGA DONE, USB power/fault, BT, CRC32
 *   mode netbsd|mac|genesis|ti - Switch ECP5 bitstream from microSD (/JES16/BIT/<MODE>.BIT)
 *   menu                       - Stop the running system and open the boot menu
 *   usb on|off                 - Manually toggle J_USBA + J_ACC host power
 *   bt status|list|scan|pair|on|off|clear|unpair - Manage built-in RM2 Bluetooth 5.2 (Classic+BLE)
 */

int jes16_cli_exec(
    jes16_sys_state_t      *st,
    const jes16_sys_hal_t  *hal,
    const char             *line,
    char                   *resp,
    size_t                  resp_cap
);

int jes16_cli_exec_ext(
    jes16_sys_state_t      *st,
    const jes16_sys_hal_t  *hal,
    jes16_bt_t             *bt,
    const char             *line,
    char                   *resp,
    size_t                  resp_cap
);

const char *jes16_mode_sd_path(jes16_mode_t mode);

#endif /* JES16_CLI_H */
