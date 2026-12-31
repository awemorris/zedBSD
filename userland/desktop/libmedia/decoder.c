/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libmedia's decoders (ws177-p031): the boundary between the programs and
 * the decoding back ends.  A track's decoder is opened by the first back
 * end of the table that takes its codec; the decoder, its pictures and
 * their scaler keep the back end that made them, and every call goes to
 * it. The native table contains standard Vulkan Video H.264, the software
 * H.264 decoder, original AAC-LC, MP3 and Opus reconstruction and PCM.  A back end that
 * refuses a stream after opening it is replaced by the next one that takes
 * the track (see media_decoder_send).
 */

#include "userland/desktop/libmedia/h264/h264sw-backend.h"
#include "userland/desktop/libmedia/video/vkvideo-runtime.h"
#include "media-private.h"

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* The most pictures kept from a back end that is replaced, while it is drained. */
#define DECODER_HELD_MAX 64U

/* The most rounds of receiving and sending the end of the stream that draining a back end takes. */
#define DECODER_DRAIN_ROUNDS 16U

/*
 * A picture drained from a back end that was replaced, waiting to be
 * received: the back end whose picture it is, the picture and its time.
 */
struct decoder_held {
	const struct media_decoder_ops *ops;
	void *picture;
	int64_t time_us;
};

/*
 * A track's decoder: the back end that opened it and that back end's
 * state, and what is needed to replace the back end when it refuses the
 * stream after opening.
 *
 * track: a copy of the track, its private data in private_data (owned).
 * index: the back end's place in the table.  accepted: the packets the back
 * end took since it was opened or the last flush.  dropping: 1 while the
 * packets are dropped until a key frame after a switch; dropped counts
 * them, and refusal is the error that caused the switch (reported when the
 * stream ends before a key frame).
 *
 * held and held_count: the pictures drained from replaced back ends, in
 * output order, which come out before the new back end's.  picked and
 * picked_ops: the held picture the last receive handed out (taken by
 * media_decoder_picture or freed by the next receive); picked_last is 1
 * when the last receive was of a held picture.
 *
 * deblock: the deblocking filter the program chose (MEDIA_DEBLOCK_*),
 * given again to a back end that takes over.
 *
 * gpu_given: 1 when the open gave the decoder its own number of pictures
 * the program keeps (MEDIA_DECODER_GPU_HOLD), gpu_hold: that number, given
 * again to a back end that takes over.
 */
struct media_decoder {
	const struct media_decoder_ops *ops;
	void *state;
	struct media_track track;
	unsigned char *private_data;
	size_t index;
	uint64_t accepted;
	int dropping;
	uint64_t dropped;
	int refusal;
	struct decoder_held held[DECODER_HELD_MAX];
	unsigned held_count;
	void *picked;
	const struct media_decoder_ops *picked_ops;
	int picked_last;
	unsigned deblock;
	struct media_threads threads;
	int threads_given;
	int gpu_given;
	unsigned gpu_hold;
};

/* The side of the square blocks a picture is turned in, so that the lines read and written stay in the cache. */
#define DECODER_TURN_BLOCK 16

/* The largest side a turned picture is scaled to. */
#define DECODER_TURN_SIDE_MAX 8192

/*
 * A scaler kept between a program's pictures: the back end whose pictures
 * it draws, and that back end's scaler (NULL until the first picture).
 * turned is where a turned picture is scaled as it is stored before it is
 * turned into the caller's pixels (turned_pixels of them, grown as needed
 * and freed with the scaler).
 */
struct media_scaler {
	const struct media_decoder_ops *ops;
	void *state;
	uint32_t *turned;
	size_t turned_pixels;
};

/*
 * The pictures a program keeps at once that it asked the GPU's decoders
 * for (media_decoder_gpu_pictures), or zero for pictures in the CPU's
 * memory.  The program sets it before opening its decoders; each decoder
 * reads it once, when it makes its context.
 */
static unsigned decoder_gpu_hold;

/*
 * The decoding back ends, tried in this order for each track (a back end
 * that cannot work, or does not take the codec, passes it on).
 */
static const struct media_decoder_ops *const decoder_backends[] = {
	&media_vkvideo_ops,
	&media_h264sw_ops,
	&media_aac_ops,
	&media_mp3_ops,
	&media_flac_ops,
	&media_opus_ops,
	&media_pcm_ops,
};

static int decoder_try(const struct media_track *track, const struct media_threads *threads, size_t start, size_t *index, void **state);
static int decoder_refusal(int status);
static int decoder_apply_hold(const struct media_decoder_ops *ops, void *state, unsigned hold);
static int decoder_switch(struct media_decoder *decoder, const struct media_packet *packet, int status, int *resend);
static void decoder_collect(struct media_decoder *decoder);
static void decoder_hold(struct media_decoder *decoder, const struct media_decoder_ops *ops, void *picture, int64_t time_us);
static void decoder_release(struct media_decoder *decoder);
static int decoder_scale_turned(const struct media_frame *frame, struct media_scaler *scaler, uint32_t *pixels, size_t stride, int width, int height);

/*
 * Reports built-in decoder availability without loading any optional software codec.
 * Track-specific GPU and profile capabilities are checked by media_decoder_open.
 */
int
media_codec_load(
	void)
{
	/* Succeeded: built-in codecs have no optional software-library prerequisite. */
	return 0;
}

