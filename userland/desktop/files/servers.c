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
 * cloud.c's begin, tick and end call this part; it has a watch of its own so
 * that the cloud drives and the servers do not hold each other back.
 */

#include "files.h"
#include "mounts.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/json.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The control request that lists where every registration is, or is to be, mounted. */
#define SERVERS_OP_MOUNTS	(OL_OP_KIND_BASE + 2U)

/* Files' part of the servers of Remote Files; only the window's thread uses it, but for the wake. */
struct fm_servers {
	struct ol_watch *watch;		/* NULL when it could not be opened */
	struct ol_status status;	/* the last told */
	struct fm_server_place places[FM_SERVER_PLACES];
	size_t count;
	uint32_t mounts_req;		/* the MOUNTS that waits, 0 for none */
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

	/* The answers; only the newest list asked for counts. */
	for (;;) {
		got = ol_watch_answer(servers->watch, &kind, &request, &answer);
		if (got == 0)
			break;
		if (servers->mounts_req != 0U && request == servers->mounts_req) {
			servers->mounts_req = 0U;
			servers_parse(app, servers, answer);
		}

		free(answer);
	}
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
