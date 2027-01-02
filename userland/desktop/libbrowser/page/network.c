/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The page's side of the asynchronous loader: the embedder (the view)
 * makes a loader, gives it to its pages, runs its callbacks when the
 * loader tells it of news (or waits for the news, headless), and fetches
 * documents with it.  These calls keep the embedder off the network module
 * itself.
 */

#include "page/page.h"
#include "net/net.h"
#include "base/os-file.h"
#include "base/stats.h"
#include "storage/instance.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The loader's client of the calling thread when it is not the loader's own (page_set_thread_client): NULL on the thread that made the loader. */
static PORTABLE_THREAD_LOCAL struct net_loader_client *network_thread_client;

static int network_script_nosniff(struct page *page, struct bind_window *window, int kind, struct net_response *response);
static int page_from_secure(const struct page *page, const char *initiator);
static int page_lines_secure(const struct wb_buffer *lines);
static void page_resource_describe(struct bind_resource_timing *resource, char *type, size_t type_size, const char *location, int status, const char *mime, size_t mime_length, size_t body_length, const struct net_timing *timing);

/*
 * Fetches a resource a page needs at once (a parser-blocking script the
 * scan did not find, a synchronous XMLHttpRequest, a frame's script): an
 * http or https one through the page's loader, which does the network on
 * its own thread while this thread waits for the request (the waiting
 * thread never touches a socket), anything else, or any resource of a
 * page without a loader, read as page_fetch reads it.  href is resolved
 * against the document's base URL; bytes receives the body and final_url (which
 * may be NULL) the URL after the redirects, and content_type (which may
 * be NULL) the response's Content-Type, left empty for a local file or a
 * data: URL.  An empty href names the
 * document's own URL (a script's request means that); an element's
 * source is checked by its caller with page_url_blank first.  status
 * (NULL for none) receives the response's HTTP status, or 200 for a
 * local file or a data: URL; it is 0 when the fetch fails.  Returns 0
 * or an errno value.
 */
int
page_fetch_now(
	struct page *page,
	const char *href,
	int kind,
	struct wb_buffer *bytes,
	struct wb_buffer *final_url,
	struct wb_buffer *content_type,
	int *status)
{
	return page_window_fetch_now(page, NULL, href, kind, NULL, bytes, final_url, content_type, status, NULL);
}

/*
 * The same for the document of window (NULL: the page's own), which makes the request.  rules (NULL or empty: none)
 * are what each redirect of an http or https fetch is asked of; a refused one is EPERM, and final_url gets the URL
 * it was going to.  origin_changes (NULL for none) receives the redirects of an http or https response that changed
 * origin, 0 for any other and on failure.
 */
int
page_window_fetch_now(
	struct page *page,
	struct bind_window *window,
	const char *href,
	int kind,
	const char *rules,
	struct wb_buffer *bytes,
	struct wb_buffer *final_url,
	struct wb_buffer *content_type,
	int *status,
	int *origin_changes)
{
	struct net_response response;
	struct net_send send;
	struct wb_buffer location;
	struct wb_buffer referrer;
	int remote;
	int ruled;
	int failed;
	int error;

	/* A page with no base resolves nothing. */
	if (status != NULL)
		*status = 0;
	if (origin_changes != NULL)
		*origin_changes = 0;
	if (page->base == NULL)
		return EINVAL;

	/* The location, and whether the loader takes it. */
	wb_buffer_init(&location);
	error = page_resolve_href(page, href, &location);
	if (error != 0) {
		wb_buffer_release(&location);
		return error;
	}

	/* Whether the loader takes the location, and whether its redirects are asked of rules. */
	remote = net_loader_takes(wb_buffer_string(&location));
	ruled = remote && rules != NULL && rules[0] != '\0';

	/* Local or data resource: read at once. */
	if (!remote) {
		/* As a URL (a path would turn a file: URL of a web page into the web's), read against the document's location for what it may read. */
		wb_buffer_clear(&location);
		error = page_resolve_href_url(page, href, &location);
		if (error == 0) {
			net_http_set_kind(kind);
			error = page_fetch(page_cookies(page), page_window_fetch_base(page, window), wb_buffer_string(&location), bytes, final_url);
			net_http_set_kind(NET_FETCH_DOCUMENT);
			if (error == 0 && status != NULL)
				*status = 200;
		}
		wb_buffer_release(&location);
		return error;
	}

	/* The window's document is the request's referrer, and says whose cookies go. */
	memset(&send, 0, sizeof(send));
	send.keep_kind = 1;
	wb_buffer_init(&referrer);
	error = page_referrer_send(page, window, &referrer, &send);
	if (error != 0) {
		wb_buffer_release(&referrer);
		wb_buffer_release(&location);
		return error;
	}

	/* Through the loader, waited for, or at once from this thread when no loader is present. */
	if (ruled) {
		send.hop_check = bind_csp_hop_refused;
		send.hop_rules = rules;
	}
	error = page_send_response_now(page, wb_buffer_string(&location), kind, &send, &response);
	wb_buffer_release(&referrer);
	wb_buffer_release(&location);
	if (error != 0) {
		/* A redirect the rules refused leaves the URL it was going to. */
		if (error == EPERM && final_url != NULL) {
			wb_buffer_clear(final_url);
			failed = wb_buffer_append(final_url, response.url.data, response.url.length);
			if (failed != 0)
				error = failed;
		}
		net_response_release(&response);
		return error;
	}

	/* The body and the final URL, then the response goes. */
	error = wb_buffer_append(bytes, response.body.data, response.body.length);
	if (error == 0 && final_url != NULL) {
		wb_buffer_clear(final_url);
		error = wb_buffer_append(final_url, response.url.data, response.url.length);
	}
	if (error == 0 && content_type != NULL) {
		wb_buffer_clear(content_type);
		error = wb_buffer_append(content_type, response.content_type.data, response.content_type.length);
	}
	if (error == 0 && status != NULL)
		*status = response.status;
	if (error == 0 && origin_changes != NULL)
		*origin_changes = response.origin_changes;
	if (error == 0)
		error = network_script_nosniff(page, window, kind, &response);

	/* Gives the response back. */
	net_response_release(&response);
	if (error != 0)
		return error;

	/* Succeeded: the bytes are there. */
	return 0;
}

