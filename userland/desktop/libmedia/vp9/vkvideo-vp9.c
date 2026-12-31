/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Native VP9 decode through standard Vulkan Video (profile 0, 8-bit 4:2:0),
 * on vkvideo-runtime.c's contexts.  A device that does not decode VP9
 * refuses the track, and a build whose Vulkan headers have no VP9 decode
 * leaves this file empty.
 *
 * The stream's side is libmedia's VP9 parse (vp9-header.h): a packet is cut
 * into its frames, and each frame's header gives the arguments of its decode
 * and keeps the eight reference slots.  A VP9 slot names one of the
 * context's image slots; the decoder holds a picture for each image slot that
 * a VP9 slot names, so a later frame can show it again.  Each frame is
 * decoded and completed before the next header is read, since the next one
 * depends on it, and the frames to be shown come out one at a time in the
 * order decoded, each with its packet's time.
 *
 * After a damaged or failed frame the references are gone, and nothing is
 * decoded before the next key frame.  A device that stops is opened again
 * once.
 */

#include "vp9-header.h"
#include "userland/desktop/libmedia/media-private.h"
#include "userland/desktop/libmedia/video/vkvideo-runtime.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if defined(VK_KHR_video_decode_vp9)

/* The most image slots a context has (vkvideo-runtime.c). */
#define VP9VK_SLOTS		MEDIA_GPU_SLOTS

/* A context's coded size is a multiple of this. */
#define VP9VK_ALIGN		8U

/* The frames lost in a row after which the stream is given up. */
#define VP9VK_MAX_LOST		8U

/* The pictures a pool keeps past the references and those in flight. */
#define VP9VK_POOL_SPARE	4U

/* The coded size of the context that asks whether the device decodes VP9 at all. */
#define VP9VK_PROBE_SIZE	64U

/* What a step of the decode did: went on to the next frame, made a picture to show, or found no image slot free. */
#define VP9VK_NEXT		0
#define VP9VK_SHOWN		1
#define VP9VK_WAIT		2

/* The levels a container names, in the order of StdVideoVP9Level. */
#define VP9VK_LEVELS		14U

/*
 * One decoder of a VP9 track.  Its first member, MEDIA_CODEC_VP9, tells
 * vkvideo.c which codec's decoder it is.  It lives from open to close; the
 * context and pool are made anew for a larger key frame and after the device
 * stops.
 */
struct vp9vk_decoder {
	unsigned codec;

	/* The context, its pool, its shape and its image slots. */
	struct vkvideo_runtime *runtime;
	struct media_picture_pool *pool;
	unsigned gpu_hold;
	struct vkvideo_shape shape;
	uint32_t slots;

	/* What the stream carries, and the header of the frame at hand. */
	struct media_vp9_stream stream;
	struct media_vp9_frame frame;

	/* A copy of the packet, its frames and the next one to decode. */
	unsigned char *packet;
	size_t packet_size;
	size_t packet_room;
	struct media_vp9_piece pieces[MEDIA_VP9_FRAMES];
	unsigned piece_count;
	unsigned piece;
	int64_t packet_time;

	/*
	 * By image slot: the picture a VP9 slot names (the decoder's reference,
	 * NULL when none does) and the coded size it was decoded at.  active is
	 * the slots the session holds active.
	 */
	struct media_picture *slot_picture[VP9VK_SLOTS];
	struct vkvideo_extent extent[VP9VK_SLOTS];
	uint32_t active;

	/* The picture given out, until the next receive. */
	struct media_picture *current;

	/*
	 * waiting: only a key frame is taken.  reset: the next decode resets the
	 * session.  lost: the frames lost since one was shown.  reopened: the
	 * device has stopped once.  decoded: a frame was decoded since open or
	 * flush.
	 */
	int waiting;
	int reset;
	unsigned lost;
	int reopened;
	int decoded;
	int draining;
	int failed;

	/* What the container says of the pictures. */
	uint32_t track_width;
	uint32_t track_height;
	uint32_t aspect_num;
	uint32_t aspect_den;
	unsigned colour;
	int full_range;
	uint32_t level;
};

/*
 * The level numbers a container names (ten times the level), in the order of
 * StdVideoVP9Level.
 *
 * Values referenced: VP Codec ISO Media File Format Binding v1.0 (the level
 * field) and WebM Container Guidelines (VP9 Codec Feature Metadata).
 */
static const unsigned vp9vk_levels[VP9VK_LEVELS] = { 10U, 11U, 20U, 21U, 30U, 31U, 40U, 41U, 50U, 51U, 52U, 60U, 61U, 62U };

