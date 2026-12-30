/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of who the compositor hears telling of new mail
 * (userland/desktop/wayland/mail-shell.c): the mail daemon it started on a
 * lent connection (online-daemons.c and client-lend.c, run as they are), and
 * a window of Mail; not another program, not a daemon of an earlier start.
 * The lent connection itself is checked too: read without waiting, its
 * display object, and the descriptor closed when it cannot be made.
 *
 * Built and run by tests/wayland-mail-sender-host-test.sh.
 */

#include "userland/desktop/wayland/kwl.h"
#include "userland/desktop/wayland/role.h"
#include "userland/desktop/wayland/backend/keiland-backend.h"

#include "userland/desktop/libkeiland/system/kl-system-protocol.h"

#include <keiland/keiland_online_account.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned test_checks;
static unsigned test_failures;
static uint64_t fake_now_ms = 1000ULL;
static int fake_create_error;
static pid_t next_fake_pid = 10000;
static pid_t last_pid;
static uint64_t last_lent_number;
static unsigned lent_starts;

/* What the events told: the last result of a request, and the mails a listener heard. */
static uint32_t last_result;
static unsigned mails_told;

/* Real kill, for programs that are not the fake ones. */
int __real_kill(pid_t pid, int sig);

/* Swallows the signals to the fake daemons. */
int
__wrap_kill(
	pid_t pid,
	int sig)
{
	if (pid >= 10000)
		return 0;
	return __real_kill(pid, sig);
}

/* A monotonic clock the test moves. */
uint64_t
kwl_milliseconds(
	void)
{
	return fake_now_ms;
}

/* The wake timer is not waited for here. */
void
kwl_timer_wake_at(
	struct kwl_server *server,
	struct kwl_timer *timer,
	const char *name,
	uint64_t at_ms)
{
	(void)server;
	(void)timer;
	(void)name;
	(void)at_ms;
}

/* The mail daemon's key and the browser's permission are on. */
int
kwl_settings_number(
	struct kwl_server *server,
	const char *name,
	int *number)
{
	(void)server;
	if (strcmp(name, "test.mail.bg") == 0 || strcmp(name, "mail.codes.browser") == 0) {
		*number = 1;
		return 0;
	}
	return ENOENT;
}

/* No daemon is started as a command here. */
int
kwl_spawn(
	struct kwl_server *server,
	const char *command,
	kwl_spawn_fn *then,
	void *context)
{
	(void)server;
	(void)command;
	(void)then;
	(void)context;
	return ENOSYS;
}

/* The lent start: the program's end is closed and it "starts". */
int
kwl_spawn_connected(
	struct kwl_server *server,
	const char *path,
	const char *argument,
	int descriptor,
	kwl_spawn_fn *then,
	void *context)
{
	struct kwl_client *client;

	(void)path;
	(void)argument;
	(void)close(descriptor);

	/* The connection just lent is the newest. */
	client = server->clients;
	last_lent_number = client->number;
	lent_starts++;
	last_pid = next_fake_pid++;
	then(server, last_pid, 0, context);
	return 0;
}

/* Makes an object of a client, or fails when asked. */
struct kwl_object *
kwl_create(
	struct kwl_client *client,
	uint32_t id,
	enum kwl_kind kind,
	uint32_t version)
{
	struct kwl_object *object;

	if (fake_create_error != 0)
		return NULL;
	object = calloc(1U, sizeof(*object));
	if (object == NULL)
		return NULL;
	object->client = client;
	object->id = id;
	object->kind = kind;
	object->version = version;
	object->next = client->objects;
	client->objects = object;
	return object;
}

/* Finds an object of a client by its ID. */
struct kwl_object *
kwl_find(
	struct kwl_client *client,
	uint32_t id)
{
	struct kwl_object *object;

	for (object = client->objects; object != NULL; object = object->next) {
		if (object->id == id)
			return object;
	}
	return NULL;
}

/* Marks an object gone. */
void
kwl_object_destroy(
	struct kwl_object *object)
{
	object->dead = 1U;
}

/* Ends a client: its objects, its place among the clients, its descriptor. */
void
kwl_client_destroy(
	struct kwl_client *client)
{
	struct kwl_client **link;
	struct kwl_object *object;

