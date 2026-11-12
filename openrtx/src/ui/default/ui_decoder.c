/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ui_decoder.c -- screens of the decoder modes, HUD theme:
 *
 *   launcher  : the modes, like the v6 F+7 list (F2 from the main screens)
 *   list view : frequency, RSSI and live decoder status, then the card of
 *               the selected entry (newest first) and the older ones below
 *   detail    : MENU, every line of the selected entry
 *   level     : 5, input level of the ADC tap and decoder audio gain
 *   SSTV      : the picture full screen, status chip on top (5 hides it)
 */
#include <stdio.h>
#include <string.h>
#include "ui/ui_default.h"
#include "ui/ui_theme.h"
#include "core/state.h"
#include "interfaces/delays.h"
#include "rtx/rtx.h"
#include "rtx/decoders.h"
#include "protocols/DECODERS/declog.h"
#include "protocols/DECODERS/sstv_view.h"
#include "ui/ui_icons_data.h"
#include "ui/ui_aprs.h"
#include "protocols/DECODERS/ismscan.h"

#define MHZ(x) ((uint32_t) ((x) * 1000000.0 + 0.5))

static const modeDef_t modeDefs[DEC_COUNT] =
{
    [DEC_SARSAT] = {"SARSAT",  "406 MHz beacons",   MHZ(400), MHZ(480), MHZ(406.025)},
    [DEC_APRS]   = {"APRS",    "AFSK 1200 AX.25",   MHZ(144), MHZ(146), MHZ(144.800)},
    [DEC_POCSAG] = {"POCSAG",  "pagers 512-2400",   0,        0,        0},
    [DEC_SONDE]  = {"SONDE",   "RS41  M10  M20",    MHZ(400), MHZ(406.1), MHZ(403.000)},
    [DEC_SSTV]   = {"SSTV",    "images 17 modes",   0,        0,        0},
    [DEC_ISM]    = {"ISM 433", "remotes, sensors",  MHZ(433.05), MHZ(434.79), MHZ(433.920)},
};

const modeDef_t *_ui_modeDef(uint8_t kind)
{
    return &modeDefs[(kind < DEC_COUNT) ? kind : 0];
}

/* one snapshot of the results, refreshed at each redraw */
static declog_t snap;

static void fmtFreq(uint32_t hz, char *buf, size_t len)
{
    snprintf(buf, len, "%lu.%03lu", (unsigned long) (hz / 1000000u),
             (unsigned long) ((hz % 1000000u) / 1000u));
}

static color_t lineColor(uint8_t c)
{
    switch(c)
    {
        case DL_TITLE: return th_color();
        case DL_POS:   return th_ok;
        case DL_INFO:  return th_text;
        case DL_WARN:  return th_amber;
        case DL_DIM:   return th_dim;
        default:       return th_text;
    }
}

static void fmtAge(uint32_t ms, char *buf, size_t len)
{
    uint32_t s = ms / 1000;
    if(s < 60)        snprintf(buf, len, "%lus", (unsigned long) s);
    else if(s < 3600) snprintf(buf, len, "%lum", (unsigned long) (s / 60));
    else              snprintf(buf, len, "%luh", (unsigned long) (s / 3600));
}

/* ------------------------------------------------------------------------
 * Launcher
 * --------------------------------------------------------------------- */

void _ui_drawLauncher(ui_state_t *ui)
{
    static const uint32_t *const ia[DEC_COUNT] = { icon_sarsat_a, icon_aprs_a, icon_pocsag_a,
                                                   icon_sonde_a, icon_sstv_a, icon_ism_a };
    static const uint32_t *const ib[DEC_COUNT] = { icon_sarsat_b, icon_aprs_b, icon_pocsag_b,
                                                   icon_sonde_b, icon_sstv_b, icon_ism_b };
    gfx_clearScreen();
    th_setColor(th_modeColor(ui->dec_cursor));
    th_statusBar("MODES", false);
    for(uint8_t k = 0; k < DEC_COUNT; k++)
        th_iconCellC(k, k == ui->dec_cursor, ia[k], ib[k], modeDefs[k].name, th_modeColor(k));

    const modeDef_t *m = &modeDefs[ui->dec_cursor];
    char f[16];
    if(m->def) fmtFreq(m->def, f, sizeof(f));
    else       snprintf(f, sizeof(f), "VFO");
    th_hint(m->descr, f);
}

