/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Links: the <a href> under a point of the laid out page, and a link's
 * target resolved against the file the page came from.
 *
 * A target is resolved as a URL against the page's location (the
 * absolute path of its file, or its URL) with the WHATWG URL parser
 * (net/url.c): a file: target becomes a path again; data: and http:
 * targets stay URLs, and page_fetch reads what any of them names.
 */

#include "page/page.h"
#include "bind/internal.h"
#include "base/os-file.h"
#include "net/net.h"
#include "storage/instance.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The deepest element nesting searched for a link (the parser caps nesting too). */
#define LINK_DEPTH 512

/* A local file's extension, lowercase, and the type it declares. */
struct link_media_type {
	const char *extension;
	const char *type;
};

/* The extensions of the pictures, sounds and videos the page shows in a document of their own (page_file_mime). */
static const struct link_media_type link_media_types[] = {
	{ "png", "image/png" },
	{ "jpg", "image/jpeg" },
	{ "jpeg", "image/jpeg" },
	{ "gif", "image/gif" },
	{ "webp", "image/webp" },
	{ "avif", "image/avif" },
	{ "bmp", "image/bmp" },
	{ "ico", "image/x-icon" },
	{ "mp4", "video/mp4" },
	{ "m4v", "video/mp4" },
	{ "webm", "video/webm" },
	{ "mov", "video/quicktime" },
	{ "mp3", "audio/mpeg" },
	{ "m4a", "audio/mp4" },
	{ "aac", "audio/aac" },
	{ "ogg", "audio/ogg" },
	{ "oga", "audio/ogg" },
	{ "opus", "audio/ogg" },
	{ "flac", "audio/flac" },
	{ "wav", "audio/wav" },
};

static int link_resolve(const char *base, const char *href, struct net_url *target);
static int link_named(const char *scheme, const char *name);
static int link_base_local(const char *base);
static int link_drive_path(const char *href);
static int link_icon_location(struct page *page, struct wb_buffer *out);
static int link_icon_refused(const struct page *page, const char *location);
static void link_icon_arrived(void *context, struct net_request *request);

/*
 * Finds the link around a node of the page and writes its href as UTF-8;
 * *found says whether there was one.  The link is the nearest <a> or <area>
 * among the node's inclusive ancestors, not only of the text under it.
 */
int
page_link_of(
	struct page *page,
	const struct dom_node *node,
	struct wb_buffer *href,
	int *found)
{
	const struct dom_attribute *attribute;
	struct wb_buffer absolute;
	struct vm_string *name;
	int is_link;
	int depth;
	int error;

	/* Nothing is found until an <a href> is. */
	*found = 0;
	if (node == NULL)
		return 0;

	/* The attribute's name, as the atom the elements keep. */
	name = vm_atom_from_ascii(page->heap, "href");
	if (name == NULL)
		return ENOMEM;

	/* The nearest <a> or <area> with an href among its inclusive ancestors. */
	for (depth = 0; node != NULL && depth < LINK_DEPTH; depth++) {
		/* An HTML <a> or <area> element with an href is the link. */
		is_link = dom_element_is(node, DOM_NS_HTML, DOM_TAG_A) || dom_element_is(node, DOM_NS_HTML, DOM_TAG_AREA);
		if (is_link) {
			attribute = dom_element_find_attribute((const struct dom_element *)node, DOM_NS_NONE, name);
			if (attribute != NULL)
				break;
		}

		/* So is an SVG <a> with an href, or else an xlink:href. */
		if (node->type == DOM_ELEMENT && ((const struct dom_element *)node)->ns == DOM_NS_SVG &&
		    vm_string_equal_ascii(((const struct dom_element *)node)->local_name, "a")) {
			attribute = dom_element_find_attribute((const struct dom_element *)node, DOM_NS_NONE, name);
			if (attribute == NULL)
				attribute = dom_element_find_attribute((const struct dom_element *)node, DOM_NS_XLINK, name);
			if (attribute != NULL)
				break;
		}

		/* Otherwise its parent in an event's path. */
		node = dom_event_parent(node, node, 1);
	}

	/* No link around the text. */
	if (node == NULL || depth == LINK_DEPTH)
		return 0;

	/* The href's value. */
	error = vm_string_to_utf8(attribute->value, href);
	if (error != 0)
		return error;

	/* Made absolute against the document's base URL, when the page's own document holds the link. */
	if (node->document == page->document) {
		wb_buffer_init(&absolute);
		error = page_resolve_href_url(page, wb_buffer_string(href), &absolute);
		if (error == 0) {
			wb_buffer_clear(href);
			error = wb_buffer_append(href, wb_buffer_string(&absolute), absolute.length);
		} else if (error == EINVAL) {
			error = 0;
		}
		wb_buffer_release(&absolute);
		if (error != 0)
			return error;
	}

	/* Publishes the copied href as a genuine hit-tested link. */
	*found = 1;

	/* Succeeded: the caller receives the actual ancestor link's href. */
	return 0;
}

/*
 * Resolves a link's target (a URL, usually relative) against the absolute
 * path of the page's file and writes the absolute path of the file it
 * names.
 *
 * Returns EINVAL for a target that is not a URL, and EPROTONOSUPPORT for a
 * URL of another scheme than file.
 */
int
page_resolve_file(
	const char *base,
	const char *href,
	struct wb_buffer *out)
{
	struct net_url target;
	int error;

	/* The target against the page's file. */
	error = link_resolve(base, href, &target);
	if (error != 0)
		return error;

	/* The file a file: URL names. */
	error = net_url_file_path(&target, out);
	if (error != 0) {
		net_url_release(&target);
		return error;
	}

