/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what the browser window's diagnostic lines say of the
 * pages (userland/desktop/browser/shell/log.h): by default a text's length, a
 * URL's scheme and host (a site's path, the user information, query and
 * fragment by their lengths; a file's path whole), a console line's kind,
 * place and length, and a failed load's origin; the texts themselves only for a script's run or with
 * KL_LOG_TEXT=1.
 *
 * cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -I. -Iuserland/desktop/browser tests/browser-shell-log-host-test.c userland/desktop/browser/shell/log.c -o <out> && <out>
 */

#include "shell/log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of the long data: URL checked. */
#define DATA_URL_SIZE	1048576U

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

/* Checks what is said of a URL, and that no hidden part is in it. */
static void
check_url(const char *url, const char *expected, const char *hidden, const char *what)
{
	char room[SHELL_LOG_URL_ROOM];
	const char *said;

	said = shell_log_url(room, url);
	if (strcmp(said, expected) != 0) {
		printf("FAIL %s: said \"%s\", expected \"%s\"\n", what, said, expected);
		failures++;
		return;
	}
	check(hidden == NULL || strstr(said, hidden) == NULL, what);
}

/* Checks what a line that says why a page did not load says of its location. */
static void
check_origin(const char *url, const char *expected, const char *what)
{
	char room[SHELL_LOG_URL_ROOM];
	const char *said;

	said = shell_log_origin(room, url);
	if (strcmp(said, expected) != 0) {
		printf("FAIL %s: said \"%s\", expected \"%s\"\n", what, said, expected);
		failures++;
	}
}

/* Checks what is said of a console line: the kind and place given, then its length. */
static void
check_console(const char *text, const char *kind_and_place, const char *what)
{
	char room[SHELL_LOG_CONSOLE_ROOM];
	char expected[SHELL_LOG_CONSOLE_ROOM];
	const char *said;

	(void)snprintf(expected, sizeof(expected), "%s<%lu>", kind_and_place, (unsigned long)strlen(text));
	said = shell_log_console(room, text, strlen(text));
	if (strcmp(said, expected) != 0) {
		printf("FAIL %s: said \"%s\", expected \"%s\"\n", what, said, expected);
		failures++;
		return;
	}
	check(strstr(said, "secret") == NULL && strstr(said, "leak") == NULL, what);
}

/* The URLs, cut. */
static void
check_urls(void)
{
	char url[1200];
	char expected[1200];
	char *data;
	size_t index;

	check_url("http://example.com/a?q=secret", "http://example.com/<1>?<8>", "secret", "query");
	check_url("https://site/reset/3f9ab8c7token?abcdefgh", "https://site/<19>?<8>", "token", "a secret link's path");
	check_url("https://h/p;jsessionid=ABC", "https://h/<16>", "ABC", "a path's parameter");
	check_url("https://example.com/p#secret", "https://example.com/<1>#<6>", "secret", "fragment");
	check_url("https://h/p?a=1#f", "https://h/<1>?<5>", "a=1", "query and fragment");
	check_url("https://h/?", "https://h/?", NULL, "empty query");
	check_url("https://h", "https://h", NULL, "no path");
	check_url("https://user:pass@example.com/", "https://<9>@example.com/", "pass", "user information");
	check_url("https://h/a@b?c@d", "https://h/<3>?<3>", "a@b", "'@' in the path and the query");
	check_url("https://user:p@ss@host/x", "https://<9>@host/<1>", "p@ss", "'@' in the password");
	check_url("https://host\\secret", "https://host\\<6>", "secret", "backslash ends the host");
	check_url("http://[::1]:8080/x?y", "http://[::1]:8080/<1>?<1>", NULL, "IPv6 host");
	check_url("HTTPS://Host/Secret?Q", "HTTPS://Host/<6>?<1>", "Secret", "upper case scheme");
	check_url("file:///home/u/a.html?x", "file:///home/u/a.html?<1>", NULL, "file");
	check_url("about:blank", "about:blank", NULL, "about:blank");
	check_url("javascript:alert(1)", "javascript:<8>", "alert", "javascript:");
	check_url("blob:https://h/uuid", "blob:<14>", "uuid", "blob:");
	check_url("example search words", "<20>", "search", "no scheme");
	check_url("", "<0>", NULL, "empty");
	check_url("c:\\x", "<4>", NULL, "a drive's letter is no scheme");
	check_url("http:foo", "<8>", "foo", "http without an authority");
	check_url(NULL, "<0>", NULL, "NULL");

	/* A file's path of 512 bytes is said whole, one of 513 cut. */
	memset(url, 'a', sizeof(url));
	memcpy(url, "file:///", 8);
	url[7U + 512U] = '\0';
	check_url(url, url, NULL, "path of 512 bytes");
	url[7U + 512U] = 'a';
	url[7U + 513U] = '\0';
	memset(expected, 'a', sizeof(expected));
	memcpy(expected, "file:///", 8);
	memcpy(expected + 7U + 512U, "<1>", 4);
	check_url(url, expected, NULL, "path of 513 bytes");

	/* A path is cut at a character's start: "/" and 171 characters of 3 bytes keep 170 of them. */
	memcpy(url, "file:///", 8);
	for (index = 0; index < 171U; index++)
		memcpy(url + 8U + index * 3U, "\343\201\202", 3);
	url[8U + 171U * 3U] = '\0';
	memcpy(expected, url, 8U + 170U * 3U);
	memcpy(expected + 8U + 170U * 3U, "<3>", 4);
	check_url(url, expected, NULL, "path of Japanese cut");

	/* A long data: URL is its scheme and length. */
	data = malloc(DATA_URL_SIZE + 1U);
	if (data == NULL) {
		check(0, "memory for the data: URL");
		return;
	}
	memset(data, 'S', DATA_URL_SIZE);
	memcpy(data, "data:", 5);
	data[DATA_URL_SIZE] = '\0';
	check_url(data, "data:<1048571>", "S", "long data:");
	free(data);
}

