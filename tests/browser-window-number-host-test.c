/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the number of a window a page asks for (libbrowser): the
 * number reserved in the instance's window registry goes with the request to
 * the program's open_window callback and on to the view made for it, or is
 * given back on every path that makes no view.  It also checks that a page's
 * request to close its window reaches the program once, and that a view made
 * with a number gives the blank page it begins with its place to the next one.
 *
 *   browser-window-number-host-test WORK_DIR
 *
 * No page asks for a number or to be closed yet, so the test reserves a number
 * and hands the page's window a request of its own, and asks the view to be
 * closed, on the view's script thread, from the wrapped view_opener_settle
 * (which the script thread calls in each round).  Run from
 * the repository's root by tests/browser-window-number-host-test.sh, which
 * links the engine's objects and the test (view/opener.c is included here, so
 * that the test counts the registry's reserved rows).  Prints one line per
 * check and a summary.
 */

#include "view/opener.c"
#include "bind/bind.h"
#include "page/page.h"
#include "storage/instance.h"
#include "view/front.h"
#include "view/frames.h"
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <browser/browser.h>

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* How long one step may take, and how long a step that must not happen is waited for, in milliseconds. */
#define STEP_MS		20000
#define QUIET_MS	300

/* The requests one job may make. */
#define JOB_REQUESTS	2U

/* What a job asks of the script thread. */
enum job_kind {
	JOB_REQUEST,
	JOB_CLOSE
};

/* What the program's open_window callback does with a request. */
enum answer {
	ANSWER_TAKE,
	ANSWER_REFUSE,
	ANSWER_MAKE_VIEW
};

/* One view under test: what its callbacks saw, and the view made for its request. */
struct probe {
	unsigned committed;
	unsigned opens;
	unsigned closes;
	unsigned failed;
	char logged[64];
	uint64_t number;
	enum answer answer;
	struct browser_view *made;
	struct probe *made_probe;
};

/*
 * The work the script thread does for the main thread: which view, what (how
 * many requests of which location, or how many askings to close), and the
 * numbers it reserved.  view is NULL when no job waits.
 */
struct job {
	pthread_mutex_t lock;
	struct browser_view *view;
	enum job_kind kind;
	unsigned count;
	const char *url;
	uint64_t numbers[JOB_REQUESTS];
	int error;
	int done;
};

/* The job shared by the two threads, under its lock. */
static struct job job = { PTHREAD_MUTEX_INITIALIZER, NULL, JOB_REQUEST, 0, NULL, { 0 }, 0, 0 };

/* What went wrong so far, and of how many checks. */
static unsigned checks;
static unsigned failures;

/* The instance every view of the test belongs to. */
static struct browser_instance *instance;

/* The work directory, and the URL of the page the requests name. */
static const char *work;
static char other_url[1200];

void __real_view_opener_settle(struct browser_view *view);
void __wrap_view_opener_settle(struct browser_view *view);

