/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window's parts the library's files share (window.c, present.c,
 * present-shm.c, clipboard.c, primary.c): the window's record, its
 * presenters, and the clipboard's and the primary selection's calls.
 * Nothing here leaves the library.
 */

#ifndef KEIUI_WINDOW_H
#define KEIUI_WINDOW_H

#include <keiland/keiland.h>

#include "declare.h"
#include "chrome.h"
#include "internal.h"
#include "userland/desktop/libkeiland/platform/platform.h"
#include "present-damage.h"
#include "trace.h"

#include <poll.h>

/* The window's surface is a Wayland one, for Vulkan's surface. */
#define VK_USE_PLATFORM_WAYLAND_KHR 1

#include <vulkan/vulkan.h>
#include <wayland-client.h>
#include <xdg-shell-client-protocol.h>

/* The most tabs a window's titlebar shows, and the longest tab title kept (WS131 p018). */
#define KEIUI_WINDOW_TABS	32U
#define KEIUI_TAB_TITLE		128U

/* The most tools of a pen tablet a window follows (WS131 p018, Notes' tablet.c moved here). */
#define KEIUI_TABLET_TOOLS	4U

/* The most types a drag of the window's own offers (WS131 p020: Files' file names and their text; ws189: a picture, its file and text beside them). */
#define KEIUI_DRAG_TYPES	6U

/* How many inputs wait at most (the oldest is dropped past it). */
#define KEIUI_WINDOW_EVENTS	512U

/* The most bytes one commit of an input method carries, with its end (text-input-v3's longest string). */
#define KEIUI_TEXT_COMMIT	4001U

/*
 * How many whole texts of field inputs a window keeps (window-declare.c):
 * slot 0 for the latest KL_WINDOW_CONTROL_TEXT, the others in turn for the
 * KL_WINDOW_CONTROL_DONE inputs.
 */
#define KEIUI_CONTROL_TEXTS	4U

/*
 * How many whole composed texts a window keeps (text-input.c): the number an
 * input carries in code names its slot.
 */
#define KEIUI_PREEDIT_TEXTS	16U

/* How many pastes and how many copies on their way to other programs a window has at most. */
#define KEIUI_PASTES		8U
#define KEIUI_SENDINGS		8U

/* The most items beside the text a copy offers, and the most types of an offer remembered (as many as the compositor takes of a source). */
#define KEIUI_COPY_ITEMS	8U
#define KEIUI_OFFER_TYPES	32U

/* The most fingers followed on the program's other surfaces. */
#define KEIUI_WINDOW_FOREIGN	10U

/* The shared-memory buffers a frame is drawn into, one while the compositor reads the other. */
#define KEIUI_SHM_BUFFERS	2

/* The most globals an application keeps, the longest interface name, and the events it queues at most. */
#define KEIUI_APP_GLOBALS	96U
#define KEIUI_APP_INTERFACE	64U
#define KEIUI_APP_EVENTS	512U

struct zwp_primary_selection_device_manager_v1;
struct kl_keyboard_inset;
struct kl_edit;
struct zwp_primary_selection_device_v1;
struct zwp_primary_selection_source_v1;
struct zwp_primary_selection_offer_v1;
struct kl_menu_service;
struct keiui_security_keys;
struct kl_menu;
struct kl_window_menu;
struct kl_context_menu;
struct kl_titlebar;
struct kl_glass;
struct zwp_tablet_manager_v2;
struct zwp_tablet_seat_v2;
struct zwp_tablet_tool_v2;
struct wp_viewporter;
struct wp_viewport;
struct wp_cursor_shape_manager_v1;
struct wp_cursor_shape_device_v1;
struct kl_gpu_buffer_v1;
struct wp_fractional_scale_manager_v1;
struct wp_fractional_scale_v1;
struct zxdg_decoration_manager_v1;
struct zxdg_toplevel_decoration_v1;
struct keiui_xkb;
struct kl_window;

/*
 * What the program asks of a window's text input while the library's title
 * bar of a plain compositor has it (chrome.h): on or off, the caret's
 * rectangle, and what is around the caret.  text-input.c keeps it in place
 * of sending it, and the bar asks for it again when it gives the text input
 * back.
 */
struct keiui_text_request {
	int wanted;
	int32_t cursor[4];
	int context_set;
	char surrounding[KL_TEXT_SURROUNDING_MAX];
	uint32_t surrounding_cursor;
	uint32_t surrounding_anchor;
	uint32_t hint;
	uint32_t purpose;
};

/*
 * One tool of a pen tablet (tablet.c): its window and object, its kind
 * (KL_TABLET_*) and whether it reports pressure; whether it is over the
 * window, touching, in a contact told to the application, lifting and
 * leaving in this frame, and moved in it; its buttons held
 * (KL_TABLET_BUTTON_*); and its place, pressure (0 to 1) and tilt.
 */
struct keiui_tablet_tool {
	struct kl_window *window;
	struct zwp_tablet_tool_v2 *tool;
	unsigned type;
	int has_pressure;
	int near;
	int touching;
	int down;
	int lifting;
	int leaving;
	int moved;
	unsigned buttons;
	double x;
	double y;
	double pressure;
	double tilt_x;
	double tilt_y;
};

