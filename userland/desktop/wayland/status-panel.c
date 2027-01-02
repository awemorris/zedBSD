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
 * The frame here opens and closes the popup, moves between the pages, takes
 * the presses, draws the ground, the recording's band, the head and the foot,
 * and cuts each pane to its place.  What a pane shows and what its places do
 * are the page's (status-page.h); where everything stands is worked out by
 * the rules (status-rules.c).  The frame keeps no state of the widgets the
 * pages show.  The bars tell it where the pill is as they draw it
 * (draw_status in shell.c), one place for each output.
 *
 * A press on the pill again, a press outside the popup (which goes no
 * further) or Esc closes it.  The mouse and a finger reach it the same way:
 * a finger on the bar is followed as the pointer (touch.c, ROUTE_SHELL).
 * What a place does happens when the press is let go on it; a slider follows
 * from the press on.
 *
 * The frame also holds the bar's popups' rule that only one is open at a
 * time (kwl_bar_popups_*).
 */

#include "glass.h"
#include "menu.h"
#include "notify-view.h"
#include "record.h"
#include "status-page.h"
#include "userland/desktop/paths.h"
#include <keiland/keiland.h>

#include <stdio.h>
#include <string.h>

/* The evdev code of Esc. */
#define STATUS_KEY_ESC			1U

/* The shadow's drop, and how far the damage reaches beyond the popup for it. */
#define STATUS_SHADOW_DROP		6.0f
#define STATUS_DAMAGE_SIDE		40
#define STATUS_DAMAGE_ABOVE		34
#define STATUS_DAMAGE_BELOW		46

/* How much wider than itself a pane without a card is cut, for a slider's knob. */
#define STATUS_CUT_SPARE		2

/* The head: the back button, the title after it, the Settings button and what stands left of it. */
#define STATUS_BACK_SIDE		38
#define STATUS_BACK_RADIUS		12.0f
#define STATUS_TITLE_GAP		12
#define STATUS_TITLE_BASELINE		25
#define STATUS_HEAD_SETTINGS_WIDTH	92
#define STATUS_SETTINGS_HEIGHT		34
#define STATUS_SETTINGS_RADIUS		11.0f
#define STATUS_SETTINGS_ICON		16
#define STATUS_SETTINGS_GAP		6
#define STATUS_SETTINGS_PADDING		4
#define STATUS_CONTROL_GAP		12

/* The head's controls: a switch, a word, and a slider with its mute button. */
#define STATUS_SWITCH_WIDTH		52
#define STATUS_SWITCH_HEIGHT		32
#define STATUS_WORD_HEIGHT		34
#define STATUS_WORD_PADDING		12
#define STATUS_SLIDER_WIDTH		280
#define STATUS_SLIDER_LEAST		120
#define STATUS_MUTE_SIDE		34
#define STATUS_MUTE_GAP			8
#define STATUS_MUTE_ICON		20

/* The foot: the battery at the left, the pages' titles in the middle and the Settings button at the right. */
#define STATUS_BATTERY_WIDTH		104
#define STATUS_FOOT_SETTINGS_WIDTH	104
#define STATUS_FOOT_SETTINGS_NARROW	76
#define STATUS_TAB_GAP			26
#define STATUS_TAB_GAP_NARROW		12
#define STATUS_TAB_GAP_LEAST		8
#define STATUS_TAB_LINE			2
#define STATUS_FOOT_BASELINE		22

/* The battery's picture from the foot's left, its widths, and the gap to its charge. */
#define STATUS_BATTERY_LEFT		4
#define STATUS_BATTERY_PICTURE		25
#define STATUS_BATTERY_PLUGGED		38
#define STATUS_BATTERY_GAP		8

/* The recording's band: its mark's middle from the left, the words' start and baseline. */
#define STATUS_MARK_CENTRE		18
#define STATUS_MARK_WORDS		34
#define STATUS_MARK_BASELINE		20

/* The most places of the head and the foot: the battery, the three titles and Settings, or the head's four. */
#define STATUS_PLACES			5U

/* What a place that takes a press is: a pane's item, or one of the head's or the foot's. */
enum status_place_kind {
	STATUS_PLACE_ITEM,
	STATUS_PLACE_TAB,
	STATUS_PLACE_BATTERY,
	STATUS_PLACE_SETTINGS,
	STATUS_PLACE_BACK,
	STATUS_PLACE_HEAD,
	STATUS_PLACE_HEAD_SLIDER
};

/*
 * One place that takes a press, on the plane: its kind, the name the log
 * gives it, and for a pane's item its pane, what it does and to which thing
 * (a foot's title has its page as index).  A press and its release are on
 * the same place when all of these agree.
 */
struct status_place {
	enum status_place_kind kind;
	unsigned pane;
	unsigned action;
	unsigned index;
	const char *name;
	struct kwl_status_rect rect;
};

/*
 * A press held on a place: whether one is, whether it is a slider being
 * dragged, the place, and the pane's item as it was pressed (which the
 * slider's page follows).
 */
struct status_press {
	unsigned active;
	unsigned sliding;
	struct status_place place;
	struct kwl_status_item item;
};

/*
 * The popup's view: whether it is open, on which output's bar, the page
 * shown, the top page the back button leads to, how far the panes are
 * scrolled, where everything stands, the panes' places as their page listed
 * them, the head's and the foot's places, the head's control as it was laid
 * out, the foot's gap between its titles, the press held, a key of the
 * places last logged, and the pill's place on each output's bar (its left,
 * its bar's top, its width, and the right edge the popup lines up with, the
 * clock pill's), filled as the bars draw it.  The places are laid out before
 * each drawing and each press, never while a press is held, so that a
 * slider does not move under the pointer.  Only the event loop's thread
 * touches it.
 */
struct status_view {
	unsigned open;
	unsigned output;
	enum kwl_status_page page;
	enum kwl_status_page from;
	int32_t scroll[2];
	struct kwl_status_frame frame;
	struct kwl_status_list lists[2];
	struct status_place places[STATUS_PLACES];
	unsigned place_count;
	struct kwl_status_head head;
	int32_t tab_gap;
	struct status_press press;
	unsigned layout_key;
	struct kwl_plane_places islands;
	int32_t island_width[KWL_PLANE_SLOTS];
	int32_t island_right[KWL_PLANE_SLOTS];
};

