/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of an object URL opened in a new window (libbrowser): a
 * page's window.open or _blank link of a blob: URL asks the program for a
 * window (the open_window callback), which makes a view and opens the
 * request in it with browser_view_open, as a shell does.  A PDF, an image
 * and an HTML Blob are each shown (a build without the PDF viewer says it
 * cannot show the PDF, as for one from a server); the HTML one has the opener's origin and
 * referrer (none under noreferrer) and no opener, loads again, and is gone
 * back to.  A URL revoked just after its window was asked for still opens.  A document of another origin neither opens a Blob it was given
 * nor navigates the new view to it, and a window the program refuses keeps
 * no Blob.  One case runs both views on their own threads.
 *
 *   browser-view-blob-window-host-test BUILD_DIR BASE OTHER
 *
 * BASE and OTHER are the same server's pages as two origins (scheme, host
 * and port).  Run from the repository's root by tests/browser-view-blob-
 * window-host-test.sh, which builds libbrowser first, writes the pages and
 * runs the server.  Prints one line per failed check and a summary.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define LOG_SIZE	16384U
#define URL_SIZE	1024U
#define WAIT_MS		20000.0
#define QUIET_MS	1500.0

/* A view, its callbacks and what its console said. */
struct window {
	struct browser_view *view;
	struct browser_callbacks callbacks;
	char log[LOG_SIZE];
};

/* The request for a window the callback was given, copied. */
struct asked {
	int count;
	char url[URL_SIZE];
	char name[URL_SIZE];
	char referrer[URL_SIZE];
	char opener_origin[URL_SIZE];
	unsigned sandbox;
	int noopener;
};

static unsigned checks;
static unsigned failures;
static struct asked asked;
static int refuse;
static struct browser_fonts fonts;
static const char *base_url;
static const char *other_url;
static const char *said_case;

static void
check(int condition, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s: %s\n", said_case, what);
	}
}

static double
now_ms(void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec * 1000.0 + (double)time.tv_nsec / 1000000.0;
}

static void
console_said(void *context, struct browser_view *view, int level, const char *text, size_t length)
{
	struct window *window;
	size_t used;

	(void)view;
	(void)level;
	window = context;
	used = strlen(window->log);
	if (used + length + 2U < LOG_SIZE)
		snprintf(window->log + used, LOG_SIZE - used, "%.*s\n", (int)length, text);
}

static int
open_asked(void *context, struct browser_view *view, const struct browser_open_request *request)
{
	(void)context;
	(void)view;
	asked.count++;
	snprintf(asked.url, sizeof(asked.url), "%s", request->url);
	snprintf(asked.name, sizeof(asked.name), "%s", request->name != NULL ? request->name : "");
	snprintf(asked.referrer, sizeof(asked.referrer), "%s", request->referrer != NULL ? request->referrer : "");
	snprintf(asked.opener_origin, sizeof(asked.opener_origin), "%s", request->opener_origin != NULL ? request->opener_origin : "");
	asked.sandbox = request->sandbox;
	asked.noopener = request->noopener;
	return refuse ? EPERM : 0;
}

/* Makes a view of the default instance, with the callbacks of window. */
static int
make_window(struct window *window, int threading)
{
	struct browser_view_options options;

	memset(window, 0, sizeof(*window));
	window->callbacks.console = console_said;
	window->callbacks.open_window = open_asked;
	window->callbacks.context = window;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &window->callbacks;
	options.stack_base = __builtin_frame_address(0);
	options.width = 600;
	options.height = 400;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = threading;
	return browser_view_create(&options, &window->view);
}

/* Runs the view until the console holds text (NULL: for the whole time), 1 when it does. */
static int
run_until(struct window *window, const char *text, double limit_ms)
{
	double end;

	end = now_ms() + limit_ms;
	for (;;) {
		browser_view_process(window->view);
		(void)browser_view_settle(window->view, 100.0, BROWSER_SETTLE_LAYOUT);
		if (text != NULL && strstr(window->log, text) != NULL)
			return 1;
		if (now_ms() > end)
			return 0;
		usleep(5000);
	}
}

/* The count of a text in the console. */
static unsigned
said(const struct window *window, const char *text)
{
	const char *at;
	unsigned count;

	count = 0;
	for (at = strstr(window->log, text); at != NULL; at = strstr(at + 1, text))
		count++;
	return count;
}

static void
click(struct browser_view *view, float x, float y)
{
	(void)browser_view_pointer_move(view, x, y, 0);
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 1, 0);
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 0, 0);
}

/* Whether the view shows the URL. */
static int
shows(struct browser_view *view, const char *url)
{
	const char *shown;

	shown = browser_view_url(view);
	return shown != NULL && strcmp(shown, url) == 0;
}

