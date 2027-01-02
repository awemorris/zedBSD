/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The front of a view of its own threads (view/front.h): the view's script
 * thread, the mailbox the program's thread queues its inputs and commands
 * in, the state, the notifications and the committed frames the script
 * thread publishes, and the program's and the drawing thread's side of
 * all of them.
 *
 * The mailbox is one FIFO under the front's lock: the program's thread
 * pushes, the script thread takes everything there is at once and runs
 * each entry, in order, as a task of the view's agent, then the view's own
 * round (the network's news, the timers, the images), then publishes.  A
 * pointer move right after a move replaces it, a finger's move after a move
 * of the same finger replaces it, a wheel turn after a turn
 * adds to it, a size or a color scheme after the same replaces it;
 * nothing else is merged, dropped or moved.  At most FRONT_PRESSES_MAX
 * presses (a button or a key pressed, a finger down, text) wait at once; a release, the
 * focus and the commands are always taken, so that nothing stays held.
 *
 * A navigation (a load, a link, the history) and the view's end ask the
 * task that runs to end (the page it runs in goes away) and wake the
 * script thread out of a request it waits for, before they are queued.
 */

#include "view/authenticate.h"
#include "view/clipboard.h"
#include "view/front.h"
#include "view/frames.h"
#include "view/opener.h"
#include "view/presenter.h"
#include "view/remote.h"
#include "view/stats.h"
#include "view/style.h"
#include "view/watch.h"
#include "base/base.h"
#include "base/os-time.h"
#include "base/stats.h"
#include "base/thread.h"
#include "net/net.h"
#include "page/page.h"
#include "storage/instance.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most presses that wait in the mailbox at once (more are refused with ENOBUFS). */
#define FRONT_PRESSES_MAX	1024U

/* The most movements a merged move of the pointer keeps for its coalesced events (the oldest goes first). */
#define FRONT_MOVES_MAX		256U

/* The most notifications that wait for the program at once (more console lines are counted, then told in one line). */
#define FRONT_NOTES_MAX		1024U

/* How long a task of the script thread runs before it counts as a long one, in microseconds (the threshold of the W3C Long Tasks API). */
#define FRONT_LONG_TASK_US	50000

/* How long the program waits at the view's end for the task that runs to end by itself, in milliseconds. */
#define FRONT_CLOSE_WAIT_MS	1000U

/* How long a navigation the program asks for waits for the task that runs to end by itself before that task is stopped, in milliseconds. */
#define FRONT_LEAVE_WAIT_MS	1000U

/* The stack of the thread that waits so long, in bytes. */
#define FRONT_LEAVE_STACK	(128U * 1024U)

/* The time between two frames a view commits at most when no present came (60 frames a second), in microseconds. */
#define FRONT_FRAME_US		16667

/* How long after a commit the next waits for a present before it is made anyway (two frames), in microseconds. */
#define FRONT_COMMIT_WAIT_US	(2 * FRONT_FRAME_US)

/*
 * How many animation frames in a row have their chance by the clock, the page changing nothing in them, before the
 * picture shown is presented again for the next one: the presents of a window that is not seen do not come, and its
 * page's animation frames then stop.
 */
#define FRONT_TICKS_MAX		60U

/*
 * How long the page's tasks have the script thread to themselves in a round, before the frame that is owed or due: half
 * as long as the last round took without them (which laid the page out and drew it), within these bounds, in
 * microseconds.
 */
#define FRONT_TURN_MIN_US	4000
#define FRONT_TURN_MAX_US	25000

/* How far away the next timer must be for a collection that is due soon to run while the script thread waits, in milliseconds. */
#define FRONT_IDLE_COLLECT_MS	30

/* How long the script thread finalizes the dead cells the last collection left before it looks at its mailbox again, in microseconds. */
#define FRONT_IDLE_SWEEP_US	2000

/*
 * How long a view waits for its first page before it shows an empty one, from when it was made, in microseconds: a page
 * that comes sooner is the first picture, with no empty one before it.
 */
#define FRONT_EMPTY_WAIT_US	200000

/* The navigation number (struct view_commit) of the frame of an empty page, which no navigation has. */
#define FRONT_EMPTY_NAV		(-1)

/* What an entry of the mailbox asks the script thread. */
enum front_kind {
	FRONT_LOAD,
	FRONT_FOLLOW,
	FRONT_GO,
	FRONT_STOP,
	FRONT_RESIZE,
	FRONT_SCHEME,
	FRONT_SCREEN,
	FRONT_SCROLL_TO,
	FRONT_OVERSCROLL,
	FRONT_MOVE,
	FRONT_BUTTON,
	FRONT_LEAVE,
	FRONT_CANCEL_PRESS,
	FRONT_WHEEL,
	FRONT_WHEEL_NOTIFY,
	FRONT_TOUCH,
	FRONT_TOUCH_TAP,
	FRONT_SCROLL_GESTURE,
	FRONT_KEY,
	FRONT_FOCUS,
	FRONT_FOCUS_FIELD,
	FRONT_TEXT_MODE,
	FRONT_COMPOSE,
	FRONT_COMMIT,
	FRONT_IMAGE,
	FRONT_SETTLE,
	FRONT_DUMP,
	FRONT_FRAME,
	FRONT_AUTHENTICATE,
	FRONT_OPEN,
	FRONT_FULLSCREEN,
	FRONT_CLIPBOARD,
	FRONT_VISIBLE,
	FRONT_DRAG_OFFER,
	FRONT_DRAG_OVER,
	FRONT_DRAG_LEAVE,
	FRONT_DRAG_DROP,
	FRONT_DRAG_END,
	FRONT_FILES,
	FRONT_RESUBMIT,
	FRONT_FIND,
	FRONT_FIND_END,
	FRONT_FIND_NEXT,
	FRONT_FIND_SELECT
};

/* What a notification tells the program. */
enum front_note_kind {
	FRONT_NOTE_REDRAW,
	FRONT_NOTE_TITLE,
	FRONT_NOTE_COMMITTED,
	FRONT_NOTE_LOAD,
	FRONT_NOTE_CONSOLE,
	FRONT_NOTE_SCRIPT_ERROR,
	FRONT_NOTE_IMAGE,
	FRONT_NOTE_FIELD,
	FRONT_NOTE_AUTHENTICATE,
	FRONT_NOTE_OPEN,
	FRONT_NOTE_FULLSCREEN,
	FRONT_NOTE_CLIPBOARD,
	FRONT_NOTE_FOCUS_LEFT,
	FRONT_NOTE_DRAG_TEXT,
	FRONT_NOTE_DRAG_ANSWER,
	FRONT_NOTE_FILES,
	FRONT_NOTE_CONTEXT_MENU,
	FRONT_NOTE_DRAG_START,
	FRONT_NOTE_RESUBMIT,
	FRONT_NOTE_ZOOM,
	FRONT_NOTE_LIBRARY_ASK,
	FRONT_NOTE_FIND,
	FRONT_NOTE_FIND_ASK,
	FRONT_NOTE_CLOSE
};

/*
 * A call the program's thread waits in for its answer (a settle, a dump, a
 * frame committed now): what it asks (the settle's budget and flags, the
 * dump's kind), what it gets (the error, the dump's text and length) and
 * whether the answer came (done, under the front's lock).  It lives in the
 * calling thread's frame until done.
 */
struct front_call {
	int done;
	int error;
	double budget;
	unsigned flags;
	int kind;
	char *text;
	size_t length;
};

/*
 * One entry of the mailbox: its kind and its arguments (which of them a
 * kind uses is the call's), with the strings the entry owns (NULL when
 * none).  checked says a commit carries the session the program saw; call
 * is the waiting call of a settle, a dump or a frame (NULL for the rest).
 * pushed_us is when the program queued the entry and stamp_us, for an
 * input, when the input was first made (0 for the rest); an entry that
 * merged with the one before keeps the older times, so that its wait is not
 * shown shorter than it was.  made_us is when the last input that merged into
 * it was queued, the time the page's events of it carry.  place is the
 * number of a placement (a scroll or a shift past an end) in the order the
 * program made them (0 for the rest).  moves are the movements a move of the
 * pointer merged, its own last (NULL: it merged none).
 */
struct front_item {
	int kind;
	int number;
	int other;
	int pressed;
	int checked;
	uint32_t modifiers;
	uint32_t delete_before;
	uint32_t delete_after;
	unsigned width;
	unsigned height;
	double x;
	double y;
	double dx;
	double dy;
	uint64_t session;
	uint64_t sequence;
	uint64_t place;
	double base;
	double held;
	double scale;
	char *text;
	char *code;
	char *typed;
	struct front_call *call;
	struct browser_authenticator_result *answer;
	/* The paths of an answer about files, in one block, and how many. */
	const char **paths;
	size_t path_count;
	struct bind_clipboard_data *clipboard;
	struct browser_open_request *open;
	/* A drag from outside, copied with its lists and bytes in one block. */
	struct browser_drop *drop;
	/* The movements of a merged move of the pointer, and how many. */
	struct bind_move *moves;
	size_t move_count;
	/* The entry leaves the page (counted in leaves_sent as it is queued). */
	int leaves;
	int64_t pushed_us;
	int64_t stamp_us;
	int64_t made_us;
	/* The scroller the entry was drawn moving already (view_roll.id; 0: none), and how far (layout units). */
	uint64_t roll_id;
	int64_t roll_moved;
};

/*
 * One notification for the program's callbacks, which browser_view_process
 * calls on the program's thread: its kind and arguments, with the strings
 * and the image it owns (until it is told).  held says the notification
 * tells of a state the script thread has not published yet (a page
 * committed, a load, a title): it waits, with every notification after
 * it, until the next publish, so that the program's getters read that
 * state when its callback runs.  browser_view_process marks a note it put
 * back into the queue FRONT_NOTE_MOVED in its own copy.  caret is the
 * focused field's caret, or for a menu the place of the press (x, y).
 */
#define FRONT_NOTE_MOVED	2

struct front_note {
	int held;
	int kind;
	int state;
	int error;
	int level;
	char *text;
	size_t length;
	char *reason;
	struct browser_image *image;
	struct browser_authenticator_request *authentication;
	struct browser_file_request *files;
	struct browser_clipboard_request *clipboard;
	struct browser_open_request *open;
	/* The number of a request for a new window, until the program takes it. */
	struct bind_open_ticket ticket;
	float caret[4];
	/* The number of a resubmit question (0: the one asked before no longer holds). */
	uint64_t id;
	/* What the search in the page has found. */
	struct browser_find find;
};

/*
 * The front of one view.
 *
 * The program's thread made it and ends it; the script thread (thread)
 * runs the view.  Under lock: the mailbox (items, presses waiting), rung
 * (the loader has news), ending (the view is being destroyed; read with
 * portable_atomic outside the lock), the creation's outcome (created, error), the
 * state published last, the notifications waiting (notes, with the console
 * lines dropped and whether a redraw waits), whether the program's wake is
 * owed, the latest committed frame, whether a present came since the
 * script thread last looked (opportunity) and whether there is news for a
 * waiting call's program thread (heard: a state or notifications
 * published).  changed is signalled for a new entry, news, a present and
 * the end, and broadcast when the creation ended; answered is broadcast
 * for an answer and for heard.  Also under lock: draw, what the program
 * placed last (the scroll and the shift past an end, with their numbers),
 * which the drawing thread draws before the script thread runs it, and
 * taken_serial, the number of the latest committed frame the drawing
 * thread took to draw (0 for none): a frame replaced before it was taken
 * is never drawn; and the picture the drawing thread draws or drew last
 * (the frame's number, 0 for none, and the scroll and the scroll of the
 * boxes that stay with the viewport it is drawn at: picture_serial,
 * picture_scroll, picture_pin; and picture_marked, whether the page's place
 * is drawn over it).
 *
 * The script thread's alone: dirty (the view asked for a redraw since the
 * last committed frame), serial (the number of the last state), the
 * number of the last committed frame, the agent's running side and the
 * style thread the agent lends its heaps to (style, made and ended by the
 * script thread), the presenter thread that takes the pictures of the
 * view's videos (presenter, made after the view and ended before it, by the
 * script thread; NULL when it could not start) and the threads of the page's iframes (frames, made
 * before the view and ended after it, by the script thread; the agent is
 * held through them for every task) and the settle the program waits for
 * (settling, NULL when none) and what the inputs of the round wait for:
 * input_oldest_us is the oldest stamp of the inputs run since the last
 * committed frame (0 for none) and input_pending how many they are, and
 * when the latest frame was committed (commit_us, 0 before the first) and
 * whether a present came since (present_seen, 1 before the first frame:
 * a frame owed waits for the drawing thread's next present, or for a short
 * while to pass, and is not made at every round), and the chance an
 * animation frame has by the clock when the window shows the page as it is
 * already, for which nothing is drawn and no present comes: when it is due
 * (tick_us, 0 for none), how many came since the last present (ticks) and
 * when the last chance, a present or one of these, was (chance_us), and
 * when a view whose first page has not come shows an empty one (empty_us).  The
 * program's thread's alone: shown (the state its getters read, replaced in
 * browser_view_process), the copy of the options and callbacks and
 * place_sent (the number of the last placement it made, a scroll or a
 * shift past an end).  The script thread's alone also place_done, the
 * number of the last placement it ran (or passed over, merged into a
 * later one).  The
 * drawing thread's alone, read and written atomically: the frame it drew
 * last (drawn_serial, 0 for none), the time of the oldest input that frame
 * shows for the first time (drawn_input_us, taken by its first present) and
 * the navigation it is of (drawn_nav), and whether it ever told of a
 * present (presents: one that does not is not waited for), and the scroll
 * it drew last (drawn_scroll, which the program's getter reads).  Also
 * input_wait_ns: the moment (the monotonic clock, nanoseconds) the oldest
 * input the person made that waits for an answer was queued, 0 for none;
 * written under the lock, read by any thread through __atomic
 * (view_front_input_waiting).  An input waits from its queuing until the
 * script thread has run it (or passed it over).
 *
 * The leaving thread (leaver) stops a task that holds up a navigation the
 * program asked for.  Under lock: how many such entries were queued and
 * begun (leaves_sent, leaves_begun; one waits while they differ), when the
 * wait under way ends (leave_until_ns) and the thread's own end
 * (leave_ending); leave_changed is signalled for each of them.
 * leaver_started is the program's thread's alone.
 */
struct view_front {
	struct browser_view *view;
	struct wb_thread thread;
	struct wb_mutex lock;
	struct wb_cond changed;
	struct wb_cond answered;
	struct wb_vector items;
	size_t presses;
	int rung;
	int ending;
	/* The script thread left its loop for the view's end (set under the lock; the program waits for it a moment). */
	int closing;
	/* The program is stopping the page's work (front_stop_work) at the end: the script thread waits before it closes the view. */
	int stopping;
	/* The navigations the program asked for and the thread that waits for the task before them. */
	struct wb_thread leaver;
	struct wb_cond leave_changed;
	uint64_t leaves_sent;
	uint64_t leaves_begun;
	uint64_t leave_until_ns;
	int leave_ending;
	int leaver_started;
	int created;
	int error;
	struct browser_view_options options;
	struct browser_callbacks program;
	struct browser_callbacks inner;
	struct vm_agent agent;
	struct view_snapshot published;
	struct view_snapshot shown;
	struct wb_vector notes;
	size_t console_dropped;
	int redraw_noted;
	/* A page's asking to close its window waits for the program (under lock). */
	int close_noted;
	int wake_owed;
	struct view_commit *latest;
	int opportunity;
	int64_t opportunity_us;
	int heard;
	int dirty;
	uint64_t serial;
	uint64_t scroll_sent;
	uint64_t scroll_done;
	/* The commits of an input method queued (the program's thread alone) and run (the script thread alone). */
	uint64_t commits_queued;
	uint64_t commits_done;
	uint64_t place_sent;
	uint64_t place_done;
	double place_last_y;
	double place_last_held;
	double scale_queued;
	/* The last answer about a drag told to the program (~0: none since the drag last left), the script thread's. */
	unsigned drag_answered;
	struct view_draw draw;
	uint64_t taken_serial;
	uint64_t picture_serial;
	layout_unit picture_scroll;
	layout_unit picture_pin;
	int picture_marked;
	uint64_t commit_serial;
	struct view_style *style;
	struct view_presenter *presenter;
	struct view_frames *frames;
	/* The memory of the lines of the times of the page's loading (NULL: not asked for), from before the script thread starts to after it ended. */
	struct view_watch *watch;
	struct front_call *settling;
	int64_t input_oldest_us;
	int64_t input_pending;
	uint64_t input_wait_ns;
	int64_t commit_us;
	int present_seen;
	/* The view is not seen (front_show writes it under the lock): no frame is committed, so none is owed to a round. */
	int hidden;
	/* The round runs a new size, and the end of the full screen that came with it waits for the round after it (the script thread's). */
	int sized;
	int leaving;
	int64_t tick_us;
	int64_t chance_us;
	int64_t empty_us;
	unsigned ticks;
	/* What the last round took without the turn of the page's tasks, and how long that turn is in this one so far (the script thread's). */
	int64_t round_us;
	int64_t turn_us;
	uint64_t drawn_serial;
	int64_t drawn_input_us;
	int64_t drawn_place_us;
	int64_t drawn_nav;
	layout_unit drawn_scroll;
	int presents;
	/* The scroller's number, what it names, the last number given, and the distances queued under it that the page has run (the script thread's). */
	struct view_roll_key roll_key;
	uint64_t roll_number;
	uint64_t roll_last;
	int64_t roll_told;
	/* Where the scroller stood in the picture drawn last (under the lock). */
	layout_unit picture_roll;
};

/*
 * The front whose script thread the calling thread is (NULL on every other
 * thread): set by the script thread itself when it starts, so that it
 * knows itself without reading the handle the program's thread stores.
 */
static PORTABLE_THREAD_LOCAL struct view_front *front_current;

static void front_video_redraw(void *context);
static void front_run(void *argument);
static void front_enter(void *context);
static void front_loop(struct view_front *front);
static int front_idle(struct view_front *front);
static int front_free_time(struct view_front *front, int timeout);
static void front_idle_sweep(struct view_front *front, int *timeout);
static void front_execute(struct view_front *front, struct front_item *item);
static uint64_t front_roll_number(struct view_front *front);
static int front_roll_owed(struct view_front *front);
static void front_fullscreen_left(struct view_front *front);
static struct browser_drop *front_drop_copy(const struct browser_drop *drop);
static void front_show(struct view_front *front, int visible);
static void front_publish(struct view_front *front);
static void front_publish_answers(struct view_front *front);
static int front_commit(struct view_front *front, unsigned width, unsigned height, double scale, int *shown);
static int front_commit_empty(struct view_front *front, unsigned width, unsigned height, double scale, int64_t now);
static int front_commit_held(struct view_front *front, uint32_t page_serial, unsigned width, unsigned height, double scale);
static int front_commit_shown(struct view_front *front, const struct view_commit *old, const struct view_commit *commit);
static int front_commit_allowed(struct view_front *front, const struct view_snapshot *next, int64_t now);
static void front_commit_deadline(struct view_front *front, int *timeout);
static void front_tick_deadline(struct view_front *front, int *timeout);
static int front_push(struct browser_view *view, struct front_item *item);
static void front_roll_mark(struct view_front *front, struct front_item *item);
static void front_moves_merge(struct front_item *last, struct front_item *item);
static void front_move_of(struct bind_move *move, const struct front_item *item);
static int front_input_kind(int kind);
static int front_input_demand(const struct front_item *item);
static void front_input_settle(struct view_front *front, const struct wb_vector *taken, size_t index);
static void front_unit_noted(void *context, int64_t length_us, int counted);
static int front_scroll_superseded(const struct wb_vector *taken, size_t index);
static void front_stop_work(struct view_front *front, uint32_t task);
static int front_leave(struct browser_view *view, struct front_item *item);
static void front_leave_begun(struct view_front *front);
static void front_leave_end(struct view_front *front);
static void front_leaver_run(void *argument);
static void front_watch_pressed(struct browser_view *view, int pressed);
static void front_abort_waits(struct view_front *front);
static int front_note(struct view_front *front, struct front_note *note);
static void front_note_free(struct front_note *note);
static void front_item_free(struct front_item *item);
static void front_snapshot_free(struct view_snapshot *snapshot);
static int front_snapshot_copy(const struct view_snapshot *from, struct view_snapshot *to);
static int front_snapshot_same(const struct view_snapshot *left, const struct view_snapshot *right);
static int front_string_same(const char *left, const char *right);
static char *front_copy(const char *text);
static char *front_copy_bytes(const char *text, size_t length);
static void front_ring(void *context);
static void front_opener_ring(void *context);
static void front_redraw(void *context, struct browser_view *view);
static void front_title(void *context, struct browser_view *view, const char *title);
static void front_committed(void *context, struct browser_view *view);
static void front_load(void *context, struct browser_view *view, enum browser_load_state state, const char *url, int error, const char *reason);
static enum browser_policy front_link(void *context, struct browser_view *view, const char *href);
static void front_console(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void front_script_error(void *context, struct browser_view *view, int error);
static void front_authenticate(void *context, struct browser_view *view, const struct browser_authenticator_request *request);
static void front_choose_file(void *context, struct browser_view *view, const struct browser_file_request *request);
static int front_open_window(void *context, struct browser_view *view, const struct browser_open_request *request);
static int front_fullscreen(void *context, struct browser_view *view, int on);
static int front_resubmit(void *context, struct browser_view *view, uint64_t id);
static int front_resubmit_push(struct browser_view *view, uint64_t id, int number, int leaves);
static void front_focus_left(void *context, struct browser_view *view, int backward);
static void front_drag_text(void *context, struct browser_view *view, const struct browser_clipboard_item *items, size_t count);
static int front_drag_start(void *context, struct browser_view *view, const struct browser_drag *drag);
static struct browser_image *front_picture_copy(const struct browser_image *picture);
static void front_drag_answer(void *context, struct browser_view *view, unsigned action);
static void front_context_menu(void *context, struct browser_view *view, float x, float y, unsigned edits, const char *link);
static void front_zoom(void *context, struct browser_view *view, int step);
static void front_library_ask(void *context, struct browser_view *view, int what);
static void front_find_told(void *context, struct browser_view *view, const struct browser_find *found);
static void front_find_ask(void *context, struct browser_view *view, int step);
static void front_close_window(void *context, struct browser_view *view);
static int front_clipboard(void *context, struct browser_view *view, const struct browser_clipboard_request *request);
static void front_clipboard_tell(struct browser_view *view, const struct front_item *item);
static void front_clipboard_supersede(struct view_front *front, struct browser_view *view, int scripted, uint64_t waiting);
static struct browser_open_request *front_open_copy(const struct browser_open_request *request);
static void front_open_drop(void *context, uint64_t number);
static void front_tell(struct view_front *front, struct front_note *note);
static int front_call(struct browser_view *view, int kind, struct front_call *call);
static void front_answer(struct view_front *front, struct front_call *call, int error);
static int front_commit_now(struct view_front *front);
static void front_settled(struct view_front *front, int *timeout);

/*
 * Makes a view of its own threads: the front, then the script thread,
 * which makes the view itself and runs it; returns when the view was made
 * (0, with *view) or could not be (the error: ENOMEM, EAGAIN when the
 * thread could not start, or the view's own).
 */
int
view_front_create(
	const struct browser_view_options *options,
	struct browser_view **view)
{
	struct view_front *front;
	size_t stack;
	int error;

	/* The front, with the program's options and callbacks. */
	front = calloc(1, sizeof(*front));
	if (front == NULL)
		return ENOMEM;
	front->options = *options;
	if (options->callbacks != NULL)
		front->program = *options->callbacks;
	wb_vector_init(&front->items, sizeof(struct front_item));
	wb_vector_init(&front->notes, sizeof(struct front_note));
	vm_agent_init(&front->agent);
	front->scale_queued = 1.0;
	front->drag_answered = ~0U;
	front->published.range_error = ENOENT;
	front->published.progress = -1;
	front->shown.range_error = ENOENT;
	front->shown.progress = -1;
	front->present_seen = 1;
	front->empty_us = wb_stats_now_us() + FRONT_EMPTY_WAIT_US;

	/* The callbacks the view calls on the script thread, which become notifications. */
	front->inner.redraw = front_redraw;
	front->inner.title = front_title;
	front->inner.committed = front_committed;
	front->inner.load = front_load;
	front->inner.link = front_link;
	front->inner.console = front_console;
	front->inner.script_error = front_script_error;
	if (front->program.authenticate != NULL)
		front->inner.authenticate = front_authenticate;
	if (front->program.open_window != NULL)
		front->inner.open_window = front_open_window;
	if (front->program.fullscreen != NULL)
		front->inner.fullscreen = front_fullscreen;
	if (front->program.clipboard != NULL)
		front->inner.clipboard = front_clipboard;
	if (front->program.focus_left != NULL)
		front->inner.focus_left = front_focus_left;
	if (front->program.drag_text != NULL)
		front->inner.drag_text = front_drag_text;
	if (front->program.drag_start != NULL)
		front->inner.drag_start = front_drag_start;
	if (front->program.drag_answer != NULL)
		front->inner.drag_answer = front_drag_answer;
	if (front->program.choose_file != NULL)
		front->inner.choose_file = front_choose_file;
	if (front->program.context_menu != NULL)
		front->inner.context_menu = front_context_menu;
	if (front->program.resubmit != NULL)
		front->inner.resubmit = front_resubmit;
	if (front->program.zoom != NULL)
		front->inner.zoom = front_zoom;
	if (front->program.library_ask != NULL)
		front->inner.library_ask = front_library_ask;
	if (front->program.find_told != NULL)
		front->inner.find_told = front_find_told;
	if (front->program.find_ask != NULL)
		front->inner.find_ask = front_find_ask;
	if (front->program.close_window != NULL)
		front->inner.close_window = front_close_window;
	front->inner.context = front;

	/* Its lock and condition. */
	error = wb_mutex_init(&front->lock);
	if (error == 0)
		error = wb_cond_init(&front->changed);
	if (error == 0)
		error = wb_cond_init(&front->answered);
	if (error == 0)
		error = wb_cond_init(&front->leave_changed);
	if (error != 0) {
		wb_cond_destroy(&front->leave_changed);
		wb_cond_destroy(&front->answered);
		wb_cond_destroy(&front->changed);
		wb_mutex_destroy(&front->lock);
		free(front);
		return error;
	}

	/* The lines of the times of the page's loading, when they are asked for. */
	front->watch = view_watch_create();

	/* The script thread, with a stack for deep scripts (smaller where the address space is). */
	stack = WB_SCRIPT_STACK_64;
	if (sizeof(void *) < 8U)
		stack = WB_SCRIPT_STACK_32;
	error = wb_thread_start("browser-script", stack, front_run, front, &front->thread);
	if (error != 0) {
		wb_cond_destroy(&front->leave_changed);
		wb_cond_destroy(&front->answered);
		wb_cond_destroy(&front->changed);
		wb_mutex_destroy(&front->lock);
		view_watch_destroy(front->watch);
		free(front);
		return error;
	}

	/* The creation's outcome. */
	wb_mutex_lock(&front->lock);

	while (!front->created)
		wb_cond_wait(&front->changed, &front->lock);
	error = front->error;

	wb_mutex_unlock(&front->lock);

	/* What the program's options pointed at is its own (valid during this call only): the front keeps none of it. */
	front->options.window_name = NULL;
	front->options.session_source = NULL;
	front->options.session_origin = NULL;

	/* A view that could not be made ended its thread. */
	if (error != 0) {
		wb_thread_join(&front->thread);
		wb_cond_destroy(&front->leave_changed);
		wb_cond_destroy(&front->answered);
		wb_cond_destroy(&front->changed);
		wb_mutex_destroy(&front->lock);
		wb_vector_release(&front->items);
		wb_vector_release(&front->notes);
		view_watch_destroy(front->watch);
		free(front);
		return error;
	}

	/* Succeeded: the view runs on its thread. */
	*view = front->view;
	return 0;
}

/*
 * Ends a view of its own threads, from the program's thread: the task that
 * runs is asked to end and a request it waits for is woken, the script
 * thread is told to end the view and is joined, and the front goes.
 */
void
view_front_destroy(
	struct browser_view *view)
{
	struct view_front *front;
	struct front_item *item;
	struct front_note *note;
	size_t index;
	uint64_t until;
	uint64_t now;
	uint32_t left;
	uint32_t task;
	int stop;

	/* No task is stopped for a navigation any more: the end has a wait of its own. */
	front = view_front_of(view);
	front_leave_end(front);

	/* The end, which the script thread sees before any entry left. */
	wb_mutex_lock(&front->lock);

	portable_atomic_store(&front->ending, 1, PORTABLE_RELEASE);
	wb_cond_broadcast(&front->changed);

	/* A moment for the task that runs to end by itself, so that the page hears that it closes. */
	until = wb_os_monotonic_ns() + (uint64_t)FRONT_CLOSE_WAIT_MS * 1000000U;
	for (;;) {
		if (front->closing)
			break;
		now = wb_os_monotonic_ns();
		if (now >= until)
			break;
		left = (uint32_t)((until - now + 999999U) / 1000000U);
		(void)wb_cond_wait_for(&front->changed, &front->lock, left);
	}
	stop = !front->closing;
	if (stop)
		front->stopping = 1;

	wb_mutex_unlock(&front->lock);

	/* A task that did not end in time is stopped where it is (its page hears nothing then), and the waits are woken. */
	if (stop) {
		task = vm_agent_task_current(&front->agent);
		front_stop_work(front, task);
		wb_mutex_lock(&front->lock);

		front->stopping = 0;
		wb_cond_broadcast(&front->changed);

		wb_mutex_unlock(&front->lock);
	}

	/* The thread ends the view and itself. */
	wb_thread_join(&front->thread);

	/* What was left: entries, notifications, the states and the latest committed frame. */
	for (index = 0; index < front->items.count; index++) {
		item = wb_vector_at(&front->items, index);
		front_item_free(item);
	}

	/* Frees each note still queued. */
	for (index = 0; index < front->notes.count; index++) {
		note = wb_vector_at(&front->notes, index);
		front_note_free(note);
	}

	/* Releases the tables and the state published last. */
	wb_vector_release(&front->items);
	wb_vector_release(&front->notes);
	front_snapshot_free(&front->published);
	front_snapshot_free(&front->shown);
	view_commit_release(front->latest);
	wb_cond_destroy(&front->leave_changed);
	wb_cond_destroy(&front->answered);
	wb_cond_destroy(&front->changed);
	wb_mutex_destroy(&front->lock);
	view_watch_destroy(front->watch);
	free(front);
}

/*
 * Tells whether a call into a view is the program's to hand to the front
 * (1: the view runs on its own threads and the caller is not its script
 * thread) or is to be run as it is (0).
 */
int
view_front_window(
	const struct browser_view *view)
{
	struct view_front *front;

	/* A view of the caller's thread has no front. */
	front = view_front_of(view);
	if (front == NULL)
		return 0;

	/* The script thread runs the view itself. */
	if (front_current == front)
		return 0;

	/* The program's call. */
	return 1;
}

/* Queues a load of a location (follow: resolved against the page shown, as a link) as a new step. */
int
view_front_load(
	struct browser_view *view,
	const char *location,
	int follow)
{
	struct front_item item;
	int error;

	/* The entry, with its own copy of the location. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_LOAD;
	if (follow)
		item.kind = FRONT_FOLLOW;
	item.text = front_copy(location);
	if (item.text == NULL)
		return ENOMEM;

	/* The page shown may go away: the task it runs ends first. */
	error = front_leave(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the load is queued. */
	return 0;
}

/* Queues the load of a page's request for a new window as the view's first step (a copy of the request is kept). */
int
view_front_open(
	struct browser_view *view,
	const struct browser_open_request *request)
{
	struct front_item item;
	int error;

	/* The entry, with its own copy of the request. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_OPEN;
	item.open = front_open_copy(request);
	if (item.open == NULL)
		return ENOMEM;

	/* The page shown may go away: the task it runs ends first. */
	error = front_leave(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the load is queued. */
	return 0;
}

/* Queues a step through the history (0 is a reload). */
int
view_front_go(
	struct browser_view *view,
	int steps)
{
	const struct view_snapshot *shown;
	struct front_item item;
	int possible;
	int within;
	int moves;
	int error;

	/* A step outside the history the program sees does nothing. */
	possible = browser_view_can_go(view, steps);
	if (!possible)
		return 0;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_GO;
	item.number = steps;

	/*
	 * A step among the page's own entries leaves the page and what it does,
	 * as does a reload that only asks whether to send a POST again; one that
	 * leaves the document, or a reload, waits only so long for its task.
	 */
	shown = view_front_snapshot(view);
	moves = steps;
	if (steps == -1)
		moves = shown->reach.back;
	else if (steps == 1)
		moves = shown->reach.forward;
	within = view_reach_within(&shown->reach, moves);
	if (!within && (steps != 0 || !shown->resubmits))
		error = front_leave(view, &item);
	else
		error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the step is queued. */
	return 0;
}

/* Queues a stop of the load under way (the page's scripts go on). */
void
view_front_stop(
	struct browser_view *view)
{
	struct front_item item;

	/* The entry (only a lack of memory loses it). */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_STOP;
	(void)front_push(view, &item);
}

/* Queues a new size. */
int
view_front_resize(
	struct browser_view *view,
	unsigned width,
	unsigned height,
	double scale)
{
	struct view_front *front;
	struct front_item item;
	int error;

	front = view_front_of(view);

	/* The entry (a scale of 0 keeps the view's own). */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_RESIZE;
	item.width = width;
	item.height = height;
	item.x = scale;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/*
	 * The program's places (its last placed scroll, the state it reads) count the device pixels of the scale queued from
	 * here on: the places it placed before are turned to it, so a scroll placed after the size is from where the view
	 * will be, not from where it was.
	 */
	if (scale > 0.0 && scale != front->scale_queued) {
		front->place_last_y = front->place_last_y * scale / front->scale_queued;
		front->scale_queued = scale;
	}

	/* Succeeded: the size is queued. */
	return 0;
}

/* Queues the state of the program's window (the answer to a fullscreen request, or a change). */
void
view_front_fullscreen(
	struct browser_view *view,
	int state)
{
	struct front_item item;

	/* The entry (only a lack of memory loses it); no two are merged, each is told. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_FULLSCREEN;
	item.number = state;
	(void)front_push(view, &item);
}

/* Queues the answer to a resubmit question, for the script thread. */
int
view_front_resubmit_answer(
	struct browser_view *view,
	uint64_t id,
	int again)
{
	const struct view_snapshot *shown;
	int number;
	int leaves;
	int error;

	/* A POST sent again is a navigation, which waits only so long for the page's task as a reload does. */
	number = 0;
	leaves = 0;
	shown = view_front_snapshot(view);
	if (again) {
		number = 1;
		leaves = shown->resubmits;
	}

	/* The entry. */
	error = front_resubmit_push(view, id, number, leaves);
	if (error != 0)
		return ENOMEM;

	/* Succeeded: the answer is queued. */
	return 0;
}

/* Queues an answer about a resubmit question: 1 to send again (leaves: the page is left by it), 0 not to, -1 when the program could not ask. */
static int
front_resubmit_push(
	struct browser_view *view,
	uint64_t id,
	int number,
	int leaves)
{
	struct front_item item;
	int error;

	/* The entry: the question's number and the answer. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_RESUBMIT;
	item.sequence = id;
	item.number = number;
	if (leaves)
		error = front_leave(view, &item);
	else
		error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the answer is queued. */
	return 0;
}

/* Queues a color scheme. */
void
view_front_color_scheme(
	struct browser_view *view,
	int scheme)
{
	struct front_item item;

	/* The entry (only a lack of memory loses it). */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_SCHEME;
	item.number = scheme;
	(void)front_push(view, &item);
}

/* Queues whether the view is seen. */
void
view_front_visible(
	struct browser_view *view,
	int visible)
{
	struct front_item item;

	/* The entry (only a lack of memory loses it). */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_VISIBLE;
	item.number = visible;
	(void)front_push(view, &item);
}

/* Queues the screen's size. */
void
view_front_screen(
	struct browser_view *view,
	unsigned width,
	unsigned height)
{
	struct front_item item;

	/* The entry (only a lack of memory loses it). */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_SCREEN;
	item.width = width;
	item.height = height;
	(void)front_push(view, &item);
}

/* Queues a scroll placed by the program. */
int
view_front_scroll_to(
	struct browser_view *view,
	double x,
	double y)
{
	const struct view_snapshot *shown;
	struct view_front *front;
	struct front_item item;
	int error;

	/* No page shown has no scroll. */
	shown = view_front_snapshot(view);
	if (shown->url == NULL)
		return ENOENT;

	/* The entry, numbered in the order the program placed them. */
	front = view_front_of(view);
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_SCROLL_TO;
	item.x = x;
	item.y = y;
	item.sequence = front->scroll_sent + 1U;
	item.place = front->place_sent + 1U;

	/* The scale its pixels count, for the thread that runs it. */
	item.scale = front->scale_queued;

	/* What it moves from: the page's scroll as published when no placement waits, else where the last placement put it, moved with the content since. */
	item.held = shown->scroll_held;
	item.base = front->place_last_y + (shown->scroll_held - front->place_last_held) * front->scale_queued;
	if (front->scroll_sent == front->shown.scroll_done)
		item.base = shown->scroll_y * view_front_scale_ratio(view);
	error = front_push(view, &item);
	if (error != 0)
		return error;
	front->scroll_sent++;
	front->place_sent++;
	front->place_last_y = y;
	front->place_last_held = shown->scroll_held;

	/* Succeeded: the scroll is queued. */
	return 0;
}

/*
 * Reports how many device pixels the program counts for one the state it
 * reads (the shown snapshot) counts: the scale queued over the scale the
 * state was published at (1 when they are the same, or the state has none yet).
 */
double
view_front_scale_ratio(
	const struct browser_view *view)
{
	const struct view_front *front;

	/* No state yet, or the same scale: the state's pixels are the program's. */
	front = view_front_of(view);
	if (front->shown.scale <= 0.0 || front->scale_queued <= 0.0)
		return 1.0;
	return front->scale_queued / front->shown.scale;
}

/* Queues the program's shift of the content past an end. */
int
view_front_overscroll(
	struct browser_view *view,
	double dx,
	double dy)
{
	struct view_front *front;
	struct front_item item;
	int error;

	/* The entry, numbered in the order the program placed them. */
	front = view_front_of(view);
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_OVERSCROLL;
	item.dx = dx;
	item.dy = dy;
	item.place = front->place_sent + 1U;
	error = front_push(view, &item);
	if (error != 0)
		return error;
	front->place_sent++;

	/* Succeeded: the shift is queued. */
	return 0;
}

/* Queues a move of the pointer. */
int
view_front_pointer_move(
	struct browser_view *view,
	float x,
	float y,
	uint32_t modifiers)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_MOVE;
	item.x = x;
	item.y = y;
	item.modifiers = modifiers;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the move is queued. */
	return 0;
}

/* Queues a press or a release of a button. */
int
view_front_pointer_button(
	struct browser_view *view,
	float x,
	float y,
	int button,
	int pressed,
	uint32_t modifiers)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_BUTTON;
	item.x = x;
	item.y = y;
	item.number = button;
	item.pressed = pressed;
	item.modifiers = modifiers;
	front_watch_pressed(view, pressed);
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the button is queued. */
	return 0;
}

/* Queues the pointer's leaving. */
int
view_front_pointer_leave(
	struct browser_view *view)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_LEAVE;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the leave is queued. */
	return 0;
}

/* Queues the giving up of the press under way. */
int
view_front_cancel_press(
	struct browser_view *view)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_CANCEL_PRESS;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the cancel is queued. */
	return 0;
}

/* Queues a copy of what a drag from outside brings (browser_view_drag_offer). */
int
view_front_drag_offer(
	struct browser_view *view,
	const struct browser_drop *drop)
{
	struct front_item item;
	int error;

	/* The entry, with its own copy. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_DRAG_OFFER;
	item.drop = front_drop_copy(drop);
	if (item.drop == NULL)
		return ENOMEM;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the offer is queued. */
	return 0;
}

/* Queues a move of the view's own drag (browser_view_drag_over), with its flags. */
int
view_front_drag_over(
	struct browser_view *view,
	float x,
	float y,
	uint32_t modifiers,
	unsigned flags)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_DRAG_OVER;
	item.x = x;
	item.y = y;
	item.modifiers = modifiers;
	item.number = (int)flags;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the move is queued. */
	return 0;
}

