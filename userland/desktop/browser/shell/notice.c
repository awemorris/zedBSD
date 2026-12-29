/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How to leave a page's full screen, told as other browsers tell it: when
 * the window has gone fullscreen for its page, a small card at the top
 * middle of the window names the page's origin and says how to leave (a
 * swipe from the bottom edge when the last input was a finger's, Esc
 * otherwise) for a few seconds.  It takes no input, the page below gets all
 * of it, and it gives way to the question about a page that does not
 * respond (prompt.c), whose card takes the same place over the frame.
 *
 * When it shows and goes is a rule of its own (shell_notice_step), given the
 * time; the card is drawn with libkeiland's canvas and text into memory of
 * its own, which the drawing thread copies over the page's frame
 * (shell_render_overlay).  Everything here is the window's thread's.
 *
 * The words are English keys of libkeiland's translations (domain
 * "browser"), read in the desktop's language; where the translations are
 * not there the English shows.
 */

#include "shell/internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How long the card shows, in milliseconds. */
#define NOTICE_MS		4000U

/* The card's room from the window's top and sides, its padding and the space between its two lines, in units. */
#define NOTICE_TOP		16
#define NOTICE_MARGIN		16
#define NOTICE_PAD		12
#define NOTICE_GAP		4

/* The origin's and the message's sizes. */
#define NOTICE_ORIGIN_PX	13U
#define NOTICE_MESSAGE_PX	15U

/* What the card says, in English, which are the translations' keys. */
#define NOTICE_ESCAPE		"Press Esc to leave full screen"
#define NOTICE_SWIPE		"Swipe up from the bottom edge to leave full screen"

static void notice_draw(struct shell_notice *notice, struct kl_text *text, struct shell_render *render);
static void notice_origin(struct browser_view *view, char *origin, size_t size);
static void notice_shorten(struct kl_text *text, const char *origin, int width, char *out, size_t size);

/*
 * Says what the card does now: page is whether the window is fullscreen for
 * its page, card whether another card (the question of prompt.c) is over
 * the frame, now_ms the time.  It shows as the page's full screen begins (not
 * over another card, and not again while that full screen lasts), for
 * NOTICE_MS; it goes when the full screen does, and gives way to a card,
 * which has taken its picture's place (SHELL_NOTICE_GIVE_WAY: nothing is to
 * be taken off the frame).  *timeout is in how many milliseconds to look
 * again (-1: no need).
 */
enum shell_notice_change
shell_notice_step(
	struct shell_notice_rule *rule,
	int page,
	int card,
	uint64_t now_ms,
	int *timeout)
{
	uint64_t passed;

	*timeout = -1;

	/* No full screen of the page's: the card goes with it. */
	if (!page) {
		rule->page = 0;
		if (!rule->showing)
			return SHELL_NOTICE_NONE;
		rule->showing = 0;

		/* A card of another kind over it has its picture already. */
		if (card)
			return SHELL_NOTICE_GIVE_WAY;
		return SHELL_NOTICE_HIDE;
	}

	/* The full screen begins: the card shows, unless another one is there. */
	if (!rule->page) {
		rule->page = 1;
		if (card)
			return SHELL_NOTICE_NONE;
		rule->showing = 1;
		rule->since = now_ms;
		*timeout = (int)NOTICE_MS;
		return SHELL_NOTICE_SHOW;
	}

	/* It showed and went already. */
	if (!rule->showing)
		return SHELL_NOTICE_NONE;

	/* A question comes first. */
	if (card) {
		rule->showing = 0;
		return SHELL_NOTICE_GIVE_WAY;
	}

	/* A clock that went back starts the time again, so that the card does not stay longer. */
	if (now_ms < rule->since)
		rule->since = now_ms;
	passed = now_ms - rule->since;
	if (passed >= NOTICE_MS) {
		rule->showing = 0;
		return SHELL_NOTICE_HIDE;
	}

	/* Succeeded: it shows on until its time. */
	*timeout = (int)(NOTICE_MS - passed);
	return SHELL_NOTICE_NONE;
}

/*
 * Looks at the page's full screen in a round of the loop and shows, draws or
 * takes away the card.  view is the front page's, touch whether the last
 * input was a finger's, width the window's width in pixels and scale its
 * scale (96ths); without a font (text NULL) nothing shows.  Returns in how
 * many milliseconds to look again (-1: no need).
 */
