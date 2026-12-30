/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loader's HTTP/2 connections (links).
 *
 * An https connection whose TLS handshake offered h2 and settled on it
 * (ALPN) becomes the place's link: one connection to the place (scheme,
 * host and port) that carries the requests as the streams of an HTTP/2
 * session (h2.h).  The session has no I/O: the link writes what the
 * session gives out and reads what the server sends into it, on the
 * loader's network thread, which owns the links as it owns the requests.
 *
 * A request on a link has no socket of its own (LOADER_EXCHANGING).  Its
 * text is the HTTP/1.1 text the rest of the loader makes, turned into the
 * fields of its stream (h2-message.h); its response is turned back into
 * the HTTP/1.1 bytes the parser, the recording and the replay read, as
 * the session gives it.  The session's calls only record what they learn
 * (they may not use the session): a request whose stream ended goes on the
 * link's done list, and is finished (parsed, ended or redirected) once the
 * session's receive has returned.
 *
 * Which places speak which protocol is learnt from the handshakes and
 * kept for the loader's life (the origins).  While a place's link is being
 * opened the other requests to the place wait for it; a link takes as
 * many streams as the session allows, and the requests past that wait
 * for one to end.  A link that carries no stream is closed after
 * LOADER_IDLE, with a GOAWAY (at once when it can take no stream).
 *
 * What goes wrong is dealt with here too.  A request the server did not
 * process (its GOAWAY left the stream out, or it refused the stream) is
 * sent again, within limits; one whose place needs HTTP/1.1 is sent again
 * over it.  A connection whose first bytes from the server the session
 * refuses (not HTTP/2, or a first SETTINGS that breaks the rules) makes its
 * place an HTTP/1.1 one from then on, and its requests go again over it.  A
 * connection that merely fails (closed, reset, silent) under a request that
 * has had no byte of a response is sent again when it may be sent twice:
 * twice at most when it is a GET or a HEAD (the connection made for it may
 * fail as well), once when its method is another idempotent one or the link
 * had answered before.  A
 * link that is silent is found by a PING, sent when a request goes over a
 * link that was idle for a while and when a stream's time out finds the link
 * silent.  When the connection a place's first request opens fails, the
 * requests that wait for it fail with it.
 */

#include "net/net.h"
#include "net/h2.h"
#include "net/h2-message.h"
#include "net/loader-private.h"
#include "base/os-net.h"
#include "base/stats.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How many times a GET or a HEAD whose connection failed before it was answered is sent again. */
#define LOADER_H2_LOST_RETRIES	2

static int loader_link_field(void *context, void *stream, int section, const struct hpack_field *field);
static int loader_link_section_end(void *context, void *stream, int section, int end_stream);
static int loader_link_data(void *context, void *stream, const uint8_t *bytes, size_t size, int end_stream);
static void loader_link_closed(void *context, void *stream, const struct h2_end *end);
static int loader_link_drop(struct loader_link *link, struct net_request *request, int error);
static void loader_link_queue(struct loader_link *link, struct net_request *request);
static int loader_link_grow(struct loader_link *link, struct net_request *request, size_t before);
static int loader_link_status(const struct hpack_field *field);
static void loader_link_step(struct loader_link *link);
static int loader_link_write(struct loader_link *link);
static void loader_link_settle(struct loader_link *link);
static void loader_link_fail(struct loader_link *link, int error);
static void loader_link_close(struct loader_link *link);
static void loader_link_again(struct net_request *request);
static int loader_link_idempotent(const struct net_request *request);
static void loader_link_fallback(struct net_loader *loader, const char *key);
static void loader_link_outcome(struct loader_link *link, struct net_request *request);
static void loader_link_priority(const struct net_request *request, unsigned *urgency, int *incremental);

/* The calls of every link's session: its context is the link, a stream's is its request. */
static const struct h2_calls loader_link_calls = {
	loader_link_field,
	loader_link_section_end,
	loader_link_data,
	loader_link_closed
};

/*
 * Tells the protocol known for a place: LOADER_PROTOCOL_H1 or
 * LOADER_PROTOCOL_H2 when a handshake settled it, else
 * LOADER_PROTOCOL_UNKNOWN.  A place looked up becomes the most recently
 * used.
 */
int
loader_h2_origin(
	struct net_loader *loader,
	const char *key)
{
	struct loader_origin *origin;
	int differs;

	/* The place's record, if there is one. */
	for (origin = loader->origins; origin != NULL; origin = origin->next) {
		differs = strcmp(origin->key, key);
		if (differs != 0)
			continue;

		/* Used now, it is the last to be forgotten. */
		origin->used_at = loader_clock();
		return origin->protocol;
	}

	/* Not known. */
	return LOADER_PROTOCOL_UNKNOWN;
}

/*
 * Notes the protocol of a place.  Past LOADER_ORIGINS_MAX places the least
 * recently used is forgotten; without memory nothing is noted (the place
 * stays unknown, which only costs a handshake's offer).
 */
void
loader_h2_remember(
	struct net_loader *loader,
	const char *key,
	int protocol)
{
	struct loader_origin **oldest;
	struct loader_origin **link;
	struct loader_origin *origin;
	int differs;

	/* A place noted already takes the new protocol. */
	for (origin = loader->origins; origin != NULL; origin = origin->next) {
		differs = strcmp(origin->key, key);
		if (differs != 0)
			continue;
		origin->protocol = protocol;
		origin->used_at = loader_clock();
		return;
	}

	/* A full table forgets its least recently used place. */
	if (loader->origin_count >= LOADER_ORIGINS_MAX) {
		oldest = &loader->origins;
		for (link = &loader->origins; *link != NULL; link = &(*link)->next) {
			if ((*link)->used_at < (*oldest)->used_at)
				oldest = link;
		}

		/* It leaves the list. */
		origin = *oldest;
		*oldest = origin->next;
		free(origin);
		loader->origin_count--;
	}

	/* The new record, first in the list. */
	origin = calloc(1, sizeof(*origin));
	if (origin == NULL)
		return;
	snprintf(origin->key, sizeof(origin->key), "%s", key);
	origin->protocol = protocol;
	origin->used_at = loader_clock();
	origin->next = loader->origins;
	loader->origins = origin;
	loader->origin_count++;
}

/*
 * Finds the link of a place that takes new streams: alive, its session
 * OPEN, and not idle so long that it is about to be closed.  Returns it,
 * or NULL.
 */