/*
 * Fetches an http or https location (absolute) through a page's loader and
 * waits for it, filling a response as page_fetch_response does (on failure
 * the response is empty but for the reason of a TLS failure).  A page
 * without a loader, or a location the loader does not take, is read by
 * page_fetch_response.  Returns 0 or an errno value.
 */
int
page_fetch_response_now(
	struct page *page,
	const char *location,
	int kind,
	struct net_response *response)
{
	/* A GET without headers or a body of its own. */
	return page_send_response_now(page, location, kind, NULL, response);
}

/*
 * Makes a request of an http or https location (absolute) with the method,
 * headers and body of send (NULL: a plain GET) and waits for it, filling a
 * response as page_fetch_response_now does.  A page without a loader sends
 * it at once from this thread; a location the loader does not take is read
 * only for a plain GET (ENOTSUP otherwise).  When the send's rules refused a
 * redirect (EPERM), the response's URL is the one it was going to.  Returns
 * 0 or an errno value.
 */
int
page_send_response_now(
	struct page *page,
	const char *location,
	int kind,
	const struct net_send *send,
	struct net_response *response)
{
	struct net_request *request;
	struct net_loader_client *client;
	const char *stopped;
	int method_order;
	int leaving;
	int plain;
	int remote;
	int failed;
	int error;

	/* A page that is closing, and any page of the agent of one that leaves it for good, makes no synchronous request: it fails at once. */
	leaving = page->closing;
	if (page->shared != NULL && page->shared->leaving)
		leaving = 1;
	if (leaving) {
		net_response_init(response);
		snprintf(response->reason, sizeof(response->reason), "%s", "the page is closing");
		return ECANCELED;
	}

	/* Without the loader, or a location it does not take: at once. */
	remote = net_loader_takes(location);
	plain = 1;
	if (send != NULL && send->method != NULL) {
		/* Whether the method is the plain GET. */
		method_order = strcmp(send->method, "GET");
		if (method_order != 0)
			plain = 0;
	}

	/* Sends a request of its own at once from this thread (a script's carries its headers and its cookie choice). */
	if (page->loader == NULL && remote && (!plain || send != NULL)) {
		net_http_set_kind(kind);
		error = net_http_fetch_send(page_cookies(page), location, send, response);
		net_http_set_kind(NET_FETCH_DOCUMENT);
		return error;
	}

	/* Reads the location at once, which only a plain GET can be. */
	if (page->loader == NULL || !remote) {
		if (!plain) {
			net_response_init(response);
			return ENOTSUP;
		}
		net_http_set_kind(kind);
		error = page_fetch_response(page_cookies(page), location, location, response);
		net_http_set_kind(NET_FETCH_DOCUMENT);
		return error;
	}

	/* The request of the calling thread's client, waited for. */
	net_response_init(response);
	client = page_client(page);
	error = net_loader_client_start_waited(client, location, kind, send, &request);
	if (error != 0)
		return error;
	error = net_request_wait(request);

	/* Its response (or only the reason of its failure, and the URL the rules stopped), then the request goes. */
	if (error == 0) {
		net_request_take_response(request, response);
	} else {
		snprintf(response->reason, sizeof(response->reason), "%s", net_request_reason(request));
		stopped = net_request_stopped(request);
		if (error == EPERM && stopped != NULL) {
			failed = wb_buffer_append_string(&response->url, stopped);
			if (failed != 0)
				error = failed;
		}
	}
	net_request_release(request);
	if (error != 0)
		return error;

	/* Succeeded: the response is the caller's. */
	return 0;
}