	/* The copied file path no longer borrows the resolved URL. */
	net_url_release(&target);

	/* Succeeded: the target's path is written. */
	return 0;
}

/*
 * Resolves a link's target against a page's location (the absolute path
 * of its file, or its URL) and writes the target's location: the path of
 * a file: URL, or the URL itself for other schemes.
 */
int
page_resolve_location(
	const char *base,
	const char *href,
	struct wb_buffer *out)
{
	struct net_url target;
	int error;

	/* The target against the page's location. */
	error = link_resolve(base, href, &target);
	if (error != 0)
		return error;

	/* A local file's path, or the URL. */
	error = net_url_file_path(&target, out);
	if (error == EPROTONOSUPPORT || error == ENOENT) {
		/* Non-file schemes preserve their complete URL instead of a filesystem path. */
		wb_buffer_clear(out);
		error = net_url_serialize(&target, 0, out);
		if (error != 0) {
			net_url_release(&target);
			return error;
		}
	} else if (error != 0) {
		/* Other file-path failures retain their actual error. */
		net_url_release(&target);
		return error;
	}

	/* The target is written. */
	net_url_release(&target);

	/* Succeeded: the location is written. */
	return 0;
}

/*
 * Tells whether a page at a location may open a target as a document: a page that is not a local file opens
 * no local file (a file: URL, or the path page_resolve_location writes for one).
 */
int
page_may_open(
	const char *base,
	const char *href)
{
	struct net_url target;
	int file;

	/* No page, or a local one, opens anything. */
	if (base == NULL || href == NULL || link_base_local(base))
		return 1;

	/* The path page_resolve_location writes for a file. */
	if (wb_os_path_is_absolute(href))
		return 0;

	/* A target that does not resolve fails where it is followed. */
	if (link_resolve(base, href, &target) != 0)
		return 1;
	file = link_named(target.scheme, "file");
	net_url_release(&target);

	/* Succeeded: only a file: target is refused. */
	return !file;
}

/*
 * Tells whether a page's target resolves to a data: URL, which a page may not open as the top-level document (the
 * program does, as a location the user typed); a target that does not resolve is not one.
 */
int
page_data_target(
	const char *base,
	const char *href)
{
	struct net_url target;
	int data;

	/* The target, against the page's location when there is one. */
	if (href == NULL)
		return 0;
	if (base != NULL) {
		if (link_resolve(base, href, &target) != 0)
			return 0;
	} else if (net_url_parse(href, strlen(href), NULL, &target) != 0)
		return 0;
	data = link_named(target.scheme, "data");
	net_url_release(&target);

	/* Succeeded: whether the target is a data: URL. */
	return data;
}

/* Tells whether a URL attribute's value names nothing: it is empty, or only HTML spaces (TAB, LF, FF, CR, SPACE). */
int
page_url_blank(
	const char *text)
{
	return text[strspn(text, " \t\n\f\r")] == '\0';
}

/*
 * Resolves the location of a document to load as page_resolve_location does, except that a file: URL with a
 * query or a fragment stays a URL: a path carries neither, and the document keeps both in its URL (and scrolls
 * to the fragment).
 */
int
page_resolve_document(
	const char *base,
	const char *href,
	struct wb_buffer *out)
{
	struct net_url target;
	int keep;
	int error;

	/* The target against the base. */
	error = link_resolve(base, href, &target);
	if (error != 0)
		return error;

	/* A file: URL with a query or a fragment is written whole. */
	keep = link_named(target.scheme, "file") && (target.query != NULL || target.fragment != NULL);
	if (keep)
		error = net_url_serialize(&target, 0, out);
	net_url_release(&target);
	if (keep)
		return error;

	/* Succeeded: any other target is written as a link's location. */
	return page_resolve_location(base, href, out);
}

/*
 * Tells whether a url() that names an element (a paint server, a clip path) names it in the document the reference is
 * in, from its text before the fragment: none, or one that resolves against the document's URL to that URL but for the
 * fragment.  Another names an element of a document that is not loaded, so nothing.
 */
int
page_reference_local(
	struct dom_document *document,
	const char *text,
	size_t length)
{
	struct wb_buffer own;
	struct wb_buffer named;
	struct net_url self;
	struct net_url target;
	int same;

	/* Spaces around the text are not part of it. */
	while (length != 0 && (unsigned char)text[0] <= 0x20U) {
		text++;
		length--;
	}
	while (length != 0 && (unsigned char)text[length - 1U] <= 0x20U)
		length--;
	if (length == 0)
		return 1;

	/* The document's URL and the text resolved against it, each without its fragment. */
	same = 0;
	wb_buffer_init(&own);
	wb_buffer_init(&named);
	if (bind_document_url(document, 0, &own) == 0 && net_url_parse(wb_buffer_string(&own), own.length, NULL, &self) == 0) {
		if (net_url_parse(text, length, &self, &target) == 0) {
			wb_buffer_clear(&own);
			if (net_url_serialize(&self, 1, &own) == 0 && net_url_serialize(&target, 1, &named) == 0)
				same = own.length == named.length && memcmp(own.data, named.data, own.length) == 0;
			net_url_release(&target);
		}
		net_url_release(&self);
	}
	wb_buffer_release(&own);
	wb_buffer_release(&named);
	return same;
}

/*
 * Names the location by which page_fetch judges what the document of a window of the page reads: the page's own for the
 * page's document (window NULL, or the page's) and for a frame's that is of the local files' origin too, and about:blank
 * for any other frame's (a web page's, or a sandboxed one's), which reads no local file even in a local page.
 */
