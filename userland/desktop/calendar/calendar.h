/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar (WS155): Keiland's calendar.  The months one under another, a
 * week or a day, with the events of four calendars, a sidebar, a panel to
 * add an event by dragging its kind (an icon drawn in 3D, render3d.h and
 * scene.h) onto a date and to edit it, the application's one memo
 * (dragged onto a date, it is kept there as a memo), and the day chosen
 * with a small desk calendar in 3D that turns its page when the day
 * changes.  The events and memos are kept under ~/Documents/Calendar as
 * iCalendar files (store.c).
 *
 * The view (view.c) draws a frame with libkeiland's canvas and widgets and
 * knows nothing of the window, so that the host tests draw it into
 * pictures; the window (main.c) feeds it the input and the time.
 */

#ifndef CALENDAR_CALENDAR_H
#define CALENDAR_CALENDAR_H

#include "date.h"
#include "scene.h"
#include "model.h"
#include "ask.h"
#include "sheet.h"
#include "copy-page.h"
#include "copy-all.h"

#include "userland/desktop/calendar/core/event.h"
#include "userland/desktop/panes/panes.h"

#include <keiland/keiland.h>

#include <stddef.h>
#include <stdint.h>

/* Marks a parameter a function does not use. */
#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(name) ((void)(name))
#endif

/* The calendars, in the sidebar's order. */
enum cal_list {
	CAL_WORK,
	CAL_PERSONAL,
	CAL_FAMILY,
	CAL_STUDY,
	CAL_LISTS
};

/*
 * The numbers this computer's calendars may take, the four above first and
 * then those of other folders; an account's calendars are numbered from here
 * in a picture.
 */
#define CAL_LOCAL_MAX		64U

/*
 * One event or memo kept (store.c): whether it is a memo kept on a day,
 * its UID, its calendar (an event's number of this computer's), its day, whether it lasts the whole
 * day, its start and end (minutes of the day, for one with times), its
 * title, and its words: a memo's, or an event's DESCRIPTION (NULL or empty
 * for none).  A kept item's words are the store's own copy.  The store
 * alone sets the last field, the name of its file in its folder.
 */
struct cal_item {
	int memo;
	char uid[96];
	unsigned list;
	struct cal_date date;
	int all_day;
	int start;
	int end;
	char title[128];
	char *text;
	char file[256];
};

/* The longest memo, with its NUL. */
#define CAL_MEMO_MAX		1024U

/* The actions of the menu, the keys and the buttons. */
#define CAL_ACTION_TODAY	1U
#define CAL_ACTION_PREVIOUS	2U
#define CAL_ACTION_NEXT		3U
#define CAL_ACTION_MOTION	4U
#define CAL_ACTION_QUIT		5U
#define CAL_ACTION_SYNC		6U
#define CAL_ACTION_ACCOUNTS	7U	/* the view asks for Settings */
#define CAL_ACTION_MONTH	8U	/* the views, in the order of CAL_MODE_* */
#define CAL_ACTION_WEEK		9U
#define CAL_ACTION_DAY		10U
#define CAL_ACTION_NEW		11U	/* a new event of the day chosen */
#define CAL_ACTION_MORE		12U	/* the view asks for the menu of the three dots */

/* The mark beside an account's heading. */
#define CAL_ACCOUNT_CALM	0U
#define CAL_ACCOUNT_SYNCING	1U
#define CAL_ACCOUNT_OFFLINE	2U
#define CAL_ACCOUNT_MISSING	3U
#define CAL_ACCOUNT_REFUSED	4U	/* changes that could not be made */
#define CAL_ACCOUNT_TROUBLE	5U	/* the user has to do something in Settings */

/* The colors a calendar may take. */
#define CAL_PALETTE		8U

/* The most choices of the view the window has not taken yet. */
#define CAL_CHOICES_MAX		8U

/* What a drag of the memo is (a kind of event's is its index). */
#define CAL_DRAG_MEMO		4
#define CAL_DRAG_SOURCES_MAX	8U

