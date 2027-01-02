/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The three top pages of the system indicator's popup (status-page.h):
 * Controls (the tiles of Wi-Fi, Bluetooth and the cloud over the sound's
 * box), Cloud and Notifications (the cloud's state beside the newest
 * notifications, or the notifications alone without cloud storage) and More
 * (the input method, the screen recording and the power mode).
 *
 * The pages keep no state.  Each layout, drawing and press asks the parts
 * that own the state, and lists its places from what they say now; a press
 * acts on the state as it is when it is let go.  Only the event loop's
 * thread calls these.  Nothing here reads a file or waits for an answer
 * (the power mode's name reads its settings file the first time only, as
 * the Power Mode page does).
 */

#include "glass.h"
#include "ime.h"
#include "notify.h"
#include "record.h"
#include "status-page.h"
#include <keiland/keiland.h>

#include <stdio.h>
#include <string.h>

/* The most tiles a page has. */
#define TOP_TILES_MOST		4U

/* A tile: the room at its left and top, its icon, the baselines of its words, and its corner that opens a page. */
#define TOP_TILE_PADDING	12
#define TOP_TILE_ICON		24
#define TOP_TILE_SIGN_BASELINE	30
#define TOP_TILE_NAME_BASELINE	66
#define TOP_TILE_STATE_BASELINE	88
#define TOP_TILE_CORNER		44

/*
 * The sound's box: the mute button at its top left and the speaker in it,
 * the name's start, the baseline of its upper line, the room at its right,
 * the gap between words, and the track's left and top.
 */
#define TOP_MUTE_SIDE		44
#define TOP_SPEAKER_LEFT	10
#define TOP_BOX_NAME_LEFT	48
#define TOP_BOX_BASELINE	28
#define TOP_BOX_RIGHT		14
#define TOP_BOX_GAP		8
#define TOP_TRACK_LEFT		14
#define TOP_TRACK_TOP		54

/* The volume one step of the wheel takes, and the most steps that matter. */
#define TOP_WHEEL_VOLUME	5
#define TOP_WHEEL_MOST		20

/*
 * A pane of the second page: its head's height, the head's icon and words,
 * the room at its sides, the cloud's pane and the baseline of its state, and
 * a notification's row with the baselines of its two lines.
 */
#define TOP_HEAD_HEIGHT		38
#define TOP_HEAD_ICON		20
#define TOP_HEAD_NAME_LEFT	36
#define TOP_HEAD_BASELINE	25
#define TOP_PANE_SIDE		8
#define TOP_CLOUD_HEIGHT	86
#define TOP_STATE_BASELINE	58
#define TOP_NOTICE_HEIGHT	48
#define TOP_NOTICE_FIRST	19
#define TOP_NOTICE_SECOND	38

/* The newest notifications the second page shows. */
#define TOP_NOTICES		3U

/* What a press on a place of these pages does. */
enum top_action {
	TOP_ACT_TILE = 1,
	TOP_ACT_MORE,
	TOP_ACT_MUTE,
	TOP_ACT_SOUND_MORE,
	TOP_ACT_VOLUME,
	TOP_ACT_CLOUD,
	TOP_ACT_NOTIFICATIONS,
	TOP_ACT_NOTICE
};

/*
 * One tile as the state says now: the names the log gives it and its
 * corner, its icon (GLASS_ICON_COUNT: the input method's letters), whether
 * it is on, can be used, is drawn faint or warns, what it says, and the
 * page it opens (KWL_STATUS_PAGES: none).  The layout, the drawing and the
 * press each make the tiles anew, in one order.
 */
struct top_tile {
	const char *name;
	const char *more;
	unsigned icon;
	unsigned lit;
	unsigned usable;
	unsigned faint;
	unsigned alert;
	char label[64];
	char words[160];
	unsigned page;
};

static const char *top_controls_title(void);
static void top_controls_layout(struct kwl_server *server, unsigned pane, int32_t width, struct kwl_status_list *list);
static void top_controls_draw(struct kwl_server *server, struct kwl_list *command, unsigned pane, const struct kwl_status_area *area, const struct kwl_status_list *list);
static void top_controls_act(struct kwl_server *server, const struct kwl_status_item *item, int32_t x);
static void top_controls_slide(struct kwl_server *server, const struct kwl_status_item *item, int32_t x, unsigned final);
static void top_controls_wheel(struct kwl_server *server, const struct kwl_status_item *item, int32_t steps);
static const char *top_news_title(void);
static void top_news_layout(struct kwl_server *server, unsigned pane, int32_t width, struct kwl_status_list *list);
static void top_news_draw(struct kwl_server *server, struct kwl_list *command, unsigned pane, const struct kwl_status_area *area, const struct kwl_status_list *list);
static void top_news_act(struct kwl_server *server, const struct kwl_status_item *item, int32_t x);
static const char *top_alone_title(void);
static void top_alone_layout(struct kwl_server *server, unsigned pane, int32_t width, struct kwl_status_list *list);
static void top_alone_draw(struct kwl_server *server, struct kwl_list *command, unsigned pane, const struct kwl_status_area *area, const struct kwl_status_list *list);
static const char *top_more_title(void);
static void top_more_layout(struct kwl_server *server, unsigned pane, int32_t width, struct kwl_status_list *list);
static void top_more_draw(struct kwl_server *server, struct kwl_list *command, unsigned pane, const struct kwl_status_area *area, const struct kwl_status_list *list);
static void top_more_act(struct kwl_server *server, const struct kwl_status_item *item, int32_t x);

