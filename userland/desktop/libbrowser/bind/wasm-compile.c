/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The WebAssembly modules that the windows' scripts wait for while they are
 * compiled on a parse thread (wasm/compile-job.h).
 *
 * The realm's host hook (bind_wasm_later) keeps an entry for each.  A done
 * one wakes its page's thread, whose bind_wasm_process ends it: the Module or
 * the instance is made and the promise settled, and the microtasks run, each
 * entry a task of its own.  A page that goes, or a window that is detached,
 * lets its entries go without a wait; their promises are never settled.
 */

#include "bind/internal.h"
#include "wasm/api.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>

/* The older heap has no WebAssembly: nothing is ever waited for there (at the end of the file). */
#if VM_HEAP_NEW

/*
 * One compiling that a window's script waits for.  It is on the list from the
 * hook until it ends or its page or window goes; its fields but next do not
 * change while it is there.  Only the thread of its page works on it.
 */
struct wasm_waiting {
	struct wasm_waiting *next;
	struct bind_window *window;
	void *host;			/* the page (window->host.context) */
	struct vm_heap *heap;		/* the window's, whose root the entry is */
	struct wasm_compiling *compiling;
	vm_value request;		/* the body that waits (wasm/api-async.c), rooted */
};

/* The entries of every page of the process, newest first; pages on several threads share it, under the lock. */
static struct wasm_waiting *wasm_waitings;
static struct wb_static_mutex wasm_waiting_lock = WB_STATIC_MUTEX_INIT;

static void wasm_waiting_visit(struct vm_visitor *visitor, void *context);
static void wasm_waiting_end(const struct bind_window *window, const void *host);
static struct wasm_waiting *wasm_waiting_take(const void *host, uint64_t last);
static void wasm_waiting_settle(struct wasm_waiting *entry);
static void wasm_waiting_free(struct wasm_waiting *entry);

/*
 * The realm's host hook that takes a module to compile away from the realm's
 * thread: keeps an entry for the window and starts the compiling.  request is
 * the body that waits, a slot.  Returns 0 when compiling is taken, or an errno
 * value and it stays the caller's.
 */
int
bind_wasm_later(
	struct vm_realm *realm,
	struct wasm_compiling *compiling,
	const vm_value *request)
{
	struct bind_window *window;
	struct bind_window *walk;
	struct wasm_waiting *entry;
	void (*wake)(void *host);
	int status;

	/* The window that ends it. */
	window = bind_window_of(realm);
	if (window == NULL)
		return ENOTSUP;

	/* A detached window's promise is never settled: the compiling is taken and let go. */
	if (window->detached) {
		wasm_compiling_drop(compiling);
		return 0;
	}

	/* The entry, which keeps the body. */
	entry = calloc(1U, sizeof(*entry));
	if (entry == NULL)
		return ENOMEM;
	entry->window = window;
	entry->host = window->host.context;
	entry->heap = realm->heap;
	entry->compiling = compiling;
	entry->request = *request;
	status = vm_root_add(entry->heap, wasm_waiting_visit, entry, VM_ROOT_FIXED_ONLY);
	if (status != 0) {
		free(entry);
		return status;
	}

	/* It joins the list; a lock that cannot be had leaves it to the caller. */
	status = wb_static_mutex_lock(&wasm_waiting_lock);
	if (status != 0) {
		vm_root_remove(entry->heap, wasm_waiting_visit, entry);
		free(entry);
		return status;
	}
	entry->next = wasm_waitings;
	wasm_waitings = entry;
	wb_static_mutex_unlock(&wasm_waiting_lock);

	/* A frame's window has no wake of its own: the window of its page above it has, for the same page. */
	wake = NULL;
	for (walk = window; walk != NULL && wake == NULL; walk = bind_window_frame_parent(walk))
		wake = walk->host.thread_wake;

	/* Its end wakes the page's thread. */
	wasm_compiling_start(compiling, wake, entry->host);

	/* Succeeded: the entry has the compiling. */
	return 0;
}

/*
 * Ends the compilings of a page that are done now, in the order they ended;
 * one that ends meanwhile waits for the next call.  Each settles its promise
 * and runs the microtasks, which may run scripts.
 */
void
bind_wasm_process(
	void *host)
{
	struct wasm_waiting *entry;
	uint64_t last;
	uint64_t done;
	int error;

	/* The latest end there is now. */
	error = wb_static_mutex_lock(&wasm_waiting_lock);
	if (error != 0)
		return;
	last = 0U;
	for (entry = wasm_waitings; entry != NULL; entry = entry->next) {
		if (entry->host != host)
			continue;
		done = wasm_compiling_done(entry->compiling);
		if (done > last)
			last = done;
	}
	wb_static_mutex_unlock(&wasm_waiting_lock);

	/* The first ended first; a script of the one before may have taken any of the others off the list. */
	while (last != 0U) {
		entry = wasm_waiting_take(host, last);
		if (entry == NULL)
			break;
		wasm_waiting_settle(entry);
	}
}

/* Tells whether a script of a page waits for a module that compiles. */
int
bind_wasm_busy(
	void *host)
{
	struct wasm_waiting *entry;
	int busy;
	int error;

	/* Looks for one of the page's. */
	error = wb_static_mutex_lock(&wasm_waiting_lock);
	if (error != 0)
		return 0;
	busy = 0;
	for (entry = wasm_waitings; entry != NULL && !busy; entry = entry->next) {
		if (entry->host == host)
			busy = 1;
	}
	wb_static_mutex_unlock(&wasm_waiting_lock);

	/* Reports what the page waits for. */
	return busy;
}

