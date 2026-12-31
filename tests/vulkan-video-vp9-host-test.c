/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of libvulkan's VP9 decode (userland/desktop/libvulkan/
 * video.c): the words written for a picture record, a profile and a decode
 * are compared with words laid out by hand from the wire layout (every
 * number 32 bits with its sign, a pointer a 64-bit presence word, the VP9
 * arrays without a count, the one-bit flags packed from bit 0 in declared
 * order); the picture record is read back with the reader the GPU drivers
 * share; the capability record of a reply is filled; and a VP9 video profile
 * is accepted or refused with the standard reason.
 *
 * Build and run:
 *   sh tests/vulkan-video-vp9-host-test.sh [WORKDIR]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "userland/desktop/libvulkan/video.c"
#include "src/drivers/gpu/video/vp9-picture.h"
#include <uapi/errno.h>

/* The words of an expected stream, at most. */
#define EXPECTED_WORDS	256U

#define CHECK(condition) do { \
	check_count++; \
	if (!(condition)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		failure_count++; \
	} \
} while (0)

int vp9_host_read(const uint8_t *bytes, size_t size, struct drv_gpu_vp9_picture *picture, size_t *consumed);

/* A stream of words laid out by hand. */
struct expected {
	uint32_t word[EXPECTED_WORDS];
	size_t count;
};

/* A picture record with the standard records it points to. */
struct source {
	VkVideoDecodeVP9PictureInfoKHR record;
	StdVideoDecodeVP9PictureInfo std;
	StdVideoVP9ColorConfig color;
	StdVideoVP9LoopFilter filter;
	StdVideoVP9Segmentation segmentation;
};

static unsigned check_count;
static unsigned failure_count;

/* Adds one word to an expected stream. */
static void
push(
	struct expected *expected,
	uint32_t word)
{
	CHECK(expected->count < EXPECTED_WORDS);
	if (expected->count < EXPECTED_WORDS)
		expected->word[expected->count++] = word;
}

/* Adds a presence word, two words, low first. */
static void
push_presence(
	struct expected *expected,
	uint32_t present)
{
	push(expected, present);
	push(expected, 0);
}

/* Tells whether a writer holds exactly the expected words. */
static int
same_words(
	const struct vulkan_writer *writer,
	const struct expected *expected)
{
	uint32_t word;
	size_t index;

	if (writer->error != VK_SUCCESS || writer->bytes != expected->count * 4U) {
		fprintf(stderr, "  %zu bytes written, %zu expected\n", writer->bytes, expected->count * 4U);
		return 0;
	}
	for (index = 0; index < expected->count; index++) {
		memcpy(&word, writer->data + index * 4U, 4U);
		if (word != expected->word[index]) {
			fprintf(stderr, "  word %zu: 0x%08x, expected 0x%08x\n", index, word, expected->word[index]);
			return 0;
		}
	}
	return 1;
}

/* The word at one index of a written stream. */
static uint32_t
word_at(
	const struct vulkan_writer *writer,
	size_t index)
{
	uint32_t word;

	CHECK((index + 1U) * 4U <= writer->bytes);
	if ((index + 1U) * 4U > writer->bytes)
		return 0xdeadbeefU;
	memcpy(&word, writer->data + index * 4U, 4U);
	return word;
}

/* A picture record with all of its standard records present and every value zero. */
static void
source_clear(
	struct source *source)
{
	memset(source, 0, sizeof(*source));
	source->record.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PICTURE_INFO_KHR;
	source->record.pStdPictureInfo = &source->std;
	source->std.pColorConfig = &source->color;
	source->std.pLoopFilter = &source->filter;
	source->std.pSegmentation = &source->segmentation;
}

/* Every field distinct, the signed ones at their ends. */
static void
source_full(
	struct source *source)
{
	static const uint8_t enabled[8] = { 0x0f, 0x00, 0x05, 0x0a, 0x01, 0x02, 0x04, 0x08 };
	unsigned segment;
	unsigned feature;
	unsigned index;

	source_clear(source);
	source->record.referenceNameSlotIndices[0] = -1;
	source->record.referenceNameSlotIndices[1] = 15;
	source->record.referenceNameSlotIndices[2] = 7;
	source->record.uncompressedHeaderOffset = 1;
	source->record.compressedHeaderOffset = 2000;
	source->record.tilesOffset = 0xffffffffU;

