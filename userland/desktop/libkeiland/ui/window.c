/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window of the library: an xdg-shell toplevel of its own connection,
 * and its seat's pointer, keyboard and touch screen, whose input becomes
 * kl_window_event values in a queue the application takes.  The last
 * input's serial is kept for the clipboard and the primary selection
 * (clipboard.c, primary.c), whose managers are bound here, and for the
 * context menus.
 *
 * The compositor does not repeat keys, so a key held past the repeat delay is
 * pressed again on each interval -- only by kl_window_repeat, which the
 * application calls after a dispatch, so that a release read in the same
 * dispatch stops it first.
 */

#include "window.h"
#include "internal.h"
#include "userland/desktop/libkeiland/desktop-private.h"

#include "userland/desktop/libwayland/content-type-v1-client-protocol.h"
#include "userland/desktop/libwayland/cursor-shape-v1-client-protocol.h"
#include "userland/desktop/libwayland/fractional-scale-v1-client-protocol.h"
#include "userland/desktop/libwayland/keiland-gpu-buffer-v1-client-protocol.h"
#include "userland/desktop/libwayland/viewporter-client-protocol.h"
#include "window-scale.h"

#include <keiland/keiland.h>

#include <dlfcn.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/* The seat version the window understands (frames and discrete axes). */
#define WINDOW_SEAT_VERSION	5U

/* The repeat's delay and interval when the compositor gives none, in milliseconds. */
#define WINDOW_REPEAT_DELAY	400U
#define WINDOW_REPEAT_INTERVAL	40U

/*
 * How far behind a held key's repeats are caught up: a loop that
 * wakes less often than the rate (a slow redraw) types every repeat that
 * came due since, so the rate the user set holds; a loop stalled longer
 * than this starts again from now instead of typing a burst.
 */
#define WINDOW_REPEAT_CATCH_UP	250U

/*
 * How many pixels one unit of a wheel's scrolling moves (the compositor
 * sends 15 units a wheel notch).  A touch pad's fingers and a continuous
 * source send pixels already, and are not scaled.
 */
#define WINDOW_SCROLL_SCALE	4.0

/* The oldest a compositor's input time may be and still be taken (older is another clock), in milliseconds. */
#define WINDOW_TOUCH_BEHIND	2000U

/*
 * The overlay's formats as the compositor's kl_gpu_buffer_v1 tells them
 * (the display's format bits): NV12 is bit 2.
 */
#define WINDOW_OVERLAY_NV12	4U

/* The modifier bits of wl_keyboard.modifiers as the compositor reports them. */
#define WINDOW_WAYLAND_SHIFT	0x01U
#define WINDOW_WAYLAND_CTRL	0x04U
#define WINDOW_WAYLAND_ALT	0x08U
#define WINDOW_WAYLAND_SUPER	0x40U

/* The evdev codes of the modifier keys, which never repeat. */
#define WINDOW_KEY_LEFTCTRL	29U
#define WINDOW_KEY_LEFTSHIFT	42U
#define WINDOW_KEY_RIGHTSHIFT	54U
#define WINDOW_KEY_LEFTALT	56U
#define WINDOW_KEY_CAPSLOCK	58U
#define WINDOW_KEY_RIGHTCTRL	97U
#define WINDOW_KEY_RIGHTALT	100U
#define WINDOW_KEY_LEFTMETA	125U
#define WINDOW_KEY_RIGHTMETA	126U

/*
 * Values referenced: wayland-protocols 1.44 unstable/xdg-decoration/xdg-decoration-unstable-v1.xml
 * (opcodes of zxdg_decoration_manager_v1 and zxdg_toplevel_decoration_v1,
 * and zxdg_toplevel_decoration_v1.mode server_side).
 */
#define WINDOW_DECORATION_MANAGER_DESTROY	0U
#define WINDOW_DECORATION_MANAGER_GET		1U
#define WINDOW_TOPLEVEL_DECORATION_DESTROY	0U
#define WINDOW_TOPLEVEL_DECORATION_SET_MODE	1U
#define WINDOW_TOPLEVEL_DECORATION_SERVER_SIDE	2U

/*
 * Values referenced: libxkbcommon 1.13.2 include/xkbcommon/xkbcommon.h
 * (XKB_KEYMAP_FORMAT_TEXT_V1 and XKB_KEYMAP_COMPILE_NO_FLAGS; XKB keycodes
 * are evdev keycodes offset by 8).
 */
#define WINDOW_XKB_KEYMAP_FORMAT_TEXT_V1	1U
#define WINDOW_XKB_KEYMAP_OFFSET		8U

/*
 * The longest title sent, in bytes with its end.  A compositor may refuse a
 * message over 4096 bytes and end the connection, and a page's title or
 * address has no limit of its own.
 */
#define WINDOW_TITLE_SIZE	1024U

static void window_global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version);
static void window_global_remove(void *data, struct wl_registry *registry, uint32_t name);
static void window_ping(void *data, struct xdg_wm_base *shell, uint32_t serial);
static void window_send_title(struct xdg_toplevel *toplevel, const char *title);
static void window_configure(void *data, struct xdg_surface *surface, uint32_t serial);
static void window_toplevel_configure(void *data, struct xdg_toplevel *toplevel, int32_t width, int32_t height, struct wl_array *states);
static void window_toplevel_close(void *data, struct xdg_toplevel *toplevel);
static void window_toplevel_bounds(void *data, struct xdg_toplevel *toplevel, int32_t width, int32_t height);
static void window_seat_capabilities(void *data, struct wl_seat *seat, uint32_t capabilities);
static void window_seat_name(void *data, struct wl_seat *seat, const char *name);
static void window_desktop_configure(void *data, struct kl_desktop *desktop, uint32_t serial, int32_t x, int32_t y, int32_t width, int32_t height);
static void window_output_geometry(void *data, struct wl_output *output, int32_t x, int32_t y, int32_t physical_width, int32_t physical_height, int32_t subpixel, const char *make, const char *model, int32_t transform);
static void window_output_mode(void *data, struct wl_output *output, uint32_t flags, int32_t width, int32_t height, int32_t refresh);
static void window_output_done(void *data, struct wl_output *output);
static void window_output_scale(void *data, struct wl_output *output, int32_t factor);
static void window_pointer_enter(void *data, struct wl_pointer *pointer, uint32_t serial, struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y);
static void window_pointer_leave(void *data, struct wl_pointer *pointer, uint32_t serial, struct wl_surface *surface);
static void window_pointer_motion(void *data, struct wl_pointer *pointer, uint32_t time, wl_fixed_t x, wl_fixed_t y);
static void window_pointer_button(void *data, struct wl_pointer *pointer, uint32_t serial, uint32_t time, uint32_t button, uint32_t state);
static void window_pointer_axis(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis, wl_fixed_t value);
static void window_pointer_frame(void *data, struct wl_pointer *pointer);
static void window_pointer_axis_source(void *data, struct wl_pointer *pointer, uint32_t source);
static void window_pointer_axis_stop(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis);
static void window_pointer_axis_discrete(void *data, struct wl_pointer *pointer, uint32_t axis, int32_t discrete);
static void window_keyboard_keymap(void *data, struct wl_keyboard *keyboard, uint32_t format, int32_t fd, uint32_t size);
static void window_keyboard_enter(void *data, struct wl_keyboard *keyboard, uint32_t serial, struct wl_surface *surface, struct wl_array *keys);
static void window_keyboard_leave(void *data, struct wl_keyboard *keyboard, uint32_t serial, struct wl_surface *surface);
static void window_keyboard_key(void *data, struct wl_keyboard *keyboard, uint32_t serial, uint32_t time, uint32_t key, uint32_t state);
static void window_keyboard_modifiers(void *data, struct wl_keyboard *keyboard, uint32_t serial, uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group);
static void window_keyboard_repeat(void *data, struct wl_keyboard *keyboard, int32_t rate, int32_t delay);
static int window_modifier_key(uint32_t key);
static void window_touch_push(struct kl_window *window, unsigned kind, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y);
static void window_touch_down(void *data, struct wl_touch *touch, uint32_t serial, uint32_t time, struct wl_surface *surface, int32_t id, wl_fixed_t x, wl_fixed_t y);
static void window_touch_up(void *data, struct wl_touch *touch, uint32_t serial, uint32_t time, int32_t id);
static void window_touch_motion(void *data, struct wl_touch *touch, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y);
static void window_touch_frame(void *data, struct wl_touch *touch);
static void window_touch_cancel(void *data, struct wl_touch *touch);
static int window_touch_foreign(struct kl_window *window, int32_t id, int forget);
static struct kl_window_event *window_push(struct kl_window *window, unsigned kind);
static struct kl_window_event *window_newest_motion(struct kl_window *window);
static int window_setup(struct kl_window *window, const struct kl_window_options *options);
static int window_setup_shared(struct kl_window *window, struct xdg_toplevel *parent, const struct kl_window_options *options, uint32_t min_width, uint32_t min_height);
static int window_setup_app(struct kl_window *window, struct kl_app *app, const struct kl_window_options *options);
static int window_surface(struct kl_window *window, const struct kl_window_options *options, const char *application);
static void window_search(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version);
static void window_woken(void *data, struct wl_callback *callback, uint32_t time);
static void window_inset(void *data, int32_t right, int32_t bottom, uint32_t reason);
static void window_input_mode_start(struct kl_window *window);
static void window_present_tell(struct kl_window *window, const char *call, VkResult result, int error);
static int window_shm_fall_back(struct kl_window *window, const char *call);
static int window_lost_check(struct kl_window *window);
static int window_pace_ask(struct kl_window *window);
static void window_pace_shown(struct kl_window *window, int asked, int error);
static void window_pace_forget(struct kl_window *window);
static void window_paced(void *data, struct wl_callback *callback, uint32_t time);
static struct keiui_trace_frame *window_trace_begin(struct kl_window *window);
static void window_trace_end(struct kl_window *window, struct keiui_trace_frame *frame, const struct kl_rect *parts, unsigned count, int error);
static void window_trace_close(struct kl_window *window);
static void window_traced(void *data, struct wl_callback *callback, uint32_t time);
static void window_scale_preferred(void *data, struct wp_fractional_scale_v1 *fractional, uint32_t scale);
static void window_scale_take(struct kl_window *window, unsigned taken);
static void window_surface_enter(void *data, struct wl_surface *surface, struct wl_output *output);
static void window_surface_leave(void *data, struct wl_surface *surface, struct wl_output *output);
static void window_fractional_make(struct kl_window *window);
static const struct keiui_output *window_screen(const struct kl_window *window);
static int window_scale_resize(struct kl_window *window);
static void window_viewport_send(struct kl_window *window);
static void window_video_bind(struct kl_window *window, struct wl_registry *registry, uint32_t name, uint32_t version);
static void window_video_caps(void *data, struct kl_gpu_buffer_v1 *factory, uint32_t formats, uint32_t flags, uint32_t max_src_width, uint32_t max_src_height, uint32_t max_dst_width, uint32_t max_dst_height);
static void window_decoration_configure(void *data, struct zxdg_toplevel_decoration_v1 *decoration, uint32_t mode);
static void window_decoration_attach(struct kl_window *window);
static void window_decoration_manager_destroy(struct zxdg_decoration_manager_v1 *manager);
static struct zxdg_toplevel_decoration_v1 *window_decoration_manager_get(struct zxdg_decoration_manager_v1 *manager, struct xdg_toplevel *toplevel);
static void window_toplevel_decoration_destroy(struct zxdg_toplevel_decoration_v1 *decoration);
static void window_toplevel_decoration_set_mode(struct zxdg_toplevel_decoration_v1 *decoration, uint32_t mode);
static int window_xkb_open(struct kl_window *window);
static void window_xkb_close(struct kl_window *window);
static void window_xkb_text(struct kl_window *window, uint32_t key, char *text, size_t size);
static int window_cursor_apply(struct kl_window *window, unsigned cursor);
static void window_cursor_device_destroy(struct kl_window *window);

/*
 * The globals a window on another's connection finds through a registry of
 * its own queue: their names and versions (0: not announced).
 */
struct window_found {
	uint32_t compositor;
	uint32_t compositor_version;
	uint32_t shm;
	uint32_t shell;
	uint32_t shell_version;
	uint32_t seat;
	uint32_t seat_version;
	uint32_t text_manager;
	uint32_t viewporter;
	uint32_t fractional_manager;
	uint32_t decoration_manager;
	uint32_t cursor_manager;
};

/*
 * Keymap compilation and translation state loaded dynamically from
 * libxkbcommon.so.0 when the compositor sends an XKB keymap.
 */
struct keiui_xkb {
	void *library;
	struct xkb_context *(*context_new)(unsigned flags);
	void (*context_unref)(struct xkb_context *context);
	struct xkb_keymap *(*keymap_new_from_string)(struct xkb_context *context, const char *string, unsigned format, unsigned flags);
	void (*keymap_unref)(struct xkb_keymap *keymap);
	struct xkb_state *(*state_new)(struct xkb_keymap *keymap);
	void (*state_unref)(struct xkb_state *state);
	int (*state_update_mask)(struct xkb_state *state, uint32_t depressed_mods, uint32_t latched_mods, uint32_t locked_mods, uint32_t depressed_layout, uint32_t latched_layout, uint32_t locked_layout);
	int (*state_key_get_utf8)(struct xkb_state *state, uint32_t key, char *buffer, size_t size);
	uint32_t (*state_key_get_one_sym)(struct xkb_state *state, uint32_t key);
	struct xkb_compose_table *(*compose_table_new_from_locale)(struct xkb_context *context, const char *locale, unsigned flags);
	struct xkb_compose_table *(*compose_table_new_from_buffer)(struct xkb_context *context, const char *buffer, size_t length, const char *locale, unsigned format, unsigned flags);
	void (*compose_table_unref)(struct xkb_compose_table *table);
	struct xkb_compose_state *(*compose_state_new)(struct xkb_compose_table *table, unsigned flags);
	void (*compose_state_unref)(struct xkb_compose_state *state);
	int (*compose_state_feed)(struct xkb_compose_state *state, uint32_t keysym);
	int (*compose_state_get_status)(struct xkb_compose_state *state);
	int (*compose_state_get_utf8)(struct xkb_compose_state *state, char *buffer, size_t size);
	void (*compose_state_reset)(struct xkb_compose_state *state);
	struct xkb_context *context;
	struct xkb_keymap *keymap;
	struct xkb_state *state;
	struct xkb_compose_table *compose_table;
	struct xkb_compose_state *compose_state;
};

/*
 * Listener table for zxdg_toplevel_decoration_v1.configure.
 */
struct window_decoration_listener {
	void (*configure)(void *data, struct zxdg_toplevel_decoration_v1 *decoration, uint32_t mode);
};

/*
 * Values referenced: wayland-protocols 1.44 unstable/xdg-decoration/xdg-decoration-unstable-v1.xml
 * (interfaces zxdg_decoration_manager_v1 and zxdg_toplevel_decoration_v1,
 * version 1, requests and events in wire opcode order).
 */
static const struct wl_interface window_toplevel_decoration_interface;

static const struct wl_interface *window_decoration_uint_types[] = {
	NULL,
};

static const struct wl_message window_toplevel_decoration_requests[] = {
	{ "destroy", "", NULL },
	{ "set_mode", "u", window_decoration_uint_types },
	{ "unset_mode", "", NULL },
};

static const struct wl_message window_toplevel_decoration_events[] = {
	{ "configure", "u", window_decoration_uint_types },
};

static const struct wl_interface window_toplevel_decoration_interface = {
	"zxdg_toplevel_decoration_v1", 1,
	3, window_toplevel_decoration_requests,
	1, window_toplevel_decoration_events
};

static const struct wl_interface *window_decoration_get_types[] = {
	&window_toplevel_decoration_interface,
	&xdg_toplevel_interface,
};

static const struct wl_message window_decoration_manager_requests[] = {
	{ "destroy", "", NULL },
	{ "get_toplevel_decoration", "no", window_decoration_get_types },
};

static const struct wl_interface window_decoration_manager_interface = {
	"zxdg_decoration_manager_v1", 1,
	2, window_decoration_manager_requests,
	0, NULL
};

/* The decoration mode acknowledgement. */
static const struct window_decoration_listener decoration_listener = {
	window_decoration_configure
};

/* The registry's callbacks of that search. */
static const struct wl_registry_listener search_listener = {
	window_search, window_global_remove
};

/* The wake-up's sync. */
static const struct wl_callback_listener woken_listener = {
	window_woken
};

/* The frame callback of a window that paces its frames (KL_PACING_FRAME). */
static const struct wl_callback_listener paced_listener = {
	window_paced
};

/* The frame callback of a frame traced (KL_TRACE_FRAMES=1). */
static const struct wl_callback_listener traced_listener = {
	window_traced
};

/* The registry's callbacks, for as long as the registry lives. */
static const struct wl_registry_listener registry_listener = {
	window_global, window_global_remove
};

/* The shell's liveness check. */
static const struct xdg_wm_base_listener shell_listener = {
	window_ping
};

/* The configure acknowledgement of the window's role. */
static const struct xdg_surface_listener surface_listener = {
	window_configure
};

/* The size the compositor gives the window, its request to close, and the largest size it may choose. */
static const struct xdg_toplevel_listener toplevel_listener = {
	window_toplevel_configure, window_toplevel_close, window_toplevel_bounds
};

/* The seat's devices and name. */
static const struct wl_seat_listener seat_listener = {
	window_seat_capabilities, window_seat_name
};

/* The desktop surface's configure (KL_VERSION 46). */
static const struct kl_desktop_listener desktop_listener = {
	window_desktop_configure
};

/* A screen's description: its current mode, scale and transform are kept at its done (KL_VERSION 45, 121). */
static const struct wl_output_listener output_listener = {
	window_output_geometry, window_output_mode, window_output_done, window_output_scale, NULL, NULL
};

/* The screens the surface is on (KL_VERSION 121). */
static const struct wl_surface_listener window_surface_listener = {
	window_surface_enter, window_surface_leave, NULL, NULL
};

/* The compositor's scale for the surface of a window that follows it. */
static const struct wp_fractional_scale_v1_listener fractional_listener = {
	window_scale_preferred
};

/* What the compositor's overlay can show (KL_VERSION 119). */
static const struct kl_gpu_buffer_v1_listener video_listener = {
	window_video_caps
};

/* The touch screen's events of versions 1 to 5 (shape and orientation, of version 6, are never called). */
static const struct wl_touch_listener touch_listener = {
	window_touch_down, window_touch_up, window_touch_motion, window_touch_frame, window_touch_cancel, NULL, NULL
};

/* The pointer's events of versions 1 to 5 (the later members are never called). */
static const struct wl_pointer_listener pointer_listener = {
	window_pointer_enter, window_pointer_leave, window_pointer_motion, window_pointer_button,
	window_pointer_axis, window_pointer_frame, window_pointer_axis_source, window_pointer_axis_stop,
	window_pointer_axis_discrete, NULL, NULL
};

/* The keyboard's events of versions 1 to 5. */
static const struct wl_keyboard_listener keyboard_listener = {
	window_keyboard_keymap, window_keyboard_enter, window_keyboard_leave,
	window_keyboard_key, window_keyboard_modifiers, window_keyboard_repeat
};

/*
 * Translates public KL_CURSOR_* values to wp_cursor_shape_device_v1 shapes.
 * Indexed by the sequential KL_CURSOR_* constants; any index past this
 * table is rejected as EINVAL.
 */
static const uint32_t window_cursor_shapes[] = {
	WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT,
	WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE,
	WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NS_RESIZE
};

/*
 * Connects to the compositor and makes a toplevel window, configured and
 * ready to be drawn into (the presenter made, except for
 * KL_PRESENT_NONE).
 *
 * Returns NULL with errno set: EINVAL (no options, an unknown way of
 * showing), a connection's error, EOPNOTSUPP (no compositor or shell, or
 * no shared memory for KL_PRESENT_SHM), EPROTO (no configure), ENOMEM,
 * EIO (Vulkan refused).
 */
struct kl_window *
kl_window_open(
	const struct kl_window_options *options)
{
	struct kl_window *window;
	int error;

	/* Only the three ways of showing. */
	if (options == NULL || options->present > KL_PRESENT_NONE) {
		errno = EINVAL;
		return NULL;
	}

	/* The record. */
	window = calloc(1, sizeof(*window));
	if (window == NULL) {
		errno = ENOMEM;
		return NULL;
	}

	/* Its declarative parts' models. */
	keiui_declare_window_init(window);

	/* The connection, the globals, the surface and its first configure. */
	error = window_setup(window, options);
	if (error != 0) {
		kl_window_close(window);
		errno = error;
		return NULL;
	}

	/* Succeeded: the window can be drawn into. */
	return window;
}

/*
 * Destroys the window's objects and disconnects.
 */
void
kl_window_close(
	struct kl_window *window)
{
	unsigned slot;

	/* No window, nothing to close. */
	if (window == NULL)
		return;

	/* Out of its application's windows and queue; its menus, controls and glass before the toplevel they name. */
	if (window->app != NULL)
		keiui_app_forget(window->app, window);
	keiui_declare_window_close(window);

	/* The library's own title bar, on a plain compositor, before the surface it is over. */
	keiui_chrome_close(window);

	/* The keyboard's inset and the editing operations before the toplevel they name. */
	kl_keyboard_inset_destroy(window->inset);
	keiui_edit_close(window);

