/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The page's WebSockets: each one a request of the loader's (net/loader-ws.c)
 * that the binding (bind/websocket.c) holds a handle of.  The page asks the
 * connect-src policy of the window that opens it, fills the origin and the
 * cookies the handshake takes, and passes the news of the connection on to the
 * binding, each with a checkpoint of its own.  A page that goes drops its
 * sockets.
 */

#include "page/page.h"
#include "net/net.h"
#include "base/os-time.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The news of one socket told at a turn, at most: so many of them, or for so long. */
#define PAGE_SOCKET_SHARE	32U
#define PAGE_SOCKET_SHARE_NS	8000000U

/*
 * One WebSocket of a page: its request (NULL once it ended), its URL, the
 * binding's callback, and whether the binding dropped it while its news was
 * being told (gone, with busy: the telling then frees it).  The page's list of
 * sockets keeps it until it is dropped or its connection ended.
 */
struct page_socket {
	struct page *page;
	struct net_request *request;
	char *url;
	bind_socket_told told;
	void *told_context;
	int gone;
	int busy;
};

static void page_socket_news(void *context, struct net_request *request);
static void page_socket_ended(void *context, struct net_request *request);
static void page_socket_tell(struct page_socket *entry, int kind, const unsigned char *bytes, size_t length, int code, int clean);
static void page_socket_drain(struct page_socket *entry, struct net_request *request, int limited);
static void page_socket_failed(struct page_socket *entry, struct net_request *request);
static struct page_socket *page_socket_find(struct page *page, const void *handle);
static void page_socket_unlist(struct page_socket *entry);
static void page_socket_free(struct page_socket *entry);

/*
 * Starts a WebSocket to url for window's document (bind_host.socket_open; the
 * context is the page).  told hears the news of the connection; *handle names
 * the socket until told is given BIND_SOCKET_CLOSED or it is dropped.  Returns
 * 0, EACCES for a URL the window's policy refuses, ENOTSUP without a loader,
 * or why it did not start.
 */
int
page_socket_open(
	void *context,
	struct bind_window *window,
	const char *url,
	const char *protocols,
	bind_socket_told told,
	void *told_context,
	void **handle)
{
	struct page *page;
	struct page_socket *entry;
	struct net_socket_open open;
	struct net_send send;
	struct wb_buffer origin;
	int refused;
	int error;

	/* A page without a loader has no connections. */
	page = context;
	*handle = NULL;
	if (page->loader == NULL)
		return ENOTSUP;
	if (window == NULL)
		window = page->window;

	/* The window's connect-src. */
	refused = page_connect_refused(window, url, NULL);
	if (refused)
		return EACCES;

	/* The origin and the cookies of the window's document. */
	wb_buffer_init(&origin);
	error = page_request_origin(page, window, &origin);
	if (error != 0) {
		wb_buffer_release(&origin);
		return error;
	}
	memset(&send, 0, sizeof(send));
	page_window_cookie_send(page, window, &send);
	memset(&open, 0, sizeof(open));
	open.url = url;
	open.origin = wb_buffer_string(&origin);
	open.protocols = protocols;
	open.cookie_site = send.cookie_site;
	open.cookie_initiator = send.cookie_initiator;

	/* The socket, in the page's list. */
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL) {
		wb_buffer_release(&origin);
		return ENOMEM;
	}
	entry->page = page;
	entry->told = told;
	entry->told_context = told_context;
	entry->url = strdup(url);
	error = ENOMEM;
	if (entry->url != NULL)
		error = wb_vector_push(&page->sockets, &entry);
	if (error != 0) {
		wb_buffer_release(&origin);
		page_socket_free(entry);
		return error;
	}

	/* The connection, under way on the loader. */
	error = net_loader_client_open_socket(page_client(page), &open, page_socket_ended, page_socket_news, entry, &entry->request);
	wb_buffer_release(&origin);
	if (error != 0) {
		page_socket_unlist(entry);
		page_socket_free(entry);
		return error;
	}

	/* Succeeded: the news comes from the loader. */
	*handle = entry;
	return 0;
}

