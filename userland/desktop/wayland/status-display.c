/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Display page of the system indicator's popup (kwl_status_display_page,
 * status-panel.c): the displays that show something at the left, and for the
 * one chosen the built-in panel's light and the scale at the right.  And the
 * display's parts of the first page (status-top.c): the words of its tile,
 * and the light's box beside the sound's, laid out, drawn, dragged and
 * turned by the wheel.
 *
 * The displays are asked of the compositor as it keeps them
 * (displays-shell.c); what is chosen here is only which display the page is
 * about.  While the light is dragged or turned, and a second after, the
 * value shown is the one asked for, so that a late reading of the panel does
 * not move the knob back.  A wheel's turn is kept in the choice once, a
 * little after its last step.  Only the event loop's thread calls these.
 */

#include "compose.h"
#include "glass.h"
#include "status-page.h"
#include "text-wrap.h"
#include <keiland/keiland.h>

#include <stdio.h>
#include <string.h>

/* What a press on a place does, past the numbers of the pages that hold the light's box. */
enum display_action {
	DISPLAY_ACT_LIGHT_MORE = 64,
	DISPLAY_ACT_LIGHT,
	DISPLAY_ACT_CHOOSE,
	DISPLAY_ACT_SCALE
};

/* How long the light asked for is shown instead of the panel's (ms), and how long after a wheel's last step it is kept. */
#define DISPLAY_HOLD_MS		1000U
#define DISPLAY_KEEP_MS		400U

/* The light one step of the wheel takes, and the most steps that matter. */
#define DISPLAY_WHEEL_LIGHT	5
#define DISPLAY_WHEEL_MOST	20

/*
 * The light's box on the first page, as the sound's box beside it: the
 * square of the sun's place at its top left and the icon in it, the name's
 * start, the baseline of the upper line, the room at its right, the gap
 * between words, the track's left and top, and the gap between the boxes.
 */
#define DISPLAY_BOX_HEAD	44
#define DISPLAY_BOX_SUN		10
#define DISPLAY_BOX_NAME_LEFT	48
#define DISPLAY_BOX_BASELINE	28
#define DISPLAY_BOX_RIGHT	14
#define DISPLAY_BOX_GAP		8
#define DISPLAY_BOX_TRACK_LEFT	14
#define DISPLAY_BOX_TRACK_TOP	54
#define DISPLAY_BOX_ICON	24

/*
 * The page's right pane: its words' inset from the card's edge, the icons and
 * where the names start, the height of the light's part and the baseline of
 * its words, the track's top, the baseline of the scale's name and the top of
 * the steps in the scale's part, a step's button, the gap between them, the
 * number of steps that share one row, the least width and the gap they do it
 * with, a wrapped line's height and the most lines of it.
 */
#define DISPLAY_INSET		10
#define DISPLAY_ICON		20
#define DISPLAY_NAME_LEFT	40
#define DISPLAY_LIGHT_HEIGHT	72
#define DISPLAY_LIGHT_BASELINE	27
#define DISPLAY_LIGHT_TRACK	40
#define DISPLAY_SCALE_ICON	9
#define DISPLAY_SCALE_BASELINE	25
#define DISPLAY_SCALE_STEPS	40
#define DISPLAY_STEP_WIDTH	64
#define DISPLAY_STEP_HEIGHT	34
#define DISPLAY_STEP_GAP	8
#define DISPLAY_STEP_ROW	5U
#define DISPLAY_STEP_LEAST	44
#define DISPLAY_STEP_ROW_GAP	6
#define DISPLAY_STEP_RADIUS	10
#define DISPLAY_LINE		22
#define DISPLAY_LINES		3
#define DISPLAY_LINE_BASELINE	16
#define DISPLAY_LINES_BELOW	12

/*
 * The page's state: the display chosen, by the FNV-1a of its key (0: the one
 * the popup is on), whether the last scale asked for failed, and the light
 * asked for, whether a drag holds it and until when it is shown.
 */
static struct {
	unsigned chosen;
	unsigned failed;
	unsigned light;
	unsigned dragging;
	uint64_t until_ms;
} display_view;

/* The timer that keeps a wheel's light in the choice, armed by each step and disarmed by a drag. */
static struct kwl_timer display_keep_timer;

