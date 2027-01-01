/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The progress of the compositor's security key requests.
 *
 * A started request is checked at once (its texts, its window, whether the
 * program was just refused), then waits for its window to be in front.  One
 * request at a time takes the dialog's place: it is given to the engine,
 * which looks at the relying party (CHECKING); once it has, the dialog
 * opens (SHOWN) and, 700 ms after its first frame, the engine may ask for a
 * touch.  Every end of a request goes through key_ask_end, which closes the
 * dialog, answers the client, lets the engine go and remembers a refusal,
 * in that order.
 *
 * Everything here runs on the event loop's thread; the engine's own threads
 * are reached through keiland-backend-security-key.h only, and their events
 * are taken on the pass that their wake brings (kwl_key_ask_tick).
 */

#include "key-ask.h"

#include "popup.h"

#include "userland/desktop/libkeiland/security-key/kl-security-key-protocol.h"
#include "userland/desktop/wayland/key-ask-rules.h"
#include "userland/desktop/wayland/key-ask-secret.h"
#include "userland/desktop/wayland/key-rules.h"
#include "userland/desktop/wayland/key-states.h"
#include "userland/desktop/wayland/key-text.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How long a request waits for its window to be in front, and for the engine to look at the relying party (milliseconds). */
#define KEY_ASK_WAIT_MS		5000U

/* How long after the dialog's first frame the engine may ask for a touch, so that the site and the app are seen first. */
#define KEY_ASK_SHOW_MS		700U

/* The most sub-surfaces above the one looked at until its window. */
#define KEY_ASK_SUB_DEPTH	32U

/* An end that the dialog's states do not have: another request or dialog holds the place. */
#define KEY_ASK_END_BUSY	100U

/*
 * The requests' state, the event loop's: the compositor; the record of
 * every request object, newest first, from the object's making to its
 * going; the one request that holds the dialog's place (CHECKING or SHOWN,
 * NULL for none); the programs refused a new dialog, kept for the
 * compositor's life; the timer that wakes the loop for the earliest wait;
 * releasing, set from an engine's operation being closed until its threads
 * have let the keys' nodes go; and touch_asked, set once the current
 * request's engine was told that the dialog shows.
 */
static struct {
	struct kwl_server *server;
	struct key_ask_request *requests;
	struct key_ask_request *current;
	struct kwl_key_ask_refusals refusals;
	struct kwl_timer timer;
	unsigned releasing;
	unsigned touch_asked;
} key_ask_state;

static void key_ask_front(struct kwl_server *server, uint64_t now);
static void key_ask_current(struct kwl_server *server, uint64_t now);
static void key_ask_wake(struct kwl_server *server);
static void key_ask_begin(struct kwl_server *server, struct key_ask_request *request);
static void key_ask_take(struct kwl_server *server);
static void key_ask_checked(struct kwl_server *server, struct key_ask_request *request);
static void key_ask_shown_state(struct kwl_server *server, struct key_ask_request *request, const struct kl_backend_security_key_event *event);
static void key_ask_interrupted(struct kwl_server *server, unsigned end);
static void key_ask_done(struct kwl_server *server, struct key_ask_request *request, const struct kl_backend_security_key_event *event);
static int key_ask_in_front(struct kwl_server *server, const struct key_ask_request *request);
static int key_ask_dialog_showing(struct kwl_server *server);
static int key_ask_invalid(struct key_ask_request *request);
static void key_ask_close_current(struct kwl_server *server, unsigned cause, const char *why);
static void key_ask_cancel(struct kwl_server *server, struct key_ask_request *request, unsigned cause, const char *why);
static void key_ask_end(struct kwl_server *server, struct key_ask_request *request, unsigned end, const char *why);
static void key_ask_answer(struct key_ask_request *request, unsigned end, int shown, const struct kl_backend_security_key_result *result);
static void key_ask_close_engine(struct key_ask_request *request);
static const char *key_ask_end_name(unsigned end);
static const char *key_ask_state_name(unsigned state);

/* Keeps the record of a new request object. */
void
kwl_key_ask_add(
	struct key_ask_request *request)
{
	/* The newest first; the compositor is remembered for the calls that bring none. */
	key_ask_state.server = request->server;
	request->next = key_ask_state.requests;
	key_ask_state.requests = request;
}

/* The record of a request object; NULL for one without. */
struct key_ask_request *
kwl_key_ask_find(
	const struct kwl_object *object)
{
	struct key_ask_request *request;

	/* The record that names the object. */
	for (request = key_ask_state.requests; request != NULL; request = request->next) {
		if (request->object == object)
			break;
	}

	/* Succeeded: the record, or NULL. */
	return request;
}

/* How many request objects a client has, ended ones included. */
unsigned
kwl_key_ask_count(
	const struct kwl_client *client)
{
	const struct key_ask_request *request;
	unsigned count;

	/* The records of the client's objects. */
	count = 0U;
	for (request = key_ask_state.requests; request != NULL; request = request->next) {
		if (request->object->client == client)
			count++;
	}

	/* Succeeded: the count. */
	return count;
}

/* Tells whether the dialog can show here: in a session with the glass look, on a display, with its settings. */
int
kwl_key_ask_available(
	struct kwl_server *server)
{
	/* The plain look draws no text, the login screen and a headless session have nobody to ask here. */
	if (server->settings == NULL || server->greeter || server->headless || !server->glass)
		return 0;

	/* Succeeded: it can. */
	return 1;
}

/*
 * Starts a described request: it is refused at once, or waits for its
 * window to be in front.
 */
void
kwl_key_ask_start(
	struct key_ask_request *request)
{
	struct key_ask_request *other;
	struct kwl_server *server;
	struct kwl_client *client;
	const char *program;
	const char *operation;
	char program_line[KWL_KEY_ASK_PROGRAM_SIZE + 4U];
	size_t program_length;
	uint64_t now;
	unsigned busy;
	int browser;
	int differs;
	int available;
	int invalid;
	int refused;