static void check(int condition, const char *what, const char *detail);
static int64_t now_ms(void);
static void sleep_ms(int ms);
static void ticket_drop(void *context, uint64_t number);
static void job_request(struct browser_view *view);
static void job_close(struct browser_view *view);
static struct view_frames *frames_of(struct browser_view *view);
static void wake(void *context);
static void committed(void *context, struct browser_view *view);
static int open_window(void *context, struct browser_view *view, const struct browser_open_request *request);
static void close_window(void *context, struct browser_view *view);
static void console(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void load(void *context, struct browser_view *view, enum browser_load_state state, const char *url, int error, const char *reason);
static void options_fill(struct browser_view_options *options, struct browser_callbacks *callbacks, struct probe *probe);
static struct browser_view *view_make(struct probe *probe, enum answer answer);
static void view_shows(struct browser_view *view, struct probe *probe, const char *location);
static void pump(struct browser_view *view, struct browser_view *other, int ms);
static void ask(struct browser_view *view, unsigned count, const char *url);
static void ask_close(struct browser_view *view, unsigned count);
static void job_leave(struct browser_view *view, enum job_kind kind, unsigned count, const char *url);
static void wait_job(struct browser_view *view);
static void wait_opens(struct browser_view *view, struct probe *probe, unsigned target);
static size_t reserved_rows(void);
static unsigned room(struct browser_view *view);
static int post_to(struct browser_view *view, uint64_t number);
static int write_page(const char *name, const char *text);
static void click(struct browser_view *view, float x, float y);
static void test_unnumbered(void);
static void test_taken(void);
static void test_refused(void);
static void test_dropped(void);
static void test_view_gone(void);
static void test_caller_view(void);
static void test_replaced(void);
static void test_create_refused(void);
static void test_location_refused(void);
static void test_close_asked(void);
static void test_blank_history(void);
static struct browser_view *numbered_view(struct probe *probe, struct browser_view *asking, uint64_t *number);
static void expect_length(struct browser_view *view, struct probe *probe, const char *page, const char *length, const char *what);

int
main(
	int argc,
	char **argv)
{
	struct browser_instance_options options;
	int error;

	/* The work directory. */
	if (argc < 2) {
		fprintf(stderr, "usage: browser-window-number-host-test WORK_DIR\n");
		return 2;
	}
	work = argv[1];

	/* The threads the engine runs on, and one instance for every view. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	error = browser_instance_create(&options, &instance);
	if (error != 0) {
		printf("FAIL: no instance (%d)\n", error);
		return 2;
	}

	/* The pages: one with a button and a link, and the one they and the requests open. */
	error = write_page("main.html",
	    "<!doctype html><title>main</title>"
	    "<button style=\"position:absolute;left:0;top:0;width:200px;height:100px\""
	    " onclick=\"window.open('other.html', '_blank', 'noopener')\">open</button>"
	    "<a href=\"other.html\" target=\"_blank\""
	    " style=\"position:absolute;left:0;top:150px;width:200px;height:60px;display:block\">link</a>");
	if (error == 0)
		error = write_page("other.html", "<!doctype html><title>other</title><p>other</p>");
	if (error == 0)
		error = write_page("length.html", "<!doctype html><title>length</title><script>console.log(history.length)</script>");
	if (error == 0)
		error = write_page("more.html", "<!doctype html><title>more</title><script>console.log(history.length)</script>");
	if (error != 0) {
		printf("FAIL: cannot write the pages (%d)\n", error);
		return 2;
	}
	snprintf(other_url, sizeof(other_url), "file://%s/other.html", work);

	/* Each path a number may take. */
	test_unnumbered();
	test_taken();
	test_refused();
	test_dropped();
	test_view_gone();
	test_caller_view();
	test_replaced();
	test_create_refused();
	test_location_refused();

	/* A page's asking to be closed, and the history of a view made with a number. */
	test_close_asked();
	test_blank_history();

	/* The instance ends once its views are gone. */
	error = browser_instance_destroy(instance);
	check(error == 0, "the instance ends", "a view is left");

	/* The summary. */
	printf("%u of %u checks failed\n", failures, checks);
	if (failures != 0U) {
		printf("browser-window-number-host-test: FAIL\n");
		return 1;
	}
	printf("browser-window-number-host-test: PASS\n");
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

/* The way a request's ticket gives its number back (the engine's front gives it to the instance the same way). */
static void
ticket_drop(
	void *context,
	uint64_t number)
{
	browser_open_drop(context, number);
}

/* Reports the threads of a view's iframes, which wake its script thread. */
static struct view_frames *
frames_of(
	struct browser_view *view)
{
	return view_front_frames(view_front_of(view));
}

/*
 * On the view's script thread, with the job's lock held: reserves a number for
 * each request of the job and hands the page's window the request, as the
 * page's script asking would, and clears up as prelude.c does.
 */
static void
job_request(
	struct browser_view *view)
{
	struct bind_window *window;
	struct bind_open_request request;
	struct view_openers *openers;
	uint64_t number;
	unsigned index;
	int error;

	/* The window of the page shown, and the registry. */
	window = view_page_shown(view)->window;
	openers = view_instance_of(view)->openers;
	for (index = 0; index < job.count; index++) {
		/* A number is reserved in the window's name (EAGAIN while the page is held: the next round asks again). */
		number = 0U;
		error = opener_reserve(openers, frames_of(view), &number);
		if (error == EAGAIN && index == 0U)
			return;
		if (error != 0) {
			job.error = error;
			break;
		}
		job.numbers[index] = number;

		/* The request, which takes the number's ticket when it is kept. */
		memset(&request, 0, sizeof(request));
		error = bind_open_request_fill(window, &request);
		if (error != 0) {
			job.error = error;
			browser_open_drop(instance, number);
			break;
		}
		request.url = (char *)job.url;
		request.name = (char *)"";
		request.noopener = 1;
		request.ticket.number = number;
		request.ticket.drop = ticket_drop;
		request.ticket.context = instance;
		error = bind_window_request_open(window, &request);
		if (error != 0)
			job.error = error;
		bind_open_ticket_drop(&request.ticket);
		free(request.source);
		free(request.base);
		free(request.opener_origin);
	}
	job.done = 1;
}

/* On the view's script thread, with the job's lock held: asks the view to close its window as many times as the job says. */
static void
job_close(
	struct browser_view *view)
{
	unsigned index;

	for (index = 0; index < job.count; index++)
		view_ask_close(view);
	job.done = 1;
}

/* Does the job waiting for this view after the engine's own work of the round. */
void
__wrap_view_opener_settle(
	struct browser_view *view)
{
	struct page *page;
	int done;

	/* The engine's work first. */
	__real_view_opener_settle(view);

	/* The job, once the view shows a page with a window. */
	done = 0;
	pthread_mutex_lock(&job.lock);

	if (job.view == view && !job.done) {
		page = view_page_shown(view);
		if (page != NULL && page->window != NULL) {
			if (job.kind == JOB_CLOSE) {
				job_close(view);
			} else {
				job_request(view);
			}
			done = job.done;
		}
	}

	pthread_mutex_unlock(&job.lock);

	/* The round that takes the request comes now. */
	if (done)
		view_frames_ring(frames_of(view), NULL);
}

/* A view's wake: the test's loops process the views themselves. */
static void
wake(
	void *context)
{
	UNUSED_PARAMETER(context);
}

/* Records that a page became the one shown. */
static void
committed(
	void *context,
	struct browser_view *view)
{
	struct probe *probe;

	UNUSED_PARAMETER(view);
	probe = context;
	probe->committed++;
}

/* The program's close_window: records the asking (the test destroys its views itself). */
static void
close_window(
	void *context,
	struct browser_view *view)
{
	struct probe *probe;

	UNUSED_PARAMETER(view);
	probe = context;
	probe->closes++;
}

/* Keeps what a page wrote to the console last. */
static void
console(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	struct probe *probe;

	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(level);
	probe = context;
	snprintf(probe->logged, sizeof(probe->logged), "%.*s", (int)length, text);
}

/* Records a load that failed. */
static void
load(
	void *context,
	struct browser_view *view,
	enum browser_load_state state,
	const char *url,
	int error,
	const char *reason)
{
	struct probe *probe;

	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(url);
	UNUSED_PARAMETER(error);
	UNUSED_PARAMETER(reason);
	probe = context;
	if (state == BROWSER_LOAD_FAILED)
		probe->failed++;
}

/* The program's open_window: records the number and does with the request what the probe says. */
static int
open_window(
	void *context,
	struct browser_view *view,
	const struct browser_open_request *request)
{
	struct probe *probe;
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	int error;

	UNUSED_PARAMETER(view);

	/* What was asked. */
	probe = context;
	probe->opens++;
	probe->number = request->window_number;

	/* A program that cannot open one, or one that only takes the request. */
	if (probe->answer == ANSWER_REFUSE)
		return ENOSPC;
	if (probe->answer == ANSWER_TAKE)
		return 0;

	/* The view of the new window, made with the number. */
	options_fill(&options, &callbacks, probe->made_probe);
	options.window_number = request->window_number;
	error = browser_view_create(&options, &probe->made);
	check(error == 0, "the program makes the view of the request", strerror(error));
	if (error == 0) {
		error = browser_view_load(probe->made, request->url);
		check(error == 0, "the new view loads the location", strerror(error));
	}
	return 0;
}

/* Fills the options of a view of its own threads whose callbacks tell probe. */
static void
options_fill(
	struct browser_view_options *options,
	struct browser_callbacks *callbacks,
	struct probe *probe)
{
	static const struct browser_fonts fonts = {
		"userland/desktop/fonts/mahora/Mahora-Regular.ttf",
		"userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf",
		"userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf",
		"userland/desktop/fonts/mahora/Mahora-Bold.ttf",
		"userland/desktop/fonts/mahora/Mahora-Mono.ttf"
	};

	/* The callbacks, which tell this probe. */
	memset(callbacks, 0, sizeof(*callbacks));
	callbacks->committed = committed;
	callbacks->open_window = open_window;
	callbacks->close_window = close_window;
	callbacks->console = console;
	callbacks->load = load;
	callbacks->context = probe;

	/* The view. */
	memset(options, 0, sizeof(*options));
	options->version = BROWSER_API_VERSION;
	options->instance = instance;
	options->fonts = &fonts;
	options->callbacks = callbacks;
	options->stack_base = PORTABLE_FRAME_ADDRESS();
	options->width = 480U;
	options->height = 360U;
	options->fetch = BROWSER_FETCH_BACKGROUND;
	options->wake = wake;
	options->threading = BROWSER_THREADING_OWN;
}

/* Makes a view of its own threads (the test ends without one). */
static struct browser_view *
view_make(
	struct probe *probe,
	enum answer answer)
{
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_view *view;
	int error;

	/* The view. */
	memset(probe, 0, sizeof(*probe));
	probe->answer = answer;
	options_fill(&options, &callbacks, probe);
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("FAIL: no view (%d)\n", error);
		exit(2);
	}

	/* The view is made. */
	return view;
}

/* Loads a location in a view and waits until its page is shown. */
static void
view_shows(
	struct browser_view *view,
	struct probe *probe,
	const char *location)
{
	unsigned before;
	int64_t end;
	int error;

	/* The load. */
	before = probe->committed;
	error = browser_view_load(view, location);
	check(error == 0, "a page loads", strerror(error));

	/* Waits for the page to be shown, then a little for the registry's round. */
	end = now_ms() + STEP_MS;
	while (probe->committed == before && now_ms() < end) {
		browser_view_process(view);
		sleep_ms(1);
	}
	check(probe->committed > before, "a page is shown", location);
	pump(view, NULL, 50);
}

/* Processes up to two views for ms milliseconds. */
static void
pump(
	struct browser_view *view,
	struct browser_view *other,
	int ms)
{
	int64_t end;

	end = now_ms() + ms;
	while (now_ms() < end) {
		browser_view_process(view);
		if (other != NULL)
			browser_view_process(other);
		sleep_ms(1);
	}
}

/* Leaves a job that makes requests for the view's script thread and wakes it. */
static void
ask(
	struct browser_view *view,
	unsigned count,
	const char *url)
{
	job_leave(view, JOB_REQUEST, count, url);
}

/* Leaves a job that asks the view to close its window for its script thread and wakes it. */
static void
ask_close(
	struct browser_view *view,
	unsigned count)
{
	job_leave(view, JOB_CLOSE, count, NULL);
}

/* Leaves a job for the view's script thread and wakes it. */
static void
job_leave(
	struct browser_view *view,
	enum job_kind kind,
	unsigned count,
	const char *url)
{
	pthread_mutex_lock(&job.lock);

	job.view = view;
	job.kind = kind;
	job.count = count;
	job.url = url;
	job.numbers[0] = 0U;
	job.numbers[1] = 0U;
	job.error = 0;
	job.done = 0;

	pthread_mutex_unlock(&job.lock);
	view_frames_ring(frames_of(view), NULL);
}

/* Waits until the script thread did the job, without processing the view. */
static void
wait_job(
	struct browser_view *view)
{
	int64_t end;
	int done;
	int error;

	end = now_ms() + STEP_MS;
	done = 0;
	error = 0;
	while (!done && now_ms() < end) {
		view_frames_ring(frames_of(view), NULL);
		sleep_ms(2);
		pthread_mutex_lock(&job.lock);

		done = job.done;
		error = job.error;

		pthread_mutex_unlock(&job.lock);
	}
	check(done, "the request is made", "the script thread did not take the job");
	check(error == 0, "the request is made without an error", strerror(error));
}

/* Processes the view until its open_window was called target times. */
static void
wait_opens(
	struct browser_view *view,
	struct probe *probe,
	unsigned target)
{
	int64_t end;

	end = now_ms() + STEP_MS;
	while (probe->opens < target && now_ms() < end) {
		browser_view_process(view);
		sleep_ms(1);
	}
	check(probe->opens >= target, "the program is asked", "open_window was not called");
}

/* Counts the registry's rows that are reserved and claimed by no view. */
static size_t
reserved_rows(void)
{
	struct view_openers *openers;
	struct opener_window *window;
	size_t index;
	size_t count;

	openers = instance->openers;
	count = 0U;
	wb_mutex_lock(&openers->lock);

	for (index = 0U; index < openers->windows.count; index++) {
		window = wb_vector_at(&openers->windows, index);
		if (window->state == OPENER_RESERVED)
			count++;
	}

	wb_mutex_unlock(&openers->lock);
	return count;
}

/* Reports how many numbers the view's window can reserve now (the registry allows 8 waiting), and gives them back. */
static unsigned
room(
	struct browser_view *view)
{
	uint64_t numbers[OPENER_WAITING_PER_CREATOR + 1U];
	unsigned count;
	unsigned index;
	int error;

	/* Reserves until the registry refuses. */
	count = 0U;
	while (count <= OPENER_WAITING_PER_CREATOR) {
		error = opener_reserve(instance->openers, frames_of(view), &numbers[count]);
		if (error != 0)
			break;
		count++;
	}

	/* Gives them back. */
	for (index = 0U; index < count; index++)
		opener_drop(instance->openers, numbers[index]);
	return count;
}

/* Posts an empty message to a window in the view's name: 0, or why not. */
static int
post_to(
	struct browser_view *view,
	uint64_t number)
{
	struct opener_parcel parcel;
	int error;

	memset(&parcel, 0, sizeof(parcel));
	error = opener_post(instance->openers, frames_of(view), number, &parcel);
	return error;
}

/* Writes a page into the work directory. */
static int
write_page(
	const char *name,
	const char *text)
{
	char path[1024];
	FILE *file;
	int failed;

	/* The file. */
	snprintf(path, sizeof(path), "%s/%s", work, name);
	file = fopen(path, "w");
	if (file == NULL)
		return errno;

	/* Its text. */
	failed = fputs(text, file);
	if (fclose(file) != 0 || failed == EOF)
		return EIO;
	return 0;
}

/* A press and a release of the primary button at one point of a view. */
static void
click(
	struct browser_view *view,
	float x,
	float y)
{
	(void)browser_view_pointer_move(view, x, y, 0U);
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 1, 0U);
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 0, 0U);
}