/* Whether the view's DOM holds the text. */
static int
holds(struct browser_view *view, const char *text)
{
	char *dump;
	size_t length;
	int found;

	dump = NULL;
	length = 0;
	if (browser_view_dump(view, BROWSER_DUMP_DOM, &dump, &length) != 0)
		return 0;
	found = dump != NULL && strstr(dump, text) != NULL;
	if (getenv("BLOB_WINDOW_DUMP") != NULL && dump != NULL)
		fprintf(stderr, "%s\n", dump);
	browser_free(dump);
	return found;
}

/* Loads the case's page in the opener and clicks it; 1 when it asked for one window. */
static int
ask(struct window *opener, const char *what, int threading)
{
	char url[URL_SIZE];
	double end;

	said_case = what;
	memset(&asked, 0, sizeof(asked));
	if (make_window(opener, threading) != 0) {
		check(0, "opener: made");
		return 0;
	}
	snprintf(url, sizeof(url), "%s/index.html?%s", base_url, what);
	check(browser_view_load(opener->view, url) == 0, "opener: loads");
	check(run_until(opener, "READY", WAIT_MS), "opener: ready");
	click(opener->view, 50.0f, 30.0f);
	end = now_ms() + WAIT_MS;
	while (asked.count == 0 && now_ms() < end)
		(void)run_until(opener, NULL, 100.0);
	check(asked.count == 1, "one window is asked for");
	return asked.count == 1;
}

/* Opens what was asked in a new view, as a shell does; the browser_view_open's error. */
static int
open_window(struct window *window, int threading)
{
	struct browser_open_request request;

	if (make_window(window, threading) != 0)
		return ENOMEM;
	memset(&request, 0, sizeof(request));
	request.url = asked.url;
	request.name = asked.name;
	request.referrer = asked.referrer;
	request.opener_origin = asked.opener_origin;
	request.sandbox = asked.sandbox;
	request.noopener = asked.noopener;
	return browser_view_open(window->view, &request);
}

/* A PDF or an image: the new view shows it, and keeps it on a reload. */
static void
test_shown(const char *what, const char *element)
{
	static struct window opener;
	static struct window made;
	int error;

	if (!ask(&opener, what, BROWSER_THREADING_CALLER)) {
		browser_view_destroy(opener.view);
		return;
	}
	check(strncmp(asked.url, "blob:", 5U) == 0, "the URL asked is the object URL");
	error = open_window(&made, BROWSER_THREADING_CALLER);
	if (error == ENOTSUP && strstr(made.log, "of type application/pdf cannot be shown yet") != NULL) {
		printf("note: this build has no PDF viewer; the PDF Blob reached the new view\n");
		browser_view_destroy(made.view);
		browser_view_destroy(opener.view);
		return;
	}
	check(error == 0, "the new view opens it");
	(void)run_until(&made, NULL, QUIET_MS);
	check(shows(made.view, asked.url), "the new view is at the object URL");
	check(holds(made.view, element), "the new view shows the document");
	check(browser_view_go(made.view, 0) == 0, "it loads again");
	(void)run_until(&made, NULL, QUIET_MS);
	check(holds(made.view, element), "the document is shown after the reload");
	browser_view_destroy(made.view);
	browser_view_destroy(opener.view);
}

/* An HTML Blob: what its document sees, the reload, the step back, and who else reaches it. */
static void
test_html(void)
{
	static struct window opener;
	static struct window made;
	char want[URL_SIZE * 2U];
	char url[URL_SIZE * 2U];
	char escaped[URL_SIZE];
	size_t i;
	size_t used;

	if (!ask(&opener, "html", BROWSER_THREADING_CALLER)) {
		browser_view_destroy(opener.view);
		return;
	}
	check(asked.noopener == 1, "no opener");
	check(open_window(&made, BROWSER_THREADING_CALLER) == 0, "the new view opens it");
	snprintf(want, sizeof(want), "RAN %s %s/index.html?html true", base_url, base_url);
	check(run_until(&made, want, WAIT_MS), "the document runs with the opener's origin and referrer and no opener");
	check(shows(made.view, asked.url), "the new view is at the object URL");

	/* A reload, and a step back to it. */
	check(browser_view_go(made.view, 0) == 0, "it loads again");
	(void)run_until(&made, NULL, QUIET_MS);
	check(said(&made, want) == 2U, "the reload runs it again");
	snprintf(url, sizeof(url), "%s/plain.html", base_url);
	check(browser_view_load(made.view, url) == 0, "another page loads");
	check(run_until(&made, "PLAIN", WAIT_MS), "the other page is shown");
	check(browser_view_go(made.view, -1) == 0, "it goes back");
	(void)run_until(&made, NULL, QUIET_MS);
	check(shows(made.view, asked.url) && holds(made.view, "BLOBDOC"), "the step back shows the document");

	/* A page of the Blob's origin reaches it; one of another origin does not. */
	used = 0;
	for (i = 0; asked.url[i] != '\0' && used + 4U < sizeof(escaped); i++) {
		if (asked.url[i] == ':' || asked.url[i] == '/')
			used += (size_t)snprintf(escaped + used, sizeof(escaped) - used, "%%%02X", (unsigned char)asked.url[i]);
		else
			escaped[used++] = asked.url[i];
	}
	escaped[used] = '\0';
	made.log[0] = '\0';
	snprintf(url, sizeof(url), "%s/go.html?%s", other_url, escaped);
	check(browser_view_load(made.view, url) == 0, "another origin's page loads");
	check(run_until(&made, "GOING", WAIT_MS), "it asks for the object URL");
	(void)run_until(&made, NULL, QUIET_MS);
	check(said(&made, "RAN ") == 0U && shows(made.view, url), "another origin's page does not reach it");
	snprintf(url, sizeof(url), "%s/go.html?%s", base_url, escaped);
	check(browser_view_load(made.view, url) == 0, "the origin's page loads");
	check(run_until(&made, "RAN ", WAIT_MS), "the origin's page reaches it");
	browser_view_destroy(made.view);
	browser_view_destroy(opener.view);
}

