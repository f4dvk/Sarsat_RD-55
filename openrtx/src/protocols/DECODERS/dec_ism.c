/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * dec_ism.c -- ISM 433 MHz plug-in. The FM discriminator hiss collapses
 * while an OOK carrier is on: the UVLink envelope detector (ookpulse.c)
 * turns that into pulse / gap durations. Here the packet is split into rows
 * at the long gaps between repeats, each row is sliced as PWM (long pulse =
 * 1, remotes) or PPM (long gap = 1, sensors), the repeats are voted bit by
 * bit (the detector flips a few bits per row), then a few common protocols
 * are recognised: EV1527 / PT2262 remotes, Nexus and Prologue sensors.
 * Anything else is shown as "PWM n bits" / "PPM n bits" with the hex code.
 *
 * Only valid frames are shown: the repeats must confirm the code (two rows
 * identical to the vote, or three rows or more with a clear majority on
 * every bit, then shown as corrected) and the protocol checks must pass
 * (EV1527 code not all 0 / all 1, Nexus constant and ranges, Prologue type
 * and ranges). Bursts of noise or interference are only counted in the
 * status line ("ok" / "rej").
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "protocols/DECODERS/decoder.h"
#include "protocols/DECODERS/declog.h"
#include "protocols/DECODERS/ookpulse.h"
#include "protocols/DECODERS/ismscan.h"

#define ISM_MAX_ROWS  16
#define ISM_MAX_BITS  96

typedef struct
{
    uint8_t bits[ISM_MAX_BITS];
    int     n;
}
row_t;

/* work buffers of the packet analysis, allocated with the mode only */
typedef struct
{
    uint16_t gaps[OOK_MAX_PULSES];
    uint16_t per[OOK_MAX_PULSES];
    row_t    rows[ISM_MAX_ROWS];
}
ism_work_t;

static ook_t      *ook  = NULL;
static ism_work_t *work = NULL;
static dec_dc_t    dc;
static uint32_t    blocks, packets, nOk, nRej;

/* Two-level clustering of a set of durations (1-D 2-means): centres lo / hi,
 * returns the threshold between them, or 0 if the set is one level only
 * (hi < 1.5 lo, or fewer than 4 values). */
static uint32_t splitLevel(const uint16_t *v, int n, uint32_t *lo, uint32_t *hi)
{
    uint32_t mn = 0xFFFF, mx = 0;
    for(int i = 0; i < n; i++)
    {
        if(v[i] < mn) mn = v[i];
        if(v[i] > mx) mx = v[i];
    }
    *lo = mn; *hi = mx;
    if((n < 4) || (mx == 0)) return 0;

    uint32_t c0 = mn, c1 = mx;
    for(int it = 0; it < 8; it++)
    {
        uint32_t thr = (c0 + c1) / 2, s0 = 0, s1 = 0, n0 = 0, n1 = 0;
        for(int i = 0; i < n; i++)
        {
            if(v[i] <= thr) { s0 += v[i]; n0++; }
            else            { s1 += v[i]; n1++; }
        }
        if((n0 == 0) || (n1 == 0)) return 0;
        c0 = s0 / n0; c1 = s1 / n1;
    }
    *lo = c0; *hi = c1;
    if(c1 * 2 < c0 * 3) return 0;
    return (c0 + c1) / 2;
}

/* value at the given fraction of the sorted set (insertion sort, n small) */
static uint32_t percentile(uint16_t *v, int n, int pct)
{
    for(int i = 1; i < n; i++)
    {
        uint16_t x = v[i]; int j = i - 1;
        while((j >= 0) && (v[j] > x)) { v[j + 1] = v[j]; j--; }
        v[j + 1] = x;
    }
    if(n == 0) return 0;
    int k = (n - 1) * pct / 100;
    return v[k];
}

static uint64_t bitsToU64(const uint8_t *b, int from, int n)
{
    uint64_t v = 0;
    for(int i = 0; i < n; i++) v = (v << 1) | (b[from + i] & 1);
    return v;
}

