/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The alarms calendarsync tells while no window of Calendar looks
 * (alarms.h), by a thread of its own.
 *
 * The thread keeps the events of this computer's calendars (the folders
 * under Documents/Calendar, read as Calendar reads them) and of every
 * account under the calendar kind's directory, with the changes that wait
 * laid over them.  A folder's time is looked at every minute and every
 * file's size and time every five minutes; only what changed is read again.
 * A look takes the lock of what was told (the window of Calendar uses the
 * same), lists the alarms of the last day, offers the notifications to the
 * main thread and marks them told only when the desktop took every one.
 *
 * The changes of an account that wait for the user are counted from its view,
 * those the queue tries again by itself left out.  The count is made every ten
 * minutes and a minute after a table changed, but not for ten minutes after
 * the thread starts or after the time jumped (the machine slept), so that the
 * accounts have a chance to synchronize before they are judged.
 *
 * Which calendar is shown and which is quiet is the user's choice, read
 * only.  Folders of the user's own that no window has looked at yet stay
 * silent, so that a copy kept there does not suddenly remind.
 */

#include "userland/desktop/calendarsync/alarms.h"

#include "userland/desktop/calendar/account-read.h"
#include "userland/desktop/calendar/choices.h"
#include "userland/desktop/calendar/core/event.h"
#include "userland/desktop/calendar/core/folder.h"
#include "userland/desktop/calendar/core/ical.h"
#include "userland/desktop/libonline/pending.h"
#include "userland/desktop/libonline/words.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#ifdef CS_ALARMS_TEST_CLOCK
#include <stdatomic.h>
#endif

/* The most calendars of this computer (as many as Calendar shows), the four always there first, and the most accounts. */
#define ALARMS_FOLDERS		64U
#define ALARMS_OWN		4U
#define ALARMS_ACCOUNTS		CS_ALARMS_ACCOUNTS

/* The most alarms one look says anything about. */
#define ALARMS_RINGS		256U

/* How often the folders and accounts are looked at, and every file (seconds). */
#define ALARMS_SCAN_S		60
#define ALARMS_FULL_S		300

/* How often the accounts are looked at for trouble, how soon after a table changed, and the jump of the time that means a sleep (seconds). */
#define ALARMS_TROUBLE_S	600
#define ALARMS_CHANGED_S	60
#define ALARMS_GAP_S		300

/* How far back alarms are listed, and the longest sleep between looks (seconds). */
#define ALARMS_BACK_S		86400
#define ALARMS_LOOK_S		60

/* How long the lock of what was told is waited for (milliseconds), and when to try again after it was held (seconds). */
#define ALARMS_LOCK_MS		2000U
#define ALARMS_LOCKED_S		10

/* How long the main thread has to take and answer (seconds); when to try again: nobody took them, or they were not given. */
#define ALARMS_ANSWER_S		5
#define ALARMS_UNTAKEN_S	1
#define ALARMS_REFUSED_S	60

/* The room of a calendar's key and of one of the words of the notifications. */
#define ALARMS_KEY_ROOM		264U
#define ALARMS_WORD_ROOM	128U

/* Where the notifications offered stand. */
#define ALARMS_IDLE		0
#define ALARMS_OFFERED		1
#define ALARMS_TAKEN		2
#define ALARMS_ANSWERED		3

/* One .ics file kept: its name, size, time of change and the groups it holds (none when it cannot be read). */
struct alarms_file {
	char *name;
	int64_t size;
	int64_t changed_ns;
	struct ce_group **groups;
	size_t count;
};

/* One calendar of this computer: its folder's name and time at the last listing (-1 none), and its files by name. */
struct alarms_folder {
	char name[256];
	int64_t changed_ns;
	struct alarms_file *files;
	size_t count;
};

/* One account: its card, its table's reader and the last view read. */
struct alarms_account {
	struct ol_card card;
	struct ca_reader *reader;
	struct ca_view *view;
};

/* The words of the notifications, copied, and the structure that points at them. */
struct alarms_words {
	char text[8][ALARMS_WORD_ROOM];
};

/* What one look found: the lock and marks, the moment looked at and the alarms to be said. */
struct alarms_look {
	struct ce_told told;
	int64_t now;
	struct ce_ring rings[ALARMS_RINGS];
	size_t count;
};

/*
 * The thread's state.  The lock guards changed, the words, the offer
 * (hand, refused, says, say_count), next, nothing and nothing_untold, and
 * the accounts' counts (seen, seen_count, seen_new); the rest is the
 * thread's own.
 */
struct cs_alarms {
	char kind_directory[CE_PATH_MAX];
	char local_root[CE_PATH_MAX];

	pthread_mutex_t lock;
	pthread_cond_t wake;		/* words were given or a table changed */
	pthread_cond_t answered;	/* the main thread answered */

	unsigned changed;		/* how many times a table was written */
	int words_given;
	struct alarms_words words;
	void (*wake_main)(void);	/* wakes the main thread for an offer; NULL: it looks on its own */