	/* The frame callbacks awaited, then the presenter, before the surface they show on. */
	window_pace_forget(window);
	window_trace_close(window);
	if (window->present == KL_PRESENT_VULKAN)
		keiui_present_close(&window->vulkan);
	keiui_shm_close(window);

	/* The clipboard and the primary selection before the seat they belong to. */
	keiui_clipboard_close(window);
	keiui_primary_close(window);

	/* What the keys type is asked of the text input, so it goes before it; both go before the seat too. */
	kl_input_mode_destroy(window->input_mode);
	keiui_text_input_close(window);
	keiui_tablet_close(window);
	free(window->clipboard);
	free(window->primary_text);

	/* The cursor shape device before the pointer it belongs to. */
	window_cursor_device_destroy(window);

	/* The devices and the seat. */
	if (window->touch != NULL)
		wl_touch_destroy(window->touch);
	if (window->pointer != NULL)
		wl_pointer_destroy(window->pointer);
	if (window->keyboard != NULL)
		wl_keyboard_destroy(window->keyboard);
	if (window->seat != NULL)
		wl_seat_destroy(window->seat);
	if (window->outputs == &window->own_outputs)
		keiui_outputs_destroy(&window->own_outputs);

	/* The surface's content type before the surface, the manager with it. */
	if (window->content_type != NULL)
		wp_content_type_v1_destroy(window->content_type);
	if (window->content_manager != NULL)
		wp_content_type_manager_v1_destroy(window->content_manager);

	/* The cursor shape manager. */
	if (window->cursor_manager != NULL)
		wp_cursor_shape_manager_v1_destroy(window->cursor_manager);

	/* The surface's scale and viewport before the surface, their managers with them. */
	if (window->fractional != NULL)
		wp_fractional_scale_v1_destroy(window->fractional);
	if (window->viewport != NULL)
		wp_viewport_destroy(window->viewport);
	if (window->fractional_manager != NULL)
		wp_fractional_scale_manager_v1_destroy(window->fractional_manager);
	if (window->viewporter != NULL)
		wp_viewporter_destroy(window->viewporter);

	/* The video's factory and sub-compositor (its video was closed before the window). */
	if (window->video_factory != NULL)
		kl_gpu_buffer_v1_destroy(window->video_factory);
	if (window->subcompositor != NULL)
		wl_subcompositor_destroy(window->subcompositor);
	if (window->video_lock_open)
		keiui_lock_close(&window->video_lock);

	/* The roles before the surface, the surface before the globals that made it. */
	if (window->decoration != NULL)
		window_toplevel_decoration_destroy(window->decoration);
	if (window->toplevel != NULL)
		xdg_toplevel_destroy(window->toplevel);
	if (window->desktop != NULL)
		kl_desktop_destroy(window->desktop);
	if (window->role != NULL)
		xdg_surface_destroy(window->role);
	if (window->surface != NULL)
		wl_surface_destroy(window->surface);
	if (window->decoration_manager != NULL)
		window_decoration_manager_destroy(window->decoration_manager);
	if (window->shell != NULL)
		xdg_wm_base_destroy(window->shell);
	if (window->shm != NULL)
		wl_shm_destroy(window->shm);
	if (window->compositor != NULL)
		wl_compositor_destroy(window->compositor);
	if (window->registry != NULL)
		wl_registry_destroy(window->registry);

	/* Keymap translation state. */
	window_xkb_close(window);

	/* The owner's wake-up. */
	if (window->notify_sync != NULL)
		wl_callback_destroy(window->notify_sync);

	/* The connection last (unless it is the application's), then the record. */
	if (window->display != NULL && !window->shared)
		wl_display_disconnect(window->display);
	if (window->display != NULL && window->shared)
		(void)wl_display_flush(window->display);

	/* The whole texts of field inputs kept for kl_window_control_text. */
	for (slot = 0U; slot < KEIUI_CONTROL_TEXTS; slot++)
		free(window->control_texts[slot].text);

	/* The whole composed texts kept for kl_window_preedit_text. */
	for (slot = 0U; slot < KEIUI_PREEDIT_TEXTS; slot++)
		free(window->preedit_texts[slot].text);
	free(window);
}

/*
 * Waits up to a timeout (milliseconds, -1 for ever) for the compositor's
 * events and runs them; they queue input for kl_window_take.
 *
 * Returns 0, or -1 when the connection is broken.
 */
int
kl_window_dispatch(
	struct kl_window *window,
	int timeout_ms)
{
	int status;

	/* The compositor alone. */
	status = kl_window_dispatch_fds(window, NULL, 0U, timeout_ms, NULL);
	if (status != 0)
		return -1;

	/* Succeeded: the events so far have run. */
	return 0;
}

/*
 * Waits up to a timeout (milliseconds, -1 for ever) for the compositor's
 * events or for other descriptors of the application (a terminal's
 * shells), and runs the compositor's events (libkeiui's version 11).
 *
 * ready[i] is set to 1 when fds[i] has bytes to read or its other end has
 * gone, 0 otherwise.  Returns 0, or -1 when the connection is broken.
 */