/* Drops a socket the binding holds a handle of (bind_host.socket_drop): its callback is not called any more. */
void
page_socket_drop(
	void *context,
	void *handle)
{
	struct page_socket *entry;

	/* Only one still in the list has anything left to do. */
	entry = page_socket_find(context, handle);
	if (entry == NULL)
		return;

	/* The connection goes. */
	if (entry->request != NULL)
		net_request_cancel(entry->request);
	entry->request = NULL;
	page_socket_unlist(entry);

	/* One whose news is being told is freed when the telling is over. */
	if (entry->busy) {
		entry->gone = 1;
		return;
	}
	page_socket_free(entry);
}

/* Queues a text or binary message of a socket still in the list (bind_host.socket_send). */
int
page_socket_send(
	void *context,
	void *handle,
	int kind,
	const unsigned char *bytes,
	size_t length)
{
	struct page_socket *entry;
	int message;
	int error;

	/* A socket that is over takes nothing. */
	entry = page_socket_find(context, handle);
	if (entry == NULL || entry->request == NULL)
		return ENOENT;
	message = NET_SOCKET_TEXT;
	if (kind == BIND_SOCKET_BINARY)
		message = NET_SOCKET_BINARY;
	error = net_request_socket_send(entry->request, message, bytes, length);
	if (error != 0)
		return error;

	/* Succeeded: the loader writes it. */
	return 0;
}

/* Queues the close frame of a socket still in the list (bind_host.socket_close). */
int
page_socket_close(
	void *context,
	void *handle,
	int code,
	const unsigned char *reason,
	size_t length)
{
	struct page_socket *entry;
	int error;

	/* A socket that is over takes nothing. */
	entry = page_socket_find(context, handle);
	if (entry == NULL || entry->request == NULL)
		return ENOENT;
	error = net_request_socket_close(entry->request, code, reason, length);
	if (error != 0)
		return error;

	/* Succeeded: the loader writes it. */
	return 0;
}

/* Drops every socket of the page. */
void
page_sockets_release(
	struct page *page)
{
	struct page_socket *entry;

	/* The last one, each time. */
	while (page->sockets.count != 0) {
		entry = *(struct page_socket **)wb_vector_at(&page->sockets, page->sockets.count - 1U);
		page_socket_drop(page, entry);
	}

	/* The list itself. */
	wb_vector_release(&page->sockets);
}

/* Tells the binding the news of a connection still going (the request's progress callback). */
static void
page_socket_news(
	void *context,
	struct net_request *request)
{
	struct page_socket *entry;

	/* A share of the news, in order, so that input and drawing have their turns. */
	entry = context;
	entry->busy = 1;
	page_socket_drain(entry, request, 1);
	entry->busy = 0;

	/* One dropped while it was told goes now. */
	if (entry->gone)
		page_socket_free(entry);
}

/*
 * Tells the binding the last news of a connection and that it is over (the
 * request's callback).  A clean close is told as the server's close frame
 * has it; a connection that was never accepted, or that broke the protocol,
 * failed first; any other end is an abnormal close.
 */
static void
page_socket_ended(
	void *context,
	struct net_request *request)
{
	struct page_socket *entry;
	const char *reason;
	size_t length;
	int code;
	int clean;
	int opened;
	int error;

	/* The request is freed after this callback. */
	entry = context;
	entry->request = NULL;

	/* The news that came before the end. */
	entry->busy = 1;
	page_socket_drain(entry, request, 0);

	/* How it ended. */
	net_request_socket_end(request, &code, &reason, &length, &clean);
	opened = net_request_socket_opened(request);
	error = net_request_error(request);
	if (!entry->gone && !clean && (!opened || error == EPROTO || error == EFBIG))
		page_socket_failed(entry, request);
	if (!entry->gone)
		page_socket_tell(entry, BIND_SOCKET_CLOSED, (const unsigned char *)reason, length, code, clean);
	entry->busy = 0;

	/* The handle is over. */
	if (!entry->gone)
		page_socket_unlist(entry);
	page_socket_free(entry);
}

