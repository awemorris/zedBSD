/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The executor's VP9 side of Vulkan Video (included by vk-video.inc, after
 * its structures and declarations): how a VP9 decode is checked, numbered
 * in the firmware's DPB and run, and what a VP9 session forgets.
 *
 * The firmware keeps the reference pictures in a DPB of its own, of
 * AMDRDNA_VCN_VP9_PICTURES numbered pictures, and only writes the decoded
 * picture to the output image.  The application's DPB slots are its
 * output images, up to DRV_GPU_VP9_SLOTS of them.  So the session
 * remembers, for each slot, the number its picture was decoded into, and
 * for each of VP9's eight reference names, the number it stands for, which
 * each picture's refresh flags move.  A picture goes into the smallest
 * number no name and none of its references holds, and every slot that
 * remembered that number is emptied.
 *
 * A picture that is refused, or a run that fails, leaves the firmware's
 * state unknown to the application: every slot and name is forgotten and
 * the firmware's session is made again, so only a key or intra-only picture
 * runs next.
 */

static const char *video_vp9_check(const struct video_record *video, const struct video_session *state, struct drv_gpu_vp9_picture *picture);
static const char *video_vp9_place(const struct video_session *state, const struct drv_gpu_vp9_picture *picture, uint32_t *current, uint32_t *references);
static int video_vp9_run_decode(const struct video_record *video, struct video_session *state, int32_t *status);
static void video_vp9_forget(struct video_session *state);

/*
 * Checks a VP9 decode against what the engine takes and the session's
 * limits and slots, and fills the picture the message is made from.
 * Returns NULL when it can run, else why the picture is not run.  The
 * session is not changed.
 */
static const char *
video_vp9_check(
	const struct video_record *video,
	const struct video_session *state,
	struct drv_gpu_vp9_picture *picture)
{
	struct drv_gpu_vp9_limits limits;
	struct drv_gpu_vp9_reference *reference;
	const struct amdrdna_vk_view *view;
	const struct amdrdna_vk_image *image;
	const struct video_slot *slot;
	const char *reason;
	uint32_t intra;
	uint32_t index;
	uint32_t other;

	/* The picture's information. */
	if (!video->has_vp9_picture)
		return "no VP9 picture information";
	*picture = video->vp9_picture;

	/* The bitstream's buffer and range. */
	reason = video_check_range(video);
	if (reason != NULL)
		return reason;

	/* The frame's extent is the output resource's, inside the output image; the setup slot it goes into. */
	view = video->view->payload;
	image = view->image->payload;
	picture->width = video->destination.width;
	picture->height = video->destination.height;
	picture->image_width = image->width;
	picture->image_height = image->height;
	picture->setup = -1;
	if (video->has_setup)
		picture->setup = video->setup.index;
	picture->range_bytes = (uint32_t)video->range;

	/* A key or intra-only picture predicts from none; its references are not looked at. */
	intra = picture->flags & (DRV_GPU_VP9_KEY | DRV_GPU_VP9_INTRA_ONLY);
	if (intra != 0U) {
		for (index = 0U; index < DRV_GPU_VP9_REFERENCES; index++) {
			picture->reference[index].slot = -1;
			picture->reference[index].width = 0U;
			picture->reference[index].height = 0U;
		}
	} else {
		/* No more slots than the session's references. */
		if (video->slot_count > state->references)
			return "more references than the session's";

		/* Each of last, golden and altref is a slot the decode lists with its picture's extent. */
		for (index = 0U; index < DRV_GPU_VP9_REFERENCES; index++) {
			reference = &picture->reference[index];

			/* The listed slot of the reference's index. */
			slot = NULL;
			for (other = 0U; other < video->slot_count; other++) {
				if (video->slots[other].index == reference->slot) {
					slot = &video->slots[other];
					break;
				}
			}
			if (slot == NULL || !slot->has_picture)
				return "a reference the decode does not list";

			/*
			 * The reference's image is not looked at (the record does
			 * not hold it): the engine reads the reference from its own
			 * DPB, so the session's extent stands for the image's.
			 */
			reference->width = slot->resource.width;
			reference->height = slot->resource.height;
			reference->image_width = state->width;
			reference->image_height = state->height;
		}
	}

