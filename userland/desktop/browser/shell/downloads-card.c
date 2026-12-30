/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The card of the downloads, at the top right of a window: the newest
 * downloads, how far each came or why it failed, a button that cancels or
 * takes away each, and a button that shows their folder in Files.
 *
 * When it shows and goes is the rule's (downloads-rule.c): it opens by itself
 * for a while when a download begins or ends, and the person opens and closes
 * it with Downloads in the titlebar or the menu.  It is drawn into memory
 * with libkeiland's widgets and copied over every frame by the drawing thread
 * (shell_render_overlay_right), as the question's card is (prompt.c).  The
 * pointer and fingers on it are its own; a press elsewhere closes it and goes
 * to the page, and the keys stay the page's but Esc, which closes one the
 * person opened.  Everything here is the window's thread's.
 */

#include "shell/internal.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The card's widest and narrowest, and its room from the row of tabs and the window's right side, in units (pixels at 100 %). */
#define CARD_WIDTH_MAX		360
#define CARD_WIDTH_MIN		80
#define CARD_MARGIN		8

/* A row's height, the most rows, and the room below them for the button of the folder. */
#define CARD_ROW		56
#define CARD_BOTTOM		48

/* The room at a row's sides, the size of its button and the button of the folder's height. */
#define CARD_PAD		12
#define CARD_CLEAR		24
#define CARD_FILES_HEIGHT	28

/* The sizes of the name and of the line under it, the room between them, and the bar's height and place in the row. */
#define CARD_NAME_PX		13
#define CARD_STATE_PX		12
#define CARD_LINE_GAP		4
#define CARD_BAR		3
#define CARD_BAR_TOP		48

/* The widgets' ids: a row's button (its index is the download's id) and the button of the folder. */
#define CARD_ID_CLEAR		1U
#define CARD_ID_FILES		2U

/* How soon a card whose buttons still move is drawn again, in milliseconds. */
#define CARD_MOVING_MS		16

/* The parts of a row's lines that are longest: a name, and a size of how far with the origin. */
#define CARD_TEXT		600

/* What a drawing found clicked. */
enum card_action {
	CARD_ACTION_NONE,
	CARD_ACTION_FILES,
	CARD_ACTION_CLEAR
};

static enum card_action card_draw(struct shell_downloads_card *card, const struct shell_downloads *downloads, struct kl_text *text,
    struct shell_render *render, uint64_t now_ms, uint64_t *id);
static void card_row(struct kl_canvas *canvas, struct kl_text *text, const struct shell_download *download, int top, int width);
static void card_state(const struct shell_download *download, char *out, size_t size);
static const char *card_failure(int error);
static void card_act(struct shell_downloads_card *card, struct shell_downloads *downloads, struct kl_text *text,
    struct shell_render *render, uint64_t now_ms, enum card_action action, uint64_t id);
static void card_refresh(struct shell_downloads_card *card, struct shell_downloads *downloads, struct kl_text *text,
    struct shell_render *render, uint64_t now_ms);
static void card_hide(struct shell_downloads_card *card, struct shell_render *render);
static void card_log(struct shell_downloads_card *card, int showing);
static int card_inside(const struct shell_downloads_card *card, int x, int y);
static int card_motion(struct shell_downloads_card *card, int x, int y);
static int card_pixels(unsigned scale, int units);
static const char *card_tr(const char *english);

/* Makes a window's card, not showing (without memory for its widgets it never shows, and Downloads opens the folder). */
void
shell_downloads_card_open(
	struct shell_downloads_card *card)
{
	/* Nothing shows. */
	memset(card, 0, sizeof(*card));
	card->scale = KL_SCALE_BASE;

	/* The widgets' input. */
	card->ui = kl_ui_create();
	if (card->ui == NULL) {
		printf("ZBROWSER ERROR downloads-ui error=%d\n", ENOMEM);
		fflush(stdout);
	}
}

/* Releases the card's memory. */
void
shell_downloads_card_close(
	struct shell_downloads_card *card)
{
	/* The widgets and the card's memory. */
	if (card->ui != NULL)
		kl_ui_destroy(card->ui);
	free(card->pixels);

	/* Nothing is held any more. */
	memset(card, 0, sizeof(*card));
}

