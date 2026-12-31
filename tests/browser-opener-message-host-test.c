/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the object by which a top-level window sees the one of
 * another view of its instance (libbrowser): the messages two views' pages
 * send each other through it, their sources and origins, the message ports they
 * carry, what cannot be sent,
 * what a window gone answers, its location (read and moved), closing, its
 * opener and the rest of its names; and a page's own window.opener and
 * window.close().
 *
 *   browser-opener-message-host-test
 *
 * No page is given such an object by its own script yet, so the test reserves
 * a number for the second view as a page asking for a window would, and puts
 * the object in a page's global, on the view's script thread, from the wrapped
 * view_opener_settle (which the script thread calls in each round).  The
 * cases are scripts run there the same way, which tell what they found on the
 * console.  The pages come from the test's own server on the loopback, on two
 * ports, so that there are two origins.  Run from the repository's root by
 * tests/browser-opener-message-host-test.sh.  Prints one line per check that
 * failed and a summary.
 */

#include "bind/internal.h"
#include "js/js.h"
#include "page/page.h"
#include "storage/instance.h"
#include "view/front.h"
#include "view/frames.h"
#include "view/opener.h"
#include "view/remote.h"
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

/* How long one step may take, in milliseconds. */
#define STEP_MS		20000

/* The jobs the script threads may have waiting at once, the console lines kept of one view and the bytes of one. */
#define JOBS		4U
#define LINES		64U
#define LINE		512U

/* How long the server holds the answer for the style sheet it delays, in milliseconds. */
#define HELD_MS		400

/* How long the script of a view that is busy runs, in milliseconds. */
#define BUSY_MS		3000

/* The requests the server counts, by path. */
#define PATHS		64U

/* What a job asks of a view's script thread. */
enum job_kind {
	JOB_PROXY,
	JOB_SCRIPT,
	JOB_GC
};

/*
 * One piece of work the main thread leaves for a view's script thread: the
 * object of the window a number names put in the page's global as name, a
 * script run in the page, or a collection of its heap.  view is NULL when the
 * slot is free; started says its thread has taken it up and done that it is
 * over.
 */
struct job {
	struct browser_view *view;
	enum job_kind kind;
	uint64_t number;
	const char *text;
	int started;
	int done;
	int error;
};

/* The jobs shared by the two kinds of thread, under their lock. */
static pthread_mutex_t job_lock = PTHREAD_MUTEX_INITIALIZER;
static struct job jobs[JOBS];

/* One view under test: what its callbacks saw. */
struct probe {
	struct browser_view *view;
	unsigned committed;
	unsigned failed;
	unsigned closes;
	unsigned dropped;
	unsigned refused;
	unsigned cut;
	unsigned told;
	unsigned told_at_close;
	uint64_t number;
	char lines[LINES][LINE];
	unsigned count;
};

/* What went wrong so far, and of how many checks. */
static unsigned checks;
static unsigned failures;

/* The instance every view of the test belongs to. */
static struct browser_instance *instance;

/* The two ports of the server (one per origin), its listeners, and the requests it counted, under their lock. */
static unsigned short ports[2];
static int listeners[2];
static pthread_mutex_t server_lock = PTHREAD_MUTEX_INITIALIZER;
static char path_names[PATHS][64];
static unsigned path_counts[PATHS];

/* The next mark of an evaluation's answer. */
static unsigned marks;

/* The name the next view's window is made with (NULL: none). */
static const char *next_name;

void __real_view_opener_settle(struct browser_view *view);
void __wrap_view_opener_settle(struct browser_view *view);

