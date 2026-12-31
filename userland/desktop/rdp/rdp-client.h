/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Remote Desktop client's session: input mapping, the background
 * protocol and media-decoder thread, and the text clipboard shared with it.
 */

#ifndef ZEDBSD_RDP_CLIENT_H
#define ZEDBSD_RDP_CLIENT_H

#include "userland/desktop/librdp/rdp-known.h"

#include <keiland/keiland.h>

#include <stddef.h>
#include <stdint.h>

/*
 * Application posts from the RDP worker thread.  The data of each is the
 * session that sent it, so a program with several sessions can tell them
 * apart; END is the session's last post.
 */
#define RDP_APP_POST_FRAME	0x72647066U
#define RDP_APP_POST_END	0x72647065U
#define RDP_APP_POST_CLIP	0x72647063U	/* rdp_app_session_clip_take has something */

/* What rdp_app_session_clip_take found. */
#define RDP_APP_CLIP_TEXT	1U	/* *text is the server's text: wipe and free it */
#define RDP_APP_CLIP_WANTED	2U	/* the server asks for this side's text */

/* Why a session ended: the first cause found. */
enum rdp_end_reason {
	RDP_END_NONE,		/* Not ended yet. */
	RDP_END_CANCELLED,	/* The program stopped it. */
	RDP_END_RESOLVE,	/* The host name gave no address. */
	RDP_END_REFUSED,	/* The port is closed. */
	RDP_END_UNREACHABLE,	/* The address could not be reached. */
	RDP_END_TIMEOUT,	/* A step took too long. */
	RDP_END_TLS,		/* The encrypted connection could not be made. */
	RDP_END_CERT_UNKNOWN,	/* A certificate not verified, none remembered. */
	RDP_END_CERT_CHANGED,	/* A certificate other than the remembered one. */
	RDP_END_NEED_NLA,	/* The server asks for Network Level Authentication. */
	RDP_END_NO_TLS,		/* The server does not do TLS. */
	RDP_END_AUTH,		/* The name or password was not accepted. */
	RDP_END_ACCOUNT,	/* The account is expired, locked, disabled, or disallowed. */
	RDP_END_DENIED,		/* The account is not allowed to use Remote Desktop. */
	RDP_END_OLD_SECURITY,	/* The server uses an old, unsafe CredSSP version. */
	RDP_END_NOT_GENUINE,	/* The server public key or negotiation echo did not match. */
	RDP_END_LICENSE,	/* The server requires a Remote Desktop license not provided. */
	RDP_END_GRAPHICS,	/* The server sends its screen in an unsupported form. */
	RDP_END_DECODER,	/* No H.264 decoder could be opened. */
	RDP_END_PROTOCOL,	/* The server sent something not understood. */
	RDP_END_CLOSED,		/* The server ended the session. */
	RDP_END_MEMORY		/* Out of memory. */
};

/* What rdp_app_session_take_frame copied. */
#define RDP_APP_FRAME_NONE	0	/* Nothing new inside the window. */
#define RDP_APP_FRAME_PART	1	/* *part of the pixels is new. */
#define RDP_APP_FRAME_WHOLE	2	/* All of the picture is new: *part is the picture's place. */

/* How the server's certificate is checked before the password is sent. */
#define RDP_VERIFY_NONE		0	/* Not checked: a one-time user made for this connection (Display Sink). */
#define RDP_VERIFY_PIN		1	/* By the authorities, or by the fingerprint in pin. */

/*
 * How a session ended: the reason, the server's error info number when it sent
 * one, and the certificate's fingerprint for CERT_UNKNOWN and CERT_CHANGED.
 */
struct rdp_app_end {
	enum rdp_end_reason reason;
	uint32_t error_info;
	int credentials_sent;
	char fingerprint[RDP_KNOWN_FINGERPRINT];
};

/*
 * A connection's target and initial geometry.
 */
struct rdp_app_target {
	char host[256];
	uint16_t port;
	char user[128];
	char domain[128];
	char password[128];
	uint32_t width;
	uint32_t height;
	int verify;				/* RDP_VERIFY_NONE or RDP_VERIFY_PIN. */
	char pin[RDP_KNOWN_FINGERPRINT];	/* The fingerprint remembered for the server, or "". */
};

struct rdp_app_session;

/* One key event to send in place of a key the desktop keeps for itself. */
struct rdp_key_step {
	uint16_t scancode;
	uint16_t flags;
};

/* How many key events one replaced key sends at most. */
#define RDP_KEY_STEPS_MAX	5U

int rdp_evdev_to_scancode(uint32_t evdev_code, uint16_t *scancode,
			  uint16_t *flags);

/* Gives what is sent for a key pressed with ctrl, alt (the left one) and shift held; 0 when the key goes as it is. */
unsigned rdp_key_substitute(uint32_t evdev_code, int ctrl, int alt, int shift,
			    struct rdp_key_step steps[RDP_KEY_STEPS_MAX]);

int rdp_app_session_start(struct kl_app *app, struct kl_window *window,
			  const struct rdp_app_target *target,
			  struct rdp_app_session **out);
void rdp_app_session_stop(struct rdp_app_session *session);
void rdp_app_session_cancel(struct rdp_app_session *session);
int rdp_app_session_end(struct rdp_app_session *session, struct rdp_app_end *end);
int rdp_app_session_connected(struct rdp_app_session *session);
void rdp_app_session_send_key(struct rdp_app_session *session,
			      uint16_t scancode, uint16_t flags);
void rdp_app_session_send_unicode(struct rdp_app_session *session,
				  uint16_t codepoint, uint16_t flags);
void rdp_app_session_send_mouse(struct rdp_app_session *session,
				uint16_t flags, uint16_t x, uint16_t y);
void rdp_app_session_request_resize(struct rdp_app_session *session,
				    uint32_t width, uint32_t height);
int rdp_app_session_copy_frame(struct rdp_app_session *session,
			       uint32_t *pixels, uint32_t width,
			       uint32_t height);
/* Copies what changed since the last take (all of the picture when whole is not 0); returns RDP_APP_FRAME_*. */
int rdp_app_session_take_frame(struct rdp_app_session *session,
			       uint32_t *pixels, uint32_t width,
			       uint32_t height, int whole,
			       struct kl_rect *part);
int rdp_app_session_frame_size(struct rdp_app_session *session,
			       uint32_t *width, uint32_t *height);

/*
 * The text clipboard of a connection the user chose.  The window tells the
 * session whether this side holds text; after RDP_APP_POST_CLIP it takes the
 * server's text or its wish for this side's text, which it answers with give
 * (NULL: there is none).  Texts are UTF-8 with \n line ends.
 */
void rdp_app_session_clip_offer(struct rdp_app_session *session, int has_text);
unsigned rdp_app_session_clip_take(struct rdp_app_session *session, char **text, size_t *len);
void rdp_app_session_clip_give(struct rdp_app_session *session, const char *text, size_t len);

#endif