/*
 * Looks at the card in a round of the loop, after the question's card and the
 * notice: takes the news and the person's asking, shows, draws or takes it
 * away.  block is what keeps it away, width and height the window's in
 * pixels, top the rows the row of tabs takes, scale the window's (96ths).
 * A request for the folder is left in card->files_wanted.
 *
 * Returns in how many milliseconds to look again (-1: no need).
 */
int
shell_downloads_card_round(
	struct shell_downloads_card *card,
	struct shell_downloads *downloads,
	struct kl_text *text,
	struct shell_render *render,
	enum shell_downloads_block block,
	uint32_t width,
	uint32_t height,
	uint32_t top,
	unsigned scale,
	uint64_t now_ms)
{
	enum shell_downloads_change change;
	uint64_t id;
	int started;
	int finished;
	int toggled;
	int timeout;
	int resized;

	/* The news and the asking, taken once. */
	started = card->started;
	finished = card->finished;
	toggled = card->toggled;
	card->started = 0;
	card->finished = 0;
	card->toggled = 0;

	/* The size the card is placed in; one that shows is drawn again when it changed. */
	if (scale == 0U)
		scale = KL_SCALE_BASE;
	resized = width != card->window_width || height != card->window_height || top != card->top || scale != card->scale;
	card->window_width = width;
	card->window_height = height;
	card->top = top;
	card->scale = scale;
	if (card->ui != NULL)
		kl_ui_set_scale(card->ui, scale);

	/* A card that cannot be drawn, or has nothing to list, leaves the folder to Downloads. */
	if (card->ui == NULL || text == NULL || downloads->count == 0U) {
		if (toggled && !card->rule.showing)
			card->files_wanted = 1;
		if (card->rule.showing)
			card_hide(card, render);
		return -1;
	}

	/* What the rule makes of it. */
	change = shell_downloads_step(&card->rule, started, finished, toggled, block, card->over, now_ms, &timeout);
	id = 0U;
	switch (change) {
	case SHELL_DOWNLOADS_SHOW:
		card->over = 0;
		card->pressed = 0;
		(void)card_draw(card, downloads, text, render, now_ms, &id);
		card_log(card, 1);
		break;
	case SHELL_DOWNLOADS_HIDE:
		shell_render_overlay(render, NULL, 0U, 0U, SHELL_OVERLAY_MIDDLE);
		card_log(card, 0);
		break;
	case SHELL_DOWNLOADS_GIVE_WAY:
		card_log(card, 0);
		break;
	default:
		/* A card that shows is drawn again for news of the list, the window's size, or buttons that still move. */
		if (card->rule.showing && (resized || card->moving || card->serial != downloads->serial))
			(void)card_draw(card, downloads, text, render, now_ms, &id);
		break;
	}

	/* A card that goes holds no press. */
	if (!card->rule.showing) {
		card->over = 0;
		card->pressed = 0;
		card->finger_down = 0;
		card->moving = 0;
	}

	/* Buttons that move are drawn again soon. */
	if (card->moving && (timeout < 0 || timeout > CARD_MOVING_MS))
		timeout = CARD_MOVING_MS;

	/* Succeeded: when to look again. */
	return timeout;
}

/* Draws a card that shows again (the theme or the language changed). */
void
shell_downloads_card_redraw(
	struct shell_downloads_card *card,
	const struct shell_downloads *downloads,
	struct kl_text *text,
	struct shell_render *render,
	uint64_t now_ms)
{
	uint64_t id;

	/* Nothing shows. */
	if (!card->rule.showing || text == NULL)
		return;

	/* The card as it is now. */
	id = 0U;
	(void)card_draw(card, downloads, text, render, now_ms, &id);
}

/*
 * Takes an input event of the window while the card shows.  Returns 1 when
 * it was the card's and goes no further, else 0 (a press beside the card
 * closes it and goes on to the page).
 */
