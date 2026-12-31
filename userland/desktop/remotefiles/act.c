/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Carries out what was chosen in the window (act.h): requests to the daemon,
 * and opening a connected folder in Files.  Each request is remembered by
 * its ticket until its result comes, so that a failure is said in the
 * details of the server it was about.
 *
 * A disconnection asks first whether files are open, and the window asks the
 * user before it ends one that has some.  Removing a server is asked about,
 * then disconnects a server that is shown here, waits until it is not, and
 * removes it.
 *
 * The form's Connect and Save go through their steps (apply.h).  The
 * questions of those steps are answered or given up there first; the others
 * are the user's, whose answer in the card (ask.h) is sent from here.  Once
 * the connection a form asked for is made or fails, the password the form
 * held is wiped.
 */

#include "userland/desktop/remotefiles/act.h"

#include "userland/desktop/remotefiles/apply.h"
#include "userland/desktop/remotefiles/ask.h"
#include "userland/desktop/remotefiles/form.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The most requests remembered at once, as many as the client queues. */
#define ACT_WAITING_MOST	16U

/* The room of a line of trouble. */
#define ACT_TEXT		256U

/* How many answered questions are remembered, and how long a form's connection is watched. */
#define ACT_ANSWERED		16U
#define ACT_CONNECTING_MS	300000

/* The file manager that shows a connected folder. */
#define ACT_FILES		"/usr/bin/files"

/*
 * One request under way; a disconnection may have asked about open files
 * first ("ask"), and may be the first step of a removal.
 */
struct act_wait {
	uint32_t ticket;
	enum rf_view_action action;
	char id[RF_SERVER_ID_SIZE];
	int asks;
	int removes;
};

/*
 * What the window asked for and has not heard back about; the disconnection
 * whose open files the user is asked about, and whether it was for a removal;
 * and the server to remove once it is not shown here any more ("" for none).
 * Also the way of the form's Connect or Save, the questions answered or given
 * up already, and the server whose connection a form asked for and is watched
 * ("" for none): whether it was seen under way, whether it stood at a failure
 * before, and since when.
 */
struct rf_act {
	struct kl_app *app;
	struct act_wait waiting[ACT_WAITING_MOST];
	size_t count;
	char busy_id[RF_SERVER_ID_SIZE];
	int busy_removes;
	char leaving_id[RF_SERVER_ID_SIZE];
	struct rf_apply *apply;
	int connects;
	uint32_t answered[ACT_ANSWERED];
	size_t answered_next;
	char connecting_id[RF_SERVER_ID_SIZE];
	int connecting_seen;
	int connecting_failed_before;
	int64_t connecting_ms;
};

static struct act_wait *act_waits(struct rf_act *act, struct rf_view *view, int error, uint32_t ticket, enum rf_view_action action, const char *id);
static void act_report(struct rf_view *view, const char *id, int error);
static void act_result(struct rf_act *act, struct rf_view *view, struct rf_client *client, const struct rf_client_result *result);
static void act_disconnected(struct rf_act *act, struct rf_view *view, struct rf_client *client, const struct act_wait *wait, const struct rf_client_result *result);
static void act_disconnect(struct rf_act *act, struct rf_view *view, struct rf_client *client, const char *id, const char *how, int removes);
static void act_remove(struct rf_act *act, struct rf_view *view, struct rf_client *client, const char *id);
static void act_leaving(struct rf_act *act, struct rf_view *view, struct rf_client *client);
static const struct rf_client_server *act_find(struct rf_client *client, const char *id);
static void act_open_folder(struct rf_act *act, struct rf_view *view, struct rf_client *client, const char *id, struct kl_window *from);
static void act_form(struct rf_act *act, struct rf_view *view, struct rf_client *client, const struct rf_view_wish *wish, int connect);
static void act_answer(struct rf_act *act, struct rf_view *view, struct rf_client *client, uint32_t number);
static void act_refuse(struct rf_act *act, struct rf_view *view, struct rf_client *client, uint32_t number);
static void act_give_up(struct rf_act *act, struct rf_client *client, const char *id);
static void act_applied(struct rf_act *act, struct rf_view *view, struct rf_client *client, int step, const struct rf_client_result *failed, const char *id);
static void act_close_form(struct rf_view *view, const char *id);
static void act_questions(struct rf_act *act, struct rf_view *view, struct rf_client *client);
static int act_answered(const struct rf_act *act, uint32_t number);
static void act_remember(struct rf_act *act, struct rf_view *view, uint32_t number);
static void act_connecting(struct rf_act *act, struct rf_client *client);
static int64_t act_now_ms(void);

