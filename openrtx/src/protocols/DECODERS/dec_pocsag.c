/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * dec_pocsag.c -- POCSAG plug-in: 512 / 1200 / 2400 Bd decoder of the
 * UVLink project (pocsag.c, port of the Portsdown multidec md_pocsag.c).
 * A message repeated by the network (same RIC and text) updates its card.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "protocols/DECODERS/decoder.h"
#include "protocols/DECODERS/declog.h"
#include "protocols/DECODERS/pocsag.h"

static pocsag_t *pg = NULL;
static dec_dc_t  dc;
static uint32_t  blocks;

static void onMessage(const pocsag_msg_t *m, void *user)
{
    (void) user;
    if(m->partial) return;

    uint32_t key = dec_hash(&m->address, sizeof(m->address), 0);
    key = dec_hash(m->text, strlen(m->text), key);

    declog_entry_t e;
    declog_init(&e, key);
    declog_add(&e, DL_TITLE, "RIC %07lu  F%u", (unsigned long) m->address, m->function);
    declog_add(&e, DL_DIM, "%u Bd %s%s", m->baud, m->numeric ? "num" : "alpha",
               m->bad ? "  (errors)" : (m->corrected ? "  (fixed)" : ""));
    if(m->tone_only || (m->text[0] == '\0'))
        declog_add(&e, DL_INFO, "tone only");
    else
        declog_addWrapped(&e, DL_TEXT, m->text);
    declog_push(&e);
}

static bool start(uint32_t rate)
{
    pg = (pocsag_t *) malloc(sizeof(pocsag_t));
    if(pg == NULL) return false;
    pocsag_init(pg, (float) rate, 7, onMessage, NULL);   /* 512 + 1200 + 2400 */
    memset(&dc, 0, sizeof(dc));
    blocks = 0;
    declog_status("listening 512/1200/2400");
    return true;
}

static void feed(const int16_t *adc, size_t n)
{
    if(pg == NULL) return;
    for(size_t i = 0; i < n; i++)
        pocsag_sample(pg, (float) dec_sample(&dc, adc[i]));

    if((++blocks % 10) == 0)
    {
        char s[DECLOG_CHARS + 6];
        snprintf(s, sizeof(s), "%s  %lu msg", pocsag_synced(pg) ? "SYNC" : "listen",
                 (unsigned long) pg->n_msgs);
        declog_status(s);
    }
}

static void stop(void)
{
    if(pg != NULL) pocsag_flush(pg);
    free(pg);
    pg = NULL;
}

const decoder_t dec_pocsag = { "POCSAG", 32000, start, feed, stop };
