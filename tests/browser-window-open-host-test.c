/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the window a page's script is handed by window.open()
 * (libbrowser): sign-ins by a popup as published libraries write them, when a
 * window opens and when one opened under a name is used again, frames,
 * cross-origin opener policies, what may be read of a window of another origin,
 * a sandboxed page, a program that cannot make the window, and the address a
 * window left with pushState.
 *
 *   browser-window-open-host-test [old]
 *
 * With "old", only what a page sees when its windows are not handed to it
 * (BROWSER_POPUP_OPENER=0).  The program plays the shell: its open_window
 * callback makes a view for each request, its close_window destroys one.  The
 * pages are tests/browser-window-open-pages/, from the test's own server on two
 * ports of the loopback (two origins).  Each page tells what it sees on the
 * console after "L ".  Run from the repository's root by
 * tests/browser-window-open-host-test.sh.  Prints one line per check that
 * failed and a summary.
 */

#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <browser/browser.h>

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* How long one step may take, and how long the test waits for nothing more to come, in milliseconds. */
#define STEP_MS		20000
#define SETTLE_MS	200

/* The views one case may have, the bytes of the lines of one view and of a URL. */
#define VIEWS		16U
#define LOG		16384U
#define URL		1024U

/* The requests the server counts, by path and query. */
#define PATHS		128U
#define PATH_BYTES	512U

/* One view under test: the lines its page told, and what its callbacks saw. */
struct probe {
	struct browser_view *view;
	unsigned committed;
	int wants_close;
	char log[LOG];
};

/* What one request for a window asked. */
struct request_seen {
	int noopener;
	int reaches;
	unsigned sandbox;
	char name[64];
	char referrer[URL];
};

/* What went wrong so far, and of how many checks. */
static unsigned checks;
static unsigned failures;

/* The instance every view of the test belongs to. */
static struct browser_instance *instance;

/* The views of the case under way: the first is the person's, the others those its pages opened. */
static struct probe *probes[VIEWS];
static unsigned probe_count;

/* The requests for a window of the case under way, and whether the program refuses them. */
static struct request_seen requests[VIEWS];
static unsigned request_count;
static int refuse;

/* The two ports of the server (one per origin), its listeners, and what it counted, under their lock. */
static unsigned short ports[2];
static int listeners[2];
static pthread_mutex_t server_lock = PTHREAD_MUTEX_INITIALIZER;
static char path_names[PATHS][PATH_BYTES];
static unsigned path_counts[PATHS];
static unsigned forms_posted;

static void check(int condition, const char *what, const char *detail);
static int64_t now_ms(void);
static void sleep_ms(int ms);
static void pump_all(int ms);
static struct probe *view_make(const struct browser_open_request *request, struct browser_view *source);
static void view_gone(struct probe *probe);
static void views_gone(void);
static void committed(void *context, struct browser_view *view);
static void close_window(void *context, struct browser_view *view);
static int open_window(void *context, struct browser_view *view, const struct browser_open_request *request);
static void console(void *context, struct browser_view *view, int level, const char *text, size_t length);
static struct probe *page_shown(const char *path);
static void click(struct probe *probe);
static void wait_line(struct probe *probe, const char *line);
static void expect_log(struct probe *probe, const char *expected, const char *what);
static void expect_requests(unsigned count, const char *what);
static void expect_url(struct probe *probe, const char *end, const char *what);
static void origin_of(char *origin, size_t size, unsigned which);
static void escape(char *out, size_t size, const char *text);
static int server_start(void);
static void *server_accept(void *argument);
static void *server_answer(void *argument);
static void server_count(const char *path);
static unsigned server_seen(const char *path);
static int query_value(const char *path, const char *name, char *value, size_t size);
static void test_sign_in(const char *which, const char *told);
static void test_opening(int reaches);
static void test_named(void);
static void test_reuse(void);
static void test_link(void);
static void test_frame_name(void);
static void test_from_frame(void);
static void test_opener_leaves(void);
static void test_policy(const char *opener_policy, const char *hops, unsigned final_origin, const char *final_policy, int parts,
    const char *what);
static void test_policies(void);
static void test_refused(void);
static void test_visible(void);
static void test_pushed(void);
static void test_sandbox(const char *flags, int opens, int sandboxed, const char *what);
static void test_write(void);
static void test_old_named(void);
static void test_window_names(void);
static void test_tab_name(void);
static void test_opener_tab_name(void);
static void test_popup_names(void);
static void name_url(char *out, size_t size, unsigned which, const char *tag, const char *extra, const char *to);
static void named_popup(const char *name, const char *features, const char *script, const char *first, const char *expected,
    unsigned clicks, const char *what);
static void tab_step(struct probe *probe, char *told, size_t size, const char *line, const char *what);

