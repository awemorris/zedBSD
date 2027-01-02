/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what the system indicator's popup is drawn with: its
 * parts (userland/desktop/wayland/status-draw.c: the card, the switch, the
 * slider, the bar, the heading, the row, the button and the list of places)
 * and its icons (icons.c).  The drawing calls of the glass are stubs that
 * keep what they are asked to draw.
 *
 * The expected values are worked out by hand from the measures of the
 * popup's parts (the comments show the arithmetic), not taken from what the
 * code prints.  The stub text is eight units a byte wide, and the accent's
 * stub writes the part and the appearance it was asked for into the colour.
 */

#include "userland/desktop/wayland/status-draw.c"
#include "userland/desktop/wayland/status-rules.c"
#include "userland/desktop/wayland/icons.c"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* The most drawing calls and probes one case makes. */
#define TEST_DRAWN	16U

/* The check mark's width in the stub font. */
#define TEST_CHECK	10

/* What was asked of the glass. */
enum test_kind {
	TEST_SOLID,
	TEST_TEXT,
	TEST_CENTRED,
	TEST_ICON,
	TEST_GLYPH
};

/* One drawing call: its place (a text's x and baseline, a centred text's centre), and what it was given. */
struct test_drawn {
	enum test_kind kind;
	float x;
	float y;
	float width;
	float height;
	float radius;
	float color[4];
	char text[64];
	int32_t limit;
	unsigned size;
	unsigned icon;
	unsigned kept;
};

/* The drawing calls of the case so far, and how many there were. */
static struct test_drawn test_drawn[TEST_DRAWN];
static unsigned test_draws;

/* The hover probes of the case so far, and how many there were. */
static struct kwl_status_rect test_probes[TEST_DRAWN];
static unsigned test_probe_count;

/* The check mark's width the stub font reports; 0 for a font without it. */
static int32_t test_check_width = TEST_CHECK;

/* The compositor the parts are drawn for: only its appearance and pointer are read. */
static struct kwl_server test_server;

/* The checks made and failed. */
static unsigned checks;
static unsigned failures;

static void check(int good, const char *name);
static struct test_drawn *test_record(enum test_kind kind, const float *color);
static void begin(void);
static int colour_is(const float *got, float red, float green, float blue, float alpha);
static int accent_is(const float *got, unsigned part, float alpha);
static void check_solid(unsigned index, float x, float y, float width, float height, float radius, const char *name);
static void check_word(unsigned index, enum test_kind kind, float x, float baseline, const char *text, int32_t limit, const char *name);
static void check_probe(unsigned index, int32_t x, int32_t y, int32_t width, int32_t height, const char *name);
static void case_list(void);
static void case_card(void);
static void case_plate_ground(void);
static void case_switch(void);
static void case_slider(void);
static void case_bar(void);
static void case_heading(void);
static void case_row(void);
static void case_row_limits(void);
static void case_row_chosen(void);
static void case_row_pointer(void);
static void case_row_seen(void);
static void case_button(void);
static void case_icons_order(void);
static void case_icons_sizes(void);
static void case_icons_pictures(void);

/* A text's width: eight units a byte. */
int32_t
glass_text_width(
	struct kwl_server *server,
	enum glass_size size,
	const char *text)
{
	(void)server;
	(void)size;
	return (int32_t)strlen(text) * 8;
}

/* A glyph's width: the check mark's. */
int32_t
glass_glyph_advance(
	struct kwl_server *server,
	enum glass_size size,
	unsigned index)
{
	(void)server;
	(void)size;

	/* The parts ask for no other glyph. */
	if (index != GLASS_CHECK_GLYPH)
		return 0;

	/* The stub font's check mark. */
	return test_check_width;
}

/* Keeps a filled shape. */
void
glass_draw_solid(
	struct kwl_server *server,
	struct kwl_list *command,
	float x,
	float y,
	float width,
	float height,
	float radius,
	const float *color)
{
	struct test_drawn *drawn;

	(void)server;
	(void)command;
	drawn = test_record(TEST_SOLID, color);
	drawn->x = x;
	drawn->y = y;
	drawn->width = width;
	drawn->height = height;
	drawn->radius = radius;
}

/* Keeps a line of text from x. */
void
glass_draw_text(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	int32_t x,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	struct test_drawn *drawn;

	(void)server;
	(void)command;
	drawn = test_record(TEST_TEXT, color);
	drawn->x = (float)x;
	drawn->y = (float)baseline;
	drawn->size = (unsigned)size;
	drawn->limit = limit;
	(void)snprintf(drawn->text, sizeof(drawn->text), "%s", text);
}

/* Keeps a line of text about a centre. */
void
glass_draw_text_centred(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	int32_t centre,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	struct test_drawn *drawn;

	(void)server;
	(void)command;
	drawn = test_record(TEST_CENTRED, color);
	drawn->x = (float)centre;
	drawn->y = (float)baseline;
	drawn->size = (unsigned)size;
	drawn->limit = limit;
	(void)snprintf(drawn->text, sizeof(drawn->text), "%s", text);
}

/* Keeps an icon. */
void
glass_draw_icon(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned icon,
	int32_t x,
	int32_t y,
	unsigned pixels,
	const float *color)
{
	struct test_drawn *drawn;

	(void)server;
	(void)command;
	drawn = test_record(TEST_ICON, color);
	drawn->x = (float)x;
	drawn->y = (float)y;
	drawn->size = pixels;
	drawn->icon = icon;
}

