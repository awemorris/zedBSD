/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks libmedia's VP9 header and reference slots (tests/vp9-header-host-test.sh).
 *
 *   vp9-header-host-test unit
 *   vp9-header-host-test stream IVF PROBE PROFILE DEPTH SUBX SUBY
 *   vp9-header-host-test damage IVF
 *
 * unit writes headers bit by bit in the order of the specification's syntax
 * and expects the values put in; stream reads every frame of a stream ffmpeg
 * made and compares it with ffprobe's frames; damage feeds cut and changed
 * copies of that stream's frames.
 */

#include "userland/desktop/libmedia/vp9/vp9-header.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room of a packet written here, of a stream file and of its frames. */
#define TEST_PACKET_MAX		(1U << 16)
#define TEST_FILE_MAX		(1U << 23)
#define TEST_FRAMES		1024U

/* The damaged copies made of a stream. */
#define TEST_DAMAGED		2000U

/* No reference gives an inter frame its size; the header codes it. */
#define TEST_NOT_FOUND		3U

/* A run of bits being written, most significant first. */
struct test_writer {
	unsigned char *data;
	size_t at;
};

/*
 * The values of one frame to write, in the header's terms.  Zero is the
 * common case: a shown key frame of profile 0 with nothing coded.
 */
struct test_header {
	unsigned profile;
	int show_existing;
	unsigned show_slot;
	int inter;
	int hidden;
	int resilient;
	int intra_only;
	unsigned reset_context;
	int twelve;
	unsigned color_space;
	unsigned range;
	unsigned sub_x;
	unsigned sub_y;
	unsigned reserved;
	unsigned width;
	unsigned height;
	unsigned render_width;
	unsigned render_height;
	unsigned refresh;
	unsigned reference[3];
	unsigned sign_bias[3];
	unsigned found;
	int high_precision;
	int switchable;
	unsigned raw_filter;
	int refresh_context;
	int parallel;
	unsigned context;
	unsigned level;
	unsigned sharpness;
	int delta;
	int delta_update;
	unsigned reference_mask;
	int reference_delta[4];
	unsigned mode_mask;
	int mode_delta[2];
	unsigned quantizer;
	int y_dc;
	int uv_dc;
	int uv_ac;
	int segmentation;
	int update_map;
	unsigned tree_mask;
	unsigned tree[7];
	int temporal;
	unsigned prediction_mask;
	unsigned prediction[3];
	int update_data;
	int absolute;
	unsigned enabled[8];
	int value[8][4];
	unsigned columns_log2;
	unsigned rows_log2;
	unsigned compressed;
};

/* The checks made and the ones that failed. */
static unsigned long test_checks;
static unsigned long test_failures;

/* The state of the random numbers, the same on every run. */
static uint32_t test_seed = 20261231U;

/* The packet written last: its bytes, the header's bytes and each tile. */
static unsigned char test_packet[TEST_PACKET_MAX];
static size_t test_header_bytes;
static size_t test_tile_offset[MEDIA_VP9_TILES];
static size_t test_tile_size[MEDIA_VP9_TILES];
static unsigned test_tile_count;

static void test_check(int ok, const char *what, long long got, long long want);
static uint32_t test_random(void);
static void test_put(struct test_writer *writer, unsigned value, unsigned bits);
static void test_put_signed(struct test_writer *writer, int value, unsigned bits);
static void test_put_color(struct test_writer *writer, const struct test_header *h);
static void test_put_size(struct test_writer *writer, const struct test_header *h);
static void test_put_render(struct test_writer *writer, const struct test_header *h);
static size_t test_write(const struct test_header *h);
static size_t test_write_tiles(const struct test_header *h, size_t at);
static struct test_header test_key(unsigned width, unsigned height);
static struct test_header test_inter(unsigned width, unsigned height);
static int test_read(const struct media_vp9_stream *stream, size_t size, struct media_vp9_frame *frame);
static int test_take(struct media_vp9_stream *stream, const struct test_header *h, uint32_t picture, struct media_vp9_frame *frame, uint32_t *released);
static void test_split(void);
static void test_key_frame(void);
static void test_inter_frames(void);
static void test_filters(void);
static void test_scaling(void);
static void test_formats(void);
static void test_empty_slots(void);
static void test_show_existing(void);
static void test_segmentation(void);
static void test_tiles(void);
static void test_broken(void);
static size_t test_load(const char *path, unsigned char *buffer);
static unsigned test_ivf_packets(const unsigned char *file, size_t size, size_t *offset, size_t *length);
static void test_stream(char **argv);
static void test_damage(const char *path);

/*
 * Runs the cases the first argument names.
 */
