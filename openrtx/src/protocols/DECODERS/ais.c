/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ais.c -- AIS receiver (GMSK 9600 bit/s, NRZI, HDLC, CRC-16). See ais.h.
 *
 * Ported and adapted from the AIS RX overlay app of the F4HWN firmware
 * (App/apps/aisrx/aisrx_app.c, https://github.com/armel/uv-k1-k5v3-firmware-custom),
 * whose notice follows:
 *
 *     Copyright 2026 Armel F4HWN
 *     https://github.com/armel
 *
 *     Licensed under the Apache License, Version 2.0 (the "License");
 *     you may not use this file except in compliance with the License.
 *     You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 *     Unless required by applicable law or agreed to in writing, software
 *     distributed under the License is distributed on an "AS IS" BASIS,
 *     WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *     See the License for the specific language governing permissions and
 *     limitations under the License.
 *
 * What was ported: the lane (hysteresis slicer at a fraction of the peak
 * with its own transition DPLL), the equaliser with taps half a bit apart
 * (7, -3, -3), the peak tracker, the start condition (12 training bits and
 * the flag), the MSB-first field reader and the message field offsets.
 *
 * What differs: any sample rate from 3 to 8 samples per bit instead of
 * four (the half-bit taps are interpolated when the bit is an odd number of
 * samples, as at 48 kS/s = 5 samples per bit), five lanes on three filters
 * instead of two on one (a boxcar sign slicer for a flat audio path, the
 * equaliser with and without smoothing), de-stuffing on the fly instead of
 * a raw bit buffer, a bad-frame counter per burst, and the message parser
 * (fields in a structure, messages 21 and 24 part B).
 */
#include "protocols/DECODERS/ais.h"
#include <string.h>

/* ---- tuning (host bench: tests/decoders/test_ais.c, "sweep" mode) -------- */

/* DC tracker: 2^-10 per sample, 21 ms at 48 kS/s. A transmitter off
 * frequency shifts the whole burst: the sign slicer of the boxcar lane
 * stands about a third of the deviation, the equaliser lanes much more
 * (they work on the edges). Faster trackers follow the data and measured
 * worse (2^-8: -2 % of the bench bursts, 2^-7: -6 %). */
#ifndef AIS_DC_SHIFT
#define AIS_DC_SHIFT      10
#endif

/* Peak of |filter output|: attack 1/4, decay 2^-7 per sample (2.7 ms). The
 * decay has to bring the tracker down from the hiss that precedes a burst
 * within the ramp-up and the first training bits; 2^-6 lost 2 % and 2^-5
 * 7 % of the bench bursts, 2^-8 was not tried. */
#ifndef AIS_PEAK_DECAY
#define AIS_PEAK_DECAY    7
#endif

/* Bit PLL: a level change pulls the phase a quarter of the way to the value
 * it should have there; follows +/-2 % of clock error. 1/2 and 1/8 both
 * measured worse (-7 %, -4 % of the bench bursts). */
#ifndef AIS_PLL_GAIN
#define AIS_PLL_GAIN      2
#endif

/* The lanes. filter: 0 boxcar, 1 smoothed equaliser, 2 equaliser.
 * num: the level flips beyond +/- num/8 of the peak of that filter and
 * holds in between, whatever the droop of an audio high-pass (0: plain sign
 * slicer). center: bit-clock phase wanted at a level change, in 1/65536 bit
 * (half a bit to the sampling instant + half a sample of detection delay +
 * the delay of the threshold; 44000..48000 measured alike).
 *
 * Each lane alone, on the bench: the boxcar sign slicer is the best on a
 * flat audio path (several dB of noise better than the others) and decodes
 * next to nothing
 * through an audio high-pass of 300 Hz or more; the smoothed equaliser
 * lanes are the best from 5 kHz of audio bandwidth up; the plain equaliser
 * lanes are the best around 3.3..4 kHz. */
#ifndef AIS_LANE_CFG
#define AIS_LANE_CFG  { {0, 0, 46000}, {1, 3, 46000}, {1, 4, 46000}, \
                        {2, 2, 46000}, {2, 1, 46000} }
#endif
static const struct { uint8_t filter, num; uint16_t center; }
    LANE[AIS_LANES] = AIS_LANE_CFG;

#define AIS_CRC_GOOD      0xF0B8u       /* CRC-16/X-25 residue                */
#define AIS_MIN_FRAME     5u            /* bytes, CRC included                */

