/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where a playback stream's ring and its controls come from, inside
 * libkeiland.
 *
 * audio.c keeps what every build shares: the stream's record, the ring's
 * writer, the positions and the silent sink a lost stream becomes.  A
 * transport makes the stream on its far side, carries the controls and
 * brings back what the far side tells.  There are two transports: the
 * compositor's kl_audio_v1 (audio-wayland.c), and, in a build without
 * Keiland's compositor, the process's own sound (a platform layer's
 * transport).  A build links exactly one; a build that links none gets
 * the platform layer's generated stubs, where the open fails with ENOTSUP.
 *
 * The calls are serialized by audio.c: each is made with the stream's lock
 * held, or, in kl_audio_stream_open and kl_audio_stream_close, while no
 * other thread can reach the stream.  A transport takes no lock of the
 * stream's and calls nothing of audio.c's but keiui_audio_told_*.
 *
 * The told calls are made only from inside keiui_audio_transport_read, on
 * the thread that called it, in the order the far side told them.  The
 * errors they carry are the wire's KL_AUDIO_ERROR_* (kl-audio-protocol.h),
 * which audio.c turns into errno values.
 *
 * The header is private to libkeiland (its names are not exported).
 */

#ifndef KEILAND_AUDIO_TRANSPORT_H
#define KEILAND_AUDIO_TRANSPORT_H

#include <stdint.h>

/* audio.c's record of a stream (keiland_audio.h names it). */
struct kl_audio_stream;

/* What a stream asks for (keiland_audio.h). */
struct kl_audio_format;

/*
 * A transport's own record of one stream.
 *
 * Each transport defines it in its own file; audio.c holds only the
 * pointer.  keiui_audio_transport_open makes it and
 * keiui_audio_transport_close lets it go.
 */
struct keiui_audio_transport;

/*
 * How long an open or a control waits for the far side, in milliseconds.
 * An open's own wait (keiui_audio_transport_open) and audio.c's wait for
 * ready, failed or a control's result are each bounded by it.
 */
#define KEIUI_AUDIO_WAIT_MS		2000

/*
 * The controls a transport carries.  Their values are kl_audio_stream_v1's
 * request opcodes (kl-audio-protocol.h); each transport checks that with
 * _Static_assert where it maps them.
 */
#define KEIUI_AUDIO_CONTROL_START	1U	/* the far side reads the ring from now */
#define KEIUI_AUDIO_CONTROL_STOP	2U	/* a pause: what is written and not read stays */
#define KEIUI_AUDIO_CONTROL_FLUSH	3U	/* drops what is written and not read; ends a drain */
#define KEIUI_AUDIO_CONTROL_DRAIN	4U	/* plays what is written, then stops */

/*
 * Starts making a stream on the far side.
 *
 * stream is audio.c's record (not NULL); the transport keeps the pointer
 * only to pass it to keiui_audio_told_*, until keiui_audio_transport_close.
 * format is what the caller asked for (not NULL); audio.c does not check
 * it, the transport or its far side does.  *transport must be NULL on the
 * call; the transport sets it as soon as it has made its record, and
 * leaves it set whatever it returns.
 *
 * On 0 the request is under way: the far side's ready or failed is told
 * through keiui_audio_told_ready or keiui_audio_told_failed by a later
 * keiui_audio_transport_read (or by the first one, at once).  On an error
 * nothing more is told.  Either way, audio.c calls
 * keiui_audio_transport_close(*transport) exactly once afterwards (with
 * NULL when no record was made).
 *
 * It may wait, at most KEIUI_AUDIO_WAIT_MS of its own (the Wayland
 * transport's round trip for the globals); a signal does not lengthen or
 * end that wait.
 *
 * Returns 0; ENOTSUP when there is no far side (no display named, an
 * inherited socket, no kl_audio_v1, no sound on the system); EINVAL for a
 * format the streams do not carry; EMFILE for too many streams; ETIMEDOUT
 * when its own wait ran out; EPIPE when the far side ended meanwhile; or
 * ENOMEM.
 */
int keiui_audio_transport_open(struct kl_audio_stream *stream, const struct kl_audio_format *format, struct keiui_audio_transport **transport);

