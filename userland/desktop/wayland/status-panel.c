/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The system indicator's popup (the status panel): a press or a tap anywhere
 * on the status pill at the right of a bar opens a wide glass popup under it,
 * at the top right of that output.  It shows one page at a time: three top
 * pages (the controls, cloud storage and notifications, and the rest), named
 * along its foot, and the pages under them, each with a head that leads back.
 * A page that is not there yet is opened as the popup of its own instead.
 *
 * The frame opens and closes the popup, moves between the pages and takes
 * the presses here, and is drawn by status-frame.c (the ground, the
 * recording's band, the head, the foot and each pane cut to its place).
 * What a pane shows and what its places do are the page's (status-page.h); where everything stands is worked out by
 * the rules (status-rules.c).  The frame keeps no state of the widgets the
 * pages show.  The bars tell it where the pill is as they draw it
 * (draw_status in shell.c), one place for each output.
 *
 * A press on the pill again, a press outside the popup (which goes no
 * further) or Esc closes it.  The mouse and a finger reach it the same way:
 * a finger on the bar is followed as the pointer (touch.c, ROUTE_SHELL).
 * What a place does happens when the press is let go on it; a slider follows
 * from the press on.  Any other press that moves far enough is a press no
 * more: up or down it scrolls its pane, sideways it turns the page once let
 * go.  The wheel and a touch pad scroll the pane under the pointer, and the
 * pad's sideways way turns one page a gesture.  While it is open the popup
 * has every key: Esc leaves what the page has open, then a page under a top
 * one, then the popup; the arrows, Tab and PageUp and PageDown move the
 * pages and the keyboard's focus, whose ring shows only once a key is used,
 * and Enter and Space press what it is on.
 *
 * The frame also holds the bar's popups' rule that only one is open at a
 * time (kwl_bar_popups_*).
 */

#include "glass.h"
#include "menu.h"
#include "notify-view.h"
#include "record.h"
#include "status-frame.h"
#include "userland/desktop/paths.h"
#include <keiland/keiland.h>

#include <stdio.h>
#include <string.h>

/* Marks an argument that the popup has no use for. */
#define UNUSED_PARAMETER(name)		((void)(name))

/* The evdev codes of the keys the popup takes a meaning from. */
#define STATUS_KEY_ESC			1U
#define STATUS_KEY_TAB			15U
#define STATUS_KEY_ENTER		28U
#define STATUS_KEY_N			49U
#define STATUS_KEY_SPACE		57U
#define STATUS_KEY_KP_ENTER		96U
#define STATUS_KEY_UP			103U
#define STATUS_KEY_PAGE_UP		104U
#define STATUS_KEY_LEFT			105U
#define STATUS_KEY_RIGHT		106U
#define STATUS_KEY_DOWN			108U
#define STATUS_KEY_PAGE_DOWN		109U

/* The modifier bits of Shift and Super, and the axis source of a touch pad's fingers. */
#define STATUS_MODIFIER_SHIFT		0x01U
#define STATUS_MODIFIER_SUPER		0x40U
#define STATUS_AXIS_FINGER		1U

/* How far a notch of the wheel scrolls (two rows), and how far a key or a notch turns a slider. */
#define STATUS_WHEEL_SCROLL		72
#define STATUS_SLIDER_STEP		5

/* How far the damage reaches beyond the popup for its shadow. */
#define STATUS_DAMAGE_SIDE		40
#define STATUS_DAMAGE_ABOVE		34
#define STATUS_DAMAGE_BELOW		46

/* The head: the back button, the title after it, the Settings button and what stands left of it. */
#define STATUS_BACK_SIDE		38
#define STATUS_HEAD_SETTINGS_WIDTH	92
#define STATUS_SETTINGS_HEIGHT		34

/* The head's controls: a switch, a word, and a slider with its mute button. */
#define STATUS_SWITCH_WIDTH		52
#define STATUS_SWITCH_HEIGHT		32
#define STATUS_WORD_HEIGHT		34
#define STATUS_SLIDER_WIDTH		280
#define STATUS_SLIDER_LEAST		120
#define STATUS_MUTE_SIDE		34
#define STATUS_MUTE_GAP			8

/* The foot: the battery at the left, the pages' titles in the middle and the Settings button at the right. */
#define STATUS_BATTERY_WIDTH		104
#define STATUS_FOOT_SETTINGS_WIDTH	104
#define STATUS_FOOT_SETTINGS_NARROW	76
#define STATUS_TAB_GAP			26
#define STATUS_TAB_GAP_NARROW		12
#define STATUS_TAB_GAP_LEAST		8

/*
 * The one view of the popup.  It starts closed, placed on no output (all
 * zero), and lives as long as the compositor.
 */
struct kwl_status_view kwl_status_panel_view;

/* Set when Esc press closed a bar popup so the matching release is dropped. */
static unsigned status_esc_suppressed;

/*
 * The pages that are there, in the order of enum kwl_status_page.  A page
 * not yet here (NULL) is opened as the popup of its own.
 */
static const struct kwl_status_page_ops *const status_pages[KWL_STATUS_PAGES] = {
	&kwl_status_controls_page,
	&kwl_status_news_page,
	&kwl_status_more_page
};

/* The names of the foot's titles in the log, in the order of the top pages. */
static const char *const status_tab_names[KWL_STATUS_TOP_PAGES] = {
	"tab-controls",
	"tab-news",
	"tab-more"
};

static void status_open(struct kwl_server *server, unsigned slot, enum kwl_status_page page, const char *via);
static void status_start_page(struct kwl_server *server);
static void status_old_open(struct kwl_server *server, enum kwl_status_page page, unsigned slot);
static void status_layout_head(struct kwl_server *server, const struct kwl_status_page_ops *ops);
static void status_layout_foot(struct kwl_server *server);
static void status_add_place(enum kwl_status_place_kind kind, unsigned index, const char *name, int32_t x, int32_t y, int32_t width, int32_t height);
static unsigned status_places_key(void);
static unsigned status_hash_text(unsigned hash, const char *text);
static unsigned status_hash_value(unsigned hash, int32_t value);
static void status_log_places(void);
static void status_log_item(const char *name, const struct kwl_status_rect *rect);
static int status_in_island(unsigned slot, int32_t x, int32_t y);
static int status_in_box(int32_t x, int32_t y);
static int status_in_rect(const struct kwl_status_rect *rect, int32_t x, int32_t y);
static void status_press(struct kwl_server *server);
static void status_release(struct kwl_server *server);
static void status_drag(struct kwl_server *server);
static void status_slide(struct kwl_server *server, unsigned final);
static void status_end_slide(struct kwl_server *server);
static void status_turn(struct kwl_server *server, const struct kwl_status_place *place, const struct kwl_status_item *item, int32_t steps);
static int status_focus_at(unsigned number, struct kwl_status_place *place, struct kwl_status_item *item);
static void status_focus_move(struct kwl_server *server, unsigned back);
static void status_key(struct kwl_server *server, uint32_t key);
static void status_key_sideways(struct kwl_server *server, unsigned back);
static void status_key_page(struct kwl_server *server, unsigned back);
static void status_key_press(struct kwl_server *server, uint32_t key);

/*
 * Records where a bar's status pill is, as the bar draws it: its left, its
 * bar's top and its width, and the right edge the popup lines up with.
 */
void
kwl_status_panel_place(
	struct kwl_server *server,
	unsigned slot,
	int32_t x,
	int32_t top,
	int32_t width,
	int32_t right)
{
	/* Outside the outputs' slots there is no bar to remember. */
	if (slot >= KWL_PLANE_SLOTS)
		return;

	/* The pill's left and its bar's top, then its width and the edge to line up with. */
	kwl_plane_place(&kwl_status_panel_view.islands, slot, x, top);
	kwl_status_panel_view.island_width[slot] = width;
	kwl_status_panel_view.island_right[slot] = right;

	/* An open popup follows what shows in it (a controller that came or went). */
	if (kwl_status_panel_view.open && slot == kwl_status_panel_view.output && !kwl_status_panel_view.press.active)
		kwl_status_layout(server);
}

/*
 * Draws the open popup on the output whose bar opened it: its shadow, its
 * glass, the recording's band, a lower page's head, the panes and a top
 * page's foot.
 */
void
kwl_status_panel_draw(
	struct kwl_server *server,
	struct kwl_list *command)
{
	/* Only an open popup, on its output. */
	if (!kwl_status_panel_view.open)
		return;
	if (kwl_status_panel_view.output != server->view_output)
		return;

	/* The places as they are now, but not under a held press. */
	if (!kwl_status_panel_view.press.active)
		kwl_status_layout(server);

	/* The popup, from its ground up. */
	kwl_status_frame_draw(server, command, &kwl_status_panel_view);
}

/*
 * Handles a pointer button: with the popup closed a left press on a status
 * pill opens it; while it is open a press on the pill closes it, a press
 * outside closes it and goes no further, and a left press on a place takes
 * effect when let go there.  A press with Alt held is left to the pill's own
 * icons.  Returns 1 when the button was the popup's.
 */
int
kwl_status_panel_button(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	int inside;
	int other;
	int alt;

	/* With the popup closed, only a left press on a pill. */
	if (!kwl_status_panel_view.open) {
		/* A release, or another button, goes on. */
		if (state == 0U || button != KWL_BUTTON_LEFT)
			return 0;

		/* A press off the pill of the bar the pointer is on goes on. */
		inside = status_in_island(server->pointer_output, server->pointer_x, server->pointer_y);
		if (!inside)
			return 0;

		/* Whether a popup opened from the pill is currently up. */
		other = kwl_network_is_open() || kwl_bluetooth_is_open() || kwl_volume_is_open() || kwl_power_menu_is_open() || kwl_cloud_is_open();

		/* Alt+click on the pill dismisses any open popup; otherwise it goes to network details. */
		alt = kwl_input_alt_held(server);
		if (alt) {
			if (other) {
				kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_NONE, "island");
				return 1;
			}
			return 0;
		}

		/* A popup opened from the pill is up: clicking anywhere on the pill closes it without opening another. */
		if (other) {
			kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_NONE, "island");
			return 1;
		}

		/* The popup opens on the controls under that pill. */
		status_open(server, server->pointer_output, KWL_STATUS_CONTROLS, "island");
		return 1;
	}

	/* Every release is the popup's; a left one ends the press held. */
	if (state == 0U) {
		if (button == KWL_BUTTON_LEFT)
			status_release(server);
		return 1;
	}

	/* A press on a pill, on any output's bar, closes it. */
	inside = status_in_island(server->pointer_output, server->pointer_x, server->pointer_y);
	if (inside) {
		kwl_status_close(server, "island");
		return 1;
	}

	/* The places as they are now, but not under a held press. */
	if (!kwl_status_panel_view.press.active)
		kwl_status_layout(server);

	/* A press outside the popup closes it and goes no further. */
	inside = status_in_box(server->pointer_x, server->pointer_y);
	if (!inside) {
		kwl_status_close(server, "outside");
		return 1;
	}

	/* A left press takes a place. */
	if (button == KWL_BUTTON_LEFT)
		status_press(server);

	/* Succeeded: the press was the popup's. */
	return 1;
}