/*
 * Sets the client of the pages' loader the calling thread makes its
 * requests through (NULL: the loader's own, of the thread that made it):
 * a thread that runs the tasks of a page's frames sets its own, so that
 * the callbacks of its requests run on it.
 */
void
page_set_thread_client(
	struct net_loader_client *client)
{
	/* This thread's. */
	network_thread_client = client;
}

/* Reports the client of a page's loader the calling thread makes its requests through (the page has a loader). */
struct net_loader_client *
page_client(
	const struct page *page)
{
	/* The thread's own, or the loader's. */
	if (network_thread_client != NULL)
		return network_thread_client;
	return net_loader_own_client(page->loader);
}

/*
 * Gives a page the loader its http and https images are fetched with
 * (NULL reads them at once, blocking).
 */
void
page_set_loader(
	struct page *page,
	struct net_loader *loader)
{
	/* The loader the page's images use from now on. */
	page->loader = loader;
}

/*
 * Gives a page the function that wakes its thread when another thread is done with work for it (a picture decoded):
 * a page whose thread is not the one its loader's own client tells (a frame of another agent on its own thread)
 * names its own.  The function may be called from any thread, with locks held, and only wakes the thread.
 */
void
page_set_wake(
	struct page *page,
	void (*wake)(void *context),
	void *context)
{
	/* The function and its context. */
	page->wake = wake;
	page->wake_context = context;
}

/*
 * Wakes the page's thread from another thread: by its embedder's function, or else by its loader's own client
 * (net_loader_ring).  The caller keeps the page from going meanwhile.
 */
void
page_wake(
	struct page *page)
{
	/* The embedder's function. */
	if (page->wake != NULL) {
		page->wake(page->wake_context);
		return;
	}

	/* The loader's own client. */
	if (page->loader != NULL)
		net_loader_ring(page->loader);
}

/*
 * Gives a page the instance whose cookies and Web Storage it uses (the
 * view's; it outlives the page).
 */
void
page_set_instance(
	struct page *page,
	struct browser_instance *instance)
{
	/* The instance the page's scripts and fetches use from now on. */
	page->instance = instance;
}

/*
 * Reports the instance a page uses: the one its view gave, or, for a page
 * made without a view, the process's default instance (made now when it
 * is the first; NULL without memory).
 */
struct browser_instance *
page_instance(
	struct page *page)
{
	struct browser_instance *instance;
	int error;

	/* The view's instance. */
	if (page->instance != NULL)
		return page->instance;

	/* Otherwise the process's default one, which the page keeps from now on. */
	error = wb_instance_default(&instance);
	if (error != 0)
		return NULL;

	/* Succeeded: the page's instance. */
	page->instance = instance;
	return instance;
}

/*
 * Reports the cookie jar of a page's instance (NULL when the page has no
 * instance for lack of memory: its fetches then send and keep no cookie).
 */
struct net_cookie_jar *
page_cookies(
	struct page *page)
{
	struct browser_instance *instance;

	/* The page's instance. */
	instance = page_instance(page);
	if (instance == NULL)
		return NULL;

	/* Succeeded: its jar. */
	return instance->cookies;
}

/*
 * Makes a loader (with its network and resolver threads) whose requests
 * use a cookie jar and a persistent cache (NULL for none); notify (which may be NULL) is called
 * with context from the loader's thread when there is news for
 * page_net_process.
 */
int
page_net_create(
	struct net_cookie_jar *jar,
	struct net_cache *cache,
	void (*notify)(void *context),
	void *context,
	struct net_loader **loader)
{
	int error;

	/* The network's loader. */
	error = net_loader_create(notify, context, loader);
	if (error != 0)
		return error;

	/* Its requests' cookies and persistent cache, before the first request. */
	net_loader_set_cookies(*loader, jar);
	net_loader_set_cache(*loader, cache);

	/* Succeeded: the loader takes requests. */
	return 0;
}

/*
 * Ends a loader and its requests (their callbacks are not called).
 */
void
page_net_destroy(
	struct net_loader *loader)
{
	/* The network's loader. */
	net_loader_destroy(loader);
}

/*
 * Tells how many of the loader's requests have not ended yet (cancelled
 * ones aside).
 */
size_t
page_net_pending(
	const struct net_loader *loader)
{
	size_t pending;

	/* The loader's count. */
	pending = net_loader_pending(loader);
	return pending;
}

/*
 * Waits until the loader has news for page_net_process, or for a number
 * of milliseconds at most (-1: until there is news).
 */
void
page_net_wait(
	struct net_loader *loader,
	int timeout)
{
	/* The loader's wait. */
	net_loader_wait(loader, timeout);
}

/*
 * Takes the loader's news: the callbacks of the requests that ended run
 * from here.
 */
void
page_net_process(
	struct net_loader *loader)
{
	/* The loader's callbacks. */
	net_loader_dispatch(loader);
}

/*
 * Tells whether a location is fetched through the loader (an http or
 * https URL) rather than read at once.
 */