static void hexBits(const uint8_t *b, int n, char *out, size_t len)
{
    size_t k = 0;
    for(int i = 0; (i < n) && (k + 2 < len); i += 4)
    {
        int nb = (n - i >= 4) ? 4 : n - i;
        uint32_t v = (uint32_t) bitsToU64(b, i, nb) << (4 - nb);
        out[k++] = "0123456789ABCDEF"[v & 0xF];
    }
    out[k] = '\0';
}

/* CRC-8, MSB first, no reflection */
static uint8_t crc8(const uint8_t *d, int n, uint8_t poly, uint8_t init)
{
    uint8_t c = init;
    for(int i = 0; i < n; i++)
    {
        c ^= d[i];
        for(int k = 0; k < 8; k++)
            c = (uint8_t) ((c & 0x80) ? ((c << 1) ^ poly) : (c << 1));
    }
    return c;
}

/*
 * Rubicson family (Rubicson, TFA 30.3197, inFactory...): id(8) batt(1) 0(1)
 * ch(2) temp(12, signed, 0.1 C) [0xF nibble] crc(8), the CRC-8 0x31 / 0x6c
 * of rtl_433 over the id, flags, temperature and the 0xF nibble. The usual
 * sensor sends 36 bits with 1000 / 2000 us gaps; a 32-bit variant with
 * 2000 / 4000 us gaps that does not send the 0xF nibble but keeps it in its
 * CRC was received on air (2026-11-11, two frames 12.3 / 12.2 C, both CRCs
 * right). crcAt: first bit of the CRC.
 */
static bool rubicsonOk(const uint8_t *bits, int crcAt)
{
    uint8_t d[4] = { (uint8_t) bitsToU64(bits, 0, 8), (uint8_t) bitsToU64(bits, 8, 8),
                     (uint8_t) bitsToU64(bits, 16, 8), 0xF0 };
    return crc8(d, 4, 0x31, 0x6c) == (uint8_t) bitsToU64(bits, crcAt, 8);
}

