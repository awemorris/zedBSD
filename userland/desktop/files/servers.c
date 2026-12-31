/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The servers of Remote Files in the sidebar: follows its daemon through
 * libonline's ol_watch, keeps the registrations it tells (mounted or not)
 * with how each connection is, and puts the mounted ones into the table of
 * mounts (mounts.c) before the sidebar is filled, so that nothing asks their
 * file systems.
 *
 * A row's requests to the daemon come through app->server_act: a server not
 * mounted is connected and its folder opened once it is there, only while the
 * user still looks where it was asked; a disconnection asks, and is left to
 * Remote Files' window when changes are not on the server.
 *
 * cloud.c's begin, tick and end call this part; it has a watch of its own so
 * that the cloud drives and the servers do not hold each other back.
 */

#include "files.h"
#include "mounts.h"
#include "userland/desktop/paths.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The control requests: where every registration is, or is to be, mounted; connecting and disconnecting one. */
#define SERVERS_OP_MOUNTS	(OL_OP_KIND_BASE + 2U)
#define SERVERS_OP_CONNECT	(OL_OP_KIND_BASE + 17U)
#define SERVERS_OP_DISCONNECT	(OL_OP_KIND_BASE + 18U)

/* The window of Remote Files. */
#define SERVERS_WINDOW		KEILAND_BINDIR "/remotefiles"

/* Files' part of the servers of Remote Files; only the window's thread uses it, but for the wake. */
struct fm_servers {
	struct ol_watch *watch;		/* NULL when it could not be opened */
	struct ol_status status;	/* the last told */
	struct fm_server_place places[FM_SERVER_PLACES];
	size_t count;
	uint32_t mounts_req;		/* the MOUNTS that waits, 0 for none */
	uint32_t ask_req;		/* the CONNECT or DISCONNECT that waits, 0 for none */
	int ask_leaves;			/* that one is a DISCONNECT */
	char wanted[33];		/* the registration to open once it is mounted, "" for none */
	const struct fm_tab *wanted_tab;	/* the tab it was asked in; compared, never read */
	int wanted_step;		/* that tab's step of history */
	struct fm_location wanted_location;	/* and its place: a full history moves on without a new step */
};

static void servers_notify(void *context);
static void servers_status_take(struct fm_app *app, struct fm_servers *servers, const struct ol_status *status);
static void servers_ask_mounts(struct fm_servers *servers);
static void servers_parse(struct fm_app *app, struct fm_servers *servers, const char *json);
static int servers_entry(struct mj_value *entry, struct fm_server_place *place);
static int servers_text(struct mj_value *entry, const char *key, char *text, size_t size);
static int servers_apply(const struct ol_status *status, struct fm_server_place *places, size_t count);
static void servers_state(const struct ol_status_account *account, struct fm_server_place *place);
static void servers_publish(struct fm_app *app, struct fm_servers *servers);
static void servers_act(struct fm_app *app, int index, unsigned act);
static void servers_open(struct fm_app *app, struct fm_servers *servers, const struct fm_server_place *place);
static void servers_disconnect(struct fm_app *app, struct fm_servers *servers, const struct fm_server_place *place);
static int servers_ask(struct fm_app *app, struct fm_servers *servers, const char *account, unsigned op);
static void servers_reply(struct fm_app *app, struct fm_servers *servers, const char *json);
static void servers_want(struct fm_app *app, struct fm_servers *servers);
static void servers_go(struct fm_app *app, const struct fm_server_place *place);
static void servers_window(struct fm_app *app);
static void servers_failure(struct fm_app *app, int error);

/*
 * Starts watching Remote Files' daemon.  Without it, or without the room,
 * Files works on with no Servers group.
 */
void
fm_servers_begin(
	struct fm_app *app)
{
	static const char *const kinds[] = { "remote" };
	struct fm_servers *servers;
	int error;

	/* The part of this window. */
	servers = calloc(1, sizeof(*servers));
	app->servers = servers;
	if (servers == NULL)
		return;
	app->server_act = servers_act;

	/* The watch on a thread of its own, which tries again while the daemon is away. */
	error = ol_watch_open(kinds, 1U, "files", servers_notify, app, &servers->watch);
	if (error != 0)
		servers->watch = NULL;
}