	int hand;			/* ALARMS_IDLE and on */
	int refused;
	struct ce_say says[CE_SAY_MAX];
	size_t say_count;
	int64_t next;			/* the wall clock of the next alarm or retry */
	int nothing;			/* the last look found nothing to come */
	int nothing_untold;		/* and the main thread has not heard yet */
	struct cs_trouble_seen seen[ALARMS_ACCOUNTS];
	size_t seen_count;
	int seen_new;			/* counted since the main thread took them */

	/* The thread's own. */
	struct cal_choices *choices;
	struct alarms_folder folders[ALARMS_FOLDERS];
	size_t folder_count;
	int64_t root_ns;		/* the root's time at the last listing */
	int64_t looked_at;		/* the folders' times were last looked at */
	int64_t full_at;		/* and every file */
	struct alarms_account accounts[ALARMS_ACCOUNTS];
	size_t account_count;
	int64_t accounts_at;		/* the accounts were last read */
	int64_t trouble_due;		/* when the accounts are counted next */
	int64_t looped_at;		/* the time of the last look */
	struct alarms_look look;

#ifdef CS_ALARMS_TEST_CLOCK
	_Atomic unsigned test_reads;	/* files read */
	_Atomic unsigned test_seen;	/* the last change looked at */
#endif
};

/* What a visit of the groups that may remind does with each. */
typedef void (*alarms_visit_fn)(struct cs_alarms *alarms, const struct ce_group *group, const int *standard, size_t standard_count, void *context);

/* The calendars of this computer that are always there. */
static const char *const alarms_own[ALARMS_OWN] = { "Work", "Personal", "Family", "Study" };

#ifdef CS_ALARMS_TEST_CLOCK
/* The clock a test moves. */
_Atomic int64_t cs_alarms_test_clock;
#endif

static int64_t alarms_now(void);
static void *alarms_run(void *context);
static int64_t alarms_once(struct cs_alarms *alarms, int64_t now, const struct ce_words *words);
static void alarms_read_local(struct cs_alarms *alarms, int64_t now);
static void alarms_list_folders(struct cs_alarms *alarms);
static int alarms_names_add(char ***names, size_t *count, size_t *room, const char *name);
static int alarms_name_order(const void *left, const void *right);
static void alarms_folder_scan(struct cs_alarms *alarms, struct alarms_folder *folder);
static int alarms_file_order(const void *left, const void *right);
static void alarms_file_read(struct cs_alarms *alarms, struct alarms_file *file, const char *path);
static void alarms_file_clear(struct alarms_file *file);
static void alarms_folder_clear(struct alarms_folder *folder);
static int64_t alarms_path_time(const char *path);
static void alarms_read_accounts(struct cs_alarms *alarms);
static void alarms_count_troubles(struct cs_alarms *alarms, int64_t now, int changed);
static size_t alarms_choices(const struct ca_view *view);
static void alarms_account_clear(struct alarms_account *account);
static void alarms_each_group(struct cs_alarms *alarms, alarms_visit_fn visit, void *context);
static int alarms_calendar_silent(const struct cs_alarms *alarms, const char *key, int shown);
static void alarms_group_rings(struct cs_alarms *alarms, const struct ce_group *group, const int *standard, size_t standard_count, void *context);
static void alarms_group_next(struct cs_alarms *alarms, const struct ce_group *group, const int *standard, size_t standard_count, void *context);
static int alarms_take_ring(void *context, const struct ce_ring *ring);
static int alarms_offer(struct cs_alarms *alarms, const struct ce_say *says, size_t count);
static void alarms_publish(struct cs_alarms *alarms, int64_t next);
static void alarms_deadline(struct timespec *until, int seconds);

/*
 * Starts the thread that tells the alarms of the calendars of this computer
 * (under local_root) and of the accounts (under kind_directory, where what
 * was told is kept).  It waits for its words before its first look.  Returns
 * 0, EINVAL, ENOMEM or the thread's errno.
 */
int
cs_alarms_open(
	const char *kind_directory,
	const char *local_root,
	struct cs_alarms **alarms)
{
	struct cs_alarms *made;
	pthread_condattr_t attributes;
	pthread_t thread;
	int written;
	int error;

	if (kind_directory == NULL || local_root == NULL || alarms == NULL)
		return EINVAL;
	*alarms = NULL;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->next = INT64_MAX;
	made->root_ns = -1;

	/* The two folders looked at. */
	written = snprintf(made->kind_directory, sizeof(made->kind_directory), "%s", kind_directory);
	if (written < 0 || (size_t)written >= sizeof(made->kind_directory)) {
		free(made);
		return ENAMETOOLONG;
	}
	written = snprintf(made->local_root, sizeof(made->local_root), "%s", local_root);
	if (written < 0 || (size_t)written >= sizeof(made->local_root)) {
		free(made);
		return ENAMETOOLONG;
	}

	/* The thread sleeps on the monotonic clock, which a change of the time does not move. */
	(void)pthread_mutex_init(&made->lock, NULL);
	(void)pthread_condattr_init(&attributes);
	(void)pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	(void)pthread_cond_init(&made->wake, &attributes);
	(void)pthread_cond_init(&made->answered, &attributes);
	(void)pthread_condattr_destroy(&attributes);