int
shell_notice_round(
	struct shell_notice *notice,
	struct kl_text *text,
	struct browser_view *view,
	struct shell_render *render,
	int page,
	int card,
	int touch,
	uint32_t width,
	unsigned scale,
	uint64_t now_ms)
{
	enum shell_notice_change change;
	int timeout;
	int resized;

	if (text == NULL)
		return -1;
	if (scale == 0U)
		scale = KL_SCALE_BASE;

	/* Whether the card drawn last fits the window no more. */
	resized = width != notice->window_width || scale != notice->scale;
	notice->window_width = width;
	notice->scale = scale;

	/* What the rule makes of it. */
	change = shell_notice_step(&notice->rule, page, card, now_ms, &timeout);
	switch (change) {
	case SHELL_NOTICE_SHOW:
		/* The words are those of the input and the page as the full screen begins. */
		notice->touch = touch;
		notice_origin(view, notice->origin, sizeof(notice->origin));
		notice_draw(notice, text, render);
		printf("ZBROWSER NOTICE shown origin=%s message=%s\n", notice->origin, touch ? "swipe" : "escape");
		fflush(stdout);
		break;
	case SHELL_NOTICE_HIDE:
		shell_render_overlay(render, NULL, 0U, 0U, SHELL_OVERLAY_MIDDLE);
		printf("ZBROWSER NOTICE hidden\n");
		fflush(stdout);
		break;
	case SHELL_NOTICE_GIVE_WAY:
		printf("ZBROWSER NOTICE hidden reason=card\n");
		fflush(stdout);
		break;
	default:
		/* A card that shows is drawn again for the window's new size. */
		if (resized && notice->rule.showing)
			notice_draw(notice, text, render);
		break;
	}

	/* Succeeded: when to look again. */
	return timeout;
}

/* Releases the card's memory. */
void
shell_notice_close(
	struct shell_notice *notice)
{
	free(notice->pixels);
	memset(notice, 0, sizeof(*notice));
}

/* Draws the card for the window's width and hands it to the drawing thread, at the window's top. */
static void
notice_draw(
	struct shell_notice *notice,
	struct kl_text *text,
	struct shell_render *render)
{
	const struct kl_theme *theme;
	struct kl_text_line origin_line;
	struct kl_text_line message_line;
	struct kl_canvas canvas;
	struct kl_rect rect;
	struct kl_rect whole;
	const char *message;
	const char *translated;
	char origin[SHELL_NOTICE_ORIGIN_MAX];
	uint32_t *pixels;
	size_t count;
	int origin_width;
	int message_width;
	int room;
	int width;
	int height;
	int pixel_width;
	int pixel_height;
	int top;
	int error;

	/* The message in the desktop's language. */
	message = notice->touch ? NOTICE_SWIPE : NOTICE_ESCAPE;
	translated = notice->touch ? kl_tr(NOTICE_SWIPE) : kl_tr(NOTICE_ESCAPE);
	if (translated != NULL)
		message = translated;

	/* The most the lines may take, within the window's sides. */
	room = (int)(((uint64_t)notice->window_width * KL_SCALE_BASE) / notice->scale) - 2 * NOTICE_MARGIN - 2 * NOTICE_PAD;
	if (room < 1)
		return;

	/* The origin, its middle left out where it does not fit. */
	notice_shorten(text, notice->origin, room, origin, sizeof(origin));
	origin_width = 0;
	if (origin[0] != '\0')
		origin_width = kl_text_width(text, origin, strlen(origin), NOTICE_ORIGIN_PX, 0);
	message_width = kl_text_width(text, message, strlen(message), NOTICE_MESSAGE_PX, 1);
	if (message_width > room)
		message_width = room;

	/* The card's size in units and pixels. */
	kl_text_metrics(text, NOTICE_ORIGIN_PX, &origin_line);
	kl_text_metrics(text, NOTICE_MESSAGE_PX, &message_line);
	width = message_width;
	if (origin_width > width)
		width = origin_width;
	width += 2 * NOTICE_PAD;
	height = 2 * NOTICE_PAD + message_line.height;
	if (origin[0] != '\0')
		height += origin_line.height + NOTICE_GAP;
	pixel_width = (int)(((int64_t)width * notice->scale + KL_SCALE_BASE - 1) / KL_SCALE_BASE);
	pixel_height = (int)(((int64_t)height * notice->scale + KL_SCALE_BASE - 1) / KL_SCALE_BASE);

	/* Memory for it. */
	count = (size_t)pixel_width * (size_t)pixel_height;
	if (count > notice->pixel_count) {
		pixels = realloc(notice->pixels, count * sizeof(uint32_t));
		if (pixels == NULL) {
			printf("ZBROWSER ERROR notice-draw error=%d\n", ENOMEM);
			fflush(stdout);
			return;
		}
		notice->pixels = pixels;
		notice->pixel_count = count;
	}