/* ------------------------------------------------------------------------
 * Decoder screens
 * --------------------------------------------------------------------- */

#define HDR_BASE   26
#define STAT_BASE  36
#define BODY_Y     40
#define BODY_BOT   (CONFIG_SCREEN_HEIGHT - 13)

static uint32_t hdrFreq = 0;      /* frequency shown instead of the channel (ISM scan) */

static void drawHeader(const modeDef_t *m)
{
    th_statusBar(m->name, false);

    char f[16];
    fmtFreq(hdrFreq ? hdrFreq : last_state.channel.rx_frequency, f, sizeof(f));
    th_textL(4, HDR_BASE, FONT_SIZE_8PT, th_amber, f);
    th_textL(4 + gfx_getTextWidth(FONT_SIZE_8PT, f) + 3, HDR_BASE, FONT_SIZE_6PT, th_dim, "MHz");

    /* carrier dot + RSSI with a 6 segment bar */
    bool carrier = rtx_rxSquelchOpen();
    point_t dot = {CONFIG_SCREEN_WIDTH - 64, HDR_BASE - 4};
    gfx_drawCircle(dot, 2, carrier ? th_ok : th_edge);
    if(carrier)
    {
        point_t d2 = {(int16_t) (dot.x - 1), (int16_t) (dot.y - 1)};
        gfx_drawRect(d2, 3, 3, th_ok, true);
    }
    char r[12];
    snprintf(r, sizeof(r), "%d", (int) last_state.rssi);
    th_textR(CONFIG_SCREEN_WIDTH - 38, HDR_BASE, FONT_SIZE_6PT, th_text, r);
    int rssi = (int) last_state.rssi;
    int lit = (rssi + 127) / 10;
    if(lit < 0) lit = 0;
    if(lit > 6) lit = 6;
    th_segBar(CONFIG_SCREEN_WIDTH - 35, HDR_BASE - 7, 32, 6, 6, (uint8_t) lit, true, th_color());

    /* live decoder status */
    th_textL(4, STAT_BASE, FONT_SIZE_6PT, th_dim, snap.status);
    point_t l = {4, BODY_Y - 2};
    gfx_drawRect(l, CONFIG_SCREEN_WIDTH - 8, 1, th_edge, true);
}

static void drawListening(void)
{
    /* sweeping marker, so that the screen shows it is alive */
    uint32_t t = (uint32_t) (getTick() / 60) % 40;
    int16_t w = CONFIG_SCREEN_WIDTH - 40;
    point_t a = {20, 72};
    gfx_drawRect(a, w, 1, th_edge, true);
    point_t b = {(int16_t) (20 + (w - 12) * (int32_t) (t < 20 ? t : 40 - t) / 20), 71};
    gfx_drawRect(b, 12, 3, th_color(), true);
    th_textC(CONFIG_SCREEN_WIDTH / 2, 64, FONT_SIZE_8PT, th_text, "LISTENING");

    /* input level, the operator sees the tap is alive */
    th_textL(20, 92, FONT_SIZE_6PT, th_dim, "input");
    uint8_t lit = (uint8_t) ((snap.rms * 12) / 400);
    if(lit > 12) lit = 12;
    th_segBar(54, 85, CONFIG_SCREEN_WIDTH - 74, 7, 12, lit, true, th_color());
}

static void drawCard(ui_state_t *ui, const declog_entry_t *e, int16_t y, int16_t maxH,
                     bool flash, int16_t *used)
{
    int nl = e->nlines;
    /* APRS: station symbol at the top left, title and first line beside it */
    bool icon = (snap.kind == DEC_APRS);
    int16_t h = 14 + (nl > 1 ? (nl - 1) * 10 : 0) + 2;
    if(icon && (h < 27)) h = 27;
    if(h > maxH)
    {
        nl = 1 + (maxH - 16) / 10;
        h  = 14 + (nl - 1) * 10 + 2;
    }
    th_panel_(2, y, CONFIG_SCREEN_WIDTH - 4, h, th_panel, flash ? th_amber : th_edge, true);
    if(icon) ui_aprsIcon(6, (int16_t) (y + 3), e, NULL);
    int16_t tx = icon ? 30 : 7;
    if(nl > 0)
        th_textL(tx, y + 12, FONT_SIZE_8PT, lineColor(e->color[0]), e->line[0]);
    for(int i = 1; i < nl; i++)
        th_textL((i == 1) ? tx : 7, y + 12 + 1 + i * 10, FONT_SIZE_6PT, lineColor(e->color[i]), e->line[i]);
    if(e->count > 1)
    {
        char c[8];
        snprintf(c, sizeof(c), "x%u", e->count);
        th_textR(CONFIG_SCREEN_WIDTH - 7, y + 11, FONT_SIZE_6PT, th_mix(th_bg, th_color(), 170), c);
    }
    (void) ui;
    *used = h;
}

