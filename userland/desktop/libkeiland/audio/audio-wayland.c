/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The playback streams' transport over the compositor's kl_audio_v1.
 *
 * A stream has its own connection to the compositor (WAYLAND_DISPLAY):
 * kl_audio_v1's create_stream makes it, and its events (ready, failed,
 * result, drained, underrun, lost) are passed to audio.c through
 * keiui_audio_told_*.  The connection carries only the controls and what
 * comes of them; the sound goes through the ring audio.c maps.
 */

#include <keiland/keiland.h>

#include <wayland-client.h>

#include "audio-protocol.h"
#include "audio-transport.h"
#include "userland/desktop/libkeiland/audio/kl-audio-protocol.h"

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The nanoseconds of a second. */
#define AUDIO_WAYLAND_NS	1000000000LL

/* Marks a parameter a function does not use. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* The controls are kl_audio_stream_v1's request opcodes, so that a control is sent as it is. */
_Static_assert(KEIUI_AUDIO_CONTROL_START == KL_AUDIO_STREAM_START, "start");
_Static_assert(KEIUI_AUDIO_CONTROL_STOP == KL_AUDIO_STREAM_STOP, "stop");
_Static_assert(KEIUI_AUDIO_CONTROL_FLUSH == KL_AUDIO_STREAM_FLUSH, "flush");
_Static_assert(KEIUI_AUDIO_CONTROL_DRAIN == KL_AUDIO_STREAM_DRAIN, "drain");

/*
 * One stream's connection to the compositor.
 *
 * keiui_audio_transport_open makes it and keiui_audio_transport_close
 * frees it; audio.c serializes every call on it (audio-transport.h), so it
 * has no lock of its own.  stream is NULL once the stream's object was
 * destroyed (given up, or closed); display is NULL when no connection was
 * made.
 */
struct keiui_audio_transport {
	struct kl_audio_stream *owner;
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_proxy *audio;
	struct wl_proxy *stream;

	/* The registry's kl_audio_v1 (0: not announced), and the round trip's end. */
	uint32_t audio_name;
	unsigned synced;
};

static int audio_wayland_pump(struct keiui_audio_transport *transport, int timeout_ms);
static int audio_wayland_round_trip(struct keiui_audio_transport *transport);
static int64_t audio_wayland_now_ns(void);
static void audio_wayland_global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version);
static void audio_wayland_global_remove(void *data, struct wl_registry *registry, uint32_t name);
static void audio_wayland_sync_done(void *data, struct wl_callback *callback, uint32_t serial);
static void audio_wayland_on_ready(void *data, struct wl_proxy *proxy, int32_t fd, uint32_t bytes, uint32_t capacity, uint32_t period);
static void audio_wayland_on_failed(void *data, struct wl_proxy *proxy, uint32_t error);
static void audio_wayland_on_result(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t error);
static void audio_wayland_on_drained(void *data, struct wl_proxy *proxy, uint32_t request);
static void audio_wayland_on_underrun(void *data, struct wl_proxy *proxy, uint32_t count);
static void audio_wayland_on_lost(void *data, struct wl_proxy *proxy, uint32_t error);

/* The registry's callbacks: kl_audio_v1 is looked for. */
static const struct wl_registry_listener audio_wayland_registry_listener = {
	audio_wayland_global,
	audio_wayland_global_remove
};

/* The round trip's callback. */
static const struct wl_callback_listener audio_wayland_sync_listener = {
	audio_wayland_sync_done
};

/* A stream's events, in kl_audio_stream_v1's order. */
static const struct {
	void (*ready)(void *data, struct wl_proxy *proxy, int32_t fd, uint32_t bytes, uint32_t capacity, uint32_t period);
	void (*failed)(void *data, struct wl_proxy *proxy, uint32_t error);
	void (*result)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t error);
	void (*drained)(void *data, struct wl_proxy *proxy, uint32_t request);
	void (*underrun)(void *data, struct wl_proxy *proxy, uint32_t count);
	void (*lost)(void *data, struct wl_proxy *proxy, uint32_t error);
} audio_wayland_stream_listener = {
	audio_wayland_on_ready,
	audio_wayland_on_failed,
	audio_wayland_on_result,
	audio_wayland_on_drained,
	audio_wayland_on_underrun,
	audio_wayland_on_lost
};