static int vp9vk_load(void);
static const char *vp9vk_reason(void);
static int vp9vk_open(const struct media_track *track, void **result);
static const char *vp9vk_name(const void *state);
static int vp9vk_send(void *state, const struct media_packet *packet);
static int vp9vk_receive(void *state, int64_t *time_us);
static void *vp9vk_picture(void *state);
static size_t vp9vk_sound(void *state, int16_t *samples, size_t capacity, uint32_t rate);
static void vp9vk_flush(void *state);
static void vp9vk_close(void *state);
static int vp9vk_gpu_hold(void *state, unsigned hold);
static int vp9vk_room(const void *state);
static void vp9vk_gpu_info(const void *state, unsigned *hold, int *gpu);
static void vp9vk_colour(struct vp9vk_decoder *decoder, const struct media_track *track);
static int vp9vk_private(struct vp9vk_decoder *decoder, const unsigned char *data, size_t size);
static uint32_t vp9vk_level(unsigned number);
static int vp9vk_probe(struct vp9vk_decoder *decoder);
static void vp9vk_shape(const struct vp9vk_decoder *decoder, uint32_t width, uint32_t height, struct vkvideo_shape *shape);
static int vp9vk_build(const struct vp9vk_decoder *decoder, const struct vkvideo_shape *shape, struct vkvideo_runtime **runtime, struct media_picture_pool **pool);
static int vp9vk_configure(struct vp9vk_decoder *decoder, uint32_t width, uint32_t height);
static void vp9vk_release(struct vp9vk_decoder *decoder);
static void vp9vk_forget(struct vp9vk_decoder *decoder);
static int vp9vk_lose(struct vp9vk_decoder *decoder, int failed_decode);
static int vp9vk_reopen(struct vp9vk_decoder *decoder);
static int vp9vk_copy(struct vp9vk_decoder *decoder, const unsigned char *data, size_t size);
static int vp9vk_first(struct vp9vk_decoder *decoder);
static int vp9vk_fits(const struct vp9vk_decoder *decoder);
static int vp9vk_admit(struct vp9vk_decoder *decoder);
static uint32_t vp9vk_kept(const struct vp9vk_decoder *decoder);
static int vp9vk_free_slot(const struct vp9vk_decoder *decoder, uint32_t kept, uint32_t *slot);
static int vp9vk_step(struct vp9vk_decoder *decoder);
static int vp9vk_decode(struct vp9vk_decoder *decoder, uint32_t slot, uint32_t kept, struct media_picture **result);
static void vp9vk_picture_info(const struct media_vp9_frame *frame, StdVideoDecodeVP9PictureInfo *info, StdVideoVP9ColorConfig *color, StdVideoVP9LoopFilter *loop, StdVideoVP9Segmentation *segmentation);
static void vp9vk_show_info(const struct vp9vk_decoder *decoder, struct media_picture *picture);
static int vp9vk_advance(struct vp9vk_decoder *decoder, uint32_t slot, uint32_t kept, struct media_picture *picture);
static int vp9vk_problem(int error);

/*
 * The native VP9 operations, which media_vkvideo_ops (vkvideo.c) calls for a
 * VP9 track: the same picture operations as the other codecs' back ends.
 */
const struct media_decoder_ops media_vkvideo_vp9_ops = {
	"vulkan-video", vp9vk_load, vp9vk_reason, vp9vk_open, vp9vk_name,
	vp9vk_send, vp9vk_receive, vp9vk_picture, vp9vk_sound,
	vp9vk_flush, vp9vk_close, media_picture_unref, media_picture_size,
	media_picture_scale, media_picture_scaler_free, NULL, NULL, media_picture_aspect,
	media_picture_gpu, NULL, vp9vk_gpu_hold, vp9vk_room, vp9vk_gpu_info, NULL};

/* Built-in dispatch is available; device and profile admission belong to opening a track. */
static int
vp9vk_load(
	void)
{
	return 0;
}

/* Native video reports its reason with a typed admission result for each track. */
static const char *
vp9vk_reason(
	void)
{
	return "";
}

/*
 * Opens a VP9 track: the container's codec record read, then a context of
 * the track's size made (the device's admission of VP9 at that size), or
 * without a size a small one made and closed again (its admission of VP9 at
 * all).
 */
static int
vp9vk_open(
	const struct media_track *track,
	void **result)
{
	struct vp9vk_decoder *decoder;
	int error;

	/* Another codec is a normal backend-selection refusal. */
	*result = NULL;
	if (track->codec != MEDIA_CODEC_VP9)
		return MEDIA_PROBLEM_FORMAT;
	decoder = calloc(1U, sizeof(*decoder));
	if (decoder == NULL)
		return ENOMEM;

	/* A new decoder takes nothing before a key frame, which resets the session. */
	decoder->codec = MEDIA_CODEC_VP9;
	decoder->gpu_hold = media_decoder_gpu_hold();
	decoder->waiting = 1;
	decoder->reset = 1;
	decoder->track_width = track->width;
	decoder->track_height = track->height;
	vp9vk_colour(decoder, track);

	/* The container's profile, level and bit depth. */
	error = vp9vk_private(decoder, track->private_data, track->private_size);
	if (error != 0) {
		vp9vk_close(decoder);
		return error;
	}

	/* The context of the track's size, or only the device's admission of VP9. */
	if (track->width != 0U && track->height != 0U) {
		error = vp9vk_configure(decoder, track->width, track->height);
	} else {
		error = vp9vk_probe(decoder);
	}

	/* A device that does not take the track refuses it. */
	if (error != 0) {
		error = vp9vk_problem(error);
		vp9vk_close(decoder);
		return error;
	}

	/* Succeeded: the device admits the track. */
	*result = decoder;
	return 0;
}

/* Identifies the codec, apart from the back end's name. */
static const char *
vp9vk_name(
	const void *state)
{
	(void)state;
	return "vp9";
}

/*
 * Takes one packet: a copy of it cut into its frames, which receive decodes
 * (EAGAIN until it has).  NULL starts the drain.  Before the first decode,
 * a key frame the device does not take is refused here, so that another back
 * end may take the stream.
 */
static int
vp9vk_send(
	void *state,
	const struct media_packet *packet)
{
	struct vp9vk_decoder *decoder;
	int error;

	/* A packet's frames are decoded before the next packet's bytes replace them. */
	decoder = state;
	if (decoder->failed != 0)
		return decoder->failed;
	if (decoder->piece < decoder->piece_count)
		return EAGAIN;
	if (packet == NULL) {
		decoder->draining = 1;
		return 0;
	}
	if (decoder->draining)
		return EINVAL;

	/* The packet's copy, which the frames are read from. */
	error = vp9vk_copy(decoder, packet->data, packet->size);
	if (error != 0)
		return error;
	decoder->packet_time = packet->pts_us;
	decoder->piece = 0U;

	/* Its frames; a damaged index loses the references. */
	error = media_vp9_split(decoder->packet, decoder->packet_size, decoder->pieces, &decoder->piece_count);
	if (error != 0) {
		decoder->piece_count = 0U;
		decoder->failed = vp9vk_lose(decoder, 0);
		return 0;
	}

	/* The first key frame is admitted before the packet is accepted. */
	error = vp9vk_first(decoder);
	if (error != 0) {
		decoder->piece_count = 0U;
		return error;
	}

	/* Succeeded: the packet's frames are decoded by receive. */
	return 0;
}

