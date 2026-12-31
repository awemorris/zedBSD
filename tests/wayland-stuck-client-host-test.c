/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of ending a client that does not respond: the real
 * toplevel.c and notify-system.c, with the connection's process, the
 * notifications and kill() faked, and the rest of the compositor left out.
 * A close button pressed on a client that answers its ping must do nothing
 * else; one that stays silent is offered to be ended once, and a click of
 * that offer ends its process only while it is still silent and connected.
 *
 * Built and run by wayland-stuck-client-host-test.sh.
 */

#include "kwl.h"
#include "notify.h"
#include "toplevel.h"

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int __wrap_kill(pid_t pid, int number);

/* The server under test, its clients and their objects. */
static struct kwl_server test_server;
static struct kwl_client test_clients[3];
static struct kwl_object test_wms[3];
static struct kwl_object test_surfaces[3];
static struct kwl_object test_toplevels[3];
static struct kwl_object test_roles[3];

/* The clock, the next serial and the pings' timer's function. */
static uint64_t test_now;
static uint32_t test_serial;
static kwl_timer_fire_fn *test_fire;

/* The close events sent, and the process of the connection asked about. */
static unsigned test_closes;
static pid_t test_pid;
static int test_pid_error;

/* The notifications posted and dismissed. */
static unsigned test_posts;
static unsigned test_dismissals;
static uint32_t test_dismissed;
static unsigned test_flags;
static char test_title[256];
static char test_body[256];

/* The signals that would have been sent, and what kill() answers. */
static unsigned test_kills;
static pid_t test_killed;
static int test_signal;
static int test_kill_error;

/* The commands started. */
static unsigned test_spawns;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

int
kwl_emit(struct kwl_client *client, uint32_t object, uint32_t opcode, const void *payload, size_t size)
{
	(void)client;
	(void)payload;
	(void)size;

	/* The toplevel's close is opcode 1 of the toplevel's object. */
	if (object == 30U && opcode == 1U)
		test_closes++;
	return 0;
}

uint32_t kwl_next_serial(struct kwl_server *server) { (void)server; return ++test_serial; }
uint64_t kwl_milliseconds(void) { return test_now; }
void kwl_timer_init(struct kwl_timer *timer, const char *name, kwl_timer_fire_fn *fire) { (void)name; timer->fire = fire; test_fire = fire; }
void kwl_timer_set(struct kwl_server *server, struct kwl_timer *timer, uint64_t at_ms) { (void)server; (void)timer; (void)at_ms; }
const char *kl_tr(const char *text) { return text; }

int
kl_tr_format(char *out, size_t size, const char *pattern, ...)
{
	const char *argument;
	const char *mark;
	va_list arguments;

	va_start(arguments, pattern);
	argument = va_arg(arguments, const char *);
	va_end(arguments);
	mark = strstr(pattern, "{1}");
	if (mark == NULL)
		return snprintf(out, size, "%s", pattern);
	return snprintf(out, size, "%.*s%s%s", (int)(mark - pattern), pattern, argument, mark + 3);
}

uint32_t
kwl_notify_post_system(struct kwl_server *server, const char *title, const char *body, unsigned flags)
{
	(void)server;
	test_posts++;
	test_flags = flags;
	snprintf(test_title, sizeof(test_title), "%s", title);
	snprintf(test_body, sizeof(test_body), "%s", body);
	return test_posts;
}

int
kwl_notify_dismiss_id(struct kwl_server *server, uint32_t id)
{
	(void)server;
	test_dismissals++;
	test_dismissed = id;
	return 0;
}

int
kwl_spawn(struct kwl_server *server, const char *command, kwl_spawn_fn *then, void *context)
{
	(void)command;
	test_spawns++;
	then(server, 77, 0, context);
	return 0;
}

int
kl_backend_peer_pid(int descriptor, pid_t *pid)
{
	(void)descriptor;
	*pid = test_pid;
	return test_pid_error;
}

