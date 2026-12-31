/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libmedia's decoding: a track's packets (mediafile.h) made into pictures
 * and sound.  A decoder is opened by the first of libmedia's decoding back
 * ends that takes the track's codec (the table in decoder.c: Vulkan Video,
 * which takes H.264 and H.265, then the software H.264 decoder, then
 * AAC-LC, MP3 and PCM).  A picture is the back end's own, scaled into the caller's
 * pixels through a scaler kept between calls.
 *
 * The library's internal API, for the desktop's programs; not a part of
 * any SDK.
 */

#ifndef LIBMEDIA_MEDIA_DECODER_H
#define LIBMEDIA_MEDIA_DECODER_H

#include "userland/desktop/mediafile/mediafile.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Why decoding could not start (media_codec_load, media_decoder_open).  The
 * values are above every errno value of the systems the desktop runs on,
 * because the same calls also answer an allocation's errno: with 1 to 6, a
 * zedBSD ENOMEM (4) read as DEVICE and its ENOENT (6) as BUSY (T1-529).
 * The values from 1007 on are media-encoder.h's.
 */
#define MEDIA_PROBLEM_MISSING	1001	/* libavcodec is not installed */
#define MEDIA_PROBLEM_VERSION	1002	/* a version of libavcodec the add-in does not know */
#define MEDIA_PROBLEM_FORMAT	1003	/* the file's codec has no decoder */
#define MEDIA_PROBLEM_DEVICE	1004	/* no GPU with the required standard video capabilities */
#define MEDIA_PROBLEM_PROFILE	1005	/* a native codec's signalled profile or tools are unsupported */
#define MEDIA_PROBLEM_BUSY	1006	/* all hardware video contexts are occupied */

/*
 * The deblocking filter of a decoder that decodes on the CPU
 * (media_decoder_deblock).  EXACT is the filter of the standard, whose
 * pictures are the stream's own (the default).  FAST filters the
 * pictures that later pictures predict from exactly and leaves the others
 * unfiltered; OFF filters nothing at all.  FAST is for a player that
 * falls behind: it changes only pictures nothing predicts from, so its
 * differences do not spread (and it saves nothing on a stream whose every
 * picture is a reference).  OFF saves more, but its differences spread to
 * the pictures predicted from them until the next key frame; it is never
 * chosen by a player on its own and is there for comparisons.
 */
#define MEDIA_DEBLOCK_EXACT	0U
#define MEDIA_DEBLOCK_FAST	1U
#define MEDIA_DEBLOCK_OFF	2U

/* A picture's colour matrix (struct media_gpu_picture's colour). */
#define MEDIA_COLOUR_601 0U
#define MEDIA_COLOUR_709 1U
#define MEDIA_COLOUR_2020 2U

struct media_decoder;
struct media_frame;
struct media_scaler;

/*
 * A decoded picture the GPU holds, for a program that draws it with its own
 * Vulkan device (ws236-p011): an NV12 image of the decoding context, whose
 * memory the program imports and whose planes it samples as R8 and RG8.
 *
 * identity names the decoding context and changes when a new one is made
 * (a new stream or sequence); slot names the image in it.  fd is the
 * image memory's VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT handle, owned
 * by the picture: a program imports a dup of it once for each (identity,
 * slot), as an NV12 image of image_width by image_height created with
 * VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT and VK_IMAGE_CREATE_EXTENDED_USAGE_BIT
 * and sampled usage, into memory of memory_bytes and memory_type.  The
 * picture is the window x, y, width, height of it, shown turned by turn
 * quarter turns clockwise (media_frame_corners); colour is MEDIA_COLOUR_*
 * of picture.h and full_range its range.  The samples hold the decoder's
 * values as they are.  The image keeps the picture until the frame is freed;
 * the program frees it only after its GPU work that samples it is done.
 */
struct media_gpu_picture {
	uint64_t identity;
	unsigned slot;
	int fd;
	uint64_t memory_bytes;
	uint32_t memory_type;
	uint32_t image_width;
	uint32_t image_height;
	uint32_t x;
	uint32_t y;
	uint32_t width;
	uint32_t height;
	unsigned colour;
	int full_range;
	unsigned turn;	/* quarter turns clockwise from the samples to the picture shown (0 to 3); x, y, width and height are the samples' */
};

/*
 * Scanout-eligible NV12 plane metadata for a picture the GPU holds:
 * scanout_fd is the cross-device image capability fd (-1 if not available),
 * alongside real Y and UV subresource strides and offsets.
 */
struct media_gpu_scanout {
	int scanout_fd;
	uint32_t y_stride;
	uint32_t uv_stride;
	uint64_t y_offset;
	uint64_t uv_offset;
};

