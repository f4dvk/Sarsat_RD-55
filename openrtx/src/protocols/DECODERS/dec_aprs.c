/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * dec_aprs.c -- APRS plug-in: AFSK 1200 Bd demodulator and AX.25 / APRS
 * parser of the Sarsat_UV-K1-5_RP2040 project (aprs_rx.c, aprs_parse.c).
 * One card per station (key = source callsign), updated on every packet.
 *
 * Two demodulators run side by side, like the multi-decoder TNCs (Dire
 * Wolf): one on the audio as received, one with the tone twist corrected,
 * and a frame heard by both is shown once. The twist depends on the chain:
 * in the background APRS of the FM listening the AT1846S de-emphasis is on
 * (2200 Hz ~5 dB under 1200 Hz), the second path pre-emphasises it back
 * flat; in the APRS mode the chip runs flat, the second path de-emphasises
 * for the transmitters that pre-emphasise their AFSK.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "protocols/DECODERS/decoder.h"
#include "protocols/DECODERS/declog.h"
#include "protocols/DECODERS/aprs_rx.h"
#include "protocols/DECODERS/aprs_parse.h"
#include "interfaces/delays.h"

static aprs_rx_t *rx  = NULL;      /* audio as received   */
static aprs_rx_t *rx2 = NULL;      /* twist corrected     */
static uint32_t   blocks, nPkt;
static int32_t    dcQ8, prev, deem;  /* second path filters */
static int32_t    agcDcQ8, agcEnvQ4; /* background AGC     */
static uint32_t   lastHash, lastTick;
static bool       openSql = false;    /* decoder always on, see dec_aprs_setOpen */
static bool       flatRx  = false;    /* flat RX audio, see dec_aprs_setFlat     */

/*
 * Background APRS during FM listening (OpMode_FM): the audio level follows
 * the RX gain and the channel de-emphasis, often under the energy gate of
 * the demodulator, so it runs in its open-squelch mode (always decoding,
 * idle hiss tracked) like the UV-K5 v6 with SQL 0.
 */
void dec_aprs_setOpen(bool open)
{
    openSql = open;
    if(rx != NULL) aprs_rx_set_sql_open(rx, open);
}

static const char *kindName(uint8_t k)
{
    switch(k)
    {
        case APRS_KIND_POSITION:  return "POS";
        case APRS_KIND_OBJECT:    return "OBJ";
        case APRS_KIND_STATUS:    return "STATUS";
        case APRS_KIND_MESSAGE:   return "MSG";
        case APRS_KIND_TELEMETRY: return "TLM";
        default:                  return "";
    }
}

static void onPacket(const uint8_t *ax25, int len, bool fixed, void *user)
{
    (void) user;
    /* the same frame from the other demodulator: already shown */
    uint32_t h = dec_hash(ax25, (size_t) len, 0x5A5A);
    uint32_t now = (uint32_t) getTick();
    if((h == lastHash) && ((now - lastTick) < 2000)) return;
    lastHash = h;
    lastTick = now;
    nPkt++;

    aprs_info_t in;
    memset(&in, 0, sizeof(in));
    bool ok = aprs_parse(ax25, len, &in);

    declog_entry_t e;
    declog_init(&e, dec_hash(in.src, strlen(in.src), 0));

    if(!ok || (in.src[0] == '\0'))
    {
        declog_init(&e, 0);
        declog_add(&e, DL_TITLE, "AX.25 %d bytes", len);
        declog_add(&e, DL_DIM, "not an APRS frame");
        declog_push(&e);
        return;
    }

    declog_add(&e, DL_TITLE, "%-10s %s", in.src, kindName(in.kind));
    e.symTable = in.sym_table;      /* station symbol, drawn by the UI */
    e.symCode  = in.sym_code;
    e.sub      = (uint8_t) in.kind;

    char via[12] = "";
    if(ax25_via_str(ax25, len, via, sizeof(via)) > 0)
        declog_add(&e, DL_DIM, "via %s%s", via, fixed ? "  (fix)" : "");
    else
        declog_add(&e, DL_DIM, "direct%s", fixed ? "  (fix)" : "");

    if(in.is_adrasec)
        declog_add(&e, DL_WARN, "ADRASEC position request");

    if(in.name[0] != '\0')
        declog_add(&e, DL_INFO, "%s %s", (in.kind == APRS_KIND_MESSAGE) ? "to" : "name",
                   in.name);

    if(in.has_pos)
    {
        char la[16], lo[16];
        declog_fmtDeg(la, sizeof(la), in.lat_e5);
        declog_fmtDeg(lo, sizeof(lo), in.lon_e5);
        declog_add(&e, DL_POS, "%s %s", la, lo);
    }
    if(in.has_course || in.has_alt)
    {
        char a[24] = "", c[24] = "";
        if(in.has_course) snprintf(c, sizeof(c), "%03d %dkm/h ", in.course_deg, in.speed_kmh);
        if(in.has_alt)    snprintf(a, sizeof(a), "alt %ldm", (long) in.alt_m);
        declog_add(&e, DL_INFO, "%s%s", c, a);
    }
    if(in.text[0] != '\0')
        declog_addWrapped(&e, DL_TEXT, in.text);

    declog_push(&e);
}

void dec_aprs_setFlat(bool flat)
{
    flatRx = flat;
}