/* The first page: the switches and the sound. */
const struct kwl_status_page_ops kwl_status_controls_page = {
	"controls", NULL, KWL_STATUS_ONE, 0U,
	top_controls_title, top_controls_layout, top_controls_draw, top_controls_act,
	top_controls_slide, top_controls_wheel, NULL, NULL, NULL, NULL, NULL, NULL
};

/* The second page: the cloud at the left, the notifications at the right. */
const struct kwl_status_page_ops kwl_status_news_page = {
	"news", NULL, KWL_STATUS_HALF, 1U,
	top_news_title, top_news_layout, top_news_draw, top_news_act,
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

/* The third page: what is used less often. */
const struct kwl_status_page_ops kwl_status_more_page = {
	"more", NULL, KWL_STATUS_ONE, 0U,
	top_more_title, top_more_layout, top_more_draw, top_more_act,
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

/* The second page without cloud storage: the notifications alone. */
const struct kwl_status_page_ops kwl_status_news_alone_page = {
	"news", NULL, KWL_STATUS_ONE, 1U,
	top_alone_title, top_alone_layout, top_alone_draw, top_news_act,
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

static unsigned top_controls_tiles(struct kwl_server *server, struct top_tile *tiles);
static unsigned top_more_tiles(struct kwl_server *server, struct top_tile *tiles);
static void top_tile_start(struct top_tile *tile, const char *name, unsigned icon);
static void top_list_tiles(struct kwl_status_list *list, const struct top_tile *tiles, unsigned count, int32_t width);
static void top_draw_tiles(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_area *area, struct top_tile *tiles, unsigned count);
static void top_draw_tile(struct kwl_server *server, struct kwl_list *command, struct top_tile *tile, int32_t x, int32_t y, int32_t width);
static void top_act_tile(struct kwl_server *server, const struct kwl_status_item *item, const struct top_tile *tiles, unsigned count);
static void top_act_record(struct kwl_server *server);
static void top_draw_sound(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t y, int32_t width);
static size_t top_newest(const struct kwl_notification **log);
static void top_list_notices(struct kwl_status_list *list, int32_t width);
static void top_draw_notices(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_area *area);
static void top_draw_cloud(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_area *area);
static void top_draw_head(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_area *area, unsigned icon, const char *title);
static void top_draw_accent_icon(struct kwl_server *server, struct kwl_list *command, unsigned icon, int32_t x, int32_t y, int32_t side, const float *colour);
static void top_colour(float *out, const float *colour, float alpha);

/* Names the first page. */
static const char *
top_controls_title(
	void)
{
	/* The page's title. */
	return kl_tr("Controls");
}

/* Lists the first page's places: the tiles, and under them the sound's button, line and track. */
static void
top_controls_layout(
	struct kwl_server *server,
	unsigned pane,
	int32_t width,
	struct kwl_status_list *list)
{
	struct top_tile tiles[TOP_TILES_MOST];
	struct kwl_status_rect light;
	unsigned count;
	int32_t sound;
	int32_t top;
	int error;

	(void)pane;

	/* The tiles and their places. */
	count = top_controls_tiles(server, tiles);
	top_list_tiles(list, tiles, count, width);

	/* The sound's box starts under the tiles, beside the light's when there is one. */
	top = kwl_status_tiles_height(width, count) + KWL_STATUS_TILE_GAP;
	sound = kwl_status_display_boxes(server, width, top, &light);

	/* The mute button and the rest of the upper line, over which the wheel turns the volume. */
	error = kwl_status_list_add(list, TOP_ACT_MUTE, 0U, "mute", 0, top, TOP_MUTE_SIDE, TOP_MUTE_SIDE);
	if (error == 0)
		list->items[list->count - 1U].flags = KWL_STATUS_ITEM_WHEEL;
	error = kwl_status_list_add(list, TOP_ACT_SOUND_MORE, 0U, "sound-more", TOP_MUTE_SIDE, top, sound - TOP_MUTE_SIDE, TOP_MUTE_SIDE);
	if (error == 0)
		list->items[list->count - 1U].flags = KWL_STATUS_ITEM_WHEEL;

	/* The track, which is dragged. */
	error = kwl_status_list_add(list, TOP_ACT_VOLUME, 0U, "volume", TOP_TRACK_LEFT, top + TOP_TRACK_TOP, sound - 2 * TOP_TRACK_LEFT, KWL_STATUS_KNOB);
	if (error == 0)
		list->items[list->count - 1U].flags = KWL_STATUS_ITEM_SLIDER | KWL_STATUS_ITEM_WHEEL;

	/* The light's box, beside the sound's or under it; the page ends with the lower of the two. */
	kwl_status_display_light_layout(list, &light);
	list->height = light.y + light.height;
}

/* Draws the first page. */
static void
top_controls_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned pane,
	const struct kwl_status_area *area,
	const struct kwl_status_list *list)
{
	struct top_tile tiles[TOP_TILES_MOST];
	struct kwl_status_rect light;
	unsigned count;
	int32_t sound;
	int32_t top;

	(void)pane;
	(void)list;

	/* The tiles. */
	count = top_controls_tiles(server, tiles);
	top_draw_tiles(server, command, area, tiles, count);

	/* The sound's box and the light's under them. */
	top = kwl_status_tiles_height(area->width, count) + KWL_STATUS_TILE_GAP;
	sound = kwl_status_display_boxes(server, area->width, top, &light);
	top_draw_sound(server, command, area->x, area->y + top, sound);
	kwl_status_display_light_draw(server, command, area, &light);
}

/* Acts on a press let go on a place of the first page. */
static void
top_controls_act(
	struct kwl_server *server,
	const struct kwl_status_item *item,
	int32_t x)
{
	struct top_tile tiles[TOP_TILES_MOST];
	unsigned count;

	(void)x;

	/* Each place's action. */
	switch (item->action) {
	case TOP_ACT_TILE:
	case TOP_ACT_MORE:
		/* The tiles as they are now. */
		count = top_controls_tiles(server, tiles);
		top_act_tile(server, item, tiles, count);
		break;
	case TOP_ACT_MUTE:
		/* Mute, which does nothing without sound. */
		kwl_volume_panel_mute(server);
		server->dirty = 1;
		break;
	case TOP_ACT_SOUND_MORE:
		/* The sound's own page. */
		kwl_status_panel_go(server, KWL_STATUS_SOUND);
		break;
	default:
		kwl_status_display_light_act(server, item);
		break;
	}
}

/* Follows a drag of the sound's track. */
static void
top_controls_slide(
	struct kwl_server *server,
	const struct kwl_status_item *item,
	int32_t x,
	unsigned final)
{
	struct kwl_status_rect track;
	unsigned value;

	/* The light's slider, which takes only its own; the sound's track is the other. */
	kwl_status_display_light_slide(server, item, x, final);
	if (item->action != TOP_ACT_VOLUME)
		return;

	/* The track from its own left, as the press is. */
	track.x = 0;
	track.y = 0;
	track.width = item->rect.width;
	track.height = item->rect.height;

	/* The volume there; without sound nothing is set. */
	value = kwl_status_slider_value(&track, x);
	kwl_volume_panel_slide(server, value, final);
}

/* Turns the volume with the wheel over the sound's button, line or track: up for a step above 0. */
static void
top_controls_wheel(
	struct kwl_server *server,
	const struct kwl_status_item *item,
	int32_t steps)
{
	unsigned value;
	unsigned muted;
	int32_t wanted;
	int sound;

	/* The light's places take their own turns; the wheel over anything else does nothing. */
	kwl_status_display_light_wheel(server, item, steps);
	if (item->action != TOP_ACT_MUTE &&
	    item->action != TOP_ACT_SOUND_MORE &&
	    item->action != TOP_ACT_VOLUME)
		return;

	/* A turn past the whole range is the whole range. */
	if (steps > TOP_WHEEL_MOST)
		steps = TOP_WHEEL_MOST;
	else if (steps < -TOP_WHEEL_MOST)
		steps = -TOP_WHEEL_MOST;

	/* The volume a step of five further, kept within 0 and 100. */
	kwl_volume_panel_state(&value, &muted, &sound);
	wanted = (int32_t)value + steps * TOP_WHEEL_VOLUME;
	if (wanted < 0)
		wanted = 0;
	else if (wanted > 100)
		wanted = 100;

	/* Sets it at once, as a drag's end does. */
	kwl_volume_panel_slide(server, (unsigned)wanted, 1U);
}

/* Names the second page. */
static const char *
top_news_title(
	void)
{
	/* The page's title. */
	return kl_tr("Cloud and Notifications");
}

/* Lists the second page's places: the cloud's whole pane, and the notifications'. */
static void
top_news_layout(
	struct kwl_server *server,
	unsigned pane,
	int32_t width,
	struct kwl_status_list *list)
{
	(void)server;

	/* The right pane has the notifications. */
	if (pane != 0U) {
		top_list_notices(list, width);
		return;
	}

	/* The left one is one place that opens the cloud's page. */
	(void)kwl_status_list_add(list, TOP_ACT_CLOUD, 0U, "cloud-more", 0, 0, width, TOP_CLOUD_HEIGHT);
	list->height = TOP_CLOUD_HEIGHT;
}

/* Draws a pane of the second page. */
static void
top_news_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned pane,
	const struct kwl_status_area *area,
	const struct kwl_status_list *list)
{
	(void)list;

	/* The cloud at the left, the notifications at the right. */
	if (pane == 0U)
		top_draw_cloud(server, command, area);
	else
		top_draw_notices(server, command, area);
}

/* Opens the page a place of the second page stands for. */
static void
top_news_act(
	struct kwl_server *server,
	const struct kwl_status_item *item,
	int32_t x)
{
	(void)x;

	/* Each place's page. */
	switch (item->action) {
	case TOP_ACT_CLOUD:
		kwl_status_panel_go(server, KWL_STATUS_CLOUD);
		break;
	case TOP_ACT_NOTIFICATIONS:
	case TOP_ACT_NOTICE:
		kwl_status_panel_go(server, KWL_STATUS_NOTIFICATIONS);
		break;
	default:
		break;
	}
}

/* Names the second page without cloud storage. */
static const char *
top_alone_title(
	void)
{
	/* The page's title. */
	return kl_tr("Notifications");
}

/* Lists the notifications as the page's one pane. */
static void
top_alone_layout(
	struct kwl_server *server,
	unsigned pane,
	int32_t width,
	struct kwl_status_list *list)
{
	(void)server;
	(void)pane;

	/* The head and the newest rows. */
	top_list_notices(list, width);
}

/* Draws the notifications as the page's one pane. */
static void
top_alone_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned pane,
	const struct kwl_status_area *area,
	const struct kwl_status_list *list)
{
	(void)pane;
	(void)list;

	/* The head and the newest rows. */
	top_draw_notices(server, command, area);
}