static void drawList(ui_state_t *ui, bool flash)
{
    uint8_t n = snap.n;
    if(ui->dec_scroll >= n) ui->dec_scroll = (n > 0) ? n - 1 : 0;
    uint8_t sel = ui->dec_scroll;

    int16_t used = 0;
    drawCard(ui, &snap.e[sel], BODY_Y, BODY_BOT - BODY_Y, flash && (sel == 0), &used);

    /* the other entries, one line each */
    int16_t y = BODY_Y + used + 2;
    for(uint8_t i = 0; (i < n) && (y + 10 <= BODY_BOT); i++)
    {
        if(i == sel) continue;
        th_textL(7, y + 8, FONT_SIZE_6PT, th_dim, snap.e[i].line[0]);
        y += 10;
    }

    char l[24], age[8];
    fmtAge((uint32_t) getTick() - snap.e[sel].tick, age, sizeof(age));
    snprintf(l, sizeof(l), "%u/%u  %s", sel + 1, n, age);
    th_hint(l, (snap.kind == DEC_ISM) ? "*:scan MENU 5" : "MENU:full  5:level");
}

static void drawDetail(ui_state_t *ui)
{
    uint8_t sel = (ui->dec_scroll < snap.n) ? ui->dec_scroll : 0;
    const declog_entry_t *e = &snap.e[sel];
    int16_t y = TH_STATUS_H + 2;
    th_panel_(2, y, CONFIG_SCREEN_WIDTH - 4, BODY_BOT - y, th_panel, th_edge, true);
    bool icon = (snap.kind == DEC_APRS);
    if(icon) ui_aprsIcon(6, (int16_t) (y + 3), e, NULL);
    int16_t tx = icon ? 30 : 7;
    if(e->nlines > 0)
        th_textL(tx, y + 13, FONT_SIZE_8PT, lineColor(e->color[0]), e->line[0]);
    for(int i = 1; i < e->nlines; i++)
        th_textL((i == 1) ? tx : 7, y + 14 + i * 11, FONT_SIZE_6PT, lineColor(e->color[i]), e->line[i]);

    char l[28], age[8];
    fmtAge((uint32_t) getTick() - e->tick, age, sizeof(age));
    snprintf(l, sizeof(l), "#%lu  %s  x%u", (unsigned long) e->seq, age, e->count);
    th_hint(l, "^v  EXIT");
}