/*
 * Gives the next picture to be shown: 1 with its time, 0 when another packet
 * is needed (or the drain ended, or every image slot is in use), or a
 * negative errno.
 */
static int
vp9vk_receive(
	void *state,
	int64_t *time_us)
{
	struct vp9vk_decoder *decoder;
	int outcome;

	/* The previous receive's picture is let go. */
	decoder = state;
	if (decoder->current != NULL) {
		media_picture_unref(decoder->current);
		decoder->current = NULL;
	}

	/* A decoding error stays until a flush. */
	if (decoder->failed != 0)
		return -decoder->failed;

	/* The packet's frames, one at a time, until one is to be shown. */
	while (decoder->piece < decoder->piece_count) {
		outcome = vp9vk_step(decoder);
		if (outcome < 0) {
			decoder->failed = -outcome;
			return outcome;
		}

		/* A frame to be shown carries its packet's time. */
		if (outcome == VP9VK_SHOWN) {
			*time_us = decoder->packet_time;
			return 1;
		}

		/* The program frees a picture before the frame can be decoded. */
		if (outcome == VP9VK_WAIT)
			return 0;
	}

	/* The packet has no more pictures. */
	return 0;
}

/* Gives the current picture to the caller, who holds it apart from the next receive. */
static void *
vp9vk_picture(
	void *state)
{
	struct vp9vk_decoder *decoder;

	decoder = state;
	if (decoder->current == NULL)
		return NULL;
	media_picture_ref(decoder->current);
	return decoder->current;
}

/* VP9 video has no sound. */
static size_t
vp9vk_sound(
	void *state,
	int16_t *samples,
	size_t capacity,
	uint32_t rate)
{
	(void)state;
	(void)samples;
	(void)capacity;
	(void)rate;
	return 0U;
}

/* A seek: the pictures in flight retire, every picture goes, the decoder waits for a key frame. */
static void
vp9vk_flush(
	void *state)
{
	struct vp9vk_decoder *decoder;

	/* The pictures and the references go. */
	decoder = state;
	if (decoder->runtime != NULL)
		media_vkvideo_runtime_discard(decoder->runtime);
	if (decoder->current != NULL) {
		media_picture_unref(decoder->current);
		decoder->current = NULL;
	}
	vp9vk_forget(decoder);
	if (decoder->runtime != NULL)
		media_vkvideo_runtime_reset(decoder->runtime);

	/* The stream starts again; a device that stopped once stays counted. */
	decoder->piece_count = 0U;
	decoder->piece = 0U;
	decoder->lost = 0U;
	decoder->decoded = 0;
	decoder->draining = 0;
	decoder->failed = 0;
}

/* Closes the decoder: the context retires before the pictures and the pool go. */
static void
vp9vk_close(
	void *state)
{
	struct vp9vk_decoder *decoder;

	decoder = state;
	if (decoder == NULL)
		return;
	vp9vk_release(decoder);
	if (decoder->current != NULL)
		media_picture_unref(decoder->current);
	free(decoder->packet);
	free(decoder);
}

/*
 * Gives the decoder the pictures the program keeps at once (media-private.h);
 * a context already made for another number is made again for it.
 */
static int
vp9vk_gpu_hold(
	void *state,
	unsigned hold)
{
	struct vp9vk_decoder *decoder;
	int error;

	/* The same number: nothing to remake. */
	decoder = state;
	if (hold == decoder->gpu_hold)
		return 0;
	decoder->gpu_hold = hold;

	/* No context yet: the first key frame makes it with the new number. */
	if (decoder->runtime == NULL)
		return 0;

	/* The context again, of the same size. */
	error = vp9vk_configure(decoder, decoder->shape.width, decoder->shape.height);
	if (error != 0)
		return vp9vk_problem(error);

	/* Succeeded: the context holds the new number. */
	return 0;
}

/*
 * Tells whether the next frame can be decoded now.  A context that reads its
 * pictures back, or none yet, has room always; a packet with frames left is
 * receive's to go on with.
 */
static int
vp9vk_room(
	const void *state)
{
	const struct vp9vk_decoder *decoder;
	uint32_t slot;
	uint32_t kept;
	int found;

	/* A decoder without a context that holds pictures has no slot to run out of. */
	decoder = state;
	if (decoder->runtime == NULL || !media_vkvideo_runtime_gpu(decoder->runtime))
		return 1;
	if (decoder->piece < decoder->piece_count)
		return 1;

	/* An image slot that no reference names and no one reads. */
	kept = vp9vk_kept(decoder);
	found = vp9vk_free_slot(decoder, kept, &slot);
	return found;
}

/* Reports the pictures the GPU holds of the decoder (media-private.h). */
static void
vp9vk_gpu_info(
	const void *state,
	unsigned *hold,
	int *gpu)
{
	const struct vp9vk_decoder *decoder;

	/* The context's, when there is one. */
	decoder = state;
	*hold = 0U;
	*gpu = 0;
	if (decoder->runtime == NULL)
		return;
	*gpu = media_vkvideo_runtime_gpu(decoder->runtime);
	*hold = media_vkvideo_runtime_hold(decoder->runtime);
}

/* Takes the colour and aspect the container gives the pictures, or the usual ones of their size. */
static void
vp9vk_colour(
	struct vp9vk_decoder *decoder,
	const struct media_track *track)
{
	/* The shape of the samples and the range. */
	decoder->aspect_num = track->aspect_num;
	decoder->aspect_den = track->aspect_den;
	decoder->full_range = track->full_range;

	/* Without the container's matrix, large pictures are BT.709 and small ones BT.601. */
	decoder->colour = MEDIA_COLOUR_601;
	if (track->width >= 1280U || track->height > 576U)
		decoder->colour = MEDIA_COLOUR_709;
	if (track->colour_present) {
		if (track->colour_matrix == 1U)
			decoder->colour = MEDIA_COLOUR_709;
		else if (track->colour_matrix == 9U || track->colour_matrix == 10U)
			decoder->colour = MEDIA_COLOUR_2020;
		else
			decoder->colour = MEDIA_COLOUR_601;
	}
}

