/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x MCU message codec.
 *
 * Declared in mt792x-mcu.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-bytes.h"
#include "mt792x-mcu.h"

/*
 * The event identifiers the driver names.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (MCU_EVENT_SCHED_SCAN_DONE and the other legacy
 * identifiers, MCU_UNI_EVENT_* of the unified table).
 */
#define EVENT2_LEGACY_SCAN_DONE 0x0dU
#define EVENT2_LEGACY_BEACON_LOSS 0x13U
#define EVENT2_LEGACY_CORE_DUMP 0xf0U
#define EVENT2_LEGACY_DEBUG 0x27U
#define EVENT2_LEGACY_TX_DONE 0x0fU
#define EVENT2_UNI_ROC_GRANT 0x27U
#define EVENT3_UNI_SCAN_DONE 0x0eU
#define EVENT3_UNI_BEACON_LOSS 0x0cU
#define EVENT3_UNI_ROC_GRANT 0x27U
#define EVENT3_UNI_CORE_DUMP 0x0aU
#define EVENT3_UNI_FW_LOG 0x04U
#define EVENT3_UNI_TX_DONE 0x2dU

static enum mt792x_mcu_event_id event_identify_connac2_legacy(uint8_t eid);
static enum mt792x_mcu_event_id event_identify_connac3_uni(uint8_t eid);

/*
 * The shape of the transmit descriptor that starts every command.
 *
 * The descriptor is 8 words (32 bytes).  Word 0 carries the total length in
 * bits 15:0, the packet format in bits 24:23 (2 means "command") and the
 * queue in bits 31:25 (0x20 is the firmware's command queue).  Word 1 holds
 * the header format (1 means "command"): connac2 puts it at bits 17:16 and
 * also sets the long-format bit 31, connac3 puts it at bits 15:14.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac2_mac.h (MT_TXD0_*, MT_TXD1_*), mt76_connac3_mac.h (MT_TXD1_*)
 * and mt76_connac_mcu.c (mt76_connac2_mcu_fill_message).
 */
#define DESCRIPTOR_BYTES 32U
#define DESCRIPTOR_PACKET_FORMAT_COMMAND 2UL
#define DESCRIPTOR_PACKET_FORMAT_SHIFT 23U
#define DESCRIPTOR_QUEUE_COMMAND 0x20UL
#define DESCRIPTOR_QUEUE_SHIFT 25U
#define DESCRIPTOR_FORMAT_COMMAND 1UL
#define DESCRIPTOR_GEN2_LONG_FORMAT 0x80000000UL
#define DESCRIPTOR_GEN2_FORMAT_SHIFT 16U
#define DESCRIPTOR_GEN3_FORMAT_SHIFT 14U

/*
 * The command header fields that are the same for every command.
 *
 * The port and queue word of a non-unified header has port 1 at bit 15 and
 * queue 0x20 at bit 10.  The packet type 0xa0 marks a command packet in the
 * long format.  The "set or query" byte says N/A (3) for a bare command, 1
 * for a set and 0 for a query.  An extended command is sent under the bare
 * number 0xed with its own extended number.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (MCU_PQ_ID, MCU_PKT_ID, MCU_Q_*, struct
 * mt76_connac2_mcu_txd, struct mt76_connac2_mcu_uni_txd) and
 * mt76_connac_mcu.c (mt76_connac2_mcu_fill_message).
 */
#define HEADER_PORT_QUEUE_WORD 0x8000U
#define HEADER_PACKET_TYPE 0xa0U
#define HEADER_SET_QUERY_NONE 3U
#define HEADER_SET_QUERY_SET 1U
#define HEADER_SET_QUERY_QUERY 0U
#define HEADER_EXTENDED_NUMBER_BARE 0xedU

/*
 * The offsets, from the start of the header proper (after the descriptor),
 * of the fields the two header layouts share or place differently.
 *
 * A non-unified header: length (2 bytes), port and queue word (2), command
 * number, packet type, set or query, sequence, one reserved byte, extended
 * number, destination, extended acknowledge.  A unified header: length (2),
 * command number (2), one reserved byte, packet type, fragment, sequence,
 * checksum (2), destination, option.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct mt76_connac2_mcu_txd, struct
 * mt76_connac2_mcu_uni_txd).
 */