	/* Never joined: what it writes is renamed into place, so the process may end at any time. */
	error = pthread_create(&thread, NULL, alarms_run, made);
	if (error != 0) {
		free(made);
		return error;
	}
	(void)pthread_detach(thread);
	*alarms = made;

	/* Succeeded: the thread runs. */
	return 0;
}

/*
 * Has the thread read the accounts again and look at once.
 */
void
cs_alarms_changed(
	struct cs_alarms *alarms)
{
	if (alarms == NULL)
		return;
	(void)pthread_mutex_lock(&alarms->lock);
	alarms->changed++;
	(void)pthread_cond_signal(&alarms->wake);
	(void)pthread_mutex_unlock(&alarms->lock);
}

/*
 * Gives the notifications that wait for the desktop: 1 with them copied into
 * says, which are then to be shown and answered with cs_alarms_answer; 0
 * without any.
 */
int
cs_alarms_take(
	struct cs_alarms *alarms,
	struct ce_say says[CE_SAY_MAX],
	size_t *count)
{
	int taken;

	if (alarms == NULL || says == NULL || count == NULL)
		return 0;
	taken = 0;
	(void)pthread_mutex_lock(&alarms->lock);
	if (alarms->hand == ALARMS_OFFERED) {
		memcpy(says, alarms->says, alarms->say_count * sizeof(says[0]));
		*count = alarms->say_count;
		alarms->hand = ALARMS_TAKEN;
		taken = 1;
	}
	(void)pthread_mutex_unlock(&alarms->lock);

	return taken;
}

/*
 * Answers the notifications taken: refused is 0 when every one was given to
 * the desktop.
 */
void
cs_alarms_answer(
	struct cs_alarms *alarms,
	int refused)
{
	if (alarms == NULL)
		return;
	(void)pthread_mutex_lock(&alarms->lock);
	if (alarms->hand == ALARMS_TAKEN) {
		alarms->refused = refused;
		alarms->hand = ALARMS_ANSWERED;
		(void)pthread_cond_signal(&alarms->answered);
	}
	(void)pthread_mutex_unlock(&alarms->lock);
}

/*
 * Reports the wall clock of the next alarm or retry, or INT64_MAX when
 * nothing is coming.
 */
int64_t
cs_alarms_next(
	struct cs_alarms *alarms)
{
	int64_t next;

	if (alarms == NULL)
		return INT64_MAX;
	(void)pthread_mutex_lock(&alarms->lock);
	next = alarms->next;
	(void)pthread_mutex_unlock(&alarms->lock);

	return next;
}

/*
 * Gives the thread the words of the notifications, in the user's language;
 * they are copied.
 */
void
cs_alarms_words(
	struct cs_alarms *alarms,
	const struct ce_words *words)
{
	const char *from[8];
	size_t at;

	if (alarms == NULL || words == NULL)
		return;
	from[0] = words->span;
	from[1] = words->span_place;
	from[2] = words->started;
	from[3] = words->all_day;
	from[4] = words->all_day_place;
	from[5] = words->many;
	from[6] = words->locked;
	from[7] = words->open;
	(void)pthread_mutex_lock(&alarms->lock);
	for (at = 0; at < 8U; at++)
		(void)snprintf(alarms->words.text[at], sizeof(alarms->words.text[at]), "%s", from[at]);
	alarms->words_given = 1;
	(void)pthread_cond_signal(&alarms->wake);
	(void)pthread_mutex_unlock(&alarms->lock);
}

/*
 * Names what wakes the main thread when notifications wait to be taken, so
 * that it need not wake on its own to find them.
 */
void
cs_alarms_wake_by(
	struct cs_alarms *alarms,
	void (*wake)(void))
{
	if (alarms == NULL)
		return;
	(void)pthread_mutex_lock(&alarms->lock);
	alarms->wake_main = wake;
	(void)pthread_mutex_unlock(&alarms->lock);
}

#ifdef CS_ALARMS_TEST_CLOCK
/*
 * Reports how many files a test's alarms read.
 */
unsigned
cs_alarms_test_reads(
	struct cs_alarms *alarms)
{
	unsigned reads;

	reads = alarms->test_reads;
	return reads;
}

/*
 * Reports the last change a test's alarms looked at.
 */
unsigned
cs_alarms_test_seen(
	struct cs_alarms *alarms)
{
	unsigned seen;

	seen = alarms->test_seen;
	return seen;
}
#endif

/* The wall clock, in seconds; a test's build takes the one it moves. */
static int64_t
alarms_now(
	void)
{
#ifdef CS_ALARMS_TEST_CLOCK
	int64_t now;

	now = cs_alarms_test_clock;
	return now;
#else
	int64_t now;

	now = (int64_t)time(NULL);
	return now;
#endif
}

/*
 * Gives that no alarm is to come any more: 1 once after a look found none,
 * again only after one was to come in between.
 */
int
cs_alarms_nothing(
	struct cs_alarms *alarms)
{
	int untold;

	if (alarms == NULL)
		return 0;
	(void)pthread_mutex_lock(&alarms->lock);
	untold = alarms->nothing_untold;
	alarms->nothing_untold = 0;
	(void)pthread_mutex_unlock(&alarms->lock);