/*
 * Follows the pointer while the popup is open: a dragged slider sets its
 * value, and any other held press may scroll.  Returns 1 when the motion was
 * the popup's.
 */
int
kwl_status_panel_motion(
	struct kwl_server *server)
{
	/* A closed popup does not follow the pointer. */
	if (!kwl_status_panel_view.open)
		return 0;

	/* A slider follows the pointer, and only the popup is drawn again. */
	if (kwl_status_panel_view.press.active && kwl_status_panel_view.press.sliding) {
		status_slide(server, 0U);
		kwl_status_panel_damage(server);
	}

	/* Any other press may have become a scroll or a swipe. */
	status_drag(server);

	/* Succeeded: the motion was the popup's. */
	return 1;
}

/*
 * Handles a key while the popup is open: the page's own keys first, then the
 * popup's; every other key is the popup's too, so that none reaches a
 * program.  Returns 1 when the key was the popup's.
 */
int
kwl_status_panel_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	const struct kwl_status_page_ops *ops;
	int taken;
	int has;

	/* A closed popup takes no key. */
	if (!kwl_status_panel_view.open)
		return 0;

	/* The page's own keys come first, their presses and releases. */
	ops = kwl_status_panel_page_ops(server, kwl_status_panel_view.page);
	if (ops->key != NULL) {
		taken = ops->key(server, key, state);
		if (taken)
			return 1;
	}

	/* Super+N, while the popup has no page of notifications, closes it and goes on to the log's. */
	if (key == STATUS_KEY_N && (server->modifiers & STATUS_MODIFIER_SUPER) != 0U) {
		has = kwl_status_panel_has(KWL_STATUS_NOTIFICATIONS);
		if (!has) {
			if (state != 0U)
				kwl_status_close(server, "key");
			return 0;
		}
	}

	/* A press (a repeat too) does the key's work. */
	if (state != 0U)
		status_key(server, key);

	/* Succeeded: the key was the popup's. */
	return 1;
}

/*
 * Takes the wheel or a touch pad's fingers while the popup is open and the
 * pointer is on its output, whether over it or not: fingers mostly sideways
 * turn a page, a wheel over a place that takes it or over the head's slider
 * turns it, and otherwise the pane under the pointer scrolls.  Returns 1 when
 * the popup took it.
 */
int
kwl_status_panel_axis(
	struct kwl_server *server,
	int32_t vertical,
	int32_t horizontal,
	int32_t vertical_fixed,
	int32_t horizontal_fixed,
	uint32_t source)
{
	struct kwl_status_place place;
	struct kwl_status_item item;
	uint64_t now;
	int32_t across;
	int32_t down;
	int32_t units;
	unsigned pane;
	int found;
	int step;

	UNUSED_PARAMETER(horizontal);

	/* Only an open popup, with the pointer on its output. */
	if (!kwl_status_panel_view.open)
		return 0;
	if (server->pointer_output != kwl_status_panel_view.output)
		return 0;

	/* The places as they are now, but not under a held press. */
	if (!kwl_status_panel_view.press.active)
		kwl_status_layout(server);

	/* The pane under the pointer, else the first. */
	kwl_status_pane_on(server->pointer_x, server->pointer_y, &pane);

	/* A wheel: a notch turns what takes it, else scrolls. */
	if (source != STATUS_AXIS_FINGER) {
		if (vertical == 0)
			return 1;
		found = kwl_status_place_at(server->pointer_x, server->pointer_y, &place, &item);
		if (found && (place.kind == KWL_STATUS_PLACE_HEAD_SLIDER || (item.flags & KWL_STATUS_ITEM_WHEEL) != 0U)) {
			status_turn(server, &place, &item, -vertical);
			return 1;
		}
		kwl_status_scroll_to(server, pane, kwl_status_panel_view.scroll[pane] + vertical * STATUS_WHEEL_SCROLL);
		return 1;
	}

	/* Fingers: the way that moved more counts. */
	across = horizontal_fixed;
	if (across < 0)
		across = -across;
	down = vertical_fixed;
	if (down < 0)
		down = -down;
	if (across > down) {
		now = kwl_milliseconds();
		step = kwl_status_pad_step(&kwl_status_panel_view.pad, horizontal_fixed, now);
		if (step == 0)
			return 1;
		kwl_status_go_step(server, step, "pad");

		/* The gesture that turned a page turns no other, on the new page too. */
		kwl_status_panel_view.pad.spent = 1U;
		kwl_status_panel_view.pad.last_ms = now;
		return 1;
	}

	/* Down or up by the distance, the parts of a unit kept for the next move. */
	kwl_status_panel_view.rest[pane] += vertical_fixed;
	units = kwl_status_panel_view.rest[pane] / 256;
	kwl_status_panel_view.rest[pane] -= units * 256;
	kwl_status_scroll_to(server, pane, kwl_status_panel_view.scroll[pane] + units);

	/* Succeeded: the move was the popup's. */
	return 1;
}

/*
 * Gives the place on the desktop the popup and its shadow cover.  Returns 0
 * when it is closed.
 */
int
kwl_status_panel_box(
	struct kwl_server *server,
	struct kwl_overlay_box *box)
{
	const struct kwl_status_rect *popup;

	(void)server;
	memset(box, 0, sizeof(*box));
	if (!kwl_status_panel_view.open)
		return 0;
	popup = &kwl_status_panel_view.frame.box;
	kwl_overlay_box_add_shadowed(box, popup->x, popup->y, (uint32_t)popup->width, (uint32_t)popup->height, 6, 40);

	/* Succeeded: the popup's place. */
	return 1;
}

/*
 * Tells whether the popup is open (the look is not still while it is, and
 * a press anywhere is its).
 */
int
kwl_status_panel_is_open(
	void)
{
	/* Open or not. */
	return (int)kwl_status_panel_view.open;
}

/*
 * Dismisses the popup when open.
 */
void
kwl_status_panel_dismiss(
	struct kwl_server *server,
	const char *via)
{
	if (!kwl_status_panel_view.open)
		return;
	kwl_status_close(server, via);
}

/*
 * Returns the output slot the popup is open on, or KWL_PLANE_SLOTS.
 */
unsigned
kwl_status_panel_open_output(
	void)
{
	if (!kwl_status_panel_view.open)
		return KWL_PLANE_SLOTS;
	return kwl_status_panel_view.output;
}

/* Opens the popup on the controls on the named output slot. */
void
kwl_status_panel_open(
	struct kwl_server *server,
	unsigned slot)
{
	status_open(server, slot, KWL_STATUS_CONTROLS, "open");
}

/*
 * Opens the popup on a page under the pill of a slot's bar (the anchor's
 * when the slot has none), or takes the open popup to it.
 */
void
kwl_status_panel_open_page(
	struct kwl_server *server,
	unsigned slot,
	enum kwl_status_page page,
	const char *via)
{
	int32_t left;
	int32_t top;
	int placed;

	/* Only pages there are names for. */
	if (page >= KWL_STATUS_PAGES)
		return;

	/* An open popup moves there. */
	if (kwl_status_panel_view.open) {
		kwl_status_move(server, page, via);
		return;
	}

	/* Under the pill of that bar, else of the anchor's; without either there is nowhere to open. */
	placed = 0;
	if (slot < KWL_PLANE_SLOTS)
		placed = kwl_plane_placed(&kwl_status_panel_view.islands, slot, &left, &top);
	if (!placed) {
		slot = KWL_PLANE_ANCHOR;
		placed = kwl_plane_placed(&kwl_status_panel_view.islands, slot, &left, &top);
	}
	if (!placed)
		return;

	/* A page not there yet opens its own popup, alone. */
	if (status_pages[page] == NULL) {
		kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_STATUS, "other");
		status_old_open(server, page, slot);
		return;
	}

	/* Opens on the page. */
	status_open(server, slot, page, via);
}

/*
 * Closes the open popup, or opens it on a page where the pointer is.  The
 * controls' page closes the popup from any page; another page closes it only
 * while it shows, else takes the popup there.
 */
