/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ui_v6.c -- VFO frequency entry and category menu working like the UV-K5
 * F4HWN v6 firmware, drawn with the HUD theme (ui_theme.h).
 *
 * Frequency entry (v6 MAIN_Key_DIGITS): one frequency only, 6 digits
 * MHz.kHz. Each digit retunes the radio at once (missing digits read as 0),
 * the frequency is clamped to the bands and rounded to the step. The entry
 * ends on the 6th digit, on MENU, or 2.7 s after the last digit; EXIT
 * deletes the last digit and restores the starting frequency when none is
 * left. The TX frequency follows from the menu offset (TxODir / TxOffs).
 *
 * Menu (v6 MENU_CAT): categories, then the items of the category with their
 * value on the right. MENU edits the selected item (amber), UP/DOWN change
 * it, MENU confirms, EXIT cancels. Items that open a screen act on MENU.
 */
#include <stdio.h>
#include <math.h>
#include <string.h>
#include "ui/ui_default.h"
#include "ui/ui_theme.h"
#include "core/state.h"
#include "core/dcs.h"
#include "core/input.h"
#include "core/utils.h"
#include "interfaces/platform.h"
#include "interfaces/delays.h"
#include "interfaces/display.h"
#include "rtx/rtx.h"
#include "rtx/decoders.h"
#include "core/voicePrompts.h"
#include "ui/ui_icons_data.h"
#include "protocols/DMR/ambe.h"
#include "protocols/DMR/dmr_rx.h"

extern const char *display_timer_values[];
#if defined(PLATFORM_DM1701) || defined(PLATFORM_MDUV3x0)
uint8_t audio_getDacReg(void);
#endif

#define V6_DIGITS        6
#define V6_INPUT_TIMEOUT 2700       /* ms, v6: key_input_timeout / 3     */

/* ------------------------------------------------------------------------
 * Frequency helpers
 * --------------------------------------------------------------------- */

static freq_t clampToBands(freq_t f)
{
    const hwInfo_t *hw = platform_getHwInfo();
    freq_t vmin = (freq_t) hw->vhf_minFreq * 1000000u;
    freq_t vmax = (freq_t) hw->vhf_maxFreq * 1000000u;
    freq_t umin = (freq_t) hw->uhf_minFreq * 1000000u;
    freq_t umax = (freq_t) hw->uhf_maxFreq * 1000000u;

    if(hw->vhf_band && hw->uhf_band)
    {
        if(f < vmin) return vmin;
        if((f > vmax) && (f < umin)) return ((f - vmax) < (umin - f)) ? vmax : umin;
        if(f > umax) return umax;
        return f;
    }
    if(hw->uhf_band)
    {
        if(f < umin) return umin;
        if(f > umax) return umax;
        return f;
    }
    if(f < vmin) return vmin;
    if(f > vmax) return vmax;
    return f;
}

static freq_t roundToStep(freq_t f)
{
    uint32_t st = freq_steps[state.step_index];
    if(st == 0) return f;
    freq_t r = ((f + st / 2) / st) * st;
    /* rounding up may cross a band edge: step back inside */
    if(!_ui_freqValid(r) && _ui_freqValid(r - st)) r -= st;
    return r;
}

/* The menu edits the VFO (offset kept in the settings, v6 style) unless it
 * was opened from a memory channel, where the channel's own TX is edited. */
static bool memContext = false;

static bool vfoMode(void)
{
    return !memContext;
}

/* TX = RX +/- offset in VFO mode (v6 RADIO_ApplyOffset). An offset landing
 * outside the bands blocks the transmission instead of silently going
 * simplex. */
void v6_updateVfoTx(void)
{
    freq_t rx = state.channel.rx_frequency;
    int64_t tx = rx;
    if(state.settings.vfo_shift == 1) tx += state.settings.vfo_offset;
    if(state.settings.vfo_shift == 2) tx -= state.settings.vfo_offset;

    if((tx > 0) && _ui_freqValid((freq_t) tx))
    {
        state.channel.tx_frequency = (freq_t) tx;
        state.channel.rx_only      = false;
    }
    else
    {
        state.channel.tx_frequency = rx;
        state.channel.rx_only      = true;
    }
}

/* ------------------------------------------------------------------------
 * Frequency entry
 * --------------------------------------------------------------------- */

static void inputApply(ui_state_t *ui, bool *sync_rtx)
{
    uint32_t khz = 0;
    for(uint8_t i = 0; i < V6_DIGITS; i++)
        khz = khz * 10 + ((i < ui->v6_ndigits) ? ui->v6_digits[i] : 0);

    freq_t f = clampToBands((freq_t) khz * 1000u);
    f = clampToBands(roundToStep(f));
    state.channel.rx_frequency = f;
    v6_updateVfoTx();
    *sync_rtx = true;
}

static void inputEnd(ui_state_t *ui)
{
    ui->v6_ndigits = 0;
    state.ui_screen = MAIN_VFO;
}

static void inputDigit(ui_state_t *ui, uint8_t digit, bool *sync_rtx)
{
    if(ui->v6_ndigits < V6_DIGITS)
        ui->v6_digits[ui->v6_ndigits++] = digit;
    ui->v6_last_digit = getTick();
    inputApply(ui, sync_rtx);
    if(ui->v6_ndigits >= V6_DIGITS)
        inputEnd(ui);
}

void v6_inputStart(ui_state_t *ui, uint8_t digit, bool *sync_rtx)
{
    ui->v6_backup_rx     = state.channel.rx_frequency;
    ui->v6_backup_tx     = state.channel.tx_frequency;
    ui->v6_backup_rxonly = state.channel.rx_only;
    ui->v6_ndigits       = 0;
    state.ui_screen      = MAIN_VFO_INPUT;
    inputDigit(ui, digit, sync_rtx);
}

void v6_inputKey(ui_state_t *ui, kbd_msg_t msg, bool *sync_rtx)
{
    if(msg.keys == 0) return;                       /* key release */

    if(input_isNumberPressed(msg))
    {
        if(!msg.long_press)
            inputDigit(ui, input_getPressedNumber(msg), sync_rtx);
    }
    else if(msg.keys & KEY_ENTER)
    {
        inputEnd(ui);
    }
    else if(msg.keys & KEY_ESC)
    {
        if(ui->v6_ndigits > 1)
        {
            ui->v6_ndigits--;
            ui->v6_last_digit = getTick();
            inputApply(ui, sync_rtx);
        }
        else
        {
            state.channel.rx_frequency = ui->v6_backup_rx;
            state.channel.tx_frequency = ui->v6_backup_tx;
            state.channel.rx_only      = ui->v6_backup_rxonly;
            *sync_rtx = true;
            inputEnd(ui);
        }
    }
    else if(msg.keys & (KEY_UP | KEY_DOWN))
    {
        inputEnd(ui);
    }
}

void v6_inputTick(ui_state_t *ui)
{
    if((state.ui_screen == MAIN_VFO_INPUT) &&
       ((getTick() - ui->v6_last_digit) > V6_INPUT_TIMEOUT))
        inputEnd(ui);
}

/* ------------------------------------------------------------------------
 * Menu model
 * --------------------------------------------------------------------- */

enum v6Item
{
    V_STEP, V_POWER, V_RXCTCS, V_RXDCS, V_TXCTCS, V_TXDCS, V_TXODIR, V_TXOFFS,
    V_WN, V_CHLIST, V_BANKS,
    V_SQL,
    V_KF1S, V_KF1L, V_KMOS, V_KMOL, V_KF2S, V_KF2L,
    V_GAINRX, V_VOICE, V_DACTEST, V_POTREG, V_MICG,
    V_BLMAX, V_BLTIME, V_BATTXT, V_AFSPEC, V_BOOTNM,
    V_M_SARSAT, V_M_APRS, V_M_POCSAG, V_M_SONDE, V_M_SSTV, V_M_ISM, V_DECGAIN,
    V_APRSFM, V_APRSPOP, V_APRSBL,
    V_SYSINF, V_TIME, V_RESET, V_ABOUT,
    V_FRCALI, V_DBMV, V_DBMU, V_BATCAL, V_FLOCK, V_SQLMES, V_AMBE, V_M_DMR,
    V_DMRID, V_DMRTG, V_DMRCC, V_DMRTS, V_DMRCALL
};

/* DMR ID and destination: up to 8 digits typed, the radio ID range */
#define DMR_DIGITS 8
#define DMR_ID_MAX 16776415L
static bool isDigitItem(uint8_t id)
{
    return (id == V_DMRID) || (id == V_DMRTG);
}

typedef struct { const char *name; uint8_t id; } v6item_t;
typedef struct { const char *name; const v6item_t *items; uint8_t n; } v6cat_t;

static const v6item_t catChannels[] =
{
    {"Step",   V_STEP},   {"Power",  V_POWER},
    {"RxCTCS", V_RXCTCS}, {"RxDCS",  V_RXDCS},
    {"TxCTCS", V_TXCTCS}, {"TxDCS",  V_TXDCS},
    {"TxODir", V_TXODIR}, {"TxOffs", V_TXOFFS},
    {"W/N",    V_WN},     {"ChList", V_CHLIST},
    {"Banks",  V_BANKS},
};
static const v6item_t catRadio[]   =
{
    {"Sql", V_SQL},
    {"F1Shrt", V_KF1S}, {"F1Long", V_KF1L}, {"MoShrt", V_KMOS},
    {"MoLong", V_KMOL}, {"F2Shrt", V_KF2S}, {"F2Long", V_KF2L},
};
static const v6item_t catAudio[]   =
{
    {"Gain RX", V_GAINRX}, {"Mic", V_MICG}, {"Voice", V_VOICE},
    {"Gain dec", V_DECGAIN}, {"DAC test", V_DACTEST},
    {"Pot/reg", V_POTREG},
};
static const v6item_t catDisplay[] =
{
    {"BLMax", V_BLMAX}, {"BLTime", V_BLTIME}, {"BatTxt", V_BATTXT},
    {"Spectre", V_AFSPEC}, {"BootNm", V_BOOTNM},
};
static const v6item_t catModes[]   =
{
    {"SARSAT", V_M_SARSAT}, {"APRS", V_M_APRS}, {"POCSAG", V_M_POCSAG},
    {"Sonde", V_M_SONDE},   {"SSTV", V_M_SSTV}, {"ISM 433", V_M_ISM},
    {"DMR RX", V_M_DMR},
    {"DMR ID", V_DMRID},    {"DMR TG", V_DMRTG}, {"DMR CC", V_DMRCC},
    {"DMR TS", V_DMRTS},    {"Call",   V_DMRCALL},
    {"AprsFM", V_APRSFM},   {"AprsPop", V_APRSPOP}, {"AprsBL", V_APRSBL},
};
static const v6item_t catService[] =
{
    {"SysInf", V_SYSINF},
#ifdef CONFIG_RTC
    {"Time", V_TIME},
#endif
    {"FrCali", V_FRCALI}, {"DbmVHF", V_DBMV}, {"DbmUHF", V_DBMU},
    {"BatCal", V_BATCAL}, {"F Lock", V_FLOCK}, {"SqlMes", V_SQLMES},
    {"AMBE", V_AMBE}, {"Reset", V_RESET}, {"About", V_ABOUT},
};

