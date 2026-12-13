/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The few 802.11 frame facts the MT792x transmit and receive codecs need:
 * the length of a header, and moving the CCMP header out of and back into
 * a frame.  The chip encrypts and decrypts with its own CCMP header and MIC,
 * while the common WLAN layer builds and reads frames that carry them.
 * Pure.
 */

#ifndef KERN_DRIVERS_MT792X_FRAME_H
#define KERN_DRIVERS_MT792X_FRAME_H

#include <stddef.h>
#include <stdint.h>

/* The CCMP header and MIC sizes. */
#define MT792X_CCMP_HEADER_SIZE 8U
#define MT792X_CCMP_MIC_SIZE 8U

/*
 * The 802.11 MAC header length of a frame: 24 for management and non-QoS
 * data without the fourth address, +6 for four addresses, +2 for QoS data,
 * +4 when the Order bit is set on a QoS data frame (HT Control).  Control
 * frames are refused.  The Order bit of a management frame is ignored: 24
 * is returned although IEEE Std 802.11-2020 also adds the 4-byte HT Control
 * field to a management frame with the Order bit set.  This driver sends no
 * management frame with the Order bit and never strips or restores CCMP in
 * a management frame, the only uses of the length; a caller that needs the
 * header length of a received +HTC management frame must not use this
 * function.  Returns 0 with *header_length; EINVAL for NULL, a control
 * frame or a frame shorter than its header.
 */
int drv_mt792x_frame_header_length(const uint8_t *frame, size_t length,
	size_t *header_length);

/*
 * Copies a protected frame without its CCMP header, for the chip to
 * encrypt.  Writes header, then payload after the 8 CCMP bytes; the
 * Protected bit stays set.  Returns 0 with *out_length = length - 8;
 * EINVAL for NULL, a frame whose Protected bit is clear or that is shorter
 * than header + 8; ENOBUFS when capacity is too small.
 */
int drv_mt792x_frame_ccmp_strip(const uint8_t *frame, size_t length,
	uint8_t *out, size_t capacity, size_t *out_length);

/*
 * Rebuilds a frame the chip decrypted: header, the CCMP header built from
 * packet_number and key_index (ExtIV set), the payload, and 8 zero bytes
 * where the MIC was.  The frame's Protected bit must be set (the chip keeps
 * it on decrypted frames).  Returns 0 with *out_length = length + 16;
 * EINVAL for NULL, a clear Protected bit, key_index above 3, a packet
 * number above 2^48 - 1 or a frame shorter than its header; ENOBUFS when
 * capacity is too small.
 */
int drv_mt792x_frame_ccmp_restore(const uint8_t *frame, size_t length,
	uint64_t packet_number, uint8_t key_index, uint8_t *out, size_t capacity,
	size_t *out_length);

#endif