/* One tab as the titlebar shows it (WS131 p018): its ID, title and KL_TAB_* flags. */
struct keiui_tab {
	uint32_t id;
	char title[KEIUI_TAB_TITLE];
	unsigned flags;
};

/* One global the compositor announced: its name, version and interface. */
struct keiui_app_global {
	uint32_t name;
	uint32_t version;
	char interface[KEIUI_APP_INTERFACE];
};

/*
 * One screen the compositor announced (window.c): its wl_output (NULL in a
 * free slot), the global's name, its current mode (the refresh in
 * millihertz), scale and transform, and what its events told since its
 * last done.  The table it is in is the listener's way back, for the
 * listener's data is the slot.
 */
#define KEIUI_OUTPUTS	8U

struct keiui_output {
	struct keiui_outputs *table;
	struct wl_output *output;
	uint32_t name;
	int32_t mode_width;
	int32_t mode_height;
	int32_t refresh;
	int32_t scale;
	int32_t transform;
	int32_t pending_width;
	int32_t pending_height;
	int32_t pending_refresh;
	int32_t pending_scale;
	int32_t pending_transform;
};

/* The screens one connection hears of; a slot that went away is free for the next. */
struct keiui_outputs {
	struct keiui_output slots[KEIUI_OUTPUTS];
};

/*
 * One item beside the text of a copy the window holds while it is the
 * selection (clipboard.c): its type and its bytes, each the window's own
 * memory, freed by the next copy or the window's close.
 */
struct keiui_copy_item {
	char *type;
	char *data;
	size_t length;
};

/*
 * The data device the selection and the drags come through (clipboard.c):
 * one for all the windows of an application, and one of its own for a
 * window without one, so that a connection has a single device (a
 * compositor may let a source be read from one of them only).  It holds
 * the device, the selection's offer and whether it has text (and the UTF-8
 * type) with the names of all its types, the types heard of the offer being
 * described (kept apart, for a drag's offer may come before the selection's
 * types are done with), the window a drag is over (NULL for none), the offer
 * of a drag refused where it is now (kept until the drag leaves, for a
 * compositor may end the drag when it is destroyed), and who the record
 * belongs to: the application or the window, the other NULL.  It lives
 * until the application or the window closes; a zeroed record has no device.
 */
struct keiui_data_device {
	struct wl_data_device *device;
	struct wl_data_offer *offer;
	int offer_text;
	int offer_utf8;
	int pending_text;
	int pending_uris;
	int pending_image;
	int pending_utf8;
	char *pending_types[KEIUI_OFFER_TYPES];
	unsigned pending_type_count;
	char *offer_types[KEIUI_OFFER_TYPES];
	unsigned offer_type_count;
	struct kl_window *over;
	struct wl_data_offer *refused;
	struct kl_app *app;
	struct kl_window *window;
};

/*
 * One application (app.c, WS131 p015), from kl_app_open to kl_app_close:
 * its connection and the one registry, the globals it announced, the
 * app_id its windows get, its windows, the events queued (a ring), the
 * system and the menu service (made when first
 * asked for), and the next application open (the library's list, read by
 * libkeiland's objects to bind from an application's registry).
 */
/*
 * An event posted that waits for the application's dispatch (kl_app_post,
 * kl_window_post from another thread): the event as it is to be queued, and
 * the next one.
 */
struct keiui_post {
	struct kl_app_event event;
	struct keiui_post *next;
};

struct kl_app {
	struct wl_display *display;
	struct wl_registry *registry;
	struct keiui_app_global globals[KEIUI_APP_GLOBALS];
	unsigned global_count;
	char *application;

	/* The screens, bound once for all its windows. */
	struct keiui_outputs outputs;

	/* The data device of the selection and the drags, one for all its windows. */
	struct keiui_data_device data;

	/* The windows, a list through their app_next. */
	struct kl_window *windows;

	/* The events waiting: the oldest's slot and how many. */
	struct kl_app_event events[KEIUI_APP_EVENTS];
	unsigned event_first;
	unsigned event_count;

	/*
	 * The events posted that wait for a dispatch, oldest first (post_lock
	 * holds them, for they come from any thread): post_wake is rung when
	 * the first comes, and the dispatch moves them into the queue.  thread
	 * is the application's, whose posts go straight into the queue while
	 * none waits here.
	 */
	struct keiui_lock post_lock;
	struct keiui_post *post_first;
	struct keiui_post *post_last;
	struct keiui_wake post_wake;
	int post_open;
	keiui_thread_id thread;

	/* The processes the application started, a list through their app_next (process.c). */
	struct kl_process *processes;

	/* The copies of programs bound to the application, a list through their app_next (instance.c). */
	struct kl_instance *instances;

	/* The system's security keys, made by the first call that asks (security-key-client.c); NULL before. */
	struct keiui_security_keys *security_keys;

	/* The system and the menu service, and whether the service was tried (a compositor without it says so once). */
	struct kl_system *system;
	struct kl_menu_service *menu_service;
	int menu_tried;

	/* The desktop's appearance watched (NULL under a compositor without it). */
	struct kl_appearance *appearance;

	/*
	 * The desktop's settings, whose language is watched (NULL without
	 * memory for them), and the language as last heard (kl_app_language).
	 */
	struct kl_settings *settings;
	char language[KL_TR_NAME_MAX + 1U];

	struct kl_app *next;
};

