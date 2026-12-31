/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The client of the control socket of Remote Files (client.h), on ol_watch of
 * libonline.
 *
 * The parent is started by the compositor when it sees the held marker.  While
 * the client waits for it, the marker is made again and the watch is opened
 * again every 2 seconds and once more shortly before it is given up, as the
 * watch's own reconnection waits longer each time and would see a new parent
 * late.  After 15 seconds the parent counts as absent; it is looked for every
 * 10 seconds then.
 *
 * Only one LIST and one QUESTIONS are under way at a time.  A client that
 * answers says so first after each connection, so that a request queued after
 * it reaches a parent that knows.  A secret is written into one buffer of fixed
 * size, which is wiped as soon as the watch has taken it.
 *
 * While a server is connecting or asks, the list is read again every second,
 * as the parent does not tell of a status that came back to the one it told
 * last.
 */

#include "userland/desktop/remotefiles/client.h"

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/remotefiles/requests.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

/* Test builds shrink the waits by dividing them. */
#ifndef RF_TIME_DIV
#define RF_TIME_DIV		1LL
#endif

/* How long the parent is waited for, how often it is asked for while waiting, and how often it is looked for after. */
#define CLIENT_ABSENT_MS	15000LL
#define CLIENT_RETRY_MS		2000LL
#define CLIENT_LOOK_MS		10000LL
#define CLIENT_LAST_MS		500LL

/* How often the list is read again while a server is on its way. */
#define CLIENT_AGAIN_MS		1000LL

/* The requests that wait or are under way, and the results not taken. */
#define CLIENT_REQUESTS_MOST	16U
#define CLIENT_RESULTS_MOST	32U

/* The questions kept, as many as the parent keeps, and the answered ones remembered. */
#define CLIENT_QUESTIONS_MOST	36U
#define CLIENT_ANSWERED_MOST	8U

/* The shared folders kept of a test, as many as the parent gives. */
#define CLIENT_SHARES_MOST	256U

/* The longest secret an answer carries, and the message of an answer with every byte escaped. */
#define CLIENT_SECRET_MOST	1024U
#define CLIENT_USER_MOST	255U
#define CLIENT_ANSWER_SIZE	8192U

/* One request, until its answer came. */
struct client_request {
	unsigned op;
	uint32_t ticket;
	uint32_t sent;		/* the number the watch gave it; 0: not sent yet */
	char *json;		/* until it is sent; a request never holds a secret */
	char id[RF_SERVER_ID_SIZE];
};

/*
 * One client.  It is large, as it holds the list twice: the one shown and the
 * one being read in parts.
 */
struct rf_client {
	struct ol_watch *watch;		/* NULL only when it could not be opened again */
	void (*notify)(void *context);
	void *context;
	char name[64];
	char held[PATH_MAX];
	int answering;
	char answers[RF_SERVER_ID_SIZE];
	enum rf_client_state state;
	int64_t started_ms;		/* when STARTING began; 0: at the next step */
	int64_t next_ms;		/* when the parent is asked or looked for again */
	int64_t again_ms;		/* when the list is read again; 0: no server is on its way */
	struct client_request requests[CLIENT_REQUESTS_MOST];
	size_t request_count;
	uint32_t next_ticket;
	struct rf_client_result results[CLIENT_RESULTS_MOST];
	size_t result_count;
	struct rf_client_server servers[RF_SERVERS_MOST];
	size_t server_count;
	struct rf_client_server staged[RF_SERVERS_MOST];
	size_t staged_count;
	struct rf_client_question questions[CLIENT_QUESTIONS_MOST];
	size_t question_count;
	uint32_t answered[CLIENT_ANSWERED_MOST];
	size_t answered_next;
	int broken;
	int list_wanted;
	uint32_t list_request;
	int questions_wanted;
	uint32_t questions_request;
	struct rf_client_share *shares;	/* of the last test that listed them, else NULL */
	size_t share_count;
	int shares_more;
	unsigned changed;
};

static void client_woken(void *context);
static int client_watch_open(struct rf_client *client);
static void client_watch_again(struct rf_client *client);
static void client_hold(const struct rf_client *client);
static int client_load(struct rf_client *client);
static void client_state(struct rf_client *client, int running, int64_t now_ms);
static void client_look_again(struct rf_client *client, int64_t now_ms);
static void client_fail_unsent(struct rf_client *client, int error);
static void client_send(struct rf_client *client);
static void client_send_questions(struct rf_client *client);
static void client_send_list(struct rf_client *client, const char *after);
static void client_send_requests(struct rf_client *client);
static void client_drop_request(struct rf_client *client, size_t index);
static void client_answered_by(struct rf_client *client, uint32_t request, const char *json);
static void client_take_result(struct rf_client *client, const struct client_request *asked, const char *json);
static void client_take_shares(struct rf_client *client, struct mj_value *root);
static void client_free_shares(struct rf_client *client);
static void client_push_result(struct rf_client *client, const struct rf_client_result *result);
static void client_take_list(struct rf_client *client, const char *json);
static void client_take_server(struct rf_client *client, struct mj_value *object);
static void client_take_questions(struct rf_client *client, const char *json);
static int client_take_question(const struct rf_client *client, struct mj_value *object, struct rf_client_question *question);
static void client_copy_text(struct mj_value *object, const char *key, char *out, size_t size);
static int client_queue(struct rf_client *client, unsigned op, struct mj_value *body, const char *id, uint32_t *ticket);
static int client_queue_server(struct rf_client *client, unsigned op, const struct rf_registration *entry, uint32_t *ticket);
static struct mj_value *client_body(const char *id);
static int client_respond(struct rf_client *client, uint32_t number, const char *action, int yes, const char *user, const char *secret, int remember);
static int client_utf8_fine(const char *text);
static void client_append_string(char *out, size_t size, size_t *used, const char *head, const char *text);

