/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Native zedBSD RDP session thread: TCP connect via libkeiland, TLS via
 * libssl, librdp protocol state machine, and H.264 decoding via
 * libmedia's media_decoder (vkvideo or h264sw fallback).
 *
 * For a connection the user chose, librdp composes the whole screen and the
 * thread decodes H.264 into each surface, one decoder per surface.  The
 * other connections (Display Sink) receive one H.264 stream of the whole
 * desktop, scaled to the desktop's size.
 *
 * A connection the user chose also shares the text clipboard.  The window's
 * thread and this one pass the texts through the session under its lock, and
 * every copy of them is erased before it is freed.  It also plays the
 * server's sound: this thread hands it to rdp-audio.c, which plays it on a
 * stream of its own and confirms what was played.
 *
 * With KEILAND_RDP_LOG set to 1 the thread writes lines about the
 * connection's progress to stderr: stages and numbers only, never a name, an
 * address, a certificate, a password or anything of the screen.
 *
 * The server's certificate is judged after the TLS handshake and before the
 * user's name and password are sent.  The thread keeps the first cause that
 * ends it, sets ended and posts END.  Every wait watches the waker too, so
 * that rdp_app_session_cancel stops it at once; only the name lookup cannot
 * be interrupted.
 */

#include "rdp-client.h"
#include "rdp-audio.h"

#include "userland/desktop/libmedia/media-decoder.h"
#include "userland/desktop/librdp/rdp.h"
#include "userland/desktop/librdp/rdp-tls.h"

#include <crypto/crypto.h>
#include <ssl/ssl.h>

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define UNUSED_PARAMETER(x)	((void)(x))

/* Maximum number of queued UI input events waiting for the RDP thread. */
#define RDP_SESSION_INPUTS	128U

/* Queued input kinds. */
#define RDP_IN_KEY		1U
#define RDP_IN_UNICODE		2U
#define RDP_IN_MOUSE		3U

/*
 * The time limits of one connect, the TLS handshake, the logon, one send, a
 * reactivation and the agreement on the graphics; a test may shorten them.
 */
#ifndef RDP_CONNECT_TIMEOUT_MS
#define RDP_CONNECT_TIMEOUT_MS	10000
#endif
#ifndef RDP_TLS_TIMEOUT_MS
#define RDP_TLS_TIMEOUT_MS	15000
#endif
#ifndef RDP_LOGON_TIMEOUT_MS
#define RDP_LOGON_TIMEOUT_MS	60000
#endif
#ifndef RDP_SEND_TIMEOUT_MS
#define RDP_SEND_TIMEOUT_MS	5000
#endif
#ifndef RDP_REACTIVATE_TIMEOUT_MS
#define RDP_REACTIVATE_TIMEOUT_MS	30000
#endif
#ifndef RDP_GRAPHICS_TIMEOUT_MS
#define RDP_GRAPHICS_TIMEOUT_MS	20000
#endif

/* How often the numbers of the pictures are written when the lines are on; a test may shorten it. */
#ifndef RDP_LOG_WINDOW_MS
#define RDP_LOG_WINDOW_MS	10000
#endif

/* The longest diagnostic line, its prefix and newline included. */
#define RDP_LOG_LINE		384U

/* The surfaces that keep an H.264 decoder at once; the one used longest ago gives way. */
#define RDP_SURFACE_DECODERS	4U

/* The longest the thread sleeps before it looks at its inputs again. */
#define RDP_POLL_MS		200

/* A size the window keeps this long is the one asked of the server. */
#define RDP_RESIZE_QUIET_MS	250

/*
 * Set Error Info: the server denied the connection, the account may not sign
 * in this way, or the password is asked for again (MS-RDPBCGR 2.2.5.1.1).
 */
#define RDP_ERRINFO_DENIED		0x00000007U
#define RDP_ERRINFO_LOGON_NOT_GRANTED	0x00000009U
#define RDP_ERRINFO_FRESH_CREDENTIALS	0x0000000AU

/* The Set Error Info numbers of the licensing failures. */
#define RDP_ERRINFO_LICENSE_FIRST	0x00000100U
#define RDP_ERRINFO_LICENSE_LAST	0x0000010AU

/* CredSSP NTSTATUS codes that map to retrying the user name or password. */
#define RDP_NTSTATUS_LOGON_FAILURE	0xC000006DU
#define RDP_NTSTATUS_WRONG_PASSWORD	0xC000006AU
#define RDP_NTSTATUS_NO_SUCH_USER	0xC0000064U

/* The failure codes of the server's answer to the connection request (MS-RDPBCGR 2.2.1.2.2). */
#define RDP_FAILURE_SSL_NOT_ALLOWED	0x00000002U
#define RDP_FAILURE_NO_CERTIFICATE	0x00000003U
#define RDP_FAILURE_HYBRID_REQUIRED	0x00000005U

/*
 * One queued user input event for the RDP worker thread.
 */
struct rdp_in_event {
	unsigned kind;
	uint16_t code;
	uint16_t flags;
	uint16_t x;
	uint16_t y;
};

/*
 * The H.264 decoder of one surface; decoder is NULL when the entry is free.
 * The thread opens it at the surface's first picture and closes it when the
 * surface goes, when another surface needs the entry, or at the session's end.
 */
struct surface_decoder {
	uint16_t surface_id;
	uint64_t used;			/* The order of its last use. */
	struct media_decoder *decoder;
	struct media_scaler *scaler;
};

/*
 * One connection of the client, shared by the program's UI thread and the
 * connection's own thread: rdp_app_session_start makes it, and it lasts until
 * rdp_app_session_stop has joined the thread and frees it.
 */
struct rdp_app_session {
	struct kl_app *app;
	struct kl_window *window;
	struct rdp_app_target target;
	struct kl_mutex lock;
	struct kl_thread *thread;
	struct kl_socket_waker *waker;
	struct kl_socket *sock;
	SSL_CTX *ssl_ctx;
	SSL *ssl;
	int tls_active;
	struct rdp_client *client;
	struct rdp_audio *audio;	/* The thread's: the server's sound, of a connection with a PIN; NULL without. */
	struct media_decoder *decoder;	/* Of a Display Sink connection. */
	struct media_scaler *scaler;
	struct surface_decoder surfaces[RDP_SURFACE_DECODERS];	/* The thread's. */
	uint64_t surface_uses;		/* The thread's: counts the uses of surfaces. */
	uint32_t width;
	uint32_t height;
	uint32_t *fb;
	size_t fb_cap;
	uint32_t fb_w;
	uint32_t fb_h;
	uint32_t damage_left;		/* Under lock: the rectangle of fb changed since the window last took it, */
	uint32_t damage_top;		/* its right and bottom edges outside it. */
	uint32_t damage_right;
	uint32_t damage_bottom;
	int damage_any;			/* Under lock: the rectangle holds something. */
	int damage_whole;		/* Under lock: all of fb is new to the window. */
	uint32_t *scratch;
	size_t scratch_cap;
	int stop;
	int disconnected;
	struct rdp_in_event inputs[RDP_SESSION_INPUTS];
	unsigned input_count;
	uint32_t wanted_w;
	uint32_t wanted_h;
	int wanted_resize;
	uint32_t keyboard_layout;	/* Of the language shown; 0 for the usual one. */
	int clip_offer_set;		/* Under lock: what this side's clipboard holds is to be told. */
	int clip_offer_text;		/* Under lock: it holds text. */
	char *clip_in;			/* Under lock: the server's text not taken yet, or NULL. */
	size_t clip_in_len;
	int clip_wanted;		/* Under lock: the server asks for this side's text, not taken yet. */
	int clip_out_set;		/* Under lock: an answer to that is to be sent. */
	char *clip_out;			/* Under lock: the text of the answer, or NULL for none. */
	size_t clip_out_len;
	uint32_t resize_w;		/* The thread's: the size waiting to be asked. */
	uint32_t resize_h;
	int64_t resize_due;		/* The thread's: when it is asked, or 0. */
	struct rdp_app_end end;		/* Under lock: the first cause. */
	int ended;			/* Under lock: the thread is done. */
	int connected;			/* Under lock: the desktop arrived. */
	int64_t deadline;		/* The thread's: when this step is too late, or 0. */
	int logon_sent;			/* The thread's: the logon's time limit runs. */
	int reactivating;		/* The thread's: the reactivation's time limit runs. */
	int graphics_waiting;		/* The thread's: the server has not agreed to the graphics. */
	int log;			/* Set at start: the diagnostic lines are on. */
	unsigned log_number;		/* The session's number among those with lines, from 1. */
	int64_t log_due;		/* The thread's: when the next window of numbers ends. */
	struct rdp_client_statistics log_shown;	/* The thread's: the numbers already written. */
};

/* The sessions started with diagnostic lines; only the UI thread starts sessions. */
static unsigned sessions_logged;

static void rdp_thread_entry(void *arg);
static void session_log(const struct rdp_app_session *s, const char *format, ...);
static void session_log_numbers(struct rdp_app_session *s);
static void session_log_progress(struct rdp_app_session *s);
static void session_run(struct rdp_app_session *s);
static void session_receive(struct rdp_app_session *s);
static void session_feed_failed(struct rdp_app_session *s, int feed_error);
static void session_watch_reactivation(struct rdp_app_session *s);
static void session_watch_graphics(struct rdp_app_session *s);
static void session_timed_out(struct rdp_app_session *s);
static void session_closed(struct rdp_app_session *s, uint32_t error_info);
static void session_end(struct rdp_app_session *s, enum rdp_end_reason reason, uint32_t error_info, const char *fingerprint);
static int session_stopped(struct rdp_app_session *s);
static int64_t session_now(void);
static int session_wait(struct rdp_app_session *s, struct kl_socket *socket, unsigned events, int64_t deadline);
static int session_connect_tcp(struct rdp_app_session *s);
static int session_send_bytes(void *user, const uint8_t *data, size_t len);
static void session_on_tls(void *user);
static void session_on_connected(void *user, uint32_t width, uint32_t height);
static void decoder_take_pictures(struct media_decoder *decoder, struct media_frame **last);
static struct media_frame *decoder_last_picture(struct media_decoder *decoder, const uint8_t *data, size_t len);
static int session_grow_scratch(struct rdp_app_session *s, size_t need);
static int session_store_frame(struct rdp_app_session *s, const uint32_t *pixels, size_t stride, uint32_t width, uint32_t height);
static void session_store_damage(struct rdp_app_session *s, const uint32_t *pixels, size_t stride, uint32_t left, uint32_t top, uint32_t right, uint32_t bottom);
static void session_on_avc_frame(void *user, uint32_t frame_id, uint16_t codec_id, const struct rdp_avc_stream *avc);
static int session_on_gfx_avc(void *user, uint16_t surface_id, const uint8_t *data, size_t len, uint32_t *pixels, size_t stride, uint32_t width, uint32_t height);
static void session_on_gfx_avc_release(void *user, uint16_t surface_id);
static int session_on_gfx_frame(void *user, uint32_t frame_id, const uint32_t *pixels, size_t stride, uint32_t width, uint32_t height);
static struct surface_decoder *session_surface_decoder(struct rdp_app_session *s, uint16_t surface_id, uint32_t width, uint32_t height);
static void session_close_surface(struct surface_decoder *slot);
static void session_on_resize(void *user, uint32_t width, uint32_t height);
static void session_on_disconnect(void *user, uint32_t error_info);
static void session_on_clip_offer(void *user, int has_text);
static void session_on_clip_text(void *user, const char *text, size_t len);
static void session_on_clip_request(void *user);
static void session_on_audio_format(void *user, uint32_t rate, uint32_t channels);
static void session_on_audio_data(void *user, const uint8_t *pcm, size_t len, uint16_t stamp, uint8_t block);
static void session_on_audio_close(void *user);
static void session_audio_confirm(void *user, uint16_t stamp, uint8_t block);
static void session_drain_inputs(struct rdp_app_session *s);
static void session_drain_clip(struct rdp_app_session *s);
static char *session_clip_copy(const char *text, size_t len);
static void session_clip_wipe(char *text, size_t len);
static void queue_input(struct rdp_app_session *s, unsigned kind, uint16_t code, uint16_t flags, uint16_t x, uint16_t y);
static int session_size_valid(uint32_t width, uint32_t height);

