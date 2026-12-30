/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar's window (WS155 p000, p003; calendar.h): a libkeiland
 * application with one window that shows the view (view.c), its menu
 * (File: Quit; View: Today, Previous Month, Next Month, Reduce Motion),
 * and the view's input, a text dropped from another window among it (which
 * makes an event); today is the system's day.  The events and memos
 * are read from ~/Documents/Calendar by the model's thread (model.c, on
 * the store, store.c) at the start, when the window comes to the front and
 * once a minute.  The events of online accounts are read by the feed's
 * thread (feed.c) from the tables their daemon writes, and shown with the
 * others; which calendars show, and in which color, is kept in the user's
 * choices (choices.c).  While the program runs, the alarms of the events
 * (core/alarm.c) are told as notifications, each once across programs; a
 * click on one opens its day.  One copy runs: a later start hands over the
 * day it was asked to show, or that the changes that could not be made were
 * asked for.  Ctrl+Q quits.  What happens is logged on standard error as
 * "CALENDAR" lines for the tests.
 *
 *   calendar [--width=N] [--height=N] [--timeout-s=N] [--reduce-motion] [--show=YYYY-MM-DD] [--unsent]
 */

#include "calendar.h"
#include "account-read.h"
#include "choices.h"
#include "copy-all.h"
#include "editor.h"
#include "event-text.h"
#include "feed.h"
#include "labels.h"
#include "model.h"
#include "trouble.h"
#include "undo.h"
#include "wish.h"
#include "words.h"

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/paths.h"

#include <errno.h>
#include <langinfo.h>
#include <locale.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

/* The fonts, the window's first size, and the longest wait for input. */
#define CAL_FONT			KEILAND_DATADIR "/fonts/keiland.ttf"
#define CAL_FALLBACK_FONT	KEILAND_DATADIR "/fonts/keiland-fallback.ttf"
#define CAL_WIDTH		1280U
#define CAL_HEIGHT		800U
#define CAL_IDLE_MS		1000

/* At the close, how long the deletions held are given to the feed: so many waits of so long. */
#define CAL_FLUSH_ROUNDS	500
#define CAL_FLUSH_NS		10000000L
#define CAL_MOVING_MS		10

/* The time after a finger's touch at which a frame is drawn, so that a long press is taken while the finger is held still. */
#define CAL_PRESS_US		520000U

/* A frame that takes longer than this is logged, in milliseconds (a lit widget's frame on the Pi 4 among them, ws210-p014). */
#define CAL_SLOW_FRAME_MS	100U

/* The menu's action that opens the online accounts in Settings (the window's own: the view does not know it). */
#define CAL_ACTION_ONLINE_ACCOUNT	100U

/* The most glass panels of a frame. */
#define CAL_PANELS_MAX		4U

/* The key Q, which quits with Ctrl. */
#define CAL_KEY_Q		16U

/* The folder of the store under the home. */
#define CAL_STORE_FOLDER	"Documents/Calendar"

/* The code of the model's posts, and how often the files are looked at again (microseconds). */
#define CAL_POST_MODEL		1U
#define CAL_POST_FEED		2U
#define CAL_POST_ALL		3U
#define CAL_RESCAN_US		60000000U

/* The folder of what was told of the alarms, under the home; the most alarms one look says; the longest wait between looks (seconds); the notifications remembered for their click. */
#define CAL_TOLD_FOLDER		".local/share/keiland/calendar"
#define CAL_REMIND_MAX		256U
#define CAL_REMIND_S		60

/* The setting that keeps calendarsync running without an account, for the alarms while the window is closed. */
#define CAL_BACKGROUND_KEY	"calendar.background"
#define CAL_POSTED_MAX		8U

/* The room of an event's web page; a longer one is not opened. */
#define CAL_LINK_ROOM		4096U

/*
 * A notification posted that can be clicked: the request's number until the
 * desktop tells the notification's, and the day it opens.
 */
struct cal_posted {
	uint32_t request;
	uint32_t id;
	struct cal_date date;
};

/* The alarms one look found to be said, with the item of the store of each. */
struct cal_ringing {
	struct ce_told told;
	int64_t now;
	struct ce_ring rings[CAL_REMIND_MAX];
	long items[CAL_REMIND_MAX];
	size_t count;
};

/*
 * The window's state: the application, the window and its input, the
 * frame (its pixels, size and canvas), the text and the style, the view,
 * whether a frame is due, the window changed size, a widget moves, or the
 * view moves by itself, whether the glass was decided, whether a date
 * written in a text has its day before its month, and what was answered to
 * the drag over the window (1 taken, 0 not, -1 nothing yet).
 */
struct cal_window {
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
	struct cal_view view;
	int dirty;

	/*
	 * Only the lit widget changed since the last frame (BUG-226): the next
	 * frame is drawn within the parts kl_ui_take_frame gives, when nothing
	 * else changed (dirty draws the whole window).
	 */
	int lit_changed;

	/* The pointer's buttons held now: while one is, a motion during a card's drag draws the whole window; otherwise only one that lights another widget draws its part (BUG-226). */
	unsigned buttons_held;

	/*
	 * A key or text came since the last press: a widget the keys lit may
	 * show its ring until a press takes the focus away, so that press draws
	 * the whole window (ws210-p014).
	 */
	int keyed;

	/* The left button was last pressed over a day's cell alone: its release there draws the cell alone (a widget pressed elsewhere is drawn again with the whole window). */
	int pressed_cell;

	/* Touch drag state for dragging a kind card or memo onto a date. */
	int touch_drag;
	int32_t touch_id;

	/* When the long press of a finger that is down is due (0: none). */
	uint64_t press_due;

	/* Why the whole window is to be drawn, for the log of a slow frame (NULL: nothing told). */
	const char *why;
	int resized;
	/* Whether the last frame was not shown for the compositor still reading every buffer (it is drawn again after the next dispatch). */
	int present_busy;
	int moving;
	int animating;
	int glass_decided;

	/*
	 * The alarms: the store's revision and the time of the last look, the
	 * moment of the next one, and the notifications posted that can be
	 * clicked (the oldest is given up for a new one).
	 */
	uint64_t reminded_revision;
	int64_t reminded_at;
	int64_t ring_at;
	struct cal_posted posted[CAL_POSTED_MAX];
	size_t posted_next;

	/* Whether the store holds what the files say (the alarms are not looked at before). */
	int loaded;

	/* The desktop's settings, for the one that keeps calendarsync running; NULL without them. */
	struct kl_settings *settings;

	/* The one copy of the program (NULL when there is none), and the system of the desktop the notifications go through. */
	struct kl_instance *instance;
	struct kl_system *system;

	/* The store's root, and when its files were last looked at. */
	char root[1024];
	uint64_t scanned_us;

	/* The reading of the online accounts (NULL without it), the snapshot of them the model shows, and what their daemon last said. */
	struct cf_feed *feed;
	unsigned put_kind;		/* the kind of the wish the feed has */
	int put_out;			/* 1: the feed has one not answered yet */
	int put_held;			/* 1: it is a deletion that was held */
	unsigned held_seen;		/* the view's count of what is hidden, as the model has it */
	int held_marked;		/* 1: something of the model's part is hidden */
	struct ca_all *all;		/* the copy of a whole calendar that runs, and the events it copies */
	void *all_view;
	struct cf_snapshot *feed_shown;
	struct ol_status status;

	/* The user's choices for the calendars (NULL without them), and whether a choice that could not be kept was told. */
	struct cal_choices *choices;
	int choices_failed;

	/* What the line under the days' names was last made for: the months' scroll, the view and the window's size; 1 in note_again after the calendars changed. */
	double note_scroll;
	int note_mode;

	/* The view (CAL_MODE_*) the menu's words and checks are for. */
	int menu_mode;
	uint32_t note_width;
	uint32_t note_height;
	int note_again;

	int day_first;
	int drop_taken;
};

/* The window's menu (Previous and Next Month are of the week or the day while the view shows those). */
static const struct kl_menu_entry cal_menu[] = {
	{ 1U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "File", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 12U, 1U, KL_MENU_ITEM_NORMAL, "New Event", CAL_ACTION_NEW, KL_MENU_ROLE_NEW, KL_MENU_CTRL, 'n' },
	{ 13U, 1U, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 9U, 1U, KL_MENU_ITEM_NORMAL, "Add Online Account", CAL_ACTION_ONLINE_ACCOUNT, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 11U, 1U, KL_MENU_ITEM_NORMAL, "Sync Now", CAL_ACTION_SYNC, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 10U, 1U, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 2U, 1U, KL_MENU_ITEM_NORMAL, "Quit Calendar", CAL_ACTION_QUIT, KL_MENU_ROLE_QUIT, KL_MENU_CTRL, 'q' },
	{ 3U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "View", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 4U, 3U, KL_MENU_ITEM_NORMAL, "Today", CAL_ACTION_TODAY, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 5U, 3U, KL_MENU_ITEM_NORMAL, "Previous Month", CAL_ACTION_PREVIOUS, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 6U, 3U, KL_MENU_ITEM_NORMAL, "Next Month", CAL_ACTION_NEXT, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 14U, 3U, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 15U, 3U, KL_MENU_ITEM_RADIO, "Month", CAL_ACTION_MONTH, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 16U, 3U, KL_MENU_ITEM_RADIO, "Week", CAL_ACTION_WEEK, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 17U, 3U, KL_MENU_ITEM_RADIO, "Day", CAL_ACTION_DAY, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 7U, 3U, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 8U, 3U, KL_MENU_ITEM_CHECKBOX, "Reduce Motion", CAL_ACTION_MOTION, KL_MENU_ROLE_NONE, 0U, 0U }
};

