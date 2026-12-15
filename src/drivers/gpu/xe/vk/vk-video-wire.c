/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The wire readers of the executor's video decode and encode (see vk-video-wire.h):
 * the chain of records a structure carries, the profile, picture resource
 * and reference slot structures, the H.264 and H.265 parameter set add
 * records, and the parameters object the sets move into.
 *
 * libvulkan frames every value little endian (userland/desktop/libvulkan
 * video.c and wire.c) and the wire codec (vk-codec.h) reads it, latching
 * the first failure in the reader.  A count the stream names is checked
 * against the bytes left before a loop trusts it, and every chain a
 * nested record carries is read at one link deeper than its parent, so a
 * stream cannot make the readers recurse without end.
 */

#include "vk-video-wire.h"
#include "../../i915/vk/vk-codec.h"
#include "vk-internal.h"

#include <kern/kcrt.h>
#include <kern/kmem.h>
#include <libc/vulkan/vulkan_core.h>
#include <uapi/errno.h>

#include <stddef.h>
#include <stdint.h>

/*
 * The most sets one add record may carry: the number of keys there are, so
 * a record with more sets than that repeats a key and is refused.  The
 * H.264 sequence sets are held in an array of that many.
 */
#define XE_VIDEO_ADD_MAX_PPS		(XE_VIDEO_SPS_IDS * XE_VIDEO_PPS_IDS)
#define XE_VIDEO_ADD_MAX_H265_SPS	(XE_VIDEO_H265_VPS_IDS * XE_VIDEO_H265_SPS_IDS)
#define XE_VIDEO_ADD_MAX_H265_PPS	(XE_VIDEO_H265_VPS_IDS * XE_VIDEO_H265_SPS_IDS * XE_VIDEO_H265_PPS_IDS)

/* How many bits one word of a key set holds. */
#define XE_VIDEO_KEY_WORD_BITS		32U

/* The words of the key sets the take functions fill: one bit for each H.264 picture key, H.265 sequence key and H.265 picture key. */
#define XE_VIDEO_KEY_WORDS_PPS		(XE_VIDEO_ADD_MAX_PPS / XE_VIDEO_KEY_WORD_BITS)
#define XE_VIDEO_KEY_WORDS_H265_SPS	(XE_VIDEO_ADD_MAX_H265_SPS / XE_VIDEO_KEY_WORD_BITS)
#define XE_VIDEO_KEY_WORDS_H265_PPS	(XE_VIDEO_ADD_MAX_H265_PPS / XE_VIDEO_KEY_WORD_BITS)

/* The largest H.264 sequence parameter set offset list the wire carries. */
#define XE_VIDEO_MAX_OFFSETS		255U

/* Forward declarations of the static functions. */
static void xe_video_read_fields(struct i915_wire_reader *reader, uint32_t type, struct xe_video_chain *chain, uint32_t depth);
static void xe_video_read_nested(struct i915_wire_reader *reader, uint32_t depth);
static int32_t xe_video_read_profile_record(struct i915_wire_reader *reader, struct xe_video_chain *chain, uint32_t depth, uint32_t *profile_idc, uint32_t *codec);
static void xe_video_read_slice_offsets(struct i915_wire_reader *reader, struct xe_video_chain *chain);
static void xe_video_skip_bytes(struct i915_wire_reader *reader, uint64_t bytes);
static void xe_video_skip_words(struct i915_wire_reader *reader, uint32_t words);
static void xe_video_skip_items(struct i915_wire_reader *reader, uint64_t count, uint64_t bytes_each);
static void xe_video_read_encode_create(struct i915_wire_reader *reader, struct xe_video_chain *chain, uint32_t depth);
static void xe_video_read_encode_session(struct i915_wire_reader *reader, struct xe_video_chain *chain);
static void xe_video_read_encode_quality(struct i915_wire_reader *reader, struct xe_video_chain *chain);
static void xe_video_read_encode_get(struct i915_wire_reader *reader, struct xe_video_chain *chain);
static void xe_video_read_encode_rate_control(struct i915_wire_reader *reader, struct xe_video_chain *chain, uint32_t depth);
static void xe_video_read_encode_slot(struct i915_wire_reader *reader, struct xe_video_chain *chain);
static void xe_video_read_encode_picture(struct i915_wire_reader *reader, struct xe_video_chain *chain, uint32_t depth);
static void xe_video_read_encode_slices(struct i915_wire_reader *reader, struct xe_video_encode_picture *picture, uint32_t depth);
static void xe_video_read_encode_slice(struct i915_wire_reader *reader, struct xe_video_encode_slice *slice, uint32_t depth);
static void xe_video_read_encode_lists(struct i915_wire_reader *reader, struct xe_video_encode_picture *picture);
static uint32_t xe_video_read_encode_operations(struct i915_wire_reader *reader, uint64_t bytes_each);
static int xe_video_count_fits(struct i915_wire_reader *reader, uint64_t count);
static void xe_video_read_sps(struct i915_wire_reader *reader, struct xe_video_sps *sps);
static void xe_video_read_pps(struct i915_wire_reader *reader, struct xe_video_pps *pps);
static int xe_video_key_test(const uint32_t *keys, uint32_t index);
static void xe_video_key_set(uint32_t *keys, uint32_t index);
static uint32_t xe_video_key_count(const uint32_t *keys, uint32_t words);
static int xe_video_h264_take(struct xe_video_parameters *parameters, struct xe_video_chain *chain, int replace);
static int xe_video_h265_take(struct xe_video_parameters *parameters, struct xe_video_chain *chain, int replace);
static struct xe_video_pps *xe_video_reverse_pps(struct xe_video_pps *list);
static struct xe_video_h265_sps_node *xe_video_reverse_h265_sps(struct xe_video_h265_sps_node *list);
static struct xe_video_h265_pps_node *xe_video_reverse_h265_pps(struct xe_video_h265_pps_node *list);
static int xe_video_copy_h264(struct xe_video_parameters *destination, const struct xe_video_parameters *source);
static int xe_video_copy_h265(struct xe_video_parameters *destination, const struct xe_video_parameters *source);

/*
 * Reads a chain: an absent link ends it; a present one carries a structure
 * whose own chain comes before its fields.
 */
void
drv_xe_video_read_chain(
	struct i915_wire_reader *reader,
	struct xe_video_chain *chain,
	uint32_t depth)
{
	uint64_t present;
	uint32_t type;

	/* An absent link ends the chain. */
	present = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || present == 0U)
		return;

	/* Refuses a chain deeper than any the library writes. */
	if (depth >= XE_VIDEO_MAX_CHAIN) {
		reader->error = 1;
		return;
	}

	/* The linked structure: its type, its own chain, then its fields. */
	type = drv_i915_wire_read_u32(reader);
	drv_xe_video_read_chain(reader, chain, depth + 1U);
	xe_video_read_fields(reader, type, chain, depth);
}

/*
 * Reads a profile structure: its type, its chain and its four fields.
 * Returns 0 for a decode profile the executor takes, or the standard
 * reason another is refused.
 */
int32_t
drv_xe_video_read_profile(
	struct i915_wire_reader *reader,
	uint32_t *profile_idc,
	uint32_t *codec)
{
	struct xe_video_chain chain;
	int32_t result;

	/* Reads the profile at the top of a stream. */
	kern_memset(&chain, 0, sizeof(chain));
	result = xe_video_read_profile_record(reader, &chain, 0U, profile_idc, codec);

	/* Succeeded: reports the profile's result. */
	return result;
}

/*
 * Decides whether a profile is one the executor takes (an H.264 or H.265
 * decode profile or an H.264 encode profile), or why not, in the
 * standard's order.
 */
int32_t
drv_xe_video_profile_result(
	uint32_t operation,
	uint32_t chroma,
	uint32_t luma,
	uint32_t chroma_depth,
	const struct xe_video_chain *chain)
{
	/* H.264 and H.265 decode and H.264 encode are the operations. */
	if (operation != XE_VIDEO_OP_DECODE_H264 &&
	    operation != XE_VIDEO_OP_DECODE_H265 &&
	    operation != XE_VIDEO_OP_ENCODE_H264)
		return XE_VIDEO_ERROR_OPERATION;

	/* 8-bit 4:2:0 is the one format. */
	if (chroma != XE_VIDEO_CHROMA_420 || luma != XE_VIDEO_DEPTH_8 || chroma_depth != XE_VIDEO_DEPTH_8)
		return XE_VIDEO_ERROR_FORMAT;

	/* The H.265 record must be there and name Main. */
	if (operation == XE_VIDEO_OP_DECODE_H265) {
		if (!chain->has_h265_profile || chain->profile_idc != XE_VIDEO_H265_PROFILE_MAIN)
			return XE_VIDEO_ERROR_CODEC;
		return 0;
	}

	/* The H.264 encode record must be there and name Baseline, Main or High. */
	if (operation == XE_VIDEO_OP_ENCODE_H264) {
		if (!chain->has_h264_encode_profile)
			return XE_VIDEO_ERROR_CODEC;
		if (chain->profile_idc != XE_VIDEO_PROFILE_BASELINE &&
		    chain->profile_idc != XE_VIDEO_PROFILE_MAIN &&
		    chain->profile_idc != XE_VIDEO_PROFILE_HIGH)
			return XE_VIDEO_ERROR_CODEC;
		return 0;
	}

	/* The H.264 record must be there and progressive. */
	if (!chain->has_h264_profile)
		return XE_VIDEO_ERROR_CODEC;
	if (chain->picture_layout != XE_VIDEO_LAYOUT_PROGRESSIVE)
		return XE_VIDEO_ERROR_LAYOUT;

	/* Baseline, Main and High. */
	if (chain->profile_idc != XE_VIDEO_PROFILE_BASELINE &&
	    chain->profile_idc != XE_VIDEO_PROFILE_MAIN &&
	    chain->profile_idc != XE_VIDEO_PROFILE_HIGH)
		return XE_VIDEO_ERROR_CODEC;

	/* Succeeded: the profile is supported. */
	return 0;
}

