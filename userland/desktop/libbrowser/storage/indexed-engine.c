/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The thread of the IndexedDB engine and the clients' side of it
 * (storage/indexed-engine.h).
 *
 * A send puts a mail at the end of the arrived list; the thread takes the
 * whole list, handles the mails in order, lets the stores, the doors and the
 * transactions go on, forces shut the databases found damaged, frees the
 * clients that are gone, and sleeps until a mail comes, the storage thread
 * finishes something (the stores' wake) or a clock is due.  Answers go to a
 * list of their client; the client's ring says that it has one.
 *
 * The lock order is the engine's lock, then whatever a ring takes.  Nothing
 * else is taken under the engine's lock, and no function of a store is called
 * while it is held.
 */

#include "storage/indexed-engine-internal.h"
#include "base/os-time.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* How long after a ring that failed the next one is tried, in ms. */
#define ENGINE_RING_AGAIN_MS	50U

/* How long one round handles requests before the stores get their turn, in ms. */
#define ENGINE_ROUND_MS		8U

/* Nanoseconds in one millisecond. */
#define ENGINE_NS_PER_MS	UINT64_C(1000000)

static void engine_fill_calls(struct wb_idb_engine *engine);
static uint64_t engine_hash(void *context, const unsigned char *bytes, size_t length);
static int engine_random(void *context, void *bytes, size_t length);
static uint64_t engine_now(void *context);
static uint64_t engine_wall(void *context);
static void engine_wake(void *context);
static void engine_note(void *context, int what, const struct wb_buffer *site, const struct wb_units *name);
static int engine_exempt(int kind);
static int engine_start(struct wb_idb_engine *engine);
static void engine_main(void *argument);
static int engine_read(struct wb_idb_engine *engine);
static void engine_handle(struct wb_idb_engine *engine, int closing);
static void engine_lose_damaged(struct wb_idb_engine *engine);
static void engine_accept(struct wb_idb_engine *engine, struct idb_mail *mail);
static void engine_estimate(struct idb_mail *mail);
static struct wb_idb_client *engine_note_client(struct wb_idb_engine *engine, const struct wb_buffer *site);
static void engine_client_left(struct wb_idb_client *client);
static void engine_leave_rest(struct wb_idb_engine *engine);
static void engine_reap(struct wb_idb_engine *engine, int closing);
static int engine_key_shared(struct wb_idb_engine *engine, const struct wb_idb_client *client);
static void engine_forget_memory(struct wb_idb_engine *engine, const struct wb_idb_client *client);
static void engine_ring(struct wb_idb_client *client, uint64_t now);
static uint32_t engine_ring_due(struct wb_idb_engine *engine);
static void engine_sleep(struct wb_idb_engine *engine, uint32_t wait, int closing);
static void engine_close_stores(struct wb_idb_engine *engine);
static struct wb_idb_answer *engine_detach(struct wb_idb_client *client);
static void engine_answers_free(struct wb_idb_answer *answer);
static void engine_mails_free(struct idb_mail *mail);
static void engine_client_free(struct wb_idb_client *client);

/*
 * Makes an engine; its thread starts with the first request sent.
 */
int
wb_idb_engine_open(
	struct wb_storage_queue *queue,
	const struct wb_idb_io_calls *calls,
	struct wb_idb_engine **engine)
{
	struct wb_idb_engine *made;
	int result;
	int error;

	/* A place for the engine is needed. */
	if (engine == NULL)
		return EINVAL;
	*engine = NULL;

	/* The engine, with nothing running and nothing waiting. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* What the caller gave of the clocks and numbers. */
	if (calls != NULL)
		made->given = *calls;
	engine_fill_calls(made);

	/* The lock, then the condition the thread sleeps on. */
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made);
		return error;
	}

	/* The condition. */
	error = wb_cond_init(&made->work);
	if (error != 0) {
		wb_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	/* The store of the ordinary clients; it asks the queue for nothing yet. */
	result = wb_idb_store_open(queue, &made->calls, &made->kept);
	if (result != WB_IDB_OK) {
		wb_cond_destroy(&made->work);
		wb_mutex_destroy(&made->lock);
		free(made);
		return ENOMEM;
	}

	/* Succeeded: the caller owns the engine. */
	*engine = made;
	return 0;
}

/*
 * Ends an engine: what was sent is handled, the commits are written, the
 * thread stops and what is left is freed.
 */
void
wb_idb_engine_close(
	struct wb_idb_engine *engine)
{
	struct wb_idb_client *client;
	struct wb_idb_client *next;
	int running;

	/* Closing nothing does nothing. */
	if (engine == NULL)
		return;

	/* From now on a send is refused; the thread is told to finish. */
	wb_mutex_lock(&engine->lock);

