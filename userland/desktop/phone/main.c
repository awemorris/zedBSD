/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Phone's window (phone.h): a libkeiland application with one window that
 * shows the view (view.c), its menu (File: Quit; Conversation: Call, Send
 * Message, Attach File...), and the view's input.  Ctrl+Q quits.
 *
 * The contacts and their timelines are read from ~/Documents/Phone at the
 * start (store.c).  What the view asks the window carries out: a message
 * written is kept as "sending" and sent through the compositor's phone
 * (kl_system_phone_send), its state kept as the phone tells it; a call is
 * made and kept with how it ended; a new contact is kept; a contact's
 * messages are marked read when it is shown.  A message that comes is kept
 * under its sender's contact (a new one for a number not known) and told as a
 * notification.  What happens is logged on standard error as "PHONE" lines
 * for the tests, never the numbers or the words.
 *
 * The paired phone's messages: this program listens (kl_system_phone_listen)
 * and brings them in page by page (kl_system_phone_sync) when it starts, when
 * the phone's messages become ready, after a drop, every five minutes while
 * the phone tells no new message, and over the last seven days once a day;
 * how far it came is kept (sync/bt-<address>.state), advanced only by a
 * synchronisation that ended well.  A message that came by itself is kept and
 * told; one of a synchronisation is kept and not told.  Texts go to the
 * paired phone as SMS (kl_system_phone_send_text); one the phone may or may
 * not have sent is kept as unknown, and one still not sent an hour later,
 * after one more synchronisation, failed.  Messages read here are marked read
 * on the phone.
 *
 *   phone [--width=N] [--height=N] [--timeout-s=N] [--peer NUMBER]
 */

#include "phone.h"

#include "userland/desktop/paths.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The fonts, the window's first size, and the longest wait for input. */
#define PH_FONT			KEILAND_DATADIR "/fonts/keiland.ttf"
#define PH_FALLBACK_FONT	KEILAND_DATADIR "/fonts/keiland-fallback.ttf"
#define PH_WIDTH		980U
#define PH_HEIGHT		660U
#define PH_IDLE_MS		1000
#define PH_MOVING_MS		10

/* The most glass panels of a frame. */
#define PH_PANELS_MAX		4U

/* The key Q, which quits with Ctrl. */
#define PH_KEY_Q		16U

/* The most requests to the phone waiting for their states, and the folder of the store under the home. */
#define PH_PENDING_MAX		32U
#define PH_STORE_FOLDER		"Documents/Phone"

/* The backends in kl_phone_link (the compositor's phone.backend): none and the paired phone; and the paired phone's messages off and ready. */
#define PH_BACKEND_NONE		0U
#define PH_BACKEND_BLUETOOTH	2U
#define PH_MESSAGES_OFF		0U
#define PH_MESSAGES_READY	2U

/* The most entries of the window's menu. */
#define PH_MENU_MAX		32U

/* What the app says when no phone is set up, and when the paired phone is not connected. */
#define PH_NOTICE_SET_UP	"No phone is set up: in Settings, Bluetooth, press Use as phone on your phone."
#define PH_NOTICE_NOT_LINKED	"The phone is not connected: turn its Bluetooth on and keep it near. Settings, Bluetooth shows its state."

/* The synchronisations (bits of what is wanted): over the mark, the five minutes', the last seven days'. */
#define PH_SYNC_NORMAL		1U
#define PH_SYNC_QUICK		2U
#define PH_SYNC_DEEP		4U
#define PH_SYNC_CALLS 8U
#define PH_SYNC_CONTACTS 16U

/* A page's items, a first synchronisation's days and limit, the overlaps (seconds) and the waits. */
#define PH_SYNC_COUNT		32U
#define PH_SYNC_FIRST_DAYS	30
#define PH_SYNC_FIRST_LIMIT	500U
#define PH_DAY_SECONDS		86400
#define PH_QUICK_OVERLAP	600
#define PH_QUICK_SECONDS	300
#define PH_DEEP_DAYS		7
#define PH_SYNC_ANSWER_US	180000000U
#define PH_SYNC_TRIES		3U
#define PH_SYNC_RETRY_SECONDS	600
#define PH_STALE_SECONDS	3600
#define PH_CHECK_SECONDS	60

/* The handles kept for marking read on the phone, and the marks waiting. */
#define PH_HANDLES_MAX		256U
#define PH_MARKS_MAX		64U

/*
 * A synchronisation of the paired phone's messages: what is wanted next
 * (PH_SYNC_* bits), the kind running (0 for none), its page's request (0
 * while none is asked) and when it was asked, when it started (UNIX
 * seconds), its since, limit and cursor, the items of the page taken,
 * whether it is the first (no mark), whether a folder's limit stopped it,
 * whether a drop came meanwhile, the pages that came short in a row and
 * when to try again, when the last one started and ended well, when the
 * next five minutes' one is due and the next look at the deep one.
 */
struct ph_sync {
	unsigned wanted;
	unsigned running;
	unsigned what;
	int force_contacts;
	int store_failed;
	char address[KL_BLUETOOTH_ADDRESS_MAX];
	uint32_t request;
	uint64_t asked_us;
	int64_t started;
	int64_t since;
	unsigned limit;
	char cursor[KL_PHONE_CURSOR_MAX];
	unsigned items;
	int first;
	int capped;
	int again;
	unsigned short_pages;
	time_t retry_at;
	int64_t last_start;
	time_t last_done;
	time_t next_quick;
	time_t deep_check_at;
};

/* A key's handle on the phone for this session of its messages (mark_read). */
struct ph_handle {
	char key[KL_PHONE_KEY_MAX];
	char handle[KL_PHONE_HANDLE_MAX];
};

/*
 * The window's state: the application, the window and its input, the
 * frame (its pixels, size and canvas), the text and the style, the view,
 * whether a frame is due, the window changed size, or something moves, and
 * whether the glass was decided.
 */
struct ph_window {
	struct kl_app *app;
	struct kl_window *window;
	struct kl_ui *ui;
	uint32_t *pixels;
	uint32_t width;
	uint32_t height;
	uint32_t logical_width;
	uint32_t logical_height;
	unsigned scale;
	struct kl_canvas canvas;
	int canvas_made;
	struct kl_text text;
	struct kl_style style;
	struct ph_view view;
	int dirty;

	/*
	 * Only the lit widget changed since the last frame: the next frame is
	 * drawn within the parts kl_ui_take_frame gives, when nothing else
	 * changed (dirty draws the whole window).
	 */
	int lit_changed;

	/* The pointer's buttons held now: while one is, a motion that moves a held widget draws the whole window (a drag); otherwise only one that lights another widget draws its part. */
	unsigned buttons_held;
	int resized;
	/* Whether the last frame was not shown for the compositor still reading every buffer (it is drawn again after the next dispatch). */
	int present_busy;
	int moving;
	int glass_decided;

	/* The viewers started, processes of the application (NULL: a free slot); each slot is freed when its viewer ends. */
	struct kl_process *viewers[16];

	/* The second of the call's time drawn last. */
	uint64_t call_second;

	/*
	 * The compositor's phone (NULL when the compositor has none), and the
	 * requests sent that wait for their states: the request's number, the
	 * item it is about by its serial, and whether it is a text of
	 * kl_system_phone_send_text (a request of 0 is a free row).
	 */
	struct kl_file_chooser *chooser;
	/* The media picker open for the plus's photos and videos (NULL when none); one of the two at a time answers for chooser_contact. */
	struct kl_media_picker *picker;
	char *chooser_contact;
	struct kl_system *system;
	/* The imports of media into the library under way or waiting to begin, in their order. */
	struct ph_import *imports;
	struct ph_pending {
		uint32_t request;
		unsigned long serial;
		int text;
	} pending[PH_PENDING_MAX];

	/*
	 * The paired phone's messages: whether the compositor carries them,
	 * the link as last told (link_known 0 before), the synchronisation,
	 * the handles of the keys seen (a ring by handle_next), the handles
	 * waiting to be marked read on the phone and the request of the one
	 * under way (0 for none), when the texts not sent are next looked at,
	 * and when the synchronisation for them was asked (0 for none).
	 */
	int phone_sync;
	struct kl_phone_link link;
	int link_known;
	struct ph_sync sync;
	struct ph_handle handles[PH_HANDLES_MAX];
	unsigned handle_next;
	char marks[PH_MARKS_MAX][KL_PHONE_HANDLE_MAX];
	unsigned mark_count;
	uint32_t mark_request;
	time_t stale_check_at;
	time_t stale_sync_at;

	/* The one Phone of the user, which later starts hand their number to (NULL when this one runs on its own). */
	struct kl_instance *instance;
};

/* The window's menu. */
static const struct kl_menu_entry ph_menu[] = {
    {1U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "File", 0U, KL_MENU_ROLE_NONE, 0U, 0U},
    {2U, 1U, KL_MENU_ITEM_NORMAL, "Quit Phone", PH_ACTION_QUIT, KL_MENU_ROLE_QUIT, KL_MENU_CTRL, 'q'},
    {3U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "Conversation", 0U, KL_MENU_ROLE_NONE, 0U, 0U},
    {4U, 3U, KL_MENU_ITEM_NORMAL, "Call", PH_ACTION_CALL, KL_MENU_ROLE_NONE, 0U, 0U},
    {5U, 3U, KL_MENU_ITEM_NORMAL, "Send Message", PH_ACTION_SEND, KL_MENU_ROLE_NONE, 0U, 0U},
    {6U, 3U, KL_MENU_ITEM_NORMAL, "Attach File...", PH_ACTION_ATTACH, KL_MENU_ROLE_NONE, 0U, 0U},
    {8U, 3U, KL_MENU_ITEM_NORMAL, "Attach Photo or Video...", PH_ACTION_ATTACH_MEDIA, KL_MENU_ROLE_NONE, 0U, 0U},
    {7U, 3U, KL_MENU_ITEM_NORMAL, "Sync Now", PH_ACTION_SYNC, KL_MENU_ROLE_NONE, 0U, 0U},
    {9U, 3U, KL_MENU_ITEM_NORMAL, "Edit Contact...", PH_ACTION_EDIT, KL_MENU_ROLE_NONE, 0U, 0U},
    {10U, 3U, KL_MENU_ITEM_NORMAL, "Delete Contact", PH_ACTION_DELETE, KL_MENU_ROLE_NONE, 0U, 0U}};

int main(int argc, char **argv);
static int ph_parse(int argc, char **argv, unsigned *width, unsigned *height, unsigned *timeout, const char **peer);
static int ph_loop(struct ph_window *phone, unsigned timeout);
static void ph_input(struct ph_window *phone, const struct kl_window_event *event);
static void ph_handed_over(struct ph_window *phone);
static void ph_words_open(const char *language);
static void ph_language(struct ph_window *phone, const char *language);
static void ph_menu_show(struct ph_window *phone);
static void ph_show_number(struct ph_window *phone, const char *number);
static int ph_resize(struct ph_window *phone);
static double ph_units(unsigned scale, double pixels);
static int ph_pixel(int units, unsigned scale);
static void ph_logical_size(struct ph_window *phone);
static void ph_part_pixels(const struct ph_window *phone, const struct kl_rect *logical, unsigned count, struct kl_rect *pixels);
static void ph_draw(struct ph_window *phone, uint64_t now_us);
static void ph_pane_finish(struct ph_window *phone, uint64_t now_us, int save_all);
static int ph_wait(const struct ph_window *phone, uint64_t now_us);
static void ph_store_start(void);
static void ph_phone_round(struct ph_window *phone);
static void ph_received(struct ph_window *phone, const struct kl_phone_event *event);
static void ph_status(struct ph_window *phone, uint32_t request, unsigned state, int failed);
static void ph_media_choose(struct ph_window *phone, long contact);
static void ph_send_media(struct ph_window *phone, long contact, int paired);
static void ph_calls(struct ph_window *phone);
static void ph_call_ask(struct ph_window *phone, unsigned ask, const char *argument);
static void ph_media_picked(void *data, struct kl_media_picker *picker, unsigned result, const struct kl_media_item *items, size_t count);
static int ph_media_thumbnail(void *data, const char *path, int side, struct kl_image *image);
static int ph_attach_contact(struct ph_window *phone, long contact);
static void ph_file_choose(struct ph_window *phone, long contact);
static void ph_file_chosen(void *data, struct kl_file_chooser *chooser, unsigned result, const char *path, size_t filter);
static void ph_media_drop(struct ph_window *phone);
static int ph_media_image(struct ph_view *view, const char *bytes, size_t length, const char *contact);
static void ph_requests(struct ph_window *phone);
static void ph_imports_add(struct ph_window *phone, struct ph_import *import);
static void ph_imports_pump(struct ph_window *phone);
static void ph_imports_taken(struct ph_window *phone);
static void ph_imports_failed(struct ph_window *phone, const struct ph_import *import, int error);
static void ph_imports_free(struct ph_window *phone);
static void ph_open_media(struct ph_window *phone, const struct ph_request *request);
static void ph_open_link(struct ph_window *phone, const char *link);
static void ph_context_menu(struct ph_window *phone, double x, double y);
static void ph_viewer_ended(struct ph_window *phone, struct kl_process *process);
static void ph_send(struct ph_window *phone, long contact);
static void ph_call(struct ph_window *phone, long contact);
static void ph_save_contact(struct ph_window *phone);
static void ph_change_contact(struct ph_window *phone);
static void ph_delete_contact(struct ph_window *phone, long contact);
static void ph_menu_state(struct ph_window *phone);
static void ph_remember(struct ph_window *phone, uint32_t request, unsigned long serial, int text);
static void ph_result(struct ph_window *phone, uint32_t request, int error);
static void ph_items(struct ph_window *phone);
static void ph_item(struct ph_window *phone, const struct kl_phone_item *item);
static void ph_link(struct ph_window *phone);
static int ph_paired(const struct ph_window *phone);
static void ph_sync_want(struct ph_window *phone, unsigned kind);
static void ph_sync_start(struct ph_window *phone);
static void ph_sync_page(struct ph_window *phone);
static void ph_sync_answer(struct ph_window *phone, int error);
static void ph_sync_end(struct ph_window *phone, int succeeded);
static void ph_sync_timers(struct ph_window *phone);
static void ph_stale_texts(struct ph_window *phone);
static void ph_handle_keep(struct ph_window *phone, const char *key, const char *handle);
static const char *ph_handle_of(const struct ph_window *phone, const char *key);
static void ph_mark_add(struct ph_window *phone, const char *handle);
static void ph_mark_next(struct ph_window *phone);
static void ph_read_conversation(struct ph_window *phone, long contact);

/*
 * Runs Phone.
 */