/* Reads a picture resource structure: [type][chain 0][x][y][width][height][layer][view]. */
void
drv_xe_video_read_resource(
	struct i915_wire_reader *reader,
	struct xe_video_resource *resource)
{
	struct xe_video_chain chain;
	uint32_t type;

	/* The type and the chain, whose records a resource does not use. */
	kern_memset(&chain, 0, sizeof(chain));
	type = drv_i915_wire_read_u32(reader);
	if (type != XE_VIDEO_TYPE_PICTURE_RESOURCE)
		reader->error = 1;
	drv_xe_video_read_chain(reader, &chain, 0U);
	drv_xe_video_chain_free(&chain);

	/* The coded area, the layer and the view. */
	resource->x = (int32_t)drv_i915_wire_read_u32(reader);
	resource->y = (int32_t)drv_i915_wire_read_u32(reader);
	resource->width = drv_i915_wire_read_u32(reader);
	resource->height = drv_i915_wire_read_u32(reader);
	resource->layer = drv_i915_wire_read_u32(reader);
	resource->view = drv_i915_wire_read_u64(reader);
}

/* Reads a reference slot structure: [type][chain: DPB slot][index][present]{resource}. */
void
drv_xe_video_read_slot(
	struct i915_wire_reader *reader,
	struct xe_video_slot_info *slot)
{
	struct xe_video_chain chain;
	uint64_t present;
	uint32_t type;

	/* The type and the chain, which may carry the codec's reference information. */
	kern_memset(&chain, 0, sizeof(chain));
	kern_memset(slot, 0, sizeof(*slot));
	type = drv_i915_wire_read_u32(reader);
	if (type != XE_VIDEO_TYPE_REFERENCE_SLOT)
		reader->error = 1;
	drv_xe_video_read_chain(reader, &chain, 0U);
	drv_xe_video_chain_free(&chain);
	slot->has_reference = chain.has_reference;
	slot->reference_flags = chain.reference_flags;
	slot->frame_num = chain.frame_num;
	slot->poc[0] = chain.poc[0];
	slot->poc[1] = chain.poc[1];

	/* The slot index and the picture, whose absence deactivates the slot in a begin. */
	slot->index = (int32_t)drv_i915_wire_read_u32(reader);
	present = drv_i915_wire_read_u64(reader);
	if (present != 0U) {
		slot->has_picture = 1;
		drv_xe_video_read_resource(reader, &slot->picture);
	}
}

/* Reads an array of slots into a record, marking one that carried more than it holds. */
void
drv_xe_video_record_slots(
	struct i915_wire_reader *reader,
	struct xe_video_slot_info *slots,
	uint32_t limit,
	uint32_t *count,
	int *oversize)
{
	struct xe_video_slot_info dropped;
	uint64_t total;
	uint64_t item;

	/* [count][array]: a count past the bytes left is malformed. */
	(void)drv_i915_wire_read_u32(reader);
	total = drv_i915_wire_read_u64(reader);
	*count = 0U;
	if (xe_video_count_fits(reader, total) != 0)
		return;

	/* Reads every slot; those past the room are read and dropped, and refuse the submission. */
	for (item = 0U;
	     item < total && reader->error == 0;
	     item++) {
		if (item < limit) {
			drv_xe_video_read_slot(reader, &slots[item]);
			*count = (uint32_t)item + 1U;
		} else {
			drv_xe_video_read_slot(reader, &dropped);
			*oversize = 1;
		}
	}
}

/*
 * Reads an H.264 add record's fields: [count][array]{SPS}[count][array]{PPS}.
 * Each set is a new allocation kept on the chain; a set the executor cannot
 * keep marks add_error.
 */
void
drv_xe_video_read_add(
	struct i915_wire_reader *reader,
	struct xe_video_chain *chain)
{
	struct xe_video_sps *sps;
	struct xe_video_pps *pps;
	struct xe_video_sps *scratch_sps;
	struct xe_video_pps *scratch_pps;
	uint64_t count;
	uint64_t item;

	/* The sets a record cannot keep are read into scratch, made once and freed at the end. */
	chain->has_add = 1;
	scratch_sps = NULL;
	scratch_pps = NULL;

	/* The sequence parameter sets. */
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);

	/* A count past the bytes left is malformed. */
	xe_video_count_fits(reader, count);
	for (item = 0U;
	     item < count && reader->error == 0;
	     item++) {
		/* A set past the number of ids is read into scratch and refused. */
		sps = NULL;
		if (chain->new_sps_count < XE_VIDEO_SPS_IDS) {
			sps = kern_calloc(1U, sizeof(*sps));
			if (sps == NULL)
				chain->add_error = ENOMEM;
		} else {
			chain->add_error = ENOSPC;
		}
		if (sps == NULL) {
			if (scratch_sps == NULL)
				scratch_sps = kern_calloc(1U, sizeof(*scratch_sps));
			if (scratch_sps == NULL) {
				reader->error = 1;
				chain->add_error = ENOMEM;
				break;
			}
			sps = scratch_sps;
		}

		/* Reads the set's fields. */
		xe_video_read_sps(reader, sps);

		/* Keeps the set on the chain; an id outside H.264 marks the add malformed. */
		if (sps->id >= XE_VIDEO_SPS_IDS)
			chain->add_error = EINVAL;
		if (sps != scratch_sps) {
			chain->new_sps[chain->new_sps_count] = sps;
			chain->new_sps_count++;
		}
	}

	/* The picture parameter sets. */
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);

	/* A count past the bytes left is malformed. */
	xe_video_count_fits(reader, count);
	for (item = 0U;
	     item < count && reader->error == 0;
	     item++) {
		/* A set past the number of keys, or one that cannot be allocated, is read into scratch and refused. */
		pps = NULL;
		if (chain->new_pps_count < XE_VIDEO_ADD_MAX_PPS) {
			pps = kern_calloc(1U, sizeof(*pps));
			if (pps == NULL)
				chain->add_error = ENOMEM;
		} else {
			chain->add_error = ENOSPC;
		}
		if (pps == NULL) {
			if (scratch_pps == NULL)
				scratch_pps = kern_calloc(1U, sizeof(*scratch_pps));
			if (scratch_pps == NULL) {
				reader->error = 1;
				chain->add_error = ENOMEM;
				break;
			}
			pps = scratch_pps;
		}

		/* Reads the set's fields. */
		xe_video_read_pps(reader, pps);

		/* Keeps the set on the chain; ids outside H.264 mark the add malformed. */
		if (pps->sps_id >= XE_VIDEO_SPS_IDS || pps->pps_id >= XE_VIDEO_PPS_IDS)
			chain->add_error = EINVAL;
		if (pps != scratch_pps) {
			pps->next = chain->new_pps;
			chain->new_pps = pps;
			chain->new_pps_count++;
		}
	}

	/* The scratch sets go. */
	kern_free(scratch_sps);
	kern_free(scratch_pps);
}

/*
 * Reads an H.265 add record's fields: [count][array]{VPS}[count][array]
 * {SPS}[count][array]{PPS}.  The video sets are kept as their ids, the
 * others as new allocations on the chain; a set the executor cannot keep
 * marks add_error.
 */
void
drv_xe_video_read_h265_add(
	struct i915_wire_reader *reader,
	struct xe_video_chain *chain)
{
	struct xe_video_h265_sps_node *sps;
	struct xe_video_h265_pps_node *pps;
	struct xe_video_h265_sps_node *scratch_sps;
	struct xe_video_h265_pps_node *scratch_pps;
	uint64_t count;
	uint64_t item;
	uint32_t id;

	/* The sets a record cannot keep are read into scratch, made once and freed at the end. */
	chain->has_add = 1;
	scratch_sps = NULL;
	scratch_pps = NULL;

