/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files a page saves itself: a link with the download attribute (of the
 * page's own origin, a blob: or a data: URL), and a response an iframe cannot
 * show.
 *
 * A blob: or data: link's bytes are given to the instance's downloads at once.
 * An http or https one is requested as a navigation is, on the page's client;
 * when its head is a success the downloads take the request and write it as it
 * comes, and until then the page keeps it on a list and cancels it when the
 * page goes.  The name the link asked for is used only when the response comes
 * from the origin of the document that asked.
 */

#include "page/page.h"

#include "bind/internal.h"
#include "net/net.h"
#include "storage/download.h"
#include "storage/instance.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/*
 * A link's request on its way to its response: the page it is kept by (until
 * the downloads take it or it ends), the URL asked, the name the link asked
 * for and the origin of the document that asked.
 */
struct page_download {
	struct page_download *next;
	struct page *page;
	struct net_request *request;
	char *url;
	char *name;
	char origin[BIND_ORIGIN_TEXT_MAX];
};

static int download_blob(struct page *page, struct bind_window *window, const char *url, const char *name);
static int download_data(struct page *page, const char *url, const char *name);
static int download_request(struct page *page, struct bind_window *window, const char *url, const char *name);
static int download_bytes(struct page *page, const char *url, const char *name, const char *type, size_t type_length, struct wb_buffer *body, int failure);
static void download_progress(void *context, struct net_request *request);
static void download_done(void *context, struct net_request *request);
static int download_take(struct page_download *download, struct net_request *request, struct net_progress *progress);
static void download_source(const struct page_download *download, const char *url, const struct wb_buffer *headers, const struct wb_buffer *type, struct wb_download_source *source);
static int download_status_saved(int status);
static void download_refused(struct page *page, int status, const char *url);
static void download_origin_of(const char *url, size_t length, struct wb_buffer *origin);
static void download_forget(struct page_download *download);
static void download_free(struct page_download *download);

/*
 * Saves what a link's URL names (bind_host.download): a blob: or data: URL
 * from its bytes, an http or https one by requesting it.  name is the link's
 * download attribute ("" for none).  Returns 0 when it was taken (a failure
 * is then listed or told on the console), ENOTSUP when the page saves no
 * files.
 */
int
page_download(
	void *context,
	struct bind_window *window,
	const char *url,
	const char *name)
{
	struct page *page;
	int saves;
	int differs;
	int error;

	/* Only a page with a download folder saves. */
	page = context;
	saves = page_downloads(page);
	if (!saves)
		return ENOTSUP;

	/* The bytes a blob: or data: URL names are all here. */
	differs = strncmp(url, "blob:", 5U);
	if (differs == 0) {
		error = download_blob(page, window, url, name);
	} else {
		differs = strncmp(url, "data:", 5U);
		if (differs == 0)
			error = download_data(page, url, name);
		else
			error = download_request(page, window, url, name);
	}

	/* What could not even be listed is told on the console. */
	if (error != 0)
		bind_console(page->window, BIND_CONSOLE_WARN, "The file could not be saved.");

	/* Succeeded: the link's file is the downloads' business. */
	return 0;
}

/*
 * Saves a response that is all here (an iframe's that is not shown), under
 * name (NULL: none asked); its body is taken over.  Returns 0, ENOTSUP when
 * the page saves no files, or ENOMEM.
 */
int
page_download_response(
	struct page *page,
	const char *name,
	struct net_response *response)
{
	struct wb_download_source source;
	struct browser_instance *instance;
	int failure;
	int saves;
	int error;

	/* Only a page with a download folder saves. */
	saves = page_downloads(page);
	if (!saves)
		return ENOTSUP;
	instance = page_instance(page);

	/* What the name is made from. */
	memset(&source, 0, sizeof(source));
	source.headers = (const char *)response->headers.data;
	source.headers_length = response->headers.length;
	source.url = wb_buffer_string(&response->url);
	source.type = wb_buffer_string(&response->content_type);
	source.type_length = response->content_type.length;
	source.asked = name;

	/* A response that did not come whole is not saved. */
	failure = 0;
	if (response->cut)
		failure = ECONNABORTED;

	/* Hands the bytes over. */
	error = wb_downloads_add(instance->downloads, &source, &response->body, failure);
	if (error != 0)
		return error;

	/* Succeeded: the download is listed. */
	return 0;
}

/*
 * Tells whether a page saves files: its instance has a download folder.
 */