/* Names the third page. */
static const char *
top_more_title(
	void)
{
	/* The page's title. */
	return kl_tr("More");
}

/* Lists the third page's tiles. */
static void
top_more_layout(
	struct kwl_server *server,
	unsigned pane,
	int32_t width,
	struct kwl_status_list *list)
{
	struct top_tile tiles[TOP_TILES_MOST];
	unsigned count;

	(void)pane;

	/* The tiles and their places; the page is as high as they are. */
	count = top_more_tiles(server, tiles);
	top_list_tiles(list, tiles, count, width);
	list->height = kwl_status_tiles_height(width, count);
}

/* Draws the third page. */
static void
top_more_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned pane,
	const struct kwl_status_area *area,
	const struct kwl_status_list *list)
{
	struct top_tile tiles[TOP_TILES_MOST];
	unsigned count;

	(void)pane;
	(void)list;

	/* The tiles. */
	count = top_more_tiles(server, tiles);
	top_draw_tiles(server, command, area, tiles, count);
}

/* Acts on a press let go on a tile of the third page. */
static void
top_more_act(
	struct kwl_server *server,
	const struct kwl_status_item *item,
	int32_t x)
{
	struct top_tile tiles[TOP_TILES_MOST];
	unsigned count;

	(void)x;

	/* The tiles as they are now. */
	count = top_more_tiles(server, tiles);
	top_act_tile(server, item, tiles, count);
}