	/* The values of the application's picture, its slots and its references, against the session's. */
	limits.min_width = VIDEO_MIN_SIDE;
	limits.min_height = VIDEO_MIN_SIDE;
	limits.session_width = state->width;
	limits.session_height = state->height;
	limits.slots = state->slots;
	reason = drv_gpu_vp9_picture_check(picture, &limits, state->vp9.slots);
	if (reason != NULL)
		return reason;

	/* The output image. */
	reason = video_check_output(video, state, picture->width, picture->height);
	if (reason != NULL)
		return reason;

	/* Succeeded: the decode can run. */
	return NULL;
}

/*
 * Picks the numbers of a checked picture: its references' from the slots
 * they name, and in *current the smallest number that no reference name
 * and none of those references holds.  Returns NULL, or why there is none.
 */
static const char *
video_vp9_place(
	const struct video_session *state,
	const struct drv_gpu_vp9_picture *picture,
	uint32_t *current,
	uint32_t *references)
{
	bool used[AMDRDNA_VCN_VP9_PICTURES];
	uint32_t intra;
	uint32_t number;
	uint32_t index;

	/* The references' numbers, or none for a picture that predicts from none. */
	intra = picture->flags & (DRV_GPU_VP9_KEY | DRV_GPU_VP9_INTRA_ONLY);
	for (index = 0U; index < DRV_GPU_VP9_REFERENCES; index++) {
		references[index] = AMDRDNA_VCN_VP9_NO_PICTURE;
		if (intra == 0U)
			references[index] = state->vp9.numbers[picture->reference[index].slot];
	}

	/* The numbers the names hold and the references read. */
	for (number = 0U; number < AMDRDNA_VCN_VP9_PICTURES; number++)
		used[number] = false;
	for (index = 0U; index < VIDEO_VP9_NAMES; index++) {
		if (state->vp9.names[index] < AMDRDNA_VCN_VP9_PICTURES)
			used[state->vp9.names[index]] = true;
	}
	for (index = 0U; index < DRV_GPU_VP9_REFERENCES; index++) {
		if (references[index] < AMDRDNA_VCN_VP9_PICTURES)
			used[references[index]] = true;
	}

	/* The smallest number left; an application referencing pictures no name holds can leave none. */
	for (number = 0U; number < AMDRDNA_VCN_VP9_PICTURES; number++) {
		if (!used[number]) {
			*current = number;

			/* Succeeded: the picture has its numbers. */
			return NULL;
		}
	}

	/* Every number is held. */
	return "no free picture in the engine's DPB";
}

/*
 * Runs a VP9 decode: checks it, picks its numbers, builds its message,
 * table, feedback and indirect buffer in the session's run, and has the
 * engine run it.  *status (an error on entry) is complete when the engine
 * ended the picture; a picture refused or a run that failed makes the
 * session forget its pictures.  Returns 0.
 */
