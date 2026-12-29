/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loader's WebSocket connections (RFC 6455).
 *
 * A request made with net_loader_client_open_socket runs through the same
 * states as any other (the lookup, the connection, TLS for wss), then sends
 * the opening handshake and reads the server's answer.  An answer that
 * accepts it leaves the connection open in LOADER_CHANNEL, where the frames
 * (net/ws.c) are carried until either side closes it: what the client queued
 * is written, pings are answered at once whatever the client is doing, and
 * the close is agreed (RFC 6455 7).  The request is not shared with
 * the cache, the pool of connections or the limit of connections per place,
 * since it stays open as long as the page wants it.
 *
 * What the client hears is queued on the request as events under the
 * loader's lock and handed over by its progress callback, in order and
 * before the callback of the request's end.
 */

#include "net/net.h"
#include "net/loader-private.h"
#include "base/os-system.h"
#include "userland/base/libcrypto/cryc-sha1.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The text a server's accept value is made of, after the key (RFC 6455 4.2.2). */
#define LOADER_WS_GUID		"258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

/* The bytes of a handshake's key before base64, and of its base64 text with its NUL. */
#define LOADER_WS_NONCE		16U
#define LOADER_WS_ACCEPT_SIZE	29U

/* What every reason of a refused handshake begins with. */
#define LOADER_WS_REFUSED	"Error during WebSocket handshake: "

/* How long a close frame may wait to be written with nothing going, and then its answer, in milliseconds. */
#define LOADER_WS_CLOSE_WAIT	10000U

/* The most bytes of messages a client may leave untaken before nothing more is read. */
#define LOADER_WS_NEWS_MAX	(8U * 1024U * 1024U)

/* The close code of a client that goes away. */
#define LOADER_WS_GOING_AWAY	1001

/* The close code a failure on an over-long message sends. */
#define LOADER_WS_TOO_BIG	1009

static void loader_ws_base64(const unsigned char *bytes, size_t length, char *out);
static int loader_ws_judge(struct net_request *request, struct wb_buffer *protocol);
static int loader_ws_judge_upgrade(struct net_request *request);
static int loader_ws_judge_accept(struct net_request *request);
static int loader_ws_judge_protocol(struct net_request *request, struct wb_buffer *protocol);
static int loader_ws_field(const char *headers, const char *name, const char **value, size_t *length);
static int loader_ws_same(const char *value, size_t length, const char *name);
static int loader_ws_asked(const char *asked, const char *value, size_t length);
static int loader_ws_tell(struct net_request *request, int kind, const void *bytes, size_t length, size_t amount);
static int loader_ws_write(struct net_request *request, unsigned *wants);
static int loader_ws_read(struct net_request *request, unsigned *wants);
static int loader_ws_take(struct net_request *request, const unsigned char *bytes, size_t length);
static int loader_ws_item(struct net_request *request, const struct ws_item *item);
static int loader_ws_close_came(struct net_request *request, const struct ws_item *item);
static int loader_ws_fail(struct net_request *request, int code, const unsigned char *reason, size_t length, int error);
static struct loader_socket_chunk *loader_ws_chunk(int op, const unsigned char *bytes, size_t length, size_t payload, int closes, int *error);
static void loader_ws_append(struct loader_socket_chunk **first, struct loader_socket_chunk *chunk);
static void loader_ws_drop_chunks(struct loader_socket_chunk *chunk);
static void loader_ws_closing(struct net_request *request);
static void loader_ws_send_close(struct net_request *request, int code, const unsigned char *reason, size_t length);
static int loader_ws_queue(struct net_request *request, int op, const unsigned char *bytes, size_t length, size_t payload, int closes);

/*
 * Starts a WebSocket of a client, from its thread: news is called from its
 * dispatch when the request has news to take, and done once when the
 * connection is over.  A request that cannot start fails here.
 */
int
net_loader_client_open_socket(
	struct net_loader_client *client,
	const struct net_socket_open *open,
	net_request_done done,
	net_request_progress news,
	void *context,
	struct net_request **request)
{
	struct net_send send;
	int error;

	/* The request's cookies go as any request's of the page's, and nothing of it is cached. */
	memset(&send, 0, sizeof(send));
	send.cookie_site = open->cookie_site;
	send.cookie_initiator = open->cookie_initiator;
	send.credentials = NET_CREDENTIALS_INCLUDE;
	send.cache = NET_CACHE_NO_STORE;

	/* The request, with its channel. */
	error = loader_start(client, open->url, NET_FETCH_SCRIPT_API, &send, 0, done, news, context, open, request);
	if (error != 0)
		return error;

	/* Succeeded: the connection is under way. */
	return 0;
}

/* Takes the first of a WebSocket's news, the caller's to free; NULL when none waits. */
struct net_socket_event *
net_request_take_socket(
	struct net_request *request)
{
	struct net_loader *loader;
	struct loader_socket *channel;
	struct net_socket_event *event;
	int wake;

	/* The news are queued under the loader's lock. */
	loader = request->loader;
	wb_mutex_lock(&loader->lock);

	channel = request->channel;
	event = channel->news;
	if (event != NULL) {
		channel->news = event->next;
		if (channel->news == NULL)
			channel->news_last = NULL;
		event->next = NULL;
		channel->news_bytes -= event->bytes.length;
	}

	/* Enough was taken: the network thread reads on. */
	wake = 0;
	if (channel->paused && channel->news_bytes <= LOADER_WS_NEWS_MAX / 2U) {
		channel->paused = 0;
		channel->asked = 1;
		loader->socket_asked = 1;
		wake = 1;
	}