static const char *display_page_title(void);
static void display_page_layout(struct kwl_server *server, unsigned pane, int32_t width, struct kwl_status_list *list);
static void display_page_draw(struct kwl_server *server, struct kwl_list *command, unsigned pane, const struct kwl_status_area *area, const struct kwl_status_list *list);
static void display_page_act(struct kwl_server *server, const struct kwl_status_item *item, int32_t x);
static void display_page_opened(struct kwl_server *server);
static void display_choose_step(struct kwl_server *server, unsigned scale120);
static int display_chosen(const struct kwl_display_brief *briefs, size_t count);
static unsigned display_hash(const char *key);
static int display_light_read(struct kwl_server *server, unsigned *percent);
static int display_light_shown(struct kwl_server *server, const struct kwl_display_brief *brief);
static int32_t display_light_height(struct kwl_server *server, int light, int32_t width);
static void display_keep_light(void *context, struct kwl_timer *timer);
static void display_draw_light(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_area *area);
static void display_draw_scale(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_area *area, const struct kwl_display_brief *brief, int32_t top);
static void display_draw_step(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_rect *place, unsigned scale120, unsigned current);
static void display_step_place(int32_t width, int32_t top, unsigned count, unsigned index, struct kwl_status_rect *rect);
static int32_t display_scale_height(struct kwl_server *server, const struct kwl_display_brief *brief, int32_t width);
static const char *display_reason(unsigned why);
static unsigned display_wrap(struct kwl_server *server, const char *text, int32_t width, size_t *start, size_t *length);
static void display_draw_words(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t baseline, int32_t width, const char *text, const float *colour);
static void display_draw_value(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_area *area, int32_t baseline, const char *text);
static void display_draw_icon(struct kwl_server *server, struct kwl_list *command, unsigned icon, int32_t x, int32_t y, int32_t side);

/* The Display page: the displays at the left, the chosen one's light and scale at the right. */
const struct kwl_status_page_ops kwl_status_display_page = {
	"display",
	"display",
	KWL_STATUS_SIDE,
	1U,
	display_page_title,
	display_page_layout,
	display_page_draw,
	display_page_act,
	kwl_status_display_light_slide,
	kwl_status_display_light_wheel,
	NULL,
	display_page_opened,
	NULL,
	NULL,
	NULL,
	NULL
};

/*
 * Writes the name and the words of the first page's Display tile: the scale
 * of the display the popup is on (else the first).  Returns 1, or 0 while no
 * display shows, and then there is no tile.
 */
unsigned
kwl_status_display_words(
	struct kwl_server *server,
	char *label,
	size_t label_size,
	char *words,
	size_t words_size)
{
	struct kwl_display_brief briefs[KWL_COMPOSE_DISPLAYS];
	char number[16];
	unsigned slot;
	size_t count;
	size_t index;
	size_t found;

	/* The displays that show something; without one there is nothing to say. */
	count = kwl_displays_briefs(server, briefs, KWL_COMPOSE_DISPLAYS);
	if (count == 0U)
		return 0U;

	/* The one on the popup's output, else the first. */
	slot = kwl_status_panel_open_output();
	found = 0U;
	for (index = 0U; index < count; index++) {
		if (briefs[index].slot == slot) {
			found = index;
			break;
		}
	}

	/* Its name and its scale in percent. */
	(void)snprintf(label, label_size, "%s", kl_tr("Display"));
	(void)snprintf(number, sizeof(number), "%u", briefs[found].scale);
	(void)kl_tr_format(words, words_size, kl_tr("Scale {1}%"), number, (const char *)NULL);

	/* Succeeded: one tile. */
	return 1U;
}

/*
 * Places the light's box of the first page under the tiles (top), beside the
 * sound's box or under it on a narrow popup, and returns the width the
 * sound's box takes.  While there is no light of the built-in panel to set,
 * the light's place is empty and the sound's box takes the whole width.
 * light's bottom is the bottom of the boxes.
 */
int32_t
kwl_status_display_boxes(
	struct kwl_server *server,
	int32_t width,
	int32_t top,
	struct kwl_status_rect *light)
{
	struct kwl_display_brief briefs[KWL_COMPOSE_DISPLAYS];
	size_t count;
	size_t index;
	int32_t sound;
	int shown;

	/* No box: an empty place as high as the sound's box. */
	light->x = 0;
	light->y = top;
	light->width = 0;
	light->height = KWL_STATUS_SLIDER_HEIGHT;

	/* Whether one of the displays shown is a built-in panel whose light can be set. */
	count = kwl_displays_briefs(server, briefs, KWL_COMPOSE_DISPLAYS);
	shown = 0;
	for (index = 0U; index < count; index++) {
		shown = display_light_shown(server, &briefs[index]);
		if (shown)
			break;
	}

	/* Without one the sound takes it all. */
	if (!shown)
		return width;

	/* A narrow popup stacks the two boxes. */
	if (width < KWL_STATUS_NARROW - 2 * KWL_STATUS_PADDING) {
		light->y = top + KWL_STATUS_SLIDER_HEIGHT + KWL_STATUS_TILE_GAP;
		light->width = width;
		return width;
	}