/* The views of the middle: the months, a week, a day. */
#define CAL_MODE_MONTH		0
#define CAL_MODE_WEEK		1
#define CAL_MODE_DAY		2

/* What a text dragged over the window gets (cal_view_text_over's bits). */
#define CAL_TEXT_TAKEN		1U	/* the window takes the drag there */
#define CAL_TEXT_REDRAW		2U	/* what the frame shows of it changed */

/* The most cells remembered from a frame, and months shown. */
#define CAL_CELLS_MAX		512U
#define CAL_MONTHS		13

/* The most parts a click that chose another day draws again in its frame: the old day's cell and the card of the day chosen. */
#define CAL_REDRAW_MAX		2U

/* The colours the picture of the ground and the cards is made of (the window's ground, the cards' veils, shadow, ground and edge). */
#define CAL_GROUND_COLORS	7U

/* The resizable panes in shrink order: the right-hand panel, then the left-hand calendars sidebar. */
#define CAL_PANE_PANEL		0U
#define CAL_PANE_CALENDARS	1U

/*
 * A cell of the frame drawn: where it is, its day (the drop of a drag
 * finds it), and whether it is a day of its month's block or a column of
 * the week or the day (0 for a grey day of the month before or after).
 */
struct cal_cell {
	struct kl_rect rect;
	struct cal_date date;
	int inside;
};

/* A card of the frame drawn that may be dragged onto a date. */
struct cal_drag_source {
	struct kl_rect rect;
	int kind;
};

/* An account as the sidebar shows it; its calendars are count of cal_picture_calendars' from first on. */
struct cal_account {
	char id[33];
	char address[321];
	unsigned mark;
	unsigned refused;
	size_t first;
	size_t count;
};

/* The kinds of a choice. */
#define CAL_CHOICE_SHOWN	0U
#define CAL_CHOICE_COLOR	1U	/* value: 0xRRGGBB, -1: the calendar's own again */
#define CAL_CHOICE_QUIET	2U
#define CAL_CHOICE_NAME		3U	/* key is now "local/<name>" for the one in was */
#define CAL_CHOICE_GONE		4U	/* the folder of key was removed */

/*
 * Something chosen in the view for the window to keep: a calendar shown or
 * hidden, colored, kept quiet or renamed.
 */
struct cal_choice {
	char key[CAL_KEY_ROOM];
	char was[CAL_KEY_ROOM];
	unsigned kind;
	int shown;		/* also quiet */
	long value;
};

/* What the sidebar's name field names. */
#define CAL_NAMING_NONE		0
#define CAL_NAMING_NEW		1
#define CAL_NAMING_RENAME	2

/*
 * The sidebar's menu of a calendar, its name field and its question (side.c).
 *
 * The menu: whether it is open, the calendar's key and its number in the
 * picture, where its row stood when it opened, whether the frame drew that
 * row, whether it opened since the last frame and the item the keys are on
 * (-1: none).  A right click or a long press not looked up yet, and its
 * point.  The name field: what it names (CAL_NAMING_*), the folder renamed,
 * the field, whether the name is another's or cannot be a folder's, whether
 * the field takes the keyboard when next drawn and whether the frame drew
 * it.  The question whether a folder of this computer's is deleted, and the
 * folder.
 */
struct cal_side {
	int menu;
	char menu_key[CAL_KEY_ROOM];
	size_t menu_index;
	struct kl_rect menu_row;
	int menu_seen;
	int menu_fresh;
	int menu_at;

	int context;
	double context_x;
	double context_y;

	int naming;
	unsigned naming_list;
	struct kl_field name;
	int name_taken;
	int name_bad;
	int name_focus;
	int name_seen;

	int asking;
	unsigned asking_list;
};

/* The states of the card of a copy of a whole calendar (side.c). */
#define CAL_ALL_NONE		0
#define CAL_ALL_ASK		1	/* asked to be agreed to */
#define CAL_ALL_RUNNING		2	/* how far it is, with "Stop" */
#define CAL_ALL_END		3	/* what was copied, or why not */

