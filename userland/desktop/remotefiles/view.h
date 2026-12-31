/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the window of Remote Files shows: the list of servers on one panel
 * and the details, or the form, on the other.  A narrow window shows one
 * panel at a time.  The view only says what the user chose; the window
 * carries it out (act.h).
 */

#ifndef REMOTEFILES_VIEW_H
#define REMOTEFILES_VIEW_H

#include <keiland/keiland.h>

#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/remotefiles/client.h"

struct pn_panes;
struct rf_ask;
struct rf_form;

/* What one frame is drawn with. */
struct rf_draw {
	struct kl_ui *ui;
	const struct kl_style *style;
	uint64_t now_us;
	struct rf_ask *card;	/* the question to draw where its place is, or NULL for none */
	int again;		/* out: draw once more, something moved or the frame is behind */
};

/* What the user chose in a frame. */
enum rf_view_action {
	RF_VIEW_NOTHING,
	RF_VIEW_CONNECT,		/* id */
	RF_VIEW_CONNECT_GUEST,		/* id */
	RF_VIEW_GIVE_UP,		/* id: a connection that is being made */
	RF_VIEW_DISCONNECT,		/* id; asks when files are open */
	RF_VIEW_REMOVE,			/* id; asks first */
	RF_VIEW_OPEN,			/* id: its folder in Files */
	RF_VIEW_SWITCHES,		/* entry: its two switches changed */
	RF_VIEW_TRY_START,
	RF_VIEW_FORM_SAVE,		/* entry */
	RF_VIEW_FORM_CONNECT,		/* entry; the password is taken with rf_form_take_password */
	RF_VIEW_FORM_STOP,		/* what the form's Connect began */
	RF_VIEW_ANSWER,			/* question; the secret is in the card until rf_ask_wipe */
	RF_VIEW_REFUSE			/* question */
};

/* The choice of a frame, with what it is about. */
struct rf_view_wish {
	enum rf_view_action action;
	char id[RF_SERVER_ID_SIZE];
	uint32_t question;
	struct rf_registration entry;
};

/* A question over the window; the answer reaches act.c as the same action again with sure set. */
enum rf_view_asking {
	RF_VIEW_ASKS_NOTHING,
	RF_VIEW_ASKS_REMOVE,
	RF_VIEW_ASKS_BUSY
};

struct rf_view;

int rf_view_open(struct rf_view **view);			/* 0 or an errno */
void rf_view_close(struct rf_view *view);			/* wipes the secrets */
void rf_view_draw(struct rf_view *view, struct rf_draw *draw, struct rf_client *client, int width, int height, struct rf_view_wish *wish);	/* its own kl_ui frame */
int rf_view_key(struct rf_view *view, struct rf_client *client, const struct kl_event *event, struct rf_view_wish *wish);	/* a key no widget took */
struct pn_panes *rf_view_panes(struct rf_view *view);
size_t rf_view_panels(struct rf_view *view, int width, int height, struct kl_glass_panel *panels, size_t capacity);
void rf_view_show(struct rf_view *view, const char *id);	/* a registration; asks first when the form has changes */
void rf_view_show_new(struct rf_view *view);
void rf_view_show_waiting(struct rf_view *view, struct rf_client *client);	/* the one with a question or a failure, unless the form is open */
int rf_view_leave(struct rf_view *view);			/* 1: the window may close; 0: it asks first, and rf_view_left says when it may */
int rf_view_left(const struct rf_view *view);
void rf_view_say(struct rf_view *view, const char *id, const char *text);	/* one line of trouble in the detail of id, until the next wish about it */
void rf_view_ask(struct rf_view *view, enum rf_view_asking asking, const char *id, const char *name, uint32_t count);
int rf_view_agreed(struct rf_view *view, enum rf_view_asking *asked, char id[RF_SERVER_ID_SIZE]);	/* 1, once, after the user agreed */
void rf_view_answered(struct rf_view *view, uint32_t number);	/* this question is not shown any more */
struct rf_form *rf_view_form(struct rf_view *view);
struct rf_ask *rf_view_card(struct rf_view *view);	/* NULL until ask.c is there */

#endif