/*
 * Reports no process-wide failure; native admission errors are returned for each track.
 */
const char *
media_codec_reason(
	void)
{
	/* Native capability problems belong to the selected track, not process startup. */
	return "";
}

/*
 * Answers what each codec of codecs can be decoded with: the hardware of
 * Vulkan Video (H.264, H.265, VP9) and libmedia's software decoders.
 * Returns 0 with every row answered, or EINVAL.
 */
int
media_codec_ask(
	struct media_codec_support *codecs,
	size_t count)
{
	size_t index;

	/* There are rows to answer. */
	if (codecs == NULL || count == 0U)
		return EINVAL;

	/* Each row before the devices are asked: a codec they are not asked about has no hardware, and only H.264 has a software decoder. */
	for (index = 0U; index < count; index++) {
		codecs[index].problem = ENOTSUP;
		codecs[index].width = 0U;
		codecs[index].height = 0U;
		codecs[index].software = 0;
		if (codecs[index].codec == MEDIA_CODEC_H264)
			codecs[index].software = 1;
	}

	/* What the devices of Vulkan Video say of the video codecs. */
	media_vkvideo_limits(codecs, count);

	/* Succeeded: every row is answered. */
	return 0;
}

/*
 * Asks whether the hardware decodes a codec and the largest coded size it
 * takes: 0 with the size, or a problem (MEDIA_PROBLEM_*) or errno value with
 * both sizes 0 (ENOTSUP for a codec the hardware is not asked about).
 */
int
media_codec_hardware(
	unsigned codec,
	uint32_t *width,
	uint32_t *height)
{
	struct media_codec_support support;
	int error;

	/* Both answers have somewhere to go. */
	if (width == NULL || height == NULL)
		return EINVAL;
	*width = 0U;
	*height = 0U;

	/* The one row of the codec. */
	memset(&support, 0, sizeof(support));
	support.codec = codec;
	error = media_codec_ask(&support, 1U);
	if (error != 0)
		return error;

	/* No hardware for it. */
	if (support.problem != 0)
		return support.problem;

	/* Succeeded: the hardware decodes the codec up to that size. */
	*width = support.width;
	*height = support.height;
	return 0;
}

/*
 * Opens a decoder for a track: the first back end that takes its codec.
 * A back end that cannot open it now (MEDIA_PROBLEM_DEVICE, _PROFILE or
 * _BUSY) passes it to the next one.  Returns 0, the first such problem
 * (or MEDIA_PROBLEM_FORMAT) when no back end opens it, or an allocation
 * errno.  A back end that decodes with threads makes them with the
 * system's threads.
 */
int
media_decoder_open(
	const struct media_track *track,
	struct media_decoder **decoder)
{
	int status;

	/* The decoder without the caller's way of making threads. */
	status = media_decoder_open_threads(track, NULL, decoder);
	if (status != 0)
		return status;

	/* Succeeded: the track has a decoder. */
	return 0;
}

/*
 * Opens a decoder for a track, its back end's threads made through threads.
 *
 * As media_decoder_open; threads (NULL: the system's threads) is kept
 * for the back ends opened later when one refuses the stream, and is
 * given to the back ends that decode with threads (the software H.264
 * one).
 */
int
media_decoder_open_threads(
	const struct media_track *track,
	const struct media_threads *threads,
	struct media_decoder **decoder)
{
	struct media_decoder_options options;
	int status;

	/* No option but the threads. */
	memset(&options, 0, sizeof(options));
	options.threads = threads;
	status = media_decoder_open_options(track, &options, decoder);
	if (status != 0)
		return status;

	/* Succeeded: the track has a decoder. */
	return 0;
}

/*
 * Opens a decoder for a track with options (media-decoder.h): as
 * media_decoder_open_threads, and with MEDIA_DECODER_GPU_HOLD the decoder
 * is given its own number of pictures the program keeps at once before it
 * takes a packet, and again when a back end takes over from it.
 */
int
media_decoder_open_options(
	const struct media_track *track,
	const struct media_decoder_options *options,
	struct media_decoder **decoder)
{
	const struct media_threads *threads;
	struct media_decoder *opened;
	void *state;
	size_t index;
	int status;

	/* The first back end that opens the track. */
	*decoder = NULL;
	threads = options->threads;
	status = decoder_try(track, threads, 0U, &index, &state);
	if (status != 0)
		return status;

	/* The decoder's own number of pictures held, before its first packet. */
	if ((options->flags & MEDIA_DECODER_GPU_HOLD) != 0U) {
		status = decoder_apply_hold(decoder_backends[index], state, options->gpu_hold);
		if (status != 0) {
			decoder_backends[index]->close(state);
			return status;
		}
	}

	/* The decoder, keeping its back end. */
	opened = calloc(1U, sizeof(*opened));
	if (opened == NULL) {
		decoder_backends[index]->close(state);
		return ENOMEM;
	}

	/* A copy of the track, to open the next back end with when this one refuses the stream. */
	opened->track = *track;
	opened->track.private_data = NULL;
	if (track->private_data != NULL && track->private_size != 0U) {
		opened->private_data = malloc(track->private_size);
		if (opened->private_data == NULL) {
			decoder_backends[index]->close(state);
			free(opened);
			return ENOMEM;
		}

		/* The copy is what the next back end is opened with. */
		memcpy(opened->private_data, track->private_data, track->private_size);
		opened->track.private_data = opened->private_data;
	}