/*
 * Takes what the daemon told since the last tick: its status and the answers
 * to the lists asked for.  Never waits.
 */
void
fm_servers_tick(
	struct fm_app *app)
{
	struct fm_servers *servers;
	struct ol_status status;
	char account[33];
	char *answer;
	uint32_t request;
	size_t kind;
	int changed;
	int got;

	/* Nothing to take without a watch. */
	if (app == NULL || app->servers == NULL || app->servers->watch == NULL)
		return;
	servers = app->servers;

	/* The daemon's connection and status. */
	changed = ol_watch_get(servers->watch, 0U, &status);
	if (changed != 0)
		servers_status_take(app, servers, &status);

	/* Changes of its store tell nothing the status does not; they are taken so that they do not pile up. */
	for (;;) {
		got = ol_watch_store_changed(servers->watch, 0U, account);
		if (got == 0)
			break;
	}

	/* The answers; only the newest list asked for, and the newest request of a row, count. */
	for (;;) {
		got = ol_watch_answer(servers->watch, &kind, &request, &answer);
		if (got == 0)
			break;
		if (servers->mounts_req != 0U && request == servers->mounts_req) {
			servers->mounts_req = 0U;
			servers_parse(app, servers, answer);
		} else if (servers->ask_req != 0U && request == servers->ask_req) {
			servers->ask_req = 0U;
			servers_reply(app, servers, answer);
		}

		free(answer);
	}

	/* A folder waited for is opened once it is there. */
	servers_want(app, servers);
}

/*
 * Stops watching and forgets the servers in the table of mounts.
 */
void
fm_servers_end(
	struct fm_app *app)
{
	struct fm_servers *servers;

	/* Nothing to release. */
	if (app == NULL || app->servers == NULL)
		return;
	servers = app->servers;

	/* Stops the watch's thread before its data goes. */
	if (servers->watch != NULL)
		ol_watch_close(servers->watch);

	/* No row can ask any more. */
	app->server_act = NULL;

	/* No server is mounted as far as this window knows. */
	fm_mounts_set_servers(NULL, 0U);
	free(servers);
	app->servers = NULL;
}

/* Wakes the window's loop when the watch's thread has something. */
static void
servers_notify(
	void *context)
{
	struct fm_app *app;

	/* The window's own wake, when it gave one. */
	app = context;
	if (app != NULL && app->cloud_wake != NULL)
		app->cloud_wake(app->cloud_wake_context);
}

/* Takes a status: without the daemon the rows go; with it their marks follow and the list is asked again. */
static void
servers_status_take(
	struct fm_app *app,
	struct fm_servers *servers,
	const struct ol_status *status)
{
	int changed;

	/* The last status, which the list's next answer is marked by. */
	servers->status = *status;

	/* A daemon that is gone takes its registrations with it. */
	if (status->running == 0) {
		servers->count = 0U;
		servers->mounts_req = 0U;
		servers_publish(app, servers);
		return;
	}

	/* The rows' marks follow the status before the list answers. */
	changed = servers_apply(&servers->status, servers->places, servers->count);
	if (changed != 0)
		servers_publish(app, servers);

	/* What is mounted may have changed with it. */
	servers_ask_mounts(servers);
}

/* Asks for the list of mounts; an answer still on its way is superseded by this one. */
static void
servers_ask_mounts(
	struct fm_servers *servers)
{
	uint32_t request;
	int error;

	/* The request the answer is matched by; one that cannot be sent waits for the next status. */
	servers->mounts_req = 0U;
	request = 0U;
	error = ol_watch_send(servers->watch, 0U, SERVERS_OP_MOUNTS, "{}", &request);
	if (error == 0)
		servers->mounts_req = request;
}

/*
 * Puts the daemon's list of mounts in place of the one kept, when it differs.
 * An error or a text that is not the list keeps the last one.
 */
