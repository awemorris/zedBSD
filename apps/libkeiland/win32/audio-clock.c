/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The devices of the clock, for the pump (audio-pump.c): a device that
 * takes the frames at the stream's rate by the performance counter while
 * it runs, as a sound card would, and holds at most 40 ms of them.  null
 * drops what it takes; wav also appends it to a new WAV file in a
 * directory, keeping the file's header right after every write, so the
 * file is a whole WAV file even when the process ends in the middle.
 *
 * Every call of a device is made on its pump's thread only.
 */

#include "apps/libkeiland/win32/audio-win32.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* The bytes of the zeros wav appends for a silence at a time. */
#define CLOCK_ZERO_BYTES	4096U

/* The characters of a WAV file's path: the directory and the name. */
#define CLOCK_PATH_MAX		(AUDIO_DIRECTORY_MAX + 64U)

/*
 * One device of the clock.
 *
 * The open makes it and close frees it; only the pump's thread touches
 * it.  The frames taken are base_consumed at base_ns, plus the time since
 * at the rate while running; written is every frame the pump wrote.  file
 * and the counts of the file are wav's (INVALID_HANDLE_VALUE for null).
 */
struct audio_device {
	unsigned format;
	unsigned channels;
	unsigned rate;
	unsigned frame_bytes;
	unsigned period;
	unsigned hold;

	unsigned running;
	int64_t base_ns;
	uint64_t base_consumed;
	uint64_t written;

	HANDLE file;
	uint64_t header_bytes;
	uint64_t data_bytes;
};

/*
 * The number of the next WAV file of the process (stream-<pid>-<n>.wav),
 * taken with an interlocked add by each wav device's open.
 */
static volatile LONG clock_files;

/*
 * Frames of zeros, for a silence that wav writes into its file.  It is
 * only read.
 */
static const unsigned char clock_zeros[CLOCK_ZERO_BYTES];

static unsigned clock_open_null(const struct audio_device_format *format, struct audio_device **device);
static unsigned clock_open_wav(const struct audio_device_format *format, struct audio_device **device);
static unsigned clock_open_common(const struct audio_device_format *format, struct audio_device **device);
static HANDLE clock_event(struct audio_device *device);
static unsigned clock_period(struct audio_device *device);
static long clock_avail(struct audio_device *device);
static long clock_write(struct audio_device *device, const void *frames, unsigned long count);
static long clock_silence(struct audio_device *device, unsigned long count);
static long clock_delay(struct audio_device *device);
static int clock_pause(struct audio_device *device, int on);
static int clock_drop(struct audio_device *device);
static int clock_idle(struct audio_device *device);
static void clock_close(struct audio_device *device);
static void clock_advance(struct audio_device *device);
static unsigned long clock_room(struct audio_device *device);
static int clock_append(struct audio_device *device, const void *bytes, uint64_t count);
static int clock_put(struct audio_device *device, const void *bytes, size_t count, uint64_t offset);
static int clock_header(struct audio_device *device);
static unsigned clock_file_error(DWORD error);

/* The device calls of null: the frames are dropped. */
const struct audio_device_ops audio_clock_null_ops = {
	clock_open_null,
	clock_event,
	clock_period,
	clock_avail,
	clock_write,
	clock_silence,
	clock_delay,
	clock_pause,
	clock_drop,
	clock_idle,
	clock_close
};

/* The device calls of wav: the frames are appended to the device's file. */
const struct audio_device_ops audio_clock_wav_ops = {
	clock_open_wav,
	clock_event,
	clock_period,
	clock_avail,
	clock_write,
	clock_silence,
	clock_delay,
	clock_pause,
	clock_drop,
	clock_idle,
	clock_close
};

/* Opens a device of null. */
static unsigned
clock_open_null(
	const struct audio_device_format *format,
	struct audio_device **device)
{
	unsigned error;