int
__wrap_kill(pid_t pid, int number)
{
	test_kills++;
	test_killed = pid;
	test_signal = number;
	if (test_kill_error != 0) {
		errno = test_kill_error;
		return -1;
	}
	return 0;
}

/* Counts one check and says a failed one. */
static void
test_check(
	int passed,
	const char *what)
{
	test_checks++;
	if (passed)
		return;
	test_failures++;
	fprintf(stderr, "FAIL: %s\n", what);
}

/* A fresh server with three clients, each with a shell binding and a titled window. */
static void
test_reset(
	void)
{
	unsigned index;

	memset(&test_server, 0, sizeof(test_server));
	memset(test_clients, 0, sizeof(test_clients));
	memset(test_wms, 0, sizeof(test_wms));
	memset(test_surfaces, 0, sizeof(test_surfaces));
	memset(test_toplevels, 0, sizeof(test_toplevels));
	memset(test_roles, 0, sizeof(test_roles));
	for (index = 0U; index < 3U; index++) {
		test_clients[index].server = &test_server;
		test_clients[index].number = index + 1U;
		test_clients[index].fd = 10 + (int)index;
		test_clients[index].objects = &test_wms[index];
		test_wms[index].kind = KWL_WM;
		test_wms[index].id = 10U;
		test_wms[index].next = &test_surfaces[index];
		test_surfaces[index].kind = KWL_SURFACE;
		test_surfaces[index].id = 20U;
		test_surfaces[index].client = &test_clients[index];
		test_surfaces[index].role = &test_roles[index];
		snprintf(test_surfaces[index].title, sizeof(test_surfaces[index].title), "long.txt — Text Editor");
		test_roles[index].top = &test_toplevels[index];
		test_toplevels[index].id = 30U;
		if (index > 0U)
			test_clients[index - 1U].next = &test_clients[index];
	}
	test_server.clients = &test_clients[0];
	test_now = 1000U;
	test_closes = 0U;
	test_pid = 4242;
	test_pid_error = 0;
	test_posts = 0U;
	test_dismissals = 0U;
	test_dismissed = 0U;
	test_title[0] = '\0';
	test_body[0] = '\0';
	test_kills = 0U;
	test_kill_error = 0;
	test_spawns = 0U;
}

/* Lets the pings' time run out and fires the timer. */
static void
test_time_out(
	void)
{
	test_now += 6000U;
	test_fire(&test_server, &test_server.ping_timer);
}

/* A press of the first client's close button. */
static void
test_close(
	void)
{
	kwl_toplevel_close_ask(&test_surfaces[0]);
}

