/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * sstv_view.h -- SSTV image being received, downscaled to the 160x128
 * screen (RGB565), read by the SSTV screen while the rtx thread writes it.
 */
#ifndef SSTV_VIEW_H_INCLUDED
#define SSTV_VIEW_H_INCLUDED

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SSTV_VIEW_W 160
#define SSTV_VIEW_H 128

typedef struct
{
    uint16_t *pix;            /* SSTV_VIEW_W x SSTV_VIEW_H, NULL if no image   */
    char      mode[16];       /* "Martin M1", "" before the first sync         */
    uint16_t  srcLine;        /* last source line written                      */
    uint16_t  srcHeight;      /* source image height                           */
    bool      inProgress;
    uint32_t  images;         /* images completed                              */
    uint32_t  lines;          /* lines written since start (redraw trigger)    */
}
sstv_view_t;

const sstv_view_t *sstv_getView(void);

#ifdef __cplusplus
}
#endif

#endif /* SSTV_VIEW_H_INCLUDED */