struct loader_link *
loader_h2_usable(
	struct net_loader *loader,
	const char *key)
{
	struct loader_link *link;
	uint64_t now;
	int differs;
	int state;

	/* Each live link of the place. */
	now = loader_clock();
	for (link = loader->links; link != NULL; link = link->next) {
		if (link->dead)
			continue;
		differs = strcmp(link->key, key);
		if (differs != 0)
			continue;

		/* One that drains or failed takes no new stream. */
		state = h2_session_state(link->session);
		if (state != H2_SESSION_OPEN)
			continue;

		/* One idle past its keep is closed at the next tick: it takes no new stream either. */
		if (link->streams == 0 && link->idle_since + LOADER_IDLE <= now)
			continue;

		/* Found. */
		return link;
	}

	/* The place has none. */
	return NULL;
}

/*
 * Tells whether a request other than except is opening an HTTP/2
 * connection to a place: it offers h2 and is past waiting, before its
 * handshake has ended.  1 when one is, else 0.
 */
int
loader_h2_opening(
	const struct net_loader *loader,
	const char *key,
	const struct net_request *except)
{
	const struct net_request *request;
	int differs;

	/* Each request that opens a connection offering h2. */
	for (request = loader->requests; request != NULL; request = request->next) {
		if (request == except || request->cancelled || request->offer != NET_TLS_OFFER_H2)
			continue;
		if (request->state != LOADER_RESOLVING && request->state != LOADER_CONNECTING && request->state != LOADER_HANDSHAKE)
			continue;
		differs = strcmp(request->key, key);
		if (differs == 0)
			return 1;
	}

	/* None is. */
	return 0;
}

/* Counts the live links of a place (key), or of every place (NULL). */
size_t
loader_h2_links(
	const struct net_loader *loader,
	const char *key)
{
	const struct loader_link *link;
	size_t count;
	int differs;

	/* Each live link, of the place when one is named. */
	count = 0;
	for (link = loader->links; link != NULL; link = link->next) {
		if (link->dead)
			continue;
		if (key != NULL) {
			differs = strcmp(link->key, key);
			if (differs != 0)
				continue;
		}

		/* One more. */
		count++;
	}

	/* The count. */
	return count;
}

/*
 * Makes the connection of a request whose handshake settled on h2 the
 * place's link (its socket and TLS move to the link, which starts its
 * session and queues the connection preface), and sends the request over
 * it.  Returns 0, or why not: the request keeps its connection (when the
 * link could not be made) and the caller ends it.
 */
int
loader_h2_promote(
	struct net_request *request)
{
	struct net_loader *loader;
	struct loader_link *link;
	int error;

	/* The link and its session. */
	loader = request->loader;
	link = calloc(1, sizeof(*link));
	if (link == NULL)
		return ENOMEM;
	error = h2_session_create(NULL, &loader_link_calls, link, &link->session);
	if (error != 0) {
		free(link);
		return error;
	}

	/* The connection is the link's now, idle until the request goes over it. */
	link->loader = loader;
	snprintf(link->key, sizeof(link->key), "%s", request->key);
	link->socket = request->socket;
	link->tls = request->tls;
	link->idle_since = loader_clock();
	link->heard_at = link->idle_since;
	request->socket = WB_OS_SOCKET_NONE;
	request->tls = NULL;
	request->wants = 0;

	/* It joins the loader's links. */
	link->next = loader->links;
	loader->links = link;
	wb_stats_add(WB_STAT_NET_H2_LINKS_COUNT, 1);

	/* The request is its first stream. */
	error = loader_h2_attach(request, link);
	if (error != 0)
		return error;

	/* Succeeded: the place has its link, and the request went over it. */
	return 0;
}

/*
 * Sends a request as a new stream of a link: its HTTP/1.1 text made and
 * turned into fields with its priority, then submitted.  A link with no
 * room makes the request wait for one of its streams to end; a link that
 * takes no more streams makes it start again (over another connection).
 * Returns 0 (sent, waiting or started again), or why it cannot go (the
 * caller ends it).
 */
int
loader_h2_attach(
	struct net_request *request,
	struct loader_link *link)
{
	struct h2_priority_fields flags;
	struct h2_submit submit;
	unsigned urgency;
	uint64_t now;
	uint32_t id;
	int incremental;
	int error;

	/* The request's text, then its fields (what an earlier stream left let go first). */
	error = loader_prepare(request);
	if (error != 0)
		return error;
	h2_request_release(&request->h2);
	error = h2_request_from_text(&request->request, request->url.scheme, &request->h2);
	if (error != 0)
		return error;

	/* Its priority, by what it fetches. */
	loader_link_priority(request, &urgency, &incremental);
	error = h2_request_priority(&request->h2, urgency, incremental, &flags);
	if (error != 0) {
		h2_request_release(&request->h2);
		return error;
	}
	request->urgency = urgency;

	/* Its stream (the session borrows the body from the request's text until the stream ends). */
	memset(&submit, 0, sizeof(submit));
	submit.fields = request->h2.fields;
	submit.count = request->h2.count;
	submit.body = request->h2.body;
	submit.body_size = request->h2.body_size;
	submit.has_body = request->h2.has_body;
	submit.head = request->h2.head;
	submit.priority = &flags;
	error = h2_session_submit(link->session, &submit, request, &id);

	/* No room on the link: the request waits for one of its streams to end. */
	if (error == EAGAIN) {
		h2_request_release(&request->h2);
		loader_wait(request, 0);
		return 0;
	}

	/* A link that takes no more streams: the request starts again, as if the place had none. */
	if (error == EPIPE) {
		h2_request_release(&request->h2);
		error = loader_begin(request);
		if (error != 0)
			return error;

		/* Succeeded: the request went elsewhere (or waits). */
		return 0;
	}

	/* Any other failure ends the request. */
	if (error != 0) {
		h2_request_release(&request->h2);
		return error;
	}

	/* A link that carried nothing for a while may be dead without knowing: a PING after the request tells (the request goes again if it is). */
	now = loader_clock();
	if (link->idle_since != 0 && now - link->idle_since >= LOADER_H2_PING_IDLE && link->ping_deadline == 0) {
		error = h2_session_ping(link->session);
		if (error == 0)
			link->ping_deadline = now + LOADER_H2_PING_WAIT;
	}