static void onPacket(const ook_packet_t *pk, void *user)
{
    (void) user;
    if((pk->n < 8) || (work == NULL)) return;
    packets++;
#ifdef ISM_DEBUG
    printf("[ook] packet n=%d\n", pk->n);
    for(int i = 0; i < pk->n; i++) printf("%u %u%s", pk->pulse[i], pk->gap[i], ((i % 8) == 7) ? "\n" : " | ");
    printf("\n");
#endif

    /* row separators: gaps well above the long data gap (90th percentile:
     * separators are one per row, a few percent of the gaps) */
    uint16_t *gaps = work->gaps;
    int ng = 0;
    for(int i = 0; i < pk->n - 1; i++) gaps[ng++] = pk->gap[i];
    uint32_t p90 = percentile(gaps, ng, 90);
    uint32_t rowGap = (p90 * 3) / 2;
    if(rowGap < 1500) rowGap = 1500;

    ng = 0;
    for(int i = 0; i < pk->n - 1; i++)
        if(pk->gap[i] < rowGap) gaps[ng++] = pk->gap[i];

    /* PWM (pulse width carries the bit) when the pulses come in two widths
     * at least 2:1 apart (remotes: 1:3); PPM sensors keep a constant pulse,
     * the gap carries the bit. Gaps are not a reliable criterion: a pulse
     * missed by the detector merges two gaps into a long one. */
    uint32_t pLo, pHi, gLo, gHi;
    uint32_t pThr = splitLevel(pk->pulse, pk->n, &pLo, &pHi);
    uint32_t gThr = splitLevel(gaps, ng, &gLo, &gHi);
    uint32_t pR = pThr ? (pHi * 100) / (pLo ? pLo : 1) : 0;
    bool pwm = (pThr != 0) && (pR >= 200);
    bool ppm = !pwm && (gThr != 0);
    if(!pwm && !ppm)
    {
        nRej++;                       /* no PWM / PPM pattern: noise */
        return;
    }

    /* rows */
    row_t *rows = work->rows;
    int nr = 0;
    memset(&rows[0], 0, sizeof(row_t));

    /* PWM bit period: median of pulse + gap over the data gaps. A short pulse
     * missed by the envelope detector (the usual failure, a '0' of a remote)
     * leaves a span of several periods until the next pulse: the missing bits
     * are re-inserted as zeros. */
    uint32_t period = 0;
    if(pwm)
    {
        uint16_t *per = work->per;
        int np = 0;
        for(int i = 0; i < pk->n - 1; i++)
            if(pk->gap[i] < rowGap)
            {
                uint32_t t = (uint32_t) pk->pulse[i] + pk->gap[i];
                per[np++] = (uint16_t) ((t > 65535) ? 65535 : t);
            }
        period = percentile(per, np, 25);   /* spans of one period are the majority */
        if(period == 0) period = pLo + gHi;
        rowGap = period * 3;
    }

    for(int i = 0; (i < pk->n) && (nr < ISM_MAX_ROWS); i++)
    {
        bool sep  = (i == pk->n - 1) || (pk->gap[i] >= rowGap);
        row_t *r  = &rows[nr];
        if(pwm)
        {
            if(r->n < ISM_MAX_BITS) r->bits[r->n++] = (pk->pulse[i] > pThr) ? 1 : 0;
            if(!sep && (period > 0))
            {
                uint32_t span = (uint32_t) pk->pulse[i] + pk->gap[i];
                uint32_t m = (span + period / 2) / period;
                for(uint32_t k = 1; (k < m) && (r->n < ISM_MAX_BITS); k++)
                    r->bits[r->n++] = 0;
            }
        }
        else if(!sep)
        {
            if(r->n < ISM_MAX_BITS) r->bits[r->n++] = (pk->gap[i] > gThr) ? 1 : 0;
        }
        if(sep && (r->n > 0))
        {
            /* EV1527 / PT2262: the sync pulse ends the row, drop it */
            if(pwm && (r->n == 25)) r->n = 24;
            nr++;
            if(nr < ISM_MAX_ROWS) memset(&rows[nr], 0, sizeof(row_t));
        }
    }
    if(nr == 0) { nRej++; return; }

    /* row length: a known protocol length when some row has it (24 remotes,
     * 36 sensors), else the most common one; then a bit-by-bit vote */
    int bestLen = 0, bestCnt = 0;
    static const int known[] = {24, 36, 37, 32, 40, 42, 64};
    for(unsigned k = 0; (k < sizeof(known) / sizeof(known[0])) && (bestCnt == 0); k++)
        for(int j = 0; j < nr; j++)
            if(rows[j].n == known[k]) { bestLen = known[k]; bestCnt++; }
    if(bestCnt > 0)
    {
        bestCnt = 0;
        for(int j = 0; j < nr; j++) if(rows[j].n == bestLen) bestCnt++;
    }
    else
    {
        for(int i = 0; i < nr; i++)
        {
            int c = 0;
            for(int j = 0; j < nr; j++) if(rows[j].n == rows[i].n) c++;
            if((c > bestCnt) || ((c == bestCnt) && (rows[i].n > bestLen)))
            {
                bestCnt = c; bestLen = rows[i].n;
            }
        }
    }
    if(bestLen < 8) { nRej++; return; }   /* no stable row length */

    /* first vote, on the rows of the chosen length */
    uint8_t bits[ISM_MAX_BITS];
    for(int b = 0; b < bestLen; b++)
    {
        int ones = 0;
        for(int j = 0; j < nr; j++) if(rows[j].n == bestLen) ones += rows[j].bits[b];
        bits[b] = (ones * 2 > bestCnt) ? 1 : 0;
    }

    /* PPM: a row one bit short has usually lost its first bit (the pulse
     * right after the long sync gap is the one the detector misses, seen on
     * air): it joins the vote shifted by one bit when it matches the vote so
     * (one bit off at most), or as is when its last bit is the one missing.
     * shift: -1 left out, 0 full row, 1 lost its first bit, 2 its last bit */
    int8_t shift[ISM_MAX_ROWS];
    int used = 0;
    for(int j = 0; j < nr; j++)
    {
        shift[j] = (rows[j].n == bestLen) ? 0 : -1;
        if(ppm && (rows[j].n == bestLen - 1))
        {
            int mR = 0, mL = 0;
            for(int k = 0; k < rows[j].n; k++)
            {
                mR += (rows[j].bits[k] != bits[k + 1]);
                mL += (rows[j].bits[k] != bits[k]);
            }
            if((mR <= 1) && (mR <= mL)) shift[j] = 1;
            else if(mL <= 1)            shift[j] = 2;
        }
        if(shift[j] >= 0) used++;
    }

    /* final vote over all the rows kept */
    int disagree = 0, weak = 0;
    for(int b = 0; b < bestLen; b++)
    {
        int ones = 0, cnt = 0;
        for(int j = 0; j < nr; j++)
        {
            int k = (shift[j] == 1) ? b - 1 : b;
            if((shift[j] < 0) || (k < 0) || (k >= rows[j].n)) continue;
            ones += rows[j].bits[k];
            cnt++;
        }
        if(cnt == 0) continue;
        bits[b] = (ones * 2 > cnt) ? 1 : 0;
        if((ones != 0) && (ones != cnt)) disagree++;
        int maj = (ones > cnt - ones) ? ones : cnt - ones;
        if(maj * 3 < cnt * 2) weak++;           /* majority under 2/3 */
    }

    /* confirmation by the repeats: two rows identical to the vote (over the
     * bits they carry), or three rows or more with a 2/3 majority on every
     * bit (then "corrected") */
    int same = 0;
    for(int j = 0; j < nr; j++)
    {
        if(shift[j] < 0) continue;
        int off = (shift[j] == 1) ? 1 : 0;
        if(memcmp(rows[j].bits, bits + off, (size_t) rows[j].n) == 0) same++;
    }
    bestCnt = used;

    /* Rubicson 32-bit variant: a 31-bit vote lost its first bit in every
     * row, the CRC tells which it was */
    if(ppm && (bestLen == 31))
    {
        uint8_t cand[32];
        for(int p0 = 0; p0 < 2; p0++)
        {
            cand[0] = (uint8_t) p0;
            memcpy(cand + 1, bits, 31);
            if(rubicsonOk(cand, 24))
            {
                memcpy(bits, cand, 32);
                bestLen = 32;
                break;
            }
        }
    }
    bool rubi32 = ppm && (bestLen == 32) && rubicsonOk(bits, 24);
    bool rubi36 = ppm && ((bestLen == 36) || (bestLen == 37)) &&
                  (bitsToU64(bits, 24, 4) == 0xF) && rubicsonOk(bits, 28);

    /* a right CRC on the voted bits confirms two rows that differ */
    bool confirmed = (same >= 2) || ((bestCnt >= 3) && (weak == 0)) ||
                     ((rubi32 || rubi36) && (bestCnt >= 2));
    int ones = 0;
    for(int b = 0; b < bestLen; b++) ones += bits[b];
    bool flat = (ones == 0) || (ones == bestLen);     /* all 0 / all 1: not a code */
#ifdef ISM_DEBUG
    printf("[vote] rows %d len %d cnt %d same %d weak %d disagree %d flat %d\n",
           nr, bestLen, bestCnt, same, weak, disagree, flat);
    for(int j = 0; j < nr; j++)
    {
        printf("  row %2d n %2d ", j, rows[j].n);
        for(int b = 0; b < rows[j].n; b++) putchar('0' + rows[j].bits[b]);
        putchar('\n');
    }
#endif
    if(!confirmed || flat || (bestLen < 12)) { nRej++; return; }

    char hex[ISM_MAX_BITS / 4 + 2];
    hexBits(bits, bestLen, hex, sizeof(hex));
    bool unknown = false;

    declog_entry_t e;
    declog_init(&e, dec_hash(bits, (size_t) bestLen, 0));

    /* Rubicson family, 32-bit variant or 36-bit */
    if(rubi32 || rubi36)
    {
        int16_t t12 = (int16_t) bitsToU64(bits, 12, 12);
        if(t12 & 0x800) t12 = (int16_t) (t12 - 0x1000);
        int t = t12;
        declog_add(&e, DL_TITLE, "Rubicson id %02lX ch%lu", (unsigned long) bitsToU64(bits, 0, 8),
                   (unsigned long) (bitsToU64(bits, 10, 2) + 1));
        declog_add(&e, DL_INFO, "%s%d.%dC  batt %s", (t < 0) ? "-" : "", abs(t) / 10, abs(t) % 10,
                   bits[8] ? "OK" : "LOW");
    }
    /* EV1527 / PT2262: 24 PWM bits, 20-bit address + 4 data bits */
    else if(pwm && ((bestLen == 24) || (bestLen == 25)))
    {
        uint32_t code = (uint32_t) bitsToU64(bits, 0, 24);
        declog_add(&e, DL_TITLE, "EV1527 %05lX", (unsigned long) (code >> 4));
        declog_add(&e, DL_INFO, "button %lX  code %06lX", (unsigned long) (code & 0xF),
                   (unsigned long) code);
        /* PT2262 tri-state view: 00 = 0, 11 = 1, 01 = F */
        char tri[13];
        bool isTri = true;
        for(int i = 0; i < 12; i++)
        {
            uint8_t a = bits[2 * i], b = bits[2 * i + 1];
            tri[i] = (a == 0 && b == 0) ? '0' : (a == 1 && b == 1) ? '1' : (a == 0 && b == 1) ? 'F' : '?';
            if(tri[i] == '?') isTri = false;
        }
        tri[12] = '\0';
        if(isTri) declog_add(&e, DL_DIM, "PT2262 %s", tri);
    }
    /* 36-bit PPM sensors (Prologue rows may carry a 37th bit, as in rtl_433) */
    else if(ppm && ((bestLen == 36) || (bestLen == 37)))
    {
        uint32_t id   = (uint32_t) bitsToU64(bits, 0, 8);
        int16_t  t12  = (int16_t) bitsToU64(bits, 12, 12);
        if(t12 & 0x800) t12 = (int16_t) (t12 - 0x1000);
        uint32_t cst  = (uint32_t) bitsToU64(bits, 24, 4);
        uint32_t hum  = (uint32_t) bitsToU64(bits, 28, 8);
        int      t    = t12;
        bool nexus = (cst == 0xF) && (hum <= 100) && (t > -500) && (t < 700);
        if(nexus)
        {
            declog_add(&e, DL_TITLE, "Nexus id %02lX ch%lu", (unsigned long) id,
                       (unsigned long) (bitsToU64(bits, 10, 2) + 1));
            declog_add(&e, DL_INFO, "%s%d.%dC  %lu%%  batt %s", (t < 0) ? "-" : "",
                       abs(t) / 10, abs(t) % 10, (unsigned long) hum, bits[8] ? "OK" : "LOW");
        }
        else
        {
            /* Prologue: type(4) id(8) batt(1) button(1) ch(2) temp(12) hum(8) */
            uint32_t type = (uint32_t) bitsToU64(bits, 0, 4);
            int16_t  pt   = (int16_t) bitsToU64(bits, 16, 12);
            if(pt & 0x800) pt = (int16_t) (pt - 0x1000);
            uint32_t ph   = (uint32_t) bitsToU64(bits, 28, 8);
            int      tt   = pt;
            if(((type == 0x5) || (type == 0x9)) && (tt > -500) && (tt < 700))
            {
                declog_add(&e, DL_TITLE, "Prologue id %02lX ch%lu",
                           (unsigned long) bitsToU64(bits, 4, 8),
                           (unsigned long) (bitsToU64(bits, 14, 2) + 1));
                if(ph <= 100)
                    declog_add(&e, DL_INFO, "%s%d.%dC  %lu%%", (tt < 0) ? "-" : "",
                               abs(tt) / 10, abs(tt) % 10, (unsigned long) ph);
                else
                    declog_add(&e, DL_INFO, "%s%d.%dC", (tt < 0) ? "-" : "",
                               abs(tt) / 10, abs(tt) % 10);
            }
            else
                declog_add(&e, DL_TITLE, "PPM 36 bits");
        }
    }
    else
    {
        declog_add(&e, DL_TITLE, "%s %d bits", pwm ? "PWM" : "PPM", bestLen);
        unknown = true;
    }

    declog_add(&e, DL_POS, "%s", hex);
    if(pwm)
        declog_add(&e, DL_DIM, "pulse %lu/%luus x%d", (unsigned long) pLo,
                   (unsigned long) pHi, bestCnt);
    else
        declog_add(&e, DL_DIM, "gap %lu/%luus x%d", (unsigned long) gLo,
                   (unsigned long) gHi, bestCnt);
    if(disagree)
        declog_add(&e, DL_WARN, "%d bit(s) corrected", disagree);

    /* band scan: the channel where the frame was found */
    uint32_t f = ismscan_dwellFreq();
    if(f != 0)
        declog_add(&e, DL_DIM, "%lu.%03lu MHz", (unsigned long) (f / 1000000u),
                   (unsigned long) ((f % 1000000u) / 1000u));
    ismscan_validFrame();

    /* unknown protocol: what is needed to identify it, on the detail view
     * (MENU): pulse width and row separator, length of every row (a row
     * split in two shows here), the voted bits */
    if(unknown)
    {
        uint16_t *tmp = work->per;
        for(int i = 0; i < pk->n; i++) tmp[i] = pk->pulse[i];
        uint32_t pMed = percentile(tmp, pk->n, 50);
        int ns = 0;
        for(int i = 0; i < pk->n - 1; i++)
            if(pk->gap[i] >= rowGap) tmp[ns++] = pk->gap[i];
        uint32_t sMed = ns ? percentile(tmp, ns, 50) : 0;
        declog_add(&e, DL_DIM, "pulse %luus sync %luus", (unsigned long) pMed,
                   (unsigned long) sMed);

        char rl[DECLOG_CHARS];
        int k = snprintf(rl, sizeof(rl), "rows");
        for(int j = 0; (j < nr) && (k < (int) sizeof(rl) - 4); j++)
            k += snprintf(rl + k, sizeof(rl) - (size_t) k, " %d", rows[j].n);
        declog_add(&e, DL_DIM, "%s", rl);

        for(int from = 0; from < bestLen; from += 20)      /* 20 fit a line */
        {
            char bl[DECLOG_CHARS];
            int nb = (bestLen - from > 20) ? 20 : bestLen - from;
            for(int b = 0; b < nb; b++) bl[b] = (char) ('0' + bits[from + b]);
            bl[nb] = '\0';
            declog_add(&e, DL_DIM, "%s", bl);
        }
    }

    nOk++;
    declog_push(&e);
}

static bool start(uint32_t rate)
{
    ook  = (ook_t *) malloc(sizeof(ook_t));
    work = (ism_work_t *) malloc(sizeof(ism_work_t));
    if((ook == NULL) || (work == NULL))
    {
        free(ook);  ook  = NULL;
        free(work); work = NULL;
        return false;
    }
    ook_init(ook, (float) rate, onPacket, NULL);
    memset(&dc, 0, sizeof(dc));
    blocks = packets = nOk = nRej = 0;
    declog_status("listening OOK");
    return true;
}

static void feed(const int16_t *adc, size_t n)
{
    if(ook == NULL) return;
    for(size_t i = 0; i < n; i++)
        ook_sample(ook, (float) dec_sample(&dc, adc[i]));

    if((++blocks % 10) == 0)
    {
        char s[48];
        snprintf(s, sizeof(s), "%s %lu ok %lu rej", ook_carrier(ook) ? "CARRIER" : "listen",
                 (unsigned long) nOk, (unsigned long) nRej);
        declog_status(s);
    }
}

static void stop(void)
{
    if(ook != NULL) ook_flush(ook);
    free(ook);  ook  = NULL;
    free(work); work = NULL;
}

const decoder_t dec_ism = { "ISM", 32000, start, feed, stop };
