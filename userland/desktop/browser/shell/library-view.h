/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the library's window shows (library-view.c, library-side.c): on the
 * left a panel that chooses the history, the bookmarks or one of their
 * folders, and on the right a search field with what is chosen below it: the
 * pages visited under a heading for each day (with "Clear History..." beside
 * the search, and the card that asks which time to clear), or what a folder
 * of bookmarks holds (with "New Folder" beside the search, the sheets that
 * edit, add and move, and the question before a folder with bookmarks goes).  It draws one frame into a canvas and says what the
 * person chose.  It knows no window, no thread and no file, so that a host test
 * draws it into pictures.
 */

#ifndef KEILAND_BROWSER_SHELL_LIBRARY_VIEW_H
#define KEILAND_BROWSER_SHELL_LIBRARY_VIEW_H

#include "shell/bookmark.h"
#include "shell/history.h"
#include "shell/library-rows.h"
#include "userland/desktop/panes/panes.h"

#include <keiland/keiland.h>

#include <stddef.h>
#include <stdint.h>

/* The items of the rows' menu, which are its actions' numbers. */
#define LIBRARY_MENU_OPEN		1U
#define LIBRARY_MENU_OPEN_BEHIND	2U
#define LIBRARY_MENU_COPY		3U
#define LIBRARY_MENU_REMOVE		4U
#define LIBRARY_MENU_REMOVE_SITE	5U
#define LIBRARY_MENU_EDIT		6U
#define LIBRARY_MENU_MOVE		7U
#define LIBRARY_MENU_DELETE		8U
#define LIBRARY_MENU_FOLDER_RENAME	9U
#define LIBRARY_MENU_FOLDER_DELETE	10U
#define LIBRARY_MENU_FOLDER_NEW		11U
#define LIBRARY_MENU_IMPORT		12U
#define LIBRARY_MENU_EXPORT		13U

/* The room inside a panel, and the space between its parts. */
#define LIBRARY_PADDING			12
#define LIBRARY_GAP			8

/* The widgets' numbers of the right panel (library-view.c, library-sheet.c). */
#define LIBRARY_ID_SEARCH		1U
#define LIBRARY_ID_LIST			2U
#define LIBRARY_ID_CLEAR_OPEN		3U
#define LIBRARY_ID_SPAN			4U
#define LIBRARY_ID_CLEAR		5U
#define LIBRARY_ID_CANCEL		6U
#define LIBRARY_ID_PLACE		7U
#define LIBRARY_ID_NAME			8U
#define LIBRARY_ID_ADDRESS		9U
#define LIBRARY_ID_SAVE			10U
#define LIBRARY_ID_NEW_FOLDER		11U
#define LIBRARY_ID_MOVE_LIST		12U
#define LIBRARY_ID_MOVE			13U
#define LIBRARY_ID_DIALOG		14U
#define LIBRARY_ID_MORE			15U

/* The most glass panels the window lists. */
#define LIBRARY_PANELS			2U

/* The first of the left panel's widgets' numbers (library-side.c), and of the gap's (panes). */
#define LIBRARY_ID_SIDE			20U
#define LIBRARY_ID_SIDE_SCROLL		21U
#define LIBRARY_ID_PANES		30U

/* The most rows the rows' menu has. */
#define LIBRARY_MENU_ROWS		7U

/* The room of a host, and of the menu's words that name one. */
#define LIBRARY_HOST_MAX	512U
#define LIBRARY_LABEL_MAX	640U

/* Where the view is when it shows the history; the root of the bookmarks is 0, a folder its id. */
#define LIBRARY_PLACE_HISTORY	(-1)

/* How far back the card clears. */
enum library_span {
	LIBRARY_SPAN_HOUR,		/* the last hour */
	LIBRARY_SPAN_TODAY,		/* since the day began */
	LIBRARY_SPAN_WEEK,		/* the last 7 days */
	LIBRARY_SPAN_ALL		/* everything */
};

/* The number of them. */
#define LIBRARY_SPANS			4

/* What stands in the right panel in place of the search and the list (library-sheet.c). */
enum library_sheet {
	LIBRARY_SHEET_NONE,
	LIBRARY_SHEET_CLEAR,		/* how far back to clear the history */
	LIBRARY_SHEET_EDIT,		/* a bookmark's name and URL, or a folder's name */
	LIBRARY_SHEET_FOLDER,		/* a new folder's name */
	LIBRARY_SHEET_MOVE,		/* the folder an item goes to */
	LIBRARY_SHEET_DELETE		/* whether a folder with bookmarks in it goes */
};