int
page_net_is_remote(
	const char *location)
{
	int remote;

	/* http: and https: URLs. */
	remote = net_loader_takes(location);
	return remote;
}

/*
 * Starts fetching a document (or anything) from an http or https
 * location (kind: what it is for, NET_FETCH_*, which decides its Accept
 * header), referrer the URL of the document the request is made from (NULL:
 * none) and policy its referrer policy (a NET_REFERRER_*); done is called
 * with context when it ends.
 */
int
page_net_fetch(
	struct net_loader *loader,
	const char *location,
	int kind,
	const char *referrer,
	int policy,
	const struct net_send *cookies,
	page_request_done done,
	void *context,
	struct net_request **request)
{
	struct net_send send;
	int error;

	/* The loader's request. */
	memset(&send, 0, sizeof(send));
	send.referrer = referrer;
	send.referrer_policy = policy;
	if (cookies != NULL) {
		send.cookie_site = cookies->cookie_site;
		send.cookie_initiator = cookies->cookie_initiator;
		send.cookie_top_level = cookies->cookie_top_level;
		send.mode = cookies->mode;
		send.frame = cookies->frame;
		send.scripted = cookies->scripted;
	}
	error = page_net_fetch_send(loader, location, kind, &send, done, context, request);
	if (error != 0)
		return error;

	/* Succeeded: the request runs. */
	return 0;
}

/*
 * Makes send post a form's submission: the method, the body (none for NULL),
 * its Content-Type (NULL or "": none) as a header line kept in headers, the
 * origin it was started from, no kept response and one attempt only.  send
 * points into headers, body and origin, which last until the request is made.
 * Returns 0 or ENOMEM.
 */
int
page_post_fill(
	struct net_send *send,
	struct wb_buffer *headers,
	const char *content_type,
	const unsigned char *body,
	size_t body_length,
	const char *origin)
{
	static const unsigned char none[1] = { 0 };
	int error;

	send->method = "POST";
	send->body = body != NULL ? body : none;
	send->body_length = body != NULL ? body_length : 0U;
	send->origin = origin;

	/* It goes to the server, never to a kept response, and reaches it at most once: it is not sent again when a connection is lost. */
	send->cache = NET_CACHE_NO_CACHE;
	send->once = 1;

	/* The body's type, as a header line. */
	if (content_type == NULL || content_type[0] == '\0')
		return 0;
	error = wb_buffer_printf(headers, "Content-Type: %s\r\n", content_type);
	if (error != 0)
		return error;
	send->headers = wb_buffer_string(headers);

	/* Succeeded: the request posts. */
	return 0;
}

/*
 * Starts fetching from an http or https location as page_net_fetch does, with
 * the request send describes (its method and body too; NULL: a plain GET).
 */
int
page_net_fetch_send(
	struct net_loader *loader,
	const char *location,
	int kind,
	const struct net_send *send,
	page_request_done done,
	void *context,
	struct net_request **request)
{
	struct net_send plain;
	int error;

	/* A plain GET when nothing more is asked. */
	if (send == NULL) {
		memset(&plain, 0, sizeof(plain));
		send = &plain;
	}
	error = net_loader_send(loader, location, kind, send, done, context, request);
	if (error != 0)
		return error;

	/* Succeeded: the request runs. */
	return 0;
}

/*
 * Starts a request as page_net_fetch_send does, and has progress called (from
 * the loader's dispatch, before done) while its response is still coming.
 */
int
page_net_fetch_send_progress(
	struct net_loader *loader,
	const char *location,
	int kind,
	const struct net_send *send,
	page_request_done done,
	net_request_progress progress,
	void *context,
	struct net_request **request)
{
	int error;

	/* The loader's own client, as page_net_fetch_send asks. */
	error = net_loader_client_send_progress(net_loader_own_client(loader), location, kind, send, done, progress, context, request);
	if (error != 0)
		return error;

	/* Succeeded: the request runs. */
	return 0;
}

/*
 * Cancels a request (its callback is not called).
 */
void
page_net_cancel(
	struct net_request *request)
{
	/* The loader's cancel. */
	net_request_cancel(request);
}

/*
 * Tells why a request failed over TLS ("" when it did not), in its
 * callback.
 */
const char *
page_net_reason(
	const struct net_request *request)
{
	/* The loader's reason. */
	return net_request_reason(request);
}

/*
 * Reads how a request ended, in its callback: its error (0, or an errno
 * value), and for a response its body and final URL (a response of any
 * status is a document to show).
 */
int
page_net_result(
	const struct net_request *request,
	const unsigned char **bytes,
	size_t *length,
	const char **url)
{
	const struct net_response *response;
	int error;

	/* A request that failed has no response. */
	*bytes = NULL;
	*length = 0;
	*url = NULL;
	error = net_request_error(request);
	if (error != 0)
		return error;

	/* Succeeded: the response's body and final URL. */
	response = net_request_response(request);
	*bytes = response->body.data;
	*length = response->body.length;
	*url = wb_buffer_string(&response->url);
	return 0;
}

