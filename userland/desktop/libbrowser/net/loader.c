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
 * the end of the connection) says it is complete, its interim responses
 * taken out.  The response is parsed
 * as the synchronous fetch parses it (http.c); a redirect starts the
 * request again at its Location.  A request that makes no progress for
 * LOADER_TIMEOUT fails with ETIMEDOUT; a connection that stays silent for
 * LOADER_CONNECT_STEP gives way to the next address, if there is one.
 *
 * Connections are kept: a response that leaves its
 * connection open, with nothing after its end, puts it in the loader's pool
 * of idle connections, by scheme, host and port, and the next request to the
 * same place takes it instead of connecting again (one the server has sent
 * something on or closed while it was idle is closed instead; one it closes
 * as the request goes out is replaced once by a new one).  At most LOADER_PER_HOST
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
#include "net/loader-private.h"
#include "base/os-net.h"
#include "base/os-system.h"
#include "base/os-time.h"
#include "base/stats.h"
#include "base/watch.h"
#include "base/thread.h"
#include "storage/records.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int loader_client_dispatch(struct net_loader_client *client, uint64_t deadline, net_loader_unit_begin begin, net_loader_unit_end end, void *context);
static void loader_release(struct net_loader *loader);
static void loader_free_queue(struct net_request *queue);
static void loader_forget(struct net_request *request);
static void loader_abort_marked(struct net_request *request);
#ifdef WORKER_TEST_WAIT_DELAY_US
static void loader_test_wait_delay(void);
#endif
static void loader_unlink_live(struct net_request *request);
static void loader_move(struct net_request *request, struct net_loader_client *to);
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
static int loader_frame(struct net_request *request);
static int loader_finish_streamed(struct net_request *request, int ended);
static void loader_close(struct net_request *request);
static void loader_watch(const struct net_request *request, int error);
static void loader_retire(struct net_request *request);
static void loader_expire(struct net_request *request);
static int loader_shareable(const struct net_request *request);
static struct net_request *loader_leader(struct net_request *request);
static void loader_release_followers(struct net_request *leader, int how);
static int loader_follow_over(const struct net_request *request, uint64_t now, uint64_t *until);
static void loader_follow_check(struct net_loader *loader, uint64_t now);
static int loader_answer_unkept(const struct net_http_caching *caching, int validating);
static void loader_reap(struct net_loader *loader);
static void loader_free(struct net_request *request);
static int loader_retry(struct net_request *request);
static int loader_active(const struct net_loader *loader, const char *key);
static size_t loader_connections(const struct net_loader *loader, const struct net_request *except);
static void loader_keep(struct net_request *request);
static int loader_idle_quiet(const struct loader_connection *kept);
static void loader_idle_close(struct loader_connection *kept);
static void loader_expire_idle(struct net_loader *loader, uint64_t now);
static struct loader_entry *loader_cache_find(struct net_loader *loader, const char *url);
static int64_t loader_cache_left(const struct loader_entry *entry, uint64_t now);
static int loader_cache_fresh(const struct loader_entry *entry, uint64_t now);
static int loader_cache_answer(struct net_request *request, const struct loader_entry *entry);
static void loader_cache_store(struct net_request *request);
static void loader_cache_free(struct net_loader *loader, struct loader_entry *entry);
static struct loader_entry *loader_cache_insert(struct net_loader *loader, const char *url, const struct wb_storage_cache_entry *record, const struct wb_buffer *vary, int memory_only, int credentialed);
static struct loader_entry *loader_cache_load(struct net_loader *loader, const char *url);
static void loader_cache_persist(struct net_loader *loader, const struct loader_entry *entry);
static size_t loader_entry_bytes(const struct loader_entry *entry);
static void loader_cache_trim(struct net_loader *loader, const struct loader_entry *keep);
static void loader_cache_use(struct net_request *request, const struct net_send *send);
static void loader_cache_invalidate(struct net_request *request);
static int loader_request_text(struct net_request *request, const char *extra, struct wb_buffer *out);
static void loader_heard_cookies(struct net_request *request, const unsigned char *raw, size_t length);
static int loader_value_token(const char *value, size_t length, const char *token);
static int loader_lines_have(const char *lines, const char *name);
static int loader_lines_value(const char *lines, const char *name, size_t name_length, struct wb_buffer *out);
static int loader_vary_names(const char *headers, struct wb_buffer *names);
static int loader_vary_key(const char *names, const char *text, struct wb_buffer *key, int *others, int *any);
static int loader_vary_response_key(const char *headers, const char *text, struct wb_buffer *key, int *others, int *any);
static int loader_vary_matches(struct net_request *request, const struct loader_entry *entry);
static int loader_vary_changed(struct net_request *request, const struct loader_entry *entry);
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
 * a plain GET).  Only a GET without a body or a conditional or range line
 * is answered from or kept in the cache (as its cache mode says), and a
 * redirect of a POST becomes a GET as a browser's does.  A request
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
	error = loader_start(client, url, kind, send, 0, done, NULL, context, NULL, request);
	return error;
}

/*
 * Starts a request of a client as net_loader_client_send does, and also
 * calls progress (from the client's dispatch, before done) while its
 * response is still coming: any number of times, or never (a cache's answer,
 * a replay and the answers of requests the loader does not run come with
 * done alone).  Each time, net_request_take_progress gives what the response
 * is so far; done still gives the whole.
 */
int
net_loader_client_send_progress(
	struct net_loader_client *client,
	const char *url,
	int kind,
	const struct net_send *send,
	net_request_done done,
	net_request_progress progress,
	void *context,
	struct net_request **request)
{
	int error;

	/* A request called back, and told of its progress. */
	error = loader_start(client, url, kind, send, 0, done, progress, context, NULL, request);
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
	error = loader_start(client, url, kind, send, 1, NULL, NULL, NULL, NULL, request);
	return error;
}

/*
 * Makes a request of a client (called back, or waited for; a WebSocket's
 * when channel is given) and hands it to the network thread.
 */
int
loader_start(
	struct net_loader_client *client,
	const char *url,
	int kind,
	const struct net_send *send,
	int waited,
	net_request_done done,
	net_request_progress progress,
	void *context,
	const struct net_socket_open *channel,
	struct net_request **request)
{
	struct net_loader *loader;
	struct net_request *made;
	int is_web;
	int differs;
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
	made->on_progress = progress;
	made->teller = progress;
	made->context = context;
	made->cache_write = 1;
	made->cache_read = 1;
	wb_buffer_init(&made->request);
	wb_buffer_init(&made->raw);
	wb_buffer_init(&made->given_headers);
	wb_buffer_init(&made->given_url);
	wb_buffer_init(&made->given_bytes);
	wb_buffer_init(&made->hop_stopped);
	net_response_init(&made->response);

	/* What a script added: the method, the header lines and the body, copied. */
	if (send != NULL) {
		made->credentials = send->credentials;
		made->redirect_manual = send->redirect == NET_REDIRECT_MANUAL;
		made->cookies_off = send->credentials == NET_CREDENTIALS_OMIT;
		if (send->method != NULL)
			made->method = strdup(send->method);
		if (send->headers != NULL)
			made->headers = strdup(send->headers);
		if (send->referrer != NULL)
			made->referrer = strdup(send->referrer);
		made->referrer_policy = send->referrer_policy;
		if (send->cookie_site != NULL)
			made->cookie_site = strdup(send->cookie_site);
		if (send->cookie_initiator != NULL)
			made->cookie_initiator = strdup(send->cookie_initiator);
		if (send->origin != NULL)
			made->origin = strdup(send->origin);
		made->once = send->once;
		made->hop_check = send->hop_check;
		if (send->hop_rules != NULL)
			made->hop_rules = strdup(send->hop_rules);
		made->cookie_top_level = send->cookie_top_level;
		made->from_secure = send->from_secure;
		made->mode = send->mode;
		made->frame = send->frame;
		made->scripted = send->scripted;
		made->worker = send->worker;
		made->track = send->track;
		made->speculative = send->speculative != 0;
		made->background = kind == NET_FETCH_IMAGE ? send->background : 0;
		if (send->body != NULL && send->body_length > 0) {
			made->body = malloc(send->body_length);
			if (made->body != NULL) {
				memcpy(made->body, send->body, send->body_length);
				made->body_length = send->body_length;
			}
		}

		/* A copy that could not be made fails the request. */
		if ((send->method != NULL && made->method == NULL) || (send->headers != NULL && made->headers == NULL) || (send->referrer != NULL && made->referrer == NULL)
		    || (send->cookie_site != NULL && made->cookie_site == NULL) || (send->cookie_initiator != NULL && made->cookie_initiator == NULL)
		    || (send->origin != NULL && made->origin == NULL) || (send->body != NULL && send->body_length > 0 && made->body == NULL)
		    || (send->hop_rules != NULL && made->hop_rules == NULL)) {
			loader_free(made);
			return ENOMEM;
		}

		/* Whether a body was given, even an empty one. */
		made->has_body = send->body != NULL;

		/* What of the cache it uses. */
		loader_cache_use(made, send);
	}

	/* What a WebSocket keeps, before the network thread can see the request. */
	if (channel != NULL) {
		error = loader_ws_open(made, channel);
		if (error != 0) {
			loader_free(made);
			return error;
		}
	}

	/* Its URL, which must be http or https (ws or wss for a WebSocket). */
	error = net_url_parse(url, strlen(url), NULL, &made->url);
	if (error != 0) {
		loader_free(made);
		return error;
	}

	/* Only http and https are fetched, and only ws and wss opened. */
	if (channel != NULL) {
		differs = strcmp(made->url.scheme, "ws");
		if (differs != 0)
			differs = strcmp(made->url.scheme, "wss");
		is_web = differs == 0;
	} else {
		is_web = net_http_is_web(made->url.scheme);
	}
	if (!is_web) {
		loader_free(made);
		return EPROTONOSUPPORT;
	}

#ifdef WORKER_TEST_WAIT_DELAY_US
	/* A test build holds a request that is to be waited for apart from the refusal of its client. */
	if (waited)
		loader_test_wait_delay();
#endif

	/* Handed to the network thread, which begins it, and one of the client's live requests. */
	wb_mutex_lock(&loader->lock);

	/*
	 * A client whose thread is asked to end starts nothing to be waited for,
	 * looked at under the same lock as the refusal is set, so no wait can
	 * begin after it: the request is in no list yet, and goes at once.
	 */
	if (waited && client->waits_refused) {
		wb_mutex_unlock(&loader->lock);

		loader_free(made);
		return ECANCELED;
	}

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
	if (!request->uncounted)
		request->client->pending--;

	/* The network thread is asked to close its connection and hand it back. */
	wb_mutex_lock(&loader->lock);

	request->asked_cancel = 1;
	loader->cancel_asked = 1;

	wb_mutex_unlock(&loader->lock);

	/* The network thread wakes to do so. */
	loader_poke(loader);
}

/* Tells whether a request was cancelled (its callbacks are not called any more), for its client's thread. */
int
net_request_cancelled(
	const struct net_request *request)
{
	/* The client thread's own mark. */
	return request->dropped;
}

/*
 * Tells whether a request has ended and waits for the dispatch that calls its
 * callback, for its client's thread.
 */
int
net_request_ended(
	const struct net_request *request)
{
	struct net_loader *loader;
	int ended;

	/* One called back already, or one whose callback is never called. */
	if (request->delivered || request->dropped)
		return 0;

	/* The network thread says that it ended under the lock. */
	loader = request->loader;
	wb_mutex_lock(&loader->lock);

	ended = request->finished;

	wb_mutex_unlock(&loader->lock);

	/* Whether its callback is to come. */
	return ended;
}

/*
 * Lets a speculative request that something now needs wait for its place
 * as the others do (it went behind them, net_send); one that has its place
 * already goes on as it is.
 */
void
net_request_urge(
	struct net_request *request)
{
	struct net_loader *loader;

	/* Nothing to urge: none, one called back already, or one cancelled. */
	if (request == NULL || request->delivered || request->dropped)
		return;

	/* The network thread is asked to let it go with the others. */
	loader = request->loader;
	wb_mutex_lock(&loader->lock);

	request->asked_urge = 1;
	loader->urge_asked = 1;

	wb_mutex_unlock(&loader->lock);

	/* The network thread wakes to take it before a place is next given. */
	loader_poke(loader);
}

/*
 * Has an image wait for its place as far behind the other images as asked
 * (0 to NET_BACKGROUND_LAST); one that has its place already goes on, and
 * the server of its HTTP/2 stream is told.
 */
void
net_request_background(
	struct net_request *request,
	int background)
{
	struct net_loader *loader;

	/* Nothing to place: none, one called back already, one cancelled, or no image. */
	if (request == NULL || request->delivered || request->dropped || request->kind != NET_FETCH_IMAGE)
		return;

	/* The network thread is asked to place it. */
	loader = request->loader;
	wb_mutex_lock(&loader->lock);

	request->asked_background = background;
	request->asked_place = 1;
	loader->urge_asked = 1;

	wb_mutex_unlock(&loader->lock);

	/* The network thread wakes to take it before a place is next given. */
	loader_poke(loader);
}

/*
 * Has a request end with ETIMEDOUT if it has not ended by a time of
 * wb_os_monotonic_ns, whatever it is doing then; its callback is called as
 * at any end.  From its client's thread, or one that cannot run beside it,
 * before its callback.
 */
void
net_request_expire(
	struct net_request *request,
	uint64_t when_ns)
{
	struct net_loader *loader;

	/* Nothing to end: none, one called back already, or one cancelled. */
	if (request == NULL || request->delivered || request->dropped)
		return;

	/* The network thread is told of the time, on its own clock. */
	loader = request->loader;
	wb_mutex_lock(&loader->lock);

	request->asked_expiry = when_ns / 1000000U;
	loader->expiry_asked = 1;

	wb_mutex_unlock(&loader->lock);

	/* The network thread wakes to take it. */
	loader_poke(loader);
}