	/* The video parameter sets: only their ids are kept. */
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);

	/* A count past the bytes left is malformed. */
	xe_video_count_fits(reader, count);
	for (item = 0U;
	     item < count && reader->error == 0;
	     item++) {
		id = drv_xe_video_h265_read_vps(reader);
		if (reader->error != 0)
			break;
		if (id >= XE_VIDEO_H265_VPS_IDS) {
			chain->add_error = EINVAL;
			continue;
		}
		chain->new_vps |= 1U << id;
	}

	/* The sequence parameter sets. */
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);

	/* A count past the bytes left is malformed. */
	xe_video_count_fits(reader, count);
	for (item = 0U;
	     item < count && reader->error == 0;
	     item++) {
		/* A set past the number of keys, or one that cannot be allocated, is read into scratch and refused. */
		sps = NULL;
		if (chain->new_h265_sps_count < XE_VIDEO_ADD_MAX_H265_SPS) {
			sps = kern_calloc(1U, sizeof(*sps));
			if (sps == NULL)
				chain->add_error = ENOMEM;
		} else {
			chain->add_error = ENOSPC;
		}
		if (sps == NULL) {
			if (scratch_sps == NULL)
				scratch_sps = kern_calloc(1U, sizeof(*scratch_sps));
			if (scratch_sps == NULL) {
				reader->error = 1;
				chain->add_error = ENOMEM;
				break;
			}
			sps = scratch_sps;
		}

		/* Reads the set. */
		drv_xe_video_h265_read_sps(reader, &sps->sps);

		/* Keeps the set on the chain; ids outside H.265 mark the add malformed. */
		if (sps->sps.vps_id >= XE_VIDEO_H265_VPS_IDS || sps->sps.id >= XE_VIDEO_H265_SPS_IDS)
			chain->add_error = EINVAL;
		if (sps != scratch_sps) {
			sps->next = chain->new_h265_sps;
			chain->new_h265_sps = sps;
			chain->new_h265_sps_count++;
		}
	}

	/* The picture parameter sets. */
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);

	/* A count past the bytes left is malformed. */
	xe_video_count_fits(reader, count);
	for (item = 0U;
	     item < count && reader->error == 0;
	     item++) {
		/* A set past the number of keys, or one that cannot be allocated, is read into scratch and refused. */
		pps = NULL;
		if (chain->new_h265_pps_count < XE_VIDEO_ADD_MAX_H265_PPS) {
			pps = kern_calloc(1U, sizeof(*pps));
			if (pps == NULL)
				chain->add_error = ENOMEM;
		} else {
			chain->add_error = ENOSPC;
		}
		if (pps == NULL) {
			if (scratch_pps == NULL)
				scratch_pps = kern_calloc(1U, sizeof(*scratch_pps));
			if (scratch_pps == NULL) {
				reader->error = 1;
				chain->add_error = ENOMEM;
				break;
			}
			pps = scratch_pps;
		}

		/* Reads the set. */
		drv_xe_video_h265_read_pps(reader, &pps->pps);

		/* Keeps the set on the chain; ids outside H.265 mark the add malformed. */
		if (pps->pps.vps_id >= XE_VIDEO_H265_VPS_IDS ||
		    pps->pps.sps_id >= XE_VIDEO_H265_SPS_IDS ||
		    pps->pps.id >= XE_VIDEO_H265_PPS_IDS)
			chain->add_error = EINVAL;
		if (pps != scratch_pps) {
			pps->next = chain->new_h265_pps;
			chain->new_h265_pps = pps;
			chain->new_h265_pps_count++;
		}
	}

	/* The scratch sets go. */
	kern_free(scratch_sps);
	kern_free(scratch_pps);
}

/* Reads H.264 scaling lists: [present mask][default mask][96]{4x4}[384]{8x8}. */
void
drv_xe_video_read_scaling(
	struct i915_wire_reader *reader,
	struct xe_video_scaling *scaling)
{
	uint64_t count;

	/* The two masks. */
	scaling->present_mask = drv_i915_wire_read_u32(reader);
	scaling->default_mask = drv_i915_wire_read_u32(reader);

	/* The 4x4 lists, list after list. */
	count = drv_i915_wire_read_u64(reader);
	if (count != sizeof(scaling->list4))
		reader->error = 1;
	i915_vkc_read_bytes(reader, scaling->list4, sizeof(scaling->list4));

	/* The 8x8 lists, list after list. */
	count = drv_i915_wire_read_u64(reader);
	if (count != sizeof(scaling->list8))
		reader->error = 1;
	i915_vkc_read_bytes(reader, scaling->list8, sizeof(scaling->list8));
}

/* Reads an extension name and version: [256][name bytes][version]. */
void
drv_xe_video_read_extension(
	struct i915_wire_reader *reader,
	char *name,
	uint32_t *version)
{
	uint64_t count;

	/* The name, whose array is always the full extent. */
	kern_memset(name, 0, VK_MAX_EXTENSION_NAME_SIZE);
	count = drv_i915_wire_read_u64(reader);
	if (count != VK_MAX_EXTENSION_NAME_SIZE)
		reader->error = 1;
	i915_vkc_read_bytes(reader, name, VK_MAX_EXTENSION_NAME_SIZE);
	name[VK_MAX_EXTENSION_NAME_SIZE - 1U] = '\0';

	/* The version. */
	*version = drv_i915_wire_read_u32(reader);
}

/* Frees the parameter sets a chain read and nobody took. */
void
drv_xe_video_chain_free(
	struct xe_video_chain *chain)
{
	struct xe_video_h265_sps_node *h265_sps;
	struct xe_video_h265_pps_node *h265_pps;
	struct xe_video_pps *pps;
	uint32_t index;

	/* The H.264 sequence sets. */
	for (index = 0U;
	     index < chain->new_sps_count;
	     index++) {
		kern_free(chain->new_sps[index]);
		chain->new_sps[index] = NULL;
	}
	chain->new_sps_count = 0U;

	/* The H.264 picture sets. */
	while (chain->new_pps != NULL) {
		pps = chain->new_pps;
		chain->new_pps = pps->next;
		kern_free(pps);
	}
	chain->new_pps_count = 0U;

	/* The H.265 sequence sets. */
	while (chain->new_h265_sps != NULL) {
		h265_sps = chain->new_h265_sps;
		chain->new_h265_sps = h265_sps->next;
		kern_free(h265_sps);
	}
	chain->new_h265_sps_count = 0U;

	/* The H.265 picture sets, and the video sets' ids. */
	while (chain->new_h265_pps != NULL) {
		h265_pps = chain->new_h265_pps;
		chain->new_h265_pps = h265_pps->next;
		kern_free(h265_pps);
	}
	chain->new_h265_pps_count = 0U;
	chain->new_vps = 0U;
}

/* Moves the sets a chain read into a parameters object, by the object's codec. */
int
drv_xe_video_parameters_take(
	struct xe_video_parameters *parameters,
	struct xe_video_chain *chain,
	int replace)
{
	int error;

	/* A malformed add takes nothing. */
	if (chain->add_error != 0)
		return chain->add_error;

	/* Moves the sets of the object's codec; an H.264 encode object holds H.264 sets as a decode one does. */
	if (parameters->codec == XE_VIDEO_CODEC_H265)
		error = xe_video_h265_take(parameters, chain, replace);
	else
		error = xe_video_h264_take(parameters, chain, replace);
	if (error != 0)
		return error;

	/* Succeeded: the object holds the sets. */
	return 0;
}

/* Copies every set of a template into a new parameters object. */
int
drv_xe_video_parameters_copy(
	struct xe_video_parameters *destination,
	const struct xe_video_parameters *source)
{
	int error;

	/* The H.264 sets. */
	error = xe_video_copy_h264(destination, source);
	if (error != 0)
		return error;

	/* The H.265 sets. */
	error = xe_video_copy_h265(destination, source);
	if (error != 0)
		return error;

	/* Succeeded: the new object holds the template's sets. */
	return 0;
}

/* Frees a parameters object and every set it holds. */
void
drv_xe_video_parameters_free(
	struct xe_video_parameters *parameters)
{
	struct xe_video_h265_sps_node *h265_sps;
	struct xe_video_h265_pps_node *h265_pps;
	struct xe_video_pps *pps;
	uint32_t index;

	/* Nothing to free for no object. */
	if (parameters == NULL)
		return;

	/* The H.264 sequence sets. */
	for (index = 0U;
	     index < XE_VIDEO_SPS_IDS;
	     index++) {
		kern_free(parameters->sps[index]);
		parameters->sps[index] = NULL;
	}

	/* The H.264 picture sets. */
	for (index = 0U;
	     index < XE_VIDEO_PPS_IDS;
	     index++) {
		while (parameters->pps[index] != NULL) {
			pps = parameters->pps[index];
			parameters->pps[index] = pps->next;
			kern_free(pps);
		}
	}

	/* The H.265 sets. */
	while (parameters->h265_sps != NULL) {
		h265_sps = parameters->h265_sps;
		parameters->h265_sps = h265_sps->next;
		kern_free(h265_sps);
	}
	while (parameters->h265_pps != NULL) {
		h265_pps = parameters->h265_pps;
		parameters->h265_pps = h265_pps->next;
		kern_free(h265_pps);
	}

	/* The object. */
	kern_free(parameters);
}

/* Finds the H.264 picture set of a key in a parameters object. */
const struct xe_video_pps *
drv_xe_video_find_pps(
	const struct xe_video_parameters *parameters,
	uint32_t sps_id,
	uint32_t pps_id)
{
	const struct xe_video_pps *pps;

	/* An id outside H.264 names nothing. */
	if (sps_id >= XE_VIDEO_SPS_IDS || pps_id >= XE_VIDEO_PPS_IDS)
		return NULL;

	/* The sets of the picture id, by their sequence id. */
	for (pps = parameters->pps[pps_id];
	     pps != NULL;
	     pps = pps->next) {
		if (pps->sps_id == sps_id)
			return pps;
	}

	/* No set has the key. */
	return NULL;
}

/* Finds the H.265 sequence set of a key in a parameters object. */
const struct xe_video_h265_sps *
drv_xe_video_h265_find_sps(
	const struct xe_video_parameters *parameters,
	uint32_t vps_id,
	uint32_t sps_id)
{
	const struct xe_video_h265_sps_node *node;

	/* The list, for the key. */
	for (node = parameters->h265_sps;
	     node != NULL;
	     node = node->next) {
		if (node->sps.vps_id == vps_id && node->sps.id == sps_id)
			return &node->sps;
	}

	/* No set has the key. */
	return NULL;
}