static void drawLevel(void)
{
    int16_t y = BODY_Y + 2;
    char s[24];

    th_textL(4, y + 8, FONT_SIZE_6PT, th_dim, "rms");
    uint8_t lit = (uint8_t) ((snap.rms * 16) / 600);
    if(lit > 16) lit = 16;
    th_segBar(30, y + 1, CONFIG_SCREEN_WIDTH - 66, 7, 16, lit, true, th_color());
    snprintf(s, sizeof(s), "%u", snap.rms);
    th_textR(CONFIG_SCREEN_WIDTH - 4, y + 8, FONT_SIZE_6PT, th_text, s);
    y += 12;

    th_textL(4, y + 8, FONT_SIZE_6PT, th_dim, "peak");
    lit = (uint8_t) ((snap.peak * 16) / 2048);
    if(lit > 16) lit = 16;
    th_segBar(30, y + 1, CONFIG_SCREEN_WIDTH - 66, 7, 16, lit, true, th_color());
    snprintf(s, sizeof(s), "%u", snap.peak);
    th_textR(CONFIG_SCREEN_WIDTH - 4, y + 8, FONT_SIZE_6PT, th_text, s);
    y += 14;

    snprintf(s, sizeof(s), "dc %u", snap.dc);
    th_textL(4, y + 8, FONT_SIZE_6PT, th_text, s);
    snprintf(s, sizeof(s), "clip %u%%", snap.clip);
    th_textR(CONFIG_SCREEN_WIDTH - 4, y + 8, FONT_SIZE_6PT, snap.clip ? th_alert : th_text, s);
    y += 13;

    uint8_t g = last_state.settings.sarsat_gain;
    snprintf(s, sizeof(s), "gain %u", g);
    th_textL(4, y + 9, FONT_SIZE_8PT, th_amber, s);
    th_segBar(58, y + 3, CONFIG_SCREEN_WIDTH - 62, 7, 15, g, false, th_amber);
    y += 15;

    const char *v; color_t c;
    int off = (int) snap.dc - 2048;
    if(snap.clip > 0)               { v = "CLIPPING: lower gain";  c = th_alert; }
    else if((off > 700) || (off < -700)) { v = "ADC bias, check tap"; c = th_alert; }
    else if(snap.rms < 40)          { v = "too weak: raise gain";  c = th_amber; }
    else                            { v = "OK level";              c = th_ok;    }
    th_textC(CONFIG_SCREEN_WIDTH / 2, y + 8, FONT_SIZE_6PT, c, v);
    th_hint("volume max, hiss", "^v:gain  5");
}

static void drawSstv(ui_state_t *ui)
{
    const sstv_view_t *v = sstv_getView();
    if((v->pix != NULL) && (v->lines > 0))
    {
        point_t o = {0, 0};
        gfx_drawImage565(o, SSTV_VIEW_W, SSTV_VIEW_H, v->pix);
        if(ui->dec_view == 0)
        {
            /* status chip over the picture */
            th_chip(2, 2, 11, FONT_SIZE_6PT, th_panel, th_color(), snap.status);
            if(v->inProgress && (v->srcHeight != 0))
            {
                uint32_t oy = ((uint32_t) (v->srcLine + 1) * SSTV_VIEW_H) / v->srcHeight;
                if(oy < SSTV_VIEW_H)
                {
                    point_t m = {0, (int16_t) oy};
                    gfx_drawRect(m, SSTV_VIEW_W, 1, th_amber, true);
                }
            }
        }
        return;
    }

    drawHeader(_ui_modeDef(DEC_SSTV));
    if(v->pix == NULL)
        th_textC(CONFIG_SCREEN_WIDTH / 2, 70, FONT_SIZE_8PT, th_alert, "Out of memory");
    else
        drawListening();
    th_hint("Martin Scottie PD Robot", "EXIT");
}

/*
 * ISM band scan: band scope of the 70 channels (peak hold dim, live level
 * bright), cursor on the channel tuned, magenta marks over the channels that
 * gave valid frames, sweep time or the channel the scan stopped on, the
 * last valid frame.
 */