static int
video_vp9_run_decode(
	const struct video_record *video,
	struct video_session *state,
	int32_t *status)
{
	struct drv_gpu_vp9_picture picture;
	struct amdrdna_vcn_vp9_decode vp9;
	struct amdrdna_vcn_frame frame;
	struct amdrdna_vcn_buffers buffers;
	const struct amdrdna_vk_view *view;
	const struct amdrdna_vk_image *image;
	uint64_t target;
	uint64_t bitstream;
	uint8_t *cpu;
	uint32_t generation;
	uint32_t current;
	uint32_t index;
	unsigned count;
	const char *reason;
	int error;

	/* A firmware session the engine lost with a restart is made again; its pictures are gone. */
	generation = amdrdna_vk_vcn_generation(state->owner);
	if (state->created && generation != state->generation)
		video_vp9_forget(state);

	/* Checks the picture and picks its numbers; a picture the engine cannot take is an error, not run. */
	current = 0U;
	reason = video->skip;
	if (reason == NULL && state->lost)
		reason = "the session lost its stream; a reset is needed";
	if (reason == NULL)
		reason = video_vp9_check(video, state, &picture);
	if (reason == NULL)
		reason = video_vp9_place(state, &picture, &current, vp9.references);
	if (reason != NULL) {
		state->errors++;
		video_skip(reason);
		video_vp9_forget(state);
		return 0;
	}

	/* The firmware's session, made before its first picture. */
	if (!state->created) {
		error = video_create(state);
		if (error != 0) {
			state->errors++;
			video_skip("the engine did not create the session");
			return 0;
		}
	}

	/* The picture takes its number: every slot that remembered it goes, and the setup slot's picture. */
	for (index = 0U; index < DRV_GPU_VP9_SLOTS; index++) {
		if (state->vp9.numbers[index] == current || index == (uint32_t)picture.setup)
			state->vp9.slots[index].valid = 0U;
	}

	/* The output's and the bitstream's addresses (the checks found them bound). */
	view = video->view->payload;
	image = view->image->payload;
	(void)amdrdna_vk_image_address(image, &target, &cpu);
	(void)amdrdna_vk_buffer_address(video->buffer->payload, &bitstream, &cpu);

	/* What the decode body says of the picture and its buffers. */
	kern_memset(&frame, 0, sizeof(frame));
	frame.handle = state->handle;
	frame.width = picture.width;
	frame.height = picture.height;
	frame.max_width = state->width;
	frame.max_height = state->height;
	frame.bitstream_bytes = picture.range_bytes;
	frame.dpb_bytes = (uint32_t)state->dpb_bytes;
	frame.context_bytes = (uint32_t)state->context_bytes;
	frame.target_bytes = (uint32_t)image->bytes;
	frame.pitch = image->pitch;
	frame.chroma_offset = (uint32_t)image->chroma_offset;
	frame.serial = state->serial;
	state->serial++;

	/* The buffers the indirect buffer names; the table takes the scaling table's place in the run. */
	(void)video_session_context(state, &buffers.session_context);
	buffers.message = state->run_va + VIDEO_RUN_MESSAGE_AT;
	buffers.dpb = state->dpb_va;
	buffers.context = state->context_va;
	buffers.bitstream = bitstream + video->offset;
	buffers.target = target;
	buffers.feedback = state->run_va + VIDEO_RUN_FEEDBACK_AT;
	buffers.scaling = state->run_va + VIDEO_RUN_SCALING_AT;

	/* The message and the table, then the feedback cleared. */
	vp9.picture = &picture;
	vp9.current = current;
	error = amdrdna_vcn_message_decode_vp9(state->run_cpu + VIDEO_RUN_MESSAGE_AT, VIDEO_RUN_PAGE, &frame, &vp9,
	    state->run_cpu + VIDEO_RUN_SCALING_AT, VIDEO_RUN_PAGE);
	if (error != 0) {
		state->errors++;
		video_skip("the picture's message could not be built");
		video_vp9_forget(state);
		return 0;
	}
	amdrdna_vcn_feedback_init(state->run_cpu + VIDEO_RUN_FEEDBACK_AT);

	/* The indirect buffer that names them. */
	count = amdrdna_vcn_decode_run_probabilities((uint32_t *)(void *)(state->run_cpu + VIDEO_RUN_DECODE_AT), &buffers);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);

	/* The engine runs it; a run that fails leaves the firmware's probabilities and pictures unknown. */
	error = video_run_engine(state, count, frame.serial);
	if (error != 0) {
		state->errors++;
		video_skip("the engine did not decode the picture");
		video_vp9_forget(state);
		return 0;
	}

	/* The setup slot holds the picture now, and the names it refreshes stand for its number. */
	drv_gpu_vp9_slots_done(state->vp9.slots, &picture);
	state->vp9.numbers[picture.setup] = (uint8_t)current;
	for (index = 0U; index < VIDEO_VP9_NAMES; index++) {
		if ((picture.refresh & (1U << index)) != 0U)
			state->vp9.names[index] = (uint8_t)current;
	}

	/* Succeeded: the picture is in its image. */
	*status = VIDEO_STATUS_COMPLETE;
	return 0;
}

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
