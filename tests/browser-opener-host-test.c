/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for the top-level window opener registry (view/opener.h).
 *
 * Build modes:
 * - default: links only view/opener.c with base/vector.c, base/thread.c, and
 *   threads-posix.c to verify every public contract, state transition, limit,
 *   release ownership, and 8-thread concurrency under ASan and TSan.
 * - OPENER_TEST_ALLOC: wraps malloc/calloc/realloc through a deterministic
 *   one-shot fault injector to verify every allocation failure path.
 * - OPENER_TEST_INTERNALS: includes view/opener.c directly to inspect row
 *   counts, CLOSING transitions, and group-mismatch discarding in opener_take.
 * - OPENER_VIEW_TEST: links with the engine objects (with opener.c included
 *   here to read the rows) to check which page hears what the page of the
 *   window that opened it posts, what waits in its row, and what is dropped,
 *   through loads, stops, and going back, and to stress two
 *   own-thread views in one instance across 200 cycles each of navigation,
 *   back, stop, 204, a type with no viewer, a missing local file, and close,
 *   under ASan and TSan.
 */

#ifdef OPENER_VIEW_TEST

#include "view/opener.c"
#include "net/net.h"
#include "page/page.h"
#include "storage/instance.h"
#include "view/front.h"
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <browser/browser.h>

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* Iterations for each of the two-view lifecycle stress scenarios. */
#define VIEW_STRESS_CYCLES	200U

/* Maximum pending slow HTTP connections tracked by the single-thread poll server. */
#define VIEW_SERVER_PENDING_MAX	64U

/* Milliseconds a slow response waits before writing its body. */
#define VIEW_SERVER_DELAY_MS	30LL

/* Milliseconds a held response waits, long enough to act on the page while it is loading. */
#define VIEW_SERVER_HOLD_MS	1000LL

/* Room for one response the server builds. */
#define VIEW_SERVER_REPLY_MAX	1024U

/* Milliseconds the script of a page that is made busy runs unless a navigation ends it, as the text of a script holds it. */
#define VIEW_BUSY_MS		"3000"

/* Milliseconds a message heard a second time is waited for. */
#define VIEW_ECHO_MS		40

/*
 * What every page of the test does.  It tells each message it hears on the
 * console, with its own path.  A key opens a window and keeps it (o), posts
 * the next message of the page to that window (p), moves that window to
 * another page (n), or keeps the page's scripts busy from a timer (b), after
 * which the view's thread takes a navigation before what waits in its row.
 */
#define VIEW_PAGE_SCRIPT \
	"<script>var w=null,n=0;" \
	"onmessage=function(e){console.log('heard '+location.pathname+' '+e.data)};" \
	"onkeydown=function(e){" \
	"if(e.key=='o')w=open('/a.html');" \
	"if(e.key=='p')w.postMessage('m'+(++n),'*');" \
	"if(e.key=='n')w.location='/b.html?moved';" \
	"if(e.key=='b')setTimeout(function(){var t=Date.now()+" VIEW_BUSY_MS ";while(Date.now()<t);},0)}</script>"

/* Room for the request the server reads, and for the query of a /coop request. */
#define VIEW_SERVER_REQUEST_MAX	2048U
#define VIEW_SERVER_QUERY_MAX	256U

/* Most pages one case of the policy checks shows in turn. */
#define VIEW_COOP_PAGES_MAX	3U

/* Maximum wait for one navigation, stop, 204, or PDF step, in milliseconds. */
#define VIEW_STEP_TIMEOUT_MS	8000LL

/* Total check and failure counters for the view test run. */
static unsigned test_view_checks;
static unsigned test_view_failures;

/*
 * Per-view callback counters observed on the main thread during browser_view_process.
 */
struct test_view_probe {
	unsigned committed;
	unsigned started;
	unsigned stopped;
	unsigned failed;
	/* The number of the window a page asked for (0: none yet). */
	uint64_t opened;
	/* The messages the view's pages heard, and the last one with the path of the page that heard it. */
	unsigned heard;
	char last[128];
};

/*
 * One delayed HTTP response held by the test's single-thread loopback server.
 */
struct test_server_pending {
	int fd;
	int64_t ready_ms;
	const char *response;
	size_t length;
};

/*
 * State of the loopback HTTP server serving pages, 204s, slow responses, and broken PDFs.
 */
struct test_server {
	int listener;
	unsigned short port;
	int stop;
	struct wb_thread thread;
	struct test_server_pending pending[VIEW_SERVER_PENDING_MAX];
	size_t pending_count;
	/* The responses built at the start, with their lengths counted then. */
	char page_a[VIEW_SERVER_REPLY_MAX];
	char page_b[VIEW_SERVER_REPLY_MAX];
	char hold_sheet[VIEW_SERVER_REPLY_MAX];
	char hold_script[VIEW_SERVER_REPLY_MAX];
	char self_page[VIEW_SERVER_REPLY_MAX];
	char slow_js[VIEW_SERVER_REPLY_MAX];
	char held_css[VIEW_SERVER_REPLY_MAX];
	/* The /coop requests with r=A that came, and the 304 answers given. */
	int coop_asked;
	int coop_not_modified;
};

/* What the window registry holds of one row, read under its lock. */
struct test_view_row {
	int found;
	int held;
	int state;
	int has_nav;
	size_t posts;
	void *context;
	uint64_t number;
	uint64_t group;
	uint64_t creator;
	char url[256];
	char origin[OPENER_ORIGIN_MAX];
	char coming_url[256];
	char coming_origin[OPENER_ORIGIN_MAX];
};

/*
 * One case of the policy checks: the pages the second window shows one after
 * another, and whether the last of them keeps the window's number and group
 * ('K') or parts it from the first window ('C').
 */
struct test_coop_case {
	const char *name;
	const char *pages[VIEW_COOP_PAGES_MAX];
	char expect;
};

/*
 * The parcels the engine handed to the registry and the payloads released
 * after that, what the registry answered last, and the release of the
 * engine's own payloads (every one it sends has the same).
 */
static int test_view_made;
static int test_view_freed;
static int test_view_answer;
static void (*test_view_engine_release)(void *payload);

/* How many messages the page that sends has posted since it was loaded. */
static unsigned test_view_posted;

int __wrap_opener_post(struct view_openers *openers, void *context, uint64_t number, struct opener_parcel *parcel);
int __wrap_opener_send(struct view_openers *openers, void *context, uint64_t number, struct opener_parcel *parcel);

static void test_view_check(int passed, const char *name, const char *format, ...);
static size_t test_view_openers_count(struct view_openers *openers);
static int64_t test_view_now_ms(void);
static void test_view_sleep_ms(int ms);
static void test_view_wake(void *context);
static void test_view_committed(void *context, struct browser_view *view);
static void test_view_load(void *context, struct browser_view *view, enum browser_load_state state, const char *url, int error, const char *reason);
static int test_view_make(struct browser_instance *instance, struct test_view_probe *probe, struct browser_view **view);
static void test_view_pump_ms(struct browser_view *v0, struct browser_view *v1, int ms);
static int test_view_wait_committed(struct browser_view *view, struct test_view_probe *probe, unsigned target, struct browser_view *other);
static int test_view_wait_load_end(struct browser_view *view, struct test_view_probe *probe, unsigned stopped_before, unsigned failed_before, unsigned committed_before, struct browser_view *other);
static void test_server_write_all(int fd, const char *bytes, size_t length);
static void test_server_handle(struct test_server *server, int client);
static void test_server_run(void *argument);
static int test_server_start(struct test_server *server);
static void test_server_stop(struct test_server *server);
static void test_server_reply(char *reply, const char *type, const char *cache, const char *body);
static void test_view_row_at(struct view_openers *openers, size_t index, struct test_view_row *row);
static void test_view_console(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int test_view_open_window(void *context, struct browser_view *view, const struct browser_open_request *request);
static void test_view_count(struct opener_parcel *parcel);
static void test_view_release(void *payload);
static int test_view_released(void);
static int test_view_first(struct browser_view **views, struct test_view_probe *probes, unsigned short port, const char *path);
static int test_view_second(struct browser_instance *instance, struct browser_view **views, struct test_view_probe *probes);
static int test_view_send(struct browser_view **views, const char *key);
static int test_view_busy(struct browser_view **views);
static int test_view_send_waiting(struct view_openers *openers, struct browser_view **views);
static int test_view_hears(struct browser_view **views, struct test_view_probe *probes, unsigned before, const char *path);
static int test_view_sends_to(struct view_openers *openers, struct browser_view **views, struct test_view_probe *probes, const char *path);
static int test_view_wait_url(struct view_openers *openers, struct browser_view **views, const char *path);
static int test_view_wait_held(struct view_openers *openers, struct browser_view **views, int want);
static int test_view_wait_state(struct view_openers *openers, struct browser_view **views, int want);
static int test_view_go(struct browser_view *view, unsigned short port, const char *path);
static int test_view_go_commit(struct browser_view **views, struct test_view_probe *probes, unsigned short port, const char *path);
static void test_view_moved(struct view_openers *openers, const struct test_view_probe *probes, int passed, const char *name);
static void test_view_held_page(struct view_openers *openers, struct browser_view **views, struct test_view_probe *probes, unsigned short port, const char *page);
static void test_view_moves(struct browser_instance *instance, struct browser_view **views, struct test_view_probe *probes, unsigned short port);
static int test_view_make_fetching(struct browser_instance *instance, struct test_view_probe *probe, struct browser_view **view, int fetch, uint64_t number);
static void test_policy_header(const char *name, const char *headers, int secure, enum page_opener_policy expect);
static void test_policy_hop(const char *name, const char *headers, int expect);
static void test_policy_secure(const char *address, int expect);
static void test_policy_headers(void);
static void test_server_coop(struct test_server *server, int client, const char *request);
static int test_coop_step(struct view_openers *openers, struct browser_view **views, struct test_view_probe *probes, unsigned short port, const char *page);
static void test_coop_judge(struct view_openers *openers, struct browser_view **views, struct test_view_probe *probes, const char *name, char expect, const struct test_view_row *before, int shown);
static void test_coop_path(const char *url, char *path, size_t size);
static void test_coop_cases(struct browser_instance *instance, struct browser_view **views, struct test_view_probe *probes, unsigned short port);
static void test_coop_blank(struct browser_instance *instance, struct browser_view **views, struct test_view_probe *probes, unsigned short port, const char *name, const char *last, char expect);
static void test_coop_at_once(struct browser_instance *instance, unsigned short port);
static void test_view_policies(struct test_server *server, struct browser_instance *instance, struct browser_view **views, struct test_view_probe *probes);
static void test_view_addressed(struct view_openers *openers, const char *name, const char *url, const char *origin, int passed);
static void test_view_redirects(struct browser_instance *instance, struct browser_view **views, struct test_view_probe *probes, unsigned short port);

/* Counts active rows in the instance's window registry under its lock (test-only static helper). */
static size_t
test_view_openers_count(
	struct view_openers *openers)
{
	size_t count;

	wb_mutex_lock(&openers->lock);

	count = openers->windows.count;

	wb_mutex_unlock(&openers->lock);
	return count;
}

/* Records one check outcome and prints its line. */
static void
test_view_check(
	int passed,
	const char *name,
	const char *format,
	...)
{
	va_list arguments;

	test_view_checks++;
	if (!passed)
		test_view_failures++;
	printf("%s %s: ", passed ? "PASS" : "FAIL", name);
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	printf("\n");
	fflush(stdout);
}

/* Returns monotonic time in milliseconds. */
static int64_t
test_view_now_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000LL + (int64_t)(now.tv_nsec / 1000000L);
}

/* Sleeps for the requested number of milliseconds. */
static void
test_view_sleep_ms(
	int ms)
{
	struct timespec delay;

	delay.tv_sec = ms / 1000;
	delay.tv_nsec = (long)(ms % 1000) * 1000000L;
	nanosleep(&delay, NULL);
}

/* No-op wake callback; the main loop pumps browser_view_process directly. */
static void
test_view_wake(
	void *context)
{
	UNUSED_PARAMETER(context);
}

/* Records a committed page notification. */
static void
test_view_committed(
	void *context,
	struct browser_view *view)
{
	struct test_view_probe *probe;

	UNUSED_PARAMETER(view);
	probe = context;
	probe->committed++;
}

/* Records load lifecycle state notifications. */
static void
test_view_load(
	void *context,
	struct browser_view *view,
	enum browser_load_state state,
	const char *url,
	int error,
	const char *reason)
{
	struct test_view_probe *probe;

	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(url);
	UNUSED_PARAMETER(error);
	UNUSED_PARAMETER(reason);
	probe = context;
	if (state == BROWSER_LOAD_STARTED)
		probe->started++;
	else if (state == BROWSER_LOAD_STOPPED)
		probe->stopped++;
	else if (state == BROWSER_LOAD_FAILED)
		probe->failed++;
}

/* Notes a message a page says it heard. */
static void
test_view_console(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	struct test_view_probe *probe;

	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(level);

	/* What the pages' common script tells; anything else said is no message. */
	if (length < 6U || strncmp(text, "heard ", 6U) != 0)
		return;
	probe = context;
	probe->heard++;
	snprintf(probe->last, sizeof(probe->last), "%.*s", (int)(length - 6U), text + 6);
}

/* Takes the number of the window a page asks for; the test makes its view after the call. */
static int
test_view_open_window(
	void *context,
	struct browser_view *view,
	const struct browser_open_request *request)
{
	struct test_view_probe *probe;

	UNUSED_PARAMETER(view);
	probe = context;
	probe->opened = request->window_number;

	/* Succeeded: the number is the test's. */
	return 0;
}

/* Creates an own-thread view belonging to instance. */
static int
test_view_make(
	struct browser_instance *instance,
	struct test_view_probe *probe,
	struct browser_view **view)
{
	int error;

	error = test_view_make_fetching(instance, probe, view, BROWSER_FETCH_BACKGROUND, 0U);
	return error;
}

/* Makes an own-thread view of the instance that fetches its pages as fetch says, for the window number a page asked for (0: none). */
static int
test_view_make_fetching(
	struct browser_instance *instance,
	struct test_view_probe *probe,
	struct browser_view **view,
	int fetch,
	uint64_t number)
{
	static const struct browser_fonts fonts = {
		"userland/desktop/fonts/mahora/Mahora-Regular.ttf",
		"userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf",
		"userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf",
		"userland/desktop/fonts/mahora/Mahora-Bold.ttf",
		"userland/desktop/fonts/mahora/Mahora-Mono.ttf"
	};
	struct browser_callbacks callbacks;
	struct browser_view_options options;

	memset(probe, 0, sizeof(*probe));
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.committed = test_view_committed;
	callbacks.load = test_view_load;
	callbacks.console = test_view_console;
	callbacks.open_window = test_view_open_window;
	callbacks.context = probe;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.instance = instance;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = PORTABLE_FRAME_ADDRESS();
	options.width = 480U;
	options.height = 360U;
	options.fetch = (enum browser_fetch)fetch;
	options.wake = test_view_wake;
	options.threading = BROWSER_THREADING_OWN;
	options.window_number = number;
	return browser_view_create(&options, view);
}

/* Pumps notifications on up to two views for ms milliseconds. */
static void
test_view_pump_ms(
	struct browser_view *v0,
	struct browser_view *v1,
	int ms)
{
	int64_t end;

	end = test_view_now_ms() + (int64_t)ms;
	while (test_view_now_ms() < end) {
		if (v0 != NULL)
			browser_view_process(v0);
		if (v1 != NULL)
			browser_view_process(v1);
		test_view_sleep_ms(1);
	}
}

/* Waits until probe->committed reaches target while pumping both views. */
static int
test_view_wait_committed(
	struct browser_view *view,
	struct test_view_probe *probe,
	unsigned target,
	struct browser_view *other)
{
	int64_t deadline;

	deadline = test_view_now_ms() + VIEW_STEP_TIMEOUT_MS;
	while (test_view_now_ms() < deadline) {
		browser_view_process(view);
		if (other != NULL)
			browser_view_process(other);
		if (probe->committed >= target)
			return 1;
		test_view_sleep_ms(1);
	}
	return 0;
}

/* Waits until a load finishes via stop, fail, or commit while pumping both views. */
static int
test_view_wait_load_end(
	struct browser_view *view,
	struct test_view_probe *probe,
	unsigned stopped_before,
	unsigned failed_before,
	unsigned committed_before,
	struct browser_view *other)
{
	int64_t deadline;

	deadline = test_view_now_ms() + VIEW_STEP_TIMEOUT_MS;
	while (test_view_now_ms() < deadline) {
		browser_view_process(view);
		if (other != NULL)
			browser_view_process(other);
		if (probe->stopped > stopped_before ||
		    probe->failed > failed_before ||
		    probe->committed > committed_before)
			return 1;
		test_view_sleep_ms(1);
	}
	return 0;
}

/* Reads one row of the registry under its lock. */
static void
test_view_row_at(
	struct view_openers *openers,
	size_t index,
	struct test_view_row *row)
{
	const struct opener_window *window;

	memset(row, 0, sizeof(*row));
	wb_mutex_lock(&openers->lock);

	if (index < openers->windows.count) {
		window = wb_vector_at(&openers->windows, index);
		row->found = 1;
		row->held = window->held;
		row->state = (int)window->state;
		row->has_nav = window->has_nav;
		row->posts = window->post_count;
		row->context = window->context;
		row->number = window->number;
		row->group = window->group;
		row->creator = window->creator;
		if (window->url != NULL)
			snprintf(row->url, sizeof(row->url), "%s", window->url);
		snprintf(row->origin, sizeof(row->origin), "%s", window->shown.origin);
		if (window->coming_url != NULL)
			snprintf(row->coming_url, sizeof(row->coming_url), "%s", window->coming_url);
		snprintf(row->coming_origin, sizeof(row->coming_origin), "%s", window->coming.origin);
	}

	wb_mutex_unlock(&openers->lock);
}

/* Counts a parcel of the engine's, whose payload is released through the test. */
static void
test_view_count(
	struct opener_parcel *parcel)
{
	portable_atomic_store(&test_view_engine_release, parcel->release, PORTABLE_RELEASE);
	parcel->release = test_view_release;
}

/* Hands the registry a post of the engine's, and keeps its answer. */
int
__wrap_opener_post(
	struct view_openers *openers,
	void *context,
	uint64_t number,
	struct opener_parcel *parcel)
{
	int error;

	test_view_count(parcel);
	error = opener_post(openers, context, number, parcel);
	portable_atomic_store(&test_view_answer, error, PORTABLE_RELAXED);
	portable_atomic_fetch_add(&test_view_made, 1, PORTABLE_RELEASE);
	return error;
}

/* Hands the registry a navigation of the engine's, and keeps its answer. */
int
__wrap_opener_send(
	struct view_openers *openers,
	void *context,
	uint64_t number,
	struct opener_parcel *parcel)
{
	int error;

	test_view_count(parcel);
	error = opener_send(openers, context, number, parcel);
	portable_atomic_store(&test_view_answer, error, PORTABLE_RELAXED);
	portable_atomic_fetch_add(&test_view_made, 1, PORTABLE_RELEASE);
	return error;
}

/* Counts a released payload and releases it as the engine does. */
static void
test_view_release(
	void *payload)
{
	void (*release)(void *payload);

	release = portable_atomic_load(&test_view_engine_release, PORTABLE_ACQUIRE);
	release(payload);
	portable_atomic_fetch_add(&test_view_freed, 1, PORTABLE_RELAXED);
}

/* Reports how many payloads were released so far. */
static int
test_view_released(
	void)
{
	return portable_atomic_load(&test_view_freed, PORTABLE_RELAXED);
}

/* Shows a page in the first view, which the window that is opened is opened by; 0 if it did not come. */
static int
test_view_first(
	struct browser_view **views,
	struct test_view_probe *probes,
	unsigned short port,
	const char *path)
{
	unsigned committed;
	int shown;
	int error;

	committed = probes[0].committed;
	error = test_view_go(views[0], port, path);
	if (error != 0)
		return 0;
	shown = test_view_wait_committed(views[0], &probes[0], committed + 1U, NULL);
	test_view_pump_ms(views[0], NULL, 60);

	/* The page posts its messages from the first one on. */
	test_view_posted = 0U;
	return shown;
}

/* Has the first view's page open a window, and makes the second view for it; returns an errno value. */
static int
test_view_second(
	struct browser_instance *instance,
	struct browser_view **views,
	struct test_view_probe *probes)
{
	int64_t deadline;
	int error;

	/* The page asks for the window within the key press. */
	probes[0].opened = 0U;
	error = browser_view_focus(views[0], 1);
	error |= browser_view_key(views[0], "o", "KeyO", "o", 1, 0, 0U);
	error |= browser_view_key(views[0], "o", "KeyO", NULL, 0, 0, 0U);
	if (error != 0)
		return error;
	deadline = test_view_now_ms() + VIEW_STEP_TIMEOUT_MS;
	while (probes[0].opened == 0U && test_view_now_ms() < deadline) {
		browser_view_process(views[0]);
		test_view_sleep_ms(1);
	}
	if (probes[0].opened == 0U)
		return ETIMEDOUT;

	/* The view takes the number the page reaches it by. */
	error = test_view_make_fetching(instance, &probes[1], &views[1], BROWSER_FETCH_BACKGROUND, probes[0].opened);
	return error;
}

/*
 * Has the first view's page post a message to the window it opened (key p) or
 * move that window (n), and waits until the engine has handed it to the
 * registry.  Returns what the registry answered, or ETIMEDOUT.
 */
static int
test_view_send(
	struct browser_view **views,
	const char *key)
{
	int64_t deadline;
	int made;
	int now;
	int error;

	made = portable_atomic_load(&test_view_made, PORTABLE_ACQUIRE);
	error = browser_view_key(views[0], key, "", key, 1, 0, 0U);
	error |= browser_view_key(views[0], key, "", NULL, 0, 0, 0U);
	if (error != 0)
		return error;
	if (key[0] == 'p')
		test_view_posted++;

	/* The second view goes on by itself meanwhile: only its callbacks wait. */
	deadline = test_view_now_ms() + VIEW_STEP_TIMEOUT_MS;
	while (test_view_now_ms() < deadline) {
		browser_view_process(views[0]);
		now = portable_atomic_load(&test_view_made, PORTABLE_ACQUIRE);
		if (now != made)
			return portable_atomic_load(&test_view_answer, PORTABLE_RELAXED);
		test_view_sleep_ms(1);
	}
	return ETIMEDOUT;
}

/* Has the second view's page run a script for VIEW_BUSY_MS, and returns once it runs; 0 if it does not. */
static int
test_view_busy(
	struct browser_view **views)
{
	int64_t deadline;
	uint32_t task;
	uint32_t ran;
	int busy;
	int error;

	error = browser_view_focus(views[1], 1);
	error |= browser_view_key(views[1], "b", "KeyB", "b", 1, 0, 0U);
	if (error != 0)
		return 0;

	/* A task this long is the key's. */
	deadline = test_view_now_ms() + VIEW_STEP_TIMEOUT_MS;
	while (test_view_now_ms() < deadline) {
		busy = browser_view_script_busy(views[1], &task, &ran);
		if (busy && ran >= 50U)
			return 1;
		test_view_sleep_ms(1);
	}
	return 0;
}

/* Posts a message to the page the second window shows while its script runs, so that it waits in the row; 0 if it does not. */
static int
test_view_send_waiting(
	struct view_openers *openers,
	struct browser_view **views)
{
	struct test_view_row row;
	int busy;
	int error;

	busy = test_view_busy(views);
	error = test_view_send(views, "p");
	test_view_row_at(openers, 1U, &row);
	return busy && error == 0 && row.held == 0 && row.posts == 1U;
}

/* Waits until the second view's pages heard one message more than before, the last one posted, at the page of a path, and no other. */
static int
test_view_hears(
	struct browser_view **views,
	struct test_view_probe *probes,
	unsigned before,
	const char *path)
{
	char expect[128];
	int64_t deadline;
	int same;

	deadline = test_view_now_ms() + VIEW_STEP_TIMEOUT_MS;
	while (probes[1].heard == before && test_view_now_ms() < deadline)
		test_view_pump_ms(views[0], views[1], 2);

	/* One heard twice, or by another page too, comes soon after. */
	test_view_pump_ms(views[0], views[1], VIEW_ECHO_MS);
	snprintf(expect, sizeof(expect), "/%s m%u", path, test_view_posted);
	same = strcmp(probes[1].last, expect) == 0;
	return probes[1].heard == before + 1U && same;
}

/* Posts a message to the second window and checks that the page of a path hears it, with nothing left in the row. */
static int
test_view_sends_to(
	struct view_openers *openers,
	struct browser_view **views,
	struct test_view_probe *probes,
	const char *path)
{
	struct test_view_row row;
	unsigned before;
	int freed;
	int error;
	int heard;

	before = probes[1].heard;
	freed = test_view_released();
	error = test_view_send(views, "p");
	heard = test_view_hears(views, probes, before, path);
	test_view_row_at(openers, 1U, &row);
	return error == 0 && heard && row.held == 0 && row.state == (int)OPENER_LIVE && row.posts == 0U &&
	    test_view_released() == freed + 1;
}

/* Runs both views until the second window shows an address that ends as path does. */
static int
test_view_wait_url(
	struct view_openers *openers,
	struct browser_view **views,
	const char *path)
{
	struct test_view_row row;
	int64_t deadline;
	const char *found;

	deadline = test_view_now_ms() + VIEW_STEP_TIMEOUT_MS;
	while (test_view_now_ms() < deadline) {
		browser_view_process(views[0]);
		browser_view_process(views[1]);
		test_view_row_at(openers, 1U, &row);
		found = strstr(row.url, path);
		if (row.held == 0 && found != NULL)
			return 1;
		test_view_sleep_ms(1);
	}
	return 0;
}

/* Runs both views until the second window's row holds delivery or not, as wanted. */
static int
test_view_wait_held(
	struct view_openers *openers,
	struct browser_view **views,
	int want)
{
	struct test_view_row row;
	int64_t deadline;

	deadline = test_view_now_ms() + VIEW_STEP_TIMEOUT_MS;
	while (test_view_now_ms() < deadline) {
		browser_view_process(views[0]);
		browser_view_process(views[1]);
		test_view_row_at(openers, 1U, &row);
		if (row.held == want)
			return 1;
		test_view_sleep_ms(1);
	}
	return 0;
}

/* Runs both views until the second window's row is in a state. */
static int
test_view_wait_state(
	struct view_openers *openers,
	struct browser_view **views,
	int want)
{
	struct test_view_row row;
	int64_t deadline;

	deadline = test_view_now_ms() + VIEW_STEP_TIMEOUT_MS;
	while (test_view_now_ms() < deadline) {
		browser_view_process(views[0]);
		browser_view_process(views[1]);
		test_view_row_at(openers, 1U, &row);
		if (row.state == want)
			return 1;
		test_view_sleep_ms(1);
	}
	return 0;
}