	/* The request is the link's stream, with nothing of a response yet and the whole time out. */
	request->link = link;
	request->stream = id;
	request->state = LOADER_EXCHANGING;
	request->wants = 0;
	request->deadline = now + LOADER_TIMEOUT;
	request->final_seen = 0;
	request->error_seen = 0;
	request->owed = 0;
	request->progress = 0;
	request->lost = 0;
	request->reused = link->served;
	memset(&request->end, 0, sizeof(request->end));
	request->timing.protocol = LOADER_PROTOCOL_H2;
	request->timing.sent_us = wb_stats_now_us();
	request->asked_at = now;
	link->streams++;
	link->idle_since = 0;
	wb_stats_add(WB_STAT_NET_H2_STREAMS_COUNT, 1);

	/* Succeeded: the request goes out with the link's next write. */
	return 0;
}

/*
 * Reads a held stream on: the credit of what came while it was held goes back, and the link sends it at the next round.
 * A request on no link, or on a dead one, is left as it is.
 */
void
loader_h2_unpause(
	struct net_request *request)
{
	struct loader_link *link;

	/* A request on no live link. */
	link = request->link;
	if (link == NULL || link->dead)
		return;

	/* The credit, for the link to announce. */
	if (request->owed != 0) {
		h2_session_consume(link->session, request->stream, request->owed);
		request->owed = 0;
	}
	link->resume = 1;
}

/*
 * Takes a request off its link without finishing it: its stream cancelled
 * first when cancel is 1 (the session lets go of its body and returns its
 * credit; no call names it again), off the link's done list, its bytes no
 * longer the link's, and its fields let go.  A request on no link is left
 * as it is.
 */
void
loader_h2_detach(
	struct net_request *request,
	int cancel)
{
	struct net_request **cursor;
	struct loader_link *link;

	/* A request on no link. */
	link = request->link;
	if (link == NULL)
		return;

	/* Its stream ends now when it is cancelled (a dead link's session is gone, and its stream with it). */
	if (cancel && !link->dead)
		h2_session_cancel(link->session, request->stream);

	/* Off the done list, when it waits there. */
	if (request->done_queued) {
		link->done_last = NULL;
		for (cursor = &link->done; *cursor != NULL; cursor = &(*cursor)->done_next) {
			if (*cursor == request) {
				*cursor = request->done_next;
				break;
			}
		}

		/* The list's last request is found again. */
		for (cursor = &link->done; *cursor != NULL; cursor = &(*cursor)->done_next)
			link->done_last = *cursor;
		request->done_next = NULL;
		request->done_queued = 0;
	}

	/* The link carries one stream fewer and holds its bytes no more; with none left it is idle from now. */
	if (link->held >= request->raw.length)
		link->held -= request->raw.length;
	else
		link->held = 0;
	link->streams--;
	if (link->streams == 0)
		link->idle_since = loader_clock();

	/* The request is on no link, and its fields go. */
	request->link = NULL;
	request->stream = 0;
	request->owed = 0;
	h2_request_release(&request->h2);
}

/*
 * Lists each live link's socket in the items of the wait, after the first
 * count, as many as there is room for: readable always, writable when it
 * has bytes to send or TLS waits to write.  Returns the new count; *cut is
 * set when a link was left out.
 */
size_t
loader_h2_gather(
	struct net_loader *loader,
	size_t count,
	int *cut)
{
	struct loader_link *link;
	unsigned wants;
	int output;

	/* Each live link. */
	for (link = loader->links; link != NULL; link = link->next) {
		if (link->dead)
			continue;
		if (count == loader->items_capacity) {
			*cut = 1;
			break;
		}

		/* What it waits for: the server's bytes, and room to send what it has. */
		wants = WB_OS_POLL_READABLE | link->read_wants | link->write_wants;
		output = h2_session_has_output(link->session);
		if (link->wire_sent < link->wire_used || output)
			wants |= WB_OS_POLL_WRITABLE;
		link->wants = wants;

		/* Waits on its socket. */
		loader->items[count].socket = link->socket;
		loader->items[count].wants = wants;
		loader->items[count].found = 0;
		count++;
	}

	/* The count with the links'. */
	return count;
}

/* Steps the links that gave way at the last round with more to read. */
void
loader_h2_resume(
	struct net_loader *loader)
{
	struct loader_link *link;

	/* Each live link that gave way. */
	for (link = loader->links; link != NULL; link = link->next) {
		if (link->dead || !link->resume)
			continue;
		loader_link_step(link);
	}
}

/*
 * Steps the link whose socket the wait found ready, unless it stepped
 * already in this round.  Returns 1 when the socket is a link's, else 0.
 */
int
loader_h2_ready(
	struct net_loader *loader,
	wb_os_socket socket)
{
	struct loader_link *link;

	/* The live link of the socket. */
	for (link = loader->links; link != NULL; link = link->next) {
		if (link->dead || link->socket != socket)
			continue;
		if (link->step_round != loader->round)
			loader_link_step(link);
		return 1;
	}

	/* Not a link's. */
	return 0;
}

/*
 * Watches a request whose stream a link carries: progress of the stream
 * (bytes sent or received) moves its time out; none for LOADER_TIMEOUT
 * cancels the stream and ends the request with ETIMEDOUT.  A link that
 * has been heard from for no longer than that has failed with it: it is
 * closed, and what else it carried goes again or ends.
 */
void
loader_h2_watch(
	struct net_request *request,
	uint64_t now)
{
	struct loader_link *link;
	uint64_t progress;
	int error;

	/* A request on no link has nothing to watch. */
	link = request->link;
	if (link == NULL || link->dead)
		return;

	/* What of the body went is handed over, once a round. */
	if (request->has_body)
		loader_progress_sent(request, h2_session_body_sent(link->session, request->stream));

	/* Progress moves the time out. */
	progress = h2_session_progress(link->session, request->stream);
	if (progress != request->progress) {
		request->progress = progress;
		request->deadline = now + LOADER_TIMEOUT;
		return;
	}

	/* Still in time. */
	if (now < request->deadline)
		return;

	/*
	 * A link that has said nothing for as long may be dead: a PING asks, and the request waits for its answer (or its
	 * absence, which fails the link and sends the requests it carries again by the same rules, this one too) before it
	 * is judged.  One slow stream on a link that answers does not fail the link, nor the uploads on it.
	 */
	if (now - link->heard_at >= LOADER_TIMEOUT) {
		if (link->ping_deadline == 0) {
			error = h2_session_ping(link->session);
			if (error != 0) {
				loader_link_fail(link, ETIMEDOUT);
				return;
			}
			link->ping_deadline = now + LOADER_H2_PING_WAIT;
		}
		request->deadline = link->ping_deadline;
		if (request->deadline <= now)
			request->deadline = now + 1U;
		return;
	}

	/* Out of time on a link that is heard from: the stream is cancelled, and the request ends. */
	loader_h2_detach(request, 1);
	loader_end(request, ETIMEDOUT);
}

