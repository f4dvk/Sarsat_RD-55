/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * declog.h -- results of the decoder modes (APRS, POCSAG, sondes, SSTV,
 * ISM), shared between the rtx thread (decoders push) and the UI (reads a
 * snapshot). Newest entry first; an entry pushed with the key of a stored
 * one replaces it and moves to the top (a sonde, a remote repeating).
 */
#ifndef DECLOG_H
#define DECLOG_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DECLOG_ITEMS   8
#define DECLOG_LINES   8
#define DECLOG_CHARS   26          /* 25 glyphs + NUL */

/* colour hint of a line, mapped to the theme by the UI */
enum { DL_TEXT = 0, DL_TITLE, DL_POS, DL_INFO, DL_WARN, DL_DIM,
       /* categories of data, each in its own colour */
       DL_ALT,          /* altitude, vertical speed       */
       DL_MOVE,         /* speed, course, heading         */
       DL_METEO,        /* temperature, humidity          */
       DL_TIME };       /* time, satellites, identifiers  */

typedef struct
{
    uint32_t seq;                  /* entry number, from 1                 */
    uint32_t tick;                 /* getTick() of the last update, ms     */
    uint32_t key;                  /* identity (0 = always a new entry)    */
    uint16_t count;                /* times this key was received          */
    char     symTable, symCode;    /* APRS symbol ('/' or '\\' + code), 0 = none */
    uint8_t  sub;                  /* decoder sub-type (APRS: APRS_KIND_*) */
    int16_t  rssi;                 /* receiver level at the decode, dBm (0 = unknown), set by declog_push() */
    uint8_t  nlines;
    uint8_t  hasGeo;                  /* dist_m / brg below are set        */
    uint16_t brg;                     /* bearing from here, degrees true   */
    uint32_t dist_m;                  /* distance from here                */
    uint8_t  color[DECLOG_LINES];
    char     line[DECLOG_LINES][DECLOG_CHARS];
}
declog_entry_t;

typedef struct
{
    uint8_t  kind;                 /* enum decoderKind                     */
    bool     active;               /* capture running                      */
    bool     noMemory;
    uint32_t seq;                  /* last entry sequence number           */
    uint32_t total;                /* entries pushed (repeats included)    */
    uint8_t  n;                    /* entries stored                       */
    declog_entry_t e[DECLOG_ITEMS];
    char     status[DECLOG_CHARS + 6];   /* live decoder status          */
    uint16_t rms, peak, dc;        /* input level of the last block (ADC)  */
    uint8_t  clip;                 /* % of samples at the ADC rails        */
}
declog_t;

void     declog_begin(uint8_t kind);
/* Like declog_begin() but keeps the stored entries when the log already
 * belongs to that decoder (background APRS, then the APRS mode). */
void     declog_attach(uint8_t kind);
/* Kind of the stored entries (enum decoderKind) */
uint8_t  declog_kind(void);
void     declog_end(void);
void     declog_noMemory(void);
void     declog_push(const declog_entry_t *e);
void     declog_status(const char *text);
void     declog_level(uint16_t rms, uint16_t peak, uint16_t dc, uint8_t clip);
void     declog_get(declog_t *out);
uint32_t declog_seq(void);
/* Newest entry and the number of frames pushed, false when empty */
bool     declog_getTop(declog_entry_t *out, uint32_t *total);

/* Receiver level stored with a pushed entry, dBm, 0 = unknown. Weak default
 * (host bench) returns 0, the firmware gives rtx_getRssiPeak() (rtx.cpp). */
int16_t  declog_rssiNow(void);

/* Where the radio is, in 1e-5 degrees, when its GPS has a fix: for the
 * distance and bearing of a received station. Weak default (host bench):
 * false, the firmware gives the GPS position (rtx.cpp). */
bool     declog_herePos(int32_t *lat_e5, int32_t *lon_e5);

/* Entry building helpers */
void     declog_init(declog_entry_t *e, uint32_t key);
void     declog_add(declog_entry_t *e, uint8_t color, const char *fmt, ...)
         __attribute__((format(printf, 3, 4)));
/* Word-wrapped text over the remaining lines, "..." if it does not fit */
void     declog_addWrapped(declog_entry_t *e, uint8_t color, const char *text);

/* Degrees in 1e-5 as "49.65967" without printf float support */
void     declog_fmtDeg(char *out, size_t len, int32_t e5);

#ifdef __cplusplus
}
#endif

#endif /* DECLOG_H */