#define HEADER_LENGTH 0U
#define HEADER_PORT_QUEUE 2U
#define HEADER_UNI_NUMBER 2U
#define HEADER_NUMBER 4U
#define HEADER_PACKET_TYPE_AT 5U
#define HEADER_SET_QUERY_AT 6U
#define HEADER_SEQUENCE 7U
#define HEADER_EXTENDED_NUMBER_AT 9U
#define HEADER_EXTENDED_ACK 11U
#define HEADER_UNI_OPTION 11U

/*
 * The unified header's option byte: bit 0 asks for an answer, bit 1 marks a
 * unified command and bit 2 marks a set (a query leaves it clear).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct mt76_connac2_mcu_uni_txd, MCU_CMD_UNI_EXT_ACK,
 * MCU_CMD_UNI_QUERY_ACK).
 */
#define OPTION_SET_ACKNOWLEDGED 0x07U
#define OPTION_QUERY_ACKNOWLEDGED 0x03U

/*
 * The offsets of an event header's fields, counted from the start of the
 * frame.  A connac2 receive descriptor is 6 words, a connac3 one 8, and the
 * event header follows it: length (2 bytes), packet type and identifier
 * (2), event identifier, sequence, option, one reserved byte, extended
 * identifier, 3 more bytes.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct mt76_connac2_mcu_rxd) and mt7925/mcu.h (struct
 * mt7925_mcu_rxd).
 */
#define EVENT_GEN2_LENGTH_OFFSET 24U
#define EVENT_GEN2_EID_OFFSET 28U
#define EVENT_GEN2_SEQ_OFFSET 29U
#define EVENT_GEN2_OPTION_OFFSET 30U
#define EVENT_GEN2_EXT_EID_OFFSET 32U
#define EVENT_GEN3_LENGTH_OFFSET 32U
#define EVENT_GEN3_EID_OFFSET 36U
#define EVENT_GEN3_SEQ_OFFSET 37U
#define EVENT_GEN3_OPTION_OFFSET 38U
#define EVENT_GEN3_EXT_EID_OFFSET 40U

/*
 * The option bit that marks a unified event nobody asked for.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (MCU_UNI_CMD_UNSOLICITED_EVENT).
 */
#define EVENT_OPTION_UNSOLICITED 0x04U

/*
 * The event identifiers that decide a connac2 event's class.
 *
 * The answer to a command normally carries identifier 0x06.  The others
 * are events the firmware raises on its own, whatever their sequence
 * number: low-power info, scan done, transmit done, beacon loss, scheduled
 * scan done, debug message, RSSI notification and core dump.  The extended
 * identifier 0x87 is the rate report.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (event table) and mt7921/mcu.h (rate report extended
 * event), and the order of tests in mt7921/mcu.c (mt7921_mcu_rx_event).
 */
#define EVENT_ID_ANSWER 0x06U
#define EVENT_ID_LOW_POWER_INFO 0x07U
#define EVENT_ID_SCAN_DONE 0x0dU
#define EVENT_ID_TRANSMIT_DONE 0x0fU
#define EVENT_ID_BEACON_LOSS 0x13U
#define EVENT_ID_SCHEDULED_SCAN_DONE 0x23U
#define EVENT_ID_DEBUG_MESSAGE 0x27U
#define EVENT_ID_RSSI_NOTIFY 0x96U
#define EVENT_ID_CORE_DUMP 0xf0U
#define EVENT_EXT_ID_RATE_REPORT 0x87U

/* The size of the unified answer a command-result event carries. */
#define UNIFIED_ANSWER_BYTES 8U

/* The highest sequence number; the counter is 4 bits and 0 is skipped. */
#define SEQUENCE_MAX 15U