int
kl_window_dispatch_fds(
	struct kl_window *window,
	const int *fds,
	unsigned count,
	int timeout_ms,
	int *ready)
{
	struct pollfd descriptors[1U + KL_WINDOW_FDS_MAX + KEIUI_PASTES + KEIUI_SENDINGS];
	unsigned carried;
	unsigned index;
	unsigned used;
	int status;

	/* No other descriptor is ready until the poll says so. */
	for (index = 0; index < count; index++)
		ready[index] = 0;

	/* The editing state as it is now goes out with what is flushed (edit.c). */
	keiui_edit_update(window);

	/* On a plain compositor the library draws the window's title bar, when what it shows changed. */
	keiui_chrome_update(window);

	/* Runs what is queued until a read of new events can be reserved. */
	for (;;) {
		status = wl_display_dispatch_pending(window->display);
		if (status < 0)
			return -1;

		/* A reserved read means nothing is queued any more. */
		status = wl_display_prepare_read(window->display);
		if (status == 0)
			break;

		/* EAGAIN asks for another dispatch; anything else is a broken connection. */
		if (errno != EAGAIN)
			return -1;
	}

	/* Sends what the window asked for. */
	status = wl_display_flush(window->display);
	if (status < 0 && errno != EAGAIN) {
		wl_display_cancel_read(window->display);
		return -1;
	}

	/* Nothing is waited for while input is already queued. */
	if (window->event_count != 0U)
		timeout_ms = 0;

	/* The compositor's descriptor, then each other one (at most KL_WINDOW_FDS_MAX). */
	descriptors[0].fd = wl_display_get_fd(window->display);
	descriptors[0].events = POLLIN;
	descriptors[0].revents = 0;
	used = 1U;
	for (index = 0; index < count && index < KL_WINDOW_FDS_MAX; index++) {
		descriptors[used].fd = fds[index];
		descriptors[used].events = POLLIN;
		descriptors[used].revents = 0;
		used++;
	}

	/* The pipes of the pastes read and of the texts sent (clipboard.c), and no longer than their times. */
	carried = keiui_clipboard_fds(window, &descriptors[used], KEIUI_PASTES + KEIUI_SENDINGS);
	timeout_ms = keiui_clipboard_wait(window, timeout_ms);

	/* Waits for any of them. */
	status = poll(descriptors, (nfds_t)used + (nfds_t)carried, timeout_ms);

	/* Reads the compositor's events, or gives the reservation back. */
	if (status > 0 && (descriptors[0].revents & POLLIN) != 0) {
		status = wl_display_read_events(window->display);
		if (status < 0)
			return -1;
	} else {
		wl_display_cancel_read(window->display);
		if (status < 0 && errno != EINTR)
			return -1;

		/* A hung-up connection has no more events. */
		if ((descriptors[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0)
			return -1;
	}

	/* Each other descriptor that has bytes, or whose other end has gone. */
	for (index = 1U; index < used; index++) {
		/* A descriptor that is not ready stays not ready. */
		if ((descriptors[index].revents & (POLLIN | POLLHUP | POLLERR)) != 0)
			ready[index - 1U] = 1;
	}

	/* Runs the events read. */
	status = wl_display_dispatch_pending(window->display);
	if (status < 0)
		return -1;

	/* The pastes and the texts sent move on; a paste that ended queues its input. */
	keiui_clipboard_step(window);

	/* Succeeded: the events so far have run. */
	return 0;
}

/*
 * Takes the oldest queued input.  Returns 1 with it in *event, 0 when
 * there is none.
 */
int
kl_window_take(
	struct kl_window *window,
	struct kl_window_event *event)
{
	int framed;

	/* The oldest input, and the queue moves on; one that is the title bar's is taken there. */
	for (;;) {
		/* An empty queue. */
		if (window->event_count == 0U)
			return 0;

		*event = window->events[window->event_first];
		window->event_first = (window->event_first + 1U) % KEIUI_WINDOW_EVENTS;
		window->event_count--;

		/* On a plain compositor the library draws the window's title bar, which takes its own input. */
		framed = keiui_chrome_take(window, event);
		if (!framed)
			break;
	}

	/* Succeeded: one input taken. */
	return 1;
}

/*
 * Posts an input of the program's own (KL_WINDOW_POST with code and data):
 * a window of an application hands it to the application (kl_app_post's
 * way, from any thread); a window of its own queues it at once.
 */
int
kl_window_post(
	struct kl_window *window,
	uint32_t code,
	void *data)
{
	struct kl_app_event event;
	int error;

	/* No window. */
	if (window == NULL)
		return EINVAL;

	/* A window of its own: its thread queues it now, or a full queue refuses it. */
	if (window->app == NULL) {
		error = keiui_window_post_input(window, code, data);
		if (error != 0)
			return error;
		return 0;
	}

	/* A window of an application: the application's event, from whichever thread. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_APP_WINDOW;
	event.window = window;
	event.input.kind = KL_WINDOW_POST;
	event.input.code = code;
	event.input.data = data;
	error = keiui_app_post_event(window->app, &event);
	if (error != 0)
		return error;

	/* Succeeded: posted. */
	return 0;
}

/*
 * Takes the KL_WINDOW_PASTE input of a paste out of the queue that holds it
 * (the application's for a window of an application); the others keep
 * their order.
 */
void
keiui_window_forget_paste(
	struct kl_window *window,
	int32_t number)
{
	unsigned kept;
	unsigned index;
	unsigned from;
	unsigned to;

	/* A window of an application: the application's queue. */
	if (window->app != NULL) {
		keiui_app_forget_paste(window->app, window, number);
		return;
	}

	/* The window's queue again without the paste's input. */
	kept = 0;
	for (index = 0; index < window->event_count; index++) {
		from = (window->event_first + index) % KEIUI_WINDOW_EVENTS;
		if (window->events[from].kind == KL_WINDOW_PASTE && window->events[from].id == number)
			continue;
		to = (window->event_first + kept) % KEIUI_WINDOW_EVENTS;
		if (to != from)
			window->events[to] = window->events[from];
		kept++;
	}

	/* The queue is as long as what was kept. */
	window->event_count = kept;
}

/*
 * Queues a KL_WINDOW_POST input with its code and data on the window's
 * thread, after the inputs queued so far (a choice heard through another
 * object during the dispatch keeps its place among the window's keys).
 * Returns 0, or ENOSPC when the queue has no room.
 */
int
keiui_window_post_input(
	struct kl_window *window,
	uint32_t code,
	void *data)
{
	struct kl_window_event *event;

	/* The input, unless the queue is full. */
	event = window_push(window, KL_WINDOW_POST);
	if (event == NULL)
		return ENOSPC;
	event->code = code;
	event->data = data;

	/* Succeeded: queued. */
	return 0;
}

/*
 * Presses the held key again when its repeat is due (the application
 * calls it after a dispatch), and reports in how many milliseconds the
 * next repeat is due (-1 when no key is held).
 */
int
kl_window_repeat(
	struct kl_window *window,
	uint64_t now_us)
{
	struct kl_window_event *event;
	uint64_t now;

	/* No key held. */
	if (window->repeat_key == 0U)
		return -1;

	/* Not yet time: the wait until it is. */
	now = now_us / 1000U;
	if (now < window->repeat_at)
		return (int)(window->repeat_at - now);

	/* A loop stalled past the catch-up types one repeat and starts again from now. */
	if (now - window->repeat_at > WINDOW_REPEAT_CATCH_UP)
		window->repeat_at = now;

	/*
	 * The key once more for every repeat due by now, each one interval after
	 * the one before, so a loop that wakes late or seldom keeps the rate.
	 */
	while (window->repeat_at <= now) {
		event = window_push(window, KL_WINDOW_KEY);
		if (event != NULL) {
			event->code = window->repeat_key;
			event->pressed = 1;
			event->repeated = 1;
			window_xkb_text(window, window->repeat_key, event->text, sizeof(event->text));
			keiui_edit_key(window, event);
		}
		window->repeat_at += window->repeat_interval;
	}

	/* Reports the wait until the next repeat. */
	return (int)(window->repeat_at - now);
}

/*
 * Reports in how many milliseconds the held key's repeat is due (0: now,
 * -1 when no key is held), without pressing it: the loop waits that long
 * and reads the compositor's events (a release among them) before the
 * repeat is pressed.
 */
int
kl_window_repeat_wait(
	const struct kl_window *window,
	uint64_t now_us)
{
	uint64_t now;

	/* No key held. */
	if (window->repeat_key == 0U)
		return -1;

	/* Due already. */
	now = now_us / 1000U;
	if (now >= window->repeat_at)
		return 0;

	/* Reports the wait until it is due. */
	return (int)(window->repeat_at - now);
}

/*
 * Sets the title the compositor shows.
 */
void
kl_window_set_title(
	struct kl_window *window,
	const char *title)
{
	/* The request, sent with the next flush (a desktop surface has no title). */
	if (window->toplevel != NULL)
		window_send_title(window->toplevel, title);

	/* On a plain compositor the library draws the window's title bar with it. */
	keiui_chrome_title(window, title);
}

/*
 * Reports the size the compositor gives the window in pixels (the one a
 * frame is drawn at after kl_window_present_resize): the configured size,
 * times the scale for a window that follows it.
 */
void
kl_window_size(
	const struct kl_window *window,
	uint32_t *width,
	uint32_t *height)
{
	/* The configured size in pixels. */
	*width = window->pixel_width;
	*height = window->pixel_height;
}

/*
 * Reports the scale the window is drawn at (KL_VERSION 112): the
 * compositor's, for a window that follows it (KL_VERSION 114,
 * kl_window_follow_scale), else the base one (the compositor enlarges the
 * frames itself).
 */
unsigned
kl_window_scale(
	const struct kl_window *window)
{
	unsigned scale;

	/* A window that does not follow the scale is drawn at 100 %. */
	if (!window->scale_follow)
		return KL_SCALE_BASE;

	/* Succeeded: the compositor's scale in 96ths. */
	scale = keiui_scale_96(window->scale120);
	return scale;
}

/*
 * Has a window follow the compositor's scale (KL_VERSION 114): from now on
 * its size, its frames and its input's places are in pixels at the scale
 * the compositor gives its surface, and a change of the scale comes as
 * KL_WINDOW_SCALE and then KL_WINDOW_RESIZE.  A window that does not ask
 * is drawn at 100 % and enlarged by the compositor.  Returns 0 (asked
 * again, nothing changes), EINVAL without a window, or ENOTSUP under a
 * compositor that does not tell the scale (the window stays at 100 %).
 */
int
kl_window_follow_scale(
	struct kl_window *window)
{
	int error;

	/* A window. */
	if (window == NULL)
		return EINVAL;

	/* Its surface's scale and viewport. */
	error = keiui_window_follow_scale(window);
	if (error != 0)
		return error;

	/* Succeeded: the scale comes with the compositor's next events. */
	(void)wl_display_flush(window->display);
	return 0;
}

/*
 * Makes the presenter fit the window's size and reports the size a frame
 * is drawn at.  Returns 0, or EIO when Vulkan refused.
 */
void
kl_window_set_cursor_hidden(
	struct kl_window *window,
	int hidden)
{
	(void)window;
	(void)hidden;
}

int
kl_window_present_resize(
	struct kl_window *window,
	uint32_t *width,
	uint32_t *height)
{
	VkResult result;
	int shown;
	int lost;
	int error;

	/* The surface's logical size, shown by the frame of the new size (a window that follows the scale). */
	window_viewport_send(window);

	/* Vulkan: a swapchain of the size in pixels, whose extent may differ. */
	if (window->present == KL_PRESENT_VULKAN) {
		result = keiui_present_resize(&window->vulkan, window->pixel_width, window->pixel_height);
		error = errno;
		if (result != VK_SUCCESS) {
			/* A lost GPU is not the window's end: the frames go through shared memory instead. */
			lost = (result == VK_ERROR_DEVICE_LOST);
			if (!lost)
				lost = keiui_present_lost(&window->vulkan);
			if (lost) {
				shown = window_shm_fall_back(window, "kl_window_present_resize");
				if (shown) {
					*width = window->pixel_width;
					*height = window->pixel_height;
					return 0;
				}
			}
			window_present_tell(window, "kl_window_present_resize", result, error);
			return EIO;
		}
		*width = window->vulkan.extent.width;
		*height = window->vulkan.extent.height;
		return 0;
	}

	/* Shared memory, or the application's own drawing: the window's size in pixels. */
	*width = window->pixel_width;
	*height = window->pixel_height;
	window->shm_width = window->pixel_width;
	window->shm_height = window->pixel_height;

	/* Succeeded: frames are drawn at that size. */
	return 0;
}

/*
 * Shows a frame (premultiplied 0xAARRGGBB words, stride words a row) of
 * the size kl_window_present_resize reported.  Returns 0, EAGAIN when the
 * swapchain is out of date or the GPU was lost (resize and draw again),
 * EBUSY (KL_VERSION 118) when the compositor still reads every
 * shared-memory buffer (nothing was shown: draw again after the window's
 * events were dispatched, which is how a buffer given back arrives),
 * EINVAL for KL_PRESENT_NONE, EIO, or the errno value of making a
 * shared-memory buffer.
 */
int
kl_window_present(
	struct kl_window *window,
	const uint32_t *pixels,
	size_t stride)
{
	int error;

	/* The whole frame changed. */
	error = kl_window_present_part(window, pixels, stride, NULL);
	return error;
}

/*
 * Asks for how a window's input and frames are paced (KL_VERSION 91):
 * KL_PACING_MOTION merges a pointer's motions queued one after another
 * into the last; KL_PACING_FRAME (KL_VERSION 92) has each
 * frame wait for the compositor to take the last one (kl_window_frame_wait).
 * max_fps is for a later version and must be 0.  Returns 0, EINVAL for a
 * flag or a rate not known, or ENOTSUP for KL_PACING_FRAME on a window
 * whose frames the application shows itself (KL_PRESENT_NONE).
 */
int
kl_window_set_pacing(
	struct kl_window *window,
	unsigned flags,
	unsigned max_fps)
{
	/* Only what this version knows. */
	if ((flags & ~(KL_PACING_MOTION | KL_PACING_FRAME)) != 0U)
		return EINVAL;
	if (max_fps != 0U)
		return EINVAL;

	/* The frames of a window the library does not show cannot be paced by it. */
	if ((flags & KL_PACING_FRAME) != 0U &&
	    window->present != KL_PRESENT_VULKAN &&
	    window->present != KL_PRESENT_SHM)
		return ENOTSUP;

	/* Frames no longer paced wait for nothing. */
	if ((flags & KL_PACING_FRAME) == 0U)
		window_pace_forget(window);

	/* Succeeded: the window's input and frames are paced so from now on. */
	window->pacing = flags;
	return 0;
}

/*
 * Tells when the next frame of a window may be drawn (KL_VERSION 92),
 * changing nothing: 0 now, a number of milliseconds to
 * wait at most, or -1 to wait until the compositor takes the last frame
 * (its answer wakes the wait).  Always 0 without KL_PACING_FRAME.
 */
int
kl_window_frame_wait(
	const struct kl_window *window,
	uint64_t now_us)
{
	int wait;

	/* A window that does not pace its frames draws whenever it likes; else as the pace stands now. */
	wait = 0;
	if ((window->pacing & KL_PACING_FRAME) != 0U)
		wait = keiui_pace_wait(&window->pace, now_us);

	/* The answer, for the trace of the frames: a wait begins, or the frame is drawn from now. */
	if (window->trace != NULL)
		keiui_trace_answer(window->trace, wait, now_us, window->pointer_x, window->pointer_y);

	/* Reports when the frame may be drawn. */
	return wait;
}

/*
 * Defers the acknowledgement of a configure that changes the window's size
 * to the application (KL_VERSION 109), or no longer: turned off, the one
 * waiting is acknowledged now.  Returns 0, EINVAL without a window, or
 * ENOTSUP for the desktop's surface (its configures are acknowledged at
 * once).
 */
int
kl_window_set_configure_deferred(
	struct kl_window *window,
	int deferred)
{
	/* A window with a toplevel's configures. */
	if (window == NULL)
		return EINVAL;
	if (window->role == NULL || window->toplevel == NULL)
		return ENOTSUP;

	/* Turned off: what waits is acknowledged now (the latest serial consumes the earlier ones), and no take waits. */
	if (!deferred && window->configure_waiting) {
		xdg_surface_ack_configure(window->role, window->configure_serial);
		(void)wl_display_flush(window->display);
		window->configure_waiting = 0;
	}
	if (!deferred)
		window->configure_taken = 0;

	/* The choice, for the configures that come from now on. */
	window->configure_deferred = 0;
	if (deferred)
		window->configure_deferred = 1;

	/* Succeeded: configures are deferred, or acknowledged as they arrive. */
	return 0;
}

/*
 * Takes the configure that waits for the application's acknowledgement
 * (KL_VERSION 109): its serial and the window's size it gave.  Returns 0,
 * EAGAIN when none waits, or EINVAL.
 */
int
kl_window_configure_take(
	struct kl_window *window,
	struct kl_window_configure *configure)
{
	/* A window and the place for the configure. */
	if (window == NULL || configure == NULL)
		return EINVAL;

	/* Nothing waits (always for a window that does not defer). */
	if (window->configure_waiting == 0)
		return EAGAIN;

	/* The latest serial and its size in pixels; the take remembers which size change it is. */
	configure->serial = window->configure_serial;
	configure->width = window->pixel_width;
	configure->height = window->pixel_height;
	window->configure_taken = 1;
	window->configure_taken_serial = window->configure_serial;
	window->configure_taken_sizes = window->configure_sizes;

	/* Succeeded: the configure is the application's to acknowledge. */
	return 0;
}

/*
 * Acknowledges the configure the last kl_window_configure_take gave
 * (KL_VERSION 109), before the first frame of its size is committed.
 * When no size changed after it, the latest serial is acknowledged (a
 * configure that changed nothing came meanwhile) and nothing waits any
 * more; otherwise only the taken one, and the later size waits for its own
 * take.  Returns 0, EALREADY when it was acknowledged already, or EINVAL
 * for another serial.
 */
int
kl_window_configure_ack(
	struct kl_window *window,
	uint32_t serial)
{
	/* Only the serial of the last take. */
	if (window == NULL || window->role == NULL)
		return EINVAL;
	if (serial != window->configure_taken_serial)
		return EINVAL;
	if (window->configure_taken == 0)
		return EALREADY;
	window->configure_taken = 0;

	/*
	 * No size changed since the take: the latest serial, which consumes
	 * the taken one, and nothing waits.  A later size waits: the taken
	 * serial alone (one the compositor sent, not consumed yet).  Nothing
	 * is sent for a configure that no longer waits (the deferral turned
	 * off meanwhile acknowledged it).
	 */
	if (window->configure_waiting == 0) {
		/* Acknowledged already. */
	} else if (window->configure_taken_sizes == window->configure_sizes) {
		xdg_surface_ack_configure(window->role, window->configure_serial);
		window->configure_waiting = 0;
	} else {
		xdg_surface_ack_configure(window->role, serial);
	}

	/* The surface's logical size, shown by the frame of that configure (a window that follows the scale). */
	window_viewport_send(window);

	/* The acknowledgement goes now, ahead of the frame another thread commits after it. */
	(void)wl_display_flush(window->display);

	/* Succeeded: the compositor takes the next frame for that configure. */
	return 0;
}

/*
 * Keeps a callback for the size during a system's modal resize
 * (KL_VERSION 109).  Wayland has no such loop: the inputs are taken
 * throughout a resize, and the callback is never called.
 */
void
kl_window_on_resize(
	struct kl_window *window,
	kl_window_resize_fn callback,
	void *data)
{
	(void)window;
	(void)callback;
	(void)data;

	/* Nothing to keep: every size comes as a KL_WINDOW_RESIZE at once. */
}

/*
 * Shows a frame of which only a part changed since the last one
 * (KL_VERSION 63): as kl_window_present, but only the part's
 * rows are copied and the compositor is told that part alone, so it
 * draws that much again.  The pixels outside the part must be the last
 * frame's.  A NULL part, a new swapchain or shared memory take the whole
 * frame.  Returns as kl_window_present.
 */
int
kl_window_present_part(
	struct kl_window *window,
	const uint32_t *pixels,
	size_t stride,
	const struct kl_rect *part)
{
	unsigned count;
	int error;

	/* One part, or none for the whole frame. */
	count = 0;
	if (part != NULL)
		count = 1;
	error = kl_window_present_parts(window, pixels, stride, part, count);
	if (error != 0)
		return error;

	/* Succeeded: the frame is shown. */
	return 0;
}

/*
 * Shows a frame of which only some parts changed since the last one
 * (KL_VERSION 90): at most KL_FRAME_PARTS_MAX of them, the
 * whole frame when count is 0.  Returns as kl_window_present.
 */
int
kl_window_present_parts(
	struct kl_window *window,
	const uint32_t *pixels,
	size_t stride,
	const struct kl_rect *parts,
	unsigned count)
{
	struct keiui_trace_frame *traced;
	VkResult result;
	int asked;
	int lost;
	int error;

	/* The application draws its own frames. */
	if (window->present != KL_PRESENT_SHM && window->present != KL_PRESENT_VULKAN)
		return EINVAL;

	/* A window that paces its frames hears when the compositor takes this one (before it is committed); so does one traced. */
	asked = window_pace_ask(window);
	traced = window_trace_begin(window);

	/* Shared memory. */
	if (window->present == KL_PRESENT_SHM) {
		/* The desktop's surface tells which parts of it the frame draws anything in, with the frame (a window that fell back from Vulkan). */
		if (window->desktop != NULL)
			keiui_desktop_frame(window->desktop, pixels, stride, window->shm_width, window->shm_height, parts, count);
		error = keiui_shm_present(window, pixels, stride);
		window_pace_shown(window, asked, error);
		window_trace_end(window, traced, parts, count, error);
		if (error != 0)
			return error;
		return 0;
	}

	/* The desktop's surface tells which parts of it the frame draws anything in, with the frame. */
	if (window->desktop != NULL)
		keiui_desktop_frame(window->desktop, pixels, stride, window->vulkan.extent.width, window->vulkan.extent.height, parts, count);

	/* Vulkan: out of date asks for a resize and another frame. */
	result = keiui_present_frame(&window->vulkan, pixels, stride, parts, count);
	error = errno;
	if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) {
		window_pace_shown(window, asked, EAGAIN);
		window_trace_end(window, traced, parts, count, EAGAIN);
		return EAGAIN;
	}
	if (result != VK_SUCCESS) {
		/* A lost GPU: Vulkan is closed, shared memory takes over, and the application draws this frame again (as for a swapchain out of date). */
		lost = (result == VK_ERROR_DEVICE_LOST);
		if (!lost)
			lost = keiui_present_lost(&window->vulkan);
		if (lost && window->shm != NULL) {
			/* The frame and its trace end while the Vulkan window's times are still there to read. */
			window_pace_shown(window, asked, EAGAIN);
			window_trace_end(window, traced, parts, count, EAGAIN);
			(void)window_shm_fall_back(window, "kl_window_present");
			return EAGAIN;
		}
		window_pace_shown(window, asked, EIO);
		window_trace_end(window, traced, parts, count, EIO);
		window_present_tell(window, "kl_window_present", result, error);
		return EIO;
	}

	/* Succeeded: the frame is shown. */
	window_pace_shown(window, asked, 0);
	window_trace_end(window, traced, parts, count, 0);
	return 0;
}

/*
 * Tells whether the frames are blended by their alpha (a see-through
 * swapchain, or shared memory), which the compositor's glass needs.
 */
int
kl_window_see_through(
	const struct kl_window *window)
{
	/* Shared memory is ARGB, blended by its alpha. */
	if (window->present == KL_PRESENT_SHM)
		return 1;

	/* Vulkan: when the swapchain is premultiplied. */
	if (window->present == KL_PRESENT_VULKAN && window->vulkan.premultiplied)
		return 1;

	/* Opaque. */
	return 0;
}

/*
 * Reports the window's connection (for libkeiland's menus, titlebar and glass).
 */
struct wl_display *
kl_window_display(
	const struct kl_window *window)
{
	/* The connection. */
	return window->display;
}

/*
 * Reports the window's surface.
 */
struct wl_surface *
kl_window_surface(
	const struct kl_window *window)
{
	/* The surface. */
	return window->surface;
}

/*
 * Reports the window's toplevel.
 */
struct xdg_toplevel *
kl_window_toplevel(
	const struct kl_window *window)
{
	/* The toplevel. */
	return window->toplevel;
}

/*
 * Asks the compositor to make the window fullscreen (on the output it is
 * on), or to take it out of the full screen (libkeiui's version 10).  The answer
 * is a configure: kl_window_fullscreen tells once it came.
 */
void
kl_window_set_fullscreen(
	struct kl_window *window,
	int fullscreen)
{
	/* The request, sent with the next flush (a desktop surface fills its screen already). */
	if (window->toplevel == NULL)
		return;
	if (fullscreen) {
		xdg_toplevel_set_fullscreen(window->toplevel, NULL);
	} else {
		xdg_toplevel_unset_fullscreen(window->toplevel);
	}
}

/*
 * Tells the compositor what the window shows (KL_CONTENT_*, KL_VERSION
 * 41), from its next frame.  Returns 0, EINVAL for another type, or
 * ENOTSUP when the compositor does not take content types.
 */
int
kl_window_set_content_type(
	struct kl_window *window,
	unsigned type)
{
	/* Refuses a type the protocol does not have. */
	if (window == NULL || type > KL_CONTENT_GAME)
		return EINVAL;

	/* Without the compositor's manager nothing is told. */
	if (window->content_manager == NULL)
		return ENOTSUP;

	/* The surface's object, made the first time. */
	if (window->content_type == NULL)
		window->content_type = wp_content_type_manager_v1_get_surface_content_type(window->content_manager, window->surface);
	if (window->content_type == NULL)
		return ENOMEM;

	/* The type, applied with the surface's next commit. */
	wp_content_type_v1_set_content_type(window->content_type, (uint32_t)type);

	/* Succeeded: told. */
	return 0;
}

/*
 * Sets the pointer's cursor shape over the window.
 *
 * Unchanged values send nothing.  When the pointer is outside the window,
 * the shape is kept and sent on the next enter.  Returns 0, EINVAL without
 * a window or for an unknown cursor value (sending nothing and keeping the
 * current shape), ENOTSUP when the compositor has no cursor shape protocol
 * or the seat has no pointer, or ENOMEM.
 */
int
kl_window_set_cursor(
	struct kl_window *window,
	unsigned cursor)
{
	size_t count;
	int error;

	/* Refuses a missing window or an unknown cursor shape without changing state. */
	count = sizeof(window_cursor_shapes) / sizeof(window_cursor_shapes[0]);
	if (window == NULL || cursor >= count)
		return EINVAL;

	/* Requires both the compositor's cursor shape protocol and a seat pointer. */
	if (window->cursor_manager == NULL || window->pointer == NULL)
		return ENOTSUP;

	/* Sends nothing when the requested shape is already active. */
	if (cursor == window->cursor_shape)
		return 0;

	/* Sends the shape right away while the pointer is over this window. */
	if (window->pointer_ours) {
		error = window_cursor_apply(window, cursor);
		if (error != 0)
			return error;
	}

	/* Succeeded: remembers the shape for future enter events. */
	window->cursor_shape = cursor;
	return 0;
}

/*
 * Tells what the compositor can show of a video under a window (KL_VERSION
 * 119), as it told last; from any thread.  Returns 0, EINVAL, or ENOTSUP
 * when the compositor has told nothing.
 */
int
kl_window_video_caps(
	struct kl_window *window,
	struct kl_video_caps *caps)
{
	int told;

	/* Refuses a call without a window or somewhere to put the answer. */
	if (window == NULL || caps == NULL)
		return EINVAL;

	/* A compositor without the overlay's events tells nothing. */
	if (window->video_factory == NULL)
		return ENOTSUP;

	/* Copies what the compositor told last, which its events change on another thread. */
	keiui_lock_take(&window->video_lock);

	told = window->video_told;
	*caps = window->video_caps;

	keiui_lock_give(&window->video_lock);

	/* Nothing was told yet: no overlay is known. */
	if (!told) {
		memset(caps, 0, sizeof(*caps));
		return ENOTSUP;
	}

	/* Succeeded: the caps are the compositor's last. */
	return 0;
}

/*
 * Tells the compositor that the window's content is opaque everywhere, or
 * no longer (KL_VERSION 95): its opaque region, the whole
 * surface or none, applied with the surface's next commit.  The region
 * reaches past any size the window takes, which the compositor cuts to
 * the surface.  Returns 0, EINVAL without a window, or ENOMEM.
 */
int
kl_window_set_opaque(
	struct kl_window *window,
	int opaque)
{
	struct wl_region *region;

	/* A window with its surface. */
	if (window == NULL || window->surface == NULL)
		return EINVAL;

	/* Not opaque: no opaque region. */
	if (!opaque) {
		wl_surface_set_opaque_region(window->surface, NULL);
		return 0;
	}

	/* The whole surface, whatever its size, through a region made for the request. */
	region = wl_compositor_create_region(window->compositor);
	if (region == NULL)
		return ENOMEM;
	wl_region_add(region, 0, 0, INT32_MAX, INT32_MAX);
	wl_surface_set_opaque_region(window->surface, region);
	wl_region_destroy(region);

	/* Succeeded: told with the next commit. */
	return 0;
}

/*
 * Turns a held key's repeat on or off for the window (KL_VERSION 44: Notes
 * takes each key once).  Returns 0, or EINVAL without a window.
 */
int
kl_window_set_repeat(
	struct kl_window *window,
	int enabled)
{
	/* A window. */
	if (window == NULL)
		return EINVAL;

	/* Off: the key held now stops too. */
	window->repeat_off = 0;
	if (!enabled) {
		window->repeat_off = 1;
		window->repeat_key = 0U;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Reports whether the compositor's last configure maximized the window
 * (KL_VERSION 45).
 */
int
kl_window_maximized(
	const struct kl_window *window)
{
	/* The state as last configured. */
	return window->maximized;
}

/*
 * Asks the compositor to maximize the window, or to bring it back to its
 * size (KL_VERSION 45); the configure that follows says what it did.
 */
void
kl_window_set_maximized(
	struct kl_window *window,
	int maximized)
{
	/* Maximized, or back (a desktop surface is neither). */
	if (window->toplevel == NULL)
		return;
	if (maximized) {
		xdg_toplevel_set_maximized(window->toplevel);
	} else {
		xdg_toplevel_unset_maximized(window->toplevel);
	}
}

/*
 * Asks the compositor to minimize the window (KL_VERSION 45).
 */
void
kl_window_minimize(
	struct kl_window *window)
{
	/* The request, sent with the next flush (a desktop surface is never minimized). */
	if (window->toplevel != NULL)
		xdg_toplevel_set_minimized(window->toplevel);
}

/*
 * Reports where the desktop's surface is on the screen, as the compositor
 * last configured it (KL_VERSION 46).  Returns 0, or EINVAL for a window.
 */
int
kl_window_desktop_place(
	const struct kl_window *window,
	int32_t *x,
	int32_t *y)
{
	/* Only a desktop surface has a place. */
	if (window->desktop == NULL)
		return EINVAL;

	/* Succeeded: the place, in the window's pixels. */
	*x = (int32_t)floor(keiui_window_pixels(window, (double)window->desktop_x) + 0.5);
	*y = (int32_t)floor(keiui_window_pixels(window, (double)window->desktop_y) + 0.5);
	return 0;
}

/*
 * Reports the first screen's current mode: its size and its refresh in
 * millihertz (KL_VERSION 45), the first being the live one of the lowest
 * number.  Returns 0, or ENOENT while it is not known.
 */
int
kl_window_output_mode(
	const struct kl_window *window,
	int32_t *width,
	int32_t *height,
	int32_t *refresh)
{
	const struct keiui_output *slot;
	unsigned index;

	/* The first screen alive. */
	slot = NULL;
	if (window->outputs != NULL) {
		for (index = 0U; index < KEIUI_OUTPUTS; index++) {
			if (window->outputs->slots[index].output != NULL) {
				slot = &window->outputs->slots[index];
				break;
			}
		}
	}

	/* Not told yet. */
	if (slot == NULL || slot->mode_width <= 0 || slot->mode_height <= 0)
		return ENOENT;

	/* Succeeded: the mode. */
	*width = slot->mode_width;
	*height = slot->mode_height;
	*refresh = slot->refresh;
	return 0;
}

/*
 * Reports the size of the screen the window is on, in the units of its
 * options (what a program at 100 % calls a pixel), whether or not it
 * follows the scale (KL_VERSION 121).  The screen is the last one the
 * window entered, or the first one alive.  Returns 0, EINVAL, or ENOENT
 * while the screen is not known.
 */
int
kl_window_screen_size(
	const struct kl_window *window,
	int32_t *width,
	int32_t *height)
{
	const struct keiui_output *slot;
	int64_t scale120;
	int64_t screen_width;
	int64_t screen_height;
	int32_t swap;

	/* Somewhere to put the size. */
	if (window == NULL || width == NULL || height == NULL)
		return EINVAL;

	/* The screen, and its mode told. */
	slot = window_screen(window);
	if (slot == NULL || slot->mode_width <= 0 || slot->mode_height <= 0)
		return ENOENT;

	/* A screen turned a quarter turn shows its mode's sides the other way round. */
	screen_width = slot->mode_width;
	screen_height = slot->mode_height;
	if ((slot->transform & 1) != 0) {
		swap = slot->mode_width;
		screen_width = slot->mode_height;
		screen_height = swap;
	}

	/* The scale: the window's own, the one the compositor prefers for it, or the screen's whole one. */
	if (window->scale_follow) {
		scale120 = (int64_t)window->scale120;
	} else if (window->preferred120 != 0U) {
		scale120 = (int64_t)window->preferred120;
	} else {
		scale120 = (int64_t)slot->scale * (int64_t)KEIUI_SCALE_ONE;
		if (scale120 < (int64_t)KEIUI_SCALE_ONE)
			scale120 = (int64_t)KEIUI_SCALE_ONE;
	}

	/* Succeeded: the size in units, rounded. */
	*width = (int32_t)((screen_width * (int64_t)KEIUI_SCALE_ONE + scale120 / 2) / scale120);
	*height = (int32_t)((screen_height * (int64_t)KEIUI_SCALE_ONE + scale120 / 2) / scale120);
	return 0;
}

/*
 * Reports the name of the Vulkan device that shows a KL_PRESENT_VULKAN
 * window's frames (KL_VERSION 45; empty for another presenter).
 */
const char *
kl_window_device_name(
	const struct kl_window *window)
{
	/* The presenter's device. */
	return window->vulkan.device_name;
}

/*
 * Reports how long the last frame's copy, acquire, queueing and wait took,
 * in milliseconds (KL_VERSION 45, a KL_PRESENT_VULKAN window's).
 */
void
kl_window_present_times(
	const struct kl_window *window,
	struct kl_present_times *times)
{
	/* The presenter's times. */
	times->copy_ms = window->vulkan.copy_ms;
	times->acquire_ms = window->vulkan.acquire_ms;
	times->present_ms = window->vulkan.present_ms;
	times->wait_ms = window->vulkan.wait_ms;
}

/*
 * Reports whether the compositor's last configure made the window
 * fullscreen (libkeiui's version 10).
 */
int
kl_window_fullscreen(
	const struct kl_window *window)
{
	/* The state as last configured. */
	return window->fullscreen;
}

/*
 * Reports the serial of the window's last input.
 */
uint32_t
kl_window_serial(
	const struct kl_window *window)
{
	/* The serial. */
	return window->serial;
}

/*
 * Reports the serial of the last press of a button or a finger on the
 * window (a context menu opens for a press).
 */
uint32_t
kl_window_press_serial(
	const struct kl_window *window)
{
	/* The press's serial. */
	return window->press_serial;
}

/*
 * Takes the serial of an input the application heard through another
 * object (a System Menu's or a titlebar's choice), so that a selection set
 * in answer carries it.
 */
void
kl_window_set_serial(
	struct kl_window *window,
	uint32_t serial)
{
	/* The latest input's serial. */
	window->serial = serial;
}

/*
 * Reports the window's seat (for a context menu's popup).
 */
struct wl_seat *
kl_window_seat(
	const struct kl_window *window)
{
	/* The seat. */
	return window->seat;
}

/*
 * Reports the monotonic clock in microseconds (the clock of the library's
 * times).
 */
uint64_t
kl_clock_us(void)
{
	struct timespec now;

	/* The monotonic clock. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* Reports it in microseconds. */
	return (uint64_t)now.tv_sec * 1000000U + (uint64_t)now.tv_nsec / 1000U;
}

/*
 * Reports the monotonic clock in milliseconds.
 */
/*
 * Makes a toplevel window on the application's connection (a file
 * chooser's): its own globals and seat, found through a queue of its own
 * and heard on the application's default queue, a parent and a smallest
 * size.  Its first configure comes with the application's next dispatch;
 * frames are shown through shared memory.
 *
 * Returns NULL with errno set: EINVAL, EOPNOTSUPP (no compositor, shell
 * or shared memory), ENOMEM.
 */
struct kl_window *
keiui_window_open_shared(
	struct wl_display *display,
	struct xdg_toplevel *parent,
	const struct kl_window_options *options,
	uint32_t min_width,
	uint32_t min_height)
{
	struct kl_window *window;
	int error;

	/* A connection, and frames through shared memory. */
	if (display == NULL || options == NULL || options->present != KL_PRESENT_SHM) {
		errno = EINVAL;
		return NULL;
	}

	/* The record, on the application's connection. */
	window = calloc(1, sizeof(*window));
	if (window == NULL) {
		errno = ENOMEM;
		return NULL;
	}

	/* On the application's connection, with its declarative parts' models. */
	window->display = display;
	window->shared = 1;
	keiui_declare_window_init(window);

	/* The globals, the surface and its toplevel. */
	error = window_setup_shared(window, parent, options, min_width, min_height);
	if (error != 0) {
		kl_window_close(window);
		errno = error;
		return NULL;
	}

	/* Succeeded: the window waits for its first configure. */
	return window;
}

/*
 * Names who hears of the window's queued input (and of a buffer given back)
 * on another's connection, once the events that queued it are run.
 */
void
keiui_window_set_notify(
	struct kl_window *window,
	void (*notify)(void *data),
	void *data)
{
	/* The owner. */
	window->notify = notify;
	window->notify_data = data;
}

/*
 * Asks for the owner's wake-up after the events being run (one sync at a
 * time; nothing without an owner).
 */
void
keiui_window_wake(
	struct kl_window *window)
{
	int status;

	/* No owner, or a wake-up already asked for. */
	if (window->notify == NULL || window->notify_sync != NULL)
		return;

	/* A sync, whose answer comes after the events read with it. */
	window->notify_sync = wl_display_sync(window->display);
	if (window->notify_sync == NULL)
		return;
	status = wl_callback_add_listener(window->notify_sync, &woken_listener, window);
	if (status != 0) {
		wl_callback_destroy(window->notify_sync);
		window->notify_sync = NULL;
	}
}

/*
 * Makes a window of an application (kl_app_window_create): it binds what
 * it needs from the application's registry, without a search of its own,
 * and is configured when this returns.  Returns NULL with errno set as
 * kl_window_open does.
 */
struct kl_window *
keiui_window_open_app(
	struct kl_app *app,
	const struct kl_window_options *options)
{
	struct kl_window *window;
	int error;

	/* Only the three ways of showing. */
	if (options == NULL || options->present > KL_PRESENT_NONE) {
		errno = EINVAL;
		return NULL;
	}

	/* The record. */
	window = calloc(1, sizeof(*window));
	if (window == NULL) {
		errno = ENOMEM;
		return NULL;
	}

	/* On the application's connection, with its declarative parts' models. */
	window->display = app->display;
	window->shared = 1;
	keiui_declare_window_init(window);

	/* One of the application's windows from now on (its close takes it out again). */
	window->app = app;
	window->app_next = app->windows;
	app->windows = window;

	/* The globals, the surface and its first configure. */
	error = window_setup_app(window, app, options);
	if (error != 0) {
		kl_window_close(window);
		errno = error;
		return NULL;
	}

	/* Succeeded: the window can be drawn into. */
	return window;
}

uint64_t
keiui_clock_ms(void)
{
	uint64_t now;

	/* The microseconds' clock. */
	now = kl_clock_us();

	/* Reports it in milliseconds. */
	return now / 1000U;
}

/*
 * Has a window follow the compositor's scale: its surface's fractional
 * scale and viewport made, the scale heard from the compositor's next
 * events.  Returns 0 (also for a window that follows it already), or
 * ENOTSUP under a compositor without the viewporter or the fractional
 * scale (or for the desktop's surface), ENOMEM.
 */
int
keiui_window_follow_scale(
	struct kl_window *window)
{
	/* Once. */
	if (window->scale_follow)
		return 0;

	/* A window's surface, and a compositor that tells the scale. */
	if (window->surface == NULL || window->desktop != NULL)
		return ENOTSUP;
	if (window->viewporter == NULL || window->fractional_manager == NULL)
		return ENOTSUP;

	/* The surface's viewport, which shows its frames at the logical size. */
	window->viewport = wp_viewporter_get_viewport(window->viewporter, window->surface);
	if (window->viewport == NULL)
		return ENOMEM;

	/* Its fractional scale, which tells the scale (made with the surface, unless it was made before the window could follow). */
	if (window->fractional == NULL)
		window_fractional_make(window);
	if (window->fractional == NULL) {
		wp_viewport_destroy(window->viewport);
		window->viewport = NULL;
		return ENOMEM;
	}

	/*
	 * Following from now on: the frames already shown are at 100 %, which
	 * the logical size sent now shows as they are until the scale comes.
	 */
	window->scale_follow = 1;
	window_viewport_send(window);

	/* The scale the compositor preferred before is taken now (it tells it once). */
	if (window->preferred120 != 0U)
		window_scale_take(window, window->preferred120);

	/* Succeeded: the window follows the scale. */
	return 0;
}

/*
 * Makes the surface's fractional scale and hears it (the compositor tells
 * the scale it prefers for the surface, which a window that does not follow
 * it needs to tell the screen's size).  Leaves it NULL without the manager
 * or the memory.
 */
static void
window_fractional_make(
	struct kl_window *window)
{
	struct wp_fractional_scale_v1 *fractional;
	int status;

	/* A compositor that tells the scale. */
	if (window->fractional_manager == NULL || window->surface == NULL)
		return;

	/* The scale, heard. */
	fractional = wp_fractional_scale_manager_v1_get_fractional_scale(window->fractional_manager, window->surface);
	if (fractional == NULL)
		return;
	status = wp_fractional_scale_v1_add_listener(fractional, &fractional_listener, window);
	if (status != 0) {
		wp_fractional_scale_v1_destroy(fractional);
		return;
	}
	window->fractional = fractional;
}

/*
 * Reports a place or a distance the compositor gives in logical units in
 * the window's pixels (the same for a window that does not follow the
 * scale).
 */
double
keiui_window_pixels(
	const struct kl_window *window,
	double units)
{
	double pixels;

	/* A window at 100 %: the same. */
	if (!window->scale_follow)
		return units;

	/* Succeeded: times the scale. */
	pixels = keiui_scale_to_pixels(units, window->scale120);
	return pixels;
}

/*
 * Reports a point of the window's pixels in the compositor's logical units,
 * rounded to the nearest (the same for a window that does not follow the
 * scale).
 */
int32_t
keiui_window_units_point(
	const struct kl_window *window,
	int32_t pixels)
{
	int32_t units;

	/* A window at 100 %: the same. */
	if (!window->scale_follow)
		return pixels;

	/* Succeeded: over the scale. */
	units = keiui_scale_units_round(pixels, window->scale120);
	return units;
}

/*
 * Makes a rectangle of the window's pixels one of the compositor's logical
 * units that holds it whole: the left and top edges rounded down, the
 * right and bottom ones up (the same for a window that does not follow the
 * scale).
 */
void
keiui_window_units_rect(
	const struct kl_window *window,
	int32_t *x,
	int32_t *y,
	int32_t *width,
	int32_t *height)
{
	int32_t left;
	int32_t top;
	int32_t right;
	int32_t bottom;

	/* A window at 100 %: the same. */
	if (!window->scale_follow)
		return;

	/* The four edges over the scale, outwards. */
	left = keiui_scale_units_floor(*x, window->scale120);
	top = keiui_scale_units_floor(*y, window->scale120);
	right = keiui_scale_units_ceil(*x + *width, window->scale120);
	bottom = keiui_scale_units_ceil(*y + *height, window->scale120);

	/* The rectangle they bound. */
	*x = left;
	*y = top;
	*width = right - left;
	*height = bottom - top;
}

/*
 * Makes glass panels of the window's pixels the compositor's, in its
 * logical units: each rectangle held whole, its corners' radius over the
 * scale (copied as they are for a window that does not follow the scale).
 */
void
keiui_window_units_panels(
	const struct kl_window *window,
	const struct kl_glass_panel *panels,
	size_t count,
	struct kl_glass_panel *units)
{
	size_t index;

	/* Each panel. */
	for (index = 0U; index < count; index++) {
		units[index] = panels[index];
		keiui_window_units_rect(window, &units[index].x, &units[index].y, &units[index].width, &units[index].height);
		units[index].radius = keiui_window_units_point(window, panels[index].radius);
	}
}

/* Connects, binds the globals, makes the surface and its toplevel, waits for the first configure and makes the presenter; 0 or an errno value. */
static int
window_setup(
	struct kl_window *window,
	const struct kl_window_options *options)
{
	VkResult result;
	int shown;
	int status;

	/* The size the window asks for until the compositor gives one, and the key repeat's defaults. */
	window->width = options->width;
	window->height = options->height;
	window->preferred_width = options->width;
	window->preferred_height = options->height;
	window->repeat_delay = WINDOW_REPEAT_DELAY;
	window->repeat_interval = WINDOW_REPEAT_INTERVAL;
	window->present = options->present;

	/* Drawn at 100 % until the window follows the compositor's scale. */
	window->scale120 = KEIUI_SCALE_ONE;
	(void)window_scale_resize(window);

	/* The screens it hears of are its own. */
	window->outputs = &window->own_outputs;

	/* The connection. */
	window->display = wl_display_connect(options->display);
	if (window->display == NULL)
		return errno;

	/* The globals: the compositor, shared memory, the shell, the seat and the selections' managers. */
	window->registry = wl_display_get_registry(window->display);
	if (window->registry == NULL)
		return ENOMEM;
	status = wl_registry_add_listener(window->registry, &registry_listener, window);
	if (status != 0)
		return EINVAL;
	status = wl_display_roundtrip(window->display);
	if (status < 0)
		return EPROTO;

	/* The clipboard and the primary selection, through the seat (without them the window keeps its own copies). */
	keiui_clipboard_start(window);
	keiui_primary_start(window);
	keiui_text_input_start(window);

	/* And what the keys type in the text input. */
	window_input_mode_start(window);

	/* A window needs a compositor and a shell, and shared memory to show frames through it. */
	if (window->compositor == NULL || window->shell == NULL)
		return EOPNOTSUPP;
	if (window->present == KL_PRESENT_SHM && window->shm == NULL)
		return EOPNOTSUPP;

	/* The surface, its toplevel, title and identity. */
	status = window_surface(window, options, options->application);
	if (status != 0)
		return status;

	/* The on-screen keyboard's inset, where the compositor tells it (libkeiui's version 7; NULL otherwise, and nothing is told), and the editing operations of the keyboard's buttons (libkeiui's version 8): a toplevel's. */
	if (window->toplevel != NULL) {
		window->inset = kl_keyboard_inset_create(window->display, window->toplevel, window_inset, window);
		keiui_edit_start(window);
	}
	wl_surface_commit(window->surface);

	/* The first configure (and the seat's devices) before anything is drawn. */
	status = wl_display_roundtrip(window->display);
	if (status < 0)
		return EPROTO;
	if (window->configured == 0)
		return EPROTO;

	/* The size given is not news to the application. */
	window->event_count = 0;

	/* The Vulkan presenter over the surface. */
	if (window->present == KL_PRESENT_VULKAN) {
		result = keiui_present_open(&window->vulkan, window);
		if (result != VK_SUCCESS) {
			/* A GPU that cannot be used now (lost, or being reset) leaves the window with shared memory. */
			shown = window_shm_fall_back(window, "kl_window_open");
			if (!shown)
				return EIO;
		}
	}

	/* Succeeded: the window is configured. */
	window->shm_width = window->pixel_width;
	window->shm_height = window->pixel_height;
	return 0;
}

/* Finds the globals through a queue of the window's own, binds them onto the application's queue, and makes the toplevel; 0 or an errno value. */
static int
window_setup_shared(
	struct kl_window *window,
	struct xdg_toplevel *parent,
	const struct kl_window_options *options,
	uint32_t min_width,
	uint32_t min_height)
{
	struct window_found found;
	struct wl_event_queue *queue;
	struct wl_display *wrapper;
	struct wl_registry *registry;
	int status;

	/* The size it asks for, and the key repeat's defaults. */
	window->width = options->width;
	window->height = options->height;
	window->preferred_width = options->width;
	window->preferred_height = options->height;
	window->repeat_delay = WINDOW_REPEAT_DELAY;
	window->repeat_interval = WINDOW_REPEAT_INTERVAL;
	window->present = options->present;

	/* Drawn at 100 % until the window follows the compositor's scale. */
	window->scale120 = KEIUI_SCALE_ONE;
	(void)window_scale_resize(window);

	/* A queue of its own, and the display as seen from it, so that the application's events do not run meanwhile. */
	queue = wl_display_create_queue(window->display);
	if (queue == NULL)
		return ENOMEM;
	wrapper = wl_proxy_create_wrapper(window->display);
	if (wrapper == NULL) {
		wl_event_queue_destroy(queue);
		return ENOMEM;
	}

	/* What the wrapper makes lives on that queue. */
	wl_proxy_set_queue((struct wl_proxy *)wrapper, queue);

	/* The globals announced to this search alone. */
	memset(&found, 0, sizeof(found));
	registry = wl_display_get_registry(wrapper);
	if (registry == NULL) {
		wl_proxy_wrapper_destroy(wrapper);
		wl_event_queue_destroy(queue);
		return ENOMEM;
	}

	/* Each global announced is noted. */
	status = wl_registry_add_listener(registry, &search_listener, &found);
	if (status == 0)
		(void)wl_display_roundtrip_queue(window->display, queue);

	/* The compositor, shared memory and a shell of the window's own (the compositor lets it go alone). */
	if (found.compositor != 0U && found.shm != 0U && found.shell != 0U) {
		window->compositor = wl_registry_bind(registry, found.compositor, &wl_compositor_interface, found.compositor_version);
		window->shm = wl_registry_bind(registry, found.shm, &wl_shm_interface, 1U);
		window->shell = wl_registry_bind(registry, found.shell, &xdg_wm_base_interface, found.shell_version);
	}

	/* The first seat, for the window's own pointer, keyboard and touch. */
	if (found.seat != 0U)
		window->seat = wl_registry_bind(registry, found.seat, &wl_seat_interface, found.seat_version);

	/* The text input's manager, for the window's own text input. */
	if (found.text_manager != 0U)
		keiui_text_input_bind(window, registry, found.text_manager);

	/* The viewporter and the fractional scale's manager, for the window's own scale. */
	if (found.viewporter != 0U && found.fractional_manager != 0U) {
		window->viewporter = wl_registry_bind(registry, found.viewporter, &wp_viewporter_interface, 1U);
		window->fractional_manager = wl_registry_bind(registry, found.fractional_manager, &wp_fractional_scale_manager_v1_interface, 1U);
	}

	/* The decoration manager, when the compositor offers server-side decorations. */
	if (found.decoration_manager != 0U)
		window->decoration_manager = wl_registry_bind(registry, found.decoration_manager, &window_decoration_manager_interface, 1U);

	/* The cursor shape manager, when the compositor offers named cursor shapes. */
	if (found.cursor_manager != 0U)
		window->cursor_manager = wl_registry_bind(registry, found.cursor_manager, &wp_cursor_shape_manager_v1_interface, 1U);

	/* The search's objects go. */
	wl_registry_destroy(registry);
	wl_proxy_wrapper_destroy(wrapper);

	/* The bound globals hear their events on the application's queue. */
	if (window->compositor != NULL)
		wl_proxy_set_queue((struct wl_proxy *)window->compositor, NULL);
	if (window->shm != NULL)
		wl_proxy_set_queue((struct wl_proxy *)window->shm, NULL);
	if (window->shell != NULL) {
		wl_proxy_set_queue((struct wl_proxy *)window->shell, NULL);
		(void)xdg_wm_base_add_listener(window->shell, &shell_listener, window);
	}

	/* And so does the seat. */
	if (window->seat != NULL) {
		wl_proxy_set_queue((struct wl_proxy *)window->seat, NULL);
		(void)wl_seat_add_listener(window->seat, &seat_listener, window);
	}

	/* And the text input, made from its manager on the application's queue. */
	if (window->text_manager != NULL)
		wl_proxy_set_queue((struct wl_proxy *)window->text_manager, NULL);
	keiui_text_input_start(window);

	/* And what the keys type in the text input. */
	window_input_mode_start(window);

	/* And the scale's managers. */
	if (window->viewporter != NULL)
		wl_proxy_set_queue((struct wl_proxy *)window->viewporter, NULL);
	if (window->fractional_manager != NULL)
		wl_proxy_set_queue((struct wl_proxy *)window->fractional_manager, NULL);
	if (window->decoration_manager != NULL)
		wl_proxy_set_queue((struct wl_proxy *)window->decoration_manager, NULL);
	if (window->cursor_manager != NULL)
		wl_proxy_set_queue((struct wl_proxy *)window->cursor_manager, NULL);

	/* The search's queue is empty and goes. */
	wl_event_queue_destroy(queue);

	/* A window needs them all. */
	if (window->compositor == NULL || window->shm == NULL || window->shell == NULL)
		return EOPNOTSUPP;

	/* The surface, as an xdg surface. */
	window->surface = wl_compositor_create_surface(window->compositor);
	if (window->surface == NULL)
		return ENOMEM;
	window->role = xdg_wm_base_get_xdg_surface(window->shell, window->surface);
	if (window->role == NULL)
		return ENOMEM;
	status = xdg_surface_add_listener(window->role, &surface_listener, window);
	if (status != 0)
		return EINVAL;

	/* A toplevel window with its size and close request heard. */
	window->toplevel = xdg_surface_get_toplevel(window->role);
	if (window->toplevel == NULL)
		return ENOMEM;
	status = xdg_toplevel_add_listener(window->toplevel, &toplevel_listener, window);
	if (status != 0)
		return EINVAL;

	/* Its title, its application, its parent and its smallest size. */
	if (options->title != NULL)
		window_send_title(window->toplevel, options->title);
	if (options->application != NULL)
		xdg_toplevel_set_app_id(window->toplevel, options->application);
	if (parent != NULL)
		xdg_toplevel_set_parent(window->toplevel, parent);
	xdg_toplevel_set_min_size(window->toplevel, (int32_t)min_width, (int32_t)min_height);
	window->min_width = min_width;
	window->min_height = min_height;
	window_decoration_attach(window);

	/* On a plain compositor the library draws the window's title bar. */
	keiui_chrome_open(window, options->title);

	/*
	 * The library's own windows (a file chooser's, a media picker's) follow
	 * the compositor's scale whatever their parent does, from before their
	 * first configure (a compositor without it leaves them at 100 %).
	 */
	(void)keiui_window_follow_scale(window);

	/* The first commit, which asks for the first configure. */
	wl_surface_commit(window->surface);
	window->shm_width = window->pixel_width;
	window->shm_height = window->pixel_height;

	/* Succeeded: the window waits for its configure. */
	return 0;
}

/* Binds the globals from an application's registry, makes the surface and its toplevel, waits for the first configure and makes the presenter; 0 or an errno value. */
static int
window_setup_app(
	struct kl_window *window,
	struct kl_app *app,
	const struct kl_window_options *options)
{
	const char *application;
	unsigned index;
	VkResult result;
	int shown;
	int status;

	/* The size the window asks for until the compositor gives one, and the key repeat's defaults. */
	window->width = options->width;
	window->height = options->height;
	window->preferred_width = options->width;
	window->preferred_height = options->height;
	window->repeat_delay = WINDOW_REPEAT_DELAY;
	window->repeat_interval = WINDOW_REPEAT_INTERVAL;
	window->present = options->present;

	/* Drawn at 100 % until the window follows the compositor's scale. */
	window->scale120 = KEIUI_SCALE_ONE;
	(void)window_scale_resize(window);

	/* The screens it hears of are the application's. */
	window->outputs = &app->outputs;

	/* The globals the application found, bound from its registry as a window of its own connection binds them. */
	for (index = 0; index < app->global_count; index++)
		window_global(window, app->registry, app->globals[index].name, app->globals[index].interface, app->globals[index].version);

	/* The clipboard and the primary selection, through the seat (without them the window keeps its own copies). */
	keiui_clipboard_start(window);
	keiui_primary_start(window);
	keiui_text_input_start(window);

	/* And what the keys type in the text input. */
	window_input_mode_start(window);

	/* A window needs a compositor and a shell, and shared memory to show frames through it. */
	if (window->compositor == NULL || window->shell == NULL)
		return EOPNOTSUPP;
	if (window->present == KL_PRESENT_SHM && window->shm == NULL)
		return EOPNOTSUPP;

	/* The surface, its toplevel, title and identity (the application's when the options name none). */
	application = options->application;
	if (application == NULL)
		application = app->application;
	status = window_surface(window, options, application);
	if (status != 0)
		return status;

	/* The keyboard's inset and the editing operations, where the compositor has them (bound from the application's registry): a toplevel's. */
	if (window->toplevel != NULL) {
		window->inset = kl_keyboard_inset_create(window->display, window->toplevel, window_inset, window);
		keiui_edit_start(window);
	}
	wl_surface_commit(window->surface);

	/* The first configure (and the seat's devices) before anything is drawn; what it queues is not news. */
	window->app_quiet = 1;
	status = wl_display_roundtrip(window->display);
	window->app_quiet = 0;
	if (status < 0)
		return EPROTO;
	if (window->configured == 0)
		return EPROTO;

	/* The Vulkan presenter over the surface. */
	if (window->present == KL_PRESENT_VULKAN) {
		result = keiui_present_open(&window->vulkan, window);
		if (result != VK_SUCCESS) {
			/* A GPU that cannot be used now (lost, or being reset) leaves the window with shared memory. */
			shown = window_shm_fall_back(window, "kl_window_open");
			if (!shown)
				return EIO;
		}
	}

	/* Succeeded: the window is configured. */
	window->shm_width = window->pixel_width;
	window->shm_height = window->pixel_height;
	return 0;
}

/* Makes the window's surface and toplevel with its title, identity and full screen; 0 or an errno value. */
static int
window_surface(
	struct kl_window *window,
	const struct kl_window_options *options,
	const char *application)
{
	int status;

	/* The surface, and the screens it enters and leaves heard. */
	window->surface = wl_compositor_create_surface(window->compositor);
	if (window->surface == NULL)
		return ENOMEM;
	(void)wl_surface_add_listener(window->surface, &window_surface_listener, window);

	/* The desktop's surface instead of a window, with its token (KL_VERSION 46). */
	if (options->role == KL_WINDOW_ROLE_DESKTOP) {
		window->desktop = kl_desktop_create(window->display, window->surface, options->token, &desktop_listener, window);
		if (window->desktop == NULL)
			return errno;
		return 0;
	}

	/* Otherwise an xdg surface. */
	window->role = xdg_wm_base_get_xdg_surface(window->shell, window->surface);
	if (window->role == NULL)
		return ENOMEM;
	status = xdg_surface_add_listener(window->role, &surface_listener, window);
	if (status != 0)
		return EINVAL;

	/* A toplevel window with its size and close request heard. */
	window->toplevel = xdg_surface_get_toplevel(window->role);
	if (window->toplevel == NULL)
		return ENOMEM;
	status = xdg_toplevel_add_listener(window->toplevel, &toplevel_listener, window);
	if (status != 0)
		return EINVAL;

	/* The title the compositor shows and the application's identity. */
	if (options->title != NULL)
		window_send_title(window->toplevel, options->title);
	if (application != NULL)
		xdg_toplevel_set_app_id(window->toplevel, application);

	/* The full screen from the first configure, when asked (libkeiui's version 11). */
	if (options->fullscreen)
		xdg_toplevel_set_fullscreen(window->toplevel, NULL);

	/* Server-side window decorations when the compositor supports them. */
	window_decoration_attach(window);

	/* On a plain compositor without them the library draws the window's title bar. */
	keiui_chrome_open(window, options->title);

	/* The scale the compositor prefers for the surface, heard from the start (the window follows it later, or never). */
	window_fractional_make(window);

	/* Succeeded. */
	return 0;
}

/* Notes a global a window on another's connection needs. */
static void
window_search(
	void *data,
	struct wl_registry *registry,
	uint32_t name,
	const char *interface,
	uint32_t version)
{
	struct window_found *found;
	int match;

	/* The compositor, version 4 at most. */
	(void)registry;
	found = data;
	match = strcmp(interface, "wl_compositor");
	if (match == 0 && found->compositor == 0U) {
		found->compositor = name;
		found->compositor_version = version;
		if (version > 4U)
			found->compositor_version = 4U;
		return;
	}

	/* Shared memory. */
	match = strcmp(interface, "wl_shm");
	if (match == 0 && found->shm == 0U) {
		found->shm = name;
		return;
	}

	/* The shell, version 4 at most. */
	match = strcmp(interface, "xdg_wm_base");
	if (match == 0 && found->shell == 0U) {
		found->shell = name;
		found->shell_version = version;
		if (version > 4U)
			found->shell_version = 4U;
		return;
	}

	/* The text input's manager (a file chooser's fields take an input method's text). */
	match = strcmp(interface, "zwp_text_input_manager_v3");
	if (match == 0 && found->text_manager == 0U) {
		found->text_manager = name;
		return;
	}

	/* The viewporter and the fractional scale's manager (the window's own scale). */
	match = strcmp(interface, "wp_viewporter");
	if (match == 0 && found->viewporter == 0U) {
		found->viewporter = name;
		return;
	}
	match = strcmp(interface, "wp_fractional_scale_manager_v1");
	if (match == 0 && found->fractional_manager == 0U) {
		found->fractional_manager = name;
		return;
	}

	/* The decoration manager, for server-side window frames. */
	match = strcmp(interface, "zxdg_decoration_manager_v1");
	if (match == 0 && found->decoration_manager == 0U) {
		found->decoration_manager = name;
		return;
	}

	/* The cursor shape manager, for naming the pointer's shape. */
	match = strcmp(interface, "wp_cursor_shape_manager_v1");
	if (match == 0 && found->cursor_manager == 0U) {
		found->cursor_manager = name;
		return;
	}

	/* The first seat. */
	match = strcmp(interface, "wl_seat");
	if (match == 0 && found->seat == 0U) {
		found->seat = name;
		found->seat_version = version;
		if (version > WINDOW_SEAT_VERSION)
			found->seat_version = WINDOW_SEAT_VERSION;
	}
}

/* The wake-up's sync is answered: the owner runs the queued input (it may close the window). */
static void
window_woken(
	void *data,
	struct wl_callback *callback,
	uint32_t time)
{
	struct kl_window *window;

	/* The sync is used up, and another may be asked for. */
	(void)time;
	window = data;
	wl_callback_destroy(callback);
	window->notify_sync = NULL;

	/* The owner, last: nothing of the window is touched after it. */
	if (window->notify != NULL)
		window->notify(window->notify_data);
}

/*
 * Queues a new input of a kind for the library's other parts (the text
 * input); NULL when the queue is full.
 */
struct kl_window_event *
keiui_window_push(
	struct kl_window *window,
	unsigned kind)
{
	struct kl_window_event *event;

	/* As the window's own inputs. */
	event = window_push(window, kind);
	return event;
}

/*
 * Gives the window a content size the library's title bar chose without a
 * configure; the application hears of it as of a resize.
 */
void
keiui_window_content(
	struct kl_window *window,
	uint32_t width,
	uint32_t height)
{
	/* The same size changes nothing. */
	if (width == window->width && height == window->height)
		return;

	/* The new size and its pixels, and the application's redraw. */
	window->width = width;
	window->height = height;
	(void)window_scale_resize(window);

	/*
	 * The surface's logical size and geometry go before the application
	 * draws: a program with its own presenter sends no frame through the
	 * library, and its next commit takes them.
	 */
	window_viewport_send(window);
	(void)window_push(window, KL_WINDOW_RESIZE);
}

/*
 * Finds the newest input queued for the window when it is a motion of the
 * window with nothing queued after it (keiui_motion_merges); NULL
 * otherwise, or while the window's input is kept from the queue.
 */
static struct kl_window_event *
window_newest_motion(
	struct kl_window *window)
{
	struct kl_app_event *queued;
	struct kl_window_event *input;
	unsigned slot;
	int merges;

	/* A window of an application: the application's queue, nothing while it is made. */
	if (window->app != NULL) {
		if (window->app_quiet)
			return NULL;
		if (window->app->event_count == 0U)
			return NULL;
		slot = (window->app->event_first + window->app->event_count - 1U) % KEIUI_APP_EVENTS;
		queued = &window->app->events[slot];
		merges = keiui_motion_merges(queued->kind, queued->window, queued->input.kind, window);
		if (!merges)
			return NULL;
		return &queued->input;
	}

	/* A window of its own: its own queue. */
	if (window->event_count == 0U)
		return NULL;
	slot = (window->event_first + window->event_count - 1U) % KEIUI_WINDOW_EVENTS;
	input = &window->events[slot];
	merges = keiui_motion_merges(KL_APP_WINDOW, window, input->kind, window);
	if (!merges)
		return NULL;

	/* Succeeded: the motion the new one moves. */
	return input;
}

/*
 * Sends a window's title, its start alone when it is longer than a message
 * may be.
 */
static void
window_send_title(
	struct xdg_toplevel *toplevel,
	const char *title)
{
	char part[WINDOW_TITLE_SIZE];
	size_t cursor;
	size_t length;

	/* The start of the title, cut where a character starts. */
	cursor = 0;
	keiui_text_cut(title, &cursor, part, sizeof(part), &length);

	/* The request, sent with the next flush. */
	xdg_toplevel_set_title(toplevel, part);
}

/*
 * Queues a new input of a kind at the pointer's place with the modifiers
 * held; NULL when the queue is full (the input is dropped).
 */
static struct kl_window_event *
window_push(
	struct kl_window *window,
	unsigned kind)
{
	struct kl_window_event *event;
	unsigned slot;

	/* A window of an application queues on the application's queue (nothing while it is made). */
	if (window->app != NULL) {
		if (window->app_quiet)
			return NULL;
		event = keiui_app_push(window->app, window);
		if (event == NULL)
			return NULL;
	} else {
		/* A full queue drops the input (the user is far ahead of the program). */
		if (window->event_count == KEIUI_WINDOW_EVENTS)
			return NULL;

		/* The slot after the last one queued. */
		slot = (window->event_first + window->event_count) % KEIUI_WINDOW_EVENTS;
		window->event_count++;
		event = &window->events[slot];
	}

	/* An input that does not wait has the next frame drawn at once (KL_PACING_FRAME). */
	keiui_pace_input(&window->pace, kind);

	/* The input, with what every input carries. */
	memset(event, 0, sizeof(*event));
	event->kind = kind;
	event->x = window->pointer_x;
	event->y = window->pointer_y;
	event->modifiers = window->modifiers;
	event->serial = window->serial;
	event->arrival_us = kl_clock_us();
	event->time_us = event->arrival_us;

	/* One input more for the trace of the frames. */
	if (window->trace != NULL)
		keiui_trace_input(window->trace, event->arrival_us, 0);

	/* The owner of a window on another's connection hears of it after the events being run. */
	keiui_window_wake(window);

	/* Reports the queued input for its details. */
	return event;
}

/* Binds the compositor, shared memory, the shell, the clipboard's and the primary selection's managers, and the first seat. */
static void
window_global(
	void *data,
	struct wl_registry *registry,
	uint32_t name,
	const char *interface,
	uint32_t version)
{
	struct kl_window *window;
	int match;

	/* Keiland's compositor draws the title bar itself: noted for chrome.h, not bound. */
	window = data;
	match = strcmp(interface, "kl_titlebar_manager_v1");
	if (match == 0) {
		window->keiland = 1;
		return;
	}

	/* The compositor makes surfaces; version 4 is enough. */
	match = strcmp(interface, "wl_compositor");
	if (match == 0 && window->compositor == NULL) {
		if (version > 4U)
			version = 4U;
		window->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, version);
		return;
	}

	/* The content type manager, bound for a window that tells what it shows. */
	match = strcmp(interface, "wp_content_type_manager_v1");
	if (match == 0 && window->content_manager == NULL) {
		window->content_manager = wl_registry_bind(registry, name, &wp_content_type_manager_v1_interface, 1U);
		return;
	}

	/* The cursor shape manager, bound for a window that names its pointer's shape. */
	match = strcmp(interface, "wp_cursor_shape_manager_v1");
	if (match == 0 && window->cursor_manager == NULL) {
		window->cursor_manager = wl_registry_bind(registry, name, &wp_cursor_shape_manager_v1_interface, 1U);
		return;
	}

	/* The shell gives the surface its window role; version 4 tells the largest size the window may choose. */
	match = strcmp(interface, "xdg_wm_base");
	if (match == 0 && window->shell == NULL) {
		if (version > 4U)
			version = 4U;
		window->shell = wl_registry_bind(registry, name, &xdg_wm_base_interface, version);
		if (window->shell != NULL)
			(void)xdg_wm_base_add_listener(window->shell, &shell_listener, window);
		return;
	}

	/* Shared memory, for frames shown through it. */
	match = strcmp(interface, "wl_shm");
	if (match == 0 && window->shm == NULL) {
		window->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1U);
		return;
	}

	/* The clipboard's manager. */
	match = strcmp(interface, "wl_data_device_manager");
	if (match == 0 && window->data_manager == NULL) {
		keiui_clipboard_bind(window, registry, name, version);
		return;
	}

	/* The tablet manager, bound for a window that takes a pen tablet's tools (tablet.c). */
	match = strcmp(interface, "zwp_tablet_manager_v2");
	if (match == 0 && window->tablet_manager == NULL) {
		keiui_tablet_bind(window, registry, name);
		return;
	}

	/* The text input's manager (an input method's and the on-screen keyboard's text). */
	match = strcmp(interface, "zwp_text_input_manager_v3");
	if (match == 0 && window->text_manager == NULL) {
		keiui_text_input_bind(window, registry, name);
		return;
	}

	/* The primary selection's manager. */
	match = strcmp(interface, "zwp_primary_selection_device_manager_v1");
	if (match == 0 && window->primary_manager == NULL) {
		keiui_primary_bind(window, registry, name);
		return;
	}

	/* The viewporter and the fractional scale's manager, for a window that follows the compositor's scale (KL_VERSION 114). */
	match = strcmp(interface, "wp_viewporter");
	if (match == 0 && window->viewporter == NULL) {
		window->viewporter = wl_registry_bind(registry, name, &wp_viewporter_interface, 1U);
		return;
	}
	match = strcmp(interface, "wp_fractional_scale_manager_v1");
	if (match == 0 && window->fractional_manager == NULL) {
		window->fractional_manager = wl_registry_bind(registry, name, &wp_fractional_scale_manager_v1_interface, 1U);
		return;
	}

	/* The decoration manager, for server-side window frames. */
	match = strcmp(interface, "zxdg_decoration_manager_v1");
	if (match == 0 && window->decoration_manager == NULL) {
		window->decoration_manager = wl_registry_bind(registry, name, &window_decoration_manager_interface, 1U);
		return;
	}

	/* The buffer factory, whose overlay tells what a video under the window may be (KL_VERSION 119). */
	match = strcmp(interface, "kl_gpu_buffer_v1");
	if (match == 0 && window->video_factory == NULL) {
		window_video_bind(window, registry, name, version);
		return;
	}

	/* The sub-compositor, for the surface the video is shown in. */
	match = strcmp(interface, "wl_subcompositor");
	if (match == 0 && window->subcompositor == NULL) {
		window->subcompositor = wl_registry_bind(registry, name, &wl_subcompositor_interface, 1U);
		return;
	}

	/* A screen, whose mode an application may show (KL_VERSION 45): a window of an application hears of the application's, a window of its own connection binds its own. */
	match = strcmp(interface, "wl_output");
	if (match == 0) {
		if (window->app == NULL)
			keiui_outputs_bind(&window->own_outputs, registry, name);
		return;
	}

	/* The seat gives the pointer and the keyboard. */
	match = strcmp(interface, "wl_seat");
	if (match == 0 && window->seat == NULL) {
		if (version > WINDOW_SEAT_VERSION)
			version = WINDOW_SEAT_VERSION;
		window->seat = wl_registry_bind(registry, name, &wl_seat_interface, version);
		if (window->seat != NULL)
			(void)wl_seat_add_listener(window->seat, &seat_listener, window);
	}
}

/* A screen going away leaves its slot; any other global does not matter to a window that already bound what it needs. */
static void
window_global_remove(
	void *data,
	struct wl_registry *registry,
	uint32_t name)
{
	struct kl_window *window;
	unsigned slot;

	/* Only a window of its own connection keeps screens of its own. */
	(void)registry;
	window = data;
	if (window->app != NULL)
		return;

	/* The screen's slot is free, and the window is no longer on it. */
	slot = keiui_outputs_remove(&window->own_outputs, name);
	if (slot != KEIUI_OUTPUTS)
		window->entered_serial[slot] = 0U;
}

/* Answers the compositor's liveness check. */
static void
window_ping(
	void *data,
	struct xdg_wm_base *shell,
	uint32_t serial)
{
	/* The same serial back. */
	(void)data;
	xdg_wm_base_pong(shell, serial);
}

/* Acknowledges a configure; the next frame is drawn at the size it gave. */
static void
window_configure(
	void *data,
	struct xdg_surface *surface,
	uint32_t serial)
{
	struct kl_window *window;
	int deferred;
	int resized;

	/* The toplevel's part of this configure: whether it changed the size. */
	window = data;
	resized = window->configure_resized;
	window->configure_resized = 0;

	/*
	 * A window that defers its configures leaves one that changes the
	 * size waiting for the application, and one that changes nothing while
	 * another waits (it is acknowledged with that one); its first configure
	 * is never left waiting.
	 */
	deferred = 0;
	if (window->configure_deferred && window->configured != 0) {
		if (resized || window->configure_waiting)
			deferred = 1;
	}

	/* Waiting: the latest serial, and one more size change when this one changed it. */
	if (deferred) {
		window->configure_waiting = 1;
		window->configure_serial = serial;
		if (resized)
			window->configure_sizes++;
	} else {
		/* The acknowledgement comes before any image of the new state, with the surface's logical size (a window that follows the scale). */
		xdg_surface_ack_configure(surface, serial);
		window_viewport_send(window);
	}

	/* A configure that changed nothing may be the compositor's call to draw again after the GPU was reset: a window that lost it draws (and lets go of it). */
	if (!resized && window->configured != 0)
		(void)window_lost_check(window);

	/* The window is configured, and its owner woken. */
	window->configured = 1;
	keiui_window_wake(window);
}

/* Takes the size the compositor gives; a zero size keeps the window's own, within the bounds. */
static void
window_toplevel_configure(
	void *data,
	struct xdg_toplevel *toplevel,
	int32_t width,
	int32_t height,
	struct wl_array *states)
{
	struct kl_window *window;
	const uint32_t *state;
	size_t count;
	size_t index;
	int was_fullscreen;
	int was_maximized;
	int resized;

	/* Whether the compositor made the window fullscreen or maximized (the other states change nothing here). */
	(void)toplevel;
	window = data;
	was_fullscreen = window->fullscreen;
	was_maximized = window->maximized;
	window->fullscreen = 0;
	window->maximized = 0;
	state = states->data;
	count = states->size / sizeof(uint32_t);
	for (index = 0; index < count; index++) {
		/* The fullscreen and maximized states among the window's states. */
		if (state[index] == XDG_TOPLEVEL_STATE_FULLSCREEN)
			window->fullscreen = 1;
		if (state[index] == XDG_TOPLEVEL_STATE_MAXIMIZED)
			window->maximized = 1;
	}

	/* On a plain compositor the library's title bar takes its height out of the size given. */
	keiui_chrome_content(window, &width, &height);

	/* A width left to the window is the one it would like, within the compositor's bounds. */
	if (width <= 0) {
		width = (int32_t)window->preferred_width;
		if (window->bounds_width > 0U && window->preferred_width > window->bounds_width)
			width = (int32_t)window->bounds_width;
	}

	/* And so is a height. */
	if (height <= 0) {
		height = (int32_t)window->preferred_height;
		if (window->bounds_height > 0U && window->preferred_height > window->bounds_height)
			height = (int32_t)window->bounds_height;
	}

	/* A new width marks the window resized. */
	resized = 0;
	if (width > 0 && (uint32_t)width != window->width) {
		window->width = (uint32_t)width;
		resized = 1;
	}

	/* And so does a new height. */
	if (height > 0 && (uint32_t)height != window->height) {
		window->height = (uint32_t)height;
		resized = 1;
	}

	/* The size in pixels follows. */
	(void)window_scale_resize(window);

	/* The library's title bar is drawn for these states and this width. */
	keiui_chrome_configure(window, states);

	/* The application hears of a new size, and of a window fullscreened, maximized or no longer (it may lay out otherwise). */
	if (was_fullscreen != window->fullscreen)
		resized = 1;
	if (was_maximized != window->maximized)
		resized = 1;
	if (resized)
		(void)window_push(window, KL_WINDOW_RESIZE);

	/* The surface's configure that ends this one learns whether it may wait (a deferring window's). */
	window->configure_resized = resized;
}

/* The compositor asks the window to close (its close button). */
static void
window_toplevel_close(
	void *data,
	struct xdg_toplevel *toplevel)
{
	struct kl_window *window;

	/* The application decides (it may ask about unsaved work first). */
	(void)toplevel;
	window = data;
	(void)window_push(window, KL_WINDOW_CLOSE);
}

/* Keeps the largest size the compositor lets the window choose for itself (0: not known). */
static void
window_toplevel_bounds(
	void *data,
	struct xdg_toplevel *toplevel,
	int32_t width,
	int32_t height)
{
	struct kl_window *window;

	/* The width, when known. */
	(void)toplevel;
	window = data;
	window->bounds_width = 0U;
	if (width > 0)
		window->bounds_width = (uint32_t)width;

	/* The height, when known. */
	window->bounds_height = 0U;
	if (height > 0)
		window->bounds_height = (uint32_t)height;
}

/* Takes the seat's pointer, keyboard and touch screen when it has them. */
static void
window_seat_capabilities(
	void *data,
	struct wl_seat *seat,
	uint32_t capabilities)
{
	struct kl_window *window;
	uint32_t pointer_version;

	/* The library's title bar has input devices of its own (chrome.h). */
	window = data;
	keiui_chrome_seat(window, seat, capabilities);

	/* A pointer, created when offered and released with its cursor shape device when gone. */
	if ((capabilities & WL_SEAT_CAPABILITY_POINTER) != 0U) {
		/* Creates the pointer once when the seat begins offering one. */
		if (window->pointer == NULL) {
			window->pointer = wl_seat_get_pointer(seat);
			if (window->pointer != NULL)
				(void)wl_pointer_add_listener(window->pointer, &pointer_listener, window);
		}
	} else if (window->pointer != NULL) {
		/* Destroys the cursor shape device before releasing the pointer it named. */
		window_cursor_device_destroy(window);
		pointer_version = wl_pointer_get_version(window->pointer);
		if (pointer_version >= WL_POINTER_RELEASE_SINCE_VERSION) {
			wl_pointer_release(window->pointer);
		} else {
			wl_pointer_destroy(window->pointer);
		}

		/* Clears the pointer state until the seat offers a pointer again. */
		window->pointer = NULL;
		window->pointer_ours = 0;
		window->pointer_buttons = 0U;
	}

	/* A keyboard, once. */
	if ((capabilities & WL_SEAT_CAPABILITY_KEYBOARD) != 0U && window->keyboard == NULL) {
		window->keyboard = wl_seat_get_keyboard(seat);
		if (window->keyboard != NULL)
			(void)wl_keyboard_add_listener(window->keyboard, &keyboard_listener, window);
	}

	/* A touch screen, once. */
	if ((capabilities & WL_SEAT_CAPABILITY_TOUCH) != 0U && window->touch == NULL) {
		window->touch = wl_seat_get_touch(seat);
		if (window->touch != NULL)
			(void)wl_touch_add_listener(window->touch, &touch_listener, window);
	}
}

/* The seat's name is not used. */
static void
window_seat_name(
	void *data,
	struct wl_seat *seat,
	const char *name)
{
	/* Nothing to do. */
	(void)data;
	(void)seat;
	(void)name;
}

/* The pointer comes over the window: a motion to where it is. */
static void
window_pointer_enter(
	void *data,
	struct wl_pointer *pointer,
	uint32_t serial,
	struct wl_surface *surface,
	wl_fixed_t x,
	wl_fixed_t y)
{
	struct kl_window *window;

	/* Another surface of the program (the file chooser's) is not the window's. */
	(void)pointer;
	window = data;
	window->pointer_ours = 0;
	if (surface == NULL || surface != window->surface)
		return;
	window->pointer_ours = 1;

	/* The pointer's place in the window's pixels, as a motion. */
	window->serial = serial;
	window->pointer_enter_serial = serial;
	window->pointer_x = keiui_window_pixels(window, wl_fixed_to_double(x));
	window->pointer_y = keiui_window_pixels(window, wl_fixed_to_double(y));

	/* Restores a non-arrow cursor shape for this enter serial. */
	if (window->cursor_shape != KL_CURSOR_ARROW)
		(void)window_cursor_apply(window, window->cursor_shape);

	/* Queues the arrival as a motion at the entry point. */
	(void)window_push(window, KL_WINDOW_MOTION);
}

/* The pointer leaves the window. */
static void
window_pointer_leave(
	void *data,
	struct wl_pointer *pointer,
	uint32_t serial,
	struct wl_surface *surface)
{
	struct kl_window *window;

	/* Only leaving the window's own surface matters. */
	(void)pointer;
	(void)serial;
	window = data;
	if (surface == NULL || surface != window->surface)
		return;
	window->pointer_ours = 0;

	/* The view hears that the pointer left. */
	(void)window_push(window, KL_WINDOW_LEAVE);
}

/* The pointer moves over the window. */
static void
window_pointer_motion(
	void *data,
	struct wl_pointer *pointer,
	uint32_t time,
	wl_fixed_t x,
	wl_fixed_t y)
{
	struct kl_window *window;
	struct kl_window_event *event;

	/* Only over the window's own surface. */
	(void)pointer;
	window = data;
	if (!window->pointer_ours)
		return;

	/* The new place, in the window's pixels. */
	window->pointer_x = keiui_window_pixels(window, wl_fixed_to_double(x));
	window->pointer_y = keiui_window_pixels(window, wl_fixed_to_double(y));

	/*
	 * A window that asked for its motions merged (KL_PACING_MOTION): a
	 * motion queued last, with nothing after it, moves to the new place
	 * instead of a motion more being queued.
	 */
	event = NULL;
	if ((window->pacing & KL_PACING_MOTION) != 0U)
		event = window_newest_motion(window);
	if (event != NULL) {
		event->x = window->pointer_x;
		event->y = window->pointer_y;
		event->modifiers = window->modifiers;
		event->serial = window->serial;
		event->arrival_us = kl_clock_us();
		event->time_us = event->arrival_us;
		keiui_window_stamp(event, time);
		if (window->trace != NULL) {
			keiui_trace_input(window->trace, event->arrival_us, 1);
			keiui_trace_stamp(window->trace, event->time_us);
		}
		keiui_window_wake(window);
		return;
	}

	/* The new place, as a motion at the compositor's time (libkeiui's version 11: a stroke's samples keep their times). */
	event = window_push(window, KL_WINDOW_MOTION);
	if (event == NULL)
		return;
	keiui_window_stamp(event, time);

	/* The compositor's time of the motion, for the trace of the frames. */
	if (window->trace != NULL)
		keiui_trace_stamp(window->trace, event->time_us);
}

/* A pointer button is pressed or let go. */
static void
window_pointer_button(
	void *data,
	struct wl_pointer *pointer,
	uint32_t serial,
	uint32_t time,
	uint32_t button,
	uint32_t state)
{
	struct kl_window *window;
	struct kl_window_event *event;
	uint32_t bit;

	/* Only over the window's own surface, or the release of a button pressed there. */
	(void)pointer;
	window = data;
	bit = 0U;
	if (button >= KL_BUTTON_LEFT && button - KL_BUTTON_LEFT < 32U)
		bit = 1U << (button - KL_BUTTON_LEFT);
	if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
		if (!window->pointer_ours)
			return;
		window->pointer_buttons |= bit;
	} else {
		if (!window->pointer_ours && (window->pointer_buttons & bit) == 0U)
			return;
		window->pointer_buttons &= ~bit;
	}

	/* The button as an input at the compositor's time; its serial may set a selection. */
	window->serial = serial;
	if (state == WL_POINTER_BUTTON_STATE_PRESSED)
		window->press_serial = serial;
	event = window_push(window, KL_WINDOW_BUTTON);
	if (event == NULL)
		return;
	keiui_window_stamp(event, time);
	event->code = button;
	event->pressed = 0;
	if (state == WL_POINTER_BUTTON_STATE_PRESSED)
		event->pressed = 1;
}