const char *
page_window_fetch_base(
	const struct page *page,
	const struct bind_window *window)
{
	const struct bind_origin *origin;

	/* The page's own document. */
	if (window == NULL || window == page->window)
		return page->base;

	/* A frame's that is not of the local files' origin. */
	origin = bind_window_origin(window);
	if (origin->kind != BIND_ORIGIN_FILE)
		return "about:blank";

	/* Succeeded: a frame's that reads what the page does. */
	return page->base;
}

/*
 * Reads what a URL (resolved against a page's location) names, as a
 * script, a stylesheet or an image would: a data: URL's body, a file:
 * URL's file, or an http: URL's response body.  The final URL (after
 * redirects) goes to final_url when it is not NULL; an http: URL's cookies
 * go to and come from jar (NULL for none).  Returns
 * EPROTONOSUPPORT for a URL of another scheme, and EACCES for a file: URL
 * or a location that is a local path from a page that is not itself a local
 * file (a web, data: or about: page reads no local file, as in other
 * browsers).
 */
int
page_fetch(
	struct net_cookie_jar *jar,
	const char *base,
	const char *href,
	struct wb_buffer *bytes,
	struct wb_buffer *final_url)
{
	struct wb_buffer path;
	struct wb_buffer text;
	struct net_url target;
	struct net_data data;
	struct net_response response;
	int is_data;
	int is_http;
	int error;

	/* The target against the page's location. */
	error = link_resolve(base, href, &target);
	if (error != 0)
		return error;

	/* Only a local page reads a local file: a file: URL, or the path page_resolve_location writes for one. */
	if ((link_named(target.scheme, "file") || wb_os_path_is_absolute(href)) && !link_base_local(base)) {
		net_url_release(&target);
		return EACCES;
	}

	/* Publishes the initially resolved URL when the caller requested it. */
	if (final_url != NULL) {
		error = net_url_serialize(&target, 0, final_url);
		if (error != 0) {
			net_url_release(&target);
			return error;
		}
	}

	/* A data: URL carries its bytes. */
	is_data = link_named(target.scheme, "data");

	/* Tests HTTPS only when the actual scheme was not already HTTP. */
	is_http = link_named(target.scheme, "http");
	if (!is_http)
		is_http = link_named(target.scheme, "https");

	/* Decoded data fields are independently owned after successful parsing. */
	if (is_data) {
		error = net_data_parse(&target, &data);
		if (error != 0) {
			net_url_release(&target);
			return error;
		}

		/* Copies the genuine decoded body and releases both data fields on failure. */
		error = wb_buffer_append(bytes, data.body.data, data.body.length);
		if (error != 0) {
			net_data_release(&data);
			net_url_release(&target);
			return error;
		}

		/* The caller's copied bytes no longer borrow decoded fields or URL storage. */
		net_data_release(&data);
		net_url_release(&target);

		/* Succeeded: the caller owns the decoded data resource bytes. */
		return 0;
	}

	/* An http: URL is fetched; its final URL replaces the one asked for. */
	if (is_http) {
		wb_buffer_init(&text);
		error = net_url_serialize(&target, 0, &text);
		if (error != 0) {
			net_url_release(&target);
			wb_buffer_release(&text);
			return error;
		}

		/* Fetches the serialized target after its C URL storage is no longer needed. */
		net_url_release(&target);
		error = net_http_fetch(jar, wb_buffer_string(&text), &response);
		if (error != 0) {
			wb_buffer_release(&text);
			return error;
		}

		/* Copies the owned HTTP body after releasing its completed request text. */
		wb_buffer_release(&text);
		error = wb_buffer_append(bytes, response.body.data, response.body.length);
		if (error != 0) {
			net_response_release(&response);
			return error;
		}

		/* Replaces the original location with the actual redirect result when requested. */
		if (final_url != NULL) {
			wb_buffer_clear(final_url);
			error = wb_buffer_append(final_url, response.url.data, response.url.length);
			if (error != 0) {
				net_response_release(&response);
				return error;
			}
		}

		/* The response is copied. */
		net_response_release(&response);

		/* Succeeded: bytes and optional final URL reflect the actual HTTP response. */
		return 0;
	}

	/* A file: URL names a file. */
	wb_buffer_init(&path);
	error = net_url_file_path(&target, &path);
	if (error != 0) {
		net_url_release(&target);
		wb_buffer_release(&path);
		return error;
	}

	/* Reads the resolved file after its URL representation is no longer needed. */
	net_url_release(&target);
	error = wb_file_read(wb_buffer_string(&path), bytes);
	if (error != 0) {
		wb_buffer_release(&path);
		return error;
	}

	/* Releases the native path after the file operation no longer borrows it. */
	wb_buffer_release(&path);

	/* Succeeded: the bytes are read. */
	return 0;
}

/*
 * Fetches an owned response with its actual resolved URL, status, declared MIME and body.
 *
 * Fresh output storage is initialized here and remains empty on every failure.
 * Existing byte-only callers retain their separate page_fetch contract.
 */
int
page_fetch_response(
	struct net_cookie_jar *jar,
	const char *base,
	const char *href,
	struct net_response *response)
{
	struct net_url target;
	struct net_data data;
	struct wb_buffer location;
	struct wb_buffer path;
	const char *mime;
	char reason[NET_TLS_REASON_MAX];
	int is_data;
	int is_http;
	int is_file;
	int status;

	/* Fresh output has a single cleanup owner even when embedding arguments are invalid. */
	if (response == NULL)
		return EINVAL;

	/* Gives the caller a fresh empty response before validating its input locations. */
	net_response_init(response);

	/* Absent input cannot authorize URL parsing or resource acquisition. */
	if (base == NULL || href == NULL)
		return EINVAL;

	/* Resolves the target before any local or network resource work begins. */
	status = link_resolve(base, href, &target);
	if (status != 0)
		return status;