/*
 * Makes the record of the requests.
 */
int
rf_act_open(
	struct kl_app *app,
	struct rf_act **act)
{
	struct rf_act *made;
	int error;

	/* Nothing is waited for at the start. */
	*act = NULL;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->app = app;

	/* The way of the form. */
	error = rf_apply_open(&made->apply);
	if (error != 0) {
		free(made);
		return error;
	}
	*act = made;

	/* Succeeded. */
	return 0;
}

/*
 * Lets go of the record.
 */
void
rf_act_close(
	struct rf_act *act)
{
	/* Nothing was made. */
	if (act == NULL)
		return;

	/* The way of the form wipes its secrets. */
	rf_apply_close(act->apply);
	free(act);
}

/*
 * Carries out what was chosen.
 */
void
rf_act_do(
	struct rf_act *act,
	struct rf_view *view,
	struct rf_client *client,
	const struct rf_view_wish *wish,
	struct kl_window *from)
{
	const struct rf_client_server *server;
	uint32_t ticket;
	int error;

	ticket = 0U;

	/* Each choice has its request; those of the other parts of the window come with them. */
	switch (wish->action) {
	case RF_VIEW_CONNECT:
		error = rf_client_connect(client, wish->id, 0, &ticket);
		(void)act_waits(act, view, error, ticket, wish->action, wish->id);
		break;
	case RF_VIEW_CONNECT_GUEST:
		error = rf_client_connect(client, wish->id, 1, &ticket);
		(void)act_waits(act, view, error, ticket, wish->action, wish->id);
		break;
	case RF_VIEW_GIVE_UP:
		act_give_up(act, client, wish->id);
		error = rf_client_disconnect(client, wish->id, "now", &ticket);
		(void)act_waits(act, view, error, ticket, wish->action, wish->id);
		break;
	case RF_VIEW_SWITCHES:
		error = rf_client_save(client, &wish->entry, &ticket);
		(void)act_waits(act, view, error, ticket, wish->action, wish->entry.id);
		break;
	case RF_VIEW_DISCONNECT:
		act_give_up(act, client, wish->id);
		act_disconnect(act, view, client, wish->id, "ask", 0);
		break;
	case RF_VIEW_REMOVE:
		/* The user is asked first. */
		act_give_up(act, client, wish->id);
		server = act_find(client, wish->id);
		if (server != NULL)
			rf_view_ask(view, RF_VIEW_ASKS_REMOVE, wish->id, server->entry.name, 0U);
		break;
	case RF_VIEW_TRY_START:
		(void)rf_client_need(client);
		break;
	case RF_VIEW_OPEN:
		act_open_folder(act, view, client, wish->id, from);
		break;
	case RF_VIEW_FORM_SAVE:
		act_form(act, view, client, wish, 0);
		break;
	case RF_VIEW_FORM_CONNECT:
		act_form(act, view, client, wish, 1);
		break;
	case RF_VIEW_FORM_STOP:
		rf_apply_stop(act->apply, client);
		rf_form_busy(rf_view_form(view), 0);
		break;
	case RF_VIEW_ANSWER:
		act_answer(act, view, client, wish->question);
		break;
	case RF_VIEW_REFUSE:
		act_refuse(act, view, client, wish->question);
		break;
	default:
		break;
	}
}

/*
 * Carries out what the user agreed to in a question.
 */
void
rf_act_sure(
	struct rf_act *act,
	struct rf_view *view,
	struct rf_client *client,
	enum rf_view_asking asked,
	const char *id)
{
	const struct rf_client_server *server;
	int removes;
	int shown;
	int same;

	/* A server that left the list meanwhile needs nothing more. */
	server = act_find(client, id);
	if (server == NULL)
		return;

	/* Ending a connection with files open. */
	if (asked == RF_VIEW_ASKS_BUSY) {
		removes = 0;
		same = strcmp(act->busy_id, id);
		if (same == 0)
			removes = act->busy_removes;
		act_disconnect(act, view, client, id, "now", removes);
		return;
	}
	if (asked != RF_VIEW_ASKS_REMOVE)
		return;

	/* One shown here is disconnected first, then removed. */
	shown = 0;
	same = strcmp(server->now.phase, "connected");
	if (same == 0)
		shown = 1;
	if (server->now.path[0] != '\0')
		shown = 1;
	if (shown) {
		act_disconnect(act, view, client, id, "ask", 1);
		return;
	}
	act_remove(act, view, client, id);
}

