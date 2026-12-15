/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit tests for Bresenham rate generation, feedback decoding, the copy
 * between the audio ring and a transfer buffer across the wraparound, and the
 * packet layout of a transfer buffer.
 *
 * Build and run:
 *   cc -Wall -Wextra -Werror -std=c99 -Iinclude \
 *     src/drivers/usb/usb-audio-pcm.c tests/usb-audio-stream-host-test.c \
 *     -o build/usb-audio-stream-host-test && ./build/usb-audio-stream-host-test
 *
 * A failed check prints a FAIL line and the test exits non-zero, so the
 * mutation script (usb-audio-stream-host-test-mutations.sh) can count it.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <drivers/usb/usb-audio-pcm.h>

/* The ring the audio framework gives a driver: 8 fragments of 4096 bytes. */
#define TEST_RING_BYTES		32768U

/* The most packets one transfer holds. */
#define TEST_PACKETS_MAX	32U

/* The most bytes one packet holds (a high-speed 1024-byte endpoint). */
#define TEST_PACKET_BYTES_MAX	1024U

/* Counts of the checks made and of those that failed. */
static unsigned checks;
static unsigned failures;

/* The ring, and the transfer buffer a URB would own. */
static uint8_t test_ring[TEST_RING_BYTES];
static uint8_t test_buffer[TEST_PACKETS_MAX * TEST_PACKET_BYTES_MAX];