/* Queues the drag's leaving the view. */
int
view_front_drag_leave(
	struct browser_view *view)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_DRAG_LEAVE;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the leave is queued. */
	return 0;
}

/* Queues the drag's drop on the view. */
int
view_front_drag_drop(
	struct browser_view *view,
	float x,
	float y,
	uint32_t modifiers,
	unsigned flags)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_DRAG_DROP;
	item.x = x;
	item.y = y;
	item.modifiers = modifiers;
	item.number = (int)flags;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the drop is queued. */
	return 0;
}

/* Queues the drag's end, with what was done with it. */
int
view_front_drag_end(
	struct browser_view *view,
	unsigned action)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_DRAG_END;
	item.number = (int)action;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the end is queued. */
	return 0;
}

/* Queues a finger's going down, moving, lifting or being taken away (BROWSER_TOUCH_*, the number of the finger in sequence). */
int
view_front_touch(
	struct browser_view *view,
	int kind,
	uint32_t contact,
	float x,
	float y,
	uint32_t modifiers)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_TOUCH;
	item.number = kind;
	item.sequence = contact;
	item.x = x;
	item.y = y;
	item.modifiers = modifiers;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the finger is queued. */
	return 0;
}

/* Queues a step of the program's scroll gesture: its beginning (0), a move (1), its end (2) or its release at the velocity dx, dy (3). */
int
view_front_scroll_gesture(
	struct browser_view *view,
	int step,
	uint32_t gesture,
	float x,
	float y,
	float dx,
	float dy)
{
	struct front_item item;

	memset(&item, 0, sizeof(item));
	item.kind = FRONT_SCROLL_GESTURE;
	item.number = step;
	item.sequence = gesture;
	item.x = x;
	item.y = y;
	item.dx = dx;
	item.dy = dy;
	return front_push(view, &item);
}

/* Queues a tap of a finger that was lifted (the button the tap presses and lets go). */
int
view_front_touch_tap(
	struct browser_view *view,
	uint32_t contact,
	float x,
	float y,
	int button,
	uint32_t modifiers)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_TOUCH_TAP;
	item.number = button;
	item.sequence = contact;
	item.x = x;
	item.y = y;
	item.modifiers = modifiers;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the tap is queued. */
	return 0;
}

/* Queues a turn of the wheel, or (notify) the page's being told of a turn it was scrolled for. */
int
view_front_wheel(
	struct browser_view *view,
	float x,
	float y,
	float delta_x,
	float delta_y,
	uint32_t modifiers,
	int notify)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = notify ? FRONT_WHEEL_NOTIFY : FRONT_WHEEL;
	item.x = x;
	item.y = y;
	item.dx = delta_x;
	item.dy = delta_y;
	item.modifiers = modifiers;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the turn is queued. */
	return 0;
}

/* Queues a key pressed or let go, with its own copies of the names and the text. */
int
view_front_key(
	struct browser_view *view,
	const char *key,
	const char *code,
	const char *text,
	int pressed,
	int repeat,
	uint32_t modifiers)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_KEY;
	item.pressed = pressed;
	item.other = repeat;
	item.modifiers = modifiers;
	item.text = front_copy(key);
	item.code = front_copy(code);
	item.typed = front_copy(text);
	if (item.text == NULL || item.code == NULL || item.typed == NULL) {
		front_item_free(&item);
		return ENOMEM;
	}

	/* Pushes the item to the front's queue. */
	front_watch_pressed(view, pressed);
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the key is queued. */
	return 0;
}

/* Queues the program's gaining or losing the focus. */
int
view_front_focus(
	struct browser_view *view,
	int focused)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_FOCUS;
	item.number = focused;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the focus is queued. */
	return 0;
}

/* Queues what the keys type into the view's text input. */
int
view_front_text_mode(
	struct browser_view *view,
	unsigned mode)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_TEXT_MODE;
	item.number = (int)mode;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the mode is queued. */
	return 0;
}

/* Queues a focus of a field by its purpose; the answer is the field callback. */
int
view_front_focus_field(
	struct browser_view *view,
	const char *autocomplete)
{
	struct front_item item;
	int error;

	/* The entry, with its own copy of the token. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_FOCUS_FIELD;
	item.text = front_copy(autocomplete);
	if (item.text == NULL)
		return ENOMEM;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the focus is queued. */
	return 0;
}

/* Queues the words of a search in the page (browser_view_find); find_told answers. */
int
view_front_find(
	struct browser_view *view,
	const char *text,
	unsigned flags)
{
	struct front_item item;
	int error;

	/* The entry, with its own copy of the words. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_FIND;
	item.number = (int)flags;
	item.text = front_copy(text);
	if (item.text == NULL)
		return ENOMEM;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the search is queued. */
	return 0;
}

/* Queues the end of the search in the page. */
int
view_front_find_end(
	struct browser_view *view)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_FIND_END;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the end is queued. */
	return 0;
}

/* Queues a move to the next place found, or the one before. */
int
view_front_find_next(
	struct browser_view *view,
	int backward)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_FIND_NEXT;
	item.number = backward;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the move is queued. */
	return 0;
}

/* Queues the end of the search with the place marked selected. */
int
view_front_find_select(
	struct browser_view *view)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_FIND_SELECT;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the selection is queued. */
	return 0;
}

/* Queues the text an input method composes, for the text input's session the program saw. */
int
view_front_compose(
	struct browser_view *view,
	const char *preedit,
	int begin,
	int end)
{
	struct front_item item;
	int error;

	/* The entry, with its own copy of the text. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_COMPOSE;
	item.number = begin;
	item.other = end;
	item.checked = 1;
	item.session = view_front_snapshot(view)->text_session;
	item.text = front_copy(preedit);
	if (item.text == NULL)
		return ENOMEM;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the composition is queued. */
	return 0;
}

/* Queues text committed (checked: only into the session the program saw). */
int
view_front_commit_text(
	struct browser_view *view,
	int checked,
	uint64_t session,
	const char *text,
	uint32_t delete_before,
	uint32_t delete_after)
{
	struct front_item item;
	int error;

	/* The entry, with its own copy of the text. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_COMMIT;
	item.checked = checked;
	item.session = session;
	item.delete_before = delete_before;
	item.delete_after = delete_after;
	item.text = front_copy(text);
	if (item.text == NULL)
		return ENOMEM;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* The text input's context is not told until the script thread has run it. */
	view_front_of(view)->commits_queued++;

	/* Succeeded: the text is queued. */
	return 0;
}