	/* The canvas over it. */
	error = kl_canvas_init(&canvas, notice->pixels, (size_t)pixel_width, pixel_width, pixel_height);
	if (error != 0) {
		printf("ZBROWSER ERROR notice-draw error=%d\n", error);
		fflush(stdout);
		return;
	}
	kl_canvas_set_scale(&canvas, notice->scale);
	theme = kl_theme_default();

	/* The card: opaque, as the question's, for it is copied over the page. */
	rect.x = 0;
	rect.y = 0;
	rect.width = pixel_width;
	rect.height = pixel_height;
	kl_canvas_logical(&canvas, &rect, &whole);
	kl_canvas_fill(&canvas, &whole, theme->panel | 0xff000000U);
	kl_canvas_round_border(&canvas, 0.5f, 0.5f, (float)width - 1.0f, (float)height - 1.0f, 0.0f, 1.0f, theme->panel_edge);

	/* The origin, then the message, each in the middle of the card. */
	top = NOTICE_PAD;
	if (origin[0] != '\0') {
		(void)kl_text_draw(text, &canvas, (width - origin_width) / 2, top + origin_line.ascent, origin, strlen(origin), NOTICE_ORIGIN_PX,
		    0, theme->text_secondary);
		top += origin_line.height + NOTICE_GAP;
	}
	(void)kl_text_draw_fit(text, &canvas, (width - message_width) / 2, top + message_line.ascent, message, NOTICE_MESSAGE_PX, 1,
	    message_width, theme->text);
	kl_canvas_release(&canvas);

	/* The card, to the drawing thread, near the top of the window. */
	shell_render_overlay(render, notice->pixels, (uint32_t)pixel_width, (uint32_t)pixel_height,
	    (int)(((int64_t)NOTICE_TOP * notice->scale) / KL_SCALE_BASE));
}

/*
 * Writes the origin of the view's page: its scheme and host, "file://" for a
 * file, or nothing where there is no origin to name (never the title, which
 * the page chooses).
 */
static void
notice_origin(
	struct browser_view *view,
	char *origin,
	size_t size)
{
	const char *url;
	const char *host;
	const char *start;
	size_t scheme;
	size_t length;
	size_t index;

	origin[0] = '\0';
	url = browser_view_url(view);
	if (url == NULL)
		return;

	/* A location without an authority names no origin. */
	start = strstr(url, "://");
	if (start == NULL)
		return;
	scheme = (size_t)(start - url) + 3U;
	host = url + scheme;
	length = strcspn(host, "/?#");

	/* What stands before the last "@" is a user's name, not the host. */
	for (index = length; index > 0U; index--) {
		if (host[index - 1U] == '@') {
			host += index;
			length -= index;
			break;
		}
	}

	/* A host too long to write keeps both its ends. */
	if (scheme + length < size) {
		(void)snprintf(origin, size, "%.*s%.*s", (int)scheme, url, (int)length, host);
	} else {
		(void)snprintf(origin, size, "%.*s%.*s\xe2\x80\xa6%.*s", (int)scheme, url, (int)(size / 3U), host, (int)(size / 3U),
		    host + length - size / 3U);
	}
}

/*
 * Writes the origin as it fits a width (units): whole, or with its middle
 * left out and an ellipsis there, cut at characters.  A width too narrow for
 * anything leaves the ellipsis alone.
 */
static void
notice_shorten(
	struct kl_text *text,
	const char *origin,
	int width,
	char *out,
	size_t size)
{
	size_t length;
	size_t head;
	size_t tail;
	size_t keep;
	int wide;

	/* The whole, where it fits. */
	(void)snprintf(out, size, "%s", origin);
	length = strlen(out);
	if (length == 0U)
		return;
	wide = kl_text_width(text, out, length, NOTICE_ORIGIN_PX, 0);
	if (wide <= width)
		return;

	/* Fewer and fewer bytes from the two ends, each end cut at the start of a character. */
	for (keep = length - 1U; keep > 0U; keep--) {
		head = keep / 2U;
		tail = keep - head;
		while (head > 0U && ((unsigned char)origin[head] & 0xc0U) == 0x80U)
			head--;
		while (tail > 0U && ((unsigned char)origin[length - tail] & 0xc0U) == 0x80U)
			tail--;
		(void)snprintf(out, size, "%.*s\xe2\x80\xa6%s", (int)head, origin, origin + length - tail);
		wide = kl_text_width(text, out, strlen(out), NOTICE_ORIGIN_PX, 0);
		if (wide <= width)
			return;
	}

	/* Too narrow for any of it. */
	(void)snprintf(out, size, "%s", "\xe2\x80\xa6");
}
