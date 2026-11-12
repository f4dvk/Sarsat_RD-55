/*
 * SPDX-FileCopyrightText: Copyright 2020-2026 OpenRTX Contributors
 * 
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "core/ui.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "core/event.h"
#include "core/state.h"
#include "core/battery.h"
#include "rtx/rtx.h"
#include "core/dcs.h"
#include "hwconfig.h"
#include "interfaces/platform.h"
#include "interfaces/nvmem.h"
#include "interfaces/delays.h"
#include "core/crc.h"

state_t state;
pthread_mutex_t state_mutex;
static long long int lastUpdate = 0;
static uint16_t state_hash();
static uint16_t savedHash = 0;

// Commonly used frequency steps, expressed in Hz
const uint32_t freq_steps[] = { 1000,  5000,  6250,  10000, 12500,
                                15000, 20000, 25000, 50000, 100000 };
const size_t n_freq_steps = sizeof(freq_steps) / sizeof(freq_steps[0]);

void state_init()
{
    pthread_mutex_init(&state_mutex, NULL);

    /*
     * Try loading settings from nonvolatile memory and default to sane values
     * in case of failure.
     */
    if (nvm_readSettings(&state.settings) < 0) {
        state.settings = default_settings;
    }

    /*
     * Try loading VFO configuration from nonvolatile memory and default to sane
     * values in case of failure.
     */
    if (nvm_readVfoChannelData(&state.channel) < 0) {
        state.channel = cps_getDefaultChannel();
    }

    /* The DAC register test is a diagnostic: never start with the knob
     * ignored because a test value was left in the saved settings. */
    state.settings.dac_test = 0;

    /* The SARSAT receive mode is entered from its screen only: a VFO saved
     * while that screen was open must come back as plain FM. */
    if (state.channel.mode == OPMODE_DECODER) {
        state.channel.mode = OPMODE_FM;
    }

/*
     * Initialise remaining fields
     */
#ifdef CONFIG_RTC
    state.time = platform_getCurrentTime();
#endif
    state.v_bat = platform_getVbat() + state.settings.bat_cal * 10;
    state.charge = battery_getCharge(state.v_bat);
    state.rssi = -127.0f;
    state.volume = platform_getVolumeLevel();

    state.channel_index = 0; // Set default channel index (it is 0-based)
    state.bank_enabled = false;
    state.rtxStatus = RTX_OFF;
    state.emergency = false;
    state.txDisable = false;
    // VFO step persisted in the settings (v6 Step), 12.5 kHz by default
    state.step_index = (state.settings.vfo_step < n_freq_steps) ? state.settings.vfo_step : 4;
    if(state.settings.vfo_shift > 2) state.settings.vfo_shift = 0;
    if(state.settings.sqlLevel > 9) state.settings.sqlLevel = 9;   // v6 range 0..9
    if(state.channel.mode == OPMODE_FM)
    {
        if(state.channel.fm.rxDcs > DCS_SEL_MAX) state.channel.fm.rxDcs = 0;
        if(state.channel.fm.txDcs > DCS_SEL_MAX) state.channel.fm.txDcs = 0;
    }

    // Force brightness field to be in range 0 - 100
    if (state.settings.brightness > 100) {
        state.settings.brightness = 100;
    }

    // What is in memory now is what was loaded: nothing to save until it changes
    savedHash = state_hash();
}

/*
 * Settings and VFO are saved when the radio is switched off, but that relies
 * on the firmware seeing the power knob go off before the supply drops. Save
 * them as well a few seconds after the last change, so that a tuned frequency
 * or an edited setting survives whatever way the radio is turned off.
 */
#define STATE_SAVE_DELAY_MS 3000

static long long dirtySince = -1;

static uint16_t state_hash()
{
    uint16_t h  = crc_ccitt(&state.settings, sizeof(settings_t));
    h ^= crc_ccitt(&state.channel, sizeof(channel_t));
    return h;
}

/* What the flash keeps of the channel: a decoder mode is left as plain FM on
 * the frequency it was opened from, so that a power-off in a mode does not
 * leave the VFO on 144.800 or 403.000. */
static void savedChannel(channel_t *ch)
{
    *ch = state.channel;
    if(ch->mode == OPMODE_DECODER)
    {
        ch->mode = OPMODE_FM;
        if(state.dec_restore)
        {
            ch->rx_frequency = state.dec_rx;
            ch->tx_frequency = state.dec_tx;
        }
    }
}

static void state_autoSave()
{
    settings_t settings;
    channel_t  channel;
    long long  now = getTick();

    pthread_mutex_lock(&state_mutex);
    uint16_t hash = state_hash();
    if(hash == savedHash)
    {
        dirtySince = -1;
        pthread_mutex_unlock(&state_mutex);
        return;
    }

    if(dirtySince < 0)
        dirtySince = now;

    bool save = (now - dirtySince) >= STATE_SAVE_DELAY_MS;
    if(save)
    {
        settings = state.settings;
        savedChannel(&channel);
    }
    pthread_mutex_unlock(&state_mutex);

    if(save == false)
        return;

    // Never store a brightness of 0 to avoid booting with a black screen
    if(settings.brightness == 0)
        settings.brightness = 5;

    if(nvm_writeSettingsAndVfo(&settings, &channel) == 0)
    {
        savedHash  = hash;
        dirtySince = -1;
    }
    else
    {
        // Failed: try again later, without hammering the flash
        dirtySince = now + 30000 - STATE_SAVE_DELAY_MS;
    }
}

void state_terminate()
{
    // Never store a brightness of 0 to avoid booting with a black screen
    if (state.settings.brightness == 0) {
        state.settings.brightness = 5;
    }

    channel_t ch;
    savedChannel(&ch);
    nvm_writeSettingsAndVfo(&state.settings, &ch);
    pthread_mutex_destroy(&state_mutex);
}

void state_task()
{
    // Update radio state once every 100ms
    if ((getTick() - lastUpdate) < 100)
        return;

    lastUpdate = getTick();

    pthread_mutex_lock(&state_mutex);

    /*
     * Low-pass filtering with a time constant of 10s when updated at 1Hz
     * Original computation: state.v_bat = 0.02*vbat + 0.98*state.v_bat
     * Peak error is 18mV when input voltage is 49mV.
     *
     * NOTE: GD77 and DM-1801 already have an hardware low-pass filter on the
     * vbat pin. Adding also the digital one seems to cause more troubles than
     * benefits.
     */
    uint16_t vbat = platform_getVbat() + state.settings.bat_cal * 10;   // v6 BatCal
#if defined(PLATFORM_GD77) || defined(PLATFORM_DM1801)
    state.v_bat = vbat;
#else
    state.v_bat -= (state.v_bat * 2) / 100;
    state.v_bat += (vbat * 2) / 100;
#endif

    /*
     * Update volume level, as a 50% average between previous value and a new
     * read of the knob position. This gives a good reactivity while preventing
     * the volume level to jitter when the knob is not being moved.
     */
    uint16_t vol = platform_getVolumeLevel() + state.volume;
    state.volume = vol / 2;

    state.charge = battery_getCharge(state.v_bat);
    state.rssi = rtx_getRssi();
    state.noise = rtx_getNoise();

#ifdef CONFIG_RTC
    state.time = platform_getCurrentTime();
#endif

    pthread_mutex_unlock(&state_mutex);

    state_autoSave();

    ui_pushEvent(EVENT_STATUS, 0);
}

void state_resetSettingsAndVfo()
{
    state.settings = default_settings;
    state.channel = cps_getDefaultChannel();
}