/*
 * Makes a client and starts to follow the parent; with registrations in the
 * list it asks for the parent at once.
 */
int
rf_client_open(
	const char *name,
	const char *answers,
	void (*notify)(void *context),
	void *context,
	struct rf_client **client)
{
	struct rf_client *made;
	char directory[PATH_MAX];
	int written;
	int error;

	*client = NULL;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->notify = notify;
	made->context = context;
	written = snprintf(made->name, sizeof(made->name), "%s", name);
	if (written < 0 || (size_t)written >= sizeof(made->name)) {
		free(made);
		return EINVAL;
	}

	/* Who it answers for. */
	error = rf_client_answers(made, answers);
	if (error != 0) {
		free(made);
		return error;
	}

	/* The held marker stands beside the parent's socket. */
	error = ol_kind_directory("remote", directory, sizeof(directory));
	if (error != 0) {
		free(made);
		return error;
	}
	written = snprintf(made->held, sizeof(made->held), "%s/held", directory);
	if (written < 0 || (size_t)written >= sizeof(made->held)) {
		free(made);
		return ENAMETOOLONG;
	}

	/* The list on the disk, shown until the parent gives its own. */
	error = client_load(made);
	if (error != 0) {
		free(made);
		return error;
	}

	/* Follows the parent. */
	error = client_watch_open(made);
	if (error != 0) {
		free(made);
		return error;
	}

	/* A registration keeps the parent, so it is waited for. */
	if (made->server_count != 0U)
		(void)rf_client_need(made);

	*client = made;

	/* Succeeded: the client follows the parent. */
	return 0;
}

/*
 * Stops following the parent and lets go of the client.
 */
void
rf_client_close(
	struct rf_client *client)
{
	size_t index;

	/* Nothing was made. */
	if (client == NULL)
		return;

	/* The watch's thread is joined before its context goes. */
	ol_watch_close(client->watch);
	for (index = 0U; index < client->request_count; index++)
		free(client->requests[index].json);
	client_free_shares(client);
	free(client);
}

/*
 * Says whose questions the client answers from now on.
 */
int
rf_client_answers(
	struct rf_client *client,
	const char *answers)
{
	int fine;

	/* NULL for nobody's, "" for everybody's, else one registration's. */
	if (answers != NULL && answers[0] != '\0') {
		fine = rf_servers_id_fine(answers);
		if (fine == 0)
			return EINVAL;
	}

	client->answering = answers != NULL;
	(void)snprintf(client->answers, sizeof(client->answers), "%s", answers != NULL ? answers : "");

	/* Said at once, so that a request after it finds it said. */
	client->questions_wanted = 1;
	if (client->state == RF_CLIENT_READY)
		client_send_questions(client);

	/* Succeeded. */
	return 0;
}

/*
 * Asks for the parent to be started; the state tells when it is there.
 */
int
rf_client_need(
	struct rf_client *client)
{
	/* It is there, or waited for already. */
	if (client->state == RF_CLIENT_READY || client->state == RF_CLIENT_STARTING)
		return 0;

	client->state = RF_CLIENT_STARTING;
	client->started_ms = 0;
	client->next_ms = 0;
	client->changed |= RF_CLIENT_CHANGED_STATE;
	client_hold(client);

	/* Succeeded: the next step waits for it. */
	return 0;
}

/*
 * Takes what came from the parent, moves on in time, and sends what waits.
 */
unsigned
rf_client_step(
	struct rf_client *client,
	int64_t now_ms,
	int64_t *wake_ms)
{
	struct ol_status status;
	char account[33];
	char *json;
	size_t kind;
	uint32_t request;
	int64_t due_ms;
	int running;
	int changed;
	int taken;
	unsigned seen;

	/* The status: whether the parent is there, and whether something changed. */
	running = 0;
	changed = 0;
	memset(&status, 0, sizeof(status));
	if (client->watch != NULL) {
		changed = ol_watch_get(client->watch, 0U, &status);
		running = status.running;

		/* A question came or went. */
		for (;;) {
			taken = ol_watch_store_changed(client->watch, 0U, account);
			if (taken == 0)
				break;
			client->questions_wanted = 1;
		}
	}
	if (changed != 0 && running != 0) {
		client->list_wanted = 1;
		client->questions_wanted = 1;
	}

	/* The answers, also those of a connection that just ended. */
	while (client->watch != NULL) {
		json = NULL;
		taken = ol_watch_answer(client->watch, &kind, &request, &json);
		if (taken == 0)
			break;
		client_answered_by(client, request, json);
		free(json);
	}

	/* Where the parent stands now, then what is to be sent. */
	client_state(client, running, now_ms);
	client_look_again(client, now_ms);
	if (client->state == RF_CLIENT_READY)
		client_send(client);

	/* When the next step is wanted. */
	due_ms = 0;
	if (client->state == RF_CLIENT_STARTING) {
		due_ms = client->started_ms + CLIENT_ABSENT_MS / RF_TIME_DIV;
		if (client->next_ms < due_ms)
			due_ms = client->next_ms;
	} else if (client->state == RF_CLIENT_ABSENT) {
		due_ms = client->next_ms;
	} else {
		due_ms = client->again_ms;
	}
	if (due_ms != 0 && due_ms < *wake_ms)
		*wake_ms = due_ms;

	/* What changed since the last step. */
	seen = client->changed;
	client->changed = 0U;
	return seen;
}