/*
 * Looks at the links that carry no stream or wait for a PING's answer:
 * a PING not answered in time, with nothing heard since it was sent,
 * fails its link; one that carries no stream and has been idle since before
 * a time (LOADER_NEVER: all of them), or drains, or can take no stream
 * (the identifiers are spent, or the server allows none) is closed: it
 * sends a GOAWAY (written once, without waiting), and the requests waiting
 * for the place go.
 */
void
loader_h2_expire(
	struct net_loader *loader,
	uint64_t now)
{
	struct loader_link *link;
	int submittable;
	int state;

	/* Each live link. */
	for (link = loader->links; link != NULL; link = link->next) {
		if (link->dead)
			continue;

		/* A PING answered is done with; one not answered in time, with no byte heard since it was sent, is a lost connection. */
		if (link->ping_deadline != 0) {
			if (h2_session_ping_answered(link->session)) {
				link->ping_deadline = 0;
			} else if (now != LOADER_NEVER && now >= link->ping_deadline) {
				if (link->heard_at + LOADER_H2_PING_WAIT <= link->ping_deadline) {
					loader_link_fail(link, ETIMEDOUT);
					continue;
				}
				link->ping_deadline = 0;
			}
		}

		/* One that carries a stream is looked after by the requests' time outs. */
		if (link->streams != 0)
			continue;

		/* An open one that takes streams is kept for LOADER_IDLE; one that drains, failed, or takes none goes at once. */
		state = h2_session_state(link->session);
		submittable = h2_session_can_submit(link->session);
		if (now != LOADER_NEVER && state == H2_SESSION_OPEN && submittable && link->idle_since + LOADER_IDLE > now)
			continue;

		/* Its end is said, it closes, and any request waiting for the place goes elsewhere. */
		h2_session_shutdown(link->session, H2_NO_ERROR);
		loader_link_close(link);
		loader_release_waiters(loader, link->key);
	}
}

/*
 * Tells the earliest time a link must be looked at: 0 when one gave way
 * and reads on at the next round, or can take no stream and carries none
 * (it is closed at once), else the earliest end of an idle link's keep or
 * of a PING's answer, when it is before earliest.  Returns that time, or
 * earliest.
 */
uint64_t
loader_h2_earliest(
	const struct net_loader *loader,
	uint64_t earliest)
{
	const struct loader_link *link;
	int submittable;
	int state;

	/* Each live link. */
	for (link = loader->links; link != NULL; link = link->next) {
		if (link->dead)
			continue;

		/* One that gave way runs at once. */
		if (link->resume)
			return 0;

		/* The answer of a PING is due. */
		if (link->ping_deadline != 0 && link->ping_deadline < earliest)
			earliest = link->ping_deadline;

		/* One that carries no stream: it takes no new one, or it closes at the end of its keep. */
		if (link->streams != 0)
			continue;
		state = h2_session_state(link->session);
		submittable = h2_session_can_submit(link->session);
		if (state != H2_SESSION_OPEN || !submittable)
			return 0;
		if (link->idle_since + LOADER_IDLE < earliest)
			earliest = link->idle_since + LOADER_IDLE;
	}

	/* The earliest time. */
	return earliest;
}

/*
 * Frees the dead links; when all is 1 (the loader ends, its network
 * thread stopped), first takes every request off its link (no call comes
 * any more), ends every live link with a GOAWAY written once, and then
 * frees every link and the places' protocols.
 */
void
loader_h2_release(
	struct net_loader *loader,
	int all)
{
	struct loader_origin *origin;
	struct loader_link **cursor;
	struct loader_link *link;
	struct net_request *request;

	/* As the loader ends: the requests let go of their links, and each live link says its end and closes. */
	if (all) {
		for (request = loader->requests; request != NULL; request = request->next) {
			request->link = NULL;
			request->done_queued = 0;
			request->done_next = NULL;
			h2_request_release(&request->h2);
		}

		/* Each live link says its end and closes. */
		for (link = loader->links; link != NULL; link = link->next) {
			if (link->dead)
				continue;
			h2_session_shutdown(link->session, H2_NO_ERROR);
			loader_link_close(link);
		}
	}

	/* Each dead link leaves the list and is freed (no request points to it). */
	cursor = &loader->links;
	while (*cursor != NULL) {
		link = *cursor;
		if (!link->dead) {
			cursor = &link->next;
			continue;
		}

		/* Unlinked and freed. */
		*cursor = link->next;
		free(link);
	}

	/* As the loader ends, the places' protocols go too. */
	if (!all)
		return;
	while (loader->origins != NULL) {
		origin = loader->origins;
		loader->origins = origin->next;
		free(origin);
	}

	/* None is left. */
	loader->origin_count = 0;
}

/*
 * A request that was opening an HTTP/2 connection to a place ended with an
 * error before its handshake did (the lookup, the connection or the
 * handshake failed or timed out): the requests that wait for that
 * connection end with the same error and the same TLS reason, at once (as
 * they would have had they opened it), not one after the other.  Unless
 * the place has a link by now, or is known to speak HTTP/1.1: the waiting
 * requests go on by the usual ways then.
 */
void
loader_h2_opener_failed(
	struct net_request *opener,
	int error)
{
	struct net_loader *loader;
	struct net_request *request;
	int differs;

	/* A place that has a link, or speaks HTTP/1.1, needs no connection of this kind. */
	loader = opener->loader;
	if (loader_h2_origin(loader, opener->key) == LOADER_PROTOCOL_H1 || loader_h2_usable(loader, opener->key) != NULL) {
		loader_release_waiters(loader, opener->key);
		return;
	}

	/* Each request that waits for the place ends as the opener did; none of them lets another start meanwhile (that one would open the connection again). */
	loader->hold_release++;
	for (request = loader->requests; request != NULL; request = request->next) {
		if (request == opener || request->cancelled || request->state != LOADER_WAITING)
			continue;
		differs = strcmp(request->key, opener->key);
		if (differs != 0)
			continue;
		snprintf(request->reason, sizeof(request->reason), "%s", opener->reason);
		loader_end(request, error);
	}
	loader->hold_release--;
}