	return untold;
}

/*
 * Gives the accounts' counts of the changes that wait, when the thread made
 * them anew: 1 with them copied into seen, their last and quiet left zero for
 * the caller to fill from the daemon's status; 0 without new ones.
 */
int
cs_alarms_seen(
	struct cs_alarms *alarms,
	struct cs_trouble_seen seen[CS_ALARMS_ACCOUNTS],
	size_t *count)
{
	int taken;

	if (alarms == NULL || seen == NULL || count == NULL)
		return 0;
	taken = 0;
	(void)pthread_mutex_lock(&alarms->lock);
	if (alarms->seen_new != 0) {
		memcpy(seen, alarms->seen, alarms->seen_count * sizeof(seen[0]));
		*count = alarms->seen_count;
		alarms->seen_new = 0;
		taken = 1;
	}
	(void)pthread_mutex_unlock(&alarms->lock);

	return taken;
}

/* The thread: looks, then sleeps to the next alarm (a minute at most) or until a table changes. */
static void *
alarms_run(
	void *context)
{
	struct cs_alarms *alarms;
	struct alarms_words copy;
	struct ce_words words;
	struct timespec until;
	int64_t now;
	int64_t next;
	int64_t wait;
	unsigned seen;
	unsigned done;
	int changed;
	int error;

	alarms = context;
	error = cal_choices_open(NULL, &alarms->choices);
	if (error != 0)
		alarms->choices = NULL;
	done = 0U;
	for (;;) {
		/* The words the main thread gave, and how many changes there were so far. */
		(void)pthread_mutex_lock(&alarms->lock);
		while (!alarms->words_given)
			(void)pthread_cond_wait(&alarms->wake, &alarms->lock);
		copy = alarms->words;
		seen = alarms->changed;
		(void)pthread_mutex_unlock(&alarms->lock);
		words.span = copy.text[0];
		words.span_place = copy.text[1];
		words.started = copy.text[2];
		words.all_day = copy.text[3];
		words.all_day_place = copy.text[4];
		words.many = copy.text[5];
		words.locked = copy.text[6];
		words.open = copy.text[7];

		/* The choices and the files and tables that may have changed. */
		if (alarms->choices != NULL)
			(void)cal_choices_refresh(alarms->choices);
		now = alarms_now();
		alarms_read_local(alarms, now);
		changed = seen != done;
		if (changed || alarms->accounts_at == 0 || now - alarms->accounts_at >= ALARMS_SCAN_S || now < alarms->accounts_at) {
			alarms_read_accounts(alarms);
			alarms->accounts_at = now;
		}
		done = seen;
		alarms_count_troubles(alarms, now, changed);

		/* The alarms due, and when the next one is. */
		next = alarms_once(alarms, now, &words);
#ifdef CS_ALARMS_TEST_CLOCK
		alarms->test_seen = seen;
#endif

		/* Sleeps unless a table changed meanwhile. */
		now = alarms_now();
		wait = next - now;
		if (next == INT64_MAX || wait > ALARMS_LOOK_S)
			wait = ALARMS_LOOK_S;
		if (wait < 1)
			wait = 1;
		alarms_deadline(&until, (int)wait);
		(void)pthread_mutex_lock(&alarms->lock);
		error = 0;
		while (alarms->changed == seen && error == 0)
			error = pthread_cond_timedwait(&alarms->wake, &alarms->lock, &until);
		(void)pthread_mutex_unlock(&alarms->lock);
	}

	return NULL;
}

/* One look at what is due: offers it and marks it told when it was taken; returns when to look next. */
static int64_t
alarms_once(
	struct cs_alarms *alarms,
	int64_t now,
	const struct ce_words *words)
{
	struct ce_say says[CE_SAY_MAX];
	struct alarms_look *look;
	int64_t next;
	size_t say_count;
	int hand;
	int error;

	/* The lock of what was told; the window of Calendar may hold it. */
	look = &alarms->look;
	error = ce_told_begin(alarms->kind_directory, now, ALARMS_LOCK_MS, &look->told);
	if (error != 0) {
		next = now + ALARMS_LOCKED_S;
		alarms_publish(alarms, next);
		return next;
	}

	/* Every alarm of the last day that is due. */
	look->now = now;
	look->count = 0;
	alarms_each_group(alarms, alarms_group_rings, look);
	say_count = 0;
	(void)ce_rings_say(look->rings, look->count, now, ce_zone_system(), words, says, &say_count);

	/* The first alarm still to come. */
	next = INT64_MAX;
	alarms_each_group(alarms, alarms_group_next, &next);

	/* Nothing to say: only the record is written. */
	if (say_count == 0U) {
		(void)ce_told_end(&look->told, now);
		alarms_publish(alarms, next);
		return next;
	}

	/* The desktop takes them, or nothing is marked and they are said again. */
	hand = alarms_offer(alarms, says, say_count);
	if (hand == ALARMS_ANSWERED) {
		(void)ce_told_end(&look->told, now);
		alarms_publish(alarms, next);
		return next;
	}
	ce_told_drop(&look->told);
	next = now + ALARMS_REFUSED_S;
	if (hand == ALARMS_OFFERED)
		next = now + ALARMS_UNTAKEN_S;
	alarms_publish(alarms, next);

	return next;
}