	wb_mutex_unlock(&loader->lock);

	if (wake)
		loader_poke(loader);

	/* The event, or none. */
	return event;
}

/* Frees one news of a WebSocket. */
void
net_socket_event_free(
	struct net_socket_event *event)
{
	/* Nothing to free. */
	if (event == NULL)
		return;

	/* Its bytes, then the event. */
	wb_buffer_release(&event->bytes);
	free(event);
}

/* Tells whether the server accepted a WebSocket, for its client's thread. */
int
net_request_socket_opened(
	struct net_request *request)
{
	struct net_loader *loader;
	int opened;

	/* The network thread sets it under the lock. */
	loader = request->loader;
	wb_mutex_lock(&loader->lock);

	opened = request->channel->opened;

	wb_mutex_unlock(&loader->lock);

	/* Whether the client was told of an open connection. */
	return opened;
}

/*
 * Makes the channel of a new request of a WebSocket, with the key of its
 * handshake.  Returns 0, ENOMEM, or why no random key could be made.
 */
int
loader_ws_open(
	struct net_request *request,
	const struct net_socket_open *open)
{
	struct loader_socket *channel;
	unsigned char nonce[LOADER_WS_NONCE];
	const char *origin;
	int error;

	/* The channel, which the request owns from here. */
	channel = calloc(1, sizeof(*channel));
	if (channel == NULL)
		return ENOMEM;
	request->channel = channel;

	/* The origin and the subprotocols asked, copied. */
	origin = "null";
	if (open->origin != NULL)
		origin = open->origin;
	channel->origin = strdup(origin);
	if (channel->origin == NULL)
		return ENOMEM;
	if (open->protocols != NULL) {
		channel->protocols = strdup(open->protocols);
		if (channel->protocols == NULL)
			return ENOMEM;
	}

	/* The key, random bytes in base64 (RFC 6455 4.1). */
	error = wb_os_random(nonce, sizeof(nonce));
	if (error != 0)
		return error;
	loader_ws_base64(nonce, sizeof(nonce), channel->key);

	/* Succeeded: the handshake can be written. */
	return 0;
}

/*
 * Writes the request that opens a request's WebSocket into out.  Returns 0,
 * EINVAL (something in it would break a line), or ENOMEM.
 */
int
loader_ws_prepare(
	struct net_request *request,
	struct wb_buffer *out)
{
	struct loader_socket *channel;
	struct net_send send;
	const char *target;
	int error;

	/* Nothing the client gave may end a line. */
	channel = request->channel;
	if (strpbrk(channel->origin, "\r\n") != NULL)
		return EINVAL;
	if (channel->protocols != NULL && strpbrk(channel->protocols, "\r\n") != NULL)
		return EINVAL;

	/* The request line: the path (at least "/") and the query. */
	target = request->url.path;
	if (target[0] == '\0')
		target = "/";
	error = wb_buffer_printf(out, "GET %s", target);
	if (error == 0 && request->url.query != NULL)
		error = wb_buffer_printf(out, "?%s", request->url.query);

	/* The place it goes to. */
	if (error == 0)
		error = wb_buffer_printf(out, " HTTP/1.1\r\nHost: %s", request->url.host);
	if (error == 0 && request->url.port >= 0)
		error = wb_buffer_printf(out, ":%d", request->url.port);

	/* The fixed lines of the handshake and what the browser says of itself. */
	if (error == 0)
		error = wb_buffer_printf(out, "\r\nConnection: Upgrade\r\nPragma: no-cache\r\nCache-Control: no-cache\r\nUser-Agent: %s\r\n", net_user_agent());
	if (error == 0)
		error = wb_buffer_printf(out, "Upgrade: websocket\r\nOrigin: %s\r\nSec-WebSocket-Version: 13\r\nAccept-Encoding: gzip, deflate\r\n", channel->origin);
	if (error == 0)
		error = wb_buffer_append_string(out, net_accept_language());

	/* The cookies the URL takes. */
	memset(&send, 0, sizeof(send));
	send.cookie_site = request->cookie_site;
	send.cookie_initiator = request->cookie_initiator;
	request->cookie_context = net_cookie_context(&request->url, &send);
	if (error == 0)
		error = net_cookie_header(request->loader->cookies, &request->url, request->cookie_context, out);

	/* The key and the subprotocols asked, and the end of the lines. */
	if (error == 0)
		error = wb_buffer_printf(out, "Sec-WebSocket-Key: %s\r\n", channel->key);
	if (error == 0 && channel->protocols != NULL)
		error = wb_buffer_printf(out, "Sec-WebSocket-Protocol: %s\r\n", channel->protocols);
	if (error == 0)
		error = wb_buffer_append_string(out, "\r\n");
	if (error != 0)
		return error;

	/* Succeeded: the handshake is written. */
	return 0;
}

/*
 * Judges the head of the server's answer to a handshake, in the request's raw
 * bytes.  An answer that accepts it leaves the connection open, with what
 * came after the head in raw, and tells the client; else the reason is kept
 * and EPROTO returned.
 */
int
loader_ws_answer(
	struct net_request *request)
{
	struct loader_socket *channel;
	struct net_cookie_jar *jar;
	struct wb_buffer head;
	struct wb_buffer location;
	struct wb_buffer protocol;
	size_t length;
	int error;