	/* Says who asks; nothing of the relying party or the account is logged. */
	server = request->server;
	client = request->object->client;
	program = client->program;
	if (program == NULL)
		program = "?";

	/* Whether the program is the browser, for the log (the card warns of any other). */
	differs = strcmp(program, KWL_KEY_ASK_BROWSER);
	browser = 0;
	if (differs == 0)
		browser = 1;

	/* Names the operation for the log. */
	operation = "get";
	if (request->operation == KL_SECURITY_KEY_WIRE_OPERATION_CREATE)
		operation = "create";

	/* The path as a line of the log holds it: control characters in it cannot write a line of their own. */
	program_length = strlen(program);
	(void)kwl_key_text_clean(program_line, sizeof(program_line), program, program_length, KWL_KEY_ASK_PROGRAM_SIZE);
	now = kwl_milliseconds();
	printf("KWL KEYASK ask client=%llu op=%s browser=%d ms=%llu program=%s\n", (unsigned long long)client->number, operation, browser,
	    (unsigned long long)now, program_line);

	/* A copy that could not be made. */
	if (request->no_memory) {
		key_ask_end(server, request, KWL_KEY_END_FAILED, "start");
		return;
	}

	/* What the request says makes no sense. */
	invalid = key_ask_invalid(request);
	if (invalid) {
		key_ask_end(server, request, KWL_KEY_END_INVALID, "start");
		return;
	}

	/* Its window went before the start. */
	if (request->surface_gone || request->surface == NULL) {
		key_ask_end(server, request, KWL_KEY_END_NOT_ALLOWED, "window");
		return;
	}

	/* Its surface must be a window's. */
	if (request->surface->role == NULL ||
	    request->surface->role->top == NULL ||
	    request->surface->role->top->kind != KWL_TOPLEVEL) {
		key_ask_end(server, request, KWL_KEY_END_INVALID, "start");
		return;
	}

	/* No dialog can show here, or the screen is locked. */
	available = kwl_key_ask_available(server);
	if (!available) {
		key_ask_end(server, request, KWL_KEY_END_FAILED, "start");
		return;
	}

	/* Nothing is asked while the screen is locked. */
	if (server->locked) {
		key_ask_end(server, request, KWL_KEY_END_NOT_ALLOWED, "locked");
		return;
	}

	/* A program whose dialog ended without success asks again only after the person used its window. */
	refused = kwl_key_ask_refused(&key_ask_state.refusals, client->program, client->number, request->surface->key_pressed_ms);
	if (refused) {
		key_ask_end(server, request, KWL_KEY_END_NOT_ALLOWED, "refused");
		return;
	}

	/* One wait a client, and one dialog. */
	busy = 0U;
	if (key_ask_state.current != NULL)
		busy = 1U;

	/* A client with a request already waiting or shown has no second one. */
	for (other = key_ask_state.requests; other != NULL; other = other->next) {
		if (other != request &&
		    other->object->client == client &&
		    (other->stage == KEY_ASK_FRONT || other->stage == KEY_ASK_CHECKING || other->stage == KEY_ASK_SHOWN))
			busy = 1U;
	}

	/* Such a request is told that it is busy. */
	if (busy) {
		key_ask_end(server, request, KEY_ASK_END_BUSY, "busy");
		return;
	}

	/* It waits for its window to be in front; asked at once when it is already. */
	now = kwl_milliseconds();
	request->due_ms = now + request->timeout_ms;
	request->wait_ms = now + KEY_ASK_WAIT_MS;
	request->stage = KEY_ASK_FRONT;
	kwl_key_ask_tick(server);
}

/*
 * Looks after the requests once a pass: the keys let go of, the windows
 * that came to the front, the current request's ends, the engine's events
 * and the touch's delay, then arms the timer for what waits.
 */
void
kwl_key_ask_tick(
	struct kwl_server *server)
{
	uint64_t now;
	uint64_t first_ms;
	uint64_t view_due;
	int armed;
	int released;

	/* Nothing to look after. */
	armed = kwl_timer_armed(&key_ask_state.timer);
	if (key_ask_state.requests == NULL && !key_ask_state.releasing && !armed)
		return;

	/* A closed operation's threads have let the keys' nodes go: the lock screen may ask about them again. */
	if (key_ask_state.releasing) {
		released = kl_backend_security_key_released();
		if (released) {
			key_ask_state.releasing = 0U;
			kwl_greeter_key_released(server);
		}
	}

	/* The waits for a window, then the current request. */
	now = kwl_milliseconds();
	key_ask_front(server, now);
	key_ask_current(server, now);
	key_ask_take(server);

	/* A dialog that has been seen long enough is drawn again, armed (nothing is drawn while the screen is off). */
	view_due = kwl_key_view_due_ms();
	if (view_due <= now && !server->screen_off)
		server->dirty = 1;

	/* The engine may ask for a touch once the dialog has been seen for a while. */
	if (key_ask_state.current != NULL &&
	    key_ask_state.current->stage == KEY_ASK_SHOWN &&
	    !key_ask_state.touch_asked &&
	    key_ask_state.current->operation_engine != NULL) {
		first_ms = kwl_key_view_first_ms();
		if (first_ms != 0U && now >= first_ms + KEY_ASK_SHOW_MS) {
			key_ask_state.touch_asked = 1U;
			kl_backend_security_key_show(key_ask_state.current->operation_engine);
		}
	}

	/* The next wake. */
	key_ask_wake(server);
}

/*
 * Ends the current request and every waiting one because of something
 * outside it (enum kwl_key_close): the lock, the sleep, the power button, a
 * Cancel.  A current request whose state the cause does not close stays.
 */
