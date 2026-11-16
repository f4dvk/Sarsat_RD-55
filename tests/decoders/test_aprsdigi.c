/*
 * Host test of the APRS digipeater rule and of the KISS framing
 * (aprs_digi.c).
 *
 *   make test_aprsdigi && ./test_aprsdigi
 */
#include "protocols/DECODERS/aprs_digi.h"
#include "protocols/DECODERS/aprs_parse.h"
#include <stdio.h>
#include <string.h>

static void addr(uint8_t *o, const char *call, int ssid, bool h, bool last)
{
    int i = 0;
    for(; (i < 6) && call[i]; i++) o[i] = (uint8_t) (call[i] << 1);
    for(; i < 6; i++) o[i] = ' ' << 1;
    o[6] = (uint8_t) (0x60 | (h ? 0x80 : 0) | (ssid << 1) | (last ? 1 : 0));
}

/* "SRC-s>DST,P1-n*,P2-n:info"  (a '*' after a path call = already used) */
static int mk(uint8_t *f, const char *src, int ss, const char *path[], const int ps[],
              const bool ph[], int np, const char *info)
{
    int n = 0;
    addr(f, "APRS", 0, false, false); n += 7;
    addr(f + n, src, ss, false, np == 0); n += 7;
    for(int i = 0; i < np; i++) { addr(f + n, path[i], ps[i], ph[i], i == np - 1); n += 7; }
    f[n++] = 0x03; f[n++] = 0xF0;
    memcpy(f + n, info, strlen(info)); n += (int) strlen(info);
    return n;
}

static int fail = 0;
static void check(const char *what, bool ok)
{
    printf("  %-58s %s\n", what, ok ? "ok" : "FAIL");
    if(!ok) fail++;
}

int main(void)
{
    aprs_digi_t d;
    uint8_t f[200], o[200];
    char via[96];
    aprs_digi_init(&d);

    const char *p1[] = {"WIDE1", "WIDE2"}; const int s1[] = {1, 1}; const bool h0[] = {false, false};
    int n = mk(f, "F1ABC", 9, p1, s1, h0, 2, "!4851.40N/00220.15E>test");
    int r = aprs_digi_process(&d, APRS_DIGI_W1, "F4DVK", 3, f, n, 1000, o, sizeof(o));
    ax25_via_str(o, r, via, sizeof(via));
    check("WIDE1-1,WIDE2-1 repeated", (r == n) && (strcmp(via, "F4DVK-3") == 0));
    check("rest of the frame unchanged",
          (memcmp(o, f, 14) == 0) && (memcmp(o + 21, f + 21, (size_t) (n - 21)) == 0));
    check("WIDE2-1 left unused behind", ((o[27] & 0x80) == 0) && ((o[27] & 1) == 1));

    r = aprs_digi_process(&d, APRS_DIGI_W1, "F4DVK", 3, f, n, 5000, o, sizeof(o));
    check("same packet 4 s later: not repeated", r == 0);
    /* same packet coming back through another digi (path differs) */
    const bool h1[] = {true, false};
    const char *p2[] = {"F6XYZ", "WIDE2"}; const int s2[] = {3, 1};
    int n2 = mk(f, "F1ABC", 9, p2, s2, h1, 2, "!4851.40N/00220.15E>test");
    r = aprs_digi_process(&d, APRS_DIGI_W1W2, "F4DVK", 3, f, n2, 8000, o, sizeof(o));
    check("same packet via another digi: duplicate", r == 0);
    n = mk(f, "F1ABC", 9, p1, s1, h0, 2, "!4851.40N/00220.15E>test");
    r = aprs_digi_process(&d, APRS_DIGI_W1, "F4DVK", 3, f, n, 32000, o, sizeof(o));
    check("same packet 31 s later: repeated again", r == n);

    n = mk(f, "F1ABC", 9, p2, s2, h1, 2, "!4851.40N/00220.15E>other");
    r = aprs_digi_process(&d, APRS_DIGI_W1, "F4DVK", 3, f, n, 40000, o, sizeof(o));
    check("first unused = WIDE2-1, mode WIDE1 only: no", r == 0);
    r = aprs_digi_process(&d, APRS_DIGI_W1W2, "F4DVK", 3, f, n, 40000, o, sizeof(o));
    ax25_via_str(o, r, via, sizeof(via));
    check("first unused = WIDE2-1, extended mode: yes", (r == n) && (strcmp(via, "F6XYZ-3,F4DVK-3") == 0));

    const char *p3[] = {"WIDE2"}; const int s3[] = {2};
    n = mk(f, "F1ABC", 9, p3, s3, h0, 1, ">status");
    check("WIDE2-2: no", aprs_digi_process(&d, APRS_DIGI_W1W2, "F4DVK", 3, f, n, 50000, o, sizeof(o)) == 0);
    n = mk(f, "F1ABC", 9, NULL, NULL, NULL, 0, ">direct");
    check("no path: no", aprs_digi_process(&d, APRS_DIGI_W1W2, "F4DVK", 3, f, n, 50000, o, sizeof(o)) == 0);
    n = mk(f, "F4DVK", 3, p1, s1, h0, 2, ">mine");
    check("own frame: no", aprs_digi_process(&d, APRS_DIGI_W1W2, "F4DVK", 3, f, n, 50000, o, sizeof(o)) == 0);
    n = mk(f, "F1ABC", 9, p1, s1, h0, 2, ">x");
    check("digi off: no", aprs_digi_process(&d, APRS_DIGI_OFF, "F4DVK", 3, f, n, 50000, o, sizeof(o)) == 0);
    f[28] = 0x13;        /* control byte: not a UI frame */
    check("not a UI frame: no", aprs_digi_process(&d, APRS_DIGI_W1W2, "F4DVK", 3, f, n, 60000, o, sizeof(o)) == 0);

    /* KISS */
    uint8_t raw[40], k[100];
    for(int i = 0; i < 40; i++) raw[i] = (uint8_t) (i * 7);
    raw[5] = KISS_FEND; raw[6] = KISS_FESC; raw[20] = KISS_FEND;
    int kn = kiss_encode(raw, 40, k, sizeof(k));
    check("KISS encode: FEND, port 0, 3 escapes, FEND", (kn == 40 + 3 + 3) && (k[0] == 0xC0) && (k[1] == 0) && (k[kn - 1] == 0xC0));
    kiss_rx_t rx; kiss_rx_init(&rx);
    int got = 0;
    for(int i = 0; i < kn; i++) { int g = kiss_rx_byte(&rx, k[i]); if(g) got = g; }
    check("KISS decode gives the frame back", (got == 40) && (memcmp(rx.buf, raw, 40) == 0));
    /* a parameter command, then two frames sharing a FEND, then garbage */
    uint8_t s[] = {0xC0, 0x01, 0x32, 0xC0};
    got = 0;
    for(unsigned i = 0; i < sizeof(s); i++) got += kiss_rx_byte(&rx, s[i]);
    check("KISS TXDELAY command swallowed", got == 0);
    int cnt = 0;
    for(int rep = 0; rep < 2; rep++)
        for(int i = (rep ? 1 : 0); i < kn; i++) if(kiss_rx_byte(&rx, k[i])) cnt++;
    check("two frames sharing one FEND", cnt == 2);

    printf("%s\n", fail ? "FAIL" : "PASS");
    return fail;
}