static void
servers_parse(
	struct fm_app *app,
	struct fm_servers *servers,
	const char *json)
{
	struct mj_value *root;
	struct mj_value *list;
	struct mj_value *entry;
	struct fm_server_place *fresh;
	int64_t failure;
	size_t length;
	size_t count;
	int usable;
	int refused;
	int differs;
	int error;

	/* The answer's tree. */
	root = NULL;
	length = strlen(json);
	error = ol_json_parse(json, length, &root);
	if (error != 0)
		return;

	/* A failure the daemon reports, or a shape that is not the list, keeps the last one. */
	refused = 0;
	list = NULL;
	if (root->type == MJ_OBJECT) {
		failure = 0;
		error = ol_json_integer(root, "error", &failure);
		if (error == 0 && failure != 0)
			refused = 1;
		list = ol_json_array(root, "mounts");
	}

	if (refused != 0 || list == NULL) {
		mj_free(root);
		return;
	}

	/* The new list, on the heap as it is large. */
	fresh = calloc(FM_SERVER_PLACES, sizeof(*fresh));
	if (fresh == NULL) {
		mj_free(root);
		return;
	}

	/* Each entry that a row can be made of, up to as many as may be registered. */
	count = 0U;
	for (entry = list->child; entry != NULL && count < FM_SERVER_PLACES; entry = entry->next) {
		usable = servers_entry(entry, &fresh[count]);
		if (usable != 0) {
			count++;
		} else {
			memset(&fresh[count], 0, sizeof(fresh[count]));
		}
	}

	/* The answer's tree is read. */
	mj_free(root);

	/* Marked by the last status, then compared with the list kept. */
	(void)servers_apply(&servers->status, fresh, count);
	differs = 1;
	if (count == servers->count)
		differs = memcmp(fresh, servers->places, count * sizeof(fresh[0]));
	if (differs == 0) {
		free(fresh);
		return;
	}

	/* The list changed: it is kept and shown. */
	memcpy(servers->places, fresh, count * sizeof(fresh[0]));
	servers->count = count;
	free(fresh);
	servers_publish(app, servers);
}

/*
 * Reads one registration of the list into a zeroed place: 1 when it has a
 * registration, a name and an absolute path that fit, else 0.  A registration
 * the daemon did not call mounted or writable is neither.
 */
static int
servers_entry(
	struct mj_value *entry,
	struct fm_server_place *place)
{
	int kept;
	int value;
	int error;

	/* Only an object is a registration. */
	if (entry->type != MJ_OBJECT)
		return 0;

	/* Its registration. */
	kept = servers_text(entry, "account", place->account, sizeof(place->account));
	if (kept == 0)
		return 0;

	/* The name it is shown by. */
	kept = servers_text(entry, "name", place->name, sizeof(place->name));
	if (kept == 0)
		return 0;

	/* Where it is mounted or is to be. */
	kept = servers_text(entry, "path", place->path, sizeof(place->path));
	if (kept == 0)
		return 0;

	/* A relative path names no folder to show. */
	if (place->path[0] != '/')
		return 0;

	/* Mounted, and taking changes, only when told so. */
	value = 0;
	error = ol_json_boolean(entry, "mounted", &value);
	if (error == 0 && value != 0)
		place->mounted = 1;

	/* Changes are taken only when the daemon says so. */
	value = 0;
	error = ol_json_boolean(entry, "writable", &value);
	if (error == 0 && value != 0)
		place->writable = 1;

	/* Succeeded: the registration can be shown. */
	return 1;
}

/* Copies a member's text into a field: 1 when it is there, not empty and fits whole. */
static int
servers_text(
	struct mj_value *entry,
	const char *key,
	char *text,
	size_t size)
{
	const char *told;
	size_t length;

	/* The member, which may be missing or no string. */
	told = ol_json_text(entry, key);
	if (told == NULL)
		return 0;

	/* A name that is empty or would be cut is not used. */
	length = strlen(told);
	if (length == 0U || length >= size)
		return 0;
	memcpy(text, told, length + 1U);

	/* Succeeded: the whole text is kept. */
	return 1;
}

