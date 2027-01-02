/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of libkeiland's kl_window_set_cursor and libwayland's
 * wp_cursor_shape_manager_v1 / wp_cursor_shape_device_v1 client protocol.
 *
 * A fake compositor on the other end of a Unix socket pair reads and parses
 * raw Wayland wire messages, records every cursor-shape and pointer-lifecycle
 * request, and drives wl_seat capabilities, pointer enter/leave, and button
 * events.  The real libkeiland window.c and libwayland client library run on
 * the client end.
 */

#include "window.h"
#include "userland/desktop/libwayland/cursor-shape-v1-client-protocol.h"

#include <wayland/tablet-unstable-v2-client-protocol.h>

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* Maximum object IDs tracked, maximum wire records kept, and max request bytes. */
#define FAKE_IDS_MAX		256U
#define FAKE_RECORDS_MAX	128U
#define FAKE_REQUEST_MAX	512U

/* Global numeric names announced by the fake compositor. */
#define GLOBAL_COMPOSITOR	1U
#define GLOBAL_XDG_WM_BASE	2U
#define GLOBAL_SHM		3U
#define GLOBAL_SEAT		4U
#define GLOBAL_CURSOR_SHAPE	5U

/* Wire opcodes of core, xdg-shell, and cursor-shape requests/events. */
#define DISPLAY_SYNC		0U
#define DISPLAY_GET_REGISTRY	1U
#define DISPLAY_DELETE_ID	1U
#define REGISTRY_BIND		0U
#define REGISTRY_GLOBAL		0U
#define COMPOSITOR_CREATE_SURF	0U
#define WM_BASE_GET_XDG_SURF	2U
#define XDG_SURF_GET_TOPLEVEL	1U
#define XDG_SURF_CONFIGURE	0U
#define XDG_TOPLEVEL_CONFIGURE	0U
#define SEAT_GET_POINTER	0U
#define SEAT_CAPABILITIES	0U
#define POINTER_RELEASE		1U
#define POINTER_ENTER		0U
#define POINTER_LEAVE		1U
#define POINTER_BUTTON		3U

/* What kind of Wayland object each client-allocated ID represents. */
enum fake_object_kind {
	OBJ_NONE = 0,
	OBJ_DISPLAY,
	OBJ_REGISTRY,
	OBJ_COMPOSITOR,
	OBJ_SURFACE,
	OBJ_SHM,
	OBJ_WM_BASE,
	OBJ_XDG_SURFACE,
	OBJ_XDG_TOPLEVEL,
	OBJ_SEAT,
	OBJ_POINTER,
	OBJ_CURSOR_MANAGER,
	OBJ_CURSOR_DEVICE
};

/* Which wire request a recorded entry describes. */
enum wire_record_kind {
	REC_SEAT_GET_POINTER = 1,
	REC_POINTER_RELEASE,
	REC_CURSOR_GET_POINTER,
	REC_CURSOR_GET_TABLET_TOOL,
	REC_CURSOR_MANAGER_DESTROY,
	REC_CURSOR_SET_SHAPE,
	REC_CURSOR_DEVICE_DESTROY
};

/*
 * One cursor-shape or pointer-lifecycle request decoded from the raw Wayland
 * wire bytes sent by the client.
 */
struct wire_record {
	enum wire_record_kind kind;
	uint32_t object_id;
	uint32_t opcode;
	uint32_t size;
	uint32_t arg0;
	uint32_t arg1;
};

/*
 * The fake compositor serving one test connection on a background thread.
 *
 * lock serializes writes to the client socket and reads/writes of the record
 * log and current object IDs between the server thread and the test thread.
 */
struct fake_compositor {
	int fd;
	int announce_cursor_shape;
	uint32_t initial_caps;
	enum fake_object_kind objects[FAKE_IDS_MAX];
	uint32_t seat_id;
	uint32_t surface_id;
	uint32_t pointer_id;
	uint32_t manager_id;
	uint32_t device_id;
	struct wire_record records[FAKE_RECORDS_MAX];
	unsigned record_count;
	unsigned wire_errors;
	pthread_t thread;
	pthread_mutex_t lock;
};

/* Counts of executed checks and failed checks across all test cases. */
static unsigned checks;
static unsigned failures;

static void check(int condition, const char *what);
static void fake_write(struct fake_compositor *comp, uint32_t object, uint32_t opcode, const void *payload, size_t size);
static void fake_announce(struct fake_compositor *comp, uint32_t registry, uint32_t name, const char *interface, uint32_t version);
static void fake_record(struct fake_compositor *comp, enum wire_record_kind kind, uint32_t object_id, uint32_t opcode, uint32_t size, uint32_t arg0, uint32_t arg1);
static void fake_send_configure(struct fake_compositor *comp, uint32_t xdg_surface, uint32_t toplevel);
static void fake_handle_request(struct fake_compositor *comp, uint32_t object, uint32_t opcode, const unsigned char *bytes, size_t size);
static int fake_read_exact(int fd, void *buffer, size_t size);
static void *fake_thread_main(void *data);
static int fake_start(struct fake_compositor *comp, int announce_cursor_shape, uint32_t initial_caps);
static void fake_stop(struct fake_compositor *comp);
static struct kl_window *fake_open_window(struct fake_compositor *comp, int announce_cursor_shape, uint32_t initial_caps);
static void fake_sync(struct wl_display *display);
static void fake_exchange(struct wl_display *display);
static unsigned fake_record_count(struct fake_compositor *comp);
static struct wire_record fake_record_at(struct fake_compositor *comp, unsigned index);
static void fake_clear_records(struct fake_compositor *comp);
static uint32_t fake_surface_id(struct fake_compositor *comp);
static uint32_t fake_pointer_id(struct fake_compositor *comp);
static void fake_send_capabilities(struct fake_compositor *comp, uint32_t caps);
static void fake_send_enter(struct fake_compositor *comp, uint32_t serial, uint32_t surface_id, int32_t x, int32_t y);
static void fake_send_leave(struct fake_compositor *comp, uint32_t serial, uint32_t surface_id);
static void fake_send_button(struct fake_compositor *comp, uint32_t serial, uint32_t time, uint32_t button, uint32_t state);
static void case_band_enter_leave(void);
static void case_drag_outside_and_button_serial(void);
static void case_before_enter(void);
static void case_other_window_and_return(void);
static void case_no_protocol_and_no_pointer(void);
static void case_pointer_recreate(void);
static void case_after_close(void);
static void case_tablet_tool_wire(void);

/*
 * Stubs for libkeiland subsystems linked outside this test (presenters,
 * clipboard, editing, text input, tablet, desktop, declarative menus).
 */
