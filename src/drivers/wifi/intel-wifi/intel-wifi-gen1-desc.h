/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi first-generation PCIe transport: encoding and decoding the
 * descriptors the 8000 and 9000 families share with the host (the layouts are
 * in intel-wifi-gen1-regs.h).  Every function works on caller memory only.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_GEN1_DESC_H
#define KERN_DRIVERS_INTEL_WIFI_GEN1_DESC_H

#include "intel-wifi-gen1-regs.h"
#include "intel-wifi-internal.h"

#include <stddef.h>
#include <stdint.h>

/* Encodes a TFD of 1 to 20 buffers, each below 2^36 and shorter than 4096 bytes. */
int drv_intel_wifi_gen1_tfd_encode(uint8_t output[INTEL_WIFI_GEN1_TFD_SIZE], const struct intel_wifi_tfd_buffer *buffers, size_t buffer_count);

/* Encodes the 8000 family's receive descriptor of a 256-byte aligned buffer. */
int drv_intel_wifi_gen1_rbd_encode(uint8_t output[4], uint64_t address);

/* Encodes the 9000 family's free descriptor of a 4 KiB aligned buffer and its id (1 to 4095). */
int drv_intel_wifi_gen1_free_encode(uint8_t output[8], uint64_t address, uint16_t buffer_id);

/* Decodes the 9000 family's used descriptor: the id of the filled buffer. */
uint16_t drv_intel_wifi_gen1_used_decode(const uint8_t input[4]);

/* Decodes the receive status: the index of the last closed buffer (12 bits). */
uint16_t drv_intel_wifi_gen1_rx_status_closed(const uint8_t input[2]);

/*
 * Writes the byte-count entry of a queue's frame: its length in dwords (the
 * frame, the 4-byte CRC and delimiter each, and the 8-byte CCMP MIC when
 * ccmp is nonzero) | station << 12, also at 256 + index below 64.
 */
int drv_intel_wifi_gen1_byte_count_write(uint8_t *table, size_t table_size, unsigned queue, unsigned index, size_t frame_length, uint8_t station, int ccmp);

/*
 * Writes the entry of a retired frame: one dword | station << 12, also at
 * 256 + index below 64, so the scheduler never counts the frame again.
 */
int drv_intel_wifi_gen1_byte_count_invalidate(uint8_t *table, size_t table_size, unsigned queue, unsigned index, uint8_t station);

/*
 * Finds the packet at *offset of a receive buffer: its total length
 * (including its first word) in *length, and the next packet's offset in
 * *offset.  Reports INTEL_WIFI_MISSING at the end of the buffer.
 */
int drv_intel_wifi_gen1_rb_next(const uint8_t *buffer, size_t buffer_size, size_t *offset, size_t *packet_offset, size_t *length);

#endif