	/* The back end and its state. */
	opened->ops = decoder_backends[index];
	opened->state = state;
	opened->index = index;
	if ((options->flags & MEDIA_DECODER_GPU_HOLD) != 0U) {
		opened->gpu_given = 1;
		opened->gpu_hold = options->gpu_hold;
	}

	/* The caller's way of making threads, for the back ends opened later. */
	if (threads != NULL) {
		opened->threads = *threads;
		opened->threads_given = 1;
	}

	/* Succeeded: the track has a decoder. */
	*decoder = opened;
	return 0;
}

/*
 * Reports the name of a decoder ("none" without one).
 */
const char *
media_decoder_name(
	const struct media_decoder *decoder)
{
	const char *name;

	/* None. */
	if (decoder == NULL)
		return "none";

	/* The back end's name for it. */
	name = decoder->ops->decoder_name(decoder->state);
	return name;
}

/*
 * Sends a packet to a decoder (NULL to drain it at the end).  Returns 0,
 * EAGAIN when its pictures or sound must be received first, or an error.
 *
 * A back end that refuses the stream (ENOTSUP, ENODEV or EBUSY) is replaced
 * by the next back end of the table that opens the track.  Before the old
 * one took any packet, the packet goes to the new one as it is.  After, the
 * old one is drained (its pictures come out first), and packets are dropped
 * until a key frame, which starts the new one; the number dropped is
 * logged.  A stream that ends before a key frame ends with the error.
 */
int
media_decoder_send(
	struct media_decoder *decoder,
	const struct media_packet *packet)
{
	int status;
	int resend;
	int refused;

	/* After a switch the packets wait for a key frame. */
	if (decoder->dropping) {
		/* The stream ends without one: the refusal stands. */
		if (packet == NULL) {
			media_log("media: %s refused the stream and no key frame followed (%lu packets dropped)", decoder->ops->name, (unsigned long)decoder->dropped);
			decoder->dropping = 0;
			return decoder->refusal;
		}

		/* A packet that cannot start the new back end is dropped. */
		if (!packet->keyframe) {
			decoder->dropped++;
			return 0;
		}

		/* A key frame starts it. */
		media_log("media: %s starts at a key frame after %lu packets dropped", decoder->ops->name, (unsigned long)decoder->dropped);
		decoder->dropping = 0;
	}

	/* The back end's, again with the next back end when one refuses the stream. */
	for (;;) {
		status = decoder->ops->send(decoder->state, packet);
		if (status == 0)
			break;
		if (packet == NULL)
			return status;

		/* Only a refusal of the stream passes it to the next back end. */
		refused = decoder_refusal(status);
		if (!refused)
			return status;

		/* The next back end takes over, or the refusal stands. */
		resend = 0;
		status = decoder_switch(decoder, packet, status, &resend);
		if (status != 0)
			return status;
		if (!resend)
			return 0;
	}

	/* The packet is taken. */
	if (packet != NULL)
		decoder->accepted++;

	/* Succeeded: the packet is taken. */
	return 0;
}

/*
 * Receives the next picture or sound with its time.  Returns 1 with one,
 * 0 when the decoder needs another packet or has ended.
 */
int
media_decoder_receive(
	struct media_decoder *decoder,
	int64_t *time_us)
{
	struct decoder_held *held;
	unsigned index;
	int received;

	/* A drained picture that was not taken is let go. */
	if (decoder->picked != NULL) {
		decoder->picked_ops->picture_free(decoder->picked);
		decoder->picked = NULL;
	}

	/* Nothing is handed out yet. */
	decoder->picked_last = 0;

	/* The pictures drained from a replaced back end come first. */
	if (decoder->held_count != 0U) {
		held = &decoder->held[0];
		decoder->picked = held->picture;
		decoder->picked_ops = held->ops;
		*time_us = held->time_us;
		decoder->picked_last = 1;

		/* Moves the remaining held pictures up one place. */
		for (index = 1U; index < decoder->held_count; index++)
			decoder->held[index - 1U] = decoder->held[index];
		decoder->held_count--;

		/* Succeeded: one picture. */
		return 1;
	}

	/* The back end's. */
	received = decoder->ops->receive(decoder->state, time_us);
	return received;
}

/*
 * Takes the picture received, for the caller to keep; NULL when it cannot
 * be taken.
 */
struct media_frame *
media_decoder_picture(
	struct media_decoder *decoder)
{
	struct media_frame *frame;
	const struct media_decoder_ops *ops;
	void *picture;

	/* The picture drained from a replaced back end is handed out once. */
	if (decoder->picked_last) {
		picture = decoder->picked;
		ops = decoder->picked_ops;
		decoder->picked = NULL;
		if (picture == NULL)
			return NULL;
	} else {
		/* The back end's picture. */
		ops = decoder->ops;
		picture = ops->picture(decoder->state);
		if (picture == NULL)
			return NULL;
	}

	/* Kept with its back end. */
	frame = malloc(sizeof(*frame));
	if (frame == NULL) {
		ops->picture_free(picture);
		return NULL;
	}

