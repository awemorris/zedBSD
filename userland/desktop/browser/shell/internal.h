/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of the shell that speak to the desktop and to Vulkan: the window
 * (window.c, a window of libkeiland's application), the names of its keys for
 * the view (keys.c) and the presenter that shows the view's frames in it
 * (present.c).  The host build leaves the whole directory out.
 */

#ifndef KEILAND_BROWSER_SHELL_INTERNAL_H
#define KEILAND_BROWSER_SHELL_INTERNAL_H

#include <vulkan/vulkan.h>

#include "shell/about.h"
#include "shell/downloads-rule.h"
#include "shell/shell.h"
#include "shell/touch.h"
#include "shell/unresponsive.h"

#include <keiland/keiland.h>

/* The code of the event the view's wake posts to the application (KL_APP_POST): the view has work. */
#define SHELL_POST_VIEW		1U

/* The code of the diagnostic clock's tick (KL_APP_POST, latency.c): how long the window's thread took to take it. */
#define SHELL_POST_TICK		2U

/* The code of the event a security key's operation posts to the application (KL_APP_POST): it may have ended. */
#define SHELL_POST_KEY		3U

/* How many reads of the clipboard a window has under way at once: a view asks for one of the person's and one of its scripts' at a time, and one it gives up is let go before the next. */
#define SHELL_CLIPBOARD_READS	4U

/* How many types a read asks the clipboard for at most: the ones the engine takes (clipboard.c's table). */
#define SHELL_CLIPBOARD_TYPES	4U

/* How many requests for a security key a window has at once: as many as libkeiland takes. */
#define SHELL_KEYS_MAX		KL_SECURITY_KEY_OPERATIONS_MAX

/*
 * The code of the window's input (KL_WINDOW_POST) by which the drawing
 * thread asks the window's thread to acknowledge the configure it is about
 * to show a frame of (render.c); its data is NULL.
 */
#define SHELL_POST_ACK		0x4F474D32U

/*
 * The code of the window's input (KL_WINDOW_POST) that brings the URLs a
 * later start of the program hands over (Windows' single start): its data
 * is the URLs in UTF-8, each ended by a NUL, the list by an empty one,
 * for the program to free.
 */
#define SHELL_POST_OPEN		0x4F474D31U

/* How many inputs wait for the main loop at most. */
#define SHELL_WINDOW_EVENTS	256U

/* How many touch inputs wait for the main loop at most. */
#define SHELL_WINDOW_TOUCHES	256U

/* The kinds of input the window queues. */
enum shell_event_type {
	SHELL_EVENT_KEY,
	SHELL_EVENT_SCROLL,
	SHELL_EVENT_BUTTON,
	SHELL_EVENT_MOTION,
	SHELL_EVENT_LEAVE,
	SHELL_EVENT_FOCUS,
	SHELL_EVENT_SUSPENDED,
	SHELL_EVENT_TEXT_COMMIT,
	SHELL_EVENT_TEXT_PREEDIT,
	SHELL_EVENT_TEXT_DELETE,
	SHELL_EVENT_OPEN,
	SHELL_EVENT_DRAG_ENTER,
	SHELL_EVENT_DRAG_MOTION,
	SHELL_EVENT_DRAG_LEAVE,
	SHELL_EVENT_DRAG_DROP,
	SHELL_EVENT_DRAG_DONE
};

/* The modifier bits of an input. */
#define SHELL_MOD_SHIFT		0x01U
#define SHELL_MOD_CTRL		0x02U
#define SHELL_MOD_ALT		0x04U
#define SHELL_MOD_META		0x08U

/* The evdev codes of the pointer's buttons the window names. */
#define SHELL_BUTTON_LEFT	0x110U
#define SHELL_BUTTON_RIGHT	0x111U
#define SHELL_BUTTON_MIDDLE	0x112U
#define SHELL_BUTTON_SIDE	0x113U
#define SHELL_BUTTON_EXTRA	0x114U

/*
 * One input for the main loop: a key pressed, repeated or let go (its evdev
 * code), a scroll of some pixels (scroll down and scroll_x right are
 * positive), a pointer button pressed or let go (its evdev code), the pointer
 * moving or leaving, the keyboard's focus gained or lost (pressed), or the
 * window gone out of sight or back (SHELL_EVENT_SUSPENDED, which carries no
 * value: kl_window_suspended tells it), with the pointer's place in the
 * window and the modifiers held.  A key pressed
 * carries in text the character it types, in UTF-8, when the window's backend
 * knows it (empty otherwise).  An input method's text is the text it commits,
 * the text it composes with its cursor's byte offsets (begin and end, -1 when
 * hidden), or the bytes it deletes before and after the caret.  A composed
 * text too long for text carries the whole of it in data (NULL when it fits).
 * An open (SHELL_EVENT_OPEN) carries the URLs a later start handed over in
 * data (SHELL_POST_OPEN's list).  The one who takes or drops the event frees
 * data.  A drag over the window (SHELL_EVENT_DRAG_ENTER, whose pressed says
 * it is the window's own; _MOTION, _LEAVE and _DROP) is at the pointer's
 * place, and the window's own drag's end (SHELL_EVENT_DRAG_DONE) says in
 * pressed whether it was dropped and in begin the action (KL_DND_*, 0 when it
 * is not known).
 */
struct shell_event {
	int type;
	uint32_t key;
	int repeat;
	int scroll;
	int scroll_x;
	uint32_t button;
	int pressed;
	int x;
	int y;
	uint32_t modifiers;
	char text[KL_WINDOW_TEXT_MAX];
	int32_t begin;
	int32_t end;
	uint32_t before;
	uint32_t after;
	char *data;
};

/*
 * A key as the view names it (keys.c): its DOM code and key, and the text
 * it types ("" when none).  The strings live for the life of the program,
 * except that a key or text the backend named is in typed.
 */
struct shell_key_names {
	const char *code;
	const char *key;
	const char *text;
	char typed[KL_WINDOW_TEXT_MAX];
};

struct shell_titlebar;
struct shell_menu;
struct shell_render;
struct shell_latency;
struct shell_video;
struct shell_clipboard;
struct shell_tab;

/* How many layers one frame of the page tells of (the view keeps this many). */
#define SHELL_VIDEO_LAYERS	8U

/* How many fences the presenter has for its presents: more than a swapchain's images, each of which may wait in a present. */
#define SHELL_PRESENT_FENCES	8

/*
 * What a frame of the CPU's way tells of the video under the window: the
 * layers the view reported after the frame was drawn (their pictures are
 * references the frame holds until the window's thread gives them to the
 * video), and whether the window's thread already placed them.
 */
struct shell_video_frame {
	struct browser_video_layer layers[SHELL_VIDEO_LAYERS];
	size_t count;
	int placed;
};

/*
 * The window: one window of libkeiland's application (shown with
 * KL_PRESENT_NONE, the presenter drawing on its surface, or with
 * KL_PRESENT_SHM, the CPU presenter's memory shown), the size the
 * compositor gave it, and the input waiting for the main loop.  What is
 * done with the titlebar goes to the titlebar's queue (titlebar.c), and
 * what is chosen in the menu to the menu's (menu.c).
 *
 * One lives as long as its window is open; the application is the
 * program's and outlives every window.
 */
struct shell_window {
	/* The program's application (the connection to the compositor), which the window borrows and never closes, and its window. */
	struct kl_app *app;
	struct kl_window *kui;

	/* The size the compositor asked for, and whether it changed since it was last taken. */
	uint32_t width;
	uint32_t height;
	int resized;

	/*
	 * The window's scale (96ths; KL_SCALE_BASE at 100 %), and the size of
	 * its screen in the page's CSS pixels as the view was last told (0
	 * while the screen is not known).  The scale the SCALE line last
	 * told is scale_told (0 before the first).
	 */
	unsigned scale;
	unsigned scale_told;
	int32_t screen_width;
	int32_t screen_height;

	/* Whether the compositor asked to close. */
	int closed;

	/* Whether the person asked to close it (which asks first while downloads still go). */
	int close_wanted;

	/* The modifiers held (SHELL_MOD_*), and the pointer's place in the window. */
	uint32_t modifiers;
	int pointer_x;
	int pointer_y;

	/* What the wheel's turns left over from whole pixels of the page (a fraction of one, with a sign of its own). */
	double scroll_rest;
	double scroll_rest_x;

	/* The titlebar that hears its controls' inputs (NULL until it opens). */
	struct shell_titlebar *titlebar;

	/* The menu that hears what is chosen in it (NULL without one). */
	struct shell_menu *menu;

	/* The drawing thread whose acknowledgements the window carries out (NULL until it starts). */
	struct shell_render *render;

	/* The video under the window, whose caps the compositor's news changes (NULL when there is none). */
	struct shell_video *video;

	/* The view's reads of the clipboard, which the window's pastes that end answer (NULL before the window is up and as it closes). */
	struct shell_clipboard *clipboard;

	/* The inputs waiting, a ring: the oldest's slot and how many. */
	struct shell_event events[SHELL_WINDOW_EVENTS];
	unsigned event_first;
	unsigned event_count;

	/* The touch inputs not yet taken by the main loop, oldest first (a full queue drops the newest). */
	struct shell_touch_event touches[SHELL_WINDOW_TOUCHES];
	unsigned touch_count;
};

/*
 * One swapchain image the view draws into: the image (the swapchain's),
 * the view of it the view's framebuffer is made over, and the semaphore
 * its present waits for.
 */
struct shell_target {
	VkImage image;
	VkImageView view;
	VkSemaphore rendered;
};

/* Host memory a picture is copied from into a swapchain image: its buffer, mapped, and its size (NULL: none made). */
struct shell_present_copy {
	VkBuffer buffer;
	VkDeviceMemory memory;
	void *mapped;
	VkDeviceSize size;
};

/*
 * The Vulkan objects that show the page in the window: the instance with
 * the window's surface, the device (lent to the view, which draws with
 * it), the swapchain with its images, and the one command buffer each
 * frame is recorded into with the fence its submission signals.  The
 * presenter keeps only the swapchain and the synchronization; the drawing
 * is the view's (browser_view_record).  render is the drawing thread's state,
 * which asks for the scroll of each frame (NULL before the thread starts).
 */
struct shell_present {
	struct shell_render *render;
	/* The instance, the surface of the window, the device and its queue family. */
	VkInstance instance;
	VkSurfaceKHR surface;
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;

	/* The swapchain, its format and extent, and one target per image. */
	VkSwapchainKHR swapchain;
	VkFormat format;
	VkExtent2D extent;
	struct shell_target *targets;
	uint32_t count;

	/* The semaphore the acquire signals, and whether a frame that failed after the acquire left it signaled (made again with the next swapchain). */
	VkSemaphore acquired;
	int acquire_stale;

	/* The frame's command buffer and its fence, and whether a submitted frame may still run. */
	VkCommandPool pool;
	VkCommandBuffer command;
	VkFence fence;
	int in_flight;

	/*
	 * Whether the device has present fences (swapchain maintenance),
	 * whether the surface takes premultiplied alpha, whether the
	 * swapchain is made with it, and the fences the presents signal while
	 * the window has a video under it (busy: one is attached to a present
	 * that has not been seen done).  fence_next is the one looked at first
	 * for the next present, and fence_last the one of the present made last
	 * (-1 when that one has none).
	 */
	int fences_ok;
	int premultiply_ok;
	int premultiplied;
	VkFence video_fence[SHELL_PRESENT_FENCES];
	int video_busy[SHELL_PRESENT_FENCES];
	int fence_next;
	int fence_last;

	/*
	 * Whether the instance has the two extensions that reading images made
	 * on another device needs, and whether the device was made with those
	 * that read them (the view is told: BROWSER_GPU_SHARED_IMAGES).
	 */
	int share_instance;
	int shared_images;

	/* Whether the swapchain's images take copies (the question's card, the row of tabs and the bar, copied over the page). */
	int copy;
	/* Whether the swapchain's images can be copied out of (a backdrop-filter reads the page drawn so far). */
	int copy_source;
	/* The host memory the card, the row and the bar are copied from, each its own. */
	struct shell_present_copy card;
	struct shell_present_copy row;
	struct shell_present_copy bar;

	/* The Vulkan call that failed last, for the error line. */
	const char *operation;

	/* The diagnostic failure of swapchains (BROWSER_FAIL_SWAPCHAIN): the creation it starts at, how many fail, and how many were asked for. */
	unsigned fail_at;
	unsigned fail_count;
	unsigned creations;

	/* How long the frames waited for the last frame's fence, in microseconds in all (the drawing thread's; render.c copies it for the statistics). */
	uint64_t fence_wait_us;

	/*
	 * How long the frames waited for an image of the swapchain, in all
	 * and at most, in microseconds, whether or not one came (the drawing
	 * thread's; render.c copies them for the statistics after every frame
	 * it tried).
	 */
	uint64_t acquire_wait_us;
	uint64_t acquire_wait_max_us;

	/*
	 * The same, apart for the frames that changed the scroll and for the
	 * rest, with how many frames each had; the bytes the presents' copy
	 * of the whole image moves (the size of each image presented); the
	 * scroll of the frame submitted last, whether that frame changed it,
	 * and when it was submitted.  profile (BROWSER_GPU_PROFILE set and
	 * not empty) writes a line for each wait to the standard error.
	 */
	uint64_t fence_scroll_us;
	uint64_t fence_scroll_count;
	uint64_t fence_still_us;
	uint64_t fence_still_count;
	uint64_t copy_bytes;
	double drawn_y;
	int has_drawn;
	int flight_scrolled;
	uint64_t submit_us;
	int profile;
};

/*
 * A picture copied over the page's frame (the question about a page that
 * does not respond, prompt.c, in its middle; the card of the downloads, at
 * its top right; the row of tabs, tabs.c, along its top; the bar at the top
 * right below the row): 0xAARRGGBB words,
 * width by height, packed rows (width 0: none), and how many words the
 * memory holds.
 */
struct shell_overlay {
	uint32_t *pixels;
	uint32_t width;
	uint32_t height;
	size_t capacity;
	int top;	/* rows above it in the frame, or SHELL_OVERLAY_MIDDLE */
	int right;	/* columns right of it in the frame (negative: across the middle) */
};

/* The place of a picture over the frames that goes in their middle (a card of prompt.c's). */
#define SHELL_OVERLAY_MIDDLE	(-1)

/*
 * The CPU presenter (present-cpu.c): the size libkeiland shows frames at in
 * the window (the drawing thread draws the frames, render.c).
 */
struct shell_cpu {
	uint32_t width;
	uint32_t height;
};

/*
 * One frame of the CPU's way (render.c): the memory the drawing thread
 * drew the page into (0xAARRGGBB words, width by height, packed rows), its
 * size, and the scroll it drew the page at (drawn, in pixels) with the time
 * it was drawn (drawn_us, by the clock of libkeiland) and the number of the
 * card copied over it (struct shell_render's; 0 for none).
 */
struct shell_cpu_frame {
	uint32_t *pixels;
	uint32_t width;
	uint32_t height;
	double drawn;
	uint64_t drawn_us;
	unsigned long card;
	struct shell_video_frame video;
};

/* How many frames the CPU's way keeps: one being drawn, one drawn last, one being shown. */
#define SHELL_CPU_FRAMES	3U

/*
 * The drawing thread (render.c): it draws the view's latest committed
 * frame whenever the view commits one (the view's frame_wake), and at
 * every new size the window gives it, with the GPU into the swapchain of
 * the presenter (present.c) or with the CPU into frames the window's
 * thread shows (present-cpu.c).
 *
 * view, kui, present (NULL for the CPU's way), wake and wake_context are
 * set before the thread starts and only read after.  thread is the
 * window's thread's.  Everything from stop on is under lock; changed is
 * broadcast whenever one of them changes.  tab is under lock too: the tab
 * whose view's frames are drawn (NULL for none; shell_render_select), which
 * a view's frame_wake compares on the view's threads.
 *
 * - stop: the window's thread asked the drawing thread to end; ended: it did.
 * - committed: the view committed a frame since the last drawing;
 *   has_commit: it committed one (nothing is drawn before).
 * - width and height: the size to draw at (zero: nothing is drawn, a
 *   window minimized); sized: it changed since the drawing thread took it.
 * - configure and configure_serial: a configure of the window
 *   (kl_window_configure_take) that waits to be acknowledged before the
 *   first frame of its size is shown.
 * - ack_state, ack_serial and ack_error: the acknowledgement the drawing
 *   thread asked the window's thread for (SHELL_POST_ACK) and its answer.
 * - failed: the drawing ended on an error (said in a line); the window closes.
 * - shown, shown_width and shown_height: how many frames the GPU's way has
 *   presented, and the size of the last; shown_drawn and shown_us: the
 *   scroll the last was drawn at and the time it was presented.
 * - frames, back, ready, front and fresh: the CPU's frames, the one the
 *   drawing thread draws into (back, its own between the swaps), the one
 *   it drew last (ready, new for the window when fresh), and the one the
 *   window shows (front, the window's own).
 *
 * - overlay and overlay_changed: the picture the window's thread gives to
 *   copy over every frame (shell_render_overlay; width 0: none), and
 *   whether it changed since the drawing thread took it; the drawing
 *   thread copies it into drawn_overlay, its own, before it draws.  It
 *   goes in the frame's middle (a card of prompt.c's) or a number of rows
 *   below its top (notice.c's).
 * - card, drawn_card and card_us: the number of the card the overlay is a
 *   picture of (one more for each that came in the middle after none or one
 *   not in the middle), the one the drawing
 *   thread has in drawn_overlay (0 for none), and when the first frame with
 *   the card was presented (0: none was yet, by the clock of libkeiland).
 *
 * - strip, strip_changed and drawn_strip: the row of tabs, the same way
 *   (shell_render_strip; width 0: none).  The page is drawn below its rows.
 *
 * - bar, bar_changed and drawn_bar: a picture at the frame's right edge just
 *   below the row of tabs (shell_render_bar; width 0: none), over the page
 *   and under the card.
 *
 * - scroll_follows, scroll_state, commits and scroll_commits: while the
 *   fingers or a glide move the page (scroll_follows, the window's thread's
 *   word), the drawing thread asks the window's thread for the scroll of
 *   each frame just before it draws it, and waits a little for the page's
 *   frame with it (shell_render_scroll_ask): what the question is at
 *   (scroll_state), how many frames the page committed so far, and how many
 *   it had when the scroll was placed.
 *
 * told is set (atomically) when the drawing thread woke the window's
 * thread and cleared by the window's thread before it reads the state, so
 * that a run of frames wakes it once.
 *
 * video is the video under the window (NULL when there is none) and
 * video_pending says the view told (the view's video wake) that a picture
 * came or a layer ended, so that the drawing thread looks at them.
 *
 * The counters of the statistics (stats.c), under lock like the state above:
 *
 * - presents: how many frames were presented (the GPU's way by the drawing
 *   thread, the CPU's by the window's thread, shell_render_presented).
 * - wake_us: when the view's frame_wake first told of a frame that has not
 *   been presented since (0: none waits), by the clock of libkeiland.
 * - late and wait_max_us: how many presents came more than 33 ms after
 *   their wake, and the longest time from a wake to its present, in
 *   microseconds.
 * - fence_wait_us: how long the GPU's way waited for its fences in all, in
 *   microseconds.
 * - acquire_wait_us and acquire_wait_max_us: how long the GPU's way waited
 *   for an image of the swapchain, in all and at most, in microseconds.
 * - fence_scroll_us, fence_scroll_count, fence_still_us and
 *   fence_still_count: the same waits and how many there were, apart for the
 *   frames that changed the scroll and for the others.
 * - present_copy_bytes: the sizes of the images the GPU's way presented in
 *   all, which the presents' copy of the whole image moves.
 * - copy_shm_bytes: how many bytes the CPU's way copied into the window's
 *   shared memory in all.
 */
struct shell_render {
	struct browser_view *view;
	struct kl_window *kui;
	struct shell_present *present;
	void (*wake)(void *context);
	void *wake_context;
	struct kl_thread *thread;
	int made;
	struct kl_mutex lock;
	struct kl_cond changed;
	const struct shell_tab *tab;
	int stop;
	int ended;
	int committed;
	int has_commit;
	uint32_t width;
	uint32_t height;
	int sized;
	int configure;
	uint32_t configure_serial;
	int ack_state;
	uint32_t ack_serial;
	int ack_error;
	int failed;
	unsigned long shown;
	uint32_t shown_width;
	uint32_t shown_height;
	double shown_drawn;
	uint64_t shown_us;
	struct shell_cpu_frame frames[SHELL_CPU_FRAMES];
	unsigned back;
	unsigned ready;
	unsigned front;
	int fresh;
	struct shell_overlay overlay;
	int overlay_changed;
	struct shell_overlay drawn_overlay;
	unsigned long card;
	unsigned long drawn_card;
	uint64_t card_us;
	struct shell_overlay strip;
	int strip_changed;
	struct shell_overlay drawn_strip;
	struct shell_overlay bar;
	int bar_changed;
	struct shell_overlay drawn_bar;
	int told;
	struct shell_video *video;
	int video_pending;
	uint64_t gpu_retry_us;
	unsigned gpu_wait_ms;
	uint32_t gpu_lost_width;
	uint32_t gpu_lost_height;
	int gpu_said;
	uint64_t presents;
	uint64_t wake_us;
	uint64_t late;
	uint64_t wait_max_us;
	uint64_t fence_wait_us;
	uint64_t acquire_wait_us;
	uint64_t acquire_wait_max_us;
	uint64_t fence_scroll_us;
	uint64_t fence_scroll_count;
	uint64_t fence_still_us;
	uint64_t fence_still_count;
	uint64_t present_copy_bytes;
	uint64_t copy_shm_bytes;
	int scroll_follows;
	int scroll_state;
	unsigned long commits;
	unsigned long scroll_commits;
};

/* What the notice of a page's full screen does (shell_notice_step). */
enum shell_notice_change {
	SHELL_NOTICE_NONE,		/* nothing changes */
	SHELL_NOTICE_SHOW,		/* its card is drawn over the frames */
	SHELL_NOTICE_HIDE,		/* its card is taken off them */
	SHELL_NOTICE_GIVE_WAY		/* another card has taken its place */
};

/* The rule of the notice: whether the page's full screen lasts, whether the card shows, and since when. */
struct shell_notice_rule {
	int page;
	int showing;
	uint64_t since;
};

/* The longest origin the notice writes out, in bytes. */
#define SHELL_NOTICE_ORIGIN_MAX	256U

/*
 * The notice of a page's full screen (notice.c): its rule, the page's origin
 * and the input it was worded for, the window's width and scale its card was
 * drawn for, and the card's memory (pixel_count words).
 */
struct shell_notice {
	struct shell_notice_rule rule;
	char origin[SHELL_NOTICE_ORIGIN_MAX];
	int touch;
	uint32_t window_width;
	unsigned scale;
	uint32_t *pixels;
	size_t pixel_count;
};

/*
 * What a tab's search keeps while other tabs show (find.c): whether its bar
 * is out, whether letters are compared as typed, the words, and what was
 * told last of what they found.
 */
struct shell_find_page {
	int open;
	int match_case;
	struct kl_field field;
	struct browser_find found;
	int told;
};

/*
 * The bar that looks for words in the page (find.c), one for a window: page
 * is the front tab's (NULL: none).  focused says the bar has the window's
 * keyboard, stale that it is to be drawn again; words, steps and shut wait
 * for the next round, which calls the view.
 */
struct shell_find {
	struct kl_ui *ui;
	struct shell_find_page *page;
	int focused;
	int shown;
	int stale;
	int moving;
	int words;		/* the words or their comparing changed */
	int steps;		/* the places to go on (below 0: back) */
	int shut;		/* the bar is to close */
	int font_told;
	int composing;
	int pointed;		/* the pointer is over the bar */
	int pressed;		/* a button went down on the bar and is held */
	int finger_down;
	int32_t finger;
	uint32_t held_key;	/* the key pressed last while the bar had the keyboard (0: none) */
	uint32_t *pixels;
	size_t pixel_count;
	uint32_t window_width;
	unsigned scale;
	uint32_t top;
	int pixel_width;
	int pixel_height;
};

/*
 * The question about a page that does not respond (prompt.c), all the
 * window's thread's: the rule of when (unresponsive.c), the widgets' input
 * and the text it is drawn with (ui NULL: never asked), whether the card
 * shows and for which task, how long it had run then in seconds, the
 * page's name and the card's words, the card's memory (pixel_count words)
 * and its size in units (width, height; laid out in them and drawn at the
 * scale, 96ths) and in pixels, and its place in the window's pixels (whose
 * size it was laid out in), the lines of its explanation, the room above and
 * below its parts and between them (pad, gap; less in a low window), its
 * buttons in the card (units), and whether they still move (drawn again soon).
 *
 * The same card is the About card (kind SHELL_PROMPT_ABOUT, while it shows):
 * the lines about the program (about.c) with one button, OK.  The question
 * about a page takes its place when it is needed.
 *
 * The same card asks whether a page may read the clipboard (kind
 * SHELL_PROMPT_CLIPBOARD), with Allow (wait) and Block (stop).  asked is
 * called exactly once with the answer as the card goes, with asked_context: 0
 * allowed, EACCES refused, ECANCELED closed by the person, EPERM
 * (asked_error's first value) when it went for another reason.  giving_way is
 * set while such an answer is told: nothing is asked meanwhile.  A press
 * before the card was in the window for a short while is not taken.
 *
 * The same card asks whether to send a form again (kind
 * SHELL_PROMPT_RESUBMIT), with Send again (wait) and Cancel (stop), as the
 * clipboard card does; asked then answers resubmit_view's question
 * resubmit_id (0: taken back, no answer).
 *
 * The same card asks, of a program about to end with downloads still going,
 * whether to stop them (kind SHELL_PROMPT_QUIT), with Keep Browsing (wait,
 * which Enter and Esc choose too) and Quit (stop), which sets *quit.
 *
 * finger_down says a finger presses the card as the pointer's button does:
 * finger is its wl_touch id, finger_x and finger_y (window pixels) where it
 * is (where it last moved to), which is where it lifts.
 */
/* What the card asks or says (struct shell_prompt's kind). */
enum shell_prompt_kind {
	SHELL_PROMPT_PAGE,		/* the question about a page that does not respond */
	SHELL_PROMPT_ABOUT,		/* the lines about the program */
	SHELL_PROMPT_CLIPBOARD,		/* whether a page may read the clipboard */
	SHELL_PROMPT_RESUBMIT,		/* whether to send a form again */
	SHELL_PROMPT_QUIT,		/* whether to end with downloads still going */
	SHELL_PROMPT_BOOKMARK		/* that a page was bookmarked, was already, or could not be */
};

struct shell_prompt {
	struct shell_unresponsive rule;
	struct kl_ui *ui;
	struct kl_text text;
	int text_open;
	int shown;
	uint32_t task;
	uint32_t seconds;
	uint32_t input_ms;
	char name[128];
	char title[256];
	char body[1024];
	char wait_label[64];
	char stop_label[64];
	uint32_t *pixels;
	size_t pixel_count;
	int width;
	int height;
	int pixel_width;
	int pixel_height;
	int x;
	int y;
	uint32_t window_width;
	uint32_t window_height;
	unsigned scale;
	int lines;
	int pad;
	int gap;
	struct kl_rect wait;
	struct kl_rect stop;
	int moving;
	enum shell_prompt_kind kind;
	void (*asked)(void *context, int error);
	void *asked_context;
	int asked_error;
	int giving_way;
	struct browser_view *resubmit_view;
	uint64_t resubmit_id;
	int *quit;
	int title_lines;
	char about_lines[SHELL_ABOUT_LINES][SHELL_ABOUT_LINE];
	unsigned about_count;
	char bookmark_title[512];	/* the bookmarked page's title */
	int bookmark_known;		/* it was bookmarked already */
	int bookmark_failed;		/* it could not be written */
	int finger_down;
	int32_t finger;
	float finger_x;
	float finger_y;
};

struct bookmark_list;
struct shell_library;

/*
 * One window's bookmarking of the page in front (bookmark-add.c): the
 * program's bookmarks and library, the window's card and drawing thread, the
 * window's number in the answers (ticket, its id and 1), the bookmark the
 * card's Remove takes away (asked, 0: none), and whether an addition or a
 * removal is on its way to the disk.
 */
struct shell_bookmarking {
	const struct bookmark_list *bookmarks;
	struct shell_library *library;
	struct shell_prompt *prompt;
	struct shell_render *render;
	uint32_t ticket;
	uint32_t asked;
	int adding;
	int removing;
};

/*
 * The diagnostic clock of the window's thread (latency.c, run when the
 * environment has BROWSER_LATENCY): a thread of its own posts a tick to
 * the application (SHELL_POST_TICK) every few milliseconds, when the last
 * was taken, and the window's thread times how long each waited to be
 * taken; the longest and how many waited long are said in one line when
 * the window closes, and each wait over 100 ms as it is taken.  thread,
 * app and started_us are set before the thread starts;
 * stop, waiting and sent_us are atomic; the counts are the window's.
 */
struct shell_latency {
	struct kl_app *app;
	struct kl_thread *thread;
	int stop;
	int waiting;
	_Alignas(8) uint64_t sent_us;
	uint64_t started_us;
	uint64_t longest_us;
	uint64_t longest_at_us;
	unsigned long samples;
	unsigned long over_20ms;
	unsigned long over_100ms;
};

/*
 * The marks of a page's navigation written so far (stats.c), kept with the
 * page's tab: nav is the navigation the marks written belong to, and written
 * says for each of its marks whether its line was written.
 */
struct shell_marks {
	int64_t nav;
	int written[8];
};

/*
 * The window's counters for the diagnostic lines (stats.c, on when the
 * environment has BROWSER_STATS): the lines of the view's counters and of
 * the marks of its navigations, which the window's thread writes while it
 * runs.  started_us and last_line_us are the clock of libkeiland (when the
 * counting began, and when the last STATS line was written), period_us the
 * time between two of the lines.  read is the last reading of the counters,
 * kept here because it is large.
 *
 * It is the window's thread's, and lives for the whole run.
 */
struct shell_stats {
	int on;
	uint64_t started_us;
	uint64_t last_line_us;
	uint64_t period_us;
	struct browser_stats read;
};

/*
 * The video under the window (video.c): the window's video of libkeiland's
 * (NULL when the compositor shows none, the program was told not to, or
 * the GPU's way has no present fences), the window and the view, the
 * presenter of the GPU's way (NULL for the CPU's), the drawing thread, and
 * the window's thread's wake the CPU's way is told news with.
 *
 * seen and lost are the window's thread's and the compositor's news: it
 * once told a format, and then told none (lost, atomically; a picture
 * the compositor refused may then need the video made again).
 *
 * The rest is the thread's that places the video: the drawing thread in the
 * GPU's way, the window's thread in the CPU's.  allowed says holes are drawn
 * (the page's allowance, which the GPU's way gives only once the swapchain is
 * made with premultiplied alpha); fruitless that no layer was placed since
 * the allowance was given (the video that asked for it is out of sight: the
 * allowance stays, as it would only be asked for again); sync that the video
 * still waits for the window's commit; await is the fence (of the presenter's)
 * whose signal says that commit was sent (-1 for none); used says a
 * place was made since the video was made; shown and place are what was
 * placed last; identity and area those of the last picture and of the hole it
 * was placed in; seen_us when a layer was last shown (the allowance is taken
 * back after a while without one); told how many errors were said.
 */
struct shell_video {
	struct kl_video *kl;
	struct kl_window *kui;
	struct browser_view *view;
	struct shell_present *present;
	struct shell_render *render;
	void (*wake)(void *context);
	void *wake_context;
	int seen;
	int lost;
	int allowed;
	int fruitless;
	int sync;
	int await;
	int used;
	int shown;
	struct kl_video_place place;
	int have_identity;
	uint64_t identity;
	uint64_t area;
	uint64_t seen_us;
	unsigned told;

	/* The rows of the frame the page is drawn below (the row of tabs), added to each layer's place; the drawing thread's. */
	int top;
};

/* The script of the window's input for the tests (autopilot.c): its state is private to it. */
struct shell_autopilot;

/* What the script asks of the window's loop (the bits of the round's requests). */
#define SHELL_AUTOPILOT_STATS	0x1U
#define SHELL_AUTOPILOT_QUIT	0x2U
#define SHELL_AUTOPILOT_CLOSE	0x4U
#define SHELL_AUTOPILOT_SHOT	0x8U

/* The evdev code of Esc, which the shell's shortcuts read and the script of input queues. */
#define SHELL_KEY_ESCAPE	1U

/*
 * The row of a window's tabs (tabs.c): the tabs it shows and their names,
 * how it lays them out, where the pointer is and what it presses, and its
 * picture, which the shell hands to the drawing thread or the CPU path.
 */

/* The row's height, in units (pixels at 100 %). */
#define SHELL_TABS_HEIGHT	30

/* The most tabs a window holds. */
#define SHELL_TABS_MAX		32U

/* The longest name the row keeps for a tab, in bytes. */
#define SHELL_TABS_LABEL_MAX	256U

/* What of the row a point is on: its ground, a tab, a tab's close mark, or the "+". */
enum shell_tabs_part {
	SHELL_TABS_NONE,
	SHELL_TABS_TAB,
	SHELL_TABS_CLOSE,
	SHELL_TABS_NEW
};

/* What a button on the row asks of the shell. */
enum shell_tabs_action {
	SHELL_TABS_ACTION_NONE,
	SHELL_TABS_ACTION_SWITCH,
	SHELL_TABS_ACTION_CLOSE,
	SHELL_TABS_ACTION_NEW
};

/* A point found on the row: the part (SHELL_TABS_*) and its tab. */
struct shell_tabs_hit {
	int part;
	unsigned index;
};

/*
 * The row: the text it writes the names with (the caller's), the window's
 * width and scale it is laid out at with its height in pixels, the tabs and
 * the front one, their names, the layout in units (the row's width, the
 * "+"'s left, a tab's width, how far it is scrolled), what the pointer is
 * over and what a button holds, the picture and whether it is stale.
 */
struct shell_tab_row {
	struct kl_text *text;
	uint32_t width;
	uint32_t height;
	unsigned scale;
	unsigned count;
	unsigned front;
	char labels[SHELL_TABS_MAX][SHELL_TABS_LABEL_MAX];
	int units;
	int plus;
	int each;
	int offset;
	struct shell_tabs_hit hover;
	struct shell_tabs_hit pressed;
	uint32_t pressed_button;
	uint32_t *pixels;
	size_t pixel_count;
	int changed;
};

/* What of the bar a point is on besides an item (its place among the root's): the mark for those that do not fit. */
#define SHELL_BAR_MORE		(-2)

/* The most rows of a menu of the bar, and the longest words of one, in bytes. */
#define SHELL_BAR_MENU_ROWS	1024U
#define SHELL_BAR_MENU_LABEL	256U

struct bookmark;

/*
 * The bar of bookmarks under the row of tabs (bookmark-bar.c): the text it
 * writes the titles with and the bookmarks it shows (the caller's), the
 * window's width and scale it is laid out at with its height in pixels, how
 * many of the root's show and whether others are left, what the pointer is
 * over and what a press holds (an item's place, SHELL_BAR_MORE or -1), the
 * picture and whether it is stale.
 */
struct shell_bar {
	struct kl_text *text;
	const struct bookmark_list *bookmarks;
	uint32_t width;
	uint32_t height;
	unsigned scale;
	unsigned fits;
	int more;
	int hover;
	int pressed;
	uint32_t *pixels;
	size_t pixel_count;
	int changed;
};

/* The rows of a menu of the bar, with their words. */
struct shell_bar_menu {
	struct kl_menu_entry rows[SHELL_BAR_MENU_ROWS];
	char labels[SHELL_BAR_MENU_ROWS][SHELL_BAR_MENU_LABEL];
	size_t count;
};

/* The titlebar's controls. */
#define SHELL_CONTROL_BACK	1U
#define SHELL_CONTROL_FORWARD	2U
#define SHELL_CONTROL_RELOAD	3U
#define SHELL_CONTROL_LOCATION	4U
#define SHELL_CONTROL_CODE	5U	/* a sign-in code offered, only while there is one */
#define SHELL_CONTROL_DOWNLOADS	6U	/* the downloads, once there is one */

/* How many things done with the titlebar wait for the main loop at most. */
#define SHELL_TITLEBAR_EVENTS	16U

/*
 * The room of the URL shown in the location's field (8191 bytes and the
 * NUL), the room with an older compositor, and the room of the copy of the
 * location that its parts are made from.
 */
#define SHELL_TITLEBAR_TEXT		8192U
#define SHELL_TITLEBAR_TEXT_OLD		1024U
#define SHELL_TITLEBAR_PARTS_TEXT	1024U

/*
 * The action numbers of the titlebar's controls (their control's number
 * above SHELL_TITLEBAR_ACTION) and of the menu's own items (their SHELL_MENU_*
 * above SHELL_MENU_ACTION).  The menu's Back, Forward and Reload are the
 * titlebar's actions.
 */
#define SHELL_TITLEBAR_ACTION	0x100U
#define SHELL_MENU_ACTION	0x200U

/* The menu's own items. */
#define SHELL_MENU_CLOSE	1U
#define SHELL_MENU_QUIT		2U
#define SHELL_MENU_COPY		3U
#define SHELL_MENU_PASTE	4U
#define SHELL_MENU_FULLSCREEN	5U
#define SHELL_MENU_ABOUT	6U

/* The items of the menu over the page (menu.c), whose states are apart from the window menu's. */
#define SHELL_MENU_CONTEXT_CUT		7U
#define SHELL_MENU_CONTEXT_COPY		8U
#define SHELL_MENU_CONTEXT_PASTE	9U
#define SHELL_MENU_CONTEXT_ALL		10U

/* The window menu's items that open a tab, and the one closed last again. */
#define SHELL_MENU_TAB_NEW	11U
#define SHELL_MENU_TAB_REOPEN	12U

/* The window menu's items that make the page larger, smaller and its own size, and the page's own size in percent. */
#define SHELL_MENU_ZOOM_IN	13U
#define SHELL_MENU_ZOOM_OUT	14U
#define SHELL_MENU_ZOOM_NONE	15U
#define SHELL_ZOOM_OWN		100U

/* The items of the menu over the page on a link: the link in a tab behind the page, and its URL to the clipboard. */
#define SHELL_MENU_LINK_OPEN	16U
#define SHELL_MENU_LINK_COPY	17U

/* The menu's item that shows the folder of the downloads. */
#define SHELL_MENU_DOWNLOADS	18U

/* The item that shows the history. */
#define SHELL_MENU_HISTORY	19U

/* The menu's item that looks for words in the page (find.c). */
#define SHELL_MENU_FIND		20U

/* The Bookmarks menu's items: bookmarking the page in front (bookmark-add.c), and showing the bookmarks. */
#define SHELL_MENU_BOOKMARK_ADD	21U
#define SHELL_MENU_BOOKMARKS	22U

/* The Bookmarks menu's item that shows or hides the bar of bookmarks. */
#define SHELL_MENU_BOOKMARKS_BAR	23U

/*
 * The action numbers of the rows of the bar's menus: the bookmark's id above
 * SHELL_BAR_ACTION (which alone is the greyed row of an empty folder).
 */
#define SHELL_BAR_ACTION	0x40000000U

/* How many choices of the menu wait for the main loop at most. */
#define SHELL_MENU_EVENTS	16U

/*
 * The window's menu (menu.c): the window it is declared on (NULL without
 * one), the choices the main loop has not yet carried out, oldest first, and
 * whether the check of Full Screen was told (sent) and as what.
 */
struct shell_menu {
	struct kl_window *kui;
	uint32_t events[SHELL_MENU_EVENTS];
	unsigned event_count;
	int sent;
	int fullscreen;
	int bar;
};

/* The kinds of thing done with the titlebar. */
enum shell_titlebar_kind {
	SHELL_TITLEBAR_ACTIVATED,
	SHELL_TITLEBAR_DONE,
	SHELL_TITLEBAR_TYPED		/* the field's text changed (the text itself is not carried) */
};

/*
 * One thing done with the titlebar: a control chosen (detail is a
 * breadcrumb's part), a text control's text changed (no text), or its
 * editing ended (detail is how, KL_TEXT_*, and text is its whole text).
 * The text is the event's own: the
 * queue holds it until shell_titlebar_take hands it to the taker, who frees
 * it.
 */
struct shell_titlebar_event {
	int kind;
	uint32_t id;
	uint32_t detail;
	char *text;
};

/*
 * What was typed into the location's field of a tab and left there, not
 * opened (titlebar.c): the text (NULL for none; an empty one is a field left
 * empty) and the location it was typed over, both owned.  The text may be
 * secret: it goes into no line and no file.
 */
struct shell_typed {
	char *text;
	char *location;
};

/*
 * The window's titlebar controls (titlebar.c): the window they are
 * declared on (NULL when the compositor has no titlebar for them) and what
 * the user did with them and the main loop has not yet carried out, oldest
 * first.  cut (owned) is the text the location's field was given when the
 * URL was too long for it and was shown cut, else NULL.  typing says the
 * field's text changed and the editing's end has not come yet, and
 * typing_tab is the tab that was in front when it changed (borrowed; NULL
 * once that tab is closed).  The controls declared are the browser's own,
 * with the sign-in code's at the front while code says so (labelled
 * code_label) and Downloads at the end once downloads says so.
 */
struct shell_titlebar {
	struct kl_window *kui;
	struct shell_titlebar_event events[SHELL_TITLEBAR_EVENTS];
	unsigned event_count;
	/* The load the location's box shows, in thousandths (-1 for none). */
	int progress;
	char *cut;
	int typing;
	struct shell_tab *typing_tab;
	char code_label[KL_MAIL_CODE_MAX + 8U];
	int code;
	int downloads;
};

/* The longest data or downloads directory the shell keeps. */
#define SHELL_DIRECTORY_MAX	4096U

/* One download as the window's thread keeps it (downloads.c). */
struct shell_download {
	uint64_t id;
	enum browser_download_state state;
	uint64_t received;
	uint64_t total;
	int error;
	char name[256];
	char origin[256];
};

/* The most downloads kept. */
#define SHELL_DOWNLOADS_KEPT	20U

/*
 * The downloads of the program (downloads.c): the engine's instance they
 * belong to, the folder they are saved in (empty: none is), the newest of
 * them (the newest first), how many of all still go and a number that grows
 * with each change.  woken (atomic) says the engine's thread has news, and
 * poke wakes the window's thread to read it.  started and finished say that
 * a download began, or ended well or badly, since the card was last told;
 * newest is the highest id read.
 */
struct shell_downloads {
	struct browser_instance *instance;
	char folder[SHELL_DIRECTORY_MAX];
	struct shell_download items[SHELL_DOWNLOADS_KEPT];
	unsigned count;
	unsigned going;
	unsigned serial;
	int woken;
	browser_wake poke;
	void *poke_context;
	int started;
	int finished;
	uint64_t newest;
};

/* The most rows the card of the downloads has. */
#define SHELL_DOWNLOADS_CARD_ROWS	6U

/*
 * The card of the downloads of a window (downloads-card.c), all the window's
 * thread's: the rule of when it shows, the widgets' input (ui NULL: never
 * shown), the card's memory (pixel_count words), its place in the window's
 * pixels and its rows, the downloads drawn in them, the window's size, the
 * rows of the tabs and the scale it was drawn for, and the list's serial it
 * was drawn from.  started and finished are the news for it, toggled the
 * person's asking; files_wanted says the folder is to be shown.  said is set
 * while the last line written says it shows, moving while its buttons still
 * move; over says the pointer is on it, pressed that a press on it has not
 * been let go, escape_held that the Esc which closed it is still down.
 * finger_down, finger: the finger that presses it, as the pointer does.
 */
struct shell_downloads_card {
	struct shell_downloads_rule rule;
	struct kl_ui *ui;
	uint32_t *pixels;
	size_t pixel_count;
	int x;
	int y;
	int width;
	int height;
	int rows;
	uint64_t ids[SHELL_DOWNLOADS_CARD_ROWS];
	uint32_t window_width;
	uint32_t window_height;
	uint32_t top;
	unsigned scale;
	unsigned serial;
	int started;
	int finished;
	int toggled;
	int files_wanted;
	int said;
	int moving;
	int over;
	int pressed;
	int escape_held;
	int finger_down;
	int32_t finger;
};

/*
 * The sign-in codes of mail (mail.c): the application's system (NULL when the
 * compositor tells no arrivals), the code offered (empty for none) and the
 * label of its titlebar control, until when, the request that posted its
 * notification and the notification's number (0 before it comes or after it
 * closed).  asked says the view was asked for the page's field for one-time
 * codes and its answer (the view's field callback, shell_mail_field) has not
 * come.
 */
struct shell_mail {
	struct kl_system *system;
	char code[KL_MAIL_CODE_MAX];
	char label[KL_MAIL_CODE_MAX + 8U];
	uint64_t until_ms;
	uint32_t request;
	uint32_t notification;
	int asked;
};

/*
 * A page's request for a security key that waits: its number (the answer
 * and a cancel name it), the view that asked, and libkeiland's operation
 * that carries it out.
 */
struct shell_key_request {
	int used;
	uint64_t id;
	struct browser_view *view;
	struct kl_security_key *operation;
};

/*
 * The requests for a security key (security-key.c): the application the
 * operations' wakes are posted to, and the requests that wait.
 */
struct shell_keys {
	struct kl_app *app;
	struct shell_key_request requests[SHELL_KEYS_MAX];
};

/*
 * A page's request for the person's files while the file chooser is open
 * over the window (files.c): the chooser (NULL: none), the view that asked
 * and its request's number, and the chooser's answer, taken in the main
 * loop: whether it came, and the path (NULL: cancelled).
 */
struct shell_files {
	struct kl_file_chooser *chooser;
	struct browser_view *view;
	uint64_t id;
	int answered;
	char *path;
};

/* Where the paste of one type of a read is (clipboard.c). */
enum shell_clipboard_state {
	SHELL_CLIPBOARD_NONE,		/* not asked for, or it could not be started */
	SHELL_CLIPBOARD_WANTED,		/* asked for, and waits for the person to allow the read */
	SHELL_CLIPBOARD_READING,	/* libkeiland's paste runs */
	SHELL_CLIPBOARD_DONE		/* the paste is over, its data lent until it is let go */
};

/*
 * The paste of one type of a read: the type (a constant of clipboard.c),
 * libkeiland's number, and how it ended (0 with the data libkeiland lends
 * until the paste is let go, else why).
 */
struct shell_clipboard_part {
	const char *type;
	int32_t number;
	enum shell_clipboard_state state;
	int error;
	const void *data;
	size_t length;
};

/*
 * One read of the clipboard under way (clipboard.c): the view that asked,
 * its request's number, and libkeiland's paste of each type that carries it
 * out.  It is answered once every paste is over.  While asking is set, no
 * paste has started: the types wait (WANTED, of at most limit bytes) for the
 * person to say whether the page may read; allowed is set once they said so.
 */
struct shell_clipboard_read {
	int used;
	int asking;
	int allowed;
	size_t limit;
	uint64_t id;
	struct browser_view *view;
	struct shell_clipboard_part parts[SHELL_CLIPBOARD_TYPES];
};

/*
 * A window's reads of the clipboard that wait for their pastes; one lives
 * until its paste ends, the view gives it up or the window closes.
 */
struct shell_clipboard {
	struct shell_clipboard_read reads[SHELL_CLIPBOARD_READS];
};

/*
 * What an application's dispatch heard besides its windows' input: the
 * desktop's appearance changed, and the desktop's language changed (and the
 * one it changed to).
 */
struct shell_app_news {
	int themed;
	int languaged;
	char language[KL_TR_NAME_MAX + 1U];
};

/* Finds the window of the shell that a libkeiland window belongs to (NULL when none does, for a window that is gone). */
typedef struct shell_window *(*shell_window_find)(void *context, struct kl_window *kui);

/* The dispatch's way to a window of the program's own that find does not know (the library's): it hears its input. */
typedef void (*shell_window_other)(void *context, struct kl_window *window, const struct kl_window_event *event);

/* The application and its windows (window.c). */
int shell_app_open(struct kl_app **app, const char *display);
int shell_app_dispatch(struct kl_app *app, int timeout, shell_window_find find, shell_window_other other, void *context, struct shell_latency *latency,
    struct shell_app_news *news);
void shell_app_close(struct kl_app *app);

/* Forgets the closed tabs a removal from the history takes (shell.c). */
struct shell_program;
struct history_erase;
void shell_closed_forget(struct shell_program *program, const struct history_erase *erase);
int shell_window_open(struct shell_window *window, struct kl_app *app, uint32_t width, uint32_t height, const char *title, unsigned present);
int shell_window_pending(const struct shell_window *window);
void shell_window_drop(struct shell_window *window);
void shell_window_drop_text(struct shell_window *window);
int shell_window_take(struct shell_window *window, struct shell_event *event);
void shell_window_title(struct shell_window *window, const char *title);
void shell_window_wheel(struct shell_window *window, int x, int y, int dx, int dy);
uint64_t shell_clock(void);

/* The keys (keys.c). */
void shell_key_names(uint32_t evdev, uint32_t modifiers, const char *typed, struct shell_key_names *names);
uint32_t shell_key_modifiers(uint32_t modifiers);
int shell_key_button(uint32_t button);

/* The titlebar (titlebar.c). */
int shell_titlebar_open(struct shell_titlebar *titlebar, struct shell_window *window);
int shell_titlebar_show(struct shell_titlebar *titlebar, int can_back, int can_forward, const char *path, const char *typed);
void shell_titlebar_progress(struct shell_titlebar *titlebar, int progress);
int shell_titlebar_edit_location(struct shell_titlebar *titlebar);
int shell_titlebar_offer_code(struct shell_titlebar *titlebar, const char *label);
int shell_titlebar_offer_downloads(struct shell_titlebar *titlebar);
int shell_titlebar_take(struct shell_titlebar *titlebar, struct shell_titlebar_event *event);
int shell_titlebar_take_field(struct shell_titlebar *titlebar, struct shell_titlebar_event *event);
void shell_titlebar_typing(struct shell_titlebar *titlebar, struct shell_tab *tab);
struct shell_tab *shell_titlebar_typing_end(struct shell_titlebar *titlebar, struct shell_tab *front);
void shell_titlebar_tab_gone(struct shell_titlebar *titlebar, const struct shell_tab *tab);
int shell_typed_keep(struct shell_typed *typed, const char *location, const char *text);
const char *shell_typed_shown(struct shell_typed *typed, const char *location);
void shell_typed_drop(struct shell_typed *typed);
void shell_titlebar_post(struct shell_titlebar *titlebar, const struct kl_window_event *event);
void shell_titlebar_close(struct shell_titlebar *titlebar);

/* The downloads (downloads.c). */
int shell_downloads_folder(char *folder, size_t size);
void shell_downloads_wake(void *context);
int shell_downloads_round(struct shell_downloads *downloads);
int shell_downloads_show(struct shell_downloads *downloads, struct kl_app *app, struct kl_window *from);

void shell_downloads_card_open(struct shell_downloads_card *card);
void shell_downloads_card_close(struct shell_downloads_card *card);
int shell_downloads_card_round(struct shell_downloads_card *card, struct shell_downloads *downloads, struct kl_text *text, struct shell_render *render,
    enum shell_downloads_block block, uint32_t width, uint32_t height, uint32_t top, unsigned scale, uint64_t now_ms);
void shell_downloads_card_redraw(struct shell_downloads_card *card, const struct shell_downloads *downloads, struct kl_text *text,
    struct shell_render *render, uint64_t now_ms);
int shell_downloads_card_input(struct shell_downloads_card *card, struct shell_downloads *downloads, struct kl_text *text, struct shell_render *render,
    const struct shell_event *event, uint64_t now_ms);
int shell_downloads_card_touch(struct shell_downloads_card *card, struct shell_downloads *downloads, struct kl_text *text, struct shell_render *render,
    const struct shell_touch_event *event, uint64_t now_ms);

void shell_text_shorten(struct kl_text *text, const char *string, unsigned pixels, int width, char *out, size_t size);
void shell_text_fill(char *out, size_t size, const char *pattern, const char *first, const char *second);

/* The menu (menu.c). */
int shell_menu_open(struct shell_menu *menu, struct shell_window *window, int fullscreen);
void shell_menu_refresh(struct shell_menu *menu, int fullscreen, int bar);
int shell_menu_bar(struct shell_menu *menu, const struct kl_menu_entry *rows, size_t count, int x, int y);	/* 0 or errno; a menu of the bar of bookmarks */
int shell_menu_context(struct shell_menu *menu, unsigned edits, const char *link, const char *page_url, int x, int y);	/* 0 or errno; link is NULL away from one; x and y are the window's pixels */
unsigned shell_zoom_next(unsigned zoom, int step);	/* the page's zoom in percent after a step: larger (1), smaller (-1) or its own (0) */
void shell_menu_post(struct shell_menu *menu, const struct kl_window_event *event);
int shell_menu_take(struct shell_menu *menu, uint32_t *item);
void shell_menu_close(struct shell_menu *menu);

/* The sign-in codes of mail (mail.c). */
void shell_mail_open(struct shell_mail *mail, struct kl_app *app);
int shell_mail_round(struct shell_mail *mail, struct browser_view *view, struct shell_titlebar *titlebar, uint64_t now_ms);
int shell_mail_timeout(const struct shell_mail *mail, uint64_t now_ms);
void shell_mail_fill(struct shell_mail *mail, struct browser_view *view, struct shell_titlebar *titlebar);
void shell_mail_field(struct shell_mail *mail, struct browser_view *view, struct shell_titlebar *titlebar, int error);
void shell_mail_move(struct shell_mail *mail, struct shell_titlebar *from);
void shell_mail_close(struct shell_mail *mail, struct shell_titlebar *titlebar);

/* The requests for a security key (security-key.c). */
void shell_keys_open(struct shell_keys *keys, struct kl_app *app);
void shell_keys_start(struct shell_keys *keys, struct kl_window *window, struct browser_view *view, const struct browser_authenticator_request *request);
void shell_keys_round(struct shell_keys *keys);
void shell_keys_close(struct shell_keys *keys);
void shell_keys_abort(struct shell_keys *keys, const struct browser_view *view);
void shell_keys_drop(struct shell_keys *keys, const struct browser_view *view);
enum browser_authenticator_status shell_keys_status(unsigned error);

/* The page's requests for files (files.c). */
void shell_files_start(struct shell_files *files, struct wl_display *display, struct xdg_toplevel *parent, struct browser_view *view, const struct browser_file_request *request);
void shell_files_round(struct shell_files *files);
void shell_files_abort(struct shell_files *files, const struct browser_view *view);
void shell_files_drop(struct shell_files *files, const struct browser_view *view);
int shell_files_open(const struct shell_files *files);

/* The view's clipboard requests (clipboard.c). */
int shell_clipboard_ask(struct shell_clipboard *clipboard, struct kl_window *window, struct browser_view *view, const struct browser_clipboard_request *request);
int shell_clipboard_asking(const struct shell_clipboard *clipboard);
void shell_clipboard_permit(struct shell_clipboard *clipboard, struct kl_window *window, int error);
void shell_clipboard_paste(struct shell_clipboard *clipboard, struct kl_window *window, int32_t number, int code);
void shell_clipboard_close(struct shell_clipboard *clipboard, struct kl_window *window);
void shell_clipboard_fail(struct shell_clipboard *clipboard, struct kl_window *window);
void shell_clipboard_drop(struct shell_clipboard *clipboard, struct kl_window *window, const struct browser_view *view);

/*
 * The drags over the window (drag.c): the view the drag one of its pages
 * started was taken from (NULL: none), whether the drag over the window is
 * that one; the view told of the drag over its page, the page's own drag or
 * one from outside (NULL: none), on_page saying it is over it now; the page's
 * last answer (BROWSER_DRAG_*); whether the drag names URLs and whether it is
 * from another program; and what a drop left the window to open.
 */
struct shell_drag {
	struct browser_view *view;
	int own;
	struct browser_view *over;
	int on_page;
	unsigned answer;
	int has_urls;
	int foreign;
	char *open_urls;
};

/* The drags over the window (drag.c). */
int shell_drag_begin(struct shell_drag *drag, struct kl_window *window, struct browser_view *view, const struct browser_drag *wanted);
void shell_drag_input(struct shell_drag *drag, struct kl_window *window, struct browser_view *under, const struct shell_event *event, float y, uint32_t modifiers);
void shell_drag_answer(struct shell_drag *drag, struct kl_window *window, const struct browser_view *view, unsigned action);
void shell_drag_forget(struct shell_drag *drag);
void shell_drag_view_gone(struct shell_drag *drag, const struct browser_view *view);
/*
 * The files a dropped "text/uri-list" names (drag.c): count paths in one
 * allocation the caller frees (NULL with count 0: it names none).  Returns
 * 0, EINVAL when a file: line is not a path of this machine, or ENOMEM.
 */
int shell_drag_paths(const char *list, size_t length, const char *host, char ***paths, size_t *count);
/*
 * The URLs a drop left for the window to open: NUL-terminated ones one after
 * another, ended by an empty one, freed by the caller; NULL when there are
 * none.
 */
char *shell_drag_take_urls(struct shell_drag *drag);

/* The CPU presenter (present-cpu.c). */
int shell_cpu_open(struct shell_cpu *cpu, struct shell_window *window);
int shell_cpu_resize(struct shell_cpu *cpu, struct shell_window *window);
int shell_cpu_show(struct shell_cpu *cpu, struct shell_window *window, struct shell_video *video, struct shell_cpu_frame *frame, int *dropped);
void shell_cpu_close(struct shell_cpu *cpu);

/* The presenter (present.c). */
VkResult shell_present_open(struct shell_present *present, struct shell_window *window, struct browser_view *view, int fences);
VkResult shell_present_resize(struct shell_present *present, struct browser_view *view, uint32_t width, uint32_t height);
void shell_present_drop(struct shell_present *present, struct browser_view *view);
int shell_present_memory_error(VkResult result);
VkResult shell_present_premultiply(struct shell_present *present, struct browser_view *view, int on);
VkResult shell_present_frame(struct shell_present *present, struct browser_view *view, const struct shell_overlay *strip,
    const struct shell_overlay *bar, const struct shell_overlay *overlay, struct shell_video *video, uint64_t *serial);
int shell_present_fence_take(struct shell_present *present);
int shell_present_fence_signaled(struct shell_present *present, int index);
int shell_present_fence_wait(struct shell_present *present, int index, uint64_t nanoseconds);
void shell_present_commit_wait(struct shell_present *present, uint64_t nanoseconds);
void shell_present_close(struct shell_present *present, struct browser_view *view);
void shell_present_detach(struct shell_present *present, struct browser_view *view);
VkResult shell_present_attach(struct shell_present *present, struct browser_view *view);

/* The drawing thread (render.c). */
int shell_render_init(struct shell_render *render);
void shell_render_select(struct shell_render *render, const struct shell_tab *tab);
void shell_render_frame_wake(struct shell_render *render, const struct shell_tab *tab);
int shell_render_start(struct shell_render *render, struct browser_view *view, struct kl_window *kui, struct shell_present *present,
    void (*wake)(void *context), void *wake_context);
void shell_render_resize(struct shell_render *render, uint32_t width, uint32_t height, int configure, uint32_t serial);
void shell_render_ack(struct shell_render *render);
void shell_render_scroll_follow(struct shell_render *render, int follows);
int shell_render_scroll_asked(struct shell_render *render);
unsigned long shell_render_commits(struct shell_render *render);
void shell_render_scroll_answer(struct shell_render *render, unsigned long commits, int moved);
void shell_render_scroll_ask(struct shell_render *render);
struct shell_cpu_frame *shell_render_cpu_frame(struct shell_render *render, int *fresh);
int shell_render_status(struct shell_render *render, unsigned long *shown, uint32_t *width, uint32_t *height, double *drawn, uint64_t *shown_us);
void shell_render_overlay(struct shell_render *render, const uint32_t *pixels, uint32_t width, uint32_t height, int top);
void shell_render_overlay_right(struct shell_render *render, const uint32_t *pixels, uint32_t width, uint32_t height, int top, int right);
uint64_t shell_render_card_us(struct shell_render *render);
void shell_render_place_overlay(const struct shell_overlay *overlay, uint32_t width, uint32_t height, struct kl_rect *place);
void shell_render_strip(struct shell_render *render, const uint32_t *pixels, uint32_t width, uint32_t height);
void shell_render_bar(struct shell_render *render, const uint32_t *pixels, uint32_t width, uint32_t height);
void shell_render_stop(struct shell_render *render, void (*pump)(void *context), void *context);
void shell_render_close(struct shell_render *render);
void shell_render_presented(struct shell_render *render, uint64_t copied_bytes);
void shell_render_redraw(struct shell_render *render);
void shell_render_video_release(struct shell_render *render);

/* The video under the window (video.c). */
void shell_video_open(struct shell_video *video, struct shell_window *window, struct browser_view *view, struct shell_present *present,
    struct shell_render *render, void (*wake)(void *context), void *wake_context);
void shell_video_caps(struct shell_video *video);
void shell_video_close(struct shell_video *video);
void shell_video_wake(void *context);
int shell_video_gpu_layers(struct shell_video *video);
void shell_video_gpu_sent(struct shell_video *video, int fence, int presented);
int shell_video_gpu_step(struct shell_video *video, int *redraw);
int shell_video_gpu_deadline(const struct shell_video *video);
void shell_video_cpu_layers(struct shell_video *video, struct shell_video_frame *frame);
void shell_video_cpu_merge(struct shell_video_frame *from, struct shell_video_frame *to);
void shell_video_cpu_place(struct shell_video *video, struct shell_video_frame *frame);
void shell_video_cpu_placed(struct shell_video *video);
int shell_video_cpu_step(struct shell_video *video);
void shell_video_frame_release(struct shell_video_frame *frame);

/* The question about a page that does not respond (prompt.c). */
void shell_prompt_catalogs(const char *language);
void shell_prompt_open(struct shell_prompt *prompt, const struct browser_fonts *fonts);
int shell_prompt_round(struct shell_prompt *prompt, struct browser_view *view, struct shell_render *render, uint64_t now_ms);
int shell_prompt_input(struct shell_prompt *prompt, struct browser_view *view, struct shell_render *render, const struct shell_event *event,
    uint64_t now_ms);
void shell_prompt_resize(struct shell_prompt *prompt, struct shell_render *render, uint32_t width, uint32_t height, unsigned scale,
    uint64_t now_ms);
void shell_prompt_redraw(struct shell_prompt *prompt, struct shell_render *render, uint64_t now_ms);
void shell_prompt_about(struct shell_prompt *prompt, struct shell_render *render, uint64_t now_ms);
int shell_prompt_clipboard(struct shell_prompt *prompt, struct browser_view *view, struct shell_render *render,
    void (*asked)(void *context, int error), void *context, uint64_t now_ms);
int shell_prompt_quit(struct shell_prompt *prompt, struct shell_render *render, int *quit, uint64_t now_ms);
int shell_prompt_resubmit(struct shell_prompt *prompt, struct browser_view *view, struct shell_render *render, uint64_t id, uint64_t now_ms);
void shell_prompt_resubmit_dismiss(struct shell_prompt *prompt, struct shell_render *render, const struct browser_view *view,
    int withdrawn);
void shell_prompt_dismiss(struct shell_prompt *prompt, struct shell_render *render);
int shell_prompt_bookmark(struct shell_prompt *prompt, struct shell_render *render, const char *title, int known, int error,
    void (*asked)(void *context, int error), void *context, uint64_t now_ms);	/* 0, or EPERM with another card */
void shell_prompt_bookmark_dismiss(struct shell_prompt *prompt, struct shell_render *render);
void shell_bookmark_add(struct shell_bookmarking *mark, const char *url, const char *title, uint64_t now_ms);	/* url NULL: no page to keep */
void shell_bookmark_added(struct shell_bookmarking *mark, int error, uint32_t made, uint64_t now_ms);
void shell_prompt_language(struct shell_prompt *prompt, struct shell_render *render);
void shell_prompt_take_fingers(struct shell_prompt *prompt, struct shell_touch *touch);
int shell_prompt_touch(struct shell_prompt *prompt, struct browser_view *view, struct shell_render *render,
    const struct shell_touch_event *event, uint64_t now_ms);
void shell_prompt_switch(struct shell_prompt *prompt, struct shell_render *render);
void shell_prompt_close(struct shell_prompt *prompt);

/* notice.c: how to leave a page's full screen, told at the window's top for a few seconds. */
enum shell_notice_change shell_notice_step(struct shell_notice_rule *rule, int page, int card, uint64_t now_ms, int *timeout);
int shell_notice_round(struct shell_notice *notice, struct kl_text *text, struct browser_view *view, struct shell_render *render,
    int page, int card, int touch, uint32_t width, unsigned scale, uint64_t now_ms);
void shell_notice_close(struct shell_notice *notice);

/* The bar that looks for words in the page (find.c). */
void shell_find_select(struct shell_find *find, struct shell_find_page *page);
void shell_find_ask(struct shell_find *find, int step);
void shell_find_told(struct shell_find *find, struct shell_find_page *page, const struct browser_find *found);
void shell_find_redraw(struct shell_find *find);
void shell_find_let_go(struct shell_find *find);
int shell_find_at(const struct shell_find *find, int x, int y);
int shell_find_input(struct shell_find *find, const struct shell_event *event, int held, uint64_t now_ms);
int shell_find_touch(struct shell_find *find, const struct shell_touch_event *event, uint64_t now_ms);
int shell_find_round(struct shell_find *find, struct browser_view *view, struct kl_text *text, struct shell_render *render,
    uint32_t width, unsigned scale, uint32_t top, uint64_t now_ms);
void shell_find_caret(struct shell_find *find, struct kl_window *window);
void shell_find_close(struct shell_find *find);

/* The row of a window's tabs (tabs.c). */
void shell_tabs_init(struct shell_tab_row *row, struct kl_text *text);
void shell_tabs_release(struct shell_tab_row *row);
uint32_t shell_tabs_height(unsigned scale);
void shell_tabs_resize(struct shell_tab_row *row, uint32_t width, unsigned scale);
void shell_tabs_set(struct shell_tab_row *row, unsigned count, unsigned front);
void shell_tabs_label(struct shell_tab_row *row, unsigned index, const char *label);
void shell_tabs_redraw(struct shell_tab_row *row);
void shell_tabs_hit(const struct shell_tab_row *row, int x, int y, int pointed, struct shell_tabs_hit *hit);
void shell_tabs_motion(struct shell_tab_row *row, int x, int y);
void shell_tabs_leave(struct shell_tab_row *row);
int shell_tabs_button(struct shell_tab_row *row, int x, int y, uint32_t button, int pressed, int pointed, unsigned *index);
unsigned shell_tabs_after_close(unsigned count, unsigned closed);
void shell_tabs_cancel(struct shell_tab_row *row);
const uint32_t *shell_tabs_draw(struct shell_tab_row *row);
void shell_tabs_name(const char *title, const char *url, char *out, size_t size);

/* The bar of bookmarks (bookmark-bar.c). */
void shell_bar_init(struct shell_bar *bar, struct kl_text *text);
void shell_bar_release(struct shell_bar *bar);
uint32_t shell_bar_height(unsigned scale);
void shell_bar_resize(struct shell_bar *bar, uint32_t width, unsigned scale);
void shell_bar_set(struct shell_bar *bar, const struct bookmark_list *bookmarks);
void shell_bar_redraw(struct shell_bar *bar);
int shell_bar_hit(const struct shell_bar *bar, int x, int y);
void shell_bar_motion(struct shell_bar *bar, int x, int y);
void shell_bar_leave(struct shell_bar *bar);
void shell_bar_press(struct shell_bar *bar, int x, int y);
int shell_bar_let_go(struct shell_bar *bar, int x, int y);
void shell_bar_cancel(struct shell_bar *bar);
const struct bookmark *shell_bar_item(const struct shell_bar *bar, int item);
int shell_bar_left(const struct shell_bar *bar, int item);
const uint32_t *shell_bar_draw(struct shell_bar *bar);
void shell_bar_menu_folder(struct shell_bar_menu *menu, const struct bookmark_list *list, uint32_t folder);
void shell_bar_menu_rest(struct shell_bar_menu *menu, const struct bookmark_list *list, unsigned from);

/* The diagnostic clock of the window's thread (latency.c). */
int shell_latency_start(struct shell_latency *latency, struct kl_app *app);
void shell_latency_take(struct shell_latency *latency);
void shell_latency_stop(struct shell_latency *latency);

/* The counters of the diagnostic lines (stats.c). */
int shell_stats_open(struct shell_stats *stats);
int shell_stats_round(struct shell_stats *stats, struct shell_marks *marks, struct browser_view *view, struct shell_render *render, uint64_t now_us);
void shell_stats_line(struct shell_stats *stats, struct browser_view *view, struct shell_render *render, const char *word);

/* The script of the window's input for the tests (autopilot.c). */
int shell_autopilot_open(struct shell_autopilot **autopilot);
int shell_autopilot_round(struct shell_autopilot *autopilot, struct shell_window *window, struct browser_view *view, uint64_t now_us, unsigned opened,
    unsigned *requests);
unsigned shell_autopilot_target(const struct shell_autopilot *autopilot);
void shell_autopilot_shot(const struct shell_autopilot *autopilot, const uint32_t *pixels, uint32_t width, uint32_t height, const char *from, int error);
void shell_autopilot_load(struct shell_autopilot *autopilot, enum browser_load_state load);
void shell_autopilot_committed(struct shell_autopilot *autopilot);
void shell_autopilot_rect(struct shell_autopilot *autopilot, const char *text, size_t length);
void shell_autopilot_close(struct shell_autopilot *autopilot);

#endif