/* Finds the H.265 picture set of a key in a parameters object. */
const struct xe_video_h265_pps *
drv_xe_video_h265_find_pps(
	const struct xe_video_parameters *parameters,
	uint32_t vps_id,
	uint32_t sps_id,
	uint32_t pps_id)
{
	const struct xe_video_h265_pps_node *node;

	/* The list, for the key. */
	for (node = parameters->h265_pps;
	     node != NULL;
	     node = node->next) {
		if (node->pps.vps_id == vps_id && node->pps.sps_id == sps_id && node->pps.id == pps_id)
			return &node->pps;
	}

	/* No set has the key. */
	return NULL;
}

/* Reads the fields of one chained structure into the chain's record. */
static void
xe_video_read_fields(
	struct i915_wire_reader *reader,
	uint32_t type,
	struct xe_video_chain *chain,
	uint32_t depth)
{
	struct xe_video_chain *profile_chain;
	uint64_t present;
	uint64_t count;
	uint64_t item;
	uint32_t value;
	uint32_t codec;
	int32_t result;

	/* Reads each chained type the library writes; any other fails the stream. */
	switch (type) {
	case XE_VIDEO_TYPE_H265_PROFILE:
		/* The H.265 profile. */
		chain->has_h265_profile = 1;
		chain->profile_idc = drv_i915_wire_read_u32(reader);
		break;
	case XE_VIDEO_TYPE_H265_PARAMETERS_CREATE:
		/* The capacity of each kind of set, then the add record the create carries, if any. */
		chain->has_h265_create = 1;
		chain->max_vps = drv_i915_wire_read_u32(reader);
		chain->max_sps = drv_i915_wire_read_u32(reader);
		chain->max_pps = drv_i915_wire_read_u32(reader);
		present = drv_i915_wire_read_u64(reader);
		if (present != 0U) {
			/* The add record is a whole structure: its type, chain and fields. */
			value = drv_i915_wire_read_u32(reader);
			if (value != XE_VIDEO_TYPE_H265_PARAMETERS_ADD)
				reader->error = 1;
			xe_video_read_nested(reader, depth + 1U);
			drv_xe_video_read_h265_add(reader, chain);
		}
		break;
	case XE_VIDEO_TYPE_H265_PARAMETERS_ADD:
		/* The sets added. */
		drv_xe_video_read_h265_add(reader, chain);
		break;
	case XE_VIDEO_TYPE_H265_DPB_SLOT:
		/* [present]{flags, PicOrderCntVal}: the reference's H.265 information. */
		present = drv_i915_wire_read_u64(reader);
		if (present != 0U) {
			chain->has_reference = 1;
			chain->reference_flags = drv_i915_wire_read_u32(reader);
			chain->poc[0] = (int32_t)drv_i915_wire_read_u32(reader);
			chain->poc[1] = chain->poc[0];
		}
		break;
	case XE_VIDEO_TYPE_H265_PICTURE:
		/* [present]{picture}[slice segment count][array]{offset}: the segments past the record's room are read and dropped. */
		present = drv_i915_wire_read_u64(reader);
		if (present != 0U) {
			chain->has_h265_picture = 1;
			drv_xe_video_h265_read_picture(reader, &chain->h265_picture);
		}
		xe_video_read_slice_offsets(reader, chain);
		break;
	case XE_VIDEO_TYPE_H264_PROFILE:
		/* The H.264 profile and the picture layout. */
		chain->has_h264_profile = 1;
		chain->profile_idc = drv_i915_wire_read_u32(reader);
		chain->picture_layout = drv_i915_wire_read_u32(reader);
		break;
	case XE_VIDEO_TYPE_DECODE_USAGE:
		/* Usage hints, which the decoder does not use. */
		chain->has_usage = 1;
		chain->usage_hints = drv_i915_wire_read_u32(reader);
		break;
	case XE_VIDEO_TYPE_PROFILE_LIST:
		/* [count][array]{profile}: every profile must be one the executor takes; the first refusal is kept and the operations of the others are collected. */
		chain->has_profile_list = 1;
		(void)drv_i915_wire_read_u32(reader);
		count = drv_i915_wire_read_u64(reader);
		chain->profile_count = (uint32_t)count;
		chain->profiles_supported = 1;
		chain->profile_ops = 0U;
		for (item = 0U;
		     item < count && reader->error == 0;
		     item++) {
			/* One profile structure, whose chain starts one link below this one. */
			profile_chain = kern_calloc(1U, sizeof(*profile_chain));
			if (profile_chain == NULL) {
				reader->error = 1;
				break;
			}
			result = xe_video_read_profile_record(reader, profile_chain, depth + 1U, &value, &codec);
			kern_free(profile_chain);
			if (result != 0 && chain->profiles_supported) {
				chain->profiles_supported = 0;
				chain->profile_error = result;
			}
			if (result == 0) {
				if (codec == XE_VIDEO_CODEC_H265)
					chain->profile_ops |= XE_VIDEO_OP_DECODE_H265;
				else if (codec == XE_VIDEO_CODEC_H264_ENCODE)
					chain->profile_ops |= XE_VIDEO_OP_ENCODE_H264;
				else
					chain->profile_ops |= XE_VIDEO_OP_DECODE_H264;
			}
		}
		break;
	case XE_VIDEO_TYPE_H264_PARAMETERS_CREATE:
		/* The capacity, then the add record the create carries, if any. */
		chain->has_h264_create = 1;
		chain->max_sps = drv_i915_wire_read_u32(reader);
		chain->max_pps = drv_i915_wire_read_u32(reader);
		present = drv_i915_wire_read_u64(reader);
		if (present != 0U) {
			/* The add record is a whole structure: its type, chain and fields. */
			value = drv_i915_wire_read_u32(reader);
			if (value != XE_VIDEO_TYPE_H264_PARAMETERS_ADD)
				reader->error = 1;
			xe_video_read_nested(reader, depth + 1U);
			drv_xe_video_read_add(reader, chain);
		}
		break;
	case XE_VIDEO_TYPE_H264_PARAMETERS_ADD:
		/* The sets added. */
		drv_xe_video_read_add(reader, chain);
		break;
	case XE_VIDEO_TYPE_H264_DPB_SLOT:
		/* [present][flags][FrameNum][reserved][2][PicOrderCnt x2]. */
		present = drv_i915_wire_read_u64(reader);
		if (present != 0U) {
			chain->has_reference = 1;
			chain->reference_flags = drv_i915_wire_read_u32(reader);
			chain->frame_num = drv_i915_wire_read_u32(reader);
			(void)drv_i915_wire_read_u32(reader);
			count = drv_i915_wire_read_u64(reader);
			if (count != 2U)
				reader->error = 1;
			chain->poc[0] = (int32_t)drv_i915_wire_read_u32(reader);
			chain->poc[1] = (int32_t)drv_i915_wire_read_u32(reader);
		}
		break;
	case XE_VIDEO_TYPE_H264_PICTURE:
		/* [present]{picture}[slice count][array]{offset}: the slices past the record's room are read and dropped. */
		present = drv_i915_wire_read_u64(reader);
		if (present != 0U) {
			chain->has_picture = 1;
			chain->picture_flags = drv_i915_wire_read_u32(reader);
			chain->sps_id = drv_i915_wire_read_u32(reader);
			chain->pps_id = drv_i915_wire_read_u32(reader);
			(void)drv_i915_wire_read_u32(reader);
			(void)drv_i915_wire_read_u32(reader);
			chain->picture_frame_num = drv_i915_wire_read_u32(reader);
			chain->idr_pic_id = drv_i915_wire_read_u32(reader);
			count = drv_i915_wire_read_u64(reader);
			if (count != 2U)
				reader->error = 1;
			chain->picture_poc[0] = (int32_t)drv_i915_wire_read_u32(reader);
			chain->picture_poc[1] = (int32_t)drv_i915_wire_read_u32(reader);
		}
		xe_video_read_slice_offsets(reader, chain);
		break;
	case XE_VIDEO_TYPE_H264_ENCODE_PROFILE:
		/* The encode profile's idc. */
		chain->has_h264_encode_profile = 1;
		chain->profile_idc = drv_i915_wire_read_u32(reader);
		break;
	case XE_VIDEO_TYPE_ENCODE_USAGE:
		/* The usage hints, content hints and tuning mode. */
		chain->has_encode_usage = 1;
		chain->encode_usage_hints = drv_i915_wire_read_u32(reader);
		chain->encode_content_hints = drv_i915_wire_read_u32(reader);
		chain->encode_tuning_mode = drv_i915_wire_read_u32(reader);
		break;
	case XE_VIDEO_TYPE_H264_ENCODE_SESSION_CREATE:
		/* Whether a level bound is named, and the level. */
		xe_video_read_encode_session(reader, chain);
		break;
	case XE_VIDEO_TYPE_H264_ENCODE_PARAMETERS_CREATE:
		/* The capacity, then the add record the create carries, if any. */
		xe_video_read_encode_create(reader, chain, depth);
		break;
	case XE_VIDEO_TYPE_H264_ENCODE_PARAMETERS_ADD:
		/* The sets added, in the decode form. */
		drv_xe_video_read_add(reader, chain);
		break;
	case XE_VIDEO_TYPE_H264_ENCODE_PARAMETERS_GET:
		/* Which sets are written, and the ids of the ones asked for. */
		xe_video_read_encode_get(reader, chain);
		break;
	case XE_VIDEO_TYPE_ENCODE_QUALITY_LEVEL:
		/* The quality level. */
		xe_video_read_encode_quality(reader, chain);
		break;
	case XE_VIDEO_TYPE_ENCODE_RATE_CONTROL:
		/* The rate control mode, its layers and the buffer parameters. */
		xe_video_read_encode_rate_control(reader, chain, depth);
		break;
	case XE_VIDEO_TYPE_ENCODE_RATE_LAYER:
		/* One layer's bit rates and frame rate. */
		xe_video_skip_bytes(reader, 24U);
		break;
	case XE_VIDEO_TYPE_H264_ENCODE_RATE_CONTROL:
		/* The GOP and rate control flags. */
		xe_video_skip_words(reader, 5U);
		break;
	case XE_VIDEO_TYPE_H264_ENCODE_RATE_LAYER:
		/* One layer's quantizer and frame size bounds. */
		xe_video_skip_words(reader, 12U);
		break;
	case XE_VIDEO_TYPE_H264_ENCODE_GOP_REMAINING:
		/* The frames remaining in the GOP. */
		xe_video_skip_words(reader, 4U);
		break;
	case XE_VIDEO_TYPE_H264_ENCODE_DPB_SLOT:
		/* [present]{seven words}: the reference's encode information. */
		xe_video_read_encode_slot(reader, chain);
		break;
	case XE_VIDEO_TYPE_H264_ENCODE_PICTURE:
		/* The slice entries, the picture and the prefix NAL flag. */
		xe_video_read_encode_picture(reader, chain, depth);
		break;
	default:
		/* A structure the library does not write here. */
		reader->error = 1;
		break;
	}
}

