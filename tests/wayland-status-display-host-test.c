/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the Display page of the system indicator's popup
 * (userland/desktop/wayland/status-display.c): the places of its two panes,
 * what it draws, and what a press, a drag or the wheel asks for.  The
 * displays, the light, the choice of a scale and the timers are stubs the
 * cases set, and the drawing calls of the glass are stubs that keep what
 * they are asked to draw.
 *
 * TEST_SHELL builds the check of the displays' side the popup asks
 * (displays-shell.c) instead: the list of the displays, the light and the
 * scale.
 *
 * The expected places are worked out by hand from the measures of the popup
 * (the comments show the arithmetic), not taken from what the code prints.
 * The stub text is eight units a byte wide, and the accent's stub writes the
 * part it was asked for into the colour.
 */

#if defined(TEST_SHELL)

#include "userland/desktop/wayland/displays-shell.c"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* The checks made and failed. */
static unsigned checks;
static unsigned failures;

/* What the stubs were asked, and what they answer. */
static unsigned test_reports;
static unsigned test_light_sets;
static unsigned test_light_set_to;
static unsigned test_applies;
static unsigned test_applied_light;
static char test_scale_key[64];
static unsigned test_scale_set_to;
static int test_scale_error;

/* The compositor and its device. */
static struct kwl_server test_server;
static struct kwl_compose test_compose;

/* Checks one thing. */
static void
check(
	int good,
	const char *name)
{
	checks++;
	if (!good)
		failures++;
	printf("%s: %s\n", good ? "ok" : "FAIL", name);
}

/* The words are as the source has them. */
const char *
kl_tr(
	const char *text)
{
	return text;
}

/* The DisplayPort output is turned off, and so is the anchor's. */
int
kwl_displays_is_off(
	const struct kwl_display_config *config,
	const char *key)
{
	(void)config;
	return strcmp(key, "pci:0:dp:2") == 0 || strcmp(key, "pci:0:edp:1") == 0;
}

int
kwl_output_display_internal(
	struct kwl_server *server,
	VkDisplayKHR display)
{
	(void)server;
	return display == test_compose.displays[0];
}

/* Each display at 150% with two steps; the reports are counted. */
void
kwl_output_scale_report(
	struct kwl_server *server,
	VkDisplayKHR display,
	const char *key,
	struct kwl_output_scale_state *state)
{
	(void)server;
	(void)display;
	(void)key;
	test_reports++;
	memset(state, 0, sizeof(*state));
	state->current = 180U;
	state->offered[0] = 120U;
	state->offered[1] = 180U;
	state->offered_count = 2U;
}

unsigned
kwl_scale_percent(
	unsigned scale120)
{
	return (scale120 * 100U + 60U) / 120U;
}

int
kwl_output_scale_set(
	struct kwl_server *server,
	const char *key,
	unsigned scale120,
	int *saved)
{
	(void)server;
	(void)snprintf(test_scale_key, sizeof(test_scale_key), "%s", key);
	test_scale_set_to = scale120;
	*saved = 0;
	return test_scale_error;
}

int
kwl_backlight_set(
	struct kwl_server *server,
	unsigned percent)
{
	(void)server;
	test_light_sets++;
	test_light_set_to = percent;
	return 0;
}

int
kwl_displays_apply(
	struct kwl_server *server,
	const struct kwl_display_config *wanted,
	int *saved)
{
	(void)server;
	test_applies++;
	test_applied_light = wanted->brightness;
	*saved = 0;
	return 0;
}

/* Makes a machine: the built-in panel on the anchor, a DisplayPort output on a head, and an HDMI one on another. */
static void
reset(
	void)
{
	unsigned index;

	memset(&test_server, 0, sizeof(test_server));
	memset(&test_compose, 0, sizeof(test_compose));
	memset(&displays_briefs, 0, sizeof(displays_briefs));
	test_server.compose = &test_compose;
	test_server.scale120 = 180U;
	test_compose.display_count = 4U;
	for (index = 0U; index < test_compose.display_count; index++)
		test_compose.displays[index] = (VkDisplayKHR)(uintptr_t)(index + 1U);
	(void)snprintf(test_compose.display_names[0], sizeof(test_compose.display_names[0]), "pci:0:edp:1");
	(void)snprintf(test_compose.display_names[1], sizeof(test_compose.display_names[1]), "pci:0:dp:2");
	(void)snprintf(test_compose.display_names[2], sizeof(test_compose.display_names[2]), "pci:0:hdmi:3");
	(void)snprintf(test_compose.display_names[3], sizeof(test_compose.display_names[3]), "pci:0:dp:4");
	test_compose.display = test_compose.displays[0];
	test_compose.output_open = 1U;

	/* The first head shows the DisplayPort output, the second the HDMI one; the fourth output shows nothing. */
	test_compose.heads[0].open = 1U;
	test_compose.heads[0].display = test_compose.displays[1];
	test_compose.heads[1].open = 1U;
	test_compose.heads[1].display = test_compose.displays[2];
	test_reports = 0U;
	test_light_sets = 0U;
	test_applies = 0U;
	test_scale_error = 0;
}