	/* Side by side: the sound at the left, the light at the right. */
	sound = (width - KWL_STATUS_TILE_GAP) / 2;
	light->x = sound + KWL_STATUS_TILE_GAP;
	light->width = width - light->x;

	/* Succeeded: the sound's width. */
	return sound;
}

/* Lists the places of the light's box: its upper line, which opens the page, and its track. */
void
kwl_status_display_light_layout(
	struct kwl_status_list *list,
	const struct kwl_status_rect *light)
{
	int error;

	/* Nothing without a box. */
	if (light->width == 0)
		return;

	/* The upper line, over which the wheel turns the light. */
	error = kwl_status_list_add(list, DISPLAY_ACT_LIGHT_MORE, 0U, "brightness-more", light->x, light->y, light->width, DISPLAY_BOX_HEAD);
	if (error == 0)
		list->items[list->count - 1U].flags = KWL_STATUS_ITEM_WHEEL;

	/* The track, which is dragged. */
	error = kwl_status_list_add(list, DISPLAY_ACT_LIGHT, 0U, "brightness", light->x + DISPLAY_BOX_TRACK_LEFT, light->y + DISPLAY_BOX_TRACK_TOP,
	    light->width - 2 * DISPLAY_BOX_TRACK_LEFT, KWL_STATUS_KNOB);
	if (error == 0)
		list->items[list->count - 1U].flags = KWL_STATUS_ITEM_SLIDER | KWL_STATUS_ITEM_WHEEL;
}

/* Draws the light's box at its place in the first page's contents: the sun, the name, the value with the mark of the page, and the slider. */
void
kwl_status_display_light_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_area *area,
	const struct kwl_status_rect *light)
{
	struct kwl_status_rect track;
	char word[16];
	unsigned value;
	int32_t x;
	int32_t y;
	int32_t mark_width;
	int32_t mark_x;
	int32_t word_width;
	int32_t word_x;
	int error;

	/* Nothing without a box or a light. */
	if (light->width == 0)
		return;
	error = display_light_read(server, &value);
	if (error != 0)
		return;

	/* The box and the sun. */
	x = area->x + light->x;
	y = area->y + light->y;
	kwl_status_draw_card(server, command, x, y, light->width, KWL_STATUS_SLIDER_HEIGHT, 0U);
	display_draw_icon(server, command, GLASS_ICON_SUN, x + DISPLAY_BOX_SUN, y + DISPLAY_BOX_SUN, DISPLAY_BOX_ICON);

	/* The value before the mark at the right end. */
	(void)snprintf(word, sizeof(word), "%u%%", value);
	mark_width = glass_text_width(server, SIZE_TITLE, "\xe2\x80\xba");
	mark_x = x + light->width - DISPLAY_BOX_RIGHT - mark_width;
	word_width = glass_text_width(server, SIZE_BAR, word);
	word_x = mark_x - DISPLAY_BOX_GAP - word_width;

	/* The name, the value and the mark. */
	glass_draw_text(server, command, SIZE_TITLE, x + DISPLAY_BOX_NAME_LEFT, y + DISPLAY_BOX_BASELINE, kl_tr("Brightness"),
	    word_x - DISPLAY_BOX_GAP - x - DISPLAY_BOX_NAME_LEFT, kwl_status_ink);
	glass_draw_text(server, command, SIZE_BAR, word_x, y + DISPLAY_BOX_BASELINE, word, word_width, kwl_status_soft);
	glass_draw_text(server, command, SIZE_TITLE, mark_x, y + DISPLAY_BOX_BASELINE, "\xe2\x80\xba", mark_width, kwl_status_soft);

	/* The slider under the line. */
	track.x = x + DISPLAY_BOX_TRACK_LEFT;
	track.y = y + DISPLAY_BOX_TRACK_TOP;
	track.width = light->width - 2 * DISPLAY_BOX_TRACK_LEFT;
	track.height = KWL_STATUS_KNOB;
	kwl_status_draw_slider(server, command, &track, value, 1U);
}

/* Acts on a press let go on a place of the light's box: its upper line opens the page. */
void
kwl_status_display_light_act(
	struct kwl_server *server,
	const struct kwl_status_item *item)
{
	/* The rest of the box is a slider, which acts as it is dragged. */
	if (item->action != DISPLAY_ACT_LIGHT_MORE)
		return;
	kwl_status_panel_go(server, KWL_STATUS_DISPLAY);
}

/*
 * Follows a drag of the light's track (x from its left): the panel is set as
 * it moves, and the choice kept once it ends.
 */
