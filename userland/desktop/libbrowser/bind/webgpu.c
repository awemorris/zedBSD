/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The switch of WebGPU, what a window that sees it keeps, the records of the
 * origins' runs, and the rounds that take what the GPU's threads answered.
 *
 * BROWSER_WEBGPU=1 shows WebGPU (force also asks the run not to judge the
 * GPU); anything else hides it, and then nothing is made but a comparison of
 * three letters when a window is made.
 *
 * A record is made for an origin of a page the first time it asks for an
 * adapter, and its run is closed when the last window that used it ends.  A
 * record that gave an adapter and then fails, or whose client broke, is stale:
 * one new record takes its place, so a page and origin have two at most.
 */

#include "bind/webgpu-internal.h"

#include "bind/surface.h"
#include "gpu/share.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* What the environment asked for. */
#define GPU_MODE_OFF		0
#define GPU_MODE_SHOWN		1
#define GPU_MODE_FORCED		2

/* The lock of the lists of records, windows and bodies, for the life of the process. */
struct wb_static_mutex webgpu_lock = WB_STATIC_MUTEX_INIT;

/* The records of every heap's runs, under the lock. */
struct gpu_record *gpu_records;

/* The windows of every heap that see WebGPU, under the lock. */
struct gpu_window *gpu_windows;

/* How many windows are in the list, read without the lock to return early. */
unsigned gpu_window_count;

/* The last number a record was given, under the lock. */
static uint64_t gpu_record_numbers;

/* The last round of bind_webgpu_process, under the lock. */
static uint32_t gpu_rounds;

/* Whether a run was ever opened in the process (atomic). */
static int gpu_runs_opened;

/* What BROWSER_WEBGPU said, read once, and the once it is read by. */
static int gpu_mode = GPU_MODE_OFF;
static struct wb_once gpu_mode_once = WB_ONCE_INIT;

static void gpu_mode_read(void *argument);
static struct gpu_record *gpu_record_new(struct gpu_window *held, const char *origin);
static void gpu_window_use(struct gpu_window *held, struct gpu_record *record);
static int gpu_record_open(struct gpu_record *record, struct bind_window *window);
static void gpu_record_close(struct gpu_record *record);
static void gpu_record_process(struct gpu_record *record);
static void gpu_record_deliver(struct gpu_record *record, struct webgpu_event *event);
static struct gpu_record *gpu_record_next(const struct vm_heap *heap, uint32_t round);
static struct gpu_window *gpu_window_next(const struct vm_heap *heap, uint32_t round);
static void gpu_window_husk(struct gpu_window *held);

/*
 * Tells whether BROWSER_WEBGPU asks for WebGPU; the environment is read once
 * in the process.
 */
int
bind_webgpu_shown(void)
{
	/* The environment, read once. */
	wb_once_run(&gpu_mode_once, gpu_mode_read, NULL);

	/* Succeeded: whether it is shown. */
	return gpu_mode != GPU_MODE_OFF;
}

/*
 * Tells whether a name of the global object is one of WebGPU's.
 */
int
bind_webgpu_name(
	const char *name)
{
	int differs;

	/* The interfaces and namespaces of WebGPU are named GPU... */
	differs = strncmp(name, "GPU", 3U);
	if (differs == 0)
		return 1;

	/* ... except the set of the language's features. */
	differs = strcmp(name, "WGSLLanguageFeatures");
	return differs == 0;
}

/*
 * Gives a window that is made what WebGPU adds outside the surface table:
 * the interface of the language's features.  0, ENOMEM or VM_THROWN.
 */
int
bind_webgpu_install(
	struct bind_window *window)
{
	struct gpu_window *held;
	int shown;
	int error;

	/* Nothing without WebGPU. */
	shown = bind_webgpu_shown();
	if (!shown)
		return 0;

	/* What the window keeps, and the interface. */
	held = gpu_window_of(window);
	if (held == NULL)
		return ENOMEM;
	error = gpu_language_install(window, held);
	if (error != 0)
		return error;