/* The list of the displays. */
static void
case_briefs(
	void)
{
	struct kwl_display_brief briefs[KWL_COMPOSE_DISPLAYS];
	size_t count;

	reset();
	count = kwl_displays_briefs(&test_server, briefs, KWL_COMPOSE_DISPLAYS);

	/* The anchor's is kept though turned off; the DisplayPort one is off, and the fourth shows nothing. */
	check(count == 2U, "two displays shown of four");
	check(strcmp(briefs[0].label, "Built-in display") == 0 && briefs[0].slot == 0U && briefs[0].internal == 1U, "the built-in panel on the anchor");
	check(strcmp(briefs[1].label, "HDMI 3") == 0 && briefs[1].slot == 2U && briefs[1].internal == 0U, "the HDMI output on the second head");
	check(strcmp(briefs[1].key, "pci:0:hdmi:3") == 0, "its key");
	check(briefs[0].scale == 150U && briefs[0].current == 180U && briefs[0].offered_count == 2U && briefs[0].offered[0] == 120U && briefs[0].why == 0U, "the scale and its steps");

	/* Kept while nothing changed: the driver is not asked again. */
	check(test_reports == 2U, "two reports at first");
	(void)kwl_displays_briefs(&test_server, briefs, KWL_COMPOSE_DISPLAYS);
	check(test_reports == 2U, "no report while nothing changed");

	/* A told change, another scale and a game make it again. */
	kwl_displays_tell(&test_server);
	(void)kwl_displays_briefs(&test_server, briefs, KWL_COMPOSE_DISPLAYS);
	check(test_reports == 4U, "made again after a change is told");
	test_server.scale120 = 120U;
	(void)kwl_displays_briefs(&test_server, briefs, KWL_COMPOSE_DISPLAYS);
	check(test_reports == 6U, "made again after the scale changed");
	test_server.scanout = (void *)&test_compose;
	(void)kwl_displays_briefs(&test_server, briefs, KWL_COMPOSE_DISPLAYS);
	check(test_reports == 8U, "made again when a game came");

	/* Only as many as the caller has room for. */
	count = kwl_displays_briefs(&test_server, briefs, 1U);
	check(count == 1U, "one written into room for one");

	/* A network display is listed, its scale fixed. */
	reset();
	test_compose.heads[2].open = 1U;
	test_compose.heads[2].virtual_rdp = 1U;
	test_compose.heads[2].scale120 = 120U;
	(void)snprintf(test_compose.heads[2].name, sizeof(test_compose.heads[2].name), "rdp-1");
	count = kwl_displays_briefs(&test_server, briefs, KWL_COMPOSE_DISPLAYS);
	check(count == 3U && strcmp(briefs[2].label, "Network Display") == 0 && briefs[2].slot == 3U && briefs[2].why == KWL_SCALE_WHY_FIXED && briefs[2].scale == 100U, "the network display");

	/* Without the device there is nothing. */
	test_server.compose = NULL;
	count = kwl_displays_briefs(&test_server, briefs, KWL_COMPOSE_DISPLAYS);
	check(count == 0U, "none without the device");
}