/*
 * The one view of the popup.  It starts closed, placed on no output (all
 * zero), and lives as long as the compositor.
 */
static struct status_view status_view;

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
static void status_close(struct kwl_server *server, const char *via);
static void status_move(struct kwl_server *server, enum kwl_status_page page, const char *via);
static void status_start_page(struct kwl_server *server);
static void status_old_open(struct kwl_server *server, enum kwl_status_page page, unsigned slot);
static const struct kwl_status_page_ops *status_ops(struct kwl_server *server);
static void status_layout(struct kwl_server *server);
static void status_layout_head(struct kwl_server *server, const struct kwl_status_page_ops *ops);
static void status_layout_foot(struct kwl_server *server);
static void status_add_place(enum status_place_kind kind, unsigned index, const char *name, int32_t x, int32_t y, int32_t width, int32_t height);
static const struct status_place *status_find_place(enum status_place_kind kind, const char *name);
static void status_item_place(const struct kwl_status_area *area, const struct kwl_status_item *item, struct kwl_status_rect *rect);
static unsigned status_places_key(void);
static unsigned status_hash_text(unsigned hash, const char *text);
static unsigned status_hash_value(unsigned hash, int32_t value);
static void status_log_places(void);
static void status_log_item(const char *name, const struct kwl_status_rect *rect);
static int status_in_island(unsigned slot, int32_t x, int32_t y);
static int status_in_box(int32_t x, int32_t y);
static int status_in_rect(const struct kwl_status_rect *rect, int32_t x, int32_t y);
static int status_place_at(int32_t x, int32_t y, struct status_place *place, struct kwl_status_item *item);
static int status_same_place(const struct status_place *first, const struct status_place *second);
static void status_press(struct kwl_server *server);
static void status_release(struct kwl_server *server);
static void status_slide(struct kwl_server *server, unsigned final);
static void status_end_slide(struct kwl_server *server);
static void status_act(struct kwl_server *server, const struct status_place *place, const struct kwl_status_item *item);
static void status_draw_ground(struct kwl_server *server, struct kwl_list *command);
static void status_draw_mark(struct kwl_server *server, struct kwl_list *command);
static void status_draw_head(struct kwl_server *server, struct kwl_list *command);
static void status_draw_head_control(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_page_ops *ops);
static void status_draw_panes(struct kwl_server *server, struct kwl_list *command);
static void status_draw_foot(struct kwl_server *server, struct kwl_list *command);
static void status_draw_settings(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_rect *rect);
static void status_draw_card(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_rect *rect, float radius);
static unsigned status_accent(struct kwl_server *server, unsigned part, float alpha, float *colour);
static void status_cut(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_rect *rect, VkRect2D *saved);
static void status_uncut(struct kwl_server *server, struct kwl_list *command, const VkRect2D *saved);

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
	kwl_plane_place(&status_view.islands, slot, x, top);
	status_view.island_width[slot] = width;
	status_view.island_right[slot] = right;

	/* An open popup follows what shows in it (a controller that came or went). */
	if (status_view.open && slot == status_view.output && !status_view.press.active)
		status_layout(server);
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
	if (!status_view.open)
		return;
	if (status_view.output != server->view_output)
		return;

	/* The places as they are now, but not under a held press. */
	if (!status_view.press.active)
		status_layout(server);

	/* The popup, from its ground up. */
	status_draw_ground(server, command);
	status_draw_mark(server, command);
	status_draw_head(server, command);
	status_draw_panes(server, command);
	status_draw_foot(server, command);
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
	if (!status_view.open) {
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
		status_close(server, "island");
		return 1;
	}

	/* The places as they are now, but not under a held press. */
	if (!status_view.press.active)
		status_layout(server);

	/* A press outside the popup closes it and goes no further. */
	inside = status_in_box(server->pointer_x, server->pointer_y);
	if (!inside) {
		status_close(server, "outside");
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
 * value.  Returns 1 when the motion was the popup's.
 */
int
kwl_status_panel_motion(
	struct kwl_server *server)
{
	/* A closed popup does not follow the pointer. */
	if (!status_view.open)
		return 0;

	/* A slider follows the pointer, and only the popup is drawn again. */
	if (status_view.press.active && status_view.press.sliding) {
		status_slide(server, 0U);
		kwl_status_panel_damage(server);
	}

	/* Succeeded: the motion was the popup's. */
	return 1;
}

/*
 * Handles a key while the popup is open: Esc closes it, and the others are
 * the popup's too.  Returns 1 when the key was the popup's.
 */
int
kwl_status_panel_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	/* A closed popup takes no key. */
	if (!status_view.open)
		return 0;

	/* Esc, pressed, closes it and suppresses its matching release. */
	if (key == STATUS_KEY_ESC && state != 0U) {
		status_close(server, "key");
		kwl_bar_popups_esc_suppress();
	}

	/* Succeeded: the key was the popup's. */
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
	if (!status_view.open)
		return 0;
	popup = &status_view.frame.box;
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
	return (int)status_view.open;
}

/*
 * Dismisses the popup when open.
 */
void
kwl_status_panel_dismiss(
	struct kwl_server *server,
	const char *via)
{
	if (!status_view.open)
		return;
	status_close(server, via);
}

/*
 * Returns the output slot the popup is open on, or KWL_PLANE_SLOTS.
 */