int
main(
	int argc,
	char **argv)
{
	struct browser_instance_options options;
	int old;
	int error;

	/* A reply written to a connection the other side closed is an error of the write, not a signal. */
	signal(SIGPIPE, SIG_IGN);

	/* The threads the engine runs on, the server and one instance for every view. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	error = server_start();
	if (error != 0) {
		printf("FAIL: no server (%d)\n", error);
		return 2;
	}
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	error = browser_instance_create(&options, &instance);
	if (error != 0) {
		printf("FAIL: no instance (%d)\n", error);
		return 2;
	}

	/* The pages whose windows are not handed to them, else every case. */
	old = argc > 1 && strcmp(argv[1], "old") == 0;
	if (old) {
		test_opening(0);
		test_old_named();
		test_from_frame();
		goto done;
	}
	test_sign_in("blank",
	    "case blank\n"
	    "blank: closed=false href=about:blank hash= opener=true title=SecurityError\n"
	    "assign: undefined\n"
	    "threw before: true\n"
	    "poll: closed=false href=http://127.0.0.1/back.html?none#code=abc&state=s1 hash=#code=abc&state=s1\n"
	    "close: undefined then closed=true\n"
	    "later closed=true\n");
	test_sign_in("empty",
	    "case empty\n"
	    "message from http://localhost source===w true data={\"type\":\"authorization_response\",\"response\":{\"code\":\"abc\"}} ports=0\n"
	    "done by message\n"
	    "close: undefined then closed=true\n"
	    "later closed=true\n");
	test_sign_in("replace",
	    "case replace\n"
	    "message from http://127.0.0.1 source===w true data={\"url\":\"?tell=post&code=abc opener=true name= length=2\"} ports=0\n"
	    "done by message\n"
	    "close: undefined then closed=true\n"
	    "later closed=true\n");
	test_sign_in("string",
	    "case string\n"
	    "message from http://localhost source===w true data=\"{\\\"params\\\":{\\\"type\\\":\\\"authResult\\\",\\\"authResult\\\":{\\\"code\\\":\\\"abc\\\"}}}\" ports=0\n"
	    "done by message\n"
	    "close: undefined then closed=true\n"
	    "later closed=true\n");
	test_sign_in("button",
	    "case button\n"
	    "message from http://localhost source===w true data={\"type\":\"ready\"} ports=0\n"
	    "port: {\"credential\":\"abc\",\"nonce\":\"n1\",\"name\":\"account_picker_1\"}\n"
	    "close: undefined then closed=true\n"
	    "later closed=true\n");
	test_sign_in("form",
	    "case form\n"
	    "message from http://localhost source===w true data={\"type\":\"authorization_response\",\"response\":{\"code\":\"abc\"}} ports=0\n"
	    "done by message\n"
	    "close: undefined then closed=true\n"
	    "later closed=true\n");
	check(forms_posted == 1U, "the form's body reaches the window's page", "no POST with its body");
	test_sign_in("closes",
	    "case closes\n"
	    "poll: closed\n");
	test_opening(1);
	test_named();
	test_reuse();
	test_link();
	test_frame_name();
	test_from_frame();
	test_opener_leaves();
	test_policies();
	test_refused();
	test_visible();
	test_pushed();
	test_sandbox("allow-scripts", 0, 0, "a sandbox without popups opens nothing");
	test_sandbox("allow-scripts+allow-popups", 1, 1, "a sandbox with popups opens a sandboxed window");
	test_sandbox("allow-scripts+allow-popups+allow-popups-to-escape-sandbox", 1, 0, "an escaping popup is not sandboxed");
	test_write();
	test_window_names();

	/* The instance ends once its views are gone. */
done:
	views_gone();
	error = browser_instance_destroy(instance);
	check(error == 0, "the instance ends", "a view is left");

	/* The summary. */
	printf("%u of %u checks failed\n", failures, checks);
	if (failures != 0U) {
		printf("browser-window-open-host-test: FAIL\n");
		return 1;
	}
	printf("browser-window-open-host-test: PASS\n");
	return 0;
}

/* Records one check and prints it when it failed. */
static void
check(
	int condition,
	const char *what,
	const char *detail)
{
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL: %s (%s)\n", what, detail);
	fflush(stdout);
}

/* Reports the time of a clock that only goes on, in milliseconds. */
static int64_t
now_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000LL + (int64_t)(now.tv_nsec / 1000000L);
}

/* Sleeps for ms milliseconds. */
static void
sleep_ms(
	int ms)
{
	struct timespec delay;

	delay.tv_sec = ms / 1000;
	delay.tv_nsec = (long)(ms % 1000) * 1000000L;
	nanosleep(&delay, NULL);
}

/* Processes every view for ms milliseconds, destroying those whose pages asked to close. */
static void
pump_all(
	int ms)
{
	int64_t end;
	unsigned index;

	end = now_ms() + ms;
	do {
		for (index = 0; index < probe_count; index++) {
			if (probes[index]->view != NULL)
				browser_view_process(probes[index]->view);
		}
		for (index = 0; index < probe_count; index++) {
			if (probes[index]->view != NULL && probes[index]->wants_close)
				view_gone(probes[index]);
		}
		sleep_ms(1);
	} while (now_ms() < end);
}

/* Makes a view of its own threads: the person's (request NULL), or the one of a page's request, asked by source. */
static struct probe *
view_make(
	const struct browser_open_request *request,
	struct browser_view *source)
{
	static const struct browser_fonts fonts = {
		"userland/desktop/fonts/mahora/Mahora-Regular.ttf",
		"userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf",
		"userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf",
		"userland/desktop/fonts/mahora/Mahora-Bold.ttf",
		"userland/desktop/fonts/mahora/Mahora-Mono.ttf"
	};
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct probe *probe;
	int error;

	/* The record. */
	probe = calloc(1, sizeof(*probe));
	if (probe == NULL || probe_count == VIEWS) {
		printf("FAIL: no room for a view\n");
		exit(2);
	}

	/* The callbacks, which tell this probe. */
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.committed = committed;
	callbacks.close_window = close_window;
	callbacks.open_window = open_window;
	callbacks.console = console;
	callbacks.context = probe;