/* A page's own window.open and a _blank link ask with no number (nothing is reserved for them yet). */
static void
test_unnumbered(void)
{
	struct probe probe;
	struct browser_view *view;
	char location[1200];

	view = view_make(&probe, ANSWER_TAKE);
	snprintf(location, sizeof(location), "%s/main.html", work);
	view_shows(view, &probe, location);
	probe.number = 1234U;
	click(view, 50.0f, 50.0f);
	wait_opens(view, &probe, 1U);
	check(probe.number == 0U, "window.open asks with no number", "a number was given");
	probe.number = 1234U;
	click(view, 50.0f, 180.0f);
	wait_opens(view, &probe, 2U);
	check(probe.number == 0U, "a _blank link asks with no number", "a number was given");
	check(reserved_rows() == 0U, "nothing is reserved", "a reserved row is left");
	browser_view_destroy(view);
}

/* A number goes to the view the program makes with it, which takes the row; given back afterwards it does nothing. */
static void
test_taken(void)
{
	struct probe probe;
	struct probe made_probe;
	struct browser_view *view;
	unsigned before;
	int64_t end;
	int error;

	/* The asking view. */
	view = view_make(&probe, ANSWER_MAKE_VIEW);
	memset(&made_probe, 0, sizeof(made_probe));
	probe.made_probe = &made_probe;
	view_shows(view, &probe, other_url);

	/* A numbered request: the program makes a view with the number. */
	ask(view, 1U, other_url);
	wait_opens(view, &probe, 1U);
	check(probe.number != 0U && probe.number == job.numbers[0], "the program has the number", "another number, or none");
	if (probe.made == NULL) {
		check(0, "a view was made", "none");
		browser_view_destroy(view);
		return;
	}

	/* The new view shows a page, so that its row is live. */
	before = made_probe.committed;
	end = now_ms() + STEP_MS;
	while (made_probe.committed == before && now_ms() < end) {
		browser_view_process(probe.made);
		browser_view_process(view);
		sleep_ms(1);
	}
	pump(view, probe.made, 100);
	error = post_to(view, probe.number);
	check(error == 0, "the number reaches the new view", strerror(error));
	check(reserved_rows() == 0U, "the row is no longer reserved", "a reserved row is left");
	check(room(view) == OPENER_WAITING_PER_CREATOR, "every reservation is free again", "one is held");

	/* A number a view took is not dropped. */
	browser_open_drop(instance, probe.number);
	browser_open_drop(instance, probe.number);
	browser_open_drop(instance, 0U);
	browser_open_drop(instance, probe.number + 1000U);
	error = post_to(view, probe.number);
	check(error == 0, "giving back a taken number does nothing", strerror(error));

	/* The new view goes, and its row with it. */
	browser_view_destroy(probe.made);
	error = post_to(view, probe.number);
	check(error == ENOENT, "the number names a closed window", strerror(error));
	browser_view_destroy(view);
}