void
kwl_status_panel_toggle(
	struct kwl_server *server,
	enum kwl_status_page page,
	const char *via)
{
	/* Closed: open it there. */
	if (!kwl_status_panel_view.open) {
		kwl_status_panel_open_page(server, server->pointer_output, page, via);
		return;
	}

	/* The controls' call, or the shown page's, closes. */
	if (page == KWL_STATUS_CONTROLS || page == kwl_status_panel_view.page) {
		kwl_status_close(server, via);
		return;
	}

	/* Another page: move to it. */
	kwl_status_move(server, page, via);
}

/*
 * Takes the open popup to a page, as a place of a page asks.
 */
void
kwl_status_panel_go(
	struct kwl_server *server,
	enum kwl_status_page page)
{
	kwl_status_move(server, page, "item");
}

/*
 * Tells whether the popup is open on a page.
 */
int
kwl_status_panel_showing(
	enum kwl_status_page page)
{
	/* Open, on that page. */
	if (!kwl_status_panel_view.open)
		return 0;
	if (kwl_status_panel_view.page != page)
		return 0;

	/* Succeeded: it shows. */
	return 1;
}

/*
 * Tells whether a page is there in the popup.
 */
int
kwl_status_panel_has(
	enum kwl_status_page page)
{
	/* Only pages there are names for, and in the table. */
	if (page >= KWL_STATUS_PAGES)
		return 0;
	if (status_pages[page] == NULL)
		return 0;

	/* Succeeded: it is there. */
	return 1;
}

/*
 * Gives a page's functions as it shows now: without cloud storage the second
 * page is the notifications alone.  The page must be one that is there.
 */
const struct kwl_status_page_ops *
kwl_status_panel_page_ops(
	struct kwl_server *server,
	enum kwl_status_page page)
{
	int width;

	/* The second page has its cloud only with cloud storage. */
	if (page == KWL_STATUS_NEWS) {
		width = kwl_online_bar_width(server);
		if (width <= 0)
			return &kwl_status_news_alone_page;
	}

	/* The page's own. */
	return status_pages[page];
}

/*
 * Asks for the open popup, with its shadow, to be drawn again.
 */
void
kwl_status_panel_damage(
	struct kwl_server *server)
{
	const struct kwl_status_rect *popup;

	/* Nothing to draw while closed. */
	if (!kwl_status_panel_view.open)
		return;

	/* The popup and what its shadow covers. */
	popup = &kwl_status_panel_view.frame.box;
	kwl_damage_rect(server, popup->x - STATUS_DAMAGE_SIDE, popup->y - STATUS_DAMAGE_ABOVE, popup->x + popup->width + STATUS_DAMAGE_SIDE, popup->y + popup->height + STATUS_DAMAGE_BELOW);
}

/*
 * Asks for the popup to be drawn again when it shows a page.
 */
void
kwl_status_panel_damage_page(
	struct kwl_server *server,
	enum kwl_status_page page)
{
	int showing;

	/* Only for the page shown. */
	showing = kwl_status_panel_showing(page);
	if (showing)
		kwl_status_panel_damage(server);
}

/*
 * Scrolls a pane so that the part of its contents from y, height long, is
 * seen.
 */
void
kwl_status_panel_reveal(
	struct kwl_server *server,
	unsigned pane,
	int32_t y,
	int32_t height)
{
	struct kwl_status_area area;
	int32_t seen;
	int32_t value;

	/* Only a pane the open popup has. */
	if (!kwl_status_panel_view.open)
		return;
	if (pane >= kwl_status_panel_view.frame.pane_count)
		return;
	kwl_status_area_of(&kwl_status_panel_view.frame, kwl_status_panel_view.scroll, pane, &area);
	seen = area.height;

	/* Stacked panes scroll as one, by the first's scroll, in the view's height. */
	if (kwl_status_panel_view.frame.stacked) {
		y += kwl_status_panel_view.frame.panes[pane].y - kwl_status_panel_view.frame.view.y;
		height += 2 * (int32_t)kwl_status_panel_view.frame.inset;
		seen = kwl_status_panel_view.frame.view.height;
		pane = 0U;
	}

	/* The nearest scroll that shows it. */
	value = kwl_status_scroll_reveal(kwl_status_panel_view.scroll[pane], kwl_status_panel_view.frame.limits[pane], seen, y, height);
	kwl_status_scroll_to(server, pane, value);
}

/*
 * Closes the popup and shows Settings: the page of Settings a lower page
 * names, else the Settings window already open brought to the front, else
 * Settings started.
 */
void
kwl_status_panel_settings(
	struct kwl_server *server)
{
	const struct kwl_status_page_ops *ops;
	struct kwl_client *client;
	struct kwl_object *surface;
	struct kwl_object *found;
	const char *word;
	char command[128];
	int differs;

	/* The page of Settings named by a lower page, before the popup closes. */
	word = NULL;
	if (kwl_status_panel_view.open && kwl_status_panel_view.page >= KWL_STATUS_TOP_PAGES) {
		ops = kwl_status_panel_page_ops(server, kwl_status_panel_view.page);
		word = ops->settings;
	}
	kwl_status_panel_dismiss(server, "settings");

	/* A page of Settings is asked of the program. */
	if (word != NULL) {
		(void)snprintf(command, sizeof(command), "%s/settings %s", KEILAND_BINDIR, word);
		(void)kwl_spawn(server, command, NULL, NULL);
		return;
	}

	/* The newest Settings window there is. */
	found = NULL;
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			if (surface->kind != KWL_SURFACE ||
			    surface->dead ||
			    !surface->mapped ||
			    surface->role == NULL ||
			    surface->role->top == NULL)
				continue;
			differs = strcmp(surface->app_id, "settings");
			if (differs != 0)
				continue;
			if (found == NULL || surface->map_order > found->map_order)
				found = surface;
		}
	}

	/* None: start it. */
	if (found == NULL) {
		(void)kwl_spawn(server, KEILAND_BINDIR "/settings", NULL, NULL);
		return;
	}

	/* Bring it to the front on this desktop. */
	found->minimized = 0;
	found->desktop = server->desktop;
	kwl_glass_raise(server, found);
	server->dirty = 1;
}

/*
 * Dismisses every open bar popup except the one named by keep.
 */
void
kwl_bar_popups_dismiss(
	struct kwl_server *server,
	unsigned keep,
	const char *via)
{
	if (keep != KWL_BAR_POPUP_STATUS)
		kwl_status_panel_dismiss(server, via);
	if (keep != KWL_BAR_POPUP_VOLUME)
		kwl_volume_dismiss(server, via);
	if (keep != KWL_BAR_POPUP_NETWORK)
		kwl_network_dismiss(server, via);
	if (keep != KWL_BAR_POPUP_BLUETOOTH)
		kwl_bluetooth_dismiss(server, via);
	if (keep != KWL_BAR_POPUP_ARRANGE)
		kwl_arrange_menu_dismiss(server, via);
	if (keep != KWL_BAR_POPUP_NOTIFY_LOG)
		kwl_notify_log_dismiss(server, via);
	if (keep != KWL_BAR_POPUP_POWER)
		kwl_power_menu_dismiss(server, via);
	if (keep != KWL_BAR_POPUP_CLOUD)
		kwl_cloud_dismiss(server, via);

	/* The recording's panel. */
	if (keep != KWL_BAR_POPUP_RECORD)
		kwl_record_panel_dismiss(server, via);
}

/*
 * Tells which of the bar's popups are open: bit 1 << kind for each kind of
 * enum kwl_bar_popup.
 */
unsigned
kwl_bar_popups_open(
	void)
{
	unsigned open;
	unsigned output;

	/* The status panel and the menus its rows open. */
	open = 0U;
	if (kwl_status_panel_is_open())
		open |= 1U << KWL_BAR_POPUP_STATUS;
	if (kwl_volume_is_open())
		open |= 1U << KWL_BAR_POPUP_VOLUME;
	if (kwl_network_is_open())
		open |= 1U << KWL_BAR_POPUP_NETWORK;
	if (kwl_bluetooth_is_open())
		open |= 1U << KWL_BAR_POPUP_BLUETOOTH;
	if (kwl_power_menu_is_open())
		open |= 1U << KWL_BAR_POPUP_POWER;
	if (kwl_cloud_is_open())
		open |= 1U << KWL_BAR_POPUP_CLOUD;
	if (kwl_record_panel_is_open())
		open |= 1U << KWL_BAR_POPUP_RECORD;
	if (kwl_notify_log_showing())
		open |= 1U << KWL_BAR_POPUP_NOTIFY_LOG;

	/* The arrangement menu, on any output. */
	output = kwl_arrange_menu_open_output();
	if (output != KWL_PLANE_SLOTS)
		open |= 1U << KWL_BAR_POPUP_ARRANGE;

	/* Succeeded: what is open. */
	return open;
}

/*
 * Dismisses any bar popup anchored to output slot.
 */
void
kwl_bar_popups_dismiss_output(
	struct kwl_server *server,
	unsigned slot,
	const char *via)
{
	unsigned record_output;

	if (slot >= KWL_PLANE_SLOTS)
		return;
	if (kwl_status_panel_open_output() == slot)
		kwl_status_panel_dismiss(server, via);
	if (kwl_volume_open_output() == slot)
		kwl_volume_dismiss(server, via);
	if (kwl_network_open_output() == slot)
		kwl_network_dismiss(server, via);
	if (kwl_bluetooth_open_output() == slot)
		kwl_bluetooth_dismiss(server, via);
	if (kwl_arrange_menu_open_output() == slot)
		kwl_arrange_menu_dismiss(server, via);
	if (kwl_power_menu_open_output() == slot)
		kwl_power_menu_dismiss(server, via);
	if (kwl_cloud_open_output() == slot)
		kwl_cloud_dismiss(server, via);

	/* The recording's panel. */
	record_output = kwl_record_panel_open_output();
	if (record_output == slot)
		kwl_record_panel_dismiss(server, via);
}