/* Reads a chain nobody wants the records of, into a chain of its own, and drops it. */
static void
xe_video_read_nested(
	struct i915_wire_reader *reader,
	uint32_t depth)
{
	struct xe_video_chain *nested;

	/* A reader that has failed reads nothing more. */
	if (reader->error != 0)
		return;

	/* The chain is large, so it lives on the heap rather than on the stack of a nested read. */
	nested = kern_calloc(1U, sizeof(*nested));
	if (nested == NULL) {
		reader->error = 1;
		return;
	}

	/* Reads the chain and frees what it held. */
	drv_xe_video_read_chain(reader, nested, depth);
	drv_xe_video_chain_free(nested);
	kern_free(nested);
}

/*
 * Reads a profile structure's type, chain and four fields into `chain`.
 * `depth` is the link depth its chain starts at.
 */
static int32_t
xe_video_read_profile_record(
	struct i915_wire_reader *reader,
	struct xe_video_chain *chain,
	uint32_t depth,
	uint32_t *profile_idc,
	uint32_t *codec)
{
	uint32_t type;
	uint32_t operation;
	uint32_t chroma;
	uint32_t luma;
	uint32_t chroma_depth;
	int32_t result;

	/* The type, then the chain that carries the codec's profile. */
	type = drv_i915_wire_read_u32(reader);
	if (type != XE_VIDEO_TYPE_PROFILE)
		reader->error = 1;
	drv_xe_video_read_chain(reader, chain, depth);
	operation = drv_i915_wire_read_u32(reader);
	chroma = drv_i915_wire_read_u32(reader);
	luma = drv_i915_wire_read_u32(reader);
	chroma_depth = drv_i915_wire_read_u32(reader);
	drv_xe_video_chain_free(chain);

	/* Decides the profile. */
	result = drv_xe_video_profile_result(operation, chroma, luma, chroma_depth, chain);
	*profile_idc = chain->profile_idc;
	*codec = XE_VIDEO_CODEC_H264;
	if (operation == XE_VIDEO_OP_DECODE_H265)
		*codec = XE_VIDEO_CODEC_H265;
	else if (operation == XE_VIDEO_OP_ENCODE_H264)
		*codec = XE_VIDEO_CODEC_H264_ENCODE;

	/* Succeeded: reports the profile's result. */
	return result;
}

/* Reads the slice offsets of a picture record: [count][array]; those past the room are read and dropped. */
static void
xe_video_read_slice_offsets(
	struct i915_wire_reader *reader,
	struct xe_video_chain *chain)
{
	uint64_t count;
	uint64_t item;
	uint32_t value;

	/* The count, which the bytes left must be able to hold. */
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	chain->slice_count = (uint32_t)count;

	/* A count past the bytes left is malformed. */
	xe_video_count_fits(reader, count);

	/* Keeps the offsets that fit. */
	for (item = 0U;
	     item < count && reader->error == 0;
	     item++) {
		value = drv_i915_wire_read_u32(reader);
		if (item < XE_VIDEO_MAX_SLICES)
			chain->slices[item] = value;
	}
}

/* Skips bytes the stream has, or fails the stream. */
static void
xe_video_skip_bytes(
	struct i915_wire_reader *reader,
	uint64_t bytes)
{
	/* A failed reader keeps its cursor. */
	if (reader->error != 0)
		return;

	/* A run past the end is malformed. */
	if (reader->offset > reader->size || bytes > (uint64_t)(reader->size - reader->offset)) {
		reader->error = 1;
		return;
	}

	/* Moves the cursor past the run. */
	reader->offset += (size_t)bytes;
}

/* Skips 32-bit words the stream has, or fails the stream. */
static void
xe_video_skip_words(
	struct i915_wire_reader *reader,
	uint32_t words)
{
	/* Each word is four bytes. */
	xe_video_skip_bytes(reader, (uint64_t)words * 4U);
}

/* Skips `count` items of `bytes_each` bytes, or fails the stream when the count's bytes overflow or are not there. */
static void
xe_video_skip_items(
	struct i915_wire_reader *reader,
	uint64_t count,
	uint64_t bytes_each)
{
	/* A failed reader keeps its cursor. */
	if (reader->error != 0)
		return;

	/* A count whose bytes could not fit the stream is malformed, whatever the product would wrap to. */
	if (reader->offset > reader->size || count > (uint64_t)(reader->size - reader->offset) / bytes_each) {
		reader->error = 1;
		return;
	}

	/* Skips the items. */
	xe_video_skip_bytes(reader, count * bytes_each);
}

/* Reads an H.264 encode parameters create record: [max sequence sets][max picture sets][present]{add record}. */
static void
xe_video_read_encode_create(
	struct i915_wire_reader *reader,
	struct xe_video_chain *chain,
	uint32_t depth)
{
	uint64_t present;
	uint32_t type;

	/* The capacity of the sequence and picture sets. */
	chain->has_h264_encode_create = 1;
	chain->max_sps = drv_i915_wire_read_u32(reader);
	chain->max_pps = drv_i915_wire_read_u32(reader);

	/* The add record the create carries, if any: its type, chain and fields. */
	present = drv_i915_wire_read_u64(reader);
	if (present == 0U)
		return;
	type = drv_i915_wire_read_u32(reader);
	if (type != XE_VIDEO_TYPE_H264_ENCODE_PARAMETERS_ADD)
		reader->error = 1;
	xe_video_read_nested(reader, depth + 1U);
	drv_xe_video_read_add(reader, chain);
}

/* Reads an H.264 encode session create record: [use max level][max level]. */
static void
xe_video_read_encode_session(
	struct i915_wire_reader *reader,
	struct xe_video_chain *chain)
{
	/* Whether a level bound is named, and the level. */
	chain->has_h264_encode_session = 1;
	chain->encode_use_max_level = drv_i915_wire_read_u32(reader);
	chain->encode_max_level = drv_i915_wire_read_u32(reader);
}

/* Reads an encode quality level record: [quality level]. */
static void
xe_video_read_encode_quality(
	struct i915_wire_reader *reader,
	struct xe_video_chain *chain)
{
	/* The selected level. */
	chain->has_quality_level = 1;
	chain->quality_level = drv_i915_wire_read_u32(reader);
}

/* Reads an H.264 encode parameters get record: [write sequence set][write picture set][sequence id][picture id]. */
static void
xe_video_read_encode_get(
	struct i915_wire_reader *reader,
	struct xe_video_chain *chain)
{
	/* Which sets are written, and the ids of the ones asked for. */
	chain->has_h264_encode_get = 1;
	chain->write_std_sps = drv_i915_wire_read_u32(reader);
	chain->write_std_pps = drv_i915_wire_read_u32(reader);
	chain->get_sps_id = drv_i915_wire_read_u32(reader);
	chain->get_pps_id = drv_i915_wire_read_u32(reader);
}

/*
 * Reads an encode rate control record: [flags][mode][layer count][count]
 * [layers: type, chain, 24 bytes][buffer size][initial fullness].  The
 * layers are read to their end and dropped; their number is kept.
 */
static void
xe_video_read_encode_rate_control(
	struct i915_wire_reader *reader,
	struct xe_video_chain *chain,
	uint32_t depth)
{
	uint64_t count;
	uint64_t item;
	uint32_t type;

	/* The flags, the mode, the layer count the record repeats, and the layers' count. */
	chain->has_rate_control = 1;
	chain->rate_control_flags = drv_i915_wire_read_u32(reader);
	chain->rate_control_mode = drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	chain->rate_layer_count = (uint32_t)count;

	/* A count past the bytes left is malformed. */
	xe_video_count_fits(reader, count);

	/* Each layer: its type, its chain, then the rates. */
	for (item = 0U;
	     item < count && reader->error == 0;
	     item++) {
		type = drv_i915_wire_read_u32(reader);
		if (type != XE_VIDEO_TYPE_ENCODE_RATE_LAYER)
			reader->error = 1;
		xe_video_read_nested(reader, depth + 1U);
		xe_video_skip_bytes(reader, 24U);
	}

	/* The buffer size and the initial fullness. */
	xe_video_skip_words(reader, 2U);
}