/*
 * One swapchain image and what draws into it: its view and framebuffer
 * (the quad's), the semaphore its present waits for, and what of the
 * frame changed since it was last written (the copy's, ws210-p013).
 */
struct keiui_present_target {
	VkImage image;
	VkImageView view;
	VkFramebuffer framebuffer;
	VkSemaphore rendered;
	struct keiui_stale stale;
};

/*
 * The Vulkan presenter (Text Editor's present.c): the swapchain over the
 * window's surface, and the CPU's frame copied onto an image of it, by
 * the parts the image lacks from a staging buffer (ws210-p013), or, on a
 * surface whose images take no copy, whole by a quad that samples the
 * canvas image.  It lives from the window's opening to its closing.
 */
struct keiui_present {
	/* The instance, the surface of the window, the device and its queue. */
	VkInstance instance;
	VkSurfaceKHR surface;
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;

	/* The swapchain, its format and extent, whether it is see-through, and one target per image. */
	VkSwapchainKHR swapchain;
	VkFormat format;
	int premultiplied;
	VkExtent2D extent;
	struct keiui_present_target *targets;
	uint32_t count;

	/* The pass and the pipeline that draw the canvas, and what the pipeline binds. */
	VkRenderPass pass;
	VkDescriptorSetLayout set_layout;
	VkPipelineLayout layout;
	VkPipeline pipeline;
	VkDescriptorPool descriptor_pool;
	VkDescriptorSet set;
	VkSampler sampler;

	/*
	 * Whether the frames are copied into the images (the surface's images
	 * take a transfer; else the quad draws them), decided with the first
	 * swapchain, and whether each frame is copied whole all the same (the
	 * diagnostic KL_PRESENT_WHOLE=1, the reference of the copy by
	 * parts).
	 */
	int copying;
	int path_chosen;
	int force_whole;

	/*
	 * The staging buffer the copy reads (host-written, mapped for good at
	 * canvas_map, canvas_pitch bytes a row) and its memory.
	 */
	VkBuffer staging;
	VkDeviceMemory staging_memory;

	/*
	 * The diagnostic KL_PRESENT_CHECK=1: each image written is read
	 * back into a buffer and compared with the staging buffer, and the
	 * first difference is told once (KEILAND PRESENT_STALE).  The buffer,
	 * its memory and map, and whether a difference was told.
	 */
	int check;
	VkBuffer readback;
	VkDeviceMemory readback_memory;
	unsigned char *readback_map;
	int stale_told;

	/* The canvas image (linear, host-written; the quad's), its memory, view and map, and whether it was made ready. */
	VkImage canvas;
	VkDeviceMemory canvas_memory;
	VkImageView canvas_view;
	unsigned char *canvas_map;
	size_t canvas_pitch;
	int canvas_ready;

	/*
	 * Whether the canvas holds the last frame whole, so that a frame may
	 * be copied into it by its changed part alone (0 for a new canvas),
	 * and whether the device names that part to the window system
	 * (VK_KHR_incremental_present; BUG-221).
	 */
	int canvas_whole;
	int incremental;

	/* The quad's vertices, in host-visible memory. */
	VkBuffer vertices;
	VkDeviceMemory vertex_memory;

	/* One command buffer, the fence that says it finished and the acquire semaphore. */
	VkCommandPool pool;
	VkCommandBuffer command;
	VkFence fence;
	VkSemaphore acquired;

	/* The device's name (kl_window_device_name, WS131 p019). */
	char device_name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];

	/* The Vulkan call that failed last, and the last frame's copy, acquire, present and wait times (milliseconds). */
	const char *operation;
	unsigned copy_ms;
	unsigned acquire_ms;
	unsigned present_ms;
	unsigned wait_ms;

	/* The times of the last frame's steps, for the trace of the frames (KL_TRACE_FRAMES=1, trace.h). */
	struct keiui_present_stamps stamps;
};

/* One wl_shm buffer: its window, the pixels mapped, their size, and whether the compositor still reads it. */
struct keiui_shm_buffer {
	struct kl_window *window;
	struct wl_buffer *buffer;
	uint32_t *pixels;
	size_t size;
	int width;
	int height;
	int busy;
};

/* What a paste is at (kl_window_paste_start, clipboard.c). */
enum keiui_paste_state {
	KEIUI_PASTE_NONE,		/* the place is free */
	KEIUI_PASTE_READING,		/* the pipe is read (fd -1: the window's own text, done at the next dispatch) */
	KEIUI_PASTE_ASKING,		/* read to its end; the compositor is asked whether the owner is still there */
	KEIUI_PASTE_ENDED,		/* over, its input not queued yet */
	KEIUI_PASTE_TOLD		/* its input was queued; the data stays until kl_window_paste_end */
};

/*
 * A paste under way, from kl_window_paste_start to kl_window_paste_end or
 * the window's close: its number, the pipe it reads (the owner's end is
 * with the owner), how it ended (code, as its input tells it), the data
 * read so far in room bytes of memory of its own, the most it may be, when
 * it has waited too long for more and for all of it (keiui_clock_ms's
 * clock), and the selection it is of (KL_SELECTION_*).  After the pipe's end
 * the compositor is asked after the owner: question is the sync not answered
 * yet (NULL for none) and asked how many were sent.
 */