	/* Succeeded: the window has the interface. */
	return 0;
}

/*
 * Takes WebGPU's names off a window that may not see them: a document that is
 * not in a secure context, or a worker.  0, ENOMEM or VM_THROWN.
 */
int
bind_webgpu_hide(
	struct bind_window *window)
{
	const struct surface_interface *entry;
	struct vm_heap *heap;
	vm_value key;
	uint32_t number;
	int deleted;
	int named;
	int shown;
	int error;

	/* A window without WebGPU has nothing to take away. */
	shown = bind_webgpu_shown();
	if (!shown)
		return 0;
	heap = window->realm->heap;

	/* The interfaces of the surface table. */
	for (number = 0U;; number++) {
		entry = bind_surface_entry(number);
		if (entry == NULL)
			break;
		named = bind_webgpu_name(entry->name);
		if (!named)
			continue;
		key = vm_key_from_ascii(heap, entry->name);
		if (key == VM_VALUE_EMPTY)
			return ENOMEM;
		error = vm_object_delete(heap, window->realm->global, key, &deleted);
		if (error != 0)
			return error;
	}

	/* The one made outside the table. */
	key = vm_key_from_ascii(heap, "WGSLLanguageFeatures");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	error = vm_object_delete(heap, window->realm->global, key, &deleted);
	if (error != 0)
		return error;

	/* navigator.gpu. */
	key = vm_key_from_ascii(heap, "gpu");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	error = vm_object_delete(heap, window->prototypes[BIND_NAVIGATOR], key, &deleted);
	if (error != 0)
		return error;

	/* Succeeded: nothing of WebGPU is seen. */
	return 0;
}

/*
 * The GPU object of a window (navigator.gpu), the same each time.  0, ENOMEM
 * or VM_THROWN.
 */
int
bind_webgpu_navigator(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_window *held;
	struct gpu_body *body;
	vm_value made;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* What the window keeps. */
	held = gpu_window_of(bind_window_of(realm));
	if (held == NULL)
		return ENOMEM;

	/* The object made before. */
	if (held->gpu != VM_VALUE_UNDEFINED) {
		*result = held->gpu;
		return 0;
	}

	/* A new one, which the window keeps. */
	status = gpu_body_make(realm, GPU_OBJECT_GPU, NULL, NULL, &body, &made);
	if (status != 0)
		return status;
	held->gpu = made;
	*result = made;

	/* Succeeded: the window's GPU. */
	return 0;
}

/*
 * Takes what the GPU's threads answered to the pages of a heap, and lets go of
 * what the collector found dead; the caller runs the heap's scripts.
 */
void
bind_webgpu_process(
	struct vm_heap *heap)
{
	struct gpu_record *record;
	struct gpu_window *held;
	uint32_t round;
	unsigned windows;
	int error;

	/* Nothing while no window sees WebGPU. */
	windows = portable_atomic_load(&gpu_window_count, PORTABLE_ACQUIRE);
	if (windows == 0U)
		return;

	/* A new round, so each record and window is taken once. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return;
	round = ++gpu_rounds;
	wb_static_mutex_unlock(&webgpu_lock);

	/* The records of the heap, each with the lock let go. */
	for (;;) {
		record = gpu_record_next(heap, round);
		if (record == NULL)
			break;
		gpu_record_process(record);
	}

	/* The tasks of the answers that came. */
	for (;;) {
		held = gpu_window_next(heap, round);
		if (held == NULL)
			break;
		(void)gpu_wait_schedule(held);
	}

	/* The runs that were closed and have ended. */
	webgpu_run_collect(0);
}

/*
 * Waits for the threads of every closed run to end, at the end of the
 * engine's instance: a process that exits while a run's thread still lets go
 * of the GPU may unload the GPU's libraries under it.
 */