void
kwl_key_ask_close(
	struct kwl_server *server,
	unsigned cause,
	const char *why)
{
	struct key_ask_request *request;

	/* The one that holds the dialog's place. */
	key_ask_close_current(server, cause, why);

	/* The ones waiting for their windows are refused as well. */
	for (request = key_ask_state.requests; request != NULL; request = request->next) {
		if (request->stage == KEY_ASK_FRONT)
			key_ask_cancel(server, request, cause, why);
	}
}

/*
 * Hands the PIN typed to the keys, once, and empties the field whatever the
 * keys' side answered.  What the keys said meanwhile is taken first, so that
 * a PIN typed for a key that has gone is not handed to another.  Taken, the dialog checks it; refused (it is not
 * asking any more), the next state says what to do.  It is never sent again
 * by itself.
 */
void
kwl_key_ask_pin(
	struct kwl_server *server)
{
	struct key_ask_request *current;
	const char *pin;
	unsigned state;
	int error;

	/* The dialog shows what the keys ask for now. */
	key_ask_take(server);

	/* Only the dialog that asks for the PIN. */
	current = key_ask_state.current;
	if (current == NULL || current->stage != KEY_ASK_SHOWN || current->operation_engine == NULL)
		return;

	/* A PIN is taken only when the dialog asks for one. */
	state = kwl_key_view_state_now();
	if (state != KWL_KEY_STATE_PIN)
		return;

	/* Once, and the field zeroed at once. */
	pin = kwl_key_secret_text();
	error = kl_backend_security_key_pin(current->operation_engine, pin);
	kwl_key_secret_wipe();
	if (error != 0)
		return;

	/* Succeeded: the keys check it. */
	kwl_key_view_state(server, KWL_KEY_STATE_CHECKING, 0U, 0U, 0U, 0, 0U);
}

/* Answers with the account the person chose. */
void
kwl_key_ask_account(
	struct kwl_server *server,
	unsigned index)
{
	struct key_ask_request *current;
	unsigned state;

	/* Only the dialog that lists them. */
	current = key_ask_state.current;
	if (current == NULL || current->stage != KEY_ASK_SHOWN || current->operation_engine == NULL)
		return;

	/* An account is taken only when the dialog lists them. */
	state = kwl_key_view_state_now();
	if (state != KWL_KEY_STATE_ACCOUNT)
		return;

	/* The keys' side answers with its next event. */
	(void)kl_backend_security_key_account(current->operation_engine, index);
	server->dirty = 1;
}

/* Takes the dialog's OK: it ends a request whose key is registered already, and nothing else. */
void
kwl_key_ask_confirm(
	struct kwl_server *server)
{
	/* The current request alone; the ones waiting are not the person's answer to this one. */
	key_ask_close_current(server, KWL_KEY_CLOSE_OK, "ok");
	key_ask_wake(server);
}

/*
 * Looks after what an object's going takes with it: a request object's
 * operation and record, or the window of the requests that named a surface
 * or a toplevel.
 */
void
kwl_key_ask_gone(
	struct kwl_object *object)
{
	struct key_ask_request **link;
	struct key_ask_request *request;
	struct kwl_server *server;
	struct kwl_object *surface;
	uint64_t now;
	unsigned cause;
	int late;

	/* A request object: its operation ends as its destroy ends it, and its record goes. */
	server = object->client->server;
	if (object->kind == KWL_SECURITY_KEY_REQUEST) {
		for (link = &key_ask_state.requests; *link != NULL; link = &(*link)->next) {
			request = *link;
			if (request->object != object)
				continue;

			/* A destroy in the last moments of the request's time is its time running out. */
			if (request->stage == KEY_ASK_FRONT ||
			    request->stage == KEY_ASK_CHECKING ||
			    request->stage == KEY_ASK_SHOWN) {
				now = kwl_milliseconds();
				late = kwl_key_ask_late(request->due_ms, now);
				cause = KWL_KEY_CLOSE_DESTROYED;
				if (late)
					cause = KWL_KEY_CLOSE_DESTROYED_LATE;

				/* Unlinks the request and frees it. */
				key_ask_cancel(server, request, cause, "destroy");
			}

			/* Frees the request. */
			*link = request->next;
			kwl_key_ask_free(request);
			break;
		}

		/* Looks for the next request to show. */
		key_ask_wake(server);
		return;
	}

	/* A surface, or the toplevel that made one a window. */
	surface = NULL;
	if (object->kind == KWL_SURFACE)
		surface = object;
	else if (object->kind == KWL_TOPLEVEL)
		surface = object->surface;

	/* Nothing to do for a request without this surface. */
	if (surface == NULL)
		return;

	/* The requests for that window end; described ones fail at their start. */
	for (request = key_ask_state.requests; request != NULL; request = request->next) {
		if (request->surface != surface)
			continue;

		/* A dialog that shows or waits to show is taken down. */
		request->surface = NULL;
		request->surface_gone = 1U;
		if (request->stage == KEY_ASK_FRONT ||
		    request->stage == KEY_ASK_CHECKING ||
		    request->stage == KEY_ASK_SHOWN)
			key_ask_cancel(server, request, KWL_KEY_CLOSE_SURFACE_GONE, "window");
	}

	/* Looks for the next request to show. */
	key_ask_wake(server);
}

/* Ends every request of a client that is going; nothing is sent to it. */
void
kwl_key_ask_client_gone(
	struct kwl_client *client)
{
	struct key_ask_request *request;