/* Reads an H.264 encode DPB slot record: [present]{flags, type, FrameNum, PicOrderCnt, three words}. */
static void
xe_video_read_encode_slot(
	struct i915_wire_reader *reader,
	struct xe_video_chain *chain)
{
	uint64_t present;

	/* A slot without reference information carries nothing more. */
	present = drv_i915_wire_read_u64(reader);
	if (present == 0U)
		return;

	/* The flags, the frame number and the order count; the picture type and the long term fields are dropped. */
	chain->has_reference = 1;
	chain->reference_flags = drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u32(reader);
	chain->frame_num = drv_i915_wire_read_u32(reader);
	chain->poc[0] = (int32_t)drv_i915_wire_read_u32(reader);
	chain->poc[1] = 0;
	xe_video_skip_words(reader, 3U);
}

/*
 * Reads an H.264 encode picture record: [slice entries][present]{std
 * picture: eight words, [present]{reference lists}}[prefix NAL unit flag].
 */
static void
xe_video_read_encode_picture(
	struct i915_wire_reader *reader,
	struct xe_video_chain *chain,
	uint32_t depth)
{
	struct xe_video_encode_picture *picture;
	uint64_t present;

	/* The record replaces an earlier one. */
	picture = &chain->encode_picture;
	kern_memset(picture, 0, sizeof(*picture));
	chain->has_encode_picture = 1;

	/* The slice entries. */
	xe_video_read_encode_slices(reader, picture, depth);

	/* The picture's std information, if any: eight words, then the reference lists, if any. */
	present = drv_i915_wire_read_u64(reader);
	if (present != 0U) {
		picture->has_std = 1;
		picture->flags = drv_i915_wire_read_u32(reader);
		picture->sps_id = drv_i915_wire_read_u32(reader);
		picture->pps_id = drv_i915_wire_read_u32(reader);
		picture->idr_pic_id = drv_i915_wire_read_u32(reader);
		picture->primary_pic_type = drv_i915_wire_read_u32(reader);
		picture->frame_num = drv_i915_wire_read_u32(reader);
		picture->poc = (int32_t)drv_i915_wire_read_u32(reader);
		picture->temporal_id = drv_i915_wire_read_u32(reader);
		present = drv_i915_wire_read_u64(reader);
		if (present != 0U)
			xe_video_read_encode_lists(reader, picture);
	}

	/* The flag that asks for a prefix NAL unit. */
	picture->prefix_nalu = drv_i915_wire_read_u32(reader);
}

/*
 * Reads the slice entries of an encode picture: [count][array]{type, chain,
 * qp, header}.  The first entry is kept; the others are read and dropped,
 * and their number is in the count the picture keeps.
 */
static void
xe_video_read_encode_slices(
	struct i915_wire_reader *reader,
	struct xe_video_encode_picture *picture,
	uint32_t depth)
{
	struct xe_video_encode_slice dropped;
	uint64_t count;
	uint64_t item;

	/* The entry count; each entry has at least its type and its link. */
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	picture->slice_count = (uint32_t)count;

	/* A count past the bytes left is malformed. */
	xe_video_count_fits(reader, count);

	/* Keeps the entries that fit and drops the rest. */
	for (item = 0U;
	     item < count && reader->error == 0;
	     item++) {
		if (item < XE_VIDEO_ENCODE_MAX_SLICES)
			xe_video_read_encode_slice(reader, &picture->slice, depth);
		else
			xe_video_read_encode_slice(reader, &dropped, depth);
	}
}

/*
 * Reads one slice entry: [type][chain][constant qp][present]{std slice
 * header: eight words, [present]{weight table}}.  A weight table is not
 * taken: it fails the stream.
 */
static void
xe_video_read_encode_slice(
	struct i915_wire_reader *reader,
	struct xe_video_encode_slice *slice,
	uint32_t depth)
{
	uint64_t present;
	uint32_t type;

	/* The entry's type and chain, whose records the executor does not use. */
	kern_memset(slice, 0, sizeof(*slice));
	type = drv_i915_wire_read_u32(reader);
	if (type != XE_VIDEO_TYPE_H264_ENCODE_NALU_SLICE)
		reader->error = 1;
	xe_video_read_nested(reader, depth + 1U);

	/* The constant quantizer and the std header, if any. */
	slice->constant_qp = (int32_t)drv_i915_wire_read_u32(reader);
	present = drv_i915_wire_read_u64(reader);
	if (present == 0U)
		return;
	slice->has_header = 1;
	slice->flags = drv_i915_wire_read_u32(reader);
	slice->first_mb_in_slice = drv_i915_wire_read_u32(reader);
	slice->slice_type = drv_i915_wire_read_u32(reader);
	slice->slice_alpha_c0_offset_div2 = (int32_t)drv_i915_wire_read_u32(reader);
	slice->slice_beta_offset_div2 = (int32_t)drv_i915_wire_read_u32(reader);
	slice->slice_qp_delta = (int32_t)drv_i915_wire_read_u32(reader);
	slice->cabac_init_idc = drv_i915_wire_read_u32(reader);
	slice->disable_deblocking_filter_idc = drv_i915_wire_read_u32(reader);

	/* The weight table, which the executor does not take. */
	present = drv_i915_wire_read_u64(reader);
	if (present != 0U)
		reader->error = 1;
}

/*
 * Reads the reference lists of an encode picture: [flags][active L0 - 1]
 * [active L1 - 1][RefPicList0: 32 bytes][RefPicList1: 32 bytes] then three
 * operation arrays.  RefPicList1 and the operations are read to their end
 * and dropped; the number of each kind of operation is kept.
 */
static void
xe_video_read_encode_lists(
	struct i915_wire_reader *reader,
	struct xe_video_encode_picture *picture)
{
	/* The flags, the two active counts and RefPicList0. */
	picture->has_lists = 1;
	picture->lists_flags = drv_i915_wire_read_u32(reader);
	picture->num_ref_idx_l0_active_minus1 = drv_i915_wire_read_u32(reader);
	picture->num_ref_idx_l1_active_minus1 = drv_i915_wire_read_u32(reader);
	i915_vkc_read_bytes(reader, picture->list0, sizeof(picture->list0));

	/* RefPicList1, which a P picture does not use. */
	xe_video_skip_bytes(reader, XE_VIDEO_ENCODE_LIST_ENTRIES);

	/* The list 0 and list 1 modification operations (three words each) and the marking operations (five words each). */
	picture->list0_operations = xe_video_read_encode_operations(reader, 12U);
	picture->list1_operations = xe_video_read_encode_operations(reader, 12U);
	picture->marking_operations = xe_video_read_encode_operations(reader, 20U);
}

/* Reads one operation array of the reference lists, [count][count][array], drops the operations and returns how many there were. */
static uint32_t
xe_video_read_encode_operations(
	struct i915_wire_reader *reader,
	uint64_t bytes_each)
{
	uint64_t count;

	/* The count, which the bytes left must be able to hold. */
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	xe_video_skip_items(reader, count, bytes_each);

	/* Reports the number the record named. */
	return (uint32_t)count;
}

/* Fails the stream when a count names more items than the stream has bytes, which every item takes at least one of. */
static int
xe_video_count_fits(
	struct i915_wire_reader *reader,
	uint64_t count)
{
	/* A failed reader has already failed. */
	if (reader->error != 0)
		return -1;

	/* A count past the bytes left is malformed. */
	if (reader->offset > reader->size || count > (uint64_t)(reader->size - reader->offset)) {
		reader->error = 1;
		return -1;
	}

	/* Succeeded: the stream may hold that many items. */
	return 0;
}

/* Reads one H.264 sequence parameter set's fields (libvulkan video_encode_sps). */
static void
xe_video_read_sps(
	struct i915_wire_reader *reader,
	struct xe_video_sps *sps)
{
	uint64_t present;
	uint64_t offsets;
	uint32_t index;

	/* The fields in declared order. */
	sps->flags = drv_i915_wire_read_u32(reader);
	sps->profile_idc = drv_i915_wire_read_u32(reader);
	sps->level_idc = drv_i915_wire_read_u32(reader);
	sps->chroma_format_idc = drv_i915_wire_read_u32(reader);
	sps->id = drv_i915_wire_read_u32(reader);
	sps->bit_depth_luma_minus8 = drv_i915_wire_read_u32(reader);
	sps->bit_depth_chroma_minus8 = drv_i915_wire_read_u32(reader);
	sps->log2_max_frame_num_minus4 = drv_i915_wire_read_u32(reader);
	sps->pic_order_cnt_type = drv_i915_wire_read_u32(reader);
	sps->offset_for_non_ref_pic = (int32_t)drv_i915_wire_read_u32(reader);
	sps->offset_for_top_to_bottom_field = (int32_t)drv_i915_wire_read_u32(reader);
	sps->log2_max_pic_order_cnt_lsb_minus4 = drv_i915_wire_read_u32(reader);
	sps->num_ref_frames_in_pic_order_cnt_cycle = drv_i915_wire_read_u32(reader);
	sps->max_num_ref_frames = drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u32(reader);
	sps->pic_width_in_mbs_minus1 = drv_i915_wire_read_u32(reader);
	sps->pic_height_in_map_units_minus1 = drv_i915_wire_read_u32(reader);
	for (index = 0U;
	     index < 4U;
	     index++)
		sps->crop[index] = drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u32(reader);