	/* The back end, its picture and how the track turns it. */
	frame->ops = ops;
	frame->picture = picture;
	frame->refs = 1U;
	frame->turn = decoder->track.turn;

	/* Succeeded: the picture. */
	return frame;
}

/*
 * Converts the sound received into 16-bit stereo at a rate, up to
 * capacity frames; returns how many were written.
 */
size_t
media_decoder_sound(
	struct media_decoder *decoder,
	int16_t *samples,
	size_t capacity,
	uint32_t rate)
{
	size_t written;

	/* The back end's. */
	written = decoder->ops->sound(decoder->state, samples, capacity, rate);
	return written;
}

/*
 * Empties a decoder (after a seek).
 */
void
media_decoder_flush(
	struct media_decoder *decoder)
{
	/* The pictures drained from a replaced back end are let go. */
	decoder_release(decoder);

	/* The back end starts again: nothing was accepted, and no key frame is awaited. */
	decoder->accepted = 0U;
	decoder->dropping = 0;
	decoder->dropped = 0U;

	/* The back end's. */
	decoder->ops->flush(decoder->state);
}

/*
 * Closes a decoder (NULL is left alone).
 */
void
media_decoder_close(
	struct media_decoder *decoder)
{
	/* Nothing to close. */
	if (decoder == NULL)
		return;

	/* The pictures drained from a replaced back end, then the back end's state, then the decoder. */
	decoder_release(decoder);
	decoder->ops->close(decoder->state);
	free(decoder->private_data);
	free(decoder);
}

/*
 * Adds a reference to a picture, which media_frame_free lets go of (the last one frees it); any thread.  Returns the
 * picture.
 */
struct media_frame *
media_frame_retain(
	struct media_frame *frame)
{
	portable_atomic_fetch_add(&frame->refs, 1U, PORTABLE_RELAXED);
	return frame;
}

/*
 * Lets go of the caller's reference to a picture (NULL is left alone), which frees it with the last one, and empties the
 * caller's pointer.
 */
void
media_frame_free(
	struct media_frame **frame)
{
	/* Nothing to free. */
	if (*frame == NULL)
		return;

	/* The last reference: the back end's picture, then the frame. */
	if (portable_atomic_sub_fetch(&(*frame)->refs, 1U, PORTABLE_ACQ_REL) == 0U) {
		(*frame)->ops->picture_free((*frame)->picture);
		free(*frame);
	}
	*frame = NULL;
}

/*
 * Reports a picture's size as it is shown.
 */
void
media_frame_size(
	const struct media_frame *frame,
	int *width,
	int *height)
{
	int stored;

	/* The back end's. */
	frame->ops->picture_size(frame->picture, width, height);

	/* A picture turned on its side is shown with its sides exchanged. */
	if ((frame->turn & 1U) != 0U) {
		stored = *width;
		*width = *height;
		*height = stored;
	}
}

/*
 * Scales a picture as it is shown into 32-bit pixels (the canvas's
 * 0xAARRGGBB) of a size, through the caller's scaler (made at the first
 * picture, remade when the back end differs).  Returns 0, or EINVAL when
 * it cannot be scaled, or ENOMEM; the pixels are not written on a failure
 * of a turned picture.
 */
int
media_frame_scale(
	const struct media_frame *frame,
	struct media_scaler **scaler,
	uint32_t *pixels,
	size_t stride,
	int width,
	int height)
{
	struct media_scaler *made;
	int status;

	/* A scaler of another back end is let go. */
	if (*scaler != NULL && (*scaler)->ops != frame->ops) {
		media_scaler_free(*scaler);
		*scaler = NULL;
	}

	/* A scaler for this back end's pictures. */
	if (*scaler == NULL) {
		made = calloc(1, sizeof(*made));
		if (made == NULL)
			return ENOMEM;

		/* It draws this back end's pictures. */
		made->ops = frame->ops;
		*scaler = made;
	}

	/* A turned picture is scaled as it is stored, then turned into the pixels. */
	if (frame->turn != 0U) {
		status = decoder_scale_turned(frame, *scaler, pixels, stride, width, height);
		if (status != 0)
			return status;

		/* Succeeded: the pixels hold the picture turned. */
		return 0;
	}

	/* The back end's scaling. */
	status = frame->ops->picture_scale(frame->picture, &(*scaler)->state, pixels, stride, width, height);
	if (status != 0)
		return status;

	/* Succeeded: the pixels hold the picture. */
	return 0;
}

/*
 * Frees a scaler (NULL is left alone).
 */
void
media_scaler_free(
	struct media_scaler *scaler)
{
	/* Nothing to free. */
	if (scaler == NULL)
		return;

	/* The back end's scaler and the turned picture's room, then ours. */
	if (scaler->state != NULL)
		scaler->ops->scaler_free(scaler->state);
	free(scaler->turned);
	free(scaler);
}

/*
 * Reports the selected native execution backend separately from the codec.
 */
const char *
media_decoder_backend(
	const struct media_decoder *decoder)
{
	/* A missing decoder has no selected backend. */
	if (decoder == NULL)
		return "none";

	/* Succeeded: the backend identity stays stable for this decoder's lifetime. */
	return decoder->ops->name;
}

/*
 * Trims native audio at the source-sample boundary following a seek.
 */
