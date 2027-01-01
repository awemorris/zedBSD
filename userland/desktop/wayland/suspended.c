/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The suspended state of xdg-shell (version 6): a window that is out of sight
 * is told that it may rest from drawing.
 *
 * Whether a window is seen is decided here alone, once a pass: App Home wholly
 * open, a minimized window or one on another desktop or behind the docked
 * application, the login or lock screen, a dark screen and a window under a
 * fullscreen one put a window out of sight.  A window recorded, a window
 * animated, the overviews of small pictures and a GPU that is lost keep it
 * seen.  The order is in suspended-rules.c.  A window out of sight for
 * KWL_SUSPENDED_MS is told with one configure, and told again with one as
 * soon as it is about to be seen.  A client bound below version 6 is told
 * nothing.
 *
 * A window out of sight, with its popups and sub-surfaces, has its frame
 * callbacks answered once every KWL_SUSPENDED_ANSWER_MS, whatever its
 * client knows (no frame takes them, and its commits ask for no frame), and
 * at once when it is about to be seen.
 */

#include "kwl.h"
#include "record.h"
#include "record-window.h"
#include "popup.h"
#include "suspended-rules.h"
#include "toplevel.h"

#include <stdio.h>
#include <string.h>

/* How far up a sheet's parents its window is looked for. */
#define SUSPENDED_DEPTH		8U

/* How far up a sub-surface's parents its window is looked for. */
#define SUSPENDED_SUB_DEPTH	32U

/* The xdg_toplevel version that has the suspended state. */
#define SUSPENDED_VERSION	6U

/*
 * Wakes a pass when the wait of a window out of sight ends.  A pass that
 * leaves a window waiting sets it; its firing only lets the next pass come,
 * and a firing with no window left waiting changes nothing.
 */
static struct kwl_timer suspended_timer;

/*
 * When the callbacks of the windows out of sight were last answered, on
 * kwl_milliseconds' clock: the next answer comes
 * KWL_SUSPENDED_ANSWER_MS later.  Zero until the first answer.
 */
static uint64_t suspended_answered_ms;

/*
 * Wakes a pass when a callback left waiting for a window out of sight is
 * due.  Armed only by a pass that leaves one waiting.
 */
static struct kwl_timer suspended_answer_timer;

static struct kwl_object *suspended_window(struct kwl_object *surface);
static void suspended_answer(struct kwl_server *server, uint64_t now);
static void suspended_answer_window(struct kwl_object *window);
static void suspended_pass_facts(struct kwl_server *server, struct kwl_suspended_facts *pass);
static void suspended_facts(struct kwl_server *server, struct kwl_object *surface, const struct kwl_suspended_facts *pass, const struct kwl_object *alone, struct kwl_suspended_facts *facts);
static void suspended_change(struct kwl_server *server, struct kwl_object *surface, unsigned suspended, unsigned reason);

/*
 * Brings every window's suspended state in line with what is seen in this
 * pass, and tells the windows whose state changed.
 */
void
kwl_suspended_sync(
	struct kwl_server *server)
{
	struct kwl_suspended_facts pass;
	struct kwl_suspended_facts facts;
	struct kwl_client *client;
	struct kwl_object *surface;
	struct kwl_object *role;
	struct kwl_object *alone;
	uint64_t now;
	uint64_t due;
	unsigned reason;
	unsigned suspended;

	/* What the pass knows of every window alike, and the fullscreen window shown alone. */
	suspended_pass_facts(server, &pass);
	alone = kwl_glass_alone(server);
	now = kwl_milliseconds();
	due = 0U;

	/* Each toplevel window of each client that can hear. */
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			/* Only a live surface with a toplevel's role. */
			if (surface->kind != KWL_SURFACE || surface->dead)
				continue;
			role = surface->role;
			if (role == NULL || role->top == NULL || role->top->kind != KWL_TOPLEVEL)
				continue;

			/* A window without an image yet, or unmapped, is not suspended and starts over. */
			if (!surface->mapped || surface->current == NULL) {
				surface->suspended = 0U;
				surface->suspended_since_ms = 0U;
				continue;
			}

