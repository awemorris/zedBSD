/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the VP9 state that Intel's decoder needs
 * (src/drivers/gpu/video/vp9-hcp.c) and of the i915 builder's commands for
 * one picture (src/drivers/gpu/i915/vk/vk-video-hcp.c): the sizes of the
 * session's memory, the layout of a frame context, the rules of what is
 * kept from one picture to the next, the dwords of the picture and segment
 * states and the order and the addresses of the commands.  The positions
 * expected are those of the context's layout and of the commands' fields,
 * worked out by hand, not read from the code under test; the values of the
 * probabilities and quantizers are the shared tables'.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "drivers/gpu/i915/vk/vk-video-hcp.h"
#include "drivers/gpu/video/vp9-hcp.h"

/* The four contexts, and the whole of them. */
#define CONTEXT		DRV_GPU_VP9_HCP_CONTEXT_STRIDE
#define CONTEXTS_BYTES	(4U * CONTEXT)

/* Count of checks run and failed. */
static unsigned g_checks;
static unsigned g_failures;

/* The contexts the decoder shares with the driver, and a session's state. */
static uint8_t g_contexts[CONTEXTS_BYTES];
static struct drv_gpu_vp9_hcp g_state;

/* Checks that a value is the expected one. */
static void
check(
	const char *what,
	uint32_t got,
	uint32_t want)
{
	g_checks++;
	if (got != want) {
		g_failures++;
		printf("FAIL %s: 0x%08x, expected 0x%08x\n", what, (unsigned)got, (unsigned)want);
	}
}

/* Checks a 64-bit value. */
static void
check64(
	const char *what,
	uint64_t got,
	uint64_t want)
{
	g_checks++;
	if (got != want) {
		g_failures++;
		printf("FAIL %s: 0x%llx, expected 0x%llx\n", what, (unsigned long long)got, (unsigned long long)want);
	}
}

/* Checks that a range of bytes holds one value. */
static void
check_fill(
	const char *what,
	const uint8_t *bytes,
	size_t count,
	uint8_t value)
{
	size_t index;

	g_checks++;
	for (index = 0; index < count; index++) {
		if (bytes[index] != value) {
			g_failures++;
			printf("FAIL %s: byte %zu is 0x%02x, expected 0x%02x\n", what, index, bytes[index], value);
			return;
		}
	}
}

/* Checks that a range of bytes is a copy of another. */
static void
check_copy(
	const char *what,
	const uint8_t *bytes,
	const void *expected,
	size_t count)
{
	g_checks++;
	if (memcmp(bytes, expected, count) != 0) {
		g_failures++;
		printf("FAIL %s: bytes differ\n", what);
	}
}

/* A picture of the size given: an inter frame of one quantizer and no features. */
static struct drv_gpu_vp9_picture
picture_of(
	uint32_t width,
	uint32_t height)
{
	struct drv_gpu_vp9_picture picture;

	memset(&picture, 0, sizeof(picture));
	picture.width = width;
	picture.height = height;
	picture.image_width = width;
	picture.image_height = height;
	picture.bit_depth = 8U;
	picture.quantizer = 60U;
	picture.refresh = 1U;
	picture.header_offset = 10U;
	picture.compressed_offset = 30U;
	picture.tiles_offset = 130U;
	picture.range_bytes = 2000U;
	memset(picture.tree_probability, 255, sizeof(picture.tree_probability));
	memset(picture.prediction_probability, 255, sizeof(picture.prediction_probability));
	return picture;
}

/* The bytes of the session's memory, by binding. */
static void
test_bytes(void)
{
	/* 352x288 is 6 by 5 superblocks: the numbers of the table times 64, made whole pages. */
	static const uint64_t cif[DRV_GPU_VP9_HCP_BINDINGS] = {
		16384U, 16384U, 12288U, 4096U, 4096U, 4096U, 4096U, 4096U, 16384U, 20480U, 20480U, 4096U
	};
	unsigned binding;
	char what[64];

	for (binding = 0U; binding < DRV_GPU_VP9_HCP_BINDINGS; binding++) {
		snprintf(what, sizeof(what), "352x288 binding %u", binding);
		check64(what, drv_gpu_vp9_hcp_bytes(binding, 352U, 288U), cif[binding]);
	}
	check64("4096x4096 binding 0", drv_gpu_vp9_hcp_bytes(DRV_GPU_VP9_HCP_DEBLOCK_LINE, 4096U, 4096U), 147456U);
	check64("4096x4096 binding 9", drv_gpu_vp9_hcp_bytes(DRV_GPU_VP9_HCP_MOTION, 4096U, 4096U), 2359296U);
	check64("4096x4096 binding 11", drv_gpu_vp9_hcp_bytes(DRV_GPU_VP9_HCP_SEGMENT_MAP, 4096U, 4096U), 262144U);
	check64("binding 12", drv_gpu_vp9_hcp_bytes(DRV_GPU_VP9_HCP_BINDINGS, 352U, 288U), 0U);
}

/* One table's place in a context: where it starts, how long it is and the value at its start and its end. */
struct span {
	const char *name;
	unsigned position;
	unsigned bytes;
	uint8_t first;
	uint8_t last;
};

