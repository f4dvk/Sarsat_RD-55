/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * aprs_digi.h -- APRS fill-in digipeater (WIDE1-1, optionally WIDE2-1) and
 * KISS framing for a TNC over the USB serial port. Pure functions on AX.25
 * frames (no FCS), host-testable (tests/decoders/test_aprsdigi.c).
 *
 * Digipeater rule (the one of the F4HWN APRS DIGI app): a UI frame is
 * repeated when the first path address not yet used (H bit clear) is
 * WIDE1-1, or WIDE2-1 in the extended mode. That address is replaced by the
 * digipeater's own callsign with the H bit set. The same packet (source,
 * destination and information field, whatever its path) is not repeated
 * again for 30 s, and the station never repeats its own frames.
 */
#ifndef APRS_DIGI_H
#define APRS_DIGI_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

enum
{
    APRS_DIGI_OFF = 0,
    APRS_DIGI_W1,           /* WIDE1-1 only (fill-in digipeater) */
    APRS_DIGI_W1W2,         /* WIDE1-1 and WIDE2-1               */
    APRS_DIGI_COUNT
};

#define APRS_DIGI_DUPES   8
#define APRS_DIGI_HOLD_MS 30000u

typedef struct
{
    uint32_t hash[APRS_DIGI_DUPES];
    uint32_t tick[APRS_DIGI_DUPES];
    uint8_t  next;
    uint32_t n_repeated, n_dupes;
}
aprs_digi_t;

void aprs_digi_init(aprs_digi_t *d);

/*
 * Frame `in` (len bytes) heard at time now (ms): when it is to be repeated,
 * writes the frame to transmit to out (same length) and returns its length,
 * else 0. call: own callsign ("F4DVK"), ssid 0..15.
 */
int aprs_digi_process(aprs_digi_t *d, uint8_t mode, const char *call, uint8_t ssid,
                      const uint8_t *in, int len, uint32_t now, uint8_t *out, int cap);

/* ----------------------------------------------------------------- KISS -- */

#define KISS_FEND  0xC0
#define KISS_FESC  0xDB
#define KISS_TFEND 0xDC
#define KISS_TFESC 0xDD

/* AX.25 frame to a KISS data frame (port 0). Returns the bytes written,
 * 0 when out is too small (worst case 2 * len + 3). */
int kiss_encode(const uint8_t *ax25, int len, uint8_t *out, int cap);

typedef struct
{
    uint8_t  buf[330];      /* frame being received from the host */
    uint16_t n;
    bool     in, esc, cmd, drop;
}
kiss_rx_t;

void kiss_rx_init(kiss_rx_t *k);

/* One byte from the host. Returns the length of a complete data frame now in
 * k->buf (AX.25, no FCS), 0 otherwise. Commands other than data (TXDELAY...)
 * are swallowed. */
int kiss_rx_byte(kiss_rx_t *k, uint8_t b);

#ifdef __cplusplus
}
#endif

#endif /* APRS_DIGI_H */