/*
 * Makes the first page's tiles from the state: Wi-Fi (or the wired
 * network), Bluetooth while there is a controller, the cloud while it is
 * set up, and the display while one is shown.  Returns how many.
 */
static unsigned
top_controls_tiles(
	struct kwl_server *server,
	struct top_tile *tiles)
{
	struct top_tile *tile;
	unsigned count;
	unsigned usable;
	unsigned on;
	unsigned alert;
	int width;

	/* The network always shows: its radio's switch, or the cable without one. */
	tile = &tiles[0];
	top_tile_start(tile, "wifi", GLASS_ICON_WIFI_4);
	kwl_network_panel_state(&usable, &on, tile->words, sizeof(tile->words));
	kwl_network_tile_words(tile->words, sizeof(tile->words));
	tile->more = "wifi-more";
	tile->page = KWL_STATUS_WIFI;
	tile->usable = usable;
	(void)snprintf(tile->label, sizeof(tile->label), "%s", kl_tr("Wi-Fi"));

	/* Without a radio the tile is the cable's; a radio that is on lights it. */
	if (usable == 0U) {
		tile->icon = GLASS_ICON_WIRED;
		(void)snprintf(tile->label, sizeof(tile->label), "%s", kl_tr("Network"));
	} else if (on != 0U) {
		tile->lit = 1U;
	}

	/* The network's tile is the first. */
	count = 1U;

	/* Bluetooth, while there is a controller. */
	width = kwl_bluetooth_bar_width();
	if (width > 0) {
		tile = &tiles[count++];
		top_tile_start(tile, "bluetooth", GLASS_ICON_BLUETOOTH);
		kwl_bluetooth_panel_state(&usable, &on, tile->words, sizeof(tile->words));
		tile->more = "bluetooth-more";
		tile->page = KWL_STATUS_BLUETOOTH;
		tile->usable = usable;
		(void)snprintf(tile->label, sizeof(tile->label), "%s", kl_tr("Bluetooth"));

		/* A controller that is on lights its tile. */
		if (usable != 0U && on != 0U)
			tile->lit = 1U;
	}

	/* The cloud, while it is set up and the session is unlocked. */
	width = kwl_online_bar_width(server);
	if (width > 0) {
		tile = &tiles[count++];
		top_tile_start(tile, "cloud", GLASS_ICON_CLOUD);
		kwl_online_bar_panel_state(&usable, &on, &alert, tile->words, sizeof(tile->words));
		tile->more = "cloud-more";
		tile->page = KWL_STATUS_CLOUD;
		tile->usable = usable;
		tile->alert = alert;
		(void)snprintf(tile->label, sizeof(tile->label), "%s", kl_tr("Cloud"));

		/* A cloud that needs attention shows it in its icon. */
		if (alert != 0U)
			tile->icon = GLASS_ICON_CLOUD_ALERT;

		/* Syncing that is on lights the tile. */
		if (usable != 0U && on != 0U)
			tile->lit = 1U;
	}

	/* The display, while one shows: its scale, and a press opens its page. */
	top_tile_start(&tiles[count], "display", GLASS_ICON_MONITOR);
	tiles[count].page = KWL_STATUS_DISPLAY;
	count += kwl_status_display_words(server, tiles[count].label, sizeof(tiles[count].label), tiles[count].words, sizeof(tiles[count].words));

	/* Succeeded: the tiles that show. */
	return count;
}

/*
 * Makes the third page's tiles from the state: the input method while it
 * has told its language, the screen recording, and the power mode on a
 * machine with a battery.  Returns how many.
 */