/* A program that refuses a request leaves its number with the engine, which gives it back. */
static void
test_refused(void)
{
	struct probe probe;
	struct browser_view *view;

	view = view_make(&probe, ANSWER_REFUSE);
	view_shows(view, &probe, other_url);
	ask(view, 1U, other_url);
	wait_opens(view, &probe, 1U);
	check(probe.number != 0U && probe.number == job.numbers[0], "a refusing program sees the number", "another number, or none");
	pump(view, NULL, 50);
	check(reserved_rows() == 0U, "a refused request's number is given back", "a reserved row is left");
	check(room(view) == OPENER_WAITING_PER_CREATOR, "after a refusal every reservation is free", "one is held");
	browser_view_destroy(view);
}

/* A program that takes a request and makes no view gives the number back itself. */
static void
test_dropped(void)
{
	struct probe probe;
	struct browser_view *view;

	view = view_make(&probe, ANSWER_TAKE);
	view_shows(view, &probe, other_url);
	ask(view, 1U, other_url);
	wait_opens(view, &probe, 1U);
	pump(view, NULL, 50);
	check(probe.number != 0U, "a taking program sees the number", "none");
	check(reserved_rows() == 1U, "the taken number stays reserved", "it was given back");
	browser_open_drop(instance, probe.number);
	check(reserved_rows() == 0U, "the program gives the number back", "a reserved row is left");
	check(room(view) == OPENER_WAITING_PER_CREATOR, "after giving back every reservation is free", "one is held");
	browser_view_destroy(view);
}

