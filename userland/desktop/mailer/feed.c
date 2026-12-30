/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The feed of the accounts the resident keeps (feed.h).
 *
 * One thread does all the reading.  Each round it hears the resident through
 * a control socket watcher, reads which accounts there are, reads the table
 * of each account that changed (and, every few seconds, of the one shown, so
 * that a lost word of a change or a stored change of the window is not
 * missed), looks for the body asked for, and tells the resident which folder
 * is in front.  What it makes it queues for the window, keeping only the
 * newest of each kind and account, so that a window that is busy finds no
 * long queue.
 *
 * The thread never starts the resident and never writes an account's
 * directory.  An error of a file or a table never ends it.
 */

#include "userland/desktop/mailer/feed.h"
#include "userland/desktop/mailer/mailer.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/pending.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* How often the accounts, the table shown and the body wanted are looked at again, in milliseconds. */
#ifndef ML_FEED_RECHECK_MS
#define ML_FEED_RECHECK_MS	5000
#endif

/* How often the folder in front is told again (the resident forgets it after a minute). */
#ifndef ML_FEED_FRONT_MS
#define ML_FEED_FRONT_MS	50000
#endif

/* How long the resident is away before the window is told. */
#ifndef ML_FEED_ABSENT_MS
#define ML_FEED_ABSENT_MS	10000
#endif

/* How often an account whose table cannot be read is tried again. */
#ifndef ML_FEED_BROKEN_MS
#define ML_FEED_BROKEN_MS	60000
#endif

/* The kind of accounts the feed watches, and the name it gives the resident. */
#define FEED_KIND		"mail"
#define FEED_NAME		"mailer"

/* One account of the resident the feed follows. */
struct feed_account {
	struct ol_card card;
	struct mr_reader *reader;	/* NULL: its table is not open */
	int named;			/* the form with its name alone was given */
	int changed;			/* its table is to be read again */
	int64_t retry_at;		/* after a failure of the table, not before this */
};

/* News waiting for the window. */
struct feed_node {
	struct feed_node *next;
	struct ml_feed_news news;
};

/* What the window asked; under the lock. */
struct feed_asked {
	char show_id[33];
	char show_stream[MB_STREAM_ROOM];
	unsigned shows;			/* how often a folder was asked */
	char body_id[33];
	char body_key[MB_KEY_ROOM];
	unsigned bodies;		/* how often a body was asked */
	unsigned syncs;
	int front;
	int closing;
};

/*
 * The feed.  lock guards asked and the queue of news (first, last); wake is
 * the pipe that ends the thread's wait.  Everything after them is the
 * thread's alone.
 */
struct ml_feed {
	char *directory;
	int (*ready)(void *context);
	void *context;
	struct ol_watch *watch;		/* NULL: the resident cannot be heard */
	pthread_t thread;
	pthread_mutex_t lock;
	int wake[2];
	struct feed_asked asked;
	struct feed_node *first;
	struct feed_node *last;

	/* Whether the window is still to be woken for the news queued. */
	int ready_due;

	/* The accounts, by id, and whether they were listed once. */
	struct feed_account accounts[ML_ONLINE_MAX];
	size_t account_count;
	int listed;

	/*
	 * The folder read with messages: the window's once it asked (chosen),
	 * else the first account's inbox.
	 */
	char show_id[33];
	char show_stream[MB_STREAM_ROOM];
	unsigned shows;
	int chosen;

	/*
	 * The body wanted: the state given to the window (MB_BODY_NOT_ASKED:
	 * none yet), the state last seen in the table, whether the table is to
	 * be looked at, and the request to the resident.
	 */
	char body_id[33];
	char body_key[MB_KEY_ROOM];
	unsigned bodies;
	unsigned body_given;
	unsigned body_state;
	int body_check;
	int body_send;
	int64_t body_send_at;
	uint32_t body_request;

	/* The syncs asked, and the folder last told in front and when again. */
	unsigned syncs;
	int front;
	char front_stream[MB_STREAM_ROOM];
	int64_t front_at;

	/* What the resident last said, and since when it is away. */
	struct ol_status status;
	int absent_told;
	int64_t absent_since;

	/* The next time of the recheck. */
	int64_t recheck_at;
};