	/* Both scratch buffers share the single forward cleanup boundary below. */
	wb_buffer_init(&location);
	wb_buffer_init(&path);

	/* Classifies the actual resolved scheme without inspecting any document body. */
	is_data = link_named(target.scheme, "data");
	is_http = net_http_is_web(target.scheme);
	is_file = link_named(target.scheme, "file");

	/* HTTP metadata and final redirect URL come from the existing real network implementation. */
	if (is_http) {
		/* Serializes the exact HTTP target before the real network implementation uses it. */
		status = net_url_serialize(&target, 0, &location);
		if (status != 0)
			goto cleanup;

		/* The network response owns its redirect URL, declared MIME and body. */
		status = net_http_fetch(jar, wb_buffer_string(&location), response);
		if (status != 0)
			goto cleanup;
	} else if (is_data) {
		/* A real data URL supplies its MIME and decoded body independently of any DOM root. */
		status = net_data_parse(&target, &data);
		if (status != 0)
			goto cleanup;

		/* Copies the decoded body before its MIME fields can be published. */
		status = wb_buffer_append(&response->body, data.body.data, data.body.length);
		if (status != 0) {
			net_data_release(&data);
			goto cleanup;
		}

		/* Copies actual decoded MIME while both independent data fields remain owned. */
		status = wb_buffer_append(&response->content_type, data.mime.data, data.mime.length);
		if (status != 0) {
			net_data_release(&data);
			goto cleanup;
		}

		/* The response copies no longer borrow either decoded data field. */
		net_data_release(&data);
	} else if (is_file) {
		/* Local resource metadata uses generic decoded extensions, never test names or XML contents. */
		status = net_url_file_path(&target, &path);
		if (status != 0)
			goto cleanup;

		/* Reads the actual file before publishing any extension-derived metadata. */
		status = wb_file_read(wb_buffer_string(&path), &response->body);
		if (status != 0)
			goto cleanup;

		/* Publishes only generic metadata belonging to the real decoded extension. */
		mime = page_file_mime(wb_buffer_string(&path));
		status = wb_buffer_append_string(&response->content_type, mime);
		if (status != 0)
			goto cleanup;
	} else {
		/* Unsupported resource schemes cannot publish a normal response body or metadata. */
		status = EPROTONOSUPPORT;
		goto cleanup;
	}

	/* Successful local and data responses retain their actual URL and ordinary successful status. */
	if (!is_http) {
		status = net_url_serialize(&target, 0, &response->url);
		if (status != 0)
			goto cleanup;

		/* Only complete local/data response fields can carry successful status. */
		response->status = 200;
	}

cleanup:
	/* All independent C URL and working buffers are released before response publication. */
	net_url_release(&target);
	wb_buffer_release(&location);
	wb_buffer_release(&path);

	/* A failed operation leaves the caller the same fresh empty response contract, with why TLS failed. */
	if (status != 0) {
		snprintf(reason, sizeof(reason), "%s", response->reason);
		net_response_release(response);
		net_response_init(response);
		snprintf(response->reason, sizeof(response->reason), "%s", reason);
		return status;
	}

	/* Succeeded: the caller owns every actual response field until normal response release. */
	return 0;
}

/*
 * Parses a target against a location (an absolute path is a file: URL;
 * anything else a URL).  A local page's target that is a drive's path is
 * that file's URL.
 */
static int
link_resolve(
	const char *base,
	const char *href,
	struct net_url *target)
{
	struct wb_buffer base_text;
	struct net_url base_url;
	int local;
	int error;

	if (base == NULL || href == NULL || target == NULL)
		return EINVAL;

	/*
	 * A local page's target that is a drive's path (the location
	 * page_resolve_location writes for a file on Windows) names that file,
	 * not a URL of a one-letter scheme.
	 */
	if (link_drive_path(href) && link_base_local(base)) {
		/* The path's own file: URL, which needs no base. */
		wb_buffer_init(&base_text);
		error = net_url_from_file_path(href, &base_text);
		if (error == 0)
			error = net_url_parse(wb_buffer_string(&base_text), base_text.length, NULL, target);
		wb_buffer_release(&base_text);
		return error;
	}

	/* The base as a URL. */
	wb_buffer_init(&base_text);
	error = 0;
	local = wb_os_path_is_absolute(base);
	if (local) {
		error = net_url_from_file_path(base, &base_text);
		if (error != 0) {
			wb_buffer_release(&base_text);
			return error;
		}
	} else {
		error = wb_buffer_append_string(&base_text, base);
		if (error != 0) {
			wb_buffer_release(&base_text);
			return error;
		}
	}

	/* The base parsed. */
	error = net_url_parse(wb_buffer_string(&base_text), base_text.length, NULL, &base_url);
	if (error != 0) {
		wb_buffer_release(&base_text);
		return error;
	}

	/* The parsed base owns its representation independently of the scratch text. */
	wb_buffer_release(&base_text);

	/* The target against it. */
	error = net_url_parse(href, strlen(href), &base_url, target);
	if (error != 0) {
		net_url_release(&base_url);
		return error;
	}

	/* The resolved target no longer borrows the independent base URL. */
	net_url_release(&base_url);

	/* Succeeded: the target is parsed. */
	return 0;
}

/*
 * Tells whether a target is an absolute local path that starts with a
 * drive.  A path that starts at a separator (every absolute path on POSIX,
 * a UNC path on Windows) is also a URL's path, and is parsed as one.
 */
static int
link_drive_path(
	const char *href)
{
	/* Not an absolute local path of this system. */
	if (!wb_os_path_is_absolute(href))
		return 0;

	/* A separator first. */
	if (href[0] == '/' || href[0] == '\\')
		return 0;

	/* Succeeded: a drive's path. */
	return 1;
}