	engine->closing = 1;
	running = 0;
	if (engine->thread.handle != NULL) {
		running = 1;
		wb_cond_signal(&engine->work);
	}

	wb_mutex_unlock(&engine->lock);

	/* The thread closes the stores itself; an engine that never ran has them closed here. */
	if (running != 0) {
		wb_thread_join(&engine->thread);
	} else {
		engine_close_stores(engine);
	}

	/* What is left: mails that came too late and clients that did not leave. */
	engine_mails_free(engine->arrived_head);
	for (client = engine->clients; client != NULL; client = next) {
		next = client->next;
		engine_client_free(client);
	}

	/* The engine itself. */
	wb_cond_destroy(&engine->work);
	wb_mutex_destroy(&engine->lock);
	free(engine);
}

/*
 * Makes a client of an engine for one storage key.
 */
int
wb_idb_client_open(
	struct wb_idb_engine *engine,
	const unsigned char *key,
	size_t length,
	int memory,
	int (*ring)(void *context),
	void *context,
	struct wb_idb_client **client)
{
	struct wb_idb_client *made;
	int closing;
	int error;

	/* A place for the client is needed. */
	if (client == NULL)
		return EINVAL;
	*client = NULL;

	/* So are the engine, a storage key and a ring. */
	if (engine == NULL || key == NULL || length == 0 || ring == NULL)
		return EINVAL;

	/* The client. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->engine = engine;
	made->memory = 0;
	if (memory != 0)
		made->memory = 1;
	made->ring = ring;
	made->context = context;

	/* Its storage key. */
	wb_buffer_init(&made->key);
	error = wb_buffer_append(&made->key, key, length);
	if (error != 0) {
		engine_client_free(made);
		return ENOMEM;
	}

	/* The mail that will say it left, so that leaving never needs memory. */
	made->leave = calloc(1, sizeof(*made->leave));
	if (made->leave == NULL) {
		engine_client_free(made);
		return ENOMEM;
	}

	/* The mail is from this client. */
	made->leave->client = made;

	/* Enters it in the engine's list, unless the engine is closing. */
	wb_mutex_lock(&engine->lock);

	closing = engine->closing;
	if (closing == 0) {
		made->next = engine->clients;
		engine->clients = made;
	}

	wb_mutex_unlock(&engine->lock);

	/* A closing engine takes no more clients. */
	if (closing != 0) {
		engine_client_free(made);
		return ECANCELED;
	}

	/* Succeeded: the caller owns the client until it leaves. */
	*client = made;
	return 0;
}

/*
 * Sends a request to the engine, starting its thread the first time.
 */
int
wb_idb_client_send(
	struct wb_idb_client *client,
	struct wb_idb_request *request)
{
	struct wb_idb_engine *engine;
	struct idb_mail *mail;
	int exempt;
	int error;

	/* A client and a request are needed. */
	if (client == NULL || request == NULL)
		return EINVAL;
	engine = client->engine;

	/* The mail that carries the request. */
	mail = calloc(1, sizeof(*mail));
	if (mail == NULL)
		return ENOMEM;
	mail->client = client;
	mail->request = request;
	mail->bytes = wb_idb_request_bytes(request);
	exempt = engine_exempt(request->kind);

	/* Takes the request into the engine, or refuses it. */
	wb_mutex_lock(&engine->lock);

	error = 0;
	if (exempt == 0 &&
	    (mail->bytes > WB_IDB_ENGINE_REQUEST_LIMIT ||
	     client->request_bytes > WB_IDB_ENGINE_REQUEST_LIMIT - mail->bytes)) {
		/* Too many bytes of this client wait. */
		error = ENOBUFS;
	} else if (engine->closing != 0) {
		/* The engine takes no more. */
		error = ECANCELED;
	} else if (engine->thread.handle == NULL) {
		/* The first request starts the thread. */
		error = engine_start(engine);
	}

	/* The mail goes to the end of the list, and the thread is told. */
	if (error == 0) {
		client->request_bytes += mail->bytes;
		if (engine->arrived_tail != NULL) {
			engine->arrived_tail->next = mail;
		} else {
			engine->arrived_head = mail;
		}

		/* The end of the list. */
		engine->arrived_tail = mail;
		wb_cond_signal(&engine->work);
	}

	wb_mutex_unlock(&engine->lock);

	/* A refused request stays the caller's. */
	if (error != 0) {
		free(mail);
		return error;
	}

	/* Succeeded: the engine owns the request. */
	return 0;
}

/*
 * Gives the next answer of a client.
 */
struct wb_idb_answer *
wb_idb_client_take(
	struct wb_idb_client *client)
{
	struct wb_idb_engine *engine;
	struct wb_idb_answer *answer;
	size_t before;

