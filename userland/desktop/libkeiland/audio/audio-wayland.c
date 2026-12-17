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
#include <stdint.h>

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

/*
 * Connects to the compositor and asks it to make a stream.
 */
int
keiui_audio_transport_open(
	struct kl_audio_stream *stream,
	const struct kl_audio_format *format,
	struct keiui_audio_transport **transport)
{
	UNUSED_PARAMETER(stream);
	UNUSED_PARAMETER(format);
	UNUSED_PARAMETER(transport);

	/* Not written yet. */
	return ENOSYS;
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
	UNUSED_PARAMETER(transport);
	UNUSED_PARAMETER(control);
	UNUSED_PARAMETER(request);

	/* Not written yet. */
	return ENOSYS;
}

/*
 * Reads what the compositor sent and tells it to audio.c.
 */
int
keiui_audio_transport_read(
	struct keiui_audio_transport *transport,
	int timeout_ms)
{
	UNUSED_PARAMETER(transport);
	UNUSED_PARAMETER(timeout_ms);

	/* Not written yet. */
	return ENOSYS;
}

/*
 * Destroys the stream's object without waiting for its answer.
 */
void
keiui_audio_transport_abandon(
	struct keiui_audio_transport *transport)
{
	UNUSED_PARAMETER(transport);
}

/*
 * Destroys the stream's objects and closes the connection.
 */
void
keiui_audio_transport_close(
	struct keiui_audio_transport *transport)
{
	UNUSED_PARAMETER(transport);
}