static unsigned
top_more_tiles(
	struct kwl_server *server,
	struct top_tile *tiles)
{
	struct top_tile *tile;
	unsigned count;
	unsigned phase;
	int32_t width;

	/* The input method, whose tile asks for the next language. */
	count = 0U;
	width = kwl_ime_indicator_width(server);
	if (width > 0) {
		tile = &tiles[count++];
		top_tile_start(tile, "input", GLASS_ICON_COUNT);
		(void)snprintf(tile->label, sizeof(tile->label), "%s", kl_tr("Input"));
		(void)snprintf(tile->words, sizeof(tile->words), "%s", kl_tr("Press to change"));
	}

	/* The screen recording: lit while it counts or runs, faint while the file is saved. */
	tile = &tiles[count++];
	top_tile_start(tile, "record", GLASS_ICON_RECORD);
	(void)snprintf(tile->label, sizeof(tile->label), "%s", kl_tr("Screen Recording"));
	phase = kwl_record_phase();
	switch (phase) {
	case KWL_RECORD_IDLE:
		(void)snprintf(tile->words, sizeof(tile->words), "%s", kl_tr("Press to start"));
		break;
	case KWL_RECORD_SAVING:
		(void)snprintf(tile->words, sizeof(tile->words), "%s", kl_tr("Saving the recording…"));
		tile->faint = 1U;
		break;
	default:
		(void)snprintf(tile->words, sizeof(tile->words), "%s", kl_tr("Press to stop"));
		tile->lit = 1U;
		break;
	}

	/* The power mode, on a machine with a battery. */
	if (server->power.percent >= 0) {
		tile = &tiles[count++];
		top_tile_start(tile, "battery", GLASS_ICON_POWER_MODE);
		(void)snprintf(tile->label, sizeof(tile->label), "%s", kl_tr("Power Mode"));
		(void)snprintf(tile->words, sizeof(tile->words), "%s", kwl_power_menu_strategy_label());
		tile->page = KWL_STATUS_POWER;
	}

	/* Succeeded: the tiles that show. */
	return count;
}

/* Starts a tile: off, usable, with no corner and no page. */
static void
top_tile_start(
	struct top_tile *tile,
	const char *name,
	unsigned icon)
{
	/* Nothing on and nothing said. */
	memset(tile, 0, sizeof(*tile));

	/* What it is. */
	tile->name = name;
	tile->icon = icon;
	tile->usable = 1U;
	tile->page = KWL_STATUS_PAGES;
}

/* Lists the tiles' places: each tile, then its corner over it. */
static void
top_list_tiles(
	struct kwl_status_list *list,
	const struct top_tile *tiles,
	unsigned count,
	int32_t width)
{
	struct kwl_status_rect place;
	unsigned index;
	int error;

	/* Each tile in the grid; the corner listed after it takes a press over it. */
	for (index = 0U; index < count; index++) {
		kwl_status_tile_place(width, count, index, &place);
		error = kwl_status_list_add(list, TOP_ACT_TILE, index, tiles[index].name, place.x, place.y, place.width, place.height);
		if (error == 0)
			list->items[list->count - 1U].radius = KWL_STATUS_CARD_RADIUS;

		/* The corner that opens the tile's page. */
		if (tiles[index].more != NULL)
			(void)kwl_status_list_add(list, TOP_ACT_MORE, index, tiles[index].more, place.x + place.width - TOP_TILE_CORNER, place.y, TOP_TILE_CORNER, TOP_TILE_CORNER);
	}
}

/* Draws the tiles in their grid from a pane's contents' origin. */
static void
top_draw_tiles(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_area *area,
	struct top_tile *tiles,
	unsigned count)
{
	struct kwl_status_rect place;
	unsigned index;

	/* Each tile at its place. */
	for (index = 0U; index < count; index++) {
		kwl_status_tile_place(area->width, count, index, &place);
		top_draw_tile(server, command, &tiles[index], area->x + place.x, area->y + place.y, place.width);
	}
}

/*
 * Draws one tile at a place of the plane: its card, its icon or letters, its
 * name and what it says, and the mark of the corner that opens its page.  The
 * cloud's words give way to their shorter form when they do not fit.
 */