/* What the person chose in a frame. */
enum library_act_kind {
	LIBRARY_ACT_NONE,
	LIBRARY_ACT_OPEN,		/* the page in the tab in front */
	LIBRARY_ACT_OPEN_BEHIND,	/* the page in a new tab behind */
	LIBRARY_ACT_COPY,		/* the page's URL to the clipboard */
	LIBRARY_ACT_ERASE,		/* visits taken out of the history */
	LIBRARY_ACT_MENU,		/* the rows' menu, at a point of the window */
	LIBRARY_ACT_CHANGE,		/* a change of the bookmarks, answered by library_view_answer */
	LIBRARY_ACT_IMPORT,		/* a file of bookmarks to choose and read */
	LIBRARY_ACT_EXPORT		/* a file to choose and write the bookmarks to */
};

/* One frame's choice and what it needs; the view fills it and the window carries it out. */
struct library_act {
	enum library_act_kind kind;
	const char *url;		/* the view's, until its next change */
	struct history_erase erase;	/* what to take out; its words are the view's */
	struct bookmark_change change;	/* what to change; its words are the view's */
	int x;				/* where the menu goes, in the window's units */
	int y;
};

/* What the window shows, kept from one frame to the next. */
struct library_view {
	struct history_list visits;
	struct library_rows rows;
	struct kl_list list;
	struct kl_field search;
	int loading;			/* the history is being read (the owner sets it) */
	int error;			/* why it could not be read, or 0 */
	int64_t now_ms;			/* the day the headings are told from */
	int control;			/* Control is held (the owner sets it) */
	int moving;			/* something still moves: draw again */
	int redraw;			/* the frame drawn is already behind: draw again */
	uint32_t focus_wanted;		/* the widget to give the keyboard at the next frame, or 0 */
	int to_list;			/* the next frame moves the keyboard to the first page */
	int typing;			/* the search field has the keyboard */
	enum library_act_kind opening;	/* what a key asked, for the next frame */
	int busy;			/* a removal runs, or the reading after it: no other starts */
	int reading_after;		/* the removal is done; the visits taken next are read after it */
	long erased_row;		/* the row the removal was asked on */
	char message[256];		/* why the last removal failed, under the search ("" for none) */
	char erase_host[LIBRARY_HOST_MAX];
	char menu_label[LIBRARY_LABEL_MAX];
	int sheet;			/* what shows in place of the list (enum library_sheet) */
	uint32_t target;		/* the item the sheet edits, moves or removes, or the folder a new one goes in */
	int target_folder;		/* the item edited is a folder */
	struct kl_field name;		/* the sheet's name, and the address of a bookmark */
	struct kl_text_area address;
	char change_title[KL_FIELD_MAX];	/* the words of the change asked */
	char *change_url;
	int changing;			/* a change of the bookmarks waits for its answer */
	int sheet_sent;			/* the sheet shown asked for it */
	int on_list;			/* the list has the keyboard */
	struct kl_list move_list;	/* the folders of the sheet that moves */
	struct bookmark_change wanted;	/* a change a key or a menu asked, for the next frame */
	long removed_row;		/* the row chosen again after a change takes its item out, or -1 */
	int menu_side;			/* the menu asked is a folder's of the left panel */
	uint32_t side_menu;		/* which (0 the root) */
	int span;			/* what it clears (enum library_span) */
	int on_clear;			/* "Clear History..." has the keyboard */
	int menu_wanted;		/* a menu was asked at a point, for the next frame */
	int menu_x;
	int menu_y;
	int menu_more;			/* the menu asked is the button's beside the search */
	int choosing;			/* a file is being chosen, read or written (the owner sets it) */
	char notice[256];		/* what a reading of a file did, under the search ("" for none) */

	/* The bookmarks, the program's (NULL while not read), and why they could not be read, or 0. */
	const struct bookmark_list *bookmarks;
	int bookmarks_error;

	/* LIBRARY_PLACE_HISTORY, or the folder shown, and the items of it shown (indices into the bookmarks). */
	int place;
	size_t *shown;
	size_t shown_count;

	/* The folders in the order of the left panel, with their depth (the root's children 1). */
	size_t *folders;
	uint8_t *folder_depths;
	size_t folder_count;

	uint32_t chosen_id;		/* the bookmark selected at the last frame, or 0 */
	uint64_t frame_us;		/* the time of the last frame */
	struct pn_panes panes;		/* the left panel's width */
	struct kl_scroll side_scroll;
	int compact;			/* the window is too narrow for the left panel */
};

/* Sets up a view with no visits, the keyboard going to the search.  Returns 0 or an errno value. */
int library_view_init(struct library_view *view);

/* Frees what the view holds. */
void library_view_release(struct library_view *view);

