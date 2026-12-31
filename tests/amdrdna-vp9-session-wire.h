/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The libvulkan side of the host test of the amdrdna executor's VP9 decode
 * (tests/amdrdna-vp9-session-host-test.c): each function writes one
 * structure as libvulkan's own video encoders write it, behind its
 * presence word, into out, and reports its bytes (0 when it does not fit
 * or an encoder refused it).
 */

#ifndef AMDRDNA_VP9_SESSION_WIRE_H
#define AMDRDNA_VP9_SESSION_WIRE_H

#include <stddef.h>
#include <stdint.h>

#include <vulkan/vulkan.h>

/* The most slots a decode of the test names. */
#define WIRE_SLOTS		5U

/* What a session is asked for: its largest picture, slots and references, its profile and its standard header. */
struct wire_vp9_session {
	uint32_t width;
	uint32_t height;
	uint32_t slots;
	uint32_t references;
	uint32_t profile;
	uint32_t depth;
	const char *name;
	uint32_t version;
};

/*
 * One VP9 decode: the bitstream range, the output and its coded extent, the
 * setup slot (-1 for none), the slot of each of the last, golden and
 * alternate references, the slots the decode lists with each's extent, the
 * three offsets of the headers, and the picture information.
 */
struct wire_vp9_decode {
	uint64_t buffer;
	uint64_t offset;
	uint64_t range;
	uint64_t view;
	uint32_t width;
	uint32_t height;
	int32_t setup;
	int32_t names[3];
	uint32_t slot_count;
	int32_t slots[WIRE_SLOTS];
	uint32_t slot_width[WIRE_SLOTS];
	uint32_t slot_height[WIRE_SLOTS];
	uint32_t header_offset;
	uint32_t compressed_offset;
	uint32_t tiles_offset;
	StdVideoDecodeVP9PictureInfo std;
	StdVideoVP9ColorConfig color;
	StdVideoVP9LoopFilter filter;
	StdVideoVP9Segmentation segmentation;
};

size_t wire_capabilities(uint32_t profile, uint32_t depth, uint8_t *out, size_t capacity);
size_t wire_format_query(uint32_t profile, uint32_t depth, uint8_t *out, size_t capacity);
size_t wire_session(const struct wire_vp9_session *wanted, uint8_t *out, size_t capacity);
size_t wire_parameters(uint64_t session, uint8_t *out, size_t capacity);
size_t wire_bind(uint64_t memory, uint64_t offset, uint64_t size, uint8_t *out, size_t capacity);
size_t wire_begin(uint64_t session, uint8_t *out, size_t capacity);
size_t wire_control(uint32_t flags, uint8_t *out, size_t capacity);
size_t wire_end(uint8_t *out, size_t capacity);
size_t wire_decode(const struct wire_vp9_decode *wanted, uint8_t *out, size_t capacity);

#endif