/* window.open with noreferrer, a _blank link, and either with its URL revoked at once: each runs in the new view. */
static void
test_ran(const char *what, int referred)
{
	static struct window opener;
	static struct window made;
	char want[URL_SIZE * 2U];

	if (!ask(&opener, what, BROWSER_THREADING_CALLER)) {
		browser_view_destroy(opener.view);
		return;
	}
	check(open_window(&made, BROWSER_THREADING_CALLER) == 0, "the new view opens it");
	if (referred)
		snprintf(want, sizeof(want), "RAN %s %s/index.html?%s true", base_url, base_url, what);
	else
		snprintf(want, sizeof(want), "RAN %s  true", base_url);
	check(run_until(&made, want, WAIT_MS), "the document runs as it should");
	browser_view_destroy(made.view);
	browser_view_destroy(opener.view);
}

/* A window the program refuses keeps no Blob: a later open of its URL finds none. */
static void
test_refused(void)
{
	static struct window opener;
	static struct window made;

	refuse = 1;
	if (!ask(&opener, "refused", BROWSER_THREADING_CALLER)) {
		refuse = 0;
		browser_view_destroy(opener.view);
		return;
	}
	refuse = 0;
	(void)run_until(&opener, NULL, 200.0);
	check(open_window(&made, BROWSER_THREADING_CALLER) != 0, "no Blob is left for it");
	browser_view_destroy(made.view);
	browser_view_destroy(opener.view);
}

/* A frame of another origin given the object URL opens no window with it. */
static void
test_given(void)
{
	static struct window opener;
	char url[URL_SIZE];

	said_case = "given";
	memset(&asked, 0, sizeof(asked));
	if (make_window(&opener, BROWSER_THREADING_CALLER) != 0) {
		check(0, "opener: made");
		return;
	}
	snprintf(url, sizeof(url), "%s/index.html?given", base_url);
	check(browser_view_load(opener.view, url) == 0, "opener: loads");
	check(run_until(&opener, "GOT blob:", WAIT_MS), "the frame is given the URL");
	click(opener.view, 50.0f, 30.0f);
	check(run_until(&opener, "Not allowed to load local resource: blob:", WAIT_MS), "the console says it may not");
	(void)run_until(&opener, NULL, 300.0);
	check(asked.count == 0, "no window is asked for");
	browser_view_destroy(opener.view);
}

/* The HTML case with each view on its own threads, as the shell makes them. */
static void
test_own(void)
{
	static struct window opener;
	static struct window made;
	char want[URL_SIZE * 2U];

	if (!ask(&opener, "own", BROWSER_THREADING_OWN)) {
		browser_view_destroy(opener.view);
		return;
	}
	check(open_window(&made, BROWSER_THREADING_OWN) == 0, "the new view opens it");
	snprintf(want, sizeof(want), "RAN %s %s/index.html?own true", base_url, base_url);
	check(run_until(&made, want, WAIT_MS), "the document runs");
	browser_view_destroy(made.view);
	browser_view_destroy(opener.view);
}

int
main(int argc, char **argv)
{
	int error;

	if (argc < 4) {
		fprintf(stderr, "usage: browser-view-blob-window-host-test BUILD_DIR BASE OTHER\n");
		return 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	setenv("XDG_DATA_HOME", argv[1], 1);
	base_url = argv[2];
	other_url = argv[3];
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	test_shown("pdf", "pdf-pages");
	test_shown("image", "img");
	test_html();
	test_ran("noreferrer", 0);
	test_ran("link", 1);
	test_ran("departed", 1);
	test_ran("pressed", 1);
	test_refused();
	test_given();
	test_own();

	printf("browser-view-blob-window-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