void
kwl_status_display_light_slide(
	struct kwl_server *server,
	const struct kwl_status_item *item,
	int32_t x,
	unsigned final)
{
	struct kwl_status_rect track;
	unsigned value;

	/* Only the track is a slider. */
	if (item->action != DISPLAY_ACT_LIGHT)
		return;

	/* The track from its own left, as the press is. */
	track.x = 0;
	track.y = 0;
	track.width = item->rect.width;
	track.height = item->rect.height;
	value = kwl_status_slider_value(&track, x);

	/* Shown as asked for, and a wheel's keeping gives way to the drag's. */
	display_view.light = value;
	display_view.dragging = final == 0U;
	display_view.until_ms = kwl_milliseconds() + DISPLAY_HOLD_MS;
	if (display_keep_timer.fire != NULL)
		kwl_timer_disarm(&server->timers, &display_keep_timer);

	/* Set, and kept at the end. */
	(void)kwl_displays_light_slide(server, value, final);
}

/* Turns the light with the wheel or the keys over the box or the track, by five a step, up for a step above 0. */
void
kwl_status_display_light_wheel(
	struct kwl_server *server,
	const struct kwl_status_item *item,
	int32_t steps)
{
	unsigned value;
	int32_t wanted;
	uint64_t now;
	int error;

	/* Only the light's places. */
	if (item->action != DISPLAY_ACT_LIGHT &&
	    item->action != DISPLAY_ACT_LIGHT_MORE)
		return;

	/* Nothing without a light. */
	error = display_light_read(server, &value);
	if (error != 0)
		return;

	/* A turn past the whole range is the whole range. */
	if (steps > DISPLAY_WHEEL_MOST)
		steps = DISPLAY_WHEEL_MOST;
	else if (steps < -DISPLAY_WHEEL_MOST)
		steps = -DISPLAY_WHEEL_MOST;

	/* The light a step of five further, kept within 0 and 100. */
	wanted = (int32_t)value + steps * DISPLAY_WHEEL_LIGHT;
	if (wanted < 0)
		wanted = 0;
	else if (wanted > 100)
		wanted = 100;

	/* Set at once and shown so, not kept yet. */
	now = kwl_milliseconds();
	display_view.light = (unsigned)wanted;
	display_view.dragging = 0U;
	display_view.until_ms = now + DISPLAY_HOLD_MS;
	error = kwl_displays_light_slide(server, (unsigned)wanted, 0U);
	if (error != 0)
		return;

	/* Kept a little after the last step. */
	if (display_keep_timer.fire == NULL)
		kwl_timer_init(&display_keep_timer, "status-light", display_keep_light);
	kwl_timer_set(server, &display_keep_timer, now + DISPLAY_KEEP_MS);
}

/* Names the page. */
static const char *
display_page_title(
	void)
{
	/* The page's title. */
	return kl_tr("Display");
}

/* Lists the places of a pane: the displays at the left; the light's track and the scale's steps at the right. */
static void
display_page_layout(
	struct kwl_server *server,
	unsigned pane,
	int32_t width,
	struct kwl_status_list *list)
{
	struct kwl_display_brief briefs[KWL_COMPOSE_DISPLAYS];
	struct kwl_status_rect place;
	const struct kwl_display_brief *brief;
	unsigned step;
	unsigned hash;
	size_t count;
	size_t index;
	int32_t top;
	int chosen;
	int light;
	int error;

	/* The displays that show something. */
	count = kwl_displays_briefs(server, briefs, KWL_COMPOSE_DISPLAYS);

	/* The left pane: a heading, then a row for each. */
	if (pane == 0U) {
		top = KWL_STATUS_HEADING;
		for (index = 0U; index < count; index++) {
			hash = display_hash(briefs[index].key);
			(void)kwl_status_list_add(list, DISPLAY_ACT_CHOOSE, hash, "display", 0, top, width, KWL_STATUS_ROW);
			top += KWL_STATUS_ROW;
		}
		list->height = top;
		return;
	}

	/* The right pane is of the chosen one. */
	chosen = display_chosen(briefs, count);
	if (chosen < 0)
		return;
	brief = &briefs[chosen];

	/* The light's track, while it can be changed. */
	light = display_light_shown(server, brief);
	top = display_light_height(server, light, width);
	if (light) {
		error = kwl_status_list_add(list, DISPLAY_ACT_LIGHT, 0U, "brightness", DISPLAY_INSET, DISPLAY_LIGHT_TRACK, width - 2 * DISPLAY_INSET, KWL_STATUS_KNOB);
		if (error == 0)
			list->items[list->count - 1U].flags = KWL_STATUS_ITEM_SLIDER | KWL_STATUS_ITEM_WHEEL;
	}