/* Offers notifications to the main thread and waits; ALARMS_ANSWERED taken, ALARMS_OFFERED never taken, ALARMS_TAKEN refused or not answered. */
static int
alarms_offer(
	struct cs_alarms *alarms,
	const struct ce_say *says,
	size_t count)
{
	struct timespec until;
	int result;
	int error;

	alarms_deadline(&until, ALARMS_ANSWER_S);
	(void)pthread_mutex_lock(&alarms->lock);
	memcpy(alarms->says, says, count * sizeof(says[0]));
	alarms->say_count = count;
	alarms->refused = 0;
	alarms->hand = ALARMS_OFFERED;
	alarms->next = alarms_now();

	/* The main thread may sleep long; it is woken to take them now. */
	if (alarms->wake_main != NULL)
		alarms->wake_main();

	/* The main thread's take and answer. */
	error = 0;
	while (alarms->hand != ALARMS_ANSWERED && error == 0)
		error = pthread_cond_timedwait(&alarms->answered, &alarms->lock, &until);
	result = alarms->hand;
	if (result == ALARMS_ANSWERED && alarms->refused != 0)
		result = ALARMS_TAKEN;
	alarms->hand = ALARMS_IDLE;
	(void)pthread_mutex_unlock(&alarms->lock);

	return result;
}

/* Tells the main thread when the next look matters. */
static void
alarms_publish(
	struct cs_alarms *alarms,
	int64_t next)
{
	(void)pthread_mutex_lock(&alarms->lock);
	alarms->next = next;
	if (next == INT64_MAX && alarms->nothing == 0)
		alarms->nothing_untold = 1;
	alarms->nothing = next == INT64_MAX;
	if (alarms->nothing == 0)
		alarms->nothing_untold = 0;
	(void)pthread_mutex_unlock(&alarms->lock);
}

/* Counts the accounts' changes that wait when it is time (see the file's comment). */
static void
alarms_count_troubles(
	struct cs_alarms *alarms,
	int64_t now,
	int changed)
{
	const struct alarms_account *account;
	struct cs_trouble_seen *seen;
	size_t at;
	int jumped;

	/* A start or a jump of the time puts it off; a changed table brings it near. */
	jumped = alarms->looped_at == 0 || now - alarms->looped_at > ALARMS_GAP_S || now < alarms->looped_at;
	alarms->looped_at = now;
	if (jumped) {
		alarms->trouble_due = now + ALARMS_TROUBLE_S;
		return;
	}
	if (changed && alarms->trouble_due > now + ALARMS_CHANGED_S)
		alarms->trouble_due = now + ALARMS_CHANGED_S;
	if (now < alarms->trouble_due)
		return;
	alarms->trouble_due = now + ALARMS_TROUBLE_S;

	/* Every account's id, address and number of changes for the main thread. */
	(void)pthread_mutex_lock(&alarms->lock);
	for (at = 0; at < alarms->account_count; at++) {
		account = &alarms->accounts[at];
		seen = &alarms->seen[at];
		memset(seen, 0, sizeof(*seen));
		(void)snprintf(seen->id, sizeof(seen->id), "%s", account->card.id);
		(void)snprintf(seen->address, sizeof(seen->address), "%s", account->card.address);
		seen->choices = alarms_choices(account->view);
	}
	alarms->seen_count = alarms->account_count;
	alarms->seen_new = 1;
	(void)pthread_mutex_unlock(&alarms->lock);
}

/* The changes of a view that wait for the user: the ones not tried again by themselves. */
static size_t
alarms_choices(
	const struct ca_view *view)
{
	const struct ol_word *word;
	size_t choices;
	size_t at;

	if (view == NULL)
		return 0U;
	choices = 0U;
	for (at = 0; at < view->refused_count; at++) {
		word = ol_word_find(view->refused[at].error);
		if ((word->flags & OL_WORD_AUTO) == 0U)
			choices++;
	}

	/* Succeeded: their number. */
	return choices;
}

/* A moment of the monotonic clock seconds from now. */
static void
alarms_deadline(
	struct timespec *until,
	int seconds)
{
	(void)clock_gettime(CLOCK_MONOTONIC, until);
	until->tv_sec += seconds;
}

/* Looks at this computer's folders: their times every minute, every file every five minutes. */
static void
alarms_read_local(
	struct cs_alarms *alarms,
	int64_t now)
{
	struct alarms_folder *folder;
	char path[CE_PATH_MAX];
	int64_t changed;
	size_t at;
	int written;
	int full;

	/* Not before a minute passed, unless the clock went back. */
	full = alarms->full_at == 0 || now - alarms->full_at >= ALARMS_FULL_S || now < alarms->full_at;
	if (!full && now - alarms->looked_at < ALARMS_SCAN_S && now >= alarms->looked_at)
		return;
	alarms->looked_at = now;
	if (full)
		alarms->full_at = now;

	/* The folders there, then the files of those that changed. */
	changed = alarms_path_time(alarms->local_root);
	if (full || changed != alarms->root_ns) {
		alarms_list_folders(alarms);
		alarms->root_ns = changed;
	}
	for (at = 0; at < alarms->folder_count; at++) {
		folder = &alarms->folders[at];
		written = snprintf(path, sizeof(path), "%s/%s", alarms->local_root, folder->name);
		if (written < 0 || (size_t)written >= sizeof(path))
			continue;
		changed = alarms_path_time(path);
		if (!full && changed == folder->changed_ns)
			continue;
		folder->changed_ns = changed;
		alarms_folder_scan(alarms, folder);
	}
}

