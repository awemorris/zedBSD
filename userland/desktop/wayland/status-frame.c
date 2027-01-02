/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The drawing of the system indicator's popup as its view lays it out
 * (status-frame.h): the shadow and the glass, the recording's band, a lower
 * page's head, each pane's card with its contents cut to their place, the
 * mark of a pane that scrolls, a top page's foot and the ring of the
 * keyboard's focus.  What the panes show is their page's (status-page.h).
 * Nothing here keeps state; only the event loop's thread draws.
 */

#include "glass.h"
#include "status-frame.h"
#include <keiland/keiland.h>

#include <stdio.h>
#include <string.h>

/* How far below the popup its shadow falls. */
#define STATUS_SHADOW_DROP		6.0f

/* How much wider than itself a pane without a card is cut, for a slider's knob. */
#define STATUS_CUT_SPARE		2

/* The head: the back button's corners, the words' baseline, and the mute button's picture. */
#define STATUS_BACK_RADIUS		12.0f
#define STATUS_TITLE_BASELINE		25
#define STATUS_MUTE_ICON		20

/* A Settings button: its corners, its picture, the gap to its word and what it keeps inside. */
#define STATUS_SETTINGS_RADIUS		11.0f
#define STATUS_SETTINGS_ICON		16
#define STATUS_SETTINGS_GAP		6
#define STATUS_SETTINGS_PADDING		4

/* The baseline of the words of a button or of the foot, and the shown title's line and its place above the foot's bottom. */
#define STATUS_FOOT_BASELINE		22
#define STATUS_TAB_LINE			2
#define STATUS_TAB_LINE_UP		6

/* The battery's picture from the foot's left, its widths, and the gap to its charge. */
#define STATUS_BATTERY_LEFT		4
#define STATUS_BATTERY_PICTURE		25
#define STATUS_BATTERY_PLUGGED		38
#define STATUS_BATTERY_GAP		8

/* The recording's band: its mark's middle from the left, the words' start and baseline. */
#define STATUS_MARK_CENTRE		18
#define STATUS_MARK_WORDS		34
#define STATUS_MARK_BASELINE		20

/* The mark of a pane that scrolls: in from its right, its width, corners, least length and opacity. */
#define STATUS_SCROLL_RIGHT		3
#define STATUS_SCROLL_WIDTH		4
#define STATUS_SCROLL_RADIUS		2.0f
#define STATUS_SCROLL_LEAST		24
#define STATUS_SCROLL_ALPHA		0.5f

/* The focus's ring: how far outside its place, how thick, and the corners of a head's or foot's place without its own. */
#define STATUS_RING_OUT			2
#define STATUS_RING_THICKNESS		2.0f
#define STATUS_RING_RADIUS		9.0f

static void status_draw_ground(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_view *view);
static void status_draw_mark(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_view *view);
static void status_draw_head(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_view *view);
static void status_draw_head_control(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_view *view, const struct kwl_status_page_ops *ops);
static void status_draw_panes(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_view *view);
static void status_draw_foot(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_view *view);
static void status_draw_scrolls(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_view *view);
static void status_draw_scroll_mark(struct kwl_server *server, struct kwl_list *command, int32_t right, int32_t top, int32_t seen, int32_t limit, int32_t scroll);
static void status_draw_focus(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_view *view);
static void status_draw_focus_item(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_view *view);
static void status_draw_ring(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_rect *rect, float radius);
static void status_draw_settings(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_rect *rect);
static void status_draw_card(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_rect *rect, float radius);
static const struct kwl_status_place *status_find_place(const struct kwl_status_view *view, enum kwl_status_place_kind kind, const char *name);
static unsigned status_accent(struct kwl_server *server, unsigned part, float alpha, float *colour);
static void status_cut(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_rect *rect, VkRect2D *saved);
static void status_uncut(struct kwl_server *server, struct kwl_list *command, const VkRect2D *saved);

/*
 * Draws the open popup, from its ground up.
 */
void
kwl_status_frame_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_view *view)
{
	status_draw_ground(server, command, view);
	status_draw_mark(server, command, view);
	status_draw_head(server, command, view);
	status_draw_panes(server, command, view);
	status_draw_scrolls(server, command, view);
	status_draw_foot(server, command, view);
	status_draw_focus(server, command, view);
}