/* Queues a request for the image at a place; the answer is the image callback. */
int
view_front_request_image(
	struct browser_view *view,
	float x,
	float y)
{
	struct front_item item;
	int error;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_IMAGE;
	item.x = x;
	item.y = y;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the request is queued. */
	return 0;
}

/* Queues the program's answer to a request for an authenticator, for the script thread (which copies nothing: the answer is the entry's). */
int
view_front_authenticator_answer(
	struct browser_view *view,
	uint64_t id,
	const struct browser_authenticator_result *result)
{
	struct front_item item;
	int error;

	/* The entry, with its own copy of the answer. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_AUTHENTICATE;
	item.sequence = id;
	item.answer = view_authenticator_result_copy(result);
	if (item.answer == NULL)
		return ENOMEM;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the answer is queued. */
	return 0;
}

/* Queues the program's answer to a request for files, for the script thread, with a copy of its paths. */
int
view_front_files_answer(
	struct browser_view *view,
	uint64_t id,
	const char *const *paths,
	size_t count)
{
	struct front_item item;
	int error;

	/* The entry, with its own copy of the paths (none for a cancel). */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_FILES;
	item.sequence = id;
	item.path_count = count;
	if (count != 0) {
		item.paths = view_file_paths_copy(paths, count);
		if (item.paths == NULL)
			return ENOMEM;
	}
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* Succeeded: the answer is queued. */
	return 0;
}

/* Queues the answer to a request of the clipboard, for the script thread: its error, and a copy of the forms of a read (NULL: none). */
int
view_front_clipboard_answer(
	struct browser_view *view,
	uint64_t id,
	int error,
	const struct bind_clipboard_data *data)
{
	struct front_item item;
	struct bind_clipboard_data *copy;
	size_t index;
	int copied;
	int pushed;

	/* The entry. */
	memset(&item, 0, sizeof(item));
	item.kind = FRONT_CLIPBOARD;
	item.sequence = id;
	item.number = error;

	/* The forms, copied; without room for them the request ends with that. */
	copy = NULL;
	copied = 0;
	if (data != NULL && data->count != 0) {
		copy = malloc(sizeof(*copy));
		if (copy == NULL) {
			copied = ENOMEM;
		} else {
			bind_clipboard_data_init(copy);
			for (index = 0; index < data->count && copied == 0; index++)
				copied = bind_clipboard_data_add(copy, data->items[index].type, data->items[index].data, data->items[index].length);
		}

		/* A copy that is not whole is let go. */
		if (copied != 0 && copy != NULL) {
			bind_clipboard_data_release(copy);
			free(copy);
			copy = NULL;
		}

		/* The entry has the forms, or why there are none. */
		if (copied != 0)
			item.number = copied;

		/* The record goes with the entry. */
		item.clipboard = copy;
	}

	/* The entry goes to the script thread, which lets it go. */
	pushed = front_push(view, &item);
	if (pushed != 0)
		return pushed;

	/* The program hears that there was no memory. */
	if (copied != 0)
		return copied;

	/* Succeeded: the answer is queued. */
	return 0;
}

/*
 * Settles a view of its own threads for the program (browser_view_settle):
 * after the commands queued before it, the script thread runs the page as
 * it runs in a window, on the page's own clock, until it is at rest (no
 * fetch under way, and the clock at budget or no timer due by then),
 * commits it and answers.  The program's callbacks are called on the
 * calling thread meanwhile, as their news comes.
 */
int
view_front_settle(
	struct browser_view *view,
	double budget,
	unsigned flags)
{
	struct front_call call;
	int error;

	/* The call, answered once the page is at rest. */
	memset(&call, 0, sizeof(call));
	call.budget = budget;
	call.flags = flags;
	error = front_call(view, FRONT_SETTLE, &call);
	if (error != 0)
		return error;

	/* Succeeded: the page is at rest and committed. */
	return 0;
}

/* Dumps the page of a view of its own threads for the program (browser_view_dump), made on the script thread after the commands queued before it. */
int
view_front_dump(
	struct browser_view *view,
	enum browser_dump kind,
	char **text,
	size_t *length)
{
	struct front_call call;
	int error;

	/* The call; a text made for a call that failed after all goes. */
	*text = NULL;
	*length = 0;
	memset(&call, 0, sizeof(call));
	call.kind = (int)kind;
	error = front_call(view, FRONT_DUMP, &call);
	if (error != 0) {
		free(call.text);
		return error;
	}

	/* Succeeded: the text is the program's. */
	*text = call.text;
	*length = call.length;
	return 0;
}

/* Commits the page of a view of its own threads as it is now, after the commands queued before it, for the program's drawing (browser_view_draw_pixels). */
int
view_front_frame(
	struct browser_view *view)
{
	struct front_call call;
	int error;

	/* The call. */
	memset(&call, 0, sizeof(call));
	error = front_call(view, FRONT_FRAME, &call);
	if (error != 0)
		return error;

	/* Succeeded: the latest committed frame is the page as it is now. */
	return 0;
}

/*
 * Reports whether a task of the view's pages runs now (1) or not (0), from
 * any thread: the number of the one that has run longest and how long, in
 * milliseconds.  The page's top and its iframes of its origin take turns
 * in the view's agent; each frame of another origin has its own agent, and
 * runs beside them.
 */
int
view_front_script_busy(
	const struct browser_view *view,
	uint32_t *task,
	uint32_t *milliseconds)
{
	struct view_front *front;
	uint32_t other_task;
	uint32_t other_milliseconds;
	int other_busy;
	int busy;

	/* The view's agent's word. */
	front = view_front_of(view);
	busy = vm_agent_task_since(&front->agent, task, milliseconds);

	/* The frames of other agents', the longer of the two kept. */
	other_busy = view_remotes_busy(view_frames_remotes(front->frames), &other_task, &other_milliseconds);
	if (other_busy && (!busy || other_milliseconds > *milliseconds)) {
		*task = other_task;
		*milliseconds = other_milliseconds;
		busy = 1;
	}

	/* Whether any of them runs a task. */
	return busy;
}

/*
 * Ends the task of the view's pages of a number, from the program's
 * thread, as front_stop_work ends the page's for a navigation but leaving
 * the page: the task leaves at the engine's next look, and what it waits
 * for (a synchronous XMLHttpRequest, a parser's script) is woken.  Only
 * the agent that runs the task is asked (task numbers are the process's):
 * the view's, or a frame's of another origin, whose other tasks go on.
 * Reports 0, or ESRCH when that task does not run any more (it ended, or
 * another began).  A wait the next task began in the moment between the
 * two looks at the number may be woken too: it fails as a network error
 * would.
 */
int
view_front_stop_script(
	struct browser_view *view,
	uint32_t task)
{
	struct view_front *front;
	struct net_loader *loader;
	uint32_t running;
	int error;

	/* A task of a frame of another agent, when the view's agent does not run it. */
	front = view_front_of(view);
	running = vm_agent_task_current(&front->agent);
	if (task == 0U)
		return ESRCH;
	if (running != task) {
		error = view_remotes_stop(view_frames_remotes(front->frames), task);
		return error;
	}

	/* The view's agent's task. */
	vm_agent_request_termination(&front->agent, task);

	/* Its waits, woken while it still runs (the loader lives as long as the view); the frames of other agents go on. */
	running = vm_agent_task_current(&front->agent);
	if (running == task) {
		loader = view_loader(view);
		if (loader != NULL)
			net_loader_client_abort_waited(net_loader_own_client(loader));
		view_frames_abort_agent_waited(front->frames);
	}

	/* Succeeded: the task is asked to end. */
	return 0;
}

/* Tells whether a scroll the program placed has not reached the state it reads (the script thread has not run it, or has not published it yet). */
int
view_front_scroll_pending(
	const struct browser_view *view)
{
	const struct view_front *front;

	/* A view of the caller's thread has no front. */
	front = view_front_of(view);
	if (front == NULL)
		return 0;

	/* The numbers of the scrolls placed and of the ones the shown state has run. */
	return front->scroll_sent != front->shown.scroll_done;
}

/* Reports the state the program's getters read (the one browser_view_process brought up last). */
const struct view_snapshot *
view_front_snapshot(
	const struct browser_view *view)
{
	struct view_front *front;

	/* The program's copy. */
	front = view_front_of(view);
	return &front->shown;
}

/*
 * Copies the focused field's text around the caret from the state shown
 * (browser_view_text_context).  While a commit queued is not yet in that
 * state it gives none (0): an older text would be taken as the field's
 * answer to the commit.
 */
int
view_front_text_context(
	const struct browser_view *view,
	char *text,
	size_t size,
	size_t *cursor,
	int *purpose,
	unsigned *hints)
{
	const struct view_snapshot *shown;
	const struct view_front *front;
	size_t length;

	/* A commit the script thread has not run yet. */
	shown = view_front_snapshot(view);
	front = view_front_of(view);
	if (shown->commits_done < front->commits_queued)
		return 0;

	/* The focus takes no text, or there is no room. */
	if (!shown->has_context || shown->context_text == NULL || size == 0)
		return 0;

	/* As much of the value as fits, ending at a character's start. */
	length = strlen(shown->context_text);
	if (length >= size) {
		length = size - 1U;
		while (length > 0 && ((unsigned char)shown->context_text[length] & 0xC0U) == 0x80U)
			length--;
	}

	/* Copies the text, cut at a character boundary. */
	memcpy(text, shown->context_text, length);
	text[length] = '\0';

	/* The caret inside what was copied, and what the control is for. */
	*cursor = shown->cursor;
	if (*cursor > length)
		*cursor = length;
	*purpose = shown->purpose;
	*hints = shown->hints;

	/* Succeeded: the focus takes text. */
	return 1;
}

/*
 * The program's side of browser_view_process: the state the script thread
 * published last becomes the one the getters read, then the program's
 * callbacks are called with the notifications that waited, in order.
 */
void
view_front_process(
	struct browser_view *view)
{
	struct view_front *front;
	struct view_snapshot next;
	struct wb_vector notes;
	struct front_note *note;
	struct front_note dropped;
	char line[96];
	size_t lost;
	size_t index;
	size_t told;
	int pushed;
	int copied;
	int error;

	/* The notifications up to the first one whose state is not published yet (it and those after it wait), the lines dropped, and a copy of the newest state. */
	front = view_front_of(view);
	memset(&next, 0, sizeof(next));
	copied = 0;
	error = 0;
	wb_mutex_lock(&front->lock);

	notes = front->notes;
	wb_vector_init(&front->notes, sizeof(struct front_note));
	told = notes.count;
	for (index = 0; index < notes.count; index++) {
		note = wb_vector_at(&notes, index);
		if (note->held && told == notes.count)
			told = index;

		/* A waiting one goes back to the queue, in order, and is marked moved here (one that cannot is told now). */
		if (index >= told) {
			pushed = wb_vector_push(&front->notes, note);
			note->held = 0;
			if (pushed == 0)
				note->held = FRONT_NOTE_MOVED;
		}
	}

	/* Takes the count of console lines dropped for want of room. */
	lost = front->console_dropped;
	front->console_dropped = 0;
	front->redraw_noted = 0;
	front->wake_owed = 0;
	if (front->published.serial != front->shown.serial) {
		error = front_snapshot_copy(&front->published, &next);
		copied = 1;
	}

	wb_mutex_unlock(&front->lock);

	/* The new state for the getters (the old one's strings go now). */
	if (copied && error == 0) {
		front_snapshot_free(&front->shown);
		front->shown = next;
	} else if (copied) {
		front_snapshot_free(&next);
	}

	/* Each notification that may be told, told and let go (the waiting ones are the queue's again). */
	for (index = 0; index < notes.count; index++) {
		note = wb_vector_at(&notes, index);
		if (note->held == FRONT_NOTE_MOVED)
			continue;
		front_tell(front, note);
		front_note_free(note);
	}

	/* Releases the table of the notes taken. */
	wb_vector_release(&notes);

	/* The console lines there was no room for, in one line. */
	if (lost != 0) {
		memset(&dropped, 0, sizeof(dropped));
		dropped.kind = FRONT_NOTE_CONSOLE;
		dropped.level = 1;
		snprintf(line, sizeof(line), "%zu console lines were dropped", lost);
		dropped.text = line;
		dropped.length = strlen(line);
		front_tell(front, &dropped);
	}
}

/* Holds the latest committed frame of a view of its own threads, from any thread (NULL before the first). */
struct view_commit *
view_front_commit(
	struct browser_view *view)
{
	struct view_front *front;
	struct view_commit *commit;

	/* The latest, held before the front may let it go. */
	front = view_front_of(view);
	wb_mutex_lock(&front->lock);

	commit = front->latest;
	if (commit != NULL)
		portable_atomic_fetch_add(&commit->refs, 1U, PORTABLE_RELAXED);

	wb_mutex_unlock(&front->lock);

	/* Succeeded: the frame, or none yet. */
	return commit;
}

/*
 * Reports where a committed frame's scroller is drawn with what the program
 * placed: the frame's place plus what was queued that the page had not run,
 * within the scroll the person may move it to.
 */
layout_unit
view_roll_place(
	const struct view_roll *roll,
	const struct view_draw *draw)
{
	int64_t place;

	/* Nothing queued for it: where the frame has it. */
	if (roll->id == 0U || draw->roll_id != roll->id)
		return roll->y;

	/* Succeeded: moved by what waits. */
	place = (int64_t)roll->y + (draw->roll_sum - roll->told);
	if (place < (int64_t)roll->low)
		place = roll->low;
	if (place > (int64_t)roll->high)
		place = roll->high;
	return (layout_unit)place;
}

/* Reports, on the view's script thread, the number of the page's scroller the drawing may move. */
uint64_t
view_front_roll_number(
	struct browser_view *view)
{
	struct view_front *front;
	uint64_t number;

	/* A view of the caller's thread has none. */
	front = view_front_of(view);
	if (front == NULL)
		return 0U;

	/* Succeeded: the front's. */
	number = front_roll_number(front);
	return number;
}

/*
 * Holds the latest committed frame of a view of its own threads as
 * view_front_commit does, and takes what the program placed last in the same
 * hold of the front's lock, so that the placement and the frame are of one
 * moment.
 */
struct view_commit *
view_front_commit_draw(
	struct browser_view *view,
	struct view_draw *draw)
{
	struct view_front *front;
	struct view_commit *commit;

	/* The latest, held before the front may let it go, and the placement with it. */
	front = view_front_of(view);
	wb_mutex_lock(&front->lock);

	commit = front->latest;
	if (commit != NULL) {
		portable_atomic_fetch_add(&commit->refs, 1U, PORTABLE_RELAXED);
		front->taken_serial = commit->serial;
	}
	*draw = front->draw;

	wb_mutex_unlock(&front->lock);

	/* Succeeded: the frame, or none yet. */
	return commit;
}

/* Lets go of a hold on a committed frame, from any thread (NULL is nothing); the last frees it and lets go of its scene. */
void
view_commit_release(
	struct view_commit *commit)
{
	unsigned refs;

	/* Nothing held, or held by others still. */
	if (commit == NULL)
		return;
	refs = portable_atomic_sub_fetch(&commit->refs, 1U, PORTABLE_ACQ_REL);
	if (refs != 0U)
		return;

	/* The last: the scene's hold, then the frame. */
	paint_scene_release(commit->scene);
	free(commit);
}

/*
 * Notes, from the drawing thread, that a committed frame was drawn at a
 * scroll: the present that follows tells the view how long the inputs it
 * shows waited.  The same frame drawn again keeps the input its first
 * drawing took.
 */
void
view_front_drawn(
	struct browser_view *view,
	const struct view_commit *commit,
	layout_unit drawn_scroll,
	int64_t place_us)
{
	struct view_front *front;
	uint64_t drawn;
	int64_t none;

	/* A view of the caller's thread has no front, and no frame to wait for. */
	front = view_front_of(view);
	if (front == NULL)
		return;

	/* The scroll drawn, also when the frame is drawn again at another (the drawing of a placement the view's thread has not run). */
	portable_atomic_store(&front->drawn_scroll, drawn_scroll, PORTABLE_RELAXED);

	/* A placement drawn waits for its present from when the latest placement the frame shows was made (the first frame drawn since the last present keeps its time). */
	none = 0;
	if (place_us != 0)
		(void)portable_atomic_compare_exchange(&front->drawn_place_us, &none, place_us, 0, PORTABLE_RELAXED, PORTABLE_RELAXED);

	/* A frame drawn again is not a new one. */
	drawn = portable_atomic_load(&front->drawn_serial, PORTABLE_ACQUIRE);
	if (drawn == commit->serial)
		return;

	/* The frame's input and navigation first, then its number, which a present reads before them. */
	portable_atomic_store(&front->drawn_input_us, commit->input_us, PORTABLE_RELAXED);
	portable_atomic_store(&front->drawn_nav, commit->nav, PORTABLE_RELAXED);
	portable_atomic_store(&front->drawn_serial, commit->serial, PORTABLE_RELEASE);
}

/*
 * Notes, from the drawing thread, the picture it starts to draw: a committed
 * frame at a scroll and the scroll of the boxes that stay with the
 * viewport, with the page's place over it or without (marked), or none
 * (commit NULL: a drawing that failed, or one that differs at each drawing).
 * A frame committed since with the same scene at that scroll, or with one
 * that draws the same picture there, is not drawn again.
 */
void
view_front_drawing(
	struct browser_view *view,
	const struct view_commit *commit,
	layout_unit scroll,
	layout_unit pin,
	int marked,
	layout_unit roll)
{
	struct view_front *front;

	/* A view of the caller's thread has no front. */
	front = view_front_of(view);
	if (front == NULL)
		return;

	/* The picture, under the lock the commits look at it with. */
	wb_mutex_lock(&front->lock);

	front->picture_serial = commit != NULL ? commit->serial : 0U;
	front->picture_scroll = scroll;
	front->picture_pin = pin;
	front->picture_marked = marked;
	front->picture_roll = roll;

	wb_mutex_unlock(&front->lock);
}

/* Reports the scroll the drawing thread drew last, from any thread (0 before the first drawing). */
layout_unit
view_front_drawn_scroll(
	const struct browser_view *view)
{
	const struct view_front *front;

	/* The scroll of the last drawing. */
	front = view_front_of(view);
	return portable_atomic_load(&front->drawn_scroll, PORTABLE_RELAXED);
}

/*
 * Tells a view of its own threads, from the drawing thread, that a frame
 * was presented: the view counts how long the input the frame shows waited
 * and the navigation's first present, and the script thread takes it as the
 * chance for the page's animation frames and its rendering update.  A
 * number of 0 is the frame drawn last.
 */
void
view_front_presented(
	struct browser_view *view,
	uint64_t serial)
{
	struct view_front *front;
	struct view_stats *stats;
	int64_t now;
	int64_t input_us;
	int64_t place_us;
	int64_t nav;
	uint64_t drawn;

	/* The drawing thread tells of presents: a frame owed may wait for the next. */
	front = view_front_of(view);
	portable_atomic_store(&front->presents, 1, PORTABLE_RELEASE);

	/* The frame drawn last, which a number of 0 stands for. */
	stats = view_stats_of(view);
	drawn = portable_atomic_load(&front->drawn_serial, PORTABLE_ACQUIRE);
	if (serial == 0)
		serial = drawn;

	/* The present of the frame drawn last: its input's wait ends, once, and the navigation's first present is marked. */
	if (serial != 0 && serial == drawn) {
		now = wb_stats_now_us();
		input_us = portable_atomic_exchange(&front->drawn_input_us, 0, PORTABLE_RELAXED);
		if (input_us != 0)
			view_stats_input_presented(stats, now - input_us);
		place_us = portable_atomic_exchange(&front->drawn_place_us, 0, PORTABLE_RELAXED);
		if (place_us != 0)
			view_stats_place_presented(stats, now - place_us);
		nav = portable_atomic_load(&front->drawn_nav, PORTABLE_RELAXED);
		if (nav == portable_atomic_load(&stats->nav_count, PORTABLE_ACQUIRE))
			view_stats_mark(stats, VIEW_MARK_PRESENT_FIRST, now);
		if (front->watch != NULL)
			view_watch_presented(front->watch, serial, now);
	}

	/* The chance, and the script thread wakes. */
	wb_mutex_lock(&front->lock);

	/* The time of the first present the thread has not taken yet, for the wait the animation frames have until it runs them. */
	if (!front->opportunity)
		front->opportunity_us = wb_stats_now_us();
	front->opportunity = 1;
	wb_cond_signal(&front->changed);

	wb_mutex_unlock(&front->lock);

	/* The frames of other agents count it too (their animation frames wait for the presents). */
	if (front->frames != NULL)
		view_remotes_presented(view_frames_remotes(front->frames));
}

/* Reports how many entries wait in a view's mailbox now (merged ones count once). */
size_t
view_front_queued(
	const struct browser_view *view)
{
	struct view_front *front;
	size_t count;

	/* The mailbox's length, under its lock. */
	front = view_front_of(view);
	wb_mutex_lock(&front->lock);

	count = front->items.count;

	wb_mutex_unlock(&front->lock);

	/* Succeeded: the count. */
	return count;
}

/*
 * Reports the times of the lines of the page's loading (view_watch_times):
 * -1 each when they are not asked for.
 */
void
view_front_watched(
	const struct browser_view *view,
	int64_t *still_ms,
	int64_t *play_ms)
{
	const struct view_front *front;

	/* Nothing is known without them. */
	*still_ms = -1;
	*play_ms = -1;
	front = view_front_of(view);
	if (front != NULL && front->watch != NULL)
		view_watch_times(front->watch, still_ms, play_ms);
}

/*
 * Tells, on the script thread or an iframe's, whether the work of a round
 * should yield now (1): an entry waits in the mailbox for the thread, a
 * frame owed is waiting to be committed (the drawing thread presented
 * since), or, on an iframe's thread, the script thread waits for the agent
 * (it took its entries, or its news, present or timers came).  The round
 * then ends early and the rest of its work comes in the next one.
 */
int
view_front_yield_wanted(
	const struct browser_view *view)
{
	struct view_front *front;
	int wanted;

	/* A view of the caller's thread has no mailbox. */
	front = view_front_of(view);
	if (front == NULL)
		return 0;

	/* An entry that waits, or a present the frame owed waits for (the mailbox is under its lock). */
	wb_mutex_lock(&front->lock);

	wanted = front->items.count != 0;
	if (front->dirty && !front->hidden && (front->present_seen || front->opportunity))
		wanted = 1;

	wb_mutex_unlock(&front->lock);

	/* The script thread waits for the agent an iframe's thread holds. */
	if (!wanted)
		wanted = view_frames_top_waiting(front->frames);

	/* Whether the round should end. */
	return wanted;
}

/*
 * Tells, on the script thread, whether the page's tasks that are due go on
 * running in the round (1), elapsed microseconds after their turn began:
 * without it a page whose frames each take longer than a present's time
 * would run one task between two of them.  An iframe's thread that is waited
 * for ends the turn, and so does an entry in the mailbox once the turn had
 * its least time.
 */
