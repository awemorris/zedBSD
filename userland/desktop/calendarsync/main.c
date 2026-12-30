/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * calendarsync: the daemon that keeps the calendars of online accounts in each
 * account's table, under $HOME/.local/share/keiland/calendar/<account>/.  The
 * compositor starts it when an account is used for calendars.
 *
 * The loop, the account threads and the control socket are libonline's; this
 * file gives it the calendar's part.  While no window of Calendar looks, it
 * also tells the alarms of every calendar (alarms.c reads and words them on a
 * thread of its own; they are given to the desktop from the main thread, and
 * a press on one opens Calendar at its day).
 */

#include "userland/desktop/calendarsync/calendarsync.h"

#include "userland/desktop/calendar/words.h"
#include "userland/desktop/calendar/core/zone.h"
#include "userland/desktop/calendarsync/alarms.h"

#include <keiland/keiland_settings.h>
#include <keiland/keiland_tr.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <wayland-client.h>

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* How many requests a minute Google's calendars take from one account. */
#define CS_GOOGLE_BUDGET	300U

/* The notifications remembered for their press. */
#define CS_POSTED_MAX		64U

/* The waits between the main thread's looks at the alarms (milliseconds), and how near an alarm makes them short (seconds). */
#define CS_TICK_SOON_MS		1000
#define CS_TICK_IDLE_MS		30000
#define CS_SOON_S		60

/* How often the desktop's language is looked at again (milliseconds). */
#define CS_WORDS_MS		30000

/* A notification posted: the request's number until the desktop tells the notification's, and the day it opens. */
struct cs_posted {
	uint32_t request;
	uint32_t id;
	char show[12];
};

/*
 * What the main thread keeps for the alarms: the thread of alarms.c, the
 * connection the language is read on, and the notifications posted.
 */
static struct {
	struct cs_alarms *alarms;
	struct wl_display *display;
	struct kl_settings *settings;
	int64_t words_at;
	struct cs_posted posted[CS_POSTED_MAX];
	size_t posted_next;
} telling;

/* Guards telling.alarms, which the accounts' threads read. */
static pthread_mutex_t telling_lock = PTHREAD_MUTEX_INITIALIZER;

static unsigned calendar_budget(unsigned service);
static int64_t calendar_tick(struct ol_daemon *daemon, struct kl_system *system, int64_t now);
static int calendar_alarms_start(void);
static void calendar_words(int64_t now);
static int calendar_notify(struct kl_system *system, const struct ce_say *say);
static void calendar_notified(struct ol_daemon *daemon, const struct kl_notify_event *event);
static void calendar_open(const char *show);

static struct ol_daemon_kind kind = {
	.name = "calendar",
	.use = KL_ONLINE_USE_CALENDAR,
	.parallel = 1U,
	.budget = calendar_budget,
	.queue = &cs_queue_ops,
	.begin = cs_begin,
	.round = cs_round,
	.end = cs_end,
	.front_ms = 60000,
	.back_ms = 900000,
	.battery_ms = 1800000,
	.tick = calendar_tick,
	.notified = calendar_notified
};

/*
 * Runs the daemon until it is told to end or no account needs it.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* The services' addresses, then libonline's loop. */
	kind.services = cs_services(&kind.service_count);
	status = ol_daemon_main(&kind, argc, argv);

	/* Succeeded: the loop's own exit status. */
	return status;
}

/*
 * Has the alarms look again: a table was written (on an account's thread).
 */
void
cs_table_written(
	void)
{
	(void)pthread_mutex_lock(&telling_lock);
	cs_alarms_changed(telling.alarms);
	(void)pthread_mutex_unlock(&telling_lock);
}

/* Gives the requests a minute of a service's account; 0: no limit of ours. */
static unsigned
calendar_budget(
	unsigned service)
{
	/* Google counts requests by the minute. */
	if (service == KL_ONLINE_SERVICE_GOOGLE)
		return CS_GOOGLE_BUDGET;

	/* Succeeded: the others say when to wait. */
	return 0U;
}

/*
 * Gives the desktop the alarms the thread found, on the main thread; returns
 * when to look again: at once while one is near, else in half a minute.
 */
static int64_t
calendar_tick(
	struct ol_daemon *daemon,
	struct kl_system *system,
	int64_t now)
{
	struct ce_say says[CE_SAY_MAX];
	int64_t wall;
	int64_t next;
	size_t count;
	size_t at;
	int refused;
	int status;
	int taken;

	(void)daemon;
	if (telling.alarms == NULL) {
		status = calendar_alarms_start();
		if (status != 0)
			return now + CS_TICK_IDLE_MS;
	}
	if (telling.words_at == 0 || now - telling.words_at >= CS_WORDS_MS)
		calendar_words(now);

	/* What the thread found; one refused has them all said again. */
	taken = cs_alarms_take(telling.alarms, says, &count);
	if (taken) {
		refused = 0;
		for (at = 0; at < count; at++) {
			status = calendar_notify(system, &says[at]);
			if (status != 0)
				refused = 1;
		}
		cs_alarms_answer(telling.alarms, refused);
	}

	/* The next alarm decides how soon to come back. */
	wall = (int64_t)time(NULL);
	next = cs_alarms_next(telling.alarms);
	if (next != INT64_MAX && next - wall <= CS_SOON_S)
		return now + CS_TICK_SOON_MS;

	/* Succeeded: nothing near. */
	return now + CS_TICK_IDLE_MS;
}