int
page_downloads(
	struct page *page)
{
	struct browser_instance *instance;

	/* The page's instance, and its downloads. */
	instance = page_instance(page);
	if (instance == NULL || instance->downloads == NULL)
		return 0;

	/* Succeeded: it has a folder. */
	return 1;
}

/*
 * Cancels the link requests a page still keeps, when the page goes.
 */
void
page_download_release(
	struct page *page)
{
	struct page_download *download;

	/* Each on the list; a cancelled one is not called back. */
	while (page->downloading != NULL) {
		download = page->downloading;
		page->downloading = download->next;
		net_request_cancel(download->request);
		download_free(download);
	}
}

/*
 * The length of the file a response's header lines announce, or 0 when they
 * announce none that is the written file's: a compressed or chunked body, or
 * lengths that disagree.
 */
uint64_t
page_download_total(
	const char *headers,
	size_t length)
{
	const char *line;
	const char *end;
	const char *newline;
	const char *colon;
	const char *value;
	const char *stop;
	size_t name_length;
	uint64_t total;
	uint64_t given;
	int known;
	int differs;

	/* Each line, "Name: value". */
	total = 0;
	known = 0;
	line = headers;
	end = headers + length;
	while (line < end) {
		newline = memchr(line, '\n', (size_t)(end - line));
		if (newline == NULL)
			newline = end;
		stop = newline;
		colon = memchr(line, ':', (size_t)(stop - line));
		name_length = 0;
		value = stop;
		if (colon != NULL) {
			name_length = (size_t)(colon - line);
			value = colon + 1;
		}
		while (value < stop && (*value == ' ' || *value == '\t'))
			value++;
		while (stop > value && (stop[-1] == ' ' || stop[-1] == '\t' || stop[-1] == '\r'))
			stop--;

		/* A body sent in chunks is not announced, nor is a compressed one's file. */
		if (name_length == 17U) {
			differs = strncasecmp(line, "transfer-encoding", name_length);
			if (differs == 0)
				return 0;
		}
		if (name_length == 16U) {
			differs = strncasecmp(line, "content-encoding", name_length);
			if (differs == 0) {
				differs = (size_t)(stop - value) != 8U || strncasecmp(value, "identity", 8U) != 0;
				if (differs)
					return 0;
			}
		}

		/* The length: digits only, and every one the same. */
		differs = 1;
		if (name_length == 14U)
			differs = strncasecmp(line, "content-length", name_length);
		if (differs == 0) {
			if (value == stop)
				return 0;
			for (given = 0; value < stop; value++) {
				if (*value < '0' || *value > '9' || given > (UINT64_MAX - 9U) / 10U)
					return 0;
				given = given * 10U + (uint64_t)(*value - '0');
			}
			if (known && given != total)
				return 0;
			total = given;
			known = 1;
		}
		line = newline + 1;
	}

	/* Succeeded: the announced length, or 0. */
	return total;
}

/* Saves a blob: URL's bytes, as the window that named it reads them. */
static int
download_blob(
	struct page *page,
	struct bind_window *window,
	const char *url,
	const char *name)
{
	struct wb_buffer bytes;
	struct wb_buffer final;
	struct wb_buffer type;
	int status;
	int error;

	/* The Blob's bytes and type. */
	wb_buffer_init(&bytes);
	wb_buffer_init(&final);
	wb_buffer_init(&type);
	status = 0;
	error = page_script_fetch_blob(page, window, url, &bytes, &final, &type, &status);
	if (error == 0)
		error = download_bytes(page, url, name, wb_buffer_string(&type), type.length, &bytes, 0);
	wb_buffer_release(&type);
	wb_buffer_release(&final);
	wb_buffer_release(&bytes);

	/* Reports a URL that names no Blob, or a download that could not be listed. */
	if (error != 0)
		return error;

	/* Succeeded: the downloads have the bytes. */
	return 0;
}

/* Saves a data: URL's bytes. */
static int
download_data(
	struct page *page,
	const char *url,
	const char *name)
{
	struct net_url parsed;
	struct net_data data;
	int error;

	/* The URL, then what it holds. */
	memset(&parsed, 0, sizeof(parsed));
	memset(&data, 0, sizeof(data));
	error = net_url_parse(url, strlen(url), NULL, &parsed);
	if (error == 0)
		error = net_data_parse(&parsed, &data);
	if (error == 0)
		error = download_bytes(page, url, name, wb_buffer_string(&data.mime), data.mime.length, &data.body, 0);
	net_data_release(&data);
	net_url_release(&parsed);

	/* Reports a URL that cannot be read, or a download that could not be listed. */
	if (error != 0)
		return error;

	/* Succeeded: the downloads have the bytes. */
	return 0;
}

