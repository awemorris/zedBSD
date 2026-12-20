/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The asynchronous loader: http and https
 * requests that never block the caller.  The loader runs them on a
 * network thread of its own; the caller hears that there is news through
 * its notify function (or waits for it, net_loader_wait) and takes it with
 * net_loader_dispatch, which calls each ended request's callback on the
 * caller's thread.  The caller sees no descriptor.
 *
 * The threads, each loader's own:
 *
 *   browser-net       one: waits on the connections, the resolver's
 *                     waker and a control waker the caller rings (as does
 *                     net_loader_ring, from any thread, for a media
 *                     engine's news); runs every request's states, the
 *                     pool and the cache, and the time outs.
 *   browser-resolve   LOADER_RESOLVERS of them: the system's resolver, which
 *                     blocks; they take the lookups in the order they were
 *                     asked and each answer comes back through the waker.
 *
 * The names looked up are kept: the lookups of one host and port are
 * made as one (the requests that wait for it all take its answer), the
 * addresses of an answer are used again for LOADER_NAME_TTL, a lookup that
 * failed is not kept, and a name whose addresses all failed to connect is
 * dropped so that the next request looks it up again.
 *
 * A request's states: its host's addresses looked up on the resolvers'
 * threads, a non-blocking connect
 * to each address in turn, the TLS handshake for https, the request sent,
 * and the response read until its framing (its length, its last chunk, or
 * the end of the connection) says it is complete.  The response is parsed
 * as the synchronous fetch parses it (http.c); a redirect starts the
 * request again at its Location.  A request that makes no progress for
 * LOADER_TIMEOUT fails with ETIMEDOUT; a connection that stays silent for
 * LOADER_CONNECT_STEP gives way to the next address, if there is one.
 *
 * Connections are kept: a response that leaves its
 * connection open puts it in the loader's pool of idle connections, by
 * scheme, host and port, and the next request to the same place takes it
 * instead of connecting again (a kept connection the server has closed
 * meanwhile is replaced once by a new one).  At most LOADER_PER_HOST
 * connections to one place are open at a time; the requests past that wait
 * for one to end.  An idle connection is closed after LOADER_IDLE.
 *
 * The memory cache keeps the 200 responses that say they may be kept
 * (Cache-Control max-age, or an ETag to revalidate them; not no-store), by
 * URL, up to LOADER_CACHE_MAX bytes of bodies and header lines (the least
 * recently used go first).  A fresh entry answers a request without the
 * network, with the Content-Type, the body and the header lines it kept
 * (all but the ones a cache does not keep, such as Set-Cookie); a stale
 * one with an ETag is revalidated with If-None-Match, and a 304 answers
 * with the kept body, its header lines updated by the 304's.  Behind it an instance's persistent cache (cache.c),
 * when the loader has one, keeps the same responses across runs: a
 * response put in the memory cache is queued to be stored too, a URL the
 * memory cache lacks is looked for there (the network thread waits for the
 * disk, holding no lock), and what it finds goes into the memory cache and
 * is judged as any entry is, by the wall clock since the response was
 * stored.
 *
 * The callers are the loader's clients: the loader's own (the thread that
 * made it, through the net_loader_* calls) and the clients other threads
 * open (net_loader_client_open), each used from one thread.  A client
 * makes requests and cancels them on its thread; the network thread takes
 * them from a list under the loader's lock.  An ended request goes back on
 * its client's list and is freed by the client's thread after its
 * callback (a cancelled one without it, once the network thread has
 * closed its connection); each client is told of its own news.  A
 * callback may start other requests and cancel any request of its client,
 * itself included.
 *
 * A request may also be waited for instead of called back
 * (net_loader_client_start_waited, net_request_wait): the network thread
 * marks it finished under the lock and wakes the waiters, so nothing has
 * to dispatch it, and the client's thread then reads it and lets it go
 * (net_request_release).  Any thread may abort a request
 * (net_request_abort) or a client's requests of the navigations before
 * one (net_loader_client_abort_before, by the epoch each request was made
 * in): an abort only marks the request; the network thread closes its
 * connection and hands it back, and the client's thread lets it go as it
 * lets a cancelled one go.
 *
 * The steps of a request are timed (net_request_timing).  When the engine
 * records its exchanges (record.h) the raw response of each is written
 * before it is parsed; when it replays them, a request is answered from the
 * recording at once, with no lookup or connection, and finished as a
 * response read from a connection is.
 */

#include "net/net.h"
#include "net/record.h"
#include "base/os-net.h"
#include "base/os-system.h"
#include "base/os-time.h"
#include "base/stats.h"
#include "base/thread.h"
#include "storage/records.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* How long a request may make no progress, in milliseconds. */
#define LOADER_TIMEOUT		30000U

/* How long a connection to an address that has a successor may stay silent, in milliseconds. */
#define LOADER_CONNECT_STEP	2000U

/* The most redirects a request follows. */
#define LOADER_REDIRECTS	20

/* The largest response a request reads, in bytes. */
#define LOADER_MAX_RESPONSE	((size_t)256U * 1024U * 1024U)

/* The bytes read from a connection at a time. */
#define LOADER_CHUNK		16384U

/* The most bytes of a response one step reads before it gives way to the other connections. */
#define LOADER_STEP_BYTES	((size_t)65536U)

/* What a step of a request returns when it read its share and has more to read. */
#define LOADER_YIELD		(-1)

/* The most connections open to one scheme, host and port at a time. */
#define LOADER_PER_HOST		6

/* How long an idle connection is kept, in milliseconds. */
#define LOADER_IDLE		30000U

/* The most bytes of bodies the memory cache keeps. */
#define LOADER_CACHE_MAX	((size_t)64U * 1024U * 1024U)

/* The longest place (scheme://host:port) a connection is kept for. */
#define LOADER_KEY_MAX		320U

/* How long the network thread waits at most when it could not poll every connection, in milliseconds. */
#define LOADER_CUT_WAIT		10

/* The most clients a loader has at once (its own among them). */
#define LOADER_CLIENTS_MAX	96U

/* The threads that look host names up. */
#define LOADER_RESOLVERS	4U

/* How long a host's addresses are kept after its lookup answered, in milliseconds. */
#define LOADER_NAME_TTL		60000U

/* The most host names whose addresses the loader keeps (lookups under way may pass it). */
#define LOADER_NAMES_MAX	128U

/* The deadline of a request that waits for a connection (it does not time out while it waits). */
#define LOADER_NEVER		((uint64_t)-1)

/* A request's states. */
enum loader_state {
	LOADER_READY,
	LOADER_WAITING,
	LOADER_RESOLVING,
	LOADER_CONNECTING,
	LOADER_HANDSHAKE,
	LOADER_SENDING,
	LOADER_RECEIVING,
	LOADER_ENDED
};

/* What a name's lookup came to. */
enum loader_name_state {
	LOADER_NAME_PENDING,
	LOADER_NAME_READY,
	LOADER_NAME_FAILED
};

/*
 * A host and port the loader looks up: in the loader's list (most recently
 * used first) while it is linked.  The state says whether its lookup is
 * under way, answered (addresses, until expires on the loader's clock) or
 * failed.  refs counts the holders: the list while the name is linked, each
 * request that waits for the name or uses its addresses, and each walk of
 * the answers.  The network thread alone touches a name and its
 * references.
 */
struct loader_name {
	struct loader_name *next;
	char host[256];
	char port[16];
	int state;
	int linked;
	unsigned refs;
	struct wb_os_addresses *addresses;
	uint64_t expires;
};

/*
 * A lookup for a resolver's thread: the name it is for, the host and the
 * port; then the answer.  Jobs wait in the loader's queue and answers in
 * its list of results, both under its lock.  A resolver's thread touches
 * the host, the port, the addresses and the status, never the name, which
 * the network thread alone uses when it takes the answer.
 */
struct loader_job {
	struct loader_job *next;
	struct loader_name *name;
	char host[256];
	char port[16];
	struct wb_os_addresses *addresses;
	int status;
};

/*
 * An idle connection of the pool: the place it goes to (its key), its
 * socket and TLS, and since when it has been idle.
 */
struct loader_connection {
	struct loader_connection *next;
	char key[LOADER_KEY_MAX];
	wb_os_socket socket;
	struct net_tls *tls;
	uint64_t idle_since;
};

/*
 * A response of the memory cache: its URL (the key), what it gives back
 * (the Content-Type, the body and the header lines), its ETag, when it was
 * stored or last revalidated, and how long it stays fresh (max-age in seconds, -1 for
 * none; no_cache revalidates it every time).
 *
 * The time is kept twice: stored_at on the loader's monotonic clock, and
 * stored_wall on the wall clock (milliseconds since 1970 UTC, which is
 * what the persistent cache's record keeps).  An entry read from the
 * persistent cache has no meaningful stored_at (the monotonic clock does
 * not span runs), so wall_clock is set and its age is the wall clock's;
 * a revalidation gives it a new stored_at and clears wall_clock.
 */
struct loader_entry {
	struct loader_entry *next;
	char *url;
	struct wb_buffer content_type;
	struct wb_buffer body;
	struct wb_buffer etag;

	/* The header lines kept: those of the response but the ones a cache does not keep. */
	struct wb_buffer headers;
	uint64_t stored_at;
	int64_t stored_wall;
	int wall_clock;
	long max_age;
	int no_cache;
};

/*
 * One request: its number, the URL it asks for now (after the redirects so
 * far), its state and connection (the addresses and the index of the one
 * tried now, the socket,
 * TLS, and what the socket must become ready for; the place it goes to,
 * whether the connection came from the pool and whether a kept connection
 * was replaced already), the request's text and how much of it went, the
 * response's bytes so far and how far they frame it, the cache entry it
 * revalidates (or NULL), when it times out (on the loader's monotonic
 * clock, in milliseconds), and its callback.  error, response and reason
 * (the TLS failure's) are the outcome the callback reads.
 *
 * Who touches what: the caller's thread fills the request and hands it to
 * the network thread through the loader's incoming list; from then on the
 * network thread alone runs it (the state, the connection, cancelled and
 * retired), until it hands it back through the completed list.  The
 * caller's thread alone reads delivered and dropped, and frees the
 * request.  asked_cancel is under the loader's lock.  queue_next links the
 * request in whichever of the incoming, ended and completed lists holds
 * it.  The client it belongs to, the navigation's epoch it was made in and
 * whether it is waited for are fixed when it is made; its links in the
 * client's list of live requests (live_prev, live_next) and finished (it
 * ended, for a waited one) are under the loader's lock; aborted is the
 * client's thread's (what asked_cancel said when the request came back).
 * timing is when its steps happened (the network thread writes it; it is
 * read once the request has ended).  The network thread's own besides:
 * wait_order is the place of the request among those waiting for their
 * place (the order they began to wait in), step_round the round of the
 * loader's last step of it, step_bytes how much of the response that step
 * read, and resume that the step gave way with more to read; name is the
 * name its lookup waits for or whose addresses it connects to (the
 * request's addresses are the name's, borrowed), which the network thread
 * lets go of when the connection is made or the request closes.
 */
struct net_request {
	struct net_loader *loader;
	struct net_loader_client *client;
	struct net_request *live_prev;
	struct net_request *live_next;
	uint64_t epoch;
	int waited;
	int finished;
	int aborted;
	struct net_request *next;
	struct net_request *queue_next;
	uint64_t number;
	int state;
	int cancelled;
	int retired;
	int asked_cancel;
	int delivered;
	int dropped;
	struct net_url url;
	int redirects;
	struct loader_name *name;
	struct wb_os_addresses *addresses;
	size_t address_index;
	size_t address_count;
	wb_os_socket socket;
	struct net_tls *tls;
	unsigned wants;
	char key[LOADER_KEY_MAX];
	int reused;
	int retried;
	struct wb_buffer request;
	size_t sent;
	struct wb_buffer raw;
	struct net_http_framing framing;
	struct loader_entry *validating;
	int revalidated;
	uint64_t deadline;
	uint64_t connect_deadline;
	net_request_done done;
	void *context;
	int error;
	struct net_response response;
	char reason[NET_TLS_REASON_MAX];
	int kind;
	char *method;
	char *headers;
	unsigned char *body;
	size_t body_length;
	int has_body;
	int plain;
	int credentials;
	int cookies_off;
	struct net_timing timing;
	uint64_t wait_order;
	uint64_t step_round;
	size_t step_bytes;
	int resume;
};

/*
 * One client of a loader: the requests it made that are not freed yet
 * (live, live_count), those that ended and wait for its thread (completed
 * to completed_last), whether it was told of them (notified), how many of
 * the network thread's calls of its notify are under way (telling), and
 * whether it closes (closing): all under the loader's lock, with the
 * clients' list (next).  Its thread's own: the notify function and context
 * (fixed when it is opened), how many requests it started that have
 * neither ended to it nor been cancelled (pending), and the epoch its
 * requests are made in.  own says it is the loader's own, which lives in
 * the loader.
 */
struct net_loader_client {
	struct net_loader *loader;
	struct net_loader_client *next;
	struct net_request *live;
	size_t live_count;
	struct net_request *completed;
	struct net_request *completed_last;
	int notified;
	int telling;
	int closing;
	int tell;
	net_loader_notify notify;
	void *notify_context;
	size_t pending;
	uint64_t epoch;
	int own;
};

/*
 * The loader.
 *
 * The network thread's own: the requests it runs (requests), the ones
 * that ended since it last handed them over (ended to ended_last, in the
 * order they ended), the pool of idle connections, the memory cache (most
 * recently used first) with the bytes of its bodies, the next request's
 * number, the next place in the order of the waiting requests (next_wait),
 * the round of the network thread (round), the items of its wait (items,
 * room for items_capacity), and whether net_loader_ring rang since the
 * caller was last told (rang).
 *
 * The names looked up (names, most recently used first, name_count of
 * them) are the network thread's.
 *
 * The resolvers' threads have the queue of jobs (jobs to jobs_last, in the
 * order they were made), the list of answers and resolver_stopping under
 * resolver_lock (resolver_wake tells them a job is there), and ring the
 * answers waker for each answer.
 *
 * Under lock, the clients' threads and the network thread meet: the
 * requests started and not yet taken by the network thread (incoming),
 * whether a cancel was asked of a running request (cancel_asked), the
 * clients (clients, the loader's own first; each with its requests ended
 * and not yet taken), whether net_loader_ring was called since the network
 * thread last looked (rung), and whether the network thread is to stop.
 * changed is broadcast when a client is told of news, a waited request
 * finishes, or a closing client's request or call of its notify ends.
 * Ringing the control waker wakes the network thread from its wait.
 *
 * The thread that made the loader has its own client (own), and sets the
 * cookie jar of the requests (cookies, set before the first request and
 * read by the network thread; the jar has its own lock) and the persistent
 * cache behind the memory cache (disk, set and read the same way; NULL for
 * none, with its own lock).
 */
struct net_loader {
	struct net_request *requests;
	struct net_request *ended;
	struct net_request *ended_last;
	struct loader_connection *idle;
	struct loader_entry *cache;
	size_t cache_bytes;
	uint64_t next_number;
	uint64_t next_wait;
	uint64_t round;
	struct wb_os_poll_item *items;
	size_t items_capacity;
	int rang;
	struct loader_name *names;
	size_t name_count;
	struct wb_thread resolvers[LOADER_RESOLVERS];
	struct wb_mutex resolver_lock;
	struct wb_cond resolver_wake;
	struct loader_job *jobs;
	struct loader_job *jobs_last;
	struct loader_job *answers;
	int resolver_stopping;
	struct wb_os_waker *answers_waker;
	struct wb_thread thread;
	struct wb_mutex lock;
	struct wb_cond changed;
	struct net_request *incoming;
	struct net_request *incoming_last;
	struct net_loader_client *clients;
	size_t client_count;
	int cancel_asked;
	int rung;
	int stopping;
	struct wb_os_waker *control;
	struct net_loader_client own;
	struct net_cookie_jar *cookies;
	struct net_cache *disk;
};

static uint64_t loader_clock(void);
static int loader_client_dispatch(struct net_loader_client *client, uint64_t deadline, net_loader_unit_begin begin, net_loader_unit_end end, void *context);
static void loader_poke(struct net_loader *loader);
static void loader_release(struct net_loader *loader);
static void loader_free_queue(struct net_request *queue);
static void loader_forget(struct net_request *request);
static int loader_start(struct net_loader_client *client, const char *url, int kind, const struct net_send *send, int waited, net_request_done done, void *context, struct net_request **request);
static void loader_abort_marked(struct net_request *request);
static void loader_unlink_live(struct net_request *request);
static int loader_locks(struct net_loader *loader);
static void loader_locks_release(struct net_loader *loader);
static void loader_resolver(void *argument);
static void loader_name_put(struct loader_name *name);
static void loader_name_unlink(struct net_loader *loader, struct loader_name *name);
static struct loader_name *loader_name_find(struct net_loader *loader, const char *host, const char *port, uint64_t now);
static struct loader_name *loader_name_add(struct net_loader *loader, const char *host, const char *port);
static void loader_name_release(struct net_request *request);
static void loader_names_expire(struct net_loader *loader, uint64_t now);
static int loader_resolved(struct net_request *request);
static void loader_run(void *argument);
static void loader_ready(struct net_loader *loader, size_t count);
static int loader_intake(struct net_loader *loader);
static void loader_tick(struct net_loader *loader);
static void loader_publish(struct net_loader *loader);
static size_t loader_gather(struct net_loader *loader, int *timeout);
static int loader_timeout(const struct net_loader *loader);
static int loader_begin(struct net_request *request);
static int loader_replay(struct net_request *request);
static struct net_cache *loader_disk(const struct net_loader *loader);
static void loader_answers(struct net_loader *loader);
static void loader_step(struct net_request *request);
static int loader_connect(struct net_request *request);
static int loader_connect_next(struct net_request *request);
static int loader_connected(struct net_request *request);
static int loader_handshake(struct net_request *request);
static int loader_send(struct net_request *request);
static int loader_receive(struct net_request *request);
static int loader_finish(struct net_request *request);
static void loader_close(struct net_request *request);
static void loader_end(struct net_request *request, int error);
static void loader_retire(struct net_request *request);
static void loader_reap(struct net_loader *loader);
static void loader_free(struct net_request *request);
static int loader_prepare(struct net_request *request);
static int loader_retry(struct net_request *request);
static int loader_active(const struct net_loader *loader, const char *key);
static size_t loader_connections(const struct net_loader *loader, const struct net_request *except);
static void loader_release_place(struct net_loader *loader, const char *key);
static void loader_keep(struct net_request *request);
static void loader_expire_idle(struct net_loader *loader, uint64_t now);
static struct loader_entry *loader_cache_find(struct net_loader *loader, const char *url);
static int loader_cache_fresh(const struct loader_entry *entry, uint64_t now);
static int loader_cache_answer(struct net_request *request, const struct loader_entry *entry);
static void loader_cache_store(struct net_request *request);
static void loader_cache_free(struct net_loader *loader, struct loader_entry *entry);
static struct loader_entry *loader_cache_insert(struct net_loader *loader, const char *url, const struct wb_storage_cache_entry *record);
static struct loader_entry *loader_cache_load(struct net_loader *loader, const char *url);
static void loader_cache_persist(struct net_loader *loader, const struct loader_entry *entry);
static size_t loader_entry_bytes(const struct loader_entry *entry);
static void loader_cache_trim(struct net_loader *loader, const struct loader_entry *keep);
static size_t loader_header_next(const unsigned char *data, size_t length, size_t at, size_t *name_length);
static int loader_header_named(const unsigned char *name, size_t length, const char *const *names, size_t count, const char *const *prefixes, size_t prefix_count);
static int loader_headers_keep(const struct wb_buffer *headers, struct wb_buffer *kept);
static int loader_headers_merge(const struct wb_buffer *stored, const struct wb_buffer *fresh, struct wb_buffer *merged, int *cache_control);
static int64_t loader_wall(void);

/*
 * Makes a loader and starts its resolvers' threads and its network thread.
 * notify (which may be NULL) is called with context from the network
 * thread when there is news for net_loader_dispatch: once, until the
 * caller has run net_loader_dispatch.
 */
int
net_loader_create(
	net_loader_notify notify,
	void *context,
	struct net_loader **loader)
{
	struct net_loader *made;
	size_t index;
	int status;

	/* The loader, with no waker yet. */
	*loader = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->next_number = 1;

	/* Its own client, for the thread that makes it. */
	made->own.loader = made;
	made->own.notify = notify;
	made->own.notify_context = context;
	made->own.own = 1;
	made->clients = &made->own;
	made->client_count = 1;

	/* Its locks and conditions (the caller's timed waits measure the time on the monotonic clock themselves). */
	status = loader_locks(made);
	if (status != 0) {
		free(made);
		return status;
	}

	/* The items of the network thread's wait, with room for some connections. */
	made->items_capacity = 2U + LOADER_PER_HOST * 4U;
	made->items = calloc(made->items_capacity, sizeof(*made->items));
	if (made->items == NULL) {
		loader_release(made);
		return ENOMEM;
	}

	/* The waker the resolver's answers are signalled through. */
	status = wb_os_waker_open(&made->answers_waker);
	if (status != 0) {
		loader_release(made);
		return status;
	}

	/* The control waker that wakes the network thread. */
	status = wb_os_waker_open(&made->control);
	if (status != 0) {
		loader_release(made);
		return status;
	}

	/* The resolvers' threads. */
	for (index = 0; index < LOADER_RESOLVERS; index++) {
		status = wb_thread_start("browser-resolve", 0, loader_resolver, made, &made->resolvers[index]);
		if (status != 0) {
			loader_release(made);
			return status;
		}
	}

	/* It runs, and the network thread starts. */
	status = wb_thread_start("browser-net", 0, loader_run, made, &made->thread);
	if (status != 0) {
		loader_release(made);
		return status;
	}

	/* Succeeded: the loader takes requests. */
	*loader = made;
	return 0;
}

/*
 * Ends a loader: its threads are stopped, and its requests are dropped
 * without their callbacks.  notify is not called once this returns.
 */
void
net_loader_destroy(
	struct net_loader *loader)
{
	/* Nothing to end. */
	if (loader == NULL)
		return;

	/* The threads, then everything they held. */
	loader_release(loader);
}

/*
 * Gives a loader the cookie jar its requests send and keep the cookies
 * of (NULL, as a new loader has, for none).  Called before the loader's
 * first request: the network thread reads it once the request has
 * reached it under the loader's lock.  The jar outlives the loader.
 */
void
net_loader_set_cookies(
	struct net_loader *loader,
	struct net_cookie_jar *jar)
{
	/* The jar of every request from now on. */
	loader->cookies = jar;
}

/*
 * Gives a loader the persistent cache behind its memory cache (NULL, as a
 * new loader has, for none).  Called before the loader's first request,
 * as net_loader_set_cookies is.  The cache outlives the loader.
 */
void
net_loader_set_cache(
	struct net_loader *loader,
	struct net_cache *cache)
{
	/* The cache of every request from now on. */
	loader->disk = cache;
}

/*
 * Starts a GET of an http or https URL; done is called with context when
 * it ends (well or not), from net_loader_dispatch.  *request (which may be
 * NULL) is the request, for cancelling it before then.
 */
int
net_loader_fetch(
	struct net_loader *loader,
	const char *url,
	net_request_done done,
	void *context,
	struct net_request **request)
{
	return net_loader_fetch_kind(loader, url, NET_FETCH_DOCUMENT, done, context, request);
}

/* The same for a kind of fetch (NET_FETCH_*), which decides the Accept header. */
int
net_loader_fetch_kind(
	struct net_loader *loader,
	const char *url,
	int kind,
	net_request_done done,
	void *context,
	struct net_request **request)
{
	return net_loader_send(loader, url, kind, NULL, done, context, request);
}

/*
 * Starts a request with a method, header lines and a body (send; NULL is
 * a plain GET).  Only a plain GET is answered from or kept in the cache,
 * and a redirect of a POST becomes a GET as a browser's does.  A request
 * that cannot even start fails here; one that fails later ends with its
 * error through its callback.  The request is the loader's own client's.
 */
int
net_loader_send(
	struct net_loader *loader,
	const char *url,
	int kind,
	const struct net_send *send,
	net_request_done done,
	void *context,
	struct net_request **request)
{
	int error;

	/* A request of the loader's own client. */
	error = net_loader_client_send(&loader->own, url, kind, send, done, context, request);
	return error;
}

/*
 * Starts a request of a client as net_loader_send does, from the client's
 * thread; its callback runs from the client's dispatch.
 */
int
net_loader_client_send(
	struct net_loader_client *client,
	const char *url,
	int kind,
	const struct net_send *send,
	net_request_done done,
	void *context,
	struct net_request **request)
{
	int error;

	/* A request called back. */
	error = loader_start(client, url, kind, send, 0, done, context, request);
	return error;
}

/*
 * Starts a request of a client that its thread waits for
 * (net_request_wait) instead of being called back, then reads and lets go
 * (net_request_release).  Returns 0 with the request, or the error of a
 * request that cannot even start.
 */
int
net_loader_client_start_waited(
	struct net_loader_client *client,
	const char *url,
	int kind,
	const struct net_send *send,
	struct net_request **request)
{
	int error;

	/* A request waited for. */
	error = loader_start(client, url, kind, send, 1, NULL, NULL, request);
	return error;
}

/* Makes a request of a client (called back, or waited for) and hands it to the network thread. */
static int
loader_start(
	struct net_loader_client *client,
	const char *url,
	int kind,
	const struct net_send *send,
	int waited,
	net_request_done done,
	void *context,
	struct net_request **request)
{
	struct net_loader *loader;
	struct net_request *made;
	int is_web;
	int error;

	/* The request. */
	loader = client->loader;
	if (request != NULL)
		*request = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->loader = loader;
	made->client = client;
	made->epoch = client->epoch;
	made->waited = waited;
	made->socket = WB_OS_SOCKET_NONE;
	made->kind = kind;
	made->done = done;
	made->context = context;
	made->plain = 1;
	wb_buffer_init(&made->request);
	wb_buffer_init(&made->raw);
	net_response_init(&made->response);

	/* What a script added: the method, the header lines and the body, copied. */
	if (send != NULL) {
		made->plain = (send->method == NULL || strcmp(send->method, "GET") == 0) && send->headers == NULL && send->body == NULL
		    && send->credentials != NET_CREDENTIALS_OMIT;
		made->credentials = send->credentials;
		made->cookies_off = send->credentials == NET_CREDENTIALS_OMIT;
		if (send->method != NULL)
			made->method = strdup(send->method);
		if (send->headers != NULL)
			made->headers = strdup(send->headers);
		if (send->body != NULL && send->body_length > 0) {
			made->body = malloc(send->body_length);
			if (made->body != NULL) {
				memcpy(made->body, send->body, send->body_length);
				made->body_length = send->body_length;
			}
		}

		/* A copy that could not be made fails the request. */
		if ((send->method != NULL && made->method == NULL) || (send->headers != NULL && made->headers == NULL)
		    || (send->body != NULL && send->body_length > 0 && made->body == NULL)) {
			loader_free(made);
			return ENOMEM;
		}

		/* Whether a body was given, even an empty one. */
		made->has_body = send->body != NULL;
	}

	/* Its URL, which must be http or https. */
	error = net_url_parse(url, strlen(url), NULL, &made->url);
	if (error != 0) {
		loader_free(made);
		return error;
	}

	/* Only http and https are fetched. */
	is_web = net_http_is_web(made->url.scheme);
	if (!is_web) {
		loader_free(made);
		return EPROTONOSUPPORT;
	}

	/* Handed to the network thread, which begins it, and one of the client's live requests. */
	wb_mutex_lock(&loader->lock);

	if (loader->incoming_last != NULL)
		loader->incoming_last->queue_next = made;
	else
		loader->incoming = made;
	loader->incoming_last = made;
	made->live_next = client->live;
	if (client->live != NULL)
		client->live->live_prev = made;
	client->live = made;
	client->live_count++;

	wb_mutex_unlock(&loader->lock);

	/* The network thread wakes to take it. */
	loader_poke(loader);

	/* Succeeded: the request runs, and counts until it ends or is cancelled. */
	client->pending++;
	if (request != NULL)
		*request = made;
	return 0;
}

/*
 * Cancels a request: its callback is not called, and it is freed once the
 * network thread has closed its connection (or after the callback that
 * cancels it returns).
 */
void
net_request_cancel(
	struct net_request *request)
{
	struct net_loader *loader;

	/* Nothing to cancel. */
	if (request == NULL)
		return;

	/* A request whose callback runs now is freed when it returns. */
	if (request->delivered)
		return;

	/* A request cancelled already. */
	if (request->dropped)
		return;

	/* Its callback will not be called, and it no longer counts. */
	loader = request->loader;
	request->dropped = 1;
	request->client->pending--;

	/* The network thread is asked to close its connection and hand it back. */
	wb_mutex_lock(&loader->lock);

	request->asked_cancel = 1;
	loader->cancel_asked = 1;

	wb_mutex_unlock(&loader->lock);

	/* The network thread wakes to do so. */
	loader_poke(loader);
}

/* Tells how a request ended: 0, or an errno value (EPROTO for TLS, whose reason net_request_reason gives). */
int
net_request_error(
	const struct net_request *request)
{
	/* The request's outcome. */
	return request->error;
}

/*
 * Copies when the steps of a request happened.
 *
 * The times are the network thread's, written as the request goes on; a
 * request that has ended (in its callback, or after it was waited for) has
 * all it will have.
 */
void
net_request_timing(
	const struct net_request *request,
	struct net_timing *timing)
{
	/* The request's times, all at once. */
	*timing = request->timing;
}

/* Gives a request's response (its final URL, status, Content-Type and body), valid in its callback. */
const struct net_response *
net_request_response(
	const struct net_request *request)
{
	/* The response the request read. */
	return &request->response;
}

/* Tells why a request failed over TLS ("" when it did not), valid in its callback. */
const char *
net_request_reason(
	const struct net_request *request)
{
	/* The reason the network thread kept. */
	return request->reason;
}

/*
 * Moves a request's response (and the reason of a TLS failure) to the
 * caller's, which then owns its buffers; the request keeps an empty one.
 * For the thread of the request's client, after it ended.
 */
void
net_request_take_response(
	struct net_request *request,
	struct net_response *response)
{
	/* The response with its buffers, then the request's emptied. */
	*response = request->response;
	snprintf(response->reason, sizeof(response->reason), "%s", request->reason);
	net_response_init(&request->response);
}

/*
 * Waits for a request made to be waited for until it finished (ended, or
 * came back aborted), from its client's thread.  Returns how it ended (0,
 * an errno value, ECANCELED for an abort); its response and reason are
 * then read as a called-back request's are.
 */
int
net_request_wait(
	struct net_request *request)
{
	struct net_loader *loader;
	int error;

	/* The network thread marks it finished and wakes every waiter. */
	loader = request->loader;
	wb_mutex_lock(&loader->lock);

	while (!request->finished)
		wb_cond_wait(&loader->changed, &loader->lock);
	error = request->error;

	wb_mutex_unlock(&loader->lock);

	/* How it ended. */
	return error;
}

/*
 * Lets go of a request that was waited for (after net_request_wait), from
 * its client's thread.
 */
void
net_request_release(
	struct net_request *request)
{
	/* Nothing to let go. */
	if (request == NULL)
		return;

	/* It no longer counts, leaves the client's live requests, and is freed. */
	request->client->pending--;
	loader_forget(request);
	loader_free(request);
}

/*
 * Aborts a request from any thread: the network thread closes its
 * connection and hands it back; a waited one finishes with ECANCELED, a
 * called-back one is let go without its callback.  A request that already
 * finished is left as it is.
 */
void
net_request_abort(
	struct net_request *request)
{
	struct net_loader *loader;

	/* The mark, under the lock the network thread reads it under. */
	loader = request->loader;
	wb_mutex_lock(&loader->lock);

	loader_abort_marked(request);

	wb_mutex_unlock(&loader->lock);

	/* The network thread wakes to close it. */
	loader_poke(loader);
}

/*
 * Opens a client of a loader for a thread other than the loader's: its
 * requests' callbacks run from its own dispatch, and notify (which may be
 * NULL) is called with context from the network thread when it has news
 * (once, until its thread has dispatched).  Returns 0, ENOMEM, or EAGAIN
 * (LOADER_CLIENTS_MAX clients are open).
 */
int
net_loader_client_open(
	struct net_loader *loader,
	net_loader_notify notify,
	void *context,
	struct net_loader_client **client)
{
	struct net_loader_client *made;
	int full;

	/* The client. */
	*client = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->loader = loader;
	made->notify = notify;
	made->notify_context = context;

	/* One of the loader's clients, unless it has as many as it keeps. */
	full = 0;
	wb_mutex_lock(&loader->lock);

	if (loader->client_count >= LOADER_CLIENTS_MAX) {
		full = 1;
	} else {
		made->next = loader->clients;
		loader->clients = made;
		loader->client_count++;
	}

	wb_mutex_unlock(&loader->lock);

	/* A loader with no room for it. */
	if (full) {
		free(made);
		return EAGAIN;
	}

	/* Succeeded: the client takes requests. */
	*client = made;
	return 0;
}

/*
 * Closes a client from its thread: its requests are aborted and let go
 * (their callbacks are not called), and it is freed once the network
 * thread has handed every one back and is not telling it of news.  Its
 * waited requests must have been released.  The loader's own client is
 * not closed this way (net_loader_destroy ends it).
 */
void
net_loader_client_close(
	struct net_loader_client *client)
{
	struct net_loader_client **link;
	struct net_loader *loader;
	struct net_request *request;
	struct net_request *taken;

	/* Nothing to close, or the loader's own. */
	if (client == NULL || client->own)
		return;

	/* Closing: every live request aborted, and the ended ones taken. */
	loader = client->loader;
	wb_mutex_lock(&loader->lock);

	client->closing = 1;
	for (request = client->live; request != NULL; request = request->live_next)
		loader_abort_marked(request);
	taken = client->completed;
	client->completed = NULL;
	client->completed_last = NULL;

	wb_mutex_unlock(&loader->lock);

	/* The network thread wakes to close their connections. */
	loader_poke(loader);

	/* The ended ones go now. */
	while (taken != NULL) {
		request = taken;
		taken = request->queue_next;
		loader_forget(request);
		loader_free(request);
	}

	/* The rest go as the network thread hands them back; then the client leaves the loader. */
	wb_mutex_lock(&loader->lock);

	while (client->live_count != 0 || client->telling != 0)
		wb_cond_wait(&loader->changed, &loader->lock);
	for (link = &loader->clients; *link != NULL; link = &(*link)->next) {
		if (*link == client) {
			*link = client->next;
			break;
		}
	}

	/* The client is gone. */
	loader->client_count--;

	wb_mutex_unlock(&loader->lock);

	/* The client. */
	free(client);
}

/*
 * Reports the loader's own client (the thread that made the loader).
 */
struct net_loader_client *
net_loader_own_client(
	struct net_loader *loader)
{
	/* The client inside the loader. */
	return &loader->own;
}

/*
 * Sets the epoch a client's requests are made in from now on (its
 * thread's navigation number); net_loader_client_abort_before aborts by it.
 */
void
net_loader_client_set_epoch(
	struct net_loader_client *client,
	uint64_t epoch)
{
	/* The epoch of the next requests. */
	client->epoch = epoch;
}

/*
 * Aborts, from any thread, every live request of a client made in an
 * epoch before the one given (the navigations before the current one);
 * the requests of that epoch and after are left.
 */
void
net_loader_client_abort_before(
	struct net_loader_client *client,
	uint64_t epoch)
{
	struct net_loader *loader;
	struct net_request *request;

	/* The marks, under the lock. */
	loader = client->loader;
	wb_mutex_lock(&loader->lock);

	for (request = client->live; request != NULL; request = request->live_next) {
		if (request->epoch < epoch)
			loader_abort_marked(request);
	}

	wb_mutex_unlock(&loader->lock);

	/* The network thread wakes to close them. */
	loader_poke(loader);
}

/*
 * Aborts, from any thread, every live request of a client that its thread
 * waits for (a synchronous XMLHttpRequest, a parser's script): the waiter
 * wakes with ECANCELED.  The requests called back are left, since their
 * holders free them through their callbacks.
 */
void
net_loader_client_abort_waited(
	struct net_loader_client *client)
{
	struct net_loader *loader;
	struct net_request *request;

	/* The marks, under the lock. */
	loader = client->loader;
	wb_mutex_lock(&loader->lock);

	for (request = client->live; request != NULL; request = request->live_next) {
		if (request->waited)
			loader_abort_marked(request);
	}

	wb_mutex_unlock(&loader->lock);

	/* The network thread wakes to close them. */
	loader_poke(loader);
}

/*
 * Tells how many requests of the loader's own client were started that
 * have neither ended to their callbacks nor been cancelled.
 */
size_t
net_loader_pending(
	const struct net_loader *loader)
{
	/* The own client's count. */
	return loader->own.pending;
}

/*
 * Tells how many requests of a client were started that have neither
 * ended to it nor been cancelled (its thread's count).
 */
size_t
net_loader_client_pending(
	const struct net_loader_client *client)
{
	/* The client's count. */
	return client->pending;
}

/*
 * Waits until the network thread has news for net_loader_dispatch, or for
 * a number of milliseconds at most (-1: until there is news).  For a
 * caller without a notify function (the headless modes).
 */
void
net_loader_wait(
	struct net_loader *loader,
	int timeout)
{
	/* The own client's wait. */
	net_loader_client_wait(&loader->own, timeout);
}

/*
 * Waits until the network thread has news for a client's dispatch, or
 * for a number of milliseconds at most (-1: until there is news).
 */
void
net_loader_client_wait(
	struct net_loader_client *client,
	int timeout)
{
	struct net_loader *loader;
	uint64_t end;
	uint64_t now;
	uint64_t left;
	uint32_t milliseconds;

	/* The end of the wait on the monotonic clock. */
	loader = client->loader;
	end = 0;
	if (timeout > 0)
		end = wb_os_monotonic_ns() + (uint64_t)timeout * 1000000U;

	/* Until the network thread tells of news, or the time is up. */
	wb_mutex_lock(&loader->lock);

	/* Each wake of the condition, until there is news or the time is up. */
	while (!client->notified) {
		if (timeout < 0) {
			wb_cond_wait(&loader->changed, &loader->lock);
			continue;
		}

		/* The time left, measured again on the monotonic clock after each wake. */
		now = wb_os_monotonic_ns();
		if (timeout == 0 || now >= end)
			break;
		left = end - now;

		/* The wait for the time left, in whole milliseconds rounded up so that a short wait still sleeps. */
		milliseconds = (uint32_t)(left / 1000000U);
		if (left % 1000000U != 0)
			milliseconds++;
		(void)wb_cond_wait_for(&loader->changed, &loader->lock, milliseconds);
	}

	wb_mutex_unlock(&loader->lock);
}

/*
 * Takes the network thread's news: each request that ended (cancelled
 * ones aside) has its callback called, in the order they ended, then is
 * freed.  The callbacks may start and cancel requests.  The next news
 * calls notify again.
 */
void
net_loader_dispatch(
	struct net_loader *loader)
{
	/* All of them, however long their callbacks take. */
	(void)net_loader_client_dispatch_until(&loader->own, UINT64_MAX);
}

/*
 * Does what net_loader_dispatch does until the monotonic clock
 * (wb_os_monotonic_ns) reaches a deadline: a callback that ends after it
 * is the last one called, and the requests after it stay, in their order,
 * for the next call.  Returns whether some stay.
 */
int
net_loader_dispatch_until(
	struct net_loader *loader,
	uint64_t deadline)
{
	int left;

	/* The own client's dispatch. */
	left = net_loader_client_dispatch_until(&loader->own, deadline);
	return left;
}

/*
 * Does what net_loader_dispatch_until does, with each callback between a
 * call of begin and a call of end (the caller's unit of work; the pointer
 * begin returned is what end takes).
 */
int
net_loader_dispatch_until_units(
	struct net_loader *loader,
	uint64_t deadline,
	net_loader_unit_begin begin,
	net_loader_unit_end end,
	void *context)
{
	int left;

	/* The own client's dispatch, with the units. */
	left = loader_client_dispatch(&loader->own, deadline, begin, end, context);
	return left;
}

/*
 * Does a client's dispatch, from its thread, until a deadline, as
 * net_loader_dispatch_until does.  A request aborted (by any thread) is
 * let go without its callback.
 */
int
net_loader_client_dispatch_until(
	struct net_loader_client *client,
	uint64_t deadline)
{
	int left;

	/* No units. */
	left = loader_client_dispatch(client, deadline, NULL, NULL, NULL);
	return left;
}

/*
 * Tells the caller of news of its own (a media engine's state changed or
 * a picture came): the network thread wakes and tells the caller as it
 * tells of an ended request (notify, or a wake of net_loader_wait).  Any
 * thread may call it; it takes only the loader's lock.
 */
void
net_loader_ring(
	struct net_loader *loader)
{
	/* The mark the network thread takes at its next round. */
	wb_mutex_lock(&loader->lock);

	loader->rung = 1;

	wb_mutex_unlock(&loader->lock);

	/* The network thread wakes to take it. */
	loader_poke(loader);
}

/*
 * Tells whether a location is one the loader fetches (an http or https
 * URL).
 */
int
net_loader_takes(
	const char *location)
{
	int differs;

	/* http: and https: URLs. */
	differs = strncmp(location, "http://", 7);
	if (differs == 0)
		return 1;
	differs = strncmp(location, "https://", 8);
	if (differs == 0)
		return 1;

	/* Paths and other schemes are read at once. */
	return 0;
}

/* Reads the loader's monotonic clock, in milliseconds. */
static uint64_t
loader_clock(void)
{
	/* The monotonic clock. */
	return wb_os_monotonic_ns() / 1000000U;
}

/* A resolver's thread: each job's lookup, answered through the list and the waker, until the loader stops. */
static void
loader_resolver(
	void *argument)
{
	struct net_loader *loader;
	struct loader_job *job;

	/* The loader the thread looks names up for. */
	loader = argument;

	/* Each job, as they come. */
	for (;;) {
		/* The next job, waited for. */
		wb_mutex_lock(&loader->resolver_lock);

		/* Waits until a lookup job arrives or shutdown releases the resolver. */
		while (loader->jobs == NULL && !loader->resolver_stopping)
			wb_cond_wait(&loader->resolver_wake, &loader->resolver_lock);
		job = loader->jobs;
		if (job != NULL) {
			loader->jobs = job->next;
			if (loader->jobs == NULL)
				loader->jobs_last = NULL;
		}

		wb_mutex_unlock(&loader->resolver_lock);

		/* A loader that stops ends the thread. */
		if (job == NULL)
			break;

		/* The lookup, which may take long. */
		job->addresses = NULL;
		job->status = wb_os_resolve(job->host, job->port, &job->addresses);

		/* The answer, then the waker rung to wake the network thread. */
		wb_mutex_lock(&loader->resolver_lock);

		job->next = loader->answers;
		loader->answers = job;

		wb_mutex_unlock(&loader->resolver_lock);

		/* The ring. */
		wb_os_waker_ring(loader->answers_waker);
	}
}

/* Wakes the network thread from its wait (a ring before the last is drained adds nothing). */
static void
loader_poke(
	struct net_loader *loader)
{
	/* The control waker. */
	wb_os_waker_ring(loader->control);
}

/*
 * Stops the loader's threads (those that started) and frees everything it
 * holds: the requests in every list, the jobs and answers, the idle
 * connections, the names, the cache, the wakers and the loader.
 */
static void
loader_release(
	struct net_loader *loader)
{
	struct net_loader_client *client;
	struct net_request *request;
	struct loader_job *job;
	size_t index;

	/* The network thread, told to stop; it ends after its round. */
	wb_mutex_lock(&loader->lock);

	loader->stopping = 1;

	wb_mutex_unlock(&loader->lock);

	/* Woken from its wait, then waited for (a thread that never started is passed over). */
	if (loader->thread.handle != NULL)
		loader_poke(loader);
	wb_thread_join(&loader->thread);

	/* The resolvers' threads, told to stop. */
	wb_mutex_lock(&loader->resolver_lock);

	loader->resolver_stopping = 1;
	wb_cond_broadcast(&loader->resolver_wake);

	wb_mutex_unlock(&loader->resolver_lock);

	/* They end after their current lookups (a thread that never started is passed over). */
	for (index = 0; index < LOADER_RESOLVERS; index++)
		wb_thread_join(&loader->resolvers[index]);

	/* The requests the network thread ran. */
	while (loader->requests != NULL) {
		request = loader->requests;
		loader->requests = request->next;
		loader_free(request);
	}

	/* Those it ended and did not hand over, those it did not take, and those the clients did not take. */
	loader_free_queue(loader->ended);
	loader_free_queue(loader->incoming);
	while (loader->clients != NULL) {
		client = loader->clients;
		loader->clients = client->next;
		loader_free_queue(client->completed);
		if (!client->own)
			free(client);
	}

	/* The jobs and answers left. */
	while (loader->jobs != NULL) {
		job = loader->jobs;
		loader->jobs = job->next;
		free(job);
	}
	loader->jobs_last = NULL;

	/* The answers nobody took. */
	while (loader->answers != NULL) {
		job = loader->answers;
		loader->answers = job->next;
		wb_os_addresses_free(job->addresses);
		free(job);
	}

	/* The idle connections. */
	loader_expire_idle(loader, LOADER_NEVER);

	/* The names (no request holds one any more). */
	while (loader->names != NULL)
		loader_name_unlink(loader, loader->names);

	/* The cache. */
	while (loader->cache != NULL)
		loader_cache_free(loader, loader->cache);

	/* The wakers that were made. */
	wb_os_waker_close(loader->answers_waker);
	wb_os_waker_close(loader->control);

	/* The locks, the wait's items, then the loader. */
	loader_locks_release(loader);
	free(loader->items);
	free(loader);
}

/* Makes the loader's locks and conditions; on failure none is left. */
static int
loader_locks(
	struct net_loader *loader)
{
	int error;

	/* The resolver's lock and the condition its jobs come by. */
	error = wb_mutex_init(&loader->resolver_lock);
	if (error == 0)
		error = wb_cond_init(&loader->resolver_wake);

	/* The loader's lock and the condition its news comes by. */
	if (error == 0)
		error = wb_mutex_init(&loader->lock);
	if (error == 0)
		error = wb_cond_init(&loader->changed);

	/* A failure lets go of those made. */
	if (error != 0) {
		loader_locks_release(loader);
		return error;
	}

	/* Succeeded: the locks are made. */
	return 0;
}

/* Lets go of the loader's locks and conditions (those never made are passed over). */
static void
loader_locks_release(
	struct net_loader *loader)
{
	/* The resolver's, then the loader's. */
	wb_cond_destroy(&loader->resolver_wake);
	wb_mutex_destroy(&loader->resolver_lock);
	wb_cond_destroy(&loader->changed);
	wb_mutex_destroy(&loader->lock);
}

/* Frees the requests of a list linked by queue_next. */
static void
loader_free_queue(
	struct net_request *queue)
{
	struct net_request *request;

	/* Each request of the list. */
	while (queue != NULL) {
		request = queue;
		queue = request->queue_next;
		loader_free(request);
	}
}

/*
 * The network thread: rounds of what became ready, what the caller asked,
 * the cache's answers and the time outs, the ended requests handed over,
 * and a wait on the wakers and the connections, until the loader stops.
 */
static void
loader_run(
	void *argument)
{
	struct net_loader *loader;
	size_t count;
	size_t ready;
	int timeout;
	int status;
	int stop;

	/* The loader the thread runs, and nothing waited on yet. */
	loader = argument;
	count = 0;

	/* Each round, until the loader stops. */
	for (;;) {
		/* What the last wait found ready: the resolver's answers, the connections. */
		loader_ready(loader, count);

		/* What the caller asked meanwhile: new requests, cancels, or the end. */
		stop = loader_intake(loader);
		if (stop)
			break;

		/* The cache's answers, the idle connections kept too long, the requests out of time. */
		loader_tick(loader);

		/* The ended requests go to the caller, who is told. */
		loader_publish(loader);

		/* The wait for the next thing to happen. */
		count = loader_gather(loader, &timeout);
		status = wb_os_poll(loader->items, count, timeout, &ready);
		if (status != 0)
			count = 0;
	}

	/* The ended requests leave the list; net_loader_destroy frees every request. */
	loader_reap(loader);
}

/*
 * Takes what the last wait found ready (the first count items): the
 * control waker drained, the resolver's answers, and the next steps of
 * each ready connection.
 */
static void
loader_ready(
	struct net_loader *loader,
	size_t count)
{
	struct net_request *request;
	size_t index;

	/* The control waker's bytes; what the caller asked is read under the lock. */
	wb_os_waker_drain(loader->control);

	/* The resolver's answers. */
	loader_answers(loader);

	/* A new round: a request steps once in it. */
	loader->round++;

	/* The requests that gave way at the last round read on first (they did not wait for their socket). */
	for (request = loader->requests; request != NULL; request = request->next) {
		if (request->cancelled || !request->resume || request->state == LOADER_ENDED)
			continue;
		loader_step(request);
	}

	/* Each ready connection takes its next steps (not a request that stepped already in this round). */
	for (index = 2U; index < count; index++) {
		if (loader->items[index].found == 0)
			continue;

		/* The request whose connection it is. */
		for (request = loader->requests; request != NULL; request = request->next) {
			if (request->cancelled || request->socket != loader->items[index].socket)
				continue;
			if (request->step_round != loader->round)
				loader_step(request);
			break;
		}
	}
}

/*
 * Takes what the caller asked: the requests it started (begun, or ended
 * at once when cancelled already) and the cancels of running requests
 * (their connections closed).  Returns nonzero when the loader stops.
 */
static int
loader_intake(
	struct net_loader *loader)
{
	struct net_request *taken;
	struct net_request *request;
	int error;
	int stop;

	/* The new requests and the cancels, marked while the caller cannot change them. */
	wb_mutex_lock(&loader->lock);

	taken = loader->incoming;
	loader->incoming = NULL;
	loader->incoming_last = NULL;

	/* A new request may have been cancelled already. */
	for (request = taken; request != NULL; request = request->queue_next)
		request->cancelled = request->asked_cancel;

	/* The running requests whose cancel was asked. */
	if (loader->cancel_asked) {
		for (request = loader->requests; request != NULL; request = request->next) {
			if (request->asked_cancel)
				request->cancelled = 1;
		}

		/* Marks the asks as seen. */
		loader->cancel_asked = 0;
	}

	/* Whether net_loader_ring rang: the caller is told at this round. */
	if (loader->rung) {
		loader->rang = 1;
		loader->rung = 0;
	}

	/* Whether the caller ends the loader. */
	stop = loader->stopping;

	wb_mutex_unlock(&loader->lock);

	/* Each running request cancelled now: its connection closed, its place given up, and back to the caller. */
	for (request = loader->requests; request != NULL; request = request->next) {
		if (!request->cancelled || request->retired)
			continue;
		loader_close(request);
		loader_release_place(loader, request->key);
		loader_retire(request);
	}

	/* Each new request joins the list; it begins unless it was cancelled or the loader stops. */
	while (taken != NULL) {
		request = taken;
		taken = request->queue_next;
		request->queue_next = NULL;
		request->number = loader->next_number;
		loader->next_number++;
		request->next = loader->requests;
		loader->requests = request;

		/* A loader that stops begins nothing. */
		if (stop)
			continue;

		/* One cancelled before it began goes back at once. */
		if (request->cancelled) {
			loader_retire(request);
			continue;
		}

		/* Its lookup, its connection or the cache's answer; one that cannot begin ends. */
		error = loader_begin(request);
		if (error != 0)
			loader_end(request, error);
	}

	/* Whether the loader stops. */
	return stop;
}

/*
 * Ends the requests the cache answered, closes the idle connections kept
 * too long, and ends the requests that made no progress in time.
 */
static void
loader_tick(
	struct net_loader *loader)
{
	struct net_request *request;
	uint64_t now;
	int error;

	/* The requests the cache answered. */
	now = loader_clock();
	for (request = loader->requests; request != NULL; request = request->next) {
		if (!request->cancelled && request->state == LOADER_READY)
			loader_end(request, 0);
	}

	/* The idle connections kept too long, and the names whose addresses are old. */
	loader_expire_idle(loader, now);
	loader_names_expire(loader, now);

	/* The requests that made no progress in time. */
	for (request = loader->requests; request != NULL; request = request->next) {
		if (request->cancelled || request->state == LOADER_ENDED || request->state == LOADER_WAITING)
			continue;
		if (now < request->deadline)
			continue;

		/* A silent connection gives way to the next address; the last one's silence, or all together, ends the request. */
		if (request->state == LOADER_CONNECTING && now < request->connect_deadline &&
		    request->address_index + 1U < request->address_count) {
			error = loader_connect_next(request);
			if (error != 0)
				loader_end(request, error);
			continue;
		}
		loader_end(request, ETIMEDOUT);
	}
}

/*
 * Hands the requests that ended (in the order they ended) to the caller,
 * and tells the caller of them or of a ring of net_loader_ring: its
 * notify is called once until it runs net_loader_dispatch, and a caller
 * waiting in net_loader_wait wakes.
 */
static void
loader_publish(
	struct net_loader *loader)
{
	struct net_loader_client *told[LOADER_CLIENTS_MAX];
	struct net_loader_client *client;
	struct net_request *request;
	struct net_request *ended;
	struct net_request *gone;
	size_t told_count;
	size_t index;

	/* The ended requests leave the network thread's list. */
	loader_reap(loader);

	/* Nothing ended and nothing rang: nothing to tell. */
	if (loader->ended == NULL && !loader->rang)
		return;

	/* Each ended request to its client, and the clients to tell. */
	gone = NULL;
	told_count = 0;
	ended = loader->ended;
	wb_mutex_lock(&loader->lock);

	while (ended != NULL) {
		request = ended;
		ended = request->queue_next;
		request->queue_next = NULL;
		client = request->client;

		/* A closing client's request is let go here, and its closing goes on. */
		if (client->closing) {
			loader_unlink_live(request);
			request->queue_next = gone;
			gone = request;
			continue;
		}

		/* A waited one finishes (an aborted one with ECANCELED) and its waiter wakes. */
		if (request->waited) {
			if (request->cancelled && request->error == 0)
				request->error = ECANCELED;
			request->finished = 1;
			continue;
		}

		/* A called-back one waits for its client's dispatch, after those already waiting. */
		request->finished = 1;
		if (client->completed_last != NULL)
			client->completed_last->queue_next = request;
		else
			client->completed = request;
		client->completed_last = request;
		client->tell = 1;
	}

	/* A ring is the own client's news. */
	if (loader->rang)
		loader->own.tell = 1;

	/* The clients with news that were not told yet are told now (outside the lock); a waiting client wakes. */
	for (client = loader->clients; client != NULL; client = client->next) {
		if (!client->tell)
			continue;
		client->tell = 0;
		if (!client->notified && client->notify != NULL && told_count < LOADER_CLIENTS_MAX) {
			client->telling++;
			told[told_count] = client;
			told_count++;
		}

		/* Told or not, the client has its news. */
		client->notified = 1;
	}

	/* A client that waits for the news wakes. */
	wb_cond_broadcast(&loader->changed);

	wb_mutex_unlock(&loader->lock);

	/* The network thread holds none of them now. */
	loader->ended = NULL;
	loader->ended_last = NULL;
	loader->rang = 0;

	/* The closing clients' requests. */
	while (gone != NULL) {
		request = gone;
		gone = request->queue_next;
		loader_free(request);
	}

	/* The clients' notify, outside the lock. */
	for (index = 0; index < told_count; index++)
		told[index]->notify(told[index]->notify_context);

	/* The calls are over: a closing client may go. */
	if (told_count == 0)
		return;
	wb_mutex_lock(&loader->lock);

	for (index = 0; index < told_count; index++)
		told[index]->telling--;
	wb_cond_broadcast(&loader->changed);

	wb_mutex_unlock(&loader->lock);
}

/*
 * Lists the items of the next wait: the control waker, the resolver's
 * waker, then each connection for what it waits for.  *timeout is how long
 * the wait may last.  Returns how many items were listed.
 */
static size_t
loader_gather(
	struct net_loader *loader,
	int *timeout)
{
	struct net_request *request;
	struct wb_os_poll_item *grown;
	size_t needed;
	size_t count;
	int cut;

	/* Room for the two wakers and every request's connection, within the most one wait takes. */
	needed = 2U;
	for (request = loader->requests; request != NULL; request = request->next)
		needed++;
	if (needed > WB_OS_POLL_MAX)
		needed = WB_OS_POLL_MAX;

	/* More room when there is not enough (without memory, the connections left out are waited on soon after). */
	if (needed > loader->items_capacity) {
		grown = realloc(loader->items, needed * sizeof(*grown));
		if (grown != NULL) {
			loader->items = grown;
			loader->items_capacity = needed;
		}
	}

	/* The control waker, then the resolver's. */
	loader->items[0].socket = wb_os_waker_socket(loader->control);
	loader->items[0].wants = WB_OS_POLL_READABLE;
	loader->items[0].found = 0;
	loader->items[1].socket = wb_os_waker_socket(loader->answers_waker);
	loader->items[1].wants = WB_OS_POLL_READABLE;
	loader->items[1].found = 0;
	count = 2U;

	/* Each connection that waits for its socket, as many as there is room for. */
	cut = 0;
	for (request = loader->requests; request != NULL; request = request->next) {
		if (request->cancelled || request->socket == WB_OS_SOCKET_NONE || request->wants == 0)
			continue;
		if (count == loader->items_capacity) {
			cut = 1;
			break;
		}

		/* Waits on this connection's socket. */
		loader->items[count].socket = request->socket;
		loader->items[count].wants = request->wants;
		loader->items[count].found = 0;
		count++;
	}

	/* The earliest time out, sooner when connections were left out. */
	*timeout = loader_timeout(loader);
	if (cut && (*timeout < 0 || *timeout > LOADER_CUT_WAIT))
		*timeout = LOADER_CUT_WAIT;
	return count;
}

/*
 * Tells how long the network thread may wait before the loader must run
 * anyway (the earliest time out), in milliseconds, or -1 when there is no
 * request to time out.
 */
static int
loader_timeout(
	const struct net_loader *loader)
{
	const struct net_request *request;
	uint64_t earliest;
	uint64_t now;
	int found;

	/* The earliest deadline of a request that runs. */
	found = 0;
	earliest = 0;
	for (request = loader->requests; request != NULL; request = request->next) {
		if (request->cancelled || request->state == LOADER_ENDED || request->state == LOADER_WAITING)
			continue;
		if (request->state == LOADER_READY || request->resume)
			return 0;
		if (!found || request->deadline < earliest)
			earliest = request->deadline;
		found = 1;
	}

	/* No request, no time out. */
	if (!found)
		return -1;

	/* The time left, none when it has passed. */
	now = loader_clock();
	if (earliest <= now)
		return 0;
	if (earliest - now > 60000U)
		return 60000;
	return (int)(earliest - now);
}

/*
 * Starts a request at its URL: answered by the cache when it holds the URL
 * fresh; else over a kept connection to the place, or, when fewer than
 * LOADER_PER_HOST are open there, over a new one (the host's addresses,
 * kept or looked up on a resolver's thread); else it waits for one to end.
 */
static int
loader_begin(
	struct net_request *request)
{
	struct net_loader *loader;
	struct loader_connection **link;
	struct loader_connection *kept;
	struct loader_entry *entry;
	struct loader_job *job;
	struct loader_name *name;
	struct wb_buffer url;
	char host[256];
	char port_text[16];
	size_t length;
	size_t running;
	uint64_t now;
	int fresh;
	int active;
	int replaying;
	int error;
	int port;

	/* The place the request goes to, and when the request began (the first time only: a retry or a wait for a place keeps it). */
	loader = request->loader;
	now = loader_clock();
	if (request->timing.begun_us == 0) {
		request->timing.begun_us = wb_stats_now_us();
		wb_stats_add(WB_STAT_NET_REQUESTS_COUNT, 1);
	}
	port = net_url_default_port(request->url.scheme);
	if (request->url.port >= 0)
		port = request->url.port;
	snprintf(request->key, sizeof(request->key), "%s://%s:%d", request->url.scheme, request->url.host, port);

	/* A fresh answer of the cache ends the request at the next run of the loader. */
	wb_buffer_init(&url);
	error = net_url_serialize(&request->url, 1, &url);
	if (error != 0) {
		wb_buffer_release(&url);
		return error;
	}

	/* The URL's entry, in memory or else in the persistent cache, answering when it is fresh. */
	entry = NULL;
	if (request->plain && !request->cookies_off) {
		entry = loader_cache_find(loader, wb_buffer_string(&url));
		if (entry == NULL)
			entry = loader_cache_load(loader, wb_buffer_string(&url));
	}

	/* Whether the entry may be used as it is. */
	wb_buffer_release(&url);
	fresh = loader_cache_fresh(entry, now);
	if (fresh) {
		error = loader_cache_answer(request, entry);
		if (error != 0)
			return error;
		request->state = LOADER_READY;
		request->wants = 0;
		return 0;
	}

	/* A stale entry with an ETag is revalidated. */
	request->validating = NULL;
	request->revalidated = 0;
	if (entry != NULL && entry->etag.length != 0)
		request->validating = entry;

	/* A replay answers from the recording: no lookup, no connection and no place among the host's. */
	replaying = net_record_replaying();
	if (replaying) {
		error = loader_replay(request);
		if (error != 0)
			return error;

		/* Succeeded: the recording answered (the request has ended, or went on to its redirect's answer). */
		return 0;
	}

	/* No more connections than one wait takes, its two wakers aside: the request fails. */
	running = loader_connections(loader, request);
	if (running >= WB_OS_POLL_MAX - 2U)
		return EMFILE;

	/* A kept connection to the place, when there is one (not after a kept one failed). */
	for (link = &loader->idle; *link != NULL && !request->retried; link = &(*link)->next) {
		error = strcmp((*link)->key, request->key);
		if (error == 0)
			break;
	}

	/* One is there: the request takes it. */
	if (!request->retried && *link != NULL) {
		/* Taken out of the pool. */
		kept = *link;
		*link = kept->next;
		request->socket = kept->socket;
		request->tls = kept->tls;
		request->reused = 1;
		free(kept);

		/* The request goes out over it. */
		error = loader_prepare(request);
		if (error != 0)
			return error;
		request->state = LOADER_SENDING;
		request->wants = WB_OS_POLL_WRITABLE;
		return 0;
	}

	/* A place with all its connections open: the request waits for one to end. */
	request->reused = 0;
	active = loader_active(loader, request->key);
	if (active >= LOADER_PER_HOST) {
		if (!request->timing.waited_for_host)
			wb_stats_add(WB_STAT_NET_HOST_WAITS_COUNT, 1);
		request->timing.waited_for_host = 1;

		/* Its place among the waiting ones is the order they began to wait in; a start that waits again keeps it. */
		if (request->state != LOADER_WAITING) {
			request->wait_order = loader->next_wait;
			loader->next_wait++;
		}
		request->state = LOADER_WAITING;
		request->wants = 0;
		request->deadline = LOADER_NEVER;
		return 0;
	}

	/* The host, without an IPv6 address's brackets. */
	length = strlen(request->url.host);
	if (length >= sizeof(host))
		return ENAMETOOLONG;
	memcpy(host, request->url.host, length + 1U);
	if (length >= 2U && host[0] == '[') {
		memmove(host, host + 1, length - 2U);
		host[length - 2U] = '\0';
	}

	/* The port, or the scheme's. */
	snprintf(port_text, sizeof(port_text), "%d", port);

	/* The name: the one a lookup is under way for or has answered, or a new one with a lookup of its own. */
	loader_name_release(request);
	name = loader_name_find(loader, host, port_text, now);
	if (name == NULL) {
		name = loader_name_add(loader, host, port_text);
		if (name == NULL)
			return ENOMEM;
		job = calloc(1, sizeof(*job));
		if (job == NULL) {
			loader_name_unlink(loader, name);
			return ENOMEM;
		}
		job->name = name;
		memcpy(job->host, host, strlen(host) + 1U);
		memcpy(job->port, port_text, strlen(port_text) + 1U);
		wb_stats_add(WB_STAT_NET_DNS_LOOKUPS_COUNT, 1);

		/* The job to the threads, after those before it. */
		wb_mutex_lock(&loader->resolver_lock);

		job->next = NULL;
		if (loader->jobs_last != NULL)
			loader->jobs_last->next = job;
		else
			loader->jobs = job;
		loader->jobs_last = job;
		wb_cond_signal(&loader->resolver_wake);

		wb_mutex_unlock(&loader->resolver_lock);
	}

	/* The request holds the name. */
	name->refs++;
	request->name = name;

	/* A name answered already: the request connects at once (its failure ends it, in the caller). */
	if (name->state == LOADER_NAME_READY)
		return loader_resolved(request);

	/* The request waits for the answer, for as long as a request may be silent. */
	request->state = LOADER_RESOLVING;
	request->wants = 0;
	request->deadline = loader_clock() + LOADER_TIMEOUT;

	/* Succeeded: the lookup is under way. */
	return 0;
}

/*
 * Answers a request from the recording of the replay: the recorded raw
 * response is read as if the connection had delivered it (its first byte
 * comes at once), and the request goes on as after any response, to its
 * end or to the answer of its redirect.  Returns 0, or why the recording
 * could not answer (the caller ends the request with it).
 */
static int
loader_replay(
	struct net_request *request)
{
	struct wb_buffer url;
	int error;

	/* The request's URL, as the recording lists it. */
	wb_buffer_init(&url);
	error = net_url_serialize(&request->url, 0, &url);
	if (error != 0) {
		wb_buffer_release(&url);
		return error;
	}

	/* The recorded response, as the raw bytes of a connection. */
	wb_buffer_clear(&request->raw);
	error = net_record_replay(request->method, wb_buffer_string(&url), request->body, request->body_length, &request->raw);
	wb_buffer_release(&url);
	if (error != 0)
		return error;

	/* The request has no connection of its own, and the response is whole. */
	net_http_framing_init(&request->framing);
	request->timing.first_byte_us = request->timing.begun_us;

	/* The response is finished as one read from a connection; a redirect has been answered by its own replay. */
	error = loader_finish(request);
	if (error == EAGAIN)
		error = 0;
	if (error != 0)
		return error;

	/* Succeeded: the request has ended or has been taken on by its redirect. */
	return 0;
}

/*
 * Starts the connection of a request whose name has its addresses: they
 * are tried in turn from the first.  Returns 0 or why no connection could
 * be started (the caller ends the request).
 */
static int
loader_resolved(
	struct net_request *request)
{
	/* The addresses of the name, borrowed, and when the lookup answered. */
	request->timing.resolved_us = wb_stats_now_us();
	request->addresses = request->name->addresses;
	request->address_index = 0;
	request->address_count = wb_os_addresses_count(request->addresses);
	request->connect_deadline = loader_clock() + LOADER_TIMEOUT;
	request->state = LOADER_CONNECTING;

	/* The connection goes on when its socket becomes writable. */
	return loader_connect(request);
}

/* Takes the resolvers' answers: each request that waits for one starts to connect (or fails). */
static void
loader_answers(
	struct net_loader *loader)
{
	struct loader_job *answers;
	struct loader_job *job;
	struct loader_name *name;
	struct net_request *request;
	int error;

	/* The waker's bytes, all of them. */
	wb_os_waker_drain(loader->answers_waker);

	/* The answers, taken at once. */
	wb_mutex_lock(&loader->resolver_lock);

	answers = loader->answers;
	loader->answers = NULL;

	wb_mutex_unlock(&loader->resolver_lock);

	/* Each answer to its name, and to the requests that wait for it. */
	while (answers != NULL) {
		job = answers;
		answers = job->next;

		/* The name is held through the walk: a request that ends in it may begin another, which must not take a new name for this one. */
		name = job->name;
		name->refs++;

		/* The addresses are kept for a while; a host that has no address fails (and is not kept). */
		if (job->status == 0 && job->addresses != NULL) {
			name->addresses = job->addresses;
			name->state = LOADER_NAME_READY;
			name->expires = loader_clock() + LOADER_NAME_TTL;
		} else {
			wb_os_addresses_free(job->addresses);
			name->state = LOADER_NAME_FAILED;
			loader_name_unlink(loader, name);
		}
		free(job);

		/* Each request that still waits for the name. */
		for (request = loader->requests; request != NULL; request = request->next) {
			if (request->cancelled || request->state != LOADER_RESOLVING || request->name != name)
				continue;

			/* A host that has no address fails the request. */
			if (name->state == LOADER_NAME_FAILED) {
				loader_end(request, EHOSTUNREACH);
				continue;
			}

			/* The addresses, tried in turn from the first. */
			error = loader_resolved(request);
			if (error != 0)
				loader_end(request, error);
		}
		loader_name_put(name);
	}
}

/* Lets go of a hold on a name: the last one frees it and its addresses. */
static void
loader_name_put(
	struct loader_name *name)
{
	/* Held still. */
	name->refs--;
	if (name->refs != 0)
		return;

	/* Nobody holds it. */
	wb_os_addresses_free(name->addresses);
	free(name);
}

/* Takes a name out of the loader's list, and lets go of the hold the list had. */
static void
loader_name_unlink(
	struct net_loader *loader,
	struct loader_name *name)
{
	struct loader_name **link;

	/* Only once. */
	if (!name->linked)
		return;

	/* Out of the list. */
	for (link = &loader->names; *link != NULL; link = &(*link)->next) {
		if (*link == name)
			break;
	}
	if (*link != NULL)
		*link = name->next;
	name->next = NULL;
	name->linked = 0;
	loader->name_count--;
	loader_name_put(name);
}

/*
 * Finds the name of a host and port that a lookup is under way for or has
 * answered (the names whose addresses are old are let go on the way), and
 * makes it the most recently used.  NULL if there is none.
 */
static struct loader_name *
loader_name_find(
	struct net_loader *loader,
	const char *host,
	const char *port,
	uint64_t now)
{
	struct loader_name **link;
	struct loader_name *name;
	int differs;

	/* Each name. */
	link = &loader->names;
	while (*link != NULL) {
		name = *link;

		/* Addresses too old are looked up again. */
		if (name->state == LOADER_NAME_READY && now >= name->expires) {
			loader_name_unlink(loader, name);
			link = &loader->names;
			continue;
		}
		differs = strcmp(name->host, host);
		if (differs == 0)
			differs = strcmp(name->port, port);
		if (differs != 0) {
			link = &name->next;
			continue;
		}

		/* Found: the most recently used. */
		*link = name->next;
		name->next = loader->names;
		loader->names = name;
		return name;
	}

	/* None. */
	return NULL;
}

/*
 * Makes the name of a host and port, its lookup pending, first in the
 * list; past LOADER_NAMES_MAX the answered name used least recently goes
 * (one with a lookup under way never does).  Returns NULL without memory.
 */
static struct loader_name *
loader_name_add(
	struct net_loader *loader,
	const char *host,
	const char *port)
{
	struct loader_name *name;
	struct loader_name *oldest;

	/* The name, pending, held by the list. */
	name = calloc(1, sizeof(*name));
	if (name == NULL)
		return NULL;
	snprintf(name->host, sizeof(name->host), "%s", host);
	snprintf(name->port, sizeof(name->port), "%s", port);
	name->state = LOADER_NAME_PENDING;
	name->linked = 1;
	name->refs = 1;
	name->next = loader->names;
	loader->names = name;
	loader->name_count++;

	/* Too many: the answered name nearest the end of the list goes. */
	if (loader->name_count > LOADER_NAMES_MAX) {
		oldest = NULL;
		for (name = loader->names->next; name != NULL; name = name->next) {
			if (name->state == LOADER_NAME_READY)
				oldest = name;
		}
		if (oldest != NULL)
			loader_name_unlink(loader, oldest);
	}

	/* The new name, first. */
	return loader->names;
}

/* Lets a request go of its name and of the addresses it borrowed from it. */
static void
loader_name_release(
	struct net_request *request)
{
	/* The addresses are the name's. */
	request->addresses = NULL;
	request->address_index = 0;
	request->address_count = 0;

	/* The hold on the name. */
	if (request->name != NULL)
		loader_name_put(request->name);
	request->name = NULL;
}

/* Lets go of the names whose addresses are older than LOADER_NAME_TTL (those requests hold stay with them). */
static void
loader_names_expire(
	struct net_loader *loader,
	uint64_t now)
{
	struct loader_name *name;

	/* Each name; the walk starts over after one is let go. */
	name = loader->names;
	while (name != NULL) {
		if (name->state == LOADER_NAME_READY && now >= name->expires) {
			loader_name_unlink(loader, name);
			name = loader->names;
			continue;
		}
		name = name->next;
	}
}

/* Takes a request as far as its socket allows, ending it when it is done or fails. */
static void
loader_step(
	struct net_request *request)
{
	int error;

	/* This round's step: it reads at most its share of the response. */
	request->step_round = request->loader->round;
	request->step_bytes = 0;
	request->resume = 0;

	/* The step of each state, until one must wait (EAGAIN) or the request ends. */
	error = 0;
	while (error == 0 && !request->cancelled && request->state != LOADER_ENDED) {
		/* Decide by the state. */
		switch (request->state) {
		case LOADER_CONNECTING:
			error = loader_connected(request);
			break;
		case LOADER_HANDSHAKE:
			error = loader_handshake(request);
			break;
		case LOADER_SENDING:
			error = loader_send(request);
			break;
		case LOADER_RECEIVING:
			error = loader_receive(request);
			break;
		default:
			error = EAGAIN;
			break;
		}
	}

	/* A request that read its share goes on at the next round, after the other connections had their turn. */
	if (error == LOADER_YIELD) {
		request->resume = 1;
		return;
	}

	/* Waiting is not a failure; anything else ends the request. */
	if (error != 0 && error != EAGAIN)
		loader_end(request, error);
}

/*
 * Starts a non-blocking connection to the request's current address,
 * moving past the addresses that cannot even be tried.
 */
static int
loader_connect(
	struct net_request *request)
{
	uint64_t now;
	int status;
	int error;

	/* The addresses from the current one. */
	error = ECONNREFUSED;
	for (; request->address_index < request->address_count; request->address_index++) {
		status = wb_os_socket_connect(request->addresses, request->address_index, 0, &request->socket);
		if (status == 0 || status == EINPROGRESS) {
			request->wants = WB_OS_POLL_WRITABLE;

			/* An address that has a successor may stay silent for a step; the last one, and all together, for the connect's own deadline. */
			request->deadline = request->connect_deadline;
			if (request->address_index + 1U < request->address_count) {
				now = loader_clock();
				if (now + LOADER_CONNECT_STEP < request->connect_deadline)
					request->deadline = now + LOADER_CONNECT_STEP;
			}
			return 0;
		}

		/* An address that refuses at once gives way to the next (its socket is closed already). */
		error = status;
		request->socket = WB_OS_SOCKET_NONE;
	}

	/* No address could be tried. */
	return error;
}

/* Gives up the connection under way and starts the one to the next address. */
static int
loader_connect_next(
	struct net_request *request)
{
	/* The silent or failed socket is closed. */
	wb_os_socket_close(request->socket);
	request->socket = WB_OS_SOCKET_NONE;
	request->wants = 0;

	/* The next address, from the next index. */
	request->address_index++;
	return loader_connect(request);
}

/*
 * Checks a connection that was under way: connected, it goes on to TLS or
 * the request; refused, the next address is tried.
 */
static int
loader_connected(
	struct net_request *request)
{
	int failure;
	int is_https;
	int error;

	/* The connection's outcome; one not finished yet (a connection has a peer) waits again. */
	failure = wb_os_socket_connect_result(request->socket);
	if (failure == EINPROGRESS)
		return EAGAIN;

	/* A refused or failed connection moves to the next address. */
	if (failure != 0) {
		if (request->address_index + 1U >= request->address_count) {
			wb_os_socket_close(request->socket);
			request->socket = WB_OS_SOCKET_NONE;
			request->address_index++;
			return failure;
		}
		error = loader_connect_next(request);
		if (error != 0)
			return error;
		return EAGAIN;
	}

	/* The connection is made: the later steps have the whole time, not what was left of the connect's step. */
	request->deadline = loader_clock() + LOADER_TIMEOUT;

	/* The addresses are no longer needed. */
	request->timing.connected_us = wb_stats_now_us();
	loader_name_release(request);

	/* The request's text. */
	error = loader_prepare(request);
	if (error != 0)
		return error;

	/* https starts TLS over the connection; http sends at once. */
	is_https = !strcmp(request->url.scheme, "https");
	if (is_https) {
		request->reason[0] = '\0';
		error = net_tls_start(request->socket, request->url.host, request->reason, &request->tls);
		if (error != 0)
			return error;
		request->state = LOADER_HANDSHAKE;
		return 0;
	}

	/* Succeeded: the request can be sent. */
	request->state = LOADER_SENDING;
	return 0;
}

/* Takes the TLS handshake a step. */
static int
loader_handshake(
	struct net_request *request)
{
	int error;

	/* The step; waiting says what for. */
	error = net_tls_handshake(request->tls, &request->wants);
	if (error != 0)
		return error;

	/* Succeeded: the connection is secure, and the request can be sent. */
	request->timing.secured_us = wb_stats_now_us();
	request->state = LOADER_SENDING;
	request->deadline = loader_clock() + LOADER_TIMEOUT;
	return 0;
}

/* Sends as much of the request as the connection takes now. */
static int
loader_send(
	struct net_request *request)
{
	const unsigned char *bytes;
	size_t length;
	size_t sent;
	int error;

	/* What is left to send. */
	bytes = request->request.data + request->sent;
	length = request->request.length - request->sent;
	sent = 0;

	/* Over TLS, or the socket. */
	if (request->tls != NULL) {
		error = net_tls_write_some(request->tls, bytes, length, &sent, &request->wants);
		if (error != 0)
			return error;
	} else {
		error = wb_os_socket_send(request->socket, bytes, length, &sent);
		if (error == EAGAIN) {
			request->wants = WB_OS_POLL_WRITABLE;
			return EAGAIN;
		}

		/* A kept connection the server closed is replaced once. */
		if (error != 0 && request->reused) {
			error = loader_retry(request);
			return error;
		}

		/* Any other failure ends the request. */
		if (error != 0)
			return error;
	}

	/* The bytes went; all of them means the response comes next. */
	request->sent += sent;
	request->deadline = loader_clock() + LOADER_TIMEOUT;
	if (request->sent < request->request.length)
		return 0;

	/* Succeeded: the request is sent, and the response is read. */
	request->timing.sent_us = wb_stats_now_us();
	request->state = LOADER_RECEIVING;
	request->wants = WB_OS_POLL_READABLE;
	return 0;
}

/* Reads what the connection has now; its end finishes the response. */
static int
loader_receive(
	struct net_request *request)
{
	unsigned char chunk[LOADER_CHUNK];
	size_t received;
	int error;

	/* Over TLS, or the socket. */
	received = 0;
	if (request->tls != NULL) {
		error = net_tls_read_some(request->tls, chunk, sizeof(chunk), &received, &request->wants);
		if (error != 0)
			return error;
	} else {
		error = wb_os_socket_receive(request->socket, chunk, sizeof(chunk), &received);
		if (error == EAGAIN) {
			request->wants = WB_OS_POLL_READABLE;
			return EAGAIN;
		}

		/* Any other failure ends the request. */
		if (error != 0)
			return error;
	}

	/* A kept connection closed before anything of the response came is replaced once. */
	if (received == 0 && request->reused && request->raw.length == 0) {
		error = loader_retry(request);
		return error;
	}

	/* The end of the connection is the end of the response. */
	if (received == 0) {
		error = loader_finish(request);
		return error;
	}

	/* The first bytes of the response give the time of its first byte. */
	if (request->timing.first_byte_us == 0)
		request->timing.first_byte_us = wb_stats_now_us();

	/* The bytes, within the largest response. */
	if (request->raw.length + received > LOADER_MAX_RESPONSE)
		return EFBIG;
	error = wb_buffer_append(&request->raw, chunk, received);
	if (error != 0)
		return error;
	wb_stats_add(WB_STAT_NET_RAW_BYTES, (int64_t)received);
	request->step_bytes += received;

	/* A response its framing says is complete ends here, its connection kept when it may be. */
	request->deadline = loader_clock() + LOADER_TIMEOUT;
	net_http_framing_update(&request->framing, request->raw.data, request->raw.length);
	if (request->framing.done) {
		error = loader_finish(request);
		return error;
	}

	/* A step that read its share gives way; the rest is read at the next round. */
	if (request->step_bytes >= LOADER_STEP_BYTES)
		return LOADER_YIELD;

	/* Succeeded: more may come. */
	return 0;
}

/*
 * Finishes a response read to its end: parsed, it either ends the request
 * or, as a redirect with a Location, starts it again there.
 */
static int
loader_finish(
	struct net_request *request)
{
	struct wb_buffer location;
	struct wb_buffer url_text;
	struct wb_buffer merged;
	struct wb_buffer old_headers;
	struct net_url next;
	char old_key[LOADER_KEY_MAX];
	int64_t delta;
	long number;
	int differs;
	int recording;
	int redirected;
	int is_web;
	int post;
	int cache_control;
	int error;

	/* The connection goes back to the pool when the response left it open, else it is closed. */
	if (request->framing.done && request->framing.keep_alive)
		loader_keep(request);
	loader_close(request);

	/* The response, with nothing of the last one's caching left. */
	wb_buffer_clear(&request->response.content_type);
	wb_buffer_clear(&request->response.body);
	wb_buffer_clear(&request->response.etag);
	wb_buffer_clear(&request->response.headers);
	request->response.max_age = -1;
	request->response.no_store = 0;
	request->response.no_cache = 0;
	wb_buffer_init(&location);

	/* When the engine records, the response's bytes are written before they are parsed (the parse clears them). */
	number = -1;
	wb_buffer_init(&url_text);
	recording = net_record_recording();
	if (recording) {
		error = net_url_serialize(&request->url, 0, &url_text);
		if (error == 0)
			number = net_record_exchange(request->method, wb_buffer_string(&url_text), request->body, request->body_length, &request->raw);
	}

	/* The response, parsed from its bytes. */
	error = net_http_parse_response(request->cookies_off ? NULL : request->loader->cookies, &request->url, &request->raw, &request->response, &location);
	wb_buffer_clear(&request->raw);
	if (error != 0) {
		wb_buffer_release(&url_text);
		wb_buffer_release(&location);
		return error;
	}
	wb_stats_add(WB_STAT_NET_BODY_BYTES, (int64_t)request->response.body.length);

	/* The decoded body of a recorded response. */
	net_record_body(number, wb_buffer_string(&url_text), &request->response);
	wb_buffer_release(&url_text);

	/* A 304 to a revalidation is the kept body, fresh again. */
	if (request->response.status == 304 && request->validating != NULL) {
		/* The kept header lines, updated by the 304's. */
		wb_buffer_init(&merged);
		cache_control = 0;
		error = loader_headers_merge(&request->validating->headers, &request->response.headers, &merged, &cache_control);
		if (error != 0) {
			wb_buffer_release(&merged);
			wb_buffer_release(&location);
			return error;
		}

		/* The entry has the merged lines; the cache's size follows. */
		delta = (int64_t)merged.length - (int64_t)request->validating->headers.length;
		request->loader->cache_bytes = (size_t)((int64_t)request->loader->cache_bytes + delta);
		wb_stats_memory_add(WB_MEMORY_NET, delta);
		old_headers = request->validating->headers;
		request->validating->headers = merged;
		wb_buffer_release(&old_headers);

		/* Fresh again, for as long as the 304 says (when it says). */
		request->validating->stored_at = loader_clock();
		request->validating->stored_wall = loader_wall();
		request->validating->wall_clock = 0;
		request->revalidated = 1;
		if (cache_control) {
			request->validating->max_age = request->response.max_age;
			request->validating->no_cache = request->response.no_cache;
		} else if (request->response.max_age >= 0) {
			request->validating->max_age = request->response.max_age;
		}

		/* The larger lines may push the least recently used out; the entry stays. */
		loader_cache_trim(request->loader, request->validating);
		error = loader_cache_answer(request, request->validating);
		if (error != 0) {
			wb_buffer_release(&location);
			return error;
		}

		/* The persistent cache keeps the response as freshly revalidated. */
		loader_cache_persist(request->loader, request->validating);
	}

	/* A response that is not a redirect with a place to go ends the request at this URL. */
	redirected = net_http_is_redirect(request->response.status);
	if (!redirected || location.length == 0) {
		wb_buffer_release(&location);
		wb_buffer_clear(&request->response.url);
		error = net_url_serialize(&request->url, 0, &request->response.url);
		if (error != 0)
			return error;
		loader_cache_store(request);
		loader_end(request, 0);
		return 0;
	}

	/* Too many redirects. */
	if (request->redirects == LOADER_REDIRECTS) {
		wb_buffer_release(&location);
		return ELOOP;
	}

	/* The next URL, resolved against this one, which must be http or https. */
	error = net_url_parse(wb_buffer_string(&location), location.length, &request->url, &next);
	wb_buffer_release(&location);
	if (error != 0)
		return error;
	is_web = net_http_is_web(next.scheme);
	if (!is_web) {
		net_url_release(&next);
		return EPROTONOSUPPORT;
	}

	/* A 303, or a 301 or 302 of a POST, is asked again with GET and no body; the others keep their method. */
	post = 0;
	if (request->method != NULL)
		post = strcmp(request->method, "POST") == 0;
	if (request->response.status == 303 || ((request->response.status == 301 || request->response.status == 302) && post)) {
		free(request->method);
		request->method = NULL;
		free(request->body);
		request->body = NULL;
		request->body_length = 0;
		request->has_body = 0;
	}

	/* A request that keeps cookies only in its own origin stops once a hop leaves it. */
	if (request->credentials == NET_CREDENTIALS_SAME_ORIGIN && !net_url_same_origin(&request->url, &next))
		request->cookies_off = 1;

	/* The request starts again there, its times from the start; the place it held is given up, which another request may take. */
	net_url_release(&request->url);
	request->url = next;
	request->redirects++;
	memset(&request->timing, 0, sizeof(request->timing));
	snprintf(old_key, sizeof(old_key), "%s", request->key);
	request->state = LOADER_READY;
	request->wants = 0;
	error = loader_begin(request);
	differs = strcmp(old_key, request->key);
	if (differs != 0)
		loader_release_place(request->loader, old_key);
	if (error != 0)
		return error;

	/* Succeeded: the lookup of the next host waits (the step loop stops here). */
	return EAGAIN;
}

/*
 * Closes a request's connection and lets go of its name and addresses (it
 * may start another).  Only the network thread lets go of a name: a request
 * a client's thread frees has been closed there first, or never began.
 */
static void
loader_close(
	struct net_request *request)
{
	/* TLS, then the socket. */
	if (request->tls != NULL)
		net_tls_close(request->tls);
	request->tls = NULL;
	wb_os_socket_close(request->socket);
	request->socket = WB_OS_SOCKET_NONE;
	request->wants = 0;

	/* The name of the lookup and its addresses. */
	loader_name_release(request);
}

/*
 * Adds the time of each step of a request that ended to the process's
 * counters: the lookup (from its beginning), the connection (from the
 * lookup's answer), the TLS handshake (from the connection) and the wait
 * for the first byte (from the end of the sending).  A step that did not
 * happen (a kept connection, plain http, a cache's answer) adds nothing.
 */
static void
loader_count_timing(
	const struct net_timing *timing)
{
	/* The lookup. */
	if (timing->begun_us != 0 && timing->resolved_us >= timing->begun_us && timing->resolved_us != 0) {
		wb_stats_add(WB_STAT_NET_DNS_US, timing->resolved_us - timing->begun_us);
		wb_stats_max(WB_STAT_NET_DNS_MAX_US, timing->resolved_us - timing->begun_us);
	}

	/* The connection. */
	if (timing->resolved_us != 0 && timing->connected_us >= timing->resolved_us) {
		wb_stats_add(WB_STAT_NET_CONNECT_US, timing->connected_us - timing->resolved_us);
		wb_stats_max(WB_STAT_NET_CONNECT_MAX_US, timing->connected_us - timing->resolved_us);
	}

	/* The handshake. */
	if (timing->connected_us != 0 && timing->secured_us >= timing->connected_us) {
		wb_stats_add(WB_STAT_NET_TLS_US, timing->secured_us - timing->connected_us);
		wb_stats_max(WB_STAT_NET_TLS_MAX_US, timing->secured_us - timing->connected_us);
	}

	/* The wait for the response. */
	if (timing->sent_us != 0 && timing->first_byte_us >= timing->sent_us) {
		wb_stats_add(WB_STAT_NET_TTFB_US, timing->first_byte_us - timing->sent_us);
		wb_stats_max(WB_STAT_NET_TTFB_MAX_US, timing->first_byte_us - timing->sent_us);
	}
}

/*
 * Ends a request with an outcome: its connection closed, the TLS reason of
 * an https failure kept, its place given up, and the request goes back to
 * the caller (whose thread calls its callback).
 */
static void
loader_end(
	struct net_request *request,
	int error)
{
	const char *kept;

	/* Ended once. */
	if (request->state == LOADER_ENDED || request->cancelled)
		return;

	/* When the request ended, and how long its steps took. */
	request->timing.finished_us = wb_stats_now_us();
	loader_count_timing(&request->timing);

	/* The reason an https request's connection failed, kept before the connection closes (a failure of its start is kept already). */
	if (error != 0 && request->tls != NULL) {
		kept = net_tls_reason(request->tls);
		if (kept[0] != '\0')
			snprintf(request->reason, sizeof(request->reason), "%s", kept);
	}

	/* A name none of whose addresses connected may be an old one: the next request looks it up again. */
	if (error != 0 && request->state == LOADER_CONNECTING && request->name != NULL)
		loader_name_unlink(request->loader, request->name);

	/* The connection closes, and the request has ended. */
	loader_close(request);
	request->state = LOADER_ENDED;
	request->error = error;

	/* A request waiting for its place may go. */
	loader_release_place(request->loader, request->key);

	/* Back to the caller. */
	loader_retire(request);
}

/* Puts a request that ended or was cancelled on the list handed to the caller next (once). */
static void
loader_retire(
	struct net_request *request)
{
	struct net_loader *loader;

	/* Already on it. */
	if (request->retired)
		return;

	/* At the end of the list, in the order the requests ended. */
	loader = request->loader;
	request->retired = 1;
	request->queue_next = NULL;
	if (loader->ended_last != NULL)
		loader->ended_last->queue_next = request;
	else
		loader->ended = request;
	loader->ended_last = request;
}

/* Takes the requests that went back to the caller out of the network thread's list. */
static void
loader_reap(
	struct net_loader *loader)
{
	struct net_request **link;
	struct net_request *request;

	/* Each request that went back leaves the list. */
	link = &loader->requests;
	while (*link != NULL) {
		request = *link;
		if (!request->retired) {
			link = &request->next;
			continue;
		}

		/* Unlinked; the caller frees it. */
		*link = request->next;
		request->next = NULL;
	}
}

/* Takes a request out of its client's live requests (the caller holds the loader's lock). */
static void
loader_unlink_live(
	struct net_request *request)
{
	struct net_loader_client *client;

	/* Out of the list, one fewer. */
	client = request->client;
	if (request->live_prev != NULL)
		request->live_prev->live_next = request->live_next;
	else
		client->live = request->live_next;
	if (request->live_next != NULL)
		request->live_next->live_prev = request->live_prev;
	request->live_prev = NULL;
	request->live_next = NULL;
	client->live_count--;
}

/* Takes a request its client's thread lets go out of the client's live requests, under the lock. */
static void
loader_forget(
	struct net_request *request)
{
	struct net_loader *loader;

	/* Out of the list, while no other thread looks at it. */
	loader = request->loader;
	wb_mutex_lock(&loader->lock);

	loader_unlink_live(request);

	wb_mutex_unlock(&loader->lock);
}

/* Marks a request aborted unless it finished (the caller holds the loader's lock and pokes the network thread). */
static void
loader_abort_marked(
	struct net_request *request)
{
	/* One that came back already stays as it came. */
	if (request->finished)
		return;

	/* The network thread closes it at its next round. */
	request->asked_cancel = 1;
	request->loader->cancel_asked = 1;
}

/* Frees a request and what it holds. */
static void
loader_free(
	struct net_request *request)
{
	/* The connection, the URL and the buffers. */
	loader_close(request);
	net_url_release(&request->url);
	wb_buffer_release(&request->request);
	wb_buffer_release(&request->raw);
	net_response_release(&request->response);
	free(request->method);
	free(request->headers);
	free(request->body);
	free(request);
}

/*
 * Prepares a request to go out over its connection: its text (keeping the
 * connection, and If-None-Match for a revalidation), nothing sent or read
 * yet, and a new time out.
 */
static int
loader_prepare(
	struct net_request *request)
{
	struct net_send send;
	struct wb_buffer extra;
	const char *lines;
	int error;

	/* If-None-Match with the kept response's ETag, for a revalidation. */
	wb_buffer_init(&extra);
	lines = NULL;
	if (request->validating != NULL) {
		error = wb_buffer_printf(&extra, "If-None-Match: %s\r\n", wb_buffer_string(&request->validating->etag));
		if (error != 0) {
			wb_buffer_release(&extra);
			return error;
		}

		/* The line goes after the fixed headers. */
		lines = wb_buffer_string(&extra);
	}

	/* The text, keeping the connection. */
	wb_buffer_clear(&request->request);
	memset(&send, 0, sizeof(send));
	send.method = request->method;
	send.headers = request->headers;
	send.body = NULL;
	if (request->has_body) {
		send.body = (const unsigned char *)"";
		if (request->body != NULL)
			send.body = request->body;
	}

	/* The text of the request. */
	send.body_length = request->body_length;
	error = net_http_request_text_send(request->cookies_off ? NULL : request->loader->cookies, &request->url, &request->request, 1, lines, request->kind, &send);
	wb_buffer_release(&extra);
	if (error != 0)
		return error;

	/* Nothing sent or read, and a new time out. */
	request->sent = 0;
	wb_buffer_clear(&request->raw);
	net_http_framing_init(&request->framing);
	request->deadline = loader_clock() + LOADER_TIMEOUT;

	/* Succeeded: the request can go out. */
	return 0;
}

/*
 * Replaces a kept connection that turned out closed by a new connection
 * (once): the request starts again from its lookup.
 */
static int
loader_retry(
	struct net_request *request)
{
	int error;

	/* A request whose kept connection failed twice fails. */
	if (request->retried)
		return ECONNRESET;

	/* The old connection goes, and the request starts again without the pool. */
	loader_close(request);
	request->retried = 1;
	request->reused = 0;
	error = loader_begin(request);
	if (error != 0)
		return error;

	/* Succeeded: the request waits for its new connection. */
	return EAGAIN;
}

/* Counts the requests that hold or are opening a connection to a place. */
static int
loader_active(
	const struct net_loader *loader,
	const char *key)
{
	const struct net_request *request;
	int count;
	int differs;

	/* Each request that is past waiting and not over. */
	count = 0;
	for (request = loader->requests; request != NULL; request = request->next) {
		if (request->cancelled || request->state == LOADER_ENDED)
			continue;
		if (request->state == LOADER_READY || request->state == LOADER_WAITING)
			continue;
		differs = strcmp(request->key, key);
		if (differs == 0)
			count++;
	}

	/* The count. */
	return count;
}

/*
 * Counts the requests but one that are past waiting and not over (each
 * holds or will hold a connection the network thread waits on).
 */
static size_t
loader_connections(
	const struct net_loader *loader,
	const struct net_request *except)
{
	const struct net_request *request;
	size_t count;

	/* Each request that is past waiting and not over, but the one asking. */
	count = 0;
	for (request = loader->requests; request != NULL; request = request->next) {
		if (request == except || request->cancelled || request->state == LOADER_ENDED)
			continue;
		if (request->state == LOADER_READY || request->state == LOADER_WAITING)
			continue;
		count++;
	}

	/* The count. */
	return count;
}

/*
 * Tells what a request is worth in the order of those that wait for a
 * place (the lower goes first): 0 for a document, a style sheet, a script
 * or what a script fetches, 1 for an image.
 */
static int
loader_priority(
	const struct net_request *request)
{
	/* An image waits for what the page is made of and what its scripts fetch. */
	if (request->kind == NET_FETCH_IMAGE)
		return 1;
	return 0;
}

/*
 * Starts the request that waits for the place and goes first, when the
 * place has room again: the one of the highest priority, and among those
 * the one that began to wait first; one that cannot start fails.
 */
static void
loader_release_place(
	struct net_loader *loader,
	const char *key)
{
	struct net_request *request;
	struct net_request *first;
	int differs;
	int error;

	/* A place without a key (a request that never started) frees nothing. */
	if (key[0] == '\0')
		return;

	/* The request that goes first among those waiting for the place. */
	first = NULL;
	for (request = loader->requests; request != NULL; request = request->next) {
		if (request->cancelled || request->state != LOADER_WAITING)
			continue;
		differs = strcmp(request->key, key);
		if (differs != 0)
			continue;
		if (first == NULL || loader_priority(request) < loader_priority(first)
		    || (loader_priority(request) == loader_priority(first) && request->wait_order < first->wait_order))
			first = request;
	}

	/* It starts. */
	if (first == NULL)
		return;
	error = loader_begin(first);
	if (error != 0)
		loader_end(first, error);
}

/* Puts a request's connection in the pool of idle connections (the request no longer holds it). */
static void
loader_keep(
	struct net_request *request)
{
	struct net_loader *loader;
	struct loader_connection *kept;

	/* The pool's entry; without memory the connection is simply closed. */
	loader = request->loader;
	kept = calloc(1, sizeof(*kept));
	if (kept == NULL)
		return;
	memcpy(kept->key, request->key, sizeof(kept->key));
	kept->socket = request->socket;
	kept->tls = request->tls;
	kept->idle_since = loader_clock();

	/* The connection is the pool's now. */
	request->socket = WB_OS_SOCKET_NONE;
	request->tls = NULL;
	request->wants = 0;
	kept->next = loader->idle;
	loader->idle = kept;
}

/* Closes the idle connections that have been idle since before a time (LOADER_NEVER: all of them). */
static void
loader_expire_idle(
	struct net_loader *loader,
	uint64_t now)
{
	struct loader_connection **link;
	struct loader_connection *kept;

	/* Each idle connection. */
	link = &loader->idle;
	while (*link != NULL) {
		kept = *link;
		if (now != LOADER_NEVER && kept->idle_since + LOADER_IDLE > now) {
			link = &kept->next;
			continue;
		}

		/* Unlinked and closed. */
		*link = kept->next;
		if (kept->tls != NULL)
			net_tls_close(kept->tls);
		wb_os_socket_close(kept->socket);
		free(kept);
	}
}

/* Finds a URL's entry in the cache, and makes it the most recently used. */
static struct loader_entry *
loader_cache_find(
	struct net_loader *loader,
	const char *url)
{
	struct loader_entry **link;
	struct loader_entry *entry;
	int differs;

	/* Each entry. */
	for (link = &loader->cache; *link != NULL; link = &(*link)->next) {
		differs = strcmp((*link)->url, url);
		if (differs != 0)
			continue;

		/* Moved to the front. */
		entry = *link;
		*link = entry->next;
		entry->next = loader->cache;
		loader->cache = entry;
		return entry;
	}

	/* The URL is not kept. */
	return NULL;
}

/* Tells whether an entry answers without the network: kept for less than its max-age, and not no-cache. */
static int
loader_cache_fresh(
	const struct loader_entry *entry,
	uint64_t now)
{
	int64_t age;

	/* No entry, no max-age, or no-cache. */
	if (entry == NULL || entry->max_age <= 0 || entry->no_cache)
		return 0;

	/* An entry of an earlier run is as old as the wall clock says; a clock set back makes it stale. */
	if (entry->wall_clock) {
		age = loader_wall() - entry->stored_wall;
		if (age < 0)
			return 0;
		if (age < (int64_t)entry->max_age * 1000)
			return 1;
		return 0;
	}

	/* Younger than its max-age. */
	if (now < entry->stored_at + (uint64_t)entry->max_age * 1000U)
		return 1;

	/* Stale. */
	return 0;
}

/* Answers a request from a cache entry: a 200 with its Content-Type, header lines and body. */
static int
loader_cache_answer(
	struct net_request *request,
	const struct loader_entry *entry)
{
	int error;

	/* The response the entry keeps, at the request's URL. */
	request->response.status = 200;
	wb_buffer_clear(&request->response.content_type);
	wb_buffer_clear(&request->response.body);
	wb_buffer_clear(&request->response.headers);
	wb_buffer_clear(&request->response.url);
	error = wb_buffer_append(&request->response.content_type, entry->content_type.data, entry->content_type.length);
	if (error == 0)
		error = wb_buffer_append(&request->response.body, entry->body.data, entry->body.length);
	if (error == 0)
		error = wb_buffer_append(&request->response.headers, entry->headers.data, entry->headers.length);
	if (error == 0)
		error = net_url_serialize(&request->url, 0, &request->response.url);
	if (error != 0)
		return error;

	/* Succeeded: the request has its response. */
	return 0;
}

/*
 * Keeps a request's final 200 response in the cache when it may be kept
 * (a max-age or an ETag, and not no-store), in place of an older one of
 * the same URL; the least recently used go when the bodies and header
 * lines are too many.  The response's own header lines stay as they are;
 * the entry keeps a copy without the ones a cache does not keep.
 * A 200 that may not be kept still takes the URL's older response out of
 * the memory and the persistent cache: the server has sent a newer one,
 * so the older is not to answer for the URL again (a revalidation that
 * the 200 answered included).
 */
static void
loader_cache_store(
	struct net_request *request)
{
	struct wb_storage_cache_entry record;
	struct net_loader *loader;
	struct loader_entry *entry;
	struct net_cache *disk;
	struct wb_buffer url;
	struct wb_buffer kept;
	int keep;
	int error;

	/* Only the 200 of a plain GET that went with its cookies concerns the cache. */
	loader = request->loader;
	if (!request->plain || request->cookies_off || request->response.status != 200)
		return;

	/* The URL, the key. */
	wb_buffer_init(&url);
	error = net_url_serialize(&request->url, 1, &url);
	if (error != 0) {
		wb_buffer_release(&url);
		return;
	}

	/* An entry the 304 revalidated was refreshed already, and stays. */
	entry = loader_cache_find(loader, wb_buffer_string(&url));
	if (entry != NULL && entry == request->validating && request->revalidated) {
		wb_buffer_release(&url);
		return;
	}

	/* An older entry of the URL is replaced (by a 200 to its revalidation too, whose body changed). */
	if (entry != NULL)
		loader_cache_free(loader, entry);

	/* A 200 that says it may be kept, and not larger than the cache. */
	keep = !request->response.no_store;
	if (request->response.max_age <= 0 && request->response.etag.length == 0)
		keep = 0;

	/* The header lines it keeps; one that cannot be copied is not kept. */
	wb_buffer_init(&kept);
	if (keep) {
		error = loader_headers_keep(&request->response.headers, &kept);
		if (error != 0)
			keep = 0;
	}
	if (request->response.body.length + kept.length > LOADER_CACHE_MAX)
		keep = 0;

	/* One that may not be kept leaves the URL out of the persistent cache too. */
	if (!keep) {
		disk = loader_disk(loader);
		if (disk != NULL)
			net_cache_remove(disk, wb_buffer_string(&url), url.length);
		wb_buffer_release(&kept);
		wb_buffer_release(&url);
		return;
	}

	/* The response as a record: what the memory entry keeps, stamped with the wall clock. */
	memset(&record, 0, sizeof(record));
	record.url = wb_buffer_string(&url);
	record.url_length = url.length;
	record.content_type = (const char *)request->response.content_type.data;
	record.content_type_length = request->response.content_type.length;
	record.etag = (const char *)request->response.etag.data;
	record.etag_length = request->response.etag.length;
	record.headers = (const char *)kept.data;
	record.headers_length = kept.length;
	record.stored = loader_wall();
	record.max_age = request->response.max_age;
	if (record.max_age < -1)
		record.max_age = -1;
	record.no_cache = request->response.no_cache != 0;
	record.body = request->response.body.data;
	record.body_length = request->response.body.length;

	/* The memory cache takes it, the least recently used going when the bodies are too many. */
	entry = loader_cache_insert(loader, record.url, &record);
	wb_buffer_release(&kept);
	if (entry == NULL) {
		wb_buffer_release(&url);
		return;
	}

	/* The persistent cache queues it to be stored too. */
	loader_cache_persist(loader, entry);
	wb_buffer_release(&url);
}

/*
 * Puts a response in the memory cache, at the front, and drops the least
 * recently used entries until the bodies and header lines fit.  The
 * entry's URL, type, ETag, header lines and body are copies; its time is the response's stored time on
 * the wall clock and now on the monotonic one.  Returns the entry, or
 * NULL for lack of memory (nothing is kept).  The response's body and
 * header lines are at most LOADER_CACHE_MAX together.
 */
static struct loader_entry *
loader_cache_insert(
	struct net_loader *loader,
	const char *url,
	const struct wb_storage_cache_entry *record)
{
	struct loader_entry *entry;
	int error;

	/* The entry. */
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL)
		return NULL;

	/* Its URL, type, body, ETag and header lines. */
	entry->url = strdup(url);
	wb_buffer_init(&entry->content_type);
	wb_buffer_init(&entry->body);
	wb_buffer_init(&entry->etag);
	wb_buffer_init(&entry->headers);
	error = ENOMEM;
	if (entry->url != NULL)
		error = wb_buffer_append(&entry->content_type, record->content_type, record->content_type_length);
	if (error == 0)
		error = wb_buffer_append(&entry->body, record->body, record->body_length);
	if (error == 0)
		error = wb_buffer_append(&entry->etag, record->etag, record->etag_length);
	if (error == 0)
		error = wb_buffer_append(&entry->headers, record->headers, record->headers_length);

	/* Its time and freshness. */
	entry->stored_at = loader_clock();
	entry->stored_wall = record->stored;
	entry->max_age = (long)record->max_age;
	entry->no_cache = record->no_cache;

	/* At the front; an entry that could not be made is dropped. */
	entry->next = loader->cache;
	loader->cache = entry;
	loader->cache_bytes += loader_entry_bytes(entry);
	wb_stats_memory_add(WB_MEMORY_NET, (int64_t)loader_entry_bytes(entry));
	if (error != 0) {
		loader_cache_free(loader, entry);
		return NULL;
	}

	/* The least recently used go until the bodies and header lines fit (the new entry, at the front, stays). */
	loader_cache_trim(loader, entry);

	/* Succeeded: the memory cache has the entry. */
	return entry;
}