/*
 * Takes the results the daemon sent and the questions it holds, and watches
 * the connection a form asked for.
 */
void
rf_act_step(
	struct rf_act *act,
	struct rf_view *view,
	struct rf_client *client,
	unsigned changed)
{
	struct rf_client_result result;
	struct rf_client_result failed;
	char id[RF_SERVER_ID_SIZE];
	int taken;
	int step;

	/* Every result that came, whatever else changed; the form's steps first. */
	(void)changed;
	for (;;) {
		taken = rf_client_take(client, &result);
		if (!taken)
			break;
		step = rf_apply_result(act->apply, client, &result, &failed, id);
		if (step == 0) {
			act_result(act, view, client, &result);
		} else {
			act_applied(act, view, client, step, &failed, id);
		}
	}

	/* The questions, and the connection a form asked for. */
	act_questions(act, view, client);
	act_connecting(act, client);

	/* A removal waits for its server to be gone from here. */
	act_leaving(act, view, client);
}

/* Remembers a request that was queued and gives its record, or says why it was not and gives NULL. */
static struct act_wait *
act_waits(
	struct rf_act *act,
	struct rf_view *view,
	int error,
	uint32_t ticket,
	enum rf_view_action action,
	const char *id)
{
	struct act_wait *wait;

	/* A request the client did not take failed already. */
	if (error != 0) {
		act_report(view, id, error);
		return NULL;
	}

	/* A full record forgets its oldest. */
	if (act->count >= ACT_WAITING_MOST) {
		act->count--;
		memmove(&act->waiting[0], &act->waiting[1], act->count * sizeof(act->waiting[0]));
	}
	wait = &act->waiting[act->count];
	memset(wait, 0, sizeof(*wait));
	wait->ticket = ticket;
	wait->action = action;
	(void)snprintf(wait->id, sizeof(wait->id), "%s", id);
	act->count++;

	/* Succeeded: the caller may add what the request is for. */
	return wait;
}

/* Says in the details of a server what an error means. */
static void
act_report(
	struct rf_view *view,
	const char *id,
	int error)
{
	char text[ACT_TEXT];
	const char *reason;

	/* The daemon that did not come. */
	if (error == ETIMEDOUT) {
		rf_view_say(view, id, kl_tr("Remote Files did not start."));
		return;
	}

	/* Every other one with the system's words. */
	reason = strerror(error);
	(void)kl_tr_format(text, sizeof(text), kl_tr("It could not be done: {1}"), reason, (const char *)NULL);
	rf_view_say(view, id, text);
}

/* Takes one result: a failure is said, a success needs no words. */
static void
act_result(
	struct rf_act *act,
	struct rf_view *view,
	struct rf_client *client,
	const struct rf_client_result *result)
{
	const struct rf_client_server *server;
	struct act_wait wait;
	size_t index;
	size_t after;

	/* The request it answers, among those waited for. */
	for (index = 0U; index < act->count; index++) {
		if (act->waiting[index].ticket == result->ticket)
			break;
	}
	if (index >= act->count)
		return;
	wait = act->waiting[index];
	after = act->count - index - 1U;
	memmove(&act->waiting[index], &act->waiting[index + 1U], after * sizeof(act->waiting[0]));
	act->count--;

	/* A disconnection has steps of its own after it. */
	if (wait.action == RF_VIEW_DISCONNECT) {
		act_disconnected(act, view, client, &wait, result);
		return;
	}

	/* A success needs no words. */
	if (result->error == 0)
		return;

	/* A disconnection already under way answers for itself. */
	if (wait.action == RF_VIEW_GIVE_UP && result->error == EALREADY)
		return;

	/* A server removed meanwhile is not spoken of. */
	server = act_find(client, wait.id);
	if (server == NULL && wait.action == RF_VIEW_REMOVE)
		return;
	act_report(view, wait.id, result->error);
}

/*
 * Takes what a disconnection came to: files open are asked about, a removal
 * goes on, and one already under way answers for itself.
 */