static int mcu_generation_known(enum mt792x_gen gen);
static size_t mcu_event_header_length(enum mt792x_gen gen);
static void mcu_zero(uint8_t *bytes, size_t length);
static int mcu_event_is_legacy_unsolicited(uint8_t eid, uint8_t seq, uint8_t ext_eid);
static int32_t mcu_status_from_word(uint32_t word);

/*
 * Advances a sequence counter and returns the next number.
 *
 * The number is in 1..15; 0 is skipped because it marks an event nobody
 * asked for.  A NULL counter yields 0.
 */
uint8_t
drv_mt792x_mcu_seq_next(
	uint8_t *counter)
{
	uint8_t next;

	/* Refuses a missing counter. */
	if (counter == NULL)
		return 0;

	/* Steps the 4-bit counter, skipping the value that means "no request". */
	next = (uint8_t)((*counter + 1U) & 0x0fU);
	if (next == 0)
		next = 1;

	/* Remembers the number handed out. */
	*counter = next;

	/* Reports the number the caller puts in its command. */
	return next;
}

/*
 * Reports how many header bytes a command needs.
 *
 * A non-unified command takes 64, a unified one 48; a scatter, a missing
 * command, an unknown kind or an unknown generation takes 0.
 */
size_t
drv_mt792x_mcu_header_length(
	enum mt792x_gen gen,
	const struct mt792x_mcu_command *command)
{
	/* Refuses an unknown generation. */
	if (!mcu_generation_known(gen))
		return 0;

	/* Refuses a missing command. */
	if (command == NULL)
		return 0;

	/* Sizes the header by the family of the command number. */
	switch (command->kind) {
	case MT792X_MCU_LEGACY:
	case MT792X_MCU_EXT:
	case MT792X_MCU_CE:
		return MT792X_MCU_HEADER_MAX;
	case MT792X_MCU_UNI:
		return MT792X_MCU_HEADER_UNI;
	default:
		break;
	}

	/* A scatter or an unknown kind has no header. */
	return 0;
}

/*
 * Writes a command's descriptor and header.
 *
 * Nothing is written on an error.  The layout is described in
 * mt792x-mcu.h.
 */
