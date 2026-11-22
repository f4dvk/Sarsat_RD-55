/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * OpMode_Decoder.cpp -- see OpMode_Decoder.hpp.
 */
#include "protocols/DECODERS/dec_mem.h"
#include "interfaces/platform.h"
#include "interfaces/delays.h"
#include "interfaces/radio.h"
#include "rtx/OpMode_Decoder.hpp"
#include "core/afspec.h"
#include "rtx/decoders.h"
#include "rtx/rtx.h"
#include "protocols/DECODERS/declog.h"
#include <stdlib.h>
#include <string.h>

OpMode_Decoder::OpMode_Decoder() : enterRx(true), rfSqlOpen(false), spkOpen(false),
                                   spkPath(-1), basebandPath(-1), basebandId(-1),
                                   streamBuf(NULL), streamHalf(0), dec(NULL),
                                   kind(0xFF), running(false), scanOn(false),
                                   dwelling(false), scanCh(0), sweepT0(0), dwellT0(0),
                                   lastCarrier(0), sweepNo(0), validMark(0)
{
}

/*
 * ISM band scan: each step retunes the AT1846S (radio_tuneRx, two register
 * writes), waits for it to settle and keeps the highest of a few RSSI
 * readings (an OOK carrier is pulsed). A channel 10 dB over its own noise
 * floor stops the scan: the OOK decoder then runs there until the channel
 * has been quiet for 1.5 s. A steady carrier that gives no valid frame in
 * 6 s (a voice LPD, an interferer) is skipped for 30 sweeps.
 */
static constexpr int       SCAN_SETTLE_MS = 4;
static constexpr int       SCAN_READS     = 3;
static constexpr int       SCAN_HIT_DB    = 10;
static constexpr int       SCAN_HOLD_DB   = 6;
static constexpr long long SCAN_QUIET_MS  = 1500;
static constexpr long long SCAN_STEADY_MS = 6000;
static constexpr uint8_t   SCAN_SKIP      = 30;
static constexpr int8_t    FLOOR_UNKNOWN  = -128;  // readings are clamped to -127..-26

void OpMode_Decoder::scanStart()
{
    scanOn   = true;
    dwelling = false;
    scanCh   = ISMSCAN_N - 1;
    sweepNo  = 0;
    for(int i = 0; i < ISMSCAN_N; i++) { floorDb[i] = FLOOR_UNKNOWN; busy[i] = 0; }
    ismscan_begin();
    sweepT0 = getTick();
}

void OpMode_Decoder::scanStop(const rtxStatus_t *status)
{
    scanOn   = false;
    dwelling = false;
    ismscan_end();
    radio_tuneRx(status->rxFrequency);      // back to the mode frequency
}

bool OpMode_Decoder::scanStep()
{
    long long now = getTick();

    /* next channel, the ones held by a steady carrier are skipped */
    for(int k = 0; k < ISMSCAN_N; k++)
    {
        scanCh = (uint8_t) ((scanCh + 1) % ISMSCAN_N);
        if(scanCh == 0)
        {
            ismscan_sweepDone((uint16_t) ((now - sweepT0 > 65535) ? 65535 : now - sweepT0));
            sweepT0 = now;
            sweepNo++;
            for(int i = 0; i < ISMSCAN_N; i++) if(busy[i] > 0) busy[i]--;
        }
        if(busy[scanCh] == 0) break;
    }

    radio_tuneRx(ismscan_freq(scanCh));
    sleepFor(0u, SCAN_SETTLE_MS);
    int best = -127;
    for(int r = 0; r < SCAN_READS; r++)
    {
        int v = (int) radio_getRssi();
        if((v < -25) && (v > best)) best = v;     // full scale right after a retune: ignored
        if(r < SCAN_READS - 1) sleepFor(0u, 1u);
    }
    if(best < -127) best = -127;                  // int8 storage, the AT1846S reads down to -137

    /* floor: follows a lower reading at once, rises 1 dB per sweep */
    int8_t &fl = floorDb[scanCh];
    if((fl == FLOOR_UNKNOWN) || (best < fl)) fl = (int8_t) best;
    else if(best > fl)              fl = (int8_t) (fl + 1);
    ismscan_level(scanCh, (int8_t) best, fl);

    bool hit = (sweepNo >= 1) && (best >= fl + SCAN_HIT_DB) && (best >= -118);
    if(hit)
    {
        dwelling    = true;
        dwellT0     = now;
        lastCarrier = now;
        validMark   = ismscan_validCount();
        /* fresh decoder: nothing of the other channels in its buffers */
        dec->stop();
        dec->start(dec->rate);
    }
    ismscan_tuned(scanCh, hit);
    return hit;
}