/* ----------------------------------------------------------------- CRC ---- */
bool ais_crc_ok(const uint8_t *p, unsigned n)
{
    uint16_t crc = 0xFFFFu;
    while(n--)
    {
        crc ^= *p++;
        for(unsigned i = 0; i < 8u; i++)
            crc = (uint16_t)((crc >> 1) ^ ((crc & 1u) ? 0x8408u : 0u));
    }
    return crc == AIS_CRC_GOOD;
}

/* -------------------------------------------------------------- parser ---- */
/* The HDLC receiver shifts bits in LSB first, which rebuilds the message
 * bytes; AIS sends each byte LSB first but numbers its fields from the MSB
 * of byte zero (ITU-R M.1371), so fields are read MSB first. */
static uint32_t get_bits(const uint8_t *p, unsigned start, unsigned width)
{
    uint32_t v = 0;
    while(width--)
    {
        v = (v << 1) | ((p[start >> 3] >> (7u - (start & 7u))) & 1u);
        start++;
    }
    return v;
}

static int32_t get_signed(const uint8_t *p, unsigned start, unsigned width)
{
    uint32_t v = get_bits(p, start, width);
    uint32_t sign = 1u << (width - 1u);
    return (int32_t)((v ^ sign) - sign);
}

/* n six-bit characters; '@' ends the text, trailing spaces are cut */
static void get_text(const uint8_t *p, char *out, unsigned start, unsigned n)
{
    char *o = out;
    while(n--)
    {
        unsigned c = get_bits(p, start, 6u);
        start += 6u;
        if(c == 0u) break;                       /* '@': no more characters */
        *o++ = (char)(c < 32u ? c + 64u : c);
    }
    while((o > out) && (o[-1] == ' ')) o--;
    *o = '\0';
}

/* AIS positions are in 1/10000 minute (600000 per degree); longitude 181
 * and latitude 91 degrees mean "not available". */
static void get_pos(const uint8_t *p, ais_msg_t *m, unsigned lon_at)
{
    int32_t lon = get_signed(p, lon_at, 28);
    int32_t lat = get_signed(p, lon_at + 28u, 27);
    if((lat < -90 * 600000) || (lat > 90 * 600000) ||
       (lon < -180 * 600000) || (lon > 180 * 600000)) return;
    /* /6 rounded to nearest, symmetric around zero */
    m->lat_e5 = (lat >= 0) ? (lat + 3) / 6 : -((-lat + 3) / 6);
    m->lon_e5 = (lon >= 0) ? (lon + 3) / 6 : -((-lon + 3) / 6);
    m->flags |= AIS_F_POS;
}

bool ais_parse(const uint8_t *p, unsigned bytes, ais_msg_t *m)
{
    memset(m, 0, sizeof(*m));
    if(bytes < 5u) return false;

    unsigned type = get_bits(p, 0, 6);
    m->type       = (uint8_t) type;
    m->repeat     = (uint8_t) get_bits(p, 6, 2);
    m->mmsi       = get_bits(p, 8, 30);
    m->sog        = AIS_SOG_NA;
    m->cog        = AIS_COG_NA;
    m->heading    = AIS_HDG_NA;
    m->nav_status = AIS_NAV_NA;
    m->raw        = p;
    m->raw_len    = (uint16_t) bytes;

    switch(type)
    {
        case 1: case 2: case 3:                 /* class A position, 168 bits */
            if(bytes != 21u) return false;
            m->nav_status = (uint8_t) get_bits(p, 38, 4);
            m->sog        = (uint16_t) get_bits(p, 50, 10);
            get_pos(p, m, 61);
            m->cog        = (uint16_t) get_bits(p, 116, 12);
            m->heading    = (uint16_t) get_bits(p, 128, 9);
            m->flags     |= AIS_F_NAV | AIS_F_STATUS;
            return true;

        case 5:                                 /* static and voyage, 424     */
            if(bytes != 53u) return false;
            m->imo = get_bits(p, 40, 30);
            get_text(p, m->callsign, 70, 7);
            get_text(p, m->name, 112, 20);
            m->ship_type = (uint8_t) get_bits(p, 232, 8);
            get_text(p, m->dest, 302, 20);
            m->flags |= AIS_F_IMO | AIS_F_CALL | AIS_F_NAME | AIS_F_TYPE |
                        AIS_F_DEST;
            return true;

        case 18: case 19:                       /* class B position, 168/312  */
            /* the class A fields 4 bits earlier: 8 reserved bits replace
             * the status (4) and the rate of turn (8) */
            if(bytes != ((type == 18u) ? 21u : 39u)) return false;
            m->sog     = (uint16_t) get_bits(p, 46, 10);
            get_pos(p, m, 57);
            m->cog     = (uint16_t) get_bits(p, 112, 12);
            m->heading = (uint16_t) get_bits(p, 124, 9);
            m->flags  |= AIS_F_NAV;
            if(type == 19u)
            {
                get_text(p, m->name, 143, 20);
                m->ship_type = (uint8_t) get_bits(p, 263, 8);
                m->flags |= AIS_F_NAME | AIS_F_TYPE;
            }
            return true;

        case 21:                                /* aid to navigation, 272-360 */
            if((bytes < 34u) || (bytes > 45u)) return false;
            m->ship_type = (uint8_t) get_bits(p, 38, 5);       /* aid type */
            get_text(p, m->name, 43, 20);
            get_pos(p, m, 164);
            m->flags |= AIS_F_NAME | AIS_F_TYPE;
            return true;

        case 24:                                /* class B static             */
            /* part A is 160 bits in M.1371, but many class B units pad it
             * to 168; part B is 168 */
            if((bytes != 20u) && (bytes != 21u)) return false;
            m->part = (uint8_t) get_bits(p, 38, 2);
            if(m->part == 0u)
            {
                get_text(p, m->name, 40, 20);
                m->flags |= AIS_F_NAME;
                return true;
            }
            if((m->part != 1u) || (bytes != 21u)) return false;
            m->ship_type = (uint8_t) get_bits(p, 40, 8);
            get_text(p, m->callsign, 90, 7);
            m->flags |= AIS_F_TYPE | AIS_F_CALL;
            return true;

        default:
            return false;
    }
}

