/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * decoders.c -- registry of the decoder plug-ins, by enum decoderKind.
 */
#include "protocols/DECODERS/decoder.h"
#include "rtx/decoders.h"

extern const decoder_t dec_sarsat;
extern const decoder_t dec_aprs;
extern const decoder_t dec_pocsag;
extern const decoder_t dec_sonde;
extern const decoder_t dec_sstv;
extern const decoder_t dec_ism;
extern const decoder_t dec_marine;
extern const decoder_t dec_acars;

const decoder_t *decoder_get(uint8_t kind)
{
    switch(kind)
    {
        case DEC_SARSAT: return &dec_sarsat;
        case DEC_APRS:   return &dec_aprs;
        case DEC_POCSAG: return &dec_pocsag;
        case DEC_SONDE:  return &dec_sonde;
        case DEC_SSTV:   return &dec_sstv;
        case DEC_ISM:    return &dec_ism;
        case DEC_MARINE: return &dec_marine;
        case DEC_ACARS:  return &dec_acars;
        default:         return &dec_sarsat;
    }
}