	/* No client, no answer. */
	if (client == NULL)
		return NULL;
	engine = client->engine;

	/* The first answer comes out of the list. */
	wb_mutex_lock(&engine->lock);

	answer = client->answers_head;
	if (answer == NULL) {
		/* The list is empty: the next answer rings again. */
		client->rung = 0;
		client->ring_again = 0;
	} else {
		client->answers_head = answer->next;
		if (client->answers_head == NULL)
			client->answers_tail = NULL;
		before = client->answer_bytes;
		client->answer_bytes -= answer->bytes;

		/* A client that was full has room again: the thread goes on with its requests. */
		if (before > WB_IDB_ENGINE_ANSWER_LIMIT && client->answer_bytes <= WB_IDB_ENGINE_ANSWER_LIMIT) {
			engine->woken = 1;
			wb_cond_signal(&engine->work);
		}
	}

	wb_mutex_unlock(&engine->lock);

	/* The answer is the caller's; it is no longer linked. */
	if (answer != NULL)
		answer->next = NULL;

	/* Succeeded: the answer, or NULL when there is none. */
	return answer;
}

/*
 * Ends a client without waiting for the engine.
 */
void
wb_idb_client_leave(
	struct wb_idb_client *client)
{
	struct wb_idb_engine *engine;
	struct wb_idb_client **link;
	struct wb_idb_answer *answers;
	struct idb_mail *mail;
	int running;

	/* Leaving nothing does nothing. */
	if (client == NULL)
		return;
	engine = client->engine;

	/* No ring and no answer after this; the thread hears of it after what was sent. */
	wb_mutex_lock(&engine->lock);

	answers = engine_detach(client);
	running = 0;
	if (engine->thread.handle != NULL) {
		running = 1;
		mail = client->leave;
		client->leave = NULL;
		if (engine->arrived_tail != NULL) {
			engine->arrived_tail->next = mail;
		} else {
			engine->arrived_head = mail;
		}

		/* The end of the list. */
		engine->arrived_tail = mail;
		wb_cond_signal(&engine->work);
	} else {
		/* No thread ever had a request of it: it goes at once. */
		for (link = &engine->clients; *link != NULL; link = &(*link)->next) {
			if (*link == client) {
				*link = client->next;
				break;
			}
		}
	}

	wb_mutex_unlock(&engine->lock);

	/* The answers nobody will read. */
	engine_answers_free(answers);

	/* A client of a thread that runs is freed by the thread. */
	if (running == 0)
		engine_client_free(client);
}

/*
 * Gives the engine's monotonic clock.
 */
uint64_t
idb_engine_now_ms(
	const struct wb_idb_engine *engine)
{
	uint64_t now;

	/* The clock the caller gave. */
	if (engine->given.now_ms != NULL) {
		now = engine->given.now_ms(engine->given.context);
		return now;
	}

	/* The system's. */
	now = wb_os_monotonic_ns();

	/* In milliseconds. */
	return now / ENGINE_NS_PER_MS;
}

/*
 * Gives the store a client's databases are kept in.
 */
struct wb_idb_store *
idb_engine_store(
	struct wb_idb_client *client)
{
	/* A memory client's databases stay apart from all others. */
	if (client->memory != 0)
		return client->engine->memory;

	/* The others share the store of the engine. */
	return client->engine->kept;
}

/*
 * Gives a client an answer and rings when it is the first one.
 */
void
idb_engine_post(
	struct wb_idb_client *client,
	struct wb_idb_answer *answer)
{
	struct wb_idb_engine *engine;
	uint64_t now;

	/* Nothing to tell. */
	if (answer == NULL)
		return;
	engine = client->engine;

	/* The clock is read before the lock, which is held for no call but the ring. */
	now = idb_engine_now_ms(engine);

	/* The answer goes to the end of the client's list. */
	wb_mutex_lock(&engine->lock);

	if (client->ended != 0) {
		wb_mutex_unlock(&engine->lock);
		wb_idb_answer_free(answer);
		return;
	}

	/* Linked at the end, and counted. */
	answer->next = NULL;
	if (client->answers_tail != NULL) {
		client->answers_tail->next = answer;
	} else {
		client->answers_head = answer;
	}

	/* The end of the list. */
	client->answers_tail = answer;
	client->answer_bytes += answer->bytes;

	/* The first one rings; a ring that failed is tried again by the clock only. */
	if (client->rung == 0 && client->ring_again == 0)
		engine_ring(client, now);

	wb_mutex_unlock(&engine->lock);
}

/*
 * Answers a mail with a failure and finishes it.
 */