	/* A head that never ends is not one. */
	channel = request->channel;
	if (!request->framing.headers_done) {
		snprintf(request->reason, sizeof(request->reason), LOADER_WS_REFUSED "Response headers are too large");
		return EPROTO;
	}

	/* The head alone is parsed: what follows it is the first frames. */
	wb_buffer_init(&head);
	wb_buffer_init(&location);
	wb_buffer_init(&protocol);
	length = request->framing.body_start;
	error = wb_buffer_append(&head, request->raw.data, length);

	/* Parsed into the request's response, its cookies kept. */
	jar = request->loader->cookies;
	if (request->cookies_off)
		jar = NULL;
	if (error == 0)
		error = net_http_parse_response(jar, &request->url, request->cookie_context, &head, &request->response, &location);
	if (error != 0 && error != ENOMEM) {
		snprintf(request->reason, sizeof(request->reason), LOADER_WS_REFUSED "Invalid status line");
		error = EPROTO;
	}

	/* The answer against what the handshake asked. */
	if (error == 0)
		error = loader_ws_judge(request, &protocol);
	wb_buffer_release(&head);
	wb_buffer_release(&location);
	if (error != 0) {
		wb_buffer_release(&protocol);
		return error;
	}

	/* Accepted: the client hears it, with the subprotocol chosen. */
	error = loader_ws_tell(request, NET_SOCKET_OPEN, protocol.data, protocol.length, 0);
	wb_buffer_release(&protocol);
	if (error != 0)
		return error;

	/* What followed the head stays to be read, and the connection waits without a time out. */
	request->raw.length -= length;
	if (request->raw.length != 0)
		memmove(request->raw.data, request->raw.data + length, request->raw.length);
	wb_mutex_lock(&request->loader->lock);

	channel->opened = 1;

	wb_mutex_unlock(&request->loader->lock);

	request->state = LOADER_CHANNEL;
	request->deadline = LOADER_NEVER;
	request->wants = WB_OS_POLL_READABLE;

	/* Succeeded: frames are carried from now on. */
	return 0;
}

/* Queues one message of an open WebSocket, from its client's thread. */
int
net_request_socket_send(
	struct net_request *request,
	int kind,
	const unsigned char *bytes,
	size_t length)
{
	int error;
	int op;

	/* Only the messages of a WebSocket go this way. */
	if (request->channel == NULL || (kind != NET_SOCKET_TEXT && kind != NET_SOCKET_BINARY))
		return EINVAL;
	op = WS_TEXT;
	if (kind == NET_SOCKET_BINARY)
		op = WS_BINARY;

	/* One frame, counted as so much of the message's payload. */
	error = loader_ws_queue(request, op, bytes, length, length, 0);
	if (error != 0)
		return error;

	/* Succeeded: the network thread writes it. */
	return 0;
}

/* Queues the close frame of a WebSocket, with a code and reason unless the code is 0, from its client's thread. */
int
net_request_socket_close(
	struct net_request *request,
	int code,
	const unsigned char *reason,
	size_t length)
{
	unsigned char payload[125];
	size_t size;
	int error;

	/* A code and reason are what fits in a control frame. */
	if (request->channel == NULL || length > sizeof(payload) - 2U)
		return EINVAL;
	size = 0;
	if (code != 0) {
		payload[0] = (unsigned char)(code >> 8);
		payload[1] = (unsigned char)code;
		if (length != 0)
			memcpy(payload + 2, reason, length);
		size = 2U + length;
	}

	/* The close frame goes after what was queued before it. */
	error = loader_ws_queue(request, WS_CLOSE, payload, size, 0, 1);
	if (error != 0)
		return error;

	/* Succeeded: the network thread writes it. */
	return 0;
}

/* Has the client's thread told again of the news a WebSocket's request still holds. */
void
net_request_socket_again(
	struct net_request *request)
{
	struct net_loader *loader;
	struct net_loader_client *client;
	int wake;

	/* A request that ended gets the rest with its end. */
	loader = request->loader;
	wake = 0;
	wb_mutex_lock(&loader->lock);

	client = request->client;
	if (!request->finished && !client->closing && request->channel != NULL && request->channel->news != NULL) {
		loader_progress_queue(request, client);
		loader->news_asked = 1;
		wake = 1;
	}

	wb_mutex_unlock(&loader->lock);

	if (wake)
		loader_poke(loader);
}

/* The close the server sent (clean), or 1006 and no reason, for the callback of the request's end. */
void
net_request_socket_end(
	const struct net_request *request,
	int *code,
	const char **reason,
	size_t *length,
	int *clean)
{
	const struct loader_socket *channel;

	/* A connection that ended without the server's close frame was not clean. */
	channel = request->channel;
	*code = 1006;
	*reason = "";
	*length = 0;
	*clean = 0;
	if (channel == NULL || !channel->close_got)
		return;

	/* The server's own code and reason; 1005 says it named no code. */
	*code = channel->code;
	if (*code == 0)
		*code = 1005;
	if (channel->reason.length != 0) {
		*reason = (const char *)channel->reason.data;
		*length = channel->reason.length;
	}
	*clean = 1;
}

/*
 * Moves an open WebSocket on: what is queued is written and what the server
 * sends is read, until both must wait.  A close sent and a close come end
 * the connection.  Returns EAGAIN while it waits (or after it ended the
 * request), LOADER_YIELD after its share of bytes, or why the connection is
 * over.
 */
int
loader_ws_step(
	struct net_request *request)
{
	struct loader_socket *channel;
	unsigned write_wants;
	unsigned read_wants;
	int asked;
	int paused;
	int error;