int
media_decoder_trim(
	struct media_decoder *decoder,
	int64_t before_us)
{
	int error;

	/* Only native audio backends with an exact trimming contract implement this operation. */
	if (decoder->ops->trim == NULL)
		return ENOTSUP;
	error = decoder->ops->trim(decoder->state, before_us);
	if (error != 0)
		return error;

	/* Succeeded: subsequent output will begin at the requested sample boundary. */
	return 0;
}

/*
 * Chooses a decoder's deblocking filter (media-decoder.h).  The choice is
 * kept even when the back end decoding now has none, so that a back end
 * that takes over the track later gets it.
 */
int
media_decoder_deblock(
	struct media_decoder *decoder,
	unsigned mode)
{
	int status;

	/* Refuses an unknown mode. */
	if (mode > MEDIA_DEBLOCK_OFF)
		return EINVAL;

	/* Keeps the choice for a back end that takes over. */
	decoder->deblock = mode;

	/* A back end without the choice filters as it always does. */
	if (decoder->ops->deblock == NULL)
		return ENOTSUP;

	/* Gives the back end the choice; it may refuse it. */
	status = decoder->ops->deblock(decoder->state, mode);
	if (status != 0)
		return status;

	/* Succeeded: the back end filters as chosen from its next picture on. */
	return 0;
}

/*
 * Reports the native codec frame duration needed to reconstruct overlap before a seek target.
 */
int64_t
media_decoder_frame_us(
	const struct media_decoder *decoder)
{
	int64_t duration;

	/* Backends without overlap preroll report no required preceding frame. */
	if (decoder->ops->frame_us == NULL)
		return 0;
	duration = decoder->ops->frame_us(decoder->state);

	/* Succeeded: callers may seek this far before their desired trimmed position. */
	return duration;
}

/*
 * Reports a retained picture's sample aspect ratio for presentation geometry.
 */
void
media_frame_aspect(
	const struct media_frame *frame,
	int *num,
	int *den)
{
	int stored;

	/* Unspecified picture metadata uses square samples. */
	*num = 1;
	*den = 1;
	if (frame->ops->picture_aspect != NULL)
		frame->ops->picture_aspect(frame->picture, num, den);

	/* A picture turned on its side shows its samples' sides exchanged. */
	if ((frame->turn & 1U) != 0U) {
		stored = *num;
		*num = *den;
		*den = stored;
	}
}

/*
 * Asks for pictures the GPU holds from the decoders opened from now on.
 */
void
media_decoder_gpu_pictures(
	unsigned hold)
{
	/* The decoders opened later read it. */
	decoder_gpu_hold = hold;
}

/*
 * Reports the pictures held at once a program asked the GPU's decoders for.
 */
unsigned
media_decoder_gpu_hold(
	void)
{
	/* Zero asks for pictures in the CPU's memory. */
	return decoder_gpu_hold;
}

/*
 * Tells whether the next picture can be decoded now: 1 when the back end
 * has no limit on its pictures (its pictures are in the CPU's memory, or it
 * is between sequences), the back end's answer otherwise.  Pictures drained
 * from a replaced back end hold no slot.
 */
int
media_decoder_room(
	struct media_decoder *decoder)
{
	int room;

	/* Nothing is decoded while packets wait for a key frame, and the back end may not say. */
	if (decoder->dropping || decoder->ops->room == NULL)
		return 1;

	/* The back end's. */
	room = decoder->ops->room(decoder->state);
	return room;
}

/*
 * Tells the back end the time before which no picture is looked at
 * (media-private.h).
 */
int
media_decoder_unseen(
	struct media_decoder *decoder,
	int64_t before_us,
	unsigned *passed)
{
	int status;

	/* A back end that does not tell them apart gives every picture. */
	*passed = 0U;
	if (decoder->ops->unseen == NULL)
		return ENOTSUP;

	/* The back end's. */
	status = decoder->ops->unseen(decoder->state, before_us, passed);
	if (status != 0)
		return status;

	/* Succeeded: the back end knows. */
	return 0;
}

/*
 * Reports the pictures the GPU holds of a decoder (media-decoder.h).
 */
void
media_decoder_gpu_status(
	const struct media_decoder *decoder,
	unsigned *hold,
	int *gpu)
{
	/* A back end that does not tell gives pictures in the CPU's memory. */
	*hold = 0U;
	*gpu = 0;
	if (decoder == NULL || decoder->ops->gpu_info == NULL)
		return;
	decoder->ops->gpu_info(decoder->state, hold, gpu);
}

#include "userland/desktop/libmedia/video/picture.h"

_Static_assert(sizeof(struct gpu_image_descriptor) <= MEDIA_GPU_DESCRIPTION_MAX, "a kernel image description fits media_gpu_description");

/*
 * Describes scanout image capability fd and Y/UV plane layout of a GPU picture.
 */
int
media_frame_gpu_scanout(
	const struct media_frame *frame,
	struct media_gpu_scanout *scanout)
{
	if (frame == NULL || frame->ops->picture_gpu == NULL)
		return ENOTSUP;

	return media_picture_gpu_scanout(frame->picture, scanout);
}

/*
 * Gives the image description of a GPU picture's scanout capability.
 */
int
media_frame_gpu_scanout_image(
	const struct media_frame *frame,
	struct media_gpu_description *description)
{
	struct gpu_image_descriptor image;
	int error;