static void *feed_thread(void *argument);
static void feed_round(struct ml_feed *feed, const struct feed_asked *asked);
static void feed_wait(struct ml_feed *feed);
static void feed_take_asked(struct ml_feed *feed, const struct feed_asked *asked);
static void feed_body_asked(struct ml_feed *feed, const char *id, const char *key);
static int feed_watch(struct ml_feed *feed);
static void feed_status(struct ml_feed *feed, int64_t now, int *relist);
static void feed_list(struct ml_feed *feed);
static int feed_same_cards(const struct ml_feed *feed, const struct ol_card *cards, size_t count);
static int feed_same_card(const struct ol_card *first, const struct ol_card *second);
static struct feed_account *feed_find(struct ml_feed *feed, const char *id);
static void feed_tables(struct ml_feed *feed, int64_t now, int due);
static void feed_table(struct ml_feed *feed, struct feed_account *account, int shown, int first, int64_t now);
static int feed_open_reader(struct ml_feed *feed, struct feed_account *account, int64_t now);
static void feed_name_only(struct ml_feed *feed, struct feed_account *account);
static void feed_choose_inbox(struct ml_feed *feed, struct feed_account *account, struct mr_view **view);
static void feed_give_view(struct ml_feed *feed, const struct mr_view *view);
static void feed_body(struct ml_feed *feed);
static void feed_send_body(struct ml_feed *feed, int64_t now);
static void feed_front(struct ml_feed *feed, int64_t now);
static void feed_answers(struct ml_feed *feed, int64_t now);
static int feed_json_pair(const char *first_name, const char *first, const char *second_name, const char *second, char **json);
static void feed_push(struct ml_feed *feed, struct ml_feed_news *news);
static void feed_drop_news(struct ml_feed *feed, unsigned kind);
static int feed_replaces(const struct ml_feed_news *newer, const struct ml_feed_news *older);
static void feed_release(struct ml_feed_news *news);
static void feed_tell(struct ml_feed *feed);
static void feed_notify(void *context);
static void feed_wake(struct ml_feed *feed);
static int feed_pipe(int pipe_fds[2]);
static int64_t feed_clock(void);

/*
 * Starts a feed of the accounts under directory, the directory of the kind
 * mail.
 *
 * ready is called on the feed's thread when news waits; when it returns
 * nonzero it is called again.  A resident that cannot be heard is not a
 * failure: the tables are still read.  Returns EINVAL, ENOMEM or an error of
 * the pipe or the thread.
 */
int
ml_feed_open(
	const char *directory,
	int (*ready)(void *context),
	void *context,
	struct ml_feed **feed)
{
	static const char *const kinds[] = { FEED_KIND };
	struct ml_feed *made;
	int error;

	/* Gives the caller no feed on every failure. */
	if (feed == NULL)
		return EINVAL;
	*feed = NULL;
	if (directory == NULL || directory[0] == '\0' || ready == NULL)
		return EINVAL;

	/* Takes room for the feed and its copy of the directory. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->directory = strdup(directory);
	if (made->directory == NULL) {
		free(made);
		return ENOMEM;
	}
	made->ready = ready;
	made->context = context;
	made->absent_since = feed_clock();

	/* The pipe that wakes the thread, and the lock of what it shares. */
	error = feed_pipe(made->wake);
	if (error != 0) {
		free(made->directory);
		free(made);
		return error;
	}
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0) {
		(void)close(made->wake[0]);
		(void)close(made->wake[1]);
		free(made->directory);
		free(made);
		return error;
	}

	/* The resident's voice; without it the tables are only looked at now and then. */
	error = ol_watch_open(kinds, 1U, FEED_NAME, feed_notify, made, &made->watch);
	if (error != 0)
		made->watch = NULL;

	/* The thread. */
	error = pthread_create(&made->thread, NULL, feed_thread, made);
	if (error != 0) {
		ol_watch_close(made->watch);
		(void)pthread_mutex_destroy(&made->lock);
		(void)close(made->wake[0]);
		(void)close(made->wake[1]);
		free(made->directory);
		free(made);
		return error;
	}

	/* Succeeded: the caller closes the feed. */
	*feed = made;
	return 0;
}

/*
 * Says which folder the window shows: of the account id, the folder stream
 * ("" and "" when it shows none of the resident's).  Its messages come as
 * the account's next news.
 */
void
ml_feed_show(
	struct ml_feed *feed,
	const char *id,
	const char *stream)
{
	if (feed == NULL || id == NULL || stream == NULL)
		return;

	/* Written for the thread. */
	(void)pthread_mutex_lock(&feed->lock);

	(void)snprintf(feed->asked.show_id, sizeof(feed->asked.show_id), "%s", id);
	(void)snprintf(feed->asked.show_stream, sizeof(feed->asked.show_stream), "%s", stream);
	feed->asked.shows++;

	(void)pthread_mutex_unlock(&feed->lock);

	feed_wake(feed);
}

/*
 * Asks for the body of the message key of the account id; "" no longer wants
 * one.  It comes as BODY news once it is there or could not be got, and again
 * each time it is asked for.
 */