static void
act_disconnected(
	struct rf_act *act,
	struct rf_view *view,
	struct rf_client *client,
	const struct act_wait *wait,
	const struct rf_client_result *result)
{
	const struct rf_client_server *server;
	size_t index;
	int same;

	/* A server removed meanwhile needs nothing more. */
	server = act_find(client, wait->id);
	if (server == NULL)
		return;

	/* One already under way: its result carries the removal on. */
	if (result->error == EALREADY) {
		if (!wait->removes)
			return;
		for (index = 0U; index < act->count; index++) {
			same = strcmp(act->waiting[index].id, wait->id);
			if (same != 0 || act->waiting[index].action != RF_VIEW_DISCONNECT)
				continue;
			act->waiting[index].removes = 1;
			return;
		}
		(void)snprintf(act->leaving_id, sizeof(act->leaving_id), "%s", wait->id);
		return;
	}

	/* One that a later "now" took the place of says nothing. */
	if (result->error == ECANCELED && wait->asks)
		return;
	if (result->error != 0) {
		act_report(view, wait->id, result->error);
		return;
	}

	/* Files are open, so it was not made: the user decides. */
	if (wait->asks && result->busy != 0U) {
		(void)snprintf(act->busy_id, sizeof(act->busy_id), "%s", wait->id);
		act->busy_removes = wait->removes;
		rf_view_ask(view, RF_VIEW_ASKS_BUSY, wait->id, server->entry.name, result->busy);
		return;
	}

	/* A removal goes on once the server is not shown here. */
	if (wait->removes)
		(void)snprintf(act->leaving_id, sizeof(act->leaving_id), "%s", wait->id);
}

/* Asks to end a server's connection; removes says that the server is removed after it. */
static void
act_disconnect(
	struct rf_act *act,
	struct rf_view *view,
	struct rf_client *client,
	const char *id,
	const char *how,
	int removes)
{
	struct act_wait *wait;
	uint32_t ticket;
	int same;
	int error;

	ticket = 0U;
	error = rf_client_disconnect(client, id, how, &ticket);
	wait = act_waits(act, view, error, ticket, RF_VIEW_DISCONNECT, id);
	if (wait == NULL)
		return;

	/* What the result is to do. */
	same = strcmp(how, "ask");
	if (same == 0)
		wait->asks = 1;
	wait->removes = removes;
}

/* Asks to remove a server's registration. */
static void
act_remove(
	struct rf_act *act,
	struct rf_view *view,
	struct rf_client *client,
	const char *id)
{
	uint32_t ticket;
	int error;

	ticket = 0U;
	error = rf_client_remove(client, id, 0, &ticket);
	(void)act_waits(act, view, error, ticket, RF_VIEW_REMOVE, id);
}

/*
 * Removes the server that waits for its disconnection, once it is not shown
 * here; the daemon refuses to remove one that is.
 */
static void
act_leaving(
	struct rf_act *act,
	struct rf_view *view,
	struct rf_client *client)
{
	const struct rf_client_server *server;
	char id[RF_SERVER_ID_SIZE];
	int same;

	/* Nothing waits. */
	if (act->leaving_id[0] == '\0')
		return;

	/* One gone already needs nothing. */
	server = act_find(client, act->leaving_id);
	if (server == NULL) {
		act->leaving_id[0] = '\0';
		return;
	}

	/* Still shown here: it waits. */
	same = strcmp(server->now.phase, "connected");
	if (same == 0 || server->now.path[0] != '\0')
		return;
	(void)snprintf(id, sizeof(id), "%s", act->leaving_id);
	act->leaving_id[0] = '\0';
	act_remove(act, view, client, id);
}

/* Finds the server of an id, or NULL. */
static const struct rf_client_server *
act_find(
	struct rf_client *client,
	const char *id)
{
	const struct rf_client_server *servers;
	size_t count;
	size_t index;
	int same;

	/* Every one the client knows. */
	servers = rf_client_servers(client, &count);
	for (index = 0U; index < count; index++) {
		same = strcmp(servers[index].entry.id, id);
		if (same == 0)
			return &servers[index];
	}

	/* Succeeded: none has it. */
	return NULL;
}

/* Starts Files on the folder a connected server is shown as. */
static void
act_open_folder(
	struct rf_act *act,
	struct rf_view *view,
	struct rf_client *client,
	const char *id,
	struct kl_window *from)
{
	const struct rf_client_server *server;
	struct kl_launch_options options;
	const char *arguments[3];
	int error;

