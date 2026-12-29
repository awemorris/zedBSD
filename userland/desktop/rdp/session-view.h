/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cards a connection window shows before and after the server's picture:
 * connecting, signing in, a new or changed certificate, and why the session
 * ended.  The view draws into a canvas and says what the user chose; it knows
 * no window and no thread, so a host test draws it into pictures.
 */

#ifndef RDP_SESSION_VIEW_H
#define RDP_SESSION_VIEW_H

#include "rdp-client.h"

#include "apps/terminal/common/rdp-hosts.h"

#include <keiland/keiland.h>

#include <stdint.h>

/* How long a card that just came up takes no input. */
#define SESSION_VIEW_GUARD_US	500000U

/* The longest password and user name the fields take. */
#define SESSION_VIEW_TEXT_MAX	127U

/* Which card is shown. */
enum session_card {
	SESSION_CARD_CONNECTING,
	SESSION_CARD_SIGN_IN,
	SESSION_CARD_CERT_NEW,
	SESSION_CARD_CERT_CHANGED,
	SESSION_CARD_ENDED
};

/* What the user chose: nothing, close the window, connect again, or remember the certificate and connect. */
enum session_action {
	SESSION_ACTION_NONE,
	SESSION_ACTION_CLOSE,
	SESSION_ACTION_RETRY,
	SESSION_ACTION_TRUST
};

/*
 * A card and what it shows.  The window fills the fields below the card's
 * kind before session_view_show; panel is where the card was last drawn.
 */
struct session_view {
	enum session_card card;
	uint64_t shown_us;			/* When the card came up: input in the first 500 ms is not taken. */
	const struct rdp_host_entry *target;
	struct rdp_app_end end;			/* The reason, for ENDED and the certificate cards. */
	char known[RDP_KNOWN_FINGERPRINT];	/* The remembered fingerprint, for CERT_CHANGED. */
	int refused;				/* SIGN_IN after a wrong name or password. */
	int connected;				/* ENDED after the server's picture had come. */
	int store_error;			/* ENDED as the remembered certificates could not be read or written: the errno value, or 0. */
	struct kl_field user;			/* Shown when the target has no user. */
	struct kl_field password;
	struct kl_rect panel;
};

/* Shows a card: notes when, and gives the keyboard to its default button (the sign-in card: to its first empty field). */
void session_view_show(struct session_view *view, struct kl_ui *ui, enum session_card card, uint64_t now_us);

/* Draws one frame of the card (its own kl_ui frame) and returns what the user chose in it. */
enum session_action session_view_draw(struct session_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height, uint64_t now_us);

/* What a key chooses by itself: Esc closes and Enter takes the default button (on the sign-in card the field takes it). */
enum session_action session_view_key(const struct session_view *view, uint32_t key, int repeated, uint64_t now_us);

/* Whether a key must not reach the widgets: the card just came up, a held button key repeats, or the view takes it. */
int session_view_holds(const struct session_view *view, uint32_t key, int repeated, uint64_t now_us);

/* Erases the password's field. */
void session_view_wipe(struct session_view *view);

#endif