/*
 * Finds a URL's response in the persistent cache and puts it in the
 * memory cache, as an entry the wall clock dates.  Waits for the disk
 * (only the network thread calls it, holding no lock).  Returns the
 * entry, or NULL when there is no persistent cache, the URL is not in
 * it, or it cannot be had.
 */
static struct loader_entry *
loader_cache_load(
	struct net_loader *loader,
	const char *url)
{
	struct wb_storage_cache_entry record;
	struct loader_entry *entry;
	struct net_cache *disk;
	struct wb_buffer bytes;
	int found;
	int error;

	/* No persistent cache (or one that is left alone). */
	disk = loader_disk(loader);
	if (disk == NULL)
		return NULL;

	/* The URL's record, checked to be the URL's. */
	wb_buffer_init(&bytes);
	found = 0;
	error = net_cache_read(disk, url, strlen(url), &bytes, &found);
	if (error != 0 || !found) {
		wb_buffer_release(&bytes);
		return NULL;
	}

	/* The record, which the cache has decoded once already. */
	error = wb_storage_cache_decode(bytes.data, bytes.length, &record);
	if (error != 0 || record.body_length + record.headers_length > LOADER_CACHE_MAX) {
		wb_buffer_release(&bytes);
		return NULL;
	}

	/* The memory cache takes it, dated by the wall clock until it is revalidated. */
	entry = loader_cache_insert(loader, url, &record);
	wb_buffer_release(&bytes);
	if (entry == NULL)
		return NULL;
	entry->wall_clock = 1;

	/* Succeeded: the entry answers or is revalidated like any other. */
	return entry;
}