int
main(
	int argc,
	char **argv)
{
	const char *which;
	int unit_named;
	int stream_named;
	int damage_named;

	/* The first argument names the cases; with none there is nothing to run. */
	which = "";
	if (argc >= 2)
		which = argv[1];

	/* Which of the three it is, if any. */
	unit_named = strcmp(which, "unit");
	stream_named = strcmp(which, "stream");
	damage_named = strcmp(which, "damage");

	/* The unit cases need nothing from outside. */
	if (argc == 2 && unit_named == 0) {
		test_split();
		test_key_frame();
		test_inter_frames();
		test_filters();
		test_scaling();
		test_formats();
		test_empty_slots();
		test_show_existing();
		test_segmentation();
		test_tiles();
		test_broken();
	} else if (argc == 8 && stream_named == 0) {
		test_stream(argv);
	} else if (argc == 3 && damage_named == 0) {
		test_damage(argv[2]);
	} else {
		return 2;
	}

	/* The tally. */
	printf("%s: %lu checks, %lu failed\n", argv[1], test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* Counts one check and says what failed. */
static void
test_check(
	int ok,
	const char *what,
	long long got,
	long long want)
{
	test_checks++;
	if (!ok) {
		test_failures++;
		if (test_failures < 40U)
			printf("FAIL %s: got %lld, want %lld\n", what, got, want);
	}
}

/* Returns the next of a fixed sequence of random numbers. */
static uint32_t
test_random(void)
{
	test_seed ^= test_seed << 13;
	test_seed ^= test_seed >> 17;
	test_seed ^= test_seed << 5;

	/* Reports the number. */
	return test_seed;
}

/* Writes the low bits of value, most significant first. */
static void
test_put(
	struct test_writer *writer,
	unsigned value,
	unsigned bits)
{
	unsigned i;

	/* The most significant bit first. */
	for (i = bits; i > 0U; i--) {
		if (((value >> (i - 1U)) & 1U) != 0U)
			writer->data[writer->at >> 3] |= (unsigned char)(0x80U >> (writer->at & 7U));

		/* One bit written. */
		writer->at++;
	}
}

/* Writes a magnitude and then its sign. */
static void
test_put_signed(
	struct test_writer *writer,
	int value,
	unsigned bits)
{
	unsigned sign;
	unsigned magnitude;

	/* The magnitude, then the sign bit. */
	sign = 0U;
	magnitude = (unsigned)value;
	if (value < 0) {
		sign = 1U;
		magnitude = (unsigned)-value;
	}

	/* The magnitude first, the sign last. */
	test_put(writer, magnitude, bits);
	test_put(writer, sign, 1U);
}

/* Writes color_config(). */
static void
test_put_color(
	struct test_writer *writer,
	const struct test_header *h)
{
	if (h->profile >= 2U)
		test_put(writer, (unsigned)h->twelve, 1U);

	/* color_space. */
	test_put(writer, h->color_space, 3U);
	if (h->color_space != 7U) {
		test_put(writer, h->range, 1U);
		if (h->profile == 1U || h->profile == 3U) {
			test_put(writer, h->sub_x, 1U);
			test_put(writer, h->sub_y, 1U);
			test_put(writer, h->reserved, 1U);
		}
	} else if (h->profile == 1U || h->profile == 3U) {
		test_put(writer, h->reserved, 1U);
	}
}

/* Writes frame_size(). */
static void
test_put_size(
	struct test_writer *writer,
	const struct test_header *h)
{
	test_put(writer, h->width - 1U, 16U);
	test_put(writer, h->height - 1U, 16U);
}

/* Writes render_size(). */
static void
test_put_render(
	struct test_writer *writer,
	const struct test_header *h)
{
	if (h->render_width == 0U) {
		test_put(writer, 0U, 1U);
		return;
	}

	/* The flag, then the size less one. */
	test_put(writer, 1U, 1U);
	test_put(writer, h->render_width - 1U, 16U);
	test_put(writer, h->render_height - 1U, 16U);
}

/* Writes a whole frame into test_packet and returns its size. */
static size_t
test_write(
	const struct test_header *h)
{
	struct test_writer writer;
	unsigned superblocks;
	unsigned minimum;
	unsigned maximum;
	unsigned i;
	unsigned j;
	size_t size;
	int magnitude;
	static const unsigned bits[4] = { 8U, 6U, 2U, 0U };
	static const int with_sign[4] = { 1, 1, 0, 0 };

	/* A packet of zeros, written from its start. */
	memset(test_packet, 0, sizeof(test_packet));
	writer.data = test_packet;
	writer.at = 0U;

	/* The marker, the profile (low bit first) and show_existing_frame. */
	test_put(&writer, 2U, 2U);
	test_put(&writer, h->profile & 1U, 1U);
	test_put(&writer, h->profile >> 1, 1U);
	if (h->profile == 3U)
		test_put(&writer, 0U, 1U);

	/* show_existing_frame. */
	test_put(&writer, (unsigned)h->show_existing, 1U);
	if (h->show_existing != 0) {
		test_put(&writer, h->show_slot, 3U);
		test_header_bytes = (writer.at + 7U) / 8U;
		return test_header_bytes;
	}

	/* The frame's type and the flags after it. */
	test_put(&writer, (unsigned)h->inter, 1U);
	test_put(&writer, h->hidden == 0, 1U);
	test_put(&writer, (unsigned)h->resilient, 1U);
	if (h->inter == 0) {
		test_put(&writer, 0x498342U, 24U);
		test_put_color(&writer, h);
		test_put_size(&writer, h);
		test_put_render(&writer, h);
	} else {
		if (h->hidden != 0)
			test_put(&writer, (unsigned)h->intra_only, 1U);

		/* reset_frame_context, unless error resilient. */
		if (h->resilient == 0)
			test_put(&writer, h->reset_context, 2U);

		/* An intra-only frame carries its format and size; an inter frame names references. */
		if (h->intra_only != 0) {
			test_put(&writer, 0x498342U, 24U);
			if (h->profile > 0U)
				test_put_color(&writer, h);

			/* refresh_frame_flags and the size. */
			test_put(&writer, h->refresh, 8U);
			test_put_size(&writer, h);
			test_put_render(&writer, h);
		} else {
			test_put(&writer, h->refresh, 8U);
			for (i = 0U; i < 3U; i++) {
				test_put(&writer, h->reference[i], 3U);
				test_put(&writer, h->sign_bias[i], 1U);
			}

			/* The first reference of the same size, if any. */
			for (i = 0U; i < 3U; i++) {
				test_put(&writer, h->found == i, 1U);
				if (h->found == i)
					break;
			}

			/* Its own size when none is. */
			if (h->found == TEST_NOT_FOUND)
				test_put_size(&writer, h);

			/* The render size and what the motion vectors need. */
			test_put_render(&writer, h);
			test_put(&writer, (unsigned)h->high_precision, 1U);
			test_put(&writer, (unsigned)h->switchable, 1U);
			if (h->switchable == 0)
				test_put(&writer, h->raw_filter, 2U);
		}
	}

	/* refresh_frame_context and the parallel mode. */
	if (h->resilient == 0) {
		test_put(&writer, (unsigned)h->refresh_context, 1U);
		test_put(&writer, (unsigned)h->parallel, 1U);
	}

	/* frame_context_idx. */
	test_put(&writer, h->context, 2U);

	/* loop_filter_params(). */
	test_put(&writer, h->level, 6U);
	test_put(&writer, h->sharpness, 3U);
	test_put(&writer, (unsigned)h->delta, 1U);
	if (h->delta != 0) {
		test_put(&writer, (unsigned)h->delta_update, 1U);
		if (h->delta_update != 0) {
			for (i = 0U; i < 4U; i++) {
				test_put(&writer, (h->reference_mask >> i) & 1U, 1U);
				if (((h->reference_mask >> i) & 1U) != 0U)
					test_put_signed(&writer, h->reference_delta[i], 6U);
			}

			/* The mode deltas. */
			for (i = 0U; i < 2U; i++) {
				test_put(&writer, (h->mode_mask >> i) & 1U, 1U);
				if (((h->mode_mask >> i) & 1U) != 0U)
					test_put_signed(&writer, h->mode_delta[i], 6U);
			}
		}
	}

	/* quantization_params(). */
	test_put(&writer, h->quantizer, 8U);
	test_put(&writer, h->y_dc != 0, 1U);
	if (h->y_dc != 0)
		test_put_signed(&writer, h->y_dc, 4U);

	/* The chroma DC delta. */
	test_put(&writer, h->uv_dc != 0, 1U);
	if (h->uv_dc != 0)
		test_put_signed(&writer, h->uv_dc, 4U);

	/* The chroma AC delta. */
	test_put(&writer, h->uv_ac != 0, 1U);
	if (h->uv_ac != 0)
		test_put_signed(&writer, h->uv_ac, 4U);

	/* segmentation_params(). */
	test_put(&writer, (unsigned)h->segmentation, 1U);
	if (h->segmentation != 0) {
		test_put(&writer, (unsigned)h->update_map, 1U);
		if (h->update_map != 0) {
			for (i = 0U; i < 7U; i++) {
				test_put(&writer, (h->tree_mask >> i) & 1U, 1U);
				if (((h->tree_mask >> i) & 1U) != 0U)
					test_put(&writer, h->tree[i], 8U);
			}

			/* temporal_update and the prediction probabilities. */
			test_put(&writer, (unsigned)h->temporal, 1U);
			if (h->temporal != 0) {
				for (i = 0U; i < 3U; i++) {
					test_put(&writer, (h->prediction_mask >> i) & 1U, 1U);
					if (((h->prediction_mask >> i) & 1U) != 0U)
						test_put(&writer, h->prediction[i], 8U);
				}
			}
		}

		/* The segments' feature data. */
		test_put(&writer, (unsigned)h->update_data, 1U);
		if (h->update_data != 0) {
			test_put(&writer, (unsigned)h->absolute, 1U);
			for (i = 0U; i < 8U; i++) {
				for (j = 0U; j < 4U; j++) {
					test_put(&writer, (h->enabled[i] >> j) & 1U, 1U);
					if (((h->enabled[i] >> j) & 1U) == 0U)
						continue;

					/* The size of the value, without its sign. */
					magnitude = h->value[i][j];
					if (magnitude < 0)
						magnitude = -magnitude;

					/* The magnitude, then the sign where the feature has one. */
					test_put(&writer, (unsigned)magnitude, bits[j]);
					if (with_sign[j] != 0)
						test_put(&writer, h->value[i][j] < 0, 1U);
				}
			}
		}
	}

	/* tile_info(): the column range comes from the width in superblocks. */
	superblocks = (h->width + 63U) / 64U;
	minimum = 0U;
	while ((64U << minimum) < superblocks)
		minimum++;

	/* The largest column count leaves at least four superblocks to a tile. */
	maximum = 1U;
	while ((superblocks >> maximum) >= 4U)
		maximum++;

	/* One step back from the first that is too many. */
	maximum--;
	for (i = minimum; i < h->columns_log2; i++)
		test_put(&writer, 1U, 1U);

	/* The increments end with a zero below the largest. */
	if (h->columns_log2 < maximum)
		test_put(&writer, 0U, 1U);

	/* tile_rows_log2. */
	test_put(&writer, h->rows_log2 != 0U, 1U);
	if (h->rows_log2 != 0U)
		test_put(&writer, h->rows_log2 - 1U, 1U);

	/* header_size_in_bytes and the trailing bits. */
	test_put(&writer, h->compressed, 16U);
	test_header_bytes = (writer.at + 7U) / 8U;

	/* Succeeded: the tiles end the frame, and give its size. */
	size = test_write_tiles(h, test_header_bytes);
	return size;
}

/* Writes the compressed header and the tiles after at, returning the frame's size. */
static size_t
test_write_tiles(
	const struct test_header *h,
	size_t at)
{
	unsigned i;
	unsigned length;

	/* The compressed header, then the tiles. */
	memset(test_packet + at, 0xaa, h->compressed);
	at += h->compressed;
	test_tile_count = 1U << (h->columns_log2 + h->rows_log2);
	for (i = 0U; i < test_tile_count && test_tile_count <= MEDIA_VP9_TILES; i++) {
		length = 1U + i % 5U;
		if (i + 1U < test_tile_count) {
			test_packet[at] = 0U;
			test_packet[at + 1U] = 0U;
			test_packet[at + 2U] = 0U;
			test_packet[at + 3U] = (unsigned char)length;
			at += 4U;
		}

		/* Where this tile is, and its length. */
		test_tile_offset[i] = at;
		test_tile_size[i] = length;
		memset(test_packet + at, 0x55, length);
		at += length;
	}

	/* Reports the frame's size. */
	return at;
}

/* Returns a shown key frame of the size, profile 0, with a compressed header of 4 bytes. */
static struct test_header
test_key(
	unsigned width,
	unsigned height)
{
	struct test_header h;

	/* Every field zero but what a key frame sets. */
	memset(&h, 0, sizeof(h));
	h.color_space = 2U;
	h.width = width;
	h.height = height;
	h.compressed = 4U;

	/* Reports the description. */
	return h;
}

/* Returns a shown inter frame of the size, whose size is that of its first reference. */
static struct test_header
test_inter(
	unsigned width,
	unsigned height)
{
	struct test_header h;

	/* A key frame's fields, made inter. */
	h = test_key(width, height);
	h.inter = 1;
	h.found = 0U;
	h.switchable = 1;

	/* Reports the description. */
	return h;
}

/* Reads test_packet from a copy of exactly size bytes, so that a read past it is caught. */
static int
test_read(
	const struct media_vp9_stream *stream,
	size_t size,
	struct media_vp9_frame *frame)
{
	struct media_vp9_stream before;
	unsigned char *copy;
	int error;

	/* An exact copy, so that a read past its end is caught. */
	copy = malloc(size != 0U ? size : 1U);
	if (copy == NULL)
		exit(2);

	/* The packet's bytes, and the stream as it was. */
	memcpy(copy, test_packet, size);
	memcpy(&before, stream, sizeof(before));
	error = media_vp9_header_read(stream, copy, size, frame);

	/* Reading a header never changes the stream. */
	test_check(memcmp(&before, stream, sizeof(before)) == 0, "stream unchanged by read", 1, 0);
	free(copy);

	/* Reports what the read reported. */
	if (error != 0)
		return error;

	/* Succeeded: the header was read. */
	return 0;
}

/* Writes, reads and takes a frame into the stream, returning how many pictures were released. */
static int
test_take(
	struct media_vp9_stream *stream,
	const struct test_header *h,
	uint32_t picture,
	struct media_vp9_frame *frame,
	uint32_t *released)
{
	size_t size;
	unsigned count;
	int error;

	/* The packet, read as the next frame. */
	size = test_write(h);
	error = test_read(stream, size, frame);
	test_check(error == 0, "take reads", error, 0);
	if (error != 0)
		return -1;

	/* The frame is taken into the stream. */
	media_vp9_stream_advance(stream, frame, picture, released, &count);

	/* Reports the number released. */
	return (int)count;
}

/* The superframe index. */
static void
test_split(void)
{
	static const unsigned char plain[5] = { 1, 2, 3, 4, 5 };
	struct media_vp9_piece pieces[MEDIA_VP9_FRAMES];
	unsigned char data[600];
	unsigned count;
	unsigned i;
	unsigned bytes;
	size_t at;
	int error;

	/* A packet with no index is one frame. */
	error = media_vp9_split(plain, sizeof(plain), pieces, &count);
	test_check(error == 0 && count == 1U && pieces[0].offset == 0U && pieces[0].size == 5U, "split plain", count, 1);

	/* Frames of 5 and 3 bytes with sizes of 1 to 4 bytes. */
	for (bytes = 1U; bytes <= 4U; bytes++) {
		memset(data, 0x11, sizeof(data));
		at = 8U;
		data[at++] = (unsigned char)(0xc0U | ((bytes - 1U) << 3) | 1U);
		memset(data + at, 0, 2U * bytes);
		data[at] = 5U;
		data[at + bytes] = 3U;
		at += 2U * bytes;
		data[at++] = data[8];
		error = media_vp9_split(data, at, pieces, &count);
		test_check(error == 0 && count == 2U, "split two", count, 2);
		test_check(pieces[0].offset == 0U && pieces[0].size == 5U, "split first", (long long)pieces[0].size, 5);
		test_check(pieces[1].offset == 5U && pieces[1].size == 3U, "split second", (long long)pieces[1].offset, 5);
	}

	/* Eight frames of one byte. */
	memset(data, 0x11, sizeof(data));
	at = 8U;
	data[at++] = 0xc7U;
	for (i = 0U; i < 8U; i++)
		data[at++] = 1U;

	/* The marker ends the index as it began it. */
	data[at++] = 0xc7U;
	error = media_vp9_split(data, at, pieces, &count);
	test_check(error == 0 && count == 8U && pieces[7].offset == 7U, "split eight", count, 8);

	/* A frame of size 0 is left out. */
	at = 4U;
	data[at++] = 0xc2U;
	data[at++] = 2U;
	data[at++] = 0U;
	data[at++] = 2U;
	data[at++] = 0xc2U;
	error = media_vp9_split(data, at, pieces, &count);
	test_check(error == 0 && count == 2U && pieces[1].offset == 2U, "split zero size", count, 2);

	/* Sizes past the frames are damage. */
	at = 4U;
	data[at++] = 0xc1U;
	data[at++] = 3U;
	data[at++] = 2U;
	data[at++] = 0xc1U;
	error = media_vp9_split(data, at, pieces, &count);
	test_check(error == EINVAL, "split too big", error, EINVAL);

	/* A first byte that differs from the last means there is no index. */
	at = 4U;
	data[at++] = 0xc0U;
	data[at++] = 2U;
	data[at++] = 0xc1U;
	error = media_vp9_split(data, at, pieces, &count);
	test_check(error == 0 && count == 1U && pieces[0].size == at, "split mismatch", count, 1);

	/* A packet shorter than its index has none. */
	data[0] = 0xdfU;
	error = media_vp9_split(data, 1U, pieces, &count);
	test_check(error == 0 && count == 1U && pieces[0].size == 1U, "split short", count, 1);
	error = media_vp9_split(data, 0U, pieces, &count);
	test_check(error == EINVAL && count == 0U, "split empty", error, EINVAL);
}

/* A key frame's fields. */
static void
test_key_frame(void)
{
	struct media_vp9_stream stream;
	struct media_vp9_frame frame;
	struct test_header h;
	uint32_t released[MEDIA_VP9_SLOTS];
	int count;

	/* A key frame of 352x288 with a smaller render size. */
	media_vp9_stream_reset(&stream);
	h = test_key(352U, 288U);
	h.render_width = 320U;
	h.render_height = 240U;
	h.level = 21U;
	h.sharpness = 3U;
	h.delta = 1;
	h.delta_update = 1;
	h.reference_mask = 0xaU;
	h.reference_delta[1] = -5;
	h.reference_delta[3] = 7;
	h.mode_mask = 0x2U;
	h.mode_delta[1] = -2;
	h.quantizer = 60U;
	h.y_dc = -3;
	h.uv_ac = 5;
	h.rows_log2 = 1U;
	h.context = 2U;
	h.refresh_context = 1;
	count = test_take(&stream, &h, 1U, &frame, released);
	test_check(count == 0, "key releases nothing", count, 0);
	test_check(frame.key == 1 && frame.show == 1 && frame.independent == 1, "key flags", frame.key, 1);
	test_check(frame.width == 352U && frame.height == 288U, "key size", frame.width, 352);
	test_check(frame.render_width == 320U && frame.render_height == 240U, "key render", frame.render_width, 320);
	test_check(frame.bit_depth == 8U && frame.subsampling_x == 1U && frame.subsampling_y == 1U && frame.color_space == 2U && frame.full_range == 0, "key format", frame.color_space, 2);
	test_check(frame.refresh == 0xffU, "key refresh", frame.refresh, 0xff);
	test_check(frame.loop_level == 21U && frame.loop_sharpness == 3U && frame.loop_delta == 1 && frame.loop_update == 1, "key loop", frame.loop_level, 21);
	test_check(frame.loop_reference[0] == 1 && frame.loop_reference[1] == -5 && frame.loop_reference[2] == -1 && frame.loop_reference[3] == 7, "key reference deltas", frame.loop_reference[1], -5);
	test_check(frame.loop_mode[0] == 0 && frame.loop_mode[1] == -2, "key mode deltas", frame.loop_mode[1], -2);
	test_check(frame.loop_reference_update == 0xaU && frame.loop_mode_update == 0x2U, "key update masks", frame.loop_reference_update, 0xa);
	test_check(frame.quantizer == 60U && frame.delta_y_dc == -3 && frame.delta_uv_dc == 0 && frame.delta_uv_ac == 5 && frame.lossless == 0, "key quantizer", frame.delta_y_dc, -3);
	test_check(frame.segmentation == 0 && frame.segment_tree[0] == 255U && frame.segment_prediction[2] == 255U, "key no segmentation", frame.segment_tree[0], 255);
	test_check(frame.tile_columns_log2 == 0U && frame.tile_rows_log2 == 1U, "key tiles", frame.tile_rows_log2, 1);
	test_check(frame.header_size == test_header_bytes && frame.compressed_size == 4U, "key header size", (long long)frame.header_size, (long long)test_header_bytes);
	test_check(frame.tile_offset[0] == test_tile_offset[0] && frame.tile_size[0] == 1U && frame.tile_offset[1] == test_tile_offset[1] && frame.tile_size[1] == 2U, "key tile data", (long long)frame.tile_offset[1], (long long)test_tile_offset[1]);
	test_check(frame.context == 2U && frame.refresh_context == 1 && frame.parallel == 0, "key context as coded", frame.context, 2);
	test_check(frame.previous_motion == 0, "key previous motion", frame.previous_motion, 0);
	test_check(stream.slots[0].present == 1 && stream.slots[7].picture == 1U && stream.slots[7].width == 352U, "key in slots", stream.slots[7].width, 352);

	/* Lossless is quantizer 0 with no delta. */
	h = test_key(64U, 64U);
	count = test_take(&stream, &h, 2U, &frame, released);
	test_check(frame.lossless == 1, "lossless", frame.lossless, 1);
	test_check(count == 1 && released[0] == 1U, "key replaces picture 1", count, 1);
	h.y_dc = 1;
	test_take(&stream, &h, 3U, &frame, released);
	test_check(frame.lossless == 0, "not lossless with a delta", frame.lossless, 0);
}

/* Inter frames: carried values, previous motion, releases and the context. */
static void
test_inter_frames(void)
{
	struct media_vp9_stream stream;
	struct media_vp9_frame frame;
	struct test_header h;
	uint32_t released[MEDIA_VP9_SLOTS];
	int count;

	/* A key frame that sets the loop filter's deltas. */
	media_vp9_stream_reset(&stream);
	h = test_key(352U, 288U);
	h.delta = 1;
	h.delta_update = 1;
	h.reference_mask = 0x2U;
	h.reference_delta[1] = -5;
	h.mode_mask = 0x1U;
	h.mode_delta[0] = 9;
	test_take(&stream, &h, 1U, &frame, released);

	/* An inter frame after it. */
	h = test_inter(352U, 288U);
	h.refresh = 0x01U;
	h.reference[0] = 0U;
	h.reference[1] = 1U;
	h.reference[2] = 2U;
	h.sign_bias[2] = 1U;
	h.high_precision = 1;
	h.delta = 1;
	h.render_width = 0U;
	count = test_take(&stream, &h, 2U, &frame, released);
	test_check(count == 0, "picture 1 still in slots", count, 0);
	test_check(frame.independent == 0 && frame.previous_motion == 1, "previous motion", frame.previous_motion, 1);
	test_check(frame.reference[1] == 1U && frame.reference_width[2] == 352U && frame.reference_height[2] == 288U, "reference sizes", frame.reference_width[2], 352);
	test_check(frame.sign_bias[0] == 0U && frame.sign_bias[2] == 0U && frame.sign_bias[3] == 1U, "sign bias by kind", frame.sign_bias[3], 1);
	test_check(frame.width == 352U && frame.render_width == 352U, "size from reference", frame.width, 352);
	test_check(frame.high_precision_mv == 1 && frame.filter == MEDIA_VP9_FILTER_SWITCHABLE, "motion settings", frame.filter, 4);
	test_check(frame.loop_reference[1] == -5 && frame.loop_mode[0] == 9 && frame.loop_reference_update == 0U, "carried deltas", frame.loop_reference[1], -5);
	test_check(frame.bit_depth == 8U && frame.color_space == 2U, "color from the key frame", frame.color_space, 2);

	/* Refreshing the other seven slots releases picture 1 once. */
	h.refresh = 0xfeU;
	count = test_take(&stream, &h, 3U, &frame, released);
	test_check(count == 1 && released[0] == 1U, "picture 1 released once", count, 1);
	test_check(stream.slots[0].picture == 2U && stream.slots[7].picture == 3U, "slots after", stream.slots[7].picture, 3);

	/* A hidden frame does not allow the next one's previous motion. */
	h.refresh = 0U;
	h.hidden = 1;
	count = test_take(&stream, &h, 4U, &frame, released);
	test_check(count == 0 && frame.show == 0, "hidden", frame.show, 0);
	h.hidden = 0;
	test_take(&stream, &h, 5U, &frame, released);
	test_check(frame.previous_motion == 0, "after a hidden frame", frame.previous_motion, 0);
	test_take(&stream, &h, 6U, &frame, released);
	test_check(frame.previous_motion == 1, "after a shown frame", frame.previous_motion, 1);

	/* Error resilient: independent, the defaults, the coded context, and no previous motion. */
	h.resilient = 1;
	h.context = 3U;
	test_take(&stream, &h, 7U, &frame, released);
	test_check(frame.independent == 1 && frame.context == 3U, "independent with a coded context", frame.context, 3);
	test_check(frame.refresh_context == 0 && frame.parallel == 1 && frame.previous_motion == 0, "error resilient", frame.parallel, 1);
	test_check(frame.loop_reference[0] == 1 && frame.loop_reference[1] == 0 && frame.loop_reference[2] == -1 && frame.loop_reference[3] == -1, "default reference deltas", frame.loop_reference[1], 0);
	test_check(frame.loop_mode[0] == 0 && frame.loop_mode[1] == 0, "default mode deltas", frame.loop_mode[0], 0);

	/* An intra-only frame starts from the defaults too and reads its reset_frame_context. */
	h = test_inter(352U, 288U);
	h.hidden = 1;
	h.intra_only = 1;
	h.reset_context = 2U;
	h.context = 1U;
	h.refresh = 0x10U;
	test_take(&stream, &h, 8U, &frame, released);
	test_check(frame.intra_only == 1 && frame.independent == 1 && frame.reset_context == 2U && frame.context == 1U, "intra-only", frame.reset_context, 2);
	test_check(frame.color_space == 1U && frame.bit_depth == 8U && frame.subsampling_x == 1U && frame.full_range == 0 && frame.previous_motion == 0, "intra-only profile 0 format", frame.color_space, 1);
}

/* The four coded filters and the switchable one. */
static void
test_filters(void)
{
	static const unsigned want[4] = { MEDIA_VP9_FILTER_SMOOTH, MEDIA_VP9_FILTER_REGULAR, MEDIA_VP9_FILTER_SHARP, MEDIA_VP9_FILTER_BILINEAR };
	struct media_vp9_stream stream;
	struct media_vp9_frame frame;
	struct test_header h;
	uint32_t released[MEDIA_VP9_SLOTS];
	unsigned i;

	/* A key frame in every slot. */
	media_vp9_stream_reset(&stream);
	h = test_key(64U, 64U);
	test_take(&stream, &h, 1U, &frame, released);
	for (i = 0U; i < 4U; i++) {
		h = test_inter(64U, 64U);
		h.switchable = 0;
		h.raw_filter = i;
		test_take(&stream, &h, 2U + i, &frame, released);
		test_check(frame.filter == want[i], "filter", frame.filter, want[i]);
	}
}

/* Explicit sizes and the range a reference may have. */
static void
test_scaling(void)
{
	static const struct {
		unsigned width;
		unsigned height;
		int want;
	} cases[] = {
		{ 352U, 288U, 0 }, { 176U, 144U, 0 }, { 175U, 144U, ENOENT }, { 176U, 143U, ENOENT },
		{ 5632U, 4608U, 0 }, { 5633U, 4608U, ENOENT }, { 5632U, 4609U, ENOENT }
	};
	struct media_vp9_stream stream;
	struct media_vp9_frame frame;
	struct test_header h;
	uint32_t released[MEDIA_VP9_SLOTS];
	unsigned i;
	int error;

	/* A key frame of 352x288 as the reference. */
	media_vp9_stream_reset(&stream);
	h = test_key(352U, 288U);
	test_take(&stream, &h, 1U, &frame, released);
	for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++) {
		h = test_inter(cases[i].width, cases[i].height);
		h.found = TEST_NOT_FOUND;

		/* Past 64 superblocks a frame has at least two columns. */
		if (cases[i].width > 4096U)
			h.columns_log2 = 1U;

		/* Read, and refused or sized as the case says. */
		error = test_read(&stream, test_write(&h), &frame);
		test_check(error == cases[i].want, "scale range", error, cases[i].want);
		if (error == 0)
			test_check(frame.width == cases[i].width && frame.height == cases[i].height, "explicit size", frame.width, cases[i].width);
	}

	/* One reference in range is enough. */
	h = test_inter(1000U, 1000U);
	h.hidden = 1;
	h.intra_only = 1;
	h.refresh = 0x02U;
	test_take(&stream, &h, 2U, &frame, released);
	h = test_inter(352U, 288U);
	h.found = TEST_NOT_FOUND;
	h.reference[0] = 1U;
	h.reference[1] = 1U;
	h.reference[2] = 1U;
	error = test_read(&stream, test_write(&h), &frame);
	test_check(error == ENOENT, "all references too large", error, ENOENT);
	h.reference[2] = 0U;
	error = test_read(&stream, test_write(&h), &frame);
	test_check(error == 0, "one reference in range", error, 0);

	/* found_ref of the second and third reference takes their sizes. */
	h = test_inter(1000U, 1000U);
	h.reference[1] = 1U;
	h.found = 1U;
	error = test_read(&stream, test_write(&h), &frame);
	test_check(error == 0 && frame.width == 1000U, "size from the second reference", frame.width, 1000);
	h = test_inter(1000U, 1000U);
	h.reference[2] = 1U;
	h.found = 2U;
	error = test_read(&stream, test_write(&h), &frame);
	test_check(error == 0 && frame.height == 1000U, "size from the third reference", frame.height, 1000);
}

/* The profiles, depths, subsamplings and their checks against references. */
static void
test_formats(void)
{
	static const struct {
		unsigned profile;
		int twelve;
		unsigned color_space;
		unsigned sub_x;
		unsigned sub_y;
		unsigned depth;
		unsigned want_x;
		unsigned want_y;
		int full;
	} cases[] = {
		{ 0U, 0, 2U, 0U, 0U, 8U, 1U, 1U, 0 },
		{ 1U, 0, 2U, 1U, 0U, 8U, 1U, 0U, 0 },
		{ 1U, 0, 5U, 0U, 1U, 8U, 0U, 1U, 0 },
		{ 1U, 0, 7U, 0U, 0U, 8U, 0U, 0U, 1 },
		{ 2U, 0, 2U, 0U, 0U, 10U, 1U, 1U, 0 },
		{ 2U, 1, 5U, 0U, 0U, 12U, 1U, 1U, 0 },
		{ 3U, 0, 2U, 1U, 0U, 10U, 1U, 0U, 0 },
		{ 3U, 1, 7U, 0U, 0U, 12U, 0U, 0U, 1 }
	};
	struct media_vp9_stream stream;
	struct media_vp9_frame frame;
	struct test_header h;
	uint32_t released[MEDIA_VP9_SLOTS];
	unsigned i;
	int error;

	/* Each profile and format from an empty stream. */
	for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++) {
		media_vp9_stream_reset(&stream);
		h = test_key(128U, 128U);
		h.profile = cases[i].profile;
		h.twelve = cases[i].twelve;
		h.color_space = cases[i].color_space;
		h.sub_x = cases[i].sub_x;
		h.sub_y = cases[i].sub_y;
		test_take(&stream, &h, 1U, &frame, released);
		test_check(frame.profile == cases[i].profile && frame.bit_depth == cases[i].depth, "profile depth", frame.bit_depth, cases[i].depth);
		test_check(frame.subsampling_x == cases[i].want_x && frame.subsampling_y == cases[i].want_y, "subsampling", frame.subsampling_x, cases[i].want_x);
		test_check(frame.color_space == cases[i].color_space && frame.full_range == cases[i].full, "color", frame.full_range, cases[i].full);

		/* An inter frame has the same format, taken from the stream. */
		h = test_inter(128U, 128U);
		h.profile = cases[i].profile;
		test_take(&stream, &h, 2U, &frame, released);
		test_check(frame.bit_depth == cases[i].depth && frame.subsampling_y == cases[i].want_y && frame.color_space == cases[i].color_space, "inter format", frame.bit_depth, cases[i].depth);
	}

	/* A stream's color changes only when the frame is taken, and a reference of another depth is refused. */
	media_vp9_stream_reset(&stream);
	h = test_key(128U, 128U);
	h.profile = 2U;
	h.color_space = 2U;
	test_take(&stream, &h, 1U, &frame, released);
	h = test_inter(128U, 128U);
	h.profile = 2U;
	h.hidden = 1;
	h.intra_only = 1;
	h.twelve = 1;
	h.color_space = 5U;
	h.refresh = 0x20U;
	error = test_read(&stream, test_write(&h), &frame);
	test_check(error == 0 && stream.bit_depth == 10U && stream.color_space == 2U, "color not taken by a read", stream.bit_depth, 10);
	test_take(&stream, &h, 2U, &frame, released);
	test_check(stream.bit_depth == 12U && stream.color_space == 5U, "color taken", stream.bit_depth, 12);
	h = test_inter(128U, 128U);
	h.profile = 2U;
	error = test_read(&stream, test_write(&h), &frame);
	test_check(error == ENOENT, "reference of another depth", error, ENOENT);
	h.reference[0] = 5U;
	h.reference[1] = 5U;
	h.reference[2] = 5U;
	error = test_read(&stream, test_write(&h), &frame);
	test_check(error == 0 && frame.bit_depth == 12U, "references of the new depth", frame.bit_depth, 12);

	/* And one of another subsampling. */
	media_vp9_stream_reset(&stream);
	h = test_key(128U, 128U);
	h.profile = 1U;
	test_take(&stream, &h, 1U, &frame, released);
	h = test_inter(128U, 128U);
	h.profile = 1U;
	h.hidden = 1;
	h.intra_only = 1;
	h.sub_x = 1U;
	h.refresh = 0x04U;
	test_take(&stream, &h, 2U, &frame, released);
	h = test_inter(128U, 128U);
	h.profile = 1U;
	error = test_read(&stream, test_write(&h), &frame);
	test_check(error == ENOENT, "reference of another subsampling", error, ENOENT);

	/* RGB has no meaning in profiles 0 and 2, and reserved bits must be 0. */
	h = test_key(64U, 64U);
	h.color_space = 7U;
	error = test_read(&stream, test_write(&h), &frame);
	test_check(error == EINVAL, "RGB in profile 0", error, EINVAL);
	h.profile = 2U;
	error = test_read(&stream, test_write(&h), &frame);
	test_check(error == EINVAL, "RGB in profile 2", error, EINVAL);
	h = test_key(64U, 64U);
	h.profile = 1U;
	h.reserved = 1U;
	error = test_read(&stream, test_write(&h), &frame);
	test_check(error == EINVAL, "color reserved", error, EINVAL);
}