/* Draws the popup's shadow, as the bar's other popups cast it, and its glass, as white as theirs. */
static void
status_draw_ground(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_view *view)
{
	const struct kwl_status_rect *popup;
	struct glass_shape shape;

	/* The shadow. */
	popup = &view->frame.box;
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
	struct kwl_list *command,
	const struct kwl_status_view *view)
{
	const struct kwl_status_rect *mark;
	const char *microphone;
	const char *sound;
	char words[256];
	unsigned recording;
	float centre;
	float middle;

	/* Only while something is recorded. */
	mark = &view->frame.mark;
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
	struct kwl_list *command,
	const struct kwl_status_view *view)
{
	const struct kwl_status_page_ops *ops;
	const struct kwl_status_place *back;
	const struct kwl_status_place *settings;
	const struct kwl_status_place *control;
	const char *title;
	float accent[4];
	unsigned kept;
	int32_t title_x;
	int32_t limit;

	/* Only a lower page has a head. */
	if (view->frame.head.height == 0)
		return;
	ops = kwl_status_panel_page_ops(server, view->page);

	/* Back, a card with its mark. */
	back = status_find_place(view, KWL_STATUS_PLACE_BACK, "back");
	settings = status_find_place(view, KWL_STATUS_PLACE_SETTINGS, "settings");
	if (back == NULL || settings == NULL)
		return;
	status_draw_card(server, command, &back->rect, STATUS_BACK_RADIUS);
	kept = status_accent(server, KWL_ACCENT_TEXT, 1.0f, accent);
	glass_draw_text_centred(server, command, SIZE_TITLE, back->rect.x + back->rect.width / 2, back->rect.y + STATUS_TITLE_BASELINE, "\xe2\x80\xb9", back->rect.width, accent);
	kwl_accent_done(server, kept);

	/* The title, cut before the control or Settings. */
	control = status_find_place(view, KWL_STATUS_PLACE_HEAD, "head-mute");
	if (control == NULL)
		control = status_find_place(view, KWL_STATUS_PLACE_HEAD, "head");
	if (control == NULL)
		control = settings;
	title_x = back->rect.x + back->rect.width + KWL_STATUS_HEAD_TITLE_GAP;
	limit = control->rect.x - KWL_STATUS_HEAD_CONTROL_GAP - title_x;
	if (ops->title != NULL) {
		title = ops->title();
		glass_draw_text(server, command, SIZE_TITLE, title_x, view->frame.head.y + STATUS_TITLE_BASELINE, title, limit, kwl_status_ink);
	}

	/* The control and Settings. */
	status_draw_head_control(server, command, view, ops);
	status_draw_settings(server, command, &settings->rect);
}

/* Draws the head's control as it is now, faint when it cannot be used. */
static void
status_draw_head_control(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_view *view,
	const struct kwl_status_page_ops *ops)
{
	const struct kwl_status_place *place;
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
	place = status_find_place(view, KWL_STATUS_PLACE_HEAD, "head");
	if (place != NULL && head.kind == KWL_STATUS_HEAD_SWITCH)
		kwl_status_draw_switch(server, command, place->rect.x, place->rect.y, head.on, head.usable);
	if (place != NULL && head.kind == KWL_STATUS_HEAD_WORD && head.word != NULL) {
		kept = status_accent(server, KWL_ACCENT_TEXT, alpha, accent);
		glass_draw_text(server, command, SIZE_BAR, place->rect.x + KWL_STATUS_WORD_PADDING / 2, place->rect.y + STATUS_FOOT_BASELINE, head.word, place->rect.width - KWL_STATUS_WORD_PADDING, accent);
		kwl_accent_done(server, kept);
	}

	/* A slider's mute button. */
	place = status_find_place(view, KWL_STATUS_PLACE_HEAD, "head-mute");
	if (place != NULL) {
		icon = GLASS_ICON_VOLUME_2;
		if (head.muted)
			icon = GLASS_ICON_VOLUME_MUTED;
		kept = status_accent(server, KWL_ACCENT_TEXT, alpha, accent);
		glass_draw_icon(server, command, icon, place->rect.x + (place->rect.width - STATUS_MUTE_ICON) / 2, place->rect.y + (place->rect.height - STATUS_MUTE_ICON) / 2, STATUS_MUTE_ICON, accent);
		kwl_accent_done(server, kept);
	}

	/* The slider's track. */
	place = status_find_place(view, KWL_STATUS_PLACE_HEAD_SLIDER, "head-slider");
	if (place != NULL)
		kwl_status_draw_slider(server, command, &place->rect, head.value, head.usable);
}

