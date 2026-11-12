/*
 * SPDX-FileCopyrightText: Copyright 2020-2026 OpenRTX Contributors
 * 
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "interfaces/platform.h"
#include "interfaces/delays.h"
#include "interfaces/radio.h"
#include "rtx/OpMode_FM.hpp"
#include "rtx/rtx.h"
#include "rtx/decoders.h"
#include "protocols/DECODERS/decoder.h"
#include "protocols/DECODERS/declog.h"
#include "core/afspec.h"
#include "rtx/fmcap.h"
#include <stdlib.h>

#if defined(PLATFORM_TTWRPLUS)
#include "drivers/baseband/AT1846S.h"
#endif

/**
 * \internal
 * On MD-UV3x0 radios the volume knob does not regulate the amplitude of the
 * analog signal towards the audio amplifier but it rather serves to provide a
 * digital value to be fed into the HR_C6000 lineout DAC gain. We thus have to
 * provide the helper function below to keep the real volume level consistent
 * with the knob position.
 */
#if defined(PLATFORM_TTWRPLUS)
void _setVolume()
{
    static uint8_t oldVolume = 0xFF;
    uint8_t volume = platform_getVolumeLevel();

    if(volume == oldVolume)
        return;

    // AT1846S volume control is 4 bit
    AT1846S::instance().setRxAudioGain(volume / 16, volume / 16);
    oldVolume = volume;
}
#endif

/* capture diagnostics (fmcap.h), written by the rtx thread */
static fmcap_stats_t capStats;
static long long     capLastGet = 0;

extern "C" void fmcap_getStats(fmcap_stats_t *s)
{
    *s = capStats;
}

static void capLevel(const stream_sample_t *d, size_t n)
{
    if(n == 0) return;
    int32_t sum = 0;
    for(size_t i = 0; i < n; i++) sum += d[i];
    int32_t mean = sum / (int32_t) n;
    int64_t sq = 0;
    int32_t pk = 0;
    uint32_t clip = 0;
    for(size_t i = 0; i < n; i++)
    {
        int32_t v = d[i] - mean;
        sq += (int64_t) v * v;
        if(v < 0) v = -v;
        if(v > pk) pk = v;
        if((d[i] <= 8) || (d[i] >= 4087)) clip++;
    }
    uint32_t ms = (uint32_t) (sq / (int64_t) n), r = 0;
    while((r + 1) * (r + 1) <= ms) r++;         /* small: sqrt by steps is fine */
    capStats.rms  = (uint16_t) r;
    capStats.peak = (uint16_t) pk;
    capStats.dc   = (uint16_t) mean;
    capStats.clip = (uint8_t) ((clip * 100) / n);
}

OpMode_FM::OpMode_FM() : rfSqlOpen(false), sqlOpen(false), enterRx(true),
                         aprsPath(-1), aprsId(-1), aprsBuf(NULL), aprsHalf(0),
                         aprsRun(false)
{
}

OpMode_FM::~OpMode_FM()
{
    stopAprs();
    stopCapture();
}

/*
 * RX audio capture (RTX -> MCU) at the APRS decoder rate, shared by the
 * background APRS decoder and the audio spectrum. It runs whatever the
 * squelch, only the speaker path follows it.
 */
void OpMode_FM::startCapture()
{
    const uint32_t rate = decoder_get(DEC_APRS)->rate;

    // 30 ms halves: the ADC paces the update loop at the usual 33 Hz
    aprsHalf = (rate * 3) / 100;
    aprsBuf  = (stream_sample_t *) malloc(2 * aprsHalf * sizeof(stream_sample_t));
    if(aprsBuf == NULL) return;

    aprsPath = audioPath_request(SOURCE_RTX, SINK_MCU, PRIO_RX);
    if(aprsPath >= 0)
        aprsId = audioStream_start(aprsPath, aprsBuf, 2 * aprsHalf, rate,
                                   STREAM_INPUT | BUF_CIRC_DOUBLE);
    capLastGet = 0;
}

void OpMode_FM::stopCapture()
{
    if(aprsId >= 0)
        audioStream_terminate(aprsId);
    if(aprsPath >= 0)
        audioPath_release(aprsPath);
    aprsId   = -1;
    aprsPath = -1;

    free(aprsBuf);
    aprsBuf = NULL;
    afspec_reset();
}

void OpMode_FM::startAprs()
{
    const decoder_t *dec = decoder_get(DEC_APRS);

    dec_aprs_setOpen(true);
    if(dec->start(dec->rate) == false)
    {
        dec_aprs_setOpen(false);
        return;
    }
    aprsRun = true;
    declog_attach(DEC_APRS);
}

void OpMode_FM::stopAprs()
{
    if(aprsRun)
    {
        decoder_get(DEC_APRS)->stop();
        dec_aprs_setOpen(false);
        declog_end();
    }
    aprsRun = false;
}

void OpMode_FM::enable()
{
    // When starting, close squelch and prepare for entering in RX mode.
    rfSqlOpen = false;
    sqlOpen   = false;
    enterRx   = true;
}