/*
 * Starts the RDP client session thread for target.
 */
int
rdp_app_session_start(
	struct kl_app *app,
	struct kl_window *window,
	const struct rdp_app_target *target,
	struct rdp_app_session **out)
{
	struct rdp_app_session *s;
	struct kl_thread_options opts;
	const char *language;
	const char *logging;
	int differs;
	int error;

	/* Every argument is needed. */
	if (app == NULL || window == NULL || target == NULL || out == NULL)
		return EINVAL;

	/* A desktop larger than the client draws is refused. */
	if (target->width > RDP_MAX_DIMENSION || target->height > RDP_MAX_DIMENSION)
		return EINVAL;

	/* The session, all zero. */
	*out = NULL;
	s = (struct rdp_app_session *)calloc(1U, sizeof(*s));
	if (s == NULL)
		return ENOMEM;

	/* The lock of what the two threads share. */
	error = kl_mutex_init(&s->lock);
	if (error != 0) {
		free(s);
		return error;
	}

	/* The waker that ends the thread's waits. */
	error = kl_socket_waker_open(&s->waker);
	if (error != 0) {
		kl_mutex_destroy(&s->lock);
		free(s);
		return error;
	}

	/* The session's own copy of the target; a size not asked for is 1280x720. */
	s->app = app;
	s->window = window;
	s->target = *target;
	s->width = target->width > 0U ? target->width : 1280U;
	s->height = target->height > 0U ? target->height : 720U;

	/* A Japanese display means a Japanese keyboard (layout 0x411). */
	language = kl_tr_language();
	differs = strcmp(language, "ja");
	s->keyboard_layout = differs == 0 ? 0x411U : 0U;

	/* The diagnostic lines are on only when the variable is exactly "1". */
	logging = getenv("KEILAND_RDP_LOG");
	if (logging != NULL) {
		differs = strcmp(logging, "1");
		if (differs == 0) {
			sessions_logged++;
			s->log = 1;
			s->log_number = sessions_logged;
		}
	}

	/* The connection's thread. */
	memset(&opts, 0, sizeof(opts));
	opts.run = rdp_thread_entry;
	opts.argument = s;
	opts.name = "rdp-client";
	opts.priority = KL_THREAD_PRIORITY_NORMAL;
	error = kl_thread_start(&opts, &s->thread);
	if (error != 0) {
		kl_socket_waker_close(s->waker);
		kl_mutex_destroy(&s->lock);
		free(s);
		return error;
	}

	/* The caller owns the session from here. */
	*out = s;

	/* Succeeded: RDP session thread running. */
	return 0;
}

/*
 * Stops the RDP session thread, waits for exit, and frees all resources.
 */
void
rdp_app_session_stop(
	struct rdp_app_session *session)
{
	unsigned i;

	/* No session, nothing to stop. */
	if (session == NULL)
		return;

	/* The thread ends before anything it uses is freed. */
	rdp_app_session_cancel(session);
	if (session->thread != NULL)
		(void)kl_thread_join(session->thread);

	/* The decoders and scalers of the surfaces. */
	for (i = 0U; i < RDP_SURFACE_DECODERS; i++)
		session_close_surface(&session->surfaces[i]);

	/* The scaler and decoder of a Display Sink connection. */
	if (session->scaler != NULL)
		media_scaler_free(session->scaler);

	/* Then that connection's decoder. */
	if (session->decoder != NULL)
		media_decoder_close(session->decoder);

	/* TLS goes before the socket under it. */
	if (session->ssl != NULL)
		SSL_free(session->ssl);

	/* Then the TLS context. */
	if (session->ssl_ctx != NULL)
		SSL_CTX_free(session->ssl_ctx);

	/* The socket last. */
	if (session->sock != NULL)
		kl_socket_close(session->sock);

	/* The waker, the lock and the pictures. */
	kl_socket_waker_close(session->waker);
	kl_mutex_destroy(&session->lock);
	free(session->fb);
	free(session->scratch);

	/* The texts of the clipboard and the password are erased before the session is freed. */
	session_clip_wipe(session->clip_in, session->clip_in_len);
	session_clip_wipe(session->clip_out, session->clip_out_len);
	OPENSSL_cleanse(session->target.password, sizeof(session->target.password));
	free(session);
}

/*
 * Asks the session's thread to stop, and returns at once.  The thread posts
 * END when it is done.
 */
void
rdp_app_session_cancel(
	struct rdp_app_session *session)
{
	if (session == NULL)
		return;

	/* The stop is written under the lock, and the waker ends the thread's wait. */
	kl_mutex_lock(&session->lock);
	session->stop = 1;
	kl_mutex_unlock(&session->lock);
	kl_socket_waker_ring(session->waker);
}

/*
 * Tells how a session ended.  Returns 1, filling *end when it is not NULL, once
 * the thread is done; 0 while it runs.
 */
int
rdp_app_session_end(
	struct rdp_app_session *session,
	struct rdp_app_end *end)
{
	int ended;

	/* Without a session nothing has ended. */
	if (session == NULL)
		return 0;

	/* The cause is read under the lock once the thread is done. */
	kl_mutex_lock(&session->lock);
	ended = session->ended;
	if (ended != 0 && end != NULL)
		*end = session->end;

	kl_mutex_unlock(&session->lock);

	/* Succeeded: whether the thread is done. */
	return ended;
}

/*
 * Returns nonzero once the remote desktop has arrived.
 */
int
rdp_app_session_connected(
	struct rdp_app_session *session)
{
	int connected;

	/* Without a session there is no connection. */
	if (session == NULL)
		return 0;

	/* Read under the lock, as the thread writes it. */
	kl_mutex_lock(&session->lock);
	connected = session->connected;
	kl_mutex_unlock(&session->lock);

	/* Succeeded. */
	return connected;
}

/*
 * Queues a Fast-Path keyboard scancode event for transmission.
 */
void
rdp_app_session_send_key(
	struct rdp_app_session *session,
	uint16_t scancode,
	uint16_t flags)
{
	if (session != NULL)
		queue_input(session, RDP_IN_KEY, scancode, flags, 0U, 0U);
}

/*
 * Queues a Fast-Path Unicode keyboard event for transmission.
 */
void
rdp_app_session_send_unicode(
	struct rdp_app_session *session,
	uint16_t codepoint,
	uint16_t flags)
{
	if (session != NULL)
		queue_input(session, RDP_IN_UNICODE, codepoint, flags, 0U, 0U);
}

/*
 * Queues a Fast-Path mouse pointer event for transmission.
 */
void
rdp_app_session_send_mouse(
	struct rdp_app_session *session,
	uint16_t flags,
	uint16_t x,
	uint16_t y)
{
	if (session != NULL)
		queue_input(session, RDP_IN_MOUSE, 0U, flags, x, y);
}

/*
 * Queues an MS-RDPEDISP resize request when the local window changes size.
 */
void
rdp_app_session_request_resize(
	struct rdp_app_session *session,
	uint32_t width,
	uint32_t height)
{
	uint32_t aligned_w;
	uint32_t aligned_h;
	int valid;

	/* No session or a size out of range asks for nothing. */
	valid = session_size_valid(width, height);
	if (session == NULL || valid == 0)
		return;

	/* Both sides are rounded up to even numbers, within the largest. */
	aligned_w = (width + 1U) & ~1U;
	aligned_h = (height + 1U) & ~1U;
	if (aligned_w > RDP_MAX_DIMENSION)
		aligned_w = RDP_MAX_DIMENSION;

	/* The height is held to the same largest side. */
	if (aligned_h > RDP_MAX_DIMENSION)
		aligned_h = RDP_MAX_DIMENSION;

	/* The thread takes the size from here and asks the server for it. */
	kl_mutex_lock(&session->lock);
	session->wanted_w = aligned_w;
	session->wanted_h = aligned_h;
	session->wanted_resize = 1;
	kl_mutex_unlock(&session->lock);
	kl_socket_waker_ring(session->waker);
}

/*
 * Copies the latest decoded 0xAARRGGBB frame into pixels (width x height).
 * Returns 1 when it did, and 0 when there is no frame yet.
 */
int
rdp_app_session_copy_frame(
	struct rdp_app_session *session,
	uint32_t *pixels,
	uint32_t width,
	uint32_t height)
{
	uint32_t y;
	uint32_t copy_w;
	uint32_t copy_h;
	size_t need;
	int valid;
	int copied;

	/* A session and a place for the pixels. */
	if (session == NULL || pixels == NULL || width == 0U || height == 0U)
		return 0;

	/* The part of the frame that fits, row by row under the lock. */
	copied = 0;
	kl_mutex_lock(&session->lock);
	valid = session_size_valid(session->fb_w, session->fb_h);
	if (session->fb != NULL && valid != 0) {
		need = (size_t)session->fb_w * (size_t)session->fb_h;
		if (session->fb_cap >= need) {
			copy_w = session->fb_w < width ? session->fb_w : width;
			copy_h = session->fb_h < height ? session->fb_h : height;
			for (y = 0U; y < copy_h; y++) {
				memcpy(pixels + (size_t)y * width,
				       session->fb + (size_t)y * session->fb_w,
				       (size_t)copy_w * sizeof(*pixels));
			}

			/* A frame was copied. */
			copied = 1;
		}
	}

	kl_mutex_unlock(&session->lock);

	/* Succeeded: whether a frame was copied. */
	return copied;
}

/*
 * Copies what is new of the latest picture since the last take into pixels
 * (width x height, the picture from the top left): all of the picture's place
 * when whole is not 0 or the picture is new as a whole.
 *
 * Returns RDP_APP_FRAME_WHOLE or RDP_APP_FRAME_PART with *part the rectangle
 * copied, or RDP_APP_FRAME_NONE, with *part unchanged, when nothing new is
 * inside the window.  What was taken is not told again, so the caller keeps
 * what it could not show.
 */