/* Checks the tables of one context that holds the defaults in the inter form. */
static void
check_default_context(
	const char *label,
	const uint8_t *context)
{
	const struct drv_gpu_vp9_probabilities *t = &drv_gpu_vp9_default_probabilities;
	const struct span spans[] = {
		{ "transform8", 0U, 2U, t->transform8[0][0], t->transform8[1][0] },
		{ "transform16", 2U, 4U, t->transform16[0][0], t->transform16[1][1] },
		{ "transform32", 6U, 6U, t->transform32[0][0], t->transform32[1][2] },
		{ "skip", 1664U, 3U, t->skip[0], t->skip[2] },
		{ "inter_mode", 1667U, 21U, t->inter_mode[0][0], t->inter_mode[6][2] },
		{ "filter", 1688U, 8U, t->filter[0][0], t->filter[3][1] },
		{ "inter", 1696U, 4U, t->inter[0], t->inter[3] },
		{ "compound", 1700U, 5U, t->compound[0], t->compound[4] },
		{ "single_reference", 1705U, 10U, t->single_reference[0][0], t->single_reference[4][1] },
		{ "compound_reference", 1715U, 5U, t->compound_reference[0], t->compound_reference[4] },
		{ "y_mode", 1720U, 36U, t->y_mode[0][0], t->y_mode[3][8] },
		{ "partition", 1756U, 48U, t->partition[0][0], t->partition[15][2] },
		{ "motion_joint", 1804U, 3U, t->motion_joint[0], t->motion_joint[2] },
		{ "sign 0", 1807U, 1U, t->motion_sign[0], t->motion_sign[0] },
		{ "class 0", 1808U, 10U, t->motion_class[0][0], t->motion_class[0][9] },
		{ "class0 0", 1818U, 1U, t->motion_class0[0], t->motion_class0[0] },
		{ "bits 0", 1819U, 10U, t->motion_bits[0][0], t->motion_bits[0][9] },
		{ "sign 1", 1829U, 1U, t->motion_sign[1], t->motion_sign[1] },
		{ "class 1", 1830U, 10U, t->motion_class[1][0], t->motion_class[1][9] },
		{ "class0 1", 1840U, 1U, t->motion_class0[1], t->motion_class0[1] },
		{ "bits 1", 1841U, 10U, t->motion_bits[1][0], t->motion_bits[1][9] },
		{ "class0 fraction 0", 1851U, 6U, t->motion_class0_fraction[0][0][0], t->motion_class0_fraction[0][1][2] },
		{ "fraction 0", 1857U, 3U, t->motion_fraction[0][0], t->motion_fraction[0][2] },
		{ "class0 fraction 1", 1860U, 6U, t->motion_class0_fraction[1][0][0], t->motion_class0_fraction[1][1][2] },
		{ "fraction 1", 1866U, 3U, t->motion_fraction[1][0], t->motion_fraction[1][2] },
		{ "class0 high 0", 1869U, 1U, t->motion_class0_high[0], t->motion_class0_high[0] },
		{ "high 0", 1870U, 1U, t->motion_high[0], t->motion_high[0] },
		{ "class0 high 1", 1871U, 1U, t->motion_class0_high[1], t->motion_class0_high[1] },
		{ "high 1", 1872U, 1U, t->motion_high[1], t->motion_high[1] },
		{ "uv_mode", 1920U, 90U, t->uv_mode[0][0], t->uv_mode[9][8] }
	};
	unsigned index;
	unsigned size;
	unsigned base;
	unsigned total;
	char what[96];

	total = 0U;
	for (index = 0U; index < sizeof(spans) / sizeof(spans[0]); index++) {
		snprintf(what, sizeof(what), "%s %s first", label, spans[index].name);
		check(what, context[spans[index].position], spans[index].first);
		snprintf(what, sizeof(what), "%s %s last", label, spans[index].name);
		check(what, context[spans[index].position + spans[index].bytes - 1U], spans[index].last);
		total += spans[index].bytes;
	}

	/* The coefficients: four sizes of 396 bytes, plane then intra or inter, band 0 of three contexts. */
	for (size = 0U; size < 4U; size++) {
		base = 64U + size * 396U;
		snprintf(what, sizeof(what), "%s coefficient %u", label, size);
		check(what, context[base], t->coefficient[size][0][0][0][0][0]);
		check(what, context[base + 8U], t->coefficient[size][0][0][0][2][2]);
		check(what, context[base + 9U], t->coefficient[size][0][0][1][0][0]);
		check(what, context[base + 26U], t->coefficient[size][0][0][1][5][2]);
		check(what, context[base + 27U], t->coefficient[size][0][0][2][0][0]);
		check(what, context[base + 98U], t->coefficient[size][0][0][5][5][2]);
		check(what, context[base + 99U], t->coefficient[size][0][1][0][0][0]);
		check(what, context[base + 198U], t->coefficient[size][1][0][0][0][0]);
		check(what, context[base + 395U], t->coefficient[size][1][1][5][5][2]);
		total += 396U;
	}

	/* The unused places, and everything past the chroma modes. */
	snprintf(what, sizeof(what), "%s gap 12", label);
	check_fill(what, context + 12U, 64U - 12U, 0U);
	snprintf(what, sizeof(what), "%s gap 1648", label);
	check_fill(what, context + 1648U, 1664U - 1648U, 0U);
	snprintf(what, sizeof(what), "%s gap 1873", label);
	check_fill(what, context + 1873U, 1920U - 1873U, 0U);
	total += 1920U - 1873U;

	/* The tables and the last gap add up to the bytes the layout names. */
	check("table bytes", total, 2U + 4U + 6U + 396U * 4U + 3U + 343U);
}

/* Checks the state of one picture. */
static void
check_frame(
	const char *label,
	const struct drv_gpu_vp9_hcp_frame *frame,
	uint32_t intra,
	uint32_t context,
	uint32_t clear_map,
	uint32_t read_map,
	uint32_t write_map,
	uint32_t use_motion,
	uint32_t motion_write,
	uint32_t motion_read,
	uint32_t last_key)
{
	char what[96];

	snprintf(what, sizeof(what), "%s intra", label);
	check(what, frame->intra, intra);
	snprintf(what, sizeof(what), "%s context", label);
	check(what, frame->context, context);
	snprintf(what, sizeof(what), "%s clear_map", label);
	check(what, frame->clear_map, clear_map);
	snprintf(what, sizeof(what), "%s read_map", label);
	check(what, frame->read_map, read_map);
	snprintf(what, sizeof(what), "%s write_map", label);
	check(what, frame->write_map, write_map);
	snprintf(what, sizeof(what), "%s use_motion", label);
	check(what, frame->use_motion, use_motion);
	snprintf(what, sizeof(what), "%s motion_write", label);
	check(what, frame->motion_write, motion_write);
	snprintf(what, sizeof(what), "%s motion_read", label);
	check(what, frame->motion_read, motion_read);
	snprintf(what, sizeof(what), "%s last_key", label);
	check(what, frame->last_key, last_key);
}

/* The decoder's run: it adapts the first context's lower part and writes the third context. */
static void
decoder_writes(
	uint8_t value)
{
	memset(g_contexts, value, 1667U);
	memset(g_contexts + 2U * CONTEXT, value, DRV_GPU_VP9_HCP_CONTEXT_BYTES);
}

/* Checks that the first context's inter part is the default one. */
static void
check_restored(
	const char *label)
{
	const struct drv_gpu_vp9_probabilities *t = &drv_gpu_vp9_default_probabilities;
	char what[96];

	snprintf(what, sizeof(what), "%s restored inter_mode", label);
	check(what, g_contexts[1667U], t->inter_mode[0][0]);
	snprintf(what, sizeof(what), "%s restored partition", label);
	check_copy(what, g_contexts + 1756U, t->partition, sizeof(t->partition));
	snprintf(what, sizeof(what), "%s restored uv_mode", label);
	check_copy(what, g_contexts + 1920U, t->uv_mode, sizeof(t->uv_mode));
}