int
main(
	int argc,
	char **argv)
{
	struct kl_window_options window_options;
	struct kl_app_options app_options;
	static struct ph_window phone;
	char request[KL_INSTANCE_REQUEST_MAX];
	const char *peer;
	unsigned capabilities;
	unsigned timeout;
	unsigned width;
	unsigned height;
	int status;
	int length;
	int error;

	/* The command line. */
	status = ph_parse(argc, argv, &width, &height, &timeout, &peer);
	if (status != 0) {
		fprintf(stderr, "usage: phone [--width=N] [--height=N] [--timeout-s=N] [--peer NUMBER]\n");
		return 2;
	}

	/* One Phone, since two would each keep their own copy of the conversations: a later start hands its number to the one that runs and ends. */
	request[0] = '\0';
	if (peer != NULL) {
		length = snprintf(request, sizeof(request), "%s", peer);
		if (length < 0 || (size_t)length >= sizeof(request))
			request[0] = '\0';
	}

	/* Without the socket this one runs on its own. */
	error = kl_instance_open("phone", request, &phone.instance);
	if (error != 0) {
		ph_log("INSTANCE alone errno=%d", error);
	} else if (phone.instance == NULL) {
		ph_log("DONE reason=handed-over");
		return 0;
	}

	/* The fonts; without them the view shows no words. */
	error = kl_text_open(&phone.text, PH_FONT, PH_FALLBACK_FONT);
	if (error != 0)
		ph_log("FONT missing error=%d", error);

	/* The contacts and their timelines, then the view's state with any saved column width loaded. */
	ph_store_start();
	error = ph_view_init(&phone.view);
	if (error != 0) {
		ph_log("FAILED operation=view error=%d", error);
		return 1;
	}
	pn_keep_load(&phone.view.panes, "phone");

	/* A number asked (a notification's click): its conversation shown. */
	if (peer != NULL)
		ph_show_number(&phone, peer);

	/* The application. */
	memset(&app_options, 0, sizeof(app_options));
	app_options.application = "phone";
	phone.app = kl_app_open(&app_options);
	if (phone.app == NULL) {
		ph_log("FAILED operation=app error=%d", errno);
		ph_view_release(&phone.view);
		return 1;
	}

	/* Its words, in the user's language. */
	ph_words_open(kl_app_language(phone.app));

	/* Its window, and the input of its frames. */
	memset(&window_options, 0, sizeof(window_options));
	window_options.title = kl_tr("Phone");
	window_options.width = width;
	window_options.height = height;
	window_options.present = KL_PRESENT_VULKAN;
	phone.window = kl_app_window_create(phone.app, &window_options);
	phone.ui = kl_ui_create();
	if (phone.window == NULL || phone.ui == NULL) {
		ph_log("FAILED operation=window error=%d", errno);
		kl_ui_destroy(phone.ui);
		kl_app_close(phone.app);
		ph_view_release(&phone.view);
		return 1;
	}

	/* Follow the compositor's scale. */
	error = kl_window_follow_scale(phone.window);
	if (error != 0)
		ph_log("SCALE follow=refused errno=%d", error);
	phone.scale = kl_window_scale(phone.window);
	if (phone.scale == 0U)
		phone.scale = KL_SCALE_BASE;
	kl_ui_set_scale(phone.ui, phone.scale);

	/*
	 * The pointer's motions merged, and each frame drawn once the
	 * compositor took the last one: the pointer crossing the view while a
	 * frame is on its way draws its latest place once, not a frame queued
	 * for every widget it crossed (the Pi 4).
	 */
	error = kl_window_set_pacing(phone.window, KL_PACING_MOTION | KL_PACING_FRAME, 0U);
	ph_log("PACING motion=1 frame=1 errno=%d", error);

	/* The draft accepts media files, PNG images and plain text without sending. */
	(void)kl_window_accept_drops(phone.window, KL_DROP_URIS | KL_DROP_IMAGE | KL_DROP_TEXT);

	/* The menu and the style (opaque until the first frame finds whether the window can stand on glass). */
	ph_menu_show(&phone);
	phone.style.text = &phone.text;
	phone.style.theme = kl_theme_default();
	phone.style.glass = 0;
	phone.view.glass = 0;

	/* The later starts' numbers come as the application's events. */
	if (phone.instance != NULL) {
		error = kl_instance_bind(phone.instance, phone.app);
		if (error != 0)
			ph_log("INSTANCE bind errno=%d", error);
	}

	/* The compositor's phone, and its messages of the paired phone heard. */
	phone.system = kl_app_system(phone.app);
	if (phone.system != NULL) {
		capabilities = kl_system_capabilities(phone.system);
		if ((capabilities & KL_SYSTEM_HAS_PHONE) == 0U)
			phone.system = NULL;
		if ((capabilities & KL_SYSTEM_HAS_PHONE_SYNC) != 0U && phone.system != NULL) {
			error = kl_system_phone_listen(phone.system, 1U);
			if (error == 0)
				phone.phone_sync = 1;
		}
	}

	/* The log the tests read. */
	ph_log("SYSTEM phone=%d sync=%d", phone.system != NULL, phone.phone_sync);

	/* The loop until the window closes, flushing any deferred pane width save on exit. */
	status = ph_loop(&phone, timeout);
	ph_pane_finish(&phone, kl_clock_us(), 1);

	/* The selector must stop using its parent connection before the application closes. */
	kl_file_chooser_destroy(phone.chooser);
	kl_media_picker_destroy(phone.picker);
	free(phone.chooser_contact);

	/* Everything goes; imports not answered leave no temporary originals. */
	ph_imports_free(&phone);
	kl_ui_destroy(phone.ui);
	if (phone.canvas_made)
		kl_canvas_release(&phone.canvas);
	free(phone.pixels);
	kl_instance_close(phone.instance);
	kl_app_close(phone.app);
	ph_view_release(&phone.view);
	kl_text_close(&phone.text);
	ph_store_close();

	/* Reports how the loop ended. */
	if (status != 0)
		return 1;

	/* Succeeded: the window closed. */
	return 0;
}

/*
 * Writes a log line for the tests on standard error.
 */
void
ph_log(
	const char *format,
	...)
{
	va_list arguments;

	/* The line. */
	va_start(arguments, format);
	fputs("PHONE ", stderr);
	vfprintf(stderr, format, arguments);
	fputc('\n', stderr);
	va_end(arguments);
}

/*
 * Reads the command line; nonzero when it cannot be read.
 */
static int
ph_parse(
	int argc,
	char **argv,
	unsigned *width,
	unsigned *height,
	unsigned *timeout,
	const char **peer)
{
	int index;
	int same;

	/* The defaults. */
	*width = PH_WIDTH;
	*height = PH_HEIGHT;
	*timeout = 0U;
	*peer = NULL;

	/* Each argument. */
	for (index = 1; index < argc; index++) {
		/* The width. */
		same = strncmp(argv[index], "--width=", 8U);
		if (same == 0) {
			*width = (unsigned)strtoul(argv[index] + 8, NULL, 10);
			continue;
		}

		/* The height. */
		same = strncmp(argv[index], "--height=", 9U);
		if (same == 0) {
			*height = (unsigned)strtoul(argv[index] + 9, NULL, 10);
			continue;
		}

		/* The timeout. */
		same = strncmp(argv[index], "--timeout-s=", 12U);
		if (same == 0) {
			*timeout = (unsigned)strtoul(argv[index] + 12, NULL, 10);
			continue;
		}

		/* The number whose conversation is shown (the next argument). */
		same = strcmp(argv[index], "--peer");
		if (same == 0 && index + 1 < argc) {
			index++;
			*peer = argv[index];
			continue;
		}

		/* An argument not known. */
		return -1;
	}

	/* A window needs a size. */
	if (*width == 0U || *height == 0U)
		return -1;

	/* Succeeded: the command line is read. */
	return 0;
}

/*
 * Runs the window until it closes, Quit or the timeout; nonzero when
 * something failed.
 */
static int
ph_loop(
	struct ph_window *phone,
	unsigned timeout)
{
	struct kl_app_event event;
	uint64_t started;
	uint64_t now;
	uint64_t second;
	unsigned pane_flags;
	unsigned cursor;
	int changed;
	int status;
	int taken;
	int moved;
	int wait;

	/* The first frame. */
	status = ph_resize(phone);
	if (status != 0)
		return -1;
	ph_log("READY width=%u height=%u", phone->width, phone->height);

	/* Each round: the input, then a frame when something changed. */
	started = kl_clock_us();
	for (;;) {
		/* Waits for the compositor, or for the time something moves. */
		now = kl_clock_us();
		wait = ph_wait(phone, now);
		status = kl_app_dispatch(phone->app, wait);
		if (status != 0) {
			ph_log("DONE reason=disconnected");
			return 0;
		}

		/* The window's input and the actions of its menu. */
		for (;;) {
			taken = kl_app_take(phone->app, &event);
			if (!taken)
				break;

			/* The desktop's appearance changed: the theme's colours are new, the window is drawn again. */
			if (event.kind == KL_APP_THEME) {
				phone->dirty = 1;
				continue;
			}

			/* The user's language changed: the words follow it. */
			if (event.kind == KL_APP_LANGUAGE) {
				ph_language(phone, event.language);
				continue;
			}

			/* A later start handed over its number. */
			if (event.kind == KL_APP_INSTANCE) {
				ph_handed_over(phone);
				continue;
			}

			/* A viewer ended: its slot is free. */
			if (event.kind == KL_APP_PROCESS && (event.ready & KL_PROCESS_READY_EXIT) != 0U) {
				ph_viewer_ended(phone, event.process);
				continue;
			}

			/* Another window's event is not this one's. */
			if (event.kind != KL_APP_WINDOW || event.window != phone->window)
				continue;

			/* An action of the menu, or input. */
			if (event.input.kind == KL_WINDOW_ACTION) {
				ph_view_action(&phone->view, event.input.code, kl_clock_us());
				phone->dirty = 1;
			} else {
				ph_input(phone, &event.input);
			}
		}

		/* The phone's events, and what the view asked. */
		ph_phone_round(phone);
		ph_requests(phone);

		/* A conversation with a new item goes to the top, once no request holds a row's number. */
		moved = ph_view_sort(&phone->view);
		if (moved)
			phone->dirty = 1;

		/* The previews keiland-preview has made meanwhile. */
		changed = ph_view_media_follow();
		if (changed)
			phone->dirty = 1;

		/* The end: the window closed or Quit. */
		now = kl_clock_us();
		if (phone->view.quit) {
			ph_log("DONE reason=close");
			return 0;
		}

		/* The timeout, when one was given. */
		if (timeout != 0U && now - started >= (uint64_t)timeout * 1000000U) {
			ph_log("DONE reason=timeout");
			return 0;
		}

		/* A new size. */
		if (phone->resized) {
			phone->resized = 0;
			status = ph_resize(phone);
			if (status != 0)
				return -1;
		}

		/* Another day: the items' days from today ("Yesterday" for what was today).  The time is only looked at when the loop wakes, which it does each second. */
		changed = ph_store_redate(time(NULL));
		if (changed)
			phone->dirty = 1;

		/* The view's notice gone: drawn without it. */
		if (phone->view.notice != NULL && now >= phone->view.notice_until) {
			phone->view.notice = NULL;
			phone->dirty = 1;
		}

		/* A call on: drawn again at each new second of its time. */
		if (phone->view.call_since_us != 0U && now >= phone->view.call_since_us) {
			second = (now - phone->view.call_since_us) / 1000000U;
			if (second != phone->call_second) {
				phone->call_second = second;
				phone->dirty = 1;
			}
		}

		/* Advances pane timers (delayed keyboard saves and reset redraws). */
		pane_flags = pn_tick(&phone->view.panes, phone->ui, now);
		if ((pane_flags & PN_WHOLE) != 0U)
			phone->dirty = 1;
		if ((pane_flags & PN_PART) != 0U)
			phone->lit_changed = 1;

		/* The pointer's shape follows the gap under it; the same shape again sends nothing. */
		cursor = pn_cursor(&phone->view.panes);
		(void)kl_window_set_cursor(phone->window, cursor);

		/* A frame, any due pane save or drag report, then what its buttons asked. */
		ph_draw(phone, now);
		ph_pane_finish(phone, now, 0);
		ph_requests(phone);
	}
}

/*
 * Gives one input of the window to the view's widgets, or takes it as a
 * key of the window.
 */
static void
ph_input(
	struct ph_window *phone,
	const struct kl_window_event *event)
{
	struct kl_window_event axis;
	unsigned pane_flags;
	int redraw;
	int taken;

	/* Ctrl+Q quits even while a divider drag is active. */
	if (event->kind == KL_WINDOW_KEY &&
	    event->pressed &&
	    (event->modifiers & KL_MOD_CTRL) != 0U &&
	    event->code == PH_KEY_Q) {
		phone->view.quit = 1;
		return;
	}

	/* Lets go of pane dragging while an active call card covers the window, otherwise feeds the pane divider first. */
	if (phone->view.call_count != 0U) {
		pane_flags = pn_let_go(&phone->view.panes, phone->ui);
	} else {
		pane_flags = pn_input(&phone->view.panes, phone->ui, event, phone->scale);
	}
	if ((pane_flags & PN_WHOLE) != 0U)
		phone->dirty = 1;
	if ((pane_flags & PN_PART) != 0U)
		phone->lit_changed = 1;
	if ((pane_flags & PN_TOOK) != 0U)
		return;

	/*
	 * Any input may change the view, but a motion of the pointer only
	 * when it lights another widget or drags, and the pointer leaving
	 * only the widget it lit (a frame for every motion left the pointer
	 * behind).
	 */
	if (event->kind != KL_WINDOW_MOTION && event->kind != KL_WINDOW_LEAVE)
		phone->dirty = 1;

	/* Each kind of input. */
	switch (event->kind) {
	case KL_WINDOW_DROP_ENTER:
	case KL_WINDOW_DROP_MOTION:
		/* Copy-only drops prepare the selected conversation's draft. */
		if (phone->view.selected >= 0 && !phone->view.adding)
			kl_window_answer_drop(phone->window, KL_DND_COPY, KL_DND_COPY);
		else
			kl_window_answer_drop(phone->window, 0U, 0U);
		break;
	case KL_WINDOW_DROP:
		ph_media_drop(phone);
		break;
	case KL_WINDOW_MOTION:
		/*
		 * A drag of a held widget (a field's selection) draws the
		 * whole window; another lit widget only its part; a button
		 * held over the same widget draws nothing.
		 */
		redraw = kl_ui_pointer_motion(phone->ui, ph_units(phone->scale, event->x), ph_units(phone->scale, event->y));
		if (redraw && phone->buttons_held != 0U)
			phone->dirty = 1;
		else if (redraw)
			phone->lit_changed = 1;
		break;
	case KL_WINDOW_LEAVE:
		/* The lit widget goes dark: its part alone, or the whole window while a button is held. */
		redraw = kl_ui_pointer_leave(phone->ui);
		if (phone->buttons_held != 0U)
			phone->dirty = 1;
		else if (redraw)
			phone->lit_changed = 1;
		break;
	case KL_WINDOW_BUTTON:
		/* The buttons held, for the motions of a drag. */
		if (event->pressed)
			phone->buttons_held++;
		else if (phone->buttons_held != 0U)
			phone->buttons_held--;

		/* The left button presses the widgets. */
		(void)kl_ui_pointer_motion(phone->ui, ph_units(phone->scale, event->x), ph_units(phone->scale, event->y));
		if (event->code == KL_BUTTON_LEFT)
			(void)kl_ui_pointer_button(phone->ui, event->pressed, event->arrival_us);

		/* The right button on a message opens its menu. */
		if (event->code == KL_BUTTON_RIGHT && event->pressed)
			ph_context_menu(phone, ph_units(phone->scale, event->x), ph_units(phone->scale, event->y));
		break;
	case KL_WINDOW_AXIS:
	case KL_WINDOW_AXIS_STOP:
		/* The wheel glides; a touch pad's fingers hold the content, and it flies on when they lift. */
		/* A touch pad's distances are the window's pixels, which kl_ui takes in logical ones; a wheel's are as they were. */
		axis = *event;
		if (axis.axis_source == KL_AXIS_SOURCE_FINGER) {
			axis.dx = ph_units(phone->scale, axis.dx);
			axis.dy = ph_units(phone->scale, axis.dy);
		}
		taken = kl_ui_axis(phone->ui, &axis);
		if (taken == KL_UI_AXIS_FLUNG)
			ph_log("KINETIC fling source=finger");
		break;
	case KL_WINDOW_TOUCH_DOWN:
		(void)kl_ui_touch_down(phone->ui, event->id, event->time_us, event->arrival_us, ph_units(phone->scale, event->x), ph_units(phone->scale, event->y));
		break;
	case KL_WINDOW_TOUCH_MOTION:
		(void)kl_ui_touch_motion(phone->ui, event->id, event->time_us, event->arrival_us, ph_units(phone->scale, event->x), ph_units(phone->scale, event->y));
		break;
	case KL_WINDOW_TOUCH_UP:
		(void)kl_ui_touch_up(phone->ui, event->id, event->time_us, event->arrival_us);
		break;
	case KL_WINDOW_TOUCH_CANCEL:
		(void)kl_ui_touch_cancel(phone->ui, event->arrival_us);
		break;
	case KL_WINDOW_KEY:
		/* Ctrl+Q quits; the other keys go to the widgets, and those no widget takes to the view. */
		if (event->pressed &&
		    (event->modifiers & KL_MOD_CTRL) != 0U &&
		    event->code == PH_KEY_Q)
			phone->view.quit = 1;
		else
			(void)kl_ui_key(phone->ui, event->code, event->pressed, event->modifiers);
		break;
	case KL_WINDOW_TEXT_COMMIT:
	case KL_WINDOW_TEXT_PREEDIT:
	case KL_WINDOW_TEXT_DELETE:
		/* Text from an input method or the on-screen keyboard, for the field with the keyboard. */
		(void)kl_ui_text(phone->ui, event);
		break;
	case KL_WINDOW_RESIZE:
		phone->resized = 1;
		break;
	case KL_WINDOW_SCALE:
		phone->scale = kl_window_scale(phone->window);
		if (phone->scale == 0U)
			phone->scale = KL_SCALE_BASE;
		kl_ui_set_scale(phone->ui, phone->scale);
		if (phone->canvas_made) {
			kl_canvas_set_scale(&phone->canvas, phone->scale);
			ph_logical_size(phone);
		}
		phone->dirty = 1;
		break;
	case KL_WINDOW_CLOSE:
		phone->view.quit = 1;
		break;
	default:
		break;
	}
}

