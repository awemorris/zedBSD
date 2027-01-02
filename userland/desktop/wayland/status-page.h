/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the pages of the system indicator's popup and its frame agree on:
 * the pages and their places that take a press, what a page does for the
 * frame (struct kwl_status_page_ops), what a page asks of the frame
 * (status-panel.c, drawn by status-frame.c), and the parts the pages are
 * drawn with (status-draw.c).
 */

#ifndef KWL_STATUS_PAGE_H
#define KWL_STATUS_PAGE_H

#include "draw-list.h"
#include "kwl.h"
#include "status-rules.h"

/* The pages: the three top ones in their order, then those under them. */
enum kwl_status_page {
	KWL_STATUS_CONTROLS,
	KWL_STATUS_NEWS,
	KWL_STATUS_MORE,
	KWL_STATUS_WIFI,
	KWL_STATUS_BLUETOOTH,
	KWL_STATUS_SOUND,
	KWL_STATUS_DISPLAY,
	KWL_STATUS_POWER,
	KWL_STATUS_CLOUD,
	KWL_STATUS_NOTIFICATIONS,
	KWL_STATUS_PAGES
};

#define KWL_STATUS_TOP_PAGES	3U

/* The most places of one pane that take a press. */
#define KWL_STATUS_ITEMS	224U

/*
 * A place dragged from its press on (a slider), one the Enter key does not
 * press, and one whose wheel goes to the page's wheel (over the other places
 * the pane scrolls).
 */
#define KWL_STATUS_ITEM_SLIDER	0x1U
#define KWL_STATUS_ITEM_DANGER	0x2U
#define KWL_STATUS_ITEM_WHEEL	0x4U

/*
 * One place of a pane that takes a press: what the page does (its own
 * number, never 0) and to which of its things, the name the log gives it
 * (a fixed word; never a network's, a device's or a file's name), its
 * place from the pane's contents' origin, and its corners.
 */
struct kwl_status_item {
	unsigned action;
	unsigned index;
	unsigned flags;
	const char *name;
	struct kwl_status_rect rect;
	int32_t radius;
};

/* A pane as laid out: its places in the keyboard's order, and how tall its contents are. */
struct kwl_status_list {
	struct kwl_status_item items[KWL_STATUS_ITEMS];
	unsigned count;
	int32_t height;
};

/* What stands at the right of a lower page's head, left of Settings. */
enum kwl_status_head_kind {
	KWL_STATUS_HEAD_NONE,
	KWL_STATUS_HEAD_SWITCH,
	KWL_STATUS_HEAD_SLIDER,
	KWL_STATUS_HEAD_WORD
};

/*
 * The head's control now: a switch's position (on), a slider's value and
 * whether it is muted, or a word to press; usable is 0 when it cannot be
 * used (drawn faint, and a press does nothing).
 */
struct kwl_status_head {
	enum kwl_status_head_kind kind;
	unsigned usable;
	unsigned on;
	unsigned value;
	unsigned muted;
	const char *word;
};

/*
 * A page.  word names it in the log, settings is the page of Settings its
 * button opens (NULL: none named).  Any function may be NULL.  layout lists
 * the places of a pane for its width and sets its height; it is called
 * before each drawing and each press, so it must ask nothing of a program
 * or a file.  act takes a press let go on a place (x from the place's
 * left); slide follows a slider's drag, final at its end.  key has the
 * keys before the popup's own, 1 when it took one.  opened and closed
 * are called when the page comes and goes, whatever the way.
 */
struct kwl_status_page_ops {
	const char *word;
	const char *settings;
	enum kwl_status_split split;
	unsigned cards;
	const char *(*title)(void);
	void (*layout)(struct kwl_server *server, unsigned pane, int32_t width, struct kwl_status_list *list);
	void (*draw)(struct kwl_server *server, struct kwl_list *command, unsigned pane, const struct kwl_status_area *area, const struct kwl_status_list *list);
	void (*act)(struct kwl_server *server, const struct kwl_status_item *item, int32_t x);
	void (*slide)(struct kwl_server *server, const struct kwl_status_item *item, int32_t x, unsigned final);
	void (*wheel)(struct kwl_server *server, const struct kwl_status_item *item, int32_t steps);
	int (*key)(struct kwl_server *server, uint32_t key, uint32_t state);
	void (*opened)(struct kwl_server *server);
	void (*closed)(struct kwl_server *server);
	void (*head)(struct kwl_server *server, struct kwl_status_head *head);
	void (*head_act)(struct kwl_server *server);
	void (*head_slide)(struct kwl_server *server, unsigned value, unsigned final);
};