void
idb_engine_fail(
	struct idb_mail *mail,
	int failure)
{
	struct wb_idb_answer *answer;
	int kind;

	/* A BEGIN is answered by the end of its transaction, everything else by its result. */
	kind = WB_IDB_ANSWER_RESULT;
	if (mail->request->kind == WB_IDB_REQUEST_BEGIN)
		kind = WB_IDB_ANSWER_ENDED;

	/* The answer made with the request, when it has one. */
	answer = wb_idb_request_answer(mail->request, kind);
	if (answer != NULL) {
		answer->failure = failure;
		idb_engine_post(mail->client, answer);
	}

	/* The request is done. */
	idb_engine_done(mail);
}

/*
 * Finishes a mail.
 */
void
idb_engine_done(
	struct idb_mail *mail)
{
	struct wb_idb_engine *engine;

	/* Its bytes stop counting against the client. */
	engine = mail->client->engine;

	wb_mutex_lock(&engine->lock);

	mail->client->request_bytes -= mail->bytes;

	wb_mutex_unlock(&engine->lock);

	/* The request and the mail. */
	wb_idb_request_free(mail->request);
	free(mail);
}

/*
 * Tells whether a client left too many bytes of answers untaken.
 */
int
idb_engine_client_full(
	struct wb_idb_client *client)
{
	struct wb_idb_engine *engine;
	int full;

	/* The count is changed by the client's thread too. */
	engine = client->engine;

	wb_mutex_lock(&engine->lock);

	full = 0;
	if (client->answer_bytes > WB_IDB_ENGINE_ANSWER_LIMIT)
		full = 1;

	wb_mutex_unlock(&engine->lock);

	/* Succeeded: whether it is over the limit. */
	return full;
}

/* Makes the calls the store is given: those of the caller behind the engine's context, and the engine's wake. */
static void
engine_fill_calls(
	struct wb_idb_engine *engine)
{
	/* The context of every call below is the engine. */
	engine->calls.context = engine;

	/* The calls the caller gave; a missing one is the real one. */
	if (engine->given.hash != NULL)
		engine->calls.hash = engine_hash;
	if (engine->given.random != NULL)
		engine->calls.random = engine_random;
	if (engine->given.now_ms != NULL)
		engine->calls.now_ms = engine_now;
	if (engine->given.wall_ms != NULL)
		engine->calls.wall_ms = engine_wall;
	/* The store's lines for the console go to a client, and to the caller when it asks for them. */
	engine->calls.note = engine_note;

	/* The storage thread wakes the engine's thread. */
	engine->calls.wake = engine_wake;
}

/* The caller's hash. */
static uint64_t
engine_hash(
	void *context,
	const unsigned char *bytes,
	size_t length)
{
	struct wb_idb_engine *engine;
	uint64_t hash;

	/* The hash of the caller's source. */
	engine = context;
	hash = engine->given.hash(engine->given.context, bytes, length);
	return hash;
}

/* The caller's random numbers. */
static int
engine_random(
	void *context,
	void *bytes,
	size_t length)
{
	struct wb_idb_engine *engine;
	int error;

	/* The numbers of the caller's source. */
	engine = context;
	error = engine->given.random(engine->given.context, bytes, length);
	return error;
}

/* The caller's monotonic clock. */
static uint64_t
engine_now(
	void *context)
{
	struct wb_idb_engine *engine;
	uint64_t now;

	/* The time of the caller's source. */
	engine = context;
	now = engine->given.now_ms(engine->given.context);
	return now;
}

/* The caller's wall clock. */
static uint64_t
engine_wall(
	void *context)
{
	struct wb_idb_engine *engine;
	uint64_t now;

	/* The time of the caller's source. */
	engine = context;
	now = engine->given.wall_ms(engine->given.context);
	return now;
}

/* The storage thread finished something: the engine's thread goes on. */
static void
engine_wake(
	void *context)
{
	struct wb_idb_engine *engine;

	/* The mark stays until the thread's next round, so that the wake is not lost. */
	engine = context;

	wb_mutex_lock(&engine->lock);

	engine->woken = 1;
	wb_cond_signal(&engine->work);

	wb_mutex_unlock(&engine->lock);
}

/*
 * A store's line for the console: passed to the caller's note when it gave one,
 * and as a NOTE answer to a client.  The answer names the storage key and the
 * database only to a client of that storage key: a page must not learn of
 * another site.  Without memory, or with no client to tell, it is dropped.
 */