/* Loads a path of the test server into a view, with a number that keeps a cache from answering. */
static int
test_view_go(
	struct browser_view *view,
	unsigned short port,
	const char *path)
{
	static unsigned round;
	char url[256];
	const char *join;

	join = strchr(path, '?') != NULL ? "&" : "?";
	round++;
	snprintf(url, sizeof(url), "http://127.0.0.1:%u/%s%sr=%u", (unsigned)port, path, join, round);
	return browser_view_load(view, url);
}

/* Loads a path into the second view and runs until it is shown. */
static int
test_view_go_commit(
	struct browser_view **views,
	struct test_view_probe *probes,
	unsigned short port,
	const char *path)
{
	unsigned committed;
	int shown;
	int error;

	committed = probes[1].committed;
	error = test_view_go(views[1], port, path);
	if (error != 0)
		return 0;
	shown = test_view_wait_committed(views[1], &probes[1], committed + 1U, views[0]);

	/* The view thread tells the registry a little later. */
	test_view_pump_ms(views[0], views[1], 60);
	return shown;
}

/* Records a scenario with what the second window's row holds now, and what its pages heard. */
static void
test_view_moved(
	struct view_openers *openers,
	const struct test_view_probe *probes,
	int passed,
	const char *name)
{
	struct test_view_row row;

	test_view_row_at(openers, 1U, &row);
	test_view_check(passed, name, "held=%d state=%d posts=%zu nav=%d made=%d freed=%d heard=%u last=%s",
	    row.held, row.state, row.posts, row.has_nav,
	    portable_atomic_load(&test_view_made, PORTABLE_RELAXED), test_view_released(), probes[1].heard, probes[1].last);
}

/*
 * The moves of a page that waits for a style sheet or a script: what is posted
 * meanwhile waits in the row, is heard by the page when it shows, and is heard
 * by no page when it is left.
 */
static void
test_view_held_page(
	struct view_openers *openers,
	struct browser_view **views,
	struct test_view_probe *probes,
	unsigned short port,
	const char *page)
{
	struct test_view_row waits;
	struct test_view_row row;
	char name[96];
	unsigned committed;
	unsigned heard;
	int freed;
	int error;
	int ok;

	/* A message and a navigation sent while it waits stay in the row. */
	ok = test_view_go_commit(views, probes, port, "a.html");
	error = test_view_go(views[1], port, page);
	ok = ok && error == 0 && test_view_wait_held(openers, views, 1);
	heard = probes[1].heard;
	freed = test_view_released();
	error = test_view_send(views, "p");
	error |= test_view_send(views, "n");
	test_view_pump_ms(views[0], views[1], VIEW_ECHO_MS);
	test_view_row_at(openers, 1U, &waits);
	snprintf(name, sizeof(name), "moves: %s waits: the post and navigation wait", page);
	test_view_moved(openers, probes, ok && error == 0 && waits.held == 1 && waits.posts == 1U && waits.has_nav == 1 &&
	    probes[1].heard == heard && test_view_released() == freed, name);

	/* Once it shows, it hears the message, and the navigation then moves the window to a page that does not. */
	ok = test_view_hears(views, probes, heard, page);
	ok = ok && test_view_wait_url(openers, views, "/b.html?moved");
	test_view_pump_ms(views[0], views[1], VIEW_ECHO_MS);
	test_view_row_at(openers, 1U, &row);
	snprintf(name, sizeof(name), "moves: %s shows: it hears the post, and the navigation moves it", page);
	test_view_moved(openers, probes, ok && row.posts == 0U && row.has_nav == 0 && probes[1].heard == heard + 1U &&
	    test_view_released() == freed + 2, name);

	/* Stopped, what was posted to it goes, and the page before is reached again. */
	ok = test_view_go_commit(views, probes, port, "a.html");
	error = test_view_go(views[1], port, page);
	ok = ok && error == 0 && test_view_wait_held(openers, views, 1);
	heard = probes[1].heard;
	freed = test_view_released();
	error = test_view_send(views, "p");
	test_view_row_at(openers, 1U, &waits);
	browser_view_stop(views[1]);
	ok = ok && test_view_wait_held(openers, views, 0);
	test_view_pump_ms(views[0], views[1], 50);
	test_view_row_at(openers, 1U, &row);
	snprintf(name, sizeof(name), "moves: %s stopped: the post goes", page);
	test_view_moved(openers, probes, ok && error == 0 && waits.posts == 1U && row.held == 0 &&
	    row.state == (int)OPENER_LIVE && row.posts == 0U && probes[1].heard == heard &&
	    test_view_released() == freed + 1, name);
	ok = test_view_sends_to(openers, views, probes, "a.html");
	snprintf(name, sizeof(name), "moves: %s stopped: a.html hears the next post", page);
	test_view_moved(openers, probes, ok, name);

	/* Replaced by another load before it shows. */
	ok = test_view_go_commit(views, probes, port, "a.html");
	error = test_view_go(views[1], port, page);
	ok = ok && error == 0 && test_view_wait_held(openers, views, 1);
	heard = probes[1].heard;
	freed = test_view_released();
	error = test_view_send(views, "p");
	test_view_row_at(openers, 1U, &waits);
	ok = ok && test_view_go_commit(views, probes, port, "a.html") && test_view_wait_held(openers, views, 0);
	test_view_row_at(openers, 1U, &row);
	snprintf(name, sizeof(name), "moves: %s replaced: the post goes", page);
	test_view_moved(openers, probes, ok && error == 0 && waits.posts == 1U && row.held == 0 && row.posts == 0U &&
	    probes[1].heard == heard && test_view_released() == freed + 1, name);
	ok = test_view_sends_to(openers, views, probes, "a.html");
	snprintf(name, sizeof(name), "moves: %s replaced: a.html hears the next post", page);
	test_view_moved(openers, probes, ok, name);

	/* Left by going back before it shows. */
	ok = test_view_go_commit(views, probes, port, "a.html");
	ok = ok && test_view_go_commit(views, probes, port, "b.html");
	error = test_view_go(views[1], port, page);
	ok = ok && error == 0 && test_view_wait_held(openers, views, 1);
	heard = probes[1].heard;
	freed = test_view_released();
	error = test_view_send(views, "p");
	test_view_row_at(openers, 1U, &waits);
	committed = probes[1].committed;
	ok = ok && browser_view_go(views[1], -1) == 0;
	ok = ok && test_view_wait_committed(views[1], &probes[1], committed + 1U, views[0]);
	ok = ok && test_view_wait_held(openers, views, 0);
	test_view_pump_ms(views[0], views[1], 100);
	test_view_row_at(openers, 1U, &row);
	snprintf(name, sizeof(name), "moves: %s left by back: the post goes", page);
	test_view_moved(openers, probes, ok && error == 0 && waits.posts == 1U && row.held == 0 && row.posts == 0U &&
	    probes[1].heard == heard && test_view_released() == freed + 1, name);
	ok = test_view_sends_to(openers, views, probes, "a.html");
	snprintf(name, sizeof(name), "moves: %s left by back: a.html hears the next post", page);
	test_view_moved(openers, probes, ok, name);
}

/* Moves a window another one opened through the loads that change whether its row may be delivered to. */
static void
test_view_moves(
	struct browser_instance *instance,
	struct browser_view **views,
	struct test_view_probe *probes,
	unsigned short port)
{
	struct view_openers *openers;
	struct test_view_row row;
	unsigned committed;
	unsigned stopped;
	unsigned failed;
	unsigned heard;
	size_t bytes;
	int freed;
	int error;
	int ok;

	/* Two windows of one group: the first one's page opens the second, and sends; the second moves. */
	openers = instance->openers;
	error = test_view_make(instance, &probes[0], &views[0]);
	test_view_check(error == 0, "moves: create view 0", "error=%d", error);
	ok = test_view_first(views, probes, port, "a.html");
	error = test_view_second(instance, views, probes);
	test_view_check(ok && error == 0, "moves: a page opens view 1", "shown=%d error=%d", ok, error);
	if (error != 0) {
		browser_view_destroy(views[0]);
		return;
	}
	test_view_row_at(openers, 1U, &row);
	test_view_moved(openers, probes, row.found && row.held == 1 && row.state == (int)OPENER_OPENING, "moves: new window: held, opening");

	/* The first page is stopped while it waits for its script. */
	error = test_view_go(views[1], port, "hold-script.html");
	ok = error == 0 && test_view_wait_state(openers, views, (int)OPENER_LIVE);
	browser_view_stop(views[1]);
	ok = ok && test_view_wait_state(openers, views, (int)OPENER_OPENING);
	test_view_row_at(openers, 1U, &row);
	test_view_moved(openers, probes, ok && row.held == 1, "moves: hold-script.html first load stopped: held, opening");

	/* The first page shows, and hears what is posted to it. */
	ok = test_view_go_commit(views, probes, port, "a.html") && test_view_wait_held(openers, views, 0);
	test_view_row_at(openers, 1U, &row);
	test_view_moved(openers, probes, ok && row.held == 0 && row.state == (int)OPENER_LIVE, "moves: a.html shows: open to delivery");
	heard = probes[1].heard;
	ok = test_view_sends_to(openers, views, probes, "a.html");
	test_view_moved(openers, probes, ok, "moves: a.html shows: it hears the post");

	/* The page that takes its place does not hear it again, and hears its own. */
	freed = test_view_released();
	ok = test_view_go_commit(views, probes, port, "b.html") && test_view_wait_held(openers, views, 0);
	test_view_row_at(openers, 1U, &row);
	test_view_moved(openers, probes, ok && row.held == 0 && row.posts == 0U && probes[1].heard == heard + 1U &&
	    test_view_released() == freed, "moves: b.html loaded: it does not hear the post to a.html");
	ok = test_view_sends_to(openers, views, probes, "b.html");
	test_view_moved(openers, probes, ok, "moves: b.html loaded: it hears the next post");

	/* What waits for a page whose script runs is not for the page that going back brings. */
	heard = probes[1].heard;
	ok = test_view_send_waiting(openers, views);
	committed = probes[1].committed;
	ok = ok && browser_view_go(views[1], -1) == 0;
	ok = ok && test_view_wait_committed(views[1], &probes[1], committed + 1U, views[0]);
	test_view_pump_ms(views[0], views[1], 60);
	test_view_row_at(openers, 1U, &row);
	test_view_moved(openers, probes, ok && row.held == 0 && row.posts == 0U && probes[1].heard == heard,
	    "moves: back: a.html does not hear the post to b.html");
	ok = test_view_sends_to(openers, views, probes, "a.html");
	test_view_moved(openers, probes, ok, "moves: back: a.html hears the next post");

	/* A page that waits for a style sheet, and one that waits for a script. */
	test_view_held_page(openers, views, probes, port, "hold-sheet.html");
	test_view_held_page(openers, views, probes, port, "hold-script.html");

	/* An answer that shows nothing leaves the page, which hears what waited for it and what comes after. */
	ok = test_view_go_commit(views, probes, port, "a.html");
	heard = probes[1].heard;
	freed = test_view_released();
	ok = ok && test_view_send_waiting(openers, views);
	stopped = probes[1].stopped;
	failed = probes[1].failed;
	committed = probes[1].committed;
	ok = ok && test_view_go(views[1], port, "204") == 0;
	ok = ok && test_view_wait_load_end(views[1], &probes[1], stopped, failed, committed, views[0]);
	ok = ok && test_view_hears(views, probes, heard, "a.html");
	test_view_row_at(openers, 1U, &row);
	test_view_moved(openers, probes, ok && row.held == 0 && row.posts == 0U &&
	    test_view_released() == freed + 1, "moves: 204: a.html hears the post");
	ok = test_view_sends_to(openers, views, probes, "a.html");
	test_view_moved(openers, probes, ok, "moves: 204: a.html hears the next post");

	/* A load stopped before its answer: the page hears posts while the load waits, and after. */
	ok = test_view_go(views[1], port, "slow.html?wait=1") == 0;
	test_view_pump_ms(views[0], views[1], 50);
	stopped = probes[1].stopped;
	ok = ok && test_view_sends_to(openers, views, probes, "a.html") && probes[1].stopped == stopped;
	test_view_moved(openers, probes, ok, "moves: waiting for the answer: a.html hears the post");
	browser_view_stop(views[1]);
	test_view_pump_ms(views[0], views[1], 50);
	ok = test_view_sends_to(openers, views, probes, "a.html");
	test_view_moved(openers, probes, ok, "moves: stopped before the answer: a.html hears the next post");

	/* A refused connection. */
	heard = probes[1].heard;
	freed = test_view_released();
	ok = test_view_send_waiting(openers, views);
	stopped = probes[1].stopped;
	failed = probes[1].failed;
	committed = probes[1].committed;
	ok = ok && browser_view_load(views[1], "http://127.0.0.1:1/x") == 0;
	ok = ok && test_view_wait_load_end(views[1], &probes[1], stopped, failed, committed, views[0]);
	ok = ok && test_view_hears(views, probes, heard, "a.html");
	test_view_row_at(openers, 1U, &row);
	test_view_moved(openers, probes, ok && row.held == 0 && row.posts == 0U &&
	    test_view_released() == freed + 1, "moves: refused connection: a.html hears the post");
	ok = test_view_sends_to(openers, views, probes, "a.html");
	test_view_moved(openers, probes, ok, "moves: refused connection: a.html hears the next post");

	/* A type with no viewer in this build. */
	ok = test_view_go_commit(views, probes, port, "a.html");
	heard = probes[1].heard;
	freed = test_view_released();
	ok = ok && test_view_send_waiting(openers, views);
	stopped = probes[1].stopped;
	failed = probes[1].failed;
	committed = probes[1].committed;
	ok = ok && test_view_go(views[1], port, "bad.zip") == 0;
	ok = ok && test_view_wait_load_end(views[1], &probes[1], stopped, failed, committed, views[0]);
	ok = ok && test_view_hears(views, probes, heard, "a.html");
	test_view_row_at(openers, 1U, &row);
	test_view_moved(openers, probes, ok && row.held == 0 && row.state == (int)OPENER_LIVE && row.posts == 0U &&
	    test_view_released() == freed + 1, "moves: bad.zip: a.html hears the post");
	ok = test_view_sends_to(openers, views, probes, "a.html");
	test_view_moved(openers, probes, ok, "moves: bad.zip: a.html hears the next post");

	/* A local file that is not there: the page stays and the window is open to delivery (what becomes of the post that waited is not checked). */
	ok = test_view_send_waiting(openers, views);
	stopped = probes[1].stopped;
	failed = probes[1].failed;
	committed = probes[1].committed;
	ok = ok && browser_view_load(views[1], "/nonexistent/x.html") == 0;
	ok = ok && test_view_wait_load_end(views[1], &probes[1], stopped, failed, committed, views[0]);
	test_view_pump_ms(views[0], views[1], 50);
	test_view_row_at(openers, 1U, &row);
	test_view_moved(openers, probes, ok && row.held == 0 && row.state == (int)OPENER_LIVE && row.posts == 0U,
	    "moves: missing local file: open to delivery");
	ok = test_view_sends_to(openers, views, probes, "a.html");
	test_view_moved(openers, probes, ok, "moves: missing local file: a.html hears the next post");

	/* A page replaced by its own script while it is parsed. */
	ok = test_view_go_commit(views, probes, port, "a.html");
	ok = ok && test_view_go(views[1], port, "self.html") == 0;
	ok = ok && test_view_wait_url(openers, views, "/b.html?self");
	test_view_pump_ms(views[0], views[1], (int)VIEW_SERVER_HOLD_MS + 300);
	test_view_row_at(openers, 1U, &row);
	test_view_moved(openers, probes, ok && row.held == 0 && row.state == (int)OPENER_LIVE, "moves: self.html replaces itself: open to delivery");
	ok = test_view_sends_to(openers, views, probes, "b.html");
	test_view_moved(openers, probes, ok, "moves: self.html replaces itself: b.html hears the post");

	/* The windows close: nothing is left, and every payload was released. */
	browser_view_destroy(views[0]);
	browser_view_destroy(views[1]);
	wb_mutex_lock(&openers->lock);

	bytes = openers->total_bytes;

	wb_mutex_unlock(&openers->lock);
	test_view_check(test_view_openers_count(openers) == 0U && bytes == 0U &&
	    portable_atomic_load(&test_view_made, PORTABLE_RELAXED) == test_view_released(),
	    "moves: windows closed with nothing left", "rows=%zu bytes=%zu made=%d freed=%d",
	    test_view_openers_count(openers), bytes,
	    portable_atomic_load(&test_view_made, PORTABLE_RELAXED), test_view_released());
}

/* Answers /coop: the document, or a redirect on the way to it, as the query says. */
static void
test_server_coop(
	struct test_server *server,
	int client,
	const char *request)
{
	static const char *const policies[] = {
		"",
		"Cross-Origin-Opener-Policy: same-origin\r\n",
		"Cross-Origin-Opener-Policy: same-origin-allow-popups\r\n",
		"Cross-Origin-Opener-Policy: noopener-allow-popups\r\n"
	};
	static const char body[] = "<!DOCTYPE html><title>C</title>" VIEW_PAGE_SCRIPT "<p>coop</p>";
	char query[VIEW_SERVER_QUERY_MAX];
	char reply[VIEW_SERVER_REPLY_MAX];
	const char *at;
	const char *found;
	char serial[32];
	size_t length;
	int policy;
	int hops;
	int hop_policy;
	int missing;
	int cached;
	int tagged;
	int sandboxed;
	int matches;

	/* The query, with a mark before its first name so that every name has one. */
	at = request + 10;
	length = strcspn(at, " ");
	snprintf(query, sizeof(query), "&%.*s", (int)length, at);

	/* The document's policy, the redirects left, and the one of them that carries a policy. */
	found = strstr(query, "&v=");
	policy = found == NULL ? 0 : atoi(found + 3);
	found = strstr(query, "&h=");
	hops = found == NULL ? 0 : atoi(found + 3);
	found = strstr(query, "&p=");
	hop_policy = found == NULL ? 0 : atoi(found + 3);

	/* What else the document is: a 404, kept by the cache, tagged, sandboxed. */
	missing = strstr(query, "&t=404") != NULL;
	cached = strstr(query, "&c=1") != NULL;
	tagged = strstr(query, "&e=1") != NULL;
	sandboxed = strstr(query, "&s=1") != NULL;

	/* The serial of the request; the one of the cached document is counted. */
	serial[0] = '\0';
	found = strstr(query, "&r=");
	if (found != NULL)
		snprintf(serial, sizeof(serial), "%.*s", (int)strcspn(found + 3, "&"), found + 3);
	matches = strcmp(serial, "A");
	if (matches == 0)
		portable_atomic_fetch_add(&server->coop_asked, 1, PORTABLE_RELAXED);

	/* A redirect to the same page with one hop fewer; the chosen hop has a policy. */
	if (hops > 0) {
		snprintf(reply, sizeof(reply),
		    "HTTP/1.1 302 Found\r\nLocation: /coop?v=%d&h=%d&p=%d%s%s%s%s&r=%s\r\n%sContent-Length: 0\r\nConnection: close\r\n\r\n",
		    policy, hops - 1, hop_policy, missing ? "&t=404" : "", cached ? "&c=1" : "", tagged ? "&e=1" : "",
		    sandboxed ? "&s=1" : "", serial, hops == hop_policy ? policies[1] : "");
		test_server_write_all(client, reply, strlen(reply));
		close(client);
		return;
	}

	/* A tagged document asked again with its tag has not changed. */
	if (tagged && strstr(request, "If-None-Match") != NULL) {
		portable_atomic_fetch_add(&server->coop_not_modified, 1, PORTABLE_RELAXED);
		snprintf(reply, sizeof(reply), "HTTP/1.1 304 Not Modified\r\nETag: \"x\"\r\nConnection: close\r\n\r\n");
		test_server_write_all(client, reply, strlen(reply));
		close(client);
		return;
	}

	/* The document. */
	snprintf(reply, sizeof(reply),
	    "HTTP/1.1 %s\r\nContent-Type: text/html\r\nCache-Control: %s\r\n%s%s%sContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
	    missing ? "404 Not Found" : "200 OK", cached ? "max-age=60" : "no-cache", tagged ? "ETag: \"x\"\r\n" : "",
	    sandboxed ? "Content-Security-Policy: sandbox allow-scripts\r\n" : "", policies[policy & 3], strlen(body), body);
	test_server_write_all(client, reply, strlen(reply));
	close(client);
}

/* Checks the policy one response's header lines give. */
static void
test_policy_header(
	const char *name,
	const char *headers,
	int secure,
	enum page_opener_policy expect)
{
	enum page_opener_policy policy;

	policy = page_policy_opener(headers, strlen(headers), secure);
	test_view_check(policy == expect, name, "policy=%d expected=%d", (int)policy, (int)expect);
}

/* Checks whether a redirect response's header lines count as having a policy. */
static void
test_policy_hop(
	const char *name,
	const char *headers,
	int expect)
{
	int present;

	present = net_http_opener_policy_present(headers, strlen(headers));
	test_view_check(present == expect, name, "present=%d expected=%d", present, expect);
}

/* Checks whether an address is one of a secure context. */
static void
test_policy_secure(
	const char *address,
	int expect)
{
	struct net_url url;
	char name[128];
	int trustworthy;
	int error;

	memset(&url, 0, sizeof(url));
	trustworthy = -1;
	error = net_url_parse(address, strlen(address), NULL, &url);
	if (error == 0) {
		trustworthy = page_url_trustworthy(&url);
		net_url_release(&url);
	}
	snprintf(name, sizeof(name), "policy: secure context of %s", address);
	test_view_check(trustworthy == expect, name, "trustworthy=%d expected=%d", trustworthy, expect);
}

/* Checks the reading of the header, of redirect responses, and of secure addresses. */
static void
test_policy_headers(void)
{
	/* The three values. */
	test_policy_header("policy: same-origin", "Cross-Origin-Opener-Policy: same-origin\n", 1, PAGE_OPENER_SAME_ORIGIN);
	test_policy_header("policy: same-origin-allow-popups", "cross-origin-opener-policy: same-origin-allow-popups\n", 1,
	    PAGE_OPENER_SAME_ORIGIN_ALLOW_POPUPS);
	test_policy_header("policy: noopener-allow-popups", "cross-origin-opener-policy: noopener-allow-popups\n", 1,
	    PAGE_OPENER_NOOPENER_ALLOW_POPUPS);

	/* Parameters are left off. */
	test_policy_header("policy: a parameter is left off", "cross-origin-opener-policy: same-origin; report-to=\"x\"\n", 1,
	    PAGE_OPENER_SAME_ORIGIN);

	/* No header, an empty one, unsafe-none, and an unknown word. */
	test_policy_header("policy: no header", "content-type: text/html\n", 1, PAGE_OPENER_NONE);
	test_policy_header("policy: an empty value", "cross-origin-opener-policy: \n", 1, PAGE_OPENER_NONE);
	test_policy_header("policy: unsafe-none", "cross-origin-opener-policy: unsafe-none\n", 1, PAGE_OPENER_NONE);
	test_policy_header("policy: an unknown word", "cross-origin-opener-policy: bogus\n", 1, PAGE_OPENER_NONE);

	/* Forms that are not the value. */
	test_policy_header("policy: capital letters", "cross-origin-opener-policy: Same-Origin\n", 1, PAGE_OPENER_NONE);
	test_policy_header("policy: a quoted value", "cross-origin-opener-policy: \"same-origin\"\n", 1, PAGE_OPENER_NONE);
	test_policy_header("policy: a list", "cross-origin-opener-policy: same-origin, same-origin\n", 1, PAGE_OPENER_NONE);
	test_policy_header("policy: a blank before the semicolon", "cross-origin-opener-policy: same-origin ;x\n", 1, PAGE_OPENER_NONE);

	/* Two header lines, and a response that is not from a secure context. */
	test_policy_header("policy: two header lines",
	    "cross-origin-opener-policy: same-origin\ncross-origin-opener-policy: same-origin\n", 1, PAGE_OPENER_NONE);
	test_policy_header("policy: not a secure context", "cross-origin-opener-policy: same-origin\n", 0, PAGE_OPENER_NONE);

	/* Which addresses are secure. */
	test_policy_secure("http://example.test/", 0);
	test_policy_secure("http://localhost/", 1);
	test_policy_secure("http://127.0.0.1/", 1);
	test_policy_secure("https://example.test/", 1);

	/* Which redirect responses count as having a policy. */
	test_policy_hop("policy: a hop without the header", "content-type: text/html\n", 0);
	test_policy_hop("policy: a hop with unsafe-none", "Cross-Origin-Opener-Policy: unsafe-none\n", 0);
	test_policy_hop("policy: a hop with same-origin", "cross-origin-opener-policy: same-origin\n", 1);
	test_policy_hop("policy: a hop with an unknown value", "cross-origin-opener-policy: x\n", 1);
	test_policy_hop("policy: a hop with two header lines",
	    "cross-origin-opener-policy: unsafe-none\ncross-origin-opener-policy: unsafe-none\n", 1);
	test_policy_hop("policy: a hop with a report-only header",
	    "Cross-Origin-Opener-Policy-Report-Only: same-origin\n", 0);
}

/* Shows one page of a case in the second window and waits until it may be delivered to; 0 if it did not come. */
static int
test_coop_step(
	struct view_openers *openers,
	struct browser_view **views,
	struct test_view_probe *probes,
	unsigned short port,
	const char *page)
{
	static unsigned round;
	char url[512];
	char folder[256];
	const char *found;
	size_t used;
	unsigned committed;
	unsigned stopped;
	unsigned failed;
	int ends_without_page;
	int shown;
	int error;

	committed = probes[1].committed;
	stopped = probes[1].stopped;
	failed = probes[1].failed;
	ends_without_page = strcmp(page, "204") == 0 || strcmp(page, "bad.zip") == 0;

	/* The address: back in history, a local file, a document about itself, or a page of the server. */
	if (strcmp(page, "back") == 0) {
		error = browser_view_go(views[1], -1);
	} else {
		if (strcmp(page, "local") == 0) {
			if (getcwd(folder, sizeof(folder)) == NULL)
				return 0;
			snprintf(url, sizeof(url), "%s/build/tmp/browser-opener-host-test/local.html", folder);
		} else if (strncmp(page, "about:", 6U) == 0) {
			snprintf(url, sizeof(url), "%s", page);
		} else {
			found = page;
			if (strncmp(page, "@localhost/", 11U) == 0)
				found = page + 11;
			round++;
			snprintf(url, sizeof(url), "http://%s:%u/%s", found != page ? "localhost" : "127.0.0.1", (unsigned)port, found);
			if (strstr(found, "coop?") != NULL && strstr(found, "&r=") == NULL) {
				used = strlen(url);
				snprintf(url + used, sizeof(url) - used, "&r=%u", round);
			}
		}
		error = browser_view_load(views[1], url);
	}
	if (error != 0)
		return 0;

	/* A page that is shown is waited for by its commit; one that shows nothing by the end of its load. */
	if (ends_without_page)
		shown = test_view_wait_load_end(views[1], &probes[1], stopped, failed, committed, views[0]);
	else
		shown = test_view_wait_committed(views[1], &probes[1], committed + 1U, views[0]);
	if (!shown)
		return 0;

	/* The view thread tells the registry a little later. */
	shown = test_view_wait_held(openers, views, 0);
	test_view_pump_ms(views[0], views[1], 60);
	return shown;
}