	/* A close the client queued gets a time to go by, so that a server that reads no more cannot keep the connection. */
	channel = request->channel;
	wb_mutex_lock(&request->loader->lock);

	asked = channel->close_asked;
	channel->close_asked = 0;

	wb_mutex_unlock(&request->loader->lock);

	if (asked)
		loader_ws_closing(request);

	/* Writing and reading take turns, so that a pong or a close answered goes at once. */
	read_wants = 0;
	for (;;) {
		write_wants = 0;
		error = loader_ws_write(request, &write_wants);
		if (error != 0)
			return error;

		/* Both sides said close: the connection is over without waiting for the server to end it. */
		if (channel->close_sent && channel->close_got) {
			loader_end(request, 0);
			return EAGAIN;
		}

		/* Nothing is read after the server's close. */
		if (channel->close_got) {
			read_wants = 0;
			break;
		}

		/* Nor while the client has too much to take: TCP then holds the server back. */
		wb_mutex_lock(&request->loader->lock);

		if (channel->news_bytes > LOADER_WS_NEWS_MAX)
			channel->paused = 1;
		paused = channel->paused;

		wb_mutex_unlock(&request->loader->lock);

		if (paused) {
			read_wants = 0;
			break;
		}

		read_wants = WB_OS_POLL_READABLE;
		error = loader_ws_read(request, &read_wants);
		if (error == EAGAIN)
			break;
		if (error != 0)
			return error;

		/* A step that did its share gives way. */
		if (request->step_bytes >= LOADER_STEP_BYTES)
			return LOADER_YIELD;
	}

	/* Waits for whichever of the two waits. */
	request->wants = read_wants | write_wants;
	return EAGAIN;
}

/*
 * Writes the frames waiting, the network thread's own first; nothing follows
 * a close frame.  Returns 0 (all went, or the socket must become ready for
 * what *wants says), LOADER_YIELD, or why the connection is over.
 */
static int
loader_ws_write(
	struct net_request *request,
	unsigned *wants)
{
	struct loader_socket *channel;
	struct loader_socket_chunk *chunk;
	size_t length;
	size_t sent;
	size_t payload;
	unsigned waits;
	int error;

	/* Each frame in turn, until there is none or the socket takes no more. */
	channel = request->channel;
	for (;;) {
		/* The next frame, unless one is half written or the close went. */
		if (channel->wire == NULL && !channel->close_sent) {
			chunk = channel->urgent;
			if (chunk != NULL) {
				channel->urgent = chunk->next;
			} else {
				wb_mutex_lock(&request->loader->lock);

				chunk = channel->out;
				if (chunk != NULL) {
					channel->out = chunk->next;
					if (channel->out == NULL)
						channel->out_last = NULL;
				}

				wb_mutex_unlock(&request->loader->lock);
			}
			if (chunk != NULL)
				chunk->next = NULL;
			channel->wire = chunk;
			channel->wire_sent = 0;
		}
		chunk = channel->wire;
		if (chunk == NULL)
			return 0;

		/*
		 * At most a TLS record of it: a write TLS must wait on is made
		 * again with the same bytes and length, which the same frame and
		 * the same count written give.
		 */
		length = chunk->bytes.length - channel->wire_sent;
		if (length > LOADER_CHUNK)
			length = LOADER_CHUNK;
		sent = 0;
		waits = WB_OS_POLL_WRITABLE;
		if (request->tls != NULL) {
			error = net_tls_write_some(request->tls, chunk->bytes.data + channel->wire_sent, length, &sent, &waits);
		} else {
			error = wb_os_socket_send(request->socket, chunk->bytes.data + channel->wire_sent, length, &sent);
		}
		if (error == EAGAIN) {
			*wants = waits;
			return 0;
		}
		if (error != 0)
			return error;
		channel->wire_sent += sent;
		request->step_bytes += sent;

		/* While a close waits behind other frames, each byte that goes gives it time again. */
		if (channel->closing && sent != 0)
			request->deadline = loader_clock() + LOADER_WS_CLOSE_WAIT;

		/* A frame that went whole; after a close frame the server's answer has a time to come by. */
		if (channel->wire_sent == chunk->bytes.length) {
			if (chunk->closes) {
				channel->close_sent = 1;
				request->deadline = loader_clock() + LOADER_WS_CLOSE_WAIT;
			}
			payload = chunk->payload;
			wb_buffer_release(&chunk->bytes);
			free(chunk);
			channel->wire = NULL;

			/* The client counts the message's bytes as no longer waiting. */
			if (payload != 0) {
				error = loader_ws_tell(request, NET_SOCKET_SENT, NULL, 0, payload);
				if (error != 0)
					return error;
			}
		}
		if (request->step_bytes >= LOADER_STEP_BYTES)
			return LOADER_YIELD;
	}
}

/*
 * Reads what has come: the bytes that followed the server's answer first,
 * then the connection's.  Returns 0 (something was read), EAGAIN (*wants
 * says what the socket must become ready for), or why the connection is
 * over.
 */