/* What the window is asked to do with it (cal_view_take_all). */
#define CAL_ALL_START		1
#define CAL_ALL_STOP		2

/* The copy of a whole calendar of an account, as the view shows it. */
struct cal_all {
	int state;		/* CAL_ALL_* */
	int asked;		/* CAL_ALL_START or STOP, not taken by the window yet */
	char key[CAL_KEY_ROOM];	/* the calendar copied, its name and what it holds */
	char name[128];
	unsigned events;
	char from[9];
	char to[9];
	struct ca_all_state progress;
	struct kl_rect card;	/* where the card shows while it runs; width 0: not shown */
};

/*
 * The view's state.
 *
 * The days: today, the one chosen, the one the desk calendar shows, and
 * the first month of the scroll (six before today's).  The scroll of the
 * months, the month it is to go to at the next frame (0 for none), the
 * search field, and the calendars of this computer hidden (a bit for each
 * number).
 *
 * The motion: whether it is reduced (pages and cells change at once),
 * when the view began, a page turning
 * (when it began, from which day to which), a cell sinking after a drop
 * (when and which), and a drag of a kind of event or of the memo (its
 * kind, CAL_DRAG_MEMO for the memo, -1 for none, and whether it has moved
 * off its card).
 *
 * The memo of the application (libkeiland's text area, ws090-p022; the
 * store keeps it).
 *
 * The view of the middle (CAL_MODE_*), and an event being edited: whether
 * the editor shows (in the panel), the store's index of the item (-1 for a
 * new event), the item as it is being edited (its day, calendar, whether
 * all day; a memo is only deleted), the fields of its title, date and
 * times, the area of its details, whether the details were typed in and how
 * much of the kept words come after those shown (0: all are shown), whether
 * anything was changed, the card of the editor drawn over the months (no
 * width when there is none), and the editor's widget that takes the keyboard
 * when it is next drawn (0 for none).
 *
 * A text dragged over the window: whether one is, and where.
 *
 * The cells of the last frame, where today's cell was last logged, the notice shown at the
 * bottom until a time (empty for none), whether the window stands on glass, whether
 * the program is to end, and whether a click in the last frame changed what was drawn
 * before it, so that the whole view is drawn again (the window clears it).
 *
 * A click that chose another day in the months: the parts to draw again in the
 * same frame (the window draws them and empties the list, ws210-p014), and the
 * card of the day chosen in the last frame (none: no width).
 *
 * The picture of the ground and the cards (made once for a size, the glass,
 * the cards and the colours, and copied into each frame), and whether it is
 * made for these.
 *
 * The 3D: the desk calendar's target and picture, what the last full frame
 * had under it (its area, whether it is kept, and whether the frame being
 * drawn met the desk calendar), whether the picture shows the desk calendar
 * still with the pages it has now (drawn again as it is), its mesh, the icons of
 * the kinds of event, and the pictures of the two pages with their days
 * and the accent they were drawn in (ws179-p002).
 *
 * The accounts' calendars of the sidebar (copied; the calendars are the
 * picture's), the choices the window has not taken yet (the oldest first),
 * what the window is to do for the view (a CAL_ACTION_*, 0 for nothing),
 * the scroll of the sidebar under its places, and the line under the days'
 * names ("" for none).
 */
/* How an event repeats, as the editor offers it (KEEP: a rule the editor cannot show, left as it is). */
#define CAL_REPEAT_KEEP			(-1)
#define CAL_REPEAT_NEVER		0
#define CAL_REPEAT_DAILY		1
#define CAL_REPEAT_WEEKLY		2
#define CAL_REPEAT_MONTHLY_DAY		3
#define CAL_REPEAT_MONTHLY_WEEKDAY	4
#define CAL_REPEAT_YEARLY		5