	/* The scale's steps, while it can be chosen. */
	if (brief->why == 0U) {
		for (step = 0U; step < brief->offered_count; step++) {
			display_step_place(width, top + DISPLAY_SCALE_STEPS, brief->offered_count, step, &place);
			if (display_view.failed)
				place.y += DISPLAY_LINE;
			error = kwl_status_list_add(list, DISPLAY_ACT_SCALE, brief->offered[step], "scale", place.x, place.y, place.width, place.height);
			if (error == 0)
				list->items[list->count - 1U].radius = DISPLAY_STEP_RADIUS;
		}
	}

	/* The whole of the two parts. */
	list->height = top + display_scale_height(server, brief, width);
}

/* Draws a pane of the page. */
static void
display_page_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned pane,
	const struct kwl_status_area *area,
	const struct kwl_status_list *list)
{
	struct kwl_display_brief briefs[KWL_COMPOSE_DISPLAYS];
	struct kwl_status_row row;
	struct kwl_status_rect rect;
	size_t count;
	size_t index;
	int32_t top;
	int chosen;
	int light;

	(void)list;

	/* The displays and the chosen one. */
	count = kwl_displays_briefs(server, briefs, KWL_COMPOSE_DISPLAYS);
	chosen = display_chosen(briefs, count);

	/* The left pane: the heading, then a row for each. */
	if (pane == 0U) {
		kwl_status_draw_heading(server, command, area, 0, kl_tr("Display"));
		rect.x = 0;
		rect.width = area->width;
		rect.height = KWL_STATUS_ROW;
		for (index = 0U; index < count; index++) {
			memset(&row, 0, sizeof(row));
			row.icon = GLASS_ICON_MONITOR;
			row.name = briefs[index].label;
			row.mark = GLASS_ICON_COUNT;
			if ((int)index == chosen)
				row.chosen = 1U;
			rect.y = KWL_STATUS_HEADING + (int32_t)index * KWL_STATUS_ROW;
			kwl_status_draw_row(server, command, area, &rect, &row);
		}
		return;
	}

	/* The right pane is of the chosen one. */
	if (chosen < 0)
		return;

	/* The light, or why not. */
	light = display_light_shown(server, &briefs[chosen]);
	top = display_light_height(server, light, area->width);
	if (light) {
		display_draw_light(server, command, area);
	} else {
		display_draw_words(server, command, area->x + DISPLAY_INSET, area->y + DISPLAY_LIGHT_BASELINE, area->width,
		    kl_tr("The brightness of this display cannot be changed here."), kwl_status_soft);
	}

	/* The scale under it. */
	display_draw_scale(server, command, area, &briefs[chosen], top);
}

/* Takes a press let go on a place of the page: a display chosen, or a step of the scale. */
static void
display_page_act(
	struct kwl_server *server,
	const struct kwl_status_item *item,
	int32_t x)
{
	(void)x;

	/* Each place's action. */
	switch (item->action) {
	case DISPLAY_ACT_CHOOSE:
		/* The page is of that display from now. */
		display_view.chosen = item->index;
		display_view.failed = 0U;
		kwl_status_panel_damage(server);
		break;
	case DISPLAY_ACT_SCALE:
		display_choose_step(server, item->index);
		break;
	default:
		break;
	}
}

/* The page comes: of the display the popup is on, nothing failed. */
static void
display_page_opened(
	struct kwl_server *server)
{
	(void)server;

	/* Nothing chosen yet. */
	display_view.chosen = 0U;
	display_view.failed = 0U;
}

/* Asks for a step of the scale on the chosen display, as it is now; a failure is said on the page. */
static void
display_choose_step(
	struct kwl_server *server,
	unsigned scale120)
{
	struct kwl_display_brief briefs[KWL_COMPOSE_DISPLAYS];
	char key[KWL_DISPLAYS_KEY];
	const struct kwl_display_brief *brief;
	unsigned step;
	unsigned offered;
	size_t count;
	int chosen;
	int error;

	/* The chosen display as it is now. */
	count = kwl_displays_briefs(server, briefs, KWL_COMPOSE_DISPLAYS);
	chosen = display_chosen(briefs, count);
	if (chosen < 0)
		return;
	brief = &briefs[chosen];
	if (brief->why != 0U)
		return;

	/* A step it still offers. */
	offered = 0U;
	for (step = 0U; step < brief->offered_count; step++) {
		if (brief->offered[step] == scale120)
			offered = 1U;
	}
	if (offered == 0U)
		return;

	/* Chosen; the popup is placed again at its new size by the next drawing. */
	(void)snprintf(key, sizeof(key), "%s", brief->key);
	error = kwl_displays_choose_scale(server, key, scale120);
	display_view.failed = error != 0;
	server->dirty = 1;
}