/* The light: set on the way, kept at the end. */
static void
case_light(
	void)
{
	struct kwl_display_brief briefs[KWL_COMPOSE_DISPLAYS];
	int error;

	reset();
	error = kwl_displays_light_slide(&test_server, 150U, 0U);
	check(error == 0 && test_light_sets == 1U && test_light_set_to == 100U && test_applies == 0U, "on the way: set only, within 100");
	(void)kwl_displays_briefs(&test_server, briefs, KWL_COMPOSE_DISPLAYS);
	test_reports = 0U;
	error = kwl_displays_light_slide(&test_server, 40U, 1U);
	check(error == 0 && test_light_sets == 2U && test_light_set_to == 40U && test_applies == 1U && test_applied_light == 40U, "at the end: set and kept");
	(void)kwl_displays_briefs(&test_server, briefs, KWL_COMPOSE_DISPLAYS);
	check(test_reports != 0U, "the change is told, so the list is made again");

	/* While the lid holds the panel out, a set on the way waits for the opening. */
	reset();
	test_server.backlight_out = 1;
	test_server.backlight_state = KWL_BACKLIGHT_NONE;
	test_server.backlight_error = ENODEV;
	error = kwl_displays_light_slide(&test_server, 30U, 0U);
	check(error == ENODEV && test_light_sets == 0U, "no panel: the error");
	test_server.backlight_state = 0;
	error = kwl_displays_light_slide(&test_server, 30U, 0U);
	check(error == 0 && test_light_sets == 0U && test_server.backlight_saved == 30U, "held for the opening");
}

/* The scale. */
static void
case_scale(
	void)
{
	int error;

	reset();
	error = kwl_displays_choose_scale(&test_server, "pci:0:edp:1", 210U);
	check(error == 0 && strcmp(test_scale_key, "pci:0:edp:1") == 0 && test_scale_set_to == 210U, "the choice goes to the output's scale");
	test_scale_error = EBUSY;
	error = kwl_displays_choose_scale(&test_server, "pci:0:edp:1", 120U);
	check(error == EBUSY, "its failure comes back");
}

/* Runs the cases. */
int
main(
	void)
{
	case_briefs();
	case_light();
	case_scale();

	/* The outcome. */
	printf("status-display shell test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	printf("PASS\n");
	return 0;
}

#else

#include "userland/desktop/wayland/status-display.c"
#include "userland/desktop/wayland/status-draw.c"
#include "userland/desktop/wayland/status-rules.c"
#include "userland/desktop/wayland/text-wrap.c"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* The most drawing calls one case makes, and the most calls to the actions. */
#define TEST_DRAWN	128U
#define TEST_CALLS	16U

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
	float color[4];
	char text[192];
	unsigned icon;
};

/* The drawing calls of the case so far, and how many there were. */
static struct test_drawn test_drawn[TEST_DRAWN];
static unsigned test_draws;

/* What the page asked for, one word each with its value, in order. */
static char test_calls[TEST_CALLS][64];
static unsigned test_call_count;

/* The displays and the light the stubs give. */
static struct kwl_display_brief test_briefs[KWL_COMPOSE_DISPLAYS];
static size_t test_brief_count;
static unsigned test_light;
static int test_light_error;
static int test_scale_error;
static unsigned test_popup_slot;
static uint64_t test_now;

/* The timer the light's keeping armed, or NULL, and the time it is due. */
static struct kwl_timer *test_timer;
static uint64_t test_timer_at;

/* The compositor the page is drawn for, and a pane's list as the frame keeps it. */
static struct kwl_server test_server;
static struct kwl_status_list test_list;

/* The checks made and failed. */
static unsigned checks;
static unsigned failures;

/* Checks one thing. */
static void
check(
	int good,
	const char *name)
{
	checks++;
	if (!good)
		failures++;
	printf("%s: %s\n", good ? "ok" : "FAIL", name);
}

/* Keeps one call of the actions. */
static void
test_call(
	const char *word,
	const char *key,
	unsigned value)
{
	if (test_call_count >= TEST_CALLS)
		return;
	(void)snprintf(test_calls[test_call_count], sizeof(test_calls[0]), "%s %s%u", word, key, value);
	test_call_count++;
}

/* Keeps a drawing call. */
static struct test_drawn *
test_record(
	enum test_kind kind,
	const float *color)
{
	struct test_drawn *drawn;

	/* The last place takes what comes past the most. */
	if (test_draws >= TEST_DRAWN)
		test_draws = TEST_DRAWN - 1U;
	drawn = &test_drawn[test_draws++];
	memset(drawn, 0, sizeof(*drawn));
	drawn->kind = kind;
	memcpy(drawn->color, color, sizeof(drawn->color));
	return drawn;
}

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
	(void)radius;
	drawn = test_record(TEST_SOLID, color);
	drawn->x = x;
	drawn->y = y;
	drawn->width = width;
	drawn->height = height;
}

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
	(void)size;
	(void)limit;
	drawn = test_record(TEST_TEXT, color);
	drawn->x = (float)x;
	drawn->y = (float)baseline;
	(void)snprintf(drawn->text, sizeof(drawn->text), "%s", text);
}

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
	(void)size;
	(void)limit;
	drawn = test_record(TEST_CENTRED, color);
	drawn->x = (float)centre;
	drawn->y = (float)baseline;
	(void)snprintf(drawn->text, sizeof(drawn->text), "%s", text);
}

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
	(void)pixels;
	drawn = test_record(TEST_ICON, color);
	drawn->x = (float)x;
	drawn->y = (float)y;
	drawn->icon = icon;
}