int
drv_mt792x_mcu_encode(
	enum mt792x_gen gen,
	const struct mt792x_mcu_command *command,
	uint8_t seq,
	size_t payload_length,
	uint8_t *header,
	size_t capacity,
	size_t *header_length)
{
	size_t size;
	size_t total;
	uint32_t word;
	uint8_t option;
	uint8_t *proper;

	/* Refuses a missing argument. */
	if (command == NULL || header == NULL || header_length == NULL)
		return EINVAL;

	/* Refuses a generation whose descriptor this module does not know. */
	if (!mcu_generation_known(gen))
		return EINVAL;

	/* Refuses a sequence number outside the 4-bit range without 0. */
	if (seq == 0 || seq > SEQUENCE_MAX)
		return EINVAL;

	/* Refuses a payload no command carries. */
	if (payload_length > MT792X_MCU_PAYLOAD_MAX)
		return EINVAL;

	/* Finds the header size; a scatter and an unknown kind have none. */
	size = drv_mt792x_mcu_header_length(gen, command);
	if (size == 0)
		return EINVAL;

	/* Refuses a number that does not fit the byte of a non-unified header. */
	if (size == MT792X_MCU_HEADER_MAX && command->kind != MT792X_MCU_EXT &&
	    command->id > 0xffU)
		return EINVAL;

	/* Refuses a destination that cannot hold the header. */
	if (capacity < size)
		return ENOBUFS;

	/* Starts from a zeroed header so reserved bytes are zero. */
	mcu_zero(header, size);

	/* Word 0: the total length, the "command" packet format and the queue. */
	total = size + payload_length;
	word = (uint32_t)total;
	word |= (uint32_t)(DESCRIPTOR_PACKET_FORMAT_COMMAND << DESCRIPTOR_PACKET_FORMAT_SHIFT);
	word |= (uint32_t)(DESCRIPTOR_QUEUE_COMMAND << DESCRIPTOR_QUEUE_SHIFT);
	mt792x_le32_store(header, word);

	/* Word 1: the header format, placed where the generation keeps it. */
	if (gen == MT792X_GEN_CONNAC2) {
		word = (uint32_t)DESCRIPTOR_GEN2_LONG_FORMAT;
		word |= (uint32_t)(DESCRIPTOR_FORMAT_COMMAND << DESCRIPTOR_GEN2_FORMAT_SHIFT);
	} else {
		word = (uint32_t)(DESCRIPTOR_FORMAT_COMMAND << DESCRIPTOR_GEN3_FORMAT_SHIFT);
	}
	mt792x_le32_store(header + 4, word);

	/* The header proper counts its length without the descriptor. */
	proper = header + DESCRIPTOR_BYTES;
	mt792x_le16_store(proper + HEADER_LENGTH, (uint16_t)(total - DESCRIPTOR_BYTES));

	/* Fills the unified header, or else the non-unified one. */
	if (command->kind == MT792X_MCU_UNI) {
		/* The 16-bit command number, the packet type and the sequence. */
		mt792x_le16_store(proper + HEADER_UNI_NUMBER, command->id);
		proper[HEADER_PACKET_TYPE_AT] = HEADER_PACKET_TYPE;
		proper[HEADER_SEQUENCE] = seq;

		/*
		 * The option: a command that names one keeps it, otherwise
		 * connac2 always sends "set, acknowledged" and connac3 sends
		 * "query, acknowledged" for a query.
		 */
		option = command->option;
		if (option == 0) {
			option = OPTION_SET_ACKNOWLEDGED;
			if (gen == MT792X_GEN_CONNAC3 && command->query != 0)
				option = OPTION_QUERY_ACKNOWLEDGED;
		}
		proper[HEADER_UNI_OPTION] = option;
	} else {
		/* The port and queue word, the packet type and the sequence. */
		mt792x_le16_store(proper + HEADER_PORT_QUEUE, HEADER_PORT_QUEUE_WORD);
		proper[HEADER_PACKET_TYPE_AT] = HEADER_PACKET_TYPE;
		proper[HEADER_SEQUENCE] = seq;

		/* The command number: an extended command goes under 0xed. */
		if (command->kind == MT792X_MCU_EXT) {
			proper[HEADER_NUMBER] = HEADER_EXTENDED_NUMBER_BARE;
			proper[HEADER_EXTENDED_NUMBER_AT] = command->ext_id;
			proper[HEADER_EXTENDED_ACK] = 1;
		} else {
			proper[HEADER_NUMBER] = (uint8_t)command->id;
		}

		/* A bare command is "not applicable"; the others say set or query. */
		if (command->kind == MT792X_MCU_LEGACY) {
			proper[HEADER_SET_QUERY_AT] = HEADER_SET_QUERY_NONE;
		} else if (command->query != 0) {
			proper[HEADER_SET_QUERY_AT] = HEADER_SET_QUERY_QUERY;
		} else {
			proper[HEADER_SET_QUERY_AT] = HEADER_SET_QUERY_SET;
		}
	}

	/* Publishes the header size the caller puts in front of the payload. */
	*header_length = size;

	/* Succeeded: the descriptor and header are written. */
	return 0;
}

/*
 * Parses and classifies an event.
 *
 * The classification order is documented in mt792x-mcu.h.  The payload
 * runs from the end of the header to the end the header's length field
 * gives or the end of the frame, whichever is first.  The length field
 * counts from itself (the receive descriptor before it is not counted), so
 * the end is the field's offset plus its value.
 */
int
drv_mt792x_mcu_event_parse(
	enum mt792x_gen gen,
	const uint8_t *frame,
	size_t length,
	struct mt792x_mcu_event *event)
{
	size_t header_size;
	size_t length_offset;
	size_t eid_offset;
	size_t seq_offset;
	size_t option_offset;
	size_t ext_eid_offset;
	size_t end;
	uint16_t declared;

	/* Refuses a missing argument. */
	if (frame == NULL || event == NULL)
		return EINVAL;