/*
 * Tells where the parent stands.
 */
enum rf_client_state
rf_client_state(
	const struct rf_client *client)
{
	/* As of the last step. */
	return client->state;
}

/*
 * Gives the registrations with what is known of them.
 */
const struct rf_client_server *
rf_client_servers(
	const struct rf_client *client,
	size_t *count)
{
	/* The list as last read. */
	*count = client->server_count;
	return client->servers;
}

/*
 * Gives the questions that wait.
 */
const struct rf_client_question *
rf_client_questions(
	const struct rf_client *client,
	size_t *count)
{
	/* The questions as last read, without those answered here. */
	*count = client->question_count;
	return client->questions;
}

/*
 * Tells whether the list of servers cannot be read.
 */
int
rf_client_broken(
	const struct rf_client *client)
{
	/* From the file, then from the parent. */
	return client->broken;
}

/*
 * Queues a SAVE of a registration.
 */
int
rf_client_save(
	struct rf_client *client,
	const struct rf_registration *entry,
	uint32_t *ticket)
{
	/* The registration with its fields. */
	return client_queue_server(client, RF_OP_SAVE, entry, ticket);
}

/*
 * Queues a TEST of a registration that is not kept.
 */
int
rf_client_test(
	struct rf_client *client,
	const struct rf_registration *entry,
	uint32_t *ticket)
{
	/* What an earlier test told does not go with this one. */
	client_free_shares(client);

	/* The same body as a SAVE. */
	return client_queue_server(client, RF_OP_TEST, entry, ticket);
}

/*
 * Gives the shared folders the last test told.
 */
const struct rf_client_share *
rf_client_shares(
	struct rf_client *client,
	size_t *count,
	int *more)
{
	*count = client->share_count;
	*more = client->shares_more;
	return client->shares;
}

/*
 * Queues a REMOVE.
 */
int
rf_client_remove(
	struct rf_client *client,
	const char *id,
	int discard,
	uint32_t *ticket)
{
	struct mj_value *body;
	int error;

	/* The registration, and whether changes not sent may go. */
	body = client_body(id);
	if (body == NULL)
		return ENOMEM;
	if (discard != 0) {
		error = ol_json_set_text(body, "unsent", "discard");
		if (error != 0) {
			mj_free(body);
			return error;
		}
	}

	return client_queue(client, RF_OP_REMOVE, body, id, ticket);
}

/*
 * Queues a CONNECT.
 */
int
rf_client_connect(
	struct rf_client *client,
	const char *id,
	int guest,
	uint32_t *ticket)
{
	struct mj_value *body;
	int error;

	/* The registration, and whether to sign in as a guest. */
	body = client_body(id);
	if (body == NULL)
		return ENOMEM;
	error = ol_json_set_boolean(body, "guest", guest);
	if (error != 0) {
		mj_free(body);
		return error;
	}

	return client_queue(client, RF_OP_CONNECT, body, id, ticket);
}

/*
 * Queues a DISCONNECT, "ask" or "now".
 */
int
rf_client_disconnect(
	struct rf_client *client,
	const char *id,
	const char *how,
	uint32_t *ticket)
{
	struct mj_value *body;
	int error;

	/* The registration and how. */
	body = client_body(id);
	if (body == NULL)
		return ENOMEM;
	error = ol_json_set_text(body, "how", how);
	if (error != 0) {
		mj_free(body);
		return error;
	}

	return client_queue(client, RF_OP_DISCONNECT, body, id, ticket);
}

/*
 * Answers a question; a yes-or-no question is answered yes.
 */
int
rf_client_answer(
	struct rf_client *client,
	uint32_t number,
	const char *user,
	const char *secret,
	int remember)
{
	/* The user accepts and gives what was asked for. */
	return client_respond(client, number, "answer", 1, user, secret, remember);
}

/*
 * Gives a question up.
 */
int
rf_client_cancel(
	struct rf_client *client,
	uint32_t number)
{
	/* No secret goes with it. */
	return client_respond(client, number, "cancel", 0, NULL, NULL, 0);
}

/*
 * Takes the oldest result.
 */
int
rf_client_take(
	struct rf_client *client,
	struct rf_client_result *result)
{
	/* Nothing waits. */
	if (client->result_count == 0U)
		return 0;

	*result = client->results[0];
	client->result_count--;
	memmove(&client->results[0], &client->results[1], client->result_count * sizeof(client->results[0]));

	/* One was taken. */
	return 1;
}

/* Passes the watch's news on to the caller, on the watch's thread. */
static void
client_woken(
	void *context)
{
	struct rf_client *client;

	client = context;
	if (client->notify != NULL)
		client->notify(client->context);
}

/* Opens the watch of the "remote" kind. */
static int
client_watch_open(
	struct rf_client *client)
{
	static const char *const kinds[] = { "remote" };