/* The origins of a failed load. */
static void
check_origins(void)
{
	check_origin("https://u:p@example.com:8443/path/x?q=1#f", "https://example.com:8443", "origin of https");
	check_origin("http://example.com", "http://example.com", "origin without a path");
	check_origin("/home/u/file.html", "/home/u/file.html", "a file's path");
	check_origin("page.html?token=abc", "<19>", "a path with a query");
	check_origin("file:///tmp/a?s", "file:///tmp/a?<1>", "origin of file");
	check_origin("http:secret", "<11>", "http without an authority");
	check_origin("data:text/html,abc", "data:<13>", "origin of data:");
}

/* The console lines. */
static void
check_consoles(void)
{
	check_console("Uncaught TypeError: secret is undefined (at https://example.com/app.js?v=secret:12:5)",
	    "kind=TypeError at=example.com:12 ", "uncaught with its place");
	check_console("Uncaught (in promise) AbortError: secret", "kind=AbortError ", "a rejected promise");
	check_console("hello secret world", "", "a page's own line");
	check_console("Errors happen", "", "a word that only begins as a kind");
	check_console("Failed TypeError: secret\n    at f (http://h/a.js:3:9)", "kind=TypeError at=h:3 ",
	    "an error written after a message");
	check_console("Failed:\nsecret RangeError: secret\n    at http://h/a.js:2:1", "kind=RangeError at=h:2 ",
	    "an error on a later line");
	check_console("ChunkLoadError: secret\n    at http://h/a.js:2:1", "kind=other at=h:2 ", "an error of its own");
	check_console("x ChunkLoadError: secret\n    at http://h/a.js:2:1", "kind=other at=h:2 ",
	    "an error of its own after a message");
	check_console("Uncaught secret", "kind=other ", "an uncaught value");
	check_console("Uncaught (in promise) secret", "kind=other ", "a rejected value");
	check_console("secret Error without a colon\n    at http://h/a.js:2:1", "at=h:2 ", "a word Error in a message");
	check_console("x (at https://typed secret words:1:1)", "at=?:1 ", "a place that is no host");
	check_console("Error\n    at f (http://u:secret@h:81/a.js:3:9)\n    at g (http://other/b.js:4:1)",
	    "kind=Error at=h:81:3 ", "a stack's first frame");
	check_console("Error: secret\n    at app.js:3:4", "kind=Error at=file:3 ", "a relative script's frame");
	check_console("Uncaught ReferenceError: secret (at <anonymous>:1:1)", "kind=ReferenceError at=<anonymous>:1 ",
	    "code of no script");
	check_console("Uncaught Error: z (at data:text/javascript,fetch('http://leak'):1:2)", "kind=Error at=data:1 ",
	    "a data: script");
	check_console("secret (at /usr/share/a.js:7:1)", "at=file:7 ", "a file's script");
}

/* The texts, whole for a script's run and with KL_LOG_TEXT=1 alone. */
static void
check_switch(void)
{
	static const char url[] = "https://u:p@h/?q#f";
	static const char text[] = "secret";
	char url_room[SHELL_LOG_URL_ROOM];
	char text_room[SHELL_LOG_TEXT_ROOM];

	/* Hidden by default. */
	check(!shell_log_shown(), "hidden by default");
	check(strcmp(shell_log_text(text_room, text), "<6>") == 0, "a text by its length");
	check(strcmp(shell_log_text(text_room, NULL), "<0>") == 0, "no text");

	/* A script's run. */
	shell_log_open(1);
	check(shell_log_url(url_room, url) == url, "a script's run writes the URL");
	check(shell_log_origin(url_room, url) == url, "a script's run writes the location");
	check(shell_log_text(text_room, text) == text, "a script's run writes the text");

	/* The environment. */
	shell_log_open(0);
	check(!shell_log_shown(), "hidden again without a script");
	(void)setenv("KL_LOG_TEXT", "1", 1);
	check(shell_log_url(url_room, url) == url, "KL_LOG_TEXT=1 writes the URL");
	check(shell_log_text(text_room, text) == text, "KL_LOG_TEXT=1 writes the text");
	(void)setenv("KL_LOG_TEXT", "0", 1);
	check(!shell_log_shown(), "only the value 1 asks for the texts");
}

int
main(void)
{
	(void)unsetenv("KL_LOG_TEXT");
	check_urls();
	check_origins();
	check_consoles();
	check_switch();
	if (failures != 0U) {
		printf("browser shell log test: %u failures\n", failures);
		return 1;
	}
	printf("browser shell log test: 0 failures\n");
	return 0;
}