	source->std.flags.error_resilient_mode = 1;
	source->std.flags.allow_high_precision_mv = 1;
	source->std.flags.frame_parallel_decoding_mode = 1;
	source->std.flags.segmentation_enabled = 1;
	source->std.flags.UsePrevFrameMvs = 1;
	source->std.profile = STD_VIDEO_VP9_PROFILE_0;
	source->std.frame_type = STD_VIDEO_VP9_FRAME_TYPE_NON_KEY;
	source->std.frame_context_idx = 3;
	source->std.reset_frame_context = 2;
	source->std.refresh_frame_flags = 0xa5;
	source->std.ref_frame_sign_bias_mask = 0x0c;
	source->std.interpolation_filter = STD_VIDEO_VP9_INTERPOLATION_FILTER_SWITCHABLE;
	source->std.base_q_idx = 255;
	source->std.delta_q_y_dc = -128;
	source->std.delta_q_uv_dc = 127;
	source->std.delta_q_uv_ac = -1;
	source->std.tile_cols_log2 = 6;
	source->std.tile_rows_log2 = 2;

	source->color.flags.color_range = 1;
	source->color.BitDepth = 8;
	source->color.subsampling_x = 1;
	source->color.subsampling_y = 1;
	source->color.color_space = STD_VIDEO_VP9_COLOR_SPACE_BT_709;

	source->filter.flags.loop_filter_delta_enabled = 1;
	source->filter.loop_filter_level = 63;
	source->filter.loop_filter_sharpness = 7;
	source->filter.update_ref_delta = 0x0f;
	source->filter.loop_filter_ref_deltas[0] = 1;
	source->filter.loop_filter_ref_deltas[2] = -1;
	source->filter.loop_filter_ref_deltas[3] = -64;
	source->filter.update_mode_delta = 3;
	source->filter.loop_filter_mode_deltas[0] = -63;
	source->filter.loop_filter_mode_deltas[1] = 63;

	source->segmentation.flags.segmentation_update_map = 1;
	source->segmentation.flags.segmentation_update_data = 1;
	for (index = 0; index < 6; index++)
		source->segmentation.segmentation_tree_probs[index] = (uint8_t)(index + 1U);
	source->segmentation.segmentation_tree_probs[6] = 255;
	for (index = 0; index < 3; index++)
		source->segmentation.segmentation_pred_prob[index] = (uint8_t)(index + 7U);
	for (segment = 0; segment < 8; segment++) {
		source->segmentation.FeatureEnabled[segment] = enabled[segment];
		for (feature = 0; feature < 4; feature++)
			source->segmentation.FeatureData[segment][feature] = (int16_t)(segment * 10U + feature + 1U);
		source->segmentation.FeatureData[segment][2] = (int16_t)-source->segmentation.FeatureData[segment][2];
	}
	source->segmentation.FeatureData[0][0] = -32768;
	source->segmentation.FeatureData[0][1] = 32767;
}

/* The words of source_full() as the wire lays them out. */
static void
expected_full(
	struct expected *expected)
{
	static const uint32_t enabled[8] = { 0x0f, 0x00, 0x05, 0x0a, 0x01, 0x02, 0x04, 0x08 };
	unsigned segment;
	unsigned feature;
	uint32_t value;

	expected->count = 0;
	push(expected, 1000514002U);			/* sType */
	push_presence(expected, 0);			/* no chain */
	push_presence(expected, 1);			/* pStdPictureInfo */
	push(expected, 0x01U | 0x04U | 0x10U | 0x20U | 0x80U);
	push(expected, 0);				/* profile 0 */
	push(expected, 1);				/* non-key */
	push(expected, 3);
	push(expected, 2);
	push(expected, 0xa5);
	push(expected, 0x0c);
	push(expected, 4);				/* switchable */
	push(expected, 255);
	push(expected, 0xffffff80U);			/* -128 */
	push(expected, 127);
	push(expected, 0xffffffffU);			/* -1 */
	push(expected, 6);
	push(expected, 2);
	push_presence(expected, 1);			/* pColorConfig */
	push(expected, 1);				/* color_range */
	push(expected, 8);
	push(expected, 1);
	push(expected, 1);
	push(expected, 2);				/* BT.709 */
	push_presence(expected, 1);			/* pLoopFilter */
	push(expected, 1);				/* delta_enabled */
	push(expected, 63);
	push(expected, 7);
	push(expected, 0x0f);
	push(expected, 1);
	push(expected, 0);
	push(expected, 0xffffffffU);
	push(expected, 0xffffffc0U);			/* -64 */
	push(expected, 3);
	push(expected, 0xffffffc1U);			/* -63 */
	push(expected, 63);
	push_presence(expected, 1);			/* pSegmentation */
	push(expected, 0x01U | 0x04U);			/* update_map, update_data */
	push(expected, 1);
	push(expected, 2);
	push(expected, 3);
	push(expected, 4);
	push(expected, 5);
	push(expected, 6);
	push(expected, 255);
	push(expected, 7);
	push(expected, 8);
	push(expected, 9);
	for (segment = 0; segment < 8; segment++)
		push(expected, enabled[segment]);
	for (segment = 0; segment < 8; segment++) {
		for (feature = 0; feature < 4; feature++) {
			value = segment * 10U + feature + 1U;
			if (feature == 2)
				value = 0U - value;
			if (segment == 0 && feature == 0)
				value = 0xffff8000U;	/* -32768 */
			if (segment == 0 && feature == 1)
				value = 32767U;
			push(expected, value);
		}
	}
	push(expected, 0xffffffffU);			/* slot -1 */
	push(expected, 15);
	push(expected, 7);
	push(expected, 1);
	push(expected, 2000);
	push(expected, 0xffffffffU);
}

