/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of about:blank as the page of a view (libbrowser): an empty
 * page is shown however it is opened (the start page, a typed location, a
 * request for a window, a page's script, a reload, Back and Forward), with
 * its URL as it was given and as its title, and a page of another about: URL
 * is not opened, which leaves the page shown.  Back from a page a script went
 * to passes over the script's page unless the user touched that one, and
 * stops at it then, wherever the script went.
 *
 *   browser-about-blank-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-about-blank-host-test.sh,
 * which builds libbrowser first and passes it a directory for its pages and
 * data.  Prints one line per failed check and a summary.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How long a page's tasks may take, in milliseconds of its clock. */
#define SETTLE_MS	1000.0

/* What went wrong so far, and of how many checks. */
static unsigned checks;
static unsigned failures;

/* The error of the last load that failed (the load callback's), or 0. */
static int load_error;

static void check(int condition, const char *what, const char *detail);
static void check_shown(struct browser_view *view, const char *url, const char *title, const char *what);
static void loaded(void *context, struct browser_view *view, enum browser_load_state state, const char *location, int error, const char *reason);
static int write_page(const char *directory, const char *name, const char *script);
static void script_goes(struct browser_view *view, const char *directory, const char *script, const char *url, const char *title);
static void click_goes(struct browser_view *view, const char *directory, const char *to, const char *shown);
static int ends_with(const char *text, const char *end);

int
main(
	int argc,
	char **argv)
{
	static const char *const refused[] = { "about:foo", "about:blank/x", "about:", "about:srcdoc", "about://blank" };
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_open_request request;
	struct browser_fonts fonts;
	struct browser_view *view;
	char start[1024];
	size_t index;
	int error;

	/* The directory of the pages and the data. */
	if (argc < 2) {
		fprintf(stderr, "usage: browser-about-blank-host-test BUILD_DIR\n");
		return 2;
	}
	setenv("XDG_DATA_HOME", argv[1], 1);

	/* The threads the engine runs on, then the view. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.load = loaded;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = &options;
	options.width = 400;
	options.height = 300;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("FAIL: no view (%d)\n", error);
		return 2;
	}

	/* The start page, a location typed, and a request for a window. */
	error = browser_view_load(view, "about:blank");
	check(error == 0, "the start page opens", strerror(error));
	check_shown(view, "about:blank", "about:blank", "the start page");
	error = browser_view_follow(view, "ABOUT:blank?x#y");
	check(error == 0, "a typed location opens", strerror(error));
	check_shown(view, "about:blank?x#y", "about:blank?x#y", "a typed location");
	memset(&request, 0, sizeof(request));
	request.url = "about:blank";
	request.opener_origin = "null";
	error = browser_view_open(view, &request);
	check(error == 0, "a request for a window opens", strerror(error));
	check_shown(view, "about:blank", "about:blank", "a request for a window");

	/* A page's scripts, its link and its form. */
	script_goes(view, argv[1], "location.href = 'about:blank'", "about:blank", "about:blank");
	script_goes(view, argv[1], "location.replace('about:blank#z')", "about:blank#z", "about:blank#z");
	script_goes(view, argv[1], "document.links[0].click()", "about:blank?link", "about:blank?link");
	script_goes(view, argv[1], "document.forms[0].submit()", "about:blank?a=b", "about:blank?a=b");
	script_goes(view, argv[1], "open('about:blank', '_self')", "about:blank", "about:blank");

	/* A click that goes to it, to another page, or to a place of the page itself. */
	error = write_page(argv[1], "other.html", "");
	check(error == 0, "the other page", strerror(error));
	click_goes(view, argv[1], "about:blank", "about:blank");
	click_goes(view, argv[1], "about:blank?a=b", "about:blank?a=b");
	click_goes(view, argv[1], "other.html", "/other.html");
	click_goes(view, argv[1], "other.html#x", "/other.html#x");
	click_goes(view, argv[1], "other.html#x:~:text=link", "/other.html#x");
	click_goes(view, argv[1], "#x", "/click.html#x");
	click_goes(view, argv[1], "#x:~:text=link", "/click.html#x");

	/* Back over the untouched page whose script went to it, Forward to it, a reload, and Back to it from the page after it. */
	script_goes(view, argv[1], "document.forms[0].submit()", "about:blank?a=b", "about:blank?a=b");
	script_goes(view, argv[1], "open('about:blank', '_self')", "about:blank", "about:blank");
	error = browser_view_go(view, -1);
	check(error == 0, "Back from it", strerror(error));
	check_shown(view, "about:blank?a=b", "about:blank?a=b", "Back from it");
	error = browser_view_go(view, 1);
	check(error == 0, "Forward to it", strerror(error));
	check_shown(view, "about:blank", "about:blank", "Forward to it");
	error = browser_view_go(view, 0);
	check(error == 0, "a reload", strerror(error));
	check_shown(view, "about:blank", "about:blank", "a reload");
	error = write_page(argv[1], "start.html", "");
	snprintf(start, sizeof(start), "%s/start.html", argv[1]);
	if (error == 0)
		error = browser_view_load(view, start);
	check(error == 0, "a page after it", strerror(error));
	error = browser_view_go(view, -1);
	check(error == 0, "Back to it", strerror(error));
	check_shown(view, "about:blank", "about:blank", "Back to it");

	/* Another about: URL is no page: the one shown stays. */
	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		load_error = 0;
		error = browser_view_follow(view, refused[index]);
		check(error == EPROTONOSUPPORT && load_error == EPROTONOSUPPORT, refused[index], strerror(error));
		check_shown(view, "about:blank", "about:blank", refused[index]);
	}

	/* The summary. */
	browser_view_destroy(view);
	printf("%u checks, %u failures\n%s\n", checks, failures, failures == 0U ? "PASS" : "FAIL");
	return failures == 0U ? 0 : 1;
}