/* The pages that are there; each is defined where its state lives. */
extern const struct kwl_status_page_ops kwl_status_controls_page;	/* status-top.c */
extern const struct kwl_status_page_ops kwl_status_news_page;		/* status-top.c */
extern const struct kwl_status_page_ops kwl_status_more_page;		/* status-top.c */
extern const struct kwl_status_page_ops kwl_status_news_alone_page;	/* status-top.c: the second page without cloud storage */
extern const struct kwl_status_page_ops kwl_status_wifi_page;		/* network.c */
extern const struct kwl_status_page_ops kwl_status_bluetooth_page;	/* bluetooth-bar.c */
extern const struct kwl_status_page_ops kwl_status_power_page;		/* power-menu.c */
extern const struct kwl_status_page_ops kwl_status_sound_page;		/* volume.c */
extern const struct kwl_status_page_ops kwl_status_display_page;	/* status-display.c */

/*
 * status-display.c: the display's parts of the first page, the name and
 * words of its tile and the light's box beside the sound's.  The box's places take their
 * own actions, past the pages' own numbers, and a page hands them on with
 * the presses, drags and turns that are not its own.
 */
unsigned kwl_status_display_words(struct kwl_server *server, char *label, size_t label_size, char *words, size_t words_size);
int32_t kwl_status_display_boxes(struct kwl_server *server, int32_t width, int32_t top, struct kwl_status_rect *light);
void kwl_status_display_light_layout(struct kwl_status_list *list, const struct kwl_status_rect *light);
void kwl_status_display_light_draw(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_area *area, const struct kwl_status_rect *light);
void kwl_status_display_light_act(struct kwl_server *server, const struct kwl_status_item *item);
void kwl_status_display_light_slide(struct kwl_server *server, const struct kwl_status_item *item, int32_t x, unsigned final);
void kwl_status_display_light_wheel(struct kwl_server *server, const struct kwl_status_item *item, int32_t steps);

/* status-panel.c: the popup, and what the pages ask of it. */
void kwl_status_panel_open_page(struct kwl_server *server, unsigned slot, enum kwl_status_page page, const char *via);
void kwl_status_panel_toggle(struct kwl_server *server, enum kwl_status_page page, const char *via);
void kwl_status_panel_go(struct kwl_server *server, enum kwl_status_page page);
int kwl_status_panel_showing(enum kwl_status_page page);
int kwl_status_panel_has(enum kwl_status_page page);
void kwl_status_panel_damage(struct kwl_server *server);
void kwl_status_panel_damage_page(struct kwl_server *server, enum kwl_status_page page);
void kwl_status_panel_reveal(struct kwl_server *server, unsigned pane, int32_t y, int32_t height);
void kwl_status_panel_settings(struct kwl_server *server);

/* status-draw.c: a row of a list. */
struct kwl_status_row {
	unsigned icon;		/* GLASS_ICON_*, or GLASS_ICON_COUNT for none */
	const char *name;
	const char *word;	/* at the right, or NULL */
	unsigned mark;		/* an icon after the word, or GLASS_ICON_COUNT */
	unsigned chosen;
	unsigned faint;
};

extern const float kwl_status_ink[4];
extern const float kwl_status_soft[4];
extern const float kwl_status_warning[4];

int kwl_status_list_add(struct kwl_status_list *list, unsigned action, unsigned index, const char *name, int32_t x, int32_t y, int32_t width, int32_t height);
void kwl_status_draw_card(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t y, int32_t width, int32_t height, unsigned lit);
void kwl_status_draw_plate(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t y, int32_t width, int32_t height, float radius);
void kwl_status_draw_switch(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t y, unsigned on, unsigned usable);
void kwl_status_draw_slider(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_rect *track, unsigned value, unsigned usable);
void kwl_status_draw_bar(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t y, int32_t width, float fraction);
void kwl_status_draw_heading(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_area *area, int32_t y, const char *text);
void kwl_status_draw_row(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_area *area, const struct kwl_status_rect *rect, const struct kwl_status_row *row);
void kwl_status_draw_button(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_area *area, const struct kwl_status_rect *rect, const char *text);
int32_t kwl_status_button_width(struct kwl_server *server, const char *text);

#endif