/* Writes a picture record and reads its fields with the drivers' reader. */
static int
write_and_read(
	const struct source *source,
	struct drv_gpu_vp9_picture *picture)
{
	struct vulkan_writer writer;
	size_t consumed;
	int error;

	vulkan_writer_init(&writer);
	video_encode_struct(&writer, (const VkBaseInStructure *)&source->record);
	CHECK(writer.error == VK_SUCCESS);

	/* The reader starts after the sType and the absent chain link. */
	CHECK(writer.bytes > 12U);
	consumed = 0;
	error = vp9_host_read(writer.data + 12U, writer.bytes - 12U, picture, &consumed);
	if (error == 0)
		CHECK(consumed == writer.bytes - 12U);
	vulkan_writer_finish(&writer);
	return error;
}

/* Every field written is the word the layout names, and the drivers read it back. */
static void
test_full(void)
{
	static const uint32_t enabled[8] = { 0x0f, 0x00, 0x05, 0x0a, 0x01, 0x02, 0x04, 0x08 };
	static struct source source;
	struct vulkan_writer writer;
	struct expected expected;
	struct drv_gpu_vp9_picture picture;
	unsigned segment;
	unsigned feature;
	int32_t value;
	int error;

	source_full(&source);
	expected_full(&expected);
	vulkan_writer_init(&writer);
	video_encode_struct(&writer, (const VkBaseInStructure *)&source.record);
	CHECK(same_words(&writer, &expected));
	vulkan_writer_finish(&writer);

	error = write_and_read(&source, &picture);
	CHECK(error == 0);
	CHECK(picture.flags == (DRV_GPU_VP9_ERROR_RESILIENT | DRV_GPU_VP9_HIGH_PRECISION | DRV_GPU_VP9_PARALLEL |
				DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_PREVIOUS_MOTION | DRV_GPU_VP9_HAS_COLOR |
				DRV_GPU_VP9_HAS_FILTER | DRV_GPU_VP9_HAS_SEGMENTS | DRV_GPU_VP9_FILTER_DELTA |
				DRV_GPU_VP9_SEGMENT_MAP | DRV_GPU_VP9_SEGMENT_DATA));
	CHECK(picture.profile == 0 && picture.bit_depth == 8);
	CHECK(picture.subsampling_x == 1 && picture.subsampling_y == 1);
	CHECK(picture.context == 3 && picture.reset_context == 2);
	CHECK(picture.refresh == 0xa5 && picture.sign_bias == 0x0c && picture.filter == 4);
	CHECK(picture.quantizer == 255);
	CHECK(picture.delta_y_dc == -128 && picture.delta_uv_dc == 127 && picture.delta_uv_ac == -1);
	CHECK(picture.tile_columns_log2 == 6 && picture.tile_rows_log2 == 2);
	CHECK(picture.loop_level == 63 && picture.loop_sharpness == 7);
	CHECK(picture.loop_reference[0] == 1 && picture.loop_reference[1] == 0);
	CHECK(picture.loop_reference[2] == -1 && picture.loop_reference[3] == -64);
	CHECK(picture.loop_mode[0] == -63 && picture.loop_mode[1] == 63);
	CHECK(picture.tree_probability[0] == 1 && picture.tree_probability[5] == 6 && picture.tree_probability[6] == 255);
	CHECK(picture.prediction_probability[0] == 7 && picture.prediction_probability[2] == 9);
	for (segment = 0; segment < 8; segment++) {
		CHECK(picture.segment_enabled[segment] == enabled[segment]);
		for (feature = 0; feature < 4; feature++) {
			value = (int32_t)source.segmentation.FeatureData[segment][feature];
			if ((enabled[segment] & (1U << feature)) == 0)
				value = 0;
			CHECK(picture.segment_value[segment][feature] == value);
		}
	}
	CHECK(picture.segment_value[0][0] == -32768 && picture.segment_value[0][1] == 32767);
	CHECK(picture.reference[0].slot == -1 && picture.reference[1].slot == 15 && picture.reference[2].slot == 7);
	CHECK(picture.header_offset == 1 && picture.compressed_offset == 2000 && picture.tiles_offset == 0xffffffffU);
}

