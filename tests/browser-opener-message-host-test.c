/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the object by which a top-level window sees the one of
 * another view of its instance (libbrowser): the messages two views' pages
 * send each other through it, their sources and origins, what cannot be sent,
 * what a window gone answers, and the rest of its names.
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

/* The requests the server counts, by path. */
#define PATHS		16U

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
static void test_round_trip(void);
static void test_targets(void);
static void test_moved_origin(void);
static void test_sender_gone(void);
static void test_transfers(void);
static void test_frame_sender(void);
static void test_receiver_gone(void);
static void test_queue_full(void);
static void test_other_names(void);

/* The views the test made, so that every one of them is processed while it waits. */
static struct probe *probes[16];
static unsigned probe_count;

int
main(
	void)
{
	struct browser_instance_options options;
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

	/* The cases. */
	test_round_trip();
	test_targets();
	test_moved_origin();
	test_sender_gone();
	test_transfers();
	test_frame_sender();
	test_receiver_gone();
	test_queue_full();
	test_other_names();

	/* The instance ends once its views are gone. */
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
	if (strncmp(path, "/slow.html", 10) == 0) {
		body = slow;
	} else if (strncmp(path, "/held.css", 9) == 0) {
		sleep_ms(HELD_MS);
		type = "text/css";
		body = "p { color: black; }";
	}
	written = snprintf(reply, sizeof(reply),
	    "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n%s",
	    type, strlen(body), body);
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

	/* A port, a buffer with a port, and a canvas with a placeholder are refused, and nothing is taken. */
	run(a, "window.channel = new MessageChannel(); window.buffer = new ArrayBuffer(8);");
	expect(a, "peer.postMessage(1, '*', [channel.port1])", "throws DataCloneError", "a port cannot be sent");
	expect(a, "peer.postMessage(1, '*', [buffer, channel.port2])", "throws DataCloneError", "a buffer with a port cannot be sent");
	expect(a, "buffer.byteLength", "8", "a buffer refused with a port is not taken");
	run(a, "window.canvas = document.createElement('canvas').transferControlToOffscreen();");
	expect(a, "peer.postMessage(canvas, '*', [canvas])", "throws DataCloneError", "a canvas with a placeholder cannot be sent");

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