/*
 * Leaves a request out of its client's pending count, for one whose end
 * nothing waits for (net_loader_pending and net_loader_client_pending do
 * not tell it); its callback is called all the same.  From its client's
 * thread, before its callback.
 */
void
net_request_uncount(
	struct net_request *request)
{
	/* Nothing to leave out, or one that no longer counts. */
	if (request == NULL || request->uncounted || request->delivered || request->dropped)
		return;

	/* It no longer counts. */
	request->uncounted = 1;
	request->client->pending--;
}

/*
 * Marks a request as one that goes on when what made it goes (Fetch's
 * keepalive): net_loader_client_keep moves it to the loader's own client
 * and net_loader_keep_only leaves it alone.  From its client's thread.
 */
void
net_request_keep(
	struct net_request *request)
{
	/* Nothing to mark. */
	if (request == NULL)
		return;

	/* It goes on. */
	request->kept = 1;
}

/*
 * Makes a request another client's: its callbacks run from that client's
 * dispatch from now on.  Called once nothing dispatches the client it
 * leaves (its thread is over), from the new client's thread.
 */
void
net_request_move(
	struct net_request *request,
	struct net_loader_client *client)
{
	struct net_loader *loader;

	/* Nothing to move: none, one called back already, or one cancelled. */
	if (request == NULL || request->delivered || request->dropped)
		return;

	/* The lists of the two clients, which the network thread reads, change under the lock. */
	loader = client->loader;
	wb_mutex_lock(&loader->lock);

	loader_move(request, client);

	wb_mutex_unlock(&loader->lock);
}

/*
 * Gives a live request to another client of its loader, with other callbacks.
 *
 * What waits for the dispatch moves with it, and its callbacks run from the
 * new client's dispatch from now on; the new client's thread dispatches once
 * after it was told of the request, as it may have news already.  From the
 * thread of the client it is of (also from its own progress callback).
 * Returns 0; EINVAL for a request or a new callback that is not told of
 * progress, one waited for, or a client of another loader; EALREADY when it
 * has ended, and stays where it is.
 */
int
net_request_give(
	struct net_request *request,
	struct net_loader_client *client,
	net_request_done done,
	net_request_progress progress,
	void *context,
	int stream)
{
	struct net_loader *loader;

	/* Only one that hands its response over in parts, to a callback that reads it. */
	if (request == NULL || client == NULL || progress == NULL)
		return EINVAL;
	if (request->on_progress == NULL || request->waited || client->loader != request->loader)
		return EINVAL;

	/* One called back, cancelled or ended stays. */
	if (request->delivered || request->dropped)
		return EALREADY;

	/* The lists and the callbacks change under the lock the network thread hands requests over under. */
	loader = request->loader;
	wb_mutex_lock(&loader->lock);

	if (request->finished) {
		wb_mutex_unlock(&loader->lock);
		return EALREADY;
	}

	request->done = done;
	request->teller = progress;
	request->context = context;
	if (stream)
		request->streaming = 1;
	loader_move(request, client);

	wb_mutex_unlock(&loader->lock);

	/* Succeeded: the request is the new client's. */
	return 0;
}

/* The loader a request is of. */
struct net_loader *
net_request_loader(
	struct net_request *request)
{
	/* Its loader, fixed when it was made. */
	return request->loader;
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

/*
 * Tells whether the request that brought a response, after its redirects, was a
 * POST (one a redirect turned into a GET was not).
 */
int
net_request_posted(
	const struct net_request *request)
{
	int differs;

	/* No method is a GET. */
	if (request->method == NULL)
		return 0;
	differs = strcmp(request->method, "POST");
	if (differs != 0)
		return 0;

	/* It posted. */
	return 1;
}

/*
 * Gives the URL of the redirect that a request's rules refused, valid in its callback; NULL when none did.
 */
const char *
net_request_stopped(
	const struct net_request *request)
{
	/* Nothing is kept until a hop is refused. */
	if (request->hop_stopped.length == 0)
		return NULL;

	/* The refused URL. */
	return wb_buffer_string(&request->hop_stopped);
}

/* Gives a request's response (its final URL, status, Content-Type and body), valid in its callback. */
const struct net_response *
net_request_response(
	const struct net_request *request)
{
	/* The response the request read. */
	return &request->response;
}

/*
 * Moves a request's response body out, so a large one that goes on to
 * another owner is not copied.  Valid only in the request's callback: the
 * network thread's last reads of the body (the record of it, the cache's
 * copy) are done before the callback.
 */
void
net_request_take_body(
	struct net_request *request,
	struct wb_buffer *body)
{
	/* The caller has the bytes, and the response an empty body. */
	*body = request->response.body;
	wb_buffer_init(&request->response.body);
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
 * Waits for a request, made to be waited for or called back, until it
 * finished (ended, or came back aborted), from its client's thread.  Returns
 * how it ended (0, an errno value, ECANCELED for an abort); its response and
 * reason are then read as a called-back request's are.  A client that refuses
 * waits (net_loader_client_refuse_waits) has it aborted, before the wait or
 * during it.
 */
int
net_request_wait(
	struct net_request *request)
{
	struct net_loader *loader;
	int refused;
	int error;

	/* From now on a refusal of the client's waits aborts it; one that came already aborts it here. */
	loader = request->loader;
	wb_mutex_lock(&loader->lock);

	request->waiting = 1;
	refused = request->client->waits_refused;
	if (refused)
		loader_abort_marked(request);

	wb_mutex_unlock(&loader->lock);

	/* The network thread wakes to close it. */
	if (refused)
		loader_poke(loader);

	/* The network thread marks it finished and wakes every waiter. */
	wb_mutex_lock(&loader->lock);

	while (!request->finished)
		wb_cond_wait(&loader->changed, &loader->lock);
	request->waiting = 0;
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
	if (!request->uncounted)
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
	client->progressed = NULL;
	client->progressed_last = NULL;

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
 * Moves every request of a client that goes on without it (net_request_keep)
 * to the loader's own client, before the client is closed.  Called once the
 * client's thread is over, from the loader's own client's thread.
 */
void
net_loader_client_keep(
	struct net_loader_client *client)
{
	struct net_loader *loader;
	struct net_request *request;
	struct net_request *following;

	/* Nothing to move: no client, or the own one already. */
	if (client == NULL || client->own)
		return;

	/* Each kept one that has not been cancelled. */
	loader = client->loader;
	wb_mutex_lock(&loader->lock);

	for (request = client->live; request != NULL; request = following) {
		following = request->live_next;
		if (request->kept && !request->dropped)
			loader_move(request, &loader->own);
	}

	wb_mutex_unlock(&loader->lock);
}

/*
 * Aborts every request of the loader's own client that does not go on
 * (net_request_keep), the ended ones waiting for their callbacks too, so
 * that a dispatch from now on calls back only the kept ones.  From the own
 * client's thread, before the loader is handed to another.
 */
void
net_loader_keep_only(
	struct net_loader *loader)
{
	struct net_request *request;

	/* The marks, under the lock. */
	wb_mutex_lock(&loader->lock);

	for (request = loader->own.live; request != NULL; request = request->live_next) {
		if (!request->kept) {
			request->asked_cancel = 1;
			loader->cancel_asked = 1;
		}
	}

	wb_mutex_unlock(&loader->lock);