static void drawIsmScan(ui_state_t *ui, const ismscan_t *sc)
{
    (void) ui;
    const int16_t x0 = 10, top = BODY_Y + 4, h = 30;     /* bars: top .. top+h */
    const int16_t base = top + h;
    static const color_t magenta = {255, 43, 214, 255};

    th_panel_(2, BODY_Y, CONFIG_SCREEN_WIDTH - 4, 52, th_panel, th_edge, true);
    for(int i = 0; i < ISMSCAN_N; i++)
    {
        int16_t x = (int16_t) (x0 + i * 2);
        int pk = sc->peak[i], lv = sc->lvl[i];
        int hp = ((pk + 128) * h) / 80, hl = ((lv + 128) * h) / 80;
        if(hp < 0) hp = 0;
        if(hp > h) hp = h;
        if(hl < 0) hl = 0;
        if(hl > h) hl = h;
        if(hp > 0)
        {
            point_t p = {x, (int16_t) (base - hp)};
            gfx_drawRect(p, 2, (uint16_t) hp, th_mix(th_bg, th_color(), 170), true);
        }
        if(hl > 0)
        {
            point_t p = {x, (int16_t) (base - hl)};
            gfx_drawRect(p, 2, (uint16_t) hl, th_meterColor((uint8_t) ((hl * 12) / h), 13), true);
        }
        if(sc->hits[i] > 0)
        {
            point_t p = {x, (int16_t) (top - 3)};
            gfx_drawRect(p, 2, 2, magenta, true);
        }
    }
    /* channel tuned */
    point_t c = {(int16_t) (x0 + sc->cur * 2 - 1), (int16_t) (base + 1)};
    gfx_drawRect(c, 4, 2, sc->dwell ? th_amber : th_text, true);
    /* band edges and the usual 433.92 MHz channel */
    int16_t x92 = (int16_t) (x0 + ((433920000u - ISMSCAN_F0) / ISMSCAN_STEP) * 2);
    point_t t = {x92, (int16_t) (base + 3)};
    gfx_drawRect(t, 1, 2, th_dim, true);
    th_textL(4, base + 10, FONT_SIZE_5PT, th_dim, "433.05");
    th_textC((int16_t) (x92 + 1), base + 10, FONT_SIZE_5PT, th_dim, "433.92");
    th_textR(CONFIG_SCREEN_WIDTH - 4, base + 10, FONT_SIZE_5PT, th_dim, "434.78");

    char s[32];
    int16_t y = BODY_Y + 62;
    if(sc->dwell)
    {
        uint32_t f = ismscan_freq(sc->cur);
        snprintf(s, sizeof(s), "STOP %lu.%03lu  %d dBm", (unsigned long) (f / 1000000u),
                 (unsigned long) ((f % 1000000u) / 1000u), (int) last_state.rssi);
        th_textL(4, y, FONT_SIZE_6PT, th_amber, s);
    }
    else
    {
        snprintf(s, sizeof(s), "SCAN  %u.%u s / sweep", sc->sweepMs / 1000, (sc->sweepMs % 1000) / 100);
        th_textL(4, y, FONT_SIZE_6PT, th_color(), s);
    }

    /* last valid frame */
    y += 11;
    if(snap.n > 0)
        th_textL(4, y, FONT_SIZE_6PT, th_text, snap.e[0].line[0]);
    if(sc->lastValid != 0)
    {
        snprintf(s, sizeof(s), "%lu.%03lu", (unsigned long) (sc->lastValid / 1000000u),
                 (unsigned long) ((sc->lastValid % 1000000u) / 1000u));
        th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, magenta, s);
    }
    th_hint("*:stop, keep last", "MENU 5");
}

void _ui_drawDecoder(ui_state_t *ui)
{
    declog_get(&snap);
    gfx_clearScreen();
    th_setColor(th_modeColor(ui->dec_kind));

    long long now = getTick();
    if(snap.seq != ui->dec_seq)
    {
        ui->dec_seq = snap.seq;
        ui->dec_scroll = 0;                       /* show the newest entry */
        ui->sarsat_flash_until = now + 1000;
    }
    bool flash = (now < ui->sarsat_flash_until);

    if(ui->dec_kind == DEC_SSTV)
    {
        drawSstv(ui);
        return;
    }

    const modeDef_t *m = _ui_modeDef(ui->dec_kind);

    if(ui->dec_view == 2 && snap.n > 0)
    {
        th_statusBar(m->name, false);
        drawDetail(ui);
        return;
    }

    /* ISM band scan */
    ismscan_t sc;
    hdrFreq = 0;
    if(ui->dec_kind == DEC_ISM)
    {
        ismscan_get(&sc);
        if(sc.active && (ui->dec_view == 0))
        {
            hdrFreq = ismscan_freq(sc.cur);
            drawHeader(m);
            hdrFreq = 0;
            drawIsmScan(ui, &sc);
            return;
        }
    }

    drawHeader(m);
    if(snap.noMemory)
    {
        th_textC(CONFIG_SCREEN_WIDTH / 2, 74, FONT_SIZE_8PT, th_alert, "Out of memory");
        th_hint(NULL, "EXIT");
        return;
    }
    if(ui->dec_view == 1)
    {
        drawLevel();
        return;
    }
    if(snap.n == 0)
    {
        drawListening();
        th_hint(m->descr, (ui->dec_kind == DEC_ISM) ? "*:scan 5:level" : "5:level");
        return;
    }
    drawList(ui, flash);
}