#define NITEMS(a) ((uint8_t) (sizeof(a) / sizeof((a)[0])))

/*
 * Colour of each setting tile, from what it acts on rather than from its
 * category, so that a page is never all one colour: tuning cyan, TX orange
 * shades, RX green shades, memories blue, brightness yellow, battery lime,
 * VHF green and UHF violet as on the VFO screen, each decoder in its mode
 * colour, reset red.
 */
static color_t itemColor(uint8_t id)
{
    switch(id)
    {
        case V_STEP:     return th_rgb(  0, 224, 255);
        case V_POWER:    return th_rgb(255,  80,  60);
        case V_RXCTCS:   return th_rgb( 40, 255, 120);
        case V_RXDCS:    return th_rgb(  0, 230, 190);
        case V_TXCTCS:   return th_rgb(255, 176,   0);
        case V_TXDCS:    return th_rgb(255, 130,  40);
        case V_TXODIR:   return th_rgb(255,  90, 200);
        case V_TXOFFS:   return th_rgb(180, 130, 255);
        case V_WN:       return th_rgb( 90, 190, 255);
        case V_CHLIST:   return th_rgb(170, 255,  60);
        case V_BANKS:    return th_rgb( 80, 130, 255);
        case V_SQL:      return th_rgb( 40, 255, 120);
        case V_KF1S:     return th_rgb(  0, 224, 255);
        case V_KF1L:     return th_rgb( 90, 150, 255);
        case V_KMOS:     return th_rgb(255, 176,   0);
        case V_KMOL:     return th_rgb(255, 120,  40);
        case V_KF2S:     return th_rgb(255,  90, 200);
        case V_KF2L:     return th_rgb(180, 130, 255);
        case V_GAINRX:   return th_rgb( 40, 255, 120);
        case V_MICG:     return th_rgb(255,  80,  60);
        case V_VOICE:    return th_rgb(255, 176,   0);
        case V_DECGAIN:  return th_rgb(255,  90, 200);
        case V_DACTEST:  return th_rgb(  0, 224, 255);
        case V_POTREG:   return th_rgb(255, 130,  40);
        case V_BLMAX:    return th_rgb(255, 225,  40);
        case V_BLTIME:   return th_rgb(  0, 224, 255);
        case V_BATTXT:   return th_rgb(170, 255,  60);
        case V_AFSPEC:   return th_rgb(255,  90, 200);
        case V_BOOTNM:   return th_rgb(240, 250, 255);
        case V_M_SARSAT: return th_modeColor(DEC_SARSAT);
        case V_M_APRS:   return th_modeColor(DEC_APRS);
        case V_M_POCSAG: return th_modeColor(DEC_POCSAG);
        case V_M_SONDE:  return th_modeColor(DEC_SONDE);
        case V_M_SSTV:   return th_modeColor(DEC_SSTV);
        case V_M_ISM:    return th_modeColor(DEC_ISM);
        case V_M_DMR:    return th_rgb(255, 150,  40);
        case V_DMRID:    return th_rgb(255, 176,   0);
        case V_DMRTG:    return th_rgb(  0, 224, 255);
        case V_DMRCC:    return th_rgb( 40, 255, 120);
        case V_DMRTS:    return th_rgb(255,  90, 200);
        case V_DMRCALL:  return th_rgb(180, 130, 255);
        case V_APRSFM:   return th_rgb(255, 120, 220);
        case V_APRSPOP:  return th_rgb( 90, 190, 255);
        case V_APRSBL:   return th_rgb(255, 225,  40);
        case V_SYSINF:   return th_rgb(150, 210, 255);
        case V_TIME:     return th_rgb(  0, 224, 255);
        case V_FRCALI:   return th_rgb(255, 176,   0);
        case V_DBMV:     return th_rgb( 60, 255, 150);
        case V_DBMU:     return th_rgb(190, 140, 255);
        case V_BATCAL:   return th_rgb(170, 255,  60);
        case V_FLOCK:    return th_rgb(255,  80,  60);
        case V_SQLMES:   return th_rgb(  0, 230, 190);
        case V_AMBE:     return th_rgb(255, 150,  40);
        case V_RESET:    return th_rgb(255,  50,  70);
        case V_ABOUT:    return th_rgb(200, 215, 235);
        default:         return th_accent;
    }
}

static const v6cat_t cats[] =
{
    {"Channels", catChannels, NITEMS(catChannels)},
    {"Radio",    catRadio,    NITEMS(catRadio)},
    {"Audio",    catAudio,    NITEMS(catAudio)},
    {"Display",  catDisplay,  NITEMS(catDisplay)},
    {"Modes",    catModes,    NITEMS(catModes)},
    {"Service",  catService,  NITEMS(catService)},
};
#define NCATS NITEMS(cats)

static const uint32_t powerLevels[3] = {1000, 2500, 5000};

static void itemIcon(uint8_t id, const uint32_t **a, const uint32_t **b)
{
    switch(id)
    {
        case V_STEP:     *a = icon_step_a;     *b = icon_step_b;     break;
        case V_POWER:    *a = icon_power_a;    *b = icon_power_b;    break;
        case V_RXCTCS:   *a = icon_rxctcs_a;   *b = icon_rxctcs_b;   break;
        case V_RXDCS:    *a = icon_rxdcs_a;    *b = icon_rxdcs_b;    break;
        case V_TXCTCS:   *a = icon_txctcs_a;   *b = icon_txctcs_b;   break;
        case V_TXDCS:    *a = icon_txdcs_a;    *b = icon_txdcs_b;    break;
        case V_TXODIR:   *a = icon_txodir_a;   *b = icon_txodir_b;   break;
        case V_TXOFFS:   *a = icon_txoffs_a;   *b = icon_txoffs_b;   break;
        case V_WN:       *a = icon_wn_a;       *b = icon_wn_b;       break;
        case V_CHLIST:   *a = icon_chlist_a;   *b = icon_chlist_b;   break;
        case V_BANKS:    *a = icon_banks_a;    *b = icon_banks_b;    break;
        case V_SQL:      *a = icon_sql_a;      *b = icon_sql_b;      break;
        case V_KF1S: case V_KF1L: case V_KMOS:
        case V_KMOL: case V_KF2S: case V_KF2L:
                         *a = icon_sidekey_a;  *b = icon_sidekey_b;  break;
        case V_GAINRX:   *a = icon_gainrx_a;   *b = icon_gainrx_b;   break;
        case V_MICG:     *a = icon_mic_a;      *b = icon_mic_b;      break;
        case V_VOICE:    *a = icon_voice_a;    *b = icon_voice_b;    break;
        case V_DACTEST:  *a = icon_dactest_a;  *b = icon_dactest_b;  break;
        case V_POTREG:   *a = icon_potreg_a;   *b = icon_potreg_b;   break;
        case V_DECGAIN:  *a = icon_gaindec_a;  *b = icon_gaindec_b;  break;
        case V_BLMAX:    *a = icon_blmax_a;    *b = icon_blmax_b;    break;
        case V_BLTIME:   *a = icon_bltime_a;   *b = icon_bltime_b;   break;
        case V_BATTXT:   *a = icon_battxt_a;   *b = icon_battxt_b;   break;
        case V_AFSPEC:   *a = icon_afspec_a;   *b = icon_afspec_b;   break;
        case V_BOOTNM:   *a = icon_bootnm_a;   *b = icon_bootnm_b;   break;
        case V_M_SARSAT: *a = icon_sarsat_a;   *b = icon_sarsat_b;   break;
        case V_M_APRS:   *a = icon_aprs_a;     *b = icon_aprs_b;     break;
        case V_APRSFM:   *a = icon_aprs_a;     *b = icon_aprs_b;     break;
        case V_APRSPOP:  *a = icon_bltime_a;   *b = icon_bltime_b;   break;
        case V_APRSBL:   *a = icon_bltime_a;   *b = icon_bltime_b;   break;
        case V_M_POCSAG: *a = icon_pocsag_a;   *b = icon_pocsag_b;   break;
        case V_M_SONDE:  *a = icon_sonde_a;    *b = icon_sonde_b;    break;
        case V_M_SSTV:   *a = icon_sstv_a;     *b = icon_sstv_b;     break;
        case V_M_ISM:    *a = icon_ism_a;      *b = icon_ism_b;      break;
        case V_M_DMR:    *a = icon_mic_a;      *b = icon_mic_b;      break;
        case V_DMRID:    *a = icon_sysinf_a;   *b = icon_sysinf_b;   break;
        case V_DMRTG:    *a = icon_banks_a;    *b = icon_banks_b;    break;
        case V_DMRCC:    *a = icon_rxdcs_a;    *b = icon_rxdcs_b;    break;
        case V_DMRTS:    *a = icon_bltime_a;   *b = icon_bltime_b;   break;
        case V_DMRCALL:  *a = icon_voice_a;    *b = icon_voice_b;    break;
        case V_SYSINF:   *a = icon_sysinf_a;   *b = icon_sysinf_b;   break;
        case V_TIME:     *a = icon_time_a;     *b = icon_time_b;     break;
        case V_RESET:    *a = icon_reset_a;    *b = icon_reset_b;    break;
        case V_FRCALI:   *a = icon_frcali_a;   *b = icon_frcali_b;   break;
        case V_DBMV: case V_DBMU: *a = icon_dbmcal_a; *b = icon_dbmcal_b; break;
        case V_BATCAL:   *a = icon_batcal_a;   *b = icon_batcal_b;   break;
        case V_FLOCK:    *a = icon_flock_a;    *b = icon_flock_b;    break;
        case V_SQLMES:   *a = icon_sqlmes_a;   *b = icon_sqlmes_b;   break;
        case V_AMBE:     *a = icon_mic_a;      *b = icon_mic_b;      break;
        default:         *a = icon_about_a;    *b = icon_about_b;    break;
    }
}

static bool isAction(uint8_t id)
{
    switch(id)
    {
        case V_CHLIST: case V_BANKS: case V_SYSINF: case V_TIME:
        case V_RESET: case V_ABOUT: case V_POTREG: case V_SQLMES: case V_BOOTNM:
        case V_AMBE:
        case V_M_SARSAT: case V_M_APRS: case V_M_POCSAG:
        case V_M_SONDE: case V_M_SSTV: case V_M_ISM: case V_M_DMR:
            return true;
        default:
            return false;
    }
}

/* Items applied while the value is changed (EXIT restores the original) */
static bool isLive(uint8_t id)
{
    return (id == V_BLMAX) || (id == V_GAINRX) || (id == V_DACTEST) ||
           (id == V_DECGAIN) || (id == V_SQL) || (id == V_FRCALI) ||
           (id == V_DBMV) || (id == V_DBMU) || (id == V_BATCAL);
}

static int32_t offsetNow(void)
{
    int64_t d = (int64_t) state.channel.tx_frequency - (int64_t) state.channel.rx_frequency;
    return (int32_t) ((d < 0) ? -d : d);
}