/*
 * The session's call for a field of a response: the final response's
 * fields become the HTTP/1.1 status line (from :status) and header lines
 * in the request's raw bytes; an interim response's and the trailers' are
 * left out.  The first field of any section is the time of the response's
 * first byte.  Returns 0, or nonzero (the stream is reset) when the bytes
 * cannot be kept.
 */
static int
loader_link_field(
	void *context,
	void *stream,
	int section,
	const struct hpack_field *field)
{
	struct loader_link *link;
	struct net_request *request;
	size_t before;
	int status;
	int error;

	/* The link and the request. */
	link = context;
	request = stream;

	/* A response came on this link: it works. */
	link->served = 1;

	/* The first field of the response is its first byte. */
	if (request->timing.first_byte_us == 0)
		request->timing.first_byte_us = wb_stats_now_us();

	/* Only the final response's header section goes in the raw bytes. */
	if (section != H2_SECTION_FINAL)
		return 0;

	/* Its first field, :status, makes the status line. */
	before = request->raw.length;
	if (!request->final_seen) {
		status = loader_link_status(field);
		if (status < 0)
			return loader_link_drop(link, request, EPROTO);
		error = h2_response_status(&request->raw, status);
		if (error != 0)
			return loader_link_drop(link, request, error);
		request->final_seen = 1;
	}

	/* The field's header line (none for :status). */
	error = h2_response_field(&request->raw, field);
	if (error != 0)
		return loader_link_drop(link, request, error);

	/* The bytes are counted against the limits. */
	error = loader_link_grow(link, request, before);
	if (error != 0)
		return error;

	/* Succeeded: the field is kept. */
	return 0;
}

/*
 * The session's call for the end of a section: the final response's
 * header lines end with an empty line.  Returns 0, or nonzero (the stream
 * is reset) when the line cannot be kept.
 */
static int
loader_link_section_end(
	void *context,
	void *stream,
	int section,
	int end_stream)
{
	struct loader_link *link;
	struct net_request *request;
	size_t before;
	int error;

	/* Only the final response's header section ends in the raw bytes. */
	link = context;
	request = stream;
	if (section != H2_SECTION_FINAL)
		return 0;

	/* The empty line. */
	before = request->raw.length;
	error = h2_response_end_headers(&request->raw);
	if (error != 0)
		return loader_link_drop(link, request, error);

	/* The bytes are counted against the limits. */
	error = loader_link_grow(link, request, before);
	if (error != 0)
		return error;

	/* The header lines tell those waiting for the answer whether they may take it (they go at the loader's next tick). */
	loader_heard(request, request->raw.data, request->raw.length);

	/* The body begins here; a request that asked to be told has the head handed over unless the response ends with it. */
	request->decode.body_start = request->raw.length;
	if (request->on_progress != NULL && !end_stream) {
		error = loader_progress(request, request->decode.body_start);
		if (error != 0)
			return loader_link_drop(link, request, error);
	}

	/* Succeeded: the header lines are whole. */
	return 0;
}

/*
 * The session's call for content: the bytes join the request's raw bytes,
 * within the largest response (LOADER_MAX_RESPONSE) and the most a link's
 * requests hold (LOADER_H2_LINK_BYTES); past either the request ends with
 * EFBIG.  The credit of what it took goes back to the session once the
 * receive has returned (owed).  Returns 0, or nonzero (the stream is
 * reset).
 */
static int
loader_link_data(
	void *context,
	void *stream,
	const uint8_t *bytes,
	size_t size,
	int end_stream)
{
	struct loader_link *link;
	struct net_request *request;
	int error;

	/* Nothing to keep (the end of the content comes with the stream's end). */
	link = context;
	request = stream;
	if (size == 0)
		return 0;

	/* Within the limits (a count already past one, as a drop leaves it, is not a room). */
	if (request->raw.length >= LOADER_MAX_RESPONSE || size > LOADER_MAX_RESPONSE - request->raw.length)
		return loader_link_drop(link, request, EFBIG);
	if (link->held >= LOADER_H2_LINK_BYTES || size > LOADER_H2_LINK_BYTES - link->held)
		return loader_link_drop(link, request, EFBIG);

	/* The bytes, kept, and owed back to the session as credit. */
	error = wb_buffer_append(&request->raw, bytes, size);
	if (error != 0)
		return loader_link_drop(link, request, error);
	link->held += size;
	request->owed += size;
	wb_stats_add(WB_STAT_NET_RAW_BYTES, (int64_t)size);

	/* A request that asked to be told has the body handed over as far as it has come, unless the response ends with these bytes. */
	if (request->on_progress != NULL && !end_stream && request->final_seen) {
		error = loader_progress(request, request->decode.body_start);
		if (error != 0)
			return loader_link_drop(link, request, error);
	}

	/* Succeeded: the content is kept. */
	return 0;
}

/* The session's call for a stream's end: how it ended is kept, and the request waits on the done list. */
static void
loader_link_closed(
	void *context,
	void *stream,
	const struct h2_end *end)
{
	struct loader_link *link;
	struct net_request *request;

	/* The outcome, for the done list. */
	link = context;
	request = stream;
	request->end = *end;
	loader_link_queue(link, request);
}

/*
 * Ends a request from a call of the session: why is kept, the request
 * waits on the done list (the session resets its stream and makes no call
 * for it again, not even its end).  Returns nonzero, for the call to
 * return.
 */
static int
loader_link_drop(
	struct loader_link *link,
	struct net_request *request,
	int error)
{
	/* Why, then the done list. */
	request->error_seen = error;
	loader_link_queue(link, request);

	/* The stream is to be reset. */
	return 1;
}

/* Puts a request whose stream ended at the end of its link's done list (once). */
static void
loader_link_queue(
	struct loader_link *link,
	struct net_request *request)
{
	/* Already on it. */
	if (request->done_queued)
		return;

	/* After the ones before it. */
	request->done_queued = 1;
	request->done_next = NULL;
	if (link->done_last != NULL)
		link->done_last->done_next = request;
	else
		link->done = request;
	link->done_last = request;
}