/* Absent standard records are an absent presence word, and nothing more. */
static void
test_absent(void)
{
	static struct source source;
	struct vulkan_writer writer;
	struct expected expected;
	struct drv_gpu_vp9_picture picture;
	unsigned index;
	int error;

	/* No color configuration, loop filter or segmentation on a key frame. */
	source_clear(&source);
	source.std.frame_type = STD_VIDEO_VP9_FRAME_TYPE_KEY;
	source.std.pColorConfig = NULL;
	source.std.pLoopFilter = NULL;
	source.std.pSegmentation = NULL;
	expected.count = 0;
	push(&expected, 1000514002U);
	push_presence(&expected, 0);
	push_presence(&expected, 1);
	for (index = 0; index < 14; index++)
		push(&expected, 0);
	push_presence(&expected, 0);
	push_presence(&expected, 0);
	push_presence(&expected, 0);
	for (index = 0; index < 6; index++)
		push(&expected, 0);
	vulkan_writer_init(&writer);
	video_encode_struct(&writer, (const VkBaseInStructure *)&source.record);
	CHECK(same_words(&writer, &expected));
	vulkan_writer_finish(&writer);
	error = write_and_read(&source, &picture);
	CHECK(error == 0);
	CHECK(picture.flags == DRV_GPU_VP9_KEY);
	CHECK(picture.tree_probability[0] == 255 && picture.prediction_probability[2] == 255);

	/* No standard picture information: the drivers refuse it. */
	source.record.pStdPictureInfo = NULL;
	expected.count = 0;
	push(&expected, 1000514002U);
	push_presence(&expected, 0);
	push_presence(&expected, 0);
	for (index = 0; index < 6; index++)
		push(&expected, 0);
	vulkan_writer_init(&writer);
	video_encode_struct(&writer, (const VkBaseInStructure *)&source.record);
	CHECK(same_words(&writer, &expected));
	vulkan_writer_finish(&writer);
	error = write_and_read(&source, &picture);
	CHECK(error == EBADMSG);
}