void
ml_feed_body(
	struct ml_feed *feed,
	const char *id,
	const char *key)
{
	if (feed == NULL || id == NULL || key == NULL)
		return;

	/* Written for the thread. */
	(void)pthread_mutex_lock(&feed->lock);

	(void)snprintf(feed->asked.body_id, sizeof(feed->asked.body_id), "%s", id);
	(void)snprintf(feed->asked.body_key, sizeof(feed->asked.body_key), "%s", key);
	feed->asked.bodies++;

	(void)pthread_mutex_unlock(&feed->lock);

	feed_wake(feed);
}

/*
 * Says whether the window is in front: while it is, the resident is told the
 * folder shown so that it keeps it fresh.
 */
void
ml_feed_front(
	struct ml_feed *feed,
	int front)
{
	if (feed == NULL)
		return;

	/* Written for the thread. */
	(void)pthread_mutex_lock(&feed->lock);

	feed->asked.front = front;

	(void)pthread_mutex_unlock(&feed->lock);

	feed_wake(feed);
}

/*
 * Asks the resident to bring every account up to date now.
 */
void
ml_feed_sync(
	struct ml_feed *feed)
{
	if (feed == NULL)
		return;

	/* Written for the thread. */
	(void)pthread_mutex_lock(&feed->lock);

	feed->asked.syncs++;

	(void)pthread_mutex_unlock(&feed->lock);

	feed_wake(feed);
}

/*
 * Takes the oldest news waiting into *news; 0 when there is none.  What it
 * carries is the caller's (feed.h).
 */
int
ml_feed_take(
	struct ml_feed *feed,
	struct ml_feed_news *news)
{
	struct feed_node *node;

	if (feed == NULL || news == NULL)
		return 0;

	/* The oldest of the queue. */
	(void)pthread_mutex_lock(&feed->lock);

	node = feed->first;
	if (node != NULL) {
		feed->first = node->next;
		if (feed->first == NULL)
			feed->last = NULL;
	}

	(void)pthread_mutex_unlock(&feed->lock);

	if (node == NULL)
		return 0;
	*news = node->news;
	free(node);

	/* Succeeded: one piece of news is the caller's. */
	return 1;
}

/*
 * Ends the thread and frees the feed and every news not taken.  After it the
 * ready function is not called.
 */
void
ml_feed_close(
	struct ml_feed *feed)
{
	struct feed_node *node;
	size_t index;

	if (feed == NULL)
		return;

	/* The thread told to end, and waited for. */
	(void)pthread_mutex_lock(&feed->lock);

	feed->asked.closing = 1;

	(void)pthread_mutex_unlock(&feed->lock);

	feed_wake(feed);
	(void)pthread_join(feed->thread, NULL);

	/* The watcher's thread ends before the pipe it writes goes. */
	ol_watch_close(feed->watch);
	(void)close(feed->wake[0]);
	(void)close(feed->wake[1]);
	(void)pthread_mutex_destroy(&feed->lock);

	/* The news not taken, and the accounts' readers. */
	while (feed->first != NULL) {
		node = feed->first;
		feed->first = node->next;
		feed_release(&node->news);
		free(node);
	}
	for (index = 0U; index < feed->account_count; index++)
		mr_reader_close(feed->accounts[index].reader);
	free(feed->directory);
	free(feed);
}

/* The thread: a round, then a wait, until the feed is closed. */
static void *
feed_thread(
	void *argument)
{
	struct ml_feed *feed;
	struct feed_asked asked;

	feed = argument;

	/* The rounds. */
	for (;;) {
		/* What the window asked until now. */
		(void)pthread_mutex_lock(&feed->lock);

		asked = feed->asked;

		(void)pthread_mutex_unlock(&feed->lock);

		if (asked.closing)
			break;
		feed_round(feed, &asked);
		feed_wait(feed);
	}

	return NULL;
}

/* One round of the thread's work. */
static void
feed_round(
	struct ml_feed *feed,
	const struct feed_asked *asked)
{
	int64_t now;
	int relist;
	int due;

	now = feed_clock();

	/* The recheck's turn. */
	due = 0;
	if (now >= feed->recheck_at) {
		due = 1;
		feed->recheck_at = now + ML_FEED_RECHECK_MS;
	}

	/* What the window asked, then what the resident says. */
	feed_take_asked(feed, asked);
	relist = feed_watch(feed);
	feed_status(feed, now, &relist);

	/* The accounts there are. */
	if (!feed->listed || due || relist)
		feed_list(feed);
	feed_tell(feed);

	/* Their tables, the body wanted, and the folder in front. */
	feed_tables(feed, now, due);
	if (due && feed->body_given != MB_BODY_THERE)
		feed->body_check = 1;
	feed_body(feed);
	feed_send_body(feed, now);
	feed_front(feed, now);
	feed_answers(feed, now);
	feed_tell(feed);
}

