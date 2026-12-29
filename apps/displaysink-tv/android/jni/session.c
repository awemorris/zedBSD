/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The session with a PC: the RDP tab that mikuterm's RDP client shares with
 * this app (rdp-tab.c, rdp-thread.c) seen from the state machine.
 *
 * A session is one rdp_tab.  Its worker thread connects, decodes and publishes
 * the PC's picture into the tab and posts to the application when something
 * is new; M draws the picture, gives the tab the user's input, and closes the
 * tab when the session ends.  The tab is driven through the connection
 * operations it already has for mikuterm's tabs, so nothing here knows how the
 * picture is made.
 */

#include "apps/displaysink-tv/android/jni/displaysink.h"

#include "apps/terminal/common/rdp-decoder.h"
#include "apps/terminal/common/rdp-thread.h"

#include "userland/desktop/terminal/connection.h"
#include "userland/desktop/terminal/terminal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* How long the worker may take to connect over TCP and TLS, in seconds (mikuterm's default). */
#define SESSION_CONNECT_SECONDS	15U

static struct terminal_connection *session_connection(struct ds *ds);
static void session_event(struct ds *ds, struct terminal_picture_event *picture);

/*
 * Starts a session with a PC: makes the tab and starts the worker that connects
 * with the credentials of the offer.  Returns 0, or an error (the tab is gone
 * again).
 */
int
session_start(
	struct ds *ds,
	const struct rdp_host_entry *target)
{
	struct rdp_tab *tab;
	struct terminal_connection *connection;
	uint32_t width;
	uint32_t height;
	int error;

	/* The tab, which counts its posts by a number of its own so that those of an older tab are known and dropped. */
	tab = NULL;
	ds->post_id++;
	error = rdp_tab_create(target->host_name, target->width, target->height, 1, ds->app, ds->post_id, &tab);
	if (error != 0)
		return error;

	/* The tab is a display for the PC: its picture is shown on a black ground and not asked for in a terminal's way. */
	rdp_tab_set_target_mode(tab, 1);

	/* The worker thread, which takes its own copy of the credentials. */
	error = rdp_thread_start(tab, target, &rdp_mediacodec_decoder_ops,
				 SESSION_CONNECT_SECONDS,
				 RDP_THREAD_VERIFY_NONE, NULL);
	if (error != 0) {
		/* The worker never started, so the tab has only this reference. */
		rdp_tab_release(tab);
		return error;
	}
	ds->tab = tab;
	ds->select_down = 0;

	/* The window's size is asked of the PC, which draws for that size once connected. */
	kl_window_size(ds->window, &width, &height);
	if (width != 0U && height != 0U) {
		connection = &tab->connection;
		(void)connection->ops->resize(connection, 0U, 0U, width, height);
	}

	/* Succeeded: the session is starting. */
	return 0;
}

/*
 * Tells what the session's news was, when an event is its own post: the
 * TERMINAL_READY_OUTPUT bit for a new picture or status and
 * TERMINAL_READY_EXIT for an end; 0 for any other event or an older tab's.
 */
unsigned
session_post(
	struct ds *ds,
	const struct kl_app_event *event)
{
	struct terminal_connection *connection;
	unsigned ready;

	/* An event of the current session's tab. */
	connection = session_connection(ds);
	if (connection == NULL)
		return 0U;
	if (event->kind != KL_APP_POST || event->code != RDP_TAB_POST)
		return 0U;

	/* The tab says what is new, and whether the post was its own. */
	ready = connection->ops->event(connection, event);

	/* The news. */
	return ready;
}

/* Reports whether the tab has received a picture yet (1) or not (0). */
int
session_has_frame(
	struct ds *ds)
{
	int has_frame;

	/* A tab to ask. */
	if (ds->tab == NULL)
		return 0;

	/* The worker writes this under the tab's lock. */
	kl_mutex_lock(&ds->tab->lock);

	has_frame = ds->tab->has_frame;

	kl_mutex_unlock(&ds->tab->lock);

	/* Whether a picture has come. */
	return has_frame != 0;
}

/*
 * Copies the tab's status text (why a session failed or ended) into buffer and
 * returns it; NULL when there is no tab or the text is empty.
 */
const char *
session_status(
	struct ds *ds,
	char *buffer,
	size_t size)
{
	/* A tab to ask. */
	if (ds->tab == NULL)
		return NULL;

	/* The worker writes the text under the tab's lock. */
	kl_mutex_lock(&ds->tab->lock);

	snprintf(buffer, size, "%s", ds->tab->status_text);

	kl_mutex_unlock(&ds->tab->lock);

	/* An empty text says nothing. */
	if (buffer[0] == '\0')
		return NULL;

	/* The reason. */
	return buffer;
}

/*
 * Draws the PC's picture, scaled to the window on a black ground, and over it the
 * notice when there is one.
 */
void
session_draw(
	struct ds *ds)
{
	struct terminal_connection *connection;
	struct terminal_view_state state;

	/* A session to draw and a picture to draw in. */
	connection = session_connection(ds);
	if (connection == NULL || ds->pixels == NULL)
		return;