/*
 * Fills send's referrer with the URL of the document of window (NULL: the
 * page's own window), which text holds for as long as send is used, and its
 * referrer_policy with that document's referrer policy; send's referrer is
 * NULL when there is none (an opaque origin, no document).  A caller whose
 * element names its own policy sets it after.  Returns 0 or an errno value.
 */
int
page_referrer_send(
	struct page *page,
	struct bind_window *window,
	struct wb_buffer *text,
	struct net_send *send)
{
	int error;

	/* No referrer unless the window's document has a URL. */
	send->referrer = NULL;
	wb_buffer_clear(text);
	if (window == NULL)
		window = page->window;
	error = bind_window_referrer_url(window, text);
	if (error == 0 && text->length != 0)
		send->referrer = wb_buffer_string(text);
	send->referrer_policy = bind_window_referrer_policy(window);
	page_window_cookie_send(page, window, send);
	return error;
}

/*
 * Sets what document.referrer of the page's document reads: the Referer a
 * request for url from the document at referrer (NULL: none) carries under
 * policy (a NET_REFERRER_*).  A URL that cannot be parsed leaves it empty.
 * Returns 0 or an errno value.
 */
int
page_set_referrer(
	struct page *page,
	const char *referrer,
	int policy,
	const char *url)
{
	return page_document_set_referrer(page, page->document, referrer, policy, url);
}

/*
 * Sets what document.referrer of a document of the page reads (a frame's
 * too), as page_set_referrer does for the page's own.  Returns 0 or an errno
 * value.
 */
int
page_document_set_referrer(
	struct page *page,
	struct dom_document *document,
	const char *referrer,
	int policy,
	const char *url)
{
	struct net_url target;
	struct wb_buffer text;
	int error;

	/* A document nothing led to has none. */
	if (referrer == NULL)
		return 0;

	/* The policy's value for the document's own URL. */
	memset(&target, 0, sizeof(target));
	wb_buffer_init(&text);
	error = net_url_parse(url, strlen(url), NULL, &target);
	if (error == 0)
		error = net_http_referer(referrer, &target, policy, &text);
	if (error == 0 && text.length != 0) {
		document->referrer = vm_string_from_utf8(page->heap, wb_buffer_string(&text), text.length);
		if (document->referrer == NULL)
			error = ENOMEM;
		else
			dom_node_barrier(&document->node, document->referrer);
	}
	net_url_release(&target);
	wb_buffer_release(&text);
	if (error == EINVAL)
		error = 0;
	return error;
}

/*
 * Writes the page's document.referrer into text (nothing when it is empty);
 * the history keeps it to send the same Referer again.  Returns 0 or an
 * errno value.
 */
int
page_referrer_text(
	struct page *page,
	struct wb_buffer *text)
{
	int error;

	error = 0;
	if (page->document != NULL && page->document->referrer != NULL)
		error = vm_string_to_utf8(page->document->referrer, text);
	return error;
}

/*
 * The site for cookies under a list of embedding origins (lines, nearest
 * first and each ended by LF; the last is the top-level document's) and
 * an own origin (NULL: none): a copy of the top-level origin in out when
 * the own origin and each of the lines are of its site, and "null"
 * otherwise.
 */
const char *
page_cookie_site_of(
	struct wb_buffer *out,
	const char *own,
	const char *lines,
	size_t length)
{
	struct net_url top;
	const char *line;
	const char *end;
	const char *stop;
	const char *last;
	char text[512];
	int same;

	/* The last line is the top-level document's origin. */
	end = lines + length;
	if (length != 0 && end[-1] == '\n')
		end--;
	last = end;
	while (last > lines && last[-1] != '\n')
		last--;
	wb_buffer_clear(out);
	if (last == end || wb_buffer_append(out, last, (size_t)(end - last)) != 0)
		return "null";
	memset(&top, 0, sizeof(top));
	if (net_url_parse(wb_buffer_string(out), out->length, NULL, &top) != 0)
		return "null";

	/* The own origin and every line must be of its site. */
	same = own == NULL || net_site_same(own, &top);
	line = lines;
	while (same && line < end) {
		stop = memchr(line, '\n', (size_t)(end - line));
		if (stop == NULL)
			stop = end;
		if ((size_t)(stop - line) >= sizeof(text)) {
			same = 0;
			break;
		}
		memcpy(text, line, (size_t)(stop - line));
		text[stop - line] = '\0';
		same = net_site_same(text, &top);
		line = stop + 1;
	}
	net_url_release(&top);
	if (!same)
		return "null";
	return wb_buffer_string(out);
}

/*
 * The site for cookies of a page's document: its own URL when it is the
 * top-level document (NULL when it is no web page, which judges nothing),
 * or else that of the documents of other agents that embed it.
 */
