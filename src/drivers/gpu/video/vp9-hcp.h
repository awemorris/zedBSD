/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What Intel's decoder (HCP) needs of a VP9 picture beyond its commands:
 * the memory a session gives it, the rules of the state kept from one
 * picture to the next (the four frame contexts, the segment map and the
 * motion vectors of the last picture), and the dwords of the picture and
 * segment states.
 *
 * It touches no hardware, calls nothing of the kernel and takes no memory,
 * so a host test runs it.  The memory the decoder shares with the driver is
 * given by the caller as CPU addresses, and the caller flushes the caches.
 *
 * One picture is: drv_gpu_vp9_hcp_begin() (it prepares the contexts and
 * decides what the picture does), the commands, the run, then
 * drv_gpu_vp9_hcp_end() after a success or drv_gpu_vp9_hcp_lost() when the
 * picture was skipped or failed.
 */

#ifndef DRIVERS_GPU_VIDEO_VP9_HCP_H
#define DRIVERS_GPU_VIDEO_VP9_HCP_H

#include "vp9-picture.h"
#include "vp9-tables.h"

#include <stdint.h>

/* The memory a session gives the decoder, by binding. */
#define DRV_GPU_VP9_HCP_DEBLOCK_LINE	0U
#define DRV_GPU_VP9_HCP_DEBLOCK_TILE	1U
#define DRV_GPU_VP9_HCP_DEBLOCK_COLUMN	2U
#define DRV_GPU_VP9_HCP_METADATA_LINE	3U
#define DRV_GPU_VP9_HCP_METADATA_TILE	4U
#define DRV_GPU_VP9_HCP_METADATA_COLUMN	5U
#define DRV_GPU_VP9_HCP_HVD_LINE	6U
#define DRV_GPU_VP9_HCP_HVD_TILE	7U
#define DRV_GPU_VP9_HCP_CONTEXTS	8U
#define DRV_GPU_VP9_HCP_MOTION		9U	/* two bindings */
#define DRV_GPU_VP9_HCP_SEGMENT_MAP	11U
#define DRV_GPU_VP9_HCP_BINDINGS	12U

/* The four frame contexts: how far apart they are and the bytes of each the decoder uses. */
#define DRV_GPU_VP9_HCP_CONTEXT_STRIDE	4096U
#define DRV_GPU_VP9_HCP_CONTEXT_BYTES	2048U

/* The bytes of a context an intra picture replaces for its own decode. */
#define DRV_GPU_VP9_HCP_INTER_OFFSET	1667U
#define DRV_GPU_VP9_HCP_INTER_BYTES	343U

/* The dwords of the two commands, their headers included. */
#define DRV_GPU_VP9_HCP_PICTURE_DWORDS	12U
#define DRV_GPU_VP9_HCP_SEGMENT_DWORDS	8U

/*
 * What a session keeps from one picture to the next.
 *
 * A session holds one for its whole life; drv_gpu_vp9_hcp_reset() makes it
 * before the first picture.
 */
struct drv_gpu_vp9_hcp {
	struct drv_gpu_vp9_slot slots[DRV_GPU_VP9_SLOTS];
	uint32_t needs_reset;		/* the contexts and the map hold nothing usable */
	uint32_t last_width;		/* the last picture decoded */
	uint32_t last_height;
	uint32_t last_key;
	uint32_t last_intra;		/* a key or an intra-only picture */
	uint32_t motion;		/* which of the two motion bindings the next picture writes */
	uint8_t saved[DRV_GPU_VP9_HCP_INTER_BYTES];
};

/*
 * What was decided for one picture.
 *
 * drv_gpu_vp9_hcp_begin() fills it; the command builder and
 * drv_gpu_vp9_hcp_end() read it until the picture is done.
 */
struct drv_gpu_vp9_hcp_frame {
	uint32_t intra;
	uint32_t context;		/* the frame context the decoder reads and writes */
	uint32_t clear_map;		/* the segment map must be zeroed first */
	uint32_t read_map;
	uint32_t write_map;
	uint32_t use_motion;
	uint32_t motion_write;		/* binding numbers */
	uint32_t motion_read;
	uint32_t last_key;
};

/* Puts a session's state before its first picture. */
void drv_gpu_vp9_hcp_reset(struct drv_gpu_vp9_hcp *state);

/*
 * Reports the bytes of one binding's memory for the session's largest
 * picture, or 0 for a number past the last binding.
 */
uint64_t drv_gpu_vp9_hcp_bytes(unsigned binding, uint32_t width, uint32_t height);

/*
 * Prepares the four contexts (contexts, DRV_GPU_VP9_HCP_CONTEXT_STRIDE
 * apart) for an accepted picture and fills frame with what it does.
 */
void drv_gpu_vp9_hcp_begin(struct drv_gpu_vp9_hcp *state, const struct drv_gpu_vp9_picture *picture, uint8_t *contexts, struct drv_gpu_vp9_hcp_frame *frame);

/* Restores and records the state after a successful decode of the picture. */
void drv_gpu_vp9_hcp_end(struct drv_gpu_vp9_hcp *state, const struct drv_gpu_vp9_picture *picture, const struct drv_gpu_vp9_hcp_frame *frame, uint8_t *contexts);

/*
 * Records that a picture was skipped or failed; setup is the slot the
 * command decoded into, or -1.
 */
void drv_gpu_vp9_hcp_lost(struct drv_gpu_vp9_hcp *state, int32_t setup);

/*
 * Writes the DRV_GPU_VP9_HCP_PICTURE_DWORDS of the picture state; dwords[0]
 * is the place of the command's header and is left 0.
 */
void drv_gpu_vp9_hcp_picture_state(const struct drv_gpu_vp9_picture *picture, const struct drv_gpu_vp9_hcp_frame *frame, uint32_t *dwords);

/*
 * Writes the DRV_GPU_VP9_HCP_SEGMENT_DWORDS of one segment's state;
 * dwords[0] is left 0 as in the picture state.
 */
void drv_gpu_vp9_hcp_segment_state(const struct drv_gpu_vp9_picture *picture, unsigned segment, uint32_t *dwords);

#endif
