#ifndef VIRTUAL_RTC_H
#define VIRTUAL_RTC_H

#include <stdbool.h>
#include <stdint.h>

/*
 * U_RTC and its coin battery as the system controller meets them, written from Micro Crystal's application manual of the
 * RV-3028-C7 (Rev. 1.4): registers, the settings EEPROM with its RAM mirror, and what a power cut leaves behind.
 */
typedef struct {
    uint8_t  ram[64];        /* registers 00h-3Fh; 30h-37h are the mirror of the settings */
    uint8_t  eeprom[64];     /* 00h-2Ah for the user, 30h-37h settings */
    bool     vdd, battery;   /* supply of the board, a cell in J_BAT */
    bool     alive;          /* the clock has had power all the time since it was started */
    bool     absent, stuck;  /* no chip on the bus; the bus held low by something */
    uint32_t unix_s, part_ms;
    uint64_t now_ms, silent_until, busy_until;
    bool     tear;           /* the next second begins in the middle of the next reading of the counter */
    uint8_t  ee_step;        /* 1 = EECMD has got its 00h */
    /* What the manual forbids or what would harm the chip */
    uint32_t ignored;        /* commands while EEbusy = 1, without the 00h before, or with the battery switch on */
    uint32_t collisions;     /* EEPROM used while the automatic refresh was on (EERD = 0) */
    uint32_t factory;        /* the calibration of the factory was changed */
    uint32_t writes;         /* bytes written to the EEPROM */
    uint32_t transfers;      /* I2C transfers that were tried */
} vrtc_t;

extern vrtc_t vrtc;

void vrtc_reset(void);              /* as it comes from the factory, with power and a battery, a minute after power-on */
void vrtc_pass(uint32_t ms);
void vrtc_power(bool on);           /* the board's supply */
bool vrtc_read(uint8_t reg, uint8_t *data, uint32_t n);
bool vrtc_write(uint8_t reg, const uint8_t *data, uint32_t n);

#endif /* VIRTUAL_RTC_H */