/* Keeps a glyph of the atlas. */
void
glass_draw_glyph(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	unsigned index,
	int32_t x,
	int32_t baseline,
	const float *color)
{
	struct test_drawn *drawn;

	(void)server;
	(void)command;
	drawn = test_record(TEST_GLYPH, color);
	drawn->x = (float)x;
	drawn->y = (float)baseline;
	drawn->size = (unsigned)size;
	drawn->icon = index;
}

/* Keeps a hover probe. */
void
kwl_hover_probe(
	struct kwl_server *server,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	(void)server;

	/* No case makes this many. */
	if (test_probe_count >= TEST_DRAWN)
		return;

	test_probes[test_probe_count].x = x;
	test_probes[test_probe_count].y = y;
	test_probes[test_probe_count].width = width;
	test_probes[test_probe_count].height = height;
	test_probe_count++;
}

/* Writes the part and the appearance asked for into the accent's colour. */
void
kwl_accent_colour(
	const struct kwl_server *server,
	int dark_ground,
	unsigned part,
	float alpha,
	float *out)
{
	(void)server;
	out[0] = 0.5f + 0.125f * (float)part;
	out[1] = dark_ground ? 0.9375f : 0.8125f;
	out[2] = 0.25f;
	out[3] = alpha;
}

/* Draws the accent's colours as they are. */
unsigned
kwl_accent_as_is(
	struct kwl_server *server)
{
	unsigned previous;

	previous = server->keep_colours;
	server->keep_colours = 1U;
	return previous;
}

/* Gives the mapping of the colours back. */
void
kwl_accent_done(
	struct kwl_server *server,
	unsigned previous)
{
	server->keep_colours = previous;
}