/* Takes what later starts handed over: the conversation of the number asked, and the window to the front. */
static void
ph_handed_over(
	struct ph_window *phone)
{
	char request[KL_INSTANCE_REQUEST_MAX];
	char token[KL_ACTIVATION_TOKEN_MAX];
	int taken;

	/* Each start that handed over. */
	for (;;) {
		taken = kl_instance_take(phone->instance, request, sizeof(request), token, sizeof(token));
		if (taken == 0)
			break;

		/* Its number, when it named one (a start without a number only brings the window). */
		if (request[0] != '\0')
			ph_show_number(phone, request);

		/* The window to the front, when the start had a token (the compositor decides). */
		if (token[0] != '\0')
			(void)kl_activate(kl_window_display(phone->window), kl_window_surface(phone->window), token);
		phone->dirty = 1;
	}
}

/* Shows the conversation of a number, made when there is none. */
static void
ph_show_number(
	struct ph_window *phone,
	const char *number)
{
	long contact;

	/* The number's conversation. */
	contact = ph_store_conversation(number, NULL, 1);
	if (contact >= 0)
		ph_view_select(&phone->view, contact);
	ph_log("PEER found=%d", contact >= 0);
}

/* Loads Phone's catalog of a language. */
static void
ph_words_open(
	const char *language)
{
	int error;

	/* A missing catalog leaves the English; only a failure to read one is logged. */
	error = kl_tr_open("phone", language);
	if (error != 0)
		ph_log("WORDS error=%d", error);
}

/* The user's language changed: the title, the menu and the window's words. */
static void
ph_language(
	struct ph_window *phone,
	const char *language)
{
	/* The new catalog. */
	ph_words_open(language);

	/* The title, the menu and what it can do, then a new frame. */
	kl_window_set_title(phone->window, kl_tr("Phone"));
	ph_menu_show(phone);
	ph_menu_state(phone);
	phone->dirty = 1;
}

/* Sends the window's menu in the user's language. */
static void
ph_menu_show(
	struct ph_window *phone)
{
	struct kl_menu_entry copy[PH_MENU_MAX];
	size_t count;
	size_t index;

	/* The menu's items. */
	count = sizeof(ph_menu) / sizeof(ph_menu[0]);
	if (count > PH_MENU_MAX)
		count = PH_MENU_MAX;
	for (index = 0; index < count; index++) {
		copy[index] = ph_menu[index];
		copy[index].label = kl_tr(copy[index].label);
	}
	(void)kl_window_set_menu(phone->window, copy, count);
}

/*
 * Remakes the presenter and the canvas at the window's size; nonzero when
 * it cannot.
 */
static int
ph_resize(
	struct ph_window *phone)
{
	uint32_t *pixels;
	int see_through;
	int status;

	/* The presenter at the window's size. */
	status = kl_window_present_resize(phone->window, &phone->width, &phone->height);
	if (status != 0) {
		ph_log("FAILED operation=present error=%d", status);
		return -1;
	}

	/* The compositor's glass, when the frames are blended by their alpha (decided at the first size). */
	if (!phone->glass_decided) {
		phone->glass_decided = 1;
		see_through = kl_window_see_through(phone->window);
		if (see_through) {
			phone->style.glass = 1;
			phone->view.glass = 1;
		}

		/* The log line the tests read. */
		ph_log("GLASS see_through=%d", see_through);
	}

	/* A frame's pixels of its size. */
	pixels = malloc((size_t)phone->width * (size_t)phone->height * sizeof(pixels[0]));
	if (pixels == NULL)
		return -1;

	/* The canvas on them, in place of the old one. */
	if (phone->canvas_made)
		kl_canvas_release(&phone->canvas);
	phone->canvas_made = 0;
	free(phone->pixels);
	phone->pixels = pixels;
	status = kl_canvas_init(&phone->canvas, phone->pixels, (size_t)phone->width, (int)phone->width, (int)phone->height);
	if (status != 0)
		return -1;
	kl_canvas_set_scale(&phone->canvas, phone->scale);
	ph_logical_size(phone);

	/* Succeeded: drawn again at the new size. */
	phone->canvas_made = 1;
	phone->style.canvas = &phone->canvas;
	phone->dirty = 1;
	return 0;
}

/*
 * Draws and shows a frame when something changed or moves, then takes the
 * keys no widget took.
 */
static void
ph_draw(
	struct ph_window *phone,
	uint64_t now_us)
{
	struct kl_glass_panel panels[PH_PANELS_MAX];
	struct kl_event event;
	struct kl_rect parts[KL_FRAME_PARTS_MAX];
	uint64_t started_us;
	uint64_t ended_us;
	unsigned pane_flags;
	unsigned part_count;
	unsigned index;
	size_t count;
	int whole;
	int status;
	int error;
	int taken;
	int need;
	int pace;

	/* Nothing changed and nothing moves: no frame. */
	if (!phone->dirty && !phone->moving && !phone->lit_changed)
		return;

	/*
	 * A frame once the compositor took the last one: until then nothing
	 * is consumed, so what changes meanwhile is drawn as one frame in its
	 * latest state.
	 */
	pace = kl_window_frame_wait(phone->window, now_us);
	if (pace != 0)
		return;

	/*
	 * Only another widget lit: the frame is drawn within the parts the
	 * widgets tell alone, the rest keeping its pixels (the widget lit
	 * when the last frame was drawn and the one lit now; none when the
	 * pointer came back; the whole window when the parts cannot be told).
	 */
	part_count = 0;
	if (!phone->dirty && !phone->moving && phone->lit_changed) {
		need = kl_ui_take_frame(phone->ui, parts, KL_FRAME_PARTS_MAX, &part_count);
		if (need == KL_FRAME_NONE) {
			phone->lit_changed = 0;
			return;
		}
		if (need == KL_FRAME_WHOLE)
			part_count = 0;
	}
	phone->lit_changed = 0;

	/* Records the frame start time and whether the whole window is being drawn. */
	started_us = kl_clock_us();
	whole = 0;
	if (part_count == 0U)
		whole = 1;

	/* The menu in step with the contact shown. */
	ph_menu_state(phone);

	/* The view, all of it. */
	phone->dirty = 0;
	if (part_count == 0U) {
		kl_ui_begin(phone->ui, now_us);
		ph_view_draw(&phone->view, phone->ui, &phone->style, (int)phone->logical_width, (int)phone->logical_height, now_us);
		phone->moving = kl_ui_end(phone->ui, now_us);
	}

	/* Or within each part in turn, the rest keeping the last frame's pixels. */
	for (index = 0; index < part_count; index++) {
		kl_canvas_clip_push(&phone->canvas, &parts[index]);
		kl_ui_begin(phone->ui, now_us);
		ph_view_draw(&phone->view, phone->ui, &phone->style, (int)phone->logical_width, (int)phone->logical_height, now_us);
		phone->moving = kl_ui_end(phone->ui, now_us);
		kl_canvas_clip_pop(&phone->canvas);
	}

	/*
	 * The text input is asked for while a field has the keyboard, and
	 * told where its caret is, so that an input method's candidates and
	 * the on-screen keyboard stay out of its way; the widgets' Cut, Copy
	 * and Paste use the window's clipboard (the bar of the fingers'
	 * selection too).
	 */
	kl_ui_window_text(phone->ui, phone->window);

	/* The glass's panels for the frame; a compositor without glass leaves the window opaque from the next one. */
	if (phone->view.glass) {
		count = ph_view_panels(&phone->view, (int)phone->logical_width, (int)phone->logical_height, panels, PH_PANELS_MAX);
		for (index = 0U; index < (unsigned)count; index++) {
			panels[index].x = ph_pixel(panels[index].x, phone->scale);
			panels[index].y = ph_pixel(panels[index].y, phone->scale);
			panels[index].width = ph_pixel(panels[index].width, phone->scale);
			panels[index].height = ph_pixel(panels[index].height, phone->scale);
			panels[index].radius = (float)ph_pixel((int)(panels[index].radius + 0.5f), phone->scale);
		}
		error = kl_window_set_glass(phone->window, panels, count);
		if (error != 0) {
			ph_log("GLASS failed error=%d", error);
			phone->view.glass = 0;
			phone->style.glass = 0;
			phone->dirty = 1;
		}
	}

	/* The frame shown, by its parts alone when it was drawn so. */
	if (part_count != 0U && phone->scale != KL_SCALE_BASE) {
		struct kl_rect pixel_parts[KL_FRAME_PARTS_MAX];

		ph_part_pixels(phone, parts, part_count, pixel_parts);
		status = kl_window_present_parts(phone->window, phone->pixels, (size_t)phone->width, pixel_parts, part_count);
	} else {
		status = kl_window_present_parts(phone->window, phone->pixels, (size_t)phone->width, parts, part_count);
	}
	if (status == EAGAIN)
		phone->resized = 1;
	phone->present_busy = (status == EBUSY);
	if (phone->present_busy)
		phone->dirty = 1;

	/* Reports the completed frame duration for live/guide drag mode selection. */
	ended_us = kl_clock_us();
	pn_drawn(&phone->view.panes, started_us, ended_us, whole);

	/* The keys no widget took go to the focused pane divider first when no call card is open, then the view. */
	for (;;) {
		taken = kl_ui_take(phone->ui, &event);
		if (!taken)
			break;

		/* A finger's long press on a message opens its menu, as the right button does. */
		if (event.kind == KL_EVENT_LONG_PRESS) {
			ph_context_menu(phone, event.x, event.y);
			continue;
		}

		/* A key is the pane divider's when focused, otherwise the view's. */
		if (event.kind == KL_EVENT_KEY) {
			if (phone->view.call_count == 0U) {
				pane_flags = pn_key(&phone->view.panes, phone->ui, &event, now_us);
				if ((pane_flags & PN_WHOLE) != 0U)
					phone->dirty = 1;
				if ((pane_flags & PN_PART) != 0U)
					phone->lit_changed = 1;
				if ((pane_flags & PN_TOOK) != 0U)
					continue;
			}
			ph_view_key(&phone->view, event.code, event.modifiers, now_us);
			phone->dirty = 1;
		}
	}
}

/* Logs any completed pane drag report and persists due pane width changes. */
static void
ph_pane_finish(
	struct ph_window *phone,
	uint64_t now_us,
	int save_all)
{
	struct pn_report report;
	int has_report;
	int error;

	/* Emits one log line when a pointer or touch drag finished. */
	has_report = pn_take_report(&phone->view.panes, &report);
	if (has_report) {
		ph_log("PANE index=%u from=%d to=%d way=%s frames=%u longest_us=%llu whole_us=%llu",
		       report.index,
		       report.from,
		       report.to,
		       report.way,
		       report.frames,
		       (unsigned long long)report.longest_us,
		       (unsigned long long)report.whole_us);
	}

	/* Writes due width changes (or all pending widths at exit) and logs any write error once. */
	error = pn_keep_save(&phone->view.panes, "phone", now_us, save_all);
	if (error != 0)
		ph_log("PANE save error=%d", error);
}

/*
 * Reports how long the loop may wait for input (ms): no time while a frame
 * is due, a frame's time while something moves, until the view's notice
 * goes, or a second.
 */
static int
ph_wait(
	const struct ph_window *phone,
	uint64_t now_us)
{
	int busy;
	int pace;
	int pane_wait;
	int wait;

	/* Wakes at once when a pane reset redraw or delayed settings save is due. */
	pane_wait = pn_wait(&phone->view.panes, now_us);
	if (pane_wait == 0)
		return 0;

	/* A frame wanted: whether it may be drawn now, or how long the compositor's answer is waited for at most (-1: until it comes). */
	pace = -1;
	if (phone->dirty || phone->lit_changed || phone->moving)
		pace = kl_window_frame_wait(phone->window, now_us);

	/* A frame due now (or its lit part), or requests to carry out (which do not wait for the compositor). */
	if (pace == 0 && !phone->present_busy && (phone->dirty || phone->lit_changed))
		return 0;
	if (phone->view.request_count != 0U)
		return 0;

	/* Something moving, or a frame the compositor could not take yet (it waits for a buffer it gives back, which arrives as an event). */
	if (pace == 0 && (phone->moving || phone->present_busy))
		return PH_MOVING_MS;

	/* Previews being made are looked at again soon. */
	busy = ph_view_media_busy();
	if (busy)
		return PH_MOVING_MS;

	/* The view's notice, or a second. */
	wait = ph_view_wait(&phone->view, now_us);
	if (wait < 0 || wait > PH_IDLE_MS)
		wait = PH_IDLE_MS;

	/* Caps the wait by the next delayed pane width save if sooner. */
	if (pane_wait > 0 && pane_wait < wait)
		wait = pane_wait;

	/* The compositor's answer, waited for at most so long. */
	if (pace > 0 && pace < wait)
		wait = pace;

	/* The time to wait. */
	return wait;
}