/*
 * Closes any open pill popup when a press lands on another part of the bar,
 * returning 0 so the press reaches that widget.
 */
int
kwl_bar_popups_bar_press(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	unsigned open;
	int32_t left;
	int32_t top;
	int placed;

	(void)button;
	if (state == 0U)
		return 0;

	/* Only while one is open that is not the arrangement menu or the notifications' log, which have their own presses. */
	open = kwl_bar_popups_open();
	open &= ~(1U << KWL_BAR_POPUP_ARRANGE | 1U << KWL_BAR_POPUP_NOTIFY_LOG);
	if (open == 0U)
		return 0;
	if (server->pointer_output >= KWL_PLANE_SLOTS)
		return 0;
	placed = kwl_plane_placed(&kwl_status_panel_view.islands, server->pointer_output, &left, &top);
	if (!placed)
		return 0;
	if (server->pointer_y < top || server->pointer_y >= top + KWL_GLASS_BAR)
		return 0;
	if (status_in_island(server->pointer_output, server->pointer_x, server->pointer_y))
		return 0;

	kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_NONE, "bar");
	return 0;
}

/*
 * Records that an Esc press closed a bar popup so its release is dropped.
 */
void
kwl_bar_popups_esc_suppress(
	void)
{
	status_esc_suppressed = 1U;
}

/*
 * Consumes the Esc release matching an Esc press that closed a popup.
 */
int
kwl_bar_popups_take_esc_release(
	uint32_t key,
	uint32_t state)
{
	if (!status_esc_suppressed)
		return 0;
	if (key == STATUS_KEY_ESC && state == 0U) {
		status_esc_suppressed = 0U;
		return 1;
	}
	if (key == STATUS_KEY_ESC && state != 0U)
		status_esc_suppressed = 0U;
	return 0;
}

/* Opens the popup on a page under the pill of an output's bar. */
static void
status_open(
	struct kwl_server *server,
	unsigned slot,
	enum kwl_status_page page,
	const char *via)
{
	const struct kwl_status_page_ops *ops;
	const struct kwl_status_rect *popup;
	unsigned value;
	unsigned muted;
	int sound;

	/* Only one bar popup at a time. */
	kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_STATUS, "other");

	/* A popup already open closes first, so that its page is told. */
	if (kwl_status_panel_view.open)
		kwl_status_close(server, "other");

	/* Open on that output and page. */
	kwl_status_panel_view.open = 1U;
	kwl_status_panel_view.output = slot;
	kwl_status_panel_view.page = page;
	kwl_status_panel_view.from = KWL_STATUS_PAGES;
	status_start_page(server);
	server->dirty = 1;

	/* Where it opened and whether its sound's controls act (none without a sound device), for the tests. */
	kwl_volume_panel_state(&value, &muted, &sound);
	ops = kwl_status_panel_page_ops(server, kwl_status_panel_view.page);
	popup = &kwl_status_panel_view.frame.box;
	printf("KWL STATUS panel open output=%u x=%d y=%d width=%d height=%d sound=%d page=%s via=%s\n", slot, popup->x, popup->y, popup->width, popup->height, sound, ops->word, via);
	status_log_places();
}

/*
 * Closes the popup, a dragged slider ending with its value and the page told.
 */
void
kwl_status_close(
	struct kwl_server *server,
	const char *via)
{
	const struct kwl_status_page_ops *ops;

	/* A drag in progress ends with its value. */
	status_end_slide(server);

	/* The page goes. */
	ops = kwl_status_panel_page_ops(server, kwl_status_panel_view.page);
	if (ops->closed != NULL)
		ops->closed(server);

	/* Closed, nothing held. */
	kwl_status_panel_view.open = 0U;
	kwl_status_panel_view.press.active = 0U;
	server->dirty = 1;
	printf("KWL STATUS panel close via=%s\n", via);
}

/*
 * Takes the open popup from its page to another.  Going down from a top page
 * remembers it for the back button; a page not there yet closes the popup
 * and opens its own.
 */
void
kwl_status_move(
	struct kwl_server *server,
	enum kwl_status_page page,
	const char *via)
{
	const struct kwl_status_page_ops *ops;
	struct kwl_status_rect previous;
	unsigned slot;
	int differs;

	/* Only an open popup moves, to a page there is a name for, other than its own. */
	if (!kwl_status_panel_view.open)
		return;
	if (page >= KWL_STATUS_PAGES)
		return;
	if (page == kwl_status_panel_view.page)
		return;

	/* A page not there yet: its own popup instead. */
	if (status_pages[page] == NULL) {
		slot = kwl_status_panel_view.output;
		kwl_status_close(server, "item");
		status_old_open(server, page, slot);
		return;
	}

	/* The old page goes, a dragged slider ending first. */
	status_end_slide(server);
	ops = kwl_status_panel_page_ops(server, kwl_status_panel_view.page);
	if (ops->closed != NULL)
		ops->closed(server);

	/* Where the back button leads: the top page left, or none on a top page. */
	if (page < KWL_STATUS_TOP_PAGES) {
		kwl_status_panel_view.from = KWL_STATUS_PAGES;
	} else if (kwl_status_panel_view.page < KWL_STATUS_TOP_PAGES) {
		kwl_status_panel_view.from = kwl_status_panel_view.page;
	}

	/* The new page comes. */
	previous = kwl_status_panel_view.frame.box;
	kwl_status_panel_view.page = page;
	status_start_page(server);

	/* The popup alone is drawn again, unless its place or size changed. */
	differs = memcmp(&previous, &kwl_status_panel_view.frame.box, sizeof(previous));
	if (differs != 0) {
		server->dirty = 1;
	} else {
		kwl_status_panel_damage(server);
	}

	ops = kwl_status_panel_page_ops(server, kwl_status_panel_view.page);
	printf("KWL STATUS page name=%s via=%s\n", ops->word, via);
	status_log_places();
}

/* Starts the page shown: nothing scrolled, held or in focus, the page told, and its places laid out (the caller logs them). */
static void
status_start_page(
	struct kwl_server *server)
{
	const struct kwl_status_page_ops *ops;

	/* From its start. */
	kwl_status_panel_view.scroll[0] = 0;
	kwl_status_panel_view.scroll[1] = 0;
	kwl_status_panel_view.rest[0] = 0;
	kwl_status_panel_view.rest[1] = 0;
	kwl_status_panel_view.focused = 0U;
	memset(&kwl_status_panel_view.pad, 0, sizeof(kwl_status_panel_view.pad));
	memset(&kwl_status_panel_view.press, 0, sizeof(kwl_status_panel_view.press));
	kwl_status_panel_view.layout_key = 0U;

	/* The page hears it is here, and its places are listed. */
	ops = kwl_status_panel_page_ops(server, kwl_status_panel_view.page);
	if (ops->opened != NULL)
		ops->opened(server);
	kwl_status_layout(server);
}

/* Opens the popup a page not yet in this one has of its own, on an output. */
static void
status_old_open(
	struct kwl_server *server,
	enum kwl_status_page page,
	unsigned slot)
{
	/* Each page's popup; the display's has none. */
	switch (page) {
	case KWL_STATUS_WIFI:
		kwl_network_panel_open(server, slot);
		break;
	case KWL_STATUS_BLUETOOTH:
		kwl_bluetooth_panel_open(server, slot);
		break;
	case KWL_STATUS_SOUND:
		kwl_volume_panel_open(server, slot);
		break;
	case KWL_STATUS_POWER:
		kwl_power_menu_open(server, slot);
		break;
	case KWL_STATUS_CLOUD:
		kwl_online_bar_panel_open(server, slot);
		break;
	case KWL_STATUS_NOTIFICATIONS:
		kwl_notify_log_show(server);
		break;
	default:
		break;
	}
}

/*
 * Lays the popup out on its output: the panes' places as the page lists
 * them, then where everything stands, under the bar with its right edge at
 * the clock pill's, then the head's and the foot's places.  Places that
 * moved are logged again.
 */
void
kwl_status_layout(
	struct kwl_server *server)
{
	const struct kwl_status_page_ops *ops;
	struct kwl_status_shape shape;
	struct kwl_plane_rect output;
	unsigned recording;
	unsigned pane;
	unsigned panes;
	unsigned key;
	unsigned number;
	int32_t island_x;
	int32_t top;
	int32_t width;
	int32_t contents;
	int placed;

	/* The output, and the bar on it (without its pill yet, the output's top). */
	(void)kwl_output_rect(server, kwl_status_panel_view.output, &output);
	placed = kwl_plane_placed(&kwl_status_panel_view.islands, kwl_status_panel_view.output, &island_x, &top);
	if (!placed)
		top = output.y;

	/* What the popup's place is worked out from. */
	ops = kwl_status_panel_page_ops(server, kwl_status_panel_view.page);
	memset(&shape, 0, sizeof(shape));
	shape.output.x = output.x;
	shape.output.y = output.y;
	shape.output.width = (int32_t)output.width;
	shape.output.height = (int32_t)output.height;
	shape.top = top + KWL_GLASS_BAR;
	if (placed)
		shape.right = kwl_status_panel_view.island_right[kwl_status_panel_view.output];
	if (kwl_status_panel_view.page < KWL_STATUS_TOP_PAGES)
		shape.top_page = 1U;
	recording = kwl_recording_bar_state();
	if (recording != 0U)
		shape.mark = 1U;
	shape.split = (unsigned)ops->split;
	shape.cards = ops->cards;