int
shell_downloads_card_input(
	struct shell_downloads_card *card,
	struct shell_downloads *downloads,
	struct kl_text *text,
	struct shell_render *render,
	const struct shell_event *event,
	uint64_t now_ms)
{
	enum card_action action;
	uint64_t id;
	int inside;
	int changed;

	/* The rest of the Esc that closed the card (its repeats and its release) is the card's too, though it shows no more. */
	if (card->escape_held && event->type == SHELL_EVENT_FOCUS)
		card->escape_held = 0;
	if (card->escape_held && event->type == SHELL_EVENT_KEY && event->key == KL_KEY_ESC && (!event->pressed || event->repeat)) {
		if (!event->pressed)
			card->escape_held = 0;
		return 1;
	}

	/* No card, nothing taken. */
	if (!card->rule.showing)
		return 0;

	/* Each kind of input. */
	action = CARD_ACTION_NONE;
	id = 0U;
	changed = 0;
	switch (event->type) {
	case SHELL_EVENT_MOTION:
		/* The pointer over the card, or one that pressed on it, is the widgets'. */
		inside = card_inside(card, event->x, event->y);
		card->over = inside;
		if (inside || card->pressed) {
			changed = card_motion(card, event->x, event->y);
			break;
		}
		changed = kl_ui_pointer_leave(card->ui);
		if (changed)
			card_refresh(card, downloads, text, render, now_ms);
		return 0;
	case SHELL_EVENT_BUTTON:
		inside = card_inside(card, event->x, event->y);

		/* A press beside the card closes it, and the page has the press. */
		if (event->pressed && !inside) {
			card_hide(card, render);
			return 0;
		}

		/* A release of a press the page had is the page's. */
		if (!event->pressed && !inside && !card->pressed)
			return 0;

		/* The other buttons do nothing on the card. */
		if (event->button != SHELL_BUTTON_LEFT) {
			if (!inside)
				return 0;
			break;
		}
		if (!event->pressed && !card->pressed)
			return 0;

		/* The widgets' press or release, where the pointer is. */
		card->over = inside;
		card->pressed = event->pressed;
		(void)card_motion(card, event->x, event->y);
		(void)kl_ui_pointer_button(card->ui, event->pressed, now_ms * 1000U);
		changed = 1;
		break;
	case SHELL_EVENT_LEAVE:
		/* The pointer left the window. */
		card->over = 0;
		changed = kl_ui_pointer_leave(card->ui);
		if (changed)
			card_refresh(card, downloads, text, render, now_ms);
		return 0;
	case SHELL_EVENT_SCROLL:
		/* A wheel over the card turns nothing under it. */
		inside = card_inside(card, event->x, event->y);
		if (!inside)
			return 0;
		break;
	case SHELL_EVENT_KEY:
		/* Esc closes a card the person opened; every other key is the page's. */
		if (event->key != KL_KEY_ESC || !card->rule.asked || !event->pressed || event->repeat)
			return 0;
		card->escape_held = 1;
		card_hide(card, render);
		break;
	default:
		return 0;
	}

	/* The card drawn again with the change, which tells what was clicked. */
	if (changed && card->rule.showing)
		action = card_draw(card, downloads, text, render, now_ms, &id);
	card_act(card, downloads, text, render, now_ms, action, id);

	/* Succeeded: the input was the card's. */
	return 1;
}

/*
 * Takes a finger's event while the card shows.  Returns 1 when it was the
 * card's, else 0 (a finger down beside the card closes it and goes on).
 */