/* Waits until the window asks, the resident speaks, or something is due. */
static void
feed_wait(
	struct ml_feed *feed)
{
	struct pollfd waited;
	char drained[64];
	ssize_t got;
	int64_t next;
	int64_t now;
	int timeout;

	/* The soonest due time: the recheck, the folder in front, the resident's absence, a request again. */
	next = feed->recheck_at;
	if (feed->front && feed->front_stream[0] != '\0' && feed->front_at < next)
		next = feed->front_at;
	if (!feed->status.running && !feed->absent_told && feed->absent_since + ML_FEED_ABSENT_MS < next)
		next = feed->absent_since + ML_FEED_ABSENT_MS;
	if (feed->body_send && feed->watch != NULL && feed->body_send_at < next)
		next = feed->body_send_at;

	/* How long that is. */
	now = feed_clock();
	timeout = 0;
	if (next > now)
		timeout = (int)(next - now);

	/* The wait; the pipe's bytes only wake it. */
	waited.fd = feed->wake[0];
	waited.events = POLLIN;
	waited.revents = 0;
	(void)poll(&waited, 1U, timeout);
	for (;;) {
		got = read(feed->wake[0], drained, sizeof(drained));
		if (got <= 0)
			break;
	}
}

/* Takes in what the window asked since the last round. */
static void
feed_take_asked(
	struct ml_feed *feed,
	const struct feed_asked *asked)
{
	struct feed_account *account;
	int error;

	/* A folder to show: its account is read again. */
	if (asked->shows != feed->shows) {
		feed->shows = asked->shows;
		feed->chosen = 1;
		memcpy(feed->show_id, asked->show_id, sizeof(feed->show_id));
		memcpy(feed->show_stream, asked->show_stream, sizeof(feed->show_stream));
		account = feed_find(feed, feed->show_id);
		if (account != NULL) {
			account->changed = 1;
			account->retry_at = 0;
		}
	}

	/* A body wanted. */
	if (asked->bodies != feed->bodies) {
		feed->bodies = asked->bodies;
		feed_body_asked(feed, asked->body_id, asked->body_key);
	}

	/* Every account brought up to date. */
	if (asked->syncs != feed->syncs && feed->watch != NULL) {
		error = ol_watch_send(feed->watch, 0U, OL_OP_SYNC, "{}", NULL);
		if (error == 0)
			feed->syncs = asked->syncs;
	}

	/* In front or not: told again at once when it comes to the front. */
	if (asked->front && !feed->front)
		feed->front_stream[0] = '\0';
	feed->front = asked->front;
}

/* Takes in a body asked for. */
static void
feed_body_asked(
	struct ml_feed *feed,
	const char *id,
	const char *key)
{
	struct feed_account *account;
	int differs;

	differs = strcmp(key, feed->body_key);
	if (differs == 0)
		differs = strcmp(id, feed->body_id);

	/*
	 * Another message: what waited for the window of the one before goes,
	 * and the resident is asked (also for a body that is there, which tells
	 * it that the message was opened).
	 */
	if (differs != 0) {
		(void)snprintf(feed->body_id, sizeof(feed->body_id), "%s", id);
		(void)snprintf(feed->body_key, sizeof(feed->body_key), "%s", key);
		feed_drop_news(feed, ML_FEED_BODY);
		feed->body_given = MB_BODY_NOT_ASKED;
		feed->body_state = MB_BODY_NOT_ASKED;
		feed->body_request = 0U;
		feed->body_send = 0;
		if (key[0] != '\0')
			feed->body_send = 1;
		feed->body_send_at = 0;
	} else if (feed->body_given == MB_BODY_FAILED) {
		/* One that failed, asked for again. */
		feed->body_send = 1;
		feed->body_send_at = 0;
	} else {
		/* The same one asked again: given again when it is there. */
		feed->body_given = MB_BODY_NOT_ASKED;
	}

	/* Its account's table is read, then the body looked at. */
	feed->body_check = 1;
	account = feed_find(feed, id);
	if (account != NULL) {
		account->changed = 1;
		account->retry_at = 0;
	}
}

/*
 * Takes the tables the resident says changed; returns 1 when it names an
 * account not known yet.
 */
static int
feed_watch(
	struct ml_feed *feed)
{
	struct feed_account *account;
	char id[33];
	int relist;
	int found;
	int differs;

	relist = 0;
	if (feed->watch == NULL)
		return 0;

	/* Each account whose table changed. */
	for (;;) {
		found = ol_watch_store_changed(feed->watch, 0U, id);
		if (!found)
			break;
		account = feed_find(feed, id);
		if (account == NULL) {
			relist = 1;
			continue;
		}
		account->changed = 1;
		account->retry_at = 0;

		/* The body wanted may be among what changed. */
		differs = strcmp(id, feed->body_id);
		if (differs == 0)
			feed->body_check = 1;
	}

