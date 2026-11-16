/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * dec_pocsag.c -- pager plug-in. POCSAG: 512 / 1200 / 2400 Bd decoder of the
 * UVLink project (pocsag.c, port of the Portsdown multidec md_pocsag.c).
 * FLEX (flex.c): 1600 / 3200 baud, 2 and 4 levels, listened to at the same
 * time on the same audio. The second line of a card tells the protocol and
 * its rate ("POCSAG 1200", "FLEX 1600/2"). A message repeated by the network
 * (same address and text) updates its card.
 */
#include "protocols/DECODERS/dec_mem.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "protocols/DECODERS/decoder.h"
#include "protocols/DECODERS/declog.h"
#include "protocols/DECODERS/pocsag.h"
#include "protocols/DECODERS/flex.h"

static pocsag_t *pg = NULL;
static flex_t   *fx = NULL;       /* optional: POCSAG alone when memory is short */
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
    declog_add(&e, DL_DIM, "POCSAG %u %s%s", m->baud, m->numeric ? "num" : "alpha",
               m->bad ? "  (errors)" : (m->corrected ? "  (fixed)" : ""));
    if(m->tone_only || (m->text[0] == '\0'))
        declog_add(&e, DL_INFO, "tone only");
    else
        declog_addWrapped(&e, DL_TEXT, m->text);
    declog_push(&e);
}

static void onFlex(const flex_msg_t *m, void *user)
{
    (void) user;
    /* a group enrolment carries no message: the group message follows as a
     * page of its own */
    if(m->type == FLEX_PAGE_INSTRUCTION) return;

    uint32_t key = dec_hash(&m->capcode, sizeof(m->capcode), 0xF1E);
    key = dec_hash(m->text, strlen(m->text), key);

    declog_entry_t e;
    declog_init(&e, key);
    declog_add(&e, DL_TITLE, "CAP %09lu%s", (unsigned long) m->capcode,
               (m->flags & FLEX_F_GROUP) ? " grp" : "");
    declog_add(&e, DL_DIM, "FLEX %u/%u %s%s%s", m->baud, m->levels, flex_page_name(m->type),
               (m->flags & (FLEX_F_MORE | FLEX_F_CONT)) ? " part" : "",
               (m->flags & FLEX_F_BAD) ? " (errors)" : ((m->flags & FLEX_F_FIXED) ? " (fixed)" : ""));
    if((m->type == FLEX_PAGE_TONE) || (m->text[0] == '\0'))
        declog_add(&e, DL_INFO, "tone only");
    else
        declog_addWrapped(&e, DL_TEXT, m->text);
    declog_push(&e);
}

static bool start(uint32_t rate)
{
    pg = (pocsag_t *) dec_alloc(sizeof(pocsag_t));
    if(pg == NULL) return false;
    pocsag_init(pg, (float) rate, 7, onMessage, NULL);   /* 512 + 1200 + 2400 */
    fx = (flex_t *) dec_alloc(sizeof(flex_t));
    if(fx != NULL) flex_init(fx, (float) rate, onFlex, NULL);
    memset(&dc, 0, sizeof(dc));
    blocks = 0;
    declog_status(fx ? "POCSAG + FLEX" : "POCSAG (no memory: FLEX)");
    return true;
}

static void feed(const int16_t *adc, size_t n)
{
    if(pg == NULL) return;
    for(size_t i = 0; i < n; i++)
    {
        float v = (float) dec_sample(&dc, adc[i]);
        pocsag_sample(pg, v);
        if(fx != NULL) flex_sample(fx, v);
    }

    if((++blocks % 10) == 0)
    {
        char s[DECLOG_CHARS + 6];
        const char *st = pocsag_synced(pg) ? "POCSAG" :
                         ((fx != NULL) && flex_synced(fx)) ? "FLEX" : "listen";
        snprintf(s, sizeof(s), "%s  P %lu  F %lu", st, (unsigned long) pg->n_msgs,
                 (unsigned long) ((fx != NULL) ? fx->n_msgs : 0));
        declog_status(s);
    }
}

static void stop(void)
{
    if(pg != NULL) pocsag_flush(pg);
    dec_free(pg);
    pg = NULL;
    dec_free(fx);
    fx = NULL;
}

const decoder_t dec_pocsag = { "POCSAG", 32000, start, feed, stop };