/* Checks that the first context's inter part is the intra form. */
static void
check_intra_form(
	const char *label)
{
	const struct drv_gpu_vp9_key_probabilities *key = &drv_gpu_vp9_key_probabilities;
	char what[96];

	snprintf(what, sizeof(what), "%s intra 1667..1755", label);
	check_fill(what, g_contexts + 1667U, 1756U - 1667U, 0U);
	snprintf(what, sizeof(what), "%s intra partition", label);
	check_copy(what, g_contexts + 1756U, key->partition, sizeof(key->partition));
	snprintf(what, sizeof(what), "%s intra 1804..1919", label);
	check_fill(what, g_contexts + 1804U, 1920U - 1804U, 0U);
	snprintf(what, sizeof(what), "%s intra uv_mode", label);
	check_copy(what, g_contexts + 1920U, key->uv_mode, sizeof(key->uv_mode));
}

/* The first key frame's contexts, on memory that held other bytes. */
static void
test_layout(void)
{
	struct drv_gpu_vp9_picture picture;
	struct drv_gpu_vp9_hcp_frame frame;

	memset(g_contexts, 0xee, sizeof(g_contexts));
	drv_gpu_vp9_hcp_reset(&g_state);
	check("reset needs_reset", g_state.needs_reset, 1U);
	check("reset motion", g_state.motion, 0U);
	check("reset slot 0", g_state.slots[0].valid, 0U);

	picture = picture_of(352U, 288U);
	picture.flags = DRV_GPU_VP9_KEY;
	picture.context = 1U;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);

	check_default_context("context 1", g_contexts + CONTEXT);
	check_default_context("context 3", g_contexts + 3U * CONTEXT);
	check_fill("context 1 past the tables", g_contexts + CONTEXT + 2010U, DRV_GPU_VP9_HCP_CONTEXT_BYTES - 2010U, 0U);

	/* The first context keeps the lower part and takes the intra form above it. */
	check_copy("context 0 lower part", g_contexts, g_contexts + CONTEXT, 1667U);
	check_intra_form("context 0");
	check_fill("context 0 map probabilities", g_contexts + 2010U, 10U, 255U);
	check_fill("context 0 past the map probabilities", g_contexts + 2020U, DRV_GPU_VP9_HCP_CONTEXT_BYTES - 2020U, 0U);
}

/* A picture of the sequence, run to its end; setup is its output slot. */
static void
run_picture(
	const struct drv_gpu_vp9_picture *picture,
	const struct drv_gpu_vp9_hcp_frame *frame)
{
	drv_gpu_vp9_hcp_end(&g_state, picture, frame, g_contexts);
}