	/* The view, as the request asks for it. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.instance = instance;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = PORTABLE_FRAME_ADDRESS();
	options.width = 480U;
	options.height = 360U;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = BROWSER_THREADING_OWN;
	if (request != NULL) {
		options.window_number = request->window_number;
		options.window_name = request->name;
		options.sandbox = request->sandbox;
		if (!request->noopener) {
			options.session_source = source;
			options.session_origin = request->opener_origin;
		}
	}
	error = browser_view_create(&options, &probe->view);
	if (error != 0) {
		printf("FAIL: no view (%d)\n", error);
		exit(2);
	}
	probes[probe_count] = probe;
	probe_count++;
	return probe;
}

/* Destroys a view; its record stays, with its lines. */
static void
view_gone(
	struct probe *probe)
{
	if (probe->view == NULL)
		return;
	browser_view_destroy(probe->view);
	probe->view = NULL;
}

/* Ends a case: every view goes, and the requests are forgotten. */
static void
views_gone(void)
{
	unsigned index;

	for (index = probe_count; index != 0U; index--) {
		view_gone(probes[index - 1U]);
		free(probes[index - 1U]);
	}
	probe_count = 0U;
	request_count = 0U;
	refuse = 0;
}

/* Counts the pages shown in a view. */
static void
committed(
	void *context,
	struct browser_view *view)
{
	struct probe *probe;

	(void)view;
	probe = context;
	probe->committed++;
}

/* The program's close_window: the view goes at the next round of the loop. */
static void
close_window(
	void *context,
	struct browser_view *view)
{
	struct probe *probe;