static int32_t itemGet(uint8_t id)
{
    const fmInfo_t *fm = &state.channel.fm;
    switch(id)
    {
        case V_KF1S: case V_KF1L: case V_KMOS:
        case V_KMOL: case V_KF2S: case V_KF2L:
            return ui_keyFn((uint8_t) (id - V_KF1S));
        case V_STEP:   return state.step_index;
        case V_POWER:  return (state.channel.power >= 4000) ? 2 :
                              (state.channel.power >= 2000) ? 1 : 0;
        case V_RXCTCS: return (fm->rxToneEn && !fm->rxDcs) ? fm->rxTone + 1 : 0;
        case V_RXDCS:  return fm->rxDcs;
        case V_TXCTCS: return (fm->txToneEn && !fm->txDcs) ? fm->txTone + 1 : 0;
        case V_TXDCS:  return fm->txDcs;
        case V_TXODIR:
            if(vfoMode()) return state.settings.vfo_shift;
            if(state.channel.tx_frequency > state.channel.rx_frequency) return 1;
            if(state.channel.tx_frequency < state.channel.rx_frequency) return 2;
            return 0;
        case V_TXOFFS: return vfoMode() ? (int32_t) state.settings.vfo_offset : offsetNow();
        case V_WN:     return (state.channel.bandwidth == BW_12_5) ? 1 : 0;
        case V_SQL:    return state.settings.sqlLevel;
        case V_GAINRX: return 15 - ((state.settings.audio_atten > 15) ? 15 : state.settings.audio_atten);
        case V_MICG:   return state.settings.mic_gain;
        case V_VOICE:  return state.settings.vpLevel;
        case V_DACTEST:return state.settings.dac_test;
        case V_BLMAX:  return state.settings.brightness;
        case V_BLTIME: return state.settings.display_timer;
        case V_BATTXT: return state.settings.showBatteryIcon ? 1 : 0;
        case V_AFSPEC: return state.settings.afspec_off ? 0 : 1;
        case V_DECGAIN:return state.settings.sarsat_gain;
        case V_FRCALI: return state.settings.freq_cal;
        case V_DBMV:   return state.settings.rssi_cal_vhf;
        case V_DBMU:   return state.settings.rssi_cal_uhf;
        case V_BATCAL: return state.settings.bat_cal;
        case V_FLOCK:  return state.settings.tx_lock;
        case V_APRSFM: return state.settings.aprs_fm_off ? 0 : 1;
        case V_APRSPOP:return (state.settings.aprs_popup < APRS_POP_N) ? state.settings.aprs_popup : 0;
        case V_APRSBL: return state.settings.aprs_bl ? 1 : 0;
        case V_DMRID:  return (int32_t) dmr_cfgId(&state.settings);
        case V_DMRTG:  return (int32_t) dmr_cfgTg(&state.settings);
        case V_DMRCC:  return dmr_cfgCc(&state.settings);
        case V_DMRTS:  return dmr_cfgTs(&state.settings) - 1;
        case V_DMRCALL:return state.settings.dmr_call ? 1 : 0;
        default:       return 0;
    }
}

static void itemSet(uint8_t id, int32_t v, bool *sync_rtx)
{
    fmInfo_t *fm = &state.channel.fm;
    switch(id)
    {
        case V_KF1S: case V_KF1L: case V_KMOS:
        case V_KMOL: case V_KF2S: case V_KF2L:
            ui_setKeyFn((uint8_t) (id - V_KF1S), (uint8_t) v);
            break;
        case V_STEP:
            state.step_index        = (uint8_t) v;
            state.settings.vfo_step = (uint8_t) v;
            break;
        case V_POWER:
            state.channel.power = powerLevels[v];
            *sync_rtx = true;
            break;
        case V_RXCTCS:
            if(v == 0) fm->rxToneEn = 0;
            else { fm->rxToneEn = 1; fm->rxTone = (uint8_t) (v - 1); fm->rxDcs = 0; }
            *sync_rtx = true;
            break;
        case V_RXDCS:
            fm->rxDcs = (uint8_t) v;
            if(v != 0) fm->rxToneEn = 0;
            *sync_rtx = true;
            break;
        case V_TXCTCS:
            if(v == 0) fm->txToneEn = 0;
            else { fm->txToneEn = 1; fm->txTone = (uint8_t) (v - 1); fm->txDcs = 0; }
            *sync_rtx = true;
            break;
        case V_TXDCS:
            fm->txDcs = (uint8_t) v;
            if(v != 0) fm->txToneEn = 0;
            *sync_rtx = true;
            break;
        case V_TXODIR:
            if(vfoMode())
            {
                state.settings.vfo_shift = (uint8_t) v;
                v6_updateVfoTx();
            }
            else
            {
                int32_t off = offsetNow();
                if(off == 0) off = (int32_t) state.settings.vfo_offset;
                int64_t tx = state.channel.rx_frequency;
                if(v == 1) tx += off;
                if(v == 2) tx -= off;
                if((tx > 0) && _ui_freqValid((freq_t) tx))
                    state.channel.tx_frequency = (freq_t) tx;
            }
            *sync_rtx = true;
            break;
        case V_TXOFFS:
            if(vfoMode())
            {
                state.settings.vfo_offset = (uint32_t) v;
                v6_updateVfoTx();
            }
            else
            {
                bool minus = state.channel.tx_frequency < state.channel.rx_frequency;
                int64_t tx = (int64_t) state.channel.rx_frequency + (minus ? -v : v);
                if((tx > 0) && _ui_freqValid((freq_t) tx))
                    state.channel.tx_frequency = (freq_t) tx;
            }
            *sync_rtx = true;
            break;
        case V_WN:
            state.channel.bandwidth = v ? BW_12_5 : BW_25;
            *sync_rtx = true;
            break;
        case V_SQL:
            state.settings.sqlLevel = (uint8_t) v;
            *sync_rtx = true;
            break;
        case V_GAINRX:
            state.settings.audio_atten = (uint8_t) (15 - v);
            *sync_rtx = true;
            break;
        case V_MICG:
            state.settings.mic_gain = (int8_t) v;
            *sync_rtx = true;
            break;
        case V_VOICE:
            state.settings.vpLevel = (uint8_t) v;
            break;
        case V_DACTEST:
            state.settings.dac_test = (uint8_t) v;
            break;
        case V_BLMAX:
            state.settings.brightness = (uint8_t) v;
            display_setBacklightLevel(state.settings.brightness);
            break;
        case V_BLTIME:
            state.settings.display_timer = (uint8_t) v;
            break;
        case V_BATTXT:
            state.settings.showBatteryIcon = (v != 0);
            break;
        case V_AFSPEC:
            state.settings.afspec_off = v ? 0 : 1;
            *sync_rtx = true;
            break;
        case V_DECGAIN:
            state.settings.sarsat_gain = (uint8_t) v;
            *sync_rtx = true;
            break;
        case V_FRCALI:
            state.settings.freq_cal = (int16_t) v;
            *sync_rtx = true;
            break;
        case V_DBMV:
            state.settings.rssi_cal_vhf = (int8_t) v;
            *sync_rtx = true;
            break;
        case V_DBMU:
            state.settings.rssi_cal_uhf = (int8_t) v;
            *sync_rtx = true;
            break;
        case V_BATCAL:
        {
            /* shift the filtered reading at once, the next samples follow */
            int16_t d = (int16_t) ((v - state.settings.bat_cal) * 10);
            state.settings.bat_cal = (int8_t) v;
            state.v_bat = (uint16_t) ((int32_t) state.v_bat + d);
            break;
        }
        case V_DMRID:
            dmr_put24(state.settings.dmr_id, (uint32_t) v);
            break;
        case V_DMRTG:
            dmr_put24(state.settings.dmr_tg, (uint32_t) ((v < 1) ? 9 : v));
            break;
        case V_DMRCC:
            state.settings.dmr_cc = (uint8_t) ((v & 0x0F) + 1);
            dmrrx_setCc((uint8_t) v);
            break;
        case V_DMRTS:
            state.settings.dmr_ts = (uint8_t) (v ? 1 : 0);
            break;
        case V_DMRCALL:
            state.settings.dmr_call = (uint8_t) (v ? 1 : 0);
            break;
        case V_FLOCK:
            state.settings.tx_lock = (uint8_t) v;
            *sync_rtx = true;
            break;
        case V_APRSFM:
            state.settings.aprs_fm_off = v ? 0 : 1;
            *sync_rtx = true;
            break;
        case V_APRSPOP:
            state.settings.aprs_popup = (uint8_t) v;
            break;
        case V_APRSBL:
            state.settings.aprs_bl = v ? 1 : 0;
            break;
        default:
            break;
    }
}

static void itemRange(uint8_t id, int32_t *lo, int32_t *hi, int32_t *step, bool *wrap)
{
    *step = 1; *wrap = true; *lo = 0;
    switch(id)
    {
        case V_STEP:   *hi = (int32_t) n_freq_steps - 1; break;
        case V_POWER:  *hi = 2; break;
        case V_RXCTCS: case V_TXCTCS: *hi = CTCSS_FREQ_NUM; break;
        case V_RXDCS:  case V_TXDCS:  *hi = DCS_SEL_MAX; break;
        case V_TXODIR: *hi = 2; break;
        case V_TXOFFS: *hi = 99990000; *step = (int32_t) freq_steps[state.step_index];
                       *wrap = false; break;
        case V_WN:     *hi = 1; break;
        case V_SQL:    *hi = 9; *wrap = false; break;   /* v6 range */
        case V_KF1S: case V_KF1L: case V_KMOS:
        case V_KMOL: case V_KF2S: case V_KF2L:
                       *hi = KF_COUNT - 1; break;
        case V_GAINRX: *hi = 15; *wrap = false; break;
        case V_MICG:   *lo = -9; *hi = 39; *step = 3; *wrap = false; break;   /* +36 dB absolute, register max */
        case V_VOICE:  *hi = vpHigh; break;
        case V_DACTEST:*hi = 0xFF; break;
        case V_BLMAX:  *lo = 5; *hi = 100; *step = 5; *wrap = false; break;
        case V_BLTIME: *hi = TIMER_1H; break;
        case V_BATTXT: *hi = 1; break;
        case V_AFSPEC: *hi = 1; break;
        case V_DECGAIN:*hi = 15; *wrap = false; break;
        case V_FRCALI: *lo = -200; *hi = 200; *wrap = false; break;    /* +-20.0 ppm */
        case V_DBMV: case V_DBMU: *lo = -40; *hi = 40; *wrap = false; break;
        case V_BATCAL: *lo = -100; *hi = 100; *wrap = false; break;   /* +-1.00 V */
        case V_FLOCK:  *hi = 1; break;
        case V_APRSFM: *hi = 1; break;
        case V_APRSPOP:*hi = APRS_POP_N - 1; break;
        case V_APRSBL: *hi = 1; break;
        case V_DMRID:  *hi = DMR_ID_MAX; *wrap = false; break;
        case V_DMRTG:  *lo = 1; *hi = DMR_ID_MAX; *wrap = false; break;
        case V_DMRCC:  *hi = 15; break;
        case V_DMRTS:  *hi = 1; break;
        case V_DMRCALL:*hi = 1; break;
        default:       *hi = 0; break;
    }
}