int
rdp_app_session_take_frame(
	struct rdp_app_session *session,
	uint32_t *pixels,
	uint32_t width,
	uint32_t height,
	int whole,
	struct kl_rect *part)
{
	uint32_t left;
	uint32_t top;
	uint32_t right;
	uint32_t bottom;
	uint32_t y;
	size_t need;
	int valid;
	int kind;

	/* A session, a place for the pixels and one for the rectangle. */
	if (session == NULL || pixels == NULL || part == NULL || width == 0U || height == 0U)
		return RDP_APP_FRAME_NONE;

	/* The frame is shared with the protocol thread. */
	kind = RDP_APP_FRAME_NONE;
	left = 0U;
	top = 0U;
	right = 0U;
	bottom = 0U;
	kl_mutex_lock(&session->lock);
	valid = session_size_valid(session->fb_w, session->fb_h);
	if (session->fb != NULL && valid != 0) {
		need = (size_t)session->fb_w * (size_t)session->fb_h;
		if (session->fb_cap >= need) {
			/* The part of the picture that the window shows. */
			right = session->fb_w < width ? session->fb_w : width;
			bottom = session->fb_h < height ? session->fb_h : height;
			if (whole != 0 || session->damage_whole != 0) {
				kind = RDP_APP_FRAME_WHOLE;
			} else if (session->damage_any != 0) {
				/* What changed, cut to the window. */
				left = session->damage_left;
				top = session->damage_top;
				if (session->damage_right < right)
					right = session->damage_right;

				/* The same for the rows. */
				if (session->damage_bottom < bottom)
					bottom = session->damage_bottom;

				/* A rectangle with nothing in it is no part. */
				if (left < right && top < bottom)
					kind = RDP_APP_FRAME_PART;
			}
		}
	}

	/* The rows of the rectangle, at the same place in the window's pixels. */
	if (kind != RDP_APP_FRAME_NONE) {
		for (y = top; y < bottom; y++) {
			memcpy(pixels + (size_t)y * width + left,
			       session->fb + (size_t)y * session->fb_w + left,
			       (size_t)(right - left) * sizeof(*pixels));
		}

		/* Tells the caller the rectangle it got. */
		part->x = (int)left;
		part->y = (int)top;
		part->width = (int)(right - left);
		part->height = (int)(bottom - top);
	}

	/* Taken: only what changes from now on is told by the next take. */
	session->damage_any = 0;
	session->damage_whole = 0;
	kl_mutex_unlock(&session->lock);

	/* Succeeded: what was copied, if anything. */
	return kind;
}

/*
 * Reports the latest decoded framebuffer dimensions.  Returns 1 if a frame is ready.
 */
int
rdp_app_session_frame_size(
	struct rdp_app_session *session,
	uint32_t *width,
	uint32_t *height)
{
	int ready = 0;

	/* Without a session there is no frame. */
	if (session == NULL)
		return 0;

	/* The size of the frame the two threads share. */
	kl_mutex_lock(&session->lock);
	if (session->fb != NULL && session->fb_w > 0U && session->fb_h > 0U) {
		if (width != NULL)
			*width = session->fb_w;

		/* The height goes where one was given for it. */
		if (height != NULL)
			*height = session->fb_h;

		/* A frame is there. */
		ready = 1;
	}

	kl_mutex_unlock(&session->lock);

	/* Succeeded: whether a frame is there. */
	return ready;
}

/*
 * Tells whether this side's clipboard holds text.  The session's thread offers
 * it to the server, which asks for the text only when it pastes.
 */
void
rdp_app_session_clip_offer(
	struct rdp_app_session *session,
	int has_text)
{
	if (session == NULL)
		return;

	/* The latest answer is the one told. */
	kl_mutex_lock(&session->lock);
	session->clip_offer_set = 1;
	session->clip_offer_text = has_text;
	kl_mutex_unlock(&session->lock);
	kl_socket_waker_ring(session->waker);
}

/*
 * Takes what RDP_APP_POST_CLIP told of: the server's text, its wish for this
 * side's text, both, or nothing.  Returns RDP_APP_CLIP_* bits; with
 * RDP_APP_CLIP_TEXT, *text is the text of *len bytes, ended by a NUL, which the
 * caller erases and frees.  Each is taken once.
 */
unsigned
rdp_app_session_clip_take(
	struct rdp_app_session *session,
	char **text,
	size_t *len)
{
	unsigned found;

	/* Nothing is taken until something is found. */
	*text = NULL;
	*len = 0U;
	found = 0U;
	if (session == NULL)
		return found;

	/* The text and the wish move out together. */
	kl_mutex_lock(&session->lock);
	if (session->clip_in != NULL) {
		*text = session->clip_in;
		*len = session->clip_in_len;
		session->clip_in = NULL;
		session->clip_in_len = 0U;
		found |= RDP_APP_CLIP_TEXT;
	}

	/* The server's wish for this side's text. */
	if (session->clip_wanted != 0) {
		session->clip_wanted = 0;
		found |= RDP_APP_CLIP_WANTED;
	}

	kl_mutex_unlock(&session->lock);

	/* Succeeded: what there was. */
	return found;
}

/*
 * Answers the server's wish for this side's text with len bytes of UTF-8; NULL,
 * too long a text, or one that cannot be kept says there is none.  The text is
 * copied, and one answer serves every wish waiting.
 */
void
rdp_app_session_clip_give(
	struct rdp_app_session *session,
	const char *text,
	size_t len)
{
	char *copy;
	char *old;
	size_t old_len;
	size_t kept;

	/* Without a session there is nothing to answer. */
	if (session == NULL)
		return;

	/* A copy of the session's own: the caller lets its text go at once. */
	copy = NULL;
	kept = 0U;
	if (text != NULL && len <= RDP_CLIP_TEXT_MAX) {
		copy = session_clip_copy(text, len);
		if (copy != NULL)
			kept = len;
	}

	/* The newest answer takes the place of one not sent yet. */
	kl_mutex_lock(&session->lock);
	old = session->clip_out;
	old_len = session->clip_out_len;
	session->clip_out = copy;
	session->clip_out_len = kept;
	session->clip_out_set = 1;
	kl_mutex_unlock(&session->lock);
	session_clip_wipe(old, old_len);
	kl_socket_waker_ring(session->waker);
}

/* Worker thread entry point: runs the session, then tells the program. */
static void
rdp_thread_entry(
	void *arg)
{
	struct rdp_app_session *s;

	/* Runs the session to its end. */
	s = (struct rdp_app_session *)arg;
	session_run(s);

	/*
	 * Every path ends with a cause: a stop asked for when nothing else came
	 * first, else a protocol failure that nothing above named.  It is kept
	 * while the client can still count what it saw.
	 */
	session_end(s, RDP_END_PROTOCOL, 0U, NULL);

	/* The sound's stream closes before the client, so no confirmation follows its end. */
	rdp_audio_destroy(s->audio);
	s->audio = NULL;

	/* Leaves the protocol; the client erases its copy of the password. */
	if (s->client != NULL) {
		rdp_client_disconnect(s->client);
		rdp_client_destroy(s->client);
		s->client = NULL;
	}

	/* The session's copy of the password goes too. */
	OPENSSL_cleanse(s->target.password, sizeof(s->target.password));

	/* Ended, with its cause kept. */
	kl_mutex_lock(&s->lock);
	s->ended = 1;
	kl_mutex_unlock(&s->lock);
	(void)kl_app_post(s->app, RDP_APP_POST_END, s);
}

/* Writes one diagnostic line with one call, when the lines are on. */
static void
session_log(
	const struct rdp_app_session *s,
	const char *format,
	...)
{
	char line[RDP_LOG_LINE];
	va_list arguments;
	size_t length;

	/* Nothing is formatted when the lines are off. */
	if (s->log == 0)
		return;

	/* The prefix names the session only when the process has had more than one. */
	if (s->log_number > 1U)
		(void)snprintf(line, sizeof(line), "rdp[%u]: ", s->log_number);
	else
		(void)snprintf(line, sizeof(line), "rdp: ");

	/* The line's own text, leaving room for the newline. */
	length = strlen(line);
	va_start(arguments, format);
	(void)vsnprintf(line + length, sizeof(line) - length - 1U, format, arguments);
	va_end(arguments);
	length = strlen(line);
	line[length] = '\n';
	line[length + 1U] = '\0';

	/* Succeeded: one call, so that lines of two threads do not mix. */
	(void)fputs(line, stderr);
}

/* Writes the numbers that changed and that are told as soon as they are known. */
static void
session_log_numbers(
	struct rdp_app_session *s)
{
	struct rdp_client_statistics statistics;

	/* Reads them only for the lines. */
	if (s->log == 0 || s->client == NULL)
		return;

	/* What the client has counted so far. */
	rdp_client_statistics(s->client, &statistics);

	/* The sign-in's version. */
	if (statistics.credssp_version != s->log_shown.credssp_version) {
		session_log(s, "credssp server version %" PRIu32, statistics.credssp_version);
		s->log_shown.credssp_version = statistics.credssp_version;
	}

	/* The graphics the server agreed to. */
	if (statistics.caps_version != s->log_shown.caps_version) {
		session_log(s, "graphics caps 0x%" PRIx32, statistics.caps_version);
		s->log_shown.caps_version = statistics.caps_version;
	}

	/* The size of the output. */
	if (statistics.output_width != s->log_shown.output_width ||
	    statistics.output_height != s->log_shown.output_height) {
		session_log(s, "output %" PRIu32 "x%" PRIu32, statistics.output_width, statistics.output_height);
		s->log_shown.output_width = statistics.output_width;
		s->log_shown.output_height = statistics.output_height;
	}
}

/*
 * Writes the new numbers, and once a window has passed, what came in it: the
 * last surface made, the channel requests and the pictures by codec.
 */
static void
session_log_progress(
	struct rdp_app_session *s)
{
	struct rdp_client_statistics statistics;
	const struct rdp_client_statistics *shown;
	int64_t now;

	/* The clock is read only for the lines. */
	if (s->log == 0)
		return;

	/* The numbers told at once come first. */
	session_log_numbers(s);
	now = session_now();
	if (now < s->log_due)
		return;

	/* The next window starts now. */
	s->log_due = now + RDP_LOG_WINDOW_MS;
	rdp_client_statistics(s->client, &statistics);
	shown = &s->log_shown;

	/* Only the surface made last in the window is told. */
	if (statistics.surfaces_created != shown->surfaces_created) {
		session_log(s, "surface %" PRIu32 "x%" PRIu32, statistics.surface_width, statistics.surface_height);
		s->log_shown.surfaces_created = statistics.surfaces_created;
	}

	/* The channel requests, as totals. */
	if (statistics.channels_opened != shown->channels_opened ||
	    statistics.channels_refused != shown->channels_refused) {
		session_log(s, "channels opened %" PRIu32 " refused %" PRIu32,
			    statistics.channels_opened, statistics.channels_refused);
		s->log_shown.channels_opened = statistics.channels_opened;
		s->log_shown.channels_refused = statistics.channels_refused;
	}

