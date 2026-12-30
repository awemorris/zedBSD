/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The feed of the accounts the resident keeps (feed.h).
 *
 * One thread does all the reading and the saving.  Each round it first saves
 * the changes the window asked, then hears the resident through a control
 * socket watcher, reads which accounts there are, reads the table
 * of each account that changed (and, every few seconds, of the one shown, so
 * that a lost word of a change or a stored change of the window is not
 * missed), looks for the body asked for, and tells the resident which folder
 * is in front.  What it makes it queues for the window, keeping only the
 * newest of each kind and account, so that a window that is busy finds no
 * long queue.
 *
 * The thread never starts the resident and writes an account's directory only
 * to leave a change in its incoming/.  An error of a file or a table never
 * ends it.
 */

#include "userland/desktop/mailer/feed.h"
#include "userland/desktop/mailer/mailer.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/pending.h"
#include "userland/desktop/mailsync/local.h"
#include "userland/desktop/mailsync/waiting.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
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

/* In the queue of changes: the refused changes of an account are discarded. */
#define FEED_DROP_REFUSED	100U

/* In the queue of changes: a draft to be stored (or taken away), and one to be read back. */
#define FEED_KEEP		101U
#define FEED_DRAFT_OPEN		102U

/* In the queue of changes: a message to send. */
#define FEED_SEND		103U

/* In the queue of changes: something asked of a message of the Outbox. */
#define FEED_SEND_ASK		104U

/* How long the resident's answer to such a request is waited for. */
#ifndef ML_FEED_ASK_MS
#define ML_FEED_ASK_MS		10000
#endif

/* The most such requests waiting for their answer. */
#define FEED_ASKS_MAX		8U

/* A message not taken yet is waited for so long, looked at so often. */
#define FEED_TAKE_TRIES		10
#define FEED_TAKE_PAUSE_NS	100000000L

/* What a search finds of a message that was to be put. */
#define FEED_PLACED_NONE	0U	/* nothing: it is not there */
#define FEED_PLACED_WAITS	1U	/* it waits to be sent */
#define FEED_PLACED_SENT	2U	/* the resident recorded that it was sent */
#define FEED_PLACED_GONE	3U	/* it was discarded: not sent, and its uuid is not taken again */

/* The local folder of the drafts of accounts that are going. */
#define FEED_LOCAL_DRAFTS	"Drafts"

/* The kind of accounts the feed watches, and the name it gives the resident. */
#define FEED_KIND		"mail"
#define FEED_NAME		"mailer"

/* One account of the resident the feed follows. */
struct feed_account {
	struct ol_card card;
	struct mr_reader *reader;	/* NULL: its table is not open */
	int named;			/* the form with its name alone was given */
	int swept;			/* what old writes left in drafts/ was removed */
	int changed;			/* its table is to be read again */
	int64_t retry_at;		/* after a failure of the table, not before this */
};

/* A message looked for among those that wait. */
struct feed_search {
	const char *uuid;
	int found;
};

/* A request about a message of the Outbox whose answer is awaited. */
struct feed_ask {
	uint32_t request;
	unsigned what;			/* ML_SEND_* */
	int64_t deadline;
	char id[33];
	char uuid[37];
};

/*
 * The discard of a message whose draft was stored, awaiting its answer;
 * request 0 for none.
 */
struct feed_move {
	uint32_t request;
	int64_t deadline;
	char id[33];
	char draft[37];
	char from[37];
};

/* Where a message a draft was made of stands. */
struct feed_place {
	int found;			/* it waits */
	uint64_t seq;			/* 0: the resident has not taken it yet */
	int unsure;			/* it may have arrived */
	int sent;			/* the service took it; only the copy into Sent is left */
};

/* News waiting for the window. */
struct feed_node {
	struct feed_node *next;
	struct ml_feed_news news;
};

/*
 * A change the window asked, in the queue until it is saved: while it waits,
 * no form of its account is given to the window.
 */
struct feed_change {
	struct feed_change *next;
	unsigned change;		/* ML_CHANGE_* or FEED_* */
	char id[33];
	char key[MB_KEY_ROOM];		/* FEED_DRAFT_OPEN: the draft's uuid */
	struct ml_kept *kept;		/* FEED_KEEP */
	struct ml_letter *letter;	/* FEED_SEND */
	unsigned what;			/* FEED_SEND_ASK: ML_SEND_*, the message's uuid in key */
	int busy;			/* the thread is doing it; under the lock */
	char from[MB_STREAM_ROOM];	/* of a MOVE */
	char to[MB_STREAM_ROOM];	/* of a MOVE */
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
 * The feed.  lock guards asked, the queue of news (first, last) and the queue
 * of changes (first_change, last_change); wake is the pipe that ends the
 * thread's wait.  Everything after them is the thread's alone.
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
	struct feed_change *first_change;
	struct feed_change *last_change;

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

	/* The requests about messages of the Outbox, waiting for their answers. */
	struct feed_ask asks[FEED_ASKS_MAX];
	size_t ask_count;

	/*
	 * The messages moved into Drafts: the discard awaited, whether the
	 * drafts that name their message are to be looked at again, whether
	 * any did at the last look, and the messages this window asked to move.
	 */
	struct feed_move move;
	int look_moves;
	int moving;
	char asked_moves[FEED_ASKS_MAX][37];
	size_t asked_move_count;
};

static void *feed_thread(void *argument);
static void feed_round(struct ml_feed *feed, const struct feed_asked *asked);
static void feed_wait(struct ml_feed *feed);
static void feed_queue_change(struct ml_feed *feed, struct feed_change *change);
static void feed_changes(struct ml_feed *feed);
static int feed_save(struct ml_feed *feed, const struct feed_change *change);
static void feed_keep(struct ml_feed *feed, struct ml_kept *kept);
static int feed_send(struct ml_feed *feed, struct ml_letter *letter);
static int feed_send_note(const char *directory, struct ml_letter *letter);
static void feed_send_ask(struct ml_feed *feed, const struct feed_change *change);
static int feed_send_seq(struct ml_feed *feed, const struct feed_change *change, uint64_t *seq);
static int feed_send_look(const char *directory, const char *uuid, unsigned what, uint64_t *seq);
static int feed_ask_send(struct ml_feed *feed, const struct feed_change *change, uint64_t seq);
static void feed_ask_news(struct ml_feed *feed, const char *id, const char *uuid, unsigned what, int error);
static void feed_ask_answered(struct ml_feed *feed, uint32_t request, const char *json);
static void feed_asks_expire(struct ml_feed *feed, int64_t now);
static void feed_move_start(struct ml_feed *feed, const struct feed_change *change);
static void feed_move_asked(struct ml_feed *feed, const char *from);
static int feed_move_make(const char *directory, const char *from, char draft[37]);
static int feed_move_drafted(const char *directory, const char *from, char draft[37]);
static int feed_move_write(struct ol_db *db, const char *directory, const struct ol_change *change, char draft[37]);
static int feed_move_stage(struct ol_db *db, const char *uuid, int *unsure, int *sent);
static void feed_moves(struct ml_feed *feed);
static void feed_move_step(struct ml_feed *feed, const char *id, const char *directory, const struct mb_draft *draft);
static int feed_move_place(const char *directory, const char *from, struct feed_place *place);
static void feed_move_take(struct ml_feed *feed, const char *id);
static void feed_move_discard(struct ml_feed *feed, const char *id, const struct mb_draft *draft, uint64_t seq);
static void feed_move_answered(struct ml_feed *feed, uint32_t request, const char *json);
static int feed_move_mark(const char *directory, const char *uuid, const char *from, int unsure, int release);
static void feed_move_drop(struct ml_feed *feed, const char *id, const char *directory, const char *uuid, const char *from, int error);
static void feed_move_news(struct ml_feed *feed, const char *id, const char *draft, const char *from, int error);
static void feed_move_expire(struct ml_feed *feed, int64_t now);
static void feed_send_local(struct ml_feed *feed, const char *directory, struct ml_letter *letter);
static int feed_send_again(struct ml_feed *feed, const char *directory, struct ml_letter *letter, int *settled);
static int feed_send_placed(const char *directory, const char *uuid, unsigned *placed);
static int feed_search_each(void *context, const struct ol_change *change);
static int feed_search_table(const char *directory, const char *uuid, int *found, unsigned *record);
static int feed_search_named(const char *directory, const char *uuid, int *named);
static int feed_send_put(const char *directory, const struct ml_letter *letter);
static int feed_temporary(const char *directory, const char *bytes, size_t length, int *descriptor);
static void feed_sent_news(struct ml_feed *feed, struct ml_letter *letter, int error, int local, int give);
static void feed_merge(struct ml_kept *newer, struct ml_kept *older);
static int feed_keep_store(const char *directory, struct ml_kept *kept);
static int feed_keep_local(const char *directory, struct ml_kept *kept, int *missing);
static int feed_local_put(const char *raw, size_t length);
static int feed_forgotten(const char *directory);
static void feed_kept_news(struct ml_feed *feed, struct ml_kept *kept, int error, int local);
static void feed_draft_read(struct ml_feed *feed, const char *id, const char *uuid);
static int feed_draft_files(const char *directory, const struct mb_draft *draft, struct ml_attachment **files);
static int feed_directory(const struct ml_feed *feed, const char *id, char *directory, size_t room);
static void feed_discard(struct ml_feed *feed, const char *id);
static void feed_failed(struct ml_feed *feed, const char *key, int error);
static void feed_read_again(struct ml_feed *feed, const char *id);
static int feed_waits(const struct ml_feed *feed, const char *id);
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
 * Takes what the user did with the message key of the account id
 * (ML_CHANGE_*): it is saved on the feed's thread, after those asked before,
 * and the resident is told to take it in.  A MOVE names the streams of the
 * folder the user saw the message in and of the one it goes to.  A change
 * that cannot be saved comes back as FAILED news, and the account is given
 * again as it is.  Returns EINVAL or ENOMEM; then nothing is asked.
 */