/* Draws the panes: each one's card, and its contents cut to their place. */
static void
status_draw_panes(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_view *view)
{
	const struct kwl_status_page_ops *ops;
	struct kwl_status_area area;
	struct kwl_status_rect card;
	struct kwl_status_rect cut;
	VkRect2D saved;
	int32_t spare;
	unsigned pane;

	ops = kwl_status_panel_page_ops(server, view->page);
	for (pane = 0U; pane < view->frame.pane_count; pane++) {
		kwl_status_area_of(&view->frame, view->scroll, pane, &area);

		/* The card, moved and cut to the view when the panes are stacked and scroll as one. */
		if (ops->cards) {
			card = view->frame.panes[pane];
			if (view->frame.stacked) {
				card.y -= view->scroll[0];
				status_cut(server, command, &view->frame.view, &saved);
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
		ops->draw(server, command, pane, &area, &view->lists[pane]);
		status_uncut(server, command, &saved);
	}
}

/* Draws a top page's foot: the battery, the three pages' titles with the shown one marked, and Settings. */
static void
status_draw_foot(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_view *view)
{
	const struct kwl_status_page_ops *ops;
	const struct kwl_status_place *place;
	const char *title;
	char percent[16];
	float accent[4];
	float line[4];
	unsigned plugged;
	unsigned index;
	unsigned kept;
	int32_t x;
	int32_t width;

	/* Only a top page has a foot. */
	if (view->frame.foot.height == 0)
		return;

	/* The battery's picture and charge, on a machine with one. */
	place = status_find_place(view, KWL_STATUS_PLACE_BATTERY, "battery-more");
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
	for (index = 0U; index < view->place_count; index++) {
		place = &view->places[index];
		if (place->kind != KWL_STATUS_PLACE_TAB)
			continue;
		ops = kwl_status_panel_page_ops(server, (enum kwl_status_page)place->index);
		title = ops->title();
		x = place->rect.x + view->tab_gap / 2;
		width = place->rect.width - view->tab_gap;
		if ((enum kwl_status_page)place->index != view->page) {
			glass_draw_text(server, command, SIZE_BAR, x, place->rect.y + STATUS_FOOT_BASELINE, title, width, kwl_status_soft);
			continue;
		}
		kept = status_accent(server, KWL_ACCENT_TEXT, 1.0f, accent);
		glass_draw_text(server, command, SIZE_BAR, x, place->rect.y + STATUS_FOOT_BASELINE, title, width, accent);
		kwl_accent_done(server, kept);
		kept = status_accent(server, KWL_ACCENT_FILL, 1.0f, line);
		glass_draw_solid(server, command, (float)x, (float)(place->rect.y + place->rect.height - STATUS_TAB_LINE_UP), (float)width, (float)STATUS_TAB_LINE, (float)STATUS_TAB_LINE / 2.0f, line);
		kwl_accent_done(server, kept);
	}

	/* Settings. */
	place = status_find_place(view, KWL_STATUS_PLACE_SETTINGS, "settings");
	if (place != NULL)
		status_draw_settings(server, command, &place->rect);
}

/* Draws the mark of each pane that scrolls; stacked panes scroll as one, by the view. */
static void
status_draw_scrolls(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_view *view)
{
	const struct kwl_status_rect *card;
	struct kwl_status_area area;
	unsigned pane;

	/* One for the stack, at the view's right. */
	if (view->frame.stacked) {
		status_draw_scroll_mark(server, command, view->frame.view.x + view->frame.view.width, view->frame.view.y, view->frame.view.height, view->frame.limits[0], view->scroll[0]);
		return;
	}

	/* Each pane's at its card's right, along what is seen of it. */
	for (pane = 0U; pane < view->frame.pane_count; pane++) {
		card = &view->frame.panes[pane];
		kwl_status_area_of(&view->frame, view->scroll, pane, &area);
		status_draw_scroll_mark(server, command, card->x + card->width, area.top, area.height, view->frame.limits[pane], view->scroll[pane]);
	}
}

/*
 * Draws the upright line that shows how far a pane is scrolled: as long as
 * what is seen is of the whole, at least 24, moving down with the scroll.
 * Nothing when the pane does not scroll.
 */
static void
status_draw_scroll_mark(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t right,
	int32_t top,
	int32_t seen,
	int32_t limit,
	int32_t scroll)
{
	float colour[4];
	int32_t length;
	int32_t y;

	/* Only what scrolls and is seen. */
	if (limit <= 0 || seen <= 0)
		return;

	/* The length for the share seen, within the pane. */
	length = seen * seen / (seen + limit);
	if (length < STATUS_SCROLL_LEAST)
		length = STATUS_SCROLL_LEAST;
	if (length > seen)
		length = seen;

	/* Down by the share scrolled, in the soft colour, half seen through. */
	y = top + (seen - length) * scroll / limit;
	memcpy(colour, kwl_status_soft, sizeof(colour));
	colour[3] = STATUS_SCROLL_ALPHA;
	glass_draw_solid(server, command, (float)(right - STATUS_SCROLL_RIGHT - STATUS_SCROLL_WIDTH), (float)y, (float)STATUS_SCROLL_WIDTH, (float)length, STATUS_SCROLL_RADIUS, colour);
}

/* Draws the ring around the place in focus: a pane's item, or the head's or the foot's place. */
static void
status_draw_focus(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_view *view)
{
	const struct kwl_status_place *place;
	float radius;

	/* Only once a key was used. */
	if (!view->focused)
		return;
	if (view->focus.kind == KWL_STATUS_PLACE_ITEM) {
		status_draw_focus_item(server, command, view);
		return;
	}

	/* A head's or a foot's place, where it is now, with the corners it is drawn with. */
	place = status_find_place(view, view->focus.kind, view->focus.name);
	if (place == NULL)
		return;
	radius = STATUS_RING_RADIUS;
	if (place->kind == KWL_STATUS_PLACE_BACK) {
		radius = STATUS_BACK_RADIUS;
	} else if (place->kind == KWL_STATUS_PLACE_SETTINGS) {
		radius = STATUS_SETTINGS_RADIUS;
	} else if (place->kind == KWL_STATUS_PLACE_HEAD && view->head.kind == KWL_STATUS_HEAD_SWITCH) {
		radius = (float)place->rect.height / 2.0f;
	}
	status_draw_ring(server, command, &place->rect, radius);
}

/* Draws the ring around a pane's item in focus, cut to what is seen of the pane and the ring's width around. */
static void
status_draw_focus_item(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_view *view)
{
	const struct kwl_status_list *list;
	const struct kwl_status_item *item;
	struct kwl_status_area area;
	struct kwl_status_rect rect;
	struct kwl_status_rect cut;
	VkRect2D saved;
	unsigned index;
	int differs;

	/* Nothing of a pane out of sight. */
	kwl_status_area_of(&view->frame, view->scroll, view->focus.pane, &area);
	if (area.height <= 0)
		return;

	/* The item that is the place in focus. */
	list = &view->lists[view->focus.pane];
	for (index = 0U; index < list->count; index++) {
		item = &list->items[index];
		if (item->action != view->focus.action || item->index != view->focus.index)
			continue;
		differs = strcmp(item->name, view->focus.name);
		if (differs != 0)
			continue;

		/* Where it is scrolled to, cut with the pane. */
		rect.x = area.x + item->rect.x;
		rect.y = area.y + item->rect.y;
		rect.width = item->rect.width;
		rect.height = item->rect.height;
		cut.x = area.x - STATUS_RING_OUT;
		cut.y = area.top - STATUS_RING_OUT;
		cut.width = area.width + 2 * STATUS_RING_OUT;
		cut.height = area.height + 2 * STATUS_RING_OUT;
		status_cut(server, command, &cut, &saved);
		status_draw_ring(server, command, &rect, (float)item->radius);
		status_uncut(server, command, &saved);
		return;
	}
}

/* Draws the focus's ring outside a place, in the accent's fill, its corners around the place's. */
static void
status_draw_ring(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_rect *rect,
	float radius)
{
	struct glass_shape shape;
	unsigned kept;

	/* The outline's shape, a little larger than the place. */
	glass_shape_init(&shape, (float)(rect->x - STATUS_RING_OUT), (float)(rect->y - STATUS_RING_OUT), (float)(rect->width + 2 * STATUS_RING_OUT), (float)(rect->height + 2 * STATUS_RING_OUT));
	shape.mode = MODE_RING;
	shape.radius = radius + (float)STATUS_RING_OUT;
	shape.soft = STATUS_RING_THICKNESS;

	/* In the accent as it is. */
	kept = status_accent(server, KWL_ACCENT_FILL, 1.0f, shape.color);
	glass_shape_draw(server, command, &shape);
	kwl_accent_done(server, kept);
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

/* Finds a place of the head or the foot by what it is and its name, or NULL. */
static const struct kwl_status_place *
status_find_place(
	const struct kwl_status_view *view,
	enum kwl_status_place_kind kind,
	const char *name)
{
	const struct kwl_status_place *place;
	unsigned index;
	int differs;

	/* Each place. */
	for (index = 0U; index < view->place_count; index++) {
		place = &view->places[index];
		if (place->kind != kind)
			continue;
		differs = strcmp(place->name, name);
		if (differs == 0)
			return place;
	}

	/* Not there. */
	return NULL;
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