int
main(
	void)
{
	unsigned index;
	uint32_t stuck;
	uint32_t command;

	/* A client that answers: the close goes, no notification. */
	test_reset();
	test_close();
	test_check(test_closes == 1U, "the close event is sent");
	kwl_ping_pong(&test_clients[0], test_clients[0].ping_serial);
	test_time_out();
	test_check(test_posts == 0U, "a client that answers is not offered to be ended");

	/* A press on a window pings too; it offers nothing. */
	test_reset();
	kwl_ping_send(&test_clients[0]);
	test_time_out();
	test_check(test_clients[0].unresponsive == 1U, "a silent client is marked");
	test_check(test_posts == 0U, "no offer without a press of close");

	/* A silent client: one notification when the ping's time ends. */
	test_reset();
	test_close();
	test_check(test_posts == 0U, "no offer before the ping's time ends");
	test_time_out();
	test_check(test_posts == 1U, "offered once when the time ends");
	test_check(strcmp(test_title, "long.txt — Text Editor is not responding") == 0, "the title names the window");
	test_check(strcmp(test_body, "Click here to force it to quit. Unsaved work in it is lost.") == 0, "the body says what a click does");
	test_check(test_flags == (KWL_NOTIFY_ACTION | KWL_NOTIFY_URGENT), "an urgent notification with an action");
	stuck = 1U;

	/* Pressed again while it shows: the old one goes, one remains. */
	test_close();
	test_check(test_dismissals == 1U && test_dismissed == stuck, "the earlier notification is taken down");
	test_check(test_posts == 2U, "and one is posted in its place");

	/* The click ends the process with SIGKILL, once. */
	kwl_notify_system_activated(&test_server, 2U);
	test_check(test_kills == 1U && test_killed == 4242 && test_signal == SIGKILL, "the click ends the process");
	kwl_notify_system_activated(&test_server, 2U);
	test_check(test_kills == 1U, "a second click does nothing");

	/* An already unresponsive client is offered at once. */
	test_reset();
	kwl_ping_send(&test_clients[0]);
	test_time_out();
	test_close();
	test_check(test_posts == 1U, "an unresponsive window's close offers at once");

	/* Dismissed by its own sign, then close again: offered again. */
	test_close();
	test_check(test_posts == 2U, "offered again after it was dismissed");

	/* The client answers after the notification: the click does nothing. */
	test_reset();
	test_close();
	test_time_out();
	kwl_ping_pong(&test_clients[0], test_clients[0].ping_serial);
	kwl_notify_system_activated(&test_server, 1U);
	test_check(test_kills == 0U, "a client that answers again is not ended");

	/* A pong to no ping does not take the request back. */
	test_reset();
	test_close();
	kwl_ping_pong(&test_clients[0], test_clients[0].ping_serial + 100U);
	test_time_out();
	test_check(test_posts == 1U, "a stale pong leaves the offer to come");

	/* The client gone before the click. */
	test_reset();
	test_close();
	test_time_out();
	test_server.clients = &test_clients[1];
	kwl_notify_system_activated(&test_server, 1U);
	test_check(test_kills == 0U, "a gone client is not signalled");

	/* No process number, an impossible one, or the compositor's own. */
	test_reset();
	test_pid_error = ENOSYS;
	test_close();
	test_time_out();
	test_check(test_posts == 0U, "no offer without a process number");
	test_reset();
	test_pid = 1;
	test_close();
	test_time_out();
	test_check(test_posts == 0U, "no offer for process 1");
	test_reset();
	test_pid = getpid();
	test_close();
	test_time_out();
	test_check(test_posts == 0U, "no offer for the compositor itself");

	/* The input method the compositor made itself. */
	test_reset();
	test_clients[0].ime = 1U;
	test_close();
	test_time_out();
	test_check(test_posts == 0U, "no offer for the input method");

	/* The number is read again at the click. */
	test_reset();
	test_close();
	test_time_out();
	test_pid = 1;
	kwl_notify_system_activated(&test_server, 1U);
	test_check(test_kills == 0U, "the click does not signal process 1");

	/* kill() refused: the window stays, only a line is logged. */
	test_reset();
	test_close();
	test_time_out();
	test_kill_error = EPERM;
	kwl_notify_system_activated(&test_server, 1U);
	test_check(test_kills == 1U, "the click tries once");

	/* A window without a title. */
	test_reset();
	test_surfaces[0].title[0] = '\0';
	test_close();
	test_time_out();
	test_check(strcmp(test_title, "Window is not responding") == 0, "a window without a title is called Window");

	/* A command's notification in the place of a stuck one never signals. */
	test_reset();
	test_close();
	test_time_out();
	test_check(test_posts == 1U, "the stuck notification is there");
	command = 0U;
	for (index = 0U; index < 16U; index++)
		command = kwl_notify_system_post(&test_server, "t", "b", 0U, "true");
	kwl_notify_system_activated(&test_server, command);
	test_check(test_kills == 0U && test_spawns == 1U, "the command's click starts the command and ends nothing");

	/* The result. */
	if (test_failures != 0U) {
		printf("FAIL: %u of %u checks\n", test_failures, test_checks);
		return 1;
	}
	printf("PASS %u checks\n", test_checks);
	return 0;
}