struct keiui_paste {
	enum keiui_paste_state state;
	int32_t number;
	int fd;
	int code;
	char *data;
	size_t length;
	size_t room;
	size_t limit;
	uint64_t quiet_due_ms;
	uint64_t due_ms;
	unsigned selection;
	unsigned asked;
	struct wl_callback *question;
};

/*
 * A text on its way to another program that did not take it all at once,
 * until all of it is written, its reader goes, its time is up or the
 * window closes: the pipe, a copy of the text, how much of the copy is
 * written, when it is given up if the reader takes no more (put off while it
 * does) and when it is given up at last.  data NULL: the place is free.
 */
struct keiui_sending {
	int fd;
	char *data;
	size_t length;
	size_t written;
	uint64_t due_ms;
	uint64_t end_ms;
};

/*
 * One window, from kl_window_open to kl_window_close: the connection
 * and its globals, the surface and its roles, the size, the input's state
 * and queue, the presenter, and the clipboard's and the primary
 * selection's objects and copies.
 */
struct kl_window {
	/* The connection and the globals bound from it. */
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct wl_shm *shm;
	struct xdg_wm_base *shell;
	struct wl_seat *seat;
	struct wl_pointer *pointer;
	struct wl_keyboard *keyboard;
	struct wl_touch *touch;

	/* The window: its surface and roles. */
	struct wl_surface *surface;
	struct xdg_surface *role;
	struct xdg_toplevel *toplevel;
	struct zxdg_decoration_manager_v1 *decoration_manager;
	struct zxdg_toplevel_decoration_v1 *decoration;

	/* Keymap state from libxkbcommon when the compositor sends an XKB keymap. */
	struct keiui_xkb *xkb;

	/* The desktop's surface role instead of a toplevel (KL_VERSION 46, Files' desktop; NULL for a window), and its place on the screen. */
	struct kl_desktop *desktop;
	int32_t desktop_x;
	int32_t desktop_y;

	/* The size the compositor asked for, the largest the window may choose (0 when not known), and the size it would like. */
	uint32_t width;
	uint32_t height;
	uint32_t bounds_width;
	uint32_t bounds_height;
	uint32_t preferred_width;
	uint32_t preferred_height;

	/* The smallest size a library window asked of the compositor for what it shows (0: none asked). */
	uint32_t min_width;
	uint32_t min_height;

	/* Whether the first configure arrived, and whether the last one made the window fullscreen (libkeiui's version 10) or maximized (KL_VERSION 45). */
	int configured;
	int fullscreen;
	int maximized;

	/*
	 * The configures whose acknowledgement waits for the application
	 * (KL_VERSION 109, kl_window_set_configure_deferred), all on the
	 * window's thread: whether the window defers them; whether the
	 * toplevel's configure just read changed the size (for the surface's
	 * configure that ends it); whether one waits, the latest waiting serial
	 * and the count of size changes deferred (which tells the application's
	 * take from a later size); and the last take: whether it waits for its
	 * acknowledgement, its serial and the count it was taken at.
	 */
	int configure_deferred;
	int configure_resized;
	int configure_waiting;
	uint32_t configure_serial;
	uint32_t configure_sizes;
	int configure_taken;
	uint32_t configure_taken_serial;
	uint32_t configure_taken_sizes;

	/*
	 * The screens (KL_VERSION 45, 121): the table this window hears of
	 * (the application's, or own_outputs for a window of its own
	 * connection; NULL for a window that hears of none), the serial of the
	 * last time the window entered each (0: not on it) and the count that
	 * numbers them.
	 */
	struct keiui_outputs own_outputs;
	struct keiui_outputs *outputs;
	uint64_t entered_serial[KEIUI_OUTPUTS];
	uint64_t enter_count;

	/*
	 * The pointer's place, the modifiers held (KL_MOD_*), the serial of
	 * the last input (for the selections), and the serial of the last press
	 * of a button or a finger (a context menu opens for a press).
	 */
	double pointer_x;
	double pointer_y;
	unsigned modifiers;
	uint32_t serial;
	uint32_t press_serial;

	/*
	 * The scrolling of the pointer's frame being received (KL_VERSION 40,
	 * BUG-211): what the axis events come from (axis_source comes first in
	 * a frame; a wheel's until told otherwise, and again after the frame),
	 * and whether the frame already told the end of the fingers' scrolling.
	 */
	unsigned axis_source;
	int axis_stopped;

	/*
	 * Whether the pointer and the keyboard are on the window's own surface,
	 * and the fingers down on other surfaces of the program (a file
	 * chooser's window): their input is not the window's.
	 */
	int pointer_ours;
	uint32_t pointer_buttons;
	int keyboard_ours;
	int32_t foreign[KEIUI_WINDOW_FOREIGN];
	unsigned foreign_count;

	/* The key held for repeating (0 when none), when it repeats next (milliseconds), and the repeat's delay and interval. */
	uint32_t repeat_key;
	uint64_t repeat_at;
	uint32_t repeat_delay;
	uint32_t repeat_interval;

	/* The inputs waiting, a ring: the oldest's slot and how many. */
	struct kl_window_event events[KEIUI_WINDOW_EVENTS];
	unsigned event_first;
	unsigned event_count;