	(void)view;
	probe = context;
	probe->wants_close = 1;
}

/* The program's open_window: a view of the request, as the shell makes one; refused when the case says so. */
static int
open_window(
	void *context,
	struct browser_view *view,
	const struct browser_open_request *request)
{
	struct request_seen *seen;
	struct probe *probe;
	int error;

	(void)context;

	/* What was asked. */
	if (request_count == VIEWS) {
		printf("FAIL: too many requests\n");
		exit(2);
	}
	seen = &requests[request_count];
	request_count++;
	memset(seen, 0, sizeof(*seen));
	seen->noopener = request->noopener;
	seen->reaches = request->window_number != 0U;
	seen->sandbox = request->sandbox;
	snprintf(seen->name, sizeof(seen->name), "%s", request->name != NULL ? request->name : "");
	snprintf(seen->referrer, sizeof(seen->referrer), "%s", request->referrer != NULL ? request->referrer : "");

	/* A program that cannot make the window. */
	if (refuse)
		return ENOSPC;

	/* The window, and the request loaded in it. */
	probe = view_make(request, view);
	error = browser_view_open(probe->view, request);
	check(error == 0, "a request opens in its view", strerror(error));
	return 0;
}

/* Keeps what a page told after "L ". */
static void
console(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	struct probe *probe;
	size_t used;

	(void)view;
	(void)level;
	probe = context;
	if (length < 2U || strncmp(text, "L ", 2U) != 0)
		return;
	used = strlen(probe->log);
	if (used + length >= LOG)
		return;
	snprintf(probe->log + used, LOG - used, "%.*s\n", (int)(length - 2U), text + 2U);
}

/* A new case's first view showing a page of the first origin (path from "/"). */
static struct probe *
page_shown(
	const char *path)
{
	struct probe *probe;
	char origin[64];
	char url[URL];
	int64_t end;
	int error;

	views_gone();
	probe = view_make(NULL, NULL);
	origin_of(origin, sizeof(origin), 0U);
	snprintf(url, sizeof(url), "%s%s", origin, path);
	error = browser_view_load(probe->view, url);
	check(error == 0, "a page loads", strerror(error));

	/* Waits for the page to be shown, then for its first round. */
	end = now_ms() + STEP_MS;
	while (probe->committed == 0U && now_ms() < end)
		pump_all(2);
	check(probe->committed != 0U, "a page is shown", url);
	pump_all(SETTLE_MS);
	return probe;
}

/* The person's click in a view. */
static void
click(
	struct probe *probe)
{
	if (probe->view == NULL) {
		check(0, "a click is given to a view", "it is gone");
		return;
	}
	(void)browser_view_pointer_move(probe->view, 200.0F, 200.0F, 0U);
	(void)browser_view_pointer_button(probe->view, 200.0F, 200.0F, 0, 1, 0U);
	(void)browser_view_pointer_button(probe->view, 200.0F, 200.0F, 0, 0, 0U);
	pump_all(SETTLE_MS);
}

/* Waits until a view's page told a line. */
static void
wait_line(
	struct probe *probe,
	const char *line)
{
	int64_t end;

	end = now_ms() + STEP_MS;
	while (strstr(probe->log, line) == NULL && now_ms() < end)
		pump_all(5);
	check(strstr(probe->log, line) != NULL, "a line is told", line);
}

/* Waits until a view's page told as much as expected, then a little more, and checks it told exactly that. */
static void
expect_log(
	struct probe *probe,
	const char *expected,
	const char *what)
{
	static char detail[LOG * 2U + 64U];
	int64_t end;

	end = now_ms() + STEP_MS;
	while (strlen(probe->log) < strlen(expected) && now_ms() < end)
		pump_all(5);
	pump_all(SETTLE_MS);
	snprintf(detail, sizeof(detail), "told:\n%snot:\n%s", probe->log, expected);
	check(strcmp(probe->log, expected) == 0, what, detail);
}

/* Checks how many windows were asked for. */
static void
expect_requests(
	unsigned count,
	const char *what)
{
	char detail[64];

	snprintf(detail, sizeof(detail), "%u requests, not %u", request_count, count);
	check(request_count == count, what, detail);
}

/* Waits until a view's address ends as expected. */
static void
expect_url(
	struct probe *probe,
	const char *end,
	const char *what)
{
	const char *url;
	int64_t until;
	size_t length;
	size_t wanted;
	int held;

	wanted = strlen(end);
	held = 0;
	url = NULL;
	until = now_ms() + STEP_MS;
	while (!held && probe->view != NULL && now_ms() < until) {
		pump_all(5);
		if (probe->view == NULL)
			break;
		url = browser_view_url(probe->view);
		length = url != NULL ? strlen(url) : 0U;
		held = length >= wanted && strcmp(url + length - wanted, end) == 0;
	}
	check(held, what, url != NULL ? url : "no view");
}

/* The text of the server's origin 0 or 1: two names of the loopback on two ports. */
static void
origin_of(
	char *origin,
	size_t size,
	unsigned which)
{
	snprintf(origin, size, "http://%s:%u", which == 0U ? "127.0.0.1" : "localhost", (unsigned)ports[which]);
}

/* A query's value, percent-encoded. */
static void
escape(
	char *out,
	size_t size,
	const char *text)
{
	static const char digits[] = "0123456789ABCDEF";
	size_t used;
	unsigned char byte;

	used = 0U;
	for (; *text != '\0' && used + 4U < size; text++) {
		byte = (unsigned char)*text;
		if (strchr("-._~", byte) != NULL || (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z')) {
			out[used++] = (char)byte;
			continue;
		}
		out[used++] = '%';
		out[used++] = digits[byte >> 4];
		out[used++] = digits[byte & 15U];
	}
	out[used] = '\0';
}

/* Starts the server on two ports of the loopback, each of which is an origin. */
static int
server_start(void)
{
	struct sockaddr_in address;
	socklen_t size;
	pthread_t thread;
	unsigned index;
	int reuse;
	int error;

	/* One listener per origin. */
	for (index = 0; index < 2U; index++) {
		listeners[index] = socket(AF_INET, SOCK_STREAM, 0);
		if (listeners[index] < 0)
			return errno;
		reuse = 1;
		(void)setsockopt(listeners[index], SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
		memset(&address, 0, sizeof(address));
		address.sin_family = AF_INET;
		address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		if (bind(listeners[index], (struct sockaddr *)&address, sizeof(address)) != 0 || listen(listeners[index], 64) != 0)
			return errno;
		size = sizeof(address);
		if (getsockname(listeners[index], (struct sockaddr *)&address, &size) != 0)
			return errno;
		ports[index] = ntohs(address.sin_port);
		error = pthread_create(&thread, NULL, server_accept, &listeners[index]);
		if (error != 0)
			return error;
		(void)pthread_detach(thread);
	}
	return 0;
}

/* Takes the connections of one listener, each answered on a thread of its own. */
static void *
server_accept(
	void *argument)
{
	pthread_t thread;
	int listener;
	int client;
	int *taken;
	int error;

	listener = *(int *)argument;
	for (;;) {
		client = accept(listener, NULL, NULL);
		if (client < 0)
			return NULL;
		taken = malloc(sizeof(*taken));
		if (taken == NULL) {
			close(client);
			continue;
		}
		*taken = client;
		error = pthread_create(&thread, NULL, server_answer, taken);
		if (error != 0) {
			close(client);
			free(taken);
			continue;
		}
		(void)pthread_detach(thread);
	}
}

/*
 * Reads one request and writes its answer: a page of the pages' directory,
 * with the policies its query asks for (coop, sandbox), or for /go a redirect
 * to the query's u.
 */
static void *
server_answer(
	void *argument)
{
	static const char forbidden[] = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
	char request[8192];
	char path[PATH_BYTES];
	char name[PATH_BYTES];
	char file[PATH_BYTES + 64U];
	char value[PATH_BYTES];
	char policies[1024];
	char method[8];
	char body[16384];
	char reply[32768];
	const char *head_end;
	const char *length_line;
	FILE *stream;
	ssize_t got;
	size_t length;
	size_t sent;
	size_t wanted;
	size_t used;
	size_t index;
	int client;
	int written;
	int found;

	client = *(int *)argument;
	free(argument);

	/* The request's head, then as much of its body as it says. */
	length = 0;
	request[0] = '\0';
	while (strstr(request, "\r\n\r\n") == NULL && length < sizeof(request) - 1U) {
		got = read(client, request + length, sizeof(request) - 1U - length);
		if (got <= 0)
			break;
		length += (size_t)got;
		request[length] = '\0';
	}
	head_end = strstr(request, "\r\n\r\n");
	length_line = strstr(request, "Content-Length:");
	wanted = length_line != NULL ? (size_t)strtoul(length_line + 15, NULL, 10) : 0U;
	while (head_end != NULL && length - (size_t)(head_end + 4 - request) < wanted && length < sizeof(request) - 1U) {
		got = read(client, request + length, sizeof(request) - 1U - length);
		if (got <= 0)
			break;
		length += (size_t)got;
		request[length] = '\0';
	}
	method[0] = '\0';
	path[0] = '\0';
	(void)sscanf(request, "%7s %511s", method, path);
	server_count(path);
	if (strcmp(method, "POST") == 0 && head_end != NULL && strstr(head_end + 4, "code=1") != NULL) {
		pthread_mutex_lock(&server_lock);

		forms_posted++;

		pthread_mutex_unlock(&server_lock);
	}

	/* The policies the query asks for. */
	used = 0U;
	policies[0] = '\0';
	found = query_value(path, "coop", value, sizeof(value));
	if (found)
		used += (size_t)snprintf(policies, sizeof(policies), "Cross-Origin-Opener-Policy: %s\r\n", value);
	found = query_value(path, "sandbox", value, sizeof(value));
	if (found) {
		for (index = 0; value[index] != '\0'; index++) {
			if (value[index] == '+')
				value[index] = ' ';
		}
		(void)snprintf(policies + used, sizeof(policies) - used, "Content-Security-Policy: sandbox %s\r\n", value);
	}

	/* A redirect, or a page of the directory. */
	snprintf(name, sizeof(name), "%.*s", (int)strcspn(path, "?"), path);
	if (strcmp(name, "/go") == 0) {
		found = query_value(path, "u", value, sizeof(value));
		written = snprintf(reply, sizeof(reply),
		    "HTTP/1.1 302 Found\r\nLocation: %s\r\n%sContent-Length: 0\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",
		    found ? value : "/", policies);
	} else {
		snprintf(file, sizeof(file), "tests/browser-window-open-pages%s", name);
		stream = fopen(file, "rb");
		if (stream == NULL) {
			(void)!write(client, forbidden, sizeof(forbidden) - 1U);
			close(client);
			return NULL;
		}
		wanted = fread(body, 1, sizeof(body) - 1U, stream);
		fclose(stream);
		body[wanted] = '\0';
		written = snprintf(reply, sizeof(reply),
		    "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n%sContent-Length: %zu\r\nCache-Control: no-store\r\n"
		    "Connection: close\r\n\r\n%s", policies, strlen(body), body);
	}
	for (sent = 0; written > 0 && sent < (size_t)written; sent += (size_t)got) {
		got = write(client, reply + sent, (size_t)written - sent);
		if (got <= 0)
			break;
	}
	close(client);
	return NULL;
}

/* Counts a request of a path and query. */
static void
server_count(
	const char *path)
{
	unsigned index;

	pthread_mutex_lock(&server_lock);

	for (index = 0; index < PATHS; index++) {
		if (path_names[index][0] == '\0')
			snprintf(path_names[index], sizeof(path_names[index]), "%s", path);
		if (strcmp(path_names[index], path) == 0) {
			path_counts[index]++;
			break;
		}
	}

	pthread_mutex_unlock(&server_lock);
}

/* How many requests of a path and query came. */
static unsigned
server_seen(
	const char *path)
{
	unsigned index;
	unsigned count;

	count = 0U;
	pthread_mutex_lock(&server_lock);

	for (index = 0; index < PATHS; index++) {
		if (strcmp(path_names[index], path) == 0) {
			count = path_counts[index];
			break;
		}
	}

	pthread_mutex_unlock(&server_lock);
	return count;
}

/* A query's value of a path, percent-decoded: 1 when the path has it. */
static int
query_value(
	const char *path,
	const char *name,
	char *value,
	size_t size)
{
	const char *at;
	char digits[3];
	size_t length;
	size_t used;

	length = strlen(name);
	at = strchr(path, '?');
	while (at != NULL) {
		at++;
		if (strncmp(at, name, length) == 0 && at[length] == '=') {
			used = 0U;
			for (at += length + 1U; *at != '\0' && *at != '&' && used + 1U < size; at++) {
				if (*at == '%' && at[1] != '\0' && at[2] != '\0') {
					digits[0] = at[1];
					digits[1] = at[2];
					digits[2] = '\0';
					value[used++] = (char)strtoul(digits, NULL, 16);
					at += 2;
					continue;
				}
				value[used++] = *at;
			}
			value[used] = '\0';
			return 1;
		}
		at = strchr(at, '&');
	}
	return 0;
}

/* One sign-in by a popup: a click runs the case, and the page tells what happened. */
static void
test_sign_in(
	const char *which,
	const char *told)
{
	struct probe *a;
	char path[URL];
	char there[64];
	char idp[128];

	origin_of(there, sizeof(there), 1U);
	escape(idp, sizeof(idp), there);
	snprintf(path, sizeof(path), "/site.html?c=%s&idp=%s", which, idp);
	a = page_shown(path);
	click(a);
	expect_log(a, told, which);
	views_gone();
}

/* What opens and what is handed back: without a click, twice in one, with noopener or noreferrer, and a script URL. */
static void
test_opening(
	int reaches)
{
	struct probe *a;

	a = page_shown("/acts.html?s=open");
	expect_log(a, "load: true\n", "nothing opens without a click");
	expect_requests(0U, "no window is asked for without a click");

	click(a);
	wait_line(a, "two:");
	expect_requests(1U, "one click opens one window");
	check(requests[0].noopener == !reaches && requests[0].reaches == reaches, "the window is reached when it may be", "request 0");
	click(a);
	wait_line(a, "noopener:");
	click(a);
	wait_line(a, "noreferrer:");
	click(a);
	wait_line(a, "named:");
	click(a);
	wait_line(a, "script:");
	expect_log(a, reaches ?
	    "load: true\ntwo: object true\nnoopener: true\nnoreferrer: true\nnamed: true\nscript: true\n" :
	    "load: true\ntwo: null true\nnoopener: true\nnoreferrer: true\nnamed: true\nscript: true\n", "what open() hands back");
	expect_requests(4U, "noopener and noreferrer windows open, a script URL does not");
	check(requests[1].noopener && !requests[1].reaches, "a noopener window is not reached", "request 1");
	check(requests[2].noopener && !requests[2].reaches && requests[2].referrer[0] == '\0', "a noreferrer window has no referrer", "request 2");
	check(requests[3].noopener && !requests[3].reaches && strcmp(requests[3].name, "kept") == 0, "a named noopener window", "request 3");
	views_gone();
}

/* The same name uses the same window, without a new activation; an empty URL leaves it where it is. */
static void
test_named(void)
{
	struct probe *a;

	a = page_shown("/acts.html?s=named");
	click(a);
	wait_line(a, "first object");
	click(a);
	expect_log(a, "first object\nsame true\nempty true\nanother true\n", "a name uses its window again");
	expect_requests(2U, "one window for the name, and one more in the same click");
	if (probe_count > 1U)
		expect_url(probes[1], "/popup.html?p=2", "the named window moved, and an empty URL did not move it");
	views_gone();
}

/* A window closed is not used again. */
static void
test_reuse(void)
{
	struct probe *a;

	a = page_shown("/acts.html?s=reuse");
	click(a);
	wait_line(a, "first object");
	click(a);
	wait_line(a, "closed true");
	pump_all(SETTLE_MS);
	click(a);
	expect_log(a, "first object\nclosed true\nnew true\n", "a closed window's name opens a new one");
	expect_requests(2U, "two windows");
	views_gone();
}

/* A link whose target is the name moves the window; one asking for no opener opens a new one. */
static void
test_link(void)
{
	struct probe *a;

	a = page_shown("/acts.html?s=link");
	click(a);
	wait_line(a, "first object");
	click(a);
	wait_line(a, "clicked");
	if (probe_count > 1U)
		expect_url(probes[1], "/popup.html?p=4", "a link to the name moves its window");
	expect_requests(1U, "a link to the name opens none");
	click(a);
	expect_log(a, "first object\nclicked\nclicked\n", "the links");
	expect_requests(2U, "a noopener link to the name opens a window");
	check(requests[1].noopener && !requests[1].reaches, "a noopener link's window is not reached", "request 1");
	views_gone();
}

/* A frame of the name takes the URL before any window. */
static void
test_frame_name(void)
{
	struct probe *a;
	int64_t end;

	a = page_shown("/acts.html?s=frame");
	click(a);
	expect_log(a, "frame true\n", "a frame of the name");
	expect_requests(0U, "a frame of the name opens no window");
	end = now_ms() + STEP_MS;
	while (server_seen("/popup.html?p=6") == 0U && now_ms() < end)
		pump_all(5);
	check(server_seen("/popup.html?p=6") != 0U, "the frame is moved", "no request");
	views_gone();
}

/* A frame's window.open() opens as before: with no opener, and nothing under a name. */
static void
test_from_frame(void)
{
	struct probe *a;

	a = page_shown("/acts.html?s=child");
	pump_all(SETTLE_MS);
	click(a);
	expect_log(a, "child true\nnamed true\n", "a frame is handed no window");
	expect_requests(1U, "a frame opens one window");
	check(requests[0].noopener && !requests[0].reaches, "a frame's window is not reached", "request 0");
	views_gone();
}

/* The window keeps its opener when the opener's page goes on to another document. */
static void
test_opener_leaves(void)
{
	struct probe *a;
	unsigned before;
	int64_t end;

	a = page_shown("/acts.html?s=leave");
	click(a);
	wait_line(a, "first object");
	before = a->committed;
	click(a);
	end = now_ms() + STEP_MS;
	while (a->committed == before && now_ms() < end)
		pump_all(5);
	pump_all(SETTLE_MS);
	if (probe_count > 1U) {
		click(probes[1]);
		expect_log(probes[1], "opener closed=false\n", "the opener is there after it moved");
		wait_line(a, "got after true");
	}
	expect_requests(1U, "one window");
	views_gone();
}

/*
 * A window opened at a URL on the first origin's page under opener_policy,
 * through hops ("A:policy,B:policy", redirects, at most two), ending on a page
 * of final_origin with final_policy: whether the two stay connected.
 */
static void
test_policy(
	const char *opener_policy,
	const char *hops,
	unsigned final_origin,
	const char *final_policy,
	int parts,
	const char *what)
{
	struct probe *a;
	char path[URL * 3U];
	char url[URL * 2U];
	char next[URL * 2U];
	char value[URL * 2U];
	char origin[64];
	char hop_origin[2][64];
	char hop_policy[2][64];
	const char *at;
	unsigned count;
	unsigned index;
	size_t length;
	int written;

	/* The final page's URL. */
	origin_of(origin, sizeof(origin), final_origin);
	if (final_policy != NULL)
		snprintf(url, sizeof(url), "%s/post.html?coop=%s", origin, final_policy);
	else
		snprintf(url, sizeof(url), "%s/post.html", origin);

	/* The hops, read forwards and wrapped around it backwards. */
	count = 0U;
	for (at = hops; at != NULL && *at != '\0' && count < 2U; count++) {
		origin_of(hop_origin[count], sizeof(hop_origin[count]), *at == 'A' ? 0U : 1U);
		at += 2;
		length = strcspn(at, ",");
		snprintf(hop_policy[count], sizeof(hop_policy[count]), "%.*s", (int)length, at);
		at += length;
		if (*at == ',')
			at++;
	}
	for (index = count; index != 0U; index--) {
		escape(value, sizeof(value), url);
		if (hop_policy[index - 1U][0] != '\0')
			written = snprintf(next, sizeof(next), "%s/go?coop=%s&u=%s", hop_origin[index - 1U], hop_policy[index - 1U], value);
		else
			written = snprintf(next, sizeof(next), "%s/go?u=%s", hop_origin[index - 1U], value);
		check(written > 0 && (size_t)written < sizeof(next), "a hop's URL fits", what);
		snprintf(url, sizeof(url), "%s", next);
	}

	/* The opening page under its policy, and what it sees of the window. */
	escape(value, sizeof(value), url);
	if (opener_policy != NULL)
		snprintf(path, sizeof(path), "/acts.html?s=to&coop=%s&to=%s", opener_policy, value);
	else
		snprintf(path, sizeof(path), "/acts.html?s=to&to=%s", value);
	a = page_shown(path);
	click(a);
	wait_line(a, "closed ");
	expect_log(a, parts ? "open object\nclosed true\n" : "open object\nmessage hello true\nclosed false\n", what);
	views_gone();
}

/* The cross-origin opener policy, on the opening page, on the hops and on the page arrived at. */
static void
test_policies(void)
{
	/* Without a policy anywhere, and with one on the page arrived at. */
	test_policy(NULL, "B:,A:", 0U, NULL, 0, "no policy: the two stay connected");
	test_policy(NULL, "", 1U, "same-origin", 1, "a same-origin page parts");
	test_policy(NULL, "B:", 0U, NULL, 0, "a hop without a policy keeps");

	/* A hop with a policy parts, whichever it is. */
	test_policy(NULL, "B:same-origin", 0U, NULL, 1, "a same-origin hop parts");
	test_policy(NULL, "B:same-origin-allow-popups", 0U, NULL, 1, "a same-origin-allow-popups hop parts");
	test_policy(NULL, "B:noopener-allow-popups", 0U, NULL, 1, "a noopener-allow-popups hop parts");
	test_policy(NULL, "A:same-origin", 0U, NULL, 1, "a same-origin hop of the same origin parts");

	/* An opening page that lets its popups be. */
	test_policy("same-origin-allow-popups", "", 1U, NULL, 0, "allow-popups keeps a popup without a policy");
	test_policy("same-origin-allow-popups", "B:", 1U, NULL, 0, "allow-popups keeps through a hop without a policy");
	test_policy("same-origin-allow-popups", "B:same-origin", 1U, NULL, 1, "allow-popups: a same-origin hop parts");
	test_policy("same-origin-allow-popups", "B:same-origin-allow-popups", 1U, NULL, 1, "allow-popups: an allow-popups hop parts");
	test_policy("same-origin-allow-popups", "A:same-origin-allow-popups", 0U, "same-origin-allow-popups", 1,
	    "allow-popups: its own policy's hop parts");

	/* A same-origin opening page. */
	test_policy("same-origin", "", 1U, NULL, 1, "same-origin parts a popup without it");
	test_policy("same-origin", "A:same-origin", 0U, "same-origin", 1, "same-origin: its own policy's hop parts");
	test_policy("same-origin", "A:,B:", 0U, "same-origin", 1, "same-origin: hops without a policy part");
}

/* A program that cannot make the window: the object handed back is closed. */
static void
test_refused(void)
{
	struct probe *a;

	a = page_shown("/acts.html?s=refused");
	refuse = 1;
	click(a);
	expect_log(a, "got object\nclosed true\n", "a window the program did not make is closed");
	expect_requests(1U, "one request");
	views_gone();
}

/* What a window of another origin shows of itself, both ways. */
static void
test_visible(void)
{
	struct probe *a;
	char path[URL];
	char there[64];
	char url[128];
	char value[256];

	origin_of(there, sizeof(there), 1U);
	snprintf(url, sizeof(url), "%s/post.html", there);
	escape(value, sizeof(value), url);
	snprintf(path, sizeof(path), "/acts.html?s=visible&to=%s", value);
	a = page_shown(path);
	click(a);
	wait_line(a, "message hello true");
	click(a);
	expect_log(a,
	    "open object\nmessage hello true\n"
	    "allowed ok,ok,ok,ok,ok,ok,ok,ok,ok,ok,ok,ok,ok\n"
	    "barred SecurityError,SecurityError,SecurityError,SecurityError,SecurityError,SecurityError\n"
	    "href SecurityError\n"
	    "same true true true true\n", "a window of another origin from its opener");
	if (probe_count > 1U)
		expect_log(probes[1], "opener document SecurityError name SecurityError\n", "the opener of another origin from the window");
	views_gone();
}

/* A message sent right after pushState is taken with the sender's new address. */
static void
test_pushed(void)
{
	struct probe *a;

	a = page_shown("/acts.html?s=push");
	click(a);
	expect_log(a, "first object\nmoved ?pushed\n", "the sender's address at the message");
	views_gone();
}

/* A sandboxed page: nothing without allow-popups, else a window that keeps the sandbox unless it may escape. */
static void
test_sandbox(
	const char *flags,
	int opens,
	int sandboxed,
	const char *what)
{
	struct probe *a;
	char path[URL];

	snprintf(path, sizeof(path), "/acts.html?s=sandboxed&sandbox=%s", flags);
	a = page_shown(path);
	click(a);
	expect_log(a, opens ? "open object\n" : "open null\n", what);
	expect_requests(opens ? 1U : 0U, what);
	if (opens && request_count == 1U) {
		check(requests[0].reaches, what, "not reached");
		check((requests[0].sandbox != 0U) == sandboxed, what, "the sandbox of the window");
	}
	views_gone();
}

/* The document of an empty window of another view is not reached. */
static void
test_write(void)
{
	struct probe *a;

	a = page_shown("/acts.html?s=write");
	click(a);
	expect_log(a, "write SecurityError\n", "an empty window's document");
	views_gone();
}

/* With the windows not handed to pages, a named window is not opened. */
static void
test_old_named(void)
{
	struct probe *a;

	a = page_shown("/acts.html?s=named");
	click(a);
	expect_log(a, "first null\n", "a named window is handed to no page");
	expect_requests(0U, "a named window with an opener does not open");
	views_gone();
}

/* A window's name is its own: the documents that follow in it have it, until the rules of the standard take it. */
static void
test_window_names(void)
{
	test_popup_names();
	test_tab_name();
	test_opener_tab_name();
}

/*
 * A name page's URL on origin which (2: the first origin's host on the second
 * port, another origin of the same site), with extra query and the URL to go to.
 */
static void
name_url(
	char *out,
	size_t size,
	unsigned which,
	const char *tag,
	const char *extra,
	const char *to)
{
	char value[URL * 2U];
	char origin[64];

	if (which == 2U)
		snprintf(origin, sizeof(origin), "http://127.0.0.1:%u", (unsigned)ports[1]);
	else
		origin_of(origin, sizeof(origin), which);
	value[0] = '\0';
	if (to != NULL) {
		snprintf(value, sizeof(value), "&to=");
		escape(value + 4, sizeof(value) - 4U, to);
	}
	snprintf(out, size, "%s/name.html?t=%s%s%s", origin, tag, extra != NULL ? extra : "", value);
}

/* A window opened under a name by a page of the first origin, clicked clicks times: what its pages tell. */
static void
named_popup(
	const char *name,
	const char *features,
	const char *script,
	const char *first,
	const char *expected,
	unsigned clicks,
	const char *what)
{
	struct probe *a;
	char path[URL * 4U];
	char value[URL * 3U];
	int64_t end;
	unsigned lines;
	unsigned index;
	const char *at;

	escape(value, sizeof(value), first);
	snprintf(path, sizeof(path), "/acts.html?s=%s&name=%s&features=%s&to=%s", script, name, features, value);
	a = page_shown(path);
	click(a);
	wait_line(a, "first ");
	end = now_ms() + STEP_MS;
	while (probe_count < 2U && now_ms() < end)
		pump_all(5);
	check(probe_count == 2U, "a named window is made", what);
	if (probe_count < 2U) {
		views_gone();
		return;
	}

	/* One line per page, each click going on to the next. */
	for (index = 0; index < clicks + 1U; index++) {
		end = now_ms() + STEP_MS;
		lines = 0U;
		while (lines <= index && now_ms() < end) {
			pump_all(5);
			lines = 0U;
			for (at = probes[1]->log; (at = strchr(at, '\n')) != NULL; at++)
				lines++;
		}
		pump_all(SETTLE_MS);
		if (index < clicks)
			click(probes[1]);
	}
	expect_log(probes[1], expected, what);
	views_gone();
}

/* A window opened under a name keeps it across its documents, and loses it where the standard says. */
static void
test_popup_names(void)
{
	char last[URL];
	char middle[URL * 2U];
	char first[URL * 3U];

	/* A name its opener gave it, then one its own script gave it, kept by a window that has an opener across sites. */
	name_url(last, sizeof(last), 1U, "p3", NULL, NULL);
	name_url(middle, sizeof(middle), 0U, "p2", NULL, last);
	name_url(first, sizeof(first), 0U, "p1", "&set=changed", middle);
	named_popup("sign.z", "", "nameit", first, "p1 name=sign.z\np1 name=changed\np2 name=changed\np3 name=changed\n", 2U,
	    "a window with an opener keeps its name");

	/* The window opened blank under a name, then sent on. */
	name_url(last, sizeof(last), 1U, "y2", NULL, NULL);
	name_url(first, sizeof(first), 0U, "y1", NULL, last);
	named_popup("sign.y", "", "blankname", first, "y1 name=sign.y\ny2 name=sign.y\n", 1U, "a blank named window's name is kept");

	/* Without an opener: kept within a site, gone across sites. */
	name_url(last, sizeof(last), 1U, "n3", NULL, NULL);
	name_url(middle, sizeof(middle), 2U, "n2", NULL, last);
	name_url(first, sizeof(first), 0U, "n1", NULL, middle);
	named_popup("solo", "noopener", "nameit", first, "n1 name=solo\nn2 name=solo\nn3 name=\n", 2U,
	    "a window with no opener loses its name across sites");

	/* Parted from the others by a policy. */
	name_url(last, sizeof(last), 0U, "k2", "&coop=same-origin", NULL);
	name_url(first, sizeof(first), 0U, "k1", NULL, last);
	named_popup("sign.k", "", "nameit", first, "k1 name=sign.k\nk2 name=\n", 1U, "a window parted by a policy has no name");
}

/* Waits for a tab's next line and checks all it told so far. */
static void
tab_step(
	struct probe *probe,
	char *told,
	size_t size,
	const char *line,
	const char *what)
{
	size_t used;

	used = strlen(told);
	snprintf(told + used, size - used, "%s\n", line);
	expect_log(probe, told, what);
}

/* A tab of the person's: its name is kept within a site and by a reload, taken across sites, and each step keeps its own. */
static void
test_tab_name(void)
{
	struct probe *a;
	char told[1024];
	char url[URL];
	int error;

	a = page_shown("/name.html?t=a1&set=mine");
	told[0] = '\0';
	tab_step(a, told, sizeof(told), "a1 name=", "a new tab has no name");
	click(a);
	tab_step(a, told, sizeof(told), "a1 name=mine", "a page names its tab");

	name_url(url, sizeof(url), 2U, "a2", NULL, NULL);
	error = browser_view_load(a->view, url);
	check(error == 0, "a page loads", strerror(error));
	tab_step(a, told, sizeof(told), "a2 name=mine", "another origin of the site keeps the name");

	name_url(url, sizeof(url), 1U, "b1", NULL, NULL);
	error = browser_view_load(a->view, url);
	check(error == 0, "a page loads", strerror(error));
	tab_step(a, told, sizeof(told), "b1 name=", "another site takes the name");

	(void)browser_view_go(a->view, -1);
	tab_step(a, told, sizeof(told), "a2 name=mine", "back to a step gives its name");
	(void)browser_view_go(a->view, -1);
	tab_step(a, told, sizeof(told), "a1 name=mine", "back again gives that step's name");
	(void)browser_view_go(a->view, 2);
	tab_step(a, told, sizeof(told), "b1 name=", "forward gives that step's name");
	(void)browser_view_go(a->view, -1);
	tab_step(a, told, sizeof(told), "a2 name=mine", "back once more");
	(void)browser_view_go(a->view, 0);
	tab_step(a, told, sizeof(told), "a2 name=mine", "a reload keeps the name");
	views_gone();
}

/* A tab that opened a window keeps its name across sites. */
static void
test_opener_tab_name(void)
{
	struct probe *a;
	char told[256];
	char url[URL];
	int error;

	a = page_shown("/name.html?t=m1&set=mine&open=popup.html");
	told[0] = '\0';
	tab_step(a, told, sizeof(told), "m1 name=", "a new tab has no name");
	click(a);
	tab_step(a, told, sizeof(told), "m1 name=mine", "a page names its tab and opens a window");
	expect_requests(1U, "the tab opens a window");

	name_url(url, sizeof(url), 1U, "m2", NULL, NULL);
	error = browser_view_load(a->view, url);
	check(error == 0, "a page loads", strerror(error));
	tab_step(a, told, sizeof(told), "m2 name=mine", "a tab with a window of its own keeps the name");
	views_gone();
}