/* Starts the alarms' thread on the user's calendars; 0 or an errno. */
static int
calendar_alarms_start(
	void)
{
	struct cs_alarms *alarms;
	char kind_directory[PATH_MAX];
	char root[PATH_MAX];
	const char *home;
	int written;
	int error;

	error = ol_kind_directory("calendar", kind_directory, sizeof(kind_directory));
	if (error != 0)
		return error;
	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return ENOENT;
	written = snprintf(root, sizeof(root), "%s/Documents/Calendar", home);
	if (written < 0 || (size_t)written >= sizeof(root))
		return ENAMETOOLONG;
	alarms = NULL;
	error = cs_alarms_open(kind_directory, root, &alarms);
	if (error != 0)
		return error;
	(void)pthread_mutex_lock(&telling_lock);
	telling.alarms = alarms;
	(void)pthread_mutex_unlock(&telling_lock);

	/* Succeeded: the thread waits for the words. */
	return 0;
}

/* Reads the desktop's language again and gives the thread its words; English without a desktop to ask. */
static void
calendar_words(
	int64_t now)
{
	struct ce_words words;
	int status;

	telling.words_at = now;
	if (telling.display == NULL) {
		telling.display = wl_display_connect(NULL);
		if (telling.display != NULL)
			telling.settings = kl_settings_open(telling.display, NULL);
		if (telling.settings != NULL)
			(void)kl_tr_follow(telling.settings, "calendar", NULL, NULL);
	} else if (telling.settings != NULL) {
		/* The changes the desktop told since the last look. */
		status = wl_display_roundtrip(telling.display);
		if (status >= 0)
			(void)kl_settings_dispatch(telling.settings);
	}
	cal_words(&words);
	cs_alarms_words(telling.alarms, &words);
}

/* Posts one alarm, showing only that there is one on the lock screen; 0 or an errno. */
static int
calendar_notify(
	struct kl_system *system,
	const struct ce_say *say)
{
	struct kl_notification notification;
	struct cs_posted *posted;
	struct ce_words words;
	uint32_t request;
	int error;

	cal_words(&words);
	memset(&notification, 0, sizeof(notification));
	notification.app = "calendar";
	notification.title = say->title;
	notification.body = say->body;
	notification.flags = KL_NOTIFY_ACTION;
	request = 0;
	error = kl_system_notify_lock(system, &notification, words.locked, &request);
	if (error != 0)
		return error;

	/* Remembered for its press. */
	posted = &telling.posted[telling.posted_next];
	telling.posted_next = (telling.posted_next + 1U) % CS_POSTED_MAX;
	memset(posted, 0, sizeof(*posted));
	posted->request = request;
	(void)snprintf(posted->show, sizeof(posted->show), "%s", say->show);

	/* Succeeded: the desktop has it. */
	return 0;
}

/* Opens Calendar at the day of a notification pressed, today for one not remembered. */
static void
calendar_notified(
	struct ol_daemon *daemon,
	const struct kl_notify_event *event)
{
	struct ce_time clock;
	char today[24];
	const char *show;
	size_t at;
	int east;

	(void)daemon;
	for (at = 0; at < CS_POSTED_MAX; at++) {
		if (event->kind == KL_NOTIFY_POSTED && telling.posted[at].request != 0U && telling.posted[at].request == event->request) {
			telling.posted[at].id = event->id;
			return;
		}
	}
	if (event->kind != KL_NOTIFY_ACTIVATED)
		return;

	/* The day of that notification, or today's. */
	show = NULL;
	for (at = 0; at < CS_POSTED_MAX; at++) {
		if (telling.posted[at].id != 0U && telling.posted[at].id == event->id)
			show = telling.posted[at].show;
	}
	if (show == NULL) {
		ce_zone_clock(ce_zone_system(), (int64_t)time(NULL), &clock, &east);
		(void)snprintf(today, sizeof(today), "%04d-%02d-%02d", clock.year, clock.month, clock.day);
		show = today;
	}
	calendar_open(show);
}

/* Starts Calendar on a day, detached, so that nothing is left to wait for. */
static void
calendar_open(
	const char *show)
{
	char argument[32];
	char *arguments[3];
	pid_t child;
	pid_t grandchild;
	int status;

	(void)snprintf(argument, sizeof(argument), "--show=%s", show);
	arguments[0] = (char *)"calendar";
	arguments[1] = argument;
	arguments[2] = NULL;
	child = fork();
	if (child < 0)
		return;
	if (child == 0) {
		grandchild = fork();
		if (grandchild == 0) {
			(void)execvp(arguments[0], arguments);
			_exit(127);
		}
		_exit(0);
	}
	(void)waitpid(child, &status, 0);
}