/*
 * Connects to the compositor and asks it to make a stream.
 */
int
keiui_audio_transport_open(
	struct kl_audio_stream *stream,
	const struct kl_audio_format *format,
	struct keiui_audio_transport **transport)
{
	struct keiui_audio_transport *record;
	struct wl_callback *callback;
	const char *variable;
	int error;

	/* A connection made by name only: an inherited socket is the program's own, and an unnamed display may be another. */
	variable = getenv("WAYLAND_SOCKET");
	if (variable != NULL)
		return ENOTSUP;

	/* The display must be named. */
	variable = getenv("WAYLAND_DISPLAY");
	if (variable == NULL || variable[0] == '\0')
		return ENOTSUP;

	/* The record, which the caller closes whatever comes next. */
	record = calloc(1, sizeof(*record));
	if (record == NULL)
		return ENOMEM;

	/* Names the stream the record serves, and hands the record to the caller. */
	record->owner = stream;
	*transport = record;

	/* The connection to the compositor named by WAYLAND_DISPLAY. */
	record->display = wl_display_connect(NULL);
	if (record->display == NULL)
		return ENOTSUP;

	/* The registry, which announces the globals. */
	record->registry = wl_display_get_registry(record->display);
	if (record->registry == NULL)
		return ENOMEM;

	/* Listens to the announcements. */
	(void)wl_registry_add_listener(record->registry, &audio_wayland_registry_listener, record);

	/* The round trip, whose end says that all the globals are announced. */
	callback = wl_display_sync(record->display);
	if (callback == NULL)
		return ENOMEM;

	/* Listens for the round trip's end, and waits for it. */
	(void)wl_callback_add_listener(callback, &audio_wayland_sync_listener, record);
	error = audio_wayland_round_trip(record);
	if (error != 0)
		return error;

	/* No kl_audio_v1: not Keiland, another user's, or a backend without streams. */
	if (record->audio_name == 0U)
		return ENOTSUP;

	/* kl_audio_v1, then the stream. */
	record->audio = wl_registry_bind(record->registry, record->audio_name, &kl_audio_v1_interface, KL_AUDIO_VERSION);
	if (record->audio == NULL)
		return ENOMEM;

	/* The stream, asked for with the format the caller gave. */
	record->stream = wl_proxy_marshal_flags(record->audio,
						KL_AUDIO_CREATE_STREAM,
						&kl_audio_stream_v1_interface,
						KL_AUDIO_VERSION,
						0U,
						NULL,
						format->format,
						format->channels,
						format->rate,
						format->buffer_frames,
						format->period_frames);
	if (record->stream == NULL)
		return ENOMEM;

	/* Listens to the stream's events. */
	(void)wl_proxy_add_listener(record->stream, (void (**)(void))&audio_wayland_stream_listener, record);

	/* Succeeded: the request is under way (ready or failed comes with a later read). */
	return 0;
}

/*
 * Sends a control to the compositor.
 */
int
keiui_audio_transport_send(
	struct keiui_audio_transport *transport,
	unsigned control,
	uint32_t request)
{
	/* The stream's object is gone. */
	if (transport->stream == NULL)
		return EPIPE;

	/* Queued; the next read sends it. */
	(void)wl_proxy_marshal_flags(transport->stream, control, NULL, KL_AUDIO_VERSION, 0U, request);

	/* Succeeded: the control is on its way. */
	return 0;
}

/*
 * Reads what the compositor sent and tells it to audio.c.
 */