	/* Each of the client's records; the objects' own going frees them after. */
	for (request = key_ask_state.requests; request != NULL; request = request->next) {
		if (request->object->client != client)
			continue;

		/* Ends a request that had not yet started. */
		if (request->stage == KEY_ASK_DESCRIBED) {
			request->stage = KEY_ASK_ENDED;
		} else if (request->stage != KEY_ASK_ENDED) {
			/* The client's windows go with it. */
			request->surface = NULL;
			request->surface_gone = 1U;
			key_ask_cancel(client->server, request, KWL_KEY_CLOSE_CLIENT_GONE, "client");
		}
	}

	/* Wakes the dialog for what the client left. */
	key_ask_wake(client->server);
}

/*
 * Notes the person's own press on a surface's window: a program refused after
 * an unsuccessful end asks again once the person has pressed there, and the
 * client's admin dialog after a no (admin-ask.c).  Input that is not the
 * person's hand here does not count: this is the only place that sets the
 * times, and the keys a program makes (input-method.c's virtual keyboard) do
 * not come here.
 */
void
kwl_key_ask_pressed(
	struct kwl_object *surface)
{
	struct kwl_server *server;
	struct kwl_object *root;

	/* Lent input (a remote viewer's, an edit's keys) is no one's hand. */
	server = surface->client->server;
	if (server->input_lent)
		return;

	/* The client was pressed in, whatever the surface is. */
	surface->client->pressed_ms = kwl_milliseconds();

	/* The window the surface belongs to. */
	root = kwl_key_ask_root(surface);
	if (root == NULL)
		return;

	/* Succeeded: the time of the last press there. */
	root->key_pressed_ms = kwl_milliseconds();
}

/* Lets the current operation list the keys again: one came or went. */
void
kwl_key_ask_keys_changed(
	struct kwl_server *server)
{
	struct key_ask_request *current;

	/* The server is not needed here. */
	(void)server;

	/* Only an operation that runs. */
	current = key_ask_state.current;
	if (current != NULL && current->operation_engine != NULL)
		kl_backend_security_key_keys_changed(current->operation_engine);
}

/* Tells whether the security key dialog is open. */
int
kwl_key_ask_showing(
	void)
{
	/* The current request's dialog, once it is shown. */
	if (key_ask_state.current == NULL || key_ask_state.current->stage != KEY_ASK_SHOWN)
		return 0;

	/* Succeeded: it is open. */
	return 1;
}

/* Tells whether the dialog holds the input: it is open, or a PIN's typing is kept, and the screen is not locked. */
int
kwl_key_ask_holds(
	struct kwl_server *server)
{
	int showing;
	int drained;

	/* The rest of a PIN's typing after the dialog went is held too. */
	drained = kwl_key_view_draining(server);
	if (drained)
		return 1;

	/* The lock screen has the input while it shows. */
	showing = kwl_key_ask_showing();
	if (!showing || server->locked)
		return 0;

	/* Succeeded: it holds it. */
	return 1;
}

/*
 * The window of a surface: up from a sub-surface to its parent, and from a
 * popup to its toplevel.  NULL for none (no surface, or a chain too deep).
 */
struct kwl_object *
kwl_key_ask_root(
	struct kwl_object *surface)
{
	struct kwl_object *root;
	unsigned depth;

	/* Up from a sub-surface. */
	root = surface;
	for (depth = 0U; root != NULL && root->sub_parent != NULL && depth < KEY_ASK_SUB_DEPTH; depth++)
		root = root->sub_parent;

	/* A surface that is not a top window has no dialog. */
	if (root == NULL || root->sub_parent != NULL)
		return NULL;

	/* From a popup to its toplevel. */
	if (root->role != NULL && root->role->top != NULL && root->role->top->kind == KWL_POPUP)
		root = kwl_popup_root(root);

	/* Succeeded: the window. */
	return root;
}

/* Refuses or gives the engine each request whose window came to the front. */
static void
key_ask_front(
	struct kwl_server *server,
	uint64_t now)
{
	struct key_ask_request *request;
	int front;
	int showing;

	/* Each waiting request; ending one keeps its record in the list. */
	for (request = key_ask_state.requests; request != NULL; request = request->next) {
		/* A failed client's request shows nothing; it goes with the connection. */
		if (request->stage != KEY_ASK_FRONT || request->object->client->fatal)
			continue;

		/* The lock refuses it. */
		if (server->locked) {
			key_ask_end(server, request, KWL_KEY_END_NOT_ALLOWED, "locked");
			continue;
		}

		/* In front: the engine takes it, unless the place or the screen is another's. */
		front = key_ask_in_front(server, request);
		if (front) {
			showing = key_ask_dialog_showing(server);
			if (key_ask_state.current != NULL || showing)
				key_ask_end(server, request, KEY_ASK_END_BUSY, "busy");
			else
				key_ask_begin(server, request);

			continue;
		}

		/* It waited long enough. */
		if (now >= request->wait_ms)
			key_ask_end(server, request, KWL_KEY_END_NOT_ALLOWED, "window");
	}
}

/* Ends the current request when the lock, the seat or the time says so. */
static void
key_ask_current(
	struct kwl_server *server,
	uint64_t now)
{
	struct key_ask_request *current;

	/* Nothing holds the dialog's place. */
	current = key_ask_state.current;
	if (current == NULL)
		return;

	/* A failed client's dialog goes at once, not when its connection is retired. */
	if (current->object->client->fatal) {
		key_ask_cancel(server, current, KWL_KEY_CLOSE_CLIENT_GONE, "client");
		return;
	}

	/* The lock screen, the login screen and a paused seat take the screen. */
	if (server->locked || server->greeter) {
		key_ask_close_current(server, KWL_KEY_CLOSE_LOCK, "locked");
		return;
	}

	/* Closes the dialog while another session has the seat. */
	if (server->seat_pause) {
		key_ask_close_current(server, KWL_KEY_CLOSE_LOCK, "seat");
		return;
	}

	/* The request's whole time. */
	if (now >= current->due_ms) {
		key_ask_close_current(server, KWL_KEY_CLOSE_TIMEOUT, "timeout");
		return;
	}

	/* The engine did not look at the relying party in time. */
	if (current->stage == KEY_ASK_CHECKING && now >= current->wait_ms)
		key_ask_end(server, current, KWL_KEY_END_FAILED, "timeout");
}