	return relist;
}

/* Takes what the resident says of its work, and tells the window. */
static void
feed_status(
	struct ml_feed *feed,
	int64_t now,
	int *relist)
{
	struct ml_feed_news news;
	struct ol_status status;
	size_t index;
	int was_running;
	int changed;

	changed = 0;
	if (feed->watch != NULL)
		changed = ol_watch_get(feed->watch, 0U, &status);
	if (changed) {
		was_running = feed->status.running;
		feed->status = status;

		/* A resident that came back may have changed anything, and knows no folder in front. */
		if (status.running && !was_running) {
			for (index = 0U; index < feed->account_count; index++) {
				feed->accounts[index].changed = 1;
				feed->accounts[index].retry_at = 0;
			}
			feed->absent_told = 0;
			feed->front_stream[0] = '\0';
			feed->body_check = 1;
			if (feed->body_key[0] != '\0' && feed->body_state == MB_BODY_NOT_ASKED) {
				feed->body_send = 1;
				feed->body_send_at = now;
			}
		}

		/* One that went: its absence counts from now. */
		if (!status.running && was_running)
			feed->absent_since = now;

		/* An account it names that is not known here. */
		for (index = 0U; index < status.count; index++) {
			if (feed_find(feed, status.accounts[index].id) == NULL)
				*relist = 1;
		}
	}

	/* A running resident's words are told at once; an absent one's after a while, and once. */
	if (feed->status.running && !changed)
		return;
	if (!feed->status.running) {
		if (now < feed->absent_since + ML_FEED_ABSENT_MS)
			return;
		if (feed->absent_told && !changed)
			return;
		feed->absent_told = 1;
	}

	memset(&news, 0, sizeof(news));
	news.kind = ML_FEED_STATUS;
	news.status = feed->status;
	feed_push(feed, &news);
}

/* Reads which accounts there are; a change is told to the window. */
static void
feed_list(
	struct ml_feed *feed)
{
	struct feed_account next[ML_ONLINE_MAX];
	struct feed_account *old;
	struct ml_feed_news news;
	struct ol_card *cards;
	size_t count;
	size_t index;
	char (*ids)[33];
	int same;
	int error;

	/* The accounts under the directory; a failure keeps what was known. */
	error = ol_cards_read(feed->directory, &cards, &count);
	if (error != 0)
		return;
	if (count > ML_ONLINE_MAX)
		count = ML_ONLINE_MAX;
	same = feed_same_cards(feed, cards, count);
	if (feed->listed && same) {
		free(cards);
		return;
	}

	/* The ids for the window. */
	ids = calloc(ML_ONLINE_MAX, sizeof(ids[0]));
	if (ids == NULL) {
		free(cards);
		return;
	}

	/* Each account keeps what it had when it is as before. */
	for (index = 0U; index < count; index++) {
		memcpy(ids[index], cards[index].id, sizeof(ids[index]));
		old = feed_find(feed, cards[index].id);
		same = 0;
		if (old != NULL)
			same = feed_same_card(&old->card, &cards[index]);
		if (same) {
			next[index] = *old;
			old->reader = NULL;
			continue;
		}

		/* A new one, or one whose name changed. */
		memset(&next[index], 0, sizeof(next[index]));
		next[index].card = cards[index];
		next[index].changed = 1;
	}

	/* The readers not taken over are closed. */
	for (index = 0U; index < feed->account_count; index++)
		mr_reader_close(feed->accounts[index].reader);
	memcpy(feed->accounts, next, count * sizeof(next[0]));
	feed->account_count = count;
	feed->listed = 1;
	free(cards);

	memset(&news, 0, sizeof(news));
	news.kind = ML_FEED_LIST;
	news.ids = ids;
	news.count = count;
	feed_push(feed, &news);
}

/* Whether the cards read are those of the accounts known, in the same order. */
static int
feed_same_cards(
	const struct ml_feed *feed,
	const struct ol_card *cards,
	size_t count)
{
	size_t index;
	int same;

	if (count != feed->account_count)
		return 0;

	/* One after another. */
	for (index = 0U; index < count; index++) {
		same = feed_same_card(&feed->accounts[index].card, &cards[index]);
		if (!same)
			return 0;
	}

	return 1;
}

/* Whether two cards name the same account in the same way. */
static int
feed_same_card(
	const struct ol_card *first,
	const struct ol_card *second)
{
	int differs;

	differs = strcmp(first->id, second->id);
	if (differs != 0)
		return 0;
	differs = strcmp(first->address, second->address);
	if (differs != 0)
		return 0;
	if (first->service != second->service)
		return 0;

	return 1;
}