/*
 * Lets go of the compilings of a page that goes, without a wait.
 */
void
bind_wasm_leave(
	void *host)
{
	wasm_waiting_end(NULL, host);
}

/*
 * Lets go of the compilings a window waits for, as it is detached.
 */
void
bind_wasm_forget(
	struct bind_window *window)
{
	wasm_waiting_end(window, NULL);
}

/* Visits the body an entry waits with, which never moves. */
static void
wasm_waiting_visit(
	struct vm_visitor *visitor,
	void *context)
{
	struct wasm_waiting *entry;

	/* The body. */
	entry = context;
	vm_visit_fixed(visitor, vm_value_as_cell(entry->request));
}

/* Lets go of the entries of a window, or of a page, that goes: their compilings end and tell nobody. */
static void
wasm_waiting_end(
	const struct bind_window *window,
	const void *host)
{
	struct wasm_waiting **link;
	struct wasm_waiting *entry;
	struct wasm_waiting *gone;
	int matches;
	int error;

	/* Takes what is named off the list. */
	error = wb_static_mutex_lock(&wasm_waiting_lock);
	if (error != 0)
		return;
	gone = NULL;
	link = &wasm_waitings;
	while (*link != NULL) {
		entry = *link;
		matches = 0;
		if (window != NULL && entry->window == window)
			matches = 1;
		if (host != NULL && entry->host == host)
			matches = 1;
		if (!matches) {
			link = &entry->next;
			continue;
		}
		*link = entry->next;
		entry->next = gone;
		gone = entry;
	}
	wb_static_mutex_unlock(&wasm_waiting_lock);

	/* Frees them with the lock let go, for the heap is asked. */
	while (gone != NULL) {
		entry = gone;
		gone = entry->next;
		vm_root_remove(entry->heap, wasm_waiting_visit, entry);
		wasm_waiting_free(entry);
	}
}

/* Takes off the list the entry of a page whose compiling ended first, not after last; NULL for none. */
static struct wasm_waiting *
wasm_waiting_take(
	const void *host,
	uint64_t last)
{
	struct wasm_waiting **link;
	struct wasm_waiting **first;
	struct wasm_waiting *entry;
	uint64_t done;
	uint64_t earliest;
	int error;

	/* Finds the link to the earliest end. */
	error = wb_static_mutex_lock(&wasm_waiting_lock);
	if (error != 0)
		return NULL;
	first = NULL;
	earliest = 0U;
	for (link = &wasm_waitings; *link != NULL; link = &(*link)->next) {
		if ((*link)->host != host)
			continue;
		done = wasm_compiling_done((*link)->compiling);
		if (done == 0U || done > last)
			continue;
		if (first == NULL || done < earliest) {
			first = link;
			earliest = done;
		}
	}

	/* Takes it off. */
	entry = NULL;
	if (first != NULL) {
		entry = *first;
		*first = entry->next;
	}
	wb_static_mutex_unlock(&wasm_waiting_lock);

	/* Reports what was found. */
	return entry;
}

/* Ends one done compiling, off the list, as a task of its page: settles its promise and runs the microtasks. */
static void
wasm_waiting_settle(
	struct wasm_waiting *entry)
{
	struct bind_window *window;
	struct vm_realm *realm;
	struct vm_heap *heap;
	vm_value request;
	vm_value kept_realm;
	size_t mark;

	/* Keeps in slots the body and the realm, which only the entry keeps now. */
	window = entry->window;
	heap = entry->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &request);
	vm_pin_local(heap, &kept_realm);
	request = entry->request;
	realm = window->realm;
	if (realm->managed)
		vm_keep(&kept_realm, realm);
	vm_root_remove(heap, wasm_waiting_visit, entry);

	/* The Module or the instance, and the promise.  A failure (memory, a script asked to end) leaves it unsettled. */
	(void)wasm_api_compiled(realm, entry->compiling, &request);
	wasm_waiting_free(entry);

	/* The microtasks of the settling, after which the window may be detached. */
	(void)bind_checkpoint(window);

	vm_pin_leave(heap, mark);
}

/* Lets go of the compiling of an entry that is off the list and no root, and frees it. */
static void
wasm_waiting_free(
	struct wasm_waiting *entry)
{
	/* A compiling that runs is freed by its thread. */
	wasm_compiling_drop(entry->compiling);
	free(entry);
}

#else

/* Without WebAssembly there is nothing to end. */
void
bind_wasm_process(
	void *host)
{
	UNUSED_PARAMETER(host);
}

/* Without WebAssembly no script waits. */
int
bind_wasm_busy(
	void *host)
{
	UNUSED_PARAMETER(host);

	/* Nothing is waited for. */
	return 0;
}

/* Without WebAssembly a page that goes has nothing to let go. */
void
bind_wasm_leave(
	void *host)
{
	UNUSED_PARAMETER(host);
}

/* Without WebAssembly a detached window has nothing to let go. */
void
bind_wasm_forget(
	struct bind_window *window)
{
	UNUSED_PARAMETER(window);
}

#endif
