/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window mode of browser: a view (<browser/browser.h>) shown in a compositor
 * window, recording its drawing into the frames of the window's swapchain
 * on the shell's Vulkan device.  The view holds the page, its history, its
 * scroll, its timers, the network and the renderer, and runs them on
 * threads of its own (BROWSER_THREADING_OWN): the window's thread here
 * only hands the view the window's input and commands and reads the state
 * it published, so that no script, layout or fetch keeps the window from
 * taking its events.  The shell's drawing thread (render.c) draws the
 * frames the view commits, with the GPU or the CPU.  The shell holds the
 * window, the compositor's titlebar (back, forward, reload and the location,
 * whose URL can be edited) and the presenter (the swapchain), and
 * turns the window's input into the view's input: the
 * pointer's moves, buttons, wheel and leaving, the keys with the DOM's
 * names (keys.c), and the keyboard's focus.  The view does what the input
 * means for the page (scrolling, links, the focus, the history's keys).
 * The touch screen's fingers (touch.c) scroll the page with
 * inertia and stretch it past its ends (the view's placed scroll and
 * overscroll), and click with taps and long presses.
 * A sign-in code that comes by mail is offered as a
 * notification, whose click types it into the page (mail.c).
 * The shell keeps its own shortcuts, which the page never sees: Ctrl+T
 * opens a tab, Ctrl+Shift+T opens the one closed last again, Ctrl+W closes
 * the tab in front (the last one closes the window), Ctrl+Tab and
 * Ctrl+Shift+Tab show the next and the previous tab,
 * Ctrl+Q closes all windows, and Ctrl+L edits the location; the titlebar's
 * controls step through the history and reload.
 * The window has a menu (menu.c) whose items do the same as those keys
 * and controls, send the page Ctrl+C and Ctrl+V (Copy and Paste), turn
 * the window's full screen over and show the About card (prompt.c).
 * A page's full screen (the view's fullscreen callback) is the window's: it
 * is asked of the compositor and answered to the view once the window is
 * fullscreen (or refused after a while), and Esc leaves it, as F11 and the
 * compositor's other ways out do; the page is told of each.
 * Tab past the last element of the front page, or Shift+Tab past its first
 * (the view's focus_left callback), gives the keyboard to the location's
 * field, as Ctrl+L does.  While the field has it, the page is told it has
 * lost the focus, and it has it back when the field's editing ends.
 * The program has one thread and one application, and any number of windows
 * in one loop.  What a page asks to open (a link or a form with a target no
 * window has the name of, a _blank one, window.open without an opener) is
 * one more tab of the page's window, shown in front, or one more window of
 * the list when window.open asks for a popup, at the size it asks for; a
 * later start's URL is one more tab of the window it is handed to, or one
 * more window when that one holds its most tabs or is closing.  A window
 * holds its pages in tabs (struct shell_tab), each with its view, and shows
 * one of them; the view's callbacks are told the tab they come from.  Only the
 * tab in front is visible, has the GPU, the video, the fingers, the text
 * input and the titlebar; the others run their pages and commit no frame.
 * With two tabs or more a row of tabs (tabs.c) is shown above the page.
 *
 * The program writes lines to standard output that the guest tests read
 * (ZBROWSER READY, FRAME, LINK, NAVIGATE, URL, TITLEBAR, CONSOLE, LOADING,
 * STOPPED, ERROR, TOUCH, WINDOW, TAB, MENU, ABOUT); they are its diagnostic
 * interface.
 */

#include "shell/internal.h"
#include "shell/library-view.h"
#include "shell/library.h"
#include "shell/location.h"
#include "shell/log.h"
#include "../../picture/png-write.h"
#include "../../libbrowser/base/os-error.h"
#include "userland/desktop/portable.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How long a frame the window cannot take yet waits before it is shown again, in milliseconds. */
#define SHELL_RETRY_MS		8

/* The first and the longest wait before a window that had no memory for its GPU objects tries again, in milliseconds. */
#define SHELL_GPU_RETRY_MIN_MS	100U
#define SHELL_GPU_RETRY_MAX_MS	400U

/*
 * The smallest popup window a page may ask for, and the largest one where
 * the screen's size is not known, in the window's units.
 */
#define SHELL_POPUP_MIN_WIDTH	200U
#define SHELL_POPUP_MIN_HEIGHT	150U
#define SHELL_POPUP_MAX		4096U

/* The least and the most device scale a view lays a page out at (browser_view_resize_scaled refuses others). */
#define SHELL_SCALE_LEAST	0.25
#define SHELL_SCALE_MOST	8.0

/* What shell_held_forget forgets of what is kept as held: the keys, the page's buttons, the row's, and the fingers. */
#define SHELL_FORGET_KEYS		0x01U
#define SHELL_FORGET_PAGE_BUTTONS	0x02U
#define SHELL_FORGET_ROW_BUTTONS	0x04U
#define SHELL_FORGET_FINGERS		0x08U
#define SHELL_FORGET_ALL		0x0fU

/* How long the compositor has to make the window fullscreen, or to leave it, before the page is told it did not, in milliseconds. */
#define SHELL_FULLSCREEN_WAIT_MS	2000U

/* The evdev codes of the keys of the shell's own shortcuts. */
#define SHELL_KEY_T		20U
#define SHELL_KEY_Q		16U
#define SHELL_KEY_W		17U
#define SHELL_KEY_L		38U

/* How many of the tabs closed last can be opened again. */
#define SHELL_CLOSED_MAX	16U

/* The evdev codes of A, X, C and V, which the menus' edits give the page with Control. */
#define SHELL_KEY_A		30U
#define SHELL_KEY_X		45U
#define SHELL_KEY_C		46U
#define SHELL_KEY_V		47U

/* The keys of the library while the find bar has the keyboard. */
#define SHELL_KEY_O		24U
#define SHELL_KEY_D		32U
#define SHELL_KEY_H		35U
#define SHELL_KEY_B		48U

/* How many keys held on the page are kept track of, and how many of the pointer's buttons the DOM numbers. */
#define SHELL_HELD_KEYS		16U
#define SHELL_DOM_BUTTONS	5

/* How far a press moves before the image under it is dragged out of the window, and the picture's longest side. */
#define SHELL_DRAG_DISTANCE	8
#define SHELL_DRAG_SIDE		2048

/* The longest reason of a failed load the shell keeps for the page that says why the start page did not open. */
#define SHELL_FAILURE_MAX	512U

/* The location of the page that says why the start page did not open: an HTML document in a data: URL. */
#define SHELL_FAILURE_PREFIX	"data:text/html;charset=utf-8,"

/* The page that says why the start page did not open, around the location and the reason, which are escaped. */
#define SHELL_FAILURE_HEAD	"<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n" \
	"<title>Page not opened</title>\n<style>\n" \
	"body { margin: 0; background: #eef1f6; color: #1f2633; font-family: sans-serif; font-size: 15px; line-height: 1.5; }\n" \
	".main { max-width: 640px; margin: 48px auto; background: #ffffff; border: 1px solid #d3dae6; padding: 14px 22px 16px; }\n" \
	"h1 { margin: 0 0 8px; font-size: 22px; color: #1d2b45; }\n" \
	"p { margin: 6px 0; word-wrap: break-word; }\n" \
	".reason { color: #8a2b2b; }\n" \
	"a { color: #2463b3; }\n" \
	"</style>\n</head>\n<body>\n<div class=\"main\">\n<h1>The page could not be opened</h1>\n<p>"
#define SHELL_FAILURE_REASON	"</p>\n<p class=\"reason\">"
#define SHELL_FAILURE_LINK	"</p>\n<p><a href=\""
#define SHELL_FAILURE_TAIL	"\">Try again</a></p>\n</div>\n</body>\n</html>\n"

struct shell_state;

/*
 * One page a window holds: its view (the page, its history, its scroll and
 * its threads) and what the shell keeps about that view.
 *
 * window is the window it belongs to.  It is set before the view is made and
 * never changes, since the view's threads read it (frame_wake).  A tab lives
 * until its view is closed and the view's threads are over, which
 * shell_tab_destroy waits for before it frees the tab.  next is the window's
 * next tab.
 *
 * load_failure is the reason the view gave for the last load that failed
 * (empty when it gave none), which the page that says why the start page
 * did not open shows.  start is the page the tab opens on (the
 * program's start page, or start_copy of a request's) and started says a
 * page was shown: a load that fails before opens that page.  A later page
 * that cannot be opened (an http, https or file location the page or the
 * user asked for) opens such a page too, as a new step after the page
 * shown.  failure_page is that page's data: URL as the view keeps it (NULL
 * until it is shown), owned until the view is gone, while failure_wanted
 * says it was asked for and is not shown yet, and failure_location (owned)
 * the location it stands for: while the page is shown the titlebar shows
 * that location, and reload tries it again.  search is the URL a search for
 * typed words begins with (the options').
 *
 * loading (owned) is the location of the load under way (NULL when none), which
 * the titlebar shows from the click on, before its page is shown, while
 * its box fills as the load goes on (browser_view_load_progress).
 * shown is the page's location as the window showed it last (NULL before
 * that), which the page's scripts may change without another page.
 *
 * page_number is the number of the page shown, which each page committed
 * moves on (a new page's scroll is taken over by the fingers).
 * shown_serial is the view's last snapshot the window's text input
 * followed, text_session the view's text input's session when the window's
 * text input was last asked for (browser_view_text_session), and
 * text_secret says the field asked for then was a password's.  text_mode is
 * what the keys type into the window's text input, as the view was told last.
 *
 * label is the name the row of tabs shows for the page, and marks the
 * marks of its navigation the counters wrote (stats.c).  close_asked says
 * the tab is to be closed once no switch of tabs is under way, and page_close
 * that the page asked for it to be closed, which the loop does.  typed is
 * what was typed into the location's field and left there, not opened.
 * opener is the tab whose page asked for this one behind it (NULL for a tab
 * opened otherwise, or once that one closed), which keeps its tabs in the
 * order they were asked for.  zoom is how large the person asked for its
 * pages, in percent, which stays through its pages and switches of tabs.
 * downloaded says the tab's first load became a download, so it shows no
 * page (nothing of it is kept to open again), and blank_wanted that the
 * loop is to show about:blank in it.  loading is the location of a load under
 * way, or of the first load once it was stopped before it showed a page
 * (start_stopped), which the titlebar shows.
 *
 * What the history knows of the tab: visit_seen and visit_url are the
 * view's number of entries and location as seen last, visit_ms the moment of
 * the visit recorded for the page shown (0: none), and visit_title and
 * visit_titles its title as written last and how many titles followed it.
 */
struct shell_tab {
	struct shell_state *window;
	struct shell_tab *next;
	struct browser_view *view;
	char *start_copy;
	const char *start;
	const char *search;
	int started;
	int start_stopped;
	char load_failure[SHELL_FAILURE_MAX];
	char *failure_page;
	int failure_wanted;
	char *failure_location;
	char *loading;
	char *shown;
	unsigned long page_number;
	uint64_t shown_serial;
	uint64_t text_session;
	int text_secret;
	unsigned text_mode;
	char label[SHELL_TABS_LABEL_MAX];
	struct shell_marks marks;
	int close_asked;
	int page_close;
	struct shell_typed typed;
	struct shell_tab *opener;
	unsigned zoom;
	int downloaded;
	int blank_wanted;
	uint64_t visit_seen;
	char *visit_url;
	int64_t visit_ms;
	char *visit_title;
	unsigned visit_titles;
	struct shell_find_page find;
};

/*
 * What the window mode holds for one window while it runs: its tabs (tabs,
 * the oldest first, tab_count of them) with the one it shows (tab, whose
 * frames the drawing thread draws), the window with its titlebar and
 * presenter (the Vulkan one, or with use_cpu the CPU one, cpu), the size
 * frames are drawn at (width and height), and whether the window is up (the
 * first page is asked for before it).
 *
 * The drawing thread (render.c) draws the shown view's committed frames:
 * frames_seen is how many of its presents the window's thread has
 * written a FRAME line for, and cpu_waiting says the CPU's frame taken
 * last has not been shown yet (the window could not take it).
 *
 * The fingers (touch.c): their gestures and scroller (without
 * them fingers do nothing), and in how many milliseconds they want the next
 * round (-1: none).
 *
 * The sign-in codes of mail (mail.c).
 *
 * The view's reads of the clipboard that wait for the system (clipboard.c).
 *
 * The page's full screen: fullscreen_told is the window's state the view was
 * told last; fullscreen_asked and fullscreen_leaving say the window was
 * asked to enter or to leave and has not yet, until fullscreen_deadline
 * (shell_clock); fullscreen_before says it was fullscreen before the page
 * asked, and stays so; fullscreen_key says the Esc pressed to leave is held,
 * whose repeats and release are the shell's.
 *
 * The question about a page that does not respond (prompt.c): its card
 * over the page and the window's input to it while it shows.
 *
 * A left press that may drag a picture out of the window:
 * whether one is held, and where it went down; drag_asked says the view
 * was asked for the image there and the press is still held (its answer,
 * the image callback, starts the drag).
 *
 * The engine's instance the views belong to keeps the cookies and
 * localStorage in the user's data directory (shell_instance; nothing is kept
 * when the directory cannot be used); it outlives the views.  It saves what
 * pages bring to be saved in Downloads in the user's home.
 *
 * history_back and history_forward are what the titlebar was told of the
 * page's history last (whether Back and Forward can be pressed), so that it
 * is told again when the page's entries change without its location.
 *
 * The row of tabs (tabs.c), shown while the window has two tabs or more.
 *
 * Switching tabs: switching says a switch is under way, and switch_next is
 * the tab asked for while it was (a close asked for meanwhile is marked on
 * its tab, close_asked).
 *
 * location_blurred says the keys gave the location's field the keyboard and
 * the page in front was told it lost the focus: the end of the field's
 * editing gives it back, once.  The window's own focus and a switch of tabs
 * tell the page its focus anew and clear it.
 *
 * What is held on the page shown, which a switch lets go of: focused says
 * the window has the keyboard, held_keys (held_count of them) are the keys
 * pressed on the page and not let go, held_buttons the pointer's buttons
 * (bit N for the DOM's button N), and composing says an input method
 * composes text in it.
 *
 * menu_asked says a view asked for the menu over its page and it is not yet
 * shown: menu_tab is that view's tab, menu_edits what can be done there
 * (BROWSER_EDIT_*), and menu_x and menu_y the page's point.  menu_link is the
 * URL of the link pressed for the menu asked last (NULL for none), kept
 * while that menu is shown.
 *
 * open_width and open_height are the size a popup window was asked for at
 * (0: the options' size), in the window's units.
 *
 * stats is the diagnostic lines of the counters (stats.c; the first window's
 * only), with when the next is due (stats_due, -1: none).  id is the number
 * the window was made with (0 for the first), next the window made after
 * it.
 */
struct shell_state {
	struct shell_program *program;
	struct shell_state *next;
	unsigned id;
	int stats_due;
	int history_back;
	int history_forward;
	struct shell_tab *tab;
	struct shell_tab *tabs;
	unsigned tab_count;
	struct shell_window window;
	struct shell_titlebar titlebar;
	struct shell_menu menu;
	struct shell_present present;
	struct shell_cpu cpu;
	int use_cpu;
	uint32_t width;
	uint32_t height;
	int ready;
	struct shell_render render;
	struct shell_video video;
	unsigned long frames_seen;
	int cpu_waiting;
	struct shell_touch touch;
	struct shell_touch_pace touch_pace;
	double touch_held;	/* the view's browser_view_scroll_held the fingers' scroll was last moved for */
	struct shell_keys keys;
	struct shell_files files;
	struct shell_clipboard clipboard;
	struct shell_prompt prompt;

	/* The bookmarking of the page in front (bookmark-add.c), whose card is the prompt's. */
	struct shell_bookmarking bookmarking;
	int drag_armed;
	int drag_press_x;
	int drag_press_y;
	int drag_asked;

	/* The drag one of the window's pages started (drag.c). */
	struct shell_drag drag;

	/* The menu over the page asked for, shown once the views have run. */
	int menu_asked;
	struct shell_tab *menu_tab;
	unsigned menu_edits;
	float menu_x;
	float menu_y;
	char *menu_link;

	enum browser_fullscreen fullscreen_told;
	int fullscreen_asked;
	int fullscreen_leaving;
	int fullscreen_before;
	uint64_t fullscreen_deadline;
	int fullscreen_key;

	/* The notice of how to leave the page's full screen (notice.c), and whether the last press was a finger's, which words it. */
	struct shell_notice notice;
	int touched;

	/* The bar that looks for words in the page (find.c), and whether the page was told it has no focus since the bar has the keyboard. */
	struct shell_find find;
	int find_blurred;

	/* The card of the downloads (downloads-card.c). */
	struct shell_downloads_card card;
	struct shell_stats stats;
	struct shell_tab_row row;
	/* The bar of bookmarks under it (bookmark-bar.c), and the two drawn into one picture when both show. */
	struct shell_bar bar;
	uint32_t *strip;
	size_t strip_count;
	/* The bar's buttons held, whether the finger pressing the rows went down on the bar, and a menu of the bar asked for (folder 0: what the bar does not show). */
	unsigned bar_buttons;
	int finger_on_bar;
	int bar_menu_asked;
	uint32_t bar_menu_folder;
	int switching;
	struct shell_tab *switch_next;
	int focused;
	int location_blurred;
	uint32_t held_keys[SHELL_HELD_KEYS];
	unsigned held_count;
	unsigned held_buttons;
	int composing;
	/* The rows above the page (top), and those of the row of tabs among them (row_top), the rest the bar's. */
	uint32_t top;
	uint32_t row_top;
	int row_copy;
	int row_sent;
	int row_said;
	int pointer_on_row;
	unsigned row_buttons;
	int32_t row_fingers[SHELL_TOUCH_FINGERS];
	unsigned row_finger_count;
	int row_finger_x;
	int row_finger_y;
	int32_t finger_ids[SHELL_TOUCH_FINGERS];
	uint32_t finger_tops[SHELL_TOUCH_FINGERS];
	unsigned finger_count;
	uint32_t open_width;
	uint32_t open_height;
};

/*
 * A page asked to be opened that has not been made yet: the request as the
 * view gave it, copied, with the window and the tab that asked (NULL when
 * they closed meanwhile) and, for the sessionStorage copied, that tab again
 * in source (NULL too when the page asked without an opener).  popup asks for
 * a window of its own, of width by height CSS pixels (0: not named), and
 * background for a tab that stays behind the one that asked.  A
 * typed one (a later start's URL) is a location loaded as a tab's first page;
 * refused is the tabs of a window that could not take it (full, or going), for
 * the line said when no window of its own can be made either (0: none).
 * window_number is the number of the window the request is for, which the view
 * made for it takes (0: none, or taken), and instance is the one it is given
 * back to when no view takes it.
 */
struct shell_open {
	struct shell_open *next;
	struct shell_state *from_window;
	struct shell_tab *from;
	struct shell_tab *source;
	char *url;
	char *name;
	char *referrer;
	char *opener_origin;
	char *method;
	char *content_type;
	unsigned char *body;
	size_t body_length;
	unsigned sandbox;
	int noopener;
	int popup;
	unsigned width;
	unsigned height;
	int background;
	int typed;
	unsigned refused;
	uint64_t window_number;
	struct browser_instance *instance;
};

/*
 * What the program holds: the options it was started with (copied), the
 * application every window is made on, the engine's instance the views
 * belong to, the windows (the oldest first, numbered by the order they were
 * made in from 0) and the requests for more that wait, the diagnostic clock,
 * the offer of sign-in codes (mail, offered in the titlebar of mail_window,
 * the oldest window) and the script of input, and what the loop heard besides
 * the windows' input.  building is the window being made, which the
 * dispatch already delivers to.  quitting says the program is to end.
 * page_numbers is the last number given to a page of any tab (the fingers
 * tell pages apart by it).  closed are the locations of the tabs closed last
 * (closed_count of them, the oldest first, allocated; kept in memory only).
 * downloads are the files the engine saves (downloads.c), which Downloads in
 * the titlebars and the menu's item show, and which the program asks about
 * before it ends with some still going.
 *
 * The view's wake runs on the view's threads (and the drawing threads'):
 * wake_app is the application it posts to (NULL until the first window is
 * up; written and read with atomic operations), and wake_missed is set when
 * a wake could not be posted (the loop then runs without waiting).
 */
struct shell_program {
	struct shell_options options;
	struct kl_app *app;
	struct browser_instance *instance;
	struct shell_state *windows;
	struct shell_state *building;
	unsigned next_id;
	struct shell_open *opens;
	struct shell_open *opens_last;
	struct shell_latency latency;
	int latency_on;
	struct shell_mail mail;
	struct shell_downloads downloads;
	struct shell_state *mail_window;
	struct shell_autopilot *autopilot;
	struct shell_app_news news;
	unsigned long page_numbers;
	char *closed[SHELL_CLOSED_MAX];
	unsigned closed_count;
	struct kl_app *wake_app;
	int wake_missed;
	int quitting;
	/* The history of the pages visited (NULL without a data directory). */
	struct shell_library *library;
	/* The library's window while it is open, and the browser window that asked for it last (NULL when that one is gone). */
	struct shell_library_window *library_window;
	struct shell_state *library_from;
	/* The bookmarks as last read or changed, whether they were read, and why the last read failed, or 0. */
	struct bookmark_list bookmarks;
	int bookmarks_read;
	int bookmarks_error;
};

/*
 * A text being built for the page that says why the start page did not
 * open: its bytes, always ended by a NUL, how many are used and how many
 * the allocation holds.  The builder owns the bytes until it frees them.
 */
struct shell_text {
	char *bytes;
	size_t length;
	size_t size;
};

static void shell_show_state(struct shell_state *state);
static void shell_show_titlebar(struct shell_state *state);
static const char *shell_tab_location(const struct shell_tab *tab);
static void shell_typed_leave(struct shell_state *state, struct shell_tab *tab, const char *text);
static void shell_show_url(struct shell_state *state, int line);
static void shell_follow_history(struct shell_state *state);
static void shell_input(struct shell_state *state, const struct shell_event *event);
static void shell_button(struct shell_state *state, const struct shell_event *event);
static void shell_image(void *context, struct browser_view *view, int error, struct browser_image *image);
static int shell_drag_started(void *context, struct browser_view *view, const struct browser_drag *wanted);
static void shell_drag_answered(void *context, struct browser_view *view, unsigned action);
static void shell_drag_image(struct shell_state *state, const struct browser_image *image);
static void shell_context_menu(void *context, struct browser_view *view, float x, float y, unsigned edits, const char *link);
static void shell_find_asked(void *context, struct browser_view *view, int step);
static void shell_close_window(void *context, struct browser_view *view);
static void shell_find_result(void *context, struct browser_view *view, const struct browser_find *found);
static void shell_find_follow(struct shell_state *state);
static int shell_find_state(struct shell_state *state);
static void shell_key(struct shell_state *state, const struct shell_event *event);
static int shell_text(struct shell_state *state, const struct shell_event *event);
static void shell_text_input(struct shell_state *state);
static void shell_text_mode(struct shell_state *state);
static int shell_shortcut(struct shell_state *state, const struct shell_event *event);
static void shell_titlebar_input(struct shell_state *state, const struct shell_titlebar_event *event);
static void shell_menu_input(struct shell_state *state, uint32_t item);
static void shell_menu_key(struct shell_state *state, uint32_t key);
static void shell_menu_ask(struct shell_state *state);
static void shell_link_open(struct shell_state *state);
static void shell_go(struct shell_state *state, int steps);
static void shell_reload(struct shell_state *state);
static void shell_follow(struct shell_state *state, const char *target);
static void shell_follow_typed(struct shell_state *state, const char *typed);
static int shell_instance(struct kl_app *app, struct shell_downloads *downloads, struct browser_instance **instance);
static int shell_window_create(struct shell_program *program, struct shell_open *open, struct shell_state **made);
static void shell_abandon(struct shell_state *state);
static int shell_tab_create(struct shell_state *state, struct shell_open *open, struct shell_tab **made);
static void shell_tab_destroy(struct shell_tab *tab);
static void shell_tab_select(struct shell_state *state, struct shell_tab *tab);
static int shell_tab_shown(const struct shell_tab *tab);
static int shell_tab_load(struct shell_tab *tab, const struct shell_open *open);
static int shell_tab_open(struct shell_state *state, struct shell_open *open, struct shell_tab *after);
static void shell_tab_new(struct shell_state *state);
static void shell_tab_cycle(struct shell_state *state, int step);
static void shell_tab_close(struct shell_state *state, struct shell_tab *tab);
static void shell_tabs_close_asked(struct shell_state *state);
static void shell_tabs_blank_wanted(struct shell_state *state);
static void shell_download_leave(struct shell_state *state, struct shell_tab *tab);
static void shell_downloads_offer(struct shell_program *program);
static void shell_downloads_open_folder(struct shell_state *state);
static void shell_downloads_announce(struct shell_program *program);
static int shell_downloads_card_look(struct shell_state *state);
static struct kl_text *shell_card_text(struct shell_state *state);
static int shell_quit_ask(struct shell_program *program, struct shell_state *state);
static void shell_close_ask(struct shell_program *program);
static void shell_pages_close(struct shell_program *program);
static void shell_tab_switch(struct shell_state *state, struct shell_tab *tab);
static void shell_tab_leave(struct shell_state *state);
static void shell_tab_enter(struct shell_state *state, struct shell_tab *tab);
static void shell_tab_end_fullscreen(struct shell_state *state);
static void shell_page_release(struct shell_state *state);
static void shell_held_forget(struct shell_state *state, unsigned what);
static uint32_t shell_finger_top(struct shell_state *state, const struct shell_touch_event *input);
static void shell_touch_end(struct shell_state *state);
static void shell_touch_start(struct shell_state *state);
static unsigned shell_tab_index(const struct shell_state *state, const struct shell_tab *tab);
static struct shell_tab *shell_tab_at(const struct shell_state *state, unsigned index);
static void shell_tab_label(struct shell_tab *tab, const char *title, const char *url);
static void shell_row_sync(struct shell_state *state);
static uint32_t shell_content_top(struct shell_state *state, uint32_t height, uint32_t *row_top);
static void shell_row_update(struct shell_state *state);
static uint32_t shell_row_prepare(struct shell_state *state, uint32_t row_top, uint32_t top);
static int shell_rows_send(struct shell_state *state, uint32_t row_top, uint32_t top);
static int shell_rows_at(const struct shell_state *state, int y);
static int shell_bar_at(const struct shell_state *state, int y);
static int shell_bar_button(struct shell_state *state, const struct shell_event *event);
static void shell_bar_act(struct shell_state *state, int item, int behind);
static void shell_bar_open(struct shell_state *state, const char *url, int behind);
static void shell_bar_menu_ask(struct shell_state *state);
static void shell_bar_toggle(struct shell_program *program);
static int shell_open_behind(struct shell_program *program, struct shell_state *state, const char *url);
static void shell_row_draw(struct shell_state *state);
static int shell_row_at(const struct shell_state *state, int y);
static int shell_row_button(struct shell_state *state, const struct shell_event *event);
static int shell_row_motion(struct shell_state *state, const struct shell_event *event);
static int shell_row_finger(struct shell_state *state, const struct shell_touch_event *input, int *action, unsigned *index,
    int *bar_item);
static void shell_row_act(struct shell_state *state, int action, unsigned index);
static void shell_frame_wake(void *context);
static void shell_loop(struct shell_program *program);
static void shell_window_after(struct shell_state *state);
static void shell_library_start(struct shell_program *program);
static void shell_library_asked(void *context, struct browser_view *view, int what);
static void shell_library_do(struct shell_state *state, int what);
static int shell_library_key(struct shell_state *state, const struct shell_event *event);
static void shell_bookmark_front(struct shell_state *state);
static void shell_library_show(struct shell_program *program, struct shell_state *from, int bookmarks);
static void shell_library_round(struct shell_program *program);
static void shell_library_bookmarks_take(struct shell_program *program, struct shell_library_answer *answer);
static void shell_library_bookmarks_give(struct shell_program *program);
static void shell_library_quit(struct shell_program *program);
static struct shell_state *shell_library_target(struct shell_program *program);
static void shell_library_page(struct shell_program *program, const struct library_act *act);
static void shell_library_other(void *context, struct kl_window *window, const struct kl_window_event *event);
static void shell_library_hide(struct shell_program *program);
static void shell_raise(struct shell_program *program, struct kl_window *source, struct kl_window *target);
static void shell_visit_note(struct shell_tab *tab);
static void shell_visit_title(struct shell_tab *tab, const char *url);
static void shell_window_destroy(struct shell_program *program, struct shell_state *state);
static void shell_program_release(struct shell_program *program);
static struct shell_window *shell_find_window(void *context, struct kl_window *kui);
static struct shell_state *shell_find_number(struct shell_program *program, unsigned number);
static struct shell_state *shell_autopilot_window(struct shell_program *program);
static void shell_autopilot_picture(struct shell_program *program, struct shell_state *state);
static void shell_timeout_min(int *timeout, int due);
static void shell_pump(void *context);
static void shell_open_free(struct shell_open *open);
static void shell_open_keep(struct shell_program *program, struct shell_open *open);
static void shell_closed_keep(struct shell_program *program, const struct shell_tab *tab);
static void shell_closed_open(struct shell_state *state);
static void shell_open_overflow(struct shell_state *state, const char *location);
static void shell_open_rescue(struct shell_state *state);
static char *shell_open_string(const char *string, int *failed);
static void shell_open_pending(struct shell_program *program);
static void shell_open_carry(struct shell_program *program, struct shell_open *open);
static void shell_popup_size(const struct shell_open *open, const struct shell_options *options, uint32_t *width, uint32_t *height);
static uint32_t shell_popup_side(unsigned asked, uint32_t usual, uint32_t least, uint32_t most);
static int shell_typed_location(struct shell_state *state, const char *typed, char **location);
static void shell_open_handed(struct shell_state *state, const char *typed);
static int shell_open_window(void *context, struct browser_view *view, const struct browser_open_request *request);
static int shell_fullscreen(void *context, struct browser_view *view, int on);
static void shell_fullscreen_leave(struct shell_state *state);
static int shell_fullscreen_round(struct shell_state *state, uint64_t now);
static void shell_fullscreen_tell(struct shell_state *state, enum browser_fullscreen told);
static void shell_focus_left(void *context, struct browser_view *view, int backward);
static int shell_location_take(struct shell_state *state);
static int shell_surface_open(struct shell_state *state, const struct shell_options *options);
static VkResult shell_present_retried(struct shell_state *state, struct browser_view *view, int opening);
static int shell_surface_fallback(struct shell_state *state);
static int shell_surface_cpu(struct shell_state *state);
static int shell_window_up(struct shell_state *state, const struct shell_options *options, unsigned present);
static int shell_surface_resize(struct shell_state *state);
static void shell_resize_live(void *data, uint32_t width, uint32_t height);
static int shell_render_up(struct shell_state *state);
static int shell_frames(struct shell_state *state);
static int shell_cpu_frame(struct shell_state *state);
static void shell_frame_line(struct shell_state *state, uint32_t width, uint32_t height, double drawn, unsigned long count, uint64_t time_us);
static void shell_release(struct shell_state *state);
static int shell_resize_view(struct shell_state *state);
static void shell_color_scheme(struct shell_state *state);
static int shell_view_scheme(struct browser_view *view);
static double shell_view_scale(unsigned scale, unsigned zoom);
static void shell_zoom(struct shell_state *state, struct shell_tab *tab, int step);
static void shell_zoom_asked(void *context, struct browser_view *view, int step);
static void shell_screen(struct shell_state *state);
static const char *shell_string(const char *string);
static void shell_title(void *context, struct browser_view *view, const char *title);
static void shell_committed(void *context, struct browser_view *view);
static void shell_load(void *context, struct browser_view *view, enum browser_load_state state, const char *url, int error, const char *reason);
static enum browser_policy shell_link(void *context, struct browser_view *view, const char *href);
static void shell_console(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void shell_wake(void *context);
static void shell_script_error(void *context, struct browser_view *view, int error);
static void shell_field(void *context, struct browser_view *view, int error, const float *caret);
static void shell_authenticate(void *context, struct browser_view *view, const struct browser_authenticator_request *request);
static void shell_choose_file(void *context, struct browser_view *view, const struct browser_file_request *request);
static int shell_clipboard(void *context, struct browser_view *view, const struct browser_clipboard_request *request);
static void shell_clipboard_asked(void *context, int error);
static int shell_resubmit(void *context, struct browser_view *view, uint64_t id);
static void shell_touch_round(struct shell_state *state);
static int shell_wheel(struct shell_state *state, const struct shell_event *event, uint32_t modifiers);
static void shell_wheel_hand(struct shell_state *state);
static void shell_touch_page(struct shell_state *state, const struct shell_touch_page *made);
static int shell_open_failure(struct shell_tab *tab, const char *location, int failure);
static int shell_failure_shown(const struct shell_tab *tab);
static int shell_failure_for(const char *url);
static int shell_failure_page(const char *location, const char *reason, struct shell_text *page);
static int shell_text_append(struct shell_text *text, const char *bytes, size_t length);
static int shell_text_escaped(struct shell_text *text, const char *string);
static int shell_text_percent(struct shell_text *text, const char *bytes, size_t length);

/*
 * Runs the browser in compositor windows until the last is closed: the
 * first window opens the start page, and the windows a page asks for open
 * after it, all in this one loop.
 *
 * Returns the program's exit status.
 */
int
shell_run(
	const struct shell_options *options)
{
	struct shell_program program;
	struct shell_state *first;
	int error;

	/* A window needs a page to show. */
	memset(&program, 0, sizeof(program));
	if (options->start == NULL) {
		fprintf(stderr, "browser: a page to open is needed (a file or a file: URL)\n");
		return 2;
	}
	program.options = *options;

	/* The connection to the compositor: its application names the program's data directory. */
	error = shell_app_open(&program.app, options->display);
	if (error != 0) {
		fprintf(stderr, "browser: cannot open a window: %s\n", wb_os_error_text(errno));
		return 1;
	}

	/* The engine takes the desktop's language, which Accept-Language, navigator and Intl follow; on failure it takes the system's. */
	error = browser_language_set(kl_app_language(program.app));
	if (error != 0)
		fprintf(stderr, "browser: cannot give the engine its language: %s\n", wb_os_error_text(error));

	/* The engine plays the media's sound through the program's output; without one it plays silent. */
	error = browser_audio_set(shell_audio());
	if (error != 0)
		fprintf(stderr, "browser: no sound output: %s\n", wb_os_error_text(error));

	/* The engine's instance, which remembers the cookies and localStorage. */
	program.downloads.poke = shell_wake;
	program.downloads.poke_context = &program;
	error = shell_instance(program.app, &program.downloads, &program.instance);
	if (error != 0) {
		fprintf(stderr, "browser: cannot make the engine's instance: %s\n", wb_os_error_text(error));
		shell_app_close(program.app);
		return 1;
	}

	/* The history of the pages visited, under the application's data directory. */
	shell_library_start(&program);

	/* The words of the question about a page that does not respond, in the desktop's language. */
	shell_prompt_catalogs(kl_app_language(program.app));

	/* The script of input, when asked for; one that cannot be read is said and the program goes on without it. */
	error = shell_autopilot_open(&program.autopilot);
	if (error != 0) {
		printf("ZBROWSER ERROR autopilot error=%d\n", error);
		fflush(stdout);
	}

	/* What the lines say of the pages, settled before any is said: a script's run writes the texts whole. */
	shell_log_open(program.autopilot != NULL);

	/* The first window, with the start page. */
	error = shell_window_create(&program, NULL, &first);
	if (error != 0) {
		shell_program_release(&program);
		return 1;
	}

	/*
	 * The diagnostic clock of the program's thread, when asked for: from the
	 * loop's start, so that it times the waits of the loop that takes the
	 * events (the window's start-up before it, such as the question's fonts,
	 * is not an event's wait).
	 */
	error = shell_latency_start(&program.latency, program.app);
	if (error != 0) {
		printf("ZBROWSER ERROR latency error=%d\n", error);
		fflush(stdout);
	}
	if (program.latency.thread != NULL)
		program.latency_on = 1;

	/* Takes the windows' events and hands them to the views, until the last window closes. */
	shell_loop(&program);

	/* Closes everything. */
	shell_program_release(&program);

	/* Succeeded: the windows were closed. */
	return 0;
}

/*
 * Makes a window with its first tab: the first window of the program (open
 * NULL, on the start page) or one a page asked for (the request's page in
 * it).  The window joins the program's list when it is up; a window that
 * cannot be made leaves nothing behind.  Returns 0 with *made the window,
 * or an error after saying why.
 */
static int
shell_window_create(
	struct shell_program *program,
	struct shell_open *open,
	struct shell_state **made)
{
	struct shell_state *state;
	struct shell_tab *tab;
	const struct shell_options *options;
	struct shell_state *tail;
	struct kl_text *text;
	int status;
	int error;

	/* The window's state, with the number the program counts it by. */
	options = &program->options;
	state = calloc(1U, sizeof(*state));
	if (state == NULL)
		return ENOMEM;
	state->program = program;
	state->id = program->next_id;
	program->next_id++;
	state->stats_due = -1;
	state->bookmarking.bookmarks = &program->bookmarks;
	state->bookmarking.library = program->library;
	state->bookmarking.prompt = &state->prompt;
	state->bookmarking.render = &state->render;
	state->bookmarking.ticket = state->id + 1U;

	/* A popup window is as large as its page asked, within bounds. */
	if (open != NULL && open->popup)
		shell_popup_size(open, options, &state->open_width, &state->open_height);

	/* The drawing thread's lock, which the view's frame_wake takes. */
	error = shell_render_init(&state->render);
	if (error != 0) {
		fprintf(stderr, "browser: cannot start drawing: %s\n", wb_os_error_text(error));
		free(state);
		return error;
	}

	/* The first tab, with its view, which the window shows.  A view just made commits no frame for a while, so no wake is lost before the tab is selected. */
	error = shell_tab_create(state, open, &tab);
	if (error != 0) {
		shell_render_close(&state->render);
		free(state);
		return error;
	}
	shell_tab_select(state, tab);

	/* The window is known to the dispatch from here on, which a failure below ends again. */
	program->building = state;

	/* The pages are shown in the desktop's appearance (prefers-color-scheme). */
	shell_color_scheme(state);

	/* The fingers; without memory for them they do nothing. */
	error = shell_touch_open(&state->touch);
	if (error != 0) {
		printf("ZBROWSER ERROR touch error=%d\n", error);
		fflush(stdout);
	}

	/* A page loaded below may ask for a GPU context before the window has its GPU: it waits a moment for it. */
	if (!options->no_gpu)
		browser_expect_gpu(1);

	/* The first page, asked for before the window opens; one that cannot be opened leaves a page that says why, so the window still opens. */
	error = shell_tab_load(tab, open);
	if (error != 0) {
		browser_expect_gpu(0);
		shell_abandon(state);
		return error;
	}

	/* The window, and the presenter that shows the page in it (the GPU's, or the CPU's). */
	status = shell_surface_open(state, options);
	if (status != 0) {
		browser_expect_gpu(0);
		shell_abandon(state);
		return EIO;
	}

	/* The video under the window, where the compositor can show one and the program was not told not to. */
	if (!options->no_video_layer)
		shell_video_open(&state->video, &state->window, tab->view, state->use_cpu ? NULL : &state->present, &state->render, shell_wake, program);

	/* The page at the window's size, and the drawing thread that draws it. */
	status = shell_resize_view(state);
	if (status == 0)
		status = shell_render_up(state);
	if (status != 0) {
		shell_abandon(state);
		return EIO;
	}

	/* The question about a page that does not respond, in the desktop's language, placed in the window. */
	shell_prompt_open(&state->prompt, options->fonts);
	shell_prompt_resize(&state->prompt, &state->render, state->width, state->height, state->window.scale, shell_clock());

	/* The card of the downloads, written with the question's text. */
	shell_downloads_card_open(&state->card);

	/* The row of tabs, which writes its names with the question's text. */
	text = NULL;
	if (state->prompt.text_open)
		text = &state->prompt.text;

	/* Empty until a second tab comes. */
	shell_tabs_init(&state->row, text);

	/* The bar of bookmarks, showing the program's when it is on. */
	shell_bar_init(&state->bar, text);
	shell_bar_set(&state->bar, &state->program->bookmarks);

	/* The line the tests wait for, and the titlebar's state (the page's own once one is shown; the view tells of a later one). */
	if (state->id == 0U) {
		printf("ZBROWSER READY width=%u height=%u document=%.0f\n", (unsigned)state->width,
		    (unsigned)state->height, browser_view_document_height(tab->view));
	} else {
		printf("ZBROWSER WINDOW ready id=%u width=%u height=%u\n", state->id, (unsigned)state->width, (unsigned)state->height);
	}
	fflush(stdout);
	state->ready = 1;
	if (tab->started) {
		shell_show_state(state);
	} else {
		shell_show_titlebar(state);
	}

	/* The lines of the view's counters, when asked for (the first window's). */
	if (state->id == 0U)
		(void)shell_stats_open(&state->stats);

	/* The window joins the list, after the older ones. */
	program->building = NULL;
	if (program->windows == NULL) {
		program->windows = state;
	} else {
		for (tail = program->windows; tail->next != NULL; tail = tail->next)
			;
		tail->next = state;
	}
	*made = state;

	/* Succeeded: the window is up. */
	return 0;
}

/*
 * Makes a tab of a window with its view, which tells the shell what happens
 * to it: on the start page (open NULL) or for a page's request (the request's
 * window name, sandbox and sessionStorage).  The tab joins the window's
 * list; nothing is loaded in it yet.  Returns 0 with *made the tab, or an
 * error after saying why.
 */
static int
shell_tab_create(
	struct shell_state *state,
	struct shell_open *open,
	struct shell_tab **made)
{
	struct shell_program *program;
	const struct shell_options *options;
	struct shell_tab *tab;
	struct shell_tab **link;
	struct browser_callbacks callbacks;
	struct browser_view_options view_options;
	unsigned keys_offered;
	int error;

	/* The tab's state. */
	program = state->program;
	options = &program->options;
	tab = calloc(1U, sizeof(*tab));
	if (tab == NULL)
		return ENOMEM;
	tab->window = state;
	tab->zoom = SHELL_ZOOM_OWN;

	/* The page it opens on: the start page, or the request's (kept for the page that says why it did not open). */
	tab->start = options->start;
	if (open != NULL) {
		tab->start_copy = strdup(open->url);
		if (tab->start_copy == NULL) {
			free(tab);
			return ENOMEM;
		}
		tab->start = tab->start_copy;
	}
	tab->search = options->search;
	shell_tabs_name(NULL, tab->start, tab->label, sizeof(tab->label));
	tab->page_number = ++program->page_numbers;

	/* The view's callbacks, each told this tab. */
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.title = shell_title;
	callbacks.committed = shell_committed;
	callbacks.load = shell_load;
	callbacks.link = shell_link;
	callbacks.console = shell_console;
	callbacks.script_error = shell_script_error;
	callbacks.image = shell_image;
	callbacks.field = shell_field;
	callbacks.open_window = shell_open_window;
	callbacks.fullscreen = shell_fullscreen;
	callbacks.clipboard = shell_clipboard;
	callbacks.resubmit = shell_resubmit;
	callbacks.focus_left = shell_focus_left;
	callbacks.drag_start = shell_drag_started;
	callbacks.drag_answer = shell_drag_answered;
	callbacks.context_menu = shell_context_menu;
	callbacks.find_ask = shell_find_asked;
	callbacks.close_window = shell_close_window;
	callbacks.find_told = shell_find_result;
	callbacks.zoom = shell_zoom_asked;
	callbacks.library_ask = shell_library_asked;
	callbacks.choose_file = shell_choose_file;
	callbacks.context = tab;

	/* A page sees WebAuthn only where the system has security keys to offer. */
	keys_offered = kl_security_key_capabilities(program->app);
	if ((keys_offered & KL_SECURITY_KEY_AVAILABLE) != 0U)
		callbacks.authenticate = shell_authenticate;

	/* The view as the options describe it. */
	memset(&view_options, 0, sizeof(view_options));
	view_options.version = BROWSER_API_VERSION;
	view_options.fonts = options->fonts;
	view_options.callbacks = &callbacks;
	view_options.stack_base = PORTABLE_FRAME_ADDRESS();
	view_options.width = state->open_width != 0U ? state->open_width : options->width;
	view_options.height = state->open_height != 0U ? state->open_height : options->height;

	/*
	 * Every http and https page is fetched without blocking, the start page
	 * too: its scripts and style sheets are fetched together before it is
	 * parsed, instead of one after the other as the parser comes to them.
	 * One that does not arrive is told by the load callback.
	 */
	view_options.fetch = BROWSER_FETCH_BACKGROUND;
	view_options.wake = shell_wake;
	view_options.wake_context = program;
	view_options.instance = program->instance;
	view_options.threading = BROWSER_THREADING_OWN;
	view_options.frame_wake = shell_frame_wake;
	view_options.frame_wake_context = tab;

	/* What a window a page asked for takes from the request: the name of its window, the sandbox, its number, and the opener's sessionStorage. */
	if (open != NULL) {
		view_options.window_name = open->name;
		view_options.sandbox = open->sandbox;
		view_options.window_number = open->window_number;
		if (open->source != NULL) {
			view_options.session_source = open->source->view;
			view_options.session_origin = open->opener_origin;
		}
	}

	/* The view; its page is asked for by the caller. */
	error = browser_view_create(&view_options, &tab->view);
	if (error != 0) {
		fprintf(stderr, "browser: cannot start the network: %s\n", wb_os_error_text(error));
		free(tab->start_copy);
		free(tab);
		return error;
	}

	/* The view has the request's number now. */
	if (open != NULL)
		open->window_number = 0U;

	/* The window's list, after its older tabs. */
	for (link = &state->tabs; *link != NULL; link = &(*link)->next)
		;

	/* The new tab goes at the list's end. */
	*link = tab;
	state->tab_count++;
	*made = tab;

	/* Succeeded: the tab has its view. */
	return 0;
}

/*
 * Closes a tab.  The order matters, since the view's threads hold the tab as
 * their frame_wake's context: the view is closed first, which waits until
 * those threads are over; only then does what points at the tab forget it,
 * and the tab is freed last.
 */
static void
shell_tab_destroy(
	struct shell_tab *tab)
{
	struct shell_state *state;
	struct shell_open *open;
	struct shell_tab **link;
	struct shell_tab *other;

	/* A drag taken from its page, or over it, is told of it no more; the views are compared before this one is gone. */
	state = tab->window;
	shell_drag_view_gone(&state->drag, tab->view);

	/* The view, with its page, its history, its threads and its network. */
	browser_view_destroy(tab->view);

	/* What the history knew of the tab. */
	free(tab->visit_url);
	free(tab->visit_title);

	/* A menu asked for over it is shown over no other page. */
	if (state->menu_tab == tab) {
		state->menu_asked = 0;
		state->menu_tab = NULL;
	}

	/* The titlebar forgets it: an editing that began on it gives its text to no other tab; what was typed on it goes. */
	shell_titlebar_tab_gone(&state->titlebar, tab);
	shell_typed_drop(&tab->typed);

	/* A request that waits from this tab takes nothing from it (its sessionStorage is not copied) and opens without it. */
	for (open = state->program->opens; open != NULL; open = open->next) {
		if (open->source == tab)
			open->source = NULL;

		/* Its tab goes to the right of the one in front instead. */
		if (open->from == tab)
			open->from = NULL;
	}

	/* The window no longer shows it, and its list forgets it. */
	if (state->switch_next == tab)
		state->switch_next = NULL;

	/* A front tab destroyed with its window shows nothing. */
	if (state->tab == tab)
		shell_tab_select(state, NULL);

	/* Unlinked from the list. */
	for (link = &state->tabs; *link != NULL; link = &(*link)->next) {
		if (*link == tab) {
			*link = tab->next;
			state->tab_count--;
			break;
		}
	}

	/* No tab counts it as the one that asked for it now. */
	for (other = state->tabs; other != NULL; other = other->next) {
		if (other->opener == tab)
			other->opener = NULL;
	}

	/* The page it opened on, the page that said why that did not open, and the location shown last. */
	free(tab->start_copy);
	free(tab->failure_page);
	free(tab->failure_location);
	free(tab->shown);
	free(tab->loading);
	free(tab);
}

/*
 * Makes a tab the one its window shows (NULL for none), on the window's
 * thread: the drawing thread keeps a copy under its lock, which the views'
 * frame_wake compares on their threads.
 */
static void
shell_tab_select(
	struct shell_state *state,
	struct shell_tab *tab)
{
	/* The window's thread's front, and the drawing thread's copy of it. */
	state->tab = tab;
	shell_render_select(&state->render, tab);
	shell_find_select(&state->find, tab != NULL ? &tab->find : NULL);
}

/* Tells whether a tab is the one its window shows (on the window's thread). */
static int
shell_tab_shown(
	const struct shell_tab *tab)
{
	/* Another tab is in front. */
	if (tab->window->tab != tab)
		return 0;

	/* Succeeded: it is the one shown. */
	return 1;
}

/*
 * Asks for the page a tab opens on: the request's, as the view gave it, or
 * (open NULL, or a typed one, whose location is the tab's start) the tab's
 * start page.  One that cannot be opened leaves a page that says why.
 * Returns 0, or an error after saying why.
 */
static int
shell_tab_load(
	struct shell_tab *tab,
	const struct shell_open *open)
{
	struct browser_open_request request;
	char url_room[SHELL_LOG_URL_ROOM];
	const char *start_said;
	int error;

	/* The request's page, as the view gave it, or the start page (a typed location is one). */
	if (open != NULL && !open->typed) {
		memset(&request, 0, sizeof(request));
		request.url = open->url;
		request.name = open->name;
		request.referrer = open->referrer;
		request.opener_origin = open->opener_origin;
		request.method = open->method;
		request.body = open->body;
		request.body_length = open->body_length;
		request.content_type = open->content_type;
		request.sandbox = open->sandbox;
		request.noopener = open->noopener;
		error = browser_view_open(tab->view, &request);
	} else {
		error = browser_view_load(tab->view, tab->start);
	}

	/* Succeeded: the page is asked for. */
	if (error == 0)
		return 0;

	/* The page that says why it did not open. */
	error = shell_open_failure(tab, tab->start, error);
	if (error != 0) {
		start_said = shell_log_origin(url_room, tab->start);
		fprintf(stderr, "browser: cannot open %s: %s\n", start_said, wb_os_error_text(error));
		return error;
	}

	/* Succeeded: the page that says why is asked for. */
	return 0;
}

/*
 * Opens a tab to the right of after (NULL: of the one in front) and shows
 * it, or (a request with background) keeps it behind, after the tabs after
 * asked for behind it before: on a page's request or a typed location, or
 * (open NULL) on the start page.  Returns 0, ENOSPC when the window holds its most tabs already, or
 * an error after saying why.
 */
static int
shell_tab_open(
	struct shell_state *state,
	struct shell_open *open,
	struct shell_tab *after)
{
	struct shell_tab *tab;
	struct shell_tab *left;
	struct shell_tab **link;
	uint32_t top;
	uint32_t row_top;
	int behind;
	int error;

	/* A window holds so many tabs. */
	if (state->tab_count >= SHELL_TABS_MAX)
		return ENOSPC;

	/* The tab, its view hidden until it is shown, so that it commits no frame before. */
	error = shell_tab_create(state, open, &tab);
	if (error != 0)
		return error;

	/* Hidden before it lays out. */
	browser_view_set_visible(tab->view, 0);

	/* Moved from the list's end to the right of the tab that asked, or of the one in front. */
	left = state->tab;
	if (after != NULL)
		left = after;

	/* One asked for behind a page goes after those it asked for behind it before, in the order they were asked. */
	behind = 0;
	if (open != NULL && open->background && after != NULL)
		behind = 1;
	if (behind) {
		while (left->next != NULL && left->next->opener == after)
			left = left->next;
		tab->opener = after;
	}

	/* Where the new one is linked now. */
	for (link = &state->tabs; *link != tab; link = &(*link)->next)
		;

	/* Linked after it. */
	*link = tab->next;
	tab->next = left->next;
	left->next = tab;

	/* Laid out at the window's size below the rows above the page before its page is asked for. */
	top = shell_content_top(state, state->height, &row_top);
	(void)browser_view_resize_scaled(tab->view, state->width, state->height - top,
	    shell_view_scale(state->window.scale, tab->zoom));

	/* Its screen and colors before its page's first script runs. */
	browser_view_set_screen(tab->view, (unsigned)state->window.screen_width, (unsigned)state->window.screen_height);
	(void)shell_view_scheme(tab->view);
	error = shell_tab_load(tab, open);
	if (error != 0) {
		shell_tab_destroy(tab);
		return error;
	}

	/* One asked for behind the page is listed in the row and stays behind; another is shown. */
	if (open != NULL && open->background) {
		shell_row_sync(state);
		shell_row_update(state);
	} else {
		shell_tab_switch(state, tab);
	}

	/* Succeeded: the window holds the new tab. */
	return 0;
}

/* Opens a new tab on the start page (Ctrl+T), with the location's field ready for an address. */
static void
shell_tab_new(
	struct shell_state *state)
{
	int error;

	/* A window holding its most tabs stays as it is. */
	error = shell_tab_open(state, NULL, NULL);
	if (error == ENOSPC)
		return;

	/* Another failure is said and the window stays as it is. */
	if (error != 0) {
		printf("ZBROWSER ERROR tab-new error=%s\n", wb_os_error_text(error));
		fflush(stdout);
		return;
	}

	/* A window that was lost on the way has no field. */
	if (state->window.closed)
		return;

	/* The location's field takes the keys (none without a titlebar). */
	error = shell_titlebar_edit_location(&state->titlebar);
	if (error != 0 && error != ENOTSUP)
		printf("ZBROWSER ERROR location-edit error=%d\n", error);
}

/* Shows the tab a step to the right (1) or to the left (-1) of the front one, going round at the ends. */
static void
shell_tab_cycle(
	struct shell_state *state,
	int step)
{
	struct shell_tab *tab;
	unsigned index;

	/* The place a step away, round the row. */
	index = shell_tab_index(state, state->tab);
	index = (unsigned)((int)index + (int)state->tab_count + step) % state->tab_count;
	tab = shell_tab_at(state, index);
	shell_tab_switch(state, tab);
}

/*
 * Closes a tab: the last one closes the window.  The front one gives its
 * place to the tab on its right, else on its left, and is closed at the
 * switch's end; what the window holds for a view goes with it.  One asked
 * for while the tabs switch is marked, and closed at the switch's end.
 */
static void
shell_tab_close(
	struct shell_state *state,
	struct shell_tab *tab)
{
	struct shell_tab *neighbor;
	unsigned index;

	/* The last tab is the window, which the person asked to close. */
	if (state->tab_count <= 1U) {
		state->window.closed = 1;
		state->window.close_wanted = 1;
		return;
	}

	/* One asked for while the tabs switch waits for the switch's end. */
	if (state->switching) {
		tab->close_asked = 1;
		return;
	}

	/* The front tab's neighbor is shown before it goes (the window always shows a tab): the switch's end closes it. */
	if (tab == state->tab) {
		index = shell_tab_index(state, tab);
		index = shell_tabs_after_close(state->tab_count, index);
		neighbor = shell_tab_at(state, index);
		if (neighbor == NULL)
			return;

		/* Marked before the switch, which keeps the tab from being asked for again. */
		tab->close_asked = 1;
		shell_tab_switch(state, neighbor);
		return;
	}

	/* What the window holds for its view: security keys asked for, pastes under way. */
	shell_keys_drop(&state->keys, tab->view);
	shell_files_drop(&state->files, tab->view);
	shell_clipboard_drop(&state->clipboard, state->window.kui, tab->view);

	/* Its location is kept, to open it again. */
	shell_closed_keep(state->program, tab);

	/* The tab with its view; the row without it, and the page over its rows when it was the last but one. */
	shell_tab_destroy(tab);
	printf("ZBROWSER TAB close index=%u count=%u\n", shell_tab_index(state, state->tab), state->tab_count);
	fflush(stdout);
	shell_row_sync(state);
	shell_row_update(state);
}

/*
 * Brings a tab of the window to the front.  The drawing's stop takes the
 * window's events meanwhile; a switch or a close asked for during one is
 * carried out after it.  A tab to be closed is not switched to by one asked
 * for meanwhile, so that closes within closes nest no deeper than the tabs'
 * count.
 */
static void
shell_tab_switch(
	struct shell_state *state,
	struct shell_tab *tab)
{
	/* One asked for while another runs waits for its end (a tab to be closed stays behind). */
	if (state->switching) {
		if (!tab->close_asked)
			state->switch_next = tab;

		/* The running switch goes on to it. */
		return;
	}

	/* The switch, and any asked for meanwhile (none once the window is lost). */
	state->switching = 1;
	while (tab != NULL && tab != state->tab && !state->window.closed) {
		state->switch_next = NULL;
		shell_tab_leave(state);
		shell_tab_enter(state, tab);
		tab = state->switch_next;
	}

	/* Succeeded: no switch is under way. */
	state->switching = 0;
	state->switch_next = NULL;

	/* The closes asked for meanwhile, now that no tab is leaving or entering. */
	shell_tabs_close_asked(state);
}

/* Closes the tabs marked to be closed, while no switch is under way.  Each is looked for anew: a close changes the list. */
static void
shell_tabs_close_asked(
	struct shell_state *state)
{
	struct shell_tab *closing;

	/* One marked tab after another, until none is left. */
	while (!state->window.closed && !state->switching) {
		for (closing = state->tabs; closing != NULL; closing = closing->next) {
			if (closing->close_asked)
				break;
		}

		/* None is left. */
		if (closing == NULL)
			break;

		/* Its mark is taken before its close, which may mark it again to switch away from it first. */
		closing->close_asked = 0;
		shell_tab_close(state, closing);
	}
}

/* Shows about:blank in the tabs whose only load became a download and which stay. */
static void
shell_tabs_blank_wanted(
	struct shell_state *state)
{
	struct shell_tab *tab;
	int error;

	/* Each tab that waits for it. */
	for (tab = state->tabs; tab != NULL; tab = tab->next) {
		if (!tab->blank_wanted)
			continue;
		tab->blank_wanted = 0;
		error = browser_view_load(tab->view, "about:blank");
		if (error != 0) {
			printf("ZBROWSER ERROR blank-page error=%s\n", wb_os_error_text(error));
			fflush(stdout);
		}
	}
}

/*
 * A tab whose first load became a download shows no page: it goes when the
 * window has another tab, its window goes when the program has another, and
 * else it shows about:blank.  Called from the load callback, which closes
 * nothing itself: the loop does.
 */
static void
shell_download_leave(
	struct shell_state *state,
	struct shell_tab *tab)
{
	struct shell_state *other;

	/* Nothing of it is kept to open again. */
	tab->downloaded = 1;

	/* Another tab of the window takes its place. */
	if (state->tab_count > 1U) {
		tab->close_asked = 1;
		return;
	}

	/* The window goes while another one stays. */
	for (other = state->program->windows; other != NULL; other = other->next) {
		if (other != state && !other->window.closed) {
			state->window.closed = 1;
			return;
		}
	}

	/* The only tab of the only window. */
	tab->blank_wanted = 1;
}

/*
 * Takes the front tab's view out of the window: what is held on its page is
 * let go, the drawing stops, and the view gives back the video, the GPU and
 * the keyboard and is hidden.
 */
static void
shell_tab_leave(
	struct shell_state *state)
{
	struct browser_view *view;

	/* The page's full screen ends with it. */
	view = state->tab->view;
	if (state->fullscreen_told == BROWSER_FULLSCREEN_PAGE || state->fullscreen_asked)
		shell_tab_end_fullscreen(state);

	/* A security key this page asked for is given up: the system's question is over a page no longer shown. */
	shell_keys_abort(&state->keys, view);

	/* So is a file chooser of the page's, which is answered with nothing. */
	shell_files_abort(&state->files, view);

	/* What is about this page: its question, a press that may drag its picture, its held keys, buttons, composed text and fingers, and the field a mail code was asked for. */
	shell_prompt_switch(&state->prompt, &state->render);
	state->drag_armed = 0;
	state->drag_asked = 0;
	shell_page_release(state);
	shell_touch_end(state);
	if (state == state->program->mail_window)
		state->program->mail.asked = 0;

	/* The text input is off, and the texts queued for its field are dropped. */
	kl_window_text_input(state->window.kui, 0);
	shell_window_drop_text(&state->window);

	/* The drawing stops before what it draws with changes; texts that came meanwhile are this page's too. */
	shell_render_stop(&state->render, shell_pump, state->program);
	shell_window_drop_text(&state->window);

	/* The video and the pictures of it the CPU's frames hold, the GPU, the keyboard; then no more frames. */
	shell_render_video_release(&state->render);
	state->window.video = NULL;
	state->render.video = NULL;
	shell_video_close(&state->video);
	browser_view_video_allow(view, 0);
	if (!state->use_cpu)
		shell_present_detach(&state->present, view);

	/* The keyboard goes, and no more frames come; the field's end has nothing to give back to this page. */
	(void)browser_view_focus(view, 0);
	state->location_blurred = 0;
	shell_find_let_go(&state->find);
	state->find_blurred = 0;
	browser_view_set_visible(view, 0);
}

/*
 * Puts a tab's view in the window in the front tab's place (which left):
 * the window's size, screen, colors and full screen, the GPU (or the CPU
 * when the GPU cannot), then visible, with the keyboard, the video, the
 * fingers and the drawing; the title and the titlebar become its.
 */
static void
shell_tab_enter(
	struct shell_state *state,
	struct shell_tab *tab)
{
	struct browser_view *view;
	VkResult result;
	int fell;
	int status;
	int error;

	/* The window shows it; the drawing's state of the frames before is forgotten. */
	view = tab->view;
	shell_tab_select(state, tab);
	state->cpu_waiting = 0;

	/* A question the page before asked while it left goes: it is not about this one. */
	shell_prompt_switch(&state->prompt, &state->render);
	shell_row_sync(state);

	/* The window's size, screen, colors and full screen of now, told even when the tab before had the same; the row with it. */
	status = shell_resize_view(state);
	if (status != 0) {
		state->window.closed = 1;
		return;
	}

	/* The screen, the colors and the full screen. */
	browser_view_set_screen(view, (unsigned)state->window.screen_width, (unsigned)state->window.screen_height);
	(void)shell_view_scheme(view);
	browser_view_set_fullscreen(view, state->fullscreen_told);

	/* The GPU lent to it; one that cannot draw it leaves the window to the CPU. */
	fell = 0;
	if (!state->use_cpu) {
		result = shell_present_retried(state, view, 0);
		if (result != VK_SUCCESS) {
			fprintf(stderr, "browser: cannot draw with the GPU: %s failed (%d): drawing with the CPU\n", state->present.operation,
			    (int)result);
			status = shell_surface_fallback(state);
			if (status != 0) {
				state->window.closed = 1;
				return;
			}

			/* The view draws on the CPU from here. */
			fell = 1;
		}
	}

	/* Visible, it commits a frame at once; then the keyboard, the video, the fingers and the drawing. */
	browser_view_set_visible(view, 1);
	(void)browser_view_focus(view, state->focused);
	if (!state->program->options.no_video_layer)
		shell_video_open(&state->video, &state->window, view, state->use_cpu ? NULL : &state->present, &state->render, shell_wake,
		    state->program);
	shell_touch_start(state);
	status = shell_render_up(state);
	if (status != 0) {
		state->window.closed = 1;
		return;
	}

	/* A window that fell to the CPU on the way is placed again. */
	if (fell) {
		/* The CPU's window may be of another size: the page, the row and the question placed in it. */
		status = shell_resize_view(state);
		if (status != 0) {
			state->window.closed = 1;
			return;
		}

		/* The question placed in it too. */
		shell_prompt_resize(&state->prompt, &state->render, state->width, state->height, state->window.scale, shell_clock());
	}

	/* The text input is asked for anew, and the window's title and the titlebar are this page's. */
	tab->shown_serial = UINT64_MAX;
	tab->text_session = UINT64_MAX;
	tab->text_secret = 0;
	printf("ZBROWSER TAB switch index=%u count=%u\n", shell_tab_index(state, tab), state->tab_count);
	fflush(stdout);
	if (tab->started) {
		shell_show_state(state);
	} else {
		/* A page not committed yet shows the program's name. */
		shell_window_title(&state->window, SHELL_PRODUCT_NAME);
		shell_show_titlebar(state);
	}

	/*
	 * A field still edited holds the text of the tab before: it is edited
	 * anew, which ends the old editing (its text is that tab's) and starts
	 * one with this tab's, shown just above.
	 */
	if (state->titlebar.typing) {
		error = shell_titlebar_edit_location(&state->titlebar);
		if (error != 0 && error != ENOTSUP)
			printf("ZBROWSER ERROR location-edit error=%d\n", error);
	}
}

/* Ends the front page's full screen at once, for its view too: the window goes out unless it was fullscreen before the page asked. */
static void
shell_tab_end_fullscreen(
	struct shell_state *state)
{
	enum browser_fullscreen told;

	/* The window asked out; the round tells the next view when it is out. */
	told = BROWSER_FULLSCREEN_WINDOW;
	if (!state->fullscreen_before) {
		kl_window_set_fullscreen(state->window.kui, 0);
		state->fullscreen_leaving = 1;
		state->fullscreen_deadline = shell_clock() + SHELL_FULLSCREEN_WAIT_MS;
		told = BROWSER_FULLSCREEN_NONE;
	}

	/* Succeeded: nothing is asked of the window for this page any more. */
	state->fullscreen_asked = 0;
	shell_fullscreen_tell(state, told);
}

/*
 * Lets go of what is held on the front page: its keys, the pointer's
 * buttons, the pointer itself, and composed text.  A press under way is
 * given up, not let go: nothing is clicked, and Space presses nothing.
 */
static void
shell_page_release(
	struct shell_state *state)
{
	struct browser_view *view;
	struct shell_key_names names;
	uint32_t modifiers;
	unsigned index;
	int pressing;
	int differs;

	/* The keys held, let go, but Space, whose release would press the button it armed. */
	view = state->tab->view;
	modifiers = shell_key_modifiers(state->window.modifiers);
	pressing = state->held_buttons != 0U;
	for (index = 0U; index < state->held_count; index++) {
		shell_key_names(state->held_keys[index], state->window.modifiers, "", &names);
		differs = strcmp(names.key, " ");
		if (differs == 0) {
			pressing = 1;
			continue;
		}

		/* Its release. */
		(void)browser_view_key(view, names.key, names.code, names.text, 0, 0, modifiers);
	}

	/* A button or Space held is given up with no click. */
	if (pressing)
		(void)browser_view_cancel_press(view);

	/* None is held any more, and the pointer leaves. */
	shell_held_forget(state, SHELL_FORGET_KEYS | SHELL_FORGET_PAGE_BUTTONS);
	(void)browser_view_pointer_leave(view);

	/* The text an input method composes, dropped. */
	if (state->composing)
		(void)browser_view_compose(view, "", -1, -1);

	/* Nothing is composed any more. */
	state->composing = 0;
}

/*
 * Forgets what is kept as held, telling no page: the keys, the page's
 * buttons, the row's and the bar's (with their presses and hovers), and the
 * fingers' places, on them and the page (what: SHELL_FORGET_*).
 */
static void
shell_held_forget(
	struct shell_state *state,
	unsigned what)
{
	/* The keys. */
	if ((what & SHELL_FORGET_KEYS) != 0U)
		state->held_count = 0U;

	/* The buttons held on the page. */
	if ((what & SHELL_FORGET_PAGE_BUTTONS) != 0U)
		state->held_buttons = 0U;

	/* The buttons held on the row, and the row under the pointer. */
	if ((what & SHELL_FORGET_ROW_BUTTONS) != 0U) {
		state->row_buttons = 0U;
		state->bar_buttons = 0U;
		state->pointer_on_row = 0;
		shell_tabs_cancel(&state->row);
		shell_tabs_leave(&state->row);
		shell_bar_cancel(&state->bar);
		shell_bar_leave(&state->bar);
	}

	/* The fingers on the row, and where each went down. */
	if ((what & SHELL_FORGET_FINGERS) != 0U) {
		state->row_finger_count = 0U;
		state->finger_count = 0U;
		shell_tabs_cancel(&state->row);
		shell_bar_cancel(&state->bar);
	}
}

/*
 * Gives the rows above the page for a finger's event: the ones there were as
 * it went down, so that a row that comes or goes meanwhile does not move it.
 */
static uint32_t
shell_finger_top(
	struct shell_state *state,
	const struct shell_touch_event *input)
{
	uint32_t top;
	unsigned place;

	/* Which finger it is, if one kept. */
	for (place = 0U; place < state->finger_count; place++) {
		if (state->finger_ids[place] == input->id)
			break;
	}

	/* A finger down keeps the rows of now (one more than are kept takes them as they are). */
	if (input->type == SHELL_TOUCH_DOWN) {
		if (place == SHELL_TOUCH_FINGERS)
			return state->top;

		/* A new finger takes the next place. */
		if (place == state->finger_count)
			state->finger_count++;

		/* Its rows, as it goes down. */
		state->finger_ids[place] = input->id;
		state->finger_tops[place] = state->top;
		return state->top;
	}

	/* A finger not kept is placed by the rows of now. */
	if (place == state->finger_count)
		return state->top;

	/* Its rows; a lifted one is forgotten. */
	top = state->finger_tops[place];
	if (input->type == SHELL_TOUCH_UP) {
		state->finger_count--;
		state->finger_ids[place] = state->finger_ids[state->finger_count];
		state->finger_tops[place] = state->finger_tops[state->finger_count];
	}

	/* Succeeded: the finger's rows. */
	return top;
}

/* Takes the fingers from the front page (as if the compositor took them) and ends the gestures. */
static void
shell_touch_end(
	struct shell_state *state)
{
	struct shell_touch_event cancel;

	/* The end of every finger, with the events it makes for the page. */
	memset(&cancel, 0, sizeof(cancel));
	cancel.type = SHELL_TOUCH_CANCEL;
	cancel.id = -1;
	cancel.arrival = shell_touch_clock();
	shell_touch_event(&state->touch, &cancel);
	shell_touch_pace_ask(&state->touch_pace);
	shell_touch_round(state);

	/* The gestures and the glide, which are this page's. */
	shell_touch_close(&state->touch);
	memset(&state->touch_pace, 0, sizeof(state->touch_pace));
}

/* Starts the gestures anew for the front page. */
static void
shell_touch_start(
	struct shell_state *state)
{
	int error;

	/* Without memory for them fingers do nothing. */
	error = shell_touch_open(&state->touch);
	if (error != 0) {
		printf("ZBROWSER ERROR touch error=%d\n", error);
		fflush(stdout);
	}

	/* The page's own moves of its scroll are counted from now; the fingers queued, and the places kept, go. */
	state->touch_held = browser_view_scroll_held(state->tab->view);
	state->window.touch_count = 0U;
	shell_held_forget(state, SHELL_FORGET_FINGERS);
}

/* Gives the place of a tab in its window's row, from the left (0 for one not there). */
static unsigned
shell_tab_index(
	const struct shell_state *state,
	const struct shell_tab *tab)
{
	const struct shell_tab *each;
	unsigned index;

	/* Counted along the list. */
	index = 0U;
	for (each = state->tabs; each != NULL; each = each->next) {
		if (each == tab)
			return index;

		/* The next place. */
		index++;
	}

	/* A tab of no window's row. */
	return 0U;
}

/* Gives the tab at a place of the window's row (NULL past the last). */
static struct shell_tab *
shell_tab_at(
	const struct shell_state *state,
	unsigned index)
{
	struct shell_tab *tab;

	/* Walked along the list. */
	for (tab = state->tabs; tab != NULL; tab = tab->next) {
		if (index == 0U)
			return tab;

		/* One place nearer. */
		index--;
	}

	/* No tab there. */
	return NULL;
}

/* Keeps the name the row shows for a tab's page. */
static void
shell_tab_label(
	struct shell_tab *tab,
	const char *title,
	const char *url)
{
	/* The title, the host or the words for a new tab (tabs.c). */
	shell_tabs_name(title, url, tab->label, sizeof(tab->label));
}

/* Gives the row of tabs the window's tabs, their names and the front one. */
static void
shell_row_sync(
	struct shell_state *state)
{
	struct shell_tab *tab;
	unsigned index;
	unsigned front;

	/* How many there are and which is in front. */
	front = shell_tab_index(state, state->tab);
	shell_tabs_set(&state->row, state->tab_count, front);

	/* Each one's name. */
	index = 0U;
	for (tab = state->tabs; tab != NULL; tab = tab->next) {
		shell_tabs_label(&state->row, index, tab->label);
		index++;
	}
}

/*
 * Gives the rows of a frame of a height above the page: the row of tabs (with
 * two tabs or more) and the bar of bookmarks (when it is on) below it, with the
 * row's own in *row_top.  None in a fullscreen window, or where they cannot be
 * drawn (no words for them, or the GPU's images take no copies); those that
 * would leave the page no row go, the bar first.
 */
static uint32_t
shell_content_top(
	struct shell_state *state,
	uint32_t height,
	uint32_t *row_top)
{
	uint32_t row;
	uint32_t bar;
	int fullscreen;

	/* Without words neither is drawn. */
	*row_top = 0U;
	if (state->row.text == NULL)
		return 0U;

	/* A fullscreen window, the page's or the user's, shows the page alone. */
	fullscreen = kl_window_fullscreen(state->window.kui);
	if (fullscreen)
		return 0U;

	/* One tab needs no row; the bar shows when the person turned it on. */
	row = 0U;
	if (state->tab_count >= 2U)
		row = shell_tabs_height(state->window.scale);
	bar = 0U;
	if (state->program->bookmarks.bar)
		bar = shell_bar_height(state->window.scale);
	if (row == 0U && bar == 0U)
		return 0U;

	/* Images that take no copies cannot have them drawn into them: the tabs are switched by the keys, said once. */
	if (!state->use_cpu && !state->row_copy) {
		if (!state->row_said)
			fprintf(stderr, "browser: the rows above the page are not drawn: the swapchain takes no copies (the tabs switch by the keys)\n");

		/* Said. */
		state->row_said = 1;
		return 0U;
	}

	/* Only what leaves the page a row. */
	if (row + bar >= height)
		bar = 0U;
	if (row >= height)
		row = 0U;

	/* Succeeded: the rows they take. */
	*row_top = row;
	return row + bar;
}

/* Lays the page out again when the rows above it changed, and draws them when they did. */
static void
shell_row_update(
	struct shell_state *state)
{
	uint32_t top;
	uint32_t row_top;
	int status;

	/* A window that was lost has no rows. */
	if (state->window.closed)
		return;

	/* The same rows as the page was laid out below: the rows alone, when they changed. */
	top = shell_content_top(state, state->height, &row_top);
	if (top == state->top && row_top == state->row_top) {
		shell_row_draw(state);
		return;
	}

	/* The page at its new size, with the rows. */
	status = shell_resize_view(state);
	if (status != 0)
		state->window.closed = 1;
}

/* Gives the drawing thread the picture of the rows as they are now, or none where none show. */
static void
shell_row_draw(
	struct shell_state *state)
{
	/* No rows: the drawing thread's picture of them goes, once. */
	if (state->top == 0U) {
		if (state->row_sent)
			shell_render_strip(&state->render, NULL, 0U, 0U);

		/* Nothing is shown now. */
		state->row_sent = 0;
		return;
	}

	/* The rows at the window's width and scale. */
	(void)shell_row_prepare(state, state->row_top, state->top);
}

/*
 * Draws the rows above the page at the window's width and scale (none for
 * top 0; the row of tabs takes row_top of them and the bar the rest), and
 * gives the drawing thread their picture when it changed or the thread has
 * none.  Returns the rows to lay the page out below: top, or the rows there
 * were when there was no memory for a picture, so that the page and the input
 * go with what shows.
 */
static uint32_t
shell_row_prepare(
	struct shell_state *state,
	uint32_t row_top,
	uint32_t top)
{
	const uint32_t *row;
	const uint32_t *bar;
	int failed;

	/* Nothing is drawn. */
	if (top == 0U) {
		state->row_top = 0U;
		return 0U;
	}

	/* Other rows than the ones shown: their picture is given anew. */
	if (row_top != state->row_top || top != state->top)
		state->row_sent = 0;

	/* The sizes; a thread with no picture takes them anew. */
	if (row_top != 0U) {
		shell_tabs_resize(&state->row, state->width, state->window.scale);
		if (!state->row_sent)
			shell_tabs_redraw(&state->row);
	}
	if (top != row_top) {
		shell_bar_resize(&state->bar, state->width, state->window.scale);
		if (!state->row_sent)
			shell_bar_redraw(&state->bar);
	}

	/* What changed of them. */
	row = NULL;
	if (row_top != 0U)
		row = shell_tabs_draw(&state->row);
	bar = NULL;
	if (top != row_top)
		bar = shell_bar_draw(&state->bar);

	/* No memory for one: the drawing thread keeps what it has, and both are given anew later. */
	if ((row_top != 0U && row == NULL && state->row.changed) || (top != row_top && bar == NULL && state->bar.changed)) {
		state->row_sent = 0;
		return state->top;
	}

	/* Nothing new to show: the rows asked for. */
	if (row == NULL && bar == NULL) {
		state->row_top = row_top;
		return top;
	}

	/* The new picture, told to the drawing thread. */
	failed = shell_rows_send(state, row_top, top);
	if (failed) {
		state->row_sent = 0;
		return state->top;
	}
	state->row_sent = 1;
	state->row_top = row_top;

	/* Succeeded: the rows show. */
	return top;
}

/* Gives the drawing thread the one picture of the rows: the row's, the bar's, or both one above the other.  Returns nonzero without memory. */
static int
shell_rows_send(
	struct shell_state *state,
	uint32_t row_top,
	uint32_t top)
{
	uint32_t *grown;
	size_t above;
	size_t below;

	/* The bar alone, or the row alone. */
	if (row_top == 0U) {
		shell_render_strip(&state->render, state->bar.pixels, state->bar.width, state->bar.height);
		return 0;
	}
	if (top == row_top) {
		shell_render_strip(&state->render, state->row.pixels, state->row.width, state->row.height);
		return 0;
	}

	/* Room for both. */
	above = (size_t)state->row.width * (size_t)state->row.height;
	below = (size_t)state->bar.width * (size_t)state->bar.height;
	if (above + below > state->strip_count) {
		grown = realloc(state->strip, (above + below) * sizeof(uint32_t));
		if (grown == NULL) {
			printf("ZBROWSER ERROR rows-draw width=%u\n", (unsigned)state->width);
			fflush(stdout);
			return 1;
		}

		/* The larger picture is the window's now. */
		state->strip = grown;
		state->strip_count = above + below;
	}

	/* The row, then the bar below it. */
	memcpy(state->strip, state->row.pixels, above * sizeof(uint32_t));
	memcpy(state->strip + above, state->bar.pixels, below * sizeof(uint32_t));
	shell_render_strip(&state->render, state->strip, state->row.width, state->row.height + state->bar.height);

	/* Succeeded: both are told. */
	return 0;
}

/* Whether a height of the window is on the row of tabs. */
static int
shell_row_at(
	const struct shell_state *state,
	int y)
{
	/* The row lies along the top, when it shows. */
	return state->row_top != 0U && y < (int)state->row_top;
}

/* Whether a height of the window is on the rows above the page: the row of tabs or the bar. */
static int
shell_rows_at(
	const struct shell_state *state,
	int y)
{
	/* They lie along the top, when they show. */
	return state->top != 0U && y < (int)state->top;
}

/* Whether a height of the window is on the bar of bookmarks. */
static int
shell_bar_at(
	const struct shell_state *state,
	int y)
{
	/* The bar lies below the row, when it shows. */
	return state->top > state->row_top && y >= (int)state->row_top && y < (int)state->top;
}

/* Takes a button on the bar: a press there and the release of such a press.  Returns whether the bar took it. */
static int
shell_bar_button(
	struct shell_state *state,
	const struct shell_event *event)
{
	unsigned bit;
	int number;
	int item;
	int behind;
	int acting;
	int on;

	/* A button the DOM numbers; another is left to the page, which ignores it. */
	number = shell_key_button(event->button);
	if (number < 0 || number >= 32)
		return 0;

	/* Its bit among the buttons held on the bar; only the left and the middle choose. */
	bit = 1U << number;
	acting = event->button == SHELL_BUTTON_LEFT || event->button == SHELL_BUTTON_MIDDLE;

	/* A press there, unless a button is held on the page or the row. */
	if (event->pressed) {
		on = shell_bar_at(state, event->y);
		if (!on || state->held_buttons != 0U || state->row_buttons != 0U)
			return 0;

		/* The first button held presses. */
		if (state->bar_buttons == 0U && acting)
			shell_bar_press(&state->bar, event->x, event->y - (int)state->row_top);
		state->bar_buttons |= bit;
		return 1;
	}

	/* The release of such a press. */
	if ((state->bar_buttons & bit) == 0U)
		return 0;
	state->bar_buttons &= ~bit;

	/* What was pressed, when let go on it; the middle button or Ctrl opens behind. */
	if (!acting)
		return 1;
	item = shell_bar_let_go(&state->bar, event->x, event->y - (int)state->row_top);
	behind = event->button == SHELL_BUTTON_MIDDLE || (event->modifiers & SHELL_MOD_CTRL) != 0U;
	if (item != -1)
		shell_bar_act(state, item, behind);

	/* Succeeded: the bar took it. */
	return 1;
}

/* Carries out a choice on the bar: a bookmark opens, and a folder or the mark asks for its menu. */
static void
shell_bar_act(
	struct shell_state *state,
	int item,
	int behind)
{
	const struct bookmark *found;

	/* The mark's menu holds what the bar does not show. */
	if (item == SHELL_BAR_MORE) {
		state->bar_menu_asked = 1;
		state->bar_menu_folder = BOOKMARK_ROOT;
		return;
	}

	/* The item chosen, while it is still there. */
	found = shell_bar_item(&state->bar, item);
	if (found == NULL)
		return;

	/* A folder's menu, or the bookmark's page. */
	if (found->url == NULL) {
		state->bar_menu_asked = 1;
		state->bar_menu_folder = found->id;
		return;
	}
	shell_bar_open(state, found->url, behind);
}

/* Opens a bookmark's page: in the tab in front, or in a new tab behind. */
static void
shell_bar_open(
	struct shell_state *state,
	const char *url,
	int behind)
{
	int error;

	/* In the tab in front. */
	error = 0;
	if (behind)
		error = shell_open_behind(state->program, state, url);
	else
		shell_follow(state, url);
	printf("ZBROWSER BOOKMARKS open behind=%d error=%d\n", behind, error);
	fflush(stdout);
}

/* Shows the menu of the bar asked for, below the item it was asked on. */
static void
shell_bar_menu_ask(
	struct shell_state *state)
{
	const struct bookmark *found;
	struct shell_bar_menu *rows;
	uint32_t folder;
	int item;
	int place;
	int x;
	int y;
	int error;

	/* Nothing was asked for. */
	if (!state->bar_menu_asked)
		return;
	state->bar_menu_asked = 0;

	/* Only while the bar shows, with no card over the page. */
	if (state->prompt.shown || state->top <= state->row_top)
		return;

	/* The folder's place on the bar (the mark's for what it does not show). */
	folder = state->bar_menu_folder;
	item = SHELL_BAR_MORE;
	if (folder != BOOKMARK_ROOT) {
		for (place = 0; place < (int)state->bar.fits; place++) {
			found = shell_bar_item(&state->bar, place);
			if (found != NULL && found->id == folder)
				item = place;
		}
		found = bookmark_find(&state->program->bookmarks, folder);
		if (found == NULL || found->url != NULL)
			return;
	}

	/* Its rows. */
	rows = malloc(sizeof(*rows));
	if (rows == NULL) {
		printf("ZBROWSER ERROR bar-menu error=%d\n", ENOMEM);
		fflush(stdout);
		return;
	}
	if (folder == BOOKMARK_ROOT)
		shell_bar_menu_rest(rows, &state->program->bookmarks, state->bar.fits);
	else
		shell_bar_menu_folder(rows, &state->program->bookmarks, folder);

	/* Below the item, at the bar's foot; the compositor keeps a copy of the rows. */
	x = shell_bar_left(&state->bar, item);
	y = (int)state->top;
	error = shell_menu_bar(&state->menu, rows->rows, rows->count, x, y);
	printf("ZBROWSER BOOKMARKS menu rows=%zu error=%d\n", rows->count, error);
	fflush(stdout);
	free(rows);
}

/* Asks for the bar of bookmarks to show in every window, or to show no more; the answer changes them. */
static void
shell_bar_toggle(
	struct shell_program *program)
{
	struct bookmark_change change;
	int error;

	/* Without a data directory there are no bookmarks to keep it in. */
	if (program->library == NULL)
		return;

	/* The other way from now. */
	memset(&change, 0, sizeof(change));
	change.kind = BOOKMARK_BAR;
	change.bar = !program->bookmarks.bar;
	error = shell_library_change(program->library, &change, 0U);
	if (error != 0) {
		printf("ZBROWSER ERROR bookmarks-bar error=%d\n", error);
		fflush(stdout);
	}
}

/* Takes a button on the row: a press there and the release of such a press.  Returns whether the row took it. */
static int
shell_row_button(
	struct shell_state *state,
	const struct shell_event *event)
{
	unsigned bit;
	unsigned index;
	int number;
	int action;
	int on;

	/* A button the DOM numbers; another is left to the page, which ignores it. */
	number = shell_key_button(event->button);
	if (number < 0 || number >= 32)
		return 0;

	/* Its bit among the buttons held on the row. */
	bit = 1U << number;

	/* A press there, unless a button is held on the page; a release of such a press. */
	if (event->pressed) {
		on = shell_row_at(state, event->y);
		if (!on || state->held_buttons != 0U)
			return 0;

		/* Held on the row. */
		state->row_buttons |= bit;
	} else {
		if ((state->row_buttons & bit) == 0U)
			return 0;

		/* Let go. */
		state->row_buttons &= ~bit;
	}

	/* What the row makes of it. */
	action = shell_tabs_button(&state->row, event->x, event->y, event->button, event->pressed, 1, &index);
	shell_row_act(state, action, index);

	/* Succeeded: the row took it. */
	return 1;
}

/* Takes the pointer's move over the row, or while a press there is held.  Returns whether the row took it. */
static int
shell_row_motion(
	struct shell_state *state,
	const struct shell_event *event)
{
	int on;

	/* A button held on the page keeps the pointer the page's. */
	on = 0;
	if (state->held_buttons == 0U)
		on = state->row_buttons != 0U || state->bar_buttons != 0U || shell_rows_at(state, event->y);

	/* Back on the page: neither the row nor the bar is pointed at any more. */
	if (!on) {
		if (state->pointer_on_row) {
			shell_tabs_leave(&state->row);
			shell_bar_leave(&state->bar);
		}

		/* The move is the page's. */
		state->pointer_on_row = 0;
		return 0;
	}

	/* Onto the row: the page's pointer leaves. */
	if (!state->pointer_on_row) {
		state->pointer_on_row = 1;
		(void)browser_view_pointer_leave(state->tab->view);
	}

	/* The row lights what is under the pointer, or the bar does. */
	on = state->row_buttons != 0U || (state->bar_buttons == 0U && shell_row_at(state, event->y));
	if (on) {
		shell_bar_leave(&state->bar);
		shell_tabs_motion(&state->row, event->x, event->y);
		return 1;
	}
	shell_tabs_leave(&state->row);
	shell_bar_motion(&state->bar, event->x, event->y - (int)state->row_top);
	return 1;
}

/*
 * Takes a finger that went down on the row or the bar, and a touch pad's
 * scrolling with the pointer there (which scrolls nothing): the first such
 * finger presses, and its lift does what it pressed, told in *action and
 * *index (the row's) or *bar_item (the bar's) for the caller to carry out.
 * Returns whether they took the input.
 */
static int
shell_row_finger(
	struct shell_state *state,
	const struct shell_touch_event *input,
	int *action,
	unsigned *index,
	int *bar_item)
{
	unsigned place;
	unsigned pressed_index;
	int on;

	/* A cancel ends the row's fingers, and the page's too. */
	if (input->type == SHELL_TOUCH_CANCEL) {
		state->row_finger_count = 0U;
		shell_tabs_cancel(&state->row);
		shell_bar_cancel(&state->bar);
		return 0;
	}

	/* A touch pad's scrolling is where the pointer is. */
	if (input->type == SHELL_TOUCH_PAD) {
		on = shell_rows_at(state, state->window.pointer_y);
		return on;
	}

	/* Which of the row's fingers it is, if one. */
	for (place = 0U; place < state->row_finger_count; place++) {
		if (state->row_fingers[place] == input->id)
			break;
	}

	/* A finger down on the row is the row's; the first of them presses. */
	if (input->type == SHELL_TOUCH_DOWN) {
		on = shell_rows_at(state, (int)input->y);
		if (!on || state->row_finger_count == SHELL_TOUCH_FINGERS)
			return 0;

		/* Kept as the row's. */
		state->row_fingers[state->row_finger_count] = input->id;
		state->row_finger_count++;
		if (state->row_finger_count == 1U) {
			state->row_finger_x = (int)input->x;
			state->row_finger_y = (int)input->y;
			state->finger_on_bar = shell_bar_at(state, state->row_finger_y);
			if (state->finger_on_bar)
				shell_bar_press(&state->bar, state->row_finger_x, state->row_finger_y - (int)state->row_top);
			else
				(void)shell_tabs_button(&state->row, state->row_finger_x, state->row_finger_y, SHELL_BUTTON_LEFT, 1, 0, &pressed_index);
		}

		/* Succeeded: the finger is the row's. */
		return 1;
	}

	/* Any other finger is the page's. */
	if (place == state->row_finger_count)
		return 0;

	/* The pressing finger's place (its lift comes with none). */
	if (input->type == SHELL_TOUCH_MOTION) {
		if (place == 0U) {
			state->row_finger_x = (int)input->x;
			state->row_finger_y = (int)input->y;
		}

		/* Succeeded: the move is the row's. */
		return 1;
	}

	/* Its lift: the press's end, where it was last. */
	if (place == 0U) {
		if (state->finger_on_bar)
			*bar_item = shell_bar_let_go(&state->bar, state->row_finger_x, state->row_finger_y - (int)state->row_top);
		else
			*action = shell_tabs_button(&state->row, state->row_finger_x, state->row_finger_y, SHELL_BUTTON_LEFT, 0, 0, index);
	}

	/* The finger is gone from the row's. */
	state->row_finger_count--;
	state->row_fingers[place] = state->row_fingers[state->row_finger_count];
	return 1;
}

/* Carries out what a button or a finger on the row asked for. */
static void
shell_row_act(
	struct shell_state *state,
	int action,
	unsigned index)
{
	struct shell_tab *tab;

	/* The "+". */
	if (action == SHELL_TABS_ACTION_NEW) {
		shell_tab_new(state);
		return;
	}

	/* Nothing asked. */
	if (action == SHELL_TABS_ACTION_NONE)
		return;

	/* The tab it names (none when the row names a tab that went). */
	tab = shell_tab_at(state, index);
	if (tab == NULL)
		return;

	/* Shown, or closed. */
	if (action == SHELL_TABS_ACTION_SWITCH)
		shell_tab_switch(state, tab);
	else
		shell_tab_close(state, tab);
}

/*
 * The view's frame_wake, on the view's threads or the window's: the drawing
 * thread draws the frames of the tab shown, and drops another's.  The tab is
 * there until its view's threads are over (shell_tab_destroy).
 */
static void
shell_frame_wake(
	void *context)
{
	struct shell_tab *tab;

	/* The window's drawing thread, which checks the tab under its lock. */
	tab = context;
	shell_render_frame_wake(&tab->window->render, tab);
}

/* Releases a window that was made only in part and is not in the list, and what it was given. */
static void
shell_abandon(
	struct shell_state *state)
{
	struct shell_program *program;

	/* The window's own parts; the dispatch no longer looks for it afterwards. */
	program = state->program;
	if (program->mail_window == state) {
		shell_mail_move(&program->mail, &state->titlebar);
		program->mail_window = NULL;
	}
	shell_release(state);
	program->building = NULL;
	free(state);
}

/*
 * The program's loop: takes the compositor's events for all the windows
 * and gives each its input, until the last window is closed, a window
 * asks the program to end, the script of input asks for it or the
 * connection is lost.
 */
static void
shell_loop(
	struct shell_program *program)
{
	struct shell_state *state;
	struct shell_state *target;
	struct shell_state *first;
	struct shell_state *next;
	struct shell_tab *tab;
	unsigned requests;
	int timeout;
	int due;
	int retry;
	int missed;
	int pending;
	int asked;
	int status;
	int changed;

	while (program->windows != NULL && !program->quitting) {
		retry = 0;
		timeout = -1;

		/* Each window's screen, and its new size: for the drawing thread, and the page laid out again at it. */
		for (state = program->windows; state != NULL; state = state->next) {
			if (state->window.closed)
				continue;
			shell_screen(state);
			if (!state->window.resized)
				continue;
			state->window.resized = 0;
			status = shell_surface_resize(state);
			if (status == 0)
				status = shell_resize_view(state);
			if (status != 0) {
				state->window.closed = 1;
				continue;
			}

			/* The question's card placed in the new size. */
			shell_prompt_resize(&state->prompt, &state->render, state->width, state->height, state->window.scale, shell_clock());
		}

		/* The pages' full screen: what each window was asked, and a window that entered or left on its own, after its new size. */
		for (state = program->windows; state != NULL; state = state->next) {
			if (state->window.closed)
				continue;
			shell_timeout_min(&timeout, shell_fullscreen_round(state, shell_clock()));
		}

		/* The desktop's appearance changed: the pages in the new scheme, and the questions' cards in the new theme. */
		if (program->news.themed) {
			program->news.themed = 0;
			for (state = program->windows; state != NULL; state = state->next) {
				shell_color_scheme(state);
				shell_prompt_redraw(&state->prompt, &state->render, shell_clock());
				shell_downloads_card_redraw(&state->card, &program->downloads, shell_card_text(state), &state->render, shell_clock());
				shell_find_redraw(&state->find);
				shell_tabs_redraw(&state->row);
				shell_bar_redraw(&state->bar);
				shell_row_draw(state);
			}
			if (program->library_window != NULL)
				shell_library_window_mark(program->library_window);
		}

		/* The desktop's language changed: the questions' words in it. */
		if (program->news.languaged) {
			program->news.languaged = 0;
			shell_prompt_catalogs(program->news.language);
			if (program->library_window != NULL)
				shell_library_window_mark(program->library_window);
			for (state = program->windows; state != NULL; state = state->next) {
				shell_prompt_language(&state->prompt, &state->render);
				shell_downloads_card_redraw(&state->card, &program->downloads, shell_card_text(state), &state->render, shell_clock());
				shell_find_redraw(&state->find);
				for (tab = state->tabs; tab != NULL; tab = tab->next)
					shell_tab_label(tab, browser_view_title(tab->view), browser_view_url(tab->view));

				/* The row and the bar with the words of the new language. */
				shell_row_sync(state);
				shell_tabs_redraw(&state->row);
				shell_bar_redraw(&state->bar);
				shell_row_draw(state);
			}
		}

		/* The frames the drawing threads drew: shown (the CPU's way) and told (FRAME); a frame a window cannot take yet is shown again soon. */
		for (state = program->windows; state != NULL; state = state->next) {
			if (state->window.closed)
				continue;
			status = shell_frames(state);
			if (status == 1)
				state->window.closed = 1;
			if (status == 2)
				retry = 1;

			/* The fingers' next round: at once when a frame waits for its scroll. */
			asked = shell_render_scroll_asked(&state->render);
			if (asked)
				shell_touch_pace_ask(&state->touch_pace);

			/* The time left to it. */
			due = shell_touch_pace_wait(&state->touch_pace, shell_touch_clock());
			shell_timeout_min(&timeout, due);
		}

		/* The end of a code's offer. */
		shell_timeout_min(&timeout, shell_mail_timeout(&program->mail, shell_clock()));

		/* The script of input: what is due now, and when it looks again. */
		if (program->autopilot != NULL) {
			target = shell_autopilot_window(program);
			if (target != NULL && !target->window.closed) {
				due = shell_autopilot_round(program->autopilot, &target->window, target->tab->view, kl_clock_us(), program->next_id, &requests);

				/* The picture of the window the script asked for. */
				if ((requests & SHELL_AUTOPILOT_SHOT) != 0U)
					shell_autopilot_picture(program, target);

				/* A STATS line the script asked for (the first window's), the end of the window it asked for, and the end of the program. */
				if ((requests & SHELL_AUTOPILOT_STATS) != 0U) {
					first = shell_find_number(program, 0U);
					if (first != NULL)
						shell_stats_line(&first->stats, first->tab->view, &first->render, "");
				}
				if ((requests & SHELL_AUTOPILOT_CLOSE) != 0U && target->id == shell_autopilot_target(program->autopilot))
					target->window.closed = 1;
				if ((requests & SHELL_AUTOPILOT_QUIT) != 0U)
					break;
				shell_timeout_min(&timeout, due);
			}
		}

		/* The pages' running tasks, looked at for the question about a page that does not respond (after every input this round gave the views, the script's too, so that none waits unseen), and the time left to the next line of the counters. */
		pending = 0;
		for (state = program->windows; state != NULL; state = state->next) {
			if (state->window.closed)
				continue;

			/* Its question's and counters' times, and whether input waits. */
			shell_timeout_min(&timeout, shell_prompt_round(&state->prompt, state->tab->view, &state->render, shell_clock()));

			/* How to leave the page's full screen, told as it begins, under the question's card when that shows. */
			shell_timeout_min(&timeout, shell_notice_round(&state->notice, state->prompt.text_open ? &state->prompt.text : NULL,
			    state->tab->view, &state->render, state->fullscreen_told == BROWSER_FULLSCREEN_PAGE && !state->fullscreen_leaving,
			    state->prompt.shown, state->touched, state->width, state->window.scale, shell_clock()));

			/* The bar that looks for words in the page. */
			shell_timeout_min(&timeout, shell_find_state(state));

			/* The card of the downloads, under both. */
			shell_timeout_min(&timeout, shell_downloads_card_look(state));
			shell_timeout_min(&timeout, state->stats_due);
			if (shell_window_pending(&state->window))
				pending = 1;
		}

		/* A frame that waits for a window is tried again after a short wait. */
		if (retry && (timeout < 0 || timeout > SHELL_RETRY_MS))
			timeout = SHELL_RETRY_MS;

		/* A wake that could not be posted is not waited for, nor is input already queued. */
		missed = portable_atomic_exchange(&program->wake_missed, 0, PORTABLE_ACQ_REL);
		if (missed || pending)
			timeout = 0;

		/* The library's window draws when it has something to show. */
		if (program->library_window != NULL)
			shell_timeout_min(&timeout, shell_library_window_wait(program->library_window));

		/* The wait. */
		status = shell_app_dispatch(program->app, timeout, shell_find_window, shell_library_other, program,
		    program->latency_on ? &program->latency : NULL, &program->news);
		if (status != 0) {
			fprintf(stderr, "browser: the connection to the compositor was lost\n");
			break;
		}

		/* What each window's input, titlebar, fingers and view have to tell. */
		for (state = program->windows; state != NULL; state = state->next)
			shell_window_after(state);

		/* The library's answers and what was done in its window. */
		shell_library_round(program);

		/* The downloads the engine told of, and Downloads in the titlebar of each window once there is one. */
		(void)shell_downloads_round(&program->downloads);
		shell_downloads_offer(program);
		shell_downloads_announce(program);

		/* A sign-in code that came by mail, offered or typed (the titlebar declared again shows the state again). */
		if (program->mail_window != NULL && !program->mail_window->window.closed) {
			changed = shell_mail_round(&program->mail, program->mail_window->tab->view, &program->mail_window->titlebar, shell_clock());
			if (changed)
				shell_show_state(program->mail_window);
		}

		/* What pages and later starts asked to open is opened now that no list is walked (a tab of the asking window, or a window of its own), and the closed windows are taken down. */
		shell_open_pending(program);

		/* The tabs whose pages asked to be closed go, after what they asked to open before. */
		shell_pages_close(program);

		/* The last window the person closed stays for the question while downloads still go. */
		shell_close_ask(program);
		for (state = program->windows; state != NULL; state = next) {
			next = state->next;
			if (state->window.closed)
				shell_window_destroy(program, state);
		}

		/* A later start's URL a window taken down still held opens in a window of its own, even when it was the last one. */
		shell_open_pending(program);
	}
}

/* Gives one window what arrived for it since the last wait: its inputs, the titlebar's, the fingers', then what the view published. */
static void
shell_window_after(
	struct shell_state *state)
{
	struct shell_event event;
	struct shell_titlebar_event titlebar_event;
	struct shell_tab *tab;
	uint64_t serial;
	uint32_t item;
	int fullscreen;
	int taken;

	/*
	 * What the location's field did comes first: an input of the page's (a
	 * press on another tab, say) changes the tab in front, and the field's
	 * text belongs to the tab it was typed on.
	 */
	while (!state->window.closed) {
		taken = shell_titlebar_take_field(&state->titlebar, &titlebar_event);
		if (!taken)
			break;
		shell_titlebar_input(state, &titlebar_event);
		free(titlebar_event.text);
	}

	/* Hands the view the inputs that arrived (none more once the window is lost). */
	while (!state->window.closed) {
		taken = shell_window_take(&state->window, &event);
		if (!taken)
			break;
		shell_input(state, &event);
	}

	/* And what was done with the titlebar. */
	while (!state->window.closed) {
		taken = shell_titlebar_take(&state->titlebar, &titlebar_event);
		if (!taken)
			break;
		shell_titlebar_input(state, &titlebar_event);
		free(titlebar_event.text);
	}

	/* And what was chosen in the menu. */
	while (!state->window.closed) {
		taken = shell_menu_take(&state->menu, &item);
		if (!taken)
			break;
		shell_menu_input(state, item);
	}

	/* A window that could not be made again is taken down by the loop. */
	if (state->window.closed)
		return;

	/* The menu's checks of Full Screen and of the bar follow the window and the bookmarks. */
	fullscreen = kl_window_fullscreen(state->window.kui);
	shell_menu_refresh(&state->menu, fullscreen, state->program->bookmarks.bar);

	/* The fingers: the scroll they move and the clicks they make (which may switch or close tabs). */
	shell_touch_round(state);
	if (state->window.closed)
		return;

	/* What the views published since: their state and their callbacks (which change no list of tabs); then how far the front load has come, in the location's box. */
	for (tab = state->tabs; tab != NULL; tab = tab->next)
		browser_view_process(tab->view);

	/* What the tabs visit, those behind the front one too, goes into the history. */
	for (tab = state->tabs; tab != NULL; tab = tab->next)
		shell_visit_note(tab);

	/* The menu over the page a view asked for in that, or the bar's. */
	shell_menu_ask(state);
	shell_bar_menu_ask(state);

	/* The row as the tabs now stand. */
	shell_row_sync(state);
	shell_row_update(state);
	shell_titlebar_progress(&state->titlebar, browser_view_load_progress(state->tab->view));

	/* What the security keys asked for by the page's requests have to tell, and the end of one. */
	shell_keys_round(&state->keys);

	/* The file a chooser chose, or none, to the page that asked. */
	shell_files_round(&state->files);

	/* The marks the page reached and the counters' line, when asked for (and when the next line is due). */
	state->stats_due = shell_stats_round(&state->stats, &state->tab->marks, state->tab->view, &state->render, kl_clock_us());

	/* The window's text input follows the page's state: on while the page's focus takes an input method's text. */
	serial = browser_view_snapshot_serial(state->tab->view);
	if (serial != state->tab->shown_serial) {
		state->tab->shown_serial = serial;

		/* The view's answer for a gesture the fingers wait on may be in what was just shown: the fingers' next round reads it at once. */
		if (shell_touch_asking(&state->touch) != 0U)
			shell_touch_pace_ask(&state->touch_pace);
		shell_text_input(state);
		if (state->ready && state->tab->started) {
			shell_show_url(state, 1);
			shell_follow_history(state);
		}
	}

	/* What the keys type into the text input, which the view shows at its caret (read once the text input is on or off). */
	shell_text_mode(state);

	/* The tabs a download left without a page. */
	shell_tabs_close_asked(state);
	shell_tabs_blank_wanted(state);
}

/* Puts Downloads in the titlebar of each window that lacks it, once there is a download. */
static void
shell_downloads_offer(
	struct shell_program *program)
{
	struct shell_state *state;
	int error;

	/* Nothing was downloaded yet. */
	if (program->downloads.count == 0U)
		return;

	/* Each window but one whose location is being typed, which is tried again later. */
	for (state = program->windows; state != NULL; state = state->next) {
		if (state->window.closed || state->titlebar.typing || state->titlebar.downloads)
			continue;
		error = shell_titlebar_offer_downloads(&state->titlebar);
		if (error != 0)
			continue;

		/* The controls declared again show the page's state again. */
		if (state->tab->started) {
			shell_show_state(state);
		} else {
			shell_show_titlebar(state);
		}
	}
}

/*
 * Gives the card of one window the news of downloads that began or ended:
 * the window with the keyboard, else the first.  News without a window waits.
 */
static void
shell_downloads_announce(
	struct shell_program *program)
{
	struct shell_state *state;
	struct shell_state *target;

	/* Nothing to tell. */
	if (!program->downloads.started && !program->downloads.finished)
		return;

	/* The window that has the keyboard, else the first. */
	target = NULL;
	for (state = program->windows; state != NULL; state = state->next) {
		if (state->window.closed)
			continue;
		if (target == NULL || state->focused)
			target = state;
		if (state->focused)
			break;
	}
	if (target == NULL)
		return;

	/* Its card hears it at its next look. */
	if (program->downloads.started)
		target->card.started = 1;
	if (program->downloads.finished)
		target->card.finished = 1;
	program->downloads.started = 0;
	program->downloads.finished = 0;
}

/*
 * Looks at a window's card of the downloads: kept away by the page's full
 * screen, giving way to the question's card and the notice, and its request
 * for the folder done.  Returns in how many milliseconds to look again (-1:
 * no need).
 */
static int
shell_downloads_card_look(
	struct shell_state *state)
{
	enum shell_downloads_block block;
	int timeout;

	/* What keeps it away. */
	block = SHELL_DOWNLOADS_FREE;
	if (state->fullscreen_told == BROWSER_FULLSCREEN_PAGE)
		block = SHELL_DOWNLOADS_FULLSCREEN;
	if (state->prompt.shown || state->notice.rule.showing)
		block = SHELL_DOWNLOADS_COVERED;

	/* The card. */
	timeout = shell_downloads_card_round(&state->card, &state->program->downloads, shell_card_text(state), &state->render, block,
	    state->width, state->height, state->top, state->window.scale, shell_clock());

	/* The folder, which it was asked for. */
	if (state->card.files_wanted) {
		state->card.files_wanted = 0;
		shell_downloads_open_folder(state);
	}

	/* Succeeded: when to look again. */
	return timeout;
}

/* Gives the text the window's cards are written with (NULL: none could be opened). */
static struct kl_text *
shell_card_text(
	struct shell_state *state)
{
	/* The question's. */
	if (!state->prompt.text_open)
		return NULL;

	/* Succeeded: the text. */
	return &state->prompt.text;
}

/* Shows the folder of the downloads in Files. */
static void
shell_downloads_open_folder(
	struct shell_state *state)
{
	int error;

	/* The folder shown, or why not. */
	error = shell_downloads_show(&state->program->downloads, state->program->app, state->window.kui);
	printf("ZBROWSER DOWNLOADS show error=%d\n", error);
	fflush(stdout);
}

/*
 * Asks in a window whether to end with downloads still going.  Returns 1
 * when the question shows (the program goes on until it is answered), 0
 * when there is nothing to ask or it cannot be asked.
 */
static int
shell_quit_ask(
	struct shell_program *program,
	struct shell_state *state)
{
	int error;

	/* The downloads as they are now. */
	(void)shell_downloads_round(&program->downloads);
	if (program->downloads.going == 0U)
		return 0;

	/* The question, in the window it is asked from. */
	error = shell_prompt_quit(&state->prompt, &state->render, &program->quitting, shell_clock());
	if (error != 0)
		return 0;

	/* Succeeded: asked. */
	return 1;
}

/*
 * Closes the tabs whose pages asked for it, as the person closing them would:
 * the front one shows a neighbor first, and the last one closes its window.
 */
static void
shell_pages_close(
	struct shell_program *program)
{
	struct shell_state *state;
	struct shell_tab *tab;

	/* A program that is ending closes all anyway. */
	if (program->quitting)
		return;

	/* Each window's marked tabs, one at a time, each looked for anew since a close changes the list. */
	for (state = program->windows; state != NULL; state = state->next) {
		while (!state->window.closed) {
			for (tab = state->tabs; tab != NULL; tab = tab->next) {
				if (tab->page_close)
					break;
			}

			/* None is left in this window. */
			if (tab == NULL)
				break;

			/* The mark is taken before the close, which may only be promised while the tabs switch. */
			tab->page_close = 0;
			shell_tab_close(state, tab);
		}
	}
}

/* Keeps the last window the person closed open, while downloads still go, and asks there whether to quit. */
static void
shell_close_ask(
	struct shell_program *program)
{
	struct shell_state *state;
	struct shell_state *asked;
	int shown;

	/* Only when every window goes, one of them because the person closed it. */
	asked = NULL;
	for (state = program->windows; state != NULL; state = state->next) {
		if (!state->window.closed)
			return;
		if (state->window.close_wanted)
			asked = state;
	}

	/* A program that is already quitting asks nothing. */
	if (asked == NULL || program->quitting)
		return;

	/* The question in that window, which stays for it. */
	shown = shell_quit_ask(program, asked);
	if (!shown)
		return;
	asked->window.closed = 0;
	asked->window.close_wanted = 0;
}

/* Takes a closed window down: the offer of codes moves to another, the drawing thread stops, the window and its view go, and the list forgets it. */
static void
shell_window_destroy(
	struct shell_program *program,
	struct shell_state *state)
{
	struct shell_state *other;
	struct shell_state **link;
	unsigned number;

	/* The codes of mail are offered in another window's titlebar from now on. */
	if (state == program->mail_window) {
		shell_mail_move(&program->mail, &state->titlebar);
		program->mail_window = NULL;
		for (other = program->windows; other != NULL; other = other->next) {
			if (other != state) {
				program->mail_window = other;
				break;
			}
		}
	}

	/* The last line of the counters, when asked for, before anything is closed. */
	if (state->stats.on)
		shell_stats_line(&state->stats, state->tab->view, &state->render, "final");

	/* The library no longer opens pages in this window. */
	if (program->library_from == state)
		program->library_from = NULL;

	/* The window's own parts, which the dispatch still delivers to while the drawing thread stops. */
	shell_release(state);

	/* The list forgets it. */
	for (link = &program->windows; *link != NULL; link = &(*link)->next) {
		if (*link == state) {
			*link = state->next;
			break;
		}
	}
	number = state->id;
	free(state);
	printf("ZBROWSER WINDOW close id=%u\n", number);
	fflush(stdout);
}

/* Opens the history of the pages visited; without a data directory nothing is recorded. */
static void
shell_library_start(
	struct shell_program *program)
{
	char directory[SHELL_DIRECTORY_MAX];
	int error;

	/* The application's data directory, which the engine's storage is in too. */
	error = kl_app_storage_directory(program->app, directory, sizeof(directory));
	if (error != 0) {
		fprintf(stderr, "browser: no data directory: the history is not kept\n");
		return;
	}

	/* The thread's library, which wakes the loop when it has answers. */
	error = shell_library_open(&program->library, directory, shell_wake, program);
	if (error != 0) {
		fprintf(stderr, "browser: cannot keep the history: %s\n", wb_os_error_text(error));
		return;
	}

	/* The bookmarks are read at once, without the first window waiting for them. */
	error = shell_library_bookmarks(program->library);
	if (error != 0)
		program->bookmarks_error = error;
}

/* The view's callback: the person asks for the history or the bookmarks, or to bookmark the page, with a key. */
static void
shell_library_asked(
	void *context,
	struct browser_view *view,
	int what)
{
	struct shell_tab *tab;

	/* What the key asked for, in the view's window. */
	UNUSED_PARAMETER(view);
	tab = context;
	shell_library_do(tab->window, what);
}

/* Shows the history or the bookmarks, bookmarks the page in front, or shows or hides the bar (what: BROWSER_LIBRARY_*). */
static void
shell_library_do(
	struct shell_state *state,
	int what)
{
	/* Each to its doing. */
	if (what == BROWSER_LIBRARY_ADD)
		shell_bookmark_front(state);
	if (what == BROWSER_LIBRARY_HISTORY)
		shell_library_show(state->program, state, 0);
	if (what == BROWSER_LIBRARY_BOOKMARKS)
		shell_library_show(state->program, state, 1);
	if (what == BROWSER_LIBRARY_BAR)
		shell_bar_toggle(state->program);
}

/*
 * Takes the library's keys while the find bar has the keyboard, so that they
 * do there what they do on a page: Ctrl+H, Ctrl+D, Ctrl+Shift+O and
 * Ctrl+Shift+B.  Returns whether the key is one of them.
 */
static int
shell_library_key(
	struct shell_state *state,
	const struct shell_event *event)
{
	int shift;
	int what;

	/* Control, with neither Alt nor Meta. */
	if ((event->modifiers & SHELL_MOD_CTRL) == 0U || (event->modifiers & (SHELL_MOD_ALT | SHELL_MOD_META)) != 0U)
		return 0;
	shift = (event->modifiers & SHELL_MOD_SHIFT) != 0U;

	/* Which of them. */
	if (event->key == SHELL_KEY_H && !shift)
		what = BROWSER_LIBRARY_HISTORY;
	else if (event->key == SHELL_KEY_D && !shift)
		what = BROWSER_LIBRARY_ADD;
	else if (event->key == SHELL_KEY_O && shift)
		what = BROWSER_LIBRARY_BOOKMARKS;
	else if (event->key == SHELL_KEY_B && shift)
		what = BROWSER_LIBRARY_BAR;
	else
		return 0;

	/* Done once for one press. */
	if (event->pressed && !event->repeat)
		shell_library_do(state, what);

	/* Succeeded: the key is the shell's. */
	return 1;
}

/* Bookmarks the page the window shows (a page that says why it could not be opened is none). */
static void
shell_bookmark_front(
	struct shell_state *state)
{
	struct shell_tab *tab;
	const char *url;
	const char *title;
	uint64_t now_ms;
	int failed;

	/* The page shown now, not one still loading. */
	tab = state->tab;
	url = NULL;
	failed = shell_failure_shown(tab);
	if (!failed)
		url = browser_view_url(tab->view);
	title = browser_view_title(tab->view);
	now_ms = shell_clock();
	shell_bookmark_add(&state->bookmarking, url, title, now_ms);
}

/* Opens the library's window on the history or the bookmarks for a browser window, or brings the open one to the front and reads again. */
static void
shell_library_show(
	struct shell_program *program,
	struct shell_state *from,
	int bookmarks)
{
	unsigned present;
	int error;

	/* Its pages open in this window from now on. */
	program->library_from = from;

	/* One window: the open one comes to the front. */
	if (program->library_window != NULL) {
		shell_library_window_place(program->library_window, bookmarks);
		shell_library_window_reload(program->library_window);
		shell_raise(program, from->window.kui, shell_library_window_kui(program->library_window));
		printf("ZBROWSER LIBRARY shown\n");
		fflush(stdout);
		return;
	}

	/* A new one, shown as the pages are. */
	present = KL_PRESENT_VULKAN;
	if (program->options.no_gpu)
		present = KL_PRESENT_SHM;
	error = shell_library_window_open(&program->library_window, program->app, program->library, program->options.fonts, present);
	if (error != 0) {
		printf("ZBROWSER ERROR library-window error=%d\n", error);
		fflush(stdout);
		return;
	}

	/* The bookmarks as they are now, and the place asked for. */
	shell_library_bookmarks_give(program);
	shell_library_window_place(program->library_window, bookmarks);
	printf("ZBROWSER LIBRARY shown\n");
	fflush(stdout);
}

/* Takes the library thread's answers and carries out what the library's window says. */
static void
shell_library_round(
	struct shell_program *program)
{
	struct shell_library_answer answer;
	struct shell_state *asker;
	struct library_act act;
	uint64_t now_ms;
	int taken;
	int quit;
	int closed;

	/* The bookmarks are kept here; the history goes to the window, and without one is done with. */
	for (;;) {
		taken = shell_library_take(program->library, &answer);
		if (!taken)
			break;
		if (answer.kind == SHELL_LIBRARY_BOOKMARKS) {
			shell_library_bookmarks_take(program, &answer);

			/* The window that asked for the change says it, while it is still there: the library's, or a browser window. */
			asker = NULL;
			if ((answer.ticket & SHELL_LIBRARY_TICKET) != 0U) {
				if (program->library_window != NULL)
					shell_library_window_answer(program->library_window, &answer);
			} else if (answer.ticket != 0U) {
				asker = shell_find_number(program, answer.ticket - 1U);
			}
			if (asker != NULL) {
				now_ms = shell_clock();
				shell_bookmark_added(&asker->bookmarking, answer.error, answer.made, now_ms);
			}
		} else if (program->library_window != NULL) {
			shell_library_window_answer(program->library_window, &answer);
		}
		history_release(&answer.list);
		bookmark_release(&answer.bookmarks);
	}
	if (program->library_window == NULL)
		return;

	/* Ctrl+Q ends the program, as in a browser window. */
	quit = shell_library_window_quit(program->library_window);
	if (quit)
		shell_library_quit(program);

	/* The window's frame, and the page it chose. */
	closed = shell_library_window_round(program->library_window, &act);
	if (closed) {
		shell_library_hide(program);
		return;
	}
	if (act.kind == LIBRARY_ACT_ERASE) {
		shell_closed_forget(program, &act.erase);
		return;
	}
	if (act.kind != LIBRARY_ACT_NONE)
		shell_library_page(program, &act);
}

/* Takes the bookmarks of a read or a change in place of the old ones; a failed one leaves them as they were. */
static void
shell_library_bookmarks_take(
	struct shell_program *program,
	struct shell_library_answer *answer)
{
	struct shell_state *state;

	/* The new list is the program's; a change that failed leaves the error of the read as it was. */
	if (answer->error == 0) {
		bookmark_release(&program->bookmarks);
		program->bookmarks = answer->bookmarks;
		memset(&answer->bookmarks, 0, sizeof(answer->bookmarks));
		program->bookmarks_read = 1;
		program->bookmarks_error = 0;
	} else if (!answer->changed) {
		program->bookmarks_error = answer->error;
	}
	printf("ZBROWSER LIBRARY bookmarks count=%zu error=%d\n", program->bookmarks.count, answer->error);
	fflush(stdout);

	/* The open window shows them. */
	shell_library_bookmarks_give(program);

	/* Every window's bar shows them, and comes or goes with its setting. */
	if (answer->error != 0)
		return;
	for (state = program->windows; state != NULL; state = state->next) {
		shell_bar_set(&state->bar, &program->bookmarks);
		shell_row_update(state);
	}
}

/* Gives the library's window the bookmarks, or none while they are not read. */
static void
shell_library_bookmarks_give(
	struct shell_program *program)
{
	const struct bookmark_list *bookmarks;

	/* Nothing to give them to. */
	if (program->library_window == NULL)
		return;

	/* A list not read yet is none. */
	bookmarks = NULL;
	if (program->bookmarks_read)
		bookmarks = &program->bookmarks;
	shell_library_window_bookmarks(program->library_window, bookmarks, program->bookmarks_error);
}

/* Ends the program from the library's window, asking first in a browser window when downloads still go. */
static void
shell_library_quit(
	struct shell_program *program)
{
	struct shell_state *state;
	int asked;

	/* Where the question shows. */
	state = shell_library_target(program);
	if (state == NULL) {
		program->quitting = 1;
		return;
	}

	/* The question, or the end. */
	asked = shell_quit_ask(program, state);
	if (!asked) {
		program->quitting = 1;
		return;
	}

	/* The question's window comes forward, so that it is seen. */
	shell_raise(program, shell_library_window_kui(program->library_window), state->window.kui);
}

/* Gives the browser window the library's pages open in: the one that asked last, else the oldest (NULL with none). */
static struct shell_state *
shell_library_target(
	struct shell_program *program)
{
	struct shell_state *state;

	/* The one that asked, while it lasts. */
	state = program->library_from;
	if (state != NULL && !state->window.closed)
		return state;

	/* Else the first still open. */
	for (state = program->windows; state != NULL; state = state->next) {
		if (!state->window.closed)
			return state;
	}
	return NULL;
}

/* Opens a page chosen in the library: in the tab in front, the window brought forward, or in a new tab behind. */
static void
shell_library_page(
	struct shell_program *program,
	const struct library_act *act)
{
	struct shell_state *state;
	int behind;
	int error;

	/* A window to open it in. */
	state = shell_library_target(program);
	if (state == NULL)
		return;
	behind = 0;
	if (act->kind == LIBRARY_ACT_OPEN_BEHIND)
		behind = 1;

	/* In the tab in front. */
	if (!behind) {
		shell_follow(state, act->url);
		shell_raise(program, shell_library_window_kui(program->library_window), state->window.kui);
		printf("ZBROWSER LIBRARY open behind=0\n");
		fflush(stdout);
		return;
	}

	/* A new tab behind. */
	error = shell_open_behind(program, state, act->url);
	if (error != 0)
		return;
	printf("ZBROWSER LIBRARY open behind=1\n");
	fflush(stdout);
}

/* Asks for a page in a new tab behind the one in front, carried out by the loop as a link's is.  Returns 0 or ENOMEM. */
static int
shell_open_behind(
	struct shell_program *program,
	struct shell_state *state,
	const char *url)
{
	struct shell_open *open;
	int failed;

	/* The request, with a copy of the URL. */
	failed = 0;
	open = calloc(1U, sizeof(*open));
	if (open != NULL)
		open->url = shell_open_string(url, &failed);
	if (open == NULL || open->url == NULL) {
		shell_open_free(open);
		printf("ZBROWSER ERROR tab-open error=%s\n", wb_os_error_text(ENOMEM));
		fflush(stdout);
		return ENOMEM;
	}
	open->typed = 1;
	open->from_window = state;
	open->from = state->tab;
	open->background = 1;
	shell_open_keep(program, open);

	/* Succeeded: the loop makes the tab. */
	return 0;
}

/* The dispatch's way to the library's window, which is not in the windows' list. */
static void
shell_library_other(
	void *context,
	struct kl_window *window,
	const struct kl_window_event *event)
{
	struct shell_program *program;
	struct kl_window *library;

	/* Only its input. */
	program = context;
	if (program->library_window == NULL)
		return;
	library = shell_library_window_kui(program->library_window);
	if (library == window)
		shell_library_window_event(program->library_window, event);
}

/* Closes the library's window, if it is open. */
static void
shell_library_hide(
	struct shell_program *program)
{
	if (program->library_window == NULL)
		return;
	shell_library_window_close(program->library_window);
	program->library_window = NULL;
	printf("ZBROWSER LIBRARY hidden\n");
	fflush(stdout);
}

/* Brings a window of the program to the front, as the person asked from another of its windows; a compositor without activation leaves it. */
static void
shell_raise(
	struct shell_program *program,
	struct kl_window *source,
	struct kl_window *target)
{
	struct wl_display *display;
	char token[KL_ACTIVATION_TOKEN_MAX];
	int error;

	/* A token from the window the person works in, then the other comes forward. */
	display = kl_app_display(program->app);
	error = kl_activation_token(display, kl_window_surface(source), SHELL_APPLICATION_ID, token, sizeof(token));
	if (error != 0)
		return;
	(void)kl_activate(display, kl_window_surface(target), token);
}

/*
 * Records what a tab's view has come to.  A visit is a new entry and a new
 * location together: a reload changes neither, Back or a replaceState only the
 * location.  The page that says why a load failed is no visit.
 */
static void
shell_visit_note(
	struct shell_tab *tab)
{
	struct shell_program *program;
	const char *url;
	const char *title;
	char *kept;
	uint64_t visit;
	int new_entry;
	int new_url;
	int differs;
	int failed;
	int error;

	/* Nothing before the first page. */
	visit = browser_view_visit(tab->view);
	if (visit == 0U)
		return;
	url = browser_view_url(tab->view);
	if (url == NULL)
		return;

	/* What changed since the view was seen last. */
	new_entry = 0;
	if (visit != tab->visit_seen)
		new_entry = 1;
	new_url = 0;
	if (tab->visit_url == NULL) {
		new_url = 1;
	} else {
		differs = strcmp(url, tab->visit_url);
		if (differs != 0)
			new_url = 1;
	}

	/* The card about a page bookmarked goes as the page in front moves on. */
	if (new_url && tab == tab->window->tab)
		shell_prompt_bookmark_dismiss(&tab->window->prompt, &tab->window->render);

	/* The same page: only a title that came later. */
	if (!new_entry && !new_url) {
		shell_visit_title(tab, url);
		return;
	}

	/* Keeps what was seen, both together. */
	tab->visit_seen = visit;
	free(tab->visit_url);
	tab->visit_url = strdup(url);
	if (!new_entry || !new_url) {
		tab->visit_ms = 0;
		return;
	}

	/* A new visit: forgets the one before, and records the page unless it says why a load failed. */
	tab->visit_ms = 0;
	tab->visit_titles = 0U;
	free(tab->visit_title);
	tab->visit_title = NULL;
	failed = shell_failure_shown(tab);
	if (failed)
		return;
	error = history_url_keep(url, &kept);
	if (error != 0)
		return;
	program = tab->window->program;
	title = browser_view_title(tab->view);
	tab->visit_ms = shell_library_now();
	shell_library_visit(program->library, tab->visit_ms, kept, title);
	if (title != NULL)
		tab->visit_title = strdup(title);
	free(kept);
}

/* Writes a title that came after the visit was recorded, at most four of them. */
static void
shell_visit_title(
	struct shell_tab *tab,
	const char *url)
{
	struct shell_program *program;
	const char *title;
	char *kept;
	int differs;
	int error;

	/* Only for a visit recorded, and only so many times. */
	if (tab->visit_ms == 0 || tab->visit_titles >= 4U)
		return;

	/* A title there is, and other than the one written last. */
	title = browser_view_title(tab->view);
	if (title == NULL || title[0] == '\0')
		return;
	if (tab->visit_title != NULL) {
		differs = strcmp(title, tab->visit_title);
		if (differs == 0)
			return;
	}

	/* The title's line carries the URL as the visit keeps it. */
	error = history_url_keep(url, &kept);
	if (error != 0)
		return;
	program = tab->window->program;
	shell_library_title(program->library, tab->visit_ms, kept, title);
	free(tab->visit_title);
	tab->visit_title = strdup(title);
	tab->visit_titles++;
	free(kept);
}

/* Closes everything of the program, in this order: the diagnostic clock, the script of input, the offer of codes, the windows, what is left of the requests, the engine's instance and the application. */
static void
shell_program_release(
	struct shell_program *program)
{
	struct shell_open *open;

	/* The diagnostic clock, which says what it measured. */
	program->latency_on = 0;
	shell_latency_stop(&program->latency);

	/* The script of input, whose callbacks end with the views. */
	shell_autopilot_close(program->autopilot);
	program->autopilot = NULL;

	/* The offer of a sign-in code, before the application's system goes. */
	shell_mail_close(&program->mail, program->mail_window != NULL ? &program->mail_window->titlebar : NULL);
	program->mail_window = NULL;

	/* The library's window, before the windows it opens pages in. */
	shell_library_hide(program);

	/* The windows. */
	while (program->windows != NULL)
		shell_window_destroy(program, program->windows);

	/* The requests that were not carried out. */
	while (program->opens != NULL) {
		open = program->opens;
		program->opens = open->next;
		shell_open_free(open);
	}
	program->opens_last = NULL;

	/* The locations of the tabs closed last. */
	while (program->closed_count != 0U) {
		program->closed_count--;
		free(program->closed[program->closed_count]);
	}

	/* The instance once its views are gone, which writes what is left to save. */
	if (program->instance != NULL)
		(void)browser_instance_destroy(program->instance);
	program->instance = NULL;

	/* The history, which writes what waits; its thread wakes the application until then. */
	shell_library_close(program->library);
	program->library = NULL;
	bookmark_release(&program->bookmarks);

	/* The application, once nothing posts to it. */
	shell_app_close(program->app);
	program->app = NULL;
}

/* The dispatch's way to a window: the one made on a libkeiland window (NULL for one that is gone). */
static struct shell_window *
shell_find_window(
	void *context,
	struct kl_window *kui)
{
	struct shell_program *program;
	struct shell_state *state;

	/* The windows of the list, and the one being made. */
	program = context;
	for (state = program->windows; state != NULL; state = state->next) {
		if (state->window.kui == kui)
			return &state->window;
	}
	if (program->building != NULL && program->building->window.kui == kui)
		return &program->building->window;
	return NULL;
}

/* Finds the window the program counted by a number (NULL when it is closed). */
static struct shell_state *
shell_find_number(
	struct shell_program *program,
	unsigned number)
{
	struct shell_state *state;

	for (state = program->windows; state != NULL; state = state->next) {
		if (state->id == number)
			return state;
	}
	return NULL;
}

/* Finds the window the script of input is for: the one it named, or the oldest while that one is not open. */
static struct shell_state *
shell_autopilot_window(
	struct shell_program *program)
{
	struct shell_state *state;

	/* None of the script's, none of the windows' (the loop ends with the last window). */
	if (program->autopilot == NULL)
		return program->windows;

	/* The one it named. */
	state = shell_find_number(program, shell_autopilot_target(program->autopilot));
	if (state != NULL)
		return state;
	return program->windows;
}

/*
 * Hands the script of input the picture of a window it asked for: with the
 * CPU the frame the window shows, which is the window's thread's until it
 * takes the next, and with the GPU the page's latest committed frame drawn
 * into memory of its own.
 */
static void
shell_autopilot_picture(
	struct shell_program *program,
	struct shell_state *state)
{
	const struct shell_cpu_frame *frame;
	uint32_t *pixels;
	uint32_t height;
	int error;

	/* The CPU's frame (none before the first). */
	if (state->use_cpu) {
		frame = &state->render.frames[state->render.front];
		error = 0;
		if (frame->pixels == NULL)
			error = ENOENT;
		shell_autopilot_shot(program->autopilot, frame->pixels, frame->width, frame->height, "window", error);
		return;
	}

	/* The page drawn once more, at its size in the window (below the row of tabs). */
	height = state->height - state->top;
	pixels = calloc((size_t)state->width * (size_t)height, sizeof(uint32_t));
	error = ENOMEM;
	if (pixels != NULL)
		error = browser_view_render_pixels(state->tab->view, pixels, state->width, height, (size_t)state->width * sizeof(uint32_t));

	/* The picture or the failure is told. */
	shell_autopilot_shot(program->autopilot, pixels, state->width, height, "page", error);
	free(pixels);
}

/* Shortens a wait to a time that is due sooner (a time below 0 is none). */
static void
shell_timeout_min(
	int *timeout,
	int due)
{
	if (due < 0)
		return;
	if (*timeout < 0 || due < *timeout)
		*timeout = due;
}

/* Takes the application's events while a window waits for its drawing thread to stop (an acknowledgement it asked is carried out). */
static void
shell_pump(
	void *context)
{
	struct shell_program *program;

	program = context;
	(void)shell_app_dispatch(program->app, 0, shell_find_window, shell_library_other, program,
	    program->latency_on ? &program->latency : NULL, &program->news);
}

/* Frees a request for a window, and what it holds. */
static void
shell_open_free(
	struct shell_open *open)
{
	if (open == NULL)
		return;

	/* A number no view took is given back to the instance it came from. */
	browser_open_drop(open->instance, open->window_number);
	free(open->url);
	free(open->name);
	free(open->referrer);
	free(open->opener_origin);
	free(open->method);
	free(open->content_type);
	free(open->body);
	free(open);
}

/* Copies a string of a request (NULL stays NULL); ENOMEM through *failed. */
static char *
shell_open_string(
	const char *string,
	int *failed)
{
	char *copy;

	if (string == NULL)
		return NULL;
	copy = strdup(string);
	if (copy == NULL)
		*failed = 1;
	return copy;
}

/* Keeps a request after the older ones, for the loop to carry out. */
static void
shell_open_keep(
	struct shell_program *program,
	struct shell_open *open)
{
	/* The first of the list, or after its last. */
	if (program->opens_last == NULL) {
		program->opens = open;
	} else {
		program->opens_last->next = open;
	}

	/* The next one goes after it. */
	program->opens_last = open;
}

/* Keeps the location of a tab about to be closed after those closed before it; the oldest goes when there are too many. */
static void
shell_closed_keep(
	struct shell_program *program,
	const struct shell_tab *tab)
{
	const char *url;
	char *copy;

	/* A tab whose only load was downloaded leaves nothing to open again. */
	if (tab->downloaded)
		return;

	/* A tab that shows no location yet leaves nothing to open again, nor does a lack of memory. */
	url = shell_tab_location(tab);
	if (url == NULL || url[0] == '\0')
		return;
	copy = strdup(url);
	if (copy == NULL)
		return;

	/* The oldest makes room. */
	if (program->closed_count == SHELL_CLOSED_MAX) {
		free(program->closed[0]);
		program->closed_count--;
		memmove(program->closed, program->closed + 1, program->closed_count * sizeof(program->closed[0]));
	}

	/* The newest is the last. */
	program->closed[program->closed_count] = copy;
	program->closed_count++;
}

/*
 * Forgets the closed tabs whose location a removal from the history takes, so
 * that Reopen Closed Tab does not bring back what was removed.  A removal of
 * days forgets them all when it reaches past now, and none otherwise, since
 * when a tab was closed is not kept.
 */
void
shell_closed_forget(
	struct shell_program *program,
	const struct history_erase *erase)
{
	struct history_erase matching;
	struct history_visit visit;
	int64_t now;
	char *kept;
	unsigned index;
	unsigned left;
	int matches;
	int error;

	/* A range of days with no page or host. */
	if (erase->url == NULL && erase->host == NULL) {
		now = shell_library_now();
		if (erase->to_ms <= now)
			return;
		while (program->closed_count != 0U) {
			program->closed_count--;
			free(program->closed[program->closed_count]);
		}
		return;
	}

	/* Else by the page or host alone, on the form a visit is kept in. */
	matching = *erase;
	matching.from_ms = INT64_MIN;
	matching.to_ms = INT64_MAX;
	left = 0U;
	for (index = 0U; index < program->closed_count; index++) {
		matches = 0;
		error = history_url_keep(program->closed[index], &kept);
		if (error == 0) {
			memset(&visit, 0, sizeof(visit));
			visit.url = kept;
			matches = history_matches(&matching, &visit);
			free(kept);
		}
		if (matches) {
			free(program->closed[index]);
			continue;
		}
		program->closed[left] = program->closed[index];
		left++;
	}
	program->closed_count = left;
}

/* Opens the tab closed last again, on the location it showed, to the right of the one in front (nothing without one, or with a full window). */
static void
shell_closed_open(
	struct shell_state *state)
{
	struct shell_program *program;
	struct shell_open open;
	int error;

	/* None was closed, or a window holding its most tabs keeps it for later. */
	program = state->program;
	if (program->closed_count == 0U || state->tab_count >= SHELL_TABS_MAX)
		return;

	/* A new tab whose first page it is. */
	program->closed_count--;
	memset(&open, 0, sizeof(open));
	open.url = program->closed[program->closed_count];
	open.typed = 1;
	error = shell_tab_open(state, &open, NULL);
	free(open.url);

	/* A failure is said. */
	if (error != 0) {
		printf("ZBROWSER ERROR tab-open error=%s\n", wb_os_error_text(error));
		fflush(stdout);
	}
}

/*
 * Opens the link of the menu over the page in a tab behind the page's, as a
 * location of its own: the new page hears no referrer and has no opener.
 */
static void
shell_link_open(
	struct shell_state *state)
{
	struct shell_open *open;
	int failed;

	/* Nothing to open. */
	if (state->menu_link == NULL)
		return;

	/* The request, with its own copy of the URL. */
	failed = 0;
	open = calloc(1U, sizeof(*open));
	if (open != NULL)
		open->url = shell_open_string(state->menu_link, &failed);

	/* Without memory nothing opens. */
	if (open == NULL || open->url == NULL) {
		shell_open_free(open);
		printf("ZBROWSER ERROR tab-open error=%s\n", wb_os_error_text(ENOMEM));
		fflush(stdout);
		return;
	}

	/* Behind the tab in front, in its window, carried out by the loop. */
	open->typed = 1;
	open->from_window = state;
	open->from = state->tab;
	open->background = 1;
	shell_open_keep(state->program, open);
}

/*
 * Keeps a handed URL its window cannot take (full, or going) as a request for
 * a window of its own, which the loop makes once it is not walking its
 * windows.  Without memory for it the URL is refused.
 */
static void
shell_open_overflow(
	struct shell_state *state,
	const char *location)
{
	struct shell_open *open;
	int failed;

	/* The request, with its own copy of the location. */
	failed = 0;
	open = calloc(1U, sizeof(*open));
	if (open != NULL)
		open->url = shell_open_string(location, &failed);

	/* Refused where it cannot be kept. */
	if (open == NULL || open->url == NULL) {
		free(open);
		printf("ZBROWSER TAB refused count=%u\n", state->tab_count);
		fflush(stdout);
		return;
	}

	/* A typed location, in a window of its own. */
	open->typed = 1;
	open->refused = state->tab_count;
	shell_open_keep(state->program, open);
}

/*
 * Takes the URLs later starts handed over that are still queued on a window
 * about to drop its inputs, and keeps each as a request for a window of its
 * own; the other inputs go with the window.
 */
static void
shell_open_rescue(
	struct shell_state *state)
{
	struct shell_event event;
	char *location;
	char room[SHELL_LOG_TEXT_ROOM];
	const char *said;
	int taken;
	int error;

	/* Each input queued, oldest first. */
	for (;;) {
		taken = shell_window_take(&state->window, &event);
		if (!taken)
			break;

		/* Only a later start's URL is kept; a composed text's whole is let go. */
		if (event.type != SHELL_EVENT_OPEN) {
			free(event.data);
			continue;
		}

		/* As if typed, said as when the window takes it. */
		if (event.data != NULL && event.data[0] != '\0') {
			said = shell_log_text(room, event.data);
			printf("ZBROWSER OPEN handed=%s\n", said);
			fflush(stdout);
			error = shell_typed_location(state, event.data, &location);
			if (error == 0) {
				shell_open_overflow(state, location);
				free(location);
			}
		}

		/* The list is done with. */
		free(event.data);
	}
}

/* Carries out the requests pages made to open pages since the last round, oldest first. */
static void
shell_open_pending(
	struct shell_program *program)
{
	struct shell_open *open;

	while (program->opens != NULL) {
		open = program->opens;
		program->opens = open->next;
		if (program->opens == NULL)
			program->opens_last = NULL;

		/* A program that is ending opens nothing. */
		if (!program->quitting)
			shell_open_carry(program, open);

		/* The request is done with. */
		shell_open_free(open);
	}
}

/*
 * Carries out one request: a tab of the window that asked, right of the tab
 * that asked, or a window of its own for a popup, when that window is gone,
 * or for a handed URL a full window had no place for.  A window of its most
 * tabs refuses a page's request; a handed URL is refused only when its own
 * window cannot be made either.
 */
static void
shell_open_carry(
	struct shell_program *program,
	struct shell_open *open)
{
	struct shell_state *from;
	struct shell_state *made;
	int error;

	/* A tab of the window that asked. */
	from = open->from_window;
	if (!open->popup && from != NULL && !from->window.closed) {
		error = shell_tab_open(from, open, open->from);
		if (error == ENOSPC) {
			printf("ZBROWSER TAB refused count=%u\n", from->tab_count);
			fflush(stdout);
			return;
		}

		/* Another failure is said. */
		if (error != 0) {
			printf("ZBROWSER ERROR tab-open error=%s\n", wb_os_error_text(error));
			fflush(stdout);
		}

		/* Carried out (or said why not). */
		return;
	}

	/* A window of its own. */
	error = shell_window_create(program, open, &made);
	if (error == 0)
		return;

	/* The window could not be made. */
	printf("ZBROWSER WINDOW error id=%u error=%d\n", program->next_id - 1U, error);

	/* A handed URL that has no window either is refused. */
	if (open->refused != 0U)
		printf("ZBROWSER TAB refused count=%u\n", open->refused);

	/* Said before the next request. */
	fflush(stdout);
}

/*
 * Gives the size a popup window a page asked for opens at, in the window's
 * units: the request's, or the options' where it names none, no smaller than
 * the least popup and no larger than the screen of the window that asked
 * (SHELL_POPUP_MAX where it is not known).
 */
static void
shell_popup_size(
	const struct shell_open *open,
	const struct shell_options *options,
	uint32_t *width,
	uint32_t *height)
{
	const struct shell_state *from;
	uint32_t most_width;
	uint32_t most_height;

	/* The screen's size, as the window that asked was last told it. */
	most_width = SHELL_POPUP_MAX;
	most_height = SHELL_POPUP_MAX;
	from = open->from_window;
	if (from != NULL && from->window.screen_width > 0 && from->window.screen_height > 0) {
		most_width = (uint32_t)from->window.screen_width;
		most_height = (uint32_t)from->window.screen_height;
	}

	/* Each side within its bounds. */
	*width = shell_popup_side(open->width, options->width, SHELL_POPUP_MIN_WIDTH, most_width);
	*height = shell_popup_side(open->height, options->height, SHELL_POPUP_MIN_HEIGHT, most_height);
}

/* Gives one side of a popup window: the one asked for (usual for none), no larger than most and no smaller than least. */
static uint32_t
shell_popup_side(
	unsigned asked,
	uint32_t usual,
	uint32_t least,
	uint32_t most)
{
	uint32_t side;

	/* The one asked for, or the usual one. */
	side = usual;
	if (asked != 0U)
		side = asked;

	/* Within the screen, and the least even on a screen smaller than it. */
	if (side > most)
		side = most;

	/* The least last, which wins. */
	if (side < least)
		side = least;

	/* Succeeded: the side. */
	return side;
}

/*
 * The view's callback: a page asks to open another (a tab, or a window of its
 * own for a popup).  The request is copied and kept, and carried out by the
 * loop once it is not walking its lists.  Returns 0, ECANCELED when the
 * program is ending, or ENOMEM.
 */
static int
shell_open_window(
	void *context,
	struct browser_view *view,
	const struct browser_open_request *request)
{
	struct shell_tab *tab;
	struct shell_state *state;
	struct shell_program *program;
	struct shell_open *open;
	struct shell_text name;
	struct shell_text referrer;
	char url_room[SHELL_LOG_URL_ROOM];
	char referrer_room[SHELL_LOG_URL_ROOM];
	char name_room[SHELL_LOG_TEXT_ROOM];
	const char *url_said;
	const char *name_said;
	const char *referrer_said;
	const char *method;
	int failed;
	int shown;

	/* A program that is ending makes no more windows. */
	UNUSED_PARAMETER(view);
	tab = context;
	state = tab->window;
	program = state->program;
	if (program->quitting)
		return ECANCELED;

	/* The request, copied. */
	open = calloc(1U, sizeof(*open));
	if (open == NULL)
		return ENOMEM;
	failed = 0;
	open->url = shell_open_string(request->url, &failed);
	open->name = shell_open_string(request->name, &failed);
	open->referrer = shell_open_string(request->referrer, &failed);
	open->opener_origin = shell_open_string(request->opener_origin, &failed);
	open->method = shell_open_string(request->method, &failed);
	open->content_type = shell_open_string(request->content_type, &failed);
	if (request->body != NULL && request->body_length != 0U) {
		open->body = malloc(request->body_length);
		if (open->body == NULL) {
			failed = 1;
		} else {
			memcpy(open->body, request->body, request->body_length);
			open->body_length = request->body_length;
		}
	}
	open->sandbox = request->sandbox;
	open->noopener = request->noopener;
	if (failed || open->url == NULL) {
		shell_open_free(open);
		return ENOMEM;
	}

	/* Who asked, and the window it asks for; the tab again for its sessionStorage, unless without an opener. */
	open->from_window = state;
	open->from = tab;
	open->popup = request->popup;
	open->width = request->width;
	open->height = request->height;
	open->background = request->background;
	if (!request->noopener)
		open->source = tab;

	/* The request is taken from here on, and its number with it. */
	open->window_number = request->window_number;
	open->instance = program->instance;

	/*
	 * The line the tests read.  Written whole, the name and the referrer are
	 * escaped (they are page text, and a newline cannot make a line of its
	 * own); else they are said by their lengths and the URL's cut parts.
	 */
	memset(&name, 0, sizeof(name));
	memset(&referrer, 0, sizeof(referrer));
	method = request->method != NULL ? request->method : "GET";
	url_said = shell_log_url(url_room, request->url);
	shown = shell_log_shown();
	if (shown) {
		if (request->name != NULL)
			(void)shell_text_percent(&name, request->name, strlen(request->name));
		if (request->referrer != NULL)
			(void)shell_text_percent(&referrer, request->referrer, strlen(request->referrer));
		name_said = name.bytes != NULL ? name.bytes : "";
		referrer_said = referrer.bytes != NULL ? referrer.bytes : "";
		printf("ZBROWSER WINDOW open from=%u url=%s name=<%s> noopener=%d method=%s referrer=<%s>\n", state->id, url_said,
		    name_said, request->noopener, method, referrer_said);
	} else {
		name_said = shell_log_text(name_room, request->name);
		referrer_said = shell_log_url(referrer_room, request->referrer);
		printf("ZBROWSER WINDOW open from=%u url=%s name=%s noopener=%d method=%s referrer=%s\n", state->id, url_said,
		    name_said, request->noopener, method, referrer_said);
	}
	fflush(stdout);
	free(name.bytes);
	free(referrer.bytes);

	/* Carried out by the loop. */
	shell_open_keep(program, open);
	return 0;
}

/*
 * The device scale the view lays the page out at: the window's scale over
 * KL_SCALE_BASE times the tab's zoom in percent, so the page's CSS pixel is as
 * many of the window's pixels as the two make of one unit, within the scales a
 * view takes.
 */
static double
shell_view_scale(
	unsigned scale,
	unsigned zoom)
{
	double device;

	/* A window that does not tell its scale is at 100 %. */
	if (scale == 0U)
		scale = KL_SCALE_BASE;
	device = (double)scale / (double)KL_SCALE_BASE * (double)zoom / (double)SHELL_ZOOM_OWN;

	/* A window and a page both enlarged stay within what a view lays out at. */
	if (device < SHELL_SCALE_LEAST)
		device = SHELL_SCALE_LEAST;
	if (device > SHELL_SCALE_MOST)
		device = SHELL_SCALE_MOST;
	return device;
}

/* Makes a tab's pages larger (step 1), smaller (-1) or their own size (0), laying out the front one at once. */
static void
shell_zoom(
	struct shell_state *state,
	struct shell_tab *tab,
	int step)
{
	unsigned zoom;
	int status;

	/* A step past an end changes nothing. */
	zoom = shell_zoom_next(tab->zoom, step);
	if (zoom == tab->zoom)
		return;
	tab->zoom = zoom;
	printf("ZBROWSER ZOOM percent=%u\n", zoom);
	fflush(stdout);

	/* The front tab is laid out now; one behind is when it comes to the front. */
	if (tab != state->tab || state->window.closed)
		return;
	status = shell_resize_view(state);
	if (status != 0)
		state->window.closed = 1;
}

/* The view's callback: the person asks for its page larger, smaller or at its own size (the keys, or Control with the wheel). */
static void
shell_zoom_asked(
	void *context,
	struct browser_view *view,
	int step)
{
	struct shell_tab *tab;

	/* The tab whose view asks. */
	UNUSED_PARAMETER(view);
	tab = context;
	shell_zoom(tab->window, tab, step);
}

/* Gives the view the swapchain's size and the window's scale; nonzero on failure. */
static int
shell_resize_view(
	struct shell_state *state)
{
	uint32_t top;
	uint32_t row_top;
	int error;

	/* The view at the frames' size less the rows above it, its CSS pixel the window's scale of them. */
	top = shell_content_top(state, state->height, &row_top);
	top = shell_row_prepare(state, row_top, top);
	error = browser_view_resize_scaled(state->tab->view, state->width, state->height - top,
	    shell_view_scale(state->window.scale, state->tab->zoom));
	if (error != 0) {
		fprintf(stderr, "browser: cannot lay out the page: %s\n", wb_os_error_text(error));
		return 1;
	}

	/* The row at the same height, for the frames drawn from now on. */
	state->top = top;
	shell_row_draw(state);

	/* The line the tests read, when the scale is new (the first window's). */
	if (state->id == 0U && state->window.scale != state->window.scale_told) {
		state->window.scale_told = state->window.scale;
		printf("ZBROWSER SCALE scale=%u\n", state->window.scale != 0U ? state->window.scale : (unsigned)KL_SCALE_BASE);
		fflush(stdout);
	}

	/* Succeeded: the page fits the window. */
	return 0;
}

/*
 * Gives the view the size of the screen the window is on in the page's CSS
 * pixels, when it changed since it was last given, and writes the SCREEN
 * line.  The page's CSS pixel is the window's unit (the view is laid out at
 * the window's scale, shell_resize_view), so the screen's size in the
 * window's units is the size in CSS pixels.  A screen that is not known is
 * given as 0 by 0.
 */
static void
shell_screen(
	struct shell_state *state)
{
	int32_t units_width;
	int32_t units_height;
	int32_t width;
	int32_t height;
	int error;

	/* The screen's size in the window's units; none known is none. */
	width = 0;
	height = 0;
	error = kl_window_screen_size(state->window.kui, &units_width, &units_height);
	if (error == 0 && units_width > 0 && units_height > 0) {
		width = units_width;
		height = units_height;
	}

	/* The same size as the view was told changes nothing. */
	if (width == state->window.screen_width && height == state->window.screen_height)
		return;

	/* The view and the line the tests read. */
	state->window.screen_width = width;
	state->window.screen_height = height;
	browser_view_set_screen(state->tab->view, (unsigned)width, (unsigned)height);
	if (state->id != 0U)
		return;
	printf("ZBROWSER SCREEN w=%d h=%d\n", (int)width, (int)height);
	fflush(stdout);
}

/* Gives the view the desktop's appearance as its color scheme, and writes the SCHEME line (the first window's). */
static void
shell_color_scheme(
	struct shell_state *state)
{
	int dark;

	/* The front view's pages in it, and the line the tests read. */
	dark = shell_view_scheme(state->tab->view);
	if (state->id != 0U)
		return;

	/* The first window says it. */
	printf("ZBROWSER SCHEME dark=%d\n", dark);
	fflush(stdout);
}

/* Gives a view's pages the desktop's appearance as their color scheme; returns whether it is the dark one. */
static int
shell_view_scheme(
	struct browser_view *view)
{
	enum browser_color_scheme scheme;
	unsigned appearance;
	int dark;

	/* The appearance the program was told last. */
	appearance = kl_appearance_get(NULL);
	scheme = BROWSER_COLOR_SCHEME_LIGHT;
	dark = 0;
	if (appearance == KL_APPEARANCE_DARK) {
		scheme = BROWSER_COLOR_SCHEME_DARK;
		dark = 1;
	}

	/* Given to the view. */
	browser_view_set_color_scheme(view, scheme);

	/* Succeeded: the scheme given. */
	return dark;
}

/* Shows the page's title in the window and the history and location in the titlebar, and writes the NAVIGATE line. */
static void
shell_show_state(
	struct shell_state *state)
{
	struct shell_tab *tab;
	const char *title;
	const char *url;
	char url_room[SHELL_LOG_URL_ROOM];
	char title_room[SHELL_LOG_TEXT_ROOM];
	const char *url_said;
	const char *title_said;

	/* The window's title: the page's, or its location (nothing before the view published its first state). */
	tab = state->tab;
	title = shell_string(browser_view_title(tab->view));
	url = shell_string(browser_view_url(tab->view));
	shell_window_title(&state->window, title);

	/* The line the tests read. */
	url_said = shell_log_url(url_room, url);
	title_said = shell_log_text(title_room, title);
	printf("ZBROWSER NAVIGATE path=%s title=%s\n", url_said, title_said);
	fflush(stdout);

	/* The titlebar. */
	shell_show_url(state, 0);
	shell_show_titlebar(state);
}

/* Keeps the page's location as shown; one its scripts changed is shown again in the window and the titlebar, with the URL line when asked. */
static void
shell_show_url(
	struct shell_state *state,
	int line)
{
	struct shell_tab *tab;
	const char *url;
	char *copy;
	char url_room[SHELL_LOG_URL_ROOM];
	const char *url_said;

	/* The same location is no change. */
	tab = state->tab;
	url = shell_string(browser_view_url(tab->view));
	if (tab->shown != NULL && strcmp(tab->shown, url) == 0)
		return;
	copy = strdup(url);
	if (copy == NULL)
		return;
	free(tab->shown);
	tab->shown = copy;
	if (!line)
		return;

	/* The window's title (the location when the page has none), the line the tests read and the titlebar. */
	shell_window_title(&state->window, shell_string(browser_view_title(tab->view)));
	url_said = shell_log_url(url_room, url);
	printf("ZBROWSER URL path=%s\n", url_said);
	fflush(stdout);
	shell_show_titlebar(state);
}

/* Shows the history and the location in the titlebar: the page's, or the location of a load under way. */
static void
shell_show_titlebar(
	struct shell_state *state)
{
	struct shell_tab *tab;
	const char *url;
	const char *typed;
	int can_back;
	int can_forward;
	int error;

	/* The location, and what was typed over it and left, which another location drops. */
	tab = state->tab;
	url = shell_tab_location(tab);
	typed = shell_typed_shown(&tab->typed, url);

	/* The titlebar; a refusal is reported and the titlebar stays as it was. */
	can_back = browser_view_can_go(tab->view, -1);
	can_forward = browser_view_can_go(tab->view, 1);
	state->history_back = can_back;
	state->history_forward = can_forward;
	error = shell_titlebar_show(&state->titlebar, can_back, can_forward, url, typed);
	if (error != 0) {
		printf("ZBROWSER ERROR titlebar-state error=%d\n", error);
		fflush(stdout);
	}
}

/*
 * The location a tab's titlebar shows: the start page that did not open in
 * the place of the page that says why, and the location of a load under way,
 * or of the first load once it was stopped, in the place of the page's.  The
 * text is the tab's or its view's.
 */
static const char *
shell_tab_location(
	const struct shell_tab *tab)
{
	const char *url;
	int shown;

	/* The page's location, or the one the page that says why stands for. */
	shown = shell_failure_shown(tab);
	url = shell_string(browser_view_url(tab->view));
	if (shown)
		url = tab->failure_location;

	/* A load's location in its place. */
	if (tab->loading != NULL)
		url = tab->loading;

	/* Succeeded: the location. */
	return url;
}

/*
 * Keeps what was typed into a tab's field and left there (NULL to drop what
 * it holds), and shows the field again when the tab is in front.
 */
static void
shell_typed_leave(
	struct shell_state *state,
	struct shell_tab *tab,
	const char *text)
{
	const char *location;
	int changed;
	int front;

	/* Held over the location the tab shows now. */
	location = shell_tab_location(tab);
	changed = shell_typed_keep(&tab->typed, location, text);
	if (!changed)
		return;

	/* Another tab shows what it holds when it comes to the front. */
	front = shell_tab_shown(tab);
	if (front)
		shell_show_titlebar(state);
}

/* Shows the titlebar again when what Back and Forward can do changed (a push may leave the location as it was). */
static void
shell_follow_history(
	struct shell_state *state)
{
	int can_back;
	int can_forward;

	/* What the page's history lets the buttons do now. */
	can_back = browser_view_can_go(state->tab->view, -1);
	can_forward = browser_view_can_go(state->tab->view, 1);
	if (can_back == state->history_back && can_forward == state->history_forward)
		return;

	/* The buttons are told. */
	shell_show_titlebar(state);
}

/*
 * Gives the view a turn of the wheel: the fingers' scroller takes a vertical
 * turn over a page that scrolls (the page's scroll is placed at once, and the
 * page told of the wheel after it, unless the view finds a scroller of the
 * page's or a script that may stop it there); any other turn goes to the view
 * as it is.
 */
static int
shell_wheel(
	struct shell_state *state,
	const struct shell_event *event,
	uint32_t modifiers)
{
	double largest_x;
	double largest_y;
	int error;

	/* A turn that is not a vertical one, one with a key held (a zoom, say), a page that does not scroll, or a question open: the view's, after the turns before it. */
	largest_y = 0.0;
	error = browser_view_scroll_range(state->tab->view, &largest_x, &largest_y);
	if (error != 0)
		largest_y = 0.0;
	if (event->scroll == 0 || modifiers != 0U || largest_y <= 0.0 || state->prompt.shown) {
		shell_touch_wheel_break(&state->touch);
		shell_wheel_hand(state);
		error = browser_view_wheel(state->tab->view, (float)event->x, (float)event->y, (float)event->scroll_x, (float)event->scroll, modifiers);
		return error;
	}

	/* The fingers' scroller takes it, at this round. */
	shell_touch_wheel(&state->touch, (double)event->scroll_x, (double)event->scroll, (float)event->x, (float)event->y, shell_touch_clock());
	shell_touch_pace_ask(&state->touch_pace);
	return 0;
}

/*
 * Tells the page of the wheel it was scrolled for, and gives the view the
 * turns it is to scroll itself (the wheel's gesture takes only turns with no
 * key held).
 */
static void
shell_wheel_hand(
	struct shell_state *state)
{
	float x;
	float y;
	double dx;
	double dy;
	int error;

	if (shell_touch_wheel_notify(&state->touch, &x, &y, &dx, &dy))
		(void)browser_view_wheel_notify(state->tab->view, x, y, (float)dx, (float)dy, 0U);
	if (shell_touch_wheel_engine(&state->touch, &x, &y, &dx, &dy)) {
		error = browser_view_wheel(state->tab->view, x, y, (float)dx, (float)dy, 0U);
		if (error != 0) {
			printf("ZBROWSER ERROR input error=%s\n", wb_os_error_text(error));
			fflush(stdout);
		}
	}
}

/* Gives one input of the window to the view: the pointer, the wheel, a key, or the keyboard's focus. */
static void
shell_input(
	struct shell_state *state,
	const struct shell_event *event)
{
	struct shell_event page;
	struct browser_view *under;
	char *urls;
	const char *url;
	uint32_t modifiers;
	int distance_x;
	int distance_y;
	int taken;
	int choosing;
	int covered;
	int pointed;
	int held;
	int error;
	char room[SHELL_LOG_TEXT_ROOM];
	const char *said;

	/* While the question about a page that does not respond shows, its card takes the input, and the keys it leaves go to the shortcuts only. */
	if (state->prompt.shown) {
		taken = shell_prompt_input(&state->prompt, state->tab->view, &state->render, event, shell_clock());
		if (taken) {
			/* The input goes no further, with what it holds. */
			free(event->data);
			return;
		}

		if (event->type == SHELL_EVENT_KEY) {
			(void)shell_shortcut(state, event);
			return;
		}
	}

	/* The card of the downloads takes the pointer on it, and Esc when the person opened it. */
	taken = shell_downloads_card_input(&state->card, &state->program->downloads, shell_card_text(state), &state->render, event, shell_clock());
	if (taken) {
		/* The input goes no further, with what it holds. */
		free(event->data);
		return;
	}

	/* While a file chooser is open over the window, its presses, wheel, keys and texts are not the page's or the row's. */
	choosing = shell_files_open(&state->files);
	if (choosing &&
	    (event->type == SHELL_EVENT_BUTTON ||
	    event->type == SHELL_EVENT_SCROLL ||
	    event->type == SHELL_EVENT_KEY ||
	    event->type == SHELL_EVENT_TEXT_COMMIT ||
	    event->type == SHELL_EVENT_TEXT_PREEDIT ||
	    event->type == SHELL_EVENT_TEXT_DELETE)) {
		/* The input goes no further, with what it holds. */
		free(event->data);
		return;
	}

	/* While the find bar has the keyboard the shell's shortcuts still come first. */
	if (state->find.focused && event->type == SHELL_EVENT_KEY) {
		taken = shell_shortcut(state, event);
		if (!taken)
			taken = shell_library_key(state, event);
		if (taken) {
			shell_find_follow(state);
			return;
		}
	}

	/* The find bar takes its keys and texts, and the pointer on it; a press elsewhere gives the keyboard back to the page. */
	pointed = state->find.pointed;
	held = state->held_buttons != 0U || state->row_buttons != 0U || state->bar_buttons != 0U;
	taken = shell_find_input(&state->find, event, held, shell_clock());
	shell_find_follow(state);
	if (taken) {
		/* Over the bar neither the row nor the page is pointed at. */
		if (event->type == SHELL_EVENT_MOTION) {
			state->pointer_on_row = 0;
			shell_tabs_leave(&state->row);
			shell_bar_leave(&state->bar);
			if (!pointed && state->find.pointed)
				(void)browser_view_pointer_leave(state->tab->view);
		}

		/* The input goes no further, with what it holds. */
		free(event->data);
		return;
	}

	/* The modifiers held, as the view names them, and the input at the page's place (below the row of tabs). */
	modifiers = shell_key_modifiers(event->modifiers);
	page = *event;
	page.y -= (int)state->top;

	/* A button or a key is not a finger's. */
	if (event->type == SHELL_EVENT_BUTTON || event->type == SHELL_EVENT_KEY)
		state->touched = 0;

	/* Each kind of input to its call. */
	error = 0;
	switch (event->type) {
	case SHELL_EVENT_BUTTON:
		/* A press on the row or the bar, and its release, are theirs. */
		taken = shell_row_button(state, event);
		if (!taken)
			taken = shell_bar_button(state, event);
		if (!taken)
			shell_button(state, &page);

		/* Handled. */
		break;
	case SHELL_EVENT_MOTION:
		/* Over the row, the row's; the page's pointer has left. */
		taken = shell_row_motion(state, event);
		if (taken)
			break;

		/* A left press moved far enough asks for the image under it, which is dragged out of the window when there is one. */
		distance_x = abs(page.x - state->drag_press_x);
		distance_y = abs(page.y - state->drag_press_y);
		if (state->drag_armed &&
		    (distance_x > SHELL_DRAG_DISTANCE ||
		     distance_y > SHELL_DRAG_DISTANCE)) {
			state->drag_armed = 0;
			error = browser_view_request_image(state->tab->view, (float)state->drag_press_x, (float)state->drag_press_y);
			if (error == 0)
				state->drag_asked = 1;
		}

		/* The pointer's move, the page's. */
		error = browser_view_pointer_move(state->tab->view, (float)page.x, (float)page.y, modifiers);
		break;
	case SHELL_EVENT_LEAVE:
		shell_tabs_leave(&state->row);
		shell_bar_leave(&state->bar);
		state->pointer_on_row = 0;
		error = browser_view_pointer_leave(state->tab->view);
		break;
	case SHELL_EVENT_SCROLL:
		/* A turn of the wheel over the row or the bar scrolls nothing. */
		taken = shell_rows_at(state, event->y);
		if (!taken)
			error = shell_wheel(state, &page, modifiers);

		/* Handled. */
		break;
	case SHELL_EVENT_KEY:
		shell_key(state, event);
		break;
	case SHELL_EVENT_DRAG_ENTER:
	case SHELL_EVENT_DRAG_MOTION:
	case SHELL_EVENT_DRAG_LEAVE:
	case SHELL_EVENT_DRAG_DROP:
	case SHELL_EVENT_DRAG_DONE:
		/* The page under the pointer is none on the row of tabs, the bar or under the question's card. */
		under = state->tab->view;
		covered = shell_rows_at(state, event->y);
		if (!covered)
			covered = shell_find_at(&state->find, event->x, event->y);
		if (covered || state->prompt.shown)
			under = NULL;
		shell_drag_input(&state->drag, state->window.kui, under, event, (float)page.y, modifiers);

		/* What was dropped where the page takes nothing opens in new tabs, once the drag is done with. */
		urls = shell_drag_take_urls(&state->drag);
		for (url = urls; url != NULL && *url != '\0'; url += strlen(url) + 1U)
			shell_open_handed(state, url);
		free(urls);
		break;
	case SHELL_EVENT_FOCUS:
		/* The releases of the keys held do not come to a window without the keyboard. */
		state->focused = event->pressed;
		if (!event->pressed)
			shell_held_forget(state, SHELL_FORGET_KEYS);

		/* The page hears of the focus, which is the window's from now on whatever the location's field had. */
		state->location_blurred = 0;
		if (!state->find.focused)
			error = browser_view_focus(state->tab->view, event->pressed);
		break;
	case SHELL_EVENT_TEXT_COMMIT:
	case SHELL_EVENT_TEXT_PREEDIT:
	case SHELL_EVENT_TEXT_DELETE:
		error = shell_text(state, event);
		free(event->data);
		break;
	case SHELL_EVENT_OPEN:
		/* A later start's first URL opens in a new tab here, as if typed; the list is freed. */
		if (event->data != NULL && event->data[0] != '\0') {
			said = shell_log_text(room, event->data);
			printf("ZBROWSER OPEN handed=%s\n", said);
			fflush(stdout);
			shell_open_handed(state, event->data);
		}
		free(event->data);
		break;
	default:
		break;
	}

	/* A failure of the page's scripts or its layout is reported and the window goes on. */
	if (error != 0) {
		printf("ZBROWSER ERROR input error=%s\n", wb_os_error_text(error));
		fflush(stdout);
	}
}

/* Gives the view a pointer button pressed or let go (the view makes the click of a press and a release). */
static void
shell_button(
	struct shell_state *state,
	const struct shell_event *event)
{
	uint32_t modifiers;
	int button;
	int error;

	/* A left press may become a drag of the image under it; any release ends that, and a drag asked for that has not started. */
	state->drag_armed = 0;
	state->drag_asked = 0;
	if (event->pressed && event->button == SHELL_BUTTON_LEFT) {
		state->drag_armed = 1;
		state->drag_press_x = event->x;
		state->drag_press_y = event->y;
	}

	/* The DOM's number of the button; a button it does not number is not given. */
	button = shell_key_button(event->button);
	if (button < 0)
		return;

	/* Held until it is let go. */
	if (button < SHELL_DOM_BUTTONS) {
		if (event->pressed)
			state->held_buttons |= 1U << button;
		else
			state->held_buttons &= ~(1U << button);
	}

	/* The button, at the pointer's place. */
	modifiers = shell_key_modifiers(event->modifiers);
	error = browser_view_pointer_button(state->tab->view, (float)event->x, (float)event->y, button, event->pressed, modifiers);
	if (error != 0) {
		printf("ZBROWSER ERROR click error=%s\n", wb_os_error_text(error));
		fflush(stdout);
	}
}

/* Gives the view a key pressed, repeated or let go, unless it is one of the shell's own shortcuts. */
static void
shell_key(
	struct shell_state *state,
	const struct shell_event *event)
{
	struct shell_key_names names;
	uint32_t modifiers;
	unsigned index;
	int taken;
	int error;

	/* The shell's own shortcuts never reach the page. */
	taken = shell_shortcut(state, event);
	if (taken)
		return;

	/* Kept while held on the page, so that a switch of tabs can let it go. */
	for (index = 0U; index < state->held_count; index++) {
		if (state->held_keys[index] == event->key)
			break;
	}

	/* A key newly pressed is remembered. */
	if (event->pressed && index == state->held_count && state->held_count < SHELL_HELD_KEYS) {
		state->held_keys[state->held_count] = event->key;
		state->held_count++;
	}

	/* And forgotten as it is let go. */
	if (!event->pressed && index < state->held_count) {
		state->held_count--;
		state->held_keys[index] = state->held_keys[state->held_count];
	}

	/* The key with the DOM's names. */
	shell_key_names(event->key, event->modifiers, event->text, &names);
	modifiers = shell_key_modifiers(event->modifiers);
	error = browser_view_key(state->tab->view, names.key, names.code, names.text, event->pressed, event->repeat, modifiers);
	if (error != 0) {
		printf("ZBROWSER ERROR key error=%s\n", wb_os_error_text(error));
		fflush(stdout);
	}
}

/* Gives the view an input method's text: committed, composed, or the bytes it deletes around the caret. */
static int
shell_text(
	struct shell_state *state,
	const struct shell_event *event)
{
	const char *composed;
	int error;

	/* Whether text is composed from now on, which a switch of tabs drops. */
	if (event->type == SHELL_EVENT_TEXT_PREEDIT)
		state->composing = event->text[0] != '\0';

	/* A commit ends the composition. */
	if (event->type == SHELL_EVENT_TEXT_COMMIT)
		state->composing = 0;

	/* Each kind to its call; what is committed is for the field the window's text input was asked for (another field's text is dropped). */
	switch (event->type) {
	case SHELL_EVENT_TEXT_COMMIT:
		error = browser_view_commit_text_in(state->tab->view, state->tab->text_session, event->text, 0U, 0U);
		break;
	case SHELL_EVENT_TEXT_PREEDIT:
		composed = event->text;
		if (event->data != NULL)
			composed = event->data;
		error = browser_view_compose(state->tab->view, composed, event->begin, event->end);
		break;
	default:
		error = browser_view_commit_text_in(state->tab->view, state->tab->text_session, "", event->before, event->after);
		break;
	}

	/* A failure of the page's scripts is the caller's to report. */
	if (error != 0)
		return error;

	/* Succeeded: the view took it. */
	return 0;
}

/*
 * Asks for the window's text input while the page's focused element takes
 * an input method's text, and tells where its caret is (each time the view
 * published a new state).
 */
static void
shell_text_input(
	struct shell_state *state)
{
	struct shell_tab *tab;
	char text[KL_TEXT_SURROUNDING_MAX];
	float caret[4];
	uint64_t session;
	size_t cursor;
	unsigned hints;
	int purpose;
	int wanted;
	int secret;
	int known;
	int same_field;

	/* The find bar with the keyboard has the window's text input. */
	if (state->find.focused)
		return;

	/* Whether the focus takes text, and whether it is a password's. */
	tab = state->tab;
	wanted = browser_view_text_target(tab->view, caret);
	secret = 0;
	if (wanted == BROWSER_TEXT_TARGET_SECRET)
		secret = 1;

	/*
	 * Another field, another page, or a composing the page ended itself (a
	 * click put it into the value): the text input is turned
	 * off first, so that the input method is deactivated and drops what it
	 * was composing, and on again below for the field that has the focus.
	 * Around a password field it is not turned off: the content type
	 * replaces it, with no moment in which the field is taken for an
	 * ordinary one.
	 */
	session = browser_view_text_session(tab->view);
	same_field = 0;
	if (session == tab->text_session && !tab->text_secret)
		same_field = 1;

	/* A new session: the text input goes off first, except around a password field. */
	if (session != tab->text_session) {
		if (!secret && !tab->text_secret)
			kl_window_text_input(state->window.kui, 0);
		tab->text_session = session;
	}

	/* Off while the focus is in no field. */
	tab->text_secret = secret;
	if (!wanted) {
		kl_window_text_input(state->window.kui, 0);
		return;
	}

	/*
	 * Its text around the caret and what it is for, told
	 * before the text input is on: the browser's purposes and hints are
	 * text-input-v3's numbers, as libkeiland's are.  A password field is
	 * told as one even when the rest could not be read, and another field
	 * is then told as ordinary text (not the password's of a field before).
	 * The same ordinary field's context not yet known (a commit the page
	 * has not taken) leaves what was told: it is told when the page has
	 * taken it, which publishes a new state even when the field did not
	 * change.
	 */
	known = browser_view_text_context(tab->view, text, sizeof(text), &cursor, &purpose, &hints);
	if (known) {
		kl_window_text_context(state->window.kui, text, cursor, cursor, hints, (unsigned)purpose);
	} else if (secret) {
		kl_window_text_context(state->window.kui, NULL, 0U, 0U, KL_TEXT_HINT_HIDDEN | KL_TEXT_HINT_SENSITIVE, KL_TEXT_PURPOSE_PASSWORD);
	} else if (!same_field) {
		kl_window_text_context(state->window.kui, NULL, 0U, 0U, 0U, KL_TEXT_PURPOSE_NORMAL);
	}

	/*
	 * Where its caret is, for the candidates and the on-screen keyboard.
	 * It waits with a context not yet known: the input method would be
	 * given the text told before along with it, which the commit made old.
	 */
	if (known ||
	    secret ||
	    !same_field)
		kl_window_text_cursor(state->window.kui, (int)caret[0], (int)caret[1] + (int)state->top, (int)caret[2], (int)caret[3]);

	/* The text input is on. */
	kl_window_text_input(state->window.kui, 1);
}

/*
 * Tells the front tab's view what the keys type into the window's text input,
 * when that is not what it was told last (a tab come to the front is told
 * then).
 */
static void
shell_text_mode(
	struct shell_state *state)
{
	struct shell_tab *tab;
	unsigned mode;
	int error;

	/* What libkeiland heard from the compositor (direct while the text input is off). */
	tab = state->tab;
	mode = kl_window_text_mode(state->window.kui);
	if (mode == tab->text_mode)
		return;

	/* Told again the next round if the view could not take it. */
	error = browser_view_text_mode(tab->view, mode);
	if (error == 0)
		tab->text_mode = mode;
}

/*
 * Carries out the shell's own shortcuts: Esc leaves a page's full screen,
 * Ctrl+T opens a tab, Ctrl+Shift+T the one closed last again, Ctrl+W closes
 * the front tab (the last closes the window), Ctrl+Tab and Ctrl+Shift+Tab
 * show another tab, Ctrl+Q closes all windows, and Ctrl+L edits the location.  Returns whether the key was one (its press and its release are
 * both the shell's).
 */
static int
shell_shortcut(
	struct shell_state *state,
	const struct shell_event *event)
{
	uint32_t others;
	int error;
	int step;
	int asked;

	/* Esc leaves the page's full screen, and neither its press, its repeats nor its release reach the page. */
	if (event->key == SHELL_KEY_ESCAPE) {
		/* A new press is a new key; the one that left is held until its release. */
		if (event->pressed && !event->repeat)
			state->fullscreen_key = 0;
		if (state->fullscreen_key) {
			if (!event->pressed)
				state->fullscreen_key = 0;
			return 1;
		}

		/* The press that leaves. */
		if (event->pressed && state->fullscreen_told == BROWSER_FULLSCREEN_PAGE) {
			shell_fullscreen_leave(state);
			state->fullscreen_key = 1;
			return 1;
		}
	}

	/* Only the other keys with Control are shortcuts. */
	if ((event->modifiers & SHELL_MOD_CTRL) == 0U)
		return 0;

	/* The keys that open a tab (Control alone) and close the front one, when pressed (a held key repeats neither). */
	others = event->modifiers & (SHELL_MOD_SHIFT | SHELL_MOD_ALT | SHELL_MOD_META);
	if (event->key == SHELL_KEY_T && others == 0U) {
		if (event->pressed && !event->repeat)
			shell_tab_new(state);

		/* Succeeded: the key is the shell's. */
		return 1;
	}

	/* The key that opens the tab closed last again (Control and Shift). */
	if (event->key == SHELL_KEY_T && others == SHELL_MOD_SHIFT) {
		if (event->pressed && !event->repeat)
			shell_closed_open(state);

		/* Succeeded: the key is the shell's. */
		return 1;
	}

	/* The front tab closed. */
	if (event->key == SHELL_KEY_W) {
		if (event->pressed && !event->repeat)
			shell_tab_close(state, state->tab);

		/* Succeeded: the key is the shell's. */
		return 1;
	}

	/* The key that shows the next tab, or with Shift the one before; with one tab it is the page's. */
	if (event->key == KL_KEY_TAB && state->tab_count > 1U) {
		step = 1;
		if ((event->modifiers & SHELL_MOD_SHIFT) != 0U)
			step = -1;

		/* One step for one press. */
		if (event->pressed && !event->repeat)
			shell_tab_cycle(state, step);

		/* Succeeded: the key is the shell's. */
		return 1;
	}

	/* The key that closes all the windows, when pressed; downloads still going are asked about first. */
	if (event->key == SHELL_KEY_Q) {
		if (event->pressed && !event->repeat) {
			asked = shell_quit_ask(state->program, state);
			if (!asked)
				state->program->quitting = 1;
		}

		/* Succeeded: the key is the shell's. */
		return 1;
	}

	/* The key that edits the location, when pressed. */
	if (event->key == SHELL_KEY_L) {
		if (event->pressed) {
			/* The location's field is hidden while the page has the screen. */
			if (state->fullscreen_told == BROWSER_FULLSCREEN_PAGE)
				shell_fullscreen_leave(state);
			error = shell_location_take(state);
			if (error != 0)
				printf("ZBROWSER ERROR location-edit error=%d\n", error);
		}

		/* Its release is the shell's too. */
		return 1;
	}

	/* Any other key with Control is the page's. */
	return 0;
}

/*
 * The view asks for the window to be fullscreen for its page, or to leave it
 * (the view's fullscreen callback); the window's answer is told by
 * shell_fullscreen_round.
 */
static int
shell_fullscreen(
	void *context,
	struct browser_view *view,
	int on)
{
	struct shell_tab *tab;
	struct shell_state *state;
	int front;

	UNUSED_PARAMETER(view);

	/* A tab not in front can neither take the screen nor give it up. */
	front = shell_tab_shown(context);
	if (!front) {
		if (on)
			return EPERM;

		/* Succeeded: nothing to end on a tab behind. */
		return 0;
	}

	/* Leaving: an enter still waited for is given up, and a window that does not have the page's full screen has nothing to leave. */
	tab = context;
	state = tab->window;
	if (!on) {
		if (state->fullscreen_asked) {
			state->fullscreen_asked = 0;
			/* The window is asked out again, and a request before it is back does not take it for the user's. */
			if (!state->fullscreen_before) {
				kl_window_set_fullscreen(state->window.kui, 0);
				state->fullscreen_leaving = 1;
				state->fullscreen_deadline = shell_clock() + SHELL_FULLSCREEN_WAIT_MS;
			}
		}
		if (state->fullscreen_told == BROWSER_FULLSCREEN_PAGE)
			shell_fullscreen_leave(state);

		/* Succeeded: the window is on its way out or was not in. */
		return 0;
	}

	/* Entering: a window already fullscreen (and not on its way out) stays so; one fullscreen for the page was not before. */
	if (state->fullscreen_told != BROWSER_FULLSCREEN_PAGE)
		state->fullscreen_before = kl_window_fullscreen(state->window.kui);
	if (state->fullscreen_leaving)
		state->fullscreen_before = 0;
	if (!state->fullscreen_before)
		kl_window_set_fullscreen(state->window.kui, 1);
	state->fullscreen_asked = 1;
	state->fullscreen_deadline = shell_clock() + SHELL_FULLSCREEN_WAIT_MS;

	/* Succeeded: the window was asked. */
	return 0;
}

/*
 * The view's callback: Tab (Shift+Tab) went past the last (first) element of
 * the page, and the location's field takes the keyboard, as with Ctrl+L.  The
 * news may come after the window moved on, and nothing happens then.
 */
static void
shell_focus_left(
	void *context,
	struct browser_view *view,
	int backward)
{
	struct shell_tab *tab;
	struct shell_state *state;
	int full;
	int error;

	/* The field starts its editing the same way from either end. */
	UNUSED_PARAMETER(backward);

	/* Only the page shown, and only while no switch of tabs is taking it away. */
	tab = context;
	state = tab->window;
	if (state->switching || view != state->tab->view)
		return;

	/* A window without the keyboard has none to give to its field, and one that closes has no field. */
	if (!state->focused || state->window.closed)
		return;

	/* A fullscreen window, or one asked to be, shows no titlebar; a Tab does not end the page's full screen. */
	full = kl_window_fullscreen(state->window.kui);
	if (full || state->fullscreen_asked)
		return;

	/* A second end reached before the field took the keys leaves its editing as it is. */
	if (state->location_blurred)
		return;

	/* Without a titlebar there is no field: the next Tab starts from that end of the page. */
	error = shell_location_take(state);
	if (error != 0 && error != ENOTSUP) {
		printf("ZBROWSER ERROR location-edit error=%d\n", error);
		fflush(stdout);
	}
}

/* Leaves the page's full screen: the window is asked out without waiting for the page, whose script may be stopped. */
static void
shell_fullscreen_leave(
	struct shell_state *state)
{
	/* A window fullscreen before the page asked stays so; the page hears it at once. */
	if (state->fullscreen_before) {
		shell_fullscreen_tell(state, BROWSER_FULLSCREEN_WINDOW);
		return;
	}

	/* The window is asked out, and told gone once the compositor says so. */
	kl_window_set_fullscreen(state->window.kui, 0);
	state->fullscreen_leaving = 1;
	state->fullscreen_deadline = shell_clock() + SHELL_FULLSCREEN_WAIT_MS;
}

/*
 * A window's full screen in a round of the loop: what it was asked for that
 * it has done, or did not in time, and a window that entered or left on its
 * own (F11, a swipe), told to the view.  Returns in how many milliseconds to
 * look again (-1: when the window hears from the compositor).
 */
static int
shell_fullscreen_round(
	struct shell_state *state,
	uint64_t now)
{
	enum browser_fullscreen seen;
	int on;

	/* A leave under way: the window left, or did not in time. */
	on = kl_window_fullscreen(state->window.kui);
	if (state->fullscreen_leaving) {
		if (!on) {
			state->fullscreen_leaving = 0;
			shell_fullscreen_tell(state, BROWSER_FULLSCREEN_NONE);
		} else if (now >= state->fullscreen_deadline) {
			state->fullscreen_leaving = 0;
			shell_fullscreen_tell(state, BROWSER_FULLSCREEN_WINDOW);
		}
	}

	/* An enter asked for, answered once a leave before it is over. */
	if (state->fullscreen_asked && !state->fullscreen_leaving) {
		if (on) {
			state->fullscreen_asked = 0;
			shell_fullscreen_tell(state, BROWSER_FULLSCREEN_PAGE);
		} else if (now >= state->fullscreen_deadline) {
			state->fullscreen_asked = 0;
			kl_window_set_fullscreen(state->window.kui, 0);
			browser_view_set_fullscreen(state->tab->view, BROWSER_FULLSCREEN_REFUSED);
		}
	}

	/* What is still waited for is looked at again at its deadline. */
	if (state->fullscreen_asked || state->fullscreen_leaving) {
		if (now >= state->fullscreen_deadline)
			return 0;
		return (int)(state->fullscreen_deadline - now);
	}

	/* The page's full screen ends when the window leaves it on its own. */
	if (state->fullscreen_told == BROWSER_FULLSCREEN_PAGE) {
		if (!on)
			shell_fullscreen_tell(state, BROWSER_FULLSCREEN_NONE);
		return -1;
	}

	/* A window fullscreen by the user's own choice, or back from it. */
	seen = BROWSER_FULLSCREEN_NONE;
	if (on)
		seen = BROWSER_FULLSCREEN_WINDOW;
	if (seen != state->fullscreen_told)
		shell_fullscreen_tell(state, seen);

	/* Succeeded: the view knows the window's state. */
	return -1;
}

/* Tells the view the window's state. */
static void
shell_fullscreen_tell(
	struct shell_state *state,
	enum browser_fullscreen told)
{
	state->fullscreen_told = told;
	browser_view_set_fullscreen(state->tab->view, told);
}

/*
 * Gives the location's field the keyboard for the keys (Ctrl+L, or Tab past an
 * end of the page) and tells the front page it has lost the focus until the
 * field's editing ends.  Returns 0, or an errno value (ENOTSUP without a
 * titlebar) with the page left as it was.
 */
static int
shell_location_take(
	struct shell_state *state)
{
	int full;
	int error;

	/* The field takes the keyboard. */
	error = shell_titlebar_edit_location(&state->titlebar);
	if (error != 0)
		return error;

	/* A window that stays fullscreen shows no field yet: the page keeps the keys until the titlebar is there. */
	full = kl_window_fullscreen(state->window.kui);
	if (full && !state->fullscreen_leaving)
		return 0;

	/* The page hears it has lost the focus. */
	state->location_blurred = 1;
	(void)browser_view_focus(state->tab->view, 0);

	/* The find bar gives the keyboard up, its text input with it; the page stays without the focus. */
	if (state->find.focused) {
		shell_find_let_go(&state->find);
		shell_find_caret(&state->find, state->window.kui);
	}
	state->find_blurred = 0;

	/* Succeeded: the field has the keyboard. */
	return 0;
}

/* Carries out what was done with the titlebar: back, forward, reload, or the location clicked or edited. */
static void
shell_titlebar_input(
	struct shell_state *state,
	const struct shell_titlebar_event *event)
{
	struct shell_tab *tab;
	const char *left;
	int typing;
	int error;

	/* The location field's text changed: the editing under way belongs to the tab in front as it does. */
	if (event->kind == SHELL_TITLEBAR_TYPED) {
		if (event->id == SHELL_CONTROL_LOCATION)
			shell_titlebar_typing(&state->titlebar, state->tab);
		return;
	}

	/*
	 * The location's editing ended.  A text left there is kept for the tab
	 * it was typed on; Enter and Esc keep none, and Enter opens the URL
	 * typed.
	 */
	if (event->kind == SHELL_TITLEBAR_DONE) {
		if (event->id != SHELL_CONTROL_LOCATION)
			return;

		/* The keyboard is the page's again: the page the keys took it from hears it has the focus. */
		if (state->location_blurred) {
			state->location_blurred = 0;
			if (state->focused)
				(void)browser_view_focus(state->tab->view, 1);
		}

		/* The tab of the editing that ended (none when it closed meanwhile), and whether anything was typed in it. */
		typing = state->titlebar.typing;
		tab = shell_titlebar_typing_end(&state->titlebar, state->tab);
		left = NULL;
		if (event->detail == KL_TEXT_LEFT)
			left = event->text;

		/* An empty end of a field nothing was typed into. */
		if (!typing &&
		    event->detail == KL_TEXT_LEFT &&
		    event->text[0] == '\0')
			tab = NULL;
		if (tab != NULL)
			shell_typed_leave(state, tab, left);

		/* Enter opens what was typed. */
		if (event->detail != KL_TEXT_SUBMITTED)
			return;
		shell_follow_typed(state, event->text);
		return;
	}

	/* A control chosen. */
	switch (event->id) {
	case SHELL_CONTROL_BACK:
		shell_go(state, -1);
		break;
	case SHELL_CONTROL_FORWARD:
		shell_go(state, 1);
		break;
	case SHELL_CONTROL_RELOAD:
		shell_reload(state);
		break;
	case SHELL_CONTROL_DOWNLOADS:
		state->card.toggled = 1;
		break;
	case SHELL_CONTROL_CODE:
		/* The sign-in code offered, typed into the page; the titlebar shows the state again. */
		shell_mail_fill(&state->program->mail, state->tab->view, &state->titlebar);
		shell_show_state(state);
		break;
	case SHELL_CONTROL_LOCATION:
		/* A part of the location turns it into the URL's field. */
		error = shell_titlebar_edit_location(&state->titlebar);
		if (error != 0)
			printf("ZBROWSER ERROR location-edit error=%d\n", error);
		break;
	default:
		break;
	}
}

/*
 * Carries out an item of the menu's own, the window's or the one over the
 * page, on the view the window shows now (Back, Forward and Reload come as
 * the titlebar's).
 */
static void
shell_menu_input(
	struct shell_state *state,
	uint32_t item)
{
	const struct bookmark *found;
	int fullscreen;
	int asked;

	/* The line that tells which item was chosen. */
	printf("ZBROWSER MENU chosen=%u\n", (unsigned)item);
	fflush(stdout);

	/* Each item to what it does. */
	switch (item) {
	case SHELL_MENU_TAB_NEW:
		shell_tab_new(state);
		break;
	case SHELL_MENU_TAB_REOPEN:
		shell_closed_open(state);
		break;
	case SHELL_MENU_CLOSE:
		shell_tab_close(state, state->tab);
		break;
	case SHELL_MENU_QUIT:
		asked = shell_quit_ask(state->program, state);
		if (!asked)
			state->program->quitting = 1;
		break;
	case SHELL_MENU_DOWNLOADS:
		state->card.toggled = 1;
		break;
	case SHELL_MENU_FIND:
		/* The find bar comes out with the keyboard, unless a card covers the page. */
		if (!state->prompt.shown) {
			shell_find_ask(&state->find, 0);
			shell_find_follow(state);
		}
		break;
	case SHELL_MENU_HISTORY:
		shell_library_show(state->program, state, 0);
		break;
	case SHELL_MENU_BOOKMARK_ADD:
		shell_bookmark_front(state);
		break;
	case SHELL_MENU_BOOKMARKS:
		shell_library_show(state->program, state, 1);
		break;
	case SHELL_MENU_BOOKMARKS_BAR:
		shell_bar_toggle(state->program);
		break;
	case SHELL_MENU_COPY:
	case SHELL_MENU_CONTEXT_COPY:
		shell_menu_key(state, SHELL_KEY_C);
		break;
	case SHELL_MENU_PASTE:
	case SHELL_MENU_CONTEXT_PASTE:
		shell_menu_key(state, SHELL_KEY_V);
		break;
	case SHELL_MENU_CONTEXT_CUT:
		shell_menu_key(state, SHELL_KEY_X);
		break;
	case SHELL_MENU_CONTEXT_ALL:
		shell_menu_key(state, SHELL_KEY_A);
		break;
	case SHELL_MENU_ZOOM_IN:
		shell_zoom(state, state->tab, 1);
		break;
	case SHELL_MENU_ZOOM_OUT:
		shell_zoom(state, state->tab, -1);
		break;
	case SHELL_MENU_ZOOM_NONE:
		shell_zoom(state, state->tab, 0);
		break;
	case SHELL_MENU_LINK_OPEN:
		shell_link_open(state);
		break;
	case SHELL_MENU_LINK_COPY:
		if (state->menu_link != NULL)
			kl_window_copy(state->window.kui, state->menu_link, strlen(state->menu_link));
		break;
	case SHELL_MENU_FULLSCREEN:
		/* The page's full screen is left; otherwise the window's is turned over. */
		if (state->fullscreen_told == BROWSER_FULLSCREEN_PAGE) {
			shell_fullscreen_leave(state);
			break;
		}
		fullscreen = kl_window_fullscreen(state->window.kui);
		fullscreen = !fullscreen;
		kl_window_set_fullscreen(state->window.kui, fullscreen);
		break;
	case SHELL_MENU_ABOUT:
		shell_prompt_about(&state->prompt, &state->render, shell_clock());
		break;
	default:
		/* A row of the bar's menus opens its bookmark, while it is still there. */
		if (item <= SHELL_BAR_ACTION)
			break;
		found = bookmark_find(&state->program->bookmarks, item - SHELL_BAR_ACTION);
		if (found != NULL && found->url != NULL)
			shell_bar_open(state, found->url, 0);
		break;
	}
}

/*
 * Gives the page Control and a key, pressed and let go, as the keyboard
 * would, so that the page's events and the clipboard behave as they do with
 * the keys.  Control alone is given: a modifier a person still holds is not
 * mixed in.  While a card shows over the page, the page gets no keys.
 */
static void
shell_menu_key(
	struct shell_state *state,
	uint32_t key)
{
	struct shell_event event;

	/* A card over the page keeps the keys from it. */
	if (state->prompt.shown)
		return;

	/* The press. */
	memset(&event, 0, sizeof(event));
	event.type = SHELL_EVENT_KEY;
	event.key = key;
	event.modifiers = SHELL_MOD_CTRL;
	event.pressed = 1;

	/* The find bar with the keyboard takes it and its release, so that copy and paste work in its field. */
	if (state->find.focused) {
		(void)shell_find_input(&state->find, &event, 0, shell_clock());
		event.pressed = 0;
		(void)shell_find_input(&state->find, &event, 0, shell_clock());
		return;
	}
	shell_key(state, &event);

	/* And its release. */
	event.pressed = 0;
	shell_key(state, &event);
}

/*
 * Shows the menu over the page a view asked for, at the place pressed, when
 * that view's tab is still in front and no card covers its page; only the
 * last one asked since the last time is shown.  A right button still held is
 * given up, since the menu takes the pointer and its release never comes.
 */
static void
shell_menu_ask(
	struct shell_state *state)
{
	const char *url;
	int x;
	int y;
	int error;

	/* Nothing was asked for. */
	if (!state->menu_asked)
		return;
	state->menu_asked = 0;

	/* Only over the page that was pressed, with no card over it. */
	if (state->menu_tab != state->tab || state->prompt.shown)
		return;

	/* At the page's point in the window, which is below the row of tabs. */
	x = (int)state->menu_x;
	y = (int)state->menu_y + (int)state->top;
	url = shell_string(browser_view_url(state->tab->view));
	error = shell_menu_context(&state->menu, state->menu_edits, state->menu_link, url, x, y);
	if (error != 0) {
		printf("ZBROWSER MENU context none errno=%d\n", error);
		fflush(stdout);
		return;
	}

	/* A right press still held is given up with no click, so the page does not wait for its release. */
	if ((state->held_buttons & (1U << BROWSER_BUTTON_SECONDARY)) != 0U) {
		(void)browser_view_cancel_press(state->tab->view);
		state->held_buttons &= ~(1U << BROWSER_BUTTON_SECONDARY);
	}

	/* The line that tells what was offered, and where. */
	printf("ZBROWSER MENU context edits=%u x=%d y=%d\n", state->menu_edits, x, y);
	fflush(stdout);
}

/* Shows the page some steps back or forward, or the same page again (0, a reload). */
static void
shell_go(
	struct shell_state *state,
	int steps)
{
	/* A move in the history gives up what was typed and left. */
	shell_typed_leave(state, state->tab, NULL);

	/* A failure was reported by the load callback; the history stays where it was. */
	(void)browser_view_go(state->tab->view, steps);
}

/*
 * Reloads the page shown; the page that says why the start page did not
 * open tries that start page again instead, resolved as the
 * command line's was.
 */
static void
shell_reload(
	struct shell_state *state)
{
	int shown;

	/* A reload gives up what was typed and left. */
	shell_typed_leave(state, state->tab, NULL);

	/* The start page again in the place of the page that says why it did not open (a failure is reported by the load callback). */
	shown = shell_failure_shown(state->tab);
	if (shown) {
		(void)browser_view_load(state->tab->view, state->tab->failure_location);
		return;
	}

	/* Any other page, from the history's step shown. */
	shell_go(state, 0);
}

/* Opens a typed location, resolved against the page shown, as a new step. */
static void
shell_follow(
	struct shell_state *state,
	const char *target)
{
	int error;
	char url_room[SHELL_LOG_URL_ROOM];
	const char *said;

	/* The view's navigation; a location that does not resolve is reported here. */
	error = browser_view_follow(state->tab->view, target);
	if (error == EINVAL) {
		said = shell_log_url(url_room, target);
		printf("ZBROWSER ERROR follow target=%s error=%s\n", said, wb_os_error_text(error));
		fflush(stdout);
	}
}

/*
 * Opens what was typed into the URL's field (a later start's URL is resolved
 * the same way, and opens in shell_open_handed's tab or window).  What it
 * means is shell_location_typed's: a host name is a site, an absolute path
 * a local file, a URL as it is and anything else a search, so that the page
 * shown does not make a link of it; the location opened is always absolute.
 * Nothing typed opens nothing and leaves the field's text.
 */
static void
shell_follow_typed(
	struct shell_state *state,
	const char *typed)
{
	char *location;
	int error;

	/* What was typed, as an absolute location. */
	error = shell_typed_location(state, typed, &location);
	if (error != 0)
		return;

	/* Opened as a new step of the page shown. */
	shell_follow(state, location);
	free(location);
}

/*
 * Resolves typed words into an absolute location (shell_location_typed, with
 * the front tab's search) and writes the line the tests read.  Returns 0 with
 * the location in *location, which the caller frees, or an error after
 * saying why.
 */
static int
shell_typed_location(
	struct shell_state *state,
	const char *typed,
	char **location)
{
	enum shell_typed_kind kind;
	int error;
	char url_room[SHELL_LOG_URL_ROOM];
	char room[SHELL_LOG_TEXT_ROOM];
	const char *said;
	char *out;

	/* Room for the longest location that can come of it. */
	kind = SHELL_TYPED_NONE;
	error = ENOMEM;
	out = malloc(SHELL_LOCATION_OUT_MAX);

	/* The location meant. */
	if (out != NULL)
		error = shell_location_typed(typed, state->tab->search, out, SHELL_LOCATION_OUT_MAX, &kind);
	if (error != 0) {
		said = shell_log_text(room, typed);
		printf("ZBROWSER ERROR location typed=%s error=%s\n", said, wb_os_error_text(error));
		fflush(stdout);
		free(out);
		return error;
	}

	/* What it was taken for. */
	said = shell_log_url(url_room, out);
	printf("ZBROWSER location typed=%s url=%s\n", shell_location_kind_name(kind), said);
	fflush(stdout);

	/* Succeeded: the location. */
	*location = out;
	return 0;
}

/* Opens what a later start handed over in a new tab of the window, as if typed, or in a window of its own when that window holds its most tabs. */
static void
shell_open_handed(
	struct shell_state *state,
	const char *typed)
{
	struct shell_open open;
	char *location;
	int error;

	/* The location meant. */
	error = shell_typed_location(state, typed, &location);
	if (error != 0)
		return;

	/* A new tab whose first page it is. */
	memset(&open, 0, sizeof(open));
	open.url = location;
	open.typed = 1;
	error = shell_tab_open(state, &open, NULL);
	if (error == ENOSPC) {
		shell_open_overflow(state, location);
		free(location);
		return;
	}
	free(location);

	/* Another failure is said. */
	if (error != 0) {
		printf("ZBROWSER ERROR tab-open error=%s\n", wb_os_error_text(error));
		fflush(stdout);
	}
}

/*
 * Starts the drawing thread at the window's size: with the presenter's GPU,
 * whose Wayland configures of a new size it acknowledges itself before the
 * first frame of the size (and on Windows hears every size of a resize's
 * modal loop), or with the CPU.  Returns 0, or 1 after saying why not.
 */
static int
shell_render_up(
	struct shell_state *state)
{
	struct shell_present *present;
	int error;

	/* The size to draw at. */
	shell_render_resize(&state->render, state->width, state->height, 0, 0U);

	/* The GPU's frames are presented by the drawing thread: the window leaves a new size's configure to it. */
	present = NULL;
	if (!state->use_cpu) {
		present = &state->present;
		error = kl_window_set_configure_deferred(state->window.kui, 1);
		if (error != 0 && error != ENOTSUP) {
			printf("ZBROWSER ERROR configure-deferred error=%d\n", error);
			fflush(stdout);
		}
	}

	/* The sizes of a resize the window's thread is held in (Windows' modal loop). */
	kl_window_on_resize(state->window.kui, shell_resize_live, state);

	/* The thread, whose acknowledgements the window carries out. */
	state->window.render = &state->render;
	error = shell_render_start(&state->render, state->tab->view, state->window.kui, present, shell_wake, state->program);
	if (error != 0) {
		state->window.render = NULL;
		fprintf(stderr, "browser: cannot start drawing: %s\n", wb_os_error_text(error));
		return 1;
	}

	/* Succeeded: the page is drawn from now on. */
	return 0;
}

/*
 * Carries out what the drawing thread did since: the CPU's frame drawn
 * last, shown in the window, and the GPU's frames presented, told in FRAME
 * lines.  Returns 0, 1 when the drawing failed (the window closes), or 2
 * when a frame waits for the window to take it (the caller tries again
 * soon).
 */
static int
shell_frames(
	struct shell_state *state)
{
	unsigned long shown;
	uint32_t width;
	uint32_t height;
	uint64_t shown_us;
	double drawn;
	int failed;
	int status;

	/* How the drawing goes. */
	failed = shell_render_status(&state->render, &shown, &width, &height, &drawn, &shown_us);
	if (failed)
		return 1;

	/* The CPU's frame, shown here (libkeiland's shared memory is the window's thread's). */
	if (state->use_cpu) {
		status = shell_cpu_frame(state);
		if (status != 0)
			return status;

		/* The video's pictures that came since, shown under the window; a layer that waits for its hole asks for the frame to be drawn again. */
		if (shell_video_cpu_step(&state->video))
			shell_render_redraw(&state->render);
		return 0;
	}

	/* The GPU's frames, presented by the drawing thread: the line the tests read, for the last. */
	if (shown != state->frames_seen) {
		state->frames_seen = shown;
		shell_frame_line(state, width, height, drawn, shown, shown_us);
	}

	/* Succeeded: the window shows what was drawn. */
	return 0;
}

/*
 * Shows the CPU's frame the drawing thread drew last, unless it is of an
 * old size.  Returns 0, 1 on failure, or 2 when the window cannot take the
 * frame yet (the compositor still holds the memory).
 */
static int
shell_cpu_frame(
	struct shell_state *state)
{
	struct shell_cpu_frame *frame;
	int dropped;
	int fresh;
	int error;

	/* The frame drawn last, or the one that waits still. */
	frame = shell_render_cpu_frame(&state->render, &fresh);
	if (fresh)
		state->cpu_waiting = 1;
	if (!state->cpu_waiting)
		return 0;

	/* Shown; an old size's is dropped (the drawing thread draws the new size). */
	error = shell_cpu_show(&state->cpu, &state->window, &state->video, frame, &dropped);
	if (error == EAGAIN || error == EBUSY)
		return 2;
	state->cpu_waiting = 0;
	if (error != 0) {
		fprintf(stderr, "browser: cannot draw a frame: %s\n", wb_os_error_text(error));
		return 1;
	}

	/* Ends the round without a present when the frame was dropped. */
	if (dropped)
		return 0;

	/* The page's animation frames run on the present, the frame is counted with the bytes it copied into the window's memory, and the line the tests read. */
	browser_view_presented(state->tab->view, 0);
	shell_render_presented(&state->render, (uint64_t)frame->width * (uint64_t)frame->height * 4U);
	state->frames_seen++;
	shell_frame_line(state, frame->width, frame->height, frame->drawn, state->frames_seen, frame->drawn_us);

	/* Succeeded: the frame is in the window. */
	return 0;
}

/*
 * Writes the FRAME line the tests read, for a frame shown at a size: the
 * scroll the view published, the scroll the frame was drawn at, the
 * number of the present (a line the window's thread wrote late stands for
 * several) and the time it was presented.
 */
static void
shell_frame_line(
	struct shell_state *state,
	uint32_t width,
	uint32_t height,
	double drawn,
	unsigned long count,
	uint64_t time_us)
{
	/* The scroll the view published, the one drawn, the present's number and time, and the frame's size (the first window's). */
	if (state->id != 0U)
		return;
	printf("ZBROWSER FRAME scroll=%.0f drawn=%.0f n=%lu t=%llu width=%u height=%u\n", browser_view_scroll_y(state->tab->view),
	    drawn, count, (unsigned long long)time_us, (unsigned)width, (unsigned)height);
	fflush(stdout);
}

/*
 * Opens the window and the presenter that shows the page in it: the
 * window's own Vulkan, or the CPU's when the options ask for it or Vulkan
 * cannot show the window (said in one line).  The arrivals of mail and the
 * view's wakes start with the first window.
 * Returns 0, or 1 after saying why not.
 */
static int
shell_surface_open(
	struct shell_state *state,
	const struct shell_options *options)
{
	VkResult result;
	unsigned present;
	int status;

	/* The window for the way asked for. */
	present = KL_PRESENT_NONE;
	if (options->no_gpu)
		present = KL_PRESENT_SHM;
	status = shell_window_up(state, options, present);
	if (status != 0)
		return 1;

	/* The arrivals of mail with their sign-in codes, offered in the first window's titlebar (a compositor without them leaves the browser without codes). */
	if (state->id == 0U)
		shell_mail_open(&state->program->mail, state->window.app);

	/* The codes are offered in one window: the first, or one made after all the others had gone. */
	if (state->program->mail_window == NULL)
		state->program->mail_window = state;

	/* The requests for a security key post their wakes to the application too. */
	shell_keys_open(&state->keys, state->window.app);

	/* The view's wakes go to the application from now on; what came before is taken at once. */
	if (state->id == 0U)
		portable_atomic_store(&state->program->wake_app, state->window.app, PORTABLE_RELEASE);
	browser_view_process(state->tab->view);

	/* The Vulkan presenter in the window. */
	if (!options->no_gpu) {
		result = shell_present_retried(state, state->tab->view, 1);
		if (result == VK_SUCCESS) {
			state->width = state->present.extent.width;
			state->height = state->present.extent.height;
			state->row_copy = state->present.copy;
			return 0;
		}

		/* Vulkan cannot show this window: its objects go, and a window of the CPU's way replaces it. */
		fprintf(stderr, "browser: cannot draw with the GPU: %s failed (%d): drawing with the CPU\n", state->present.operation, (int)result);
		status = shell_surface_fallback(state);
		return status;
	}

	/* The CPU presenter's memory. */
	status = shell_surface_cpu(state);
	return status;
}

/*
 * Opens the window's Vulkan for a view (opening), or lends it to the view.
 * Out of memory, which may pass: what was made for it goes, and it is tried
 * again after a wait, twice as long each time.  Returns the last result.
 */
static VkResult
shell_present_retried(
	struct shell_state *state,
	struct browser_view *view,
	int opening)
{
	VkResult result;
	unsigned wait;

	/* Each try, until one succeeds or fails for another reason, or the waits are used up. */
	for (wait = SHELL_GPU_RETRY_MIN_MS; ; wait *= 2U) {
		if (opening)
			result = shell_present_open(&state->present, &state->window, view, !state->program->options.no_video_layer);
		else
			result = shell_present_attach(&state->present, view);

		/* Done unless the memory may come back and waits are left. */
		if (!shell_present_memory_error(result) || wait > SHELL_GPU_RETRY_MAX_MS)
			break;

		/* What was made goes, and it is tried again after the wait. */
		fprintf(stderr, "browser: no memory to draw with the GPU: %s failed (%d): tried again in %u ms\n", state->present.operation, (int)result, wait);
		if (opening)
			shell_present_close(&state->present, view);
		else
			shell_present_detach(&state->present, view);

		/* The wait before the next try. */
		kl_thread_sleep(wait);
	}

	/* Reports the last try's result. */
	return result;
}

/*
 * Replaces a window Vulkan cannot show with one of the CPU's way (what the
 * GPU made goes, with the window and its titlebar and menu).  Returns 0, or
 * 1 after saying why not.
 */
static int
shell_surface_fallback(
	struct shell_state *state)
{
	int status;

	/* No GPU comes to this window's views: a script that waits for one goes on. */
	browser_expect_gpu(0);

	/* A code offered in the titlebar is taken back before it goes. */
	if (state == state->program->mail_window)
		shell_mail_move(&state->program->mail, &state->titlebar);

	/* The presenter and the window. */
	shell_present_close(&state->present, state->tab->view);
	shell_menu_close(&state->menu);
	shell_titlebar_close(&state->titlebar);

	/* The pages' requests that wait on this window are answered, as cancelled, and what was held on it is forgotten. */
	shell_keys_abort(&state->keys, NULL);
	shell_files_abort(&state->files, NULL);
	shell_prompt_dismiss(&state->prompt, &state->render);
	shell_prompt_resubmit_dismiss(&state->prompt, &state->render, NULL, 0);
	shell_clipboard_fail(&state->clipboard, state->window.kui);
	shell_held_forget(state, SHELL_FORGET_ALL);

	/* The window's queue goes with it, but for a later start's URLs. */
	shell_open_rescue(state);
	shell_window_drop(&state->window);

	/* A window of shared memory in its place. */
	status = shell_window_up(state, &state->program->options, KL_PRESENT_SHM);
	if (status != 0)
		return 1;

	/* The CPU presenter's memory. */
	status = shell_surface_cpu(state);
	return status;
}

/* Makes the CPU presenter's memory at the window's size.  Returns 0, or 1 after saying why not. */
static int
shell_surface_cpu(
	struct shell_state *state)
{
	int error;

	/* The frames are drawn by the CPU from now on. */
	state->use_cpu = 1;
	error = shell_cpu_open(&state->cpu, &state->window);
	if (error != 0) {
		fprintf(stderr, "browser: cannot draw in the window: %s\n", wb_os_error_text(error));
		return 1;
	}
	state->width = state->cpu.width;
	state->height = state->cpu.height;

	/* Succeeded: pages can be shown. */
	return 0;
}

/* Makes the window for a way of showing frames, with the page's title and the compositor's titlebar. Returns 0, or 1 after saying why not. */
static int
shell_window_up(
	struct shell_state *state,
	const struct shell_options *options,
	unsigned present)
{
	const char *title;
	uint32_t width;
	uint32_t height;
	int fullscreen;
	int status;
	int error;

	/* The page's title, or the program's name before the page has one. */
	title = shell_string(browser_view_title(state->tab->view));
	if (title[0] == '\0')
		title = SHELL_PRODUCT_NAME;

	/* The size the options give, or the one a popup window was asked for at. */
	width = state->open_width != 0U ? state->open_width : options->width;
	height = state->open_height != 0U ? state->open_height : options->height;

	/* The window, with the title. */
	status = shell_window_open(&state->window, state->program->app, width, height, title, present);
	if (status != 0) {
		fprintf(stderr, "browser: cannot open a window: %s\n", wb_os_error_text(errno));
		return 1;
	}

	/* The pastes of the window answer the view's reads of the clipboard. */
	state->window.clipboard = &state->clipboard;

	/* The compositor's titlebar with the browser's controls (a compositor without it leaves the plain titlebar). */
	error = shell_titlebar_open(&state->titlebar, &state->window);
	if (error != 0) {
		printf("ZBROWSER ERROR titlebar error=%d\n", error);
		shell_titlebar_close(&state->titlebar);
	}

	/* The window's menu; a compositor without the System Menu (ENOTSUP) leaves the window without one. */
	fullscreen = kl_window_fullscreen(state->window.kui);
	error = shell_menu_open(&state->menu, &state->window, fullscreen);
	if (error == 0) {
		printf("ZBROWSER MENU ready\n");
	} else if (error != ENOTSUP) {
		printf("ZBROWSER ERROR menu error=%d\n", error);
	}

	/* Succeeded: the window is up. */
	return 0;
}

/*
 * Gives the drawing thread the window's new size: the CPU's frames at the
 * size libkeiland shows, or the swapchain at the window's with the
 * configure that waits for the first frame of it (Wayland).  Says why on
 * failure.  Returns 0, or 1.
 */
static int
shell_surface_resize(
	struct shell_state *state)
{
	struct kl_window_configure configure;
	int taken;
	int error;

	/* The CPU's frames at the new size, shown by this thread. */
	if (state->use_cpu) {
		error = shell_cpu_resize(&state->cpu, &state->window);
		if (error != 0) {
			fprintf(stderr, "browser: cannot resize: %s\n", wb_os_error_text(error));
			return 1;
		}
		state->width = state->cpu.width;
		state->height = state->cpu.height;
		shell_render_resize(&state->render, state->width, state->height, 0, 0U);
		return 0;
	}

	/* The configure of the new size, which the drawing thread acknowledges (none on a system without configures). */
	memset(&configure, 0, sizeof(configure));
	taken = 0;
	error = kl_window_configure_take(state->window.kui, &configure);
	if (error == 0)
		taken = 1;

	/* The swapchain at the window's size, made by the drawing thread. */
	state->width = state->window.width;
	state->height = state->window.height;
	shell_render_resize(&state->render, state->width, state->height, taken, configure.serial);

	/* Succeeded: the next frame is shown at the new size. */
	return 0;
}

/*
 * The window's size during a resize that holds the window's thread
 * (Windows' modal loop, kl_window_on_resize), on the window's thread: the
 * page laid out at it and drawn at it by the drawing thread (the GPU's
 * way; the CPU's frames are shown by the window's thread, after the loop).
 */
static void
shell_resize_live(
	void *data,
	uint32_t width,
	uint32_t height)
{
	struct shell_state *state;
	uint32_t top;
	uint32_t row_top;

	/* The GPU's way draws at the new size (the CPU's takes its frames' later). */
	state = data;
	state->window.scale = kl_window_scale(state->window.kui);
	if (!state->use_cpu) {
		state->width = width;
		state->height = height;
	}

	/* The view lays the page out at the size less the rows, at the scale the window has now (a command queued for its thread). */
	top = shell_content_top(state, height, &row_top);
	top = shell_row_prepare(state, row_top, top);
	(void)browser_view_resize_scaled(state->tab->view, width, height - top, shell_view_scale(state->window.scale, state->tab->zoom));
	state->top = top;

	/* The drawing thread draws at it, with the question's card placed in it. */
	if (state->use_cpu)
		return;

	/* The row and the frames at the new size. */
	shell_row_draw(state);
	shell_render_resize(&state->render, width, height, 0, 0U);
	shell_prompt_resize(&state->prompt, &state->render, width, height, state->window.scale, shell_clock());
}

/*
 * Makes the engine's instance over the files backend in the program's data
 * directory (kl_app_storage_directory: $XDG_DATA_HOME/keiland/browser, or
 * ~/.local/share/keiland/browser, where the localStorage of earlier versions
 * is), wrapped as the system wraps it (shell_storage_wrap).  When the
 * directory cannot be used (no home, or another browser holds it), the
 * instance keeps nothing and one line says why.  Returns 0
 * or the instance's error.
 */
static int
shell_instance(
	struct kl_app *app,
	struct shell_downloads *downloads,
	struct browser_instance **instance)
{
	struct browser_instance_options options;
	const struct browser_storage_calls *calls;
	char directory[SHELL_DIRECTORY_MAX];
	void *context;
	int error;

	/* The data directory of the application. */
	error = kl_app_storage_directory(app, directory, sizeof(directory));

	/* The files backend over it; without it the instance remembers nothing. */
	calls = NULL;
	context = NULL;
	if (error != 0) {
		fprintf(stderr, "browser: no data directory: cookies and localStorage are not kept\n");
	} else {
		error = browser_storage_files_open(directory, &calls, &context);
		if (error != 0) {
			fprintf(stderr, "browser: cannot use %s: %s: cookies and localStorage are not kept\n", directory, wb_os_error_text(error));
			calls = NULL;
			context = NULL;
		}
	}

	/* The system's wrapping of the backend (the cookies encrypted on Windows). */
	if (calls != NULL) {
		error = shell_storage_wrap(&calls, &context);
		if (error != 0)
			fprintf(stderr, "browser: cannot protect the storage: %s: cookies and localStorage are not kept\n", strerror(error));
	}

	/* The folder downloads are saved in; without a home nothing is saved. */
	error = shell_downloads_folder(downloads->folder, sizeof(downloads->folder));
	if (error != 0)
		fprintf(stderr, "browser: no downloads folder: %s: files are not saved\n", wb_os_error_text(error));

	/* The instance, which owns the backend from now on. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.storage = calls;
	options.storage_context = context;
	if (downloads->folder[0] != '\0') {
		options.download_folder = downloads->folder;
		options.download_wake = shell_downloads_wake;
		options.download_wake_context = downloads;
	}
	error = browser_instance_create(&options, instance);
	if (error != 0)
		return error;
	downloads->instance = *instance;

	/* Succeeded: the views may be made with it. */
	return 0;
}

/*
 * Releases the window's own parts, in this order: the drawing thread
 * (stopped while the application's events are still taken), the question
 * it drew the card of, the video, the presenter whose surface is the window's,
 * the menu and the titlebar, the requests for a security key, the window itself, the
 * tabs with their views and the fingers, and what the drawing thread kept.  What the whole
 * program holds (the application, the instance, the diagnostic clock, the
 * script of input and the offer of codes) is not the window's.
 */
static void
shell_release(
	struct shell_state *state)
{
	struct shell_open *open;

	/* A request that waits from this window opens in a window of its own. */
	for (open = state->program->opens; open != NULL; open = open->next) {
		if (open->from_window == state)
			open->from_window = NULL;
	}

	/* The reads of the clipboard, whose pastes are let go while the window is there; the view hears no more of them but the answer of a card that goes here. */
	state->window.clipboard = NULL;
	shell_prompt_dismiss(&state->prompt, &state->render);
	shell_prompt_resubmit_dismiss(&state->prompt, &state->render, NULL, 0);
	shell_clipboard_close(&state->clipboard, state->window.kui);

	/* The drawing thread, stopped before what it draws with goes, the row of tabs and the question it drew. */
	shell_render_stop(&state->render, shell_pump, state->program);
	state->window.render = NULL;
	shell_tabs_release(&state->row);
	shell_bar_release(&state->bar);
	free(state->strip);
	shell_prompt_close(&state->prompt);
	shell_notice_close(&state->notice);
	shell_find_close(&state->find);
	shell_downloads_card_close(&state->card);

	/* The pictures of the video the CPU's frames still hold, and the window's video, before the presenter and the window it is shown in. */
	shell_render_video_release(&state->render);
	state->window.video = NULL;
	shell_video_close(&state->video);

	/* The presenter before the window whose surface it draws. */
	shell_present_close(&state->present, state->tab->view);
	shell_cpu_close(&state->cpu);

	/* The menu and the titlebar before the window they belong to. */
	shell_menu_close(&state->menu);
	free(state->menu_link);
	state->menu_link = NULL;
	shell_titlebar_close(&state->titlebar);

	/* A file chooser open over the window, which closes before the window goes. */
	shell_files_abort(&state->files, NULL);

	/* The requests for a security key, which stop before the window goes. */
	shell_keys_close(&state->keys);

	/* A later start's URLs still queued (before or while the drawing stopped) open in a window of their own. */
	shell_open_rescue(state);

	/* The window goes from the screen first; the application stays while the views' threads may post to it. */
	shell_window_drop(&state->window);

	/* The tabs, each with its view (its page, history, threads and network), and the fingers that moved the one shown. */
	while (state->tabs != NULL)
		shell_tab_destroy(state->tabs);
	shell_touch_close(&state->touch);

	/* What the drawing thread kept, once the views that woke it are gone. */
	shell_render_close(&state->render);
}

/* The view's callback: a script changed the title, which the window shows. */
static void
shell_title(
	void *context,
	struct browser_view *view,
	const char *title)
{
	struct shell_tab *tab;
	struct shell_state *state;
	int front;

	/* The row's name of the tab, and the window's title, once the window is up, for the tab it shows. */
	tab = context;
	state = tab->window;
	shell_tab_label(tab, title, browser_view_url(view));
	front = shell_tab_shown(tab);
	if (state->ready && front)
		shell_window_title(&state->window, shell_string(title));
}

/* The view's callback: a page became the one shown (the first page is shown once the window is up). */
static void
shell_committed(
	void *context,
	struct browser_view *view)
{
	struct shell_tab *tab;
	struct shell_state *state;
	int front;

	/* A page is shown: a later failure is the page's, not the start's. */
	UNUSED_PARAMETER(view);
	tab = context;
	state = tab->window;
	tab->started = 1;

	/* The script of input, which may wait for a page to be shown (in the window it is for, its front tab). */
	front = shell_tab_shown(tab);
	if (state->program->autopilot != NULL && state == shell_autopilot_window(state->program) && front)
		shell_autopilot_committed(state->program->autopilot);

	/* The page that says why the start page did not open, shown: its location as the view keeps it tells later that it is shown. */
	if (tab->failure_wanted) {
		tab->failure_wanted = 0;
		free(tab->failure_page);
		tab->failure_page = strdup(shell_string(browser_view_url(tab->view)));
	}

	/* The title, the NAVIGATE line and the titlebar (with the page's location: no load is under way now), for the tab shown. */
	free(tab->loading);
	tab->loading = NULL;
	shell_tab_label(tab, browser_view_title(tab->view), browser_view_url(tab->view));
	front = shell_tab_shown(tab);
	if (state->ready && front)
		shell_show_state(state);

	/* Another page, whose scroll the fingers take over. */
	tab->page_number = ++state->program->page_numbers;
}

/* The view's callback: a load started (LOADING), was stopped (STOPPED) or failed (ERROR). */
static void
shell_load(
	void *context,
	struct browser_view *view,
	enum browser_load_state state,
	const char *url,
	int error,
	const char *reason)
{
	struct shell_tab *tab;
	struct shell_state *shell;
	int failed;
	int front;
	int kept;
	char url_room[SHELL_LOG_URL_ROOM];
	const char *url_said;
	const char *location;

	/* The line the tests read. */
	UNUSED_PARAMETER(view);
	tab = context;
	shell = tab->window;
	if (state == BROWSER_LOAD_STARTED) {
		url_said = shell_log_url(url_room, url);
		printf("ZBROWSER LOADING url=%s\n", url_said);
	}
	if (state == BROWSER_LOAD_STOPPED) {
		url_said = shell_log_url(url_room, url);
		printf("ZBROWSER STOPPED url=%s\n", url_said);
	}
	if (state == BROWSER_LOAD_FAILED) {
		url_said = shell_log_origin(url_room, url);
		printf("ZBROWSER ERROR load path=%s error=%s tls=%s\n", url_said, wb_os_error_text(error), reason);
	}
	fflush(stdout);

	/* The script of input, which may wait for the load to end (in the window it is for, its front tab). */
	front = shell_tab_shown(tab);
	if (shell->program->autopilot != NULL && shell == shell_autopilot_window(shell->program) && front)
		shell_autopilot_load(shell->program->autopilot, state);

	/* The reason of a failure, kept for the page that says why the start page did not open (cut to what fits). */
	if (state == BROWSER_LOAD_FAILED)
		snprintf(tab->load_failure, sizeof(tab->load_failure), "%s", reason);

	/*
	 * The page that says why: for the start page that failed before any
	 * page was shown, once, and for a later page that could not
	 * be opened, as a new step after the page shown, unless one is coming
	 * already.
	 */
	failed = 0;
	if (state == BROWSER_LOAD_FAILED && !tab->started && tab->failure_location == NULL) {
		/* The start page as it was given, unless the load that failed came after that one was stopped. */
		location = tab->start;
		if (tab->start_stopped && url != NULL && url[0] != '\0')
			location = url;
		failed = shell_open_failure(tab, location, error);
	} else if (state == BROWSER_LOAD_FAILED && tab->started && !tab->failure_wanted && shell_failure_for(url)) {
		failed = shell_open_failure(tab, url, error);
	}
	if (failed != 0) {
		printf("ZBROWSER ERROR failure-page error=%s\n", wb_os_error_text(failed));
		fflush(stdout);
	}

	/* The first load, stopped before it showed a page: its location stays, for the person to see and to load again. */
	kept = 0;
	if (state == BROWSER_LOAD_STOPPED && !tab->started) {
		tab->start_stopped = 1;
		kept = 1;
	}

	/* The titlebar shows the location of a load as it starts, and the page's again when it stops or fails; the row's name follows it. */
	free(tab->loading);
	tab->loading = NULL;
	if (state == BROWSER_LOAD_STARTED || kept) {
		/* Without memory the titlebar keeps the page's location. */
		if (url != NULL && url[0] != '\0')
			tab->loading = strdup(url);
		shell_tab_label(tab, NULL, url);
	} else {
		shell_tab_label(tab, browser_view_title(tab->view), browser_view_url(tab->view));
	}

	/* A first load that became a download leaves no page for its tab. */
	if (state == BROWSER_LOAD_DOWNLOADED && !tab->started)
		shell_download_leave(shell, tab);

	/* The front tab's title is the window's. */
	if (shell->ready && front)
		shell_show_titlebar(shell);
}

/* The view's callback: a click opens a link, which the shell allows (and writes the LINK line). */
static enum browser_policy
shell_link(
	void *context,
	struct browser_view *view,
	const char *href)
{
	char url_room[SHELL_LOG_URL_ROOM];
	const char *said;

	/* The line the tests read. */
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(view);
	said = shell_log_url(url_room, href);
	printf("ZBROWSER LINK href=%s\n", said);
	fflush(stdout);

	/* The view follows it. */
	return BROWSER_POLICY_ALLOW;
}

/*
 * The view's callback: a page's console line, as a CONSOLE line of the
 * diagnostic interface; where the lines hide the texts, its kind of error,
 * place and length alone.
 */
static void
shell_console(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	struct shell_tab *tab;
	struct shell_state *shell;
	char room[SHELL_LOG_CONSOLE_ROOM];
	const char *said;
	int said_length;
	int shown;

	/* What is said of the text. */
	UNUSED_PARAMETER(view);
	tab = context;
	shell = tab->window;
	said = text;
	said_length = (int)length;
	shown = shell_log_shown();
	if (!shown) {
		said = shell_log_console(room, text, length);
		said_length = (int)strlen(said);
	}

	/* The level's number and the text (the line of another window than the first names the window). */
	if (shell->id == 0U) {
		printf("ZBROWSER CONSOLE level=%d %.*s\n", level, said_length, said);
	} else {
		printf("ZBROWSER CONSOLE level=%d window=%u %.*s\n", level, shell->id, said_length, said);
	}
	fflush(stdout);

	/* The script of input takes the places of the page's elements from the lines the pages' loggers write. */
	if (shell->program->autopilot != NULL)
		shell_autopilot_rect(shell->program->autopilot, text, length);
}

/*
 * The view's wake, on the view's threads, and the drawing thread's: posts
 * an event to the application, which ends the main loop's wait (the loop
 * takes what the view published and what the drawing thread drew after
 * each dispatch).  Before the window is up, or when the post fails,
 * the main loop is told to run the view without waiting.
 */
static void
shell_wake(
	void *context)
{
	struct shell_program *program;
	struct kl_app *app;
	int error;

	/* The application, once the first window is up. */
	program = context;
	app = portable_atomic_load(&program->wake_app, PORTABLE_ACQUIRE);
	if (app == NULL) {
		portable_atomic_store(&program->wake_missed, 1, PORTABLE_RELEASE);
		return;
	}

	/* The post that wakes the main loop. */
	error = kl_app_post(app, SHELL_POST_VIEW, NULL);
	if (error != 0)
		portable_atomic_store(&program->wake_missed, 1, PORTABLE_RELEASE);
}

/* The view's callback: a timer's script failed. */
static void
shell_script_error(
	void *context,
	struct browser_view *view,
	int error)
{
	/* The line the tests read. */
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(view);
	printf("ZBROWSER ERROR script error=%s\n", wb_os_error_text(error));
	fflush(stdout);
}

/* The view's callback: the answer about the page's field for one-time codes, which mail asked for. */
static void
shell_field(
	void *context,
	struct browser_view *view,
	int error,
	const float *caret)
{
	struct shell_tab *tab;
	struct shell_state *state;
	int front;

	/* The code typed into the field, or put on the clipboard; the titlebar shows the state again (the codes are offered in one window's only). */
	UNUSED_PARAMETER(caret);
	tab = context;
	state = tab->window;
	if (state != state->program->mail_window)
		return;

	/* Only for the tab in front, whose question is still waited for: a code is never typed into another tab. */
	front = shell_tab_shown(tab);
	if (!front || !state->program->mail.asked)
		return;

	/* The code field's state is shown. */
	shell_mail_field(&state->program->mail, view, &state->titlebar, error);
	shell_show_state(state);
}

/* The view's callback: a page asks for a security key; the system carries the request out over the window, and the main loop answers. */
static void
shell_authenticate(
	void *context,
	struct browser_view *view,
	const struct browser_authenticator_request *request)
{
	struct shell_tab *tab;
	struct shell_state *state;
	struct kl_window *window;
	int front;

	/* The request, or the end of one; a page not shown asks over no window, which refuses it. */
	tab = context;
	state = tab->window;
	front = shell_tab_shown(tab);
	window = NULL;
	if (front)
		window = state->window.kui;

	/* Started, or refused without a window. */
	shell_keys_start(&state->keys, window, view, request);
}

/*
 * The page asks for the person's files, or takes a request back.  The front
 * tab's page gets the chooser over the window; a page not shown is answered
 * with nothing.
 */
static void
shell_choose_file(
	void *context,
	struct browser_view *view,
	const struct browser_file_request *request)
{
	struct shell_tab *tab;
	struct shell_state *state;
	struct wl_display *display;
	struct xdg_toplevel *parent;
	int front;

	/* A page not shown has no window to choose over. */
	tab = context;
	state = tab->window;
	front = shell_tab_shown(tab);
	display = NULL;
	parent = NULL;
	if (front && request->operation != BROWSER_FILE_CANCEL) {
		/* The release of the press that asked does not come to the page, so what it holds is let go first. */
		shell_page_release(state);
		shell_touch_end(state);
		display = kl_app_display(state->window.app);
		parent = kl_window_toplevel(state->window.kui);
	}

	/* Opened, or answered with nothing. */
	shell_files_start(&state->files, display, parent, view, request);
}

/*
 * The view's callback: the page writes the clipboard, a paste reads it, or a
 * script asks to read it (the person is asked with the card), over the window
 * the page is in.
 */
static int
shell_clipboard(
	void *context,
	struct browser_view *view,
	const struct browser_clipboard_request *request)
{
	struct browser_clipboard_request over;
	struct shell_tab *tab;
	struct shell_state *state;
	int front;
	int waiting;
	int error;

	/* A page not in front has not the keyboard: it can neither write the clipboard nor read it (ending a read is let through). */
	tab = context;
	state = tab->window;
	front = shell_tab_shown(tab);
	if (!front && request->operation != BROWSER_CLIPBOARD_CANCEL)
		return EPERM;

	/* The request, or the end of one. */
	error = shell_clipboard_ask(&state->clipboard, state->window.kui, view, request);
	if (error != 0)
		return error;

	/* A read that waits for the person: nothing stays held on the page, and the card asks. */
	if (request->operation == BROWSER_CLIPBOARD_ASK_READ) {
		shell_page_release(state);
		error = shell_prompt_clipboard(&state->prompt, view, &state->render, shell_clipboard_asked, state, shell_clock());
		if (error != 0) {
			/* Not asked: the read's place is freed, and the engine takes the error as its answer. */
			memset(&over, 0, sizeof(over));
			over.operation = BROWSER_CLIPBOARD_CANCEL;
			over.id = request->id;
			(void)shell_clipboard_ask(&state->clipboard, state->window.kui, view, &over);
			return error;
		}
	}

	/* The read the question was about was given up: the card goes. */
	if (request->operation == BROWSER_CLIPBOARD_CANCEL) {
		waiting = shell_clipboard_asking(&state->clipboard);
		if (!waiting)
			shell_prompt_dismiss(&state->prompt, &state->render);
	}

	/* Succeeded: the request is answered, or will be. */
	return 0;
}

/*
 * A reload of a page in front would send a form's POST again (or, id 0, a
 * question of it is over): the card asks and answers the view.  A page behind
 * is not asked for: nothing is sent, and its console says why.
 */
static int
shell_resubmit(
	void *context,
	struct browser_view *view,
	uint64_t id)
{
	struct shell_tab *tab;
	struct shell_state *state;
	int front;
	int error;

	/* The question taken back: its card goes, with no answer. */
	tab = context;
	state = tab->window;
	if (id == 0) {
		shell_prompt_resubmit_dismiss(&state->prompt, &state->render, view, 1);
		return 0;
	}

	/* Only the page in front is asked about. */
	front = shell_tab_shown(tab);
	if (!front)
		return EPERM;

	/* Nothing stays held on the page, and the card asks. */
	shell_page_release(state);
	error = shell_prompt_resubmit(&state->prompt, view, &state->render, id, shell_clock());
	if (error != 0)
		return error;

	/* Succeeded: the card answers. */
	return 0;
}

/* Takes the person's answer of the card that asked whether a page may read the clipboard. */
static void
shell_clipboard_asked(
	void *context,
	int error)
{
	struct shell_state *state;

	/* The read that waits for it goes on, or is answered. */
	state = context;
	shell_clipboard_permit(&state->clipboard, state->window.kui, error);
}

/* Reports a string the view published, or "" before it published one. */
static const char *
shell_string(
	const char *string)
{
	/* Nothing published yet. */
	if (string == NULL)
		return "";

	/* Succeeded: the string. */
	return string;
}

/*
 * Runs the fingers for one round: gives them the page's scroll
 * and range, whether it has a touch-action, the answers it gave for the
 * fingers, their events and the time, places the scroll and the overscroll
 * they set, and gives the view the events they made for the page.  With no
 * finger down and nothing gliding there is nothing to do, nor before the
 * next round is due (shell_touch_pace), for this is called at every wake of
 * the main loop.  While a card shows (prompt.c), the fingers go to the card,
 * not to the page.
 */
static void
shell_touch_round(
	struct shell_state *state)
{
	struct shell_touch_page made;
	struct shell_touch_question question;
	struct browser_scroll_target target;
	struct shell_event sideways;
	uint32_t contacts[SHELL_TOUCH_FINGERS];
	uint32_t gesture;
	double dx;
	double dy;
	double vx;
	double vy;
	const struct shell_touch_event *input;
	struct shell_touch_event local;
	int row_action;
	int bar_item;
	unsigned row_index;
	double largest_x;
	double largest_y;
	double scroll;
	double overscroll;
	double held;
	uint32_t modifiers;
	unsigned actions;
	unsigned count;
	unsigned index;
	int pixels;
	int moved;
	int taken;
	int choosing;
	int asked;
	int ready;
	int due;
	int inner;
	int told;
	unsigned long commits;
	uint64_t now;
	int error;

	/* A frame about to be drawn waits for the scroll of its time. */
	asked = shell_render_scroll_asked(&state->render);
	if (asked)
		shell_touch_pace_ask(&state->touch_pace);

	/* Nothing touches and nothing glides, or the page is where the next frame has it. */
	now = shell_touch_clock();
	ready = shell_touch_pace_ready(&state->touch_pace, &state->touch, now);
	if (state->window.touch_count == 0U && !ready)
		return;

	/* The page as it is: its scroll, how far it scrolls, and the view's height. */
	error = browser_view_scroll_range(state->tab->view, &largest_x, &largest_y);
	if (error != 0)
		largest_y = 0.0;

	/* What the page moved the scroll with its content since the last round, which the fingers' scroll goes on from. */
	held = browser_view_scroll_held(state->tab->view);
	if (held != state->touch_held)
		shell_touch_held(&state->touch, state->tab->page_number, (held - state->touch_held) * shell_view_scale(state->window.scale, state->tab->zoom));
	state->touch_held = held;
	shell_touch_scale(&state->touch, state->window.scale);
	shell_touch_layout(&state->touch, state->tab->page_number, browser_view_scroll_y(state->tab->view), largest_y,
	    (double)(state->height - state->top), browser_view_scroll_pending(state->tab->view));

	/* Whether the page has a touch-action, and what it answered for the fingers it was told of. */
	shell_touch_page_uses(&state->touch, browser_view_touch_actions_used(state->tab->view));
	count = shell_touch_unanswered(&state->touch, contacts, SHELL_TOUCH_FINGERS);
	for (index = 0U; index < count; index++) {
		if (browser_view_touch_action(state->tab->view, contacts[index], &actions))
			shell_touch_answer(&state->touch, contacts[index], actions);
	}

	/* Which scroller the gesture moves, when the view has answered. */
	gesture = shell_touch_asking(&state->touch);
	if (gesture != 0U && browser_view_scroll_target(state->tab->view, gesture, &target)) {
		shell_touch_target(&state->touch, gesture, target.kind, target.x, target.y, target.low_x,
		    target.high_x, target.low_y, target.high_y, target.width, target.height);
		if (target.snaps)
			shell_touch_snaps(&state->touch, gesture);
	}

	/* How far the scroller of a glide goes, which the view may only have found on the way. */
	gesture = shell_touch_gliding(&state->touch);
	if (gesture != 0U && browser_view_scroll_target(state->tab->view, gesture, &target))
		shell_touch_range(&state->touch, target.low_x, target.high_x, target.low_y, target.high_y);

	/* A card that shows takes over the fingers the page has. */
	shell_prompt_take_fingers(&state->prompt, &state->touch);

	/* The fingers' events (a touch pad's scrolling with a key held over a page that does not scroll is the wheel's, which the page's own scripts use). */
	modifiers = shell_key_modifiers(state->window.modifiers);
	row_action = SHELL_TABS_ACTION_NONE;
	bar_item = -1;
	row_index = 0U;
	for (index = 0; index < state->window.touch_count; index++) {
		/* The card's fingers are the card's: the page sees none of them. */
		input = &state->window.touches[index];

		/* A finger on the screen is the last input. */
		if (input->type == SHELL_TOUCH_DOWN)
			state->touched = 1;
		taken = shell_prompt_touch(&state->prompt, state->tab->view, &state->render, input, shell_clock());
		if (taken)
			continue;
		taken = shell_downloads_card_touch(&state->card, &state->program->downloads, shell_card_text(state), &state->render, input,
		    shell_clock());
		if (taken)
			continue;

		/* While a file chooser is open, the window's fingers are not the page's or the row's; a cancel still ends them. */
		choosing = shell_files_open(&state->files);
		if (choosing && input->type != SHELL_TOUCH_CANCEL)
			continue;

		/* A finger on the find bar is the bar's; one put down elsewhere leaves it the keyboard no more. */
		taken = shell_find_touch(&state->find, input, shell_clock());
		if (taken)
			continue;

		/* A finger that went down on the row of tabs is the row's until it lifts. */
		taken = shell_row_finger(state, input, &row_action, &row_index, &bar_item);
		if (taken)
			continue;

		/* A touch pad's scrolling with a key held over a page that does not scroll is the wheel's (its rest still goes to the scroller, to stop a glide). */
		if (input->type == SHELL_TOUCH_PAD && largest_y <= 0.0 && modifiers != 0U && (input->x != 0.0f || input->y != 0.0f)) {
			error = browser_view_wheel(state->tab->view, (float)state->window.pointer_x, (float)(state->window.pointer_y - (int)state->top),
			    input->x, input->y, modifiers);
			if (error != 0) {
				printf("ZBROWSER ERROR input error=%s\n", wb_os_error_text(error));
				fflush(stdout);
			}
			continue;
		}

		/* A finger's place in the page, below the rows it went down with (a touch pad's move is a distance). */
		local = *input;
		if (local.type == SHELL_TOUCH_DOWN || local.type == SHELL_TOUCH_MOTION || local.type == SHELL_TOUCH_UP)
			local.y -= (float)shell_finger_top(state, input);

		/* A cancel takes every finger. */
		if (local.type == SHELL_TOUCH_CANCEL)
			state->finger_count = 0U;

		/* Given in the page's place. */
		shell_touch_event(&state->touch, &local);
	}

	/* The queue is empty again: the window fills it from the next read. */
	state->window.touch_count = 0U;

	/* The keyboard may have changed hands with the fingers. */
	shell_find_follow(state);

	/* Time moves on for them, and they say when they want the next round. */
	now = shell_touch_clock();
	due = shell_touch_tick(&state->touch, now);

	/* While they want one, each frame asks for its scroll; the page's frames from here on have the one placed below. */
	shell_render_scroll_follow(&state->render, due >= 0);
	commits = shell_render_commits(&state->render);

	/* The scroll and the stretch they set (the view asks to be drawn again when they change). */
	moved = shell_touch_scroll(&state->touch, &scroll, &overscroll);
	if (moved) {
		(void)browser_view_scroll_to(state->tab->view, 0.0, scroll);
		(void)browser_view_set_overscroll(state->tab->view, 0.0, overscroll);
	}

	/* The page is told of the wheel it was scrolled for, and the view takes the turns it is to scroll itself. */
	shell_wheel_hand(state);

	/* And of what a touch pad's fingers moved its own scroll by: at the gesture's place, or the pointer's for one the view did not answer in time. */
	told = shell_touch_pad_told(&state->touch, &gesture, &dy);
	if (told && gesture != 0U) {
		(void)browser_view_scroll_by(state->tab->view, gesture, 0.0f, (float)dy);
	} else if (told) {
		(void)browser_view_wheel_notify(state->tab->view, (float)state->window.pointer_x,
		    (float)(state->window.pointer_y - (int)state->top), 0.0f, (float)dy, modifiers);
	}

	/* What they moved over a page that does not scroll before the view answered is the wheel's. */
	told = shell_touch_pad_turned(&state->touch, &dx, &dy);
	if (told) {
		(void)browser_view_wheel(state->tab->view, (float)state->window.pointer_x,
		    (float)(state->window.pointer_y - (int)state->top), (float)dx, (float)dy, modifiers);
	}

	/* What the touch pad's fingers moved sideways over the page goes as a wheel's turn sideways does. */
	pixels = shell_touch_across(&state->touch);
	if (pixels != 0) {
		memset(&sideways, 0, sizeof(sideways));
		sideways.type = SHELL_EVENT_SCROLL;
		sideways.x = state->window.pointer_x;
		sideways.y = state->window.pointer_y;
		sideways.scroll_x = pixels;
		shell_input(state, &sideways);
	}

	/* The view is given the distance an inner scroller moved (a gesture's last move before its end), told of a gesture that ended, and asked which scroller a new one moves (a touch pad's from the pointer). */
	inner = shell_touch_inner(&state->touch, &gesture, &dx, &dy);
	if (inner) {
		moved = 1;
		(void)browser_view_scroll_by(state->tab->view, gesture, (float)dx, (float)dy);
	}

	/* The frame that waits for the scroll is answered, and the next round is set. */
	shell_render_scroll_answer(&state->render, commits, moved);
	shell_touch_pace_set(&state->touch_pace, &state->touch, due, moved, now);

	/* A gesture that ended, and a new one's question. */
	gesture = shell_touch_ended(&state->touch);
	if (gesture != 0U) {
		if (shell_touch_released(&state->touch, gesture, &vx, &vy))
			(void)browser_view_scroll_release(state->tab->view, gesture, (float)vx, (float)vy);
		else
			(void)browser_view_scroll_end(state->tab->view, gesture);
	}
	if (shell_touch_question(&state->touch, &question)) {
		if (question.pad) {
			question.x = (float)state->window.pointer_x;
			question.y = (float)(state->window.pointer_y - (int)state->top);
		}

		/* The page hears of a touch pad's moves as of a wheel's. */
		if (question.pad) {
			(void)browser_view_scroll_begin_pad(state->tab->view, question.gesture, question.x, question.y, (float)question.dx,
			    (float)question.dy);
		} else {
			(void)browser_view_scroll_begin(state->tab->view, question.gesture, question.x, question.y, (float)question.dx,
			    (float)question.dy);
		}
	}

	/* The events they made for the page, in order. */
	for (;;) {
		taken = shell_touch_take_page(&state->touch, &made);
		if (!taken)
			break;
		shell_touch_page(state, &made);
	}

	/* What the row's or the bar's finger asked for, once the round's events are the page's (a switch of tabs takes the fingers from it). */
	if (row_action != SHELL_TABS_ACTION_NONE)
		shell_row_act(state, row_action, row_index);
	if (bar_item != -1)
		shell_bar_act(state, bar_item, 0);
}

/* Gives the view one event the fingers made for the page: a finger's down, move, up or cancel, or a tap. */
static void
shell_touch_page(
	struct shell_state *state,
	const struct shell_touch_page *made)
{
	uint32_t modifiers;
	int kind;
	int error;

	/* The modifiers held on the keyboard. */
	modifiers = shell_key_modifiers(state->window.modifiers);

	/* A tap is the mouse's events of a button. */
	if (made->kind == SHELL_TOUCH_PAGE_TAP) {
		error = browser_view_touch_tap(state->tab->view, made->contact, made->x, made->y, made->button, modifiers);
		if (error != 0) {
			printf("ZBROWSER ERROR touch-click error=%s\n", wb_os_error_text(error));
			fflush(stdout);
		}
		return;
	}

	/* The finger's event, by the view's number for it. */
	switch (made->kind) {
	case SHELL_TOUCH_PAGE_DOWN:
		kind = BROWSER_TOUCH_DOWN;
		break;
	case SHELL_TOUCH_PAGE_MOVE:
		kind = BROWSER_TOUCH_MOVE;
		break;
	case SHELL_TOUCH_PAGE_UP:
		kind = BROWSER_TOUCH_UP;
		break;
	default:
		kind = BROWSER_TOUCH_CANCEL;
		break;
	}
	error = browser_view_touch(state->tab->view, kind, made->contact, made->x, made->y, modifiers);
	if (error != 0) {
		printf("ZBROWSER ERROR touch error=%s\n", wb_os_error_text(error));
		fflush(stdout);
	}
}

/*
 * The view's callback, on the window's thread: the answer to the request
 * for the image under a left press moved far enough.  While
 * the press is still held, an image there is dragged out of the window;
 * no image (or a press let go meanwhile) leaves the motion the page's.
 */
static void
shell_image(
	void *context,
	struct browser_view *view,
	int error,
	struct browser_image *image)
{
	struct shell_tab *tab;
	struct shell_state *state;
	int front;

	/* Only the answer to a press still held, on the page in front. */
	UNUSED_PARAMETER(view);
	tab = context;
	state = tab->window;
	front = shell_tab_shown(tab);
	if (!front || !state->drag_asked)
		return;
	state->drag_asked = 0;

	/* No image there. */
	if (error != 0 || image == NULL)
		return;

	/* The drag, with the image lent for the call. */
	shell_drag_image(state, image);
}

/*
 * The view's callback: the pointer drags a draggable element or the selected
 * text of the page out.  The window starts the system's drag from the press
 * still held on the page in front.  Returns 0, or the errno value the engine
 * takes as the end of the drag.
 */
static int
shell_drag_started(
	void *context,
	struct browser_view *view,
	const struct browser_drag *wanted)
{
	struct shell_tab *tab;
	struct shell_state *state;
	int front;
	int error;

	/* Only the page in front, with the left button still held on it. */
	tab = context;
	state = tab->window;
	front = shell_tab_shown(tab);
	if (!front || (state->held_buttons & 1U) == 0U)
		return ECANCELED;

	/* A press that drags the page's own drags no image under it. */
	state->drag_armed = 0;
	state->drag_asked = 0;

	/* The system's drag. */
	error = shell_drag_begin(&state->drag, state->window.kui, view, wanted);
	if (error != 0)
		return error;

	/* The drag has the pointer now: the release of its button does not come to the window. */
	shell_held_forget(state, SHELL_FORGET_PAGE_BUTTONS | SHELL_FORGET_ROW_BUTTONS);

	/* Succeeded: the drag is under way. */
	return 0;
}

/* The view's callback: what a drop of the drag over its page would do, which the system is answered with. */
static void
shell_drag_answered(
	void *context,
	struct browser_view *view,
	unsigned action)
{
	struct shell_tab *tab;
	int front;

	/* Only for the page in front. */
	tab = context;
	front = shell_tab_shown(tab);
	if (!front)
		return;

	/* The system hears it while the drag is over the page. */
	shell_drag_answer(&tab->window->drag, tab->window->window.kui, view, action);
}

/*
 * The view's callback: a press for a menu that the page left alone.  It is
 * only noted here and shown once the views have run (shell_menu_ask), since a
 * system may not return from showing a menu until it closes; a later one
 * replaces it.
 */
static void
shell_context_menu(
	void *context,
	struct browser_view *view,
	float x,
	float y,
	unsigned edits,
	const char *link)
{
	struct shell_tab *tab;
	struct shell_state *state;
	int front;

	/* Only for the page in front. */
	UNUSED_PARAMETER(view);
	tab = context;
	state = tab->window;
	front = shell_tab_shown(tab);
	if (!front)
		return;

	/* What to show, over which tab, and where. */
	state->menu_asked = 1;
	state->menu_tab = tab;
	state->menu_edits = edits;
	state->menu_x = x;
	state->menu_y = y;

	/* The link there, which is valid only during the call; without memory for it the menu has no link's rows. */
	free(state->menu_link);
	state->menu_link = NULL;
	if (link != NULL)
		state->menu_link = strdup(link);
}

/* The page left Ctrl+F, F3 or Ctrl+G to the program (browser_view's find_ask): the front tab's find bar is asked for. */
static void
shell_find_asked(
	void *context,
	struct browser_view *view,
	int step)
{
	struct shell_tab *tab;
	struct shell_state *state;
	int front;

	/* Only for the page in front, and not under a card. */
	UNUSED_PARAMETER(view);
	tab = context;
	state = tab->window;
	front = shell_tab_shown(tab);
	if (!front || state->prompt.shown)
		return;

	/* The bar keeps what was asked; the round does it. */
	shell_find_ask(&state->find, step);
}

/* The view's callback: its page asks to be closed.  The tab is only marked, since the loop closes it once no list is walked. */
static void
shell_close_window(
	void *context,
	struct browser_view *view)
{
	struct shell_tab *tab;

	UNUSED_PARAMETER(view);
	tab = context;
	tab->page_close = 1;
}

/* What a tab's search has found (browser_view's find_told), for its bar. */
static void
shell_find_result(
	void *context,
	struct browser_view *view,
	const struct browser_find *found)
{
	struct shell_tab *tab;

	UNUSED_PARAMETER(view);
	tab = context;
	shell_find_told(&tab->window->find, &tab->find, found);
}

/* Moves the keyboard between the page and the find bar as the bar has taken it or given it up. */
static void
shell_find_follow(
	struct shell_state *state)
{
	/* The bar took it: the page lets go of it, with the keys it held. */
	if (state->find.focused && !state->find_blurred) {
		state->find_blurred = 1;
		shell_held_forget(state, SHELL_FORGET_KEYS);
		(void)browser_view_focus(state->tab->view, 0);
		return;
	}

	/* The bar gave it up: the page has it again, and its field the window's text input. */
	if (!state->find.focused && state->find_blurred) {
		state->find_blurred = 0;
		shell_find_caret(&state->find, state->window.kui);
		if (state->focused && !state->location_blurred) {
			(void)browser_view_focus(state->tab->view, 1);
			state->tab->text_session = UINT64_MAX;
			shell_text_input(state);
		}
	}
}

/* The find bar's round, with what follows from it; returns in how many milliseconds to look again (-1: no need). */
static int
shell_find_state(
	struct shell_state *state)
{
	int timeout;

	timeout = shell_find_round(&state->find, state->tab->view, shell_card_text(state), &state->render, state->width, state->window.scale,
	    state->top, shell_clock());
	shell_find_follow(state);
	if (state->find.focused)
		shell_find_caret(&state->find, state->window.kui);

	/* Succeeded: when to look again. */
	return timeout;
}

/*
 * Drags an image out of the window: its picture
 * ("image/png", at most SHELL_DRAG_SIDE on its longer side) and the URL of
 * its source as text, as a copy, with the picture under the pointer, from
 * the last press.  The drag starts first and its PNG is filled in after.
 * The image stays the caller's.
 */
static void
shell_drag_image(
	struct shell_state *state,
	const struct browser_image *image)
{
	struct kl_drag_data data[3];
	struct kl_drag_icon icon;
	unsigned char *png;
	uint32_t *fitted;
	size_t count;
	size_t size;
	int fitted_width;
	int fitted_height;
	uint32_t serial;
	int error;
	char url_room[SHELL_LOG_URL_ROOM];
	const char *url_said;

	/* A new drag, which the page's drops do not take. */
	shell_drag_forget(&state->drag);

	/* The picture, filled in later, and the source's URL as both text types when it has one. */
	data[0].type = "image/png";
	data[0].data = NULL;
	data[0].length = 0;
	count = 1;
	if (image->url != NULL && image->url[0] != '\0') {
		data[1].type = "text/plain;charset=utf-8";
		data[1].data = image->url;
		data[1].length = strlen(image->url);
		data[2].type = "text/plain";
		data[2].data = image->url;
		data[2].length = strlen(image->url);
		count = 3;
	}

	/* The drag from the press, a copy, the picture under the pointer at its middle. */
	icon.pixels = image->pixels;
	icon.width = image->width;
	icon.height = image->height;
	icon.hot_x = image->width / 2;
	icon.hot_y = image->height / 2;
	serial = kl_window_press_serial(state->window.kui);
	error = kl_window_start_drag_icon(state->window.kui, data, count, KL_DND_COPY, serial, &icon);
	if (error != 0) {
		printf("ZBROWSER DND drag failed errno=%d\n", error);
		fflush(stdout);
		return;
	}

	/* The drag has the pointer now: the release of its button does not come to the window. */
	shell_held_forget(state, SHELL_FORGET_PAGE_BUTTONS | SHELL_FORGET_ROW_BUTTONS);

	/* The PNG, shrunk, filled in. */
	png = NULL;
	size = 0;
	error = kl_picture_fit(image->pixels, image->width, image->height, (size_t)image->width, SHELL_DRAG_SIDE, &fitted, &fitted_width,
	    &fitted_height);
	if (error == 0) {
		error = kl_picture_png(fitted, fitted_width, fitted_height, (size_t)fitted_width, &png, &size);
		free(fitted);
	}

	/* Given to the drag. */
	if (error == 0)
		error = kl_window_drag_fill(state->window.kui, "image/png", png, size);
	free(png);

	/* The log line the tests read; the drag goes on. */
	url_said = shell_log_url(url_room, shell_string(image->url));
	printf("ZBROWSER DND drag image size=%dx%d bytes=%lu url=%s errno=%d\n", image->width, image->height, (unsigned long)size,
	    url_said, error);
	fflush(stdout);
}

/*
 * Asks the view for a page that says why the start page did not open
 * (the location, the error with the view's reason, and a link
 * that tries the location again).  The page is known as shown when the
 * view commits it (shell_committed).  Returns 0 when it was asked for.
 */
static int
shell_open_failure(
	struct shell_tab *tab,
	const char *location,
	int failure)
{
	struct shell_text page;
	char reason[SHELL_FAILURE_MAX + 128U];
	char *copy;
	int error;

	/* The location kept for the titlebar and the reload (the caller's string may not outlive the call). */
	copy = strdup(location);
	if (copy == NULL)
		return ENOMEM;

	/* The error in words, with what the view said beyond its number (for example, the certificate's). */
	if (tab->load_failure[0] != '\0') {
		snprintf(reason, sizeof(reason), "%s: %s", wb_os_error_text(failure), tab->load_failure);
	} else {
		snprintf(reason, sizeof(reason), "%s", wb_os_error_text(failure));
	}

	/* The page, as a data: URL. */
	memset(&page, 0, sizeof(page));
	error = shell_failure_page(location, reason, &page);
	if (error != 0) {
		free(page.bytes);
		free(copy);
		return error;
	}

	/* The page asked for in the location's place. */
	error = browser_view_load(tab->view, page.bytes);
	if (error != 0) {
		free(page.bytes);
		free(copy);
		return error;
	}

	/* The URL built is the view's now. */
	free(page.bytes);

	/* The location it stands for, which the titlebar and the reload use; the page is waited for. */
	free(tab->failure_location);
	tab->failure_location = copy;
	tab->failure_wanted = 1;

	/* Succeeded: the window opens on the page that says why. */
	return 0;
}

/* Tells whether the view shows the page that says why the start page did not open. */
static int
shell_failure_shown(
	const struct shell_tab *tab)
{
	const char *url;
	int differs;

	/* No such page when the start page opened. */
	if (tab->failure_page == NULL)
		return 0;

	/* The page shown, compared with it. */
	url = browser_view_url(tab->view);
	if (url == NULL)
		return 0;
	differs = strcmp(url, tab->failure_page);
	if (differs != 0)
		return 0;

	/* Succeeded: that page is the one shown. */
	return 1;
}

/*
 * Tells whether a location that failed to open, after a page was shown,
 * gets the page that says why: an http, https or file location.  Other
 * schemes (mailto:, a scheme nobody handles, a data: URL such as that page
 * itself) leave the page shown, as other browsers do.
 */
static int
shell_failure_for(
	const char *url)
{
	static const char *const schemes[] = { "http:", "https:", "file:" };
	size_t index;
	size_t at;

	/* No location, no page. */
	if (url == NULL)
		return 0;

	/* The location's scheme among them, in either case. */
	for (index = 0; index < sizeof(schemes) / sizeof(schemes[0]); index++) {
		for (at = 0; schemes[index][at] != '\0'; at++) {
			if (tolower((unsigned char)url[at]) != schemes[index][at])
				break;
		}
		if (schemes[index][at] == '\0')
			return 1;
	}

	/* Any other scheme. */
	return 0;
}

/* Builds the data: URL of the page that says why the location did not open, with the reason; nonzero on failure. */
static int
shell_failure_page(
	const char *location,
	const char *reason,
	struct shell_text *page)
{
	struct shell_text html;
	int error;

	/* The page's head and its heading. */
	memset(&html, 0, sizeof(html));
	error = shell_text_append(&html, SHELL_FAILURE_HEAD, strlen(SHELL_FAILURE_HEAD));
	if (error != 0) {
		free(html.bytes);
		return error;
	}

	/* The location, escaped so that it is text. */
	error = shell_text_escaped(&html, location);
	if (error != 0) {
		free(html.bytes);
		return error;
	}

	/* The paragraph of the reason. */
	error = shell_text_append(&html, SHELL_FAILURE_REASON, strlen(SHELL_FAILURE_REASON));
	if (error != 0) {
		free(html.bytes);
		return error;
	}

	/* The reason's words. */
	error = shell_text_escaped(&html, reason);
	if (error != 0) {
		free(html.bytes);
		return error;
	}

	/* The link that tries the location again, its target an attribute's value in quotes, escaped too. */
	error = shell_text_append(&html, SHELL_FAILURE_LINK, strlen(SHELL_FAILURE_LINK));
	if (error != 0) {
		free(html.bytes);
		return error;
	}

	/* The link's target. */
	error = shell_text_escaped(&html, location);
	if (error != 0) {
		free(html.bytes);
		return error;
	}

	/* The link's words and the end of the page. */
	error = shell_text_append(&html, SHELL_FAILURE_TAIL, strlen(SHELL_FAILURE_TAIL));
	if (error != 0) {
		free(html.bytes);
		return error;
	}

	/* The data: URL's prefix. */
	error = shell_text_append(page, SHELL_FAILURE_PREFIX, strlen(SHELL_FAILURE_PREFIX));
	if (error != 0) {
		free(html.bytes);
		return error;
	}

	/* The HTML, percent-encoded after the prefix. */
	error = shell_text_percent(page, html.bytes, html.length);
	if (error != 0) {
		free(html.bytes);
		return error;
	}

	/* The HTML is in the URL now. */
	free(html.bytes);

	/* Succeeded: the caller owns the URL's bytes. */
	return 0;
}

/* Appends bytes to a text, growing it as needed; ENOMEM when it cannot grow. */
static int
shell_text_append(
	struct shell_text *text,
	const char *bytes,
	size_t length)
{
	char *grown;
	size_t size;

	/* Room for the bytes and the NUL, doubling so that a run of appends stays linear. */
	if (text->length + length + 1U > text->size) {
		size = text->size * 2U;
		if (size < text->length + length + 1U)
			size = text->length + length + 1U;
		grown = realloc(text->bytes, size);
		if (grown == NULL)
			return ENOMEM;
		text->bytes = grown;
		text->size = size;
	}

	/* The bytes, and the NUL after them. */
	memcpy(text->bytes + text->length, bytes, length);
	text->length += length;
	text->bytes[text->length] = '\0';

	/* Succeeded: the text ends with the bytes. */
	return 0;
}

/* Appends a string to HTML as text, escaping the characters markup or an attribute's quotes would take; nonzero on failure. */
static int
shell_text_escaped(
	struct shell_text *text,
	const char *string)
{
	const char *entity;
	size_t index;
	int error;

	/* Each byte, or the entity of a special one. */
	for (index = 0; string[index] != '\0'; index++) {
		entity = NULL;
		if (string[index] == '&') {
			entity = "&amp;";
		} else if (string[index] == '<') {
			entity = "&lt;";
		} else if (string[index] == '>') {
			entity = "&gt;";
		} else if (string[index] == '"') {
			entity = "&quot;";
		}

		/* The entity in the special byte's place, or the byte itself. */
		if (entity != NULL) {
			error = shell_text_append(text, entity, strlen(entity));
		} else {
			error = shell_text_append(text, string + index, 1U);
		}

		/* A text that cannot grow ends the escaping. */
		if (error != 0)
			return error;
	}

	/* Succeeded: the string is text in the HTML. */
	return 0;
}

/* Appends bytes percent-encoded, as a data: URL's body, keeping only the unreserved characters as they are; nonzero on failure. */
static int
shell_text_percent(
	struct shell_text *text,
	const char *bytes,
	size_t length)
{
	static const char digits[] = "0123456789ABCDEF";
	unsigned char byte;
	char encoded[3];
	size_t index;
	int kept;
	int error;

	/* Each byte. */
	for (index = 0; index < length; index++) {
		byte = (unsigned char)bytes[index];

		/* A letter, a digit and - . _ ~ stand for themselves; anything else is %XX. */
		kept = 0;
		if (byte >= 'A' && byte <= 'Z') {
			kept = 1;
		} else if (byte >= 'a' && byte <= 'z') {
			kept = 1;
		} else if (byte >= '0' && byte <= '9') {
			kept = 1;
		} else if (byte == '-' || byte == '.' || byte == '_' || byte == '~') {
			kept = 1;
		}

		/* The byte, or its escape. */
		if (kept) {
			error = shell_text_append(text, bytes + index, 1U);
		} else {
			encoded[0] = '%';
			encoded[1] = digits[byte >> 4];
			encoded[2] = digits[byte & 15U];
			error = shell_text_append(text, encoded, 3U);
		}

		/* A text that cannot grow ends the encoding. */
		if (error != 0)
			return error;
	}

	/* Succeeded: the bytes are in the URL. */
	return 0;
}