/* Each one-bit value alone lands on its own bit. */
static void
test_flags(void)
{
	static const uint32_t filter_bit[2] = { DRV_GPU_VP9_FILTER_DELTA, DRV_GPU_VP9_FILTER_DELTA_UPDATE };
	static const uint32_t segment_bit[4] = {
		DRV_GPU_VP9_SEGMENT_MAP, DRV_GPU_VP9_SEGMENT_TEMPORAL, DRV_GPU_VP9_SEGMENT_DATA, DRV_GPU_VP9_SEGMENT_ABSOLUTE
	};
	static struct source source;
	struct vulkan_writer writer;
	struct drv_gpu_vp9_picture picture;
	uint32_t has;
	unsigned bit;
	int error;

	has = DRV_GPU_VP9_HAS_COLOR | DRV_GPU_VP9_HAS_FILTER | DRV_GPU_VP9_KEY;

	/* The picture information's eight, in declared order; the sixth keeps the segment record. */
	for (bit = 0; bit < 8; bit++) {
		source_clear(&source);
		source.std.flags.error_resilient_mode = bit == 0;
		source.std.flags.intra_only = bit == 1;
		source.std.flags.allow_high_precision_mv = bit == 2;
		source.std.flags.refresh_frame_context = bit == 3;
		source.std.flags.frame_parallel_decoding_mode = bit == 4;
		source.std.flags.segmentation_enabled = bit == 5;
		source.std.flags.show_frame = bit == 6;
		source.std.flags.UsePrevFrameMvs = bit == 7;
		vulkan_writer_init(&writer);
		video_encode_struct(&writer, (const VkBaseInStructure *)&source.record);
		CHECK(word_at(&writer, 5) == 1U << bit);
		vulkan_writer_finish(&writer);
		error = write_and_read(&source, &picture);
		CHECK(error == 0);
		if (bit == 5)
			CHECK(picture.flags == (has | DRV_GPU_VP9_HAS_SEGMENTS | (1U << bit)));
		else
			CHECK(picture.flags == (has | (1U << bit)));
	}

	/* The color configuration's one, which the drivers do not use. */
	source_clear(&source);
	source.color.flags.color_range = 1;
	vulkan_writer_init(&writer);
	video_encode_struct(&writer, (const VkBaseInStructure *)&source.record);
	CHECK(word_at(&writer, 21) == 1U);
	CHECK(word_at(&writer, 22) == 0U);
	vulkan_writer_finish(&writer);

	/* The loop filter's two. */
	for (bit = 0; bit < 2; bit++) {
		source_clear(&source);
		source.filter.flags.loop_filter_delta_enabled = bit == 0;
		source.filter.flags.loop_filter_delta_update = bit == 1;
		vulkan_writer_init(&writer);
		video_encode_struct(&writer, (const VkBaseInStructure *)&source.record);
		CHECK(word_at(&writer, 28) == 1U << bit);
		vulkan_writer_finish(&writer);
		error = write_and_read(&source, &picture);
		CHECK(error == 0);
		CHECK(picture.flags == (has | filter_bit[bit]));
	}

	/* The segmentation's four, on a picture that uses segmentation. */
	for (bit = 0; bit < 4; bit++) {
		source_clear(&source);
		source.std.flags.segmentation_enabled = 1;
		source.segmentation.flags.segmentation_update_map = bit == 0;
		source.segmentation.flags.segmentation_temporal_update = bit == 1;
		source.segmentation.flags.segmentation_update_data = bit == 2;
		source.segmentation.flags.segmentation_abs_or_delta_update = bit == 3;
		vulkan_writer_init(&writer);
		video_encode_struct(&writer, (const VkBaseInStructure *)&source.record);
		CHECK(word_at(&writer, 41) == 1U << bit);
		vulkan_writer_finish(&writer);
		error = write_and_read(&source, &picture);
		CHECK(error == 0);
		CHECK(picture.flags == (has | DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_HAS_SEGMENTS | segment_bit[bit]));
	}
}

/* A decode carries its chained VP9 picture record, and a profile its VP9 profile. */
static void
test_chains(void)
{
	static struct source source;
	VkVideoDecodeInfoKHR decode;
	VkVideoDecodeVP9ProfileInfoKHR vp9;
	VkVideoProfileInfoKHR profile;
	struct vulkan_writer writer;
	struct expected expected;

	source_full(&source);
	memset(&decode, 0, sizeof(decode));
	decode.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_INFO_KHR;
	decode.pNext = &source.record;
	decode.dstPictureResource.sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR;
	vulkan_writer_init(&writer);
	video_encode_struct(&writer, (const VkBaseInStructure *)&decode);
	CHECK(writer.error == VK_SUCCESS);
	CHECK(word_at(&writer, 0) == (uint32_t)VK_STRUCTURE_TYPE_VIDEO_DECODE_INFO_KHR);
	CHECK(word_at(&writer, 1) == 1U && word_at(&writer, 2) == 0U);
	CHECK(word_at(&writer, 3) == 1000514002U);
	CHECK(word_at(&writer, 4) == 0U && word_at(&writer, 5) == 0U);
	CHECK(word_at(&writer, 6) == 1U && word_at(&writer, 7) == 0U);
	vulkan_writer_finish(&writer);

	memset(&vp9, 0, sizeof(vp9));
	vp9.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR;
	vp9.stdProfile = STD_VIDEO_VP9_PROFILE_0;
	memset(&profile, 0, sizeof(profile));
	profile.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
	profile.pNext = &vp9;
	profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR;
	profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
	profile.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
	profile.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
	expected.count = 0;
	push(&expected, (uint32_t)VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR);
	push_presence(&expected, 1);
	push(&expected, 1000514003U);
	push_presence(&expected, 0);
	push(&expected, 0);				/* stdProfile 0 */
	push(&expected, 8);				/* the VP9 decode bit */
	push(&expected, 2);				/* 4:2:0 */
	push(&expected, 1);				/* 8-bit luma */
	push(&expected, 1);				/* 8-bit chroma */
	vulkan_writer_init(&writer);
	video_encode_struct(&writer, (const VkBaseInStructure *)&profile);
	CHECK(same_words(&writer, &expected));
	vulkan_writer_finish(&writer);
}

