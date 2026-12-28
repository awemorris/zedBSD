/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Subresource Integrity: an element's integrity attribute, and the judging of a resource's bytes by it. */

#include "page/page.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Copies an element's integrity attribute as UTF-8 (NULL when it has none, or an empty one); the caller frees it. */
int
page_integrity_attribute(
	const struct dom_element *element,
	char **metadata)
{
	const struct vm_string *value;
	struct wb_buffer text;
	int error;

	/* An element without the attribute, or with an empty one, asks nothing. */
	*metadata = NULL;
	value = dom_attribute_ascii(element, "integrity");
	if (value == NULL || value->length == 0)
		return 0;

	/* The caller keeps its own copy: the attribute may change while the resource is on its way. */
	wb_buffer_init(&text);
	error = vm_string_to_utf8(value, &text);
	if (error == 0) {
		*metadata = strdup(wb_buffer_string(&text));
		if (*metadata == NULL)
			error = ENOMEM;
	}
	wb_buffer_release(&text);
	return error;
}

/*
 * Judges the bytes of a script or a style sheet by the integrity metadata asked for (NULL: none).  Metadata that names
 * no supported algorithm lets anything through; a response that may not be read cannot be judged, and is refused.
 * Returns 0, or EACCES with the reason on the window's console.
 */
int
page_integrity_judge(
	struct bind_window *window,
	const char *metadata,
	int readable,
	const char *url,
	const unsigned char *data,
	size_t length)
{
	static const char unread_line[] = "Subresource Integrity: The resource '%.200s' has an integrity attribute, but the request was not CORS enabled, so its integrity cannot be checked. The resource has been blocked.";
	static const char differs_line[] = "Failed to find a valid digest in the 'integrity' attribute for resource '%.200s'. The resource has been blocked.";
	struct wb_buffer line;
	const char *format;
	int named;
	int matches;
	int error;

	/* Nothing was asked. */
	if (metadata == NULL)
		return 0;
	named = wb_integrity_named(metadata);
	if (!named)
		return 0;

	/* The bytes are compared only when they may be read. */
	format = unread_line;
	if (readable) {
		matches = wb_integrity_matches(metadata, data, length);
		if (matches)
			return 0;
		format = differs_line;
	}

	/* The console's line; one there is no memory for is left out. */
	if (window != NULL) {
		wb_buffer_init(&line);
		error = wb_buffer_printf(&line, format, url);
		if (error == 0)
			bind_console(window, BIND_CONSOLE_ERROR, wb_buffer_string(&line));
		wb_buffer_release(&line);
	}

	/* The resource is refused. */
	return EACCES;
}
