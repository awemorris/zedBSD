/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * calendarsync: the daemon that keeps the calendars of online accounts in each
 * account's table, under $HOME/.local/share/keiland/calendar/<account>/.  The
 * compositor starts it when an account is used for calendars, or while the
 * setting calendar.background is 1: Calendar sets it when an alarm of this
 * computer is to come, and this daemon sets it to 0 when none is left.
 *
 * The loop, the account threads and the control socket are libonline's; this
 * file gives it the calendar's part.  While no window of Calendar looks, it
 * also tells the alarms of every calendar (alarms.c reads and words them on a
 * thread of its own; they are given to the desktop from the main thread, and
 * a press on one opens Calendar at its day).  It also says when changes wait
 * for the user's choice or an account is a day behind (trouble.c), with how
 * each account is read from its own status; a press opens the changes or
 * Calendar.
 */

#include "userland/desktop/calendarsync/calendarsync.h"

#include "userland/desktop/calendar/date.h"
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

/* The notifications remembered for their press, and what a press opens. */
#define CS_POSTED_MAX		64U
#define CS_OPEN_DAY		0U	/* Calendar at a day */
#define CS_OPEN_UNSENT		1U	/* the changes that wait */
#define CS_OPEN_CALENDAR	2U	/* Calendar */

/* The setting that keeps the daemon without an account. */
#define CS_BACKGROUND_KEY	"calendar.background"

/* The file of what was said of troubles, under the kind's directory. */
#define CS_NOTIFIED_NAME	"notified"

/* The waits between the main thread's looks at the alarms (milliseconds), and how near an alarm makes them short (seconds). */
#define CS_TICK_SOON_MS		1000
#define CS_TICK_IDLE_MS		30000
#define CS_SOON_S		60

/* How often the desktop's language is looked at again (milliseconds). */
#define CS_WORDS_MS		30000

/* A notification posted: the request's number until the desktop tells the notification's, what it opens and the day. */
struct cs_posted {
	uint32_t request;
	uint32_t id;
	unsigned open;
	char show[12];
};

/*
 * What the main thread keeps for the notifications: the thread of alarms.c,
 * the connection the language and the setting go on, the daemon's own status,
 * the accounts counted and not yet judged, and the notifications posted.
 */
static struct {
	struct cs_alarms *alarms;
	struct wl_display *display;
	struct kl_settings *settings;
	int64_t words_at;
	struct ol_watch *watch;
	struct ol_status status;
	struct cs_trouble_seen seen[CS_ALARMS_ACCOUNTS];
	size_t seen_count;
	int seen_waiting;
	char notified[PATH_MAX];
	struct cs_posted posted[CS_POSTED_MAX];
	size_t posted_next;
} telling;

/* Guards telling.alarms, which the accounts' threads read. */
static pthread_mutex_t telling_lock = PTHREAD_MUTEX_INITIALIZER;

static unsigned calendar_budget(unsigned service);
static int64_t calendar_tick(struct ol_daemon *daemon, struct kl_system *system, int64_t now);
static int calendar_alarms_start(void);
static void calendar_words(int64_t now);
static void calendar_background(void);
static int calendar_notify(struct kl_system *system, const struct ce_say *say);
static void calendar_troubles(struct kl_system *system);
static size_t calendar_seen_fill(void);
static int calendar_quiet(const struct ol_status_account *account);
static int calendar_trouble_notify(struct kl_system *system, const struct cs_trouble_seen *seen, unsigned what, size_t changes, int64_t now);
static int calendar_post(struct kl_system *system, const char *title, const char *body, const char *locked, unsigned open, const char *show);
static void calendar_notified(struct ol_daemon *daemon, const struct kl_notify_event *event);
static void calendar_open(const char *argument);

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
	.background = CS_BACKGROUND_KEY,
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
 * Gives the desktop the alarms the thread found and the troubles of the
 * accounts, on the main thread; returns when to look again: at once while an
 * alarm is near, else in half a minute.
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

	/* Nothing more to ring, and what does not work. */
	calendar_background();
	calendar_troubles(system);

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
	static const char *const kinds[1] = { "calendar" };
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
	written = snprintf(telling.notified, sizeof(telling.notified), "%s/%s", kind_directory, CS_NOTIFIED_NAME);
	if (written < 0 || (size_t)written >= sizeof(telling.notified))
		return ENAMETOOLONG;
	alarms = NULL;
	error = cs_alarms_open(kind_directory, root, &alarms);
	if (error != 0)
		return error;

	/* A due alarm wakes the tick at once. */
	cs_alarms_wake_by(alarms, ol_daemon_tick_soon);
	(void)pthread_mutex_lock(&telling_lock);
	telling.alarms = alarms;
	(void)pthread_mutex_unlock(&telling_lock);

	/* Its own status, for how each account is; without it no trouble is said. */
	error = ol_watch_open(kinds, 1U, "calendarsync", NULL, NULL, &telling.watch);
	if (error != 0)
		telling.watch = NULL;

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