void OpMode_Decoder::dwellCheck()
{
    long long now = getTick();
    int v = (int) radio_getRssi();
    if((v < -25) && (v >= floorDb[scanCh] + SCAN_HOLD_DB)) lastCarrier = now;

    bool valid = ismscan_validSince(validMark);
    bool quiet = (now - lastCarrier > SCAN_QUIET_MS);
    bool steady = !valid && (now - dwellT0 > SCAN_STEADY_MS);
    if(quiet || steady)
    {
        if(steady) busy[scanCh] = SCAN_SKIP;
        dwelling = false;
        ismscan_tuned(scanCh, false);
    }
}

#ifdef RD55_TRACE
extern "C" void rd55_trace(char tag, const uint16_t *v, uint8_t n);
extern "C" uint16_t rd55_adc1(uint8_t channel);
#endif

OpMode_Decoder::~OpMode_Decoder()
{
    stopCapture();
}

void OpMode_Decoder::enable()
{
    rfSqlOpen = false;
    spkOpen   = false;
    enterRx   = true;
    kind      = 0xFF;          // capture starts on the first update()
}

void OpMode_Decoder::disable()
{
    platform_ledOff(GREEN);
    platform_ledOff(RED);
    if(scanOn)
    {
        scanOn   = false;
        dwelling = false;
        ismscan_end();
    }
    stopCapture();
    if(spkOpen)
    {
        audioPath_release(spkPath);
        spkOpen = false;
    }
    radio_disableRtx();
    rfSqlOpen = false;
    enterRx   = false;
}

void OpMode_Decoder::startCapture(uint8_t k)
{
    stopCapture();
    afspec_release();   /* the FM spectrum buffers: the decoder needs the RAM */

    kind = k;
    dec  = decoder_get(k);
    if(k == DEC_APRS) declog_attach(k);   // keep the frames heard in FM
    else              declog_begin(k);

    // 50 ms halves of a circular double buffer
    streamHalf = dec->rate / 20;
    streamBuf  = (stream_sample_t *) dec_alloc(2 * streamHalf * sizeof(stream_sample_t));
    if((streamBuf == NULL) || (dec->start(dec->rate) == false))
    {
        dec_free(streamBuf);
        streamBuf = NULL;
        declog_noMemory();
        return;
    }
    running = true;

    basebandPath = audioPath_request(SOURCE_RTX, SINK_MCU, PRIO_RX);
    basebandId   = audioStream_start(basebandPath, streamBuf, 2 * streamHalf,
                                     dec->rate, STREAM_INPUT | BUF_CIRC_DOUBLE);
    if(basebandId < 0) declog_end();
}

void OpMode_Decoder::stopCapture()
{
    if(basebandId >= 0)
        audioStream_terminate(basebandId);
    if(basebandPath >= 0)
        audioPath_release(basebandPath);
    basebandId   = -1;
    basebandPath = -1;

    if(running && (dec != NULL))
        dec->stop();
    running = false;

    dec_free(streamBuf);
    streamBuf = NULL;
    declog_end();
}

/* Input level of a block, ADC counts: RMS and peak around the block mean,
 * mean (DC), and the share of samples at the converter rails. */