/* Records one check; a failed one prints where it was. */
#define CHECK(condition) \
	check_record((condition), #condition, __LINE__)

static void check_record(int ok, const char *text, int line);
static uint8_t test_pattern(uint32_t k);
static void test_playback_one(uint32_t rate, uint32_t packets_per_sec,
    uint32_t frame_bytes, unsigned packets_per_urb, uint32_t seconds);
static void test_bresenham_44100_fs_and_hs(void);
static void test_feedback_10_14_and_16_16(void);
static void test_plan_packets(void);
static void test_ring_copy_wrap(void);
static void test_ring_copy_arguments(void);
static void test_playback_stream(void);
static void test_capture_stream(void);

int
main(
	void)
{
	test_bresenham_44100_fs_and_hs();
	test_feedback_10_14_and_16_16();
	test_plan_packets();
	test_ring_copy_wrap();
	test_ring_copy_arguments();
	test_playback_stream();
	test_capture_stream();
	if (failures != 0U) {
		printf("usb-audio-stream-host-test: %u checks FAILED\n", failures);
		return 1;
	}
	printf("usb-audio-stream-host-test: all tests passed (%u checks)\n", checks);
	return 0;
}

/* Verifies exact average sample counts for 44.1 kHz at FS (1ms) and HS (125us). */
static void
test_bresenham_44100_fs_and_hs(
	void)
{
	struct uac_bresenham state;
	uint32_t total;
	unsigned i;
	uint32_t f;

	usb_audio_bresenham_init(&state, 44100U, 1000U);
	total = 0U;
	for (i = 0U; i < 1000U; i++) {
		f = usb_audio_bresenham_next(&state);
		CHECK(f == 44U || f == 45U);
		total += f;
	}
	CHECK(total == 44100U);

	usb_audio_bresenham_init(&state, 44100U, 8000U);
	total = 0U;
	for (i = 0U; i < 8000U; i++) {
		f = usb_audio_bresenham_next(&state);
		CHECK(f == 5U || f == 6U);
		total += f;
	}
	CHECK(total == 44100U);
}

/* Verifies 10.14 (3-byte) and 16.16 (4-byte) feedback decoding and bounds. */
static void
test_feedback_10_14_and_16_16(
	void)
{
	/* 44.100 in 10.14 is 44.1 * 16384 = 722534.4 -> 0x0b0666 */
	uint8_t fs_441[3] = { 0x66U, 0x06U, 0x0bU };
	/* 48.000 in 16.16 is 48 * 65536 = 0x00300000 */
	uint8_t hs_480[4] = { 0x00U, 0x00U, 0x30U, 0x00U };
	uint8_t bad_zero[3] = { 0x00U, 0x00U, 0x00U };
	uint8_t bad_high[4] = { 0x00U, 0x00U, 0x60U, 0x00U };
	uint32_t nominal_441;
	uint32_t nominal_480;
	uint32_t q16;
	uint32_t accum;
	uint32_t total;
	unsigned i;

	nominal_441 = (44100U << 16) / 1000U;
	CHECK(usb_audio_decode_feedback(fs_441, sizeof(fs_441), nominal_441, &q16) == 0);
	CHECK(q16 == (0x0b0666U << 2));

	accum = 0U;
	total = 0U;
	for (i = 0U; i < 1000U; i++)
		total += usb_audio_feedback_next(q16, &accum);
	CHECK(total >= 44099U && total <= 44101U);

	nominal_480 = 48U << 16;
	CHECK(usb_audio_decode_feedback(hs_480, sizeof(hs_480), nominal_480, &q16) == 0);
	CHECK(q16 == (48U << 16));

	CHECK(usb_audio_decode_feedback(bad_zero, sizeof(bad_zero), nominal_441, &q16) != 0);
	CHECK(usb_audio_decode_feedback(bad_high, sizeof(bad_high), nominal_480, &q16) != 0);
}

/* Records one check; a failed one prints where it was. */
static void
check_record(
	int ok,
	const char *text,
	int line)
{
	checks++;
	if (ok != 0)
		return;

	failures++;
	if (failures <= 20U)
		printf("FAIL line %d: %s\n", line, text);
}

/* A byte that tells where it came from: it does not repeat within the ring. */
static uint8_t
test_pattern(
	uint32_t k)
{
	uint32_t v;

	v = k * 2654435761U;
	return (uint8_t)((v >> 24) ^ (k >> 11) ^ (k >> 3));
}

/* Verifies the packets are laid one after another and the sum is returned. */
static void
test_plan_packets(
	void)
{
	uint32_t pkt[4] = { 192U, 188U, 196U, 4U };
	uint32_t off[4];
	uint32_t len[4];
	uint32_t total;
	unsigned i;

	total = usb_audio_plan_packets(pkt, 4U, off, len);
	CHECK(total == 580U);
	CHECK(off[0] == 0U && off[1] == 192U && off[2] == 380U && off[3] == 576U);
	CHECK(len[0] == 192U && len[1] == 188U && len[2] == 196U && len[3] == 4U);

	/* Equal packets are laid at their own length, as a capture transfer is. */
	for (i = 0U; i < 4U; i++)
		pkt[i] = 196U;
	total = usb_audio_plan_packets(pkt, 4U, off, len);
	CHECK(total == 784U);
	for (i = 0U; i < 4U; i++) {
		CHECK(off[i] == i * 196U);
		CHECK(len[i] == 196U);
	}

	/* An argument that is not allowed writes nothing and returns 0. */
	off[0] = 7U;
	len[0] = 7U;
	CHECK(usb_audio_plan_packets(NULL, 4U, off, len) == 0U);
	CHECK(usb_audio_plan_packets(pkt, 0U, off, len) == 0U);
	CHECK(usb_audio_plan_packets(pkt, 4U, NULL, len) == 0U);
	CHECK(usb_audio_plan_packets(pkt, 4U, off, NULL) == 0U);
	CHECK(off[0] == 7U && len[0] == 7U);
}

/* Verifies a copy that crosses the end of the ring is seamless both ways. */
static void
test_ring_copy_wrap(
	void)
{
	static uint8_t copy[TEST_RING_BYTES * 2U + 200U];
	uint32_t start[6] = { 0U, 1U, 32000U, 32576U, 32766U, 32767U };
	uint32_t size[6] = { 1U, 192U, 576U, 4096U, 32768U, 65636U };
	uint32_t next;
	uint32_t i;
	uint32_t j;
	unsigned bad;

	for (i = 0U; i < TEST_RING_BYTES; i++)
		test_ring[i] = test_pattern(i);

	/* Read: every start with every size, compared byte by byte. */
	for (i = 0U; i < 6U; i++) {
		for (j = 0U; j < 6U; j++) {
			memset(copy, 0xeeU, sizeof(copy));
			next = usb_audio_ring_read(test_ring, TEST_RING_BYTES,
			    start[i], copy, size[j]);
			CHECK(next == (start[i] + size[j]) % TEST_RING_BYTES);
			bad = 0U;
			{
				uint32_t k;

				for (k = 0U; k < size[j]; k++) {
					if (copy[k] != test_ring[(start[i] + k) % TEST_RING_BYTES])
						bad++;
				}
			}
			CHECK(bad == 0U);
			CHECK(copy[size[j]] == 0xeeU);
		}
	}

	/* Write: the ring changes only where the copy goes. */
	for (i = 0U; i < 6U; i++) {
		for (j = 0U; j < 5U; j++) {
			uint32_t k;

			for (k = 0U; k < TEST_RING_BYTES; k++)
				test_ring[k] = 0x55U;
			for (k = 0U; k < size[j]; k++)
				copy[k] = test_pattern(k + 12345U);
			next = usb_audio_ring_write(test_ring, TEST_RING_BYTES,
			    start[i], copy, size[j]);
			CHECK(next == (start[i] + size[j]) % TEST_RING_BYTES);
			bad = 0U;
			for (k = 0U; k < TEST_RING_BYTES; k++) {
				uint32_t rel;

				rel = (k + TEST_RING_BYTES - start[i]) % TEST_RING_BYTES;
				if (rel < size[j]) {
					if (test_ring[k] != test_pattern(rel + 12345U))
						bad++;
				} else if (test_ring[k] != 0x55U) {
					bad++;
				}
			}
			CHECK(bad == 0U);
		}
	}
}

/* Verifies the argument rules of the ring copy. */
static void
test_ring_copy_arguments(
	void)
{
	uint8_t copy[16];
	uint32_t i;

	for (i = 0U; i < TEST_RING_BYTES; i++)
		test_ring[i] = test_pattern(i);
	memset(copy, 0xeeU, sizeof(copy));

	/* A position at or beyond the end is taken modulo the ring size. */
	CHECK(usb_audio_ring_read(test_ring, TEST_RING_BYTES, TEST_RING_BYTES + 3U,
	    copy, 4U) == 7U);
	for (i = 0U; i < 4U; i++)
		CHECK(copy[i] == test_ring[3U + i]);
	CHECK(usb_audio_ring_write(test_ring, TEST_RING_BYTES, 2U * TEST_RING_BYTES + 5U,
	    copy, 4U) == 9U);

	/* Nothing is copied for zero bytes; the position stays. */
	CHECK(usb_audio_ring_read(test_ring, TEST_RING_BYTES, 100U, copy, 0U) == 100U);
	CHECK(usb_audio_ring_write(test_ring, TEST_RING_BYTES, 100U, copy, 0U) == 100U);

	/* An argument that is not allowed copies nothing and returns pos. */
	memset(copy, 0xeeU, sizeof(copy));
	CHECK(usb_audio_ring_read(NULL, TEST_RING_BYTES, 9U, copy, 4U) == 9U);
	CHECK(usb_audio_ring_read(test_ring, 0U, 9U, copy, 4U) == 9U);
	CHECK(usb_audio_ring_read(test_ring, TEST_RING_BYTES, 9U, NULL, 4U) == 9U);
	CHECK(usb_audio_ring_write(NULL, TEST_RING_BYTES, 9U, copy, 4U) == 9U);
	CHECK(usb_audio_ring_write(test_ring, 0U, 9U, copy, 4U) == 9U);
	CHECK(usb_audio_ring_write(test_ring, TEST_RING_BYTES, 9U, NULL, 4U) == 9U);
	CHECK(copy[0] == 0xeeU);
}

/*
 * Plays packets_per_sec * seconds packets as the driver does: a packet size
 * from the rate generator, a transfer laid out and filled from the ring.
 * Checks the transfer is the ring's byte stream with nothing skipped or
 * repeated, and that exactly rate * seconds frames were sent.
 */
static void
test_playback_one(
	uint32_t rate,
	uint32_t packets_per_sec,
	uint32_t frame_bytes,
	unsigned packets_per_urb,
	uint32_t seconds)
{
	struct uac_bresenham gen;
	uint32_t pkt[TEST_PACKETS_MAX];
	uint32_t off[TEST_PACKETS_MAX];
	uint32_t len[TEST_PACKETS_MAX];
	uint32_t urbs;
	uint32_t urb;
	uint32_t pos;
	uint32_t total;
	uint32_t sent_bytes;
	uint32_t sent_frames;
	uint32_t consumed;
	uint32_t k;
	unsigned i;
	unsigned bad_stream;
	unsigned bad_layout;

	for (k = 0U; k < TEST_RING_BYTES; k++)
		test_ring[k] = test_pattern(k);

	usb_audio_bresenham_init(&gen, rate, packets_per_sec);
	urbs = packets_per_sec * seconds / packets_per_urb;
	pos = 0U;
	consumed = 0U;
	sent_bytes = 0U;
	sent_frames = 0U;
	bad_stream = 0U;
	bad_layout = 0U;

	for (urb = 0U; urb < urbs; urb++) {
		for (i = 0U; i < packets_per_urb; i++) {
			pkt[i] = usb_audio_bresenham_next(&gen) * frame_bytes;
			sent_frames += pkt[i] / frame_bytes;
		}

		total = usb_audio_plan_packets(pkt, packets_per_urb, off, len);
		pos = usb_audio_ring_read(test_ring, TEST_RING_BYTES, pos,
		    test_buffer, total);

		/* Each packet carries the next bytes of the ring's stream. */
		for (i = 0U; i < packets_per_urb; i++) {
			if (len[i] != pkt[i])
				bad_layout++;
			for (k = 0U; k < len[i]; k++) {
				if (test_buffer[off[i] + k] !=
				    test_pattern((consumed + k) % TEST_RING_BYTES))
					bad_stream++;
			}
			consumed += len[i];
		}
		sent_bytes += total;
	}

	/* No byte was skipped or repeated at the wrap. */
	CHECK(bad_stream == 0U);
	CHECK(bad_layout == 0U);

	/* The frames sent are exactly what the rate asks for. */
	CHECK(sent_frames == rate * seconds);
	CHECK(sent_bytes == rate * seconds * frame_bytes);

	/* The ring was consumed by the bytes sent, and the position follows. */
	CHECK(consumed == sent_bytes);
	CHECK(pos == sent_bytes % TEST_RING_BYTES);
}

/* Verifies the playback across rates, sample sizes and bus speeds. */
static void
test_playback_stream(
	void)
{
	/* Full speed, 48 kHz: S16 stereo, S16 mono, S24_3LE stereo, S32 stereo. */
	test_playback_one(48000U, 1000U, 4U, 8U, 100U);
	test_playback_one(48000U, 1000U, 2U, 8U, 100U);
	test_playback_one(48000U, 1000U, 6U, 8U, 100U);
	test_playback_one(48000U, 1000U, 8U, 8U, 100U);

	/* Full speed, 44.1 kHz. */
	test_playback_one(44100U, 1000U, 4U, 8U, 100U);
	test_playback_one(44100U, 1000U, 6U, 8U, 100U);

	/* High speed (125 us packets), 48 kHz and 44.1 kHz. */
	test_playback_one(48000U, 8000U, 4U, 32U, 13U);
	test_playback_one(44100U, 8000U, 4U, 32U, 13U);
	test_playback_one(48000U, 8000U, 6U, 32U, 13U);
	test_playback_one(44100U, 8000U, 8U, 32U, 13U);
}

/*
 * Captures as the driver does: packets are laid at the endpoint's maximum
 * packet size, the device fills each with a length of its own, and the data
 * is copied into the ring in packet order by its actual length.
 */
static void
test_capture_stream(
	void)
{
	static const uint32_t actual_set[7] = { 188U, 192U, 196U, 192U, 192U, 100U, 0U };
	uint32_t max_packet;
	uint32_t pkt[TEST_PACKETS_MAX];
	uint32_t off[TEST_PACKETS_MAX];
	uint32_t len[TEST_PACKETS_MAX];
	uint32_t actual[TEST_PACKETS_MAX];
	uint32_t total;
	uint32_t pos;
	uint32_t advance;
	uint32_t written;
	uint32_t urb;
	uint32_t k;
	uint32_t seed;
	unsigned i;
	unsigned bad_ring;
	unsigned bad_pos;
	unsigned bad_layout;

	max_packet = 196U;
	memset(test_ring, 0x5aU, sizeof(test_ring));
	pos = 0U;
	written = 0U;
	seed = 12345U;
	bad_ring = 0U;
	bad_pos = 0U;
	bad_layout = 0U;

	for (urb = 0U; urb < 3000U; urb++) {
		for (i = 0U; i < 8U; i++)
			pkt[i] = max_packet;
		total = usb_audio_plan_packets(pkt, 8U, off, len);
		if (total != 8U * max_packet)
			bad_layout++;

		/* The device fills each packet with its own length. */
		memset(test_buffer, 0xeeU, sizeof(test_buffer));
		advance = 0U;
		for (i = 0U; i < 8U; i++) {
			if (off[i] != i * max_packet || len[i] != max_packet)
				bad_layout++;
			seed = seed * 1103515245U + 12345U;
			actual[i] = actual_set[(seed >> 16) % 7U];
			for (k = 0U; k < actual[i]; k++)
				test_buffer[off[i] + k] = test_pattern(written + advance + k);
			advance += actual[i];
		}

		/* The driver copies each packet's actual bytes, in order. */
		for (i = 0U; i < 8U; i++) {
			pos = usb_audio_ring_write(test_ring, TEST_RING_BYTES, pos,
			    test_buffer + off[i], actual[i]);
		}

		/* The ring holds the captured stream and the position follows. */
		for (k = 0U; k < advance; k++) {
			if (test_ring[(written + k) % TEST_RING_BYTES] !=
			    test_pattern(written + k))
				bad_ring++;
		}
		written += advance;
		if (pos != written % TEST_RING_BYTES)
			bad_pos++;
	}

	CHECK(bad_layout == 0U);
	CHECK(bad_ring == 0U);
	CHECK(bad_pos == 0U);
	CHECK(written > 5U * TEST_RING_BYTES);
}