void keiui_declare_window_init(struct kl_window *window) { (void)window; }
void keiui_declare_window_close(struct kl_window *window) { (void)window; }
void keiui_clipboard_bind(struct kl_window *window, struct wl_registry *registry, uint32_t name, uint32_t version) { (void)window; (void)registry; (void)name; (void)version; }
void keiui_clipboard_start(struct kl_window *window) { (void)window; }
void keiui_clipboard_close(struct kl_window *window) { (void)window; }
unsigned keiui_clipboard_fds(struct kl_window *window, struct pollfd *fds, unsigned room) { (void)window; (void)fds; (void)room; return 0U; }
int keiui_clipboard_wait(const struct kl_window *window, int timeout_ms) { (void)window; return timeout_ms; }
void keiui_clipboard_step(struct kl_window *window) { (void)window; }
void keiui_primary_bind(struct kl_window *window, struct wl_registry *registry, uint32_t name) { (void)window; (void)registry; (void)name; }
void keiui_primary_start(struct kl_window *window) { (void)window; }
void keiui_primary_close(struct kl_window *window) { (void)window; }
void keiui_text_input_bind(struct kl_window *window, struct wl_registry *registry, uint32_t name) { (void)window; (void)registry; (void)name; }
void keiui_text_input_start(struct kl_window *window) { (void)window; }
void keiui_text_input_close(struct kl_window *window) { (void)window; }
void keiui_text_mode_told(void *data, uint32_t mode) { (void)data; (void)mode; }
void keiui_tablet_bind(struct kl_window *window, struct wl_registry *registry, uint32_t name) { (void)window; (void)registry; (void)name; }
void keiui_tablet_close(struct kl_window *window) { (void)window; }
void keiui_edit_start(struct kl_window *window) { (void)window; }
void keiui_edit_update(struct kl_window *window) { (void)window; }
void keiui_edit_key(struct kl_window *window, struct kl_window_event *event) { (void)window; (void)event; }
void keiui_edit_close(struct kl_window *window) { (void)window; }
size_t keiui_text_cut(const char *text, size_t *cursor, char *part, size_t size, size_t *part_length) { *cursor = 0; (void)snprintf(part, size, "%s", text); *part_length = strlen(part); return 0; }
void keiui_shm_close(struct kl_window *window) { (void)window; }
int keiui_shm_present(struct kl_window *window, const uint32_t *pixels, size_t stride) { (void)window; (void)pixels; (void)stride; return 0; }
VkResult keiui_present_open(struct keiui_present *present, struct kl_window *window) { (void)present; (void)window; return VK_ERROR_INITIALIZATION_FAILED; }
VkResult keiui_present_resize(struct keiui_present *present, uint32_t width, uint32_t height) { (void)present; (void)width; (void)height; return VK_ERROR_INITIALIZATION_FAILED; }
VkResult keiui_present_frame(struct keiui_present *present, const uint32_t *pixels, size_t stride, const struct kl_rect *parts, unsigned count) { (void)present; (void)pixels; (void)stride; (void)parts; (void)count; return VK_ERROR_INITIALIZATION_FAILED; }
void keiui_present_close(struct keiui_present *present) { (void)present; }
int keiui_present_lost(struct keiui_present *present) { (void)present; return 0; }
struct kl_window_event *keiui_app_push(struct kl_app *app, struct kl_window *window) { (void)app; (void)window; return NULL; }
void keiui_app_forget(struct kl_app *app, struct kl_window *window) { (void)app; (void)window; }
void keiui_app_forget_paste(struct kl_app *app, const struct kl_window *window, int32_t number) { (void)app; (void)window; (void)number; }
int keiui_app_post_event(struct kl_app *app, const struct kl_app_event *event) { (void)app; (void)event; return ENOTSUP; }
struct kl_keyboard_inset *kl_keyboard_inset_create(struct wl_display *display, struct xdg_toplevel *toplevel, kl_keyboard_inset_fn callback, void *data) { (void)display; (void)toplevel; (void)callback; (void)data; return NULL; }
void kl_keyboard_inset_destroy(struct kl_keyboard_inset *inset) { (void)inset; }
struct kl_input_mode *kl_input_mode_create(struct wl_display *display, struct zwp_text_input_v3 *text_input, kl_input_mode_fn callback, void *data) { (void)display; (void)text_input; (void)callback; (void)data; return NULL; }
void kl_input_mode_destroy(struct kl_input_mode *mode) { (void)mode; }
struct kl_desktop *kl_desktop_create(struct wl_display *display, struct wl_surface *surface, const char *token, const struct kl_desktop_listener *listener, void *data) { (void)display; (void)surface; (void)token; (void)listener; (void)data; errno = ENOTSUP; return NULL; }
void kl_desktop_ack(struct kl_desktop *desktop, uint32_t serial) { (void)desktop; (void)serial; }
void kl_desktop_destroy(struct kl_desktop *desktop) { (void)desktop; }
void keiui_desktop_frame(struct kl_desktop *desktop, const uint32_t *pixels, size_t stride, uint32_t width, uint32_t height, const struct kl_rect *parts, unsigned count) { (void)desktop; (void)pixels; (void)stride; (void)width; (void)height; (void)parts; (void)count; }
void keiui_ui_inset_note(uint32_t width, uint32_t height, int right, int bottom, unsigned reason, const int32_t *cursor) { (void)width; (void)height; (void)right; (void)bottom; (void)reason; (void)cursor; }
int keiui_lock_open(struct keiui_lock *lock) { (void)lock; return 0; }
void keiui_lock_close(struct keiui_lock *lock) { (void)lock; }
void keiui_lock_take(struct keiui_lock *lock) { (void)lock; }
void keiui_lock_give(struct keiui_lock *lock) { (void)lock; }
struct keiui_trace_frame *keiui_trace_open(struct keiui_trace *trace, uint64_t now_us) { (void)trace; (void)now_us; return NULL; }
void keiui_trace_input(struct keiui_trace *trace, uint64_t arrival_us, int merged) { (void)trace; (void)arrival_us; (void)merged; }
void keiui_trace_stamp(struct keiui_trace *trace, uint64_t time_us) { (void)trace; (void)time_us; }
void keiui_trace_answer(struct keiui_trace *trace, int wait_ms, uint64_t now_us, double x, double y) { (void)trace; (void)wait_ms; (void)now_us; (void)x; (void)y; }
void keiui_trace_shown(struct keiui_trace *trace, struct keiui_trace_frame *frame, const struct keiui_present_stamps *stamps, const struct kl_rect *parts, unsigned count, uint64_t area, int error, uint64_t now_us) { (void)trace; (void)frame; (void)stamps; (void)parts; (void)count; (void)area; (void)error; (void)now_us; }
void keiui_trace_done(struct keiui_trace_frame *frame, uint64_t now_us, uint32_t compositor_ms) { (void)frame; (void)now_us; (void)compositor_ms; }
void keiui_trace_flush(struct keiui_trace *trace) { (void)trace; }

/*
 * Runs every cursor-shape host test case and reports the verdict.
 */
int
main(void)
{
	/* Runs all cursor lifecycle and wire-format test scenarios. */
	case_band_enter_leave();
	case_drag_outside_and_button_serial();
	case_before_enter();
	case_other_window_and_return();
	case_no_protocol_and_no_pointer();
	case_pointer_recreate();
	case_after_close();
	case_tablet_tool_wire();

	/* Reports any failures and exits non-zero if any check failed. */
	if (failures != 0U) {
		printf("keiland-cursor-host-test: FAIL (%u of %u checks)\n", failures, checks);
		return 1;
	}

	/* Succeeded: all wire and state checks passed. */
	printf("keiland-cursor-host-test: PASS (%u checks)\n", checks);
	return 0;
}

/* Counts one check and prints its label when it fails. */
static void
check(
	int condition,
	const char *what)
{
	/* Counts every check evaluated. */
	checks++;
	if (condition != 0)
		return;

	/* Records and reports the failing assertion. */
	failures++;
	printf("FAIL: %s\n", what);
}

/* Writes one complete Wayland event packet to the client socket. */
static void
fake_write(
	struct fake_compositor *comp,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	unsigned char packet[FAKE_REQUEST_MAX];
	uint32_t header[2];
	ssize_t written;

	/* Packs the standard 8-byte header followed by the payload. */
	header[0] = object;
	header[1] = (uint32_t)((size + 8U) << 16) | opcode;
	memcpy(packet, header, sizeof(header));
	if (size != 0U)
		memcpy(packet + 8, payload, size);

	/* Writes the complete message in one system call. */
	written = write(comp->fd, packet, size + 8U);
	if (written != (ssize_t)(size + 8U))
		comp->wire_errors++;
}

/* Announces one wl_registry.global event with padded interface string. */
static void
fake_announce(
	struct fake_compositor *comp,
	uint32_t registry,
	uint32_t name,
	const char *interface,
	uint32_t version)
{
	unsigned char payload[128];
	uint32_t length;
	size_t aligned;

	/* Encodes name, string length, NUL-terminated string, padding, and version. */
	memset(payload, 0, sizeof(payload));
	length = (uint32_t)strlen(interface) + 1U;
	aligned = ((size_t)length + 3U) & ~(size_t)3U;
	memcpy(payload, &name, 4U);
	memcpy(payload + 4U, &length, 4U);
	memcpy(payload + 8U, interface, length);
	memcpy(payload + 8U + aligned, &version, 4U);
	fake_write(comp, registry, REGISTRY_GLOBAL, payload, 12U + aligned);
}

