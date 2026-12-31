/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the files of WebGPU's bindings share: the record of an origin's run in
 * a page, the body behind each object, what a window keeps, and the promises
 * that wait for the GPU.
 *
 * A record is per page, heap and origin, and is closed when the last window
 * that used it ends.  A body keeps its record's number, never the record's
 * address, to tell whether another object is of the same run.  The one lock
 * (webgpu_lock) guards the lists of records, windows and bodies; nothing that
 * allocates in the heap, calls a client or looks for the GPU is done while it
 * is held, as a body's finalizer takes it too.
 */

#ifndef KEILAND_BROWSER_BIND_WEBGPU_INTERNAL_H
#define KEILAND_BROWSER_BIND_WEBGPU_INTERNAL_H

#include "bind/webgpu.h"

#include "base/thread.h"
#include "userland/desktop/portable.h"
#include "webgpu/client.h"
#include "webgpu/command.h"
#include "webgpu/format.h"
#include "webgpu/run.h"

#include <stdint.h>

/* The room of an origin's text: a tuple's, or "null#<id>". */
#define GPU_ORIGIN_ROOM		(BIND_ORIGIN_TEXT_MAX + 32)

/* The records a window uses at once: the current one, and one that gives no new adapter. */
#define GPU_WINDOW_RECORDS	2U

/*
 * What a body stands for; it is the place of the interface in the table of
 * names (webgpu-object.c).
 */
enum gpu_object_kind {
	GPU_OBJECT_GPU,
	GPU_OBJECT_LANGUAGE,
	GPU_OBJECT_ADAPTER,
	GPU_OBJECT_KINDS
};

/* The objects a body keeps of its own, one for each kind. */
#define GPU_BODY_PARTS		GPU_OBJECT_KINDS

/* The WebGPU of one origin in one heap: a run and everything the pages made with it. */
struct gpu_record {
	struct gpu_record *next;
	struct webgpu_run *run;		/* NULL until one is opened */
	struct webgpu_client *client;	/* of the run */
	struct vm_heap *heap;
	void *host;			/* the page: the wake's context */
	uint64_t number;		/* never used again in the process */
	char origin[GPU_ORIGIN_ROOM];
	struct gpu_body *bodies;	/* all of them, dead ones taken off */
	struct webgpu_object *dead;	/* handles whose bodies are gone, by orphan_next */
	size_t body_count;
	uint32_t windows;		/* the windows that use it */
	uint32_t pass;			/* the round of bind_webgpu_process that took it last */
	uint8_t answered;		/* it gave an adapter once */
	uint8_t stale;			/* no new adapter comes of it */
	uint8_t queued;			/* commands wait for a flush */
	uint8_t explained;		/* the console was told why it gives no adapter */
};

/* The body behind an object of WebGPU. */
struct gpu_body {
	struct vm_cell cell;
	vm_value native_object;
	enum gpu_object_kind kind;
	struct gpu_record *record;	/* NULL for one without a run, and for a husk; under the lock */
	uint64_t record_number;
	struct bind_window *window;	/* NULL once the window went */
	struct gpu_body *next, *previous;
	struct webgpu_object *handle;	/* the page's hold; NULL makes the object a husk */
	vm_value device;		/* the GPUDevice it is of, or undefined */
	vm_value parts[GPU_BODY_PARTS];	/* the objects of the same kind each time, by the kind's enum */
	vm_value label;			/* the string as the page set it */
	void *own;			/* the kind's C values, from malloc; ended by the kind's row */
};

/*
 * Settles a promise by the answer of the GPU, in a task.  event is NULL for a
 * promise that needs none; subject is what the wait was made with.
 */
typedef int gpu_wait_function(struct vm_realm *realm, struct webgpu_event *event, vm_value subject, vm_value promise);

/* One promise that waits for an answer, or for its task. */
struct gpu_wait {
	struct gpu_wait *next;
	struct gpu_record *record;	/* NULL once no answer is to come */
	uint64_t number;		/* the client's number of the promise */
	gpu_wait_function *settle;
	vm_value promise;
	vm_value subject;
	struct webgpu_event event;	/* the answer; its text and data are the wait's */
	uint8_t has_event;
	uint8_t retried;		/* it was asked of a second run already */
};

/* The waits of a list, in the order they are settled. */
struct gpu_waits {
	struct gpu_wait *first;
	struct gpu_wait *last;
	size_t count;
};

/* What a window that sees WebGPU keeps; freed with the window. */
struct gpu_window {
	struct gpu_window *next;	/* in the process's list, under the lock */
	struct bind_window *window;
	struct vm_heap *heap;
	void *host;			/* the page */
	vm_value gpu;			/* navigator.gpu, or undefined */
	vm_value language_prototype;	/* WGSLLanguageFeatures.prototype */
	vm_value task;			/* the function each wait's task calls, or undefined */
	struct gpu_record *records[GPU_WINDOW_RECORDS];
	struct gpu_waits pending;	/* for an answer */
	struct gpu_waits arrived;	/* for their tasks */
	size_t scheduled;		/* tasks asked for and not run yet */
	uint32_t pass;			/* the round of bind_webgpu_process that took it last */
	uint8_t forgotten;		/* the window went */
};

/* The lock of the lists, and the counts read without it. */
extern struct wb_static_mutex webgpu_lock;
extern struct gpu_record *gpu_records;
extern struct gpu_window *gpu_windows;
extern unsigned gpu_window_count;

/* webgpu.c: the records of a window. */
int gpu_record_of_window(struct bind_window *window, struct gpu_record **made, int *failure);
void gpu_record_explain(struct bind_window *window, struct gpu_record *record, const char *line);
struct gpu_window *gpu_window_of(struct bind_window *window);

/* webgpu-object.c: the bodies. */
int gpu_body_make(struct vm_realm *realm, enum gpu_object_kind kind, struct gpu_record *record, struct webgpu_object *handle, struct gpu_body **made, vm_value *result);
struct gpu_body *gpu_body_of(vm_value value, enum gpu_object_kind kind);
void gpu_body_move(struct gpu_body *body, struct gpu_record *record);
void gpu_body_unlink(struct gpu_body *body);	/* with the lock held */

/* webgpu-wait.c: the promises and their tasks. */
int gpu_wait_add(struct vm_realm *realm, struct gpu_record *record, uint64_t number, vm_value subject, gpu_wait_function *settle, vm_value *promise);
int gpu_wait_cancel(struct bind_window *window, struct gpu_record *record, uint64_t number, vm_value *promise);
int gpu_rejected(struct vm_realm *realm, vm_value reason, vm_value *promise);
int gpu_rejected_thrown(struct vm_realm *realm, int status, vm_value *promise);
struct gpu_wait *gpu_wait_find(struct gpu_record *record, uint64_t number, struct gpu_window **owner);
void gpu_wait_arrive(struct gpu_window *held, struct gpu_wait *wait, struct webgpu_event *event);
int gpu_wait_schedule(struct gpu_window *held);
void gpu_wait_discard(struct gpu_window *held);
void gpu_wait_trace(struct vm_heap *heap, struct gpu_window *held);

/* webgpu-device.c: the GPU object's members, the adapter and the features of the language. */
int gpu_request_adapter(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_preferred_format(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_language_features(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_adapter_retry(struct gpu_window *held, struct gpu_wait *wait);
int gpu_language_install(struct bind_window *window, struct gpu_window *held);

#endif