int
shell_downloads_card_touch(
	struct shell_downloads_card *card,
	struct shell_downloads *downloads,
	struct kl_text *text,
	struct shell_render *render,
	const struct shell_touch_event *event,
	uint64_t now_ms)
{
	struct shell_event pointer;
	int inside;

	/* No card and no finger on one, nothing taken. */
	if (!card->rule.showing && !card->finger_down)
		return 0;

	/* The pointer's event at the finger's place, for the finger that presses. */
	memset(&pointer, 0, sizeof(pointer));
	pointer.button = SHELL_BUTTON_LEFT;
	pointer.x = (int)event->x;
	pointer.y = (int)event->y;

	/* Each kind of touch. */
	switch (event->type) {
	case SHELL_TOUCH_DOWN:
		inside = card_inside(card, pointer.x, pointer.y);
		if (!inside) {
			card_hide(card, render);
			return 0;
		}

		/* Only the first finger presses. */
		if (card->finger_down)
			break;
		card->finger_down = 1;
		card->finger = event->id;
		pointer.type = SHELL_EVENT_BUTTON;
		pointer.pressed = 1;
		(void)shell_downloads_card_input(card, downloads, text, render, &pointer, now_ms);
		break;
	case SHELL_TOUCH_MOTION:
		/* The finger that presses moves the pointer. */
		if (!card->finger_down || event->id != card->finger)
			return 0;
		pointer.type = SHELL_EVENT_MOTION;
		(void)shell_downloads_card_input(card, downloads, text, render, &pointer, now_ms);
		break;
	case SHELL_TOUCH_UP:
		/* The finger that presses lets go: a click where it lifts on the card, and the pointer is over it no more. */
		if (!card->finger_down || event->id != card->finger)
			return 0;
		card->finger_down = 0;
		pointer.type = SHELL_EVENT_BUTTON;
		(void)shell_downloads_card_input(card, downloads, text, render, &pointer, now_ms);
		pointer.type = SHELL_EVENT_LEAVE;
		(void)shell_downloads_card_input(card, downloads, text, render, &pointer, now_ms);
		break;
	case SHELL_TOUCH_CANCEL:
		/* The compositor took the fingers: the press ends with nothing clicked, and the page hears of it as well. */
		if (card->finger_down) {
			card->finger_down = 0;
			card->pressed = 0;
			card->over = 0;
			(void)kl_ui_pointer_cancel(card->ui);
			card_refresh(card, downloads, text, render, now_ms);
		}
		return 0;
	case SHELL_TOUCH_PAD:
		/* A touch pad's scrolling with the pointer over the card turns nothing under it. */
		if (!card->over)
			return 0;
		break;
	default:
		return 0;
	}

	/* Succeeded: the finger was the card's. */
	return 1;
}

/*
 * Draws the card at its size and place for the list now and hands it to the
 * drawing thread, and tells what was clicked since the last drawing (the
 * download's id in *id for CARD_ACTION_CLEAR).
 */