/* Writes the path of an address, without the slash it begins with and its query. */
static void
test_coop_path(
	const char *url,
	char *path,
	size_t size)
{
	const char *at;

	/* After the host, when the address has one. */
	at = strstr(url, "://");
	if (at != NULL)
		at = strchr(at + 3, '/');
	else
		at = url;
	if (at == NULL)
		at = "/";

	snprintf(path, size, "%.*s", (int)strcspn(at + 1, "?"), at + 1);
}

/*
 * Compares the second window's row now with the one before the last page, and
 * posts to the window from the page that opened it: a window that was kept
 * all along hears it, one parted is not reached.
 */
static void
test_coop_judge(
	struct view_openers *openers,
	struct browser_view **views,
	struct test_view_probe *probes,
	const char *name,
	char expect,
	const struct test_view_row *before,
	int shown)
{
	struct test_view_row after;
	char label[160];
	char path[256];
	unsigned heard;
	int error;
	int passed;

	/* The page that opened it posts to the window, by the number it had when it was opened. */
	test_view_row_at(openers, 1U, &after);
	heard = probes[1].heard;
	error = test_view_send(views, "p");

	/* A window never parted hears it; one parted, now or by an earlier page, is not there for the sender. */
	if (expect == 'K' && before->number == probes[0].opened) {
		test_coop_path(after.url, path, sizeof(path));
		passed = error == 0 && test_view_hears(views, probes, heard, path);
	} else {
		test_view_pump_ms(views[0], views[1], VIEW_ECHO_MS);
		passed = error == ENOENT && probes[1].heard == heard;
	}

	/* A parted window has a new number and group; one kept has those it had. */
	if (expect == 'C')
		passed = passed && shown && after.number != before->number && after.group != before->group;
	else
		passed = passed && shown && after.number == before->number && after.group == before->group;

	snprintf(label, sizeof(label), "coop: %s", name);
	test_view_check(passed && after.held == 0, label, "expect=%c number=%llu,%llu group=%llu,%llu held=%d post=%d heard=%u last=%s",
	    expect, (unsigned long long)before->number, (unsigned long long)after.number,
	    (unsigned long long)before->group, (unsigned long long)after.group, after.held, error,
	    probes[1].heard - heard, probes[1].last);
}

/* Runs every case in turn, each in a new window that a page without a policy opened and that first shows such a page. */
static void
test_coop_cases(
	struct browser_instance *instance,
	struct browser_view **views,
	struct test_view_probe *probes,
	unsigned short port)
{
	static const struct test_coop_case cases[] = {
		{ "a document without a policy keeps the window", { "coop?v=0" }, 'K' },
		{ "same-origin parts a window without it", { "coop?v=1" }, 'C' },
		{ "same-origin after same-origin keeps", { "coop?v=1", "coop?v=1" }, 'K' },
		{ "same-origin from another origin parts", { "coop?v=1", "@localhost/coop?v=1" }, 'C' },
		{ "no policy after same-origin parts", { "coop?v=1", "coop?v=0" }, 'C' },
		{ "same-origin-allow-popups after itself keeps", { "coop?v=2", "coop?v=2" }, 'K' },
		{ "noopener-allow-popups after itself keeps", { "coop?v=3", "coop?v=3" }, 'K' },
		{ "a redirect without a policy keeps", { "coop?v=0&h=1" }, 'K' },
		{ "three redirects without a policy keep", { "coop?v=0&h=3" }, 'K' },
		{ "a redirect with a policy parts", { "coop?v=0&h=1&p=1" }, 'C' },
		{ "a policy on the first of three redirects parts", { "coop?v=0&h=3&p=3" }, 'C' },
		{ "a policy on the second of three redirects parts", { "coop?v=0&h=3&p=2" }, 'C' },
		{ "a policy on the last of three redirects parts", { "coop?v=0&h=3&p=1" }, 'C' },
		{ "a redirect after same-origin-allow-popups parts", { "coop?v=2", "coop?v=2&h=1" }, 'C' },
		{ "a 404 without a policy keeps", { "coop?v=0&t=404" }, 'K' },
		{ "a 404 with same-origin parts", { "coop?v=1&t=404" }, 'C' },
		{ "a 404 with same-origin after one keeps", { "coop?v=1&t=404", "coop?v=1&t=404" }, 'K' },
		{ "a redirect to a 404 without a policy keeps", { "coop?v=0&h=1&t=404" }, 'K' },
		{ "a redirect with a policy to a 404 parts", { "coop?v=0&h=1&p=1&t=404" }, 'C' },
		{ "a document the cache answers keeps its policy", { "coop?v=1&c=1&r=A", "coop?v=0", "coop?v=1&c=1&r=A" }, 'C' },
		{ "a revalidated document keeps its policy", { "coop?v=1&e=1&r=B", "coop?v=1&e=1&r=B" }, 'K' },
		{ "going back to a page of the same policy keeps", { "coop?v=1", "coop?v=1&r=C", "back" }, 'K' },
		{ "going back to a page of a policy parts", { "coop?v=1", "coop?v=0", "back" }, 'C' },
		{ "a sandboxed document of the same policy parts", { "coop?v=1&s=1", "coop?v=1&s=1" }, 'C' },
		{ "a 204 keeps", { "coop?v=1", "204" }, 'K' },
		{ "a type with no viewer keeps", { "coop?v=1", "bad.zip" }, 'K' },
		{ "a local file keeps a window without a policy", { "coop?v=0", "local" }, 'K' },
		{ "a local file parts after same-origin", { "coop?v=1", "local" }, 'C' }
	};
	struct view_openers *openers;
	struct test_view_row before;
	const struct test_coop_case *one;
	unsigned which;
	unsigned step;
	unsigned count;
	int shown;
	int ready;
	int error;

	/* The page that opens each window and posts to it. */
	openers = instance->openers;
	ready = test_view_first(views, probes, port, "coop?v=0");

	for (which = 0U; which < sizeof(cases) / sizeof(cases[0]); which++) {
		one = &cases[which];
		count = 1U;
		while (count < VIEW_COOP_PAGES_MAX && one->pages[count] != NULL)
			count++;

		/* A window the first page opens, which shows a page without a policy. */
		error = test_view_second(instance, views, probes);
		if (!ready || error != 0) {
			test_view_check(0, one->name, "no window was opened: ready=%d error=%d", ready, error);
			return;
		}
		shown = test_coop_step(openers, views, probes, port, "coop?v=0");

		/* The pages before the last, then the row as it is before the last one. */
		for (step = 0U; step + 1U < count; step++)
			shown = test_coop_step(openers, views, probes, port, one->pages[step]) && shown;
		test_view_row_at(openers, 1U, &before);
		shown = test_coop_step(openers, views, probes, port, one->pages[count - 1U]) && shown;
		test_coop_judge(openers, views, probes, one->name, one->expect, &before, shown);
		browser_view_destroy(views[1]);
	}
}

/*
 * A new window that the first one's page opened: its about:blank and then a last
 * page, judged against what the first window shows.
 */
static void
test_coop_blank(
	struct browser_instance *instance,
	struct browser_view **views,
	struct test_view_probe *probes,
	unsigned short port,
	const char *name,
	const char *last,
	char expect)
{
	struct view_openers *openers;
	struct test_view_row before;
	struct test_view_row blanked;
	char path[128];
	char label[160];
	int shown;
	int error;

	openers = instance->openers;

	/* The first window shows a page with the policy, which opens the second. */
	snprintf(path, sizeof(path), "coop?v=1&name=%s", name);
	shown = test_view_first(views, probes, port, path);
	error = test_view_second(instance, views, probes);
	if (error != 0) {
		test_view_check(0, name, "no window was opened: error=%d", error);
		return;
	}
	test_view_row_at(openers, 1U, &before);

	/* about:blank is not judged; the last page is. */
	shown = test_coop_step(openers, views, probes, port, "about:blank") && shown;
	test_view_row_at(openers, 1U, &blanked);
	snprintf(label, sizeof(label), "coop: about:blank of a joined window keeps it (%s)", name);
	test_view_check(shown && blanked.number == before.number && blanked.group == before.group, label,
	    "number=%llu,%llu group=%llu,%llu", (unsigned long long)before.number, (unsigned long long)blanked.number,
	    (unsigned long long)before.group, (unsigned long long)blanked.group);
	shown = test_coop_step(openers, views, probes, port, last) && shown;
	test_coop_judge(openers, views, probes, name, expect, &blanked, shown);
	browser_view_destroy(views[1]);
}

/* A view that reads every page at once cannot see a response's headers, so its first web page parts it. */
static void
test_coop_at_once(
	struct browser_instance *instance,
	unsigned short port)
{
	struct view_openers *openers;
	struct test_view_probe probe;
	struct test_view_row made;
	struct test_view_row shown_row;
	struct browser_view *view;
	char url[128];
	size_t index;
	int shown;
	int error;

	openers = instance->openers;
	error = test_view_make_fetching(instance, &probe, &view, BROWSER_FETCH_AT_ONCE, 0U);
	test_view_check(error == 0, "coop: make a view that reads at once", "error=%d", error);
	if (error != 0)
		return;
	index = test_view_openers_count(openers) - 1U;
	test_view_row_at(openers, index, &made);

	/* The page shows in the call or soon after it. */
	snprintf(url, sizeof(url), "http://127.0.0.1:%u/coop?v=0&r=D", (unsigned)port);
	error = browser_view_load(view, url);
	shown = error == 0 && test_view_wait_committed(view, &probe, 1U, NULL);
	test_view_pump_ms(view, NULL, 100);
	test_view_row_at(openers, index, &shown_row);
	test_view_check(shown && shown_row.number != made.number && shown_row.group != made.group,
	    "coop: a web page read at once parts the window", "number=%llu,%llu group=%llu,%llu",
	    (unsigned long long)made.number, (unsigned long long)shown_row.number,
	    (unsigned long long)made.group, (unsigned long long)shown_row.group);
	browser_view_destroy(view);
}

/* Checks the header's reading, then moves windows through pages whose policies part them or keep them. */
static void
test_view_policies(
	struct test_server *server,
	struct browser_instance *instance,
	struct browser_view **views,
	struct test_view_probe *probes)
{
	struct view_openers *openers;
	FILE *local;
	int asked;
	int not_modified;
	int error;

	test_policy_headers();

	/* A local file, for the cases that load one. */
	local = fopen("build/tmp/browser-opener-host-test/local.html", "w");
	test_view_check(local != NULL, "coop: write the local file", "errno=%d", errno);
	if (local != NULL) {
		fputs("<!DOCTYPE html><title>L</title>" VIEW_PAGE_SCRIPT "<p>local</p>\n", local);
		fclose(local);
	}

	openers = instance->openers;
	error = test_view_make(instance, &probes[0], &views[0]);
	test_view_check(error == 0, "coop: create view 0", "error=%d", error);

	test_coop_cases(instance, views, probes, server->port);

	/* The cached document was asked for once, and the tagged one was answered once with its tag. */
	asked = portable_atomic_load(&server->coop_asked, PORTABLE_RELAXED);
	test_view_check(asked == 1, "coop: the cached document is asked for once", "asked=%d", asked);
	not_modified = portable_atomic_load(&server->coop_not_modified, PORTABLE_RELAXED);
	test_view_check(not_modified == 1, "coop: the tagged document is revalidated once", "not_modified=%d", not_modified);

	test_coop_blank(instance, views, probes, server->port, "kept-by-same-origin", "coop?v=1", 'K');
	test_coop_blank(instance, views, probes, server->port, "parted-by-no-policy", "coop?v=0", 'C');
	test_coop_at_once(instance, server->port);

	browser_view_destroy(views[0]);
	test_view_check(test_view_openers_count(openers) == 0U, "coop: windows closed with no row left", "rows=%zu",
	    test_view_openers_count(openers));
}

/* Records whether the second window's row holds an address and its origin. */
static void
test_view_addressed(
	struct view_openers *openers,
	const char *name,
	const char *url,
	const char *origin,
	int passed)
{
	struct test_view_row row;
	int same_url;
	int same_origin;

	test_view_row_at(openers, 1U, &row);
	same_url = strcmp(row.url, url) == 0;
	same_origin = strcmp(row.origin, origin) == 0;
	test_view_check(passed && same_url && same_origin, name, "url=%s origin=%s", row.url, row.origin);
}

/*
 * The address the registry holds for a window that a redirect took elsewhere: the final one of a fetched page,
 * with its own origin, and no address of another origin for a page read at once and published with the URL asked for.
 */
static void
test_view_redirects(
	struct browser_instance *instance,
	struct browser_view **views,
	struct test_view_probe *probes,
	unsigned short port)
{
	struct view_openers *openers;
	struct test_view_row row;
	char here[64];
	char there[64];
	char url[96];
	char page[96];
	int error;
	int ok;
	int same_url;
	int same_origin;

	openers = instance->openers;
	snprintf(here, sizeof(here), "http://127.0.0.1:%u", (unsigned)port);
	snprintf(there, sizeof(there), "http://localhost:%u", (unsigned)port);

	/* A fetched page: the redirect within the origin, and the one to another. */
	error = test_view_make(instance, &probes[0], &views[0]);
	test_view_check(error == 0, "redirect: create view 0", "error=%d", error);
	error = test_view_make(instance, &probes[1], &views[1]);
	test_view_check(error == 0, "redirect: create view 1", "error=%d", error);
	ok = test_view_go_commit(views, probes, port, "hop-same") && test_view_wait_held(openers, views, 0);
	snprintf(url, sizeof(url), "%s/b.html", here);
	test_view_addressed(openers, "redirect: fetched within an origin", url, here, ok);
	ok = test_view_go_commit(views, probes, port, "hop-cross") && test_view_wait_held(openers, views, 0);
	snprintf(url, sizeof(url), "%s/b.html", there);
	test_view_addressed(openers, "redirect: fetched to another origin", url, there, ok);

	/* Published and not shown yet, the address already is the final one, with the origin it goes with. */
	error = test_view_go(views[1], port, "hop-hold");
	ok = error == 0 && test_view_wait_held(openers, views, 1);
	test_view_row_at(openers, 1U, &row);
	snprintf(page, sizeof(page), "%s/hold-script.html", there);
	same_url = strcmp(row.coming_url, page) == 0;
	same_origin = strcmp(row.coming_origin, there) == 0;
	test_view_check(ok && same_url && same_origin, "redirect: published with the final address",
	    "url=%s origin=%s", row.coming_url, row.coming_origin);
	ok = test_view_wait_held(openers, views, 0);
	test_view_pump_ms(views[0], views[1], 60);
	test_view_addressed(openers, "redirect: shown with the final address", page, there, ok);
	browser_view_destroy(views[1]);

	/* A page read at once is published with the URL asked for: within its origin it moves to the final one. */
	error = test_view_make_fetching(instance, &probes[1], &views[1], BROWSER_FETCH_AT_ONCE, 0U);
	test_view_check(error == 0, "redirect: create a view read at once", "error=%d", error);
	ok = test_view_go_commit(views, probes, port, "hop-same") && test_view_wait_held(openers, views, 0);
	snprintf(url, sizeof(url), "%s/b.html", here);
	test_view_addressed(openers, "redirect: read at once within an origin", url, here, ok);
	browser_view_destroy(views[1]);

	/* Taken to another origin, its address is not told: the registry holds the origin of the URL asked for. */
	error = test_view_make_fetching(instance, &probes[1], &views[1], BROWSER_FETCH_AT_ONCE, 0U);
	test_view_check(error == 0, "redirect: create a second view read at once", "error=%d", error);
	ok = test_view_go_commit(views, probes, port, "hop-cross") && test_view_wait_held(openers, views, 0);
	test_view_addressed(openers, "redirect: read at once to another origin", "about:blank", here, ok);
	browser_view_destroy(views[1]);
	browser_view_destroy(views[0]);
}

/* Writes a complete HTTP response to a connected socket and ignores peer reset. */
static void
test_server_write_all(
	int fd,
	const char *bytes,
	size_t length)
{
	size_t sent;
	ssize_t wrote;

	sent = 0U;
	while (sent < length) {
		wrote = write(fd, bytes + sent, length - sent);
		if (wrote <= 0)
			break;
		sent += (size_t)wrote;
	}
}

/* Parses one HTTP request line and either replies immediately or queues a delayed reply. */
static void
test_server_handle(
	struct test_server *server,
	int client)
{
	static const char resp_sheet[] =
		"HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nCache-Control: no-store\r\nContent-Length: 79\r\nConnection: close\r\n\r\n"
		"<!DOCTYPE html><title>S</title><link rel=stylesheet href=/slow.css><p>sheet</p>";
	static const char resp_slow_css[] =
		"HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: 19\r\nConnection: close\r\n\r\n"
		"body { margin: 0; }";
	static const char resp_204[] =
		"HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n";
	static const char resp_archive[] =
		"HTTP/1.1 200 OK\r\nContent-Type: application/zip\r\nCache-Control: no-store\r\nContent-Length: 24\r\nConnection: close\r\n\r\n"
		"PK\x03\x04 BROKEN-CONTENT-....";
	char request[VIEW_SERVER_REQUEST_MAX];
	char hop[VIEW_SERVER_REPLY_MAX];
	const char *reply;
	const char *found;
	const char *host;
	const char *target;
	size_t length;
	ssize_t got;
	long long delay_ms;

	/* Reads the request header (short non-blocking poll so a silent peer never stalls). */
	got = read(client, request, sizeof(request) - 1U);
	if (got <= 0) {
		close(client);
		return;
	}
	request[got] = '\0';

	/* Redirects of one hop, to the same origin or to the other one, to a page or to one that waits for its script. */
	found = strstr(request, "GET /hop-");
	if (found != NULL) {
		host = strncmp(found + 9, "cross", 5U) == 0 || strncmp(found + 9, "hold", 4U) == 0 ? "localhost" : "127.0.0.1";
		target = strncmp(found + 9, "hold", 4U) == 0 ? "hold-script.html" : "b.html";
		snprintf(hop, sizeof(hop),
		    "HTTP/1.1 302 Found\r\nLocation: http://%s:%u/%s\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
		    host, (unsigned)server->port, target);
		test_server_write_all(client, hop, strlen(hop));
		close(client);
		return;
	}

	/* The pages of the policy checks are built from their query. */
	if (strncmp(request, "GET /coop?", 10U) == 0) {
		test_server_coop(server, client, request);
		return;
	}

	/* Selects the canned response matching the requested path, and how long it waits. */
	delay_ms = 0LL;
	reply = server->page_a;
	length = strlen(server->page_a);
	if (strstr(request, "GET /b.html") != NULL) {
		reply = server->page_b;
		length = strlen(server->page_b);
	} else if (strstr(request, "GET /sheet.html") != NULL) {
		reply = resp_sheet;
		length = sizeof(resp_sheet) - 1U;
	} else if (strstr(request, "GET /slow.html") != NULL) {
		reply = server->page_b;
		length = strlen(server->page_b);
		delay_ms = strstr(request, "GET /slow.html?wait=1") != NULL ? VIEW_SERVER_HOLD_MS : VIEW_SERVER_DELAY_MS;
	} else if (strstr(request, "GET /slow.css?wait=1") != NULL) {
		reply = server->held_css;
		length = strlen(server->held_css);
		delay_ms = VIEW_SERVER_HOLD_MS;
	} else if (strstr(request, "GET /slow.css") != NULL) {
		reply = resp_slow_css;
		length = sizeof(resp_slow_css) - 1U;
		delay_ms = VIEW_SERVER_DELAY_MS;
	} else if (strstr(request, "GET /slow.js") != NULL) {
		reply = server->slow_js;
		length = strlen(server->slow_js);
		delay_ms = VIEW_SERVER_HOLD_MS;
	} else if (strstr(request, "GET /hold-sheet.html") != NULL) {
		reply = server->hold_sheet;
		length = strlen(server->hold_sheet);
	} else if (strstr(request, "GET /hold-script.html") != NULL) {
		reply = server->hold_script;
		length = strlen(server->hold_script);
	} else if (strstr(request, "GET /self.html") != NULL) {
		reply = server->self_page;
		length = strlen(server->self_page);
	} else if (strstr(request, "GET /204") != NULL) {
		reply = resp_204;
		length = sizeof(resp_204) - 1U;
	} else if (strstr(request, "GET /bad.zip") != NULL) {
		reply = resp_archive;
		length = sizeof(resp_archive) - 1U;
	}

	/* Queues delayed replies when capacity allows, else answers immediately. */
	if (delay_ms != 0LL && server->pending_count < VIEW_SERVER_PENDING_MAX) {
		server->pending[server->pending_count].fd = client;
		server->pending[server->pending_count].ready_ms = test_view_now_ms() + delay_ms;
		server->pending[server->pending_count].response = reply;
		server->pending[server->pending_count].length = length;
		server->pending_count++;
		return;
	}

	/* Sends the immediate response and closes the socket. */
	test_server_write_all(client, reply, length);
	close(client);
}

/* Single-thread loopback HTTP server serving immediate and delayed endpoints. */
static void
test_server_run(
	void *argument)
{
	struct test_server *server;
	struct pollfd fds[1];
	int64_t now;
	size_t i;
	int client;
	int ready;

	server = argument;
	while (!portable_atomic_load(&server->stop, PORTABLE_ACQUIRE)) {
		fds[0].fd = server->listener;
		fds[0].events = POLLIN;
		fds[0].revents = 0;
		ready = poll(fds, 1U, 5);
		if (ready > 0 && (fds[0].revents & POLLIN) != 0) {
			client = accept(server->listener, NULL, NULL);
			if (client >= 0)
				test_server_handle(server, client);
		}

		/* Flushes any delayed responses whose deadline has passed. */
		now = test_view_now_ms();
		i = 0U;
		while (i < server->pending_count) {
			if (now >= server->pending[i].ready_ms) {
				test_server_write_all(server->pending[i].fd, server->pending[i].response, server->pending[i].length);
				close(server->pending[i].fd);
				server->pending_count--;
				server->pending[i] = server->pending[server->pending_count];
			} else {
				i++;
			}
		}
	}

	/* Closes any delayed client sockets left at shutdown. */
	for (i = 0U; i < server->pending_count; i++)
		close(server->pending[i].fd);
	server->pending_count = 0U;
}

/* Starts the loopback HTTP server on an ephemeral port. */
static int
test_server_start(
	struct test_server *server)
{
	struct sockaddr_in address;
	socklen_t length;
	int error;

	memset(server, 0, sizeof(*server));
	server->listener = socket(AF_INET, SOCK_STREAM, 0);
	if (server->listener < 0)
		return errno;
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind(server->listener, (struct sockaddr *)&address, sizeof(address)) != 0 ||
	    listen(server->listener, 128) != 0) {
		close(server->listener);
		return errno;
	}
	length = sizeof(address);
	if (getsockname(server->listener, (struct sockaddr *)&address, &length) != 0) {
		close(server->listener);
		return errno;
	}
	server->port = ntohs(address.sin_port);

	/* The pages that wait, built once so their lengths are counted. */
	test_server_reply(server->hold_sheet, "text/html", "Cache-Control: no-store\r\n",
	    VIEW_PAGE_SCRIPT "<link rel=stylesheet href=/slow.css?wait=1><p>x</p>");
	test_server_reply(server->hold_script, "text/html", "Cache-Control: no-store\r\n",
	    VIEW_PAGE_SCRIPT "<script src=/slow.js></script><p>x</p>");
	test_server_reply(server->self_page, "text/html", "Cache-Control: no-store\r\n",
	    VIEW_PAGE_SCRIPT "<script>location.replace('/b.html?self')</script><script src=/slow.js></script>");

	/* What they wait for, and the pages that wait for nothing. */
	test_server_reply(server->slow_js, "text/javascript", "Cache-Control: no-store\r\n", "1+1;");
	test_server_reply(server->held_css, "text/css", "Cache-Control: no-store\r\n", "body { margin: 0; }");
	test_server_reply(server->page_a, "text/html", "", "<!DOCTYPE html><title>A</title>" VIEW_PAGE_SCRIPT "<p>pageA</p>");
	test_server_reply(server->page_b, "text/html", "", "<!DOCTYPE html><title>B</title>" VIEW_PAGE_SCRIPT "<p>pageB</p>");

	/* Starts the single server thread. */
	error = wb_thread_start("opener-srv", WB_SCRIPT_STACK_32, test_server_run, server, &server->thread);
	if (error != 0) {
		close(server->listener);
		return error;
	}
	return 0;
}

/* Writes a response, with what its header says of caches ("" for nothing), into a buffer of VIEW_SERVER_REPLY_MAX bytes. */
static void
test_server_reply(
	char *reply,
	const char *type,
	const char *cache,
	const char *body)
{
	snprintf(reply, VIEW_SERVER_REPLY_MAX,
	    "HTTP/1.1 200 OK\r\nContent-Type: %s\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
	    type, cache, strlen(body), body);
}

/* Stops and joins the loopback HTTP server. */
static void
test_server_stop(
	struct test_server *server)
{
	portable_atomic_store(&server->stop, 1, PORTABLE_RELEASE);
	wb_thread_join(&server->thread);
	close(server->listener);
}