	/* The server of the id, which has a folder only while it is connected. */
	server = act_find(client, id);
	if (server == NULL || server->now.path[0] == '\0')
		return;

	/* Files shows it; the folder itself is never read here. */
	arguments[0] = ACT_FILES;
	arguments[1] = server->now.path;
	arguments[2] = NULL;
	memset(&options, 0, sizeof(options));
	options.argv = arguments;
	options.from = from;
	error = kl_launch(act->app, &options);
	if (error != 0)
		act_report(view, id, error);
}

/* Starts the form's Connect or Save with its password, wiping the copy taken. */
static void
act_form(
	struct rf_act *act,
	struct rf_view *view,
	struct rf_client *client,
	const struct rf_view_wish *wish,
	int connect)
{
	struct rf_form *form;
	struct rf_client_result failed;
	char password[KL_FIELD_MAX];
	const char *given;
	int typed;
	int tested;
	int error;

	/* What the form holds: the password, and whether a test listed the folders already. */
	form = rf_view_form(view);
	typed = rf_form_take_password(form, password, sizeof(password));
	tested = rf_form_signed_in(form);
	given = NULL;
	if (typed)
		given = password;
	act->connecting_id[0] = '\0';
	error = rf_apply_start(act->apply, client, &wish->entry, given, connect, tested);
	explicit_bzero(password, sizeof(password));

	/* A first request not taken is said at the form. */
	if (error != 0) {
		memset(&failed, 0, sizeof(failed));
		failed.error = error;
		rf_form_failed(form, &failed);
		return;
	}
	act->connects = connect;
	rf_form_busy(form, 1);
}

/* Sends what was typed into the card of a question. */
static void
act_answer(
	struct rf_act *act,
	struct rf_view *view,
	struct rf_client *client,
	uint32_t number)
{
	const struct rf_client_question *questions;
	struct rf_client_question question;
	struct rf_ask *card;
	const char *secret;
	size_t count;
	size_t index;
	int error;

	/* The question, which may have gone meanwhile. */
	card = rf_view_card(view);
	questions = rf_client_questions(client, &count);
	for (index = 0U; index < count; index++) {
		if (questions[index].number == number)
			break;
	}
	if (index >= count) {
		rf_ask_wipe(card);
		return;
	}
	question = questions[index];

	/* A new key is accepted without a secret; a test's answer serves the connection after it too. */
	secret = NULL;
	if (question.kind != RF_ASK_NEW_KEY) {
		secret = rf_ask_secret(card);
		rf_apply_typed(act->apply, &question, secret);
	}
	error = rf_client_answer(client, number, NULL, secret, question.remember);
	rf_ask_wipe(card);

	/* Answered, or gone already; one not sent is asked again when the daemon is back. */
	if (error == 0 || error == ENOENT) {
		act_remember(act, view, number);
	} else if (error != ENOTCONN) {
		act_report(view, question.id, error);
	}
}

/* Gives up the question of a card. */
static void
act_refuse(
	struct rf_act *act,
	struct rf_view *view,
	struct rf_client *client,
	uint32_t number)
{
	/* What was typed goes with it. */
	(void)rf_client_cancel(client, number);
	rf_ask_wipe(rf_view_card(view));
	act_remember(act, view, number);
}

/* Stops watching and answering for a connection the user ends. */
static void
act_give_up(
	struct rf_act *act,
	struct rf_client *client,
	const char *id)
{
	int same;

	/* Only the one a form asked for. */
	same = strcmp(act->connecting_id, id);
	if (same != 0 || act->connecting_id[0] == '\0')
		return;
	act->connecting_id[0] = '\0';
	rf_apply_stop(act->apply, client);
}