/* Counts a check, and says what failed. */
static void
check(
	int condition,
	const char *what,
	const char *detail)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s: %s\n", what, detail);
	}
}

/* Checks the URL, the title and the emptiness of the page shown. */
static void
check_shown(
	struct browser_view *view,
	const char *url,
	const char *title,
	const char *what)
{
	const char *shown;

	/* The location, and the title that stands for it. */
	shown = browser_view_url(view);
	check(shown != NULL && strcmp(shown, url) == 0, what, shown != NULL ? shown : "no URL");
	shown = browser_view_title(view);
	check(shown != NULL && strcmp(shown, title) == 0, what, shown != NULL ? shown : "no title");

	/* An empty body: the document is the view's height at most. */
	check(browser_view_document_height(view) <= 300.0, what, "the page is not empty");
}

/* The view's load callback: keeps why a load failed. */
static void
loaded(
	void *context,
	struct browser_view *view,
	enum browser_load_state state,
	const char *location,
	int error,
	const char *reason)
{
	(void)context;
	(void)view;
	(void)location;
	(void)reason;
	if (state == BROWSER_LOAD_FAILED)
		load_error = error;
}

/* Writes a page with a link and a form to about:blank whose script runs a moment after its load. */
static int
write_page(
	const char *directory,
	const char *name,
	const char *script)
{
	char path[1024];
	FILE *file;

	/* The file. */
	snprintf(path, sizeof(path), "%s/%s", directory, name);
	file = fopen(path, "w");
	if (file == NULL)
		return errno;
	fprintf(file, "<!DOCTYPE html><title>start</title><a href=\"about:blank?link\">link</a>"
	    "<form action=\"about:blank\"><input name=a value=b></form><div style=\"height:900px\"></div>"
	    "<script>onload = function () { setTimeout(function () { %s; }, 10); };</script>\n", script);
	if (fclose(file) != 0)
		return errno;
	return 0;
}

/* Opens a page whose script goes to about:blank, and checks the page shown. */
static void
script_goes(
	struct browser_view *view,
	const char *directory,
	const char *script,
	const char *url,
	const char *title)
{
	char path[1024];
	int error;

	/* The page; its script runs as its clock goes, and the program's round carries out where it goes. */
	error = write_page(directory, "script.html", script);
	snprintf(path, sizeof(path), "%s/script.html", directory);
	if (error == 0)
		error = browser_view_load(view, path);
	check(error == 0, script, strerror(error));
	(void)browser_view_settle(view, SETTLE_MS, 0U);
	browser_view_process(view);
	check_shown(view, url, title, script);
}

/* Opens a page that a click sends to a URL, clicks it, and checks the page shown and that Back goes to the page clicked. */
static void
click_goes(
	struct browser_view *view,
	const char *directory,
	const char *to,
	const char *shown)
{
	char script[256];
	char path[1024];
	const char *url;
	int error;

	/* The page, whose script waits for the click. */
	snprintf(script, sizeof(script), "onclick = function () { location.href = '%s'; }", to);
	error = write_page(directory, "click.html", script);
	snprintf(path, sizeof(path), "%s/click.html", directory);
	if (error == 0)
		error = browser_view_load(view, path);
	check(error == 0, to, strerror(error));
	(void)browser_view_settle(view, SETTLE_MS, 0U);

	/* The click, and where it goes. */
	(void)browser_view_pointer_move(view, 200.0F, 200.0F, 0U);
	(void)browser_view_pointer_button(view, 200.0F, 200.0F, 0, 1, 0U);
	(void)browser_view_pointer_button(view, 200.0F, 200.0F, 0, 0, 0U);
	(void)browser_view_settle(view, SETTLE_MS, 0U);
	browser_view_process(view);
	url = browser_view_url(view);
	check(url != NULL && ends_with(url, shown), to, url != NULL ? url : "no URL");

	/* Back to the page clicked, at its own URL. */
	error = browser_view_go(view, -1);
	check(error == 0, to, strerror(error));
	(void)browser_view_settle(view, SETTLE_MS, 0U);
	browser_view_process(view);
	url = browser_view_url(view);
	check(url != NULL && ends_with(url, "/click.html"), to, url != NULL ? url : "no URL");
}

/* Whether a text ends with another. */
static int
ends_with(
	const char *text,
	const char *end)
{
	size_t length;
	size_t tail;

	/* A shorter text has no such end. */
	length = strlen(text);
	tail = strlen(end);
	if (length < tail)
		return 0;
	return strcmp(text + length - tail, end) == 0;
}