/* The rules from one picture to the next, over one session. */
static void
test_sequence(void)
{
	const struct drv_gpu_vp9_probabilities *t = &drv_gpu_vp9_default_probabilities;
	struct drv_gpu_vp9_picture picture;
	struct drv_gpu_vp9_hcp_frame frame;

	memset(g_contexts, 0xee, sizeof(g_contexts));
	drv_gpu_vp9_hcp_reset(&g_state);

	/* A: the first key frame. */
	picture = picture_of(352U, 288U);
	picture.flags = DRV_GPU_VP9_KEY;
	picture.context = 1U;
	picture.setup = 0;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	check_frame("A key", &frame, 1U, 0U, 1U, 1U, 0U, 0U, 9U, 10U, 0U);
	decoder_writes(0xa1U);
	run_picture(&picture, &frame);
	check("A adapted part kept", g_contexts[0], 0xa1U);
	check_restored("A");
	check("A context 2 kept", g_contexts[2U * CONTEXT + 100U], 0xa1U);
	check("A width", g_state.last_width, 352U);
	check("A height", g_state.last_height, 288U);
	check("A last_key", g_state.last_key, 1U);
	check("A last_intra", g_state.last_intra, 1U);
	check("A motion", g_state.motion, 0U);
	check("A needs_reset", g_state.needs_reset, 0U);
	check("A slot 0", g_state.slots[0].valid, 1U);

	/* B: an inter frame after a key; it keeps the contexts and cannot use the vectors. */
	g_contexts[CONTEXT + 2010U] = 0x55U;
	picture = picture_of(352U, 288U);
	picture.flags = DRV_GPU_VP9_PREVIOUS_MOTION;
	picture.context = 1U;
	picture.setup = 1;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	check_frame("B inter", &frame, 0U, 1U, 0U, 0U, 0U, 0U, 9U, 10U, 1U);
	check("B context 0 kept", g_contexts[0], 0xa1U);
	check("B context 2 kept", g_contexts[2U * CONTEXT], 0xa1U);
	check("B map probability", g_contexts[CONTEXT + 2010U], 255U);
	check("B context 1 kept", g_contexts[CONTEXT], t->transform8[0][0]);
	decoder_writes(0xb2U);
	run_picture(&picture, &frame);
	check("B motion", g_state.motion, 1U);
	check("B last_key", g_state.last_key, 0U);
	check("B last_intra", g_state.last_intra, 0U);
	check("B slot 1", g_state.slots[1].valid, 1U);

	/* C: an intra-only frame that resets nothing. */
	picture = picture_of(352U, 288U);
	picture.flags = DRV_GPU_VP9_INTRA_ONLY;
	picture.context = 1U;
	picture.reset_context = 0U;
	picture.setup = 2;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	check_frame("C intra-only", &frame, 1U, 0U, 1U, 1U, 0U, 0U, 10U, 9U, 0U);
	check("C context 0 kept", g_contexts[0], 0xb2U);
	check("C context 2 kept", g_contexts[2U * CONTEXT + 1000U], 0xb2U);
	check_intra_form("C");
	decoder_writes(0xc3U);
	run_picture(&picture, &frame);
	check("C adapted part kept", g_contexts[0], 0xc3U);
	check_restored("C");
	check("C motion unchanged", g_state.motion, 1U);
	check("C last_intra", g_state.last_intra, 1U);

	/* D: an inter frame after an intra-only one. */
	picture = picture_of(352U, 288U);
	picture.flags = DRV_GPU_VP9_PREVIOUS_MOTION;
	picture.context = 1U;
	picture.setup = 0;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	check_frame("D inter", &frame, 0U, 1U, 0U, 0U, 0U, 0U, 10U, 9U, 0U);
	decoder_writes(0xd4U);
	run_picture(&picture, &frame);
	check("D motion", g_state.motion, 0U);

	/* E: an intra-only frame that resets the context its header names. */
	picture = picture_of(352U, 288U);
	picture.flags = DRV_GPU_VP9_INTRA_ONLY;
	picture.context = 2U;
	picture.reset_context = 2U;
	picture.setup = 1;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	check_frame("E intra-only", &frame, 1U, 0U, 1U, 1U, 0U, 0U, 9U, 10U, 0U);
	check_default_context("E context 2", g_contexts + 2U * CONTEXT);
	check_fill("E context 2 past the tables", g_contexts + 2U * CONTEXT + 2010U, DRV_GPU_VP9_HCP_CONTEXT_BYTES - 2010U, 0U);
	check("E context 0 kept", g_contexts[0], 0xd4U);
	check_intra_form("E");
	decoder_writes(0xe5U);
	run_picture(&picture, &frame);
	check_restored("E");
	check("E motion unchanged", g_state.motion, 0U);

	/* F: an inter frame that reads context 2. */
	picture = picture_of(352U, 288U);
	picture.flags = DRV_GPU_VP9_PREVIOUS_MOTION;
	picture.context = 2U;
	picture.setup = 2;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	check_frame("F inter", &frame, 0U, 2U, 0U, 0U, 0U, 0U, 9U, 10U, 0U);
	check_fill("F context 2 map probabilities", g_contexts + 2U * CONTEXT + 2010U, 10U, 255U);
	check("F context 2 kept", g_contexts[2U * CONTEXT], 0xe5U);
	decoder_writes(0xf6U);
	run_picture(&picture, &frame);
	check("F motion", g_state.motion, 1U);

	/* G: an error resilient inter frame: the first context, all of them reset. */
	picture = picture_of(352U, 288U);
	picture.flags = DRV_GPU_VP9_ERROR_RESILIENT | DRV_GPU_VP9_PREVIOUS_MOTION;
	picture.context = 3U;
	picture.setup = 0;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	check_frame("G resilient", &frame, 0U, 0U, 1U, 1U, 0U, 0U, 10U, 9U, 0U);
	check_default_context("G context 0", g_contexts);
	check_default_context("G context 1", g_contexts + CONTEXT);
	check_default_context("G context 2", g_contexts + 2U * CONTEXT);
	check_default_context("G context 3", g_contexts + 3U * CONTEXT);
	check_fill("G context 0 map probabilities", g_contexts + 2010U, 10U, 255U);
	check_fill("G context 3 map probabilities", g_contexts + 3U * CONTEXT + 2010U, 10U, 0U);
	decoder_writes(0x17U);
	run_picture(&picture, &frame);
	check("G motion", g_state.motion, 0U);

	/* H: a frame of another size: the map is cleared, nothing is reset. */
	picture = picture_of(384U, 288U);
	picture.flags = DRV_GPU_VP9_PREVIOUS_MOTION;
	picture.context = 1U;
	picture.setup = 3;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	check_frame("H resized", &frame, 0U, 1U, 1U, 1U, 0U, 0U, 9U, 10U, 0U);
	check("H context 0 kept", g_contexts[0], 0x17U);
	check("H context 2 kept", g_contexts[2U * CONTEXT], 0x17U);
	run_picture(&picture, &frame);
	check("H width", g_state.last_width, 384U);
	check("H motion", g_state.motion, 1U);
	check("H slot 3", g_state.slots[3].valid, 1U);

	/* H2: the same size again, so the last vectors are used. */
	picture.setup = 1;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	check_frame("H2 inter", &frame, 0U, 1U, 0U, 0U, 0U, 1U, 10U, 9U, 0U);
	run_picture(&picture, &frame);
	check("H2 motion", g_state.motion, 0U);

	/* A picture without the flag does not use them. */
	picture.flags = 0U;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	check_frame("H3 no previous vectors", &frame, 0U, 1U, 0U, 0U, 0U, 0U, 9U, 10U, 0U);

	/* A picture that is lost: the state of the last one is kept, the slot is emptied. */
	picture.flags = DRV_GPU_VP9_PREVIOUS_MOTION;
	picture.setup = 3;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	drv_gpu_vp9_hcp_lost(&g_state, 3);
	check("lost needs_reset", g_state.needs_reset, 1U);
	check("lost slot 3", g_state.slots[3].valid, 0U);
	check("lost slot 1 kept", g_state.slots[1].valid, 1U);
	check("lost width", g_state.last_width, 384U);
	check("lost motion", g_state.motion, 0U);
	drv_gpu_vp9_hcp_lost(&g_state, -1);
	drv_gpu_vp9_hcp_lost(&g_state, 16);
	check("lost other slots kept", g_state.slots[1].valid, 1U);

	/* I: the next inter frame resets every context. */
	picture = picture_of(384U, 288U);
	picture.flags = DRV_GPU_VP9_PREVIOUS_MOTION;
	picture.context = 1U;
	picture.setup = 2;
	decoder_writes(0x28U);
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	check_frame("I after lost", &frame, 0U, 1U, 1U, 1U, 0U, 0U, 9U, 10U, 0U);
	check_default_context("I context 0", g_contexts);
	check_default_context("I context 1", g_contexts + CONTEXT);
	check_default_context("I context 2", g_contexts + 2U * CONTEXT);
	run_picture(&picture, &frame);
	check("I needs_reset", g_state.needs_reset, 0U);
}

/* What a picture does with the segment map, and the probabilities it writes for it. */
static void
test_segment_map(void)
{
	struct drv_gpu_vp9_picture picture;
	struct drv_gpu_vp9_hcp_frame frame;
	uint8_t expected[10];
	unsigned index;

	memset(g_contexts, 0, sizeof(g_contexts));
	drv_gpu_vp9_hcp_reset(&g_state);
	picture = picture_of(352U, 288U);
	picture.flags = DRV_GPU_VP9_KEY;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	run_picture(&picture, &frame);

	for (index = 0U; index < 7U; index++) {
		picture.tree_probability[index] = (uint8_t)(10U + index);
		expected[index] = (uint8_t)(10U + index);
	}
	for (index = 0U; index < 3U; index++) {
		picture.prediction_probability[index] = (uint8_t)(20U + index);
		expected[7U + index] = (uint8_t)(20U + index);
	}

	/* Segments kept from before: the map is read, not written. */
	picture.flags = DRV_GPU_VP9_SEGMENTATION;
	picture.context = 1U;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	check("segments read", frame.read_map, 1U);
	check("segments not written", frame.write_map, 0U);
	check_fill("no map probabilities", g_contexts + CONTEXT + 2010U, 10U, 255U);

	/* A new map. */
	picture.flags = DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_SEGMENT_MAP;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	check("map not read", frame.read_map, 0U);
	check("map written", frame.write_map, 1U);
	check_copy("the picture's probabilities", g_contexts + CONTEXT + 2010U, expected, sizeof(expected));

	/* A new map predicted from the last one. */
	picture.flags = DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_SEGMENT_MAP | DRV_GPU_VP9_SEGMENT_TEMPORAL;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	check("temporal map read", frame.read_map, 1U);
	check("temporal map written", frame.write_map, 1U);

	/* No segmentation. */
	picture.flags = 0U;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	check("no segmentation read", frame.read_map, 0U);
	check("no segmentation written", frame.write_map, 0U);
	check_fill("no segmentation probabilities", g_contexts + CONTEXT + 2010U, 10U, 255U);

	/* An intra frame clears and reads the map and writes its own. */
	picture.flags = DRV_GPU_VP9_KEY | DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_SEGMENT_MAP;
	drv_gpu_vp9_hcp_begin(&g_state, &picture, g_contexts, &frame);
	check("intra clear", frame.clear_map, 1U);
	check("intra read", frame.read_map, 1U);
	check("intra write", frame.write_map, 1U);
	check_copy("intra probabilities", g_contexts + 2010U, expected, sizeof(expected));
}