	/* A window without a frame has no line of pictures. */
	if (statistics.frames == shown->frames)
		return;

	/* The totals are told as what came since the last line. */
	session_log(s, "frames %" PRIu64
		    " h264 %" PRIu64 "/%" PRIu64 " clear %" PRIu64 "/%" PRIu64
		    " rfx %" PRIu64 "/%" PRIu64 " planar %" PRIu64 "/%" PRIu64
		    " raw %" PRIu64 "/%" PRIu64,
		    statistics.frames - shown->frames,
		    statistics.pictures[RDP_COUNT_AVC420] - shown->pictures[RDP_COUNT_AVC420],
		    statistics.pixels[RDP_COUNT_AVC420] - shown->pixels[RDP_COUNT_AVC420],
		    statistics.pictures[RDP_COUNT_CLEAR] - shown->pictures[RDP_COUNT_CLEAR],
		    statistics.pixels[RDP_COUNT_CLEAR] - shown->pixels[RDP_COUNT_CLEAR],
		    statistics.pictures[RDP_COUNT_RFX] - shown->pictures[RDP_COUNT_RFX],
		    statistics.pixels[RDP_COUNT_RFX] - shown->pixels[RDP_COUNT_RFX],
		    statistics.pictures[RDP_COUNT_PLANAR] - shown->pictures[RDP_COUNT_PLANAR],
		    statistics.pixels[RDP_COUNT_PLANAR] - shown->pixels[RDP_COUNT_PLANAR],
		    statistics.pictures[RDP_COUNT_RAW] - shown->pictures[RDP_COUNT_RAW],
		    statistics.pixels[RDP_COUNT_RAW] - shown->pixels[RDP_COUNT_RAW]);
	s->log_shown.frames = statistics.frames;
	memcpy(s->log_shown.pictures, statistics.pictures, sizeof(statistics.pictures));
	memcpy(s->log_shown.pixels, statistics.pixels, sizeof(statistics.pixels));
}

/* Connects, then runs the protocol until something ends the session. */
static void
session_run(
	struct rdp_app_session *s)
{
	struct media_track track;
	struct rdp_callbacks cb;
	struct rdp_client_config cfg;
	struct kl_socket_wait waits[2];
	size_t ready;
	int64_t left;
	int64_t now;
	int audio_wait;
	int timeout;
	int stopping;
	int error;

	/*
	 * A Display Sink connection has one H.264 stream of the whole desktop,
	 * whose decoder (vkvideo or h264sw fallback) is opened before anything
	 * is sent.  A connection the user chose opens one for each surface later.
	 */
	if (s->target.verify != RDP_VERIFY_PIN) {
		memset(&track, 0, sizeof(track));
		track.kind = MEDIA_TRACK_VIDEO;
		track.codec = MEDIA_CODEC_H264;
		track.width = s->width;
		track.height = s->height;
		error = media_decoder_open(&track, &s->decoder);
		if (error != 0) {
			session_end(s, RDP_END_DECODER, 0U, NULL);
			return;
		}
	}

	/* The first window of the numbers starts here. */
	if (s->log != 0)
		s->log_due = session_now() + RDP_LOG_WINDOW_MS;

	/* The TCP connection, with its own reason when it fails. */
	error = session_connect_tcp(s);
	if (error != 0)
		return;

	/* The protocol state machine. */
	memset(&cb, 0, sizeof(cb));
	cb.send_bytes = session_send_bytes;
	cb.on_tls_required = session_on_tls;
	cb.on_connected = session_on_connected;
	cb.on_resize = session_on_resize;
	cb.on_disconnect = session_on_disconnect;

	/* The whole screen for a connection the user chose, one stream for Display Sink. */
	if (s->target.verify == RDP_VERIFY_PIN) {
		cb.on_gfx_avc = session_on_gfx_avc;
		cb.on_gfx_avc_release = session_on_gfx_avc_release;
		cb.on_gfx_frame = session_on_gfx_frame;
		cb.on_clip_offer = session_on_clip_offer;
		cb.on_clip_text = session_on_clip_text;
		cb.on_clip_request = session_on_clip_request;

		/* The server's sound plays here; without memory for it the connection is silent. */
		s->audio = rdp_audio_create(session_audio_confirm, s);
		if (s->audio != NULL) {
			cb.on_audio_format = session_on_audio_format;
			cb.on_audio_data = session_on_audio_data;
			cb.on_audio_close = session_on_audio_close;
		}
	} else {
		cb.on_avc_frame = session_on_avc_frame;
	}

	/* The protocol's client, which calls the functions above. */
	s->client = rdp_client_create(&cb, s);
	if (s->client == NULL) {
		session_end(s, RDP_END_MEMORY, 0U, NULL);
		return;
	}

	/* The connection request; the client takes its own copy of the password. */
	memset(&cfg, 0, sizeof(cfg));
	cfg.width = s->width;
	cfg.height = s->height;
	cfg.domain = s->target.domain;
	cfg.user_name = s->target.user;
	cfg.password = s->target.password;
	cfg.client_name = "zedbsd-rdp";
	cfg.keyboard_layout = s->keyboard_layout;
	if (s->target.verify == RDP_VERIFY_PIN) {
		cfg.security = RDP_SECURITY_NLA_OR_TLS;
		cfg.server_name = s->target.host;
		cfg.channels = RDP_CHANNEL_CLIPBOARD;
		if (s->audio != NULL)
			cfg.channels |= RDP_CHANNEL_AUDIO;
	} else {
		cfg.security = RDP_SECURITY_TLS;
		cfg.server_name = NULL;
	}

	/* The time limit of the negotiation and the TLS handshake. */
	s->deadline = session_now() + RDP_TLS_TIMEOUT_MS;
	session_log(s, "stage negotiate");
	error = rdp_client_connect(s->client, &cfg);
	OPENSSL_cleanse(s->target.password, sizeof(s->target.password));
	if (error != RDP_OK) {
		session_end(s, RDP_END_PROTOCOL, 0U, NULL);
		return;
	}

	/* Receives, and sends the queued input, until something ends the session. */
	for (;;) {
		stopping = session_stopped(s);
		if (stopping != 0 || s->disconnected != 0)
			break;

		/* Sends what the window has queued; a failed send ends the session. */
		session_drain_inputs(s);
		if (s->disconnected != 0)
			break;

		/* Then what the window said of the clipboard. */
		session_drain_clip(s);
		if (s->disconnected != 0)
			break;

		/* Plays the sound that is due; a confirmation that cannot be sent ends the session. */
		now = session_now();
		audio_wait = rdp_audio_run(s->audio, now);
		if (s->disconnected != 0)
			break;

		/* The lines of the progress, when they are on. */
		session_log_progress(s);

		/* A step that takes too long ends the session. */
		timeout = RDP_POLL_MS;
		if (s->deadline != 0) {
			left = s->deadline - session_now();
			if (left <= 0) {
				session_timed_out(s);
				break;
			}

			/* The poll wakes no later than the limit. */
			if (left < timeout)
				timeout = (int)left;
		}

		/* A size waiting to be asked wakes the thread when it is due. */
		if (s->resize_due != 0) {
			left = s->resize_due - session_now();
			if (left < 0)
				left = 0;

			/* The poll wakes no later than that. */
			if (left < timeout)
				timeout = (int)left;
		}

		/* Sound that waits to start or to be confirmed wakes it too. */
		if (audio_wait >= 0 && audio_wait < timeout)
			timeout = audio_wait;

		/* Waits for the server or for the window. */
		memset(waits, 0, sizeof(waits));
		waits[0].socket = s->sock;
		waits[0].events = KL_SOCKET_READABLE;
		waits[1].waker = s->waker;
		waits[1].events = KL_SOCKET_READABLE;
		ready = 0U;
		error = kl_socket_poll(waits, 2U, timeout, &ready);
		if (error != 0) {
			session_closed(s, 0U);
			break;
		}

		/* Reads what the server sent. */
		if (waits[0].ready != 0U)
			session_receive(s);
	}
}

/* Reads everything the socket holds and feeds it to the protocol. */
static void
session_receive(
	struct rdp_app_session *s)
{
	uint8_t rxbuf[16384];
	size_t got;
	int64_t now;
	int ssl_rc;
	int ssl_error;
	int stopping;
	int sent;
	int error;

	/* Reads and feeds until the socket has no more or the session ends. */
	for (;;) {
		/* A server that keeps sending must not outlast a stop or a time limit. */
		stopping = session_stopped(s);
		if (stopping != 0 || s->disconnected != 0)
			return;

		/* A step's time limit ends the session here too. */
		now = session_now();
		if (s->deadline != 0 && now >= s->deadline) {
			session_timed_out(s);
			s->disconnected = 1;
			return;
		}

		/* Plain bytes before TLS, records after. */
		if (s->tls_active != 0) {
			ssl_rc = SSL_read(s->ssl, rxbuf, (int)sizeof(rxbuf));
			if (ssl_rc <= 0) {
				ssl_error = SSL_get_error(s->ssl, ssl_rc);
				if (ssl_error == SSL_ERROR_WANT_READ ||
				    ssl_error == SSL_ERROR_WANT_WRITE)
					return;
				session_closed(s, 0U);
				s->disconnected = 1;
				return;
			}

			/* The record's plain bytes. */
			got = (size_t)ssl_rc;
		} else {
			error = kl_socket_receive(s->sock, rxbuf, sizeof(rxbuf), &got);
			if (error == EAGAIN)
				return;

			/* A closed or broken socket ends the session. */
			if (error != 0 || got == 0U) {
				session_closed(s, 0U);
				s->disconnected = 1;
				return;
			}
		}

		/* The protocol turns the bytes into events and answers. */
		error = rdp_client_feed(s->client, rxbuf, got);
		if (error != RDP_OK) {
			session_feed_failed(s, error);
			s->disconnected = 1;
			return;
		}

		/* The time limits and the lines follow what the server said. */
		session_watch_reactivation(s);
		session_watch_graphics(s);
		session_log_progress(s);

		/* Sound starts and is confirmed even while the server keeps sending. */
		now = session_now();
		(void)rdp_audio_run(s->audio, now);

		/* Records once credentials have been handed to the transport. */
		sent = rdp_client_credentials_sent(s->client);
		if (sent != 0 && s->logon_sent == 0)
			s->logon_sent = 1;
	}
}

/*
 * Gives a server that deactivated the session a time limit to activate it
 * again, and takes the limit away once it has.  A server that still has to
 * agree to the graphics gets that time limit again after it.
 */
static void
session_watch_reactivation(
	struct rdp_app_session *s)
{
	int connected;
	int ready;

	/* A server that has not activated the session yet has no limit to give. */
	connected = rdp_client_is_connected(s->client);
	if (connected == 0)
		return;

	/* A ready session ends a reactivation that was under way. */
	ready = rdp_client_is_ready(s->client);
	if (ready != 0) {
		if (s->reactivating != 0) {
			s->reactivating = 0;
			session_log(s, "stage active");
			s->deadline = 0;
			if (s->graphics_waiting != 0)
				s->deadline = session_now() + RDP_GRAPHICS_TIMEOUT_MS;
		}

		/* Ready: nothing more to wait for. */
		return;
	}

