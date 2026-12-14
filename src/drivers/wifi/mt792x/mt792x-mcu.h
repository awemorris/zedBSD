/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x MCU message codec.
 *
 * Every command to the chip's firmware is a transmit descriptor, a command
 * header and a payload; firmware download bodies (scatter) go without either
 * header.  Every event is a receive descriptor, an event header and a
 * payload.  A 4-bit sequence number (1..15) pairs a command with its answer;
 * sequence 0 marks an event nobody asked for.  This module builds headers,
 * classifies and parses events and interprets answers.  Pure.
 */

#ifndef KERN_DRIVERS_MT792X_MCU_H
#define KERN_DRIVERS_MT792X_MCU_H

#include <stddef.h>
#include <stdint.h>

#include "mt792x-devices.h"

/*
 * The header sizes: a non-unified command's descriptor and header (64
 * bytes), a unified one's (48), and an event's header (connac2 36, connac3
 * 44).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct mt76_connac2_mcu_txd,
 * struct mt76_connac2_mcu_uni_txd, struct mt76_connac2_mcu_rxd) and
 * mt7925/mcu.h (struct mt7925_mcu_rxd).
 */
#define MT792X_MCU_HEADER_MAX 64U
#define MT792X_MCU_HEADER_UNI 48U
#define MT792X_MCU_EVENT_HEADER_GEN2 36U
#define MT792X_MCU_EVENT_HEADER_GEN3 44U

/* The longest payload one command carries (the scan request is 1186). */
#define MT792X_MCU_PAYLOAD_MAX 2048U

/* The families of command numbers. */
enum mt792x_mcu_kind {
	/* A command with a bare command number (firmware download stage). */
	MT792X_MCU_LEGACY = 1,
	/* An extended command: command number 0xed and an extended number. */
	MT792X_MCU_EXT = 2,
	/* A "CE" command: bare number, set/query flag in the header. */
	MT792X_MCU_CE = 3,
	/* A unified command (16-bit number, TLV payload). */
	MT792X_MCU_UNI = 4,
	/* A firmware download body: no header at all. */
	MT792X_MCU_SCATTER = 5
};

/*
 * How the answer to a command is read.
 *
 * STATUS_BYTE: one status byte (patch semaphore and finish).  UNI_STATUS:
 * the unified result (echoed command number and a 32-bit status).
 * PAYLOAD: the caller reads the payload.  NONE: the firmware is not
 * expected to answer, but may (a stray answer is dropped by sequence), so
 * the sequence number is held back for a while after the command.  NEVER:
 * the firmware never answers (a scan request, for one), so the sequence
 * number is free at once and no slot is kept.  A unified command whose
 * option asks for an acknowledgement is always answered, so its builder
 * never says NONE or NEVER.
 */
enum mt792x_mcu_answer {
	MT792X_MCU_ANSWER_NONE = 0,
	MT792X_MCU_ANSWER_STATUS_BYTE = 1,
	MT792X_MCU_ANSWER_UNI_STATUS = 2,
	MT792X_MCU_ANSWER_PAYLOAD = 3,
	MT792X_MCU_ANSWER_NEVER = 4
};

/*
 * One command's identity, filled by the builders of mt792x-cmd*.h.
 *
 * option is used by unified commands only: 0 means the generation's
 * default (connac2: 0x07 always; connac3: 0x07 for a set, 0x03 for a
 * query), anything else is sent as is (connac3 sends 0x06 for the chip
 * configuration and host interface commands).
 */
struct mt792x_mcu_command {
	enum mt792x_mcu_kind kind;
	uint16_t id;
	uint8_t ext_id;
	uint8_t query;
	uint8_t option;
	uint8_t reserved[3];
	enum mt792x_mcu_answer answer;
};

/* Who an event is for. */
enum mt792x_mcu_event_kind {
	/* The answer to a command, matched by sequence. */
	MT792X_MCU_EVENT_ANSWER = 1,
	/* A unified event nobody asked for (option bit 2). */
	MT792X_MCU_EVENT_UNI_UNSOLICITED = 2,
	/* A legacy event nobody asked for (by identifier or sequence 0). */
	MT792X_MCU_EVENT_LEGACY_UNSOLICITED = 3
};

/*
 * What an unsolicited event means, independent of the generation's event
 * numbers (drv_mt792x_mcu_event_identify()).
 */
enum mt792x_mcu_event_id {
	MT792X_MCU_EVENT_ID_OTHER = 0,
	/* The hardware scan of the channel has finished. */
	MT792X_MCU_EVENT_ID_SCAN_DONE = 1,
	/* The beacons of a BSS were lost. */
	MT792X_MCU_EVENT_ID_BEACON_LOSS = 2,
	/* A remain-on-channel request was granted. */
	MT792X_MCU_EVENT_ID_ROC_GRANT = 3,
	/* The firmware crashed and sends its core dump (fatal). */
	MT792X_MCU_EVENT_ID_CORE_DUMP = 4,
	/* A firmware debug or log message (counted, dropped). */
	MT792X_MCU_EVENT_ID_DEBUG = 5,
	/* A transmit-done or transmit-status report of the MCU (counted). */
	MT792X_MCU_EVENT_ID_TX_DONE = 6
};

/* One parsed event; payload points into the caller's frame. */
struct mt792x_mcu_event {
	enum mt792x_mcu_event_kind kind;
	uint16_t length;
	uint8_t eid;
	uint8_t seq;
	uint8_t option;
	uint8_t ext_eid;
	uint8_t reserved[2];
	const uint8_t *payload;
	size_t payload_length;
};