static enum card_action
card_draw(
	struct shell_downloads_card *card,
	const struct shell_downloads *downloads,
	struct kl_text *text,
	struct shell_render *render,
	uint64_t now_ms,
	uint64_t *id)
{
	const struct kl_theme *theme;
	struct shell_overlay probe;
	struct kl_canvas canvas;
	struct kl_style style;
	struct kl_rect rect;
	struct kl_rect whole;
	struct kl_rect place;
	enum card_action action;
	uint32_t *pixels;
	size_t count;
	int window_width;
	int window_height;
	int top;
	int margin;
	int width;
	int height;
	int rows;
	int fit;
	int row;
	int pixel_width;
	int pixel_height;
	int clicked;
	int changed;
	int error;

	/* How wide the card is, and how many rows the window has room for. */
	window_width = (int)(((int64_t)card->window_width * KL_SCALE_BASE) / card->scale);
	window_height = (int)(((int64_t)card->window_height * KL_SCALE_BASE) / card->scale);
	top = (int)(((int64_t)card->top * KL_SCALE_BASE) / card->scale);
	width = window_width - 2 * CARD_MARGIN;
	if (width > CARD_WIDTH_MAX)
		width = CARD_WIDTH_MAX;
	if (width < CARD_WIDTH_MIN)
		width = CARD_WIDTH_MIN;
	fit = (window_height - top - 2 * CARD_MARGIN - CARD_BOTTOM) / CARD_ROW;
	rows = (int)downloads->count;
	if (rows > (int)SHELL_DOWNLOADS_CARD_ROWS)
		rows = (int)SHELL_DOWNLOADS_CARD_ROWS;
	if (rows > fit)
		rows = fit;
	if (rows < 1)
		rows = 1;
	height = rows * CARD_ROW + CARD_BOTTOM;

	/* Its place in the window's pixels, at the top right under the row of tabs. */
	pixel_width = card_pixels(card->scale, width);
	pixel_height = card_pixels(card->scale, height);
	margin = card_pixels(card->scale, CARD_MARGIN);
	memset(&probe, 0, sizeof(probe));
	probe.width = (uint32_t)pixel_width;
	probe.height = (uint32_t)pixel_height;
	probe.top = (int)card->top + margin;
	probe.right = margin;
	shell_render_place_overlay(&probe, card->window_width, card->window_height, &place);
	changed = place.x != card->x || place.y != card->y || place.width != card->width || place.height != card->height || rows != card->rows;
	card->x = place.x;
	card->y = place.y;
	card->width = place.width;
	card->height = place.height;
	card->rows = rows;

	/* A new place or number of rows of a card that was said to show is said again, for the tests to click in. */
	if (changed && card->said)
		card_log(card, 1);

	/* Memory for the card at its size in pixels. */
	count = (size_t)pixel_width * (size_t)pixel_height;
	if (count > card->pixel_count) {
		pixels = realloc(card->pixels, count * sizeof(uint32_t));
		if (pixels == NULL) {
			printf("ZBROWSER ERROR downloads-draw error=%d\n", ENOMEM);
			fflush(stdout);
			return CARD_ACTION_NONE;
		}
		card->pixels = pixels;
		card->pixel_count = count;
	}

	/* The canvas over it. */
	error = kl_canvas_init(&canvas, card->pixels, (size_t)pixel_width, pixel_width, pixel_height);
	if (error != 0) {
		printf("ZBROWSER ERROR downloads-draw error=%d\n", error);
		fflush(stdout);
		return CARD_ACTION_NONE;
	}
	kl_canvas_set_scale(&canvas, card->scale);
	theme = kl_theme_default();
	memset(&style, 0, sizeof(style));
	style.canvas = &canvas;
	style.text = text;
	style.theme = theme;

	/* The card: opaque, with its edge, as the question's card is. */
	rect.x = 0;
	rect.y = 0;
	rect.width = pixel_width;
	rect.height = pixel_height;
	kl_canvas_logical(&canvas, &rect, &whole);
	kl_canvas_fill(&canvas, &whole, theme->panel | 0xff000000U);
	kl_canvas_round_border(&canvas, 0.5f, 0.5f, (float)width - 1.0f, (float)height - 1.0f, 0.0f, 1.0f, theme->panel_edge);

	/* The rows, newest first. */
	for (row = 0; row < rows; row++) {
		card_row(&canvas, text, &downloads->items[row], row * CARD_ROW, width);
		card->ids[row] = downloads->items[row].id;
	}

	/*
	 * The buttons.  A row's is known by its download's id and not its row,
	 * so that a list that shifts between a press and its release clicks no
	 * other download's.
	 */
	action = CARD_ACTION_NONE;
	kl_ui_begin(card->ui, now_ms * 1000U);
	for (row = 0; row < rows; row++) {
		rect.x = width - CARD_PAD - CARD_CLEAR + 4;
		rect.y = row * CARD_ROW + (CARD_ROW - CARD_CLEAR) / 2;
		rect.width = CARD_CLEAR;
		rect.height = CARD_CLEAR;
		clicked = kl_icon_button(card->ui, &style, CARD_ID_CLEAR, (uint32_t)card->ids[row], &rect, KL_ICON_CLOSE, 14, 0U);
		if (clicked) {
			action = CARD_ACTION_CLEAR;
			*id = card->ids[row];
		}
	}
	rect.x = CARD_PAD;
	rect.y = rows * CARD_ROW + (CARD_BOTTOM - CARD_FILES_HEIGHT) / 2;
	rect.width = width - 2 * CARD_PAD;
	rect.height = CARD_FILES_HEIGHT;
	clicked = kl_button(card->ui, &style, CARD_ID_FILES, &rect, card_tr("Show in Files"), 0U);
	if (clicked)
		action = CARD_ACTION_FILES;
	card->moving = kl_ui_end(card->ui, now_ms * 1000U);
	kl_canvas_release(&canvas);

	/* The card, to the drawing thread. */
	shell_render_overlay_right(render, card->pixels, (uint32_t)pixel_width, (uint32_t)pixel_height, probe.top, margin);
	card->serial = downloads->serial;

	/* Succeeded: what was clicked, if anything. */
	return action;
}

