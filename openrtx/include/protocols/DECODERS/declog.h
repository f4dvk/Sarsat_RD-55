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

#define DECLOG_ITEMS   6   /* live log depth; held twice (log_ + the UI snap),
                            * trimmed 8->6 to pay back the history's RAM and
                            * keep the heap at its proven-safe level (RD-55) */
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

/* Persistent cross-mode history: the last frames decoded, every kind mixed,
 * kept across mode changes and screen exits (the live log above is reset when
 * the decoder changes). Newest first, a repeat of a stored (kind,key) moves
 * back to the top. Filled by declog_push(), read by the history screen. */
/* 5 entries: the RD-55 has only ~16 KB of heap and a full declog_entry_t is
 * 248 B. Ten entries (2.5 KB) starved the heap and the boot threads failed to
 * get their stacks -> boot loop (user, 2026-11-21). Five keeps ~15 KB of heap,
 * well clear of the ~14 KB floor where boot starts failing. */
#define DECLOG_HIST   3
typedef struct
{
    uint8_t        kind;           /* enum decoderKind of the frame        */
    declog_entry_t e;
}
declog_histItem_t;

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

/* Cross-mode history, newest first. Read one item at a time (no full-snapshot
 * buffer: the history screen copies only the entries it draws, keeping RAM
 * low). declog_histAt() copies item i (0 = newest) under the lock. */
uint8_t  declog_histCount(void);
bool     declog_histAt(uint8_t i, declog_histItem_t *out);

/* Push a frame straight into the cross-mode history, for decoders that keep
 * their own report instead of the declog screen (SARSAT). Fills tick and
 * count (a stored key is refreshed and counted). rssi comes in the entry. */
void     declog_histPush(uint8_t kind, const declog_entry_t *e);

/* Changes counter of the history (one per push), for the flash auto-save */
uint32_t declog_histStamp(void);

/* Persistence: append one stored item at boot (oldest last, tick set to 0,
 * shown as "mem"), called by the platform NVM load with the items it read. */
void     declog_histLoadItem(uint8_t kind, const declog_entry_t *e);

/* Flash backend, platform-provided (weak defaults do nothing): load at boot,
 * save (0 = done). Called by openrtx_init() and the state task auto-save. */
void     declog_histNvmLoad(void);
int      declog_histNvmSave(void);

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