	/*
	 * The whole texts of the field inputs whose own text was cut (KL_VERSION
	 * 129, window-declare.c, kl_window_control_text): each slot's text and
	 * the number the input carries in end (0 is no text), the last number
	 * given and which of the KL_WINDOW_CONTROL_DONE slots is next.
	 */
	struct {
		int32_t number;
		char *text;
	} control_texts[KEIUI_CONTROL_TEXTS];
	int32_t control_text_number;
	unsigned control_text_next;

	/*
	 * How the frames are shown, the presenters, and whether a failure of
	 * the Vulkan presenter was told on stderr (once, BUG-290).
	 */
	unsigned present;
	struct keiui_present vulkan;
	int present_told;
	struct keiui_shm_buffer buffers[KEIUI_SHM_BUFFERS];
	uint32_t shm_width;
	uint32_t shm_height;

	/*
	 * The clipboard (clipboard.c): the data device manager, the record of
	 * the data device the window uses (the application's, or own_data for
	 * a window without one; NULL for a window that shares nothing), the
	 * window's source while its copy is the selection, the window's own
	 * copied text (NULL for a copy without one) and the items beside it
	 * (which the source sends).
	 */
	struct wl_data_device_manager *data_manager;
	struct keiui_data_device *data;
	struct keiui_data_device own_data;
	struct wl_data_source *data_source;
	char *clipboard;
	size_t clipboard_length;
	struct keiui_copy_item copies[KEIUI_COPY_ITEMS];
	unsigned copy_count;

	/*
	 * The clipboard by type (KL_VERSION 123, clipboard.c): the pastes under
	 * way with the last number given, and the copies on their way to other
	 * programs (the primary selection's too).  paste_asking is 1 while a
	 * paste that waits inside its call (kl_window_paste) asks the compositor
	 * after the owner, which runs listeners.
	 */
	struct keiui_paste pastes[KEIUI_PASTES];
	int32_t paste_number;
	int paste_asking;
	struct keiui_sending sendings[KEIUI_SENDINGS];

	/*
	 * Drops (clipboard.c, WS131 p018, Terminal's ws035-p088 moved here):
	 * the types the window takes (KL_DROP_*, 0 refuses every drag), the
	 * drag over the window (NULL for none) with its enter's serial and the
	 * types it has, and whether it was dropped and waits for
	 * kl_window_take_drop.
	 */
	unsigned drop_types;
	struct wl_data_offer *drop_offer;
	uint32_t drop_serial;
	unsigned drop_offered;
	int drop_pending;

	/*
	 * The last answer sent for the drag over the window (ws189-p002): an
	 * answer the application repeats at each motion is not sent again.
	 * drop_answered is 0 until the first answer to the drag's enter.
	 */
	int drop_answered;
	unsigned drop_answer_actions;
	unsigned drop_answer_preferred;

	/* Whether the drag over the window offers UTF-8 text (else its text is read as plain text, ws189-p002). */
	int drop_utf8;

	/*
	 * The names of the types the drag over the window offers, taken from the
	 * offer when it came over the window and freed when the offer goes.  A
	 * drag with none of the types the window reads is accepted by the first.
	 */
	char *drop_names[KEIUI_OFFER_TYPES];
	unsigned drop_name_count;

	/* The milliseconds the reads of the drop have waited for its source, all of them together. */
	uint64_t drop_read_ms;

	/*
	 * A pen tablet (tablet.c, WS131 p018): the manager and the seat's
	 * tablets (NULL until kl_window_accept_tablet), and the tools.
	 */
	struct zwp_tablet_manager_v2 *tablet_manager;
	struct zwp_tablet_seat_v2 *tablet_seat;
	struct keiui_tablet_tool *tools[KEIUI_TABLET_TOOLS];
	unsigned tool_count;

	/* Whether a held key repeats (kl_window_set_repeat; on unless the application turned it off). */
	int repeat_off;

	/* Where the drag over the window is (surface pixels, from its enter and motions). */
	double drop_x;
	double drop_y;

	/*
	 * A drag of the window's own (Terminal's ws035-p093, Files'
	 * ws035-p084): its source (NULL for none), the types it offers with a
	 * copy of each one's data, and the action the compositor chose last.
	 */
	struct wl_data_source *drag_source;
	char *drag_types[KEIUI_DRAG_TYPES];
	char *drag_data[KEIUI_DRAG_TYPES];
	size_t drag_lengths[KEIUI_DRAG_TYPES];
	unsigned drag_count;
	unsigned drag_action;

	/*
	 * The picture carried under the pointer by the window's own drag
	 * (ws189-p002): a surface of no role and its buffer, NULL while the
	 * drag has none; both go when the drag ends.
	 */
	struct wl_surface *drag_icon;
	struct keiui_shm_buffer drag_icon_buffer;

	/* The compositor's content type manager and the surface's content type object (ws122-p005b), NULL until bound and asked. */
	struct wp_content_type_manager_v1 *content_manager;
	struct wp_content_type_v1 *content_type;

	/*
	 * The pointer's cursor shape: the compositor's manager, the device
	 * made for the seat's current pointer (destroyed when the pointer
	 * goes or the window closes), the serial of the pointer's last enter
	 * on this window's surface, and the cursor last requested
	 * (KL_CURSOR_*; KL_CURSOR_ARROW by default).
	 */
	struct wp_cursor_shape_manager_v1 *cursor_manager;
	struct wp_cursor_shape_device_v1 *cursor_device;
	uint32_t pointer_enter_serial;
	unsigned cursor_shape;