/*
 * Reads the container's codec record, MP4's vpcC box or WebM's
 * CodecPrivate: its level, and MEDIA_PROBLEM_PROFILE for another profile
 * than 0 or another bit depth than 8.  A record that says nothing leaves
 * the frames to say.
 *
 * Values referenced: VP Codec ISO Media File Format Binding v1.0 (the
 * VPCodecConfigurationBox) and WebM Container Guidelines (VP9 Codec Feature
 * Metadata).
 */
static int
vp9vk_private(
	struct vp9vk_decoder *decoder,
	const unsigned char *data,
	size_t size)
{
	unsigned profile;
	unsigned level;
	unsigned depth;
	unsigned feature;
	size_t length;
	size_t at;

	/* The values of profile 0 until the record says others. */
	profile = 0U;
	level = 0U;
	depth = 8U;

	/* The box starts with version 1 and flags 0; the CodecPrivate with a feature's number and length. */
	if (size >= 2U && data[0] == 1U && data[1] == 0U) {
		if (size >= 8U) {
			profile = data[4];
			level = data[5];
			depth = (unsigned)data[6] >> 4;
		}
	} else {
		/* Each feature's number, length and value. */
		for (at = 0U;
		     size - at >= 2U;
		     at += 2U + length) {
			feature = data[at];
			length = data[at + 1U];
			if (length > size - at - 2U)
				break;

			/* The three features of one byte. */
			if (length != 1U)
				continue;
			if (feature == 1U)
				profile = data[at + 2U];
			else if (feature == 2U)
				level = data[at + 2U];
			else if (feature == 3U)
				depth = data[at + 2U];
		}
	}

	/* Only profile 0 at 8 bits is decoded. */
	if (profile != 0U || depth != 8U)
		return MEDIA_PROBLEM_PROFILE;

	/* Succeeded: the level the context is asked for. */
	decoder->level = vp9vk_level(level);
	return 0;
}

/* Reports the StdVideoVP9Level of a container's level number, level 1.0's when it names none. */
static uint32_t
vp9vk_level(
	unsigned number)
{
	uint32_t index;

	/* The table's order is the enumeration's. */
	for (index = 0U; index < VP9VK_LEVELS; index++) {
		if (vp9vk_levels[index] == number)
			return index;
	}

	/* A level not named asks nothing of the device. */
	return 0U;
}

/* Asks whether the device decodes VP9 at all, with a small context made and closed. */
static int
vp9vk_probe(
	struct vp9vk_decoder *decoder)
{
	struct vkvideo_shape shape;
	struct vkvideo_runtime *runtime;
	int error;

	/* A context of a small size, its pictures read back. */
	vp9vk_shape(decoder, VP9VK_PROBE_SIZE, VP9VK_PROBE_SIZE, &shape);
	error = media_vkvideo_runtime_open_vp9(&shape, 0U, &runtime);
	if (error != 0)
		return error;
	media_vkvideo_runtime_close(runtime);

	/* Succeeded: the device decodes VP9. */
	return 0;
}

/*
 * The context's shape for frames of a size: profile 0, the level, a coded
 * size that holds both the track's and the frame's, rounded up, the eight
 * references kept and the three a frame uses.
 */
static void
vp9vk_shape(
	const struct vp9vk_decoder *decoder,
	uint32_t width,
	uint32_t height,
	struct vkvideo_shape *shape)
{
	/* The larger of the two sizes. */
	if (decoder->track_width > width)
		width = decoder->track_width;
	if (decoder->track_height > height)
		height = decoder->track_height;

	/* The shape the device must take. */
	memset(shape, 0, sizeof(*shape));
	shape->codec = VKVIDEO_VP9;
	shape->profile = (uint32_t)STD_VIDEO_VP9_PROFILE_0;
	shape->level = decoder->level;
	shape->width = (width + VP9VK_ALIGN - 1U) / VP9VK_ALIGN * VP9VK_ALIGN;
	shape->height = (height + VP9VK_ALIGN - 1U) / VP9VK_ALIGN * VP9VK_ALIGN;
	shape->references = MEDIA_VP9_SLOTS;
	shape->active = MEDIA_VP9_REFERENCES;
}

/* Makes a context of a shape and the pool of its pictures: 0 or an errno value. */
static int
vp9vk_build(
	const struct vp9vk_decoder *decoder,
	const struct vkvideo_shape *shape,
	struct vkvideo_runtime **runtime,
	struct media_picture_pool **pool)
{
	unsigned pictures;
	uint32_t flights;
	int gpu;
	int error;

	/* The context, which the device admits or refuses. */
	error = media_vkvideo_runtime_open_vp9(shape, decoder->gpu_hold, runtime);
	if (error == MEDIA_PROBLEM_DEVICE)
		return ENODEV;
	if (error == MEDIA_PROBLEM_PROFILE)
		return ENOTSUP;
	if (error == MEDIA_PROBLEM_BUSY)
		return EBUSY;
	if (error != 0)
		return error;

	/* The pool: the references, the pictures in flight and a few more. */
	flights = media_vkvideo_runtime_flights(*runtime);
	gpu = media_vkvideo_runtime_gpu(*runtime);
	pictures = shape->references + VP9VK_POOL_SPARE + flights;
	if (gpu)
		*pool = media_picture_pool_create_gpu(shape->width, shape->height, pictures);
	else
		*pool = media_picture_pool_create(shape->width, shape->height, pictures);
	if (*pool == NULL) {
		media_vkvideo_runtime_close(*runtime);
		*runtime = NULL;
		return ENOMEM;
	}

	/* Succeeded: a context and its pictures' pool. */
	return 0;
}