/*
 * Takes the visits of a load (and the moment it is, and why it failed, or 0),
 * which the view keeps and the caller's struct is set to zero.  The search,
 * the scroll and the selected page are kept.
 */
void library_view_take(struct library_view *view, struct history_list *visits, int error, int64_t now_ms);

/*
 * Takes the bookmarks (the caller's, which the view does not change; NULL
 * while they are not read), showing the root when the folder shown is gone.
 * The caller sets bookmarks_error first.
 */
void library_view_bookmarks(struct library_view *view, const struct bookmark_list *bookmarks);

/* Shows the history (LIBRARY_PLACE_HISTORY), the root (0) or a folder of bookmarks, with no words searched. */
void library_view_go(struct library_view *view, int place);

/* The URL of the page of a row, or NULL (a heading, a folder or no row). */
const char *library_view_row_url(const struct library_view *view, long row);

/*
 * Draws one frame of the window (its own kl_ui frame) and says in *act what
 * the person chose in it.
 */
void library_view_draw(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height, uint64_t now_us, struct library_act *act);

/* A key or a long press no widget took (kl_ui_take): returns 1 when the view used it. */
int library_view_key(struct library_view *view, const struct kl_event *event);

/* The row under a point of a window of width by height units, or -1. */
long library_view_row_at(const struct library_view *view, const struct kl_style *style, int width, int height, int x, int y);

/*
 * The removal asked (LIBRARY_ACT_ERASE) is over, with an errno value when it
 * failed.  After a success the owner reads the history again; the visits
 * taken then select the row at the removed one's place.
 */
void library_view_erased(struct library_view *view, int error);

/* The person does something new: the last failure's word goes. */
void library_view_quiet(struct library_view *view);

/*
 * The change asked (LIBRARY_ACT_CHANGE) is over, with an errno value when it
 * failed, and the id of what it added, or 0.  The new bookmarks have been taken
 * before this.  After a success the sheet goes; a failure keeps it with why.
 */
void library_view_answer(struct library_view *view, int error, uint32_t id);

/*
 * A reading of a file of bookmarks is over (the new bookmarks have been taken
 * before this): a success says how many pages came in, a failure why.
 */
void library_view_imported(struct library_view *view, enum bookmark_import outcome, size_t imported);

/* A writing of the bookmarks to a file is over, with an errno value when it failed. */
void library_view_exported(struct library_view *view, int error);

/* Asks for the rows' menu at a point of the window (the right button); the next frame chooses the row under it. */
void library_view_context(struct library_view *view, int x, int y);

/*
 * Writes the rows of the menu of the row chosen into rows (capacity at least
 * LIBRARY_MENU_ROWS): their labels in the desktop's language, their actions
 * the LIBRARY_MENU_* items.  Returns how many, or 0 with no row chosen.  The
 * labels are good until the next call for the view.
 */
size_t library_view_menu_rows(struct library_view *view, struct kl_menu_entry *rows, size_t capacity);

/* What the rows' menu chose (LIBRARY_MENU_*), done as a frame's act is. */
void library_view_menu(struct library_view *view, unsigned item, struct library_act *act);

/* The host of the row chosen, for the menu's words; its length, or 0 for none. */
size_t library_view_site(const struct library_view *view, const char **host);

/*
 * Lists the window's glass panels for a window of width by height units, in
 * units.  Returns how many were written (LIBRARY_PANELS at most).
 */
size_t library_view_panels(const struct library_view *view, int width, int height, struct kl_glass_panel *panels, size_t capacity);

/*
 * The left panel (library-side.c), for library-view.c: builds the folders'
 * order when the bookmarks change, returning 0 or ENOMEM, and draws the panel.
 */
int library_side_build(struct library_view *view);
int library_side_row_at(const struct library_view *view, const struct kl_style *style, const struct kl_rect *panel, int x, int y, uint32_t *folder);
void library_side_draw(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *panel);

/*
 * The sheets (library-sheet.c), for library-view.c: draws the one shown, shows
 * the card that clears the history, the one that edits an item, the one that
 * adds a folder to a folder, the one that moves an item or the question before
 * a folder goes, and takes the sheet away.
 */
void library_sheet_draw(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *panel, struct library_act *act);
void library_sheet_clear(struct library_view *view);
void library_sheet_edit(struct library_view *view, uint32_t id);
void library_sheet_folder(struct library_view *view, uint32_t parent);
void library_sheet_move(struct library_view *view, uint32_t id);
void library_sheet_delete(struct library_view *view, uint32_t id);
void library_sheet_dialog(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, struct library_act *act);
void library_sheet_close(struct library_view *view);

/* A removal of the history starts from a row (library-view.c). */
void library_view_erasing(struct library_view *view, long index);

#endif
