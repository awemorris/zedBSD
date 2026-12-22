/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sound streams of libkeiland's Windows layer, inside the layer.
 *
 * A stream's frames go into a ring of the process's own memory; a thread
 * of the stream (the pump) takes them from the ring to a sound device and
 * keeps the positions.  The device is WASAPI (audio-wasapi.c) or, for
 * null and wav, a clock (audio-clock.c).  Nothing here travels to another
 * process, so the stream has no far side to lose: when the default device
 * goes the pump moves to the new one, or to a clock until one comes.
 *
 * The files: audio-stream.c is what an application's thread calls
 * (kl_audio_stream_*), audio-pump.c is the pump thread and the choice of
 * the sink, audio-wasapi.c and audio-clock.c are the devices, and
 * audio-math.c is the arithmetic that touches no system call.
 *
 * Which thread uses what: the writing thread writes the ring and
 * "written"; the pump reads the ring and writes "consumed" and the
 * position heard; any thread reads the positions.  The controls are made
 * by the application's threads one at a time (control) and handed to the
 * pump under the state lock.  Lock order: control, then state; the pump
 * takes no control; no device is called with state or played_lock held.
 *
 * The header is private to the layer.
 */

#ifndef KEILAND_WIN32_AUDIO_H
#define KEILAND_WIN32_AUDIO_H

#include <keiland/keiland.h>
#include <keiland/keiland_thread.h>

#include "apps/libkeiland/win32/audio-math.h"
#include "userland/desktop/libkeiland/audio/kl-audio-protocol.h"
#include "userland/desktop/libkeiland/audio/audio-transport.h"

#include <windows.h>

#include <stddef.h>
#include <stdint.h>

/* The most wide characters of the directory a wav sink writes to. */
#define AUDIO_DIRECTORY_MAX		1024U

/* The controls (the values of the transport's, audio-transport.h). */
#define AUDIO_COMMAND_START		KEIUI_AUDIO_CONTROL_START
#define AUDIO_COMMAND_STOP		KEIUI_AUDIO_CONTROL_STOP
#define AUDIO_COMMAND_FLUSH		KEIUI_AUDIO_CONTROL_FLUSH
#define AUDIO_COMMAND_DRAIN		KEIUI_AUDIO_CONTROL_DRAIN

/* Which sink KEILAND_AUDIO asked for. */
#define AUDIO_SINK_AUTO			0U
#define AUDIO_SINK_NULL			1U
#define AUDIO_SINK_WAV			2U

/*
 * Where the sound of the process goes: KEILAND_AUDIO, read once.  For
 * wav, directory is the absolute directory the files are made in.
 */
struct audio_sink {
	unsigned kind;
	wchar_t directory[AUDIO_DIRECTORY_MAX];
};

/*
 * What a device is opened for: the stream's format.  directory is only
 * for the wav device.
 */
struct audio_device_format {
	unsigned format;
	unsigned channels;
	unsigned rate;
	unsigned frame_bytes;
	const wchar_t *directory;
};

/* One open device: each kind of device defines its own record. */
struct audio_device;

/*
 * The calls of a device.  All are made by the pump's thread only, and none
 * waits.  A frame count is in frames; a negative result says the device
 * is gone (unplugged, disabled, its service stopped).
 */
struct audio_device_ops {
	/* Opens a device for a format; gives KL_AUDIO_ERROR_NONE or why not. */
	unsigned (*open)(const struct audio_device_format *format, struct audio_device **device);

	/* Gives the event that is set when the device wants frames, or NULL when it has none. */
	HANDLE (*event)(struct audio_device *device);

	/* Gives the frames of a period. */
	unsigned (*period)(struct audio_device *device);

	/* Gives the frames the device takes now. */
	long (*avail)(struct audio_device *device);

	/* Gives the device frames; gives how many it took. */
	long (*write)(struct audio_device *device, const void *frames, unsigned long count);

	/* Gives the device frames of silence; gives how many it took. */
	long (*silence)(struct audio_device *device, unsigned long count);

	/* Gives the frames written to the device and not yet played (0 when it cannot tell). */
	long (*delay)(struct audio_device *device);

	/* Stops (on 1) or starts (on 0) the device playing; gives 0. */
	int (*pause)(struct audio_device *device, int on);

	/* Drops the frames the device holds; gives 0. */
	int (*drop)(struct audio_device *device);

	/* Tells whether the device played out everything it holds (1 or 0). */
	int (*idle)(struct audio_device *device);

	/* Closes the device. */
	void (*close)(struct audio_device *device);
};

/* The devices of the layer. */
extern const struct audio_device_ops audio_wasapi_ops;
extern const struct audio_device_ops audio_clock_null_ops;
extern const struct audio_device_ops audio_clock_wav_ops;