unsigned
kwl_status_panel_open_output(
	void)
{
	if (!status_view.open)
		return KWL_PLANE_SLOTS;
	return status_view.output;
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
	if (status_view.open) {
		status_move(server, page, via);
		return;
	}

	/* Under the pill of that bar, else of the anchor's; without either there is nowhere to open. */
	placed = 0;
	if (slot < KWL_PLANE_SLOTS)
		placed = kwl_plane_placed(&status_view.islands, slot, &left, &top);
	if (!placed) {
		slot = KWL_PLANE_ANCHOR;
		placed = kwl_plane_placed(&status_view.islands, slot, &left, &top);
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
	if (!status_view.open) {
		kwl_status_panel_open_page(server, server->pointer_output, page, via);
		return;
	}

	/* The controls' call, or the shown page's, closes. */
	if (page == KWL_STATUS_CONTROLS || page == status_view.page) {
		status_close(server, via);
		return;
	}

	/* Another page: move to it. */
	status_move(server, page, via);
}

/*
 * Takes the open popup to a page, as a place of a page asks.
 */
void
kwl_status_panel_go(
	struct kwl_server *server,
	enum kwl_status_page page)
{
	status_move(server, page, "item");
}

/*
 * Tells whether the popup is open on a page.
 */
int
kwl_status_panel_showing(
	enum kwl_status_page page)
{
	/* Open, on that page. */
	if (!status_view.open)
		return 0;
	if (status_view.page != page)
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
 * Asks for the open popup, with its shadow, to be drawn again.
 */
void
kwl_status_panel_damage(
	struct kwl_server *server)
{
	const struct kwl_status_rect *popup;

	/* Nothing to draw while closed. */
	if (!status_view.open)
		return;

	/* The popup and what its shadow covers. */
	popup = &status_view.frame.box;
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
 * Scrolls a pane so that a part of its contents is seen.  The popup does not
 * scroll yet, so this does nothing.
 */
void
kwl_status_panel_reveal(
	struct kwl_server *server,
	unsigned pane,
	int32_t y,
	int32_t height)
{
	(void)server;
	(void)pane;
	(void)y;
	(void)height;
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
	if (status_view.open && status_view.page >= KWL_STATUS_TOP_PAGES) {
		ops = status_ops(server);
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
	placed = kwl_plane_placed(&status_view.islands, server->pointer_output, &left, &top);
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
	if (status_view.open)
		status_close(server, "other");

	/* Open on that output and page. */
	status_view.open = 1U;
	status_view.output = slot;
	status_view.page = page;
	status_view.from = KWL_STATUS_PAGES;
	status_start_page(server);
	server->dirty = 1;

	/* Where it opened and whether its sound's controls act (none without a sound device), for the tests. */
	kwl_volume_panel_state(&value, &muted, &sound);
	ops = status_ops(server);
	popup = &status_view.frame.box;
	printf("KWL STATUS panel open output=%u x=%d y=%d width=%d height=%d sound=%d page=%s via=%s\n", slot, popup->x, popup->y, popup->width, popup->height, sound, ops->word, via);
	status_log_places();
}

/* Closes the popup, a dragged slider ending with its value and the page told. */
static void
status_close(
	struct kwl_server *server,
	const char *via)
{
	const struct kwl_status_page_ops *ops;

	/* A drag in progress ends with its value. */
	status_end_slide(server);

	/* The page goes. */
	ops = status_ops(server);
	if (ops->closed != NULL)
		ops->closed(server);

	/* Closed, nothing held. */
	status_view.open = 0U;
	status_view.press.active = 0U;
	server->dirty = 1;
	printf("KWL STATUS panel close via=%s\n", via);
}

/*
 * Takes the open popup from its page to another.  Going down from a top page
 * remembers it for the back button; a page not there yet closes the popup
 * and opens its own.
 */
static void
status_move(
	struct kwl_server *server,
	enum kwl_status_page page,
	const char *via)
{
	const struct kwl_status_page_ops *ops;
	unsigned slot;

	/* Only an open popup moves, to a page there is a name for, other than its own. */
	if (!status_view.open)
		return;
	if (page >= KWL_STATUS_PAGES)
		return;
	if (page == status_view.page)
		return;

	/* A page not there yet: its own popup instead. */
	if (status_pages[page] == NULL) {
		slot = status_view.output;
		status_close(server, "item");
		status_old_open(server, page, slot);
		return;
	}

	/* The old page goes, a dragged slider ending first. */
	status_end_slide(server);
	ops = status_ops(server);
	if (ops->closed != NULL)
		ops->closed(server);

	/* Where the back button leads: the top page left, or none on a top page. */
	if (page < KWL_STATUS_TOP_PAGES) {
		status_view.from = KWL_STATUS_PAGES;
	} else if (status_view.page < KWL_STATUS_TOP_PAGES) {
		status_view.from = status_view.page;
	}

	/* The new page comes. */
	status_view.page = page;
	status_start_page(server);
	server->dirty = 1;
	ops = status_ops(server);
	printf("KWL STATUS page name=%s via=%s\n", ops->word, via);
	status_log_places();
}

/* Starts the page shown: nothing scrolled or held, the page told, and its places laid out (the caller logs them). */
static void
status_start_page(
	struct kwl_server *server)
{
	const struct kwl_status_page_ops *ops;

	/* From its start. */
	status_view.scroll[0] = 0;
	status_view.scroll[1] = 0;
	memset(&status_view.press, 0, sizeof(status_view.press));
	status_view.layout_key = 0U;

	/* The page hears it is here, and its places are listed. */
	ops = status_ops(server);
	if (ops->opened != NULL)
		ops->opened(server);
	status_layout(server);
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

/* Gives the shown page's functions: without cloud storage the second page is the notifications alone. */
static const struct kwl_status_page_ops *
status_ops(
	struct kwl_server *server)
{
	int width;

	/* The second page has its cloud only with cloud storage. */
	if (status_view.page == KWL_STATUS_NEWS) {
		width = kwl_online_bar_width(server);
		if (width <= 0)
			return &kwl_status_news_alone_page;
	}

	/* The page's own. */
	return status_pages[status_view.page];
}

/*
 * Lays the popup out on its output: the panes' places as the page lists
 * them, then where everything stands, under the bar with its right edge at
 * the clock pill's, then the head's and the foot's places.  Places that
 * moved are logged again.
 */
static void
status_layout(
	struct kwl_server *server)
{
	const struct kwl_status_page_ops *ops;
	struct kwl_status_shape shape;
	struct kwl_plane_rect output;
	unsigned recording;
	unsigned pane;
	unsigned panes;
	unsigned key;
	int32_t island_x;
	int32_t top;
	int32_t width;
	int32_t contents;
	int placed;

	/* The output, and the bar on it (without its pill yet, the output's top). */
	(void)kwl_output_rect(server, status_view.output, &output);
	placed = kwl_plane_placed(&status_view.islands, status_view.output, &island_x, &top);
	if (!placed)
		top = output.y;

	/* What the popup's place is worked out from. */
	ops = status_ops(server);
	memset(&shape, 0, sizeof(shape));
	shape.output.x = output.x;
	shape.output.y = output.y;
	shape.output.width = (int32_t)output.width;
	shape.output.height = (int32_t)output.height;
	shape.top = top + KWL_GLASS_BAR;
	if (placed)
		shape.right = status_view.island_right[status_view.output];
	if (status_view.page < KWL_STATUS_TOP_PAGES)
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
		status_view.lists[pane].count = 0U;
		status_view.lists[pane].height = 0;
		if (pane >= panes || ops->layout == NULL)
			continue;
		contents = kwl_status_contents_width(width, shape.split, shape.cards, pane);
		ops->layout(server, pane, contents, &status_view.lists[pane]);
		shape.heights[pane] = status_view.lists[pane].height;
	}

	/* Where everything stands, the scroll kept within what there is. */
	kwl_status_place(&status_view.frame, &shape);
	for (pane = 0U; pane < 2U; pane++)
		status_view.scroll[pane] = kwl_status_scroll_clamp(status_view.scroll[pane], status_view.frame.limits[pane]);

	/* The head's places on a lower page, the foot's on a top one. */
	status_view.place_count = 0U;
	status_layout_head(server, ops);
	status_layout_foot(server);

	/* Places that moved are logged again (the opening logs them itself). */
	key = status_places_key();
	if (key != status_view.layout_key) {
		if (status_view.layout_key != 0U)
			status_log_places();
		status_view.layout_key = key;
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
	memset(&status_view.head, 0, sizeof(status_view.head));
	head = &status_view.frame.head;
	if (head->height == 0)
		return;

	/* Back and Settings. */
	status_add_place(STATUS_PLACE_BACK, 0U, "back", head->x, head->y, STATUS_BACK_SIDE, STATUS_BACK_SIDE);
	settings_x = head->x + head->width - STATUS_HEAD_SETTINGS_WIDTH;
	status_add_place(STATUS_PLACE_SETTINGS, 0U, "settings", settings_x, head->y + (head->height - STATUS_SETTINGS_HEIGHT) / 2, STATUS_HEAD_SETTINGS_WIDTH, STATUS_SETTINGS_HEIGHT);

	/* The page's control, as it is now. */
	if (ops->head != NULL)
		ops->head(server, &status_view.head);
	right = settings_x - STATUS_CONTROL_GAP;

	/* Each kind of control ends left of Settings. */
	switch (status_view.head.kind) {
	case KWL_STATUS_HEAD_SWITCH:
		status_add_place(STATUS_PLACE_HEAD, 0U, "head", right - STATUS_SWITCH_WIDTH, head->y + (head->height - STATUS_SWITCH_HEIGHT) / 2, STATUS_SWITCH_WIDTH, STATUS_SWITCH_HEIGHT);
		break;
	case KWL_STATUS_HEAD_WORD:
		if (status_view.head.word == NULL)
			break;
		width = glass_text_width(server, SIZE_BAR, status_view.head.word) + STATUS_WORD_PADDING;
		status_add_place(STATUS_PLACE_HEAD, 0U, "head", right - width, head->y + (head->height - STATUS_WORD_HEIGHT) / 2, width, STATUS_WORD_HEIGHT);
		break;
	case KWL_STATUS_HEAD_SLIDER:
		/* The room between the title and Settings. */
		title_end = head->x + STATUS_BACK_SIDE + STATUS_TITLE_GAP;
		if (ops->title != NULL) {
			title = ops->title();
			title_end += glass_text_width(server, SIZE_TITLE, title);
		}
		room = right - title_end - STATUS_CONTROL_GAP;
		width = STATUS_SLIDER_WIDTH;
		if (width > room)
			width = room;
		if (width < STATUS_SLIDER_LEAST)
			break;

		/* The mute button, then the track. */
		x = right - width;
		status_add_place(STATUS_PLACE_HEAD, 0U, "head-mute", x, head->y + (head->height - STATUS_MUTE_SIDE) / 2, STATUS_MUTE_SIDE, STATUS_MUTE_SIDE);
		x += STATUS_MUTE_SIDE + STATUS_MUTE_GAP;
		status_add_place(STATUS_PLACE_HEAD_SLIDER, 0U, "head-slider", x, head->y + (head->height - KWL_STATUS_KNOB) / 2, right - x, KWL_STATUS_KNOB);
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
	enum kwl_status_page shown;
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
	foot = &status_view.frame.foot;
	if (foot->height == 0)
		return;

	/* The battery, on a machine with one. */
	if (server->power.percent >= 0)
		status_add_place(STATUS_PLACE_BATTERY, 0U, "battery-more", foot->x, foot->y, STATUS_BATTERY_WIDTH, foot->height);

	/* Settings, narrower on a narrow popup. */
	settings_width = STATUS_FOOT_SETTINGS_WIDTH;
	gap = STATUS_TAB_GAP;
	if (status_view.frame.box.width < KWL_STATUS_NARROW) {
		settings_width = STATUS_FOOT_SETTINGS_NARROW;
		gap = STATUS_TAB_GAP_NARROW;
	}
	right = foot->x + foot->width - settings_width;
	status_add_place(STATUS_PLACE_SETTINGS, 0U, "settings", right, foot->y, settings_width, foot->height);

	/* The titles as they would be for each page (the second named as it is without cloud storage). */
	shown = status_view.page;
	words = 0;
	for (page = 0U; page < KWL_STATUS_TOP_PAGES; page++) {
		status_view.page = (enum kwl_status_page)page;
		ops = status_ops(server);
		title = ops->title();
		widths[page] = glass_text_width(server, SIZE_BAR, title);
		words += widths[page];
	}
	status_view.page = shown;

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
	status_view.tab_gap = gap;

	/* The titles in the middle. */
	x = left + (room - words - 2 * gap) / 2;
	for (page = 0U; page < KWL_STATUS_TOP_PAGES; page++) {
		status_add_place(STATUS_PLACE_TAB, page, status_tab_names[page], x - gap / 2, foot->y, widths[page] + gap, foot->height);
		x += widths[page] + gap;
	}
}

/* Adds a place of the head or the foot. */
static void
status_add_place(
	enum status_place_kind kind,
	unsigned index,
	const char *name,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	struct status_place *place;

	/* No room. */
	if (status_view.place_count >= STATUS_PLACES)
		return;

	/* What it is, and where. */
	place = &status_view.places[status_view.place_count++];
	memset(place, 0, sizeof(*place));
	place->kind = kind;
	place->index = index;
	place->name = name;
	place->rect.x = x;
	place->rect.y = y;
	place->rect.width = width;
	place->rect.height = height;
}

/* Finds a place of the head or the foot by what it is and its name, or NULL. */
static const struct status_place *
status_find_place(
	enum status_place_kind kind,
	const char *name)
{
	const struct status_place *place;
	unsigned index;
	int differs;

	/* Each place. */
	for (index = 0U; index < status_view.place_count; index++) {
		place = &status_view.places[index];
		if (place->kind != kind)
			continue;
		differs = strcmp(place->name, name);
		if (differs == 0)
			return place;
	}

	/* Not there. */
	return NULL;
}

/* Gives a pane's item's place on the plane. */
static void
status_item_place(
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
	hash = status_hash_value(2166136261U, (int32_t)status_view.page);
	hash = status_hash_value(hash, status_view.frame.box.x);
	hash = status_hash_value(hash, status_view.frame.box.y);
	hash = status_hash_value(hash, status_view.frame.box.width);
	hash = status_hash_value(hash, status_view.frame.box.height);

	/* The head's and the foot's places. */
	for (index = 0U; index < status_view.place_count; index++) {
		hash = status_hash_text(hash, status_view.places[index].name);
		hash = status_hash_value(hash, status_view.places[index].rect.x);
		hash = status_hash_value(hash, status_view.places[index].rect.y);
		hash = status_hash_value(hash, status_view.places[index].rect.width);
	}

	/* The panes' places. */
	for (pane = 0U; pane < status_view.frame.pane_count; pane++) {
		kwl_status_area_of(&status_view.frame, status_view.scroll, pane, &area);
		for (index = 0U; index < status_view.lists[pane].count; index++) {
			item = &status_view.lists[pane].items[index];
			status_item_place(&area, item, &rect);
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
	for (pane = 0U; pane < status_view.frame.pane_count; pane++) {
		kwl_status_area_of(&status_view.frame, status_view.scroll, pane, &area);
		for (index = 0U; index < status_view.lists[pane].count; index++) {
			item = &status_view.lists[pane].items[index];
			status_item_place(&area, item, &rect);
			if (rect.y + rect.height <= area.top)
				continue;
			if (rect.y >= area.top + area.height)
				continue;
			status_log_item(item->name, &rect);
		}
	}

	/* The head's or the foot's. */
	for (index = 0U; index < status_view.place_count; index++)
		status_log_item(status_view.places[index].name, &status_view.places[index].rect);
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
	placed = kwl_plane_placed(&status_view.islands, slot, &left, &top);
	if (!placed)
		return 0;

	/* Within its width and the bar's height. */
	if (x < left || x >= left + status_view.island_width[slot])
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
	inside = status_in_rect(&status_view.frame.box, x, y);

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
static int
status_place_at(
	int32_t x,
	int32_t y,
	struct status_place *place,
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
	for (index = 0U; index < status_view.place_count; index++) {
		inside = status_in_rect(&status_view.places[index].rect, x, y);
		if (inside) {
			*place = status_view.places[index];
			return 1;
		}
	}

	/* Each pane's, only where it is seen. */
	for (pane = 0U; pane < status_view.frame.pane_count; pane++) {
		kwl_status_area_of(&status_view.frame, status_view.scroll, pane, &area);
		if (y < area.top || y >= area.top + area.height)
			continue;
		for (index = status_view.lists[pane].count; index > 0U; index--) {
			listed = &status_view.lists[pane].items[index - 1U];
			status_item_place(&area, listed, &rect);
			inside = status_in_rect(&rect, x, y);
			if (!inside)
				continue;
			memset(place, 0, sizeof(*place));
			place->kind = STATUS_PLACE_ITEM;
			place->pane = pane;
			place->action = listed->action;
			place->index = listed->index;
			place->name = listed->name;
			place->rect = rect;
			*item = *listed;
			return 1;
		}
	}

	/* No place there. */
	return 0;
}

/* Tells whether two places are the same one. */
static int
status_same_place(
	const struct status_place *first,
	const struct status_place *second)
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
 * Takes a left press on a place of the popup: it is held until let go, and a
 * slider (a pane's, or the head's) follows from now on.  A head's control
 * that cannot be used takes no press.
 */
static void
status_press(
	struct kwl_server *server)
{
	const struct kwl_status_page_ops *ops;
	struct status_place place;
	struct kwl_status_item item;
	struct kwl_status_head head;
	int found;

	/* A press whose release never came ends first. */
	status_end_slide(server);
	status_view.press.active = 0U;
	status_layout(server);

	/* Only on a place. */
	found = status_place_at(server->pointer_x, server->pointer_y, &place, &item);
	if (!found)
		return;

	/* The head's control only while it can be used. */
	if (place.kind == STATUS_PLACE_HEAD || place.kind == STATUS_PLACE_HEAD_SLIDER) {
		memset(&head, 0, sizeof(head));
		ops = status_ops(server);
		if (ops->head != NULL)
			ops->head(server, &head);
		if (!head.usable)
			return;
	}

	/* Held. */
	status_view.press.active = 1U;
	status_view.press.sliding = 0U;
	status_view.press.place = place;
	status_view.press.item = item;

	/* A slider follows from the press. */
	if (place.kind == STATUS_PLACE_HEAD_SLIDER || (item.flags & KWL_STATUS_ITEM_SLIDER) != 0U) {
		status_view.press.sliding = 1U;
		printf("KWL STATUS act name=%s\n", place.name);
		status_slide(server, 0U);
		kwl_status_panel_damage(server);
	}
}

/* Ends a held press: a slider with its value, a place let go on itself with what it does. */
static void
status_release(
	struct kwl_server *server)
{
	struct status_place place;
	struct kwl_status_item item;
	int found;
	int same;

	/* Nothing held. */
	if (!status_view.press.active)
		return;

	/* A dragged slider ends where the pointer is. */
	if (status_view.press.sliding) {
		status_end_slide(server);
		status_view.press.active = 0U;
		kwl_status_panel_damage(server);
		return;
	}

	/* Only let go on the same place does it act. */
	found = status_place_at(server->pointer_x, server->pointer_y, &place, &item);
	status_view.press.active = 0U;
	if (!found)
		return;
	same = status_same_place(&status_view.press.place, &place);
	if (same)
		status_act(server, &place, &item);
}

/* Moves the held slider to the pointer: the head's sets its value, a pane's tells its page. */
static void
status_slide(
	struct kwl_server *server,
	unsigned final)
{
	const struct kwl_status_page_ops *ops;
	const struct status_place *place;
	unsigned value;

	/* The slider held. */
	place = &status_view.press.place;
	ops = status_ops(server);

	/* The head's slider gives the value under the pointer. */
	if (place->kind == STATUS_PLACE_HEAD_SLIDER) {
		value = kwl_status_slider_value(&place->rect, server->pointer_x);
		if (ops->head_slide != NULL)
			ops->head_slide(server, value, final);
		return;
	}

	/* A pane's slider follows the pointer from its own left. */
	if (ops->slide != NULL)
		ops->slide(server, &status_view.press.item, server->pointer_x - place->rect.x, final);
}

/* Ends a slider's drag, if one is held, with the value under the pointer. */
static void
status_end_slide(
	struct kwl_server *server)
{
	/* Only a held slider. */
	if (!status_view.press.active || !status_view.press.sliding)
		return;

	/* Its last value. */
	status_slide(server, 1U);
	status_view.press.sliding = 0U;
}

/* Does what a place let go on does: a page's item its page's work, a title or back or the battery their page, Settings, or the head's control. */
static void
status_act(
	struct kwl_server *server,
	const struct status_place *place,
	const struct kwl_status_item *item)
{
	const struct kwl_status_page_ops *ops;
	enum kwl_status_page back;

	/* The press is logged by the place's name. */
	printf("KWL STATUS act name=%s\n", place->name);
	ops = status_ops(server);

	/* Each kind of place. */
	switch (place->kind) {
	case STATUS_PLACE_ITEM:
		if (ops->act != NULL)
			ops->act(server, item, server->pointer_x - place->rect.x);
		break;
	case STATUS_PLACE_TAB:
		status_move(server, (enum kwl_status_page)place->index, "tab");
		break;
	case STATUS_PLACE_BATTERY:
		status_move(server, KWL_STATUS_POWER, "item");
		break;
	case STATUS_PLACE_SETTINGS:
		kwl_status_panel_settings(server);
		break;
	case STATUS_PLACE_BACK:
		/* The top page it came from, else the controls. */
		back = status_view.from;
		if (back >= KWL_STATUS_TOP_PAGES)
			back = KWL_STATUS_CONTROLS;
		status_move(server, back, "back");
		break;
	case STATUS_PLACE_HEAD:
		if (ops->head_act != NULL)
			ops->head_act(server);
		break;
	default:
		break;
	}
}

/* Draws the popup's shadow, as the bar's other popups cast it, and its glass, as white as theirs. */
static void
status_draw_ground(
	struct kwl_server *server,
	struct kwl_list *command)
{
	const struct kwl_status_rect *popup;
	struct glass_shape shape;

	/* The shadow. */
	popup = &status_view.frame.box;
	glass_shape_init(&shape, (float)popup->x, (float)popup->y + STATUS_SHADOW_DROP, (float)popup->width, (float)popup->height);
	shape.quad[0] -= 40.0f;
	shape.quad[1] -= 40.0f;
	shape.quad[2] += 80.0f;
	shape.quad[3] += 80.0f;
	shape.mode = MODE_SHADOW;
	shape.radius = (float)KWL_STATUS_RADIUS;
	shape.soft = 18.0f;
	shape.color[0] = 0.10f;
	shape.color[1] = 0.18f;
	shape.color[2] = 0.35f;
	shape.color[3] = 0.24f;
	glass_shape_draw(server, command, &shape);

	/* The glass. */
	glass_shape_init(&shape, (float)popup->x, (float)popup->y, (float)popup->width, (float)popup->height);
	shape.mode = MODE_GLASS;
	shape.radius = (float)KWL_STATUS_RADIUS;
	shape.color[0] = 1.0f;
	shape.color[1] = 1.0f;
	shape.color[2] = 1.0f;
	shape.color[3] = 0.86f;
	shape.edge = 0.85f;
	glass_shape_draw(server, command, &shape);
}

/* Draws the recording's band: the mark the bar shows and what is being recorded, in one line. */
static void
status_draw_mark(
	struct kwl_server *server,
	struct kwl_list *command)
{
	const struct kwl_status_rect *mark;
	const char *microphone;
	const char *sound;
	char words[256];
	unsigned recording;
	float centre;
	float middle;

	/* Only while something is recorded. */
	mark = &status_view.frame.mark;
	if (mark->height == 0)
		return;
	recording = kwl_recording_bar_state();

	/* The band. */
	status_draw_card(server, command, mark, (float)KWL_STATUS_CARD_RADIUS);

	/* The microphone's picture while it is used (whether or not the sound is recorded too), else the sound's. */
	centre = (float)(mark->x + STATUS_MARK_CENTRE);
	middle = (float)(mark->y + mark->height / 2);
	if ((recording & KWL_RECORDING_MICROPHONE) != 0U) {
		kwl_record_draw_microphone(server, command, centre, middle);
	} else {
		kwl_record_draw_dot(server, command, centre, middle);
	}

	/* What is recorded. */
	microphone = kl_tr("The microphone is in use");
	sound = kl_tr("The sound of this device is being recorded");
	if ((recording & KWL_RECORDING_MICROPHONE) == 0U) {
		(void)snprintf(words, sizeof(words), "%s", sound);
	} else if ((recording & KWL_RECORDING_SOUND) == 0U) {
		(void)snprintf(words, sizeof(words), "%s", microphone);
	} else {
		(void)snprintf(words, sizeof(words), "%s \xc2\xb7 %s", microphone, sound);
	}
	glass_draw_text(server, command, SIZE_BAR, mark->x + STATUS_MARK_WORDS, mark->y + STATUS_MARK_BASELINE, words, mark->width - STATUS_MARK_WORDS - STATUS_MARK_CENTRE / 2, kwl_status_ink);
}

/* Draws a lower page's head: back, the title, the page's control and Settings. */
static void
status_draw_head(
	struct kwl_server *server,
	struct kwl_list *command)
{
	const struct kwl_status_page_ops *ops;
	const struct status_place *back;
	const struct status_place *settings;
	const struct status_place *control;
	const char *title;
	float accent[4];
	unsigned kept;
	int32_t title_x;
	int32_t limit;

	/* Only a lower page has a head. */
	if (status_view.frame.head.height == 0)
		return;
	ops = status_ops(server);

	/* Back, a card with its mark. */
	back = status_find_place(STATUS_PLACE_BACK, "back");
	settings = status_find_place(STATUS_PLACE_SETTINGS, "settings");
	if (back == NULL || settings == NULL)
		return;
	status_draw_card(server, command, &back->rect, STATUS_BACK_RADIUS);
	kept = status_accent(server, KWL_ACCENT_TEXT, 1.0f, accent);
	glass_draw_text_centred(server, command, SIZE_TITLE, back->rect.x + back->rect.width / 2, back->rect.y + STATUS_TITLE_BASELINE, "\xe2\x80\xb9", back->rect.width, accent);
	kwl_accent_done(server, kept);

	/* The title, cut before the control or Settings. */
	control = status_find_place(STATUS_PLACE_HEAD, "head-mute");
	if (control == NULL)
		control = status_find_place(STATUS_PLACE_HEAD, "head");
	if (control == NULL)
		control = settings;
	title_x = back->rect.x + back->rect.width + STATUS_TITLE_GAP;
	limit = control->rect.x - STATUS_CONTROL_GAP - title_x;
	if (ops->title != NULL) {
		title = ops->title();
		glass_draw_text(server, command, SIZE_TITLE, title_x, status_view.frame.head.y + STATUS_TITLE_BASELINE, title, limit, kwl_status_ink);
	}

	/* The control and Settings. */
	status_draw_head_control(server, command, ops);
	status_draw_settings(server, command, &settings->rect);
}

/* Draws the head's control as it is now, faint when it cannot be used. */
static void
status_draw_head_control(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_page_ops *ops)
{
	const struct status_place *place;
	struct kwl_status_head head;
	float accent[4];
	float alpha;
	unsigned icon;
	unsigned kept;

	/* The control's state now. */
	if (ops->head == NULL)
		return;
	memset(&head, 0, sizeof(head));
	ops->head(server, &head);
	alpha = 1.0f;
	if (!head.usable)
		alpha = 0.35f;

	/* A switch, or a word in the accent. */
	place = status_find_place(STATUS_PLACE_HEAD, "head");
	if (place != NULL && head.kind == KWL_STATUS_HEAD_SWITCH)
		kwl_status_draw_switch(server, command, place->rect.x, place->rect.y, head.on, head.usable);
	if (place != NULL && head.kind == KWL_STATUS_HEAD_WORD && head.word != NULL) {
		kept = status_accent(server, KWL_ACCENT_TEXT, alpha, accent);
		glass_draw_text(server, command, SIZE_BAR, place->rect.x + STATUS_WORD_PADDING / 2, place->rect.y + STATUS_FOOT_BASELINE, head.word, place->rect.width - STATUS_WORD_PADDING, accent);
		kwl_accent_done(server, kept);
	}

	/* A slider's mute button. */
	place = status_find_place(STATUS_PLACE_HEAD, "head-mute");
	if (place != NULL) {
		icon = GLASS_ICON_VOLUME_2;
		if (head.muted)
			icon = GLASS_ICON_VOLUME_MUTED;
		kept = status_accent(server, KWL_ACCENT_TEXT, alpha, accent);
		glass_draw_icon(server, command, icon, place->rect.x + (place->rect.width - STATUS_MUTE_ICON) / 2, place->rect.y + (place->rect.height - STATUS_MUTE_ICON) / 2, STATUS_MUTE_ICON, accent);
		kwl_accent_done(server, kept);
	}

	/* The slider's track. */
	place = status_find_place(STATUS_PLACE_HEAD_SLIDER, "head-slider");
	if (place != NULL)
		kwl_status_draw_slider(server, command, &place->rect, head.value, head.usable);
}

/* Draws the panes: each one's card, and its contents cut to their place. */
static void
status_draw_panes(
	struct kwl_server *server,
	struct kwl_list *command)
{
	const struct kwl_status_page_ops *ops;
	struct kwl_status_area area;
	struct kwl_status_rect card;
	struct kwl_status_rect cut;
	VkRect2D saved;
	int32_t spare;
	unsigned pane;

	ops = status_ops(server);
	for (pane = 0U; pane < status_view.frame.pane_count; pane++) {
		kwl_status_area_of(&status_view.frame, status_view.scroll, pane, &area);

		/* The card, moved and cut to the view when the panes are stacked and scroll as one. */
		if (ops->cards) {
			card = status_view.frame.panes[pane];
			if (status_view.frame.stacked) {
				card.y -= status_view.scroll[0];
				status_cut(server, command, &status_view.frame.view, &saved);
				status_draw_card(server, command, &card, (float)KWL_STATUS_CARD_RADIUS);
				status_uncut(server, command, &saved);
			} else {
				status_draw_card(server, command, &card, (float)KWL_STATUS_CARD_RADIUS);
			}
		}

		/* The contents, cut; without a card a little wider, for a slider's knob. */
		if (area.height <= 0 || ops->draw == NULL)
			continue;
		spare = 0;
		if (!ops->cards)
			spare = STATUS_CUT_SPARE;
		cut.x = area.x - spare;
		cut.y = area.top - spare;
		cut.width = area.width + 2 * spare;
		cut.height = area.height + 2 * spare;
		status_cut(server, command, &cut, &saved);
		ops->draw(server, command, pane, &area, &status_view.lists[pane]);
		status_uncut(server, command, &saved);
	}
}

/* Draws a top page's foot: the battery, the three pages' titles with the shown one marked, and Settings. */
static void
status_draw_foot(
	struct kwl_server *server,
	struct kwl_list *command)
{
	const struct kwl_status_page_ops *ops;
	const struct status_place *place;
	const struct status_place *settings;
	const char *title;
	enum kwl_status_page shown;
	char percent[16];
	float accent[4];
	float line[4];
	unsigned plugged;
	unsigned page;
	unsigned kept;
	int32_t x;
	int32_t width;

	/* Only a top page has a foot. */
	if (status_view.frame.foot.height == 0)
		return;

	/* The battery's picture and charge, on a machine with one. */
	place = status_find_place(STATUS_PLACE_BATTERY, "battery-more");
	if (place != NULL) {
		plugged = kwl_shell_battery_plugged(server);
		x = place->rect.x + STATUS_BATTERY_LEFT;
		kept = status_accent(server, KWL_ACCENT_TEXT, 1.0f, accent);
		glass_draw_battery(server, command, x, place->rect.y + place->rect.height / 2, server->power.percent, plugged, accent);
		kwl_accent_done(server, kept);
		width = STATUS_BATTERY_PICTURE;
		if (plugged != 0U)
			width = STATUS_BATTERY_PLUGGED;
		x += width + STATUS_BATTERY_GAP;
		(void)snprintf(percent, sizeof(percent), "%d%%", server->power.percent);
		glass_draw_text(server, command, SIZE_BAR, x, place->rect.y + STATUS_FOOT_BASELINE, percent, place->rect.x + place->rect.width - x, kwl_status_soft);
	}

	/* The titles, the shown page's in the accent with a line under it. */
	shown = status_view.page;
	for (page = 0U; page < KWL_STATUS_TOP_PAGES; page++) {
		place = status_find_place(STATUS_PLACE_TAB, status_tab_names[page]);
		if (place == NULL)
			continue;
		status_view.page = (enum kwl_status_page)page;
		ops = status_ops(server);
		status_view.page = shown;
		title = ops->title();
		x = place->rect.x + status_view.tab_gap / 2;
		width = place->rect.width - status_view.tab_gap;
		if ((enum kwl_status_page)page != shown) {
			glass_draw_text(server, command, SIZE_BAR, x, place->rect.y + STATUS_FOOT_BASELINE, title, width, kwl_status_soft);
			continue;
		}
		kept = status_accent(server, KWL_ACCENT_TEXT, 1.0f, accent);
		glass_draw_text(server, command, SIZE_BAR, x, place->rect.y + STATUS_FOOT_BASELINE, title, width, accent);
		kwl_accent_done(server, kept);
		kept = status_accent(server, KWL_ACCENT_FILL, 1.0f, line);
		glass_draw_solid(server, command, (float)x, (float)(place->rect.y + place->rect.height - 2 * STATUS_TAB_LINE - STATUS_TAB_LINE), (float)width, (float)STATUS_TAB_LINE, (float)STATUS_TAB_LINE / 2.0f, line);
		kwl_accent_done(server, kept);
	}

	/* Settings. */
	settings = status_find_place(STATUS_PLACE_SETTINGS, "settings");
	if (settings != NULL)
		status_draw_settings(server, command, &settings->rect);
}

/* Draws a Settings button: a card with the Settings picture and word in its middle. */
static void
status_draw_settings(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_rect *rect)
{
	const char *word;
	float accent[4];
	unsigned kept;
	int32_t width;
	int32_t x;

	/* The card. */
	status_draw_card(server, command, rect, STATUS_SETTINGS_RADIUS);

	/* The picture and the word centred, kept a little inside. */
	word = kl_tr("Settings");
	width = STATUS_SETTINGS_ICON + STATUS_SETTINGS_GAP + glass_text_width(server, SIZE_BAR, word);
	x = rect->x + (rect->width - width) / 2;
	if (x < rect->x + STATUS_SETTINGS_PADDING)
		x = rect->x + STATUS_SETTINGS_PADDING;
	kept = status_accent(server, KWL_ACCENT_TEXT, 1.0f, accent);
	glass_draw_icon(server, command, GLASS_ICON_SETTINGS, x, rect->y + (rect->height - STATUS_SETTINGS_ICON) / 2, STATUS_SETTINGS_ICON, accent);
	kwl_accent_done(server, kept);
	x += STATUS_SETTINGS_ICON + STATUS_SETTINGS_GAP;
	glass_draw_text(server, command, SIZE_BAR, x, rect->y + STATUS_FOOT_BASELINE, word, rect->x + rect->width - STATUS_SETTINGS_PADDING - x, kwl_status_ink);
}

/* Draws a white card in a rectangle, with its own corners. */
static void
status_draw_card(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_rect *rect,
	float radius)
{
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 0.92f };

	/* The card as the pages' own. */
	glass_draw_solid(server, command, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, radius, white);
}

/* Gives an accent's colour drawn as it is; returns what kwl_accent_done gives back. */
static unsigned
status_accent(
	struct kwl_server *server,
	unsigned part,
	float alpha,
	float *colour)
{
	unsigned kept;

	/* The accent of the appearance, kept from the glass's remapping. */
	kwl_accent_colour(server, server->dark, part, alpha, colour);
	kept = kwl_accent_as_is(server);

	/* Succeeded: to be given back. */
	return kept;
}

/*
 * Cuts what is drawn next to a rectangle of the plane, within the scissor as
 * it is, in the pass's pixels (a head's view moved off first).
 */
static void
status_cut(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_rect *rect,
	VkRect2D *saved)
{
	VkRect2D cut;
	int32_t x;
	int32_t y;
	int32_t left;
	int32_t top;
	int32_t right;
	int32_t bottom;
	int32_t saved_right;
	int32_t saved_bottom;

	/* The rectangle in the view's coordinates, then the pass's pixels. */
	x = rect->x;
	y = rect->y;
	if (server->view_width != 0U) {
		x -= server->view_x;
		y -= server->view_y;
	}
	left = kwl_compose_pass_pixel(server, x);
	top = kwl_compose_pass_pixel(server, y);
	right = kwl_compose_pass_pixel(server, x + rect->width);
	bottom = kwl_compose_pass_pixel(server, y + rect->height);

	/* Within the scissor as it is. */
	*saved = server->compose->scissor_now;
	saved_right = saved->offset.x + (int32_t)saved->extent.width;
	saved_bottom = saved->offset.y + (int32_t)saved->extent.height;
	if (left < saved->offset.x)
		left = saved->offset.x;
	if (top < saved->offset.y)
		top = saved->offset.y;
	if (right > saved_right)
		right = saved_right;
	if (bottom > saved_bottom)
		bottom = saved_bottom;
	if (right < left)
		right = left;
	if (bottom < top)
		bottom = top;
	cut.offset.x = left;
	cut.offset.y = top;
	cut.extent.width = (uint32_t)(right - left);
	cut.extent.height = (uint32_t)(bottom - top);

	/* What was drawn goes first, then the cut. */
	kwl_batch_flush(server, command);
	server->compose->scissor_now = cut;
	kwl_list_set_scissor(command, 0U, 1U, &cut);
}

/* Gives back the scissor a cut replaced. */
static void
status_uncut(
	struct kwl_server *server,
	struct kwl_list *command,
	const VkRect2D *saved)
{
	/* What was drawn goes first, then the scissor back. */
	kwl_batch_flush(server, command);
	server->compose->scissor_now = *saved;
	kwl_list_set_scissor(command, 0U, 1U, saved);
}