/* Finds the display the page is about: the chosen one, else the popup's output's, else the first; -1 without any. */
static int
display_chosen(
	const struct kwl_display_brief *briefs,
	size_t count)
{
	unsigned slot;
	unsigned hash;
	size_t index;

	/* The chosen one, while it is still there. */
	if (display_view.chosen != 0U) {
		for (index = 0U; index < count; index++) {
			hash = display_hash(briefs[index].key);
			if (hash == display_view.chosen)
				return (int)index;
		}

		/* It went: the choice goes back to the popup's. */
		display_view.chosen = 0U;
		display_view.failed = 0U;
	}

	/* The popup's output's. */
	slot = kwl_status_panel_open_output();
	for (index = 0U; index < count; index++) {
		if (briefs[index].slot == slot)
			return (int)index;
	}

	/* Succeeded: the first, or none. */
	return count > 0U ? 0 : -1;
}

/* Gives the FNV-1a of a display's key, never 0. */
static unsigned
display_hash(
	const char *key)
{
	uint32_t hash;

	/* Each byte in turn. */
	hash = 2166136261U;
	while (*key != '\0') {
		hash ^= (unsigned char)*key;
		hash *= 16777619U;
		key++;
	}

	/* 0 is the choice of none. */
	if (hash == 0U)
		hash = 1U;

	/* Succeeded: the hash. */
	return hash;
}

/* Reads the light as it is shown: the one asked for while a drag or a moment after holds it, else the panel's.  Returns 0 or the error of having none. */
static int
display_light_read(
	struct kwl_server *server,
	unsigned *percent)
{
	unsigned value;
	uint64_t now;
	int error;

	/* The panel's; without one there is nothing to show. */
	error = kwl_displays_light(server, &value);
	if (error != 0)
		return error;

	/* The one asked for, for a while. */
	now = kwl_milliseconds();
	if (display_view.dragging != 0U || now < display_view.until_ms)
		value = display_view.light;
	*percent = value;

	/* Succeeded: the value to show. */
	return 0;
}

/* Tells whether a display has a light that can be set: the built-in panel, while its light is read. */
static int
display_light_shown(
	struct kwl_server *server,
	const struct kwl_display_brief *brief)
{
	unsigned value;
	int error;

	/* Only the built-in panel has one. */
	if (brief->internal == 0U)
		return 0;

	/* And only while it can be read. */
	error = kwl_displays_light(server, &value);
	if (error != 0)
		return 0;

	/* Succeeded: it has one. */
	return 1;
}

/* Gives the height of the light's part: its name and slider, or the words that say it cannot be changed. */
static int32_t
display_light_height(
	struct kwl_server *server,
	int light,
	int32_t width)
{
	unsigned lines;

	/* The name and the slider. */
	if (light)
		return DISPLAY_LIGHT_HEIGHT;

	/* The words' lines and a little under them. */
	lines = display_wrap(server, kl_tr("The brightness of this display cannot be changed here."), width, NULL, NULL);
	return (int32_t)lines * DISPLAY_LINE + DISPLAY_LINES_BELOW;
}

/* Keeps a wheel's light in the choice, once its steps have stopped. */
static void
display_keep_light(
	void *context,
	struct kwl_timer *timer)
{
	(void)timer;

	/* The value last asked for. */
	(void)kwl_displays_light_slide(context, display_view.light, 1U);
}

/* Draws the light's part of the right pane: the sun, the name, the value and the slider. */
static void
display_draw_light(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_area *area)
{
	struct kwl_status_rect track;
	char word[16];
	unsigned value;
	int error;

	/* Nothing without a light. */
	error = display_light_read(server, &value);
	if (error != 0)
		return;

	/* The sun, the name and the value. */
	display_draw_icon(server, command, GLASS_ICON_SUN, area->x + DISPLAY_INSET, area->y + DISPLAY_LIGHT_BASELINE - 16, DISPLAY_ICON);
	glass_draw_text(server, command, SIZE_TITLE, area->x + DISPLAY_NAME_LEFT, area->y + DISPLAY_LIGHT_BASELINE, kl_tr("Brightness"),
	    area->width / 2, kwl_status_ink);
	(void)snprintf(word, sizeof(word), "%u%%", value);
	display_draw_value(server, command, area, area->y + DISPLAY_LIGHT_BASELINE, word);

	/* The slider under them. */
	track.x = area->x + DISPLAY_INSET;
	track.y = area->y + DISPLAY_LIGHT_TRACK;
	track.width = area->width - 2 * DISPLAY_INSET;
	track.height = KWL_STATUS_KNOB;
	kwl_status_draw_slider(server, command, &track, value, 1U);
}