/* The account of an id, or NULL. */
static struct feed_account *
feed_find(
	struct ml_feed *feed,
	const char *id)
{
	size_t index;
	int differs;

	/* Each account. */
	for (index = 0U; index < feed->account_count; index++) {
		differs = strcmp(feed->accounts[index].card.id, id);
		if (differs == 0)
			return &feed->accounts[index];
	}

	return NULL;
}

/* Reads each account that is due, telling the window of each as it is read. */
static void
feed_tables(
	struct ml_feed *feed,
	int64_t now,
	int due)
{
	struct feed_account *account;
	size_t index;
	int shown;
	int wanted;
	int same;

	/* Each account. */
	for (index = 0U; index < feed->account_count; index++) {
		account = &feed->accounts[index];
		same = strcmp(account->card.id, feed->show_id);
		shown = same == 0;
		same = strcmp(account->card.id, feed->body_id);
		wanted = same == 0 && feed->body_key[0] != '\0';

		/* Changed, never opened, or the recheck's turn for the one shown or whose body is wanted. */
		if (!account->changed && account->reader != NULL && !(due && (shown || wanted)))
			continue;
		if (now < account->retry_at)
			continue;
		feed_table(feed, account, shown, index == 0U, now);
		feed_tell(feed);
	}
}

/* Reads one account's table and tells the window what changed. */
static void
feed_table(
	struct ml_feed *feed,
	struct feed_account *account,
	int shown,
	int first,
	int64_t now)
{
	struct mr_view *view;
	const char *stream;
	int error;

	/* The table, or the account's name alone until there is one. */
	error = feed_open_reader(feed, account, now);
	if (error != 0)
		return;

	/* The messages of the folder shown; only the folders of the others. */
	stream = "";
	if (shown)
		stream = feed->show_stream;
	error = mr_reader_read(account->reader, stream, &view);
	if (error != 0) {
		account->changed = 1;
		account->retry_at = now + ML_FEED_BROKEN_MS;
		return;
	}
	account->changed = 0;
	if (view == NULL)
		return;

	/* Until the window chooses, the first account's inbox is read for it. */
	if (!feed->chosen && first && stream[0] == '\0')
		feed_choose_inbox(feed, account, &view);
	feed_give_view(feed, view);
	mr_view_free(view);
}

/* Opens an account's reader; nonzero when there is none to read. */
static int
feed_open_reader(
	struct ml_feed *feed,
	struct feed_account *account,
	int64_t now)
{
	char directory[PATH_MAX];
	int written;
	int error;

	if (account->reader != NULL)
		return 0;

	/* The account's directory. */
	written = snprintf(directory, sizeof(directory), "%s/%s", feed->directory, account->card.id);
	if (written < 0 || (size_t)written >= sizeof(directory))
		return ENAMETOOLONG;

	/* No table yet: tried again each round; another failure, after a while. */
	error = mr_reader_open(directory, &account->card, &account->reader);
	if (error == ENOENT) {
		account->changed = 0;
		feed_name_only(feed, account);
		return error;
	}
	if (error != 0) {
		account->retry_at = now + ML_FEED_BROKEN_MS;
		return error;
	}

	/* Succeeded: the reader is open. */
	return 0;
}

/* Gives the window an account that has no table yet: its name, with no folders. */
static void
feed_name_only(
	struct ml_feed *feed,
	struct feed_account *account)
{
	struct mr_view view;

	if (account->named)
		return;

	/* A view of the card alone. */
	memset(&view, 0, sizeof(view));
	view.card = account->card;
	feed_give_view(feed, &view);
	account->named = 1;
}

/* Reads the inbox in place of the folders alone, when there is one. */
static void
feed_choose_inbox(
	struct ml_feed *feed,
	struct feed_account *account,
	struct mr_view **view)
{
	struct mr_view *inbox;
	const struct mb_folder *folder;
	size_t index;
	int error;

	/* The folder that plays the inbox. */
	folder = NULL;
	for (index = 0U; index < (*view)->folder_count; index++) {
		if ((*view)->folders[index].role == MB_ROLE_INBOX) {
			folder = &(*view)->folders[index];
			break;
		}
	}
	if (folder == NULL)
		return;

	/* Its messages; a failure keeps the folders alone. */
	error = mr_reader_read(account->reader, folder->stream, &inbox);
	if (error != 0 || inbox == NULL)
		return;
	(void)snprintf(feed->show_id, sizeof(feed->show_id), "%s", account->card.id);
	(void)snprintf(feed->show_stream, sizeof(feed->show_stream), "%s", folder->stream);
	mr_view_free(*view);
	*view = inbox;
}

/* Makes a view into the window's form and queues it. */
static void
feed_give_view(
	struct ml_feed *feed,
	const struct mr_view *view)
{
	struct ml_feed_news news;
	struct ml_shown *shown;
	int error;

	error = ml_shown_make(view, time(NULL), &shown);
	if (error != 0)
		return;
	shown->refused = view->refused;

	memset(&news, 0, sizeof(news));
	news.kind = ML_FEED_SHOWN;
	news.shown = shown;
	feed_push(feed, &news);
}

