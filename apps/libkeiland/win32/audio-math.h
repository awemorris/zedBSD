/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arithmetic of the Windows sound streams that does not touch the
 * system: what a stream may ask for, the position heard, the clock's
 * count of frames, the counter's nanoseconds, the ring's two parts and
 * the header of a WAV file.  It includes no Windows header, so that a
 * program of the host can test it (audio-math.c).
 */

#ifndef KEILAND_WIN32_AUDIO_MATH_H
#define KEILAND_WIN32_AUDIO_MATH_H

#include <stddef.h>
#include <stdint.h>

/* The most bytes a WAV header takes (the one with a fact chunk is 58). */
#define AUDIO_MATH_WAV_HEADER_MAX	64U

/* The frames a clock-driven device holds at most: rate / AUDIO_MATH_HOLD_DIVISOR, 40 ms. */
#define AUDIO_MATH_HOLD_DIVISOR		25U

/* A period of a clock-driven device: rate / AUDIO_MATH_PERIOD_DIVISOR frames, 10 ms. */
#define AUDIO_MATH_PERIOD_DIVISOR	100U

/* Checks what a stream asks for; gives KL_AUDIO_ERROR_NONE or KL_AUDIO_ERROR_INVALID. */
unsigned audio_math_check(unsigned format, unsigned channels, unsigned rate, unsigned buffer_frames, unsigned period_frames);

/* Gives the bytes of one frame, or 0 for a format that does not exist. */
unsigned audio_math_frame_bytes(unsigned format, unsigned channels);

/* Gives the frames of the ring: the asked number, or 250 ms when none is asked. */
unsigned audio_math_capacity(unsigned buffer_frames, unsigned rate);

/* Gives the position heard: what was read, less what the device holds and has not played (the silence at its tail left out), never back. */
uint64_t audio_math_played(uint64_t read, uint64_t delay, uint64_t silence_tail, int exact, uint64_t previous);

/* Gives the frames a clock-driven device took by a time (no more than were written). */
uint64_t audio_math_clock_consumed(int running, uint64_t base_consumed, int64_t base_ns, int64_t now_ns, unsigned rate, uint64_t written);

/* Gives the nanoseconds of a performance counter's reading; 0 when it cannot be given. */
int64_t audio_math_ns_from_counter(uint64_t ticks, uint64_t frequency);

/* Gives the frames of a position a sound device's clock reports in its own units. */
uint64_t audio_math_frames_from_position(uint64_t position, uint64_t frequency, unsigned rate);

/* Gives the frames written to a device and not yet played, from the frames its clock played. */
uint64_t audio_math_delay(uint64_t device_written, uint64_t clock_frames);

/* Splits count frames at a position of the ring into at most two parts: the first from index, the second from the start. */
void audio_math_ring_split(uint64_t position, unsigned capacity, unsigned count, unsigned *index, unsigned *first, unsigned *second);

/* Writes the header of a WAV file holding data_bytes of frames; gives the bytes it took. */
size_t audio_math_wav_header(unsigned format, unsigned channels, unsigned rate, unsigned frame_bytes, uint64_t data_bytes, unsigned char *header);

#endif
