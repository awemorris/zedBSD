/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests of libkeiland's field and text area with Hebrew text: where a
 * click puts the caret, where the caret is drawn, and the grounds of a
 * selection that shows as two parts.  The stand-ins and the drawing are those
 * of ui-kana-caret-host-test.c, which is compiled in with its main renamed.
 *
 *   sh tests/ui-bidi-field-host-test.sh
 */

#define main kana_main
#include "ui-kana-caret-host-test.c"
#undef main

/* "abc ", alef, bet, " def": the two Hebrew letters are the bytes 4 to 8. */
#define MIXED	"abc \xd7\x90\xd7\x91 def"

/* The left end of the text in the field and in the area (FIELD_SIDE and AREA_SIDE). */
#define TEXT_LEFT	(field_rect.x + 12)
#define AREA_LEFT	(area_rect.x + 12)

/* Clicks at a point of a widget, and draws it again. */
static void
click(int what, int x, int y)
{
	(void)kl_ui_pointer_motion(ui, (double)x, (double)y);
	draw(what, NULL);
	now_us += 2000000U;
	(void)kl_ui_pointer_button(ui, 1, now_us);
	(void)kl_ui_pointer_button(ui, 0, now_us + 1000U);
	draw(what, NULL);
	draw(what, NULL);
}

/* Whether a pixel is on the selection's ground. */
static int
ground_at(int x, int y)
{
	return pixels[y * CANVAS_WIDTH + x] != style.theme->panel;
}

static void
test_field_bidi(void)
{
	int start;
	int bet;
	int alef;

	start = width_of("abc ", 4U);
	bet = width_of("\xd7\x91", 2U);
	alef = width_of("\xd7\x90", 2U);

	/* A click between the two letters is between their bytes, and the bar stands there. */
	kl_field_set(&field, MIXED);
	focus(1, NULL);
	click(1, TEXT_LEFT + start + bet, field_rect.y + 16);
	check(field.caret == 6U && field.anchor == 6U, "field: a click between the letters");
	check(count_colour(style.theme->accent, TEXT_LEFT + start + bet, field_rect.y + 9, TEXT_LEFT + start + bet + 1, field_rect.y + field_rect.height - 9) > 8,
	    "field: the bar between the letters");

	/* Past the letters, and at the text's end. */
	click(1, TEXT_LEFT + start + bet + alef, field_rect.y + 16);
	check(field.caret == 8U, "field: a click after the letters");
	click(1, TEXT_LEFT + 300, field_rect.y + 16);
	check(field.caret == strlen(MIXED), "field: a click past the end");

	/* From the c to the alef: the c and the space, then the alef at the right; not the bet between them. */
	field.anchor = 2U;
	field.caret = 6U;
	draw(1, NULL);
	check(ground_at(TEXT_LEFT + start - 3, field_rect.y + 8), "field: the space is selected");
	check(!ground_at(TEXT_LEFT + start + bet / 2, field_rect.y + 8), "field: the bet is not");
	check(ground_at(TEXT_LEFT + start + bet + alef / 2, field_rect.y + 8), "field: the alef is");
	check(!ground_at(TEXT_LEFT + start + bet + alef + 3, field_rect.y + 8), "field: nothing after it");
}

static void
test_area_bidi(void)
{
	int bet;
	int alef;

	/* Two lines: the second, all Hebrew, runs from its right. */
	bet = width_of("\xd7\x91", 2U);
	alef = width_of("\xd7\x90", 2U);
	kl_text_area_set(&area, "abc\n\xd7\x90\xd7\x91");
	focus(5, NULL);
	click(5, AREA_LEFT + bet + alef, area_rect.y + 8 + 20 + 8);
	check(area.caret == 4U, "area: the line starts at its right");
	click(5, AREA_LEFT + bet, area_rect.y + 8 + 20 + 8);
	check(area.caret == 6U, "area: between the letters");
	click(5, AREA_LEFT, area_rect.y + 8 + 20 + 8);
	check(area.caret == 8U, "area: its end is at the left");
}

int
main(void)
{
	if (kl_text_open(&font, "userland/desktop/fonts/mahora/Mahora-Regular.ttf", "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf") != 0)
		return 2;
	if (kl_canvas_init(&canvas, pixels, CANVAS_WIDTH, CANVAS_WIDTH, CANVAS_HEIGHT) != 0)
		return 2;
	style.canvas = &canvas;
	style.text = &font;
	style.theme = kl_theme_default();
	ui = kl_ui_create();
	if (ui == NULL)
		return 2;

	test_field_bidi();
	test_area_bidi();

	printf("ui-bidi-field-host-test: %d checks, %d failed\n", test_passed + test_failed, test_failed);
	if (test_failed != 0)
		return 1;
	return 0;
}