			/* Why it is not seen, and whether that has been long enough to tell it. */
			suspended_facts(server, surface, &pass, alone, &facts);
			reason = kwl_suspended_decide(&facts);
			suspended = kwl_suspended_next(surface->suspended, reason, &surface->suspended_since_ms, now, &due);
			if (suspended != surface->suspended)
				suspended_change(server, surface, suspended, reason);
		}
	}

	/* A pass comes when the first wait ends, though nothing else may happen then. */
	if (due != 0U)
		kwl_timer_wake_at(server, &suspended_timer, "suspended", due);

	/* The callbacks of the windows out of sight, when their time has come. */
	suspended_answer(server, now);
}

/*
 * Tells whether the window a surface is drawn with is suspended, whatever
 * its client knows of it: a toplevel's surface itself, and its popups and
 * sub-surfaces.  A surface with no window (a cursor, the desktop, a drag's
 * icon) is not.
 */
int
kwl_suspended_surface(
	struct kwl_object *surface)
{
	struct kwl_object *window;

	/* The window the surface goes with. */
	window = suspended_window(surface);
	if (window == NULL)
		return 0;

	/* A window that is seen. */
	if (window->suspended == 0U)
		return 0;

	/* Succeeded: the window is suspended. */
	return 1;
}

/* Gives the toplevel's surface a surface is drawn with, or NULL when it has none. */
static struct kwl_object *
suspended_window(
	struct kwl_object *surface)
{
	struct kwl_object *role;
	unsigned depth;

	/* No surface, no window. */
	if (surface == NULL)
		return NULL;

	/* A sub-surface goes with the surface it hangs from. */
	for (depth = 0U; depth < SUSPENDED_SUB_DEPTH; depth++) {
		if (surface->sub_parent == NULL)
			break;
		surface = surface->sub_parent;
	}

	/* A popup goes with the window its chain of popups began at. */
	role = surface->role;
	if (role != NULL && role->top != NULL && role->top->kind == KWL_POPUP) {
		surface = kwl_popup_root(surface);
		if (surface == NULL)
			return NULL;
		role = surface->role;
	}

	/* Only a toplevel's surface is a window. */
	if (role == NULL || role->top == NULL || role->top->kind != KWL_TOPLEVEL)
		return NULL;

	/* Succeeded: the window. */
	return surface;
}

/*
 * Answers the callbacks waiting on the surfaces of the windows out of sight,
 * no sooner than KWL_SUSPENDED_ANSWER_MS after the last time, and arms the
 * timer for those left waiting.
 */
static void
suspended_answer(
	struct kwl_server *server,
	uint64_t now)
{
	struct kwl_client *client;
	struct kwl_object *surface;
	uint64_t due_ms;
	int resting;
	int due;
	int answered;
	int waiting;

	/* Whether this pass is one that answers. */
	due = 0;
	if (now - suspended_answered_ms >= KWL_SUSPENDED_ANSWER_MS)
		due = 1;
	answered = 0;
	waiting = 0;

	/* Each surface of each client that asks for a callback while its window is out of sight. */
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			if (surface->kind != KWL_SURFACE || surface->dead || surface->committed_callbacks == NULL)
				continue;
			resting = kwl_suspended_surface(surface);
			if (!resting)
				continue;

			/* Answered now, or waiting for its time. */
			if (due) {
				kwl_callbacks_done(&surface->committed_callbacks);
				answered = 1;
			} else {
				waiting = 1;
			}
		}
	}

	/* The next answer comes a while after this one. */
	if (answered)
		suspended_answered_ms = now;

	/* A pass comes at that time for the callbacks left waiting. */
	if (waiting) {
		due_ms = suspended_answered_ms + KWL_SUSPENDED_ANSWER_MS;
		kwl_timer_wake_at(server, &suspended_answer_timer, "suspended-answer", due_ms);
	}
}

/* Answers at once the callbacks waiting on a window and on its popups and sub-surfaces. */
static void
suspended_answer_window(
	struct kwl_object *window)
{
	struct kwl_object *surface;
	struct kwl_object *root;