int32_t
glass_glyph_advance(
	struct kwl_server *server,
	enum glass_size size,
	unsigned index)
{
	(void)server;
	(void)size;
	(void)index;
	return 10;
}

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
	(void)size;
	(void)index;
	drawn = test_record(TEST_GLYPH, color);
	drawn->x = (float)x;
	drawn->y = (float)baseline;
}

/* The accent's colour: the part it was asked for. */
void
kwl_accent_colour(
	const struct kwl_server *server,
	int dark_ground,
	unsigned part,
	float alpha,
	float *out)
{
	(void)server;
	(void)dark_ground;
	out[0] = 0.5f + 0.125f * (float)part;
	out[1] = 0.8125f;
	out[2] = 0.25f;
	out[3] = alpha;
}

unsigned
kwl_accent_as_is(
	struct kwl_server *server)
{
	unsigned previous;

	previous = server->keep_colours;
	server->keep_colours = 1U;
	return previous;
}

void
kwl_accent_done(
	struct kwl_server *server,
	unsigned previous)
{
	server->keep_colours = previous;
}

void
kwl_hover_probe(
	struct kwl_server *server,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	(void)server;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
}

const char *
kl_tr(
	const char *text)
{
	return text;
}

int
kl_tr_format(
	char *text,
	size_t size,
	const char *format,
	...)
{
	const char *place;
	const char *value;
	va_list list;

	va_start(list, format);
	value = va_arg(list, const char *);
	va_end(list);
	place = strstr(format, "{1}");
	(void)snprintf(text, size, "%.*s%s%s", (int)(place - format), format, value, place + 3);
	return 0;
}

unsigned
kwl_scale_percent(
	unsigned scale120)
{
	return (scale120 * 100U + 60U) / 120U;
}

size_t
kwl_displays_briefs(
	struct kwl_server *server,
	struct kwl_display_brief *briefs,
	size_t capacity)
{
	size_t count;

	(void)server;
	count = test_brief_count;
	if (count > capacity)
		count = capacity;
	memcpy(briefs, test_briefs, count * sizeof(briefs[0]));
	return count;
}

int
kwl_displays_light(
	struct kwl_server *server,
	unsigned *percent)
{
	(void)server;
	if (test_light_error != 0)
		return test_light_error;
	*percent = test_light;
	return 0;
}

/* The light asked for; the panel reports it only later, so the stub keeps its value. */
int
kwl_displays_light_slide(
	struct kwl_server *server,
	unsigned percent,
	unsigned final)
{
	(void)server;
	test_call(final != 0U ? "light-final" : "light-step", "", percent);
	return 0;
}

int
kwl_displays_choose_scale(
	struct kwl_server *server,
	const char *key,
	unsigned scale120)
{
	(void)server;
	test_call("scale", key, scale120);
	return test_scale_error;
}

unsigned
kwl_status_panel_open_output(
	void)
{
	return test_popup_slot;
}

void
kwl_status_panel_damage(
	struct kwl_server *server)
{
	(void)server;
}

void
kwl_status_panel_go(
	struct kwl_server *server,
	enum kwl_status_page page)
{
	(void)server;
	(void)page;
}

uint64_t
kwl_milliseconds(
	void)
{
	return test_now;
}

void
kwl_timer_init(
	struct kwl_timer *timer,
	const char *name,
	kwl_timer_fire_fn *fire)
{
	memset(timer, 0, sizeof(*timer));
	timer->name = name;
	timer->fire = fire;
}

void
kwl_timer_set(
	struct kwl_server *server,
	struct kwl_timer *timer,
	uint64_t at_ms)
{
	(void)server;
	test_timer = timer;
	test_timer_at = at_ms;
}

void
kwl_timer_disarm(
	struct kwl_timers *timers,
	struct kwl_timer *timer)
{
	(void)timers;
	if (test_timer == timer)
		test_timer = NULL;
}

