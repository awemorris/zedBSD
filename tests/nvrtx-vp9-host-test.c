/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the VP9 work of the nvrtx video decoder
 * (src/drivers/gpu/nvrtx/nvdec-vp9.c and the VP9 push buffer of
 * nvdec-records.c): the sizes of the work buffers, the picture structure,
 * the state from one picture to the next, the probability, tile and count
 * tables and the push buffer.
 *
 * The expected values were laid out from NVIDIA's public picture structure
 * with a host compiler, apart from the code under test.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drivers/gpu/nvrtx/nvrtx-gsp.h"
#include "drivers/gpu/nvrtx/nvrtx-nvdec.h"
#include "drivers/gpu/nvrtx/nvrtx-nvdec-vp9.h"

/* Count of checks run and failed. */
static int g_checks;
static int g_failures;

/* The state is too large for the stack. */
static struct nvrtx_nvdec_vp9 g_state;
static struct nvrtx_nvdec_vp9 g_before;

/* The count table and the record of it, too large for the stack as well. */
static uint8_t g_count_table[NVRTX_NVDEC_VP9_COUNT_BYTES];
static struct drv_gpu_vp9_counts g_counts;

static void check(const char *name, uint32_t index, int ok);
static void check_value(const char *name, uint32_t index, uint32_t got, uint32_t expected);
static uint32_t crc32_bytes(const void *data, size_t size);
static void check_words(const char *name, const uint8_t *table, uint32_t bytes, const uint32_t *words, uint32_t count);
static void check_sizes(void);
static void check_picture(void);
static void check_state(void);
static void check_probabilities(void);
static void check_tiles(void);
static void check_counts(void);
static void check_push(void);

int
main(void)
{
	/* Each part. */
	check_sizes();
	check_picture();
	check_state();
	check_probabilities();
	check_tiles();
	check_counts();
	check_push();

	/* Reports the total. */
	if (g_failures != 0) {
		printf("nvrtx-vp9-host-test: FAIL (%d of %d checks)\n", g_failures, g_checks);
		return 1;
	}

	printf("nvrtx-vp9-host-test: PASS (%d checks)\n", g_checks);
	return 0;
}

/* Counts a check and prints it when it fails. */
static void
check(
	const char *name,
	uint32_t index,
	int ok)
{
	g_checks++;
	if (ok)
		return;

	g_failures++;
	printf("FAIL: %s [%u]\n", name, index);
}

/* Checks one value and prints both when they differ. */
static void
check_value(
	const char *name,
	uint32_t index,
	uint32_t got,
	uint32_t expected)
{
	if (got != expected)
		printf("%s [%u]: got %08x, expected %08x\n", name, index, got, expected);
	check(name, index, got == expected);
}

/* Reports the CRC-32 (IEEE, reflected) of the bytes. */
static uint32_t
crc32_bytes(
	const void *data,
	size_t size)
{
	const uint8_t *bytes;
	uint32_t crc;
	size_t index;
	int bit;

	bytes = data;
	crc = 0xffffffffU;
	for (index = 0; index < size; index++) {
		crc ^= bytes[index];
		for (bit = 0; bit < 8; bit++) {
			if ((crc & 1U) != 0U)
				crc = (crc >> 1) ^ 0xedb88320U;
			else
				crc >>= 1;
		}
	}

	return crc ^ 0xffffffffU;
}

/*
 * Checks every word of a table against a list of the words that are not
 * zero, each as its byte offset and value in pairs.
 */
static void
check_words(
	const char *name,
	const uint8_t *table,
	uint32_t bytes,
	const uint32_t *words,
	uint32_t count)
{
	uint32_t at;
	uint32_t index;
	uint32_t expected;

	for (at = 0U; at < bytes; at += 4U) {
		expected = 0U;
		for (index = 0U; index < count; index++) {
			if (words[index * 2U] == at)
				expected = words[index * 2U + 1U];
		}

		check_value(name, at, nvrtx_get32(table, at), expected);
	}
}