static void
top_draw_tile(
	struct kwl_server *server,
	struct kwl_list *command,
	struct top_tile *tile,
	int32_t x,
	int32_t y,
	int32_t width)
{
	float icon_colour[4];
	float name_colour[4];
	float state_colour[4];
	float mark_colour[4];
	char brief[160];
	char sign[64];
	float alpha;
	int32_t limit;
	int32_t words;
	unsigned kept;

	/* The card: white, or the accent when on. */
	kwl_status_draw_card(server, command, x, y, width, KWL_STATUS_TILE_HEIGHT, tile->lit);

	/* What cannot be used has faint words on the same card. */
	alpha = 1.0f;
	if (tile->usable == 0U || tile->faint != 0U)
		alpha = 0.45f;

	/* On the accent, everything is its ink; else the icon is the accent's and the words the page's. */
	if (tile->lit != 0U) {
		kwl_accent_colour(server, server->dark, KWL_ACCENT_INK, alpha, icon_colour);
		kwl_accent_colour(server, server->dark, KWL_ACCENT_INK, alpha, name_colour);
		kwl_accent_colour(server, server->dark, KWL_ACCENT_INK, 0.85f * alpha, state_colour);
		kwl_accent_colour(server, server->dark, KWL_ACCENT_INK, alpha, mark_colour);
	} else {
		kwl_accent_colour(server, server->dark, KWL_ACCENT_TEXT, alpha, icon_colour);
		top_colour(name_colour, kwl_status_ink, alpha);
		top_colour(state_colour, kwl_status_soft, alpha);
		top_colour(mark_colour, kwl_status_soft, alpha);

		/* What needs attention says so in the warning's colour. */
		if (tile->alert != 0U)
			top_colour(state_colour, kwl_status_warning, alpha);
	}

	/* The icon, or the input method's letters where an icon stands. */
	if (tile->icon != (unsigned)GLASS_ICON_COUNT) {
		top_draw_accent_icon(server, command, tile->icon, x + TOP_TILE_PADDING, y + TOP_TILE_PADDING, TOP_TILE_ICON, icon_colour);
	} else {
		sign[0] = '\0';
		(void)kwl_ime_panel_label(server, sign, sizeof(sign));
		kept = kwl_accent_as_is(server);
		glass_draw_text(server, command, SIZE_TITLE, x + TOP_TILE_PADDING, y + TOP_TILE_SIGN_BASELINE, sign, width - 2 * TOP_TILE_PADDING, icon_colour);
		kwl_accent_done(server, kept);
	}

	/* The words are cut at the tile's padding. */
	limit = width - 2 * TOP_TILE_PADDING;

	/* The cloud's words give way to their shorter form, when they have one. */
	if (tile->page == KWL_STATUS_CLOUD) {
		words = glass_text_width(server, SIZE_BAR, tile->words);
		if (words > limit) {
			brief[0] = '\0';
			kwl_online_bar_panel_brief(brief, sizeof(brief));
			if (brief[0] != '\0')
				(void)snprintf(tile->words, sizeof(tile->words), "%s", brief);
		}
	}

	/* A lit tile's words are the accent's colours as they are. */
	kept = server->keep_colours;
	if (tile->lit != 0U)
		kept = kwl_accent_as_is(server);

	/* The name, what it says, and the mark of the page it opens. */
	glass_draw_text(server, command, SIZE_TITLE, x + TOP_TILE_PADDING, y + TOP_TILE_NAME_BASELINE, tile->label, limit, name_colour);
	glass_draw_text(server, command, SIZE_BAR, x + TOP_TILE_PADDING, y + TOP_TILE_STATE_BASELINE, tile->words, limit, state_colour);

	/* Only a tile with a page has the mark. */
	if (tile->page != KWL_STATUS_PAGES)
		glass_draw_text_centred(server, command, SIZE_TITLE, x + width - TOP_TILE_CORNER / 2, y + TOP_TILE_CORNER / 2 + 6, "\xe2\x80\xba", TOP_TILE_CORNER, mark_colour);

	/* The accent's colours given back. */
	kwl_accent_done(server, kept);
}

/*
 * Acts on a press on a tile or its corner, with the tiles as they are now:
 * a tile that is not where it was does nothing.  The corner opens the page;
 * the tile switches a radio or the cloud that can be used, and else opens
 * the page.
 */
static void
top_act_tile(
	struct kwl_server *server,
	const struct kwl_status_item *item,
	const struct top_tile *tiles,
	unsigned count)
{
	const struct top_tile *tile;
	const char *name;
	int differs;

	/* The tile the press was on may be gone. */
	if (item->index >= count)
		return;

	/* The same tile, by the name of the place pressed. */
	tile = &tiles[item->index];
	name = tile->name;
	if (item->action == TOP_ACT_MORE)
		name = tile->more;

	/* A corner the tile no longer has. */
	if (name == NULL)
		return;

	/* Another tile has taken its place. */
	differs = strcmp(name, item->name);
	if (differs != 0)
		return;

	/* The input method and the recording open no page. */
	if (tile->page == KWL_STATUS_PAGES) {
		if (tile->icon == (unsigned)GLASS_ICON_RECORD)
			top_act_record(server);
		else
			kwl_ime_panel_next(server);

		/* Neither has a page to go to. */
		return;
	}

	/* The corner, the power mode, the display and what cannot be switched open the page. */
	if (item->action == TOP_ACT_MORE ||
	    tile->usable == 0U ||
	    tile->page == KWL_STATUS_POWER ||
	    tile->page == KWL_STATUS_DISPLAY) {
		kwl_status_panel_go(server, (enum kwl_status_page)tile->page);
		return;
	}

	/* The tile's switch. */
	switch (tile->page) {
	case KWL_STATUS_WIFI:
		kwl_network_panel_switch(server);
		break;
	case KWL_STATUS_BLUETOOTH:
		kwl_bluetooth_panel_switch(server);
		break;
	case KWL_STATUS_CLOUD:
		kwl_online_bar_panel_switch(server);
		break;
	default:
		break;
	}

	/* The switch's new position shows at once. */
	server->dirty = 1;
}

/* Starts or stops the screen recording, the popup going first; nothing while a file is saved. */
static void
top_act_record(
	struct kwl_server *server)
{
	unsigned phase;

	/* The file being saved is not disturbed. */
	phase = kwl_record_phase();
	if (phase == KWL_RECORD_SAVING)
		return;