/* When a repeat stops. */
#define CAL_ENDS_NEVER			0
#define CAL_ENDS_DATE			1
#define CAL_ENDS_COUNT			2

/* What the editor is asking before a repeating event is kept or deleted. */
#define CAL_ASK_NONE			0
#define CAL_ASK_SAVE			1
#define CAL_ASK_DELETE			2
#define CAL_ASK_LOST			3
#define CAL_ASK_TELL			4
#define CAL_ASK_ANSWER			5

/* The questions already agreed to (edit_agreed). */
#define CAL_AGREED_LOST			1U	/* what does not carry over to a new repeat */
#define CAL_AGREED_TELL			2U	/* who is told */

/* No alert, and alerts the editor cannot show, left as they are (minutes before the start otherwise). */
#define CAL_ALARM_NONE			(-2147483647 - 1)
#define CAL_ALARM_KEEP			(-2147483647)

/*
 * A repeat as the editor shows it: its kind, the weekdays of a weekly one
 * (bit 0 Sunday; 0 is the start's weekday), its interval, when it stops,
 * and whether a monthly one takes the last weekday of the month.
 */
struct cal_repeat_form {
	int kind;
	unsigned days;
	int interval;
	int ends;
	struct cal_date until;
	int count;
	int last;
};

/* The kinds of deletion that may be taken back for a while (undo.c). */
#define CAL_UNDO_NONE		0U
#define CAL_UNDO_STORE		1U	/* of a file of this computer */
#define CAL_UNDO_ACCOUNT	2U	/* of an account's event, held before it is sent */

/* The deletion offered to be taken back, and until when. */
struct cal_undo {
	unsigned kind;
	uint64_t until_us;
	struct cal_wish *wish;	/* an account's, not handed to the feed yet */
};

struct cal_view {
	struct cal_date today;
	struct cal_date selected;
	struct cal_date shown;
	struct cal_date first_month;
	struct kl_scroll scroll;
	int scroll_to;
	int scroll_glide;
	uint64_t hidden;

	int reduce_motion;
	uint64_t started_us;
	int flipping;
	uint64_t flip_us;
	struct cal_date flip_to;
	int sinking;
	uint64_t sink_us;
	struct cal_date sink_date;
	int dragging;
	int drag_moved;
	int touch_drag;
	double drag_from_x;
	double drag_from_y;
	double drag_x;
	double drag_y;
	struct cal_drag_source drag_sources[CAL_DRAG_SOURCES_MAX];
	size_t drag_source_count;

	struct kl_text_area memo;

	int mode;
	int editing;
	long edit_index;
	struct cal_item edit;
	struct kl_field edit_title;
	struct kl_field edit_start;
	struct kl_field edit_end;
	struct kl_field edit_date;
	struct kl_text_area edit_text;
	int edit_text_changed;
	size_t edit_text_rest;
	int edit_changed;
	struct kl_rect edit_card;
	uint32_t edit_focus;

	/*
	 * The event the editor opened: its number and its series or event as it
	 * was (to tell a change made elsewhere), whether it repeats, whether its
	 * days and times are only shown (and the minutes shown then), and what
	 * the editor is asking.
	 */
	int64_t edit_number;
	struct ce_group *edit_group;
	int edit_foreign;		/* an account's event: no item of the store's */

	/*
	 * The account's calendar it is in or goes to ("<account>/<stream>", ""
	 * a local one) and its name, the key of an account's event, what may be
	 * done with it (CE_CAN_*), whether its calendar can be written and
	 * whether an alert may only be before the start.
	 */
	char edit_calendar[CAL_KEY_ROOM];
	char edit_calendar_name[128];
	char *edit_key;
	char *edit_etag;
	unsigned edit_may;
	int edit_can_write;
	int edit_alarm_before;

	/* The wish for the feed not taken yet, and what the answer waited for is of. */
	struct cal_wish *edit_wish;
	int edit_waits;
	unsigned edit_wish_kind;
	struct cal_date edit_wish_date;