/*
 * Lists the calendars of this computer as Calendar does: the four, then the
 * other folders by name (not links, not those starting with '.', not the
 * memos'), as many as have a place.  A folder known keeps what was read.
 */
static void
alarms_list_folders(
	struct cs_alarms *alarms)
{
	struct alarms_folder *listed;
	struct dirent *entry;
	struct stat found;
	char path[CE_PATH_MAX];
	char **names;
	size_t count;
	size_t room;
	size_t at;
	size_t old;
	size_t filled;
	DIR *directory;
	int written;
	int status;
	int order;
	int own;

	names = NULL;
	count = 0;
	room = 0;
	directory = opendir(alarms->local_root);
	while (directory != NULL) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (entry->d_name[0] == '.')
			continue;
		order = strcasecmp(entry->d_name, "Memos");
		if (order == 0)
			continue;
		own = 0;
		for (at = 0; at < ALARMS_OWN; at++) {
			order = strcmp(entry->d_name, alarms_own[at]);
			if (order == 0)
				own = 1;
		}
		if (own)
			continue;
		written = snprintf(path, sizeof(path), "%s/%s", alarms->local_root, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(path))
			continue;
		status = lstat(path, &found);
		if (status != 0 || !S_ISDIR(found.st_mode))
			continue;
		status = alarms_names_add(&names, &count, &room, entry->d_name);
		if (status != 0)
			break;
	}
	if (directory != NULL)
		(void)closedir(directory);
	if (count > 1U)
		qsort(names, count, sizeof(names[0]), alarms_name_order);

	/* The new list: the folders known move over, the others start empty. */
	listed = calloc(ALARMS_FOLDERS, sizeof(*listed));
	if (listed == NULL) {
		for (at = 0; at < count; at++)
			free(names[at]);
		free(names);
		return;
	}
	filled = 0;
	for (at = 0; at < ALARMS_OWN + count && filled < ALARMS_FOLDERS; at++) {
		if (at < ALARMS_OWN) {
			(void)snprintf(listed[filled].name, sizeof(listed[filled].name), "%s", alarms_own[at]);
		} else {
			(void)snprintf(listed[filled].name, sizeof(listed[filled].name), "%s", names[at - ALARMS_OWN]);
		}
		listed[filled].changed_ns = -1;
		for (old = 0; old < alarms->folder_count; old++) {
			order = strcmp(alarms->folders[old].name, listed[filled].name);
			if (order != 0)
				continue;
			listed[filled] = alarms->folders[old];
			memset(&alarms->folders[old], 0, sizeof(alarms->folders[old]));
			break;
		}
		filled++;
	}
	for (at = 0; at < count; at++)
		free(names[at]);
	free(names);

	/* What is left is gone. */
	for (old = 0; old < alarms->folder_count; old++)
		alarms_folder_clear(&alarms->folders[old]);
	memcpy(alarms->folders, listed, filled * sizeof(listed[0]));
	alarms->folder_count = filled;
	free(listed);
}