int
keiui_audio_transport_read(
	struct keiui_audio_transport *transport,
	int timeout_ms)
{
	int error;

	/* What came is passed on by the stream's listener. */
	error = audio_wayland_pump(transport, timeout_ms);

	/* Succeeded, or the connection ended. */
	return error;
}

/*
 * Destroys the stream's object without waiting for its answer.
 */
void
keiui_audio_transport_abandon(
	struct keiui_audio_transport *transport)
{
	/* The object, once; the compositor closes the stream's backend side with it. */
	if (transport->stream != NULL) {
		(void)wl_proxy_marshal_flags(transport->stream, KL_AUDIO_STREAM_DESTROY, NULL, KL_AUDIO_VERSION, WL_MARSHAL_FLAG_DESTROY);
		transport->stream = NULL;
		(void)wl_display_flush(transport->display);
	}
}

/*
 * Destroys the stream's objects and closes the connection.
 */
void
keiui_audio_transport_close(
	struct keiui_audio_transport *transport)
{
	/* Nothing to close. */
	if (transport == NULL)
		return;

	/* The objects, then the connection (the compositor closes the stream's backend side with the object). */
	if (transport->stream != NULL)
		(void)wl_proxy_marshal_flags(transport->stream, KL_AUDIO_STREAM_DESTROY, NULL, KL_AUDIO_VERSION, WL_MARSHAL_FLAG_DESTROY);

	/* kl_audio_v1's object. */
	if (transport->audio != NULL)
		(void)wl_proxy_marshal_flags(transport->audio, KL_AUDIO_DESTROY, NULL, KL_AUDIO_VERSION, WL_MARSHAL_FLAG_DESTROY);

	/* The registry. */
	if (transport->registry != NULL)
		wl_registry_destroy(transport->registry);

	/* The connection, once what waits is sent. */
	if (transport->display != NULL) {
		(void)wl_display_flush(transport->display);
		wl_display_disconnect(transport->display);
	}

	/* The record. */
	free(transport);
}

/* Sends what waits, reads what came within timeout_ms, and dispatches it. Returns 0, or EPIPE when the connection ended. */
static int
audio_wayland_pump(
	struct keiui_audio_transport *transport,
	int timeout_ms)
{
	struct pollfd descriptor;
	int status;

	/* What waits to be sent (a full socket is sent later). */
	status = wl_display_flush(transport->display);
	if (status < 0 && errno != EAGAIN)
		return EPIPE;

	/* Events read before are dispatched first. */
	status = wl_display_prepare_read(transport->display);
	if (status != 0) {
		status = wl_display_dispatch_pending(transport->display);
		if (status < 0)
			return EPIPE;

		/* Succeeded: the events read before are dispatched. */
		return 0;
	}

	/* The socket, for at most the time given. */
	descriptor.fd = wl_display_get_fd(transport->display);
	descriptor.events = POLLIN;
	descriptor.revents = 0;
	status = poll(&descriptor, 1, timeout_ms);
	if (status <= 0) {
		wl_display_cancel_read(transport->display);
		return 0;
	}

	/* Read, then dispatched; an end of the connection is the stream lost. */
	status = wl_display_read_events(transport->display);
	if (status < 0)
		return EPIPE;

	/* The events read, to their callbacks. */
	status = wl_display_dispatch_pending(transport->display);
	if (status < 0)
		return EPIPE;

	/* Succeeded: what came is dispatched. */
	return 0;
}

/* Reads until the round trip's callback came, for at most KEIUI_AUDIO_WAIT_MS in all. Returns 0, ETIMEDOUT or EPIPE. */
static int
audio_wayland_round_trip(
	struct keiui_audio_transport *transport)
{
	int64_t deadline;
	int64_t left;
	int error;