/* The sizes of the work buffers. */
static void
check_sizes(void)
{
	static const struct {
		uint32_t width, height, control_at, above_at, filter, motion, map;
	} cases[] = {
		{ 128U, 128U, 116736U, 126464U, 146944U, 4096U, 256U },
		{ 352U, 288U, 291840U, 316160U, 469760U, 30720U, 1024U },
		{ 353U, 287U, 291840U, 316160U, 469760U, 30720U, 1024U },
		{ 1920U, 1080U, 992256U, 1074944U, 3686144U, 522240U, 16384U },
		{ 4096U, 2304U, 2101248U, 2276352U, 14072832U, 2359296U, 73728U },
		{ 4096U, 4096U, 3735552U, 4046848U, 25018368U, 4194304U, 131072U },
	};
	struct nvrtx_nvdec_vp9_buffers buffers;
	uint32_t index;

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		nvrtx_nvdec_vp9_buffer_sizes(cases[index].width, cases[index].height, &buffers);
		check_value("control_at", index, buffers.control_at, cases[index].control_at);
		check_value("above_at", index, buffers.above_at, cases[index].above_at);
		check_value("filter", index, buffers.filter, cases[index].filter);
		check_value("motion", index, buffers.motion, cases[index].motion);
		check_value("map", index, buffers.map, cases[index].map);
	}

	/* A very wide and a very tall picture. */
	nvrtx_nvdec_vp9_buffer_sizes(4096U, 64U, &buffers);
	check_value("filter wide", 0U, buffers.filter, 390912U);
	nvrtx_nvdec_vp9_buffer_sizes(64U, 4096U, &buffers);
	check_value("filter tall", 0U, buffers.filter, 4374528U);
}