/* Turns the setting that keeps the daemon off once no alarm is to come, told once. */
static void
calendar_background(
	void)
{
	int nothing;
	int error;

	if (telling.settings == NULL)
		return;
	nothing = cs_alarms_nothing(telling.alarms);
	if (nothing == 0)
		return;
	error = kl_settings_set_int(telling.settings, CS_BACKGROUND_KEY, 0, NULL);
	if (error == 0)
		(void)wl_display_flush(telling.display);
}

/* Posts one alarm, showing only that there is one on the lock screen; 0 or an errno. */
static int
calendar_notify(
	struct kl_system *system,
	const struct ce_say *say)
{
	struct ce_words words;
	int error;

	cal_words(&words);
	error = calendar_post(system, say->title, say->body, words.locked, CS_OPEN_DAY, say->show);
	if (error != 0)
		return error;

	/* Succeeded: the desktop has it. */
	return 0;
}

/* Says one trouble of the accounts, when new counts came and the daemon's status tells how each account is. */
static void
calendar_troubles(
	struct kl_system *system)
{
	size_t count;
	size_t which;
	size_t changes;
	int64_t now;
	unsigned what;
	int taken;
	int say;
	int error;

	/* The accounts' counts, and the latest status. */
	taken = cs_alarms_seen(telling.alarms, telling.seen, &count);
	if (taken != 0) {
		telling.seen_count = count;
		telling.seen_waiting = 1;
	}
	if (telling.watch != NULL)
		(void)ol_watch_get(telling.watch, 0U, &telling.status);
	if (telling.seen_waiting == 0 || telling.status.running == 0)
		return;
	telling.seen_waiting = 0;
	count = calendar_seen_fill();
	if (count == 0U)
		return;

	/* One thing at a look; not recorded when the desktop did not take it. */
	now = (int64_t)time(NULL);
	say = cs_trouble_look(telling.notified, telling.seen, count, now, &what, &which, &changes);
	if (say == 0)
		return;
	error = calendar_trouble_notify(system, &telling.seen[which], what, changes, now);
	if (error == 0)
		(void)cs_trouble_said(telling.notified, &telling.seen[which], what, now);
}

/* Fills each counted account's last success and quiet from the status, leaving out those it does not have. */
static size_t
calendar_seen_fill(
	void)
{
	const struct ol_status_account *account;
	struct cs_trouble_seen *seen;
	size_t count;
	size_t at;
	size_t found;
	int order;

	count = 0U;
	for (at = 0; at < telling.seen_count; at++) {
		for (found = 0; found < telling.status.count; found++) {
			order = strcmp(telling.status.accounts[found].id, telling.seen[at].id);
			if (order == 0)
				break;
		}
		if (found == telling.status.count)
			continue;

		/* The account moves up over those left out. */
		account = &telling.status.accounts[found];
		seen = &telling.seen[count];
		if (count != at)
			*seen = telling.seen[at];
		seen->last = account->last;
		seen->quiet = calendar_quiet(account);
		count++;
	}

	/* Succeeded: how many are judged. */
	return count;
}

/* Tells whether an account cannot synchronize for a reason that is not a failure: offline, signed out, paused or leaving. */
static int
calendar_quiet(
	const struct ol_status_account *account)
{
	static const char *const phases[] = { "offline", "sign_in", "missing", "held", "keeping" };
	size_t at;
	int order;

	if (account->paused != 0)
		return 1;
	for (at = 0; at < sizeof(phases) / sizeof(phases[0]); at++) {
		order = strcmp(account->phase, phases[at]);
		if (order == 0)
			return 1;
	}

	/* Succeeded: it could have synchronized. */
	return 0;
}