/* The picture state's dwords. */
static void
test_picture_state(void)
{
	static const struct {
		const char *name;
		uint32_t flags;
		uint32_t bits;
	} singles[] = {
		{ "high precision", DRV_GPU_VP9_HIGH_PRECISION, 1U << 3 },
		{ "refresh context", DRV_GPU_VP9_REFRESH_CONTEXT, 1U << 14 },
		{ "segmentation", DRV_GPU_VP9_SEGMENTATION, 1U << 26 }
	};
	struct drv_gpu_vp9_picture picture;
	struct drv_gpu_vp9_hcp_frame frame;
	uint32_t dwords[DRV_GPU_VP9_HCP_PICTURE_DWORDS];
	uint32_t base;
	unsigned index;

	/* 353x287 with references of 353x287, 177x144 and 706x574. */
	picture = picture_of(353U, 287U);
	picture.reference[0].width = 353U;
	picture.reference[0].height = 287U;
	picture.reference[1].width = 177U;
	picture.reference[1].height = 144U;
	picture.reference[2].width = 706U;
	picture.reference[2].height = 574U;
	memset(&frame, 0, sizeof(frame));
	frame.last_key = 1U;
	frame.motion_write = 9U;
	frame.motion_read = 10U;
	memset(dwords, 0xee, sizeof(dwords));
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("dword 0", dwords[0], 0U);
	check("dword 1", dwords[1], 0x011f0167U);
	check("dword 3", dwords[3], 0U);
	check("dword 4", dwords[4], 0x40004000U);
	check("dword 5", dwords[5], (8215U << 16) | 8220U);
	check("dword 6", dwords[6], 0x80008000U);
	check("dword 7", dwords[7], 0x011e0160U);
	check("dword 8", dwords[8], (143U << 16) | 176U);
	check("dword 9", dwords[9], (573U << 16) | 705U);
	check("dword 10", dwords[10], (100U << 16) | 20U);
	check("dword 11", dwords[11], 2U);

	/* Not key, adapting from its counts; the last one a key frame. */
	base = 0x3U;
	check("dword 2 base", dwords[2], base);

	/* Each flag alone adds its bit. */
	for (index = 0U; index < sizeof(singles) / sizeof(singles[0]); index++) {
		picture.flags = singles[index].flags;
		drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
		check(singles[index].name, dwords[2], base | singles[index].bits);
	}

	/* Error resilient and parallel stop the adaptation (bit 1) and set their own bits. */
	picture.flags = DRV_GPU_VP9_ERROR_RESILIENT;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("error resilient", dwords[2], (base & ~2U) | (1U << 15));
	picture.flags = DRV_GPU_VP9_PARALLEL;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("parallel", dwords[2], (base & ~2U) | (1U << 16));
	picture.flags = 0U;

	/* The filter, the sign biases of last, golden and altref, the level and the sharpness. */
	picture.filter = 4U;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("filter", dwords[2], base | (4U << 4));
	picture.filter = 0U;
	picture.sign_bias = 0xeU;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("sign bias", dwords[2], base | (7U << 7));
	picture.sign_bias = 0x2U;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("sign bias of last", dwords[2], base | (1U << 7));
	picture.sign_bias = 0U;
	picture.loop_level = 63U;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("loop level", dwords[2], base | (63U << 17));
	picture.loop_level = 0U;
	picture.loop_sharpness = 7U;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("sharpness", dwords[2], base | (7U << 23));
	picture.loop_sharpness = 0U;

	/* What begin decided. */
	frame.use_motion = 1U;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("use motion", dwords[2], base | (1U << 10));
	frame.use_motion = 0U;
	frame.last_key = 0U;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("last not key", dwords[2], base | (1U << 13));
	frame.last_key = 1U;
	frame.write_map = 1U;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("write map", dwords[2], base | (1U << 27) | (1U << 30));
	picture.flags = DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_SEGMENT_TEMPORAL;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("write temporal map", dwords[2], base | (1U << 26) | (1U << 27) | (1U << 28) | (1U << 30));
	frame.write_map = 0U;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("temporal without writing", dwords[2], base | (1U << 26));
	picture.flags = 0U;
	frame.read_map = 1U;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("read map", dwords[2], base | (1U << 31));
	frame.read_map = 0U;

	/* Lossless is a quantizer and offsets of zero. */
	picture.quantizer = 0U;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("lossless", dwords[2], base | (1U << 29));
	picture.delta_uv_ac = 1;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("not lossless with a delta", dwords[2], base);
	picture.delta_uv_ac = 0;
	picture.quantizer = 60U;

	/* The tiles, the depth and the profile. */
	picture.tile_columns_log2 = 6U;
	picture.tile_rows_log2 = 2U;
	picture.bit_depth = 10U;
	picture.profile = 2U;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("tiles, depth, profile", dwords[3], 6U | (2U << 8) | (2U << 24) | (2U << 28));

	/* An intra picture: the bits of the inter fields are zero, and no reference is named. */
	picture.flags = DRV_GPU_VP9_KEY | DRV_GPU_VP9_HIGH_PRECISION | DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_SEGMENT_TEMPORAL;
	picture.filter = 4U;
	picture.sign_bias = 0xeU;
	frame.intra = 1U;
	frame.use_motion = 1U;
	frame.last_key = 0U;
	frame.write_map = 1U;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("intra flags", dwords[2], (1U << 1) | (1U << 26) | (1U << 27) | (1U << 30));
	for (index = 4U; index < 10U; index++)
		check("intra reference dwords", dwords[index], 0U);

	/* An intra-only frame is not key and intra only. */
	picture.flags = DRV_GPU_VP9_INTRA_ONLY;
	frame.write_map = 0U;
	drv_gpu_vp9_hcp_picture_state(&picture, &frame, dwords);
	check("intra only flags", dwords[2], (1U << 0) | (1U << 1) | (1U << 2));
}