static const char *
page_cookie_site(
	struct page *page)
{
	/* A top-level page. */
	if (page->embedder_origins.length == 0) {
		if (page->base == NULL || !net_loader_takes(page->base))
			return NULL;
		return page->base;
	}
	return page_cookie_site_of(&page->cookie_site, page->origin.text, (const char *)page->embedder_origins.data, page->embedder_origins.length);
}

/*
 * Tells whether the document of an origin (initiator; NULL: the page's own) in a page, or one that embeds it, came over
 * https: what it loads is then held to secure addresses.  A document whose origin is opaque is known by its URL.
 */
static int
page_from_secure(
	const struct page *page,
	const char *initiator)
{
	const char *texts[3];
	size_t index;
	int differs;
	int secure;

	/* The document that asks, and the page's own by its origin and by its location. */
	texts[0] = initiator;
	texts[1] = page->origin.text;
	texts[2] = page->base;
	for (index = 0; index < sizeof(texts) / sizeof(texts[0]); index++) {
		if (texts[index] == NULL)
			continue;
		differs = strncmp(texts[index], "https:", 6U);
		if (differs == 0)
			return 1;
	}

	/* Those of other agents that embed the page. */
	secure = page_lines_secure(&page->embedder_origins);
	if (!secure)
		secure = page_lines_secure(&page->embedder_urls);
	return secure;
}

/* Tells whether one of the URLs or origins in a text, a line each, is an https one. */
static int
page_lines_secure(
	const struct wb_buffer *lines)
{
	const char *line;
	const char *end;
	const char *stop;
	size_t length;
	int differs;

	/* Each line by its start. */
	line = (const char *)lines->data;
	end = line + lines->length;
	while (line < end) {
		length = (size_t)(end - line);
		differs = 1;
		if (length >= 6U)
			differs = memcmp(line, "https:", 6U);
		if (differs == 0)
			return 1;
		stop = memchr(line, '\n', length);
		if (stop == NULL)
			break;
		line = stop + 1;
	}

	/* No line is one. */
	return 0;
}

/*
 * Fills what a request of a page's document needs for its SameSite
 * cookies: the page's site for cookies, and initiator (NULL: the page's
 * own origin) as the document that makes it.  A page that is no web page
 * leaves both NULL, judging nothing.  The texts are the page's until the
 * next call.  Whether the document is a secure one goes with them.
 */
void
page_cookie_send(
	struct page *page,
	const char *initiator,
	struct net_send *send)
{
	send->cookie_site = page_cookie_site(page);
	send->cookie_initiator = NULL;
	if (send->cookie_site != NULL)
		send->cookie_initiator = initiator != NULL ? initiator : page->origin.text;
	send->cookie_top_level = 0;
	send->from_secure = page_from_secure(page, initiator);
}

/*
 * As page_cookie_send, for a request the document of window (NULL: the page's own) makes: started by that document,
 * and of the site for cookies that its own origin and those of the documents that embed it give ("null" when the
 * way up cannot be told).
 */
void
page_window_cookie_send(
	struct page *page,
	struct bind_window *window,
	struct net_send *send)
{
	struct wb_buffer origins;

	/* The page's own document. */
	if (window == NULL || window == page->window) {
		page_cookie_send(page, NULL, send);
		return;
	}

	/* A frame's document of the page's agent. */
	page_cookie_send(page, bind_window_origin(window)->text, send);
	if (send->cookie_site == NULL)
		return;
	wb_buffer_init(&origins);
	if (page_window_ancestor_origins(page, window, &origins) == 0)
		send->cookie_site = page_cookie_site_of(&page->cookie_site, NULL, (const char *)origins.data, origins.length);
	else
		send->cookie_site = "null";
	wb_buffer_release(&origins);
}

/* How a script of the page's document (or of window's, a frame's at url) stands to the site of url's cookies (a NET_COOKIE_*). */
int
page_cookie_context(
	struct page *page,
	struct bind_window *window,
	const struct net_url *url)
{
	struct net_send send;

	memset(&send, 0, sizeof(send));
	page_window_cookie_send(page, window, &send);
	send.cookie_initiator = NULL;
	return net_cookie_context(url, &send);
}

/* The origin a navigation the page's document starts comes from, for its SameSite cookies (NULL: no web page, the browser's). */
const char *
page_cookie_initiator(
	struct page *page)
{
	struct net_send send;

	memset(&send, 0, sizeof(send));
	page_cookie_send(page, NULL, &send);
	return send.cookie_initiator;
}

/* Ends the page's watch of the cookies, when it has one: nothing wakes it for a change after this. */
void
page_cookie_unwatch(
	struct page *page)
{
	net_cookie_watch_remove(page->cookie_watch_jar, page->cookie_watch);
	page->cookie_watch = NULL;
	page->cookie_watch_jar = NULL;
	page->cookie_watchers = 0U;
}

