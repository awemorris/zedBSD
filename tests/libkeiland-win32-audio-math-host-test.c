/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the arithmetic of libkeiland's Windows sound streams
 * (apps/libkeiland/win32/audio-math.c): what a stream may ask for, the
 * position heard, a clock's frames, the counter's nanoseconds, a device
 * clock's frames, the ring's two parts and a WAV header.  The expected
 * numbers are worked out by hand.
 *
 * cc -std=c11 -Wall -Wextra -Werror -I. \
 *    tests/libkeiland-win32-audio-math-host-test.c -o <out> && <out>
 */

#include "apps/libkeiland/win32/audio-math.c"

#include <stdio.h>
#include <string.h>

/* The checks made and the checks that failed. */
static unsigned checks;
static unsigned failures;

static void check(int condition, const char *name);
static void check_stream_asks(void);
static void check_played(void);
static void check_clock(void);
static void check_counter(void);
static void check_ring(void);
static void check_wav(void);
static int64_t reference_ns(uint64_t ticks, uint64_t rate);

/*
 * Runs the cases and reports the count.
 */
int
main(
	void)
{
	/* The cases, one group at a time. */
	check_stream_asks();
	check_played();
	check_clock();
	check_counter();
	check_ring();
	check_wav();

	/* The result. */
	printf("libkeiland-win32-audio-math-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* What a stream may ask for: the edges of each field. */
static void
check_stream_asks(
	void)
{
	/* The frame's bytes. */
	check(audio_math_frame_bytes(1U, 2U) == 4U, "S16 stereo frame is 4 bytes");
	check(audio_math_frame_bytes(2U, 2U) == 8U, "S32 stereo frame is 8 bytes");
	check(audio_math_frame_bytes(3U, 1U) == 4U, "F32 mono frame is 4 bytes");
	check(audio_math_frame_bytes(0U, 2U) == 0U, "format 0 has no frame");
	check(audio_math_frame_bytes(4U, 2U) == 0U, "format 4 has no frame");

	/* The formats. */
	check(audio_math_check(0U, 2U, 48000U, 0U, 0U) == 1U, "format 0 refused");
	check(audio_math_check(1U, 2U, 48000U, 0U, 0U) == 0U, "S16 accepted");
	check(audio_math_check(2U, 2U, 48000U, 0U, 0U) == 0U, "S32 accepted");
	check(audio_math_check(3U, 2U, 48000U, 0U, 0U) == 0U, "F32 accepted");
	check(audio_math_check(4U, 2U, 48000U, 0U, 0U) == 1U, "format 4 refused");

	/* The channels. */
	check(audio_math_check(1U, 0U, 48000U, 0U, 0U) == 1U, "0 channels refused");
	check(audio_math_check(1U, 1U, 48000U, 0U, 0U) == 0U, "1 channel accepted");
	check(audio_math_check(1U, 2U, 48000U, 0U, 0U) == 0U, "2 channels accepted");
	check(audio_math_check(1U, 3U, 48000U, 0U, 0U) == 1U, "3 channels refused");

	/* The rates. */
	check(audio_math_check(1U, 2U, 7999U, 0U, 0U) == 1U, "7999 Hz refused");
	check(audio_math_check(1U, 2U, 8000U, 0U, 0U) == 0U, "8000 Hz accepted");
	check(audio_math_check(1U, 2U, 192000U, 0U, 0U) == 0U, "192000 Hz accepted");
	check(audio_math_check(1U, 2U, 192001U, 0U, 0U) == 1U, "192001 Hz refused");

	/* A ring of at least 10 ms: 480 frames at 48000 Hz. */
	check(audio_math_check(1U, 2U, 48000U, 479U, 0U) == 1U, "a ring under 10 ms refused");
	check(audio_math_check(1U, 2U, 48000U, 480U, 0U) == 0U, "a ring of 10 ms accepted");

	/* A period that two of fit in the ring: at most half of 960. */
	check(audio_math_check(1U, 2U, 48000U, 960U, 480U) == 0U, "a period of half the ring accepted");
	check(audio_math_check(1U, 2U, 48000U, 960U, 481U) == 1U, "a period over half the ring refused");

	/* The ring's bytes at most 1 MiB: 262144 frames of S16 stereo, 131072 of F32 stereo, 524288 of S16 mono. */
	check(audio_math_check(1U, 2U, 192000U, 262144U, 0U) == 0U, "1 MiB of S16 stereo accepted");
	check(audio_math_check(1U, 2U, 192000U, 262145U, 0U) == 1U, "over 1 MiB of S16 stereo refused");
	check(audio_math_check(3U, 2U, 192000U, 131072U, 0U) == 0U, "1 MiB of F32 stereo accepted");
	check(audio_math_check(3U, 2U, 192000U, 131073U, 0U) == 1U, "over 1 MiB of F32 stereo refused");
	check(audio_math_check(1U, 1U, 192000U, 524288U, 0U) == 0U, "1 MiB of S16 mono accepted");
	check(audio_math_check(1U, 1U, 192000U, 524289U, 0U) == 1U, "over 1 MiB of S16 mono refused");

	/* The ring's frames: the asked number, or 250 ms. */
	check(audio_math_capacity(0U, 48000U) == 12000U, "no ring asked is 250 ms");
	check(audio_math_capacity(960U, 48000U) == 960U, "a ring asked is as asked");
}

/* The position heard never goes back and leaves the silence out. */
static void
check_played(
	void)
{
	/* What the device holds is not heard. */
	check(audio_math_played(10000U, 3000U, 0U, 0, 0U) == 7000U, "the device's frames are not heard");

	/* The silence at the tail is not what the device holds of the stream's frames. */
	check(audio_math_played(10000U, 3000U, 1000U, 0, 0U) == 8000U, "the silence at the tail is left out");
	check(audio_math_played(10000U, 5000U, 6000U, 0, 0U) == 10000U, "a tail longer than the delay holds nothing");

	/* Exact: after a flush or a drain the device holds nothing. */
	check(audio_math_played(10000U, 3000U, 0U, 1, 0U) == 10000U, "exact is all that was read");

	/* Never back. */
	check(audio_math_played(10000U, 3000U, 0U, 0, 9000U) == 9000U, "the position does not go back");
	check(audio_math_played(10000U, 3000U, 0U, 0, 7000U) == 7000U, "an equal estimate stays");

	/* A device holding more than was read leaves nothing heard. */
	check(audio_math_played(100U, 500U, 0U, 0, 0U) == 0U, "more held than read is not heard");

	/* The frames a device holds, from its clock. */
	check(audio_math_delay(1000U, 400U) == 600U, "what is written and not played");
	check(audio_math_delay(1000U, 1000U) == 0U, "all played holds nothing");
	check(audio_math_delay(1000U, 1500U) == 0U, "a clock ahead holds nothing");
}

/* The clock of null and wav: frames by the time, no more than written. */
static void
check_clock(
	void)
{
	/* A stopped clock takes nothing more. */
	check(audio_math_clock_consumed(0, 100U, 1000000000LL, 5000000000LL, 48000U, 1000000U) == 100U, "a stopped clock stands");

	/* One second at 48000 Hz. */
	check(audio_math_clock_consumed(1, 100U, 1000000000LL, 2000000000LL, 48000U, 1000000U) == 48100U, "a second is a rate of frames");

	/* A second and a half. */
	check(audio_math_clock_consumed(1, 100U, 1000000000LL, 2500000000LL, 48000U, 1000000U) == 72100U, "1.5 seconds");

	/* The fraction alone: 10416667 ns at 48000 Hz is 500 frames and a hair. */
	check(audio_math_clock_consumed(1, 0U, 0LL, 10416667LL, 48000U, 1000000U) == 500U, "the fraction of a second");

	/* No more than was written. */
	check(audio_math_clock_consumed(1, 100U, 1000000000LL, 2000000000LL, 48000U, 200U) == 200U, "stops at what was written");

	/* A large time does not overflow: 10^6 seconds at 48000 Hz. */
	check(audio_math_clock_consumed(1, 0U, 0LL, 1000000000000000LL, 48000U, 1000000000000ULL) == 48000000000ULL, "a long run does not overflow");

	/* A time not after the base. */
	check(audio_math_clock_consumed(1, 7U, 5000LL, 4000LL, 48000U, 1000U) == 7U, "a time before the base adds nothing");
}

/* The counter's nanoseconds and the device clock's frames. */
static void
check_counter(
	void)
{
	uint64_t ticks;
	uint64_t rate;
	unsigned index;
	static const uint64_t frequencies[3] = { 10000000ULL, 3000000ULL, 24000000ULL };
	static const uint64_t readings[6] = { 0ULL, 1ULL, 999999ULL, 123456789ULL, 98765432109ULL, 4000000000000000ULL };
	unsigned reading;

	/* Known values: 2.5 s at 10 MHz, 1.5 s at 3 MHz, 1.5 s at 24 MHz. */
	check(audio_math_ns_from_counter(25000000ULL, 10000000ULL) == 2500000000LL, "10 MHz counter");
	check(audio_math_ns_from_counter(4500000ULL, 3000000ULL) == 1500000000LL, "3 MHz counter");
	check(audio_math_ns_from_counter(36000000ULL, 24000000ULL) == 1500000000LL, "24 MHz counter");

	/* A count that is not a whole second: one tick of 3 MHz is 333 ns (rounded down). */
	check(audio_math_ns_from_counter(1ULL, 3000000ULL) == 333LL, "one tick of 3 MHz");

	/* A counter that does not count. */
	check(audio_math_ns_from_counter(5ULL, 0ULL) == 0LL, "no frequency gives 0");

	/* The same as the browser's clock (wb_os_monotonic_ns) gives, for each frequency and reading. */
	for (index = 0U; index < 3U; index++) {
		for (reading = 0U; reading < 6U; reading++) {
			ticks = readings[reading];
			rate = frequencies[index];
			check(audio_math_ns_from_counter(ticks, rate) == reference_ns(ticks, rate), "the browser's clock's formula");
		}
	}

	/* A device clock in 10^7 units: half a second at 48000 Hz is 24000 frames. */
	check(audio_math_frames_from_position(5000000ULL, 10000000ULL, 48000U) == 24000ULL, "half a second of 10^7 units");
	check(audio_math_frames_from_position(10000000ULL, 10000000ULL, 44100U) == 44100ULL, "a second at 44100 Hz");

	/* A device clock in the stream's own rate. */
	check(audio_math_frames_from_position(96000ULL, 48000ULL, 48000U) == 96000ULL, "a clock in frames");

	/* Less than a frame. */
	check(audio_math_frames_from_position(1ULL, 10000000ULL, 48000U) == 0ULL, "less than a frame is none");

	/* Thirty days: 86400 * 30 seconds of 48000 frames. */
	check(audio_math_frames_from_position(25920000000000ULL, 10000000ULL, 48000U) == 124416000000ULL, "thirty days does not overflow");

	/* A clock that does not count. */
	check(audio_math_frames_from_position(5ULL, 0ULL, 48000U) == 0ULL, "no clock frequency gives 0");
}

/* The ring's two parts. */
static void
check_ring(
	void)
{
	unsigned index;
	unsigned first;
	unsigned second;

	/* Wraps: 7 frames from index 5 of 10 are 5 and 2. */
	audio_math_ring_split(25ULL, 10U, 7U, &index, &first, &second);
	check(index == 5U && first == 5U && second == 2U, "a wrapping run is two parts");

	/* Ends at the ring's end: one part. */
	audio_math_ring_split(20ULL, 10U, 4U, &index, &first, &second);
	check(index == 0U && first == 4U && second == 0U, "a run inside the ring is one part");

	/* The last frame of the ring. */
	audio_math_ring_split(9ULL, 10U, 1U, &index, &first, &second);
	check(index == 9U && first == 1U && second == 0U, "the last frame");

	/* A whole ring from the middle: 4 and 6. */
	audio_math_ring_split(16ULL, 10U, 10U, &index, &first, &second);
	check(index == 6U && first == 4U && second == 6U, "a whole ring from the middle");

	/* A long position: 2^40 is 1099511627776, 6 modulo 10, so 2^40 + 3 is at 9. */
	audio_math_ring_split(1099511627779ULL, 10U, 3U, &index, &first, &second);
	check(index == 9U && first == 1U && second == 2U, "a long position");
}

/* The headers of WAV files. */
static void
check_wav(
	void)
{
	unsigned char header[AUDIO_MATH_WAV_HEADER_MAX];
	static const unsigned char pcm[44] = {
		'R', 'I', 'F', 'F', 0x0C, 0x04, 0x00, 0x00, 'W', 'A', 'V', 'E',
		'f', 'm', 't', ' ', 0x10, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00,
		0x80, 0xBB, 0x00, 0x00, 0x00, 0xEE, 0x02, 0x00, 0x04, 0x00, 0x10, 0x00,
		'd', 'a', 't', 'a', 0xE8, 0x03, 0x00, 0x00
	};
	static const unsigned char real[58] = {
		'R', 'I', 'F', 'F', 0x52, 0x03, 0x00, 0x00, 'W', 'A', 'V', 'E',
		'f', 'm', 't', ' ', 0x12, 0x00, 0x00, 0x00, 0x03, 0x00, 0x02, 0x00,
		0x80, 0xBB, 0x00, 0x00, 0x00, 0xDC, 0x05, 0x00, 0x08, 0x00, 0x20, 0x00,
		0x00, 0x00, 'f', 'a', 'c', 't', 0x04, 0x00, 0x00, 0x00, 0x64, 0x00,
		0x00, 0x00, 'd', 'a', 't', 'a', 0x20, 0x03, 0x00, 0x00
	};
	size_t size;

	/* S16 stereo 48000 Hz with 1000 bytes of data: 44 bytes, RIFF size 36 + 1000. */
	memset(header, 0xAA, sizeof(header));
	size = audio_math_wav_header(1U, 2U, 48000U, 4U, 1000ULL, header);
	check(size == 44U, "a PCM header is 44 bytes");
	check(memcmp(header, pcm, 44U) == 0, "a PCM header's bytes");

	/* F32 stereo 48000 Hz with 800 bytes of data: 58 bytes with the fact chunk of 100 frames. */
	memset(header, 0xAA, sizeof(header));
	size = audio_math_wav_header(3U, 2U, 48000U, 8U, 800ULL, header);
	check(size == 58U, "a float header is 58 bytes");
	check(memcmp(header, real, 58U) == 0, "a float header's bytes");

	/* S32 is PCM at 32 bits: the tag 1, 32 in the bits field. */
	size = audio_math_wav_header(2U, 2U, 48000U, 8U, 0ULL, header);
	check(size == 44U, "an S32 header is 44 bytes");
	check(header[20] == 1U && header[34] == 32U && header[36] == 'd', "an S32 header's tag and bits");
}

/* Counts a check and reports a failed one. */
static void
check(
	int condition,
	const char *name)
{
	/* One check more. */
	checks++;

	/* A failed one is told by its name. */
	if (!condition) {
		failures++;
		printf("FAIL %s\n", name);
	}
}

/* Reckons the nanoseconds the way libbrowser's wb_os_monotonic_ns does, from a counter reading and its frequency. */
static int64_t
reference_ns(
	uint64_t ticks,
	uint64_t rate)
{
	uint64_t seconds;
	uint64_t remainder;
	uint64_t nanoseconds;

	/* The whole seconds and the counts left over. */
	seconds = ticks / rate;
	remainder = ticks % rate;

	/* Scaled down with the rate until the product fits. */
	while (remainder > UINT64_MAX / 1000000000ULL) {
		remainder >>= 1;
		rate >>= 1;
	}

	/* Joined. */
	nanoseconds = seconds * 1000000000ULL;
	nanoseconds += remainder * 1000000000ULL / rate;
	return (int64_t)nanoseconds;
}