	while (client->objects != NULL) {
		object = client->objects;
		client->objects = object->next;
		free(object);
	}
	link = &client->server->clients;
	while (*link != NULL && *link != client)
		link = &(*link)->next;
	if (*link == client)
		*link = client->next;
	if (client->fd >= 0)
		(void)close(client->fd);
	free(client);
}

/* Notes the events mail-shell.c sends. */
int
kwl_emit(
	struct kwl_client *client,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	uint32_t words[3];

	(void)client;
	(void)object;
	if (opcode == KL_SYSTEM_MAIL_EVENT_RESULT && size == sizeof(words)) {
		memcpy(words, payload, sizeof(words));
		last_result = words[1];
	}
	if (opcode == KL_SYSTEM_MAIL_EVENT_MAIL)
		mails_told++;
	return 0;
}

static void
check(
	int ok,
	const char *what)
{
	test_checks++;
	if (ok)
		return;
	test_failures++;
	printf("FAIL: %s\n", what);
}

/* A client the socket accepted: a mail object, and a window of app_id when given. */
static struct kwl_client *
accepted(
	struct kwl_server *server,
	const char *app_id)
{
	struct kwl_client *client;
	struct kwl_object *surface;

	client = calloc(1U, sizeof(*client));
	if (client == NULL)
		exit(1);
	client->server = server;
	client->fd = -1;
	client->number = ++server->client_serial;
	client->next = server->clients;
	server->clients = client;
	(void)kwl_create(client, 2U, KWL_SYSTEM_MAIL, 21U);
	if (app_id != NULL) {
		surface = kwl_create(client, 3U, KWL_SURFACE, 1U);
		(void)snprintf(surface->app_id, sizeof(surface->app_id), "%s", app_id);
	}
	return client;
}

/* Appends one wire string to a request. */
static size_t
put_string(
	unsigned char *bytes,
	size_t offset,
	const char *text)
{
	uint32_t length;
	size_t padded;

	length = (uint32_t)strlen(text) + 1U;
	padded = ((size_t)length + 3U) & ~(size_t)3U;
	memcpy(bytes + offset, &length, sizeof(length));
	memset(bytes + offset + 4U, 0, padded);
	memcpy(bytes + offset + 4U, text, length - 1U);
	return offset + 4U + padded;
}

/* Tells of a message as this client; 1: heard by the listener, 0: refused and told to no one. */
static int
tell(
	struct kwl_client *client)
{
	unsigned char bytes[256];
	struct kwl_object *mail;
	uint32_t request;
	size_t size;
	unsigned before;
	int error;

	mail = kwl_find(client, 2U);
	if (mail == NULL)
		mail = kwl_create(client, 2U, KWL_SYSTEM_MAIL, 21U);
	request = 7U;
	memcpy(bytes, &request, sizeof(request));
	size = put_string(bytes, 4U, "account");
	size = put_string(bytes, size, "sender");
	size = put_string(bytes, size, "subject");
	size = put_string(bytes, size, "123456");
	before = mails_told;
	last_result = 0xffffffffU;
	error = kwl_mail_request(mail, KL_SYSTEM_MAIL_ARRIVED, bytes, size);
	check(error == 0, "arrived is well formed");
	if (last_result == KL_SYSTEM_RESULT_OK) {
		check(mails_told == before + 1U, "an accepted message reaches the listener");
		return 1;
	}
	check(last_result == KL_SYSTEM_RESULT_INVALID, "a refused message is answered INVALID");
	check(mails_told == before, "a refused message reaches no one");
	return 0;
}

/* The lent connection by itself. */
static void
lend_checks(
	struct kwl_server *server)
{
	struct kwl_client *client;
	uint64_t serial;
	int pair[2];
	int flags;
	int error;

	error = socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair);
	check(error == 0, "pair");
	serial = server->client_serial;
	client = kwl_client_lend(server, pair[0]);
	check(client != NULL && client->number == serial + 1U && server->clients == client, "a lent client is among the clients with a new number");
	if (client == NULL)
		return;
	flags = fcntl(pair[0], F_GETFL);
	check((flags & O_NONBLOCK) != 0, "a lent connection is read without waiting");
	check(kwl_find(client, 1U) != NULL && kwl_find(client, 1U)->kind == KWL_DISPLAY, "its display object is there");
	kwl_client_destroy(client);
	(void)close(pair[1]);

	error = socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair);
	check(error == 0, "pair");
	fake_create_error = 1;
	errno = 0;
	client = kwl_client_lend(server, pair[0]);
	fake_create_error = 0;
	check(client == NULL && errno == ENOMEM, "without its display there is no client");
	check(fcntl(pair[0], F_GETFD) < 0, "its descriptor is closed");
	check(server->clients == NULL, "and it is not among the clients");
	(void)close(pair[1]);

	errno = 0;
	client = kwl_client_lend(server, -1);
	check(client == NULL && errno == EBADF, "a descriptor that cannot be set up is told by errno");
}