	/* Leaves the output empty until a description is copied. */
	if (description != NULL)
		memset(description, 0, sizeof(*description));

	/* A back end without GPU pictures has no capability to describe. */
	if (frame == NULL || frame->ops->picture_gpu == NULL || description == NULL)
		return ENOTSUP;

	/* The kernel's description. */
	error = media_picture_gpu_scanout_image(frame->picture, &image);
	if (error != 0)
		return error;

	/* Hands the kernel's bytes on unchanged. */
	memcpy(description->data, &image, sizeof(image));
	description->size = sizeof(image);

	/* Succeeded: the description. */
	return 0;
}

/*
 * Describes a picture the GPU holds.
 */
int
media_frame_gpu(
	const struct media_frame *frame,
	struct media_gpu_picture *gpu)
{
	int error;

	/* A back end without GPU pictures has only pictures in the CPU's memory. */
	if (frame == NULL || frame->ops->picture_gpu == NULL)
		return ENOTSUP;

	/* The back end describes its picture. */
	error = frame->ops->picture_gpu(frame->picture, gpu);
	if (error != 0)
		return error;

	/* The program drawing it turns it as the track says. */
	gpu->turn = frame->turn;

	/* Succeeded: gpu describes the picture's image. */
	return 0;
}

/*
 * Describes the planes of a picture in the CPU's memory (media-decoder.h).
 */
int
media_frame_planes(
	const struct media_frame *frame,
	struct media_frame_planes *planes)
{
	const struct media_picture *picture;

	/* A missing frame has no planes. */
	if (frame == NULL)
		return ENOTSUP;

	/* Only the back ends whose pictures are struct media_picture draw them with media_picture_scale, so their planes are known. */
	if (frame->ops->picture_scale != media_picture_scale)
		return ENOTSUP;

	/* A picture the GPU holds without a mapping has no planes in the CPU's memory. */
	picture = frame->picture;
	if (picture->luma == NULL || picture->chroma == NULL)
		return ENOTSUP;

	/* A colour matrix this interface does not name has no name to give. */
	if (picture->colour > MEDIA_COLOUR_2020)
		return ENOTSUP;

	/* The planes, their sizes and their colour. */
	planes->luma = picture->luma;
	planes->chroma = picture->chroma;
	planes->pitch = picture->pitch;
	planes->width = picture->width;
	planes->height = picture->height;
	planes->colour = picture->colour;
	planes->full_range = picture->full_range;
	planes->turn = frame->turn;

	/* Succeeded: planes describes the picture's samples. */
	return 0;
}

/*
 * Gives the places in a GPU picture's image that the corners of the picture
 * shown are read at (media-decoder.h).
 */
void
media_frame_corners(
	const struct media_gpu_picture *gpu,
	float places[4][2])
{
	float stored[4][2];
	float left;
	float top;
	float right;
	float bottom;
	unsigned corner;
	unsigned from;

	/* The window's edges as places in the image. */
	left = (float)gpu->x / (float)gpu->image_width;
	top = (float)gpu->y / (float)gpu->image_height;
	right = (float)(gpu->x + gpu->width) / (float)gpu->image_width;
	bottom = (float)(gpu->y + gpu->height) / (float)gpu->image_height;

	/* The stored corners, clockwise from the top left. */
	stored[0][0] = left;
	stored[0][1] = top;
	stored[1][0] = right;
	stored[1][1] = top;
	stored[2][0] = right;
	stored[2][1] = bottom;
	stored[3][0] = left;
	stored[3][1] = bottom;

	/* Each corner shown reads the stored corner that a turn brings there: turn places before it. */
	for (corner = 0U; corner < 4U; corner++) {
		from = (corner + 4U - (gpu->turn & 3U)) & 3U;
		places[corner][0] = stored[from][0];
		places[corner][1] = stored[from][1];
	}
}

/*
 * Copies packed pixels into pixels turned by quarter turns clockwise
 * (media-decoder.h).
 */
void
media_frame_turn_pixels(
	const uint32_t *source,
	int width,
	int height,
	unsigned turn,
	uint32_t *pixels,
	size_t stride)
{
	unsigned char *start;
	uint32_t *to;
	ptrdiff_t step_x;
	ptrdiff_t step_y;
	ptrdiff_t row;
	int block_x;
	int block_y;
	int end_x;
	int end_y;
	int x;
	int y;

	/* Where the first stored pixel goes, and how far the next one of a stored row and of a stored column are from it. */
	row = (ptrdiff_t)stride;
	start = (unsigned char *)pixels;
	switch (turn & 3U) {
	case 1U:
		/* Stored rows go down the columns, the first one rightmost. */
		start += (ptrdiff_t)(height - 1) * 4;
		step_x = row;
		step_y = -4;
		break;
	case 2U:
		/* Both are reversed: the first pixel is at the bottom right. */
		start += (ptrdiff_t)(height - 1) * row + (ptrdiff_t)(width - 1) * 4;
		step_x = -4;
		step_y = -row;
		break;
	case 3U:
		/* Stored rows go up the columns, the first one leftmost. */
		start += (ptrdiff_t)(width - 1) * row;
		step_x = -row;
		step_y = 4;
		break;
	default:
		/* Not turned. */
		step_x = 4;
		step_y = row;
		break;
	}

	/* Copies the source in square blocks, row by row within each. */
	for (block_y = 0; block_y < height; block_y += DECODER_TURN_BLOCK) {
		end_y = block_y + DECODER_TURN_BLOCK;
		if (end_y > height)
			end_y = height;

		/* Each block of this band. */
		for (block_x = 0; block_x < width; block_x += DECODER_TURN_BLOCK) {
			end_x = block_x + DECODER_TURN_BLOCK;
			if (end_x > width)
				end_x = width;

			/* Each pixel of the block, to its turned place. */
			for (y = block_y; y < end_y; y++) {
				for (x = block_x; x < end_x; x++) {
					to = (uint32_t *)(start + (ptrdiff_t)x * step_x + (ptrdiff_t)y * step_y);
					*to = source[(size_t)y * (size_t)width + (size_t)x];
				}
			}
		}
	}
}