/* Puts a display in the stubs' list: 150% now, with a number of the steps 100, 125, 150, 175 and on. */
static void
display_put(
	unsigned index,
	const char *key,
	const char *label,
	unsigned internal,
	unsigned steps)
{
	struct kwl_display_brief *brief;
	unsigned step;

	brief = &test_briefs[index];
	memset(brief, 0, sizeof(*brief));
	brief->key = key;
	(void)snprintf(brief->label, sizeof(brief->label), "%s", label);
	brief->internal = internal;
	brief->slot = index;
	brief->current = 180U;
	brief->scale = 150U;
	for (step = 0U; step < steps; step++)
		brief->offered[step] = 120U + 30U * step;
	brief->offered_count = steps;
}

/* The built-in panel with its light at 78%, five steps, the page newly opened on its output. */
static void
reset(
	void)
{
	memset(&test_server, 0, sizeof(test_server));
	display_put(0U, "pci:0:edp:1", "Built-in display", 1U, 5U);
	test_brief_count = 1U;
	test_light = 78U;
	test_light_error = 0;
	test_scale_error = 0;
	test_popup_slot = 0U;
	test_now = 1000U;
	test_timer = NULL;
	test_draws = 0U;
	test_call_count = 0U;
	memset(&display_view, 0, sizeof(display_view));
	memset(&display_keep_timer, 0, sizeof(display_keep_timer));
	kwl_status_display_page.opened(&test_server);
}

/* Lays a pane of the page out as the frame does: the left is 224 wide, the right's contents 308 (the popup 600). */
static void
lay(
	unsigned pane)
{
	test_list.count = 0U;
	test_list.height = 0;
	kwl_status_display_page.layout(&test_server, pane, pane == 0U ? 224 : 308, &test_list);
}

/* Draws a pane as the frame does, its contents' origin at 100, 200. */
static void
draw(
	unsigned pane)
{
	struct kwl_status_area area;

	area.x = 100;
	area.y = 200;
	area.width = pane == 0U ? 224 : 308;
	area.top = 200;
	area.height = 1000;
	test_draws = 0U;
	kwl_status_display_page.draw(&test_server, NULL, pane, &area, &test_list);
}

/* Tells whether item of the list is there with this name and place. */
static int
item_is(
	unsigned index,
	const char *name,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	const struct kwl_status_item *item;

	if (index >= test_list.count)
		return 0;
	item = &test_list.items[index];
	if (strcmp(item->name, name) != 0)
		return 0;
	if (item->rect.x != x || item->rect.y != y)
		return 0;
	if (item->rect.width != width || item->rect.height != height)
		return 0;
	return 1;
}

/* Finds the item of a name in the list, or NULL. */
static const struct kwl_status_item *
item_of(
	const char *name)
{
	unsigned index;

	for (index = 0U; index < test_list.count; index++) {
		if (strcmp(test_list.items[index].name, name) == 0)
			return &test_list.items[index];
	}

	return NULL;
}

/* Finds a text drawn at a place, or NULL. */
static const struct test_drawn *
text_at(
	const char *text,
	float x,
	float y)
{
	unsigned index;

	for (index = 0U; index < test_draws; index++) {
		if ((test_drawn[index].kind == TEST_TEXT || test_drawn[index].kind == TEST_CENTRED) &&
		    strcmp(test_drawn[index].text, text) == 0 &&
		    test_drawn[index].x == x && test_drawn[index].y == y)
			return &test_drawn[index];
	}

	return NULL;
}

/* Tells whether a text was drawn anywhere. */
static int
text_has(
	const char *text)
{
	unsigned index;

	for (index = 0U; index < test_draws; index++) {
		if (strcmp(test_drawn[index].text, text) == 0)
			return 1;
	}

	return 0;
}

/* Tells whether an icon was drawn at a place. */
static int
icon_at(
	unsigned icon,
	float x,
	float y)
{
	unsigned index;

	for (index = 0U; index < test_draws; index++) {
		if (test_drawn[index].kind == TEST_ICON && test_drawn[index].icon == icon &&
		    test_drawn[index].x == x && test_drawn[index].y == y)
			return 1;
	}

	return 0;
}

/* Tells whether exactly one glyph was drawn, within a row of a top. */
static int
glyph_in_row(
	float top)
{
	unsigned index;
	unsigned count;
	int inside;

	count = 0U;
	inside = 0;
	for (index = 0U; index < test_draws; index++) {
		if (test_drawn[index].kind != TEST_GLYPH)
			continue;
		count++;
		if (test_drawn[index].y > top && test_drawn[index].y < top + 36.0f)
			inside = 1;
	}

	return count == 1U && inside;
}