void dec_aprs_stats(bool *run, bool *busy, uint32_t *pkt, uint32_t *bad)
{
    aprs_rx_t *a = rx, *b = rx2;
    *run  = (a != NULL);
    *busy = (a != NULL) && (aprs_rx_carrier(a) || ((b != NULL) && aprs_rx_carrier(b)));
    *pkt  = nPkt;
    /* only frames whose AX.25 UI header is sane: hiss alone makes bad CRCs */
    uint32_t ba = (a != NULL) ? a->n_fcs_bad_ui : 0, bb = (b != NULL) ? b->n_fcs_bad_ui : 0;
    *bad  = (ba > bb) ? ba : bb;
}

static bool start(uint32_t rate)
{
    rx  = (aprs_rx_t *) malloc(sizeof(aprs_rx_t));
    rx2 = (aprs_rx_t *) malloc(sizeof(aprs_rx_t));
    if(rx == NULL)
    {
        free(rx2);
        rx2 = NULL;
        return false;
    }
    aprs_rx_init(rx, (int) rate, onPacket, NULL);
    aprs_rx_set_sql_open(rx, openSql);
    if(rx2 != NULL)                 /* the second path is optional */
    {
        aprs_rx_init(rx2, (int) rate, onPacket, NULL);
        aprs_rx_set_sql_open(rx2, openSql);
    }
    blocks = nPkt = 0;
    dcQ8 = 2048 << 8; prev = 0; deem = 0;
    agcDcQ8 = 2048 << 8; agcEnvQ4 = 50 << 4;
    lastHash = 0; lastTick = 0;
    declog_status("listening 1200 Bd");
    return true;
}

/*
 * Background APRS (FM listening): the audio of the ADC tap follows the
 * operator's Gain RX and the de-emphasis, measured on air at rms 43 / peak
 * ~960 ADC counts on an S9 packet (2026-11-11): AFSK of ~60 counts with
 * impulses 20 times larger, below what the demodulator needs, while the
 * APRS mode (own gain, flat profile) decoded the same packets. Here the
 * impulses are clipped at 6 x the mean level and the audio brought to a
 * mean of ~400 counts (gain 1 to 32, ~40 ms), whatever Gain RX.
 */
static uint16_t agc(uint16_t s)
{
    int32_t x = (int32_t) s;
    agcDcQ8 += ((x << 8) - agcDcQ8) >> 11;                 /* DC, ~150 ms */
    int32_t a   = x - (agcDcQ8 >> 8);
    int32_t env = agcEnvQ4 >> 4;
    if(env < 3) env = 3;
    int32_t lim = env * 6;
    if(a >  lim) a =  lim;
    if(a < -lim) a = -lim;
    int32_t m = (a < 0) ? -a : a;
    agcEnvQ4 += ((m << 4) - agcEnvQ4) >> 9;                /* mean |x|, ~40 ms */
    int32_t g = (400 << 8) / env;
    if(g < (1 << 8))  g = 1 << 8;
    if(g > (32 << 8)) g = 32 << 8;
    int32_t y = 2048 + ((a * g) >> 8);
    if(y < 0) y = 0;
    if(y > 4095) y = 4095;
    return (uint16_t) y;
}

/* Twist correction at 13.2 kHz, on the ADC counts (12 bit, DC ~2048):
 * pre-emphasis y = x - 0.9 x[-1] (+4.9 dB at 2200 Hz over 1200 Hz, the
 * inverse of the 750 us de-emphasis), or de-emphasis, one pole at ~500 Hz
 * (-4.6 dB), each scaled back to about the input level. */
static uint16_t twist(uint16_t s)
{
    int32_t x = (int32_t) s;
    dcQ8 += ((x << 8) - dcQ8) >> 10;
    int32_t a = x - (dcQ8 >> 8);
    int32_t y;
    if(openSql && !flatRx)
    {
        y = a - (prev * 230) / 256;
        y = (y * 3) / 2;
    }
    else
    {
        deem += ((a - deem) * 54) >> 8;
        y = deem * 3;
    }
    prev = a;
    y += 2048;
    if(y < 0) y = 0;
    if(y > 4095) y = 4095;
    return (uint16_t) y;
}

static void feed(const int16_t *adc, size_t n)
{
    if(rx == NULL) return;
    for(size_t i = 0; i < n; i++)
    {
        uint16_t s = (uint16_t) (adc[i] & 0x0FFF);
        if(openSql) s = agc(s);
        aprs_rx_sample(rx, s);
        if(rx2 != NULL) aprs_rx_sample(rx2, twist(s));
    }

    if((++blocks % 10) == 0)
    {
        bool car = aprs_rx_carrier(rx) || ((rx2 != NULL) && aprs_rx_carrier(rx2));
        uint32_t bad = rx->n_fcs_bad;
        char s[48];
        snprintf(s, sizeof(s), "%s  %lu pkt  %lu bad", car ? "CARRIER" : "listen",
                 (unsigned long) nPkt, (unsigned long) bad);
        declog_status(s);
    }
}

static void stop(void)
{
    free(rx);
    free(rx2);
    rx  = NULL;
    rx2 = NULL;
}

const decoder_t dec_aprs = { "APRS", APRS_RX_SAMPLE_RATE_HZ, start, feed, stop };