/* Tells whether a header line of the response names the page's origin, or any origin, in a Timing-Allow-Origin. */
static int
page_timing_allowed_by(
	const struct page *page,
	const char *headers,
	size_t length)
{
	static const char name[] = "timing-allow-origin";
	const size_t name_length = sizeof(name) - 1U;
	const char *line;
	const char *end;
	const char *item;
	const char *stop;
	const char *finish;
	size_t origin_length;
	size_t index;

	/* Each line: the name (in any case), a colon and a comma-separated list. */
	if (headers == NULL)
		return 0;
	origin_length = strlen(page->origin.text);
	line = headers;
	while (line < headers + length) {
		end = memchr(line, '\n', (size_t)(headers + length - line));
		if (end == NULL)
			end = headers + length;
		if ((size_t)(end - line) > name_length && line[name_length] == ':') {
			for (index = 0; index < name_length; index++) {
				if ((char)(line[index] | 0x20) != name[index])
					break;
			}
			if (index == name_length) {
				item = line + name_length + 1U;
				while (item <= end) {
					stop = memchr(item, ',', (size_t)(end - item));
					if (stop == NULL)
						stop = end;

					/* The item without the white space around it (and a CR). */
					finish = stop;
					while (item < finish && (*item == ' ' || *item == '\t'))
						item++;
					while (finish > item && (finish[-1] == ' ' || finish[-1] == '\t' || finish[-1] == '\r'))
						finish--;
					if (finish - item == 1 && item[0] == '*')
						return 1;
					if (origin_length != 0U && (size_t)(finish - item) == origin_length && memcmp(item, page->origin.text, origin_length) == 0)
						return 1;
					item = stop + 1U;
				}
			}
		}
		line = end + 1U;
	}
	return 0;
}

/*
 * Fills what the window's performance buffer is told of a fetch, but for who
 * asked and what may be seen: the content type's essence goes to type, which
 * the description points at.
 */
static void
page_resource_describe(
	struct bind_resource_timing *resource,
	char *type,
	size_t type_size,
	const char *location,
	int status,
	const char *mime,
	size_t mime_length,
	size_t body_length,
	const struct net_timing *timing)
{
	size_t length;
	size_t index;

	/* What the fetch was. */
	memset(resource, 0, sizeof(*resource));
	resource->name = location;
	resource->status = status;
	resource->body_size = (uint64_t)body_length;
	resource->protocol = timing->protocol;
	resource->begun_us = timing->begun_us;
	resource->resolved_us = timing->resolved_us;
	resource->connected_us = timing->connected_us;
	resource->secured_us = timing->secured_us;
	resource->sent_us = timing->sent_us;
	resource->first_byte_us = timing->first_byte_us;
	resource->finished_us = timing->finished_us;

	/* The content type is the essence only: what is before the first semicolon, trimmed, in lower case. */
	type[0] = '\0';
	if (mime == NULL || mime_length == 0U)
		return;
	length = 0U;
	while (length < mime_length && mime[length] != ';')
		length++;
	while (length > 0U && (mime[length - 1U] == ' ' || mime[length - 1U] == '\t'))
		length--;
	index = 0U;
	while (index < length && (mime[index] == ' ' || mime[index] == '\t'))
		index++;
	length -= index;
	if (length >= type_size)
		length = type_size - 1U;
	memcpy(type, mime + index, length);
	type[length] = '\0';
	for (index = 0; index < length; index++) {
		if (type[index] >= 'A' && type[index] <= 'Z')
			type[index] = (char)(type[index] + ('a' - 'A'));
	}
	resource->content_type = type;
}

/*
 * Records a fetch of the page's own document in its window's resource timeline: initiator is the kind of
 * element or script that asked ("link", "script", "img", "css", "fetch", ...), location the URL asked for,
 * final_url the one the response came from, headers the response's header lines, mime its content type, and
 * timing when the loader's steps happened.  The moments past the start and the end go to the page only when
 * it is the same origin or the response allows it with Timing-Allow-Origin.
 */
void
page_resource_timing(
	struct page *page,
	const char *initiator,
	const char *location,
	const char *final_url,
	int origin_changes,
	int status,
	const char *headers,
	size_t headers_length,
	const char *mime,
	size_t mime_length,
	size_t body_length,
	const struct net_timing *timing,
	int blocking)
{
	struct bind_resource_timing resource;
	char type[128];

	/* A page with no window, or a fetch with no location, has no timeline to record in. */
	if (page == NULL || page->window == NULL || location == NULL || timing == NULL)
		return;

	/* What the fetch was. */
	page_resource_describe(&resource, type, sizeof(type), location, status, mime, mime_length, body_length, timing);
	resource.initiator = initiator;
	resource.render_blocking = blocking;

	/* The page's own origin sees all; another's, and a fetch that went by way of another, only what its response lets it. */
	resource.timing_allowed = 0;
	if (origin_changes == 0)
		resource.timing_allowed = page_url_own_origin(page, location);
	if (resource.timing_allowed && final_url != NULL && final_url[0] != '\0')
		resource.timing_allowed = page_url_own_origin(page, final_url);
	if (!resource.timing_allowed)
		resource.timing_allowed = page_timing_allowed_by(page, headers, headers_length);

	/* Succeeded: the window's buffer takes it (or not, when it is full or gone). */
	(void)bind_performance_resource(page->window, &resource);
}