/* Opens the store under the home's Documents (an empty one when it cannot). */
static void
ph_store_start(
	void)
{
	char root[1024];
	const char *home;
	int error;

	/* The home's Documents and Phone in it. */
	home = getenv("HOME");
	if (home == NULL || home[0] == '\0')
		home = "/tmp";
	(void)snprintf(root, sizeof(root), "%s/Documents", home);
	(void)mkdir(root, 0700);
	(void)snprintf(root, sizeof(root), "%s/%s", home, PH_STORE_FOLDER);

	/* Everything kept there. */
	error = ph_store_open(root);
	ph_log("STORE error=%d", error);
}

/*
 * Takes the phone's items, events and the results of the requests sent
 * (the items first: a sync's result follows its items), then starts what
 * the paired phone's messages wait for.
 */
static void
ph_phone_round(
	struct ph_window *phone)
{
	struct kl_phone_event event;
	unsigned changed;
	uint32_t request;
	int taken;
	int error;
	int status;

	/* No phone. */
	if (phone->system == NULL)
		return;

	/* The events read by the application's dispatch. */
	status = kl_system_dispatch(phone->system, &changed);
	if (status != 0) {
		phone->system = NULL;
		ph_imports_free(phone);
		return;
	}

	/* The library's answers to the imports of media. */
	if ((changed & KL_SYSTEM_CHANGED_MEDIA_DONE) != 0U)
		ph_imports_taken(phone);

	/* The paired phone's messages that came. */
	ph_items(phone);

	/* Each message that came, each state, the link's changes and the drops. */
	for (;;) {
		taken = kl_system_take_phone_event(phone->system, &event);
		if (!taken)
			break;

		/* Each kind. */
		switch (event.kind) {
		case KL_PHONE_RECEIVED:
			ph_received(phone, &event);
			break;
		case KL_PHONE_STATUS:
			ph_status(phone, event.request, event.state, 0);
			break;
		case KL_PHONE_LINK_CHANGED:
			ph_link(phone);
			break;
		case KL_PHONE_CALLS_CHANGED:
		case KL_PHONE_HF_CHANGED:
			ph_calls(phone);
			break;
		case KL_PHONE_DROPPED:
			ph_items(phone);
			ph_sync_want(phone, PH_SYNC_NORMAL);
			break;
		default:
			break;
		}
	}

	/* Items an event's mark told late. */
	ph_items(phone);

	/* The requests' results. */
	for (;;) {
		taken = kl_system_take_result(phone->system, &request, &error);
		if (!taken)
			break;
		ph_result(phone, request, error);
	}

	/* The synchronisation, the texts not sent and the marks waiting. */
	ph_sync_timers(phone);
	ph_stale_texts(phone);
	ph_sync_start(phone);
	ph_mark_next(phone);
}

/* Keeps a message that came under its sender's contact (a new one for a number not known), and tells it. */
static void
ph_received(
	struct ph_window *phone,
	const struct kl_phone_event *event)
{
	const struct ph_contact *contacts;
	char title[512];
	size_t count;
	size_t item;
	long contact;
	int error;

	/* The sender's contact. */
	contact = ph_store_find_number(event->from);
	if (contact < 0) {
		error = ph_store_add_contact("", event->from, &contact);
		if (error != 0) {
			ph_log("RECEIVED contact-failed error=%d", error);
			return;
		}
	}

	/* The message, unread. */
	error = ph_store_add_item(contact, PH_TEXT, (enum ph_channel)event->channel, 0, (time_t)event->time, PH_STATE_UNREAD, event->text, NULL, &item);
	ph_log("RECEIVED contact=%ld channel=%u length=%lu error=%d", contact, event->channel, (unsigned long)strlen(event->text), error);
	if (error != 0)
		return;
	phone->dirty = 1;

	/* Shown now: read at once, the timeline at its end. */
	if (contact == phone->view.selected && !phone->view.adding) {
		(void)ph_store_mark_read(contact);
		phone->view.to_end = 1;
	}

	/* Told. */
	contacts = ph_contacts(&count);
	(void)kl_tr_format(title, sizeof(title), kl_tr("Message from {1}"), ph_contact_name(&contacts[contact]), (const char *)NULL);
	(void)kl_app_notify(phone->app, title, event->text);
}

/* Keeps a request's state on its item (failed: the request was refused or the backend could not). */
static void
ph_status(
	struct ph_window *phone,
	uint32_t request,
	unsigned state,
	int failed)
{
	const struct ph_contact *contacts;
	const struct ph_item *item;
	enum ph_state kept;
	const char *detail;
	size_t count;
	size_t index;
	size_t at;
	long contact;
	int error;

	/* The request's row. */
	for (index = 0; index < PH_PENDING_MAX; index++) {
		if (phone->pending[index].request == request)
			break;
	}

	/* A request not waited for, or its item gone. */
	if (index == PH_PENDING_MAX || request == 0U)
		return;
	error = ph_store_find_serial(phone->pending[index].serial, &contact, &at);
	if (error != 0) {
		phone->pending[index].request = 0;
		return;
	}

	/* The item asked about. */
	contacts = ph_contacts(&count);
	item = &contacts[contact].items[at];

	/* The state as the store keeps it. */
	detail = NULL;
	kept = PH_STATE_FAILED;
	if (!failed && state == KL_PHONE_SENT)
		kept = PH_STATE_SENT;
	else if (!failed && state == KL_PHONE_DELIVERED)
		kept = PH_STATE_DELIVERED;
	else if (!failed && state == KL_PHONE_ANSWERED)
		kept = PH_STATE_ANSWERED;
	else if (!failed && state == KL_PHONE_NO_ANSWER)
		kept = PH_STATE_NO_ANSWER;
	if (item->kind == PH_CALL && kept == PH_STATE_ANSWERED)
		detail = "0:00";

	/* A text delivered stays so when its sent comes late. */
	if (kept == PH_STATE_SENT && item->state == PH_STATE_DELIVERED)
		kept = PH_STATE_DELIVERED;
	(void)ph_store_set_state(contact, at, kept, detail);
	ph_log("STATUS request=%u state=%u failed=%d", request, state, failed);
	phone->dirty = 1;

	/* A request that ended frees its row (a message is done once delivered or failed, a call once it ended). */
	if (kept != PH_STATE_SENT)
		phone->pending[index].request = 0;
}

/* Opens the media picker over the window for photos and videos of the library, as many as the draft has room for. */
static void
ph_media_choose(
	struct ph_window *phone,
	long contact)
{
	static const struct kl_media_picker_listener listener = {ph_media_picked};
	struct kl_media_picker_options options;
	size_t room;
	int error;

	/* One open sheet answers for the conversation chosen when it opened. */
	error = ph_attach_contact(phone, contact);
	if (error != 0) {
		ph_log("FAILED operation=media-picker-contact error=%d", error);
		return;
	}

	/* As many as the draft still takes, and at least one so that a full draft says why. */
	room = PH_DRAFT_MAX - ph_draft_count(&phone->view, phone->chooser_contact);
	if (room == 0U)
		room = 1U;

	/* The picker reads the library's metadata through the compositor; Phone makes the thumbnails the cache lacks. */
	memset(&options, 0, sizeof(options));
	options.title = kl_tr("Attach Photos & Videos");
	options.application = "phone";
	options.limit = room;
	options.thumbnail = ph_media_thumbnail;
	options.thumbnail_data = NULL;
	phone->picker = kl_media_picker_open(kl_app_display(phone->app), kl_window_toplevel(phone->window), &options, &listener, phone);
	if (phone->picker == NULL) {
		ph_log("FAILED operation=media-picker error=%d", errno);
		free(phone->chooser_contact);
		phone->chooser_contact = NULL;
		ph_view_notice(&phone->view, "The media library is unavailable.", kl_clock_us());
	}
}

/* Keeps the chosen photos and videos as unsent attachments, then closes the picker. */
static void
ph_media_picked(
	void *data,
	struct kl_media_picker *picker,
	unsigned result,
	const struct kl_media_item *items,
	size_t count)
{
	struct ph_window *phone;
	size_t index;
	int failed;
	int error;

	/* Each item's path is copied by the draft before the picker's answer goes. */
	phone = data;
	failed = 0;
	if (result == KL_MEDIA_PICKER_CHOSEN) {
		for (index = 0U; index < count; index++) {
			error = ph_draft_add(&phone->view, items[index].path, phone->chooser_contact, 0);
			if (error != 0)
				failed = 1;
		}
	}

	/* A refused item (the draft full, or a file no longer there) is said. */
	if (failed)
		ph_view_notice(&phone->view, "Some photos or videos could not be attached.", kl_clock_us());

	/* Choosing and cancelling both leave the draft unsent. */
	phone->picker = NULL;
	free(phone->chooser_contact);
	phone->chooser_contact = NULL;
	kl_media_picker_destroy(picker);
	phone->dirty = 1;
}

/*
 * Makes a photo's square thumbnail for the media picker, on the picker's
 * thread: the middle square at the side, made by keiland-preview in its
 * sandbox (photos/decode.c).
 */
static int
ph_media_thumbnail(
	void *data,
	const char *path,
	int side,
	struct kl_image *image)
{
	int error;

	/* No context: nothing is kept between photos. */
	(void)data;

	/* The photo's middle square at the side. */
	error = ph_preview(path, side, 1, image);
	if (error != 0)
		return error;

	/* Succeeded: the picker owns the square. */
	return 0;
}

/* Records the conversation a picker or a chooser answers for; nonzero when one is open or the contact is not there. */
static int
ph_attach_contact(
	struct ph_window *phone,
	long contact)
{
	const struct ph_contact *contacts;
	size_t count;

	/* One open sheet at a time. */
	if (phone->chooser != NULL || phone->picker != NULL)
		return EBUSY;

	/* The conversation chosen. */
	contacts = ph_contacts(&count);
	if (contact < 0 || (size_t)contact >= count)
		return EINVAL;

	/* Its identity, kept until the answer. */
	phone->chooser_contact = strdup(contacts[contact].id);
	if (phone->chooser_contact == NULL) {
		ph_view_notice(&phone->view, "The selector could not be opened.", kl_clock_us());
		return ENOMEM;
	}

	/* Succeeded: the answer goes to this conversation's draft. */
	return 0;
}

/* Opens the file chooser for a photo or video file anywhere on the computer. */
static void
ph_file_choose(
	struct ph_window *phone,
	long contact)
{
	static const struct kl_file_chooser_listener listener = {ph_file_chosen};
	static const struct kl_file_filter filters[] = {
		{"Photos and Videos", "jpg jpeg png gif mp4 m4v mov 3gp"},
		{"All Files", NULL}};
	struct kl_file_filter words[2];
	struct kl_file_chooser_options options;
	int error;

	/* One open sheet answers for the conversation chosen when it opened. */
	error = ph_attach_contact(phone, contact);
	if (error != 0)
		return;

	/* The filters' names in the user's language. */
	words[0] = filters[0];
	words[0].label = kl_tr(filters[0].label);
	words[1] = filters[1];
	words[1].label = kl_tr(filters[1].label);

	/* The ordinary chooser, in the home folder. */
	memset(&options, 0, sizeof(options));
	options.mode = KL_FILE_CHOOSER_OPEN;
	options.title = kl_tr("Attach File");
	options.application = "phone";
	options.filters = words;
	options.filter_count = sizeof(filters) / sizeof(filters[0]);
	options.filter = 0U;
	phone->chooser = kl_file_chooser_open(kl_app_display(phone->app), kl_window_toplevel(phone->window), &options, &listener, phone);
	if (phone->chooser == NULL) {
		free(phone->chooser_contact);
		phone->chooser_contact = NULL;
		ph_view_notice(&phone->view, "The file chooser could not be opened.", kl_clock_us());
	}
}

/* Retains a chosen file as an unsent attachment, then closes the chooser. */
static void
ph_file_chosen(
	void *data,
	struct kl_file_chooser *chooser,
	unsigned result,
	const char *path,
	size_t filter)
{
	struct ph_window *phone;
	int error;

	/* The filter chosen does not change what is attached. */
	(void)filter;

	/* The path is copied before the chooser's result storage disappears; only a photo or a video can be attached. */
	phone = data;
	if (result == KL_FILE_CHOOSER_CHOSEN) {
		error = ph_draft_add(&phone->view, path, phone->chooser_contact, 0);
		if (error == ENOTSUP)
			ph_view_notice(&phone->view, "Only photos and videos can be attached.", kl_clock_us());
		else if (error != 0)
			ph_view_notice(&phone->view, "The file could not be attached.", kl_clock_us());
	}

	/* Choosing and cancelling both leave the draft unsent. */
	phone->chooser = NULL;
	free(phone->chooser_contact);
	phone->chooser_contact = NULL;
	kl_file_chooser_destroy(chooser);
	phone->dirty = 1;
}

/* Receives one drop into the selected draft without calling any sending API. */
static void
ph_media_drop(
	struct ph_window *phone)
{
	const struct ph_contact *contacts;
	char *bytes;
	size_t length;
	size_t count;
	unsigned type;
	int error;

	/* No valid conversation means no recipient and no accepted drop. */
	contacts = ph_contacts(&count);
	if (phone->view.selected < 0 || (size_t)phone->view.selected >= count || phone->view.adding) {
		kl_window_finish_drop(phone->window, 0U);
		return;
	}

	/* The drop library owns its bounded receive operation; the caller frees the bytes. */
	bytes = NULL;
	error = kl_window_receive_drop(phone->window, &bytes, &length, &type);
	if (error == 0) {
		if (type == KL_DROP_URIS) {
			error = ph_draft_uris(&phone->view, bytes, length, contacts[phone->view.selected].id);
		} else if (type == KL_DROP_IMAGE) {
			error = ph_media_image(&phone->view, bytes, length, contacts[phone->view.selected].id);
		} else if (type == KL_DROP_TEXT) {
			error = ph_draft_text(&phone->view, bytes, length);
		} else {
			error = ENOTSUP;
		}
	}

	/* A rejected or partially accepted list is explained while valid drafts remain visible. */
	free(bytes);
	if (error != 0) {
		kl_window_finish_drop(phone->window, 0U);
		ph_view_notice(&phone->view, "Some dropped items could not be added to the draft.", kl_clock_us());
	} else {
		kl_window_finish_drop(phone->window, KL_DND_COPY);
	}

	/* The edited draft needs a new composer frame. */
	phone->dirty = 1;
}