/* Runs the two-view 200-cycle lifecycle stress test in one shared instance. */
int
main(
	void)
{
	struct test_server server;
	struct browser_instance_options inst_opts;
	struct browser_instance *instance;
	struct browser_view *views[2];
	struct test_view_probe probes[2];
	struct test_view_row first_row;
	struct test_view_row second_row;
	char url[256];
	size_t total;
	size_t rows;
	unsigned i;
	unsigned idx;
	unsigned before_c;
	unsigned before_s;
	unsigned before_f;
	unsigned ok_count;
	int error;
	int done;

	/* Ignores SIGPIPE when a view stops a load and closes its socket mid-response. */
	signal(SIGPIPE, SIG_IGN);

	/* Installs the POSIX thread table and starts the local test server. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0 && error != EBUSY) {
		printf("FAIL view: threads_set error=%d\n", error);
		return 1;
	}
	error = test_server_start(&server);
	if (error != 0) {
		printf("FAIL view: server_start error=%d\n", error);
		return 1;
	}

	/* Creates one browser_instance shared by both views. */
	memset(&inst_opts, 0, sizeof(inst_opts));
	inst_opts.version = BROWSER_API_VERSION;
	error = browser_instance_create(&inst_opts, &instance);
	test_view_check(error == 0 && instance != NULL, "view: create shared instance", "error=%d", error);
	if (error != 0) {
		test_server_stop(&server);
		return 1;
	}
	rows = test_view_openers_count(instance->openers);
	test_view_check(rows == 0U, "view: empty registry before views", "rows=%zu", rows);

	/* The loads that change what a window's row may be delivered to, on two windows of their own. */
	test_view_moves(instance, views, probes, server.port);

	/* The policies of the pages two windows show, and the numbers and groups they keep or lose. */
	test_view_policies(&server, instance, views, probes);

	/* The addresses the rows hold where redirects end. */
	test_view_redirects(instance, views, probes, server.port);

	/* Creates two own-thread views in the same instance. */
	error = test_view_make(instance, &probes[0], &views[0]);
	test_view_check(error == 0, "view: create view 0", "error=%d", error);
	error = test_view_make(instance, &probes[1], &views[1]);
	test_view_check(error == 0, "view: create view 1", "error=%d", error);
	rows = test_view_openers_count(instance->openers);
	test_view_check(rows == 2U, "view: registry has 2 rows for 2 views", "rows=%zu", rows);

	/* 1. Navigate 200 times across both views. */
	ok_count = 0U;
	for (i = 0U; i < VIEW_STRESS_CYCLES; i++) {
		idx = i & 1U;
		before_c = probes[idx].committed;
		snprintf(url, sizeof(url), "http://127.0.0.1:%u/%s?n=%u",
		    (unsigned)server.port, (i & 2U) == 0U ? "a.html" : "b.html", i);
		error = browser_view_load(views[idx], url);
		if (error == 0 && test_view_wait_committed(views[idx], &probes[idx], before_c + 1U, views[idx ^ 1U]))
			ok_count++;
	}
	test_view_check(ok_count == VIEW_STRESS_CYCLES && test_view_openers_count(instance->openers) == 2U,
	    "view: navigate 200 times", "ok=%u rows=%zu", ok_count, test_view_openers_count(instance->openers));

	/* 2. Back 200 times across both views (navigate forward then go(-1)). */
	ok_count = 0U;
	for (i = 0U; i < VIEW_STRESS_CYCLES; i++) {
		idx = i & 1U;
		before_c = probes[idx].committed;
		snprintf(url, sizeof(url), "http://127.0.0.1:%u/b.html?back=%u", (unsigned)server.port, i);
		error = browser_view_load(views[idx], url);
		if (error != 0 || !test_view_wait_committed(views[idx], &probes[idx], before_c + 1U, views[idx ^ 1U]))
			continue;
		before_c = probes[idx].committed;
		error = browser_view_go(views[idx], -1);
		if (error == 0 && test_view_wait_committed(views[idx], &probes[idx], before_c + 1U, views[idx ^ 1U]))
			ok_count++;
	}
	test_view_check(ok_count == VIEW_STRESS_CYCLES && test_view_openers_count(instance->openers) == 2U,
	    "view: back 200 times", "ok=%u rows=%zu", ok_count, test_view_openers_count(instance->openers));

	/* 3. Stop load 200 times (alternating slow response and slow-stylesheet published page). */
	ok_count = 0U;
	for (i = 0U; i < VIEW_STRESS_CYCLES; i++) {
		idx = i & 1U;
		snprintf(url, sizeof(url), "http://127.0.0.1:%u/%s?stop=%u",
		    (unsigned)server.port, (i & 2U) == 0U ? "slow.html" : "sheet.html", i);
		error = browser_view_load(views[idx], url);
		if (error == 0) {
			test_view_pump_ms(views[0], views[1], (i & 2U) == 0U ? 2 : 5);
			browser_view_stop(views[idx]);
			test_view_pump_ms(views[0], views[1], 2);
			ok_count++;
		}
	}
	/* Confirms both views remain responsive after 200 stops. */
	for (idx = 0U; idx < 2U; idx++) {
		before_c = probes[idx].committed;
		snprintf(url, sizeof(url), "http://127.0.0.1:%u/a.html?afterstop=%u", (unsigned)server.port, idx);
		(void)browser_view_load(views[idx], url);
		done = test_view_wait_committed(views[idx], &probes[idx], before_c + 1U, views[idx ^ 1U]);
		if (!done)
			ok_count = 0U;
	}
	test_view_check(ok_count == VIEW_STRESS_CYCLES && test_view_openers_count(instance->openers) == 2U,
	    "view: stop load 200 times", "ok=%u rows=%zu", ok_count, test_view_openers_count(instance->openers));

	/* 4. HTTP 204 No Content 200 times across both views. */
	ok_count = 0U;
	for (i = 0U; i < VIEW_STRESS_CYCLES; i++) {
		idx = i & 1U;
		before_s = probes[idx].stopped;
		before_f = probes[idx].failed;
		before_c = probes[idx].committed;
		snprintf(url, sizeof(url), "http://127.0.0.1:%u/204?n=%u", (unsigned)server.port, i);
		error = browser_view_load(views[idx], url);
		if (error == 0 && test_view_wait_load_end(views[idx], &probes[idx], before_s, before_f, before_c, views[idx ^ 1U]))
			ok_count++;
	}
	test_view_check(ok_count == VIEW_STRESS_CYCLES && test_view_openers_count(instance->openers) == 2U,
	    "view: HTTP 204 200 times", "ok=%u rows=%zu", ok_count, test_view_openers_count(instance->openers));

	/* 5. A type with no viewer 200 times across both views: the load ends without making a page. */
	ok_count = 0U;
	for (i = 0U; i < VIEW_STRESS_CYCLES; i++) {
		idx = i & 1U;
		before_s = probes[idx].stopped;
		before_f = probes[idx].failed;
		before_c = probes[idx].committed;
		snprintf(url, sizeof(url), "http://127.0.0.1:%u/bad.zip?n=%u", (unsigned)server.port, i);
		error = browser_view_load(views[idx], url);
		if (error == 0 && test_view_wait_load_end(views[idx], &probes[idx], before_s, before_f, before_c, views[idx ^ 1U]))
			ok_count++;
	}
	test_view_check(ok_count == VIEW_STRESS_CYCLES && test_view_openers_count(instance->openers) == 2U,
	    "view: a type with no viewer 200 times", "ok=%u rows=%zu", ok_count, test_view_openers_count(instance->openers));

	/* A load that fails, 200 times: each window stays open to delivery. */
	ok_count = 0U;
	for (i = 0U; i < VIEW_STRESS_CYCLES; i++) {
		idx = i & 1U;
		before_s = probes[idx].stopped;
		before_f = probes[idx].failed;
		before_c = probes[idx].committed;
		error = browser_view_load(views[idx], "/nonexistent/x.html");
		if (error == 0 && test_view_wait_load_end(views[idx], &probes[idx], before_s, before_f, before_c, views[idx ^ 1U]))
			ok_count++;
	}
	test_view_pump_ms(views[0], views[1], 100);
	test_view_row_at(instance->openers, 0U, &first_row);
	test_view_row_at(instance->openers, 1U, &second_row);
	test_view_check(ok_count == VIEW_STRESS_CYCLES && first_row.held == 0 && first_row.state == (int)OPENER_LIVE &&
	    second_row.held == 0 && second_row.state == (int)OPENER_LIVE,
	    "view: missing local file 200 times", "ok=%u held=%d,%d state=%d,%d",
	    ok_count, first_row.held, second_row.held, first_row.state, second_row.state);

	/* Destroys the long-lived pair and checks that the registry drops to zero rows. */
	browser_view_destroy(views[0]);
	browser_view_destroy(views[1]);
	rows = test_view_openers_count(instance->openers);
	wb_mutex_lock(&instance->openers->lock);

	total = instance->openers->total_bytes;

	wb_mutex_unlock(&instance->openers->lock);
	test_view_check(rows == 0U && total == 0U &&
	    portable_atomic_load(&test_view_made, PORTABLE_RELAXED) == portable_atomic_load(&test_view_freed, PORTABLE_RELAXED),
	    "view: registry empty after closing initial pair", "rows=%zu bytes=%zu made=%d freed=%d", rows, total,
	    portable_atomic_load(&test_view_made, PORTABLE_RELAXED), portable_atomic_load(&test_view_freed, PORTABLE_RELAXED));

	/* 6. Create and close two views in the shared instance 200 times (mixing loaded and mid-load closes). */
	ok_count = 0U;
	for (i = 0U; i < VIEW_STRESS_CYCLES; i++) {
		views[0] = NULL;
		views[1] = NULL;
		error = test_view_make(instance, &probes[0], &views[0]);
		if (error != 0)
			break;
		error = test_view_make(instance, &probes[1], &views[1]);
		if (error != 0) {
			browser_view_destroy(views[0]);
			break;
		}
		if (test_view_openers_count(instance->openers) != 2U) {
			browser_view_destroy(views[0]);
			browser_view_destroy(views[1]);
			break;
		}
		snprintf(url, sizeof(url), "http://127.0.0.1:%u/%s?close=%u",
		    (unsigned)server.port, (i & 1U) == 0U ? "a.html" : "slow.html", i);
		(void)browser_view_load(views[0], url);
		snprintf(url, sizeof(url), "http://127.0.0.1:%u/%s?close2=%u",
		    (unsigned)server.port, (i & 1U) == 0U ? "sheet.html" : "b.html", i);
		(void)browser_view_load(views[1], url);
		if ((i & 1U) == 0U)
			(void)test_view_wait_committed(views[0], &probes[0], 1U, views[1]);
		else
			test_view_pump_ms(views[0], views[1], 2);
		browser_view_destroy(views[0]);
		browser_view_destroy(views[1]);
		if (test_view_openers_count(instance->openers) != 0U)
			break;
		ok_count++;
	}
	rows = test_view_openers_count(instance->openers);
	test_view_check(ok_count == VIEW_STRESS_CYCLES && rows == 0U,
	    "view: open and close 2-view pairs 200 times with 0 rows left", "ok=%u rows=%zu", ok_count, rows);

	/* Destroys the shared instance and stops the test server. */
	error = browser_instance_destroy(instance);
	test_view_check(error == 0, "view: destroy shared instance", "error=%d", error);
	test_server_stop(&server);

	/* Reports the summary and exit status. */
	printf("browser-opener-view-test: %u checks, %u failed\n", test_view_checks, test_view_failures);
	if (test_view_failures != 0U)
		return 1;

	/* Succeeded: all two-view stress checks passed with zero rows remaining. */
	return 0;
}

#else /* !OPENER_VIEW_TEST */

#ifdef OPENER_TEST_ALLOC
#include <stddef.h>

void *opener_test_malloc(size_t size);
void *opener_test_calloc(size_t count, size_t size);
void *opener_test_realloc(void *pointer, size_t size);
#endif

#ifdef OPENER_TEST_INTERNALS
#include "view/opener.c"
#else
#include "view/opener.h"
#include "base/thread.h"
#endif

#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <browser/browser.h>

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Number of worker threads in the concurrent registry stress test. */
#define TEST_THREADS		8U

/* Iterations each worker thread executes in the concurrent stress test. */
#define TEST_THREAD_ROUNDS	300U

/* Shared ring of recently published window numbers for concurrent workers. */
#define TEST_SHARED_NUMBERS	32U

/* Threads and rounds of the navigation stress test. */
#define TEST_HAMMER_SENDERS	4U
#define TEST_HAMMER_WINDOWS	4U
#define TEST_HAMMER_ROUNDS	2000U

/* The mark a live window of the navigation stress test carries, cleared once it left. */
#define TEST_HAMMER_MARK	0x77a1U

/* Total check and failure counters for the current test run. */
static unsigned test_checks;
static unsigned test_failures;

/* Active registry queried inside payload release callbacks to detect lock-held releases. */
static struct view_openers *test_release_probe;

/*
 * Fake view context passed to the registry as an opaque pointer.
 *
 * ring_count tracks how many times the registry woke this context, and left
 * is set immediately after opener_leave returns so any late wake is caught.
 */
struct test_view_ctx {
	int ring_count;
	int left;
	int after_leave;
};

/*
 * Tracked payload verifying that every parcel is released exactly once and
 * always outside the registry lock.
 */
struct test_token {
	int id;
	int releases;
	int lock_probe;
};

/*
 * Shared state for the 8-thread concurrency stress test.
 */
struct test_race_shared {
	struct view_openers *openers;
	struct wb_mutex numbers_lock;
	uint64_t numbers[TEST_SHARED_NUMBERS];
	size_t next_slot;
	int ring_after_leave;
	int unexpected_errors;
	int release_count;
	int created_count;
	int started_threads;
};

/*
 * Per-thread argument for the 8-thread concurrency stress test.
 */
struct test_race_worker {
	struct test_race_shared *shared;
	unsigned index;
};

/*
 * Dynamically allocated payload for the concurrency stress test.
 */
struct test_race_payload {
	struct test_race_shared *shared;
	int freed;
};

/* A window of the navigation stress test, which the ring callback is given. */
struct test_hammer_window {
	struct test_hammer *shared;
	unsigned mark;
};

/*
 * Shared state of the navigation stress test.  The ring counters are plain: the
 * registry rings only under its lock, which TSan holds it to.
 */
struct test_hammer {
	struct view_openers *openers;
	struct test_hammer_window parent;
	uint64_t numbers[TEST_HAMMER_WINDOWS];
	int stop;
	unsigned rings;
	unsigned stray_rings;
	int made;
	int freed;
	int posts;
	int navigations;
	int takes;
	int errors;
};

/* Per-thread argument of the navigation stress test. */
struct test_hammer_worker {
	struct test_hammer *shared;
	unsigned index;
};

/* The payload of one parcel of the navigation stress test. */
struct test_hammer_payload {
	struct test_hammer *shared;
};

#ifdef OPENER_TEST_ALLOC
/* Allocation countdown for deterministic fault injection (0 means fail next, < 0 disables). */
static int test_alloc_fail_in = -1;
static int test_alloc_calls;
static int test_alloc_injected;
#endif

static void test_check(int passed, const char *name, const char *format, ...);
static void test_fake_ring(void *context);
static void test_token_init(struct test_token *token, int id, int lock_probe);
static void test_token_release(void *payload);
static struct opener_parcel test_make_parcel(struct test_token *token, size_t bytes);

#if !defined(OPENER_TEST_ALLOC) && !defined(OPENER_TEST_INTERNALS)
static void test_reservation_and_drop(void);
static void test_isolation_and_closed(void);
static void test_sender_leave_delivery(void);
static void test_state_matrix(void);
static void test_limits(void);
static void test_release_all_paths(void);
static void test_race_ring(void *context);
static void test_race_payload_release(void *payload);
static uint32_t test_prng_next(uint32_t *state);
static void test_race_remember(struct test_race_shared *shared, uint64_t number);
static uint64_t test_race_pick(struct test_race_shared *shared, uint32_t *rng);
static void test_race_thread(void *argument);
static void test_concurrency(void);
static void test_hammer_ring(void *context);
static void test_hammer_release(void *payload);
static void test_hammer_sender(void *argument);
static void test_hammer_take(struct test_hammer *shared, struct test_hammer_window *window);
static void test_hammer_child(void *argument);
static void test_navigation_concurrency(void);
#endif

#ifdef OPENER_TEST_ALLOC
static void test_alloc_arm(int skip);
static void test_alloc_disarm(void);
static void test_allocation_failures(void);
#endif

#ifdef OPENER_TEST_INTERNALS
static size_t test_openers_row_count(struct view_openers *openers);
static size_t test_openers_total_bytes(struct view_openers *openers);
static void test_internal_closing_and_group_filter(void);
static void test_internal_bridge_parcels(void);
static size_t test_openers_post_volume(struct view_openers *openers, const struct test_view_ctx *view, size_t *count);
static void test_internal_navigation_bytes(void);
static void test_arrival_fill(struct opener_arrival *arrival, enum opener_policy policy, const char *origin);
static void test_openers_row(struct view_openers *openers, const struct test_view_ctx *view, struct opener_window *row);
static void test_policy_pair(struct view_openers **openers, struct test_view_ctx *parent, struct test_view_ctx *child, const struct opener_arrival *first, uint64_t *number);
static void test_policy_end(struct view_openers *openers, struct test_view_ctx *parent, struct test_view_ctx *child);
static void test_internal_policy_matrix(void);
static void test_internal_policy_cases(void);
static void test_show_page(struct view_openers *openers, struct test_view_ctx *view, const char *origin, const char *url);
static void test_asking_setup(struct view_openers **openers, struct test_view_ctx *a, struct test_view_ctx *b, uint64_t *number_a, uint64_t *number_b);
static void test_asking_end(struct view_openers *openers, struct test_view_ctx *a, struct test_view_ctx *b, const char *name);
static void test_asking_url(struct view_openers *openers, struct test_view_ctx *from, uint64_t number, const char *origin, int expect, const char *text, const char *name);
static void test_internal_addresses(void);
static void test_internal_opener_tie(void);
static void test_internal_navigation_rights(void);
static void test_internal_closing_rights(void);
static void test_internal_publish_parted(void);
static void test_internal_closing_order(void);
#endif

#ifdef OPENER_TEST_ALLOC
/*
 * Wraps malloc for allocation failure injection in the fault-injection build.
 */
void *
opener_test_malloc(
	size_t size)
{
	/* Counts every allocation attempt and injects NULL when the countdown hits zero. */
	if (test_alloc_fail_in >= 0) {
		test_alloc_calls++;
		if (test_alloc_fail_in == 0) {
			test_alloc_fail_in = -1;
			test_alloc_injected = 1;
			return NULL;
		}
		test_alloc_fail_in--;
	}

	/* Delegates ordinary allocation to the C library. */
	return (malloc)(size);
}

/*
 * Wraps calloc for allocation failure injection in the fault-injection build.
 */
void *
opener_test_calloc(
	size_t count,
	size_t size)
{
	/* Counts every allocation attempt and injects NULL when the countdown hits zero. */
	if (test_alloc_fail_in >= 0) {
		test_alloc_calls++;
		if (test_alloc_fail_in == 0) {
			test_alloc_fail_in = -1;
			test_alloc_injected = 1;
			return NULL;
		}
		test_alloc_fail_in--;
	}

	/* Delegates ordinary zeroed allocation to the C library. */
	return (calloc)(count, size);
}

/*
 * Wraps realloc for allocation failure injection in the fault-injection build.
 */
void *
opener_test_realloc(
	void *pointer,
	size_t size)
{
	/* Counts every allocation attempt and injects NULL when the countdown hits zero. */
	if (test_alloc_fail_in >= 0) {
		test_alloc_calls++;
		if (test_alloc_fail_in == 0) {
			test_alloc_fail_in = -1;
			test_alloc_injected = 1;
			return NULL;
		}
		test_alloc_fail_in--;
	}

	/* Delegates ordinary resize to the C library. */
	return (realloc)(pointer, size);
}
#endif

/*
 * Runs all configured host unit tests for the opener registry.
 */