	/* The network thread wakes to close them. */
	loader_poke(loader);
}

/*
 * Has the loader's own client told of its news through another call (the
 * one before is not called once this returns), for a loader that another
 * thread is to dispatch.
 */
void
net_loader_set_notify(
	struct net_loader *loader,
	net_loader_notify notify,
	void *context)
{
	/* A call of the one before that runs now ends first. */
	wb_mutex_lock(&loader->lock);

	while (loader->own.telling != 0)
		wb_cond_wait(&loader->changed, &loader->lock);
	loader->own.notify = notify;
	loader->own.notify_context = context;
	loader->own.notified = 0;

	wb_mutex_unlock(&loader->lock);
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
 * From any thread: every request of the client that is waited for, or whose
 * thread is waiting for it, ends with ECANCELED, and no later one starts to
 * be waited for, so a thread that is asked to end never stops at a wait
 * again.
 */
void
net_loader_client_refuse_waits(
	struct net_loader_client *client)
{
	struct net_loader *loader;
	struct net_request *request;

	/* The mark and the aborts under the one lock a request is handed over under. */
	loader = client->loader;
	wb_mutex_lock(&loader->lock);

	client->waits_refused = 1;
	for (request = client->live; request != NULL; request = request->live_next) {
		if (request->waited || request->waiting)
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
 * Tells how many requests a client still holds: under way, or ended and
 * not dispatched or released yet.  Unlike the pending count it has the
 * cancelled and uncounted ones too, whose memory closing the client would
 * free while whoever started them may still point at them.
 */
size_t
net_loader_client_live(
	struct net_loader_client *client)
{
	struct net_loader *loader;
	size_t live;

	/* The client's count, under the lock the network thread changes it under. */
	loader = client->loader;
	wb_mutex_lock(&loader->lock);

	live = client->live_count;

	wb_mutex_unlock(&loader->lock);
	return live;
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
uint64_t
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
void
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

	/* The HTTP/2 connections, ended before the requests whose streams they carry are freed, and the places' protocols. */
	loader_h2_release(loader, 1);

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
	struct net_request *request;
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

	/* The WebSockets still open say goodbye. */
	for (request = loader->requests; request != NULL; request = request->next) {
		if (!request->retired)
			loader_ws_leave(request);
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

	/* So do the HTTP/2 connections that gave way. */
	loader_h2_resume(loader);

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

		/* Else the HTTP/2 connection whose socket it is. */
		if (request == NULL)
			loader_h2_ready(loader, loader->items[index].socket);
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
	int urged;
	int error;
	int stop;

	/* The new requests and the cancels, marked while the caller cannot change them. */
	wb_mutex_lock(&loader->lock);

	taken = loader->incoming;
	loader->incoming = NULL;
	loader->incoming_last = NULL;

	/* A new request may have been cancelled, urged, or given its time, already. */
	for (request = taken; request != NULL; request = request->queue_next) {
		request->cancelled = request->asked_cancel;
		request->expiry = request->asked_expiry;
		if (request->asked_urge)
			request->speculative = 0;
		if (request->asked_place)
			request->background = request->asked_background;
		request->asked_place = 0;
	}

	/* The running requests whose urge was asked wait as the others do, and an image waits as far behind the others as was asked. */
	urged = loader->urge_asked;
	if (loader->urge_asked) {
		for (request = loader->requests; request != NULL; request = request->next) {
			if (request->asked_urge)
				request->speculative = 0;
			if (request->asked_place)
				request->background = request->asked_background;
			request->asked_place = 0;
		}
		loader->urge_asked = 0;
	}

	/* The running requests given a time to end by. */
	if (loader->expiry_asked) {
		for (request = loader->requests; request != NULL; request = request->next)
			request->expiry = request->asked_expiry;
		loader->expiry_asked = 0;
	}

	/* The running requests whose cancel was asked. */
	if (loader->cancel_asked) {
		for (request = loader->requests; request != NULL; request = request->next) {
			if (request->asked_cancel)
				request->cancelled = 1;
		}

		/* Marks the asks as seen. */
		loader->cancel_asked = 0;
	}

	/* A held request whose client took what waited for it is read on, with its time out anew. */
	if (loader->resume_asked) {
		for (request = loader->requests; request != NULL; request = request->next) {
			if (!request->held || request->paused)
				continue;
			request->held = 0;
			request->deadline = loader_clock() + LOADER_TIMEOUT;
			if (request->state == LOADER_EXCHANGING)
				loader_h2_unpause(request);
			else
				request->resume = 1;
		}
		loader->resume_asked = 0;
	}

	/* News a client left on a WebSocket is handed over again at this round. */
	if (loader->news_asked) {
		loader->progress_news = 1;
		loader->news_asked = 0;
	}

	/* The WebSockets a client queued something on write it at the next round. */
	if (loader->socket_asked) {
		for (request = loader->requests; request != NULL; request = request->next) {
			if (request->channel == NULL || !request->channel->asked)
				continue;
			request->channel->asked = 0;
			if (request->state == LOADER_CHANNEL)
				request->resume = 1;
		}
		loader->socket_asked = 0;
	}

	/* Whether net_loader_ring rang: the caller is told at this round. */
	if (loader->rung) {
		loader->rang = 1;
		loader->rung = 0;
	}

	/* Whether the caller ends the loader. */
	stop = loader->stopping;

	wb_mutex_unlock(&loader->lock);

	/* Each running request urged now that has its HTTP/2 stream already: the server is told its new priority. */
	if (urged) {
		for (request = loader->requests; request != NULL; request = request->next) {
			if (!request->cancelled && request->link != NULL)
				loader_h2_reprioritize(request);
		}
	}

	/* Each running request cancelled now: its stream or its connection closed, its place given up, and back to the caller. */
	for (request = loader->requests; request != NULL; request = request->next) {
		if (!request->cancelled || request->retired)
			continue;
		if (request->link != NULL)
			loader_h2_detach(request, 1);
		loader_ws_leave(request);
		loader_close(request);
		loader_release_place(loader, request->key);
		loader_release_followers(request, LOADER_FOLLOWERS_AGAIN);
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

		/* Its secure URL when one is asked for, then its lookup, its connection or the cache's answer; one that cannot begin ends. */
		error = net_http_secure_url(request->kind, request->from_secure, &request->url);
		if (error == 0)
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

	/* Those waiting for another's answer that need not wait any more. */
	loader_follow_check(loader, now);

	/* The idle connections kept too long (HTTP/2 ones too), and the names whose addresses are old. */
	loader_expire_idle(loader, now);
	loader_h2_expire(loader, now);
	loader_names_expire(loader, now);

	/* The requests past the time they had to end by, whatever they are doing. */
	for (request = loader->requests; request != NULL; request = request->next) {
		if (request->cancelled || request->state == LOADER_ENDED || request->expiry == 0 || now < request->expiry)
			continue;
		loader_expire(request);
	}

	/* The requests that made no progress in time (a held one waits for its client, not for the server). */
	for (request = loader->requests; request != NULL; request = request->next) {
		if (request->cancelled || request->held || request->state == LOADER_ENDED || request->state == LOADER_WAITING)
			continue;

		/* A stream of an HTTP/2 connection has its time out moved by its progress. */
		if (request->state == LOADER_EXCHANGING) {
			loader_h2_watch(request, now);
			continue;
		}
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

	/* Nothing ended, nothing rang and no response came in part: nothing to tell. */
	if (loader->ended == NULL && !loader->rang && !loader->progress_news)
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

		/* A called-back one waits for its client's dispatch, after those already waiting; one aborted while its thread waits says so. */
		if (request->waiting && request->cancelled && request->error == 0)
			request->error = ECANCELED;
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
	loader->progress_news = 0;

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
	size_t links;
	size_t count;
	int cut;

	/* The HTTP/2 connections that ended are freed. */
	loader_h2_release(loader, 0);

	/* Room for the two wakers, every request's connection and every HTTP/2 connection, within the most one wait takes. */
	links = loader_h2_links(loader, NULL);
	needed = 2U + links;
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
		if (request->cancelled || request->held || request->socket == WB_OS_SOCKET_NONE || request->wants == 0)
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

	/* Each HTTP/2 connection, when the requests left room. */
	if (!cut)
		count = loader_h2_gather(loader, count, &cut);

	/* The earliest time out, sooner when connections were left out. */
	*timeout = loader_timeout(loader);
	if (cut && (*timeout < 0 || *timeout > LOADER_CUT_WAIT))
		*timeout = LOADER_CUT_WAIT;
	return count;
}

/*
 * Tells how long the network thread may wait before the loader must run
 * anyway (the earliest time out of a request, or the earliest end of an
 * idle connection's keep), in milliseconds, or -1 when there is neither.
 */
static int
loader_timeout(
	const struct net_loader *loader)
{
	const struct net_request *request;
	const struct loader_connection *kept;
	uint64_t earliest;
	uint64_t until;
	uint64_t now;

	/* The earliest deadline of a request that runs, or that waits for another's answer (loader_follow_over). */
	earliest = LOADER_NEVER;
	now = loader_clock();
	for (request = loader->requests; request != NULL; request = request->next) {
		if (!request->cancelled && request->state != LOADER_ENDED && request->expiry != 0 && request->expiry < earliest)
			earliest = request->expiry;
		if (!request->cancelled && request->state == LOADER_WAITING && request->awaits != NULL) {
			if (loader_follow_over(request, now, &until))
				return 0;
			if (until < earliest)
				earliest = until;
			continue;
		}
		if (request->cancelled || request->held || request->state == LOADER_ENDED || request->state == LOADER_WAITING)
			continue;
		if (request->state == LOADER_READY || request->resume)
			return 0;
		if (request->deadline < earliest)
			earliest = request->deadline;
	}

	/* The earliest time an idle connection is closed (loader_expire_idle). */
	for (kept = loader->idle; kept != NULL; kept = kept->next) {
		if (kept->idle_since + LOADER_IDLE < earliest)
			earliest = kept->idle_since + LOADER_IDLE;
	}

	/* An HTTP/2 connection's idle end, or at once for one that gave way. */
	earliest = loader_h2_earliest(loader, earliest);
	if (earliest == 0)
		return 0;

	/* Nothing to time out or close, no time out. */
	if (earliest == LOADER_NEVER)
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
 * fresh; else, over https to a place not known to speak HTTP/1.1 only, as
 * a stream of the place's HTTP/2 connection (or it waits for room on it,
 * or for the one another request opens); else over a kept connection to
 * the place, or, when fewer than LOADER_PER_HOST are open there, over a
 * new one (the host's addresses, kept or looked up on a resolver's
 * thread), offering h2 when the place may speak it; else it waits for one
 * to end.
 */
int
loader_begin(
	struct net_request *request)
{
	struct net_loader *loader;
	struct loader_connection **link;
	struct loader_connection *kept;
	struct loader_link *carrier;
	struct loader_entry *entry;
	struct loader_job *job;
	struct loader_name *name;
	struct net_request *leader;
	struct wb_buffer url;
	char host[256];
	char port_text[16];
	size_t length;
	size_t running;
	uint64_t now;
	int fresh;
	int mode;
	int active;
	int replaying;
	int protocol;
	int submittable;
	int opening;
	int pooled;
	int differs;
	int error;
	int port;
	int held;
	int quiet;

	/* Whether the request held something of its place as it comes here (after a redirect or a retry; not new, nor after a wait). */
	held = request->key[0] != '\0' && request->state != LOADER_WAITING;

	/* Nothing of an exchange under way: not asked, no header lines heard, no cookie of an answer kept. */
	request->asked_at = 0;
	request->heard = 0;
	request->unkept = 0;
	request->cookies_kept = 0;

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

	/*
	 * The URL's entry, in memory or else in the persistent cache, when the request may read the cache; one kept for a
	 * request that went otherwise with its cookies (with them, or without), or one that varies on what the request does
	 * not have, is not the request's.
	 */
	entry = NULL;
	if (request->cache_read) {
		entry = loader_cache_find(loader, wb_buffer_string(&url));
		if (entry == NULL)
			entry = loader_cache_load(loader, wb_buffer_string(&url));
		if (entry != NULL && (entry->credentialed != !request->cookies_off || !loader_vary_matches(request, entry)))
			entry = NULL;
	}

	/* A request that takes only what is kept fails when nothing is. */
	wb_buffer_release(&url);
	mode = request->cache_mode;
	if (mode == NET_CACHE_ONLY_IF_CACHED && entry == NULL)
		return ENOENT;

	/* Whether the entry may be used as it is: by its freshness, always (a request that takes what is kept), or never (one that revalidates). */
	if (mode == NET_CACHE_FORCE_CACHE || mode == NET_CACHE_ONLY_IF_CACHED)
		fresh = entry != NULL;
	else if (mode == NET_CACHE_NO_CACHE)
		fresh = 0;
	else
		fresh = loader_cache_fresh(entry, now);

	/*
	 * The answer of the request this one waited for, just kept, is taken as it is (once), unless it is to be validated
	 * each time (loader_answer_unkept lets those waiting go before the end for such an answer, as for one not kept).
	 */
	if (request->unshared == LOADER_UNSHARED_TAKE) {
		if (entry != NULL && (mode == NET_CACHE_DEFAULT || mode == NET_CACHE_FORCE_CACHE) && !entry->no_cache && entry->max_age != 0)
			fresh = 1;
		request->unshared = LOADER_UNSHARED_ALONE;
	}
	if (fresh) {
		error = loader_cache_answer(request, entry);
		if (error != 0)
			return error;
		request->state = LOADER_READY;
		request->wants = 0;
		return 0;
	}

	/* Nothing of a revalidation yet. */
	request->validating = NULL;
	request->revalidated = 0;

	/*
	 * Another request of the URL already going for an answer the cache may keep: this one waits for it and begins again
	 * when that one ends (loader_release_followers).  What it waits for is urged when it waits for a place behind the others.
	 */
	leader = loader_leader(request);
	if (leader != NULL) {
		request->awaits = leader;
		request->follow_since = now;
		if ((leader->speculative && !request->speculative) || leader->background > request->background) {
			if (!request->speculative)
				leader->speculative = 0;
			if (leader->background > request->background)
				leader->background = request->background;
			if (leader->link != NULL)
				loader_h2_reprioritize(leader);
		}
		loader_wait(request, 0);

		/* What it held of the place (after a redirect, the kept connection it leaves idle) may go to one waiting for it. */
		if (held)
			loader_release_place(loader, request->key);
		return 0;
	}

	/* A stale entry with an ETag is revalidated, but not for a request that takes only what is kept. */
	if (entry != NULL && entry->etag.length != 0 && (mode == NET_CACHE_DEFAULT || mode == NET_CACHE_NO_CACHE))
		request->validating = entry;

	/* A replay answers from the recording: no lookup, no connection and no place among the host's; a WebSocket is refused. */
	replaying = net_record_replaying();
	if (replaying && request->channel != NULL)
		return ECONNREFUSED;
	if (replaying) {
		error = loader_replay(request);
		if (error != 0)
			return error;

		/* Succeeded: the recording answered (the request has ended, or went on to its redirect's answer). */
		return 0;
	}

	/* Over https, what the place is known to speak (plain http speaks HTTP/1.1 only). */
	request->offer = NET_TLS_OFFER_H1;
	differs = strcmp(request->url.scheme, "https");
	protocol = LOADER_PROTOCOL_H1;
	if (differs == 0)
		protocol = loader_h2_origin(loader, request->key);

	/* A place that may speak HTTP/2 carries the request over its HTTP/2 connection, which takes new streams, when it has one. */
	if (protocol != LOADER_PROTOCOL_H1) {
		carrier = loader_h2_usable(loader, request->key);
		if (carrier != NULL) {
			/* A stream of it, when it has room for one more. */
			submittable = h2_session_can_submit(carrier->session);
			if (submittable) {
				error = loader_h2_attach(request, carrier);
				if (error != 0)
					return error;

				/* Succeeded: the request went over the connection (or waits, or went elsewhere). */
				return 0;
			}

			/* Else the request waits for one of its streams to end. */
			loader_wait(request, 0);
			return 0;
		}

		/* Another request opens an HTTP/2 connection to the place: the request waits for its outcome. */
		opening = loader_h2_opening(loader, request->key, request);
		if (opening) {
			loader_wait(request, 0);
			return 0;
		}

		/* Else the request opens a connection of its own, offering h2 first. */
		request->offer = NET_TLS_OFFER_H2;
	}

	/* No more connections than one wait takes, its two wakers aside: the request fails. */
	running = loader_connections(loader, request);
	if (running >= WB_OS_POLL_MAX - 2U)
		return EMFILE;

	/*
	 * A kept connection (an HTTP/1.1 one) is for a request that does not offer h2, whose kept connection did not fail, and
	 * that may be sent again (the server may close a kept connection while the request is on its way).
	 */
	pooled = 0;
	if (!request->retried && !request->once && request->offer == NET_TLS_OFFER_H1 && request->channel == NULL)
		pooled = 1;

	/* A kept connection to the place, when there is one that is still quiet; none kept too long. */
	loader_expire_idle(loader, now);
	kept = NULL;
	link = &loader->idle;
	while (pooled && *link != NULL) {
		differs = strcmp((*link)->key, request->key);
		if (differs != 0) {
			link = &(*link)->next;
			continue;
		}

		/* Taken out of the pool; one that has something to say (or has closed) is closed, and the next looked at. */
		kept = *link;
		*link = kept->next;
		quiet = loader_idle_quiet(kept);
		if (quiet)
			break;
		loader_idle_close(kept);
		kept = NULL;
	}

	/* One is there: the request takes it. */
	if (kept != NULL) {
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

	/* A place with all its connections open: the request waits for one to end (a WebSocket, which stays long, never does). */
	request->reused = 0;
	active = loader_active(loader, request->key);
	if (active >= LOADER_PER_HOST && request->channel == NULL) {
		loader_wait(request, 1);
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

	/*
	 * The request's text, as it would be sent: the cache keys a response that varies on a header (Vary: Origin) by what
	 * the text carried, so a replayed one is kept under the same key as one that came from the network.
	 */
	error = loader_prepare(request);
	if (error != 0)
		return error;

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

	/* The recording goes through the framing as a received response does: one recorded cut short is cut short. */
	net_http_framing_init(&request->framing);
	error = loader_frame(request);
	if (error != 0)
		return error;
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
		case LOADER_CHANNEL:
			error = loader_ws_step(request);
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

			/*
			 * What this round's wait found is not of this socket: its
			 * number may be that of a connection closed in the round.
			 */
			request->step_round = request->loader->round;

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

	/* https and wss start TLS over the connection; http and ws send at once. */
	is_https = !strcmp(request->url.scheme, "https") || !strcmp(request->url.scheme, "wss");
	if (is_https) {
		request->reason[0] = '\0';
		error = net_tls_start_offer(request->socket, request->url.host, request->offer, request->reason, &request->tls);
		if (error != 0)
			return error;
		request->state = LOADER_HANDSHAKE;
		return 0;
	}

	/* Succeeded: the request can be sent. */
	request->state = LOADER_SENDING;
	return 0;
}

/*
 * Takes the TLS handshake a step.  A connection that offered h2 and
 * settled on it becomes the place's HTTP/2 connection, which carries the
 * request; else the request is sent over HTTP/1.1.  Either way the place's
 * protocol is noted, and the requests that waited for this connection's
 * outcome start.
 */
static int
loader_handshake(
	struct net_request *request)
{
	int protocol;
	int error;

	/* The step; waiting says what for. */
	error = net_tls_handshake(request->tls, &request->wants);
	if (error != 0)
		return error;

	/* The connection is secure. */
	request->timing.secured_us = wb_stats_now_us();
	request->deadline = loader_clock() + LOADER_TIMEOUT;

	/* A connection that did not offer h2 is sent over at once. */
	if (request->offer != NET_TLS_OFFER_H2) {
		request->state = LOADER_SENDING;
		return 0;
	}

	/* What the server chose: h2 makes the connection an HTTP/2 one that carries the request. */
	protocol = net_tls_protocol(request->tls);
	if (protocol == NET_TLS_PROTOCOL_H2 && loader_h2_origin(request->loader, request->key) == LOADER_PROTOCOL_H1) {
		/* The place was found to need HTTP/1.1 while this connection was made: it is let go, and the request goes again over HTTP/1.1, with the requests that waited. */
		loader_close(request);
		error = loader_begin(request);
		if (error != 0)
			return error;
		loader_release_waiters(request->loader, request->key);
		return EAGAIN;
	}
	if (protocol == NET_TLS_PROTOCOL_H2) {
		loader_h2_remember(request->loader, request->key, LOADER_PROTOCOL_H2);
		error = loader_h2_promote(request);
		if (error != 0)
			return error;

		/* Those that waited for it go over it (or wait for room on it). */
		loader_release_waiters(request->loader, request->key);

		/* Succeeded: the request is a stream of the new connection. */
		return 0;
	}

	/* Else HTTP/1.1: the request is sent, and those that waited open connections of their own (or wait for the place). */
	loader_h2_remember(request->loader, request->key, LOADER_PROTOCOL_H1);
	request->state = LOADER_SENDING;
	loader_release_waiters(request->loader, request->key);

	/* Succeeded: the request can be sent. */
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
	size_t head;
	int safe;
	int error;

	/*
	 * What is left to send, at most one TLS record of it: TLS tells of a write only when all of it went, so that a larger
	 * one would neither move the time out nor show that a part had reached the server.
	 */
	bytes = request->request.data + request->sent;
	length = request->request.length - request->sent;
	if (length > LOADER_CHUNK)
		length = LOADER_CHUNK;
	sent = 0;

	/* Over TLS (which says what it waits for), or the socket. */
	if (request->tls != NULL) {
		error = net_tls_write_some(request->tls, bytes, length, &sent, &request->wants);
	} else {
		error = wb_os_socket_send(request->socket, bytes, length, &sent);
		if (error == EAGAIN)
			request->wants = WB_OS_POLL_WRITABLE;
	}

	/* The connection takes nothing now. */
	if (error == EAGAIN)
		return EAGAIN;

	/*
	 * A kept connection the server closed is replaced once, while nothing of the request can have reached the server (a
	 * record cut short cannot be read).  After that only a GET or a HEAD is: the server may have acted on a part.
	 */
	safe = loader_method_safe(request);
	if (error != 0 && request->reused && (request->sent == 0 || safe)) {
		error = loader_retry(request);
		return error;
	}

	/* Any other failure ends the request. */
	if (error != 0)
		return error;

	/* The bytes went; all of them means the response comes next. */
	request->sent += sent;
	request->deadline = loader_clock() + LOADER_TIMEOUT;

	/* What of the body went, the head of the text being before it. */
	if (request->has_body) {
		head = request->request.length - request->body_length;
		loader_progress_sent(request, request->sent > head ? request->sent - head : 0);
	}
	if (request->sent < request->request.length)
		return 0;

	/* Succeeded: the request is sent over HTTP/1.1, and the response is read. */
	request->timing.sent_us = wb_stats_now_us();
	request->timing.protocol = LOADER_PROTOCOL_H1;
	request->asked_at = loader_clock();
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
	int unanswered;
	int safe;
	int headed;
	int error;

	/* Over TLS (which says what it waits for), or the socket. */
	received = 0;
	if (request->tls != NULL) {
		error = net_tls_read_some(request->tls, chunk, sizeof(chunk), &received, &request->wants);
	} else {
		error = wb_os_socket_receive(request->socket, chunk, sizeof(chunk), &received);
		if (error == EAGAIN)
			request->wants = WB_OS_POLL_READABLE;
	}

	/* Nothing has come yet. */
	if (error == EAGAIN)
		return EAGAIN;

	/*
	 * A kept connection closed before anything of the response came is replaced once.  One that was reset is too, for a
	 * GET or a HEAD: the server may have done what another method asked, and that one is not sent twice.
	 */
	safe = loader_method_safe(request);
	unanswered = request->reused && request->raw.length == 0 && request->interim_bytes == 0;
	if (unanswered && ((error == 0 && received == 0) || (error == ECONNRESET && safe))) {
		error = loader_retry(request);
		return error;
	}

	/* Any other failure ends the request. */
	if (error != 0)
		return error;

	/* A WebSocket closed before its opening was answered failed. */
	if (received == 0 && request->channel != NULL)
		return ECONNRESET;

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

	/* A response its framing says is complete, or cannot be, ends here, its connection kept when it may be. */
	request->deadline = loader_clock() + LOADER_TIMEOUT;
	headed = request->framing.headers_done;
	error = loader_frame(request);
	if (error != 0)
		return error;

	/* The head of the answer to a WebSocket's opening, once whole (or too long to be), decides it; no frame is part of it. */
	if (request->channel != NULL && (request->framing.headers_done || request->framing.done)) {
		error = loader_ws_answer(request);
		return error;
	}

	/*
	 * The header lines, once whole, tell those waiting for the answer whether they may take it; lines that contradict
	 * each other say nothing, and their cookies are not kept.
	 */
	if (!headed && request->framing.headers_done && !request->framing.conflict)
		loader_heard(request, request->raw.data, request->framing.body_start);
	if (request->framing.done || request->framing.conflict || request->framing.chunks.state == NET_HTTP_CHUNK_MALFORMED) {
		error = loader_finish(request);
		return error;
	}

	/* A response still coming is handed over as far as it has come, to a request that asked to be told. */
	if (request->framing.headers_done && request->on_progress != NULL) {
		error = loader_progress(request, request->framing.body_start);
		if (error != 0)
			return error;
	}

	/* A request whose client has too much to take waits until it takes it. */
	if (request->held)
		return EAGAIN;

	/* A step that read its share gives way; the rest is read at the next round. */
	if (request->step_bytes >= LOADER_STEP_BYTES)
		return LOADER_YIELD;

	/* Succeeded: more may come. */
	return 0;
}

/* Walks what has come of a request's response (net_http_frame), an answer to HEAD ending with its header lines. */
static int
loader_frame(
	struct net_request *request)
{
	int headless;
	int differs;
	int error;

	/* The request's method says whether the answer has a body. */
	headless = 0;
	if (request->method != NULL) {
		differs = strcmp(request->method, "HEAD");
		if (differs == 0)
			headless = 1;
	}

	/* The interim responses go, and the framing walks the rest. */
	error = net_http_frame(&request->framing, &request->raw, &request->interim_bytes, headless);
	if (error != 0)
		return error;

	/* Succeeded: the framing says how far the response goes. */
	return 0;
}

/*
 * Finishes a response read to its end: parsed, it either ends the request
 * or, as a redirect with a Location, starts it again there.
 *
 * A response whose connection ended before the last byte its length or its
 * chunks tell of, or whose chunks are malformed, ends the request with
 * ECONNABORTED, but for a document and for media, which are shown and played
 * as far as they came.  One whose header lines never ended or contradict each
 * other ends it with EPROTO, unparsed.  None of these is kept.
 */
int
loader_finish(
	struct net_request *request)
{
	struct wb_buffer location;
	struct wb_buffer url_text;
	struct wb_buffer merged;
	struct wb_buffer old_headers;
	struct wb_buffer old_text;
	struct wb_buffer new_text;
	struct net_url next;
	char old_key[LOADER_KEY_MAX];
	int64_t delta;
	long number;
	int differs;
	char *null_origin;
	char *tainted_lines;
	int same;
	int moved;
	int recording;
	int redirected;
	int is_web;
	int post;
	int cache_control;
	int ended;
	int refused;
	int hop_policy;
	int streaming;
	int error;

	/* Whether it came whole, was cut short, or cannot be believed (a stream of HTTP/2 has no framing here, and ends with its own error). */
	ended = net_http_framing_ended(&request->framing);

	/*
	 * The connection goes back to the pool when a whole response left it open and nothing came after it, else it is
	 * closed (a replay has none).
	 */
	if (ended == NET_HTTP_ENDED_WHOLE && request->framing.done && request->framing.keep_alive &&
	    request->raw.length == request->framing.body_end && request->socket != WB_OS_SOCKET_NONE)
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
	request->response.cut = 0;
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

	/* A response that cannot be believed is not parsed, and no cookie of it is kept. */
	if (ended == NET_HTTP_ENDED_REFUSED) {
		wb_buffer_release(&request->raw);
		wb_buffer_release(&url_text);
		wb_buffer_release(&location);
		return EPROTO;
	}

	/* A streamed response whose head was handed over ends with the rest of its bytes. */
	wb_mutex_lock(&request->loader->lock);
	streaming = request->streaming;
	wb_mutex_unlock(&request->loader->lock);
	if (streaming && request->decode.head) {
		wb_buffer_release(&url_text);
		wb_buffer_release(&location);
		error = loader_finish_streamed(request, ended);
		return error;
	}

	/* The response, parsed from its bytes (its cookies kept, unless they were as its header lines came). */
	error = net_http_parse_response(request->cookies_off || request->cookies_kept ? NULL : request->loader->cookies, &request->url, request->cookie_context, &request->raw, &request->response, &location);

	/* The bytes as they came are of no more use, and their memory goes back: the request may be kept for long. */
	wb_buffer_release(&request->raw);

	/* A body that was handed over decoded cannot end as it came: what was handed over is its prefix. */
	if (error == 0 && request->response.undecoded && request->decode.handed != 0)
		error = EILSEQ;
	if (error != 0) {
		wb_buffer_release(&url_text);
		wb_buffer_release(&location);
		return error;
	}
	wb_stats_add(WB_STAT_NET_BODY_BYTES, (int64_t)request->response.body.length);

	/* The decoded body of a recorded response. */
	net_record_body(number, wb_buffer_string(&url_text), &request->response);
	wb_buffer_release(&url_text);

	/*
	 * A 304 to the loader's validator whose kept entry has gone meanwhile (another request's answer replaced it, or the
	 * cache let it go) has no body to give: the request goes again, without the validator and past the cache.  Those
	 * waiting for its answer go on waiting.
	 */
	if (request->response.status == 304 && request->validating == NULL && request->validator_sent) {
		wb_buffer_release(&location);
		request->cache_read = 0;
		request->state = LOADER_READY;
		request->wants = 0;
		error = loader_begin(request);
		if (error != 0)
			return error;

		/* Succeeded: the request waits for its answer again. */
		return EAGAIN;
	}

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

		/*
		 * Lines that now vary on other headers leave the entry a key that is not theirs: it goes, and the response is
		 * kept anew below.  Else the persistent cache keeps the response as freshly revalidated.
		 */
		if (loader_vary_changed(request, request->validating)) {
			loader_cache_free(request->loader, request->validating);
			request->validating = NULL;
		} else {
			loader_cache_persist(request->loader, request->validating);
		}
	}

	/* A response that is not a redirect with a place to go, or a redirect the request takes as its response, ends it at this URL. */
	redirected = net_http_is_redirect(request->response.status);
	if (!redirected || location.length == 0 || request->redirect_manual) {
		wb_buffer_release(&location);
		wb_buffer_clear(&request->response.url);
		error = net_url_serialize(&request->url, 0, &request->response.url);
		if (error != 0)
			return error;
		loader_cache_invalidate(request);

		/* A body that is not whole is not kept, and only a document or media is of use without its end. */
		if (ended == NET_HTTP_ENDED_SHORT) {
			request->response.cut = 1;
			if (request->kind != NET_FETCH_DOCUMENT && request->kind != NET_FETCH_MEDIA)
				error = ECONNABORTED;
			loader_end(request, error);
			return 0;
		}

		/* The whole response, kept when it may be. */
		loader_cache_store(request);
		loader_end(request, 0);
		return 0;
	}

	/* A redirect to a request of an unsafe method makes the URL's kept response out of date too, before the method may become GET. */
	loader_cache_invalidate(request);

	/* Too many redirects. */
	if (request->redirects == LOADER_REDIRECTS) {
		wb_buffer_release(&location);
		return ELOOP;
	}

	/* A redirect that its Cross-Origin-Resource-Policy keeps from the document that asks is not followed. */
	refused = net_http_resource_refused(request->kind, request->mode, request->cookie_initiator, &request->url, &request->response.headers);
	if (refused) {
		wb_buffer_release(&location);
		return EACCES;
	}

	/* A CORS fetch must pass a CORS check on every cross-origin redirect response before following it. */
	if (request->mode == NET_MODE_CORS &&
	    !net_http_cors_redirect_allowed(&request->url, request->headers,
	    request->response.origin_changes, request->response.origin_tainted,
	    request->credentials, wb_buffer_string(&request->response.headers),
	    request->response.headers.length)) {
		wb_buffer_release(&location);
		return EACCES;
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

	/* Fetch HTTP-redirect fetch: reject credentials in Location for cross-origin or CORS-tainted CORS fetches. */
	if (request->mode == NET_MODE_CORS &&
	    net_http_cors_redirect_credentials_refused(&request->url, &next, request->headers,
	    request->response.origin_changes, request->response.origin_tainted)) {
		net_url_release(&next);
		return EACCES;
	}

	/* A document that came over https is not led to an insecure address. */
	error = net_http_secure_url(request->kind, request->from_secure, &next);
	if (error != 0) {
		net_url_release(&next);
		return error;
	}

	/*
	 * The next URL is asked of the request's rules before anything goes to it.  A refused one ends the request as a
	 * failure, and its URL is kept for the caller that asks (net_request_stopped).
	 */
	refused = 0;
	if (request->hop_check != NULL && request->hop_rules != NULL)
		refused = request->hop_check(request->hop_rules, &next);
	if (refused) {
		error = net_url_serialize(&next, 0, &request->hop_stopped);
		net_url_release(&next);
		if (error != 0)
			return error;
		return EPERM;
	}

	/* The fragment of this URL goes on when the next has none. */
	error = net_http_redirect_fragment(&request->url, &next);
	if (error != 0) {
		net_url_release(&next);
		return error;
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

		/* Nor do the header lines that described the body, and a GET may be sent again. */
		if (request->headers != NULL)
			net_http_drop_body_headers(request->headers);
		request->once = 0;
	}

	/* Each hop is counted, and whether its response had an opener policy. */
	request->response.redirects++;
	hop_policy = net_http_opener_policy_present((const char *)request->response.headers.data, request->response.headers.length);
	if (hop_policy)
		request->response.opener_policy_hops++;

	/* A hop to another origin is counted: a CORS fetch that left its origin stays one. */
	if (!net_url_same_origin(&request->url, &next))
		request->response.origin_changes++;
	if (request->mode == NET_MODE_CORS &&
	    !net_url_same_origin(&request->url, &next) && !net_http_header_origin_same(&request->url, request->headers)) {
		request->response.origin_tainted = 1;
		tainted_lines = NULL;
		error = net_http_header_origin_null(request->headers, &tainted_lines);
		if (error != 0) {
			net_url_release(&next);
			return error;
		}
		free(request->headers);
		request->headers = tainted_lines;
	}

	/* Its origin is told to no other origin it is redirected to. */
	same = 1;
	if (request->origin != NULL)
		same = net_url_same_origin(&request->url, &next);
	if (!same) {
		null_origin = strdup("null");
		if (null_origin == NULL) {
			net_url_release(&next);
			return ENOMEM;
		}
		free(request->origin);
		request->origin = null_origin;
	}

	/* A request that keeps cookies only in its own origin stops once a hop leaves it. */
	if (request->credentials == NET_CREDENTIALS_SAME_ORIGIN && !net_url_same_origin(&request->url, &next))
		request->cookies_off = 1;

	/* Whether the URL changes (not a redirect to itself). */
	moved = 1;
	wb_buffer_init(&old_text);
	wb_buffer_init(&new_text);
	if (net_url_serialize(&request->url, 1, &old_text) == 0 && net_url_serialize(&next, 1, &new_text) == 0)
		moved = strcmp(wb_buffer_string(&old_text), wb_buffer_string(&new_text)) != 0;
	wb_buffer_release(&old_text);
	wb_buffer_release(&new_text);

	/* The request starts again there, its times from the start; the place it held is given up, which another request may take. */
	net_url_release(&request->url);
	request->url = next;
	request->redirects++;
	memset(&request->timing, 0, sizeof(request->timing));
	snprintf(old_key, sizeof(old_key), "%s", request->key);
	request->state = LOADER_READY;
	request->wants = 0;

	/*
	 * Those that waited for its answer at the old URL go there on their own, all at once (its answer, a redirect, is not
	 * kept).  At a new URL the request may wait for another's answer again; redirected to itself, it goes on its own, or
	 * the requests of the URL would each wait for the next in turn.
	 */
	loader_release_followers(request, LOADER_FOLLOWERS_ENDED);
	request->unshared = moved ? LOADER_UNSHARED_NONE : LOADER_UNSHARED_ALONE;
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
 * Ends a streamed request whose head was handed over: the rest of its body is handed over, and the response the end
 * gives has the head's status, URL and header lines, and no body.  A body cut short fails with ECONNABORTED, one that
 * cannot be decoded with EILSEQ.  It is not kept in the cache.
 */
static int
loader_finish_streamed(
	struct net_request *request,
	int ended)
{
	struct net_http_head head;
	struct loader_decode *decode;
	size_t body_start;
	int no_store;
	int unfinished;
	int error;

	/* Where the body begins (a stream of HTTP/2 has no framing of its own). */
	decode = &request->decode;
	body_start = decode->body_start;
	if (request->framing.walked)
		body_start = request->framing.body_start;

	/* The head again, from the header lines the raw bytes keep. */
	memset(&head, 0, sizeof(head));
	error = net_http_parse_head(&request->url, request->raw.data, body_start, &head, &request->response.headers);
	if (error != 0)
		return error;
	request->response.status = head.status;
	error = net_http_header_facts((const char *)request->response.headers.data, request->response.headers.length, &request->response.content_type, &no_store);
	if (error != 0)
		return error;
	wb_buffer_clear(&request->response.url);
	error = net_url_serialize(&request->url, 0, &request->response.url);
	if (error != 0)
		return error;

	/* The rest of the body, and the raw bytes are of no more use. */
	error = loader_progress(request, body_start);
	if (error != 0)
		return error;
	wb_buffer_release(&request->raw);
	wb_stats_add(WB_STAT_NET_BODY_BYTES, (int64_t)decode->handed);
	loader_cache_invalidate(request);

	/* Whether it came whole, and could be decoded (a stream of a decoder has to reach its end; an empty body has none). */
	unfinished = decode->coding == NET_HTTP_CODING_GZIP || decode->decoder != NULL;
	error = 0;
	if (decode->off) {
		error = EILSEQ;
	} else if (ended == NET_HTTP_ENDED_SHORT || (unfinished && !decode->z_end)) {
		error = ECONNABORTED;
	}

	/* Ended. */
	loader_end(request, error);
	return 0;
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
 * Writes the line of a request that ended for the lines of the times of a
 * page's loading (base/watch.h): its steps, how much came, over which
 * protocol, from which host and of which type (never its URL).
 */
static void
loader_watch(
	const struct net_request *request,
	int error)
{
	const struct net_timing *timing;
	const char *method;
	const char *host;
	char type[64];
	int watched;

	/* Nothing unless asked for. */
	watched = wb_watch_on();
	if (!watched)
		return;

	/* The type without its parameters, which a space would part. */
	type[0] = '-';
	type[1] = '\0';
	if (request->response.content_type.length != 0)
		(void)snprintf(type, sizeof(type), "%s", wb_buffer_string(&request->response.content_type));
	type[strcspn(type, "; \t\r\n")] = '\0';

	/* The method and the host. */
	method = request->method;
	if (method == NULL)
		method = "GET";
	host = request->url.host;
	if (host == NULL)
		host = "-";

	/* The line. */
	timing = &request->timing;
	wb_watch_line("net begun=%lld resolved=%lld connected=%lld secured=%lld sent=%lld first=%lld end=%lld bytes=%lu status=%d protocol=%d waited=%d kind=%d method=%s host=%s type=%s error=%d",
		      (long long)timing->begun_us,
		      (long long)timing->resolved_us,
		      (long long)timing->connected_us,
		      (long long)timing->secured_us,
		      (long long)timing->sent_us,
		      (long long)timing->first_byte_us,
		      (long long)timing->finished_us,
		      (unsigned long)request->response.body.length,
		      request->response.status,
		      timing->protocol,
		      timing->waited_for_host,
		      request->kind,
		      method,
		      host,
		      type,
		      error);
}

/*
 * Ends a request with an outcome: its connection closed, the TLS reason of
 * an https failure kept, its place given up, and the request goes back to
 * the caller (whose thread calls its callback).
 */
void
loader_end(
	struct net_request *request,
	int error)
{
	const char *kept;
	int refused;
	int opening;
	int unreached;

	/* Ended once. */
	if (request->state == LOADER_ENDED || request->cancelled)
		return;

	/* A response its Cross-Origin-Resource-Policy keeps from the document that asks is a failure to it (one of the cache too). */
	refused = 0;
	if (error == 0)
		refused = net_http_resource_refused(request->kind, request->mode, request->cookie_initiator, &request->url, &request->response.headers);
	if (refused)
		error = EACCES;

	/*
	 * Whether the request failed before its connection was made, and whether it was opening an HTTP/2 connection that
	 * did not come to be (the requests waiting for it share its fate).
	 */
	unreached = error != 0 &&
	    (request->state == LOADER_RESOLVING || request->state == LOADER_CONNECTING || request->state == LOADER_HANDSHAKE);
	opening = unreached && request->offer == NET_TLS_OFFER_H2;

	/*
	 * Whether those that waited for its answer fail as it did: its URL's place could not be reached (but not when the
	 * place's requests go on without the HTTP/2 connection it opened: loader_h2_opener_failed), or was silent, or the
	 * request failed with the one it waited for, or while the loader holds the releases (nothing may start then).
	 */
	if (opening && (loader_h2_origin(request->loader, request->key) == LOADER_PROTOCOL_H1 || loader_h2_usable(request->loader, request->key) != NULL))
		unreached = 0;
	unreached = unreached || error == ETIMEDOUT || request->unshared == LOADER_UNSHARED_FAILED;
	unreached = error != 0 && (unreached || request->loader->hold_release != 0);

	/* When the request ended, and how long its steps took. */
	request->timing.finished_us = wb_stats_now_us();
	loader_count_timing(&request->timing);
	loader_watch(request, error);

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

	/* The requests that waited for the connection it opened end as it did (it was their only way over HTTP/2). */
	if (opening)
		loader_h2_opener_failed(request, error);

	/* A request waiting for its place may go, and so may those that waited for its answer. */
	loader_release_place(request->loader, request->key);
	loader_release_followers(request, unreached ? LOADER_FOLLOWERS_FAILED : LOADER_FOLLOWERS_ENDED);

	/* Back to the caller. */
	loader_retire(request);
}

/*
 * Ends a request past the time it had to end by, with ETIMEDOUT.  The time was its own: it says nothing of the place
 * it went to, so it leaves as a cancelled one does (those waiting for its place or its answer go on by themselves),
 * and its callback is told.
 */
static void
loader_expire(
	struct net_request *request)
{
	/* When it ended, and how long its steps took. */
	request->timing.finished_us = wb_stats_now_us();
	loader_count_timing(&request->timing);
	loader_watch(request, ETIMEDOUT);

	/* Its stream or its connection closes, and it has ended. */
	if (request->link != NULL)
		loader_h2_detach(request, 1);
	loader_close(request);
	request->state = LOADER_ENDED;
	request->error = ETIMEDOUT;

	/* A request waiting for its place may go, and those that waited for its answer begin on their own. */
	loader_release_place(request->loader, request->key);
	loader_release_followers(request, LOADER_FOLLOWERS_AGAIN);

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

	/* What came of a response that did not end is of no use (a connection of HTTP/2 counts it as long as the request is on it). */
	if (request->link == NULL)
		wb_buffer_release(&request->raw);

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

/*
 * Tells whether a request may share another's answer through the cache: a
 * GET without a body that reads and writes the cache by its freshness (or
 * takes what is kept), and not of media (whose ranges the cache does not
 * keep).
 */
static int
loader_shareable(
	const struct net_request *request)
{
	if (request->method != NULL && strcmp(request->method, "GET") != 0)
		return 0;
	if (request->has_body || !request->cache_read || !request->cache_write || request->kind == NET_FETCH_MEDIA)
		return 0;
	return request->cache_mode == NET_CACHE_DEFAULT || request->cache_mode == NET_CACHE_FORCE_CACHE;
}

/*
 * Finds the request whose answer a request waits for: another one of the
 * same URL (without its fragment), the same kind, the same header lines of
 * the script's and the same use of cookies, which may share too, under way and not itself waiting for
 * another's, nor with an answer the cache will not keep (unkept); NULL for none, and for one that goes on its own.  Only a
 * request that waits for none is chosen, so the waits make trees, never a
 * circle (one waited for may come to wait itself, as it begins again).
 */
static struct net_request *
loader_leader(
	struct net_request *request)
{
	struct net_request *other;
	struct wb_buffer url;
	struct wb_buffer text;
	int same;

	if (request->unshared != LOADER_UNSHARED_NONE || !loader_shareable(request))
		return NULL;
	wb_buffer_init(&url);
	for (other = request->loader->requests; other != NULL; other = other->next) {
		if (other == request || other->cancelled || other->retired || other->awaits != NULL || other->kind != request->kind)
			continue;
		if (other->state == LOADER_ENDED || other->state == LOADER_READY || other->unkept || other->cookies_off != request->cookies_off)
			continue;
		if (strcmp(other->headers != NULL ? other->headers : "", request->headers != NULL ? request->headers : "") != 0)
			continue;
		if (strcmp(other->key, request->key) != 0 || other->url.path == NULL || request->url.path == NULL
		    || strcmp(other->url.path, request->url.path) != 0 || !loader_shareable(other))
			continue;

		/* The request's own URL, made once, when a request of the same place and path is there. */
		if (url.length == 0 && net_url_serialize(&request->url, 1, &url) != 0)
			break;
		wb_buffer_init(&text);
		same = net_url_serialize(&other->url, 1, &text) == 0 && strcmp(wb_buffer_string(&text), wb_buffer_string(&url)) == 0;
		wb_buffer_release(&text);
		if (same) {
			wb_buffer_release(&url);
			return other;
		}
	}
	wb_buffer_release(&url);
	return NULL;
}

/*
 * Lets go the requests that waited for a request's answer (how is a
 * LOADER_FOLLOWERS_*).  Again (it was cancelled): they begin again, and
 * may wait for another.  Ended (or redirected): they begin again on their
 * own, all at once; the cache answers those it kept the answer for, as it
 * is when it was the answer of a 200 that need not be validated each time.
 * Failed (its place was not reached, or was silent): they end as it did,
 * and so do those that waited for them.  One that cannot begin ends.
 */
static void
loader_release_followers(
	struct net_request *leader,
	int how)
{
	struct net_request *request;
	int error;

	for (request = leader->loader->requests; request != NULL; request = request->next) {
		if (request->awaits != leader)
			continue;
		request->awaits = NULL;
		if (request->cancelled || request->state != LOADER_WAITING)
			continue;
		if (how == LOADER_FOLLOWERS_FAILED) {
			snprintf(request->reason, sizeof(request->reason), "%s", leader->reason);
			request->unshared = LOADER_UNSHARED_FAILED;
			loader_end(request, leader->error);
			continue;
		}
		if (how == LOADER_FOLLOWERS_ENDED) {
			request->unshared = LOADER_UNSHARED_ALONE;
			if (leader->error == 0 && leader->response.status == 200)
				request->unshared = LOADER_UNSHARED_TAKE;
		}
		error = loader_begin(request);
		if (error != 0)
			loader_end(request, error);
	}
}

/*
 * Tells, by a final answer's header lines alone, whether those waiting for
 * it could not take it from the cache at its end: what loader_cache_store
 * does not keep (not a 200, no-store, no max-age above 0 and no ETag,
 * Vary: *, larger than LOADER_CACHE_MAX by its Content-Length) and what
 * loader_begin does not take as it is (no-cache, max-age=0).  A 304 to a
 * request that revalidates a kept entry (or sent its validator) says nothing yet; one
 * to a request that does not (the script's own conditional lines) is not
 * kept.
 */
static int
loader_answer_unkept(
	const struct net_http_caching *caching,
	int validating)
{
	if (caching->status == 304)
		return !validating;
	if (caching->status != 200 || caching->no_store || caching->no_cache || caching->max_age == 0 || caching->vary_any)
		return 1;
	if (caching->max_age <= 0 && !caching->etag)
		return 1;
	return caching->has_length && caching->length > LOADER_CACHE_MAX;
}

/*
 * Notes that a request's final answer's header lines came (raw, the
 * response's first length bytes, has them all), and whether the cache
 * will keep the answer: when it will not, those waiting for it go on their
 * own at the next tick (loader_tick), and no other comes to wait for it.
 * The cookies the answer sets are kept now, before its body comes.
 */
void
loader_heard(
	struct net_request *request,
	const unsigned char *raw,
	size_t length)
{
	struct net_http_caching caching;
	int error;

	/* An answer before the final one says nothing; one that cannot be read is not kept. */
	error = net_http_peek_caching(raw, length, &caching);
	if (error == 0 && caching.status < 200)
		return;
	request->heard = 1;
	request->unkept = error != 0 || loader_answer_unkept(&caching, request->validating != NULL || request->validator_sent);

	/* The cookies it sets, of an answer that can be read. */
	if (error == 0)
		loader_heard_cookies(request, raw, length);
}

/*
 * Keeps the cookies a request's final answer sets (raw, the response's
 * first length bytes, has all its header lines) in the loader's jar as its
 * header lines come, unless the request goes without cookies; once they
 * are kept, the parse of the whole response (loader_finish) keeps them no
 * more.  When the jar could not take one, they are all left to that parse.
 */
static void
loader_heard_cookies(
	struct net_request *request,
	const unsigned char *raw,
	size_t length)
{
	const unsigned char *newline;
	const char *lines;
	const char *dates;
	const char *value;
	size_t value_length;
	int64_t served;
	int found;
	int error;

	/* A request without cookies, or a loader with no jar, keeps none. */
	if (request->cookies_off || request->loader->cookies == NULL)
		return;

	/* The header lines, after the status line (the raw bytes end in a NUL, and the empty line ends the lines). */
	newline = memchr(raw, '\n', length);
	if (newline == NULL)
		return;
	lines = (const char *)newline + 1;

	/* When the server answered, by the clock its cookies' dates are of (-1: it does not say). */
	served = -1;
	dates = lines;
	found = loader_lines_next(&dates, "date", 4, &value, &value_length);
	if (found) {
		found = net_cookie_date(value, value_length, &served);
		if (!found)
			served = -1;
	}

	/* Each Set-Cookie, as the parse of the whole response reads it. */
	error = 0;
	while (error == 0 && loader_lines_next(&lines, "set-cookie", 10, &value, &value_length))
		error = net_cookie_store_served(request->loader->cookies, &request->url, request->cookie_context, served, value, value_length);

	/* Succeeded: the cookies are kept. */
	if (error == 0)
		request->cookies_kept = 1;
}

/*
 * Tells whether a request that waits for another's answer goes on its own
 * now: the other's header lines said the cache will not keep the answer,
 * or, for a script's fetch (which may be a long poll; the other is of the
 * same kind), it was asked and has not answered for LOADER_FOLLOW_WAIT
 * since it was asked or since this one began to wait (the later).  *until
 * is when it will, by the time alone (LOADER_NEVER when it will not).
 */
static int
loader_follow_over(
	const struct net_request *request,
	uint64_t now,
	uint64_t *until)
{
	const struct net_request *leader;
	uint64_t since;

	/* Not by the time for other kinds, nor while the other was not asked or has answered. */
	leader = request->awaits;
	*until = LOADER_NEVER;
	if (leader->unkept)
		return 1;
	if (request->kind != NET_FETCH_SCRIPT_API || leader->heard || leader->asked_at == 0)
		return 0;
	since = request->follow_since;
	if (leader->asked_at > since)
		since = leader->asked_at;
	*until = since + LOADER_FOLLOW_WAIT;
	return now >= *until;
}

/* Lets the requests that wait for another's answer go on their own when they have waited enough (loader_follow_over). */
static void
loader_follow_check(
	struct net_loader *loader,
	uint64_t now)
{
	struct net_request *request;
	uint64_t until;
	int error;

	for (request = loader->requests; request != NULL; request = request->next) {
		if (request->cancelled || request->state != LOADER_WAITING || request->awaits == NULL)
			continue;
		if (!loader_follow_over(request, now, &until))
			continue;

		/* It begins on its own; one that cannot begin ends. */
		request->awaits = NULL;
		request->unshared = LOADER_UNSHARED_ALONE;
		error = loader_begin(request);
		if (error != 0)
			loader_end(request, error);
	}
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

#ifdef WORKER_TEST_WAIT_DELAY_US
/* Sleeps for the test build's delay. */
static void
loader_test_wait_delay(void)
{
	struct timespec wait;

	/* The delay. */
	wait.tv_sec = 0;
	wait.tv_nsec = (long)(WORKER_TEST_WAIT_DELAY_US) * 1000L;
	(void)nanosleep(&wait, NULL);
}
#endif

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

/*
 * Takes a live request from its client and gives it to another of the same
 * loader, with what waits for its dispatch, under the loader's lock.
 */
static void
loader_move(
	struct net_request *request,
	struct net_loader_client *to)
{
	struct net_loader_client *from;
	struct net_request **link;
	struct net_request *previous;

	/* Already there. */
	from = request->client;
	if (from == to)
		return;

	/* The live list of each. */
	loader_unlink_live(request);
	request->client = to;
	request->live_prev = NULL;
	request->live_next = to->live;
	if (to->live != NULL)
		to->live->live_prev = request;
	to->live = request;
	to->live_count++;

	/* One that ended waits for the new client's dispatch. */
	previous = NULL;
	for (link = &from->completed; *link != NULL; link = &(*link)->queue_next) {
		if (*link == request)
			break;
		previous = *link;
	}
	if (*link == request) {
		*link = request->queue_next;
		if (from->completed_last == request)
			from->completed_last = previous;
		request->queue_next = NULL;
		if (to->completed_last != NULL)
			to->completed_last->queue_next = request;
		else
			to->completed = request;
		to->completed_last = request;
		to->tell = 1;
	}

	/* So does one whose response came in part. */
	if (request->progress_queued) {
		previous = NULL;
		for (link = &from->progressed; *link != NULL; link = &(*link)->progress_next) {
			if (*link == request)
				break;
			previous = *link;
		}
		if (*link == request) {
			*link = request->progress_next;
			if (from->progressed_last == request)
				from->progressed_last = previous;
		}
		request->progress_next = NULL;
		if (to->progressed_last != NULL)
			to->progressed_last->progress_next = request;
		else
			to->progressed = request;
		to->progressed_last = request;
		to->tell = 1;
	}

	/* The count of what is waited for goes with it. */
	if (!request->uncounted) {
		from->pending--;
		to->pending++;
	}
}

/* Frees a request and what it holds. */
static void
loader_free(
	struct net_request *request)
{
	/* The connection, the URL, the fields of its HTTP/2 stream and the buffers. */
	loader_close(request);
	h2_request_release(&request->h2);
	net_url_release(&request->url);
	wb_buffer_release(&request->request);
	wb_buffer_release(&request->raw);
	loader_progress_release(request);
	wb_buffer_release(&request->given_headers);
	wb_buffer_release(&request->given_url);
	wb_buffer_release(&request->given_bytes);
	wb_buffer_release(&request->hop_stopped);
	net_response_release(&request->response);
	loader_ws_release(request);
	free(request->hop_rules);
	free(request->method);
	free(request->headers);
	free(request->referrer);
	free(request->cookie_site);
	free(request->cookie_initiator);
	free(request->origin);
	free(request->body);
	free(request);
}

/*
 * Prepares a request to go out over its connection: its text (keeping the
 * connection, If-None-Match for a revalidation, and the lines its cache
 * mode adds), nothing sent or read
 * yet, and a new time out.
 */
int
loader_prepare(
	struct net_request *request)
{
	struct wb_buffer extra;
	const char *lines;
	int error;

	/* If-None-Match with the kept response's ETag, for a revalidation. */
	wb_buffer_init(&extra);
	lines = NULL;
	error = 0;
	request->validator_sent = request->validating != NULL;
	if (request->validating != NULL)
		error = wb_buffer_printf(&extra, "If-None-Match: %s\r\n", wb_buffer_string(&request->validating->etag));

	/* What the cache mode the script gave says to the servers in between, unless the script's own lines say it. */
	if (error == 0 && (request->cache_given == NET_CACHE_NO_STORE || request->cache_given == NET_CACHE_RELOAD)) {
		if (!loader_lines_have(request->headers, "pragma"))
			error = wb_buffer_append_string(&extra, "Pragma: no-cache\r\n");
		if (error == 0 && !loader_lines_have(request->headers, "cache-control"))
			error = wb_buffer_append_string(&extra, "Cache-Control: no-cache\r\n");
	} else if (error == 0 && (request->cache_given == NET_CACHE_NO_CACHE || request->conditional)) {
		if (!loader_lines_have(request->headers, "cache-control"))
			error = wb_buffer_append_string(&extra, "Cache-Control: max-age=0\r\n");
	}
	if (error != 0) {
		wb_buffer_release(&extra);
		return error;
	}

	/* The lines go after the fixed headers. */
	if (extra.length != 0)
		lines = wb_buffer_string(&extra);

	/* The text: a WebSocket's opening, or the request's, keeping the connection. */
	wb_buffer_clear(&request->request);
	if (request->channel != NULL)
		error = loader_ws_prepare(request, &request->request);
	else
		error = loader_request_text(request, lines, &request->request);
	wb_buffer_release(&extra);
	if (error != 0)
		return error;

	/* Nothing sent or read, nothing of a response handed over, and a new time out. */
	error = loader_progress_reset(request);
	if (error != 0)
		return error;
	request->sent = 0;
	wb_buffer_clear(&request->raw);
	net_http_framing_init(&request->framing);
	request->interim_bytes = 0;
	request->deadline = loader_clock() + LOADER_TIMEOUT;

	/* Succeeded: the request can go out. */
	return 0;
}

/*
 * Tells whether a request is a GET or a HEAD (one without a method is a
 * GET), which may be sent again whatever became of it the first time.
 */
int
loader_method_safe(
	const struct net_request *request)
{
	/* No method is a GET; else the name says. */
	return request->method == NULL || strcmp(request->method, "GET") == 0 || strcmp(request->method, "HEAD") == 0;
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

/*
 * Counts the connections open or being opened to a place: the requests
 * that hold or are opening one of their own, and the place's HTTP/2
 * connections (not the requests whose streams they carry).
 */
static int
loader_active(
	const struct net_loader *loader,
	const char *key)
{
	const struct net_request *request;
	size_t links;
	int count;
	int differs;

	/* Each request that is past waiting, not over, and not a stream of an HTTP/2 connection. */
	count = 0;
	for (request = loader->requests; request != NULL; request = request->next) {
		if (request->cancelled || request->state == LOADER_ENDED)
			continue;
		if (request->state == LOADER_READY || request->state == LOADER_WAITING || request->state == LOADER_EXCHANGING)
			continue;
		differs = strcmp(request->key, key);
		if (differs == 0)
			count++;
	}

	/* Each HTTP/2 connection to the place. */
	links = loader_h2_links(loader, key);
	count += (int)links;

	/* The count. */
	return count;
}

/*
 * Counts the connections the network thread waits on but one request's:
 * the requests that are past waiting and not over and hold or will hold a
 * connection of their own, and the HTTP/2 connections.
 */
static size_t
loader_connections(
	const struct net_loader *loader,
	const struct net_request *except)
{
	const struct net_request *request;
	size_t links;
	size_t count;

	/* Each request that is past waiting, not over and not a stream of an HTTP/2 connection, but the one asking. */
	count = 0;
	for (request = loader->requests; request != NULL; request = request->next) {
		if (request == except || request->cancelled || request->state == LOADER_ENDED)
			continue;
		if (request->state == LOADER_READY || request->state == LOADER_WAITING || request->state == LOADER_EXCHANGING)
			continue;
		count++;
	}

	/* Each HTTP/2 connection. */
	links = loader_h2_links(loader, NULL);
	count += links;

	/* The count. */
	return count;
}

/*
 * Tells what a request is worth in the order of those that wait for a
 * place (the lower goes first): 0 for a document, a style sheet, a script
 * or what a script fetches, 1 for what is fetched ahead and may not be used
 * (net_send's speculative, until it is urged), and from 2 up for an image,
 * one more for each step it is behind the others (net_send's background).
 */
static int
loader_priority(
	const struct net_request *request)
{
	/* An image waits for what the page is made of and what its scripts fetch, and for what may be used. */
	if (request->kind == NET_FETCH_IMAGE)
		return 2 + request->background;

	/* What may not be used waits for what is. */
	if (request->speculative)
		return 1;
	return 0;
}

/*
 * Starts the request that waits for the place and goes first, when the
 * place has room again: the one of the highest priority, and among those
 * the one that began to wait first; one that cannot start fails.  One that
 * comes to wait for another's answer instead leaves the room to the next.
 */
void
loader_release_place(
	struct net_loader *loader,
	const char *key)
{
	struct net_request *request;
	struct net_request *first;
	int differs;
	int error;

	/* A place without a key (a request that never started) frees nothing; neither does a loader that holds the releases. */
	if (key[0] == '\0' || loader->hold_release != 0)
		return;

	for (;;) {
		/* The request that goes first among those waiting for the place. */
		first = NULL;
		for (request = loader->requests; request != NULL; request = request->next) {
			if (request->cancelled || request->state != LOADER_WAITING || request->awaits != NULL)
				continue;
			differs = strcmp(request->key, key);
			if (differs != 0)
				continue;
			if (first == NULL || loader_priority(request) < loader_priority(first)
			    || (loader_priority(request) == loader_priority(first) && request->wait_order < first->wait_order))
				first = request;
		}

		/* It starts; the end of one that cannot start frees the room again. */
		if (first == NULL)
			return;
		error = loader_begin(first);
		if (error != 0) {
			loader_end(first, error);
			return;
		}

		/* One that came to wait for another's answer leaves its room to the next. */
		if (first->state == LOADER_WAITING && first->awaits != NULL)
			continue;
		return;
	}
}

/*
 * Starts the requests that wait for a place, in the order they go (by
 * priority, then by when they began to wait), until one has to wait again:
 * after the place's HTTP/2 connection was made, ended a stream, took no
 * more streams or ended, or the connection being opened settled on
 * HTTP/1.1.  One that cannot start fails.
 */
void
loader_release_waiters(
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

	/* Each request that goes first among those still waiting, until one waits again. */
	for (;;) {
		first = NULL;
		for (request = loader->requests; request != NULL; request = request->next) {
			if (request->cancelled || request->state != LOADER_WAITING || request->awaits != NULL)
				continue;
			differs = strcmp(request->key, key);
			if (differs != 0)
				continue;
			if (first == NULL || loader_priority(request) < loader_priority(first)
			    || (loader_priority(request) == loader_priority(first) && request->wait_order < first->wait_order))
				first = request;
		}

		/* None is left. */
		if (first == NULL)
			return;

		/* It starts; one that cannot start ends, and one that waits again keeps the rest waiting. */
		error = loader_begin(first);
		if (error != 0) {
			loader_end(first, error);
			continue;
		}

		/* One that waits again keeps the rest waiting; one that came to wait for another's answer leaves its room to them. */
		if (first->state == LOADER_WAITING && first->awaits != NULL)
			continue;
		if (first->state == LOADER_WAITING)
			return;
	}
}

/*
 * Makes a request wait for its place: it does not time out while it
 * waits, and its place among the waiting ones is the order they began to
 * wait in (a start that waits again keeps it).  counted says it waits for
 * the place's limit of connections (the statistics count those waits once
 * a request), not for an HTTP/2 connection's room or outcome.
 */
void
loader_wait(
	struct net_request *request,
	int counted)
{
	struct net_loader *loader;

	/* A wait for the limit of connections is counted once a request. */
	loader = request->loader;
	if (counted && !request->timing.waited_for_host) {
		wb_stats_add(WB_STAT_NET_HOST_WAITS_COUNT, 1);
		request->timing.waited_for_host = 1;
	}

	/* Its place among the waiting ones, kept when it waited already. */
	if (request->state != LOADER_WAITING) {
		request->wait_order = loader->next_wait;
		loader->next_wait++;
	}

	/* It waits, with no time out. */
	request->state = LOADER_WAITING;
	request->wants = 0;
	request->deadline = LOADER_NEVER;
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

/*
 * Tells whether a kept connection has nothing to read: what a server sends on
 * an idle connection (more of an earlier response, or its close) makes it
 * unfit for another request.  A byte is taken without waiting; TLS records
 * that carry no data (a session ticket) are read through by the library.
 */
static int
loader_idle_quiet(
	const struct loader_connection *kept)
{
	unsigned char byte;
	size_t received;
	unsigned wants;
	int error;

	/* Over TLS, or the socket (neither blocks). */
	received = 0;
	if (kept->tls != NULL)
		error = net_tls_read_some(kept->tls, &byte, 1U, &received, &wants);
	else
		error = wb_os_socket_receive(kept->socket, &byte, 1U, &received);

	/* Only "nothing yet" leaves it fit: a byte, the end or a failure do not. */
	if (error != EAGAIN)
		return 0;

	/* Quiet. */
	return 1;
}

/* Closes a connection taken out of the pool. */
static void
loader_idle_close(
	struct loader_connection *kept)
{
	/* TLS, then the socket. */
	if (kept->tls != NULL)
		net_tls_close(kept->tls);
	wb_os_socket_close(kept->socket);
	free(kept);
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
		loader_idle_close(kept);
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

/*
 * The milliseconds an entry stays fresh from now: its max-age less its
 * age, or 0 when it is stale or has no max-age.  An entry of an earlier
 * run is as old as the wall clock says; a clock set back makes it stale.
 */
static int64_t
loader_cache_left(
	const struct loader_entry *entry,
	uint64_t now)
{
	int64_t lifetime;
	int64_t age;

	/* No max-age. */
	if (entry->max_age <= 0)
		return 0;
	lifetime = (int64_t)entry->max_age * 1000;

	/* Its age, by the wall clock for an entry of an earlier run, else by the loader's. */
	if (entry->wall_clock) {
		age = loader_wall() - entry->stored_wall;
		if (age < 0)
			return 0;
	} else if (now > entry->stored_at) {
		age = (int64_t)(now - entry->stored_at);
	} else {
		age = 0;
	}

	/* Stale, or what is left of its max-age. */
	if (age >= lifetime)
		return 0;
	return lifetime - age;
}

/* Tells whether an entry answers without the network: kept for less than its max-age, and not no-cache. */
static int
loader_cache_fresh(
	const struct loader_entry *entry,
	uint64_t now)
{
	/* No entry, or no-cache. */
	if (entry == NULL || entry->no_cache)
		return 0;

	/* Younger than its max-age. */
	return loader_cache_left(entry, now) > 0;
}

/*
 * Answers a request from a cache entry: a 200 with its Content-Type,
 * header lines, body and ETag, and what it says of caching, in place of
 * what an earlier response of the request (a redirect's) said: the
 * seconds it stays fresh from now (-1 without a max-age, 0 when stale),
 * its no-cache, and never no-store (such a response is not kept).
 */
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
	wb_buffer_clear(&request->response.etag);
	wb_buffer_clear(&request->response.url);
	error = wb_buffer_append(&request->response.content_type, entry->content_type.data, entry->content_type.length);
	if (error == 0)
		error = wb_buffer_append(&request->response.body, entry->body.data, entry->body.length);
	if (error == 0)
		error = wb_buffer_append(&request->response.headers, entry->headers.data, entry->headers.length);
	if (error == 0)
		error = wb_buffer_append(&request->response.etag, entry->etag.data, entry->etag.length);
	if (error == 0)
		error = net_url_serialize(&request->url, 0, &request->response.url);
	if (error != 0)
		return error;

	/* What it says of caching. */
	request->response.max_age = -1;
	if (entry->max_age >= 0)
		request->response.max_age = (long)(loader_cache_left(entry, loader_clock()) / 1000);
	request->response.no_store = 0;
	request->response.no_cache = entry->no_cache != 0;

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
	struct wb_buffer vary;
	int credentialed;
	int memory_only;
	int any;
	int keep;
	int error;

	/* Only the 200 of a request that may write the cache concerns it. */
	loader = request->loader;
	if (!request->cache_write || request->response.status != 200)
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

	/* A 200 that says it may be kept, and not larger than the cache (loader_answer_unkept judges the same by the header lines). */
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

	/* What the response varies on, as the request had it: one that varies on anything (Vary: *) is not kept; one that varies on more than the coding stays in memory. */
	wb_buffer_init(&vary);
	memory_only = 0;
	any = 0;
	if (keep) {
		error = loader_vary_response_key(wb_buffer_string(&request->response.headers), wb_buffer_string(&request->request), &vary, &memory_only, &any);
		if (error != 0 || any)
			keep = 0;
	}

	/* One that went without its cookies stays in memory too: the persistent cache keeps only those that went with them, whose record it leaves alone. */
	credentialed = !request->cookies_off;
	if (!credentialed)
		memory_only = 1;

	/* One that may not be kept leaves the URL out of the persistent cache too. */
	if (!keep) {
		disk = loader_disk(loader);
		if (disk != NULL && credentialed)
			net_cache_remove(disk, wb_buffer_string(&url), url.length);
		wb_buffer_release(&kept);
		wb_buffer_release(&vary);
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
	entry = loader_cache_insert(loader, record.url, &record, &vary, memory_only, credentialed);
	wb_buffer_release(&kept);
	wb_buffer_release(&vary);
	if (entry == NULL) {
		wb_buffer_release(&url);
		return;
	}

	/* The persistent cache queues it to be stored too, unless it is kept in memory only: its older record (of one that went with its cookies) goes. */
	if (memory_only && credentialed) {
		disk = loader_disk(loader);
		if (disk != NULL)
			net_cache_remove(disk, wb_buffer_string(&url), url.length);
	}
	loader_cache_persist(loader, entry);
	wb_buffer_release(&url);
}

/*
 * Puts a response in the memory cache, at the front, and drops the least
 * recently used entries until the bodies and header lines fit.  The
 * entry's URL, type, ETag, header lines, key of the Vary fields (vary, which may be NULL) and body are copies; memory_only and
 * credentialed are as the entry's (loader_entry); its time is the response's stored time on
 * the wall clock and now on the monotonic one.  Returns the entry, or
 * NULL for lack of memory (nothing is kept).  The response's body and
 * header lines are at most LOADER_CACHE_MAX together.
 */
static struct loader_entry *
loader_cache_insert(
	struct net_loader *loader,
	const char *url,
	const struct wb_storage_cache_entry *record,
	const struct wb_buffer *vary,
	int memory_only,
	int credentialed)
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
	wb_buffer_init(&entry->vary);
	entry->memory_only = memory_only;
	entry->credentialed = credentialed;
	error = ENOMEM;
	if (entry->url != NULL)
		error = wb_buffer_append(&entry->content_type, record->content_type, record->content_type_length);
	if (error == 0)
		error = wb_buffer_append(&entry->body, record->body, record->body_length);
	if (error == 0)
		error = wb_buffer_append(&entry->etag, record->etag, record->etag_length);
	if (error == 0)
		error = wb_buffer_append(&entry->headers, record->headers, record->headers_length);
	if (error == 0 && vary != NULL)
		error = wb_buffer_append(&entry->vary, vary->data, vary->length);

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
	struct wb_buffer names;
	struct wb_buffer lines;
	struct wb_buffer key;
	int others;
	int any;
	int found;
	int error;

	/* No persistent cache (or one that is left alone). */
	disk = loader_disk(loader);
	if (disk == NULL)
		return NULL;
	wb_buffer_init(&key);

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

	/* A record that varies on more than the coding is not the request's (an older run kept it without a key). */
	wb_buffer_init(&names);
	wb_buffer_init(&lines);
	error = wb_buffer_append(&lines, record.headers, record.headers_length);
	if (error == 0)
		error = loader_vary_names(wb_buffer_string(&lines), &names);
	if (error == 0)
		error = loader_vary_key(wb_buffer_string(&names), "", &key, &others, &any);
	wb_buffer_release(&names);
	wb_buffer_release(&lines);
	if (error != 0 || others || any) {
		wb_buffer_release(&key);
		wb_buffer_release(&bytes);
		return NULL;
	}
	wb_buffer_release(&key);

	/* The memory cache takes it (the persistent cache keeps only responses that went with their cookies), dated by the wall clock until it is revalidated. */
	entry = loader_cache_insert(loader, url, &record, NULL, 0, 1);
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

	/* An entry that varies on more than the coding is not kept across runs. */
	if (entry->memory_only)
		return;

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
	wb_buffer_release(&entry->vary);
	free(entry);
}

/* Tells how many bytes of the cache an entry takes: its body, its header lines and its key of the Vary fields. */
static size_t
loader_entry_bytes(
	const struct loader_entry *entry)
{
	/* The bytes the entry holds that count against LOADER_CACHE_MAX. */
	return entry->body.length + entry->headers.length + entry->vary.length;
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

/*
 * Works out what a request does with the cache from the script's cache
 * mode and lines.  It reads and writes the cache when it is a GET without a
 * body, its mode is not no-store, and the script's lines have no condition
 * (If-None-Match and the like) and no Range; it does not read it for
 * reload, and when the script's own Cache-Control or Pragma says no-cache.
 * A script's max-age=0 makes the default mode revalidate; a condition of
 * its own in the default mode makes the request say max-age=0 itself.
 */
static void
loader_cache_use(
	struct net_request *request,
	const struct net_send *send)
{
	int cacheable;
	int conditional;

	/* Only a GET without a body, whose mode lets it. */
	request->cache_mode = send->cache;
	request->cache_given = send->cache;
	cacheable = (send->method == NULL || strcmp(send->method, "GET") == 0) && send->body == NULL && send->cache != NET_CACHE_NO_STORE;

	/* A condition of the script's own is the script's to answer, and so is a range. */
	conditional = loader_lines_have(send->headers, "if-none-match") || loader_lines_have(send->headers, "if-modified-since")
	    || loader_lines_have(send->headers, "if-unmodified-since") || loader_lines_have(send->headers, "if-match")
	    || loader_lines_have(send->headers, "if-range");
	if (cacheable && conditional && send->cache == NET_CACHE_DEFAULT)
		request->conditional = 1;
	if (conditional || loader_lines_have(send->headers, "range"))
		cacheable = 0;
	request->cache_write = cacheable;
	request->cache_read = cacheable && send->cache != NET_CACHE_RELOAD;
	if (!cacheable)
		return;

	/* What the script's own lines say. */
	if (loader_lines_token(send->headers, "cache-control", "no-cache") || loader_lines_token(send->headers, "pragma", "no-cache"))
		request->cache_read = 0;
	else if (send->cache == NET_CACHE_DEFAULT && loader_lines_token(send->headers, "cache-control", "max-age=0"))
		request->cache_mode = NET_CACHE_NO_CACHE;
}

/*
 * A response to a request of an unsafe method (not one of the safe GET, HEAD,
 * OPTIONS and TRACE, so not a CORS preflight) that is not an error takes the
 * URL's kept response out of the memory and the persistent cache: it is out
 * of date.
 */
static void
loader_cache_invalidate(
	struct net_request *request)
{
	struct loader_entry *entry;
	struct net_cache *disk;
	struct wb_buffer url;
	int error;

	/* Only an unsafe method that succeeded. */
	if (request->method == NULL || strcmp(request->method, "GET") == 0 || strcmp(request->method, "HEAD") == 0
	    || strcmp(request->method, "OPTIONS") == 0 || strcmp(request->method, "TRACE") == 0)
		return;
	if (request->response.status >= 400)
		return;

	/* The URL's entry goes, and its record. */
	wb_buffer_init(&url);
	error = net_url_serialize(&request->url, 1, &url);
	if (error == 0) {
		entry = loader_cache_find(request->loader, wb_buffer_string(&url));
		if (entry != NULL)
			loader_cache_free(request->loader, entry);
		disk = loader_disk(request->loader);
		if (disk != NULL)
			net_cache_remove(disk, wb_buffer_string(&url), url.length);
	}
	wb_buffer_release(&url);
}

/*
 * Writes the text a request sends at its URL now: the fixed headers, the
 * script's lines, extra lines (NULL for none), and the cookies it has.  Also
 * the context its cookies are judged in.  Returns 0 or an error number.
 */
static int
loader_request_text(
	struct net_request *request,
	const char *extra,
	struct wb_buffer *out)
{
	struct net_send send;

	/* What the request sends. */
	memset(&send, 0, sizeof(send));
	send.method = request->method;
	send.headers = request->headers;
	send.referrer = request->referrer;
	send.referrer_policy = request->referrer_policy;
	send.cookie_site = request->cookie_site;
	send.cookie_initiator = request->cookie_initiator;
	send.cookie_top_level = request->cookie_top_level;
	send.origin = request->origin;
	send.mode = request->mode;
	send.frame = request->frame;
	send.scripted = request->scripted;
	send.worker = request->worker;
	send.track = request->track;
	send.body = NULL;
	if (request->has_body) {
		send.body = (const unsigned char *)"";
		if (request->body != NULL)
			send.body = request->body;
	}

	/* The text of the request, keeping the connection. */
	send.body_length = request->body_length;
	request->cookie_context = net_cookie_context(&request->url, &send);
	return net_http_request_text_send(request->cookies_off ? NULL : request->loader->cookies, &request->url, out, 1, extra, request->kind, &send);
}

/*
 * Finds the next field of a block of lines (each ending in LF, CR LF
 * too; the block ends at an empty line or at its end) that is named name,
 * ASCII case ignored: *cursor is where to look from, and moves past the
 * field; *value is its value without the white space around it, *length its
 * length.  Returns 1 for a field found, else 0.
 */
int
loader_lines_next(
	const char **cursor,
	const char *name,
	size_t name_length,
	const char **value,
	size_t *length)
{
	const char *line;
	const char *next;
	const char *end;
	const char *colon;
	const char *start;
	int same;

	/* Each line. */
	line = *cursor;
	while (line != NULL && *line != '\0') {
		next = strchr(line, '\n');
		end = next == NULL ? line + strlen(line) : next;
		next = next == NULL ? end : next + 1;
		if (end != line && end[-1] == '\r')
			end--;

		/* An empty line ends the block. */
		if (end == line)
			break;

		/* A field with a name, the one asked for. */
		colon = memchr(line, ':', (size_t)(end - line));
		same = 0;
		if (colon != NULL && colon != line)
			same = loader_header_same((const unsigned char *)line, (size_t)(colon - line), (const unsigned char *)name, name_length);
		if (!same) {
			line = next;
			continue;
		}

		/* Its value, without the white space around it. */
		start = colon + 1;
		while (start < end && (*start == ' ' || *start == '\t'))
			start++;
		while (end > start && (end[-1] == ' ' || end[-1] == '\t'))
			end--;
		*cursor = next;
		*value = start;
		*length = (size_t)(end - start);
		return 1;
	}

	/* No more. */
	*cursor = line;
	return 0;
}

/* Tells whether the lines (NULL for none) have a field of the name, ASCII case ignored. */
static int
loader_lines_have(
	const char *lines,
	const char *name)
{
	const char *value;
	size_t length;

	return loader_lines_next(&lines, name, strlen(name), &value, &length);
}

/*
 * Appends the value of the fields of a name (name_length bytes, ASCII case
 * ignored) in the lines to out: the values of all the fields of the name in
 * order, joined by ", " (nothing when there is none).  Returns 0 or ENOMEM.
 */
static int
loader_lines_value(
	const char *lines,
	const char *name,
	size_t name_length,
	struct wb_buffer *out)
{
	const char *value;
	size_t length;
	int first;
	int error;

	/* Each field of the name. */
	first = 1;
	error = 0;
	while (error == 0 && loader_lines_next(&lines, name, name_length, &value, &length)) {
		if (!first)
			error = wb_buffer_append_string(out, ", ");
		if (error == 0)
			error = wb_buffer_append(out, value, length);
		first = 0;
	}
	return error;
}

/* Tells whether a comma separated value (length bytes) has the token, ASCII case ignored (the token in lower case). */
static int
loader_value_token(
	const char *value,
	size_t length,
	const char *token)
{
	const char *end;
	const char *stop;
	size_t span;
	size_t at;
	int same;

	/* Each item between the commas, without the white space around it. */
	end = value + length;
	while (value <= end) {
		stop = memchr(value, ',', (size_t)(end - value));
		if (stop == NULL)
			stop = end;
		while (value < stop && (*value == ' ' || *value == '\t'))
			value++;
		span = (size_t)(stop - value);
		while (span != 0 && (value[span - 1U] == ' ' || value[span - 1U] == '\t'))
			span--;
		same = strlen(token) == span;
		for (at = 0; same && at < span; at++)
			same = loader_ascii_lower((unsigned char)value[at]) == token[at];
		if (same)
			return 1;
		value = stop + 1;
	}

	/* Not among them. */
	return 0;
}

/* Tells whether a field of the name in the lines (NULL for none) has the token among its comma separated values. */
int
loader_lines_token(
	const char *lines,
	const char *name,
	const char *token)
{
	const char *value;
	size_t length;
	int found;

	/* Each field of the name. */
	while (loader_lines_next(&lines, name, strlen(name), &value, &length)) {
		found = loader_value_token(value, length, token);
		if (found)
			return 1;
	}
	return 0;
}

/*
 * Writes the names a response's Vary fields give (a block of lines, each
 * ending in LF) to names: each in lower case, ending in LF.  Returns 0 or
 * ENOMEM.
 */
static int
loader_vary_names(
	const char *headers,
	struct wb_buffer *names)
{
	const char *value;
	const char *end;
	const char *stop;
	size_t length;
	size_t at;
	int error;

	/* Each Vary field, each name in it. */
	error = 0;
	while (error == 0 && loader_lines_next(&headers, "vary", 4, &value, &length)) {
		end = value + length;
		while (error == 0 && value <= end) {
			stop = memchr(value, ',', (size_t)(end - value));
			if (stop == NULL)
				stop = end;
			while (value < stop && (*value == ' ' || *value == '\t'))
				value++;
			length = (size_t)(stop - value);
			while (length != 0 && (value[length - 1U] == ' ' || value[length - 1U] == '\t'))
				length--;
			for (at = 0; error == 0 && at < length; at++)
				error = wb_buffer_append_byte(names, (unsigned char)loader_ascii_lower((unsigned char)value[at]));
			if (error == 0 && length != 0)
				error = wb_buffer_append_string(names, "\n");
			value = stop + 1;
		}
	}
	return error;
}

/*
 * Makes the key of what a response varies on, from the names of its Vary
 * fields (loader_vary_names) and the text of the request it answered: a
 * line "name: value" for each name but Accept-Encoding (which every request
 * to one URL has the same), and one for Authorization when the request has it and no
 * name is it (a response to it is not another's, whatever its Vary says).
 * *others is 1 when there is such a line, *any when there is "*" (the
 * response varies on everything).  Returns 0 or ENOMEM.
 */
static int
loader_vary_key(
	const char *names,
	const char *text,
	struct wb_buffer *key,
	int *others,
	int *any)
{
	const char *end;
	size_t length;
	int authorization;
	int error;

	/* Each name. */
	*others = 0;
	*any = 0;
	authorization = 0;
	error = 0;
	while (error == 0 && *names != '\0') {
		end = strchr(names, '\n');
		length = (size_t)(end - names);
		if (length == 1U && names[0] == '*') {
			*any = 1;
		} else if (length != 15U || memcmp(names, "accept-encoding", 15) != 0) {
			*others = 1;
			if (length == 13U && memcmp(names, "authorization", 13) == 0)
				authorization = 1;
			error = wb_buffer_append(key, names, length);
			if (error == 0)
				error = wb_buffer_append_string(key, ": ");

			/* The value the request has (none: empty). */
			if (error == 0)
				error = loader_lines_value(text, names, length, key);
			if (error == 0)
				error = wb_buffer_append_string(key, "\n");
		}
		names = end + 1;
	}

	/* The Authorization the request has, when no name was it. */
	if (error == 0 && !authorization && loader_lines_have(text, "authorization")) {
		*others = 1;
		error = wb_buffer_append_string(key, "authorization: ");
		if (error == 0)
			error = loader_lines_value(text, "authorization", 13, key);
		if (error == 0)
			error = wb_buffer_append_string(key, "\n");
	}
	return error;
}

/*
 * Makes the key of what a response with the header lines (a block of lines,
 * each ending in LF) varies on, for the request whose text it answered (the
 * text as it was sent, with the cookies it had then).  *others and *any are
 * as loader_vary_key's.  Returns 0 or ENOMEM.
 */
static int
loader_vary_response_key(
	const char *headers,
	const char *text,
	struct wb_buffer *key,
	int *others,
	int *any)
{
	struct wb_buffer names;
	int error;

	/* The names, then the key. */
	wb_buffer_init(&names);
	error = loader_vary_names(headers, &names);
	if (error == 0)
		error = loader_vary_key(wb_buffer_string(&names), text, key, others, any);
	wb_buffer_release(&names);
	return error;
}

/*
 * Tells whether a request is one the entry's response may answer, as far as
 * what the response varies on goes: the key the entry's names make with the
 * request's values is the entry's.
 */
static int
loader_vary_matches(
	struct net_request *request,
	const struct loader_entry *entry)
{
	struct wb_buffer names;
	struct wb_buffer text;
	struct wb_buffer now;
	const char *key;
	const char *end;
	const char *colon;
	int others;
	int any;
	int same;
	int error;

	/* A response that varies on nothing answers any request without an Authorization. */
	if (entry->vary.length == 0 && !loader_lines_have(request->headers, "authorization"))
		return 1;

	/* The names of the key. */
	wb_buffer_init(&names);
	wb_buffer_init(&text);
	wb_buffer_init(&now);
	key = wb_buffer_string(&entry->vary);
	error = 0;
	while (error == 0 && *key != '\0') {
		end = strchr(key, '\n');
		colon = memchr(key, ':', (size_t)(end - key));
		if (colon == NULL) {
			error = EINVAL;
			break;
		}
		error = wb_buffer_append(&names, key, (size_t)(colon - key));
		if (error == 0)
			error = wb_buffer_append_string(&names, "\n");
		key = end + 1;
	}

	/* The key they make with what the request would send. */
	if (error == 0)
		error = loader_request_text(request, NULL, &text);
	if (error == 0)
		error = loader_vary_key(wb_buffer_string(&names), wb_buffer_string(&text), &now, &others, &any);

	/* The same key, or the entry is not the request's. */
	same = error == 0 && now.length == entry->vary.length && (now.length == 0 || memcmp(now.data, entry->vary.data, now.length) == 0);
	wb_buffer_release(&now);
	wb_buffer_release(&text);
	wb_buffer_release(&names);
	return same;
}

/*
 * Tells whether the key of an entry the request revalidated is no longer
 * what its header lines (a 304's merged in) make for the text the request
 * sent: they vary on other headers, or on everything.  One that cannot be
 * told is taken as changed.
 */
static int
loader_vary_changed(
	struct net_request *request,
	const struct loader_entry *entry)
{
	struct wb_buffer key;
	int others;
	int any;
	int changed;
	int error;

	/* The key the lines make now. */
	wb_buffer_init(&key);
	error = loader_vary_response_key(wb_buffer_string(&entry->headers), wb_buffer_string(&request->request), &key, &others, &any);

	/* Another one, or none that may be kept. */
	changed = error != 0 || any || key.length != entry->vary.length || (key.length != 0 && memcmp(key.data, entry->vary.data, key.length) != 0);
	wb_buffer_release(&key);
	return changed;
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
	struct net_request *progressed;
	void *unit;
	uint64_t now;

	/*
	 * The ended requests, all of them, each with whether it was aborted, and those whose responses came in part (taken
	 * together: a request is on the second list only until it ends, and one that ended is not on it after the first
	 * dispatch that has it), and the client is told of the next news again.
	 */
	loader = client->loader;
	wb_mutex_lock(&loader->lock);

	taken = client->completed;
	client->completed = NULL;
	client->completed_last = NULL;
	progressed = client->progressed;
	client->progressed = NULL;
	client->progressed_last = NULL;
	client->notified = 0;
	for (request = taken; request != NULL; request = request->queue_next)
		request->aborted = request->asked_cancel;

	wb_mutex_unlock(&loader->lock);

	/* What the responses that are still coming are so far, before any request's end. */
	while (progressed != NULL) {
		/*
		 * The network thread may put the request on the list again as soon as it is off: it stays on (queued) until
		 * the dispatch has read where the list goes on, and is taken off, under the lock.
		 */
		request = progressed;
		wb_mutex_lock(&loader->lock);
		progressed = request->progress_next;
		request->progress_next = NULL;
		request->progress_queued = 0;
		request->aborted = request->asked_cancel;
		wb_mutex_unlock(&loader->lock);

		/* One cancelled or aborted meanwhile, even by an earlier callback, is told nothing. */
		if (request->dropped || request->aborted)
			continue;
		unit = NULL;
		if (begin != NULL)
			unit = begin(context);
		request->teller(request->context, request);
		if (end != NULL)
			end(context, unit);
	}

	/* Each request in turn: its callback, then it goes. */
	while (taken != NULL) {
		request = taken;
		taken = request->queue_next;

		/* One cancelled or aborted meanwhile, even by an earlier callback, only goes (an abort still counted). */
		if (!request->dropped && !request->aborted) {
			request->delivered = 1;
			if (!request->uncounted)
				client->pending--;
			unit = NULL;
			if (begin != NULL)
				unit = begin(context);
			if (request->done != NULL)
				request->done(request->context, request);
			if (end != NULL)
				end(context, unit);
		} else if (!request->dropped && !request->uncounted) {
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