/* Appends one decoded wire request to the compositor's log (caller holds lock). */
static void
fake_record(
	struct fake_compositor *comp,
	enum wire_record_kind kind,
	uint32_t object_id,
	uint32_t opcode,
	uint32_t size,
	uint32_t arg0,
	uint32_t arg1)
{
	struct wire_record *entry;

	/* Stores the entry while the log has space. */
	if (comp->record_count >= FAKE_RECORDS_MAX)
		return;

	entry = &comp->records[comp->record_count];
	entry->kind = kind;
	entry->object_id = object_id;
	entry->opcode = opcode;
	entry->size = size;
	entry->arg0 = arg0;
	entry->arg1 = arg1;
	comp->record_count++;
}

/* Emits an initial xdg_toplevel.configure and xdg_surface.configure pair. */
static void
fake_send_configure(
	struct fake_compositor *comp,
	uint32_t xdg_surface,
	uint32_t toplevel)
{
	uint32_t toplevel_words[3];
	uint32_t serial;

	/* Sends size 800x600 with an empty state array, then surface configure. */
	toplevel_words[0] = 800U;
	toplevel_words[1] = 600U;
	toplevel_words[2] = 0U;
	fake_write(comp, toplevel, XDG_TOPLEVEL_CONFIGURE, toplevel_words, sizeof(toplevel_words));

	/* Sends the surface configure with a fixed initial serial. */
	serial = 1U;
	fake_write(comp, xdg_surface, XDG_SURF_CONFIGURE, &serial, sizeof(serial));
}

/* Handles one client Wayland request decoded from the socket stream. */
static void
fake_handle_request(
	struct fake_compositor *comp,
	uint32_t object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	uint32_t words[FAKE_REQUEST_MAX / 4U];
	uint32_t word_count;
	uint32_t name;
	uint32_t str_words;
	uint32_t new_id;
	uint32_t caps;
	uint32_t done_data;
	enum fake_object_kind kind;

	/* Copies the payload into aligned 32-bit words. */
	memset(words, 0, sizeof(words));
	if (size != 0U && size <= sizeof(words))
		memcpy(words, bytes, size);
	word_count = (uint32_t)(size / 4U);

	/* Rejects out-of-range object IDs. */
	if (object >= FAKE_IDS_MAX) {
		comp->wire_errors++;
		return;
	}

	/* Dispatches according to the object's protocol interface. */
	pthread_mutex_lock(&comp->lock);

	kind = comp->objects[object];
	if (kind == OBJ_DISPLAY) {
		/* Handles wl_display.sync and wl_display.get_registry. */
		if (opcode == DISPLAY_SYNC && size == 4U) {
			done_data = 1U;
			fake_write(comp, words[0], 0U, &done_data, sizeof(done_data));
			fake_write(comp, 1U, DISPLAY_DELETE_ID, &words[0], sizeof(words[0]));
		} else if (opcode == DISPLAY_GET_REGISTRY && size == 4U && words[0] < FAKE_IDS_MAX) {
			comp->objects[words[0]] = OBJ_REGISTRY;
			fake_announce(comp, words[0], GLOBAL_COMPOSITOR, "wl_compositor", 4U);
			fake_announce(comp, words[0], GLOBAL_XDG_WM_BASE, "xdg_wm_base", 4U);
			fake_announce(comp, words[0], GLOBAL_SHM, "wl_shm", 1U);
			fake_announce(comp, words[0], GLOBAL_SEAT, "wl_seat", 5U);
			if (comp->announce_cursor_shape)
				fake_announce(comp, words[0], GLOBAL_CURSOR_SHAPE, "wp_cursor_shape_manager_v1", 1U);
		}
	} else if (kind == OBJ_REGISTRY && opcode == REGISTRY_BIND && word_count >= 4U) {
		/* Binds a global and emits wl_seat.capabilities when wl_seat is bound. */
		name = words[0];
		str_words = (words[1] + 3U) / 4U;
		if (3U + str_words < word_count) {
			new_id = words[3U + str_words];
			if (new_id < FAKE_IDS_MAX) {
				if (name == GLOBAL_COMPOSITOR) {
					comp->objects[new_id] = OBJ_COMPOSITOR;
				} else if (name == GLOBAL_XDG_WM_BASE) {
					comp->objects[new_id] = OBJ_WM_BASE;
				} else if (name == GLOBAL_SHM) {
					comp->objects[new_id] = OBJ_SHM;
				} else if (name == GLOBAL_SEAT) {
					comp->objects[new_id] = OBJ_SEAT;
					comp->seat_id = new_id;
					caps = comp->initial_caps;
					fake_write(comp, new_id, SEAT_CAPABILITIES, &caps, sizeof(caps));
				} else if (name == GLOBAL_CURSOR_SHAPE) {
					comp->objects[new_id] = OBJ_CURSOR_MANAGER;
					comp->manager_id = new_id;
				}
			}
		}
	} else if (kind == OBJ_COMPOSITOR && opcode == COMPOSITOR_CREATE_SURF && size == 4U && words[0] < FAKE_IDS_MAX) {
		/* Records the client's surface ID. */
		comp->objects[words[0]] = OBJ_SURFACE;
		comp->surface_id = words[0];
	} else if (kind == OBJ_WM_BASE && opcode == WM_BASE_GET_XDG_SURF && size == 8U && words[0] < FAKE_IDS_MAX) {
		/* Records the xdg_surface ID. */
		comp->objects[words[0]] = OBJ_XDG_SURFACE;
	} else if (kind == OBJ_XDG_SURFACE && opcode == XDG_SURF_GET_TOPLEVEL && size == 4U && words[0] < FAKE_IDS_MAX) {
		/* Records the xdg_toplevel and sends the initial configure immediately. */
		comp->objects[words[0]] = OBJ_XDG_TOPLEVEL;
		fake_send_configure(comp, object, words[0]);
	} else if (kind == OBJ_SEAT && opcode == SEAT_GET_POINTER && size == 4U && words[0] < FAKE_IDS_MAX) {
		/* Records wl_seat.get_pointer and tracks the new wl_pointer ID. */
		comp->objects[words[0]] = OBJ_POINTER;
		comp->pointer_id = words[0];
		fake_record(comp, REC_SEAT_GET_POINTER, object, opcode, (uint32_t)size, words[0], 0U);
	} else if (kind == OBJ_POINTER && opcode == POINTER_RELEASE) {
		/* Records wl_pointer.release and retires the pointer ID. */
		fake_record(comp, REC_POINTER_RELEASE, object, opcode, (uint32_t)size, 0U, 0U);
		comp->objects[object] = OBJ_NONE;
		if (comp->pointer_id == object)
			comp->pointer_id = 0U;
		fake_write(comp, 1U, DISPLAY_DELETE_ID, &object, sizeof(object));
	} else if (kind == OBJ_CURSOR_MANAGER) {
		/* Records wp_cursor_shape_manager_v1 requests with exact opcode and length. */
		if (opcode == WP_CURSOR_SHAPE_MANAGER_V1_DESTROY) {
			fake_record(comp, REC_CURSOR_MANAGER_DESTROY, object, opcode, (uint32_t)size, 0U, 0U);
			comp->objects[object] = OBJ_NONE;
			fake_write(comp, 1U, DISPLAY_DELETE_ID, &object, sizeof(object));
		} else if (opcode == WP_CURSOR_SHAPE_MANAGER_V1_GET_POINTER && size == 8U && words[0] < FAKE_IDS_MAX) {
			comp->objects[words[0]] = OBJ_CURSOR_DEVICE;
			comp->device_id = words[0];
			fake_record(comp, REC_CURSOR_GET_POINTER, object, opcode, (uint32_t)size, words[0], words[1]);
		} else if (opcode == WP_CURSOR_SHAPE_MANAGER_V1_GET_TABLET_TOOL_V2 && size == 8U && words[0] < FAKE_IDS_MAX) {
			comp->objects[words[0]] = OBJ_CURSOR_DEVICE;
			comp->device_id = words[0];
			fake_record(comp, REC_CURSOR_GET_TABLET_TOOL, object, opcode, (uint32_t)size, words[0], words[1]);
		} else {
			comp->wire_errors++;
		}
	} else if (kind == OBJ_CURSOR_DEVICE) {
		/* Records wp_cursor_shape_device_v1 requests with exact opcode and length. */
		if (opcode == WP_CURSOR_SHAPE_DEVICE_V1_DESTROY) {
			fake_record(comp, REC_CURSOR_DEVICE_DESTROY, object, opcode, (uint32_t)size, 0U, 0U);
			comp->objects[object] = OBJ_NONE;
			if (comp->device_id == object)
				comp->device_id = 0U;
			fake_write(comp, 1U, DISPLAY_DELETE_ID, &object, sizeof(object));
		} else if (opcode == WP_CURSOR_SHAPE_DEVICE_V1_SET_SHAPE && size == 8U) {
			fake_record(comp, REC_CURSOR_SET_SHAPE, object, opcode, (uint32_t)size, words[0], words[1]);
		} else {
			comp->wire_errors++;
		}
	}

	pthread_mutex_unlock(&comp->lock);
}