/* The menu of the three dots over the months: what the window's menu has, without its levels. */
static const struct kl_menu_entry cal_more[] = {
	{ 1U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "New Event", CAL_ACTION_NEW, KL_MENU_ROLE_NONE, KL_MENU_CTRL, 'n' },
	{ 2U, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 3U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Today", CAL_ACTION_TODAY, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 4U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Previous Month", CAL_ACTION_PREVIOUS, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 5U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Next Month", CAL_ACTION_NEXT, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 6U, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 7U, KL_MENU_ROOT, KL_MENU_ITEM_RADIO, "Month", CAL_ACTION_MONTH, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 8U, KL_MENU_ROOT, KL_MENU_ITEM_RADIO, "Week", CAL_ACTION_WEEK, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 9U, KL_MENU_ROOT, KL_MENU_ITEM_RADIO, "Day", CAL_ACTION_DAY, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 10U, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 11U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Sync Now", CAL_ACTION_SYNC, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 12U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Add Online Account", CAL_ACTION_ONLINE_ACCOUNT, KL_MENU_ROLE_NONE, 0U, 0U }
};

/* The names of the step back and the step on, by the view (CAL_MODE_*). */
static const char *const cal_step_labels[3][2] = {
	{ "Previous Month", "Next Month" },
	{ "Previous Week", "Next Week" },
	{ "Previous Day", "Next Day" }
};

int main(int argc, char **argv);
static int cal_parse(int argc, char **argv, unsigned *width, unsigned *height, unsigned *timeout, int *reduce_motion, const char **show, int *unsent);
static int cal_date_read(const char *text, struct cal_date *date);
static void cal_handed_over(struct cal_window *calendar);
static void cal_clicks(struct cal_window *calendar);
static void cal_troubles(struct cal_window *calendar);
static void cal_today(struct cal_date *today);
static int cal_day_first(void);
static void cal_drop_over(struct cal_window *calendar, const struct kl_window_event *event);
static void cal_drop_leave(struct cal_window *calendar);
static void cal_drop(struct cal_window *calendar);
static void cal_states(struct cal_window *calendar);
static void cal_language(struct cal_window *calendar, const char *language);
static void cal_menu_set(struct cal_window *calendar);
static void cal_menu_words(const struct cal_window *calendar, struct kl_menu_entry *entries, size_t count);
static void cal_more_open(struct cal_window *calendar);
static int cal_loop(struct cal_window *calendar, unsigned timeout);
static void cal_action(struct cal_window *calendar, unsigned action);
static void cal_input(struct cal_window *calendar, const struct kl_window_event *event);
static int cal_button_cell(struct cal_window *calendar, const struct kl_window_event *event, struct kl_rect *rect);
static void cal_dirty(struct cal_window *calendar, const char *why);
static void cal_pane_redraw(struct cal_window *calendar, unsigned flags);
static void cal_pane_flush(struct cal_window *calendar, uint64_t now_us, int all);
static unsigned cal_add_part(struct kl_rect *parts, unsigned count, const struct kl_rect *rect);
static int cal_resize(struct cal_window *calendar);
static void cal_draw(struct cal_window *calendar, uint64_t now_us);
static void cal_slow_frame(const struct cal_window *calendar, uint64_t started, uint64_t drawn, const struct kl_rect *parts, unsigned count, const char *why);
static int cal_wait(const struct cal_window *calendar, uint64_t now_us);
static void cal_store_start(struct cal_window *calendar);
static void cal_model_start(struct cal_window *calendar);
static void cal_model_notify(void *context);
static void cal_feed_start(struct cal_window *calendar);
static void cal_feed_ready(void *context);
static void cal_feed_take(struct cal_window *calendar);
static void cal_put_answered(struct cal_window *calendar, int error, int half, unsigned lacks, const struct cal_date *span);
static void cal_held_follow(struct cal_window *calendar);
static void cal_held_flush(struct cal_window *calendar);
static void cal_feed_days(struct cal_window *calendar);
static void cal_accounts_show(struct cal_window *calendar);
static unsigned cal_account_mark(const struct cal_window *calendar, const struct cf_account *account);
static void cal_choices_start(struct cal_window *calendar);
static void cal_choices_local(struct cal_window *calendar);
static void cal_lists_follow(struct cal_window *calendar);
static void cal_choices_accounts(struct cal_window *calendar);
static int cal_choices_one(struct cal_window *calendar, const struct cal_choice *choice);
static void cal_choices_keep(struct cal_window *calendar);
static void cal_view_asked(struct cal_window *calendar);
static void cal_editor_asked(struct cal_window *calendar);
static void cal_all_asked(struct cal_window *calendar);
static void cal_all_ready(void *context);
static void cal_all_take(struct cal_window *calendar);
static void cal_all_end(struct cal_window *calendar);
static void cal_event_open(struct cal_window *calendar, size_t item);
static void cal_web_open(struct cal_window *calendar, const char *link);
static void cal_range_note(struct cal_window *calendar);
static void cal_month_words(int year, int month, char *out, size_t size);
static void cal_remind(struct cal_window *calendar);
static void cal_background(struct cal_window *calendar, int to_come);
static struct cal_alarmed *cal_remind_accounts(const struct cal_window *calendar, size_t *count);
static int cal_ring_take(void *context, long item, const struct ce_ring *ring);
static void cal_ring_notify(struct cal_window *calendar, const struct ce_say *say, const char *locked);
static double cal_units(unsigned scale, double pixels);
static int cal_pixel(int units, unsigned scale);
static void cal_logical_size(struct cal_window *calendar);
static void cal_part_pixels(const struct cal_window *calendar, const struct kl_rect *logical, unsigned count, struct kl_rect *pixels);

/*
 * Runs Calendar.
 */
int
main(
	int argc,
	char **argv)
{
	struct kl_window_options window_options;
	struct kl_app_options app_options;
	static struct cal_window calendar;
	struct cal_date today;
	struct cal_date shown;
	char request[32];
	const char *show;
	unsigned timeout;
	unsigned width;
	unsigned height;
	int reduce_motion;
	int unsent;
	int status;
	int error;

	/* The command line. */
	status = cal_parse(argc, argv, &width, &height, &timeout, &reduce_motion, &show, &unsent);
	if (status != 0) {
		fprintf(stderr, "usage: calendar [--width=N] [--height=N] [--timeout-s=N] [--reduce-motion] [--show=YYYY-MM-DD] [--unsent]\n");
		return 2;
	}

	/* One Calendar: a later start hands its day or request to the one that runs and ends; without the socket this one runs on its own. */
	request[0] = '\0';
	if (show != NULL)
		(void)snprintf(request, sizeof(request), "show=%s", show);
	if (unsent)
		(void)snprintf(request, sizeof(request), "unsent");
	error = kl_instance_open("calendar", request, &calendar.instance);
	if (error != 0) {
		cal_log("INSTANCE alone errno=%d", error);
	} else if (calendar.instance == NULL) {
		cal_log("DONE reason=handed-over");
		return 0;
	}

	/* The fonts; without them the view shows no words. */
	error = kl_text_open(&calendar.text, CAL_FONT, CAL_FALLBACK_FONT);
	if (error != 0)
		cal_log("FONT missing error=%d", error);

	/* The store opened (the model reads it once the window is there), then the view's state for today, its motion as asked. */
	cal_store_start(&calendar);
	calendar.drop_taken = -1;
	calendar.day_first = cal_day_first();
	cal_today(&today);
	error = cal_view_init(&calendar.view, &today, kl_clock_us());
	if (error != 0) {
		cal_log("FAILED operation=view error=%d", error);
		return 1;
	}
	if (unsent)
		cal_view_troubles_show(&calendar.view, NULL, kl_clock_us());

	/* The day asked for on the command line. */
	if (show != NULL) {
		(void)cal_date_read(show, &shown);
		cal_view_show(&calendar.view, &shown, kl_clock_us());
	}

	/* The calendars the user hid. */
	cal_choices_start(&calendar);

	/* The motion, reduced when asked, and any saved pane widths. */
	calendar.view.reduce_motion = reduce_motion;
	pn_keep_load(&calendar.view.panes, "calendar");

	/* The application. */
	memset(&app_options, 0, sizeof(app_options));
	app_options.application = "calendar";
	calendar.app = kl_app_open(&app_options);
	if (calendar.app == NULL) {
		cal_log("FAILED operation=app error=%d", errno);
		cal_view_release(&calendar.view);
		return 1;
	}

	/* The desktop's settings, where the alarms to come are told. */
	calendar.settings = kl_settings_open(kl_app_display(calendar.app), NULL);

	/* The words in the desktop's language, before the window's title. */
	error = kl_tr_open("calendar", kl_app_language(calendar.app));
	if (error != 0)
		cal_log("LANGUAGE error=%d", error);

	/* Its window. */
	memset(&window_options, 0, sizeof(window_options));
	window_options.title = kl_tr("Calendar");
	window_options.width = width;
	window_options.height = height;
	window_options.present = KL_PRESENT_VULKAN;
	calendar.window = kl_app_window_create(calendar.app, &window_options);
	if (calendar.window == NULL) {
		cal_log("FAILED operation=window error=%d", errno);
		kl_settings_close(calendar.settings);
		kl_app_close(calendar.app);
		cal_view_release(&calendar.view);
		return 1;
	}

	/*
	 * A text dropped on the window makes an event.  The file names and
	 * the pictures are offered to be taken too, so that a drag that has
	 * them is told apart from a text's and refused.
	 */
	error = kl_window_accept_drops(calendar.window, KL_DROP_TEXT | KL_DROP_URIS | KL_DROP_IMAGE);
	if (error != 0)
		cal_log("DND accept=refused errno=%d", error);

	/* Follow the compositor's scale. */
	error = kl_window_follow_scale(calendar.window);
	if (error != 0)
		cal_log("SCALE follow=refused errno=%d", error);
	calendar.scale = kl_window_scale(calendar.window);
	if (calendar.scale == 0U)
		calendar.scale = KL_SCALE_BASE;

	/*
	 * The pointer's motions merged, and each frame drawn once the
	 * compositor took the last one (ws210-p014 F2): the pointer crossing
	 * the panes while a frame is on its way draws its latest place once,
	 * not a frame queued for every widget it crossed (2026-10-12, the Pi 4:
	 * a lit cell shown 300 ms late, after the pointer had gone).
	 */
	error = kl_window_set_pacing(calendar.window, KL_PACING_MOTION | KL_PACING_FRAME, 0U);
	cal_log("PACING motion=1 frame=1 errno=%d", error);

	/* The input of its frames. */
	calendar.ui = kl_ui_create();
	if (calendar.ui == NULL) {
		cal_log("FAILED operation=ui error=%d", errno);
		kl_settings_close(calendar.settings);
		kl_app_close(calendar.app);
		cal_view_release(&calendar.view);
		return 1;
	}
	kl_ui_set_scale(calendar.ui, calendar.scale);

	/* The menu and the style (opaque until the first frame finds whether the window can stand on glass). */
	cal_menu_set(&calendar);
	cal_states(&calendar);
	calendar.style.text = &calendar.text;
	calendar.style.theme = kl_theme_default();
	calendar.style.glass = 0;
	calendar.view.glass = 0;

	/* A later start of Calendar arrives as the application's event. */
	if (calendar.instance != NULL) {
		error = kl_instance_bind(calendar.instance, calendar.app);
		if (error != 0)
			cal_log("INSTANCE bind error=%d", error);
	}

	/* The events and memos kept, read by the model's thread, then the online accounts' by the feed's. */
	cal_model_start(&calendar);
	cal_feed_start(&calendar);

	/* What copies of calendars ended long ago left behind goes. */
	if (calendar.root[0] != '\0')
		ca_all_sweep(calendar.root, (int64_t)time(NULL));

	/* The loop until the window closes, then flush any pending pane width saves. */
	status = cal_loop(&calendar, timeout);
	cal_pane_flush(&calendar, kl_clock_us(), 1);

	/* Everything goes. */
	kl_ui_destroy(calendar.ui);
	if (calendar.canvas_made)
		kl_canvas_release(&calendar.canvas);
	free(calendar.pixels);
	cal_all_end(&calendar);
	cal_held_flush(&calendar);
	cf_close(calendar.feed);
	cf_snapshot_free(calendar.feed_shown);
	cal_choices_close(calendar.choices);
	cal_model_close();
	kl_instance_close(calendar.instance);
	kl_settings_close(calendar.settings);
	kl_app_close(calendar.app);
	cal_view_release(&calendar.view);
	kl_text_close(&calendar.text);
	cal_store_close();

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
cal_log(
	const char *format,
	...)
{
	va_list arguments;

	/* The line. */
	va_start(arguments, format);
	fputs("CALENDAR ", stderr);
	vfprintf(stderr, format, arguments);
	fputc('\n', stderr);
	va_end(arguments);
}

/*
 * Reads the command line; nonzero when it cannot be read.
 */
static int
cal_parse(
	int argc,
	char **argv,
	unsigned *width,
	unsigned *height,
	unsigned *timeout,
	int *reduce_motion,
	const char **show,
	int *unsent)
{
	struct cal_date date;
	int status;
	int index;
	int same;

	/* The defaults. */
	*width = CAL_WIDTH;
	*height = CAL_HEIGHT;
	*timeout = 0U;
	*reduce_motion = 0;
	*show = NULL;
	*unsent = 0;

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

		/* The motion reduced. */
		same = strcmp(argv[index], "--reduce-motion");
		if (same == 0) {
			*reduce_motion = 1;
			continue;
		}

		/* The changes that could not be made. */
		same = strcmp(argv[index], "--unsent");
		if (same == 0) {
			*unsent = 1;
			continue;
		}

		/* The day to show. */
		same = strncmp(argv[index], "--show=", 7U);
		if (same == 0) {
			status = cal_date_read(argv[index] + 7, &date);
			if (status != 0)
				return -1;
			*show = argv[index] + 7;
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

/* Reads a day written YYYY-MM-DD; nonzero when it is none. */
static int
cal_date_read(
	const char *text,
	struct cal_date *date)
{
	size_t index;
	size_t length;
	int days;

	/* Ten characters: digits and the two marks. */
	length = strlen(text);
	if (length != 10U)
		return -1;
	for (index = 0; index < length; index++) {
		if (index == 4U || index == 7U) {
			if (text[index] != '-')
				return -1;
		} else if (text[index] < '0' || text[index] > '9') {
			return -1;
		}
	}
	date->year = atoi(text);
	date->month = atoi(text + 5);
	date->day = atoi(text + 8);

	/* A day of a month there is. */
	if (date->year < 1 || date->month < 1 || date->month > 12)
		return -1;
	days = cal_days_in_month(date->year, date->month);
	if (date->day < 1 || date->day > days)
		return -1;

	/* Succeeded: a day. */
	return 0;
}

/*
 * Runs the window until it closes, Quit or the timeout; nonzero when
 * something failed.
 */
static int
cal_loop(
	struct cal_window *calendar,
	unsigned timeout)
{
	struct kl_app_event event;
	uint64_t started;
	uint64_t now;
	unsigned pane_flags;
	unsigned cursor;
	int animating;
	int ended;
	int status;
	int taken;
	int wait;

	/* The first frame. */
	status = cal_resize(calendar);
	if (status != 0)
		return -1;
	cal_log("READY width=%u height=%u", calendar->width, calendar->height);

	/* Each round: the input, then a frame when something changed. */
	started = kl_clock_us();
	for (;;) {
		/* Waits for the compositor, or for the time something moves. */
		now = kl_clock_us();
		wait = cal_wait(calendar, now);
		status = kl_app_dispatch(calendar->app, wait);
		if (status != 0) {
			cal_log("DONE reason=disconnected");
			return 0;
		}

		/* The window's input and the actions of its menu. */
		for (;;) {
			taken = kl_app_take(calendar->app, &event);
			if (!taken)
				break;

			/* The model read something new. */
			if (event.kind == KL_APP_POST && event.code == CAL_POST_MODEL) {
				(void)cal_model_take();
				calendar->loaded = cal_model_loaded();
				cal_lists_follow(calendar);
				cal_dirty(calendar, "model");
				continue;
			}

			/* The online accounts changed. */
			if (event.kind == KL_APP_POST && event.code == CAL_POST_FEED) {
				cal_feed_take(calendar);
				continue;
			}

			/* The copy of a calendar got further. */
			if (event.kind == KL_APP_POST && event.code == CAL_POST_ALL) {
				cal_all_take(calendar);
				continue;
			}

			/* A later start of Calendar handed over its day. */
			if (event.kind == KL_APP_INSTANCE) {
				cal_handed_over(calendar);
				continue;
			}

			/* The desktop's language changed: the words, the menu and the title follow. */
			if (event.kind == KL_APP_LANGUAGE) {
				cal_language(calendar, event.language);
				continue;
			}

			/* The desktop's appearance changed: the theme's colours are new, the window is drawn again (ws089-p017). */
			if (event.kind == KL_APP_THEME) {
				cal_dirty(calendar, "theme");
				continue;
			}

			/* Another window's event is not this one's. */
			if (event.kind != KL_APP_WINDOW || event.window != calendar->window)
				continue;

			/* An action of the menu, or input. */
			if (event.input.kind == KL_WINDOW_ACTION) {
				cal_action(calendar, event.input.code);
				cal_states(calendar);
				cal_dirty(calendar, "action");
			} else {
				cal_input(calendar, &event.input);
			}
		}

		/* The end: the window closed or Quit. */
		now = kl_clock_us();
		if (calendar->press_due != 0U && now >= calendar->press_due) {
			calendar->press_due = 0;
			cal_dirty(calendar, "long_press");
		}
		if (calendar->view.quit) {
			cal_log("DONE reason=close");
			return 0;
		}

		/* The timeout, when one was given. */
		if (timeout != 0U && now - started >= (uint64_t)timeout * 1000000U) {
			cal_log("DONE reason=timeout");
			return 0;
		}

		/* A new size. */
		if (calendar->resized) {
			calendar->resized = 0;
			status = cal_resize(calendar);
			if (status != 0)
				return -1;
		}

		/* The view's notice gone: drawn without it. */
		if (calendar->view.notice[0] != '\0' && now >= calendar->view.notice_until) {
			calendar->view.notice[0] = '\0';
			cal_dirty(calendar, "notice");
		}

		/* The time to take back a deletion ended: a held one is let go. */
		ended = cal_view_undo_tick(&calendar->view, now);
		if (ended)
			cal_dirty(calendar, "undo");

		/* The files another program may have changed. */
		if (now - calendar->scanned_us >= CAL_RESCAN_US) {
			calendar->scanned_us = now;
			cal_model_rescan();
		}

		/* A click on a notification, and the alarms due. */
		cal_clicks(calendar);
		cal_remind(calendar);

		/* Advances pane timers (delayed keyboard saves and reset redraws). */
		pane_flags = pn_tick(&calendar->view.panes, calendar->ui, now);
		cal_pane_redraw(calendar, pane_flags);

		/* The pointer's shape follows the gap under it; the same shape again sends nothing. */
		cursor = pn_cursor(&calendar->view.panes);
		(void)kl_window_set_cursor(calendar->window, cursor);

		/* Something of the view moving by itself (a page turning, a cell sinking, a drag): a frame at its pace; a notice waiting to go is no motion. */
		animating = cal_view_animating(&calendar->view);
		if (animating)
			calendar->animating = 1;

		/* A frame, followed by saving due pane widths and logging any completed drag report. */
		cal_draw(calendar, now);
		cal_pane_flush(calendar, now, 0);

		/* What the view was asked in the frame: choices to keep, Settings to open, an account's event to open or change; and the line for the month now in view. */
		cal_choices_keep(calendar);
		cal_view_asked(calendar);
		cal_editor_asked(calendar);
		cal_held_follow(calendar);
		cal_all_asked(calendar);
		cal_range_note(calendar);

		/* Another view in the middle: the menu names and checks it. */
		if (calendar->view.mode != calendar->menu_mode) {
			cal_menu_set(calendar);
			cal_states(calendar);
		}

		/* The days the accounts' events are wanted for, as the view now shows them. */
		cal_feed_days(calendar);
	}
}

/* Carries out an action of the menu or the view: Add Online Account starts Settings on the accounts' page, Sync Now asks the daemon, every other is the view's. */
static void
cal_action(
	struct cal_window *calendar,
	unsigned action)
{
	struct kl_launch_options options;
	const char *arguments[3];
	int error;

	/* The services asked now. */
	if (action == CAL_ACTION_SYNC) {
		cf_sync(calendar->feed);
		cal_log("SYNC asked");
		return;
	}

	/* The view's own. */
	if (action != CAL_ACTION_ONLINE_ACCOUNT && action != CAL_ACTION_ACCOUNTS) {
		cal_view_action(&calendar->view, action, kl_clock_us());
		return;
	}

	/* Settings, on the page of the accounts. */
	arguments[0] = KEILAND_BINDIR "/settings";
	arguments[1] = "cloud";
	arguments[2] = NULL;
	memset(&options, 0, sizeof(options));
	options.argv = arguments;
	options.from = calendar->window;
	error = kl_launch(calendar->app, &options);
	cal_log("SETTINGS cloud error=%d", error);
	if (error != 0)
		cal_view_notice(&calendar->view, kl_tr("Settings could not be opened."), kl_clock_us());
}

/*
 * Gives one input of the window to the view's widgets, or takes it as a
 * key of the window.
 */
static void
cal_input(
	struct cal_window *calendar,
	const struct kl_window_event *event)
{
	struct kl_rect cell;
	struct kl_window_event axis;
	unsigned pane_flags;
	double tx;
	double ty;
	int on_cell;
	int changed;
	int redraw;
	int taken;

	/* Lets the panes handle gap drags first, or releases pane state during a card drag. */
	if (calendar->touch_drag || calendar->view.dragging >= 0) {
		pane_flags = pn_let_go(&calendar->view.panes, calendar->ui);
		cal_pane_redraw(calendar, pane_flags);
	} else {
		pane_flags = pn_input(&calendar->view.panes, calendar->ui, event, calendar->scale);
		cal_pane_redraw(calendar, pane_flags);
		if ((pane_flags & PN_TOOK) != 0U)
			return;
	}

	/*
	 * Any input may change the view, but a motion of the pointer only when
	 * it lights another widget or drags, and the pointer leaving only the
	 * widget it lit (BUG-226: a frame for every motion left the pointer
	 * behind), and the left button over a day of the months only that
	 * day's cell; a drag over the window draws only when what it shows
	 * changes.
	 */
	if (event->kind != KL_WINDOW_MOTION &&
	    event->kind != KL_WINDOW_LEAVE &&
	    event->kind != KL_WINDOW_BUTTON &&
	    event->kind != KL_WINDOW_RESIZE &&
	    event->kind != KL_WINDOW_SCALE &&
	    event->kind != KL_WINDOW_DROP_ENTER &&
	    event->kind != KL_WINDOW_DROP_MOTION &&
	    event->kind != KL_WINDOW_DROP_LEAVE &&
	    event->kind != KL_WINDOW_DROP &&
	    event->kind != KL_WINDOW_DROP_ACTION)
		cal_dirty(calendar, "input");

	/* Each kind of input. */
	switch (event->kind) {
	case KL_WINDOW_DROP_ENTER:
	case KL_WINDOW_DROP_MOTION:
		cal_drop_over(calendar, event);
		break;
	case KL_WINDOW_DROP_LEAVE:
		cal_drop_leave(calendar);
		break;
	case KL_WINDOW_DROP:
		cal_drop(calendar);
		break;
	case KL_WINDOW_MOTION:
		/*
		 * A drag of a card draws the whole window; another lit widget only
		 * its part (BUG-226), held button or not; a button held still over
		 * the same widget draws nothing.
		 */
		redraw = kl_ui_pointer_motion(calendar->ui, cal_units(calendar->scale, event->x), cal_units(calendar->scale, event->y));
		if (calendar->buttons_held != 0U && calendar->view.dragging >= 0)
			cal_dirty(calendar, "drag");
		else if (redraw)
			calendar->lit_changed = 1;
		break;
	case KL_WINDOW_LEAVE:
		/* The lit widget goes dark: its part alone, or the whole window while a button is held. */
		redraw = kl_ui_pointer_leave(calendar->ui);
		if (calendar->buttons_held != 0U)
			cal_dirty(calendar, "leave");
		else if (redraw)
			calendar->lit_changed = 1;
		break;
	case KL_WINDOW_BUTTON:
		/* The buttons held, for the motions of a drag. */
		if (event->pressed)
			calendar->buttons_held++;
		else if (calendar->buttons_held != 0U)
			calendar->buttons_held--;

		/* Whether it is the left button over a day's cell alone, found before a press takes the focus away. */
		on_cell = cal_button_cell(calendar, event, &cell);
		if (event->code == KL_BUTTON_LEFT && event->pressed) {
			calendar->pressed_cell = on_cell;
		} else if (event->code == KL_BUTTON_LEFT && !calendar->pressed_cell) {
			/* The release of a press made elsewhere: what it held is drawn again. */
			on_cell = 0;
		}
		if (event->pressed)
			calendar->keyed = 0;

		/* The left button presses the widgets. */
		redraw = kl_ui_pointer_motion(calendar->ui, cal_units(calendar->scale, event->x), cal_units(calendar->scale, event->y));
		if (event->code == KL_BUTTON_LEFT)
			(void)kl_ui_pointer_button(calendar->ui, event->pressed, event->arrival_us);
		if (event->code == KL_BUTTON_RIGHT && event->pressed)
			cal_view_context(&calendar->view, cal_units(calendar->scale, event->x), cal_units(calendar->scale, event->y));

		/*
		 * Over a day's cell, a press changes nothing drawn and a release
		 * (a click, which may choose the day) draws the cell alone; the
		 * view draws again what choosing the day changes in the same
		 * frame (ws210-p014, 2026-10-12: the whole window drawn for the
		 * press, the click and the frame after it made a click show on
		 * the Pi 4 some 800 ms late).  Any other button, the whole window.
		 */
		if (!on_cell) {
			cal_dirty(calendar, "button");
		} else if (!event->pressed) {
			kl_ui_damage(calendar->ui, &cell);
			calendar->lit_changed = 1;
		} else if (redraw) {
			calendar->lit_changed = 1;
		}
		break;
	case KL_WINDOW_AXIS:
	case KL_WINDOW_AXIS_STOP:
		/* The wheel glides; a touch pad's fingers hold the content, and it flies on when they lift (BUG-211). */
		/* A touch pad's distances are the window's pixels, which kl_ui takes in logical ones; a wheel's are as they were. */
		axis = *event;
		if (axis.axis_source == KL_AXIS_SOURCE_FINGER) {
			axis.dx = cal_units(calendar->scale, axis.dx);
			axis.dy = cal_units(calendar->scale, axis.dy);
		}
		taken = kl_ui_axis(calendar->ui, &axis);
		if (taken == KL_UI_AXIS_FLUNG)
			cal_log("KINETIC fling source=finger");
		break;
	case KL_WINDOW_TOUCH_DOWN:
		tx = cal_units(calendar->scale, event->x);
		ty = cal_units(calendar->scale, event->y);
		taken = 0;
		if (!calendar->touch_drag)
			taken = cal_view_drag_begin(&calendar->view, tx, ty);
		if (taken) {
			calendar->touch_drag = 1;
			calendar->touch_id = event->id;
			pane_flags = pn_let_go(&calendar->view.panes, calendar->ui);
			cal_pane_redraw(calendar, pane_flags);
			cal_dirty(calendar, "touch_drag");
		} else {
			(void)kl_ui_touch_down(calendar->ui, event->id, event->time_us, event->arrival_us, tx, ty);
			calendar->press_due = kl_clock_us() + CAL_PRESS_US;
		}
		break;
	case KL_WINDOW_TOUCH_MOTION:
		tx = cal_units(calendar->scale, event->x);
		ty = cal_units(calendar->scale, event->y);
		if (calendar->touch_drag && event->id == calendar->touch_id) {
			taken = cal_view_drag_move(&calendar->view, tx, ty);
			if (taken)
				cal_dirty(calendar, "touch_drag");
		} else {
			(void)kl_ui_touch_motion(calendar->ui, event->id, event->time_us, event->arrival_us, tx, ty);
		}
		break;
	case KL_WINDOW_TOUCH_UP:
		calendar->press_due = 0;
		if (calendar->touch_drag && event->id == calendar->touch_id) {
			cal_view_drag_end(&calendar->view, calendar->view.drag_x, calendar->view.drag_y, event->arrival_us, 0);
			calendar->touch_drag = 0;
			cal_dirty(calendar, "touch_drag");
		} else {
			(void)kl_ui_touch_up(calendar->ui, event->id, event->time_us, event->arrival_us);
		}
		break;
	case KL_WINDOW_TOUCH_CANCEL:
		calendar->press_due = 0;
		if (calendar->touch_drag) {
			cal_view_drag_end(&calendar->view, calendar->view.drag_x, calendar->view.drag_y, event->arrival_us, 1);
			calendar->touch_drag = 0;
			cal_dirty(calendar, "touch_drag");
		}
		(void)kl_ui_touch_cancel(calendar->ui, event->arrival_us);
		break;
	case KL_WINDOW_KEY:
		/* Ctrl+Q quits; the other keys go to the widgets, and those no widget takes to the view. */
		calendar->keyed = 1;
		if (event->pressed &&
		    (event->modifiers & KL_MOD_CTRL) != 0U &&
		    event->code == CAL_KEY_Q)
			calendar->view.quit = 1;
		else
			(void)kl_ui_key(calendar->ui, event->code, event->pressed, event->modifiers);
		break;
	case KL_WINDOW_TEXT_COMMIT:
	case KL_WINDOW_TEXT_PREEDIT:
	case KL_WINDOW_TEXT_DELETE:
		/* Text from an input method or the on-screen keyboard, for the field with the keyboard (BUG-203, BUG-204). */
		calendar->keyed = 1;
		(void)kl_ui_text(calendar->ui, event);
		break;
	case KL_WINDOW_RESIZE:
		calendar->resized = 1;
		break;
	case KL_WINDOW_SCALE:
		calendar->scale = kl_window_scale(calendar->window);
		if (calendar->scale == 0U)
			calendar->scale = KL_SCALE_BASE;
		kl_ui_set_scale(calendar->ui, calendar->scale);
		if (calendar->canvas_made) {
			kl_canvas_set_scale(&calendar->canvas, calendar->scale);
			cal_logical_size(calendar);
		}
		cal_dirty(calendar, "scale");
		break;
	case KL_WINDOW_CLOSE:
		calendar->view.quit = 1;
		break;
	case KL_WINDOW_FOCUS:
		cf_front(calendar->feed, event->pressed);

		/* The window came to the front: another program may have changed the files or the choices. */
		if (event->pressed) {
			calendar->scanned_us = kl_clock_us();
			cal_model_rescan();
			changed = cal_choices_refresh(calendar->choices);
			if (changed == 1) {
				cal_choices_local(calendar);
				cal_choices_accounts(calendar);
				cal_dirty(calendar, "choices");
			}
		}
		break;
	default:
		break;
	}
}

/*
 * Finds whether a button's press or release is the left button's over a
 * day's cell of the last frame, which changes nothing else (no card or
 * memo dragged, no field with the keyboard, no widget the keys lit): 1
 * with the cell's part, 0 otherwise.
 */
static int
cal_button_cell(
	struct cal_window *calendar,
	const struct kl_window_event *event,
	struct kl_rect *rect)
{
	int wanted;
	int found;
	int popup;

	/* Only the left button, with nothing dragged and nothing over the window. */
	if (event->code != KL_BUTTON_LEFT)
		return 0;
	popup = cal_view_popup(&calendar->view);
	if (calendar->view.dragging >= 0 || popup)
		return 0;

	/* A field with the keyboard, or a widget the keys may have lit, loses the focus to a press. */
	wanted = kl_ui_text_wanted(calendar->ui, NULL);
	if (wanted)
		return 0;
	if (calendar->keyed)
		return 0;

	/* The cell under the pointer. */
	found = cal_view_cell_at(&calendar->view, cal_units(calendar->scale, event->x), cal_units(calendar->scale, event->y), rect);
	return found;
}

/*
 * Asks for the whole window in the next frame, and tells why for the log
 * of a slow frame (the first reason since the last frame).
 */
static void
cal_dirty(
	struct cal_window *calendar,
	const char *why)
{
	/* The first reason is kept. */
	if (calendar->why == NULL)
		calendar->why = why;

	/* The whole window. */
	calendar->dirty = 1;
}

/* Applies pane redraw flags: a whole-window redraw, or a partial damage update. */
static void
cal_pane_redraw(
	struct cal_window *calendar,
	unsigned flags)
{
	/* A width change requires drawing the whole window. */
	if ((flags & PN_WHOLE) != 0U) {
		cal_dirty(calendar, "pane");
		return;
	}

	/* An indicator or guide-line change redraws only its damaged bands. */
	if ((flags & PN_PART) != 0U)
		calendar->lit_changed = 1;
}

/* Saves due pane width changes and logs any completed drag timing report. */
static void
cal_pane_flush(
	struct cal_window *calendar,
	uint64_t now_us,
	int all)
{
	struct pn_report report;
	int error;
	int has_report;

	/* Writes due chosen widths to calendar.conf, logging once on failure. */
	error = pn_keep_save(&calendar->view.panes, "calendar", now_us, all);
	if (error != 0)
		cal_log("PANE save-failed error=%d", error);

	/* Logs the timing summary once a pane drag finishes. */
	has_report = pn_take_report(&calendar->view.panes, &report);
	if (has_report) {
		cal_log("PANE index=%u from=%d to=%d way=%s frames=%u longest_us=%llu whole_us=%llu",
			report.index,
			report.from,
			report.to,
			report.way,
			report.frames,
			(unsigned long long)report.longest_us,
			(unsigned long long)report.whole_us);
	}
}

/*
 * Adds a part to a frame's parts (KL_FRAME_PARTS_MAX at most; beyond them
 * merged into the last one) and returns how many there are.
 */
static unsigned
cal_add_part(
	struct kl_rect *parts,
	unsigned count,
	const struct kl_rect *rect)
{
	struct kl_rect *last;
	int right;
	int bottom;

	/* A part of its own, while there is room. */
	if (count < KL_FRAME_PARTS_MAX) {
		parts[count] = *rect;
		return count + 1U;
	}

	/* Otherwise the last part grows to hold it. */
	last = &parts[count - 1U];
	right = last->x + last->width;
	if (rect->x + rect->width > right)
		right = rect->x + rect->width;
	bottom = last->y + last->height;
	if (rect->y + rect->height > bottom)
		bottom = rect->y + rect->height;
	if (rect->x < last->x)
		last->x = rect->x;
	if (rect->y < last->y)
		last->y = rect->y;
	last->width = right - last->x;
	last->height = bottom - last->y;
	return count;
}

/*
 * Remakes the presenter and the canvas at the window's size; nonzero when
 * it cannot.
 */
static int
cal_resize(
	struct cal_window *calendar)
{
	uint32_t *pixels;
	int see_through;
	int status;

	/* The presenter at the window's size. */
	status = kl_window_present_resize(calendar->window, &calendar->width, &calendar->height);
	if (status != 0) {
		cal_log("FAILED operation=present error=%d", status);
		return -1;
	}

	/* The compositor's glass, when the frames are blended by their alpha (decided at the first size). */
	if (!calendar->glass_decided) {
		calendar->glass_decided = 1;
		see_through = kl_window_see_through(calendar->window);
		if (see_through) {
			calendar->style.glass = 1;
			calendar->view.glass = 1;
		}

		/* The log line the tests read. */
		cal_log("GLASS see_through=%d", see_through);
	}

	/* A frame's pixels of its size. */
	pixels = malloc((size_t)calendar->width * (size_t)calendar->height * sizeof(pixels[0]));
	if (pixels == NULL)
		return -1;

	/* The canvas on them, in place of the old one. */
	if (calendar->canvas_made)
		kl_canvas_release(&calendar->canvas);
	calendar->canvas_made = 0;
	free(calendar->pixels);
	calendar->pixels = pixels;
	status = kl_canvas_init(&calendar->canvas, calendar->pixels, (size_t)calendar->width, (int)calendar->width, (int)calendar->height);
	if (status != 0)
		return -1;
	kl_canvas_set_scale(&calendar->canvas, calendar->scale);
	cal_logical_size(calendar);

	/* Succeeded: drawn again at the new size. */
	calendar->canvas_made = 1;
	calendar->style.canvas = &calendar->canvas;
	cal_dirty(calendar, "resize");
	return 0;
}

/*
 * Draws and shows a frame when something changed or moves, then takes the
 * keys no widget took.
 */
static void
cal_draw(
	struct cal_window *calendar,
	uint64_t now_us)
{
	struct kl_glass_panel panels[CAL_PANELS_MAX];
	struct kl_event event;
	struct kl_rect parts[KL_FRAME_PARTS_MAX];
	struct kl_rect redraw[CAL_REDRAW_MAX];
	const char *why;
	uint64_t started;
	uint64_t drawn;
	uint64_t ended;
	unsigned part_count;
	unsigned pane_flags;
	unsigned index;
	size_t redraw_count;
	size_t count;
	int desk_only;
	int animating_before;
	int partial;
	int whole;
	int need;
	int pace;
	int status;
	int error;
	int taken;

	/* Nothing changed and nothing moves: no frame. */
	if (!calendar->dirty &&
	    !calendar->moving &&
	    !calendar->animating &&
	    !calendar->lit_changed)
		return;

	/*
	 * A frame once the compositor took the last one (ws210-p014 F2.2):
	 * until then nothing is consumed, so what changes meanwhile is drawn
	 * as one frame in its latest state.
	 */
	pace = kl_window_frame_wait(calendar->window, now_us);
	if (pace != 0)
		return;

	/* Only the desk calendar moving (no input, no widget moving): its frame alone, cheaper than the whole view. */
	started = kl_clock_us();
	desk_only = 0;
	if (!calendar->dirty && !calendar->moving && calendar->animating)
		desk_only = cal_view_desk_only(&calendar->view);
	animating_before = calendar->animating;
	calendar->animating = 0;
	if (desk_only && !calendar->lit_changed) {
		struct kl_rect desk_part;

		/* Drawn and shown within the desk calendar's area alone (ws210-p014: the whole window was shown for each of its frames). */
		cal_view_draw_desk(&calendar->view, &calendar->style, now_us);
		drawn = kl_clock_us();
		desk_part = calendar->view.desk_area;
		if (calendar->scale != KL_SCALE_BASE)
			cal_part_pixels(calendar, &calendar->view.desk_area, 1U, &desk_part);
		status = kl_window_present_part(calendar->window, calendar->pixels, (size_t)calendar->width, &desk_part);
		if (status == EAGAIN)
			calendar->resized = 1;
		calendar->present_busy = (status == EBUSY);
		if (calendar->present_busy)
			calendar->dirty = 1;
		ended = kl_clock_us();
		pn_drawn(&calendar->view.panes, started, ended, 0);
		cal_slow_frame(calendar, started, drawn, &calendar->view.desk_area, 1U, "desk");
		return;
	}

	/*
	 * Only another widget lit: the frame is drawn within the parts the
	 * widgets tell alone, the rest keeping its pixels.  While the desk
	 * calendar's page turns, its area is one more part; while a guide
	 * drag holds a pane gap, partial drawing stays enabled even if an
	 * animation is running.
	 */
	partial = 0;
	if (!calendar->dirty &&
	    !calendar->moving &&
	    calendar->lit_changed) {
		if (!animating_before)
			partial = 1;
		if (desk_only)
			partial = 1;
		if (calendar->view.panes.dragging && calendar->view.panes.drag_guide)
			partial = 1;
	}
	if (partial && desk_only)
		kl_ui_damage(calendar->ui, &calendar->view.desk_area);
	part_count = 0;
	if (partial) {
		need = kl_ui_take_frame(calendar->ui, parts, KL_FRAME_PARTS_MAX, &part_count);
		if (need == KL_FRAME_NONE) {
			calendar->lit_changed = 0;
			return;
		}
		if (need == KL_FRAME_WHOLE)
			part_count = 0;
	}
	calendar->lit_changed = 0;

	/* Why the frame is drawn, for the log of a slow one: in parts, or the whole window for its first reason. */
	why = "parts";
	if (part_count == 0U) {
		why = calendar->why;
		if (why == NULL) {
			/* No input asked for it: something moving, the view's motion, or a lit widget without a part. */
			if (calendar->moving)
				why = "moving";
			else if (animating_before)
				why = "animating";
			else
				why = "lit";
		}
	}
	calendar->why = NULL;

	/* The view, all of it. */
	calendar->dirty = 0;
	if (part_count == 0U) {
		kl_ui_begin(calendar->ui, now_us);
		cal_view_draw(&calendar->view, calendar->ui, &calendar->style, (int)calendar->logical_width, (int)calendar->logical_height, now_us);
		calendar->moving = kl_ui_end(calendar->ui, now_us);
	}

	/* Or within each part in turn, the rest keeping the last frame's pixels. */
	for (index = 0; index < part_count; index++) {
		kl_canvas_clip_push(&calendar->canvas, &parts[index]);
		kl_ui_begin(calendar->ui, now_us);
		cal_view_draw(&calendar->view, calendar->ui, &calendar->style, (int)calendar->logical_width, (int)calendar->logical_height, now_us);
		calendar->moving = kl_ui_end(calendar->ui, now_us);
		kl_canvas_clip_pop(&calendar->canvas);
	}

	/*
	 * A click that chose another day: what it changed of what was drawn
	 * before it (the old day's cell, the card of the day chosen) drawn
	 * again now within those parts, which a frame of parts shows too
	 * (ws210-p014).
	 */
	redraw_count = calendar->view.redraw_count;
	memcpy(redraw, calendar->view.redraw, redraw_count * sizeof(redraw[0]));
	calendar->view.redraw_count = 0;
	for (index = 0; index < (unsigned)redraw_count; index++) {
		kl_canvas_clip_push(&calendar->canvas, &redraw[index]);
		kl_ui_begin(calendar->ui, now_us);
		cal_view_draw(&calendar->view, calendar->ui, &calendar->style, (int)calendar->logical_width, (int)calendar->logical_height, now_us);
		calendar->moving = kl_ui_end(calendar->ui, now_us);
		kl_canvas_clip_pop(&calendar->canvas);
		if (part_count != 0U)
			part_count = cal_add_part(parts, part_count, &redraw[index]);
	}

	/* A click that changed something else of what was drawn before it: the whole view again, in the next frame. */
	if (calendar->view.again) {
		calendar->view.again = 0;
		cal_dirty(calendar, "again");
	}

	/*
	 * The text input is asked for while a field has the keyboard, and told
	 * where its caret is, so that an input method's candidates and the
	 * on-screen keyboard stay out of its way; the widgets' Cut, Copy and
	 * Paste use the window's clipboard (ws190-p002: the bar of the fingers'
	 * selection too).
	 */
	kl_ui_window_text(calendar->ui, calendar->window);

	/* The glass's panels for the frame; a compositor without glass leaves the window opaque from the next one. */
	if (calendar->view.glass) {
		count = cal_view_panels(&calendar->view, (int)calendar->logical_width, (int)calendar->logical_height, panels, CAL_PANELS_MAX);
		for (index = 0U; index < (unsigned)count; index++) {
			panels[index].x = cal_pixel(panels[index].x, calendar->scale);
			panels[index].y = cal_pixel(panels[index].y, calendar->scale);
			panels[index].width = cal_pixel(panels[index].width, calendar->scale);
			panels[index].height = cal_pixel(panels[index].height, calendar->scale);
			panels[index].radius = (float)cal_pixel((int)(panels[index].radius + 0.5f), calendar->scale);
		}
		error = kl_window_set_glass(calendar->window, panels, count);
		if (error != 0) {
			cal_log("GLASS failed error=%d", error);
			calendar->view.glass = 0;
			calendar->style.glass = 0;
			cal_dirty(calendar, "glass");
		}
	}

	/* The frame shown, by its parts alone when it was drawn so (BUG-221). */
	drawn = kl_clock_us();
	if (part_count != 0U && calendar->scale != KL_SCALE_BASE) {
		struct kl_rect pixel_parts[KL_FRAME_PARTS_MAX];

		cal_part_pixels(calendar, parts, part_count, pixel_parts);
		status = kl_window_present_parts(calendar->window, calendar->pixels, (size_t)calendar->width, pixel_parts, part_count);
	} else {
		status = kl_window_present_parts(calendar->window, calendar->pixels, (size_t)calendar->width, parts, part_count);
	}
	if (status == EAGAIN)
		calendar->resized = 1;
	calendar->present_busy = (status == EBUSY);
	if (calendar->present_busy)
		calendar->dirty = 1;
	ended = kl_clock_us();
	whole = 0;
	if (part_count == 0U && !desk_only)
		whole = 1;
	pn_drawn(&calendar->view.panes, started, ended, whole);
	if (redraw_count != 0U && part_count != 0U)
		why = "day";
	cal_slow_frame(calendar, started, drawn, parts, part_count, why);

	/* The frame of a click that chose another day, logged with its times however long it took (the Pi 4's measure of ws210-p014). */
	if (redraw_count != 0U)
		cal_log("DAY-FRAME draw=%lu present=%lu parts=%u", (unsigned long)((drawn - started) / 1000U), (unsigned long)((kl_clock_us() - drawn) / 1000U), part_count);

	/* The keys no widget took, and the input that met no widget. */
	for (;;) {
		taken = kl_ui_take(calendar->ui, &event);
		if (!taken)
			break;

		/* A long press opens the menu of the calendar's row under it. */
		if (event.kind == KL_EVENT_LONG_PRESS) {
			cal_view_context(&calendar->view, event.x, event.y);
			cal_dirty(calendar, "long_press");
			continue;
		}

		/* A key goes to a focused pane gap first, else to the view. */
		if (event.kind == KL_EVENT_KEY) {
			pane_flags = pn_key(&calendar->view.panes, calendar->ui, &event, now_us);
			cal_pane_redraw(calendar, pane_flags);
			if ((pane_flags & PN_TOOK) != 0U)
				continue;
			cal_view_key(&calendar->view, event.code, event.modifiers, now_us);
			cal_dirty(calendar, "key");
		}
	}
}

/*
 * Logs a frame that took long (a diagnostic of the Pi 4, ws210-p014): its
 * drawing's and its showing's times, the presenter's parts of them, the
 * parts it drew (none: the whole window) with their area in pixels, and why
 * it was drawn (parts, the desk calendar, a day chosen, or the first reason
 * for the whole window: input, button, key, again, moving, animating...).
 */
static void
cal_slow_frame(
	const struct cal_window *calendar,
	uint64_t started,
	uint64_t drawn,
	const struct kl_rect *parts,
	unsigned count,
	const char *why)
{
	struct kl_present_times times;
	unsigned long area;
	uint64_t shown;
	unsigned index;

	/* A frame that did not take long. */
	shown = kl_clock_us();
	if (shown - started <= (uint64_t)CAL_SLOW_FRAME_MS * 1000U)
		return;

	/* The pixels drawn: the parts', or the whole window's. */
	area = (unsigned long)calendar->width * calendar->height;
	if (count != 0U)
		area = 0UL;
	for (index = 0; index < count; index++)
		area += (unsigned long)parts[index].width * (unsigned long)parts[index].height;

	/* One line. */
	kl_window_present_times(calendar->window, &times);
	cal_log("SLOW-FRAME draw=%lu present=%lu copy=%u acquire=%u queue=%u wait=%u parts=%u area=%lu why=%s", (unsigned long)((drawn - started) / 1000U), (unsigned long)((shown - drawn) / 1000U), times.copy_ms, times.acquire_ms, times.present_ms, times.wait_ms, count, area, why);
}

/*
 * Reports how long the loop may wait for input (ms): no time while a frame
 * is due, a frame's time while something moves, until the compositor took
 * the last frame (ws210-p014 F2.6: its answer wakes the wait), until the
 * view's notice goes, or a second.
 */
static int
cal_wait(
	const struct cal_window *calendar,
	uint64_t now_us)
{
	int animating;
	int pace;
	int pane_wait;
	int view;
	int wait;

	/* A frame wanted: whether it may be drawn now, or how long the compositor's answer is waited for at most (-1: until it comes). */
	animating = cal_view_animating(&calendar->view);
	pace = -1;
	if (calendar->dirty ||
	    calendar->lit_changed ||
	    calendar->moving ||
	    animating)
		pace = kl_window_frame_wait(calendar->window, now_us);

	/* A frame due now. */
	if (pace == 0 && !calendar->present_busy && (calendar->dirty || calendar->lit_changed))
		return 0;

	/* Something moving, or a frame the compositor could not take yet (it waits for a buffer it gives back, which arrives as an event). */
	if (pace == 0 && (calendar->moving || calendar->present_busy))
		return CAL_MOVING_MS;

	/* The view's own time (its motion's next frame only when a frame may be drawn, the notice's end), or a second. */
	wait = CAL_IDLE_MS;
	view = -1;
	if (pace == 0 || !animating)
		view = cal_view_wait(&calendar->view, now_us);
	if (view >= 0 && view < wait)
		wait = view;

	/* A finger's long press due. */
	if (calendar->press_due != 0U) {
		view = 0;
		if (calendar->press_due > now_us)
			view = (int)((calendar->press_due - now_us) / 1000U) + 1;
		if (view < wait)
			wait = view;
	}

	/* Pending pane timers (delayed keyboard save or reset redraw). */
	pane_wait = pn_wait(&calendar->view.panes, now_us);
	if (pane_wait >= 0 && pane_wait < wait)
		wait = pane_wait;

	/* The compositor's answer, waited for at most so long. */
	if (pace > 0 && pace < wait)
		wait = pace;

	/* The time to wait. */
	return wait;
}

/*
 * Reports whether a date written in a text has its day before its month, as
 * the user's locale of time writes dates (else by the locale's language).
 */
static int
cal_day_first(
	void)
{
	static const char *const names[] = { "LC_ALL", "LC_TIME", "LANG" };
	const char *format;
	const char *locale;
	const char *value;
	const char *set;
	size_t i;

	/* The locale of the time alone. */
	format = NULL;
	set = setlocale(LC_TIME, "");
	if (set != NULL)
		format = nl_langinfo(D_FMT);

	/* The locale's name, from the first variable that has one. */
	locale = NULL;
	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		value = getenv(names[i]);
		if (value != NULL && value[0] != '\0') {
			locale = value;
			break;
		}
	}

	/* Succeeded: the order. */
	return cal_text_day_first(format, locale);
}

/*
 * Answers a drag over the window: a drag of text alone is taken where the
 * view takes it, any other is refused.
 */
static void
cal_drop_over(
	struct cal_window *calendar,
	const struct kl_window_event *event)
{
	unsigned state;
	int taken;

	/* Only a text's drag is followed; one with file names or a picture is not a text to add. */
	state = 0U;
	if (event->code == KL_DROP_TEXT)
		state = cal_view_text_over(&calendar->view, cal_units(calendar->scale, event->x), cal_units(calendar->scale, event->y));

	/* The answer the compositor shows on the drag. */
	taken = 0;
	if ((state & CAL_TEXT_TAKEN) != 0U)
		taken = 1;
	if (taken) {
		kl_window_answer_drop(calendar->window, KL_DND_COPY, KL_DND_COPY);
	} else {
		kl_window_answer_drop(calendar->window, 0U, 0U);
		cal_view_text_leave(&calendar->view);
	}

	/* A new answer is told; a changed mark is drawn. */
	if (taken != calendar->drop_taken)
		cal_log("DND over taken=%d", taken);
	calendar->drop_taken = taken;
	if ((state & CAL_TEXT_REDRAW) != 0U)
		cal_dirty(calendar, "drop");
}

/* The drag left the window. */
static void
cal_drop_leave(
	struct cal_window *calendar)
{
	/* Its mark and words go. */
	cal_view_text_leave(&calendar->view);
	calendar->drop_taken = -1;
	cal_dirty(calendar, "drop");
}

/*
 * Takes a drop: a text where the drag was taken makes an event; the drop is
 * finished once, as a copy when the text was taken and given up when not.
 */
static void
cal_drop(
	struct cal_window *calendar)
{
	struct cal_date today;
	char *text;
	size_t length;
	unsigned type;
	unsigned action;
	int answered;
	int taken;
	int error;

	/* A drop where the drag was refused. */
	answered = calendar->drop_taken;
	calendar->drop_taken = -1;
	if (answered != 1) {
		cal_view_text_leave(&calendar->view);
		kl_window_finish_drop(calendar->window, 0U);
		cal_dirty(calendar, "drop");
		return;
	}

	/* The text, read; today taken again, as the program may have run over midnight. */
	text = NULL;
	length = 0U;
	type = 0U;
	action = 0U;
	error = kl_window_receive_drop(calendar->window, &text, &length, &type);
	if (error == 0 && type == KL_DROP_TEXT) {
		cal_today(&today);
		taken = cal_view_text_drop(&calendar->view, text, length, &today, calendar->day_first, kl_clock_us());
		if (taken)
			action = KL_DND_COPY;
	} else {
		cal_log("DND drop refused errno=%d type=%u", error, type);
		cal_view_text_failed(&calendar->view, kl_clock_us());
	}

	/* Finished, once on every path. */
	kl_window_finish_drop(calendar->window, action);
	free(text);
	cal_dirty(calendar, "drop");
}

/*
 * Finds today in the system's local time.
 */
static void
cal_today(
	struct cal_date *today)
{
	struct tm local;
	time_t now;

	/* The time now, in the local time zone. */
	now = time(NULL);
	memset(&local, 0, sizeof(local));
	(void)localtime_r(&now, &local);

	/* Its day. */
	today->year = local.tm_year + 1900;
	today->month = local.tm_mon + 1;
	today->day = local.tm_mday;
}

/*
 * Shows the menu's checks of the view in the middle and of Reduce Motion as
 * the view has them.
 */
static void
cal_states(
	struct cal_window *calendar)
{
	unsigned state;
	int mode;

	/* The view shown, one of the three. */
	for (mode = CAL_MODE_MONTH; mode <= CAL_MODE_DAY; mode++) {
		state = 0;
		if (mode == calendar->view.mode)
			state = KL_ACTION_CHECKED;
		(void)kl_window_set_action_state(calendar->window, CAL_ACTION_MONTH + (unsigned)mode, state);
	}

	/* Checked while the motion is reduced. */
	state = 0;
	if (calendar->view.reduce_motion)
		state = KL_ACTION_CHECKED;
	(void)kl_window_set_action_state(calendar->window, CAL_ACTION_MOTION, state);
}

/* Gives the window its menu in the desktop's language. */
static void
cal_menu_set(
	struct cal_window *calendar)
{
	struct kl_menu_entry entries[sizeof(cal_menu) / sizeof(cal_menu[0])];

	memcpy(entries, cal_menu, sizeof(entries));
	cal_menu_words(calendar, entries, sizeof(entries) / sizeof(entries[0]));
	(void)kl_window_set_menu(calendar->window, entries, sizeof(entries) / sizeof(entries[0]));
	calendar->menu_mode = calendar->view.mode;
}

/* Gives the rows of a menu their words for the view shown, in the desktop's language. */
static void
cal_menu_words(
	const struct cal_window *calendar,
	struct kl_menu_entry *entries,
	size_t count)
{
	size_t index;

	for (index = 0; index < count; index++) {
		if (entries[index].action == CAL_ACTION_PREVIOUS)
			entries[index].label = cal_step_labels[calendar->view.mode][0];
		else if (entries[index].action == CAL_ACTION_NEXT)
			entries[index].label = cal_step_labels[calendar->view.mode][1];

		/* A separator has no words. */
		if (entries[index].label[0] != '\0')
			entries[index].label = kl_tr(entries[index].label);
	}
}

/* Opens the menu of the three dots under them. */
static void
cal_more_open(
	struct cal_window *calendar)
{
	struct kl_menu_entry entries[sizeof(cal_more) / sizeof(cal_more[0])];
	const struct kl_rect *dots;
	int error;

	memcpy(entries, cal_more, sizeof(entries));
	cal_menu_words(calendar, entries, sizeof(entries) / sizeof(entries[0]));
	dots = &calendar->view.more;
	error = kl_window_popup_menu(calendar->window, entries, sizeof(entries) / sizeof(entries[0]), cal_pixel(dots->x, calendar->scale), cal_pixel(dots->y + dots->height + 4, calendar->scale));
	cal_log("MORE error=%d", error);
}

/* Draws everything again in a new language. */
static void
cal_language(
	struct cal_window *calendar,
	const char *language)
{
	int error;

	error = kl_tr_open("calendar", language);
	if (error != 0)
		cal_log("LANGUAGE error=%d", error);
	kl_window_set_title(calendar->window, kl_tr("Calendar"));
	cal_menu_set(calendar);
	cal_states(calendar);
	cal_view_language(&calendar->view);
	cal_troubles(calendar);
	cal_dirty(calendar, "language");
}

/* Opens the store under the home's Documents, reading nothing yet. */
static void
cal_store_start(
	struct cal_window *calendar)
{
	const char *home;
	int error;

	/* The home's Documents and Calendar in it. */
	home = getenv("HOME");
	if (home == NULL || home[0] == '\0')
		home = "/tmp";
	(void)snprintf(calendar->root, sizeof(calendar->root), "%s/Documents", home);
	(void)mkdir(calendar->root, 0700);
	(void)snprintf(calendar->root, sizeof(calendar->root), "%s/%s", home, CAL_STORE_FOLDER);

	/* Its folders and the application's memo. */
	error = cal_store_begin(calendar->root);
	cal_log("STORE error=%d", error);
}

/* Starts the model's thread; without it everything is read now. */
static void
cal_model_start(
	struct cal_window *calendar)
{
	struct cal_data *data;
	int error;

	calendar->scanned_us = kl_clock_us();
	error = cal_model_open(calendar->root, cal_model_notify, calendar->app);
	if (error == 0)
		return;
	cal_log("MODEL thread=refused errno=%d", error);
	data = cal_store_read(calendar->root);
	if (data != NULL)
		(void)cal_store_adopt(data);
	calendar->loaded = 1;
}

/* Tells the window's thread that the model read something (on the model's thread). */
static void
cal_model_notify(
	void *context)
{
	(void)kl_app_post(context, CAL_POST_MODEL, NULL);
}

/* Starts the reading of the online accounts; without it Calendar shows the local events alone. */
static void
cal_feed_start(
	struct cal_window *calendar)
{
	char directory[1024];
	int error;

	/* The directory of the accounts of the kind calendar. */
	error = ol_kind_directory("calendar", directory, sizeof(directory));
	if (error != 0) {
		cal_log("FEED directory errno=%d", error);
		return;
	}
	error = cf_open(directory, cal_feed_ready, calendar->app, &calendar->feed);
	if (error != 0) {
		cal_log("FEED thread=refused errno=%d", error);
		return;
	}
	calendar->view.copying.offered = 1;
	cal_feed_days(calendar);
}

/* Tells the window's thread that the accounts changed (on the feed's thread). */
static void
cal_feed_ready(
	void *context)
{
	(void)kl_app_post(context, CAL_POST_FEED, NULL);
}

/* Shows the newest snapshot of the accounts, and what their daemon says now. */
static void
cal_feed_take(
	struct cal_window *calendar)
{
	struct cf_snapshot *snapshot;
	struct cal_date span[2];
	unsigned lacks;
	int changed;
	int taken;
	int done;
	int error;
	int half;

	changed = cf_status(calendar->feed, &calendar->status);
	taken = cf_take(calendar->feed, &snapshot);

	/* The model shows the new part, as the user chose it, before the old snapshot goes. */
	if (taken) {
		cal_model_join(snapshot->part);
		snapshot->part = NULL;
		cf_snapshot_free(calendar->feed_shown);
		calendar->feed_shown = snapshot;
		calendar->ring_at = 0;
		calendar->held_marked = 0;
		calendar->held_seen = calendar->view.held_revision - 1U;
		cal_held_follow(calendar);
		cal_choices_accounts(calendar);
		cal_troubles(calendar);
	}

	/* The answer to what the user chose for a change that could not be made. */
	done = cf_settle_done(calendar->feed, &error, &half);
	if (done) {
		cal_view_settled(&calendar->view, error, kl_clock_us());
		cal_dirty(calendar, "settle");
		cal_log("SETTLE answered error=%d half=%d", error, half);
	}

	/* The answer to what the editor did, once what it shows is joined. */
	done = cf_put_done(calendar->feed, &error, &half, &lacks, span);
	if (done) {
		cal_put_answered(calendar, error, half, lacks, span);
		cal_held_follow(calendar);
		cal_dirty(calendar, "wish");
		cal_log("EVENT answered error=%d half=%d", error, half);
	}

	/* The sidebar's accounts follow either. */
	if (!taken && !changed)
		return;
	cal_accounts_show(calendar);
	cal_dirty(calendar, "accounts");
}

/* Hands the view the feed's answer to the wish it has. */
static void
cal_put_answered(
	struct cal_window *calendar,
	int error,
	int half,
	unsigned lacks,
	const struct cal_date *span)
{
	calendar->put_out = 0;
	if (calendar->put_held) {
		calendar->put_held = 0;
		cal_view_held_done(&calendar->view, error, kl_clock_us());
		return;
	}
	if (calendar->put_kind == CAL_WISH_COPY) {
		cal_view_copied(&calendar->view, error, lacks, span, kl_clock_us());
		return;
	}
	cal_view_wish_done(&calendar->view, error, half, kl_clock_us());
}

/*
 * Hides in the model the accounts' events the view says are deleted on the
 * screen, when what it says changed or the model has a new part.
 */
static void
cal_held_follow(
	struct cal_window *calendar)
{
	const struct cf_snapshot *snapshot;
	const struct ca_calendar *source;
	const struct ca_event *event;
	size_t item;
	size_t at;
	int concealed;
	int marked;
	int waiting;
	int any;

	if (calendar->held_seen == calendar->view.held_revision)
		return;
	calendar->held_seen = calendar->view.held_revision;
	snapshot = calendar->feed_shown;
	waiting = cal_view_held_waiting(&calendar->view);
	any = calendar->view.undo.kind == CAL_UNDO_ACCOUNT || calendar->view.held_out || waiting;
	if (snapshot == NULL || (!any && !calendar->held_marked))
		return;

	/* Each given event, by the calendar that holds it. */
	marked = 0;
	for (item = 0; item < snapshot->event_count; item++) {
		event = snapshot->events[item];
		concealed = 0;
		for (at = 0; at < snapshot->calendar_count; at++) {
			source = snapshot->sources[at];
			if (event < source->events || event >= source->events + source->count)
				continue;
			concealed = cal_view_conceals(&calendar->view, snapshot->calendars[at].key, event->key);
			break;
		}
		cal_model_conceal(item, concealed);
		if (concealed)
			marked = 1;
	}
	calendar->held_marked = marked;
	cal_dirty(calendar, "held");
}

/*
 * At the close, lets the deletion held go and hands every one to the feed,
 * which carries out the last as it closes.  It waits for the answers of the
 * ones before, but not for ever; what is left is not sent, and the events
 * stay.
 */
static void
cal_held_flush(
	struct cal_window *calendar)
{
	struct cf_snapshot *snapshot;
	struct cal_wish *wish;
	struct cal_date span[2];
	struct timespec step;
	unsigned lacks;
	int waiting;
	int round;
	int taken;
	int done;
	int error;
	int half;

	cal_view_undo_commit(&calendar->view);
	step.tv_sec = 0;
	step.tv_nsec = CAL_FLUSH_NS;
	for (round = 0; round < CAL_FLUSH_ROUNDS; round++) {
		waiting = cal_view_held_waiting(&calendar->view);
		if (!waiting)
			return;
		taken = 0;
		if (!calendar->put_out)
			taken = cal_view_take_held(&calendar->view, &wish);
		if (taken) {
			error = cf_put(calendar->feed, wish);
			cal_log("EVENT held sent errno=%d", error);
			if (error != 0) {
				cal_view_held_done(&calendar->view, error, kl_clock_us());
				continue;
			}
			calendar->put_out = 1;
			calendar->put_held = 1;
			continue;
		}

		/* Another wish is at the feed: its answer comes once its snapshot was taken. */
		taken = cf_take(calendar->feed, &snapshot);
		if (taken)
			cf_snapshot_free(snapshot);
		done = cf_put_done(calendar->feed, &error, &half, &lacks, span);
		if (done) {
			cal_put_answered(calendar, error, half, lacks, span);
			continue;
		}
		(void)nanosleep(&step, NULL);
	}
	cal_log("EVENT held unsent");
}

/* Makes the view's items of the changes the snapshot says could not be made. */
static void
cal_troubles(
	struct cal_window *calendar)
{
	const struct cf_snapshot *snapshot;
	const struct cf_account *account;
	const struct ca_refused *refused;
	struct cal_trouble *troubles;
	const char *name;
	size_t count;
	size_t at;
	int error;

	snapshot = calendar->feed_shown;
	if (snapshot == NULL)
		return;

	/* One for each; a list that cannot be made leaves the view's as it was. */
	troubles = NULL;
	if (snapshot->refused_count != 0U) {
		troubles = calloc(snapshot->refused_count, sizeof(troubles[0]));
		if (troubles == NULL) {
			cal_log("TROUBLE errno=%d", ENOMEM);
			return;
		}
	}
	count = 0U;
	for (at = 0U; at < snapshot->refused_count; at++) {
		refused = snapshot->refused[at];
		account = &snapshot->accounts[snapshot->refused_accounts[at]];
		name = "";
		if (refused->calendar < account->count)
			name = snapshot->sources[account->first + refused->calendar]->info.name;
		if (name == NULL)
			name = "";
		error = cal_trouble_make(refused, account->id, name, &troubles[count]);
		if (error != 0) {
			cal_log("TROUBLE errno=%d", error);
			continue;
		}
		count++;
	}

	/* The view takes the list. */
	(void)cal_view_troubles(&calendar->view, troubles, count);
}

/* Gives the view the accounts of the snapshot, with their marks. */
static void
cal_accounts_show(
	struct cal_window *calendar)
{
	const struct cf_snapshot *snapshot;
	const struct cf_account *from;
	struct cal_account *accounts;
	size_t at;
	int error;

	snapshot = calendar->feed_shown;
	if (snapshot == NULL)
		return;

	/* One of the view's for each. */
	accounts = NULL;
	if (snapshot->account_count != 0U) {
		accounts = calloc(snapshot->account_count, sizeof(accounts[0]));
		if (accounts == NULL) {
			cal_log("ACCOUNTS errno=%d", ENOMEM);
			return;
		}
	}
	for (at = 0; at < snapshot->account_count; at++) {
		from = &snapshot->accounts[at];
		(void)snprintf(accounts[at].id, sizeof(accounts[at].id), "%s", from->id);
		(void)snprintf(accounts[at].address, sizeof(accounts[at].address), "%s", from->address);
		accounts[at].mark = cal_account_mark(calendar, from);
		accounts[at].refused = from->refused;
		accounts[at].first = CAL_LOCAL_MAX + from->first;
		accounts[at].count = from->count;
	}

	/* The view keeps a copy. */
	error = cal_view_accounts(&calendar->view, accounts, snapshot->account_count);
	if (error != 0)
		cal_log("ACCOUNTS errno=%d", error);
	free(accounts);
}

/*
 * Chooses the mark beside an account's heading: something for the user to do
 * first, then changes not made, then what the daemon is doing with it (none
 * without a daemon).
 */
static unsigned
cal_account_mark(
	const struct cal_window *calendar,
	const struct cf_account *account)
{
	const char *phase;
	size_t at;
	int order;

	/* The daemon's phase of this account, "" without one. */
	phase = "";
	if (calendar->status.running) {
		for (at = 0; at < calendar->status.count; at++) {
			order = strcmp(calendar->status.accounts[at].id, account->id);
			if (order != 0)
				continue;
			phase = calendar->status.accounts[at].phase;
			break;
		}
	}

	/* The phases the user has to act on. */
	order = strcmp(phase, "sign_in");
	if (order != 0)
		order = strcmp(phase, "denied");
	if (order != 0)
		order = strcmp(phase, "broken");
	if (order == 0)
		return CAL_ACCOUNT_TROUBLE;

	/* Changes that could not be made. */
	if (account->refused != 0U)
		return CAL_ACCOUNT_REFUSED;

	/* The rest of the phases. */
	order = strcmp(phase, "missing");
	if (order == 0)
		return CAL_ACCOUNT_MISSING;
	order = strcmp(phase, "offline");
	if (order == 0)
		return CAL_ACCOUNT_OFFLINE;
	order = strcmp(phase, "syncing");
	if (order == 0)
		return CAL_ACCOUNT_SYNCING;

	/* Succeeded: nothing to say. */
	return CAL_ACCOUNT_CALM;
}

/* Reads the user's choices and hides this computer's calendars they hide; without them every calendar is as the service or Calendar has it. */
static void
cal_choices_start(
	struct cal_window *calendar)
{
	int error;

	error = cal_choices_open(NULL, &calendar->choices);
	if (error != 0) {
		calendar->choices = NULL;
		cal_log("CHOICES errno=%d", error);
		return;
	}
	cal_choices_local(calendar);
}

/* Hides this computer's calendars the user's choices hide and shows the others, each in the color chosen and quiet as chosen. */
static void
cal_choices_local(
	struct cal_window *calendar)
{
	unsigned lists[CAL_LOCAL_MAX];
	char key[CAL_KEY_ROOM];
	uint32_t rgb;
	kl_color color;
	size_t count;
	size_t at;
	int chosen;
	int quiet;
	int shown;

	calendar->note_again = 1;
	if (calendar->choices == NULL)
		return;

	/* Each there, shown unless hidden. */
	count = cal_lists_sorted(lists);
	for (at = 0; at < count; at++) {
		(void)snprintf(key, sizeof(key), "local/%s", cal_list_name(lists[at]));
		shown = cal_choices_shown(calendar->choices, key, 1);
		cal_view_hide(&calendar->view, lists[at], !shown);
		quiet = cal_choices_quiet(calendar->choices, key);
		cal_view_quiet(&calendar->view, key, quiet);
		color = cal_list_color(lists[at]);
		chosen = cal_choices_color(calendar->choices, key, &rgb);
		if (chosen == 1)
			color = KL_RGB(rgb);
		cal_model_color(key, color);
	}
}

/*
 * Applies the choices to the folders read.  The first time the program sees
 * a user's folders of their own, they are hidden, so that a copy kept there
 * does not suddenly show and remind; later ones are shown.
 */
static void
cal_lists_follow(
	struct cal_window *calendar)
{
	unsigned lists[CAL_LOCAL_MAX];
	char key[CAL_KEY_ROOM];
	size_t count;
	size_t at;
	int looked;
	int loaded;
	int error;

	loaded = cal_model_loaded();
	if (!loaded)
		return;

	/* Seen once: kept first, so that a file that cannot be written hides nothing. */
	looked = 1;
	if (calendar->choices != NULL)
		looked = cal_choices_looked(calendar->choices);
	if (!looked) {
		error = cal_choices_set_looked(calendar->choices);
		if (error != 0) {
			cal_log("CHOICES write errno=%d", error);
		} else {
			count = cal_lists_sorted(lists);
			for (at = CAL_LISTS; at < count; at++) {
				(void)snprintf(key, sizeof(key), "local/%s", cal_list_name(lists[at]));
				error = cal_choices_show(calendar->choices, key, 0);
				if (error != 0)
					cal_log("CHOICES write errno=%d", error);
			}
		}
	}
	cal_choices_local(calendar);
}

/* Shows and colors the calendars of the accounts' snapshot shown, as the service selects them unless the user chose. */
static void
cal_choices_accounts(
	struct cal_window *calendar)
{
	const struct cal_calendar *source;
	uint32_t rgb;
	kl_color color;
	size_t at;
	int chosen;
	int quiet;
	int shown;

	calendar->note_again = 1;
	if (calendar->choices == NULL || calendar->feed_shown == NULL)
		return;
	for (at = 0; at < calendar->feed_shown->calendar_count; at++) {
		source = &calendar->feed_shown->calendars[at];
		shown = cal_choices_shown(calendar->choices, source->key, source->shown);
		cal_model_show(source->key, shown);
		quiet = cal_choices_quiet(calendar->choices, source->key);
		cal_model_quiet(source->key, quiet);
		color = source->color;
		chosen = cal_choices_color(calendar->choices, source->key, &rgb);
		if (chosen == 1)
			color = KL_RGB(rgb);
		cal_model_color(source->key, color);
	}
}

/* Keeps one choice of the view in the choices' file, and applies a new name's choices. */
static int
cal_choices_one(
	struct cal_window *calendar,
	const struct cal_choice *choice)
{
	const uint32_t *color;
	uint32_t rgb;
	int error;

	switch (choice->kind) {
	case CAL_CHOICE_COLOR:
		/* A chosen color, or the calendar's own again. */
		rgb = (uint32_t)choice->value;
		color = &rgb;
		if (choice->value < 0)
			color = NULL;
		error = cal_choices_set_color(calendar->choices, choice->key, color);
		break;
	case CAL_CHOICE_QUIET:
		error = cal_choices_set_quiet(calendar->choices, choice->key, choice->shown);
		break;
	case CAL_CHOICE_GONE:
		/* A folder of its name later starts anew. */
		error = cal_choices_forget(calendar->choices, choice->key);
		break;
	case CAL_CHOICE_NAME:
		/* The choices follow the new name. */
		error = cal_choices_rename(calendar->choices, choice->was, choice->key);
		cal_choices_local(calendar);
		break;
	default:
		error = cal_choices_show(calendar->choices, choice->key, choice->shown);
		break;
	}

	/* 0, or why it could not be kept. */
	return error;
}

/* Keeps the choices made in the view; an account's calendar turned on is asked of the service, for what it has not kept while hidden. */
static void
cal_choices_keep(
	struct cal_window *calendar)
{
	struct cal_choice choice;
	int taken;
	int local;
	int error;

	/* Each choice the view took since the last time. */
	for (;;) {
		taken = cal_view_take_choice(&calendar->view, &choice);
		if (!taken)
			return;
		calendar->note_again = 1;

		/* A calendar hidden or kept quiet changes what is to ring: looked at again. */
		calendar->ring_at = 0;
		local = strncmp(choice.key, "local/", 6U);
		if (local != 0 && choice.kind == CAL_CHOICE_SHOWN && choice.shown)
			cf_sync(calendar->feed);
		if (calendar->choices == NULL)
			continue;

		/* Kept in the file; a failure is told once. */
		error = cal_choices_one(calendar, &choice);
		if (error == 0)
			continue;
		cal_log("CHOICES write errno=%d", error);
		if (calendar->choices_failed)
			continue;
		calendar->choices_failed = 1;
		cal_view_notice(&calendar->view, kl_tr("The choice could not be saved."), kl_clock_us());
		cal_dirty(calendar, "choices");
	}
}

/* Does what the view asked of the window in its frame. */
static void
cal_view_asked(
	struct cal_window *calendar)
{
	unsigned action;

	action = calendar->view.ask;
	if (action == 0U)
		return;
	calendar->view.ask = 0U;
	if (action == CAL_ACTION_MORE) {
		cal_more_open(calendar);
		return;
	}

	/* An action, as from the menu. */
	cal_action(calendar, action);
	cal_dirty(calendar, "action");
}

/* Opens an account's event pressed in the frame or its web page, and hands the editor's wish to the feed. */
static void
cal_editor_asked(
	struct cal_window *calendar)
{
	struct cal_wish *wish;
	char link[CAL_LINK_ROOM];
	char account[33];
	char *text;
	uint64_t seq;
	unsigned how;
	unsigned kind;
	size_t item;
	int tell;
	int asked;
	int held;
	int error;

	/* What the page of changes asks: a choice for the feed, or a text for the clipboard. */
	asked = cal_view_take_settle(&calendar->view, account, &seq, &how, &tell);
	if (asked) {
		cal_view_undo_commit(&calendar->view);
		error = cf_settle(calendar->feed, account, seq, how, tell);
		if (error != 0) {
			cal_view_settled(&calendar->view, error, kl_clock_us());
			cal_dirty(calendar, "settle");
			cal_log("SETTLE refused errno=%d", error);
		}
	}
	asked = cal_view_take_copy(&calendar->view, &text);
	if (asked) {
		kl_window_copy(calendar->window, text, strlen(text));
		free(text);
	}

	asked = cal_view_take_open(&calendar->view, &item);
	if (asked)
		cal_event_open(calendar, item);
	asked = cal_view_take_link(&calendar->view, link, sizeof(link));
	if (asked)
		cal_web_open(calendar, link);

	/* One at a time: the next is taken once the feed answered the one before. */
	if (calendar->put_out)
		return;
	asked = cal_view_take_wish(&calendar->view, &wish);
	if (!asked)
		return;
	kind = wish->kind;
	held = wish->held;
	error = cf_put(calendar->feed, wish);
	if (error == 0) {
		calendar->put_out = 1;
		calendar->put_kind = kind;
		calendar->put_held = held;
		return;
	}

	/* The feed did not take it: the editor, the copy or the deletion held hears so at once. */
	if (held) {
		cal_view_held_done(&calendar->view, error, kl_clock_us());
	} else if (kind == CAL_WISH_COPY) {
		cal_view_copied(&calendar->view, error, 0U, NULL, kl_clock_us());
	} else {
		cal_view_wish_done(&calendar->view, error, 0, kl_clock_us());
	}
	cal_dirty(calendar, "wish");
	cal_log("EVENT wish errno=%d", error);
}

/* Starts the copy of a whole calendar the view asked for, or asks it to stop. */
static void
cal_all_asked(
	struct cal_window *calendar)
{
	const struct cf_snapshot *snapshot;
	struct ca_all_state state;
	char key[CAL_KEY_ROOM];
	size_t at;
	int order;
	int asked;
	int error;

	asked = cal_view_take_all(&calendar->view, key, sizeof(key));
	if (asked == CAL_ALL_STOP && calendar->all != NULL)
		ca_all_stop(calendar->all);
	if (asked != CAL_ALL_START || calendar->all != NULL)
		return;

	/* The calendar as it is shown, its events held until the copy ends. */
	error = ENOENT;
	snapshot = calendar->feed_shown;
	for (at = 0; snapshot != NULL && at < snapshot->calendar_count; at++) {
		order = strcmp(snapshot->calendars[at].key, key);
		if (order != 0)
			continue;
		calendar->all_view = cf_view_hold(snapshot, at);
		if (calendar->all_view != NULL)
			error = ca_all_start(calendar->root, snapshot->sources[at], cal_all_ready, calendar->app, &calendar->all);
		break;
	}
	cal_log("COPY all errno=%d", error);
	if (error == 0)
		return;

	/* It did not start: the card says so. */
	cf_view_release(calendar->all_view);
	calendar->all_view = NULL;
	memset(&state, 0, sizeof(state));
	state.finished = 1;
	state.error = error;
	cal_view_all(&calendar->view, &state);
	cal_dirty(calendar, "copy-all");
}

/* Tells the window's thread that a copy of a calendar got further (on its thread). */
static void
cal_all_ready(
	void *context)
{
	(void)kl_app_post(context, CAL_POST_ALL, NULL);
}

/* Shows how far the copy is, and at its end reads the new calendar. */
static void
cal_all_take(
	struct cal_window *calendar)
{
	struct ca_all_state state;

	if (calendar->all == NULL)
		return;
	ca_all_get(calendar->all, &state);
	cal_view_all(&calendar->view, &state);
	cal_dirty(calendar, "copy-all");
	if (!state.finished)
		return;
	cal_log("COPY all done=%zu left=%zu lacking=%zu error=%d", state.done, state.left_out, state.lacking, state.error);
	cal_all_end(calendar);
	if (state.error == 0) {
		cal_store_touched();
		cal_model_rescan();
	}
}

/* Ends a copy of a calendar: stops it if it runs, and lets go of its events. */
static void
cal_all_end(
	struct cal_window *calendar)
{
	ca_all_close(calendar->all);
	calendar->all = NULL;
	cf_view_release(calendar->all_view);
	calendar->all_view = NULL;
}

/* Opens an event's web page in the browser; its address is not logged. */
static void
cal_web_open(
	struct cal_window *calendar,
	const char *link)
{
	struct kl_launch_options options;
	const char *arguments[3];
	int error;

	arguments[0] = KEILAND_BINDIR "/browser";
	arguments[1] = link;
	arguments[2] = NULL;
	memset(&options, 0, sizeof(options));
	options.argv = arguments;
	options.from = calendar->window;
	error = kl_launch(calendar->app, &options);
	cal_log("WEB open error=%d", error);
	if (error != 0)
		cal_view_notice(&calendar->view, kl_tr("The browser could not be opened."), kl_clock_us());
}

/* Opens the editor on an event of the accounts' snapshot, with the calendar that holds it. */
static void
cal_event_open(
	struct cal_window *calendar,
	size_t item)
{
	const struct cf_snapshot *snapshot;
	const struct ca_calendar *source;
	const struct ca_event *event;
	const struct ca_event *first;
	struct cal_opened opened;
	size_t at;

	snapshot = calendar->feed_shown;
	if (snapshot == NULL || item >= snapshot->event_count)
		return;
	event = snapshot->events[item];

	/* The calendar whose events hold it. */
	for (at = 0; at < snapshot->calendar_count; at++) {
		source = snapshot->sources[at];
		first = source->events;
		if (event >= first && event < first + source->count)
			break;
	}
	if (at == snapshot->calendar_count)
		return;

	memset(&opened, 0, sizeof(opened));
	opened.group = event->group;
	opened.key = event->key;
	opened.etag = event->etag;
	opened.calendar = snapshot->calendars[at].key;
	opened.calendar_name = snapshot->calendars[at].name;
	opened.can_write = snapshot->calendars[at].can_write;
	opened.alarm_before = snapshot->calendars[at].alarm_before;
	cal_view_open(&calendar->view, &opened, kl_clock_us());
	cal_dirty(calendar, "editor");
}

/*
 * Says under the days' names, over the months, that calendars shown keep no
 * events in the month in view (the one most of the days drawn are of).
 */
static void
cal_range_note(
	struct cal_window *calendar)
{
	const struct cal_calendar *calendars;
	const struct cf_snapshot *snapshot;
	const struct ce_calendar *info;
	const struct cal_view *view;
	char note[256];
	char words[64];
	const char *name;
	size_t calendar_count;
	size_t before;
	size_t after;
	size_t at;
	size_t i;
	int months[CAL_MONTHS];
	int limit_before;
	int limit_after;
	int month;
	int viewed;
	int most;
	int limit;

	/* Only when something it depends on changed: a line that moves the months must not feed on itself. */
	view = &calendar->view;
	if (!calendar->note_again &&
	    calendar->note_scroll == view->scroll.y &&
	    calendar->note_mode == view->mode &&
	    calendar->note_width == calendar->logical_width &&
	    calendar->note_height == calendar->logical_height)
		return;
	calendar->note_again = 0;
	calendar->note_scroll = view->scroll.y;
	calendar->note_mode = view->mode;
	calendar->note_width = calendar->logical_width;
	calendar->note_height = calendar->logical_height;

	/* The days drawn of each month of the scroll. */
	memset(months, 0, sizeof(months));
	for (i = 0; view->mode == CAL_MODE_MONTH && i < view->cell_count; i++) {
		if (!view->cells[i].inside)
			continue;
		month = cal_month_index(&view->first_month, &view->cells[i].date);
		if (month >= 0 && month < CAL_MONTHS)
			months[month]++;
	}

	/* The month in view, the earlier of two with as many days; counted as years * 12 + months. */
	viewed = -1;
	most = 0;
	for (month = 0; month < CAL_MONTHS; month++) {
		if (months[month] <= most)
			continue;
		most = months[month];
		viewed = view->first_month.year * 12 + view->first_month.month - 1 + month;
	}

	/* The calendars shown that keep nothing that month, and the narrowest limit of each side. */
	before = 0;
	after = 0;
	limit_before = 0;
	limit_after = 0;
	name = "";
	snapshot = calendar->feed_shown;
	calendars = cal_picture_calendars(cal_model_take(), &calendar_count);
	for (at = 0; viewed >= 0 && snapshot != NULL && calendars != NULL && at < snapshot->calendar_count; at++) {
		if (CAL_LOCAL_MAX + at >= calendar_count || !calendars[CAL_LOCAL_MAX + at].shown)
			continue;
		info = &snapshot->sources[at]->info;

		/* Nothing kept before the first day held. */
		limit = 0;
		if (info->from[0] != '\0') {
			limit = atoi(info->from) / 100;
			limit = limit / 100 * 12 + limit % 100 - 1;
		}
		if (info->from[0] != '\0' && viewed < limit) {
			before++;
			name = calendars[CAL_LOCAL_MAX + at].name;
			if (limit > limit_before)
				limit_before = limit;
			continue;
		}

		/* Nothing kept after the last. */
		if (info->to[0] == '\0')
			continue;
		limit = atoi(info->to) / 100;
		limit = limit / 100 * 12 + limit % 100 - 1;
		if (viewed <= limit)
			continue;
		after++;
		if (before == 0U)
			name = calendars[CAL_LOCAL_MAX + at].name;
		if (limit_after == 0 || limit < limit_after)
			limit_after = limit;
	}

	/* The words, the months before the first. */
	note[0] = '\0';
	if (before != 0U) {
		cal_month_words(limit_before / 12, limit_before % 12 + 1, words, sizeof(words));
		if (before == 1U)
			(void)kl_tr_format(note, sizeof(note), kl_tr("{1}: events before {2} are not kept here."), name, words, (char *)NULL);
		else
			(void)kl_tr_format(note, sizeof(note), kl_tr("Some calendars keep no events before {1} here."), words, (char *)NULL);
	} else if (after != 0U) {
		cal_month_words(limit_after / 12, limit_after % 12 + 1, words, sizeof(words));
		if (after == 1U)
			(void)kl_tr_format(note, sizeof(note), kl_tr("{1}: events after {2} are not kept here."), name, words, (char *)NULL);
		else
			(void)kl_tr_format(note, sizeof(note), kl_tr("Some calendars keep no events after {1} here."), words, (char *)NULL);
	}

	/* The view draws it, or takes it away. */
	cal_view_range_note(&calendar->view, note);
	if (calendar->view.again) {
		calendar->view.again = 0;
		cal_dirty(calendar, "note");
	}
}

/* Writes a month and its year as the months' headings name them, in the order the language takes. */
static void
cal_month_words(
	int year,
	int month,
	char *out,
	size_t size)
{
	const char *name;
	char number[24];
	char words[32];

	(void)snprintf(number, sizeof(number), "%d", year);
	(void)kl_tr_format(words, sizeof(words), kl_trc("year", "{1}"), number, (char *)NULL);
	name = cal_month_label(month);
	(void)kl_tr_format(out, size, kl_trc("month heading", "{1} {2}"), name, words, (char *)NULL);
}

/* Tells the feed the days shown. */
static void
cal_feed_days(
	struct cal_window *calendar)
{
	struct cal_days days;

	if (calendar->feed == NULL)
		return;
	cal_model_days(&days);
	cf_days(calendar->feed, &days);
}

/*
 * Tells the alarms due, at the start, at the next alarm's moment (looked
 * again every minute at the latest) and after a change of the events.
 */
static void
cal_remind(
	struct cal_window *calendar)
{
	static struct cal_ringing ringing;
	struct ce_say say[CE_SAY_MAX];
	struct ce_words words;
	struct ce_time clock;
	const char *home;
	char directory[1024];
	struct cal_alarmed *accounts;
	uint64_t revision;
	uint64_t hidden;
	int64_t now;
	int64_t next;
	int64_t other;
	size_t account_count;
	size_t says;
	size_t index;
	int east;
	int error;

	/* Nothing is looked at before the files were read. */
	if (!calendar->loaded)
		return;
	now = (int64_t)time(NULL);
	revision = cal_store_revision();
	if (revision == calendar->reminded_revision && now < calendar->ring_at && now >= calendar->reminded_at)
		return;

	/* What was told is kept under the home; without one nothing is told. */
	home = getenv("HOME");
	if (home == NULL || home[0] == '\0')
		return;
	(void)snprintf(directory, sizeof(directory), "%s/%s", home, CAL_TOLD_FOLDER);

	/* Another program looking now is left to it (the window's thread does not wait). */
	error = ce_told_begin(directory, now, 0U, &ringing.told);
	if (error != 0) {
		calendar->ring_at = now + 1;
		calendar->reminded_at = now;
		return;
	}
	ringing.now = now;
	ringing.count = 0;

	/* The calendars hidden and those kept quiet give no alerts. */
	hidden = calendar->view.hidden | calendar->view.quiet;
	(void)cal_model_rings(now - 86400, now, hidden, cal_ring_take, &ringing);
	accounts = cal_remind_accounts(calendar, &account_count);
	(void)cal_model_other_rings(accounts, account_count, now - 86400, now, cal_ring_take, &ringing);

	/* The notifications, then the record, so that a stop in between tells twice rather than never. */
	cal_words(&words);
	says = 0;
	(void)ce_rings_say(ringing.rings, ringing.count, now, ce_zone_system(), &words, say, &says);
	for (index = 0; index < says; index++)
		cal_ring_notify(calendar, &say[index], words.locked);
	for (index = 0; index < ringing.count; index++) {
		ce_zone_clock(ce_zone_system(), ringing.rings[index].start, &clock, &east);
		cal_log("REMIND index=%lu start=%d", (unsigned long)ringing.items[index], clock.hour * 60 + clock.minute);
	}
	error = ce_told_end(&ringing.told, now);
	if (error != 0)
		cal_log("TOLD unwritten errno=%d", error);

	/* The next look: the next alarm, at the latest a minute on. */
	next = cal_model_ring_next(now, hidden);
	other = cal_model_other_ring_next(accounts, account_count, now);
	if (other < next)
		next = other;
	free(accounts);
	cal_background(calendar, next != INT64_MAX);
	if (next > now + CAL_REMIND_S)
		next = now + CAL_REMIND_S;
	calendar->ring_at = next;
	calendar->reminded_at = now;
	calendar->reminded_revision = revision;
}

/*
 * Tells the desktop whether an alarm is to come, so that calendarsync runs
 * while the window is closed; written only when it changes.
 */
static void
cal_background(
	struct cal_window *calendar,
	int to_come)
{
	int held;
	int error;

	if (calendar->settings == NULL)
		return;

	/* The value the desktop has now. */
	(void)kl_settings_dispatch(calendar->settings);
	held = kl_settings_get_int(calendar->settings, CAL_BACKGROUND_KEY, !to_come);
	if (held == to_come)
		return;

	/* A desktop without the setting refuses it, which changes nothing. */
	error = kl_settings_set_int(calendar->settings, CAL_BACKGROUND_KEY, to_come, NULL);
	if (error == 0)
		cal_log("BACKGROUND set=%d", to_come);
}

/*
 * Lists the events of the accounts' snapshot that may remind: of calendars
 * shown (as the service selects them unless the user chose), not kept quiet,
 * and not those a deletion on the screen holds back.  The caller frees the
 * list; NULL with none, also without memory.
 */
static struct cal_alarmed *
cal_remind_accounts(
	const struct cal_window *calendar,
	size_t *count)
{
	const struct cf_snapshot *snapshot;
	const struct cal_calendar *source;
	const struct ca_calendar *held;
	struct cal_alarmed *list;
	size_t at;
	size_t event;
	size_t item;
	size_t listed;
	int shown;
	int quiet;
	int concealed;

	*count = 0;
	snapshot = calendar->feed_shown;
	if (snapshot == NULL || snapshot->event_count == 0U)
		return NULL;
	list = calloc(snapshot->event_count, sizeof(*list));
	if (list == NULL)
		return NULL;

	/* Each calendar's events, numbered as the snapshot numbers them. */
	item = 0;
	listed = 0;
	for (at = 0; at < snapshot->calendar_count; at++) {
		source = &snapshot->calendars[at];
		held = snapshot->sources[at];
		shown = source->shown;
		quiet = 0;
		if (calendar->choices != NULL) {
			shown = cal_choices_shown(calendar->choices, source->key, source->shown);
			quiet = cal_choices_quiet(calendar->choices, source->key);
		}
		for (event = 0; event < held->count; event++, item++) {
			concealed = cal_view_conceals(&calendar->view, source->key, held->events[event].key);
			if (!shown || quiet || concealed)
				continue;
			list[listed].group = held->events[event].group;
			list[listed].standard = held->info.alarms;
			list[listed].standard_count = held->info.alarm_count;
			list[listed].item = (long)item;
			listed++;
		}
	}
	*count = listed;

	return list;
}

/* Takes one alarm of a look: one to be said is kept. */
static int
cal_ring_take(
	void *context,
	long item,
	const struct ce_ring *ring)
{
	struct cal_ringing *ringing;
	int say;

	ringing = context;
	if (ringing->count >= CAL_REMIND_MAX)
		return 0;
	say = ce_told_take(&ringing->told, ring, ringing->now);
	if (!say)
		return 0;
	ringing->rings[ringing->count] = *ring;
	ringing->items[ringing->count] = item;
	ringing->count++;

	return 0;
}

/*
 * Posts one notification whose click opens its day, showing only that there
 * is one on the lock screen.
 */
static void
cal_ring_notify(
	struct cal_window *calendar,
	const struct ce_say *say,
	const char *locked)
{
	struct kl_notification notification;
	struct cal_posted *posted;
	uint32_t request;
	int error;

	if (calendar->system == NULL)
		calendar->system = kl_app_system(calendar->app);
	if (calendar->system == NULL)
		return;

	memset(&notification, 0, sizeof(notification));
	notification.app = "calendar";
	notification.title = say->title;
	notification.body = say->body;
	notification.flags = KL_NOTIFY_ACTION;
	request = 0;
	error = kl_system_notify_lock(calendar->system, &notification, locked, &request);
	if (error != 0) {
		cal_log("NOTIFY refused errno=%d", error);
		return;
	}

	/* Remembered for its click. */
	posted = &calendar->posted[calendar->posted_next];
	calendar->posted_next = (calendar->posted_next + 1U) % CAL_POSTED_MAX;
	memset(posted, 0, sizeof(*posted));
	posted->request = request;
	(void)cal_date_read(say->show, &posted->date);
}

/* Opens the day of a notification clicked. */
static void
cal_clicks(
	struct cal_window *calendar)
{
	struct kl_notify_event event;
	unsigned changed;
	size_t index;
	int status;
	int taken;

	if (calendar->system == NULL)
		return;
	status = kl_system_dispatch(calendar->system, &changed);
	if (status != 0)
		return;

	/* The posted numbers, then the clicks. */
	for (;;) {
		taken = kl_system_take_notify_event(calendar->system, &event);
		if (!taken)
			break;
		for (index = 0; index < CAL_POSTED_MAX; index++) {
			if (event.kind == KL_NOTIFY_POSTED && calendar->posted[index].request != 0U && calendar->posted[index].request == event.request) {
				calendar->posted[index].id = event.id;
				continue;
			}
			if (event.kind == KL_NOTIFY_ACTIVATED && calendar->posted[index].id != 0U && calendar->posted[index].id == event.id) {
				cal_view_show(&calendar->view, &calendar->posted[index].date, kl_clock_us());
				cal_dirty(calendar, "notification");
			}
		}
	}
}

/* Shows the days later starts of Calendar handed over, and brings the window to the front with their tokens. */
static void
cal_handed_over(
	struct cal_window *calendar)
{
	char request[KL_INSTANCE_REQUEST_MAX];
	char token[KL_ACTIVATION_TOKEN_MAX];
	struct cal_date date;
	int status;
	int same;
	int taken;

	/* Each start that handed over. */
	for (;;) {
		taken = kl_instance_take(calendar->instance, request, sizeof(request), token, sizeof(token));
		if (taken == 0)
			break;

		/* The page of changes that could not be made, when it asked for them. */
		same = strcmp(request, "unsent");
		if (same == 0)
			cal_view_troubles_show(&calendar->view, NULL, kl_clock_us());

		/* Its day, when it named one (a start without a day only brings the window). */
		same = strncmp(request, "show=", 5U);
		if (same == 0) {
			status = cal_date_read(request + 5, &date);
			if (status == 0)
				cal_view_show(&calendar->view, &date, kl_clock_us());
		}

		/* The window to the front, when the start had a token (the compositor decides). */
		if (token[0] != '\0')
			(void)kl_activate(kl_window_display(calendar->window), kl_window_surface(calendar->window), token);
		cal_dirty(calendar, "handed-over");
	}
}

/* Turns pixels from the window into logical units at the window's scale. */
static double
cal_units(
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
cal_pixel(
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
cal_logical_size(
	struct cal_window *calendar)
{
	struct kl_rect pixels;
	struct kl_rect units;

	/* Convert pixel canvas size to logical units. */
	pixels.x = 0;
	pixels.y = 0;
	pixels.width = (int)calendar->width;
	pixels.height = (int)calendar->height;
	kl_canvas_logical(&calendar->canvas, &pixels, &units);
	calendar->logical_width = (uint32_t)units.width;
	calendar->logical_height = (uint32_t)units.height;
}

/* Turns logical damage rectangles into pixel rectangles. */
static void
cal_part_pixels(
	const struct cal_window *calendar,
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
		left = (logical[index].x * (int)calendar->scale) / (int)KL_SCALE_BASE;
		top = (logical[index].y * (int)calendar->scale) / (int)KL_SCALE_BASE;
		right = ((logical[index].x + logical[index].width) * (int)calendar->scale + (int)KL_SCALE_BASE - 1) / (int)KL_SCALE_BASE;
		bottom = ((logical[index].y + logical[index].height) * (int)calendar->scale + (int)KL_SCALE_BASE - 1) / (int)KL_SCALE_BASE;
		if (left < 0)
			left = 0;
		if (top < 0)
			top = 0;
		if (right > (int)calendar->width)
			right = (int)calendar->width;
		if (bottom > (int)calendar->height)
			bottom = (int)calendar->height;
		pixels[index].x = left;
		pixels[index].y = top;
		pixels[index].width = right > left ? right - left : 0;
		pixels[index].height = bottom > top ? bottom - top : 0;
	}
}