static int32_t itemStep(uint8_t id, int32_t v, int dir)
{
    if(id == V_DACTEST)
    {
        /* 0 (knob) then the raw register values 0x80 .. 0xFF */
        if(dir > 0) return (v == 0) ? 0x80 : (v >= 0xFF) ? 0 : v + 1;
        return (v == 0) ? 0xFF : (v <= 0x80) ? 0 : v - 1;
    }

    int32_t lo, hi, st; bool wrap;
    itemRange(id, &lo, &hi, &st, &wrap);
    v += dir * st;
    if(v > hi) v = wrap ? lo : hi;
    if(v < lo) v = wrap ? hi : lo;
    return v;
}

static void fmtFreqHz(uint32_t hz, char *buf, size_t len)
{
    snprintf(buf, len, "%lu.%05lu", (unsigned long) (hz / 1000000u),
             (unsigned long) ((hz % 1000000u) / 10u));
}

static void itemFormat(uint8_t id, int32_t v, char *buf, size_t len)
{
    static const char *const vpNames[] = {"OFF", "BEEP", "LOW", "MED", "HIGH"};
    switch(id)
    {
        case V_BOOTNM:
        {
            char n[BOOTNAME_LEN + 1];
            ui_bootName(n);
            snprintf(buf, len, "%s", n);
            break;
        }
        case V_KF1S: case V_KF1L: case V_KMOS:
        case V_KMOL: case V_KF2S: case V_KF2L:
            snprintf(buf, len, "%s", keyFnNames[(v >= 0 && v < KF_COUNT) ? v : 0]);
            break;
        case V_STEP:
        {
            uint32_t st = freq_steps[v];
            snprintf(buf, len, "%lu.%02lukHz", (unsigned long) (st / 1000),
                     (unsigned long) ((st % 1000) / 10));
            break;
        }
        case V_POWER:
            snprintf(buf, len, "%s", (v == 2) ? "H 5W" : (v == 1) ? "M 2.5W" : "L 1W");
            break;
        case V_RXCTCS: case V_TXCTCS:
            if(v == 0) snprintf(buf, len, "OFF");
            else snprintf(buf, len, "%u.%uHz", ctcss_tone[v - 1] / 10, ctcss_tone[v - 1] % 10);
            break;
        case V_RXDCS: case V_TXDCS:
            dcs_selName((uint8_t) v, buf, len);
            break;
        case V_TXODIR:
            snprintf(buf, len, "%s", (v == 1) ? "+" : (v == 2) ? "-" : "OFF");
            break;
        case V_TXOFFS:
            fmtFreqHz((uint32_t) v, buf, len);
            break;
        case V_WN:
            snprintf(buf, len, "%s", v ? "NARROW" : "WIDE");
            break;
        case V_SQL: case V_GAINRX: case V_DECGAIN:
            snprintf(buf, len, "%ld", (long) v);
            break;
        case V_MICG:
            snprintf(buf, len, "%+lddB", (long) v);
            break;
        case V_VOICE:
            snprintf(buf, len, "%s", vpNames[(v >= 0 && v <= 4) ? v : 0]);
            break;
        case V_DACTEST:
            if(v == 0) snprintf(buf, len, "knob");
            else snprintf(buf, len, "0x%02lX", (unsigned long) v);
            break;
        case V_POTREG:
            #if defined(PLATFORM_DM1701) || defined(PLATFORM_MDUV3x0)
            snprintf(buf, len, "%u / %02X", last_state.volume, audio_getDacReg());
            #else
            snprintf(buf, len, "%u", last_state.volume);
            #endif
            break;
        case V_BLMAX:
            snprintf(buf, len, "%ld%%", (long) v);
            break;
        case V_BLTIME:
            snprintf(buf, len, "%s", display_timer_values[(v >= 0 && v <= TIMER_1H) ? v : 0]);
            break;
        case V_BATTXT:
            snprintf(buf, len, "%s", v ? "PERCENT" : "VOLT+%");
            break;
        case V_AFSPEC:
            snprintf(buf, len, "%s", v ? "ON" : "OFF");
            break;
        case V_FRCALI:
        {
            int a = (v < 0) ? -v : v;
            snprintf(buf, len, "%s%d.%dppm", (v < 0) ? "-" : "+", a / 10, a % 10);
            break;
        }
        case V_DBMV: case V_DBMU:
            snprintf(buf, len, "%+lddB", (long) v);
            break;
        case V_BATCAL:
        {
            int a = (v < 0) ? -v : v;
            snprintf(buf, len, "%s%d.%02dV", (v < 0) ? "-" : "+", a / 100, a % 100);
            break;
        }
        case V_DMRID:
            if(v == 0) snprintf(buf, len, "----");
            else       snprintf(buf, len, "%ld", (long) v);
            break;
        case V_DMRTG:
            snprintf(buf, len, "%ld", (long) v);
            break;
        case V_DMRCC:
            snprintf(buf, len, "%ld", (long) v);
            break;
        case V_DMRTS:
            snprintf(buf, len, "TS%ld", (long) v + 1);
            break;
        case V_DMRCALL:
            snprintf(buf, len, "%s", v ? "Private" : "Group");
            break;
        case V_FLOCK:
            snprintf(buf, len, "%s", v ? "HAM" : "OFF");
            break;
        case V_APRSFM:
            snprintf(buf, len, "%s", v ? "ON" : "OFF");
            break;
        case V_APRSBL:
            snprintf(buf, len, "%s", v ? "RX" : "FRAME");
            break;
        case V_APRSPOP:
        {
            uint8_t t = aprsPopTimes[(v >= 0 && v < APRS_POP_N) ? v : 0];
            if(t == 0) snprintf(buf, len, "OFF");
            else       snprintf(buf, len, "%us", t);
            break;
        }
        case V_SQLMES:
            snprintf(buf, len, "N%u", last_state.noise);
            break;
        case V_AMBE:
            snprintf(buf, len, "%s", (ambe_status() == AMBE_OK) ? "OK" :
                                     (ambe_status() == AMBE_BAD) ? "BAD" : "none");
            break;
        case V_M_SARSAT: snprintf(buf, len, "406"); break;
        case V_M_APRS:   snprintf(buf, len, "144.800"); break;
        case V_M_POCSAG: snprintf(buf, len, "VFO"); break;
        case V_M_SONDE:  snprintf(buf, len, "400-406"); break;
        case V_M_SSTV:   snprintf(buf, len, "VFO"); break;
        case V_M_ISM:    snprintf(buf, len, "433.920"); break;
        case V_M_DMR:    snprintf(buf, len, "VFO"); break;
        default:
            buf[0] = '\0';
            break;
    }
}

static void itemAction(ui_state_t *ui, uint8_t id, bool *sync_rtx)
{
    ui->menu_selected = 0;
    switch(id)
    {
        case V_CHLIST: state.ui_screen = MENU_CHANNEL; break;
        case V_BANKS:  state.ui_screen = MENU_BANK;    break;
        case V_SYSINF: state.ui_screen = MENU_INFO;    break;
#ifdef CONFIG_RTC
        case V_TIME:   state.ui_screen = SETTINGS_TIMEDATE; break;
#endif
        case V_RESET:  state.ui_screen = SETTINGS_RESET2DEFAULTS; break;
        case V_ABOUT:  state.ui_screen = MENU_ABOUT;   break;
        case V_SQLMES: state.ui_screen = MENU_SQLMES;  break;
        case V_AMBE:   state.ui_screen = MENU_AMBE;    break;
        case V_BOOTNM:
            ui_bootName(ui->bn_buf);
            ui->bn_cur = (uint8_t) strlen(ui->bn_buf);
            if(ui->bn_cur >= BOOTNAME_LEN) ui->bn_cur = BOOTNAME_LEN - 1;
            ui->bn_key = 0;
            state.ui_screen = MENU_BOOTNAME;
            break;
        case V_M_SARSAT: _ui_openMode(DEC_SARSAT, sync_rtx); break;
        case V_M_APRS:   _ui_openMode(DEC_APRS,   sync_rtx); break;
        case V_M_POCSAG: _ui_openMode(DEC_POCSAG, sync_rtx); break;
        case V_M_SONDE:  _ui_openMode(DEC_SONDE,  sync_rtx); break;
        case V_M_SSTV:   _ui_openMode(DEC_SSTV,   sync_rtx); break;
        case V_M_ISM:    _ui_openMode(DEC_ISM,    sync_rtx); break;
        case V_M_DMR:
            /* the VFO frequency received in DMR until EXIT */
            dmrrx_setCc(dmr_cfgCc(&state.settings));
            state.dmr_test  = true;
            state.txDisable = false;        /* DMR transmission with the PTT */
            *sync_rtx       = true;
            state.ui_screen = MENU_DMRRX;
            break;
        default: break;
    }
}

/* ------------------------------------------------------------------------
 * Menu keys
 * --------------------------------------------------------------------- */

void v6_menuOpen(ui_state_t *ui)
{
    if(ui->v6_cat >= NCATS) ui->v6_cat = 0;
    ui->v6_level  = 0;
    ui->v6_edit   = false;
    ui->v6_numlen = 0;
    state.ui_screen = MENU_TOP;
}

static void editEnd(ui_state_t *ui, bool apply, bool *sync_rtx)
{
    uint8_t id = cats[ui->v6_cat].items[ui->v6_item].id;
    if(apply)
        itemSet(id, ui->v6_val, sync_rtx);
    else if(isLive(id))
        itemSet(id, ui->v6_orig, sync_rtx);
    ui->v6_edit   = false;
    ui->v6_numlen = 0;
}