/* Arms the timer for the earliest time something waits for. */
static void
key_ask_wake(
	struct kwl_server *server)
{
	const struct key_ask_request *request;
	const struct key_ask_request *current;
	uint64_t due;
	uint64_t first_ms;
	uint64_t view_due;
	uint64_t now;

	/* The waits for a window; a failed client's wait is looked at no more, so it wakes nothing. */
	due = UINT64_MAX;
	for (request = key_ask_state.requests; request != NULL; request = request->next) {
		if (request->stage == KEY_ASK_FRONT && !request->object->client->fatal && request->wait_ms < due)
			due = request->wait_ms;
	}

	/* The current request's time, the engine's look, the touch's delay and the dialog's next drawing. */
	current = key_ask_state.current;
	if (current != NULL) {
		if (current->due_ms < due)
			due = current->due_ms;

		/* The dialog on show has its own times. */
		if (current->stage == KEY_ASK_CHECKING && current->wait_ms < due)
			due = current->wait_ms;

		/* Waits for the key's first touch to be asked for. */
		if (current->stage == KEY_ASK_SHOWN) {
			first_ms = kwl_key_view_first_ms();
			if (!key_ask_state.touch_asked && first_ms != 0U && first_ms + KEY_ASK_SHOW_MS < due)
				due = first_ms + KEY_ASK_SHOW_MS;

			/* The view's own animation comes first if it is sooner. */
			view_due = kwl_key_view_due_ms();
			now = kwl_milliseconds();
			if (view_due > now && view_due < due)
				due = view_due;
		}
	}

	/* The pass at that time, or none. */
	kwl_timer_wake_at(server, &key_ask_state.timer, "key-ask", due);
}

/* Gives a request whose window is in front to the engine: it takes the dialog's place. */
static void
key_ask_begin(
	struct kwl_server *server,
	struct key_ask_request *request)
{
	struct kl_backend_security_key_request engine_request;
	struct kl_backend_security_key *engine;
	char host[KWL_KEY_HOST_SIZE];
	unsigned https;
	uint64_t now;
	int error;

	/* The host of the origin, checked at the start already. */
	error = kwl_key_origin_host(request->client_data.origin, host, sizeof(host), &https);
	if (error != 0) {
		key_ask_end(server, request, KWL_KEY_END_INVALID, "start");
		return;
	}

	/* The engine gets the rest of the request's time. */
	now = kwl_milliseconds();
	if (request->due_ms <= now) {
		key_ask_end(server, request, KWL_KEY_END_TIMED_OUT, "timeout");
		return;
	}

	/* The request in the engine's form; it copies what it needs. */
	memset(&engine_request, 0, sizeof(engine_request));
	engine_request.operation = request->operation;
	engine_request.rp_id = request->rp_id;
	engine_request.origin_host = host;
	engine_request.appid = request->appid;
	memcpy(engine_request.client_data_hash, request->client_data_hash, sizeof(engine_request.client_data_hash));
	engine_request.credentials = request->credentials;
	engine_request.credential_count = request->credential_count;
	engine_request.user_verification = request->user_verification;
	engine_request.resident_key = request->resident_key;
	engine_request.attachment = request->attachment;
	engine_request.keep_attestation = 0;
	if (request->attestation != KL_SECURITY_KEY_WIRE_ATTESTATION_NONE)
		engine_request.keep_attestation = 1;

	/* The time left of the request. */
	engine_request.timeout_ms = (uint32_t)(request->due_ms - now);

	/* A registration's account and algorithms. */
	if (request->operation == KL_SECURITY_KEY_WIRE_OPERATION_CREATE) {
		engine_request.algorithms = request->algorithms;
		engine_request.algorithm_count = request->algorithm_count;
		engine_request.user_id = request->user_id;
		engine_request.user_id_size = request->user_id_size;
		engine_request.user_name = request->user_name;
		engine_request.user_display_name = request->user_display_name;
		if (engine_request.user_display_name == NULL)
			engine_request.user_display_name = request->user_name;
	}

	/* The operation starts on threads of the engine's own. */
	engine = NULL;
	error = kl_backend_security_key_start(&engine_request, &engine);
	if (error == EINVAL) {
		key_ask_end(server, request, KWL_KEY_END_INVALID, "keys");
		return;
	}

	/* Another process holds the key. */
	if (error == EBUSY) {
		key_ask_end(server, request, KEY_ASK_END_BUSY, "keys");
		return;
	}

	/* The key could not be opened. */
	if (error != 0) {
		key_ask_end(server, request, KWL_KEY_END_FAILED, "keys");
		return;
	}

	/* It holds the dialog's place until it ends. */
	key_ask_state.current = request;
	key_ask_state.touch_asked = 0U;
	request->operation_engine = engine;
	request->stage = KEY_ASK_CHECKING;
	request->wait_ms = now + KEY_ASK_WAIT_MS;
}

/* Takes the current operation's events until none waits or the request ended. */
static void
key_ask_take(
	struct kwl_server *server)
{
	struct key_ask_request *current;
	struct kl_backend_security_key_event event;
	int taken;