	/* Refuses a generation whose event header this module does not know. */
	if (!mcu_generation_known(gen))
		return EINVAL;

	/* Picks the field offsets of the generation's event header. */
	header_size = mcu_event_header_length(gen);
	if (gen == MT792X_GEN_CONNAC2) {
		length_offset = EVENT_GEN2_LENGTH_OFFSET;
		eid_offset = EVENT_GEN2_EID_OFFSET;
		seq_offset = EVENT_GEN2_SEQ_OFFSET;
		option_offset = EVENT_GEN2_OPTION_OFFSET;
		ext_eid_offset = EVENT_GEN2_EXT_EID_OFFSET;
	} else {
		length_offset = EVENT_GEN3_LENGTH_OFFSET;
		eid_offset = EVENT_GEN3_EID_OFFSET;
		seq_offset = EVENT_GEN3_SEQ_OFFSET;
		option_offset = EVENT_GEN3_OPTION_OFFSET;
		ext_eid_offset = EVENT_GEN3_EXT_EID_OFFSET;
	}

	/* Refuses a frame that cannot hold the whole event header. */
	if (length < header_size)
		return EINVAL;

	/* Reads the header's fields. */
	declared = mt792x_le16_load(frame + length_offset);
	event->length = declared;
	event->eid = frame[eid_offset];
	event->seq = frame[seq_offset];
	event->option = frame[option_offset];
	event->ext_eid = frame[ext_eid_offset];
	event->reserved[0] = 0;
	event->reserved[1] = 0;

	/* Cuts the payload at the declared end or the frame's end. */
	end = length_offset + (size_t)declared;
	if (end > length)
		end = length;
	event->payload = frame + header_size;
	event->payload_length = 0;
	if (end > header_size)
		event->payload_length = end - header_size;

	/* Classifies the event: option bit 2 marks a unified event nobody asked for. */
	if ((event->option & EVENT_OPTION_UNSOLICITED) != 0) {
		event->kind = MT792X_MCU_EVENT_UNI_UNSOLICITED;
	} else if (gen == MT792X_GEN_CONNAC3) {
		/* Connac3 tells events apart by the option bit alone. */
		event->kind = MT792X_MCU_EVENT_ANSWER;
	} else if (event->eid == EVENT_ID_ANSWER) {
		/* Identifier 0x06 is an answer even with sequence 0. */
		event->kind = MT792X_MCU_EVENT_ANSWER;
	} else if (mcu_event_is_legacy_unsolicited(event->eid, event->seq, event->ext_eid)) {
		event->kind = MT792X_MCU_EVENT_LEGACY_UNSOLICITED;
	} else {
		event->kind = MT792X_MCU_EVENT_ANSWER;
	}

	/* Succeeded: the event is parsed and classified. */
	return 0;
}

/*
 * Reads a command's answer from its event.
 *
 * *status is written only on success.  The answer kinds are described in
 * mt792x-mcu.h.
 */
int
drv_mt792x_mcu_answer_read(
	enum mt792x_gen gen,
	const struct mt792x_mcu_command *command,
	uint8_t seq,
	const struct mt792x_mcu_event *event,
	int32_t *status)
{
	uint32_t word;

	/* Refuses a missing argument. */
	if (command == NULL || event == NULL || status == NULL)
		return EINVAL;

	/* Refuses a generation whose event header this module does not know. */
	if (!mcu_generation_known(gen))
		return EINVAL;

	/* Leaves an event that belongs to another command or to nobody. */
	if (event->kind != MT792X_MCU_EVENT_ANSWER)
		return EAGAIN;
	if (event->seq != seq)
		return EAGAIN;

	/* Reads the answer the way the command asked for it. */
	switch (command->answer) {
	case MT792X_MCU_ANSWER_STATUS_BYTE:
		/*
		 * The status byte sits in the header where the extended
		 * identifier is (offset 32 on connac2, 40 on connac3).
		 */
		*status = (int32_t)event->ext_eid;
		return 0;
	case MT792X_MCU_ANSWER_UNI_STATUS:
		/* Refuses a payload too short to hold the unified result. */
		if (event->payload == NULL || event->payload_length < UNIFIED_ANSWER_BYTES)
			return EINVAL;

		/* Leaves an answer that echoes another command number. */
		if (event->payload[0] != (uint8_t)(command->id & 0xffU))
			return EAGAIN;

		/* Reads the 32-bit status that follows the echoed number and 3 pad bytes. */
		word = mt792x_le32_load(event->payload + 4);
		*status = mcu_status_from_word(word);
		return 0;
	case MT792X_MCU_ANSWER_PAYLOAD:
	case MT792X_MCU_ANSWER_NONE:
	case MT792X_MCU_ANSWER_NEVER:
		/* The caller reads the payload itself; the status is clean. */
		*status = 0;
		return 0;
	default:
		break;
	}

	/* Refuses an answer kind this module does not know. */
	return EINVAL;
}