	/* The tab draws the whole window's picture itself. */
	memset(&state, 0, sizeof(state));
	state.scale = kl_window_scale(ds->window);
	(void)connection->ops->view->draw(connection, &state, ds->pixels, ds->width, ds->height);

	/* The notice over it. */
	if (ds->band_text[0] != '\0')
		screen_overlay(ds, ds->band_text);
}

/*
 * Gives the session an input of the window: a key, the pointer, the wheel or a
 * finger.  The pointer's place is kept, because a button and the wheel are
 * reported without one and the tab wants it.
 */
void
session_input(
	struct ds *ds,
	const struct kl_window_event *input)
{
	struct terminal_picture_event picture;

	/* What the window's input is to the tab. */
	memset(&picture, 0, sizeof(picture));
	picture.code = input->code;
	picture.pressed = input->pressed;
	picture.id = input->id;
	picture.x = ds->pointer_x;
	picture.y = ds->pointer_y;
	if (input->kind == KL_WINDOW_KEY) {
		picture.kind = TERMINAL_PICTURE_KEY;
	} else if (input->kind == KL_WINDOW_MOTION) {
		picture.kind = TERMINAL_PICTURE_MOTION;
		ds->pointer_x = (int32_t)input->x;
		ds->pointer_y = (int32_t)input->y;
		picture.x = ds->pointer_x;
		picture.y = ds->pointer_y;
	} else if (input->kind == KL_WINDOW_BUTTON) {
		picture.kind = TERMINAL_PICTURE_BUTTON;
	} else if (input->kind == KL_WINDOW_AXIS) {
		picture.kind = TERMINAL_PICTURE_AXIS;
		picture.dx = input->dx;
		picture.dy = input->dy;
	} else if (input->kind == KL_WINDOW_TOUCH_DOWN) {
		picture.kind = TERMINAL_PICTURE_TOUCH_DOWN;
		picture.x = (int32_t)input->x;
		picture.y = (int32_t)input->y;
	} else if (input->kind == KL_WINDOW_TOUCH_MOTION) {
		picture.kind = TERMINAL_PICTURE_TOUCH_MOVE;
		picture.x = (int32_t)input->x;
		picture.y = (int32_t)input->y;
	} else if (input->kind == KL_WINDOW_TOUCH_UP) {
		picture.kind = TERMINAL_PICTURE_TOUCH_UP;
		picture.x = (int32_t)input->x;
		picture.y = (int32_t)input->y;
	} else if (input->kind == KL_WINDOW_TOUCH_CANCEL) {
		picture.kind = TERMINAL_PICTURE_TOUCH_CANCEL;
		picture.x = (int32_t)input->x;
		picture.y = (int32_t)input->y;
	} else {
		/* Text, the keyboard's focus and the rest are not sent: the keyboard is off. */
		return;
	}

	/* The tab queues it for the worker. */
	session_event(ds, &picture);
}

/* Tells the PC the window's new size, so that its picture is made for it. */
void
session_resize(
	struct ds *ds,
	unsigned width,
	unsigned height)
{
	struct terminal_connection *connection;

	/* A session to tell. */
	connection = session_connection(ds);
	if (connection == NULL)
		return;

	/* The tab asks the PC for the size when it differs from the picture's. */
	(void)connection->ops->resize(connection, 0U, 0U, width, height);
}

/* Presses or releases a key (an evdev code) on the PC. */
void
session_key(
	struct ds *ds,
	uint32_t code,
	int pressed)
{
	struct terminal_picture_event picture;

	/* A key event with nothing else in it. */
	memset(&picture, 0, sizeof(picture));
	picture.kind = TERMINAL_PICTURE_KEY;
	picture.code = code;
	picture.pressed = pressed;

	/* The tab queues it for the worker. */
	session_event(ds, &picture);
}

/*
 * Ends the session: the tab is told to close (it hangs up and lets go of the
 * reference this side holds; the worker lets go of its own).  Does nothing
 * when there is none.
 */
void
session_stop(
	struct ds *ds)
{
	struct terminal_connection *connection;

	/* A key held when the session ended is not held any more. */
	ds->select_down = 0;

	/* A session to end. */
	connection = session_connection(ds);
	if (connection == NULL)
		return;

	/* Hangs up; the tab may be freed from here on by the last holder. */
	connection->ops->close(connection);
	ds->tab = NULL;
}

/* Reports the tab's connection, NULL when there is no session. */
static struct terminal_connection *
session_connection(
	struct ds *ds)
{
	/* No session, no connection. */
	if (ds->tab == NULL)
		return NULL;

	/* The tab begins with its connection. */
	return &ds->tab->connection;
}

/* Hands a picture event to the tab's view. */
static void
session_event(
	struct ds *ds,
	struct terminal_picture_event *picture)
{
	struct terminal_connection *connection;

	/* A session to give it to. */
	connection = session_connection(ds);
	if (connection == NULL)
		return;

	/* The tab turns it into the PC's input. */
	connection->ops->view->input(connection, picture);
}