int
ml_feed_change(
	struct ml_feed *feed,
	unsigned change,
	const char *id,
	const char *key,
	const char *from,
	const char *to)
{
	struct feed_change *made;

	/* A change names its account and message, a move its folders too. */
	if (feed == NULL || id == NULL || key == NULL)
		return EINVAL;
	if (change != ML_CHANGE_SEEN && change != ML_CHANGE_MOVE && change != ML_CHANGE_REMOVE)
		return EINVAL;
	if (change == ML_CHANGE_MOVE && (from == NULL || to == NULL))
		return EINVAL;

	/* A copy of what was asked. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->change = change;
	(void)snprintf(made->id, sizeof(made->id), "%s", id);
	(void)snprintf(made->key, sizeof(made->key), "%s", key);
	if (change == ML_CHANGE_MOVE) {
		(void)snprintf(made->from, sizeof(made->from), "%s", from);
		(void)snprintf(made->to, sizeof(made->to), "%s", to);
	}

	feed_queue_change(feed, made);

	/* Succeeded: the thread saves it. */
	return 0;
}

/*
 * Asks the resident to discard the changes of the account id that the
 * service refused, but the sends (they are the outbox's).  Without a running
 * resident nothing is discarded.
 */
void
ml_feed_drop_refused(
	struct ml_feed *feed,
	const char *id)
{
	struct feed_change *made;

	if (feed == NULL || id == NULL)
		return;

	/* Queued like a change; without memory the user asks again. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return;
	made->change = FEED_DROP_REFUSED;
	(void)snprintf(made->id, sizeof(made->id), "%s", id);

	feed_queue_change(feed, made);
}

/*
 * Stores what is being written as its account's draft, or takes the draft
 * away, in the order asked; DRAFT news tells how it went.  One still waiting
 * for the same draft is joined with it, the newer texts with the bytes of
 * both.  Returns EINVAL or ENOMEM; then kept stays the caller's.
 */
int
ml_feed_keep(
	struct ml_feed *feed,
	struct ml_kept *kept)
{
	struct feed_change *made;
	struct feed_change *change;
	struct feed_change *same;
	struct ml_kept *older;
	int differs;

	if (feed == NULL || kept == NULL)
		return EINVAL;

	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* The last one of this draft that waits, not the one the thread is doing. */
	(void)pthread_mutex_lock(&feed->lock);

	same = NULL;
	for (change = feed->first_change; change != NULL; change = change->next) {
		if (change->busy || change->change != FEED_KEEP)
			continue;
		differs = strcmp(change->id, kept->id);
		if (differs == 0)
			differs = strcmp(change->kept->draft.uuid, kept->draft.uuid);
		if (differs == 0)
			same = change;
	}

	/* One the window did not let go of takes the newer form in its place. */
	older = NULL;
	if (same != NULL && !same->kept->last && !same->kept->remove) {
		older = same->kept;
		feed_merge(kept, older);
		same->kept = kept;
	}

	(void)pthread_mutex_unlock(&feed->lock);

	if (older != NULL) {
		ml_kept_free(older);
		free(made);
		feed_wake(feed);
		return 0;
	}

	/* Queued like a change. */
	made->change = FEED_KEEP;
	(void)snprintf(made->id, sizeof(made->id), "%s", kept->id);
	made->kept = kept;
	feed_queue_change(feed, made);

	/* Succeeded: the thread stores it. */
	return 0;
}

/*
 * Sends the message: on the thread, after what was asked before, its draft
 * is stored, its change put into the account's incoming/ and the resident
 * told to take it, and the draft taken away; SENT news tells how it went.
 * The message of an account being removed is not sent but kept in the local
 * folder Drafts.  Returns EINVAL or ENOMEM; then letter stays the caller's.
 */
int
ml_feed_send(
	struct ml_feed *feed,
	struct ml_letter *letter)
{
	struct feed_change *made;

	if (feed == NULL || letter == NULL || letter->kept == NULL)
		return EINVAL;

	/* Queued like a change, after the keeps asked before. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->change = FEED_SEND;
	(void)snprintf(made->id, sizeof(made->id), "%s", letter->kept->id);
	made->letter = letter;
	feed_queue_change(feed, made);

	/* Succeeded: the thread sends it. */
	return 0;
}

/*
 * Asks what the user wants of a message of the Outbox of an account, named by
 * its uuid: ML_SEND_CHECK, ML_SEND_TWICE or ML_SEND_DISCARD, answered by
 * ML_FEED_SEND_DONE, or ML_SEND_TO_DRAFT, answered by ML_FEED_MOVED.  Returns
 * 0, EINVAL or ENOMEM.
 */
int
ml_feed_send_ask(
	struct ml_feed *feed,
	unsigned what,
	const char *id,
	const char *uuid)
{
	struct feed_change *made;

	/* What is asked, of which message. */
	if (feed == NULL || id == NULL || uuid == NULL)
		return EINVAL;
	if (what != ML_SEND_CHECK && what != ML_SEND_TWICE && what != ML_SEND_DISCARD && what != ML_SEND_TO_DRAFT)
		return EINVAL;

	/* A copy of what was asked. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->change = FEED_SEND_ASK;
	made->what = what;
	(void)snprintf(made->id, sizeof(made->id), "%s", id);
	(void)snprintf(made->key, sizeof(made->key), "%s", uuid);
	feed_queue_change(feed, made);

	/* Succeeded: the thread asks it, and the answer comes as news. */
	return 0;
}

/*
 * Asks for the draft uuid of the account id to be read back; it comes as
 * DRAFT_OPENED news, after what was asked before is done.  Returns EINVAL or
 * ENOMEM.
 */
int
ml_feed_draft_open(
	struct ml_feed *feed,
	const char *id,
	const char *uuid)
{
	struct feed_change *made;

	if (feed == NULL || id == NULL || uuid == NULL)
		return EINVAL;

	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->change = FEED_DRAFT_OPEN;
	(void)snprintf(made->id, sizeof(made->id), "%s", id);
	(void)snprintf(made->key, sizeof(made->key), "%s", uuid);
	feed_queue_change(feed, made);

	/* Succeeded: the thread reads it. */
	return 0;
}

/*
 * Reports whether something the window asked is still to be done; its news
 * is queued before this is 0.
 */
int
ml_feed_busy(
	struct ml_feed *feed)
{
	int busy;

	if (feed == NULL)
		return 0;

	(void)pthread_mutex_lock(&feed->lock);

	busy = feed->first_change != NULL;

	(void)pthread_mutex_unlock(&feed->lock);

	return busy;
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
 * Ends the thread and frees the feed and every news not taken, after every
 * change asked is saved.  After it the ready function is not called.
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

		/* Nothing asked is left behind: the changes are saved before the end. */
		if (asked.closing) {
			feed_changes(feed);
			break;
		}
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

	/* What the user did comes first: no table is read before it is saved. */
	feed_changes(feed);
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

	/* The drafts that name their message are taken further before the tables are read. */
	if (feed->look_moves || (due && feed->moving))
		feed_moves(feed);

	/* Their tables, the body wanted, and the folder in front. */
	feed_tables(feed, now, due);
	if (due && feed->body_given != MB_BODY_THERE)
		feed->body_check = 1;
	feed_body(feed);
	feed_send_body(feed, now);
	feed_front(feed, now);
	feed_answers(feed, now);
	feed_asks_expire(feed, now);
	feed_move_expire(feed, now);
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
	size_t at;
	int timeout;

	/* The soonest due time: the recheck, the folder in front, the resident's absence, a request again, an answer awaited. */
	next = feed->recheck_at;
	if (feed->front && feed->front_stream[0] != '\0' && feed->front_at < next)
		next = feed->front_at;
	if (!feed->status.running && !feed->absent_told && feed->absent_since + ML_FEED_ABSENT_MS < next)
		next = feed->absent_since + ML_FEED_ABSENT_MS;
	if (feed->body_send && feed->watch != NULL && feed->body_send_at < next)
		next = feed->body_send_at;
	for (at = 0U; at < feed->ask_count; at++) {
		if (feed->asks[at].deadline < next)
			next = feed->asks[at].deadline;
	}
	if (feed->move.request != 0U && feed->move.deadline < next)
		next = feed->move.deadline;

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

/*
 * Puts a change at the end of the queue and takes away the forms of its
 * account not yet given to the window, which were made before it.
 */
static void
feed_queue_change(
	struct ml_feed *feed,
	struct feed_change *change)
{
	struct feed_node *dropped;
	struct feed_node *node;
	struct feed_node **link;
	struct feed_node *last;
	int differs;

	dropped = NULL;

	/* At the end of the changes, and the older forms of its account out of the news. */
	(void)pthread_mutex_lock(&feed->lock);

	if (feed->first_change == NULL)
		feed->first_change = change;
	else
		feed->last_change->next = change;
	feed->last_change = change;

	last = NULL;
	link = &feed->first;
	while (*link != NULL) {
		node = *link;
		differs = 1;
		if (node->news.kind == ML_FEED_SHOWN)
			differs = strcmp(node->news.shown->id, change->id);
		if (differs != 0) {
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

	/* Freed after the lock. */
	while (dropped != NULL) {
		node = dropped;
		dropped = node->next;
		feed_release(&node->news);
		free(node);
	}

	feed_wake(feed);
}

/*
 * Saves every change that waits, in the order asked, then tells the resident
 * once for each account to take them in.  A change stays in the queue until
 * it is saved, so that no form of its account made before it is given.
 */
static void
feed_changes(
	struct ml_feed *feed)
{
	char told[ML_ONLINE_MAX][33];
	struct feed_change *change;
	size_t told_count;
	size_t at;
	char *json;
	int differs;
	int saved;
	int error;

	told_count = 0U;
	for (;;) {
		/* The oldest that waits. */
		(void)pthread_mutex_lock(&feed->lock);

		change = feed->first_change;
		if (change != NULL)
			change->busy = 1;

		(void)pthread_mutex_unlock(&feed->lock);

		if (change == NULL)
			break;

		/* Saved, the refused ones discarded, or a draft stored or read. */
		saved = 0;
		if (change->change == FEED_DROP_REFUSED) {
			feed_discard(feed, change->id);
		} else if (change->change == FEED_KEEP) {
			feed_keep(feed, change->kept);
			change->kept = NULL;
		} else if (change->change == FEED_DRAFT_OPEN) {
			feed_draft_read(feed, change->id, change->key);
		} else if (change->change == FEED_SEND) {
			error = feed_send(feed, change->letter);
			change->letter = NULL;
			if (error == 0)
				saved = 1;
		} else if (change->change == FEED_SEND_ASK) {
			feed_send_ask(feed, change);
		} else {
			error = feed_save(feed, change);
			if (error == 0)
				saved = 1;
			else
				feed_failed(feed, change->key, error);
		}

		/* The resident is told of each account once. */
		for (at = 0U; at < told_count; at++) {
			differs = strcmp(told[at], change->id);
			if (differs == 0)
				break;
		}
		if (saved && at == told_count && told_count < ML_ONLINE_MAX) {
			memcpy(told[told_count], change->id, sizeof(told[told_count]));
			told_count++;
		}

		/* Its account is read from the start: what the window holds may differ from the disk. */
		feed_read_again(feed, change->id);

		/* Out of the queue. */
		(void)pthread_mutex_lock(&feed->lock);

		feed->first_change = change->next;
		if (feed->first_change == NULL)
			feed->last_change = NULL;

		(void)pthread_mutex_unlock(&feed->lock);

		free(change);
	}

	/* A resident that is away takes them in when it next runs. */
	for (at = 0U; at < told_count && feed->watch != NULL; at++) {
		error = feed_json_pair("account", told[at], NULL, NULL, &json);
		if (error != 0)
			continue;
		(void)ol_watch_send(feed->watch, 0U, OL_OP_TAKE, json, NULL);
		free(json);
	}
}

/* Writes one change into its account's incoming/. */
static int
feed_save(
	struct ml_feed *feed,
	const struct feed_change *change)
{
	struct ol_change made;
	char directory[PATH_MAX];
	char uuid[37];
	int written;
	int error;

	/* The change of the queue. */
	switch (change->change) {
	case ML_CHANGE_SEEN:
		error = mb_change_read(change->key, 1, &made);
		break;
	case ML_CHANGE_MOVE:
		error = mb_change_move(change->key, change->from, change->to, &made);
		break;
	case ML_CHANGE_REMOVE:
		error = mb_change_remove(change->key, &made);
		break;
	default:
		error = EINVAL;
		break;
	}
	if (error != 0)
		return error;

	/* The account's directory; one removed has none. */
	written = snprintf(directory, sizeof(directory), "%s/%s", feed->directory, change->id);
	if (written < 0 || (size_t)written >= sizeof(directory)) {
		ol_change_clear(&made);
		return ENAMETOOLONG;
	}

	/* On the disk before this returns. */
	uuid[0] = '\0';
	error = ol_incoming_put(directory, &made, -1, uuid);
	ol_change_clear(&made);
	if (error != 0)
		return error;

	/* Succeeded: the change waits for the resident. */
	return 0;
}

/*
 * Stores one kept writing as its account's draft, or takes the draft away.
 * The draft of an account being removed goes to the local folder Drafts:
 * forget.json is looked for before and after, so that one written just as the
 * account goes is either asked about by the resident or kept here.  Takes
 * kept.
 */
static void
feed_keep(
	struct ml_feed *feed,
	struct ml_kept *kept)
{
	char directory[PATH_MAX];
	int missing;
	int gone;
	int error;

	error = feed_directory(feed, kept->id, directory, sizeof(directory));
	if (error != 0) {
		feed_kept_news(feed, kept, error, 0);
		return;
	}

	/* Taken away (of an account that went there is nothing to take). */
	if (kept->remove) {
		error = mb_draft_remove(directory, kept->draft.uuid);
		feed_kept_news(feed, kept, error, 0);
		return;
	}

	/* Stored in the account, unless it is going or gone. */
	gone = feed_forgotten(directory);
	if (!gone) {
		error = feed_keep_store(directory, kept);
		gone = feed_forgotten(directory);
		if (error != 0 && error != ENOENT) {
			feed_kept_news(feed, kept, error, 0);
			return;
		}
		if (error == 0 && !gone) {
			feed_kept_news(feed, kept, 0, 0);
			return;
		}
	}

	/* On this computer; without a file's bytes the window gives all of it. */
	missing = 0;
	error = feed_keep_local(directory, kept, &missing);
	if (error == ENOENT)
		error = EIO;
	if (missing && !kept->last)
		error = ENOENT;
	feed_kept_news(feed, kept, error, error == 0);
}

/*
 * Sends one message, losing it at no point and sending it once: the draft is
 * stored, noting the send, then the change put into incoming/, then the draft
 * taken away.  An error after the draft is stored leaves it there.  A change
 * that could not be confirmed may still be in incoming/; it is left, and
 * pressing Send again keeps its uuid, also from the draft opened again, so
 * the resident takes one of them.  Takes letter; 0 when
 * the change was put.
 */
static int
feed_send(
	struct ml_feed *feed,
	struct ml_letter *letter)
{
	char directory[PATH_MAX];
	struct ml_kept *kept;
	unsigned placed;
	int searched;
	int settled;
	int removed;
	int gone;
	int error;

	kept = letter->kept;
	error = feed_directory(feed, kept->id, directory, sizeof(directory));
	if (error != 0) {
		feed_sent_news(feed, letter, error, 0, 1);
		return error;
	}

	/* The draft as it is now, unless the account is going or gone. */
	gone = feed_forgotten(directory);
	if (!gone) {
		error = feed_keep_store(directory, kept);
		gone = feed_forgotten(directory);
		if (error != 0 && error != ENOENT) {
			feed_sent_news(feed, letter, error, 0, 1);
			return error;
		}
		if (error == ENOENT)
			gone = 1;
	}
	if (gone) {
		feed_send_local(feed, directory, letter);
		return ENOENT;
	}

	/* A version that may be there already is looked for first. */
	if (letter->recheck != ML_RECHECK_NONE) {
		settled = 0;
		error = feed_send_again(feed, directory, letter, &settled);
		if (settled)
			return error;
	}

	/* The draft notes the send before it is put, so that it is looked for even if the window stops right after. */
	error = feed_send_note(directory, letter);
	if (error == ENOENT) {
		feed_send_local(feed, directory, letter);
		return error;
	}
	if (error != 0) {
		letter->unsure = 0;
		feed_sent_news(feed, letter, error, 0, 0);
		return error;
	}

	/* The change, with the message, into incoming/. */
	error = feed_send_put(directory, letter);
	if (error == ENOENT) {
		feed_send_local(feed, directory, letter);
		return error;
	}
	if (error != 0) {
		/* The put may have failed after the change was there: then it is sent. */
		letter->unsure = 0;
		placed = FEED_PLACED_NONE;
		searched = feed_send_placed(directory, letter->uuid, &placed);
		if (searched != 0) {
			letter->unsure = 1;
			letter->unsure_mark = letter->mark;
			memcpy(letter->unsure_draft, kept->draft.uuid, sizeof(letter->unsure_draft));
		} else if (placed == FEED_PLACED_WAITS || placed == FEED_PLACED_SENT) {
			/* The draft stays: it is taken away when the change is seen, and is there if the change is lost. */
			ml_log("SEND placed error=%d", error);
			feed_sent_news(feed, letter, 0, 0, 0);
			return 0;
		}
		feed_sent_news(feed, letter, error, 0, 0);
		return error;
	}

	/* The draft goes; one that stays is taken away when it is next opened, as it is on its way. */
	removed = mb_draft_remove(directory, kept->draft.uuid);
	if (removed != 0)
		ml_log("SEND draft stays error=%d", removed);
	feed_sent_news(feed, letter, 0, 0, 0);

	/* Succeeded: the message is on its way. */
	return 0;
}

/* Stores the draft again with the send it is about to be put as; ENOENT: the account is gone. */
static int
feed_send_note(
	const char *directory,
	struct ml_letter *letter)
{
	struct mb_draft *draft;
	int error;

	draft = &letter->kept->draft;
	memcpy(draft->send_uuid, letter->uuid, sizeof(draft->send_uuid));
	draft->send_mark = letter->mark;
	memcpy(draft->send_draft, draft->uuid, sizeof(draft->send_draft));
	error = mb_draft_store(directory, draft);
	return error;
}

/* Keeps a message of an account that goes in the local folder Drafts, and tells the window; it is not sent. */
static void
feed_send_local(
	struct ml_feed *feed,
	const char *directory,
	struct ml_letter *letter)
{
	int missing;
	int error;

	missing = 0;
	error = feed_keep_local(directory, letter->kept, &missing);
	if (error != 0) {
		if (error == ENOENT)
			error = EIO;
		feed_sent_news(feed, letter, error, 0, 1);
		return;
	}
	feed_sent_news(feed, letter, ENOENT, 1, 0);
}

/* Sends what the user asked of a message of the Outbox to the resident, or tells why not. */
static void
feed_send_ask(
	struct ml_feed *feed,
	const struct feed_change *change)
{
	uint64_t seq;
	int error;

	if (change->what == ML_SEND_TO_DRAFT) {
		feed_move_start(feed, change);
		return;
	}

	/* The number the message has now, then the request. */
	seq = 0U;
	error = feed_send_seq(feed, change, &seq);
	if (error == 0)
		error = feed_ask_send(feed, change, seq);
	if (error != 0)
		feed_ask_news(feed, change->id, change->key, change->what, error);
}

/*
 * The number of a message of the Outbox, by its uuid.  One not taken yet is
 * taken first, and waited for a moment.
 */
static int
feed_send_seq(
	struct ml_feed *feed,
	const struct feed_change *change,
	uint64_t *seq)
{
	struct timespec pause;
	char directory[PATH_MAX];
	char *json;
	int written;
	int tries;
	int error;

	/* The account's directory. */
	written = snprintf(directory, sizeof(directory), "%s/%s", feed->directory, change->id);
	if (written < 0 || (size_t)written >= sizeof(directory))
		return ENAMETOOLONG;
	error = feed_send_look(directory, change->key, change->what, seq);
	if (error != 0 || *seq != 0U)
		return error;

	/* Still in incoming/: the resident is asked to take it. */
	if (feed->watch == NULL)
		return ENOTCONN;
	error = feed_json_pair("account", change->id, NULL, NULL, &json);
	if (error != 0)
		return error;
	error = ol_watch_send(feed->watch, 0U, OL_OP_TAKE, json, NULL);
	free(json);
	if (error != 0)
		return ENOTCONN;
	pause.tv_sec = 0;
	pause.tv_nsec = FEED_TAKE_PAUSE_NS;
	for (tries = 0; tries < FEED_TAKE_TRIES && *seq == 0U; tries++) {
		(void)nanosleep(&pause, NULL);
		error = feed_send_look(directory, change->key, change->what, seq);
		if (error != 0)
			return error;
	}
	if (*seq == 0U)
		return ENOTCONN;

	/* Succeeded: it has its number. */
	return 0;
}

/*
 * Looks a message of the Outbox up in the account's table: ENOENT when it is
 * not there, EINVAL when it is no longer one the user could say yes to sending
 * twice (ML_SEND_TWICE is only of one not known to be sent).
 */
static int
feed_send_look(
	const char *directory,
	const char *uuid,
	unsigned what,
	uint64_t *seq)
{
	const struct ol_change *change;
	struct ol_pending pending;
	struct ol_db *db;
	char table[PATH_MAX + 16];
	unsigned damaged;
	size_t at;
	int differs;
	int error;

	/* The table and the changes that wait. */
	(void)snprintf(table, sizeof(table), "%s/data.db", directory);
	damaged = 0U;
	error = ol_db_open(table, 0U, &db, &damaged);
	if (error != 0)
		return error;
	error = ol_pending_read(db, directory, &pending);
	if (error != 0) {
		ol_db_close(db);
		return error;
	}

	/* The one of the uuid. */
	error = ENOENT;
	for (at = 0U; at < pending.count; at++) {
		change = &pending.changes[at];
		differs = strcmp(change->uuid, uuid);
		if (differs != 0 || change->op != MB_OP_SEND)
			continue;
		*seq = change->seq;
		error = 0;
		if (what != ML_SEND_TWICE)
			break;
		differs = strcmp(change->error, "unknown");
		if (change->state != OL_CHANGE_BLOCKED || differs != 0)
			error = EINVAL;
		break;
	}
	ol_pending_clear(&pending);
	ol_db_close(db);

	/* Succeeded or not: as found. */
	return error;
}

/* Sends the request and keeps it until the resident answers. */
static int
feed_ask_send(
	struct ml_feed *feed,
	const struct feed_change *change,
	uint64_t seq)
{
	struct feed_ask *ask;
	struct mj_value *root;
	uint32_t request;
	unsigned op;
	size_t length;
	char *json;
	int error;

	if (feed->watch == NULL)
		return ENOTCONN;
	if (feed->ask_count == FEED_ASKS_MAX)
		return EBUSY;

	/* The account, the number, and that it may arrive twice when the user said yes to that. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_text(root, "account", change->id);
	if (error == 0)
		error = ol_json_set_integer(root, "seq", (int64_t)seq);
	if (error == 0 && change->what == ML_SEND_TWICE)
		error = ol_json_set_integer(root, "twice", 1);
	json = NULL;
	if (error == 0)
		error = ol_json_write(root, &json, &length);
	mj_free(root);
	if (error != 0)
		return error;

	op = OL_OP_RETRY;
	if (change->what == ML_SEND_DISCARD)
		op = OL_OP_DISCARD;
	request = 0U;
	error = ol_watch_send(feed->watch, 0U, op, json, &request);
	free(json);
	if (error != 0)
		return ENOTCONN;

	/* Its answer is awaited. */
	ask = &feed->asks[feed->ask_count++];
	ask->request = request;
	ask->what = change->what;
	ask->deadline = feed_clock() + ML_FEED_ASK_MS;
	memcpy(ask->id, change->id, sizeof(ask->id));
	(void)snprintf(ask->uuid, sizeof(ask->uuid), "%.36s", change->key);

	/* Succeeded: the answer comes to feed_answers. */
	return 0;
}

/* Tells the window how a request about a message of the Outbox went, and reads its account again. */
static void
feed_ask_news(
	struct ml_feed *feed,
	const char *id,
	const char *uuid,
	unsigned what,
	int error)
{
	struct ml_feed_news news;

	memset(&news, 0, sizeof(news));
	news.kind = ML_FEED_SEND_DONE;
	news.change = what;
	news.error = error;
	(void)snprintf(news.id, sizeof(news.id), "%s", id);
	(void)snprintf(news.key, sizeof(news.key), "%s", uuid);
	ml_log("SEND asked what=%u error=%d", what, error);
	feed_push(feed, &news);

	/* The form that follows the news shows what the resident did. */
	feed_read_again(feed, id);
	feed_wake(feed);
}

/* Takes an answer of the resident that may be one of a request about a message of the Outbox. */
static void
feed_ask_answered(
	struct ml_feed *feed,
	uint32_t request,
	const char *json)
{
	struct feed_ask ask;
	struct mj_value *value;
	int64_t code;
	size_t length;
	size_t at;
	int error;

	/* Which request it answers. */
	for (at = 0U; at < feed->ask_count; at++) {
		if (feed->asks[at].request == request)
			break;
	}
	if (at == feed->ask_count)
		return;
	ask = feed->asks[at];
	feed->asks[at] = feed->asks[--feed->ask_count];

	/* The resident's error number; an answer that cannot be read is no answer. */
	code = ENOTCONN;
	length = strlen(json);
	error = ol_json_parse(json, length, &value);
	if (error == 0) {
		error = ol_json_integer(value, "error", &code);
		if (error != 0)
			code = ENOTCONN;
		mj_free(value);
	}
	feed_ask_news(feed, ask.id, ask.uuid, ask.what, (int)code);
}

/* Gives up the requests not answered in time, or while the resident is away. */
static void
feed_asks_expire(
	struct ml_feed *feed,
	int64_t now)
{
	struct feed_ask ask;
	size_t at;

	for (at = 0U; at < feed->ask_count;) {
		if (now < feed->asks[at].deadline && feed->status.running) {
			at++;
			continue;
		}
		ask = feed->asks[at];
		feed->asks[at] = feed->asks[--feed->ask_count];
		feed_ask_news(feed, ask.id, ask.uuid, ask.what, ENOTCONN);
	}
}

/*
 * Moves a message of the Outbox into Drafts: its draft is made and stored,
 * naming the message, unless one names it already; the discard of the message
 * follows (feed_moves).  A message that cannot be made a draft is told.
 */
static void
feed_move_start(
	struct ml_feed *feed,
	const struct feed_change *change)
{
	char directory[PATH_MAX];
	char draft[37];
	int gone;
	int error;

	feed_move_asked(feed, change->key);
	draft[0] = '\0';
	error = feed_directory(feed, change->id, directory, sizeof(directory));
	if (error == 0) {
		gone = feed_forgotten(directory);
		if (gone)
			error = ENOENT;
	}
	if (error == 0)
		error = feed_move_make(directory, change->key, draft);
	if (error != 0) {
		ml_log("MOVE draft error=%d", error);
		feed_move_news(feed, change->id, draft, change->key, error);
		return;
	}
	feed->look_moves = 1;
}

/* Remembers that the window asked to move a message, to tell it how that ends. */
static void
feed_move_asked(
	struct ml_feed *feed,
	const char *from)
{
	size_t at;
	int differs;

	for (at = 0U; at < feed->asked_move_count; at++) {
		differs = strcmp(feed->asked_moves[at], from);
		if (differs == 0)
			return;
	}

	/* The oldest goes when there is no room; its end is then told as one asked before. */
	if (feed->asked_move_count == FEED_ASKS_MAX) {
		memmove(feed->asked_moves[0], feed->asked_moves[1], (FEED_ASKS_MAX - 1U) * sizeof(feed->asked_moves[0]));
		feed->asked_move_count--;
	}
	(void)snprintf(feed->asked_moves[feed->asked_move_count], sizeof(feed->asked_moves[0]), "%.36s", from);
	feed->asked_move_count++;
}

/*
 * Stores the draft of a message to send, unless one names it already: asked
 * again before the first is done, one draft is made.  EALREADY: it had been
 * sent; ENOENT: it is not there.
 */
static int
feed_move_make(
	const char *directory,
	const char *from,
	char draft[37])
{
	const struct ol_change *change;
	struct ol_pending pending;
	struct ol_db *db;
	char table[PATH_MAX + 16];
	unsigned damaged;
	unsigned placed;
	size_t at;
	int differs;
	int error;

	error = feed_move_drafted(directory, from, draft);
	if (error != 0 || draft[0] != '\0')
		return error;

	/* The message as it waits now. */
	(void)snprintf(table, sizeof(table), "%s/data.db", directory);
	damaged = 0U;
	error = ol_db_open(table, 0U, &db, &damaged);
	if (error != 0)
		return error;
	error = ol_pending_read(db, directory, &pending);
	if (error != 0) {
		ol_db_close(db);
		return error;
	}
	change = NULL;
	for (at = 0U; at < pending.count && change == NULL; at++) {
		differs = strcmp(pending.changes[at].uuid, from);
		if (differs == 0 && pending.changes[at].op == MB_OP_SEND)
			change = &pending.changes[at];
	}
	error = ENOENT;
	if (change != NULL)
		error = feed_move_write(db, directory, change, draft);
	ol_pending_clear(&pending);
	ol_db_close(db);

	/* One no longer waiting may have been sent. */
	if (change == NULL) {
		placed = FEED_PLACED_NONE;
		error = feed_send_placed(directory, from, &placed);
		if (error == 0)
			error = ENOENT;
		if (placed == FEED_PLACED_SENT)
			error = EALREADY;
	}

	return error;
}

/* Gives the draft that names a message, "" when none does. */
static int
feed_move_drafted(
	const char *directory,
	const char *from,
	char draft[37])
{
	struct mb_draft *drafts;
	size_t count;
	size_t damaged;
	size_t at;
	int differs;
	int error;

	draft[0] = '\0';
	error = mb_drafts_read(directory, &drafts, &count, &damaged);
	if (error != 0)
		return error;
	for (at = 0U; at < count && draft[0] == '\0'; at++) {
		differs = strcmp(drafts[at].from_change, from);
		if (differs == 0)
			memcpy(draft, drafts[at].uuid, 37U);
	}
	mb_drafts_free(drafts, count);

	/* Succeeded: the drafts were looked through. */
	return 0;
}

/*
 * Makes and stores the draft of a message that waits: what was written, the
 * message it answers, and that it may have arrived when it may.  It takes a
 * name of its own, never that of the draft it was sent from.
 */
static int
feed_move_write(
	struct ol_db *db,
	const char *directory,
	const struct ol_change *change,
	char draft[37])
{
	const struct mj_value *reply;
	struct ml_kept *kept;
	char *raw;
	size_t length;
	int unsure;
	int sent;
	int error;

	unsure = 0;
	sent = 0;
	error = feed_move_stage(db, change->uuid, &unsure, &sent);
	if (error != 0)
		return error;
	if (sent)
		return EALREADY;

	/* The message's file, read back as a draft. */
	raw = NULL;
	length = 0U;
	error = mr_send_raw(directory, change->uuid, change->payload, &raw, &length);
	if (error != 0)
		return error;
	kept = calloc(1U, sizeof(*kept));
	if (kept == NULL) {
		free(raw);
		return ENOMEM;
	}
	error = ml_draft_from_raw(raw, length, &kept->draft, &kept->files);
	free(raw);
	if (error != 0) {
		ml_kept_free(kept);
		return error;
	}

	/* What the change knows of it. */
	(void)snprintf(kept->draft.from_change, sizeof(kept->draft.from_change), "%.36s", change->uuid);
	kept->draft.unsure = unsure || change->unsure;
	reply = NULL;
	if (change->patch != NULL)
		reply = mj_get(change->patch, "reply");
	if (reply != NULL && reply->text != NULL && reply->text[0] != '\0') {
		kept->draft.reply_key = strdup(reply->text);
		if (kept->draft.reply_key == NULL)
			error = ENOMEM;
	}
	if (error == 0 && kept->draft.uuid[0] == '\0')
		error = mb_uuid_new(kept->draft.uuid);

	/* On the disk before the message is discarded. */
	if (error == 0)
		error = feed_keep_store(directory, kept);
	if (error == 0)
		memcpy(draft, kept->draft.uuid, 37U);
	ml_kept_free(kept);
	return error;
}

/* What the record of a send's stage says of it: whether it may have arrived, or was taken. */
static int
feed_move_stage(
	struct ol_db *db,
	const char *uuid,
	int *unsure,
	int *sent)
{
	struct mail_stage stage;
	int error;

	memset(&stage, 0, sizeof(stage));
	error = mail_stage_read(db, uuid, &stage);
	if (error == ENOENT)
		return 0;

	/* A record there that cannot be read may tell of a last request made. */
	if (error == EINVAL || error == ENOTSUP) {
		*unsure = 1;
		return 0;
	}
	if (error != 0)
		return error;
	if (stage.maybe != 0 || stage.stage == MAIL_STAGE_SEND)
		*unsure = 1;
	*sent = stage.stage == MAIL_STAGE_SENT;
	mail_stage_clear(&stage);

	/* Succeeded: the record is told. */
	return 0;
}

/* Takes further every draft of the accounts that names a message of the Outbox. */
static void
feed_moves(
	struct ml_feed *feed)
{
	struct mb_draft *drafts;
	char directory[PATH_MAX];
	size_t count;
	size_t damaged;
	size_t account;
	size_t at;
	int differs;
	int gone;
	int error;

	feed->look_moves = 0;
	feed->moving = 0;
	for (account = 0U; account < feed->account_count; account++) {
		/* The drafts of an account that goes go with it, or are kept by the resident. */
		error = feed_directory(feed, feed->accounts[account].card.id, directory, sizeof(directory));
		if (error != 0)
			continue;
		gone = feed_forgotten(directory);
		if (gone)
			continue;
		error = mb_drafts_read(directory, &drafts, &count, &damaged);
		if (error != 0) {
			feed->moving = 1;
			continue;
		}

		/* Each that names its message; the one whose discard is awaited waits. */
		for (at = 0U; at < count; at++) {
			if (drafts[at].from_change[0] == '\0')
				continue;
			feed->moving = 1;
			differs = strcmp(drafts[at].uuid, feed->move.draft);
			if (feed->move.request != 0U && differs == 0)
				continue;
			feed_move_step(feed, feed->accounts[account].card.id, directory, &drafts[at]);
		}
		mb_drafts_free(drafts, count);
	}
}

/*
 * One draft that names its message: the message still waiting is discarded
 * (once the draft says whether it may have arrived); one that is gone settles
 * the draft as what the resident recorded of it says.  What cannot be told is
 * left as it is.
 */
static void
feed_move_step(
	struct ml_feed *feed,
	const char *id,
	const char *directory,
	const struct mb_draft *draft)
{
	struct feed_place place;
	unsigned placed;
	int unsure;
	int error;

	error = feed_move_place(directory, draft->from_change, &place);
	if (error != 0)
		return;
	if (place.found && place.sent) {
		feed_move_drop(feed, id, directory, draft->uuid, draft->from_change, EALREADY);
		return;
	}
	if (place.found && place.seq == 0U) {
		feed_move_take(feed, id);
		return;
	}
	if (place.found) {
		/* That it may have arrived is on the disk before the discard takes the record of it away. */
		if (place.unsure && !draft->unsure) {
			error = feed_move_mark(directory, draft->uuid, draft->from_change, 1, 0);
			if (error != 0)
				return;
			feed_read_again(feed, id);
		}
		feed_move_discard(feed, id, draft, place.seq);
		return;
	}

	/* It waits no more: what was recorded of it. */
	placed = FEED_PLACED_NONE;
	error = feed_send_placed(directory, draft->from_change, &placed);
	if (error != 0 || placed == FEED_PLACED_WAITS)
		return;
	if (placed == FEED_PLACED_SENT) {
		feed_move_drop(feed, id, directory, draft->uuid, draft->from_change, EALREADY);
		return;
	}
	unsure = placed == FEED_PLACED_NONE;
	error = feed_move_mark(directory, draft->uuid, draft->from_change, unsure, 1);
	if (error != 0)
		return;
	feed_move_news(feed, id, draft->uuid, draft->from_change, 0);
}

/* Where the message of a uuid stands among those that wait; an error when it cannot be told. */
static int
feed_move_place(
	const char *directory,
	const char *from,
	struct feed_place *place)
{
	struct ol_pending pending;
	struct ol_db *db;
	char table[PATH_MAX + 16];
	unsigned damaged;
	size_t at;
	int differs;
	int error;

	/* An account without a table yet has taken nothing: looked at as one gone. */
	memset(place, 0, sizeof(*place));
	(void)snprintf(table, sizeof(table), "%s/data.db", directory);
	damaged = 0U;
	error = ol_db_open(table, 0U, &db, &damaged);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	error = ol_pending_read(db, directory, &pending);
	if (error != 0) {
		ol_db_close(db);
		return error;
	}

	/* The one of the uuid, and its stage. */
	for (at = 0U; at < pending.count && !place->found; at++) {
		differs = strcmp(pending.changes[at].uuid, from);
		if (differs != 0 || pending.changes[at].op != MB_OP_SEND)
			continue;
		place->found = 1;
		place->seq = pending.changes[at].seq;
		place->unsure = pending.changes[at].unsure;
		error = feed_move_stage(db, from, &place->unsure, &place->sent);
	}
	ol_pending_clear(&pending);
	ol_db_close(db);
	return error;
}

/* Asks the resident to take in what waits in incoming/. */
static void
feed_move_take(
	struct ml_feed *feed,
	const char *id)
{
	char *json;
	int error;

	if (feed->watch == NULL)
		return;
	error = feed_json_pair("account", id, NULL, NULL, &json);
	if (error != 0)
		return;
	(void)ol_watch_send(feed->watch, 0U, OL_OP_TAKE, json, NULL);
	free(json);
}

/* Asks a running resident to discard the message, one at a time; the answer comes to feed_answers. */
static void
feed_move_discard(
	struct ml_feed *feed,
	const char *id,
	const struct mb_draft *draft,
	uint64_t seq)
{
	struct mj_value *root;
	uint32_t request;
	size_t length;
	char *json;
	int error;

	if (feed->watch == NULL || !feed->status.running || feed->move.request != 0U)
		return;
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return;
	error = ol_json_set_text(root, "account", id);
	if (error == 0)
		error = ol_json_set_integer(root, "seq", (int64_t)seq);
	json = NULL;
	if (error == 0)
		error = ol_json_write(root, &json, &length);
	mj_free(root);
	if (error != 0)
		return;
	request = 0U;
	error = ol_watch_send(feed->watch, 0U, OL_OP_DISCARD, json, &request);
	free(json);
	if (error != 0)
		return;

	feed->move.request = request;
	feed->move.deadline = feed_clock() + ML_FEED_ASK_MS;
	(void)snprintf(feed->move.id, sizeof(feed->move.id), "%s", id);
	memcpy(feed->move.draft, draft->uuid, sizeof(feed->move.draft));
	memcpy(feed->move.from, draft->from_change, sizeof(feed->move.from));
}

/*
 * The answer to a move's discard: done, the draft stops naming the message;
 * the message being sent, its draft goes.  Another answer leaves both, and
 * the move is tried again at the next look.
 */
static void
feed_move_answered(
	struct ml_feed *feed,
	uint32_t request,
	const char *json)
{
	struct mj_value *value;
	char directory[PATH_MAX];
	int64_t code;
	size_t length;
	int gone;
	int error;

	if (feed->move.request == 0U || request != feed->move.request)
		return;
	feed->move.request = 0U;

	code = ENOTCONN;
	length = strlen(json);
	error = ol_json_parse(json, length, &value);
	if (error == 0) {
		error = ol_json_integer(value, "error", &code);
		if (error != 0)
			code = ENOTCONN;
		mj_free(value);
	}
	ml_log("MOVE discard error=%d", (int)code);
	error = feed_directory(feed, feed->move.id, directory, sizeof(directory));
	if (error != 0)
		return;
	gone = feed_forgotten(directory);
	if (gone || (code != 0 && code != EBUSY))
		return;

	/* The other drafts waiting are looked at now. */
	feed->look_moves = 1;
	if (code == EBUSY) {
		feed_move_drop(feed, feed->move.id, directory, feed->move.draft, feed->move.from, EBUSY);
		return;
	}
	error = feed_move_mark(directory, feed->move.draft, feed->move.from, 0, 1);
	if (error == 0)
		feed_move_news(feed, feed->move.id, feed->move.draft, feed->move.from, 0);
}

/*
 * Reads a draft that names a message again and stores it with unsure raised
 * and, with release, naming it no more.  A draft that no longer names it is
 * left as it is.
 */
static int
feed_move_mark(
	const char *directory,
	const char *uuid,
	const char *from,
	int unsure,
	int release)
{
	struct mb_draft draft;
	int differs;
	int error;

	mb_draft_init(&draft);
	error = mb_draft_read(directory, uuid, &draft);
	if (error != 0)
		return error;
	differs = strcmp(draft.from_change, from);
	if (differs == 0) {
		if (unsure)
			draft.unsure = 1;
		if (release)
			draft.from_change[0] = '\0';
		error = mb_draft_store(directory, &draft);
	}
	mb_draft_clear(&draft);
	return error;
}

/* Takes away a draft whose message was sent or is being sent, and tells so. */
static void
feed_move_drop(
	struct ml_feed *feed,
	const char *id,
	const char *directory,
	const char *uuid,
	const char *from,
	int error)
{
	char draft[37];
	char sender[37];
	int removed;

	/* The names are the caller's draft's, which goes. */
	(void)snprintf(draft, sizeof(draft), "%.36s", uuid);
	(void)snprintf(sender, sizeof(sender), "%.36s", from);
	removed = mb_draft_remove(directory, draft);
	if (removed != 0 && removed != ENOENT) {
		ml_log("MOVE draft stays error=%d", removed);
		return;
	}
	feed_move_news(feed, id, draft, sender, error);
}

/* Tells the window how a move ended, and reads the account again. */
static void
feed_move_news(
	struct ml_feed *feed,
	const char *id,
	const char *draft,
	const char *from,
	int error)
{
	struct ml_feed_news news;
	size_t at;
	int differs;

	memset(&news, 0, sizeof(news));
	news.kind = ML_FEED_MOVED;
	news.error = error;
	(void)snprintf(news.id, sizeof(news.id), "%s", id);
	(void)snprintf(news.key, sizeof(news.key), "%s", draft);
	(void)snprintf(news.uuid, sizeof(news.uuid), "%.36s", from);

	/* Asked by this window: told once as such. */
	for (at = 0U; at < feed->asked_move_count; at++) {
		differs = strcmp(feed->asked_moves[at], news.uuid);
		if (differs != 0)
			continue;
		news.change = ML_SEND_TO_DRAFT;
		feed->asked_move_count--;
		memmove(feed->asked_moves[at], feed->asked_moves[at + 1U], (feed->asked_move_count - at) * sizeof(feed->asked_moves[0]));
		break;
	}
	ml_log("MOVE done error=%d", error);
	feed_push(feed, &news);

	/* The form that follows the news shows the draft as it is. */
	feed_read_again(feed, id);
	feed_wake(feed);
}

/* Gives up a discard not answered in time, or while the resident is away; both stay. */
static void
feed_move_expire(
	struct ml_feed *feed,
	int64_t now)
{
	if (feed->move.request == 0U)
		return;
	if (now < feed->move.deadline && feed->status.running)
		return;
	feed->move.request = 0U;
}

/*
 * Looks for the version put before, before a second put.  *settled is 1 when
 * the news is given and nothing is to be put.  Else the letter is put, with
 * a new uuid when it was changed or when the old one is not taken again.
 */
static int
feed_send_again(
	struct ml_feed *feed,
	const char *directory,
	struct ml_letter *letter,
	int *settled)
{
	unsigned placed;
	int error;

	/* Without knowing, nothing is put: the writing stays unsure. */
	*settled = 1;
	placed = FEED_PLACED_NONE;
	error = feed_send_placed(directory, letter->uuid, &placed);
	if (error != 0) {
		ml_log("SEND search error=%d", error);
		feed_sent_news(feed, letter, error, 0, 0);
		return error;
	}

	/* The same message is there: it is sent.  A changed one must not follow it unseen. */
	if (placed == FEED_PLACED_WAITS || placed == FEED_PLACED_SENT) {
		if (letter->recheck == ML_RECHECK_SAME) {
			ml_log("SEND placed before");
			letter->unsure = 0;
			feed_sent_news(feed, letter, 0, 0, 0);
			return 0;
		}
		letter->earlier = ML_EARLIER_WAITS;
		if (placed == FEED_PLACED_SENT) {
			/* That one is settled: once the user is told, the changed one is a message of its own. */
			letter->earlier = ML_EARLIER_SENT;
			letter->unsure = 0;
		}
		feed_sent_news(feed, letter, EALREADY, 0, 0);
		return EALREADY;
	}

	/* Not there: a changed message is a new one, and so is one whose uuid the queue forgot. */
	letter->unsure = 0;
	if (letter->recheck == ML_RECHECK_CHANGED || placed == FEED_PLACED_GONE) {
		error = mb_uuid_new(letter->uuid);
		if (error != 0) {
			feed_sent_news(feed, letter, error, 0, 0);
			return error;
		}
	}

	/* It is to be put. */
	*settled = 0;
	return 0;
}

/*
 * Looks for a message that was to be put: in incoming/, in the account's
 * table, in incoming/ again as the resident may have taken it meanwhile, and
 * at what the resident recorded of it.  An error when it cannot be told,
 * as when its file is there but cannot be read.
 */
static int
feed_send_placed(
	const char *directory,
	const char *uuid,
	unsigned *placed)
{
	struct feed_search search;
	unsigned record;
	int named;
	int error;

	*placed = FEED_PLACED_NONE;
	search.uuid = uuid;
	search.found = 0;

	/* Not taken yet, then taken, then moved between the two. */
	error = ol_incoming_each(directory, feed_search_each, &search);
	if (error != 0)
		return error;
	record = OL_RECORD_NONE;
	if (!search.found) {
		error = feed_search_table(directory, uuid, &search.found, &record);
		if (error != 0)
			return error;
	}
	if (!search.found) {
		error = ol_incoming_each(directory, feed_search_each, &search);
		if (error != 0)
			return error;
	}
	if (search.found) {
		*placed = FEED_PLACED_WAITS;
		return 0;
	}

	/* A change whose file is there but cannot be read tells nothing. */
	named = 0;
	error = feed_search_named(directory, uuid, &named);
	if (error != 0)
		return error;
	if (named)
		return EIO;

	/* What the resident recorded of one that ended. */
	if (record == OL_RECORD_DONE || record == OL_RECORD_JOINED)
		*placed = FEED_PLACED_SENT;
	if (record == OL_RECORD_QUEUED)
		*placed = FEED_PLACED_WAITS;
	if (record == OL_RECORD_DISCARDED)
		*placed = FEED_PLACED_GONE;

	/* Succeeded: it is told. */
	return 0;
}

/* Marks a search as found when a change has its uuid. */
static int
feed_search_each(
	void *context,
	const struct ol_change *change)
{
	struct feed_search *search;
	int differs;

	search = context;
	differs = strcmp(change->uuid, search->uuid);
	if (differs == 0)
		search->found = 1;

	/* The others are walked too: the first ends nothing. */
	return 0;
}

/* Looks for a message among those the resident took, and reads what it recorded of it. */
static int
feed_search_table(
	const char *directory,
	const char *uuid,
	int *found,
	unsigned *record)
{
	struct ol_pending pending;
	struct ol_db *db;
	char table[PATH_MAX + 16];
	unsigned damaged;
	size_t at;
	int differs;
	int error;

	/* An account without a table yet has taken nothing. */
	(void)snprintf(table, sizeof(table), "%s/data.db", directory);
	damaged = 0U;
	error = ol_db_open(table, 0U, &db, &damaged);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* What waits, then what ended. */
	error = ol_pending_read(db, directory, &pending);
	if (error != 0) {
		ol_db_close(db);
		return error;
	}
	for (at = 0U; at < pending.count; at++) {
		differs = strcmp(pending.changes[at].uuid, uuid);
		if (differs == 0)
			*found = 1;
	}
	ol_pending_clear(&pending);
	error = ol_queue_record(db, uuid, record);
	ol_db_close(db);
	if (error != 0)
		return error;

	/* Succeeded: the table told. */
	return 0;
}

/* Tells whether incoming/ holds a change named after a uuid, read or not. */
static int
feed_search_named(
	const char *directory,
	const char *uuid,
	int *named)
{
	char incoming[PATH_MAX + 16];
	char end[48];
	struct dirent *entry;
	DIR *opened;
	size_t length;
	size_t tail;
	int differs;
	int error;

	/* No incoming/ holds none. */
	*named = 0;
	(void)snprintf(incoming, sizeof(incoming), "%s/incoming", directory);
	opened = opendir(incoming);
	if (opened == NULL) {
		error = errno;
		if (error == ENOENT)
			return 0;
		return error;
	}

	(void)snprintf(end, sizeof(end), "-%s.json", uuid);
	tail = strlen(end);
	for (;;) {
		entry = readdir(opened);
		if (entry == NULL)
			break;
		length = strlen(entry->d_name);
		if (length <= tail)
			continue;
		differs = strcmp(entry->d_name + length - tail, end);
		if (differs == 0)
			*named = 1;
	}
	(void)closedir(opened);

	/* Succeeded: it is told. */
	return 0;
}

/* Puts the message and its change into the account's incoming/, the message through a file with no name. */
static int
feed_send_put(
	const char *directory,
	const struct ml_letter *letter)
{
	const struct mb_draft *draft;
	struct mb_letter named;
	struct ol_change change;
	char uuid[37];
	int descriptor;
	int error;

	error = feed_temporary(directory, letter->raw, letter->length, &descriptor);
	if (error != 0)
		return error;

	/* The change: the receivers, the subject, the message it answers and the draft it was written in. */
	draft = &letter->kept->draft;
	memset(&named, 0, sizeof(named));
	named.message_id = letter->message_id;
	named.from = letter->from;
	named.to = (const char *const *)letter->to;
	named.to_count = letter->to_count;
	named.subject = "";
	if (draft->subject != NULL)
		named.subject = draft->subject;
	if (draft->reply_id != NULL && draft->reply_id[0] != '\0')
		named.reply_key = draft->reply_key;
	named.draft = draft->uuid;
	error = mb_change_send(&named, &change);
	if (error != 0) {
		(void)close(descriptor);
		return error;
	}
	memcpy(change.uuid, letter->uuid, sizeof(change.uuid));
	change.payload_size = letter->length;

	/* On the disk before this returns. */
	uuid[0] = '\0';
	error = ol_incoming_put(directory, &change, descriptor, uuid);
	ol_change_clear(&change);
	(void)close(descriptor);

	/* Succeeded when 0: the message waits for the resident. */
	return error;
}

/*
 * Writes bytes into a temporary file of the account's drafts/ whose name goes
 * at once (one left by a stop is swept with the drafts' own), and gives it
 * open at its start.
 */
static int
feed_temporary(
	const char *directory,
	const char *bytes,
	size_t length,
	int *descriptor)
{
	unsigned char random_bytes[8];
	char path[PATH_MAX + 32];
	size_t done;
	ssize_t got;
	ssize_t wrote;
	off_t back;
	int made;
	int removed;
	int written;
	int error;

	/* A name as the drafts' own temporary files have. */
	*descriptor = -1;
	got = getrandom(random_bytes, sizeof(random_bytes), 0U);
	if (got != (ssize_t)sizeof(random_bytes))
		return EIO;
	written = snprintf(path, sizeof(path), "%s/drafts/.tmp-%02x%02x%02x%02x%02x%02x%02x%02x", directory,
	    random_bytes[0], random_bytes[1], random_bytes[2], random_bytes[3],
	    random_bytes[4], random_bytes[5], random_bytes[6], random_bytes[7]);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	made = open(path, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (made < 0)
		return errno;
	removed = unlink(path);
	if (removed != 0) {
		error = errno;
		(void)close(made);
		return error;
	}

	/* The message, then back to its start. */
	for (done = 0U; done < length; done += (size_t)wrote) {
		wrote = write(made, bytes + done, length - done);
		if (wrote < 0 && errno == EINTR) {
			wrote = 0;
			continue;
		}
		if (wrote <= 0) {
			error = errno;
			(void)close(made);
			return error;
		}
	}
	back = lseek(made, 0, SEEK_SET);
	if (back != 0) {
		error = errno;
		(void)close(made);
		return error;
	}

	/* Succeeded: the file is the caller's. */
	*descriptor = made;
	return 0;
}

/* Tells the window how sending went (give: the draft goes back with the news, as it is stored nowhere); frees letter. */
static void
feed_sent_news(
	struct ml_feed *feed,
	struct ml_letter *letter,
	int error,
	int local,
	int give)
{
	struct ml_feed_news news;
	struct ml_kept *kept;

	kept = letter->kept;
	memset(&news, 0, sizeof(news));
	news.kind = ML_FEED_SENT;
	news.error = error;
	news.local = local;
	news.serial = kept->serial;
	news.unsure = letter->unsure;
	news.mark = letter->unsure_mark;
	news.earlier = letter->earlier;
	memcpy(news.unsure_draft, letter->unsure_draft, sizeof(news.unsure_draft));
	(void)snprintf(news.uuid, sizeof(news.uuid), "%s", letter->uuid);
	(void)snprintf(news.id, sizeof(news.id), "%s", kept->id);
	(void)snprintf(news.key, sizeof(news.key), "%s", kept->draft.uuid);
	if (give) {
		news.kept = kept;
		letter->kept = NULL;
	}
	ml_letter_free(letter);
	ml_log("SEND done error=%d local=%d", error, local);
	feed_push(feed, &news);
}

/* Gives a newer writing the bytes the older one of the same draft still has. */
static void
feed_merge(
	struct ml_kept *newer,
	struct ml_kept *older)
{
	size_t index;
	size_t other;

	for (index = 0U; index < newer->draft.file_count; index++) {
		if (newer->files[index].bytes != NULL)
			continue;
		for (other = 0U; other < older->draft.file_count; other++) {
			if (older->draft.files[other].number != newer->draft.files[index].number)
				continue;
			newer->files[index].bytes = older->files[other].bytes;
			older->files[other].bytes = NULL;
		}
	}
}

/* Puts the files whose bytes came, then the draft naming them. */
static int
feed_keep_store(
	const char *directory,
	struct ml_kept *kept)
{
	const struct ml_kept_file *file;
	size_t index;
	int error;

	for (index = 0U; index < kept->draft.file_count; index++) {
		file = &kept->files[index];
		if (file->bytes == NULL)
			continue;
		error = mb_draft_put_file(directory, kept->draft.uuid, file->number, file->bytes, file->length);
		if (error != 0)
			return error;
	}

	error = mb_draft_store(directory, &kept->draft);
	return error;
}

/*
 * Writes the kept writing as a message into the local folder Drafts, with
 * every file: its bytes, or those of the account's drafts/ while they are
 * there.  *missing is 1 when a file's bytes are nowhere.
 */
static int
feed_keep_local(
	const char *directory,
	struct ml_kept *kept,
	int *missing)
{
	const struct mb_draft *draft;
	const char *texts[5];
	struct ml_attachment *attachments;
	unsigned char **read_bytes;
	char *raw;
	size_t length;
	size_t size;
	size_t index;
	int error;

	draft = &kept->draft;
	attachments = calloc(draft->file_count + 1U, sizeof(*attachments));
	read_bytes = calloc(draft->file_count + 1U, sizeof(*read_bytes));
	if (attachments == NULL || read_bytes == NULL) {
		free(attachments);
		free(read_bytes);
		return ENOMEM;
	}

	/* Each file with its bytes. */
	error = 0;
	for (index = 0U; index < draft->file_count && error == 0; index++) {
		(void)snprintf(attachments[index].name, sizeof(attachments[index].name), "%s", draft->files[index].name);
		(void)snprintf(attachments[index].type, sizeof(attachments[index].type), "%s", draft->files[index].type);
		attachments[index].data = kept->files[index].bytes;
		attachments[index].length = kept->files[index].length;
		if (attachments[index].data != NULL)
			continue;
		error = mb_draft_file_bytes(directory, draft, index, &read_bytes[index], &size);
		if (error == ENOENT || error == EIO)
			*missing = 1;
		attachments[index].data = read_bytes[index];
		attachments[index].length = size;
	}

	/* The message, then the folder. */
	raw = NULL;
	length = 0U;
	texts[0] = "";
	if (draft->to != NULL)
		texts[0] = draft->to;
	texts[1] = "";
	if (draft->cc != NULL)
		texts[1] = draft->cc;
	texts[2] = "";
	if (draft->subject != NULL)
		texts[2] = draft->subject;
	texts[3] = "";
	if (draft->body != NULL)
		texts[3] = draft->body;
	texts[4] = "";
	if (draft->reply_id != NULL)
		texts[4] = draft->reply_id;
	if (error == 0)
		error = ml_compose_draft(texts[0], texts[1], texts[2], texts[3], texts[4], attachments, draft->file_count, draft->unsure, time(NULL), &raw, &length);
	if (error == 0)
		error = feed_local_put(raw, length);
	free(raw);
	for (index = 0U; index < draft->file_count; index++)
		free(read_bytes[index]);
	free(read_bytes);
	free(attachments);
	return error;
}

/* Puts a message into the local folder Drafts, through a file with no name. */
static int
feed_local_put(
	const char *raw,
	size_t length)
{
	char root[MB_LOCAL_PATH_ROOM];
	char path[MB_LOCAL_PATH_ROOM + 32];
	char name[MB_LOCAL_NAME_ROOM];
	size_t done;
	ssize_t wrote;
	off_t back;
	int descriptor;
	int removed;
	int error;

	error = mb_local_root(root, sizeof(root));
	if (error != 0)
		return error;
	error = mb_local_folder("", FEED_LOCAL_DRAFTS);
	if (error != 0 && error != EEXIST)
		return error;

	/* A file of our own, whose name goes at once. */
	(void)snprintf(path, sizeof(path), "%s/.mail-draft-XXXXXX", root);
	descriptor = mkstemp(path);
	if (descriptor < 0)
		return errno;
	removed = unlink(path);
	if (removed != 0) {
		error = errno;
		(void)close(descriptor);
		return error;
	}

	/* The message into it, then from its start into the folder. */
	for (done = 0U; done < length; done += (size_t)wrote) {
		wrote = write(descriptor, raw + done, length - done);
		if (wrote < 0 && errno == EINTR) {
			wrote = 0;
			continue;
		}
		if (wrote <= 0) {
			error = errno;
			(void)close(descriptor);
			return error;
		}
	}
	back = lseek(descriptor, 0, SEEK_SET);
	if (back != 0) {
		error = errno;
		(void)close(descriptor);
		return error;
	}
	error = mb_local_put(FEED_LOCAL_DRAFTS, descriptor, (int64_t)length, (int64_t)time(NULL), MB_LOCAL_DRAFT, name);
	(void)close(descriptor);
	return error;
}

/* Whether the account of a directory is being removed (forget.json), or is gone. */
static int
feed_forgotten(
	const char *directory)
{
	char path[PATH_MAX + 16];
	struct stat status;
	int failed;

	(void)snprintf(path, sizeof(path), "%s/forget.json", directory);
	failed = stat(path, &status);
	if (failed == 0)
		return 1;

	/* Its directory gone: so is the account. */
	failed = stat(directory, &status);
	if (failed != 0 && errno == ENOENT)
		return 1;

	return 0;
}

/*
 * Tells the window how keeping went.  One the window let go of that could not
 * be stored goes back with the news; else kept is freed.
 */
static void
feed_kept_news(
	struct ml_feed *feed,
	struct ml_kept *kept,
	int error,
	int local)
{
	struct ml_feed_news news;

	memset(&news, 0, sizeof(news));
	news.kind = ML_FEED_DRAFT;
	news.error = error;
	news.local = local;
	news.removed = kept->remove;
	news.serial = kept->serial;
	(void)snprintf(news.id, sizeof(news.id), "%s", kept->id);
	(void)snprintf(news.key, sizeof(news.key), "%s", kept->draft.uuid);
	if (error != 0 && kept->last && !kept->remove)
		news.kept = kept;
	else
		ml_kept_free(kept);
	feed_push(feed, &news);
}

/* Reads a draft and its files back for the window. */
static void
feed_draft_read(
	struct ml_feed *feed,
	const char *id,
	const char *uuid)
{
	struct feed_account *account;
	struct ml_feed_news news;
	struct mb_draft *draft;
	char directory[PATH_MAX];
	unsigned state;
	int opened;
	int error;

	memset(&news, 0, sizeof(news));
	news.kind = ML_FEED_DRAFT_OPENED;
	(void)snprintf(news.id, sizeof(news.id), "%s", id);
	(void)snprintf(news.key, sizeof(news.key), "%s", uuid);

	/* The draft with its files. */
	draft = calloc(1U, sizeof(*draft));
	error = ENOMEM;
	if (draft != NULL) {
		mb_draft_init(draft);
		error = feed_directory(feed, id, directory, sizeof(directory));
	}
	if (error == 0)
		error = mb_draft_read(directory, uuid, draft);
	if (error == 0)
		error = feed_draft_files(directory, draft, &news.files);

	/* Marked unsure as the table says, as the list shows it. */
	account = feed_find(feed, id);
	state = MB_DRAFT_MOVING;
	if (error == 0 && account != NULL) {
		opened = feed_open_reader(feed, account, feed_clock());
		if (opened == 0)
			opened = mr_reader_draft_state(account->reader, draft, &state);
		if (opened != 0)
			state = MB_DRAFT_MOVING;
	}

	/*
	 * One that names a message still there, or not told, is not opened; the
	 * name of one gone is taken off what is opened, so that keeping the
	 * writing never names it again.
	 */
	if (error == 0 && draft->from_change[0] != '\0') {
		if (state == MB_DRAFT_MINE)
			draft->from_change[0] = '\0';
		else
			error = EBUSY;
	}

	if (error != 0 && draft != NULL) {
		mb_draft_clear(draft);
		free(draft);
		draft = NULL;
	}
	news.draft = draft;
	news.error = error;
	feed_push(feed, &news);
}

/* Reads the bytes of every file of a draft into attachments. */
static int
feed_draft_files(
	const char *directory,
	const struct mb_draft *draft,
	struct ml_attachment **files)
{
	struct ml_attachment *made;
	size_t index;
	size_t length;
	int error;

	made = calloc(draft->file_count + 1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	for (index = 0U; index < draft->file_count; index++) {
		(void)snprintf(made[index].name, sizeof(made[index].name), "%s", draft->files[index].name);
		(void)snprintf(made[index].type, sizeof(made[index].type), "%s", draft->files[index].type);
		error = mb_draft_file_bytes(directory, draft, index, &made[index].data, &length);
		if (error != 0) {
			while (index > 0U) {
				index--;
				free(made[index].data);
			}
			free(made);
			return error;
		}
		made[index].length = length;
	}

	/* Succeeded: the caller's. */
	*files = made;
	return 0;
}

/* Names an account's directory. */
static int
feed_directory(
	const struct ml_feed *feed,
	const char *id,
	char *directory,
	size_t room)
{
	int written;

	written = snprintf(directory, room, "%s/%s", feed->directory, id);
	if (written < 0 || (size_t)written >= room)
		return ENAMETOOLONG;

	/* Succeeded. */
	return 0;
}

/*
 * Asks the resident to discard each refused change of an account but the
 * sends.  Its answers are not waited for; the table's change tells.
 */
static void
feed_discard(
	struct ml_feed *feed,
	const char *id)
{
	const struct ol_change *change;
	struct ol_pending pending;
	struct mj_value *root;
	struct ol_db *db;
	char directory[PATH_MAX];
	char table[PATH_MAX + 16];
	char *json;
	unsigned damaged;
	size_t length;
	size_t at;
	int written;
	int error;

	if (feed->watch == NULL)
		return;

	/* The account's table and the changes that wait. */
	written = snprintf(directory, sizeof(directory), "%s/%s", feed->directory, id);
	if (written < 0 || (size_t)written >= sizeof(directory))
		return;
	(void)snprintf(table, sizeof(table), "%s/data.db", directory);
	damaged = 0U;
	error = ol_db_open(table, 0U, &db, &damaged);
	if (error != 0)
		return;
	error = ol_pending_read(db, directory, &pending);
	if (error != 0) {
		ol_db_close(db);
		return;
	}

	/* Each refused one, by its number. */
	for (at = 0U; at < pending.count; at++) {
		change = &pending.changes[at];
		if (change->state != OL_CHANGE_BLOCKED || change->op == MB_OP_SEND)
			continue;
		root = mj_new(MJ_OBJECT);
		if (root == NULL)
			break;
		error = ol_json_set_text(root, "account", id);
		if (error == 0)
			error = ol_json_set_integer(root, "seq", (int64_t)change->seq);
		json = NULL;
		if (error == 0)
			error = ol_json_write(root, &json, &length);
		mj_free(root);
		if (error != 0)
			break;
		(void)ol_watch_send(feed->watch, 0U, OL_OP_DISCARD, json, NULL);
		free(json);
	}

	ol_pending_clear(&pending);
	ol_db_close(db);
}

/* Tells the window that a change could not be saved. */
static void
feed_failed(
	struct ml_feed *feed,
	const char *key,
	int error)
{
	struct ml_feed_news news;

	memset(&news, 0, sizeof(news));
	news.kind = ML_FEED_FAILED;
	news.error = error;
	(void)snprintf(news.key, sizeof(news.key), "%s", key);
	feed_push(feed, &news);
}

/*
 * Closes an account's reader, so that its next reading gives its form again
 * even when nothing on the disk changed.
 */
static void
feed_read_again(
	struct ml_feed *feed,
	const char *id)
{
	struct feed_account *account;

	account = feed_find(feed, id);
	if (account == NULL)
		return;

	/* Opened again by the round's reading. */
	mr_reader_close(account->reader);
	account->reader = NULL;
	account->changed = 1;
	account->retry_at = 0;
}

/* Whether a change of the account id waits to be saved; under the lock. */
static int
feed_waits(
	const struct ml_feed *feed,
	const char *id)
{
	const struct feed_change *change;
	int differs;

	/* Each change waiting. */
	for (change = feed->first_change; change != NULL; change = change->next) {
		differs = strcmp(change->id, id);
		if (differs == 0)
			return 1;
	}

	return 0;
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

	/* The words of a message of the Outbox are on this computer: the resident is not asked. */
	differs = strncmp(key, "s/", 2U);
	if (differs == 0)
		feed->body_send = 0;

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
		feed->look_moves = 1;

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
			feed->look_moves = 1;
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
	feed->look_moves = 1;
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
	struct mb_draft gone;
	const char *stream;
	char directory[PATH_MAX];
	size_t index;
	int written;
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

	/* A draft that was sent is taken away; one made of a message that was sent after all is told. */
	written = feed_directory(feed, account->card.id, directory, sizeof(directory));
	for (index = 0U; written == 0 && index < view->going_count; index++) {
		mb_draft_init(&gone);
		error = mb_draft_read(directory, view->going[index], &gone);
		(void)mb_draft_remove(directory, view->going[index]);
		if (error == 0 && gone.from_change[0] != '\0')
			feed_move_news(feed, account->card.id, view->going[index], gone.from_change, EALREADY);
		mb_draft_clear(&gone);
	}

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

	/* What old writes left in drafts/ goes, once. */
	if (!account->swept) {
		mb_drafts_sweep(directory);
		account->swept = 1;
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
	int differs;
	int error;

	if (!feed->body_check || feed->body_key[0] == '\0')
		return;

	/* Its account's reader (the table is read by feed_tables). */
	account = feed_find(feed, feed->body_id);
	if (account == NULL || account->reader == NULL)
		return;
	feed->body_check = 0;
	differs = strncmp(feed->body_key, "s/", 2U);
	if (differs == 0)
		error = mr_reader_send_body(account->reader, feed->body_key + 2, &body);
	else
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
	differs = strcmp(feed->show_stream, MR_OUTBOX);
	if (!feed->front || !feed->chosen || feed->show_stream[0] == '\0' || differs == 0 || feed->watch == NULL) {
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

		/* One about a message of the Outbox. */
		if (json != NULL) {
			feed_ask_answered(feed, request, json);
			feed_move_answered(feed, request, json);
		}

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
	int waits;
	int empty;

	node = calloc(1U, sizeof(*node));
	if (node == NULL) {
		feed_release(news);
		return;
	}
	node->news = *news;

	(void)pthread_mutex_lock(&feed->lock);

	/* A form made before a change that still waits would show what the user took away. */
	waits = 0;
	if (news->kind == ML_FEED_SHOWN)
		waits = feed_waits(feed, news->shown->id);
	if (waits) {
		(void)pthread_mutex_unlock(&feed->lock);
		feed_release(&node->news);
		free(node);
		return;
	}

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

	if (newer->kind != older->kind || newer->kind == ML_FEED_DRAFT || newer->kind == ML_FEED_SENT || newer->kind == ML_FEED_SEND_DONE)
		return 0;
	if (newer->kind == ML_FEED_MOVED)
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
	size_t index;

	ml_shown_free(news->shown);
	news->shown = NULL;
	free(news->ids);
	news->ids = NULL;
	mr_body_clear(&news->body);

	/* The files' bytes go with the draft that names them. */
	if (news->files != NULL && news->draft != NULL) {
		for (index = 0U; index < news->draft->file_count; index++)
			free(news->files[index].data);
	}
	free(news->files);
	news->files = NULL;
	if (news->draft != NULL)
		mb_draft_clear(news->draft);
	free(news->draft);
	news->draft = NULL;
	ml_kept_free(news->kept);
	news->kept = NULL;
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
