/*
 * SPDX-FileCopyrightText: Copyright 2020-2026 OpenRTX Contributors
 * 
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef SETTINGS_H
#define SETTINGS_H

#include "hwconfig.h"
#include <stdbool.h>

typedef enum
{
    TIMER_OFF =  0,
    TIMER_5S  =  1,
    TIMER_10S =  2,
    TIMER_15S =  3,
    TIMER_20S =  4,
    TIMER_25S =  5,
    TIMER_30S =  6,
    TIMER_1M  =  7,
    TIMER_2M  =  8,
    TIMER_3M  =  9,
    TIMER_4M  = 10,
    TIMER_5M  = 11,
    TIMER_15M = 12,
    TIMER_30M = 13,
    TIMER_45M = 14,
    TIMER_1H  = 15
}
display_timer_t;

typedef struct
{
    uint8_t brightness;           // Display brightness
    uint8_t contrast;             // Display contrast
    uint8_t sqlLevel;             // Squelch level
    uint8_t voxLevel;             // Vox level
    int8_t  utc_timezone;         // Timezone, in units of half hours
    bool    gps_enabled;          // GPS active
    char    callsign[10];         // Plaintext callsign
    uint8_t display_timer   : 4,  // Standby timer
            m17_can         : 4;  // M17 CAN
    uint8_t vpLevel         : 3,  // Voice prompt level
            vpPhoneticSpell : 1,  // Phonetic spell enabled
            macroMenuLatch  : 1,  // Automatic latch of macro menu
            _reserved       : 3;
    bool    m17_can_rx;           // Check M17 CAN on RX
    char    m17_dest[10];         // M17 destination
    bool    showBatteryIcon;      // Battery display true: icon, false: percentage
    bool    gpsSetTime;           // Use GPS to ajust RTC time
    char    M17_meta_text[8];     // M17 Meta Text (no M17 here: only "OpenRTX" ever stored)
    uint8_t keyfn[6];             // Side keys F1 / MONI / F2, short / long: 0 = default, else function + 1
    char    bootname[12];         // Boot screen name, not NUL terminated when 12 long; empty = "MULTIRX"
    int8_t  mic_gain;             // FM TX mic gain over the TYT level, dB (3 dB steps), HR_C6000 input gain
    uint8_t dmr_id[3];            // DMR: own radio ID, 24 bit little endian (0 = not set)
    uint8_t dmr_tg[3];            // DMR: TX destination, group or private ID (0 = TG 9)
    uint8_t dmr_cc;               // DMR: colour code + 1 (0 = CC 1)
    uint8_t dmr_ts;               // DMR: timeslot - 1 (0 = TS 1)
    uint8_t dmr_call;             // DMR: call type, 0 group, 1 private
    uint8_t _spare2[17];          // Zero (rest of the former 53-byte M17 meta text), no settings reset
    uint8_t sarsat_gain;          // SARSAT: AT1846S RX audio gain for the ADC tap (0-15)
    uint8_t audio_atten;          // FM RX audio: reduction of the AT1846S RX gain, Gain RX = 15 - this (0-15)
    uint8_t dac_test;             // 0 = volume knob, else raw HR_C6000 register 0x37 value (test)
    uint32_t vfo_offset;          // VFO TX offset, Hz (v6 TxOffs)
    uint8_t  vfo_shift;           // VFO TX offset direction: 0 off, 1 +, 2 - (v6 TxODir)
    uint8_t  vfo_step;            // VFO frequency step, index in freq_steps[] (v6 Step)
    uint8_t  decoder_last;        // Mode last opened from the modes launcher
    int8_t   rssi_cal_vhf;        // RSSI correction VHF, dB (v6 DbmCal)
    int8_t   rssi_cal_uhf;        // RSSI correction UHF, dB (v6 DbmCal)
    int16_t  freq_cal;            // Frequency correction, 0.1 ppm (v6 FrCali)
    int8_t   bat_cal;             // Battery reading correction, 10 mV (v6 BatCal)
    uint8_t  tx_lock;             // 0 TX anywhere, 1 amateur bands only (v6 F Lock)
    uint8_t  aprs_fm_off;         // 0: APRS decoded while listening on 144-148 MHz (v6), 1: off
    uint8_t  aprs_popup;          // APRS popup time, index in v6 aprsPopTimes[] (0 = 10 s)
    uint8_t  aprs_bl;             // 0: screen lit by a decoded APRS frame only (v6 "Light on frame"), 1: by the squelch
    uint8_t  afspec_off;          // 0: audio spectrum on the VFO screen, 1: S-meter bar
    uint8_t  _spare[3];           // Zero by default: room for later fields, no settings reset
}
__attribute__((packed)) settings_t;


static const settings_t default_settings =
{
    100,                          // Brightness
#ifdef CONFIG_SCREEN_CONTRAST
    CONFIG_DEFAULT_CONTRAST,      // Contrast
#else
    255,                          // Contrast
#endif
    4,                            // Squelch level, 4 = S3
    0,                            // Vox level
    0,                            // UTC Timezone
    false,                        // GPS enabled
    "N0CALL",                     // Default callsign
    TIMER_30S,                    // 30 seconds
    0,                            // M17 CAN
    0,                            // Voice prompts off
    0,                            // Phonetic spell off
    1,                            // Automatic latch of macro menu enabled
    0,                            // not used
    false,                        // Check M17 CAN on RX
    "",                           // Empty M17 destination
    false,                        // Display battery icon
    false,                        // Update RTC with GPS
    "OpenRTX",                    // Default M17 meta text
    {0},                          // Side keys: default functions
    {0},                          // Boot screen name: default
    0,                            // Mic gain: TYT level
    {0},                          // DMR ID: not set
    {0},                          // DMR TX destination: TG 9
    0,                            // DMR CC 1
    0,                            // DMR TS 1
    0,                            // DMR group call
    {0},                          // Spare
    12,                           // SARSAT audio gain
    0,                            // Speaker attenuation, 1.5 dB steps
    0,                            // DAC register test: off
    0,                            // VFO offset, Hz
    0,                            // VFO offset direction: off
    4,                            // VFO step: 12.5 kHz
    0,                            // Last mode: SARSAT
    0,                            // RSSI correction VHF
    0,                            // RSSI correction UHF
    0,                            // Frequency correction
    0,                            // Battery correction
    0,                            // TX lock off
    0,                            // Background APRS on (144-148 MHz)
    0,                            // APRS popup 10 s
    0,                            // APRS backlight on frame
    0,                            // Audio spectrum on
    {0},                          // Spare
};

/* DMR settings, defaults when zero: no ID, TG 9, CC 1, TS 1, group call */
static inline uint32_t dmr_cfgId(const settings_t *s)
{
    return (uint32_t) s->dmr_id[0] | ((uint32_t) s->dmr_id[1] << 8) | ((uint32_t) s->dmr_id[2] << 16);
}

static inline uint32_t dmr_cfgTg(const settings_t *s)
{
    uint32_t v = (uint32_t) s->dmr_tg[0] | ((uint32_t) s->dmr_tg[1] << 8) | ((uint32_t) s->dmr_tg[2] << 16);
    return (v == 0) ? 9 : v;
}

static inline uint8_t dmr_cfgCc(const settings_t *s)
{
    return (s->dmr_cc == 0) ? 1 : (uint8_t) ((s->dmr_cc - 1) & 0x0F);
}

static inline uint8_t dmr_cfgTs(const settings_t *s)
{
    return (s->dmr_ts != 0) ? 2 : 1;
}

static inline void dmr_put24(uint8_t *d, uint32_t v)
{
    d[0] = (uint8_t) v;
    d[1] = (uint8_t) (v >> 8);
    d[2] = (uint8_t) (v >> 16);
}

#endif /* SETTINGS_H */