/*
 * Queues an entry of the memory cache to be stored in the persistent
 * cache, as it is now (its stored time included).  Nothing waits; a
 * failure only means the response is not kept across runs.
 */
static void
loader_cache_persist(
	struct net_loader *loader,
	const struct loader_entry *entry)
{
	struct wb_storage_cache_entry record;
	struct net_cache *disk;

	/* No persistent cache (or one that is left alone). */
	disk = loader_disk(loader);
	if (disk == NULL)
		return;

	/* The entry as a record. */
	memset(&record, 0, sizeof(record));
	record.url = entry->url;
	record.url_length = strlen(entry->url);
	record.content_type = (const char *)entry->content_type.data;
	record.content_type_length = entry->content_type.length;
	record.etag = (const char *)entry->etag.data;
	record.etag_length = entry->etag.length;
	record.headers = (const char *)entry->headers.data;
	record.headers_length = entry->headers.length;
	record.stored = entry->stored_wall;
	record.max_age = entry->max_age;
	if (record.max_age < -1)
		record.max_age = -1;
	record.no_cache = entry->no_cache != 0;
	record.body = entry->body.data;
	record.body_length = entry->body.length;

	/* The cache queues the write; an error leaves the response in memory only. */
	(void)net_cache_store(disk, &record);
}