/* Native availability is unconditional; per-track open reports device and profile admission. */
int media_codec_load(void);
const char *media_codec_reason(void);
/*
 * What the system can decode a video codec with: the caller sets codec
 * (MEDIA_CODEC_H264, _HEVC or _VP9), media_codec_ask answers the rest.
 */
struct media_codec_support {
	unsigned codec;		/* the codec asked about, set by the caller */
	int problem;		/* 0: the hardware decodes it; else why not (MEDIA_PROBLEM_* or an errno value) */
	uint32_t width;		/* the largest coded size the hardware takes; 0 with a problem */
	uint32_t height;
	int software;		/* 1 when libmedia has a software decoder of the codec */
};

/*
 * Answers count rows of codecs: what the hardware decodes and whether there
 * is a software decoder.  A row of another codec gets problem ENOTSUP.
 * Returns 0 with every row answered (hardware that is not there is an answer
 * too), or EINVAL for NULL or a count of 0.  A Vulkan instance is made, so
 * it may take tens to hundreds of milliseconds: do not call it on the thread
 * that draws.  The answer is not kept, and it does not say whether a video
 * session is free.
 */
int media_codec_ask(struct media_codec_support *codecs, size_t count);

/*
 * media_codec_ask of one codec's hardware: returns 0 with the largest coded
 * size, or the row's problem or EINVAL with both sizes 0.
 */
int media_codec_hardware(unsigned codec, uint32_t *width, uint32_t *height);

/*
 * Asks for pictures the GPU holds (struct media_gpu_picture) from the
 * decoders opened from now on, where the device can give them; hold is the
 * number of pictures the program keeps at once at most (taken and not yet
 * freed), zero for pictures in the CPU's memory as before.  A picture the
 * GPU holds cannot be scaled by media_frame_scale.
 */
void media_decoder_gpu_pictures(unsigned hold);

/*
 * The pictures a decoder keeps at once that the program holds, as the
 * engine asks for them (MEDIA_GPU_HOLD), and the fewest a decoder that
 * has to make room for them goes down to before it reads its pictures
 * back instead (MEDIA_GPU_HOLD_MIN).  A decoder gives pictures the GPU
 * holds only up to what its slots take, so a larger request is lowered
 * (the pictures in flight first, then the hold), and only below the
 * fewest are the pictures read back.
 */
#define MEDIA_GPU_HOLD		8U
#define MEDIA_GPU_HOLD_MIN	5U

/*
 * The options of opening one decoder (media_decoder_open_options): the
 * threads its back end decodes with (NULL: the system's), and the pictures
 * the program keeps at once, which this decoder alone is asked to hold on
 * the GPU when flags has MEDIA_DECODER_GPU_HOLD (gpu_hold zero then asks
 * for pictures in the CPU's memory).  Without the flag the decoder is
 * asked what media_decoder_gpu_pictures says, as before.
 */
#define MEDIA_DECODER_GPU_HOLD	1U

struct media_threads;

struct media_decoder_options {
	const struct media_threads *threads;
	unsigned gpu_hold;
	unsigned flags;
};

/* A track's decoder. */
int media_decoder_open(const struct media_track *track, struct media_decoder **decoder);

/* A track's decoder, opened with options (media_decoder_open and media_decoder_open_threads are this with none). */
int media_decoder_open_options(const struct media_track *track, const struct media_decoder_options *options, struct media_decoder **decoder);

/*
 * Tells whether the next picture can be decoded now: 1, or 0 while every
 * slot the decoder decodes into is a reference or a picture still in use
 * (in flight, or taken and not yet freed), in which case a packet sent
 * now would fail.  Always 1 for a decoder whose pictures are in the CPU's
 * memory.  The pictures the program frees make room again.
 */
int media_decoder_room(struct media_decoder *decoder);

/*
 * Reports the pictures the GPU holds of a decoder: the number the program
 * keeps at once the decoder was made for (after any lowering, zero when
 * its pictures are read back or in the CPU's memory) and whether it gives
 * pictures the GPU holds at all.
 */
void media_decoder_gpu_status(const struct media_decoder *decoder, unsigned *hold, int *gpu);
const char *media_decoder_name(const struct media_decoder *decoder);
int media_decoder_send(struct media_decoder *decoder, const struct media_packet *packet);
int media_decoder_receive(struct media_decoder *decoder, int64_t *time_us);
struct media_frame *media_decoder_picture(struct media_decoder *decoder);
size_t media_decoder_sound(struct media_decoder *decoder, int16_t *samples, size_t capacity, uint32_t rate);
const char *media_decoder_backend(const struct media_decoder *decoder);
int media_decoder_trim(struct media_decoder *decoder, int64_t before_us);
int64_t media_decoder_frame_us(const struct media_decoder *decoder);
void media_decoder_flush(struct media_decoder *decoder);