	/* The popup is not in the recording's pictures. */
	kwl_status_panel_dismiss(server, "item");
	kwl_record_toggle(server, "status");
}

/*
 * Draws the sound's box at a place of the plane: the speaker, the output
 * that plays (or why nothing does) with the mark that opens the page, and
 * the volume's slider.
 */
static void
top_draw_sound(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t y,
	int32_t width)
{
	struct kwl_status_rect track;
	float speaker[4];
	float ink[4];
	char word[KL_BACKEND_AUDIO_NAME_MAX];
	unsigned value;
	unsigned muted;
	unsigned icon;
	int32_t mark_width;
	int32_t mark_x;
	int32_t word_width;
	int32_t word_x;
	int error;
	int sound;

	/* The box and the sound as it is. */
	kwl_status_draw_card(server, command, x, y, width, KWL_STATUS_SLIDER_HEIGHT, 0U);
	kwl_volume_panel_state(&value, &muted, &sound);

	/* The speaker in the mute button, crossed out while muted. */
	icon = GLASS_ICON_VOLUME_2;
	if (muted != 0U)
		icon = GLASS_ICON_VOLUME_MUTED;

	/* The accent for it, faint without sound. */
	kwl_accent_colour(server, server->dark, KWL_ACCENT_TEXT, 1.0f, speaker);
	if (!sound)
		speaker[3] = 0.45f;

	/* Draws the speaker. */
	top_draw_accent_icon(server, command, icon, x + TOP_SPEAKER_LEFT, y + TOP_SPEAKER_LEFT, TOP_TILE_ICON, speaker);

	/* The word at the right: why nothing plays, or the output, or else the volume. */
	if (!sound) {
		(void)snprintf(word, sizeof(word), "%s", kl_tr("No sound"));
	} else if (muted != 0U) {
		(void)snprintf(word, sizeof(word), "%s", kl_tr("Muted"));
	} else {
		error = kwl_volume_output_name(word, sizeof(word));
		if (error != 0)
			(void)snprintf(word, sizeof(word), "%u%%", value);
	}

	/* The mark at the right end, and the word before it in half the box at most. */
	mark_width = glass_text_width(server, SIZE_TITLE, "\xe2\x80\xba");
	mark_x = x + width - TOP_BOX_RIGHT - mark_width;
	word_width = glass_text_width(server, SIZE_BAR, word);
	if (word_width > width / 2)
		word_width = width / 2;

	/* The word ends before the mark. */
	word_x = mark_x - TOP_BOX_GAP - word_width;

	/* The box's name before the word, the word and the mark. */
	top_colour(ink, kwl_status_ink, 1.0f);
	glass_draw_text(server, command, SIZE_TITLE, x + TOP_BOX_NAME_LEFT, y + TOP_BOX_BASELINE, kl_tr("Volume"), word_x - TOP_BOX_GAP - x - TOP_BOX_NAME_LEFT, ink);
	glass_draw_text(server, command, SIZE_BAR, word_x, y + TOP_BOX_BASELINE, word, word_width, kwl_status_soft);
	glass_draw_text(server, command, SIZE_TITLE, mark_x, y + TOP_BOX_BASELINE, "\xe2\x80\xba", mark_width, kwl_status_soft);

	/* The slider under the line. */
	track.x = x + TOP_TRACK_LEFT;
	track.y = y + TOP_TRACK_TOP;
	track.width = width - 2 * TOP_TRACK_LEFT;
	track.height = KWL_STATUS_KNOB;
	kwl_status_draw_slider(server, command, &track, value, (unsigned)sound);
}

/* Gives the newest notifications of the log, at most TOP_NOTICES of them, and how many it holds. */
static size_t
top_newest(
	const struct kwl_notification **log)
{
	struct kwl_notify_model *model;
	size_t total;

	/* The log's count, and the newest put in order. */
	model = kwl_notify_model();
	total = kwl_notify_log(model, log, TOP_NOTICES);

	/* Succeeded: how many the log holds. */
	return total;
}

/* Lists the notifications' places: the head, then the newest rows. */
static void
top_list_notices(
	struct kwl_status_list *list,
	int32_t width)
{
	const struct kwl_notification *log[TOP_NOTICES];
	unsigned index;
	unsigned shown;
	size_t total;
	int32_t rows;

	/* How many rows there are. */
	total = top_newest(log);
	shown = TOP_NOTICES;
	if (total < TOP_NOTICES)
		shown = (unsigned)total;

	/* The head opens the page, as each row does. */
	(void)kwl_status_list_add(list, TOP_ACT_NOTIFICATIONS, 0U, "notifications", 0, 0, width, TOP_HEAD_HEIGHT);
	for (index = 0U; index < shown; index++)
		(void)kwl_status_list_add(list, TOP_ACT_NOTICE, index, "notice", 0, TOP_HEAD_HEIGHT + (int32_t)index * TOP_NOTICE_HEIGHT, width, TOP_NOTICE_HEIGHT);

	/* An empty log keeps a row's room for the words that say so. */
	rows = (int32_t)shown;
	if (rows == 0)
		rows = 1;

	/* The head and the rows. */
	list->height = TOP_HEAD_HEIGHT + rows * TOP_NOTICE_HEIGHT;
}

/*
 * Draws the notifications' pane: how many there are, and the newest, each
 * with its application's name over its title.  One without a name shows its
 * title over the first line of its body.
 */