/* Draws the scale's part of the right pane, from a top of its contents: the name, the scale now, a failure, and the steps or why there are none. */
static void
display_draw_scale(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_area *area,
	const struct kwl_display_brief *brief,
	int32_t top)
{
	struct kwl_status_rect place;
	char word[16];
	unsigned step;
	int32_t steps;

	/* The monitor, the name and the scale now. */
	display_draw_icon(server, command, GLASS_ICON_MONITOR, area->x + DISPLAY_INSET, area->y + top + DISPLAY_SCALE_ICON, DISPLAY_ICON);
	glass_draw_text(server, command, SIZE_TITLE, area->x + DISPLAY_NAME_LEFT, area->y + top + DISPLAY_SCALE_BASELINE, kl_tr("Scale"),
	    area->width / 2, kwl_status_ink);
	if (brief->scale != 0U) {
		(void)snprintf(word, sizeof(word), "%u%%", brief->scale);
		display_draw_value(server, command, area, area->y + top + DISPLAY_SCALE_BASELINE, word);
	}

	/* A failure above the steps, which move down for it. */
	steps = top + DISPLAY_SCALE_STEPS;
	if (display_view.failed) {
		display_draw_words(server, command, area->x + DISPLAY_INSET, area->y + steps + DISPLAY_LINE_BASELINE, area->width,
		    kl_tr("The scale could not be changed."), kwl_status_warning);
		steps += DISPLAY_LINE;
	}

	/* Why there are no steps. */
	if (brief->why != 0U) {
		display_draw_words(server, command, area->x + DISPLAY_INSET, area->y + steps + DISPLAY_LINE_BASELINE, area->width,
		    display_reason(brief->why), kwl_status_soft);
		return;
	}

	/* The steps. */
	for (step = 0U; step < brief->offered_count; step++) {
		display_step_place(area->width, steps, brief->offered_count, step, &place);
		place.x += area->x;
		place.y += area->y;
		display_draw_step(server, command, &place, brief->offered[step], brief->current);
	}
}

/* Draws one step of the scale: the accent's fill with its ink when it is the scale now, else a pale ground with the page's ink. */
static void
display_draw_step(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_rect *place,
	unsigned scale120,
	unsigned current)
{
	char word[16];
	float ground[4];
	float words[4];
	float alpha;
	unsigned kept;

	/* The ground is the fill for the one now, and a pale one that darkens under the pointer for another. */
	kwl_hover_probe(server, place->x, place->y, place->width, place->height);
	alpha = 0.14f;
	if (server->pointer_x >= place->x && server->pointer_x < place->x + place->width &&
	    server->pointer_y >= place->y && server->pointer_y < place->y + place->height)
		alpha = 0.24f;
	memcpy(words, kwl_status_ink, sizeof(words));
	if (scale120 == current) {
		alpha = 1.0f;
		kwl_accent_colour(server, server->dark, KWL_ACCENT_INK, 1.0f, words);
	}

	/* The button. */
	kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, alpha, ground);
	kept = kwl_accent_as_is(server);
	glass_draw_solid(server, command, (float)place->x, (float)place->y, (float)place->width, (float)place->height, (float)DISPLAY_STEP_RADIUS, ground);
	kwl_accent_done(server, kept);

	/* Its percent in the middle; the accent's ink is drawn as it is. */
	(void)snprintf(word, sizeof(word), "%u%%", kwl_scale_percent(scale120));
	kept = server->keep_colours;
	if (scale120 == current)
		kept = kwl_accent_as_is(server);
	glass_draw_text_centred(server, command, SIZE_BAR, place->x + place->width / 2, place->y + place->height / 2 + 5, word, place->width, words);
	kwl_accent_done(server, kept);
}

/* Places one step of the scale, from a top: five share one row when they fit it, and any other number takes as many rows as the width asks. */
static void
display_step_place(
	int32_t width,
	int32_t top,
	unsigned count,
	unsigned index,
	struct kwl_status_rect *rect)
{
	unsigned across;
	int32_t fifth;

	/* The usual five, each a fifth of the row. */
	fifth = (width - 2 * DISPLAY_INSET - ((int32_t)DISPLAY_STEP_ROW - 1) * DISPLAY_STEP_ROW_GAP) / (int32_t)DISPLAY_STEP_ROW;
	if (count == DISPLAY_STEP_ROW && fifth >= DISPLAY_STEP_LEAST) {
		rect->x = DISPLAY_INSET + (int32_t)index * (fifth + DISPLAY_STEP_ROW_GAP);
		rect->y = top;
		rect->width = fifth;
		rect->height = DISPLAY_STEP_HEIGHT;
		return;
	}

	/* As many a row as fit within the inset, at least one. */
	across = (unsigned)((width - 2 * DISPLAY_INSET + DISPLAY_STEP_GAP) / (DISPLAY_STEP_WIDTH + DISPLAY_STEP_GAP));
	if (across == 0U)
		across = 1U;

