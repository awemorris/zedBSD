/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arithmetic of the Windows sound streams (audio-math.h).  Nothing
 * here calls the system, so that a program of the host tests it.
 */

#include "apps/libkeiland/win32/audio-math.h"
#include "userland/desktop/libkeiland/audio/kl-audio-protocol.h"

#include <string.h>

/* The nanoseconds of a second. */
#define MATH_NS			1000000000ULL

/* The bytes of the ring at most, as the compositor checks a stream's ask. */
#define MATH_RING_MAX		((uint64_t)KL_AUDIO_RING_BYTES_MAX)

/* The format tags of a WAV file's fmt chunk. */
#define MATH_WAV_PCM		1U
#define MATH_WAV_FLOAT		3U

static void math_put16(unsigned char *place, unsigned value);
static void math_put32(unsigned char *place, uint32_t value);

/*
 * Checks what a stream asks for, as the compositor checks it.
 */
unsigned
audio_math_check(
	unsigned format,
	unsigned channels,
	unsigned rate,
	unsigned buffer_frames,
	unsigned period_frames)
{
	uint64_t bytes;
	unsigned frame_bytes;

	/* A format the streams carry. */
	if (format < KL_AUDIO_WIRE_FORMAT_S16_LE || format > KL_AUDIO_WIRE_FORMAT_F32_LE)
		return KL_AUDIO_ERROR_INVALID;

	/* A count of channels the streams carry. */
	if (channels < 1U || channels > KL_AUDIO_CHANNELS_MAX)
		return KL_AUDIO_ERROR_INVALID;

	/* The rates the streams carry. */
	if (rate < KL_AUDIO_RATE_MIN || rate > KL_AUDIO_RATE_MAX)
		return KL_AUDIO_ERROR_INVALID;

	/* The desktop's choice of the ring. */
	if (buffer_frames == 0U)
		return KL_AUDIO_ERROR_NONE;

	/* A ring of at least 10 ms. */
	if (buffer_frames < rate / 100U)
		return KL_AUDIO_ERROR_INVALID;

	/* A period that two of do not fit in the ring. */
	if (period_frames != 0U && buffer_frames / 2U < period_frames)
		return KL_AUDIO_ERROR_INVALID;

	/* At most the ring's limit of bytes. */
	frame_bytes = audio_math_frame_bytes(format, channels);
	bytes = (uint64_t)buffer_frames * frame_bytes;
	if (bytes > MATH_RING_MAX)
		return KL_AUDIO_ERROR_INVALID;

	/* Succeeded: the stream may be made. */
	return KL_AUDIO_ERROR_NONE;
}

/*
 * Gives the bytes of one frame.
 */
unsigned
audio_math_frame_bytes(
	unsigned format,
	unsigned channels)
{
	unsigned sample_bytes;

	/* The bytes of a sample. */
	sample_bytes = 0U;
	if (format == KL_AUDIO_WIRE_FORMAT_S16_LE)
		sample_bytes = 2U;
	if (format == KL_AUDIO_WIRE_FORMAT_S32_LE || format == KL_AUDIO_WIRE_FORMAT_F32_LE)
		sample_bytes = 4U;

	/* Succeeded: a frame is a sample of each channel. */
	return sample_bytes * channels;
}

/*
 * Gives the frames of the ring.
 */
unsigned
audio_math_capacity(
	unsigned buffer_frames,
	unsigned rate)
{
	/* The asked number. */
	if (buffer_frames != 0U)
		return buffer_frames;

	/* Succeeded: 250 ms, the choice for none asked. */
	return rate / 4U;
}

/*
 * Gives the position heard.
 */
uint64_t
audio_math_played(
	uint64_t read,
	uint64_t delay,
	uint64_t silence_tail,
	int exact,
	uint64_t previous)
{
	uint64_t unheard;
	uint64_t estimate;

	/* What the device holds of the frames read: not the silence at the tail, nothing when exact. */
	unheard = 0U;
	if (!exact && delay > silence_tail)
		unheard = delay - silence_tail;

	/* The estimate. */
	estimate = 0U;
	if (read > unheard)
		estimate = read - unheard;

	/* The position never goes back. */
	if (estimate < previous)
		estimate = previous;

	/* Succeeded: the position heard. */
	return estimate;
}

/*
 * Gives the frames a clock-driven device took.
 */
uint64_t
audio_math_clock_consumed(
	int running,
	uint64_t base_consumed,
	int64_t base_ns,
	int64_t now_ns,
	unsigned rate,
	uint64_t written)
{
	uint64_t elapsed;
	uint64_t seconds;
	uint64_t fraction;
	uint64_t consumed;

	/* A stopped clock takes nothing more. */
	if (!running)
		return base_consumed;

	/* The time since the base. */
	elapsed = 0U;
	if (now_ns > base_ns)
		elapsed = (uint64_t)(now_ns - base_ns);

	/* The frames of it, counted from whole seconds apart so that the product cannot overflow. */
	seconds = elapsed / MATH_NS;
	fraction = elapsed % MATH_NS;
	consumed = base_consumed + seconds * rate + fraction * rate / MATH_NS;

	/* What was not written is not taken (a clock that ran dry does not save the time). */
	if (consumed > written)
		consumed = written;

	/* Succeeded: the frames taken. */
	return consumed;
}

/*
 * Gives the nanoseconds of a counter's reading.
 */