static void
top_draw_notices(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_area *area)
{
	const struct kwl_notification *log[TOP_NOTICES];
	const char *first;
	const char *second;
	char line[KWL_NOTIFY_BODY_MAX + 1U];
	char title[160];
	char number[32];
	float ink[4];
	unsigned index;
	unsigned shown;
	size_t total;
	size_t length;
	int32_t top;
	int32_t width;

	/* The log as it is. */
	total = top_newest(log);
	shown = TOP_NOTICES;
	if (total < TOP_NOTICES)
		shown = (unsigned)total;

	/* The head counts them. */
	(void)snprintf(title, sizeof(title), "%s", kl_tr("Notifications"));
	if (total > 0U) {
		(void)snprintf(number, sizeof(number), "%lu", (unsigned long)total);
		(void)kl_tr_format(title, sizeof(title), kl_trn("{1} notification", "{1} notifications", (unsigned long)total), number, (const char *)NULL);
	}

	/* The head, with the bell. */
	top_draw_head(server, command, area, GLASS_ICON_BELL, title);

	/* Or that there is none. */
	width = area->width - 2 * TOP_PANE_SIDE;
	if (total == 0U) {
		glass_draw_text(server, command, SIZE_BAR, area->x + TOP_PANE_SIDE, area->y + TOP_STATE_BASELINE, kl_tr("No notifications"), width, kwl_status_soft);
		return;
	}

	/* Each of the newest, on its row. */
	top_colour(ink, kwl_status_ink, 1.0f);
	for (index = 0U; index < shown; index++) {
		first = log[index]->app;
		second = log[index]->title;

		/* Without a name, the title leads and the body's first line follows. */
		if (log[index]->app[0] == '\0') {
			length = strcspn(log[index]->body, "\n");
			(void)snprintf(line, sizeof(line), "%.*s", (int)length, log[index]->body);
			first = log[index]->title;
			second = line;
		}

		/* The two lines, each cut at the pane. */
		top = area->y + TOP_HEAD_HEIGHT + (int32_t)index * TOP_NOTICE_HEIGHT;
		glass_draw_text(server, command, SIZE_BAR, area->x + TOP_PANE_SIDE, top + TOP_NOTICE_FIRST, first, width, ink);
		glass_draw_text(server, command, SIZE_BAR, area->x + TOP_PANE_SIDE, top + TOP_NOTICE_SECOND, second, width, kwl_status_soft);
	}
}

/* Draws the cloud's pane: its head and the line that says its state. */
static void
top_draw_cloud(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_area *area)
{
	const float *colour;
	char state[160];
	unsigned usable;
	unsigned on;
	unsigned alert;

	/* The head, with the cloud. */
	top_draw_head(server, command, area, GLASS_ICON_CLOUD, kl_tr("Cloud"));

	/* The state's words, as a warning when they are one. */
	kwl_online_bar_panel_state(&usable, &on, &alert, state, sizeof(state));
	colour = kwl_status_soft;
	if (alert != 0U)
		colour = kwl_status_warning;

	/* Draws the line under the head. */
	glass_draw_text(server, command, SIZE_BAR, area->x + TOP_PANE_SIDE, area->y + TOP_STATE_BASELINE, state, area->width - 2 * TOP_PANE_SIDE, colour);
}

/* Draws the head of a pane of the second page: its icon, its title and the mark that opens the page. */
static void
top_draw_head(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_area *area,
	unsigned icon,
	const char *title)
{
	float accent[4];
	float ink[4];
	int32_t mark_width;
	int32_t mark_x;

	/* The icon in the accent, in the middle of the head's height. */
	kwl_accent_colour(server, server->dark, KWL_ACCENT_TEXT, 1.0f, accent);
	top_draw_accent_icon(server, command, icon, area->x + TOP_PANE_SIDE, area->y + (TOP_HEAD_HEIGHT - TOP_HEAD_ICON) / 2, TOP_HEAD_ICON, accent);

	/* The mark at the right end. */
	mark_width = glass_text_width(server, SIZE_TITLE, "\xe2\x80\xba");
	mark_x = area->x + area->width - TOP_PANE_SIDE - mark_width;
	glass_draw_text(server, command, SIZE_TITLE, mark_x, area->y + TOP_HEAD_BASELINE, "\xe2\x80\xba", mark_width, kwl_status_soft);

	/* The title between them. */
	top_colour(ink, kwl_status_ink, 1.0f);
	glass_draw_text(server, command, SIZE_TITLE, area->x + TOP_HEAD_NAME_LEFT, area->y + TOP_HEAD_BASELINE, title, mark_x - TOP_BOX_GAP - area->x - TOP_HEAD_NAME_LEFT, ink);
}

/* Draws an icon in one of the accent's colours, as it is. */
static void
top_draw_accent_icon(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned icon,
	int32_t x,
	int32_t y,
	int32_t side,
	const float *colour)
{
	unsigned kept;

	/* The colour goes to the screen as it was made. */
	kept = kwl_accent_as_is(server);
	glass_draw_icon(server, command, icon, x, y, (unsigned)side, colour);
	kwl_accent_done(server, kept);
}

/* Gives one of the page's colours at an opacity. */
static void
top_colour(
	float *out,
	const float *colour,
	float alpha)
{
	/* The colour, fainter by the opacity. */
	memcpy(out, colour, 4U * sizeof(out[0]));
	out[3] *= alpha;
}