void
bind_webgpu_join(
	void)
{
	int opened;

	/* A process that never used the GPU for a page has nothing to wait for. */
	opened = portable_atomic_load(&gpu_runs_opened, PORTABLE_ACQUIRE);
	if (!opened)
		return;

	/* The threads end once the GPU answered what they had queued. */
	webgpu_run_collect(1);
}

/*
 * Tells whether a promise of WebGPU of the page waits.
 */
int
bind_webgpu_busy(
	const struct page *page)
{
	struct gpu_window *held;
	unsigned windows;
	int busy;
	int error;

	/* Nothing while no window sees WebGPU. */
	windows = portable_atomic_load(&gpu_window_count, PORTABLE_ACQUIRE);
	if (windows == 0U)
		return 0;

	/* A wait of any of the page's windows. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return 0;
	busy = 0;
	for (held = gpu_windows; held != NULL && !busy; held = held->next) {
		if (held->host != (const void *)page)
			continue;
		busy = held->pending.count != 0U || held->arrived.count != 0U;
	}
	wb_static_mutex_unlock(&webgpu_lock);

	/* Succeeded: whether there is an answer to wait for. */
	return busy;
}

/*
 * Ends WebGPU for a window that is detached: its objects become husks, its
 * promises wait for ever, and a run no other window uses is closed.  A second
 * call does nothing.
 */
void
bind_webgpu_forget(
	struct bind_window *window)
{
	struct gpu_window *held;
	struct gpu_record *record;
	unsigned windows;
	size_t index;

	/* Nothing while no window sees WebGPU. */
	windows = portable_atomic_load(&gpu_window_count, PORTABLE_ACQUIRE);
	if (windows == 0U)
		return;

	/* Once for each window. */
	held = window->webgpu;
	if (held == NULL || held->forgotten)
		return;
	held->forgotten = 1U;

	/* Its objects become husks, and what their handles held is let go of. */
	gpu_window_husk(held);
	for (index = 0; index < GPU_WINDOW_RECORDS; index++) {
		if (held->records[index] != NULL)
			gpu_record_release_dead(held->records[index]);
	}

	/* Its promises wait for ever. */
	gpu_wait_discard(held);

	/* The runs no other window uses are closed, and the others are told of the releases. */
	for (index = 0; index < GPU_WINDOW_RECORDS; index++) {
		record = held->records[index];
		held->records[index] = NULL;
		if (record == NULL)
			continue;
		record->windows--;
		if (record->windows == 0U)
			gpu_record_close(record);
		else if (record->client != NULL)
			webgpu_client_flush(record->client);
	}
}

/*
 * Ends WebGPU for every window of a page that goes.
 */
void
bind_webgpu_leave(
	void *host)
{
	struct gpu_window *held;
	struct gpu_record *record;
	unsigned windows;
	int error;

	/* Nothing while no window sees WebGPU. */
	windows = portable_atomic_load(&gpu_window_count, PORTABLE_ACQUIRE);
	if (windows == 0U)
		return;

	/* The windows of the page, one at a time with the lock let go. */
	for (;;) {
		error = wb_static_mutex_lock(&webgpu_lock);
		if (error != 0)
			return;
		held = gpu_windows;
		while (held != NULL && (held->host != host || held->forgotten))
			held = held->next;
		wb_static_mutex_unlock(&webgpu_lock);
		if (held == NULL)
			break;
		bind_webgpu_forget(held->window);
	}

	/* A run whose window was freed without being forgotten is closed with the page. */
	for (;;) {
		error = wb_static_mutex_lock(&webgpu_lock);
		if (error != 0)
			return;
		record = gpu_records;
		while (record != NULL && record->host != host)
			record = record->next;
		wb_static_mutex_unlock(&webgpu_lock);
		if (record == NULL)
			return;
		gpu_record_close(record);
	}
}

/*
 * Frees what a window that is freed kept; nothing of the GPU is called, as the
 * window may be freed during a collection.
 */
void
bind_webgpu_release(
	struct bind_window *window)
{
	struct gpu_window *held;
	struct gpu_window **link;
	struct gpu_wait *wait;
	struct gpu_wait *next;
	int error;