	/*
	 * What the user agreed to before an account's event is changed: the
	 * questions answered, whether others are to be told, and the question
	 * asked now.  Back to the fields, they are asked again.
	 */
	unsigned edit_agreed;
	int edit_tell;
	struct cal_tell edit_question;

	/* The formatted details were touched, and the web page of the event was asked for. */
	int edit_notes_touched;
	int edit_link_asked;

	/* The account's turn pressed in the months, for the window to open. */
	int open_asked;
	size_t open_item;
	char open_name[20];
	unsigned open_marks;

	/*
	 * The editor's other fields: the end's day, the place, a repeat's
	 * numbers, and what the title and the place held when filled.
	 */
	struct kl_field edit_end_date;
	struct kl_field edit_place;
	struct kl_field edit_interval;
	struct kl_field edit_until;
	struct kl_field edit_times;
	char edit_title_was[KL_FIELD_MAX];
	char edit_place_was[KL_FIELD_MAX];

	/*
	 * The turn opened as it was (its values and name), the day its series'
	 * rule counts from, the start the end last followed, and the end's
	 * day as filled.
	 */
	struct ce_event *edit_values;
	char edit_name[20];
	struct cal_date edit_anchor;
	struct cal_date edit_seen_date;
	int edit_seen_minute;
	struct cal_date edit_end_day;

	/* The alert and the repeat chosen, as they were, and words for a repeat left as it is. */
	int edit_alarm;
	int edit_alarm_was;
	int edit_alarm_chosen;
	struct cal_repeat_form edit_repeat;
	struct cal_repeat_form edit_repeat_was;
	char edit_words[48];

	/* The editor's page, its scroll and its content's height, and the widget it last brought into view. */
	int edit_page;
	int edit_top;
	int edit_content;
	uint32_t edit_shown;
	struct kl_scroll edit_scroll;
	int edit_repeats;
	int edit_fixed;
	int edit_first;
	int edit_last;
	int edit_confirm;

	/*
	 * The reaches offered for it (bit 1 one, 2 this and later, 3 all),
	 * the reach chosen, and the changed and removed turns it would lose.
	 */
	unsigned edit_offer;
	unsigned edit_reach;
	unsigned edit_lost_changed;
	unsigned edit_lost_gone;

	/* The answer chosen or sent, and the room the meeting's part took when last drawn. */
	unsigned edit_answer;
	int edit_meeting_room;

	int text_over;
	double text_x;
	double text_y;

	struct cal_cell cells[CAL_CELLS_MAX];
	size_t cell_count;
	int today_x;
	int today_y;
	char notice[256];
	uint64_t notice_until;

	/*
	 * A deletion that may be taken back (undo.c); the accounts' deletions
	 * let go but not handed to the feed, oldest first; the one at the feed,
	 * whose event stays hidden until the answer; and a count of the changes
	 * of what is hidden.
	 */
	struct cal_undo undo;
	struct cal_wish *undo_sends;
	int held_out;
	char held_out_calendar[CAL_KEY_ROOM];
	char *held_out_key;
	unsigned held_revision;

	int glass;
	int quit;
	int again;

	struct kl_rect redraw[CAL_REDRAW_MAX];
	size_t redraw_count;
	struct kl_rect day_card;

	struct kl_image ground;
	int ground_valid;
	int ground_glass;
	unsigned ground_scale;
	struct kl_rect ground_cards[3];
	kl_color ground_colors[CAL_GROUND_COLORS];

	/* The resizable side panes (panel on the right, calendars on the left). */
	struct pn_panes panes;

	struct cal_account *accounts;
	size_t account_count;
	struct cal_choice choices[CAL_CHOICES_MAX];
	size_t choice_count;
	unsigned ask;
	struct kl_rect more;	/* the three dots of the bar */

	/* The changes that could not be made (sheet.c). */
	struct cal_sheet sheet;

	/* The copy of one event being made (copy-page.c). */
	struct cal_copying copying;