/* The segment state's dwords. */
static void
test_segment_state(void)
{
	struct drv_gpu_vp9_picture picture;
	uint32_t dwords[DRV_GPU_VP9_HCP_SEGMENT_DWORDS];
	unsigned segment;

	/* Without segmentation: segment 0, no feature, the frame's own levels and quantizers. */
	picture = picture_of(352U, 288U);
	picture.loop_level = 20U;
	picture.quantizer = 0U;
	picture.delta_y_dc = -15;
	picture.delta_uv_dc = 15;
	picture.delta_uv_ac = 15;
	memset(dwords, 0xee, sizeof(dwords));
	drv_gpu_vp9_hcp_segment_state(&picture, 0U, dwords);
	check("off dword 0", dwords[0], 0U);
	check("off number", dwords[1], 0U);
	check("off features", dwords[2], 0U);
	check("off levels 0 1", dwords[3], 0x14141414U);
	check("off levels 2 3", dwords[4], 0x14141414U);

	/* q = 0: the y AC is 4; the y DC is kept at the first entry (4); chroma DC and AC are entry 15 (19 and 22). */
	check("q 0 y", dwords[5], (4U << 16) | 4U);
	check("q 0 uv", dwords[6], (22U << 16) | 19U);
	check("off dword 7", dwords[7], 0U);

	/* q = 255: the y AC is 1828; the y DC is entry 255 (1336); the chroma DC is entry 240, the AC is kept at the last one. */
	picture.quantizer = 255U;
	picture.delta_y_dc = 15;
	picture.delta_uv_dc = -15;
	picture.delta_uv_ac = 15;
	drv_gpu_vp9_hcp_segment_state(&picture, 0U, dwords);
	check("q 255 y", dwords[5], (1828U << 16) | 1336U);
	check("q 255 uv", dwords[6], (1828U << 16) | drv_gpu_vp9_dc_quantizer8[240]);

	/* The deltas of the references and the modes: seven different levels (an intra block has no mode). */
	picture.flags = DRV_GPU_VP9_FILTER_DELTA;
	picture.loop_reference[0] = 1;
	picture.loop_reference[1] = 10;
	picture.loop_reference[2] = 20;
	picture.loop_reference[3] = 30;
	picture.loop_mode[0] = -2;
	picture.loop_mode[1] = 3;
	drv_gpu_vp9_hcp_segment_state(&picture, 0U, dwords);
	check("levels intra and last", dwords[3], (21U) | (21U << 8) | (28U << 16) | (33U << 24));
	check("levels golden and altref", dwords[4], (38U) | (43U << 8) | (48U << 16) | (53U << 24));

	/* Eight segments, each with a level of its own, and their skip and reference features. */
	picture = picture_of(352U, 288U);
	picture.flags = DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_SEGMENT_ABSOLUTE;
	picture.loop_level = 40U;
	for (segment = 0U; segment < 8U; segment++) {
		picture.segment_enabled[segment] = 1U << DRV_GPU_VP9_FEATURE_FILTER;
		picture.segment_value[segment][DRV_GPU_VP9_FEATURE_FILTER] = (int32_t)(segment + 1U);
		picture.segment_enabled[segment] |= 1U << DRV_GPU_VP9_FEATURE_QUANTIZER;
		picture.segment_value[segment][DRV_GPU_VP9_FEATURE_QUANTIZER] = (int32_t)(segment * 15U);
	}
	picture.segment_enabled[1] |= 1U << DRV_GPU_VP9_FEATURE_SKIP;
	picture.segment_enabled[2] |= 1U << DRV_GPU_VP9_FEATURE_REFERENCE;
	picture.segment_value[2][DRV_GPU_VP9_FEATURE_REFERENCE] = 3;
	picture.segment_enabled[3] |= (1U << DRV_GPU_VP9_FEATURE_REFERENCE) | (1U << DRV_GPU_VP9_FEATURE_SKIP);
	picture.segment_value[3][DRV_GPU_VP9_FEATURE_REFERENCE] = 1;
	for (segment = 0U; segment < 8U; segment++) {
		drv_gpu_vp9_hcp_segment_state(&picture, segment, dwords);
		check("segment number", dwords[1], segment);
		check("segment level", dwords[3], (segment + 1U) * 0x01010101U);
		check("segment level golden", dwords[4], (segment + 1U) * 0x01010101U);
		check("segment quantizer", dwords[5], ((uint32_t)drv_gpu_vp9_ac_quantizer8[segment * 15U] << 16) | drv_gpu_vp9_dc_quantizer8[segment * 15U]);
	}
	drv_gpu_vp9_hcp_segment_state(&picture, 0U, dwords);
	check("segment 0 features", dwords[2], 0U);
	drv_gpu_vp9_hcp_segment_state(&picture, 1U, dwords);
	check("segment 1 skip", dwords[2], 1U);
	drv_gpu_vp9_hcp_segment_state(&picture, 2U, dwords);
	check("segment 2 reference 3", dwords[2], (3U << 1) | (1U << 3));
	drv_gpu_vp9_hcp_segment_state(&picture, 3U, dwords);
	check("segment 3 reference 1 and skip", dwords[2], 1U | (1U << 1) | (1U << 3));
}

/* The commands a VP9 batch is made of: the header's upper half and the dwords of each. */
struct known {
	const char *name;
	uint32_t header;
	uint32_t dwords;
};

/* The most commands of one walk. */
#define WALK_ROOM	64U

/* One walk of a batch: the commands by name and where each starts. */
struct walk {
	const char *names[WALK_ROOM];
	unsigned at[WALK_ROOM];
	unsigned count;
};

/* Walks a batch by the commands' lengths; an unknown command fails. */
static void
walk_batch(
	const uint32_t *cmds,
	unsigned dwords,
	struct walk *walk)
{
	static const struct known knowns[] = {
		{ "HCP_PIPE_MODE_SELECT", 0x73800000U, 7U },
		{ "HCP_SURFACE_STATE", 0x73810000U, 5U },
		{ "HCP_PIPE_BUF_ADDR_STATE", 0x73820000U, 121U },
		{ "HCP_IND_OBJ_BASE_ADDR_STATE", 0x73830000U, 29U },
		{ "HCP_VP9_PIC_STATE", 0x73b00000U, 12U },
		{ "HCP_VP9_SEGMENT_STATE", 0x73b20000U, 8U },
		{ "HCP_BSD_OBJECT", 0x73a00000U, 3U },
		{ "VD_CONTROL_STATE", 0x738a0000U, 3U },
		{ "VD_PIPELINE_FLUSH", 0x77800000U, 2U }
	};
	unsigned index;
	unsigned known;
	unsigned length;
	const char *name;