/*
 * What only the pump's thread touches.
 */
struct audio_pump_state {
	/* The device the frames go to, and its calls. */
	const struct audio_device_ops *ops;
	struct audio_device *device;

	/* Whether the stream runs, and whether it plays out what is written. */
	unsigned running;
	unsigned draining;

	/* Whether the ring was found empty since frames were last carried (an underrun is told once). */
	unsigned empty_told;

	/* The frames read from the ring, and of them the silence at the device's tail. */
	uint64_t read;
	uint64_t silence_tail;

	/* A period of the device, in frames. */
	unsigned period;

	/* Whether the sound plays to a clock for want of a device, and when WASAPI is tried again (the counter's nanoseconds). */
	unsigned on_fallback;
	int64_t retry_due_ns;

	/* Whether WASAPI was not yet tried (the open plays to a clock and tries it next), and when the device was put in (the counter's nanoseconds). */
	unsigned first_try;
	int64_t installed_ns;

	/* Whether COM could be used on the thread (WASAPI needs it). */
	unsigned com;

	/* The watch of the default device (audio-wasapi.c), or NULL. */
	struct audio_watcher *watcher;

	/* What the sink is, for this stream. */
	const struct audio_sink *sink;
};

/*
 * One stream.
 *
 * It is held by the application (until kl_audio_stream_close) and by the
 * pump (until its thread ends), each with one reference, and goes with
 * the last.  state guards the controls and the events; played_lock the
 * position heard.  written, consumed and flush_floor are 8-byte
 * positions read by other threads, so they are read and stored with
 * the portable atomics.
 */
struct kl_audio_stream {
	/* How many hold the record (the application and the pump). */
	volatile LONG references;

	/* What the stream plays, and the ring of its frames. */
	unsigned format;
	unsigned channels;
	unsigned rate;
	unsigned frame_bytes;
	unsigned capacity;
	unsigned char *ring;

	/* Wakes the pump; wakes the application that waits for an answer. */
	HANDLE wake;
	HANDLE told;

	/* Makes one thread at a time make a control or take events. */
	struct kl_mutex control;

	/*
	 * The state lock and what it guards: the pump opened the device (or
	 * failed, with why), the control handed over and its answer, the
	 * events not yet taken, whether the next underrun is told, and whether
	 * the application closed the stream.
	 */
	SRWLOCK state;
	unsigned opened;
	unsigned open_error;
	unsigned command_pending;
	unsigned command_what;
	uint32_t command_request;
	uint32_t next_request;
	uint32_t answer_request;
	unsigned answer_error;
	unsigned events;
	unsigned underrun_armed;
	unsigned closing;

	/* The frames written (the writing thread's, published for the pump), taken from the ring (the pump's), and the floor of the position after a flush. */
	_Alignas(8) uint64_t written;
	_Alignas(8) uint64_t consumed;
	_Alignas(8) uint64_t flush_floor;

	/* The position heard and when it was reckoned (the counter's nanoseconds); the pump writes, any thread reads. */
	SRWLOCK played_lock;
	uint64_t played;
	int64_t played_ns;

	/* What the pump's thread alone uses. */
	struct audio_pump_state pump;
};

/* Lets go of one reference to a stream; the last frees it (audio-stream.c). */
void audio_stream_release(struct kl_audio_stream *stream);

/* The pump thread's body: the argument is the stream (audio-pump.c). */
void audio_pump_run(void *argument);

/* Gives the counter's nanoseconds, in the unit of libbrowser's monotonic clock (audio-pump.c). */
int64_t audio_now_ns(void);

/* Says a line of the sound's state: to the program's error output and to the debugger (audio-pump.c). */
void audio_say(const char *line);

/* Gives where the process's sound goes (audio-pump.c). */
const struct audio_sink *audio_sink_get(void);

/* Starts watching the default render device; the watch's mark is set and wake signalled when it may have changed.  Gives NULL when it cannot be watched (audio-wasapi.c). */
struct audio_watcher *audio_watcher_start(HANDLE wake);

/* Takes the watch's mark: 1 when a change was told since it was last taken, else 0 (also for NULL) (audio-wasapi.c). */
LONG audio_watcher_take(struct audio_watcher *watcher);

/* Stops watching and lets go of the pump's reference to the watch (audio-wasapi.c). */
void audio_watcher_stop(struct audio_watcher *watcher);

/* Tells whether the default render device is not the one a WASAPI device plays on: 1 or 0 (audio-wasapi.c). */
int audio_wasapi_default_differs(struct audio_device *device);

/* How long a sound that plays to a clock for want of a device waits before it tries WASAPI again, in milliseconds. */
#define AUDIO_RETRY_MS			1000

#endif