/*
 * Records the fetch of a window's own document, before its first script
 * runs, for its navigation entry: location is where it came from (a path or
 * a URL), mime its content type, timing when the loader's steps happened,
 * and type how it was reached (NULL: "navigate").  The document's origin
 * sees all of its own fetch.
 */
void
page_navigation_timing(
	struct bind_window *window,
	const char *location,
	int status,
	const char *mime,
	size_t mime_length,
	size_t body_length,
	const struct net_timing *timing,
	const char *type)
{
	struct bind_resource_timing resource;
	struct wb_buffer url;
	const char *name;
	char content_type[128];
	int local;
	int error;

	/* A window or a location that is not there records nothing. */
	if (window == NULL || location == NULL || timing == NULL)
		return;

	/* A file's path is named by its file: URL, as the document's location reads it. */
	wb_buffer_init(&url);
	name = location;
	local = wb_os_path_is_absolute(location);
	if (local) {
		error = net_url_from_file_path(location, &url);
		if (error == 0)
			name = wb_buffer_string(&url);
	}

	/* What the fetch was. */
	page_resource_describe(&resource, content_type, sizeof(content_type), name, status, mime, mime_length, body_length, timing);
	resource.initiator = "navigation";
	resource.timing_allowed = 1;

	/* Without memory the entry reports the document as one no fetch told of. */
	(void)bind_performance_navigation(window, &resource, type);
	wb_buffer_release(&url);
}

/*
 * Records a request of the loader that ended without an error (a failed fetch makes no entry), reading what
 * the response and the loader's times hold.
 */
void
page_resource_timing_request(
	struct page *page,
	const char *initiator,
	const char *location,
	int crossed,
	struct net_request *request,
	int blocking)
{
	const struct net_response *response;
	struct net_timing timing;
	int origin_changes;

	/* Only a response is recorded. */
	if (request == NULL || net_request_error(request) != 0)
		return;
	response = net_request_response(request);
	if (response == NULL)
		return;
	net_request_timing(request, &timing);

	/* A fetch made hop by hop has left its origin before this request (crossed), which the response does not count. */
	origin_changes = response->origin_changes;
	if (crossed)
		origin_changes++;
	page_resource_timing(page, initiator, location, wb_buffer_string(&response->url), origin_changes, response->status,
	    (const char *)response->headers.data, response->headers.length,
	    (const char *)response->content_type.data, response->content_type.length,
	    response->body.length, &timing, blocking);
}

/*
 * Records a fetch that was made at once (the loader was not asked, so there are no steps measured): it began at
 * begun_us (of wb_stats_now_us), ended now, and came over the network.
 */
void
page_resource_timing_sync(
	struct page *page,
	const char *initiator,
	const char *location,
	const char *final_url,
	int origin_changes,
	int status,
	const char *headers,
	size_t headers_length,
	const char *mime,
	size_t mime_length,
	size_t body_length,
	int64_t begun_us,
	int blocking)
{
	struct net_timing timing;

	/* Only the beginning and the end are known. */
	memset(&timing, 0, sizeof(timing));
	timing.begun_us = begun_us;
	timing.finished_us = wb_stats_now_us();
	timing.protocol = 1;
	page_resource_timing(page, initiator, location, final_url, origin_changes, status, headers, headers_length, mime, mime_length, body_length, &timing, blocking);
}

/* Tells whether an HTTP status is acceptable for a script or style sheet response (2xx or 304). */
int
page_status_ok(
	int status)
{
	return (status >= 200 && status <= 299) || status == 304;
}

/*
 * Refuses (EACCES, said on the console) an ok response of a classic script that forbids sniffing its type and is not a
 * JavaScript one; any other response passes.  window is the document's that asks (NULL: the page's own).
 */
static int
network_script_nosniff(
	struct page *page,
	struct bind_window *window,
	int kind,
	struct net_response *response)
{
	int refused;

	/* Only an ok response (or unrequested 304) of a classic script is judged. */
	if (kind != NET_FETCH_SCRIPT || !page_status_ok(response->status))
		return 0;

	/* The console of the asking document says why; blocked MIME types are also refused without nosniff. */
	if (window == NULL)
		window = page->window;
	refused = page_nosniff_judge(window, kind, wb_buffer_string(&response->url), wb_buffer_string(&response->content_type),
	    response->content_type.length, (const char *)response->headers.data, response->headers.length) ||
	    page_script_mime_blocked(wb_buffer_string(&response->content_type), response->content_type.length);
	if (refused)
		return EACCES;

	/* Succeeded: the response may run. */
	return 0;
}