	/* The primary selection (primary.c), the same parts as the clipboard's. */
	struct zwp_primary_selection_device_manager_v1 *primary_manager;
	struct zwp_primary_selection_device_v1 *primary_device;
	struct zwp_primary_selection_source_v1 *primary_source;
	struct zwp_primary_selection_offer_v1 *primary_offer;
	int primary_offer_text;
	int primary_pending_text;
	int primary_offer_utf8;
	int primary_pending_utf8;
	char *primary_text;
	size_t primary_length;

	/*
	 * The text input (text-input.c, libkeiui's version 6): the compositor's
	 * manager and the seat's text input, whether the application asks for
	 * it and whether the text input is on the window's surface (enabled
	 * when both), the commits made (the done's serial), the one from which
	 * a done is for the field that has the text input now, the caret's
	 * rectangle, and what the events before a done carried.
	 */
	struct zwp_text_input_manager_v3 *text_manager;
	struct zwp_text_input_v3 *text_input;

	/* What the keys type in the text input (input-mode.c; NULL with a compositor without it) and the value last heard, KL_TEXT_MODE_*. */
	struct kl_input_mode *input_mode;
	unsigned text_mode;
	int text_wanted;
	/* Whether kl_ui_window_text last asked for text in a secret field. */
	int text_ui_secret;

	/* Whether kl_ui_window_text last told a field's text around its caret. */
	int text_ui_told;
	int text_entered;
	int text_enabled;
	int text_focus_valid;
	uint32_t text_focus_id;
	uint32_t text_focus_index;
	uint32_t text_commits;
	uint32_t text_since;
	int32_t text_cursor[4];

	/* Set while the title bar asks for the text of its field: the caret the widgets give is in the bar, and the bar tells it moved. */
	int text_caret_skip;
	char text_commit[KEIUI_TEXT_COMMIT];
	/*
	 * A text to commit or a deletion came and the text around the caret
	 * was not told since it was carried out: it is told once then, even
	 * when it stays the same (an input method learns that the field did
	 * not take what it gave).
	 */
	int text_reply_owed;
	char text_preedit[KL_WINDOW_PREEDIT_MAX];
	int32_t text_preedit_begin;
	int32_t text_preedit_end;
	int text_preedit_shown;
	uint32_t text_before;
	uint32_t text_after;

	/* What the program asked of the text input while the library's title bar had it (chrome.h). */
	struct keiui_text_request text_kept;

	/*
	 * The whole texts of the composed-text inputs whose own text was cut
	 * (KL_VERSION 131, text-input.c, kl_window_preedit_text): each slot's
	 * text and the number the input carries in code (0 is no text), and the
	 * last number given.
	 */
	struct {
		uint32_t number;
		char *text;
	} preedit_texts[KEIUI_PREEDIT_TEXTS];
	uint32_t preedit_number;

	/*
	 * What an input method reads around the caret (KL_VERSION 68,
	 * kl_window_text_context): whether the application told a text, the
	 * text (cut around the caret), the caret's and the anchor's byte
	 * offsets in it, and the field's hints and purpose (NONE and NORMAL
	 * until told).
	 */
	int text_context_set;
	char text_surrounding[KL_TEXT_SURROUNDING_MAX];
	uint32_t text_surrounding_cursor;
	uint32_t text_surrounding_anchor;
	uint32_t text_hint;
	uint32_t text_purpose;

	/*
	 * A window on another's connection (a file chooser's, ws090-p006): the
	 * connection is the application's and stays open, and the owner hears
	 * of queued input and of a buffer given back from a wl_display.sync
	 * after the events that queued it (notify, its data, and the sync
	 * asked for).
	 */
	int shared;
	void (*notify)(void *data);
	void *notify_data;
	struct wl_callback *notify_sync;

	/*
	 * The on-screen keyboard's inset (libkeiui's version 7, ws102-p015): libkeiland's
	 * object (NULL with a compositor without it), the covered widths from
	 * the right and bottom edges last heard, and the application's callback.
	 */
	struct kl_keyboard_inset *inset;
	int inset_right;
	int inset_bottom;
	kl_window_keyboard_inset_fn inset_callback;
	void *inset_data;

	/*
	 * The editing operations (libkeiui's version 8, ws102-p017, edit.c):
	 * libkeiland's object (NULL with a compositor without it), whether a
	 * selection is being made, the state the application told and whether
	 * it did, and the application's callback.
	 */
	struct kl_edit *edit;
	int selecting;
	int edit_told;
	unsigned edit_state;
	kl_window_edit_fn edit_callback;
	void *edit_data;

	/*
	 * A window of an application (KL_VERSION 26): the application, the
	 * next of its windows, and whether its input is kept from the queue
	 * (while it is made: its first configure is not news).
	 */
	struct kl_app *app;
	struct kl_window *app_next;
	int app_quiet;