/* Marks each place by its account in the status; 1 when a phase, mark or quiet changed. */
static int
servers_apply(
	const struct ol_status *status,
	struct fm_server_place *places,
	size_t count)
{
	const struct ol_status_account *account;
	struct fm_server_place *place;
	char phase[sizeof(places->phase)];
	unsigned mark;
	size_t index;
	size_t at;
	int quiet;
	int match;
	int changed;

	/* Each registration against its own account. */
	changed = 0;
	for (index = 0U; index < count; index++) {
		place = &places[index];
		account = NULL;
		for (at = 0U; at < status->count && account == NULL; at++) {
			match = strcmp(status->accounts[at].id, place->account);
			if (match == 0)
				account = &status->accounts[at];
		}

		/* What the row showed, to tell whether it changed. */
		memcpy(phase, place->phase, sizeof(phase));
		mark = place->mark;
		quiet = place->quiet;

		/* The row's state from the account. */
		servers_state(account, place);

		/* A row that shows something else must be drawn again. */
		match = strcmp(phase, place->phase);
		if (match != 0 || mark != place->mark || quiet != place->quiet)
			changed = 1;
	}

	/* Succeeded: whether any row changed. */
	return changed;
}

/*
 * Sets a place's phase, mark and quiet from its account (NULL when the status
 * has none): a failure or a question and blocked changes are failed; a
 * connection being made and changes not sent are moving; a mounted server
 * that is offline is quiet, and so is every server not mounted.
 */
static void
servers_state(
	const struct ol_status_account *account,
	struct fm_server_place *place)
{
	const char *phase;
	uint32_t blocked;
	uint32_t pending;
	int failed;
	int question;
	int connecting;
	int offline;

	/* What the status says of it; nothing without its account. */
	phase = "";
	blocked = 0U;
	pending = 0U;
	if (account != NULL) {
		phase = account->phase;
		blocked = account->blocked;
		pending = account->pending;
	}

	/* The phase, whole and with the rest of the field zero, so that lists compare byte by byte. */
	memset(place->phase, 0, sizeof(place->phase));
	(void)snprintf(place->phase, sizeof(place->phase), "%s", phase);

	/* The first of the rules that applies gives the mark. */
	failed = strcmp(phase, "failed");
	question = strcmp(phase, "question");
	connecting = strcmp(phase, "connecting");
	offline = strcmp(phase, "offline");
	place->mark = FM_CLOUD_NONE;
	place->quiet = 0;
	if (failed == 0 || question == 0 || blocked > 0U)
		place->mark = FM_CLOUD_FAILED;
	else if (connecting == 0 || pending > 0U)
		place->mark = FM_CLOUD_MOVING;
	else if (offline == 0 && place->mounted != 0)
		place->quiet = 1;

	/* A server not mounted is always quiet. */
	if (place->mounted == 0)
		place->quiet = 1;
}

/*
 * Shows the list kept: the mounted servers go into the table of mounts first,
 * so that filling the sidebar asks nothing of them.
 */
static void
servers_publish(
	struct fm_app *app,
	struct fm_servers *servers)
{
	struct fm_mounts_server mounted[FM_SERVER_PLACES];
	size_t count;
	size_t index;

	/* Nothing shown and nothing to show leaves the sidebar as it is. */
	if (servers->count == 0U && app->places.server_count == 0)
		return;

	/* The servers that are mounted. */
	count = 0U;
	for (index = 0U; index < servers->count; index++) {
		if (servers->places[index].mounted == 0)
			continue;

		/* Its mount and whether it takes changes. */
		mounted[count].path = servers->places[index].path;
		mounted[count].writable = servers->places[index].writable;
		count++;
	}

	/* The table of mounts first, so that the sidebar's filling asks them nothing. */
	fm_mounts_set_servers(mounted, count);

	/* The sidebar with their rows. */
	fm_places_set_servers(&app->places, servers->places, servers->count);
	fm_places_init(&app->places, app->home);
	app->dirty = 1;
}

/* Carries out what a server's row asks, for the registration at the index of the list shown. */
static void
servers_act(
	struct fm_app *app,
	int index,
	unsigned act)
{
	struct fm_servers *servers;
	const struct fm_server_place *place;

	/* A row of the list kept; the sidebar's rows are a copy of it. */
	if (app == NULL || app->servers == NULL)
		return;
	servers = app->servers;
	if (index < 0 || (size_t)index >= servers->count)
		return;
	place = &servers->places[index];

	/* Each thing a row asks. */
	switch (act) {
	case FM_SERVER_OPEN:
		servers_open(app, servers, place);
		break;
	case FM_SERVER_CONNECT:
		(void)servers_ask(app, servers, place->account, SERVERS_OP_CONNECT);
		break;
	case FM_SERVER_DISCONNECT:
		servers_disconnect(app, servers, place);
		break;
	case FM_SERVER_SETTINGS:
		servers_window(app);
		break;
	default:
		break;
	}
}