void v6_menuKey(ui_state_t *ui, kbd_msg_t msg, bool *sync_rtx)
{
    memContext = (ui->last_main_state == MAIN_MEM);
    if(msg.keys == 0) return;
    const v6cat_t *cat = &cats[ui->v6_cat];
    bool up   = (msg.keys & (KEY_UP | KNOB_LEFT)) != 0;
    bool down = (msg.keys & (KEY_DOWN | KNOB_RIGHT)) != 0;

    if(ui->v6_level == 0)
    {
        if(msg.long_press && !(up || down)) return;
        if(up)   ui->v6_cat = (ui->v6_cat == 0) ? NCATS - 1 : ui->v6_cat - 1;
        if(down) ui->v6_cat = (ui->v6_cat + 1 >= NCATS) ? 0 : ui->v6_cat + 1;
        if(msg.keys & KEY_ENTER) { ui->v6_level = 1; ui->v6_item = 0; }
        if(msg.keys & KEY_ESC)   state.ui_screen = ui->last_main_state;
        /* 1..6 open a category directly */
        if(input_isNumberPressed(msg) && !msg.long_press)
        {
            uint8_t k = input_getPressedNumber(msg);
            if((k >= 1) && (k <= NCATS)) { ui->v6_cat = k - 1; ui->v6_level = 1; ui->v6_item = 0; }
        }
        return;
    }

    if(ui->v6_item >= cat->n) ui->v6_item = 0;
    uint8_t id = cat->items[ui->v6_item].id;

    if(ui->v6_edit)
    {
        if(up || down)
        {
            ui->v6_numlen = 0;
            ui->v6_val = itemStep(id, ui->v6_val, up ? +1 : -1);
            if(isLive(id)) itemSet(id, ui->v6_val, sync_rtx);
        }
        else if(isDigitItem(id) && input_isNumberPressed(msg) && !msg.long_press)
        {
            /* DMR ID / destination: digits from the left, ENTER confirms */
            if(ui->v6_numlen < DMR_DIGITS)
                ui->v6_num[ui->v6_numlen++] = input_getPressedNumber(msg);
            int64_t n = 0;
            for(uint8_t i = 0; i < ui->v6_numlen; i++) n = n * 10 + ui->v6_num[i];
            if(n > DMR_ID_MAX) n = DMR_ID_MAX;
            ui->v6_val = (int32_t) n;
        }
        else if((id == V_TXOFFS) && input_isNumberPressed(msg) && !msg.long_press)
        {
            /* v6 offset entry: DDD.DDD MHz, digits from the left */
            if(ui->v6_numlen < V6_DIGITS)
                ui->v6_num[ui->v6_numlen++] = input_getPressedNumber(msg);
            uint32_t khz = 0;
            for(uint8_t i = 0; i < V6_DIGITS; i++)
                khz = khz * 10 + ((i < ui->v6_numlen) ? ui->v6_num[i] : 0);
            ui->v6_val = (int32_t) (khz * 1000u);
            if(ui->v6_numlen >= V6_DIGITS) editEnd(ui, true, sync_rtx);
        }
        else if(msg.keys & KEY_ENTER)
        {
            editEnd(ui, true, sync_rtx);
        }
        else if(msg.keys & KEY_ESC)
        {
            if(isDigitItem(id) && (ui->v6_numlen > 0))
            {
                ui->v6_numlen--;
                int64_t n = 0;
                for(uint8_t i = 0; i < ui->v6_numlen; i++) n = n * 10 + ui->v6_num[i];
                ui->v6_val = (ui->v6_numlen > 0) ? (int32_t) n : ui->v6_orig;
            }
            else if((id == V_TXOFFS) && (ui->v6_numlen > 0))
            {
                ui->v6_numlen--;
                uint32_t khz = 0;
                for(uint8_t i = 0; i < V6_DIGITS; i++)
                    khz = khz * 10 + ((i < ui->v6_numlen) ? ui->v6_num[i] : 0);
                ui->v6_val = (ui->v6_numlen > 0) ? (int32_t) (khz * 1000u) : ui->v6_orig;
            }
            else
                editEnd(ui, false, sync_rtx);
        }
        return;
    }

    if(up)   ui->v6_item = (ui->v6_item == 0) ? cat->n - 1 : ui->v6_item - 1;
    if(down) ui->v6_item = (ui->v6_item + 1 >= cat->n) ? 0 : ui->v6_item + 1;
    if(msg.long_press) return;

    if(msg.keys & KEY_ENTER)
    {
        if(isAction(id))
            itemAction(ui, id, sync_rtx);
        else
        {
            ui->v6_edit   = true;
            ui->v6_val    = itemGet(id);
            ui->v6_orig   = ui->v6_val;
            ui->v6_numlen = 0;
        }
    }
    else if(msg.keys & KEY_ESC)
    {
        ui->v6_level = 0;
    }
}

/* ------------------------------------------------------------------------
 * Menu drawing
 * --------------------------------------------------------------------- */




void v6_menuDraw(ui_state_t *ui)
{
    char v[24], pos[28], title[12];
    memContext = (ui->last_main_state == MAIN_MEM);
    gfx_clearScreen();

    if(ui->v6_cat >= NCATS) ui->v6_cat = 0;
    const v6cat_t *cat = &cats[ui->v6_cat];

    if(ui->v6_level == 0)
    {
        /* icon grid of the categories */
        static const uint32_t *const ia[NCATS] = { icon_channels_a, icon_radio_a, icon_audio_a,
                                                   icon_display_a, icon_modes_a, icon_service_a };
        static const uint32_t *const ib[NCATS] = { icon_channels_b, icon_radio_b, icon_audio_b,
                                                   icon_display_b, icon_modes_b, icon_service_b };
        th_setColor(th_catColor(ui->v6_cat));
        th_statusBar("MENU", false);
        for(uint8_t c = 0; c < NCATS; c++)
            th_iconCellC(c, c == ui->v6_cat, ia[c], ib[c], cats[c].name, th_catColor(c));
        snprintf(pos, sizeof(pos), "%u items", cats[ui->v6_cat].n);
        th_hint(pos, "^v 1-6  MENU");
        return;
    }

    /* status bar title: category name in capitals, like the v6 */
    size_t i = 0;
    for(; cat->name[i] && i < sizeof(title) - 1; i++)
        title[i] = (cat->name[i] >= 'a' && cat->name[i] <= 'z') ? cat->name[i] - 32 : cat->name[i];
    title[i] = '\0';
    th_setColor(th_catColor(ui->v6_cat));
    th_statusBar(title, false);

    /* tiles: six per page, icon + name + short value */
    if(ui->v6_item >= cat->n) ui->v6_item = 0;
    uint8_t page  = ui->v6_item / 6;
    uint8_t pages = (cat->n + 5) / 6;
    for(uint8_t t = 0; t < 6; t++)
    {
        uint8_t k = page * 6 + t;
        if(k >= cat->n) break;
        uint8_t id = cat->items[k].id;
        bool sel  = (k == ui->v6_item);
        bool edit = sel && ui->v6_edit;

        if(edit && isDigitItem(id) && (ui->v6_numlen > 0))
        {
            char d[DMR_DIGITS + 1];
            for(uint8_t j = 0; j < ui->v6_numlen; j++) d[j] = (char) ('0' + ui->v6_num[j]);
            d[ui->v6_numlen] = '\0';
            snprintf(v, sizeof(v), "%s_", d);
        }
        else if(edit && (id == V_TXOFFS) && (ui->v6_numlen > 0))
        {
            char d[8];
            for(uint8_t j = 0; j < V6_DIGITS; j++)
                d[j] = (j < ui->v6_numlen) ? (char) ('0' + ui->v6_num[j]) : '-';
            snprintf(v, sizeof(v), "%c%c%c.%c%c%c", d[0], d[1], d[2], d[3], d[4], d[5]);
        }
        else if(isAction(id))
            itemFormat(id, 0, v, sizeof(v));
        else if(id == V_STEP)
        {
            uint32_t st = freq_steps[edit ? ui->v6_val : itemGet(id)];
            uint32_t c  = (st % 1000) / 10;                 /* 12500 -> 12.5k */
            if(c == 0)            snprintf(v, sizeof(v), "%luk", (unsigned long) (st / 1000));
            else if(c % 10 == 0)  snprintf(v, sizeof(v), "%lu.%luk", (unsigned long) (st / 1000), (unsigned long) (c / 10));
            else                  snprintf(v, sizeof(v), "%lu.%02luk", (unsigned long) (st / 1000), (unsigned long) c);
        }
        else if(id == V_TXOFFS)
        {
            uint32_t hz = (uint32_t) (edit ? ui->v6_val : itemGet(id));
            snprintf(v, sizeof(v), "%lu.%03lu", (unsigned long) (hz / 1000000u),
                     (unsigned long) ((hz % 1000000u) / 1000u));
        }
        else
            itemFormat(id, edit ? ui->v6_val : itemGet(id), v, sizeof(v));

        const uint32_t *ia, *ib;
        itemIcon(id, &ia, &ib);
        th_setColor(itemColor(id));
        th_tile(t, sel, edit, ia, ib, cat->items[k].name, v);
    }

    /* the hint line repeats the full value of the selected tile, in its colour */
    uint8_t sid = cat->items[ui->v6_item].id;
    th_setColor(itemColor(sid));
    int32_t cur = ui->v6_edit ? ui->v6_val : itemGet(sid);
    if((sid == V_TXOFFS) && ui->v6_edit && (ui->v6_numlen > 0))
        snprintf(pos, sizeof(pos), "0-9 MHz");
    else if(sid == V_SQLMES)
        snprintf(pos, sizeof(pos), "%ddBm N%u SQL%u %s", (int) last_state.rssi, last_state.noise,
                 last_state.settings.sqlLevel, rtx_rxSquelchOpen() ? "open" : "shut");
    else if(sid == V_FRCALI)
    {
        int32_t hz = (int32_t) (((int64_t) last_state.channel.rx_frequency * cur) / 10000000);
        snprintf(pos, sizeof(pos), "%+ld Hz @ %lu.%03lu", (long) hz,
                 (unsigned long) (last_state.channel.rx_frequency / 1000000u),
                 (unsigned long) ((last_state.channel.rx_frequency % 1000000u) / 1000u));
    }
    else if((sid == V_DBMV) || (sid == V_DBMU))
        snprintf(pos, sizeof(pos), "RSSI now %d dBm", (int) last_state.rssi);
    else if(sid == V_BATCAL)
        snprintf(pos, sizeof(pos), "battery %u.%02u V", last_state.v_bat / 1000,
                 (last_state.v_bat % 1000) / 10);
    else if(sid == V_FLOCK)
        snprintf(pos, sizeof(pos), cur ? "TX 144-146 430-440" : "TX on all bands");
    else if(sid == V_APRSFM)
        snprintf(pos, sizeof(pos), cur ? "APRS decoded 144-148" : "APRS only in its mode");
    else if(sid == V_MICG)
        snprintf(pos, sizeof(pos), "TX mic gain, 0 = TYT level");
    else if(sid == V_AMBE)
        snprintf(pos, sizeof(pos), (ambe_status() == AMBE_OK) ? "DMR codec: parrot test" :
                                   "DMR codec not flashed");
    else if((sid >= V_KF1S) && (sid <= V_KF2L))
    {
        static const char *const what[KF_COUNT] =
        {
            "key does nothing", "opens the modes", "macro menu (MONI+digit)",
            "squelch open on/off", "TX power L / M / H", "bandwidth 25 / 12.5k",
            "keypad lock on/off", "audio spectrum on/off", "VFO <-> memories",
            "opens APRS", "opens SARSAT", "screen off now",
            "brightness 100/50/20%", "repeats the voice prompt",
        };
        snprintf(pos, sizeof(pos), "%s", what[(cur >= 0 && cur < KF_COUNT) ? cur : 0]);
    }
    else if(sid == V_BATTXT)
        snprintf(pos, sizeof(pos), cur ? "battery: charge %% only" : "battery: volts + charge %%");
    else if(sid == V_AFSPEC)
        snprintf(pos, sizeof(pos), cur ? "audio spectrum on VFO" : "S-meter bar on VFO");
    else if(sid == V_APRSBL)
        snprintf(pos, sizeof(pos), cur ? "light on squelch" : "light on frame only");
    else if(isAction(sid))
        snprintf(pos, sizeof(pos), "MENU: open");
    else
    {
        itemFormat(sid, ui->v6_edit ? ui->v6_val : itemGet(sid), v, sizeof(v));
        snprintf(pos, sizeof(pos), "%s", v);
    }
    /* the calibration items need the whole line for their explanation */
    bool longHint = (sid == V_FRCALI) || (sid == V_DBMV) || (sid == V_DBMU) ||
                    (sid == V_BATCAL) || (sid == V_SQLMES) || (sid == V_FLOCK) ||
                    (sid == V_APRSFM) || (sid == V_APRSBL) || (sid == V_AFSPEC) ||
                    (sid == V_BATTXT) || ((sid >= V_KF1S) && (sid <= V_KF2L)) ||
                    (sid == V_MICG) || (sid == V_AMBE);
    th_hint(pos, longHint ? NULL : ui->v6_edit ? "^v MENU:ok" : (isAction(sid) ? NULL : "MENU:edit"));
    th_pageDots(page, pages);
}