	/* The picture order count cycle's offsets, at most 255. */
	offsets = drv_i915_wire_read_u64(reader);
	if (offsets > XE_VIDEO_MAX_OFFSETS)
		reader->error = 1;
	sps->offset_count = 0U;
	if (reader->error == 0)
		sps->offset_count = (uint32_t)offsets;
	for (index = 0U;
	     index < sps->offset_count && reader->error == 0;
	     index++)
		sps->offsets[index] = (int32_t)drv_i915_wire_read_u32(reader);

	/* The scaling lists, then the VUI, which is never sent. */
	present = drv_i915_wire_read_u64(reader);
	if (present != 0U) {
		sps->has_scaling = 1;
		drv_xe_video_read_scaling(reader, &sps->scaling);
	}
	present = drv_i915_wire_read_u64(reader);
	if (present != 0U)
		reader->error = 1;
}

/* Reads one H.264 picture parameter set's fields (libvulkan video_encode_pps). */
static void
xe_video_read_pps(
	struct i915_wire_reader *reader,
	struct xe_video_pps *pps)
{
	uint64_t present;

	/* The fields in declared order. */
	pps->flags = drv_i915_wire_read_u32(reader);
	pps->sps_id = drv_i915_wire_read_u32(reader);
	pps->pps_id = drv_i915_wire_read_u32(reader);
	pps->num_ref_idx_l0_default_active_minus1 = drv_i915_wire_read_u32(reader);
	pps->num_ref_idx_l1_default_active_minus1 = drv_i915_wire_read_u32(reader);
	pps->weighted_bipred_idc = drv_i915_wire_read_u32(reader);
	pps->pic_init_qp_minus26 = (int32_t)drv_i915_wire_read_u32(reader);
	pps->pic_init_qs_minus26 = (int32_t)drv_i915_wire_read_u32(reader);
	pps->chroma_qp_index_offset = (int32_t)drv_i915_wire_read_u32(reader);
	pps->second_chroma_qp_index_offset = (int32_t)drv_i915_wire_read_u32(reader);

	/* The picture set's own scaling lists, if any. */
	present = drv_i915_wire_read_u64(reader);
	if (present != 0U) {
		pps->has_scaling = 1;
		drv_xe_video_read_scaling(reader, &pps->scaling);
	}
}

/* Tells whether a key's bit is set in a key set. */
static int
xe_video_key_test(
	const uint32_t *keys,
	uint32_t index)
{
	uint32_t word;
	uint32_t bit;

	/* The word and the bit of the key. */
	word = keys[index / XE_VIDEO_KEY_WORD_BITS];
	bit = 1U << (index % XE_VIDEO_KEY_WORD_BITS);
	if ((word & bit) != 0U)
		return 1;

	/* The key is not in the set. */
	return 0;
}

/* Puts a key in a key set. */
static void
xe_video_key_set(
	uint32_t *keys,
	uint32_t index)
{
	/* Sets the key's bit. */
	keys[index / XE_VIDEO_KEY_WORD_BITS] |= 1U << (index % XE_VIDEO_KEY_WORD_BITS);
}

/* Counts the keys in a key set. */
static uint32_t
xe_video_key_count(
	const uint32_t *keys,
	uint32_t words)
{
	uint32_t count;
	uint32_t word;
	uint32_t bit;

	/* Adds up the set bits of every word. */
	count = 0U;
	for (word = 0U;
	     word < words;
	     word++) {
		for (bit = 0U;
		     bit < XE_VIDEO_KEY_WORD_BITS;
		     bit++) {
			if ((keys[word] & (1U << bit)) != 0U)
				count++;
		}
	}

	/* Reports the count. */
	return count;
}

/*
 * Moves the H.264 sets a chain read into a parameters object.
 *
 * The keys the object would hold are worked out first, so a refusal moves
 * nothing: the chain's sets are checked against the ids' ranges, against
 * the keys the object holds and against each other, and the object's
 * capacity must hold the keys that result.
 */
static int
xe_video_h264_take(
	struct xe_video_parameters *parameters,
	struct xe_video_chain *chain,
	int replace)
{
	uint32_t keys[XE_VIDEO_KEY_WORDS_PPS];
	struct xe_video_pps *pps;
	struct xe_video_pps *next;
	struct xe_video_pps **link;
	struct xe_video_pps *older;
	uint32_t sps_keys;
	uint32_t index;
	uint32_t key;
	uint32_t id;
	uint32_t sps_count;
	uint32_t pps_count;

	/* An H.264 object takes no H.265 sets. */
	if (chain->new_vps != 0U || chain->new_h265_sps != NULL || chain->new_h265_pps != NULL)
		return EINVAL;

	/* The sequence set ids the object holds. */
	sps_keys = 0U;
	for (index = 0U;
	     index < XE_VIDEO_SPS_IDS;
	     index++) {
		if (parameters->sps[index] != NULL)
			sps_keys |= 1U << index;
	}
	sps_count = xe_video_key_count(&sps_keys, 1U);

	/* The chain's sequence sets: ids in range, and in an update none the object holds or the chain repeats. */
	for (index = 0U;
	     index < chain->new_sps_count;
	     index++) {
		id = chain->new_sps[index]->id;
		if (id >= XE_VIDEO_SPS_IDS)
			return EINVAL;
		if ((sps_keys & (1U << id)) != 0U) {
			if (!replace)
				return EINVAL;
		} else {
			sps_keys |= 1U << id;
			sps_count++;
		}
	}

	/* The picture set keys the object holds. */
	kern_memset(keys, 0, sizeof(keys));
	pps_count = 0U;
	for (index = 0U;
	     index < XE_VIDEO_PPS_IDS;
	     index++) {
		for (pps = parameters->pps[index];
		     pps != NULL;
		     pps = pps->next) {
			key = index * XE_VIDEO_SPS_IDS + pps->sps_id;
			xe_video_key_set(keys, key);
			pps_count++;
		}
	}

	/* The chain's picture sets: ids in range, and in an update none the object holds or the chain repeats. */
	for (pps = chain->new_pps;
	     pps != NULL;
	     pps = pps->next) {
		if (pps->sps_id >= XE_VIDEO_SPS_IDS || pps->pps_id >= XE_VIDEO_PPS_IDS)
			return EINVAL;
		key = pps->pps_id * XE_VIDEO_SPS_IDS + pps->sps_id;
		if (xe_video_key_test(keys, key) != 0) {
			if (!replace)
				return EINVAL;
		} else {
			xe_video_key_set(keys, key);
			pps_count++;
		}
	}

	/* What the object would hold must fit its capacity. */
	if (sps_count > parameters->max_sps || pps_count > parameters->max_pps)
		return ENOSPC;

	/* Moves the sequence sets in the order read, each replacing the set of its id. */
	for (index = 0U;
	     index < chain->new_sps_count;
	     index++) {
		id = chain->new_sps[index]->id;
		kern_free(parameters->sps[id]);
		parameters->sps[id] = chain->new_sps[index];
		chain->new_sps[index] = NULL;
	}
	chain->new_sps_count = 0U;

	/* Moves the picture sets in the order read (the chain lists the newest first), each replacing the set of its key. */
	pps = xe_video_reverse_pps(chain->new_pps);
	chain->new_pps = NULL;
	chain->new_pps_count = 0U;
	while (pps != NULL) {
		next = pps->next;

		/* Unlinks the held set of the same key, if there is one. */
		link = &parameters->pps[pps->pps_id];
		while (*link != NULL) {
			older = *link;
			if (older->sps_id == pps->sps_id) {
				*link = older->next;
				kern_free(older);
				break;
			}
			link = &older->next;
		}

		/* Links the new set first. */
		pps->next = parameters->pps[pps->pps_id];
		parameters->pps[pps->pps_id] = pps;
		pps = next;
	}

	/* Succeeded: the object holds the sets. */
	return 0;
}

/*
 * Moves the H.265 sets a chain read into a parameters object, with the
 * same all-or-nothing checks as the H.264 sets, by the sets' keys: video
 * set id, sequence set id within it, picture set id within that.
 */