/*
 * Gives the persistent cache the loader may use now: the one it was given,
 * or NULL for none, and while the engine records or replays its exchanges
 * (a response the disk answered would be missing from the recording, and a
 * replay must not depend on what an earlier run kept).
 */
static struct net_cache *
loader_disk(
	const struct net_loader *loader)
{
	int recording;
	int replaying;

	/* A recording or a replay leaves the persistent cache alone. */
	recording = net_record_recording();
	if (recording)
		return NULL;
	replaying = net_record_replaying();
	if (replaying)
		return NULL;

	/* Succeeded: the cache the loader was given. */
	return loader->disk;
}

/* Reads the wall clock, in milliseconds since 1970 UTC. */
static int64_t
loader_wall(void)
{
	/* The wall clock. */
	return wb_os_wall_ns() / INT64_C(1000000);
}

/* Takes an entry out of the cache and frees it (no request revalidates it any more). */
static void
loader_cache_free(
	struct net_loader *loader,
	struct loader_entry *entry)
{
	struct loader_entry **link;
	struct net_request *request;

	/* Unlinked. */
	for (link = &loader->cache; *link != NULL; link = &(*link)->next) {
		if (*link == entry) {
			*link = entry->next;
			break;
		}
	}

	/* The requests that revalidate it no longer do. */
	for (request = loader->requests; request != NULL; request = request->next) {
		if (request->validating == entry)
			request->validating = NULL;
	}

