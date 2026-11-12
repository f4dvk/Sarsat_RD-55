/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * decoders.h -- receive-only decoder modes run on the flat discriminator
 * audio (AT1846S tap -> STM32 ADC), selected by rtxStatus.decoder while the
 * radio is in OPMODE_DECODER ("decoder" operating mode).
 */
#ifndef RTX_DECODERS_H
#define RTX_DECODERS_H

#include <stdint.h>

enum decoderKind
{
    DEC_SARSAT = 0,     /* COSPAS-SARSAT 406 MHz beacons           */
    DEC_APRS,           /* APRS, AFSK 1200 Bd AX.25                */
    DEC_POCSAG,         /* POCSAG pagers, 512 / 1200 / 2400 Bd     */
    DEC_SONDE,          /* Radiosondes: RS41, M10/M20, DFM         */
    DEC_SSTV,           /* SSTV images                             */
    DEC_ISM,            /* ISM 433 MHz OOK remotes and sensors     */
    DEC_COUNT
};

#endif /* RTX_DECODERS_H */