/* Adds a copy of a name to a list; 0 or ENOMEM. */
static int
alarms_names_add(
	char ***names,
	size_t *count,
	size_t *room,
	const char *name)
{
	char **grown;
	char *copy;

	if (*count == *room) {
		grown = realloc(*names, (*room * 2U + 16U) * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		*names = grown;
		*room = *room * 2U + 16U;
	}
	copy = strdup(name);
	if (copy == NULL)
		return ENOMEM;
	(*names)[*count] = copy;
	(*count)++;

	/* Succeeded: the name is kept. */
	return 0;
}

/* Orders two names by their bytes. */
static int
alarms_name_order(
	const void *left,
	const void *right)
{
	const char *const *one;
	const char *const *other;

	one = left;
	other = right;

	return strcmp(*one, *other);
}

/* Lists a folder's .ics files and reads those new or changed; a folder gone has none. */
static void
alarms_folder_scan(
	struct cs_alarms *alarms,
	struct alarms_folder *folder)
{
	struct alarms_file *files;
	struct alarms_file *grown;
	struct alarms_file *known;
	struct alarms_file key;
	struct dirent *entry;
	struct stat found;
	char path[CE_PATH_MAX];
	size_t length;
	size_t count;
	size_t room;
	size_t at;
	DIR *directory;
	int written;
	int status;

	files = NULL;
	count = 0;
	room = 0;
	written = snprintf(path, sizeof(path), "%s/%s", alarms->local_root, folder->name);
	if (written < 0 || (size_t)written >= sizeof(path))
		return;

	/* The names, sizes and times of the files. */
	directory = opendir(path);
	while (directory != NULL) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		length = strlen(entry->d_name);
		if (length <= 4U || strcmp(entry->d_name + length - 4U, ".ics") != 0)
			continue;
		written = snprintf(path, sizeof(path), "%s/%s/%s", alarms->local_root, folder->name, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(path))
			continue;
		status = lstat(path, &found);
		if (status != 0)
			continue;
		if (count == room) {
			grown = realloc(files, (room * 2U + 64U) * sizeof(*grown));
			if (grown == NULL)
				break;
			files = grown;
			room = room * 2U + 64U;
		}
		memset(&files[count], 0, sizeof(files[count]));
		files[count].name = strdup(entry->d_name);
		if (files[count].name == NULL)
			break;
		files[count].size = (int64_t)found.st_size;
		files[count].changed_ns = (int64_t)found.st_mtim.tv_sec * 1000000000 + found.st_mtim.tv_nsec;
		count++;
	}
	if (directory != NULL)
		(void)closedir(directory);
	if (count > 1U)
		qsort(files, count, sizeof(files[0]), alarms_file_order);

	/* One as it was keeps what was read; the others are read. */
	for (at = 0; at < count; at++) {
		known = NULL;
		key = files[at];
		if (folder->count != 0U)
			known = bsearch(&key, folder->files, folder->count, sizeof(folder->files[0]), alarms_file_order);
		if (known != NULL && known->size == files[at].size && known->changed_ns == files[at].changed_ns) {
			files[at].groups = known->groups;
			files[at].count = known->count;
			known->groups = NULL;
			known->count = 0;
			continue;
		}
		written = snprintf(path, sizeof(path), "%s/%s/%s", alarms->local_root, folder->name, files[at].name);
		if (written < 0 || (size_t)written >= sizeof(path))
			continue;
		alarms_file_read(alarms, &files[at], path);
	}

	/* The list read takes the place of the one before. */
	for (at = 0; at < folder->count; at++)
		alarms_file_clear(&folder->files[at]);
	free(folder->files);
	folder->files = files;
	folder->count = count;
}

/* Orders two files by their names. */
static int
alarms_file_order(
	const void *left,
	const void *right)
{
	const struct alarms_file *one;
	const struct alarms_file *other;

	one = left;
	other = right;

	return strcmp(one->name, other->name);
}

/* Reads one file's events; one that cannot be read holds none until it changes. */
static void
alarms_file_read(
	struct cs_alarms *alarms,
	struct alarms_file *file,
	const char *path)
{
	struct ce_ics *ics;
	int error;

#ifdef CS_ALARMS_TEST_CLOCK
	alarms->test_reads++;
#else
	(void)alarms;
#endif
	ics = NULL;
	error = ce_file_read(path, &ics);
	if (error == 0)
		error = ce_ics_groups(ics, &file->groups, &file->count);
	if (error != 0) {
		file->groups = NULL;
		file->count = 0;
	}
	ce_ics_free(ics);
}

/* Releases a file's name and events. */
static void
alarms_file_clear(
	struct alarms_file *file)
{
	free(file->name);
	if (file->groups != NULL)
		ce_groups_free(file->groups, file->count);
	memset(file, 0, sizeof(*file));
}

/* Releases a folder's files. */
static void
alarms_folder_clear(
	struct alarms_folder *folder)
{
	size_t at;

	for (at = 0; at < folder->count; at++)
		alarms_file_clear(&folder->files[at]);
	free(folder->files);
	memset(folder, 0, sizeof(*folder));
}

/* The time of change of a path in nanoseconds, -1 without it. */
static int64_t
alarms_path_time(
	const char *path)
{
	struct stat found;
	int status;

	status = stat(path, &found);
	if (status != 0)
		return -1;

	return (int64_t)found.st_mtim.tv_sec * 1000000000 + found.st_mtim.tv_nsec;
}

/* Follows the accounts' directories and takes what changed in each table. */
static void
alarms_read_accounts(
	struct cs_alarms *alarms)
{
	struct alarms_account *listed;
	struct alarms_account *account;
	struct ol_card *cards;
	struct ca_view *view;
	char path[CE_PATH_MAX];
	size_t count;
	size_t at;
	size_t old;
	int written;
	int order;
	int error;

	/* The accounts stay as they were when the directory cannot be listed. */
	error = ol_cards_read(alarms->kind_directory, &cards, &count);
	if (error != 0)
		return;
	if (count > ALARMS_ACCOUNTS)
		count = ALARMS_ACCOUNTS;
	listed = calloc(ALARMS_ACCOUNTS, sizeof(*listed));
	if (listed == NULL) {
		free(cards);
		return;
	}

	/* The accounts known move over, the new ones start unread, those gone are dropped. */
	for (at = 0; at < count; at++) {
		for (old = 0; old < alarms->account_count; old++) {
			order = strcmp(alarms->accounts[old].card.id, cards[at].id);
			if (order != 0)
				continue;
			listed[at] = alarms->accounts[old];
			memset(&alarms->accounts[old], 0, sizeof(alarms->accounts[old]));
			break;
		}
		listed[at].card = cards[at];
	}
	free(cards);
	for (old = 0; old < alarms->account_count; old++)
		alarms_account_clear(&alarms->accounts[old]);
	memcpy(alarms->accounts, listed, count * sizeof(listed[0]));
	alarms->account_count = count;
	free(listed);