	/* Each pane's places, for the width it will have. */
	width = kwl_status_width(shape.output.width);
	panes = 1U;
	if (ops->split != KWL_STATUS_ONE)
		panes = 2U;
	for (pane = 0U; pane < 2U; pane++) {
		kwl_status_panel_view.lists[pane].count = 0U;
		kwl_status_panel_view.lists[pane].height = 0;
		if (pane >= panes || ops->layout == NULL)
			continue;
		contents = kwl_status_contents_width(width, shape.split, shape.cards, pane);
		ops->layout(server, pane, contents, &kwl_status_panel_view.lists[pane]);
		shape.heights[pane] = kwl_status_panel_view.lists[pane].height;
	}

	/* Where everything stands, the scroll kept within what there is. */
	kwl_status_place(&kwl_status_panel_view.frame, &shape);
	for (pane = 0U; pane < 2U; pane++)
		kwl_status_panel_view.scroll[pane] = kwl_status_scroll_clamp(kwl_status_panel_view.scroll[pane], kwl_status_panel_view.frame.limits[pane]);

	/* The head's places on a lower page, the foot's on a top one. */
	kwl_status_panel_view.place_count = 0U;
	status_layout_head(server, ops);
	status_layout_foot(server);

	/* The focus goes with a place that went. */
	if (kwl_status_panel_view.focused) {
		number = kwl_status_focus_number();
		if (number == 0U)
			kwl_status_panel_view.focused = 0U;
	}

	/* Places that moved are logged again (the opening logs them itself). */
	key = status_places_key();
	if (key != kwl_status_panel_view.layout_key) {
		if (kwl_status_panel_view.layout_key != 0U)
			status_log_places();
		kwl_status_panel_view.layout_key = key;
	}
}

/*
 * Lays out a lower page's head: back at the left, Settings at the right, and
 * the page's control left of Settings (a slider takes what the title leaves,
 * with its mute button, and shows only with room enough).
 */
static void
status_layout_head(
	struct kwl_server *server,
	const struct kwl_status_page_ops *ops)
{
	const struct kwl_status_rect *head;
	const char *title;
	int32_t settings_x;
	int32_t right;
	int32_t title_end;
	int32_t width;
	int32_t room;
	int32_t x;

	/* Only a lower page has a head. */
	memset(&kwl_status_panel_view.head, 0, sizeof(kwl_status_panel_view.head));
	head = &kwl_status_panel_view.frame.head;
	if (head->height == 0)
		return;

	/* Back and Settings. */
	status_add_place(KWL_STATUS_PLACE_BACK, 0U, "back", head->x, head->y, STATUS_BACK_SIDE, STATUS_BACK_SIDE);
	settings_x = head->x + head->width - STATUS_HEAD_SETTINGS_WIDTH;
	status_add_place(KWL_STATUS_PLACE_SETTINGS, 0U, "settings", settings_x, head->y + (head->height - STATUS_SETTINGS_HEIGHT) / 2, STATUS_HEAD_SETTINGS_WIDTH, STATUS_SETTINGS_HEIGHT);

	/* The page's control, as it is now. */
	if (ops->head != NULL)
		ops->head(server, &kwl_status_panel_view.head);
	right = settings_x - KWL_STATUS_HEAD_CONTROL_GAP;

	/* Each kind of control ends left of Settings. */
	switch (kwl_status_panel_view.head.kind) {
	case KWL_STATUS_HEAD_SWITCH:
		status_add_place(KWL_STATUS_PLACE_HEAD, 0U, "head", right - STATUS_SWITCH_WIDTH, head->y + (head->height - STATUS_SWITCH_HEIGHT) / 2, STATUS_SWITCH_WIDTH, STATUS_SWITCH_HEIGHT);
		break;
	case KWL_STATUS_HEAD_WORD:
		if (kwl_status_panel_view.head.word == NULL)
			break;
		width = glass_text_width(server, SIZE_BAR, kwl_status_panel_view.head.word) + KWL_STATUS_WORD_PADDING;
		status_add_place(KWL_STATUS_PLACE_HEAD, 0U, "head", right - width, head->y + (head->height - STATUS_WORD_HEIGHT) / 2, width, STATUS_WORD_HEIGHT);
		break;
	case KWL_STATUS_HEAD_SLIDER:
		/* The room between the title and Settings. */
		title_end = head->x + STATUS_BACK_SIDE + KWL_STATUS_HEAD_TITLE_GAP;
		if (ops->title != NULL) {
			title = ops->title();
			title_end += glass_text_width(server, SIZE_TITLE, title);
		}
		room = right - title_end - KWL_STATUS_HEAD_CONTROL_GAP;
		width = STATUS_SLIDER_WIDTH;
		if (width > room)
			width = room;
		if (width < STATUS_SLIDER_LEAST)
			break;

		/* The mute button, then the track. */
		x = right - width;
		status_add_place(KWL_STATUS_PLACE_HEAD, 0U, "head-mute", x, head->y + (head->height - STATUS_MUTE_SIDE) / 2, STATUS_MUTE_SIDE, STATUS_MUTE_SIDE);
		x += STATUS_MUTE_SIDE + STATUS_MUTE_GAP;
		status_add_place(KWL_STATUS_PLACE_HEAD_SLIDER, 0U, "head-slider", x, head->y + (head->height - KWL_STATUS_KNOB) / 2, right - x, KWL_STATUS_KNOB);
		break;
	default:
		break;
	}
}

/*
 * Lays out a top page's foot: the battery, Settings, and the three pages'
 * titles in the middle, their gap and then their widths giving way when they
 * do not fit.  Each title's place reaches half a gap to each side of it.
 */
static void
status_layout_foot(
	struct kwl_server *server)
{
	const struct kwl_status_rect *foot;
	const struct kwl_status_page_ops *ops;
	const char *title;
	int32_t widths[KWL_STATUS_TOP_PAGES];
	int32_t settings_width;
	int32_t left;
	int32_t right;
	int32_t room;
	int32_t words;
	int32_t gap;
	int32_t limit;
	int32_t x;
	unsigned page;

	/* Only a top page has a foot. */
	foot = &kwl_status_panel_view.frame.foot;
	if (foot->height == 0)
		return;

	/* The battery, on a machine with one. */
	if (server->power.percent >= 0)
		status_add_place(KWL_STATUS_PLACE_BATTERY, 0U, "battery-more", foot->x, foot->y, STATUS_BATTERY_WIDTH, foot->height);

	/* Settings, narrower on a narrow popup. */
	settings_width = STATUS_FOOT_SETTINGS_WIDTH;
	gap = STATUS_TAB_GAP;
	if (kwl_status_panel_view.frame.box.width < KWL_STATUS_NARROW) {
		settings_width = STATUS_FOOT_SETTINGS_NARROW;
		gap = STATUS_TAB_GAP_NARROW;
	}
	right = foot->x + foot->width - settings_width;
	status_add_place(KWL_STATUS_PLACE_SETTINGS, 0U, "settings", right, foot->y, settings_width, foot->height);

	/* The titles of the three pages as they show (the second without cloud storage is named for the notifications). */
	words = 0;
	for (page = 0U; page < KWL_STATUS_TOP_PAGES; page++) {
		ops = kwl_status_panel_page_ops(server, (enum kwl_status_page)page);
		title = ops->title();
		widths[page] = glass_text_width(server, SIZE_BAR, title);
		words += widths[page];
	}

	/* Too wide: a smaller gap, then shorter titles. */
	left = foot->x + STATUS_BATTERY_WIDTH;
	room = right - left;
	if (words + 2 * gap > room) {
		gap = (room - words) / 2;
		if (gap < STATUS_TAB_GAP_LEAST)
			gap = STATUS_TAB_GAP_LEAST;
	}
	if (words + 2 * gap > room) {
		limit = (room - 2 * gap) / (int32_t)KWL_STATUS_TOP_PAGES;
		words = 0;
		for (page = 0U; page < KWL_STATUS_TOP_PAGES; page++) {
			if (widths[page] > limit)
				widths[page] = limit;
			words += widths[page];
		}
	}
	kwl_status_panel_view.tab_gap = gap;

	/* The titles in the middle. */
	x = left + (room - words - 2 * gap) / 2;
	for (page = 0U; page < KWL_STATUS_TOP_PAGES; page++) {
		status_add_place(KWL_STATUS_PLACE_TAB, page, status_tab_names[page], x - gap / 2, foot->y, widths[page] + gap, foot->height);
		x += widths[page] + gap;
	}
}

/* Adds a place of the head or the foot. */
static void
status_add_place(
	enum kwl_status_place_kind kind,
	unsigned index,
	const char *name,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	struct kwl_status_place *place;

	/* No room. */
	if (kwl_status_panel_view.place_count >= KWL_STATUS_PLACES)
		return;

	/* What it is, and where. */
	place = &kwl_status_panel_view.places[kwl_status_panel_view.place_count++];
	memset(place, 0, sizeof(*place));
	place->kind = kind;
	place->index = index;
	place->name = name;
	place->rect.x = x;
	place->rect.y = y;
	place->rect.width = width;
	place->rect.height = height;
}

/*
 * Gives a pane's item's place on the plane.
 */
void
kwl_status_item_place(
	const struct kwl_status_area *area,
	const struct kwl_status_item *item,
	struct kwl_status_rect *rect)
{
	/* From the pane's contents' origin, scrolled. */
	rect->x = area->x + item->rect.x;
	rect->y = area->y + item->rect.y;
	rect->width = item->rect.width;
	rect->height = item->rect.height;
}