/* Tells whether the generation's descriptor and header formats are known. */
static int
mcu_generation_known(
	enum mt792x_gen gen)
{
	/* Connac2 is known. */
	if (gen == MT792X_GEN_CONNAC2)
		return 1;

	/* Connac3 is known. */
	if (gen == MT792X_GEN_CONNAC3)
		return 1;

	/* Any other value names no generation. */
	return 0;
}

/* Gives the size of the receive descriptor and event header of a generation. */
static size_t
mcu_event_header_length(
	enum mt792x_gen gen)
{
	/* Connac3 has the longer receive descriptor. */
	if (gen == MT792X_GEN_CONNAC3)
		return MT792X_MCU_EVENT_HEADER_GEN3;

	/* Connac2's receive descriptor is the shorter one. */
	return MT792X_MCU_EVENT_HEADER_GEN2;
}

/* Clears a byte range. */
static void
mcu_zero(
	uint8_t *bytes,
	size_t length)
{
	size_t index;

	/* Clears every byte. */
	for (index = 0; index < length; index++)
		bytes[index] = 0;
}

/*
 * Tells whether a connac2 event is one the firmware raised on its own.
 *
 * A fixed list of identifiers, the rate report extended identifier and a
 * sequence of 0 all mark such an event.
 */
static int
mcu_event_is_legacy_unsolicited(
	uint8_t eid,
	uint8_t seq,
	uint8_t ext_eid)
{
	/* Recognizes the identifiers the firmware raises by itself. */
	switch (eid) {
	case EVENT_ID_LOW_POWER_INFO:
	case EVENT_ID_SCAN_DONE:
	case EVENT_ID_TRANSMIT_DONE:
	case EVENT_ID_BEACON_LOSS:
	case EVENT_ID_SCHEDULED_SCAN_DONE:
	case EVENT_ID_DEBUG_MESSAGE:
	case EVENT_ID_RSSI_NOTIFY:
	case EVENT_ID_CORE_DUMP:
		return 1;
	default:
		break;
	}

	/* Recognizes the rate report by its extended identifier. */
	if (ext_eid == EVENT_EXT_ID_RATE_REPORT)
		return 1;

	/* Recognizes an event nobody asked for by its sequence. */
	if (seq == 0)
		return 1;

	/* This event answers a command. */
	return 0;
}

/*
 * Converts the 32-bit status word to a signed value.
 *
 * A word above 0x7fffffff is read as its two's-complement negative without
 * relying on an implementation-defined conversion.
 */
static int32_t
mcu_status_from_word(
	uint32_t word)
{
	/* Keeps the non-negative range as is. */
	if (word <= 0x7fffffffUL)
		return (int32_t)word;

	/* A high word is the negative number with the same bits. */
	return -(int32_t)(~word) - 1;
}

/*
 * Names an unsolicited event by its generation's numbers.
 *
 * Connac2 numbers legacy events by identifier and has one unified event, the
 * remain-on-channel grant.  Connac3 sends every unsolicited event as a
 * unified one.  The kind is part of the name: the same number in another
 * kind is another event.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (event table, unified event table), mt7921/mcu.c
 * (mt7921_mcu_rx_unsolicited_event, mt7921_mcu_uni_rx_unsolicited_event)
 * and mt7925/mcu.c (mt7925_mcu_uni_rx_unsolicited_event).
 */