	/* Each table's view, again only when it changed. */
	for (at = 0; at < alarms->account_count; at++) {
		account = &alarms->accounts[at];
		if (account->reader == NULL) {
			written = snprintf(path, sizeof(path), "%s/%s", alarms->kind_directory, account->card.id);
			if (written < 0 || (size_t)written >= sizeof(path))
				continue;
			error = ca_reader_open(path, &account->card, &account->reader);
			if (error != 0) {
				account->reader = NULL;
				continue;
			}
		}
		view = NULL;
		error = ca_reader_read(account->reader, &view);
		if (error != 0) {
			/* Opened anew next time; what was read stays. */
			ca_reader_close(account->reader);
			account->reader = NULL;
			continue;
		}
		if (view == NULL)
			continue;
		ca_view_free(account->view);
		account->view = view;
	}
}

/* Releases an account's reader and view. */
static void
alarms_account_clear(
	struct alarms_account *account)
{
	ca_reader_close(account->reader);
	ca_view_free(account->view);
	memset(account, 0, sizeof(*account));
}

/* Visits every event of a calendar that may remind: shown and not quiet, with its calendar's own alarms. */
static void
alarms_each_group(
	struct cs_alarms *alarms,
	alarms_visit_fn visit,
	void *context)
{
	const struct alarms_folder *folder;
	const struct ca_view *view;
	const struct ca_calendar *calendar;
	char key[ALARMS_KEY_ROOM];
	size_t at;
	size_t file;
	size_t group;
	size_t calendar_at;
	size_t event;
	int looked;
	int shown;
	int silent;

	/* Folders of the user's own that no window looked at yet are hidden there, so here too. */
	looked = 1;
	if (alarms->choices != NULL)
		looked = cal_choices_looked(alarms->choices);

	/* This computer's calendars. */
	for (at = 0; at < alarms->folder_count; at++) {
		folder = &alarms->folders[at];
		shown = at < ALARMS_OWN || looked;
		(void)snprintf(key, sizeof(key), "local/%s", folder->name);
		silent = alarms_calendar_silent(alarms, key, shown);
		if (silent)
			continue;
		for (file = 0; file < folder->count; file++) {
			for (group = 0; group < folder->files[file].count; group++)
				visit(alarms, folder->files[file].groups[group], NULL, 0, context);
		}
	}

	/* The accounts', shown as the service selects them unless the user chose. */
	for (at = 0; at < alarms->account_count; at++) {
		view = alarms->accounts[at].view;
		if (view == NULL)
			continue;
		for (calendar_at = 0; calendar_at < view->count; calendar_at++) {
			calendar = &view->calendars[calendar_at];
			(void)snprintf(key, sizeof(key), "%s/%s", alarms->accounts[at].card.id, calendar->info.stream);
			silent = alarms_calendar_silent(alarms, key, calendar->info.selected);
			if (silent)
				continue;
			for (event = 0; event < calendar->count; event++)
				visit(alarms, calendar->events[event].group, calendar->info.alarms, calendar->info.alarm_count, context);
		}
	}
}

/* Tells whether a calendar is hidden or quiet; shown is what it is until the user chose. */
static int
alarms_calendar_silent(
	const struct cs_alarms *alarms,
	const char *key,
	int shown)
{
	int chosen;
	int quiet;

	chosen = shown;
	quiet = 0;
	if (alarms->choices != NULL) {
		chosen = cal_choices_shown(alarms->choices, key, shown);
		quiet = cal_choices_quiet(alarms->choices, key);
	}

	return !chosen || quiet;
}

/* Lists a group's alarms of the last day that are due. */
static void
alarms_group_rings(
	struct cs_alarms *alarms,
	const struct ce_group *group,
	const int *standard,
	size_t standard_count,
	void *context)
{
	struct alarms_look *look;

	(void)alarms;
	look = context;
	(void)ce_rings(group, look->now - ALARMS_BACK_S, look->now, ce_zone_system(), standard, standard_count, alarms_take_ring, look);
}

/* Keeps the earliest moment of a group's alarms to come. */
static void
alarms_group_next(
	struct cs_alarms *alarms,
	const struct ce_group *group,
	const int *standard,
	size_t standard_count,
	void *context)
{
	int64_t *next;
	int64_t first;

	next = context;
	first = ce_ring_next(group, alarms->look.now, ce_zone_system(), standard, standard_count);
	if (first < *next)
		*next = first;
}

/* Takes one alarm of a look: one to be said is kept. */
static int
alarms_take_ring(
	void *context,
	const struct ce_ring *ring)
{
	struct alarms_look *look;
	int say;

	look = context;
	if (look->count >= ALARMS_RINGS)
		return 0;
	say = ce_told_take(&look->told, ring, look->now);
	if (!say)
		return 0;
	look->rings[look->count] = *ring;
	look->count++;

	return 0;
}
