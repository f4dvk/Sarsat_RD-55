/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * declog.c -- see declog.h.
 */
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "interfaces/delays.h"
#include "protocols/DECODERS/declog.h"

static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static declog_t        log_;

__attribute__((weak)) bool declog_herePos(int32_t *lat_e5, int32_t *lon_e5)
{
    (void) lat_e5; (void) lon_e5;
    return false;
}

__attribute__((weak)) int16_t declog_rssiNow(void)
{
    return 0;
}

void declog_begin(uint8_t kind)
{
    pthread_mutex_lock(&mtx);
    memset(&log_, 0, sizeof(log_));
    log_.kind   = kind;
    log_.active = true;
    pthread_mutex_unlock(&mtx);
}

void declog_attach(uint8_t kind)
{
    pthread_mutex_lock(&mtx);
    if((log_.kind != kind) || (log_.seq == 0))
    {
        memset(&log_, 0, sizeof(log_));
        log_.kind = kind;
    }
    log_.active   = true;
    log_.noMemory = false;
    pthread_mutex_unlock(&mtx);
}

uint8_t declog_kind(void)
{
    return log_.kind;
}

void declog_end(void)
{
    pthread_mutex_lock(&mtx);
    log_.active = false;
    pthread_mutex_unlock(&mtx);
}

void declog_noMemory(void)
{
    pthread_mutex_lock(&mtx);
    log_.noMemory = true;
    log_.active   = false;
    pthread_mutex_unlock(&mtx);
}

void declog_push(const declog_entry_t *e)
{
    int16_t lvl = declog_rssiNow();         /* before the lock: reads the rtx state */
    pthread_mutex_lock(&mtx);
    int slot = -1;
    if(e->key != 0)
        for(int i = 0; i < log_.n; i++)
            if(log_.e[i].key == e->key) { slot = i; break; }

    uint16_t count = 1;
    if(slot >= 0)
    {
        count = log_.e[slot].count + 1;
        memmove(&log_.e[1], &log_.e[0], (size_t) slot * sizeof(declog_entry_t));
    }
    else
    {
        int keep = (log_.n < DECLOG_ITEMS) ? log_.n : DECLOG_ITEMS - 1;
        memmove(&log_.e[1], &log_.e[0], (size_t) keep * sizeof(declog_entry_t));
        if(log_.n < DECLOG_ITEMS) log_.n++;
    }

    log_.e[0]       = *e;
    log_.e[0].seq   = ++log_.seq;
    log_.e[0].tick  = (uint32_t) getTick();
    log_.e[0].count = count;
    log_.e[0].rssi  = lvl;
    log_.total++;
    pthread_mutex_unlock(&mtx);
}

void declog_status(const char *text)
{
    pthread_mutex_lock(&mtx);
    strncpy(log_.status, text, sizeof(log_.status) - 1);
    log_.status[sizeof(log_.status) - 1] = '\0';
    pthread_mutex_unlock(&mtx);
}

void declog_level(uint16_t rms, uint16_t peak, uint16_t dc, uint8_t clip)
{
    pthread_mutex_lock(&mtx);
    log_.rms = rms; log_.peak = peak; log_.dc = dc; log_.clip = clip;
    pthread_mutex_unlock(&mtx);
}

void declog_get(declog_t *out)
{
    pthread_mutex_lock(&mtx);
    memcpy(out, &log_, sizeof(declog_t));
    pthread_mutex_unlock(&mtx);
}

bool declog_getTop(declog_entry_t *out, uint32_t *total)
{
    pthread_mutex_lock(&mtx);
    bool ok = (log_.n > 0);
    if(ok) *out = log_.e[0];
    if(total != NULL) *total = log_.total;
    pthread_mutex_unlock(&mtx);
    return ok;
}

uint32_t declog_seq(void)
{
    return log_.seq;
}

void declog_init(declog_entry_t *e, uint32_t key)
{
    memset(e, 0, sizeof(*e));
    e->key = key;
}

void declog_add(declog_entry_t *e, uint8_t color, const char *fmt, ...)
{
    if(e->nlines >= DECLOG_LINES) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e->line[e->nlines], DECLOG_CHARS, fmt, ap);
    va_end(ap);
    e->color[e->nlines] = color;
    e->nlines++;
}

void declog_addWrapped(declog_entry_t *e, uint8_t color, const char *s)
{
    const int W = DECLOG_CHARS - 1;
    while(*s == ' ') s++;
    while(*s && (e->nlines < DECLOG_LINES))
    {
        int len = (int) strlen(s);
        int take = (len <= W) ? len : W;
        if(len > W)
        {
            /* break on the last space of the line when there is one */
            int k = take;
            while((k > W / 2) && (s[k] != ' ')) k--;
            if(s[k] == ' ') take = k;
        }
        bool last = (e->nlines == DECLOG_LINES - 1);
        char buf[DECLOG_CHARS];
        memcpy(buf, s, (size_t) take);
        buf[take] = '\0';
        if(last && (len > take) && (take >= 3))
        {
            buf[W - 3] = buf[W - 2] = buf[W - 1] = '.';
            buf[W] = '\0';
        }
        declog_add(e, color, "%s", buf);
        s += take;
        while(*s == ' ') s++;
    }
}

void declog_fmtDeg(char *out, size_t len, int32_t e5)
{
    uint32_t a = (uint32_t) ((e5 < 0) ? -e5 : e5);
    snprintf(out, len, "%s%lu.%05lu", (e5 < 0) ? "-" : "",
             (unsigned long) (a / 100000u), (unsigned long) (a % 100000u));
}