/* Slots that hold nothing. */
static void
test_empty_slots(void)
{
	struct media_vp9_stream stream;
	struct media_vp9_frame frame;
	struct test_header h;
	uint32_t released[MEDIA_VP9_SLOTS];
	int error;

	/* With empty slots an inter frame has no reference. */
	media_vp9_stream_reset(&stream);
	h = test_inter(64U, 64U);
	h.found = TEST_NOT_FOUND;
	error = test_read(&stream, test_write(&h), &frame);
	test_check(error == ENOENT, "inter with no picture", error, ENOENT);
	h.found = 0U;
	error = test_read(&stream, test_write(&h), &frame);
	test_check(error == ENOENT, "size from no picture", error, ENOENT);
	h.show_existing = 1;
	error = test_read(&stream, test_write(&h), &frame);
	test_check(error == ENOENT, "show an empty slot", error, ENOENT);

	/* An intra-only frame can start a stream. */
	h = test_inter(64U, 64U);
	h.hidden = 1;
	h.intra_only = 1;
	h.refresh = 0x03U;
	test_take(&stream, &h, 1U, &frame, released);
	h = test_inter(64U, 64U);
	h.reference[1] = 1U;
	error = test_read(&stream, test_write(&h), &frame);
	test_check(error == 0, "references present", error, 0);
	h.reference[2] = 2U;
	error = test_read(&stream, test_write(&h), &frame);
	test_check(error == ENOENT, "one reference absent", error, ENOENT);
}