/*
 * Opens a server's folder.  One not mounted is waited for: a connection is
 * asked when it is off, only awaited while one is being made, and a failure,
 * a question or an offline one is left to Remote Files' window.
 */
static void
servers_open(
	struct fm_app *app,
	struct fm_servers *servers,
	const struct fm_server_place *place)
{
	const struct fm_tab *tab;
	int same;
	int off;
	int connecting;
	int unknown;
	int error;

	/* A mounted one is there already. */
	if (place->mounted != 0) {
		servers_go(app, place);
		return;
	}

	/* A second press while it is waited for asks nothing. */
	same = strcmp(servers->wanted, place->account);
	if (same == 0)
		return;

	/* What the daemon says of it decides what is done. */
	off = strcmp(place->phase, "off");
	connecting = strcmp(place->phase, "connecting");
	unknown = strcmp(place->phase, "");
	if (off != 0 && connecting != 0 && unknown != 0) {
		servers_window(app);
		return;
	}

	/* One that is off is connected first. */
	if (off == 0) {
		error = servers_ask(app, servers, place->account, SERVERS_OP_CONNECT);
		if (error != 0)
			return;
	}

	/* Waited for, as long as the user stays where it was asked. */
	tab = fm_ui_tab(app);
	memcpy(servers->wanted, place->account, sizeof(servers->wanted));
	servers->wanted_tab = tab;
	servers->wanted_step = tab->history_index;
	servers->wanted_location = tab->history[tab->history_index].location;
}

/*
 * Asks to disconnect a server.  With changes that are not on the server, sent
 * or blocked, Remote Files' window is opened instead, where the user decides
 * what becomes of them.
 */
static void
servers_disconnect(
	struct fm_app *app,
	struct fm_servers *servers,
	const struct fm_server_place *place)
{
	const struct ol_status_account *account;
	size_t index;
	int unsent;
	int match;

	/* What the daemon last said of its changes. */
	unsent = 0;
	for (index = 0U; index < servers->status.count; index++) {
		account = &servers->status.accounts[index];
		match = strcmp(account->id, place->account);
		if (match == 0 && (account->pending > 0U || account->blocked > 0U))
			unsent = 1;
	}

	/* Those are not left behind here. */
	if (unsent != 0) {
		servers_window(app);
		return;
	}

	/* The folder is no longer waited for. */
	match = strcmp(servers->wanted, place->account);
	if (match == 0)
		servers->wanted[0] = '\0';
	(void)servers_ask(app, servers, place->account, SERVERS_OP_DISCONNECT);
}

/*
 * Sends a CONNECT or a DISCONNECT of a registration; its answer is taken by
 * the tick.  A disconnection only asks, so that open files stay.  0 or an
 * errno, which is said.
 */
static int
servers_ask(
	struct fm_app *app,
	struct fm_servers *servers,
	const char *account,
	unsigned op)
{
	struct mj_value *body;
	char *payload;
	size_t length;
	uint32_t request;
	int leaves;
	int error;

	/* {"id":...}, and "how":"ask" for a disconnection. */
	leaves = 0;
	if (op == SERVERS_OP_DISCONNECT)
		leaves = 1;
	body = mj_new(MJ_OBJECT);
	if (body == NULL) {
		servers_failure(app, ENOMEM);
		return ENOMEM;
	}
	error = ol_json_set_text(body, "id", account);
	if (error == 0 && leaves != 0)
		error = ol_json_set_text(body, "how", "ask");
	payload = NULL;
	length = 0U;
	if (error == 0)
		error = ol_json_write(body, &payload, &length);
	mj_free(body);

	/* Queued for the watch's thread. */
	request = 0U;
	if (error == 0)
		error = ol_watch_send(servers->watch, 0U, op, payload, &request);
	free(payload);
	if (error != 0) {
		servers_failure(app, error);
		return error;
	}
	servers->ask_req = request;
	servers->ask_leaves = leaves;

	/* Succeeded: the answer says what it came to. */
	return 0;
}

/*
 * Takes the answer to a row's request.  A refusal is said; a disconnection
 * that left files open says so, and one that left changes not sent opens
 * Remote Files' window.
 */
