/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what a location typed into the browser's URL field
 * means (userland/desktop/browser/shell/location.c): a host name is a site
 * and not a link of the page shown, an address or a machine of the user's
 * own is reached without TLS, a URL with its scheme and an absolute path
 * are opened as they are (a path as a file), anything else is searched
 * for, and nothing is opened for an empty text or a result that does not
 * fit.
 *
 * cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *    -Iuserland/desktop/browser tests/browser-typed-location-host-test.c \
 *    userland/desktop/browser/shell/location.c -o <out> && <out>
 */

#include "shell/location.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SEARCH	"https://www.google.com/search?q="

static unsigned failures;

/* Reports a failed check. */
static void
check(int condition, const char *what)
{
	if (condition == 0) {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* Checks what a typed text opens and what it was taken for. */
static void
opens(const char *typed, enum shell_typed_kind kind, const char *url)
{
	static char out[SHELL_LOCATION_OUT_MAX];
	enum shell_typed_kind found;
	int error;

	error = shell_location_typed(typed, SEARCH, out, sizeof(out), &found);
	if (error != 0 || found != kind || strcmp(out, url) != 0) {
		printf("FAIL \"%s\": error %d kind %s url \"%s\" (wanted %s \"%s\")\n", typed, error, shell_location_kind_name(found), out, shell_location_kind_name(kind), url);
		failures++;
	}
}

/* Checks that a typed text opens nothing. */
static void
opens_nothing(const char *typed)
{
	char out[SHELL_LOCATION_OUT_MAX];
	enum shell_typed_kind found;

	found = SHELL_TYPED_HOST;
	check(shell_location_typed(typed, SEARCH, out, sizeof(out), &found) == EINVAL, "an empty text is refused");
	check(found == SHELL_TYPED_NONE, "an empty text is of no kind");
	check(out[0] == '\0', "an empty text opens no URL");
}

int
main(void)
{
	char out[SHELL_LOCATION_OUT_MAX];
	char small[16];
	enum shell_typed_kind found;
	char *large;
	size_t index;

	/* A host name is a site. */
	opens("youtube.com", SHELL_TYPED_HOST, "https://youtube.com/");
	opens("youtube.com/watch?v=x", SHELL_TYPED_HOST, "https://youtube.com/watch?v=x");
	opens("  www.example.co.jp  ", SHELL_TYPED_HOST, "https://www.example.co.jp/");
	opens("example.com.", SHELL_TYPED_HOST, "https://example.com./");
	opens("example.com:8443/a", SHELL_TYPED_HOST, "https://example.com:8443/a");
	opens("YouTube.COM", SHELL_TYPED_HOST, "https://YouTube.COM/");
	opens("b\xc3\xbc" "cher.de", SHELL_TYPED_HOST, "https://b\xc3\xbc" "cher.de/");

	/* A machine of the user's own, or an address. */
	opens("localhost:8080", SHELL_TYPED_HOST, "http://localhost:8080");
	opens("localhost", SHELL_TYPED_HOST, "http://localhost");
	opens("app.localhost/x", SHELL_TYPED_HOST, "http://app.localhost/x");
	opens("printer.local", SHELL_TYPED_HOST, "http://printer.local");
	opens("192.168.1.1", SHELL_TYPED_HOST, "http://192.168.1.1");
	opens("192.168.1.1:80/x", SHELL_TYPED_HOST, "http://192.168.1.1:80/x");
	opens("[::1]:3000", SHELL_TYPED_HOST, "http://[::1]:3000");
	opens("[fe80::1]", SHELL_TYPED_HOST, "http://[fe80::1]");
	opens("nas:5000", SHELL_TYPED_HOST, "http://nas:5000");

	/* A URL with its scheme. */
	opens("about:blank", SHELL_TYPED_URL, "about:blank");
	opens("https://a.b/", SHELL_TYPED_URL, "https://a.b/");
	opens("file:///x", SHELL_TYPED_URL, "file:///x");
	opens("ftp://h/x", SHELL_TYPED_URL, "ftp://h/x");
	opens("mailto:a@b.c", SHELL_TYPED_URL, "mailto:a@b.c");
	opens("data:text/html,<p>x", SHELL_TYPED_URL, "data:text/html,<p>x");
	opens("HTTP://Example.com", SHELL_TYPED_URL, "HTTP://Example.com");

	/* An absolute path is a file, a drive's before a scheme. */
	opens("/usr/share/browser/start.html", SHELL_TYPED_PATH, "file:///usr/share/browser/start.html");
	opens("C:\\x", SHELL_TYPED_PATH, "file:///C:/x");
	opens("C:/x", SHELL_TYPED_PATH, "file:///C:/x");
	opens("\\\\h\\x", SHELL_TYPED_PATH, "file://h/x");

	/* Words are searched for. */
	opens("hello world", SHELL_TYPED_SEARCH, SEARCH "hello+world");
	opens("foo", SHELL_TYPED_SEARCH, SEARCH "foo");
	opens("a&b=c+d", SHELL_TYPED_SEARCH, SEARCH "a%26b%3Dc%2Bd");
	opens("note: buy milk", SHELL_TYPED_SEARCH, SEARCH "note%3A+buy+milk");
	opens("foo:bar", SHELL_TYPED_SEARCH, SEARCH "foo%3Abar");
	opens("\xe3\x81\x82", SHELL_TYPED_SEARCH, SEARCH "%E3%81%82");
	opens("user@example.com", SHELL_TYPED_SEARCH, SEARCH "user%40example.com");
	opens("what is 1.2.3", SHELL_TYPED_SEARCH, SEARCH "what+is+1.2.3");
	opens("1.2.3", SHELL_TYPED_SEARCH, SEARCH "1.2.3");
	opens("foo/bar", SHELL_TYPED_SEARCH, SEARCH "foo%2Fbar");
	opens("300.1.1.1", SHELL_TYPED_SEARCH, SEARCH "300.1.1.1");
	opens("a..b", SHELL_TYPED_SEARCH, SEARCH "a..b");
	opens("?x", SHELL_TYPED_SEARCH, SEARCH "%3Fx");

	/* Nothing is opened for an empty text. */
	opens_nothing("");
	opens_nothing("   \t ");

	/* The longest location is opened whole, a longer text is not cut into another one, and a small output is refused. */
	large = malloc(SHELL_LOCATION_MAX + 2U);
	check(large != NULL, "the long text is allocated");
	if (large != NULL) {
		for (index = 0U; index < SHELL_LOCATION_MAX; index++)
			large[index] = (index % 2U == 0U) ? '\xc3' : ' ';
		large[SHELL_LOCATION_MAX] = '\0';
		check(shell_location_typed(large, SEARCH, out, sizeof(out), &found) == 0, "a search of a long text fits");
		check(found == SHELL_TYPED_SEARCH, "a long text is a search");
		check(strlen(out) <= SHELL_LOCATION_OUT_MAX - 1U, "a long text fits the output");
		memset(large, 'a', SHELL_LOCATION_MAX);
		large[SHELL_LOCATION_MAX] = '\0';
		check(shell_location_typed(large, SEARCH, out, sizeof(out), &found) == 0, "a long word fits");
		memcpy(large, "x.com/", 6U);
		check(shell_location_typed(large, SEARCH, out, sizeof(out), &found) == 0 && found == SHELL_TYPED_HOST && strlen(out) == sizeof("https://") - 1U + SHELL_LOCATION_MAX, "the longest URL is opened whole");
		large[SHELL_LOCATION_MAX] = 'a';
		large[SHELL_LOCATION_MAX + 1U] = '\0';
		found = SHELL_TYPED_HOST;
		check(shell_location_typed(large, SEARCH, out, sizeof(out), &found) == EINVAL && found == SHELL_TYPED_NONE && out[0] == '\0', "a longer URL is not opened");
		free(large);
	}
	found = SHELL_TYPED_HOST;
	check(shell_location_typed("youtube.com", SEARCH, small, 8U, &found) == EINVAL && found == SHELL_TYPED_NONE && small[0] == '\0', "an output too small is refused");
	check(shell_location_typed("youtube.com", SEARCH, small, 0U, &found) == EINVAL, "no output is refused");
	check(shell_location_typed("hello", SEARCH, small, sizeof(small), &found) == EINVAL, "a search that does not fit is refused");

	if (failures != 0U) {
		printf("%u check(s) failed\n", failures);
		return 1;
	}
	printf("browser typed location: ok\n");
	return 0;
}