/* A frame that shows a slot. */
static void
test_show_existing(void)
{
	struct media_vp9_stream stream;
	struct media_vp9_stream before;
	struct media_vp9_frame frame;
	struct test_header h;
	uint32_t released[MEDIA_VP9_SLOTS];
	unsigned count;
	size_t size;
	int error;

	/* A key frame fills every slot with picture 9. */
	media_vp9_stream_reset(&stream);
	h = test_key(64U, 64U);
	test_take(&stream, &h, 9U, &frame, released);
	h = test_key(64U, 64U);
	h.show_existing = 1;
	h.show_slot = 3U;
	size = test_write(&h);

	/* Bytes after the one byte of the header are not looked at. */
	memset(test_packet + size, 0xff, 8U);
	error = test_read(&stream, size + 8U, &frame);
	test_check(error == 0 && frame.show_existing == 1 && frame.show_slot == 3U && size == 1U, "show slot", frame.show_slot, 3);
	test_check(frame.width == 0U && frame.key == 0 && frame.refresh == 0U, "no other field", frame.width, 0);
	test_check(stream.slots[frame.show_slot].picture == 9U, "slot picture", stream.slots[3].picture, 9);
	memcpy(&before, &stream, sizeof(before));
	media_vp9_stream_advance(&stream, &frame, 10U, released, &count);
	test_check(count == 0U && memcmp(&before, &stream, sizeof(before)) == 0, "show changes nothing", count, 0);
}