	/* A window that never saw WebGPU keeps nothing. */
	held = window->webgpu;
	if (held == NULL)
		return;

	/* Off the process's list. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return;
	link = &gpu_windows;
	while (*link != NULL && *link != held)
		link = &(*link)->next;
	if (*link != NULL) {
		*link = held->next;
		portable_atomic_store(&gpu_window_count, gpu_window_count - 1U, PORTABLE_RELEASE);
	}
	wb_static_mutex_unlock(&webgpu_lock);

	/* The waits of a window that was not forgotten. */
	wait = held->pending.first;
	while (wait != NULL) {
		next = wait->next;
		free(wait);
		wait = next;
	}
	wait = held->arrived.first;
	while (wait != NULL) {
		next = wait->next;
		free(wait->event.text);
		free(wait->event.data);
		free(wait);
		wait = next;
	}
	wait = held->rows.first;
	while (wait != NULL) {
		next = wait->next;
		free(wait);
		wait = next;
	}
	wait = held->aborted.first;
	while (wait != NULL) {
		next = wait->next;
		free(wait->event.text);
		free(wait->event.data);
		free(wait);
		wait = next;
	}

	free(held);
	window->webgpu = NULL;
}

/*
 * Marks what WebGPU keeps of a window.
 */
void
bind_webgpu_trace(
	struct vm_heap *heap,
	struct bind_window *window)
{
	struct gpu_window *held;

	/* A window that sees WebGPU. */
	held = window->webgpu;
	if (held == NULL)
		return;

	/* Its GPU object, the prototype of the features, the tasks' function, its waits and its rows. */
	vm_heap_visit_value(heap, &held->gpu);
	vm_heap_visit_value(heap, &held->language_prototype);
	vm_heap_visit_value(heap, &held->task);
	gpu_wait_trace(heap, held);
}

/*
 * Gives what a window keeps of WebGPU, making it the first time; NULL when
 * memory ran out.
 */
struct gpu_window *
gpu_window_of(
	struct bind_window *window)
{
	struct gpu_window *held;
	int error;

	/* The one it has. */
	if (window->webgpu != NULL)
		return window->webgpu;

	/* A new one with nothing made. */
	held = calloc(1U, sizeof(*held));
	if (held == NULL)
		return NULL;
	held->window = window;
	held->heap = window->realm->heap;
	held->host = window->host.context;
	held->gpu = VM_VALUE_UNDEFINED;
	held->language_prototype = VM_VALUE_UNDEFINED;
	held->task = VM_VALUE_UNDEFINED;
	held->forgotten = window->detached != 0;

	/* Into the process's list. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0) {
		free(held);
		return NULL;
	}
	held->next = gpu_windows;
	gpu_windows = held;
	portable_atomic_store(&gpu_window_count, gpu_window_count + 1U, PORTABLE_RELEASE);
	wb_static_mutex_unlock(&webgpu_lock);

	window->webgpu = held;

	/* Succeeded: the window keeps it. */
	return held;
}

/*
 * Gives the record a window asks an adapter of: the one of its page and
 * origin, or a new one, opened.  *failure is why it has no run (ENOTSUP, EPERM
 * or EBUSY); a stale record is given when no new one may be made.  0 or
 * ENOMEM.
 */