	/* The device that takes and counts frames. */
	error = clock_open_common(format, device);
	if (error != KL_AUDIO_ERROR_NONE)
		return error;

	/* Succeeded: the device drops what it takes. */
	return KL_AUDIO_ERROR_NONE;
}

/* Opens a device of wav: a new file in the directory, with its header. */
static unsigned
clock_open_wav(
	const struct audio_device_format *format,
	struct audio_device **device)
{
	struct audio_device *made;
	wchar_t path[CLOCK_PATH_MAX];
	const wchar_t *directory;
	wchar_t separator;
	size_t length;
	LONG number;
	DWORD error;
	unsigned wire_error;
	int count;
	int status;

	/* No directory kept: the device has nowhere to write. */
	directory = format->directory;
	if (directory == NULL || directory[0] == L'\0')
		return KL_AUDIO_ERROR_NO_DEVICE;

	/* The device that takes and counts frames, as null does. */
	wire_error = clock_open_common(format, &made);
	if (wire_error != KL_AUDIO_ERROR_NONE)
		return wire_error;

	/* The separator after the directory, unless it ends with one. */
	length = wcslen(directory);
	separator = L'\\';
	if (directory[length - 1U] == L'\\' || directory[length - 1U] == L'/')
		separator = L'\0';

	/* The name: this process's, and the next number of its files. */
	number = InterlockedIncrement(&clock_files);
	if (separator != L'\0')
		count = swprintf(path, CLOCK_PATH_MAX, L"%ls%lcstream-%lu-%ld.wav", directory, separator, (unsigned long)GetCurrentProcessId(), (long)number);
	else
		count = swprintf(path, CLOCK_PATH_MAX, L"%lsstream-%lu-%ld.wav", directory, (unsigned long)GetCurrentProcessId(), (long)number);
	if (count < 0) {
		free(made);
		return KL_AUDIO_ERROR_UNAVAILABLE;
	}

	/* A new file: one that is there is not touched. */
	made->file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
	if (made->file == INVALID_HANDLE_VALUE) {
		error = GetLastError();
		free(made);
		return clock_file_error(error);
	}

	/* The header with no data yet; a file that cannot have it is taken away again (it is the one just made). */
	made->data_bytes = 0U;
	status = clock_header(made);
	if (status != 0) {
		(void)CloseHandle(made->file);
		(void)DeleteFileW(path);
		free(made);
		return KL_AUDIO_ERROR_UNAVAILABLE;
	}

	/* Succeeded: the frames are appended after the header. */
	*device = made;
	return KL_AUDIO_ERROR_NONE;
}

/* Makes a device that takes and counts frames, which null is and wav builds on. */
static unsigned
clock_open_common(
	const struct audio_device_format *format,
	struct audio_device **device)
{
	struct audio_device *made;
	unsigned char header[AUDIO_MATH_WAV_HEADER_MAX];

	/* The record. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return KL_AUDIO_ERROR_NO_MEMORY;

	/* What it takes, and how much it holds: 40 ms, in periods of 10 ms. */
	made->format = format->format;
	made->channels = format->channels;
	made->rate = format->rate;
	made->frame_bytes = format->frame_bytes;
	made->hold = format->rate / AUDIO_MATH_HOLD_DIVISOR;
	made->period = format->rate / AUDIO_MATH_PERIOD_DIVISOR;
	if (made->period == 0U)
		made->period = 1U;
	if (made->hold < made->period)
		made->hold = made->period;

	/* The clock stands until the stream starts. */
	made->running = 0U;
	made->base_ns = audio_now_ns();
	made->file = INVALID_HANDLE_VALUE;

	/* Where the data of a file would begin. */
	made->header_bytes = (uint64_t)audio_math_wav_header(format->format, format->channels, format->rate, format->frame_bytes, 0ULL, header);

	/* Succeeded: the device. */
	*device = made;
	return KL_AUDIO_ERROR_NONE;
}