/* Requests an http or https link's URL as a navigation does, and keeps it until its head tells what it is. */
static int
download_request(
	struct page *page,
	struct bind_window *window,
	const char *url,
	const char *name)
{
	struct page_download *download;
	const struct bind_origin *origin;
	struct wb_buffer referrer;
	struct net_send send;
	int takes;
	int error;

	/* Only the loader fetches, and only what it takes. */
	takes = net_loader_takes(url);
	if (page->loader == NULL || !takes)
		return ENOTSUP;

	/* The record, with the name and the asking document's origin. */
	download = calloc(1, sizeof(*download));
	if (download == NULL)
		return ENOMEM;
	download->page = page;
	download->url = strdup(url);
	download->name = strdup(name);
	if (download->url == NULL || download->name == NULL) {
		download_free(download);
		return ENOMEM;
	}
	origin = bind_window_origin(window);
	memcpy(download->origin, origin->text, sizeof(download->origin));

	/* The request, with the window's Referer. */
	memset(&send, 0, sizeof(send));
	wb_buffer_init(&referrer);
	error = page_referrer_send(page, window, &referrer, &send);
	if (error == 0)
		error = net_loader_client_send_progress(page_client(page), url, NET_FETCH_DOCUMENT, &send, download_done, download_progress, download,
		    &download->request);
	wb_buffer_release(&referrer);
	if (error != 0) {
		download_free(download);
		return error;
	}

	/* Kept until it is taken or ends. */
	download->next = page->downloading;
	page->downloading = download;

	/* Succeeded: the request is on its way. */
	return 0;
}

/* Gives bytes that are all here to the instance's downloads, which take them over. */
static int
download_bytes(
	struct page *page,
	const char *url,
	const char *name,
	const char *type,
	size_t type_length,
	struct wb_buffer *body,
	int failure)
{
	struct wb_download_source source;
	struct browser_instance *instance;
	int error;

	/* What the name is made from. */
	memset(&source, 0, sizeof(source));
	source.url = url;
	source.type = type;
	source.type_length = type_length;
	source.asked = name;

	/* Hands the bytes over. */
	instance = page_instance(page);
	error = wb_downloads_add(instance->downloads, &source, body, failure);
	if (error != 0)
		return error;

	/* Succeeded: the download is listed. */
	return 0;
}

/* A link request's head came: a success is the downloads' from here, anything else is not saved. */
static void
download_progress(
	void *context,
	struct net_request *request)
{
	struct page_download *download;
	struct net_progress progress;
	int saved;
	int error;

	/* What came; only the head decides, the body's bytes come whole at the end if the request is not taken. */
	download = context;
	net_progress_init(&progress);
	net_request_take_progress(request, &progress);
	if (!progress.head) {
		net_progress_release(&progress);
		return;
	}

	/* A response that is no success brings no file. */
	saved = download_status_saved(progress.status);
	if (!saved) {
		download_refused(download->page, progress.status, wb_buffer_string(&progress.url));
		net_progress_release(&progress);
		download_forget(download);
		net_request_cancel(request);
		download_free(download);
		return;
	}

	/* The downloads take it; when they cannot, it is saved at its end. */
	error = download_take(download, request, &progress);
	net_progress_release(&progress);
	if (error != 0)
		return;
	download_forget(download);
	download_free(download);
}

/* A link request ended before the downloads took it: its response is saved, or a failure listed. */
static void
download_done(
	void *context,
	struct net_request *request)
{
	const struct net_response *response;
	struct page_download *download;
	struct wb_download_source source;
	struct browser_instance *instance;
	struct wb_buffer body;
	const char *url;
	int saved;
	int error;

	/* The request is over. */
	download = context;
	download_forget(download);
	error = net_request_error(request);
	response = net_request_response(request);
	url = wb_buffer_string(&response->url);
	if (url[0] == '\0')
		url = download->url;

	/* A response that is no success brings no file. */
	saved = download_status_saved(response->status);
	if (error == 0 && !saved) {
		download_refused(download->page, response->status, url);
		download_free(download);
		return;
	}