/* The wheel turns: scrolling in pixels, down and right positive. */
static void
window_pointer_axis(
	void *data,
	struct wl_pointer *pointer,
	uint32_t time,
	uint32_t axis,
	wl_fixed_t value)
{
	struct kl_window *window;
	struct kl_window_event *event;
	double scale;

	/* Only over the window's own surface. */
	(void)pointer;
	window = data;
	if (!window->pointer_ours)
		return;

	/* A wheel's units are scaled up; fingers and a continuous source send pixels. */
	scale = WINDOW_SCROLL_SCALE;
	if (window->axis_source == KL_AXIS_SOURCE_FINGER) {
		scale = 1.0;
	} else if (window->axis_source == KL_AXIS_SOURCE_CONTINUOUS) {
		scale = 1.0;
	}

	/*
	 * The distance, scaled to the window's pixels, on its axis, with its
	 * fraction (a touch pad's fingers move less than a pixel at a time), its
	 * source and the compositor's time.
	 */
	event = window_push(window, KL_WINDOW_AXIS);
	if (event == NULL)
		return;
	keiui_window_stamp(event, time);
	event->axis_source = window->axis_source;
	if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
		event->dy = keiui_window_pixels(window, wl_fixed_to_double(value)) * scale;
	else
		event->dx = keiui_window_pixels(window, wl_fixed_to_double(value)) * scale;
}