int
view_front_turn_left(
	const struct browser_view *view,
	int64_t elapsed)
{
	struct view_front *front;
	int64_t limit;
	int ending;
	int asked;

	/* A view of the caller's thread runs a round for each call. */
	front = view_front_of(view);
	if (front == NULL)
		return 0;
	front->turn_us = elapsed;

	/* What waits for the thread. */
	wb_mutex_lock(&front->lock);
	asked = front->items.count != 0;
	ending = front->ending;
	wb_mutex_unlock(&front->lock);
	if (ending || view_frames_top_waiting(front->frames))
		return 0;

	/* Half as long as the last round's own work, within the bounds; the least when something was asked for. */
	limit = asked ? 0 : front->round_us / 2;
	if (limit < FRONT_TURN_MIN_US)
		limit = FRONT_TURN_MIN_US;
	if (limit > FRONT_TURN_MAX_US)
		limit = FRONT_TURN_MAX_US;
	return elapsed < limit;
}

/*
 * Reports how many works the view's pages lent to its style thread and how
 * long they waited for them in all, in nanoseconds (0 and 0 for a view of
 * the caller's thread); any thread may ask.
 */
void
view_front_lend_counts(
	const struct browser_view *view,
	uint64_t *lends,
	uint64_t *waited_ns)
{
	struct view_front *front;

	/* A view of the caller's thread lends nothing. */
	*lends = 0;
	*waited_ns = 0;
	front = view_front_of(view);
	if (front == NULL)
		return;

	/* The style thread's counts. */
	view_style_counts(front->style, lends, waited_ns);
}

/* Reports the threads of a front's iframes (NULL before the script thread made them and after it ended them). */
struct view_frames *
view_front_frames(
	struct view_front *front)
{
	/* The script thread's. */
	return front->frames;
}

/* Reports the agent a front's pages run their tasks in. */
struct vm_agent *
view_front_agent(
	struct view_front *front)
{
	/* The front's own. */
	return &front->agent;
}

/*
 * Reports whether an input of the person waits for the page, from any
 * thread: 1 with how long the oldest has waited, in milliseconds, or 0
 * (and 0 in *milliseconds) when none waits.
 */
int
view_front_input_waiting(
	const struct browser_view *view,
	uint32_t *milliseconds)
{
	struct view_front *front;
	uint64_t since_ns;
	uint64_t now_ns;
	uint64_t waited;

	/* The moment the oldest was queued. */
	front = view_front_of(view);
	*milliseconds = 0U;
	since_ns = portable_atomic_load(&front->input_wait_ns, PORTABLE_ACQUIRE);
	if (since_ns == 0U)
		return 0;

	/* How long ago, on the same clock (an input queued after the load reads as no wait yet). */
	now_ns = wb_os_monotonic_ns();
	waited = 0;
	if (now_ns > since_ns)
		waited = (now_ns - since_ns) / 1000000U;
	if (waited > UINT32_MAX)
		waited = UINT32_MAX;
	*milliseconds = (uint32_t)waited;

	/* Succeeded: an input waits. */
	return 1;
}

/*
 * Begins a unit of work of the view's script thread (vm_agent_unit_begin;
 * weak for a phase of the round) in the view's agent, for the callers that
 * know the view but not its agent (the loader's callbacks).  Returns what
 * view_front_unit_end takes (NULL: none began, nor in a view of the
 * caller's own thread).
 */
void *
view_front_unit_begin(
	struct browser_view *view,
	int weak)
{
	struct view_front *front;
	struct vm_agent *unit;

	/* Only a view of its own threads has an agent that counts units. */
	front = view_front_of(view);
	if (front == NULL)
		return NULL;

	/* The agent's unit. */
	unit = vm_agent_unit_begin(&front->agent, weak);

	/* Succeeded: the unit, or none. */
	return unit;
}

/* Ends the unit view_front_unit_begin began. */
void
view_front_unit_end(
	void *unit)
{
	/* The agent's unit. */
	vm_agent_unit_end(unit);
}

/*
 * Wakes the drawing for a new scene of a frame of another agent (from
 * its thread) or a new picture of a video (from the presenter's): the
 * latest committed frame is drawn again with it.  Before the first
 * committed frame nothing is woken, since a drawing then has nothing to
 * draw; that frame's own wake shows what came before it.
 */
void
view_front_wake_drawing(
	struct view_front *front)
{
	int committed;

	/* The program has no drawing thread to wake. */
	if (front == NULL || front->options.frame_wake == NULL)
		return;

	/* Whether there is a frame to draw again. */
	wb_mutex_lock(&front->lock);

	committed = front->latest != NULL;

	wb_mutex_unlock(&front->lock);
	if (!committed)
		return;

	/* The program's drawing thread, with no lock of the front held. */
	front->options.frame_wake(front->options.frame_wake_context);
}

/* The board of videos' call for a picture that came (context is the front), on the presenter's thread. */
static void
front_video_redraw(
	void *context)
{
	/* The latest committed frame is drawn again, when there is one. */
	view_front_wake_drawing(context);
}

/*
 * The script thread: starts the style thread, makes the view with its own
 * frame as the pages' stack base and the front's callbacks and wake, tells
 * the program's thread how that went, runs the view until its end, and
 * ends it and the style thread.
 */
static void
front_run(
	void *argument)
{
	struct browser_view_options options;
	struct view_front *front;
	struct browser_view *view;
	struct browser_instance *instance;
	int error;
	int entered;

	/* This thread knows itself as the front's. */
	front = argument;
	front_current = front;

	/* The style thread, which the agent lends the pages' heaps to for their style, layout and display lists, and the iframes' threads. */
	error = view_style_start(front_enter, front, &front->style);
	if (error == 0)
		vm_agent_set_lender(&front->agent, view_style_lend, front->style);
	if (error == 0)
		error = view_frames_create(&front->agent, front_ring, front_enter, front, &front->frames);

	/* The view, of this thread. */
	options = front->options;
	options.threading = BROWSER_THREADING_CALLER;

	/* The number is taken by the registry entry below, which only a view of its own threads has. */
	options.window_number = 0U;
	options.stack_base = PORTABLE_FRAME_ADDRESS();
	options.callbacks = &front->inner;
	options.wake = front_ring;
	options.wake_context = front;
	options.gpu = NULL;
	options.frame_wake = NULL;
	options.frame_wake_context = NULL;
	view = NULL;
	if (error == 0) {
		view_frames_enter(front->frames);
		error = browser_view_create(&options, &view);
		if (error == 0) {
			view_attach_front(view, front);
			front->view = view;

			/* The presenter thread of the view's videos (a view whose presenter could not start has its pages take the pictures themselves); the program draws again when it leaves a picture. */
			if (view_video_of(view) != NULL) {
				view_video_set_redraw(view_video_of(view), front_video_redraw, front);
				(void)view_presenter_start(view_video_of(view), &front->presenter);
			}
			view_frames_set_view(front->frames, view);

			/* Joins the instance's window registry; failure leaves the view running without a row, and gives back the number of a request. */
			instance = view_instance_of(view);
			entered = opener_enter(instance->openers, front->options.window_number, front_opener_ring, front->frames);
			if (entered != 0)
				browser_open_drop(instance, front->options.window_number);

			/* A view made with a number begins with a blank page that gives its place to the next document. */
			if (front->options.window_number != 0U)
				view_opened(view);
			front_publish(front);
		}

		/* Leaves the frames' section entered before the view was made. */
		view_frames_leave(front->frames);
	}

	/* The program's thread hears how it went. */
	wb_mutex_lock(&front->lock);

	front->error = error;
	front->created = 1;
	wb_cond_broadcast(&front->changed);

	wb_mutex_unlock(&front->lock);

	/* A view that could not be made ends here, with its frames and its style thread. */
	if (error != 0) {
		view_frames_destroy(front->frames);
		front->frames = NULL;
		vm_agent_set_lender(&front->agent, NULL, NULL);
		view_style_stop(front->style);
		front->style = NULL;
		return;
	}

	/* The view runs until its end, then goes (its iframes' threads with its pages), then the style thread that served its pages. */
	vm_agent_set_unit_hook(&front->agent, front_unit_noted, front);
	front_loop(front);

	/* The program hears that the loop ended; a stop it began ends before the view closes (it reads the view's loader). */
	wb_mutex_lock(&front->lock);

	while (front->stopping)
		wb_cond_wait(&front->changed, &front->lock);
	front->closing = 1;
	wb_cond_broadcast(&front->changed);

	wb_mutex_unlock(&front->lock);

	/* The presenter ends before the view's pages and board go. */
	view_presenter_stop(front->presenter);
	front->presenter = NULL;
	view_frames_enter(front->frames);

	/* The hook reads the view, which goes below; the iframes' threads read it at each of their units, so it is taken away with the agent held. */
	vm_agent_set_unit_hook(&front->agent, NULL, NULL);

	/* The page hears that the view closes, then the iframes' waits are woken (the program did not stop them). */
	view_close_page(view);

	/* What waits for other views' message ports goes before the window leaves the registry. */
	view_remotes_bridges_end(front->frames);

	/* Leaves the window registry after unload handlers have finished and before frames are destroyed. */
	instance = view_instance_of(view);
	opener_leave(instance->openers, front->frames);
	front_abort_waits(front);
	browser_view_destroy(view);
	view_frames_leave(front->frames);
	view_frames_destroy(front->frames);
	front->frames = NULL;
	vm_agent_set_lender(&front->agent, NULL, NULL);
	view_style_stop(front->style);
	front->style = NULL;
}

/* The style thread's first call: it knows itself as the front's too (the view's calls it may make are its own). */
static void
front_enter(
	void *context)
{
	/* The front's thread. */
	front_current = context;
}

/*
 * The script thread's loop: waits for an entry, the loader's news or the
 * view's next timer, takes the agent from the iframes' threads, runs the
 * entries that came (each a task), the view's round (whose timer
 * callbacks, network callbacks, event dispatches and microtask checkpoints
 * are each a task, and whose layout, parse and the like are tasks of their
 * own between them), publishes, answers the calls the program waits in (a
 * settle once the page is at rest), and gives the agent back, until the
 * view's end.
 */
static void
front_loop(
	struct view_front *front)
{
	struct wb_vector taken;
	struct front_item *item;
	struct view_stats *stats;
	struct vm_agent *unit;
	char rect[VIEW_WATCH_RECT_MAX];
	uint32_t page_serial;
	int loading;
	size_t index;
	int64_t now;
	int64_t waited;
	int64_t opportunity_us;
	int64_t idle_us;
	int64_t round_started;
	double chain_base;
	double chain_held;
	int opportunity;
	int answering;
	int changed;
	int chained;
	int timeout;
	int free_time;
	int ending;
	int idle;
	int found;

	/* The view's counters, which the round's tasks and waits are noted in. */
	stats = view_stats_of(front->view);

	/* The first wait's bound (the page's timers are the agent's). */
	view_frames_enter(front->frames);
	timeout = browser_view_timeout(front->view);
	view_frames_leave(front->frames);

	/* Round after round. */
	for (;;) {
		/* The looks at the page of the lines of its times go on while it is quiet. */
		idle_us = 0;
		if (front->watch != NULL) {
			idle_us = wb_stats_now_us();
			if (timeout < 0 || timeout > VIEW_WATCH_TICK_MS)
				timeout = VIEW_WATCH_TICK_MS;
		}

		/* The wait: for an entry, news or the end, at most until the next timer. */
		wb_mutex_lock(&front->lock);

		if (front->items.count == 0 && !front->rung && !front->ending && !front->opportunity) {
			if (timeout < 0)
				wb_cond_wait(&front->changed, &front->lock);
			else
				(void)wb_cond_wait_for(&front->changed, &front->lock, (uint32_t)timeout);
		}

		/* Takes the entries queued, which this round runs. */
		taken = front->items;
		wb_vector_init(&front->items, sizeof(struct front_item));
		front->presses = 0;
		front->rung = 0;
		opportunity = front->opportunity;
		opportunity_us = front->opportunity_us;
		front->opportunity = 0;
		ending = front->ending;

		wb_mutex_unlock(&front->lock);

		/* The round's own work is timed without the turn its tasks have. */
		round_started = wb_stats_now_us();
		front->turn_us = 0;

		/* How long the thread had nothing to do. */
		if (front->watch != NULL)
			view_watch_idle(idle_us, wb_stats_now_us());

		/* The agent, which an iframe's thread may hold for its turn. */
		view_frames_enter(front->frames);

		/* How long each entry waited, in the mailbox and then for the agent (both delay its run). */
		now = wb_stats_now_us();
		for (index = 0; index < taken.count; index++) {
			item = wb_vector_at(&taken, index);
			waited = now - item->pushed_us;
			if (waited < 0)
				waited = 0;
			portable_atomic_fetch_add(&stats->mailbox_wait_us, waited, PORTABLE_RELAXED);
			view_stats_raise(&stats->mailbox_wait_max_us, waited);
		}

		/* What the iframes' threads did with the focus since the last round. */
		(void)view_focus_settle(front->view);

		/* Each entry in order, as a task, unless the view is ending (a call is answered after the round). */
		chain_base = 0.0;
		chain_held = 0.0;
		chained = 0;
		answering = 0;
		front->sized = 0;
		front_fullscreen_left(front);
		for (index = 0; index < taken.count; index++) {
			item = wb_vector_at(&taken, index);
			ending = portable_atomic_load(&front->ending, PORTABLE_ACQUIRE);
			if (!ending && front_scroll_superseded(&taken, index)) {
				/* A scroll a later one of the round replaces (only the shift past an end between): not run, but counted as done in its order; the one that is run moves from where the first of them did. */
				front->scroll_done = item->sequence;
				front->place_done = item->place;
				if (!chained) {
					chain_base = item->base;
					chain_held = item->held;
				}
				chained = 1;
			} else if (!ending) {
				if (item->kind == FRONT_SCROLL_TO && chained) {
					item->base = chain_base + (item->held - chain_held) * item->scale;
					chained = 0;
				}

				/* The entry, with when the program made it; what it did with the focus is told as it ends, so that what is typed later is not taken for older. */
				view_set_input_time(front->view, item->pushed_us);
				if (front_input_kind(item->kind))
					bind_event_input_time(item->made_us);

				/* One that leaves the page has waited for the task before it: that is over as the entry's own task begins. */
				if (item->leaves)
					front_leave_begun(front);

				/* The entry's task. */
				unit = vm_agent_unit_begin(&front->agent, 0);
				front_execute(front, item);
				vm_agent_unit_end(unit);

				/* A move drawn ahead is in the page now, whether or not the page moved by it. */
				if (item->roll_id != 0U && item->roll_id == front_roll_number(front))
					front->roll_told += item->roll_moved;
				bind_event_input_time(0);
				view_set_input_time(front->view, 0);
				(void)view_focus_settle(front->view);

				/* A finger that went down or a scroll gesture that began has an answer the program waits for. */
				if (item->kind == FRONT_TOUCH || (item->kind == FRONT_SCROLL_GESTURE && (item->number == FRONT_GESTURE_BEGIN || item->number == FRONT_GESTURE_BEGIN_PAD)))
					answering = 1;

				/* An input run waits for the next committed frame; the oldest of them is the one the frame's wait is measured from. */
				if (front_input_kind(item->kind)) {
					if (front->input_oldest_us == 0 || item->stamp_us < front->input_oldest_us)
						front->input_oldest_us = item->stamp_us;
					front->input_pending++;
				}
			} else if (item->call != NULL) {
				front_answer(front, item->call, ECANCELED);
				item->call = NULL;
			}

			/* The entry is answered: an input of the person it was no longer waits, whatever came of it. */
			if (front_input_demand(item))
				front_input_settle(front, &taken, index);

			/* Frees the entry. */
			front_item_free(item);
		}

		/* The end, with the settle that waited. */
		ending = portable_atomic_load(&front->ending, PORTABLE_ACQUIRE);
		if (ending) {
			for (index = 0; index < taken.count; index++) {
				item = wb_vector_at(&taken, index);
				if (item->call != NULL && item->call != front->settling)
					front_answer(front, item->call, item->call->error);
			}

			/* Answers the settle that was waiting, which the round ending cancels. */
			if (front->settling != NULL)
				front_answer(front, front->settling, ECANCELED);
			front->settling = NULL;
			wb_vector_release(&taken);
			view_frames_leave(front->frames);
			break;
		}

		/* The answers the entries made go to the program now, not after the round's timers and tasks. */
		if (answering)
			front_publish_answers(front);

		/* Reports a published page that disappeared before being shown; no script runs here. */
		view_opener_settle(front->view);

		/* What the frames of other agents asked of the page's documents, a task. */
		unit = vm_agent_unit_begin(&front->agent, 0);
		view_page_time_sync(front->view);
		view_frames_deliver(front->frames);
		view_opener_deliver(front->view);
		answering = view_scroll_settle(front->view);
		vm_agent_unit_end(unit);

		/* What a frame said of the program's scroll gesture goes to the program now too. */
		if (answering)
			front_publish_answers(front);
		(void)view_focus_settle(front->view);

		/* A present came: the page's animation frames are due in the round, and the frame owed may be committed. */
		if (opportunity) {
			/* The wait is counted only for animation frames that wait for it (a present a remote frame's commit brought is no wait of this page). */
			if (view_animation_waiting(front->view))
				wb_stats_add(WB_STAT_SHELL_PRESENT_RAF_US, wb_stats_now_us() - opportunity_us);
			front->present_seen = 1;
			front->tick_us = 0;
			front->ticks = 0;
			front->chance_us = opportunity_us;
			view_frame_opportunity(front->view);
		} else if (front->tick_us != 0 && wb_stats_now_us() >= front->tick_us) {
			/* The time of the animation frames of a page the window shows as it is came: they are due with no present. */
			front->chance_us = front->tick_us;
			front->tick_us = 0;
			front->ticks++;
			view_frame_opportunity(front->view);
		}

		/* The view's round (the news, the timers, the images): no task as a whole, its units of work are the tasks. */
		browser_view_process(front->view);

		/* The frame of another agent that has the focus after all that. */
		(void)view_focus_settle(front->view);

		/* What the program sees, with what the microtasks the rendering update left changed, and the calls of the round answered with it (a settle when the page is at rest). */
		front_publish(front);
		changed = view_rendering_checkpoint(front->view);
		if (changed)
			front_publish(front);
		front->round_us = wb_stats_now_us() - round_started - front->turn_us;

		/* Settles any published page lost during this round's processing before the thread may sleep. */
		view_opener_settle(front->view);
		for (index = 0; index < taken.count; index++) {
			item = wb_vector_at(&taken, index);
			if (item->call != NULL && item->call != front->settling)
				front_answer(front, item->call, item->call->error);
		}

		/* Releases the table of the taken entries. */
		wb_vector_release(&taken);

		/* The look at the page of the lines of its times; the place of the link to click goes the way of the console's lines. */
		if (front->watch != NULL) {
			loading = view_page_loading(front->view, &page_serial);
			found = view_watch_round(front->watch, view_page_shown(front->view), page_serial, loading, rect);
			if (found)
				front_console(front, front->view, 0, rect, strlen(rect));
		}

		/* The next wait's bound (no longer than a settle's next look), and the agent for the iframes' threads. */
		timeout = browser_view_timeout(front->view);
		if (front->settling != NULL)
			front_settled(front, &timeout);
		front_commit_deadline(front, &timeout);
		front_tick_deadline(front, &timeout);
		view_scroll_deadline(front->view, &timeout);

		/*
		 * Nothing queued and no timer soon: a collection the page's
		 * allocations will soon start runs now, not at the next input
		 * (the time it took is then taken off the wait).  It is told
		 * how long nothing is held up by it: the next frame, or an
		 * iframe's thread, may come before the wait ends.
		 */
		if (timeout < 0 || timeout >= FRONT_IDLE_COLLECT_MS) {
			idle = front_idle(front);
			free_time = front_free_time(front, timeout);
			if (idle) {
				/*
				 * The wait is worked out anew whatever this reports, which is only whether the old cells were
				 * collected: a copy of the young ones may have found targets of a FinalizationRegistry dead as
				 * well, whose calls are due now.
				 */
				(void)view_idle_collect(front->view, free_time);
				timeout = browser_view_timeout(front->view);
				if (front->settling != NULL)
					front_settled(front, &timeout);
				front_commit_deadline(front, &timeout);
				front_tick_deadline(front, &timeout);
				view_scroll_deadline(front->view, &timeout);
			}
		}

		/* The page hears in the next round, which begins at once, that the window left the full screen. */
		if (front->leaving)
			timeout = 0;

		/* Nothing queued: the dead cells the last collection left are finalized now, not by the allocations of the next input. */
		if (timeout != 0)
			front_idle_sweep(front, &timeout);
		view_frames_leave(front->frames);
	}
}

/* Whether the script thread has nothing to take: no entry, no news, no present, and no end. */
static int
front_idle(
	struct view_front *front)
{
	int idle;

	/* The mailbox, under its lock. */
	wb_mutex_lock(&front->lock);
	idle = front->items.count == 0 && !front->rung && !front->ending && !front->opportunity;
	wb_mutex_unlock(&front->lock);
	return idle;
}

/*
 * Reports how long the script thread has before something is held up by it, in
 * milliseconds and at least 1: the time it would wait (timeout; negative: no
 * bound), the time until an iframe's thread needs the agent, or the time until
 * the page's next frame, whichever is the least.  The wait says nothing of the
 * iframes' threads, which keep their own timers, nor of a present, which comes
 * about a frame's time after the last one.
 */
static int
front_free_time(
	struct view_front *front,
	int timeout)
{
	int64_t last;
	int64_t left;
	int waiting;
	int hidden;
	int frames;
	int wait;

	/* The wait itself, and what the iframes' threads have to do sooner. */
	wait = timeout;
	frames = view_frames_wait(front->frames);
	if (frames >= 0 && (wait < 0 || frames < wait))
		wait = frames;

	/* The last present for the page's animation frames, or the last commit for a frame that is owed; a view that is not seen has no frames. */
	last = 0;
	hidden = view_hidden(front->view);
	if (!hidden) {
		waiting = view_animation_waiting(front->view);
		if (waiting)
			last = front->chance_us;
		else if (front->dirty && front->latest != NULL)
			last = front->commit_us;
	}

	/* The frame after it, unless no present came for so long that none is counted on. */
	if (last != 0) {
		left = last + FRONT_FRAME_US - wb_stats_now_us();
		if (left >= -(int64_t)FRONT_COMMIT_WAIT_US) {
			left /= 1000;
			if (left < 0)
				left = 0;
			if (wait < 0 || left < wait)
				wait = (int)left;
		}
	}

	/* What is due already comes at any moment, which is no end of a round. */
	if (wait == 0)
		wait = 1;
	return wait;
}

/*
 * Finalizes the dead cells the page's last collection left, a slice at a
 * time while the script thread would wait: until none is left, an entry,
 * news or a present comes, an iframe's thread waits for the agent, or the
 * next timer is too near for another slice.  The time it took is taken off
 * the wait (timeout, in milliseconds; negative: no bound).
 */
static void
front_idle_sweep(
	struct view_front *front,
	int *timeout)
{
	int64_t began;
	int64_t spent;
	size_t before;
	size_t left;

	/* Slice after slice. */
	began = wb_stats_now_us();
	before = SIZE_MAX;
	for (;;) {
		/* The next timer is not held up, nor what came meanwhile. */
		spent = wb_stats_now_us() - began;
		if (*timeout >= 0 && spent + FRONT_IDLE_SWEEP_US >= (int64_t)*timeout * 1000)
			break;
		if (!front_idle(front) || view_frames_waited(front->frames))
			break;

		/* A heap that sweeps nothing (lent to another thread) is left until the next round. */
		left = view_idle_sweep(front->view, FRONT_IDLE_SWEEP_US);
		if (left == 0 || left >= before)
			break;
		before = left;
	}

	/* The wait is shorter by the time taken. */
	if (*timeout > 0) {
		spent = (wb_stats_now_us() - began) / 1000;
		*timeout = spent >= *timeout ? 0 : *timeout - (int)spent;
	}
}