static int
loader_ws_read(
	struct net_request *request,
	unsigned *wants)
{
	unsigned char chunk[LOADER_CHUNK];
	size_t received;
	int error;

	/* What came with the head is read before the socket is. */
	if (request->raw.length != 0) {
		received = request->raw.length;
		request->raw.length = 0;
		error = loader_ws_take(request, request->raw.data, received);
		if (error != 0)
			return error;
		return 0;
	}

	/* Over TLS (which says what it waits for), or the socket. */
	received = 0;
	if (request->tls != NULL) {
		error = net_tls_read_some(request->tls, chunk, sizeof(chunk), &received, wants);
	} else {
		error = wb_os_socket_receive(request->socket, chunk, sizeof(chunk), &received);
	}
	if (error != 0)
		return error;

	/* A connection the server ended without a close frame. */
	if (received == 0)
		return ECONNRESET;
	request->step_bytes += received;
	error = loader_ws_take(request, chunk, received);
	if (error != 0)
		return error;

	/* Succeeded: more may come. */
	return 0;
}

/* Takes the bytes read into frames, and each whole one as it comes, up to the server's close. */
static int
loader_ws_take(
	struct net_request *request,
	const unsigned char *bytes,
	size_t length)
{
	struct loader_socket *channel;
	struct ws_item item;
	size_t at;
	size_t used;
	int error;

	/* Each frame the bytes complete. */
	channel = request->channel;
	for (at = 0; at < length && !channel->close_got; at += used) {
		used = 0;
		error = ws_reader_feed(&channel->reader, bytes + at, length - at, &used, &item);
		if (error == EPROTO) {
			/* The reason is told the server unless it is for the console alone. */
			snprintf(request->reason, sizeof(request->reason), "%s", channel->reader.reason);
			error = EPROTO;
			if (channel->reader.code == LOADER_WS_TOO_BIG)
				error = EFBIG;
			return loader_ws_fail(request, channel->reader.code, (const unsigned char *)channel->reader.reason,
			    channel->reader.quiet ? 0 : strlen(channel->reader.reason), error);
		}
		if (error != 0)
			return error;
		if (item.op < 0)
			continue;
		error = loader_ws_item(request, &item);
		if (error != 0)
			return error;
	}

	/* A frame that came with the close, after it: the server broke the protocol, after the close is answered. */
	if (channel->close_got && at < length) {
		channel->close_got = 0;
		snprintf(request->reason, sizeof(request->reason), "Data frame received after close");
		return loader_ws_fail(request, channel->code, channel->reason.data, channel->reason.length, EPROTO);
	}

	/* Succeeded: all of it was taken. */
	return 0;
}

/* Acts on one whole message or control frame. */
static int
loader_ws_item(
	struct net_request *request,
	const struct ws_item *item)
{
	struct loader_socket *channel;
	struct loader_socket_chunk *chunk;
	int error;

	/* By what it is. */
	channel = request->channel;
	error = 0;
	if (item->op == WS_TEXT) {
		error = loader_ws_tell(request, NET_SOCKET_TEXT, item->bytes, item->length, 0);
	} else if (item->op == WS_BINARY) {
		error = loader_ws_tell(request, NET_SOCKET_BINARY, item->bytes, item->length, 0);
	} else if (item->op == WS_PING) {
		/* The same bytes back, at once, whatever the client is doing (RFC 6455 5.5.3). */
		chunk = loader_ws_chunk(WS_PONG, item->bytes, item->length, 0, 0, &error);
		if (chunk != NULL)
			loader_ws_append(&channel->urgent, chunk);
	} else if (item->op == WS_CLOSE) {
		error = loader_ws_close_came(request, item);
	}

	/* A pong has nothing to do. */
	return error;
}

/* Takes the server's close frame: the client is told, and the frame is answered unless a close went already. */
static int
loader_ws_close_came(
	struct net_request *request,
	const struct ws_item *item)
{
	struct loader_socket *channel;
	struct loader_socket_chunk *chunk;
	struct loader_socket_chunk *dropped;
	int error;

	/* The code (0 for none) and reason, kept for the end. */
	channel = request->channel;
	channel->close_got = 1;
	channel->code = 0;
	if (item->length >= 2U) {
		channel->code = (item->bytes[0] << 8) | item->bytes[1];
		error = wb_buffer_append(&channel->reason, item->bytes + 2, item->length - 2U);
		if (error != 0)
			return error;
	}
	error = loader_ws_tell(request, NET_SOCKET_CLOSING, NULL, 0, 0);
	if (error != 0)
		return error;
	if (channel->close_sent)
		return 0;

	/* What the client queued and is not begun is dropped, and the same frame goes back (RFC 6455 5.5.1). */
	wb_mutex_lock(&request->loader->lock);

	dropped = channel->out;
	channel->out = NULL;
	channel->out_last = NULL;

	wb_mutex_unlock(&request->loader->lock);

	loader_ws_drop_chunks(dropped);
	chunk = loader_ws_chunk(WS_CLOSE, item->bytes, item->length, 0, 1, &error);
	if (chunk == NULL)
		return error;
	loader_ws_append(&channel->urgent, chunk);
	loader_ws_closing(request);

	/* Succeeded: the close is answered. */
	return 0;
}

/*
 * Fails an open WebSocket: the close frame of code and reason (none for code
 * 0) is written once, as far as it goes, unless a frame is half written or a
 * close went, and error returned.
 */
static int
loader_ws_fail(
	struct net_request *request,
	int code,
	const unsigned char *reason,
	size_t length,
	int error)
{
	struct loader_socket *channel;

	/* A frame begun must be ended before another may go. */
	channel = request->channel;
	if (channel->wire != NULL || channel->close_sent)
		return error;
	loader_ws_send_close(request, code, reason, length);

	/* The failure of the connection. */
	return error;
}