	/*
	 * What the application asked of the window's input and frames
	 * (KL_PACING_*, kl_window_set_pacing, ws210-p014 F2.1): with
	 * KL_PACING_MOTION a pointer's motion takes the place of the newest
	 * input queued when that is a motion of the window too.  0 by default.
	 * With KL_PACING_FRAME (KL_VERSION 92) the next frame waits for the
	 * compositor to take the last one: the pace, and the frame callback
	 * asked for with it (pace_callback, NULL when none is awaited).
	 */
	unsigned pacing;
	struct keiui_pace pace;
	struct wl_callback *pace_callback;

	/*
	 * The trace of the window's frames (the diagnostic KL_TRACE_FRAMES=1,
	 * trace.h): made with the first frame shown when it is asked for
	 * (trace_checked: the environment was read), NULL otherwise; each
	 * frame traced awaits a frame callback of its own.
	 */
	struct keiui_trace *trace;
	int trace_checked;

	/*
	 * The declarative menus, controls and glass (window-declare.c): the
	 * action states, the menu's, the controls' and the popup's models and
	 * the objects that show them (a menu service of the window's own when
	 * it is not an application's), and the glass with the panels sent.
	 */
	struct keiui_declare_states action_states;
	struct keiui_declare_model menu_model;
	struct keiui_declare_model control_model;
	struct keiui_declare_model popup_model;
	struct kl_menu_service *menu_service;
	struct kl_menu *menu;
	struct kl_window_menu *window_menu;
	struct kl_menu *popup_menu;
	struct kl_context_menu *popup;
	struct kl_titlebar *titlebar;

	/* The tabs in the titlebar (window-declare.c, WS131 p018): the ones shown, how many, the options and whether any were ever sent. */
	struct keiui_tab tabs[KEIUI_WINDOW_TABS];
	size_t tab_count;
	unsigned tab_options;
	int tabs_sent;

	struct kl_glass *glass;
	struct kl_glass_panel glass_panels[KL_GLASS_PANELS_MAX];
	size_t glass_count;
	int glass_sent;

	/* The library's own title bar (chrome.h; NULL for none), and whether the compositor is Keiland's, which draws it. */
	struct keiui_chrome *chrome;
	int keiland;

	/*
	 * The compositor's scale (window-scale.h, KL_VERSION 114): the
	 * viewporter and the fractional scale's manager (NULL under a
	 * compositor without them), and, for a window that follows the scale
	 * (kl_window_follow_scale), its viewport and fractional scale objects.
	 * scale120 is the scale the window is drawn at (120ths; 120 for a
	 * window that does not follow it), and pixel_width and pixel_height
	 * the size of its frames in pixels: width and height above times the
	 * scale (the same for a window that does not follow it).
	 * viewport_width and viewport_height are the logical size last sent as
	 * the viewport's destination (0 for none yet): it is sent again when
	 * the logical size changes, with the configure's acknowledgement, at
	 * kl_window_present_resize or at kl_window_configure_ack, so that it
	 * goes with the first frame of the new size.  A change of the scale
	 * alone keeps the logical size and sends nothing.
	 */
	struct wp_viewporter *viewporter;
	struct wp_fractional_scale_manager_v1 *fractional_manager;
	struct wp_viewport *viewport;
	struct wp_fractional_scale_v1 *fractional;
	int scale_follow;
	unsigned scale120;
	unsigned preferred120;
	uint32_t pixel_width;
	uint32_t pixel_height;
	uint32_t viewport_width;
	uint32_t viewport_height;

	/*
	 * The video shown under the window (video.c, KL_VERSION 119): the
	 * compositor's buffer factory and sub-compositor (NULL under a
	 * compositor without them), the lock that guards what the factory's
	 * overlay_caps told (the window's thread tells it, any thread reads
	 * it), whether it was told and what, and whether an NV12 overlay was
	 * ever told (the video's pictures are offered only after that).
	 */
	struct kl_gpu_buffer_v1 *video_factory;
	struct wl_subcompositor *subcompositor;
	struct keiui_lock video_lock;
	int video_lock_open;
	int video_told;
	struct kl_video_caps video_caps;
	int video_ever_nv12;
};

/* An application's part of its windows (app.c): an event queued for a window (NULL when full), a window gone, and the menu service. */
struct kl_window_event *keiui_app_push(struct kl_app *app, struct kl_window *window);
void keiui_app_forget(struct kl_app *app, struct kl_window *window);
void keiui_app_forget_paste(struct kl_app *app, const struct kl_window *window, int32_t number);
int keiui_app_post_event(struct kl_app *app, const struct kl_app_event *event);
struct kl_app_event *keiui_app_slot(struct kl_app *app);
void keiui_app_forget_process(struct kl_app *app, const struct kl_process *process);
void keiui_app_forget_instance(struct kl_app *app, const struct kl_instance *instance);

/* The copies bound to an application (instance.c): their events queued, one taken, and every one unbound. */
void keiui_instances_queue(struct kl_app *app);
void keiui_instance_taken(struct kl_app_event *event);
void keiui_instances_unbind(struct kl_app *app);
int keiui_window_post_input(struct kl_window *window, uint32_t code, void *data);
struct kl_menu_service *keiui_app_menu_service(struct kl_app *app);

/* The screens of a connection (window.c): one bound into a table, one that went away (its slot, or KEIUI_OUTPUTS for none) and every one destroyed. */
void keiui_outputs_bind(struct keiui_outputs *table, struct wl_registry *registry, uint32_t name);
unsigned keiui_outputs_remove(struct keiui_outputs *table, uint32_t name);
void keiui_outputs_destroy(struct keiui_outputs *table);