static int
xe_video_h265_take(
	struct xe_video_parameters *parameters,
	struct xe_video_chain *chain,
	int replace)
{
	uint32_t sps_keys[XE_VIDEO_KEY_WORDS_H265_SPS];
	uint32_t pps_keys[XE_VIDEO_KEY_WORDS_H265_PPS];
	struct xe_video_h265_sps_node *sps;
	struct xe_video_h265_sps_node *next_sps;
	struct xe_video_h265_sps_node **sps_link;
	struct xe_video_h265_sps_node *old_sps;
	struct xe_video_h265_pps_node *pps;
	struct xe_video_h265_pps_node *next_pps;
	struct xe_video_h265_pps_node **pps_link;
	struct xe_video_h265_pps_node *old_pps;
	uint32_t vps_keys;
	uint32_t vps_count;
	uint32_t sps_count;
	uint32_t pps_count;
	uint32_t key;

	/* An H.265 object takes no H.264 sets. */
	if (chain->new_sps_count != 0U || chain->new_pps != NULL)
		return EINVAL;

	/* The video sets: in an update none the object holds. */
	vps_keys = parameters->h265_vps;
	if (!replace && (chain->new_vps & vps_keys) != 0U)
		return EINVAL;
	vps_keys |= chain->new_vps;
	vps_count = xe_video_key_count(&vps_keys, 1U);

	/* The sequence set keys the object holds. */
	kern_memset(sps_keys, 0, sizeof(sps_keys));
	sps_count = 0U;
	for (old_sps = parameters->h265_sps;
	     old_sps != NULL;
	     old_sps = old_sps->next) {
		key = old_sps->sps.vps_id * XE_VIDEO_H265_SPS_IDS + old_sps->sps.id;
		if (key >= XE_VIDEO_ADD_MAX_H265_SPS)
			continue;
		xe_video_key_set(sps_keys, key);
		sps_count++;
	}

	/* The chain's sequence sets: ids in range, and in an update none the object holds or the chain repeats. */
	for (sps = chain->new_h265_sps;
	     sps != NULL;
	     sps = sps->next) {
		if (sps->sps.vps_id >= XE_VIDEO_H265_VPS_IDS || sps->sps.id >= XE_VIDEO_H265_SPS_IDS)
			return EINVAL;
		key = sps->sps.vps_id * XE_VIDEO_H265_SPS_IDS + sps->sps.id;
		if (xe_video_key_test(sps_keys, key) != 0) {
			if (!replace)
				return EINVAL;
		} else {
			xe_video_key_set(sps_keys, key);
			sps_count++;
		}
	}

	/* The picture set keys the object holds. */
	kern_memset(pps_keys, 0, sizeof(pps_keys));
	pps_count = 0U;
	for (old_pps = parameters->h265_pps;
	     old_pps != NULL;
	     old_pps = old_pps->next) {
		key = (old_pps->pps.vps_id * XE_VIDEO_H265_SPS_IDS + old_pps->pps.sps_id) * XE_VIDEO_H265_PPS_IDS + old_pps->pps.id;
		if (key >= XE_VIDEO_ADD_MAX_H265_PPS)
			continue;
		xe_video_key_set(pps_keys, key);
		pps_count++;
	}

	/* The chain's picture sets: ids in range, and in an update none the object holds or the chain repeats. */
	for (pps = chain->new_h265_pps;
	     pps != NULL;
	     pps = pps->next) {
		if (pps->pps.vps_id >= XE_VIDEO_H265_VPS_IDS ||
		    pps->pps.sps_id >= XE_VIDEO_H265_SPS_IDS ||
		    pps->pps.id >= XE_VIDEO_H265_PPS_IDS)
			return EINVAL;
		key = (pps->pps.vps_id * XE_VIDEO_H265_SPS_IDS + pps->pps.sps_id) * XE_VIDEO_H265_PPS_IDS + pps->pps.id;
		if (xe_video_key_test(pps_keys, key) != 0) {
			if (!replace)
				return EINVAL;
		} else {
			xe_video_key_set(pps_keys, key);
			pps_count++;
		}
	}

	/* What the object would hold must fit its capacity. */
	if (vps_count > parameters->max_vps || sps_count > parameters->max_sps || pps_count > parameters->max_pps)
		return ENOSPC;

	/* The video sets' ids. */
	parameters->h265_vps = vps_keys;
	chain->new_vps = 0U;

	/* Moves the sequence sets in the order read (the chain lists the newest first), each replacing any of its key. */
	sps = xe_video_reverse_h265_sps(chain->new_h265_sps);
	chain->new_h265_sps = NULL;
	chain->new_h265_sps_count = 0U;
	while (sps != NULL) {
		next_sps = sps->next;
		sps_link = &parameters->h265_sps;
		while (*sps_link != NULL) {
			old_sps = *sps_link;
			if (old_sps->sps.vps_id == sps->sps.vps_id && old_sps->sps.id == sps->sps.id) {
				*sps_link = old_sps->next;
				kern_free(old_sps);
				continue;
			}
			sps_link = &old_sps->next;
		}
		sps->next = parameters->h265_sps;
		parameters->h265_sps = sps;
		sps = next_sps;
	}

	/* Moves the picture sets the same way. */
	pps = xe_video_reverse_h265_pps(chain->new_h265_pps);
	chain->new_h265_pps = NULL;
	chain->new_h265_pps_count = 0U;
	while (pps != NULL) {
		next_pps = pps->next;
		pps_link = &parameters->h265_pps;
		while (*pps_link != NULL) {
			old_pps = *pps_link;
			if (old_pps->pps.vps_id == pps->pps.vps_id &&
			    old_pps->pps.sps_id == pps->pps.sps_id &&
			    old_pps->pps.id == pps->pps.id) {
				*pps_link = old_pps->next;
				kern_free(old_pps);
				continue;
			}
			pps_link = &old_pps->next;
		}
		pps->next = parameters->h265_pps;
		parameters->h265_pps = pps;
		pps = next_pps;
	}

	/* Succeeded: the sets are the object's. */
	return 0;
}

/* Reverses a list of H.264 picture sets. */
static struct xe_video_pps *
xe_video_reverse_pps(
	struct xe_video_pps *list)
{
	struct xe_video_pps *reversed;
	struct xe_video_pps *next;

	/* Moves each set to the front of the new list. */
	reversed = NULL;
	while (list != NULL) {
		next = list->next;
		list->next = reversed;
		reversed = list;
		list = next;
	}

	/* Reports the reversed list. */
	return reversed;
}

/* Reverses a list of H.265 sequence sets. */
static struct xe_video_h265_sps_node *
xe_video_reverse_h265_sps(
	struct xe_video_h265_sps_node *list)
{
	struct xe_video_h265_sps_node *reversed;
	struct xe_video_h265_sps_node *next;

	/* Moves each set to the front of the new list. */
	reversed = NULL;
	while (list != NULL) {
		next = list->next;
		list->next = reversed;
		reversed = list;
		list = next;
	}

	/* Reports the reversed list. */
	return reversed;
}

/* Reverses a list of H.265 picture sets. */
static struct xe_video_h265_pps_node *
xe_video_reverse_h265_pps(
	struct xe_video_h265_pps_node *list)
{
	struct xe_video_h265_pps_node *reversed;
	struct xe_video_h265_pps_node *next;

	/* Moves each set to the front of the new list. */
	reversed = NULL;
	while (list != NULL) {
		next = list->next;
		list->next = reversed;
		reversed = list;
		list = next;
	}

	/* Reports the reversed list. */
	return reversed;
}

/* Copies the H.264 sets of a template into a new parameters object. */
static int
xe_video_copy_h264(
	struct xe_video_parameters *destination,
	const struct xe_video_parameters *source)
{
	struct xe_video_sps *sps;
	struct xe_video_pps *pps;
	struct xe_video_pps **tail;
	const struct xe_video_pps *held;
	uint32_t index;

	/* The sequence sets. */
	for (index = 0U;
	     index < XE_VIDEO_SPS_IDS;
	     index++) {
		if (source->sps[index] == NULL)
			continue;

		/* One copy. */
		sps = kern_calloc(1U, sizeof(*sps));
		if (sps == NULL)
			return ENOMEM;
		*sps = *source->sps[index];
		destination->sps[index] = sps;
	}

	/* The picture sets, in the template's order within each id. */
	for (index = 0U;
	     index < XE_VIDEO_PPS_IDS;
	     index++) {
		tail = &destination->pps[index];
		for (held = source->pps[index];
		     held != NULL;
		     held = held->next) {
			/* One copy, linked last. */
			pps = kern_calloc(1U, sizeof(*pps));
			if (pps == NULL)
				return ENOMEM;
			*pps = *held;
			pps->next = NULL;
			*tail = pps;
			tail = &pps->next;
		}
	}

	/* Succeeded: the object holds the template's H.264 sets. */
	return 0;
}

/* Copies the H.265 sets of a template into a new parameters object. */
static int
xe_video_copy_h265(
	struct xe_video_parameters *destination,
	const struct xe_video_parameters *source)
{
	const struct xe_video_h265_sps_node *held_sps;
	const struct xe_video_h265_pps_node *held_pps;
	struct xe_video_h265_sps_node *sps;
	struct xe_video_h265_pps_node *pps;
	struct xe_video_h265_sps_node **sps_tail;
	struct xe_video_h265_pps_node **pps_tail;

	/* The video sets' ids. */
	destination->h265_vps = source->h265_vps;

	/* The sequence sets, in the template's order. */
	sps_tail = &destination->h265_sps;
	for (held_sps = source->h265_sps;
	     held_sps != NULL;
	     held_sps = held_sps->next) {
		sps = kern_calloc(1U, sizeof(*sps));
		if (sps == NULL)
			return ENOMEM;
		sps->sps = held_sps->sps;
		sps->next = NULL;
		*sps_tail = sps;
		sps_tail = &sps->next;
	}

	/* The picture sets, in the template's order. */
	pps_tail = &destination->h265_pps;
	for (held_pps = source->h265_pps;
	     held_pps != NULL;
	     held_pps = held_pps->next) {
		pps = kern_calloc(1U, sizeof(*pps));
		if (pps == NULL)
			return ENOMEM;
		pps->pps = held_pps->pps;
		pps->next = NULL;
		*pps_tail = pps;
		pps_tail = &pps->next;
	}

	/* Succeeded: the object holds the template's H.265 sets. */
	return 0;
}