	/* Its bytes, then it. */
	loader->cache_bytes -= loader_entry_bytes(entry);
	wb_stats_memory_add(WB_MEMORY_NET, -(int64_t)loader_entry_bytes(entry));
	free(entry->url);
	wb_buffer_release(&entry->content_type);
	wb_buffer_release(&entry->body);
	wb_buffer_release(&entry->etag);
	wb_buffer_release(&entry->headers);
	free(entry);
}

/* Tells how many bytes of the cache an entry takes: its body and its header lines. */
static size_t
loader_entry_bytes(
	const struct loader_entry *entry)
{
	/* The bytes the entry holds that count against LOADER_CACHE_MAX. */
	return entry->body.length + entry->headers.length;
}

/* Drops the least recently used entries until the bodies and header lines fit; the entry to keep is never dropped. */
static void
loader_cache_trim(
	struct net_loader *loader,
	const struct loader_entry *keep)
{
	struct loader_entry *last;

	/* The last entry of the list goes, while the cache is too large. */
	while (loader->cache_bytes > LOADER_CACHE_MAX) {
		last = loader->cache;
		while (last->next != NULL)
			last = last->next;
		if (last == keep)
			break;
		loader_cache_free(loader, last);
	}
}

/* Tells how a character sorts among the ASCII letters: its lower case, or itself. */
static int
loader_ascii_lower(
	int character)
{
	/* An upper case letter. */
	if (character >= 'A' && character <= 'Z')
		return character - 'A' + 'a';

	/* Anything else is as it is. */
	return character;
}

