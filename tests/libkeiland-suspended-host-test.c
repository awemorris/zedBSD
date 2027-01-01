/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what libkeiland tells about a window out of sight
 * (xdg_toplevel's suspended state): KL_WINDOW_SUSPENDED,
 * kl_window_suspended and kl_window_frame_wait, and the xdg_wm_base version
 * it binds.
 *
 * A fake compositor on the other end of a Unix socket pair reads raw Wayland
 * wire messages and sends configures with chosen sizes and states, the
 * window operations (wm_capabilities) and the answers of frame callbacks.
 * The real libkeiland window.c and libwayland client library run on the
 * client end.
 */

#include "window.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* Object ids tracked, the largest request read, and the states one configure carries. */
#define FAKE_IDS_MAX		1024U
#define FAKE_REQUEST_MAX	512U
#define FAKE_STATES_MAX		4U

/* Global numeric names announced by the fake compositor. */
#define GLOBAL_COMPOSITOR	1U
#define GLOBAL_XDG_WM_BASE	2U
#define GLOBAL_SHM		3U

/* Wire opcodes of the core and xdg-shell requests and events used. */
#define DISPLAY_SYNC		0U
#define DISPLAY_GET_REGISTRY	1U
#define DISPLAY_DELETE_ID	1U
#define REGISTRY_BIND		0U
#define REGISTRY_GLOBAL		0U
#define COMPOSITOR_CREATE_SURF	0U
#define SURFACE_FRAME		3U
#define CALLBACK_DONE		0U
#define WM_BASE_GET_XDG_SURF	2U
#define XDG_SURF_GET_TOPLEVEL	1U
#define XDG_SURF_CONFIGURE	0U
#define XDG_TOPLEVEL_CONFIGURE	0U
#define XDG_TOPLEVEL_WM_CAPS	3U

/* What kind of Wayland object each client-allocated id stands for. */
enum fake_object_kind {
	OBJ_NONE = 0,
	OBJ_DISPLAY,
	OBJ_REGISTRY,
	OBJ_COMPOSITOR,
	OBJ_SURFACE,
	OBJ_SHM,
	OBJ_WM_BASE,
	OBJ_XDG_SURFACE,
	OBJ_XDG_TOPLEVEL
};

/*
 * The fake compositor serving one test connection on a background thread.
 *
 * lock serializes writes to the client socket and the ids and versions
 * shared between the server thread and the test thread.
 */
struct fake_compositor {
	int fd;
	uint32_t shell_version;
	uint32_t bound_shell_version;
	enum fake_object_kind objects[FAKE_IDS_MAX];
	uint32_t xdg_surface_id;
	uint32_t toplevel_id;
	uint32_t callback_id;
	uint32_t serial;
	unsigned wire_errors;
	pthread_t thread;
	pthread_mutex_t lock;
};

/* Counts of executed checks and failed checks across all cases. */
static unsigned checks;
static unsigned failures;

static void check(int condition, const char *what);
static void fake_write(struct fake_compositor *comp, uint32_t object, uint32_t opcode, const void *payload, size_t size);
static void fake_announce(struct fake_compositor *comp, uint32_t registry, uint32_t name, const char *interface, uint32_t version);
static void fake_configure_locked(struct fake_compositor *comp, int32_t width, int32_t height, const uint32_t *states, unsigned count);
static void fake_capabilities_locked(struct fake_compositor *comp);
static void fake_handle_request(struct fake_compositor *comp, uint32_t object, uint32_t opcode, const unsigned char *bytes, size_t size);
static int fake_read_exact(int fd, void *buffer, size_t size);
static void *fake_thread_main(void *data);
static struct kl_window *fake_open_window(struct fake_compositor *comp, uint32_t shell_version);
static void fake_close_window(struct fake_compositor *comp, struct kl_window *window);
static void fake_sync(struct wl_display *display);
static void fake_configure(struct fake_compositor *comp, struct kl_window *window, int32_t width, int32_t height, const uint32_t *states, unsigned count);
static void fake_present(struct fake_compositor *comp, struct kl_window *window);
static void fake_answer_frame(struct fake_compositor *comp, struct kl_window *window);
static unsigned take_events(struct kl_window *window, struct kl_window_event *events, unsigned room);
static unsigned count_kind(const struct kl_window_event *events, unsigned count, unsigned kind);
static void case_enter_and_leave(void);
static void case_with_new_size(void);
static void case_not_paced(void);
static void case_queue_full(void);
static void case_old_compositor(uint32_t shell_version);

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
 * Runs every case and reports the verdict.
 */
int
main(void)
{
	/* The state's changes, then the compositors that never tell it. */
	case_enter_and_leave();
	case_with_new_size();
	case_not_paced();
	case_queue_full();
	case_old_compositor(4U);
	case_old_compositor(5U);

	/* Reports any failures and exits non-zero if any check failed. */
	if (failures != 0U) {
		printf("libkeiland-suspended-host-test: FAIL (%u of %u checks)\n", failures, checks);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("libkeiland-suspended-host-test: PASS (%u checks)\n", checks);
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

/* Writes one complete Wayland event packet to the client socket (caller holds lock). */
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

	/* Packs the 8-byte header followed by the payload. */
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

/* Announces one wl_registry.global event. */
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

	/* Encodes the name, the string's length, the padded string and the version. */
	memset(payload, 0, sizeof(payload));
	length = (uint32_t)strlen(interface) + 1U;
	aligned = ((size_t)length + 3U) & ~(size_t)3U;
	memcpy(payload, &name, 4U);
	memcpy(payload + 4U, &length, 4U);
	memcpy(payload + 8U, interface, length);
	memcpy(payload + 8U + aligned, &version, 4U);
	fake_write(comp, registry, REGISTRY_GLOBAL, payload, 12U + aligned);
}

/* Sends a toplevel configure with the states and the surface configure that ends it (caller holds lock). */
static void
fake_configure_locked(
	struct fake_compositor *comp,
	int32_t width,
	int32_t height,
	const uint32_t *states,
	unsigned count)
{
	uint32_t words[3U + FAKE_STATES_MAX];
	unsigned index;

	/* The size, and the states as an array. */
	words[0] = (uint32_t)width;
	words[1] = (uint32_t)height;
	words[2] = count * 4U;
	for (index = 0U; index < count; index++)
		words[3U + index] = states[index];
	fake_write(comp, comp->toplevel_id, XDG_TOPLEVEL_CONFIGURE, words, (3U + count) * sizeof(words[0]));

	/* The surface's configure with the next serial. */
	comp->serial++;
	fake_write(comp, comp->xdg_surface_id, XDG_SURF_CONFIGURE, &comp->serial, sizeof(comp->serial));
}

/* Sends xdg_toplevel.wm_capabilities: maximize, fullscreen and minimize (caller holds lock). */
static void
fake_capabilities_locked(
	struct fake_compositor *comp)
{
	uint32_t words[4];

	/* An array of three words. */
	words[0] = 12U;
	words[1] = XDG_TOPLEVEL_WM_CAPABILITIES_MAXIMIZE;
	words[2] = XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN;
	words[3] = XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE;
	fake_write(comp, comp->toplevel_id, XDG_TOPLEVEL_WM_CAPS, words, sizeof(words));
}

/* Handles one client request decoded from the socket stream. */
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
	uint32_t string_words;
	uint32_t new_id;
	uint32_t done_data;
	enum fake_object_kind kind;

	/* Copies the payload into aligned words. */
	memset(words, 0, sizeof(words));
	if (size != 0U && size <= sizeof(words))
		memcpy(words, bytes, size);
	word_count = (uint32_t)(size / 4U);

	/* Rejects ids this compositor does not track. */
	if (object >= FAKE_IDS_MAX) {
		comp->wire_errors++;
		return;
	}

	pthread_mutex_lock(&comp->lock);

	/* Dispatches according to the object's interface. */
	kind = comp->objects[object];
	if (kind == OBJ_DISPLAY) {
		/* wl_display.sync and wl_display.get_registry. */
		if (opcode == DISPLAY_SYNC && size == 4U) {
			done_data = 1U;
			fake_write(comp, words[0], CALLBACK_DONE, &done_data, sizeof(done_data));
			fake_write(comp, 1U, DISPLAY_DELETE_ID, &words[0], sizeof(words[0]));
		} else if (opcode == DISPLAY_GET_REGISTRY && size == 4U && words[0] < FAKE_IDS_MAX) {
			comp->objects[words[0]] = OBJ_REGISTRY;
			fake_announce(comp, words[0], GLOBAL_COMPOSITOR, "wl_compositor", 4U);
			fake_announce(comp, words[0], GLOBAL_XDG_WM_BASE, "xdg_wm_base", comp->shell_version);
			fake_announce(comp, words[0], GLOBAL_SHM, "wl_shm", 1U);
		}
	} else if (kind == OBJ_REGISTRY && opcode == REGISTRY_BIND && word_count >= 4U) {
		/* wl_registry.bind: name, interface string, version, new id. */
		name = words[0];
		string_words = (words[1] + 3U) / 4U;
		if (3U + string_words < word_count) {
			new_id = words[3U + string_words];
			if (new_id < FAKE_IDS_MAX) {
				if (name == GLOBAL_COMPOSITOR) {
					comp->objects[new_id] = OBJ_COMPOSITOR;
				} else if (name == GLOBAL_XDG_WM_BASE) {
					comp->objects[new_id] = OBJ_WM_BASE;
					comp->bound_shell_version = words[2U + string_words];
				} else if (name == GLOBAL_SHM) {
					comp->objects[new_id] = OBJ_SHM;
				}
			}
		}
	} else if (kind == OBJ_COMPOSITOR && opcode == COMPOSITOR_CREATE_SURF && size == 4U && words[0] < FAKE_IDS_MAX) {
		comp->objects[words[0]] = OBJ_SURFACE;
	} else if (kind == OBJ_SURFACE && opcode == SURFACE_FRAME && size == 4U && words[0] < FAKE_IDS_MAX) {
		/* The frame callback waits until the test answers it. */
		comp->callback_id = words[0];
	} else if (kind == OBJ_WM_BASE && opcode == WM_BASE_GET_XDG_SURF && size == 8U && words[0] < FAKE_IDS_MAX) {
		comp->objects[words[0]] = OBJ_XDG_SURFACE;
		comp->xdg_surface_id = words[0];
	} else if (kind == OBJ_XDG_SURFACE && opcode == XDG_SURF_GET_TOPLEVEL && size == 4U && words[0] < FAKE_IDS_MAX) {
		/* The first configure, after the window operations a version 5 client is owed. */
		comp->objects[words[0]] = OBJ_XDG_TOPLEVEL;
		comp->toplevel_id = words[0];
		if (comp->bound_shell_version >= 5U)
			fake_capabilities_locked(comp);
		fake_configure_locked(comp, 800, 600, NULL, 0U);
	}

	pthread_mutex_unlock(&comp->lock);
}

/* Reads exactly size bytes from fd; 1 on success, 0 on end of file or error. */
static int
fake_read_exact(
	int fd,
	void *buffer,
	size_t size)
{
	unsigned char *cursor;
	ssize_t count;

	/* Loops until the whole block arrives or the peer closes. */
	cursor = buffer;
	while (size != 0U) {
		count = read(fd, cursor, size);
		if (count <= 0)
			return 0;
		cursor += count;
		size -= (size_t)count;
	}

	/* Succeeded: all the bytes were read. */
	return 1;
}

/* Reads and dispatches the client's requests until it disconnects. */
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

	/* Processes every request in wire order. */
	comp = data;
	for (;;) {
		ok = fake_read_exact(comp->fd, header, sizeof(header));
		if (!ok)
			break;

		/* The message's length is the upper half of the second word. */
		total = header[1] >> 16;
		if (total < 8U || (size_t)(total - 8U) > sizeof(payload)) {
			comp->wire_errors++;
			break;
		}

		/* Reads the payload, when there is one, and handles the request. */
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

/* Opens a real kl_window of shared memory against a fake compositor that announces shell_version. */
static struct kl_window *
fake_open_window(
	struct fake_compositor *comp,
	uint32_t shell_version)
{
	struct kl_window_options options;
	struct kl_window *window;
	char fd_text[32];
	int pair[2];
	int status;

	/* The compositor's state before its thread starts. */
	memset(comp, 0, sizeof(*comp));
	pthread_mutex_init(&comp->lock, NULL);
	comp->shell_version = shell_version;
	comp->objects[1] = OBJ_DISPLAY;

	/* The socket pair joining the two, and the compositor's thread. */
	status = socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
	check(status == 0, "socketpair opens");
	if (status != 0)
		return NULL;
	comp->fd = pair[0];
	status = pthread_create(&comp->thread, NULL, fake_thread_main, comp);
	check(status == 0, "compositor thread starts");
	if (status != 0) {
		close(pair[0]);
		close(pair[1]);
		return NULL;
	}

	/* The window takes the client's end through WAYLAND_SOCKET. */
	snprintf(fd_text, sizeof(fd_text), "%d", pair[1]);
	setenv("WAYLAND_SOCKET", fd_text, 1);
	memset(&options, 0, sizeof(options));
	options.width = 800U;
	options.height = 600U;
	options.present = KL_PRESENT_SHM;
	window = kl_window_open(&options);
	check(window != NULL, "kl_window_open succeeds against the fake compositor");

	/* Succeeded: the window, or NULL. */
	return window;
}

/* Closes the window, ends the compositor's thread and reports any malformed request. */
static void
fake_close_window(
	struct fake_compositor *comp,
	struct kl_window *window)
{
	struct wl_display *display;
	int error;

	/* The connection is still good. */
	display = kl_window_display(window);
	error = wl_display_get_error(display);
	check(error == 0, "the connection has no protocol error");

	/* The client leaves, then the thread ends. */
	kl_window_close(window);
	pthread_join(comp->thread, NULL);
	check(comp->wire_errors == 0U, "no wire errors on the fake compositor");
	close(comp->fd);
	pthread_mutex_destroy(&comp->lock);
}

/* Runs a roundtrip so every queued request and event has been exchanged. */
static void
fake_sync(
	struct wl_display *display)
{
	int status;

	/* Waits until the compositor has answered. */
	status = wl_display_roundtrip(display);
	check(status >= 0, "wl_display_roundtrip succeeds");
}

/* Sends one configure and lets the window hear and acknowledge it. */
static void
fake_configure(
	struct fake_compositor *comp,
	struct kl_window *window,
	int32_t width,
	int32_t height,
	const uint32_t *states,
	unsigned count)
{
	/* The events. */
	pthread_mutex_lock(&comp->lock);

	fake_configure_locked(comp, width, height, states, count);

	pthread_mutex_unlock(&comp->lock);

	/* The window reads them. */
	fake_sync(kl_window_display(window));
}

/* Shows one frame, whose callback the compositor now holds. */
static void
fake_present(
	struct fake_compositor *comp,
	struct kl_window *window)
{
	static uint32_t pixels[4];
	uint32_t callback;
	int error;

	/* Presents (the presenter is a stub) and lets the callback's request arrive. */
	error = kl_window_present(window, pixels, 8U);
	check(error == 0, "kl_window_present succeeds");
	fake_sync(kl_window_display(window));

	pthread_mutex_lock(&comp->lock);

	callback = comp->callback_id;

	pthread_mutex_unlock(&comp->lock);

	check(callback != 0U, "the frame asked for a callback");
}

/* Answers the held frame callback. */
static void
fake_answer_frame(
	struct fake_compositor *comp,
	struct kl_window *window)
{
	uint32_t data;

	/* The callback's done, and its id given back. */
	pthread_mutex_lock(&comp->lock);

	data = 1U;
	fake_write(comp, comp->callback_id, CALLBACK_DONE, &data, sizeof(data));
	fake_write(comp, 1U, DISPLAY_DELETE_ID, &comp->callback_id, sizeof(comp->callback_id));
	comp->callback_id = 0U;

	pthread_mutex_unlock(&comp->lock);

	/* The window reads it. */
	fake_sync(kl_window_display(window));
}

/* Takes every queued input of the window, keeping at most room of them. */
static unsigned
take_events(
	struct kl_window *window,
	struct kl_window_event *events,
	unsigned room)
{
	struct kl_window_event event;
	unsigned count;
	int taken;

	/* Drains the queue. */
	count = 0U;
	for (;;) {
		taken = kl_window_take(window, &event);
		if (taken == 0)
			break;
		if (count < room) {
			events[count] = event;
			count++;
		}
	}

	/* Reports how many were kept. */
	return count;
}

/* Counts the inputs of one kind. */
static unsigned
count_kind(
	const struct kl_window_event *events,
	unsigned count,
	unsigned kind)
{
	unsigned index;
	unsigned found;

	/* Looks through them all. */
	found = 0U;
	for (index = 0U; index < count; index++) {
		if (events[index].kind == kind)
			found++;
	}

	/* Reports the number. */
	return found;
}

/* One event as the state comes, none while it stays, one as it goes; a paced window waits meanwhile. */
static void
case_enter_and_leave(void)
{
	struct fake_compositor comp;
	struct kl_window *window;
	struct kl_window_event events[16];
	uint32_t states[2];
	unsigned count;
	int wait;
	int error;

	/* A version above 6 is bound at 6; the window operations before the first configure change nothing. */
	window = fake_open_window(&comp, 7U);
	if (window == NULL)
		return;
	check(comp.bound_shell_version == 6U, "enter: xdg_wm_base bound at version 6");
	error = kl_window_set_pacing(window, KL_PACING_FRAME, 0U);
	check(error == 0, "enter: pacing accepted");
	(void)take_events(window, events, 16U);
	check(kl_window_suspended(window) == 0, "enter: in sight at first");

	/* A frame shown and not answered: the window waits a while. */
	fake_present(&comp, window);
	wait = kl_window_frame_wait(window, kl_clock_us());
	check(wait > 0, "enter: an unanswered frame waits with a limit");

	/* The state comes: one input, the function, and a wait without an end. */
	states[0] = XDG_TOPLEVEL_STATE_SUSPENDED;
	fake_configure(&comp, window, 800, 600, states, 1U);
	count = take_events(window, events, 16U);
	check(count_kind(events, count, KL_WINDOW_SUSPENDED) == 1U, "enter: one input");
	check(count_kind(events, count, KL_WINDOW_RESIZE) == 0U, "enter: no resize");
	if (count == 1U)
		check(events[0].pressed == 1, "enter: the input says 1");
	check(kl_window_suspended(window) == 1, "enter: the function says 1");
	wait = kl_window_frame_wait(window, kl_clock_us());
	check(wait == -1, "enter: the paced window waits without an end");
	wait = kl_window_frame_wait(window, kl_clock_us() + 5000000U);
	check(wait == -1, "enter: also long after the frame");

	/* The state stays, beside another state: nothing new. */
	states[1] = XDG_TOPLEVEL_STATE_ACTIVATED;
	fake_configure(&comp, window, 800, 600, states, 2U);
	count = take_events(window, events, 16U);
	check(count_kind(events, count, KL_WINDOW_SUSPENDED) == 0U, "stay: no input");
	check(kl_window_suspended(window) == 1, "stay: still 1");

	/* The callback answered changes nothing while out of sight. */
	fake_answer_frame(&comp, window);
	wait = kl_window_frame_wait(window, kl_clock_us());
	check(wait == -1, "stay: an answered frame still waits");

	/* The state goes: one input, and the next frame may be drawn. */
	fake_configure(&comp, window, 800, 600, NULL, 0U);
	count = take_events(window, events, 16U);
	check(count_kind(events, count, KL_WINDOW_SUSPENDED) == 1U, "leave: one input");
	if (count == 1U)
		check(events[0].pressed == 0, "leave: the input says 0");
	check(kl_window_suspended(window) == 0, "leave: the function says 0");
	wait = kl_window_frame_wait(window, kl_clock_us());
	check(wait == 0, "leave: a frame may be drawn");

	/* Seen again with a callback still held: the frame is drawn at once. */
	fake_present(&comp, window);
	states[0] = XDG_TOPLEVEL_STATE_SUSPENDED;
	fake_configure(&comp, window, 800, 600, states, 1U);
	wait = kl_window_frame_wait(window, kl_clock_us());
	check(wait == -1, "again: waits");
	fake_configure(&comp, window, 800, 600, NULL, 0U);
	wait = kl_window_frame_wait(window, kl_clock_us());
	check(wait == 0, "again: drawn at once when seen, whatever the callback");

	fake_close_window(&comp, window);
}

/* A configure that changes the size and the state gives the size first. */
static void
case_with_new_size(void)
{
	struct fake_compositor comp;
	struct kl_window *window;
	struct kl_window_event events[16];
	uint32_t states[1];
	unsigned count;

	/* A window at version 6 with nothing queued. */
	window = fake_open_window(&comp, 6U);
	if (window == NULL)
		return;
	(void)take_events(window, events, 16U);

	/* Both in one configure. */
	states[0] = XDG_TOPLEVEL_STATE_SUSPENDED;
	fake_configure(&comp, window, 900, 700, states, 1U);
	count = take_events(window, events, 16U);
	check(count == 2U, "size: two inputs");
	if (count == 2U) {
		check(events[0].kind == KL_WINDOW_RESIZE, "size: the resize first");
		check(events[1].kind == KL_WINDOW_SUSPENDED, "size: then the state");
		check(events[1].pressed == 1, "size: the state says 1");
	}

	/* And back with another size. */
	fake_configure(&comp, window, 800, 600, NULL, 0U);
	count = take_events(window, events, 16U);
	check(count == 2U, "size: two inputs on the way back");
	if (count == 2U) {
		check(events[0].kind == KL_WINDOW_RESIZE, "size: the resize first on the way back");
		check(events[1].pressed == 0, "size: the state says 0");
	}

	fake_close_window(&comp, window);
}

/* A window that does not pace its frames is told but never made to wait. */
static void
case_not_paced(void)
{
	struct fake_compositor comp;
	struct kl_window *window;
	struct kl_window_event events[16];
	uint32_t states[1];
	unsigned count;
	int wait;

	/* A window left without pacing, with nothing queued. */
	window = fake_open_window(&comp, 6U);
	if (window == NULL)
		return;
	(void)take_events(window, events, 16U);

	/* The state comes. */
	states[0] = XDG_TOPLEVEL_STATE_SUSPENDED;
	fake_configure(&comp, window, 800, 600, states, 1U);
	count = take_events(window, events, 16U);
	check(count_kind(events, count, KL_WINDOW_SUSPENDED) == 1U, "unpaced: one input");
	check(kl_window_suspended(window) == 1, "unpaced: the function says 1");
	wait = kl_window_frame_wait(window, kl_clock_us());
	check(wait == 0, "unpaced: the frame wait stays 0");

	fake_close_window(&comp, window);
}

/* The function holds the state even when the input was dropped by a full queue. */
static void
case_queue_full(void)
{
	static struct kl_window_event events[KEIUI_WINDOW_EVENTS + 8U];
	struct fake_compositor comp;
	struct kl_window *window;
	uint32_t states[1];
	unsigned count;
	unsigned index;

	/* A window whose queue starts empty. */
	window = fake_open_window(&comp, 6U);
	if (window == NULL)
		return;
	(void)take_events(window, events, KEIUI_WINDOW_EVENTS);

	/* New sizes until the queue holds no more. */
	for (index = 0U; index < KEIUI_WINDOW_EVENTS + 4U; index++)
		fake_configure(&comp, window, 801 + (int32_t)(index % 2U), 600, NULL, 0U);

	/* The state comes while nothing fits. */
	states[0] = XDG_TOPLEVEL_STATE_SUSPENDED;
	fake_configure(&comp, window, 802, 600, states, 1U);
	check(kl_window_suspended(window) == 1, "full: the function says 1");
	count = take_events(window, events, KEIUI_WINDOW_EVENTS + 8U);
	check(count == KEIUI_WINDOW_EVENTS, "full: the queue was full");
	check(count_kind(events, count, KL_WINDOW_SUSPENDED) == 0U, "full: the input was dropped");

	fake_close_window(&comp, window);
}

/* A compositor of version 4 or 5 never tells the state; the window operations of version 5 change nothing. */
static void
case_old_compositor(
	uint32_t shell_version)
{
	struct fake_compositor comp;
	struct kl_window *window;
	struct kl_window_event events[16];
	uint32_t states[1];
	unsigned count;
	int wait;
	int error;

	/* A paced window against the older compositor. */
	window = fake_open_window(&comp, shell_version);
	if (window == NULL)
		return;
	check(comp.bound_shell_version == shell_version, "old: bound at the announced version");
	error = kl_window_set_pacing(window, KL_PACING_FRAME, 0U);
	check(error == 0, "old: pacing accepted");
	(void)take_events(window, events, 16U);

	/* A configure such a compositor sends (no state 9). */
	states[0] = XDG_TOPLEVEL_STATE_ACTIVATED;
	fake_configure(&comp, window, 800, 600, states, 1U);

	/* The window operations again, told later. */
	if (shell_version >= 5U) {
		pthread_mutex_lock(&comp.lock);

		fake_capabilities_locked(&comp);

		pthread_mutex_unlock(&comp.lock);

		fake_sync(kl_window_display(window));
	}

	/* Nothing was told, and the window draws as before. */
	count = take_events(window, events, 16U);
	check(count == 0U, "old: no input");
	check(kl_window_suspended(window) == 0, "old: the function says 0");
	wait = kl_window_frame_wait(window, kl_clock_us());
	check(wait == 0, "old: a frame may be drawn");

	fake_close_window(&comp, window);
}
