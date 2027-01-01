#include "virtual_rtc.h"
#include <string.h>

vrtc_t vrtc;

#define STATUS  0x0Eu
#define CTRL1   0x0Fu
#define CTRL2   0x10u
#define UNIX0   0x1Bu
#define EEADDR  0x25u
#define EEDATA  0x26u
#define EECMD   0x27u
#define CLKOUT  0x35u
#define OFFSET  0x36u
#define BACKUP  0x37u

#define FACTORY_OFFSET 0x5Au
#define FACTORY_BACKUP 0x90u /* EEOffset's lowest bit is set; FEDE = 1, no battery switch */

static bool switch_on(void) { return (vrtc.ram[BACKUP] & 0x04u) != 0u; } /* BSM = 01 or 11 */

static void mirror(void) { memcpy(&vrtc.ram[0x30], &vrtc.eeprom[0x30], 8u); }

/* Power-on reset: the registers have their reset values, the settings come out of the EEPROM 66 ms later */
static void power_on_reset(void) {
    memset(vrtc.ram, 0, sizeof(vrtc.ram));
    vrtc.ram[0x04] = 1u; vrtc.ram[0x05] = 1u;
    vrtc.ram[0x07] = vrtc.ram[0x08] = vrtc.ram[0x09] = 0x80u;
    vrtc.ram[STATUS] = 0x11u;   /* PORF: the time is worth nothing. UF comes within a second */
    vrtc.unix_s = vrtc.part_ms = 0u;
    vrtc.ee_step = 0u;
    vrtc.silent_until = vrtc.now_ms + 200u; /* the crystal starts */
    vrtc.busy_until   = vrtc.silent_until + 66u;
    mirror();
    vrtc.alive = true;
}

void vrtc_pass(uint32_t ms) {
    vrtc.now_ms += ms;
    if (!vrtc.alive) return;
    const uint32_t day = vrtc.unix_s / 86400u;
    vrtc.unix_s  += (vrtc.part_ms + ms) / 1000u;
    vrtc.part_ms  = (vrtc.part_ms + ms) % 1000u;
    /* Once a day the settings are read again from the EEPROM: what is only in the mirror does not last */
    if (vrtc.unix_s / 86400u != day && vrtc.vdd && !(vrtc.ram[CTRL1] & 0x08u)) mirror();
}

void vrtc_power(bool on) {
    if (on == vrtc.vdd) return;
    vrtc.vdd = on;
    if (on) {
        if (!vrtc.alive) power_on_reset();
        return;
    }
    if (vrtc.now_ms < vrtc.busy_until || !vrtc.battery || !switch_on()) vrtc.alive = false;
}

void vrtc_reset(void) {
    memset(&vrtc, 0, sizeof(vrtc));
    vrtc.eeprom[CLKOUT] = 0xC0u;
    vrtc.eeprom[OFFSET] = FACTORY_OFFSET;
    vrtc.eeprom[BACKUP] = FACTORY_BACKUP;
    vrtc.battery = true;
    vrtc_power(true);
    vrtc_pass(60000u);
}

static bool answers(void) {
    vrtc.transfers++;
    return vrtc.vdd && !vrtc.absent && !vrtc.stuck && vrtc.now_ms >= vrtc.silent_until;
}

bool vrtc_read(uint8_t reg, uint8_t *data, uint32_t n) {
    if (!answers()) return false;
    for (uint32_t i = 0; i < 4u; i++) vrtc.ram[UNIX0 + i] = (uint8_t)(vrtc.unix_s >> (8u * i));
    if (vrtc.now_ms < vrtc.busy_until) vrtc.ram[STATUS] |= 0x80u;
    else vrtc.ram[STATUS] &= 0x7Fu;
    for (uint32_t i = 0; i < n; i++, reg++) {
        data[i] = (reg & 63u) == EECMD ? 0u : vrtc.ram[reg & 63u];
        if (vrtc.tear && reg == UNIX0) { /* "fully readable but not blocked" */
            vrtc.tear = false;
            vrtc_pass(1000u);
            for (uint32_t k = 0; k < 4u; k++) vrtc.ram[UNIX0 + k] = (uint8_t)(vrtc.unix_s >> (8u * k));
        }
    }
    return true;
}

static void command(uint8_t v) {
    if (v == 0u) { vrtc.ee_step = 1u; return; }
    const bool ready = vrtc.ee_step == 1u && vrtc.now_ms >= vrtc.busy_until;
    vrtc.ee_step = 0u;
    if (!ready || switch_on()) { vrtc.ignored++; return; } /* 37h: "the user has to disable the Backup Switchover function" */
    if (!(vrtc.ram[CTRL1] & 0x08u)) vrtc.collisions++;
    const uint8_t a = vrtc.ram[EEADDR] & 63u, d = vrtc.ram[EEDATA];
    if (v == 0x21u) {
        if (a == 0x2Bu || a == OFFSET || (a == BACKUP && ((d ^ vrtc.eeprom[a]) & 0x80u))) vrtc.factory++;
        if (a < 0x2Cu || (a >= 0x30u && a < 0x38u)) { vrtc.eeprom[a] = d; vrtc.writes++; }
        vrtc.busy_until = vrtc.now_ms + 16u;
    } else if (v == 0x22u) {
        vrtc.ram[EEDATA] = vrtc.eeprom[a];
        vrtc.busy_until = vrtc.now_ms + 2u;
    } else if (v == 0x11u) {
        if (vrtc.ram[OFFSET] != vrtc.eeprom[OFFSET] || ((vrtc.ram[BACKUP] ^ vrtc.eeprom[BACKUP]) & 0x80u)) vrtc.factory++;
        memcpy(&vrtc.eeprom[0x30], &vrtc.ram[0x30], 8u);
        vrtc.writes += 8u;
        vrtc.busy_until = vrtc.now_ms + 63u;
    } else if (v == 0x12u) {
        mirror();
        vrtc.busy_until = vrtc.now_ms + 4u;
    }
}

bool vrtc_write(uint8_t reg, const uint8_t *data, uint32_t n) {
    if (!answers()) return false;
    bool time = false;
    for (uint32_t i = 0; i < 4u; i++) vrtc.ram[UNIX0 + i] = (uint8_t)(vrtc.unix_s >> (8u * i));
    for (uint32_t i = 0; i < n; i++, reg++) {
        const uint8_t r = reg & 63u;
        if (r == 0x28u || (r >= 0x14u && r <= 0x1Au) || (r > 0x28u && r < 0x30u) || r > 0x37u) continue; /* can't be written */
        if (r == EECMD) { command(data[i]); continue; }
        if (r == STATUS) { vrtc.ram[r] &= (uint8_t)(data[i] | 0x80u); continue; }                    /* flags are only cleared */
        if (r == CTRL2) { if (data[i] & 1u) vrtc.part_ms = 0u; vrtc.ram[r] = data[i] & 0xFEu; continue; }
        if (r == 0u) vrtc.part_ms = 0u;
        if (r >= UNIX0 && r < UNIX0 + 4u) time = true;
        if (r == BACKUP && ((data[i] ^ vrtc.ram[r]) & 0x80u)) vrtc.factory++;
        if (r == OFFSET && data[i] != vrtc.ram[r]) vrtc.factory++;
        vrtc.ram[r] = data[i];
    }
    if (time) {
        vrtc.unix_s = 0u;
        for (uint32_t i = 0; i < 4u; i++) vrtc.unix_s |= (uint32_t)vrtc.ram[UNIX0 + i] << (8u * i);
    }
    return true;
}