/* A group of pointer events ends (each was queued as it came): the next frame's scrolling is a wheel's until told. */
static void
window_pointer_frame(
	void *data,
	struct wl_pointer *pointer)
{
	struct kl_window *window;

	/* The frame's scrolling is over. */
	(void)pointer;
	window = data;
	window->axis_source = KL_AXIS_SOURCE_WHEEL;
	window->axis_stopped = 0;
}

/* What the frame's scrolling comes from: a wheel, a touch pad's fingers, or something continuous. */
static void
window_pointer_axis_source(
	void *data,
	struct wl_pointer *pointer,
	uint32_t source)
{
	struct kl_window *window;

	/* The source the frame's axis events carry. */
	(void)pointer;
	window = data;
	window->axis_source = KL_AXIS_SOURCE_WHEEL;
	if (source == WL_POINTER_AXIS_SOURCE_FINGER)
		window->axis_source = KL_AXIS_SOURCE_FINGER;
	else if (source == WL_POINTER_AXIS_SOURCE_CONTINUOUS)
		window->axis_source = KL_AXIS_SOURCE_CONTINUOUS;
}

/* The fingers' scrolling ends: one KL_WINDOW_AXIS_STOP for the frame, however many axes stop in it. */
static void
window_pointer_axis_stop(
	void *data,
	struct wl_pointer *pointer,
	uint32_t time,
	uint32_t axis)
{
	struct kl_window *window;
	struct kl_window_event *event;

	/* Only over the window's own surface, and once a frame. */
	(void)pointer;
	(void)axis;
	window = data;
	if (!window->pointer_ours || window->axis_stopped)
		return;
	window->axis_stopped = 1;

	/* The end, at the compositor's time. */
	event = window_push(window, KL_WINDOW_AXIS_STOP);
	if (event == NULL)
		return;
	keiui_window_stamp(event, time);
	event->axis_source = window->axis_source;
}