/* Shows what a step of the form's Connect or Save came to. */
static void
act_applied(
	struct rf_act *act,
	struct rf_view *view,
	struct rf_client *client,
	int step,
	const struct rf_client_result *failed,
	const char *id)
{
	const struct rf_client_share *shares;
	const struct rf_client_server *server;
	size_t count;
	int more;
	int same;

	/* The shared folders a test listed, for the user to choose one. */
	if (step == 4) {
		shares = rf_client_shares(client, &count, &more);
		rf_form_shares(rf_view_form(view), shares, count, more);
		return;
	}

	/* A failure is said at the form, or, once the server was saved, in its details. */
	if (step == 2) {
		if (id[0] == '\0') {
			rf_form_failed(rf_view_form(view), failed);
			return;
		}
		act_close_form(view, id);
		act_report(view, id, failed->error);
		return;
	}
	if (step != 3)
		return;

	/* Saved: its details, and the connection watched when one was asked for. */
	act_close_form(view, id);
	if (!act->connects)
		return;
	(void)snprintf(act->connecting_id, sizeof(act->connecting_id), "%s", id);
	act->connecting_seen = 0;
	act->connecting_failed_before = 0;
	server = act_find(client, id);
	if (server != NULL) {
		same = strcmp(server->now.phase, "failed");
		if (same == 0)
			act->connecting_failed_before = 1;
	}
	act->connecting_ms = act_now_ms();
}

/* Leaves the form, which is saved, for the details of its server. */
static void
act_close_form(
	struct rf_view *view,
	const char *id)
{
	/*
	 * A form reset has nothing to lose, so it goes without the question about
	 * changes; the new one's place is left for the server's.
	 */
	rf_form_show(rf_view_form(view), NULL);
	rf_view_show_new(view);
	rf_view_show(view, id);
}

/* Lets the form's steps answer what they can; from the last, as an answer may take one out of the list. */
static void
act_questions(
	struct rf_act *act,
	struct rf_view *view,
	struct rf_client *client)
{
	const struct rf_client_question *questions;
	struct rf_client_question question;
	size_t count;
	size_t index;
	int known;
	int handled;

	(void)rf_client_questions(client, &count);
	for (index = count; index > 0U; index--) {
		questions = rf_client_questions(client, &count);
		if (index > count)
			continue;
		question = questions[index - 1U];
		known = act_answered(act, question.number);
		if (known)
			continue;
		handled = rf_apply_question(act->apply, client, &question);
		if (handled)
			act_remember(act, view, question.number);
	}
}

/* Tells whether a question was answered or given up already. */
static int
act_answered(
	const struct rf_act *act,
	uint32_t number)
{
	size_t index;

	/* Numbers start at 1, so an empty place matches none. */
	for (index = 0U; index < ACT_ANSWERED; index++) {
		if (act->answered[index] == number)
			return 1;
	}

	/* Succeeded: it still waits. */
	return 0;
}

/* Keeps a question from being answered or shown again. */
static void
act_remember(
	struct rf_act *act,
	struct rf_view *view,
	uint32_t number)
{
	act->answered[act->answered_next] = number;
	act->answered_next = (act->answered_next + 1U) % ACT_ANSWERED;
	rf_view_answered(view, number);
}

/*
 * Ends the form's way once its connection is made, fails or is given up, so
 * that its password is wiped.
 */
static void
act_connecting(
	struct rf_act *act,
	struct rf_client *client)
{
	const struct rf_client_server *server;
	const char *phase;
	int64_t waited;
	int done;
	int under;
	int failed;
	int connected;
	int same;

	/* Nothing is watched. */
	if (act->connecting_id[0] == '\0')
		return;

	/* Where the connection stands; a saved server may not be in the list yet. */
	under = 0;
	failed = 0;
	connected = 0;
	phase = "";
	server = act_find(client, act->connecting_id);
	if (server != NULL)
		phase = server->now.phase;
	same = strcmp(phase, "connecting");
	if (same == 0)
		under = 1;
	same = strcmp(phase, "question");
	if (same == 0)
		under = 1;
	same = strcmp(phase, "failed");
	if (same == 0)
		failed = 1;
	same = strcmp(phase, "connected");
	if (same == 0)
		connected = 1;

	/* Made, failed after it was tried, ended otherwise, or too long ago. */
	done = 0;
	if (connected)
		done = 1;
	if (under) {
		act->connecting_seen = 1;
	} else if (failed && (act->connecting_seen || !act->connecting_failed_before)) {
		done = 1;
	} else if (act->connecting_seen) {
		done = 1;
	}
	waited = act_now_ms() - act->connecting_ms;
	if (waited > ACT_CONNECTING_MS)
		done = 1;
	if (!done)
		return;
	act->connecting_id[0] = '\0';
	rf_apply_stop(act->apply, client);
}

/* Gives the monotonic clock in milliseconds. */
static int64_t
act_now_ms(void)
{
	struct timespec now;
	int64_t ms;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	ms = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;

	/* Succeeded: the time since a fixed point. */
	return ms;
}
