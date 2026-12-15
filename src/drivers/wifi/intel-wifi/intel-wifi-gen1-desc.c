/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi first-generation PCIe transport: descriptor encoding.
 *
 * The layouts are in intel-wifi-gen1-regs.h.
 */

#include "intel-wifi-gen1-desc.h"
#include <drivers/kapi/kcrt.h>

#include <stddef.h>
#include <stdint.h>

/*
 * The bytes of CRC and delimiter, and of the CCMP MIC, a frame's count adds.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
 * (iwl_txq_gen1_update_byte_cnt_tbl: the 4-byte CRC, the 4-byte delimiter
 * and the 8-byte CCMP MIC added to the length, counted in dwords).
 */
#define IWIFI_GEN1_CRC_AND_DELIMITER	8U
#define IWIFI_GEN1_CCMP_MIC		8U

/* The longest length a byte-count entry or a TB carries (12 bits). */
#define IWIFI_GEN1_TWELVE_BITS		0x0fffU

static int iwifi_gen1_byte_count_put(uint8_t *table, size_t table_size, unsigned queue, unsigned index, uint16_t length, uint8_t station);
static void iwifi_gen1_put_le16(uint8_t *bytes, uint16_t value);
static void iwifi_gen1_put_le32(uint8_t *bytes, uint32_t value);
static uint32_t iwifi_gen1_get_le32(const uint8_t *bytes);

/*
 * Encodes a TFD of 1 to 20 buffers.
 */
int
drv_intel_wifi_gen1_tfd_encode(
	uint8_t output[INTEL_WIFI_GEN1_TFD_SIZE],
	const struct intel_wifi_tfd_buffer *buffers,
	size_t buffer_count)
{
	uint8_t *entry;
	size_t index;

	/* Refuses missing arguments and a count out of range. */
	if (output == NULL ||
	    buffers == NULL ||
	    buffer_count == 0U ||
	    buffer_count > INTEL_WIFI_GEN1_TFD_BUFFERS_MAX) {
		return INTEL_WIFI_INVALID;
	}

	/* Refuses a buffer beyond 36 bits, empty or too long. */
	for (index = 0U; index < buffer_count; index++) {
		if ((buffers[index].address >> INTEL_WIFI_GEN1_ADDRESS_BITS) != 0U ||
		    buffers[index].length == 0U ||
		    buffers[index].length > IWIFI_GEN1_TWELVE_BITS) {
			return INTEL_WIFI_INVALID;
		}
	}

	/* The buffer count in byte 3, then the buffers from byte 4. */
	kern_memset(output, 0, INTEL_WIFI_GEN1_TFD_SIZE);
	output[3] = (uint8_t)buffer_count;
	for (index = 0U; index < buffer_count; index++) {
		entry = output + 4U + index * 6U;
		iwifi_gen1_put_le32(entry, (uint32_t)buffers[index].address);
		iwifi_gen1_put_le16(entry + 4U,
				    (uint16_t)((buffers[index].length << 4) |
					       (uint16_t)((buffers[index].address >> 32) & 0xfU)));
	}

	/* Succeeded. */
	return INTEL_WIFI_SUCCESS;
}

/*
 * Encodes the 8000 family's receive descriptor.
 */
int
drv_intel_wifi_gen1_rbd_encode(
	uint8_t output[4],
	uint64_t address)
{
	/* Refuses a missing output, and a buffer unaligned or beyond 36 bits. */
	if (output == NULL ||
	    address == 0U ||
	    (address & 0xffU) != 0U ||
	    (address >> INTEL_WIFI_GEN1_ADDRESS_BITS) != 0U) {
		return INTEL_WIFI_INVALID;
	}

	/* Succeeded: the address in 256-byte units. */
	iwifi_gen1_put_le32(output, (uint32_t)(address >> 8));
	return INTEL_WIFI_SUCCESS;
}

/*
 * Encodes the 9000 family's free descriptor.
 */
int
drv_intel_wifi_gen1_free_encode(
	uint8_t output[8],
	uint64_t address,
	uint16_t buffer_id)
{
	uint64_t word;

	/* Refuses a missing output, an unaligned or wide buffer, and an id out of range. */
	if (output == NULL ||
	    address == 0U ||
	    (address & 0xfffU) != 0U ||
	    (address >> INTEL_WIFI_GEN1_ADDRESS_BITS) != 0U ||
	    buffer_id == 0U ||
	    buffer_id > IWIFI_GEN1_TWELVE_BITS) {
		return INTEL_WIFI_INVALID;
	}

	/* Succeeded: the address with the id in its low 12 bits. */
	word = address | buffer_id;
	iwifi_gen1_put_le32(output, (uint32_t)word);
	iwifi_gen1_put_le32(output + 4U, (uint32_t)(word >> 32));
	return INTEL_WIFI_SUCCESS;
}

/*
 * Decodes the 9000 family's used descriptor.
 */
uint16_t
drv_intel_wifi_gen1_used_decode(
	const uint8_t input[4])
{
	return (uint16_t)(iwifi_gen1_get_le32(input) & INTEL_WIFI_GEN1_RX_INDEX_MASK);
}

/*
 * Decodes the index of the last closed receive buffer.
 */