/* Gives a value that changes when the popup or any of its places moves, never 0. */
static unsigned
status_places_key(
	void)
{
	const struct kwl_status_item *item;
	struct kwl_status_area area;
	struct kwl_status_rect rect;
	unsigned hash;
	unsigned index;
	unsigned pane;

	/* The page and the popup. */
	hash = status_hash_value(2166136261U, (int32_t)kwl_status_panel_view.page);
	hash = status_hash_value(hash, kwl_status_panel_view.frame.box.x);
	hash = status_hash_value(hash, kwl_status_panel_view.frame.box.y);
	hash = status_hash_value(hash, kwl_status_panel_view.frame.box.width);
	hash = status_hash_value(hash, kwl_status_panel_view.frame.box.height);

	/* The head's and the foot's places. */
	for (index = 0U; index < kwl_status_panel_view.place_count; index++) {
		hash = status_hash_text(hash, kwl_status_panel_view.places[index].name);
		hash = status_hash_value(hash, kwl_status_panel_view.places[index].rect.x);
		hash = status_hash_value(hash, kwl_status_panel_view.places[index].rect.y);
		hash = status_hash_value(hash, kwl_status_panel_view.places[index].rect.width);
	}

	/* The panes' places. */
	for (pane = 0U; pane < kwl_status_panel_view.frame.pane_count; pane++) {
		kwl_status_area_of(&kwl_status_panel_view.frame, kwl_status_panel_view.scroll, pane, &area);
		for (index = 0U; index < kwl_status_panel_view.lists[pane].count; index++) {
			item = &kwl_status_panel_view.lists[pane].items[index];
			kwl_status_item_place(&area, item, &rect);
			hash = status_hash_text(hash, item->name);
			hash = status_hash_value(hash, rect.x);
			hash = status_hash_value(hash, rect.y);
			hash = status_hash_value(hash, rect.width);
			hash = status_hash_value(hash, rect.height);
		}
	}

	/* 0 means nothing logged yet. */
	if (hash == 0U)
		hash = 1U;

	/* Succeeded: the key. */
	return hash;
}

/* Adds a name to a key (FNV-1a). */
static unsigned
status_hash_text(
	unsigned hash,
	const char *text)
{
	/* Each byte. */
	for (; *text != '\0'; text++)
		hash = (hash ^ (unsigned)(unsigned char)*text) * 16777619U;

	/* Succeeded: the key so far. */
	return hash;
}

/* Adds a number to a key (FNV-1a). */
static unsigned
status_hash_value(
	unsigned hash,
	int32_t value)
{
	/* The number as one step. */
	return (hash ^ (unsigned)value) * 16777619U;
}

/* Logs the places that take a press, the panes' seen ones and the head's or the foot's, for the tests that press them. */
static void
status_log_places(
	void)
{
	const struct kwl_status_item *item;
	struct kwl_status_area area;
	struct kwl_status_rect rect;
	unsigned index;
	unsigned pane;

	/* The panes' places that are seen. */
	for (pane = 0U; pane < kwl_status_panel_view.frame.pane_count; pane++) {
		kwl_status_area_of(&kwl_status_panel_view.frame, kwl_status_panel_view.scroll, pane, &area);
		for (index = 0U; index < kwl_status_panel_view.lists[pane].count; index++) {
			item = &kwl_status_panel_view.lists[pane].items[index];
			kwl_status_item_place(&area, item, &rect);
			if (rect.y + rect.height <= area.top)
				continue;
			if (rect.y >= area.top + area.height)
				continue;
			status_log_item(item->name, &rect);
		}
	}

	/* The head's or the foot's. */
	for (index = 0U; index < kwl_status_panel_view.place_count; index++)
		status_log_item(kwl_status_panel_view.places[index].name, &kwl_status_panel_view.places[index].rect);
}

/* Logs one place. */
static void
status_log_item(
	const char *name,
	const struct kwl_status_rect *rect)
{
	printf("KWL STATUS item name=%s x=%d y=%d width=%d height=%d\n", name, rect->x, rect->y, rect->width, rect->height);
}

/* Tells whether a point is on the status pill of an output's bar (the whole height of the bar, for a finger). */
static int
status_in_island(
	unsigned slot,
	int32_t x,
	int32_t y)
{
	int32_t left;
	int32_t top;
	int placed;

	/* The pill as last drawn on that output's bar. */
	if (slot >= KWL_PLANE_SLOTS)
		return 0;
	placed = kwl_plane_placed(&kwl_status_panel_view.islands, slot, &left, &top);
	if (!placed)
		return 0;

	/* Within its width and the bar's height. */
	if (x < left || x >= left + kwl_status_panel_view.island_width[slot])
		return 0;
	if (y < top || y >= top + KWL_GLASS_BAR)
		return 0;

	/* Succeeded: on the pill. */
	return 1;
}

/* Tells whether a point is on the open popup. */
static int
status_in_box(
	int32_t x,
	int32_t y)
{
	int inside;

	/* Within the popup's rectangle. */
	inside = status_in_rect(&kwl_status_panel_view.frame.box, x, y);

	/* Succeeded: on the popup or not. */
	return inside;
}

/* Tells whether a point is in a rectangle. */
static int
status_in_rect(
	const struct kwl_status_rect *rect,
	int32_t x,
	int32_t y)
{
	/* Left and right of it. */
	if (x < rect->x || x >= rect->x + rect->width)
		return 0;

	/* Above and below it. */
	if (y < rect->y || y >= rect->y + rect->height)
		return 0;

	/* Succeeded: in it. */
	return 1;
}

/*
 * Finds the place under a point, among the head's or the foot's, then the
 * panes' seen ones, a later item winning over an earlier one; fills the
 * place, and the item for a pane's.  Returns 1 when there is one.
 */
int
kwl_status_place_at(
	int32_t x,
	int32_t y,
	struct kwl_status_place *place,
	struct kwl_status_item *item)
{
	const struct kwl_status_item *listed;
	struct kwl_status_area area;
	struct kwl_status_rect rect;
	unsigned index;
	unsigned pane;
	int inside;

	/* The head's or the foot's. */
	memset(item, 0, sizeof(*item));
	for (index = 0U; index < kwl_status_panel_view.place_count; index++) {
		inside = status_in_rect(&kwl_status_panel_view.places[index].rect, x, y);
		if (inside) {
			*place = kwl_status_panel_view.places[index];
			return 1;
		}
	}

	/* Each pane's, only where it is seen. */
	for (pane = 0U; pane < kwl_status_panel_view.frame.pane_count; pane++) {
		kwl_status_area_of(&kwl_status_panel_view.frame, kwl_status_panel_view.scroll, pane, &area);
		if (y < area.top || y >= area.top + area.height)
			continue;
		for (index = kwl_status_panel_view.lists[pane].count; index > 0U; index--) {
			listed = &kwl_status_panel_view.lists[pane].items[index - 1U];
			kwl_status_item_place(&area, listed, &rect);
			inside = status_in_rect(&rect, x, y);
			if (!inside)
				continue;
			kwl_status_fill_place(place, pane, listed, &rect);
			*item = *listed;
			return 1;
		}
	}

	/* No place there. */
	return 0;
}

/*
 * Tells whether two places are the same one.
 */
int
kwl_status_same_place(
	const struct kwl_status_place *first,
	const struct kwl_status_place *second)
{
	int differs;

	/* Of the same kind, in the same pane, doing the same to the same thing. */
	if (first->kind != second->kind || first->pane != second->pane)
		return 0;
	if (first->action != second->action || first->index != second->index)
		return 0;
	differs = strcmp(first->name, second->name);
	if (differs != 0)
		return 0;

	/* Succeeded: the same place. */
	return 1;
}

/*
 * Takes a left press on the popup: it is held until let go.  A place is
 * pressed, and a slider (a pane's, or the head's) follows from now on; a
 * head's control that cannot be used takes no press, but the press may still
 * scroll or swipe, as one on no place may.  The keyboard's ring goes.
 */
static void
status_press(
	struct kwl_server *server)
{
	struct kwl_status_place place;
	struct kwl_status_item item;
	int usable;
	int found;

	/* A press whose release never came ends first. */
	status_end_slide(server);
	kwl_status_panel_view.press.active = 0U;
	kwl_status_layout(server);

	/* The pointer is used: the keyboard's focus goes. */
	if (kwl_status_panel_view.focused) {
		kwl_status_panel_view.focused = 0U;
		kwl_status_panel_damage(server);
	}

	/* Held, where it began, with the pane a drag would scroll. */
	memset(&kwl_status_panel_view.press, 0, sizeof(kwl_status_panel_view.press));
	kwl_status_panel_view.press.active = 1U;
	kwl_status_panel_view.press.x = server->pointer_x;
	kwl_status_panel_view.press.y = server->pointer_y;
	kwl_status_panel_view.press.drag = KWL_STATUS_DRAG_PRESS;
	kwl_status_panel_view.press.scrolls = (unsigned)kwl_status_pane_on(server->pointer_x, server->pointer_y, &kwl_status_panel_view.press.pane);
	kwl_status_panel_view.press.scroll = kwl_status_panel_view.scroll[kwl_status_panel_view.press.pane];

	/* Only a place that can be used is pressed. */
	found = kwl_status_place_at(server->pointer_x, server->pointer_y, &place, &item);
	if (!found)
		return;
	usable = kwl_status_place_usable(server, &place);
	if (!usable)
		return;
	kwl_status_panel_view.press.on_place = 1U;
	kwl_status_panel_view.press.place = place;
	kwl_status_panel_view.press.item = item;

	/* A slider follows from the press. */
	if (place.kind == KWL_STATUS_PLACE_HEAD_SLIDER || (item.flags & KWL_STATUS_ITEM_SLIDER) != 0U) {
		kwl_status_panel_view.press.sliding = 1U;
		printf("KWL STATUS act name=%s\n", place.name);
		status_slide(server, 0U);
		kwl_status_panel_damage(server);
	}
}

/*
 * Ends a held press: a slider with its value, a swipe with its page, and a
 * press that did not move with what its place does when let go on it.
 */