/* Looks at the body wanted and queues it once it is there or could not be got. */
static void
feed_body(
	struct ml_feed *feed)
{
	struct feed_account *account;
	struct ml_feed_news news;
	struct mr_body body;
	int error;

	if (!feed->body_check || feed->body_key[0] == '\0')
		return;

	/* Its account's reader (the table is read by feed_tables). */
	account = feed_find(feed, feed->body_id);
	if (account == NULL || account->reader == NULL)
		return;
	feed->body_check = 0;
	error = mr_reader_body(account->reader, feed->body_key, &body);
	if (error != 0)
		return;
	feed->body_state = body.state;

	/* Being got again: what comes of it is given. */
	if (body.state == MB_BODY_ASKED)
		feed->body_given = MB_BODY_NOT_ASKED;

	/* Only an end, and only once. */
	if ((body.state != MB_BODY_THERE && body.state != MB_BODY_TEXT && body.state != MB_BODY_FAILED) ||
	    body.state == feed->body_given) {
		mr_body_clear(&body);
		return;
	}
	feed->body_given = body.state;

	memset(&news, 0, sizeof(news));
	news.kind = ML_FEED_BODY;
	memcpy(news.key, feed->body_key, sizeof(news.key));
	news.body = body;
	feed_push(feed, &news);
}

/* Asks the resident for the body wanted. */
static void
feed_send_body(
	struct ml_feed *feed,
	int64_t now)
{
	char *json;
	int error;

	if (!feed->body_send || now < feed->body_send_at || feed->watch == NULL)
		return;

	/* The account and the key. */
	error = feed_json_pair("account", feed->body_id, "key", feed->body_key, &json);
	if (error != 0) {
		feed->body_send = 0;
		return;
	}
	error = ol_watch_send(feed->watch, 0U, MB_ASK_BODY, json, &feed->body_request);
	free(json);
	if (error != 0) {
		feed->body_send_at = now + ML_FEED_RECHECK_MS;
		return;
	}
	feed->body_send = 0;
}

/* Tells the resident the folder in front, at once when it changed and then every so often. */
static void
feed_front(
	struct ml_feed *feed,
	int64_t now)
{
	char *json;
	int differs;
	int error;

	/* Nothing in front: told at once when something is again. */
	if (!feed->front || !feed->chosen || feed->show_stream[0] == '\0' || feed->watch == NULL) {
		feed->front_stream[0] = '\0';
		return;
	}

	differs = strcmp(feed->front_stream, feed->show_stream);
	if (differs == 0 && now < feed->front_at)
		return;

	/* The stream is always named: without it the resident hurries every folder. */
	error = feed_json_pair("stream", feed->show_stream, NULL, NULL, &json);
	if (error != 0)
		return;
	error = ol_watch_send(feed->watch, 0U, OL_OP_FRONT, json, NULL);
	free(json);
	if (error != 0) {
		/* Tried again next round. */
		feed->front_stream[0] = '\0';
		return;
	}
	memcpy(feed->front_stream, feed->show_stream, sizeof(feed->front_stream));
	feed->front_at = now + ML_FEED_FRONT_MS;
}

/* Takes the resident's answers; only that of the body asked matters. */
static void
feed_answers(
	struct ml_feed *feed,
	int64_t now)
{
	struct mj_value *value;
	size_t kind;
	uint32_t request;
	int64_t code;
	size_t length;
	char *json;
	int taken;
	int error;

	if (feed->watch == NULL)
		return;

	/* Each answer. */
	for (;;) {
		taken = ol_watch_answer(feed->watch, &kind, &request, &json);
		if (!taken)
			break;

		/* A resident not yet ready for the account is asked again later. */
		if (json != NULL && request == feed->body_request && feed->body_request != 0U) {
			feed->body_request = 0U;
			length = strlen(json);
			error = ol_json_parse(json, length, &value);
			if (error == 0) {
				error = ol_json_integer(value, "error", &code);
				if (error == 0 && code == EAGAIN && feed->body_state == MB_BODY_NOT_ASKED) {
					feed->body_send = 1;
					feed->body_send_at = now + ML_FEED_RECHECK_MS;
				}
				mj_free(value);
			}
		}
		free(json);
	}
}

/* Writes a JSON object of one or two string members; second_name may be NULL. */
static int
feed_json_pair(
	const char *first_name,
	const char *first,
	const char *second_name,
	const char *second,
	char **json)
{
	struct mj_value *root;
	size_t length;
	int error;

	*json = NULL;
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;

	/* The members. */
	error = ol_json_set_text(root, first_name, first);
	if (error == 0 && second_name != NULL)
		error = ol_json_set_text(root, second_name, second);
	if (error == 0)
		error = ol_json_write(root, json, &length);
	mj_free(root);

	return error;
}