/*
 * Tells the view, on the script thread, whether it is seen.  A view seen
 * again owes a frame at once, which the drawing thread is woken for even
 * when it draws the same as the frame it drew before the view was hidden.
 */
static void
front_show(
	struct view_front *front,
	int visible)
{
	int was_hidden;

	/* The view's own call; the front's copy of the state is read by the frames' threads. */
	was_hidden = view_hidden(front->view);
	wb_mutex_lock(&front->lock);

	front->hidden = !visible;

	wb_mutex_unlock(&front->lock);
	browser_view_set_visible(front->view, visible);
	if (!was_hidden || !visible)
		return;

	/* A frame is owed and waits for no present. */
	front->present_seen = 1;
	front->dirty = 1;

	/* No picture counts as drawn, so the frame wakes the drawing. */
	wb_mutex_lock(&front->lock);

	front->picture_serial = 0U;

	wb_mutex_unlock(&front->lock);
}

/*
 * Tells the page, on the script thread, that the window left the full
 * screen, when that waited for the frame of the window's new size
 * (front_execute).
 */
static void
front_fullscreen_left(
	struct view_front *front)
{
	struct vm_agent *unit;

	/* Nothing waits. */
	if (!front->leaving)
		return;
	front->leaving = 0;

	/* The view's own call, a task. */
	unit = vm_agent_unit_begin(&front->agent, 0);
	view_page_time_sync(front->view);
	browser_view_set_fullscreen(front->view, BROWSER_FULLSCREEN_NONE);
	vm_agent_unit_end(unit);
}

/* Runs one entry of the mailbox on the script thread (the view's calls run as a view of this thread). */
static void
front_execute(
	struct view_front *front,
	struct front_item *item)
{
	struct browser_view *view;
	struct browser_image *image;
	struct front_note note;
	float caret[4];
	uint64_t session;
	int error;

	/* The entry's call. */
	view = front->view;
	error = 0;
	memset(&note, 0, sizeof(note));

	/* The page's clock first: the entry's events read it. */
	view_page_time_sync(view);

	/* A newer state of the window, and a call the program waits in, come after the end of the full screen that waits. */
	if (item->kind == FRONT_FULLSCREEN || item->call != NULL)
		front_fullscreen_left(front);

	/* The lines of the times of the page's loading hear of a load that is asked for. */
	if (front->watch != NULL && (item->kind == FRONT_LOAD || item->kind == FRONT_FOLLOW || item->kind == FRONT_OPEN || item->kind == FRONT_GO))
		view_watch_navigate(front->watch);

	/* By what the entry asks. */
	switch (item->kind) {
	case FRONT_LOAD:
		error = browser_view_load(view, item->text);
		break;
	case FRONT_FOLLOW:
		error = browser_view_follow(view, item->text);
		break;
	case FRONT_OPEN:
		error = browser_view_open(view, item->open);
		break;
	case FRONT_GO:
		error = browser_view_go(view, item->number);
		break;
	case FRONT_STOP:
		browser_view_stop(view);
		break;
	case FRONT_RESIZE:
		error = browser_view_resize_scaled(view, item->width, item->height, item->x);
		front->sized = 1;
		front->dirty = 1;
		break;
	case FRONT_SCHEME:
		browser_view_set_color_scheme(view, (enum browser_color_scheme)item->number);
		front->dirty = 1;
		break;
	case FRONT_FULLSCREEN:
		/* The window left the full screen and has a new size: the element in that size is shown before the page, whose layout may take long. */
		if (item->number == BROWSER_FULLSCREEN_NONE && front->sized && front->latest != NULL) {
			front->leaving = 1;
			break;
		}

		/* Any other change is told at once. */
		browser_view_set_fullscreen(view, (enum browser_fullscreen)item->number);
		break;
	case FRONT_VISIBLE:
		front_show(front, item->number);
		break;
	case FRONT_SCREEN:
		browser_view_set_screen(view, item->width, item->height);
		break;
	case FRONT_SCROLL_TO:
		error = view_place_scroll(view, item->y, item->base);
		front->scroll_done = item->sequence;
		front->place_done = item->place;
		break;
	case FRONT_OVERSCROLL:
		error = browser_view_set_overscroll(view, item->dx, item->dy);
		front->place_done = item->place;
		break;
	case FRONT_MOVE:
		view_set_moves(view, item->moves, item->move_count);
		error = browser_view_pointer_move(view, (float)item->x, (float)item->y, item->modifiers);
		view_set_moves(view, NULL, 0);
		break;
	case FRONT_BUTTON:
		if (front->watch != NULL && item->pressed)
			view_watch_input(front->watch, item->stamp_us);
		error = browser_view_pointer_button(view, (float)item->x, (float)item->y, item->number, item->pressed, item->modifiers);
		break;
	case FRONT_LEAVE:
		error = browser_view_pointer_leave(view);
		break;
	case FRONT_CANCEL_PRESS:
		error = browser_view_cancel_press(view);
		break;
	case FRONT_DRAG_OFFER:
		/* A new drag's first answer is told. */
		if (item->drop->type_count != 0U)
			front->drag_answered = ~0U;
		error = browser_view_drag_offer(view, item->drop);
		break;
	case FRONT_DRAG_OVER:
		error = browser_view_drag_over(view, (float)item->x, (float)item->y, item->modifiers, (unsigned)item->number);
		break;
	case FRONT_DRAG_LEAVE:
		/* The next answer is told again: the program's drag asks anew when it comes back. */
		front->drag_answered = ~0U;
		error = browser_view_drag_leave(view);
		break;
	case FRONT_DRAG_DROP:
		front->drag_answered = ~0U;
		error = browser_view_drag_drop(view, (float)item->x, (float)item->y, item->modifiers, (unsigned)item->number);
		break;
	case FRONT_DRAG_END:
		front->drag_answered = ~0U;
		error = browser_view_drag_end(view, (unsigned)item->number);
		break;
	case FRONT_WHEEL:
		error = browser_view_wheel(view, (float)item->x, (float)item->y, (float)item->dx, (float)item->dy, item->modifiers);
		break;
	case FRONT_WHEEL_NOTIFY:
		error = browser_view_wheel_notify(view, (float)item->x, (float)item->y, (float)item->dx, (float)item->dy, item->modifiers);
		break;
	case FRONT_TOUCH:
		error = browser_view_touch(view, item->number, (uint32_t)item->sequence, (float)item->x, (float)item->y, item->modifiers);
		break;
	case FRONT_TOUCH_TAP:
		error = browser_view_touch_tap(view, (uint32_t)item->sequence, (float)item->x, (float)item->y, item->number, item->modifiers);
		break;
	case FRONT_SCROLL_GESTURE:
		if (item->number == 0)
			error = browser_view_scroll_begin(view, (uint32_t)item->sequence, (float)item->x, (float)item->y, (float)item->dx, (float)item->dy);
		else if (item->number == FRONT_GESTURE_BEGIN_PAD)
			error = browser_view_scroll_begin_pad(view, (uint32_t)item->sequence, (float)item->x, (float)item->y, (float)item->dx, (float)item->dy);
		else if (item->number == 1)
			error = browser_view_scroll_by(view, (uint32_t)item->sequence, (float)item->dx, (float)item->dy);
		else if (item->number == 2)
			error = browser_view_scroll_end(view, (uint32_t)item->sequence);
		else
			error = browser_view_scroll_release(view, (uint32_t)item->sequence, (float)item->dx, (float)item->dy);
		break;
	case FRONT_KEY:
		if (front->watch != NULL && item->pressed)
			view_watch_pressed(front->watch);
		error = browser_view_key(view, item->text, item->code, item->typed, item->pressed, item->other, item->modifiers);
		break;
	case FRONT_FOCUS:
		error = browser_view_focus(view, item->number);
		break;
	case FRONT_TEXT_MODE:
		error = browser_view_text_mode(view, (unsigned)item->number);
		break;
	case FRONT_FIND:
		error = browser_view_find(view, item->text, (unsigned)item->number);
		break;
	case FRONT_FIND_END:
		error = browser_view_find_end(view);
		break;
	case FRONT_FIND_NEXT:
		error = browser_view_find_next(view, item->number);
		break;
	case FRONT_FIND_SELECT:
		error = browser_view_find_select(view);
		break;
	case FRONT_FOCUS_FIELD:
		/* The focus, and the answer with the field's caret. */
		note.kind = FRONT_NOTE_FIELD;
		note.error = browser_view_focus_field(view, item->text);
		if (note.error == 0)
			(void)browser_view_text_target(view, caret);
		if (note.error == 0)
			memcpy(note.caret, caret, sizeof(caret));
		(void)front_note(front, &note);
		break;
	case FRONT_COMPOSE:
		/* A composing made for another session than the program saw is dropped. */
		session = browser_view_text_session(view);
		if (item->checked && session != item->session)
			break;
		error = browser_view_compose(view, item->text, item->number, item->other);
		break;
	case FRONT_COMMIT:
		/* Run, whatever becomes of it: the state published next tells the context after it. */
		front->commits_done++;

		/* Text for another session than the program saw is dropped. */
		session = browser_view_text_session(view);
		if (item->checked && session != item->session)
			break;
		error = browser_view_commit_text(view, item->text, item->delete_before, item->delete_after);
		break;
	case FRONT_SETTLE:
		/* The settle waits for the page to come to rest, looked at after each round. */
		front->settling = item->call;
		break;
	case FRONT_DUMP:
		/* The dump, as a view of this thread makes it. */
		item->call->error = browser_view_dump(view, (enum browser_dump)item->call->kind, &item->call->text, &item->call->length);
		break;
	case FRONT_FRAME:
		/* The page as it is now, committed for the drawing. */
		item->call->error = front_commit_now(front);
		break;
	case FRONT_AUTHENTICATE:
		/* The answer to a request of the page, which the script takes (the request may be over by now: nothing to tell). */
		(void)browser_view_authenticator_answer(view, item->sequence, item->answer);
		break;
	case FRONT_FILES:
		/* The answer to a request for files (one over by now takes nothing); one that cannot be kept ends as nothing chosen. */
		error = browser_view_files_answer(view, item->sequence, item->paths, item->path_count);
		if (error == ENOMEM)
			(void)browser_view_files_answer(view, item->sequence, NULL, 0);
		break;
	case FRONT_RESUBMIT:
		/* The program's answer about sending a POST again (a question over by now takes nothing). */
		if (item->number < 0)
			view_resubmit_refuse(view, item->sequence);
		else
			error = browser_view_resubmit_answer(view, item->sequence, item->number);
		break;
	case FRONT_CLIPBOARD:
		/* The program's answer about the clipboard (a request given up by now takes nothing). */
		front_clipboard_tell(view, item);
		break;
	case FRONT_IMAGE:
		/* The image, copied for the program, or why there is none. */
		note.kind = FRONT_NOTE_IMAGE;
		image = calloc(1, sizeof(*image));
		note.error = ENOMEM;
		if (image != NULL)
			note.error = browser_view_image_at(view, (float)item->x, (float)item->y, image);
		if (note.error == 0) {
			note.image = image;
		} else {
			free(image);
		}

		/* Hands the notification to the front's queue. */
		(void)front_note(front, &note);
		break;
	default:
		break;
	}

	/* A navigation that failed is the load's failure; another failure (but a stopped script) is the scripts'. */
	if (error == 0 || error == VM_TERMINATED)
		return;
	memset(&note, 0, sizeof(note));
	if (item->kind == FRONT_LOAD || item->kind == FRONT_FOLLOW || item->kind == FRONT_GO || item->kind == FRONT_OPEN) {
		note.kind = FRONT_NOTE_LOAD;
		note.state = BROWSER_LOAD_FAILED;
		note.error = error;
		note.text = front_copy(item->kind == FRONT_OPEN ? item->open->url : item->text);
		note.reason = front_copy("");
		(void)front_note(front, &note);
		return;
	}

	/* The scripts' error (an entry without a page is nothing). */
	if (error == ENOENT)
		return;
	note.kind = FRONT_NOTE_SCRIPT_ERROR;
	note.error = error;
	(void)front_note(front, &note);
}

/*
 * Publishes what the program sees after a round, on the script thread: the
 * view's state (with a new number when it changed), a new committed frame
 * when the view asked for a redraw or its size changed, and the program's
 * wake when it has something new.
 */
static void
front_publish(
	struct view_front *front)
{
	struct view_snapshot next;
	struct view_snapshot old;
	struct front_note *note;
	struct view_stats *stats;
	size_t index;
	int64_t started;
	int64_t length;
	double ratio;
	int changed;
	int painted;
	int shown;
	int deferred;
	int waiting;
	int hidden;
	int held;
	int again;
	int wake;
	int owed;
	int error;

	/* The update's time is counted from here. */
	stats = view_stats_of(front->view);
	started = wb_stats_now_us();

	/* The state now. */
	memset(&next, 0, sizeof(next));
	error = view_fill_snapshot(front->view, &next);
	if (error != 0) {
		front_snapshot_free(&next);
		return;
	}
	next.scroll_done = front->scroll_done;
	next.commits_done = front->commits_done;

	/* An animation frame waits for a present, which only a committed frame brings (or for its time, when the frame is shown already). */
	waiting = view_animation_waiting(front->view);
	if (waiting)
		front->dirty = 1;

	/* What the drawing needs to move a scroller ahead of the page changed: a frame carries it to the drawing. */
	owed = front_roll_owed(front);
	if (owed)
		front->dirty = 1;

	/*
	 * The document's height and the scroll's range of the page laid out as it is now; but while a frame waits for the
	 * present an animation frame waits for too, they stay as published: that frame's rendering update lays the page out
	 * after its callbacks, and a layout now would be made again then.  A view that is not seen lays nothing out either.
	 */
	held = 0;
	hidden = view_hidden(front->view);
	if (hidden)
		held = 1;
	else if (front->latest != NULL && waiting && !front_commit_allowed(front, &next, started))
		held = 1;
	if (held) {
		next.document_height = front->published.document_height;
		next.largest_x = front->published.largest_x;
		next.largest_y = front->published.largest_y;
		next.range_error = front->published.range_error;

		/* Counted in the pixels of the scale the published state had, they are turned to the scale now. */
		if (front->published.scale > 0.0 && next.scale > 0.0 && front->published.scale != next.scale) {
			ratio = next.scale / front->published.scale;
			next.document_height *= ratio;
			next.largest_x *= ratio;
			next.largest_y *= ratio;
		}
	} else {
		next.document_height = browser_view_document_height(front->view);
		next.range_error = browser_view_scroll_range(front->view, &next.largest_x, &next.largest_y);
	}

	/*
	 * A committed frame at the view's size, when the page changed and the drawing thread is ready for one; one the
	 * window shows already (the drawing thread drew its scene, or one that draws the same, at its scroll) is not
	 * drawn again.  An animation frame
	 * that waits then has its chance a frame's time after the last one; but the frame is drawn again for its present
	 * when no present came since the latest frame, and once in a while.
	 */
	again = waiting && (!front->present_seen || front->ticks >= FRONT_TICKS_MAX);
	painted = 0;
	shown = 0;
	deferred = 0;
	if (front->dirty || front->latest == NULL || front->latest->width != next.width || front->latest->height != next.height) {
		if (front_commit_allowed(front, &next, started)) {
			error = front_commit(front, next.width, next.height, next.scale, again ? NULL : &shown);

			/* No page yet: an empty one once the first took its time. */
			if (error == ENOENT)
				error = front_commit_empty(front, next.width, next.height, next.scale, started);
			if (error == 0)
				painted = 1;
		} else {
			deferred = 1;
		}
	}

	/* The time of the chance of the animation frame that waits, when no present comes for it. */
	if (!waiting || (painted && !shown)) {
		front->tick_us = 0;
	} else if (shown && front->tick_us == 0) {
		front->tick_us = front->chance_us + FRONT_FRAME_US;
		if (front->tick_us < started)
			front->tick_us = started;
	}

	/* Inputs that no frame took, and none will (no frame is owed), are counted as such: the page did not change for them. */
	if (!painted && !deferred) {
		portable_atomic_fetch_add(&stats->input_unpainted, front->input_pending, PORTABLE_RELAXED);
		front->input_oldest_us = 0;
		front->input_pending = 0;
	}

	/* The scroll as the layouts made for the state left it. */
	next.scroll_y = browser_view_scroll_y(front->view);
	next.scroll_held = browser_view_scroll_held(front->view);

	/* The state replaces the published one when it differs. */
	memset(&old, 0, sizeof(old));
	wb_mutex_lock(&front->lock);

	changed = !front_snapshot_same(&front->published, &next);
	if (changed) {
		front->serial++;
		next.serial = front->serial;
		old = front->published;
		front->published = next;
	}

	/* The notifications of the state now published may be told. */
	for (index = 0; index < front->notes.count; index++) {
		note = wb_vector_at(&front->notes, index);
		note->held = 0;
	}

	/* Owes the program's thread a wake when the notifications or the state are news. */
	wake = 0;
	if (!front->wake_owed && (changed || front->notes.count != 0 || front->console_dropped != 0)) {
		front->wake_owed = 1;
		wake = 1;
	}

	/* Wakes the program's thread waiting for an answer, which the news is for. */
	if (changed || front->notes.count != 0 || front->console_dropped != 0) {
		front->heard = 1;
		wb_cond_broadcast(&front->answered);
	}

	wb_mutex_unlock(&front->lock);

	/* What was replaced, or what was the same, goes. */
	if (changed)
		front_snapshot_free(&old);
	else
		front_snapshot_free(&next);

	/* The drawing side hears of a new committed frame, the program of the rest. */
	if (painted && !shown && front->options.frame_wake != NULL)
		front->options.frame_wake(front->options.frame_wake_context);
	if (wake && front->options.wake != NULL)
		front->options.wake(front->options.wake_context);

	/* The update, with the frame it committed, counted. */
	length = wb_stats_now_us() - started;
	if (length < 0)
		length = 0;
	portable_atomic_fetch_add(&stats->update_count, 1, PORTABLE_RELAXED);
	portable_atomic_fetch_add(&stats->update_us, length, PORTABLE_RELAXED);
	view_stats_raise(&stats->update_max_us, length);
}

/*
 * Publishes the view's answers alone (the page's to the fingers that went
 * down and the view's to the program's scroll gestures), on the script
 * thread, with a new number and the program's wake when they are new: the
 * program waits for them before a gesture moves, and the rest of the state
 * is published at the round's end.
 */
static void
front_publish_answers(
	struct view_front *front)
{
	struct view_snapshot answers;
	int wake;

	/* The answers now. */
	memset(&answers, 0, sizeof(answers));
	view_fill_answers(front->view, &answers);

	/* They replace the published ones when they are new. */
	wb_mutex_lock(&front->lock);
	if (answers.touch_answer_next == front->published.touch_answer_next &&
	    answers.scroll_answer_next == front->published.scroll_answer_next &&
	    answers.touch_actions_used == front->published.touch_actions_used) {
		wb_mutex_unlock(&front->lock);
		return;
	}
	memcpy(front->published.touch_answers, answers.touch_answers, sizeof(answers.touch_answers));
	front->published.touch_answer_next = answers.touch_answer_next;
	front->published.touch_actions_used = answers.touch_actions_used;
	memcpy(front->published.scroll_answers, answers.scroll_answers, sizeof(answers.scroll_answers));
	front->published.scroll_answer_next = answers.scroll_answer_next;
	front->serial++;
	front->published.serial = front->serial;

	/* The program's thread is owed a wake, and one waiting for an answer hears of it. */
	wake = 0;
	if (!front->wake_owed) {
		front->wake_owed = 1;
		wake = 1;
	}
	front->heard = 1;
	wb_cond_broadcast(&front->answered);
	wb_mutex_unlock(&front->lock);

	/* The program hears of them. */
	if (wake && front->options.wake != NULL)
		front->options.wake(front->options.wake_context);
}

/*
 * Commits the page as it is now at a size, on the script thread: its scene
 * (a new one when the page painted again), the scroll and the size, as the
 * latest committed frame; the one before goes when nobody draws from it.
 * With shown, *shown tells whether the window shows the frame already (the
 * drawing thread drew the frame before with the same picture at the same
 * size and scroll, as it draws a placement the program made): its inputs
 * then wait for no present, and a present that came stays seen.  While a
 * view transition holds the picture the page is laid out but the latest
 * stays, as one shown already.  Reports 0, or an error (no page: ENOENT;
 * the latest stays).
 */
static int
front_commit(
	struct view_front *front,
	unsigned width,
	unsigned height,
	double scale,
	int *shown)
{
	struct view_commit *commit;
	struct view_commit *old;
	struct view_stats *stats;
	struct paint_scene *scene;
	struct view_place place;
	int held;
	int same;
	int error;

	/* A view without a size has nothing to commit. */
	if (shown != NULL)
		*shown = 0;
	front->dirty = 0;
	if (width == 0 || height == 0)
		return EINVAL;

	/* The page laid out and painted as it is now, as a scene. */
	error = view_commit_scene(front->view, &scene, &place);
	if (error != 0)
		return error;

	/* The picture before stays while a view transition waits for its new state: the inputs are taken, and no present is waited for. */
	held = front_commit_held(front, place.page_serial, width, height, scale);
	if (held) {
		paint_scene_release(scene);
		stats = view_stats_of(front->view);
		portable_atomic_fetch_add(&stats->input_unpainted, front->input_pending, PORTABLE_RELAXED);
		front->input_oldest_us = 0;
		front->input_pending = 0;
		front->commit_us = wb_stats_now_us();
		if (shown != NULL)
			*shown = 1;
		return 0;
	}

	/* The frame, with the next number. */
	commit = calloc(1, sizeof(*commit));
	if (commit == NULL) {
		paint_scene_release(scene);
		return ENOMEM;
	}

	/* Numbers the frame. */
	front->commit_serial++;
	commit->refs = 1U;
	commit->scene = scene;
	commit->scroll_y = place.scroll_y;
	commit->layout_scroll = place.layout_scroll;
	commit->overscroll = place.overscroll;
	commit->document_height = place.document_height;
	commit->user_fixed = place.user_fixed;
	commit->scroll_mark = place.scroll_mark;
	commit->page_serial = place.page_serial;
	commit->roll = place.roll;
	commit->roll.number = front_roll_number(front);
	commit->roll.told = front->roll_told;
	if (place.roll_moves)
		commit->roll.id = commit->roll.number;
	commit->place_done = front->place_done;
	commit->scale = scale;
	commit->scroll_held = place.scroll_held;
	commit->width = width;
	commit->height = height;
	commit->serial = front->commit_serial;

	/* The inputs the frame shows for the first time, and the navigation it is of. */
	stats = view_stats_of(front->view);
	commit->input_us = front->input_oldest_us;
	commit->nav = portable_atomic_load(&stats->nav_count, PORTABLE_ACQUIRE);

	/* The latest; the old one goes when nobody draws from it. */
	wb_mutex_lock(&front->lock);

	/*
	 * The frame before, when the drawing thread never took it, is now never
	 * drawn: the input it showed first is shown by this frame, and waited
	 * since then.  One taken (drawn, or being drawn) counts its own input
	 * at its present.
	 */
	old = front->latest;
	if (old != NULL && old->input_us != 0 && old->serial != front->taken_serial) {
		if (commit->input_us == 0 || old->input_us < commit->input_us)
			commit->input_us = old->input_us;
	}
	same = shown != NULL && front_commit_shown(front, old, commit);
	if (same) {
		commit->input_us = 0;
		front->picture_serial = commit->serial;
	}
	front->latest = commit;

	wb_mutex_unlock(&front->lock);

	/* The front's hold on the old one ends. */
	view_commit_release(old);

	/* The frame took the inputs that waited; it is counted, and the navigation's marks look at its list.  A picture shown already changes nothing for them. */
	if (same)
		portable_atomic_fetch_add(&stats->input_unpainted, front->input_pending, PORTABLE_RELAXED);
	front->input_oldest_us = 0;
	front->input_pending = 0;
	front->commit_us = wb_stats_now_us();
	if (!same)
		front->present_seen = 0;
	portable_atomic_fetch_add(&stats->commit_count, 1, PORTABLE_RELAXED);
	view_stats_note_list(stats, &scene->list, place.scroll_y, height);
	if (front->watch != NULL)
		view_watch_commit(front->watch, commit, same);

	/* Succeeded: the drawing thread draws this one next (when the window does not show it already). */
	if (shown != NULL)
		*shown = same;
	return 0;
}