static void
engine_note(
	void *context,
	int what,
	const struct wb_buffer *site,
	const struct wb_units *name)
{
	struct wb_idb_engine *engine;
	struct wb_idb_client *client;
	struct wb_idb_answer *answer;
	int compared;
	int error;

	/* The caller's, as it came. */
	engine = context;
	if (engine->given.note != NULL)
		engine->given.note(engine->given.context, what, site, name);

	/* The client to tell. */
	client = engine_note_client(engine, site);
	if (client == NULL)
		return;

	/* The answer. */
	answer = wb_idb_answer_new(WB_IDB_ANSWER_NOTE);
	if (answer == NULL)
		return;
	answer->note = what;

	/* Another site's client is told only what happened. */
	compared = 1;
	if (client->key.length == site->length)
		compared = memcmp(client->key.data, site->data, site->length);
	if (compared != 0) {
		idb_engine_post(client, answer);
		return;
	}

	/* Copies of the storage key and the name. */
	error = wb_buffer_append(&answer->site, site->data, site->length);
	if (error == 0 && name != NULL)
		error = wb_units_append(&answer->name, name->data, name->length);
	if (error != 0) {
		wb_idb_answer_free(answer);
		return;
	}
	answer->bytes = answer->site.length + answer->name.length * sizeof(uint16_t);
	idb_engine_post(client, answer);
}

/* Gives the client a note goes to: the one served, else one of its storage key, else NULL. */
static struct wb_idb_client *
engine_note_client(
	struct wb_idb_engine *engine,
	const struct wb_buffer *site)
{
	struct wb_idb_client *client;
	int compared;

	/* The one whose request is carried out, while it is there. */
	wb_mutex_lock(&engine->lock);

	client = engine->serving;
	if (client == NULL || client->ended != 0) {
		for (client = engine->clients; client != NULL; client = client->next) {
			if (client->ended != 0 || client->key.length != site->length)
				continue;
			compared = memcmp(client->key.data, site->data, site->length);
			if (compared == 0)
				break;
		}
	}

	wb_mutex_unlock(&engine->lock);

	/* Succeeded: it, or none; only the engine's thread frees a client. */
	return client;
}

/* Tells whether a request of a kind is taken however many bytes wait (1) or not (0). */
static int
engine_exempt(
	int kind)
{
	/* These give room back or end things, so they must never be refused. */
	switch (kind) {
	case WB_IDB_REQUEST_COMMIT:
	case WB_IDB_REQUEST_ABORT:
	case WB_IDB_REQUEST_CLOSE:
	case WB_IDB_REQUEST_TOLD:
		return 1;
	default:
		break;
	}

	/* Every other one counts. */
	return 0;
}

/* Starts the engine's thread, under the lock. Returns 0 or EAGAIN. */
static int
engine_start(
	struct wb_idb_engine *engine)
{
	int error;

	/* The thread, with the default stack. */
	error = wb_thread_start(WB_IDB_ENGINE_THREAD, 0, engine_main, engine, &engine->thread);
	if (error != 0)
		return EAGAIN;

	/* Succeeded: it runs, and waits for the lock. */
	return 0;
}

/* The engine's thread: rounds until the engine closes and every commit is written. */
static void
engine_main(
	void *argument)
{
	struct wb_idb_engine *engine;
	uint64_t deadline;
	uint32_t wait;
	uint32_t store_wait;
	size_t committing;
	int closing;
	int more;
	int moving;

	engine = argument;

	/* One round after another. */
	for (;;) {
		/* The new mails, in order. */
		closing = engine_read(engine);
		engine->finishing = closing;
		engine_handle(engine, closing);

		/* A closing engine treats every client that stayed as gone. */
		if (closing != 0)
			engine_leave_rest(engine);

		/* What the storage thread finished, and what the stores do by themselves. */
		wb_idb_store_run(engine->kept);
		wb_idb_store_run(engine->memory);

		/* What a checkpoint found damaged. */
		engine_lose_damaged(engine);

		/* The transactions, before the doors: an end may close a connection and empty a door. */
		deadline = idb_engine_now_ms(engine);
		deadline += ENGINE_ROUND_MS;
		moving = idb_sessions_work(engine, deadline);

		/* The doors and the listings, with a time of their own. */
		deadline = idb_engine_now_ms(engine);
		deadline += ENGINE_ROUND_MS;
		more = idb_doors_work(engine, deadline);
		if (moving != 0)
			more = 1;

		/* The clients that are done with, and the rings to try again. */
		engine_reap(engine, closing);
		wait = engine_ring_due(engine);

		/* The end: nothing left to read and no commit to wait for. */
		committing = idb_sessions_committing(engine);
		if (closing != 0 && engine->backlog_head == NULL && committing == 0)
			break;

		/* No sleep while there is work, else until the soonest clock. */
		if (more != 0 || engine->backlog_head != NULL)
			wait = 0;
		store_wait = wb_idb_store_wait_ms(engine->kept);
		if (store_wait < wait)
			wait = store_wait;
		store_wait = wb_idb_store_wait_ms(engine->memory);
		if (store_wait < wait)
			wait = store_wait;
		engine_sleep(engine, wait, closing);
	}

	/* The stores go with the thread that used them. */
	engine_close_stores(engine);
}

