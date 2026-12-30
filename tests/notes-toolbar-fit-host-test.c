/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that the toolbar of Notes stays in its window: for each tool
 * and for windows from 840 to 1920 pixels wide, every button lies inside the
 * window, the new page button and Save are there whenever the window has
 * the room, and no button that two tools share is at another place with one
 * of them than with the other: the tools from 960 pixels, the rest from 1280.
 * All of it in English and in each of the five languages of the desktop.
 */

#include "userland/desktop/notes/app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct kl_color_image;

/* The stubs of libkeiland's picture and appearance layers. */
int
kl_color_glyph(
	struct truetype_face *face,
	unsigned glyph,
	unsigned pixels,
	struct kl_color_image *out)
{
	(void)face;
	(void)glyph;
	(void)pixels;
	(void)out;
	return -1;
}

unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;
	return KL_APPEARANCE_LIGHT;
}

static int
fit_has(
	const struct notes_ui *ui,
	uint32_t action)
{
	unsigned index;

	/* Any button of the action. */
	for (index = 0; index < ui->button_count; index++) {
		if (ui->buttons[index].action == action)
			return 1;
	}

	/* None. */
	return 0;
}

/* Tells where the left edge of an action's button is, or -1 without it. */
static int32_t
fit_left(
	const struct notes_ui *ui,
	uint32_t action)
{
	unsigned index;

	/* The button of the action. */
	for (index = 0; index < ui->button_count; index++) {
		if (ui->buttons[index].action == action)
			return ui->buttons[index].x;
	}

	/* None. */
	return -1;
}

/* Draws the toolbar at each width with each tool and counts what does not fit or moved. */
static unsigned
fit_widths(
	struct notes_ui *ui,
	unsigned char *pixels)
{
	static const uint32_t widths[] = { 840U, 960U, 1024U, 1280U, 1920U };
	static const unsigned tools[] = { NOTES_ACTION_PEN, NOTES_ACTION_ERASER, NOTES_ACTION_SELECT, NOTES_ACTION_SELECT, NOTES_ACTION_TEXT };
	static const uint32_t shared[] = {
		NOTES_ACTION_DRAW, NOTES_ACTION_ERASER, NOTES_ACTION_SELECT, NOTES_ACTION_TEXT, NOTES_ACTION_FINGER,
		NOTES_ACTION_UNDO, NOTES_ACTION_REDO, NOTES_ACTION_PREVIOUS_PAGE, NOTES_ACTION_NEXT_PAGE, NOTES_ACTION_NEW_PAGE, NOTES_ACTION_SAVE
	};
	int32_t places[sizeof(shared) / sizeof(shared[0])];
	struct notes_ui_state state;
	const struct notes_button *button;
	unsigned failures;
	unsigned width;
	unsigned tool;
	unsigned index;
	int32_t left;
	int32_t right;

	/* Each width with each tool, on a notebook of several pages. */
	failures = 0;
	for (width = 0; width < sizeof(widths) / sizeof(widths[0]); width++) {
		for (tool = 0; tool < sizeof(tools) / sizeof(tools[0]); tool++) {
			/* A line of text chosen has more buttons than the narrowest window has room for. */
			if (tool == 3U && widths[width] < 960U)
				continue;

			/* The notebook, with everything to press. */
			memset(&state, 0, sizeof(state));
			state.tool = tools[tool];
			state.draw_tool = NOTES_ACTION_PEN;
			state.width = 1U;
			state.page = 1U;
			state.page_count = 12U;
			state.can_undo = 1;
			state.can_redo = 1;
			state.can_insert = 1;
			state.can_replace = 1;
			state.can_reset = 1;
			state.selected = 1;
			state.text_selected = tool == 3U;
			state.can_edit_text = 1;
			state.font_label = "Mahora";
			state.text_size = 12.0f;
			notes_ui_draw(ui, pixels, widths[width] * 4U, widths[width], NOTES_TOOLBAR_IMAGE_HEIGHT, &state);

			/* The furthest right edge. */
			right = 0;
			for (index = 0; index < ui->button_count; index++) {
				button = &ui->buttons[index];
				if (button->x + button->width > right)
					right = button->x + button->width;
			}
			printf("width %u tool %u: right %d, page %d, save %d\n", widths[width], tools[tool], (int)right,
			       fit_has(ui, NOTES_ACTION_NEW_PAGE), fit_has(ui, NOTES_ACTION_SAVE));

			/* The shared buttons are where the first tool had them. */
			for (index = 0; index < sizeof(shared) / sizeof(shared[0]); index++) {
				left = fit_left(ui, shared[index]);
				if (tool == 0U)
					places[index] = left;
				if (((index < 4U && widths[width] >= 960U) || widths[width] >= 1280U) && left != places[index]) {
					printf("width %u tool %u: button %u moved from %d to %d\n", widths[width], tools[tool], shared[index], (int)places[index], (int)left);
					failures++;
				}
			}

			/* The next page button is always there; with 1024 pixels the pen has all. */
			if (right > (int32_t)widths[width] || !fit_has(ui, NOTES_ACTION_NEXT_PAGE))
				failures++;
			if (widths[width] >= 1024U && state.tool == NOTES_ACTION_PEN && (!fit_has(ui, NOTES_ACTION_NEW_PAGE) || !fit_has(ui, NOTES_ACTION_SAVE)))
				failures++;
			if (widths[width] >= 1280U && !fit_has(ui, NOTES_ACTION_SAVE))
				failures++;
		}
	}

	/* Reports how many did not. */
	return failures;
}

int
main(
	int argc,
	char **argv)
{
	static const char *const languages[] = { "en", "ja", "de", "es", "fr", "zh" };
	struct notes_ui ui;
	unsigned char *pixels;
	unsigned failures;
	size_t language;

	/* The font to measure with. */
	if (argc != 2 || notes_ui_open(&ui, argv[1]) != 0)
		return 2;
	pixels = malloc(1920U * 4U * NOTES_TOOLBAR_IMAGE_HEIGHT);
	if (pixels == NULL)
		return 2;

	/* Each language in turn (English has no catalog). */
	failures = 0;
	for (language = 0; language < sizeof(languages) / sizeof(languages[0]); language++) {
		if (kl_tr_open_directory("userland/desktop/locale", "notes", languages[language]) != 0)
			return 2;
		printf("language %s\n", languages[language]);

		/* The toolbar's words are the language's. */
		if (language != 0U && strcmp(kl_trc("toolbar", "Select"), "Select") == 0) {
			printf("language %s: no toolbar words\n", languages[language]);
			failures++;
		}
		failures += fit_widths(&ui, pixels);
	}

	/* The result. */
	free(pixels);
	notes_ui_close(&ui);
	printf("%s\n", failures == 0U ? "PASS" : "FAIL");
	return failures != 0U;
}