/* Writes a close frame of code and reason once, without waiting and whatever comes of it: the connection goes. */
static void
loader_ws_send_close(
	struct net_request *request,
	int code,
	const unsigned char *reason,
	size_t length)
{
	struct loader_socket_chunk *chunk;
	unsigned char payload[125];
	size_t size;
	size_t sent;
	unsigned waits;
	int failed;

	/* The payload: none for code 0, else the code and as much reason as fits. */
	size = 0;
	if (code != 0) {
		payload[0] = (unsigned char)(code >> 8);
		payload[1] = (unsigned char)code;
		if (length > sizeof(payload) - 2U)
			length = sizeof(payload) - 2U;
		if (length != 0)
			memcpy(payload + 2, reason, length);
		size = 2U + length;
	}
	failed = 0;
	chunk = loader_ws_chunk(WS_CLOSE, payload, size, 0, 1, &failed);
	if (chunk == NULL)
		return;

	/* Over TLS or the socket. */
	sent = 0;
	waits = 0;
	if (request->tls != NULL) {
		(void)net_tls_write_some(request->tls, chunk->bytes.data, chunk->bytes.length, &sent, &waits);
	} else {
		(void)wb_os_socket_send(request->socket, chunk->bytes.data, chunk->bytes.length, &sent);
	}
	loader_ws_drop_chunks(chunk);
}

/* Makes one frame to be written; NULL with why in *error. */
static struct loader_socket_chunk *
loader_ws_chunk(
	int op,
	const unsigned char *bytes,
	size_t length,
	size_t payload,
	int closes,
	int *error)
{
	struct loader_socket_chunk *chunk;

	/* The record, then the frame in it. */
	chunk = calloc(1, sizeof(*chunk));
	if (chunk == NULL) {
		*error = ENOMEM;
		return NULL;
	}
	chunk->payload = payload;
	chunk->closes = closes;
	wb_buffer_init(&chunk->bytes);
	*error = ws_frame(op, bytes, length, &chunk->bytes);
	if (*error != 0) {
		loader_ws_drop_chunks(chunk);
		return NULL;
	}

	/* The frame. */
	return chunk;
}

/* Puts a frame at the end of a list. */
static void
loader_ws_append(
	struct loader_socket_chunk **first,
	struct loader_socket_chunk *chunk)
{
	/* Found by walking to the end. */
	while (*first != NULL)
		first = &(*first)->next;
	*first = chunk;
}

/* Frees a list of frames. */
static void
loader_ws_drop_chunks(
	struct loader_socket_chunk *chunk)
{
	struct loader_socket_chunk *next;

	/* Each in turn. */
	while (chunk != NULL) {
		next = chunk->next;
		wb_buffer_release(&chunk->bytes);
		free(chunk);
		chunk = next;
	}
}

/* Starts the time a close frame has to be written by. */
static void
loader_ws_closing(
	struct net_request *request)
{
	/* From now, moved on by each byte written. */
	request->channel->closing = 1;
	request->deadline = loader_clock() + LOADER_WS_CLOSE_WAIT;
}

/* Queues a frame of the client's and wakes the network thread to write it. */
static int
loader_ws_queue(
	struct net_request *request,
	int op,
	const unsigned char *bytes,
	size_t length,
	size_t payload,
	int closes)
{
	struct loader_socket *channel;
	struct loader_socket_chunk *chunk;
	struct net_loader *loader;
	int error;

	/* The frame is made before the lock is taken. */
	error = 0;
	chunk = loader_ws_chunk(op, bytes, length, payload, closes, &error);
	if (chunk == NULL)
		return error;

	/* Last of what the client queued. */
	loader = request->loader;
	channel = request->channel;
	wb_mutex_lock(&loader->lock);

	if (channel->out_last != NULL)
		channel->out_last->next = chunk;
	else
		channel->out = chunk;
	channel->out_last = chunk;
	channel->asked = 1;
	if (closes)
		channel->close_asked = 1;
	loader->socket_asked = 1;

	wb_mutex_unlock(&loader->lock);

	loader_poke(loader);

	/* Succeeded: the frame is queued. */
	return 0;
}

/*
 * Says goodbye on an open WebSocket that is about to be closed because its
 * client goes (a page left, a frame removed, a worker ended): a close of 1001
 * (RFC 6455 7.4.1), written once without waiting, unless a close went or a
 * frame is half written.
 */
void
loader_ws_leave(
	struct net_request *request)
{
	struct loader_socket *channel;

	/* Only an open WebSocket has anything to say. */
	channel = request->channel;
	if (channel == NULL || request->state != LOADER_CHANNEL || channel->close_sent)
		return;
	if (channel->wire != NULL && channel->wire_sent != 0)
		return;
	loader_ws_send_close(request, LOADER_WS_GOING_AWAY, NULL, 0);
}

/* Lets go of the channel of a request, if it has one. */
void
loader_ws_release(
	struct net_request *request)
{
	struct loader_socket *channel;
	struct net_socket_event *event;

	/* No channel. */
	channel = request->channel;
	if (channel == NULL)
		return;

	/* The news nobody took. */
	while (channel->news != NULL) {
		event = channel->news;
		channel->news = event->next;
		net_socket_event_free(event);
	}

	/* The frames not written, and what was being read. */
	loader_ws_drop_chunks(channel->urgent);
	loader_ws_drop_chunks(channel->wire);
	loader_ws_drop_chunks(channel->out);
	ws_reader_release(&channel->reader);
	wb_buffer_release(&channel->reason);

	/* The channel and what it kept. */
	free(channel->origin);
	free(channel->protocols);
	free(channel);
	request->channel = NULL;
}