/* ------------------------------------------------------------------------
 * Squelch measurement (Service -> SqlMes): noise and RSSI over ~14 s,
 * thresholds of the current level, UP/DOWN change the level live.
 * --------------------------------------------------------------------- */

#define SQ_HIST  148
static uint8_t   sqNoise[SQ_HIST];
static int8_t    sqRssi[SQ_HIST];
static uint8_t   sqOpen[SQ_HIST];
static uint16_t  sqN = 0, sqHead = 0;
static long long sqLast = 0;

/* Recovery time of the noise reading: from the moment it starts rising
 * after a signal (3 units above its minimum) to its return near the hiss
 * level (hiss - 2). The hiss level is averaged while no signal is there. */
static uint16_t  sqHiss    = 0;       /* x4 */
static uint8_t   sqState   = 0;       /* 0 hiss, 1 signal, 2 rising */
static uint8_t   sqMin     = 255;
static long long sqRiseAt  = 0;
static int32_t   sqRecovMs = -1;

static void sqRecovery(uint8_t n, long long now)
{
    if(sqHiss == 0) sqHiss = (uint16_t) n * 4;
    uint8_t hiss = (uint8_t) (sqHiss / 4);
    switch(sqState)
    {
        case 0:
            if(n + 8 <= hiss) { sqState = 1; sqMin = n; }
            else sqHiss = (uint16_t) ((sqHiss * 7 + n * 4) / 8);
            break;
        case 1:
            if(n < sqMin) sqMin = n;
            if(n >= sqMin + 3) { sqState = 2; sqRiseAt = now; }
            break;
        default:
            if(n <= sqMin + 1) { sqState = 1; break; }       /* signal back */
            if(n + 2 >= hiss)
            {
                sqRecovMs = (int32_t) (now - sqRiseAt);
                sqState   = 0;
            }
            break;
    }
}

void v6_drawSqlMes(ui_state_t *ui)
{
    (void) ui;
    long long now = getTick();
    if((now - sqLast) >= 100)
    {
        sqLast = now;
        sqNoise[sqHead] = last_state.noise;
        sqRssi[sqHead]  = (int8_t) ((last_state.rssi < -127) ? -127 : last_state.rssi);
        sqOpen[sqHead]  = rtx_rxSquelchOpen() ? 1 : 0;
        sqHead = (sqHead + 1) % SQ_HIST;
        if(sqN < SQ_HIST) sqN++;
        sqRecovery(last_state.noise, now);
    }

    gfx_clearScreen();
    th_setColor(th_catColor(5));
    th_statusBar("SQUELCH", false);

    const int16_t gx = 6, gy = TH_STATUS_H + 4, gh = 52;
    th_panel_(gx - 2, gy - 2, SQ_HIST + 4, gh + 4, th_panel, th_edge, true);

    /* time grid: a tick every second, longer every 5 s (newest at right) */
    for(int t = 0; t * 10 < SQ_HIST; t++)
    {
        int16_t x = gx + SQ_HIST - 1 - t * 10;
        uint16_t h = ((t % 5) == 0) ? 4 : 2;
        point_t k = {x, (int16_t) (gy + gh - h)};
        gfx_drawRect(k, 1, h, th_edge, true);
    }

    /* noise scale 0..80, thresholds of the level */
    uint8_t lvl = last_state.settings.sqlLevel;
    if(lvl > 0)
    {
        int thr = rtx_squelchThreshold(lvl);
        int16_t yo = gy + gh - 1 - (int16_t) ((thr - 1) * gh / 80);
        int16_t yc = gy + gh - 1 - (int16_t) ((thr + 2) * gh / 80);
        point_t a = {gx, yo}; gfx_drawRect(a, SQ_HIST, 1, th_amber, true);
        point_t c = {gx, yc}; gfx_drawRect(c, SQ_HIST, 1, th_alert, true);
    }
    for(uint16_t k = 0; k < sqN; k++)
    {
        uint16_t idx = (sqHead + SQ_HIST - sqN + k) % SQ_HIST;
        int16_t x = gx + (SQ_HIST - sqN) + k;
        int n = sqNoise[idx] > 80 ? 80 : sqNoise[idx];
        point_t p = {x, (int16_t) (gy + gh - 1 - (n * gh / 80))};
        gfx_setPixel(p, th_accent);
        int r = sqRssi[idx] + 130;
        if(r < 0) r = 0;
        if(r > 80) r = 80;
        point_t q = {x, (int16_t) (gy + gh - 1 - (r * gh / 80))};
        gfx_setPixel(q, th_ok);
        point_t st = {x, (int16_t) (gy + gh + 3)};
        gfx_drawRect(st, 1, 2, sqOpen[idx] ? th_ok : th_edge, true);
    }

    char s[32];
    int16_t y = gy + gh + 17;
    snprintf(s, sizeof(s), "N %u", last_state.noise);
    th_textL(4, y, FONT_SIZE_8PT, th_accent, s);
    snprintf(s, sizeof(s), "%d dBm", (int) last_state.rssi);
    th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_8PT, th_ok, s);
    y += 12;
    bool op = rtx_rxSquelchOpen();
    int thr = rtx_squelchThreshold(lvl);
    if(lvl == 0)
        snprintf(s, sizeof(s), "SQL 0 always open");
    else
        snprintf(s, sizeof(s), "SQL %u %s <%d / >%d", lvl,
                 ((last_state.channel.mode == OPMODE_FM) &&
                  (last_state.channel.bandwidth == BW_12_5)) ? "N" : "W",
                 thr - 1, thr + 1);
    th_textL(4, y, FONT_SIZE_6PT, th_text, s);
    th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, op ? th_ok : th_dim, op ? "OPEN" : "shut");
    y += 11;
    snprintf(s, sizeof(s), "hiss %u", sqHiss / 4);
    th_textL(4, y, FONT_SIZE_6PT, th_dim, s);
    if(sqRecovMs >= 0)
        snprintf(s, sizeof(s), "recup %ld.%ld s", (long) (sqRecovMs / 1000), (long) ((sqRecovMs % 1000) / 100));
    else if(sqState == 2)
        snprintf(s, sizeof(s), "recup ...");
    else
        snprintf(s, sizeof(s), "recup --");
    th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, th_amber, s);

    th_hint(NULL, "^v:SQL  EXIT");
    th_textL(3, CONFIG_SCREEN_HEIGHT - 2, FONT_SIZE_6PT, th_accent, "noise");
    th_textL(36, CONFIG_SCREEN_HEIGHT - 2, FONT_SIZE_6PT, th_ok, "rssi");
}

/* ------------------------------------------------------------------------
 * AMBE+2 codec test (Service -> AMBE): "parrot", MENU records the
 * microphone through the DMR encoder, MENU again plays the decoded frames on
 * the speaker. Nothing is transmitted. UP / DOWN change the mic gain.
 * --------------------------------------------------------------------- */

/* ------------------------------------------------------------------------
 * DMR reception test (Modes -> DMR RX): the VFO frequency in DMR, what the
 * HR_C6000 reports, the last call, voice played through the AMBE+2 codec.
 * --------------------------------------------------------------------- */

/*
 * Plain DMR screen: frequency and RSSI, the transmission or the call being
 * received (caller, destination), colour code / slot, reception quality or
 * microphone level, own ID and destination from Menu -> Modes.
 */
static void drawDmrPlain(const dmrRxInfo_t *d)
{
    char s[40];
    gfx_clearScreen();
    th_setColor(th_rgb(255, 150, 40));
    th_statusBar("DMR", false);

    int16_t y = TH_STATUS_H + 11;
    freq_t f = last_state.channel.rx_frequency;
    snprintf(s, sizeof(s), "%lu.%05lu", (unsigned long) (f / 1000000u),
             (unsigned long) ((f % 1000000u) / 10u));
    th_textL(4, y, FONT_SIZE_6PT, th_text, s);
    snprintf(s, sizeof(s), "%d dBm", (int) last_state.rssi);
    th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, th_dim, s);

    uint32_t myId = dmr_cfgId(&last_state.settings);
    uint32_t myTg = dmr_cfgTg(&last_state.settings);
    bool     priv = (last_state.settings.dmr_call != 0);
    const int16_t xc = CONFIG_SCREEN_WIDTH / 2;

    /* main line: transmitting / caller / listening */
    y += 22;
    if(d->txState != 0)
    {
        snprintf(s, sizeof(s), "TX %s%lu", priv ? "" : "TG ", (unsigned long) d->txDst);
        th_textC(xc, y, FONT_SIZE_10PT, th_alert, s);
    }
    else if(ambe_status() != AMBE_OK)
    {
        th_textC(xc, y, FONT_SIZE_8PT, th_warn, "no AMBE codec");
    }
    else if(d->srcId != 0)
    {
        snprintf(s, sizeof(s), "%lu", (unsigned long) d->srcId);
        th_textC(xc, y, FONT_SIZE_10PT, d->inCall ? th_ok : th_dim, s);
    }
    else
    {
        th_textC(xc, y, FONT_SIZE_8PT, th_dim, d->hw ? "listening" : "no HR_C6000");
    }

    /* second line: destination of the call / own ID while transmitting */
    y += 16;
    if(d->txState != 0)
        snprintf(s, sizeof(s), "from %lu", (unsigned long) d->txId);
    else if(d->srcId != 0)
        snprintf(s, sizeof(s), "%s%s%lu", d->inCall ? "" : "last: ",
                 (d->flco == 3) ? "> " : "> TG ", (unsigned long) d->dstId);
    else
        s[0] = '\0';
    th_textC(xc, y, FONT_SIZE_8PT, (d->txState != 0) ? th_text : th_accent, s);

    /* colour code / slot, then quality or microphone */
    y += 15;
    snprintf(s, sizeof(s), "CC%u TS%u", dmrrx_cc(), dmr_cfgTs(&last_state.settings));
    th_textL(4, y, FONT_SIZE_6PT, th_accent, s);
    if(d->txState != 0)
    {
        snprintf(s, sizeof(s), "mic %u", d->txRms);
        th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, th_amber, s);
    }
    else if(d->played > 0)
    {
        uint32_t pc = (100u * d->fecBad) / ((d->played > 0) ? d->played : 1);
        snprintf(s, sizeof(s), "Q%u%%  FEC%lu%%", d->rxPct, (unsigned long) pc);
        th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, (pc < 10) ? th_ok : th_warn, s);
    }

    /* own setup, or why the last PTT was refused */
    y += 12;
    if((d->txState == 0) && (d->txErr != 0))
    {
        static const char *const txE[7] = {"", "PTT: no DMR ID (Modes)", "PTT: receiver busy",
                                           "TX: chip silent", "TX: time-out 180 s",
                                           "TX: no codec", "TX: no I2S clock"};
        th_textL(4, y, FONT_SIZE_6PT, th_warn, txE[(d->txErr < 7) ? d->txErr : 0]);
    }
    else
    {
        if(myId != 0)
            snprintf(s, sizeof(s), "ID %lu > %s%lu", (unsigned long) myId, priv ? "" : "TG",
                     (unsigned long) myTg);
        else
            snprintf(s, sizeof(s), "no DMR ID (Menu > Modes)");
        th_textL(4, y, FONT_SIZE_6PT, (myId != 0) ? th_dim : th_warn, s);
    }

    th_hint(NULL, "PTT:TX  0:details  EXIT");
}

