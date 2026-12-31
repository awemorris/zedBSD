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
#include "bind/webgpu-dictionary.h"
#include "userland/desktop/portable.h"
#include "webgpu/client.h"
#include "webgpu/command.h"
#include "webgpu/device.h"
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
	GPU_OBJECT_ADAPTER_INFO,
	GPU_OBJECT_FEATURES,
	GPU_OBJECT_LIMITS,
	GPU_OBJECT_DEVICE,
	GPU_OBJECT_QUEUE,
	GPU_OBJECT_LOST_INFO,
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
	uint64_t tokens;		/* the number of the last device */
	void (*wake)(void *host);	/* has the page's thread run bind_webgpu_process */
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
	/*
	 * What the object gives the same each time, by the kind's enum.  A
	 * device keeps the promise of lost at GPU_OBJECT_LOST_INFO, and its
	 * adapter at GPU_OBJECT_ADAPTER until the request of it is answered.
	 */
	vm_value parts[GPU_BODY_PARTS];
	vm_value label;			/* the string as the page set it */
	void *own;			/* the kind's C values, from malloc; ended by the kind's row */
};

/* The C values of an adapter's body, from malloc. */
struct gpu_adapter {
	struct webgpu_capabilities capabilities;
	uint8_t consumed;		/* a device was made of it */
};

/* The C values of a device's body, from malloc. */
struct gpu_device {
	uint64_t token;			/* the number the replies of its loss and errors name */
	struct webgpu_capabilities capabilities;
	uint8_t lost;			/* the loss is known: lost is settled or about to be */
	uint8_t destroyed;		/* destroy() was called */
	uint8_t reason_destroyed;	/* the loss was of destroy() */
	uint32_t reported;		/* the errors written on the console */
	char message[WEBGPU_ERROR_ROOM];	/* of the loss */
};

/* The C values of a GPUDeviceLostInfo's body, from malloc. */
struct gpu_lost {
	uint8_t destroyed;
	char message[WEBGPU_ERROR_ROOM];
};

/* GPUObjectDescriptorBase, the first member of every descriptor's struct. */
struct gpu_object_descriptor {
	struct gpu_text label;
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
	struct gpu_waits rows;		/* the lost promises the page read, waiting for the loss; no work to wait for */
	size_t scheduled;		/* tasks asked for and not run yet */
	uint32_t pass;			/* the round of bind_webgpu_process that took it last */
	uint8_t forgotten;		/* the window went */
};

/* The rows of GPUObjectDescriptorBase, which every descriptor inherits (webgpu-device.c). */
extern const struct gpu_dictionary gpu_object_dictionary;

/* The lock of the lists, and the counts read without it. */
extern struct wb_static_mutex webgpu_lock;
extern struct gpu_record *gpu_records;
extern struct gpu_window *gpu_windows;
extern unsigned gpu_window_count;

/* webgpu.c: the records of a window. */
int gpu_record_of_window(struct bind_window *window, struct gpu_record **made, int *failure);
void gpu_record_explain(struct bind_window *window, struct gpu_record *record, const char *line);
struct gpu_window *gpu_window_of(struct bind_window *window);
void gpu_record_release_dead(struct gpu_record *record);
void gpu_queued(struct gpu_record *record);

/* webgpu-object.c: the bodies. */
int gpu_body_make(struct vm_realm *realm, enum gpu_object_kind kind, struct gpu_record *record, struct webgpu_object *handle, struct gpu_body **made, vm_value *result);
struct gpu_body *gpu_body_of(vm_value value, enum gpu_object_kind kind);
void gpu_body_move(struct gpu_body *body, struct gpu_record *record);
void gpu_body_unlink(struct gpu_body *body);	/* with the lock held */
struct gpu_body *gpu_device_of(const struct gpu_body *body);
struct gpu_body *gpu_device_find(struct gpu_record *record, uint64_t token);
int gpu_child_make(struct vm_realm *realm, vm_value device, enum gpu_object_kind kind, struct webgpu_object *handle, vm_value label, struct gpu_body **made, vm_value *result);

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
int gpu_wait_row_add(struct vm_realm *realm, vm_value subject, gpu_wait_function *settle, vm_value promise);
void gpu_wait_row_arrive(const struct vm_heap *heap, vm_value subject);
int gpu_reject_dom(struct vm_realm *realm, vm_value promise, const char *name, const char *message);

/* webgpu-device.c: the members of the GPU object, of adapters, devices and queues, and the features of the language. */
int gpu_request_adapter(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_preferred_format(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_language_features(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_adapter_retry(struct gpu_window *held, struct gpu_wait *wait);
int gpu_language_install(struct bind_window *window, struct gpu_window *held);
void gpu_device_lose(struct gpu_record *record, struct webgpu_event *event);
void gpu_buffers_part(struct gpu_record *record, uint64_t token);
int gpu_request_device(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_adapter_features(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_adapter_limits(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_adapter_info(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_device_features(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_device_limits(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_device_adapter_info(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_device_queue(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_device_lost(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_device_destroy(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_device_label(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_device_label_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_queue_label(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_queue_label_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_info_member(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_limit_member(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_lost_member(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_setlike_size(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_setlike_has(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_setlike_for_each(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_setlike_values(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_setlike_entries(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

#endif