/* The picture structure of a key picture, an inter picture and two changes of the inter one. */
static void
check_picture(void)
{
	static const uint32_t key_words[] = {
		48U, 0x00001388U, 64U, 0x00000001U, 68U, 0x00000474U, 96U, 0x01200160U,
		100U, 0x01800180U, 104U, 0x00000001U, 112U, 0x003c030cU, 116U, 0x04000000U,
		120U, 0x00000100U, 228U, 0xff000101U, 232U, 0x000000ffU, 236U, 0x000004d3U,
		240U, 0x00000010U,
	};
	static const uint32_t inter_words[] = {
		48U, 0x00011170U, 64U, 0x00000001U, 68U, 0x00000f24U, 72U, 0x04380780U,
		76U, 0x07800780U, 80U, 0x02d00500U, 84U, 0x08000800U, 88U, 0x021c03c0U,
		92U, 0x03c003c0U, 96U, 0x04380780U, 100U, 0x07c007c0U, 104U, 0x00000010U,
		108U, 0x01000000U, 112U, 0xfd64001eU, 116U, 0x0400f905U, 120U, 0x03020401U,
		124U, 0x01020201U, 128U, 0x01010101U, 132U, 0x00000001U, 140U, 0x00000100U,
		152U, 0x00010000U, 160U, 0x01000000U, 164U, 0x000000c8U, 180U, 0xffc10000U,
		208U, 0x00000002U, 236U, 0x00001067U, 240U, 0x00000010U,
	};
	struct drv_gpu_vp9_picture picture;
	struct drv_gpu_vp9_entropy_frame entropy;
	struct nvrtx_nvdec_vp9_plan plan;
	struct nvrtx_nvdec_vp9_buffers buffers;
	struct nvrtx_nvdec_vp9_decode decode;
	uint8_t pic[NVRTX_NVDEC_VP9_PIC_BYTES];
	uint32_t at;
	uint32_t word;

	/* The key picture. */
	memset(&picture, 0, sizeof(picture));
	memset(&entropy, 0, sizeof(entropy));
	memset(&plan, 0, sizeof(plan));
	memset(&decode, 0, sizeof(decode));
	picture.width = 352U;
	picture.height = 288U;
	picture.bit_depth = 8U;
	picture.flags = DRV_GPU_VP9_KEY | DRV_GPU_VP9_FILTER_DELTA;
	picture.loop_level = 12U;
	picture.loop_sharpness = 3U;
	picture.quantizer = 60U;
	picture.loop_reference[0] = 1;
	picture.loop_reference[2] = -1;
	picture.loop_reference[3] = -1;
	entropy.transform_mode = 4U;
	nvrtx_nvdec_vp9_buffer_sizes(352U, 288U, &buffers);
	decode.picture = &picture;
	decode.entropy = &entropy;
	decode.plan = &plan;
	decode.buffers = &buffers;
	decode.stream_bytes = 5000U;
	decode.pitch = 384U;
	memset(pic, 0xaa, sizeof(pic));
	nvrtx_nvdec_vp9_pic(pic, &decode);
	check_words("key", pic, sizeof(pic), key_words, sizeof(key_words) / sizeof(key_words[0]) / 2U);
	check_value("key crc", 0U, crc32_bytes(pic, sizeof(pic)), 0x3fcbeaefU);

	/* The inter picture, with scaled references and segmentation. */
	memset(&picture, 0, sizeof(picture));
	memset(&entropy, 0, sizeof(entropy));
	memset(&plan, 0, sizeof(plan));
	memset(&decode, 0, sizeof(decode));
	picture.width = 1920U;
	picture.height = 1080U;
	picture.bit_depth = 8U;
	picture.flags = DRV_GPU_VP9_HIGH_PRECISION | DRV_GPU_VP9_SEGMENTATION |
	    DRV_GPU_VP9_SEGMENT_MAP | DRV_GPU_VP9_SEGMENT_TEMPORAL |
	    DRV_GPU_VP9_SEGMENT_ABSOLUTE;
	picture.sign_bias = 1U << 3;
	picture.loop_level = 30U;
	picture.quantizer = 100U;
	picture.delta_y_dc = -3;
	picture.delta_uv_dc = -7;
	picture.delta_uv_ac = 5;
	picture.filter = 4U;
	picture.tile_columns_log2 = 2U;
	picture.tile_rows_log2 = 1U;
	picture.segment_enabled[0] = 1U << DRV_GPU_VP9_FEATURE_QUANTIZER;
	picture.segment_value[0][DRV_GPU_VP9_FEATURE_QUANTIZER] = 200;
	picture.segment_enabled[2] = 1U << DRV_GPU_VP9_FEATURE_FILTER;
	picture.segment_value[2][DRV_GPU_VP9_FEATURE_FILTER] = -63;
	picture.segment_enabled[5] = 1U << DRV_GPU_VP9_FEATURE_REFERENCE;
	picture.segment_value[5][DRV_GPU_VP9_FEATURE_REFERENCE] = 2;
	picture.segment_enabled[7] = 1U << DRV_GPU_VP9_FEATURE_SKIP;
	picture.segment_value[7][DRV_GPU_VP9_FEATURE_SKIP] = 1;

	/* A value of a feature that is not on must not reach the structure. */
	picture.segment_value[3][DRV_GPU_VP9_FEATURE_QUANTIZER] = 77;
	picture.reference[0].width = 1920U;
	picture.reference[0].height = 1080U;
	picture.reference[1].width = 1280U;
	picture.reference[1].height = 720U;
	picture.reference[2].width = 960U;
	picture.reference[2].height = 540U;
	entropy.transform_mode = 4U;
	entropy.reference_mode = 2U;
	entropy.fixed_reference = 3U;
	entropy.variable_reference[0] = 1U;
	entropy.variable_reference[1] = 2U;
	plan.previous_motion = 1U;
	nvrtx_nvdec_vp9_buffer_sizes(1920U, 1080U, &buffers);
	decode.picture = &picture;
	decode.entropy = &entropy;
	decode.plan = &plan;
	decode.buffers = &buffers;
	decode.stream_bytes = 70000U;
	decode.pitch = 1984U;
	decode.reference_pitch[0] = 1920U;
	decode.reference_pitch[1] = 2048U;
	decode.reference_pitch[2] = 960U;
	nvrtx_nvdec_vp9_pic(pic, &decode);
	check_words("inter", pic, sizeof(pic), inter_words, sizeof(inter_words) / sizeof(inter_words[0]) / 2U);
	check_value("inter crc", 0U, crc32_bytes(pic, sizeof(pic)), 0xbad05b00U);

	/* The same as intra only: no references, no higher precision, and the flag. */
	picture.flags |= DRV_GPU_VP9_INTRA_ONLY;
	nvrtx_nvdec_vp9_pic(pic, &decode);
	for (at = 72U; at < 96U; at += 4U)
		check_value("intra only references", at, nvrtx_get32(pic, at), 0U);
	check_value("intra only precision", 0U, pic[120], 0U);
	check_value("intra only flag", 0U, pic[104] & 0x20U, 0x20U);

	/* The same without segmentation: nothing from 128 to 227. */
	picture.flags &= ~(uint32_t)(DRV_GPU_VP9_INTRA_ONLY | DRV_GPU_VP9_SEGMENTATION);
	nvrtx_nvdec_vp9_pic(pic, &decode);
	for (at = 128U; at < 228U; at += 4U) {
		word = nvrtx_get32(pic, at);
		check_value("no segmentation", at, word, 0U);
	}
}