void v6_drawDmrRx(ui_state_t *ui)
{
    char s[40];
    dmrRxInfo_t d = dmrrx_info();
    if(!ui->dmrDebug)
    {
        drawDmrPlain(&d);
        return;
    }

    gfx_clearScreen();
    th_setColor(th_rgb(255, 150, 40));
    th_statusBar("DMR RX", false);

    int16_t y = TH_STATUS_H + 11;
    freq_t f = last_state.channel.rx_frequency;
    snprintf(s, sizeof(s), "%lu.%05lu %+ldHz", (unsigned long) (f / 1000000u),
             (unsigned long) ((f % 1000000u) / 10u), (long) dmrrx_offset());
    th_textL(4, y, FONT_SIZE_6PT, dmrrx_offset() ? th_amber : th_text, s);
    snprintf(s, sizeof(s), "%d dBm", (int) last_state.rssi);
    th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, th_dim, s);

    y += 11;
    if(ambe_status() != AMBE_OK)
        snprintf(s, sizeof(s), "no AMBE codec");
    else if(d.srcId != 0)
        snprintf(s, sizeof(s), "%lu>%s%lu", (unsigned long) d.srcId,
                 (d.flco == 3) ? "" : "TG", (unsigned long) d.dstId);
    else
        snprintf(s, sizeof(s), "%s", d.hw ? "listening" : "no HR_C6000");
    th_textL(4, y, FONT_SIZE_6PT, d.inCall ? th_ok : th_amber, s);
    snprintf(s, sizeof(s), "CC%u/%u TS%u %s", dmrrx_cc(), d.cc, d.ts + 1, d.bsSync ? "BS" : "MS");
    th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, th_accent, s);

    dmrScanInfo_t sc = dmrrx_scanInfo();
    if(sc.running || sc.done)
    {
        /* scan of the setup variants: progress, then the best six */
        static const char *const pr[4] = {"RTX", "GD", "OF", "DMO"};
        static const char *const sl[3] = {"every", "alt", "once"};
        y += 11;
        if(sc.running)
            snprintf(s, sizeof(s), "SCAN %u/%u  keep transmitting", sc.idx + 1, sc.n);
        else
            snprintf(s, sizeof(s), "SCAN done, best kept  #:back");
        th_textL(4, y, FONT_SIZE_6PT, sc.running ? th_warn : th_ok, s);
        uint8_t used[6] = {0};
        for(int line = 0; line < 6; line++)
        {
            int best = -1;
            for(int k = 0; k < sc.n; k++)
            {
                if(used[k]) continue;
                if((best < 0) || (sc.res[k].voice > sc.res[best].voice) ||
                   ((sc.res[k].voice == sc.res[best].voice) && (sc.res[k].data > sc.res[best].data)))
                    best = k;
            }
            if(best < 0) break;
            used[best] = 1;
            const dmrScanResult_t *r = &sc.res[best];
            y += 11;
            static const char *const atS[3] = {"GD", "OF", "OF2"};
            (void) atS;
            if(r->profile == 3)
                snprintf(s, sizeof(s), "1F=%02X p%u v%u d%u r%u", r->r1f, r->slotMode & 1,
                         r->voice, r->data, r->deny);
            else
                snprintf(s, sizeof(s), "%s %02X %02X %s v%u d%u r%u", pr[r->profile % 4], r->cfg40,
                         r->rxCmd, sl[r->slotMode % 3], r->voice, r->data, r->deny);
            th_textL(4, y, FONT_SIZE_6PT, (line == 0) ? th_ok : th_text, s);
        }
        th_hint(NULL, "5:scan  #:reset  EXIT");
        return;
    }

    y += 11;
    if(d.profile == 3)
    {
        /* timeslot edge -> thread (mean / max us), commands written by the
         * interrupt, left to the thread, interrupt write time */
        /* interrupts seen (the rtx thread alive), thread latency */
        /* interrupts (thread alive); playback: streams opened / refused,
         * frames the FEC could not correct */
        snprintf(s, sizeof(s), "t%lu fec%lu h%lu nf%lu cc%u", (unsigned long) d.tsInts,
                 (unsigned long) d.fecBad, (unsigned long) d.heals, (unsigned long) d.noFlag,
                 d.ccMode);
        th_textL(4, y, FONT_SIZE_6PT, th_dim, s);
    }
    else
    {
        snprintf(s, sizeof(s), "sys %lu ts %lu", (unsigned long) d.sysInts, (unsigned long) d.tsInts);
        th_textL(4, y, FONT_SIZE_6PT, th_dim, s);
        snprintf(s, sizeof(s), "52:%02X 5F:%02X", d.r52, d.r5f);
        th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, th_dim, s);
    }

    /* system flags per bit: 80 send rejected, 40 send start, 20 send end,
     * 10 post access, 08 data, 04 info, 02 abnormal, 01 physical layer */
    y += 11;
    snprintf(s, sizeof(s), "80:%lu 40:%lu 20:%lu 10:%lu", (unsigned long) d.flag[7],
             (unsigned long) d.flag[6], (unsigned long) d.flag[5], (unsigned long) d.flag[4]);
    th_textL(4, y, FONT_SIZE_6PT, th_dim, s);
    y += 11;
    snprintf(s, sizeof(s), "08:%lu 04:%lu 02:%lu 01:%lu 0:%lu", (unsigned long) d.flag[3],
             (unsigned long) d.flag[2], (unsigned long) d.flag[1], (unsigned long) d.flag[0],
             (unsigned long) d.fNone);
    th_textL(4, y, FONT_SIZE_6PT, th_dim, s);

    y += 11;
    snprintf(s, sizeof(s), "data %lu crc %lu", (unsigned long) d.rxData, (unsigned long) d.crcErr);
    th_textL(4, y, FONT_SIZE_6PT, th_text, s);
    snprintf(s, sizeof(s), "51:%02X s%u t%u", d.r51, d.lastSync, d.lastType);
    th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, th_dim, s);

    y += 11;
    snprintf(s, sizeof(s), "voice %lu lc %lu", (unsigned long) d.voice, (unsigned long) d.lcOk);
    th_textL(4, y, FONT_SIZE_6PT, th_ok, s);
    snprintf(s, sizeof(s), "play %lu drop %lu", (unsigned long) d.played, (unsigned long) d.dropped);
    th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, d.dropped ? th_warn : th_ok, s);

    y += 11;
    /* 1 slots, 3 0x40, 4 0x10, 5 0x06 */
    static const char *const slotTxt[3] = {"every", "alt", "once"};
    /* 1 slots, 3 reg 0x40, 4 reg 0x10, 5 reg 0x06, 0 reg 0x01, 6 GD77 */
    static const char *const profTxt[3] = {"RTX", "GD", "OF"};
    if(d.profile == 3)
    {
        /* official simplex: voice A (with sync) against B..F, slot parity */
        static const char *const atName[3] = {"GD", "OF", "OF2"};
        snprintf(s, sizeof(s), "%s%s%s A%lu BF%lu Q%u%% p%u", atName[(d.atProf & 3) % 3],
                 (d.atProf & 0x10) ? "+30" : "", (d.atProf & 0x20) ? "+05" : "",
                 (unsigned long) d.seqA,
                 (unsigned long) d.seqBF, d.rxPct, d.phase);
        th_textL(4, y, FONT_SIZE_6PT, th_amber, s);
        /* registers read back at the last "send rejected" */
        y += 11;
        /* last vocoder frame read (first bytes), all-zero / all-FF bursts,
         * slot command read back at the last "send rejected" */
        /* PA14 / PE13 as found (mode pull level) and the variant applied */
        static const char *const pnN[6] = {"flot", "A14=1", "E13=1", "A14=0", "E13=0", "A1E1"};
        snprintf(s, sizeof(s), "V%02X%02X z%lu A%u%u%u E%u%u%u %s", d.lastV[0], d.lastV[1],
                 (unsigned long) d.zeroBursts, (d.bootA14 >> 4) & 3, (d.bootA14 >> 2) & 3,
                 d.bootA14 & 1, (d.bootE13 >> 4) & 3, (d.bootE13 >> 2) & 3, d.bootE13 & 1,
                 pnN[d.pins % 6]);
        th_textL(4, y, FONT_SIZE_6PT, th_text, s);
        if(d.txState != 0)
        {
            /* transmitting: destination, bursts sent, frames encoded,
             * bursts without a frame ready, microphone level */
            snprintf(s, sizeof(s), "TX>%lu b%lu u%lu m%u k%lu", (unsigned long) d.txDst,
                     (unsigned long) d.txBursts, (unsigned long) d.txUnder, d.txRms,
                     (unsigned long) d.txEdges);
        }
        else if(d.txErr != 0)
        {
            static const char *const txE[7] = {"", "no DMR ID (Modes)", "receiver busy",
                                               "chip silent", "time-out 180 s",
                                               "codec", "no I2S clock"};
            snprintf(s, sizeof(s), "TX: %s b%lu", txE[(d.txErr < 7) ? d.txErr : 0],
                     (unsigned long) d.txBursts);
        }
        else
        {
            snprintf(s, sizeof(s), "84:%02X 86:%02X 88:%02X 90:%02X 98:%02X",
                     d.d84, d.d86, d.d88, d.d90, d.d98);
        }
        th_hint(NULL, s);
        return;
    }
    snprintf(s, sizeof(s), "%s %02X/%02X/%02X/%02X %s %02X %s", slotTxt[dmrrx_slotMode() % 3],
             d.cfg40, d.cfg10, d.cfg06, d.cfg01, profTxt[d.profile % 3], d.rxCmd,
             d.vspi ? "V2" : "V1");
    th_textL(4, y, FONT_SIZE_6PT, th_amber, s);

    th_hint(NULL, "1-5 7/9:Hz ^v:CC #:rst");
}

static int ambeDb(uint16_t v)
{
    if(v == 0) return -99;
    return (int) lroundf(20.0f * log10f((float) v / 32768.0f));
}