/* The segmentation values that carry over and the frames that drop them. */
static void
test_segmentation(void)
{
	struct media_vp9_stream stream;
	struct media_vp9_frame frame;
	struct test_header h;
	uint32_t released[MEDIA_VP9_SLOTS];

	/* A key frame with segmentation and its map. */
	media_vp9_stream_reset(&stream);
	h = test_key(64U, 64U);
	h.segmentation = 1;
	h.update_map = 1;
	h.tree_mask = 0x05U;
	h.tree[0] = 17U;
	h.tree[2] = 200U;
	h.temporal = 1;
	h.prediction_mask = 0x02U;
	h.prediction[1] = 99U;
	h.update_data = 1;
	h.enabled[0] = 0x1U;
	h.value[0][0] = -40;
	h.enabled[3] = 0xeU;
	h.value[3][1] = -20;
	h.value[3][2] = 2;
	test_take(&stream, &h, 1U, &frame, released);
	test_check(frame.segment_update_map == 1 && frame.segment_temporal == 1 && frame.segment_update_data == 1 && frame.segment_absolute == 0, "segmentation flags", frame.segment_temporal, 1);
	test_check(frame.segment_tree[0] == 17U && frame.segment_tree[1] == 255U && frame.segment_tree[2] == 200U, "tree probabilities", frame.segment_tree[2], 200);
	test_check(frame.segment_prediction[0] == 255U && frame.segment_prediction[1] == 99U, "prediction probabilities", frame.segment_prediction[1], 99);
	test_check(frame.segment_enabled[0] == 1U && frame.segment_value[0][0] == -40, "segment 0", frame.segment_value[0][0], -40);
	test_check(frame.segment_enabled[3] == 0xeU && frame.segment_value[3][1] == -20 && frame.segment_value[3][2] == 2 && frame.segment_value[3][3] == 0, "segment 3", frame.segment_value[3][1], -20);
	test_check(frame.segment_enabled[1] == 0U && frame.segment_value[1][0] == 0, "segment 1 off", frame.segment_enabled[1], 0);

	/* Without new data or map the values carry and the probabilities are 255. */
	h = test_inter(64U, 64U);
	h.segmentation = 1;
	test_take(&stream, &h, 2U, &frame, released);
	test_check(frame.segment_value[0][0] == -40 && frame.segment_enabled[3] == 0xeU, "values carry", frame.segment_value[0][0], -40);
	test_check(frame.segment_tree[0] == 255U && frame.segment_prediction[1] == 255U, "probabilities not carried", frame.segment_tree[0], 255);

	/* A frame without segmentation gives none, and the stream keeps them. */
	h = test_inter(64U, 64U);
	test_take(&stream, &h, 3U, &frame, released);
	test_check(frame.segmentation == 0 && frame.segment_enabled[0] == 0U && frame.segment_value[0][0] == 0, "off gives nothing", frame.segment_value[0][0], 0);
	h.segmentation = 1;
	test_take(&stream, &h, 4U, &frame, released);
	test_check(frame.segment_value[0][0] == -40, "kept through an off frame", frame.segment_value[0][0], -40);

	/* An independent frame without segmentation still drops them. */
	h = test_inter(64U, 64U);
	h.resilient = 1;
	test_take(&stream, &h, 5U, &frame, released);
	h = test_inter(64U, 64U);
	h.segmentation = 1;
	test_take(&stream, &h, 6U, &frame, released);
	test_check(frame.segment_value[0][0] == 0 && frame.segment_enabled[3] == 0U, "dropped by independence", frame.segment_value[0][0], 0);

	/* One with segmentation and no data starts from none too, and absolute data carries. */
	h.update_data = 1;
	h.absolute = 1;
	h.enabled[7] = 0x3U;
	h.value[7][0] = 100;
	h.value[7][1] = 33;
	test_take(&stream, &h, 7U, &frame, released);
	h.update_data = 0;
	test_take(&stream, &h, 8U, &frame, released);
	test_check(frame.segment_absolute == 1 && frame.segment_value[7][0] == 100 && frame.segment_value[7][1] == 33, "absolute carries", frame.segment_value[7][0], 100);
	h.resilient = 1;
	test_take(&stream, &h, 9U, &frame, released);
	test_check(frame.segment_absolute == 0 && frame.segment_value[7][0] == 0 && frame.segment_enabled[7] == 0U, "independent with no data", frame.segment_value[7][0], 0);
}

