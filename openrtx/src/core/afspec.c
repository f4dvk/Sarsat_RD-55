/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * afspec.c -- see afspec.h. 512-point FFT (Hann window, radix 2, float) on
 * the last 512 samples received, computed when the VFO screen asks for it
 * (~10 per second, UI thread), power summed over 3 bins of 25.8 Hz per bar:
 * 51 bars from 0 to ~3.95 kHz at 13.2 kHz. Fixed scale: -6 dBFS full
 * height, -60 dBFS empty.
 */
#include <math.h>
#include <string.h>
#include "core/afspec.h"
#include "interfaces/delays.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define N       512
#define BPB     3         /* FFT bins per bar */
#define TOP_DB  (-6.0f)
#define SPAN_DB 54.0f

static float     win[N];
static float     cosT[N / 2], sinT[N / 2];
static bool      tables = false;
static uint8_t   bars[AFSPEC_BARS], peaks[AFSPEC_BARS];
static uint16_t  hzBar = 0;
static int16_t   hist[N];          /* last N samples, oldest first */
static volatile long long lastFeed = 0;

static void initTables(void)
{
    for(int i = 0; i < N; i++)
        win[i] = 0.5f - 0.5f * cosf(2.0f * (float) M_PI * i / (N - 1));
    for(int i = 0; i < N / 2; i++)
    {
        cosT[i] = cosf(2.0f * (float) M_PI * i / N);
        sinT[i] = -sinf(2.0f * (float) M_PI * i / N);
    }
    tables = true;
}

static void fft(float *re, float *im)
{
    /* bit reversal */
    for(int i = 1, j = 0; i < N; i++)
    {
        int bit = N >> 1;
        for(; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if(i < j)
        {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for(int len = 2, step = N / 2; len <= N; len <<= 1, step >>= 1)
    {
        for(int i = 0; i < N; i += len)
        {
            for(int k = 0; k < len / 2; k++)
            {
                float wr = cosT[k * step], wi = sinT[k * step];
                int a = i + k, b = a + len / 2;
                float xr = re[b] * wr - im[b] * wi;
                float xi = re[b] * wi + im[b] * wr;
                re[b] = re[a] - xr; im[b] = im[a] - xi;
                re[a] += xr;        im[a] += xi;
            }
        }
    }
}

/* rtx thread: only keeps the last N samples and publishes a copy; the FFT
 * runs in afspec_get(), in the UI thread, so that the spectrum never delays
 * the audio blocks that the APRS decoder of the same loop needs in time. */
static int16_t           snap[2][N];
static volatile uint8_t  pub = 0;
static volatile uint32_t snapSeq = 0;
static uint32_t          usedSeq = 0;
static volatile uint32_t snapRate = 13200;

void afspec_feed(const int16_t *s, size_t n, uint32_t rate)
{
    lastFeed = getTick();
    if(n >= N)
        memcpy(hist, s + (n - N), N * sizeof(int16_t));
    else
    {
        memmove(hist, hist + n, (N - n) * sizeof(int16_t));
        memcpy(hist + (N - n), s, n * sizeof(int16_t));
    }
    uint8_t w = (uint8_t) (pub ^ 1);
    memcpy(snap[w], hist, sizeof(hist));
    snapRate = rate;
    pub = w;
    snapSeq++;
}

/* UI thread: one spectrum from the newest published samples */
static void compute(void)
{
    if(!tables) initTables();

    static int16_t p[N];
    static float re[N], im[N];
    memcpy(p, snap[pub], sizeof(p));
    float mean = 0.0f;
    for(int i = 0; i < N; i++) mean += p[i];
    mean /= N;
    for(int i = 0; i < N; i++)
    {
        re[i] = (p[i] - mean) * win[i];
        im[i] = 0.0f;
    }
    fft(re, im);

    /* full-scale sine (12-bit ADC, amplitude 2048) through the Hann window:
     * |X| = 2048 * N / 4 */
    const float ref = 2048.0f * N / 4.0f;
    const float refP = ref * ref;
    for(int b = 0; b < AFSPEC_BARS; b++)
    {
        float pw = 0.0f;
        for(int k = 1 + BPB * b; k <= BPB * (b + 1); k++)
            pw += re[k] * re[k] + im[k] * im[k];
        float db = 10.0f * log10f(pw / refP + 1e-12f);
        float v = (db - (TOP_DB - SPAN_DB)) * 255.0f / SPAN_DB;
        uint8_t lv = (v <= 0.0f) ? 0 : (v >= 255.0f) ? 255 : (uint8_t) v;

        /* ~10 spectra per second: bars fall 6 dB, peak marks 1.5 dB */
        const uint8_t fall = (uint8_t) (6.0f * 255.0f / SPAN_DB);
        bars[b]  = (lv >= bars[b])  ? lv : ((bars[b] > fall) ? (uint8_t) (bars[b] - fall) : lv);
        const uint8_t pfall = (uint8_t) (1.5f * 255.0f / SPAN_DB);
        peaks[b] = (lv >= peaks[b]) ? lv : ((peaks[b] > pfall) ? (uint8_t) (peaks[b] - pfall) : lv);
    }
    hzBar = (uint16_t) ((BPB * snapRate) / N);
}

void afspec_reset(void)
{
    memset(bars, 0, sizeof(bars));
    memset(peaks, 0, sizeof(peaks));
    memset(hist, 0, sizeof(hist));
    memset(snap, 0, sizeof(snap));
    lastFeed = 0;
}

bool afspec_get(uint8_t *b, uint8_t *p, uint16_t *hzPerBar)
{
    bool live = (lastFeed != 0) && ((getTick() - lastFeed) < 500);
    if(live && (snapSeq != usedSeq))
    {
        usedSeq = snapSeq;
        compute();
    }
    if(!live)
    {
        memset(b, 0, AFSPEC_BARS);
        memset(p, 0, AFSPEC_BARS);
    }
    else
    {
        memcpy(b, bars, AFSPEC_BARS);
        memcpy(p, peaks, AFSPEC_BARS);
    }
    if(hzPerBar != NULL) *hzPerBar = hzBar ? hzBar : 77;
    return live;
}