/* Calls the binding with one news of a socket, then runs the checkpoint of the page. */
static void
page_socket_tell(
	struct page_socket *entry,
	int kind,
	const unsigned char *bytes,
	size_t length,
	int code,
	int clean)
{
	struct page *page;
	struct vm_cover cover;

	/* The script runs inside the call, and its jobs at the checkpoint. */
	page = entry->page;
	entry->told(entry->told_context, kind, bytes, length, code, clean);
	cover = vm_cover_task_begin(page->heap);
	(void)bind_checkpoint_covered(cover, page->window);
	vm_cover_task_end(page->heap, cover);
}

/*
 * Tells the binding the news waiting on a socket's request, until it is
 * dropped.  Limited, it tells a share of them and has the rest told at the
 * client's next turn.
 */
static void
page_socket_drain(
	struct page_socket *entry,
	struct net_request *request,
	int limited)
{
	struct net_socket_event *event;
	uint64_t start;
	uint64_t now;
	unsigned told;

	/* Each in the order they came. */
	start = wb_os_monotonic_ns();
	told = 0;
	while (!entry->gone) {
		event = net_request_take_socket(request);
		if (event == NULL)
			break;
		if (event->kind == NET_SOCKET_OPEN)
			page_socket_tell(entry, BIND_SOCKET_OPEN, event->bytes.data, event->bytes.length, 0, 0);
		if (event->kind == NET_SOCKET_TEXT)
			page_socket_tell(entry, BIND_SOCKET_TEXT, event->bytes.data, event->bytes.length, 0, 0);
		if (event->kind == NET_SOCKET_BINARY)
			page_socket_tell(entry, BIND_SOCKET_BINARY, event->bytes.data, event->bytes.length, 0, 0);
		if (event->kind == NET_SOCKET_SENT)
			page_socket_tell(entry, BIND_SOCKET_SENT, NULL, event->amount, 0, 0);
		if (event->kind == NET_SOCKET_CLOSING)
			page_socket_tell(entry, BIND_SOCKET_CLOSING, NULL, 0, 0, 0);
		net_socket_event_free(event);

		/* The share is told: the rest waits for the next turn. */
		told++;
		now = wb_os_monotonic_ns();
		if (limited && !entry->gone && (told >= PAGE_SOCKET_SHARE || now - start >= PAGE_SOCKET_SHARE_NS)) {
			net_request_socket_again(request);
			break;
		}
	}
}

/* Tells the binding why a connection was never accepted. */
static void
page_socket_failed(
	struct page_socket *entry,
	struct net_request *request)
{
	const char *reason;
	char text[NET_TLS_REASON_MAX];
	int error;

	/* The reason the loader kept, or what the error says. */
	reason = net_request_reason(request);
	if (reason[0] == '\0') {
		error = net_request_error(request);
		snprintf(text, sizeof(text), "Error in connection establishment: %s", strerror(error));
		reason = text;
	}
	page_socket_tell(entry, BIND_SOCKET_FAILED, (const unsigned char *)reason, strlen(reason), 0, 0);
}

/* Finds the socket a handle names in the page's list (NULL when it is gone). */
static struct page_socket *
page_socket_find(
	struct page *page,
	const void *handle)
{
	struct page_socket *entry;
	size_t index;

	/* Each entry. */
	for (index = 0; index < page->sockets.count; index++) {
		entry = *(struct page_socket **)wb_vector_at(&page->sockets, index);
		if (entry == handle)
			return entry;
	}

	/* Not found. */
	return NULL;
}

/* Takes a socket out of its page's list. */
static void
page_socket_unlist(
	struct page_socket *entry)
{
	struct page_socket **slot;
	struct page_socket **last;
	struct page *page;
	size_t index;

	/* The last one takes its place. */
	page = entry->page;
	for (index = 0; index < page->sockets.count; index++) {
		slot = wb_vector_at(&page->sockets, index);
		if (*slot != entry)
			continue;
		last = wb_vector_at(&page->sockets, page->sockets.count - 1U);
		*slot = *last;
		page->sockets.count--;
		return;
	}
}

/* Frees a socket. */
static void
page_socket_free(
	struct page_socket *entry)
{
	/* Its URL, then the socket. */
	free(entry->url);
	free(entry);
}