/* A window of an application (window.c). */
struct kl_window *keiui_window_open_app(struct kl_app *app, const struct kl_window_options *options);

/* The declarative parts of a window (window-declare.c): their models made, and their objects taken away before the window. */
void keiui_declare_window_init(struct kl_window *window);
void keiui_declare_window_close(struct kl_window *window);

/* A window on the application's connection, and its owner's wake-up (window.c). */
struct kl_window *keiui_window_open_shared(struct wl_display *display, struct xdg_toplevel *parent, const struct kl_window_options *options, uint32_t min_width, uint32_t min_height);
void keiui_window_set_notify(struct kl_window *window, void (*notify)(void *data), void *data);
void keiui_window_wake(struct kl_window *window);

/* A content size the library's title bar chose without a configure (window.c). */
void keiui_window_content(struct kl_window *window, uint32_t width, uint32_t height);

/* The window's clock in milliseconds (window.c). */
uint64_t keiui_clock_ms(void);

/* The compositor's scale (window.c): a window made to follow it, and a place in logical units in the window's pixels. */
int keiui_window_follow_scale(struct kl_window *window);
double keiui_window_pixels(const struct kl_window *window, double units);

/* Whether the keys come with the text of the compositor's keymap (window.c). */
int keiui_window_keymapped(const struct kl_window *window);

/* Places between the window's pixels and the logical units (window.c). */
int32_t keiui_window_units_point(const struct kl_window *window, int32_t pixels);
void keiui_window_units_rect(const struct kl_window *window, int32_t *x, int32_t *y, int32_t *width, int32_t *height);
void keiui_window_units_panels(const struct kl_window *window, const struct kl_glass_panel *panels, size_t count, struct kl_glass_panel *units);

/* The Vulkan presenter (present.c). */
VkResult keiui_present_open(struct keiui_present *present, struct kl_window *window);
VkResult keiui_present_resize(struct keiui_present *present, uint32_t width, uint32_t height);
VkResult keiui_present_frame(struct keiui_present *present, const uint32_t *pixels, size_t stride, const struct kl_rect *parts, unsigned count);
void keiui_present_close(struct keiui_present *present);
int keiui_present_lost(struct keiui_present *present);

/* The shared-memory presenter (present-shm.c). */
int keiui_shm_present(struct kl_window *window, const uint32_t *pixels, size_t stride);
int keiui_shm_make(struct kl_window *window, struct keiui_shm_buffer *buffer, int width, int height);
void keiui_shm_free(struct keiui_shm_buffer *buffer);
void keiui_shm_close(struct kl_window *window);

/* The clipboard (clipboard.c) and the primary selection (primary.c). */
void keiui_clipboard_bind(struct kl_window *window, struct wl_registry *registry, uint32_t name, uint32_t version);
void keiui_clipboard_start(struct kl_window *window);
void keiui_clipboard_close(struct kl_window *window);
void keiui_clipboard_device_close(struct keiui_data_device *data);
void keiui_primary_bind(struct kl_window *window, struct wl_registry *registry, uint32_t name);
void keiui_primary_start(struct kl_window *window);
void keiui_primary_close(struct kl_window *window);

/* The security keys (security-key-client.c): let go as the application closes. */
void keiui_security_keys_close(struct kl_app *app);

/*
 * The pipes of a window's pastes and of its copies on their way (clipboard.c):
 * the descriptors a dispatch waits for (their count; at most room), a wait
 * shortened to their times, what can move on moved and what ran out of time
 * given up, a selection read from a pipe inside the call, a text written to
 * another program's descriptor without waiting for it, and a paste's input
 * taken out of the window's queue (window.c).
 */
unsigned keiui_clipboard_fds(struct kl_window *window, struct pollfd *fds, unsigned room);
int keiui_clipboard_wait(const struct kl_window *window, int timeout_ms);
void keiui_clipboard_step(struct kl_window *window);
size_t keiui_clipboard_receive(struct kl_window *window, int fd, unsigned selection, char *text, size_t size);
void keiui_clipboard_send_text(struct kl_window *window, int fd, const char *text, size_t length);
void keiui_window_forget_paste(struct kl_window *window, int32_t number);

/* A pen tablet (tablet.c), and an input's time from the compositor's (window.c). */
void keiui_tablet_bind(struct kl_window *window, struct wl_registry *registry, uint32_t name);
void keiui_tablet_close(struct kl_window *window);
void keiui_window_stamp(struct kl_window_event *event, uint32_t time);

/* The text input (text-input.c). */
void keiui_text_input_bind(struct kl_window *window, struct wl_registry *registry, uint32_t name);
void keiui_text_input_start(struct kl_window *window);
void keiui_text_input_close(struct kl_window *window);
void keiui_text_mode_told(void *data, uint32_t mode);
struct kl_window_event *keiui_window_push(struct kl_window *window, unsigned kind);

/* The editing operations (edit.c): made with the window, the state sent before each wait, a key moved with Shift while selecting, and the end. */
void keiui_edit_start(struct kl_window *window);
void keiui_edit_update(struct kl_window *window);
void keiui_edit_key(struct kl_window *window, struct kl_window_event *event);
void keiui_edit_close(struct kl_window *window);

#endif
