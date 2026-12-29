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
 * are carried until either side closes it.  The request is not shared with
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

static void loader_ws_base64(const unsigned char *bytes, size_t length, char *out);
static int loader_ws_judge(struct net_request *request, struct wb_buffer *protocol);
static int loader_ws_judge_upgrade(struct net_request *request);
static int loader_ws_judge_accept(struct net_request *request);
static int loader_ws_judge_protocol(struct net_request *request, struct wb_buffer *protocol);
static int loader_ws_field(const char *headers, const char *name, const char **value, size_t *length);
static int loader_ws_same(const char *value, size_t length, const char *name);
static int loader_ws_asked(const char *asked, const char *value, size_t length);
static int loader_ws_tell(struct net_request *request, int kind, const void *bytes, size_t length, size_t amount);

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
	struct net_socket_event *event;

	/* The news are queued under the loader's lock. */
	loader = request->loader;
	wb_mutex_lock(&loader->lock);

	event = request->channel->news;
	if (event != NULL) {
		request->channel->news = event->next;
		if (request->channel->news == NULL)
			request->channel->news_last = NULL;
		event->next = NULL;
	}

	wb_mutex_unlock(&loader->lock);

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

/*
 * Moves an open WebSocket on: what the server sends is read.  Returns EAGAIN
 * while there is nothing to read, LOADER_YIELD after its share of bytes, 0 to
 * go on, or why the connection is over.
 */
int
loader_ws_step(
	struct net_request *request)
{
	unsigned char chunk[LOADER_CHUNK];
	size_t received;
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

	/* Nothing has come yet, or the connection failed. */
	if (error != 0)
		return error;

	/* A connection the server ended without a close frame. */
	if (received == 0)
		return ECONNRESET;

	/* A step that read its share gives way; the rest is read at the next round. */
	request->step_bytes += received;
	if (request->step_bytes >= LOADER_STEP_BYTES)
		return LOADER_YIELD;

	/* Succeeded: more may come. */
	return 0;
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
 * told when the network thread next hands requests over.  A closing client
 * hears nothing.  Returns 0 or ENOMEM.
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
	} else {
		if (channel->news_last != NULL)
			channel->news_last->next = event;
		else
			channel->news = event;
		channel->news_last = event;
		loader_progress_queue(request, client);
	}

	wb_mutex_unlock(&loader->lock);

	/* The network thread tells the client when it next hands requests over. */
	loader->progress_news = 1;

	/* Succeeded: the news is queued. */
	return 0;
}