uint16_t
drv_intel_wifi_gen1_rx_status_closed(
	const uint8_t input[2])
{
	uint16_t word;

	/* The low 12 bits of the first 16-bit word. */
	word = (uint16_t)((uint16_t)input[0] | ((uint16_t)input[1] << 8));
	return (uint16_t)(word & INTEL_WIFI_GEN1_RX_INDEX_MASK);
}

/*
 * Writes the byte-count entry of a queue's frame.
 */
int
drv_intel_wifi_gen1_byte_count_write(
	uint8_t *table,
	size_t table_size,
	unsigned queue,
	unsigned index,
	size_t frame_length,
	uint8_t station,
	int ccmp)
{
	size_t length;

	/* The length in dwords, rounded up; refuses one beyond 12 bits. */
	length = frame_length + IWIFI_GEN1_CRC_AND_DELIMITER;
	if (ccmp)
		length += IWIFI_GEN1_CCMP_MIC;
	length = (length + 3U) / 4U;
	if (frame_length == 0U || length > IWIFI_GEN1_TWELVE_BITS)
		return INTEL_WIFI_INVALID;

	/* Writes the entry and its copy. */
	return iwifi_gen1_byte_count_put(table, table_size, queue, index,
					 (uint16_t)length, station);
}

/*
 * Writes the byte-count entry of a retired frame.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
 * (iwl_txq_gen1_inval_byte_cnt_tbl: the one-dword entry).
 */
int
drv_intel_wifi_gen1_byte_count_invalidate(
	uint8_t *table,
	size_t table_size,
	unsigned queue,
	unsigned index,
	uint8_t station)
{
	/* One dword: the scheduler never reads it as a frame. */
	return iwifi_gen1_byte_count_put(table, table_size, queue, index, 1U,
					 station);
}

/*
 * Finds the packet at *offset of a receive buffer.
 */
int
drv_intel_wifi_gen1_rb_next(
	const uint8_t *buffer,
	size_t buffer_size,
	size_t *offset,
	size_t *packet_offset,
	size_t *length)
{
	uint32_t word;
	size_t start;
	size_t total;

	/* Refuses missing arguments. */
	if (buffer == NULL || offset == NULL || packet_offset == NULL ||
	    length == NULL) {
		return INTEL_WIFI_INVALID;
	}

	/* The end: no room for a packet's first word and command header. */
	start = *offset;
	if (start >= buffer_size || buffer_size - start <= 8U)
		return INTEL_WIFI_MISSING;

	/* The end mark. */
	word = iwifi_gen1_get_le32(buffer + start);
	if (word == INTEL_WIFI_GEN1_RX_PACKET_END)
		return INTEL_WIFI_MISSING;

	/* A packet shorter than its header, or beyond the buffer, ends it too. */
	total = (size_t)(word & INTEL_WIFI_GEN1_RX_LENGTH_MASK) + 4U;
	if (total < 8U || total > buffer_size - start)
		return INTEL_WIFI_MISSING;

	/* Succeeded: the packet, and the next one 64-byte aligned after it. */
	*packet_offset = start;
	*length = total;
	*offset = start + ((total + INTEL_WIFI_GEN1_RX_PACKET_ALIGN - 1U) &
			   ~((size_t)INTEL_WIFI_GEN1_RX_PACKET_ALIGN - 1U));
	return INTEL_WIFI_SUCCESS;
}

/*
 * Writes a byte-count entry (length in dwords | station << 12) of a queue's
 * TFD, and its copy past the ring for the first 64 TFDs.
 */
static int
iwifi_gen1_byte_count_put(
	uint8_t *table,
	size_t table_size,
	unsigned queue,
	unsigned index,
	uint16_t length,
	uint8_t station)
{
	size_t base;
	uint16_t entry;

	/* Refuses a missing table, a queue or index out of range and a wide station. */
	if (table == NULL ||
	    queue >= INTEL_WIFI_GEN1_BYTE_COUNT_QUEUES ||
	    index >= INTEL_WIFI_GEN1_TFD_RING_SIZE ||
	    station > 0xfU) {
		return INTEL_WIFI_INVALID;
	}

	/* Refuses a table too small for the queue. */
	base = (size_t)queue * INTEL_WIFI_GEN1_BYTE_COUNT_ENTRIES * 2U;
	if (table_size < base + INTEL_WIFI_GEN1_BYTE_COUNT_ENTRIES * 2U)
		return INTEL_WIFI_INVALID;
	entry = (uint16_t)(length | ((uint16_t)station << 12));

	/* The entry, and its copy past the ring for the first 64. */
	iwifi_gen1_put_le16(table + base + (size_t)index * 2U, entry);
	if (index < INTEL_WIFI_GEN1_BYTE_COUNT_DUPLICATED) {
		iwifi_gen1_put_le16(table + base +
				    (size_t)(INTEL_WIFI_GEN1_TFD_RING_SIZE + index) * 2U,
				    entry);
	}

	/* Succeeded. */
	return INTEL_WIFI_SUCCESS;
}

/* Stores a 16-bit word, least significant byte first. */
static void
iwifi_gen1_put_le16(
	uint8_t *bytes,
	uint16_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}

/* Stores a 32-bit word, least significant byte first. */
static void
iwifi_gen1_put_le32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
	bytes[2] = (uint8_t)(value >> 16);
	bytes[3] = (uint8_t)(value >> 24);
}

/* Reads a 32-bit word, least significant byte first. */
static uint32_t
iwifi_gen1_get_le32(
	const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
	       ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}