/* Makes the context for frames of a size, in place of the one before: 0, or an errno value that leaves the old one. */
static int
vp9vk_configure(
	struct vp9vk_decoder *decoder,
	uint32_t width,
	uint32_t height)
{
	struct vkvideo_shape shape;
	struct vkvideo_runtime *runtime;
	struct media_picture_pool *pool;
	int error;

	/* The new context first. */
	vp9vk_shape(decoder, width, height, &shape);
	error = vp9vk_build(decoder, &shape, &runtime, &pool);
	if (error != 0)
		return error;

	/* The old one and its references go. */
	vp9vk_release(decoder);
	decoder->runtime = runtime;
	decoder->pool = pool;
	decoder->shape = shape;
	decoder->slots = media_vkvideo_runtime_slots(runtime);

	/* Succeeded: a context without references, reset by its first decode. */
	return 0;
}

/* Closes the context and its pool, if there is one, after its pictures and references went. */
static void
vp9vk_release(
	struct vp9vk_decoder *decoder)
{
	if (decoder->runtime != NULL)
		media_vkvideo_runtime_discard(decoder->runtime);
	vp9vk_forget(decoder);
	media_vkvideo_runtime_close(decoder->runtime);
	media_picture_pool_close(decoder->pool);
	decoder->runtime = NULL;
	decoder->pool = NULL;
	decoder->slots = 0U;
}

/* Lets go of the references: nothing is decoded before the next key frame, which resets the session. */
static void
vp9vk_forget(
	struct vp9vk_decoder *decoder)
{
	unsigned index;

	/* The pictures the VP9 slots named. */
	for (index = 0U; index < VP9VK_SLOTS; index++) {
		if (decoder->slot_picture[index] != NULL)
			media_picture_unref(decoder->slot_picture[index]);
		decoder->slot_picture[index] = NULL;
	}

	/* The stream starts from a key frame. */
	media_vp9_stream_reset(&decoder->stream);
	decoder->active = 0U;
	decoder->waiting = 1;
	decoder->reset = 1;
}

/*
 * A frame that cannot be decoded: the references go.  It counts as lost
 * when a key frame was not being waited for already, or when its decode
 * failed.  Returns 0, or EIO after too many in a row.
 */
static int
vp9vk_lose(
	struct vp9vk_decoder *decoder,
	int failed_decode)
{
	int counted;

	/* Frames passed over while waiting for a key frame are not new losses. */
	counted = 0;
	if (!decoder->waiting || failed_decode)
		counted = 1;
	vp9vk_forget(decoder);
	if (counted)
		decoder->lost++;

	/* A stream that keeps failing is not sent on to the device. */
	if (decoder->lost >= VP9VK_MAX_LOST)
		return EIO;

	/* Succeeded: the next key frame recovers. */
	return 0;
}

/*
 * The device stopped or was lost: once, the context is closed and made again
 * with the same shape, and the frame is lost.  Returns 0, or EIO the second
 * time or when it cannot be made.
 */
static int
vp9vk_reopen(
	struct vp9vk_decoder *decoder)
{
	struct vkvideo_runtime *runtime;
	struct media_picture_pool *pool;
	int error;

	/* Only once. */
	if (decoder->reopened)
		return EIO;
	decoder->reopened = 1;

	/* The old context goes before the new one is asked for. */
	vp9vk_release(decoder);
	error = vp9vk_build(decoder, &decoder->shape, &runtime, &pool);
	if (error != 0)
		return EIO;
	decoder->runtime = runtime;
	decoder->pool = pool;
	decoder->slots = media_vkvideo_runtime_slots(runtime);

	/* The frame is lost as a failed decode. */
	error = vp9vk_lose(decoder, 1);
	if (error != 0)
		return error;

	/* Succeeded: a new context waits for a key frame. */
	return 0;
}

/* Keeps a copy of a packet, whose frames are read after send returns. */
static int
vp9vk_copy(
	struct vp9vk_decoder *decoder,
	const unsigned char *data,
	size_t size)
{
	unsigned char *grown;

	/* Grows the copy's room for a larger packet. */
	if (size > decoder->packet_room) {
		grown = realloc(decoder->packet, size);
		if (grown == NULL)
			return ENOMEM;
		decoder->packet = grown;
		decoder->packet_room = size;
	}

	/* The bytes. */
	if (size != 0U)
		memcpy(decoder->packet, data, size);
	decoder->packet_size = size;

	/* Succeeded: the packet is the decoder's. */
	return 0;
}

/*
 * Before the first decode, admits a packet that starts with a key frame: a
 * refusal goes to send, which lets another back end take the stream.  Other
 * frames and damaged headers are left to receive.
 */
static int
vp9vk_first(
	struct vp9vk_decoder *decoder)
{
	const struct media_vp9_piece *piece;
	int error;

	/* Only before the first decode. */
	if (decoder->decoded || decoder->piece_count == 0U)
		return 0;

	/* The first frame's header. */
	piece = &decoder->pieces[0];
	error = media_vp9_header_read(&decoder->stream, decoder->packet + piece->offset, piece->size, &decoder->frame);
	if (error != 0 || !decoder->frame.key)
		return 0;

	/* The key frame's format and size. */
	error = vp9vk_admit(decoder);
	if (error != 0) {
		decoder->failed = error;
		return error;
	}

	/* Succeeded: the stream is taken. */
	return 0;
}

/* Reports whether the frame at hand fits the context's coded size. */
static int
vp9vk_fits(
	const struct vp9vk_decoder *decoder)
{
	if (decoder->runtime == NULL)
		return 0;
	if (decoder->frame.width > decoder->shape.width)
		return 0;
	if (decoder->frame.height > decoder->shape.height)
		return 0;
	return 1;
}

/*
 * Admits the frame at hand: ENOTSUP for another profile or bit depth, and a
 * new context for one that does not fit.  Returns 0 or an errno value.
 */