int
main(
	int argc,
	char **argv)
{
	struct kwl_online_daemon_spec specs[3];
	struct kwl_server *server;
	struct kwl_client *daemon;
	struct kwl_client *older;
	struct kwl_client *window;
	struct kwl_client *other;
	struct kwl_client *windowless;
	struct kwl_client *listener;
	struct kwl_object manager;
	unsigned char bytes[64];
	char program[300];
	uint32_t word;
	size_t size;
	int descriptor;
	int error;

	if (argc != 2) {
		printf("usage: %s OUTDIR\n", argv[0]);
		return 2;
	}
	server = calloc(1U, sizeof(*server));
	if (server == NULL)
		return 1;
	lend_checks(server);

	/* The daemon table: mail on a lent connection, the others not installed. */
	(void)snprintf(program, sizeof(program), "%s/mailsync", argv[1]);
	descriptor = open(program, O_WRONLY | O_CREAT | O_TRUNC, 0700);
	check(descriptor >= 0, "a program to start");
	(void)close(descriptor);
	specs[0].use = KL_ONLINE_USE_MAIL;
	specs[0].kind = "mail";
	specs[0].program = program;
	specs[0].key = "test.mail.bg";
	specs[0].lent = 1U;
	specs[1].use = KL_ONLINE_USE_CALENDAR;
	specs[1].kind = "calendar";
	specs[1].program = "/nonexistent";
	specs[1].key = NULL;
	specs[1].lent = 0U;
	specs[2].use = KL_ONLINE_USE_STORAGE;
	specs[2].kind = "cloud";
	specs[2].program = "/nonexistent";
	specs[2].key = NULL;
	specs[2].lent = 0U;
	kwl_online_daemons_set_specs(specs, 3U);
	server->session = 1;
	server->role = KWL_ROLE_NORMAL;
	kwl_online_daemons_tick(server);
	check(lent_starts == 1U, "the mail daemon is started on a lent connection");
	daemon = server->clients;
	check(daemon != NULL && daemon->number == last_lent_number, "its client is there");

	/* A browser listens through a manager's mail object. */
	listener = accepted(server, NULL);
	memset(&manager, 0, sizeof(manager));
	manager.client = listener;
	manager.version = 21U;
	word = 4U;
	error = kwl_mail_create(&manager, (const unsigned char *)&word, sizeof(word));
	check(error == 0, "a listener's mail object");
	word = 1U;
	memcpy(bytes, &word, sizeof(word));
	size = put_string(bytes, 4U, "browser");
	error = kwl_mail_request(kwl_find(listener, 4U), KL_SYSTEM_MAIL_LISTEN, bytes, size);
	check(error == 0 && last_result == KL_SYSTEM_RESULT_OK, "it listens");

	/* Who is heard. */
	window = accepted(server, "mailer");
	other = accepted(server, "editor");
	windowless = accepted(server, NULL);
	check(tell(daemon) == 1, "the daemon the compositor started is heard without a window");
	check(tell(window) == 1, "a window of Mail is heard");
	check(tell(other) == 0, "another program's window is not heard");
	check(tell(windowless) == 0, "a client without a window is not heard");

	/* The daemon ends and starts again: the earlier connection is not the daemon any more. */
	older = daemon;
	check(kwl_online_daemons_child_ended(server, (long)last_pid, 1 << 8) == 1, "the daemon ends");
	check(tell(older) == 0, "an ended daemon's connection is not heard");
	fake_now_ms += 2000ULL;
	kwl_online_daemons_tick(server);
	check(lent_starts == 2U, "it starts again");
	daemon = server->clients;
	check(tell(older) == 0, "an earlier daemon's connection is not heard");
	check(tell(daemon) == 1, "the new daemon is heard");

	/* Gone. */
	kwl_online_daemons_close(server);
	while (server->clients != NULL)
		kwl_client_destroy(server->clients);
	free(server);
	printf("mail-sender: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;
	return 0;
}