/* One step of the state test: the picture, what it should plan, and what the state holds after. */
struct step {
	uint32_t flags, width, height, refresh;
	int32_t setup;
	uint32_t failed;
	uint32_t motion_write, map_write, clear_map, previous_key, resized, previous_motion;
	uint32_t motion, map, last_width, last_height;
	uint32_t slot_valid;	/* a bit for each slot that holds a picture after */
};

/* The state over a run of pictures, one of them failing. */
static void
check_state(void)
{
	static const struct step steps[] = {
		/* A key picture that writes a segment map: everything starts. */
		{ DRV_GPU_VP9_KEY | DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_SEGMENT_MAP, 352U, 288U, 0xffU, 0, 0U,
		  0U, 0U, 1U, 0U, 0U, 0U,
		  1U, 1U, 352U, 288U, 0x01U },
		/* An inter picture that takes the key picture's motion vectors. */
		{ DRV_GPU_VP9_PREVIOUS_MOTION, 352U, 288U, 0x01U, 1, 0U,
		  1U, 1U, 0U, 1U, 0U, 1U,
		  0U, 1U, 352U, 288U, 0x03U },
		/* An inter picture that writes a new map: the map buffers change places. */
		{ DRV_GPU_VP9_PREVIOUS_MOTION | DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_SEGMENT_MAP, 352U, 288U, 0x02U, 2, 0U,
		  0U, 1U, 0U, 0U, 0U, 1U,
		  1U, 0U, 352U, 288U, 0x07U },
		/* A picture that fails: its slot is lost, the buffers stay. */
		{ DRV_GPU_VP9_PREVIOUS_MOTION, 352U, 288U, 0x04U, 1, 1U,
		  1U, 0U, 0U, 0U, 0U, 1U,
		  1U, 0U, 0U, 0U, 0x05U },
		/* The picture after the failure starts the contexts again. */
		{ DRV_GPU_VP9_PREVIOUS_MOTION, 352U, 288U, 0x04U, 1, 0U,
		  1U, 0U, 1U, 0U, 0U, 0U,
		  0U, 0U, 352U, 288U, 0x07U },
		/* A second key picture. */
		{ DRV_GPU_VP9_KEY, 352U, 288U, 0xffU, 0, 0U,
		  0U, 0U, 1U, 0U, 0U, 0U,
		  1U, 0U, 352U, 288U, 0x07U },
		/* An inter picture of another extent. */
		{ DRV_GPU_VP9_PREVIOUS_MOTION, 176U, 144U, 0x01U, 3, 0U,
		  1U, 0U, 1U, 1U, 1U, 0U,
		  0U, 0U, 176U, 144U, 0x0fU },
		/* Segmentation without a new map, and nothing refreshed: the map stays, the slot holds nothing. */
		{ DRV_GPU_VP9_PREVIOUS_MOTION | DRV_GPU_VP9_SEGMENTATION, 176U, 144U, 0x00U, 4, 0U,
		  0U, 0U, 0U, 0U, 0U, 1U,
		  1U, 0U, 176U, 144U, 0x0fU },
		/* A map flag without segmentation changes nothing of the map. */
		{ DRV_GPU_VP9_PREVIOUS_MOTION | DRV_GPU_VP9_SEGMENT_MAP, 176U, 144U, 0x01U, 4, 0U,
		  1U, 0U, 0U, 0U, 0U, 1U,
		  0U, 0U, 176U, 144U, 0x1fU },
		/* An error resilient picture takes nothing of the last one. */
		{ DRV_GPU_VP9_PREVIOUS_MOTION | DRV_GPU_VP9_ERROR_RESILIENT, 176U, 144U, 0x01U, 2, 0U,
		  0U, 0U, 1U, 0U, 0U, 0U,
		  1U, 0U, 176U, 144U, 0x1fU },
	};
	struct drv_gpu_vp9_picture picture;
	struct drv_gpu_vp9_entropy_frame frame;
	struct nvrtx_nvdec_vp9_plan plan;
	const struct step *step;
	uint32_t valid;
	uint32_t index;
	uint32_t slot;

	memset(&g_state, 0x55, sizeof(g_state));
	nvrtx_nvdec_vp9_reset(&g_state);
	check("reset needs reset", 0U, g_state.entropy.needs_reset == 1U);
	check("reset motion", 0U, g_state.motion == 0U);
	check("reset map", 0U, g_state.map == 0U);
	check("reset last", 0U, g_state.last_width == 0U && g_state.last_height == 0U);
	for (slot = 0U; slot < DRV_GPU_VP9_SLOTS; slot++)
		check("reset slot", slot, g_state.slots[slot].valid == 0U);

	for (index = 0U; index < sizeof(steps) / sizeof(steps[0]); index++) {
		step = &steps[index];
		memset(&picture, 0, sizeof(picture));
		memset(&frame, 0, sizeof(frame));
		picture.flags = step->flags;
		picture.width = step->width;
		picture.height = step->height;
		picture.refresh = step->refresh;
		picture.setup = step->setup;

		/* The plan changes nothing of the state. */
		memcpy(&g_before, &g_state, sizeof(g_state));
		memset(&plan, 0xaa, sizeof(plan));
		nvrtx_nvdec_vp9_plan(&g_state, &picture, &plan);
		check("plan leaves state", index, memcmp(&g_before, &g_state, sizeof(g_state)) == 0);
		check_value("motion_write", index, plan.motion_write, step->motion_write);
		check_value("map_write", index, plan.map_write, step->map_write);
		check_value("clear_map", index, plan.clear_map, step->clear_map);
		check_value("previous_key", index, plan.previous_key, step->previous_key);
		check_value("resized", index, plan.resized, step->resized);
		check_value("previous_motion", index, plan.previous_motion, step->previous_motion);

		if (step->failed != 0U) {
			nvrtx_nvdec_vp9_lost(&g_state, step->setup);
			check("lost needs reset", index, g_state.entropy.needs_reset == 1U);
		} else {
			nvrtx_nvdec_vp9_done(&g_state, &picture);
			drv_gpu_vp9_entropy_end(&g_state.entropy, &picture, &frame, NULL);
		}

		check_value("motion", index, g_state.motion, step->motion);
		check_value("map", index, g_state.map, step->map);
		check_value("last_width", index, g_state.last_width, step->last_width);
		check_value("last_height", index, g_state.last_height, step->last_height);
		valid = 0U;
		for (slot = 0U; slot < DRV_GPU_VP9_SLOTS; slot++) {
			if (g_state.slots[slot].valid != 0U)
				valid |= 1U << slot;
		}

		check_value("slots", index, valid, step->slot_valid);
	}

	/* A setup that is no slot writes nothing outside them. */
	memcpy(&g_before, &g_state, sizeof(g_state));
	g_before.entropy.needs_reset = 1U;
	g_before.entropy.last_key = 0U;
	g_before.last_width = 0U;
	g_before.last_height = 0U;
	nvrtx_nvdec_vp9_lost(&g_state, -1);
	check("lost -1", 0U, memcmp(&g_before, &g_state, sizeof(g_state)) == 0);
	nvrtx_nvdec_vp9_lost(&g_state, 16);
	check("lost 16", 0U, memcmp(&g_before, &g_state, sizeof(g_state)) == 0);
}