	walk->count = 0U;
	index = 0U;
	while (index < dwords && walk->count < WALK_ROOM) {
		name = NULL;
		length = 0U;
		if (cmds[index] == 0x13000003U || cmds[index] == 0x13000083U) {
			name = "MI_FLUSH_DW";
			length = 5U;
		} else if (cmds[index] == 0x0e800000U) {
			name = "MI_FORCE_WAKEUP";
			length = 2U;
		} else if (cmds[index] == 0x68000100U) {
			name = "MFX_WAIT";
			length = 1U;
		} else {
			for (known = 0U; known < sizeof(knowns) / sizeof(knowns[0]); known++) {
				if ((cmds[index] & 0xffff0000U) == knowns[known].header) {
					name = knowns[known].name;
					length = knowns[known].dwords;
					check(name, (cmds[index] & 0xfffU) + 2U, length);
					break;
				}
			}
		}
		if (name == NULL) {
			printf("FAIL unknown command 0x%08x at dword %u\n", (unsigned)cmds[index], index);
			g_failures++;
			return;
		}
		walk->names[walk->count] = name;
		walk->at[walk->count] = index;
		walk->count++;
		index += length;
	}
	check("batch ends at a command's end", index, dwords);
}

/* Checks the order of a walk's commands against a list of names. */
static void
check_order(
	const char *label,
	const struct walk *walk,
	const char *const *names,
	unsigned count)
{
	unsigned index;
	char what[96];

	snprintf(what, sizeof(what), "%s command count", label);
	check(what, walk->count, count);
	for (index = 0U; index < count && index < walk->count; index++) {
		g_checks++;
		if (strcmp(walk->names[index], names[index]) != 0) {
			g_failures++;
			printf("FAIL %s: command %u is %s, expected %s\n", label, index, walk->names[index], names[index]);
		}
	}
}

/* Checks an address at a dword of the buffer command, low and high half. */
static void
check_address(
	const char *label,
	const uint32_t *buffers,
	unsigned dword,
	uint64_t address)
{
	char what[96];

	snprintf(what, sizeof(what), "%s dword %u low", label, dword);
	check(what, buffers[dword], (uint32_t)address);
	snprintf(what, sizeof(what), "%s dword %u high", label, dword + 1U);
	check(what, buffers[dword + 1U], (uint32_t)(address >> 32));
}

/* A decode of made-up addresses: each binding and surface has its own. */
static struct i915_video_hcp_vp9_decode
decode_of(
	uint32_t flags,
	uint32_t intra)
{
	struct i915_video_hcp_vp9_decode decode;
	uint32_t index;

	memset(&decode, 0, sizeof(decode));
	decode.picture = picture_of(352U, 288U);
	decode.picture.flags = flags;
	decode.picture.reference[0].width = 352U;
	decode.picture.reference[0].height = 288U;
	decode.picture.reference[1] = decode.picture.reference[0];
	decode.picture.reference[2] = decode.picture.reference[0];
	decode.picture.compressed_offset = 30U;
	decode.picture.tiles_offset = 130U;
	decode.picture.range_bytes = 5000U;
	decode.frame.intra = intra;
	decode.frame.context = 2U;
	decode.frame.motion_write = 9U;
	decode.frame.motion_read = 10U;
	if (intra != 0U)
		decode.frame.context = 0U;
	decode.output.address = 0x1000000100ULL;
	decode.output.pitch = 512U;
	decode.output.chroma_rows = 288U;
	for (index = 0U; index < 3U; index++) {
		decode.references[index].address = 0x2000000000ULL + index * 0x100000ULL;
		decode.references[index].pitch = 640U + 64U * index;
		decode.references[index].chroma_rows = 300U + index;
	}
	for (index = 0U; index < DRV_GPU_VP9_HCP_BINDINGS; index++)
		decode.buffers[index] = 0x3000000000ULL + index * 0x1000000ULL;
	decode.bitstream_base = 0x4000000000ULL;
	decode.bitstream_end = 0x4000100000ULL;
	decode.skew = 0x140U;
	decode.mocs = 3U;
	return decode;
}