static int
vp9vk_admit(
	struct vp9vk_decoder *decoder)
{
	int fits;
	int error;

	/* Only profile 0 at 8 bits is decoded. */
	if (decoder->frame.profile != 0U || decoder->frame.bit_depth != 8U)
		return ENOTSUP;

	/* A context that holds the frame stays. */
	fits = vp9vk_fits(decoder);
	if (fits)
		return 0;

	/* A larger one. */
	error = vp9vk_configure(decoder, decoder->frame.width, decoder->frame.height);
	if (error != 0)
		return error;

	/* Succeeded: the frame has a context. */
	return 0;
}

/* Reports the image slots the VP9 slots name, as a mask. */
static uint32_t
vp9vk_kept(
	const struct vp9vk_decoder *decoder)
{
	uint32_t kept;
	unsigned index;

	/* Each VP9 slot with a picture. */
	kept = 0U;
	for (index = 0U; index < MEDIA_VP9_SLOTS; index++) {
		if (decoder->stream.slots[index].present)
			kept |= 1U << decoder->stream.slots[index].picture;
	}

	/* The mask of the references. */
	return kept;
}

/* Finds the lowest image slot that no reference names and no picture uses: 1 with *slot, or 0. */
static int
vp9vk_free_slot(
	const struct vp9vk_decoder *decoder,
	uint32_t kept,
	uint32_t *slot)
{
	uint32_t taken;
	uint32_t index;

	/* The references, the pictures in flight and those the program holds. */
	taken = media_vkvideo_runtime_busy(decoder->runtime) | kept;

	/* The first of the context's slots outside them. */
	for (index = 0U; index < decoder->slots && index < VP9VK_SLOTS; index++) {
		if ((taken & (1U << index)) == 0U) {
			*slot = index;
			return 1;
		}
	}

	/* Every slot is in use. */
	return 0;
}

/*
 * One step of the decode: the next frame's header read, then the frame
 * passed over, a slot's picture shown again, or the frame decoded into a free
 * image slot.  Returns VP9VK_NEXT, VP9VK_SHOWN with the picture current,
 * VP9VK_WAIT when no image slot is free (the frame stays next), or a
 * negative errno value.
 */
static int
vp9vk_step(
	struct vp9vk_decoder *decoder)
{
	const struct media_vp9_piece *piece;
	const struct media_vp9_frame *frame;
	struct media_picture *picture;
	uint32_t slot;
	uint32_t kept;
	int found;
	int fits;
	int shown;
	int error;

	/* The frame's header; damaged bytes and missing references lose the stream's place. */
	piece = &decoder->pieces[decoder->piece];
	frame = &decoder->frame;
	error = media_vp9_header_read(&decoder->stream, decoder->packet + piece->offset, piece->size, &decoder->frame);
	if (error != 0) {
		decoder->piece++;
		error = vp9vk_lose(decoder, 0);
		if (error != 0)
			return -error;
		return VP9VK_NEXT;
	}

	/* Only a key frame starts again. */
	if (decoder->waiting && !frame->key) {
		decoder->piece++;
		return VP9VK_NEXT;
	}

	/* A slot's picture shown again, without a decode. */
	if (frame->show_existing) {
		picture = decoder->slot_picture[decoder->stream.slots[frame->show_slot].picture];
		media_picture_ref(picture);
		decoder->current = picture;
		decoder->piece++;
		return VP9VK_SHOWN;
	}

	/* An inter frame larger than the context cannot take its references into a new one. */
	fits = vp9vk_fits(decoder);
	if (!frame->key && !fits) {
		decoder->piece++;
		error = vp9vk_lose(decoder, 0);
		if (error != 0)
			return -error;
		return VP9VK_NEXT;
	}

	/* The frame's format, and a context that holds it. */
	error = vp9vk_admit(decoder);
	if (error != 0)
		return -error;

	/* A free image slot, or the frame waits for one. */
	kept = vp9vk_kept(decoder);
	found = vp9vk_free_slot(decoder, kept, &slot);
	if (!found)
		return VP9VK_WAIT;

	/* The decode. */
	error = vp9vk_decode(decoder, slot, kept, &picture);
	decoder->piece++;
	if (error == ENOMEM)
		return -ENOMEM;

	/* A frame the driver refused or failed to decode is lost. */
	if (error == EBADMSG || error == EINVAL) {
		error = vp9vk_lose(decoder, 1);
		if (error != 0)
			return -error;
		return VP9VK_NEXT;
	}

	/* Anything else means the device stopped. */
	if (error != 0) {
		error = vp9vk_reopen(decoder);
		if (error != 0)
			return -error;
		return VP9VK_NEXT;
	}

	/* The frame joins the references, and is shown or not. */
	shown = vp9vk_advance(decoder, slot, kept, picture);
	if (!shown)
		return VP9VK_NEXT;
	return VP9VK_SHOWN;
}

/*
 * Decodes the frame at hand into an image slot and waits for it.  Returns 0
 * with *result the picture (the caller's reference), or the error of the
 * pool, the submission or the completion.
 */
static int
vp9vk_decode(
	struct vp9vk_decoder *decoder,
	uint32_t slot,
	uint32_t kept,
	struct media_picture **result)
{
	StdVideoDecodeVP9PictureInfo info;
	StdVideoVP9ColorConfig color;
	StdVideoVP9LoopFilter loop;
	StdVideoVP9Segmentation segmentation;
	const struct media_vp9_frame *frame;
	const struct media_vp9_piece *piece;
	struct media_picture *output;
	struct vkvideo_job job;
	int32_t references[MEDIA_VP9_REFERENCES];
	int32_t deactivate[VP9VK_SLOTS];
	uint32_t ticket;
	uint32_t index;
	unsigned reference_count;
	unsigned other;
	unsigned deactivate_count;
	unsigned name;
	int listed;
	int error;