/* Tells whether a name of length bytes is the lower case word (ASCII, without regard to case). */
static int
loader_header_is(
	const unsigned char *name,
	size_t length,
	const char *word)
{
	size_t at;

	/* Each character of the name against the word's. */
	for (at = 0;
	     at < length;
	     at++) {
		if (word[at] == '\0')
			return 0;
		if (loader_ascii_lower(name[at]) != word[at])
			return 0;
	}

	/* The word must end where the name does. */
	if (word[length] != '\0')
		return 0;

	/* Succeeded: the name is the word. */
	return 1;
}

/* Tells whether a name of length bytes starts with the lower case prefix (ASCII, without regard to case). */
static int
loader_header_starts(
	const unsigned char *name,
	size_t length,
	const char *prefix)
{
	size_t at;

	/* Each character of the prefix against the name's. */
	for (at = 0;
	     prefix[at] != '\0';
	     at++) {
		if (at >= length)
			return 0;
		if (loader_ascii_lower(name[at]) != prefix[at])
			return 0;
	}

	/* Succeeded: the name starts with the prefix. */
	return 1;
}

/*
 * Finds where the header field that starts at `at` ends: after its LF,
 * and after the lines that follow it when they start with a space or a tab
 * (a folded field).  *name_length is the length of the name before the
 * first ':' (0 for a field without one).
 */