enum mt792x_mcu_event_id
drv_mt792x_mcu_event_identify(
	enum mt792x_gen gen,
	const struct mt792x_mcu_event *event)
{
	enum mt792x_mcu_event_id id;

	/* A missing event means nothing. */
	if (event == NULL)
		return MT792X_MCU_EVENT_ID_OTHER;

	/* Connac2 names legacy events by identifier and one unified event. */
	if (gen == MT792X_GEN_CONNAC2) {
		if (event->kind == MT792X_MCU_EVENT_LEGACY_UNSOLICITED) {
			/* Looks the legacy identifier up. */
			id = event_identify_connac2_legacy(event->eid);

			/* Reports what the identifier means. */
			return id;
		}
		if (event->kind != MT792X_MCU_EVENT_UNI_UNSOLICITED)
			return MT792X_MCU_EVENT_ID_OTHER;
		if (event->eid == EVENT2_UNI_ROC_GRANT)
			return MT792X_MCU_EVENT_ID_ROC_GRANT;

		/* The event is not one the driver names. */
		return MT792X_MCU_EVENT_ID_OTHER;
	}

	/* An answer, a legacy event of connac3 or an unknown generation is not named. */
	if (gen != MT792X_GEN_CONNAC3)
		return MT792X_MCU_EVENT_ID_OTHER;
	if (event->kind != MT792X_MCU_EVENT_UNI_UNSOLICITED)
		return MT792X_MCU_EVENT_ID_OTHER;

	/* Looks the unified identifier up. */
	id = event_identify_connac3_uni(event->eid);

	/* Reports what the identifier means. */
	return id;
}

/* Names a legacy event of connac2 by its identifier. */
static enum mt792x_mcu_event_id
event_identify_connac2_legacy(
	uint8_t eid)
{
	/* The legacy identifiers the driver names. */
	if (eid == EVENT2_LEGACY_SCAN_DONE)
		return MT792X_MCU_EVENT_ID_SCAN_DONE;
	if (eid == EVENT2_LEGACY_BEACON_LOSS)
		return MT792X_MCU_EVENT_ID_BEACON_LOSS;
	if (eid == EVENT2_LEGACY_CORE_DUMP)
		return MT792X_MCU_EVENT_ID_CORE_DUMP;
	if (eid == EVENT2_LEGACY_DEBUG)
		return MT792X_MCU_EVENT_ID_DEBUG;
	if (eid == EVENT2_LEGACY_TX_DONE)
		return MT792X_MCU_EVENT_ID_TX_DONE;

	/* Any other identifier is not named. */
	return MT792X_MCU_EVENT_ID_OTHER;
}

/* Names a unified event of connac3 by its identifier. */
static enum mt792x_mcu_event_id
event_identify_connac3_uni(
	uint8_t eid)
{
	/* The unified identifiers the driver names. */
	if (eid == EVENT3_UNI_SCAN_DONE)
		return MT792X_MCU_EVENT_ID_SCAN_DONE;
	if (eid == EVENT3_UNI_BEACON_LOSS)
		return MT792X_MCU_EVENT_ID_BEACON_LOSS;
	if (eid == EVENT3_UNI_ROC_GRANT)
		return MT792X_MCU_EVENT_ID_ROC_GRANT;
	if (eid == EVENT3_UNI_CORE_DUMP)
		return MT792X_MCU_EVENT_ID_CORE_DUMP;
	if (eid == EVENT3_UNI_FW_LOG)
		return MT792X_MCU_EVENT_ID_DEBUG;
	if (eid == EVENT3_UNI_TX_DONE)
		return MT792X_MCU_EVENT_ID_TX_DONE;

	/* Any other identifier is not named. */
	return MT792X_MCU_EVENT_ID_OTHER;
}