	/* The pool's picture, with what is shown with it. */
	frame = &decoder->frame;
	piece = &decoder->pieces[decoder->piece];
	output = media_picture_pool_get(decoder->pool);
	if (output == NULL)
		return ENOMEM;
	vp9vk_show_info(decoder, output);

	/* The image slots of last, golden and altref; a frame that predicts from none has none. */
	memset(&job, 0, sizeof(job));
	reference_count = 0U;
	for (name = 0U; name < MEDIA_VP9_REFERENCES; name++) {
		job.names[name] = -1;
		if (frame->key || frame->intra_only)
			continue;
		job.names[name] = (int32_t)decoder->stream.slots[frame->reference[name]].picture;

		/* Each image once, though two names may share it. */
		listed = 0;
		for (other = 0U; other < reference_count; other++) {
			if (references[other] == job.names[name])
				listed = 1;
		}
		if (!listed) {
			references[reference_count] = job.names[name];
			reference_count++;
		}
	}

	/* The session lets go of the active slots that no VP9 slot names any longer (a reset: none is active). */
	if (decoder->reset)
		decoder->active = 0U;
	deactivate_count = 0U;
	for (index = 0U; index < decoder->slots && index < VP9VK_SLOTS; index++) {
		if ((decoder->active & ~kept & (1U << index)) != 0U) {
			deactivate[deactivate_count] = (int32_t)index;
			deactivate_count++;
		}
	}

	/* The StdVideo records, and the frame as one slice sent as it is. */
	vp9vk_picture_info(frame, &info, &color, &loop, &segmentation);
	job.data = decoder->packet;
	job.slice_count = 1U;
	job.slice_offsets = &piece->offset;
	job.slice_sizes = &piece->size;
	job.setup = (int32_t)slot;
	job.reset = decoder->reset;
	job.reference_count = reference_count;
	job.references = references;
	job.deactivate_count = deactivate_count;
	job.deactivate = deactivate;
	job.picture_info = &info;
	job.width = frame->width;
	job.height = frame->height;
	job.time_us = decoder->packet_time;
	job.extents = decoder->extent;
	job.compressed_offset = (uint32_t)frame->header_size;
	job.tiles_offset = (uint32_t)(frame->header_size + frame->compressed_size);

	/* The decode, completed before the next header is read. */
	error = media_vkvideo_runtime_submit_vp9(decoder->runtime, &job, output, &ticket);
	if (error == 0)
		error = media_vkvideo_runtime_finish(decoder->runtime, ticket);
	if (error != 0) {
		media_picture_unref(output);
		return error;
	}

	/* Succeeded: the picture has its pixels, or holds its image. */
	*result = output;
	return 0;
}

/* Makes the StdVideo records of a frame's header: the picture, its colour, its loop filter and its segmentation. */
static void
vp9vk_picture_info(
	const struct media_vp9_frame *frame,
	StdVideoDecodeVP9PictureInfo *info,
	StdVideoVP9ColorConfig *color,
	StdVideoVP9LoopFilter *loop,
	StdVideoVP9Segmentation *segmentation)
{
	unsigned index;
	unsigned feature;

	/* The picture's flags. */
	memset(info, 0, sizeof(*info));
	info->flags.error_resilient_mode = (uint32_t)frame->error_resilient;
	info->flags.intra_only = 0U;
	if (!frame->key)
		info->flags.intra_only = (uint32_t)frame->intra_only;
	info->flags.allow_high_precision_mv = (uint32_t)frame->high_precision_mv;
	info->flags.refresh_frame_context = (uint32_t)frame->refresh_context;
	info->flags.frame_parallel_decoding_mode = (uint32_t)frame->parallel;
	info->flags.segmentation_enabled = (uint32_t)frame->segmentation;
	info->flags.show_frame = (uint32_t)frame->show;
	info->flags.UsePrevFrameMvs = (uint32_t)frame->previous_motion;

	/* Its profile, type, contexts and references' directions (bits of last, golden and altref). */
	info->profile = STD_VIDEO_VP9_PROFILE_0;
	info->frame_type = STD_VIDEO_VP9_FRAME_TYPE_NON_KEY;
	if (frame->key)
		info->frame_type = STD_VIDEO_VP9_FRAME_TYPE_KEY;
	info->frame_context_idx = (uint8_t)frame->context;
	info->reset_frame_context = (uint8_t)frame->reset_context;
	info->refresh_frame_flags = (uint8_t)frame->refresh;
	for (index = 1U; index < MEDIA_VP9_REFERENCE_KINDS; index++) {
		if (frame->sign_bias[index] != 0U)
			info->ref_frame_sign_bias_mask |= (uint8_t)(1U << index);
	}

	/* The filter (numbered the same), the quantizers and the tiles. */
	info->interpolation_filter = (StdVideoVP9InterpolationFilter)frame->filter;
	info->base_q_idx = (uint8_t)frame->quantizer;
	info->delta_q_y_dc = (int8_t)frame->delta_y_dc;
	info->delta_q_uv_dc = (int8_t)frame->delta_uv_dc;
	info->delta_q_uv_ac = (int8_t)frame->delta_uv_ac;
	info->tile_cols_log2 = (uint8_t)frame->tile_columns_log2;
	info->tile_rows_log2 = (uint8_t)frame->tile_rows_log2;

	/* The colour format. */
	memset(color, 0, sizeof(*color));
	color->flags.color_range = (uint32_t)frame->full_range;
	color->BitDepth = (uint8_t)frame->bit_depth;
	color->subsampling_x = (uint8_t)frame->subsampling_x;
	color->subsampling_y = (uint8_t)frame->subsampling_y;
	color->color_space = (StdVideoVP9ColorSpace)frame->color_space;
	info->pColorConfig = color;

	/* The loop filter. */
	memset(loop, 0, sizeof(*loop));
	loop->flags.loop_filter_delta_enabled = (uint32_t)frame->loop_delta;
	loop->flags.loop_filter_delta_update = (uint32_t)frame->loop_update;
	loop->loop_filter_level = (uint8_t)frame->loop_level;
	loop->loop_filter_sharpness = (uint8_t)frame->loop_sharpness;
	loop->update_ref_delta = (uint8_t)frame->loop_reference_update;
	for (index = 0U; index < MEDIA_VP9_REFERENCE_KINDS; index++)
		loop->loop_filter_ref_deltas[index] = (int8_t)frame->loop_reference[index];
	loop->update_mode_delta = (uint8_t)frame->loop_mode_update;
	for (index = 0U; index < MEDIA_VP9_MODES; index++)
		loop->loop_filter_mode_deltas[index] = (int8_t)frame->loop_mode[index];
	info->pLoopFilter = loop;

	/* The segmentation, only when it is on. */
	if (!frame->segmentation)
		return;
	memset(segmentation, 0, sizeof(*segmentation));
	segmentation->flags.segmentation_update_map = (uint32_t)frame->segment_update_map;
	segmentation->flags.segmentation_temporal_update = (uint32_t)frame->segment_temporal;
	segmentation->flags.segmentation_update_data = (uint32_t)frame->segment_update_data;
	segmentation->flags.segmentation_abs_or_delta_update = (uint32_t)frame->segment_absolute;
	for (index = 0U; index < MEDIA_VP9_TREE_PROBS; index++)
		segmentation->segmentation_tree_probs[index] = (uint8_t)frame->segment_tree[index];
	for (index = 0U; index < MEDIA_VP9_PREDICTION_PROBS; index++)
		segmentation->segmentation_pred_prob[index] = (uint8_t)frame->segment_prediction[index];
	for (index = 0U; index < MEDIA_VP9_SEGMENTS; index++) {
		segmentation->FeatureEnabled[index] = (uint8_t)frame->segment_enabled[index];
		for (feature = 0U; feature < MEDIA_VP9_FEATURES; feature++)
			segmentation->FeatureData[index][feature] = frame->segment_value[index][feature];
	}
	info->pSegmentation = segmentation;
}