static size_t
loader_header_next(
	const unsigned char *data,
	size_t length,
	size_t at,
	size_t *name_length)
{
	size_t end;

	/* The name ends at the first ':' of the field's first line, which ends at its LF. */
	*name_length = 0;
	end = at;
	while (end < length && data[end] != '\n') {
		if (data[end] == ':' && *name_length == 0)
			*name_length = end - at;
		end++;
	}
	if (end < length)
		end++;

	/* A line that starts with a space or a tab goes on with the field. */
	while (end < length && (data[end] == ' ' || data[end] == '\t')) {
		while (end < length && data[end] != '\n')
			end++;
		if (end < length)
			end++;
	}

	/* Succeeded: the field is [at, end). */
	return end;
}

/* Tells whether a header name is one of the names, or starts with one of the prefixes (all lower case). */
static int
loader_header_named(
	const unsigned char *name,
	size_t length,
	const char *const *names,
	size_t count,
	const char *const *prefixes,
	size_t prefix_count)
{
	size_t index;
	int same;

	/* A name that is listed. */
	for (index = 0;
	     index < count;
	     index++) {
		same = loader_header_is(name, length, names[index]);
		if (same)
			return 1;
	}

	/* A name that starts like a listed prefix. */
	for (index = 0;
	     index < prefix_count;
	     index++) {
		same = loader_header_starts(name, length, prefixes[index]);
		if (same)
			return 1;
	}

	/* Succeeded: the name is not listed. */
	return 0;
}