/* Materializes a PNG drop as a private temporary file used by the unsent draft. */
static int
ph_media_image(
	struct ph_view *view,
	const char *bytes,
	size_t length,
	const char *contact)
{
	char path[] = "/tmp/phone-image-XXXXXX";
	size_t written;
	ssize_t count;
	int descriptor;
	int error;

	/* The file is closed before a path is offered to draft validation or a later transport. */
	descriptor = mkstemp(path);
	if (descriptor < 0)
		return errno;
	written = 0U;
	error = 0;
	while (written < length) {
		count = write(descriptor, bytes + written, length - written);
		if (count < 0) {
			if (errno == EINTR)
				continue;
			error = errno;
			break;
		}

		/* A zero write cannot advance or complete the original file. */
		if (count == 0) {
			error = EIO;
			break;
		}

		/* Counts only bytes accepted by the temporary file. */
		written += (size_t)count;
	}

	/* Ownership transfers only after the complete original has been retained as a draft. */
	count = close(descriptor);
	if (count != 0 && error == 0)
		error = errno;
	if (error == 0)
		error = ph_draft_add(view, path, contact, 1);
	if (error != 0) {
		(void)unlink(path);
		return error;
	}

	/* Succeeded: cancellation or application close removes the temporary file. */
	return 0;
}

/* Carries out what the view asked. */
static void
ph_requests(
	struct ph_window *phone)
{
	struct ph_request request;
	int taken;

	/* Each request. */
	for (;;) {
		taken = ph_view_take_request(&phone->view, &request);
		if (!taken)
			break;
		phone->dirty = 1;

		/* Each kind. */
		switch (request.action) {
		case PH_ACTION_OPEN_MEDIA:
			ph_open_media(phone, &request);
			break;
		case PH_ACTION_OPEN_LINK:
			ph_open_link(phone, request.path);
			break;
		case PH_ACTION_COPY:
			kl_window_copy(phone->window, phone->view.menu_text, strlen(phone->view.menu_text));
			break;
		case PH_ACTION_COPY_LINK:
			kl_window_copy(phone->window, phone->view.menu_link, strlen(phone->view.menu_link));
			break;
		case PH_ACTION_ATTACH:
			ph_file_choose(phone, request.contact);
			break;
		case PH_ACTION_ATTACH_MEDIA:
			ph_media_choose(phone, request.contact);
			break;
		case PH_ACTION_CALL_ANSWER:
			ph_call_ask(phone, KL_PHONE_ASK_ANSWER, NULL);
			break;
		case PH_ACTION_CALL_HANGUP:
			ph_call_ask(phone, KL_PHONE_ASK_HANGUP, NULL);
			break;
		case PH_ACTION_CALL_KEY:
			ph_call_ask(phone, KL_PHONE_ASK_DTMF, request.key);
			break;
		case PH_ACTION_CALL_SWAP:
			ph_call_ask(phone, KL_PHONE_ASK_HOLD, "2");
			break;
		case PH_ACTION_SEND:
			ph_send(phone, request.contact);
			break;
		case PH_ACTION_CALL:
			ph_call(phone, request.contact);
			break;
		case PH_ACTION_READ:
			ph_read_conversation(phone, request.contact);
			break;
		case PH_ACTION_SYNC:
			/* A manual reading includes contacts regardless of the daily mark. */
			phone->sync.force_contacts = 1;
			ph_sync_want(phone, PH_SYNC_NORMAL | PH_SYNC_CALLS | PH_SYNC_CONTACTS);
			break;
		case PH_ACTION_SAVE:
			if (phone->view.editing)
				ph_change_contact(phone);
			else
				ph_save_contact(phone);
			break;
		case PH_ACTION_DELETE:
			ph_delete_contact(phone, request.contact);
			break;
		default:
			break;
		}
	}
}

/* Opens a web link of a message in the browser (the address is not logged). */
static void
ph_open_link(
	struct ph_window *phone,
	const char *link)
{
	struct kl_launch_options options;
	const char *arguments[3];
	int error;

	/* The browser, started apart from Phone, with the link as its one argument. */
	arguments[0] = KEILAND_BINDIR "/browser";
	arguments[1] = link;
	arguments[2] = NULL;
	memset(&options, 0, sizeof(options));
	options.argv = arguments;
	options.from = phone->window;
	error = kl_launch(phone->app, &options);
	if (error != 0)
		ph_view_notice(&phone->view, "The browser could not be opened.", kl_clock_us());

	/* Logs only the launch status. */
	ph_log("BROWSER error=%d", error);
}