void OpMode_FM::disable()
{
    // Clean shutdown.
    platform_ledOff(GREEN);
    platform_ledOff(RED);
    stopAprs();
    stopCapture();
    audioPath_release(rxAudioPath);
    audioPath_release(txAudioPath);
    radio_disableRtx();
    rfSqlOpen = false;
    sqlOpen   = false;
    enterRx   = false;
}

void OpMode_FM::update(rtxStatus_t *const status, const bool newCfg)
{
    (void) newCfg;

    #if defined(PLATFORM_TTWRPLUS)
    // Set output volume by changing the HR_C6000 DAC gain
    _setVolume();
    #endif

    // RX logic
    if(status->opStatus == RX)
    {
        // RF squelch, v6 levels on the receiver noise (see rtx_squelchCheck)
        rfSqlOpen = rtx_squelchCheck(status->sqlLevel, rfSqlOpen);

        // Local flags for current RF and tone squelch status
        bool toneOn  = (status->rxToneEn == 1) || (status->rxDcs != 0);
        bool rfSql   = ((toneOn == false) && (rfSqlOpen == true));
        bool toneSql = (toneOn && radio_checkRxDigitalSquelch());

        // Audio control
        if((sqlOpen == false) && (rfSql || toneSql))
        {
            rxAudioPath = audioPath_request(SOURCE_RTX, SINK_SPK, PRIO_RX);
            if(rxAudioPath > 0) sqlOpen = true;
        }

        if((sqlOpen == true) && (rfSql == false) && (toneSql == false))
        {
            audioPath_release(rxAudioPath);
            sqlOpen = false;
        }
    }
    else if((status->opStatus == OFF) && enterRx)
    {
        radio_disableRtx();

        radio_enableRx();
        status->opStatus = RX;
        enterRx = false;
    }

    // TX logic
    if(platform_getPttStatus() && (status->opStatus != TX) &&
                                  (status->txDisable == 0))
    {
        audioPath_release(rxAudioPath);
        radio_disableRtx();

        txAudioPath = audioPath_request(SOURCE_MIC, SINK_RTX, PRIO_TX);
        radio_enableTx();

        status->opStatus = TX;
    }

    if(!platform_getPttStatus() && (status->opStatus == TX))
    {
        audioPath_release(txAudioPath);
        radio_disableRtx();

        status->opStatus = OFF;
        enterRx = true;
        sqlOpen = false;  // Force squelch to be redetected.
    }

    // Led control logic
    switch(status->opStatus)
    {
        case RX:
            if(radio_checkRxDigitalSquelch())
            {
                platform_ledOn(GREEN);  // Red + green LEDs ("orange"): tone squelch open
                platform_ledOn(RED);
            }
            else if(rfSqlOpen)
            {
                platform_ledOn(GREEN);  // Green LED only: RF squelch open
                platform_ledOff(RED);
            }
            else
            {
                platform_ledOff(GREEN);
                platform_ledOff(RED);
            }

            break;

        case TX:
            platform_ledOff(GREEN);
            platform_ledOn(RED);
            break;

        default:
            platform_ledOff(GREEN);
            platform_ledOff(RED);
            break;
    }

    // Background APRS (144-148 MHz) and audio spectrum, stopped while
    // transmitting
    bool rx       = (status->opStatus == RX);
    bool wantAprs = (status->aprsListen != 0) && rx;
    bool wantSpec = (status->afSpectrum != 0) && rx;
    bool wantCap  = wantAprs || wantSpec;
    if(wantCap && (aprsBuf == NULL)) startCapture();
    if((wantCap == false) && (aprsBuf != NULL)) stopCapture();
    if(wantAprs && (aprsRun == false) && (aprsBuf != NULL)) startAprs();
    if((wantAprs == false) && aprsRun) stopAprs();

    // inputStream_getData() waits for the next 30 ms half buffer, which
    // paces the loop like the sleep below
    if((aprsBuf != NULL) && (aprsId >= 0) && (audioPath_getStatus(aprsPath) == PATH_OPEN))
    {
        dataBlock_t block = inputStream_getData(aprsId);
        if(block.data != NULL)
        {
            long long t0 = getTick();
            if((capLastGet != 0) && ((t0 - capLastGet) > 45)) capStats.late++;
            capLastGet = t0;
            capStats.blocks++;
            capLevel(block.data, block.len);

            if(wantSpec)
                afspec_feed(block.data, block.len, decoder_get(DEC_APRS)->rate);
            if(aprsRun)
            {
                dec_aprs_setFlat(status->aprsFlat != 0);
                decoder_get(DEC_APRS)->feed(block.data, block.len);
            }

            long long dt = getTick() - t0;
            if(dt > capStats.procMax) capStats.procMax = (uint8_t) ((dt > 255) ? 255 : dt);
            return;
        }
    }

    // Sleep thread for 30ms for 33Hz update rate
    sleepFor(0u, 30u);
}

bool OpMode_FM::rxSquelchOpen()
{
    return sqlOpen;
}