	/* Popups and sub-surfaces are their window's client's own surfaces. */
	for (surface = window->client->objects; surface != NULL; surface = surface->next) {
		if (surface->kind != KWL_SURFACE || surface->dead)
			continue;
		root = suspended_window(surface);
		if (root != window)
			continue;
		kwl_callbacks_done(&surface->committed_callbacks);
	}
}

/* Gathers the facts that are the same for every window of a pass. */
static void
suspended_pass_facts(
	struct kwl_server *server,
	struct kwl_suspended_facts *pass)
{
	float home;

	/* Nothing is known yet. */
	memset(pass, 0, sizeof(*pass));

	/* The GPU is lost or being built again. */
	if (server->gpu_state != KWL_GPU_RUNNING)
		pass->gpu_away = 1U;

	/* The screen is dark (the lid or the idle time). */
	if (server->screen_off)
		pass->screen_off = 1U;

	/* The login screen or the lock screen. */
	if (server->greeter || server->locked)
		pass->locked = 1U;

	/* Wiseview, also while a gesture moves it, the switcher and the bar's small pictures. */
	if (server->wiseview_gesture || server->wiseview > 0.0f || server->wiseview_moving)
		pass->overview = 1U;
	if (server->switcher.on || server->apps_bar.state == KWL_APPS_SHOWN)
		pass->overview = 1U;

	/* App Home wholly open, with no animation or finger moving it. */
	home = kwl_home_progress(server);
	if (home >= 1.0f &&
	    !server->home_moving &&
	    !server->home_dragging)
		pass->home = 1U;
}

/* Gathers the facts of one window: those of the pass and its own. */
static void
suspended_facts(
	struct kwl_server *server,
	struct kwl_object *surface,
	const struct kwl_suspended_facts *pass,
	const struct kwl_object *alone,
	struct kwl_suspended_facts *facts)
{
	struct kwl_object *root;
	struct kwl_object *parent;
	unsigned depth;
	int wanted;
	int owns;
	int drawn;

	/* The pass's facts are the window's too. */
	*facts = *pass;

	/* A sheet goes with the window it hangs from. */
	root = surface;
	for (depth = 0U; depth < SUSPENDED_DEPTH; depth++) {
		parent = kwl_sheet_parent(root);
		if (parent == NULL)
			break;
		root = parent;
	}

	/* A recording keeps its window drawn; a window only chosen for one is not recorded yet. */
	wanted = kwl_record_wants_frames();
	if (wanted) {
		owns = kwl_record_window_owns(surface);
		if (owns)
			facts->recorded = 1U;
	}

	/* The window's animation, or its parent's, shows it on its way. */
	if (server->anim == surface || server->anim == root)
		facts->moving = 1U;

	/* Minimized, on another desktop or behind the docked application. */
	drawn = kwl_glass_window_drawn(server, root);
	if (!drawn)
		facts->hidden = 1U;

	/* Under the fullscreen window that is shown alone on its display. */
	if (alone != NULL &&
	    alone != root &&
	    alone->output == root->output)
		facts->covered = 1U;
}

/* Marks a window suspended or seen again, and tells its client. */
static void
suspended_change(
	struct kwl_server *server,
	struct kwl_object *surface,
	unsigned suspended,
	unsigned reason)
{
	const char *why;
	int error;

	/* The mark, which every configure from now on carries. */
	surface->suspended = suspended;

	/* A window put to rest is told the size it has now, not one it has since changed by itself. */
	if (suspended)
		kwl_toplevel_size_keep(surface);

	/* A window that knows the state is told with a configure; one that cannot take it is failed at its next request. */
	if (surface->role->top->version >= SUSPENDED_VERSION) {
		error = kwl_window_send_configure(surface);
		if (error != 0)
			printf("KWL SUSPENDED configure errno=%d\n", error);
	}

	/* A window about to be seen gets its waiting callbacks now, then is drawn again with the screen. */
	if (!suspended) {
		suspended_answer_window(surface);
		server->dirty = 1;
	}

	/* The log line the tests read. */
	why = kwl_suspended_reason_name(reason);
	printf("KWL SUSPENDED surface=%u on=%u why=%s client=%llu\n", surface->id, suspended, why, (unsigned long long)surface->client->number);
}