/* The probability table of a picture with a predicted segment map, and of one without a map. */
static void
check_probabilities(void)
{
	struct drv_gpu_vp9_picture picture;
	uint8_t table[NVRTX_NVDEC_VP9_PROBABILITY_BYTES];
	uint32_t sum;
	uint32_t index;

	memset(&picture, 0, sizeof(picture));
	picture.flags = DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_SEGMENT_MAP |
	    DRV_GPU_VP9_SEGMENT_TEMPORAL;
	for (index = 0U; index < 7U; index++)
		picture.tree_probability[index] = (uint8_t)(10U + index);
	for (index = 0U; index < 3U; index++)
		picture.prediction_probability[index] = (uint8_t)(21U + index);

	memset(table, 0xaa, sizeof(table));
	nvrtx_nvdec_vp9_probabilities(table, &picture, &drv_gpu_vp9_default_probabilities);
	sum = 0U;
	for (index = 0U; index < sizeof(table); index++)
		sum += table[index];
	check_value("probability crc", 0U, crc32_bytes(table, sizeof(table)), 0xacf7eeecU);
	check_value("probability sum", 0U, sum, 256039U);

	/* A predicted map's probabilities, unpredicted, then no map at all. */
	picture.flags = DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_SEGMENT_MAP;
	nvrtx_nvdec_vp9_probabilities(table, &picture, &drv_gpu_vp9_default_probabilities);
	for (index = 0U; index < 7U; index++)
		check_value("tree", index, table[903U + index], 10U + index);
	for (index = 910U; index < 913U; index++)
		check_value("prediction unused", index, table[index], 255U);

	picture.flags = DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_SEGMENT_TEMPORAL;
	nvrtx_nvdec_vp9_probabilities(table, &picture, &drv_gpu_vp9_default_probabilities);
	for (index = 903U; index < 913U; index++)
		check_value("no map", index, table[index], 255U);

	picture.flags = DRV_GPU_VP9_SEGMENT_MAP | DRV_GPU_VP9_SEGMENT_TEMPORAL;
	nvrtx_nvdec_vp9_probabilities(table, &picture, &drv_gpu_vp9_default_probabilities);
	for (index = 903U; index < 913U; index++)
		check_value("no segmentation", index, table[index], 255U);
}