/* The capability query asks for the VP9 record, and its reply fills it. */
static void
test_capabilities(void)
{
	VkVideoCapabilitiesKHR capabilities;
	VkVideoDecodeCapabilitiesKHR decode;
	VkVideoDecodeVP9CapabilitiesKHR vp9;
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	struct expected expected;
	uint32_t reply[8];

	memset(&capabilities, 0, sizeof(capabilities));
	memset(&decode, 0, sizeof(decode));
	memset(&vp9, 0, sizeof(vp9));
	capabilities.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR;
	capabilities.pNext = &decode;
	decode.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR;
	decode.pNext = &vp9;
	vp9.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_CAPABILITIES_KHR;
	expected.count = 0;
	push(&expected, (uint32_t)VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR);
	push_presence(&expected, 1);
	push(&expected, (uint32_t)VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR);
	push_presence(&expected, 1);
	push(&expected, 1000514001U);
	push_presence(&expected, 0);
	vulkan_writer_init(&writer);
	video_encode_output_request(&writer, (VkBaseOutStructure *)&capabilities);
	CHECK(same_words(&writer, &expected));
	vulkan_writer_finish(&writer);

	/* The reply of the decode record with the VP9 record chained: the chain first, then each record's fields. */
	reply[0] = (uint32_t)VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR;
	reply[1] = 1;					/* a chained record */
	reply[2] = 0;
	reply[3] = 1000514001U;				/* the VP9 record */
	reply[4] = 0;					/* no further chain */
	reply[5] = 0;
	reply[6] = 12;					/* level 6.1 */
	reply[7] = 1;					/* the decode record's flags */
	vulkan_reader_init(&reader, (uint8_t *)reply, sizeof(reply));
	video_decode_output(&reader, (VkBaseOutStructure *)&decode);
	CHECK(reader.error == VK_SUCCESS);
	CHECK(vp9.maxLevel == STD_VIDEO_VP9_LEVEL_6_1);
	CHECK(decode.flags == 1U);
	CHECK(reader.cursor == sizeof(reply));
}

/* A VP9 profile is taken for profile 0, 8-bit 4:2:0, on a device that decodes VP9. */
static void
test_profile(void)
{
	static struct VkPhysicalDevice_T physical;
	VkVideoDecodeVP9ProfileInfoKHR vp9;
	VkVideoProfileInfoKHR profile;

	physical.supported_extensions = VULKAN_DEVICE_VIDEO_DECODE_VP9;
	memset(&vp9, 0, sizeof(vp9));
	vp9.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR;
	vp9.stdProfile = STD_VIDEO_VP9_PROFILE_0;
	memset(&profile, 0, sizeof(profile));
	profile.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
	profile.pNext = &vp9;
	profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR;
	profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
	profile.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
	profile.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
	CHECK(video_profile_check(&physical, &profile) == VK_SUCCESS);

	vp9.stdProfile = STD_VIDEO_VP9_PROFILE_2;
	CHECK(video_profile_check(&physical, &profile) == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR);
	vp9.stdProfile = STD_VIDEO_VP9_PROFILE_0;

	profile.pNext = NULL;
	CHECK(video_profile_check(&physical, &profile) == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR);
	profile.pNext = &vp9;

	profile.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR;
	CHECK(video_profile_check(&physical, &profile) == VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR);
	profile.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;

	profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_422_BIT_KHR;
	CHECK(video_profile_check(&physical, &profile) == VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR);
	profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;

	physical.supported_extensions = VULKAN_DEVICE_VIDEO_DECODE_H264 | VULKAN_DEVICE_VIDEO_DECODE_H265;
	CHECK(video_profile_check(&physical, &profile) == VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR);
}

int
main(void)
{
	test_full();
	test_absent();
	test_flags();
	test_chains();
	test_capabilities();
	test_profile();

	printf("vulkan-video-vp9-host-test: %u checks, %u failures: %s\n", check_count, failure_count,
	       failure_count == 0 ? "PASS" : "FAIL");
	return failure_count == 0 ? 0 : 1;
}