/*
 * Counts what a call added to a request's raw bytes (since before) as the
 * link's, and checks the limits.  Returns 0, or nonzero (the request ends
 * with EFBIG and its stream is reset) past one of them.
 */
static int
loader_link_grow(
	struct loader_link *link,
	struct net_request *request,
	size_t before)
{
	size_t added;

	/* The link holds the bytes added. */
	added = request->raw.length - before;
	link->held += added;

	/* Past the largest response, or the most a link's requests hold. */
	if (request->raw.length > LOADER_MAX_RESPONSE || link->held > LOADER_H2_LINK_BYTES)
		return loader_link_drop(link, request, EFBIG);

	/* Succeeded: within the limits. */
	return 0;
}

/* Reads the status of a :status field (three digits); -1 for a field that is not one. */
static int
loader_link_status(
	const struct hpack_field *field)
{
	size_t index;
	int status;
	int differs;

	/* The name. */
	if (field->name_length != 7U)
		return -1;
	differs = memcmp(field->name, ":status", 7U);
	if (differs != 0)
		return -1;

	/* Three digits. */
	if (field->value_length != 3U)
		return -1;
	status = 0;
	for (index = 0; index < 3U; index++) {
		if (field->value[index] < '0' || field->value[index] > '9')
			return -1;
		status = status * 10 + (field->value[index] - '0');
	}

	/* The status. */
	return status;
}

/*
 * Takes a link as far as its socket allows: what waits to be sent is
 * written, what the server sent is read into the session (at most
 * LOADER_STEP_BYTES in a round, then it gives way), the requests whose
 * streams ended are finished after each receive, and what the reading
 * made to send (acknowledgements, credit) is written.  A broken
 * connection fails the link.
 */
static void
loader_link_step(
	struct loader_link *link)
{
	unsigned char chunk[LOADER_CHUNK];
	size_t received;
	unsigned wants;
	int error;

	/* This round's step. */
	link->step_round = link->loader->round;
	link->step_bytes = 0;
	link->resume = 0;

	/* What waits to be sent. */
	error = loader_link_write(link);
	if (error != 0) {
		loader_link_fail(link, error);
		return;
	}

	/* What the server sent, until it must wait or the link read its share. */
	for (;;) {
		error = net_tls_read_some(link->tls, chunk, sizeof(chunk), &received, &wants);
		if (error == EAGAIN) {
			link->read_wants = wants;
			break;
		}

		/* A broken connection fails the link. */
		if (error != 0) {
			loader_link_fail(link, error);
			return;
		}

		/* The server's close ends the link (and what it carries). */
		if (received == 0) {
			loader_link_fail(link, ECONNRESET);
			return;
		}

		/* The bytes go into the session; a connection error fails the link (it finishes the streams that ended before it), else the streams that ended are finished. */
		link->read_wants = 0;
		link->heard_at = loader_clock();
		error = h2_session_receive(link->session, chunk, received);
		if (error != 0) {
			link->broke = (error == EPROTO);
			loader_link_fail(link, error);
			return;
		}
		loader_link_settle(link);

		/* A link that ended meanwhile reads no more. */
		if (link->dead)
			return;

		/* The answer of a PING came with them. */
		if (link->ping_deadline != 0 && h2_session_ping_answered(link->session))
			link->ping_deadline = 0;

		/* What the receive made to send goes at once. */
		error = loader_link_write(link);
		if (error != 0) {
			loader_link_fail(link, error);
			return;
		}

		/* A step that read its share gives way; the rest is read at the next round. */
		link->step_bytes += received;
		if (link->step_bytes >= LOADER_STEP_BYTES) {
			link->resume = 1;
			break;
		}
	}

	/* What the finished requests started meanwhile (a redirect's stream) goes too. */
	error = loader_link_write(link);
	if (error != 0)
		loader_link_fail(link, error);
}

/*
 * Writes what the session gives out, through the link's wire: the bytes
 * taken stay there until all are written (after a write that must wait,
 * TLS is called again with the same bytes), at most LOADER_STEP_BYTES in a
 * step (the rest at the next round).  Returns 0 (all written, or it must
 * wait), or the error of a broken connection.
 */
static int
loader_link_write(
	struct loader_link *link)
{
	size_t written;
	size_t sent;
	unsigned wants;
	int error;

	/* The wire, filled again each time it is all written. */
	written = 0;
	for (;;) {
		if (link->wire_sent == link->wire_used) {
			/* The step's share is written: the rest waits for the next round. */
			if (written >= LOADER_STEP_BYTES)
				return 0;

			/* The next bytes the session gives; none means nothing waits to be written. */
			link->wire_used = h2_session_take(link->session, link->wire, sizeof(link->wire));
			link->wire_sent = 0;
			if (link->wire_used == 0) {
				link->write_wants = 0;
				return 0;
			}
		}

		/* As much as TLS takes now. */
		error = net_tls_write_some(link->tls, link->wire + link->wire_sent, link->wire_used - link->wire_sent, &sent, &wants);
		if (error == EAGAIN) {
			link->write_wants = wants;
			return 0;
		}

		/* A broken connection is the caller's to fail; else the bytes went. */
		if (error != 0)
			return error;
		link->wire_sent += sent;
		written += sent;
	}
}

/*
 * Finishes the requests whose streams ended during the last receive: the
 * credit of the content the open streams took goes back to the session
 * first; then each ended request leaves the link and is finished (parsed,
 * ended or redirected), sent again, or ended with how its stream failed
 * (loader_link_outcome), in the order the streams ended.  Last, when the
 * link has room for a stream again or takes no new ones, the requests
 * waiting for the place go.  A link that is dead has no session any more:
 * only the requests it carried are dealt with.
 */
static void
loader_link_settle(
	struct loader_link *link)
{
	struct net_loader *loader;
	struct net_request *request;
	int submittable;
	int state;

	/* The credit of the content each open stream took. */
	loader = link->loader;
	for (request = loader->requests; request != NULL && !link->dead; request = request->next) {
		if (request->link != link || request->done_queued || request->held || request->owed == 0)
			continue;
		h2_session_consume(link->session, request->stream, request->owed);
		request->owed = 0;
	}

	/* Each request whose stream ended, in the order they ended: it leaves the link, and what became of it is decided. */
	while (link->done != NULL) {
		request = link->done;
		loader_h2_detach(request, 0);
		if (request->cancelled || request->state == LOADER_ENDED)
			continue;
		loader_link_outcome(link, request);
	}