	/* The reactivation's time limit starts when it begins. */
	if (s->reactivating == 0) {
		s->reactivating = 1;
		session_log(s, "stage reactivating");
		s->deadline = session_now() + RDP_REACTIVATE_TIMEOUT_MS;
	}
}

/* Takes the graphics' time limit away once the server has agreed to them. */
static void
session_watch_graphics(
	struct rdp_app_session *s)
{
	int agreed;

	/* Only a session still waiting for the graphics has this limit. */
	if (s->graphics_waiting == 0)
		return;

	/* The server has agreed once the client says so. */
	agreed = rdp_client_has_graphics(s->client);
	if (agreed == 0)
		return;

	/* The wait for the graphics is over. */
	s->graphics_waiting = 0;
	session_log(s, "stage graphics");

	/* A reactivation's time limit still runs when one is under way. */
	if (s->reactivating == 0)
		s->deadline = 0;
}

/*
 * Ends a session whose step took too long: a server that never agreed to the
 * graphics sends its screen in a form this client does not show.
 */
static void
session_timed_out(
	struct rdp_app_session *s)
{
	enum rdp_end_reason reason;

	/* A server that never agreed to the graphics is told apart from a slow one. */
	reason = RDP_END_TIMEOUT;
	if (s->graphics_waiting != 0 && s->reactivating == 0)
		reason = RDP_END_GRAPHICS;

	/* The cause shown is the one found. */
	session_end(s, reason, 0U, NULL);
}

/* Names the cause when the protocol turns down what the server sent. */
static void
session_feed_failed(
	struct rdp_app_session *s,
	int feed_error)
{
	struct rdp_failure fail;
	enum rdp_end_reason reason;
	uint32_t error_info;
	uint32_t code;
	int refused;

	/* Memory running out is not the server's fault. */
	if (feed_error == RDP_ERR_NOMEM) {
		session_end(s, RDP_END_MEMORY, 0U, NULL);
		return;
	}

	/* The client names what failed; the cause shown follows from it. */
	reason = RDP_END_PROTOCOL;
	error_info = 0U;
	memset(&fail, 0, sizeof(fail));
	rdp_client_failure(s->client, &fail);
	switch (fail.kind) {
	case RDP_FAIL_SIGN_IN:
		error_info = fail.code;
		if (fail.code == RDP_NTSTATUS_LOGON_FAILURE ||
		    fail.code == RDP_NTSTATUS_WRONG_PASSWORD ||
		    fail.code == RDP_NTSTATUS_NO_SUCH_USER)
			reason = RDP_END_AUTH;
		else
			reason = RDP_END_ACCOUNT;

		break;
	case RDP_FAIL_ACCESS:
		reason = RDP_END_DENIED;
		error_info = fail.code;
		break;
	case RDP_FAIL_CREDSSP_VERSION:
		reason = RDP_END_OLD_SECURITY;
		error_info = fail.code;
		break;
	case RDP_FAIL_SERVER_KEY:
		reason = RDP_END_NOT_GENUINE;
		error_info = fail.code;
		break;
	case RDP_FAIL_NEGOTIATION:
		if (fail.code == RDP_FAILURE_HYBRID_REQUIRED)
			reason = RDP_END_NEED_NLA;
		else if (fail.code == 0U ||
			 fail.code == RDP_FAILURE_SSL_NOT_ALLOWED ||
			 fail.code == RDP_FAILURE_NO_CERTIFICATE)
			reason = RDP_END_NO_TLS;
		break;
	case RDP_FAIL_LICENSE:
		reason = RDP_END_LICENSE;
		error_info = fail.code;
		break;
	case RDP_FAIL_GRAPHICS:
		reason = RDP_END_GRAPHICS;
		error_info = fail.code;
		break;
	case RDP_FAIL_PROTOCOL:
	case RDP_FAIL_NONE:
		code = 0U;
		refused = rdp_client_refusal(s->client, &code);
		if (refused != 0) {
			if (code == RDP_FAILURE_HYBRID_REQUIRED)
				reason = RDP_END_NEED_NLA;
			else if (code == 0U ||
				 code == RDP_FAILURE_SSL_NOT_ALLOWED ||
				 code == RDP_FAILURE_NO_CERTIFICATE)
				reason = RDP_END_NO_TLS;
		}

		break;
	}

	/* The first cause is kept. */
	session_end(s, reason, error_info, NULL);
}

/*
 * Names the cause when the server ends the connection: a logon turned down
 * when it comes after the name and password and before the desktop, or the
 * cause the server's number names at any time.
 */
static void
session_closed(
	struct rdp_app_session *s,
	uint32_t error_info)
{
	enum rdp_end_reason reason;
	int sent;

	/* A logon turned down and the numbers the server gives name their own causes. */
	reason = RDP_END_CLOSED;
	sent = 0;
	if (s->client != NULL)
		sent = rdp_client_credentials_sent(s->client);

	/* The server closed after the name and password and before the desktop. */
	if (sent != 0 && s->connected == 0) {
		if (error_info == 0U || error_info == RDP_ERRINFO_DENIED)
			reason = RDP_END_AUTH;
	}

	/* The numbers that name a cause at any time. */
	if (error_info == RDP_ERRINFO_LOGON_NOT_GRANTED)
		reason = RDP_END_DENIED;
	else if (error_info == RDP_ERRINFO_FRESH_CREDENTIALS)
		reason = RDP_END_AUTH;
	else if (error_info >= RDP_ERRINFO_LICENSE_FIRST &&
		 error_info <= RDP_ERRINFO_LICENSE_LAST)
		reason = RDP_END_LICENSE;

	/* The first cause is kept. */
	session_end(s, reason, error_info, NULL);
}

/* Keeps the first cause that ends the session; a stop asked for outranks it. */
static void
session_end(
	struct rdp_app_session *s,
	enum rdp_end_reason reason,
	uint32_t error_info,
	const char *fingerprint)
{
	struct rdp_client_statistics statistics;
	int sent;
	int first;

	/* Whether the name and password have left, asked while there is a client. */
	sent = 0;
	if (s->client != NULL)
		sent = rdp_client_credentials_sent(s->client);

	/* The first cause is kept; a stop asked for outranks it. */
	first = 0;
	kl_mutex_lock(&s->lock);
	if (s->end.reason == RDP_END_NONE) {
		first = 1;
		if (s->stop != 0) {
			reason = RDP_END_CANCELLED;
			error_info = 0U;
			fingerprint = NULL;
		}

		/* Keeps the cause and what was known with it. */
		s->end.reason = reason;
		s->end.error_info = error_info;
		s->end.credentials_sent = sent;
		if (fingerprint != NULL)
			(void)snprintf(s->end.fingerprint, sizeof(s->end.fingerprint), "%s", fingerprint);
	}

	kl_mutex_unlock(&s->lock);

	/* The last lines, only for the first cause; the fingerprint is not among them. */
	if (first == 0 || s->log == 0)
		return;

	/* The numbers, then the end's line. */
	session_log_numbers(s);
	rdp_client_statistics(s->client, &statistics);
	session_log(s, "end %d info 0x%" PRIx32 " frames %" PRIu64, (int)reason, error_info, statistics.frames);

	/* Nothing follows the end's line. */
	s->log = 0;
}

/* Tells whether a stop was asked for. */
static int
session_stopped(
	struct rdp_app_session *s)
{
	int stopping;

	/* The flag is written by the UI thread under the lock. */
	kl_mutex_lock(&s->lock);
	stopping = s->stop;
	kl_mutex_unlock(&s->lock);

	/* Succeeded. */
	return stopping;
}