	/* The events of the operation that holds the place; an end takes the place away. */
	for (;;) {
		current = key_ask_state.current;
		if (current == NULL || current->operation_engine == NULL)
			break;

		/* Stops when the engine has nothing more to say. */
		taken = kl_backend_security_key_take(current->operation_engine, &event);
		if (!taken)
			break;

		/* What the engine tells. */
		switch (event.kind) {
		case KL_BACKEND_SECURITY_KEY_EVENT_CHECKED:
			key_ask_checked(server, current);
			break;
		case KL_BACKEND_SECURITY_KEY_EVENT_STATE:
			key_ask_shown_state(server, current, &event);
			break;
		case KL_BACKEND_SECURITY_KEY_EVENT_DONE:
			key_ask_done(server, current, &event);
			break;
		default:
			break;
		}
	}
}

/* The relying party is the origin's: the dialog opens, if the window is still in front. */
static void
key_ask_checked(
	struct kwl_server *server,
	struct key_ask_request *request)
{
	uint64_t now;
	int front;
	int showing;
	int error;

	/* Only once, while nothing shows. */
	if (request->stage != KEY_ASK_CHECKING)
		return;

	/* The window, the lock and the other dialogs are looked at again. */
	front = key_ask_in_front(server, request);
	showing = key_ask_dialog_showing(server);
	if (!front || server->locked || showing) {
		key_ask_end(server, request, KWL_KEY_END_NOT_ALLOWED, "window");
		return;
	}

	/*
	 * The dialog opens, and the client hears that it is asked.  It counts as
	 * shown from before it opens, so that the keyboard leaves the window as it
	 * does.
	 */
	request->stage = KEY_ASK_SHOWN;
	error = kwl_key_view_open(server, request);
	if (error != 0) {
		request->stage = KEY_ASK_CHECKING;
		key_ask_end(server, request, KWL_KEY_END_FAILED, "keys");
		return;
	}

	/* Tells the client it is being asked. */
	now = kwl_milliseconds();
	printf("KWL KEYASK shown ms=%llu\n", (unsigned long long)now);
	kwl_key_ask_emit_asking(request);
}

/* A state the keys report, shown in the dialog. */
static void
key_ask_shown_state(
	struct kwl_server *server,
	struct key_ask_request *request,
	const struct kl_backend_security_key_event *event)
{
	struct kl_backend_security_key_account account;
	const char *name;
	uint64_t now;
	unsigned index;
	int error;

	/* Only a dialog that shows takes states, and only the keys' ones. */
	if (request->stage != KEY_ASK_SHOWN || event->state < KWL_KEY_STATE_WAIT || event->state > KWL_KEY_STATE_ACCOUNT)
		return;

	/* The accounts to choose from are read first. */
	if (event->state == KWL_KEY_STATE_ACCOUNT) {
		for (index = 0U;
		     index < event->accounts && index < KL_BACKEND_SECURITY_KEY_ACCOUNTS_MAX;
		     index++) {
			error = kl_backend_security_key_account_read(request->operation_engine, index, &account);
			if (error == 0)
				kwl_key_view_account(index, &account);
		}
	}

	/* A PIN asked for anew takes nothing typed before. */
	if (event->state == KL_BACKEND_SECURITY_KEY_STATE_PIN)
		kwl_key_secret_wipe();

	/* The state, with its counts and when it was taken; no number of a key, no name. */
	name = key_ask_state_name(event->state);
	now = kwl_milliseconds();
	printf("KWL KEYASK state=%s keys=%u retries=%u wrong=%d ms=%llu\n", name, event->keys, event->retries, event->wrong,
	    (unsigned long long)now);
	kwl_key_view_state(server, event->state, 0U, event->keys, event->retries, event->wrong, event->accounts);
}

/* The keys' last answer: the dialog stays to say why, or the request ends. */
static void
key_ask_done(
	struct kwl_server *server,
	struct key_ask_request *request,
	const struct kl_backend_security_key_event *event)
{
	const char *name;
	uint64_t now;
	unsigned state;
	unsigned notice;
	unsigned end;
	int typing;
	int shown;

	/* Where the answer leads. */
	shown = 0;
	if (request->stage == KEY_ASK_SHOWN)
		shown = 1;

	/* Translates the engine's end into the dialog's. */
	state = 0U;
	notice = 0U;
	end = kwl_key_state_answer(event->end, shown, &state, &notice);

	/* A screen of its own: the keys are let go of already, and the engine with them. */
	if (end == KWL_KEY_END_NONE && shown) {
		name = key_ask_state_name(state);
		now = kwl_milliseconds();
		printf("KWL KEYASK state=%s keys=0 retries=0 wrong=0 ms=%llu\n", name, (unsigned long long)now);
		kwl_key_view_state(server, state, notice, 0U, 0U, 0, 0U);
		key_ask_close_engine(request);
		return;
	}

	/* An answer cannot come before anything was shown: such a one fails. */
	if (end == KWL_KEY_END_NONE || (end == KWL_KEY_END_RESULT && !shown))
		end = KWL_KEY_END_FAILED;

	/* Ends the request with what the key said; a PIN being typed is not left to the window. */
	typing = 0;
	if (shown)
		typing = kwl_key_view_typing();

	/* The dialog goes, and the rest of the typing may be kept. */
	key_ask_end(server, request, end, "keys");
	if (typing)
		key_ask_interrupted(server, end);
}

/*
 * The dialog went while a PIN may have been typed and not by the person: the rest
 * of the typing is kept from the window (key-ask-view.c), and the person is
 * told that the request went (a time that ran out is told as it ends).
 */
static void
key_ask_interrupted(
	struct kwl_server *server,
	unsigned end)
{
	/* Keeps what is still being typed. */
	kwl_key_view_drain();

	/* Says why the screen went. */
	if (end != KWL_KEY_END_TIMED_OUT && end != KWL_KEY_END_SILENT_TIMED_OUT && end != KWL_KEY_END_RESULT)
		(void)kwl_notify_system_post(server, kl_tr("Keiland security"), kl_tr("The security key request was cancelled."), 0U, NULL);
}