/* Finds a shape filled at a place, or NULL. */
static const struct test_drawn *
solid_at(
	float x,
	float y,
	float width,
	float height)
{
	unsigned index;

	for (index = 0U; index < test_draws; index++) {
		if (test_drawn[index].kind == TEST_SOLID &&
		    test_drawn[index].x == x && test_drawn[index].y == y &&
		    test_drawn[index].width == width && test_drawn[index].height == height)
			return &test_drawn[index];
	}

	return NULL;
}

/* Tells whether a drawn thing has a colour of the page's (ink, soft or warning). */
static int
coloured(
	const struct test_drawn *drawn,
	const float *colour)
{
	if (drawn == NULL)
		return 0;
	return memcmp(drawn->color, colour, sizeof(drawn->color)) == 0;
}

/* Tells whether a drawn thing is the accent's part (KWL_ACCENT_*) at an alpha. */
static int
accent(
	const struct test_drawn *drawn,
	unsigned part,
	float alpha)
{
	if (drawn == NULL)
		return 0;
	if (drawn->color[0] != 0.5f + 0.125f * (float)part)
		return 0;
	return drawn->color[3] > alpha - 0.001f && drawn->color[3] < alpha + 0.001f;
}

/* Presses the item of the list at an index. */
static void
press_at(
	unsigned index)
{
	test_call_count = 0U;
	if (index >= test_list.count)
		return;
	kwl_status_display_page.act(&test_server, &test_list.items[index], 10);
}

/* Presses the scale's step of a number of 120ths. */
static void
press_step(
	unsigned scale120)
{
	unsigned index;

	test_call_count = 0U;
	for (index = 0U; index < test_list.count; index++) {
		if (strcmp(test_list.items[index].name, "scale") == 0 && test_list.items[index].index == scale120) {
			kwl_status_display_page.act(&test_server, &test_list.items[index], 10);
			return;
		}
	}
}

/* Tells whether what the page asked for is this one call. */
static int
called(
	const char *first)
{
	if (first == NULL)
		return test_call_count == 0U;
	return test_call_count == 1U && strcmp(test_calls[0], first) == 0;
}

/* One built-in display with its light. */
static void
case_one(
	void)
{
	reset();
	check(strcmp(kwl_status_display_page.word, "display") == 0 && strcmp(kwl_status_display_page.settings, "display") == 0, "the word and the page of Settings");
	check(kwl_status_display_page.split == KWL_STATUS_SIDE && kwl_status_display_page.cards == 1U, "a side split with cards");
	check(strcmp(kwl_status_display_page.title(), "Display") == 0, "the title");

	/* The left: the heading's 28, then one row of 36. */
	lay(0U);
	check(test_list.count == 1U && item_is(0U, "display", 0, 28, 224, 36) && test_list.height == 64, "one row");
	draw(0U);
	check(text_has("Display") && text_has("Built-in display"), "the heading and the display's name");
	check(glyph_in_row(228.0f), "the display is the chosen one");

	/*
	 * The right: the light's track at 10, 40, 288 wide; the scale from 72,
	 * its steps 40 below at 112, four across ((308 - 20 + 8) / 72) and a fifth
	 * on a second row 42 below: 72 + 40 + 42 + 34 = 188.
	 */
	lay(1U);
	check(test_list.count == 6U, "the track and five steps");
	check(item_is(0U, "brightness", 10, 40, 288, 28), "the light's track");
	check(test_list.items[0].flags == (KWL_STATUS_ITEM_SLIDER | KWL_STATUS_ITEM_WHEEL), "a slider that takes the wheel");
	check(item_is(1U, "scale", 10, 112, 64, 34) && item_is(2U, "scale", 82, 112, 64, 34) && item_is(4U, "scale", 226, 112, 64, 34), "the first row of steps");
	check(item_is(5U, "scale", 10, 154, 64, 34), "the fifth on the next row");
	check(test_list.items[3].index == 180U && test_list.items[3].radius == 10, "a step names its 120ths, with its corner");
	check(test_list.height == 188, "188 high");

	/* Drawn at 100, 200. */
	draw(1U);
	check(icon_at(GLASS_ICON_SUN, 110.0f, 211.0f) && coloured(text_at("Brightness", 140.0f, 227.0f), kwl_status_ink), "the sun and the name");
	check(coloured(text_at("78%", 374.0f, 227.0f), kwl_status_soft), "the light at the right end");
	check(icon_at(GLASS_ICON_MONITOR, 110.0f, 281.0f) && text_at("Scale", 140.0f, 297.0f) != NULL, "the monitor and Scale");
	check(coloured(text_at("150%", 366.0f, 297.0f), kwl_status_soft), "the scale now at the right end");
	check(accent(solid_at(254.0f, 312.0f, 64.0f, 34.0f), KWL_ACCENT_FILL, 1.0f) && accent(text_at("150%", 286.0f, 334.0f), KWL_ACCENT_INK, 1.0f), "the step now: the fill and its ink");
	check(accent(solid_at(110.0f, 312.0f, 64.0f, 34.0f), KWL_ACCENT_FILL, 0.14f) && coloured(text_at("100%", 142.0f, 334.0f), kwl_status_ink), "another step: pale, with ink");
	check(text_at("200%", 142.0f, 376.0f) != NULL, "the fifth step on the next row");

	/* The one now under the pointer is not darkened; another is. */
	test_server.pointer_x = 120;
	test_server.pointer_y = 320;
	draw(1U);
	check(accent(solid_at(110.0f, 312.0f, 64.0f, 34.0f), KWL_ACCENT_FILL, 0.24f), "the step under the pointer");
}