/* The tile table of four extents, up to four rows and sixteen columns of tiles. */
static void
check_tiles(void)
{
	static const struct {
		uint32_t width, height, columns_log2, rows_log2, words, crc;
		uint32_t first[16];
	} cases[] = {
		{ 352U, 288U, 0U, 0U, 16U, 0x477f08c3U, { 0x00050006U } },
		{ 1920U, 1080U, 2U, 1U, 4U, 0xaad5da2eU,
		  { 0x00080007U, 0x00080008U, 0x00080007U, 0x00080008U } },
		{ 1000U, 130U, 1U, 2U, 4U, 0x4e17c1efU,
		  { 0x00000008U, 0x00000008U, 0x00010008U, 0x00010008U } },
		{ 4096U, 2304U, 4U, 2U, 16U, 0x88c94d92U,
		  { 0x00090004U, 0x00090004U, 0x00090004U, 0x00090004U,
		    0x00090004U, 0x00090004U, 0x00090004U, 0x00090004U,
		    0x00090004U, 0x00090004U, 0x00090004U, 0x00090004U,
		    0x00090004U, 0x00090004U, 0x00090004U, 0x00090004U } },
	};
	struct drv_gpu_vp9_picture picture;
	uint8_t table[NVRTX_NVDEC_VP9_TILE_BYTES];
	uint32_t index;
	uint32_t word;

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		memset(&picture, 0, sizeof(picture));
		picture.width = cases[index].width;
		picture.height = cases[index].height;
		picture.tile_columns_log2 = cases[index].columns_log2;
		picture.tile_rows_log2 = cases[index].rows_log2;
		memset(table, 0xaa, sizeof(table));
		nvrtx_nvdec_vp9_tiles(table, &picture);
		for (word = 0U; word < cases[index].words; word++)
			check_value("tile word", index * 100U + word, nvrtx_get32(table, word * 4U), cases[index].first[word]);
		check_value("tile fixed", index, nvrtx_get32(table, 0x6f4U), 0x00010009U);
		check_value("tile crc", index, crc32_bytes(table, sizeof(table)), cases[index].crc);
	}
}