/* Tells whether the request's window is the one the keyboard is in. */
static int
key_ask_in_front(
	struct kwl_server *server,
	const struct key_ask_request *request)
{
	struct kwl_object *root;

	/* The window of the keyboard's surface. */
	if (server->focus == NULL || server->focus->dead || request->surface == NULL)
		return 0;

	/* Only the window the card is on counts. */
	root = kwl_key_ask_root(server->focus);
	if (root != request->surface)
		return 0;

	/* Succeeded: it is in front. */
	return 1;
}

/* Tells whether another dialog shows. */
static int
key_ask_dialog_showing(
	struct kwl_server *server)
{
	int showing;

	/* The system dialogs, a pairing's question and the power dialog. */
	showing = kwl_system_dialog_showing();
	if (showing)
		return 1;

	/* The Bluetooth question stands over this dialog. */
	showing = kwl_bluetooth_ask_showing();
	if (showing)
		return 1;

	/* So does the power dialog. */
	showing = kwl_power_dialog_showing(server);
	if (showing)
		return 1;

	/* Succeeded: none. */
	return 0;
}

/* Tells whether what a described request says does not make sense. */
static int
key_ask_invalid(
	struct key_ask_request *request)
{
	char host[KWL_KEY_HOST_SIZE];
	unsigned https;
	unsigned top;
	int create;
	int error;

	/* The relying party and the client data are required. */
	if (request->rp_id == NULL || request->rp_id[0] == '\0')
		return 1;

	/* The client data is required. */
	if (!request->client_data_given || request->client_data_bad)
		return 1;

	/* A registration names its account and an algorithm, and has no appid. */
	create = 0;
	if (request->operation == KL_SECURITY_KEY_WIRE_OPERATION_CREATE)
		create = 1;

	/* A registration needs its account. */
	if (create &&
	    (request->user_id_size == 0U ||
	     request->user_name == NULL ||
	     request->algorithm_count == 0U))
		return 1;
	if (create && request->appid != NULL)
		return 1;

	/* The origin, and the top origin of a frame of another one. */
	error = kwl_key_origin_host(request->client_data.origin, host, sizeof(host), &https);
	if (error != 0)
		return 1;

	/* Checks the origin of the top page. */
	if (request->client_data.has_top_origin) {
		error = kwl_key_top_origin(request->client_data.top_origin, &top);
		if (error != 0)
			return 1;
	}

	/* An appid comes from an https origin only. */
	if (request->appid != NULL && !https)
		return 1;

	/* Succeeded: it makes sense; the engine checks the relying party's ID and the appid. */
	return 0;
}

/* Ends the current request because of a cause outside the keys (enum kwl_key_close). */
static void
key_ask_close_current(
	struct kwl_server *server,
	unsigned cause,
	const char *why)
{
	struct key_ask_request *current;

	/* Nothing holds the dialog's place. */
	current = key_ask_state.current;
	if (current == NULL)
		return;

	/* Looks for the next request to show. */
	key_ask_cancel(server, current, cause, why);
}

/*
 * Ends a waiting or running request because of a cause outside the keys: a
 * shown dialog says by its state whether it closes it; a request not shown
 * yet is refused, or says nothing when its client or object is gone.
 */
static void
key_ask_cancel(
	struct kwl_server *server,
	struct key_ask_request *request,
	unsigned cause,
	const char *why)
{
	unsigned state;
	unsigned end;
	int typing;

	/* A shown dialog. */
	if (request->stage == KEY_ASK_SHOWN) {
		state = kwl_key_view_state_now();
		end = kwl_key_state_close(state, cause);
		if (end == KWL_KEY_END_NONE)
			return;

		/* Ends the request with the reason; a PIN being typed is not left to the window. */
		typing = kwl_key_view_typing();
		key_ask_end(server, request, end, why);
		if (typing && cause != KWL_KEY_CLOSE_CANCEL && cause != KWL_KEY_CLOSE_LOCK)
			key_ask_interrupted(server, end);

		/* The dialog is gone. */
		return;
	}

	/* Not shown: nobody is left to tell when the client or the object is gone. */
	end = KWL_KEY_END_NOT_ALLOWED;
	if (cause == KWL_KEY_CLOSE_CLIENT_GONE ||
	    cause == KWL_KEY_CLOSE_DESTROYED ||
	    cause == KWL_KEY_CLOSE_DESTROYED_LATE)
		end = KWL_KEY_END_SILENT;
	key_ask_end(server, request, end, why);
}

/*
 * Every end of a request (enum kwl_key_end, or KEY_ASK_END_BUSY), in this
 * order: the dialog closes (and with it the PIN and the account names), the
 * client is answered, the engine is let go, a dialog that ended without
 * success is remembered against its program, and the person is told of a
 * time that ran out.
 */