/* Reads exactly size bytes from fd; returns 1 on success or 0 on EOF/error. */
static int
fake_read_exact(
	int fd,
	void *buffer,
	size_t size)
{
	unsigned char *cursor;
	ssize_t count;

	/* Loops until the entire block arrives or the peer closes. */
	cursor = buffer;
	while (size != 0U) {
		count = read(fd, cursor, size);
		if (count <= 0)
			return 0;
		cursor += count;
		size -= (size_t)count;
	}

	/* Succeeded: all requested bytes were read. */
	return 1;
}

/* Reads and dispatches raw Wayland wire frames until the client disconnects. */
static void *
fake_thread_main(
	void *data)
{
	struct fake_compositor *comp;
	unsigned char payload[FAKE_REQUEST_MAX];
	uint32_t header[2];
	uint32_t total;
	size_t size;
	int ok;

	/* Processes every client frame in wire order until EOF. */
	comp = data;
	for (;;) {
		ok = fake_read_exact(comp->fd, header, sizeof(header));
		if (!ok)
			break;

		/* Extracts payload length from the upper 16 bits of word 1. */
		total = header[1] >> 16;
		if (total < 8U || (size_t)(total - 8U) > sizeof(payload)) {
			pthread_mutex_lock(&comp->lock);
			comp->wire_errors++;
			pthread_mutex_unlock(&comp->lock);
			break;
		}

		/* Reads the payload words, when present, and handles the request. */
		size = (size_t)(total - 8U);
		if (size != 0U) {
			ok = fake_read_exact(comp->fd, payload, size);
			if (!ok)
				break;
		}
		fake_handle_request(comp, header[0], header[1] & 0xffffU, payload, size);
	}

	/* Succeeded: the client closed the connection. */
	return NULL;
}

/* Starts the fake compositor on a socketpair and returns the client fd. */
static int
fake_start(
	struct fake_compositor *comp,
	int announce_cursor_shape,
	uint32_t initial_caps)
{
	int pair[2];
	int status;

	/* Initializes compositor state before launching its reader thread. */
	memset(comp, 0, sizeof(*comp));
	pthread_mutex_init(&comp->lock, NULL);
	comp->announce_cursor_shape = announce_cursor_shape;
	comp->initial_caps = initial_caps;
	comp->objects[1] = OBJ_DISPLAY;

	/* Creates the Unix socket pair joining client and fake compositor. */
	status = socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
	check(status == 0, "socketpair opens");
	if (status != 0)
		return -1;

	/* Starts the compositor thread on pair[0] and hands pair[1] to the client. */
	comp->fd = pair[0];
	status = pthread_create(&comp->thread, NULL, fake_thread_main, comp);
	check(status == 0, "compositor thread starts");
	if (status != 0) {
		close(pair[0]);
		close(pair[1]);
		return -1;
	}

	/* Succeeded: returns the client's end of the socket pair. */
	return pair[1];
}

/* Waits for the fake compositor thread to finish and releases its resources. */
static void
fake_stop(
	struct fake_compositor *comp)
{
	/* Joins the server thread and verifies no malformed wire frame was seen. */
	pthread_join(comp->thread, NULL);
	check(comp->wire_errors == 0U, "no wire protocol errors on fake compositor");
	close(comp->fd);
	pthread_mutex_destroy(&comp->lock);
}

/* Opens a real kl_window connected to the fake compositor over WAYLAND_SOCKET. */
static struct kl_window *
fake_open_window(
	struct fake_compositor *comp,
	int announce_cursor_shape,
	uint32_t initial_caps)
{
	struct kl_window_options options;
	struct kl_window *window;
	char fd_text[32];
	int client_fd;

	/* Starts the compositor and passes the client socket via WAYLAND_SOCKET. */
	client_fd = fake_start(comp, announce_cursor_shape, initial_caps);
	if (client_fd < 0)
		return NULL;

	/* Opens the window without a GPU/shm presenter so only Wayland protocol runs. */
	snprintf(fd_text, sizeof(fd_text), "%d", client_fd);
	setenv("WAYLAND_SOCKET", fd_text, 1);
	memset(&options, 0, sizeof(options));
	options.width = 800U;
	options.height = 600U;
	options.present = KL_PRESENT_NONE;
	window = kl_window_open(&options);
	check(window != NULL, "kl_window_open succeeds against fake compositor");

	/* Flushes requests queued during the initial capabilities callback (such as get_pointer). */
	if (window != NULL)
		fake_sync(kl_window_display(window));

	/* Returns the opened window (or NULL on unexpected failure). */
	return window;
}

/* Runs a roundtrip so every queued request and event has been exchanged. */
static void
fake_sync(
	struct wl_display *display)
{
	int status;

	/* Waits until the compositor has processed all prior requests and replied. */
	status = wl_display_roundtrip(display);
	check(status >= 0, "wl_display_roundtrip succeeds");
}

/* Runs two roundtrips so server events run on the client and client replies reach the server. */
static void
fake_exchange(
	struct wl_display *display)
{
	/* First roundtrip delivers server events to client callbacks; second flushes and processes client replies. */
	fake_sync(display);
	fake_sync(display);
}

/* Reads the number of recorded cursor/pointer requests under the lock. */
static unsigned
fake_record_count(
	struct fake_compositor *comp)
{
	unsigned count;

	/* Samples the log length consistently with the server thread. */
	pthread_mutex_lock(&comp->lock);

	count = comp->record_count;

	pthread_mutex_unlock(&comp->lock);

	/* Reports the current record count. */
	return count;
}

/* Copies one recorded request entry under the lock. */
static struct wire_record
fake_record_at(
	struct fake_compositor *comp,
	unsigned index)
{
	struct wire_record entry;

	/* Reads the selected entry consistently with the server thread. */
	pthread_mutex_lock(&comp->lock);

	entry = comp->records[index];

	pthread_mutex_unlock(&comp->lock);

	/* Reports the copied wire record. */
	return entry;
}

/* Empties the recorded request log under the lock. */
static void
fake_clear_records(
	struct fake_compositor *comp)
{
	/* Resets the log count before checking the next step. */
	pthread_mutex_lock(&comp->lock);

	comp->record_count = 0U;

	pthread_mutex_unlock(&comp->lock);
}

/* Reads the client's surface ID under the lock. */
static uint32_t
fake_surface_id(
	struct fake_compositor *comp)
{
	uint32_t id;