/* Gives no event: the pump looks again by itself. */
static HANDLE
clock_event(
	struct audio_device *device)
{
	(void)device;

	/* Succeeded: no event. */
	return NULL;
}

/* Gives the frames of a period. */
static unsigned
clock_period(
	struct audio_device *device)
{
	/* Succeeded: the period. */
	return device->period;
}

/* Gives the frames the device takes now: the most it holds less what it holds. */
static long
clock_avail(
	struct audio_device *device)
{
	unsigned long room;

	/* The room, once the frames played so far are counted. */
	room = clock_room(device);

	/* Succeeded: the room left. */
	return (long)room;
}

/* Takes frames (wav appends them to its file); gives how many. */
static long
clock_write(
	struct audio_device *device,
	const void *frames,
	unsigned long count)
{
	unsigned long room;
	int status;

	/* No more than the room; what does not fit is left for the pump to offer again. */
	room = clock_room(device);
	if (count > room)
		count = room;

	/* Wav: the frames go to the file, and the header follows them; a failure is the device gone. */
	if (device->file != INVALID_HANDLE_VALUE && count != 0UL) {
		status = clock_append(device, frames, (uint64_t)count * device->frame_bytes);
		if (status != 0)
			return -1;
	}

	/* The frames are held until the clock takes them. */
	device->written += count;

	/* Succeeded: what was taken. */
	return (long)count;
}

/* Takes frames of silence (wav appends zeros to its file); gives how many. */
static long
clock_silence(
	struct audio_device *device,
	unsigned long count)
{
	unsigned long room;
	uint64_t left;
	uint64_t chunk;
	int status;

	/* No more than the room. */
	room = clock_room(device);
	if (count > room)
		count = room;

	/* Wav: the zeros go to the file, a chunk of them at a time. */
	if (device->file != INVALID_HANDLE_VALUE) {
		left = (uint64_t)count * device->frame_bytes;
		while (left > 0U) {
			chunk = left;
			if (chunk > CLOCK_ZERO_BYTES)
				chunk = CLOCK_ZERO_BYTES;
			status = clock_append(device, clock_zeros, chunk);
			if (status != 0)
				return -1;
			left -= chunk;
		}
	}

	/* The frames are held until the clock takes them. */
	device->written += count;

	/* Succeeded: what was taken. */
	return (long)count;
}

/* Gives the frames the device holds and has not taken. */
static long
clock_delay(
	struct audio_device *device)
{
	/* What it holds, once the frames played so far are counted. */
	clock_advance(device);

	/* Succeeded: what is held. */
	return (long)(device->written - device->base_consumed);
}

/* Stops (on 1) or runs (on 0) the clock of the device. */
static int
clock_pause(
	struct audio_device *device,
	int on)
{
	/* What was taken until now is kept, and the clock runs from now or not at all. */
	clock_advance(device);
	device->running = 1U;
	if (on)
		device->running = 0U;

	/* Succeeded. */
	return 0;
}

/* Drops what the device holds. */
static int
clock_drop(
	struct audio_device *device)
{
	/* What is held is taken at once. */
	clock_advance(device);
	device->base_consumed = device->written;

	/* Succeeded. */
	return 0;
}

/* Tells whether the device holds nothing (1) or not (0). */
static int
clock_idle(
	struct audio_device *device)
{
	/* What it holds, once the frames played so far are counted. */
	clock_advance(device);

	/* Not idle while it holds frames. */
	if (device->written != device->base_consumed)
		return 0;

	/* Succeeded: everything written has been taken. */
	return 1;
}

/* Closes the device: the file (wav) and the record. */
static void
clock_close(
	struct audio_device *device)
{
	/* The file, if there is one. */
	if (device->file != INVALID_HANDLE_VALUE)
		(void)CloseHandle(device->file);

	/* The record. */
	free(device);
}

/* Moves the base of the clock to now, with the frames taken until then. */
static void
clock_advance(
	struct audio_device *device)
{
	int64_t now;
	uint64_t consumed;

