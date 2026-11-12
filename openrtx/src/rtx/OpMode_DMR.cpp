/*
 * SPDX-FileCopyrightText: Copyright 2026 Sarsat_DM-1701 contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "interfaces/radio.h"
#include "rtx/OpMode_DMR.hpp"
#include "protocols/DMR/dmr_rx.h"
#include "interfaces/platform.h"
#include "core/state.h"

extern "C" void radio_dmrTxProfile(bool tx);
extern "C" void radio_dmrTxKeying(bool on);

void OpMode_DMR::enable()
{
    // radio_setOpmode(OPMODE_DMR) already ran (rtx.cpp): AT1846S in DMR,
    // 12.5 kHz. The HR_C6000 and the receiver start at the first update.
    started = false;
    freq    = 0;
}

void OpMode_DMR::disable()
{
    if(txOn)
    {
        radio_dmrTxKeying(false);
        dmrrx_txStop();
        txOn = false;
    }
    if(started) dmrrx_stop();
    started = false;
    radio_disableRtx();
}

void OpMode_DMR::update(rtxStatus_t *const status, const bool newCfg)
{
    if(!started)
    {
        radio_disableRtx();
        radio_enableRx();
        dmrrx_start(0);
        started = true;
        freq    = status->rxFrequency;
        offset  = 0;
        status->opStatus = RX;
    }
    else if(newCfg && (status->rxFrequency != freq))
    {
        // retune only: the HR_C6000 keeps its DMR setup
        radio_disableRtx();
        radio_enableRx();
        freq   = status->rxFrequency;
        offset = 0;
        status->opStatus = RX;
    }

    // DMR transmission: PTT on the DMR screen, own DMR ID required
    bool ptt = platform_getPttStatus();
    if(ptt && !txOn && !txWait && (status->txDisable == 0))
    {
        uint32_t id = dmr_cfgId(&state.settings);
        if(dmrrx_txStart(id, dmr_cfgTg(&state.settings), state.settings.dmr_call != 0))
        {
            radio_dmrTxProfile(true);
            radio_enableTx();
            radio_dmrTxKeying(true);        // TDMA: the PA burst by burst
            status->opStatus = TX;
            txOn = true;
        }
        else
        {
            txWait = true;                  // refused: wait for the PTT release
        }
    }
    else if(!ptt && txOn)
    {
        dmrrx_txStop();                     // the chip ends its bursts first
    }
    if(!ptt) txWait = false;
    if(txOn && dmrrx_txDone())
    {
        // bursts sent (or TX aborted): back to reception
        radio_dmrTxKeying(false);
        radio_disableRtx();
        radio_dmrTxProfile(false);
        radio_enableRx();
        dmrrx_txRxBack();
        status->opStatus = RX;
        txOn   = false;
        txWait = ptt;                       // aborted while held: no restart
        freq   = status->rxFrequency;
        offset = 0;
    }

    // fine receive offset of the test screen
    int32_t off = dmrrx_offset();
    if(off != offset)
    {
        offset = off;
        radio_tuneRx((freq_t) ((int32_t) freq + offset));
    }

    dmrrx_poll(20);
}

bool OpMode_DMR::rxSquelchOpen()
{
    return dmrrx_info().inCall;
}