/* A view destroyed before the program was asked gives back the number of the request it carried. */
static void
test_view_gone(void)
{
	struct probe probe;
	struct probe other_probe;
	struct browser_view *view;
	struct browser_view *other;

	/* The view that stays, and the one that asks and goes. */
	other = view_make(&other_probe, ANSWER_TAKE);
	view_shows(other, &other_probe, other_url);
	view = view_make(&probe, ANSWER_TAKE);
	view_shows(view, &probe, other_url);

	/* The script thread takes the request, which waits for browser_view_process that never comes. */
	ask(view, 1U, other_url);
	wait_job(view);
	sleep_ms(QUIET_MS);
	check(reserved_rows() == 1U, "the number waits with the request", "none is reserved");
	browser_view_destroy(view);
	check(probe.opens == 0U, "the program was never asked", "open_window was called");
	check(reserved_rows() == 0U, "a destroyed view's number is given back", "a reserved row is left");
	check(room(other) == OPENER_WAITING_PER_CREATOR, "another view reserves every number", "one is held");
	browser_view_destroy(other);
}

/* A view of the caller's thread has no row: it gives the number back when it is made. */
static void
test_caller_view(void)
{
	static const int fetches[] = { BROWSER_FETCH_BACKGROUND, BROWSER_FETCH_AT_ONCE };
	struct probe probe;
	struct probe made_probe;
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_view *view;
	struct browser_view *made;
	uint64_t number;
	size_t index;
	int error;

	view = view_make(&probe, ANSWER_TAKE);
	view_shows(view, &probe, other_url);
	for (index = 0; index < sizeof(fetches) / sizeof(fetches[0]); index++) {
		number = 0U;
		error = opener_reserve(instance->openers, frames_of(view), &number);
		check(error == 0, "a number is reserved", strerror(error));
		options_fill(&options, &callbacks, &made_probe);
		options.threading = BROWSER_THREADING_CALLER;
		options.stack_base = PORTABLE_FRAME_ADDRESS();
		options.fetch = (enum browser_fetch)fetches[index];
		options.window_number = number;
		made = NULL;
		error = browser_view_create(&options, &made);
		check(error == 0, "a view of the caller's thread is made with a number", strerror(error));
		check(reserved_rows() == 0U, "its number is given back", "a reserved row is left");
		browser_view_destroy(made);
	}
	browser_view_destroy(view);
}