/*
 * Commits the frame of an empty page, on the script thread, while the
 * view's first page has not come (or its load was stopped): the program's
 * window is on the screen with it.  Reports 0, EAGAIN while the page may
 * still come in time, ENOENT when a page is or was shown, or ENOMEM.
 */
static int
front_commit_empty(
	struct view_front *front,
	unsigned width,
	unsigned height,
	double scale,
	int64_t now)
{
	struct view_commit *commit;
	struct view_commit *old;
	struct view_stats *stats;
	int error;

	/* Only before the first page, after its time; an empty page shown already is made again for another size or color scheme. */
	old = front->latest;
	if (old != NULL && old->nav != FRONT_EMPTY_NAV)
		return ENOENT;
	if (old == NULL && now < front->empty_us)
		return EAGAIN;

	/* The frame, of no navigation: the page's first frame is its navigation's first, which waits for no present. */
	commit = calloc(1, sizeof(*commit));
	if (commit == NULL)
		return ENOMEM;
	error = view_empty_scene(front->view, &commit->scene);
	if (error != 0) {
		free(commit);
		return error;
	}

	/* Numbers the frame, which scrolls nowhere. */
	front->commit_serial++;
	commit->refs = 1U;
	commit->place_done = front->place_done;
	commit->scale = scale;
	commit->width = width;
	commit->height = height;
	commit->serial = front->commit_serial;
	commit->nav = FRONT_EMPTY_NAV;
	commit->user_fixed = 1;

	/* The latest; the one before goes when nobody draws from it. */
	wb_mutex_lock(&front->lock);

	front->latest = commit;

	wb_mutex_unlock(&front->lock);
	view_commit_release(old);

	/* No input changed it. */
	stats = view_stats_of(front->view);
	portable_atomic_fetch_add(&stats->input_unpainted, front->input_pending, PORTABLE_RELAXED);
	front->input_oldest_us = 0;
	front->input_pending = 0;
	front->commit_us = now;
	front->present_seen = 0;

	/* Succeeded: the drawing thread draws the empty page. */
	return 0;
}

/*
 * Tells, on the script thread (which alone replaces the latest committed
 * frame), whether the latest stays in place of a new one (1): a view
 * transition holds the picture, and the latest is of the same page
 * (page_serial, the one now shown) and size.
 */
static int
front_commit_held(
	struct view_front *front,
	uint32_t page_serial,
	unsigned width,
	unsigned height,
	double scale)
{
	const struct view_commit *latest;
	int held;

	/* A transition that waits for its new state. */
	held = view_picture_held(front->view);
	if (!held)
		return 0;

	/* A picture of this size to stay with. */
	latest = front->latest;
	if (latest == NULL)
		return 0;
	if (latest->width != width || latest->height != height || latest->scale != scale)
		return 0;

	/*
	 * One of this page: a navigation that has not replaced it keeps it held, and the page before is not kept; but
	 * one that carried its view transition to this page keeps the old page's picture until the transition shows.
	 */
	if (latest->page_serial != page_serial && !view_picture_carried(front->view))
		return 0;

	/* The latest stays. */
	return 1;
}

/*
 * Tells, on the script thread with the front's lock held, whether the
 * picture the drawing thread draws or drew last is what a new committed
 * frame would draw (1): the frame before it, the one drawn, has the same
 * scene (or one that draws the same picture, when the page painted again
 * only what is covered or off the window) and size, and is drawn at the new
 * frame's scroll (a placement of the program's the view's thread has run
 * since, or the frame's own scroll that did not change).  The first frame
 * of a navigation is never one, even when it draws what the page before it
 * did.
 */
static int
front_commit_shown(
	struct view_front *front,
	const struct view_commit *old,
	const struct view_commit *commit)
{
	layout_unit next;
	int marked;

	/* The same size. */
	if (old == NULL)
		return 0;
	if (old->width != commit->width || old->height != commit->height || old->scale != commit->scale)
		return 0;

	/* The first frame of a navigation is drawn, as its present is marked. */
	if (old->nav != commit->nav)
		return 0;

	/* Drawn last (or being drawn), at the same scroll. */
	if (front->picture_serial != old->serial)
		return 0;
	if (front->picture_scroll != commit->scroll_y || front->picture_pin != commit->layout_scroll)
		return 0;

	/* The page's place over both or neither, and of a document as high. */
	marked = commit->scroll_mark == PAGE_SCROLL_MARK_SHOWN;
	if (front->picture_marked != marked)
		return 0;
	if (marked && old->document_height != commit->document_height)
		return 0;

	/* The same scene with its scroller at the same place, or one that draws the same there. */
	next = view_roll_place(&commit->roll, &front->draw);
	if (old->scene == commit->scene)
		return front->picture_roll == next;
	return paint_scene_alike(old->scene, commit->scene, commit->scroll_y, commit->layout_scroll, front->picture_roll, next, commit->width, commit->height);
}

/*
 * Reports, on the script thread, the number of the page's scroller the drawing
 * may move (0: none).  Another scroller, page or scale takes a new number, and
 * nothing queued under the old one counts any more.
 */
static uint64_t
front_roll_number(
	struct view_front *front)
{
	struct view_roll_key key;
	uint32_t gesture;

	/* What names the scroller now. */
	view_roll_now(front->view, &key, &gesture);
	if (key.page_serial == front->roll_key.page_serial &&
	    key.turn == front->roll_key.turn &&
	    key.scale == front->roll_key.scale)
		return front->roll_number;

	/* Succeeded: another one, under a new number. */
	front->roll_key = key;
	front->roll_told = 0;
	front->roll_number = 0U;
	if (key.turn != 0U) {
		front->roll_last++;
		front->roll_number = front->roll_last;
	}
	return front->roll_number;
}

/*
 * Tells, on the script thread, whether the latest committed frame no longer
 * says what the drawing needs to move the page's scroller ahead of the page.
 */
static int
front_roll_owed(
	struct view_front *front)
{
	const struct view_commit *latest;
	struct view_roll_key key;
	uint64_t number;
	uint32_t gesture;

	/* Nothing to compare with. */
	latest = front->latest;
	if (latest == NULL)
		return 0;

	/* Another scroller, or more of the queued moves run. */
	number = front_roll_number(front);
	if (latest->roll.number != number || latest->roll.told != front->roll_told)
		return 1;

	/* A gesture the frame does not name yet. */
	view_roll_now(front->view, &key, &gesture);
	if (gesture != 0U && latest->roll.gesture != gesture)
		return 1;

	/* It says it. */
	return 0;
}

/*
 * Tells, on the script thread, whether a frame owed may be committed now
 * (1) or waits for the drawing thread's next present (0): it may be when
 * there is none yet, the size changed, it is the navigation's first, the
 * drawing thread never told of a present (it does not count them), a
 * present came since the latest commit, or the latest is old enough.
 */
static int
front_commit_allowed(
	struct view_front *front,
	const struct view_snapshot *next,
	int64_t now)
{
	struct view_stats *stats;
	int64_t navigation;
	int hidden;

	/* A view that is not seen commits no frame (the frame owed stays owed until it is seen). */
	hidden = view_hidden(front->view);
	if (hidden)
		return 0;

	/* The first frame, and a frame of another size (a resize's present is not delayed). */
	if (front->latest == NULL)
		return 1;
	if (front->latest->width != next->width || front->latest->height != next->height)
		return 1;

	/* The navigation's first frame (its marks are not delayed). */
	stats = view_stats_of(front->view);
	navigation = portable_atomic_load(&stats->nav_count, PORTABLE_ACQUIRE);
	if (front->latest->nav != navigation)
		return 1;

	/* A drawing thread that does not tell of presents gets a frame at every round, as it always did. */
	if (portable_atomic_load(&front->presents, PORTABLE_ACQUIRE) == 0)
		return 1;

	/* The drawing thread presented since the latest frame, or none came for two frames. */
	if (front->present_seen)
		return 1;
	if (now - front->commit_us >= FRONT_COMMIT_WAIT_US)
		return 1;

	/* Not yet: the next present, or the end of the wait, commits it. */
	return 0;
}

/*
 * Bounds the next wait (timeout, -1 for none) by when a frame owed and waiting for a present is committed anyway, or
 * by when the empty page is shown in the place of the first one.
 */
static void
front_commit_deadline(
	struct view_front *front,
	int *timeout)
{
	const struct page *page;
	int64_t now;
	int64_t left;
	int64_t wait;
	int hidden;

	/* A view that is not seen commits no frame, so it has no deadline to wake for. */
	hidden = view_hidden(front->view);
	if (hidden)
		return;

	/* The empty page's time, while the first page has not come (looked at a frame later when it passed just now). */
	page = view_page_shown(front->view);
	if (front->latest == NULL && page == NULL) {
		left = front->empty_us - wb_stats_now_us();
		if (left < FRONT_FRAME_US)
			left = FRONT_FRAME_US;
		wait = (left + 999) / 1000;
		if (*timeout < 0 || wait < *timeout)
			*timeout = (int)wait;
		return;
	}

	/* Only a frame that waits for a present has a deadline. */
	if (!front->dirty || front->present_seen || front->latest == NULL)
		return;
	if (portable_atomic_load(&front->presents, PORTABLE_ACQUIRE) == 0)
		return;

	/* The milliseconds left of the wait, rounded up, and the sooner of it and the bound there is. */
	now = wb_stats_now_us();
	wait = (front->commit_us + FRONT_COMMIT_WAIT_US - now + 999) / 1000;
	if (wait < 0)
		wait = 0;
	if (*timeout < 0 || wait < *timeout)
		*timeout = (int)wait;
}

/* Bounds the next wait (timeout, -1 for none) by when the animation frames of a page the window shows as it is are due. */
static void
front_tick_deadline(
	struct view_front *front,
	int *timeout)
{
	int64_t wait;

	/* None waits for its time. */
	if (front->tick_us == 0)
		return;

	/* The milliseconds left, rounded up, and the sooner of it and the bound there is. */
	wait = (front->tick_us - wb_stats_now_us() + 999) / 1000;
	if (wait < 0)
		wait = 0;
	if (*timeout < 0 || wait < *timeout)
		*timeout = (int)wait;
}

/*
 * Looks, after a round on the script thread, whether the page came to rest
 * for the settle the program waits in: if so it is committed as it is now
 * and the program answered; if not, the next wait (timeout, -1 for none)
 * is bounded by when to look again.  A settle that lays the page out looks
 * once more after the commit, which may have asked for images.
 */
static void
front_settled(
	struct view_front *front,
	int *timeout)
{
	struct front_call *call;
	int done;
	int wait;
	int error;

	/* Where the page is. */
	call = front->settling;
	error = view_settle_state(front->view, call->budget, &done, &wait);

	/* At rest: the page as it is now is committed for the drawing, and looked at again when its layout asks for images. */
	if (done && error == 0) {
		(void)front_commit_now(front);
		if ((call->flags & BROWSER_SETTLE_LAYOUT) != 0U)
			error = view_settle_state(front->view, call->budget, &done, &wait);
	}

	/* Not yet: the next look. */
	if (!done) {
		if (wait >= 0 && (*timeout < 0 || wait < *timeout))
			*timeout = wait;
		return;
	}

	/* The program hears. */
	front->settling = NULL;
	front_answer(front, call, error);
}

/* Commits the page as it is now at the view's size, on the script thread; reports 0, or why not (ENOENT: no page). */
static int
front_commit_now(
	struct view_front *front)
{
	struct view_snapshot now;
	int error;

	/* The view's size, then the frame. */
	memset(&now, 0, sizeof(now));
	error = view_fill_snapshot(front->view, &now);
	if (error == 0)
		error = front_commit(front, now.width, now.height, now.scale, NULL);
	front_snapshot_free(&now);
	if (error != 0)
		return error;

	/* Succeeded: the latest committed frame is the page as it is now. */
	return 0;
}

/*
 * Queues a call of the program's thread (a settle, a dump, a frame) and
 * waits for its answer; the program's callbacks are called on this thread
 * whenever the script thread published news meanwhile, and once more with
 * the answer's.  Reports the call's error, or why it could not be queued.
 */
static int
front_call(
	struct browser_view *view,
	int kind,
	struct front_call *call)
{
	struct view_front *front;
	struct front_item item;
	int done;
	int error;

	/* The entry. */
	front = view_front_of(view);
	memset(&item, 0, sizeof(item));
	item.kind = kind;
	item.call = call;
	error = front_push(view, &item);
	if (error != 0)
		return error;

	/* The answer, the news told as it comes. */
	for (;;) {
		wb_mutex_lock(&front->lock);

		while (!call->done && !front->heard)
			wb_cond_wait(&front->answered, &front->lock);
		done = call->done;
		front->heard = 0;

		wb_mutex_unlock(&front->lock);

		/* The state and the callbacks, on this thread. */
		view_front_process(view);
		if (done)
			break;
	}

	/* The call failed on the script thread. */
	if (call->error != 0)
		return call->error;

	/* Succeeded: the call was answered. */
	return 0;
}

/* Answers a call the program's thread waits in, on the script thread; the call is the caller's again (gone) once it wakes. */
static void
front_answer(
	struct view_front *front,
	struct front_call *call,
	int error)
{
	/* The answer, under the lock the caller waits with. */
	wb_mutex_lock(&front->lock);

	call->error = error;
	call->done = 1;
	wb_cond_broadcast(&front->answered);

	wb_mutex_unlock(&front->lock);
}

/*
 * Marks, with the front's lock held, a gesture's move that the drawing draws
 * before the page runs it: when the latest frame names the gesture's scroller,
 * how far the scroller moves by it from where the drawing has it now.
 */
static void
front_roll_mark(
	struct view_front *front,
	struct front_item *item)
{
	const struct view_roll *roll;
	int64_t now;
	int64_t next;

	/* Only for the gesture of the latest frame's scroller. */
	if (front->latest == NULL)
		return;
	roll = &front->latest->roll;
	if (roll->id == 0U || item->sequence != roll->gesture)
		return;

	/* Another scroller begins its own sum. */
	if (front->draw.roll_id != roll->id) {
		front->draw.roll_id = roll->id;
		front->draw.roll_sum = 0;
	}

	/* From where it is with the moves queued, within what the person may move. */
	now = (int64_t)roll->y + (front->draw.roll_sum - roll->told);
	next = now;
	if (next < (int64_t)roll->low)
		next = roll->low;
	if (next > (int64_t)roll->high)
		next = roll->high;
	next += layout_place_from_px((float)item->dy);
	if (next < (int64_t)roll->low)
		next = roll->low;
	if (next > (int64_t)roll->high)
		next = roll->high;

	/* The move is what the drawing adds for the entry. */
	item->roll_id = roll->id;
	item->roll_moved = next - now;
}

/* Queues an entry (its strings become the mailbox's), merging it with the last one when they merge; ENOBUFS or ENOMEM frees them. */
static int
front_push(
	struct browser_view *view,
	struct front_item *item)
{
	struct view_front *front;
	struct front_item *last;
	int64_t now;
	int64_t older_pushed_us;
	int64_t older_stamp_us;
	size_t end;
	int input;
	int press;
	int merged;
	int placed;
	int error;

	/* When the entry was queued, and for an input when it was made: the clocks of the mailbox's wait and of the input's wait for its frame. */
	now = wb_stats_now_us();
	item->pushed_us = now;
	item->stamp_us = 0;
	item->made_us = now;
	input = front_input_kind(item->kind);
	if (input)
		item->stamp_us = now;

	/* Presses are bounded; releases, the focus and the commands are not. */
	front = view_front_of(view);
	press = 0;
	if ((item->kind == FRONT_BUTTON || item->kind == FRONT_KEY) && item->pressed)
		press = 1;
	if (item->kind == FRONT_TOUCH && item->number == BROWSER_TOUCH_DOWN)
		press = 1;
	if (item->kind == FRONT_COMPOSE || item->kind == FRONT_COMMIT)
		press = 1;

	/* The mailbox. */
	error = 0;
	merged = 0;
	wb_mutex_lock(&front->lock);

	last = NULL;
	if (front->items.count != 0)
		last = wb_vector_at(&front->items, front->items.count - 1U);

	/* A gesture's move of the scroller the latest frame names is drawn ahead of the page, by what the scroller may still move. */
	if (item->kind == FRONT_SCROLL_GESTURE && item->number == FRONT_GESTURE_BY)
		front_roll_mark(front, item);

	/* A notice of the wheel does not depend on where the page is scrolled: the placements at the end of the mailbox are passed over to find the notice it adds to. */
	if (item->kind == FRONT_WHEEL_NOTIFY) {
		end = front->items.count;
		while (end != 0U) {
			last = wb_vector_at(&front->items, end - 1U);
			if (last->kind != FRONT_SCROLL_TO && last->kind != FRONT_OVERSCROLL)
				break;
			last = NULL;
			end--;
		}
	}
	if (last != NULL && last->kind == item->kind) {
		if (item->kind == FRONT_MOVE || item->kind == FRONT_RESIZE || item->kind == FRONT_SCHEME || item->kind == FRONT_SCREEN) {
			/* The newer move, size, scheme or screen stands for both, with the older times (the wait of the first). */
			older_pushed_us = last->pushed_us;
			older_stamp_us = last->stamp_us;

			/* A size with no scale of its own keeps the scale of the one it stands for. */
			if (item->kind == FRONT_RESIZE && item->x == 0.0)
				item->x = last->x;

			/* A move of the pointer keeps the movements it merges, for the page's coalesced events. */
			if (item->kind == FRONT_MOVE)
				front_moves_merge(last, item);
			*last = *item;
			last->pushed_us = older_pushed_us;
			last->stamp_us = older_stamp_us;
			merged = 1;
		} else if (item->kind == FRONT_DRAG_OVER && last->number == item->number) {
			/* The newer place of the drag stands for both, with the older times. */
			older_pushed_us = last->pushed_us;
			older_stamp_us = last->stamp_us;
			*last = *item;
			last->pushed_us = older_pushed_us;
			last->stamp_us = older_stamp_us;
			merged = 1;
		} else if (item->kind == FRONT_TOUCH && item->number == BROWSER_TOUCH_MOVE && last->number == BROWSER_TOUCH_MOVE && last->sequence == item->sequence) {
			/* The newer move of the same finger stands for both, with the older times. */
			older_pushed_us = last->pushed_us;
			older_stamp_us = last->stamp_us;
			*last = *item;
			last->pushed_us = older_pushed_us;
			last->stamp_us = older_stamp_us;
			merged = 1;
		} else if (item->kind == FRONT_SCROLL_GESTURE && item->number == 1 && last->number == 1 && last->sequence == item->sequence &&
		    (item->roll_id == 0U || last->dy * item->dy >= 0.0)) {
			/* The moves of the same gesture add up (one drawn ahead does not add to a move the other way: at an end the page keeps less of each alone than of their sum). */
			if (item->roll_id != 0U && last->roll_id == item->roll_id) {
				last->roll_moved += item->roll_moved;
			} else if (item->roll_id != 0U) {
				last->roll_id = item->roll_id;
				last->roll_moved = item->roll_moved;
			}
			last->dx += item->dx;
			last->dy += item->dy;
			last->made_us = item->made_us;
			merged = 1;
		} else if ((item->kind == FRONT_WHEEL || item->kind == FRONT_WHEEL_NOTIFY) && last->modifiers == item->modifiers) {
			/* The turns add up, at the newer place. */
			last->dx += item->dx;
			last->dy += item->dy;
			last->made_us = item->made_us;
			last->x = item->x;
			last->y = item->y;
			merged = 1;
		}
	}

	/* Refuses a press that finds the queue full. */
	if (!merged && press && front->presses >= FRONT_PRESSES_MAX)
		error = ENOBUFS;
	if (!merged && error == 0)
		error = wb_vector_push(&front->items, item);
	if (!merged && error == 0 && press)
		front->presses++;

	/* An input that asks for an answer waits from now (the oldest one's moment stays). */
	if (error == 0 && front_input_demand(item) && portable_atomic_load(&front->input_wait_ns, PORTABLE_RELAXED) == 0U)
		portable_atomic_store(&front->input_wait_ns, (uint64_t)now * 1000U, PORTABLE_RELEASE);
	if (error == 0)
		wb_cond_signal(&front->changed);

	/* An entry that leaves the page is counted; the first to wait begins the wait for the page's task. */
	if (error == 0 && item->leaves) {
		if (front->leaves_sent == front->leaves_begun)
			front->leave_until_ns = wb_os_monotonic_ns() + (uint64_t)FRONT_LEAVE_WAIT_MS * 1000000U;
		front->leaves_sent++;
		wb_cond_signal(&front->leave_changed);
	}

	/* A placement is the drawing's at once: what the program placed last, and its number (the drawing thread draws it before this thread runs it). */
	placed = 0;
	if (!merged && error == 0 && item->kind == FRONT_SCROLL_TO) {
		front->draw.y_place = item->place;
		front->draw.y_place_us = now;
		front->draw.y = item->y;
		front->draw.y_scale = front->scale_queued;
		front->draw.y_held = item->held;
		placed = front->latest != NULL;
	}
	if (!merged && error == 0 && item->kind == FRONT_OVERSCROLL) {
		front->draw.over_place = item->place;
		front->draw.over = item->dy;
		placed = front->latest != NULL;
	}
	if (error == 0 && item->roll_id != 0U) {
		front->draw.roll_sum += item->roll_moved;
		front->draw.roll_place_us = now;
		placed = 1;
	}

	wb_mutex_unlock(&front->lock);

	/* An entry refused is let go. */
	if (error != 0) {
		front_item_free(item);
		return error;
	}

	/* The drawing thread draws the placement, with no lock of the front held (not before the first committed frame: a drawing then has nothing to draw). */
	if (placed && front->options.frame_wake != NULL)
		front->options.frame_wake(front->options.frame_wake_context);

	/* An input queued is counted. */
	if (input)
		portable_atomic_fetch_add(&view_stats_of(view)->input_count, 1, PORTABLE_RELAXED);

	/* Succeeded: the entry waits for the script thread. */
	return 0;
}