static void check(int condition, const char *what, const char *detail);
static int64_t now_ms(void);
static void sleep_ms(int ms);
static void job_run(struct browser_view *view, struct job *job);
static void job_script(struct bind_window *window, const char *text, struct job *job);
static void job_proxy(struct bind_window *window, const char *name, uint64_t number, struct job *job);
static struct view_frames *frames_of(struct browser_view *view);
static struct job *job_post(struct browser_view *view, enum job_kind kind, uint64_t number, const char *text);
static void job_wait(struct job *job);
static void job_wait_started(struct job *job);
static void run(struct probe *probe, const char *script);
static void collect(struct probe *probe);
static void give(struct probe *probe, const char *name, uint64_t number);
static void eval(struct probe *probe, const char *expression, char *answer, size_t size);
static void expect(struct probe *probe, const char *expression, const char *expected, const char *what);
static void await(struct probe *probe, const char *expression, const char *what);
static void pump_all(int ms);
static void wake(void *context);
static void committed(void *context, struct browser_view *view);
static void close_window(void *context, struct browser_view *view);
static void console(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void load(void *context, struct browser_view *view, enum browser_load_state state, const char *url, int error, const char *reason);
static struct probe *view_make(uint64_t number);
static void view_gone(struct probe *probe);
static void view_shows(struct probe *probe, unsigned origin, const char *path);
static struct probe *view_opened_by(struct probe *opener, unsigned origin, const char *path);
static int server_start(void);
static void *server_accept(void *argument);
static void *server_answer(void *argument);
static void server_count(const char *path);
static unsigned server_seen(const char *path);
static void url_of(char *url, size_t size, unsigned origin, const char *path);
static void view_arrives(struct probe *probe, unsigned origin, const char *path);
static void wait_closes(struct probe *probe);
static void test_round_trip(void);
static void test_targets(void);
static void test_moved_origin(void);
static void test_sender_gone(void);
static void test_transfers(void);
static size_t bridges(struct probe *probe);
static void await_bridges(struct probe *probe, size_t count, const char *what);
static struct probe *port_pair(struct probe **opened);
static void port_end(struct probe *a, struct probe *b);
static void test_port_round_trip(void);
static void test_port_two(void);
static void test_port_nested(void);
static void test_port_returned(void);
static void test_port_passed_on(void);
static void test_port_queued(void);
static void test_port_closed(void);
static void test_port_receiver_moved(void);
static void test_port_receiver_moved_first(void);
static void test_port_receiver_loading(void);
static void test_port_receiver_parted(void);
static void test_port_limit(void);
static void test_port_queue_full(void);
static void test_port_many(void);
static void test_port_canvas(void);
static void test_port_wrong_origin(void);
static void test_port_receiver_full(void);
static void test_port_bounced(void);
static void test_port_unload_sends(void);
static void test_port_listener_closes(void);
static void test_port_closed_alone(void);
static void test_port_kept_moved(void);
static void test_port_kept_parted(void);
static void test_port_hide_sends(void);
static void test_kept_without_bridge(void);
static void test_frame_sender(void);
static void test_receiver_gone(void);
static void test_queue_full(void);
static void test_other_names(void);
static void test_location_read(void);
static void test_location_other_origin(void);
static void test_location_alternating(void);
static void test_navigation(void);
static void test_navigation_refused(void);
static void test_fragment_and_reload(void);
static void test_close(void);
static void test_close_refused(void);
static void test_close_after_push(void);
static void test_frame_of_window(void);
static void test_own_opener(void);
static void test_own_opener_set(void);
static void test_own_close(void);
static void test_own_close_refused(void);
static void test_parted_name(void);
static void test_opener_off(void);

/* The views the test made, so that every one of them is processed while it waits. */
static struct probe *probes[16];
static unsigned probe_count;

int
main(
	void)
{
	struct browser_instance_options options;
	const char *setting;
	int off;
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

	/* With the switch off, only that the pages reach no other window; else the cases. */
	setting = getenv("BROWSER_POPUP_OPENER");
	off = 0;
	if (setting != NULL && strcmp(setting, "0") == 0)
		off = 1;
	if (off) {
		test_opener_off();
		goto done;
	}
	test_round_trip();
	test_targets();
	test_moved_origin();
	test_sender_gone();
	test_transfers();
	test_port_round_trip();
	test_port_two();
	test_port_nested();
	test_port_returned();
	test_port_passed_on();
	test_port_queued();
	test_port_closed();
	test_port_receiver_moved();
	test_port_receiver_moved_first();
	test_port_receiver_loading();
	test_port_receiver_parted();
	test_port_limit();
	test_port_queue_full();
	test_port_many();
	test_port_canvas();
	test_port_wrong_origin();
	test_port_receiver_full();
	test_port_bounced();
	test_port_unload_sends();
	test_port_listener_closes();
	test_port_closed_alone();
	test_port_kept_moved();
	test_port_kept_parted();
	test_port_hide_sends();
	test_kept_without_bridge();
	test_frame_sender();
	test_receiver_gone();
	test_queue_full();
	test_other_names();
	test_location_read();
	test_location_other_origin();
	test_location_alternating();
	test_navigation();
	test_navigation_refused();
	test_fragment_and_reload();
	test_close();
	test_close_refused();
	test_close_after_push();
	test_frame_of_window();
	test_own_opener();
	test_own_opener_set();
	test_own_close();
	test_own_close_refused();
	test_parted_name();

	/* The instance ends once its views are gone. */
done:
	while (probe_count != 0U)
		view_gone(probes[0]);
	error = browser_instance_destroy(instance);
	check(error == 0, "the instance ends", "a view is left");

	/* The summary. */
	printf("%u of %u checks failed\n", failures, checks);
	if (failures != 0U) {
		printf("browser-opener-message-host-test: FAIL\n");
		return 1;
	}
	printf("browser-opener-message-host-test: PASS\n");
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

/* Reports the threads of a view's iframes, which wake its script thread. */
static struct view_frames *
frames_of(
	struct browser_view *view)
{
	return view_front_frames(view_front_of(view));
}

/* Does the jobs waiting for this view after the engine's own work of the round. */
void
__wrap_view_opener_settle(
	struct browser_view *view)
{
	struct page *page;
	struct job *job;
	unsigned index;
	int taken;

	/* The engine's work first. */
	__real_view_opener_settle(view);

	/* Each job of this view's, once it shows a page with a window. */
	page = view_page_shown(view);
	if (page == NULL || page->window == NULL)
		return;
	for (index = 0; index < JOBS; index++) {
		job = &jobs[index];
		taken = 0;
		pthread_mutex_lock(&job_lock);

		if (job->view == view && !job->started) {
			job->started = 1;
			taken = 1;
		}

		pthread_mutex_unlock(&job_lock);
		if (!taken)
			continue;

		/* Run outside the lock, so that the main thread can leave jobs for other views meanwhile. */
		job_run(view, job);
		pthread_mutex_lock(&job_lock);

		job->done = 1;

		pthread_mutex_unlock(&job_lock);
		view_frames_ring(frames_of(view), NULL);
	}
}

/* Runs one job on its view's script thread. */
static void
job_run(
	struct browser_view *view,
	struct job *job)
{
	struct page *page;

	page = view_page_shown(view);
	switch (job->kind) {
	case JOB_PROXY:
		job_proxy(page->window, job->text, job->number, job);
		break;
	case JOB_SCRIPT:
		job_script(page->window, job->text, job);
		break;
	case JOB_GC:
		vm_heap_collect(page->heap);
		break;
	}
}

/* Runs a script in a window as a task of its agent. */
static void
job_script(
	struct bind_window *window,
	const char *text,
	struct job *job)
{
	struct js_syntax_error error;
	struct vm_agent *agent;
	uint16_t *units;
	size_t length;
	size_t index;
	vm_value result;
	int status;

	/* The script's code units (it is ASCII). */
	length = strlen(text);
	units = malloc((length + 1U) * sizeof(*units));
	if (units == NULL) {
		job->error = ENOMEM;
		return;
	}
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)text[index];

	/* Run. */
	agent = vm_heap_agent(window->realm->heap);
	vm_agent_task_begin(agent);
	memset(&error, 0, sizeof(error));
	status = js_run_script(window->realm, units, length, 0, &result, &error);
	if (status != 0) {
		window->realm->exception = VM_VALUE_UNDEFINED;
		job->error = status;
	}
	vm_agent_task_end(agent);
	free(units);
}

/* Puts the object of the window a number names in a window's global as name. */
static void
job_proxy(
	struct bind_window *window,
	const char *name,
	uint64_t number,
	struct job *job)
{
	struct vm_agent *agent;
	struct vm_heap *heap;
	vm_value value;
	size_t mark;
	int status;

	/* The value is kept in a slot while the property is made, which may collect. */
	heap = window->realm->heap;
	agent = vm_heap_agent(heap);
	vm_agent_task_begin(agent);
	mark = vm_pin_enter(heap);
	value = VM_VALUE_UNDEFINED;
	vm_pin_local(heap, &value);
	status = bind_opener_proxy(window, number, &value);
	if (status == 0 && !vm_value_is_object(value))
		status = EINVAL;
	if (status == 0)
		status = js_builtin_value(window->realm, vm_object_of(vm_value_cell(window->realm->global)), name, value, JS_BUILTIN_METHOD);
	vm_pin_leave(heap, mark);
	vm_agent_task_end(agent);
	job->error = status;
}

/* Leaves a job for a view's script thread and wakes it. */
static struct job *
job_post(
	struct browser_view *view,
	enum job_kind kind,
	uint64_t number,
	const char *text)
{
	struct job *job;
	unsigned index;

	/* A free slot. */
	job = NULL;
	pthread_mutex_lock(&job_lock);

	for (index = 0; index < JOBS; index++) {
		if (jobs[index].view == NULL) {
			job = &jobs[index];
			memset(job, 0, sizeof(*job));
			job->view = view;
			job->kind = kind;
			job->number = number;
			job->text = text;
			break;
		}
	}

	pthread_mutex_unlock(&job_lock);
	if (job == NULL) {
		printf("FAIL: no free job\n");
		exit(2);
	}
	view_frames_ring(frames_of(view), NULL);
	return job;
}

/* Waits until a job's thread took it up. */
static void
job_wait_started(
	struct job *job)
{
	int64_t end;
	int started;

	end = now_ms() + STEP_MS;
	started = 0;
	while (!started && now_ms() < end) {
		view_frames_ring(frames_of(job->view), NULL);
		sleep_ms(1);
		pthread_mutex_lock(&job_lock);

		started = job->started;

		pthread_mutex_unlock(&job_lock);
	}
	check(started, "a job is taken up", "the script thread did not take it");
}

/* Waits until a job is over, processing the views, and frees its slot. */
static void
job_wait(
	struct job *job)
{
	int64_t end;
	int done;
	int error;

	end = now_ms() + STEP_MS;
	done = 0;
	error = 0;
	while (!done && now_ms() < end) {
		view_frames_ring(frames_of(job->view), NULL);
		pump_all(2);
		pthread_mutex_lock(&job_lock);

		done = job->done;
		error = job->error;

		pthread_mutex_unlock(&job_lock);
	}
	check(done, "a job is done", "the script thread did not finish it");
	if (error != 0 && job->text != NULL)
		printf("the job that failed: %s\n", job->text);
	check(error == 0, "a job runs without an error", strerror(error));
	pthread_mutex_lock(&job_lock);

	job->view = NULL;

	pthread_mutex_unlock(&job_lock);
}

/* Runs a script in a view's page and waits for it. */
static void
run(
	struct probe *probe,
	const char *script)
{
	struct job *job;

	job = job_post(probe->view, JOB_SCRIPT, 0U, script);
	job_wait(job);
}

/* Collects a view's heap and waits for it. */
static void
collect(
	struct probe *probe)
{
	struct job *job;

	job = job_post(probe->view, JOB_GC, 0U, NULL);
	job_wait(job);
}

/* Puts the object of the window a number names in a view's page as name. */
static void
give(
	struct probe *probe,
	const char *name,
	uint64_t number)
{
	struct job *job;

	job = job_post(probe->view, JOB_PROXY, number, name);
	job_wait(job);
}

/* Reports what an expression gives in a view's page, as a string (its exception's name, thrown). */
static void
eval(
	struct probe *probe,
	const char *expression,
	char *answer,
	size_t size)
{
	static char script[4096];
	char mark[32];
	int64_t end;
	unsigned index;
	unsigned mine;

	/* The script tells its answer on the console after a mark of its own. */
	marks++;
	mine = marks;
	snprintf(mark, sizeof(mark), "@%u=", mine);
	snprintf(script, sizeof(script),
	    "(function () { var a; try { a = String(%s); } catch (e) { a = 'throws ' + e.name; } console.log('%s' + a); })();",
	    expression, mark);
	answer[0] = '\0';
	run(probe, script);

	/* The line comes with the view's next rounds. */
	end = now_ms() + STEP_MS;
	while (now_ms() < end) {
		for (index = 0; index < probe->count; index++) {
			if (strncmp(probe->lines[index], mark, strlen(mark)) == 0) {
				snprintf(answer, size, "%s", probe->lines[index] + strlen(mark));
				return;
			}
		}
		pump_all(2);
	}
	check(0, "an evaluation answers", expression);
}

/* Checks what an expression gives in a view's page. */
static void
expect(
	struct probe *probe,
	const char *expression,
	const char *expected,
	const char *what)
{
	static char answer[LINE];
	static char detail[LINE * 3U];

	eval(probe, expression, answer, sizeof(answer));
	snprintf(detail, sizeof(detail), "%s gave \"%s\", not \"%s\"", expression, answer, expected);
	check(strcmp(answer, expected) == 0, what, detail);
}

/* Waits until an expression gives true in a view's page. */
static void
await(
	struct probe *probe,
	const char *expression,
	const char *what)
{
	static char answer[LINE];
	int64_t end;
	int held;

	end = now_ms() + STEP_MS;
	held = 0;
	while (!held && now_ms() < end) {
		eval(probe, expression, answer, sizeof(answer));
		held = strcmp(answer, "true") == 0;
		if (!held)
			pump_all(10);
	}
	check(held, what, expression);
}

/* Processes every view for ms milliseconds. */
static void
pump_all(
	int ms)
{
	int64_t end;
	unsigned index;

	end = now_ms() + ms;
	do {
		for (index = 0; index < probe_count; index++)
			browser_view_process(probes[index]->view);
		sleep_ms(1);
	} while (now_ms() < end);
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
	probe->told_at_close = probe->told;
}

/* Keeps the last lines a page wrote to the console, and counts those of a message dropped. */
static void
console(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	struct probe *probe;
	unsigned index;

	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(level);
	probe = context;
	if (length >= strlen("A message to another window was dropped") &&
	    strncmp(text, "A message to another window was dropped", strlen("A message to another window was dropped")) == 0)
		probe->dropped++;
	if (length >= strlen("A port to another window was closed") &&
	    strncmp(text, "A port to another window was closed", strlen("A port to another window was closed")) == 0)
		probe->cut++;
	if (length >= strlen("Scripts may close only") && strncmp(text, "Scripts may close only", strlen("Scripts may close only")) == 0)
		probe->refused++;
	if (length >= strlen("told:") && strncmp(text, "told:", strlen("told:")) == 0)
		probe->told++;

	/* The oldest line gives its place once the table is full. */
	if (probe->count == LINES) {
		for (index = 1; index < LINES; index++)
			memcpy(probe->lines[index - 1U], probe->lines[index], LINE);
		probe->count--;
	}
	snprintf(probe->lines[probe->count], LINE, "%.*s", (int)length, text);
	probe->count++;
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

/* Makes a view of its own threads, with the number of a window a page asked for (0: the user's). */
static struct probe *
view_make(
	uint64_t number)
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
	if (probe == NULL || probe_count == sizeof(probes) / sizeof(probes[0])) {
		printf("FAIL: no room for a view\n");
		exit(2);
	}

	/* The callbacks, which tell this probe. */
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.committed = committed;
	callbacks.close_window = close_window;
	callbacks.console = console;
	callbacks.load = load;
	callbacks.context = probe;

	/* The view. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.instance = instance;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = PORTABLE_FRAME_ADDRESS();
	options.width = 480U;
	options.height = 360U;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.wake = wake;
	options.threading = BROWSER_THREADING_OWN;
	options.window_number = number;
	options.window_name = next_name;
	error = browser_view_create(&options, &probe->view);
	if (error != 0) {
		printf("FAIL: no view (%d)\n", error);
		exit(2);
	}
	probe->number = number;
	probes[probe_count] = probe;
	probe_count++;
	return probe;
}

/* Destroys a view and forgets it (its record stays until the test ends). */
static void
view_gone(
	struct probe *probe)
{
	unsigned index;

	for (index = 0; index < probe_count; index++) {
		if (probes[index] == probe) {
			probes[index] = probes[probe_count - 1U];
			probe_count--;
			break;
		}
	}
	browser_view_destroy(probe->view);
	probe->view = NULL;
}

/* Loads a path of the server's origin (0 or 1) in a view and waits until its page is shown. */
static void
view_shows(
	struct probe *probe,
	unsigned origin,
	const char *path)
{
	char url[256];
	unsigned before;
	int64_t end;
	int error;

	before = probe->committed;
	snprintf(url, sizeof(url), "http://127.0.0.1:%u%s", (unsigned)ports[origin], path);
	error = browser_view_load(probe->view, url);
	check(error == 0, "a page loads", strerror(error));

	/* Waits for the page to be shown, then a little for the registry's round. */
	end = now_ms() + STEP_MS;
	while (probe->committed == before && now_ms() < end)
		pump_all(2);
	check(probe->committed > before, "a page is shown", url);
	pump_all(50);
}

/* Makes a view a window of opener's would be: a number reserved in its name, and a page shown. */
static struct probe *
view_opened_by(
	struct probe *opener,
	unsigned origin,
	const char *path)
{
	struct probe *probe;
	uint64_t number;
	int64_t end;
	int error;

	/* The number, once the opener's page is shown. */
	number = 0U;
	error = EAGAIN;
	end = now_ms() + STEP_MS;
	while (error == EAGAIN && now_ms() < end) {
		error = opener_reserve(instance->openers, frames_of(opener->view), &number);
		if (error == EAGAIN)
			pump_all(10);
	}
	check(error == 0, "a number is reserved", strerror(error));

	/* The view made with it, showing the page. */
	probe = view_make(number);
	view_shows(probe, origin, path);
	return probe;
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

/* Reads one request and writes its answer: the pages of the test, and the style sheet it holds back. */
static void *
server_answer(
	void *argument)
{
	static const char page[] =
	    "<!doctype html><title>page</title><script>window.got = []; window.events = [];"
	    "addEventListener('message', function (e) { got.push(e.data); events.push(e); });</script><p>page</p>";
	static const char slow[] =
	    "<!doctype html><title>slow</title><script>window.got = []; window.events = [];"
	    "addEventListener('message', function (e) { got.push(e.data); events.push(e); });</script>"
	    "<link rel=stylesheet href=/held.css><p>slow</p>";
	char request[4096];
	char reply[2048];
	char path[64];
	const char *type;
	const char *body;
	const char *policy;
	const char *cache;
	ssize_t got;
	size_t length;
	size_t sent;
	int client;
	int written;

	client = *(int *)argument;
	free(argument);

	/* The request's head, which is all the test's requests are. */
	length = 0;
	request[0] = '\0';
	while (strstr(request, "\r\n\r\n") == NULL && length < sizeof(request) - 1U) {
		got = read(client, request + length, sizeof(request) - 1U - length);
		if (got <= 0)
			break;
		length += (size_t)got;
		request[length] = '\0';
	}
	path[0] = '\0';
	(void)sscanf(request, "%*s %63s", path);
	server_count(path);

	/* The pages; the held style sheet comes late. */
	type = "text/html";
	body = page;
	policy = "";
	if (strncmp(path, "/port.html", 10) == 0)
		body = "<!doctype html><title>port</title><script>addEventListener('message', function (e) { var p = e.ports[0];"
		    "p.onmessage = function (m) { p.postMessage('frame ' + m.data); }; p.postMessage('frame ready'); });</script>";
	if (strncmp(path, "/worker.js", 10) == 0) {
		type = "text/javascript";
		body = "onmessage = function (e) { var p = e.ports[0];"
		    "p.onmessage = function (m) { p.postMessage('worker ' + m.data); }; p.postMessage('worker ready'); };";
	}
	if (strncmp(path, "/sandbox.html", 13) == 0)
		policy = "Content-Security-Policy: sandbox allow-scripts\r\n";
	if (strncmp(path, "/coop.html", 10) == 0)
		policy = "Cross-Origin-Opener-Policy: same-origin\r\n";
	if (strncmp(path, "/var.html", 9) == 0)
		body = "<!doctype html><title>var</title><script>var opener = 7;</script><p>var</p>";
	if (strncmp(path, "/slow.html", 10) == 0) {
		body = slow;
	} else if (strncmp(path, "/held.css", 9) == 0) {
		sleep_ms(HELD_MS);
		type = "text/css";
		body = "p { color: black; }";
	}

	/* A page whose path begins /keep may be kept for Back and Forward; the others may not. */
	cache = "Cache-Control: no-store\r\n";
	if (strncmp(path, "/keep", 5) == 0)
		cache = "";
	written = snprintf(reply, sizeof(reply),
	    "HTTP/1.1 200 OK\r\nContent-Type: %s\r\n%sContent-Length: %zu\r\n%sConnection: close\r\n\r\n%s",
	    type, policy, strlen(body), cache, body);
	for (sent = 0; written > 0 && sent < (size_t)written; sent += (size_t)got) {
		got = write(client, reply + sent, (size_t)written - sent);
		if (got <= 0)
			break;
	}
	close(client);
	return NULL;
}

/* Counts a request of a path. */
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

/* A message there and back: the data, the origin and the source of each, and the same object after a collection. */
static void
test_round_trip(void)
{
	struct probe *a;
	struct probe *b;
	char origin[64];

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	snprintf(origin, sizeof(origin), "http://127.0.0.1:%u", (unsigned)ports[0]);
	give(a, "peer", b->number);
	expect(a, "peer.closed", "false", "an open window is not closed");

	/* A to B. */
	run(a, "peer.postMessage({a: [1, 'x']}, '*');");
	await(b, "got.length === 1", "the message reaches the other view");
	expect(b, "JSON.stringify(got[0])", "{\"a\":[1,\"x\"]}", "the message is a copy of the data");
	expect(b, "events[0].origin", origin, "the message has the sender's origin");
	expect(b, "events[0].source !== null && typeof events[0].source", "object", "the message has a source");

	/* B answers through the source. */
	run(b, "window.src = events[0].source; src.postMessage('back', '*');");
	await(a, "got.length === 1", "the answer reaches the first view");
	expect(a, "got[0]", "back", "the answer's data");
	expect(a, "events[0].origin", origin, "the answer has the sender's origin");
	expect(a, "events[0].source === peer", "true", "the answer's source is the object of the sender");

	/* The same objects after a collection of both heaps. */
	collect(a);
	collect(b);
	run(a, "peer.postMessage('again', '*');");
	await(b, "got.length === 2", "a second message arrives");
	expect(b, "events[1].source === src", "true", "the source is the same object after a collection");
	run(b, "src.postMessage('again', '*');");
	await(a, "got.length === 2", "a second answer arrives");
	expect(a, "events[1].source === peer", "true", "the object of the sender is the same after a collection");

	view_gone(b);
	view_gone(a);
}

/* The target origin is the one of the page the window shows when the message is delivered. */
static void
test_targets(void)
{
	struct probe *a;
	struct probe *b;
	struct probe *c;
	static char script[512];

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	c = view_opened_by(a, 1U, "/b.html");
	give(a, "peer", b->number);
	give(a, "other", c->number);

	/* B's own origin, another one, and '/' (the sender's). */
	snprintf(script, sizeof(script), "peer.postMessage('own', 'http://127.0.0.1:%u');", (unsigned)ports[0]);
	run(a, script);
	snprintf(script, sizeof(script), "peer.postMessage('wrong', 'http://127.0.0.1:%u');", (unsigned)ports[1]);
	run(a, script);
	run(a, "peer.postMessage('slash', '/'); peer.postMessage('none'); peer.postMessage('end', '*');");
	await(b, "got.indexOf('end') >= 0", "the messages arrive");
	expect(b, "got.join(' ')", "own slash none end", "a message goes only to the origin it names");

	/* The other origin's window: '/' and no target name the sender's, which it is not. */
	run(a, "other.postMessage('slash', '/'); other.postMessage('none'); other.postMessage('end', '*');");
	await(c, "got.indexOf('end') >= 0", "the messages arrive at the other origin");
	expect(c, "got.join(' ')", "end", "a message for the sender's origin does not reach another");

	view_gone(c);
	view_gone(b);
	view_gone(a);
}

/* A message for the origin a window shows, sent while it moves to another, does not reach the page it moves to. */
static void
test_moved_origin(void)
{
	struct probe *a;
	struct probe *b;
	static char script[512];
	static char url[256];
	unsigned before;
	int64_t end;
	int error;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	give(a, "peer", b->number);

	/* Sends for the first origin over and over while the view moves to the second, whose page is held back by its sheet. */
	snprintf(script, sizeof(script), "peer.postMessage('aimed', 'http://127.0.0.1:%u');", (unsigned)ports[0]);
	before = b->committed;
	snprintf(url, sizeof(url), "http://127.0.0.1:%u/slow.html", (unsigned)ports[1]);
	error = browser_view_load(b->view, url);
	check(error == 0, "the second view moves", strerror(error));
	end = now_ms() + STEP_MS;
	while (b->committed == before && now_ms() < end) {
		run(a, script);
		pump_all(10);
	}
	check(b->committed > before, "the moved page is shown", url);
	run(a, "peer.postMessage('end', '*');");
	await(b, "got.indexOf('end') >= 0", "a message for any origin reaches the moved page");
	expect(b, "got.join(' ')", "end", "a message for the old origin does not reach the moved page");

	view_gone(b);
	view_gone(a);
}

/* A message sent just before its sender's view goes arrives, with the same source, which says it is closed. */
static void
test_sender_gone(void)
{
	struct probe *a;
	struct probe *b;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	give(a, "peer", b->number);
	run(a, "peer.postMessage('first', '*');");
	await(b, "got.length === 1", "the first message arrives");
	run(b, "window.src = events[0].source;");

	run(a, "peer.postMessage('bye', '*');");
	view_gone(a);
	await(b, "got.length === 2", "a message of a view gone arrives");
	expect(b, "got[1]", "bye", "its data");
	expect(b, "events[1].source === src", "true", "its source is the object of the sender");
	expect(b, "src.closed", "true", "the sender says it is closed");
	expect(b, "(src.postMessage('x', '*'), 'none')", "none", "a message to a window gone does nothing");

	view_gone(b);
}

/* What cannot be sent to another view's window: message ports and a canvas with a placeholder; an ArrayBuffer is moved. */
static void
test_transfers(void)
{
	struct probe *a;
	struct probe *b;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	give(a, "peer", b->number);

	/* A canvas with a placeholder is refused, and nothing sent with it is taken. */
	run(a, "window.buffer = new ArrayBuffer(8); window.canvas = document.createElement('canvas').transferControlToOffscreen();");
	expect(a, "peer.postMessage(canvas, '*', [canvas])", "throws DataCloneError", "a canvas with a placeholder cannot be sent");
	expect(a, "peer.postMessage(1, '*', [buffer, canvas])", "throws DataCloneError", "a buffer with such a canvas cannot be sent");
	expect(a, "buffer.byteLength", "8", "a buffer refused with a canvas is not taken");

	/* An ArrayBuffer is moved. */
	run(a, "window.moved = new ArrayBuffer(4); new Uint8Array(moved)[0] = 7; peer.postMessage(moved, '*', [moved]);");
	expect(a, "moved.byteLength", "0", "the sender's buffer is emptied");
	await(b, "got.length === 1", "the buffer arrives");
	expect(b, "new Uint8Array(got[0])[0] + ',' + got[0].byteLength", "7,4", "the buffer's bytes arrive");

	view_gone(b);
	view_gone(a);
}

/* A frame of the page is no window that reaches the other view's. */
static void
test_frame_sender(void)
{
	struct probe *a;
	struct probe *b;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	give(a, "peer", b->number);
	/* The frame's own script posts (code the page's script evaluates in the frame would be the page's sending). */
	run(a, "var frame = document.createElement('iframe');"
	    "frame.srcdoc = \"<script>try { parent.peer.postMessage('frame', '*'); parent.told = 'sent'; } catch (e) { parent.told = e.name; }<\\/script>\";"
	    "document.body.appendChild(frame);");
	await(a, "window.told !== undefined", "the frame's script runs");
	expect(a, "told", "sent", "a frame's message throws nothing");
	run(a, "peer.postMessage('end', '*');");
	await(b, "got.indexOf('end') >= 0", "the page's message arrives");
	expect(b, "got.join(' ')", "end", "a frame's message does not arrive");

	view_gone(b);
	view_gone(a);
}

/* Reports the number of bridges between a view's message ports and other views' ones. */
static size_t
bridges(
	struct probe *probe)
{
	/* The count is read under the view's lock. */
	return view_remotes_bridges_count(frames_of(probe->view));
}

/* Waits until a view has a number of bridges. */
static void
await_bridges(
	struct probe *probe,
	size_t count,
	const char *what)
{
	static char detail[LINE];
	int64_t end;
	size_t found;

	/* The bridges end in the views' rounds. */
	end = now_ms() + STEP_MS;
	found = bridges(probe);
	while (found != count && now_ms() < end) {
		pump_all(10);
		found = bridges(probe);
	}
	snprintf(detail, sizeof(detail), "%zu, not %zu", found, count);
	check(found == count, what, detail);
}

/* Makes a view and the view it opened, which the first reaches as peer. */
static struct probe *
port_pair(
	struct probe **opened)
{
	struct probe *a;
	struct probe *b;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	give(a, "peer", b->number);
	*opened = b;
	return a;
}

/* Lets the two views go. */
static void
port_end(
	struct probe *a,
	struct probe *b)
{
	view_gone(b);
	view_gone(a);
}

/* A port sent with a message: what each side posts on it arrives at the other, in order. */
static void
test_port_round_trip(void)
{
	struct probe *a;
	struct probe *b;

	a = port_pair(&b);
	run(a, "window.ch = new MessageChannel(); window.back = []; ch.port1.onmessage = function (e) { back.push(e.data); };"
	    "peer.postMessage('c', '*', [ch.port2]);");
	await(b, "events.length === 1 && events[0].ports.length === 1", "a port arrives with its message");
	run(b, "window.p = events[0].ports[0]; window.pgot = []; p.onmessage = function (e) { pgot.push(e.data); };"
	    "for (var i = 0; i < 100; i++) p.postMessage(i);");
	run(a, "for (var i = 0; i < 100; i++) ch.port1.postMessage(i);");
	await(a, "back.length === 100", "the answers arrive on the port");
	expect(a, "back.every(function (v, i) { return v === i; })", "true", "the answers arrive in order");
	await(b, "pgot.length === 100", "the messages arrive on the port");
	expect(b, "pgot.every(function (v, i) { return v === i; })", "true", "the messages arrive in order");
	check(bridges(a) == 1U, "the sender has one bridge", "count");
	check(bridges(b) == 1U, "the receiver has one bridge", "count");
	port_end(a, b);
}

/* Two ports sent with one message work apart. */
static void
test_port_two(void)
{
	struct probe *a;
	struct probe *b;

	a = port_pair(&b);
	run(a, "window.x = new MessageChannel(); window.y = new MessageChannel(); window.xs = []; window.ys = [];"
	    "x.port1.onmessage = function (e) { xs.push(e.data); }; y.port1.onmessage = function (e) { ys.push(e.data); };"
	    "peer.postMessage('c', '*', [x.port2, y.port2]);");
	await(b, "events.length === 1 && events[0].ports.length === 2", "two ports arrive");
	run(b, "events[0].ports[0].onmessage = function (e) { this.postMessage('x ' + e.data); };"
	    "events[0].ports[1].onmessage = function (e) { this.postMessage('y ' + e.data); };");
	run(a, "x.port1.postMessage(1); y.port1.postMessage(2);");
	await(a, "xs.join() === 'x 1' && ys.join() === 'y 2'", "each port answers its own");
	port_end(a, b);
}

/* A port's message carries a port, over which another carries one more. */
static void
test_port_nested(void)
{
	struct probe *a;
	struct probe *b;

	a = port_pair(&b);
	run(a, "window.ch = new MessageChannel(); peer.postMessage('c', '*', [ch.port2]);");
	await(b, "events.length === 1", "the first port arrives");
	run(b, "events[0].ports[0].onmessage = function (e) { var q = e.ports[0];"
	    "q.onmessage = function (f) { f.ports[0].postMessage('third'); }; q.postMessage('second'); };");
	run(a, "window.d = new MessageChannel(); d.port1.onmessage = function (e) { window.seen2 = e.data;"
	    "window.t = new MessageChannel(); t.port1.onmessage = function (f) { window.seen3 = f.data; };"
	    "d.port1.postMessage('carry', [t.port2]); }; ch.port1.postMessage('deeper', [d.port2]);");
	await(a, "window.seen2 === 'second' && window.seen3 === 'third'", "the ports carried by ports work");
	await_bridges(a, 3U, "the sender has three bridges");
	await_bridges(b, 3U, "the receiver has three bridges");
	port_end(a, b);
}

/* A port goes to the other view and back, with messages waiting in it. */
static void
test_port_returned(void)
{
	struct probe *a;
	struct probe *b;

	a = port_pair(&b);
	run(a, "window.ch = new MessageChannel(); window.answered = []; ch.port1.onmessage = function (e) { answered.push(e.data); };"
	    "peer.postMessage('c', '*', [ch.port2]);");
	await(b, "events.length === 1", "the port arrives");
	run(a, "for (var i = 0; i < 10; i++) ch.port1.postMessage(i);");
	pump_all(300);
	run(b, "opener.postMessage('back', '*', [events[0].ports[0]]);");
	await(a, "events.length === 1 && events[0].ports.length === 1", "the port comes back");
	run(a, "window.r = events[0].ports[0]; window.ret = []; r.onmessage = function (e) { ret.push(e.data); }; ch.port1.postMessage(10);");
	await(a, "ret.length === 11", "what waited arrives after the port is back");
	expect(a, "ret.every(function (v, i) { return v === i; })", "true", "in the order it was sent");
	run(a, "r.postMessage('r');");
	await(a, "answered.join() === 'r'", "the returned port answers");
	await_bridges(a, 2U, "two bridges in the sender");
	await_bridges(b, 2U, "two bridges in the receiver");
	port_end(a, b);
}

/* The receiver passes the ports on to a frame of another origin and to a worker. */
static void
test_port_passed_on(void)
{
	static char script[1024];
	char url[256];
	struct probe *a;
	struct probe *b;

	a = port_pair(&b);
	run(a, "window.x = new MessageChannel(); window.y = new MessageChannel(); window.xs = []; window.ys = [];"
	    "x.port1.onmessage = function (e) { xs.push(e.data); }; y.port1.onmessage = function (e) { ys.push(e.data); };"
	    "peer.postMessage('c', '*', [x.port2, y.port2]);");
	await(b, "events.length === 1 && events[0].ports.length === 2", "two ports arrive");
	snprintf(url, sizeof(url), "http://localhost:%u/port.html", (unsigned)ports[1]);
	snprintf(script, sizeof(script),
	    "window.f = document.createElement('iframe'); f.onload = function () { f.contentWindow.postMessage('take', '*', [events[0].ports[0]]); };"
	    "f.src = '%s'; document.body.appendChild(f);"
	    "window.w = new Worker('/worker.js'); w.postMessage('take', [events[0].ports[1]]);", url);
	run(b, script);
	await(a, "xs.join() === 'frame ready' && ys.join() === 'worker ready'", "the frame and the worker speak on the ports");
	run(a, "x.port1.postMessage('a'); y.port1.postMessage('b');");
	await(a, "xs.join() === 'frame ready,frame a' && ys.join() === 'worker ready,worker b'", "and answer on them");
	port_end(a, b);
}

/* What was posted on a port before the other was sent arrives after it, in order. */
static void
test_port_queued(void)
{
	struct probe *a;
	struct probe *b;

	a = port_pair(&b);
	run(a, "window.ch = new MessageChannel(); for (var i = 0; i < 5; i++) ch.port1.postMessage(i); peer.postMessage('c', '*', [ch.port2]);");
	await(b, "events.length === 1", "the port arrives");
	run(b, "window.pgot = []; events[0].ports[0].onmessage = function (e) { pgot.push(e.data); };");
	await(b, "pgot.length === 5", "what waited arrives");
	expect(b, "pgot.join()", "0,1,2,3,4", "in the order it was posted");
	port_end(a, b);
}

/* A message posted before the port is closed arrives, and the bridge ends. */
static void
test_port_closed(void)
{
	struct probe *a;
	struct probe *b;

	a = port_pair(&b);
	run(a, "window.ch = new MessageChannel(); window.back = []; ch.port1.onmessage = function (e) { back.push(e.data); };"
	    "peer.postMessage('c', '*', [ch.port2]);");
	await(b, "events.length === 1", "the port arrives");
	run(b, "var p = events[0].ports[0]; p.postMessage('last'); p.close();");
	await(a, "back.join() === 'last'", "the last message arrives");
	await_bridges(a, 0U, "the sender's bridge ends");
	await_bridges(b, 0U, "the receiver's bridge ends");
	expect(a, "(ch.port1.postMessage(1), 'none')", "none", "a port whose other end closed throws nothing");
	port_end(a, b);
}

/* The receiver's page goes: the sender's port goes silent and the bridges end. */
static void
test_port_receiver_moved(void)
{
	struct probe *a;
	struct probe *b;

	a = port_pair(&b);
	run(a, "window.ch = new MessageChannel(); peer.postMessage('c', '*', [ch.port2]);");
	await(b, "events.length === 1", "the port arrives");
	run(b, "events[0].ports[0].onmessage = function () {};");
	view_shows(b, 0U, "/c.html");
	expect(a, "(ch.port1.postMessage(1), 'none')", "none", "the port of a page gone throws nothing");
	await_bridges(a, 0U, "the sender's bridge ends");
	await_bridges(b, 0U, "the receiver's bridge ends");
	port_end(a, b);
}

/* The receiver moves to another page before it takes the port's message: nothing arrives, and a send ends the bridge. */
static void
test_port_receiver_moved_first(void)
{
	struct probe *a;
	struct probe *b;
	unsigned before;
	char url[256];
	int error;

	a = port_pair(&b);

	/* The receiver is between pages: the next page is published and waits for its style sheet. */
	url_of(url, sizeof(url), 0U, "/slow.html");
	error = browser_view_load(b->view, url);
	check(error == 0, "a slow page loads", strerror(error));
	pump_all(150);
	run(a, "window.ch = new MessageChannel(); peer.postMessage('c', '*', [ch.port2]);");

	/* It moves on before the page shows. */
	before = b->committed;
	view_shows(b, 0U, "/c.html");
	check(b->committed > before, "the last page shows", "no commit");
	expect(b, "got.length + events.length", "0", "nothing arrives at the page after");
	run(a, "ch.port1.postMessage(1);");
	await_bridges(a, 0U, "a send ends the bridge");
	port_end(a, b);
}

/* A message for the old page's port is dropped with it; a port sent while the next page loads is that page's. */
static void
test_port_receiver_loading(void)
{
	struct probe *a;
	struct probe *b;
	unsigned before;
	char url[256];
	int64_t end;
	int error;

	a = port_pair(&b);
	run(a, "window.ch = new MessageChannel(); window.other = new MessageChannel(); peer.postMessage('c', '*', [ch.port2, other.port2]);");
	await(b, "events.length === 1", "the ports arrive");
	run(b, "events[0].ports[0].onmessage = function () {}; events[0].ports[1].onmessage = function () {};");

	/* The next page is published and waits for its style sheet, while the sender posts. */
	before = b->committed;
	url_of(url, sizeof(url), 0U, "/slow.html");
	error = browser_view_load(b->view, url);
	check(error == 0, "a slow page loads", strerror(error));
	pump_all(150);
	run(a, "for (var i = 0; i < 3; i++) ch.port1.postMessage(i);"
	    "window.late = new MessageChannel(); peer.postMessage('late', '*', [late.port2]); late.port1.postMessage('queued');");
	end = now_ms() + STEP_MS;
	while (b->committed == before && now_ms() < end)
		pump_all(2);
	check(b->committed > before, "the slow page shows", url);
	await(b, "events.length === 1 && got.join() === 'late'", "the next page receives what was sent while it loaded");
	run(b, "window.pgot = []; events[0].ports[0].onmessage = function (e) { pgot.push(e.data); };");
	await(b, "pgot.join() === 'queued'", "and what was posted on the port it carried");
	await_bridges(b, 1U, "the old page's bridges end");
	await_bridges(a, 1U, "and the sender's too");
	port_end(a, b);
}

/* The receiver moves to a page that parts its window from the others: the bridges end. */
static void
test_port_receiver_parted(void)
{
	struct probe *a;
	struct probe *b;

	a = port_pair(&b);
	run(a, "window.ch = new MessageChannel(); peer.postMessage('c', '*', [ch.port2]);");
	await(b, "events.length === 1", "the port arrives");
	run(b, "events[0].ports[0].onmessage = function () {};");
	view_shows(b, 0U, "/coop.html");
	await_bridges(b, 0U, "the parted window's bridge ends");
	run(a, "ch.port1.postMessage(1);");
	await_bridges(a, 0U, "the sender's bridge ends");
	port_end(a, b);
}

/* A view has at most so many bridges: a message past them is dropped with its ports, and the others keep working. */
static void
test_port_limit(void)
{
	struct probe *a;
	struct probe *b;
	int64_t end;

	a = port_pair(&b);
	run(a, "window.list = []; window.answers = 0; for (var i = 0; i < 1025; i++) { var c = new MessageChannel();"
	    "c.port1.onmessage = function () { answers++; }; list.push(c); peer.postMessage(i, '*', [c.port2]); }");
	await(b, "events.length === 1024", "the ports up to the limit arrive");
	end = now_ms() + STEP_MS;
	while (a->dropped == 0U && now_ms() < end)
		pump_all(10);
	check(a->dropped == 1U, "the console says one message was dropped", "count");
	run(b, "events.forEach(function (e) { e.ports[0].postMessage('k'); });");
	await(a, "answers === 1024", "every port before the limit answers");
	expect(a, "(list[1024].port1.postMessage(1), 'none')", "none", "the port of the dropped message throws nothing");
	await_bridges(a, 1024U, "the limit of bridges");
	port_end(a, b);
}

/* One bridge's messages fill the receiver's queue: that bridge alone goes silent. */
static void
test_port_queue_full(void)
{
	static char script[128];
	struct probe *a;
	struct probe *b;
	struct job *busy;

	a = port_pair(&b);
	run(a, "window.x = new MessageChannel(); window.y = new MessageChannel(); peer.postMessage('c', '*', [x.port2, y.port2]);");
	await(b, "events.length === 1", "the ports arrive");
	run(b, "window.pgot = []; window.qgot = []; window.p = events[0].ports[0]; p.onmessage = function (e) { pgot.push(e.data); };"
	    "events[0].ports[1].onmessage = function (e) { qgot.push(e.data); };");
	snprintf(script, sizeof(script), "var until = Date.now() + %d; while (Date.now() < until);", BUSY_MS);
	busy = job_post(b->view, JOB_SCRIPT, 0U, script);
	job_wait_started(busy);
	sleep_ms(20);
	run(a, "for (var i = 0; i < 5000; i++) x.port1.postMessage(i);");
	job_wait(busy);
	await(b, "pgot.length >= 1", "messages before the queue filled arrive");
	pump_all(500);
	expect(b, "pgot.length <= 4096 && pgot.every(function (v, i) { return v === i; })", "true", "they arrive in order");
	run(a, "y.port1.postMessage('other'); peer.postMessage('window', '*'); x.port1.postMessage('after');");
	await(b, "qgot.join() === 'other' && got[got.length - 1] === 'window'", "the other bridge and the window's messages go on");
	await_bridges(a, 1U, "the full bridge ends in the sender");
	check(a->cut == 1U, "the sender's console says a port was closed", "count");
	run(b, "p.postMessage('z');");
	await_bridges(b, 1U, "and in the receiver once it sends");
	expect(b, "pgot.indexOf('after')", "-1", "the full bridge is silent");
	port_end(a, b);
}

/* Many bridges made and closed on both sides leave none. */
static void
test_port_many(void)
{
	struct probe *a;
	struct probe *b;

	a = port_pair(&b);
	run(a, "window.list = []; for (var i = 0; i < 1000; i++) { var c = new MessageChannel(); list.push(c); peer.postMessage(i, '*', [c.port2]); }");
	await(b, "events.length === 1000", "a thousand ports arrive");
	run(b, "events.forEach(function (e) { e.ports[0].close(); });");
	run(a, "list.forEach(function (c) { c.port1.close(); });");
	await_bridges(a, 0U, "no bridge is left in the sender");
	await_bridges(b, 0U, "no bridge is left in the receiver");
	port_end(a, b);
}

/* A port sent with a canvas that has a placeholder is refused, and stays here. */
static void
test_port_canvas(void)
{
	struct probe *a;
	struct probe *b;

	a = port_pair(&b);
	run(a, "window.canvas = document.createElement('canvas').transferControlToOffscreen(); window.c = new MessageChannel();"
	    "window.here = []; c.port2.onmessage = function (e) { here.push(e.data); };");
	expect(a, "peer.postMessage(1, '*', [canvas, c.port2])", "throws DataCloneError", "a port with such a canvas cannot be sent");
	run(a, "c.port1.postMessage('here');");
	await(a, "here.join() === 'here'", "the port works here still");
	port_end(a, b);
}

/* A port sent for an origin the receiver's page is not of never reaches it, with what was posted on it, and the bridge ends. */
static void
test_port_wrong_origin(void)
{
	static char script[512];
	struct probe *a;
	struct probe *b;

	a = port_pair(&b);
	snprintf(script, sizeof(script),
	    "window.ch = new MessageChannel(); ch.port1.postMessage('first');"
	    "peer.postMessage('c', 'http://127.0.0.1:%u', [ch.port2]); ch.port1.postMessage('second'); peer.postMessage('end', '*');",
	    (unsigned)ports[1]);
	run(a, script);
	await(b, "got.join() === 'end'", "only the message for any origin arrives");
	expect(b, "events.length + ':' + events[0].ports.length", "1:0", "and no port");
	await_bridges(a, 0U, "the sender's bridge ends");
	await_bridges(b, 0U, "the receiver's bridge ends");
	port_end(a, b);
}

/* A receiver that has its most bridges still gets the message of a port past them, and that port is silent. */
static void
test_port_receiver_full(void)
{
	struct probe *a;
	struct probe *b;
	struct probe *c;

	a = port_pair(&b);
	run(a, "window.list = []; for (var i = 0; i < 1024; i++) { var c = new MessageChannel(); list.push(c); peer.postMessage(i, '*', [c.port2]); }");
	await(b, "events.length === 1024", "the receiver is full");

	/* Another window, which the receiver opened, sends it messages with and without a port. */
	c = view_opened_by(b, 1U, "/c.html");
	run(c, "window.m = new MessageChannel(); window.back = []; m.port1.onmessage = function (e) { back.push(e.data); };"
	    "opener.postMessage('plain', '*'); opener.postMessage('withport', '*', [m.port2]); opener.postMessage('plain2', '*');");
	await(b, "got.length === 1027", "every message arrives");
	expect(b, "got.slice(1024).join()", "plain,withport,plain2", "in order");
	expect(b, "events[1025].ports.length", "1", "the message has its port");
	expect(b, "(events[1025].ports[0].postMessage('k'), 'none')", "none", "which throws nothing");

	/* What the other side posts on it ends its bridge. */
	run(c, "m.port1.postMessage('y');");
	await_bridges(c, 0U, "the silent port's bridge ends at its other side");
	await_bridges(b, 1024U, "the receiver keeps its bridges");

	view_gone(c);
	port_end(a, b);
}

/* A port that goes back and forth between the two views while messages are posted on its other end keeps their order. */
static void
test_port_bounced(void)
{
	static const char setup[] =
	    "window.hop = 0; window.res = [];"
	    "addEventListener('message', function (e) { if (e.data !== 'hop' && e.data !== 'fin') return; var p = e.ports[0];"
	    "function take(m) { res.push(m.data); }"
	    "if (e.data === 'fin') { p.onmessage = take; return; }"
	    "if (hop % 2) p.onmessage = take;"
	    "hop++; setTimeout(function () { (window.peer || opener).postMessage(hop < 8 ? 'hop' : 'fin', '*', [p]); }, hop % 3 * 2); });";
	static char first[LINE];
	static char second[LINE];
	struct probe *a;
	struct probe *b;
	int64_t end;
	unsigned long total;

	a = port_pair(&b);
	run(a, setup);
	run(b, setup);
	run(a, "window.ch = new MessageChannel(); window.sent = 0;"
	    "var t = setInterval(function () { for (var i = 0; i < 20; i++) ch.port1.postMessage(sent++); if (sent >= 2000) clearInterval(t); }, 1);"
	    "peer.postMessage('hop', '*', [ch.port2]);");

	/* Every message comes to one side or the other once, however far the port had gone. */
	total = 0UL;
	end = now_ms() + STEP_MS;
	while (total != 2000UL && now_ms() < end) {
		pump_all(100);
		eval(a, "res.length", first, sizeof(first));
		eval(b, "res.length", second, sizeof(second));
		total = strtoul(first, NULL, 10) + strtoul(second, NULL, 10);
	}
	check(total == 2000UL, "every message arrives", "count");
	expect(a, "res.every(function (v, i) { return i === 0 || v > res[i - 1]; })", "true", "in order on the first side");
	expect(b, "res.every(function (v, i) { return i === 0 || v > res[i - 1]; })", "true", "and on the second");
	port_end(a, b);
}

/* What the unload of a window that goes posts on a port arrives. */
static void
test_port_unload_sends(void)
{
	struct probe *a;
	struct probe *b;

	a = port_pair(&b);
	run(a, "window.ch = new MessageChannel(); window.back = []; ch.port1.onmessage = function (e) { back.push(e.data);"
	    "if (e.ports[0]) e.ports[0].onmessage = function (f) { back.push(f.data); }; }; peer.postMessage('c', '*', [ch.port2]);");
	await(b, "events.length === 1", "the port arrives");
	run(b, "addEventListener('unload', function () { var p = events[0].ports[0]; var q = new MessageChannel();"
	    "p.postMessage('u', [q.port2]); q.port1.postMessage('v'); opener.postMessage('w', '*'); });");
	view_gone(b);
	await(a, "back.join() + '|' + got.join() === 'u,v|w'", "what the unload posted arrives");
	await_bridges(a, 0U, "and the bridges end");
	view_gone(a);
}

/* A listener that answers on a port it just got and closes it: the answer arrives. */
static void
test_port_listener_closes(void)
{
	struct probe *a;
	struct probe *b;

	a = port_pair(&b);
	run(b, "addEventListener('message', function (e) { if (e.data !== 'answer') return; e.ports[0].postMessage('now'); e.ports[0].close(); });");
	run(a, "window.ch = new MessageChannel(); window.back = []; ch.port1.onmessage = function (e) { back.push(e.data); };"
	    "peer.postMessage('answer', '*', [ch.port2]);");
	await(a, "back.join() === 'now'", "the answer arrives");
	await_bridges(a, 0U, "the sender's bridge ends");
	await_bridges(b, 0U, "the receiver's bridge ends");
	port_end(a, b);
}

/* A port closed by a timer of its page ends the bridge with nothing else happening in either view. */
static void
test_port_closed_alone(void)
{
	struct probe *a;
	struct probe *b;

	a = port_pair(&b);
	run(b, "addEventListener('message', function (e) { if (e.data !== 'later') return; var p = e.ports[0];"
	    "setTimeout(function () { p.close(); }, 500); });");
	run(a, "window.ch = new MessageChannel(); peer.postMessage('later', '*', [ch.port2]);");
	await_bridges(b, 1U, "the port arrives");
	await_bridges(b, 0U, "the receiver's bridge ends");
	await_bridges(a, 0U, "the sender's bridge ends");
	port_end(a, b);
}

/* A page with a bridge is not kept for Back: the bridges end, and the page gone back to is a new one that gets nothing. */
static void
test_port_kept_moved(void)
{
	struct probe *a;
	struct probe *b;
	int error;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/keep1.html");
	give(a, "peer", b->number);
	run(a, "window.ch = new MessageChannel(); peer.postMessage('c', '*', [ch.port2]);");
	await(b, "events.length === 1", "the port arrives");
	run(b, "window.me = 'one'; events[0].ports[0].onmessage = function () {};"
	    "addEventListener('pagehide', function (e) { opener.postMessage('persisted ' + e.persisted, '*'); });");

	view_shows(b, 0U, "/keep2.html");
	await(a, "got.join() === 'persisted false'", "the page left is not put away");
	await_bridges(a, 0U, "the sender's bridge ends");
	await_bridges(b, 0U, "the receiver's bridge ends");
	expect(a, "(ch.port1.postMessage(1), 'none')", "none", "the port of a page gone throws nothing");
	pump_all(200);

	error = browser_view_go(b->view, -1);
	check(error == 0, "the view goes back", strerror(error));
	view_arrives(b, 0U, "/keep1.html");
	expect(b, "typeof window.me + got.length + events.length", "undefined00", "a new page, which gets nothing sent before");
	port_end(a, b);
}

/* The same when the next page parts its window from the others. */
static void
test_port_kept_parted(void)
{
	struct probe *a;
	struct probe *b;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/keep3.html");
	give(a, "peer", b->number);
	run(a, "window.ch = new MessageChannel(); peer.postMessage('c', '*', [ch.port2]);");
	await(b, "events.length === 1", "the port arrives");
	run(b, "events[0].ports[0].onmessage = function () {};");

	view_shows(b, 0U, "/coop.html");
	await_bridges(b, 0U, "the parted window's bridge ends");
	run(a, "ch.port1.postMessage(1);");
	await_bridges(a, 0U, "the sender's bridge ends");
	port_end(a, b);
}

/* A port sent while the page is put away keeps the page from being kept: its bridge ends. */
static void
test_port_hide_sends(void)
{
	struct probe *a;
	struct probe *b;
	int error;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/keep4.html");
	give(a, "peer", b->number);
	run(b, "window.me = 'one'; addEventListener('pagehide', function () { window.c = new MessageChannel();"
	    "opener.postMessage('hide', '*', [c.port2]); });");

	view_shows(b, 0U, "/keep5.html");
	await(a, "got.join() === 'hide' && events[0].ports.length === 1", "the port arrives");
	await_bridges(b, 0U, "the page is not kept: its bridge ends");
	await_bridges(a, 0U, "and the other side's");

	error = browser_view_go(b->view, -1);
	check(error == 0, "the view goes back", strerror(error));
	view_arrives(b, 0U, "/keep4.html");
	expect(b, "typeof window.me", "undefined", "the page gone back to is a new one");
	port_end(a, b);
}

/* A page with no bridge is kept for Back as before, one whose port closes as it is left too. */
static void
test_kept_without_bridge(void)
{
	struct probe *a;
	struct probe *b;
	int error;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");

	/* No port at all. */
	b = view_opened_by(a, 0U, "/keep6.html");
	run(b, "window.me = 'one';");
	view_shows(b, 0U, "/keep7.html");
	run(b, "window.me = 'two';");
	error = browser_view_go(b->view, -1);
	check(error == 0, "the view goes back", strerror(error));
	view_arrives(b, 0U, "/keep6.html");
	expect(b, "window.me", "one", "a page without a bridge is kept");
	error = browser_view_go(b->view, 1);
	check(error == 0, "the view goes forward", strerror(error));
	view_arrives(b, 0U, "/keep7.html");
	expect(b, "window.me", "two", "and the one gone back from");
	error = browser_view_go(b->view, -1);
	check(error == 0, "the view goes back again", strerror(error));
	view_arrives(b, 0U, "/keep6.html");

	/* A port that the page closes as it is left, before the round that would end its bridge. */
	give(a, "peer", b->number);
	run(a, "window.ch = new MessageChannel(); peer.postMessage('c', '*', [ch.port2]);");
	await(b, "events.length === 1", "the port arrives");
	run(b, "var p = events[0].ports[0]; addEventListener('pageswap', function () { p.close(); });");
	view_shows(b, 0U, "/keep8.html");
	await_bridges(a, 0U, "the sender's bridge ends");
	await_bridges(b, 0U, "the receiver's bridge ends");
	error = browser_view_go(b->view, -1);
	check(error == 0, "the view goes back", strerror(error));
	view_arrives(b, 0U, "/keep6.html");
	expect(b, "window.me", "one", "a page whose port closed is kept");
	port_end(a, b);
}

/* The object of a window whose view has gone says it is closed, and a message to it does nothing. */
static void
test_receiver_gone(void)
{
	struct probe *a;
	struct probe *b;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	give(a, "peer", b->number);
	view_gone(b);
	expect(a, "peer.closed", "true", "a window gone is closed");
	expect(a, "(peer.postMessage(1, '*'), 'none')", "none", "a message to a window gone throws nothing");

	view_gone(a);
}

/* A full queue drops the one message it has no room for, which the sender's console says, and takes later ones. */
static void
test_queue_full(void)
{
	struct probe *a;
	struct probe *b;
	struct job *busy;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	give(a, "peer", b->number);

	/* While the receiver's script runs, the sender sends more than its queue holds. */
	busy = job_post(b->view, JOB_SCRIPT, 0U, "var until = Date.now() + 3000; while (Date.now() < until);");
	job_wait_started(busy);
	sleep_ms(20);
	run(a, "for (var i = 0; i < 5000; i++) peer.postMessage(i, '*');");
	job_wait(busy);
	await(a, "true", "the sender goes on");
	check(a->dropped != 0U, "the sender's console says a message was dropped", "no line");

	/* What was accepted arrives in order, and a later message too. */
	await(b, "got.length >= 4096", "the queued messages arrive");
	pump_all(500);
	expect(b, "got.length <= 4096 && got.every(function (v, i) { return v === i; })", "true", "the messages arrive in order");
	run(a, "peer.postMessage('after', '*');");
	await(b, "got[got.length - 1] === 'after'", "a message after a drop arrives");

	view_gone(b);
	view_gone(a);
}

/* The names of the object besides the message. */
static void
test_other_names(void)
{
	struct probe *a;
	struct probe *b;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	give(a, "peer", b->number);
	expect(a, "peer.window === peer && peer.self === peer && peer.frames === peer", "true", "the window is itself");
	expect(a, "peer.top === peer && peer.parent === peer", "true", "a top-level window is its own parent and top");
	expect(a, "peer.length", "0", "it shows no frame to another window");
	expect(a, "peer.document", "throws SecurityError", "its document cannot be read");
	expect(a, "'postMessage' in peer && 'closed' in peer", "true", "it has its names");

	view_gone(b);
	view_gone(a);
}

/* Reports how many requests of a path the server has had. */
static unsigned
server_seen(
	const char *path)
{
	unsigned index;
	unsigned seen;

	seen = 0U;
	pthread_mutex_lock(&server_lock);

	for (index = 0; index < PATHS; index++) {
		if (strcmp(path_names[index], path) == 0) {
			seen = path_counts[index];
			break;
		}
	}

	pthread_mutex_unlock(&server_lock);
	return seen;
}

/* Writes the URL of a path of the server's origin (0 or 1). */
static void
url_of(
	char *url,
	size_t size,
	unsigned origin,
	const char *path)
{
	snprintf(url, size, "http://127.0.0.1:%u%s", (unsigned)ports[origin], path);
}

/* Waits until a view's page is at a path of the server's origin (0 or 1). */
static void
view_arrives(
	struct probe *probe,
	unsigned origin,
	const char *path)
{
	static char url[256];
	static char expression[320];

	url_of(url, sizeof(url), origin, path);
	snprintf(expression, sizeof(expression), "location.href === '%s' && document.readyState === 'complete'", url);
	await(probe, expression, "the view arrives");
	pump_all(50);
}

/* Waits until a view's program was asked to close it. */
static void
wait_closes(
	struct probe *probe)
{
	int64_t end;

	end = now_ms() + STEP_MS;
	while (probe->closes == 0U && now_ms() < end)
		pump_all(2);
	check(probe->closes != 0U, "the program is asked to close the view", "not asked");
}

/* A window's location as a window of the same origin reads it, from about:blank on. */
static void
test_location_read(void)
{
	struct probe *a;
	struct probe *b;
	struct probe *c;
	static char script[512];
	static char url[256];
	static char expected[300];
	uint64_t number;
	int error;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");

	/* A window that has shown no document of its own yet. */
	error = opener_reserve(instance->openers, frames_of(a->view), &number);
	check(error == 0, "a number is reserved", strerror(error));
	give(a, "peer", number);
	expect(a, "peer.location.href", "about:blank", "a window with no document yet is at about:blank");

	b = view_make(number);
	view_shows(b, 0U, "/x?q=1#h");
	url_of(url, sizeof(url), 0U, "/x?q=1#h");
	expect(a, "peer.location.href", url, "href");
	url_of(expected, sizeof(expected), 0U, "");
	expect(a, "peer.location.origin", expected, "origin");
	expect(a, "peer.location.protocol", "http:", "protocol");
	snprintf(expected, sizeof(expected), "127.0.0.1:%u", (unsigned)ports[0]);
	expect(a, "peer.location.host", expected, "host");
	expect(a, "peer.location.hostname", "127.0.0.1", "hostname");
	snprintf(expected, sizeof(expected), "%u", (unsigned)ports[0]);
	expect(a, "peer.location.port", expected, "port");
	expect(a, "peer.location.pathname", "/x", "pathname");
	expect(a, "peer.location.search", "?q=1", "search");
	expect(a, "peer.location.hash", "#h", "hash");
	expect(a, "String(peer.location)", url, "the location as a string");
	expect(a, "'' + peer.location", url, "the location added to a string");
	expect(a, "peer.location.toString()", url, "toString");
	expect(a, "peer.location.valueOf() === peer.location", "true", "valueOf");
	expect(a, "typeof peer.location.assign + typeof peer.location.reload + typeof peer.location.replace", "functionfunctionfunction", "the location's methods");
	expect(a, "peer.location.assign === peer.location.assign && peer.location.assign.name", "assign", "a method is the same one each read");

	/* The address a script of the window gave it. */
	give(b, "peer", a->number != 0U ? a->number : opener_read(instance->openers, frames_of(b->view)));
	run(b, "history.pushState({}, '', '/y'); setTimeout(function () { peer.postMessage('moved', '*'); }, 50);");
	await(a, "got.length === 1", "the window tells it moved");
	url_of(url, sizeof(url), 0U, "/y");
	expect(a, "peer.location.href", url, "the address after a push of the history");

	/* A user name and a password are not part of what is told. */
	c = view_opened_by(a, 0U, "/c.html");
	give(a, "other", c->number);
	snprintf(script, sizeof(script), "http://name:secret@127.0.0.1:%u/u.html", (unsigned)ports[0]);
	error = browser_view_load(c->view, script);
	check(error == 0, "a page with a user name loads", strerror(error));
	await(a, "other.location.pathname === '/u.html'", "the page with a user name is shown");
	url_of(url, sizeof(url), 0U, "/u.html");
	expect(a, "other.location.href", url, "no user name and no password in the address");

	/* A window that went has no address. */
	view_gone(c);
	expect(a, "other.closed", "true", "the window went");
	expect(a, "other.location.href", "", "a window that went has no address");

	view_gone(b);
	view_gone(a);
}

/* A window of another origin tells nothing of its location but to be moved, and tells it again once it is back. */
static void
test_location_other_origin(void)
{
	struct probe *a;
	struct probe *b;
	static char url[256];

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 1U, "/b.html");
	give(a, "peer", b->number);
	run(a, "window.kinds = {}; window.texts = {}; ['href', 'origin', 'protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash', 'toString', 'valueOf', 'assign', 'reload', 'foo']"
	    ".forEach(function (name) { try { peer.location[name]; kinds['read'] = 1; } catch (e) { kinds[e.name] = 1; texts[e.message] = 1; } });");
	expect(a, "Object.keys(kinds).join()", "SecurityError", "every name of another origin's location throws");
	expect(a, "Object.keys(texts).length", "1", "and throws the same message");
	expect(a, "(function () { try { return String(peer.location); } catch (e) { return e.name; } })()", "SecurityError", "a string of it throws");
	expect(a, "typeof peer.location.replace", "function", "replace is there");

	/* It can be moved to the origin that reads it, and is readable then. */
	url_of(url, sizeof(url), 0U, "/back.html");
	run(a, "peer.location.href = '/back.html';");
	view_arrives(b, 0U, "/back.html");
	expect(a, "peer.location.href", url, "a window back at the origin is readable");

	view_gone(b);
	view_gone(a);
}

/* Reads while a window moves between the two origins give the address of this one or throw. */
static void
test_location_alternating(void)
{
	struct probe *a;
	struct probe *b;
	static char url[256];
	static char script[768];
	unsigned round;
	unsigned before;
	int64_t end;
	int error;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	give(a, "peer", b->number);
	url_of(url, sizeof(url), 0U, "/");
	snprintf(script, sizeof(script),
	    "window.reads = 0; window.bad = 0; window.seen = 0; window.refused = 0; window.round = function () { for (var i = 0; i < 100; i++) { reads++; try { var h = peer.location.href;"
	    " if (h === 'about:blank' || h.indexOf('%s') === 0) seen++; else bad++; } catch (e) { if (e.name === 'SecurityError') refused++; else bad++; } } };", url);
	run(a, script);
	for (round = 0; round < 10U; round++) {
		/* Reads of the page it shows, then while it is on its way to the other origin. */
		run(a, "round();");
		url_of(url, sizeof(url), (round & 1U) == 0U ? 1U : 0U, "/b.html");
		before = b->committed;
		error = browser_view_load(b->view, url);
		check(error == 0, "the window moves", strerror(error));
		run(a, "round();");
		end = now_ms() + STEP_MS;
		while (b->committed == before && now_ms() < end)
			pump_all(2);
		check(b->committed > before, "the moved page is shown", url);
		pump_all(50);
	}
	expect(a, "reads", "2000", "every read was made");
	expect(a, "bad", "0", "each read gave this origin's address or threw");
	expect(a, "seen > 0 && refused > 0", "true", "reads of both origins were made");

	view_gone(b);
	view_gone(a);
}

/* A window of another view is moved by the one that opened it, and moves that one. */
static void
test_navigation(void)
{
	struct probe *a;
	struct probe *b;
	static char url[256];
	static char length[32];

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 1U, "/b.html");
	give(a, "peer", b->number);

	/* A URL resolved by the base of the one that asks, which is the referrer. */
	run(a, "peer.location = '/n1';");
	view_arrives(b, 0U, "/n1");
	url_of(url, sizeof(url), 0U, "/a.html");
	expect(b, "document.referrer", url, "the referrer is the asking page");
	run(a, "peer.location.href = '/n3';");
	view_arrives(b, 0U, "/n3");
	run(a, "peer.location.assign('/n4');");
	view_arrives(b, 0U, "/n4");
	run(a, "peer.location.replace('/n5');");
	view_arrives(b, 0U, "/n5");

	/* The window that opened it, replaced in place. */
	give(b, "peer", opener_read(instance->openers, frames_of(b->view)));
	eval(a, "history.length", length, sizeof(length));
	run(b, "peer.location.replace('/n2');");
	view_arrives(a, 0U, "/n2");
	expect(a, "history.length", length, "a replacing move adds no entry");

	view_gone(b);
	view_gone(a);
}

/* A window that may not be moved throws, and a URL that does not navigate is ignored. */
static void
test_navigation_refused(void)
{
	struct probe *a;
	struct probe *b;
	struct probe *c;
	struct probe *d;
	static char url[256];
	uint64_t number;
	int error;

	/* Two windows of one opener may not move each other. */
	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	c = view_opened_by(a, 0U, "/c.html");
	give(b, "peer", c->number);
	give(c, "peer", b->number);
	expect(b, "(function () { try { peer.location = '/moved'; return 'moved'; } catch (e) { return e.name; } })()", "SecurityError", "a sibling is not moved");
	expect(c, "(function () { try { peer.location.replace('/moved'); return 'moved'; } catch (e) { return e.name; } })()", "SecurityError", "nor the other way");
	pump_all(200);
	check(server_seen("/moved") == 0U, "a refused move loads nothing", "/moved was asked for");

	/* Schemes a script may not navigate to. */
	give(a, "peer", b->number);
	expect(a, "(peer.location = 'javascript:1', peer.location.href = 'file:///etc/passwd', 'ignored')", "ignored", "no exception for a URL not navigated to");
	pump_all(200);
	url_of(url, sizeof(url), 0U, "/b.html");
	expect(a, "peer.location.href", url, "the window stays");
	view_gone(c);
	view_gone(b);

	/* A sandboxed page may not move its opener; its opener may move it. */
	b = view_opened_by(a, 0U, "/sandbox.html");
	give(a, "peer", b->number);
	give(b, "peer", opener_read(instance->openers, frames_of(b->view)));
	expect(b, "(function () { try { peer.location = '/moved'; return 'moved'; } catch (e) { return e.name; } })()", "SecurityError", "a sandboxed page does not move its opener");
	run(a, "peer.location = '/s1';");
	view_arrives(b, 0U, "/s1");
	view_gone(b);

	/* A window parted from its opener before its first document. */
	error = opener_reserve(instance->openers, frames_of(a->view), &number);
	check(error == 0, "a number is reserved", strerror(error));
	give(a, "peer", number);
	run(a, "peer.opener = null;");
	d = view_make(number);
	view_shows(d, 0U, "/b.html");
	expect(a, "peer.opener", "null", "the tie is gone");
	b = view_opened_by(a, 0U, "/b.html");
	give(d, "peer", opener_read(instance->openers, frames_of(b->view)));
	expect(d, "(function () { try { peer.location = '/moved'; return 'moved'; } catch (e) { return e.name; } })()", "SecurityError", "a parted window does not move the one that opened it");
	pump_all(200);
	check(server_seen("/moved") == 0U, "a parted window's move loads nothing", "/moved was asked for");
	view_gone(b);
	view_gone(d);

	view_gone(a);
}

/* A move to a fragment stays in the document, and a reload asks for the document again. */
static void
test_fragment_and_reload(void)
{
	struct probe *a;
	struct probe *b;
	static char length[32];
	unsigned seen;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/f.html");
	give(a, "peer", b->number);
	run(b, "window.hashes = 0; addEventListener('hashchange', function () { hashes++; });");
	seen = server_seen("/f.html");
	run(a, "peer.location = '/f.html#two';");
	await(b, "hashes === 1", "the fragment is moved to");
	pump_all(200);
	check(server_seen("/f.html") == seen, "a move to a fragment asks nothing of the server", "a request was made");

	/* Reload. */
	run(b, "history.replaceState(null, '', '/r.html');");
	await(a, "peer.location.pathname === '/r.html'", "the address is told");
	eval(b, "history.length", length, sizeof(length));
	seen = server_seen("/r.html");
	run(a, "peer.location.reload();");
	view_arrives(b, 0U, "/r.html");
	check(server_seen("/r.html") == seen + 1U, "a reload asks the server again", "no second request");
	expect(b, "history.length", length, "a reload adds no entry");

	view_gone(b);
	view_gone(a);
}

/* A window is closed by the one that opened it, after what was sent to it. */
static void
test_close(void)
{
	struct probe *a;
	struct probe *b;
	struct probe *c;
	struct probe *u;
	uint64_t number;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	give(a, "peer", b->number);
	run(b, "addEventListener('message', function (e) { console.log('told:' + e.data); });");
	expect(a, "(peer.postMessage(1, '*'), peer.postMessage(2, '*'), peer.postMessage(3, '*'), peer.close(), peer.closed)", "true", "a window asked to close is closed at once");
	wait_closes(b);
	pump_all(200);
	check(b->closes == 1U, "the program is asked once", "asked again");
	check(b->told_at_close == 3U, "the messages sent first arrive first", "fewer than three before the asking");
	view_gone(b);

	/* What it sends as it goes arrives. */
	c = view_opened_by(a, 0U, "/c.html");
	give(a, "peer", c->number);
	give(c, "back", opener_read(instance->openers, frames_of(c->view)));
	run(c, "addEventListener('unload', function () { back.postMessage('bye', '*'); });");
	run(a, "got.length = 0; peer.close();");
	wait_closes(c);
	view_gone(c);
	await(a, "got.indexOf('bye') >= 0", "a message sent while closing arrives");

	/* A window of another group is closed to this one, which cannot close it. */
	u = view_make(0U);
	view_shows(u, 0U, "/u.html");
	b = view_opened_by(u, 0U, "/b.html");
	number = opener_read(instance->openers, frames_of(b->view));
	give(a, "peer", number);
	expect(a, "peer.closed", "true", "a window of another group reads closed");
	run(a, "peer.close();");
	pump_all(200);
	check(u->closes == 0U, "a window of another group is not closed", "asked to close");

	view_gone(b);
	view_gone(u);
	view_gone(a);
}

/* A window that may not be closed says so on the console of the asking page. */
static void
test_close_refused(void)
{
	struct probe *a;
	struct probe *b;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	view_shows(a, 0U, "/a2.html");
	b = view_opened_by(a, 0U, "/b.html");
	give(b, "peer", opener_read(instance->openers, frames_of(b->view)));
	run(b, "peer.close();");
	pump_all(200);
	check(a->closes == 0U, "a window with a history is not closed", "asked to close");
	check(b->refused == 1U, "the refusal is told to the asking page's console", "no line");

	/* The opener of a window it opened. */
	give(a, "peer", b->number);
	expect(a, "peer.opener === window", "true", "the opener of a window it opened is itself");
	expect(a, "(function () { try { peer.opener = 1; return 'set'; } catch (e) { return e.name; } })()", "SecurityError", "only null is set");
	expect(a, "(function () { try { peer.opener = null; return 'set'; } catch (e) { return e.name; } })()", "SecurityError", "the tie of a window that shows a document stays");
	expect(a, "peer.opener === window", "true", "and the opener is still told");

	view_gone(b);
	view_gone(a);
}

/* An entry a script adds to the history without changing the address counts for who may close the window. */
static void
test_close_after_push(void)
{
	struct probe *a;
	struct probe *b;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	give(b, "peer", opener_read(instance->openers, frames_of(b->view)));
	run(a, "history.pushState(null, '', location.href);");
	expect(a, "history.length", "2", "the history has two entries");
	pump_all(200);
	run(b, "peer.close();");
	pump_all(200);
	check(a->closes == 0U, "a window whose history grew is not closed", "asked to close");
	check(b->refused == 1U, "the refusal is told", "no line");

	view_gone(b);
	view_gone(a);
}

/* A frame of the page does nothing to the window of another view through the parent's object. */
static void
test_frame_of_window(void)
{
	struct probe *a;
	struct probe *b;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	give(a, "peer", b->number);
	run(a, "var f = document.createElement('iframe'); f.srcdoc = \"<script>parent.peer.location = '/framed'; parent.peer.close(); parent.done = 'ok';</script>\"; document.body.appendChild(f);");
	await(a, "window.done === 'ok'", "the frame's script ran");
	pump_all(200);
	check(server_seen("/framed") == 0U, "a frame does not move another view's window", "/framed was asked for");
	check(b->closes == 0U, "a frame does not close another view's window", "asked to close");

	view_gone(b);
	view_gone(a);
}

/* A page's own window.opener is the object of the window that opened it, which messages come from and go to. */
static void
test_own_opener(void)
{
	struct probe *a;
	struct probe *b;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	expect(a, "window.opener", "null", "a window no page opened has no opener");
	expect(b, "'opener' in window && typeof window.opener", "object", "an opened window has its opener");
	expect(b, "(function () { var d = Object.getOwnPropertyDescriptor(window, 'opener'); return [typeof d.get, typeof d.set, d.enumerable, d.configurable, d.get.name].join(); })()",
	    "function,function,true,true,get opener", "opener is an accessor of the window");

	/* A message to the opener and its answer. */
	run(b, "opener.postMessage('x', '*');");
	await(a, "got.length === 1", "the opener receives a message");
	run(a, "events[0].source.postMessage('y', '*');");
	await(b, "got.length === 1", "the answer comes back");
	expect(b, "events[0].source === opener", "true", "the answer's source is the opener");

	/* A frame of the page has none. */
	run(b, "var f = document.createElement('iframe'); document.body.appendChild(f); window.kid = f;");
	await(b, "kid.contentWindow !== null && kid.contentWindow.opener === null", "a frame has no opener");

	view_gone(b);
	view_gone(a);
}

/* window.opener set to null lets go of the opener for the window itself; any other value is kept as a property. */
static void
test_own_opener_set(void)
{
	struct probe *a;
	struct probe *b;
	struct probe *c;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	give(a, "peer", b->number);
	run(b, "opener = null;");
	expect(b, "window.opener", "null", "the window let go of its opener");
	expect(a, "peer.closed", "false", "the window it was opened by still sees it open");
	run(a, "peer.location = '/moved2';");
	view_arrives(b, 0U, "/moved2");
	view_gone(b);

	/* Another value takes the property's place, from a script or a declaration of the page. */
	b = view_opened_by(a, 0U, "/b.html");
	run(b, "window.opener = 7;");
	expect(b, "opener", "7", "another value is read back");
	c = view_opened_by(a, 0U, "/var.html");
	expect(c, "opener", "7", "a declaration of the page is read back");

	view_gone(c);
	view_gone(b);
	view_gone(a);
}

/* A window a script opened closes itself, after what it sent. */
static void
test_own_close(void)
{
	struct probe *a;
	struct probe *b;
	struct probe *c;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	b = view_opened_by(a, 0U, "/b.html");
	give(a, "peer", b->number);
	expect(b, "window.closed", "false", "an open window");
	run(b, "opener.postMessage('bye', '*'); close(); window.gone = window.closed;");
	await(a, "got.indexOf('bye') >= 0", "what it sent before closing arrives");
	expect(a, "events[events.length - 1].source === peer", "true", "and comes from the window");
	expect(b, "gone", "true", "a window asked to close is closed at once");
	wait_closes(b);
	pump_all(200);
	check(b->closes == 1U, "the program is asked to close it once", "asked again");
	view_gone(b);

	/* A frame of the page does not close its window. */
	c = view_opened_by(a, 0U, "/c.html");
	run(c, "var f = document.createElement('iframe'); f.srcdoc = \"<script>close(); parent.done = 'ok';</script>\"; document.body.appendChild(f);");
	await(c, "window.done === 'ok'", "the frame's script ran");
	pump_all(200);
	check(c->closes == 0U, "a frame's close() closes nothing", "asked to close");
	expect(c, "closed", "false", "and the window stays open");

	view_gone(c);
	view_gone(a);
}

/* A window with a history the user went through is not closed by its own script, which the console says. */
static void
test_own_close_refused(void)
{
	struct probe *a;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	view_shows(a, 0U, "/a2.html");
	run(a, "close(); window.gone = window.closed;");
	expect(a, "gone", "false", "the window stays open");
	pump_all(200);
	check(a->closes == 0U, "the program is not asked", "asked to close");
	check(a->refused == 1U, "the console says why", "no line");

	view_gone(a);
}

/* A window parted from the others by a page's policy keeps neither its name nor its opener; one not parted keeps both. */
static void
test_parted_name(void)
{
	struct probe *a;
	struct probe *b;
	uint64_t number;
	int error;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	error = opener_reserve(instance->openers, frames_of(a->view), &number);
	check(error == 0, "a number is reserved", strerror(error));
	next_name = "kept";
	b = view_make(number);
	next_name = NULL;
	view_shows(b, 0U, "/coop.html");
	give(a, "peer", number);
	expect(b, "window.name + '|' + window.opener", "|null", "a parted window has no name and no opener");
	expect(a, "peer.closed", "true", "and the window that opened it sees it closed");
	view_gone(b);

	error = opener_reserve(instance->openers, frames_of(a->view), &number);
	check(error == 0, "a number is reserved", strerror(error));
	next_name = "kept";
	b = view_make(number);
	next_name = NULL;
	view_shows(b, 0U, "/b.html");
	expect(b, "window.name", "kept", "a window not parted keeps its name");
	expect(b, "window.opener !== null", "true", "and its opener");

	view_gone(b);
	view_gone(a);
}

/* With the switch off, a page sees no opener and closes nothing. */
static void
test_opener_off(void)
{
	struct probe *a;
	struct probe *b;
	uint64_t number;
	int error;

	a = view_make(0U);
	view_shows(a, 0U, "/a.html");
	error = opener_reserve(instance->openers, frames_of(a->view), &number);
	check(error == 0, "a number is reserved", strerror(error));
	b = view_make(number);
	view_shows(b, 0U, "/b.html");
	expect(b, "window.opener", "null", "no opener with the switch off");
	run(b, "close();");
	pump_all(200);
	check(b->closes == 0U, "close() does nothing with the switch off", "asked to close");
	expect(b, "closed", "false", "and the window stays open");

	view_gone(b);
	view_gone(a);
}