/* Posts one trouble; the lock screen is told only that Calendar needs attention. */
static int
calendar_trouble_notify(
	struct kl_system *system,
	const struct cs_trouble_seen *seen,
	unsigned what,
	size_t changes,
	int64_t now)
{
	struct ce_time clock;
	char body[512];
	char number[24];
	const char *title;
	const char *pattern;
	const char *month;
	unsigned open;
	int64_t since;
	int east;
	int error;

	/* The words of the kind. */
	if (what == CS_TROUBLE_CHOICES) {
		(void)snprintf(number, sizeof(number), "%zu", changes);
		title = kl_tr("Changes could not be synchronized");
		pattern = kl_trn("{1} calendar change needs your choice.", "{1} calendar changes need your choice.", (unsigned long)changes);
		(void)kl_tr_format(body, sizeof(body), pattern, number, NULL);
		open = CS_OPEN_UNSENT;
	} else {
		since = cs_trouble_since(telling.notified, seen, now);
		ce_zone_clock(ce_zone_system(), since, &clock, &east);
		(void)snprintf(number, sizeof(number), "%d", clock.day);
		title = kl_tr("Calendar is not up to date");
		pattern = kl_tr("{1} could not be synchronized since {2} {3}.");
		month = kl_tr(cal_month_name(clock.month));
		(void)kl_tr_format(body, sizeof(body), pattern, seen->address, month, number, NULL);
		open = CS_OPEN_CALENDAR;
	}

	/* The notification. */
	error = calendar_post(system, title, body, kl_tr("Calendar needs your attention"), open, "");
	if (error != 0)
		return error;

	/* Succeeded: the desktop has it. */
	return 0;
}

/* Posts one notification with its lock screen's words and remembers what its press opens; 0 or an errno. */
static int
calendar_post(
	struct kl_system *system,
	const char *title,
	const char *body,
	const char *locked,
	unsigned open,
	const char *show)
{
	struct kl_notification notification;
	struct cs_posted *posted;
	uint32_t request;
	int error;

	memset(&notification, 0, sizeof(notification));
	notification.app = "calendar";
	notification.title = title;
	notification.body = body;
	notification.flags = KL_NOTIFY_ACTION;
	request = 0;
	error = kl_system_notify_lock(system, &notification, locked, &request);
	if (error != 0)
		return error;

	/* Remembered for its press. */
	posted = &telling.posted[telling.posted_next];
	telling.posted_next = (telling.posted_next + 1U) % CS_POSTED_MAX;
	memset(posted, 0, sizeof(*posted));
	posted->request = request;
	posted->open = open;
	(void)snprintf(posted->show, sizeof(posted->show), "%s", show);

	/* Succeeded: the desktop has it. */
	return 0;
}

/* Opens what a notification pressed is about: its day (today for one not remembered), the changes, or Calendar. */
static void
calendar_notified(
	struct ol_daemon *daemon,
	const struct kl_notify_event *event)
{
	const struct cs_posted *posted;
	struct ce_time clock;
	char argument[32];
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

	/* The notification pressed. */
	posted = NULL;
	for (at = 0; at < CS_POSTED_MAX; at++) {
		if (telling.posted[at].id != 0U && telling.posted[at].id == event->id)
			posted = &telling.posted[at];
	}

	/* Its day, today's when it is not remembered, the changes, or Calendar alone. */
	if (posted == NULL) {
		ce_zone_clock(ce_zone_system(), (int64_t)time(NULL), &clock, &east);
		(void)snprintf(argument, sizeof(argument), "--show=%04d-%02d-%02d", clock.year, clock.month, clock.day);
	} else if (posted->open == CS_OPEN_DAY) {
		(void)snprintf(argument, sizeof(argument), "--show=%s", posted->show);
	} else if (posted->open == CS_OPEN_UNSENT) {
		(void)snprintf(argument, sizeof(argument), "--unsent");
	} else {
		argument[0] = '\0';
	}
	calendar_open(argument);
}

/* Starts Calendar with an argument ("": none), detached, so that nothing is left to wait for. */
static void
calendar_open(
	const char *argument)
{
	char given[32];
	char *arguments[3];
	pid_t child;
	pid_t grandchild;
	int status;

	(void)snprintf(given, sizeof(given), "%s", argument);
	arguments[0] = (char *)"calendar";
	arguments[1] = NULL;
	if (given[0] != '\0')
		arguments[1] = given;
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