	/* The copy of a whole calendar (side.c; main.c runs it). */
	struct cal_all all;

	/* The sidebar's scroll, menu and name field, and this computer's calendars kept quiet (a bit for each number). */
	struct kl_scroll side_scroll;
	struct cal_side side;
	uint64_t quiet;
	char range_note[256];

	struct r3_target target;
	struct kl_image picture;
	struct kl_image under;
	struct kl_rect desk_area;
	int desk_valid;
	int desk_seen;
	int picture_still;
	struct sc_mesh *mesh;
	struct kl_image icons[SC_ICONS];
	struct kl_image pages[SC_TEXTURES];
	struct cal_date page_dates[SC_TEXTURES];
	kl_color page_accents[SC_TEXTURES];
};

/*
 * The events and memos kept (store.c).  cal_store_open reads everything at
 * once; cal_store_begin reads nothing, and cal_store_read (safe on another
 * thread) then cal_store_adopt read and put it in place.  A group belongs to
 * the store; a number names an item across readings.  The revision changes
 * whenever what is kept may have changed; cal_store_scan summarizes the files
 * of a root (safe on another thread) to compare with cal_store_stamp.
 */
struct cal_data;

int cal_store_open(const char *root);
int cal_store_begin(const char *root);
struct cal_data *cal_store_read(const char *root);
void cal_data_free(struct cal_data *data);
int cal_store_adopt(struct cal_data *data);
int cal_store_stale(void);
uint64_t cal_store_revision(void);
uint64_t cal_store_stamp(void);
uint64_t cal_store_scan(const char *root);
const struct cal_data *cal_store_data(void);
size_t cal_data_count(const struct cal_data *data);
const struct cal_item *cal_data_item(const struct cal_data *data, size_t index);
const struct ce_group *cal_data_group(const struct cal_data *data, size_t index);
const struct ce_group *cal_store_group(long index);
int64_t cal_store_number(long index);
long cal_store_index(int64_t number);
int cal_store_put(long index, unsigned list, const struct ce_group *after, long *kept);
void cal_store_close(void);
const struct cal_item *cal_items(size_t *count);
int cal_store_save_event(long index, const struct cal_item *item, long *kept);
int cal_store_keep(long index);						/* before a removal that writes the file anew */
int cal_store_delete(long index);
int cal_store_delete_turns(long index, const struct ce_group *left);		/* turns written out: left is the series after */
int cal_store_can_undo(void);							/* 1: the removal before can be put back */
int cal_store_undo(void);							/* puts it back; ESTALE: the file was changed since */
void cal_store_undo_forget(void);
int cal_store_folder(unsigned list, char *path, size_t size);			/* of one of this computer's calendars */
int cal_store_copy_source(long index, char **text, int *foreign);		/* the file's text, the caller's; NULL when it holds more */
void cal_store_touched(void);							/* a file was written beside the store */
void cal_store_uid(char *uid, size_t size);
int cal_store_part(long index, const struct ce_group *kept, const struct ce_group *made, long *new_index);
int cal_store_add_memo(const struct cal_date *date, const char *text);
const char *cal_store_memo(void);
int cal_store_set_memo(const char *text);
int cal_store_make(const char *name, unsigned *list);				/* EEXIST, EINVAL, ENOSPC: no number is left */
int cal_store_rename(unsigned list, const char *name, unsigned *now);		/* EPERM for the four */
int cal_store_remove(unsigned list, size_t *left);				/* left: files that stayed */
int cal_store_remove_empty(unsigned list);					/* only the folder, when nothing is in it */
int cal_store_room(void);							/* 1: another calendar of its own may be made */
const char *cal_list_name(unsigned list);
const char *cal_list_log(unsigned list);	/* the name of one of the four; a folder's name is the user's, so "other" */
kl_color cal_list_color(unsigned list);
kl_color cal_palette_color(unsigned at);	/* the colors a calendar may take, CAL_PALETTE of them */
int cal_list_count(void);			/* one past the highest number given */
int cal_list_there(unsigned list);		/* 1: its folder was there at the last reading (the four always) */
size_t cal_lists_sorted(unsigned lists[CAL_LOCAL_MAX]);	/* those there, in the order shown */
uint64_t cal_data_there(const struct cal_data *data);	/* a bit for each number whose folder was read */