/*
 * Opens the first back end of the table, from a place on, that opens the
 * track.  A back end that does not take the codec, or cannot open it now
 * (MEDIA_PROBLEM_DEVICE, _PROFILE or _BUSY), passes it on.  Returns 0 with
 * the back end's place and state, the first such problem (or
 * MEDIA_PROBLEM_FORMAT) when none opens, or an errno.
 */
static int
decoder_try(
	const struct media_track *track,
	const struct media_threads *threads,
	size_t start,
	size_t *index,
	void **state)
{
	size_t position;
	int first;
	int status;

	/* Each back end in turn, the first problem kept. */
	first = MEDIA_PROBLEM_FORMAT;
	for (position = start; position < sizeof(decoder_backends) / sizeof(decoder_backends[0]); position++) {
		/* Opens the back end; the software H.264 one makes its threads through the caller's when given. */
		if (threads != NULL && decoder_backends[position] == &media_h264sw_ops) {
			status = media_h264sw_open_threads(track, threads, state);
		} else {
			status = decoder_backends[position]->open(track, state);
		}

		/* The back end that opened the track is the one. */
		if (status == 0) {
			*index = position;
			return 0;
		}

		/* An allocation failure ends the search. */
		if (status == ENOMEM)
			return ENOMEM;

		/* A back end that does not take the codec says nothing about it. */
		if (status == MEDIA_PROBLEM_FORMAT)
			continue;

		/* A back end that cannot open the track now: the next may. */
		if (status == MEDIA_PROBLEM_DEVICE ||
		    status == MEDIA_PROBLEM_PROFILE ||
		    status == MEDIA_PROBLEM_BUSY) {
			if (first == MEDIA_PROBLEM_FORMAT)
				first = status;
			continue;
		}

		/* Any other error is the track's. */
		return status;
	}

	/* No back end opens the track. */
	return first;
}

/*
 * Scales a turned picture: as it is stored into the scaler's room, then
 * turned into the caller's pixels.  Returns 0, EINVAL for a size or rows
 * it cannot write (nothing is written), ENOMEM, or the back end's error.
 */
static int
decoder_scale_turned(
	const struct media_frame *frame,
	struct media_scaler *scaler,
	uint32_t *pixels,
	size_t stride,
	int width,
	int height)
{
	uint32_t *grown;
	size_t needed;
	int stored_width;
	int stored_height;
	int status;

	/* Refuses a size outside what is scaled, and rows shorter than the picture. */
	if (width < 1 || width > DECODER_TURN_SIDE_MAX)
		return EINVAL;
	if (height < 1 || height > DECODER_TURN_SIDE_MAX)
		return EINVAL;
	if (stride < (size_t)width * sizeof(pixels[0]))
		return EINVAL;

	/* The size the stored picture is scaled to: the sides exchanged by a quarter turn or three. */
	stored_width = width;
	stored_height = height;
	if ((frame->turn & 1U) != 0U) {
		stored_width = height;
		stored_height = width;
	}

	/* Grows the room for the stored picture when this one is larger. */
	needed = (size_t)stored_width * (size_t)stored_height;
	if (needed > scaler->turned_pixels) {
		grown = realloc(scaler->turned, needed * sizeof(grown[0]));
		if (grown == NULL)
			return ENOMEM;
		scaler->turned = grown;
		scaler->turned_pixels = needed;
	}

	/* The back end scales the picture as it is stored. */
	status = frame->ops->picture_scale(frame->picture, &scaler->state, scaler->turned, (size_t)stored_width * sizeof(pixels[0]),
					   stored_width, stored_height);
	if (status != 0)
		return status;

	/* Turned into the caller's pixels. */
	media_frame_turn_pixels(scaler->turned, stored_width, stored_height, frame->turn, pixels, stride);

	/* Succeeded: the pixels hold the picture turned. */
	return 0;
}

/* Gives a back end's decoder the number of pictures the program keeps at once; a back end without the choice takes none. */
static int
decoder_apply_hold(
	const struct media_decoder_ops *ops,
	void *state,
	unsigned hold)
{
	int status;

	/* A back end whose pictures are never held by the GPU. */
	if (ops->gpu_hold == NULL)
		return 0;

	/* The back end's. */
	status = ops->gpu_hold(state, hold);
	return status;
}

/* Reports whether a send's error means the back end refuses the stream and another may take it. */
static int
decoder_refusal(
	int status)
{
	/* The stream is outside the back end's range, or its device is gone or busy. */
	if (status == ENOTSUP)
		return 1;
	if (status == ENODEV)
		return 1;
	if (status == EBUSY)
		return 1;

	/* Any other error is the stream's. */
	return 0;
}