/* Moves the arrived mails to the backlog; returns whether the engine is closing. */
static int
engine_read(
	struct wb_idb_engine *engine)
{
	struct idb_mail *head;
	struct idb_mail *tail;
	int closing;

	/* Takes the whole list, so that the lock is held for no handling. */
	wb_mutex_lock(&engine->lock);

	head = engine->arrived_head;
	tail = engine->arrived_tail;
	engine->arrived_head = NULL;
	engine->arrived_tail = NULL;
	engine->woken = 0;
	closing = engine->closing;

	wb_mutex_unlock(&engine->lock);

	/* Behind what an earlier round left. */
	if (head != NULL) {
		if (engine->backlog_tail != NULL) {
			engine->backlog_tail->next = head;
		} else {
			engine->backlog_head = head;
		}

		/* The new end. */
		engine->backlog_tail = tail;
	}

	/* Succeeded: whether this is one of the last rounds. */
	return closing;
}

/* Handles the mails of the backlog for one round; a closing engine handles them all. */
static void
engine_handle(
	struct wb_idb_engine *engine,
	int closing)
{
	struct idb_mail *mail;
	uint64_t deadline;
	uint64_t now;

	/* The stores get their turn after a while. */
	deadline = idb_engine_now_ms(engine);
	deadline += ENGINE_ROUND_MS;

	/* One mail at a time, in the order they were sent. */
	while (engine->backlog_head != NULL) {
		mail = engine->backlog_head;
		engine->backlog_head = mail->next;
		if (engine->backlog_head == NULL)
			engine->backlog_tail = NULL;
		mail->next = NULL;
		engine_accept(engine, mail);

		/* The rest waits for the next round. */
		now = idb_engine_now_ms(engine);
		if (closing == 0 && now >= deadline)
			break;
	}
}

/* Forces shut every database with connections that was found damaged meanwhile. */
static void
engine_lose_damaged(
	struct wb_idb_engine *engine)
{
	struct idb_door *door;

	/* The connections of a door share one database. */
	for (door = engine->doors; door != NULL; door = door->next) {
		if (door->connections != NULL && door->connections->database->lost != 0)
			idb_door_lose(door);
	}
}

/* Takes one mail in: a client that left, or a request. */
static void
engine_accept(
	struct wb_idb_engine *engine,
	struct idb_mail *mail)
{
	struct wb_idb_client *client;
	int result;

	/* A mail with no request says that the client left. */
	client = mail->client;
	if (mail->request == NULL) {
		free(mail);
		engine_client_left(client);
		return;
	}

	/* The first memory client makes the memory store; without it, it is tried again. */
	if (client->memory != 0 && engine->memory == NULL) {
		result = wb_idb_store_open(NULL, NULL, &engine->memory);
		if (result != WB_IDB_OK)
			engine->memory = NULL;
	}

	/* What is asked about the databases goes to the doors, what belongs to a transaction to the sessions. */
	engine->serving = client;
	switch (mail->request->kind) {
	case WB_IDB_REQUEST_OPEN:
	case WB_IDB_REQUEST_DELETE_DATABASE:
	case WB_IDB_REQUEST_DATABASES:
	case WB_IDB_REQUEST_CLOSE:
	case WB_IDB_REQUEST_TOLD:
		idb_door_accept(engine, mail);
		break;
	case WB_IDB_REQUEST_BEGIN:
	case WB_IDB_REQUEST_COMMIT:
	case WB_IDB_REQUEST_ABORT:
	case WB_IDB_REQUEST_PUT:
	case WB_IDB_REQUEST_DELETE:
	case WB_IDB_REQUEST_CLEAR:
	case WB_IDB_REQUEST_GET:
	case WB_IDB_REQUEST_GET_ALL:
	case WB_IDB_REQUEST_COUNT:
	case WB_IDB_REQUEST_CURSOR:
	case WB_IDB_REQUEST_STORE_NEW:
	case WB_IDB_REQUEST_STORE_REMOVE:
	case WB_IDB_REQUEST_STORE_RENAME:
	case WB_IDB_REQUEST_INDEX_NEW:
	case WB_IDB_REQUEST_INDEX_REMOVE:
	case WB_IDB_REQUEST_INDEX_RENAME:
		idb_session_accept(engine, mail);
		break;
	case WB_IDB_REQUEST_ESTIMATE:
		engine_estimate(mail);
		break;
	default:
		/* A kind this engine does not have. */
		idb_engine_fail(mail, WB_IDB_FAILURE_UNKNOWN);
		break;
	}
	engine->serving = NULL;
}