/* The wheel's notches are not used (the axis value already says how far). */
static void
window_pointer_axis_discrete(
	void *data,
	struct wl_pointer *pointer,
	uint32_t axis,
	int32_t discrete)
{
	/* Nothing to do. */
	(void)data;
	(void)pointer;
	(void)axis;
	(void)discrete;
}

/*
 * Compiles the compositor's XKB keymap with libxkbcommon when available;
 * otherwise closes the descriptor and falls back to the built-in US layout.
 */
static void
window_keyboard_keymap(
	void *data,
	struct wl_keyboard *keyboard,
	uint32_t format,
	int32_t fd,
	uint32_t size)
{
	struct kl_window *window;
	void *mapped;
	struct xkb_keymap *keymap;
	struct xkb_state *state;

	(void)keyboard;
	window = data;
	if (fd < 0)
		return;

	/* Only XKB v1 text keymaps are compiled; any other format is closed. */
	if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || size == 0U) {
		(void)close(fd);
		return;
	}

	/* Load libxkbcommon lazily; without it the built-in US layout remains active. */
	if (window_xkb_open(window) != 0) {
		(void)close(fd);
		return;
	}

	/* Map the keymap descriptor read-only and compile it. */
	mapped = mmap(NULL, (size_t)size, PROT_READ, MAP_PRIVATE, fd, 0);
	(void)close(fd);
	if (mapped == MAP_FAILED)
		return;

	keymap = window->xkb->keymap_new_from_string(
		window->xkb->context,
		(const char *)mapped,
		WINDOW_XKB_KEYMAP_FORMAT_TEXT_V1,
		0U);
	(void)munmap(mapped, (size_t)size);
	if (keymap == NULL)
		return;

	state = window->xkb->state_new(keymap);
	if (state == NULL) {
		window->xkb->keymap_unref(keymap);
		return;
	}

	/* Replace any previous keymap and state atomically. */
	if (window->xkb->state != NULL)
		window->xkb->state_unref(window->xkb->state);
	if (window->xkb->keymap != NULL)
		window->xkb->keymap_unref(window->xkb->keymap);
	window->xkb->keymap = keymap;
	window->xkb->state = state;
}

/* Focus arrives: no key is held yet as far as the window is concerned, and the application hears of it. */
static void
window_keyboard_enter(
	void *data,
	struct wl_keyboard *keyboard,
	uint32_t serial,
	struct wl_surface *surface,
	struct wl_array *keys)
{
	struct kl_window *window;
	struct kl_window_event *event;
	int framed;

	/* Keys already held when focus came are not pressed again. */
	(void)keyboard;
	(void)keys;
	window = data;
	window->repeat_key = 0U;

	/* Another surface of the program (the file chooser's) has the keys, not the window; the library's title bar is the window's. */
	window->keyboard_ours = 0;
	framed = keiui_chrome_owns(window, surface);
	if (surface == NULL || (surface != window->surface && !framed))
		return;
	window->keyboard_ours = 1;
	window->serial = serial;

	/* The focus came. */
	event = window_push(window, KL_WINDOW_FOCUS);
	if (event != NULL)
		event->pressed = 1;
}

/* Focus leaves: nothing repeats any more. */
static void
window_keyboard_leave(
	void *data,
	struct wl_keyboard *keyboard,
	uint32_t serial,
	struct wl_surface *surface)
{
	struct kl_window *window;
	int framed;

	/* Only leaving the window's own surface or its title bar matters. */
	(void)keyboard;
	(void)serial;
	window = data;
	framed = keiui_chrome_owns(window, surface);
	if (surface == NULL || (surface != window->surface && !framed))
		return;
	window->keyboard_ours = 0;

	/* The held key stops repeating, and modifiers are forgotten. */
	window->repeat_key = 0U;
	window->modifiers = 0U;

	/* The focus went. */
	(void)window_push(window, KL_WINDOW_FOCUS);
}

/* A key is pressed (it repeats while held) or let go. */
static void
window_keyboard_key(
	void *data,
	struct wl_keyboard *keyboard,
	uint32_t serial,
	uint32_t time,
	uint32_t key,
	uint32_t state)
{
	struct kl_window *window;
	struct kl_window_event *event;
	int modifier;

	/* Only while the window's own surface has the keys. */
	(void)keyboard;
	(void)time;
	window = data;
	if (!window->keyboard_ours)
		return;

	/* The key as an input; its serial may set a selection. */
	window->serial = serial;
	event = window_push(window, KL_WINDOW_KEY);
	if (event != NULL) {
		event->code = key;
		event->pressed = 0;
		if (state == WL_KEYBOARD_KEY_STATE_PRESSED) {
			event->pressed = 1;
			window_xkb_text(window, key, event->text, sizeof(event->text));
		}
		keiui_edit_key(window, event);
	}

	/* A release of the repeating key stops it. */
	if (state != WL_KEYBOARD_KEY_STATE_PRESSED) {
		if (key == window->repeat_key)
			window->repeat_key = 0U;
		return;
	}

	/* A key that is not a modifier repeats while held (unless the application turned the repeat off). */
	modifier = window_modifier_key(key);
	if (modifier == 0 && !window->repeat_off) {
		window->repeat_key = key;
		window->repeat_at = keiui_clock_ms() + window->repeat_delay;
	}
}

/* Keeps the modifiers held, in the window's own bits and XKB state. */
static void
window_keyboard_modifiers(
	void *data,
	struct wl_keyboard *keyboard,
	uint32_t serial,
	uint32_t depressed,
	uint32_t latched,
	uint32_t locked,
	uint32_t group)
{
	struct kl_window *window;

	/* Update the XKB state when a keymap is active. */
	(void)keyboard;
	(void)serial;
	window = data;
	if (window->xkb != NULL && window->xkb->state != NULL) {
		(void)window->xkb->state_update_mask(
			window->xkb->state,
			depressed,
			latched,
			locked,
			0U,
			0U,
			group);
	}

	window->modifiers = 0U;
	if ((depressed & WINDOW_WAYLAND_SHIFT) != 0U)
		window->modifiers |= KL_MOD_SHIFT;
	if ((depressed & WINDOW_WAYLAND_CTRL) != 0U)
		window->modifiers |= KL_MOD_CTRL;
	if ((depressed & WINDOW_WAYLAND_ALT) != 0U)
		window->modifiers |= KL_MOD_ALT;
	if ((depressed & WINDOW_WAYLAND_SUPER) != 0U)
		window->modifiers |= KL_MOD_SUPER;
}

/* Takes the compositor's repeat rate and delay, when it gives a rate. */
static void
window_keyboard_repeat(
	void *data,
	struct wl_keyboard *keyboard,
	int32_t rate,
	int32_t delay)
{
	struct kl_window *window;

	/* A positive rate is keys per second. */
	(void)keyboard;
	window = data;
	if (rate > 0)
		window->repeat_interval = 1000U / (uint32_t)rate;

	/* A rate past 1000 a second repeats every millisecond (an interval of 0 would never advance). */
	if (window->repeat_interval == 0U)
		window->repeat_interval = 1U;
	if (delay > 0)
		window->repeat_delay = (uint32_t)delay;
}

/* Tells whether a key is a modifier (which does not repeat). */
static int
window_modifier_key(
	uint32_t key)
{
	/* The shifts, controls, alts, metas and caps lock. */
	switch (key) {
	case WINDOW_KEY_LEFTCTRL:
	case WINDOW_KEY_RIGHTCTRL:
	case WINDOW_KEY_LEFTSHIFT:
	case WINDOW_KEY_RIGHTSHIFT:
	case WINDOW_KEY_LEFTALT:
	case WINDOW_KEY_RIGHTALT:
	case WINDOW_KEY_LEFTMETA:
	case WINDOW_KEY_RIGHTMETA:
	case WINDOW_KEY_CAPSLOCK:
		return 1;
	default:
		break;
	}

	/* Every other key repeats. */
	return 0;
}

/* Queues a touch input with its time turned into the monotonic clock's microseconds. */
static void
window_touch_push(
	struct kl_window *window,
	unsigned kind,
	uint32_t time,
	int32_t id,
	wl_fixed_t x,
	wl_fixed_t y)
{
	struct kl_window_event *event;

	/* The input; a full queue drops it. */
	event = window_push(window, kind);
	if (event == NULL)
		return;
	event->id = id;
	event->x = keiui_window_pixels(window, wl_fixed_to_double(x));
	event->y = keiui_window_pixels(window, wl_fixed_to_double(y));

	/* The event's time (a cancel has none: the reading's). */
	if (kind != KL_WINDOW_TOUCH_CANCEL)
		keiui_window_stamp(event, time);
}

/*
 * Sets an input's time from the compositor's (milliseconds of the
 * monotonic clock, the low 32 bits) by how far it is behind the reading;
 * a time far behind or ahead of it is another clock's, and the reading's
 * time stays.
 */
void
keiui_window_stamp(
	struct kl_window_event *event,
	uint32_t time)
{
	uint64_t arrival_ms;
	uint32_t behind;

	/* How far the compositor's time is behind the reading, modulo 2^32 milliseconds. */
	arrival_ms = event->arrival_us / 1000U;
	behind = (uint32_t)arrival_ms - time;

	/* Another clock, or a time ahead: the reading's time stays. */
	if (behind > WINDOW_TOUCH_BEHIND)
		return;

	/* The compositor's time, in microseconds of the full clock. */
	event->time_us = (arrival_ms - behind) * 1000U;
}

/* A finger touches the window. */
static void
window_touch_down(
	void *data,
	struct wl_touch *touch,
	uint32_t serial,
	uint32_t time,
	struct wl_surface *surface,
	int32_t id,
	wl_fixed_t x,
	wl_fixed_t y)
{
	struct kl_window *window;

	/*
	 * A finger that touches is not down anywhere else: one remembered by
	 * this number lifted unheard, as its surface went while it was down (a
	 * popup's).
	 */
	(void)touch;
	window = data;
	(void)window_touch_foreign(window, id, 1);

	/* A finger on another surface of the program (the file chooser's) is remembered and left alone. */
	if (surface == NULL || surface != window->surface) {
		if (window->foreign_count < KEIUI_WINDOW_FOREIGN) {
			window->foreign[window->foreign_count] = id;
			window->foreign_count++;
		}

		/* The chooser follows it itself. */
		return;
	}

	/* Queued, its serial kept for a long press's context menu. */
	window->serial = serial;
	window->press_serial = serial;
	window_touch_push(window, KL_WINDOW_TOUCH_DOWN, time, id, x, y);
}

/* A finger lifts. */
static void
window_touch_up(
	void *data,
	struct wl_touch *touch,
	uint32_t serial,
	uint32_t time,
	int32_t id)
{
	int foreign;

	/* A finger of another surface is forgotten, not queued. */
	(void)touch;
	(void)serial;
	foreign = window_touch_foreign(data, id, 1);
	if (foreign)
		return;

	/* Queued, with no place. */
	window_touch_push(data, KL_WINDOW_TOUCH_UP, time, id, 0, 0);
}

/* A finger moves. */
static void
window_touch_motion(
	void *data,
	struct wl_touch *touch,
	uint32_t time,
	int32_t id,
	wl_fixed_t x,
	wl_fixed_t y)
{
	int foreign;

	/* A finger of another surface is not the window's. */
	(void)touch;
	foreign = window_touch_foreign(data, id, 0);
	if (foreign)
		return;

	/* Queued. */
	window_touch_push(data, KL_WINDOW_TOUCH_MOTION, time, id, x, y);
}

/* The end of a frame of touch events: each event was queued as it came. */
static void
window_touch_frame(
	void *data,
	struct wl_touch *touch)
{
	/* Nothing to do. */
	(void)data;
	(void)touch;
}

/* The compositor took the fingers. */
static void
window_touch_cancel(
	void *data,
	struct wl_touch *touch)
{
	struct kl_window *window;

	/* Every finger goes, the other surfaces' too; the window's are cancelled. */
	(void)touch;
	window = data;
	window->foreign_count = 0;
	window_touch_push(data, KL_WINDOW_TOUCH_CANCEL, 0, -1, 0, 0);
}

/* Tells whether a finger is down on another surface of the program, and forgets it when asked (its lift). */
static int
window_touch_foreign(
	struct kl_window *window,
	int32_t id,
	int forget)
{
	unsigned index;

	/* Each finger of the other surfaces. */
	for (index = 0; index < window->foreign_count; index++) {
		if (window->foreign[index] != id)
			continue;

		/* Found: forgotten at its lift, the last one taking its slot. */
		if (forget) {
			window->foreign_count--;
			window->foreign[index] = window->foreign[window->foreign_count];
		}

		/* One of another surface's. */
		return 1;
	}

	/* One of the window's own. */
	return 0;
}

/*
 * Lets the application hear the on-screen keyboard's inset (libkeiui's version 7):
 * callback runs during kl_window_dispatch and returns 1 when the
 * application kept its caret in sight itself (the default is skipped).
 */
void
kl_window_on_keyboard_inset(
	struct kl_window *window,
	kl_window_keyboard_inset_fn callback,
	void *data)
{
	/* The callback (NULL: none) and its data. */
	window->inset_callback = callback;
	window->inset_data = data;
}

