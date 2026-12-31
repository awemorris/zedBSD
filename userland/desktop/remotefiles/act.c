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
 */

#include "userland/desktop/remotefiles/act.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most requests remembered at once, as many as the client queues. */
#define ACT_WAITING_MOST	16U

/* The room of a line of trouble. */
#define ACT_TEXT		256U

/* The file manager that shows a connected folder. */
#define ACT_FILES		"/usr/bin/files"

/* One request under way. */
struct act_wait {
	uint32_t ticket;
	enum rf_view_action action;
	char id[RF_SERVER_ID_SIZE];
};

/* What the window asked for and has not heard back about. */
struct rf_act {
	struct kl_app *app;
	struct act_wait waiting[ACT_WAITING_MOST];
	size_t count;
};

static void act_waits(struct rf_act *act, struct rf_view *view, int error, uint32_t ticket, enum rf_view_action action, const char *id);
static void act_report(struct rf_view *view, const char *id, int error);
static void act_result(struct rf_act *act, struct rf_view *view, const struct rf_client_result *result);
static void act_open_folder(struct rf_act *act, struct rf_view *view, struct rf_client *client, const char *id, struct kl_window *from);

/*
 * Makes the record of the requests.
 */
int
rf_act_open(
	struct kl_app *app,
	struct rf_act **act)
{
	struct rf_act *made;

	/* Nothing is waited for at the start. */
	made = calloc(1U, sizeof(*made));
	*act = made;
	if (made == NULL)
		return ENOMEM;
	made->app = app;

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
	/* It holds nothing else. */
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
	uint32_t ticket;
	int error;

	ticket = 0U;

	/* Each choice has its request; those of the other parts of the window come with them. */
	switch (wish->action) {
	case RF_VIEW_CONNECT:
		error = rf_client_connect(client, wish->id, 0, &ticket);
		act_waits(act, view, error, ticket, wish->action, wish->id);
		break;
	case RF_VIEW_CONNECT_GUEST:
		error = rf_client_connect(client, wish->id, 1, &ticket);
		act_waits(act, view, error, ticket, wish->action, wish->id);
		break;
	case RF_VIEW_GIVE_UP:
		error = rf_client_disconnect(client, wish->id, "now", &ticket);
		act_waits(act, view, error, ticket, wish->action, wish->id);
		break;
	case RF_VIEW_SWITCHES:
		error = rf_client_save(client, &wish->entry, &ticket);
		act_waits(act, view, error, ticket, wish->action, wish->entry.id);
		break;
	case RF_VIEW_TRY_START:
		(void)rf_client_need(client);
		break;
	case RF_VIEW_OPEN:
		act_open_folder(act, view, client, wish->id, from);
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
	/* No question is asked yet. */
	(void)act;
	(void)view;
	(void)client;
	(void)asked;
	(void)id;
}

/*
 * Takes the results the daemon sent.
 */
void
rf_act_step(
	struct rf_act *act,
	struct rf_view *view,
	struct rf_client *client,
	unsigned changed)
{
	struct rf_client_result result;
	int taken;

	/* Every result that came, whatever else changed. */
	(void)changed;
	for (;;) {
		taken = rf_client_take(client, &result);
		if (!taken)
			break;
		act_result(act, view, &result);
	}
}

/* Remembers a request that was queued, or says why it was not. */
static void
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
		return;
	}

	/* A full record forgets its oldest. */
	if (act->count >= ACT_WAITING_MOST) {
		act->count--;
		memmove(&act->waiting[0], &act->waiting[1], act->count * sizeof(act->waiting[0]));
	}
	wait = &act->waiting[act->count];
	wait->ticket = ticket;
	wait->action = action;
	(void)snprintf(wait->id, sizeof(wait->id), "%s", id);
	act->count++;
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
	const struct rf_client_result *result)
{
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

	/* A success needs no words. */
	if (result->error == 0)
		return;

	/* A disconnection already under way answers for itself. */
	if (wait.action == RF_VIEW_GIVE_UP && result->error == EALREADY)
		return;
	act_report(view, wait.id, result->error);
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
	const struct rf_client_server *servers;
	struct kl_launch_options options;
	const char *arguments[3];
	size_t count;
	size_t index;
	int same;
	int error;

	/* The server of the id, which has a folder only while it is connected. */
	servers = rf_client_servers(client, &count);
	for (index = 0U; index < count; index++) {
		same = strcmp(servers[index].entry.id, id);
		if (same == 0)
			break;
	}
	if (index >= count || servers[index].now.path[0] == '\0')
		return;

	/* Files shows it; the folder itself is never read here. */
	arguments[0] = ACT_FILES;
	arguments[1] = servers[index].now.path;
	arguments[2] = NULL;
	memset(&options, 0, sizeof(options));
	options.argv = arguments;
	options.from = from;
	error = kl_launch(act->app, &options);
	if (error != 0)
		act_report(view, id, error);
}
