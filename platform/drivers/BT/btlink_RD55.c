/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See btlink_RD55.h.
 */
#include <string.h>
#include "btlink_RD55.h"
#include "bt_RD55.h"
#include "drivers/SSTV/sstv_image_RD55.h"
#include "drivers/NVM/nvmem_RD55.h"
#include "rtx/sstvsend.h"
#include "core/crc.h"

#define FRAME_MAX   (4 + 4 + BTLINK_MAX_DATA + 2)
#define FRAME_GAP   500         /* ms: an unfinished frame is dropped       */
#define IMG_HEADER  16          /* header of the picture area (sstv_image)  */

static uint8_t  frame[FRAME_MAX];
static uint16_t have    = 0;
static uint32_t lastMs  = 0;

static bool     active  = false;        /* between BEGIN and END            */
static uint32_t total   = 0, next = 0;
static uint16_t stored  = 0;
static bool     done    = false;        /* a picture was stored: not told yet */
static uint32_t frameMs = 0;            /* last valid frame */

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t) v; p[1] = (uint8_t) (v >> 8); p[2] = (uint8_t) (v >> 16); p[3] = (uint8_t) (v >> 24);
}

static void reply(uint8_t type, uint8_t seq, const uint8_t *payload, uint8_t len)
{
    uint8_t out[4 + 16 + 2];
    out[0] = BTLINK_SOF;
    out[1] = (uint8_t) (type | 0x80);
    out[2] = seq;
    out[3] = len;
    memcpy(out + 4, payload, len);
    uint16_t crc = crc_ccitt(out + 1, (size_t) len + 3);
    out[4 + len] = (uint8_t) (crc >> 8);
    out[5 + len] = (uint8_t) crc;
    rd55bt_write(out, (size_t) len + 6);
}

static uint8_t statusOf(int ret)
{
    switch(ret)
    {
        case 0:  return BTL_OK;
        case -1: return BTL_REFUSED;
        case -2: return BTL_FLASH;
        case -3: return BTL_CHECKSUM;
        default: return BTL_BADREQ;
    }
}

static void handle(uint8_t type, uint8_t seq, const uint8_t *p, uint8_t len)
{
    uint8_t r[16];

    switch(type)
    {
        case BTL_HELLO:
        {
            uint8_t  fmt = 0;
            uint32_t n   = 0;
            bool     has = sstvimg_stored(&fmt, &n);
            r[0] = 1;
            r[1] = BTLINK_MAX_DATA;
            wr32(r + 2, RD55_IMG_SIZE - IMG_HEADER);
            r[6] = has ? 1 : 0;
            r[7] = fmt;
            wr32(r + 8, n);
            reply(type, seq, r, 12);
            break;
        }

        case BTL_BEGIN:
            active = false;
            if(len != 7) r[0] = BTL_BADREQ;
            else if(sstvsend_state() == SSTVSEND_TX) r[0] = BTL_BUSY;   /* the picture is on the air */
            else
            {
                r[0] = statusOf(sstvimg_storeBegin(p[0], rd32(p + 1), (uint16_t) (p[5] | (p[6] << 8))));
                if(r[0] == BTL_OK)
                {
                    active = true;
                    total  = rd32(p + 1);
                    next   = 0;
                }
            }
            reply(type, seq, r, 1);
            break;

        case BTL_DATA:
            if(!active || (len < 5)) r[0] = BTL_BADREQ;
            else
            {
                uint32_t off = rd32(p);
                uint32_t n   = (uint32_t) len - 4;
                if((off + n) <= next) r[0] = BTL_OK;            /* sent again: already there */
                else if(off != next)  r[0] = BTL_BADREQ;        /* a block is missing */
                else
                {
                    r[0] = statusOf(sstvimg_storeData(off, p + 4, n));
                    if(r[0] == BTL_OK) next += n;
                    else if(r[0] == BTL_FLASH) active = false;
                }
            }
            wr32(r + 1, next);
            reply(type, seq, r, 5);
            break;

        case BTL_END:
            if(!active) r[0] = BTL_BADREQ;
            else
            {
                r[0]   = statusOf(sstvimg_storeEnd());
                active = false;
                if(r[0] == BTL_OK)
                {
                    if(stored < 0xFFFF) stored++;
                    done = true;
                }
            }
            reply(type, seq, r, 1);
            break;

        case BTL_ABORT:
            active = false;
            r[0]   = BTL_OK;
            reply(type, seq, r, 1);
            break;

        default:
            break;
    }
}

void btlink_rx(const uint8_t *data, size_t len, uint32_t nowMs)
{
    if((have != 0) && ((uint32_t) (nowMs - lastMs) > FRAME_GAP)) have = 0;
    if(len != 0) lastMs = nowMs;

    for(size_t i = 0; i < len; i++)
    {
        uint8_t c = data[i];
        if((have == 0) && (c != BTLINK_SOF)) continue;
        frame[have++] = c;

        if(have < 4) continue;
        uint8_t n = frame[3];
        if(n > BTLINK_MAX_DATA + 4)
        {
            // not a frame: look for a start further on in what was kept
            have = 0;
            continue;
        }
        if(have < (uint16_t) (n + 6)) continue;

        uint16_t crc = crc_ccitt(frame + 1, (size_t) n + 3);
        if((frame[4 + n] == (uint8_t) (crc >> 8)) && (frame[5 + n] == (uint8_t) crc))
        {
            frameMs = (nowMs != 0) ? nowMs : 1;
            handle(frame[1], frame[2], frame + 4, n);
        }
        have = 0;
    }
}

bool btlink_progress(uint32_t *got, uint32_t *all)
{
    if(got != NULL) *got = next;
    if(all != NULL)  *all  = total;
    return active;
}

bool btlink_takeDone(void)
{
    bool d = done;
    done = false;
    return d;
}

uint32_t btlink_lastFrame(void)
{
    return frameMs;
}

uint16_t btlink_count(void)
{
    return stored;
}
