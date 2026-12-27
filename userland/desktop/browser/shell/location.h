/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a location typed into the URL's field means (location.c): the rule
 * alone, over the typed text, with nothing of the window, so that a host
 * test runs it.  The rule gives the absolute URL to open, whatever page is
 * shown, so that a word typed is not taken for a link of that page.
 */

#ifndef KEILAND_BROWSER_SHELL_LOCATION_H
#define KEILAND_BROWSER_SHELL_LOCATION_H

#include <stddef.h>

/* The longest location typed into the URL's field that is opened (a longer one is not). */
#define SHELL_LOCATION_MAX	8191U

/*
 * The room an opened location needs at most: a search encodes each byte as
 * three, and the longest template and scheme and the end fit in the rest.
 */
#define SHELL_LOCATION_OUT_MAX	(3U * SHELL_LOCATION_MAX + 256U)

/* What a typed location was taken for. */
enum shell_typed_kind {
	SHELL_TYPED_NONE,
	SHELL_TYPED_PATH,
	SHELL_TYPED_URL,
	SHELL_TYPED_HOST,
	SHELL_TYPED_SEARCH
};

/*
 * Turns the typed text into the absolute URL to open, in out (size bytes,
 * SHELL_LOCATION_OUT_MAX holds any) and tells in *kind what it was taken
 * for: an absolute path of a file (PATH), a URL with its scheme (URL), a
 * host name or address with the scheme it takes (HOST) or words to search
 * for with the template (SEARCH, the template of the search's URL, to
 * which the encoded text is appended).  Returns 0; EINVAL when there is
 * nothing to open (the text is empty, blank or longer than
 * SHELL_LOCATION_MAX, or the result does not fit); or ENOMEM.  An error
 * leaves *kind NONE.
 */
int shell_location_typed(const char *typed, const char *search, char *out, size_t size, enum shell_typed_kind *kind);

/* The name of a kind for the diagnostic line. */
const char *shell_location_kind_name(enum shell_typed_kind kind);

#endif