/*
 * Tells whether a page's location is a local file: an absolute path (as
 * link_resolve takes it) or a file: URL.
 */
static int
link_base_local(
	const char *base)
{
	struct net_url url;
	int local;

	/* A path is a local file; a location that does not parse is not. */
	if (base == NULL)
		return 0;
	if (wb_os_path_is_absolute(base))
		return 1;
	if (net_url_parse(base, strlen(base), NULL, &url) != 0)
		return 0;

	/* A file: URL. */
	local = link_named(url.scheme, "file");
	net_url_release(&url);

	/* Succeeded: whether the location is local. */
	return local;
}

/* Tells whether a scheme is a name. */
static int
link_named(
	const char *scheme,
	const char *name)
{
	int differs;

	/* The two strings. */
	differs = strcmp(scheme, name);
	if (differs != 0)
		return 0;

	/* Succeeded: the actual resolved scheme is this exact name. */
	return 1;
}

/*
 * Names the type that a local file's extension declares, from a real decoded path: what a fetch of it says and how it
 * is read as a document.  An extension it does not know gives application/octet-stream.
 */
const char *
page_file_mime(
	const char *path)
{
	const char *extension;
	const char *cursor;
	char lower[8];
	size_t index;
	int character;
	int same;

	/* A later directory separator invalidates a dot belonging to an enclosing directory. */
	extension = NULL;
	for (cursor = path; *cursor != '\0'; cursor++) {
		/* A directory boundary discards an earlier extension; a dot starts a new one. */
		if (*cursor == '/')
			extension = NULL;
		else if (*cursor == '.')
			extension = cursor + 1;
	}

	/* Missing and long unknown extensions remain an ordinary binary resource. */
	if (extension == NULL)
		return "application/octet-stream";

	/* Folds only a complete short ASCII path extension, bounded by local storage. */
	index = 0;
	while (extension[index] != '\0' && index < sizeof(lower) - 1) {
		/* ASCII uppercase extensions share their ordinary lowercase MIME mapping. */
		character = (unsigned char)extension[index];
		if (character >= 'A' && character <= 'Z')
			character += 'a' - 'A';
		lower[index] = (char)character;
		index++;
	}

	/* Only complete ordinary extensions can supply local document metadata. */
	if (extension[index] != '\0')
		return "application/octet-stream";

	/* HTML's two ordinary decoded path suffixes share its declared local MIME. */
	lower[index] = '\0';
	same = strcmp(lower, "html");
	if (same == 0)
		return "text/html";

	/* The abbreviated HTML suffix has the same processing declaration. */
	same = strcmp(lower, "htm");
	if (same == 0)
		return "text/html";

	/* XHTML's complete suffix declares XML-based HTML processing. */
	same = strcmp(lower, "xhtml");
	if (same == 0)
		return "application/xhtml+xml";

	/* The abbreviated XHTML suffix retains the same XML-based HTML declaration. */
	same = strcmp(lower, "xht");
	if (same == 0)
		return "application/xhtml+xml";

	/* An SVG path declares scalable vector content independently of its root markup. */
	same = strcmp(lower, "svg");
	if (same == 0)
		return "image/svg+xml";

	/* Script and JSON paths declare the types a module's load requires. */
	same = strcmp(lower, "js");
	if (same == 0)
		return "text/javascript";
	same = strcmp(lower, "mjs");
	if (same == 0)
		return "text/javascript";
	same = strcmp(lower, "json");
	if (same == 0)
		return "application/json";

	/* Generic XML paths declare ordinary XML document processing. */
	same = strcmp(lower, "xml");
	if (same == 0)
		return "application/xml";

	/* The plain text suffixes declare a text, in which no script runs. */
	same = strcmp(lower, "txt");
	if (same == 0)
		return "text/plain";
	same = strcmp(lower, "text");
	if (same == 0)
		return "text/plain";
	same = strcmp(lower, "log");
	if (same == 0)
		return "text/plain";
	same = strcmp(lower, "md");
	if (same == 0)
		return "text/plain";

	/* A table of values is a text of its own type. */
	same = strcmp(lower, "csv");
	if (same == 0)
		return "text/csv";

	/* A style sheet declares the type that the sheets of a page are. */
	same = strcmp(lower, "css");
	if (same == 0)
		return "text/css";

	/* The pictures, sounds and videos a document of their own shows. */
	for (index = 0; index < sizeof(link_media_types) / sizeof(link_media_types[0]); index++) {
		same = strcmp(lower, link_media_types[index].extension);
		if (same == 0)
			return link_media_types[index].type;
	}

	/* Unrecognized local formats cannot silently become HTML or XML documents. */
	return "application/octet-stream";
}

/* Gives the index-th of the pictures', sounds' and videos' extensions and its type: 1, or 0 past the last. */
int
page_media_type_at(
	size_t index,
	const char **extension,
	const char **type)
{
	/* Past the table. */
	if (index >= sizeof(link_media_types) / sizeof(link_media_types[0]))
		return 0;

	/* The row. */
	*extension = link_media_types[index].extension;
	*type = link_media_types[index].type;

	/* Succeeded: the row is given. */
	return 1;
}

/*
 * Finds the image a press at a point of the document (whole pixels, the
 * scroll included) would drag: an <img> of the page's own document that the
 * point hits and whose draggable attribute does not refuse it.  What is
 * drawn over it, a canvas, a video and an inline svg are not dragged, and
 * while the mouse's main button is held nothing is when the page canceled
 * its pointerdown or mousedown.
 * Gives its decoded bitmap (the page's, borrowed while the page lives) and
 * the absolute URL of its source (empty when its element has no src).
 * Returns 0, ENOENT when no such image is there, or an errno value.
 */