void v6_drawAmbe(ui_state_t *ui)
{
    (void) ui;
    char s[40];
    int  cs = ambe_status();
    parrotInfo_t p = ambe_parrotInfo();
    const char *mode = (p.mode == PARROT_RAW) ? "RAW" : "AMBE";

    gfx_clearScreen();
    th_setColor(th_rgb(255, 150, 40));
    th_statusBar("AMBE+2", false);

    int16_t y = TH_STATUS_H + 12;
    th_textL(4, y, FONT_SIZE_6PT, th_dim, "codec");
    if(cs == AMBE_OK)
    {
        /* "DM-1701 noCSV V02.06": the model would run into the label */
        const char *src = ambe_source();
        if(strncmp(src, "DM-1701 ", 8) == 0) src += 8;
        snprintf(s, sizeof(s), "OK %s", src);
        th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, th_ok, s);
    }
    else
    {
        /* first word of the area: FFFFFFFF = nothing written there,
         * 32424D41 = header found (then the CRC or an entry is wrong) */
        snprintf(s, sizeof(s), "%s %08lX", (cs == AMBE_BAD) ? "CORRUPT" : "ABSENT",
                 (unsigned long) ambe_areaWord(0));
        th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, th_alert, s);
    }

    /* big state line */
    y += 18;
    switch(p.state)
    {
        case PARROT_REC:
            snprintf(s, sizeof(s), "REC %s %u.%u s", mode, p.frames / 50, (p.frames % 50) / 5);
            th_textC(CONFIG_SCREEN_WIDTH / 2, y, FONT_SIZE_8PT, th_alert, s);
            break;
        case PARROT_PLAY:
            snprintf(s, sizeof(s), "PLAY %s %u.%u/%u.%u", mode, p.pos / 50, (p.pos % 50) / 5,
                     p.frames / 50, (p.frames % 50) / 5);
            th_textC(CONFIG_SCREEN_WIDTH / 2, y, FONT_SIZE_8PT, th_ok, s);
            break;
        case PARROT_ERR:
            th_textC(CONFIG_SCREEN_WIDTH / 2, y, FONT_SIZE_8PT, th_alert, p.err);
            break;
        default:
            th_textC(CONFIG_SCREEN_WIDTH / 2, y, FONT_SIZE_8PT, th_accent, "MENU:AMBE  1:RAW");
            break;
    }

    /* microphone level, -60..0 dBFS (frame RMS, peak as a tick) */
    y += 6;
    const int16_t bx = 6, bw = CONFIG_SCREEN_WIDTH - 12, bh = 6;
    th_panel_(bx - 1, y - 1, bw + 2, bh + 2, th_panel, th_edge, true);
    if(p.state == PARROT_REC)
    {
        int r = ambeDb(p.rms) + 60, k = ambeDb(p.peak) + 60;
        if(r < 0) r = 0;
        if(k < 0) k = 0;
        int w = (r * bw) / 60;
        for(int x = 0; x < w; x += 3)
        {
            point_t q = {(int16_t) (bx + x), y};
            gfx_drawRect(q, 2, bh, th_heat((uint8_t) ((x * 255) / bw)), true);
        }
        point_t q = {(int16_t) (bx + (k * bw) / 60 - 1), y};
        gfx_drawRect(q, 2, bh, th_text, true);
    }

    y += bh + 12;
    snprintf(s, sizeof(s), "rms %d dB", ambeDb(p.rms));
    th_textL(4, y, FONT_SIZE_6PT, th_text, s);
    snprintf(s, sizeof(s), "peak %d dB", ambeDb(p.peak));
    th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, th_text, s);
    y += 10;
    snprintf(s, sizeof(s), "noise %d", ambeDb(p.floor));
    th_textL(4, y, FONT_SIZE_6PT, th_warn, s);
    snprintf(s, sizeof(s), "voice %d", ambeDb(p.maxRms));
    th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, th_ok, s);
    y += 10;
    if(p.src == PARROT_SRC_I2S)
    {
        /* 2: source, measured frame rate (8000 expected), channel used */
        snprintf(s, sizeof(s), "I2S %u %c", p.rate, p.chan ? 'R' : 'L');
        th_textL(4, y, FONT_SIZE_6PT, th_accent, s);
        snprintf(s, sizeof(s), "L%d R%d", ambeDb(p.rmsL), ambeDb(p.rmsR));
        th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, th_dim, s);
    }
    else
    {
        snprintf(s, sizeof(s), "ADC dc %u", p.adcDc);
        th_textL(4, y, FONT_SIZE_6PT, th_accent, s);
        snprintf(s, sizeof(s), "%uK free", p.heapKb);
        th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, th_dim, s);
    }
    y += 10;
    /* 3: HR_C6000 codec routing during the recording, ^v: digital gain */
    static const char *const route[PARROT_ROUTES] = {"ATX", "DMR", "V86", "keep"};
    if((p.src == PARROT_SRC_I2S) && (p.e0 != PARROT_ROUTE_KEEP))
        snprintf(s, sizeof(s), "x%u %s %+ddB", ambe_parrotGainValue(p.gain), route[p.e0 % PARROT_ROUTES], p.micDb);
    else
        snprintf(s, sizeof(s), "x%u %s", ambe_parrotGainValue(p.gain), route[p.e0 % PARROT_ROUTES]);
    th_textL(4, y, FONT_SIZE_6PT, th_amber, s);
    if(p.lost > 0)
        snprintf(s, sizeof(s), "lost %u", p.lost);
    else
        snprintf(s, sizeof(s), "enc %u.%u dec %u.%u", p.encUs / 1000, (p.encUs % 1000) / 100,
                 p.decUs / 1000, (p.decUs % 1000) / 100);
    th_textR(CONFIG_SCREEN_WIDTH - 4, y, FONT_SIZE_6PT, p.lost ? th_warn : th_dim, s);

    th_hint(NULL, "MENU 1:RAW 2:src 3:route ^v");
}

/* ------------------------------------------------------------------------
 * Boot name editor (Display -> BootNm): the name as on the boot screen,
 * digits type letters as on a phone (2 = ABC2...), UP / DOWN go through all
 * the characters, # moves on, * deletes, MENU saves, EXIT cancels. An empty
 * name brings back MULTIRX.
 * --------------------------------------------------------------------- */

static const char *const bnKeys[10] =
{
    " 0", "-./1", "ABC2", "DEF3", "GHI4", "JKL5", "MNO6", "PQRS7", "TUV8", "WXYZ9"
};
static const char bnAll[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-./";

static void bnSet(ui_state_t *ui, char c)
{
    size_t n = strlen(ui->bn_buf);
    if(ui->bn_cur >= n)
    {
        ui->bn_buf[n] = c;
        ui->bn_buf[n + 1] = '\0';
    }
    else
        ui->bn_buf[ui->bn_cur] = c;
}

bool v6_bootNameKey(ui_state_t *ui, kbd_msg_t msg)
{
    if(msg.keys == 0) return true;
    long long now = getTick();
    size_t n = strlen(ui->bn_buf);

    if(msg.keys & KEY_ESC)
        return false;
    if(msg.keys & KEY_ENTER)
    {
        memset(state.settings.bootname, 0, sizeof(state.settings.bootname));
        size_t m = strlen(ui->bn_buf);
        while((m > 0) && (ui->bn_buf[m - 1] == ' ')) m--;
        size_t s0 = 0;
        while((s0 < m) && (ui->bn_buf[s0] == ' ')) s0++;
        /* MULTIRX itself is stored as "not set" */
        if((m > s0) && !((m - s0 == 7) && (strncmp(ui->bn_buf + s0, "MULTIRX", 7) == 0)))
            memcpy(state.settings.bootname, ui->bn_buf + s0, m - s0);
        return false;
    }

    if(input_isNumberPressed(msg) && !msg.long_press)
    {
        uint8_t k = input_getPressedNumber(msg);
        const char *set = bnKeys[k];
        bool again = (ui->bn_key == k + 1) && ((now - ui->bn_ts) < 1000);
        if(again)
            ui->bn_tap = (uint8_t) ((ui->bn_tap + 1) % strlen(set));
        else
        {
            /* the letter typed before is kept: move on to the next one */
            if((ui->bn_key != 0) && (ui->bn_cur + 1 < BOOTNAME_LEN) && (ui->bn_cur < n))
                ui->bn_cur++;
            ui->bn_tap = 0;
        }
        bnSet(ui, set[ui->bn_tap]);
        ui->bn_key = (uint8_t) (k + 1);
        ui->bn_ts  = now;
        return true;
    }

    ui->bn_key = 0;
    if(msg.keys & (KEY_UP | KNOB_LEFT | KEY_DOWN | KNOB_RIGHT))
    {
        int dir = (msg.keys & (KEY_UP | KNOB_LEFT)) ? 1 : -1;
        char c = (ui->bn_cur < n) ? ui->bn_buf[ui->bn_cur] : ' ';
        const char *p = strchr(bnAll, c);
        int i = p ? (int) (p - bnAll) : 0;
        int na = (int) strlen(bnAll);
        i = (i + dir + na) % na;
        if((ui->bn_cur >= n) && (i == 0)) i = (dir > 0) ? 1 : na - 1;   /* not a space at the end */
        bnSet(ui, bnAll[i]);
    }
    else if(msg.keys & KEY_HASH)
    {
        if((ui->bn_cur < n) && (ui->bn_cur + 1 < BOOTNAME_LEN)) ui->bn_cur++;
    }
    else if(msg.keys & KEY_STAR)
    {
        if(ui->bn_cur < n)
            memmove(ui->bn_buf + ui->bn_cur, ui->bn_buf + ui->bn_cur + 1, n - ui->bn_cur);
        else if(n > 0)
        {
            ui->bn_buf[n - 1] = '\0';
            ui->bn_cur = (uint8_t) (n - 1);
        }
    }
    return true;
}

void v6_drawBootName(ui_state_t *ui)
{
    gfx_clearScreen();
    th_setColor(th_catColor(3));
    th_statusBar("NAME", false);

    int16_t y = TH_STATUS_H + 6;
    th_panel_(4, y, CONFIG_SCREEN_WIDTH - 8, 46, th_panel, th_color(), true);
    bool blink = ((getTick() / 400) % 2) == 0;
    if(ui->bn_buf[0] != '\0')
        ui_drawBootName((int16_t) (y + 31), ui->bn_buf, (int8_t) ui->bn_cur, blink);
    else
    {
        th_textC(CONFIG_SCREEN_WIDTH / 2, y + 22, FONT_SIZE_6PT, th_dim, "empty: MULTIRX");
        if(blink)
        {
            point_t p = {CONFIG_SCREEN_WIDTH / 2 - 6, (int16_t) (y + 34)};
            gfx_drawRect(p, 12, 2, th_amber, true);
        }
    }

    char s[24];
    snprintf(s, sizeof(s), "%u/%u", (unsigned) strlen(ui->bn_buf), BOOTNAME_LEN);
    th_textR(CONFIG_SCREEN_WIDTH - 9, y + 43, FONT_SIZE_6PT, th_dim, s);
    th_textL(6, y + 60, FONT_SIZE_6PT, th_text, "0-9: letters  ^v: chars");
    th_textL(6, y + 73, FONT_SIZE_6PT, th_text, "#: next      *: delete");
    th_hint("MENU:save", "EXIT");
}