	/* Its column and row. */
	rect->x = DISPLAY_INSET + (int32_t)(index % across) * (DISPLAY_STEP_WIDTH + DISPLAY_STEP_GAP);
	rect->y = top + (int32_t)(index / across) * (DISPLAY_STEP_HEIGHT + DISPLAY_STEP_GAP);
	rect->width = DISPLAY_STEP_WIDTH;
	rect->height = DISPLAY_STEP_HEIGHT;
}

/* Gives the height of the scale's part: its name, a failure, and the steps or the reason. */
static int32_t
display_scale_height(
	struct kwl_server *server,
	const struct kwl_display_brief *brief,
	int32_t width)
{
	struct kwl_status_rect place;
	int32_t height;

	/* The name's line. */
	height = DISPLAY_SCALE_STEPS;
	if (display_view.failed)
		height += DISPLAY_LINE;

	/* The reason's lines. */
	if (brief->why != 0U) {
		height += (int32_t)display_wrap(server, display_reason(brief->why), width, NULL, NULL) * DISPLAY_LINE;
		return height;
	}

	/* The bottom of the last step. */
	if (brief->offered_count > 0U) {
		display_step_place(width, 0, brief->offered_count, brief->offered_count - 1U, &place);
		height += place.y + place.height;
	}

	/* Succeeded: the height. */
	return height;
}

/* Gives why a display's scale cannot be chosen now, in the words of Settings, the first reason that holds. */
static const char *
display_reason(
	unsigned why)
{
	/* Each reason. */
	if ((why & KWL_SCALE_WHY_FIXED) != 0U)
		return kl_tr("This display only supports 100% scale.");
	if ((why & KWL_SCALE_WHY_ALONE) != 0U)
		return kl_tr("Scale is controlled by the primary display while mirroring.");
	if ((why & KWL_SCALE_WHY_BUSY) != 0U)
		return kl_tr("The scale cannot be changed while a mode change or game is active.");

	/* Succeeded: it shows nothing now. */
	return kl_tr("This display is not currently shown.");
}

/* Breaks words into the lines of the right pane; start and length may be NULL.  Returns how many lines. */
static unsigned
display_wrap(
	struct kwl_server *server,
	const char *text,
	int32_t width,
	size_t *start,
	size_t *length)
{
	size_t starts[DISPLAY_LINES];
	size_t lengths[DISPLAY_LINES];
	unsigned lines;
	unsigned index;

	/* Within the words' inset on both sides. */
	lines = kwl_text_wrap(server, SIZE_BAR, text, width - 2 * DISPLAY_INSET, DISPLAY_LINES, starts, lengths);

	/* Each line, for a caller that draws them. */
	for (index = 0U; index < lines; index++) {
		if (start != NULL)
			start[index] = starts[index];
		if (length != NULL)
			length[index] = lengths[index];
	}

	/* Succeeded: how many lines. */
	return lines;
}

/* Draws words wrapped from a baseline, a line at a time. */
static void
display_draw_words(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t baseline,
	int32_t width,
	const char *text,
	const float *colour)
{
	size_t start[DISPLAY_LINES];
	size_t length[DISPLAY_LINES];
	char line[160];
	unsigned lines;
	unsigned index;

	/* Where the words break. */
	lines = display_wrap(server, text, width, start, length);

	/* Each line below the one before. */
	for (index = 0U; index < lines; index++) {
		(void)snprintf(line, sizeof(line), "%.*s", (int)length[index], text + start[index]);
		glass_draw_text(server, command, SIZE_BAR, x, baseline + (int32_t)index * DISPLAY_LINE, line, width - 2 * DISPLAY_INSET, colour);
	}
}

/* Draws a value at the right end of the pane's contents. */
static void
display_draw_value(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_area *area,
	int32_t baseline,
	const char *text)
{
	int32_t width;

	/* Ends at the inset. */
	width = glass_text_width(server, SIZE_BAR, text);
	glass_draw_text(server, command, SIZE_BAR, area->x + area->width - DISPLAY_INSET - width, baseline, text, width, kwl_status_soft);
}

/* Draws an icon in the accent that reads on the card. */
static void
display_draw_icon(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned icon,
	int32_t x,
	int32_t y,
	int32_t side)
{
	float colour[4];
	unsigned kept;

	/* The accent's colour as it is. */
	kwl_accent_colour(server, server->dark, KWL_ACCENT_TEXT, 1.0f, colour);
	kept = kwl_accent_as_is(server);
	glass_draw_icon(server, command, icon, x, y, (unsigned)side, colour);
	kwl_accent_done(server, kept);
}