	/* The frames taken until now become the base. */
	now = audio_now_ns();
	consumed = audio_math_clock_consumed((int)device->running, device->base_consumed, device->base_ns, now, device->rate, device->written);
	device->base_consumed = consumed;
	device->base_ns = now;
}

/* Gives the frames the device has room for: what it holds at most, less what it holds. */
static unsigned long
clock_room(
	struct audio_device *device)
{
	uint64_t held;
	uint64_t room;

	/* What it holds, once the frames played so far are counted. */
	clock_advance(device);
	held = device->written - device->base_consumed;

	/* The room left: none when it holds all it can. */
	room = 0U;
	if (device->hold > held)
		room = device->hold - held;

	/* Succeeded: the room. */
	return (unsigned long)room;
}

/* Appends bytes to the device's file and makes its header right; gives 0, or -1 when the file cannot take them (or would pass what WAV can name). */
static int
clock_append(
	struct audio_device *device,
	const void *bytes,
	uint64_t count)
{
	int status;

	/* No more than a WAV file can name: 4 GiB less the header. */
	if (device->data_bytes + count + device->header_bytes > 0xffffffffULL)
		return -1;

	/* The bytes, after the data so far (the offset is given, not the file's own position). */
	status = clock_put(device, bytes, (size_t)count, device->header_bytes + device->data_bytes);
	if (status != 0)
		return -1;

	/* The header counts them: the file is whole at any end. */
	device->data_bytes += count;
	status = clock_header(device);
	if (status != 0)
		return -1;

	/* Succeeded: the bytes are in the file. */
	return 0;
}

/* Writes bytes at an offset of the device's file; gives 0, or -1 when not all of them were written. */
static int
clock_put(
	struct audio_device *device,
	const void *bytes,
	size_t count,
	uint64_t offset)
{
	const unsigned char *at;
	OVERLAPPED position;
	DWORD done;
	DWORD chunk;
	BOOL succeeded;

	/* All of it, a chunk at a time; each write says where it goes. */
	at = bytes;
	while (count > 0U) {
		chunk = (DWORD)count;
		if (count > 0x100000U)
			chunk = 0x100000U;
		memset(&position, 0, sizeof(position));
		position.Offset = (DWORD)(offset & 0xffffffffULL);
		position.OffsetHigh = (DWORD)(offset >> 32);
		done = 0U;
		succeeded = WriteFile(device->file, at, chunk, &done, &position);
		if (!succeeded || done != chunk)
			return -1;
		at += done;
		offset += done;
		count -= done;
	}

	/* Succeeded: all of the bytes were written. */
	return 0;
}

/* Writes the header of the device's file again, whole and in one write at the file's head; gives 0 or -1. */
static int
clock_header(
	struct audio_device *device)
{
	unsigned char header[AUDIO_MATH_WAV_HEADER_MAX];
	size_t size;
	int status;

	/* One write for every number of the header, so that they always agree with each other. */
	size = audio_math_wav_header(device->format, device->channels, device->rate, device->frame_bytes, device->data_bytes, header);
	status = clock_put(device, header, size, 0U);
	if (status != 0)
		return -1;

	/* Succeeded. */
	return 0;
}

/* Gives the wire's error for the error of a file's open that failed. */
static unsigned
clock_file_error(
	DWORD error)
{
	/* No such directory (or not one). */
	if (error == ERROR_PATH_NOT_FOUND || error == ERROR_FILE_NOT_FOUND || error == ERROR_DIRECTORY)
		return KL_AUDIO_ERROR_NO_DEVICE;

	/* No memory. */
	if (error == ERROR_NOT_ENOUGH_MEMORY || error == ERROR_OUTOFMEMORY)
		return KL_AUDIO_ERROR_NO_MEMORY;

	/* Any other: the file cannot be had. */
	return KL_AUDIO_ERROR_UNAVAILABLE;
}