/* A second request replaces one the view has not taken, whose number is given back. */
static void
test_replaced(void)
{
	struct probe probe;
	struct browser_view *view;

	view = view_make(&probe, ANSWER_TAKE);
	view_shows(view, &probe, other_url);
	ask(view, 2U, other_url);
	wait_opens(view, &probe, 1U);
	pump(view, NULL, QUIET_MS);
	check(probe.opens == 1U, "only the later request is asked", "more than one");
	check(probe.number != 0U && probe.number == job.numbers[1], "the later request has its number", "another number, or none");
	check(reserved_rows() == 1U, "the replaced request's number is given back", "not one row is reserved");
	browser_open_drop(instance, probe.number);
	check(reserved_rows() == 0U, "no number is left", "a reserved row is left");
	browser_view_destroy(view);
}

/* A view that cannot be made leaves the number with the program. */
static void
test_create_refused(void)
{
	static const int threadings[] = { BROWSER_THREADING_CALLER, BROWSER_THREADING_OWN };
	struct probe probe;
	struct probe made_probe;
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_view *view;
	struct browser_view *made;
	uint64_t number;
	size_t index;
	int error;

	view = view_make(&probe, ANSWER_TAKE);
	view_shows(view, &probe, other_url);
	for (index = 0; index < sizeof(threadings) / sizeof(threadings[0]); index++) {
		number = 0U;
		error = opener_reserve(instance->openers, frames_of(view), &number);
		check(error == 0, "a number is reserved", strerror(error));
		options_fill(&options, &callbacks, &made_probe);
		options.threading = threadings[index];
		options.stack_base = PORTABLE_FRAME_ADDRESS();
		options.width = 0U;
		options.window_number = number;
		made = NULL;
		error = browser_view_create(&options, &made);
		check(error != 0 && made == NULL, "a view of no width is refused", "it was made");
		check(reserved_rows() == 1U, "a refused view's number stays reserved", "it was given back");
		check(room(view) == OPENER_WAITING_PER_CREATOR - 1U, "one reservation is held", "another count");
		browser_open_drop(instance, number);
		check(reserved_rows() == 0U, "the program gives it back", "a reserved row is left");
		check(room(view) == OPENER_WAITING_PER_CREATOR, "every reservation is free", "one is held");
	}
	browser_view_destroy(view);
}