/* The tile layout at widths that allow many columns. */
static void
test_tiles(void)
{
	static const struct {
		unsigned width;
		unsigned columns;
		unsigned rows;
		int want;
	} cases[] = {
		{ 4096U, 4U, 2U, 0 }, { 8192U, 5U, 2U, 0 }, { 16384U, 6U, 2U, 0 },
		{ 32768U, 6U, 0U, 0 }, { 32768U, 7U, 0U, EINVAL }, { 512U, 0U, 0U, 0 }, { 1024U, 2U, 0U, 0 }
	};
	struct media_vp9_stream stream;
	struct media_vp9_frame frame;
	struct test_header h;
	unsigned i;
	unsigned t;
	size_t size;
	int error;

	/* Each width from an empty stream. */
	media_vp9_stream_reset(&stream);
	for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++) {
		h = test_key(cases[i].width, 64U);
		h.columns_log2 = cases[i].columns;
		h.rows_log2 = cases[i].rows;
		size = test_write(&h);
		if (cases[i].want != 0) {
			/* The refused header's tiles were not written. */
			size = test_header_bytes + 4U;
		}

		/* Read with the tiles the case asked for. */
		error = test_read(&stream, size, &frame);
		test_check(error == cases[i].want, "tile columns", error, cases[i].want);
		if (error != 0)
			continue;

		/* The counts, then each tile's place. */
		test_check(frame.tile_columns_log2 == cases[i].columns && frame.tile_rows_log2 == cases[i].rows, "tile counts", frame.tile_columns_log2, cases[i].columns);
		for (t = 0U; t < test_tile_count; t++)
			test_check(frame.tile_offset[t] == test_tile_offset[t] && frame.tile_size[t] == test_tile_size[t], "tile", (long long)frame.tile_offset[t], (long long)test_tile_offset[t]);
	}
}