	/* Until the callback, the time is up, or the connection ends. */
	deadline = audio_wayland_now_ns() + (int64_t)KEIUI_AUDIO_WAIT_MS * 1000000LL;
	for (;;) {
		/* The callback came: every global is announced. */
		if (transport->synced)
			break;

		/* The time left. */
		left = deadline - audio_wayland_now_ns();
		if (left <= 0)
			return ETIMEDOUT;

		/* What comes in that time (a signal ends the wait early, and the loop goes on with the time left). */
		error = audio_wayland_pump(transport, (int)(left / 1000000LL) + 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: every global is announced. */
	return 0;
}

/* Gives the monotonic clock in nanoseconds. */
static int64_t
audio_wayland_now_ns(
	void)
{
	struct timespec now;

	/* The clock (it does not fail with a valid clock and place). */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded: the time. */
	return (int64_t)now.tv_sec * AUDIO_WAYLAND_NS + now.tv_nsec;
}

/* Notes kl_audio_v1 among the globals. */
static void
audio_wayland_global(
	void *data,
	struct wl_registry *registry,
	uint32_t name,
	const char *interface,
	uint32_t version)
{
	struct keiui_audio_transport *transport;
	int differs;

	UNUSED_PARAMETER(registry);
	UNUSED_PARAMETER(version);

	/* Only kl_audio_v1. */
	transport = data;
	differs = strcmp(interface, KL_AUDIO_NAME);
	if (differs != 0)
		return;

	/* Its name, to bind. */
	transport->audio_name = name;
}

/* A global that goes: kl_audio_v1 does not go while the compositor runs. */
static void
audio_wayland_global_remove(
	void *data,
	struct wl_registry *registry,
	uint32_t name)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(registry);
	UNUSED_PARAMETER(name);
}

/* The round trip's end. */
static void
audio_wayland_sync_done(
	void *data,
	struct wl_callback *callback,
	uint32_t serial)
{
	struct keiui_audio_transport *transport;

	UNUSED_PARAMETER(serial);

	/* Every global before it is announced. */
	transport = data;
	transport->synced = 1U;
	wl_callback_destroy(callback);
}

/* ready: the ring, handed to audio.c. */
static void
audio_wayland_on_ready(
	void *data,
	struct wl_proxy *proxy,
	int32_t fd,
	uint32_t bytes,
	uint32_t capacity,
	uint32_t period)
{
	struct keiui_audio_transport *transport;

	UNUSED_PARAMETER(proxy);

	/* Told as it came. */
	transport = data;
	keiui_audio_told_ready(transport->owner, fd, bytes, capacity, period);
}

/* failed: the stream was not made. */
static void
audio_wayland_on_failed(
	void *data,
	struct wl_proxy *proxy,
	uint32_t error)
{
	struct keiui_audio_transport *transport;

	UNUSED_PARAMETER(proxy);

	/* Told as it came. */
	transport = data;
	keiui_audio_told_failed(transport->owner, error);
}

/* result: the answer to a control. */
static void
audio_wayland_on_result(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	uint32_t error)
{
	struct keiui_audio_transport *transport;

	UNUSED_PARAMETER(proxy);

	/* Told as it came. */
	transport = data;
	keiui_audio_told_result(transport->owner, request, error);
}

/* drained: a drain is complete, and the stream stopped. */
static void
audio_wayland_on_drained(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request)
{
	struct keiui_audio_transport *transport;

	UNUSED_PARAMETER(proxy);

	/* Told as it came. */
	transport = data;
	keiui_audio_told_drained(transport->owner, request);
}

/* underrun: the device found the ring empty. */
static void
audio_wayland_on_underrun(
	void *data,
	struct wl_proxy *proxy,
	uint32_t count)
{
	struct keiui_audio_transport *transport;

	UNUSED_PARAMETER(proxy);

	/* Told as it came. */
	transport = data;
	keiui_audio_told_underrun(transport->owner, count);
}

/* lost: the stream is gone on the compositor's side. */
static void
audio_wayland_on_lost(
	void *data,
	struct wl_proxy *proxy,
	uint32_t error)
{
	struct keiui_audio_transport *transport;

	UNUSED_PARAMETER(proxy);

	/* Told as it came. */
	transport = data;
	keiui_audio_told_lost(transport->owner, error);
}