const char *ais_nav_text(uint8_t st)
{
    static const char *const T[16] =
    {
        "Underway", "Anchored", "Not cmd", "Restrict", "Draught", "Moored",
        "Aground", "Fishing", "Sailing", "Rsvd 9", "Rsvd 10", "Towing",
        "Pushing", "Rsvd 13", "AIS-SART", ""
    };
    return T[st & 15u];
}

/* ---------------------------------------------------------------- HDLC ---- */
static void frame_end(ais_t *a, ais_lane_t *l, unsigned bits)
{
    unsigned n = bits >> 3;
    if(((bits & 7u) == 0u) && (n >= AIS_MIN_FRAME) && ais_crc_ok(l->buf, n))
    {
        ais_msg_t m;
        a->n_ok++;
        a->bad_timer = 0;
        /* the first lane with a valid frame ends the burst for all */
        for(unsigned i = 0; i < AIS_LANES; i++) a->lane[i].collecting = 0;
        if(ais_parse(l->buf, n - 2u, &m))
        {
            a->n_msg++;
            if(a->cb) a->cb(&m, a->user);
        }
        return;
    }
    /* Broken here; another lane may still get it right (they run a few
     * samples apart, and this one may have seen a false flag inside the
     * frame): see the end of ais_sample(). */
    if(a->bad_timer == 0u) a->bad_timer = (uint16_t)(2u * (a->d_lo + a->d_hi));
}

static void lane_bit(ais_t *a, ais_lane_t *l, unsigned b)
{
    l->hist = (l->hist >> 1) | ((uint32_t) b << 31);

    if(l->collecting)
    {
        bool store = false;
        if(b)
        {
            l->ones++;
            if(l->ones <= 5u)      store = true;
            else if(l->ones > 6u)  l->collecting = 0;    /* abort */
        }
        else
        {
            store   = (l->ones < 5u);        /* 5: stuffed zero, 6: flag */
            l->ones = 0;
        }
        if(store)
        {
            if(l->nbits >= AIS_MAX_FRAME * 8u) l->collecting = 0;
            else
            {
                if((l->nbits & 7u) == 0u) l->buf[l->nbits >> 3] = 0;
                l->buf[l->nbits >> 3] |= (uint8_t)(b << (l->nbits & 7u));
                l->nbits++;
            }
        }
    }

    if((l->hist >> 24) != 0x7Eu) return;

    if(l->collecting)
    {
        /* buf holds the frame, then the zero and five ones of this flag */
        if(l->nbits > 6u)
        {
            l->collecting = 0;
            frame_end(a, l, l->nbits - 6u);
        }
        else
        {
            l->nbits = 0;                    /* flag after flag: start again */
            l->ones  = 0;
        }
    }
    else
    {
        /* Use the last 12 training bits: enough to reject noise while
         * tolerating the GMSK filter and initial NRZI phase settling. */
        uint32_t sync = l->hist & 0xFFFFF000u;
        if((sync == 0x7EAAA000u) || (sync == 0x7E555000u))
        {
            bool busy = false;
            for(unsigned i = 0; i < AIS_LANES; i++)
                busy = busy || (a->lane[i].collecting != 0);
            if(!busy) a->n_sync++;
            l->nbits = 0;
            l->ones  = 0;
            l->collecting = 1;
        }
    }
}