int
page_image_at(
	struct page *page,
	int x,
	int y,
	const struct img_bitmap **bitmap,
	struct wb_buffer *source)
{
	const struct page_pointer_state *press;
	const struct layout_tree *tree;
	struct dom_node *node;
	int offset_x;
	int offset_y;
	int is_image;
	int draggable;
	int error;

	/* Nothing yet; the page as it is now (a listener may have changed it), and an unlaid page has no image geometry. */
	*bitmap = NULL;
	(void)page_layout_current(page);
	if (!page->laid_out || page->layout.root == NULL)
		return ENOENT;

	/* A press under way that the page canceled, or that landed on nothing it may drag, drags no image. */
	press = &page->pointers[0];
	if ((press->buttons & 1U) != 0U && !press->down_drags)
		return ENOENT;

	/* The node under the point, in the page's own document. */
	node = page_hit_node_in(page, x, y, &offset_x, &offset_y, &tree, NULL);
	if (node == NULL || node->document != page->document)
		return ENOENT;

	/* Only an <img> is dragged by its own nature, unless it says it is not. */
	is_image = dom_element_is(node, DOM_NS_HTML, DOM_TAG_IMG);
	if (!is_image)
		return ENOENT;
	draggable = bind_element_draggable((const struct dom_element *)node);
	if (!draggable)
		return ENOENT;

	/* Its picture and its source. */
	error = page_node_image(page, node, bitmap, source);
	if (error != 0)
		return error;

	/* Succeeded: the image and its source. */
	return 0;
}

/* The picture an <img> of the page's own document shows and the absolute URL of its source (page.h). */
int
page_node_image(
	struct page *page,
	struct dom_node *node,
	const struct img_bitmap **bitmap,
	struct wb_buffer *source)
{
	const struct layout_box *box;
	const struct dom_attribute *attribute;
	struct wb_buffer written;
	struct vm_string *name;
	int is_image;
	int error;

	/* Only an <img> of the page's own document. */
	*bitmap = NULL;
	if (node->document != page->document)
		return ENOENT;
	is_image = dom_element_is(node, DOM_NS_HTML, DOM_TAG_IMG);
	if (!is_image)
		return ENOENT;

	/* The page as it is now (a listener may have changed it); an unlaid page has no picture. */
	(void)page_layout_current(page);
	if (!page->laid_out || page->layout.root == NULL)
		return ENOENT;

	/* The picture its box shows. */
	box = layout_box_of(&page->layout, node);
	if (box == NULL || !box->replaced || box->image == NULL)
		return ENOENT;
	*bitmap = box->image;

	/* Its element's src, as written. */
	name = vm_atom_from_ascii(page->heap, "src");
	if (name == NULL)
		return ENOMEM;
	attribute = dom_element_find_attribute((const struct dom_element *)node, DOM_NS_NONE, name);
	if (attribute == NULL)
		return 0;
	wb_buffer_init(&written);
	error = vm_string_to_utf8(attribute->value, &written);
	if (error != 0) {
		wb_buffer_release(&written);
		return error;
	}

	/*
	 * Made an absolute URL against the document's base URL, a local file's a
	 * file: URL (another program takes the text as a URL,
	 * not a path); as written when it cannot be.
	 */
	error = page_resolve_href_url(page, wb_buffer_string(&written), source);

	/* As written, when it could not be made a URL. */
	if (error != 0) {
		wb_buffer_clear(source);
		error = wb_buffer_append(source, wb_buffer_string(&written), strlen(wb_buffer_string(&written)));
	}

	/* The text as written is not needed any more. */
	wb_buffer_release(&written);
	if (error != 0)
		return error;

	/* Succeeded: the picture and its source. */
	return 0;
}

/*
 * Finds the document's base URL: the page's location, or the one the first
 * HTML <base href> of the document names against it.
 *
 * The pointer written stays valid until the next call after the document
 * or the page's location changes.  A page whose document never held a
 * <base> answers its location at once; otherwise the URL found is kept
 * for the document's base generation.  Style threads call this too: the work
 * that lends the page's heap waits for them, so the keeping is exclusive.
 *
 * Returns ENOMEM when a copy cannot be made.
 */
int
page_document_base(
	struct page *page,
	const char **base)
{
	struct net_url url;
	struct wb_buffer text;
	char *copy;
	char *from;
	int error;

	/* Without a <base> ever inserted, the location is the base. */
	*base = page->base;
	if (page->base == NULL || page->document == NULL || page->document->base_generation == 0)
		return 0;

	/* The one found for this generation of the document's base and this location. */
	if (page->base_url != NULL && page->base_url_generation == page->document->base_generation && strcmp(page->base_url_location, page->base) == 0) {
		*base = page->base_url;
		return 0;
	}

	/* Found afresh; the location when the document cannot tell. */
	error = bind_reflection_base(page->document, &url);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;
	wb_buffer_init(&text);
	error = net_url_serialize(&url, 0, &text);
	net_url_release(&url);
	if (error != 0) {
		wb_buffer_release(&text);
		return error;
	}
	copy = strdup(wb_buffer_string(&text));
	wb_buffer_release(&text);
	from = strdup(page->base);
	if (copy == NULL || from == NULL) {
		free(copy);
		free(from);
		return ENOMEM;
	}

	/* Kept in place of the earlier one. */
	free(page->base_url);
	free(page->base_url_location);
	page->base_url = copy;
	page->base_url_location = from;
	page->base_url_generation = page->document->base_generation;
	*base = page->base_url;

	/* Succeeded: the base URL of the document. */
	return 0;
}