/* Writes bytes as base64 (RFC 4648), ending in a NUL, into out, which has room for it. */
static void
loader_ws_base64(
	const unsigned char *bytes,
	size_t length,
	char *out)
{
	static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	unsigned long group;
	size_t at;
	size_t left;
	size_t written;

	/* Three bytes make four characters; the last group is padded. */
	written = 0;
	for (at = 0; at < length; at += 3U) {
		left = length - at;
		group = (unsigned long)bytes[at] << 16;
		if (left > 1U)
			group |= (unsigned long)bytes[at + 1U] << 8;
		if (left > 2U)
			group |= bytes[at + 2U];
		out[written] = alphabet[(group >> 18) & 63U];
		out[written + 1U] = alphabet[(group >> 12) & 63U];
		out[written + 2U] = '=';
		out[written + 3U] = '=';
		if (left > 1U)
			out[written + 2U] = alphabet[(group >> 6) & 63U];
		if (left > 2U)
			out[written + 3U] = alphabet[group & 63U];
		written += 4U;
	}
	out[written] = '\0';
}

/*
 * Judges an answer whose head was parsed (RFC 6455 4.1): the status, the
 * header lines of the upgrade, the subprotocol (its name into protocol) and no
 * extension.  Returns 0, EPROTO with the reason kept, or ENOMEM.
 */
static int
loader_ws_judge(
	struct net_request *request,
	struct wb_buffer *protocol)
{
	const char *value;
	const char *headers;
	size_t length;
	int count;
	int error;

	/* Only a switch of protocols accepts it: a redirect or a challenge does not. */
	if (request->response.status != 101) {
		snprintf(request->reason, sizeof(request->reason), LOADER_WS_REFUSED "Unexpected response code: %d", request->response.status);
		return EPROTO;
	}

	/* The upgrade and the accept value the key calls for. */
	error = loader_ws_judge_upgrade(request);
	if (error != 0)
		return error;
	error = loader_ws_judge_accept(request);
	if (error != 0)
		return error;

	/* The subprotocol, which must be one of those asked. */
	error = loader_ws_judge_protocol(request, protocol);
	if (error != 0)
		return error;

	/* No extension was asked, so none may be used. */
	headers = wb_buffer_string(&request->response.headers);
	count = loader_ws_field(headers, "sec-websocket-extensions", &value, &length);
	if (count != 0) {
		snprintf(request->reason, sizeof(request->reason), LOADER_WS_REFUSED "Found an unsupported extension in the 'Sec-WebSocket-Extensions' header");
		return EPROTO;
	}

	/* Succeeded: the server accepted the handshake. */
	return 0;
}

/* Judges the Upgrade and Connection lines of an answer. */
static int
loader_ws_judge_upgrade(
	struct net_request *request)
{
	const char *headers;
	const char *value;
	size_t length;
	int count;
	int same;
	int token;

	/* One Upgrade line, naming websocket. */
	headers = wb_buffer_string(&request->response.headers);
	count = loader_ws_field(headers, "upgrade", &value, &length);
	if (count == 0) {
		snprintf(request->reason, sizeof(request->reason), LOADER_WS_REFUSED "'Upgrade' header is missing");
		return EPROTO;
	}

	/* Its value, whatever the case. */
	same = loader_ws_same(value, length, "websocket");
	if (count != 1 || !same) {
		snprintf(request->reason, sizeof(request->reason), LOADER_WS_REFUSED "'Upgrade' header value is not 'WebSocket'");
		return EPROTO;
	}

	/* A Connection line with the upgrade token. */
	token = loader_lines_token(headers, "connection", "upgrade");
	if (!token) {
		snprintf(request->reason, sizeof(request->reason), LOADER_WS_REFUSED "'Connection' header value must contain 'Upgrade'");
		return EPROTO;
	}

	/* Succeeded: the connection is upgraded. */
	return 0;
}

/* Judges the Sec-WebSocket-Accept line of an answer against the key sent. */
static int
loader_ws_judge_accept(
	struct net_request *request)
{
	struct cryc_sha1 hash;
	uint8_t digest[CRYC_SHA1_SIZE];
	char expected[LOADER_WS_ACCEPT_SIZE];
	const char *headers;
	const char *value;
	size_t length;
	int count;
	int differs;

	/* The value the key calls for: the SHA-1 of the key and the fixed text, in base64. */
	cryc_sha1_init(&hash);
	cryc_sha1_update(&hash, (const uint8_t *)request->channel->key, strlen(request->channel->key));
	cryc_sha1_update(&hash, (const uint8_t *)LOADER_WS_GUID, strlen(LOADER_WS_GUID));
	cryc_sha1_final(&hash, digest);
	loader_ws_base64(digest, sizeof(digest), expected);

	/* One line of it. */
	headers = wb_buffer_string(&request->response.headers);
	count = loader_ws_field(headers, "sec-websocket-accept", &value, &length);
	if (count != 1) {
		snprintf(request->reason, sizeof(request->reason), LOADER_WS_REFUSED "'Sec-WebSocket-Accept' header is missing");
		return EPROTO;
	}

	/* The same text, case and all. */
	differs = 1;
	if (length == strlen(expected))
		differs = memcmp(value, expected, length);
	if (differs != 0) {
		snprintf(request->reason, sizeof(request->reason), LOADER_WS_REFUSED "Incorrect 'Sec-WebSocket-Accept' header value");
		return EPROTO;
	}

	/* Succeeded: the server read the key. */
	return 0;
}