	/* A dead link is left to the one that failed it. */
	if (link->dead)
		return;

	/* Room for a stream, or the link's end of new streams, lets the waiting requests go (over it, or elsewhere). */
	state = h2_session_state(link->session);
	submittable = h2_session_can_submit(link->session);
	if (submittable || state != H2_SESSION_OPEN)
		loader_release_waiters(loader, link->key);
}

/*
 * Decides what became of a request whose stream ended and that left its
 * link (request->end says how the stream ended, request->error_seen what
 * the calls of the session found):
 *  - complete: finished as a response read from a connection;
 *  - a connection that failed under it (the link is dead: the stream was
 *    lost with it, not ended): sent again when no byte of a response came
 *    and the request may be sent twice (once when the link had answered
 *    before or its method is idempotent, LOADER_H2_LOST_RETRIES times when
 *    it is a GET or a HEAD),
 *    and always when the session refused the server's first bytes (the
 *    place does not speak HTTP/2); else ended with the error;
 *  - the server did not process it (retry: its GOAWAY left the stream out,
 *    or it refused the stream): sent again, within the limits of refused
 *    streams and of all the HTTP/2 reasons together;
 *  - HTTP_1_1_REQUIRED (its reset, or its GOAWAY's code): the place goes
 *    to HTTP/1.1 and the request is sent again;
 *  - anything else ends it with the error.
 */
static void
loader_link_outcome(
	struct loader_link *link,
	struct net_request *request)
{
	const struct h2_end *end;
	int limit;
	int lost;
	int error;

	/* How it ended: the calls' own finding (a response they could not keep) comes before the stream's. */
	end = &request->end;
	error = end->error;
	if (request->error_seen != 0)
		error = request->error_seen;

	/* A complete response is finished as one read from a connection. */
	if (error == 0) {
		error = loader_finish(request);
		if (error != 0 && error != EAGAIN)
			loader_end(request, error);
		return;
	}

	/* The calls' finding is the request's own, whatever became of the link. */
	if (request->error_seen != 0) {
		loader_end(request, error);
		return;
	}

	/* A stream lost with its connection: the session's connection error, or the loader's own ending of a link that failed. */
	lost = request->lost || (end->error == EPROTO && end->by_peer);
	if (link->dead && lost) {
		/*
		 * Sent again over HTTP/1.1 (the place does not speak HTTP/2), or when no byte of a response came and
		 * the request may be sent twice: the link had answered before (it may have been closed by the server while the
		 * request was on its way), or the method is idempotent (RFC 9110 9.2.2).  An interim response shows that the
		 * server took the request, which goes again then only when it is a GET or a HEAD.  Those two go a second time,
		 * though the RFC advises against repeating a retry that failed: they change nothing, and the requests a link
		 * carried go together over the next one, which one of them, or the same road, may break too.  A POST on a new
		 * link does not go again, and one that must reach the server at most once never does.
		 */
		limit = 0;
		if (request->timing.first_byte_us == 0 && (request->reused || loader_link_idempotent(request)))
			limit = 1;
		if (loader_method_safe(request))
			limit = LOADER_H2_LOST_RETRIES;
		if (request->once)
			limit = 0;

		/* A link that was silent took a whole time out: another try is made once, not to wait for a third. */
		if (error == ETIMEDOUT && limit > 1)
			limit = 1;
		if (link->preface_failed || (!request->final_seen && request->retried < limit)) {
			if (!link->preface_failed)
				request->retried++;
			if (request->h2_retries < LOADER_H2_RETRIES_MAX) {
				request->h2_retries++;
				loader_link_again(request);
				return;
			}
		}
		loader_end(request, error);
		return;
	}

	/* The place needs HTTP/1.1: it is noted, and the request goes again (its place's protocol sends it over HTTP/1.1). */
	if (error == EPROTONOSUPPORT || (end->retry && end->code == H2_HTTP_1_1_REQUIRED)) {
		loader_link_fallback(link->loader, request->key);
		if (request->h2_retries >= LOADER_H2_RETRIES_MAX) {
			loader_end(request, ECONNRESET);
			return;
		}
		request->h2_retries++;
		loader_link_again(request);
		return;
	}

	/* The server did not process it: it goes again, as many times as the limits say. */
	if (end->retry) {
		if (end->refused) {
			request->refused_retries++;
			if (request->refused_retries > LOADER_H2_REFUSED_RETRIES) {
				loader_end(request, ECONNRESET);
				return;
			}
		}
		if (request->h2_retries >= LOADER_H2_RETRIES_MAX) {
			loader_end(request, ECONNRESET);
			return;
		}
		request->h2_retries++;
		loader_link_again(request);
		return;
	}

	/* Any other end of the stream ends the request. */
	loader_end(request, error);
}

/* Tells whether a request's method is idempotent (RFC 9110 9.2.2); a request without one is a GET. */
static int
loader_link_idempotent(
	const struct net_request *request)
{
	static const char *const methods[] = { "GET", "HEAD", "OPTIONS", "PUT", "DELETE", "TRACE" };
	size_t index;
	int differs;

	/* No method is a GET. */
	if (request->method == NULL)
		return 1;

	/* One of the idempotent methods. */
	for (index = 0; index < sizeof(methods) / sizeof(methods[0]); index++) {
		differs = strcmp(request->method, methods[index]);
		if (differs == 0)
			return 1;
	}

	/* Another (POST, PATCH, ...). */
	return 0;
}

/* Sends a request again from its beginning (the place's protocol decides over what); one that cannot start ends. */
static void
loader_link_again(
	struct net_request *request)
{
	int error;

	/* An answer that was handed over in part cannot be taken back: the request ends. */
	error = loader_progress_reset(request);
	if (error != 0) {
		loader_end(request, error);
		return;
	}

	/* Nothing of the earlier answer stays. */
	wb_buffer_clear(&request->raw);
	request->final_seen = 0;
	request->error_seen = 0;
	request->lost = 0;
	request->reason[0] = '\0';
	request->timing.first_byte_us = 0;
	memset(&request->end, 0, sizeof(request->end));

	/* From the place's connections (or a wait for them). */
	error = loader_begin(request);
	if (error != 0 && error != EAGAIN)
		loader_end(request, error);
}