int
gpu_record_of_window(
	struct bind_window *window,
	struct gpu_record **made,
	int *failure)
{
	struct gpu_window *held;
	struct gpu_record *record;
	struct gpu_record *live;
	struct gpu_record *stale;
	char origin[GPU_ORIGIN_ROOM];
	unsigned count;
	int differs;
	int error;

	/* The window's state and origin. */
	*made = NULL;
	*failure = 0;
	held = gpu_window_of(window);
	if (held == NULL)
		return ENOMEM;
	bind_gpu_origin_write(window, origin, sizeof(origin));

	/* The records of this page and origin. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return ENOMEM;
	live = NULL;
	stale = NULL;
	count = 0U;
	for (record = gpu_records; record != NULL; record = record->next) {
		if (record->host != held->host || record->heap != held->heap)
			continue;
		differs = strcmp(record->origin, origin);
		if (differs != 0)
			continue;
		count++;
		if (record->client != NULL && record->client->broken != 0U)
			record->stale = 1U;
		if (record->stale)
			stale = record;
		else
			live = record;
	}
	wb_static_mutex_unlock(&webgpu_lock);

	/* A new one while the page and origin may have one. */
	if (live == NULL && count < GPU_WINDOW_RECORDS) {
		live = gpu_record_new(held, origin);
		if (live == NULL)
			return ENOMEM;
	}
	if (live == NULL) {
		*made = stale;
		return 0;
	}
	gpu_window_use(held, live);

	/* Its run, when it has none yet. */
	if (live->run == NULL) {
		error = gpu_record_open(live, window);
		if (error == ENOMEM)
			return ENOMEM;
		*failure = error;
	}

	/* Succeeded: the record. */
	*made = live;
	return 0;
}

/*
 * Says on the console why a page gets no adapter, once for each record.
 */
void
gpu_record_explain(
	struct bind_window *window,
	struct gpu_record *record,
	const char *line)
{
	/* Once for a record. */
	if (record != NULL) {
		if (record->explained)
			return;
		record->explained = 1U;
	}
	bind_console(window, BIND_CONSOLE_WARN, line);
}

/*
 * Lets go of the handles and the buffers of a record whose bodies are gone.
 */
void
gpu_record_release_dead(
	struct gpu_record *record)
{
	struct webgpu_object *handle;
	struct webgpu_object *next;
	int error;

	/* The dead buffers, whose handles the client releases with them. */
	gpu_buffers_release_dead(record);

	/* Taken off under the lock, as finalizers add to them. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return;
	handle = record->dead;
	record->dead = NULL;
	wb_static_mutex_unlock(&webgpu_lock);

	/* Each released to the device's thread. */
	while (handle != NULL) {
		next = handle->orphan_next;
		handle->orphan_next = NULL;
		webgpu_client_release_object(record->client, handle);
		handle = next;
	}
}

/*
 * Has the page's thread flush what a record's client holds that does not go by
 * itself, once until the flush.
 */
void
gpu_queued(
	struct gpu_record *record)
{
	/* A record already queued has its wake coming. */
	if (record->queued)
		return;
	record->queued = 1U;
	if (record->wake != NULL)
		record->wake(record->host);
}

/* Reads BROWSER_WEBGPU. */
static void
gpu_mode_read(
	void *argument)
{
	const char *asked;
	int differs;

	UNUSED_PARAMETER(argument);

	/* Unset, empty, 0 and anything unknown hide it. */
	asked = getenv("BROWSER_WEBGPU");
	if (asked == NULL)
		return;
	differs = strcmp(asked, "1");
	if (differs == 0)
		gpu_mode = GPU_MODE_SHOWN;
	differs = strcmp(asked, "force");
	if (differs == 0)
		gpu_mode = GPU_MODE_FORCED;
}

/* Makes a record of a page and origin with no run, in the process's list; NULL when memory ran out. */
static struct gpu_record *
gpu_record_new(
	struct gpu_window *held,
	const char *origin)
{
	struct gpu_record *record;
	int error;

	/* The record. */
	record = calloc(1U, sizeof(*record));
	if (record == NULL)
		return NULL;
	record->heap = held->heap;
	record->host = held->host;
	snprintf(record->origin, sizeof(record->origin), "%s", origin);

	/* Its number, and into the list. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0) {
		free(record);
		return NULL;
	}
	record->number = ++gpu_record_numbers;
	record->next = gpu_records;
	gpu_records = record;
	wb_static_mutex_unlock(&webgpu_lock);

	/* Succeeded: the record. */
	return record;
}