/*
 * Reports how much of the window the on-screen keyboard covers now, from
 * its right and bottom edges (0 each without a keyboard).
 */
void
kl_window_keyboard_inset(
	const struct kl_window *window,
	int *right,
	int *bottom)
{
	/* The widths last heard. */
	*right = window->inset_right;
	*bottom = window->inset_bottom;
}

/* Asks what the keys type in the window's text input, where the compositor tells it (nothing without a text input). */
static void
window_input_mode_start(
	struct kl_window *window)
{
	/* No text input to ask about. */
	if (window->text_input == NULL)
		return;

	/* NULL with a compositor without it: the keys are taken to type the characters. */
	window->input_mode = kl_input_mode_create(window->display, window->text_input, keiui_text_mode_told, window);
}

/*
 * Hears the on-screen keyboard's inset: kept, told to the application, and
 * (unless the application took care of it) noted for the text view's caret
 * (ui.c).
 */
static void
window_inset(
	void *data,
	int32_t right,
	int32_t bottom,
	uint32_t reason)
{
	struct kl_window *window;
	int handled;

	/* The widths in the window's pixels, kept for kl_window_keyboard_inset. */
	window = data;
	right = (int32_t)floor(keiui_window_pixels(window, (double)right) + 0.5);
	bottom = (int32_t)floor(keiui_window_pixels(window, (double)bottom) + 0.5);
	window->inset_right = right;
	window->inset_bottom = bottom;

	/* The application first, when it listens. */
	handled = 0;
	if (window->inset_callback != NULL)
		handled = window->inset_callback(window->inset_data, right, bottom, reason);
	if (handled)
		return;

	/* The default: the next frame keeps the caret in sight. */
	keiui_ui_inset_note(window->pixel_width, window->pixel_height, right, bottom, reason, window->text_cursor);
}

/* A screen's geometry: only its transform is kept (until its done). */
static void
window_output_geometry(
	void *data,
	struct wl_output *output,
	int32_t x,
	int32_t y,
	int32_t physical_width,
	int32_t physical_height,
	int32_t subpixel,
	const char *make,
	const char *model,
	int32_t transform)
{
	struct keiui_output *slot;

	/* The transform. */
	(void)output;
	(void)x;
	(void)y;
	(void)physical_width;
	(void)physical_height;
	(void)subpixel;
	(void)make;
	(void)model;
	slot = data;
	slot->pending_transform = transform;
}

/* Keeps a screen's current mode: its size and refresh (millihertz), until its done. */
static void
window_output_mode(
	void *data,
	struct wl_output *output,
	uint32_t flags,
	int32_t width,
	int32_t height,
	int32_t refresh)
{
	struct keiui_output *slot;

	/* Only the current mode is the screen's. */
	(void)output;
	slot = data;
	if ((flags & WL_OUTPUT_MODE_CURRENT) == 0U)
		return;

	/* The mode. */
	slot->pending_width = width;
	slot->pending_height = height;
	slot->pending_refresh = refresh;
}

/* The end of a screen's description: what it told is its state now. */
static void
window_output_done(
	void *data,
	struct wl_output *output)
{
	struct keiui_output *slot;

	/* What the events told. */
	(void)output;
	slot = data;
	slot->mode_width = slot->pending_width;
	slot->mode_height = slot->pending_height;
	slot->refresh = slot->pending_refresh;
	slot->scale = slot->pending_scale;
	slot->transform = slot->pending_transform;
}

/* Keeps a screen's whole scale, until its done. */
static void
window_output_scale(
	void *data,
	struct wl_output *output,
	int32_t factor)
{
	struct keiui_output *slot;

	/* The scale. */
	(void)output;
	slot = data;
	slot->pending_scale = factor;
}

/*
 * Binds a screen into the first free slot of a table and hears of it; a
 * screen already bound by its name, or a table with no room, leaves it
 * alone.
 */
void
keiui_outputs_bind(
	struct keiui_outputs *table,
	struct wl_registry *registry,
	uint32_t name)
{
	struct keiui_output *slot;
	struct wl_output *output;
	unsigned index;
	int status;

	/* A free slot, and no screen of the name bound already. */
	slot = NULL;
	for (index = 0U; index < KEIUI_OUTPUTS; index++) {
		if (table->slots[index].output != NULL) {
			if (table->slots[index].name == name)
				return;
		} else if (slot == NULL) {
			slot = &table->slots[index];
		}
	}
	if (slot == NULL)
		return;

	/* The screen, and its events heard with the slot as their data. */
	output = wl_registry_bind(registry, name, &wl_output_interface, 2U);
	if (output == NULL)
		return;
	memset(slot, 0, sizeof(*slot));
	slot->table = table;
	slot->name = name;
	status = wl_output_add_listener(output, &output_listener, slot);
	if (status != 0) {
		wl_output_destroy(output);
		return;
	}
	slot->output = output;
}

/*
 * Frees the slot of the screen of a name, which went away.  Returns the
 * slot's number, or KEIUI_OUTPUTS when the table held no such screen.
 */
unsigned
keiui_outputs_remove(
	struct keiui_outputs *table,
	uint32_t name)
{
	struct keiui_output *slot;
	unsigned index;

	/* The slot of the name. */
	for (index = 0U; index < KEIUI_OUTPUTS; index++) {
		slot = &table->slots[index];
		if (slot->output == NULL || slot->name != name)
			continue;

		/* The screen goes, and the slot is free for the next. */
		wl_output_destroy(slot->output);
		memset(slot, 0, sizeof(*slot));
		slot->table = table;
		return index;
	}

	/* None. */
	return KEIUI_OUTPUTS;
}

/* Destroys every screen of a table. */
void
keiui_outputs_destroy(
	struct keiui_outputs *table)
{
	struct keiui_output *slot;
	unsigned index;

	/* Each screen alive. */
	for (index = 0U; index < KEIUI_OUTPUTS; index++) {
		slot = &table->slots[index];
		if (slot->output != NULL)
			wl_output_destroy(slot->output);
		memset(slot, 0, sizeof(*slot));
		slot->table = table;
	}
}

/*
 * Chooses the screen the window is on: the one it entered last, or the
 * first alive when it entered none.  NULL when no screen is alive.
 */
static const struct keiui_output *
window_screen(
	const struct kl_window *window)
{
	const struct keiui_output *slot;
	uint64_t latest;
	unsigned index;

	/* A window that hears of no screen. */
	if (window->outputs == NULL)
		return NULL;

	/* The last entered. */
	slot = NULL;
	latest = 0U;
	for (index = 0U; index < KEIUI_OUTPUTS; index++) {
		if (window->outputs->slots[index].output == NULL)
			continue;
		if (window->entered_serial[index] > latest) {
			latest = window->entered_serial[index];
			slot = &window->outputs->slots[index];
		}
	}
	if (slot != NULL)
		return slot;

	/* None entered: the first alive. */
	for (index = 0U; index < KEIUI_OUTPUTS; index++) {
		if (window->outputs->slots[index].output != NULL)
			return &window->outputs->slots[index];
	}

	/* None alive. */
	return NULL;
}

/* The surface entered a screen: the window's last one. */
static void
window_surface_enter(
	void *data,
	struct wl_surface *surface,
	struct wl_output *output)
{
	struct kl_window *window;
	unsigned index;

	/* The slot of the screen (a screen of another connection is none of the window's). */
	(void)surface;
	window = data;
	if (window->outputs == NULL)
		return;
	for (index = 0U; index < KEIUI_OUTPUTS; index++) {
		if (window->outputs->slots[index].output == output) {
			window->enter_count++;
			window->entered_serial[index] = window->enter_count;
			return;
		}
	}
}

/* The surface left a screen. */
static void
window_surface_leave(
	void *data,
	struct wl_surface *surface,
	struct wl_output *output)
{
	struct kl_window *window;
	unsigned index;

	/* The slot of the screen. */
	(void)surface;
	window = data;
	if (window->outputs == NULL)
		return;
	for (index = 0U; index < KEIUI_OUTPUTS; index++) {
		if (window->outputs->slots[index].output == output) {
			window->entered_serial[index] = 0U;
			return;
		}
	}
}

/* The desktop surface's place and size: acknowledged before any image of it, a new size heard (KL_VERSION 46). */
static void
window_desktop_configure(
	void *data,
	struct kl_desktop *desktop,
	uint32_t serial,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	struct kl_window *window;
	int resized;

	/* The acknowledgement comes before any image of the new size; the place is kept. */
	window = data;
	kl_desktop_ack(desktop, serial);
	window->configured = 1;
	window->desktop_x = x;
	window->desktop_y = y;

	/* A new width or height marks the surface resized. */
	resized = 0;
	if (width > 0 && (uint32_t)width != window->width) {
		window->width = (uint32_t)width;
		resized = 1;
	}
	if (height > 0 && (uint32_t)height != window->height) {
		window->height = (uint32_t)height;
		resized = 1;
	}

	/* The size in pixels follows. */
	(void)window_scale_resize(window);

	/* The application hears of a new size; a configure that changed nothing may be the call to draw again after the GPU was reset. */
	if (resized)
		(void)window_push(window, KL_WINDOW_RESIZE);
	else
		(void)window_lost_check(window);
	keiui_window_wake(window);
}

/*
 * Moves a window whose GPU was lost (or cannot be used) from Vulkan to shared memory: the
 * Vulkan objects (and so the window's open of the GPU) are destroyed, and
 * the frames go through wl_shm from the next one.  The canvas is in host
 * memory, so nothing drawn is lost.  Returns 1 when the window now shows
 * through shared memory, 0 when it cannot (no wl_shm was offered), in
 * which case nothing changes.  call names the caller for the line it
 * writes.
 */
static int
window_shm_fall_back(
	struct kl_window *window,
	const char *call)
{
	/* A window without wl_shm has nowhere to go. */
	if (window->shm == NULL)
		return 0;

	/* Told once, with the Vulkan call that found it. */
	(void)fprintf(stderr, "KEILAND PRESENT_FALLBACK call=%s operation=%s\n", call, window->vulkan.operation != NULL ? window->vulkan.operation : "none");

	/* The device, the swapchain and the instance go, and with them the open of the GPU. */
	keiui_present_close(&window->vulkan);
	window->present = KL_PRESENT_SHM;

	/* Frames are drawn at the window's size in pixels from the resize after this (the one that follows the EAGAIN). */
	window->shm_width = window->pixel_width;
	window->shm_height = window->pixel_height;

	/* Succeeded: shared memory shows the frames. */
	return 1;
}

/*
 * Looks at a Vulkan window whose configure changed nothing and tells the
 * application to draw again when its GPU was lost: a window that is not
 * drawing would otherwise hold the lost device open, and the kernel can
 * reset the GPU only once every open is closed.  Returns 1 when the window
 * was told to draw.
 */
static int
window_lost_check(
	struct kl_window *window)
{
	struct kl_window_event *event;
	int lost;

	/* Only a window shown through Vulkan holds the GPU. */
	if (window->present != KL_PRESENT_VULKAN)
		return 0;

	/* The device's own answer. */
	lost = keiui_present_lost(&window->vulkan);
	if (!lost)
		return 0;

	/* The application draws again, which closes Vulkan and shows the frame through shared memory. */
	event = window_push(window, KL_WINDOW_RESIZE);
	if (event == NULL)
		return 0;

	/* Succeeded: the application will draw. */
	return 1;
}

/*
 * Tells stderr, once a window, which Vulkan call of the presenter failed:
 * the library's call, the Vulkan call inside it and its result,
 * errno as that call left it, the window's size and the presenter's
 * extent, and the connection's error with the compositor's protocol error
 * when it sent one (a connection the compositor ended fails the next
 * Vulkan call too).  Later failures follow from the first and are not told.
 */
static void
window_present_tell(
	struct kl_window *window,
	const char *call,
	VkResult result,
	int error)
{
	const struct wl_interface *interface;
	const char *operation;
	const char *name;
	uint32_t code;
	uint32_t object;
	int connection;

	/* Once a window. */
	if (window->present_told != 0)
		return;
	window->present_told = 1;

	/* The Vulkan call the presenter made last (none before the first). */
	operation = window->vulkan.operation;
	if (operation == NULL)
		operation = "none";

	/* The connection's error, and the compositor's protocol error behind it. */
	connection = wl_display_get_error(window->display);
	interface = NULL;
	code = 0U;
	object = 0U;
	if (connection == EPROTO)
		code = wl_display_get_protocol_error(window->display, &interface, &object);
	name = "none";
	if (interface != NULL)
		name = interface->name;

	/* One line, for the application's log. */
	(void)fprintf(stderr, "KEILAND PRESENT_FAILED call=%s operation=%s result=%d errno=%d width=%u height=%u extent=%ux%u maximized=%d connection=%d protocol=%u interface=%s object=%u\n", call, operation, (int)result, error, window->width, window->height, window->vulkan.extent.width, window->vulkan.extent.height, window->maximized, connection, code, name, object);
}

/*
 * Asks for the frame callback of the frame about to be shown, for a window
 * that paces its frames and awaits none; 1 when it was asked for now.
 */
static int
window_pace_ask(
	struct kl_window *window)
{
	struct wl_callback *callback;
	int status;

	/* Frames not paced, or a callback still awaited (the frame is shown while it is). */
	if ((window->pacing & KL_PACING_FRAME) == 0U)
		return 0;
	if (window->pace_callback != NULL)
		return 0;

	/* The callback, on the surface's next commit: this frame's, made after this call. */
	callback = wl_surface_frame(window->surface);
	if (callback == NULL)
		return 0;
	status = wl_callback_add_listener(callback, &paced_listener, window);
	if (status != 0) {
		wl_callback_destroy(callback);
		return 0;
	}

	/* Succeeded: the frame is awaited from now. */
	window->pace_callback = callback;
	keiui_pace_ask(&window->pace, kl_clock_us());
	return 1;
}

/*
 * Follows a frame's showing for a window that paces its frames: asked
 * says whether its callback was asked for with it (window_pace_ask), error
 * whether it was shown (0).  A frame not shown awaits nothing it asked
 * for; one shown while an earlier frame's callback was awaited makes the
 * next frame wait for that callback.
 */
static void
window_pace_shown(
	struct kl_window *window,
	int asked,
	int error)
{
	int forget;

	/* Frames not paced. */
	if ((window->pacing & KL_PACING_FRAME) == 0U)
		return;

	/* The pace after the frame; a frame not shown awaits no callback asked for with it. */
	forget = keiui_pace_shown(&window->pace, asked, error);
	if (forget)
		window_pace_forget(window);
}

/* Stops awaiting a frame callback: the next frame may be drawn at once. */
static void
window_pace_forget(
	struct kl_window *window)
{
	/* The callback, when one is awaited. */
	if (window->pace_callback != NULL)
		wl_callback_destroy(window->pace_callback);
	window->pace_callback = NULL;

	/* Nothing awaited. */
	keiui_pace_clear(&window->pace);
}

/* The compositor took the frame shown with the callback: the next may be drawn. */
static void
window_paced(
	void *data,
	struct wl_callback *callback,
	uint32_t time)
{
	struct kl_window *window;

	/* The callback is used up. */
	(void)time;
	window = data;
	wl_callback_destroy(callback);
	window->pace_callback = NULL;
	keiui_pace_clear(&window->pace);

	/* The owner of a window on another's connection hears of it after the events being run. */
	keiui_window_wake(window);
}

/*
 * Begins the trace of a frame about to be shown (the diagnostic
 * KL_TRACE_FRAMES=1, read with the first frame): its slot, with a frame
 * callback asked for on the surface's next commit.  NULL when the frames
 * are not traced.
 */
static struct keiui_trace_frame *
window_trace_begin(
	struct kl_window *window)
{
	struct keiui_trace_frame *frame;
	struct wl_callback *callback;
	const char *value;
	int status;
	int same;

	/* The environment, read once: the trace is made when it is asked for by "1". */
	if (!window->trace_checked) {
		window->trace_checked = 1;
		value = getenv("KL_TRACE_FRAMES");
		same = 1;
		if (value != NULL)
			same = strcmp(value, "1");
		if (same == 0)
			window->trace = calloc(1, sizeof(*window->trace));
	}

	/* Frames not traced. */
	if (window->trace == NULL)
		return NULL;

	/* The frame's slot; the callback of an older frame told without its answer goes. */
	frame = keiui_trace_open(window->trace, kl_clock_us());
	if (frame->callback != NULL)
		wl_callback_destroy(frame->callback);
	frame->callback = NULL;

	/* The callback, on the surface's next commit (the frame's, unless the window system commits an older one first). */
	callback = wl_surface_frame(window->surface);
	if (callback == NULL)
		return frame;
	status = wl_callback_add_listener(callback, &traced_listener, frame);
	if (status != 0) {
		wl_callback_destroy(callback);
		return frame;
	}

	/* Succeeded: the frame awaits its answer. */
	frame->callback = callback;
	return frame;
}

/*
 * Ends the trace of a frame's showing (error 0 when shown): a frame not
 * shown awaits no answer.
 */
static void
window_trace_end(
	struct kl_window *window,
	struct keiui_trace_frame *frame,
	const struct kl_rect *parts,
	unsigned count,
	int error)
{
	const struct keiui_present_stamps *stamps;
	uint64_t area;

	/* Frames not traced. */
	if (frame == NULL)
		return;

	/* A frame not shown: its callback would wait for a later commit. */
	if (error != 0 && frame->callback != NULL) {
		wl_callback_destroy(frame->callback);
		frame->callback = NULL;
	}

	/* The presenter's times (Vulkan's), and the whole frame's pixels. */
	stamps = NULL;
	area = (uint64_t)window->width * (uint64_t)window->height;
	if (window->present == KL_PRESENT_VULKAN) {
		stamps = &window->vulkan.stamps;
		area = (uint64_t)window->vulkan.extent.width * (uint64_t)window->vulkan.extent.height;
	}

	/* The frame's showing, told now when it awaits no answer. */
	keiui_trace_shown(window->trace, frame, stamps, parts, count, area, error, kl_clock_us());
}

/* Stops the trace of the frames (the window closes): the frames awaiting their answers are told without them. */
static void
window_trace_close(
	struct kl_window *window)
{
	unsigned index;

	/* Frames not traced. */
	if (window->trace == NULL)
		return;

	/* The callbacks awaited. */
	for (index = 0U; index < KEIUI_TRACE_FRAMES; index++) {
		if (window->trace->slots[index].callback != NULL)
			wl_callback_destroy(window->trace->slots[index].callback);
		window->trace->slots[index].callback = NULL;
	}

	/* The frames told, then the trace. */
	keiui_trace_flush(window->trace);
	free(window->trace);
	window->trace = NULL;
}

/* The compositor took a traced frame: its line is told. */
static void
window_traced(
	void *data,
	struct wl_callback *callback,
	uint32_t time)
{
	struct keiui_trace_frame *frame;

	/* The callback is used up; the frame is told with the answer. */
	frame = data;
	wl_callback_destroy(callback);
	keiui_trace_done(frame, kl_clock_us(), time);
}

/*
 * Takes the scale the compositor gives the surface (120ths): kept as the
 * one it prefers; a window that follows it takes it, and a new one makes
 * the frames another size in pixels, told as KL_WINDOW_SCALE and then
 * KL_WINDOW_RESIZE.  The logical size stays, so the viewport's destination
 * does not change.
 */
static void
window_scale_preferred(
	void *data,
	struct wp_fractional_scale_v1 *fractional,
	uint32_t scale)
{
	struct kl_window *window;

	/* The scale the compositor prefers is kept, whether or not the window follows it (the screen's size is told at it). */
	(void)fractional;
	window = data;
	window->preferred120 = keiui_scale_taken(scale);

	/* A window that does not follow the scale stays at 100 %. */
	if (!window->scale_follow)
		return;
	window_scale_take(window, window->preferred120);
}

/* Takes the scale of a window that follows it (120ths) and tells the application of it. */
static void
window_scale_take(
	struct kl_window *window,
	unsigned taken)
{
	struct kl_window_event *event;

	/* The same scale changes nothing. */
	if (taken == window->scale120)
		return;

	/* The new scale and the size in pixels at it. */
	window->scale120 = taken;
	(void)window_scale_resize(window);

	/* The application hears the scale (in 96ths), then the size (it draws its text and widgets at the scale first). */
	event = window_push(window, KL_WINDOW_SCALE);
	if (event != NULL)
		event->code = keiui_scale_96(taken);
	(void)window_push(window, KL_WINDOW_RESIZE);
}

/*
 * Makes the size of the window's frames in pixels from its logical size
 * and its scale (the logical size itself for a window that does not
 * follow the scale).  Returns 1 when the size in pixels changed, else 0.
 */
static int
window_scale_resize(
	struct kl_window *window)
{
	uint32_t width;
	uint32_t height;

	/* The logical size, times the scale for a window that follows it. */
	width = window->width;
	height = window->height;
	if (window->scale_follow) {
		width = keiui_scale_pixels(window->width, window->scale120);
		height = keiui_scale_pixels(window->height, window->scale120);
	}

	/* The same size changes nothing. */
	if (width == window->pixel_width && height == window->pixel_height)
		return 0;

	/* Succeeded: the new size in pixels. */
	window->pixel_width = width;
	window->pixel_height = height;
	return 1;
}

/*
 * Sends the surface's logical size as its viewport's destination (a
 * window that follows the scale), when it is not the one sent last: the
 * compositor shows the frames of the size in pixels at it, with the next
 * commit.
 */