/*
 * Sets what is shown with a pool's picture, which keeps the values of its
 * last use: the frame's size, the container's aspect, and the frame's colour
 * where it names one, else the container's.
 */
static void
vp9vk_show_info(
	const struct vp9vk_decoder *decoder,
	struct media_picture *picture)
{
	const struct media_vp9_frame *frame;

	/* The size of the frame itself. */
	frame = &decoder->frame;
	picture->width = frame->width;
	picture->height = frame->height;
	picture->aspect_num = decoder->aspect_num;
	picture->aspect_den = decoder->aspect_den;

	/* The colour space the frame names, when it names one. */
	switch (frame->color_space) {
	case STD_VIDEO_VP9_COLOR_SPACE_BT_601:
	case STD_VIDEO_VP9_COLOR_SPACE_SMPTE_170:
		picture->colour = MEDIA_COLOUR_601;
		break;
	case STD_VIDEO_VP9_COLOR_SPACE_BT_709:
	case STD_VIDEO_VP9_COLOR_SPACE_SMPTE_240:
		picture->colour = MEDIA_COLOUR_709;
		break;
	case STD_VIDEO_VP9_COLOR_SPACE_BT_2020:
		picture->colour = MEDIA_COLOUR_2020;
		break;
	default:
		picture->colour = decoder->colour;
		break;
	}

	/* An unknown colour space leaves the range to the container too. */
	picture->full_range = decoder->full_range;
	if (frame->color_space != STD_VIDEO_VP9_COLOR_SPACE_UNKNOWN)
		picture->full_range = frame->full_range;
}

/*
 * Takes a decoded frame into the stream: the pictures no slot names any
 * longer go, the frame's picture is held for the slots it refreshes, and the
 * session's active slots follow.  Returns 1 when the picture is shown (it is
 * current), else 0 with the picture let go.
 */
static int
vp9vk_advance(
	struct vp9vk_decoder *decoder,
	uint32_t slot,
	uint32_t kept,
	struct media_picture *picture)
{
	const struct media_vp9_frame *frame;
	uint32_t released[MEDIA_VP9_SLOTS];
	unsigned released_count;
	unsigned index;

	/* The image's size, for the frames that predict from it. */
	frame = &decoder->frame;
	decoder->extent[slot].width = frame->width;
	decoder->extent[slot].height = frame->height;

	/* The VP9 slots take the frame. */
	media_vp9_stream_advance(&decoder->stream, frame, slot, released, &released_count);
	for (index = 0U; index < released_count; index++) {
		media_picture_unref(decoder->slot_picture[released[index]]);
		decoder->slot_picture[released[index]] = NULL;
	}

	/* A picture in a slot stays for later frames; the session holds its slot active. */
	decoder->active = kept;
	if (frame->refresh != 0U) {
		media_picture_ref(picture);
		decoder->slot_picture[slot] = picture;
		decoder->active |= 1U << slot;
	}

	/* The stream is under way. */
	decoder->reset = 0;
	decoder->waiting = 0;
	decoder->decoded = 1;

	/* A hidden frame only feeds later ones. */
	if (!frame->show) {
		media_picture_unref(picture);
		return 0;
	}

	/* Succeeded: the picture is shown, and the losses in a row start again. */
	decoder->current = picture;
	decoder->lost = 0U;
	return 1;
}

/* The open's problem of an errno (MEDIA_PROBLEM_*), others as they are. */
static int
vp9vk_problem(
	int error)
{
	if (error == ENOMEM ||
	    error == MEDIA_PROBLEM_FORMAT ||
	    error == MEDIA_PROBLEM_DEVICE ||
	    error == MEDIA_PROBLEM_PROFILE ||
	    error == MEDIA_PROBLEM_BUSY)
		return error;
	if (error == ENOTSUP)
		return MEDIA_PROBLEM_PROFILE;
	if (error == EBUSY)
		return MEDIA_PROBLEM_BUSY;
	return MEDIA_PROBLEM_DEVICE;
}

#endif