/*
 * Chooses a decoder's deblocking filter (MEDIA_DEBLOCK_*), from the next
 * picture it decodes on.  The choice is kept for a back end that takes
 * over the track.  Returns 0; EINVAL for an unknown mode (nothing
 * changes); ENOTSUP when the back end decoding now has no such choice (a
 * GPU's decoder, which filters exactly, or a sound decoder).
 */
int media_decoder_deblock(struct media_decoder *decoder, unsigned mode);
void media_decoder_close(struct media_decoder *decoder);

/*
 * A picture taken from a decoder, and the scaler that draws it; media_frame_retain adds a reference (any thread), media_frame_free lets one go.
 * A picture whose track turns it is told of and drawn as it is shown: media_frame_size and media_frame_aspect give the shown
 * sides (exchanged by a quarter turn or three), and media_frame_scale's width and height are the shown ones.
 */
struct media_frame *media_frame_retain(struct media_frame *frame);
void media_frame_free(struct media_frame **frame);
void media_frame_aspect(const struct media_frame *frame, int *num, int *den);
void media_frame_size(const struct media_frame *frame, int *width, int *height);
int media_frame_scale(const struct media_frame *frame, struct media_scaler **scaler, uint32_t *pixels, size_t stride, int width, int height);
void media_scaler_free(struct media_scaler *scaler);

/* Describes a picture the GPU holds: 0, or ENOTSUP for a picture in the CPU's memory. */
int media_frame_gpu(const struct media_frame *frame, struct media_gpu_picture *gpu);

/*
 * The planes of a picture in the CPU's memory: luma is height rows of width
 * bytes, chroma (height + 1) / 2 rows of (width + 1) / 2 pairs (Cb, then Cr),
 * both pitch bytes apart.  colour is MEDIA_COLOUR_*.  The planes are as the
 * stream stores them, shown turned by turn quarter turns clockwise.  The
 * pointers live as long as the caller's reference to the picture.
 */
struct media_frame_planes {
	const uint8_t *luma;
	const uint8_t *chroma;
	uint32_t pitch;
	uint32_t width;
	uint32_t height;
	unsigned colour;
	int full_range;
	unsigned turn;	/* quarter turns clockwise from the samples to the picture shown (0 to 3); width and height are the samples' */
};

/* Describes the planes of a picture in the CPU's memory: 0, or ENOTSUP when it has none. */
int media_frame_planes(const struct media_frame *frame, struct media_frame_planes *planes);

/*
 * Gives the places in a GPU picture's image (0 to 1 on each axis) that the
 * corners of the picture shown are read at, clockwise from its top left: a
 * program that draws the picture as a quad gives each corner its place, which
 * turns the picture as its track says.
 */
void media_frame_corners(const struct media_gpu_picture *gpu, float places[4][2]);

/*
 * Copies width by height pixels, packed, into pixels turned by turn quarter
 * turns clockwise; stride is in bytes, and the result is height by width for
 * a turn of 1 or 3.  Only for pictures the CPU made in RGB itself.
 */
void media_frame_turn_pixels(const uint32_t *source, int width, int height, unsigned turn, uint32_t *pixels, size_t stride);

/* Describes scanout image capability fd and Y/UV plane layout of a GPU picture, or ENOTSUP. */
int media_frame_gpu_scanout(const struct media_frame *frame, struct media_gpu_scanout *scanout);

/*
 * Gives the image description of a GPU picture's scanout capability (the
 * fd media_frame_gpu_scanout gives): the one the kernel recorded at the
 * export, with the picture's layout as the renderer named it (tiling: Y
 * tiles on i915, linear rows elsewhere), its stride, offset and CbCr
 * offset, unchanged.  A program handing the picture on (a Wayland buffer's
 * metadata) hands this description, not one of its own: the importers
 * (the compositor's display and its renderer) compare it with the
 * kernel's.  The picture's colour space and range are media_frame_gpu's
 * (the description's colour bits are the export's, 0 for now).  0, or
 * ENOTSUP without a scanout capability.
 */
/* The most bytes of an image's description. */
#define MEDIA_GPU_DESCRIPTION_MAX	128U

/* The kernel's description of an exported image, handed on unchanged: its bytes, of which size are used. */
struct media_gpu_description {
	size_t size;
	uint64_t data[MEDIA_GPU_DESCRIPTION_MAX / sizeof(uint64_t)];
};

int media_frame_gpu_scanout_image(const struct media_frame *frame, struct media_gpu_description *description);

#endif