/*
 * Replaces the back end that refused the stream with the next one that
 * opens the track.  Before the old back end took a packet, *resend is set to
 * send the same packet to the new one; after, the old one is drained and
 * the packets are dropped until a key frame (the packet itself is sent
 * when it is one).  Returns 0, the refusal when no back end follows, or an
 * errno.
 */
static int
decoder_switch(
	struct media_decoder *decoder,
	const struct media_packet *packet,
	int status,
	int *resend)
{
	const struct media_decoder_ops *old_ops;
	const struct media_threads *threads;
	void *old_state;
	void *state;
	size_t index;
	uint64_t accepted;
	int error;

	/* The next back end that opens the track, the old one still open, with the caller's threads when given. */
	threads = NULL;
	if (decoder->threads_given)
		threads = &decoder->threads;
	error = decoder_try(&decoder->track, threads, decoder->index + 1U, &index, &state);
	if (error != 0) {
		/* An errno is the track's; a problem means no back end follows. */
		if (error == ENOMEM)
			return ENOMEM;
		if (error < MEDIA_PROBLEM_MISSING)
			return error;
		return status;
	}

	/* The new back end holds the number of pictures the decoder was given. */
	if (decoder->gpu_given) {
		error = decoder_apply_hold(decoder_backends[index], state, decoder->gpu_hold);
		if (error != 0) {
			decoder_backends[index]->close(state);
			return error;
		}
	}

	/* After packets were accepted, the pictures the old back end holds come out first. */
	accepted = decoder->accepted;
	if (accepted != 0U)
		decoder_collect(decoder);

	/* The old back end goes. */
	old_ops = decoder->ops;
	old_state = decoder->state;
	decoder->ops = decoder_backends[index];
	decoder->state = state;
	decoder->index = index;
	decoder->accepted = 0U;
	old_ops->close(old_state);
	media_log("media: %s refused the stream (%d); switched to %s", old_ops->name, status, decoder->ops->name);

	/* The new back end, which starts with the exact filter, is given the filter the program chose when it has the choice. */
	if (decoder->deblock != MEDIA_DEBLOCK_EXACT) {
		if (decoder->ops->deblock != NULL)
			(void)decoder->ops->deblock(decoder->state, decoder->deblock);
	}

	/* Nothing was output and no reference kept: the same packet goes to the new back end. */
	if (accepted == 0U) {
		*resend = 1;
		return 0;
	}

	/* No reference crosses the switch: a key frame starts the new back end. */
	decoder->refusal = status;
	decoder->dropped = 0U;
	if (packet->keyframe) {
		*resend = 1;
		return 0;
	}

	/* This packet is the first one dropped. */
	decoder->dropping = 1;
	decoder->dropped = 1U;
	*resend = 0;

	/* Succeeded: the new back end waits for a key frame. */
	return 0;
}

/*
 * Drains the pictures out of the back end in use into the held pictures
 * (their time with each), so they come out before the next back end's.
 */
static void
decoder_collect(
	struct media_decoder *decoder)
{
	void *picture;
	int64_t time_us;
	unsigned round;
	int received;
	int status;

	/* The end of the stream is announced; a back end that is full gives its pictures first. */
	status = decoder->ops->send(decoder->state, NULL);
	for (round = 0U; round < DECODER_DRAIN_ROUNDS; round++) {
		/* Each picture the back end has. */
		for (;;) {
			received = decoder->ops->receive(decoder->state, &time_us);
			if (received <= 0)
				break;
			picture = decoder->ops->picture(decoder->state);
			if (picture == NULL)
				continue;
			decoder_hold(decoder, decoder->ops, picture, time_us);
		}

		/* Done, or the back end is broken. */
		if (received < 0)
			return;
		if (status != EAGAIN)
			return;

		/* Announces the end again, now that the pictures were received. */
		status = decoder->ops->send(decoder->state, NULL);
	}
}

/* Keeps a drained picture, or frees it when too many are kept. */
static void
decoder_hold(
	struct media_decoder *decoder,
	const struct media_decoder_ops *ops,
	void *picture,
	int64_t time_us)
{
	/* Too many pictures: the surplus is let go. */
	if (decoder->held_count >= DECODER_HELD_MAX) {
		ops->picture_free(picture);
		return;
	}

	/* Appends the picture in output order. */
	decoder->held[decoder->held_count].ops = ops;
	decoder->held[decoder->held_count].picture = picture;
	decoder->held[decoder->held_count].time_us = time_us;
	decoder->held_count++;
}

/* Frees the drained pictures kept for receiving, and the one handed out last that was not taken. */
static void
decoder_release(
	struct media_decoder *decoder)
{
	unsigned index;

	/* Each picture still waiting. */
	for (index = 0U; index < decoder->held_count; index++)
		decoder->held[index].ops->picture_free(decoder->held[index].picture);
	decoder->held_count = 0U;

	/* The picture received last, if it was not taken. */
	if (decoder->picked != NULL) {
		decoder->picked_ops->picture_free(decoder->picked);
		decoder->picked = NULL;
	}

	/* Nothing is handed out any more. */
	decoder->picked_last = 0;
}
