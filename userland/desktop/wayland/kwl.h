/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Shared state for the Wayland compositor.
 *
 * The compositor draws in window mode (WS035 compositing design, D0): a background
 * and every window, bottom to top, fullscreen ones too, with Vulkan into a
 * VK_KHR_display swapchain (compose.c); a window's image is imported once
 * per wl_buffer (import.c).  The direct scanout of a fullscreen window's
 * image (fullscreen mode) was removed in ws099-p015.  The WS014/WS029 scope had
 * no input; WS031 p013 extends it with one seat ("seat0", wl_seat v5):
 *
 * - Every /dev/input/eventN reporting REL_X+REL_Y or ABS_X+ABS_Y is a
 *   pointer and every one reporting KEY_A and KEY_Z is a keyboard.  Nodes are
 *   scanned at start-up and when records of the system's events were lost;
 *   a node that comes later is opened by the devices' thread on its event
 *   (through sessiond's seat socket in a session it started, io.c), and,
 *   where the backend does not tell the devices' comings, the nodes are
 *   scanned every KWL_INPUT_SCAN_MS; a node that fails a read is closed.
 *   Capabilities follow the open nodes.
 * - Focus is the surface currently on the display; its client's pointer and
 *   keyboard objects get enter when it is shown and leave when it is replaced,
 *   unmapped or destroyed.  Clients without seat objects get nothing.
 * - Pointer positions are integer surface pixels (0..width-1, 0..height-1) sent
 *   as wl_fixed.  An absolute device's range is mapped linearly onto the
 *   surface; relative motion is added and clamped; the start is the centre.
 * - Buttons are Linux BTN_* codes.  A wheel notch is axis value 15.0 (negative
 *   is up/left) with axis_source wheel and axis_discrete +-1 for v5 pointers.
 *   Each evdev report ends with wl_pointer.frame for v5 pointers.
 * - The keyboard sends keymap format no_keymap with a /dev/null descriptor of
 *   size 0, evdev key codes, depressed modifiers (shift 0x1, ctrl 0x4,
 *   alt 0x8, meta 0x40), and repeat_info rate 0 (no client repeat).
 *   Kernel autorepeat events are not forwarded.
 * - wl_pointer.set_cursor is accepted and ignored; nothing draws a cursor and
 *   a cursor surface cannot be committed.
 * - A touch screen (multitouch protocol B) is offered as wl_touch (touch.c,
 *   WS079 p013); the compositor's own gestures see its fingers first.
 */
#ifndef KWL_H
#define KWL_H

#include "userland/desktop/wayland/backend/keiland-backend-gpu.h"
#include "userland/desktop/wayland/backend/keiland-backend-evdev.h"
#include "userland/desktop/wayland/backend/keiland-backend.h"
#include "touchpad.h"
#include "pointer-accel.h"
#include "apps.h"
#include "switcher.h"
#include "swipe.h"
#include "power-layout.h"
#include "../artwork/compose.h"
#include "lid.h"
#include "sleep-rules.h"
#include "super-tap.h"
#include "plane.h"
#include "plain-bar.h"
#include "rotate.h"
#include "scale.h"
#include "title-tap.h"
#include "overlay-state.h"
#include "frame-pace.h"
#include "cursor-box.h"
#include "secret-log.h"
#include "lane.h"
#include "input-thread.h"
#include "seat-answer.h"
#include <poll.h>
#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

/* The room for a language's name and its NUL (libkeiland's KL_TR_NAME_MAX). */
#define KWL_LANGUAGE_NAME_SIZE	32U

/* Bound each connection's wire, descriptor, object and queued-event storage. */
#define KWL_WIRE_MAX		65532U
#define KWL_RIGHTS_MAX		32U
#define KWL_OBJECT_MAX		4096U

/*
 * The rectangles a wl_region keeps of those added to it (ws270-p007): an
 * opaque region needs no more than a few, and a region of more is kept as
 * the first ones (less than it is, which is safe for an opaque region).
 */
#define KWL_REGION_RECTS	4U
#define KWL_OUTPUT_MAX		1048576U

/* The first ID of the range the compositor gives the objects it makes for a client. */
#define KWL_SERVER_ID_FIRST	0xff000000U

/* How many cursor images the compositor draws for the shapes clients ask for (cursor.c). */
#define KWL_CURSOR_IMAGES	10U

/* How many sets of the cursor's images at other scales than the output's are kept, one for each head's scale at most. */
#define KWL_CURSOR_SETS		3U

/*
 * The arrow and the shapes' images drawn at another scale than the
 * output's (cursor.c), for a head shown at it: its scale (0: the set is
 * empty) and the images, each made when first drawn (NULL until then).
 */
struct kwl_cursor_set {
	unsigned scale120;
	struct kwl_import *arrow;
	struct kwl_import *images[KWL_CURSOR_IMAGES];
};

/* The most data devices of one client a drag is told to (data.c, ws189-p002: one a window of a program). */
#define KWL_DND_DEVICES		16U

/*
 * The mark a drag shows of what its drop would do (data.c decides it,
 * shell.c draws it, ws189-p002): nothing yet, a copy, a move, a choice to
 * be asked, or no drop.
 */
#define KWL_DND_STATE_NEUTRAL	0U
#define KWL_DND_STATE_COPY	1U
#define KWL_DND_STATE_MOVE	2U
#define KWL_DND_STATE_ASK	3U
#define KWL_DND_STATE_REFUSED	4U

/*
 * Bound the evdev nodes the seat reads and the events one report may carry.
 * The nodes are as many as the kernel's input devices (INPUT_DEVICE_MAX in
 * src/drivers/generic/input.c, BUG-264).
 */
#define KWL_INPUT_MAX		32U
#define KWL_INPUT_FRAME_MAX	64U
#define KWL_INPUT_PATH_MAX	KL_BACKEND_INPUT_PATH_MAX

/* The seat's pause's close of the output (kwl_server's seat_pause_output): to begin, running, done. */
#define KWL_SEAT_OUTPUT_ASK	0U
#define KWL_SEAT_OUTPUT_CLOSING	1U
#define KWL_SEAT_OUTPUT_CLOSED	2U

/*
 * The step of a part read without an event while it lasts (kwl_soon, and a
 * backend that does not wake the event loop), in milliseconds: the pace
 * the loop's passes came at before they waited for events.
 */
#define KWL_SOON_MS	10U

/*
 * How long work refused for want of memory waits before it is tried again
 * (a client's connection, an input device), in milliseconds, and how long
 * the event loop rests when its own wait is refused.
 */
#define KWL_RETRY_MS	20U
#define KWL_REST_MS	10U

/*
 * The places the compositor puts work off, or turns a connection away, for
 * want of memory instead of ending: each is counted, so that a log says
 * whether the way round was taken (memory-short.c).
 */
enum kwl_memory_short {
	/* A drawing fence's reset, done before the slot's next submission instead. */
	KWL_SHORT_RESET = 0,
	/* A client's events, kept queued. */
	KWL_SHORT_SEND,
	/* A client's requests, left in the socket. */
	KWL_SHORT_RECEIVE,
	/* The event loop's wait, or the set it waits on. */
	KWL_SHORT_POLL,
	/* A new connection, turned away. */
	KWL_SHORT_ACCEPT,
	/* An input device's events, left in the device. */
	KWL_SHORT_INPUT,
	/* A line to the session manager, sent again later. */
	KWL_SHORT_SESSION,
	KWL_SHORT_KINDS
};

/* How long after the wall clock's minute turns the clock's timer fires (kwl_clock_follow), in milliseconds. */
#define KWL_MINUTE_LATE_MS	20U

/* The descriptors kwl_watch adds to one wait at most. */
#define KWL_WATCH_MAX	8U

/* Rescan period for evdev nodes that appear after start-up, where the backend does not tell them, in milliseconds. */
#define KWL_INPUT_SCAN_MS	2000U

/* A window's place when the client chooses its size: cascaded from the centre by this step. */
#define KWL_CASCADE_STEP	32

/*
 * The parts of a frame its draws are counted in (--log-frames, KWL DRAWS,
 * ws211-p002): App Home, the desktop layer (the wallpaper, the desktop's
 * icons and the windows), the system bar, and everything else.
 */
#define KWL_SECTION_OTHER	0U
#define KWL_SECTION_HOME	1U
#define KWL_SECTION_LAYER	2U
#define KWL_SECTION_BAR		3U
#define KWL_SECTIONS		4U

/*
 * The kinds of draw a frame's log counts apart (KWL MODES, ws270-p007):
 * the glass look's modes (glass.h's MODE_*, the dark glass after them)
 * and the windows' own quads.
 */
#define KWL_COUNT_TEXT		5U
#define KWL_COUNT_DARK_GLASS	7U
#define KWL_COUNT_QUAD		8U
#define KWL_COUNT_KINDS		9U

/*
 * A frame's draws (--log-frames, ws211-p002): the glass look's shapes and
 * the windows' quads, those in each section, and how often the pipeline and
 * the descriptor set differed from the draw before (what binding only on a
 * change would leave).  last_pipeline and last_set are the draw before's.
 */
struct kwl_draw_counts {
	uint32_t shapes;
	uint32_t quads;
	uint32_t sections[KWL_SECTIONS];
	uint32_t pipelines;
	uint32_t sets;
	/* The commands actually recorded (ws211-p003 review-1 M2): draws, pipeline and set binds, push constants. */
	uint32_t cmd_draws;
	uint32_t cmd_pipelines;
	uint32_t cmd_sets;
	uint32_t cmd_pushes;
	uint64_t last_pipeline;
	uint64_t last_set;
	/*
	 * The pixels the draws cover inside the pass's area (ws270-p006a,
	 * q1537): those drawn without blending, which the GPU's hidden
	 * surface removal can skip under later opaque draws, and those
	 * blended, which are all shaded.
	 */
	uint64_t opaque_pixels;
	uint64_t blended_pixels;
	/* The draws and their pixels inside the pass's area by kind (KWL MODES, ws270-p007). */
	uint32_t kind_draws[KWL_COUNT_KINDS];
	uint64_t kind_pixels[KWL_COUNT_KINDS];
};

/*
 * The glass look (glass.c): a title bar's height, the system bar's height,
 * the gap between a title bar and its body, the margin at the output's edges,
 * and so the highest a body may be.  BTN_LEFT is the left mouse button.
 *
 * The system bar is as high as a window's title bar (ws099-p031, the
 * 2026-10-04 user: the two are one height), so it is defined from it.
 */
#define KWL_GLASS_TITLE		44
#define KWL_GLASS_BAR		KWL_GLASS_TITLE
#define KWL_GLASS_GAP		8
#define KWL_GLASS_MARGIN	12
#define KWL_GLASS_TOP		(KWL_GLASS_BAR + KWL_GLASS_MARGIN + KWL_GLASS_TITLE + KWL_GLASS_GAP)

/*
 * The system bar's middle line.  What is drawn in the bar (its icons, its
 * text's baseline, its separators and pills) keeps its size and is placed
 * from this line, so it stays centred whatever the bar's height.
 */
#define KWL_GLASS_BAR_MIDDLE	(KWL_GLASS_BAR / 2)

/*
 * How far a docked (maximized) window's body keeps from the screen's edges
 * and the system bar on every side (ws099-p038, the 2026-10-06 user
 * decision), and where its body starts: just under the system bar.  In
 * logical units, as every measure of the plane; the output's scale maps
 * them to its pixels where it is drawn (scale.h).
 */
#define KWL_GLASS_DOCK_PAD	8
#define KWL_GLASS_DOCK_TOP	(KWL_GLASS_BAR + KWL_GLASS_DOCK_PAD)
#define KWL_BUTTON_LEFT		0x110U
#define KWL_TITLE_MAX		256U

struct kwl_server;
struct kwl_client;
struct kwl_object;
struct kwl_notify_model;
struct kwl_compose;
struct kl_backend;
struct kwl_import;
struct kwl_panels;
struct kwl_ime;
struct kwl_device_batch;

/* Each live protocol identity has one immutable interface and negotiated version. */
enum kwl_kind {
	KWL_DISPLAY,
	KWL_REGISTRY,
	KWL_COMPOSITOR,
	KWL_SURFACE,
	KWL_REGION,
	KWL_CALLBACK,
	KWL_BUFFER,
	KWL_OUTPUT,
	KWL_WM,
	KWL_XDG_SURFACE,
	KWL_TOPLEVEL,
	KWL_FACTORY,
	KWL_GPU_OBJECT,
	KWL_SEAT,
	KWL_POINTER,
	KWL_KEYBOARD,
	KWL_SHM,
	KWL_SHM_POOL,
	KWL_MENU_MANAGER,
	KWL_MENU,
	KWL_TOPLEVEL_MENU,
	KWL_POSITIONER,
	KWL_POPUP,
	KWL_SUBCOMPOSITOR,
	KWL_SUBSURFACE,
	KWL_TITLEBAR_MANAGER,
	KWL_TITLEBAR,
	KWL_DATA_MANAGER,
	KWL_DATA_SOURCE,
	KWL_DATA_DEVICE,
	KWL_DATA_OFFER,
	KWL_PRIMARY_MANAGER,
	KWL_PRIMARY_SOURCE,
	KWL_PRIMARY_DEVICE,
	KWL_PRIMARY_OFFER,
	KWL_DECORATION_MANAGER,
	KWL_DECORATION,
	KWL_CURSOR_SHAPE_MANAGER,
	KWL_CURSOR_SHAPE_DEVICE,
	KWL_VIEWPORTER,
	KWL_VIEWPORT,
	KWL_CONTENT_TYPE_MANAGER,
	KWL_CONTENT_TYPE,
	KWL_GLASS_MANAGER,
	KWL_GLASS,
	KWL_CONTEXT_MENU,
	KWL_TABLET_MANAGER,
	KWL_TABLET_SEAT,
	KWL_TABLET,
	KWL_TABLET_TOOL,
	KWL_TOUCH,
	/* The text input and input method protocols (text-input.c, input-method.c, ws095-p004). */
	KWL_TEXT_INPUT_MANAGER,
	KWL_TEXT_INPUT,
	KWL_INPUT_METHOD_MANAGER,
	KWL_INPUT_METHOD,
	KWL_INPUT_POPUP,
	KWL_KEYBOARD_GRAB,
	KWL_VIRTUAL_KEYBOARD_MANAGER,
	KWL_VIRTUAL_KEYBOARD,
	KWL_IME_STATUS_MANAGER,
	KWL_IME_STATUS,
	/* The desktop surface (desktop.c, ws094-p002). */
	KWL_DESKTOP_MANAGER,
	KWL_DESKTOP_SURFACE,
	/* The keyboard inset (inset.c, ws102-p015). */
	KWL_KEYBOARD_INSET_MANAGER,
	KWL_KEYBOARD_INSET,
	/* The editing operations (edit.c, ws102-p017). */
	KWL_EDIT_MANAGER,
	KWL_EDIT,
	/* KDE's server decoration, which GTK declares its decoration with (decoration.c, ws114-p008). */
	KWL_KDE_DECORATION_MANAGER,
	KWL_KDE_DECORATION,
	/* Keiland's system extension: the manager and the settings (settings.c, WS135), the network, the sound, the power and the devices (system.c, WS131 p010). */
	KWL_SYSTEM_MANAGER,
	KWL_SYSTEM_SETTINGS,
	KWL_SYSTEM_NETWORK,
	KWL_SYSTEM_AUDIO,
	KWL_SYSTEM_POWER,
	KWL_SYSTEM_DEVICES,
	/* The system extension's account (system.c, ws160-p002). */
	KWL_SYSTEM_ACCOUNT,
	/* The system extension's Remote Login (system.c, ws089-p025). */
	KWL_SYSTEM_SHARING,
	/* The system extension's monitor (sysmon.c, WS134 p012). */
	KWL_SYSTEM_MONITOR,
	/* xdg_activation_v1 and its tokens (activation.c, ws089-p016). */
	KWL_ACTIVATION_MANAGER,
	KWL_ACTIVATION_TOKEN,
	/* kl_theme_v1, the desktop's appearance (theme.c, ws089-p017). */
	KWL_THEME,
	/* The system extension's notifications (notify-shell.c, ws156-p002). */
	KWL_SYSTEM_NOTIFY,
	/* The system extension's arrivals of mail (mail-shell.c, ws169-p002). */
	KWL_SYSTEM_MAIL,
	/* The system extension's phone (phone-shell.c, ws170-p004). */
	KWL_SYSTEM_PHONE,
	/* The system extension's printers (printers-shell.c, ws145-p003). */
	KWL_SYSTEM_PRINTERS,
	/* The system extension's displays (displays-shell.c, ws113-p005). */
	KWL_SYSTEM_DISPLAYS,
	/* The system extension's computer, what Settings reads of it (machine-shell.c, ws188-p002). */
	KWL_SYSTEM_MACHINE,
	/* The system extension's Bluetooth (bluetooth-shell.c, ws143-p006). */
	KWL_SYSTEM_BLUETOOTH,
	/* The CLI-owned photo/video library and its watchers (media-library.c). */
	KWL_SYSTEM_MEDIA,
	/* The system extension's admin actions (admin-ask.c). */
	KWL_SYSTEM_ADMIN,
	/* The sound's playback streams, kl_audio_v1 and its streams (audio-stream.c, WS191). */
	KWL_AUDIO,
	KWL_AUDIO_STREAM,
	/* The game mode's lent images, kl_game_v1 and a surface's kl_game_surface_v1 (game.c, scanout.c). */
	KWL_GAME_MANAGER,
	KWL_GAME_SURFACE,
	/* wp_fractional_scale_manager_v1 and a surface's wp_fractional_scale_v1, the scale a surface is best drawn at (surface-outputs.c). */
	KWL_FRACTIONAL_SCALE_MANAGER,
	KWL_FRACTIONAL_SCALE,
	/* zxdg_output_manager_v1 and a wl_output's zxdg_output_v1, the output's logical place and size (protocol.c). */
	KWL_XDG_OUTPUT_MANAGER,
	KWL_XDG_OUTPUT,
	/* kl_security_key_manager_v1 and its requests (key-ask-request.c, key-ask.c). */
	KWL_SECURITY_KEY_MANAGER,
	KWL_SECURITY_KEY_REQUEST,
	/* kl_input_mode_manager_v1 and a text input's kl_input_mode_v1 (input-mode.c). */
	KWL_INPUT_MODE_MANAGER,
	KWL_INPUT_MODE,
	/* kl_app_indicator_manager_v1 and an application's kl_app_indicator_v1 (app-indicator.c). */
	KWL_APP_INDICATOR_MANAGER,
	KWL_APP_INDICATOR,
};

/*
 * The editing operations (edit.c, ws102-p017; kl_edit_v1's actions,
 * in its order) and a window's state's bits (kl_edit_v1.set_state).
 */
#define KWL_EDIT_COPY			0U
#define KWL_EDIT_CUT			1U
#define KWL_EDIT_PASTE			2U
#define KWL_EDIT_UNDO			3U
#define KWL_EDIT_REDO			4U
#define KWL_EDIT_SELECT_ALL		5U
#define KWL_EDIT_SELECT_BEGIN		6U
#define KWL_EDIT_SELECT_END		7U
#define KWL_EDIT_ACTIONS		8U
#define KWL_EDIT_HAS_SELECTION		1U
#define KWL_EDIT_CAN_PASTE		2U
#define KWL_EDIT_CAN_UNDO		4U
#define KWL_EDIT_CAN_REDO		8U
#define KWL_EDIT_SELECTING		16U
#define KWL_EDIT_FLAGS_ALL		31U

/*
 * Where a contact the edge gestures hear comes from (ws079-p010): the
 * pointer's left button, the tip of a pen, or a finger.
 */
enum kwl_contact_source {
	KWL_CONTACT_POINTER,
	KWL_CONTACT_PEN,
	KWL_CONTACT_TOUCH
};

/* The wl_shm formats (ARGB8888 has alpha; XRGB8888's top byte is unused). */
#define KWL_SHM_ARGB8888	0U
#define KWL_SHM_XRGB8888	1U

/*
 * A wl_shm_pool's memory: the client's fd, mapped read-only once at
 * creation and again at resize.  The pool object and each buffer made from
 * it hold a reference; the mapping goes with the last.  broken is set once a
 * fault came while rows were copied from it, and the pool is not read again.
 */
struct kwl_pool {
	int fd;
	void *map;
	size_t size;
	unsigned references;
	unsigned broken;
};

/* Where a wl_shm buffer's pixels are in its pool. */
struct kwl_shm_buffer {
	struct kwl_pool *pool;
	uint32_t offset;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t format;
};

/*
 * The output queue retains unsent bytes through short writes and EAGAIN.
 *
 * A packet may own one descriptor, which travels as SCM_RIGHTS with the
 * packet's first byte and is closed once that byte has been sent; -1 means
 * the event carries no descriptor.
 */
struct kwl_packet {
	struct kwl_packet *next;
	size_t size;
	size_t sent;
	int descriptor;
	unsigned char bytes[1];
};

/*
 * One open evdev node the seat reads.
 *
 * A slot is in use while live is set; the server's fixed table keeps a slot's
 * address stable while the event loop holds it in a poll snapshot.  Events
 * are gathered into frame[] until SYN_REPORT, then applied together.
 */
struct kwl_input_device {
	int fd;
	/*
	 * The descriptor the seat last gave for the device (-1 without a
	 * seat's): kept while it is paused (fd is -1 then), so that the answer
	 * to the seat's next callback names it (kl_backend_seat_device_let_go).
	 * detach_sequence is the last detach asked of the input thread for it.
	 */
	int seat_fd;
	uint64_t detach_sequence;
	unsigned live;
	/*
	 * The input thread reads the descriptor (ws213-p004): set by the
	 * attach command, cleared once a detach is acknowledged.  closing says
	 * the device is going: its record stays until the input thread's last
	 * event of it is applied, so the events before that one still find it,
	 * and no new device takes its slot or its path meanwhile.
	 */
	unsigned attached;
	unsigned closing;
	unsigned pointer;
	/* The device sends keys; letters says that it types with them (A and Z), as volume buttons alone do not. */
	unsigned keyboard;
	unsigned letters;
	unsigned absolute;
	/*
	 * The device points at the display it is on (WS217): a touch screen, an
	 * absolute pointer, a pen whose node says INPUT_PROP_DIRECT.  Its place
	 * is the panel's point, turned back by the output's angle; any other
	 * absolute device (a pen tablet on the desk) maps onto the logical
	 * picture as it is.
	 */
	unsigned direct;
	/* A pen tablet (tablet.c, WS079 p003): its reports go to the tablet, not to apply_frame. */
	unsigned tablet;
	/* A touch screen (touch.c, WS079 p013): its reports go to the touch screen, not to apply_frame. */
	unsigned touch;
	/*
	 * A touch pad (touchpad.c, ws159-p004): its reports go to its touch
	 * pad layer, whose actions move the pointer, press its buttons and
	 * scroll; the layer is the input thread's while the device is attached.
	 */
	unsigned touchpad;
	/*
	 * What the input thread is given when the device is attached (its
	 * kind, an absolute pointer's ranges and first place, a touch pad's
	 * resolution and range; ws213-p004): a mouse's acceleration, the touch
	 * pad's layer and the report being gathered are the input thread's.
	 */
	struct kwl_input_attach reading;
	int32_t abs_x_minimum;
	int32_t abs_x_maximum;
	int32_t abs_y_minimum;
	int32_t abs_y_maximum;
	/*
	 * The report being applied, as the input thread passed it (a pen
	 * tablet's or touch screen's, which tablet.c and touch.c read), and
	 * its evdev time (its SYN_REPORT), in microseconds (WS081).
	 */
	unsigned frame_count;
	struct input_event frame[KWL_INPUT_FRAME_MAX];
	uint64_t frame_time_us;
	char path[KWL_INPUT_PATH_MAX];
};

/* The viewport and the buffer scale of a sub-surface's commit that is not shown yet, and whether there is one (viewport.c). */
struct kwl_viewport_kept {
	int32_t source[4];
	int32_t destination[2];
	uint32_t buffer_scale;
	unsigned set;
};

/* One acquire fence: a fence fd and the payload generation the image waits for. */
#define KWL_FENCE_MAX 4U
struct kwl_fence {
	int fd;
	uint64_t generation;
};

/*
 * One client-owned protocol object; destroyed buffers remain until all pending,
 * current and scanout holds are gone. Surface state is double-buffered.
 */
struct kwl_object {
	struct kwl_object *next;
	struct kwl_client *client;
	uint32_t id;
	enum kwl_kind kind;
	uint32_t version;
	unsigned dead;
	unsigned holds;
	/*
	 * A wl_output binding's display (ws113-p004b): 0 the output, n the
	 * n-th head (heads.c), KWL_OUTPUT_GONE for a head that closed, whose
	 * binding is told nothing more.
	 */
	uint32_t output_head;
	/*
	 * A zxdg_output_v1's wl_output, whose logical place and size it tells
	 * with the wl_output's events (protocol.c); NULL once the wl_output is
	 * released, after which it is told nothing.
	 */
	struct kwl_object *xdg_output_of;
	unsigned busy;
	struct kwl_object *surface;
	struct kwl_object *role;
	struct kwl_object *top;
	/*
	 * An xdg_surface's xdg_wm_base, the binding get_xdg_surface was asked
	 * of (ws035-p132, BUG-112): only its own live xdg_surfaces keep that
	 * binding from being destroyed.  Compared, never followed: a binding
	 * outlives every live xdg_surface made from it.
	 */
	struct kwl_object *wm_base;
	struct kwl_object *pending;
	struct kwl_object *queued;
	struct kwl_object *current;
	struct kwl_object *callbacks;
	struct kwl_object *committed_callbacks;
	struct kwl_object *callback_next;
	unsigned attached;
	/*
	 * ws189-p002: a surface of no role (a drag's icon) may be attached with
	 * an offset; the offsets attached since the last commit, and their sum
	 * over the commits, which places a drag's icon from the pointer.
	 */
	int32_t pending_dx;
	int32_t pending_dy;
	int32_t offset_x;
	int32_t offset_y;
	/*
	 * 1 once a start_drag named the surface as its icon, whether the drag
	 * began or was refused (T1-436 F6: a drag refused because the button
	 * was already up still has its icon attached with an offset, which is
	 * then ignored rather than ending the client).
	 */
	unsigned drag_icon;
	unsigned ready;
	unsigned configured;
	unsigned acknowledged;
	uint32_t configure_serial;
	uint64_t commit_order;
	/* The surface's commits taken (display.c), by which a window's recording tells that its picture changed (record-window.c). */
	uint64_t adoptions;
	/* A buffer's Vulkan image for window mode. */
	struct kwl_import *import;
	/*
	 * A GPU buffer's size, kept when its image is let go (a GPU loss,
	 * gpu-lost.c) so that a window showing it keeps its size.  It is 0
	 * for a buffer that was never imported.
	 */
	uint32_t gpu_width;
	uint32_t gpu_height;
	/* Scanout-capable GPU buffer metadata and duplicated fd for hardware overlay import. */
	int scanout_fd;
	unsigned has_scanout_desc;
	unsigned char scanout_desc[KL_BACKEND_GPU_SCANOUT_MAX];
	size_t scanout_size;
	uint64_t overlay_handle;
	/* When the buffer was handed to the overlay plane (kwl_cycles), 0 once released to its client. */
	uint64_t overlay_handed_cycles;
	/*
	 * The video overlay (overlay.c): what is remembered of this surface,
	 * its name for the choice of the video (0 until it was looked at), and
	 * its new pictures, counted per second.
	 */
	struct kwl_overlay_memory overlay_memory;
	uint32_t overlay_serial;
	uint32_t overlay_pictures;
	uint32_t overlay_rate_count;
	uint32_t overlay_rate;
	uint64_t overlay_rate_ms;
	/*
	 * A window's: when the person last pressed a button, a key or a finger
	 * in it (kwl_milliseconds' clock; 0: never).  A program whose security
	 * key dialog ended without success is shown another only after that
	 * (key-ask.c).
	 */
	uint64_t key_pressed_ms;
	/* The OS module retains buffer descriptors or protocol params until final object retirement. */
	void *gpu_private;
	/* A gone client's buffer waiting in the server's retiring list (objects.c, BUG-239): the next one. */
	struct kwl_object *retire_next;
	/*
	 * A GPU buffer's reads (compose.c): the drawing (the count of drawings
	 * given, struct kwl_compose's drawings_given, with the one being
	 * written) that last sampled it, which only grows.  Once replaced
	 * (its holds about to go to 0) it is released only after that drawing
	 * has completed: until then it waits in the compositor's returns
	 * (returning 1, return_next the next one), keeping its last hold.
	 */
	uint64_t read_drawing;
	struct kwl_object *return_next;
	unsigned returning;
	/* A surface's window: place, stacking (map order, lowest at the bottom), virtual desktop and fullscreen state. */
	unsigned mapped;
	uint64_t map_order;
	/* When the window was first shown (the map order then), which orders the bar's applications (apps.c, ws142-p004). */
	uint64_t open_order;
	unsigned desktop;
	unsigned minimized;
	int32_t x;
	int32_t y;
	/* The output a window is shown on in the extended mode (plane.h's slot, 0 the anchor; ws113-p007); its place is in the plane. */
	unsigned output;
	/*
	 * A surface's outputs its client was told of by wl_surface.enter and
	 * not yet by leave: a bit for each plane.h slot (surface-outputs.c,
	 * ws177-p001).  Brought in line with its window's output at every
	 * event-loop pass; 0 while it shows nothing.
	 */
	unsigned outputs_entered;
	unsigned fullscreen;
	/*
	 * A window that was docked when it went fullscreen (BUG-208): while it
	 * is fullscreen it is not docked (maximized is 0, so it is placed and
	 * drawn as any fullscreen window), and its restore place is its place
	 * as a floating window.  Leaving fullscreen follows the session's layout
	 * mode (ws142-p008), which docks it again or brings it back there.
	 */
	unsigned fullscreen_docked;
	uint32_t window_width;
	uint32_t window_height;
	int32_t window_x;
	int32_t window_y;
	/*
	 * A window that was placed as a window (so window_x and window_y hold a
	 * place to come back to from fullscreen), and one to be centred at its
	 * next image of a new size (it left a fullscreen it started in, ws035-p138).
	 */
	unsigned placed;
	unsigned place_pending;
	/* The place a floating window had before an output's new size moved it (rotate.h, BUG-306). */
	struct kwl_fit_home fit;
	/*
	 * A window an output's turn to another size waits for (output-rotate.c,
	 * BUG-306): the old frame stays shown until it commits an image after
	 * acknowledging a configure newer than rotate_serial (the last one sent
	 * before the turn), or the wait ends.  When the window must change its
	 * size (rotate_needed), that image must also be of another size than
	 * the rotate_width x rotate_height it had at the turn.
	 */
	unsigned rotate_waits;
	uint32_t rotate_serial;
	unsigned rotate_needed;
	uint32_t rotate_width;
	uint32_t rotate_height;
	/* A surface whose current image has not been shown yet. */
	unsigned fresh;
	/*
	 * A window's parent (xdg_toplevel.set_parent: the parent's surface,
	 * NULL for none or once it has gone), and for a sheet (ws090-p014,
	 * sheet.c) when it began to show under the parent (0: not shown yet).
	 */
	struct kwl_object *parent_window;
	uint64_t sheet_ms;
	/* The glass look: the toplevel's title and application ID, and a maximized window's place and size to go back to. */
	char title[KWL_TITLE_MAX];
	char app_id[64];
	/* A kl_edit_v1's operations (bit 1 << KWL_EDIT_*) and state (KWL_EDIT_HAS_SELECTION ...; edit.c). */
	uint32_t edit_actions;
	uint32_t edit_flags;
	unsigned maximized;
	int32_t restore_x;
	int32_t restore_y;
	uint32_t restore_width;
	uint32_t restore_height;
	/*
	 * A restore place the shell made up (dock_restore_default, shell.c) for
	 * a window docked before it ever floated: when the docked mode ends
	 * without an animation, such a window is placed as a new window is
	 * (kwl_glass_place), so that several are not left on one spot (WS181).
	 */
	unsigned restore_default;
	/*
	 * The half of the output a window was put in (half-shell.c; KWL_HALF_NONE
	 * for a window at a place of its own), and the place and size it had
	 * before, to go back to.
	 */
	unsigned half;
	int32_t half_x;
	int32_t half_y;
	uint32_t half_width;
	uint32_t half_height;
	/*
	 * A window the shell docked or brought back whose client has not drawn
	 * the new size yet (shell.c, BUG-179 and BUG-180): when the size was
	 * sent (ms; 0 once an image drawn after it came), and the serial of
	 * the configure that carried it.  Until then a window brought back is
	 * drawn at the size it was sent, not at its old docked image's.
	 */
	uint64_t resized_ms;
	uint32_t resized_serial;
	/* When the client acknowledged that configure, and when its latest commit came (ms; 0 before), which split the wait in the log (BUG-179). */
	uint64_t resized_acked_ms;
	uint64_t resized_commit_ms;
	/* The size of the image the window had when the size was sent (0 without one): an image of it is an old one. */
	uint32_t resized_from_width;
	uint32_t resized_from_height;
	/* A wl_shm buffer's place in its pool (NULL for a GPU buffer), and a pool object's memory. */
	struct kwl_shm_buffer *shm;
	struct kwl_pool *pool;
	/*
	 * A surface's damage in buffer pixels, pending and committed (x0, y0,
	 * x1, y1), and whether any was given.  The damage a client gave in
	 * surface units (wl_surface.damage) waits apart until the commit, which
	 * turns it to buffer pixels with the buffer scale and the viewport the
	 * commit applies and joins it to the rest.
	 */
	int32_t surface_damage[4];
	unsigned surface_damaged;
	int32_t damage[4];
	unsigned damaged;
	int32_t committed_damage[4];
	unsigned committed_damaged;
	/*
	 * A wl_region's rectangles (x0, y0, x1, y1), those added and not taken
	 * away since, at most KWL_REGION_RECTS (ws270-p007).  A subtracted
	 * rectangle drops every one it meets, so the region kept is never more
	 * than the client's.
	 */
	int32_t region[KWL_REGION_RECTS][4];
	unsigned region_count;
	/*
	 * A surface's opaque region (wl_surface.set_opaque_region, ws270-p007):
	 * its largest rectangle in surface coordinates (x0, y0, x1, y1), whose
	 * pixels the client draws fully opaque, pending until the commit and
	 * then current; opaque_set says a request came since the last commit.
	 * Nothing under it need be drawn (shell.c's holes).
	 */
	int32_t pending_opaque[4];
	unsigned pending_opaque_valid;
	unsigned pending_opaque_set;
	int32_t opaque[4];
	unsigned opaque_valid;
	/* A surface's copy of its wl_shm image that window mode samples, and whether it must be copied again. */
	struct kwl_import *shm_image;
	unsigned shm_upload;
	/*
	 * A new wl_shm image the device or the host has no memory for yet
	 * (shm.c): how many tries have failed (0 while none waits), when the
	 * next one is due (kwl_milliseconds' clock) and the wait before it.
	 */
	unsigned shm_retries;
	unsigned shm_retry_wait_ms;
	uint64_t shm_retry_ms;
	/* A surface used as the pointer's cursor (wl_pointer.set_cursor). */
	unsigned cursor_role;
	/* A window told its frame is done whose next commit the next frame waits for a moment. */
	unsigned awaited;
	/*
	 * For KWL PERF pace (frame-pace.h), microseconds: the last commit's arrival,
	 * the job of the newest frame that took the callbacks and has not told them,
	 * and when they were told while the answer is awaited (0 for none).
	 */
	uint64_t commit_us;
	uint64_t pace_number;
	uint64_t pace_told_us;
	/*
	 * Acquire fences (kl_gpu_buffer_v1 revision two): those for the next
	 * commit, and the committed ones the queued image waits for.
	 */
	struct kwl_fence acquire[KWL_FENCE_MAX];
	unsigned acquire_count;
	struct kwl_fence fences[KWL_FENCE_MAX];
	unsigned fence_count;
	/* When the queued fences were committed, and whether a pass found one still pending. */
	uint64_t fence_ms;
	unsigned fence_waited;
	/* Whether this pass found the queued image's fences done (display.c's check_fences). */
	int fence_done;
	/*
	 * The System Menu (menu.c): an xdg_menu_v1's model; a toplevel's
	 * xdg_toplevel_menu_v1 (whose own top names the toplevel back); and the
	 * xdg_menu_v1 an xdg_toplevel_menu_v1 shows.  Each link is cleared from
	 * both ends when either object goes.
	 */
	struct kwl_menu_model *menu_model;
	struct kwl_object *toplevel_menu;
	struct kwl_object *shown_menu;
	/*
	 * The Titlebar Presentation (titlebar.c, WS070 p008): a
	 * kl_titlebar_v1's model, and a toplevel's kl_titlebar_v1 (whose own
	 * top names the toplevel back).  Each link is cleared from both ends
	 * when either object goes.
	 */
	struct kwl_titlebar_model *titlebar_model;
	struct kwl_object *titlebar;
	/*
	 * xdg_popup (popup.c, ws035-p076): an xdg_positioner's rules; a popup's
	 * parent surface (NULL once the parent has gone), its place relative to
	 * the parent's window geometry and its size, the order it was made in
	 * (popups are drawn in that order), whether it asked for the seat's
	 * grab, and whether it was closed (popup_done: it is not drawn or hit
	 * any more, and waits for its client to destroy it).  A surface's window
	 * geometry (xdg_surface.set_window_geometry: x, y, width, height),
	 * pending and committed, and whether one was set.
	 */
	struct kwl_positioner *positioner;
	struct kwl_object *popup_parent;
	int32_t popup_x;
	int32_t popup_y;
	int32_t popup_width;
	int32_t popup_height;
	uint64_t popup_order;
	unsigned popup_grab;
	unsigned popup_closed;
	int32_t pending_geometry[4];
	unsigned pending_geometry_set;
	int32_t geometry[4];
	unsigned geometry_set;
	/*
	 * A toplevel's requests (toplevel.c, ws035-p076): the smallest and
	 * largest size the client can draw (0 for no limit); the edges a resize
	 * drags and the right and bottom edges on the output that stay while
	 * the left or top edge is dragged (the anchor; no edges when there is
	 * none); the serial of the configure sent when the resize ended, and
	 * when it ended (ms, ws035-p128: an image drawn before the client read
	 * that configure may still come after it acknowledged it), and the last
	 * serial the client acknowledged (xdg_surface.ack_configure).
	 */
	int32_t min_width;
	int32_t min_height;
	int32_t max_width;
	int32_t max_height;
	uint32_t resize_edges;
	int32_t resize_right;
	int32_t resize_bottom;
	uint32_t resize_final_serial;
	uint64_t resize_end_ms;
	uint32_t acked_serial;
	/*
	 * Sub-surfaces (subsurface.c, ws035-p077).  A surface with the role has
	 * its wl_subsurface (whose own surface field names the surface back)
	 * and its parent; a parent has its children, bottom to top, linked by
	 * sub_next, each below or above the parent.  The position applied, the
	 * one set for the parent's next commit and whether one was set, the one
	 * the parent's commit took and whether it waits for that commit's image
	 * to be taken, and the synchronized mode.  A synchronized sub-surface's
	 * commit is cached (the buffer and whether one was attached, the frame
	 * callbacks) until its parent's state is applied; sub_joined says that
	 * the commit queued now came so, and is taken with the parent's image.
	 * Each link is cleared from both ends when either object goes.
	 */
	struct kwl_object *sub_role;
	struct kwl_object *sub_parent;
	struct kwl_object *sub_children;
	struct kwl_object *sub_next;
	unsigned sub_above;
	int32_t sub_x;
	int32_t sub_y;
	int32_t sub_pending_x;
	int32_t sub_pending_y;
	unsigned sub_moved;
	int32_t sub_taken_x;
	int32_t sub_taken_y;
	unsigned sub_taken;
	unsigned sub_joined;
	unsigned sub_sync;
	unsigned sub_cached;
	struct kwl_object *sub_cached_buffer;
	unsigned sub_cached_attached;
	struct kwl_object *sub_cached_callbacks;
	/*
	 * The clipboard (data.c, ws035-p079): a wl_data_source's MIME types
	 * (allocated strings, freed with it); a wl_data_offer's source (NULL
	 * once the source has gone).
	 */
	char **mime_types;
	unsigned mime_count;
	struct kwl_object *data_source;
	/* An offer of the compositor's own selection, an item of the clipboard's history (clipboard.c). */
	unsigned data_offered;
	/*
	 * Drag and drop (data.c, ws035-p084): a source's actions (set_actions),
	 * and for an offer made for a drag: the actions its target takes and
	 * the one it prefers, the action last told, whether it accepted a type,
	 * and whether it was dropped on (its finish is then awaited).
	 */
	uint32_t dnd_actions;
	uint32_t dnd_preferred;
	uint32_t dnd_action;
	unsigned dnd_offer;
	unsigned dnd_accepted;
	unsigned dnd_dropped;
	/* Whether a drag's offer has answered at all (accept, with a type or none): a release waits for it (ws189-p002 F1). */
	unsigned dnd_answered;
	/*
	 * ws035-p080: a toplevel's zxdg_toplevel_decoration_v1 and the
	 * decoration's toplevel (each cleared from both ends when either
	 * goes); a wp_cursor_shape_device_v1's wl_pointer (NULL once it has
	 * gone).  A surface's wp_viewport (whose own surface field names it
	 * back), and the viewport's state, pending and applied by the commit:
	 * the source rectangle in 24.8 fixed point (x, y, width, height; a
	 * width of 0 for none) and the destination size (0 for none), and
	 * whether the pending state changed since the last commit.
	 */
	struct kwl_object *decoration;
	struct kwl_object *decoration_toplevel;

	/*
	 * The toplevel owns its decoration negotiation and outstanding configure
	 * snapshots until teardown. Preferred zero means no explicit xdg choice;
	 * configured is the offered mode and committed is the visible mode.
	 * An acknowledged snapshot waits for the next surface commit. Generation
	 * changes invalidate mode proposals from a destroyed/replaced decoration;
	 * reset withdraws SSD at the next commit even without a new configure.
	 */
	uint32_t decoration_preferred;
	uint32_t decoration_configured;
	uint32_t decoration_committed;
	uint32_t decoration_acked_mode;
	uint64_t decoration_generation;
	unsigned decoration_acked;
	unsigned decoration_reset;
	struct kwl_decoration_configure *decoration_configures;
	/*
	 * ws114-p008: a toplevel whose xdg-decoration object was destroyed keeps
	 * the client's decoration (withdrawn, until a new object is made).  A
	 * surface's org_kde_kwin_server_decoration, and on that object the
	 * surface it decorates and the mode the client asked for (KDE_MODE_*,
	 * decoration.c); each is cleared from both ends when either goes.
	 */
	unsigned decoration_withdrawn;
	struct kwl_object *kde_decoration;
	struct kwl_object *kde_surface;
	uint32_t kde_mode;
	struct kwl_object *shape_pointer;
	struct kwl_object *viewport;
	int32_t pending_source[4];
	int32_t source[4];
	int32_t pending_destination[2];
	int32_t destination[2];
	unsigned viewport_changed;
	/*
	 * A surface's buffer scale (wl_surface.set_buffer_scale): how many
	 * buffer pixels make one unit of the surface each way, pending until
	 * the commit (viewport.c applies it with the viewport, so
	 * viewport_changed says it changed too) and then current.  0, a
	 * surface that never asked, is 1 (kwl_surface_buffer_scale).
	 */
	uint32_t pending_buffer_scale;
	uint32_t buffer_scale;
	/* A sub-surface's: those of a commit it caches, and those of the commit queued, which are the surface's once its image is taken. */
	struct kwl_viewport_kept viewport_cached;
	struct kwl_viewport_kept viewport_queued;
	/*
	 * A surface's wp_fractional_scale_v1 (whose own surface field names it
	 * back; each cleared from both ends when either goes,
	 * surface-outputs.c), and on that object the scale it was last told
	 * (120ths; 0 before the first preferred_scale).
	 */
	struct kwl_object *fractional;
	unsigned fractional_told;
	/*
	 * ws122-p005b (content-type.c): a surface's wp_content_type_v1 (whose
	 * own surface field names it back), and its type (0 none, 1 photo, 2
	 * video, 3 game), pending and applied by the commit.
	 */
	struct kwl_object *content_type_object;
	uint32_t pending_content_type;
	uint32_t content_type;
	unsigned content_type_changed;
	/*
	 * The game mode's lent images (game.c, scanout.c): a surface's
	 * kl_game_surface_v1 (whose own surface field names it back; each
	 * cleared from both ends when either goes); on that object, the chain
	 * the client draws the surface with as it last told (a VkFormat, the
	 * uses, the size and the image count, zero when it cannot draw into lent
	 * images); and on a buffer that holds a lent image, the game chain that
	 * lent it and the image's index (NULL when it holds none, cleared when
	 * either goes).
	 */
	struct kwl_object *game_object;
	uint32_t game_format;
	uint32_t game_usage;
	uint32_t game_width;
	uint32_t game_height;
	uint32_t game_count;
	struct kwl_game_chain *lend_chain;
	uint32_t lend_index;
	/*
	 * ws035-p083 (panels.c): a surface's kl_glass_v1 (whose own surface
	 * field names it back; each cleared from both ends when either goes),
	 * and the record of its glass panels, pending and applied by the
	 * commit, which the surface owns from its first glass to its end.
	 */
	struct kwl_object *glass;
	struct kwl_panels *panels;
	/*
	 * The tablet protocol (tablet.c, WS079 p003): the number of the
	 * zwp_tablet_seat_v2 a tablet or a tool object was announced on (a
	 * seat's own number; unique for the compositor's life), and the slot of
	 * the tablet device and of the tool the object stands for
	 * (KWL_TABLET_SLOT_NONE once the device or the tool has gone).
	 */
	uint64_t tablet_seat_number;
	unsigned tablet_slot;
	unsigned tool_slot;
	/*
	 * A monitor object of the system extension (sysmon.c, WS134 p012): the
	 * period it asked for in milliseconds, the serial of the sample it has
	 * not acked yet (0: none, the next may come), and the serial of the
	 * info it heard last (0: none yet).
	 */
	uint32_t monitor_period;
	uint32_t monitor_waiting;
	uint32_t monitor_info;
	/*
	 * A network object of the system extension (system.c, ws089-p021):
	 * 1 while its client shows the networks around and asked for scans
	 * (set_scanning), counted once in network.c's holders until it asks
	 * no longer, goes, or lets its asking run out: network_scanning_until
	 * is when an asking not asked again ends (kwl_milliseconds' clock,
	 * KWL_SYSTEM_SCAN_MS after the last set_scanning(1)).
	 */
	unsigned network_scanning;
	uint64_t network_scanning_until;
	/*
	 * A Bluetooth object of the system extension (bluetooth-shell.c,
	 * ws143-p006): 1 while it watches (watch(1)) and while it asks for
	 * scans (scan(1)), each counted once; an asking for scans not asked
	 * again ends at bluetooth_scan_until (kwl_milliseconds' clock).
	 */
	unsigned bluetooth_watch;
	/* Media watchers hear each committed CLI generation once. */
	unsigned media_watching;
	uint32_t media_generation;
	unsigned bluetooth_scan;
	uint64_t bluetooth_scan_until;
	/*
	 * An xdg_activation_token_v1 (activation.c, ws089-p016): the ID of the
	 * surface set_surface named (0: none; the application's ID is kept in
	 * app_id), and whether it was committed (it then takes nothing but
	 * destroy).
	 */
	uint32_t activation_surface;
	unsigned activation_committed;
};

/* One stream has independent byte and fd FIFOs, plus its own protocol namespace. */
struct kwl_client {
	struct kwl_client *next;
	struct kwl_server *server;
	int fd;
	uint64_t number;
	unsigned fatal;
	uint64_t fatal_time;
	struct kwl_object *objects;
	unsigned object_count;
	unsigned char input[KWL_WIRE_MAX];
	size_t input_size;
	int rights[KWL_RIGHTS_MAX];
	unsigned right_count;
	struct kwl_packet *output_head;
	struct kwl_packet *output_tail;
	size_t output_bytes;
	/*
	 * A send or a receive refused for want of memory (wire.c): the loop does
	 * not wait on the connection before retry_ms (0 or passed: as usual).
	 * io_errno is the error of the last send or receive that ended the
	 * connection, for its line.
	 */
	uint64_t retry_ms;
	int io_errno;
	/*
	 * The ping (toplevel.c): the serial of the ping waiting for its answer
	 * (0 for none) and when it was sent, and whether the client has left a
	 * ping unanswered too long (its title bars say it is not responding).
	 */
	uint32_t ping_serial;
	uint64_t ping_ms;
	unsigned unresponsive;
	/*
	 * Nonzero from a press of a window's close button until the client
	 * answers a ping: a client that is not responding meanwhile is offered
	 * to be ended (toplevel.c, notify-system.c).
	 */
	unsigned close_asked;
	/*
	 * The next ID from the server's range (0xff000000 and up) for an object
	 * the compositor makes for this client (a wl_data_offer, data.c).
	 */
	uint32_t server_id_next;
	/*
	 * Nonzero for the connection of the system's input method, which
	 * the compositor made itself (input-method.c, ws095-p004): only it sees and
	 * binds the input method's globals.
	 */
	unsigned ime;
	/*
	 * Nonzero once the client bound KDE's server decoration manager
	 * (decoration.c, ws114-p008).  Under KDE's protocol a window is the
	 * compositor's to decorate only through a decoration object, so such a
	 * client's windows without one keep their own decoration: GTK4 binds
	 * the manager and makes an object only for a window it wants
	 * decorated.
	 */
	unsigned kde_bound;
	/*
	 * Whether the peer's user was looked at, and whether it is the
	 * compositor's own (settings.c, WS135: only the compositor's user sees
	 * the system extension).  Looked at once, at the first registry.
	 */
	unsigned peer_checked;
	unsigned peer_same;
	/*
	 * Nonzero once the client bound kl_theme_v1 (theme.c,
	 * ws089-p017): it draws in the desktop's appearance, so its windows'
	 * glass takes the dark appearance's colour too; a client that does
	 * not know the appearance keeps light glass under its light drawing.
	 */
	unsigned theme_bound;
	/*
	 * When the client connected (kwl_milliseconds' clock): a program that
	 * has just started may hand its right to show a window on top to
	 * another program's window (activation.c, ws089-p016).
	 */
	uint64_t connected_ms;
	/*
	 * The admin actions (admin-ask.c): admin_asked is set once the client
	 * asked for one, so that its end tells the session manager to forget
	 * what it was allowed; admin_lent is set for the connection the
	 * compositor made and lent to a program run as root (its windows may
	 * be marked as such).
	 */
	unsigned admin_asked;
	unsigned admin_lent;
	/*
	 * When the person last pressed a button, a key or a finger in one of
	 * the client's windows (kwl_key_ask_pressed; 0: never): an admin dialog the person said no
	 * to is not shown again for a while unless they pressed there since
	 * (admin-ask.c).
	 */
	uint64_t pressed_ms;
	/*
	 * The path of the program that connected, read once at the connection
	 * (NULL: not known).  It is shown and told apart by, and is no proof of
	 * anything: a program may run another after connecting.
	 */
	char *program;
};

/* The drawings one KWL PERF window keeps the times of (five seconds at 60 frames and the quiet pictures, with room). */
#define KWL_PERF_WALKS		1024U

/* The box's writes one KWL PERF window keeps (five seconds of a 1000 Hz mouse, with room), and the passes. */
#define KWL_PERF_BOX		8192U
#define KWL_PERF_PASSES		8192U

/* The slow passes one KWL PERF window logs (KWL SLOW_PASS, ws213-p004). */
#define KWL_PERF_SLOW_PASSES	10U

/*
 * The sums of the event loop's parts as one pass begins (ws213-p004), so
 * the pass's own share of each is the difference at its end; it lives in
 * the window's counters and is taken afresh by every pass.
 */
struct kwl_perf_parts {
	uint64_t input_cycles;
	uint64_t client_cycles;
	uint64_t frame_done_cycles;
	uint64_t schedule_cycles;
	uint64_t flush_cycles;
	uint64_t adopt_cycles;
	uint64_t shm_cycles;
	uint64_t cursor_cycles;
	uint64_t layers_cycles;
	uint64_t draw_cycles;
};

/* The seconds of a report window of the performance lines. */
#define KWL_PERF_SECONDS	5U

/* Cycle counts of the event loop, reported every few seconds (KWL PERF). */
struct kwl_perf {
	uint64_t window_start_ms;
	uint64_t window_start_cycles;
	uint64_t poll_cycles;
	uint64_t work_cycles;
	uint32_t passes;
	uint32_t timeouts;
	/* Window mode: frames completed, and their time from the start of drawing to the fence. */
	uint32_t compose_frames;
	/* The glass's backdrops drawn, and those kept as they were (backdrop.c). */
	uint32_t backdrop_drawn;
	uint32_t backdrop_kept;
	/* The windows' answers to the frame callbacks (KWL PERF pace, frame-pace.h). */
	struct kwl_frame_pace_counts pace;
	uint64_t compose_cycles;
	uint64_t compose_draw_cycles;
	uint64_t compose_acquire_cycles;
	uint64_t compose_present_cycles;
	/*
	 * The render thread's steps of a frame (ws211-p010): frames, those that
	 * copied host images, and the sums and longest of the Begins, the
	 * encoding of the list, the drawing's End (the kernel's decode), the
	 * submit and the presents.
	 */
	uint32_t rec_frames;
	uint32_t rec_copied;
	uint64_t rec_begin_cycles;
	uint64_t rec_encode_cycles;
	uint64_t rec_end_cycles;
	uint64_t rec_submit_cycles;
	uint64_t rec_present_cycles;
	uint64_t rec_end_max_cycles;
	uint64_t rec_submit_max_cycles;
	uint64_t rec_present_max_cycles;
	/* wl_shm: images copied, and the CPU time of the copies. */
	uint32_t shm_copies;
	uint64_t shm_copy_cycles;
	/*
	 * The overlay plane (overlay.c, KWL PERF overlay): the passes' time and
	 * longest, the pictures offered, the commits of the video alone with
	 * their time and longest, those the output could not take at once and
	 * the time they took, the passes that held the video back for a frame
	 * not presented yet, the pictures replaced before the plane took them,
	 * and the longest import.
	 */
	uint64_t overlay_pass_cycles;
	uint64_t overlay_pass_max_cycles;
	uint32_t overlay_offers;
	uint32_t overlay_commits;
	uint64_t overlay_commit_cycles;
	uint64_t overlay_commit_max_cycles;
	uint32_t overlay_not_ready;
	uint64_t overlay_not_ready_cycles;
	uint32_t overlay_held;
	uint32_t overlay_replaced;
	uint64_t overlay_import_max_cycles;
	/*
	 * Of each second of the window: the longest from a buffer handed to the
	 * overlay plane to its release to the client, and the most buffers
	 * waiting for the plane to stop reading them (sampled at each pass).
	 */
	uint64_t overlay_return_max_cycles[KWL_PERF_SECONDS];
	uint32_t overlay_waiting_max[KWL_PERF_SECONDS];
	/*
	 * The event loop's parts (ws213-p001 M0): the ticks before the poll,
	 * then, of the work after it, the input devices, the clients' requests,
	 * the finished frame, the scheduler and the last flush.  The scheduler's
	 * own parts follow: its ticks, the commits taken, the wl_shm copies, the
	 * cursor plane, the layers' quiet pictures and the frame drawn.
	 */
	uint64_t tick_cycles;
	uint64_t input_cycles;
	uint64_t client_cycles;
	uint64_t frame_done_cycles;
	uint64_t schedule_cycles;
	uint64_t flush_cycles;
	uint64_t schedule_tick_cycles;
	uint64_t adopt_cycles;
	uint64_t shm_cycles;
	uint64_t cursor_cycles;
	uint64_t layers_cycles;
	uint64_t draw_cycles;
	/* The cursor plane's presents, and the passes that held a move for the next refresh (cursor-plane.c, ws213-p001 C0). */
	uint32_t cursor_presents;
	uint32_t cursor_deferred;
	/*
	 * A present's parts (ws213-p001 review-1 M0): the copy's fence asked,
	 * the image acquired, the copy recorded and submitted, and the present
	 * itself with its longest; each counts the presents that reached it.
	 */
	uint64_t cursor_fence_cycles;
	uint64_t cursor_acquire_cycles;
	uint64_t cursor_copy_cycles;
	uint64_t cursor_queue_present_cycles;
	uint64_t cursor_queue_present_max_cycles;
	/*
	 * The drawings of the window (ws213-p003, KWL PERF walk): for each, the
	 * walk that wrote its display list and the replay that recorded the
	 * list, in cycles, how many things it drew, and whether it presented
	 * nothing (a layer's quiet picture).  A drawing past KWL_PERF_WALKS
	 * is only counted in walk_dropped.
	 */
	uint32_t walk_count;
	uint32_t walk_dropped;
	uint64_t walk_cycles[KWL_PERF_WALKS];
	uint64_t replay_cycles[KWL_PERF_WALKS];
	uint32_t walk_things[KWL_PERF_WALKS];
	uint8_t walk_quiet[KWL_PERF_WALKS];
	/*
	 * The cursor's box (ws213-p004, KWL PERF cursor): for each write of a
	 * motion the main thread applied in the window, its lag from the
	 * report's evdev time to the write, the lag beyond the reports' own
	 * spacing (excess), and the time since the write before it while the
	 * pointer moved (gap), in microseconds; how many lags went over a
	 * refresh, and how many KWL CURSOR_LAG lines were printed.  A write
	 * past KWL_PERF_BOX is only counted in box_dropped.
	 */
	uint32_t box_count;
	uint32_t box_dropped;
	uint32_t box_over;
	uint32_t box_gap_count;
	uint32_t box_lag_lines;
	uint32_t box_lag_us[KWL_PERF_BOX];
	uint32_t box_excess_us[KWL_PERF_BOX];
	uint32_t box_gap_us[KWL_PERF_BOX];
	/*
	 * Each pass's work in cycles, for KWL PERF main's pass_max_us and
	 * pass_p99_us (ws213-p004); a pass past KWL_PERF_PASSES only raises the
	 * longest.
	 */
	uint32_t pass_count;
	uint64_t pass_cycles[KWL_PERF_PASSES];
	uint64_t pass_max_cycles;
	/*
	 * The longest of the main thread's Vulkan work outside a walk (a GPU
	 * buffer's import or release, the wl_shm copies and their images, a
	 * wait for the frame in flight), in cycles (KWL PERF pass
	 * vk_outside_max_us, ws213-p004 6.4).
	 */
	uint64_t vk_outside_max_cycles;
	/*
	 * The pass in progress, for the KWL SLOW_PASS line of a pass over two
	 * refreshes (ws213-p004): the parts' sums and the clock when it began,
	 * and its own Vulkan work outside a walk and its walks; then how many
	 * such lines the window has printed.
	 */
	struct kwl_perf_parts pass_start;
	uint64_t pass_start_us;
	uint64_t pass_vk_outside_cycles;
	uint64_t pass_walk_cycles;
	uint32_t slow_pass_lines;
	/*
	 * A secret was typed in a pass of this window (input-secret.c): the
	 * window is not reported, and nothing of it is carried on.
	 */
	unsigned secret;
};

uint64_t kwl_cycles(void);
void kwl_perf_vk_outside(struct kwl_server *server, uint64_t cycles);

/*
 * The compositor: one per process, alive from start to exit.
 *
 * It alone owns its Vulkan device and output and the connections of its
 * clients.
 */
/*
 * The virtual desktops that keep a bar order of their own (shell.c has as
 * many): three, the middle one where a session starts, the others to its
 * left and right (the 2026-10-07 UAT, ws181-p006: "go left or right of the
 * middle", not "the n-th").
 */
#define KWL_APPS_DESKTOPS	3U
#define KWL_DESKTOP_START	1U

/* Whether the previews of an application's icon show: not, waiting on the pointer's rest, or shown (by the rest or a click). */
#define KWL_APPS_IDLE		0U
#define KWL_APPS_ARMED		1U
#define KWL_APPS_SHOWN		2U
#define KWL_APPS_VIA_HOVER	0U
#define KWL_APPS_VIA_CLICK	1U
#define KWL_APPS_VIA_SWITCH	2U
#define KWL_APPS_VIA_SPRING	3U
#define KWL_APPS_VIA_HOLD	4U

/*
 * The bars' applications (apps-bar.c): each desktop's bar order (one for
 * every output's bar); the output whose bar the previews' state is about
 * (the system bar's or a head's, ws113-p015), that state, the application
 * it is about, when the wait began (or when the pointer left), and whether
 * it has left the icons and the panel; a press on an icon (its
 * application, where it began, whether it became the icon's drag); and
 * each output's bar as last logged.
 */
struct kwl_apps_bar {
	struct kwl_apps_order orders[KWL_APPS_DESKTOPS];
	unsigned output;
	unsigned state;
	unsigned via;
	char key[KWL_APPS_KEY];
	uint64_t since_ms;
	unsigned left;
	unsigned pressed;
	char press_key[KWL_APPS_KEY];
	int32_t press_x;
	unsigned dragging;
	/*
	 * The press on the icon is a finger's long press (ws177-p033, the top
	 * band's hold): it showed the previews, and its release clicks nothing.
	 */
	unsigned press_held;
	char logged[KWL_PLANE_SLOTS][512];
	/*
	 * Spring-loading during a drag and drop (ws189-p002): the application
	 * whose icon the drag rests on (empty for none) and since when, whether
	 * its rest has brought its window or its previews already (not again
	 * until the drag leaves the icon), and the preview the drag rests on
	 * (-1 for none) and since when.
	 */
	char spring_key[KWL_APPS_KEY];
	uint64_t spring_since_ms;
	unsigned spring_done;
	int spring_tile;
	uint64_t spring_tile_since_ms;
};

/* The most hover probes one whole scene records (damage.c). */
#define KWL_HOVER_PROBES 256

/*
 * The most rectangles a frame's damage is kept as (damage.c, ws211-p009):
 * changes far apart are drawn apart instead of with everything between.
 */
#define KWL_DAMAGE_RECTS 4U

/*
 * The most pieces a quad is cut into around the opaque shapes drawn over it
 * (kwl_damage_rects_cut, ws211-p011).
 */
#define KWL_CUT_PIECES 8U

/*
 * Where the compositor's use of the GPU stands.
 *
 * It is RUNNING while the device works.  A loss of the device
 * (VK_ERROR_DEVICE_LOST) moves it to LOST_PENDING, where the next pass of
 * the event loop lets go of every GPU object and open; RELEASED holds
 * no GPU open, so that the kernel can reset the device, and PROBING
 * means a thread asks whether the device is back.  Only the main thread
 * writes it.
 */
enum kwl_gpu_state {
	KWL_GPU_RUNNING,
	KWL_GPU_LOST_PENDING,
	KWL_GPU_RELEASED,
	KWL_GPU_PROBING
};

/* What the overlay's log says of a video: its name, its surface's id, and where it would be shown. */
struct kwl_overlay_subject {
	uint32_t serial;
	uint32_t id;
	uint32_t below;
	struct kwl_overlay_box src;
	struct kwl_overlay_box dst;
};

/*
 * The most opaque insides a frame's background (the wallpaper and the
 * desktop's surface) is drawn around, and the most pieces it is drawn as
 * then (kwl_damage_rects_subtract, ws270-p007).
 */
#define KWL_COVER_HOLES 32U
#define KWL_COVER_PIECES 64U

struct kwl_server {
	struct kwl_perf perf;
	int listener;
	char socket_path[108];
	/* An explicit socket overrides the OS module's runtime-directory default. */
	unsigned socket_given;
	dev_t socket_device;
	ino_t socket_inode;
	unsigned socket_owned;
	struct kwl_client *clients;
	struct kwl_object *front_surface;
	uint64_t frame;
	uint64_t commit_order;
	uint64_t client_serial;
	uint32_t serial;
	/*
	 * The output's logical size: the desktop's, which the windows, the
	 * plane and wl_output take.  It is the display's mode turned by the
	 * output's rotation (WS217), and only kwl_output_size_set
	 * (output-switch.c) writes it.  size_width and size_height are the size
	 * asked for (--width and --height; 320x240 without them), the mode of
	 * an output whose display's own resolution is not taken (size_given).
	 * rotate_option is the angle --rotate asks for (a test's, which wins
	 * over displays.conf), when rotate_given.  rotate_policy is which
	 * angles a display may take: those its hardware allows
	 * (KWL_ROTATE_POLICY_DEFAULT), or every one the build can turn (a
	 * test's --rotate-policy=any, or the test image's capture request).
	 */
	uint32_t width;
	uint32_t height;
	uint32_t size_width;
	uint32_t size_height;
	unsigned rotate_given;
	unsigned rotate_option;
	unsigned rotate_policy;
	/*
	 * The output's scale (scale.h): pixel_width and pixel_height are its
	 * size in pixels, the mode turned by the rotation, and scale120 the
	 * scale the plane is shown at (120ths), from which width and height
	 * are made.  kwl_output_size_set writes the three with width and
	 * height.  scale_wanted is the scale the user's choice or the default
	 * asks for the output (output-scale.c), which kwl_output_size_set is
	 * given; it is 120 until the display is known.  scale_given says a
	 * test's --scale chose it, which wins over displays.conf and the
	 * default.
	 */
	uint32_t pixel_width;
	uint32_t pixel_height;
	unsigned scale120;
	unsigned scale_wanted;
	unsigned scale_given;
	/* The display mode's refresh in millihertz (from Vulkan, compose.c), told to clients by wl_output. */
	uint32_t refresh;
	/*
	 * The Vulkan device as libkeiland-backend's GPU buffers import into it,
	 * and what it can take (compose.c fills it once the device is made).
	 */
	struct kl_backend_gpu_device gpu_device;
	/*
	 * The role (role.h: KWL_ROLE_NORMAL, _TESTING or _GREETER, WS110), and
	 * the deadline it gives: none for a desktop and the login screen,
	 * --timeout or 150 s for a test run, which --max-frames can end sooner.
	 */
	unsigned role;
	uint64_t timeout_ms;
	uint64_t max_frames;
	/* Nonzero with --log-frames: every presentation and buffer release is printed (for the tests that read them). */
	unsigned log_frames;
	/* Nonzero with --open-home until the first tick after a frame was shown opens App Home (a way to see Home without an input device). */
	unsigned open_home;
	/*
	 * The frame's draws (KWL DRAWS with --log-frames, ws211-p002), counted
	 * while it is recorded, and the section the drawing is in now
	 * (KWL_SECTION_*, set around App Home, the desktop layer and the bar by
	 * kwl_glass_draw).  The event loop's thread only.
	 */
	struct kwl_draw_counts draw_counts;
	unsigned draw_section;
	/*
	 * The layers' pictures (layer-cache.c, ws211-p002): the window the
	 * desktop's picture leaves out (the one an animation moves, drawn over
	 * the picture); and whether App Home's animation starts at its first
	 * frame's recording (home_start_ms is set then, review-2 N4).
	 */
	struct kwl_object *layer_skip;
	unsigned home_start_pending;
	/*
	 * The last evdev input (any device, a touch pad's gestures too) and the
	 * last window commit (a cursor's not counted), which a picture drawn in
	 * the quiet waits on; whether something App Home's picture shows may
	 * have changed (the picture's key is made again only then); and App
	 * Home's progress fixed for the frame being recorded (review-3 B1).
	 */
	uint64_t input_ms;
	uint64_t commit_ms;
	unsigned home_picture_stale;
	/* Nonzero while App Home's floor lines are drawn: their small solid quads are joined into one draw (batch.c, ws211-p003). */
	unsigned batch_floors;
	/*
	 * The insides of the windows' opaque glass and bodies in the frame
	 * being drawn (ws270-p007, shell.c's cover_holes), each with the place
	 * in the painter's order of the window that covers it: a shape drawn
	 * at a lower place (cover_level, -1 for the wallpaper and the desktop's
	 * surface) is not drawn under them (glass.c).  cover_count is 0 outside
	 * the windows of a still desktop; cover_cutting is set while a shape's
	 * pieces around them are drawn.
	 */
	float cover_holes[KWL_COVER_HOLES][4];
	int cover_levels[KWL_COVER_HOLES];
	unsigned cover_count;
	int cover_level;
	unsigned cover_cutting;
	/* Nonzero with --no-layer-cache: no layer's picture, every frame drawn whole (the reference, review-4 M4). */
	unsigned layer_cache_off;

	/* Nonzero with --no-overlay: the output's overlay plane is left unused, every video composed. */
	unsigned overlay_off;
	unsigned home_progress_frozen;
	float home_progress_value;
	/* The event loop records the latest traced motion; recording a frame consumes this timestamp. */
	uint64_t pointer_accepted_us;
	/*
	 * The kernel's time of the latest mouse report that moved the pointer
	 * (its evdev stamp, microseconds), logged with the cursor plane's
	 * present when frames are logged (ws213-p001 review-1 C1).
	 */
	uint64_t pointer_event_us;
	/*
	 * Hover probes (damage.c): the rectangles the last whole scene's drawing
	 * tested the pointer against, and where the pointer was then.  A later
	 * move that leaves every probe's answer unchanged changes only the
	 * cursor.  complete is set only after a whole scene recorded every
	 * probe; a partial redraw or an overflow clears it.
	 */
	struct kwl_hover_probe {
		int32_t x;
		int32_t y;
		int32_t width;
		int32_t height;
	} hover_probes[KWL_HOVER_PROBES];
	unsigned hover_count;
	unsigned hover_recording;
	unsigned hover_complete;
	unsigned hover_overflow;
	int32_t hover_x;
	int32_t hover_y;
	/*
	 * The graphical login (ws035-p095): with --greeter the compositor draws the
	 * login screen (greeter.c), opens no socket and asks sessiond on
	 * auth_fd; session: it is a login session (the default role, or
	 * --session, which says the same), which has no deadline and ends with
	 * App Home's Log Out.  size_given: --width or --height
	 * was given, so the display's preferred size is not used.  control_fd:
	 * the session's descriptor to sessiond (--control-fd, -1 for none);
	 * seat_fd: the socket sessiond opens the input devices on for the
	 * greeter or the session (--seat-fd, -1 for none);
	 * auth_fd, control_fd and seat_fd are handed to libkeiland-backend,
	 * which speaks on them;
	 * handed_over: the display's hand-over (handoff.c, ws035-p101) is done;
	 * logout_ms: when Log Out asked sessiond for a greeter (0: it did not).
	 */
	unsigned greeter;
	unsigned session;
	int auth_fd;
	int control_fd;
	int seat_fd;
	int rdp_fd;
	unsigned headless;
	struct kwl_rdp *rdp;
	/*
	 * The bridge's options: render_select and scanout_select are the texts
	 * (--render-device, --scanout-device) a physical device's name must
	 * contain, empty for none; bridge_wanted is set when a scanout device
	 * was named (the compositor then draws headless and shows the picture on
	 * that device's display); scanout_exact is --scanout-mode=exact.
	 */
	char render_select[64];
	char scanout_select[64];

	/*
	 * The text the programs the compositor starts are told
	 * (ZEDBSD_VULKAN_DEVICE) so that the Vulkan clients among them draw on
	 * the device the compositor draws on: in the bridge's form, and on a
	 * machine with two or more physical devices, the render text, or else
	 * the chosen device's name.  Empty for none (one device).  It is not
	 * put in the compositor's own environment, which its own Vulkan
	 * instance is made under (the instance is made again after a GPU is
	 * lost).
	 */
	char client_device[64];
	unsigned bridge_wanted;
	unsigned scanout_exact;
	unsigned handed_over;
	uint64_t logout_ms;
	/*
	 * The lock screen (ws035-p102): whether it shows, how long without
	 * input locks the session (--lock-idle, or else the power.lock
	 * setting; 0: never), whether --lock-idle gave it, and when the last
	 * input came.  start_locked: --locked, the session starts with the
	 * lock screen (sessiond starts a session that crashed while locked so).
	 */
	unsigned locked;
	unsigned start_locked;
	uint64_t lock_idle_ms;
	unsigned lock_idle_given;
	uint64_t lock_input_ms;
	unsigned size_given;
	unsigned failed;
	/*
	 * The GPU's loss and return (gpu-lost.c): the state, when the loss was
	 * found (ms), the site and result that found it, and how many times
	 * the device has been lost in this run.
	 */
	unsigned gpu_state;
	uint64_t gpu_lost_ms;
	const char *gpu_lost_site;
	int gpu_lost_result;
	unsigned gpu_lost_count;
	/* The last time the frame callbacks were answered while the GPU was lost (ms), and the timer that brings the pass that answers the next. */
	uint64_t gpu_pace_ms;
	struct kwl_timer gpu_pace_timer;
	/* The return of the GPU (gpu-lost.c): when it was let go of (ms), when the next question is due (ms), and the wait between questions (ms). */
	uint64_t gpu_released_ms;
	uint64_t gpu_probe_ms;
	unsigned gpu_backoff_ms;
	struct kwl_timer gpu_probe_timer;
	struct kwl_input_device inputs[KWL_INPUT_MAX];
	uint64_t input_scan_time;
	/*
	 * The device I/O thread (io.c): io_device runs the jobs that may wait
	 * for a device or the kernel (the input devices' opening and closing,
	 * the power's state, the network's details, the computer's readings,
	 * the monitor's samples), io_started says it runs, and io_input says
	 * it opens and closes the input devices too (a backend whose seat
	 * opens them does not).  input_finding is set from a finding's
	 * submission to its taking, so that the scans do not pile up behind a
	 * slow open.
	 */
	struct kwl_lane io_device;
	unsigned io_started;
	unsigned io_input;
	unsigned input_finding;
	/*
	 * The devices' thread (io.c): it waits for the system's events of the
	 * devices that come and go and opens the input devices that come
	 * (devices_thread, devices_started while it runs).  Under
	 * devices_lock: the batches it made and the event loop has not taken
	 * (devices_head to devices_tail), devices_lost when a batch could not
	 * be kept (a finding is owed), devices_ended and devices_error when the
	 * thread ended on a failure, devices_woken while a wake it wrote is not
	 * taken yet, and devices_wakes, how often its wait returned (the
	 * log the tests read).
	 */
	struct kwl_thread devices_thread;
	pthread_mutex_t devices_lock;
	struct kwl_device_batch *devices_head;
	struct kwl_device_batch *devices_tail;
	unsigned devices_lost;
	unsigned devices_ended;
	int devices_error;
	unsigned devices_woken;
	unsigned devices_wakes;
	unsigned devices_started;
	/*
	 * The file I/O thread (io.c): io_file runs the jobs that read or
	 * write the session's files (a write's fsync waits seconds on UFS),
	 * io_file_started says it runs.
	 */
	struct kwl_lane io_file;
	unsigned io_file_started;
	uint64_t input_events;
	uint64_t seat_events;
	/*
	 * What the person has to point, type and touch with, in wl_seat's
	 * capability bits (input.c).  The keyboard's bit here says that one
	 * types letters, which the screens' keypads ask; seat_capabilities is
	 * what the clients are told, whose keyboard's bit any device that sends
	 * keys sets, volume buttons alone too, and a touch screen, for the keys
	 * of the on-screen keyboard.
	 */
	unsigned capabilities;
	unsigned seat_capabilities;
	struct kwl_object *focus;
	int32_t pointer_x;
	int32_t pointer_y;
	/*
	 * What the log leaves out (input-secret.c): the keys pressed while a
	 * secret was typed, and whether the pointer's place was set while one
	 * was (it stays unsaid until the pointer moves after it).
	 */
	struct kwl_secret_keys secret_keys;
	unsigned pointer_secret;
	/* The frames given and the drawings handed to the render thread while a secret was typed, left out of the numbers the log says. */
	uint64_t secret_frames;
	uint64_t secret_drawings;
	/*
	 * The pointer's place between units, in 256ths (0 to 255, added to
	 * pointer_x and pointer_y): a mouse's motion and an absolute pointer
	 * keep it on an output shown at another scale than 100 %, where a unit
	 * is more than a pixel; it is 0 at 100 %, and after a warp.
	 */
	int32_t pointer_fraction_x;
	int32_t pointer_fraction_y;
	/*
	 * The output the pointer is on (plane.h's slot, 0 the anchor; the
	 * pointer's place is in the plane, ws113-p007), and the output a pass
	 * draws now: its slot and its rectangle of the plane, which the quads
	 * are placed in (no width: the anchor's).
	 */
	unsigned pointer_output;
	/*
	 * The input thread and the cursor's box (ws213-p004): the pointer's
	 * place the input thread writes (pointer_x and pointer_y are the main
	 * thread's view, which follows it through the input thread's events),
	 * the warp count the main thread's view was last set under, the
	 * settings and outputs last given to the input thread, and the pipe the
	 * threads wake the main thread with (wake[0] polled, wake[1] written).
	 * box_last_* are the last applied write's times, for the box's gap and
	 * excess (KWL PERF cursor).
	 */
	struct kwl_cursor_box cursor_box;
	struct kwl_input_thread input_thread;
	unsigned threads_prepared;
	unsigned input_thread_ready;
	uint64_t pointer_warp;
	struct kwl_input_settings input_settings_given;
	int wake[2];
	/*
	 * Whether the register was told again after the desktop's first tick,
	 * which opens the bar's daemons' connections, each with its thread
	 * (KWL THREADS is told at READY and once more then).
	 */
	unsigned threads_told;
	uint64_t box_last_event_us;
	uint64_t box_last_write_us;
	unsigned view_output;
	int32_t view_x;
	int32_t view_y;
	uint32_t view_width;
	uint32_t view_height;

	/*
	 * The picture a recorded window is drawn into (record-window.c): its
	 * pixels and its scale in 120ths, read for the view in place of the
	 * display's; zero otherwise.
	 */
	uint32_t view_pixels_width;
	uint32_t view_pixels_height;
	unsigned view_pixels_scale120;
	unsigned modifier_keys;
	uint32_t modifiers;
	/* The Windows key pressed alone (super-tap.c, ws142-p002): armed from its press until something else happens. */
	struct kwl_super_tap super_tap;
	/* The locked modifiers (Caps Lock 0x2, Num Lock 0x10), each toggled by a press of its key (ws035-p078). */
	uint32_t locked_modifiers;
	/* Window mode: the Vulkan output, whether a frame is due, and the fence fd of the frame in flight. */
	struct kwl_compose *compose;
	/* The operating system's side (libkeiland-backend, WS131): opened before the OS resources, closed after them; NULL before. */
	struct kl_backend *backend;
	/* The power as last read (ws132-p003): at start-up and at each power_changed; the bar shows the battery when percent >= 0. */
	struct kl_backend_power_state power;
	/*
	 * Whether the bar's power is being read on the device I/O thread
	 * (backend-host.c), and whether it changed again during the read (read
	 * once more when it is done).
	 */
	unsigned power_reading;
	unsigned power_again;
	/*
	 * The lid (backend-host.c, ws132-p008): its state and whether the lock
	 * standing is its own (lid.c); whether the screen is out (drawn black);
	 * the brightness to give back at the opening, and whether it was put
	 * out.  The built-in panel's backlight is the display thread's
	 * (display-thread.c): its state (KWL_BACKLIGHT_*), the error of its
	 * open, and the brightness as the thread last read it (or as last asked
	 * of it).
	 */
	struct kwl_lid lid;
	unsigned screen_off;
	unsigned backlight_state;
	int backlight_error;
	unsigned backlight_percent;
	unsigned backlight_saved;
	unsigned backlight_out;
	/*
	 * The sleep (sleep.c, ws052-p012): its rules' state (sleep-rules.h);
	 * sleep_hold: a sleep's request waits for its answer, and no frame is
	 * drawn (the GPU driver parks the display); the times without input
	 * before a sleep on the adapter and on battery (minutes, 0 never: the
	 * settings power.sleep.ac and power.sleep.battery); screen_idle_off:
	 * the screen is out because of the time without input (half the sleep's
	 * time), and the next input lights it; sleep_lid_synced: the lid's
	 * level was taken from the backend once.
	 */
	struct kwl_sleep sleep;
	unsigned sleep_hold;
	/*
	 * An output turned to another size shows its old frame until the
	 * windows it waits for (rotate_waits) have drawn the new size, at most
	 * KWL_ROTATE_HOLD_MS (output-rotate.c, BUG-306): when the wait began
	 * (kwl_milliseconds; 0 without one) and how many windows it waited for.
	 */
	uint64_t rotate_hold_ms;
	unsigned rotate_hold_windows;
	int32_t sleep_ac_minutes;
	int32_t sleep_battery_minutes;
	unsigned screen_idle_off;
	unsigned sleep_lid_synced;
	/* The lid's closing moved the desktop to an external display; its opening brings it back (N8, output-switch.c). */
	unsigned output_lid_moved;
	/* OS device authority can pause composition; zedBSD always leaves this zero. */
	unsigned os_paused;
	/*
	 * The seat's pause in progress (libkeiland-backend's session_paused):
	 * seat_pause is set until kl_backend_seat_paused_done is called, once
	 * the input thread has acknowledged seat_pause_sequence (the last
	 * detach the pause asked) and the output is closed (seat_pause_output:
	 * KWL_SEAT_OUTPUT_ASK until its close is begun, _CLOSING while it runs,
	 * _CLOSED after).  seat_answers are the answers owed the seat's input
	 * callbacks (seat-answer.h).
	 */
	unsigned seat_pause;
	uint64_t seat_pause_sequence;
	unsigned seat_pause_output;
	struct kwl_seat_answers seat_answers;
	unsigned windowed;
	unsigned dirty;
	/*
	 * The damage (damage.c, ws035-p055): whether only a part of the output
	 * changed since the last frame, and that part as rectangles (left,
	 * top, right, bottom) that do not overlap (ws211-p009), damage_count of
	 * them.  The list is empty whenever damaged is 0, whatever the count
	 * says: the next rectangle starts it again.  dirty, set by any other
	 * change, draws the whole output.
	 */
	unsigned damaged;
	unsigned damage_count;
	int32_t damage[KWL_DAMAGE_RECTS][4];
	uint64_t map_order;
	uint32_t windows;
	/* How long window mode's last entry took, and when it began (display.c). */
	uint64_t mode_switch_ms;
	uint64_t mode_start_ms;
	/*
	 * An opening or closing of App Home or Wiseview waiting for its first
	 * frame (ws099-p002, C5): what it is (NULL for none) and when it was
	 * asked for.  The next frame is drawn without the frame pacing's wait,
	 * and its submission is logged once (KWL FIRST_FRAME).
	 */
	const char *transition;
	uint64_t transition_ms;
	/*
	 * Frame pacing: after a frame, the windows it told are waited for, until
	 * all have committed or frame_wait_ms has passed, so that a quick client
	 * does not start the next frame without a slower one.  frame_done_ms is
	 * when the last frame's output present was shown (its windows were told
	 * then).  frame_wait_ms is what a frame's drawing leaves of the refresh
	 * interval, or half its time (4 to 50 ms) when it leaves nothing.
	 */
	unsigned awaiting;
	uint64_t frame_done_ms;
	uint64_t frame_wait_ms;
	/*
	 * A frame the scheduler's ticks asked for (an animation's next step)
	 * while the output's last frame was not shown yet: it is drawn when
	 * that frame is (display.c, compose.c), so the animations step with
	 * the display's presents.
	 */
	unsigned step_after_shown;
	/*
	 * Nonzero while a move of the pointer waits for the frame that shows the
	 * cursor at its new place: that frame does not wait for the windows
	 * (WS099's C6, the pointer's move to its display; ws075-p026).
	 */
	unsigned pointer_moved;
	/* The on-screen keyboard's glass shows the scene under it blurred (--keyboard-blur, ws075-p029). */
	unsigned keyboard_blur;
	/* The glass look: on, its font, the window being moved and where it was taken, the clock's minute. */
	unsigned glass;
	/*
	 * The glass look is the solid look (no blur, no wallpaper, no see-through
	 * panels): --simple or --solid, and then desktop.look unless the command
	 * line's look is fixed, decide, at the start only.
	 */
	unsigned glass_solid;
	/*
	 * Nonzero when the command line's look holds against desktop.look
	 * (role.c, kwl_look_resolve): the setting is read but does not change it.
	 */
	unsigned look_fixed;
	const char *font_path;
	const char *fallback_font_path;
	const char *wallpaper_path;
	float window_opacity;
	/*
	 * The glass panels of the windows solid (BUG-171, decision B): only
	 * while window.opacity is chosen at 100, not at the default; the title
	 * bars stay glass.
	 */
	unsigned panels_opaque;
	/*
	 * The settings the session holds (settings.c and settings-store.c,
	 * WS135): NULL for the login screen.  Made before the look, freed at
	 * the compositor's end after the session's settings are written.
	 */
	struct kwl_settings_store *settings;
	/*
	 * The settings' effects (settings.c, WS135): window_opacity_started and
	 * wallpaper_started are what the command line gave, which a setting
	 * reset returns to; wallpaper_path above is the picture shown, and
	 * wallpaper_chosen the settings' (empty for the command line's).  The
	 * pointer is set for each kind of device (ws089-p024): a mouse's speed
	 * (a percentage of its counts), its acceleration's level
	 * (pointer-accel.h) and whether its wheel turns round (natural), and the
	 * same for the touch pads, whose layer (touchpad.c) takes the level and
	 * the scrolling's direction and whose motion is scaled by the speed with
	 * the hundredths of a pixel carried over (pointer_remainder).  The
	 * keyboards' repeat is what wl_keyboard.repeat_info tells a keyboard
	 * bound from then on.
	 */
	float window_opacity_started;
	const char *wallpaper_started;
	char wallpaper_chosen[256];
	int32_t mouse_speed;
	int32_t mouse_acceleration;
	int32_t mouse_natural;
	int32_t touchpad_speed;
	int32_t touchpad_acceleration;
	int32_t touchpad_natural;
	int32_t touchpad_scroll_speed;
	int64_t pointer_remainder_x;
	int64_t pointer_remainder_y;
	int32_t repeat_rate;
	int32_t repeat_delay_ms;
	/*
	 * The desktop's appearance (appearance.dark, ws089-p017): 0 light, 1
	 * dark.  The glass's drawing maps its colours by it (glass.c) and
	 * kl_theme_v1 tells the clients (theme.c).
	 */
	int32_t dark;
	/*
	 * The accent the user chose (appearance.accent, ws179-p001): 0 blue to
	 * 7 graphite (artwork/accent.h).  The compositor's own controls draw
	 * with it (kwl_accent) and kl_theme_v1 tells the clients (version 2).
	 * The event loop's thread alone changes it.
	 */
	int32_t accent;
	/*
	 * Nonzero while the system bar is drawn (shell.c, ws099-p034): the bar
	 * is dark glass with light ink in both appearances, so the glass's
	 * drawing keeps the colours it is given instead of mapping them for the
	 * dark appearance.  Set and cleared around the bar by the event loop's
	 * thread only.
	 */
	unsigned keep_colours;
	/* The input method the Languages page chose (ime.method, WS154): 0 none, 1 Japanese, 2 SKK. */
	int32_t ime_method;
	/* Modifier key swaps configured on the Keyboard page. */
	int32_t swap_ctrl_caps;
	int32_t swap_alt_super;
	/* Whether the language of the compositor's text was read once (language.c, WS158); its catalogs are libkeiland's. */
	unsigned language_set;
	/*
	 * The language last asked for, or the one in use after a failure (empty
	 * before any): the catalogs the file I/O thread reads are used only
	 * when they are still the language asked for.
	 */
	char language_asked[KWL_LANGUAGE_NAME_SIZE];
	struct kwl_object *drag;
	int32_t drag_dx;
	int32_t drag_dy;
	int64_t clock_minute;
	/*
	 * The glass look's shell (shell.c): where a move started, the first press
	 * of a double click, a docked window whose title is being pulled down,
	 * and the dock animation (the window, when it started, which way, and the
	 * body's rectangles at its start and end: x, y, width, height).
	 */
	int32_t drag_start_x;
	int32_t drag_start_y;
	struct kwl_object *click_surface;
	uint64_t click_ms;
	/* When the left button was last let go (BUG-247: a touch pad's tap holds its press until the next tap lifts). */
	uint64_t click_release_ms;
	/*
	 * The presses of the latest run of quick clicks on click_surface's
	 * floating title bar (1, 2 or 3), and the window a double click docked
	 * at once (BUG-179) with the place of that second press: a third
	 * press near it before click_docked_due_ms takes the dock back and
	 * sends the window to the back instead (ws079-p013).
	 */
	unsigned click_count;
	/*
	 * BUG-265: a double click's second press on a floating title bar, which
	 * its release decides (title-tap.c): near it, the window docks; moved
	 * further, it was a move (a tap and drag).
	 */
	struct kwl_title_tap title_tap;
	struct kwl_object *click_docked;
	uint64_t click_docked_due_ms;
	int32_t click_docked_x;
	int32_t click_docked_y;
	struct kwl_object *pull;
	int32_t pull_start_y;
	int32_t pull_distance;
	/*
	 * Where a pull started across (WS181: a pull comes off by its distance
	 * from the press in any direction), and whether the move it became has
	 * left the system bar once (only then does a release in the bar dock
	 * the window again; a move from a title bar starts out of the bar).
	 */
	int32_t pull_start_x;
	unsigned drag_left_bar;
	/* The half the dragged window would go to if let go now (half-shell.c); it means nothing while drag is NULL. */
	unsigned half_hint;
	struct kwl_object *anim;
	uint64_t anim_start_ms;
	unsigned anim_docking;
	int32_t anim_from[4];
	int32_t anim_to[4];
	/*
	 * anim_serial names each animation started (it counts from 1, so that
	 * the layers' pictures, which start at 0, decide on the first one too,
	 * layer-cache.c); anim_configure says the window is told its size when
	 * its animation ends, not when it starts (a dock and an undock scale
	 * its image meanwhile, ws211-p007).
	 */
	uint64_t anim_serial;
	unsigned anim_configure;
	/*
	 * Whether the last frame left the system bar out to keep a fullscreen
	 * window whole (ws035-p119, shell.c); only the change is logged.
	 */
	unsigned bar_hidden;
	/*
	 * The game mode (scanout.c): the display swapchain whose images are
	 * lent to a fullscreen video or game that shows alone (NULL in window
	 * mode), the number of its claim (counted at each chain taken in, so a
	 * present thread's result for a game mode left meanwhile is known), the
	 * window it shows, the frames presented, the last reason it was left or
	 * not entered (logged once), a window the display refused, the window
	 * last logged, the pointer's place and when it last moved, the window
	 * being entered (the output closing for it, the game chain being made)
	 * and when its entry began, and whether the display's chain cannot
	 * lend its images at all (found once, the game mode is not tried again).
	 */
	struct kwl_game_chain *scanout;
	uint64_t scanout_claim;
	struct kwl_object *scanout_surface;
	uint64_t scanout_frames;
	unsigned scanout_reason;
	struct kwl_object *scanout_refused;
	struct kwl_object *scanout_noted;
	int32_t scanout_pointer[2];
	uint64_t scanout_motion_ms;
	struct kwl_object *scanout_entering;
	uint64_t scanout_entering_ms;
	unsigned scanout_unlendable;
	/*
	 * Wiseview (shell.c): how far it is open (0 closed, 1 open) when settled,
	 * a gesture from the bottom edge and where it started, the animation to
	 * a settled value (from, to, when it started), and the window that was
	 * on top when it opened.
	 */
	float wiseview;
	unsigned wiseview_gesture;
	int32_t wiseview_start_y;
	/*
	 * Whether the gesture is the swipe down from the top edge's band
	 * (WS181): it opens as the pointer goes down from wiseview_start_y, not
	 * up.  Cleared at the gesture's end.
	 */
	unsigned wiseview_top;
	/*
	 * A touch's press in the top edge's band (WS181, edge.h), held until it
	 * is known to be the swipe down to Wiseview or a press of what is under
	 * it (then given again at its point, band_replay set while it is), and
	 * where it was.
	 */
	unsigned band_press;
	unsigned band_replay;
	int32_t band_start_x;
	int32_t band_start_y;
	/*
	 * When the held press began (kwl_milliseconds), and whether the press
	 * being given again is a long press (held KWL_EDGE_BAND_HOLD_MS without
	 * moving, ws177-p033: what is under it takes it as one, the bar's
	 * applications by showing their previews); band_held is set only while
	 * that press is given.
	 */
	uint64_t band_since_ms;
	unsigned band_held;
	/*
	 * Whether the held press is over a fullscreen window (ws177-p034): one
	 * that is no swipe goes to that window's client (touch.c's handback),
	 * not to the bar; and the press's event time, which the handback's
	 * events count on from.
	 */
	unsigned band_fullscreen;
	uint32_t band_time;
	/* Whether App Home covered the desktop when the held press began: a swipe down opens nothing then (edge.h). */
	unsigned band_dead;
	/*
	 * A left press whose swipe in from its edge does nothing (edge.h), held
	 * by the shell until its release so that nothing else hears it; whether
	 * it may still be a tap (on Wiseview's bottom edge, which closes
	 * Wiseview), and where it was.
	 */
	unsigned edge_dead;
	unsigned edge_dead_tap;
	int32_t edge_dead_x;
	int32_t edge_dead_y;
	/* Whether the gesture is the touch pad's (ws142-p003), and how far it has opened Wiseview by the fingers' travel. */
	unsigned wiseview_pad;
	float wiseview_pad_progress;
	unsigned wiseview_moving;
	float wiseview_from;
	float wiseview_to;
	uint64_t wiseview_start_ms;
	struct kwl_object *wiseview_current;
	/* A press on a Wiseview tile that may become its drag to a desktop (ws035-p072): the window, where it started, whether it moved. */
	struct kwl_object *wiseview_press;
	int32_t wiseview_press_x;
	int32_t wiseview_press_y;
	unsigned wiseview_dragging;
	/*
	 * A layer's place: every glass shape drawn with layer_on is moved to
	 * layer_x, layer_y, scaled by layer_scale and faded by layer_opacity
	 * (glass.c; none is drawn at 0).  shell.c turns it on around the desktop
	 * while App Home opens or closes (the desktop going back into the
	 * distance, ws181-p008) or the desktops slide, and home.c around Home's
	 * content coming forward.  Whoever turns it on sets all four.
	 */
	unsigned layer_on;
	float layer_x;
	float layer_y;
	float layer_scale;
	float layer_opacity;
	/*
	 * App Home (home.c): how far it is open (0 closed, 1 open) when settled;
	 * a press in the top-left corner that may become the gesture, where it
	 * started and whether it has moved far enough to be one, and how far it
	 * is open by it; the animation to a settled value (from, to, when it
	 * started); what has been typed, and the selected application.
	 */
	float home;
	unsigned home_press;
	unsigned home_dragging;
	int32_t home_start_x;
	int32_t home_start_y;
	float home_drag;
	unsigned home_moving;
	float home_from;
	float home_to;
	uint64_t home_start_ms;
	/*
	 * App Home's two layers (ws099-p035c, BUG-225): when its content (the
	 * icons, rising one after another) began to come in (0: shown at once,
	 * after a drag), when it was asked to open, and whether its first frame
	 * of the stage and of the content have been logged since.
	 */
	uint64_t home_content_ms;
	uint64_t home_asked_ms;
	unsigned home_cover_logged;
	unsigned home_content_logged;
	char home_query[96];
	unsigned home_query_length;
	char home_preedit[96];
	/* Where the input method's cursor or segment is in home_preedit (artwork/compose.h). */
	struct ka_compose_range home_preedit_range;
	int home_selected;
	/*
	 * A press at the bottom edge of the desktop, which may become the swipe
	 * up that opens Home (WS181, the 2026-10-07 UAT): whether it has moved
	 * far enough up to be one, and where it started.  And a press on Home
	 * that went mostly down, which pulls the desktop back over Home and
	 * closes it (home_page_closing, while it follows the pointer).
	 */
	unsigned home_rise_press;
	unsigned home_rise_dragging;
	int32_t home_rise_start_y;
	unsigned home_page_closing;
	/*
	 * A press on the launcher (or the top-left corner) that moved away is
	 * no click (ws181-p008: the drag from the corner is no way into Home,
	 * WS184 takes it): its release does nothing.
	 */
	unsigned home_press_moved;
	/*
	 * The touch pad's two fingers up from its bottom edge (BOTTOM2, the
	 * 2026-10-13 user's instruction; TOP2 before, ws181-p008) open Home
	 * following them, and two fingers swiped down on it (DOWN2, ws181-p012)
	 * close it: whether such a gesture is under way, from its beginning
	 * until its end (the gestures' phases go to Home).
	 */
	unsigned home_pad;
	/*
	 * The virtual desktops (ws035-p065): the one shown; a press at the
	 * left or right edge that may become the swipe (where it started,
	 * whether it has moved enough) and the swipe's offset in pixels; the
	 * slide to a desktop (from and to as desktop positions, when it
	 * started).
	 */
	unsigned desktop;
	unsigned desktop_press;
	unsigned desktop_dragging;
	int32_t desktop_start_x;
	int32_t desktop_offset;
	/* Whether the swipe is the touch pad's gesture (ws142-p003). */
	unsigned desktop_pad;
	unsigned desktop_moving;
	float desktop_from;
	float desktop_to;
	uint64_t desktop_start_ms;
	/* The applications' icons in the system bar and their previews (apps-bar.c, ws142-p004). */
	struct kwl_apps_bar apps_bar;
	/* The plain look's system bar (plain-bar.c): its band, its resources, its press and its log. */
	struct kwl_plain_bar plain_bar;
	/* The application switcher (switcher-shell.c, ws142-p005), and a button whose press it took (its release is kept from the windows). */
	struct kwl_switcher switcher;
	uint32_t switch_swallow;
	/*
	 * The session's layout mode (KWL_LAYOUT_WINDOWED or KWL_LAYOUT_DOCKED of
	 * layout.h, ws142-p008, BUG-217): set by the person docking a window or
	 * bringing one back, followed by every window switched to, opened or
	 * leaving fullscreen.  Windowed from the session's start.  Each output
	 * has its own (plane.h's slot, ws113-p015): a head docks its windows
	 * under its own bar.
	 */
	unsigned layout_mode[KWL_PLANE_SLOTS];
	/*
	 * Nonzero when one window at a time is shown, always docked (--single):
	 * every output starts in the docked mode and no window leaves it.
	 */
	unsigned single;
	/*
	 * Each desktop's docked owner in the docked mode of each output (WS181,
	 * shell.c's layout_follow; the output's slot, ws113-p015): the docked
	 * window in front of it, seen every frame
	 * once it is mapped.  When the owner of the desktop shown is closed,
	 * minimized or sent away, the docked mode ends and every window floats
	 * again (the 2026-10-07 UAT), instead of the next one being docked.
	 * owner_gone marks an owner destroyed since (kwl_glass_forget), whose
	 * pointer is NULL already.  Both are cleared when the docked mode ends.
	 */
	struct kwl_object *dock_owner[KWL_APPS_DESKTOPS][KWL_PLANE_SLOTS];
	unsigned dock_owner_gone[KWL_APPS_DESKTOPS][KWL_PLANE_SLOTS];
	/*
	 * The touch pad's swipe of two fingers while Wiseview or the switcher
	 * shows (swipe.h, ws142-p009): one swipe a step, from the fingers
	 * landing until their lifting (the gesture SWIPE2's end).
	 */
	struct kwl_swipe pad_swipe;
	/* App Home's Power Off dialog (power-dialog.c, ws099-p037): shown over everything while open. */
	struct kwl_power_dialog power_dialog;
	/* Whether the last Power Off or Restart sent to the session manager was a restart, for the words of a failure that comes later. */
	unsigned power_restart;
	/*
	 * The system bar's docked layout (ws099-p034b): how far it is (0, a
	 * floating window's: the status and the clock at the right end; 1, a
	 * docked window's: the window's buttons there, the status and the clock
	 * left of them), the animation's ends and when it began (ms).
	 */
	float bar_dock;
	float bar_dock_from;
	float bar_dock_to;
	uint64_t bar_dock_ms;
	/*
	 * App Home's pages (ws035-p071): the page shown; a press on Home that
	 * may become a page drag (where it started, the application under it,
	 * whether it has moved enough) and the drag's offset in pixels; the
	 * snap to a page (from and to as page positions, when it started).
	 */
	unsigned home_page;
	unsigned home_page_press;
	unsigned home_page_dragging;
	int32_t home_page_start_x;
	int32_t home_page_start_y;
	int home_page_app;
	int32_t home_page_offset;
	unsigned home_page_moving;
	float home_page_from;
	float home_page_to;
	uint64_t home_page_start_ms;
	/*
	 * The last launch: the application (its icon grows as Home closes),
	 * and whether its first window is still to grow from the icon, since
	 * when, and the icon's rectangle.
	 */
	int home_launch_app;
	unsigned home_launching;
	uint64_t home_launch_ms;
	int32_t home_launch_rect[4];
	/* The cursor: a client's surface, the compositor's arrow when there is none, or hidden. */
	struct kwl_object *cursor_surface;
	/*
	 * The client whose request (a cursor surface, none to hide it, or a
	 * shape) the cursor state is; NULL for the compositor's own.  Its state is
	 * shown only while the pointer is over that client's window (BUG-118);
	 * cleared when the state goes back to the arrow or the client goes.
	 */
	struct kwl_client *cursor_client;
	/* What the log last said about showing that client's cursor (0 none said, 1 not shown, 2 shown), for the tests. */
	unsigned cursor_client_logged;
	int32_t cursor_hotspot_x;
	int32_t cursor_hotspot_y;
	unsigned cursor_hidden;
	struct kwl_import *arrow;
	/*
	 * Nonzero from the start until the pointer first moves (input.c): the
	 * cursor is not drawn before, so a touch screen shows no arrow resting
	 * in the middle of the greeter or the desktop (ws035-p116).  A finger
	 * on a touch screen sets it again (touch.c, BUG-267), and a mouse, a
	 * touch pad or a tablet that moves the pointer clears it.
	 */
	unsigned pointer_unmoved;
	/* Why the cursor was last logged as drawn or not (compose.c; 0 before the first), so a line is written only when the reason changes. */
	unsigned cursor_reason_logged;
	/*
	 * The surface whose client was told the pointer entered it (seat.c): it
	 * hears the pointer's events.  It is the focused window, or the
	 * sub-surface of it under the pointer (ws035-p077); while a popup's grab
	 * has the pointer, the surface of the grab's chain under it, or none.
	 * It is cleared before that surface is freed.
	 */
	struct kwl_object *pointer_surface;
	/* The compositor's own screen took the pointer: the focus passes do not give it back to a window (seat.c). */
	unsigned pointer_taken;
	/*
	 * Popups (popup.c): the topmost popup holding the seat's grab (NULL for
	 * none); whether the grab has the pointer (from its first popup shown
	 * until the grab ends); a button whose press dismissed the popups (its
	 * release is eaten too); the order the next popup is made in.
	 */
	struct kwl_object *popup_grab;
	unsigned pointer_grabbed;
	uint32_t popup_eaten_button;
	uint64_t popup_order;
	/*
	 * The pointer's buttons held now (bit n for BTN_LEFT + n), and the serial
	 * of the last press sent to a client, which a move or a resize must name
	 * (toplevel.c).  The window being resized (NULL for none), where the
	 * pointer was and the window's size when the resize started.
	 */
	uint32_t buttons_down;
	uint32_t press_serial;
	/*
	 * Borrowed identity and actual button of the last press delivered to a
	 * client. Surface teardown and that button's release clear this origin.
	 * Accepted xdg move/resize alone copies the origin into the interactive
	 * state; server-owned SSD gestures never establish client ownership.
	 * The window and origin may differ for a subsurface. Both are cleared
	 * before either identity is freed, or when the operation ends.
	 */
	struct kwl_object *press_surface;
	uint32_t press_button;
	/*
	 * Where the pointer was on the output when that press was delivered.  A
	 * client's move or resize names the press and may arrive after the
	 * pointer has gone on; it is anchored here, so the motion made while the
	 * client was answering is not lost (BUG-125).
	 */
	int32_t press_x;
	int32_t press_y;
	struct kwl_object *interactive_window;
	struct kwl_object *interactive_surface;
	uint32_t interactive_button;
	/*
	 * The time of the pointer event being handled (evdev's, in the wrapping
	 * milliseconds Wayland carries), set by kwl_seat_motion and
	 * kwl_seat_button before anything hears the event; the corner's swipe
	 * measures its speed with it (corner.c).
	 */
	uint32_t input_time;
	/*
	 * Where the contact the shell's pointer path carries comes from: the
	 * pointer, except while touch.c passes a finger through the shell as
	 * the pointer's left button (it sets KWL_CONTACT_TOUCH around each call
	 * and puts KWL_CONTACT_POINTER back), so the edge gestures know the
	 * finger's contact from the mouse's (corner.c).
	 */
	enum kwl_contact_source shell_source;
	/*
	 * The clipboard (data.c): the wl_data_source set as the selection (NULL
	 * for an empty clipboard), the number of the client last told it (the
	 * keyboard's client; 0 for none) so a focus change tells the new one,
	 * and the serial of the latest accepted selection (0 before any).
	 */
	struct kwl_object *selection;
	uint64_t selection_client;
	uint32_t selection_serial;
	/* Whether the selection is the compositor's own, an item of the clipboard's history (clipboard.c, ws102-p018; selection is NULL then). */
	unsigned selection_offered;
	/*
	 * The primary selection (primary.c, ws035-p100): the source set as it
	 * (NULL for none), the number of the client last told it (0 for none),
	 * and the serial of the latest accepted primary selection (0 before
	 * any), kept like the clipboard's.
	 */
	struct kwl_object *primary;
	uint64_t primary_client;
	uint32_t primary_selection_serial;
	/*
	 * The bounds last sent to windows (xdg_toplevel.configure_bounds,
	 * protocol.c): when the space for bodies no longer matches, the windows
	 * hear the new one (0 before any was sent).
	 */
	int32_t bounds_width;
	int32_t bounds_height;
	/*
	 * Drag and drop (data.c, ws035-p084), while dnd_active: the drag's
	 * wl_data_source (NULL for a drag inside its own client), the surface
	 * it started from, its icon surface (NULL for the compositor's badge), the
	 * surface under the pointer that heard enter and the data device it
	 * heard it on, the offer made for it, and the titlebar told the part
	 * of a breadcrumb the drag is over (NULL for none) with that part.
	 * Each is cleared when its object goes.
	 */
	unsigned dnd_active;
	struct kwl_object *dnd_source;
	struct kwl_object *dnd_origin;
	struct kwl_object *dnd_icon;
	struct kwl_object *dnd_target;
	struct kwl_object *dnd_target_device;
	struct kwl_object *dnd_offer;
	struct kwl_object *dnd_titlebar;
	/*
	 * ws189-p002: every data device of the target's client hears the drag
	 * (a program's windows each have one), each with an offer of its own;
	 * dnd_target_device and dnd_offer above are the pair whose window
	 * accepted a type (else the first).  A device or an offer that goes is
	 * taken out (NULL).  dnd_state is the mark last drawn on the drag
	 * (KWL_DND_STATE_*), logged when it changes.
	 */
	struct kwl_object *dnd_devices[KWL_DND_DEVICES];
	struct kwl_object *dnd_offers[KWL_DND_DEVICES];
	unsigned dnd_device_count;
	unsigned dnd_state;
	/* Whether the drag rests on the bar's applications or their previews (apps-bar.c's spring-loading, ws189-p002). */
	unsigned dnd_on_bar;
	uint32_t dnd_part_id;
	uint32_t dnd_part_detail;
	/*
	 * The serial of the enter the drag's target heard, and after a drop the
	 * dropped-on client's number and that serial: a context menu answering
	 * it (the "ask" action's choice, ws035-p088) is taken like one
	 * answering a press (menu.c).
	 */
	uint32_t dnd_enter_serial;
	/*
	 * A release that came before the target answered (ws189-p002 F1: a
	 * quick drag let go at once): the drop is decided when the answer
	 * comes or at the deadline (kwl_milliseconds' clock); the pointer's
	 * moves meanwhile change nothing.
	 */
	unsigned dnd_releasing;
	uint64_t dnd_release_deadline;
	uint64_t dnd_drop_client;
	uint32_t dnd_drop_serial;
	/*
	 * The cursor shape the pointer's client asked for (wp_cursor_shape_v1,
	 * cursor.c, ws035-p080; 0 for the compositor's arrow), and the images of the
	 * shapes the compositor draws, by the index cursor.c gives them (NULL until
	 * made).
	 */
	uint32_t cursor_shape;
	struct kwl_import *cursor_images[KWL_CURSOR_IMAGES];
	/*
	 * The scale (120ths, scale.h) the arrow and the shapes' images were
	 * drawn at: their pixels are their logical size times it.  The arrow's
	 * making sets it, and the shapes are made at it; an output whose scale
	 * changed has them made again (kwl_cursor_images_rescale).
	 */
	unsigned cursor_scale120;
	/*
	 * The cursor's images at the scales of heads shown at another scale
	 * than the output's (kwl_cursor_scaled), made when first drawn there.
	 */
	struct kwl_cursor_set cursor_sets[KWL_CURSOR_SETS];
	/*
	 * The edges of the window frame under the pointer, or of the resize it
	 * started (the glass look's frames, shell.c; KWL_EDGE_* bits of
	 * toplevel.h, 0 over no frame): while not 0 the cursor is that frame's
	 * resize arrow, over the client's own cursor (cursor.c).
	 */
	uint32_t frame_edges;
	struct kwl_object *resize;
	int32_t resize_pointer_x;
	int32_t resize_pointer_y;
	int32_t resize_width;
	int32_t resize_height;
	/*
	 * The system's input method and the text inputs it serves
	 * (input-method.c, text-input.c, ws095-p004); NULL until
	 * kwl_ime_start makes it.
	 */
	struct kwl_ime *ime;

	/*
	 * The buffers of clients that are gone, waiting to release their
	 * Vulkan images and their OS descriptors (objects.c, BUG-239): a list
	 * through retire_next, oldest first, one released each pass of the
	 * event loop after its frame, so that the releases (each a round trip
	 * to the GPU's host under Venus) do not hold the input up.  When the
	 * first one was queued (0: none waits) and how many have been released
	 * since, for the log when the list empties.
	 */
	struct kwl_object *retiring;
	struct kwl_object *retiring_tail;
	unsigned retiring_count;
	uint64_t retire_started_ms;
	unsigned retire_released;

	/*
	 * When the last release ended (0: none since the list began), and the
	 * earliest time the next may start: a release that took C ms leaves
	 * the next C ms to the frames and the input (BUG-239, T1-392).
	 */
	uint64_t retire_last_ms;
	uint64_t retire_next_ms;

	/*
	 * The timer of the gone clients' releases (objects.c): armed while the
	 * list waits only for a time (the last release's own time, the input's
	 * quiet, or the list's limit), for the earliest time a release may go;
	 * not armed while the list is empty or waits for a frame in flight.
	 */
	struct kwl_timer retire_timer;

	/*
	 * The timer of the failed clients' last flush (main.c): armed when a
	 * client fails, and again for the earliest failed client whose events
	 * still wait to be sent, at the end of its KWL_FATAL_FLUSH_MS; the
	 * event loop's pass it wakes retires the client.
	 */
	struct kwl_timer fatal_timer;

	/*
	 * The timer of the run's bound (--timeout, the test role's deadline):
	 * armed once for the bound when the event loop starts; time_up is 1
	 * once it fired, and the loop ends.
	 */
	struct kwl_timer timeout_timer;
	unsigned time_up;

	/*
	 * The work put off for want of memory, by enum kwl_memory_short.
	 * short_count counts it (the render and the input threads raise theirs
	 * atomically); the rest is memory-short.c's, on the main thread:
	 * short_taken the count it has looked at, short_secret the part counted
	 * while a secret was typed (left out of what the log says) and
	 * short_next the number the next line waits for, and short_was_secret
	 * whether a secret was typed at its last look.  retry_timer wakes the
	 * loop when a connection or the listener held back is tried again, and
	 * accept_retry_ms is when the listener is waited on again (main.c).
	 */
	uint32_t short_count[KWL_SHORT_KINDS];
	uint32_t short_taken[KWL_SHORT_KINDS];
	uint32_t short_secret[KWL_SHORT_KINDS];
	uint32_t short_next[KWL_SHORT_KINDS];
	unsigned short_was_secret;
	struct kwl_timer retry_timer;
	uint64_t accept_retry_ms;

	/*
	 * The timer of the pings (toplevel.c): armed while a ping waits for its
	 * answer, for the earliest end of a ping's time.
	 */
	struct kwl_timer ping_timer;

	/*
	 * The main thread's timers and the timer thread that wakes the event
	 * loop when the earliest is due (threads.c).  Made with the wake pipe,
	 * the thread started after the other threads and stopped when the
	 * event loop ends.
	 */
	struct kwl_timers timers;
	unsigned timers_ready;

	/*
	 * The timer of the parts read without an event while they last
	 * (kwl_soon): moved on by each pass that asks, it fires KWL_SOON_MS
	 * after the last of them when no other pass came.
	 */
	struct kwl_timer soon_timer;

	/*
	 * The timer of the clock's minute (kwl_clock_follow): armed while a
	 * clock is shown, for just after the wall clock's next minute; not
	 * armed while the screen is out or no clock's face is drawn.
	 */
	struct kwl_timer clock_timer;

	/*
	 * The timer of the evdev nodes' next scan (main.c's input_scan_pace):
	 * armed while the quick scans after a device's event last, or for the
	 * ordinary scan of a backend that does not tell the devices' comings.
	 */
	struct kwl_timer input_scan_timer;

	/*
	 * The timer of the frame pacing (display.c): armed while a frame to
	 * draw waits for the windows the last frame told, for the end of that
	 * wait.
	 */
	struct kwl_timer pace_timer;

	/*
	 * Whether the threads' wake pipe was emptied since the event loop last
	 * took the results some parts take only after a wake (the network's,
	 * the phone's and the machine reading's threads, which write the pipe
	 * when they have queued something): set by the drain (and on every
	 * pass for a backend that does not wake the loop), cleared before the
	 * loop waits again.
	 */
	unsigned woken;

	/*
	 * Descriptors a part reads without waiting on every pass (kwl_watch),
	 * which the event loop's next wait also waits for; started again after
	 * each wait.  One that does not fit has the soon timer step instead.
	 */
	struct pollfd watched[KWL_WATCH_MAX];
	unsigned watched_count;

	/*
	 * Whether a change was left to draw when the scheduler last ran (it
	 * waits then for what lets it draw, which wakes the loop: a frame's
	 * completion, a thread's result, a timer); a change made after it, by a
	 * part outside the scheduler, has the loop wake itself for the next
	 * pass.
	 */
	unsigned schedule_left;
	/* Hardware NV12 overlay plane routing state (overlay.c). */
#define KWL_OVERLAY_WAIT_MAX 16U
	unsigned overlay_caps_valid;
	unsigned overlay_supported;
	uint32_t overlay_formats;
	uint32_t overlay_max_src_w;
	uint32_t overlay_max_src_h;
	uint32_t overlay_max_dst_w;
	uint32_t overlay_max_dst_h;
	/* The output stacks the overlay below the primary (KL_BACKEND_GPU_OVERLAY_BELOW). */
	unsigned overlay_below_ok;
	unsigned overlay_active;
	unsigned overlay_below;
	unsigned overlay_primary_skip_done;
	struct kwl_object *overlay_surface;
	struct kwl_object *overlay_parent;
	struct kwl_object *overlay_held_buffer;
	struct kwl_object *overlay_waiting_buffers[KWL_OVERLAY_WAIT_MAX];
	unsigned overlay_waiting_count;
	int32_t overlay_log_x;
	int32_t overlay_log_y;
	uint32_t overlay_log_w;
	uint32_t overlay_log_h;
	int32_t overlay_dst_x;
	int32_t overlay_dst_y;
	uint32_t overlay_dst_w;
	uint32_t overlay_dst_h;
	uint32_t overlay_src_x;
	uint32_t overlay_src_y;
	uint32_t overlay_src_w;
	uint32_t overlay_src_h;
	uint64_t overlay_last_handle;

	/*
	 * The overlay handle of the video buffer the output showed when it took
	 * the overlay off by itself (kwl_overlay_lost), zero for none: that
	 * buffer is composed rather than shown on the overlay again, so a
	 * paused video stays on screen; the next buffer goes to the overlay as
	 * usual.  Not a refusal's wait.
	 */
	uint64_t overlay_lost_handle;

	/*
	 * What the clients were last told the overlay can show
	 * (kl_gpu_buffer_v1.overlay_caps), valid once told: a client offers
	 * its video for the overlay, and cuts a hole for it, only while told
	 * an NV12 overlay.  It tells the output's capability alone; a surface
	 * the output refused is composed for a while without telling.
	 */
	unsigned overlay_told_valid;
	struct kl_backend_gpu_overlay_caps overlay_told;
	uint64_t overlay_last_cb_ms;
	struct kwl_object *overlay_pending_callbacks;
	struct kwl_timer overlay_vblank_timer;

	/*
	 * The answers for the overlay states carried by frames' jobs: the number
	 * of the last job that carried one, of the last whose states were
	 * answered (never beyond the first), and of a job to ask again (0:
	 * none).  The main thread's.
	 */
	uint64_t overlay_carried_number;
	uint64_t overlay_answered_number;
	uint64_t overlay_ask_number;

	/*
	 * The retries of a state the output could not take at once (overlay.c):
	 * the misses in a row, the time of the first, and the timer of the pass.
	 */
	unsigned overlay_retry_count;
	uint64_t overlay_retry_since_ms;
	struct kwl_timer overlay_retry_timer;

	/* When a buffer the plane still reads was first waited for, or one last came back. */
	uint64_t overlay_waiting_since_ms;

	/*
	 * Which video takes the plane and when (overlay-state.c): the machine
	 * and the choice between videos, the last name given to a surface, the
	 * output's generation (part of a video's key) and whether the output's
	 * capability is to be asked again.
	 */
	struct kwl_overlay_machine overlay_machine;
	struct kwl_overlay_choice overlay_choice;
	uint32_t overlay_serial_last;
	uint64_t overlay_output_generation;
	unsigned overlay_caps_ask;

	/*
	 * The job whose answer makes ENTERING into PLANE (0: none yet), and the
	 * video whose shown states the last jobs carry: a refusal read while
	 * that is not the watched one is left out.
	 */
	uint64_t overlay_enter_number;
	uint32_t overlay_shown_surface;

	/*
	 * Whether the plane may show a picture: set as a job takes a shown
	 * state, cleared once the job that hid it (overlay_hidden_number, 0:
	 * none) is answered or a wait for that is given up; and a wait for the
	 * plane to be hidden (kwl_overlay_quiesce), during which no video is put
	 * back, with the time it began and the time it was last asked about.
	 */
	unsigned overlay_lit;
	uint64_t overlay_hidden_number;
	unsigned overlay_quiescing;
	uint64_t overlay_quiesce_ms;
	uint64_t overlay_quiesce_seen_ms;
	enum kwl_overlay_why overlay_quiesce_why;

	/* The chosen video's pictures seen at the last pass. */
	uint32_t overlay_seen_surface;
	uint32_t overlay_seen_pictures;

	/* What the log says of the chosen video and of the watched one, and its limit per second. */
	struct kwl_overlay_subject overlay_subject;
	struct kwl_overlay_subject overlay_watched;
	uint64_t overlay_log_second_ms;
	unsigned overlay_log_lines;
	unsigned overlay_log_skipped;

	/* Not 0 while input given to the seat is not the person's hand here: a remote viewer's (netdisp.c), a key sent for an edit (edit.c). */
	unsigned input_lent;

	/* A security key thread did not end with the service: the process leaves without its ordinary exit (main.c). */
	unsigned keys_left;
};

/*
 * What a step of a change of the display goes on with (display-thread.c):
 * called on the main thread with the step's result (0 or an errno) and the
 * context it was given.
 */
typedef void kwl_display_fn(struct kwl_server *server, int error, void *context);
void kwl_display_settle(struct kwl_server *server);

uint64_t kwl_milliseconds(void);
void kwl_timer_wake_at(struct kwl_server *server, struct kwl_timer *timer, const char *name, uint64_t at_ms);
void kwl_soon(struct kwl_server *server);
void kwl_clock_follow(struct kwl_server *server, int shown);
int kwl_clock_shown(const struct kwl_server *server);
void kwl_timer_set(struct kwl_server *server, struct kwl_timer *timer, uint64_t at_ms);
void kwl_client_fail(struct kwl_client *client);
void kwl_watch(struct kwl_server *server, int descriptor, short events);
uint64_t kwl_microseconds(void);
uint64_t kwl_log_us(void);
void kwl_request_stop(void);
void kwl_fatal(const char *format, ...) __attribute__((format(printf, 1, 2)));
void kwl_memory_short_report(struct kwl_server *server);
void kwl_memory_short_total(struct kwl_server *server);
int kwl_greeter_open(struct kwl_server *server);
int kwl_greeter_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_greeter_key(struct kwl_server *server, uint32_t key, uint32_t state);
void kwl_greeter_motion(struct kwl_server *server);
void kwl_greeter_wheel(struct kwl_server *server, int32_t vertical);
void kwl_greeter_pad_scroll(struct kwl_server *server, int64_t down_um);
void kwl_greeter_pad_end(struct kwl_server *server, int64_t gesture_up_um);
void kwl_greeter_tick(struct kwl_server *server);
void kwl_handoff_wait(struct kwl_server *server);
int kwl_handoff_logout(struct kwl_server *server);
void kwl_handoff_tick(struct kwl_server *server);
void kwl_handoff_stop(void *data, unsigned reason);
void kwl_handoff_answer(void *data, unsigned request, int error);
void kwl_backend_session_paused(void *data);
void kwl_backend_session_resumed(void *data);
int kwl_backend_input_paused(void *data, const char *path);
int kwl_backend_input_resumed(void *data, const char *path, int descriptor);
int kwl_backend_input_gone(void *data, const char *path);
void kwl_backend_seat_tick(struct kwl_server *server);
int kwl_backend_input_known(void *data, const char *path);
int kwl_backend_input_found(void *data, int descriptor, const char *path, const struct kl_backend_input_caps *caps);
void kwl_backend_input_changed(void *data);
void kwl_backend_power_changed(void *data);
void kwl_backend_power_button(void *data, unsigned button);
void kwl_backend_lid_changed(void *data, unsigned open);
void kwl_backend_volume_stopped(void *data, const char *place);
void kwl_power_read(struct kwl_server *server);
void kwl_power_read_later(struct kwl_server *server);
int kwl_lock(struct kwl_server *server, const char *reason);
void kwl_lock_idle_pace(struct kwl_server *server);
void kwl_lock_release(struct kwl_server *server, const char *reason);
void kwl_lid_screen_restore(struct kwl_server *server);
void kwl_lid_follow(struct kwl_server *server, unsigned open);
void kwl_screen_off(struct kwl_server *server, const char *why);
int kwl_output_lid_matters(struct kwl_server *server);
void kwl_outputs_changed(struct kwl_server *server);
void kwl_xdg_output_object_gone(struct kwl_object *object);
int kwl_glass_resize(struct kwl_server *server);
void kwl_glass_output_resized(struct kwl_server *server);
void kwl_output_hotplug_start(struct kwl_server *server);
void kwl_output_hotplug_stop(struct kwl_server *server);
void kwl_output_hotplug_take(struct kwl_server *server);
void kwl_output_follow(struct kwl_server *server);
void kwl_output_follow_later(struct kwl_server *server);
void kwl_output_follow_wake(struct kwl_server *server);
void kwl_output_size_set(struct kwl_server *server, uint32_t mode_width, uint32_t mode_height, unsigned rotation, unsigned scale120);
int kwl_output_select_rotation(struct kwl_server *server, unsigned slot, unsigned rotation, unsigned *applied, int *saved);
int kwl_output_apply_rotation(struct kwl_server *server, unsigned slot, unsigned rotation, unsigned mode);
void kwl_output_policy_set(struct kwl_server *server, unsigned policy);
void kwl_output_rotate_hold(struct kwl_server *server);
void kwl_output_rotate_committed(struct kwl_server *server, struct kwl_object *surface);
int kwl_output_rotate_held(struct kwl_server *server);
void kwl_output_rotation_report(struct kwl_server *server, unsigned anchor, unsigned *rotation, unsigned *mask, unsigned *why);
void kwl_output_fit(struct kwl_server *server, unsigned glass_rebuild);
void kwl_output_steps_name(unsigned steps, char *text, size_t size);
void kwl_output_pointer_turn(struct kwl_server *server, unsigned before, unsigned after, int32_t *seen);
void kwl_output_state(struct kwl_server *server, struct kwl_rotate_state *state);
unsigned kwl_output_rotated(struct kwl_server *server);
int kwl_output_external_available(struct kwl_server *server);
int kwl_output_use_external(struct kwl_server *server, kwl_display_fn *then, void *context);
int kwl_output_use_internal(struct kwl_server *server, kwl_display_fn *then, void *context);
int kwl_output_display_internal(struct kwl_server *server, VkDisplayKHR display);

/* A wl_output binding of a head that closed (ws113-p004b). */
#define KWL_OUTPUT_GONE	0xffffffffU

/* What a display shows, as a client's wl_output tells it (heads.c, ws113-p004b): its place in the logical plane and its mode. */
struct kwl_output_view {
	uint32_t index;
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
	uint32_t refresh;
	/* The display's rotation and its physical mode (WS217): wl_output's transform is normal. */
	unsigned rotation;
	uint32_t mode_width;
	uint32_t mode_height;
	/*
	 * The display's pixels as the plane is shown on them (the mode turned by
	 * the rotation), which wl_output's mode tells; the scale the plane is
	 * shown at (120ths), whose whole number rounded up wl_output's scale
	 * tells; and the display's physical size turned the same way (mm, 0
	 * when not known or not believable), which its geometry tells.
	 */
	uint32_t pixel_width;
	uint32_t pixel_height;
	unsigned scale120;
	uint32_t mm_width;
	uint32_t mm_height;
};

int kwl_output_view(struct kwl_server *server, uint32_t head, struct kwl_output_view *view);
uint32_t kwl_output_head_of_global(struct kwl_server *server, uint32_t name);
unsigned kwl_output_head_globals(struct kwl_server *server, uint32_t *names, unsigned room);
void kwl_output_global_add(struct kwl_server *server, uint32_t name);
void kwl_heads_evacuate_slot(struct kwl_server *server, unsigned slot);
void kwl_displays_tell(struct kwl_server *server);
void kwl_output_global_remove(struct kwl_server *server, uint32_t name);
void kwl_sleep_tick(struct kwl_server *server);
void kwl_sleep_button(struct kwl_server *server);
int kwl_sleep_request(struct kwl_server *server, enum kwl_sleep_via via);
int kwl_sleep_answers(struct kwl_server *server);
int kwl_sleep_waiting(struct kwl_server *server);
void kwl_sleep_answer(struct kwl_server *server, int error);
int kwl_sleep_keys_held_now(struct kwl_server *server);
int kwl_sleep_lid_opened(struct kwl_server *server);
int kwl_greeter_starting(void);
void kwl_greeter_say(struct kwl_server *server, const char *text);
void kwl_greeter_answer(struct kwl_server *server, unsigned request, int error);
void kwl_greeter_keys_changed(struct kwl_server *server);
void kwl_greeter_key_released(struct kwl_server *server);
void kwl_greeter_sleep(struct kwl_server *server);
int kwl_emit(struct kwl_client *client, uint32_t object, uint32_t opcode, const void *payload, size_t size);
int kwl_emit_fd(struct kwl_client *client, uint32_t object, uint32_t opcode, const void *payload, size_t size, int descriptor);
void kwl_packet_free(struct kwl_packet *packet);
int kwl_flush(struct kwl_client *client);
int kwl_read(struct kwl_client *client);
int kwl_dispatch(struct kwl_client *client, uint32_t id, uint32_t opcode, const unsigned char *payload, size_t size);
int kwl_error(struct kwl_client *client, uint32_t object, const char *reason);
int kwl_error_code(struct kwl_client *client, uint32_t object, uint32_t code, const char *reason);
int kwl_take_fd(struct kwl_client *client);
void kwl_delete_id(struct kwl_client *client, uint32_t id);
void kwl_client_destroy(struct kwl_client *client);
/* A connection the compositor makes of one end of a socket pair; NULL closes it (client-lend.c). */
struct kwl_client *kwl_client_lend(struct kwl_server *server, int descriptor);
char *kwl_client_program(struct kwl_client *client);
struct kwl_object *kwl_find(struct kwl_client *client, uint32_t id);
struct kwl_object *kwl_create(struct kwl_client *client, uint32_t id, enum kwl_kind kind, uint32_t version);
struct kwl_object *kwl_create_server(struct kwl_client *client, enum kwl_kind kind, uint32_t version);
void kwl_object_destroy(struct kwl_object *object);
void kwl_buffer_get(struct kwl_object *buffer);
void kwl_buffer_put(struct kwl_object *buffer);
void kwl_buffers_returned(struct kwl_server *server);
void kwl_buffers_client_gone(struct kwl_server *server, struct kwl_client *client);
void kwl_buffer_size(const struct kwl_object *buffer, uint32_t *width, uint32_t *height);
void kwl_callbacks_done(struct kwl_object **callbacks);
void kwl_schedule(struct kwl_server *server);
void kwl_transition_request(struct kwl_server *server, const char *what);
int kwl_compositor_moving(const struct kwl_server *server);
int kwl_compose_open(struct kwl_server *server);
int kwl_compose_output_prepare(struct kwl_server *server);
int kwl_compose_output_open(struct kwl_server *server);
void kwl_compose_output_close(struct kwl_server *server);
int kwl_compose_draw(struct kwl_server *server);
void kwl_compose_answered(struct kwl_server *server, struct kwl_object *surface);
int kwl_compose_complete(struct kwl_server *server);

/* The test images' screen capture (shot.c, or shot-none.c elsewhere; ws173-p002). */
int kwl_shot_enabled(void);
int kwl_shot_waiting(void);
int kwl_shot_option(struct kwl_server *server, const char *argument);

/* The game mode: a fullscreen video or game drawn straight into the display's images, without composing (scanout.c, game.c). */
struct kwl_game_chain;
int kwl_game_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
void kwl_game_object_gone(struct kwl_object *object);
int kwl_game_send_image(struct kwl_object *game, uint32_t serial, uint32_t index, int fd);
int kwl_game_send_lend(struct kwl_object *game, uint32_t serial, uint32_t count, uint32_t width, uint32_t height, uint32_t format, uint32_t usage, uint32_t layout);
int kwl_game_send_withdraw(struct kwl_object *game, uint32_t serial);
void kwl_scanout_tag(struct kwl_server *server, struct kwl_object *game, struct kwl_object *buffer, uint32_t serial, uint32_t index);
void kwl_scanout_decline(struct kwl_server *server, struct kwl_object *game, uint32_t serial);
void kwl_scanout_buffer_gone(struct kwl_object *buffer);
int kwl_scanout_pass(struct kwl_server *server, struct kwl_object *top);
void kwl_scanout_leave(struct kwl_server *server, unsigned reason);
void kwl_scanout_start(struct kwl_server *server);
void kwl_scanout_stop(struct kwl_server *server);
void kwl_scanout_take(struct kwl_server *server);
void kwl_scanout_present_wait(void);
void kwl_scanout_surface_gone(struct kwl_server *server, struct kwl_object *surface);
void kwl_scanout_client_gone(struct kwl_server *server, struct kwl_client *client);
int kwl_scanout_cursor_hidden(struct kwl_server *server);
/* Hardware NV12 overlay routing (overlay.c). */
int kwl_overlay_pass(struct kwl_server *server, struct kwl_object *top, unsigned had_other_dirty);
int kwl_overlay_video_boxes(struct kwl_server *server, struct kwl_object *top, struct kwl_object *surface, struct kwl_overlay_box *source, struct kwl_overlay_box *destination);
int kwl_overlay_mirrored(const struct kwl_server *server);
int kwl_overlay_window_covered(struct kwl_server *server, struct kwl_object *top, const struct kwl_overlay_box *area);
void kwl_overlay_box_add_shadowed(struct kwl_overlay_box *box, int32_t x, int32_t y, uint32_t width, uint32_t height, int32_t drop, int32_t margin);
void kwl_overlay_init_buffer(struct kwl_object *object);
void kwl_overlay_buffer_gone(struct kwl_server *server, struct kwl_object *buffer);
void kwl_overlay_buffer_release(struct kwl_server *server, struct kwl_object *buffer);
void kwl_overlay_surface_gone(struct kwl_server *server, struct kwl_object *surface);
void kwl_overlay_client_gone(struct kwl_server *server, struct kwl_client *client);
void kwl_overlay_output_closed(struct kwl_server *server);
struct kwl_frame_slot;
void kwl_overlay_frame_take(struct kwl_server *server, struct kwl_frame_slot *slot);
void kwl_overlay_frame_done(struct kwl_server *server, struct kwl_frame_slot *slot, int result);
void kwl_overlay_frame_shown(struct kwl_server *server, uint64_t number, unsigned judged);
void kwl_overlay_replaced(struct kwl_server *server, struct kwl_object *surface, const struct kwl_object *previous);
void kwl_overlay_lost(struct kwl_server *server);
void kwl_overlay_buffer_returned(struct kwl_server *server, struct kwl_object *buffer);
int kwl_overlay_quiesce(struct kwl_server *server, enum kwl_overlay_why why, uint64_t now_ms);
void kwl_overlay_caps_bind(struct kwl_server *server, struct kwl_object *factory);
void kwl_glass_body_rect(struct kwl_server *server, const struct kwl_object *surface, int32_t *x, int32_t *y, uint32_t *width, uint32_t *height);
void kwl_glass_window_over(struct kwl_server *server, struct kwl_object *surface, struct kwl_overlay_cover *cover);
int kwl_ime_popup_showing(const struct kwl_server *server);
int kwl_ime_popup_box(struct kwl_server *server, struct kwl_overlay_box *box);
void kwl_shot_open(struct kwl_server *server);
void kwl_shot_close(struct kwl_server *server);
void kwl_shot_tick(struct kwl_server *server);
void kwl_shot_complete(struct kwl_server *server);
int kwl_screenshot_waiting(void);
void kwl_screenshot_trigger(struct kwl_server *server);
void kwl_screenshot_complete(struct kwl_server *server);
void kwl_screenshot_take(struct kwl_server *server);
void kwl_screenshot_close(struct kwl_server *server);
void kwl_screenshot_finish(void);
void kwl_compose_quiesce(struct kwl_server *server);
void kwl_compose_client_gone(struct kwl_server *server, struct kwl_client *client);
void kwl_compose_close(struct kwl_server *server);

/* The GPU's loss and return (gpu-lost.c). */
void kwl_gpu_lost(struct kwl_server *server, const char *site, VkResult result);
int kwl_gpu_lost_confirm(struct kwl_compose *compose);
int kwl_gpu_lost_check(struct kwl_server *server, const char *site, VkResult result);
int kwl_gpu_start_wait(struct kwl_server *server, int (*stopped)(void));
void kwl_gpu_release(struct kwl_server *server);
void kwl_gpu_tick(struct kwl_server *server, uint64_t now);
VkResult kwl_import_adopt(struct kwl_object *buffer, VkImage image, VkDeviceMemory memory, uint32_t width, uint32_t height, VkFormat format);
void kwl_import_destroy(struct kwl_object *buffer);
void kwl_import_destroy_with(struct kwl_compose *compose, struct kwl_object *buffer);
int kwl_retire_tick(struct kwl_server *server);
int kwl_retire_ready(struct kwl_server *server, uint64_t now);
uint64_t kwl_retire_due(const struct kwl_server *server);
void kwl_retire_init(struct kwl_server *server);
void kwl_retire_pace(struct kwl_server *server);
void kwl_retire_flush(struct kwl_server *server);
void kwl_import_set_alpha(struct kwl_object *buffer, uint32_t alpha);
int kwl_shm_upload(struct kwl_server *server);
void kwl_shm_image_destroy(struct kwl_server *server, struct kwl_object *surface);
void kwl_pool_put(struct kwl_pool *pool);
int kwl_shm_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
int kwl_shm_bind(struct kwl_object *shm);
void kwl_shm_guard_open(uint32_t width_most);
void kwl_cursor_default(struct kwl_server *server);
int kwl_cursor_client_shown(struct kwl_server *server);

/*
 * The cursor plane (cursor-plane.c, ws141-p014): whether it shows the
 * cursor now, its update at each pass, and how long the event loop may
 * sleep before a move held for the next refresh is presented (ws213-p001 C0).
 */
int kwl_cursor_plane_takes(struct kwl_server *server);
void kwl_cursor_plane_update(struct kwl_server *server);
void kwl_cursor_plane_hold(struct kwl_server *server);
void kwl_cursor_plane_forget(struct kwl_server *server);
int kwl_arrow_create(struct kwl_server *server);
int kwl_arrow_make(struct kwl_server *server, unsigned scale120, struct kwl_import **made);
int kwl_arrow_pixels(unsigned scale120, uint32_t *pixels, uint32_t capacity, uint32_t *width, uint32_t *height);
const struct kwl_import *kwl_cursor_scaled(struct kwl_server *server, const struct kwl_import *image, unsigned scale120);
void kwl_arrow_destroy(struct kwl_server *server);
struct kwl_object *kwl_top_window(struct kwl_server *server);
struct kwl_object *kwl_output_top_window(struct kwl_server *server, unsigned slot);
int kwl_glass_still(struct kwl_server *server);
int kwl_glass_hover_still(struct kwl_server *server);
int kwl_glass_body_damage(struct kwl_server *server, struct kwl_object *surface, int32_t *rect);
int kwl_glass_pointer_calm(struct kwl_server *server, int32_t x, int32_t y);
int kwl_glass_drag_measured(struct kwl_server *server);
void kwl_damage_pointer(struct kwl_server *server, int32_t old_x, int32_t old_y);
void kwl_hover_probe(struct kwl_server *server, int32_t x, int32_t y, int32_t width, int32_t height);
void kwl_hover_begin(struct kwl_server *server, int whole);
void kwl_hover_end(struct kwl_server *server);
int kwl_hover_unchanged(struct kwl_server *server);
int kwl_hover_damage(struct kwl_server *server);
void kwl_damage_rect(struct kwl_server *server, int32_t left, int32_t top, int32_t right, int32_t bottom);
void kwl_damage_commit(struct kwl_server *server, struct kwl_object *surface, struct kwl_object *previous);
void kwl_damage_rects_add(int32_t (*rects)[4], unsigned *count, const int32_t *rect);
unsigned kwl_damage_rects_cut(const float *quad, const float (*holes)[4], unsigned hole_count, int always, float (*pieces)[4]);
unsigned kwl_damage_rects_subtract(const float *quad, const float (*holes)[4], unsigned hole_count, float (*pieces)[4]);
void kwl_window_bounds(struct kwl_server *server, int32_t *width, int32_t *height);
void kwl_window_bounds_refresh(struct kwl_server *server);
int kwl_window_send_configure(struct kwl_object *surface);
int kwl_window_enter_fullscreen(struct kwl_object *surface);
int kwl_window_leave_fullscreen(struct kwl_object *surface);
void kwl_window_centre(struct kwl_server *server, struct kwl_object *surface);
int kwl_fence_ready(struct kwl_server *server, struct kwl_object *surface);
void kwl_compose_want_frame(struct kwl_server *server);
void kwl_compose_poll(struct kwl_server *server);
void kwl_compose_give_tasks(struct kwl_server *server);
void kwl_glass_glyphs_poll(struct kwl_server *server);
void kwl_glass_blur_take(struct kwl_server *server);
int kwl_glass_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_glass_motion(struct kwl_server *server);
void kwl_glass_gesture(struct kwl_server *server, uint32_t gesture, uint32_t phase, int32_t travel_um, int32_t speed);
int kwl_glass_apps_room(struct kwl_server *server, unsigned slot, int32_t *left, int32_t *right, int32_t *top);
void kwl_glass_switch_to(struct kwl_server *server, struct kwl_object *surface, const char *via);
int kwl_glass_unfullscreen_docks(struct kwl_server *server, struct kwl_object *surface);
void kwl_glass_activate(struct kwl_server *server, struct kwl_object *surface, const char *via);

/* The fullscreen window the system bar keeps away from, or NULL while it is drawn (shell.c; the glass look's and the plain look's bar both ask). */
struct kwl_object *kwl_glass_bar_cover(struct kwl_server *server);

/* The status icons a bar can draw (the flags of kwl_shell_status_icons). */
#define KWL_STATUS_ICON_IME		0x01U
#define KWL_STATUS_ICON_MEDIA		0x02U
#define KWL_STATUS_ICON_BLUETOOTH	0x04U
#define KWL_STATUS_ICON_NETWORK		0x08U
#define KWL_STATUS_ICON_VOLUME		0x10U
#define KWL_STATUS_ICON_BATTERY		0x20U
#define KWL_STATUS_ICON_ONLINE		0x40U
#define KWL_STATUS_ICON_RECORDING	0x80U
#define KWL_STATUS_ICON_ALL		0xffU

/* Draws the status icons the flags name, each at its x about a bar's top (shell.c; both looks' bars). */
void kwl_shell_status_icons(struct kwl_server *server, struct kwl_list *command, int32_t top, int32_t recording_x, int32_t ime_x, int32_t media_x, int32_t online_x, int32_t bluetooth_x, int32_t signal_x, int32_t volume_x, int32_t battery_x, unsigned flags, const float *ink);

/* Tells whether the battery shows plugged in or charging (shell.c). */
unsigned kwl_shell_battery_plugged(const struct kwl_server *server);

/* The desktop's appearance (theme.c, ws089-p017). */
int kwl_theme_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
int kwl_theme_bind(struct kwl_object *theme);
void kwl_theme_changed(struct kwl_server *server);

/*
 * The accent the user chose (theme.c, ws179-p001): a part of its colours
 * for a light or a dark ground with an opacity, as 0 to 1 RGBA, and the
 * drawing of shapes in it as they are (the dark appearance's mapping of
 * the colours left out, which would turn a grey accent or the ink over).
 */
#define KWL_ACCENT_FILL		0U
#define KWL_ACCENT_INK		1U
#define KWL_ACCENT_TEXT		2U
void kwl_accent_colour(const struct kwl_server *server, int dark_ground, unsigned part, float alpha, float *out);
unsigned kwl_accent_as_is(struct kwl_server *server);
void kwl_accent_done(struct kwl_server *server, unsigned previous);
int kwl_glass_open_docked(struct kwl_server *server, struct kwl_object *surface);
void kwl_glass_single_begin(struct kwl_server *server);
unsigned kwl_glass_covers(struct kwl_server *server);
void kwl_glass_open_wiseview(struct kwl_server *server, const char *via);

/* Closes Wiseview when it shows (for choosing a window to record). */
void kwl_glass_close_wiseview(struct kwl_server *server);

/* The applications' icons in the system bar and their previews (apps-bar.c, ws142-p004; the drawing is in glass.h). */
int kwl_apps_bar_motion(struct kwl_server *server);
int kwl_apps_bar_button(struct kwl_server *server, uint32_t button, uint32_t state_value);
int kwl_apps_bar_key(struct kwl_server *server, uint32_t key, uint32_t state_value);
void kwl_apps_bar_tick(struct kwl_server *server);

/* The application switcher (switcher-shell.c, ws142-p005; the drawing is in glass.h). */
int kwl_glass_switch_place(struct kwl_server *server, unsigned *placement);
int kwl_switch_on(struct kwl_server *server);
int kwl_switch_open(struct kwl_server *server, unsigned via);
void kwl_switch_step(struct kwl_server *server, int delta, const char *how);
void kwl_switch_commit(struct kwl_server *server, const char *how);
void kwl_switch_cancel(struct kwl_server *server, const char *why);
int kwl_switch_key(struct kwl_server *server, uint32_t key, uint32_t state);
int kwl_switch_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_switch_pad_swipe(struct kwl_server *server, unsigned direction);
int kwl_glass_pad_scroll(struct kwl_server *server, int32_t vertical, int32_t horizontal, int natural);
void kwl_power_dialog_open(struct kwl_server *server, const char *source);
int kwl_power_dialog_showing(struct kwl_server *server);
int kwl_power_dialog_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_power_dialog_key(struct kwl_server *server, uint32_t key, uint32_t state);
int kwl_power_dialog_motion(struct kwl_server *server);
int kwl_power_dialog_swipe(struct kwl_server *server, int down);
void kwl_power_dialog_tick(struct kwl_server *server);
void kwl_power_failed_notify(struct kwl_server *server, unsigned restart, int error);
void kwl_switch_tick(struct kwl_server *server);
void kwl_glass_place(struct kwl_server *server, struct kwl_object *surface, int32_t width, int32_t height, int32_t step);
void kwl_glass_space(struct kwl_server *server, int32_t *width, int32_t *height);
void kwl_glass_fit(struct kwl_server *server, int32_t width, int32_t height, int32_t *x, int32_t *y);
void kwl_glass_tick(struct kwl_server *server);
void kwl_glass_prefetch(struct kwl_server *server);
int kwl_glass_landscape(struct kwl_server *server);
const struct kl_backend_protocol_host *kwl_gpu_host(void);
struct kl_backend_resource *kwl_gpu_resource(struct kwl_object *object);
int kwl_glass_wallpaper_begin(struct kwl_server *server, const char *path);
int kwl_glass_wallpaper_poll(struct kwl_server *server, int *error);
void kwl_settings_open(struct kwl_server *server);
void kwl_settings_tick(struct kwl_server *server);
void kwl_settings_logout(struct kwl_server *server);
void kwl_settings_close(struct kwl_server *server);
int kwl_settings_kept(struct kwl_server *server, const char *name, int *number);
int kwl_settings_number(struct kwl_server *server, const char *name, int *number);
int kwl_settings_put(struct kwl_server *server, const char *name, const char *value);
int kwl_settings_global_visible(struct kwl_client *client, enum kwl_kind kind);
int kwl_settings_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
int kwl_settings_home(char *home, size_t size);
int kwl_system_bind(struct kwl_object *manager);
int kwl_system_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
void kwl_system_tick(struct kwl_server *server);

/* Whether a thread changes an account, waiting for the tool it started: the loop collects no child then. */
int kwl_system_account_running(void);

/* The sound's playback streams (audio-stream.c, WS191). */
int kwl_audio_offered(void);
int kwl_audio_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
void kwl_audio_tick(struct kwl_server *server);
void kwl_audio_object_gone(struct kwl_object *object);
void kwl_audio_close(struct kwl_server *server);
void kwl_system_power_changed(struct kwl_server *server);
void kwl_system_sharing_answer(struct kwl_server *server, int error);
void kwl_system_sharing_rdp_answer(struct kwl_server *server, int error);
int kwl_system_pin_answer(struct kwl_server *server, int error);
void kwl_system_key_info_answer(struct kwl_server *server, int error);
int kwl_system_key_replug(struct kwl_server *server);
void kwl_system_keys_changed(struct kwl_server *server);
void kwl_system_keys_cancel(struct kwl_server *server, const char *why);
void kwl_backend_keys_changed(void *data);
/* The session manager's word about the change of the PIN under way (system.c). */
void kwl_backend_session_change(void *data, const struct kl_backend_change_answer *answer);
int kwl_system_key_touch(struct kwl_server *server);
void kwl_system_enrolled_answer(struct kwl_server *server, int error);
void kwl_system_network_changed(struct kwl_server *server, unsigned changed);
int kwl_system_network_done(struct kwl_server *server, unsigned request, int error, const char *bar_ssid);
void kwl_system_network_free(struct kwl_server *server);
void kwl_system_session_free(struct kwl_server *server);
int kwl_system_bar_save_key(struct kwl_server *server, const char *ssid, const char *key);
void kwl_system_bar_saved(struct kwl_server *server);
void kwl_system_network_gone(struct kwl_object *object);
void kwl_system_close(struct kwl_server *server);
int kwl_sysmon_create(struct kwl_object *manager, const unsigned char *bytes, size_t size);
int kwl_sysmon_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
void kwl_sysmon_close(struct kwl_server *server);
int kwl_notify_create(struct kwl_object *manager, const unsigned char *bytes, size_t size);
int kwl_notify_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
int kwl_mail_create(struct kwl_object *manager, const unsigned char *bytes, size_t size);
int kwl_mail_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
void kwl_mail_settings_changed(struct kwl_server *server);
int kwl_phone_create(struct kwl_object *manager, const unsigned char *bytes, size_t size);
int kwl_phone_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
void kwl_phone_tick(struct kwl_server *server);
void kwl_phone_gone(struct kwl_object *object);
void kwl_phone_refresh(void);
void kwl_phone_close(struct kwl_server *server);
void kwl_printers_prepare(struct kwl_server *server);
int kwl_printers_available(void);
int kwl_printers_create(struct kwl_object *manager, const unsigned char *bytes, size_t size);
int kwl_printers_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
void kwl_printers_tick(struct kwl_server *server);

/* The system extension's displays and the panel's light (displays-shell.c, ws113-p005). */
int kwl_displays_create(struct kwl_object *manager, const unsigned char *bytes, size_t size);
int kwl_displays_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
void kwl_displays_tell(struct kwl_server *server);
/* A result held back while the output's move is not proven (displays-shell.c, BUG-266). */
void kwl_displays_move_settled(struct kwl_server *server, int failed);
void kwl_displays_object_gone(struct kwl_object *object);
void kwl_displays_resolution_answer(struct kwl_object *object, uint32_t request, int error);
void kwl_displays_written(struct kwl_server *server, uint64_t ticket, int error);
int kwl_displays_key(struct kwl_server *server, uint32_t key, uint32_t state);
void kwl_displays_tick(struct kwl_server *server);
void kwl_displays_light_done(struct kwl_server *server, unsigned percent, int error);

/* The system extension's computer (machine-shell.c, ws188-p002). */
int kwl_machine_create(struct kwl_object *manager, const unsigned char *bytes, size_t size);
int kwl_machine_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
void kwl_machine_tick(struct kwl_server *server);
void kwl_machine_gone(struct kwl_object *object);
void kwl_machine_close(struct kwl_server *server);

/* The system extension's Bluetooth, and the system bar's use of it (bluetooth-shell.c, ws143-p006). */
int kwl_bluetooth_create(struct kwl_object *manager, const unsigned char *bytes, size_t size);
int kwl_bluetooth_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
void kwl_bluetooth_tick(struct kwl_server *server);
void kwl_bluetooth_gone(struct kwl_object *object);
void kwl_bluetooth_close(struct kwl_server *server);
size_t kwl_bluetooth_view(struct kl_backend_bluetooth_state *state, struct kl_backend_bluetooth_device *devices, size_t capacity);
void kwl_bluetooth_bar_watch(unsigned on);
int kwl_bluetooth_bar_request(unsigned request, const char *address, unsigned type);
int kwl_bluetooth_bar_answer(int *error);
int kwl_bluetooth_answer(uint32_t id, unsigned yes);
int kwl_bluetooth_cancel(void);

/* The admin actions: the objects, the relay to the session manager and the dialog (admin-ask.c). */
int kwl_admin_create(struct kwl_object *manager, const unsigned char *bytes, size_t size);
int kwl_admin_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
void kwl_admin_tick(struct kwl_server *server);
void kwl_admin_gone(struct kwl_object *object);
void kwl_admin_client_gone(struct kwl_client *client);
void kwl_admin_answer(void *data, struct kl_backend_admin_answer *answer);
void kwl_admin_decide(struct kwl_server *server, unsigned allow, const char *via);
int kwl_admin_available(struct kwl_server *server);
int kwl_admin_ask_showing(void);
int kwl_admin_ask_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_admin_ask_key(struct kwl_server *server, uint32_t key, uint32_t state);
int kwl_admin_ask_motion(struct kwl_server *server);
int kwl_admin_ask_holds(struct kwl_server *server);
/* The screen's size or turning changes: the admin dialog, if it shows, lets go of what is held (admin-ask.c). */
void kwl_admin_ask_refit(void);
void kwl_admin_ask_power(struct kwl_server *server);

/* The security keys: the request objects, their progress and their dialog (key-ask-request.c, key-ask.c). */
int kwl_key_ask_bind(struct kwl_object *object);
int kwl_key_ask_object_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
int kwl_key_ask_available(struct kwl_server *server);
void kwl_key_ask_tick(struct kwl_server *server);
void kwl_key_ask_close(struct kwl_server *server, unsigned cause, const char *why);
void kwl_key_ask_gone(struct kwl_object *object);
/* The screen's size or turning changes: the security key dialog, if it shows, lays itself out again (key-ask-view.c). */
void kwl_key_view_refit(void);
void kwl_key_ask_client_gone(struct kwl_client *client);
void kwl_key_ask_keys_changed(struct kwl_server *server);
int kwl_key_ask_showing(void);
int kwl_key_ask_holds(struct kwl_server *server);
void kwl_key_ask_pressed(struct kwl_object *surface);
int kwl_key_ask_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_key_ask_motion(struct kwl_server *server);
int kwl_key_ask_key(struct kwl_server *server, uint32_t key, uint32_t state);

/* The system dialogs, which take every input: whether one shows, and whether it holds the input (system-dialog.c). */
int kwl_system_dialog_showing(void);
int kwl_system_dialog_holds(struct kwl_server *server);

/* What the log leaves out while a secret is typed (input-secret.c). */
int kwl_input_secret(struct kwl_server *server);
int kwl_input_unknown(struct kwl_server *server);
int kwl_place_unknown(struct kwl_server *server, int32_t x, int32_t y);
void kwl_count_frame(struct kwl_server *server);
uint64_t kwl_log_count(uint64_t count, uint64_t secret);
int kwl_log_quiet(struct kwl_server *server);
int kwl_log_frames(struct kwl_server *server);
int kwl_input_key_hidden(struct kwl_server *server, uint32_t key);
int kwl_pointer_hidden(struct kwl_server *server);

/* The pairing's window (bluetooth-ask.c, ws143-p006). */
void kwl_bluetooth_ask_take(struct kwl_server *server, const struct kl_backend_bluetooth_question *question);
void kwl_bluetooth_ask_tick(struct kwl_server *server, unsigned reachable);
int kwl_bluetooth_ask_showing(void);
int kwl_bluetooth_ask_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_bluetooth_ask_key(struct kwl_server *server, uint32_t key, uint32_t state);
int kwl_bluetooth_ask_motion(struct kwl_server *server);

/* Bluetooth in the system bar: the icon and its menu (bluetooth-bar.c, ws143-p006). */
int kwl_bluetooth_bar_width(void);
int kwl_bluetooth_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_bluetooth_key(struct kwl_server *server, uint32_t key, uint32_t state);
int kwl_bluetooth_motion(struct kwl_server *server);
int kwl_bluetooth_is_open(void);
int kwl_bluetooth_box(struct kwl_server *server, struct kwl_overlay_box *box);
void kwl_bluetooth_dismiss(struct kwl_server *server, const char *via);
unsigned kwl_bluetooth_open_output(void);
void kwl_bluetooth_panel_state(unsigned *usable, unsigned *on, char *text, size_t size);
void kwl_bluetooth_panel_switch(struct kwl_server *server);
void kwl_bluetooth_panel_open(struct kwl_server *server, unsigned slot);
void kwl_bluetooth_bar_tick(struct kwl_server *server);

/* The outputs of the plane, the windows and the pointer on them (heads.c, ws113-p007). */
unsigned kwl_outputs(struct kwl_server *server, struct kwl_plane_rect *outputs);
int kwl_output_rect(struct kwl_server *server, unsigned slot, struct kwl_plane_rect *rect);
unsigned kwl_output_at(struct kwl_server *server, int32_t x, int32_t y);
int32_t kwl_output_top(struct kwl_server *server, unsigned slot);
unsigned kwl_window_output(struct kwl_object *surface);
void kwl_window_to_output(struct kwl_server *server, struct kwl_object *window, unsigned slot, const char *why);
void kwl_window_set_output(struct kwl_server *server, struct kwl_object *window, unsigned slot, const char *why);
void kwl_pointer_absolute(struct kwl_server *server);
void kwl_output_geometry(struct kwl_server *server, struct kwl_cursor_geometry *geometry);
unsigned kwl_output_rotation(struct kwl_server *server, unsigned slot);
void kwl_output_absolute(struct kwl_server *server, unsigned slot, unsigned direct, const struct kwl_cursor_axis *across, const struct kwl_cursor_axis *down, int32_t *x, int32_t *y);

/* The outputs each surface's client was told it is on, wl_surface.enter and leave (surface-outputs.c, ws177-p001). */
void kwl_surface_outputs_sync(struct kwl_server *server);
void kwl_surface_outputs_bound(struct kwl_object *output);
void kwl_surface_outputs_gone(struct kwl_server *server, uint32_t head);
uint32_t kwl_notify_post_system(struct kwl_server *server, const char *title, const char *body, unsigned flags);
/* The desktop's bus's notifications, served for a session where the system has the bus (notify-shell.c, ws156-p006). */
int kwl_notify_bus_open(struct kwl_server *server);
uint32_t kwl_notify_post_as(struct kwl_server *server, const char *app, const char *title, const char *body, unsigned flags, const char *lock_text);
/* The application ID of a client's mapped window ("" when it has none; notify-shell.c, ws177-p026). */
const char *kwl_notify_app_id(const struct kwl_server *server, uint64_t client_number);
struct kwl_notify_model *kwl_notify_model(void);
/* The notifications' popup (notify-popup.c) and what it does to them (notify-shell.c), ws156-p003. */
void kwl_notify_hide_shown(struct kwl_server *server);
void kwl_notify_client_gone(struct kwl_client *client);
size_t kwl_notify_clear_log(struct kwl_server *server);
int kwl_notify_log_key(struct kwl_server *server, uint32_t key, uint32_t state);
int kwl_notify_dismiss_id(struct kwl_server *server, uint32_t id);
int kwl_notify_activate(struct kwl_server *server, uint32_t id);
uint32_t kwl_notify_system_post(struct kwl_server *server, const char *title, const char *body, unsigned flags, const char *command);
uint32_t kwl_notify_app_post(struct kwl_server *server, const char *app, const char *title, const char *body, const char *command, const char *lock_text);
void kwl_notify_system_activated(struct kwl_server *server, uint32_t id);
void kwl_notify_client_stuck(struct kwl_client *client);
void kwl_notify_battery(struct kwl_server *server);
void kwl_notify_popup_tick(struct kwl_server *server);
int kwl_notify_popup_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_notify_popup_showing(void);
float kwl_home_progress(struct kwl_server *server);
/* Draws a layer's stale picture again in a quiet moment (layer-cache.c, ws211-p002): 1 in flight, 0 none, -errno. */
int kwl_layers_tick(struct kwl_server *server);
int kwl_home_settled(struct kwl_server *server);
void kwl_home_layer(struct kwl_server *server, float progress, float *x, float *y, float *scale, float *opacity);
void kwl_home_pad(struct kwl_server *server, uint32_t phase, int32_t travel_um, int32_t speed);
int kwl_home_edge_press(struct kwl_server *server);
int kwl_home_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_home_motion(struct kwl_server *server);
int kwl_home_key(struct kwl_server *server, uint32_t key, uint32_t state);
int kwl_home_field_state(struct kwl_server *server, char *text, size_t size, int32_t *cursor, int32_t *anchor, int32_t *rectangle);
void kwl_home_field_input(struct kwl_server *server, const char *preedit, int32_t begin, int32_t end, const char *commit, uint32_t before);
void kwl_home_tick(struct kwl_server *server);
int kwl_home_axis(struct kwl_server *server, int32_t vertical, int32_t horizontal);
int kwl_home_launched(struct kwl_server *server, int32_t *rect);
int kwl_home_app_named(struct kwl_server *server, const char *path, char *name, size_t size);
void kwl_home_dismiss(struct kwl_server *server, const char *via);
void kwl_home_toggle(struct kwl_server *server, const char *via);
/* Draws App Home for the plain look: an opaque ground and the content, with no animation, floor, shadow, spotlight or reflection (home.c). */
void kwl_home_draw_plain(struct kwl_server *server, struct kwl_list *command);
/* Tells whether App Home shows on the plain look: the bar's band kept and ready, the session in window mode, no login, lock or dark screen, and Home open or opening (plain-bar.c). */
int kwl_plain_home_shown(struct kwl_server *server);
/*
 * The plain look's input and status glue (plain-shell.c): where a pointer button, a motion and a key go while the bar, App Home and the status
 * popups are the compositor's.  Each returns 1 when the event was taken.
 */
int kwl_plain_shell_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_plain_shell_motion(struct kwl_server *server);
int kwl_plain_shell_key(struct kwl_server *server, uint32_t time, uint32_t key, uint32_t state);
/* Draws the open status popups over the windows (plain-shell.c). */
void kwl_plain_shell_draw_popups(struct kwl_server *server, struct kwl_list *command);
/* Keeps the status icons and the popups current from the scheduler's tick (plain-shell.c). */
void kwl_plain_shell_tick(struct kwl_server *server);
/* Tells whether a status popup or the pairing question is open (plain-shell.c). */
int kwl_plain_shell_popup_open(void);
/* The programs the compositor starts, on the file I/O thread (spawn.c): then hears the process ID, or 0 and the errno. */
typedef void kwl_spawn_fn(struct kwl_server *server, pid_t pid, int error, void *context);
int kwl_spawn(struct kwl_server *server, const char *command, kwl_spawn_fn *then, void *context);
int kwl_spawn_lent(struct kwl_server *server, const char *path, const char *argument, const char *variable, int descriptor, kwl_spawn_fn *then, void *context);
/* As kwl_spawn_lent with WAYLAND_SOCKET, and the programs it starts find the compositor too. */
int kwl_spawn_connected(struct kwl_server *server, const char *path, const char *argument, int descriptor, kwl_spawn_fn *then, void *context);

/* The top-right corner's swipe that brings Notes (corner.c; the drawing is in glass.h). */
int kwl_corner_contact_begin(struct kwl_server *server, enum kwl_contact_source source, int32_t x, int32_t y, uint32_t time);
int kwl_corner_contact_move(struct kwl_server *server, int32_t x, int32_t y, uint32_t time);
int kwl_corner_contact_end(struct kwl_server *server, int32_t x, int32_t y, uint32_t time);
int kwl_corner_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_corner_motion(struct kwl_server *server);
void kwl_corner_tick(struct kwl_server *server);
int kwl_corner_showing(void);

/*
 * The on-screen keyboard (keyboard.c, ws102; the drawing is in glass.h):
 * its bottom corners' swipe, its panel, and the side of the square in each
 * bottom corner where the swipe starts.
 */
#define KWL_KEYBOARD_ZONE	28
int kwl_keyboard_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_keyboard_motion(struct kwl_server *server);
void kwl_keyboard_tick(struct kwl_server *server);
void kwl_keyboard_hand_take(struct kwl_server *server);
void kwl_keyboard_hand_stop(void);
void kwl_keyboard_surface_commit(struct kwl_object *surface);
void kwl_keyboard_client_told(struct kwl_client *client);
int kwl_keyboard_showing(void);
int kwl_keyboard_at(int32_t x, int32_t y);
void kwl_keyboard_close(struct kwl_server *server, const char *reason);
void kwl_keyboard_reserved(int32_t *right, int32_t *bottom);
void kwl_keyboard_reserved_now(int32_t *right, int32_t *bottom);
/* A window hung under its parent's title bar (sheet.c, ws090-p014). */
struct kwl_object *kwl_sheet_parent(const struct kwl_object *surface);
struct kwl_object *kwl_sheet_of(const struct kwl_object *parent);
void kwl_sheet_set_parent(struct kwl_object *surface, struct kwl_object *parent);
void kwl_sheet_surface_gone(struct kwl_object *surface);
int kwl_keyboard_touch_down(struct kwl_server *server, uint32_t id, int32_t x, int32_t y, uint32_t time);
int kwl_keyboard_touch_motion(struct kwl_server *server, uint32_t id, int32_t x, int32_t y, uint32_t time);
int kwl_keyboard_touch_up(struct kwl_server *server, uint32_t id, int32_t x, int32_t y, uint32_t time);
void kwl_keyboard_touch_cancel(struct kwl_server *server, uint32_t id);
void kwl_keyboard_inset_notify(struct kwl_server *server, const int32_t *panel);
void kwl_keyboard_predictions(struct kwl_server *server, uint32_t serial, const char *list);
/*
 * The flick panel's reading shown as its own preedit (ws102-p026): a key of
 * the keyboard (kwl_seat_key) and a change of the focus (kwl_ime_focus)
 * commit it where it was typed; a text input that goes takes it with it.
 */
struct kwl_text_input;
int kwl_keyboard_key_typed(struct kwl_server *server, uint32_t key, uint32_t state);
void kwl_keyboard_focus_leaving(struct kwl_server *server);
void kwl_keyboard_text_input_gone(struct kwl_server *server, struct kwl_text_input *input);

/* The editing operations and the previous and next application, for the keyboard's tool face (edit.c, ws102-p017, p026). */
int kwl_edit_action(struct kwl_server *server, unsigned action);
int kwl_edit_state(struct kwl_server *server, uint32_t *enabled);
int kwl_focus_previous(struct kwl_server *server);
int kwl_focus_next(struct kwl_server *server);

/*
 * The clipboard's history (clipboard.c, ws102-p018): the last
 * KWL_CLIPBOARD_HISTORY selections' text, newest first, in memory only, for
 * the keyboard's history tab; an item is pasted by making it the
 * selection and sending the paste operation.  The lock screen and Log Out
 * empty it.
 */
#define KWL_CLIPBOARD_HISTORY		10U
#define KWL_CLIPBOARD_TEXT_MAX		(64U * 1024U)
unsigned kwl_clipboard_history_count(struct kwl_server *server);
const char *kwl_clipboard_history_get(struct kwl_server *server, unsigned index, size_t *length);
int kwl_clipboard_history_paste(struct kwl_server *server, unsigned index);
void kwl_clipboard_history_clear(struct kwl_server *server, const char *reason);

/* The edge gestures over a fullscreen window, whether the input is theirs, and whether one shows something (shell.c). */
int kwl_glass_fullscreen_input(struct kwl_server *server);
int kwl_glass_edge_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_glass_edge_motion(struct kwl_server *server);
int kwl_glass_overlay(struct kwl_server *server);
struct kwl_object *kwl_glass_corner_window(struct kwl_server *server, enum kwl_contact_source source, int32_t x, int32_t y);
int kwl_glass_give_press(struct kwl_server *server, const struct kwl_object *window, enum kwl_contact_source source, int32_t x, int32_t y, int lifted);
struct kwl_object *kwl_glass_title_at(struct kwl_server *server, int32_t x, int32_t y);
void kwl_glass_lower(struct kwl_server *server, struct kwl_object *surface, const char *via);
void kwl_glass_mapped(struct kwl_server *server, struct kwl_object *surface);
void kwl_glass_forget(struct kwl_server *server, struct kwl_object *surface);
struct kwl_arrange_rect;
void kwl_glass_desktops_pill(struct kwl_server *server, unsigned slot, int32_t *x, int32_t *top, int32_t *width);
int kwl_glass_bar_control_at(struct kwl_server *server, int32_t x, int32_t y);
void kwl_glass_work_area(struct kwl_server *server, unsigned slot, struct kwl_arrange_rect *area);
void kwl_glass_leave_quiet(struct kwl_server *server, unsigned slot, const char *via);
void kwl_glass_place_body(struct kwl_server *server, struct kwl_object *surface, int32_t x, int32_t y, int32_t width, int32_t height);
void kwl_glass_body(struct kwl_server *server, const struct kwl_object *surface, int32_t body[4]);
void kwl_glass_dock_window(struct kwl_server *server, struct kwl_object *surface, const char *via);
int kwl_arrange_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_arrange_key(struct kwl_server *server, uint32_t key, uint32_t state);
int kwl_arrange_motion(struct kwl_server *server);
int kwl_arrange_move_start(struct kwl_server *server, struct kwl_object *surface, int32_t x, int32_t y);
int kwl_arrange_move_end(struct kwl_server *server);
int kwl_arrange_glide(struct kwl_server *server, const struct kwl_object *surface, int32_t body[4]);
void kwl_arrange_tick(struct kwl_server *server);
void kwl_arrange_forget(struct kwl_server *server, struct kwl_object *surface);
void kwl_arrange_end_all(struct kwl_server *server, unsigned output, const char *reason);
void kwl_arrange_mapped(struct kwl_server *server, struct kwl_object *surface);
void kwl_arrange_moved(struct kwl_server *server, struct kwl_object *surface, unsigned from);
void kwl_arrange_output_resized(struct kwl_server *server, unsigned output);
int kwl_arrange_bar_press(struct kwl_server *server, uint32_t button, uint32_t state);
void kwl_arrange_swap_cancel(struct kwl_server *server, const char *reason);
int kwl_arrange_key_swap(struct kwl_server *server, struct kwl_object *surface, uint32_t key, uint32_t state, int super);
int kwl_arrange_swapping(void);
int kwl_half_key(struct kwl_server *server, uint32_t key, uint32_t state);
void kwl_glass_settled_size(const struct kwl_server *server, const struct kwl_object *surface, uint32_t *width, uint32_t *height);
int kwl_half_place(struct kwl_server *server, struct kwl_object *surface, unsigned side, unsigned slot, const char *via);
int kwl_half_drag(struct kwl_server *server, struct kwl_object *surface);
void kwl_half_output_resized(struct kwl_server *server, unsigned slot);
void kwl_glass_glide(struct kwl_server *server, struct kwl_object *surface, const int32_t from[4]);
void kwl_half_follow(struct kwl_server *server);
int kwl_half_release(struct kwl_server *server, struct kwl_object *surface);
int kwl_half_hint(struct kwl_server *server, struct kwl_arrange_rect *frame);
void kwl_glass_committed(struct kwl_server *server, struct kwl_object *surface);
int kwl_glass_key(struct kwl_server *server, uint32_t key, uint32_t state);

/* The network's icon in the system bar and its menu (network.c, ws035-p013; the drawing is in glass.h). */
void kwl_network_tick(struct kwl_server *server);
int kwl_network_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_network_key(struct kwl_server *server, uint32_t key, uint32_t state);
int kwl_network_motion(struct kwl_server *server);
int kwl_network_is_open(void);
int kwl_network_secret(void);
int kwl_network_box(struct kwl_server *server, struct kwl_overlay_box *box);
struct kl_backend_network *kwl_network_watch(void);
void kwl_network_close(void);
void kwl_network_state(struct kl_backend_network_state *state);
size_t kwl_network_scan(struct kl_backend_network_ap *aps, size_t capacity);
void kwl_network_key_failed(struct kwl_server *server, const char *ssid, int error);

/* The error value of kwl_network_key_failed for a store that could not be written; it is no errno value (those are positive). */
#define KWL_NETWORK_STORE_FAILED	(-1000)
void kwl_network_saved(struct kwl_server *server, char (*ssids)[KL_BACKEND_NETWORK_SSID_MAX], size_t count);
void kwl_network_details(struct kwl_server *server, const struct kl_backend_network_link *links, size_t link_count, const char (*dns)[KL_BACKEND_NETWORK_ADDRESS_MAX], size_t dns_count);
void kwl_network_scan_hold(unsigned on);
struct kwl_plain_bar;
struct kl_backend_online_account;

/* Specification of one online synchronization daemon supervised by online-daemons.c. */
struct kwl_online_daemon_spec {
	unsigned use;
	const char *kind;
	const char *program;
	const char *key;
	unsigned lent;		/* 1: started on a connection of its own, which tells it from others */
};

/* The notice that an online account has to be signed in to again (accounts.c). */
void kwl_accounts_tick(struct kwl_server *server);
void kwl_accounts_close(void);

/* Launching and watching the online synchronization daemons (online-daemons.c). */
void kwl_online_daemons_set_specs(const struct kwl_online_daemon_spec *specs, size_t count);
void kwl_online_daemons_accounts(struct kwl_server *server, const struct kl_backend_online_account *list, size_t count);
int kwl_online_daemons_has_use(unsigned use);
size_t kwl_online_daemons_get_accounts(struct kl_backend_online_account *list, size_t capacity);
void kwl_online_daemons_kick(struct kwl_server *server, unsigned use);
int kwl_online_daemon_client(const struct kwl_client *client, unsigned use);	/* 1: the running daemon of this use has this connection */
void kwl_online_daemons_tick(struct kwl_server *server);
int kwl_online_daemons_child_ended(struct kwl_server *server, long child, int status);
void kwl_online_daemons_close(struct kwl_server *server);
void kwl_volume_tick(struct kwl_server *server);
void kwl_volume_keep(struct kwl_server *server, const char *why);
void kwl_volume_close(struct kwl_server *server);
void kwl_volume_report(unsigned *restored, unsigned *available, unsigned *value, unsigned *muted);
int kwl_volume_request(struct kwl_server *server, unsigned value, unsigned muted);
int kwl_volume_request_channels(struct kwl_server *server, unsigned left, unsigned right, unsigned muted);
int kwl_volume_request_route(struct kwl_server *server, uint32_t output_id, uint32_t input_id);
int kwl_volume_request_format(struct kwl_server *server, uint32_t format, uint32_t channels, uint32_t rate);
int kwl_volume_feedback(void);
void kwl_volume_audio_state(struct kl_backend_audio_state *state);
size_t kwl_volume_audio_endpoints(struct kl_backend_audio_endpoint *endpoints, size_t capacity);
size_t kwl_volume_audio_formats(struct kl_backend_audio_format *formats, size_t capacity);
int kwl_volume_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_volume_key(struct kwl_server *server, uint32_t key, uint32_t state);
int kwl_volume_media_key(struct kwl_server *server, uint32_t key, uint32_t state);
int kwl_volume_motion(struct kwl_server *server);
int kwl_volume_axis(struct kwl_server *server, int32_t vertical, int32_t horizontal);
int kwl_volume_is_open(void);
int kwl_volume_box(struct kwl_server *server, struct kwl_overlay_box *box);
void kwl_volume_dismiss(struct kwl_server *server, const char *via);
unsigned kwl_volume_open_output(void);
void kwl_volume_panel_state(unsigned *value, unsigned *muted, int *sound);
void kwl_volume_panel_slide(struct kwl_server *server, unsigned value, unsigned final);
void kwl_volume_panel_mute(struct kwl_server *server);
void kwl_volume_panel_open(struct kwl_server *server, unsigned slot);
int kwl_volume_output_name(char *text, size_t size);	/* ENOENT without a chosen output */
void kwl_network_panel_state(unsigned *usable, unsigned *on, char *text, size_t size);
void kwl_network_panel_switch(struct kwl_server *server);
void kwl_network_panel_open(struct kwl_server *server, unsigned slot);
void kwl_network_tile_words(char *text, size_t size);	/* the network's state without the words round its name */
void kwl_network_dismiss(struct kwl_server *server, const char *via);
unsigned kwl_network_open_output(void);

/* The status pill's control panel (status-panel.c, WS192; its drawing is in glass.h). */
enum kwl_bar_popup {
	KWL_BAR_POPUP_NONE = 0,
	KWL_BAR_POPUP_STATUS,
	KWL_BAR_POPUP_VOLUME,
	KWL_BAR_POPUP_NETWORK,
	KWL_BAR_POPUP_BLUETOOTH,
	KWL_BAR_POPUP_ARRANGE,
	KWL_BAR_POPUP_NOTIFY_LOG,
	KWL_BAR_POPUP_POWER,
	KWL_BAR_POPUP_CLOUD,
	KWL_BAR_POPUP_RECORD
};

void kwl_status_panel_place(struct kwl_server *server, unsigned slot, int32_t x, int32_t top, int32_t width, int32_t right);
int kwl_status_panel_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_status_panel_motion(struct kwl_server *server);
int kwl_status_panel_key(struct kwl_server *server, uint32_t key, uint32_t state);
int kwl_status_panel_is_open(void);
int kwl_status_panel_box(struct kwl_server *server, struct kwl_overlay_box *box);
void kwl_status_panel_dismiss(struct kwl_server *server, const char *via);
unsigned kwl_status_panel_open_output(void);
void kwl_status_panel_open(struct kwl_server *server, unsigned slot);
int kwl_status_panel_axis(struct kwl_server *server, int32_t vertical, int32_t horizontal, int32_t vertical_fixed, int32_t horizontal_fixed, uint32_t source);	/* 1 when the popup took it */

/* The marks of the running recordings (the bits of kwl_recording_bar_state). */
#define KWL_RECORDING_MICROPHONE	1U
#define KWL_RECORDING_SOUND		2U

/* The status's recording marks (recording-bar.c): kwl_recording_bar_width counts the slots they take, 0, 1 or 2. */
void kwl_recording_bar_tick(struct kwl_server *server, uint64_t now);
int kwl_recording_bar_width(void);
void kwl_recording_bar_draw(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t top);
unsigned kwl_recording_bar_state(void);

/* The two marks alone, about a centre (recording-bar.c): the sound's red dot and the microphone's picture. */
void kwl_record_draw_dot(struct kwl_server *server, struct kwl_list *command, float centre, float middle);
void kwl_record_draw_microphone(struct kwl_server *server, struct kwl_list *command, float centre, float middle);

/*
 * The screen recording's mark left of those (recording-bar.c): a red dot and
 * the file's length, kwl_record_mark_width 0 while it does not show.  A press
 * on it stops the recording.
 */
int kwl_record_mark_width(void);
void kwl_record_mark_draw(struct kwl_server *server, struct kwl_list *command, unsigned slot, int32_t x, int32_t top, const float *ink);
int kwl_record_mark_button(struct kwl_server *server, uint32_t button, uint32_t state);

/* Cloud Storage bar icon and status panel state (online-bar.c). */
void kwl_online_bar_set_program(const char *path);
int kwl_online_bar_width(struct kwl_server *server);
void kwl_online_bar_tick(struct kwl_server *server);
void kwl_online_bar_draw_icon(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t top, const float *ink);
void kwl_online_bar_panel_state(unsigned *usable, unsigned *on, unsigned *alert, char *text, size_t size);
void kwl_online_bar_panel_switch(struct kwl_server *server);
void kwl_online_bar_panel_open(struct kwl_server *server, unsigned slot);
void kwl_online_bar_close(void);
struct kl_backend_online_status_watch *kwl_online_bar_watch(void);
int kwl_online_bar_icon_place(unsigned slot, int32_t *x, int32_t *top, int32_t *width);
unsigned kwl_online_bar_shown_busy(void);	/* 1: the sync has gone on long enough to be shown */
void kwl_online_bar_panel_brief(char *text, size_t size);	/* the row's shorter text, empty when it has none */

/* The words of the cloud work under way (cloud-words.c), as the row and the popup say it. */
struct kl_backend_online_work;
enum kwl_cloud_way {
	KWL_CLOUD_WAY_UP,
	KWL_CLOUD_WAY_DOWN,
	KWL_CLOUD_WAY_BOTH
};
void kwl_cloud_number(int64_t number, char *text, size_t size);	/* a comma between each three digits */
void kwl_cloud_way_words(const struct kl_backend_online_work *work, unsigned way, unsigned brief, char *text, size_t size);
void kwl_cloud_list_words(const struct kl_backend_online_work *work, unsigned brief, char *text, size_t size);	/* brief: as the status panel's row says it */

/*
 * The second level of Cloud Storage (cloud-bar.c): what a place of its popup
 * does, and one such place as last laid out, which a press acts on.  A file
 * is named by its account and key; path is a folder a place opens.
 */
enum kwl_cloud_action {
	KWL_CLOUD_SWITCH = 1,
	KWL_CLOUD_SIGN_IN,
	KWL_CLOUD_AGAIN_ALL,
	KWL_CLOUD_AGAIN,
	KWL_CLOUD_RENAME,
	KWL_CLOUD_DETAIL,
	KWL_CLOUD_MORE,
	KWL_CLOUD_OPEN_FOLDER,
	KWL_CLOUD_SETTINGS,
	KWL_CLOUD_START,
	KWL_CLOUD_BACK,
	KWL_CLOUD_COPY,
	KWL_CLOUD_MOVE,
	KWL_CLOUD_DISCARD,
	KWL_CLOUD_CONFIRM_DISCARD,
	KWL_CLOUD_CANCEL,
	KWL_CLOUD_CHANGE
};

struct kwl_cloud_hit {
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t height;
	unsigned action;
	unsigned focusable;
	char account[33];
	char key[65];
	char path[256];
};

void kwl_cloud_open(struct kwl_server *server, unsigned slot);
int kwl_cloud_is_open(void);
unsigned kwl_cloud_open_output(void);
void kwl_cloud_dismiss(struct kwl_server *server, const char *via);
int kwl_cloud_box(struct kwl_server *server, struct kwl_overlay_box *box);
int kwl_cloud_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_cloud_key(struct kwl_server *server, uint32_t key, uint32_t state);
int kwl_cloud_motion(struct kwl_server *server);
void kwl_cloud_bar_changed(struct kwl_server *server, unsigned changed);
void kwl_cloud_bar_tick(struct kwl_server *server);
unsigned kwl_cloud_hit_count(void);
int kwl_cloud_hit_get(unsigned index, struct kwl_cloud_hit *hit);
void kwl_power_menu_init(struct kwl_server *server);
void kwl_power_menu_tick(struct kwl_server *server);
void kwl_power_menu_source_changed(struct kwl_server *server, unsigned source);
const char *kwl_power_menu_strategy_label(void);
void kwl_power_menu_open(struct kwl_server *server, unsigned slot);
void kwl_power_menu_dismiss(struct kwl_server *server, const char *via);
void kwl_power_menu_close(void);
int kwl_power_menu_is_open(void);
int kwl_power_menu_box(struct kwl_server *server, struct kwl_overlay_box *box);
unsigned kwl_power_menu_open_output(void);
int kwl_power_menu_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_power_menu_key(struct kwl_server *server, uint32_t key, uint32_t state);
int kwl_power_menu_motion(struct kwl_server *server);
void kwl_arrange_menu_dismiss(struct kwl_server *server, const char *via);
unsigned kwl_arrange_menu_open_output(void);
void kwl_notify_log_dismiss(struct kwl_server *server, const char *via);
void kwl_bar_popups_dismiss(struct kwl_server *server, unsigned keep, const char *via);
unsigned kwl_bar_popups_open(void);
void kwl_bar_popups_dismiss_output(struct kwl_server *server, unsigned slot, const char *via);
int kwl_bar_popups_bar_press(struct kwl_server *server, uint32_t button, uint32_t state);
void kwl_bar_popups_esc_suppress(void);
int kwl_bar_popups_take_esc_release(uint32_t key, uint32_t state);

/* What a toplevel asks the glass look's shell to do (xdg_toplevel requests, ws035-p076). */
#define KWL_TOPLEVEL_MOVE		1
#define KWL_TOPLEVEL_MAXIMIZE		2
#define KWL_TOPLEVEL_UNMAXIMIZE		3
#define KWL_TOPLEVEL_MINIMIZE		4
void kwl_glass_toplevel_request(struct kwl_server *server, struct kwl_object *surface, int request);
void kwl_glass_toplevel_move_end(struct kwl_server *server, struct kwl_object *surface);
uint32_t kwl_next_serial(struct kwl_server *server);
int kwl_selection_serial_valid(const struct kwl_server *server, uint32_t last_serial, uint32_t serial);
int kwl_seat_bind(struct kwl_object *seat);
int kwl_seat_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
void kwl_seat_focus(struct kwl_server *server);
void kwl_seat_surface_gone(struct kwl_object *surface);
void kwl_seat_capabilities(struct kwl_server *server);
void kwl_seat_repeat_changed(struct kwl_server *server);
void kwl_seat_keymap_changed(struct kwl_server *server);
void kwl_seat_motion(struct kwl_server *server, uint32_t time);
int kwl_seat_motion_shell(struct kwl_server *server, uint32_t time);
void kwl_seat_motion_deliver(struct kwl_server *server, uint32_t time);
void kwl_seat_button(struct kwl_server *server, uint32_t time, uint32_t button, uint32_t state);
int kwl_seat_button_shell(struct kwl_server *server, uint32_t time, uint32_t button, uint32_t state);
void kwl_seat_button_deliver(struct kwl_server *server, uint32_t time, uint32_t button, uint32_t state);
void kwl_seat_axis(struct kwl_server *server, uint32_t time, int32_t vertical, int32_t horizontal);
void kwl_seat_axis_finger(struct kwl_server *server, uint32_t time, int32_t vertical, int32_t horizontal, int32_t vertical_fixed, int32_t horizontal_fixed);
void kwl_seat_axis_rest(struct kwl_server *server, uint32_t time);
void kwl_seat_axis_stop(struct kwl_server *server, uint32_t time);
void kwl_seat_frame(struct kwl_server *server);
void kwl_seat_grabs_end(struct kwl_server *server);
void kwl_input_key(struct kwl_server *server, uint32_t time, uint32_t key, int32_t value);
void kwl_seat_key(struct kwl_server *server, uint32_t time, uint32_t key, uint32_t state);
void kwl_seat_key_deliver(struct kwl_server *server, uint32_t time, uint32_t key, uint32_t state);
void kwl_seat_modifiers(struct kwl_server *server);
/* The operating system through libkeiland-backend (os.c, ws131-p008; the display's two in compose.h). */
struct pollfd;
int kwl_os_open(struct kwl_server *server);
void kwl_os_close(struct kwl_server *server);
size_t kwl_os_poll_count(const struct kwl_server *server);
void kwl_os_poll_fill(struct kwl_server *server, struct pollfd *descriptors);
void kwl_os_poll_done(struct kwl_server *server, const struct pollfd *descriptors);
void kwl_input_scan(struct kwl_server *server);
/*
 * The keys of the file I/O thread's jobs of which only the latest given
 * is worth running (io.c): a newer one replaces one not started yet.
 */
#define KWL_IO_KEY_DISPLAYS	1U
#define KWL_IO_KEY_LANGUAGE	2U
#define KWL_IO_KEY_MONITOR	3U

void kwl_io_start(struct kwl_server *server);
void kwl_io_take(struct kwl_server *server);
void kwl_io_stop(struct kwl_server *server);
int kwl_io_input_find(struct kwl_server *server);
int kwl_io_file_submit(struct kwl_server *server, struct kwl_lane_job *job, const struct kwl_lane_ops *ops, uint64_t key);
int kwl_io_device_submit(struct kwl_server *server, struct kwl_lane_job *job, const struct kwl_lane_ops *ops, uint64_t key);

/*
 * The built-in panel's backlight, opened, read and set on the display
 * thread (display-thread.c); server->backlight_state says whether it is
 * not asked for yet, being opened, open, or not there.
 */
#define KWL_BACKLIGHT_UNKNOWN	0U
#define KWL_BACKLIGHT_OPENING	1U
#define KWL_BACKLIGHT_OPEN	2U
#define KWL_BACKLIGHT_NONE	3U
void kwl_backlight_start(struct kwl_server *server);
int kwl_backlight_get(struct kwl_server *server, unsigned *percent);
int kwl_backlight_set(struct kwl_server *server, unsigned percent);
void kwl_backlight_close(struct kwl_server *server);
void kwl_io_file_finish(struct kwl_server *server);
void kwl_io_input_close(struct kwl_server *server, int descriptor);
int kwl_input_probe(struct kwl_server *server, int descriptor, const char *path, const struct kl_backend_input_caps *capabilities);
int kwl_input_alt_held(const struct kwl_server *server);
int kwl_input_attach(struct kwl_server *server, int descriptor, const char *path, unsigned pointer, unsigned keyboard, unsigned letters, unsigned direct, const struct input_absinfo *x, const struct input_absinfo *y);
int kwl_wake_open(struct kwl_server *server);
void kwl_wake_close(struct kwl_server *server);
int kwl_threads_prepare(struct kwl_server *server);
int kwl_input_threads_start(struct kwl_server *server);
void kwl_input_threads_stop(struct kwl_server *server);
void kwl_input_drain(struct kwl_server *server);
void kwl_input_sync(struct kwl_server *server);
void kwl_input_geometry(struct kwl_server *server);
void kwl_input_rotated(struct kwl_server *server);
void kwl_input_touchpads_changed(struct kwl_server *server);
int kwl_input_pause(struct kwl_server *server, struct kwl_input_device *device);
int kwl_input_resume(struct kwl_server *server, struct kwl_input_device *device, int descriptor);
uint64_t kwl_input_detach_all(struct kwl_server *server);
void kwl_input_attach_all(struct kwl_server *server);
int kwl_input_forget(struct kwl_server *server, struct kwl_input_device *device);
void kwl_input_answer(struct kwl_server *server);
int kwl_input_detached_through(struct kwl_server *server, uint64_t sequence);
void kwl_pointer_warp(struct kwl_server *server, const struct kwl_plane_rect *outputs, kwl_cursor_box_move_fn *move, const void *context);
void kwl_pointer_warp_to(struct kwl_server *server, int32_t x, int32_t y);
void kwl_input_cleanup(struct kwl_server *server);

/* The metadata library delegates persistence to the mediastorage CLI. */
int kwl_media_library_create(struct kwl_object *manager, const unsigned char *bytes, size_t size);
int kwl_media_library_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
void kwl_media_library_tick(struct kwl_server *server);
void kwl_media_library_gone(struct kwl_object *object);
int kwl_media_library_child(int64_t child, int status);
void kwl_media_library_close(void);

#endif