static void
servers_reply(
	struct fm_app *app,
	struct fm_servers *servers,
	const char *json)
{
	struct mj_value *root;
	int64_t failure;
	int64_t busy;
	int64_t pending;
	size_t length;
	int error;

	/* The answer's tree. */
	root = NULL;
	length = strlen(json);
	error = ol_json_parse(json, length, &root);
	if (error != 0)
		return;

	/* A refusal; a folder whose connection failed is not waited for. */
	failure = 0;
	error = ol_json_integer(root, "error", &failure);
	if (error == 0 && failure != 0) {
		if (servers->ask_leaves == 0)
			servers->wanted[0] = '\0';
		servers_failure(app, (int)failure);
		mj_free(root);
		return;
	}

	/* A disconnection tells what it left as it was. */
	busy = 0;
	pending = 0;
	if (servers->ask_leaves != 0) {
		(void)ol_json_integer(root, "busy", &busy);
		(void)ol_json_integer(root, "pending", &pending);
	}

	mj_free(root);
	if (busy > 0)
		fm_ui_message(app, kl_tr("Files on this server are open. Close them first."));
	if (pending > 0)
		servers_window(app);
}

/*
 * Opens the folder waited for once it is mounted, while the tab it was asked
 * in is still shown at the same place; a question, a failure or an offline
 * server is left to Remote Files' window.
 */
static void
servers_want(
	struct fm_app *app,
	struct fm_servers *servers)
{
	const struct fm_server_place *place;
	const struct fm_location *location;
	const struct fm_tab *tab;
	size_t index;
	int failed;
	int question;
	int offline;
	int match;
	int path;

	/* Nothing waited for. */
	if (servers->wanted[0] == '\0')
		return;

	/* The registration, which may be gone. */
	place = NULL;
	for (index = 0U; index < servers->count && place == NULL; index++) {
		match = strcmp(servers->places[index].account, servers->wanted);
		if (match == 0)
			place = &servers->places[index];
	}

	/* The user looking elsewhere keeps the connection, but opens nothing. */
	tab = fm_ui_tab(app);
	location = &tab->history[tab->history_index].location;
	path = strcmp(location->path, servers->wanted_location.path);
	if (place == NULL || tab != servers->wanted_tab || tab->history_index != servers->wanted_step ||
	    location->kind != servers->wanted_location.kind || path != 0) {
		servers->wanted[0] = '\0';
		return;
	}

	/* It is there. */
	if (place->mounted != 0) {
		servers->wanted[0] = '\0';
		servers_go(app, place);
		return;
	}

	/* A connection that needs the user is the window's; otherwise it is still being made. */
	failed = strcmp(place->phase, "failed");
	question = strcmp(place->phase, "question");
	offline = strcmp(place->phase, "offline");
	if (failed == 0 || question == 0 || offline == 0) {
		servers->wanted[0] = '\0';
		servers_window(app);
	}
}

/* Goes to a server's folder in the tab shown. */
static void
servers_go(
	struct fm_app *app,
	const struct fm_server_place *place)
{
	struct fm_location location;

	/* The mount's top. */
	memset(&location, 0, sizeof(location));
	location.kind = FM_LOCATION_FOLDER;
	(void)snprintf(location.path, sizeof(location.path), "%s", place->path);
	fm_ui_go(app, &location);
}

/* Starts Remote Files' window, which shows the servers' questions, failures and unsent changes. */
static void
servers_window(
	struct fm_app *app)
{
	char *arguments[2];
	int error;

	/* Without blocking the window; a second one only raises the first. */
	arguments[0] = SERVERS_WINDOW;
	arguments[1] = NULL;
	error = fm_apps_spawn(arguments);
	if (error != 0)
		servers_failure(app, error);
}

/* Says why something could not be done; one given up or already under way says nothing. */
static void
servers_failure(
	struct fm_app *app,
	int error)
{
	char message[512];

	/* Those the user already knows of. */
	if (error == ECANCELED || error == EALREADY)
		return;
	(void)kl_tr_format(message, sizeof(message), kl_tr("It could not be done: {1}"), kl_tr(strerror(error)), (const char *)NULL);
	fm_ui_message(app, message);
}