/* The record of the counts of a table whose n-th word is n * 3 + 1, and of one whose decisions fall short. */
static void
check_counts(void)
{
	uint32_t index;

	for (index = 0U; index < NVRTX_NVDEC_VP9_COUNT_BYTES / 4U; index++)
		nvrtx_put32(g_count_table, index * 4U, index * 3U + 1U);

	check_value("count size", 0U, (uint32_t)sizeof(g_counts), 13208U);
	memset(&g_counts, 0xaa, sizeof(g_counts));
	nvrtx_nvdec_vp9_counts(g_count_table, &g_counts);
	check_value("count crc", 0U, crc32_bytes(&g_counts, sizeof(g_counts)), 0xab97e1c5U);

	/*
	 * The sixth context of the third size decided its end once, while the
	 * table says the block ended more often than that: none went on.
	 */
	nvrtx_put32(g_count_table, 10960U + 2U * 576U + 5U * 4U, 1U);
	nvrtx_nvdec_vp9_counts(g_count_table, &g_counts);
	check_value("decisions short", 0U, g_counts.more_coefficients[2][0][0][0][5][1], 0U);
	check_value("decisions short ended", 0U, g_counts.more_coefficients[2][0][0][0][5][0],
	    (uint32_t)((1744U + 2U * 2304U + 5U * 16U + 12U) / 4U * 3U + 1U));
}

/* The push buffer of one picture, every address different. */
static void
check_push(void)
{
	static const uint32_t words[40] = {
		0x20018080U, 0x00000009U,		/* the application */
		0x20018100U, 0x00000059U,		/* the control word */
		0x20018103U, 0x00000007U,		/* the picture index */
		0x20018101U, 0x12345678U,		/* the picture structure */
		0x20018102U, 0x00000022U,		/* the bitstream */
		0x20018109U, 0x00000033U,		/* the status */
		0x20018170U, 0x00000044U,		/* the probabilities */
		0x20018171U, 0x00000055U,		/* the counts */
		0x20018172U, 0x00000066U,		/* the map read */
		0x20018173U, 0x00000077U,		/* the map written */
		0x20018174U, 0x00000088U,		/* the tiles */
		0x20018175U, 0x00000099U,		/* the motion written */
		0x20018176U, 0x000000aaU,		/* the motion read */
		0x20018177U, 0x000000bbU,		/* the filter buffer */
		0x2004810cU, 0x00000100U, 0x00000101U, 0x00000102U, 0x00000103U,
		0x2004811dU, 0x00000200U, 0x00000201U, 0x00000202U, 0x00000203U,
		0x200180c0U, 0x00000000U,		/* the start */
	};
	struct nvrtx_nvdec_frame frame;
	struct nvrtx_nvdec_vp9_frame vp9;
	uint8_t push[NVRTX_NVDEC_DECODE_PUSH_BYTES];
	uint32_t index;
	size_t length;

	memset(&frame, 0, sizeof(frame));
	frame.pic = 0x1234567800ULL;
	frame.bitstream = 0x2200ULL;
	frame.status = 0x3300ULL;
	frame.serial = 7U;
	for (index = 0U; index < NVRTX_NVDEC_VP9_SURFACES; index++) {
		frame.luma[index] = 0x10000ULL + index * 0x100ULL;
		frame.chroma[index] = 0x20000ULL + index * 0x100ULL;
	}

	vp9.probabilities = 0x4400ULL;
	vp9.counts = 0x5500ULL;
	vp9.map_read = 0x6600ULL;
	vp9.map_write = 0x7700ULL;
	vp9.tiles = 0x8800ULL;
	vp9.motion_write = 0x9900ULL;
	vp9.motion_read = 0xaa00ULL;
	vp9.filter = 0xbb00ULL;

	memset(push, 0xaa, sizeof(push));
	length = nvrtx_nvdec_push_vp9(push, &frame, &vp9);
	check_value("push length", 0U, (uint32_t)length, 160U);
	for (index = 0U; index < 40U; index++)
		check_value("push word", index, nvrtx_get32(push, index * 4U), words[index]);
	for (index = 160U; index < sizeof(push); index++)
		check_value("push past the end", index, push[index], 0xaaU);
}