int
main(
	void)
{
	int error;

	/* Installs the POSIX thread table required by base/thread.c. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0 && error != EBUSY) {
		printf("FAIL threads_set: error=%d\n", error);
		return 1;
	}

#ifdef OPENER_TEST_ALLOC
	/* Runs deterministic allocation failure injection across all fallible calls. */
	test_allocation_failures();
#elif defined(OPENER_TEST_INTERNALS)
	/* Runs internal state, CLOSING, and group-mismatch delivery checks. */
	test_internal_closing_and_group_filter();
	test_internal_bridge_parcels();

	/* Runs the checks of the bytes a remembered navigation holds against the instance limit. */
	test_internal_navigation_bytes();

	/* Runs every pair of policies against the table of which windows stay together. */
	test_internal_policy_matrix();

	/* Runs the checks of what parting a window from its group does to its queues and limits. */
	test_internal_policy_cases();

	/* Runs the checks of what a window is told of another: its address, its opener, and whether it may be navigated or closed. */
	test_internal_addresses();
	test_internal_opener_tie();
	test_internal_navigation_rights();
	test_internal_closing_rights();
	test_internal_publish_parted();
	test_internal_closing_order();
#else
	/* Runs the full public registry unit test suite and 8-thread concurrency test. */
	test_reservation_and_drop();
	test_isolation_and_closed();
	test_sender_leave_delivery();
	test_state_matrix();
	test_limits();
	test_release_all_paths();
	test_concurrency();

	/* Runs windows that come and go while other threads post and navigate to them. */
	test_navigation_concurrency();
#endif

	/* Reports the summary line and exit status. */
	printf("browser-opener-host-test: %u checks, %u failed\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* Records one check outcome and prints its diagnostic line. */
static void
test_check(
	int passed,
	const char *name,
	const char *format,
	...)
{
	va_list arguments;

	/* Updates totals and prints PASS or FAIL with details. */
	test_checks++;
	if (!passed)
		test_failures++;
	printf("%s %s: ", passed ? "PASS" : "FAIL", name);
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	printf("\n");
	fflush(stdout);
}

/* Counts wake calls on a fake view context and flags any wake after leave. */
static void
test_fake_ring(
	void *context)
{
	struct test_view_ctx *view;

	/* Records the wake on the fake context. */
	view = context;
	view->ring_count++;
	if (view->left)
		view->after_leave++;
}

/* Initializes a tracked payload token. */
static void
test_token_init(
	struct test_token *token,
	int id,
	int lock_probe)
{
	token->id = id;
	token->releases = 0;
	token->lock_probe = lock_probe;
}

/* Tracks payload release count and verifies the registry lock is not held. */
static void
test_token_release(
	void *payload)
{
	struct test_token *token;

	/* Increments the release counter for this token. */
	token = payload;
	token->releases++;

	/* Re-entering the registry via opener_drop deadlocks immediately if the lock were still held. */
	if (token->lock_probe && test_release_probe != NULL)
		opener_drop(test_release_probe, 999999999ULL);
}

/* Builds a parcel descriptor backed by a tracked token. */
static struct opener_parcel
test_make_parcel(
	struct test_token *token,
	size_t bytes)
{
	struct opener_parcel parcel;

	memset(&parcel, 0, sizeof(parcel));
	parcel.bytes = bytes;
	parcel.payload = token;
	parcel.release = test_token_release;
	return parcel;
}

#if !defined(OPENER_TEST_ALLOC) && !defined(OPENER_TEST_INTERNALS)
/* Tests reservation claiming, dropping, double-drop, post-claim drop, and stale-number enter. */
static void
test_reservation_and_drop(void)
{
	struct view_openers *openers;
	struct test_view_ctx parent;
	struct test_view_ctx child;
	struct test_view_ctx orphan;
	struct test_token token_a;
	struct test_token token_b;
	struct test_token token_c;
	struct opener_parcel parcel;
	struct opener_parcel out;
	uint64_t num_child;
	uint64_t num_dropped;
	int error;
	int took;

	/* Creates the registry and enters the parent window. */
	memset(&parent, 0, sizeof(parent));
	memset(&child, 0, sizeof(child));
	memset(&orphan, 0, sizeof(orphan));
	error = view_openers_create(&openers);
	test_check(error == 0 && openers != NULL, "reserve: create registry", "error=%d", error);
	test_release_probe = openers;

	/* Parent cannot reserve before entering or while held. */
	error = opener_reserve(openers, &parent, &num_child);
	test_check(error == ENOENT && num_child == 0U, "reserve: unknown context returns ENOENT", "error=%d num=%llu", error, (unsigned long long)num_child);

	error = opener_enter(openers, 0U, test_fake_ring, &parent);
	test_check(error == 0, "reserve: parent enter", "error=%d", error);
	error = opener_reserve(openers, &parent, &num_child);
	test_check(error == EAGAIN && num_child == 0U, "reserve: held parent returns EAGAIN", "error=%d", error);

	/* Publishes and shows the parent document so it may reserve children. */
	opener_publish(openers, &parent, NULL);
	error = opener_reserve(openers, &parent, &num_child);
	test_check(error == EAGAIN, "reserve: published-not-shown parent returns EAGAIN", "error=%d", error);
	opener_shown(openers, &parent);

	/* Reserves and claims child; a drop after claim must leave child intact. */
	error = opener_reserve(openers, &parent, &num_child);
	test_check(error == 0 && num_child != 0U, "reserve: parent reserves child", "error=%d num=%llu", error, (unsigned long long)num_child);
	error = opener_enter(openers, num_child, test_fake_ring, &child);
	test_check(error == 0, "reserve: child claims reservation", "error=%d", error);
	opener_drop(openers, num_child);
	opener_publish(openers, &child, NULL);
	opener_shown(openers, &child);

	/* Verifies parent and child share a group after drop-on-claimed. */
	test_token_init(&token_a, 101, 1);
	parcel = test_make_parcel(&token_a, 16U);
	error = opener_post(openers, &parent, num_child, &parcel);
	test_check(error == 0 && parcel.payload == NULL && child.ring_count == 1, "reserve: post reaches child after post-claim drop",
	    "error=%d rings=%d", error, child.ring_count);
	took = opener_take(openers, &child, &out);
	test_check(took == 1 && out.kind == OPENER_PARCEL_POST && out.payload == &token_a && out.sender != 0U && out.group != 0U,
	    "reserve: child takes post from parent", "took=%d sender=%llu group=%llu", took, (unsigned long long)out.sender, (unsigned long long)out.group);
	out.release(out.payload);
	test_check(token_a.releases == 1, "reserve: token_a released once", "releases=%d", token_a.releases);

	/* Reserves a second window, queues a navigation, drops it twice, then enters with that stale number. */
	error = opener_reserve(openers, &parent, &num_dropped);
	test_check(error == 0 && num_dropped > num_child, "reserve: monotonic reservation number", "num=%llu", (unsigned long long)num_dropped);
	test_token_init(&token_b, 102, 1);
	parcel = test_make_parcel(&token_b, 8U);
	error = opener_send(openers, &parent, num_dropped, &parcel);
	test_check(error == 0 && token_b.releases == 0, "reserve: send to RESERVED succeeds", "error=%d releases=%d", error, token_b.releases);

	/* First drop releases the queued navigation; second drop is a harmless no-op. */
	opener_drop(openers, num_dropped);
	test_check(token_b.releases == 1, "reserve: drop releases RESERVED pending nav", "releases=%d", token_b.releases);
	opener_drop(openers, num_dropped);
	opener_drop(openers, 0U);
	test_check(token_b.releases == 1, "reserve: second drop and zero drop are harmless", "releases=%d", token_b.releases);

	/* Entering with a dropped number creates a new row in a fresh group (unreachable by parent). */
	error = opener_enter(openers, num_dropped, test_fake_ring, &orphan);
	test_check(error == 0, "reserve: enter with dropped number succeeds as new row", "error=%d", error);
	opener_publish(openers, &orphan, NULL);
	opener_shown(openers, &orphan);
	test_token_init(&token_c, 103, 1);
	parcel = test_make_parcel(&token_c, 8U);
	error = opener_post(openers, &parent, num_dropped, &parcel);
	test_check(error == ENOENT && token_c.releases == 1 && orphan.ring_count == 0,
	    "reserve: stale number is not reused and unreachable", "error=%d releases=%d rings=%d", error, token_c.releases, orphan.ring_count);

	/* Entering with an already-claimed number also creates a fresh independent group. */
	opener_leave(openers, &orphan);
	memset(&orphan, 0, sizeof(orphan));
	error = opener_enter(openers, num_child, test_fake_ring, &orphan);
	test_check(error == 0, "reserve: enter with already-claimed number makes fresh row", "error=%d", error);

	/* Cleans up all rows and destroys the registry. */
	opener_leave(openers, &orphan);
	opener_leave(openers, &child);
	opener_leave(openers, &parent);
	test_release_probe = NULL;
	view_openers_destroy(openers);
}

/* Tests that unrelated groups, closed windows, and future numbers return ENOENT without growing queues. */
static void
test_isolation_and_closed(void)
{
	struct view_openers *openers;
	struct test_view_ctx win_a;
	struct test_view_ctx win_b;
	struct test_view_ctx child_a;
	struct test_view_ctx child_b;
	struct test_token tokens[8];
	struct opener_parcel parcel;
	struct opener_parcel out;
	uint64_t num_ca;
	uint64_t num_cb;
	int error;
	int took;
	size_t i;

	/* Sets up two independent window groups: (win_a, child_a) and (win_b, child_b). */
	memset(&win_a, 0, sizeof(win_a));
	memset(&win_b, 0, sizeof(win_b));
	memset(&child_a, 0, sizeof(child_a));
	memset(&child_b, 0, sizeof(child_b));
	error = view_openers_create(&openers);
	test_check(error == 0, "iso: create", "error=%d", error);
	test_release_probe = openers;

	(void)opener_enter(openers, 0U, test_fake_ring, &win_a);
	opener_publish(openers, &win_a, NULL);
	opener_shown(openers, &win_a);
	(void)opener_reserve(openers, &win_a, &num_ca);
	(void)opener_enter(openers, num_ca, test_fake_ring, &child_a);
	opener_publish(openers, &child_a, NULL);
	opener_shown(openers, &child_a);

	(void)opener_enter(openers, 0U, test_fake_ring, &win_b);
	opener_publish(openers, &win_b, NULL);
	opener_shown(openers, &win_b);
	(void)opener_reserve(openers, &win_b, &num_cb);
	(void)opener_enter(openers, num_cb, test_fake_ring, &child_b);
	opener_publish(openers, &child_b, NULL);
	opener_shown(openers, &child_b);

	for (i = 0U; i < 8U; i++)
		test_token_init(&tokens[i], (int)(200U + i), 1);

	/* Unrelated group number (post and send) returns ENOENT and rings nothing. */
	parcel = test_make_parcel(&tokens[0], 32U);
	error = opener_post(openers, &win_a, num_cb, &parcel);
	test_check(error == ENOENT && tokens[0].releases == 1, "iso: post to unrelated group returns ENOENT", "error=%d rel=%d", error, tokens[0].releases);

	parcel = test_make_parcel(&tokens[1], 32U);
	error = opener_send(openers, &win_a, num_cb, &parcel);
	test_check(error == ENOENT && tokens[1].releases == 1, "iso: send to unrelated group returns ENOENT", "error=%d rel=%d", error, tokens[1].releases);
	took = opener_take(openers, &child_b, &out);
	test_check(took == 0 && child_b.ring_count == 0, "iso: unrelated target queue untouched", "took=%d rings=%d", took, child_b.ring_count);

	/* Future number higher than any existing window returns ENOENT. */
	parcel = test_make_parcel(&tokens[2], 32U);
	error = opener_post(openers, &win_a, num_cb + 50U, &parcel);
	test_check(error == ENOENT && tokens[2].releases == 1, "iso: post to future number returns ENOENT", "error=%d rel=%d", error, tokens[2].releases);

	parcel = test_make_parcel(&tokens[3], 32U);
	error = opener_send(openers, &win_a, num_cb + 50U, &parcel);
	test_check(error == ENOENT && tokens[3].releases == 1, "iso: send to future number returns ENOENT", "error=%d rel=%d", error, tokens[3].releases);

	/* Number 0 returns ENOENT for both post and send. */
	parcel = test_make_parcel(&tokens[4], 32U);
	error = opener_post(openers, &win_a, 0U, &parcel);
	test_check(error == ENOENT && tokens[4].releases == 1, "iso: post to zero returns ENOENT", "error=%d rel=%d", error, tokens[4].releases);

	parcel = test_make_parcel(&tokens[5], 32U);
	error = opener_send(openers, &win_a, 0U, &parcel);
	test_check(error == ENOENT && tokens[5].releases == 1, "iso: send to zero returns ENOENT", "error=%d rel=%d", error, tokens[5].releases);

	/* Closed window number (after leave) returns ENOENT for both post and send. */
	opener_leave(openers, &child_a);
	child_a.left = 1;
	parcel = test_make_parcel(&tokens[6], 32U);
	error = opener_post(openers, &win_a, num_ca, &parcel);
	test_check(error == ENOENT && tokens[6].releases == 1 && child_a.after_leave == 0,
	    "iso: post to closed window returns ENOENT", "error=%d rel=%d late=%d", error, tokens[6].releases, child_a.after_leave);

	parcel = test_make_parcel(&tokens[7], 32U);
	error = opener_send(openers, &win_a, num_ca, &parcel);
	test_check(error == ENOENT && tokens[7].releases == 1 && child_a.after_leave == 0,
	    "iso: send to closed window returns ENOENT", "error=%d rel=%d late=%d", error, tokens[7].releases, child_a.after_leave);

	/* Cleans up remaining rows. */
	opener_leave(openers, &child_b);
	opener_leave(openers, &win_b);
	opener_leave(openers, &win_a);
	test_release_probe = NULL;
	view_openers_destroy(openers);
}

/* Tests that a post and navigation still deliver after the sender leaves immediately. */
static void
test_sender_leave_delivery(void)
{
	struct view_openers *openers;
	struct test_view_ctx parent;
	struct test_view_ctx child;
	struct test_token tok_post;
	struct test_token tok_nav;
	struct opener_parcel parcel;
	struct opener_parcel out;
	uint64_t num_child;
	uint64_t num_parent;
	int error;
	int took;

	/* Sets up parent and child in the same group and discovers parent's number via one round-trip. */
	memset(&parent, 0, sizeof(parent));
	memset(&child, 0, sizeof(child));
	(void)view_openers_create(&openers);
	test_release_probe = openers;

	(void)opener_enter(openers, 0U, test_fake_ring, &parent);
	opener_publish(openers, &parent, NULL);
	opener_shown(openers, &parent);
	(void)opener_reserve(openers, &parent, &num_child);
	(void)opener_enter(openers, num_child, test_fake_ring, &child);
	opener_publish(openers, &child, NULL);
	opener_shown(openers, &child);

	/* Parent sends one probe post so child learns parent's window number. */
	test_token_init(&tok_post, 300, 1);
	parcel = test_make_parcel(&tok_post, 4U);
	(void)opener_post(openers, &parent, num_child, &parcel);
	took = opener_take(openers, &child, &out);
	num_parent = out.sender;
	out.release(out.payload);
	test_check(took == 1 && num_parent != 0U, "leave-deliver: learned parent number", "num=%llu", (unsigned long long)num_parent);

	/* Child posts and sends a navigation to parent, then leaves before parent takes them. */
	test_token_init(&tok_post, 301, 1);
	test_token_init(&tok_nav, 302, 1);
	parcel = test_make_parcel(&tok_post, 10U);
	error = opener_post(openers, &child, num_parent, &parcel);
	test_check(error == 0, "leave-deliver: child posts to parent", "error=%d", error);

	parcel = test_make_parcel(&tok_nav, 20U);
	error = opener_send(openers, &child, num_parent, &parcel);
	test_check(error == 0, "leave-deliver: child sends nav to parent", "error=%d", error);

	/* Child leaves immediately; parent must still receive navigation first, then post. */
	opener_leave(openers, &child);
	took = opener_take(openers, &parent, &out);
	test_check(took == 1 && out.kind == OPENER_PARCEL_NAVIGATE && out.payload == &tok_nav && out.sender == num_child,
	    "leave-deliver: nav delivered after sender left", "took=%d kind=%d sender=%llu", took, (int)out.kind, (unsigned long long)out.sender);
	out.release(out.payload);

	took = opener_take(openers, &parent, &out);
	test_check(took == 1 && out.kind == OPENER_PARCEL_POST && out.payload == &tok_post && out.sender == num_child,
	    "leave-deliver: post delivered after sender left", "took=%d kind=%d sender=%llu", took, (int)out.kind, (unsigned long long)out.sender);
	out.release(out.payload);

	took = opener_take(openers, &parent, &out);
	test_check(took == 0 && tok_post.releases == 1 && tok_nav.releases == 1,
	    "leave-deliver: queue empty and tokens released once", "took=%d rel=%d,%d", took, tok_post.releases, tok_nav.releases);

	opener_leave(openers, &parent);
	test_release_probe = NULL;
	view_openers_destroy(openers);
}

/* Tests all enter/publish/shown/lost state transitions and post/navigation retention rules. */
static void
test_state_matrix(void)
{
	struct view_openers *openers;
	struct test_view_ctx parent;
	struct test_view_ctx child;
	struct test_token t[16];
	struct opener_parcel parcel;
	struct opener_parcel out;
	uint64_t num_child;
	int error;
	int took;
	size_t i;

	/* Initializes registry, parent (LIVE, shown), and 16 tracked tokens. */
	memset(&parent, 0, sizeof(parent));
	memset(&child, 0, sizeof(child));
	(void)view_openers_create(&openers);
	test_release_probe = openers;
	for (i = 0U; i < 16U; i++)
		test_token_init(&t[i], (int)(400U + i), 1);

	(void)opener_enter(openers, 0U, test_fake_ring, &parent);
	opener_publish(openers, &parent, NULL);
	opener_shown(openers, &parent);
	(void)opener_reserve(openers, &parent, &num_child);

	/* 1. RESERVED: post rejected (ENOENT), send replaces earlier nav, no ring. */
	parcel = test_make_parcel(&t[0], 10U);
	error = opener_post(openers, &parent, num_child, &parcel);
	test_check(error == ENOENT && t[0].releases == 1, "state: post to RESERVED rejected", "error=%d rel=%d", error, t[0].releases);

	parcel = test_make_parcel(&t[1], 10U);
	error = opener_send(openers, &parent, num_child, &parcel);
	test_check(error == 0 && t[1].releases == 0, "state: first send to RESERVED stored", "error=%d", error);

	parcel = test_make_parcel(&t[2], 10U);
	error = opener_send(openers, &parent, num_child, &parcel);
	test_check(error == 0 && t[1].releases == 1 && t[2].releases == 0, "state: second send replaces first in RESERVED", "error=%d rel1=%d", error, t[1].releases);

	/* 2. RESERVED -> enter (OPENING, held=1): post rejected, send replaces, take returns 0. */
	error = opener_enter(openers, num_child, test_fake_ring, &child);
	test_check(error == 0 && child.ring_count == 0, "state: enter moves to OPENING without ring", "error=%d rings=%d", error, child.ring_count);
	took = opener_take(openers, &child, &out);
	test_check(took == 0, "state: take returns 0 in OPENING", "took=%d", took);

	parcel = test_make_parcel(&t[3], 10U);
	error = opener_post(openers, &parent, num_child, &parcel);
	test_check(error == ENOENT && t[3].releases == 1, "state: post to OPENING rejected", "error=%d rel=%d", error, t[3].releases);

	parcel = test_make_parcel(&t[4], 10U);
	error = opener_send(openers, &parent, num_child, &parcel);
	test_check(error == 0 && t[2].releases == 1 && t[4].releases == 0 && child.ring_count == 0,
	    "state: send in OPENING replaces RESERVED nav without ring", "error=%d rel2=%d rings=%d", error, t[2].releases, child.ring_count);

	/* 3. OPENING -> publish (LIVE, held=1) -> lost(page_left=0): posts dropped, nav kept, reverts to OPENING. */
	opener_publish(openers, &child, NULL);
	parcel = test_make_parcel(&t[5], 10U);
	error = opener_post(openers, &parent, num_child, &parcel);
	test_check(error == 0 && t[5].releases == 0 && child.ring_count == 0, "state: post accepted while LIVE+held without ring", "error=%d rings=%d", error, child.ring_count);
	took = opener_take(openers, &child, &out);
	test_check(took == 0, "state: take returns 0 while held after publish", "took=%d", took);

	opener_lost(openers, &child, 0);
	test_check(t[5].releases == 1 && t[4].releases == 0 && child.ring_count == 0,
	    "state: lost(no page) drops post, keeps nav, stays held", "rel5=%d rel4=%d rings=%d", t[5].releases, t[4].releases, child.ring_count);

	/* Verifies state reverted from LIVE back to OPENING (post rejected again). */
	parcel = test_make_parcel(&t[6], 10U);
	error = opener_post(openers, &parent, num_child, &parcel);
	test_check(error == ENOENT && t[6].releases == 1, "state: lost(no page) reverted LIVE to OPENING", "error=%d rel=%d", error, t[6].releases);

	/* 4. OPENING -> publish -> post + send (latest wins) -> shown: rings once, takes latest nav then posts in FIFO order. */
	opener_publish(openers, &child, NULL);
	parcel = test_make_parcel(&t[7], 10U);
	error = opener_post(openers, &parent, num_child, &parcel);
	test_check(error == 0, "state: post 1 after second publish", "error=%d", error);
	parcel = test_make_parcel(&t[8], 10U);
	error = opener_post(openers, &parent, num_child, &parcel);
	test_check(error == 0, "state: post 2 after second publish", "error=%d", error);
	parcel = test_make_parcel(&t[9], 10U);
	error = opener_send(openers, &parent, num_child, &parcel);
	test_check(error == 0 && t[4].releases == 1 && child.ring_count == 0, "state: final pre-shown send wins", "error=%d rel4=%d rings=%d", error, t[4].releases, child.ring_count);

	opener_shown(openers, &child);
	test_check(child.ring_count == 1, "state: shown rings once when queue non-empty", "rings=%d", child.ring_count);

	took = opener_take(openers, &child, &out);
	test_check(took == 1 && out.kind == OPENER_PARCEL_NAVIGATE && out.payload == &t[9], "state: take yields latest nav first", "took=%d", took);
	out.release(out.payload);

	took = opener_take(openers, &child, &out);
	test_check(took == 1 && out.kind == OPENER_PARCEL_POST && out.payload == &t[7], "state: take yields first post in FIFO order", "took=%d", took);
	out.release(out.payload);

	took = opener_take(openers, &child, &out);
	test_check(took == 1 && out.kind == OPENER_PARCEL_POST && out.payload == &t[8], "state: take yields second post in FIFO order", "took=%d", took);
	out.release(out.payload);

	took = opener_take(openers, &child, &out);
	test_check(took == 0, "state: queue drained", "took=%d", took);

	/* 5. LIVE(shown) -> post for doc1 + nav -> publish(doc2): post for doc1 dropped, nav kept -> post for doc2 -> shown. */
	parcel = test_make_parcel(&t[10], 10U);
	(void)opener_post(openers, &parent, num_child, &parcel);
	parcel = test_make_parcel(&t[11], 10U);
	(void)opener_send(openers, &parent, num_child, &parcel);
	test_check(child.ring_count == 3, "state: LIVE+shown post and send each ring", "rings=%d", child.ring_count);

	opener_publish(openers, &child, NULL);
	test_check(t[10].releases == 1 && t[11].releases == 0, "state: publish drops doc1 post and keeps nav", "rel10=%d rel11=%d", t[10].releases, t[11].releases);

	/* 6. LIVE(held) -> post for doc2 -> lost(page_left=1): doc2 post dropped, nav kept, held=0, rings because nav exists. */
	parcel = test_make_parcel(&t[12], 10U);
	error = opener_post(openers, &parent, num_child, &parcel);
	test_check(error == 0, "state: post queued during second publish", "error=%d", error);

	opener_lost(openers, &child, 1);
	test_check(t[12].releases == 1 && t[11].releases == 0 && child.ring_count == 4,
	    "state: lost(page_left) drops post, keeps nav, unholds and rings", "rel12=%d rel11=%d rings=%d", t[12].releases, t[11].releases, child.ring_count);

	took = opener_take(openers, &child, &out);
	test_check(took == 1 && out.kind == OPENER_PARCEL_NAVIGATE && out.payload == &t[11], "state: nav survives lost(page_left)", "took=%d", took);
	out.release(out.payload);

	/* 7. LIVE(shown) empty queue -> publish -> lost(page_left=1) does NOT ring when nothing is queued. */
	opener_publish(openers, &child, NULL);
	opener_lost(openers, &child, 1);
	test_check(child.ring_count == 4, "state: lost(page_left) with empty queue does not ring", "rings=%d", child.ring_count);

	/* Still LIVE after lost(page_left=1): post succeeds and rings, then shown on empty queue does not ring. */
	parcel = test_make_parcel(&t[13], 10U);
	error = opener_post(openers, &parent, num_child, &parcel);
	test_check(error == 0 && child.ring_count == 5, "state: post works and rings after lost(page_left)", "error=%d rings=%d", error, child.ring_count);
	took = opener_take(openers, &child, &out);
	test_check(took == 1 && out.payload == &t[13], "state: take post after lost(page_left)", "took=%d", took);
	out.release(out.payload);

	opener_publish(openers, &child, NULL);
	opener_shown(openers, &child);
	test_check(child.ring_count == 5, "state: shown with empty queue does not ring", "rings=%d", child.ring_count);

	/* Verifies every used token (0..13) was released exactly once. */
	for (i = 0U; i <= 13U; i++) {
		if (t[i].releases != 1)
			break;
	}
	test_check(i == 14U, "state: all tokens released exactly once", "stopped=%zu", i);

	opener_leave(openers, &child);
	opener_leave(openers, &parent);
	test_release_probe = NULL;
	view_openers_destroy(openers);
}

/* Tests per-creator limit (8), instance pending limit (256), per-row count (4096) and bytes (64 MiB / 256 MiB empty), and instance bytes (256 MiB). */
static void
test_limits(void)
{
	struct view_openers *openers;
	struct test_view_ctx parents[33];
	struct test_view_ctx children[8];
	struct test_view_ctx independent[10];
	struct test_token tokens[8];
	struct opener_parcel parcel;
	struct opener_parcel out;
	uint64_t reserved[33][8];
	uint64_t extra;
	size_t i;
	size_t j;
	int error;
	int took;

	/* Initializes the registry and 33 live parent windows plus 10 independent OPENING windows. */
	memset(parents, 0, sizeof(parents));
	memset(children, 0, sizeof(children));
	memset(independent, 0, sizeof(independent));
	memset(reserved, 0, sizeof(reserved));
	(void)view_openers_create(&openers);
	test_release_probe = openers;

	/* Creator-less OPENING windows must not count toward either waiting limit. */
	for (i = 0U; i < 10U; i++)
		(void)opener_enter(openers, 0U, test_fake_ring, &independent[i]);

	for (i = 0U; i < 33U; i++) {
		(void)opener_enter(openers, 0U, test_fake_ring, &parents[i]);
		opener_publish(openers, &parents[i], NULL);
		opener_shown(openers, &parents[i]);
	}

	/* 1. Per-creator waiting limit (8): parent 0 reserves 8, 9th fails EAGAIN, while parent 1 still succeeds. */
	for (j = 0U; j < OPENER_WAITING_PER_CREATOR; j++) {
		error = opener_reserve(openers, &parents[0], &reserved[0][j]);
		if (error != 0)
			break;
	}
	test_check(j == OPENER_WAITING_PER_CREATOR, "limits: parent 0 reserves 8 windows", "count=%zu", j);
	error = opener_reserve(openers, &parents[0], &extra);
	test_check(error == EAGAIN && extra == 0U, "limits: parent 0 9th reservation returns EAGAIN", "error=%d", error);

	/* Claiming one into OPENING still counts toward the 8-window per-creator cap. */
	error = opener_enter(openers, reserved[0][0], test_fake_ring, &children[0]);
	test_check(error == 0, "limits: claim reserved[0][0] into OPENING", "error=%d", error);
	error = opener_reserve(openers, &parents[0], &extra);
	test_check(error == EAGAIN, "limits: OPENING child still counts toward creator cap", "error=%d", error);

	/* Another parent can still reserve while parent 0 is at 8. */
	error = opener_reserve(openers, &parents[1], &reserved[1][0]);
	test_check(error == 0 && reserved[1][0] != 0U, "limits: parent 1 can reserve while parent 0 is at cap", "error=%d", error);

	/* Publishing child 0 to LIVE frees one slot for parent 0; lost(0) puts it back in OPENING. */
	opener_publish(openers, &children[0], NULL);
	error = opener_reserve(openers, &parents[0], &extra);
	test_check(error == 0, "limits: LIVE child frees creator waiting slot", "error=%d", error);
	opener_drop(openers, extra);
	opener_lost(openers, &children[0], 0);
	error = opener_reserve(openers, &parents[0], &extra);
	test_check(error == EAGAIN, "limits: lost(0) returns child to OPENING and restores creator cap", "error=%d", error);

	/* 2. Instance waiting limit (256): 32 parents x 8 = 256, 33rd parent gets EAGAIN. */
	for (j = 1U; j < OPENER_WAITING_PER_CREATOR; j++) {
		error = opener_reserve(openers, &parents[1], &reserved[1][j]);
		if (error != 0)
			break;
	}
	for (i = 2U; i < 32U; i++) {
		for (j = 0U; j < OPENER_WAITING_PER_CREATOR; j++) {
			error = opener_reserve(openers, &parents[i], &reserved[i][j]);
			if (error != 0)
				break;
		}
		if (j != OPENER_WAITING_PER_CREATOR)
			break;
	}
	test_check(i == 32U, "limits: 32 parents reserve 256 waiting windows", "parents=%zu", i);
	error = opener_reserve(openers, &parents[32], &extra);
	test_check(error == EAGAIN && extra == 0U, "limits: 257th waiting window returns EAGAIN", "error=%d", error);

	/* Dropping one reservation frees an instance slot so parent 32 can reserve. */
	opener_drop(openers, reserved[31][7]);
	error = opener_reserve(openers, &parents[32], &reserved[32][0]);
	test_check(error == 0 && reserved[32][0] != 0U, "limits: dropping one frees instance waiting slot", "error=%d", error);

	/* Drops all excess reservations and publishes 5 children of parent 0 for queue-limit tests. */
	opener_drop(openers, reserved[32][0]);
	for (i = 1U; i < 32U; i++) {
		for (j = 0U; j < OPENER_WAITING_PER_CREATOR; j++)
			opener_drop(openers, reserved[i][j]);
	}
	opener_publish(openers, &children[0], NULL);
	opener_shown(openers, &children[0]);
	for (j = 1U; j < 5U; j++) {
		(void)opener_enter(openers, reserved[0][j], test_fake_ring, &children[j]);
		opener_publish(openers, &children[j], NULL);
		opener_shown(openers, &children[j]);
	}
	for (j = 5U; j < OPENER_WAITING_PER_CREATOR; j++)
		opener_drop(openers, reserved[0][j]);

	/* 3. Per-row count limit (4096): 4096 posts succeed, 4097th returns ENOBUFS and releases its payload. */
	for (i = 0U; i < OPENER_QUEUE_COUNT_MAX; i++) {
		memset(&parcel, 0, sizeof(parcel));
		parcel.bytes = 1U;
		error = opener_post(openers, &parents[0], reserved[0][0], &parcel);
		if (error != 0)
			break;
	}
	test_check(i == OPENER_QUEUE_COUNT_MAX, "limits: 4096 posts fit in one row", "queued=%zu", i);

	test_token_init(&tokens[0], 500, 1);
	parcel = test_make_parcel(&tokens[0], 1U);
	error = opener_post(openers, &parents[0], reserved[0][0], &parcel);
	test_check(error == ENOBUFS && tokens[0].releases == 1, "limits: 4097th post returns ENOBUFS and releases payload", "error=%d rel=%d", error, tokens[0].releases);

	/* Taking one post allows one more post. */
	took = opener_take(openers, &children[0], &out);
	test_check(took == 1, "limits: take one from full queue", "took=%d", took);
	memset(&parcel, 0, sizeof(parcel));
	parcel.bytes = 1U;
	error = opener_post(openers, &parents[0], reserved[0][0], &parcel);
	test_check(error == 0, "limits: post succeeds after taking one", "error=%d", error);

	/* Drains child 0 via publish+shown so byte tests start from empty queues. */
	opener_publish(openers, &children[0], NULL);
	opener_shown(openers, &children[0]);

	/* 4. Per-row byte limit (64 MiB) and empty-queue 256 MiB single-post rule. */
	for (i = 0U; i < 8U; i++)
		test_token_init(&tokens[i], (int)(510U + i), 1);

	parcel = test_make_parcel(&tokens[0], OPENER_QUEUE_BYTES_MAX / 2U);
	error = opener_post(openers, &parents[0], reserved[0][0], &parcel);
	test_check(error == 0, "limits: first 32 MiB post succeeds", "error=%d", error);

	parcel = test_make_parcel(&tokens[1], OPENER_QUEUE_BYTES_MAX / 2U);
	error = opener_post(openers, &parents[0], reserved[0][0], &parcel);
	test_check(error == 0, "limits: second 32 MiB post reaches 64 MiB", "error=%d", error);

	parcel = test_make_parcel(&tokens[2], 1U);
	error = opener_post(openers, &parents[0], reserved[0][0], &parcel);
	test_check(error == ENOBUFS && tokens[2].releases == 1, "limits: 64 MiB + 1 B returns ENOBUFS", "error=%d rel=%d", error, tokens[2].releases);

	/* Clears child 0 and tests an empty queue accepting a single 256 MiB post. */
	opener_publish(openers, &children[0], NULL);
	opener_shown(openers, &children[0]);
	test_check(tokens[0].releases == 1 && tokens[1].releases == 1, "limits: publish frees 64 MiB posts", "rel=%d,%d", tokens[0].releases, tokens[1].releases);

	parcel = test_make_parcel(&tokens[3], OPENER_INSTANCE_BYTES_MAX + 1U);
	error = opener_post(openers, &parents[0], reserved[0][0], &parcel);
	test_check(error == ENOBUFS && tokens[3].releases == 1, "limits: 256 MiB + 1 B rejected even on empty queue", "error=%d rel=%d", error, tokens[3].releases);

	parcel = test_make_parcel(&tokens[4], OPENER_INSTANCE_BYTES_MAX);
	error = opener_post(openers, &parents[0], reserved[0][0], &parcel);
	test_check(error == 0 && tokens[4].releases == 0, "limits: empty queue accepts single 256 MiB post", "error=%d", error);

	/* Any second post while at 256 MiB (even 0 B on same row, or 1 B on another row) returns ENOBUFS. */
	parcel = test_make_parcel(&tokens[5], 0U);
	error = opener_post(openers, &parents[0], reserved[0][0], &parcel);
	test_check(error == ENOBUFS && tokens[5].releases == 1, "limits: second post after 256 MiB single post rejected", "error=%d rel=%d", error, tokens[5].releases);

	parcel = test_make_parcel(&tokens[6], 1U);
	error = opener_post(openers, &parents[0], reserved[0][1], &parcel);
	test_check(error == ENOBUFS && tokens[6].releases == 1, "limits: another row blocked when instance is at 256 MiB", "error=%d rel=%d", error, tokens[6].releases);

	/* Taking the 256 MiB post restores instance capacity. */
	took = opener_take(openers, &children[0], &out);
	test_check(took == 1 && out.payload == &tokens[4], "limits: take 256 MiB post", "took=%d", took);
	out.release(out.payload);

	/* 5. Instance byte limit across 4 rows of 64 MiB each; 5th row blocked until one leaves. */
	for (j = 0U; j < 4U; j++) {
		memset(&parcel, 0, sizeof(parcel));
		parcel.bytes = OPENER_QUEUE_BYTES_MAX;
		error = opener_post(openers, &parents[0], reserved[0][j], &parcel);
		if (error != 0)
			break;
	}
	test_check(j == 4U, "limits: 4 rows x 64 MiB fill 256 MiB instance budget", "rows=%zu", j);

	parcel = test_make_parcel(&tokens[7], 1U);
	error = opener_post(openers, &parents[0], reserved[0][4], &parcel);
	test_check(error == ENOBUFS && tokens[7].releases == 1, "limits: 5th row gets ENOBUFS at 256 MiB total", "error=%d rel=%d", error, tokens[7].releases);

	/* Leaving child 3 frees 64 MiB so child 4 accepts a post. */
	opener_leave(openers, &children[3]);
	memset(&parcel, 0, sizeof(parcel));
	parcel.bytes = 1024U;
	error = opener_post(openers, &parents[0], reserved[0][4], &parcel);
	test_check(error == 0, "limits: leave frees instance byte budget", "error=%d", error);

	/* Cleans up all windows and destroys registry. */
	for (j = 0U; j < 5U; j++) {
		if (j != 3U)
			opener_leave(openers, &children[j]);
	}
	for (i = 0U; i < 33U; i++)
		opener_leave(openers, &parents[i]);
	for (i = 0U; i < 10U; i++)
		opener_leave(openers, &independent[i]);
	test_release_probe = NULL;
	view_openers_destroy(openers);
}

/* Verifies that every drop/leave/destroy/error path invokes release exactly once outside the lock. */
static void
test_release_all_paths(void)
{
	struct view_openers *openers;
	struct test_view_ctx parent;
	struct test_view_ctx child_a;
	struct test_view_ctx child_b;
	struct test_token tokens[10];
	struct opener_parcel parcel;
	uint64_t num_a;
	uint64_t num_b;
	size_t i;
	int error;

	/* Sets up parent, child_a (tested on leave), and child_b (left for destroy). */
	memset(&parent, 0, sizeof(parent));
	memset(&child_a, 0, sizeof(child_a));
	memset(&child_b, 0, sizeof(child_b));
	for (i = 0U; i < 10U; i++)
		test_token_init(&tokens[i], (int)(600U + i), 1);

	(void)view_openers_create(&openers);
	test_release_probe = openers;

	/* NULL registry / NULL context error paths still release payloads. */
	parcel = test_make_parcel(&tokens[0], 4U);
	error = opener_post(NULL, &parent, 1U, &parcel);
	test_check(error == ENOENT && tokens[0].releases == 1, "release: post with NULL registry", "error=%d rel=%d", error, tokens[0].releases);

	parcel = test_make_parcel(&tokens[1], 4U);
	error = opener_send(openers, NULL, 1U, &parcel);
	test_check(error == ENOENT && tokens[1].releases == 1, "release: send with NULL context", "error=%d rel=%d", error, tokens[1].releases);

	/* Enters parent and two live children. */
	(void)opener_enter(openers, 0U, test_fake_ring, &parent);
	opener_publish(openers, &parent, NULL);
	opener_shown(openers, &parent);
	(void)opener_reserve(openers, &parent, &num_a);
	(void)opener_reserve(openers, &parent, &num_b);
	(void)opener_enter(openers, num_a, test_fake_ring, &child_a);
	opener_publish(openers, &child_a, NULL);
	opener_shown(openers, &child_a);
	(void)opener_enter(openers, num_b, test_fake_ring, &child_b);
	opener_publish(openers, &child_b, NULL);
	opener_shown(openers, &child_b);

	/* Queues posts and nav on child_a, then calls opener_leave (releases all outside lock). */
	parcel = test_make_parcel(&tokens[2], 12U);
	(void)opener_post(openers, &parent, num_a, &parcel);
	parcel = test_make_parcel(&tokens[3], 12U);
	(void)opener_post(openers, &parent, num_a, &parcel);
	parcel = test_make_parcel(&tokens[4], 12U);
	(void)opener_send(openers, &parent, num_a, &parcel);
	opener_leave(openers, &child_a);
	test_check(tokens[2].releases == 1 && tokens[3].releases == 1 && tokens[4].releases == 1,
	    "release: leave frees all queued posts and nav outside lock", "rel=%d,%d,%d",
	    tokens[2].releases, tokens[3].releases, tokens[4].releases);

	/* Queues posts and nav on child_b and leaves them for view_openers_destroy to release. */
	parcel = test_make_parcel(&tokens[5], 12U);
	(void)opener_post(openers, &parent, num_b, &parcel);
	parcel = test_make_parcel(&tokens[6], 12U);
	(void)opener_post(openers, &parent, num_b, &parcel);
	parcel = test_make_parcel(&tokens[7], 12U);
	(void)opener_send(openers, &parent, num_b, &parcel);

	/* Also tests replacing a nav right before destroy, and a NULL release callback. */
	parcel = test_make_parcel(&tokens[8], 12U);
	(void)opener_send(openers, &parent, num_b, &parcel);
	test_check(tokens[7].releases == 1 && tokens[8].releases == 0, "release: send replacement releases old nav", "rel=%d,%d", tokens[7].releases, tokens[8].releases);

	memset(&parcel, 0, sizeof(parcel));
	parcel.bytes = 12U;
	parcel.payload = &tokens[9];
	parcel.release = NULL;
	(void)opener_post(openers, &parent, num_b, &parcel);

	/* Avoids probing openers during view_openers_destroy since the lock is about to be destroyed. */
	tokens[5].lock_probe = 0;
	tokens[6].lock_probe = 0;
	tokens[8].lock_probe = 0;
	test_release_probe = NULL;
	view_openers_destroy(openers);
	test_check(tokens[5].releases == 1 && tokens[6].releases == 1 && tokens[8].releases == 1 && tokens[9].releases == 0,
	    "release: destroy frees remaining rows and skips NULL release callback", "rel=%d,%d,%d,%d",
	    tokens[5].releases, tokens[6].releases, tokens[8].releases, tokens[9].releases);

	/* Destroying NULL is a no-op. */
	view_openers_destroy(NULL);
}

/* Concurrency stress ring callback verifying that no ring arrives after leave. */
static void
test_race_ring(
	void *context)
{
	struct test_view_ctx *view;
	int left;

	/* Reads the atomic left flag and increments ring_count. */
	view = context;
	left = portable_atomic_load(&view->left, PORTABLE_ACQUIRE);
	if (left != 0)
		portable_atomic_fetch_add(&view->after_leave, 1, PORTABLE_RELAXED);
	portable_atomic_fetch_add(&view->ring_count, 1, PORTABLE_RELAXED);
}

/* Concurrency stress payload release callback verifying single release per payload. */
static void
test_race_payload_release(
	void *payload)
{
	struct test_race_payload *item;
	int previous;

	/* Ensures no double-release occurs and increments the global release counter. */
	item = payload;
	previous = portable_atomic_fetch_add(&item->freed, 1, PORTABLE_RELAXED);
	if (previous != 0)
		portable_atomic_fetch_add(&item->shared->unexpected_errors, 1, PORTABLE_RELAXED);
	portable_atomic_fetch_add(&item->shared->release_count, 1, PORTABLE_RELAXED);
	free(item);
}

/* Simple deterministic xorshift32 PRNG for worker threads. */
static uint32_t
test_prng_next(
	uint32_t *state)
{
	uint32_t value;

	value = *state;
	value ^= value << 13;
	value ^= value >> 17;
	value ^= value << 5;
	*state = value;
	return value;
}

/* Publishes a reserved window number into the shared ring for other threads to target. */
static void
test_race_remember(
	struct test_race_shared *shared,
	uint64_t number)
{
	/* Writes into the circular buffer under the test's own lock (never under registry lock). */
	wb_mutex_lock(&shared->numbers_lock);

	shared->numbers[shared->next_slot % TEST_SHARED_NUMBERS] = number;
	shared->next_slot++;

	wb_mutex_unlock(&shared->numbers_lock);
}

/* Picks a window number from the shared ring for a concurrent post, send, or enter. */
static uint64_t
test_race_pick(
	struct test_race_shared *shared,
	uint32_t *rng)
{
	uint64_t number;
	uint32_t pick;

	/* Samples one slot from the shared ring under the test's own lock. */
	pick = test_prng_next(rng) % TEST_SHARED_NUMBERS;
	wb_mutex_lock(&shared->numbers_lock);

	number = shared->numbers[pick];

	wb_mutex_unlock(&shared->numbers_lock);
	return number;
}

/* Worker thread entry mixing enter, reserve, drop, publish, shown, lost, post, send, take, and leave. */
static void
test_race_thread(
	void *argument)
{
	struct test_race_worker *worker;
	struct test_race_shared *shared;
	struct test_view_ctx *ctx;
	struct test_race_payload *payload;
	struct opener_parcel parcel;
	struct opener_parcel out;
	uint32_t rng;
	uint64_t reserved;
	uint64_t opened;
	uint64_t target;
	unsigned round;
	unsigned step;
	int error;
	int took;

	/* Initializes thread-local PRNG seeded by thread index. */
	worker = argument;
	shared = worker->shared;
	rng = 0x9e3779b9U ^ (worker->index + 1U) * 2654435761U;
	portable_atomic_fetch_add(&shared->started_threads, 1, PORTABLE_RELAXED);

	/* Repeatedly creates a fresh heap context, drives the registry, leaves, and frees the context. */
	for (round = 0U; round < TEST_THREAD_ROUNDS; round++) {
		ctx = calloc(1U, sizeof(*ctx));
		if (ctx == NULL) {
			portable_atomic_fetch_add(&shared->unexpected_errors, 1, PORTABLE_RELAXED);
			break;
		}

		/* Half the rounds try to claim a shared reservation; the rest open a new group. */
		reserved = 0U;
		if ((test_prng_next(&rng) & 1U) != 0U)
			reserved = test_race_pick(shared, &rng);
		error = opener_enter(shared->openers, reserved, test_race_ring, ctx);
		if (error != 0) {
			portable_atomic_fetch_add(&shared->unexpected_errors, 1, PORTABLE_RELAXED);
			free(ctx);
			break;
		}

		/* Drives a random sequence of publish, shown, lost, reserve, drop, post, send, and take. */
		opener_publish(shared->openers, ctx, NULL);
		if ((test_prng_next(&rng) % 5U) == 0U) {
			opener_lost(shared->openers, ctx, 0);
			opener_publish(shared->openers, ctx, NULL);
		}
		opener_shown(shared->openers, ctx);

		/* The last window this one reserved, which it may navigate. */
		opened = 0U;
		for (step = 0U; step < 12U; step++) {
			uint32_t action;

			action = test_prng_next(&rng) % 7U;
			if (action == 0U) {
				error = opener_reserve(shared->openers, ctx, &reserved);
				if (error == 0) {
					opened = reserved;
					test_race_remember(shared, reserved);
					if ((test_prng_next(&rng) % 4U) == 0U)
						opener_drop(shared->openers, reserved);
				} else if (error != EAGAIN) {
					portable_atomic_fetch_add(&shared->unexpected_errors, 1, PORTABLE_RELAXED);
				}
			} else if (action == 1U || action == 2U) {
				/* A post goes to any window; a navigation to one this window opened, or to its opener. */
				if (action == 1U) {
					target = test_race_pick(shared, &rng);
				} else {
					target = opened;
					if (target == 0U)
						target = opener_read(shared->openers, ctx);
				}
				payload = calloc(1U, sizeof(*payload));
				if (payload == NULL) {
					portable_atomic_fetch_add(&shared->unexpected_errors, 1, PORTABLE_RELAXED);
					continue;
				}
				payload->shared = shared;
				portable_atomic_fetch_add(&shared->created_count, 1, PORTABLE_RELAXED);
				memset(&parcel, 0, sizeof(parcel));
				parcel.bytes = 64U;
				parcel.payload = payload;
				parcel.release = test_race_payload_release;
				if (action == 1U)
					error = opener_post(shared->openers, ctx, target, &parcel);
				else
					error = opener_send(shared->openers, ctx, target, &parcel);
				if (error != 0 && error != ENOENT && error != ENOBUFS)
					portable_atomic_fetch_add(&shared->unexpected_errors, 1, PORTABLE_RELAXED);
			} else if (action == 3U) {
				took = opener_take(shared->openers, ctx, &out);
				if (took != 0) {
					if (out.sender != 0U)
						test_race_remember(shared, out.sender);
					if (out.release != NULL)
						out.release(out.payload);
				}
			} else if (action == 4U) {
				opener_publish(shared->openers, ctx, NULL);
				opener_shown(shared->openers, ctx);
			} else if (action == 5U) {
				opener_publish(shared->openers, ctx, NULL);
				opener_lost(shared->openers, ctx, 1);
			} else {
				target = test_race_pick(shared, &rng);
				opener_drop(shared->openers, target);
			}
		}

		/* Leaves the registry; any subsequent ring would hit left==1 or ASan UAF on free(ctx). */
		opener_leave(shared->openers, ctx);
		portable_atomic_store(&ctx->left, 1, PORTABLE_RELEASE);
		if (portable_atomic_load(&ctx->after_leave, PORTABLE_ACQUIRE) != 0)
			portable_atomic_fetch_add(&shared->ring_after_leave, 1, PORTABLE_RELAXED);
		free(ctx);
	}
}

/* Runs 8 concurrent threads exercising the registry under ASan and TSan. */
static void
test_concurrency(void)
{
	struct test_race_shared shared;
	struct test_race_worker workers[TEST_THREADS];
	struct wb_thread threads[TEST_THREADS];
	unsigned i;
	int error;

	/* Sets up shared state and the registry. */
	memset(&shared, 0, sizeof(shared));
	memset(threads, 0, sizeof(threads));
	error = view_openers_create(&shared.openers);
	test_check(error == 0, "race: create registry", "error=%d", error);
	error = wb_mutex_init(&shared.numbers_lock);
	test_check(error == 0, "race: init numbers lock", "error=%d", error);

	/* Starts 8 worker threads. */
	for (i = 0U; i < TEST_THREADS; i++) {
		workers[i].shared = &shared;
		workers[i].index = i;
		error = wb_thread_start("opener-race", WB_SCRIPT_STACK_32, test_race_thread, &workers[i], &threads[i]);
		if (error != 0)
			break;
	}
	test_check(i == TEST_THREADS, "race: started 8 threads", "started=%u", i);

	/* Joins every started thread. */
	for (i = 0U; i < TEST_THREADS; i++)
		wb_thread_join(&threads[i]);

	/* Destroys the registry so any leftover RESERVED rows release their payloads. */
	view_openers_destroy(shared.openers);
	wb_mutex_destroy(&shared.numbers_lock);

	/* Confirms zero late rings, zero unexpected errors, and exact payload accounting. */
	test_check(shared.started_threads == (int)TEST_THREADS, "race: all 8 threads ran", "ran=%d", shared.started_threads);
	test_check(shared.ring_after_leave == 0, "race: zero rings after opener_leave", "late=%d", shared.ring_after_leave);
	test_check(shared.unexpected_errors == 0, "race: zero unexpected errors or double frees", "errors=%d", shared.unexpected_errors);
	test_check(shared.created_count > 0 && shared.created_count == shared.release_count,
	    "race: every allocated payload released exactly once", "created=%d released=%d",
	    shared.created_count, shared.release_count);
}

/* Counts a wake under the registry lock and flags one for a window that left. */
static void
test_hammer_ring(
	void *context)
{
	struct test_hammer_window *window;

	/* A plain increment: the registry's lock is what orders these. */
	window = context;
	if (window->mark != TEST_HAMMER_MARK)
		window->shared->stray_rings++;
	window->shared->rings++;
}

/* Counts one released payload and frees it. */
static void
test_hammer_release(
	void *payload)
{
	struct test_hammer_payload *item;

	/* A second release of the same payload is a use after free, which the sanitizers report. */
	item = payload;
	portable_atomic_fetch_add(&item->shared->freed, 1, PORTABLE_RELAXED);
	free(item);
}

/* Posts and navigates to the windows that come and go, one navigation for four posts. */
static void
test_hammer_sender(
	void *argument)
{
	struct test_hammer_worker *worker;
	struct test_hammer *shared;
	struct test_hammer_payload *item;
	struct opener_parcel parcel;
	uint64_t number;
	unsigned round;
	int navigate;
	int stop;
	int error;

	/* Runs until the windows are done. */
	worker = argument;
	shared = worker->shared;
	for (round = worker->index;; round++) {
		stop = portable_atomic_load(&shared->stop, PORTABLE_ACQUIRE);
		if (stop != 0)
			break;

		/* A parcel of 64 bytes for one of the windows' latest numbers. */
		item = malloc(sizeof(*item));
		if (item == NULL) {
			portable_atomic_fetch_add(&shared->errors, 1, PORTABLE_RELAXED);
			break;
		}
		item->shared = shared;
		portable_atomic_fetch_add(&shared->made, 1, PORTABLE_RELAXED);
		memset(&parcel, 0, sizeof(parcel));
		parcel.bytes = 64U;
		parcel.payload = item;
		parcel.release = test_hammer_release;
		number = portable_atomic_load(&shared->numbers[round % TEST_HAMMER_WINDOWS], PORTABLE_ACQUIRE);
		navigate = round % 5U == 4U;
		if (navigate)
			error = opener_send(shared->openers, &shared->parent, number, &parcel);
		else
			error = opener_post(shared->openers, &shared->parent, number, &parcel);

		/* A gone window and a full queue are the only refusals. */
		if (error == 0 && navigate)
			portable_atomic_fetch_add(&shared->navigations, 1, PORTABLE_RELAXED);
		else if (error == 0)
			portable_atomic_fetch_add(&shared->posts, 1, PORTABLE_RELAXED);
		else if (error != ENOENT && error != ENOBUFS)
			portable_atomic_fetch_add(&shared->errors, 1, PORTABLE_RELAXED);
	}
}

/* Takes four items of a window's queues, releasing each. */
static void
test_hammer_take(
	struct test_hammer *shared,
	struct test_hammer_window *window)
{
	struct opener_parcel out;
	unsigned step;
	int took;

	for (step = 0U; step < 4U; step++) {
		took = opener_take(shared->openers, window, &out);
		if (took == 0)
			continue;
		portable_atomic_fetch_add(&shared->takes, 1, PORTABLE_RELAXED);
		out.release(out.payload);
	}
}

/* Opens a window again and again, changes its documents, and leaves. */
static void
test_hammer_child(
	void *argument)
{
	struct test_hammer_worker *worker;
	struct test_hammer *shared;
	struct test_hammer_window *window;
	uint64_t number;
	unsigned round;
	int error;

	worker = argument;
	shared = worker->shared;
	for (round = 0U; round < TEST_HAMMER_ROUNDS; round++) {
		/* A reservation whose number the senders see at once. */
		error = opener_reserve(shared->openers, &shared->parent, &number);
		if (error != 0) {
			portable_atomic_fetch_add(&shared->errors, 1, PORTABLE_RELAXED);
			continue;
		}
		portable_atomic_store(&shared->numbers[worker->index], number, PORTABLE_RELEASE);
		window = calloc(1U, sizeof(*window));
		if (window == NULL) {
			opener_drop(shared->openers, number);
			portable_atomic_fetch_add(&shared->errors, 1, PORTABLE_RELAXED);
			break;
		}
		window->shared = shared;
		window->mark = TEST_HAMMER_MARK;
		error = opener_enter(shared->openers, number, test_hammer_ring, window);
		if (error != 0)
			portable_atomic_fetch_add(&shared->errors, 1, PORTABLE_RELAXED);

		/* A first document, one that is lost before it shows, and another that shows. */
		opener_publish(shared->openers, window, NULL);
		opener_shown(shared->openers, window);
		test_hammer_take(shared, window);
		opener_publish(shared->openers, window, NULL);
		opener_lost(shared->openers, window, 1);
		test_hammer_take(shared, window);
		opener_publish(shared->openers, window, NULL);
		opener_shown(shared->openers, window);
		test_hammer_take(shared, window);

		/* No wake can come after leave, so the mark is cleared and the window freed. */
		opener_leave(shared->openers, window);
		window->mark = 0U;
		free(window);
	}
}

/* Runs four senders against four windows that come and go, under ASan and TSan as the other tests. */
static void
test_navigation_concurrency(void)
{
	struct test_hammer shared;
	struct test_hammer_worker workers[TEST_HAMMER_SENDERS + TEST_HAMMER_WINDOWS];
	struct wb_thread threads[TEST_HAMMER_SENDERS + TEST_HAMMER_WINDOWS];
	unsigned total;
	unsigned i;
	int error;

	/* A parent window that is shown, so it may reserve and send. */
	memset(&shared, 0, sizeof(shared));
	memset(threads, 0, sizeof(threads));
	error = view_openers_create(&shared.openers);
	test_check(error == 0, "hammer: create registry", "error=%d", error);
	shared.parent.shared = &shared;
	shared.parent.mark = TEST_HAMMER_MARK;
	error = opener_enter(shared.openers, 0U, test_hammer_ring, &shared.parent);
	test_check(error == 0, "hammer: parent enter", "error=%d", error);
	opener_publish(shared.openers, &shared.parent, NULL);
	opener_shown(shared.openers, &shared.parent);

	/* The senders first, then the windows. */
	total = TEST_HAMMER_SENDERS + TEST_HAMMER_WINDOWS;
	for (i = 0U; i < total; i++) {
		workers[i].shared = &shared;
		workers[i].index = i < TEST_HAMMER_SENDERS ? i : i - TEST_HAMMER_SENDERS;
		error = wb_thread_start("opener-hammer", WB_SCRIPT_STACK_32,
		    i < TEST_HAMMER_SENDERS ? test_hammer_sender : test_hammer_child, &workers[i], &threads[i]);
		if (error != 0)
			break;
	}
	test_check(i == total, "hammer: started the threads", "started=%u", i);

	/* The windows end, then the senders are told to. */
	for (i = TEST_HAMMER_SENDERS; i < total; i++)
		wb_thread_join(&threads[i]);
	portable_atomic_store(&shared.stop, 1, PORTABLE_RELEASE);
	for (i = 0U; i < TEST_HAMMER_SENDERS; i++)
		wb_thread_join(&threads[i]);
	opener_leave(shared.openers, &shared.parent);
	view_openers_destroy(shared.openers);

	/* Only the allowed refusals, no late wake, every payload released, and every kind of step taken. */
	test_check(shared.errors == 0 && shared.stray_rings == 0U, "hammer: no unexpected error or late wake",
	    "errors=%d stray=%u", shared.errors, shared.stray_rings);
	test_check(shared.made == shared.freed, "hammer: every payload released once", "made=%d freed=%d", shared.made, shared.freed);
	test_check(shared.posts > 0 && shared.navigations > 0 && shared.takes > 0 && shared.rings > 0U,
	    "hammer: posts, navigations, takes and wakes all happened",
	    "posts=%d navigations=%d takes=%d rings=%u", shared.posts, shared.navigations, shared.takes, shared.rings);
}
#endif

#ifdef OPENER_TEST_ALLOC
/* Arms the allocator wrapper to fail after skip successful allocations. */
static void
test_alloc_arm(
	int skip)
{
	test_alloc_calls = 0;
	test_alloc_injected = 0;
	test_alloc_fail_in = skip;
}

/* Disarms allocation failure injection. */
static void
test_alloc_disarm(void)
{
	test_alloc_fail_in = -1;
}

/* Exercises every allocation site in opener.c one failure at a time. */
static void
test_allocation_failures(void)
{
	struct view_openers *openers;
	struct test_view_ctx views[12];
	struct test_view_ctx extra_view;
	struct test_token token;
	struct test_token token2;
	struct test_token token_nav;
	struct opener_parcel parcel;
	struct opener_parcel out;
	uint64_t numbers[12];
	uint64_t reserved;
	int step;
	int error;
	int took;
	size_t i;

	/* 1. view_openers_create: fails calloc of struct view_openers and calloc of mutex. */
	for (step = 0; step < 10; step++) {
		openers = NULL;
		test_alloc_arm(step);
		error = view_openers_create(&openers);
		test_alloc_disarm();
		if (!test_alloc_injected) {
			test_check(error == 0 && openers != NULL, "alloc: create succeeds once faults stop", "step=%d error=%d", step, error);
			view_openers_destroy(openers);
			break;
		}
		test_check(error == ENOMEM && openers == NULL, "alloc: create returns ENOMEM on fault", "step=%d error=%d", step, error);
	}
	test_check(step >= 2, "alloc: create exercised both registry and mutex allocations", "fault_points=%d", step);

	/* 2. opener_enter initial push: fails vector growth cleanly without advancing counters. */
	memset(views, 0, sizeof(views));
	memset(&extra_view, 0, sizeof(extra_view));
	error = view_openers_create(&openers);
	test_check(error == 0, "alloc: create for enter initial push", "error=%d", error);

	test_alloc_arm(0);
	error = opener_enter(openers, 0U, test_fake_ring, &views[0]);
	test_alloc_disarm();
	test_check(test_alloc_injected && error == ENOMEM, "alloc: enter initial vector push fails with ENOMEM", "error=%d injected=%d", error, test_alloc_injected);

	/* Retrying enter after failure must succeed cleanly. */
	error = opener_enter(openers, 0U, test_fake_ring, &views[0]);
	test_check(error == 0, "alloc: enter succeeds on retry", "error=%d", error);

	/* 3. opener_enter growth push (9th row when capacity doubles from 8 to 16). */
	for (i = 1U; i < 8U; i++) {
		error = opener_enter(openers, 0U, test_fake_ring, &views[i]);
		if (error != 0)
			break;
	}
	test_check(i == 8U, "alloc: filled initial vector capacity of 8", "count=%zu", i);

	test_alloc_arm(0);
	error = opener_enter(openers, 0U, test_fake_ring, &views[8]);
	test_alloc_disarm();
	test_check(test_alloc_injected && error == ENOMEM, "alloc: enter vector growth fails with ENOMEM", "error=%d injected=%d", error, test_alloc_injected);

	/* Existing rows remain intact after growth failure. */
	opener_publish(openers, &views[0], NULL);
	opener_shown(openers, &views[0]);
	error = opener_enter(openers, 0U, test_fake_ring, &views[8]);
	test_check(error == 0, "alloc: enter growth succeeds on retry", "error=%d", error);
	view_openers_destroy(openers);

	/* 4. opener_reserve vector growth push: fails cleanly leaving *number == 0 and existing rows intact. */
	memset(views, 0, sizeof(views));
	memset(numbers, 0, sizeof(numbers));
	(void)view_openers_create(&openers);
	(void)opener_enter(openers, 0U, test_fake_ring, &views[0]);
	opener_publish(openers, &views[0], NULL);
	opener_shown(openers, &views[0]);
	for (i = 0U; i < 7U; i++)
		(void)opener_reserve(openers, &views[0], &numbers[i]);

	/* Row count is now 8 (parent + 7 reserved); the 8th reservation triggers realloc. */
	reserved = 777U;
	test_alloc_arm(0);
	error = opener_reserve(openers, &views[0], &reserved);
	test_alloc_disarm();
	test_check(test_alloc_injected && error == ENOMEM && reserved == 0U,
	    "alloc: reserve vector growth fails with ENOMEM and zeros number", "error=%d num=%llu", error, (unsigned long long)reserved);

	/* Retry succeeds with the next monotonic number and parent's existing reservations work. */
	error = opener_reserve(openers, &views[0], &numbers[7]);
	test_check(error == 0 && numbers[7] == numbers[6] + 1U, "alloc: reserve retry keeps monotonic number", "prev=%llu next=%llu",
	    (unsigned long long)numbers[6], (unsigned long long)numbers[7]);

	/* 5. opener_post node allocation failure: returns ENOMEM and releases payload outside lock. */
	test_release_probe = openers;
	(void)opener_enter(openers, numbers[0], test_fake_ring, &extra_view);
	opener_publish(openers, &extra_view, NULL);
	opener_shown(openers, &extra_view);

	test_token_init(&token, 700, 1);
	parcel = test_make_parcel(&token, 4096U);
	test_alloc_arm(0);
	error = opener_post(openers, &views[0], numbers[0], &parcel);
	test_alloc_disarm();
	test_check(test_alloc_injected && error == ENOMEM && token.releases == 1 && extra_view.ring_count == 0,
	    "alloc: post node malloc failure returns ENOMEM, releases payload, does not ring",
	    "error=%d rel=%d rings=%d", error, token.releases, extra_view.ring_count);

	/* Retry post succeeds, then a second post fails malloc leaving the first intact. */
	test_token_init(&token, 701, 1);
	parcel = test_make_parcel(&token, 4096U);
	error = opener_post(openers, &views[0], numbers[0], &parcel);
	test_check(error == 0 && extra_view.ring_count == 1, "alloc: post retry succeeds", "error=%d rings=%d", error, extra_view.ring_count);

	test_token_init(&token2, 702, 1);
	parcel = test_make_parcel(&token2, 128U);
	test_alloc_arm(0);
	error = opener_post(openers, &views[0], numbers[0], &parcel);
	test_alloc_disarm();
	test_check(test_alloc_injected && error == ENOMEM && token2.releases == 1,
	    "alloc: second post malloc failure leaves first post intact", "error=%d rel2=%d", error, token2.releases);

	/* 6. Zero-allocation operations succeed with fault armed at 0: send, take, publish, shown, lost, drop, leave, destroy. */
	test_token_init(&token_nav, 703, 1);
	parcel = test_make_parcel(&token_nav, 64U);
	test_alloc_arm(0);
	error = opener_send(openers, &views[0], numbers[0], &parcel);
	took = opener_take(openers, &extra_view, &out);
	test_alloc_disarm();
	test_check(!test_alloc_injected && error == 0 && took == 1 && out.kind == OPENER_PARCEL_NAVIGATE && out.payload == &token_nav,
	    "alloc: send and take perform zero allocations", "injected=%d error=%d took=%d", test_alloc_injected, error, took);
	out.release(out.payload);

	test_alloc_arm(0);
	took = opener_take(openers, &extra_view, &out);
	test_alloc_disarm();
	test_check(!test_alloc_injected && took == 1 && out.payload == &token, "alloc: first post survived second-post OOM", "took=%d", took);
	out.release(out.payload);

	test_alloc_arm(0);
	opener_publish(openers, &extra_view, NULL);
	opener_lost(openers, &extra_view, 1);
	opener_publish(openers, &extra_view, NULL);
	opener_shown(openers, &extra_view);
	opener_drop(openers, numbers[1]);
	opener_leave(openers, &extra_view);
	opener_leave(openers, &views[0]);
	test_release_probe = NULL;
	view_openers_destroy(openers);
	test_alloc_disarm();
	test_check(!test_alloc_injected, "alloc: publish/lost/shown/drop/leave/destroy perform zero allocations", "injected=%d", test_alloc_injected);
}
#endif

#ifdef OPENER_TEST_INTERNALS
/* Counts active rows in the registry under its lock (test-only helper). */
static size_t
test_openers_row_count(
	struct view_openers *openers)
{
	size_t count;

	wb_mutex_lock(&openers->lock);

	count = openers->windows.count;

	wb_mutex_unlock(&openers->lock);
	return count;
}

/* Reads total queued post bytes in the registry under its lock (test-only helper). */
static size_t
test_openers_total_bytes(
	struct view_openers *openers)
{
	size_t bytes;

	wb_mutex_lock(&openers->lock);

	bytes = openers->total_bytes;

	wb_mutex_unlock(&openers->lock);
	return bytes;
}

/* Verifies CLOSING state semantics and opener_take group-mismatch filtering. */
static void
test_internal_closing_and_group_filter(void)
{
	struct view_openers *openers;
	struct test_view_ctx parent;
	struct test_view_ctx child;
	struct opener_window *row;
	struct test_token t[8];
	struct opener_parcel parcel;
	struct opener_parcel out;
	uint64_t num_child;
	size_t i;
	int error;
	int took;

	/* Sets up parent and child in the same group. */
	memset(&parent, 0, sizeof(parent));
	memset(&child, 0, sizeof(child));
	for (i = 0U; i < 8U; i++)
		test_token_init(&t[i], (int)(800U + i), 1);

	(void)view_openers_create(&openers);
	test_release_probe = openers;
	(void)opener_enter(openers, 0U, test_fake_ring, &parent);
	opener_publish(openers, &parent, NULL);
	opener_shown(openers, &parent);
	(void)opener_reserve(openers, &parent, &num_child);
	(void)opener_enter(openers, num_child, test_fake_ring, &child);
	opener_publish(openers, &child, NULL);
	opener_shown(openers, &child);
	test_check(test_openers_row_count(openers) == 2U, "internal: two rows present", "count=%zu", test_openers_row_count(openers));

	/* Simulates a row moving to CLOSING: post still accepted, send rejected, publish/lost preserve CLOSING. */
	wb_mutex_lock(&openers->lock);

	row = opener_row_of(openers, &child);
	row->state = OPENER_CLOSING;

	wb_mutex_unlock(&openers->lock);

	parcel = test_make_parcel(&t[0], 100U);
	error = opener_post(openers, &parent, num_child, &parcel);
	test_check(error == 0 && t[0].releases == 0, "internal: post accepted in CLOSING", "error=%d", error);

	parcel = test_make_parcel(&t[1], 100U);
	error = opener_send(openers, &parent, num_child, &parcel);
	test_check(error == ENOENT && t[1].releases == 1, "internal: send rejected in CLOSING", "error=%d rel=%d", error, t[1].releases);

	/* publish and lost(0) must keep state == OPENER_CLOSING. */
	opener_publish(openers, &child, NULL);
	test_check(t[0].releases == 1 && test_openers_total_bytes(openers) == 0U, "internal: publish in CLOSING drops posts", "rel=%d bytes=%zu",
	    t[0].releases, test_openers_total_bytes(openers));
	opener_lost(openers, &child, 0);
	wb_mutex_lock(&openers->lock);

	row = opener_row_of(openers, &child);
	error = row->state == OPENER_CLOSING ? 0 : 1;
	row->state = OPENER_LIVE;

	wb_mutex_unlock(&openers->lock);
	test_check(error == 0, "internal: publish and lost(0) preserve CLOSING state", "mismatch=%d", error);

	/* Tests opener_take discarding parcels whose group no longer matches the row's current group. */
	opener_shown(openers, &child);
	parcel = test_make_parcel(&t[2], 50U);
	(void)opener_send(openers, &parent, num_child, &parcel);
	parcel = test_make_parcel(&t[3], 60U);
	(void)opener_post(openers, &parent, num_child, &parcel);
	parcel = test_make_parcel(&t[4], 70U);
	(void)opener_post(openers, &parent, num_child, &parcel);

	/* Advances child's group while leaving t[2] and t[3] tagged with the old group, and re-tags t[4] to the new group. */
	wb_mutex_lock(&openers->lock);

	row = opener_row_of(openers, &child);
	row->group = 999U;
	row->post_tail->parcel.group = 999U;

	wb_mutex_unlock(&openers->lock);

	/* opener_take must drop stale nav t[2] and stale post t[3] outside lock, then return matching post t[4]. */
	took = opener_take(openers, &child, &out);
	test_check(took == 1 && out.kind == OPENER_PARCEL_POST && out.payload == &t[4] && t[2].releases == 1 && t[3].releases == 1 &&
	    test_openers_total_bytes(openers) == 0U,
	    "internal: take drops stale group nav/post outside lock and returns matching post",
	    "took=%d rel=%d,%d bytes=%zu", took, t[2].releases, t[3].releases, test_openers_total_bytes(openers));
	out.release(out.payload);

	opener_leave(openers, &child);
	opener_leave(openers, &parent);
	test_check(test_openers_row_count(openers) == 0U && test_openers_total_bytes(openers) == 0U,
	    "internal: zero rows and zero bytes after all leave",
	    "rows=%zu bytes=%zu", test_openers_row_count(openers), test_openers_total_bytes(openers));

	test_release_probe = NULL;
	view_openers_destroy(openers);
}

/* Checks that a bridge's parcels outlive a new document where posts do not, and that the bridges' numbers are never the same. */
static void
test_internal_bridge_parcels(void)
{
	struct view_openers *openers;
	struct test_view_ctx parent;
	struct test_view_ctx child;
	struct test_token t[5];
	struct opener_parcel parcel;
	struct opener_parcel out;
	uint64_t num_child;
	uint64_t first;
	uint64_t second;
	size_t i;
	int took;

	/* Two shown windows of one group. */
	memset(&parent, 0, sizeof(parent));
	memset(&child, 0, sizeof(child));
	for (i = 0U; i < 5U; i++)
		test_token_init(&t[i], (int)(900U + i), 1);
	(void)view_openers_create(&openers);
	test_release_probe = openers;
	(void)opener_enter(openers, 0U, test_fake_ring, &parent);
	opener_publish(openers, &parent, NULL);
	opener_shown(openers, &parent);
	(void)opener_reserve(openers, &parent, &num_child);
	(void)opener_enter(openers, num_child, test_fake_ring, &child);
	opener_publish(openers, &child, NULL);
	opener_shown(openers, &child);

	/* The numbers of bridges are never 0 and never the same. */
	first = opener_bridge(openers);
	second = opener_bridge(openers);
	test_check(first != 0U && second != 0U && first != second, "bridge: two numbers differ",
	    "first=%llu second=%llu", (unsigned long long)first, (unsigned long long)second);

	/* A post, a bridge's parcel, a post and a bridge's parcel wait; the next document drops the posts only. */
	parcel = test_make_parcel(&t[0], 10U);
	(void)opener_post(openers, &parent, num_child, &parcel);
	parcel = test_make_parcel(&t[1], 20U);
	parcel.kind = OPENER_PARCEL_PORT;
	(void)opener_post(openers, &parent, num_child, &parcel);
	parcel = test_make_parcel(&t[2], 30U);
	(void)opener_post(openers, &parent, num_child, &parcel);
	parcel = test_make_parcel(&t[3], 40U);
	parcel.kind = OPENER_PARCEL_PORT;
	(void)opener_post(openers, &parent, num_child, &parcel);
	opener_publish(openers, &child, NULL);
	test_check(t[0].releases == 1 && t[2].releases == 1 && t[1].releases == 0 && t[3].releases == 0 &&
	    test_openers_total_bytes(openers) == 60U, "bridge: a new document drops the posts only",
	    "rel=%d,%d,%d,%d bytes=%zu", t[0].releases, t[1].releases, t[2].releases, t[3].releases, test_openers_total_bytes(openers));

	/* A document that never showed leaves them too; they come in order once a page shows. */
	opener_lost(openers, &child, 1);
	took = opener_take(openers, &child, &out);
	test_check(took == 1 && out.kind == OPENER_PARCEL_PORT && out.payload == &t[1], "bridge: the first parcel stays first",
	    "took=%d kind=%d", took, (int)out.kind);
	out.release(out.payload);
	took = opener_take(openers, &child, &out);
	test_check(took == 1 && out.kind == OPENER_PARCEL_PORT && out.payload == &t[3] && test_openers_total_bytes(openers) == 0U,
	    "bridge: the second follows it", "took=%d kind=%d bytes=%zu", took, (int)out.kind, test_openers_total_bytes(openers));
	out.release(out.payload);

	/* A window that leaves takes them with it. */
	parcel = test_make_parcel(&t[4], 50U);
	parcel.kind = OPENER_PARCEL_PORT;
	(void)opener_post(openers, &parent, num_child, &parcel);
	opener_leave(openers, &child);
	test_check(t[4].releases == 1 && test_openers_total_bytes(openers) == 0U, "bridge: leaving drops the parcels",
	    "rel=%d bytes=%zu", t[4].releases, test_openers_total_bytes(openers));

	opener_leave(openers, &parent);
	test_release_probe = NULL;
	view_openers_destroy(openers);
}

/* Reads one row's queued post bytes and count under the registry lock (test-only helper). */
static size_t
test_openers_post_volume(
	struct view_openers *openers,
	const struct test_view_ctx *view,
	size_t *count)
{
	const struct opener_window *row;
	size_t bytes;

	wb_mutex_lock(&openers->lock);

	row = opener_row_of(openers, view);
	bytes = row->post_bytes;
	*count = row->post_count;

	wb_mutex_unlock(&openers->lock);
	return bytes;
}

/* Verifies that a remembered navigation's bytes count against the instance limit with the queued posts. */
static void
test_internal_navigation_bytes(void)
{
	struct view_openers *openers;
	struct test_view_ctx parent;
	struct test_view_ctx child[2];
	struct opener_window *row;
	struct test_token t[10];
	struct opener_parcel parcel;
	struct opener_parcel out;
	uint64_t number[2];
	uint64_t reserved;
	const size_t mega = (size_t)1024U * 1024U;
	size_t count;
	size_t bytes;
	size_t i;
	int rings;
	int error;
	int second;
	int took;

	/* A parent and two children of one group, each shown. */
	memset(&parent, 0, sizeof(parent));
	memset(child, 0, sizeof(child));
	for (i = 0U; i < 10U; i++)
		test_token_init(&t[i], (int)(900U + i), 1);
	(void)view_openers_create(&openers);
	test_release_probe = openers;
	(void)opener_enter(openers, 0U, test_fake_ring, &parent);
	opener_publish(openers, &parent, NULL);
	opener_shown(openers, &parent);
	for (i = 0U; i < 2U; i++) {
		(void)opener_reserve(openers, &parent, &number[i]);
		(void)opener_enter(openers, number[i], test_fake_ring, &child[i]);
		opener_publish(openers, &child[i], NULL);
		opener_shown(openers, &child[i]);
	}

	/* A navigation within the limit adds its bytes to the total and to no row's post volume. */
	parcel = test_make_parcel(&t[0], 100U * mega);
	error = opener_send(openers, &parent, number[0], &parcel);
	bytes = test_openers_post_volume(openers, &child[0], &count);
	test_check(error == 0 && test_openers_total_bytes(openers) == 100U * mega && bytes == 0U && count == 0U,
	    "nav: a navigation counts against the instance total only",
	    "error=%d total=%zu post_bytes=%zu count=%zu", error, test_openers_total_bytes(openers), bytes, count);

	/* What does not fit beside it is refused, navigation and post alike, and wakes nobody. */
	rings = child[1].ring_count;
	parcel = test_make_parcel(&t[1], 157U * mega);
	error = opener_send(openers, &parent, number[1], &parcel);
	parcel = test_make_parcel(&t[2], 157U * mega);
	second = opener_post(openers, &parent, number[1], &parcel);
	test_check(error == ENOBUFS && second == ENOBUFS && t[1].releases == 1 && t[2].releases == 1 &&
	    test_openers_total_bytes(openers) == 100U * mega && child[1].ring_count == rings,
	    "nav: what exceeds the total beside it is refused",
	    "send=%d post=%d rel=%d,%d total=%zu rings=%d", error, second, t[1].releases, t[2].releases,
	    test_openers_total_bytes(openers), child[1].ring_count - rings);

	/* A replacement counts without the one it replaces. */
	parcel = test_make_parcel(&t[3], 256U * mega);
	error = opener_send(openers, &parent, number[0], &parcel);
	test_check(error == 0 && t[0].releases == 1 && test_openers_total_bytes(openers) == 256U * mega,
	    "nav: a replacement may fill the whole total",
	    "error=%d rel=%d total=%zu", error, t[0].releases, test_openers_total_bytes(openers));

	/* A replacement that does not fit leaves the earlier one where it was. */
	parcel = test_make_parcel(&t[4], 256U * mega + 1U);
	error = opener_send(openers, &parent, number[0], &parcel);
	bytes = test_openers_total_bytes(openers);
	took = opener_take(openers, &child[0], &out);
	test_check(error == ENOBUFS && t[4].releases == 1 && bytes == 256U * mega && took == 1 && out.payload == &t[3] &&
	    test_openers_total_bytes(openers) == 0U,
	    "nav: a refused replacement keeps the earlier navigation",
	    "error=%d rel=%d total=%zu took=%d after=%zu", error, t[4].releases, bytes, took, test_openers_total_bytes(openers));
	if (took == 1)
		out.release(out.payload);

	/* A dropped reservation gives its navigation's bytes back. */
	(void)opener_reserve(openers, &parent, &reserved);
	parcel = test_make_parcel(&t[5], 10U * mega);
	(void)opener_send(openers, &parent, reserved, &parcel);
	opener_drop(openers, reserved);
	test_check(t[5].releases == 1 && test_openers_total_bytes(openers) == 0U,
	    "nav: a dropped reservation gives the bytes back", "rel=%d total=%zu", t[5].releases, test_openers_total_bytes(openers));

	/* A window that leaves gives its navigation's bytes back. */
	parcel = test_make_parcel(&t[6], 20U * mega);
	(void)opener_send(openers, &parent, number[1], &parcel);
	opener_leave(openers, &child[1]);
	test_check(t[6].releases == 1 && test_openers_total_bytes(openers) == 0U,
	    "nav: a window that leaves gives the bytes back", "rel=%d total=%zu", t[6].releases, test_openers_total_bytes(openers));

	/* A navigation of another group is dropped by take, and its bytes go back. */
	parcel = test_make_parcel(&t[7], 30U * mega);
	(void)opener_send(openers, &parent, number[0], &parcel);
	wb_mutex_lock(&openers->lock);

	row = opener_row_of(openers, &child[0]);
	row->group = 999U;

	wb_mutex_unlock(&openers->lock);
	took = opener_take(openers, &child[0], &out);
	test_check(took == 0 && t[7].releases == 1 && test_openers_total_bytes(openers) == 0U,
	    "nav: a navigation of another group gives the bytes back",
	    "took=%d rel=%d total=%zu", took, t[7].releases, test_openers_total_bytes(openers));

	/* A window that is gone is told so before the size is judged. */
	parcel = test_make_parcel(&t[8], 256U * mega + 1U);
	error = opener_send(openers, &parent, number[1], &parcel);
	test_check(error == ENOENT && t[8].releases == 1, "nav: a gone window comes before the size", "error=%d rel=%d", error, t[8].releases);

	opener_leave(openers, &child[0]);
	opener_leave(openers, &parent);
	test_release_probe = NULL;
	view_openers_destroy(openers);
}

/* Fills an arrival with a policy and an origin, reached by no redirect and not about:blank. */
static void
test_arrival_fill(
	struct opener_arrival *arrival,
	enum opener_policy policy,
	const char *origin)
{
	memset(arrival, 0, sizeof(*arrival));
	arrival->policy = policy;
	arrival->origin = origin;
}

/* Copies one window's row under the registry lock (test-only helper). */
static void
test_openers_row(
	struct view_openers *openers,
	const struct test_view_ctx *view,
	struct opener_window *row)
{
	const struct opener_window *found;

	wb_mutex_lock(&openers->lock);

	found = opener_row_of(openers, view);
	*row = *found;

	wb_mutex_unlock(&openers->lock);
}

/* Makes a registry with a parent showing first and a child that joined the window the parent reserved. */
static void
test_policy_pair(
	struct view_openers **openers,
	struct test_view_ctx *parent,
	struct test_view_ctx *child,
	const struct opener_arrival *first,
	uint64_t *number)
{
	memset(parent, 0, sizeof(*parent));
	memset(child, 0, sizeof(*child));
	(void)view_openers_create(openers);
	(void)opener_enter(*openers, 0U, test_fake_ring, parent);
	opener_publish(*openers, parent, first);
	opener_shown(*openers, parent);
	(void)opener_reserve(*openers, parent, number);
	(void)opener_enter(*openers, *number, test_fake_ring, child);
}

/* Takes both windows out of a registry made by test_policy_pair and destroys it. */
static void
test_policy_end(
	struct view_openers *openers,
	struct test_view_ctx *parent,
	struct test_view_ctx *child)
{
	opener_leave(openers, child);
	opener_leave(openers, parent);
	view_openers_destroy(openers);
}

/*
 * Publishes every pair of policies, with every origin and redirect, as a
 * window's first document and as a later one, and compares whether the window
 * keeps its number and group with the table.  K keeps, C parts; a row of the
 * table is the earlier policy, a letter of it the arriving one.
 */
static void
test_internal_policy_matrix(void)
{
	static const enum opener_policy policies[4] = {
		OPENER_POLICY_NONE,
		OPENER_POLICY_SAME_ORIGIN,
		OPENER_POLICY_SAME_ORIGIN_ALLOW_POPUPS,
		OPENER_POLICY_NOOPENER_ALLOW_POPUPS
	};
	static const char *const table[7][4] = {
		{ "KCCC", "CKCC", "KCKC", "KCCC" },	/* first, no redirect, same origin */
		{ "KCCC", "CCCC", "KCCC", "KCCC" },	/* first, no redirect, another or empty origin */
		{ "KCCC", "CCCC", "KCCC", "KCCC" },	/* first, redirected */
		{ "KCCC", "CKCC", "CCKC", "CCCK" },	/* later, no redirect, same origin */
		{ "KCCC", "CCCC", "CCCC", "CCCC" },	/* later, no redirect, another or empty origin */
		{ "KCCC", "CCCC", "CCCC", "CCCC" },	/* later, redirected */
		{ "CCCC", "CCCC", "CCCC", "CCCC" }	/* any, a response on the way had a policy */
	};
	struct view_openers *openers;
	struct test_view_ctx parent;
	struct test_view_ctx child;
	struct opener_window above;
	struct opener_window before;
	struct opener_window after;
	struct opener_arrival earlier;
	struct opener_arrival arriving;
	uint64_t number;
	unsigned cells;
	unsigned wrong;
	unsigned prior;
	unsigned next;
	unsigned origin;
	unsigned redirect;
	unsigned later;
	unsigned line;
	int kept;
	int parted;
	int passed;

	/* One fresh registry for each combination of the five choices. */
	cells = 0U;
	wrong = 0U;
	for (prior = 0U; prior < 4U; prior++) {
		for (next = 0U; next < 4U; next++) {
			for (origin = 0U; origin < 3U; origin++) {
				for (redirect = 0U; redirect < 3U; redirect++) {
					for (later = 0U; later < 2U; later++) {
						/* The same origin, another one, or two empty ones. */
						test_arrival_fill(&earlier, policies[prior], "https://a");
						test_arrival_fill(&arriving, policies[next], "https://a");
						if (origin == 1U) {
							arriving.origin = "https://b";
						} else if (origin == 2U) {
							earlier.origin = NULL;
							arriving.origin = "";
						}

						/* No redirect, a redirect, or a redirect through a response with a policy. */
						if (redirect == 1U) {
							arriving.redirected = 1;
						} else if (redirect == 2U) {
							arriving.redirected = 1;
							arriving.hop_policy = 1;
						}

						/* The first document is judged against what the parent showed; a later one against its own. */
						if (later == 0U) {
							test_policy_pair(&openers, &parent, &child, &earlier, &number);
						} else {
							test_policy_pair(&openers, &parent, &child, NULL, &number);
							opener_publish(openers, &child, &earlier);
							opener_shown(openers, &child);
						}
						test_openers_row(openers, &parent, &above);
						test_openers_row(openers, &child, &before);
						opener_publish(openers, &child, &arriving);
						test_openers_row(openers, &child, &after);

						/* Kept is the same number and group; parted is a number and a group never used. */
						kept = 0;
						if (after.number == before.number && after.group == before.group)
							kept = 1;
						parted = 0;
						if (after.number > before.number && after.number > above.number &&
						    after.group > before.group && after.group > above.group)
							parted = 1;

						/* Picks the table's line for this case and compares with its letter. */
						if (redirect == 2U) {
							line = 6U;
						} else if (redirect == 1U) {
							line = 2U + later * 3U;
						} else {
							line = later * 3U;
							if (origin != 0U)
								line++;
						}
						if (table[line][prior][next] == 'K') {
							passed = kept;
						} else {
							passed = parted;
						}
						if (!passed) {
							printf("wrong cell: later=%u redirect=%u origin=%u prior=%u next=%u kept=%d parted=%d\n",
							    later, redirect, origin, prior, next, kept, parted);
							wrong++;
						}
						cells++;
						test_policy_end(openers, &parent, &child);
					}
				}
			}
		}
	}
	test_check(cells == 288U && wrong == 0U, "internal: opener policy matrix", "cells=%u wrong=%u", cells, wrong);
}

/* Verifies what parting a window does to its queues, its limits and its later documents. */
static void
test_internal_policy_cases(void)
{
	struct view_openers *openers;
	struct test_view_ctx parent;
	struct test_view_ctx child;
	struct opener_window above;
	struct opener_window row;
	struct opener_window after;
	struct opener_arrival own;
	struct opener_arrival same;
	struct opener_arrival blank;
	struct test_token t[8];
	struct opener_parcel parcel;
	struct opener_parcel out;
	uint64_t number;
	uint64_t reserved;
	size_t i;
	int error;
	int second;
	int third;
	int took;
	int kept;

	/* The documents used below: a policy of the same origin, and about:blank. */
	test_arrival_fill(&own, OPENER_POLICY_SAME_ORIGIN, NULL);
	test_arrival_fill(&same, OPENER_POLICY_SAME_ORIGIN, "https://a");
	test_arrival_fill(&blank, OPENER_POLICY_NONE, NULL);
	blank.blank = 1;
	for (i = 0U; i < 8U; i++)
		test_token_init(&t[i], (int)(1000U + i), 1);

	/* A parted window gives up its queues, and its old number reaches nobody. */
	test_policy_pair(&openers, &parent, &child, NULL, &number);
	test_release_probe = openers;
	opener_publish(openers, &child, NULL);
	opener_shown(openers, &child);
	test_openers_row(openers, &parent, &above);
	parcel = test_make_parcel(&t[0], 100U);
	(void)opener_send(openers, &parent, number, &parcel);
	parcel = test_make_parcel(&t[1], 100U);
	(void)opener_post(openers, &parent, number, &parcel);
	opener_publish(openers, &child, &own);
	test_check(t[0].releases == 1 && t[1].releases == 1 && test_openers_total_bytes(openers) == 0U,
	    "coop: parting releases the navigation and the posts once",
	    "rel=%d,%d total=%zu", t[0].releases, t[1].releases, test_openers_total_bytes(openers));
	parcel = test_make_parcel(&t[2], 10U);
	error = opener_post(openers, &parent, number, &parcel);
	parcel = test_make_parcel(&t[3], 10U);
	second = opener_send(openers, &parent, number, &parcel);
	parcel = test_make_parcel(&t[4], 10U);
	third = opener_post(openers, &child, above.number, &parcel);
	test_openers_row(openers, &child, &row);
	test_check(error == ENOENT && second == ENOENT && third == ENOENT &&
	    row.creator == 0U && row.opener == 0U && row.made == 1 && row.held == 1,
	    "coop: a parted window and its former group cannot reach each other",
	    "post=%d send=%d back=%d creator=%llu opener=%llu made=%d held=%d", error, second, third,
	    (unsigned long long)row.creator, (unsigned long long)row.opener, row.made, row.held);
	test_policy_end(openers, &parent, &child);

	/* A parted window no longer counts among the windows its former opener waits for. */
	test_policy_pair(&openers, &parent, &child, NULL, &number);
	test_release_probe = openers;
	for (i = 1U; i < OPENER_WAITING_PER_CREATOR; i++)
		(void)opener_reserve(openers, &parent, &reserved);
	error = opener_reserve(openers, &parent, &reserved);
	opener_publish(openers, &child, &own);
	opener_lost(openers, &child, 0);
	second = opener_reserve(openers, &parent, &reserved);
	test_check(error == EAGAIN && second == 0, "coop: a parted window is not waited for", "before=%d after=%d", error, second);
	test_policy_end(openers, &parent, &child);

	/* What a window sent before it parted still arrives. */
	test_policy_pair(&openers, &parent, &child, NULL, &number);
	test_release_probe = openers;
	opener_publish(openers, &child, NULL);
	opener_shown(openers, &child);
	test_openers_row(openers, &parent, &above);
	parcel = test_make_parcel(&t[5], 10U);
	(void)opener_post(openers, &child, above.number, &parcel);
	opener_publish(openers, &child, &own);
	took = opener_take(openers, &parent, &out);
	test_check(took == 1 && out.payload == &t[5] && t[5].releases == 0,
	    "coop: a post sent before parting arrives", "took=%d rel=%d", took, t[5].releases);
	if (took == 1)
		out.release(out.payload);
	test_policy_end(openers, &parent, &child);

	/* A document lost before it was shown leaves the earlier one to judge by, and the parted group stays parted. */
	test_policy_pair(&openers, &parent, &child, NULL, &number);
	test_release_probe = openers;
	opener_publish(openers, &child, NULL);
	opener_shown(openers, &child);
	test_openers_row(openers, &child, &row);
	opener_publish(openers, &child, &own);
	test_openers_row(openers, &child, &above);
	opener_lost(openers, &child, 1);
	test_openers_row(openers, &child, &after);
	error = after.held;
	opener_publish(openers, &child, NULL);
	test_openers_row(openers, &child, &after);
	kept = 0;
	if (after.number == above.number && after.group == above.group)
		kept = 1;
	test_check(above.number != row.number && above.group != row.group && error == 0 && kept == 1,
	    "coop: a lost document does not become the earlier one",
	    "parted=%d held=%d kept=%d", above.group != row.group, error, kept);
	test_policy_end(openers, &parent, &child);

	/* about:blank of a window that has shown nothing else is not judged, twice over, and the first real one is. */
	test_policy_pair(&openers, &parent, &child, &same, &number);
	test_release_probe = openers;
	test_openers_row(openers, &child, &row);
	opener_publish(openers, &child, &blank);
	opener_shown(openers, &child);
	parcel = test_make_parcel(&t[6], 10U);
	error = opener_post(openers, &parent, number, &parcel);
	took = opener_take(openers, &child, &out);
	if (took == 1)
		out.release(out.payload);
	opener_publish(openers, &child, &blank);
	opener_shown(openers, &child);
	test_openers_row(openers, &child, &above);
	opener_publish(openers, &child, &same);
	test_openers_row(openers, &child, &after);
	test_check(error == 0 && took == 1 && above.number == row.number && above.group == row.group &&
	    after.number == row.number && after.group == row.group,
	    "coop: about:blank before the first document keeps the window with its opener",
	    "post=%d took=%d group=%llu,%llu,%llu", error, took,
	    (unsigned long long)row.group, (unsigned long long)above.group, (unsigned long long)after.group);
	test_policy_end(openers, &parent, &child);

	/* After about:blank, a document without the policy parts from a parent that has it. */
	test_policy_pair(&openers, &parent, &child, &same, &number);
	test_release_probe = openers;
	opener_publish(openers, &child, &blank);
	opener_shown(openers, &child);
	opener_publish(openers, &child, &blank);
	opener_shown(openers, &child);
	test_openers_row(openers, &child, &row);
	opener_publish(openers, &child, NULL);
	test_openers_row(openers, &child, &after);
	test_check(after.number != row.number && after.group != row.group,
	    "coop: a document without the policy parts after about:blank",
	    "number=%llu,%llu group=%llu,%llu", (unsigned long long)row.number, (unsigned long long)after.number,
	    (unsigned long long)row.group, (unsigned long long)after.group);
	test_policy_end(openers, &parent, &child);

	/* An arrival that is not told counts as one without a policy. */
	test_policy_pair(&openers, &parent, &child, NULL, &number);
	test_release_probe = openers;
	opener_publish(openers, &child, &same);
	opener_shown(openers, &child);
	test_openers_row(openers, &child, &row);
	opener_publish(openers, &child, NULL);
	test_openers_row(openers, &child, &after);
	test_check(after.number != row.number && after.group != row.group,
	    "coop: a document told nothing of parts from the policy before it",
	    "group=%llu,%llu", (unsigned long long)row.group, (unsigned long long)after.group);
	test_policy_end(openers, &parent, &child);

	test_release_probe = NULL;
}

/* Publishes a document of an origin at an address to a window, and shows it. */
static void
test_show_page(
	struct view_openers *openers,
	struct test_view_ctx *view,
	const char *origin,
	const char *url)
{
	struct opener_arrival arrival;

	test_arrival_fill(&arrival, OPENER_POLICY_NONE, origin);
	arrival.url = url;
	opener_publish(openers, view, &arrival);
	opener_shown(openers, view);
}

/*
 * Makes window a showing a document of https://a.example and the window b it
 * reserves and that joins it, which has shown no document.
 */
static void
test_asking_setup(
	struct view_openers **openers,
	struct test_view_ctx *a,
	struct test_view_ctx *b,
	uint64_t *number_a,
	uint64_t *number_b)
{
	struct opener_window row;

	memset(a, 0, sizeof(*a));
	memset(b, 0, sizeof(*b));
	(void)view_openers_create(openers);
	test_release_probe = *openers;
	(void)opener_enter(*openers, 0U, test_fake_ring, a);
	test_show_page(*openers, a, "https://a.example", "https://a.example/a");
	test_openers_row(*openers, a, &row);
	*number_a = row.number;
	(void)opener_reserve(*openers, a, number_b);
	(void)opener_enter(*openers, *number_b, test_fake_ring, b);
}

/* Takes both windows out, and checks that no row or byte is left. */
static void
test_asking_end(
	struct view_openers *openers,
	struct test_view_ctx *a,
	struct test_view_ctx *b,
	const char *name)
{
	size_t rows;
	size_t bytes;

	opener_leave(openers, b);
	opener_leave(openers, a);
	rows = test_openers_row_count(openers);
	bytes = test_openers_total_bytes(openers);
	test_check(rows == 0U && bytes == 0U, name, "rows=%zu bytes=%zu", rows, bytes);
	test_release_probe = NULL;
	view_openers_destroy(openers);
}

/* Reads a window's address from another and compares what comes. */
static void
test_asking_url(
	struct view_openers *openers,
	struct test_view_ctx *from,
	uint64_t number,
	const char *origin,
	int expect,
	const char *text,
	const char *name)
{
	struct wb_buffer out;
	const char *read;
	int error;
	int same;

	wb_buffer_init(&out);
	error = opener_url(openers, from, number, origin, &out);
	read = "";
	if (out.length != 0U)
		read = wb_buffer_string(&out);
	same = strcmp(read, text) == 0;
	test_check(error == expect && same, name, "error=%d url=%s", error, read);
	wb_buffer_release(&out);
}

/* The address a window is told of another, as the other's documents come and go. */
static void
test_internal_addresses(void)
{
	struct view_openers *openers;
	struct test_view_ctx a;
	struct test_view_ctx b;
	struct test_view_ctx z;
	struct opener_arrival arrival;
	uint64_t number_a;
	uint64_t number_b;
	const char *origin;

	origin = "https://a.example";
	test_asking_setup(&openers, &a, &b, &number_a, &number_b);

	/* A window that has shown nothing is at about:blank, of the origin of the one that reserved it. */
	test_asking_url(openers, &a, number_b, origin, 0, "about:blank", "address: a reserved window is at about:blank");

	/* A published document is not told before it is shown, and then only to its own origin. */
	test_arrival_fill(&arrival, OPENER_POLICY_NONE, "https://b.example");
	arrival.url = "https://b.example/x";
	opener_publish(openers, &b, &arrival);
	test_asking_url(openers, &a, number_b, origin, 0, "about:blank", "address: a published page is not told before it shows");
	opener_shown(openers, &b);
	test_asking_url(openers, &a, number_b, origin, EACCES, "", "address: another origin's page is not told");
	test_asking_url(openers, &a, number_b, "", EACCES, "", "address: an empty origin is told nothing");
	test_asking_url(openers, &a, number_b, NULL, EACCES, "", "address: no origin is told nothing");

	/* A page of the same origin, and then the moves inside it. */
	test_show_page(openers, &b, origin, "https://a.example/b");
	test_asking_url(openers, &a, number_b, origin, 0, "https://a.example/b", "address: a page of the same origin is told");
	opener_place(openers, &b, "https://a.example/b#x", 2U);
	test_asking_url(openers, &a, number_b, origin, 0, "https://a.example/b#x", "address: a move inside the document is told");

	/* A page lost before it showed leaves the earlier one. */
	test_arrival_fill(&arrival, OPENER_POLICY_NONE, "https://c.example");
	arrival.url = "https://c.example/c";
	opener_publish(openers, &b, &arrival);
	opener_lost(openers, &b, 1);
	test_asking_url(openers, &a, number_b, origin, 0, "https://a.example/b#x", "address: a lost page leaves the earlier one");

	/* A window of another group, and a number that names none. */
	memset(&z, 0, sizeof(z));
	(void)opener_enter(openers, 0U, test_fake_ring, &z);
	test_show_page(openers, &z, origin, "https://a.example/z");
	test_asking_url(openers, &z, number_b, origin, ENOENT, "", "address: another group sees no window");
	test_asking_url(openers, &a, number_b + 1000U, origin, ENOENT, "", "address: a number of no window");
	opener_leave(openers, &z);

	/* An address that was not told cannot be read. */
	test_show_page(openers, &a, origin, NULL);
	test_asking_url(openers, &b, number_a, origin, ENOMEM, "", "address: a page whose address was not told");
	test_asking_end(openers, &a, &b, "address: nothing is left");

	/* The about:blank a window starts with changes its address, not its origin. */
	test_asking_setup(&openers, &a, &b, &number_a, &number_b);
	test_arrival_fill(&arrival, OPENER_POLICY_NONE, "");
	arrival.blank = 1;
	arrival.url = "about:blank#y";
	opener_publish(openers, &b, &arrival);
	opener_shown(openers, &b);
	test_asking_url(openers, &a, number_b, origin, 0, "about:blank#y", "address: the first about:blank keeps the origin");
	test_asking_end(openers, &a, &b, "address: nothing is left after about:blank");
}

/* The opener a window reads, and who may end that tie. */
static void
test_internal_opener_tie(void)
{
	struct view_openers *openers;
	struct test_view_ctx a;
	struct test_view_ctx b;
	uint64_t number_a;
	uint64_t number_b;
	uint64_t read;
	int error;
	int mine;

	/* A window reads its opener, and ends the tie itself. */
	test_asking_setup(&openers, &a, &b, &number_a, &number_b);
	read = opener_read(openers, &b);
	error = opener_disown(openers, &b, 0U);
	test_check(read == number_a && error == 0 && opener_read(openers, &b) == 0U, "opener: read and end its own", "read=%llu error=%d",
	    (unsigned long long)read, error);
	test_asking_end(openers, &a, &b, "opener: nothing is left");

	/* A window whose opener left has none. */
	test_asking_setup(&openers, &a, &b, &number_a, &number_b);
	opener_leave(openers, &a);
	read = opener_read(openers, &b);
	test_check(read == 0U, "opener: a window whose opener left has none", "read=%llu", (unsigned long long)read);
	test_asking_end(openers, &a, &b, "opener: nothing is left after the opener left");

	/* The opener ends the tie of a window it opened while that shows no document of its own. */
	test_asking_setup(&openers, &a, &b, &number_a, &number_b);
	mine = opener_is_mine(openers, &a, number_b);
	error = opener_disown(openers, &a, number_b);
	test_check(mine == 1 && error == 0 && opener_is_mine(openers, &a, number_b) == 0 && opener_read(openers, &b) == 0U,
	    "opener: the opener ends it while the window is blank", "mine=%d error=%d", mine, error);
	test_asking_end(openers, &a, &b, "opener: nothing is left after ending it");

	/* It may not once the window showed a document, and neither may a window that did not make it. */
	test_asking_setup(&openers, &a, &b, &number_a, &number_b);
	test_show_page(openers, &b, "https://b.example", "https://b.example/");
	error = opener_disown(openers, &a, number_b);
	test_check(error == EACCES && opener_is_mine(openers, &a, number_b) == 1, "opener: not after the window showed a document",
	    "error=%d", error);
	error = opener_disown(openers, &b, number_a);
	test_check(error == EACCES, "opener: not for a window the caller did not make", "error=%d", error);
	test_asking_end(openers, &a, &b, "opener: nothing is left after refusals");
}

/* Who may navigate whom: the maker, and the opened window its opener unless confined. */
static void
test_internal_navigation_rights(void)
{
	struct view_openers *openers;
	struct test_view_ctx a;
	struct test_view_ctx b;
	struct test_view_ctx c;
	struct test_token t[6];
	struct opener_parcel parcel;
	uint64_t number_a;
	uint64_t number_b;
	uint64_t number_c;
	int error[6];
	size_t i;

	for (i = 0U; i < 6U; i++)
		test_token_init(&t[i], (int)(1100U + i), 1);
	test_asking_setup(&openers, &a, &b, &number_a, &number_b);
	memset(&c, 0, sizeof(c));
	(void)opener_reserve(openers, &a, &number_c);

	/* The maker, the opened window, a sibling, and a confined opened window. */
	parcel = test_make_parcel(&t[0], 8U);
	error[0] = opener_send(openers, &a, number_b, &parcel);
	parcel = test_make_parcel(&t[1], 8U);
	error[1] = opener_send(openers, &b, number_a, &parcel);
	parcel = test_make_parcel(&t[2], 8U);
	error[2] = opener_send(openers, &b, number_c, &parcel);
	parcel = test_make_parcel(&t[3], 8U);
	parcel.confined = 1;
	error[3] = opener_send(openers, &b, number_a, &parcel);
	test_check(error[0] == 0 && error[1] == 0 && error[2] == EACCES && error[3] == EACCES,
	    "navigate: maker and opened window, not a sibling or a confined one", "error=%d,%d,%d,%d",
	    error[0], error[1], error[2], error[3]);

	/* Without the tie the opened window may not, and the maker still may. */
	(void)opener_disown(openers, &b, 0U);
	parcel = test_make_parcel(&t[4], 8U);
	error[4] = opener_send(openers, &b, number_a, &parcel);
	parcel = test_make_parcel(&t[5], 8U);
	error[5] = opener_send(openers, &a, number_b, &parcel);
	test_check(error[4] == EACCES && error[5] == 0, "navigate: after the tie ends", "error=%d,%d", error[4], error[5]);
	test_check(t[2].releases == 1 && t[3].releases == 1 && t[4].releases == 1 && t[0].releases == 1,
	    "navigate: a refused or replaced payload is released once", "rel=%d,%d,%d,%d",
	    t[2].releases, t[3].releases, t[4].releases, t[0].releases);
	opener_drop(openers, number_c);
	test_asking_end(openers, &a, &b, "navigate: nothing is left");
}

/* Who may ask a window to close, and which windows may be closed. */
static void
test_internal_closing_rights(void)
{
	struct view_openers *openers;
	struct test_view_ctx a;
	struct test_view_ctx b;
	struct test_view_ctx c;
	struct test_view_ctx z;
	uint64_t number_a;
	uint64_t number_b;
	uint64_t number_c;
	int error;
	int second;

	/* The maker, and the window itself. */
	test_asking_setup(&openers, &a, &b, &number_a, &number_b);
	error = opener_close(openers, &a, number_b, "https://x.example");
	second = opener_closed(openers, &a, number_b);
	test_check(error == 0 && second == 1, "close: the maker closes what it opened", "error=%d closed=%d", error, second);
	test_asking_end(openers, &a, &b, "close: nothing is left after the maker");

	test_asking_setup(&openers, &a, &b, &number_a, &number_b);
	second = opener_closed(openers, &b, 0U);
	error = opener_close(openers, &b, 0U, "https://x.example");
	test_check(error == 0 && opener_closed(openers, &a, number_b) == 1, "close: a window closes itself", "error=%d", error);
	test_check(second == 0 && opener_closed(openers, &b, 0U) == 1, "close: a window hears it is closing", "before=%d", second);
	error = opener_close(openers, &a, number_b, "https://x.example");
	test_check(error == 0, "close: asking again is no error", "error=%d", error);
	test_asking_end(openers, &a, &b, "close: nothing is left after itself");

	/* A window no script made closes only while its history has one entry. */
	test_asking_setup(&openers, &a, &b, &number_a, &number_b);
	opener_place(openers, &a, "https://a.example/a", 2U);
	error = opener_close(openers, &b, number_a, "https://a.example");
	test_check(error == EACCES && opener_closed(openers, &b, number_a) == 0, "close: not a window with history no script made",
	    "error=%d", error);
	opener_place(openers, &a, "https://a.example/a", 1U);
	error = opener_close(openers, &b, number_a, "https://a.example");
	test_check(error == 0, "close: a window with one entry", "error=%d", error);
	test_asking_end(openers, &a, &b, "close: nothing is left after history");

	/* A window that is neither maker nor opener closes by the origin the window shows. */
	test_asking_setup(&openers, &a, &b, &number_a, &number_b);
	memset(&c, 0, sizeof(c));
	(void)opener_reserve(openers, &a, &number_c);
	(void)opener_enter(openers, number_c, test_fake_ring, &c);
	error = opener_close(openers, &c, number_b, "https://x.example");
	second = opener_close(openers, &c, number_b, "https://a.example");
	test_check(error == EACCES && second == 0, "close: a sibling by the origin shown", "other=%d same=%d", error, second);

	/* A window of another group does not see it. */
	memset(&z, 0, sizeof(z));
	(void)opener_enter(openers, 0U, test_fake_ring, &z);
	error = opener_close(openers, &z, number_b, "https://a.example");
	test_check(error == ENOENT && opener_closed(openers, &z, number_b) == 1, "close: another group sees no window", "error=%d", error);
	opener_leave(openers, &z);
	opener_leave(openers, &c);
	test_asking_end(openers, &a, &b, "close: nothing is left after the sibling");

	/* A caller with no row, or a number of none. */
	test_asking_setup(&openers, &a, &b, &number_a, &number_b);
	error = opener_close(openers, &z, number_b, "https://a.example");
	second = opener_close(openers, &a, number_b + 1000U, "https://a.example");
	test_check(error == ENOENT && second == ENOENT && opener_closed(openers, &z, number_b) == 1 &&
	    opener_closed(openers, &a, number_b + 1000U) == 1, "close: no caller and no window", "error=%d,%d", error, second);
	test_asking_end(openers, &a, &b, "close: nothing is left at the end");
}

/* A publish tells whether the document it publishes parted the window from the others. */
static void
test_internal_publish_parted(void)
{
	struct view_openers *openers;
	struct test_view_ctx a;
	struct test_view_ctx b;
	struct opener_arrival arrival;
	uint64_t number_a;
	uint64_t number_b;
	int kept;
	int parted;

	/* A document with no policy stays; one of a same-origin policy does not stay with a window without it. */
	test_asking_setup(&openers, &a, &b, &number_a, &number_b);
	test_arrival_fill(&arrival, OPENER_POLICY_NONE, "https://a.example");
	kept = opener_publish(openers, &b, &arrival);
	test_arrival_fill(&arrival, OPENER_POLICY_SAME_ORIGIN, "https://a.example");
	parted = opener_publish(openers, &b, &arrival);
	test_check(kept == 0 && parted == 1, "publish: whether the window was parted is told", "kept=%d parted=%d", kept, parted);
	test_asking_end(openers, &a, &b, "publish: nothing is left");
}

/* A window asked to close hears of it once, after the posts that came before. */
static void
test_internal_closing_order(void)
{
	struct view_openers *openers;
	struct test_view_ctx a;
	struct test_view_ctx b;
	struct test_token t[4];
	struct opener_parcel parcel;
	struct opener_parcel out;
	uint64_t number_a;
	uint64_t number_b;
	int early;
	int first;
	int second;
	int took;
	int rings;
	int error;
	size_t i;

	/* Three posts before the asking and one after. */
	for (i = 0U; i < 4U; i++)
		test_token_init(&t[i], (int)(1200U + i), 1);
	test_asking_setup(&openers, &a, &b, &number_a, &number_b);
	test_show_page(openers, &b, "https://a.example", "https://a.example/b");
	for (i = 0U; i < 3U; i++) {
		parcel = test_make_parcel(&t[i], 8U);
		(void)opener_post(openers, &a, number_b, &parcel);
	}
	(void)opener_close(openers, &a, number_b, "https://a.example");
	parcel = test_make_parcel(&t[3], 8U);
	(void)opener_post(openers, &a, number_b, &parcel);
	test_check(opener_closed(openers, &a, number_b) == 1, "close order: closed at once for the asker", "closed=0");

	took = 0;
	early = opener_close_asked(openers, &b);
	for (i = 0U; i < 3U; i++) {
		early |= opener_close_asked(openers, &b);
		if (opener_take(openers, &b, &out) == 1) {
			out.release(out.payload);
			took++;
		}
	}
	first = opener_close_asked(openers, &b);
	second = opener_close_asked(openers, &b);
	test_check(early == 0 && took == 3 && first == 1 && second == 0, "close order: once, after the posts before it",
	    "early=%d took=%d first=%d second=%d", early, took, first, second);
	test_asking_end(openers, &a, &b, "close order: nothing is left");

	/* A reserved window keeps the asking until a view joins it, under the same number. */
	test_asking_setup(&openers, &a, &b, &number_a, &number_b);
	opener_leave(openers, &b);
	(void)opener_reserve(openers, &a, &number_b);
	error = opener_close(openers, &a, number_b, "https://a.example");
	first = opener_closed(openers, &a, number_b);
	(void)opener_enter(openers, number_b, test_fake_ring, &b);
	second = opener_closed(openers, &a, number_b);
	took = opener_close_asked(openers, &b);
	test_check(error == 0 && first == 1 && second == 1 && took == 1, "close order: a reserved window hears of it",
	    "error=%d closed=%d,%d asked=%d", error, first, second, took);
	test_asking_end(openers, &a, &b, "close order: nothing is left after a reservation");

	/* A held window is woken, and hears of it without waiting. */
	test_asking_setup(&openers, &a, &b, &number_a, &number_b);
	rings = b.ring_count;
	(void)opener_close(openers, &a, number_b, "https://a.example");
	first = opener_close_asked(openers, &b);
	test_check(b.ring_count == rings + 1 && first == 1, "close order: a held window is woken", "rings=%d asked=%d",
	    b.ring_count - rings, first);
	test_asking_end(openers, &a, &b, "close order: nothing is left at the end");
}
#endif

#endif /* !OPENER_VIEW_TEST */