/* Damaged headers and cut frames. */
static void
test_broken(void)
{
	struct media_vp9_stream stream;
	struct media_vp9_frame frame;
	struct test_header h;
	size_t size;
	size_t cut;
	size_t last;
	int error;

	/* A frame of two tile rows, and where its last tile starts. */
	media_vp9_stream_reset(&stream);
	h = test_key(352U, 288U);
	h.rows_log2 = 1U;
	size = test_write(&h);
	last = test_tile_offset[test_tile_count - 1U];

	/* Every cut is damage until the last tile has a byte; after that the last tile takes the rest. */
	for (cut = 0U; cut <= size; cut++) {
		error = test_read(&stream, cut, &frame);
		if (cut <= last)
			test_check(error == EINVAL, "cut frame", error, EINVAL);
		else
			test_check(error == 0 && frame.tile_size[1] == cut - last, "cut last tile", error, 0);
	}

	/* A wrong marker or sync code. */
	test_packet[0] ^= 0x40U;
	error = test_read(&stream, size, &frame);
	test_check(error == EINVAL, "frame marker", error, EINVAL);
	size = test_write(&h);
	test_packet[2] ^= 0x10U;
	error = test_read(&stream, size, &frame);
	test_check(error == EINVAL, "sync code", error, EINVAL);

	/* A compressed header of no bytes, or past the frame. */
	h.compressed = 0U;
	error = test_read(&stream, test_write(&h), &frame);
	test_check(error == EINVAL, "no compressed header", error, EINVAL);
	h.compressed = 4U;
	size = test_write(&h);
	error = test_read(&stream, test_header_bytes + 3U, &frame);
	test_check(error == EINVAL, "compressed header cut", error, EINVAL);

	/* A tile size larger than the bytes left. */
	size = test_write(&h);
	test_packet[test_tile_offset[0] - 4U] = 0xffU;
	error = test_read(&stream, size, &frame);
	test_check(error == EINVAL, "tile size too big", error, EINVAL);
}

/* Reads a whole file, or exits. */
static size_t
test_load(
	const char *path,
	unsigned char *buffer)
{
	FILE *input;
	size_t size;

	/* The whole file. */
	input = fopen(path, "rb");
	if (input == NULL)
		exit(2);

	/* One that fills the buffer is a failure too. */
	size = fread(buffer, 1, TEST_FILE_MAX, input);
	fclose(input);
	if (size == 0U || size == TEST_FILE_MAX)
		exit(2);

	/* Reports the size. */
	return size;
}

/* Lists the packets of an IVF file. */
static unsigned
test_ivf_packets(
	const unsigned char *file,
	size_t size,
	size_t *offset,
	size_t *length)
{
	unsigned count;
	size_t at;
	size_t bytes;

	/* The file's header is 32 bytes and each packet's 12: its size and its time. */
	count = 0U;
	at = 32U;
	while (at + 12U <= size && count < TEST_FRAMES) {
		bytes = (size_t)file[at] | ((size_t)file[at + 1U] << 8) | ((size_t)file[at + 2U] << 16) | ((size_t)file[at + 3U] << 24);
		at += 12U;
		if (bytes > size - at)
			exit(2);

		/* Where this packet lies. */
		offset[count] = at;
		length[count] = bytes;
		count++;
		at += bytes;
	}

	/* Reports how many. */
	return count;
}