/* Answers an ESTIMATE: what the storage key uses (from) and may use (to). */
static void
engine_estimate(
	struct idb_mail *mail)
{
	struct wb_idb_client *client;
	struct wb_idb_store *store;
	struct wb_idb_answer *answer;
	enum wb_idb_result result;
	uint64_t usage;
	uint64_t quota;

	/* The store its databases are kept in; the memory one may not have been made. */
	client = mail->client;
	store = idb_engine_store(client);
	if (store == NULL) {
		idb_engine_fail(mail, WB_IDB_FAILURE_UNKNOWN);
		return;
	}

	/* It reads and makes no site. */
	result = wb_idb_store_estimate(store, client->key.data, client->key.length, &usage, &quota);
	if (result != WB_IDB_OK) {
		idb_engine_fail(mail, wb_idb_failure_of(result));
		return;
	}

	/* The two counts. */
	answer = wb_idb_request_answer(mail->request, WB_IDB_ANSWER_RESULT);
	answer->from = usage;
	answer->to = quota;
	idb_engine_post(client, answer);
	idb_engine_done(mail);
}

/* Ends what a client that left holds in the engine; it is freed once nothing is. */
static void
engine_client_left(
	struct wb_idb_client *client)
{
	/*
	 * Its waiting requests go and its connections close, then the
	 * transactions it did not ask to commit are aborted; a reap frees the
	 * client once its last connection is gone.
	 */
	idb_door_client_left(client);
	idb_sessions_client_left(client);
	client->left = 1;
}

/* Treats every client that is still there as gone, when the engine closes. */
static void
engine_leave_rest(
	struct wb_idb_engine *engine)
{
	struct wb_idb_client *client;
	struct wb_idb_answer *answers;

	/* One client a turn, as the list is changed by others under the lock only. */
	for (;;) {
		wb_mutex_lock(&engine->lock);

		for (client = engine->clients; client != NULL; client = client->next) {
			if (client->ended == 0)
				break;
		}

		/* Its ring and answers go as if it had left. */
		answers = NULL;
		if (client != NULL)
			answers = engine_detach(client);

		wb_mutex_unlock(&engine->lock);

		if (client == NULL)
			return;
		engine_answers_free(answers);
		engine_client_left(client);
	}
}

/* Frees every client that left and holds nothing any more. */
static void
engine_reap(
	struct wb_idb_engine *engine,
	int closing)
{
	struct wb_idb_client **link;
	struct wb_idb_client *client;
	int shared;

	/* One client a turn: what follows is done without the lock. */
	for (;;) {
		wb_mutex_lock(&engine->lock);

		for (link = &engine->clients; *link != NULL; link = &(*link)->next) {
			client = *link;
			if (client->left != 0 && client->connections == NULL && client->waiting == 0)
				break;
		}

		/* It leaves the list; a memory client of the same key may still be there. */
		client = *link;
		shared = 0;
		if (client != NULL) {
			*link = client->next;
			shared = engine_key_shared(engine, client);
		}

		wb_mutex_unlock(&engine->lock);

		if (client == NULL)
			return;

		/* The databases of the last memory client of a key go; a closing engine drops them all anyway. */
		if (client->memory != 0 && shared == 0 && closing == 0)
			engine_forget_memory(engine, client);
		engine_client_free(client);
	}
}

/* Tells, under the lock, whether another memory client has the same storage key (1) or not (0). */
static int
engine_key_shared(
	struct wb_idb_engine *engine,
	const struct wb_idb_client *client)
{
	const struct wb_idb_client *other;
	int compared;

	/* Looks for a memory client of the same key. */
	for (other = engine->clients; other != NULL; other = other->next) {
		if (other == client || other->memory == 0 || other->key.length != client->key.length)
			continue;
		compared = memcmp(other->key.data, client->key.data, client->key.length);
		if (compared == 0)
			return 1;
	}

	/* None has it. */
	return 0;
}

/* Deletes every database a storage key has in the memory store. */
static void
engine_forget_memory(
	struct wb_idb_engine *engine,
	const struct wb_idb_client *client)
{
	const struct wb_idb_catalogue_database *listed;
	struct wb_idb_site *site;
	struct wb_units name;
	size_t count;
	int result;
	int error;

	/* No memory client ever sent: there is nothing. */
	if (engine->memory == NULL)
		return;

	/* The site of the key; without memory for it the databases stay. */
	result = wb_idb_site_open(engine->memory, client->key.data, client->key.length, &site);
	if (result != WB_IDB_OK)
		return;

	/* The first database of the list, until none is left. */
	for (;;) {
		count = wb_idb_site_count(site);
		if (count == 0)
			break;

		/* Its name is copied, as the list changes under the delete. */
		listed = wb_idb_site_at(site, 0);
		wb_units_init(&name);
		error = wb_units_append(&name, listed->name.data, listed->name.length);
		if (error != 0) {
			wb_units_release(&name);
			break;
		}

		/* One that cannot be deleted ends the sweep rather than being asked forever. */
		result = wb_idb_site_remove(site, &name);
		wb_units_release(&name);
		if (result != WB_IDB_OK)
			break;
	}
}