/*
 * Sends a control to the far side.
 *
 * transport is what keiui_audio_transport_open made (not NULL), after its
 * ready was told and before keiui_audio_transport_abandon.  control is one
 * of KEIUI_AUDIO_CONTROL_*.  request is the number the result will carry:
 * audio.c gives each control a new one (never 0) and awaits one at a time.
 *
 * On 0 the result is told by a later keiui_audio_transport_read through
 * keiui_audio_told_result with the same request (possibly with
 * KL_AUDIO_ERROR_STATE, when the far side cannot take a control in its
 * state), unless the far side ends first.
 *
 * Returns 0; EAGAIN when the far side cannot take it now (nothing was
 * sent, the stream's state is as before); EPIPE when the far side ended
 * (audio.c makes the stream a silent sink and calls only close after it);
 * or EIO for another refusal (nothing was sent, the state is as before).
 */
int keiui_audio_transport_send(struct keiui_audio_transport *transport, unsigned control, uint32_t request);

/*
 * Takes what the far side told and tells it to audio.c.
 *
 * transport is what keiui_audio_transport_open made (not NULL), before
 * keiui_audio_transport_abandon.  timeout_ms is the longest wait for
 * something to come (0: does not wait; never negative).  Everything that
 * came is passed on through keiui_audio_told_*, in order, before the
 * return.  A wait that ends with nothing, or that a signal cuts short, is
 * not a failure.
 *
 * Returns 0, or EPIPE when the far side ended (its connection closed or
 * broke); never ETIMEDOUT: audio.c keeps the deadlines.  After EPIPE, or
 * after keiui_audio_told_lost, audio.c calls only
 * keiui_audio_transport_close.
 */
int keiui_audio_transport_read(struct keiui_audio_transport *transport, int timeout_ms);

/*
 * Gives the stream's far side up without waiting, for a control left
 * unanswered past KEIUI_AUDIO_WAIT_MS.
 *
 * transport is what keiui_audio_transport_open made (not NULL).  The far
 * side lets the stream go (the Wayland transport destroys the stream's
 * object, so the compositor closes its backend stream); nothing more is
 * told.  What keiui_audio_transport_close needs stays, and that close does
 * not let the far side go a second time.  audio.c calls it at most once,
 * and after it only keiui_audio_transport_close.
 */
void keiui_audio_transport_abandon(struct keiui_audio_transport *transport);

/*
 * Lets the transport's record of a stream go: its far side, if not given
 * up yet, and its connection.  The ring is audio.c's and is not touched.
 *
 * transport is what keiui_audio_transport_open left in *transport, at any
 * point: after a failed open, after keiui_audio_transport_abandon, after
 * EPIPE, or NULL (then it does nothing).  audio.c calls it exactly once
 * for each open.
 */
void keiui_audio_transport_close(struct keiui_audio_transport *transport);

/*
 * The stream was made: its ring is the memory of fd, bytes long, with
 * capacity frames, read period frames at a time.
 *
 * fd becomes audio.c's: it maps the ring from it in the open and closes it.
 * A ready after the first one, or after a failed, is passed over and its
 * fd closed.  bytes and capacity are checked against the ring's page by
 * audio.c (a mismatch is EPROTO for the open).  period is the far side's
 * own and not used.
 */
void keiui_audio_told_ready(struct kl_audio_stream *stream, int fd, uint32_t bytes, uint32_t capacity, uint32_t period);

/*
 * The stream was not made, for error (KL_AUDIO_ERROR_*); told once,
 * instead of ready.  The open fails with error's errno value.
 */
void keiui_audio_told_failed(struct kl_audio_stream *stream, uint32_t error);

/*
 * A control's result: request is the number given to
 * keiui_audio_transport_send, error a KL_AUDIO_ERROR_* (NONE for a
 * success).  Told exactly once for each control sent with 0, unless the
 * far side ends first.  Only the request awaited counts; another one is
 * passed over.
 */
void keiui_audio_told_result(struct kl_audio_stream *stream, uint32_t request, uint32_t error);

/*
 * A drain completed and the stream stopped; request is the drain's.  Told
 * only while the stream drains (a drain stopped or flushed first tells
 * none).  The next kl_audio_stream_dispatch gives KL_AUDIO_EVENT_DRAINED.
 */
void keiui_audio_told_drained(struct kl_audio_stream *stream, uint32_t request);

/*
 * The far side found the ring empty while running; count is its total so
 * far, in the far side's own unit, and not used.  Told at most once after
 * each control.  The next kl_audio_stream_dispatch gives
 * KL_AUDIO_EVENT_UNDERRUN.
 */
void keiui_audio_told_underrun(struct kl_audio_stream *stream, uint32_t count);

/*
 * The stream is gone on the far side, for error (KL_AUDIO_ERROR_*, not
 * used): audio.c makes it a silent sink from now.  Nothing is told after
 * it, and audio.c calls only keiui_audio_transport_close.
 */
void keiui_audio_told_lost(struct kl_audio_stream *stream, uint32_t error);

#endif