/* Opens the context menu of the message under a right press or a finger's long press (a place in the view's units). */
static void
ph_context_menu(
	struct ph_window *phone,
	double x,
	double y)
{
	static const struct kl_menu_entry entries[] = {
		{20U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Copy", PH_ACTION_COPY, KL_MENU_ROLE_COPY, 0U, 0U},
		{21U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Copy Link", PH_ACTION_COPY_LINK, KL_MENU_ROLE_NONE, 0U, 0U}};
	struct kl_menu_entry words[2];
	size_t count;
	int found;
	int error;

	/* Only a message has a menu. */
	found = ph_view_context(&phone->view, x, y);
	if (!found)
		return;

	/* The place in the window's pixels, as the menu wants it. */
	x = x * (double)phone->scale / (double)KL_SCALE_BASE;
	y = y * (double)phone->scale / (double)KL_SCALE_BASE;

	/* Copy Link only on a link. */
	count = 1U;
	if (phone->view.menu_link != NULL)
		count = 2U;

	/* The entries in the user's language. */
	words[0] = entries[0];
	words[0].label = kl_tr(entries[0].label);
	words[1] = entries[1];
	words[1].label = kl_tr(entries[1].label);

	/* Without the System Menu nothing opens. */
	error = kl_window_popup_menu(phone->window, words, count, (int)x, (int)y);
	if (error != 0)
		ph_log("MENU popup-failed errno=%d", error);
}

/* Starts the viewer for the exact saved attachment, without passing paths through a shell. */
static void
ph_open_media(
	struct ph_window *phone,
	const struct ph_request *request)
{
	struct kl_process_options options;
	const char *arguments[3];
	size_t slot;
	int error;

	/* Only a saved original's absolute path can be opened. */
	if (request->path[0] != '/')
		return;

	/* Finds a free slot (a viewer's slot is freed when it ends). */
	for (slot = 0U; slot < 16U; slot++) {
		if (phone->viewers[slot] == NULL)
			break;
	}

	/* Opening many viewers cannot consume the rest of Phone's pending operations. */
	if (slot == 16U) {
		ph_view_notice(
		    &phone->view,
		    "Close a viewer before opening another attachment.",
		    kl_clock_us());
		return;
	}

	/* Photos and videos retain their original bytes and use their dedicated applications. */
	arguments[0] = KEILAND_BINDIR "/imageview";
	if (request->video)
		arguments[0] = KEILAND_BINDIR "/videoplayer";
	arguments[1] = request->path;
	arguments[2] = NULL;
	memset(&options, 0, sizeof(options));
	options.argv = arguments;
	error = kl_process_start(phone->app, &options, &phone->viewers[slot]);
	if (error != 0) {
		phone->viewers[slot] = NULL;
		ph_view_notice(&phone->view,
			       "The attachment viewer could not be started.",
			       kl_clock_us());
	}

	/* Logs only launch status, without the sender or attachment path. */
	ph_log("VIEWER error=%d", error);
}

/* Frees the slot of a viewer that ended. */
static void
ph_viewer_ended(
	struct ph_window *phone,
	struct kl_process *process)
{
	size_t slot;

	/* The viewer's slot. */
	for (slot = 0U; slot < 16U; slot++) {
		if (phone->viewers[slot] != process)
			continue;
		kl_process_close(process);
		phone->viewers[slot] = NULL;
		return;
	}
}

/*
 * Keeps the message written as sending and sends it: to the paired phone as
 * SMS, else on the channel the contact's last message went by (RCS for a
 * first).
 */
static void
ph_send(
	struct ph_window *phone,
	long contact)
{
	const struct ph_contact *contacts;
	enum ph_channel channel;
	unsigned long serial;
	uint32_t request;
	size_t count;
	size_t item;
	size_t index;
	int paired;
	int error;
	size_t attachments;

	/* The contact. */
	contacts = ph_contacts(&count);
	if (contact < 0 || (size_t)contact >= count)
		return;

	/* An empty draft without attachments needs no transport request. */
	attachments = ph_draft_count(&phone->view, contacts[contact].id);
	if (phone->view.message.length == 0U && attachments == 0U)
		return;

	/* No phone set up: nothing kept or sent, where to set one up, and the refusal logged by length (the text stays to send later). */
	if (phone->system != NULL && phone->phone_sync && phone->link_known && phone->link.backend == PH_BACKEND_NONE) {
		ph_view_notice(&phone->view, PH_NOTICE_SET_UP, kl_clock_us());
		ph_log("REFUSED action=send contact=%ld length=%zu why=no-backend", contact, phone->view.message.length);
		return;
	}

	/* The paired phone not connected: nothing kept or sent (the text stays). */
	paired = ph_paired(phone);
	if (paired && phone->link.messages != PH_MESSAGES_READY) {
		ph_view_notice(&phone->view, PH_NOTICE_NOT_LINKED, kl_clock_us());
		ph_log("REFUSED action=send contact=%ld length=%zu why=not-linked", contact, phone->view.message.length);
		return;
	}

	/* The paired phone that takes no text: nothing kept or sent. */
	if (paired && !phone->link.can_send) {
		ph_view_notice(&phone->view, "The phone does not take texts to send.", kl_clock_us());
		ph_log("REFUSED action=send contact=%ld length=%zu why=no-send", contact, phone->view.message.length);
		return;
	}

	/* Photos and videos go as an MMS through the paired phone, the words their caption. */
	if (attachments != 0U) {
		ph_send_media(phone, contact, paired);
		return;
	}

	/* Its channel: SMS through the paired phone, else the last message's. */
	channel = PH_RCS;
	for (index = contacts[contact].item_count; index > 0U; index--) {
		if (contacts[contact].items[index - 1U].kind == PH_CALL)
			continue;
		if (contacts[contact].items[index - 1U].channel <= PH_RCS)
			channel = contacts[contact].items[index - 1U].channel;
		break;
	}

	/* The paired phone's texts are SMS. */
	if (paired)
		channel = PH_SMS;

	/* Kept as sending, the timeline at its end. */
	error = ph_store_add_item(contact, PH_TEXT, channel, 1, time(NULL), PH_STATE_SENDING, phone->view.message.text, NULL, &item);
	if (error != 0) {
		ph_view_notice(&phone->view, "The message could not be kept.", kl_clock_us());
		return;
	}

	/* Its name for this run. */
	serial = contacts[contact].items[item].serial;

	/* The new item shown. */
	phone->view.to_end = 1;

	/* Sent through the compositor's phone (the paired phone's texts of up to 8192 bytes); without one it failed. */
	request = 0;
	error = ENOTSUP;
	if (paired) {
		error = kl_system_phone_send_text(phone->system, KL_PHONE_SMS, contacts[contact].number, phone->view.message.text, phone->view.message.length,
		    &request);
	} else if (phone->system != NULL) {
		error = kl_system_phone_send(phone->system, (unsigned)channel, contacts[contact].number, phone->view.message.text, &request);
	}

	/* The log the tests read: lengths only. */
	ph_log("SEND contact=%ld channel=%u length=%zu paired=%d error=%d", contact, (unsigned)channel, phone->view.message.length, paired, error);
	kl_field_set(&phone->view.message, "");
	if (error != 0) {
		(void)ph_store_set_state(contact, item, PH_STATE_FAILED, NULL);
		if (error == EINVAL)
			ph_view_notice(&phone->view, "The number or the message cannot be sent.", kl_clock_us());
		else
			ph_view_notice(&phone->view, PH_NOTICE_SET_UP, kl_clock_us());
		return;
	}

	/* Its states to come. */
	ph_remember(phone, request, serial, paired);
}

/*
 * Sends a contact's photos and videos as one MMS through the paired phone,
 * the words written as their caption: the MIME body made from the drafts, the
 * media copied into the library (the item shows them), the item kept as
 * sending, then the body handed to the compositor.  The draft stays when
 * nothing could be sent.
 */
static void
ph_send_media(
	struct ph_window *phone,
	long contact,
	int paired)
{
	const struct ph_contact *contacts;
	struct ph_import *import;
	unsigned long serial;
	uint32_t request;
	size_t count;
	size_t item;
	int descriptor;
	int imported;
	int error;

	/* Photos and videos go only through a paired phone. */
	contacts = ph_contacts(&count);
	if (!paired) {
		ph_view_notice(&phone->view, "Photos and videos are sent through a paired phone.", kl_clock_us());
		return;
	}

	/* The MIME body of the drafts and the words; the draft stays when it cannot be made. */
	error = ph_draft_mime(&phone->view, contacts[contact].id, phone->view.message.text, &descriptor);
	if (error == EFBIG) {
		ph_view_notice(&phone->view, "The photos and videos are too large for one message.", kl_clock_us());
		return;
	}

	/* Another refusal: a file gone or unreadable. */
	if (error != 0) {
		ph_view_notice(&phone->view, "The photos and videos could not be read.", kl_clock_us());
		return;
	}

	/* The media written apart for the library (copied without waiting: the item shows them once they are). */
	import = NULL;
	imported = ph_import_prepare(descriptor, &import);

	/* Kept as sending, the timeline at its end. */
	error = ph_store_add_item(contact, PH_TEXT, PH_MMS, 1, time(NULL), PH_STATE_SENDING, phone->view.message.text, NULL, &item);
	if (error != 0) {
		ph_import_free(import);
		(void)close(descriptor);
		ph_view_notice(&phone->view, "The message could not be kept.", kl_clock_us());
		return;
	}

	/* Its name for this run, and the new item shown. */
	serial = contacts[contact].items[item].serial;
	phone->view.to_end = 1;

	/* Its media into the library; their answer gives the item its media. */
	if (import != NULL) {
		import->serial = serial;
		import->sending = 1;
		ph_imports_add(phone, import);
	}

	/* Sent through the compositor's phone, which reads the body from the file. */
	request = 0U;
	error = kl_system_phone_send_mms(phone->system, contacts[contact].number, descriptor, &request);
	(void)close(descriptor);

	/* The log the tests read: no number, no words, no paths. */
	ph_log("SEND contact=%ld channel=mms length=%zu import=%d error=%d", contact, phone->view.message.length, imported, error);

	/* The draft is the item now. */
	kl_field_set(&phone->view.message, "");
	ph_draft_clear(&phone->view, contacts[contact].id);

	/* A refusal fails the item at once. */
	if (error != 0) {
		(void)ph_store_set_state(contact, item, PH_STATE_FAILED, NULL);
		if (error == ENOTSUP)
			ph_view_notice(&phone->view, "This desktop cannot send photos and videos to the phone.", kl_clock_us());
		else
			ph_view_notice(&phone->view, "The photos and videos cannot be sent.", kl_clock_us());
		return;
	}

	/* Succeeded: its states come as a text's do. */
	ph_remember(phone, request, serial, 1);
}

/* Calls the contact on the line and keeps the call with how it ends. */
static void
ph_call(
	struct ph_window *phone,
	long contact)
{
	const struct ph_contact *contacts;
	uint32_t request;
	size_t count;
	size_t item;
	int paired;
	int error;

	/* The contact. */
	contacts = ph_contacts(&count);
	if (contact < 0 || (size_t)contact >= count)
		return;

	/* Through the paired phone: dialed by its hands-free unit; the phone's call history brings the call. */
	paired = ph_paired(phone);
	if (paired) {
		if (phone->view.hf.state != KL_PHONE_HF_READY) {
			ph_view_notice(&phone->view, "Calls are not connected to the phone yet.", kl_clock_us());
			return;
		}

		/* Dialed. */
		ph_call_ask(phone, KL_PHONE_ASK_DIAL, contacts[contact].number);
		return;
	}

	/* No phone set up: nothing kept or called, and where to set one up. */
	if (phone->system != NULL && phone->phone_sync && phone->link_known && phone->link.backend == PH_BACKEND_NONE) {
		ph_view_notice(&phone->view, PH_NOTICE_SET_UP, kl_clock_us());
		ph_log("REFUSED action=call contact=%ld why=no-backend", contact);
		return;
	}

	/* Kept as a call going out, not answered until the phone says otherwise. */
	error = ph_store_add_item(contact, PH_CALL, PH_LINE, 1, time(NULL), PH_STATE_NONE, NULL, NULL, &item);
	if (error != 0)
		return;
	phone->view.to_end = 1;

	/* Made through the compositor's phone; without one it failed. */
	request = 0;
	error = ENOTSUP;
	if (phone->system != NULL)
		error = kl_system_phone_call(phone->system, KL_PHONE_LINE, contacts[contact].number, &request);
	ph_log("CALL contact=%ld error=%d", contact, error);
	if (error != 0) {
		(void)ph_store_set_state(contact, item, PH_STATE_FAILED, NULL);
		ph_view_notice(&phone->view, "No phone: the compositor has none.", kl_clock_us());
		return;
	}

	/* Its end to come. */
	ph_remember(phone, request, contacts[contact].items[item].serial, 0);
}

/*
 * Takes the paired phone's calls and hands-free unit as libkeiland tells
 * them: the call card shows while there is a call, the time runs from the
 * moment one is on, and the keypad goes with the last call.
 */
static void
ph_calls(
	struct ph_window *phone)
{
	size_t count;
	size_t index;
	int error;
	int on;

	/* The hands-free unit (off when not told). */
	error = kl_system_phone_hf(phone->system, &phone->view.hf);
	if (error != 0) {
		memset(&phone->view.hf, 0, sizeof(phone->view.hf));
		phone->view.hf.speaker = -1;
	}

	/* The calls there are. */
	count = 0U;
	error = kl_system_phone_calls(phone->system, phone->view.calls, KL_PHONE_CALLS_MAX, &count);
	if (error != 0 || count > KL_PHONE_CALLS_MAX)
		count = 0U;
	phone->view.call_count = count;

	/* Whether one is on: its time from now when it just came on, none when nothing is on. */
	on = 0;
	for (index = 0U; index < count; index++) {
		if (phone->view.calls[index].state == KL_PHONE_CALL_ACTIVE)
			on = 1;
	}

	/* Its time runs from when it came on. */
	if (on && phone->view.call_since_us == 0U) {
		phone->view.call_since_us = kl_clock_us();
		phone->call_second = 0U;
	}

	/* Nothing on: no time. */
	if (!on)
		phone->view.call_since_us = 0U;

	/* No call: no keypad. */
	if (count == 0U)
		phone->view.keypad = 0;
	ph_log("CALLS count=%zu on=%d hf=%u", count, on, phone->view.hf.state);
	phone->dirty = 1;
}

/* Asks a call's request of the paired phone (KL_PHONE_ASK_*); a refusal is told. */
static void
ph_call_ask(
	struct ph_window *phone,
	unsigned ask,
	const char *argument)
{
	uint32_t request;
	int error;

	/* Asked of the compositor; its result comes later. */
	error = ENOTSUP;
	request = 0U;
	if (phone->system != NULL)
		error = kl_system_phone_control(phone->system, ask, argument, &request);
	ph_log("CALL ask=%u error=%d", ask, error);

	/* Refused at once. */
	if (error != 0)
		ph_view_notice(&phone->view, "The phone could not be asked.", kl_clock_us());
}

/* Keeps the new contact of the view's form and shows it. */
static void
ph_save_contact(
	struct ph_window *phone)
{
	long index;
	int error;

	/* Kept. */
	error = ph_store_add_contact(phone->view.new_name.text, phone->view.new_number.text, &index);
	ph_log("CONTACT added error=%d", error);
	if (error != 0) {
		ph_view_notice(&phone->view, "The contact could not be kept.", kl_clock_us());
		return;
	}

	/* Shown. */
	phone->view.adding = 0;
	ph_view_select(&phone->view, index);
}

/* Keeps the changes of the view's form to the contact shown, saying why when they are refused (the form stays). */
static void
ph_change_contact(
	struct ph_window *phone)
{
	const struct ph_contact *contacts;
	char notice[512];
	size_t count;
	long index;
	long other;
	int error;

	/* The contact the form was opened on, wherever its row is now. */
	if (!phone->view.adding)
		return;
	index = ph_view_editing_row(&phone->view);
	if (index < 0) {
		phone->view.adding = 0;
		phone->view.editing = 0;
		ph_view_notice(&phone->view, "The contact is no longer there.", kl_clock_us());
		return;
	}

	/* Kept. */
	error = ph_store_change_contact(index, phone->view.new_name.text, phone->view.new_number.text);
	ph_log("CONTACT changed error=%d", error);
	if (error == EINVAL) {
		ph_view_notice(&phone->view, "A number is needed.", kl_clock_us());
		return;
	}

	/* The number is another's: who has it. */
	if (error == EEXIST) {
		other = ph_store_conversation(phone->view.new_number.text, NULL, 0);
		contacts = ph_contacts(&count);
		(void)snprintf(notice, sizeof(notice), "The number is taken.");
		if (other >= 0 && (size_t)other < count)
			(void)kl_tr_format(notice, sizeof(notice), kl_tr("{1} already has this number."), ph_contact_name(&contacts[other]), (const char *)NULL);
		ph_view_notice(&phone->view, notice, kl_clock_us());
		return;
	}
	if (error != 0) {
		ph_view_notice(&phone->view, "The contact could not be kept.", kl_clock_us());
		return;
	}

	/* Shown. */
	phone->view.adding = 0;
	ph_view_select(&phone->view, index);
}

/* Removes a contact the user confirmed; its unsent words and files follow its messages. */
static void
ph_delete_contact(
	struct ph_window *phone,
	long contact)
{
	const struct ph_contact *contacts;
	char *old_id;
	char *chooser;
	size_t before;
	size_t count;
	int same;
	int error;

	/* The row's ID, which the removal changes. */
	contacts = ph_contacts(&before);
	if (contact < 0 || (size_t)contact >= before)
		return;
	old_id = strdup(contacts[contact].id);
	if (old_id == NULL) {
		ph_view_notice(&phone->view, "The contact could not be removed.", kl_clock_us());
		return;
	}

	/* Removed, its messages kept. */
	error = ph_store_remove_contact(contact);
	ph_log("CONTACT removed error=%d", error);
	if (error != 0) {
		free(old_id);
		ph_view_notice(&phone->view, "The contact could not be removed.", kl_clock_us());
		return;
	}

	/* A form of the contact closes; a row without messages is gone, else what waits follows to the number's conversation. */
	phone->view.adding = 0;
	phone->view.editing = 0;
	contacts = ph_contacts(&count);
	if (count < before) {
		ph_view_forget_contact(&phone->view, old_id, contact);
	} else {
		ph_view_rename_contact(&phone->view, old_id, contacts[contact].id);
		if (phone->chooser_contact != NULL) {
			same = strcmp(phone->chooser_contact, old_id);
			chooser = NULL;
			if (same == 0)
				chooser = strdup(contacts[contact].id);
			if (chooser != NULL) {
				free(phone->chooser_contact);
				phone->chooser_contact = chooser;
			}
		}
	}
	free(old_id);
}

/* Greys the menu's Edit Contact and Delete Contact when the contact shown cannot take them. */
static void
ph_menu_state(
	struct ph_window *phone)
{
	unsigned state;

	/* libkeiland sends only what changed; without a System Menu there is nothing to grey. */
	state = ph_view_action_state(&phone->view, PH_ACTION_EDIT);
	(void)kl_window_set_action_state(phone->window, PH_ACTION_EDIT, state);
	state = ph_view_action_state(&phone->view, PH_ACTION_DELETE);
	(void)kl_window_set_action_state(phone->window, PH_ACTION_DELETE, state);
}

/* Remembers a request that waits for its states (the oldest row is reused when all are taken). */
static void
ph_remember(
	struct ph_window *phone,
	uint32_t request,
	unsigned long serial,
	int text)
{
	size_t index;

	/* A free row, else the first. */
	for (index = 0; index < PH_PENDING_MAX; index++) {
		if (phone->pending[index].request == 0U)
			break;
	}

	/* All taken: the first is reused. */
	if (index == PH_PENDING_MAX)
		index = 0;

	/* The row. */
	phone->pending[index].request = request;
	phone->pending[index].serial = serial;
	phone->pending[index].text = text;
}

/*
 * Takes a request's result: the synchronisation's page, a mark on the phone,
 * a text of the paired phone (one that may or may not have gone is unknown),
 * or a request of version 16 (a refusal fails it).
 */
static void
ph_result(
	struct ph_window *phone,
	uint32_t request,
	int error)
{
	enum ph_state kept;
	size_t index;
	size_t at;
	long contact;
	int found;

	/* The synchronisation's page. */
	if (request != 0U && request == phone->sync.request) {
		ph_sync_answer(phone, error);
		return;
	}

	/* A mark on the phone: the next one goes (a stale or unconnected one waits for the next synchronisation's handle). */
	if (request != 0U && request == phone->mark_request) {
		phone->mark_request = 0U;
		ph_log("MARK error=%d", error);
		return;
	}

	/* A text of the paired phone: in the phone's outbox, or not sent, or not known. */
	for (index = 0; index < PH_PENDING_MAX; index++) {
		if (phone->pending[index].request == request && phone->pending[index].text)
			break;
	}

	/* A text of the paired phone answered. */
	if (index < PH_PENDING_MAX && request != 0U) {
		ph_log("RESULT request=%u error=%d text=1", request, error);
		if (error == 0)
			return;

		/* Lost on the way: it may have gone; else refused. */
		kept = PH_STATE_FAILED;
		if (error == ECONNRESET || error == ETIMEDOUT || error == ENOBUFS)
			kept = PH_STATE_UNKNOWN;
		found = ph_store_find_serial(phone->pending[index].serial, &contact, &at);
		if (found == 0)
			(void)ph_store_set_state(contact, at, kept, NULL);
		phone->pending[index].request = 0U;
		phone->dirty = 1;
		return;
	}

	/* A request of version 16 refused (no backend): failed. */
	if (error == 0)
		return;
	ph_log("RESULT request=%u error=%d", request, error);
	ph_status(phone, request, 0U, 1);
	if (error == ENODEV || (phone->link_known && phone->link.backend == PH_BACKEND_NONE))
		ph_view_notice(&phone->view, PH_NOTICE_SET_UP, kl_clock_us());
}

/* Takes every item of the paired phone that waits. */
static void
ph_items(
	struct ph_window *phone)
{
	struct kl_phone_item item;
	int taken;

	/* No messages of the paired phone. */
	if (!phone->phone_sync)
		return;

	/* Each item, until none waits. */
	for (;;) {
		taken = kl_system_take_phone_item(phone->system, &item, sizeof(item));
		if (taken <= 0)
			break;
		ph_item(phone, &item);
		if (item.has_mime)
			close(item.mime_descriptor);
	}
}

/*
 * Keeps one item of the paired phone: counted for its sync's page, its handle
 * kept, marked read on the phone when it was read here, and told when it came
 * by itself, new and not read.
 */
static void
ph_item(
	struct ph_window *phone,
	const struct kl_phone_item *item)
{
	struct ph_phone_message message;
	struct ph_import *import;
	const struct ph_contact *contacts;
	const struct ph_item *kept;
	char title[512];
	char body[160];
	char lock_text[512];
	size_t count;
	size_t at;
	long contact;
	int merge;
	int error;

	/* Discards late pages after cancellation or a change of phone. */
	if (item->request != 0U && (!phone->sync.running || item->request != phone->sync.request))
		return;

	/* Counted for the page asked. */
	if (item->request != 0U && item->request == phone->sync.request)
		phone->sync.items++;

	/* Imports PBAP items through their own storage paths, without SMS notifications. */
	if (item->what != KL_PHONE_MESSAGES) {
		error = EINVAL;
		if (item->request == phone->sync.request && item->what == phone->sync.what) {
			if (item->what == KL_PHONE_CONTACTS) {
				error = ph_phonebook_put(phone->sync.address, item);
			} else if (item->what == KL_PHONE_CALLS) {
				error = ph_store_phone_call(phone->sync.address, item);
			}
		}

		/* Any failed import prevents the pass from advancing or deleting contacts. */
		if (error != 0)
			phone->sync.store_failed = 1;
		phone->dirty = 1;
		ph_log("ITEM what=%u request=%u error=%d", item->what, item->request, error);
		return;
	}

	/* The message as the store takes it. */
	memset(&message, 0, sizeof(message));
	message.channel = PH_SMS;
	if ((item->folder & KL_PHONE_FOLDER_MMS) != 0U)
		message.channel = PH_MMS;
	message.address = "-";
	if (phone->link_known && phone->link.address[0] != '\0')
		message.address = phone->link.address;
	message.key = item->key;
	if (item->partial)
		message.key = "-";
	message.date = (time_t)item->time;
	message.peer = item->peer;
	message.name = item->name;
	message.text = item->text;

	/* Its direction, whether the phone read it and whether its words were cut. */
	if (item->direction == 1U)
		message.outgoing = 1;
	if (item->read != 0U)
		message.read = 1;
	if (item->truncated != 0U)
		message.truncated = 1;

	/* Kept. */
	merge = PH_MERGE_KNOWN;
	error = ph_store_phone_message(&message, &contact, &at, &merge);
	ph_log("ITEM request=%u dir=%u length=%lu merge=%d error=%d", item->request, item->direction, (unsigned long)item->length, merge, error);
	if (error != 0) {
		if (item->request == phone->sync.request)
			phone->sync.store_failed = 1;
		return;
	}

	/* Imports originals through the compositor without waiting; their answer persists their permanent paths. */
	if (item->has_mime) {
		import = NULL;
		error = ph_import_prepare(item->mime_descriptor, &import);
		if (error == 0 && import != NULL) {
			contacts = ph_contacts(&count);
			import->serial = contacts[contact].items[at].serial;
			import->sync_request = item->request;
			ph_imports_add(phone, import);
		}

		/* The log the tests read, and a failure told. */
		ph_log("MEDIA request=%u error=%d", item->request, error);
		if (error != 0) {
			phone->sync.store_failed = 1;
			ph_view_notice(&phone->view, "Media could not be saved; sync to retry", kl_clock_us());
		}
	}

	/* Requests a repaint after the message has been persisted. */
	phone->dirty = 1;

	/* Its handle on the phone, for marking it read. */
	if (!item->partial)
		ph_handle_keep(phone, item->key, item->handle);

	/* Read here and not on the phone: marked there. */
	contacts = ph_contacts(&count);
	kept = &contacts[contact].items[at];
	if (merge == PH_MERGE_KNOWN && !message.outgoing && !message.read && kept->state == PH_STATE_READ && !item->partial)
		ph_mark_add(phone, item->handle);

	/* Only a new message that came by itself, not read, is told and shown. */
	if (merge != PH_MERGE_NEW || item->request != 0U || message.outgoing || message.read)
		return;

	/* Shown now: read at once, the timeline at its end. */
	if (contact == phone->view.selected && !phone->view.adding) {
		ph_read_conversation(phone, contact);
		phone->view.to_end = 1;
	}

	/* Told: the other side's name and the first line; the lock screen shows the name alone. */
	(void)kl_tr_format(title, sizeof(title), kl_tr("Message from {1}"), ph_contact_name(&contacts[contact]), (const char *)NULL);
	(void)snprintf(body, sizeof(body), "%.*s", (int)strcspn(item->text, "\n"), item->text);
	if (body[0] == '\0' && kept->media_count > 0U) {
		if (kept->media_video[0]) {
			(void)snprintf(body, sizeof(body), "%s", kl_tr("Video"));
		} else {
			(void)snprintf(body, sizeof(body), "%s", kl_tr("Photo"));
		}
	}

	/* The lock screen retains the sender-only preview. */
	(void)kl_tr_format(lock_text, sizeof(lock_text), kl_tr("New message from {1}"), ph_contact_name(&contacts[contact]), (const char *)NULL);
	(void)kl_app_notify_lock(phone->app, title, body, lock_text);
}

/*
 * Takes the link's new state: the send button grey when the paired phone
 * takes no text, why it does not work told, and a synchronisation when its
 * messages become ready.
 */
static void
ph_link(
	struct ph_window *phone)
{
	struct kl_phone_link link;
	unsigned was;
	unsigned contacts_were;
	int permission;
	int no_mas;
	int error;
	int same;

	/* The state. */
	error = kl_system_phone_link(phone->system, &link, sizeof(link));
	if (error != 0)
		return;
	was = PH_MESSAGES_OFF;
	contacts_were = 0U;
	if (phone->link_known) {
		was = phone->link.messages;
		contacts_were = phone->link.contacts;
	}

	/* A different phone or stopped link invalidates any outstanding pass's address. */
	if (phone->sync.running != 0U) {
		same = strcasecmp(link.address, phone->sync.address);
		if (same != 0 || !link.enabled || !link.owner)
			ph_sync_end(phone, 0);
	}

	/* Publishes the new link after invalidating any pass from the old phone. */
	same = strcmp(link.why, phone->link.why);
	phone->link = link;
	phone->link_known = 1;
	ph_log("LINK backend=%u messages=%u send=%u notify=%u owner=%u why=%s", link.backend, link.messages, link.can_send, link.notify, link.owner, link.why);

	/* The send button: grey only for a connected phone that takes no texts (one not connected is told why on Send). */
	phone->view.cannot_send = 0;
	if (link.backend == PH_BACKEND_BLUETOOTH && link.messages == PH_MESSAGES_READY && !link.can_send)
		phone->view.cannot_send = 1;
	phone->dirty = 1;

	/* A known stop, unpair or phone change removes only imported phonebook copies. */
	error = ph_phonebook_link(&link);
	if (error != 0)
		ph_log("PHONEBOOK forget error=%d", error);

	/* A new contacts connection queues history before the daily whole phonebook. */
	if (link.contacts == PH_MESSAGES_READY && contacts_were != PH_MESSAGES_READY)
		ph_sync_want(phone, PH_SYNC_CALLS | PH_SYNC_CONTACTS);

	/* Why the phone's messages do not work, once for each change. */
	permission = strcmp(link.why, "permission");
	no_mas = strcmp(link.why, "no-mas");
	if (same != 0 && link.backend == PH_BACKEND_BLUETOOTH) {
		if (permission == 0)
			ph_view_notice(&phone->view, "Allow access to the messages on the phone.", kl_clock_us());
		else if (no_mas == 0)
			ph_view_notice(&phone->view, "The phone does not share its messages.", kl_clock_us());
	}

	/* Ready now: a synchronisation (and at once the five minutes' and the deep one looked at). */
	if (link.messages == PH_MESSAGES_READY && was != PH_MESSAGES_READY && link.backend != 0U) {
		ph_sync_want(phone, PH_SYNC_NORMAL);
		phone->sync.next_quick = time(NULL) + PH_QUICK_SECONDS;
		phone->sync.deep_check_at = 0;
	}
}

/* Tells whether the texts go to the paired phone: the compositor carries its messages and the backend is it. */
static int
ph_paired(
	const struct ph_window *phone)
{
	/* The messages carried, and the link of the paired phone. */
	if (phone->system == NULL || !phone->phone_sync || !phone->link_known)
		return 0;
	if (phone->link.backend != PH_BACKEND_BLUETOOTH)
		return 0;

	/* Succeeded: paired. */
	return 1;
}

/* Asks a synchronisation (PH_SYNC_*): after the one running, which a drop runs again. */
static void
ph_sync_want(
	struct ph_window *phone,
	unsigned kind)
{
	/* A drop during one makes it run again. */
	if (phone->sync.running != 0U && kind == PH_SYNC_NORMAL)
		phone->sync.again = 1;

	/* Wanted. */
	phone->sync.wanted |= kind;
}

/*
 * Starts the synchronisation wanted when none runs and the phone's
 * messages are ready: the first since thirty days ago, at
 * most five hundred a folder; the next since the mark; the five minutes'
 * since ten minutes before the last start; the deep one over the last
 * seven days.
 */
static void
ph_sync_start(
	struct ph_window *phone)
{
	struct ph_sync *sync;
	struct ph_sync_marks marks;
	unsigned message_kinds;
	unsigned capabilities;
	time_t now;
	int error;

	/* Serializes all profile pages and observes the retry delay. */
	sync = &phone->sync;
	now = time(NULL);
	if (!phone->phone_sync || sync->running != 0U || sync->wanted == 0U)
		return;
	if (!phone->link_known || !phone->link.owner || phone->link.backend == 0U)
		return;
	if (sync->retry_at != 0 && now < sync->retry_at)
		return;
	sync->retry_at = 0;
	capabilities = kl_system_capabilities(phone->system);
	message_kinds = PH_SYNC_NORMAL | PH_SYNC_QUICK | PH_SYNC_DEEP;

	/* Reads marks from the phone that will own every page of this pass. */
	memset(&marks, 0, sizeof(marks));
	(void)snprintf(sync->address, sizeof(sync->address), "%s", phone->link.address);
	error = ENOENT;
	if (sync->address[0] != '\0')
		error = ph_store_sync_load(sync->address, &marks);
	if (error != 0 && error != ENOENT) {
		ph_log("SYNC marks error=%d", error);
		sync->retry_at = now + PH_SYNC_RETRY_SECONDS;
		return;
	}

	/* Initializes pass state, preserving the user's manual contacts request. */
	memset(sync->cursor, 0, sizeof(sync->cursor));
	sync->first = 0;
	sync->capped = 0;
	sync->again = 0;
	sync->store_failed = 0;
	sync->limit = 0U;
	sync->what = KL_PHONE_MESSAGES;

	/* Messages have priority whenever ready; PBAP does not depend on MAP permission. */
	if ((sync->wanted & message_kinds) != 0U && phone->link.messages == PH_MESSAGES_READY) {
		sync->since = marks.messages_since;
		if ((sync->wanted & PH_SYNC_NORMAL) != 0U || marks.messages_since == 0) {
			sync->running = PH_SYNC_NORMAL;
			if (marks.messages_since == 0) {
				sync->first = 1;
				sync->since = (int64_t)now - PH_SYNC_FIRST_DAYS * PH_DAY_SECONDS;
				sync->limit = PH_SYNC_FIRST_LIMIT;
			}

			/* Consumes the message work covered by this pass. */
			sync->wanted &= ~(PH_SYNC_NORMAL | PH_SYNC_QUICK);
		} else if ((sync->wanted & PH_SYNC_DEEP) != 0U) {
			sync->running = PH_SYNC_DEEP;
			sync->since = (int64_t)now - PH_DEEP_DAYS * PH_DAY_SECONDS;
			sync->wanted &= ~PH_SYNC_DEEP;
		} else {
			sync->running = PH_SYNC_QUICK;
			if (sync->last_start != 0)
				sync->since = sync->last_start - PH_QUICK_OVERLAP;
			sync->wanted &= ~PH_SYNC_QUICK;
		}
	} else if ((capabilities & KL_SYSTEM_HAS_PHONE_CONTACTS) != 0U && phone->link.contacts == PH_MESSAGES_READY) {
		/* Calls precede the larger phonebook reading. */
		if ((sync->wanted & PH_SYNC_CALLS) != 0U) {
			sync->running = PH_SYNC_CALLS;
			sync->what = KL_PHONE_CALLS;
			sync->since = marks.calls_since;
			if (sync->since == 0)
				sync->since = (int64_t)now - PH_SYNC_FIRST_DAYS * PH_DAY_SECONDS;
			sync->wanted &= ~PH_SYNC_CALLS;
		} else if ((sync->wanted & PH_SYNC_CONTACTS) != 0U) {
			/* Daily automatic syncs skip a recent successful complete pass. */
			sync->wanted &= ~PH_SYNC_CONTACTS;
			if (!sync->force_contacts && marks.contacts_at != 0 && (int64_t)now - marks.contacts_at < PH_DAY_SECONDS)
				return;
			error = ph_phonebook_begin();
			if (error != 0) {
				sync->wanted |= PH_SYNC_CONTACTS;
				sync->retry_at = now + PH_SYNC_RETRY_SECONDS;
				return;
			}

			/* Consumes the manual request only after a phonebook pass can begin. */
			sync->force_contacts = 0;
			sync->running = PH_SYNC_CONTACTS;
			sync->what = KL_PHONE_CONTACTS;
			sync->since = 0;
		} else {
			return;
		}
	} else {
		return;
	}

	/* Starts the first page and preserves the message quick-sync reference time. */
	if (sync->since < 0)
		sync->since = 0;
	sync->started = (int64_t)now;
	if (sync->what == KL_PHONE_MESSAGES)
		sync->last_start = sync->started;
	ph_log("SYNC start kind=%u first=%d limit=%u", sync->running, sync->first, sync->limit);
	ph_sync_page(phone);
}

/* Asks the synchronisation's next page (busy: asked again at the next round). */
static void
ph_sync_page(
	struct ph_window *phone)
{
	struct ph_sync *sync;
	uint32_t request;
	int error;

	/* The page from the cursor. */
	sync = &phone->sync;
	error = kl_system_phone_sync(phone->system, sync->what, sync->since, sync->limit, sync->cursor, PH_SYNC_COUNT, &request);
	if (error == EBUSY) {
		sync->request = 0U;
		return;
	}

	/* Another failure ends it. */
	if (error != 0) {
		ph_log("SYNC page error=%d", error);
		ph_sync_end(phone, 0);
		return;
	}

	/* Asked: its items are counted until its answer. */
	sync->request = request;
	sync->asked_us = kl_clock_us();
	sync->items = 0U;
}

/*
 * Takes the answer of the synchronisation's page: the next page while
 * more follow, the end when none does; a page whose items did not all
 * come, a stale cursor or a failure ends it without moving the mark.
 */
static void
ph_sync_answer(
	struct ph_window *phone,
	int error)
{
	char cursor[KL_PHONE_CURSOR_MAX];
	struct ph_sync *sync;
	unsigned skipped;
	unsigned capped;
	unsigned kind;
	unsigned count;
	unsigned more;
	int found;

	/* The page answered. */
	sync = &phone->sync;
	found = ENOENT;
	if (error == 0)
		found = kl_system_phone_page_end(phone->system, sync->request, cursor, sizeof(cursor), &more, &count, &skipped, &capped);
	sync->request = 0U;

	/* A stale cursor: the same synchronisation again from the start. */
	if (error == ESTALE) {
		kind = sync->running;
		ph_sync_end(phone, 0);
		ph_sync_want(phone, kind);
		return;
	}

	/* A failure: the mark stays. */
	if (error != 0 || found != 0) {
		ph_log("SYNC failed error=%d", error);
		ph_sync_end(phone, 0);
		return;
	}

	/* Items lost on the way: again, three times in a row, then after ten minutes. */
	if (count != sync->items) {
		ph_log("SYNC short count=%u items=%u", count, sync->items);
		sync->short_pages++;
		kind = sync->running;
		ph_sync_end(phone, 0);
		ph_sync_want(phone, kind);
		sync->retry_at = 0;
		if (sync->short_pages >= PH_SYNC_TRIES) {
			sync->short_pages = 0U;
			sync->retry_at = time(NULL) + PH_SYNC_RETRY_SECONDS;
		}

		/* Tried again later. */
		return;
	}

	/* The next page. */
	sync->capped |= capped;
	if (more) {
		(void)snprintf(sync->cursor, sizeof(sync->cursor), "%s", cursor);
		ph_sync_page(phone);
		return;
	}

	/* Succeeded: the end. */
	sync->short_pages = 0U;
	ph_sync_end(phone, 1);
}

/*
 * Ends the synchronisation: one that ended well moves the mark (a day
 * before it started; the deep one its own time), tells a first one cut by
 * the limit, and runs once more after a drop that came meanwhile.
 */
static void
ph_sync_end(
	struct ph_window *phone,
	int succeeded)
{
	struct ph_sync *sync;
	struct ph_sync_marks marks;
	unsigned kind;
	int error;

	/* Ends ownership before scheduling another profile or a delayed retry. */
	sync = &phone->sync;
	kind = sync->running;
	if (sync->store_failed || sync->again)
		succeeded = 0;
	sync->running = 0U;
	sync->request = 0U;
	sync->again = 0;

	/* Phonebook pruning and index refresh complete before its durable mark. */
	if (kind == PH_SYNC_CONTACTS) {
		error = ph_phonebook_end(sync->address, succeeded, (unsigned)sync->capped);
		if (error != 0) {
			ph_log("PHONEBOOK end error=%d", error);
			succeeded = 0;
		}

		/* A capped book cannot establish a complete-reading timestamp. */
		if (sync->capped != 0)
			succeeded = 0;
		phone->dirty = 1;
	}

	/* Records the outcome and retains failed work for a bounded delayed retry. */
	ph_log("SYNC end kind=%u succeeded=%d capped=%d", kind, succeeded, sync->capped);
	if (!succeeded) {
		sync->wanted |= kind;
		sync->retry_at = time(NULL) + PH_SYNC_RETRY_SECONDS;
		return;
	}

	/* Advances only this profile's mark, preserving the others and unknown lines. */
	memset(&marks, 0, sizeof(marks));
	error = ENOENT;
	if (sync->address[0] != '\0')
		error = ph_store_sync_load(sync->address, &marks);
	if (error != 0 && error != ENOENT) {
		sync->wanted |= kind;
		sync->retry_at = time(NULL) + PH_SYNC_RETRY_SECONDS;
		return;
	}

	/* Updates only the timestamp belonging to the completed profile. */
	if (kind == PH_SYNC_CONTACTS) {
		marks.contacts_at = sync->started;
	} else if (kind == PH_SYNC_CALLS) {
		marks.calls_since = sync->started - PH_DAY_SECONDS;
	} else if (kind == PH_SYNC_DEEP) {
		marks.deep_at = sync->started;
	} else {
		marks.messages_since = sync->started - PH_DAY_SECONDS;
	}

	/* Persists the completed profile mark before reporting settled work. */
	error = 0;
	if (sync->address[0] != '\0')
		error = ph_store_sync_save(sync->address, &marks);
	if (error != 0) {
		ph_log("SYNC save error=%d", error);
		sync->wanted |= kind;
		sync->retry_at = time(NULL) + PH_SYNC_RETRY_SECONDS;
		return;
	}

	/* Only completed message syncs settle pending sent texts. */
	if (sync->what == KL_PHONE_MESSAGES) {
		sync->last_done = time(NULL);
		phone->stale_check_at = 0;
		if (sync->first && sync->capped)
			ph_view_notice(&phone->view, "Some older messages were not brought in.", kl_clock_us());
	}
}

/*
 * Looks after the synchronisation's times: a page not answered in time
 * fails it, the five minutes' one while the phone tells no new message,
 * and the deep one once a day.
 */
static void
ph_sync_timers(
	struct ph_window *phone)
{
	struct ph_sync *sync;
	struct ph_sync_marks marks;
	uint64_t now_us;
	time_t now;
	int error;

	/* A page not answered in time. */
	sync = &phone->sync;
	now_us = kl_clock_us();
	if (sync->request != 0U && now_us - sync->asked_us >= PH_SYNC_ANSWER_US) {
		ph_log("SYNC timeout");
		ph_sync_end(phone, 0);
	}

	/* A page busy at the library: asked again. */
	if (sync->running != 0U && sync->request == 0U)
		ph_sync_page(phone);

	/* Only while the phone's messages are ready. */
	if (!phone->phone_sync || !phone->link_known || phone->link.messages != PH_MESSAGES_READY)
		return;
	now = time(NULL);

	/* No new message told: every five minutes. */
	if (!phone->link.notify && now >= sync->next_quick) {
		sync->next_quick = now + PH_QUICK_SECONDS;
		ph_sync_want(phone, PH_SYNC_QUICK);
	}

	/* The deep one when the last is a day old (looked at every hour). */
	if (now < sync->deep_check_at || phone->link.address[0] == '\0')
		return;
	sync->deep_check_at = now + PH_STALE_SECONDS;
	error = ph_store_sync_load(phone->link.address, &marks);
	if (error == 0 && (int64_t)now - marks.deep_at >= PH_DAY_SECONDS)
		ph_sync_want(phone, PH_SYNC_DEEP);
}

/*
 * Looks at the texts to the paired phone still sending or unknown an hour on:
 * a synchronisation first, and those still not matched after it failed.
 */
static void
ph_stale_texts(
	struct ph_window *phone)
{
	const struct ph_contact *contacts;
	const struct ph_item *item;
	unsigned stale;
	size_t count;
	size_t index;
	size_t at;
	time_t now;
	int failing;
	int paired;

	/* Once a minute, for the paired phone. */
	now = time(NULL);
	if (now < phone->stale_check_at)
		return;
	phone->stale_check_at = now + PH_CHECK_SECONDS;
	paired = ph_paired(phone);
	if (!paired)
		return;

	/* After a synchronisation asked for them that ended well, they failed. */
	failing = 0;
	if (phone->stale_sync_at != 0 && phone->sync.last_done >= phone->stale_sync_at)
		failing = 1;

	/* Each text sending or unknown an hour on. */
	stale = 0U;
	contacts = ph_contacts(&count);
	for (index = 0U; index < count; index++) {
		for (at = 0U; at < contacts[index].item_count; at++) {
			item = &contacts[index].items[at];
			if (item->kind != PH_TEXT || !item->outgoing)
				continue;
			if (item->state != PH_STATE_SENDING && item->state != PH_STATE_UNKNOWN)
				continue;
			if (now - item->date < PH_STALE_SECONDS)
				continue;
			stale++;
			if (failing)
				(void)ph_store_set_state((long)index, at, PH_STATE_FAILED, NULL);
		}
	}

	/* None, or failed now. */
	if (stale == 0U || failing) {
		if (failing && stale != 0U) {
			ph_log("STALE failed=%u", stale);
			phone->dirty = 1;
		}

		/* Nothing waits for a synchronisation. */
		phone->stale_sync_at = 0;
		return;
	}

	/* A synchronisation for them first. */
	if (phone->stale_sync_at == 0) {
		phone->stale_sync_at = now;
		ph_sync_want(phone, PH_SYNC_NORMAL);
	}
}

/* Keeps a key's handle on the phone (the oldest goes when all are taken). */
static void
ph_handle_keep(
	struct ph_window *phone,
	const char *key,
	const char *handle)
{
	unsigned index;
	int same;

	/* The key's own, made new. */
	for (index = 0U; index < PH_HANDLES_MAX; index++) {
		same = strcmp(phone->handles[index].key, key);
		if (same == 0) {
			(void)snprintf(phone->handles[index].handle, sizeof(phone->handles[index].handle), "%s", handle);
			return;
		}
	}

	/* Over the oldest. */
	index = phone->handle_next;
	phone->handle_next = (phone->handle_next + 1U) % PH_HANDLES_MAX;
	(void)snprintf(phone->handles[index].key, sizeof(phone->handles[index].key), "%s", key);
	(void)snprintf(phone->handles[index].handle, sizeof(phone->handles[index].handle), "%s", handle);
}

/* Finds a key's handle on the phone (NULL when none was seen). */
static const char *
ph_handle_of(
	const struct ph_window *phone,
	const char *key)
{
	unsigned index;
	int same;

	/* Each kept. */
	for (index = 0U; index < PH_HANDLES_MAX; index++) {
		if (phone->handles[index].key[0] == '\0')
			continue;
		same = strcmp(phone->handles[index].key, key);
		if (same == 0)
			return phone->handles[index].handle;
	}

	/* None. */
	return NULL;
}

/* Queues a handle to be marked read on the phone (none when the queue is full: the next synchronisation tells it again). */
static void
ph_mark_add(
	struct ph_window *phone,
	const char *handle)
{
	/* Room. */
	if (phone->mark_count == PH_MARKS_MAX || handle[0] == '\0')
		return;

	/* After the others. */
	(void)snprintf(phone->marks[phone->mark_count], sizeof(phone->marks[0]), "%s", handle);
	phone->mark_count++;
}

/* Asks the next mark on the phone once the last is answered. */
static void
ph_mark_next(
	struct ph_window *phone)
{
	uint32_t request;
	int paired;
	int error;

	/* Each mark in turn, while the paired phone carries them. */
	paired = ph_paired(phone);
	while (paired && phone->mark_request == 0U && phone->mark_count > 0U) {
		error = kl_system_phone_mark_read(phone->system, phone->marks[0], &request);
		memmove(phone->marks[0], phone->marks[1], (phone->mark_count - 1U) * sizeof(phone->marks[0]));
		phone->mark_count--;
		if (error == 0)
			phone->mark_request = request;
	}
}

/*
 * Marks a conversation read here and its messages of the paired phone
 * read there (one at a time; those without a handle yet are marked when a
 * synchronisation brings it).
 */
static void
ph_read_conversation(
	struct ph_window *phone,
	long contact)
{
	const struct ph_contact *contacts;
	const struct ph_item *item;
	const char *handle;
	const char *key;
	size_t count;
	size_t index;

	/* A contact that is there. */
	contacts = ph_contacts(&count);
	if (contact < 0 || (size_t)contact >= count)
		return;

	/* Each unread message of the phone with a handle seen. */
	for (index = 0U; index < contacts[contact].item_count; index++) {
		item = &contacts[contact].items[index];
		if (item->state != PH_STATE_UNREAD || item->source == NULL)
			continue;
		key = strrchr(item->source, ':');
		if (key == NULL)
			continue;
		handle = ph_handle_of(phone, key + 1);
		if (handle != NULL)
			ph_mark_add(phone, handle);
	}

	/* Read here. */
	(void)ph_store_mark_read(contact);
}

/*
 * Puts an import of media at the end of the window's list and begins what can
 * begin.
 */
static void
ph_imports_add(
	struct ph_window *phone,
	struct ph_import *import)
{
	struct ph_import **last;

	/* At the end. */
	import->next = NULL;
	for (last = &phone->imports; *last != NULL; last = &(*last)->next)
		;
	*last = import;

	/* Begun when a request is free. */
	ph_imports_pump(phone);
}

/*
 * Begins the imports waiting, in order, until the compositor's requests
 * are all taken (EBUSY: the rest wait for an answer); one that cannot
 * begin fails.
 */
static void
ph_imports_pump(
	struct ph_window *phone)
{
	struct ph_import **link;
	struct ph_import *import;
	int error;

	/* Each import not begun. */
	link = &phone->imports;
	while (*link != NULL) {
		import = *link;
		if (import->request != 0U) {
			link = &import->next;
			continue;
		}

		/* No system: it cannot begin. */
		error = ENOTSUP;
		if (phone->system != NULL)
			error = ph_import_begin(phone->system, import);
		if (error == EBUSY)
			return;
		if (error == 0) {
			link = &import->next;
			continue;
		}

		/* Failed: out of the list. */
		*link = import->next;
		ph_imports_failed(phone, import, error);
		ph_import_free(import);
	}
}

/*
 * Takes the library's answers: each import's media paths stored in its
 * item, or its failure told; then the imports waiting begin.
 */
static void
ph_imports_taken(
	struct ph_window *phone)
{
	struct ph_received received;
	struct ph_import **link;
	struct ph_import *import;
	uint32_t request;
	size_t item;
	long contact;
	int descriptor;
	int error;
	int taken;

	/* Each answer. */
	for (;;) {
		taken = kl_system_media_take(phone->system, &request, &error, &descriptor);
		if (!taken)
			break;

		/* Its import, out of the list; an answer of none is dropped. */
		for (link = &phone->imports; *link != NULL && (*link)->request != request; link = &(*link)->next)
			;
		import = *link;
		if (import == NULL) {
			if (descriptor >= 0)
				(void)close(descriptor);
			continue;
		}

		/* Out of the list. */
		*link = import->next;

		/* The paths the library keeps, stored in the item (still there). */
		error = ph_import_finish(import, error, descriptor, &received);
		if (error == 0)
			error = ph_store_find_serial(import->serial, &contact, &item);
		if (error == 0 && received.count > 0U)
			error = ph_store_media(contact, item, &received);
		ph_received_release(&received);
		ph_log("MEDIA serial=%lu sending=%d error=%d", import->serial, import->sending, error);
		if (error != 0)
			ph_imports_failed(phone, import, error);
		ph_import_free(import);
		phone->dirty = 1;
	}

	/* The imports waiting. */
	ph_imports_pump(phone);
}

/*
 * Tells an import's failure: a received message's media are fetched
 * again by the next synchronisation (its pass is marked failed while it
 * runs); a sent message's are not shown.
 */
static void
ph_imports_failed(
	struct ph_window *phone,
	const struct ph_import *import,
	int error)
{
	/* The log the tests read. */
	ph_log("MEDIA failed serial=%lu error=%d", import->serial, error);

	/* A sent message: its media stay with the phone's copy. */
	if (import->sending) {
		ph_view_notice(&phone->view, "The photos and videos could not be kept in the library.", kl_clock_us());
		return;
	}

	/* A received one: its synchronisation, while it runs, tries again. */
	if (phone->sync.running && import->sync_request == phone->sync.request)
		phone->sync.store_failed = 1;
	ph_view_notice(&phone->view, "Media could not be saved; sync to retry", kl_clock_us());
}

/*
 * Frees every import (the window goes, or the compositor went): their
 * temporary originals go; requests under way are dropped with the system.
 */
static void
ph_imports_free(
	struct ph_window *phone)
{
	struct ph_import *import;

	/* Each one. */
	while (phone->imports != NULL) {
		import = phone->imports;
		phone->imports = import->next;
		ph_import_free(import);
	}
}

/* Turns pixels from the window into logical units at the window's scale. */
static double
ph_units(
	unsigned scale,
	double pixels)
{
	/* At 100 % the pixels are the units. */
	if (scale == 0U || scale == KL_SCALE_BASE)
		return pixels;
	return pixels * (double)KL_SCALE_BASE / (double)scale;
}

/* Turns a logical length into pixels at the window's scale. */
static int
ph_pixel(
	int units,
	unsigned scale)
{
	/* At 100 % the units are the pixels. */
	if (scale == 0U || scale == KL_SCALE_BASE)
		return units;
	if (units >= 0)
		return (units * (int)scale + (int)KL_SCALE_BASE / 2) / (int)KL_SCALE_BASE;
	return -((-units * (int)scale + (int)KL_SCALE_BASE / 2) / (int)KL_SCALE_BASE);
}

/* Computes the logical size of the canvas. */
static void
ph_logical_size(
	struct ph_window *phone)
{
	struct kl_rect pixels;
	struct kl_rect units;

	/* Convert pixel canvas size to logical units. */
	pixels.x = 0;
	pixels.y = 0;
	pixels.width = (int)phone->width;
	pixels.height = (int)phone->height;
	kl_canvas_logical(&phone->canvas, &pixels, &units);
	phone->logical_width = (uint32_t)units.width;
	phone->logical_height = (uint32_t)units.height;
}

/* Turns logical damage rectangles into pixel rectangles. */
static void
ph_part_pixels(
	const struct ph_window *phone,
	const struct kl_rect *logical,
	unsigned count,
	struct kl_rect *pixels)
{
	unsigned index;
	int left;
	int top;
	int right;
	int bottom;

	/* Each rectangle, rounded outward and clamped to the pixel canvas. */
	for (index = 0U; index < count; index++) {
		left = (logical[index].x * (int)phone->scale) / (int)KL_SCALE_BASE;
		top = (logical[index].y * (int)phone->scale) / (int)KL_SCALE_BASE;
		right = ((logical[index].x + logical[index].width) * (int)phone->scale + (int)KL_SCALE_BASE - 1) / (int)KL_SCALE_BASE;
		bottom = ((logical[index].y + logical[index].height) * (int)phone->scale + (int)KL_SCALE_BASE - 1) / (int)KL_SCALE_BASE;
		if (left < 0)
			left = 0;
		if (top < 0)
			top = 0;
		if (right > (int)phone->width)
			right = (int)phone->width;
		if (bottom > (int)phone->height)
			bottom = (int)phone->height;
		pixels[index].x = left;
		pixels[index].y = top;
		pixels[index].width = right > left ? right - left : 0;
		pixels[index].height = bottom > top ? bottom - top : 0;
	}
}