/* The monotonic clock in milliseconds. */
static int64_t
session_now(void)
{
	struct timespec now;

	/* The monotonic clock is always there. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded. */
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/*
 * Waits until the socket is ready for the events.  Returns 0 then, ECANCELED
 * when a stop is asked for, ETIMEDOUT past the deadline (0 for none), or the
 * error of the poll.  A waker rung for input only does not end the wait.
 */
static int
session_wait(
	struct rdp_app_session *s,
	struct kl_socket *socket,
	unsigned events,
	int64_t deadline)
{
	struct kl_socket_wait waits[2];
	size_t ready;
	int64_t left;
	int timeout;
	int stopping;
	int error;

	/* Polls until the socket is ready, a stop is asked for or the time is up. */
	for (;;) {
		stopping = session_stopped(s);
		if (stopping != 0)
			return ECANCELED;

		/* The time left of the limit. */
		timeout = KL_SOCKET_FOREVER;
		if (deadline != 0) {
			left = deadline - session_now();
			if (left <= 0)
				return ETIMEDOUT;

			/* The poll takes the time as an int. */
			if (left > INT_MAX)
				left = INT_MAX;

			/* What is left of the limit. */
			timeout = (int)left;
		}

		/* Waits for the socket or the waker. */
		memset(waits, 0, sizeof(waits));
		waits[0].socket = socket;
		waits[0].events = events;
		waits[1].waker = s->waker;
		waits[1].events = KL_SOCKET_READABLE;
		ready = 0U;
		error = kl_socket_poll(waits, 2U, timeout, &ready);
		if (error != 0)
			return error;

		/* A rung waker alone goes round again and looks at the stop. */
		if (waits[0].ready != 0U)
			break;
	}

	/* Succeeded: the socket is ready. */
	return 0;
}

/*
 * Resolves the host and connects a non-blocking socket to the first address
 * that answers; the session ends with the last address's cause when none does.
 */
static int
session_connect_tcp(
	struct rdp_app_session *s)
{
	struct kl_address addrs[8];
	enum rdp_end_reason reason;
	size_t count;
	size_t i;
	struct kl_socket *sock;
	int stopping;
	int error;

	/* The name lookup cannot be interrupted; a stop is looked at after it. */
	session_log(s, "stage resolve");
	count = 0U;
	error = kl_socket_resolve(s->target.host, s->target.port, KL_ADDRESS_ANY,
				  KL_SOCKET_STREAM, addrs, 8U, &count);
	if (error != 0 || count == 0U) {
		session_end(s, RDP_END_RESOLVE, 0U, NULL);
		return EHOSTUNREACH;
	}

	/* Tries each address in turn until one connects. */
	session_log(s, "stage connect");
	reason = RDP_END_UNREACHABLE;
	for (i = 0U; i < count; i++) {
		stopping = session_stopped(s);
		if (stopping != 0) {
			session_end(s, RDP_END_CANCELLED, 0U, NULL);
			return ECANCELED;
		}

		/* A new socket for this address. */
		error = kl_socket_open(addrs[i].family, KL_SOCKET_STREAM,
				       KL_SOCKET_NONBLOCKING, &sock);
		if (error != 0) {
			reason = RDP_END_UNREACHABLE;
			continue;
		}

		/* A connect in progress is waited for, up to its limit. */
		error = kl_socket_connect(sock, &addrs[i]);
		if (error == EINPROGRESS) {
			error = session_wait(s, sock, KL_SOCKET_WRITABLE,
					     session_now() + RDP_CONNECT_TIMEOUT_MS);
			if (error == 0)
				error = kl_socket_connect_result(sock);
		}

		/* Connected. */
		if (error == 0)
			break;

		/* This address's socket goes; a stop asked for ends the session. */
		kl_socket_close(sock);
		if (error == ECANCELED) {
			session_end(s, RDP_END_CANCELLED, 0U, NULL);
			return ECANCELED;
		}

		/* The cause of this address; the last one is reported. */
		reason = RDP_END_UNREACHABLE;
		if (error == ECONNREFUSED)
			reason = RDP_END_REFUSED;

		/* A connect that timed out is told as such. */
		if (error == ETIMEDOUT)
			reason = RDP_END_TIMEOUT;
	}

	/* No address answered: the last one's cause ends the session. */
	if (i == count) {
		session_end(s, reason, 0U, NULL);
		return ECONNREFUSED;
	}

	/* The socket is the session's, and sends without delay. */
	(void)kl_socket_set_option(sock, KL_SOCKET_NO_DELAY, 1);
	s->sock = sock;

	/* Succeeded: the socket is connected. */
	return 0;
}

/* Sends raw or TLS-encrypted bytes on the session's TCP socket. */
static int
session_send_bytes(
	void *user,
	const uint8_t *data,
	size_t len)
{
	struct rdp_app_session *s;
	size_t off;
	size_t sent;
	unsigned events;
	int64_t limit;
	int ssl_rc;
	int ssl_error;
	int error;

	/* The send's own limit, or the step's when that comes first. */
	s = (struct rdp_app_session *)user;
	limit = session_now() + RDP_SEND_TIMEOUT_MS;
	if (s->deadline != 0 && s->deadline < limit)
		limit = s->deadline;

	/* Writes until every byte is out or the send cannot go on. */
	off = 0U;
	error = 0;
	while (off < len) {
		events = KL_SOCKET_WRITABLE;
		if (s->tls_active != 0) {
			ssl_rc = SSL_write(s->ssl, data + off, (int)(len - off));
			if (ssl_rc > 0) {
				off += (size_t)ssl_rc;
				continue;
			}

			/* A full or waiting TLS stream is waited for; anything else is an error. */
			ssl_error = SSL_get_error(s->ssl, ssl_rc);
			if (ssl_error != SSL_ERROR_WANT_WRITE &&
			    ssl_error != SSL_ERROR_WANT_READ) {
				error = EIO;
				break;
			}

			/* A read that is wanted first waits for the socket to be readable. */
			if (ssl_error == SSL_ERROR_WANT_READ)
				events = KL_SOCKET_READABLE;
		} else {
			error = kl_socket_send(s->sock, data + off, len - off, &sent);
			if (error == 0) {
				off += sent;
				continue;
			}

			/* Only a full socket is waited for. */
			if (error != EAGAIN)
				break;
		}

		/* Waits until the socket takes more. */
		error = session_wait(s, s->sock, events, limit);
		if (error != 0)
			break;
	}

	/* A send that cannot finish ends the session. */
	if (off < len) {
		if (error == ECANCELED) {
			session_end(s, RDP_END_CANCELLED, 0U, NULL);
		} else if (error == ETIMEDOUT) {
			session_end(s, RDP_END_TIMEOUT, 0U, NULL);
		} else {
			session_closed(s, 0U);
		}

		/* The protocol stops sending. */
		s->disconnected = 1;
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Performs the TLS handshake and judges the server's certificate, before the
 * protocol sends anything more.
 */
static void
session_on_tls(
	void *user)
{
	struct rdp_app_session *s;
	enum rdp_tls_trust trust;
	enum rdp_end_reason reason;
	char fingerprint[RDP_KNOWN_FINGERPRINT];
	uint8_t *cert_der;
	size_t cert_len;
	unsigned events;
	int ssl_rc;
	int ssl_error;
	int error;

	/* The connection's TLS state. */
	s = (struct rdp_app_session *)user;
	if (s->log != 0) {
		session_log(s, "protocol 0x%" PRIx32, rdp_client_selected_protocol(s->client));
		session_log(s, "stage tls");
	}

	/* A TLS context of the client's own. */
	s->ssl_ctx = rdp_tls_context_new();
	if (s->ssl_ctx == NULL) {
		session_end(s, RDP_END_MEMORY, 0U, NULL);
		s->disconnected = 1;
		return;
	}

	/* The connection's state, with the host's name to check. */
	s->ssl = rdp_tls_new(s->ssl_ctx, s->target.host);
	if (s->ssl == NULL) {
		session_end(s, RDP_END_MEMORY, 0U, NULL);
		s->disconnected = 1;
		return;
	}

	/* TLS reads and writes the session's socket. */
	(void)SSL_set_fd(s->ssl, (int)kl_socket_native(s->sock));

	/* The handshake, within the step's limit. */
	for (;;) {
		ssl_rc = SSL_connect(s->ssl);
		if (ssl_rc == 1)
			break;

		/* A handshake that waits for the socket goes on once it is ready. */
		ssl_error = SSL_get_error(s->ssl, ssl_rc);
		error = EPROTO;
		if (ssl_error == SSL_ERROR_WANT_READ || ssl_error == SSL_ERROR_WANT_WRITE) {
			events = KL_SOCKET_READABLE;
			if (ssl_error == SSL_ERROR_WANT_WRITE)
				events = KL_SOCKET_WRITABLE;

			/* Waits for what the handshake needs. */
			error = session_wait(s, s->sock, events, s->deadline);
		}

		/* Ready again: the handshake goes on. */
		if (error == 0)
			continue;

		/* Anything else ends the session with its own cause. */
		reason = RDP_END_TLS;
		if (error == ECANCELED)
			reason = RDP_END_CANCELLED;

		/* A step past its limit is a timeout. */
		if (error == ETIMEDOUT)
			reason = RDP_END_TIMEOUT;

		/* The first cause is kept. */
		session_end(s, reason, 0U, NULL);
		s->disconnected = 1;
		return;
	}

	/* The certificate: only a verified or remembered one gets the password. */
	if (s->target.verify == RDP_VERIFY_PIN) {
		error = rdp_tls_judge(s->ssl, s->target.pin, &trust, fingerprint, sizeof(fingerprint));
		if (error != 0) {
			session_end(s, RDP_END_TLS, 0U, NULL);
			s->disconnected = 1;
			return;
		}

		/* A certificate neither verified nor remembered gets nothing more. */
		if (trust != RDP_TLS_TRUST_CA && trust != RDP_TLS_TRUST_PIN) {
			(void)SSL_shutdown(s->ssl);
			reason = RDP_END_CERT_UNKNOWN;
			if (trust == RDP_TLS_TRUST_CHANGED)
				reason = RDP_END_CERT_CHANGED;

			/* The window asks the user about the certificate with this fingerprint. */
			session_end(s, reason, 0U, fingerprint);
			s->disconnected = 1;
			return;
		}

		/* Passes the verified server certificate to librdp for CredSSP binding. */
		cert_der = NULL;
		cert_len = 0U;
		error = rdp_tls_peer_certificate(s->ssl, &cert_der, &cert_len);
		if (error != 0) {
			reason = error == ENOMEM ? RDP_END_MEMORY : RDP_END_TLS;
			session_end(s, reason, 0U, NULL);
			s->disconnected = 1;
			return;
		}

		/* librdp keeps its own copy of the certificate. */
		error = rdp_client_set_server_key(s->client, cert_der, cert_len);
		free(cert_der);
		if (error != RDP_OK) {
			session_feed_failed(s, error);
			s->disconnected = 1;
			return;
		}
	}

	/* The protocol goes on over TLS; NLA and logon share this time limit. */
	s->tls_active = 1;
	s->deadline = session_now() + RDP_LOGON_TIMEOUT_MS;
	session_log(s, "stage logon");
	error = rdp_client_tls_established(s->client);
	if (error != RDP_OK) {
		session_feed_failed(s, error);
		s->disconnected = 1;
	}
}

/* Records initial remote desktop dimensions on connect. */
static void
session_on_connected(
	void *user,
	uint32_t width,
	uint32_t height)
{
	struct rdp_app_session *s;
	int valid;

	/* A desktop of an unusable size ends the session. */
	s = (struct rdp_app_session *)user;
	valid = session_size_valid(width, height);
	if (valid == 0) {
		session_end(s, RDP_END_PROTOCOL, 0U, NULL);
		s->disconnected = 1;
		return;
	}

	/* The desktop's size from now on. */
	s->width = width;
	s->height = height;
	kl_mutex_lock(&s->lock);
	s->connected = 1;
	kl_mutex_unlock(&s->lock);
	session_log(s, "stage connected");

	/*
	 * The desktop is here: no step's limit runs any more, except for the
	 * graphics that a connection the user chose still needs.
	 */
	s->deadline = 0;
	if (s->target.verify == RDP_VERIFY_PIN) {
		s->graphics_waiting = 1;
		s->deadline = session_now() + RDP_GRAPHICS_TIMEOUT_MS;
	}
}

/* Takes every picture the decoder has ready, keeping the last one in *last. */
static void
decoder_take_pictures(
	struct media_decoder *decoder,
	struct media_frame **last)
{
	struct media_frame *frame;
	int64_t pts;
	int more;

	/* Frees each picture that a later one replaces. */
	pts = 0;
	for (;;) {
		more = media_decoder_receive(decoder, &pts);
		if (more <= 0)
			break;

		/* The picture takes the place of the one before it. */
		frame = media_decoder_picture(decoder);
		if (frame != NULL) {
			if (*last != NULL)
				media_frame_free(last);

			/* Keeps this one as the last. */
			*last = frame;
		}
	}
}

/*
 * Hands one H.264 picture to the decoder and returns the picture it gives,
 * or NULL when it gives none.
 */
static struct media_frame *
decoder_last_picture(
	struct media_decoder *decoder,
	const uint8_t *data,
	size_t len)
{
	/* One access unit delimiter NAL unit after its start code. */
	static const uint8_t aud_nal[6] = {
		0x00U, 0x00U, 0x00U, 0x01U, 0x09U, 0xf0U
	};
	struct media_packet pkt;
	struct media_packet aud_pkt;
	struct media_frame *last;
	int error;

	/* A picture that the decoder refuses is not the end of the session. */
	memset(&pkt, 0, sizeof(pkt));
	pkt.data = data;
	pkt.size = len;
	pkt.keyframe = 1;
	(void)media_decoder_send(decoder, &pkt);
	last = NULL;
	decoder_take_pictures(decoder, &last);
	if (last != NULL)
		return last;

	/* An access unit delimiter makes a decoder that waits for the next unit give its picture. */
	memset(&aud_pkt, 0, sizeof(aud_pkt));
	aud_pkt.data = aud_nal;
	aud_pkt.size = sizeof(aud_nal);
	aud_pkt.keyframe = 0;
	error = media_decoder_send(decoder, &aud_pkt);
	if (error == 0)
		decoder_take_pictures(decoder, &last);

	/* Succeeded: the picture, or NULL. */
	return last;
}

/* Grows the thread's picture buffer to hold need pixels. */
static int
session_grow_scratch(
	struct rdp_app_session *s,
	size_t need)
{
	uint32_t *grown;

	/* The buffer is kept between pictures and only grows. */
	if (need <= s->scratch_cap)
		return 0;

	/* A size that does not fit in memory is refused. */
	if (need > SIZE_MAX / sizeof(*s->scratch))
		return ENOMEM;

	/* The old buffer stays when there is no memory. */
	grown = (uint32_t *)realloc(s->scratch, need * sizeof(*s->scratch));
	if (grown == NULL)
		return ENOMEM;

	/* The grown buffer is the session's. */
	s->scratch = grown;
	s->scratch_cap = need;

	/* Succeeded: the buffer holds need pixels. */
	return 0;
}

/*
 * Copies a whole picture, whose rows are stride pixels apart, into the frame
 * that the window draws, and tells the window.
 */
static int
session_store_frame(
	struct rdp_app_session *s,
	const uint32_t *pixels,
	size_t stride,
	uint32_t width,
	uint32_t height)
{
	uint32_t *grown;
	size_t need;
	uint32_t y;

	/* The frame buffer is shared with the UI thread. */
	need = (size_t)width * (size_t)height;
	kl_mutex_lock(&s->lock);
	if (s->fb == NULL || s->fb_cap < need) {
		grown = (uint32_t *)realloc(s->fb, need * sizeof(*s->fb));
		if (grown != NULL) {
			s->fb = grown;
			s->fb_cap = need;
		}
	}

	/* Without a large enough buffer the frame is not kept. */
	if (s->fb == NULL || s->fb_cap < need) {
		kl_mutex_unlock(&s->lock);
		return ENOMEM;
	}

	/* The rows of the source are not always next to each other. */
	s->fb_w = width;
	s->fb_h = height;
	for (y = 0U; y < height; y++) {
		memcpy(s->fb + (size_t)y * width,
		       pixels + (size_t)y * stride,
		       (size_t)width * sizeof(*s->fb));
	}

	/* The whole picture is new to the window. */
	s->damage_whole = 1;
	kl_mutex_unlock(&s->lock);
	(void)kl_app_post(s->app, RDP_APP_POST_FRAME, s);

	/* Succeeded: the window has the new frame. */
	return 0;
}

/*
 * Copies the changed rectangle of a picture of the frame's size into the
 * frame that the window draws, adds it to what the window has not taken, and
 * tells the window.
 */
static void
session_store_damage(
	struct rdp_app_session *s,
	const uint32_t *pixels,
	size_t stride,
	uint32_t left,
	uint32_t top,
	uint32_t right,
	uint32_t bottom)
{
	size_t length;
	uint32_t y;

	/* The rectangle never reaches outside the frame. */
	if (right > s->fb_w)
		right = s->fb_w;

	/* Nor below it. */
	if (bottom > s->fb_h)
		bottom = s->fb_h;

	/* Nothing of the rectangle is inside the frame. */
	if (left >= right || top >= bottom)
		return;

	/* Only the rectangle's rows change in the frame shared with the UI thread. */
	length = (size_t)(right - left) * sizeof(*s->fb);
	kl_mutex_lock(&s->lock);
	for (y = top; y < bottom; y++) {
		memcpy(s->fb + (size_t)y * s->fb_w + left,
		       pixels + (size_t)y * stride + left,
		       length);
	}

	/* What the window has not taken yet grows to hold this rectangle too. */
	if (s->damage_any == 0) {
		s->damage_left = left;
		s->damage_top = top;
		s->damage_right = right;
		s->damage_bottom = bottom;
		s->damage_any = 1;
	} else {
		if (left < s->damage_left)
			s->damage_left = left;

		/* The top edge moves up. */
		if (top < s->damage_top)
			s->damage_top = top;

		/* The right edge moves out. */
		if (right > s->damage_right)
			s->damage_right = right;

		/* The bottom edge moves down. */
		if (bottom > s->damage_bottom)
			s->damage_bottom = bottom;
	}

	kl_mutex_unlock(&s->lock);
	(void)kl_app_post(s->app, RDP_APP_POST_FRAME, s);
}

/* Decodes an incoming H.264 AVC frame via libmedia and notifies UI. */
static void
session_on_avc_frame(
	void *user,
	uint32_t frame_id,
	uint16_t codec_id,
	const struct rdp_avc_stream *avc)
{
	struct rdp_app_session *s;
	struct media_frame *last;
	uint32_t width;
	uint32_t height;
	size_t need;
	int valid;
	int error;

	UNUSED_PARAMETER(codec_id);
	s = (struct rdp_app_session *)user;
	if (s->decoder == NULL || avc->luma.data == NULL ||
	    avc->luma.data_len == 0U)
		return;

	/* The picture is scaled to the desktop's size; a failure keeps the earlier frame. */
	last = decoder_last_picture(s->decoder, avc->luma.data, avc->luma.data_len);
	if (last != NULL) {
		width = s->width;
		height = s->height;
		error = EINVAL;
		valid = session_size_valid(width, height);
		if (valid != 0) {
			need = (size_t)width * (size_t)height;
			error = session_grow_scratch(s, need);
		}

		/* Scales the picture to the desktop's size. */
		if (error == 0) {
			error = media_frame_scale(last, &s->scaler, s->scratch,
						  (size_t)width * sizeof(*s->scratch),
						  (int)width, (int)height);
		}

		/* Shows the scaled picture; a store that fails keeps the earlier one. */
		if (error == 0)
			(void)session_store_frame(s, s->scratch, width, width, height);

		/* The picture is the decoder's no more. */
		media_frame_free(&last);
	}

	/* The server is told the frame was taken, shown or not. */
	(void)rdp_client_send_frame_ack(s->client, frame_id, 0U);
}

/*
 * Decodes one surface's H.264 picture into the pixels of the surface, from the
 * top left without scaling.  A picture that does not come leaves them as they are.
 */
static int
session_on_gfx_avc(
	void *user,
	uint16_t surface_id,
	const uint8_t *data,
	size_t len,
	uint32_t *pixels,
	size_t stride,
	uint32_t width,
	uint32_t height)
{
	struct rdp_app_session *s;
	struct surface_decoder *slot;
	struct media_frame *frame;
	int picture_width;
	int picture_height;
	uint32_t copy_width;
	uint32_t copy_height;
	uint32_t y;
	int error;

	/* A message without a stream has no picture, and opens no decoder. */
	s = (struct rdp_app_session *)user;
	if (data == NULL || len == 0U)
		return RDP_OK;

	/* The surface's decoder, opened at its first picture. */
	slot = session_surface_decoder(s, surface_id, width, height);
	if (slot == NULL) {
		session_end(s, RDP_END_DECODER, 0U, NULL);
		return RDP_ERR_IO;
	}

	/* A picture of an unusable size is skipped like one that does not come. */
	frame = decoder_last_picture(slot->decoder, data, len);
	if (frame == NULL)
		return RDP_OK;

	/* A picture of an unusable size is skipped. */
	media_frame_size(frame, &picture_width, &picture_height);
	if (picture_width < 1 || picture_width > (int)RDP_MAX_DIMENSION ||
	    picture_height < 1 || picture_height > (int)RDP_MAX_DIMENSION) {
		media_frame_free(&frame);
		return RDP_OK;
	}

	/* The picture is made into pixels at its own size. */
	error = session_grow_scratch(s, (size_t)picture_width * (size_t)picture_height);
	if (error != 0) {
		media_frame_free(&frame);
		session_end(s, RDP_END_MEMORY, 0U, NULL);
		return RDP_ERR_NOMEM;
	}

	/* Converted at its own size. */
	error = media_frame_scale(frame, &slot->scaler, s->scratch,
				  (size_t)picture_width * sizeof(*s->scratch),
				  picture_width, picture_height);
	media_frame_free(&frame);
	if (error != 0)
		return RDP_OK;

	/* A decoder rounds a size up to a multiple of 16: only the surface's part is copied. */
	copy_width = (uint32_t)picture_width;
	if (copy_width > width)
		copy_width = width;

	/* The rows of the surface's part. */
	copy_height = (uint32_t)picture_height;
	if (copy_height > height)
		copy_height = height;

	/* Row by row, at the top left of the surface. */
	for (y = 0U; y < copy_height; y++) {
		memcpy(pixels + (size_t)y * stride,
		       s->scratch + (size_t)y * (size_t)picture_width,
		       (size_t)copy_width * sizeof(*pixels));
	}

	/* Succeeded: the surface has the picture. */
	return RDP_OK;
}

/* Closes the decoder of a surface that has gone. */
static void
session_on_gfx_avc_release(
	void *user,
	uint16_t surface_id)
{
	struct rdp_app_session *s;
	struct surface_decoder *slot;
	unsigned i;

	/* The decoders of the surface that has gone are closed. */
	s = (struct rdp_app_session *)user;
	for (i = 0U; i < RDP_SURFACE_DECODERS; i++) {
		slot = &s->surfaces[i];
		if (slot->decoder != NULL && slot->surface_id == surface_id)
			session_close_surface(slot);
	}
}

/* Shows what changed of the screen at the end of a frame; the protocol acknowledges it. */
static int
session_on_gfx_frame(
	void *user,
	uint32_t frame_id,
	const uint32_t *pixels,
	size_t stride,
	uint32_t width,
	uint32_t height)
{
	struct rdp_app_session *s;
	uint32_t left;
	uint32_t top;
	uint32_t right;
	uint32_t bottom;
	int changed;
	int error;

	/* The first picture, or one of another size, is taken whole (only this thread changes the frame). */
	UNUSED_PARAMETER(frame_id);
	s = (struct rdp_app_session *)user;
	if (s->fb == NULL || s->fb_w != width || s->fb_h != height) {
		/* An old picture is never kept on screen: without memory the session ends. */
		error = session_store_frame(s, pixels, stride, width, height);
		if (error != 0) {
			session_end(s, RDP_END_MEMORY, 0U, NULL);
			return RDP_ERR_NOMEM;
		}

		/* Succeeded: the window has all of the new frame. */
		return RDP_OK;
	}

	/* A frame that changed nothing leaves the window as it is. */
	changed = rdp_client_frame_damage(s->client, &left, &top, &right, &bottom);
	if (!changed)
		return RDP_OK;

	/* Succeeded: the window has what changed. */
	session_store_damage(s, pixels, stride, left, top, right, bottom);
	return RDP_OK;
}

/*
 * Returns the decoder of the surface, opening one in a free entry, or in the
 * entry used longest ago after closing its decoder; NULL when none can open.
 */
static struct surface_decoder *
session_surface_decoder(
	struct rdp_app_session *s,
	uint16_t surface_id,
	uint32_t width,
	uint32_t height)
{
	struct surface_decoder *slot;
	struct surface_decoder *oldest;
	struct media_track track;
	unsigned i;
	int error;

	/* The surface's own decoder, when it has one. */
	for (i = 0U; i < RDP_SURFACE_DECODERS; i++) {
		slot = &s->surfaces[i];
		if (slot->decoder != NULL && slot->surface_id == surface_id) {
			s->surface_uses++;
			slot->used = s->surface_uses;
			return slot;
		}
	}

	/* A free entry, or else the one used longest ago. */
	slot = NULL;
	oldest = &s->surfaces[0];
	for (i = 0U; i < RDP_SURFACE_DECODERS; i++) {
		if (s->surfaces[i].decoder == NULL) {
			slot = &s->surfaces[i];
			break;
		}

		/* The entry used longest ago so far. */
		if (s->surfaces[i].used < oldest->used)
			oldest = &s->surfaces[i];
	}

	/* Full: the oldest entry gives way. */
	if (slot == NULL) {
		session_close_surface(oldest);
		slot = oldest;
	}

	/*
	 * A stream that names no colours is BT.709 full range (MS-RDPEGFX
	 * 3.3.8.3.1); one that names them is read as it says.
	 */
	memset(&track, 0, sizeof(track));
	track.kind = MEDIA_TRACK_VIDEO;
	track.codec = MEDIA_CODEC_H264;
	track.width = width;
	track.height = height;
	track.colour_present = 1;
	track.colour_matrix = MEDIA_COLOUR_709;
	track.full_range = 1;
	error = media_decoder_open(&track, &slot->decoder);
	if (error != 0) {
		slot->decoder = NULL;
		return NULL;
	}

	/* Succeeded: the entry is the surface's. */
	slot->surface_id = surface_id;
	s->surface_uses++;
	slot->used = s->surface_uses;
	return slot;
}

/* Closes an entry's decoder and scaler and frees the entry. */
static void
session_close_surface(
	struct surface_decoder *slot)
{
	if (slot->scaler != NULL) {
		media_scaler_free(slot->scaler);
		slot->scaler = NULL;
	}

	/* Then the decoder. */
	if (slot->decoder != NULL) {
		media_decoder_close(slot->decoder);
		slot->decoder = NULL;
	}
}

/* Keeps the desktop's new size when the server has resized it. */
static void
session_on_resize(
	void *user,
	uint32_t width,
	uint32_t height)
{
	struct rdp_app_session *s;
	int valid;

	/* A size the client cannot draw ends the session. */
	s = (struct rdp_app_session *)user;
	valid = session_size_valid(width, height);
	if (valid == 0) {
		session_end(s, RDP_END_PROTOCOL, 0U, NULL);
		s->disconnected = 1;
		return;
	}

	/* The pictures from now on are of this size. */
	s->width = width;
	s->height = height;
}

/* The server ends the session: names the cause and stops. */
static void
session_on_disconnect(
	void *user,
	uint32_t error_info)
{
	struct rdp_app_session *s;

	/* Names the cause from the server's number. */
	s = (struct rdp_app_session *)user;
	session_closed(s, error_info);
	s->disconnected = 1;
}

/* The server's clipboard changed: its text is asked for at once. */
static void
session_on_clip_offer(
	void *user,
	int has_text)
{
	struct rdp_app_session *s;

	/* This side's text is asked for only when there is one. */
	s = (struct rdp_app_session *)user;
	if (has_text == 0)
		return;

	/* A send that fails ends the session by itself. */
	(void)rdp_client_clip_request(s->client);
}

/* The server's text arrived: it waits for the window, which is told. */
static void
session_on_clip_text(
	void *user,
	const char *text,
	size_t len)
{
	struct rdp_app_session *s;
	char *copy;
	char *old;
	size_t old_len;

	/* A refused request leaves this side as it was. */
	s = (struct rdp_app_session *)user;
	if (text == NULL)
		return;

	/* A text that cannot be kept is dropped. */
	copy = session_clip_copy(text, len);
	if (copy == NULL)
		return;

	/* A text the window did not take gives way to the newer one. */
	kl_mutex_lock(&s->lock);
	old = s->clip_in;
	old_len = s->clip_in_len;
	s->clip_in = copy;
	s->clip_in_len = len;
	kl_mutex_unlock(&s->lock);
	session_clip_wipe(old, old_len);
	(void)kl_app_post(s->app, RDP_APP_POST_CLIP, s);
}

/* The server pastes this side's text: the window is asked for it. */
static void
session_on_clip_request(
	void *user)
{
	struct rdp_app_session *s;

	/* The window reads the wish under the lock and is told. */
	s = (struct rdp_app_session *)user;
	kl_mutex_lock(&s->lock);
	s->clip_wanted = 1;
	kl_mutex_unlock(&s->lock);
	(void)kl_app_post(s->app, RDP_APP_POST_CLIP, s);
}

/* The server's sound starts in this format. */
static void
session_on_audio_format(
	void *user,
	uint32_t rate,
	uint32_t channels)
{
	struct rdp_app_session *s;

	/* The audio takes the format. */
	s = (struct rdp_app_session *)user;
	rdp_audio_format(s->audio, rate, channels);
}

/* A block of the server's sound, stamped with when it came. */
static void
session_on_audio_data(
	void *user,
	const uint8_t *pcm,
	size_t len,
	uint16_t stamp,
	uint8_t block)
{
	struct rdp_app_session *s;
	int64_t now;

	/* The block is played at its time, against this clock. */
	s = (struct rdp_app_session *)user;
	now = session_now();
	rdp_audio_data(s->audio, pcm, len, stamp, block, now);
}

/* The server's sound ends; what is written plays out. */
static void
session_on_audio_close(
	void *user)
{
	struct rdp_app_session *s;

	/* The audio lets its stream finish. */
	s = (struct rdp_app_session *)user;
	rdp_audio_close(s->audio);
}

/* Tells the server a block of its sound was played. */
static void
session_audio_confirm(
	void *user,
	uint16_t stamp,
	uint8_t block)
{
	struct rdp_app_session *s;

	/* A send that fails ends the session by itself. */
	s = (struct rdp_app_session *)user;
	(void)rdp_client_audio_confirm(s->client, stamp, block);
}

/* Drains queued input and resize events to librdp. */
static void
session_drain_inputs(
	struct rdp_app_session *s)
{
	struct rdp_in_event batch[RDP_SESSION_INPUTS];
	unsigned count;
	unsigned i;
	uint32_t rw;
	uint32_t rh;
	int64_t now;
	int do_resize;
	int connected;

	/* Input waits until the desktop is up. */
	connected = rdp_client_is_connected(s->client);
	if (connected == 0)
		return;

	/* Takes the queue and the size wanted under the lock. */
	kl_mutex_lock(&s->lock);
	count = s->input_count;
	if (count > 0U) {
		memcpy(batch, s->inputs, count * sizeof(batch[0]));
		s->input_count = 0U;
	}

	/* The size wanted is taken with the inputs. */
	do_resize = s->wanted_resize;
	rw = s->wanted_w;
	rh = s->wanted_h;
	s->wanted_resize = 0;
	kl_mutex_unlock(&s->lock);

	/* Sends each input in its order; a send that fails ends the session by itself. */
	for (i = 0U; i < count; i++) {
		if (batch[i].kind == RDP_IN_KEY) {
			(void)rdp_client_send_key(s->client, batch[i].code,
						  batch[i].flags);
		} else if (batch[i].kind == RDP_IN_UNICODE) {
			(void)rdp_client_send_unicode(s->client, batch[i].code,
						      batch[i].flags);
		} else if (batch[i].kind == RDP_IN_MOUSE) {
			(void)rdp_client_send_mouse(s->client, batch[i].flags,
						    batch[i].x, batch[i].y);
		}
	}

	/* Each new size restarts the wait, so that a window being dragged asks once. */
	now = session_now();
	if (do_resize != 0) {
		s->resize_w = rw;
		s->resize_h = rh;
		s->resize_due = now + RDP_RESIZE_QUIET_MS;
	}

	/* The size is asked once it has stopped changing. */
	if (s->resize_due != 0 && now >= s->resize_due) {
		s->resize_due = 0;
		(void)rdp_client_request_resize(s->client, s->resize_w, s->resize_h);
	}
}

/* Sends what the window said of the clipboard: whether it holds text, and an answer. */
static void
session_drain_clip(
	struct rdp_app_session *s)
{
	char *out;
	size_t out_len;
	int offer_set;
	int offer_text;
	int out_set;

	/* Takes both under the lock, and sends outside it. */
	kl_mutex_lock(&s->lock);
	offer_set = s->clip_offer_set;
	offer_text = s->clip_offer_text;
	s->clip_offer_set = 0;
	out_set = s->clip_out_set;
	out = s->clip_out;
	out_len = s->clip_out_len;
	s->clip_out_set = 0;
	s->clip_out = NULL;
	s->clip_out_len = 0U;

	/* The answer serves every wish so far, one the window has not taken too. */
	if (out_set != 0)
		s->clip_wanted = 0;

	kl_mutex_unlock(&s->lock);

	/* A send that fails ends the session by itself. */
	if (offer_set != 0)
		(void)rdp_client_clip_offer(s->client, offer_text);

	/* The answer, a text or none. */
	if (out_set != 0)
		(void)rdp_client_clip_send(s->client, out, out_len);

	/* The text sent is erased and freed. */
	session_clip_wipe(out, out_len);
}

/* Copies a text of the clipboard, ending it with a NUL; NULL without memory. */
static char *
session_clip_copy(
	const char *text,
	size_t len)
{
	char *copy;

	/* The copy and its NUL. */
	copy = (char *)malloc(len + 1U);
	if (copy == NULL)
		return NULL;

	/* The caller's bytes, ended by a NUL. */
	memcpy(copy, text, len);
	copy[len] = '\0';

	/* Succeeded: the copy is the caller's. */
	return copy;
}

/* Erases and frees a text of the clipboard; NULL is nothing. */
static void
session_clip_wipe(
	char *text,
	size_t len)
{
	if (text == NULL)
		return;

	/* Erased before it is freed. */
	OPENSSL_cleanse(text, len);
	free(text);
}

/* Appends one input event to the bounded queue and wakes the RDP thread. */
static void
queue_input(
	struct rdp_app_session *s,
	unsigned kind,
	uint16_t code,
	uint16_t flags,
	uint16_t x,
	uint16_t y)
{
	struct rdp_in_event *ev;

	/* An input that finds the queue full is dropped. */
	kl_mutex_lock(&s->lock);
	if (s->input_count < RDP_SESSION_INPUTS) {
		ev = &s->inputs[s->input_count++];
		ev->kind = kind;
		ev->code = code;
		ev->flags = flags;
		ev->x = x;
		ev->y = y;
	}

	kl_mutex_unlock(&s->lock);

	/* The thread sends it without waiting for the server. */
	kl_socket_waker_ring(s->waker);
}

/* Reports whether width and height are within the supported pixel range. */
static int
session_size_valid(
	uint32_t width,
	uint32_t height)
{
	/* Rejects values below the minimum or above the maximum side length. */
	if (width < RDP_MIN_DIMENSION || width > RDP_MAX_DIMENSION)
		return 0;

	/* The height has the same range. */
	if (height < RDP_MIN_DIMENSION || height > RDP_MAX_DIMENSION)
		return 0;

	/* Succeeded: both dimensions are in range. */
	return 1;
}