/* Queues news, in place of an older one of the same kind (and account) not yet taken. */
static void
feed_push(
	struct ml_feed *feed,
	struct ml_feed_news *news)
{
	struct feed_node *node;
	struct feed_node *older;
	struct feed_node **link;
	struct feed_node *last;
	int replaces;
	int empty;

	node = calloc(1U, sizeof(*node));
	if (node == NULL) {
		feed_release(news);
		return;
	}
	node->news = *news;

	(void)pthread_mutex_lock(&feed->lock);

	/* The window is woken only when it had nothing to take. */
	empty = feed->first == NULL;

	/* The older one it replaces goes. */
	older = NULL;
	last = NULL;
	for (link = &feed->first; *link != NULL; link = &(*link)->next) {
		replaces = feed_replaces(news, &(*link)->news);
		if (replaces) {
			older = *link;
			*link = older->next;
			break;
		}
		last = *link;
	}
	if (older != NULL && older == feed->last)
		feed->last = last;

	/* At the end. */
	if (feed->first == NULL)
		feed->first = node;
	else
		feed->last->next = node;
	feed->last = node;

	(void)pthread_mutex_unlock(&feed->lock);

	if (older != NULL) {
		feed_release(&older->news);
		free(older);
	}
	if (empty)
		feed->ready_due = 1;
}

/* Takes the news of a kind out of the queue. */
static void
feed_drop_news(
	struct ml_feed *feed,
	unsigned kind)
{
	struct feed_node *dropped;
	struct feed_node *node;
	struct feed_node **link;
	struct feed_node *last;

	dropped = NULL;

	/* Out of the queue under the lock, freed after it. */
	(void)pthread_mutex_lock(&feed->lock);

	last = NULL;
	link = &feed->first;
	while (*link != NULL) {
		node = *link;
		if (node->news.kind != kind) {
			last = node;
			link = &node->next;
			continue;
		}
		*link = node->next;
		node->next = dropped;
		dropped = node;
	}
	feed->last = last;

	(void)pthread_mutex_unlock(&feed->lock);

	while (dropped != NULL) {
		node = dropped;
		dropped = node->next;
		feed_release(&node->news);
		free(node);
	}
}

/* Whether newer news takes the place of older news. */
static int
feed_replaces(
	const struct ml_feed_news *newer,
	const struct ml_feed_news *older)
{
	int differs;

	if (newer->kind != older->kind)
		return 0;

	/* An account's only takes the place of the same account's. */
	if (newer->kind == ML_FEED_SHOWN) {
		differs = strcmp(newer->shown->id, older->shown->id);
		if (differs != 0)
			return 0;
	}

	return 1;
}

/* Frees what news carries. */
static void
feed_release(
	struct ml_feed_news *news)
{
	ml_shown_free(news->shown);
	news->shown = NULL;
	free(news->ids);
	news->ids = NULL;
	mr_body_clear(&news->body);
}

/* Wakes the window for news queued since it had none; a refusal is tried again. */
static void
feed_tell(
	struct ml_feed *feed)
{
	int status;

	if (!feed->ready_due)
		return;

	status = feed->ready(feed->context);
	if (status == 0)
		feed->ready_due = 0;
}

/* The watcher's notice, on its thread: the feed's thread is woken. */
static void
feed_notify(
	void *context)
{
	feed_wake(context);
}

/* Ends the thread's wait. */
static void
feed_wake(
	struct ml_feed *feed)
{
	ssize_t written;
	char byte;

	/* A full pipe already wakes it. */
	byte = 0;
	written = write(feed->wake[1], &byte, 1U);
	(void)written;
}

/* Makes the pipe of the wake-ups, neither end blocking. */
static int
feed_pipe(
	int pipe_fds[2])
{
	int status;
	int flags;
	int index;
	int error;

	status = pipe(pipe_fds);
	if (status != 0)
		return errno;

	/* Both ends non-blocking and not passed to programs. */
	for (index = 0; index < 2; index++) {
		flags = fcntl(pipe_fds[index], F_GETFL);
		status = -1;
		if (flags >= 0)
			status = fcntl(pipe_fds[index], F_SETFL, flags | O_NONBLOCK);
		if (status == 0)
			status = fcntl(pipe_fds[index], F_SETFD, FD_CLOEXEC);
		if (status != 0) {
			error = errno;
			(void)close(pipe_fds[0]);
			(void)close(pipe_fds[1]);
			return error;
		}
	}

	return 0;
}

/* The monotonic time in milliseconds. */
static int64_t
feed_clock(
	void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