/* Calls a client's ring, under the lock. */
static void
engine_ring(
	struct wb_idb_client *client,
	uint64_t now)
{
	int status;

	/* A ring that went through waits for a take that finds nothing. */
	client->rung = 1;
	status = client->ring(client->context);
	if (status == 0) {
		client->ring_again = 0;
		return;
	}

	/* A ring that failed is tried again later. */
	client->rung = 0;
	client->ring_again = 1;
	client->ring_at = now + ENGINE_RING_AGAIN_MS;
}

/* Tries the rings that failed and are due; returns how long until the next one, UINT32_MAX for none. */
static uint32_t
engine_ring_due(
	struct wb_idb_engine *engine)
{
	struct wb_idb_client *client;
	uint64_t now;
	uint32_t wait;
	uint32_t own;

	/* The clock is read before the lock; nothing is due yet. */
	now = idb_engine_now_ms(engine);
	wait = UINT32_MAX;

	/* Each client whose ring failed. */
	wb_mutex_lock(&engine->lock);

	for (client = engine->clients; client != NULL; client = client->next) {
		if (client->ring_again == 0)
			continue;

		/* Nothing to tell any more. */
		if (client->answers_head == NULL || client->ended != 0) {
			client->ring_again = 0;
			continue;
		}

		/* The due ones are tried; one that fails again waits its turn. */
		if (now >= client->ring_at)
			engine_ring(client, now);
		if (client->ring_again == 0)
			continue;
		own = (uint32_t)(client->ring_at - now);
		if (own < wait)
			wait = own;
	}

	wb_mutex_unlock(&engine->lock);

	/* Succeeded: the soonest of them. */
	return wait;
}

/* Sleeps until the thread is told of something or so long has passed (UINT32_MAX: without a limit). */
static void
engine_sleep(
	struct wb_idb_engine *engine,
	uint32_t wait,
	int closing)
{
	/* What came since the round began is seen here, so that no signal is lost. */
	wb_mutex_lock(&engine->lock);

	if (wait != 0 && engine->arrived_head == NULL && engine->woken == 0 && engine->closing == closing) {
		if (wait == UINT32_MAX) {
			wb_cond_wait(&engine->work, &engine->lock);
		} else {
			(void)wb_cond_wait_for(&engine->work, &engine->lock, wait);
		}
	}

	wb_mutex_unlock(&engine->lock);
}

/* Closes the two stores; each may be NULL. */
static void
engine_close_stores(
	struct wb_idb_engine *engine)
{
	/* The memory one, then the one that may be on the disk. */
	wb_idb_store_close(engine->memory);
	engine->memory = NULL;
	wb_idb_store_close(engine->kept);
	engine->kept = NULL;
}

/* Ends a client's ring and takes its answers, under the lock; returns the answers to free. */
static struct wb_idb_answer *
engine_detach(
	struct wb_idb_client *client)
{
	struct wb_idb_answer *answers;

	/* No more rings, and nothing more is told. */
	client->ended = 1;
	client->ring = NULL;
	client->rung = 0;
	client->ring_again = 0;

	/* The answers leave the client. */
	answers = client->answers_head;
	client->answers_head = NULL;
	client->answers_tail = NULL;
	client->answer_bytes = 0;

	/* Succeeded: the caller frees them without the lock. */
	return answers;
}

/* Frees a list of answers. */
static void
engine_answers_free(
	struct wb_idb_answer *answer)
{
	struct wb_idb_answer *next;

	/* Each one of the list. */
	for (; answer != NULL; answer = next) {
		next = answer->next;
		wb_idb_answer_free(answer);
	}
}

/* Frees a list of mails that will never be handled. */
static void
engine_mails_free(
	struct idb_mail *mail)
{
	struct idb_mail *next;

	/* Each one with its request; a leave has none. */
	for (; mail != NULL; mail = next) {
		next = mail->next;
		wb_idb_request_free(mail->request);
		free(mail);
	}
}

/* Frees a client that is in no list any more. */
static void
engine_client_free(
	struct wb_idb_client *client)
{
	/* The answers nobody took, the leave mail never sent, the key. */
	engine_answers_free(client->answers_head);
	free(client->leave);
	wb_buffer_release(&client->key);
	free(client);
}