int
main(
	void)
{
	int dark;

	/* The list and the icons have no appearance. */
	case_list();
	case_icons_order();
	case_icons_sizes();
	case_icons_pictures();

	/* Every part in the light appearance, then in the dark one. */
	for (dark = 0; dark <= 1; dark++) {
		printf("-- dark %d\n", dark);
		test_server.dark = dark;
		case_card();
		case_plate_ground();
		case_switch();
		case_slider();
		case_bar();
		case_heading();
		case_row();
		case_row_limits();
		case_row_chosen();
		case_row_pointer();
		case_row_seen();
		case_button();
		check(test_server.keep_colours == 0U, "the mapping of the colours was given back");
	}

	printf("status-draw host test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	printf("PASS\n");
	return 0;
}

/* Checks one thing. */
static void
check(
	int good,
	const char *name)
{
	/* Counts the check, and says how it went. */
	checks++;
	if (good) {
		printf("ok: %s\n", name);
		return;
	}

	failures++;
	printf("FAIL: %s\n", name);
}

/* Takes the next drawing call's record; the last one is written over when there are too many. */
static struct test_drawn *
test_record(
	enum test_kind kind,
	const float *color)
{
	struct test_drawn *drawn;
	unsigned index;

	/* The call's place in the case's records; every call is counted. */
	index = test_draws;
	if (index >= TEST_DRAWN)
		index = TEST_DRAWN - 1U;
	test_draws++;

	/* What every kind of call has. */
	drawn = &test_drawn[index];
	memset(drawn, 0, sizeof(*drawn));
	drawn->kind = kind;
	drawn->kept = test_server.keep_colours;
	memcpy(drawn->color, color, sizeof(drawn->color));
	return drawn;
}

/* Forgets the calls and probes of the case before, and puts the pointer far away. */
static void
begin(
	void)
{
	memset(test_drawn, 0, sizeof(test_drawn));
	test_draws = 0U;
	test_probe_count = 0U;
	test_check_width = TEST_CHECK;
	test_server.pointer_x = -10000;
	test_server.pointer_y = -10000;
}

/* Tells whether a colour is the wanted one. */
static int
colour_is(
	const float *got,
	float red,
	float green,
	float blue,
	float alpha)
{
	float want[4];
	float difference;
	unsigned index;

	/* Compares the four channels, with room for the floats' rounding. */
	want[0] = red;
	want[1] = green;
	want[2] = blue;
	want[3] = alpha;
	for (index = 0U; index < 4U; index++) {
		difference = got[index] - want[index];
		if (difference < -0.001f || difference > 0.001f)
			return 0;
	}

	return 1;
}

/* Tells whether a colour is the accent's part for the appearance shown, at an opacity. */
static int
accent_is(
	const float *got,
	unsigned part,
	float alpha)
{
	float green;
	int same;

	/* The stub's colour of the appearance shown. */
	green = 0.8125f;
	if (test_server.dark)
		green = 0.9375f;
	same = colour_is(got, 0.5f + 0.125f * (float)part, green, 0.25f, alpha);
	return same;
}

/* Checks a filled shape's place and corners. */
static void
check_solid(
	unsigned index,
	float x,
	float y,
	float width,
	float height,
	float radius,
	const char *name)
{
	const struct test_drawn *drawn;
	int good;

	drawn = &test_drawn[index];
	good = index < test_draws && drawn->kind == TEST_SOLID && drawn->x == x && drawn->y == y && drawn->width == width && drawn->height == height && drawn->radius == radius;
	if (!good)
		printf("got solid {%g,%g,%g,%g} r %g\n", drawn->x, drawn->y, drawn->width, drawn->height, drawn->radius);
	check(good, name);
}

/* Checks a line of text's place, words and room. */
static void
check_word(
	unsigned index,
	enum test_kind kind,
	float x,
	float baseline,
	const char *text,
	int32_t limit,
	const char *name)
{
	const struct test_drawn *drawn;
	int good;

	drawn = &test_drawn[index];
	good = index < test_draws && drawn->kind == kind && drawn->x == x && drawn->y == baseline && drawn->size == (unsigned)SIZE_BAR && strcmp(drawn->text, text) == 0 && drawn->limit == limit;
	if (!good)
		printf("got text {%g,%g} \"%s\" limit %d\n", drawn->x, drawn->y, drawn->text, drawn->limit);
	check(good, name);
}

/* Checks a hover probe's rectangle. */
static void
check_probe(
	unsigned index,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height,
	const char *name)
{
	const struct kwl_status_rect *probe;
	int good;

	probe = &test_probes[index];
	good = index < test_probe_count && probe->x == x && probe->y == y && probe->width == width && probe->height == height;
	if (!good)
		printf("got probe {%d,%d,%d,%d}\n", probe->x, probe->y, probe->width, probe->height);
	check(good, name);
}

/* The list of places: what one keeps, and that it takes 224 and no more. */
static void
case_list(
	void)
{
	static struct kwl_status_list list;
	const struct kwl_status_item *item;
	unsigned index;
	int error;

	/* A list with old bytes in it. */
	memset(&list, 0xff, sizeof(list));
	list.count = 0U;
	error = kwl_status_list_add(&list, 3U, 7U, "row", 1, 2, 30, 40);
	item = &list.items[0];
	check(error == 0 && list.count == 1U, "a place is added");
	check(item->action == 3U && item->index == 7U && strcmp(item->name, "row") == 0, "what it does and to which");
	check(item->rect.x == 1 && item->rect.y == 2 && item->rect.width == 30 && item->rect.height == 40, "its place");
	check(item->flags == 0U && item->radius == 9, "no flags and corners of 9");

	/* Up to the 224th. */
	for (index = 1U; index < 224U; index++) {
		error = kwl_status_list_add(&list, 1U, index, "row", 0, 0, 1, 1);
		if (error != 0)
			break;
	}
	check(error == 0 && list.count == 224U, "224 places are taken");

	/* The 225th is refused and changes nothing. */
	error = kwl_status_list_add(&list, 9U, 999U, "over", 5, 5, 5, 5);
	check(error == ENOSPC && list.count == 224U, "the 225th is refused");
	check(list.items[223].action == 1U && list.items[223].index == 223U, "the last place is as it was");
}

/* The card: white, grey in the dark appearance, or the accent when lit. */
static void
case_card(
	void)
{
	begin();
	kwl_status_draw_card(&test_server, NULL, 10, 20, 100, 60, 0U);
	check(test_draws == 1U, "card: one shape");
	check_solid(0U, 10.0f, 20.0f, 100.0f, 60.0f, 14.0f, "card: its place and corners");
	if (test_server.dark) {
		check(colour_is(test_drawn[0].color, 0.20f, 0.24f, 0.30f, 1.0f) && test_drawn[0].kept == 1U, "card: grey as it is in the dark");
	} else {
		check(colour_is(test_drawn[0].color, 1.0f, 1.0f, 1.0f, 0.92f) && test_drawn[0].kept == 0U, "card: white at 0.92");
	}

	begin();
	kwl_status_draw_card(&test_server, NULL, 10, 20, 100, 60, 1U);
	check(test_draws == 1U, "lit card: one shape, no white");
	check_solid(0U, 10.0f, 20.0f, 100.0f, 60.0f, 14.0f, "lit card: its place and corners");
	check(accent_is(test_drawn[0].color, KWL_ACCENT_FILL, 1.0f) && test_drawn[0].kept == 1U, "lit card: the accent's fill as it is");
}

/* The empty card on the popup's ground: lighter than the ground in either appearance. */
static void
case_plate_ground(
	void)
{
	/* The popup's ground (0.90, 0.93, 0.98), and the dark glass the glass draws for it at 0.86. */
	static const float grounds[2][3] = { { 0.90f, 0.93f, 0.98f }, { 0.0905f, 0.1109f, 0.1502f } };
	static const float weights[3] = { 0.2126f, 0.7152f, 0.0722f };
	float *got = test_drawn[0].color;
	float ground = 0.0f;
	float plate = 0.0f;
	float shift = 0.0f;
	unsigned index;

	begin();
	kwl_status_draw_plate(&test_server, NULL, 0, 0, 100, 60, 14.0f);
	/* In the dark, a colourless shape not kept has its lightness turned over. */
	if (test_server.dark && !test_drawn[0].kept)
		shift = 1.0f - (fmaxf(got[0], fmaxf(got[1], got[2])) + fminf(got[0], fminf(got[1], got[2])));
	for (index = 0U; index < 3U; index++) {
		ground += weights[index] * grounds[test_server.dark][index];
		plate += weights[index] * (fminf(1.0f, fmaxf(0.0f, got[index] + shift)) * got[3] + grounds[test_server.dark][index] * (1.0f - got[3]));
	}
	check(plate - ground >= 0.03f, "plate: stands off the ground");
	check(!test_server.dark || plate > 0.05f, "plate: not black in the dark");
}

/* The switch: off and on, usable and not. */
static void
case_switch(
	void)
{
	/* Off: the grey pill, and the knob (32 - 26) / 2 = 3 in at the left. */
	begin();
	kwl_status_draw_switch(&test_server, NULL, 100, 50, 0U, 1U);
	check(test_draws == 2U, "switch off: a pill and a knob");
	check_solid(0U, 100.0f, 50.0f, 52.0f, 32.0f, 16.0f, "switch off: the pill");
	check(colour_is(test_drawn[0].color, 0.62f, 0.66f, 0.72f, 1.0f), "switch off: grey");
	check_solid(1U, 103.0f, 53.0f, 26.0f, 26.0f, 13.0f, "switch off: the knob at the left");
	check(colour_is(test_drawn[1].color, 1.0f, 1.0f, 1.0f, 1.0f), "switch off: a white knob");

	/* On: the accent, and the knob at 100 + 52 - 3 - 26 = 123. */
	begin();
	kwl_status_draw_switch(&test_server, NULL, 100, 50, 1U, 1U);
	check(accent_is(test_drawn[0].color, KWL_ACCENT_FILL, 1.0f) && test_drawn[0].kept == 1U, "switch on: the accent's fill");
	check_solid(1U, 123.0f, 53.0f, 26.0f, 26.0f, 13.0f, "switch on: the knob at the right");

	/* Not usable: both at 0.35. */
	begin();
	kwl_status_draw_switch(&test_server, NULL, 100, 50, 0U, 0U);
	check(colour_is(test_drawn[0].color, 0.62f, 0.66f, 0.72f, 0.35f), "switch unusable: a faint pill");
	check(colour_is(test_drawn[1].color, 1.0f, 1.0f, 1.0f, 0.35f), "switch unusable: a faint knob");
}

/* The slider: the line in the middle of its 28, the filled part, the edge and the knob. */
static void
case_slider(
	void)
{
	static const struct kwl_status_rect track = { 200, 300, 128, 28 };

	/* Half: the knob at 200 + (128 - 28) * 50 / 100 = 250; the fill reaches its middle, 250 - 200 + 14 = 64. */
	begin();
	kwl_status_draw_slider(&test_server, NULL, &track, 50U, 1U);
	check(test_draws == 4U, "slider: line, fill, edge, knob");
	check_solid(0U, 200.0f, 310.0f, 128.0f, 8.0f, 4.0f, "slider: the line");
	check(colour_is(test_drawn[0].color, 0.62f, 0.66f, 0.72f, 0.55f), "slider: the line's grey");
	check_solid(1U, 200.0f, 310.0f, 64.0f, 8.0f, 4.0f, "slider: the filled part");
	check(accent_is(test_drawn[1].color, KWL_ACCENT_FILL, 1.0f) && test_drawn[1].kept == 1U, "slider: filled with the accent");
	check_solid(2U, 249.0f, 299.0f, 30.0f, 30.0f, 15.0f, "slider: the knob's edge");
	check(colour_is(test_drawn[2].color, 0.12f, 0.16f, 0.24f, 0.25f), "slider: the edge's colour");
	check_solid(3U, 250.0f, 300.0f, 28.0f, 28.0f, 14.0f, "slider: the knob");
	check(colour_is(test_drawn[3].color, 1.0f, 1.0f, 1.0f, 1.0f) && test_drawn[3].kept == 1U, "slider: a white knob in either appearance");

	/* Not usable: the accent, the edge and the knob at 0.35 (the edge 0.25 * 0.35 = 0.0875); the line as it was. */
	begin();
	kwl_status_draw_slider(&test_server, NULL, &track, 50U, 0U);
	check(colour_is(test_drawn[0].color, 0.62f, 0.66f, 0.72f, 0.55f), "slider unusable: the line as it was");
	check(accent_is(test_drawn[1].color, KWL_ACCENT_FILL, 0.35f), "slider unusable: a faint fill");
	check(colour_is(test_drawn[2].color, 0.12f, 0.16f, 0.24f, 0.0875f), "slider unusable: a faint edge");
	check(colour_is(test_drawn[3].color, 1.0f, 1.0f, 1.0f, 0.35f), "slider unusable: a faint knob");
}

/* The bar: the ground and the fraction of it filled. */
static void
case_bar(
	void)
{
	float nothing;

	begin();
	kwl_status_draw_bar(&test_server, NULL, 10, 20, 200, 0.5f);
	check(test_draws == 2U, "bar: ground and fill");
	check_solid(0U, 10.0f, 20.0f, 200.0f, 6.0f, 3.0f, "bar: the ground");
	check(colour_is(test_drawn[0].color, 0.62f, 0.66f, 0.72f, 0.55f), "bar: the ground's grey");
	check_solid(1U, 10.0f, 20.0f, 100.0f, 6.0f, 3.0f, "bar: half filled");
	check(accent_is(test_drawn[1].color, KWL_ACCENT_FILL, 1.0f) && test_drawn[1].kept == 1U, "bar: filled with the accent");

	/* The fraction kept within 0 and 1, and nothing filled at 0. */
	begin();
	kwl_status_draw_bar(&test_server, NULL, 10, 20, 200, 0.0f);
	check(test_draws == 1U, "bar: nothing filled at 0");
	begin();
	kwl_status_draw_bar(&test_server, NULL, 10, 20, 200, -1.0f);
	check(test_draws == 1U, "bar: below 0 is 0");
	begin();
	nothing = 0.0f;
	nothing = nothing / nothing;
	kwl_status_draw_bar(&test_server, NULL, 10, 20, 200, nothing);
	check(test_draws == 1U, "bar: not a number is 0");
	begin();
	kwl_status_draw_bar(&test_server, NULL, 10, 20, 200, 2.0f);
	check_solid(1U, 10.0f, 20.0f, 200.0f, 6.0f, 3.0f, "bar: above 1 is full");
}

/* The heading: 28 high, its words at the left 10 and baseline 19, and nothing when out of sight. */
static void
case_heading(
	void)
{
	static const struct kwl_status_area area = { 1000, 500, 300, 500, 100 };

	begin();
	kwl_status_draw_heading(&test_server, NULL, &area, 0, "Outputs");
	check(test_draws == 1U, "heading: one line");
	check_word(0U, TEST_TEXT, 1010.0f, 519.0f, "Outputs", 280, "heading: its place");
	check(colour_is(test_drawn[0].color, 0.34f, 0.38f, 0.46f, 1.0f), "heading: soft");
	check(test_probe_count == 0U, "heading: no probe");

	/* It ends at the seen part's top: 500 - 28 + 28 = 500. */
	begin();
	kwl_status_draw_heading(&test_server, NULL, &area, -28, "Outputs");
	check(test_draws == 0U, "heading: nothing above the seen part");
	begin();
	kwl_status_draw_heading(&test_server, NULL, &area, -27, "Outputs");
	check(test_draws == 1U, "heading: one unit in sight is drawn");

	/* It starts at the seen part's end: 500 + 100 = 600. */
	begin();
	kwl_status_draw_heading(&test_server, NULL, &area, 100, "Outputs");
	check(test_draws == 0U, "heading: nothing below the seen part");
	begin();
	kwl_status_draw_heading(&test_server, NULL, &area, 99, "Outputs");
	check(test_draws == 1U, "heading: one unit in sight from below is drawn");
}

/* The row with an icon, a word and a mark. */
static void
case_row(
	void)
{
	static const struct kwl_status_area area = { 1000, 500, 300, 500, 100 };
	static const struct kwl_status_rect rect = { 0, 0, 300, 36 };
	struct kwl_status_row row;

	row.icon = GLASS_ICON_SETTINGS;
	row.name = "home";
	row.word = "Saved";
	row.mark = GLASS_ICON_LOCK;
	row.chosen = 0U;
	row.faint = 0U;

	/*
	 * The icon 20 at left 10, (36 - 20) / 2 = 8 down; the mark 16 at 10 from
	 * the right (1274), (36 - 16) / 2 = 10 down; the word (40 wide) ending 6
	 * left of the mark (1228 to 1268); the name at left 40 cut 8 left of the
	 * word (1228 - 8 - 1040 = 180); the baseline 500 + 18 + 5.
	 */
	begin();
	kwl_status_draw_row(&test_server, NULL, &area, &rect, &row);
	check(test_draws == 4U, "row: icon, name, word, mark");
	check(test_drawn[0].kind == TEST_ICON && test_drawn[0].icon == (unsigned)GLASS_ICON_SETTINGS && test_drawn[0].size == 20U, "row: the icon of 20");
	check(test_drawn[0].x == 1010.0f && test_drawn[0].y == 508.0f, "row: the icon's place");
	check(accent_is(test_drawn[0].color, KWL_ACCENT_TEXT, 1.0f) && test_drawn[0].kept == 1U, "row: the icon in the accent that reads on the ground");
	check_word(1U, TEST_TEXT, 1040.0f, 523.0f, "home", 180, "row: the name");
	check(colour_is(test_drawn[1].color, 0.12f, 0.16f, 0.24f, 1.0f), "row: the name in ink");
	check_word(2U, TEST_TEXT, 1228.0f, 523.0f, "Saved", 40, "row: the word");
	check(colour_is(test_drawn[2].color, 0.34f, 0.38f, 0.46f, 1.0f), "row: the word soft");
	check(test_drawn[3].kind == TEST_ICON && test_drawn[3].icon == (unsigned)GLASS_ICON_LOCK && test_drawn[3].size == 16U, "row: the mark of 16");
	check(test_drawn[3].x == 1274.0f && test_drawn[3].y == 510.0f, "row: the mark's place");
	check(colour_is(test_drawn[3].color, 0.34f, 0.38f, 0.46f, 1.0f), "row: the mark soft");
	check(test_probe_count == 1U, "row: one probe");
	check_probe(0U, 1000, 500, 300, 36, "row: the probe");

	/* Faint: the name and the icon at 0.45, the word as it was; it does not light under the pointer. */
	row.faint = 1U;
	begin();
	test_server.pointer_x = 1050;
	test_server.pointer_y = 510;
	kwl_status_draw_row(&test_server, NULL, &area, &rect, &row);
	check(test_draws == 4U, "faint row: not lit under the pointer");
	check(accent_is(test_drawn[0].color, KWL_ACCENT_TEXT, 0.45f), "faint row: a faint icon");
	check(colour_is(test_drawn[1].color, 0.12f, 0.16f, 0.24f, 0.45f), "faint row: a faint name");
	check(colour_is(test_drawn[2].color, 0.34f, 0.38f, 0.46f, 1.0f), "faint row: the word as it was");
}

/* The name's room with less at the row's ends, and a row without a name. */
static void
case_row_limits(
	void)
{
	static const struct kwl_status_area area = { 1000, 500, 300, 500, 100 };
	static const struct kwl_status_rect rect = { 0, 0, 300, 36 };
	struct kwl_status_row row;

	row.icon = GLASS_ICON_SETTINGS;
	row.name = "home";
	row.word = "Saved";
	row.mark = GLASS_ICON_COUNT;
	row.chosen = 0U;
	row.faint = 0U;

	/* Without a mark the word ends 12 from the right: 1288 - 40 = 1248; 1248 - 8 - 1040 = 200. */
	begin();
	kwl_status_draw_row(&test_server, NULL, &area, &rect, &row);
	check(test_draws == 3U, "row without a mark");
	check_word(2U, TEST_TEXT, 1248.0f, 523.0f, "Saved", 40, "row without a mark: the word 12 from the right");
	check_word(1U, TEST_TEXT, 1040.0f, 523.0f, "home", 200, "row without a mark: the name's room");

	/* The name alone reaches 12 from the right: 1288 - 1040 = 248. */
	row.word = NULL;
	begin();
	kwl_status_draw_row(&test_server, NULL, &area, &rect, &row);
	check(test_draws == 2U, "row with a name alone");
	check_word(1U, TEST_TEXT, 1040.0f, 523.0f, "home", 248, "row with a name alone: its room");

	/* Without an icon the name starts at 12: 1288 - 1012 = 276. */
	row.icon = GLASS_ICON_COUNT;
	begin();
	kwl_status_draw_row(&test_server, NULL, &area, &rect, &row);
	check(test_draws == 1U, "row without an icon");
	check_word(0U, TEST_TEXT, 1012.0f, 523.0f, "home", 276, "row without an icon: the name at 12");

	/* A mark without a word: the name is cut 8 left of it: 1274 - 8 - 1012 = 254. */
	row.mark = GLASS_ICON_LOCK;
	begin();
	kwl_status_draw_row(&test_server, NULL, &area, &rect, &row);
	check_word(0U, TEST_TEXT, 1012.0f, 523.0f, "home", 254, "row with a mark alone: the name's room");

	/* A long word takes at most half the row (150): 1288 - 150 = 1138; 1138 - 8 - 1012 = 118. */
	row.mark = GLASS_ICON_COUNT;
	row.word = "abcdefghijabcdefghijabcdefghijabcdefghij";
	begin();
	kwl_status_draw_row(&test_server, NULL, &area, &rect, &row);
	check_word(1U, TEST_TEXT, 1138.0f, 523.0f, "abcdefghijabcdefghijabcdefghijabcdefghij", 150, "a long word is cut at half the row");
	check_word(0U, TEST_TEXT, 1012.0f, 523.0f, "home", 118, "a long word leaves the name its room");

	/* No name, nothing at all. */
	row.name = NULL;
	begin();
	kwl_status_draw_row(&test_server, NULL, &area, &rect, &row);
	check(test_draws == 0U && test_probe_count == 0U, "row without a name: nothing");
}

/* The chosen row: the accent's pale ground, the check mark, and no mark icon. */
static void
case_row_chosen(
	void)
{
	static const struct kwl_status_area area = { 1000, 500, 300, 500, 100 };
	static const struct kwl_status_rect rect = { 0, 0, 300, 36 };
	struct kwl_status_row row;

	row.icon = GLASS_ICON_SETTINGS;
	row.name = "home";
	row.word = "Saved";
	row.mark = GLASS_ICON_LOCK;
	row.chosen = 1U;
	row.faint = 0U;

	/* The check (10 wide) 12 from the right (1278); the word ends 6 left of it (1232 to 1272); 1232 - 8 - 1040 = 184. */
	begin();
	kwl_status_draw_row(&test_server, NULL, &area, &rect, &row);
	check(test_draws == 5U, "chosen row: ground, icon, name, word, check");
	check_solid(0U, 1002.0f, 502.0f, 296.0f, 32.0f, 9.0f, "chosen row: the ground 2 in");
	check(accent_is(test_drawn[0].color, KWL_ACCENT_FILL, 0.16f) && test_drawn[0].kept == 1U, "chosen row: the accent's fill at 0.16");
	check_word(2U, TEST_TEXT, 1040.0f, 523.0f, "home", 184, "chosen row: the name's room");
	check_word(3U, TEST_TEXT, 1232.0f, 523.0f, "Saved", 40, "chosen row: the word left of the check");
	check(test_drawn[4].kind == TEST_GLYPH && test_drawn[4].icon == GLASS_CHECK_GLYPH && test_drawn[4].size == (unsigned)SIZE_BAR, "chosen row: the check mark");
	check(test_drawn[4].x == 1278.0f && test_drawn[4].y == 523.0f, "chosen row: the check's place");
	check(accent_is(test_drawn[4].color, KWL_ACCENT_TEXT, 1.0f) && test_drawn[4].kept == 1U, "chosen row: the check in the accent that reads on the ground");

	/* A font without the check mark draws none and keeps the word 12 from the right. */
	begin();
	test_check_width = 0;
	kwl_status_draw_row(&test_server, NULL, &area, &rect, &row);
	check(test_draws == 4U, "chosen row without the glyph: no check, no mark");
	check_word(3U, TEST_TEXT, 1248.0f, 523.0f, "Saved", 40, "chosen row without the glyph: the word");
}

/* The row under the pointer. */
static void
case_row_pointer(
	void)
{
	static const struct kwl_status_area area = { 1000, 500, 300, 500, 100 };
	static const struct kwl_status_rect rect = { 0, 0, 300, 36 };
	struct kwl_status_row row;

	row.icon = GLASS_ICON_COUNT;
	row.name = "home";
	row.word = NULL;
	row.mark = GLASS_ICON_COUNT;
	row.chosen = 0U;
	row.faint = 0U;

	begin();
	test_server.pointer_x = 1050;
	test_server.pointer_y = 510;
	kwl_status_draw_row(&test_server, NULL, &area, &rect, &row);
	check(test_draws == 2U, "row under the pointer: lit");
	check_solid(0U, 1000.0f, 500.0f, 300.0f, 36.0f, 9.0f, "row under the pointer: the light");
	check(colour_is(test_drawn[0].color, 0.12f, 0.16f, 0.24f, 0.08f), "row under the pointer: its colour");

	/* The pointer one unit past the row's end does not light it. */
	begin();
	test_server.pointer_x = 1300;
	test_server.pointer_y = 510;
	kwl_status_draw_row(&test_server, NULL, &area, &rect, &row);
	check(test_draws == 1U, "row beside the pointer: not lit");
}

/* Rows partly and wholly out of the seen part. */
static void
case_row_seen(
	void)
{
	static const struct kwl_status_area area = { 1000, 500, 300, 500, 100 };
	struct kwl_status_rect rect;
	struct kwl_status_row row;

	row.icon = GLASS_ICON_COUNT;
	row.name = "home";
	row.word = NULL;
	row.mark = GLASS_ICON_COUNT;
	row.chosen = 0U;
	row.faint = 0U;
	rect.x = 0;
	rect.width = 300;
	rect.height = 36;

	/* Wholly above (464 to 500) and wholly below (600 on). */
	rect.y = -36;
	begin();
	kwl_status_draw_row(&test_server, NULL, &area, &rect, &row);
	check(test_draws == 0U && test_probe_count == 0U, "row above the seen part: nothing and no probe");
	rect.y = 100;
	begin();
	kwl_status_draw_row(&test_server, NULL, &area, &rect, &row);
	check(test_draws == 0U && test_probe_count == 0U, "row below the seen part: nothing and no probe");

	/* Partly above (480 to 516): drawn whole; only the seen 500 to 516 takes the pointer. */
	rect.y = -20;
	begin();
	test_server.pointer_x = 1050;
	test_server.pointer_y = 490;
	kwl_status_draw_row(&test_server, NULL, &area, &rect, &row);
	check(test_draws == 1U, "cut row: the pointer on its hidden part does not light it");
	check_probe(0U, 1000, 500, 300, 16, "cut row: the probe is its seen part");
	begin();
	test_server.pointer_x = 1050;
	test_server.pointer_y = 510;
	kwl_status_draw_row(&test_server, NULL, &area, &rect, &row);
	check(test_draws == 2U, "cut row: the pointer on its seen part lights it");
	check_solid(0U, 1000.0f, 480.0f, 300.0f, 36.0f, 9.0f, "cut row: the light is the whole row's");
}

/* The button: its pale ground, its words in the middle, its width, and the pointer. */
static void
case_button(
	void)
{
	static const struct kwl_status_area area = { 1000, 500, 300, 500, 100 };
	struct kwl_status_rect rect;
	int32_t width;

	rect.x = 20;
	rect.y = 40;
	rect.width = 100;
	rect.height = 30;

	/* The words' width of "Disconnect" (10 * 8) and 28. */
	begin();
	width = kwl_status_button_width(&test_server, "Disconnect");
	check(width == 108, "button: the width of its words and 28");

	/* The words about 1020 + 50 on the baseline 540 + 15 + 5. */
	begin();
	kwl_status_draw_button(&test_server, NULL, &area, &rect, "Disconnect");
	check(test_draws == 2U, "button: ground and words");
	check_solid(0U, 1020.0f, 540.0f, 100.0f, 30.0f, 9.0f, "button: the ground");
	check(accent_is(test_drawn[0].color, KWL_ACCENT_FILL, 0.14f) && test_drawn[0].kept == 1U, "button: the accent's fill at 0.14");
	check_word(1U, TEST_CENTRED, 1070.0f, 560.0f, "Disconnect", 100, "button: the words in the middle");
	check(accent_is(test_drawn[1].color, KWL_ACCENT_TEXT, 1.0f) && test_drawn[1].kept == 1U, "button: words in the accent that reads on the ground");
	check_probe(0U, 1020, 540, 100, 30, "button: the probe");

	/* Under the pointer the ground is 0.24. */
	begin();
	test_server.pointer_x = 1030;
	test_server.pointer_y = 550;
	kwl_status_draw_button(&test_server, NULL, &area, &rect, "Disconnect");
	check(accent_is(test_drawn[0].color, KWL_ACCENT_FILL, 0.24f), "button under the pointer: 0.24");

	/* Out of sight. */
	rect.y = 100;
	begin();
	kwl_status_draw_button(&test_server, NULL, &area, &rect, "Disconnect");
	check(test_draws == 0U && test_probe_count == 0U, "button out of sight: nothing and no probe");
}

/* The new icons stand between the cloud's attention mark and the desktops' cat. */
static void
case_icons_order(
	void)
{
	check(GLASS_ICON_SETTINGS == GLASS_ICON_CLOUD_ALERT + 1, "icons: settings follows cloud attention");
	check(GLASS_ICON_SUN == GLASS_ICON_SETTINGS + 1, "icons: sun");
	check(GLASS_ICON_MONITOR == GLASS_ICON_SUN + 1, "icons: monitor");
	check(GLASS_ICON_MICROPHONE == GLASS_ICON_MONITOR + 1, "icons: microphone");
	check(GLASS_ICON_BELL == GLASS_ICON_MICROPHONE + 1, "icons: bell");
	check(GLASS_ICON_RECORD == GLASS_ICON_BELL + 1, "icons: record");
	check(GLASS_ICON_BATTERY == GLASS_ICON_RECORD + 1, "icons: battery");
	check(GLASS_ICON_LOCK == GLASS_ICON_BATTERY + 1, "icons: lock");
	check(GLASS_ICON_HEADPHONES == GLASS_ICON_LOCK + 1, "icons: headphones");
	check(GLASS_ICON_MOUSE == GLASS_ICON_HEADPHONES + 1, "icons: mouse");
	check(GLASS_ICON_KEYBOARD == GLASS_ICON_MOUSE + 1, "icons: keyboard");
	check(GLASS_ICON_PHONE == GLASS_ICON_KEYBOARD + 1, "icons: phone");
	check(GLASS_ICON_POWER_MODE == GLASS_ICON_PHONE + 1, "icons: power mode");
	check(GLASS_ICON_DESKTOP_CAT == GLASS_ICON_POWER_MODE + 1, "icons: the cat follows power mode");
}

/* Every new icon draws something at the atlas's sizes. */
static void
case_icons_sizes(
	void)
{
	static const unsigned sizes[3] = { 12U, 16U, 20U };
	static uint8_t coverage[20U * 20U];
	unsigned icon;
	unsigned size;
	unsigned place;
	unsigned long sum;
	unsigned empty;

	empty = 0U;
	for (icon = GLASS_ICON_SETTINGS; icon <= GLASS_ICON_POWER_MODE; icon++) {
		for (size = 0U; size < 3U; size++) {
			kwl_icon_raster(icon, sizes[size], coverage, sizes[size]);
			sum = 0UL;
			for (place = 0U; place < sizes[size] * sizes[size]; place++)
				sum += coverage[place];
			if (sum == 0UL) {
				printf("icon %u is empty at %u\n", icon, sizes[size]);
				empty++;
			}
		}
	}
	check(empty == 0U, "icons: none of the 13 is empty at 12, 16 or 20");
}

/*
 * Each picture at the grid's own size (a pixel a unit): one pixel its parts
 * cover and one they leave empty, read off the parts by hand.
 */
static void
case_icons_pictures(
	void)
{
	static const struct {
		unsigned icon;
		unsigned covered_x;
		unsigned covered_y;
		unsigned empty_x;
		unsigned empty_y;
		const char *name;
	} pictures[] = {
		/* The upper slider's line, and the middle of its knob. */
		{ GLASS_ICON_SETTINGS, 4U, 7U, 14U, 7U, "settings" },
		/* The upper ray, and the middle of the ring. */
		{ GLASS_ICON_SUN, 11U, 3U, 11U, 11U, "sun" },
		/* The stand's foot, and the middle of the screen. */
		{ GLASS_ICON_MONITOR, 9U, 20U, 11U, 10U, "monitor" },
		/* The capsule, and left of it. */
		{ GLASS_ICON_MICROPHONE, 11U, 8U, 7U, 4U, "microphone" },
		/* The clapper, and the middle of the bell. */
		{ GLASS_ICON_BELL, 11U, 20U, 11U, 11U, "bell" },
		/* The dot in the middle, and between it and the ring. */
		{ GLASS_ICON_RECORD, 11U, 11U, 11U, 6U, "record" },
		/* The charge, and the empty end of the case. */
		{ GLASS_ICON_BATTERY, 8U, 11U, 16U, 11U, "battery" },
		/* The body, and inside the shackle. */
		{ GLASS_ICON_LOCK, 11U, 15U, 11U, 8U, "lock" },
		/* The left ear's pad, and between the pads. */
		{ GLASS_ICON_HEADPHONES, 4U, 16U, 11U, 16U, "headphones" },
		/* The wheel, and the lower body. */
		{ GLASS_ICON_MOUSE, 11U, 8U, 11U, 15U, "mouse" },
		/* The space bar, and between the keys. */
		{ GLASS_ICON_KEYBOARD, 11U, 14U, 11U, 11U, "keyboard" },
		/* The home line, and the middle of the screen. */
		{ GLASS_ICON_PHONE, 11U, 18U, 11U, 11U, "phone" },
		/* The dial's arc at the top, and under the dial. */
		{ GLASS_ICON_POWER_MODE, 11U, 4U, 11U, 18U, "power mode" },
		/* The cloud as it was: its body, and the dot cut out of it. */
		{ GLASS_ICON_CLOUD_ALERT, 7U, 15U, 11U, 16U, "cloud attention" },
		/* The cat as it was: its body, and the corner. */
		{ GLASS_ICON_DESKTOP_CAT, 11U, 13U, 1U, 1U, "cat" }
	};
	static uint8_t coverage[24U * 24U];
	char name[64];
	unsigned index;
	unsigned covered;
	unsigned empty;

	for (index = 0U; index < sizeof(pictures) / sizeof(pictures[0]); index++) {
		kwl_icon_raster(pictures[index].icon, 24U, coverage, 24U);
		covered = coverage[pictures[index].covered_y * 24U + pictures[index].covered_x];
		empty = coverage[pictures[index].empty_y * 24U + pictures[index].empty_x];
		(void)snprintf(name, sizeof(name), "picture: %s", pictures[index].name);
		if (covered < 200U || empty > 30U)
			printf("%s: covered %u, empty %u\n", pictures[index].name, covered, empty);
		check(covered >= 200U && empty <= 30U, name);
	}
}