int64_t
audio_math_ns_from_counter(
	uint64_t ticks,
	uint64_t frequency)
{
	uint64_t seconds;
	uint64_t remainder;
	uint64_t nanoseconds;

	/* A counter that does not count. */
	if (frequency == 0U)
		return 0;

	/* The whole seconds the counter ran and the counts left over. */
	seconds = ticks / frequency;
	remainder = ticks % frequency;

	/* The remainder scaled down with the frequency until its product with a second fits in 64 bits. */
	while (remainder > UINT64_MAX / MATH_NS) {
		remainder >>= 1;
		frequency >>= 1;
	}

	/* The whole seconds and the scaled remainder, joined. */
	nanoseconds = seconds * MATH_NS;
	nanoseconds += remainder * MATH_NS / frequency;

	/* Succeeded: the nanoseconds. */
	return (int64_t)nanoseconds;
}

/*
 * Gives the frames of a device clock's position.
 */
uint64_t
audio_math_frames_from_position(
	uint64_t position,
	uint64_t frequency,
	unsigned rate)
{
	uint64_t seconds;
	uint64_t remainder;
	uint64_t frames;

	/* A clock that does not count. */
	if (frequency == 0U)
		return 0U;

	/* The whole seconds and the units left over. */
	seconds = position / frequency;
	remainder = position % frequency;

	/* The remainder scaled down with the frequency until its product with the rate fits in 64 bits. */
	while (remainder > UINT64_MAX / rate) {
		remainder >>= 1;
		frequency >>= 1;
	}

	/* The whole seconds' frames and the scaled remainder's. */
	frames = seconds * rate;
	frames += remainder * rate / frequency;

	/* Succeeded: the frames. */
	return frames;
}

/*
 * Gives the frames a device holds and has not played.
 */
uint64_t
audio_math_delay(
	uint64_t device_written,
	uint64_t clock_frames)
{
	/* A clock ahead of what was written (a reset not seen yet) holds nothing. */
	if (clock_frames >= device_written)
		return 0U;

	/* Succeeded: what was written and not played. */
	return device_written - clock_frames;
}

/*
 * Splits frames at a ring's position into two parts.
 */
void
audio_math_ring_split(
	uint64_t position,
	unsigned capacity,
	unsigned count,
	unsigned *index,
	unsigned *first,
	unsigned *second)
{
	unsigned start;
	unsigned room;

	/* Where in the ring the position is. */
	start = (unsigned)(position % capacity);

	/* The first part runs to the ring's end at most. */
	room = capacity - start;
	*index = start;
	*first = count;
	if (*first > room)
		*first = room;

	/* The rest wraps to the ring's start. */
	*second = count - *first;
}

/*
 * Writes the header of a WAV file.
 */
size_t
audio_math_wav_header(
	unsigned format,
	unsigned channels,
	unsigned rate,
	unsigned frame_bytes,
	uint64_t data_bytes,
	unsigned char *header)
{
	uint32_t data;
	uint32_t at;
	uint32_t riff_overhead;
	uint32_t fmt_size;
	uint32_t format_tag;
	uint32_t sample_bits;
	int is_float;

	/* The data so far, in bytes (never past what the file can name: the writer sees to it). */
	data = (uint32_t)data_bytes;
	is_float = (format == KL_AUDIO_WIRE_FORMAT_F32_LE);

	/* What the chunks before the data add to the RIFF size: PCM has 36 bytes of them, float 50. */
	riff_overhead = 36U;
	fmt_size = 16U;
	format_tag = MATH_WAV_PCM;
	if (is_float) {
		riff_overhead = 50U;
		fmt_size = 18U;
		format_tag = MATH_WAV_FLOAT;
	}

	/* The bits of a sample, as the format has them. */
	sample_bits = 32U;
	if (format == KL_AUDIO_WIRE_FORMAT_S16_LE)
		sample_bits = 16U;

	/* The RIFF chunk: its size is the file's less these 8 bytes, and the form is WAVE. */
	memcpy(header + 0, "RIFF", 4U);
	math_put32(header + 4, riff_overhead + data);
	memcpy(header + 8, "WAVE", 4U);

	/* The fmt chunk: 16 bytes of PCM, or 18 with the size of what follows (none). */
	memcpy(header + 12, "fmt ", 4U);
	math_put32(header + 16, fmt_size);
	math_put16(header + 20, format_tag);
	math_put16(header + 22, channels);
	math_put32(header + 24, rate);
	math_put32(header + 28, rate * frame_bytes);
	math_put16(header + 32, frame_bytes);
	math_put16(header + 34, sample_bits);
	at = 36U;

	/* Float: no extra bytes, and the fact chunk with the number of frames. */
	if (is_float) {
		math_put16(header + 36, 0U);
		memcpy(header + 38, "fact", 4U);
		math_put32(header + 42, 4U);
		math_put32(header + 46, data / frame_bytes);
		at = 50U;
	}

	/* The data chunk's head: the file's data follows it. */
	memcpy(header + at, "data", 4U);
	math_put32(header + at + 4U, data);

	/* Succeeded: the header's size in bytes. */
	return (size_t)at + 8U;
}

/* Stores a 16-bit number little-endian. */
static void
math_put16(
	unsigned char *place,
	unsigned value)
{
	/* The low byte, then the high. */
	place[0] = (unsigned char)(value & 0xffU);
	place[1] = (unsigned char)((value >> 8) & 0xffU);
}

/* Stores a 32-bit number little-endian. */
static void
math_put32(
	unsigned char *place,
	uint32_t value)
{
	/* The bytes, low first. */
	place[0] = (unsigned char)(value & 0xffU);
	place[1] = (unsigned char)((value >> 8) & 0xffU);
	place[2] = (unsigned char)((value >> 16) & 0xffU);
	place[3] = (unsigned char)((value >> 24) & 0xffU);
}