void OpMode_Decoder::measureLevel(const stream_sample_t *s, size_t n)
{
    if(n == 0) return;
    int32_t sum = 0;
    for(size_t i = 0; i < n; i++) sum += s[i];
    int32_t mean = sum / (int32_t) n;

    uint64_t sq = 0;
    int32_t pk = 0;
    uint32_t clip = 0;
    for(size_t i = 0; i < n; i++)
    {
        int32_t d = s[i] - mean;
        sq += (uint64_t) ((int64_t) d * d);
        if(d < 0) d = -d;
        if(d > pk) pk = d;
        if((s[i] <= 8) || (s[i] >= 4087)) clip++;
    }
    uint32_t ms = (uint32_t) (sq / n), r = 0;
    while((r + 1) * (r + 1) <= ms) r++;          // integer square root, small
    declog_level((uint16_t) r, (uint16_t) pk, (uint16_t) mean,
                 (uint8_t) ((clip * 100) / n));
#ifdef RD55_TRACE
    static uint8_t div = 0;
    if(++div >= 10)
    {
        div = 0;
        uint16_t v[6] = { (uint16_t) r, (uint16_t) pk, (uint16_t) mean,
                          (uint16_t) ((clip * 100) / n),
                          rd55_adc1(8), rd55_adc1(0) };
        rd55_trace('D', v, 6);
    }
#endif
}

void OpMode_Decoder::update(rtxStatus_t *const status, const bool newCfg)
{
    (void) newCfg;

    // Never transmit in this mode: force the flag so the UI shows it too
    status->txDisable = 1;

    // Decoder selection: (re)start the capture at that decoder's rate
    if(status->decoder != kind)
        startCapture(status->decoder);

    if(status->opStatus == RX)
    {
        // RF squelch indication only (the audio path is always open)
        rfSqlOpen = rtx_squelchCheck(status->sqlLevel, rfSqlOpen);

        // Monitor: the speaker stays on the receiver, the knob sets the level
        // (muted while the ISM scan sweeps, like a scanner)
        if((spkOpen == false) && !(scanOn && !dwelling))
        {
            spkPath = audioPath_request(SOURCE_RTX, SINK_SPK, PRIO_RX);
            if(spkPath > 0) spkOpen = true;
        }
    }
    else if((status->opStatus == OFF) && enterRx)
    {
        radio_disableRtx();
        radio_enableRx();
        status->opStatus = RX;
        enterRx = false;
    }

    // ISM: 433 MHz band scan, about 40 ms of steps per call (paces the loop)
    bool wantScan = (status->ismScan != 0) && (kind == DEC_ISM) &&
                    (status->opStatus == RX) && running;
    if(wantScan && !scanOn) scanStart();
    if(!wantScan && scanOn) scanStop(status);
    if(scanOn && !dwelling)
    {
        long long t0 = getTick();
        while(!dwelling && (getTick() - t0 < 40)) scanStep();
        if(!dwelling)
        {
            if(spkOpen)
            {
                audioPath_release(spkPath);
                spkOpen = false;
            }
            platform_ledOff(GREEN);
            return;
        }
    }
    if(scanOn && dwelling) dwellCheck();

    // LEDs: green when the RF squelch would be open, i.e. a carrier is there
    if(status->opStatus == RX)
    {
        if(rfSqlOpen) platform_ledOn(GREEN);
        else          platform_ledOff(GREEN);
    }
    platform_ledOff(RED);

    // Capture: inputStream_getData() blocks until half of the double buffer
    // (50 ms) has been filled by the ADC DMA, this paces the update loop.
    if(running && (basebandId >= 0) && (audioPath_getStatus(basebandPath) == PATH_OPEN))
    {
        dataBlock_t block = inputStream_getData(basebandId);
        if(block.data != NULL)
        {
            measureLevel(block.data, block.len);
            dec->feed(block.data, block.len);
            return;
        }
    }

    sleepFor(0u, 30u);
}