/*
 * Advances a sequence counter and returns the next number in 1..15 (0 is
 * skipped).  *counter holds the last number handed out (0 at start).  The
 * transport skips numbers it still holds; this function does not know them.
 */
uint8_t drv_mt792x_mcu_seq_next(uint8_t *counter);

/*
 * The number of header bytes a command needs: 64 for a non-unified
 * command, 48 for a unified one (both generations), 0 for scatter, NULL or
 * an unknown kind.
 */
size_t drv_mt792x_mcu_header_length(enum mt792x_gen gen,
	const struct mt792x_mcu_command *command);

/*
 * Writes a command's descriptor and header.
 *
 * header receives drv_mt792x_mcu_header_length() bytes; payload_length is
 * the payload that follows them.  Word 0: total length (header and
 * payload), packet format "command" (2) at bits 24:23, queue 0x20 at bits
 * 31:25.  Word 1: connac2 the long-format bit 31 and header format 1 at
 * bits 17:16; connac3 header format 1 at bits 15:14 only.  Then the
 * non-unified header (length without the 32-byte descriptor, queue word
 * 0x8000, command number (0xed for EXT), packet type 0xa0, set/query (N/A
 * 3 for LEGACY, set 1 or query 0 for EXT and CE), sequence, extended
 * number, destination 0, extended-ack 1 for EXT) or the unified header
 * (length, 16-bit command number, packet type 0xa0, sequence, option).
 * Returns 0 with *header_length written; EINVAL for NULL, seq outside
 * 1..15, scatter, or payload_length above MT792X_MCU_PAYLOAD_MAX; ENOBUFS
 * when capacity is too small.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.c (mt76_connac2_mcu_fill_message) and mt7925/mcu.c
 * (mt7925_mcu_fill_message).
 */
int drv_mt792x_mcu_encode(enum mt792x_gen gen,
	const struct mt792x_mcu_command *command, uint8_t seq,
	size_t payload_length, uint8_t *header, size_t capacity,
	size_t *header_length);

/*
 * Parses and classifies an event; frame starts at the receive descriptor
 * of an event packet.
 *
 * Classification, in this order: option bit 2 set: UNI_UNSOLICITED.
 * Connac3: everything else is ANSWER.  Connac2: identifier 0x06 is ANSWER;
 * then identifiers 0x07, 0x0d, 0x0f, 0x13, 0x23, 0x27, 0x96 and 0xf0, the
 * extended identifier 0x87, and sequence 0 are LEGACY_UNSOLICITED; the rest
 * is ANSWER.  (A legacy 0x27 is a debug message; a unified 0x27 is the
 * remain-on-channel grant, which arrives with option bit 2.)  payload is
 * the bytes after the header up to the end the header's length field gives
 * or the frame's end, whichever is shorter.  The length field counts from
 * itself, so that end is the field's offset in the frame (24 on connac2, 32
 * on connac3) plus its value.  Returns 0; EINVAL for NULL or a frame shorter
 * than the header.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/mcu.c (mt7921_mcu_rx_event), mt76_connac_mcu.h (event table),
 * mt7921/mcu.h (rate report extended event), mt7925/mcu.c
 * (mt7925_mcu_rx_event).
 */
int drv_mt792x_mcu_event_parse(enum mt792x_gen gen, const uint8_t *frame,
	size_t length, struct mt792x_mcu_event *event);

/*
 * Names an unsolicited event.
 *
 * Connac2, kind LEGACY_UNSOLICITED: identifier 0x0d SCAN_DONE, 0x13
 * BEACON_LOSS, 0xf0 CORE_DUMP, 0x27 DEBUG, 0x0f TX_DONE; kind
 * UNI_UNSOLICITED: 0x27 ROC_GRANT.  Connac3, kind UNI_UNSOLICITED only:
 * 0x0e SCAN_DONE, 0x0c BEACON_LOSS, 0x27 ROC_GRANT, 0x0a CORE_DUMP, 0x04
 * DEBUG (firmware log), 0x2d TX_DONE.  Everything else, an ANSWER, NULL or
 * an unknown generation: OTHER.  Pure.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (event table, unified event table), mt7921/mcu.c
 * (mt7921_mcu_rx_unsolicited_event, mt7921_mcu_uni_rx_unsolicited_event)
 * and mt7925/mcu.c (mt7925_mcu_uni_rx_unsolicited_event).
 */
enum mt792x_mcu_event_id drv_mt792x_mcu_event_identify(enum mt792x_gen gen,
	const struct mt792x_mcu_event *event);

/*
 * Reads a command's answer from its event.
 *
 * Checks that the event is an ANSWER with sequence seq (else EAGAIN: not
 * this command's answer).  STATUS_BYTE: *status is the byte at offset 32 of
 * a connac2 event, 40 of a connac3 one (4 bytes before the payload).
 * UNI_STATUS: the payload {u8 command number, 3 pad, le32 status}: the
 * number must equal the command's id (else EAGAIN) and *status is the
 * status.  PAYLOAD and NONE: *status is 0.  Returns 0; EAGAIN as above;
 * EINVAL for NULL or a payload too short for the answer kind.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/mcu.c (mt7921_mcu_parse_response) and mt7925/mcu.c
 * (mt7925_mcu_parse_response).
 */
int drv_mt792x_mcu_answer_read(enum mt792x_gen gen,
	const struct mt792x_mcu_command *command, uint8_t seq,
	const struct mt792x_mcu_event *event, int32_t *status);

#endif