/* A location the view refuses to open is not asked for, and its number is given back. */
static void
test_location_refused(void)
{
	struct probe probe;
	struct browser_view *view;

	view = view_make(&probe, ANSWER_TAKE);
	view_shows(view, &probe, other_url);
	ask(view, 1U, "data:text/html,x");
	wait_job(view);
	pump(view, NULL, QUIET_MS);
	check(probe.opens == 0U, "a data: location is not asked for", "open_window was called");
	check(reserved_rows() == 0U, "its number is given back", "a reserved row is left");
	check(room(view) == OPENER_WAITING_PER_CREATOR, "every reservation is free", "one is held");
	browser_view_destroy(view);
}

/* A page's askings to close its window reach the program once until it was told, then again; without the callback none does. */
static void
test_close_asked(void)
{
	struct probe probe;
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_view *view;
	int error;

	/* Two askings before the program processes are one; the next one is told again. */
	view = view_make(&probe, ANSWER_TAKE);
	view_shows(view, &probe, other_url);
	ask_close(view, 2U);
	wait_job(view);
	pump(view, NULL, QUIET_MS);
	check(probe.closes == 1U, "two askings to close are told once", "not once");
	ask_close(view, 1U);
	wait_job(view);
	pump(view, NULL, QUIET_MS);
	check(probe.closes == 2U, "a later asking to close is told", "not told");
	browser_view_destroy(view);

	/* A program without the callback is told nothing, and nothing goes wrong. */
	memset(&probe, 0, sizeof(probe));
	options_fill(&options, &callbacks, &probe);
	callbacks.close_window = NULL;
	view = NULL;
	error = browser_view_create(&options, &view);
	check(error == 0, "a view without close_window is made", strerror(error));
	if (error != 0)
		return;
	view_shows(view, &probe, other_url);
	ask_close(view, 1U);
	wait_job(view);
	pump(view, NULL, QUIET_MS);
	check(probe.closes == 0U, "a program without the callback is not asked", "it was");
	browser_view_destroy(view);
}