/* Writes a download's row: its name, the line of how it stands, and its bar while it is going and its size is known. */
static void
card_row(
	struct kl_canvas *canvas,
	struct kl_text *text,
	const struct shell_download *download,
	int top,
	int width)
{
	const struct kl_theme *theme;
	struct kl_text_line name_line;
	struct kl_text_line state_line;
	char state[CARD_TEXT];
	char shown[CARD_TEXT];
	float done;
	int room;
	int baseline;
	int full;

	/* The room left of the row's button. */
	theme = kl_theme_default();
	room = width - 2 * CARD_PAD - CARD_CLEAR;
	if (room < 0)
		room = 0;
	kl_text_metrics(text, CARD_NAME_PX, &name_line);
	kl_text_metrics(text, CARD_STATE_PX, &state_line);

	/* The name, its middle left out where it is too long, so that its ending stays. */
	shell_text_shorten(text, download->name, CARD_NAME_PX, room, shown, sizeof(shown));
	baseline = top + 8 + name_line.ascent;
	(void)kl_text_draw(text, canvas, CARD_PAD, baseline, shown, strlen(shown), CARD_NAME_PX, 0, theme->text);

	/* The line under it, its middle left out likewise, so that the origin's end stays. */
	card_state(download, state, sizeof(state));
	shell_text_shorten(text, state, CARD_STATE_PX, room, shown, sizeof(shown));
	baseline = top + 8 + name_line.height + CARD_LINE_GAP + state_line.ascent;
	(void)kl_text_draw(text, canvas, CARD_PAD, baseline, shown, strlen(shown), CARD_STATE_PX, 0, theme->text_secondary);

	/* The bar of a download on its way whose size is known. */
	if (download->state != BROWSER_DOWNLOAD_GOING || download->total == 0U)
		return;
	done = (float)((double)download->received / (double)download->total);
	if (done > 1.0f)
		done = 1.0f;
	full = width - 2 * CARD_PAD - CARD_CLEAR;
	if (full <= 0)
		return;
	kl_canvas_round(canvas, (float)CARD_PAD, (float)(top + CARD_BAR_TOP), (float)full, (float)CARD_BAR, 1.5f, theme->panel_edge);
	kl_canvas_round(canvas, (float)CARD_PAD, (float)(top + CARD_BAR_TOP), (float)full * done, (float)CARD_BAR, 1.5f, theme->accent);
}

/* Writes the line of how a download stands. */
static void
card_state(
	const struct shell_download *download,
	char *out,
	size_t size)
{
	char received[32];
	char total[32];
	char far_said[128];
	const char *origin;
	const char *after;

	/* One canceled or failed says so alone. */
	if (download->state == BROWSER_DOWNLOAD_CANCELED) {
		(void)snprintf(out, size, "%s", card_tr("Canceled"));
		return;
	}
	if (download->state == BROWSER_DOWNLOAD_FAILED) {
		(void)snprintf(out, size, "%s", card_failure(download->error));
		return;
	}

	/* How far it came, of how much where that is known while it goes. */
	shell_downloads_size(download->received, received, sizeof(received));
	if (download->state == BROWSER_DOWNLOAD_GOING && download->total != 0U) {
		shell_downloads_size(download->total, total, sizeof(total));
		shell_text_fill(far_said, sizeof(far_said), card_tr("{1} of {2}"), received, total);
	} else {
		(void)snprintf(far_said, sizeof(far_said), "%s", received);
	}

	/* Where it came from, when that is named: the host and its port, without the scheme. */
	origin = download->origin;
	after = strstr(origin, "://");
	if (after != NULL)
		origin = after + 3;
	if (origin[0] == '\0') {
		(void)snprintf(out, size, "%s", far_said);
		return;
	}

	/* Succeeded: both. */
	(void)snprintf(out, size, "%s \xc2\xb7 %s", far_said, origin);
}

/* Gives the words for why a download failed. */
static const char *
card_failure(
	int error)
{
	/* The reasons a person can do something about. */
	if (error == ENOSPC)
		return card_tr("The disk is full.");
	if (error == ECONNABORTED || error == ECONNRESET || error == ETIMEDOUT)
		return card_tr("The connection was lost.");

	/* Succeeded: any other. */
	return card_tr("The file could not be saved.");
}