struct cal_opened;
struct cal_wish;

/* The view (view.c). */
int cal_view_init(struct cal_view *view, const struct cal_date *today, uint64_t now_us);
void cal_view_release(struct cal_view *view);
void cal_view_action(struct cal_view *view, unsigned action, uint64_t now_us);
void cal_view_language(struct cal_view *view);
void cal_view_show(struct cal_view *view, const struct cal_date *date, uint64_t now_us);
void cal_view_key(struct cal_view *view, uint32_t key, unsigned modifiers, uint64_t now_us);
void cal_view_draw(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height, uint64_t now_us);
size_t cal_view_panels(const struct cal_view *view, int width, int height, struct kl_glass_panel *panels, size_t capacity);
int cal_view_wait(const struct cal_view *view, uint64_t now_us);
int cal_view_animating(const struct cal_view *view);
int cal_view_desk_only(const struct cal_view *view);
int cal_view_cell_at(const struct cal_view *view, double x, double y, struct kl_rect *rect);
int cal_view_drag_begin(struct cal_view *view, double x, double y);
int cal_view_drag_move(struct cal_view *view, double x, double y);
int cal_view_drag_end(struct cal_view *view, double x, double y, uint64_t now_us, int cancel);
void cal_view_draw_desk(struct cal_view *view, const struct kl_style *style, uint64_t now_us);
unsigned cal_view_text_over(struct cal_view *view, double x, double y);
void cal_view_text_leave(struct cal_view *view);
int cal_view_text_drop(struct cal_view *view, const char *text, size_t length, const struct cal_date *today, int day_first, uint64_t now_us);
void cal_view_text_failed(struct cal_view *view, uint64_t now_us);
int cal_view_accounts(struct cal_view *view, const struct cal_account *accounts, size_t count);	/* copied; ENOMEM */
void cal_view_hide(struct cal_view *view, unsigned list, int hidden);			/* a local calendar, as kept */
int cal_view_take_choice(struct cal_view *view, struct cal_choice *choice);			/* 1: one taken */
void cal_view_choose(struct cal_view *view, const char *key, int shown);		/* leaves a choice for the window */
void cal_view_keep(struct cal_view *view, unsigned kind, const char *key, const char *was, int shown, long value);
void cal_view_quiet(struct cal_view *view, const char *key, int quiet);		/* as kept */
void cal_view_context(struct cal_view *view, double x, double y);			/* a right click or a long press */
int cal_view_popup(const struct cal_view *view);					/* 1: a menu or a question is over the window */
void cal_view_range_note(struct cal_view *view, const char *note);				/* the line under the heading; "": none */
int cal_view_take_open(struct cal_view *view, size_t *item);				/* 1: an account's turn was pressed, its number in the snapshot */
void cal_view_open(struct cal_view *view, const struct cal_opened *opened, uint64_t now_us);	/* opens the editor on the turn pressed */
int cal_view_take_wish(struct cal_view *view, struct cal_wish **wish);			/* 1: one to hand to the feed, the caller's */
void cal_view_wish_done(struct cal_view *view, int error, int half, uint64_t now_us);	/* the feed's answer to it */
int cal_view_take_all(struct cal_view *view, char *key, size_t size);		/* CAL_ALL_START of key or CAL_ALL_STOP; 0: nothing */
void cal_view_all(struct cal_view *view, const struct ca_all_state *state);	/* how far the copy of a calendar is, or its end */
int cal_view_take_link(struct cal_view *view, char *link, size_t room);			/* 1: a web page for the browser to open */

/* The log for the tests (main.c, and the host tests' own). */
void cal_log(const char *format, ...);

#endif