static void
key_ask_end(
	struct kwl_server *server,
	struct key_ask_request *request,
	unsigned end,
	const char *why)
{
	const struct kl_backend_security_key_result *result;
	struct kwl_client *client;
	const char *name;
	uint64_t now;
	int shown;
	int current;

	/* What the request was, and the answer, which is good until the engine is closed. */
	shown = 0;
	if (request->stage == KEY_ASK_SHOWN)
		shown = 1;

	/* Remembers whether this request is the one on show. */
	current = 0;
	if (request == key_ask_state.current)
		current = 1;

	/* Takes the result to hand to the client. */
	result = NULL;
	if (end == KWL_KEY_END_RESULT && request->operation_engine != NULL)
		result = kl_backend_security_key_result(request->operation_engine);

	/*
	 * The dialog closes first.  Its place is given up before, so that the
	 * keyboard goes back to the window as it closes; not while the window or
	 * its client is going, whose surface is still the front one then: the next
	 * frame gives the keyboard where it belongs.
	 */
	if (current) {
		if (!request->surface_gone)
			key_ask_state.current = NULL;

		/* Takes the dialog down, wiping the PIN's field and the names. */
		kwl_key_view_close(server);
	}

	/* The client is answered. */
	client = request->object->client;
	key_ask_answer(request, end, shown, result);

	/* The engine is let go; its threads close the keys' nodes on their own. */
	key_ask_close_engine(request);

	/* A dialog that ended without success is not shown to its program again until the person uses its window. */
	if (shown && end != KWL_KEY_END_RESULT) {
		now = kwl_milliseconds();
		kwl_key_ask_refused_add(&key_ask_state.refusals, client->program, client->number, now);
	}

	/* The dialog's place is free. */
	if (current) {
		key_ask_state.current = NULL;
		key_ask_state.touch_asked = 0U;
	}

	/* The record stays until its object goes. */
	request->stage = KEY_ASK_ENDED;

	/* The person is told when the time ran out under the dialog. */
	if (shown && (end == KWL_KEY_END_TIMED_OUT || end == KWL_KEY_END_SILENT_TIMED_OUT))
		(void)kwl_notify_system_post(server, kl_tr("Keiland security"), kl_tr("The security key request timed out."), 0U, NULL);

	/* The end, in fixed words, and when. */
	name = key_ask_end_name(end);
	now = kwl_milliseconds();
	printf("KWL KEYASK end client=%llu end=%s why=%s ms=%llu\n", (unsigned long long)client->number, name, why,
	    (unsigned long long)now);
}

/* Sends the client what an end of a request tells it; after the dialog showed, never failed or invalid. */
static void
key_ask_answer(
	struct key_ask_request *request,
	unsigned end,
	int shown,
	const struct kl_backend_security_key_result *result)
{
	/* The reason the end has on the wire; a silent end sends nothing. */
	switch (end) {
	case KWL_KEY_END_RESULT:
		if (result != NULL)
			kwl_key_ask_emit_result(request, result);
		else
			kwl_key_ask_emit_failed(request, KL_SECURITY_KEY_WIRE_NOT_ALLOWED);

		break;
	case KWL_KEY_END_NOT_ALLOWED:
	case KWL_KEY_END_TIMED_OUT:
		kwl_key_ask_emit_failed(request, KL_SECURITY_KEY_WIRE_NOT_ALLOWED);
		break;
	case KWL_KEY_END_EXCLUDED:
		kwl_key_ask_emit_failed(request, KL_SECURITY_KEY_WIRE_EXCLUDED);
		break;
	case KWL_KEY_END_INVALID:
		if (shown)
			kwl_key_ask_emit_failed(request, KL_SECURITY_KEY_WIRE_NOT_ALLOWED);
		else
			kwl_key_ask_emit_failed(request, KL_SECURITY_KEY_WIRE_INVALID);

		break;
	case KWL_KEY_END_FAILED:
		if (shown)
			kwl_key_ask_emit_failed(request, KL_SECURITY_KEY_WIRE_NOT_ALLOWED);
		else
			kwl_key_ask_emit_failed(request, KL_SECURITY_KEY_WIRE_FAILED);

		break;
	case KEY_ASK_END_BUSY:
		kwl_key_ask_emit_failed(request, KL_SECURITY_KEY_WIRE_BUSY);
		break;
	default:
		break;
	}
}

/* Lets a request's engine operation go without waiting for its threads. */
static void
key_ask_close_engine(
	struct key_ask_request *request)
{
	/* One that runs. */
	if (request->operation_engine == NULL)
		return;

	/* Closes the engine's operation. */
	kl_backend_security_key_close(request->operation_engine);
	request->operation_engine = NULL;

	/* The keys' nodes are let go of later; the lock screen is told then. */
	key_ask_state.releasing = 1U;
}

/* The word the log has for an end. */
static const char *
key_ask_end_name(
	unsigned end)
{
	/* One word an end. */
	switch (end) {
	case KWL_KEY_END_RESULT:
		return "result";
	case KWL_KEY_END_NOT_ALLOWED:
		return "not_allowed";
	case KWL_KEY_END_TIMED_OUT:
		return "timed_out";
	case KWL_KEY_END_EXCLUDED:
		return "excluded";
	case KWL_KEY_END_INVALID:
		return "invalid";
	case KWL_KEY_END_SILENT:
		return "silent";
	case KWL_KEY_END_FAILED:
		return "failed";
	case KWL_KEY_END_SILENT_TIMED_OUT:
		return "silent_timed_out";
	case KEY_ASK_END_BUSY:
		return "busy";
	default:
		break;
	}

	/* Succeeded: an end not in the list. */
	return "unknown";
}

/* The word the log has for a state of the dialog. */
static const char *
key_ask_state_name(
	unsigned state)
{
	/* One word a state. */
	switch (state) {
	case KWL_KEY_STATE_WAIT:
		return "wait";
	case KWL_KEY_STATE_INSERT:
		return "insert";
	case KWL_KEY_STATE_NO_ACCESS:
		return "no_access";
	case KWL_KEY_STATE_TOUCH:
		return "touch";
	case KWL_KEY_STATE_PIN:
		return "pin";
	case KWL_KEY_STATE_CHECKING:
		return "checking";
	case KWL_KEY_STATE_REPLUG:
		return "replug";
	case KWL_KEY_STATE_WRONG_KEY:
		return "wrong_key";
	case KWL_KEY_STATE_ACCOUNT:
		return "account";
	case KWL_KEY_STATE_EXCLUDED:
		return "excluded";
	case KWL_KEY_STATE_NOTICE:
		return "notice";
	default:
		break;
	}

	/* Succeeded: a state not in the list. */
	return "unknown";
}