/* Notes that a window uses a record; a window has room for every record its origin may have. */
static void
gpu_window_use(
	struct gpu_window *held,
	struct gpu_record *record)
{
	size_t index;

	/* One it has already, or a free place. */
	for (index = 0; index < GPU_WINDOW_RECORDS; index++) {
		if (held->records[index] == record)
			return;
		if (held->records[index] == NULL) {
			held->records[index] = record;
			record->windows++;
			return;
		}
	}
}

/*
 * Opens a record's run of the process's maker of shared images; it may wait a
 * moment for the view's device.  0, ENOMEM, or why there is none.
 */
static int
gpu_record_open(
	struct gpu_record *record,
	struct bind_window *window)
{
	struct webgpu_run_options options;
	struct webgpu_run *run;
	int error;

	/* The GPU of the view. */
	memset(&options, 0, sizeof(options));
	error = gpu_share_process(&options.share);
	if (error != 0)
		return error;

	/* A run of the origin; the sessions of closed runs that ended are given back before a second try. */
	options.origin = record->origin;
	options.force = gpu_mode == GPU_MODE_FORCED;
	error = webgpu_run_open(&options, window->host.thread_wake, window->host.context, &run);
	if (error == EBUSY) {
		webgpu_run_collect(0);
		error = webgpu_run_open(&options, window->host.thread_wake, window->host.context, &run);
	}
	if (error != 0)
		return error;
	record->run = run;
	record->client = webgpu_run_client(run);
	record->wake = window->host.thread_wake;
	portable_atomic_store(&gpu_runs_opened, 1, PORTABLE_RELEASE);

	/* Succeeded: the record takes commands. */
	return 0;
}

/* Closes a record no window uses, and takes it off the list. */
static void
gpu_record_close(
	struct gpu_record *record)
{
	struct gpu_record **link;
	int error;

	/* The buffers' mappings end while their bodies still name them. */
	if (record->run != NULL)
		gpu_buffers_end(record, NULL);

	/* Any body still on its list becomes a husk, so none keeps the record's address. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return;
	while (record->bodies != NULL)
		gpu_body_unlink(record->bodies);
	wb_static_mutex_unlock(&webgpu_lock);

	/* The run ends; its client and everything made in it go with it. */
	if (record->run != NULL) {
		gpu_record_release_dead(record);
		webgpu_run_close(record->run);
	}

	/* Off the list. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return;
	link = &gpu_records;
	while (*link != NULL && *link != record)
		link = &(*link)->next;
	if (*link != NULL)
		*link = record->next;
	wb_static_mutex_unlock(&webgpu_lock);
	free(record);
}

/* Releases what is dead, sends what waits, and takes every answer of a record. */
static void
gpu_record_process(
	struct gpu_record *record)
{
	struct webgpu_event event;
	int taken;

	/* A record without a run has nothing to say. */
	if (record->run == NULL)
		return;

	/* The releases, then what is queued, then the replies. */
	gpu_record_release_dead(record);
	webgpu_client_flush(record->client);
	record->queued = 0U;
	webgpu_run_replies(record->run);

	/* Every event, of a broken client also the ones it makes itself. */
	for (;;) {
		taken = webgpu_client_take(record->client, &event);
		if (taken == 0)
			break;
		gpu_record_deliver(record, &event);
	}
	if (record->client->broken != 0U)
		record->stale = 1U;
}

/*
 * Gives an event to the wait it answers, or to the device it is of, or frees
 * it.  An adapter that fails where one was given before, or on a broken
 * client, makes the record stale, and the request is asked of a new record
 * once.
 */
static void
gpu_record_deliver(
	struct gpu_record *record,
	struct webgpu_event *event)
{
	struct gpu_window *held;
	struct gpu_wait *wait;
	const struct webgpu_capabilities *capabilities;
	int moved;