	/* A failed or short response is listed as a failed download. */
	if (error == 0 && response->cut)
		error = ECONNABORTED;
	download_source(download, url, &response->headers, &response->content_type, &source);
	wb_buffer_init(&body);
	net_request_take_body(request, &body);
	instance = page_instance(download->page);
	error = wb_downloads_add(instance->downloads, &source, &body, error);
	wb_buffer_release(&body);
	if (error != 0)
		bind_console(download->page->window, BIND_CONSOLE_WARN, "The file could not be saved.");
	download_free(download);
}

/* Has the downloads take a link request whose head is a success, with the bytes that came with it. */
static int
download_take(
	struct page_download *download,
	struct net_request *request,
	struct net_progress *progress)
{
	struct wb_download_source source;
	struct browser_instance *instance;
	struct wb_buffer type;
	uint64_t total;
	int no_store;
	int error;

	/* What the name is made from. */
	wb_buffer_init(&type);
	error = net_http_header_facts((const char *)progress->headers.data, progress->headers.length, &type, &no_store);
	if (error != 0) {
		wb_buffer_release(&type);
		return error;
	}
	download_source(download, wb_buffer_string(&progress->url), &progress->headers, &type, &source);
	total = page_download_total((const char *)progress->headers.data, progress->headers.length);

	/* The request and what came of it are the downloads'. */
	instance = page_instance(download->page);
	error = wb_downloads_take(instance->downloads, &source, request, &progress->bytes, total);
	wb_buffer_release(&type);
	if (error != 0)
		return error;

	/* Succeeded: the downloads write it. */
	return 0;
}

/* What the name of a link's response is made from; the name the link asked for only from the asking document's origin. */
static void
download_source(
	const struct page_download *download,
	const char *url,
	const struct wb_buffer *headers,
	const struct wb_buffer *type,
	struct wb_download_source *source)
{
	struct wb_buffer origin;
	int differs;

	/* The response's lines, URL and type. */
	memset(source, 0, sizeof(*source));
	source->headers = (const char *)headers->data;
	source->headers_length = headers->length;
	source->url = url;
	source->type = (const char *)type->data;
	source->type_length = type->length;

	/* A redirect to another origin does not take the link's name. */
	wb_buffer_init(&origin);
	download_origin_of(url, strlen(url), &origin);
	differs = strcmp(wb_buffer_string(&origin), download->origin);
	wb_buffer_release(&origin);
	if (differs == 0)
		source->asked = download->name;
}

/* Tells whether a status brings a file to save: a success with a body. */
static int
download_status_saved(
	int status)
{
	/* Successes, but not those that say there is no content. */
	return status >= 200 && status <= 299 && status != 204 && status != 205;
}

/* Tells the console that a link's URL brought no file, by its status and origin only. */
static void
download_refused(
	struct page *page,
	int status,
	const char *url)
{
	struct wb_buffer origin;
	struct wb_buffer line;
	int error;

	/* The line; one lost for want of memory changes nothing. */
	wb_buffer_init(&origin);
	wb_buffer_init(&line);
	download_origin_of(url, strlen(url), &origin);
	error = wb_buffer_printf(&line, "The file could not be saved: the server answered with status %d: %s", status, wb_buffer_string(&origin));
	if (error == 0)
		bind_console(page->window, BIND_CONSOLE_WARN, wb_buffer_string(&line));
	wb_buffer_release(&line);
	wb_buffer_release(&origin);
}

/* Appends a URL's origin; nothing for one that cannot be read. */
static void
download_origin_of(
	const char *url,
	size_t length,
	struct wb_buffer *origin)
{
	struct net_url parsed;
	int error;

	/* The URL read, then its origin. */
	memset(&parsed, 0, sizeof(parsed));
	error = net_url_parse(url, length, NULL, &parsed);
	if (error == 0)
		error = net_url_component(&parsed, NET_URL_ORIGIN, origin);
	if (error != 0)
		wb_buffer_clear(origin);
	net_url_release(&parsed);
}

/* Takes a link request off its page's list. */
static void
download_forget(
	struct page_download *download)
{
	struct page_download **link;

	/* The link that holds it, if it is still listed. */
	link = &download->page->downloading;
	while (*link != NULL && *link != download)
		link = &(*link)->next;
	if (*link != NULL)
		*link = download->next;
}

/* Frees a link request's record. */
static void
download_free(
	struct page_download *download)
{
	/* Its words, then the record. */
	free(download->url);
	free(download->name);
	free(download);
}