/* Judges the Sec-WebSocket-Protocol line of an answer, and gives the subprotocol chosen. */
static int
loader_ws_judge_protocol(
	struct net_request *request,
	struct wb_buffer *protocol)
{
	const char *headers;
	const char *value;
	size_t length;
	int count;
	int asked;
	int error;

	/* None asked: none may be answered. */
	headers = wb_buffer_string(&request->response.headers);
	count = loader_ws_field(headers, "sec-websocket-protocol", &value, &length);
	if (request->channel->protocols == NULL) {
		if (count == 0)
			return 0;
		snprintf(request->reason, sizeof(request->reason), LOADER_WS_REFUSED "Response must not include 'Sec-WebSocket-Protocol' header if not present in request");
		return EPROTO;
	}

	/* Asked: the server must choose exactly one. */
	if (count != 1) {
		snprintf(request->reason, sizeof(request->reason), LOADER_WS_REFUSED "A single 'Sec-WebSocket-Protocol' header must answer the request");
		return EPROTO;
	}

	/* One of those asked, case and all. */
	asked = loader_ws_asked(request->channel->protocols, value, length);
	if (!asked) {
		snprintf(request->reason, sizeof(request->reason), LOADER_WS_REFUSED "'Sec-WebSocket-Protocol' header value in response does not match any of requested values");
		return EPROTO;
	}

	/* The name chosen. */
	error = wb_buffer_append(protocol, value, length);
	if (error != 0)
		return error;

	/* Succeeded: the subprotocol is chosen. */
	return 0;
}

/* Counts the header lines of a name (in lower case), and gives the value of the first. */
static int
loader_ws_field(
	const char *headers,
	const char *name,
	const char **value,
	size_t *length)
{
	const char *cursor;
	const char *found_value;
	size_t found_length;
	size_t name_length;
	int count;
	int found;

	/* Each line of the name. */
	cursor = headers;
	name_length = strlen(name);
	count = 0;
	*value = NULL;
	*length = 0;
	for (;;) {
		found = loader_lines_next(&cursor, name, name_length, &found_value, &found_length);
		if (!found)
			break;
		if (count == 0) {
			*value = found_value;
			*length = found_length;
		}
		count++;
	}

	/* How many there were. */
	return count;
}

/* Tells whether a value is a name (in lower case), whatever the value's case. */
static int
loader_ws_same(
	const char *value,
	size_t length,
	const char *name)
{
	size_t at;
	int c;

	/* The same length, then each character in lower case. */
	if (length != strlen(name))
		return 0;
	for (at = 0; at < length; at++) {
		c = (unsigned char)value[at];
		if (c >= 'A' && c <= 'Z')
			c += 'a' - 'A';
		if (c != (unsigned char)name[at])
			return 0;
	}

	/* The same. */
	return 1;
}

/* Tells whether a value is one of the subprotocols asked ("a, b"). */
static int
loader_ws_asked(
	const char *asked,
	const char *value,
	size_t length)
{
	const char *name;
	const char *end;
	size_t name_length;
	int differs;

	/* Each name between the commas, without the space around it. */
	name = asked;
	while (*name != '\0') {
		while (*name == ' ')
			name++;
		end = strchr(name, ',');
		if (end == NULL)
			end = name + strlen(name);
		name_length = (size_t)(end - name);
		while (name_length != 0 && name[name_length - 1U] == ' ')
			name_length--;

		/* The same name, case and all. */
		differs = 1;
		if (name_length == length)
			differs = memcmp(name, value, length);
		if (differs == 0)
			return 1;
		name = *end == ',' ? end + 1 : end;
	}

	/* Not asked. */
	return 0;
}

/*
 * Queues one news of a request's WebSocket for its client, whose thread is
 * told when the network thread next hands requests over.  Bytes written
 * (NET_SOCKET_SENT) are added to the last news when it is of them too.  A
 * closing client hears nothing.  Returns 0 or ENOMEM.
 */
static int
loader_ws_tell(
	struct net_request *request,
	int kind,
	const void *bytes,
	size_t length,
	size_t amount)
{
	struct net_loader *loader;
	struct net_loader_client *client;
	struct net_socket_event *event;
	struct loader_socket *channel;
	int error;

	/* The event, with a copy of its bytes. */
	event = calloc(1, sizeof(*event));
	if (event == NULL)
		return ENOMEM;
	event->kind = kind;
	event->amount = amount;
	wb_buffer_init(&event->bytes);
	error = 0;
	if (length != 0)
		error = wb_buffer_append(&event->bytes, bytes, length);
	if (error != 0) {
		net_socket_event_free(event);
		return error;
	}

	/* Last on the request's list, with the request on its client's progressed list. */
	loader = request->loader;
	channel = request->channel;
	wb_mutex_lock(&loader->lock);

	client = request->client;
	if (client->closing) {
		net_socket_event_free(event);
	} else if (kind == NET_SOCKET_SENT && channel->news_last != NULL && channel->news_last->kind == NET_SOCKET_SENT) {
		channel->news_last->amount += amount;
		net_socket_event_free(event);
		loader_progress_queue(request, client);
	} else {
		if (channel->news_last != NULL)
			channel->news_last->next = event;
		else
			channel->news = event;
		channel->news_last = event;
		channel->news_bytes += length;
		loader_progress_queue(request, client);
	}

	wb_mutex_unlock(&loader->lock);

	/* The network thread tells the client when it next hands requests over. */
	loader->progress_news = 1;

	/* Succeeded: the news is queued. */
	return 0;
}