	/* The wait of the event's promise; one that went has none. */
	wait = NULL;
	held = NULL;
	if (event->kind == WEBGPU_REPLY_LOST)
		gpu_device_lose(record, event);
	if (event->kind == WEBGPU_REPLY_ERROR) {
		gpu_errors_uncaptured(record, event);
		return;
	}
	if (event->kind == WEBGPU_REPLY_ADAPTER || event->kind == WEBGPU_REPLY_DEVICE ||
	    event->kind == WEBGPU_REPLY_MAPPED || event->kind == WEBGPU_REPLY_DONE ||
	    event->kind == WEBGPU_REPLY_SCOPE || event->kind == WEBGPU_REPLY_PIPELINE ||
	    event->kind == WEBGPU_REPLY_INFORMATION)
		wait = gpu_wait_find(record, event->token, &held);
	if (wait == NULL) {
		free(event->text);
		free(event->data);
		return;
	}

	/* Every task but an adapter's reads what its answer says. */
	if (event->kind != WEBGPU_REPLY_ADAPTER) {
		gpu_wait_arrive(held, wait, event);
		return;
	}

	/* An adapter given, or a record that no longer gives one. */
	if (event->error == WEBGPU_ERROR_NONE) {
		capabilities = event->data;
		if ((capabilities->features & WEBGPU_FEATURE_CORE) != 0U)
			record->answered = 1U;
	} else if (record->answered || record->client->broken != 0U) {
		record->stale = 1U;
		if (!wait->retried) {
			moved = gpu_adapter_retry(held, wait);
			if (moved) {
				free(event->text);
				free(event->data);
				return;
			}
		}
	}

	/* Its task settles the promise. */
	gpu_wait_arrive(held, wait, event);
}

/* Gives a record of the heap the round has not taken, marking it taken. */
static struct gpu_record *
gpu_record_next(
	const struct vm_heap *heap,
	uint32_t round)
{
	struct gpu_record *record;
	int error;

	/* The first one of an earlier round. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return NULL;
	record = gpu_records;
	while (record != NULL && (record->heap != heap || record->pass == round))
		record = record->next;
	if (record != NULL)
		record->pass = round;
	wb_static_mutex_unlock(&webgpu_lock);

	/* Succeeded: the record, or NULL when all were taken. */
	return record;
}

/* Gives a window of the heap with answers whose tasks are not asked for, not taken by the round yet. */
static struct gpu_window *
gpu_window_next(
	const struct vm_heap *heap,
	uint32_t round)
{
	struct gpu_window *held;
	int error;

	/* The first one of an earlier round with a task to ask for. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return NULL;
	held = gpu_windows;
	while (held != NULL && (held->heap != heap || held->pass == round || held->arrived.count <= held->scheduled))
		held = held->next;
	if (held != NULL)
		held->pass = round;
	wb_static_mutex_unlock(&webgpu_lock);

	/* Succeeded: the window, or NULL when none is left. */
	return held;
}

/* Makes every object of a window a husk, handing what its handles held to the records' dead lists. */
static void
gpu_window_husk(
	struct gpu_window *held)
{
	struct gpu_record *record;
	struct gpu_body *body;
	struct gpu_body *next;
	struct gpu_body *gpu;
	size_t index;
	int error;

	/* The GPU object asks no more. */
	gpu = gpu_body_of(held->gpu, GPU_OBJECT_GPU);
	if (gpu != NULL)
		gpu->window = NULL;

	/* Its buffers first, whose mappings the client ends outside the lock. */
	for (index = 0; index < GPU_WINDOW_RECORDS; index++) {
		record = held->records[index];
		if (record != NULL && record->run != NULL)
			gpu_buffers_end(record, held->window);
	}

	/* The window's objects of each of its records, and the handles they held. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return;
	for (index = 0; index < GPU_WINDOW_RECORDS; index++) {
		record = held->records[index];
		if (record == NULL)
			continue;
		for (body = record->bodies; body != NULL; body = next) {
			next = body->next;
			if (body->window != held->window)
				continue;
			gpu_body_unlink(body);
			body->window = NULL;
		}
	}
	wb_static_mutex_unlock(&webgpu_lock);
}
