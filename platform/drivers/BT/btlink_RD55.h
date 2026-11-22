/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Picture transfer over the Bluetooth link of the RD-55 Pro: the protocol.
 *
 * The module is a transparent serial bridge (BLE service FFE0, characteristic
 * FFE1): what the phone writes comes out on the serial port, what the radio
 * sends is notified to the phone. Writes of 240 bytes or more are lost by the
 * module: a frame is at most 202 bytes (a full DATA frame) and goes in one
 * write, a size proven by the transfers.
 *
 * Frame, both ways:   A5  type  seq  len  payload[len]  crc_hi  crc_lo
 * crc = CRC-16/CCITT (XMODEM: polynomial 0x1021, start 0) of type, seq, len and payload. The radio
 * answers every valid frame with type | 0x80 and the same seq; a frame with a
 * wrong checksum is dropped without an answer, the phone sends it again.
 * Numbers are little endian.
 *
 *   01 HELLO   -                    -> version(1) maxData(1) room(4) stored(1) format(1) len(4)
 *   02 BEGIN   format(1) len(4) crc(2)        -> status(1)
 *   03 DATA    offset(4) data[1..192]         -> status(1) next(4)
 *   04 END     -                              -> status(1)
 *   05 ABORT   -                              -> status(1)
 *
 * APRS messages (the application is a front end, the radio keeps the whole
 * machine: transmissions, retries, ack matching -- rtx/aprsmsg.h):
 *
 *   10 MSGSTATE -                   -> state(1) kind(1) seq(1) tries(1) to[10]
 *   11 MSGSEND  to[10] text[1..28]  -> status(1) seq(1)
 *   12 RPTSEND  sig(1) dir(2)       -> status(1) seq(1)   (dir LE, 0xFFFF = KO)
 *   13 SARSEND  -                   -> status(1) seq(1)
 *
 * The radio also sends, unsolicited (seq 0, plain type, no 0x80 -- the
 * application answers nothing):
 *
 *   10 MSGSTATE state(1) kind(1) seq(1) tries(1) to[10]   on every change
 *   14 MSGRX    src[10] msgno[8] text[...]                a message received
 *                                                          for this station
 *   15 STNRX    src[10] lat(4) lon(4) symT(1) symC(1) course(2) speed(2)
 *               alt(4) dist(4) brg(2) flags(1) via[25] hasPos(1) text[...]
 *               every station heard, for the map and the list (numbers LE and
 *               signed; flags(@34) bit0 = dist/brg set; hasPos(@60) = a GPS
 *               position is present, else list only, no map pin)
 * A reconnected application sends MSGSTATE once to catch up on the ack.
 *
 * BEGIN erases the room for the picture (some seconds for a large one) and
 * answers when it is done. DATA must come in rising order: `next` is the
 * offset the radio expects, a block already written is acknowledged again, so
 * a lost answer costs nothing. END checks the whole picture against the crc of
 * BEGIN (see sstv_image_RD55.h for that checksum) and only then makes it the
 * picture of the SSTV transmission.
 */
#ifndef BTLINK_RD55_H
#define BTLINK_RD55_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BTLINK_SOF      0xA5
#define BTLINK_MAX_DATA 192

enum btlinkType   { BTL_HELLO = 1, BTL_BEGIN, BTL_DATA, BTL_END, BTL_ABORT,
                    BTL_MSGSTATE = 0x10, BTL_MSGSEND, BTL_RPTSEND, BTL_SARSEND,
                    BTL_MSGRX, BTL_STNRX, BTL_POLL, BTL_TRAFFIC };
/* BTL_POLL (0x16): the app asks for the next pending item; the radio replies
 * with one -- a MSGSTATE change, then a heard station (STNRX), then a received
 * message (MSGRX), then an empty POLL reply when nothing waits. The app polls
 * a few times a second: the module delivers REPLIES reliably (they follow the
 * phone's own write) whereas it drops unsolicited notifications when the link
 * is idle -- that lost every station (user 2026-11-21). */
enum btlinkStatus { BTL_OK = 0, BTL_REFUSED, BTL_FLASH, BTL_CHECKSUM, BTL_BADREQ, BTL_BUSY };

/* Bytes from the module, with the time in ms (a frame left unfinished for
 * half a second is forgotten). Answers go out through rd55bt_write(). */
void btlink_rx(const uint8_t *data, size_t len, uint32_t nowMs);

/* Transfer in progress: bytes received and expected; false when none. */
bool btlink_progress(uint32_t *done, uint32_t *total);

/* True once after each picture stored (the link is then switched off), and
 * the time in ms of the last valid frame, 0 when none yet. */
bool     btlink_takeDone(void);
uint32_t btlink_lastFrame(void);

/* Pictures received and stored since power on. */
uint16_t btlink_count(void);

/* Unsolicited APRS pushes (bt task): the machine state when it changed,
 * and the messages received for this station. */
void btlink_pushAprs(void);

#ifdef __cplusplus
}
#endif

#endif /* BTLINK_RD55_H */
