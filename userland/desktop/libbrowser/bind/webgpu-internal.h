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
#include "webgpu/texture.h"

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
	GPU_OBJECT_BUFFER,
	GPU_OBJECT_ERROR,
	GPU_OBJECT_SHADER_MODULE,
	GPU_OBJECT_COMPILATION_INFO,
	GPU_OBJECT_COMPILATION_MESSAGE,
	GPU_OBJECT_GROUP_LAYOUT,
	GPU_OBJECT_PIPELINE_LAYOUT,
	GPU_OBJECT_GROUP,
	GPU_OBJECT_COMPUTE_PIPELINE,
	GPU_OBJECT_ENCODER,
	GPU_OBJECT_COMPUTE_PASS,
	GPU_OBJECT_COMMANDS,
	GPU_OBJECT_TEXTURE,
	GPU_OBJECT_VIEW,
	GPU_OBJECT_KINDS
};

/* The objects a body keeps of its own, one for each kind. */
#define GPU_BODY_PARTS		GPU_OBJECT_KINDS

/* The most ranges one buffer gives out at once, and the most promises a window waits for. */
#define GPU_RANGES_MOST		65536U
#define GPU_WAITS_MOST		65536U

/* The most errors of one device written on the console, and the most bytes of one such line. */
#define GPU_ERRORS_SHOWN	32U
#define GPU_ERROR_LINE_MOST	1024U

/* Memory of an ended mapping that could not wait for the end of the round; from malloc. */
struct gpu_kept {
	struct gpu_kept *next;
	void *memory;
	size_t bytes;
};

/*
 * The page's side of a buffer: what the client knows of it, and what its
 * ranges still need once the object is gone.  From malloc; it goes when
 * it is released and no range is alive.
 */
struct gpu_buffer {
	struct webgpu_client_buffer client;	/* linked in the client while the body lives */
	struct gpu_buffer *dead_next;
	struct vm_heap *heap;		/* told of the memory, and takes it at the end of a round */
	size_t ranges;			/* the ArrayBuffers whose cells are alive; under the lock */
	struct gpu_kept *kept;		/* the memory of ended mappings that native code may still name; freed when no range is alive */
	uint64_t map;			/* the number of the wait of a mapAsync, or 0 */
	size_t given;			/* the ArrayBuffers of the present mapping, which the body keeps */
	uint8_t body_gone;		/* the object is dead, and this is or was on the dead list */
	uint8_t released;		/* it is out of the client and of every list; under the lock */
	uint8_t told;			/* the page was told of the mapping: getMappedRange may be used */
	size_t external;		/* bind_external_tell */
};

/* The C values of a buffer's body, from malloc: what a husk still answers, and the page's side while it has one. */
struct gpu_buffer_values {
	uint64_t size;
	uint32_t usage;
	struct gpu_buffer *state;	/* NULL once released or on the dead list */
};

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
	struct gpu_buffer *dead_buffers;	/* buffers whose bodies are gone, by dead_next */
	size_t body_count;
	uint32_t windows;		/* the windows that use it */
	uint32_t pass;			/* the round of bind_webgpu_process that took it last */
	uint64_t tokens;		/* the number of the last device */
	void (*wake)(void *host);	/* has the page's thread run bind_webgpu_process */
	uint8_t answered;		/* it gave an adapter once */
	uint8_t stale;			/* no new adapter comes of it */
	uint8_t queued;			/* commands wait for a flush */
	uint8_t explained;		/* the console was told why it gives no adapter */
	uint32_t reported;		/* the errors written for devices whose objects went */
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