/*
 * Notes the document's base URL as of the document's url_epoch when it is not the one noted last, so that an element's URLs can
 * be resolved against the base of the epoch they were set in.  It writes nothing while the epoch is the one noted already.  The
 * oldest are dropped past 64.
 *
 * Returns ENOMEM when a copy cannot be made.
 */
int
page_base_note(
	struct page *page)
{
	struct page_base_mark mark;
	struct page_base_mark *last;
	const char *base;
	size_t index;
	int error;

	/* Nothing to note without a document and a location. */
	if (page->document == NULL || page->base == NULL)
		return 0;

	/* Another document starts the notes again. */
	if (page->base_marks_document != page->document) {
		page_base_release(page);
		page->base_marks_document = page->document;
	}

	/* The epoch noted already. */
	if (page->base_marks_valid && page->base_marks_epoch == page->document->url_epoch)
		return 0;

	/* The base of now, kept when it differs from the last one noted. */
	error = page_document_base(page, &base);
	if (error != 0)
		return error;
	last = page->base_marks.count == 0 ? NULL : wb_vector_at(&page->base_marks, page->base_marks.count - 1U);
	if (last == NULL || strcmp(last->base, base) != 0) {
		mark.epoch = page->document->url_epoch;
		mark.base = strdup(base);
		if (mark.base == NULL)
			return ENOMEM;
		error = wb_vector_push(&page->base_marks, &mark);
		if (error != 0) {
			free(mark.base);
			return error;
		}

		/* The oldest is dropped past the limit. */
		if (page->base_marks.count > 64U) {
			last = wb_vector_at(&page->base_marks, 0);
			free(last->base);
			for (index = 1; index < page->base_marks.count; index++) {
				last = wb_vector_at(&page->base_marks, index);
				*(struct page_base_mark *)wb_vector_at(&page->base_marks, index - 1U) = *last;
			}
			wb_vector_pop(&page->base_marks);
		}
	}

	/* Succeeded: the epoch is noted. */
	page->base_marks_epoch = page->document->url_epoch;
	page->base_marks_valid = 1;
	return 0;
}

/*
 * Finds the base URL an element's URLs are resolved against: the one of the epoch they were set in.  NULL when it is not known
 * (the element is of another document, or the base of now is not noted yet): the caller then resolves against the base of now.
 * It writes nothing.
 */
const char *
page_base_of(
	struct page *page,
	const struct dom_element *element)
{
	const struct page_base_mark *mark;
	size_t index;

	/* Only the page's own document, as noted for its epoch of now. */
	if (page->document == NULL || element->node.document != page->document || page->base_marks_document != page->document ||
	    !page->base_marks_valid || page->base_marks_epoch != page->document->url_epoch || page->base_marks.count == 0)
		return NULL;

	/* The latest base noted at or before the element's epoch, or the first when it came before them all. */
	for (index = page->base_marks.count; index != 0; index--) {
		mark = wb_vector_at(&page->base_marks, index - 1U);
		if (mark->epoch <= element->url_epoch)
			return mark->base;
	}
	mark = wb_vector_at(&page->base_marks, 0);
	return mark->base;
}

/* Gives back the notes of the base URLs. */
void
page_base_release(
	struct page *page)
{
	struct page_base_mark *mark;
	size_t index;

	/* Each copy, then the table. */
	for (index = 0; index < page->base_marks.count; index++) {
		mark = wb_vector_at(&page->base_marks, index);
		free(mark->base);
	}
	wb_vector_clear(&page->base_marks);
	page->base_marks_document = NULL;
	page->base_marks_valid = 0;
}

/*
 * Resolves a target against the document's base URL, as
 * page_resolve_location does against a location: a local file's path,
 * or the URL.
 *
 * Returns EINVAL when the page has no location.
 */
int
page_resolve_href(
	struct page *page,
	const char *href,
	struct wb_buffer *out)
{
	const char *base;
	int error;

	/* The document's base URL. */
	error = page_document_base(page, &base);
	if (error != 0)
		return error;
	if (base == NULL)
		return EINVAL;
	error = page_resolve_location(base, href, out);
	if (error != 0)
		return error;

	/* The document's policies may ask for it over a secure connection. */
	error = bind_csp_upgrade(page->window, out);
	if (error != 0)
		return error;

	/* Succeeded: out holds the location to ask for. */
	return 0;
}

/*
 * Tells whether the page's img-src refuses its icon.  The icon is the
 * browser's request and not the document's, so no violation is told.
 */
static int
link_icon_refused(
	const struct page *page,
	const char *location)
{
	struct bind_csp_request request;
	int allowed;
	int violated;
	int error;

	/* A document under no policy refuses nothing. */
	if (page->window == NULL || page->window->csp_count == 0)
		return 0;

	/* The policies are asked quietly; one that only reports refuses nothing. */
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_IMG;
	request.url = location;
	request.quiet = 1;
	violated = 0;
	request.violated = &violated;
	allowed = 0;
	error = bind_csp_check(page->window, &request, &allowed, NULL);

	/* What cannot be asked is refused. */
	if (error != 0 || !allowed)
		return 1;

	/* Succeeded: the icon may be fetched. */
	return 0;
}

/*
 * Starts fetching the icon of a top-level page whose document came over
 * http or https, once its load is over, as other browsers do for a tab: the
 * icon its head links (the last one), else /favicon.ico at its location's
 * origin.  The response is not kept; what it sets (its cookies) is the
 * network's.  Nothing waits for it: it is not among the loader's pending
 * requests that a headless view settles on.  A page without a loader, a
 * frame's page or a document of another scheme fetches nothing, and neither
 * does one whose img-src refuses the icon (its redirects are asked too).
 */
