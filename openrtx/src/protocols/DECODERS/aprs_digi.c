/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * aprs_digi.c -- see aprs_digi.h.
 */
#include <string.h>
#include "protocols/DECODERS/aprs_digi.h"

void aprs_digi_init(aprs_digi_t *d)
{
    memset(d, 0, sizeof(*d));
}

static uint32_t fnv(const uint8_t *p, int n, uint32_t h)
{
    for(int i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

/* callsign of an address field equals s (space padded) */
static bool callIs(const uint8_t *a, const char *s)
{
    int i = 0;
    for(; (i < 6) && (s[i] != '\0'); i++)
        if((a[i] >> 1) != (uint8_t) s[i]) return false;
    for(; i < 6; i++)
        if((a[i] >> 1) != ' ') return false;
    return true;
}

int aprs_digi_process(aprs_digi_t *d, uint8_t mode, const char *call, uint8_t ssid,
                      const uint8_t *in, int len, uint32_t now, uint8_t *out, int cap)
{
    if((mode == APRS_DIGI_OFF) || (mode >= APRS_DIGI_COUNT)) return 0;
    if((call == NULL) || (call[0] == '\0')) return 0;
    if((len < 16) || (len > cap)) return 0;

    /* end of the address field: the first address with its extension bit set */
    int na = 0;
    while(((na + 1) * 7 <= len) && ((in[na * 7 + 6] & 0x01) == 0)) na++;
    na++;
    if((na < 3) || (na > 10) || (na * 7 + 2 > len)) return 0;     /* no path, or broken */
    if((in[na * 7] != 0x03) || (in[na * 7 + 1] != 0xF0)) return 0;  /* UI frames only   */

    /* never our own frames */
    if(callIs(in + 7, call) && (((in[13] >> 1) & 0x0F) == (ssid & 0x0F))) return 0;

    /* first path address not used yet */
    int k = 2;
    while((k < na) && (in[k * 7 + 6] & 0x80)) k++;
    if(k >= na) return 0;
    const uint8_t *a = in + k * 7;
    uint8_t as = (a[6] >> 1) & 0x0F;
    bool w1 = callIs(a, "WIDE1") && (as == 1);
    bool w2 = callIs(a, "WIDE2") && (as == 1) && (mode == APRS_DIGI_W1W2);
    if(!w1 && !w2) return 0;

    /* the packet whatever its path: destination, source (SSID bits only),
     * information field */
    uint32_t h = fnv(in, 6, 2166136261u);
    h = fnv(in + 7, 6, h);
    uint8_t s2[2] = {(uint8_t) (in[6] & 0x1E), (uint8_t) (in[13] & 0x1E)};
    h = fnv(s2, 2, h);
    h = fnv(in + na * 7 + 2, len - na * 7 - 2, h);
    if(h == 0) h = 1;
    for(int i = 0; i < APRS_DIGI_DUPES; i++)
        if((d->hash[i] == h) && ((now - d->tick[i]) < APRS_DIGI_HOLD_MS))
        {
            d->n_dupes++;
            return 0;
        }
    d->hash[d->next] = h;
    d->tick[d->next] = now;
    d->next = (uint8_t) ((d->next + 1) % APRS_DIGI_DUPES);

    memcpy(out, in, (size_t) len);
    uint8_t *o = out + k * 7;
    int i = 0;
    for(; (i < 6) && (call[i] != '\0'); i++) o[i] = (uint8_t) (call[i] << 1);
    for(; i < 6; i++) o[i] = ' ' << 1;
    /* H bit set, reserved bits, SSID, extension bit kept */
    o[6] = (uint8_t) (0x80 | 0x60 | ((ssid & 0x0F) << 1) | (a[6] & 0x01));
    d->n_repeated++;
    return len;
}

/* ----------------------------------------------------------------- KISS -- */

int kiss_encode(const uint8_t *ax25, int len, uint8_t *out, int cap)
{
    int n = 0;
    if(cap < 3) return 0;
    out[n++] = KISS_FEND;
    out[n++] = 0x00;                            /* data frame, port 0 */
    for(int i = 0; i < len; i++)
    {
        uint8_t b = ax25[i];
        if(n + 3 > cap) return 0;
        if(b == KISS_FEND)      { out[n++] = KISS_FESC; out[n++] = KISS_TFEND; }
        else if(b == KISS_FESC) { out[n++] = KISS_FESC; out[n++] = KISS_TFESC; }
        else                      out[n++] = b;
    }
    out[n++] = KISS_FEND;
    return n;
}

void kiss_rx_init(kiss_rx_t *k)
{
    memset(k, 0, sizeof(*k));
}

int kiss_rx_byte(kiss_rx_t *k, uint8_t b)
{
    if(b == KISS_FEND)
    {
        int n = (k->in && !k->cmd && !k->drop) ? k->n : 0;
        k->in   = true;             /* a FEND ends a frame and starts the next */
        k->cmd  = true;             /* the next byte is the command            */
        k->esc  = false;
        k->drop = false;
        k->n    = 0;
        return (n >= 16) ? n : 0;
    }
    if(!k->in) return 0;

    if(k->cmd)
    {
        k->cmd = false;
        /* low nibble 0 = data frame; anything else is a parameter: ignored */
        if((b & 0x0F) != 0) k->drop = true;
        return 0;
    }
    if(k->drop) return 0;

    if(k->esc)
    {
        k->esc = false;
        if(b == KISS_TFEND) b = KISS_FEND;
        else if(b == KISS_TFESC) b = KISS_FESC;
    }
    else if(b == KISS_FESC)
    {
        k->esc = true;
        return 0;
    }

    if(k->n < sizeof(k->buf)) k->buf[k->n++] = b;
    else k->drop = true;                         /* too long: not a frame */
    return 0;
}