/* --------------------------------------------------------------- demod ---- */
bool ais_init(ais_t *a, uint32_t rate, ais_msg_cb cb, void *user)
{
    memset(a, 0, sizeof(*a));
    a->cb   = cb;
    a->user = user;
    if((rate < 3u * AIS_BAUD) || (rate > 8u * AIS_BAUD)) return false;

    uint32_t sps = (rate + AIS_BAUD / 2u) / AIS_BAUD;     /* samples per bit */
    a->d_lo = (uint8_t)(sps / 2u);
    a->d_hi = (uint8_t)((sps + 1u) / 2u);
    a->step = (uint32_t)(((uint64_t) AIS_BAUD << 16) / rate);
    return true;
}

bool ais_busy(const ais_t *a)
{
    for(unsigned i = 0; i < AIS_LANES; i++)
    {
        uint32_t top = a->lane[i].hist >> 24;
        if(a->lane[i].collecting || (top == 0xAAu) || (top == 0x55u))
            return true;
    }
    return false;
}

void ais_sample(ais_t *a, int32_t s)
{
    if(a->step == 0u) return;                  /* rate refused by ais_init */

    if(s >  (1 << 18)) s =  (1 << 18);
    if(s < -(1 << 18)) s = -(1 << 18);

    int32_t *x = a->x, *u = a->u;
    a->dc += ((s * 256) - a->dc) >> AIS_DC_SHIFT;
    for(unsigned i = AIS_DELAY - 1u; i > 0u; i--) { x[i] = x[i - 1u]; u[i] = u[i - 1u]; }
    x[0] = s - (a->dc >> 8);
    u[0] = x[0] + x[1] + x[2];

    /* Three filters, each with its own scale and peak:
     * 0  boxcar of 3 samples centred on x[c]: takes the noise above the
     *    signal out of a flat audio path;
     * 2  equaliser, taps half a bit apart (the mean of the two nearest
     *    samples when a bit is an odd number of samples): gain 1 at DC, 2.8
     *    at 2.4 kHz and 7 at 4.8 kHz, it restores the single-bit runs an
     *    audio low-pass flattens and turns the long runs an audio high-pass
     *    droops into edges;
     * 1  the same equaliser on the 3-sample sums u[]: less gain above the
     *    signal, for a wider audio path. */
    unsigned c = a->d_hi, lo = a->d_lo, hi = a->d_hi;
    int32_t y[AIS_FILTERS];
    y[0] = x[c - 1u] + x[c] + x[c + 1u];
    y[1] = 14 * u[c] - 3 * (u[c - lo] + u[c + lo] + u[c - hi] + u[c + hi]);
    y[2] = 14 * x[c] - 3 * (x[c - lo] + x[c + lo] + x[c - hi] + x[c + hi]);

    for(unsigned f = 0; f < AIS_FILTERS; f++)
    {
        int32_t m = (y[f] < 0 ? -y[f] : y[f]) << 4;
        if(m > a->peak[f]) a->peak[f] += (m - a->peak[f]) >> 2;
        else a->peak[f] -= (a->peak[f] + ((1 << AIS_PEAK_DECAY) - 1)) >> AIS_PEAK_DECAY;
    }

    for(unsigned i = 0; i < AIS_LANES; i++)
    {
        ais_lane_t *l = &a->lane[i];
        int32_t v  = y[LANE[i].filter];
        int32_t th = (a->peak[LANE[i].filter] >> 7) * LANE[i].num;
        uint8_t level = (v > th) ? 1u : ((v < -th) ? 0u : l->level);

        l->phase += (int32_t) a->step;
        if(level != l->level)
        {
            l->phase += ((int32_t) LANE[i].center - l->phase) >> AIS_PLL_GAIN;
            l->level  = level;
        }
        if(l->phase >= 65536)
        {
            l->phase -= 65536;
            /* NRZI: a level change is a zero */
            unsigned b = (level == l->sampled);
            l->sampled = level;
            lane_bit(a, l, b);
        }
    }

    /* a frame broke in some lane: the burst is bad once every lane has
     * given up, unless one of them delivers it in the meantime */
    if(a->bad_timer && (--a->bad_timer == 0u))
    {
        bool busy = false;
        for(unsigned i = 0; i < AIS_LANES; i++)
            busy = busy || (a->lane[i].collecting != 0);
        if(busy) a->bad_timer = 1;
        else     a->n_bad++;
    }
}