int
page_icon_start(
	struct page *page)
{
	struct wb_buffer location;
	struct wb_buffer referrer;
	struct wb_buffer rules;
	struct net_send send;
	int refused;
	int error;

	/* Once a page, top-level and fetched with a loader. */
	if (page->icon_request != NULL || page->loader == NULL || page->embedder_origins.length != 0)
		return 0;
	if (page->base == NULL || !net_loader_takes(page->base))
		return 0;

	/* The icon's location; one the loader does not take is not fetched. */
	wb_buffer_init(&location);
	error = link_icon_location(page, &location);
	if (error != 0 || !net_loader_takes(wb_buffer_string(&location))) {
		wb_buffer_release(&location);
		return error;
	}

	/* One the page's img-src refuses is not fetched; it is asked before the instance notes the icon as tried. */
	refused = link_icon_refused(page, wb_buffer_string(&location));
	if (refused) {
		wb_buffer_release(&location);
		return 0;
	}

	/* An icon the instance fetched before is not fetched again. */
	if (wb_instance_icon_tried(page_instance(page), wb_buffer_string(&location))) {
		wb_buffer_release(&location);
		return 0;
	}

	/* An image's request from the page's document: its referrer, its cookies and what its redirects are asked of. */
	memset(&send, 0, sizeof(send));
	wb_buffer_init(&referrer);
	wb_buffer_init(&rules);
	error = page_referrer_send(page, NULL, &referrer, &send);
	if (error == 0 && page->window != NULL)
		error = bind_csp_hop_rules(page->window, BIND_CSP_IMG, &rules);

	/* Only a policy that enforces gives rules. */
	if (rules.length != 0) {
		send.hop_check = bind_csp_hop_refused;
		send.hop_rules = wb_buffer_string(&rules);
	}
	if (error == 0)
		error = net_loader_client_send(page_client(page), wb_buffer_string(&location), NET_FETCH_IMAGE, &send, link_icon_arrived, page, &page->icon_request);
	wb_buffer_release(&referrer);
	wb_buffer_release(&rules);
	wb_buffer_release(&location);
	if (error != 0) {
		page->icon_request = NULL;
		return error;
	}

	/* Succeeded: the icon is on its way, and the page's load does not wait for it. */
	net_request_uncount(page->icon_request);
	return 0;
}

/*
 * Cancels the page's icon request, if one is on its way.
 */
void
page_icon_cancel(
	struct page *page)
{
	/* Nothing on its way. */
	if (page->icon_request == NULL)
		return;
	net_request_cancel(page->icon_request);
	page->icon_request = NULL;
}

/* Finds the location of the page's icon: the href of the last <link> child of the head whose rel has the word icon, else /favicon.ico. */
static int
link_icon_location(
	struct page *page,
	struct wb_buffer *out)
{
	struct dom_element *root;
	struct dom_element *head;
	struct dom_node *child;
	struct dom_element *link;
	struct vm_string *rel;
	struct vm_string *href;
	struct wb_buffer text;
	int error;

	/* The <head> child of the HTML <html> root. */
	head = NULL;
	root = page->document != NULL ? bind_first_element_child(&page->document->node) : NULL;
	if (root != NULL && dom_element_is(&root->node, DOM_NS_HTML, DOM_TAG_HTML)) {
		for (child = root->node.first_child; child != NULL && head == NULL; child = child->next) {
			if (dom_element_is(child, DOM_NS_HTML, DOM_TAG_HEAD))
				head = (struct dom_element *)child;
		}
	}

	/* The last icon link among its children with an href that names something. */
	for (child = head != NULL ? head->node.last_child : NULL; child != NULL; child = child->previous) {
		if (!dom_element_is(child, DOM_NS_HTML, DOM_TAG_LINK))
			continue;
		link = (struct dom_element *)child;
		rel = dom_attribute_ascii(link, "rel");
		href = dom_attribute_ascii(link, "href");
		if (rel == NULL || href == NULL || !page_word_in(rel, "icon"))
			continue;
		wb_buffer_init(&text);
		error = vm_string_to_utf8(href, &text);
		if (error == 0 && page_url_blank(wb_buffer_string(&text)))
			error = EINVAL;
		if (error == 0)
			error = page_resolve_href(page, wb_buffer_string(&text), out);
		wb_buffer_release(&text);
		if (error != EINVAL)
			return error;
		wb_buffer_clear(out);
	}

	/* None: the icon at the root of the location's origin. */
	return page_resolve_location(page->base, "/favicon.ico", out);
}

/* The loader's callback for the page's icon: the request is over, and nothing of its response is kept. */
static void
link_icon_arrived(
	void *context,
	struct net_request *request)
{
	struct page *page;

	UNUSED_PARAMETER(request);

	/* The page has no request on its way any more. */
	page = context;
	page->icon_request = NULL;
}

/*
 * Resolves a target against the document's base URL and writes the
 * absolute URL (a local file stays a file: URL).
 *
 * Returns EINVAL when the page has no location or the target is not a URL.
 */
int
page_resolve_href_url(
	struct page *page,
	const char *href,
	struct wb_buffer *out)
{
	struct net_url target;
	const char *base;
	int error;

	/* The document's base URL. */
	error = page_document_base(page, &base);
	if (error != 0)
		return error;
	if (base == NULL)
		return EINVAL;

	/* The URL it names. */
	error = link_resolve(base, href, &target);
	if (error != 0)
		return error;
	error = net_url_serialize(&target, 0, out);
	net_url_release(&target);

	/* Succeeded or failed as the serializing does. */
	return error;
}