/* Notes that a place speaks HTTP/1.1 only, as a fallback (counted once a place). */
static void
loader_link_fallback(
	struct net_loader *loader,
	const char *key)
{
	int protocol;

	/* A place that was taken for an HTTP/1.1 one already is not counted again. */
	protocol = loader_h2_origin(loader, key);
	if (protocol == LOADER_PROTOCOL_H1)
		return;

	/* Noted, and counted. */
	loader_h2_remember(loader, key, LOADER_PROTOCOL_H1);
	wb_stats_add(WB_STAT_NET_H2_FALLBACKS_COUNT, 1);
}

/*
 * Fails a link: it is dead at once (no request goes over it any more).  A
 * link that failed before the server's first SETTINGS makes its place an
 * HTTP/1.1 one.  Each request still on it has lost its stream: it is put
 * on the done list with the failure and the TLS reason of a broken
 * connection; the connection closes (a GOAWAY the session has queued is
 * written once), which destroys the session, and only then are the
 * requests finished (sent again or ended, loader_link_settle): none of
 * them is ended while the session still borrows its body.  Last, the
 * requests waiting for the place go (over a new connection).
 */
static void
loader_link_fail(
	struct loader_link *link,
	int error)
{
	struct net_loader *loader;
	struct net_request *request;
	const char *reason;
	int heard;

	/* Dead first, so that nothing started from here goes over it. */
	loader = link->loader;
	link->dead = 1;

	/* A connection whose first bytes from the server the session refused (not HTTP/2, or a first SETTINGS that breaks the rules): the place does not speak HTTP/2, for its requests and the ones to come.  A connection that merely failed (closed, reset, silent) before the preface is no such sign. */
	heard = h2_session_heard_settings(link->session);
	if (!heard && link->broke) {
		link->preface_failed = 1;
		loader_link_fallback(loader, link->key);
	}

	/* The streams the session ended with the connection are on the done list already; every other one is lost with it. */
	reason = net_tls_reason(link->tls);
	for (request = loader->requests; request != NULL; request = request->next) {
		if (request->link != link)
			continue;
		if (!request->done_queued) {
			memset(&request->end, 0, sizeof(request->end));
			request->end.error = error;
			request->end.by_peer = 1;
			request->lost = 1;
			loader_link_queue(link, request);
		}

		/* The reason of a request that failed with the connection is the connection's. */
		if (reason[0] != '\0' && request->end.error != 0)
			snprintf(request->reason, sizeof(request->reason), "%s", reason);
	}

	/* The connection closes (its session goes with it), then the requests it carried are finished. */
	loader_link_close(link);
	loader_link_settle(link);

	/* The requests waiting for the place go over a new connection. */
	loader_release_waiters(loader, link->key);
}

/*
 * Closes a link's connection: what is left to send (a GOAWAY) is written
 * without waiting, then TLS, the socket and the session go and the link is
 * dead (freed at the next gathering of the wait).  The requests it carried
 * must not be ended before this returns (the session may borrow their
 * bodies until it is destroyed).
 */
static void
loader_link_close(
	struct loader_link *link)
{
	size_t written;
	size_t sent;
	unsigned wants;
	int error;

	/* What is left to send, taken from the session in turn, written without waiting: what TLS cannot take now is lost with the connection. */
	written = 0;
	for (;;) {
		if (link->wire_sent == link->wire_used) {
			if (written >= LOADER_STEP_BYTES)
				break;
			link->wire_used = h2_session_take(link->session, link->wire, sizeof(link->wire));
			link->wire_sent = 0;
			if (link->wire_used == 0)
				break;
		}
		error = net_tls_write_some(link->tls, link->wire + link->wire_sent, link->wire_used - link->wire_sent, &sent, &wants);
		if (error != 0 || sent == 0)
			break;
		link->wire_sent += sent;
		written += sent;
	}

	/* TLS, the socket and the session. */
	net_tls_close(link->tls);
	link->tls = NULL;
	wb_os_socket_close(link->socket);
	link->socket = WB_OS_SOCKET_NONE;
	h2_session_destroy(link->session);
	link->session = NULL;

	/* The link is dead. */
	link->dead = 1;
	link->wants = 0;
}

/*
 * Tells a request's priority (RFC 9218) by what it fetches: the urgency
 * (0 the most urgent) and whether its response is used as it comes.
 */
static void
loader_link_priority(
	const struct net_request *request,
	unsigned *urgency,
	int *incremental)
{
	/* Decide by the kind of the fetch. */
	switch (request->kind) {
	case NET_FETCH_DOCUMENT:
		*urgency = 0;
		*incremental = 1;
		break;
	case NET_FETCH_STYLE:
	case NET_FETCH_FONT:
		*urgency = 0;
		*incremental = 0;
		break;
	case NET_FETCH_SCRIPT:
	case NET_FETCH_SCRIPT_API:
		*urgency = 1;
		*incremental = 0;
		break;
	case NET_FETCH_MEDIA:
		*urgency = 3;
		*incremental = 1;
		break;
	case NET_FETCH_IMAGE:
		*urgency = 4;
		*incremental = 1;
		break;
	default:
		*urgency = 3;
		*incremental = 0;
		break;
	}

	/* What is fetched ahead and may not be used goes after what is, before an image (until it is urged). */
	if (request->speculative && *urgency < 2U)
		*urgency = 2;

	/* An image that waits behind the other images goes after them. */
	if (request->kind == NET_FETCH_IMAGE)
		*urgency += (unsigned)request->background;
}

/*
 * Tells the server a request's new priority: a PRIORITY_UPDATE for its
 * stream when the priority it has now differs from the one the stream was
 * last given.  Best effort: without memory the stream keeps the old one.
 */
void
loader_h2_reprioritize(
	struct net_request *request)
{
	uint8_t value[H2_PRIORITY_VALUE_MAX];
	size_t length;
	unsigned urgency;
	int incremental;
	int error;

	/* Only a request whose stream is open on a link. */
	if (request->link == NULL || request->stream == 0U)
		return;

	/* Nothing to tell when the priority is the same. */
	loader_link_priority(request, &urgency, &incremental);
	if (urgency == request->urgency)
		return;

	/* The whole value, as the priority field would carry it (RFC 9218 7). */
	length = h2_priority_value(urgency, incremental, value);
	error = h2_session_priority_update(request->link->session, request->stream, value, length);
	if (error != 0)
		return;

	/* Succeeded: the stream has its new priority. */
	request->urgency = urgency;
}