/* Two displays: the other chosen, and gone again. */
static void
case_choose(
	void)
{
	reset();
	display_put(1U, "pci:0:hdmi:3", "HDMI 3", 0U, 3U);
	test_briefs[1].scale = 100U;
	test_briefs[1].current = 120U;
	test_brief_count = 2U;
	lay(0U);
	check(test_list.count == 2U && item_is(1U, "display", 0, 64, 224, 36) && test_list.height == 100, "two rows");

	/* The other one: no light there, so its words take two lines (56) and the steps start at 96. */
	press_at(1U);
	draw(0U);
	check(glyph_in_row(264.0f), "the other one is chosen");
	lay(1U);
	check(test_list.count == 3U && item_of("brightness") == NULL, "no light for an outside display");
	check(item_is(0U, "scale", 10, 96, 64, 34) && test_list.height == 130, "its steps under the words");
	draw(1U);
	check(coloured(text_at("The brightness of this display", 110.0f, 227.0f), kwl_status_soft) && text_at("cannot be changed here.", 110.0f, 249.0f) != NULL, "why not, wrapped");
	check(text_at("100%", 366.0f, 281.0f) != NULL, "its scale now");

	/* It goes: the page is of the popup's display again, and stays so when it comes back. */
	test_brief_count = 1U;
	lay(1U);
	check(item_of("brightness") != NULL, "gone: the built-in panel again");
	test_brief_count = 2U;
	lay(1U);
	check(item_of("brightness") != NULL, "back: still the built-in panel");

	/* Opened on the other output, the page is of the other display. */
	test_popup_slot = 1U;
	kwl_status_display_page.opened(&test_server);
	lay(1U);
	check(item_of("brightness") == NULL, "opened on the other output");

	/* No display at all. */
	test_brief_count = 0U;
	lay(0U);
	check(test_list.count == 0U && test_list.height == 28, "the heading alone");
	lay(1U);
	draw(1U);
	check(test_list.count == 0U && test_list.height == 0 && test_draws == 0U, "nothing at the right");
}

/* A built-in panel whose light cannot be set. */
static void
case_no_light(
	void)
{
	reset();
	test_light_error = ENOTSUP;
	lay(1U);
	check(test_list.count == 5U && item_is(0U, "scale", 10, 96, 64, 34) && test_list.height == 172, "the words instead of the track");
	draw(1U);
	check(text_at("The brightness of this display", 110.0f, 227.0f) != NULL && !text_has("Brightness"), "no light shown");
}

/* Every number of steps a display offers. */
static void
case_steps(
	void)
{
	unsigned steps;
	int32_t height;
	int good;

	/* Four a row: one row ends at 72 + 40 + 34 = 146, two at 188. */
	for (steps = 1U; steps <= KWL_SCALE_STEPS; steps++) {
		reset();
		display_put(0U, "pci:0:edp:1", "Built-in display", 1U, steps);
		lay(1U);
		height = steps <= 4U ? 146 : 188;
		good = test_list.count == 1U + steps && test_list.height == height;
		check(good, "the steps' count and height");
	}
}