/*
 * Gives a move of the pointer that replaces the one before it the movements
 * of both: the list of the entry before (begun with its own movement when it
 * has none) and the newer one's; the newer entry takes the list.  A full
 * list lets its oldest movement go; without the memory the newer movement is
 * not kept.
 */
static void
front_moves_merge(
	struct front_item *last,
	struct front_item *item)
{
	struct bind_move *moves;
	size_t count;
	size_t room;

	/* Makes the room for the newer movement. */
	count = last->move_count;
	if (count >= FRONT_MOVES_MAX) {
		memmove(last->moves, last->moves + 1, (count - 1U) * sizeof(*last->moves));
		moves = last->moves;
		count--;
	} else {
		/* A list that begins holds the movement of the entry before as well. */
		room = count + 1U;
		if (count == 0U)
			room = 2U;

		/* Grows the list; the old one stays when the memory is short. */
		moves = realloc(last->moves, room * sizeof(*moves));
		if (moves != NULL) {
			last->moves = moves;

			/* Begins a new list with the movement of the entry before. */
			if (count == 0U) {
				front_move_of(&moves[0], last);
				count = 1U;
			}
		}
	}

	/* Adds the newer movement. */
	if (moves != NULL) {
		front_move_of(&moves[count], item);
		count++;
	}

	/* The newer entry takes the list. */
	item->moves = last->moves;
	item->move_count = count;
	last->moves = NULL;
	last->move_count = 0U;
}

/* Writes the movement a move of the pointer stands for: its whole pixels of the view, as the page is told them, and its time. */
static void
front_move_of(
	struct bind_move *move,
	const struct front_item *item)
{
	move->client_x = floor(item->x);
	move->client_y = floor(item->y);
	move->made_us = item->made_us;
}

/*
 * Tells whether the scroll entry at the index of the round's entries is
 * replaced by a scroll after it, with nothing but the shifts past an end
 * between (any other entry between, a click for one, sees the page where
 * the scroll put it, so the scroll is run).
 */
static int
front_scroll_superseded(
	const struct wb_vector *taken,
	size_t index)
{
	const struct front_item *item;
	size_t next;

	/* Only a scroll is replaced. */
	item = wb_vector_at(taken, index);
	if (item->kind != FRONT_SCROLL_TO)
		return 0;

	/* The entries after it: a scroll replaces it, a shift past an end is passed over, any other entry keeps it. */
	for (next = index + 1; next < taken->count; next++) {
		item = wb_vector_at(taken, next);
		if (item->kind == FRONT_SCROLL_TO)
			return 1;
		if (item->kind != FRONT_OVERSCROLL && item->kind != FRONT_WHEEL_NOTIFY)
			return 0;
	}

	/* Nothing replaces it. */
	return 0;
}

/* Tells whether an entry of the mailbox is an input of the person (the ones whose wait for a frame is measured). */
static int
front_input_kind(
	int kind)
{
	/* By the kind of the entry. */
	switch (kind) {
	case FRONT_MOVE:
	case FRONT_BUTTON:
	case FRONT_LEAVE:
	case FRONT_CANCEL_PRESS:
	case FRONT_DRAG_OVER:
	case FRONT_DRAG_LEAVE:
	case FRONT_DRAG_DROP:
	case FRONT_WHEEL:
	case FRONT_TOUCH:
	case FRONT_TOUCH_TAP:
	case FRONT_SCROLL_GESTURE:
	case FRONT_KEY:
	case FRONT_FOCUS:
	case FRONT_COMPOSE:
	case FRONT_COMMIT:
		return 1;
	default:
		break;
	}

	/* Every other entry is a command of the program. */
	return 0;
}

/*
 * Tells whether an entry of the mailbox is an input of the person that
 * asks the page for an answer (a click or touch, a finger's going down or
 * lifting, a key, a wheel turn or a scroll, a text from the input method): one that waits for the script
 * thread longer than a person bears makes the page look as if it did not
 * respond.  The pointer's move and leave and the focus ask for none.
 */
static int
front_input_demand(
	const struct front_item *item)
{
	/* By the kind of the entry. */
	switch (item->kind) {
	case FRONT_SCROLL_TO:
	case FRONT_OVERSCROLL:
	case FRONT_BUTTON:
	case FRONT_WHEEL:
	case FRONT_KEY:
	case FRONT_COMPOSE:
	case FRONT_COMMIT:
	case FRONT_TOUCH_TAP:
		return 1;
	case FRONT_SCROLL_GESTURE:
		/* A gesture's beginning and its moves ask for an answer; its end and its release do not. */
		return item->number == FRONT_GESTURE_BEGIN || item->number == FRONT_GESTURE_BEGIN_PAD || item->number == FRONT_GESTURE_BY;
	case FRONT_TOUCH:
		/* A finger's going down and its lifting ask for an answer; its moves and its being taken away do not. */
		return item->number == BROWSER_TOUCH_DOWN || item->number == BROWSER_TOUCH_UP;
	default:
		break;
	}

	/* Every other entry asks for no answer. */
	return 0;
}

/*
 * Takes the answered input at an index of the round's entries off the
 * wait: the oldest input still waiting is the next of the round's entries
 * after it, else the first of those the program queued since (the mailbox
 * is in the order of queuing), else none.
 */
static void
front_input_settle(
	struct view_front *front,
	const struct wb_vector *taken,
	size_t index)
{
	const struct front_item *item;
	uint64_t oldest_ns;
	size_t next;

	/* The entries of the round after it, then the mailbox's. */
	oldest_ns = 0;
	for (next = index + 1; next < taken->count && oldest_ns == 0; next++) {
		item = wb_vector_at(taken, next);
		if (front_input_demand(item))
			oldest_ns = (uint64_t)item->pushed_us * 1000U;
	}

	wb_mutex_lock(&front->lock);

	for (next = 0; next < front->items.count && oldest_ns == 0; next++) {
		item = wb_vector_at(&front->items, next);
		if (front_input_demand(item))
			oldest_ns = (uint64_t)item->pushed_us * 1000U;
	}
	portable_atomic_store(&front->input_wait_ns, oldest_ns, PORTABLE_RELEASE);

	wb_mutex_unlock(&front->lock);
}

/*
 * Counts a task of the script thread that ended (the agent's unit hook):
 * its length for the longest and the long ones, and for the count unless
 * it was a phase of the round (the layout, the parse), which is no unit
 * of the page's scripts.
 */
static void
front_unit_noted(
	void *context,
	int64_t length_us,
	int counted)
{
	struct view_front *front;
	struct view_stats *stats;

	/* The view's counters. */
	front = context;
	stats = view_stats_of(front->view);
	if (length_us < 0)
		length_us = 0;

	/* The count, the longest, and the ones past the threshold of a long task. */
	if (counted)
		portable_atomic_fetch_add(&stats->task_count, 1, PORTABLE_RELAXED);
	view_stats_raise(&stats->task_max_us, length_us);
	if (length_us > FRONT_LONG_TASK_US)
		portable_atomic_fetch_add(&stats->task_long, 1, PORTABLE_RELAXED);
}

/*
 * Queues an entry that leaves the page shown, from the program's thread.
 * HTML has the navigation wait for the task that runs, as a task of its own
 * does: the page may stay (an answer with no document, a file saved, a place
 * in the same document), and else its beforeunload and pagehide follow.  A
 * task that does not end in FRONT_LEAVE_WAIT_MS is stopped, so that the
 * person can leave any page.  Reports 0, or front_push's error.
 */
static int
front_leave(
	struct browser_view *view,
	struct front_item *item)
{
	struct view_front *front;
	uint32_t task;
	int error;

	/* The task that runs now, before the entry makes one. */
	front = view_front_of(view);
	task = vm_agent_task_current(&front->agent);

	/* The lines of the times of the page's loading: what is shown now no longer counts as standing still. */
	if (front->watch != NULL)
		view_watch_left(front->watch);

	/* The entry, counted. */
	item->leaves = 1;
	error = front_push(view, item);
	if (error != 0)
		return error;

	/* The thread that waits for the task, from the first time there is one; without it the task is stopped now. */
	if (task != 0U && !front->leaver_started) {
		error = wb_thread_start("browser-leave", FRONT_LEAVE_STACK, front_leaver_run, front, &front->leaver);
		if (error == 0)
			front->leaver_started = 1;
		else
			front_stop_work(front, task);
	}

	/* Succeeded: the entry is queued. */
	return 0;
}

/* Notes, on the script thread, that an entry that leaves the page begins: no task is stopped for it any more. */
static void
front_leave_begun(
	struct view_front *front)
{
	/* One fewer waits; the next has its whole time. */
	wb_mutex_lock(&front->lock);

	front->leaves_begun++;
	front->leave_until_ns = wb_os_monotonic_ns() + (uint64_t)FRONT_LEAVE_WAIT_MS * 1000000U;
	wb_cond_signal(&front->leave_changed);

	wb_mutex_unlock(&front->lock);
}

/* Ends the thread that waits for the tasks before navigations, from the program's thread. */
static void
front_leave_end(
	struct view_front *front)
{
	/* A view that never needed it. */
	if (!front->leaver_started)
		return;

	/* Its end, which it sees at once. */
	wb_mutex_lock(&front->lock);

	front->leave_ending = 1;
	wb_cond_signal(&front->leave_changed);

	wb_mutex_unlock(&front->lock);

	wb_thread_join(&front->leaver);
	front->leaver_started = 0;
}

/*
 * The leaving thread: while an entry that leaves the page waits for the
 * script thread, stops the task that runs each time the entry has waited
 * FRONT_LEAVE_WAIT_MS more.  A task is asked by its number, so one that
 * ended meanwhile, or the entry's own, is never stopped for another.
 */
static void
front_leaver_run(
	void *argument)
{
	struct view_front *front;
	uint64_t now;
	uint32_t left;
	uint32_t task;

	/* The front, whose lock is held but while a task is stopped or a wait goes on. */
	front = argument;
	wb_mutex_lock(&front->lock);

	/* Wait after wait, until the view's end. */
	while (!front->leave_ending) {
		/* Nothing waits. */
		if (front->leaves_sent == front->leaves_begun) {
			wb_cond_wait(&front->leave_changed, &front->lock);
			continue;
		}

		/* The rest of the entry's time. */
		now = wb_os_monotonic_ns();
		if (now < front->leave_until_ns) {
			left = (uint32_t)((front->leave_until_ns - now + 999999U) / 1000000U);
			(void)wb_cond_wait_for(&front->leave_changed, &front->lock, left);
			continue;
		}

		/* The time is over: the task read while the entry waits is not the entry's own.  The entry waits again. */
		front->leave_until_ns = now + (uint64_t)FRONT_LEAVE_WAIT_MS * 1000000U;
		task = vm_agent_task_current(&front->agent);

		wb_mutex_unlock(&front->lock);

		/* Stopped without the lock, which the loader's news take. */
		if (task != 0U)
			front_stop_work(front, task);

		/* The next look. */
		wb_mutex_lock(&front->lock);
	}

	wb_mutex_unlock(&front->lock);
}

/*
 * Stops the work of the page shown, from the leaving thread for a navigation
 * that has waited its time, or from the program's thread at the view's end:
 * the task of a number (0: none runs) is asked to end, and a request the
 * script thread waits for (a synchronous XMLHttpRequest, a parser's script)
 * is woken.
 */
static void
front_stop_work(
	struct view_front *front,
	uint32_t task)
{
	/* The task, if it still runs. */
	vm_agent_request_termination(&front->agent, task);

	/* The requests it waits for. */
	front_abort_waits(front);
}

/* Tells the lines of the times of the page's loading, on the program's thread, of a press that is about to be queued: what is shown stands still from now. */
static void
front_watch_pressed(
	struct browser_view *view,
	int pressed)
{
	struct view_front *front;

	/* Only a press, when the lines are asked for. */
	front = view_front_of(view);
	if (front->watch == NULL || !pressed)
		return;
	view_watch_pressed(front->watch);
}

/* Wakes the requests the script thread and the iframes' threads wait for (the loader lives as long as the view). */
static void
front_abort_waits(
	struct view_front *front)
{
	struct net_loader *loader;

	/* The loader's and the iframes' waits. */
	loader = view_loader(front->view);
	if (loader != NULL)
		net_loader_client_abort_waited(net_loader_own_client(loader));
	view_frames_abort_waited(front->frames);
}

/*
 * Adds a notification for the program (on the script thread, or a console
 * line on an iframe's thread of another agent, which wakes the program
 * itself: no round of the script thread may come to publish it); a console
 * line past the bound is only counted.  Reports 0 or ENOMEM (the
 * notification's strings and image are let go then).
 */
static int
front_note(
	struct view_front *front,
	struct front_note *note)
{
	struct front_note *queued;
	size_t index;
	int elsewhere;
	int wake;
	int error;

	/* A page committed, a load and a title wait for the state they tell of to be published. */
	note->held = 0;
	if (note->kind == FRONT_NOTE_COMMITTED ||
	    note->kind == FRONT_NOTE_LOAD ||
	    note->kind == FRONT_NOTE_TITLE)
		note->held = 1;

	/* The queue. */
	error = 0;
	wake = 0;
	elsewhere = !wb_thread_is_current(&front->thread);
	wb_mutex_lock(&front->lock);

	if (note->kind == FRONT_NOTE_CONSOLE && front->notes.count >= FRONT_NOTES_MAX) {
		front->console_dropped++;
		error = ENOBUFS;
	} else {
		error = wb_vector_push(&front->notes, note);
	}

	/* From another thread, the program is woken as a publish would, unless a notification before waits for one. */
	if (error == 0 && elsewhere && !note->held) {
		for (index = 0; index < front->notes.count; index++) {
			queued = wb_vector_at(&front->notes, index);
			if (queued->held)
				break;
		}
		if (index == front->notes.count) {
			front->heard = 1;
			wb_cond_broadcast(&front->answered);
			if (!front->wake_owed) {
				front->wake_owed = 1;
				wake = 1;
			}
		}
	}

	wb_mutex_unlock(&front->lock);
	if (wake && front->options.wake != NULL)
		front->options.wake(front->options.wake_context);

	/* A notification not queued is let go. */
	if (error != 0) {
		front_note_free(note);
		return error;
	}

	/* Succeeded: browser_view_process tells it. */
	return 0;
}

/* Lets a notification's strings and image go. */
static void
front_note_free(
	struct front_note *note)
{
	/* What it owns. */
	free(note->text);
	free(note->reason);
	free(note->authentication);
	note->authentication = NULL;
	free(note->files);
	note->files = NULL;
	free(note->clipboard);
	note->clipboard = NULL;
	free(note->open);
	note->open = NULL;
	bind_open_ticket_drop(&note->ticket);
	if (note->image != NULL) {
		browser_view_image_release(note->image);
		free(note->image);
	}

	/* Forgets what it owned. */
	note->text = NULL;
	note->reason = NULL;
	note->image = NULL;
}

/* Copies a drag from outside into one block: the record, the lists of type names and paths, the items, then the names and the bytes; NULL for no room. */
static struct browser_drop *
front_drop_copy(
	const struct browser_drop *drop)
{
	struct browser_drop *copy;
	struct browser_clipboard_item *items;
	const char **types;
	const char **files;
	char *bytes;
	size_t size;
	size_t length;
	size_t index;

	/* How much the whole takes. */
	size = sizeof(*copy) + (drop->type_count + drop->file_count) * sizeof(types[0]) + drop->count * sizeof(items[0]);
	for (index = 0; index < drop->type_count; index++)
		size += strlen(drop->types[index]) + 1U;
	for (index = 0; index < drop->count; index++)
		size += strlen(drop->items[index].type) + 1U + drop->items[index].length;
	for (index = 0; index < drop->file_count; index++)
		size += strlen(drop->files[index]) + 1U;

	/* The block. */
	copy = malloc(size);
	if (copy == NULL)
		return NULL;
	memset(copy, 0, sizeof(*copy));
	types = (const char **)(copy + 1);
	files = types + drop->type_count;
	items = (struct browser_clipboard_item *)(files + drop->file_count);
	bytes = (char *)(items + drop->count);
	copy->types = types;
	copy->type_count = drop->type_count;
	copy->files = files;
	copy->file_count = drop->file_count;
	copy->items = items;
	copy->count = drop->count;

	/* The names of the types. */
	for (index = 0; index < drop->type_count; index++) {
		length = strlen(drop->types[index]) + 1U;
		memcpy(bytes, drop->types[index], length);
		types[index] = bytes;
		bytes += length;
	}

	/* The paths of the files. */
	for (index = 0; index < drop->file_count; index++) {
		length = strlen(drop->files[index]) + 1U;
		memcpy(bytes, drop->files[index], length);
		files[index] = bytes;
		bytes += length;
	}

	/* The items, each with its name and its bytes. */
	for (index = 0; index < drop->count; index++) {
		length = strlen(drop->items[index].type) + 1U;
		memcpy(bytes, drop->items[index].type, length);
		items[index].type = bytes;
		bytes += length;
		length = drop->items[index].length;
		if (length != 0U)
			memcpy(bytes, drop->items[index].data, length);
		items[index].data = bytes;
		items[index].length = length;
		bytes += length;
	}

	/* Succeeded: the copy. */
	return copy;
}

/* Lets an entry's strings go. */
static void
front_item_free(
	struct front_item *item)
{
	/* What it owns. */
	free(item->text);
	free(item->code);
	free(item->typed);
	free(item->answer);
	item->answer = NULL;
	free(item->paths);
	item->paths = NULL;
	if (item->clipboard != NULL)
		bind_clipboard_data_release(item->clipboard);

	/* The record itself. */
	free(item->clipboard);
	item->clipboard = NULL;
	free(item->open);
	item->open = NULL;
	free(item->drop);
	item->drop = NULL;
	free(item->moves);
	item->moves = NULL;
	item->move_count = 0U;
	item->text = NULL;
	item->code = NULL;
	item->typed = NULL;
}

/* Lets a state's strings go. */
static void
front_snapshot_free(
	struct view_snapshot *snapshot)
{
	/* What it owns. */
	free(snapshot->url);
	free(snapshot->title);
	free(snapshot->context_text);
	snapshot->url = NULL;
	snapshot->title = NULL;
	snapshot->context_text = NULL;
}

/* Copies a state with strings of its own; ENOMEM leaves the copy's strings to front_snapshot_free. */
static int
front_snapshot_copy(
	const struct view_snapshot *from,
	struct view_snapshot *to)
{
	/* The numbers, then the strings. */
	*to = *from;
	to->url = NULL;
	to->title = NULL;
	to->context_text = NULL;
	if (from->url != NULL) {
		to->url = front_copy(from->url);
		if (to->url == NULL)
			return ENOMEM;
	}

	/* Copies the title. */
	if (from->title != NULL) {
		to->title = front_copy(from->title);
		if (to->title == NULL)
			return ENOMEM;
	}

	/* Copies the context text. */
	if (from->context_text != NULL) {
		to->context_text = front_copy(from->context_text);
		if (to->context_text == NULL)
			return ENOMEM;
	}

	/* Succeeded: the copy is the program's. */
	return 0;
}

/* Tells whether two states say the same (the number aside). */
static int
front_snapshot_same(
	const struct view_snapshot *left,
	const struct view_snapshot *right)
{
	size_t index;
	int order;
	int same;

	/* The strings. */
	same = front_string_same(left->url, right->url);
	if (!same)
		return 0;
	same = front_string_same(left->title, right->title);
	if (!same)
		return 0;
	same = front_string_same(left->context_text, right->context_text);
	if (!same)
		return 0;

	/* The numbers. */
	if (left->history_index != right->history_index || left->history_count != right->history_count)
		return 0;
	if (left->stopped != right->stopped)
		return 0;
	if (left->visits != right->visits)
		return 0;
	order = memcmp(&left->reach, &right->reach, sizeof(left->reach));
	if (order != 0)
		return 0;
	if (left->progress != right->progress || left->scroll_y != right->scroll_y || left->scroll_held != right->scroll_held)
		return 0;
	if (left->document_height != right->document_height || left->largest_x != right->largest_x)
		return 0;
	if (left->largest_y != right->largest_y || left->range_error != right->range_error)
		return 0;
	if (left->width != right->width || left->height != right->height || left->scale != right->scale)
		return 0;
	if (left->text_session != right->text_session || left->has_target != right->has_target)
		return 0;
	order = memcmp(left->caret, right->caret, sizeof(left->caret));
	if (order != 0)
		return 0;
	if (left->has_context != right->has_context || left->cursor != right->cursor)
		return 0;
	if (left->purpose != right->purpose || left->hints != right->hints)
		return 0;
	if (left->scroll_done != right->scroll_done)
		return 0;
	if (left->commits_done != right->commits_done)
		return 0;
	if (left->touch_actions_used != right->touch_actions_used || left->touch_answer_next != right->touch_answer_next)
		return 0;
	for (index = 0; index < VIEW_TOUCH_ANSWERS; index++) {
		if (left->touch_answers[index].contact != right->touch_answers[index].contact || left->touch_answers[index].actions != right->touch_answers[index].actions)
			return 0;
	}
	if (left->scroll_answer_next != right->scroll_answer_next)
		return 0;

	/* The same. */
	return 1;
}

/* Tells whether two strings (either may be NULL) are the same. */
static int
front_string_same(
	const char *left,
	const char *right)
{
	int differs;

	/* Both missing, or one. */
	if (left == NULL || right == NULL) {
		if (left == right)
			return 1;
		return 0;
	}

	/* The characters. */
	differs = strcmp(left, right);
	if (differs != 0)
		return 0;

	/* The same text. */
	return 1;
}

/* Copies a string (NULL is copied as an empty one). */
static char *
front_copy(
	const char *text)
{
	char *copy;

	/* NULL is empty. */
	if (text == NULL)
		text = "";

	/* The copy. */
	copy = front_copy_bytes(text, strlen(text));

	/* Succeeded or not: the copy, or NULL. */
	return copy;
}

/* Copies so many bytes of a text, ended with a NUL. */
static char *
front_copy_bytes(
	const char *text,
	size_t length)
{
	char *copy;

	/* The room. */
	copy = malloc(length + 1U);
	if (copy == NULL)
		return NULL;

	/* The bytes and the end. */
	memcpy(copy, text, length);
	copy[length] = '\0';

	/* Succeeded: the copy. */
	return copy;
}

/* The loader's wake (on its thread): the script thread has news to take. */
static void
front_ring(
	void *context)
{
	struct view_front *front;

	/* The mark, and the script thread wakes. */
	front = context;
	wb_mutex_lock(&front->lock);

	front->rung = 1;
	wb_cond_signal(&front->changed);

	wb_mutex_unlock(&front->lock);
}

/* Wakes the script thread from the window registry (context is front->frames). */
static void
front_opener_ring(
	void *context)
{
	/* Rings the page's own thread through its frames handle. */
	view_frames_ring(context, NULL);
}

/* The view's redraw (on the script thread): a new committed frame after this round, and the program's redraw once. */
static void
front_redraw(
	void *context,
	struct browser_view *view)
{
	struct view_front *front;
	struct front_note note;
	int owed;

	UNUSED_PARAMETER(view);

	/* The committed frame is owed. */
	front = context;
	front->dirty = 1;

	/* One redraw waits for the program at a time. */
	wb_mutex_lock(&front->lock);

	owed = front->redraw_noted;
	front->redraw_noted = 1;

	wb_mutex_unlock(&front->lock);

	/* The program's redraw. */
	if (owed)
		return;
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_REDRAW;
	(void)front_note(front, &note);
}