	/* Samples the tracked surface ID. */
	pthread_mutex_lock(&comp->lock);

	id = comp->surface_id;

	pthread_mutex_unlock(&comp->lock);

	/* Reports the surface object ID. */
	return id;
}

/* Reads the client's current pointer ID under the lock. */
static uint32_t
fake_pointer_id(
	struct fake_compositor *comp)
{
	uint32_t id;

	/* Samples the tracked pointer ID. */
	pthread_mutex_lock(&comp->lock);

	id = comp->pointer_id;

	pthread_mutex_unlock(&comp->lock);

	/* Reports the pointer object ID. */
	return id;
}

/* Sends wl_seat.capabilities from the fake compositor. */
static void
fake_send_capabilities(
	struct fake_compositor *comp,
	uint32_t caps)
{
	/* Emits the seat capability bitmask on the tracked wl_seat object. */
	pthread_mutex_lock(&comp->lock);

	fake_write(comp, comp->seat_id, SEAT_CAPABILITIES, &caps, sizeof(caps));

	pthread_mutex_unlock(&comp->lock);
}

/* Sends wl_pointer.enter from the fake compositor. */
static void
fake_send_enter(
	struct fake_compositor *comp,
	uint32_t serial,
	uint32_t surface_id,
	int32_t x,
	int32_t y)
{
	uint32_t words[4];

	/* Packs enter serial, surface object ID, and wl_fixed coordinates. */
	words[0] = serial;
	words[1] = surface_id;
	words[2] = (uint32_t)wl_fixed_from_int(x);
	words[3] = (uint32_t)wl_fixed_from_int(y);

	/* Emits the enter event on the tracked wl_pointer object. */
	pthread_mutex_lock(&comp->lock);

	fake_write(comp, comp->pointer_id, POINTER_ENTER, words, sizeof(words));

	pthread_mutex_unlock(&comp->lock);
}

/* Sends wl_pointer.leave from the fake compositor. */
static void
fake_send_leave(
	struct fake_compositor *comp,
	uint32_t serial,
	uint32_t surface_id)
{
	uint32_t words[2];

	/* Packs leave serial and surface object ID. */
	words[0] = serial;
	words[1] = surface_id;

	/* Emits the leave event on the tracked wl_pointer object. */
	pthread_mutex_lock(&comp->lock);

	fake_write(comp, comp->pointer_id, POINTER_LEAVE, words, sizeof(words));

	pthread_mutex_unlock(&comp->lock);
}

/* Sends wl_pointer.button from the fake compositor. */
static void
fake_send_button(
	struct fake_compositor *comp,
	uint32_t serial,
	uint32_t time,
	uint32_t button,
	uint32_t state)
{
	uint32_t words[4];

	/* Packs button serial, timestamp, button code, and press/release state. */
	words[0] = serial;
	words[1] = time;
	words[2] = button;
	words[3] = state;

	/* Emits the button event on the tracked wl_pointer object. */
	pthread_mutex_lock(&comp->lock);

	fake_write(comp, comp->pointer_id, POINTER_BUTTON, words, sizeof(words));

	pthread_mutex_unlock(&comp->lock);
}

/* Tests entering and leaving a resize band, duplicate suppression, and unknown values. */
static void
case_band_enter_leave(void)
{
	struct fake_compositor comp;
	struct kl_window *window;
	struct wire_record rec;
	uint32_t surface;
	uint32_t pointer;
	uint32_t device;
	int error;

	/* Opens a window with cursor-shape support and a pointer. */
	window = fake_open_window(&comp, 1, WL_SEAT_CAPABILITY_POINTER);
	if (window == NULL)
		return;
	surface = fake_surface_id(&comp);
	pointer = fake_pointer_id(&comp);
	fake_clear_records(&comp);

	/* Entering while arrow is active sends no cursor request. */
	fake_send_enter(&comp, 101U, surface, 20, 30);
	fake_exchange(kl_window_display(window));
	check(fake_record_count(&comp) == 0U, "band: initial arrow enter sends nothing");

	/* Setting arrow when already arrow sends nothing. */
	error = kl_window_set_cursor(window, KL_CURSOR_ARROW);
	fake_sync(kl_window_display(window));
	check(error == 0, "band: redundant arrow returns 0");
	check(fake_record_count(&comp) == 0U, "band: redundant arrow sends nothing");

	/* Entering the horizontal resize band creates the device and sends ew-resize (26). */
	error = kl_window_set_cursor(window, KL_CURSOR_RESIZE_WIDTH);
	fake_sync(kl_window_display(window));
	check(error == 0, "band: resize width returns 0");
	check(fake_record_count(&comp) == 2U, "band: get_pointer and set_shape sent");
	device = 0U;
	if (fake_record_count(&comp) == 2U) {
		rec = fake_record_at(&comp, 0U);
		check(rec.kind == REC_CURSOR_GET_POINTER && rec.opcode == 1U && rec.size == 8U, "band: get_pointer opcode and size");
		check(rec.arg1 == pointer, "band: get_pointer names current wl_pointer");
		device = rec.arg0;
		rec = fake_record_at(&comp, 1U);
		check(rec.kind == REC_CURSOR_SET_SHAPE && rec.object_id == device && rec.opcode == 1U && rec.size == 8U, "band: set_shape object and size");
		check(rec.arg0 == 101U && rec.arg1 == 26U, "band: set_shape sends enter serial 101 and ew-resize 26");
	}
	fake_clear_records(&comp);

	/* Repeating the same resize cursor sends nothing. */
	error = kl_window_set_cursor(window, KL_CURSOR_RESIZE_WIDTH);
	fake_sync(kl_window_display(window));
	check(error == 0, "band: duplicate resize width returns 0");
	check(fake_record_count(&comp) == 0U, "band: duplicate resize width sends nothing");

	/* Unknown values return EINVAL, send nothing, and leave the current shape unchanged. */
	error = kl_window_set_cursor(window, 3U);
	check(error == EINVAL, "band: unknown cursor 3 returns EINVAL");
	error = kl_window_set_cursor(window, 99U);
	check(error == EINVAL, "band: unknown cursor 99 returns EINVAL");
	error = kl_window_set_cursor(window, UINT32_MAX);
	check(error == EINVAL, "band: unknown cursor UINT32_MAX returns EINVAL");
	fake_sync(kl_window_display(window));
	check(fake_record_count(&comp) == 0U, "band: unknown values send nothing");

	/* Setting resize width again after unknown values must still be a no-op (not reset to arrow). */
	error = kl_window_set_cursor(window, KL_CURSOR_RESIZE_WIDTH);
	fake_sync(kl_window_display(window));
	check(error == 0, "band: resize width after unknown returns 0");
	check(fake_record_count(&comp) == 0U, "band: unknown values did not reset shape to arrow");

	/* Switching to vertical resize reuses the existing device and sends ns-resize (27). */
	error = kl_window_set_cursor(window, KL_CURSOR_RESIZE_HEIGHT);
	fake_sync(kl_window_display(window));
	check(error == 0, "band: resize height returns 0");
	check(fake_record_count(&comp) == 1U, "band: resize height sends one set_shape");
	if (fake_record_count(&comp) == 1U) {
		rec = fake_record_at(&comp, 0U);
		check(rec.kind == REC_CURSOR_SET_SHAPE && rec.object_id == device, "band: resize height reuses device");
		check(rec.arg0 == 101U && rec.arg1 == 27U, "band: resize height sends enter serial 101 and ns-resize 27");
	}
	fake_clear_records(&comp);

	/* Leaving the band restores default arrow (1). */
	error = kl_window_set_cursor(window, KL_CURSOR_ARROW);
	fake_sync(kl_window_display(window));
	check(error == 0, "band: arrow returns 0");
	check(fake_record_count(&comp) == 1U, "band: arrow sends one set_shape");
	if (fake_record_count(&comp) == 1U) {
		rec = fake_record_at(&comp, 0U);
		check(rec.kind == REC_CURSOR_SET_SHAPE && rec.object_id == device, "band: arrow reuses device");
		check(rec.arg0 == 101U && rec.arg1 == 1U, "band: arrow sends enter serial 101 and default 1");
	}
	fake_clear_records(&comp);

	/* Repeating arrow sends nothing. */
	error = kl_window_set_cursor(window, KL_CURSOR_ARROW);
	fake_sync(kl_window_display(window));
	check(error == 0 && fake_record_count(&comp) == 0U, "band: second arrow sends nothing");

	/* Closes the window and stops the fake compositor. */
	kl_window_close(window);
	fake_stop(&comp);
}

