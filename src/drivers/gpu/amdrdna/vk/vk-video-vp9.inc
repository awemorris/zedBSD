/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The executor's VP9 side of Vulkan Video (included by vk-video.inc, after
 * its structures): what a VP9 session forgets.
 */

static void video_vp9_forget(struct video_session *state);

/*
 * Forgets what a VP9 session remembers of the pictures decoded: no slot
 * holds a picture, no reference name stands for a number, and the
 * firmware's session is made again before the next picture runs.  The
 * session's lost mark and the number of the next picture are left as they
 * are.
 */
static void
video_vp9_forget(
	struct video_session *state)
{
	uint32_t index;

	/* No slot of the application's holds a picture. */
	for (index = 0U; index < DRV_GPU_VP9_SLOTS; index++) {
		state->vp9.slots[index].valid = 0U;
		state->vp9.slots[index].width = 0U;
		state->vp9.slots[index].height = 0U;
	}

	/* No reference name stands for a picture of the engine's DPB. */
	for (index = 0U; index < VIDEO_VP9_NAMES; index++)
		state->vp9.names[index] = AMDRDNA_VCN_VP9_NO_PICTURE;

	/* The firmware's session is made anew, with the default probabilities, before the next run. */
	state->created = false;
}