/* Makes a view with a number reserved in asking's name (the test ends without one). */
static struct browser_view *
numbered_view(
	struct probe *probe,
	struct browser_view *asking,
	uint64_t *number)
{
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_view *view;
	int error;

	/* The number. */
	*number = 0U;
	error = opener_reserve(instance->openers, frames_of(asking), number);
	check(error == 0, "a number is reserved", strerror(error));

	/* The view made with it. */
	memset(probe, 0, sizeof(*probe));
	options_fill(&options, &callbacks, probe);
	options.window_number = *number;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("FAIL: no view (%d)\n", error);
		exit(2);
	}

	/* The view is made. */
	return view;
}

/* Loads a page of the work directory and checks the history.length its script wrote. */
static void
expect_length(
	struct browser_view *view,
	struct probe *probe,
	const char *page,
	const char *length,
	const char *what)
{
	char location[1200];

	probe->logged[0] = '\0';
	snprintf(location, sizeof(location), "%s/%s", work, page);
	view_shows(view, probe, location);
	check(strcmp(probe->logged, length) == 0, what, probe->logged);
}

/*
 * The blank page a view made with a number begins with gives its place to the
 * next document, after a reload and a failed load too; a view without a number,
 * and one whose first page is not blank, add to their history as before.
 */
static void
test_blank_history(void)
{
	struct probe probe;
	struct probe asking_probe;
	struct browser_view *asking;
	struct browser_view *view;
	char location[1200];
	uint64_t number;
	unsigned before;
	int64_t end;
	int error;

	/* The view whose window asks for the numbers. */
	asking = view_make(&asking_probe, ANSWER_TAKE);
	view_shows(asking, &asking_probe, other_url);

	/* The next document takes the blank page's place, and the one after it adds to the history. */
	view = numbered_view(&probe, asking, &number);
	view_shows(view, &probe, "about:blank");
	expect_length(view, &probe, "length.html", "1", "the document after the blank page takes its place");
	check(!browser_view_can_go(view, -1), "no step back to the blank page", "there is one");
	expect_length(view, &probe, "more.html", "2", "the document after that one adds to the history");
	check(browser_view_can_go(view, -1), "a step back", "there is none");
	browser_view_destroy(view);

	/* A blank page with a query and a fragment, a reload and a load that fails leave the blank page there to be taken. */
	view = numbered_view(&probe, asking, &number);
	view_shows(view, &probe, "about:blank?x#y");
	before = probe.committed;
	error = browser_view_go(view, 0);
	check(error == 0, "the blank page is read again", strerror(error));
	end = now_ms() + STEP_MS;
	while (probe.committed == before && now_ms() < end) {
		browser_view_process(view);
		sleep_ms(1);
	}
	check(probe.committed > before, "the blank page is shown again", "no commit");
	before = probe.failed;
	snprintf(location, sizeof(location), "%s/missing.html", work);
	(void)browser_view_load(view, location);
	end = now_ms() + STEP_MS;
	while (probe.failed == before && now_ms() < end) {
		browser_view_process(view);
		sleep_ms(1);
	}
	check(probe.failed > before, "a missing file fails", "no failure was told");
	pump(view, NULL, 50);
	expect_length(view, &probe, "length.html", "1", "after a reload and a failure the next document takes the place");
	check(!browser_view_can_go(view, -1), "no step back after them", "there is one");
	browser_view_destroy(view);

	/* A view without a number adds to its history. */
	view = view_make(&probe, ANSWER_TAKE);
	view_shows(view, &probe, "about:blank");
	expect_length(view, &probe, "length.html", "2", "a view without a number adds to the blank page");
	browser_view_destroy(view);

	/* A view with a number whose first page is not blank adds to its history. */
	view = numbered_view(&probe, asking, &number);
	view_shows(view, &probe, other_url);
	expect_length(view, &probe, "length.html", "2", "a numbered view that begins with a page adds to it");
	browser_view_destroy(view);
	browser_view_destroy(asking);
}