/* Tests dragging outside the window and verifies button serials are never sent to set_shape. */
static void
case_drag_outside_and_button_serial(void)
{
	struct fake_compositor comp;
	struct kl_window *window;
	struct wire_record rec;
	uint32_t surface;
	int error;

	/* Opens the window and enters with serial 201. */
	window = fake_open_window(&comp, 1, WL_SEAT_CAPABILITY_POINTER);
	if (window == NULL)
		return;
	surface = fake_surface_id(&comp);
	fake_send_enter(&comp, 201U, surface, 100, 100);
	fake_exchange(kl_window_display(window));
	fake_clear_records(&comp);

	/* Enters resize width before pressing the mouse button. */
	error = kl_window_set_cursor(window, KL_CURSOR_RESIZE_WIDTH);
	fake_sync(kl_window_display(window));
	check(error == 0 && fake_record_count(&comp) == 2U, "drag: initial resize width sent");
	fake_clear_records(&comp);

	/* Pressing the left button advances window->serial to 202, distinct from enter serial 201. */
	fake_send_button(&comp, 202U, 10U, KL_BUTTON_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
	fake_sync(kl_window_display(window));
	check(kl_window_serial(window) == 202U, "drag: button press updates window serial");
	check(kl_window_press_serial(window) == 202U, "drag: button press updates press serial");

	/* Changing cursor after a button press must still send enter serial 201, not 202. */
	error = kl_window_set_cursor(window, KL_CURSOR_RESIZE_HEIGHT);
	fake_sync(kl_window_display(window));
	check(error == 0 && fake_record_count(&comp) == 1U, "drag: cursor change after button sends one set_shape");
	if (fake_record_count(&comp) == 1U) {
		rec = fake_record_at(&comp, 0U);
		check(rec.kind == REC_CURSOR_SET_SHAPE && rec.arg0 == 201U && rec.arg1 == 27U, "drag: set_shape uses enter serial 201 instead of button serial 202");
	}
	fake_clear_records(&comp);

	/* Switches back to resize width and drags outside the window. */
	error = kl_window_set_cursor(window, KL_CURSOR_RESIZE_WIDTH);
	fake_sync(kl_window_display(window));
	fake_clear_records(&comp);
	fake_send_leave(&comp, 203U, surface);
	fake_sync(kl_window_display(window));

	/* Re-entering while still dragging resends resize width with the new enter serial 204. */
	fake_send_enter(&comp, 204U, surface, 120, 100);
	fake_exchange(kl_window_display(window));
	check(fake_record_count(&comp) == 1U, "drag: re-entering while dragging resends shape");
	if (fake_record_count(&comp) == 1U) {
		rec = fake_record_at(&comp, 0U);
		check(rec.kind == REC_CURSOR_SET_SHAPE && rec.arg0 == 204U && rec.arg1 == 26U, "drag: re-enter sends new serial 204 and ew-resize 26");
	}
	fake_clear_records(&comp);

	/* Leaving, releasing the button outside, and restoring arrow sends nothing while outside. */
	fake_send_leave(&comp, 205U, surface);
	fake_send_button(&comp, 206U, 20U, KL_BUTTON_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
	fake_sync(kl_window_display(window));
	error = kl_window_set_cursor(window, KL_CURSOR_ARROW);
	fake_sync(kl_window_display(window));
	check(error == 0 && fake_record_count(&comp) == 0U, "drag: setting arrow while outside sends nothing");

	/* Entering again once arrow was restored sends nothing. */
	fake_send_enter(&comp, 207U, surface, 130, 100);
	fake_exchange(kl_window_display(window));
	check(fake_record_count(&comp) == 0U, "drag: entering after arrow restored outside sends nothing");

	/* Closes the window and stops the fake compositor. */
	kl_window_close(window);
	fake_stop(&comp);
}

/* Tests setting the cursor before pointer enter; it is remembered and sent at enter. */
static void
case_before_enter(void)
{
	struct fake_compositor comp;
	struct kl_window *window;
	struct wire_record rec;
	uint32_t surface;
	uint32_t pointer;
	int error;

	/* Opens the window without sending wl_pointer.enter. */
	window = fake_open_window(&comp, 1, WL_SEAT_CAPABILITY_POINTER);
	if (window == NULL)
		return;
	surface = fake_surface_id(&comp);
	pointer = fake_pointer_id(&comp);
	fake_clear_records(&comp);

	/* Setting resize width before enter remembers it and sends nothing yet. */
	error = kl_window_set_cursor(window, KL_CURSOR_RESIZE_WIDTH);
	fake_sync(kl_window_display(window));
	check(error == 0 && fake_record_count(&comp) == 0U, "before enter: resize width deferred");

	/* Updating to resize height before enter also defers sending. */
	error = kl_window_set_cursor(window, KL_CURSOR_RESIZE_HEIGHT);
	fake_sync(kl_window_display(window));
	check(error == 0 && fake_record_count(&comp) == 0U, "before enter: resize height deferred");

	/* Pointer enter creates the device and sends the remembered ns-resize (27). */
	fake_send_enter(&comp, 301U, surface, 50, 50);
	fake_exchange(kl_window_display(window));
	check(fake_record_count(&comp) == 2U, "before enter: enter creates device and sends deferred shape");
	if (fake_record_count(&comp) == 2U) {
		rec = fake_record_at(&comp, 0U);
		check(rec.kind == REC_CURSOR_GET_POINTER && rec.arg1 == pointer, "before enter: get_pointer names pointer");
		rec = fake_record_at(&comp, 1U);
		check(rec.kind == REC_CURSOR_SET_SHAPE && rec.arg0 == 301U && rec.arg1 == 27U, "before enter: sends enter serial 301 and ns-resize 27");
	}

	/* Closes the window and stops the fake compositor. */
	kl_window_close(window);
	fake_stop(&comp);
}

/* Tests leaving to another window and returning; non-arrow is resent, arrow is not. */
static void
case_other_window_and_return(void)
{
	struct fake_compositor comp;
	struct kl_window *window;
	struct wl_surface *other_surface;
	struct wire_record rec;
	uint32_t surface;
	uint32_t other_id;
	int error;

	/* Opens the window, enters, and sets horizontal resize cursor. */
	window = fake_open_window(&comp, 1, WL_SEAT_CAPABILITY_POINTER);
	if (window == NULL)
		return;
	surface = fake_surface_id(&comp);
	other_surface = wl_compositor_create_surface(window->compositor);
	check(other_surface != NULL, "other window: second surface created");
	other_id = wl_proxy_get_id((struct wl_proxy *)other_surface);
	fake_send_enter(&comp, 401U, surface, 10, 10);
	fake_sync(kl_window_display(window));
	error = kl_window_set_cursor(window, KL_CURSOR_RESIZE_WIDTH);
	fake_sync(kl_window_display(window));
	check(error == 0, "other window: initial resize width succeeds");
	fake_clear_records(&comp);

	/* Leaves this window and enters another surface of the same client. */
	fake_send_leave(&comp, 402U, surface);
	fake_send_enter(&comp, 403U, other_id, 5, 5);
	fake_exchange(kl_window_display(window));
	check(fake_record_count(&comp) == 0U, "other window: entering foreign surface sends nothing");

	/* Returning to this window resends ew-resize (26) with the new enter serial 405. */
	fake_send_leave(&comp, 404U, other_id);
	fake_send_enter(&comp, 405U, surface, 15, 15);
	fake_exchange(kl_window_display(window));
	check(fake_record_count(&comp) == 1U, "other window: returning resends non-arrow cursor");
	if (fake_record_count(&comp) == 1U) {
		rec = fake_record_at(&comp, 0U);
		check(rec.kind == REC_CURSOR_SET_SHAPE && rec.arg0 == 405U && rec.arg1 == 26U, "other window: resends serial 405 and ew-resize 26");
	}
	fake_clear_records(&comp);

	/* Restoring arrow, leaving, and returning must not resend arrow on enter. */
	error = kl_window_set_cursor(window, KL_CURSOR_ARROW);
	fake_sync(kl_window_display(window));
	check(error == 0 && fake_record_count(&comp) == 1U, "other window: restoring arrow sends default");
	fake_clear_records(&comp);

	fake_send_leave(&comp, 406U, surface);
	fake_send_enter(&comp, 407U, surface, 16, 16);
	fake_exchange(kl_window_display(window));
	check(fake_record_count(&comp) == 0U, "other window: returning while arrow sends nothing");

	/* Destroys the second surface, closes the window, and stops the fake compositor. */
	if (other_surface != NULL)
		wl_surface_destroy(other_surface);
	kl_window_close(window);
	fake_stop(&comp);
}

/* Tests missing wp_cursor_shape_manager_v1 and missing seat pointer capability. */
static void
case_no_protocol_and_no_pointer(void)
{
	struct fake_compositor comp;
	struct kl_window *window;
	uint32_t surface;
	int error;

	/* Compositor without wp_cursor_shape_manager_v1: valid values return ENOTSUP, invalid EINVAL. */
	window = fake_open_window(&comp, 0, WL_SEAT_CAPABILITY_POINTER);
	if (window == NULL)
		return;
	surface = fake_surface_id(&comp);
	fake_send_enter(&comp, 501U, surface, 10, 10);
	fake_exchange(kl_window_display(window));
	fake_clear_records(&comp);

	error = kl_window_set_cursor(window, KL_CURSOR_RESIZE_WIDTH);
	check(error == ENOTSUP, "no protocol: resize width returns ENOTSUP");
	error = kl_window_set_cursor(window, KL_CURSOR_ARROW);
	check(error == ENOTSUP, "no protocol: arrow returns ENOTSUP");
	error = kl_window_set_cursor(window, 7U);
	check(error == EINVAL, "no protocol: unknown value still returns EINVAL");
	fake_sync(kl_window_display(window));
	check(fake_record_count(&comp) == 0U, "no protocol: no cursor requests sent");
	kl_window_close(window);
	fake_stop(&comp);

	/* Compositor with cursor-shape manager but seat without pointer: returns ENOTSUP. */
	window = fake_open_window(&comp, 1, 0U);
	if (window == NULL)
		return;
	fake_clear_records(&comp);

	error = kl_window_set_cursor(window, KL_CURSOR_RESIZE_WIDTH);
	check(error == ENOTSUP, "no pointer: resize width returns ENOTSUP");
	error = kl_window_set_cursor(window, KL_CURSOR_ARROW);
	check(error == ENOTSUP, "no pointer: arrow returns ENOTSUP");
	error = kl_window_set_cursor(window, 7U);
	check(error == EINVAL, "no pointer: unknown value still returns EINVAL");
	fake_sync(kl_window_display(window));
	check(fake_record_count(&comp) == 0U, "no pointer: no cursor requests sent");
	kl_window_close(window);
	fake_stop(&comp);
}

/* Tests dropping and recreating the seat pointer: old device is destroyed and a new one made. */
static void
case_pointer_recreate(void)
{
	struct fake_compositor comp;
	struct kl_window *window;
	struct wire_record rec;
	uint32_t surface;
	uint32_t pointer1;
	uint32_t pointer2;
	uint32_t device1;
	uint32_t device2;
	int error;

	/* Opens window, enters, and creates the first cursor device on pointer1. */
	window = fake_open_window(&comp, 1, WL_SEAT_CAPABILITY_POINTER);
	if (window == NULL)
		return;
	surface = fake_surface_id(&comp);
	pointer1 = fake_pointer_id(&comp);
	fake_send_enter(&comp, 601U, surface, 10, 10);
	fake_exchange(kl_window_display(window));
	fake_clear_records(&comp);

	error = kl_window_set_cursor(window, KL_CURSOR_RESIZE_WIDTH);
	fake_sync(kl_window_display(window));
	check(error == 0 && fake_record_count(&comp) == 2U, "recreate: first device and shape sent");
	device1 = 0U;
	if (fake_record_count(&comp) == 2U) {
		rec = fake_record_at(&comp, 0U);
		device1 = rec.arg0;
		check(rec.kind == REC_CURSOR_GET_POINTER && rec.arg1 == pointer1, "recreate: first device bound to pointer1");
	}
	fake_clear_records(&comp);

	/* Drops the pointer capability: cursor device is destroyed before wl_pointer.release. */
	fake_send_capabilities(&comp, 0U);
	fake_exchange(kl_window_display(window));
	check(fake_record_count(&comp) == 2U, "recreate: drop pointer destroys device and releases pointer");
	if (fake_record_count(&comp) == 2U) {
		rec = fake_record_at(&comp, 0U);
		check(rec.kind == REC_CURSOR_DEVICE_DESTROY && rec.object_id == device1 && rec.size == 0U, "recreate: device1 destroyed first");
		rec = fake_record_at(&comp, 1U);
		check(rec.kind == REC_POINTER_RELEASE && rec.object_id == pointer1 && rec.size == 0U, "recreate: pointer1 released second");
	}

	/* While the seat has no pointer, kl_window_set_cursor reports ENOTSUP. */
	error = kl_window_set_cursor(window, KL_CURSOR_ARROW);
	check(error == ENOTSUP, "recreate: set_cursor returns ENOTSUP while pointer is absent");
	fake_clear_records(&comp);

	/* Restores the pointer capability: first sync delivers event, second flushes get_pointer. */
	fake_send_capabilities(&comp, WL_SEAT_CAPABILITY_POINTER);
	fake_exchange(kl_window_display(window));
	pointer2 = fake_pointer_id(&comp);
	check(pointer2 != 0U && pointer2 != pointer1, "recreate: new wl_pointer allocated");
	check(fake_record_count(&comp) == 1U, "recreate: wl_seat.get_pointer sent");
	fake_clear_records(&comp);

	/* Entering on pointer2 creates a new cursor device for pointer2 and restores ew-resize (26). */
	fake_send_enter(&comp, 602U, surface, 25, 25);
	fake_exchange(kl_window_display(window));
	check(fake_record_count(&comp) == 2U, "recreate: new device created and shape restored on enter");
	device2 = 0U;
	if (fake_record_count(&comp) == 2U) {
		rec = fake_record_at(&comp, 0U);
		device2 = rec.arg0;
		check(rec.kind == REC_CURSOR_GET_POINTER && rec.arg1 == pointer2, "recreate: new device bound to pointer2");
		rec = fake_record_at(&comp, 1U);
		check(rec.kind == REC_CURSOR_SET_SHAPE && rec.object_id == device2, "recreate: set_shape targets new device");
		check(rec.arg0 == 602U && rec.arg1 == 26U, "recreate: restored with new enter serial 602 and ew-resize 26");
	}
	fake_clear_records(&comp);

	/* Changing cursor afterwards uses device2. */
	error = kl_window_set_cursor(window, KL_CURSOR_ARROW);
	fake_sync(kl_window_display(window));
	check(error == 0 && fake_record_count(&comp) == 1U, "recreate: arrow change uses new device");
	if (fake_record_count(&comp) == 1U) {
		rec = fake_record_at(&comp, 0U);
		check(rec.kind == REC_CURSOR_SET_SHAPE && rec.object_id == device2 && rec.arg0 == 602U && rec.arg1 == 1U, "recreate: arrow sent on device2");
	}

	/* Closes the window and stops the fake compositor. */
	kl_window_close(window);
	fake_stop(&comp);
}

/* Tests NULL window handling and verifies wire destruction of device and manager on window close. */
static void
case_after_close(void)
{
	struct fake_compositor comp;
	struct kl_window_options options;
	struct wl_display *display;
	struct kl_window *window;
	struct wire_record rec;
	uint32_t surface;
	uint32_t device;
	int client_fd;
	int error;

	/* NULL window is always rejected with EINVAL. */
	error = kl_window_set_cursor(NULL, KL_CURSOR_ARROW);
	check(error == EINVAL, "after close: NULL window with arrow returns EINVAL");
	error = kl_window_set_cursor(NULL, KL_CURSOR_RESIZE_WIDTH);
	check(error == EINVAL, "after close: NULL window with resize width returns EINVAL");
	error = kl_window_set_cursor(NULL, 99U);
	check(error == EINVAL, "after close: NULL window with unknown value returns EINVAL");

	/* Opens a shared window on a live display so close flushes protocol destructors on the wire. */
	client_fd = fake_start(&comp, 1, WL_SEAT_CAPABILITY_POINTER);
	if (client_fd < 0)
		return;
	display = wl_display_connect_to_fd(client_fd);
	check(display != NULL, "after close: shared display connects");
	if (display == NULL) {
		close(client_fd);
		fake_stop(&comp);
		return;
	}

	/* First shared window: creates a cursor device and then closes. */
	memset(&options, 0, sizeof(options));
	options.width = 400U;
	options.height = 300U;
	options.present = KL_PRESENT_SHM;
	window = keiui_window_open_shared(display, NULL, &options, 200U, 200U);
	check(window != NULL, "after close: shared window opens");
	if (window != NULL) {
		fake_exchange(display);
		surface = fake_surface_id(&comp);
		fake_send_enter(&comp, 701U, surface, 10, 10);
		fake_exchange(display);
		fake_clear_records(&comp);

		error = kl_window_set_cursor(window, KL_CURSOR_RESIZE_WIDTH);
		fake_sync(display);
		check(error == 0 && fake_record_count(&comp) == 2U, "after close: shared window sets cursor");
		device = 0U;
		if (fake_record_count(&comp) == 2U)
			device = fake_record_at(&comp, 0U).arg0;
		fake_clear_records(&comp);

		/* Closing destroys the cursor device first and the cursor manager after it. */
		kl_window_close(window);
		fake_sync(display);
		check(fake_record_count(&comp) == 2U, "after close: device and manager destructors sent");
		if (fake_record_count(&comp) == 2U) {
			rec = fake_record_at(&comp, 0U);
			check(rec.kind == REC_CURSOR_DEVICE_DESTROY && rec.object_id == device && rec.opcode == 0U && rec.size == 0U, "after close: cursor device destroyed first");
			rec = fake_record_at(&comp, 1U);
			check(rec.kind == REC_CURSOR_MANAGER_DESTROY && rec.opcode == 0U && rec.size == 0U, "after close: cursor manager destroyed second");
		}
	}

	/* Second shared window: never uses cursor, closing destroys only the manager. */
	window = keiui_window_open_shared(display, NULL, &options, 200U, 200U);
	check(window != NULL, "after close: second shared window opens");
	if (window != NULL) {
		fake_exchange(display);
		fake_clear_records(&comp);
		kl_window_close(window);
		fake_sync(display);
		check(fake_record_count(&comp) == 1U, "after close: unused cursor destroys manager only");
		if (fake_record_count(&comp) == 1U) {
			rec = fake_record_at(&comp, 0U);
			check(rec.kind == REC_CURSOR_MANAGER_DESTROY && rec.opcode == 0U && rec.size == 0U, "after close: manager destructor opcode and size");
		}
	}

	/* Disconnects the shared display and joins the compositor thread. */
	wl_display_disconnect(display);
	fake_stop(&comp);
}

/* Tests libwayland's get_tablet_tool_v2, set_shape, and destroy wire encoding directly. */
static void
case_tablet_tool_wire(void)
{
	struct fake_compositor comp;
	struct wl_display *display;
	struct wl_registry *registry;
	struct wp_cursor_shape_manager_v1 *manager;
	struct wp_cursor_shape_device_v1 *device;
	struct zwp_tablet_tool_v2 *tool;
	struct wire_record rec;
	uint32_t tool_id;
	uint32_t device_id;
	int client_fd;

	/* Connects directly to the fake compositor to exercise all manager opcodes. */
	client_fd = fake_start(&comp, 1, 0U);
	if (client_fd < 0)
		return;
	display = wl_display_connect_to_fd(client_fd);
	check(display != NULL, "tablet wire: display connects");
	if (display == NULL) {
		close(client_fd);
		fake_stop(&comp);
		return;
	}

	/* Binds wp_cursor_shape_manager_v1 and creates a placeholder tablet tool proxy. */
	registry = wl_display_get_registry(display);
	fake_sync(display);
	manager = wl_registry_bind(registry, GLOBAL_CURSOR_SHAPE, &wp_cursor_shape_manager_v1_interface, 1U);
	tool = (struct zwp_tablet_tool_v2 *)wl_proxy_create((struct wl_proxy *)display, &zwp_tablet_tool_v2_interface);
	check(manager != NULL && tool != NULL, "tablet wire: manager and tablet tool proxies exist");
	if (manager != NULL && tool != NULL) {
		tool_id = wl_proxy_get_id((struct wl_proxy *)tool);
		fake_clear_records(&comp);

		/* Calls get_tablet_tool_v2, set_shape, device destroy, and manager destroy. */
		device = wp_cursor_shape_manager_v1_get_tablet_tool_v2(manager, tool);
		check(device != NULL, "tablet wire: get_tablet_tool_v2 returns device");
		if (device != NULL) {
			device_id = wl_proxy_get_id((struct wl_proxy *)device);
			wp_cursor_shape_device_v1_set_shape(device, 801U, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE);
			wp_cursor_shape_device_v1_destroy(device);
			wp_cursor_shape_manager_v1_destroy(manager);
			manager = NULL;
			fake_sync(display);

			/* Verifies exact opcode and payload bytes for every request. */
			check(fake_record_count(&comp) == 4U, "tablet wire: all 4 requests received");
			if (fake_record_count(&comp) == 4U) {
				rec = fake_record_at(&comp, 0U);
				check(rec.kind == REC_CURSOR_GET_TABLET_TOOL && rec.opcode == 2U && rec.size == 8U && rec.arg0 == device_id && rec.arg1 == tool_id, "tablet wire: get_tablet_tool_v2 opcode 2 and arguments");
				rec = fake_record_at(&comp, 1U);
				check(rec.kind == REC_CURSOR_SET_SHAPE && rec.object_id == device_id && rec.opcode == 1U && rec.size == 8U && rec.arg0 == 801U && rec.arg1 == 26U, "tablet wire: set_shape opcode 1 and arguments");
				rec = fake_record_at(&comp, 2U);
				check(rec.kind == REC_CURSOR_DEVICE_DESTROY && rec.object_id == device_id && rec.opcode == 0U && rec.size == 0U, "tablet wire: device destroy opcode 0");
				rec = fake_record_at(&comp, 3U);
				check(rec.kind == REC_CURSOR_MANAGER_DESTROY && rec.opcode == 0U && rec.size == 0U, "tablet wire: manager destroy opcode 0");
			}
		}
	}

	/* Cleans up remaining proxies and disconnects. */
	if (manager != NULL)
		wp_cursor_shape_manager_v1_destroy(manager);
	if (tool != NULL)
		wl_proxy_destroy((struct wl_proxy *)tool);
	if (registry != NULL)
		wl_registry_destroy(registry);
	wl_display_disconnect(display);
	fake_stop(&comp);
}