/* The C values of a texture's body, from malloc: what the page asked for, which its getters answer. */
struct gpu_texture_own {
	struct webgpu_texture_shape shape;	/* as the page asked; view_formats NULL */
	enum webgpu_view_dimension bound_as;	/* textureBindingViewDimension; DEFAULT for none */
	uint8_t expired;			/* a canvas's or a video's, whose time is over */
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
	uint64_t record_number;		/* of the record it was asked of, 0 for none */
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
	struct gpu_waits aborted;	/* the maps unmap or destroy cancelled, whose promises are not rejected yet */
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
int gpu_body_make_of(struct vm_realm *realm, enum gpu_object_kind kind, vm_value prototype, struct gpu_record *record, struct webgpu_object *handle, struct gpu_body **made, vm_value *result);
struct gpu_body *gpu_body_of(vm_value value, enum gpu_object_kind kind);
void gpu_body_move(struct gpu_body *body, struct gpu_record *record);
void gpu_body_unlink(struct gpu_body *body);	/* with the lock held */
struct gpu_body *gpu_device_of(const struct gpu_body *body);
struct gpu_body *gpu_device_find(struct gpu_record *record, uint64_t token);
int gpu_child_make(struct vm_realm *realm, vm_value device, enum gpu_object_kind kind, struct webgpu_object *handle, vm_value label, struct gpu_body **made, vm_value *result);

/* webgpu-wait.c: the promises and their tasks. */
int gpu_wait_add(struct vm_realm *realm, struct gpu_record *record, uint64_t number, vm_value subject, gpu_wait_function *settle, vm_value *promise);
int gpu_wait_abort(struct gpu_window *held, struct gpu_record *record, uint64_t number);
int gpu_wait_reject_aborted(struct gpu_window *held);
int gpu_wait_full(const struct gpu_window *held);
int gpu_rejected(struct vm_realm *realm, vm_value reason, vm_value *promise);
int gpu_rejected_thrown(struct vm_realm *realm, int status, vm_value *promise);
struct gpu_wait *gpu_wait_find(struct gpu_record *record, uint64_t number, struct gpu_window **owner);
void gpu_wait_arrive(struct gpu_window *held, struct gpu_wait *wait, struct webgpu_event *event);
int gpu_wait_schedule(struct gpu_window *held);
void gpu_wait_discard(struct gpu_window *held);
void gpu_wait_trace(struct vm_heap *heap, struct gpu_window *held);
int gpu_wait_row_add(struct vm_realm *realm, vm_value subject, gpu_wait_function *settle, vm_value promise);
void gpu_wait_row_arrive(const struct vm_heap *heap, vm_value subject);
int gpu_wait_post(struct gpu_window *held, vm_value subject, gpu_wait_function *settle, struct webgpu_event *event);
int gpu_reject_dom(struct vm_realm *realm, vm_value promise, const char *name, const char *message);

/* webgpu-device.c: the members of the GPU object, of adapters, devices and queues, and the features of the language. */
int gpu_request_adapter(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_preferred_format(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_language_features(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_adapter_retry(struct gpu_window *held, struct gpu_wait *wait);
int gpu_language_install(struct bind_window *window, struct gpu_window *held);
void gpu_device_lose(struct gpu_record *record, struct webgpu_event *event);
int gpu_callee_member(struct vm_realm *realm, const char **name);
int gpu_text_string(struct vm_realm *realm, const char *bytes, size_t length, vm_value *result);
int gpu_label_of(struct vm_realm *realm, vm_value this_value, enum gpu_object_kind kind, vm_value *result);
int gpu_label_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, enum gpu_object_kind kind);
int gpu_buffer_label(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_buffer_label_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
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

/* webgpu-value.c: the values that are a sequence or a dictionary; custom functions of a dictionary's rows and of arguments. */
int gpu_read_extent(struct gpu_reading *reading, vm_value value, void *place);		/* struct webgpu_extent */
int gpu_read_origin(struct gpu_reading *reading, vm_value value, void *place);		/* struct webgpu_extent: x, y, z; what is left out is 0 */
int gpu_read_origin2(struct gpu_reading *reading, vm_value value, void *place);		/* the same, of two at the most */
int gpu_read_color(struct gpu_reading *reading, vm_value value, void *place);		/* double[4]: a sequence of exactly 4, or r, g, b and a */
int gpu_read_format(struct gpu_reading *reading, vm_value value, void *place);		/* uint32_t */

/* webgpu-texture.c: textures and their views. */
int gpu_create_texture(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_create_view(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_texture_destroy(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_texture_member(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* Makes the page's object of a texture whose handle may be NULL (a husk). */
int gpu_texture_object(struct vm_realm *realm, vm_value device, struct webgpu_object *handle, const struct gpu_texture_own *own, vm_value label, struct gpu_body **made, vm_value *result);

/* webgpu-error.c: the errors, their scopes, and the events of those no scope caught. */
int gpu_error_make(struct vm_realm *realm, enum webgpu_error error, const char *text, vm_value *result);
int gpu_error_message(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_push_error_scope(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_pop_error_scope(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_uncaptured_handler(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_uncaptured_handler_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* Takes an ERROR reply of a record, and its text. */
void gpu_errors_uncaptured(struct gpu_record *record, struct webgpu_event *event);

/* webgpu-pipeline.c: shader modules, layouts, bind groups and compute pipelines. */

/* Makes the object a create operation reads a descriptor for. */
typedef int gpu_make_function(struct vm_realm *realm, struct gpu_reading *reading, vm_value device, const void *request, vm_value *result);

/* Reads the descriptor of a create operation of a device, and makes its object. */
int gpu_create(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, const char *function, const struct gpu_dictionary *dictionary, void *request, gpu_make_function *make, vm_value *result);
/* The device's body when commands of it may be queued; NULL for a husk. */
struct gpu_body *gpu_live_device(vm_value device);
/* The handle of an object a reading kept, for a command of the device's run; *husk is set for one with none. */
int gpu_taken(struct gpu_reading *reading, uint32_t number, enum gpu_object_kind kind, const struct gpu_body *device, struct webgpu_object **handle, int *husk);
/* Keeps an object of a kind of a reading and writes its number. */
int gpu_keep_object(struct gpu_reading *reading, vm_value value, enum gpu_object_kind kind, const char *problem, void *place);
/* The kind of the interface the running label accessor or debug operation was made for. */
int gpu_callee_kind(struct vm_realm *realm, enum gpu_object_kind *kind);
int gpu_create_shader_module(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_create_bind_group_layout(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_create_pipeline_layout(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_create_bind_group(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_create_compute_pipeline(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_create_compute_pipeline_async(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_compilation_info(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_info_messages(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_message_member(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_get_bind_group_layout(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_made_label(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_made_label_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* webgpu-encoder.c: command encoders, compute passes, command buffers and submit. */
int gpu_create_command_encoder(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_encoder_begin_compute_pass(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_encoder_copy_buffer(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_encoder_clear_buffer(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_encoder_finish(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_pass_set_pipeline(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_pass_set_bind_group(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_pass_dispatch(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_pass_dispatch_indirect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_pass_end(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_recorder_debug(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_queue_submit_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* webgpu-buffer.c: buffers, the queue's writes and its work's end. */
/* Takes away the memory of every buffer of a device before the client unmaps them, and detaches what was given. */
void gpu_buffers_part(struct gpu_record *record, uint64_t token);
/* Releases every buffer of a record that a window made (NULL: any), before the window or the record goes. */
void gpu_buffers_end(struct gpu_record *record, const struct bind_window *window);
/* Releases the buffers whose bodies are gone. */
void gpu_buffers_release_dead(struct gpu_record *record);
int gpu_create_buffer(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_buffer_member(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_buffer_map_async(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_buffer_mapped_range(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_buffer_unmap(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_buffer_destroy(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_queue_write_buffer_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int gpu_queue_work_done(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

#endif