static void
status_release(
	struct kwl_server *server)
{
	struct kwl_status_place place;
	struct kwl_status_item item;
	int found;
	int same;
	int step;

	/* Nothing held. */
	if (!kwl_status_panel_view.press.active)
		return;

	/* A dragged slider ends where the pointer is. */
	if (kwl_status_panel_view.press.sliding) {
		status_end_slide(server);
		kwl_status_panel_view.press.active = 0U;
		kwl_status_panel_damage(server);
		return;
	}

	/* The way to the release counts too. */
	status_drag(server);
	kwl_status_panel_view.press.active = 0U;

	/* A swipe turns the page; a scroll is done already. */
	if (kwl_status_panel_view.press.drag == KWL_STATUS_DRAG_SWIPE) {
		step = kwl_status_swipe_step(server->pointer_x - kwl_status_panel_view.press.x);
		if (step != 0)
			kwl_status_go_step(server, step, "swipe");
		return;
	}
	if (kwl_status_panel_view.press.drag != KWL_STATUS_DRAG_PRESS || !kwl_status_panel_view.press.on_place)
		return;

	/* Only let go on the same place does it act. */
	found = kwl_status_place_at(server->pointer_x, server->pointer_y, &place, &item);
	if (!found)
		return;
	same = kwl_status_same_place(&kwl_status_panel_view.press.place, &place);
	if (same)
		kwl_status_act(server, &place, &item, server->pointer_x - place.rect.x);
}

/*
 * Follows a held press that is not a slider's: once it moved far enough it is
 * a scroll or a swipe, and stays that; a scroll moves its pane by the way
 * from where it began.
 */
static void
status_drag(
	struct kwl_server *server)
{
	int32_t dx;
	int32_t dy;

	/* Only a held press that is not a slider's. */
	if (!kwl_status_panel_view.press.active || kwl_status_panel_view.press.sliding)
		return;

	/* What it is now, decided once. */
	dx = server->pointer_x - kwl_status_panel_view.press.x;
	dy = server->pointer_y - kwl_status_panel_view.press.y;
	if (kwl_status_panel_view.press.drag == KWL_STATUS_DRAG_PRESS)
		kwl_status_panel_view.press.drag = kwl_status_drag_kind(dx, dy);

	/* A scroll follows the finger: the contents go where it goes. */
	if (kwl_status_panel_view.press.drag != KWL_STATUS_DRAG_SCROLL || !kwl_status_panel_view.press.scrolls)
		return;
	kwl_status_scroll_to(server, kwl_status_panel_view.press.pane, kwl_status_panel_view.press.scroll - dy);
}

/* Moves the held slider to the pointer: the head's sets its value, a pane's tells its page. */
static void
status_slide(
	struct kwl_server *server,
	unsigned final)
{
	const struct kwl_status_page_ops *ops;
	const struct kwl_status_place *place;
	unsigned value;

	/* The slider held. */
	place = &kwl_status_panel_view.press.place;
	ops = kwl_status_panel_page_ops(server, kwl_status_panel_view.page);

	/* The head's slider gives the value under the pointer. */
	if (place->kind == KWL_STATUS_PLACE_HEAD_SLIDER) {
		value = kwl_status_slider_value(&place->rect, server->pointer_x);
		if (ops->head_slide != NULL)
			ops->head_slide(server, value, final);
		return;
	}

	/* A pane's slider follows the pointer from its own left. */
	if (ops->slide != NULL)
		ops->slide(server, &kwl_status_panel_view.press.item, server->pointer_x - place->rect.x, final);
}

/* Ends a slider's drag, if one is held, with the value under the pointer. */
static void
status_end_slide(
	struct kwl_server *server)
{
	/* Only a held slider. */
	if (!kwl_status_panel_view.press.active || !kwl_status_panel_view.press.sliding)
		return;

	/* Its last value. */
	status_slide(server, 1U);
	kwl_status_panel_view.press.sliding = 0U;
}

/*
 * Does what a place let go on (x from its left) does: a page's item its
 * page's work, a title or back or the battery their page, Settings, or the
 * head's control.
 */
void
kwl_status_act(
	struct kwl_server *server,
	const struct kwl_status_place *place,
	const struct kwl_status_item *item,
	int32_t x)
{
	const struct kwl_status_page_ops *ops;
	enum kwl_status_page back;

	/* The press is logged by the place's name. */
	printf("KWL STATUS act name=%s\n", place->name);
	ops = kwl_status_panel_page_ops(server, kwl_status_panel_view.page);

	/* Each kind of place. */
	switch (place->kind) {
	case KWL_STATUS_PLACE_ITEM:
		if (ops->act != NULL)
			ops->act(server, item, x);
		break;
	case KWL_STATUS_PLACE_TAB:
		kwl_status_move(server, (enum kwl_status_page)place->index, "tab");
		break;
	case KWL_STATUS_PLACE_BATTERY:
		kwl_status_move(server, KWL_STATUS_POWER, "item");
		break;
	case KWL_STATUS_PLACE_SETTINGS:
		kwl_status_panel_settings(server);
		break;
	case KWL_STATUS_PLACE_BACK:
		/* The top page it came from, else the controls. */
		back = kwl_status_panel_view.from;
		if (back >= KWL_STATUS_TOP_PAGES)
			back = KWL_STATUS_CONTROLS;
		kwl_status_move(server, back, "back");
		break;
	case KWL_STATUS_PLACE_HEAD:
		if (ops->head_act != NULL)
			ops->head_act(server);
		break;
	default:
		break;
	}
}

/*
 * Makes a pane's item's place of the popup, as it is on the plane.
 */
void
kwl_status_fill_place(
	struct kwl_status_place *place,
	unsigned pane,
	const struct kwl_status_item *listed,
	const struct kwl_status_rect *rect)
{
	/* The item's own, where it is drawn. */
	memset(place, 0, sizeof(*place));
	place->kind = KWL_STATUS_PLACE_ITEM;
	place->pane = pane;
	place->action = listed->action;
	place->index = listed->index;
	place->name = listed->name;
	place->rect = *rect;
}

/*
 * Tells whether a place can be used: a head's control only while its page
 * says so.
 */
int
kwl_status_place_usable(
	struct kwl_server *server,
	const struct kwl_status_place *place)
{
	const struct kwl_status_page_ops *ops;
	struct kwl_status_head head;

	/* Only the head's control can be out of use. */
	if (place->kind != KWL_STATUS_PLACE_HEAD && place->kind != KWL_STATUS_PLACE_HEAD_SLIDER)
		return 1;

	/* As the page says now. */
	memset(&head, 0, sizeof(head));
	ops = kwl_status_panel_page_ops(server, kwl_status_panel_view.page);
	if (ops->head != NULL)
		ops->head(server, &head);

	/* Succeeded: whether it can. */
	return (int)head.usable;
}

/*
 * Gives the pane under a point (a stacked page's view is its first); returns
 * 1 when there is one, else the first is given.
 */
int
kwl_status_pane_on(
	int32_t x,
	int32_t y,
	unsigned *pane)
{
	unsigned index;
	int inside;

	/* Stacked panes scroll as one. */
	*pane = 0U;
	if (kwl_status_panel_view.frame.stacked) {
		inside = status_in_rect(&kwl_status_panel_view.frame.view, x, y);
		return inside;
	}

	/* Each pane's card. */
	for (index = 0U; index < kwl_status_panel_view.frame.pane_count; index++) {
		inside = status_in_rect(&kwl_status_panel_view.frame.panes[index], x, y);
		if (inside) {
			*pane = index;
			return 1;
		}
	}

	/* On none. */
	return 0;
}

/*
 * Scrolls a pane to a value kept within it, drawing the popup again when it
 * moved.
 */
void
kwl_status_scroll_to(
	struct kwl_server *server,
	unsigned pane,
	int32_t value)
{
	/* Within what there is. */
	value = kwl_status_scroll_clamp(value, kwl_status_panel_view.frame.limits[pane]);
	if (value == kwl_status_panel_view.scroll[pane])
		return;

	/* Moved. */
	kwl_status_panel_view.scroll[pane] = value;
	kwl_status_panel_damage(server);
}

/*
 * Turns the page by a step: a top page to the one beside it, none past the
 * ends; a page under them only back, to where it came from.
 */
void
kwl_status_go_step(
	struct kwl_server *server,
	int step,
	const char *via)
{
	int target;

	/* A lower page goes back, when it was reached from a top one. */
	if (kwl_status_panel_view.page >= KWL_STATUS_TOP_PAGES) {
		if (step < 0 && kwl_status_panel_view.from < KWL_STATUS_TOP_PAGES)
			kwl_status_move(server, kwl_status_panel_view.from, via);
		return;
	}

	/* The top page beside, if there is one. */
	target = (int)kwl_status_panel_view.page + step;
	if (target < 0 || target >= (int)KWL_STATUS_TOP_PAGES)
		return;
	kwl_status_move(server, (enum kwl_status_page)target, via);
}

/*
 * Turns a slider or what takes the wheel by steps (up above 0): the head's
 * slider by 5 a step, a pane's place as its page does.
 */