/* The commands of one picture, their order and their addresses. */
static void
test_builder(void)
{
	static const char *const key_names[] = {
		"MI_FLUSH_DW", "MI_FORCE_WAKEUP", "VD_CONTROL_STATE", "MFX_WAIT", "HCP_PIPE_MODE_SELECT", "MFX_WAIT",
		"HCP_SURFACE_STATE", "HCP_PIPE_BUF_ADDR_STATE", "HCP_IND_OBJ_BASE_ADDR_STATE", "HCP_VP9_SEGMENT_STATE",
		"HCP_VP9_PIC_STATE", "HCP_BSD_OBJECT", "VD_CONTROL_STATE", "VD_PIPELINE_FLUSH", "MI_FLUSH_DW"
	};
	static const char *const inter_names[] = {
		"MI_FLUSH_DW", "MI_FORCE_WAKEUP", "VD_CONTROL_STATE", "MFX_WAIT", "HCP_PIPE_MODE_SELECT", "MFX_WAIT",
		"HCP_SURFACE_STATE", "HCP_SURFACE_STATE", "HCP_SURFACE_STATE", "HCP_SURFACE_STATE",
		"HCP_PIPE_BUF_ADDR_STATE", "HCP_IND_OBJ_BASE_ADDR_STATE",
		"HCP_VP9_SEGMENT_STATE", "HCP_VP9_SEGMENT_STATE", "HCP_VP9_SEGMENT_STATE", "HCP_VP9_SEGMENT_STATE",
		"HCP_VP9_SEGMENT_STATE", "HCP_VP9_SEGMENT_STATE", "HCP_VP9_SEGMENT_STATE", "HCP_VP9_SEGMENT_STATE",
		"HCP_VP9_PIC_STATE", "HCP_BSD_OBJECT", "VD_CONTROL_STATE", "VD_PIPELINE_FLUSH", "MI_FLUSH_DW"
	};
	static const unsigned zero_buffers[] = { 22U, 25U, 28U, 54U, 57U, 60U, 63U, 95U, 98U, 101U, 104U, 107U, 110U, 113U, 116U };
	static uint32_t cmds[I915_VIDEO_HCP_VP9_MAX_DWORDS + 16U];
	static uint32_t narrow[200];
	struct i915_video_hcp_vp9_decode decode;
	struct i915_gfx_batch batch;
	struct walk walk;
	const uint32_t *b;
	const uint32_t *surface;
	unsigned index;
	unsigned reference;

	/* A key frame without segments: one surface, one segment state. */
	decode = decode_of(DRV_GPU_VP9_KEY, 1U);
	memset(&batch, 0, sizeof(batch));
	batch.cmds = cmds;
	batch.capacity = sizeof(cmds) / sizeof(cmds[0]);
	drv_i915_video_hcp_vp9_build(&batch, &decode);
	check("key no overflow", (uint32_t)batch.overflow, 0U);
	check("key dwords within the maximum", batch.count <= I915_VIDEO_HCP_VP9_MAX_DWORDS, 1U);
	walk_batch(cmds, batch.count, &walk);
	check_order("key", &walk, key_names, sizeof(key_names) / sizeof(key_names[0]));
	check("mode VP9", cmds[walk.at[4] + 1U], 1U << 5);
	for (index = 2U; index < 7U; index++)
		check("mode other dwords", cmds[walk.at[4] + index], 0U);
	surface = cmds + walk.at[6];
	check("output surface", surface[1], 511U);
	check("output surface format", surface[2], 288U | (4U << 27));
	check("output surface alpha", surface[3], 0xffffU);
	check("output surface last", surface[4], 0U);

	/* The buffers of an intra picture: the output in every reference place, no motion vectors. */
	b = cmds + walk.at[7];
	check_address("output", b, 1U, decode.output.address);
	check("output attributes", b[3], 3U);
	for (index = 0U; index < 6U; index++) {
		check_address("line buffer", b, 4U + 3U * index, decode.buffers[index]);
		check("line buffer attributes", b[6U + 3U * index], 3U);
	}
	for (index = 0U; index < sizeof(zero_buffers) / sizeof(zero_buffers[0]); index++) {
		check_address("zero buffer", b, zero_buffers[index], 0U);
		check("zero buffer attributes", b[zero_buffers[index] + 2U], 3U);
	}
	check_address("key motion written", b, 31U, 0U);
	check("key motion attributes", b[33], 3U);
	for (index = 34U; index < 37U; index++)
		check("reserved", b[index], 0U);
	for (index = 0U; index < 8U; index++) {
		check_address("key reference", b, 37U + 2U * index, decode.output.address);
		check_address("key collocated", b, 66U + 2U * index, 0U);
	}
	check("reference attributes", b[53], 3U);
	check("collocated attributes", b[82], 3U);
	check_address("context 0", b, 83U, decode.buffers[8]);
	check("context attributes", b[85], 3U);
	check_address("segment map", b, 86U, decode.buffers[11]);
	check_address("hvd line", b, 89U, decode.buffers[6]);
	check_address("hvd tile", b, 92U, decode.buffers[7]);
	check("hvd tile attributes", b[94], 3U);
	check_address("cabac bound", b, 119U, 0U);

	/* The bitstream object. */
	check_address("bitstream", cmds + walk.at[8], 1U, decode.bitstream_base);
	check_address("bitstream end", cmds + walk.at[8], 4U, decode.bitstream_end);

	/* The one segment state, and the BSD object from the compressed header to the range's end. */
	check("segment header", cmds[walk.at[9]], 0x73b20006U);
	check("segment number", cmds[walk.at[9] + 1U], 0U);
	check("picture header", cmds[walk.at[10]], 0x73b0000aU);
	check("picture size", cmds[walk.at[10] + 1U], (351U) | (287U << 16));
	check("BSD length", cmds[walk.at[11] + 1U], 5000U - 30U);
	check("BSD start", cmds[walk.at[11] + 2U], 0x140U + 30U);
	check("closing VD flush", cmds[walk.at[13] + 1U], 1U | (1U << 4) | (1U << 16));

	/* An inter frame with segments: four surfaces and eight segment states. */
	decode = decode_of(DRV_GPU_VP9_SEGMENTATION, 0U);
	memset(&batch, 0, sizeof(batch));
	batch.cmds = cmds;
	batch.capacity = sizeof(cmds) / sizeof(cmds[0]);
	drv_i915_video_hcp_vp9_build(&batch, &decode);
	check("inter no overflow", (uint32_t)batch.overflow, 0U);
	check("inter dwords within the maximum", batch.count <= I915_VIDEO_HCP_VP9_MAX_DWORDS, 1U);
	walk_batch(cmds, batch.count, &walk);
	check_order("inter", &walk, inter_names, sizeof(inter_names) / sizeof(inter_names[0]));
	for (reference = 0U; reference < 3U; reference++) {
		surface = cmds + walk.at[7U + reference];
		check("reference surface pitch and identity", surface[1], (decode.references[reference].pitch - 1U) | ((2U + reference) << 28));
		check("reference surface chroma", surface[2], decode.references[reference].chroma_rows | (4U << 27));
	}
	b = cmds + walk.at[10];
	check_address("inter motion written", b, 31U, decode.buffers[9]);
	for (index = 0U; index < 3U; index++)
		check_address("inter reference", b, 37U + 2U * index, decode.references[index].address);
	for (index = 3U; index < 8U; index++)
		check_address("inter reference repeats last", b, 37U + 2U * index, decode.references[0].address);
	check_address("inter collocated 0", b, 66U, decode.buffers[10]);
	for (index = 1U; index < 8U; index++)
		check_address("inter collocated rest", b, 66U + 2U * index, 0U);
	check_address("context 2", b, 83U, decode.buffers[8] + 2U * 4096U);
	for (index = 0U; index < 8U; index++)
		check("segment number", cmds[walk.at[12U + index] + 1U], index);

	/* A batch too small overflows and nothing is written past it. */
	memset(narrow, 0x5a, sizeof(narrow));
	memset(&batch, 0, sizeof(batch));
	batch.cmds = narrow;
	batch.capacity = 160U;
	drv_i915_video_hcp_vp9_build(&batch, &decode);
	check("narrow overflow", (uint32_t)batch.overflow, 1U);
	check("narrow count goes on", batch.count > 160U, 1U);
	for (index = 160U; index < 200U; index++)
		check("narrow keeps past the capacity", narrow[index], 0x5a5a5a5aU);
}

int
main(void)
{
	test_bytes();
	test_layout();
	test_sequence();
	test_segment_map();
	test_picture_state();
	test_segment_state();
	test_builder();

	printf("%u checks, %u failed\n", g_checks, g_failures);
	printf("i915-vp9: %s\n", g_failures == 0U ? "PASS" : "FAIL");
	return g_failures == 0U ? 0 : 1;
}