	/* The watch's thread calls client_woken. */
	return ol_watch_open(kinds, 1U, client->name, client_woken, client, &client->watch);
}

/* Opens the watch anew, so that it connects now instead of after its growing wait. */
static void
client_watch_again(
	struct rf_client *client)
{
	/* A watch that cannot be opened is tried at the next turn. */
	ol_watch_close(client->watch);
	client->watch = NULL;
	(void)client_watch_open(client);
}

/* Makes the marker that has the compositor start the parent. */
static void
client_hold(
	const struct rf_client *client)
{
	int descriptor;

	/* An empty file says it; one that is there stays. */
	descriptor = open(client->held, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
	if (descriptor >= 0)
		(void)close(descriptor);
}

/* Reads the list of the disk into the shown list, each one off. */
static int
client_load(
	struct rf_client *client)
{
	struct rf_servers *servers;
	const char *home;
	char path[PATH_MAX];
	size_t index;
	int written;

	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return ENOENT;
	written = snprintf(path, sizeof(path), "%s/.config/keiland/remote-servers.json", home);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;

	/* A list that cannot be read is told as broken. */
	servers = calloc(1U, sizeof(*servers));
	if (servers == NULL)
		return ENOMEM;
	(void)rf_servers_load(path, servers);
	client->broken = servers->broken;
	client->server_count = servers->count;
	for (index = 0U; index < servers->count; index++) {
		client->servers[index].entry = servers->entries[index];
		(void)snprintf(client->servers[index].now.phase, sizeof(client->servers[index].now.phase), "off");
	}
	free(servers);

	/* Succeeded. */
	return 0;
}

/* Moves the state on by what the watch told and by the time. */
static void
client_state(
	struct rf_client *client,
	int running,
	int64_t now_ms)
{
	int64_t last_ms;
	int needed;

	/* A parent that went: something asked or registered asks for it again. */
	if (client->state == RF_CLIENT_READY) {
		if (running != 0)
			return;
		client->list_request = 0U;
		client->questions_request = 0U;
		needed = client->request_count != 0U || client->server_count != 0U;
		client->state = needed != 0 ? RF_CLIENT_STARTING : RF_CLIENT_OFF;
		client->changed |= RF_CLIENT_CHANGED_STATE;
		if (needed != 0) {
			client->started_ms = now_ms;
			client->next_ms = now_ms + CLIENT_RETRY_MS / RF_TIME_DIV;
			client_hold(client);
		}
		return;
	}

	/* A parent that came: the list and the questions are read. */
	if (running != 0) {
		client->state = RF_CLIENT_READY;
		client->changed |= RF_CLIENT_CHANGED_STATE;
		client->list_wanted = 1;
		client->questions_wanted = 1;
		memset(client->answered, 0, sizeof(client->answered));
		return;
	}

	/* Waiting: asked for again every 2 seconds, given up after 15. */
	if (client->state == RF_CLIENT_STARTING) {
		if (client->started_ms == 0) {
			client->started_ms = now_ms;
			client->next_ms = now_ms + CLIENT_RETRY_MS / RF_TIME_DIV;
		}
		if (now_ms - client->started_ms >= CLIENT_ABSENT_MS / RF_TIME_DIV) {
			client->state = RF_CLIENT_ABSENT;
			client->next_ms = now_ms + CLIENT_LOOK_MS / RF_TIME_DIV;
			client->changed |= RF_CLIENT_CHANGED_STATE;
			client_fail_unsent(client, ETIMEDOUT);
			return;
		}
		if (now_ms >= client->next_ms) {
			client_hold(client);
			client_watch_again(client);
			client->next_ms = now_ms + CLIENT_RETRY_MS / RF_TIME_DIV;

			/* One more look shortly before it is given up, for one that came late. */
			last_ms = client->started_ms + (CLIENT_ABSENT_MS - CLIENT_LAST_MS) / RF_TIME_DIV;
			if (now_ms < last_ms && client->next_ms > last_ms)
				client->next_ms = last_ms;
		}
		return;
	}

	/* Absent: looked for now and then. */
	if (client->state == RF_CLIENT_ABSENT && now_ms >= client->next_ms) {
		client_hold(client);
		client_watch_again(client);
		client->next_ms = now_ms + CLIENT_LOOK_MS / RF_TIME_DIV;
	}
}

/* Answers every request not sent with an errno. */
static void
client_fail_unsent(
	struct rf_client *client,
	int error)
{
	struct rf_client_result result;
	size_t index;

	/* From the oldest, so the results keep their order. */
	index = 0U;
	while (index < client->request_count) {
		if (client->requests[index].sent != 0U) {
			index++;
			continue;
		}
		memset(&result, 0, sizeof(result));
		result.ticket = client->requests[index].ticket;
		result.error = error;
		(void)snprintf(result.id, sizeof(result.id), "%s", client->requests[index].id);
		client_push_result(client, &result);
		client_drop_request(client, index);
	}
}

/*
 * Reads the list again by time while a server is on its way.  The parent tells
 * only a status that differs from the one it told last, so a server that came
 * back to that one within the parent's pause would stay as last read.
 */
static void
client_look_again(
	struct rf_client *client,
	int64_t now_ms)
{
	const char *phase;
	size_t index;
	int connecting;
	int asking;
	int moving;

	/* Whether a server is on its way; without a parent there is none. */
	moving = 0;
	if (client->state == RF_CLIENT_READY) {
		for (index = 0U; index < client->server_count; index++) {
			phase = client->servers[index].now.phase;
			connecting = strcmp(phase, "connecting");
			asking = strcmp(phase, "question");
			if (connecting == 0 || asking == 0)
				moving = 1;
		}
	}
	if (moving == 0) {
		client->again_ms = 0;
		return;
	}

	/* Not the time yet. */
	if (client->again_ms != 0 && now_ms < client->again_ms)
		return;

	/* The first step on the way only starts the wait. */
	if (client->again_ms != 0)
		client->list_wanted = 1;
	client->again_ms = now_ms + CLIENT_AGAIN_MS / RF_TIME_DIV;
}

/* Sends what waits, the answering first. */
static void
client_send(
	struct rf_client *client)
{
	if (client->questions_wanted != 0 && client->questions_request == 0U)
		client_send_questions(client);
	client_send_requests(client);
	if (client->list_wanted != 0 && client->list_request == 0U) {
		client->staged_count = 0U;
		client_send_list(client, "");
	}
}

/* Sends QUESTIONS, which also says whether the client answers. */
static void
client_send_questions(
	struct rf_client *client)
{
	char body[64];
	int error;

	/* The id is 16 hexadecimal digits or nothing, so it needs no escaping. */
	(void)snprintf(body,
		       sizeof(body),
		       "{\"answers\":%s,\"id\":\"%s\"}",
		       client->answering != 0 ? "true" : "false",
		       client->answers);
	if (client->watch == NULL)
		return;
	error = ol_watch_send(client->watch, 0U, RF_OP_QUESTIONS, body, &client->questions_request);
	if (error == 0)
		client->questions_wanted = 0;
}

/* Sends LIST for the registrations after one. */
static void
client_send_list(
	struct rf_client *client,
	const char *after)
{
	char body[64];
	int error;

	/* The id of a registration needs no escaping. */
	(void)snprintf(body, sizeof(body), "{\"after\":\"%s\"}", after);
	if (client->watch == NULL)
		return;
	error = ol_watch_send(client->watch, 0U, RF_OP_LIST, body, &client->list_request);
	if (error == 0)
		client->list_wanted = 0;
}

/* Sends the requests not sent, in their order. */
static void
client_send_requests(
	struct rf_client *client)
{
	struct client_request *asked;
	size_t index;
	int error;

	/* One that the watch cannot take keeps the ones after it waiting. */
	for (index = 0U; index < client->request_count; index++) {
		asked = &client->requests[index];
		if (asked->sent != 0U)
			continue;
		if (client->watch == NULL)
			return;
		error = ol_watch_send(client->watch, 0U, asked->op, asked->json, &asked->sent);
		if (error != 0)
			return;
		free(asked->json);
		asked->json = NULL;
	}
}

/* Takes one request out of the queue. */
static void
client_drop_request(
	struct rf_client *client,
	size_t index)
{
	free(client->requests[index].json);
	client->request_count--;
	memmove(&client->requests[index], &client->requests[index + 1U], (client->request_count - index) * sizeof(client->requests[0]));
}

/* Gives an answer of the watch to what asked for it; an answer of ANSWER is not kept. */
static void
client_answered_by(
	struct rf_client *client,
	uint32_t request,
	const char *json)
{
	struct client_request asked;
	size_t index;

	if (request == client->list_request) {
		client->list_request = 0U;
		client_take_list(client, json);
		return;
	}
	if (request == client->questions_request) {
		client->questions_request = 0U;
		client_take_questions(client, json);
		return;
	}
	for (index = 0U; index < client->request_count; index++) {
		if (client->requests[index].sent != request)
			continue;
		asked = client->requests[index];
		client_drop_request(client, index);
		client_take_result(client, &asked, json);
		return;
	}
}

/* Turns the answer of one request into its result. */
static void
client_take_result(
	struct rf_client *client,
	const struct client_request *asked,
	const char *json)
{
	struct rf_client_result result;
	struct mj_value *root;
	const char *word;
	int64_t number;
	int error;

	memset(&result, 0, sizeof(result));
	result.ticket = asked->ticket;
	(void)snprintf(result.id, sizeof(result.id), "%s", asked->id);

	/* An answer that cannot be read is a parent that does not speak. */
	root = NULL;
	error = ol_json_parse(json, strlen(json), &root);
	if (error != 0 || root->type != MJ_OBJECT) {
		mj_free(root);
		result.error = EPROTO;
		client_push_result(client, &result);
		return;
	}

	/* "error" is a test's word, or an errno with what goes with it. */
	word = ol_json_text(root, "error");
	number = 0;
	if (word != NULL) {
		(void)snprintf(result.word, sizeof(result.word), "%s", word);
	} else {
		error = ol_json_integer(root, "error", &number);
		if (error == 0)
			result.error = (int)number;
		client_copy_text(root, "field", result.word, sizeof(result.word));
	}

	/* What a success or a refusal tells. */
	client_copy_text(root, "detail", result.detail, sizeof(result.detail));
	client_copy_text(root, "name", result.name, sizeof(result.name));
	client_copy_text(root, "id", result.id, sizeof(result.id));
	number = 0;
	error = ol_json_integer(root, "busy", &number);
	if (error == 0 && number > 0)
		result.busy = (uint32_t)number;
	number = 0;
	error = ol_json_integer(root, "pending", &number);
	if (error == 0 && number > 0)
		result.pending = (uint32_t)number;
	if (asked->op == RF_OP_TEST)
		client_take_shares(client, root);
	mj_free(root);

	/* A saved or removed registration changes the list. */
	client->list_wanted = 1;
	client_push_result(client, &result);
}

/* Keeps the shared folders a test listed; without the item there is no list, and an empty one is not NULL. */
static void
client_take_shares(
	struct rf_client *client,
	struct mj_value *root)
{
	struct mj_value *list;
	struct mj_value *item;
	struct rf_client_share *share;
	size_t count;
	int more;
	int error;

	client_free_shares(client);
	list = ol_json_array(root, "shares");
	if (list == NULL)
		return;
	count = 0U;
	for (item = list->child; item != NULL && count < CLIENT_SHARES_MOST; item = item->next)
		count++;
	client->shares = calloc(count != 0U ? count : 1U, sizeof(client->shares[0]));
	if (client->shares == NULL)
		return;

	for (item = list->child; item != NULL && client->share_count < count; item = item->next) {
		if (item->type != MJ_OBJECT)
			continue;
		share = &client->shares[client->share_count];
		client_copy_text(item, "name", share->name, sizeof(share->name));
		client_copy_text(item, "note", share->note, sizeof(share->note));
		if (share->name[0] != '\0')
			client->share_count++;
	}

	more = 0;
	error = ol_json_boolean(root, "more", &more);
	if (error == 0)
		client->shares_more = more;
}

/* Lets go of the shared folders of a test. */
static void
client_free_shares(
	struct rf_client *client)
{
	free(client->shares);
	client->shares = NULL;
	client->share_count = 0U;
	client->shares_more = 0;
}

/* Keeps a result, dropping the oldest when nobody takes them. */
static void
client_push_result(
	struct rf_client *client,
	const struct rf_client_result *result)
{
	if (client->result_count >= CLIENT_RESULTS_MOST) {
		client->result_count--;
		memmove(&client->results[0], &client->results[1], client->result_count * sizeof(client->results[0]));
	}
	client->results[client->result_count] = *result;
	client->result_count++;
	client->changed |= RF_CLIENT_CHANGED_RESULTS;
}

/* Takes one part of LIST; the list is shown when every part came. */
static void
client_take_list(
	struct rf_client *client,
	const char *json)
{
	struct mj_value *root;
	struct mj_value *array;
	struct mj_value *object;
	size_t before;
	int more;
	int broken;
	int error;

	root = NULL;
	error = ol_json_parse(json, strlen(json), &root);
	if (error != 0 || root->type != MJ_OBJECT) {
		mj_free(root);
		return;
	}

	/* The registration it went on from is gone, or the parent ends: read again from the start. */
	array = ol_json_array(root, "servers");
	if (array == NULL) {
		mj_free(root);
		client->list_wanted = 1;
		return;
	}

	/* The registrations of this part. */
	before = client->staged_count;
	for (object = array->child; object != NULL; object = object->next)
		client_take_server(client, object);
	more = 0;
	broken = 0;
	(void)ol_json_boolean(root, "more", &more);
	(void)ol_json_boolean(root, "broken", &broken);
	mj_free(root);

	/* The next part follows the last one taken. */
	if (more != 0 && client->staged_count > before) {
		client_send_list(client, client->staged[client->staged_count - 1U].entry.id);
		return;
	}

	/* The whole list. */
	memcpy(client->servers, client->staged, client->staged_count * sizeof(client->servers[0]));
	client->server_count = client->staged_count;
	client->broken = broken;
	client->changed |= RF_CLIENT_CHANGED_SERVERS;
}

/* Adds one server of LIST to the list being read. */
static void
client_take_server(
	struct rf_client *client,
	struct mj_value *object)
{
	struct rf_client_server *server;
	struct mj_value *now;
	int64_t number;
	int error;

	if (client->staged_count >= RF_SERVERS_MOST)
		return;
	server = &client->staged[client->staged_count];
	memset(server, 0, sizeof(*server));
	error = rf_registration_from_json(object, &server->entry);
	if (error != 0)
		return;

	/* What its child told. */
	now = ol_json_object(object, "now");
	if (now != NULL) {
		client_copy_text(now, "phase", server->now.phase, sizeof(server->now.phase));
		client_copy_text(now, "error", server->now.error, sizeof(server->now.error));
		client_copy_text(now, "detail", server->now.detail, sizeof(server->now.detail));
		client_copy_text(now, "path", server->now.path, sizeof(server->now.path));
		number = 0;
		error = ol_json_integer(now, "total", &number);
		if (error == 0)
			server->now.total = (uint64_t)number;
		number = 0;
		error = ol_json_integer(now, "left", &number);
		if (error == 0)
			server->now.left = (uint64_t)number;
		number = 0;
		error = ol_json_integer(now, "pending", &number);
		if (error == 0)
			server->now.pending = (uint32_t)number;
		number = 0;
		error = ol_json_integer(now, "blocked", &number);
		if (error == 0)
			server->now.blocked = (uint32_t)number;
	}
	client->staged_count++;
}

/* Takes the answer of QUESTIONS. */
static void
client_take_questions(
	struct rf_client *client,
	const char *json)
{
	struct rf_client_question question;
	struct mj_value *root;
	struct mj_value *array;
	struct mj_value *object;
	int taken;
	int error;

	root = NULL;
	error = ol_json_parse(json, strlen(json), &root);
	if (error != 0 || root->type != MJ_OBJECT) {
		mj_free(root);
		return;
	}
	array = ol_json_array(root, "questions");
	if (array == NULL) {
		mj_free(root);
		return;
	}

	/* The ones not answered here already. */
	client->question_count = 0U;
	for (object = array->child; object != NULL && client->question_count < CLIENT_QUESTIONS_MOST; object = object->next) {
		taken = client_take_question(client, object, &question);
		if (taken == 0)
			continue;
		client->questions[client->question_count] = question;
		client->question_count++;
	}
	mj_free(root);
	client->changed |= RF_CLIENT_CHANGED_QUESTIONS;
}

/* Reads one question; 0 when it is not to be shown. */
static int
client_take_question(
	const struct rf_client *client,
	struct mj_value *object,
	struct rf_client_question *question)
{
	static const char *const kinds[] = { "password", "passphrase", "new-key", "certificate" };
	const char *kind;
	int64_t number;
	size_t index;
	int same;
	int error;

	number = 0;
	error = ol_json_integer(object, "number", &number);
	if (error != 0 || number <= 0 || number > (int64_t)UINT32_MAX)
		return 0;
	for (index = 0U; index < CLIENT_ANSWERED_MOST; index++) {
		if (client->answered[index] == (uint32_t)number)
			return 0;
	}
	kind = ol_json_text(object, "kind");
	if (kind == NULL)
		return 0;

	memset(question, 0, sizeof(*question));
	question->number = (uint32_t)number;
	same = 1;
	for (index = 0U; index < sizeof(kinds) / sizeof(kinds[0]) && same != 0; index++) {
		same = strcmp(kind, kinds[index]);
		if (same == 0)
			question->kind = (enum rf_ask_kind)index;
	}
	if (same != 0)
		return 0;
	client_copy_text(object, "id", question->id, sizeof(question->id));
	client_copy_text(object, "name", question->name, sizeof(question->name));
	client_copy_text(object, "subject", question->subject, sizeof(question->subject));
	client_copy_text(object, "detail", question->detail, sizeof(question->detail));
	(void)ol_json_boolean(object, "again", &question->again);
	(void)ol_json_boolean(object, "echo", &question->echo);
	(void)ol_json_boolean(object, "remember", &question->remember);

	/* One to show. */
	return 1;
}

/* Copies a text field, cut between characters when it is too long; "" when it is missing. */
static void
client_copy_text(
	struct mj_value *object,
	const char *key,
	char *out,
	size_t size)
{
	const char *text;
	size_t length;

	text = ol_json_text(object, key);
	if (text == NULL)
		return;
	length = strlen(text);
	if (length >= size) {
		length = size - 1U;
		while (length > 0U && ((unsigned char)text[length] & 0xc0U) == 0x80U)
			length--;
	}
	memcpy(out, text, length);
	out[length] = '\0';
}

/* Queues a request with a body, which it frees. */
static int
client_queue(
	struct rf_client *client,
	unsigned op,
	struct mj_value *body,
	const char *id,
	uint32_t *ticket)
{
	struct client_request *asked;
	char *json;
	size_t length;
	int error;

	if (client->request_count >= CLIENT_REQUESTS_MOST) {
		mj_free(body);
		return EAGAIN;
	}
	json = NULL;
	length = 0U;
	error = ol_json_write(body, &json, &length);
	mj_free(body);
	if (error != 0)
		return error;

	/* The ticket is never 0. */
	client->next_ticket++;
	if (client->next_ticket == 0U)
		client->next_ticket++;
	asked = &client->requests[client->request_count];
	memset(asked, 0, sizeof(*asked));
	asked->op = op;
	asked->ticket = client->next_ticket;
	asked->json = json;
	(void)snprintf(asked->id, sizeof(asked->id), "%s", id);
	client->request_count++;
	if (ticket != NULL)
		*ticket = asked->ticket;

	/* A request asks for the parent; a ready one takes it now. */
	if (client->state == RF_CLIENT_READY)
		client_send_requests(client);
	else
		(void)rf_client_need(client);

	/* Succeeded: the result will come. */
	return 0;
}

/* Queues a request whose body is a registration. */
static int
client_queue_server(
	struct rf_client *client,
	unsigned op,
	const struct rf_registration *entry,
	uint32_t *ticket)
{
	struct mj_value *body;
	struct mj_value *server;
	int error;

	body = mj_new(MJ_OBJECT);
	if (body == NULL)
		return ENOMEM;
	server = mj_new(MJ_OBJECT);
	if (server == NULL) {
		mj_free(body);
		return ENOMEM;
	}
	error = mj_attach(body, "server", server);
	if (error != 0) {
		mj_free(server);
		mj_free(body);
		return ENOMEM;
	}
	error = rf_registration_to_json(entry, server);
	if (error != 0) {
		mj_free(body);
		return error;
	}

	return client_queue(client, op, body, entry->id, ticket);
}

/* A body with a registration's id. */
static struct mj_value *
client_body(
	const char *id)
{
	struct mj_value *body;
	int error;

	body = mj_new(MJ_OBJECT);
	if (body == NULL)
		return NULL;
	error = ol_json_set_text(body, "id", id);
	if (error != 0) {
		mj_free(body);
		return NULL;
	}
	return body;
}

/* Sends ANSWER from one buffer, which is wiped. */
static int
client_respond(
	struct rf_client *client,
	uint32_t number,
	const char *action,
	int yes,
	const char *user,
	const char *secret,
	int remember)
{
	char body[CLIENT_ANSWER_SIZE];
	size_t used;
	size_t index;
	size_t length;
	int found;
	int fine;
	int error;

	/* Only a question that is shown. */
	found = 0;
	for (index = 0U; index < client->question_count; index++) {
		if (client->questions[index].number == number) {
			found = 1;
			break;
		}
	}
	if (found == 0)
		return ENOENT;
	if (client->state != RF_CLIENT_READY || client->watch == NULL)
		return ENOTCONN;

	/* What the parent takes: text of a bounded length. */
	if (user != NULL) {
		length = strlen(user);
		fine = client_utf8_fine(user);
		if (fine == 0)
			return EILSEQ;
		if (length > CLIENT_USER_MOST)
			return EMSGSIZE;
	}
	if (secret != NULL) {
		length = strlen(secret);
		fine = client_utf8_fine(secret);
		if (fine == 0)
			return EILSEQ;
		if (length > CLIENT_SECRET_MOST)
			return EMSGSIZE;
	}

	/* Written by hand, so that no copy of the secret is made on the way. */
	used = (size_t)snprintf(body,
				sizeof(body),
				"{\"number\":%lu,\"action\":\"%s\",\"yes\":%s,\"remember\":%s",
				(unsigned long)number,
				action,
				yes != 0 ? "true" : "false",
				remember != 0 ? "true" : "false");
	if (user != NULL && user[0] != '\0')
		client_append_string(body, sizeof(body), &used, ",\"user\":\"", user);
	if (secret != NULL)
		client_append_string(body, sizeof(body), &used, ",\"secret\":\"", secret);
	body[used] = '}';
	body[used + 1U] = '\0';
	error = ol_watch_send(client->watch, 0U, RF_OP_ANSWER, body, NULL);
	explicit_bzero(body, sizeof(body));
	if (error != 0)
		return error;

	/* The question is over here; a list read before the parent knew does not bring it back. */
	client->answered[client->answered_next % CLIENT_ANSWERED_MOST] = number;
	client->answered_next++;
	client->question_count--;
	memmove(&client->questions[index], &client->questions[index + 1U], (client->question_count - index) * sizeof(client->questions[0]));
	client->changed |= RF_CLIENT_CHANGED_QUESTIONS;

	/* Succeeded: the answer is on its way. */
	return 0;
}

/* Tells whether text is UTF-8 without overlong forms or surrogates. */
static int
client_utf8_fine(
	const char *text)
{
	const unsigned char *at;
	unsigned lead;
	unsigned more;
	unsigned long value;
	unsigned long least;
	unsigned index;

	for (at = (const unsigned char *)text; *at != '\0'; at += more + 1U) {
		lead = *at;
		if (lead < 0x80U) {
			more = 0U;
			continue;
		}

		/* The length and the least value of a sequence that starts so. */
		if ((lead & 0xe0U) == 0xc0U) {
			more = 1U;
			value = lead & 0x1fU;
			least = 0x80UL;
		} else if ((lead & 0xf0U) == 0xe0U) {
			more = 2U;
			value = lead & 0x0fU;
			least = 0x800UL;
		} else if ((lead & 0xf8U) == 0xf0U) {
			more = 3U;
			value = lead & 0x07U;
			least = 0x10000UL;
		} else {
			return 0;
		}
		for (index = 1U; index <= more; index++) {
			if ((at[index] & 0xc0U) != 0x80U)
				return 0;
			value = (value << 6) | (at[index] & 0x3fU);
		}
		if (value < least || value > 0x10ffffUL)
			return 0;
		if (value >= 0xd800UL && value <= 0xdfffUL)
			return 0;
	}

	return 1;
}

/*
 * Appends a field that holds a string to a JSON message: head is the name up to
 * the string's opening quote, text is escaped.  The sizes above keep it all in
 * the buffer.
 */
static void
client_append_string(
	char *out,
	size_t size,
	size_t *used,
	const char *head,
	const char *text)
{
	static const char digits[] = "0123456789abcdef";
	const unsigned char *at;
	unsigned value;

	/* The name, as it is. */
	for (at = (const unsigned char *)head; *at != '\0' && *used + 8U < size; at++)
		out[(*used)++] = (char)*at;

	/* The text: a quote, a backslash and a control character are escaped. */
	for (at = (const unsigned char *)text; *at != '\0' && *used + 8U < size; at++) {
		value = *at;
		if (value == '"' || value == '\\') {
			out[(*used)++] = '\\';
			out[(*used)++] = (char)value;
		} else if (value < 0x20U) {
			out[(*used)++] = '\\';
			out[(*used)++] = 'u';
			out[(*used)++] = '0';
			out[(*used)++] = '0';
			out[(*used)++] = digits[value >> 4];
			out[(*used)++] = digits[value & 0x0fU];
		} else {
			out[(*used)++] = (char)value;
		}
	}

	/* The end of the string. */
	out[(*used)++] = '"';
}
