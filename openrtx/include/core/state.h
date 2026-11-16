/*
 * SPDX-FileCopyrightText: Copyright 2020-2026 OpenRTX Contributors
 * 
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef STATE_H
#define STATE_H

#include "core/datatypes.h"
#include "core/settings.h"
#include <pthread.h>
#include <stdbool.h>
#include "core/cps.h"
#include "core/gps.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Part of this structure has been commented because the corresponding
 * functionality is not yet implemented.
 * Uncomment once the related feature is ready
 */
typedef struct {
    uint8_t devStatus;
    datetime_t time;
    uint16_t v_bat;
    uint8_t charge;
    rssi_t rssi;
    uint8_t noise;                // receiver noise, squelch measure
    uint8_t volume;

    uint8_t ui_screen;
    uint8_t decoder;              // decoder mode to run (enum decoderKind)
    bool    ism_scan;             // ISM mode: 433 MHz band scan running
    bool    monitor;              // Side key MONITOR: squelch held open
    bool    dmr_test;             // DMR RX test screen: VFO received in DMR
    bool    chan_mem;             // the channel is a codeplug one (MEM screen last)
    uint32_t dmr_dst;             // DMR in use: TX destination (TG or private ID)
    uint8_t  dmr_cc;              // DMR in use: colour code
    uint8_t  dmr_ts;              // DMR in use: timeslot, 1 or 2
    bool     dmr_priv;            // DMR in use: private call
    uint8_t  dmr_mode;            // DMR in use: channel access mode (enum dmrMode)
    uint8_t  dmr_rxts;            // DMR in use: receive timeslot (dmr_ts: transmit)
    char     dmr_ct[17];          // DMR in use: codeplug contact name, "" none
    bool    dec_restore;          // a decoder mode retuned the channel...
    freq_t  dec_rx, dec_tx;       // ...from these frequencies (what gets saved)
    uint8_t tuner_mode;

    uint16_t channel_index;
    channel_t channel;
    channel_t vfo_channel;
    vfoMem_t  vfo_other;          // VFO A / B: the one not shown (settings.vfo_sel)
    bool bank_enabled;
    uint16_t bank;
    uint8_t rtxStatus;
    bool tone_enabled;
    bool aprs_kiss;               // KISS TNC on the USB serial port (APRS menu, not kept at power-off)
    bool tone_key;                // Key function 1750: transmit with the 1750 Hz tone while the key is held

    bool emergency;
    settings_t settings;
    gps_t gps_data;
    bool gps_set_time;
    bool gpsDetected;
    bool backup_eflash;
    bool restore_eflash;
    bool txDisable;
    uint8_t step_index;
} state_t;

/* DMR channel access mode of a codeplug channel: the menu choice if any,
 * else a repeater when TX and RX differ (the official firmware: more than
 * 0x1000 x 10 Hz), else DCDM when the codeplug allows it, else DMO */
static inline uint8_t dmr_chanMode(const channel_t *ch)
{
    if(ch->dmr.mode != 0) return (uint8_t) ((ch->dmr.mode - 1) & 0x03);
    freq_t d = (ch->tx_frequency > ch->rx_frequency) ? (ch->tx_frequency - ch->rx_frequency)
                                                     : (ch->rx_frequency - ch->tx_frequency);
    if(d > 40960) return DMR_MODE_RPT;
    return ch->dmr.dcdm ? (uint8_t) DMR_MODE_DCDM : (uint8_t) DMR_MODE_DMO;
}

extern const uint32_t freq_steps[];
extern const size_t n_freq_steps;

enum TunerMode {
    VFO = 0,
    CH,
    SCAN,
    CHSCAN,
};

enum RtxStatus {
    RTX_OFF = 0,
    RTX_RX,
    RTX_TX,
};

enum DeviceStatus {
    PWROFF = 0,
    STARTUP,
    RUNNING,
    DATATRANSFER,
    SHUTDOWN,
};

extern state_t state;
extern pthread_mutex_t state_mutex;

/**
 * Initialise radio state mutex and radio state variable, reading the
 * informations from device drivers.
 */
void state_init();

/**
 * Terminate the radio state saving persistent settings to flash and destroy
 * the state mutex.
 */
void state_terminate();

/**
 * Update radio state fetching data from device drivers.
 */
void state_task();

/**
 * Reset the fields of radio state containing user settings and VFO channel.
 */
void state_resetSettingsAndVfo();

#ifdef __cplusplus
} // extern "C"
#endif

#endif /* STATE_H */