/* The view's new title (on the script thread). */
static void
front_title(
	void *context,
	struct browser_view *view,
	const char *title)
{
	struct front_note note;

	UNUSED_PARAMETER(view);

	/* The title, copied. */
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_TITLE;
	note.text = front_copy(title);
	if (note.text == NULL)
		return;
	(void)front_note(context, &note);
}

/* A page became the one shown (on the script thread). */
static void
front_committed(
	void *context,
	struct browser_view *view)
{
	struct front_note note;

	UNUSED_PARAMETER(view);

	/* The notification. */
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_COMMITTED;
	(void)front_note(context, &note);
}

/* A load's news (on the script thread). */
static void
front_load(
	void *context,
	struct browser_view *view,
	enum browser_load_state state,
	const char *url,
	int error,
	const char *reason)
{
	struct front_note note;

	UNUSED_PARAMETER(view);

	/* The news, with copies of the location and the reason. */
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_LOAD;
	note.state = (int)state;
	note.error = error;
	note.text = front_copy(url);
	note.reason = front_copy(reason);
	if (note.text == NULL || note.reason == NULL) {
		front_note_free(&note);
		return;
	}

	/* Hands the news to the front's queue. */
	(void)front_note(context, &note);
}

/* Whether to follow a link: the program's answer, asked on the script thread. */
static enum browser_policy
front_link(
	void *context,
	struct browser_view *view,
	const char *href)
{
	struct view_front *front;
	enum browser_policy policy;

	/* Without the program's callback a link is followed. */
	front = context;
	if (front->program.link == NULL)
		return BROWSER_POLICY_ALLOW;

	/* The program's answer. */
	policy = front->program.link(front->program.context, view, href);
	return policy;
}

/* A console line (on the script thread). */
static void
front_console(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	struct front_note note;

	UNUSED_PARAMETER(view);

	/* The line, copied. */
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_CONSOLE;
	note.level = level;
	note.text = front_copy_bytes(text, length);
	note.length = length;
	if (note.text == NULL)
		return;
	(void)front_note(context, &note);
}

/* A page asks for an authenticator (on the script thread): the program gets a copy of the request on its thread. */
static void
front_authenticate(
	void *context,
	struct browser_view *view,
	const struct browser_authenticator_request *request)
{
	struct front_note note;

	UNUSED_PARAMETER(view);

	/* The request, copied. */
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_AUTHENTICATE;
	note.authentication = view_authenticator_request_copy(request);
	if (note.authentication == NULL)
		return;
	(void)front_note(context, &note);
}

/* A page asks for files (on the script thread): the program gets a copy of the request on its thread. */
static void
front_choose_file(
	void *context,
	struct browser_view *view,
	const struct browser_file_request *request)
{
	struct front_note note;
	int error;

	/* The request, copied, and queued for the program's thread. */
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_FILES;
	note.files = view_file_request_copy(request);
	error = ENOMEM;
	if (note.files != NULL)
		error = front_note(context, &note);

	/* One the program never hears of is answered with nothing, so the page does not wait for it. */
	if (error != 0 && request->operation != BROWSER_FILE_CANCEL)
		(void)browser_view_files_answer(view, request->id, NULL, 0);
}

/* A reload would send a POST again, or a question of it is over (on the script thread): the program is asked on its thread. */
static int
front_resubmit(
	void *context,
	struct browser_view *view,
	uint64_t id)
{
	struct front_note note;
	int error;

	UNUSED_PARAMETER(view);

	/* Queued in order, so that a question's withdrawal follows it. */
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_RESUBMIT;
	note.id = id;
	error = front_note(context, &note);
	if (error != 0)
		return error;

	/* Succeeded: browser_view_process tells it. */
	return 0;
}

/* Gives back the number of a request's ticket to the instance it came from. */
static void
front_open_drop(
	void *context,
	uint64_t number)
{
	browser_open_drop(context, number);
}

/* Copies a request for a new window, with its strings and body, in one block (freed with free). */
static struct browser_open_request *
front_open_copy(
	const struct browser_open_request *request)
{
	struct browser_open_request *copy;
	size_t url;
	size_t name;
	size_t referrer;
	size_t origin;
	size_t method;
	size_t type;
	const char *name_text;
	const char *referrer_text;
	const char *origin_text;
	char *text;

	/* The request and its strings in one block (a NULL name, referrer or origin is ""). */
	url = strlen(request->url) + 1U;
	name_text = request->name != NULL ? request->name : "";
	referrer_text = request->referrer != NULL ? request->referrer : "";
	origin_text = request->opener_origin != NULL ? request->opener_origin : "";
	name = strlen(name_text) + 1U;
	referrer = strlen(referrer_text) + 1U;
	origin = strlen(origin_text) + 1U;
	method = request->method != NULL ? strlen(request->method) + 1U : 0U;
	type = request->content_type != NULL ? strlen(request->content_type) + 1U : 0U;
	copy = malloc(sizeof(*copy) + url + name + referrer + origin + method + type + request->body_length);
	if (copy == NULL)
		return NULL;
	memset(copy, 0, sizeof(*copy));
	text = (char *)(copy + 1);
	copy->url = memcpy(text, request->url, url);
	text += url;
	copy->name = memcpy(text, name_text, name);
	text += name;
	copy->referrer = memcpy(text, referrer_text, referrer);
	text += referrer;
	copy->opener_origin = memcpy(text, origin_text, origin);
	text += origin;
	if (method != 0U) {
		copy->method = memcpy(text, request->method, method);
		text += method;
	}
	if (type != 0U) {
		copy->content_type = memcpy(text, request->content_type, type);
		text += type;
	}
	if (request->body_length != 0U) {
		copy->body = memcpy(text, request->body, request->body_length);
		copy->body_length = request->body_length;
	}
	copy->sandbox = request->sandbox;
	copy->noopener = request->noopener;
	copy->popup = request->popup;
	copy->background = request->background;
	copy->width = request->width;
	copy->height = request->height;
	copy->window_number = request->window_number;
	return copy;
}

/* A page asks for a new window (on the script thread): the program gets a copy of the request on its thread, and it is told it was made. */
static int
front_open_window(
	void *context,
	struct browser_view *view,
	const struct browser_open_request *request)
{
	struct front_note note;
	struct browser_open_request *copy;

	/* The copy, and the notification. */
	copy = front_open_copy(request);
	if (copy == NULL)
		return ENOMEM;
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_OPEN;
	note.open = copy;

	/* The number goes back with a notification not told or not taken. */
	note.ticket.number = copy->window_number;
	note.ticket.drop = front_open_drop;
	note.ticket.context = view_instance_of(view);
	return front_note(context, &note);
}

/*
 * A page asks to enter or leave full screen (on the script thread): the program is told on its thread and answers with
 * browser_view_set_fullscreen.
 */
static int
front_fullscreen(
	void *context,
	struct browser_view *view,
	int on)
{
	struct front_note note;

	UNUSED_PARAMETER(view);

	/* The notification. */
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_FULLSCREEN;
	note.state = on;
	return front_note(context, &note);
}

/* Tab went past an end of the page (on the script thread): the program is told on its thread; the page does not wait. */
static void
front_focus_left(
	void *context,
	struct browser_view *view,
	int backward)
{
	struct front_note note;

	UNUSED_PARAMETER(view);

	/* The notification (only a lack of memory loses it: the next Tab then starts from that end of the page). */
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_FOCUS_LEFT;
	note.state = backward;
	(void)front_note(context, &note);
}

/* A page asks to close its window (on the script thread): the program is told on its thread, once until it was. */
static void
front_close_window(
	void *context,
	struct browser_view *view)
{
	struct view_front *front;
	struct front_note note;
	int owed;
	int error;

	UNUSED_PARAMETER(view);

	/* One asking waits for the program at a time. */
	front = context;
	wb_mutex_lock(&front->lock);

	owed = front->close_noted;
	front->close_noted = 1;

	wb_mutex_unlock(&front->lock);

	/* The notification. */
	if (owed)
		return;
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_CLOSE;
	error = front_note(front, &note);
	if (error == 0)
		return;

	/* One not queued for want of memory lets the next asking try. */
	wb_mutex_lock(&front->lock);

	front->close_noted = 0;

	wb_mutex_unlock(&front->lock);
}

/*
 * The pointer drags the selected text out (on the script thread): the program
 * gets a copy of the forms on its thread; the page does not wait.
 */
static void
front_drag_text(
	void *context,
	struct browser_view *view,
	const struct browser_clipboard_item *items,
	size_t count)
{
	struct browser_clipboard_request request;
	struct front_note note;

	UNUSED_PARAMETER(view);

	/* The forms, copied as a write of them would be. */
	memset(&request, 0, sizeof(request));
	request.operation = BROWSER_CLIPBOARD_WRITE;
	request.items = items;
	request.item_count = count;
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_DRAG_TEXT;
	note.clipboard = view_clipboard_request_copy(&request);

	/* A lack of memory drags nothing. */
	if (note.clipboard == NULL)
		return;
	(void)front_note(context, &note);
}

/*
 * The pointer drags an element or the selected text of the page out (on the
 * script thread): the program gets a copy of the forms on its thread, where
 * a drag it does not start is ended.  The page does not wait.
 */
static int
front_drag_start(
	void *context,
	struct browser_view *view,
	const struct browser_drag *drag)
{
	struct browser_clipboard_request request;
	struct front_note note;
	int error;

	UNUSED_PARAMETER(view);

	/* The forms, copied as a write of them would be, and the operations allowed. */
	memset(&request, 0, sizeof(request));
	request.operation = BROWSER_CLIPBOARD_WRITE;
	request.items = drag->items;
	request.item_count = drag->count;
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_DRAG_START;
	note.state = (int)drag->actions;
	note.clipboard = view_clipboard_request_copy(&request);
	if (note.clipboard == NULL)
		return ENOMEM;

	/* The picture and the point of it under the pointer; one that cannot be copied leaves the drag without. */
	if (drag->picture != NULL) {
		note.image = front_picture_copy(drag->picture);
		note.caret[0] = (float)drag->hot_x;
		note.caret[1] = (float)drag->hot_y;
	}

	/* The notification, which lets what it owns go when it cannot be queued. */
	error = front_note(context, &note);
	if (error != 0)
		return error;

	/* Succeeded: the program hears of it on its thread. */
	return 0;
}

/* Copies the picture of a drag into a block of its own, with its pixels and URL; NULL for no room. */
static struct browser_image *
front_picture_copy(
	const struct browser_image *picture)
{
	struct browser_image *copy;
	const char *url;
	size_t size;

	/* The record. */
	copy = calloc(1, sizeof(*copy));
	if (copy == NULL)
		return NULL;

	/* The pixels. */
	size = (size_t)picture->width * (size_t)picture->height * sizeof(*copy->pixels);
	copy->pixels = malloc(size);
	if (copy->pixels == NULL) {
		free(copy);
		return NULL;
	}
	memcpy(copy->pixels, picture->pixels, size);
	copy->width = picture->width;
	copy->height = picture->height;

	/* The URL. */
	url = picture->url;
	if (url == NULL)
		url = "";
	copy->url = strdup(url);
	if (copy->url == NULL) {
		browser_view_image_release(copy);
		free(copy);
		return NULL;
	}

	/* Succeeded: the caller owns the copy. */
	return copy;
}

/* The answer about a drag (on the script thread): the program is told on its thread when it changed. */
static void
front_drag_answer(
	void *context,
	struct browser_view *view,
	unsigned action)
{
	struct view_front *front;
	struct front_note note;

	UNUSED_PARAMETER(view);

	/* The same answer as the last one tells nothing. */
	front = context;
	if (front->drag_answered == action)
		return;

	/* The notification (a lack of memory is told again at the next move). */
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_DRAG_ANSWER;
	note.state = (int)action;
	if (front_note(front, &note) == 0)
		front->drag_answered = action;
}

/* A menu asked for (on the script thread): the program is told on its thread. */
static void
front_context_menu(
	void *context,
	struct browser_view *view,
	float x,
	float y,
	unsigned edits,
	const char *link)
{
	struct front_note note;

	UNUSED_PARAMETER(view);

	/* The notification, with the place of the press. */
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_CONTEXT_MENU;
	note.state = (int)edits;
	note.caret[0] = x;
	note.caret[1] = y;

	/* The link there, copied (a lack of memory shows the menu without it). */
	if (link != NULL)
		note.text = front_copy(link);

	/* A lack of memory shows no menu. */
	(void)front_note(context, &note);
}

/* The page asked larger or smaller (on the script thread): the program is told on its thread, each step in its order. */
static void
front_zoom(
	void *context,
	struct browser_view *view,
	int step)
{
	struct front_note note;

	UNUSED_PARAMETER(view);

	/* The notification (only a lack of memory loses it: the page stays as large as it was). */
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_ZOOM;
	note.state = step;
	(void)front_note(context, &note);
}

/* The person asked for the history or bookmarks (on the script thread): the program is told on its thread. */
static void
front_library_ask(
	void *context,
	struct browser_view *view,
	int what)
{
	struct front_note note;

	UNUSED_PARAMETER(view);

	/* The notification (only a lack of memory loses it: the key then asks for nothing). */
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_LIBRARY_ASK;
	note.state = what;
	(void)front_note(context, &note);
}

/* A key asked for the search (on the script thread): the program is asked on its thread, each in its order. */
static void
front_find_ask(
	void *context,
	struct browser_view *view,
	int step)
{
	struct front_note note;

	UNUSED_PARAMETER(view);

	/* The note: how far to go. */
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_FIND_ASK;
	note.state = step;
	(void)front_note(context, &note);
}

/* The search in the page found something (on the script thread): the program is told on its thread, each in its order. */
static void
front_find_told(
	void *context,
	struct browser_view *view,
	const struct browser_find *found)
{
	struct front_note note;

	UNUSED_PARAMETER(view);

	/* The notification (only a lack of memory loses it: the next report tells the program). */
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_FIND;
	note.find = *found;
	(void)front_note(context, &note);
}

/* Gives the program's answer about the clipboard, queued in an entry, to the view (on the script thread). */
static void
front_clipboard_tell(
	struct browser_view *view,
	const struct front_item *item)
{
	/* An answer without forms: a write's, or a read's error. */
	if (item->clipboard == NULL) {
		(void)browser_view_clipboard_answer(view, item->sequence, item->number, NULL, 0U);
		return;
	}

	/* A read's forms. */
	(void)browser_view_clipboard_answer(view, item->sequence, item->number, item->clipboard->items, item->clipboard->count);
}

/*
 * A page writes the clipboard, or a paste reads it (on the script thread):
 * the program gets a copy of the request on its thread.  A write takes the
 * place of the writes of the same side, the person's or the scripts', that
 * the program has not taken yet, and goes after what else waits; so the last
 * write asked for is the one that stays.
 */
static int
front_clipboard(
	void *context,
	struct browser_view *view,
	const struct browser_clipboard_request *request)
{
	const struct view_clipboard *clipboard;
	struct view_front *front;
	struct front_note note;
	int error;

	/* The request, copied. */
	front = context;
	clipboard = view_clipboard_of(view);
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_CLIPBOARD;
	note.clipboard = view_clipboard_request_copy(request);
	if (note.clipboard == NULL)
		return ENOMEM;

	/* What it takes the place of. */
	if (request->operation == BROWSER_CLIPBOARD_WRITE) {
		if (clipboard->writer == PAGE_CLIPBOARD_SCRIPT || clipboard->writer == PAGE_CLIPBOARD_PROMISE)
			note.state = 1;
		front_clipboard_supersede(front, view, note.state, clipboard->waiting);
	}
	error = front_note(front, &note);
	if (error != 0)
		return error;

	/* Succeeded: browser_view_process asks the program. */
	return 0;
}

/*
 * Takes the writes of the clipboard that wait for the program out of the
 * notifications: the scripts' (scripted) or the person's, but for the cut
 * whose answer is waited for (waiting).  Each is answered as if done, since
 * the one that replaces it would have replaced it on the clipboard.
 */
static void
front_clipboard_supersede(
	struct view_front *front,
	struct browser_view *view,
	int scripted,
	uint64_t waiting)
{
	struct front_note *note;
	struct front_note taken;
	struct front_note *next;
	size_t index;
	size_t moved;
	int found;

	/* One at a time: at most one of each side waits, but for a cut that was given up. */
	do {
		found = 0;
		wb_mutex_lock(&front->lock);

		for (index = 0; index < front->notes.count && !found; index++) {
			note = wb_vector_at(&front->notes, index);
			if (note->kind != FRONT_NOTE_CLIPBOARD || note->clipboard->operation != BROWSER_CLIPBOARD_WRITE)
				continue;
			if (note->state != scripted || note->clipboard->id == waiting)
				continue;

			/* It is taken out, and those after it move up. */
			taken = *note;
			found = 1;
			for (moved = index + 1U; moved < front->notes.count; moved++) {
				next = wb_vector_at(&front->notes, moved);
				*note = *next;
				note = next;
			}
			wb_vector_pop(&front->notes);
		}

		wb_mutex_unlock(&front->lock);

		/* Its answer goes through the mailbox, as the program's does: no promise settles inside the script that writes. */
		if (found) {
			(void)view_front_clipboard_answer(view, taken.clipboard->id, 0, NULL);
			front_note_free(&taken);
		}
	} while (found);
}

/* A timer's script failed (on the script thread); a stopped one is no failure. */
static void
front_script_error(
	void *context,
	struct browser_view *view,
	int error)
{
	struct front_note note;

	UNUSED_PARAMETER(view);

	/* A task asked to end. */
	if (error == VM_TERMINATED)
		return;

	/* The notification. */
	memset(&note, 0, sizeof(note));
	note.kind = FRONT_NOTE_SCRIPT_ERROR;
	note.error = error;
	(void)front_note(context, &note);
}

/* Tells the program one notification with its callback (on the program's thread); an image nobody takes is let go by the caller. */
static void
front_tell(
	struct view_front *front,
	struct front_note *note)
{
	const struct browser_callbacks *calls;
	struct browser_view *view;
	struct browser_drag drag;
	int error;

	/* The program's callbacks. */
	calls = &front->program;
	view = front->view;

	/* By what the notification tells. */
	switch (note->kind) {
	case FRONT_NOTE_REDRAW:
		if (calls->redraw != NULL)
			calls->redraw(calls->context, view);
		break;
	case FRONT_NOTE_TITLE:
		if (calls->title != NULL)
			calls->title(calls->context, view, note->text);
		break;
	case FRONT_NOTE_COMMITTED:
		if (calls->committed != NULL)
			calls->committed(calls->context, view);
		break;
	case FRONT_NOTE_LOAD:
		if (calls->load != NULL)
			calls->load(calls->context, view, (enum browser_load_state)note->state, note->text, note->error, note->reason);
		break;
	case FRONT_NOTE_CONSOLE:
		if (calls->console != NULL)
			calls->console(calls->context, view, note->level, note->text, note->length);
		break;
	case FRONT_NOTE_SCRIPT_ERROR:
		if (calls->script_error != NULL)
			calls->script_error(calls->context, view, note->error);
		break;
	case FRONT_NOTE_IMAGE:
		/* The image is lent for the call (the program takes its pixels by clearing them). */
		if (calls->image != NULL)
			calls->image(calls->context, view, note->error, note->image);
		break;
	case FRONT_NOTE_AUTHENTICATE:
		if (calls->authenticate != NULL)
			calls->authenticate(calls->context, view, note->authentication);
		break;
	case FRONT_NOTE_FILES:
		if (calls->choose_file != NULL)
			calls->choose_file(calls->context, view, note->files);
		break;
	case FRONT_NOTE_OPEN:
		if (calls->open_window == NULL)
			break;

		/* A program that takes the request has its number too. */
		error = calls->open_window(calls->context, view, note->open);
		if (error == 0)
			note->ticket.number = 0U;
		break;
	case FRONT_NOTE_CLOSE:
		/* An asking made from here on, the callback's included, is told anew. */
		wb_mutex_lock(&front->lock);

		front->close_noted = 0;

		wb_mutex_unlock(&front->lock);
		if (calls->close_window != NULL)
			calls->close_window(calls->context, view);
		break;
	case FRONT_NOTE_FULLSCREEN:
		if (calls->fullscreen == NULL)
			break;

		/* A program that cannot is answered for, so that the page's request ends. */
		error = calls->fullscreen(calls->context, view, note->state);
		if (error != 0 && note->state != 0)
			view_front_fullscreen(view, (int)BROWSER_FULLSCREEN_REFUSED);
		break;
	case FRONT_NOTE_RESUBMIT:
		if (calls->resubmit == NULL)
			break;

		/* A program that cannot ask is answered for, so that the console says why nothing is sent. */
		error = calls->resubmit(calls->context, view, note->id);
		if (error != 0 && note->id != 0)
			(void)front_resubmit_push(view, note->id, -1, 0);
		break;
	case FRONT_NOTE_CLIPBOARD:
		if (calls->clipboard == NULL)
			break;

		/* What it returns is the answer, unless it gave one already; a read that is over needs none. */
		error = calls->clipboard(calls->context, view, note->clipboard);
		if (error != 0 && note->clipboard->operation != BROWSER_CLIPBOARD_CANCEL)
			(void)view_front_clipboard_answer(view, note->clipboard->id, error, NULL);
		break;
	case FRONT_NOTE_FOCUS_LEFT:
		if (calls->focus_left != NULL)
			calls->focus_left(calls->context, view, note->state);
		break;
	case FRONT_NOTE_DRAG_TEXT:
		if (calls->drag_text != NULL)
			calls->drag_text(calls->context, view, note->clipboard->items, note->clipboard->item_count);
		break;
	case FRONT_NOTE_DRAG_START:
		if (calls->drag_start == NULL)
			break;
		memset(&drag, 0, sizeof(drag));
		drag.items = note->clipboard->items;
		drag.count = note->clipboard->item_count;
		drag.actions = (unsigned)note->state;
		if (note->image != NULL) {
			drag.picture = note->image;
			drag.hot_x = (int)note->caret[0];
			drag.hot_y = (int)note->caret[1];
		}
		error = calls->drag_start(calls->context, view, &drag);

		/* A drag the program did not start is over: the script thread tells the page. */
		if (error != 0)
			(void)view_front_drag_end(view, BROWSER_DRAG_NONE);
		break;
	case FRONT_NOTE_DRAG_ANSWER:
		if (calls->drag_answer != NULL)
			calls->drag_answer(calls->context, view, (unsigned)note->state);
		break;
	case FRONT_NOTE_CONTEXT_MENU:
		if (calls->context_menu != NULL)
			calls->context_menu(calls->context, view, note->caret[0], note->caret[1], (unsigned)note->state, note->text);
		break;
	case FRONT_NOTE_ZOOM:
		if (calls->zoom != NULL)
			calls->zoom(calls->context, view, note->state);
		break;
	case FRONT_NOTE_LIBRARY_ASK:
		if (calls->library_ask != NULL)
			calls->library_ask(calls->context, view, note->state);
		break;
	case FRONT_NOTE_FIND:
		if (calls->find_told != NULL)
			calls->find_told(calls->context, view, &note->find);
		break;
	case FRONT_NOTE_FIND_ASK:
		if (calls->find_ask != NULL)
			calls->find_ask(calls->context, view, note->state);
		break;
	case FRONT_NOTE_FIELD:
		if (calls->field != NULL) {
			if (note->error == 0)
				calls->field(calls->context, view, 0, note->caret);
			else
				calls->field(calls->context, view, note->error, NULL);
		}
		break;

	default:
		break;
	}
}