/* The header fields a cache does not keep: those of one connection or one exchange, cookies and security state of the origin. */
static const char *const loader_unstored[] = {
	"connection",
	"proxy-connection",
	"keep-alive",
	"te",
	"trailer",
	"transfer-encoding",
	"upgrade",
	"www-authenticate",
	"proxy-authenticate",
	"proxy-authentication-info",
	"set-cookie",
	"set-cookie2",
	"clear-site-data",
	"strict-transport-security"
};

/* The header fields a 304 does not replace in the kept response. */
static const char *const loader_not_updated[] = {
	"content-location",
	"content-md5",
	"etag",
	"content-encoding",
	"content-range",
	"content-type",
	"content-length",
	"x-frame-options",
	"x-xss-protection"
};

/* The prefixes of the header fields a 304 does not replace. */
static const char *const loader_not_updated_prefixes[] = {
	"x-content-",
	"x-webkit-"
};

/* Tells whether a field of a 304 replaces the kept response's field of its name: it has a name that neither table excludes. */
static int
loader_header_updates(
	const unsigned char *name,
	size_t length)
{
	int listed;

	/* A field without a name replaces nothing. */
	if (length == 0)
		return 0;

	/* A field a cache does not keep. */
	listed = loader_header_named(name, length, loader_unstored, sizeof(loader_unstored) / sizeof(loader_unstored[0]), NULL, 0);
	if (listed)
		return 0;

	/* A field a 304 does not replace. */
	listed = loader_header_named(name, length, loader_not_updated, sizeof(loader_not_updated) / sizeof(loader_not_updated[0]), loader_not_updated_prefixes, sizeof(loader_not_updated_prefixes) / sizeof(loader_not_updated_prefixes[0]));
	if (listed)
		return 0;

	/* Succeeded: the field updates. */
	return 1;
}

/* Tells whether two header names are the same, without regard to the case of ASCII letters. */
static int
loader_header_same(
	const unsigned char *left,
	size_t left_length,
	const unsigned char *right,
	size_t right_length)
{
	size_t at;

	/* Names of different lengths differ. */
	if (left_length != right_length)
		return 0;

	/* Each character. */
	for (at = 0;
	     at < left_length;
	     at++) {
		if (loader_ascii_lower(left[at]) != loader_ascii_lower(right[at]))
			return 0;
	}

	/* Succeeded: the names are the same. */
	return 1;
}

/*
 * Copies the header lines of a response that a cache keeps into kept
 * (appending): every field but the ones named in loader_unstored, and a
 * line without a name.  Returns 0 or ENOMEM.
 */
static int
loader_headers_keep(
	const struct wb_buffer *headers,
	struct wb_buffer *kept)
{
	size_t at;
	size_t end;
	size_t name_length;
	int unstored;
	int error;

	/* Each field in turn. */
	at = 0;
	while (at < headers->length) {
		end = loader_header_next(headers->data, headers->length, at, &name_length);

		/* A field that has a name and is not one a cache leaves out is copied. */
		unstored = 1;
		if (name_length != 0) {
			unstored = loader_header_named(headers->data + at, name_length, loader_unstored, sizeof(loader_unstored) / sizeof(loader_unstored[0]), NULL, 0);
		}
		if (!unstored) {
			error = wb_buffer_append(kept, headers->data + at, end - at);
			if (error != 0)
				return error;
		}
		at = end;
	}

	/* Succeeded: kept has the fields. */
	return 0;
}

/*
 * Makes the header lines of a kept response after a 304: the kept fields
 * the 304 does not replace, then the 304's fields that update (all values
 * of a name replace all the kept ones).  *cache_control is set to 1 when
 * the 304 gave a Cache-Control field.  Returns 0 or ENOMEM.
 */
static int
loader_headers_merge(
	const struct wb_buffer *stored,
	const struct wb_buffer *fresh,
	struct wb_buffer *merged,
	int *cache_control)
{
	size_t at;
	size_t end;
	size_t name_length;
	size_t fresh_at;
	size_t fresh_end;
	size_t fresh_name_length;
	int replaced;
	int updates;
	int same;
	int error;

	/* Each kept field stays unless a field of the 304 replaces it. */
	at = 0;
	while (at < stored->length) {
		end = loader_header_next(stored->data, stored->length, at, &name_length);

		/* Looked for among the 304's fields that update. */
		replaced = 0;
		fresh_at = 0;
		while (!replaced && name_length != 0 && fresh_at < fresh->length) {
			fresh_end = loader_header_next(fresh->data, fresh->length, fresh_at, &fresh_name_length);
			updates = loader_header_updates(fresh->data + fresh_at, fresh_name_length);
			if (updates) {
				same = loader_header_same(stored->data + at, name_length, fresh->data + fresh_at, fresh_name_length);
				if (same)
					replaced = 1;
			}
			fresh_at = fresh_end;
		}

		/* A field nothing replaces. */
		if (!replaced) {
			error = wb_buffer_append(merged, stored->data + at, end - at);
			if (error != 0)
				return error;
		}
		at = end;
	}

	/* The 304's fields that update follow. */
	at = 0;
	while (at < fresh->length) {
		end = loader_header_next(fresh->data, fresh->length, at, &name_length);
		updates = loader_header_updates(fresh->data + at, name_length);
		if (updates) {
			error = wb_buffer_append(merged, fresh->data + at, end - at);
			if (error != 0)
				return error;
			same = loader_header_is(fresh->data + at, name_length, "cache-control");
			if (same)
				*cache_control = 1;
		}
		at = end;
	}

	/* Succeeded: merged has the fields. */
	return 0;
}

/* Does a client's dispatch (net_loader_client_dispatch_until), each callback between the units begin and end make, when given. */
static int
loader_client_dispatch(
	struct net_loader_client *client,
	uint64_t deadline,
	net_loader_unit_begin begin,
	net_loader_unit_end end,
	void *context)
{
	struct net_loader *loader;
	struct net_request *taken;
	struct net_request *request;
	struct net_request *last;
	void *unit;
	uint64_t now;

	/* The ended requests, all of them, each with whether it was aborted, and the client is told of the next news again. */
	loader = client->loader;
	wb_mutex_lock(&loader->lock);

	taken = client->completed;
	client->completed = NULL;
	client->completed_last = NULL;
	client->notified = 0;
	for (request = taken; request != NULL; request = request->queue_next)
		request->aborted = request->asked_cancel;

	wb_mutex_unlock(&loader->lock);

	/* Each request in turn: its callback, then it goes. */
	while (taken != NULL) {
		request = taken;
		taken = request->queue_next;

		/* One cancelled or aborted meanwhile, even by an earlier callback, only goes (an abort still counted). */
		if (!request->dropped && !request->aborted) {
			request->delivered = 1;
			client->pending--;
			unit = NULL;
			if (begin != NULL)
				unit = begin(context);
			if (request->done != NULL)
				request->done(request->context, request);
			if (end != NULL)
				end(context, unit);
		} else if (!request->dropped) {
			client->pending--;
		}

		/* The request is freed. */
		loader_forget(request);
		loader_free(request);

		/* Past the deadline the rest wait. */
		now = wb_os_monotonic_ns();
		if (taken != NULL && now >= deadline)
			break;
	}

	/* Nothing left. */
	if (taken == NULL)
		return 0;

	/* The rest go back before any that ended meanwhile. */
	for (last = taken; last->queue_next != NULL; last = last->queue_next)
		;
	wb_mutex_lock(&loader->lock);
	last->queue_next = client->completed;
	if (client->completed == NULL)
		client->completed_last = last;
	client->completed = taken;
	wb_mutex_unlock(&loader->lock);
	return 1;
}