static void
status_turn(
	struct kwl_server *server,
	const struct kwl_status_place *place,
	const struct kwl_status_item *item,
	int32_t steps)
{
	const struct kwl_status_page_ops *ops;
	struct kwl_status_head head;
	int32_t value;
	int usable;

	/* The page shown. */
	ops = kwl_status_panel_page_ops(server, kwl_status_panel_view.page);

	/* A pane's place is the page's. */
	if (place->kind != KWL_STATUS_PLACE_HEAD_SLIDER) {
		if (ops->wheel != NULL)
			ops->wheel(server, item, steps);
		kwl_status_panel_damage(server);
		return;
	}

	/* The head's slider from where it is now, only while it can be used. */
	usable = kwl_status_place_usable(server, place);
	if (!usable || ops->head == NULL || ops->head_slide == NULL)
		return;
	memset(&head, 0, sizeof(head));
	ops->head(server, &head);
	value = (int32_t)head.value + steps * STATUS_SLIDER_STEP;
	if (value < 0)
		value = 0;
	else if (value > 100)
		value = 100;
	ops->head_slide(server, (unsigned)value, 1U);
	kwl_status_panel_damage(server);
}

/*
 * Gives the place of the keyboard's order with a number (from 1): the panes'
 * places first, then the battery and the titles of a top page or the head's
 * control of a lower one, then Settings and back.  Returns 0 past the last.
 */
static int
status_focus_at(
	unsigned number,
	struct kwl_status_place *place,
	struct kwl_status_item *item)
{
	static const enum kwl_status_place_kind kinds[] = {
		KWL_STATUS_PLACE_BATTERY,
		KWL_STATUS_PLACE_TAB,
		KWL_STATUS_PLACE_HEAD,
		KWL_STATUS_PLACE_HEAD_SLIDER,
		KWL_STATUS_PLACE_SETTINGS,
		KWL_STATUS_PLACE_BACK
	};
	const struct kwl_status_list *list;
	struct kwl_status_area area;
	struct kwl_status_rect rect;
	unsigned index;
	unsigned kind;
	unsigned pane;

	/* A head's or a foot's place has no item. */
	memset(item, 0, sizeof(*item));

	/* The panes' places, in their lists' order. */
	for (pane = 0U; pane < kwl_status_panel_view.frame.pane_count; pane++) {
		list = &kwl_status_panel_view.lists[pane];
		if (number > list->count) {
			number -= list->count;
			continue;
		}
		*item = list->items[number - 1U];
		kwl_status_area_of(&kwl_status_panel_view.frame, kwl_status_panel_view.scroll, pane, &area);
		kwl_status_item_place(&area, item, &rect);
		kwl_status_fill_place(place, pane, item, &rect);
		return 1;
	}

	/* The head's or the foot's, kind by kind. */
	for (kind = 0U; kind < sizeof(kinds) / sizeof(kinds[0]); kind++) {
		for (index = 0U; index < kwl_status_panel_view.place_count; index++) {
			if (kwl_status_panel_view.places[index].kind != kinds[kind])
				continue;
			number--;
			if (number == 0U) {
				*place = kwl_status_panel_view.places[index];
				return 1;
			}
		}
	}

	/* Past the last. */
	return 0;
}

/*
 * Gives the number of the place in focus in the keyboard's order, or 0
 * without one.
 */
unsigned
kwl_status_focus_number(
	void)
{
	struct kwl_status_place place;
	struct kwl_status_item item;
	unsigned number;
	int found;
	int same;

	/* Without a focus there is no number. */
	if (!kwl_status_panel_view.focused)
		return 0U;

	/* The place that is the same one, wherever it is now. */
	for (number = 1U; ; number++) {
		found = status_focus_at(number, &place, &item);
		if (!found)
			return 0U;
		same = kwl_status_same_place(&kwl_status_panel_view.focus, &place);
		if (same)
			return number;
	}
}

/* Moves the keyboard's focus a place on or back, round at the ends, scrolling a pane's place into view. */
static void
status_focus_move(
	struct kwl_server *server,
	unsigned back)
{
	struct kwl_status_place place;
	struct kwl_status_item item;
	unsigned count;
	unsigned current;
	unsigned next;
	unsigned pane;

	/* How many places there are, and the one next to the focus. */
	count = kwl_status_panel_view.place_count;
	for (pane = 0U; pane < kwl_status_panel_view.frame.pane_count; pane++)
		count += kwl_status_panel_view.lists[pane].count;
	current = kwl_status_focus_number();
	next = kwl_status_focus_step(count, current, back);
	kwl_status_panel_damage(server);
	if (next == 0U) {
		kwl_status_panel_view.focused = 0U;
		return;
	}

	/* There. */
	status_focus_at(next, &place, &item);
	kwl_status_panel_view.focus = place;
	kwl_status_panel_view.focused = 1U;
	if (place.kind == KWL_STATUS_PLACE_ITEM)
		kwl_status_panel_reveal(server, place.pane, item.rect.y, item.rect.height);
}

/* Does the work of a key pressed while the popup is open (the page's own keys are taken already). */
static void
status_key(
	struct kwl_server *server,
	uint32_t key)
{
	/* The places as they are now, but not under a held press. */
	if (!kwl_status_panel_view.press.active)
		kwl_status_layout(server);

	/* Each key the popup knows; the others do nothing. */
	switch (key) {
	case STATUS_KEY_ESC:
		/* A page under a top one goes back, any other closes; the release is taken either way. */
		if (kwl_status_panel_view.page >= KWL_STATUS_TOP_PAGES && kwl_status_panel_view.from < KWL_STATUS_TOP_PAGES) {
			kwl_status_move(server, kwl_status_panel_view.from, "key");
		} else {
			kwl_status_close(server, "key");
		}
		kwl_bar_popups_esc_suppress();
		break;
	case STATUS_KEY_TAB:
		status_focus_move(server, server->modifiers & STATUS_MODIFIER_SHIFT);
		break;
	case STATUS_KEY_UP:
		status_focus_move(server, 1U);
		break;
	case STATUS_KEY_DOWN:
		status_focus_move(server, 0U);
		break;
	case STATUS_KEY_LEFT:
		status_key_sideways(server, 1U);
		break;
	case STATUS_KEY_RIGHT:
		status_key_sideways(server, 0U);
		break;
	case STATUS_KEY_PAGE_UP:
		status_key_page(server, 1U);
		break;
	case STATUS_KEY_PAGE_DOWN:
		status_key_page(server, 0U);
		break;
	case STATUS_KEY_ENTER:
	case STATUS_KEY_KP_ENTER:
	case STATUS_KEY_SPACE:
		status_key_press(server, key);
		break;
	default:
		break;
	}
}

/*
 * Left or Right: a slider in focus turns; without a focus a top page turns to
 * the one beside it; else the focus moves.
 */
static void
status_key_sideways(
	struct kwl_server *server,
	unsigned back)
{
	struct kwl_status_place place;
	struct kwl_status_item item;
	unsigned current;
	int step;

	/* Left is back. */
	step = 1;
	if (back != 0U)
		step = -1;

	/* A slider in focus. */
	current = kwl_status_focus_number();
	if (current != 0U) {
		status_focus_at(current, &place, &item);
		if (place.kind == KWL_STATUS_PLACE_HEAD_SLIDER || (item.flags & KWL_STATUS_ITEM_SLIDER) != 0U) {
			status_turn(server, &place, &item, step);
			return;
		}
	} else if (kwl_status_panel_view.page < KWL_STATUS_TOP_PAGES) {
		kwl_status_go_step(server, step, "key");
		return;
	}

	/* The focus a place on or back. */
	status_focus_move(server, back);
}

/*
 * PageUp or PageDown: a top page turns to the one beside it; a lower page
 * scrolls by what is seen the pane in focus, else the first that can.
 */
static void
status_key_page(
	struct kwl_server *server,
	unsigned back)
{
	struct kwl_status_place place;
	struct kwl_status_item item;
	struct kwl_status_area area;
	unsigned current;
	unsigned pane;
	int32_t seen;
	int step;

	/* Up is back. */
	step = 1;
	if (back != 0U)
		step = -1;
	if (kwl_status_panel_view.page < KWL_STATUS_TOP_PAGES) {
		kwl_status_go_step(server, step, "key");
		return;
	}

	/* The first pane that can scroll. */
	for (pane = 0U; pane + 1U < kwl_status_panel_view.frame.pane_count; pane++) {
		if (kwl_status_panel_view.frame.limits[pane] > 0)
			break;
	}

	/* The focus's pane instead, when it is in one. */
	current = kwl_status_focus_number();
	if (current != 0U) {
		status_focus_at(current, &place, &item);
		if (place.kind == KWL_STATUS_PLACE_ITEM)
			pane = place.pane;
	}

	/* By the height seen; stacked panes are one. */
	kwl_status_area_of(&kwl_status_panel_view.frame, kwl_status_panel_view.scroll, pane, &area);
	seen = area.height;
	if (kwl_status_panel_view.frame.stacked) {
		pane = 0U;
		seen = kwl_status_panel_view.frame.view.height;
	}
	kwl_status_scroll_to(server, pane, kwl_status_panel_view.scroll[pane] + step * seen);
}

/*
 * Enter or Space: what is in focus is pressed in its middle, a danger only by
 * Space; a slider has no press of its own.
 */
static void
status_key_press(
	struct kwl_server *server,
	uint32_t key)
{
	struct kwl_status_place place;
	struct kwl_status_item item;
	unsigned current;
	int usable;

	/* Only with a focus. */
	current = kwl_status_focus_number();
	if (current == 0U)
		return;
	status_focus_at(current, &place, &item);

	/* A slider turns with Left and Right alone, and what cannot be undone is Space's alone. */
	if (place.kind == KWL_STATUS_PLACE_HEAD_SLIDER || (item.flags & KWL_STATUS_ITEM_SLIDER) != 0U)
		return;
	if ((item.flags & KWL_STATUS_ITEM_DANGER) != 0U && key != STATUS_KEY_SPACE)
		return;

	/* A control that cannot be used does nothing. */
	usable = kwl_status_place_usable(server, &place);
	if (usable)
		kwl_status_act(server, &place, &item, place.rect.width / 2);
}