/* Reads every frame of a stream and compares what comes out with ffprobe's frames. */
static void
test_stream(
	char **argv)
{
	static unsigned char file[TEST_FILE_MAX];
	static size_t offset[TEST_FRAMES];
	static size_t length[TEST_FRAMES];
	struct media_vp9_piece pieces[MEDIA_VP9_FRAMES];
	struct media_vp9_stream stream;
	struct media_vp9_frame frame;
	uint32_t released[MEDIA_VP9_SLOTS];
	static int live[TEST_FRAMES * MEDIA_VP9_FRAMES + 1U];
	FILE *probe;
	size_t size;
	unsigned packets;
	unsigned count;
	unsigned released_count;
	unsigned picture;
	unsigned hidden;
	unsigned shown;
	unsigned keys;
	unsigned p;
	unsigned i;
	unsigned t;
	unsigned n;
	unsigned gap;
	unsigned width;
	unsigned height;
	int key;
	int scanned;
	int error;
	const unsigned char *data;

	/* The stream, and ffprobe's list of its frames. */
	size = test_load(argv[2], file);
	probe = fopen(argv[3], "r");
	if (probe == NULL)
		exit(2);

	/* Its packets, and an empty stream. */
	packets = test_ivf_packets(file, size, offset, length);
	media_vp9_stream_reset(&stream);
	picture = 0U;
	hidden = 0U;
	shown = 0U;
	keys = 0U;
	for (p = 0U; p < packets; p++) {
		error = media_vp9_split(file + offset[p], length[p], pieces, &count);
		test_check(error == 0 && count >= 1U, "split", error, 0);
		for (i = 0U; i < count; i++) {
			data = file + offset[p] + pieces[i].offset;
			error = media_vp9_header_read(&stream, data, pieces[i].size, &frame);
			test_check(error == 0, "frame read", error, 0);
			if (error != 0)
				continue;

			/* A coded frame is checked and taken into the stream. */
			if (frame.show_existing == 0) {
				n = 1U << (frame.tile_columns_log2 + frame.tile_rows_log2);
				test_check(frame.tile_offset[n - 1U] + frame.tile_size[n - 1U] == pieces[i].size, "tiles fill the frame", (long long)(frame.tile_offset[n - 1U] + frame.tile_size[n - 1U]), (long long)pieces[i].size);

				/* Four bytes of size stand before every tile but the last. */
				gap = 0U;
				if (n > 1U)
					gap = 4U;

				/* The first tile starts after the headers. */
				test_check(frame.tile_offset[0] == frame.header_size + frame.compressed_size + gap, "first tile", (long long)frame.tile_offset[0], (long long)(frame.header_size + frame.compressed_size));
				for (t = 1U; t < n; t++) {
					/* This tile starts after its size, where it has one. */
					gap = 0U;
					if (t + 1U < n)
						gap = 4U;

					/* It follows the one before. */
					test_check(frame.tile_offset[t] == frame.tile_offset[t - 1U] + frame.tile_size[t - 1U] + gap, "tiles follow", (long long)frame.tile_offset[t], 0);
				}

				/* The format ffprobe gave. */
				test_check(frame.profile == (unsigned)atoi(argv[4]) && frame.bit_depth == (unsigned)atoi(argv[5]), "stream format", frame.bit_depth, atoi(argv[5]));
				test_check(frame.subsampling_x == (unsigned)atoi(argv[6]) && frame.subsampling_y == (unsigned)atoi(argv[7]), "stream subsampling", frame.subsampling_x, atoi(argv[6]));
				picture++;
				media_vp9_stream_advance(&stream, &frame, picture, released, &released_count);
				live[picture] = 1;
				for (t = 0U; t < released_count; t++) {
					test_check(live[released[t]] == 1, "released a live picture", released[t], 1);
					live[released[t]] = 0;
				}

				/* A hidden frame has no line in ffprobe's list. */
				if (frame.show == 0) {
					hidden++;
					continue;
				}
			}

			/* A shown frame is the next of ffprobe's: key, width and height. */
			shown++;
			scanned = fscanf(probe, "%d,%u,%u", &key, &width, &height);
			test_check(scanned == 3, "ffprobe has the frame", scanned, 3);
			if (scanned != 3 || frame.show_existing != 0)
				continue;

			/* As ffprobe says. */
			test_check(frame.width == width && frame.height == height, "size as ffprobe", frame.width, width);
			test_check(frame.key == key, "key as ffprobe", frame.key, key);
			keys += (unsigned)frame.key;
		}
	}

	/* ffprobe's list is used up. */
	scanned = fscanf(probe, "%d,%u,%u", &key, &width, &height);
	test_check(scanned != 3, "no frame of ffprobe left", scanned, 0);
	fclose(probe);
	printf("stream %s: %u shown, %u hidden, %u key\n", argv[2], shown, hidden, keys);
	test_check(shown > 0U && keys > 0U, "frames and keys", shown, 1);
}

/* Feeds cut and changed copies of the frames of a stream. */
static void
test_damage(
	const char *path)
{
	static unsigned char file[TEST_FILE_MAX];
	static size_t offset[TEST_FRAMES];
	static size_t length[TEST_FRAMES];
	static size_t piece_offset[TEST_FRAMES];
	static size_t piece_length[TEST_FRAMES];
	struct media_vp9_piece pieces[MEDIA_VP9_FRAMES];
	struct media_vp9_stream stream;
	struct media_vp9_frame frame;
	uint32_t released[MEDIA_VP9_SLOTS];
	unsigned char *copy;
	size_t size;
	size_t bytes;
	size_t at;
	size_t span;
	uint32_t draw;
	unsigned packets;
	unsigned count;
	unsigned released_count;
	unsigned frames;
	unsigned p;
	unsigned i;
	unsigned n;
	unsigned which;
	unsigned tiles;
	unsigned results[3];
	int error;

	/* Lists the frames of the stream and takes them into the stream, so that damaged inter frames meet real slots. */
	size = test_load(path, file);
	packets = test_ivf_packets(file, size, offset, length);
	media_vp9_stream_reset(&stream);
	frames = 0U;
	for (p = 0U; p < packets; p++) {
		error = media_vp9_split(file + offset[p], length[p], pieces, &count);
		if (error != 0)
			exit(2);

		/* Each frame of the packet is kept and taken. */
		for (i = 0U; i < count && frames < TEST_FRAMES; i++) {
			piece_offset[frames] = offset[p] + pieces[i].offset;
			piece_length[frames] = pieces[i].size;
			error = media_vp9_header_read(&stream, file + piece_offset[frames], piece_length[frames], &frame);
			if (error != 0)
				exit(2);

			/* Taken as the next picture. */
			media_vp9_stream_advance(&stream, &frame, frames + 1U, released, &released_count);
			frames++;
		}
	}

	/* Copies cut short or with one byte changed. */
	memset(results, 0, sizeof(results));
	for (n = 0U; n < TEST_DAMAGED; n++) {
		which = test_random() % frames;
		bytes = piece_length[which];
		if (n % 2U == 0U)
			bytes = test_random() % (bytes + 1U);

		/* An exact copy, so that a read past its end is caught. */
		copy = malloc(bytes != 0U ? bytes : 1U);
		if (copy == NULL)
			exit(2);

		/* The frame's bytes, in the copy. */
		memcpy(copy, file + piece_offset[which], bytes);

		/* Changes one byte, mostly in the header. */
		if (n % 2U != 0U) {
			at = test_random() % bytes;

			/* Three times in four the byte is one of the first 32. */
			draw = test_random();
			if (draw % 4U != 0U) {
				span = bytes;
				if (span > 32U)
					span = 32U;

				/* A byte within that span. */
				at = test_random() % span;
			}

			/* The byte is changed. */
			copy[at] ^= (unsigned char)(1U + test_random() % 255U);
		}

		/* Read, damaged or not. */
		error = media_vp9_header_read(&stream, copy, bytes, &frame);
		test_check(error == 0 || error == EINVAL || error == ENOENT, "damaged result", error, 0);
		if (error == 0)
			results[0]++;
		else if (error == EINVAL)
			results[1]++;
		else
			results[2]++;

		/* A frame that was read keeps its tiles inside itself. */
		if (error == 0 && frame.show_existing == 0) {
			tiles = 1U << (frame.tile_columns_log2 + frame.tile_rows_log2);
			test_check(tiles <= MEDIA_VP9_TILES, "tiles within the list", tiles, MEDIA_VP9_TILES);
			for (i = 0U; i < tiles; i++)
				test_check(frame.tile_offset[i] <= bytes && frame.tile_size[i] <= bytes - frame.tile_offset[i], "tile inside the frame", (long long)frame.tile_offset[i], (long long)bytes);
		}

		/* The same bytes as a packet. */
		error = media_vp9_split(copy, bytes, pieces, &count);
		for (i = 0U; error == 0 && i < count; i++)
			test_check(pieces[i].offset <= bytes && pieces[i].size <= bytes - pieces[i].offset, "piece inside the packet", (long long)pieces[i].offset, (long long)bytes);

		/* The copy goes. */
		free(copy);
	}

	/* The tally. */
	printf("damage %s: %u read, %u damaged, %u missing\n", path, results[0], results[1], results[2]);
}