/* Does what a drawing found clicked. */
static void
card_act(
	struct shell_downloads_card *card,
	struct shell_downloads *downloads,
	struct kl_text *text,
	struct shell_render *render,
	uint64_t now_ms,
	enum card_action action,
	uint64_t id)
{
	enum browser_download_state state;
	unsigned index;
	int error;

	/* The folder, and the card goes. */
	if (action == CARD_ACTION_FILES) {
		card->files_wanted = 1;
		card_hide(card, render);
		return;
	}
	if (action != CARD_ACTION_CLEAR)
		return;

	/* The download as the list has it (one no longer there needs nothing). */
	for (index = 0U; index < downloads->count; index++) {
		if (downloads->items[index].id == id)
			break;
	}
	if (index == downloads->count)
		return;
	state = downloads->items[index].state;

	/* One on its way is canceled, one that ended is taken off the list. */
	if (state == BROWSER_DOWNLOAD_GOING) {
		error = browser_download_cancel(downloads->instance, id);
	} else {
		error = browser_download_remove(downloads->instance, id);
	}
	if (error != 0) {
		printf("ZBROWSER ERROR downloads-clear error=%d\n", error);
		fflush(stdout);
	}

	/* The list read again, and an empty one closes the card. */
	portable_atomic_store(&downloads->woken, 1, PORTABLE_RELEASE);
	(void)shell_downloads_round(downloads);
	if (downloads->count == 0U) {
		card_hide(card, render);
		return;
	}
	card_refresh(card, downloads, text, render, now_ms);
}

/* Draws a card that shows again after an input, and does what that drawing found clicked but nothing that clicks again. */
static void
card_refresh(
	struct shell_downloads_card *card,
	struct shell_downloads *downloads,
	struct kl_text *text,
	struct shell_render *render,
	uint64_t now_ms)
{
	uint64_t id;

	/* A card that shows, with text to write in. */
	if (!card->rule.showing || text == NULL)
		return;
	id = 0U;
	(void)card_draw(card, downloads, text, render, now_ms, &id);
}

/* Takes the card away, at the person's asking. */
static void
card_hide(
	struct shell_downloads_card *card,
	struct shell_render *render)
{
	/* Nothing shows. */
	if (!card->rule.showing)
		return;

	/* Not showing, and holding nothing. */
	card->rule.showing = 0;
	card->rule.asked = 0;
	card->rule.over = 0;
	card->over = 0;
	card->pressed = 0;
	card->moving = 0;
	(void)kl_ui_pointer_cancel(card->ui);

	/* Off the frames. */
	shell_render_overlay(render, NULL, 0U, 0U, SHELL_OVERLAY_MIDDLE);
	card_log(card, 0);
}

/* Writes the line the tests read of the card shown or taken away and its place (no names). */
static void
card_log(
	struct shell_downloads_card *card,
	int showing)
{
	const char *word;

	/* Which of the two. */
	card->said = showing;
	word = "hidden";
	if (showing)
		word = "shown";

	/* The line. */
	printf("ZBROWSER DOWNLOADS card=%s x=%d y=%d width=%d height=%d rows=%d\n", word, card->x, card->y, card->width, card->height,
	    card->rows);
	fflush(stdout);
}

/* Tells whether a place of the window is on the card. */
static int
card_inside(
	const struct shell_downloads_card *card,
	int x,
	int y)
{
	/* Left of it, right of it, above, below. */
	if (x < card->x || x >= card->x + card->width)
		return 0;
	if (y < card->y || y >= card->y + card->height)
		return 0;

	/* Succeeded: on the card. */
	return 1;
}

/* Moves the widgets' pointer to a place of the window, in the card's units, and tells whether the drawing changed. */
static int
card_motion(
	struct shell_downloads_card *card,
	int x,
	int y)
{
	double across;
	double down;
	int changed;

	/* The place on the card, 96 over the scale. */
	across = (double)(x - card->x) * (double)KL_SCALE_BASE / (double)card->scale;
	down = (double)(y - card->y) * (double)KL_SCALE_BASE / (double)card->scale;
	changed = kl_ui_pointer_motion(card->ui, across, down);

	/* Succeeded: whether the drawing changed. */
	return changed;
}

/* Gives the pixels that cover a length in units. */
static int
card_pixels(
	unsigned scale,
	int units)
{
	/* The scale over 96, the length covered. */
	return (int)(((int64_t)units * (int64_t)scale + KL_SCALE_BASE - 1) / KL_SCALE_BASE);
}

/* Gives a text of the card in the desktop's language (in English where the translations are not there). */
static const char *
card_tr(
	const char *english)
{
	const char *translated;

	/* The catalog's text. */
	translated = kl_tr(english);
	if (translated == NULL)
		return english;

	/* Succeeded: the text. */
	return translated;
}
