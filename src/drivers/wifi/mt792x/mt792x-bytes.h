/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Little-endian loads and stores for the MT792x driver's pure modules.
 *
 * Every structure the chip reads or writes (DMA descriptors, transmit and
 * receive descriptors, MCU commands and events, firmware headers except the
 * patch header) is little-endian; the patch header is big-endian.  These
 * helpers read and write byte arrays so the codecs give the same bytes on
 * every host.  None of them checks bounds: the caller has checked that the
 * whole field lies inside its buffer.
 *
 * Conventions shared by every pure module of this driver (they hold for each
 * function declared in the mt792x-*.h headers unless its comment says
 * otherwise):
 *   - Functions return 0 or a positive errno value from <uapi/errno.h>:
 *     EINVAL for a malformed or impossible input, ENOBUFS for a destination
 *     that is too small or a pool that is empty, ERANGE for a value outside
 *     the window the state allows, ENOENT for "nothing (more) to return",
 *     ENOTSUP for a feature or generation not built yet, EAGAIN for "not yet,
 *     try again later".
 *   - On an error the function writes no output argument unless its comment
 *     says which ones it clears.
 *   - Inputs from the chip or from a file are untrusted: a function never
 *     reads or writes outside the buffers it was given, never loops without
 *     bound and never shifts a signed value or by 32 or more.
 *   - Pure modules take no lock, allocate nothing and keep no global state.
 */

#ifndef KERN_DRIVERS_MT792X_BYTES_H
#define KERN_DRIVERS_MT792X_BYTES_H

#include <stdint.h>

/* Reads a little-endian 16-bit value. */
static __inline uint16_t
mt792x_le16_load(const uint8_t *bytes)
{
	return (uint16_t)((uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8));
}

/* Reads a little-endian 32-bit value. */
static __inline uint32_t
mt792x_le32_load(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
		((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Reads a big-endian 32-bit value (the patch file header only). */
static __inline uint32_t
mt792x_be32_load(const uint8_t *bytes)
{
	return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
		((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
}

/* Writes a little-endian 16-bit value. */
static __inline void
mt792x_le16_store(uint8_t *bytes, uint16_t value)
{
	bytes[0] = (uint8_t)(value & 0xffU);
	bytes[1] = (uint8_t)(value >> 8);
}

/* Writes a little-endian 32-bit value. */
static __inline void
mt792x_le32_store(uint8_t *bytes, uint32_t value)
{
	bytes[0] = (uint8_t)(value & 0xffU);
	bytes[1] = (uint8_t)((value >> 8) & 0xffU);
	bytes[2] = (uint8_t)((value >> 16) & 0xffU);
	bytes[3] = (uint8_t)(value >> 24);
}

#endif