/* Why the scale cannot be chosen. */
static void
case_why(
	void)
{
	static const struct {
		unsigned why;
		const char *first;
		int32_t height;
		const char *name;
	} cases[] = {
		{ KWL_SCALE_WHY_FIXED, "This display only supports 100%", 156, "a display at 100% only" },
		{ KWL_SCALE_WHY_ALONE, "Scale is controlled by the primary", 156, "mirroring" },
		{ KWL_SCALE_WHY_BUSY, "The scale cannot be changed while a", 156, "busy" },
		{ KWL_SCALE_WHY_ANCHOR, "This display is not currently shown.", 134, "shown nowhere" },
		{ KWL_SCALE_WHY_FIXED | KWL_SCALE_WHY_BUSY, "This display only supports 100%", 156, "fixed said before busy" },
		{ KWL_SCALE_WHY_ALONE | KWL_SCALE_WHY_BUSY, "Scale is controlled by the primary", 156, "mirroring said before busy" }
	};
	size_t index;
	int good;

	/* The reason's lines from 72 + 40, 22 each, and no steps. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		reset();
		test_briefs[0].why = cases[index].why;
		lay(1U);
		draw(1U);
		good = test_list.count == 1U && test_list.height == cases[index].height &&
		    coloured(text_at(cases[index].first, 110.0f, 328.0f), kwl_status_soft) && !text_has("100%");
		check(good, cases[index].name);
	}
}

/* Choosing a step, and a failure. */
static void
case_scale(
	void)
{
	reset();
	lay(1U);
	press_step(210U);
	check(called("scale pci:0:edp:1210"), "the step asked of the chosen display");
	check(test_server.dirty != 0U, "drawn again");

	/* A step no longer offered asks nothing. */
	test_briefs[0].offered_count = 3U;
	press_step(240U);
	check(called(NULL), "a step gone asks nothing");

	/* A failure is said above the steps, which move down 22. */
	reset();
	test_scale_error = EBUSY;
	lay(1U);
	press_step(120U);
	lay(1U);
	check(item_is(1U, "scale", 10, 134, 64, 34) && test_list.height == 210, "the steps move down");
	draw(1U);
	check(coloured(text_at("The scale could not be changed.", 110.0f, 328.0f), kwl_status_warning), "the failure said");

	/* Opened again, it is not said. */
	kwl_status_display_page.opened(&test_server);
	lay(1U);
	check(item_is(1U, "scale", 10, 112, 64, 34) && test_list.height == 188, "opened again without it");
}

/* A drag and the wheel over the light. */
static void
case_light(
	void)
{
	const struct kwl_status_item *item;

	reset();
	lay(1U);
	item = item_of("brightness");
	if (item == NULL) {
		check(0, "the light's track is there");
		return;
	}

	/* The ends of the knob's way, 14 and 288 - 14 = 274, are 0 and 100; only the end keeps it. */
	test_call_count = 0U;
	kwl_status_display_page.slide(&test_server, item, 14, 0U);
	check(called("light-step 0"), "a step of the drag");
	test_call_count = 0U;
	kwl_status_display_page.slide(&test_server, item, 274, 1U);
	check(called("light-final 100"), "the end keeps it");

	/* Shown as asked for a second, then as the panel's. */
	draw(1U);
	check(text_has("100%"), "the value asked for is shown");
	test_now = 2000U;
	draw(1U);
	check(text_has("78%"), "then the panel's");

	/* The wheel: 83 now, kept 400 ms later. */
	test_now = 5000U;
	test_call_count = 0U;
	kwl_status_display_page.wheel(&test_server, item, 1);
	check(called("light-step 83") && test_timer != NULL && test_timer_at == 5400U, "a wheel's step, kept later");
	test_call_count = 0U;
	if (test_timer != NULL)
		test_timer->fire(&test_server, test_timer);
	check(called("light-final 83"), "kept once the wheel stops");

	/* A drag takes the keeping from the wheel. */
	kwl_status_display_page.wheel(&test_server, item, 1);
	kwl_status_display_page.slide(&test_server, item, 14, 0U);
	check(test_timer == NULL, "a drag disarms the wheel's keeping");
}

/* Runs the cases. */
int
main(
	void)
{
	case_one();
	case_choose();
	case_no_light();
	case_steps();
	case_why();
	case_scale();
	case_light();

	/* The outcome. */
	printf("status-display host test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	printf("PASS\n");
	return 0;
}

#endif