static void
window_viewport_send(
	struct kl_window *window)
{
	/* On a plain compositor the geometry with the library's title bar goes with the same commit. */
	keiui_chrome_geometry(window);

	/* Only a window that follows the scale, with a size. */
	if (!window->scale_follow || window->viewport == NULL)
		return;
	if (window->width == 0U || window->height == 0U)
		return;

	/* The size sent last stays. */
	if (window->width == window->viewport_width && window->height == window->viewport_height)
		return;

	/* The destination, for the next commit. */
	wp_viewport_set_destination(window->viewport, (int32_t)window->width, (int32_t)window->height);
	window->viewport_width = window->width;
	window->viewport_height = window->height;
}

/*
 * Binds the buffer factory at the version that tells the overlay (4), when
 * the compositor has it and the lock for what it tells could be made.
 */
static void
window_video_bind(
	struct kl_window *window,
	struct wl_registry *registry,
	uint32_t name,
	uint32_t version)
{
	struct kl_gpu_buffer_v1 *factory;
	int status;

	/* An earlier version tells no overlay: the window has no video. */
	if (version < KL_GPU_BUFFER_V1_OVERLAY_CAPS_SINCE_VERSION)
		return;

	/* The lock before the factory, whose first event may come at once. */
	status = keiui_lock_open(&window->video_lock);
	if (status != 0)
		return;
	window->video_lock_open = 1;

	/* The factory, and its overlay events heard. */
	factory = wl_registry_bind(registry, name, &kl_gpu_buffer_v1_interface, KL_GPU_BUFFER_V1_OVERLAY_CAPS_SINCE_VERSION);
	if (factory == NULL)
		return;
	status = kl_gpu_buffer_v1_add_listener(factory, &video_listener, window);
	if (status != 0) {
		kl_gpu_buffer_v1_destroy(factory);
		return;
	}

	/* Succeeded: the window hears what the overlay can show. */
	window->video_factory = factory;
}

/*
 * Takes what the compositor's overlay can show a window: the formats and
 * flags as the video's, and the largest sizes.  A change (the first
 * time too) is told as KL_WINDOW_VIDEO_CAPS; an NV12 overlay told once is
 * remembered for good.
 */
static void
window_video_caps(
	void *data,
	struct kl_gpu_buffer_v1 *factory,
	uint32_t formats,
	uint32_t flags,
	uint32_t max_src_width,
	uint32_t max_src_height,
	uint32_t max_dst_width,
	uint32_t max_dst_height)
{
	struct kl_window_event *event;
	struct kl_video_caps caps;
	struct kl_window *window;
	int different;
	int changed;

	/* The compositor's words as the video's. */
	(void)factory;
	window = data;
	memset(&caps, 0, sizeof(caps));
	if ((formats & WINDOW_OVERLAY_NV12) != 0U)
		caps.formats |= KL_VIDEO_NV12;
	if ((flags & KL_GPU_BUFFER_V1_OVERLAY_BELOW) != 0U)
		caps.flags |= KL_VIDEO_BELOW;
	caps.max_src_width = max_src_width;
	caps.max_src_height = max_src_height;
	caps.max_dst_width = max_dst_width;
	caps.max_dst_height = max_dst_height;

	/* Kept for the threads that ask. */
	keiui_lock_take(&window->video_lock);

	different = memcmp(&window->video_caps, &caps, sizeof(caps));
	changed = 0;
	if (!window->video_told || different != 0)
		changed = 1;
	window->video_caps = caps;
	window->video_told = 1;
	if ((caps.formats & KL_VIDEO_NV12) != 0U)
		window->video_ever_nv12 = 1;

	keiui_lock_give(&window->video_lock);

	/* The program hears a change. */
	if (!changed)
		return;
	event = window_push(window, KL_WINDOW_VIDEO_CAPS);
	if (event != NULL)
		event->code = caps.formats;
}

/* Accepts the compositor's decoration mode configure event. */
static void
window_decoration_configure(
	void *data,
	struct zxdg_toplevel_decoration_v1 *decoration,
	uint32_t mode)
{
	/* Whether the compositor frames the window, or the library draws the title bar. */
	(void)decoration;
	keiui_chrome_decoration(data, mode);
}

/* Requests server-side window decorations if the compositor offers the protocol. */
static void
window_decoration_attach(
	struct kl_window *window)
{
	if (window->decoration_manager == NULL || window->toplevel == NULL)
		return;
	if (window->decoration != NULL)
		return;

	window->decoration = window_decoration_manager_get(window->decoration_manager, window->toplevel);
	if (window->decoration == NULL)
		return;

	(void)wl_proxy_add_listener((struct wl_proxy *)window->decoration, (void (**)(void))&decoration_listener, window);
	window_toplevel_decoration_set_mode(window->decoration, WINDOW_TOPLEVEL_DECORATION_SERVER_SIDE);
}

/* Destroys the xdg-decoration manager proxy. */
static void
window_decoration_manager_destroy(
	struct zxdg_decoration_manager_v1 *manager)
{
	wl_proxy_marshal_array_flags(
		(struct wl_proxy *)manager,
		WINDOW_DECORATION_MANAGER_DESTROY,
		NULL,
		0U,
		WL_MARSHAL_FLAG_DESTROY,
		NULL);
}

/* Creates a toplevel decoration object for an xdg_toplevel. */
static struct zxdg_toplevel_decoration_v1 *
window_decoration_manager_get(
	struct zxdg_decoration_manager_v1 *manager,
	struct xdg_toplevel *toplevel)
{
	union wl_argument args[2];
	struct wl_proxy *proxy;
	uint32_t version;

	args[0].o = NULL;
	args[1].o = (struct wl_object *)toplevel;
	version = wl_proxy_get_version((struct wl_proxy *)manager);
	proxy = wl_proxy_marshal_array_flags(
		(struct wl_proxy *)manager,
		WINDOW_DECORATION_MANAGER_GET,
		&window_toplevel_decoration_interface,
		version,
		0U,
		args);
	return (struct zxdg_toplevel_decoration_v1 *)proxy;
}

/* Destroys a toplevel decoration object. */
static void
window_toplevel_decoration_destroy(
	struct zxdg_toplevel_decoration_v1 *decoration)
{
	wl_proxy_marshal_array_flags(
		(struct wl_proxy *)decoration,
		WINDOW_TOPLEVEL_DECORATION_DESTROY,
		NULL,
		0U,
		WL_MARSHAL_FLAG_DESTROY,
		NULL);
}

/* Sets the preferred decoration mode on a toplevel decoration object. */
static void
window_toplevel_decoration_set_mode(
	struct zxdg_toplevel_decoration_v1 *decoration,
	uint32_t mode)
{
	union wl_argument args[1];
	uint32_t version;

	args[0].u = mode;
	version = wl_proxy_get_version((struct wl_proxy *)decoration);
	(void)wl_proxy_marshal_array_flags(
		(struct wl_proxy *)decoration,
		WINDOW_TOPLEVEL_DECORATION_SET_MODE,
		NULL,
		version,
		0U,
		args);
}

/* Loads libxkbcommon.so.0 and initializes the window's XKB context; 0 on success. */
static int
window_xkb_open(
	struct kl_window *window)
{
	struct keiui_xkb *xkb;
	void *symbol;

	if (window->xkb != NULL)
		return 0;

	/* Allocate and clear the XKB state container. */
	xkb = calloc(1, sizeof(*xkb));
	if (xkb == NULL)
		return ENOMEM;

	xkb->library = dlopen("libxkbcommon.so.0", RTLD_NOW | RTLD_LOCAL);
	if (xkb->library == NULL) {
		free(xkb);
		return ENOENT;
	}

	/* Resolve every required libxkbcommon symbol. */
	symbol = dlsym(xkb->library, "xkb_context_new");
	memcpy(&xkb->context_new, &symbol, sizeof(symbol));
	symbol = dlsym(xkb->library, "xkb_context_unref");
	memcpy(&xkb->context_unref, &symbol, sizeof(symbol));
	symbol = dlsym(xkb->library, "xkb_keymap_new_from_string");
	memcpy(&xkb->keymap_new_from_string, &symbol, sizeof(symbol));
	symbol = dlsym(xkb->library, "xkb_keymap_unref");
	memcpy(&xkb->keymap_unref, &symbol, sizeof(symbol));
	symbol = dlsym(xkb->library, "xkb_state_new");
	memcpy(&xkb->state_new, &symbol, sizeof(symbol));
	symbol = dlsym(xkb->library, "xkb_state_unref");
	memcpy(&xkb->state_unref, &symbol, sizeof(symbol));
	symbol = dlsym(xkb->library, "xkb_state_update_mask");
	memcpy(&xkb->state_update_mask, &symbol, sizeof(symbol));
	symbol = dlsym(xkb->library, "xkb_state_key_get_utf8");
	memcpy(&xkb->state_key_get_utf8, &symbol, sizeof(symbol));

	if (xkb->context_new == NULL ||
	    xkb->context_unref == NULL ||
	    xkb->keymap_new_from_string == NULL ||
	    xkb->keymap_unref == NULL ||
	    xkb->state_new == NULL ||
	    xkb->state_unref == NULL ||
	    xkb->state_update_mask == NULL ||
	    xkb->state_key_get_utf8 == NULL) {
		(void)dlclose(xkb->library);
		free(xkb);
		return ENOENT;
	}

	xkb->context = xkb->context_new(0U);
	if (xkb->context == NULL) {
		(void)dlclose(xkb->library);
		free(xkb);
		return ENOMEM;
	}

	/* Optional dead-key compose support (gracefully falls back to built-in rules if X11 compose files are absent). */
	symbol = dlsym(xkb->library, "xkb_state_key_get_one_sym");
	memcpy(&xkb->state_key_get_one_sym, &symbol, sizeof(symbol));
	symbol = dlsym(xkb->library, "xkb_compose_table_new_from_locale");
	memcpy(&xkb->compose_table_new_from_locale, &symbol, sizeof(symbol));
	symbol = dlsym(xkb->library, "xkb_compose_table_new_from_buffer");
	memcpy(&xkb->compose_table_new_from_buffer, &symbol, sizeof(symbol));
	symbol = dlsym(xkb->library, "xkb_compose_table_unref");
	memcpy(&xkb->compose_table_unref, &symbol, sizeof(symbol));
	symbol = dlsym(xkb->library, "xkb_compose_state_new");
	memcpy(&xkb->compose_state_new, &symbol, sizeof(symbol));
	symbol = dlsym(xkb->library, "xkb_compose_state_unref");
	memcpy(&xkb->compose_state_unref, &symbol, sizeof(symbol));
	symbol = dlsym(xkb->library, "xkb_compose_state_feed");
	memcpy(&xkb->compose_state_feed, &symbol, sizeof(symbol));
	symbol = dlsym(xkb->library, "xkb_compose_state_get_status");
	memcpy(&xkb->compose_state_get_status, &symbol, sizeof(symbol));
	symbol = dlsym(xkb->library, "xkb_compose_state_get_utf8");
	memcpy(&xkb->compose_state_get_utf8, &symbol, sizeof(symbol));
	symbol = dlsym(xkb->library, "xkb_compose_state_reset");
	memcpy(&xkb->compose_state_reset, &symbol, sizeof(symbol));

	if (xkb->state_key_get_one_sym != NULL &&
	    xkb->compose_table_unref != NULL &&
	    xkb->compose_state_new != NULL &&
	    xkb->compose_state_unref != NULL &&
	    xkb->compose_state_feed != NULL &&
	    xkb->compose_state_get_status != NULL &&
	    xkb->compose_state_get_utf8 != NULL &&
	    xkb->compose_state_reset != NULL) {
		const char *locale = getenv("LC_ALL");
		if (locale == NULL || locale[0] == '\0')
			locale = getenv("LANG");
		if (locale == NULL || locale[0] == '\0')
			locale = "en_US.UTF-8";
		if (xkb->compose_table_new_from_locale != NULL)
			xkb->compose_table = xkb->compose_table_new_from_locale(xkb->context, locale, 0U);
		if (xkb->compose_table == NULL && xkb->compose_table_new_from_buffer != NULL) {
			static const char builtin_compose[] =
				"<dead_acute> <a> : \"\xc3\xa1\" aacute\n"
				"<dead_acute> <e> : \"\xc3\xa9\" eacute\n"
				"<dead_acute> <i> : \"\xc3\xad\" iacute\n"
				"<dead_acute> <o> : \"\xc3\xb3\" oacute\n"
				"<dead_acute> <u> : \"\xc3\xba\" uacute\n"
				"<dead_acute> <y> : \"\xc3\xbd\" yacute\n"
				"<dead_acute> <c> : \"\xc3\xa7\" ccedilla\n"
				"<dead_acute> <A> : \"\xc3\x81\" Aacute\n"
				"<dead_acute> <E> : \"\xc3\x89\" Eacute\n"
				"<dead_acute> <I> : \"\xc3\x8d\" Iacute\n"
				"<dead_acute> <O> : \"\xc3\x93\" Oacute\n"
				"<dead_acute> <U> : \"\xc3\x9a\" Uacute\n"
				"<dead_acute> <Y> : \"\xc3\x9d\" Yacute\n"
				"<dead_acute> <C> : \"\xc3\x87\" Ccedilla\n"
				"<dead_acute> <space> : \"'\" apostrophe\n"
				"<dead_grave> <a> : \"\xc3\xa0\" agrave\n"
				"<dead_grave> <e> : \"\xc3\xa8\" egrave\n"
				"<dead_grave> <i> : \"\xc3\xac\" igrave\n"
				"<dead_grave> <o> : \"\xc3\xb2\" ograve\n"
				"<dead_grave> <u> : \"\xc3\xb9\" ugrave\n"
				"<dead_grave> <A> : \"\xc3\x80\" Agrave\n"
				"<dead_grave> <E> : \"\xc3\x88\" Egrave\n"
				"<dead_grave> <I> : \"\xc3\x8c\" Igrave\n"
				"<dead_grave> <O> : \"\xc3\x92\" Ograve\n"
				"<dead_grave> <U> : \"\xc3\x99\" Ugrave\n"
				"<dead_grave> <space> : \"`\" grave\n"
				"<dead_circumflex> <a> : \"\xc3\xa2\" acircumflex\n"
				"<dead_circumflex> <e> : \"\xc3\xaa\" ecircumflex\n"
				"<dead_circumflex> <i> : \"\xc3\xae\" icircumflex\n"
				"<dead_circumflex> <o> : \"\xc3\xb4\" ocircumflex\n"
				"<dead_circumflex> <u> : \"\xc3\xbb\" ucircumflex\n"
				"<dead_circumflex> <A> : \"\xc3\x82\" Acircumflex\n"
				"<dead_circumflex> <E> : \"\xc3\x8a\" Ecircumflex\n"
				"<dead_circumflex> <I> : \"\xc3\x8e\" Icircumflex\n"
				"<dead_circumflex> <O> : \"\xc3\x94\" Ocircumflex\n"
				"<dead_circumflex> <U> : \"\xc3\x9b\" Ucircumflex\n"
				"<dead_circumflex> <space> : \"^\" asciicircum\n"
				"<dead_diaeresis> <a> : \"\xc3\xa4\" adiaeresis\n"
				"<dead_diaeresis> <e> : \"\xc3\xab\" ecircumflex\n"
				"<dead_diaeresis> <i> : \"\xc3\xaf\" idiaeresis\n"
				"<dead_diaeresis> <o> : \"\xc3\xb6\" odiaeresis\n"
				"<dead_diaeresis> <u> : \"\xc3\xbc\" udiaeresis\n"
				"<dead_diaeresis> <y> : \"\xc3\xbf\" ydiaeresis\n"
				"<dead_diaeresis> <A> : \"\xc3\x84\" Adiaeresis\n"
				"<dead_diaeresis> <E> : \"\xc3\x8b\" Ediaeresis\n"
				"<dead_diaeresis> <I> : \"\xc3\x8f\" Idiaeresis\n"
				"<dead_diaeresis> <O> : \"\xc3\x96\" Odiaeresis\n"
				"<dead_diaeresis> <U> : \"\xc3\x9c\" Udiaeresis\n"
				"<dead_diaeresis> <space> : \"\\\"\" quotedbl\n"
				"<dead_tilde> <a> : \"\xc3\xa3\" atilde\n"
				"<dead_tilde> <n> : \"\xc3\xb1\" ntilde\n"
				"<dead_tilde> <o> : \"\xc3\xb5\" otilde\n"
				"<dead_tilde> <A> : \"\xc3\x83\" Atilde\n"
				"<dead_tilde> <N> : \"\xc3\x91\" Ntilde\n"
				"<dead_tilde> <O> : \"\xc3\x95\" Otilde\n"
				"<dead_tilde> <space> : \"~\" asciitilde\n";
			xkb->compose_table = xkb->compose_table_new_from_buffer(
			    xkb->context, builtin_compose, sizeof(builtin_compose) - 1U,
			    locale, 1U, 0U);
		}
		if (xkb->compose_table != NULL)
			xkb->compose_state = xkb->compose_state_new(xkb->compose_table, 0U);
	}

	window->xkb = xkb;
	return 0;
}

/* Releases the window's XKB state, keymap, context and library handle. */
static void
window_xkb_close(
	struct kl_window *window)
{
	struct keiui_xkb *xkb;

	xkb = window->xkb;
	if (xkb == NULL)
		return;
	window->xkb = NULL;

	if (xkb->compose_state != NULL)
		xkb->compose_state_unref(xkb->compose_state);
	if (xkb->compose_table != NULL)
		xkb->compose_table_unref(xkb->compose_table);
	if (xkb->state != NULL)
		xkb->state_unref(xkb->state);
	if (xkb->keymap != NULL)
		xkb->keymap_unref(xkb->keymap);
	if (xkb->context != NULL)
		xkb->context_unref(xkb->context);
	if (xkb->library != NULL)
		(void)dlclose(xkb->library);
	free(xkb);
}

/* Translates an evdev keycode into UTF-8 using the active XKB state. */
static void
window_xkb_text(
	struct kl_window *window,
	uint32_t key,
	char *text,
	size_t size)
{
	int length;

	if (size == 0U)
		return;
	text[0] = '\0';

	if (window->xkb == NULL || window->xkb->state == NULL)
		return;

	if (window->xkb->compose_state != NULL && window->xkb->state_key_get_one_sym != NULL) {
		uint32_t sym = window->xkb->state_key_get_one_sym(
		    window->xkb->state,
		    key + WINDOW_XKB_KEYMAP_OFFSET);
		if (sym != 0U) {
			int status;

			(void)window->xkb->compose_state_feed(window->xkb->compose_state, sym);
			status = window->xkb->compose_state_get_status(window->xkb->compose_state);
			if (status == 1) {
				text[0] = '\0';
				return;
			}
			if (status == 2) {
				length = window->xkb->compose_state_get_utf8(
				    window->xkb->compose_state,
				    text,
				    size);
				window->xkb->compose_state_reset(window->xkb->compose_state);
				if (length > 0 && (size_t)length < size)
					return;
				text[0] = '\0';
				return;
			}
			if (status == 3)
				window->xkb->compose_state_reset(window->xkb->compose_state);
		}
	}

	length = window->xkb->state_key_get_utf8(
		window->xkb->state,
		key + WINDOW_XKB_KEYMAP_OFFSET,
		text,
		size);
	if (length <= 0 || (size_t)length >= size)
		text[0] = '\0';
}

/*
 * Reports whether the compositor's keymap is in use, so that a key's input
 * carries the text it types; without one the US layout is assumed.
 */
int
keiui_window_keymapped(
	const struct kl_window *window)
{
	/* No keymap came, or nothing here reads one. */
	if (window->xkb == NULL || window->xkb->state == NULL)
		return 0;

	/* The keymap gives the text. */
	return 1;
}

/* Sends a cursor shape to the compositor, creating the pointer's device on demand. */
static int
window_cursor_apply(
	struct kl_window *window,
	unsigned cursor)
{
	size_t count;
	uint32_t shape;

	/* Refuses an out-of-range cursor value or an unsupported environment. */
	count = sizeof(window_cursor_shapes) / sizeof(window_cursor_shapes[0]);
	if (cursor >= count)
		return EINVAL;

	/* Requires both the compositor's cursor shape manager and a seat pointer. */
	if (window->cursor_manager == NULL || window->pointer == NULL)
		return ENOTSUP;

	/* Creates the cursor shape device for the current pointer on first use. */
	if (window->cursor_device == NULL) {
		window->cursor_device = wp_cursor_shape_manager_v1_get_pointer(window->cursor_manager, window->pointer);
		if (window->cursor_device == NULL)
			return ENOMEM;
	}

	/* Sends the mapped protocol shape with the last pointer enter serial. */
	shape = window_cursor_shapes[cursor];
	wp_cursor_shape_device_v1_set_shape(window->cursor_device, window->pointer_enter_serial, shape);

	/* Flushes the request so the cursor shape changes without waiting for the next poll. */
	if (window->display != NULL)
		(void)wl_display_flush(window->display);

	/* Succeeded: the compositor has been asked for the new shape. */
	return 0;
}

/* Destroys the pointer's cursor shape device when one exists. */
static void
window_cursor_device_destroy(
	struct kl_window *window)
{
	/* Nothing to destroy when no device was created. */
	if (window->cursor_device == NULL)
		return;

	/* Retires the protocol device and clears the reference. */
	wp_cursor_shape_device_v1_destroy(window->cursor_device);
	window->cursor_device = NULL;
}
