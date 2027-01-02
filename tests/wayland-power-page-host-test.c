/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the Power Mode page of the system indicator's popup
 * (userland/desktop/wayland/power-menu.c): the battery and its words at the
 * left, the modes at the right, what a press chooses and keeps, the
 * strategy read when the page comes, and a machine whose mode cannot be
 * changed.  The popup's frame is the real one; the backend's power, the
 * glass and the rest of the desktop are stubs.  The preferences are written
 * under the test's own HOME.
 *
 * The expected places are worked out by hand from the measures of the popup
 * (the comments show the arithmetic), not taken from what the code prints.
 * The stub text is eight units a byte wide, and the accent's stub writes the
 * part it was asked for into the colour.
 *
 * The output is 1920x1080, the bar 44 high and the status pill ends at 1900,
 * so the popup is 600x292 at 1300,50; the panes' contents are 224 wide at
 * 1322,118 and 308 wide at 1570,118, both 202 high.
 */

#include "userland/desktop/wayland/power-menu.c"
#include "userland/desktop/wayland/compose.h"
#include "userland/desktop/wayland/notify-view.h"
#include "userland/desktop/wayland/record.h"
#include "userland/desktop/wayland/status-frame.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The most drawing calls one case keeps. */
#define TEST_DRAWN	256U

/* A text drawn: its words, place and colour. */
struct test_text {
	char words[200];
	int32_t x;
	int32_t baseline;
	int32_t limit;
	unsigned size;
	float colour[4];
};

/* An icon drawn: which, its place, side and colour. */
struct test_icon {
	unsigned icon;
	int32_t x;
	int32_t y;
	unsigned pixels;
	float colour[4];
};

/* A solid drawn: its place, size and colour. */
struct test_solid {
	float x;
	float y;
	float width;
	float height;
	float colour[4];
};

/* What was drawn since the last draw began. */
static struct test_text test_texts[TEST_DRAWN];
static unsigned test_text_count;
static struct test_icon test_icons[TEST_DRAWN];
static unsigned test_icon_count;
static struct test_solid test_solids[TEST_DRAWN];
static unsigned test_solid_count;

/* The battery's picture as last drawn, and how many times. */
static int32_t stub_battery_x;
static int32_t stub_battery_middle;
static int stub_battery_percent;
static unsigned stub_battery_plugged;
static unsigned stub_batteries;

/* The backend's power: the strategy in force, what was set, and whether it has one. */
static unsigned stub_strategy = KL_BACKEND_POWER_STRATEGY_BALANCED;
static unsigned stub_generation = 1U;
static unsigned stub_gets;
static unsigned stub_sets;
static unsigned stub_set_last;
static int stub_unsupported;
static unsigned stub_damages;

/* The time. */
static uint64_t stub_now = 5000U;
static struct kwl_timer *stub_timers[8];
static unsigned stub_timer_count;

/* The gpu's record the frame cuts in, and the server. */
static struct kwl_compose stub_compose;
static struct kwl_notify_model stub_model;
static struct kwl_server server;

/* The log the frame and the page write, and the checks' own output. */
static int test_output = -1;
static FILE *test_log;
static unsigned test_failures;

static void check(int good, const char *what);

/* The words are as the source has them. */
const char *kl_tr(const char *msgid) { return msgid; }
const char *kl_trc(const char *context, const char *msgid) { (void)context; return msgid; }
const char *kl_trn(const char *singular, const char *plural, unsigned long count) { return count == 1UL ? singular : plural; }

/* Fills the one place a text has. */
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

	/* The first value goes where {1} is. */
	va_start(list, format);
	value = va_arg(list, const char *);
	va_end(list);
	place = strstr(format, "{1}");
	if (place == NULL) {
		(void)snprintf(text, size, "%s", format);
		return 0;
	}
	(void)snprintf(text, size, "%.*s%s%s", (int)(place - format), format, value, place + 3);
	return 0;
}

/* The glass: widths of eight a byte, and what is drawn is kept. */
int32_t glass_text_width(struct kwl_server *s, enum glass_size size, const char *text) { (void)s; (void)size; return 8 * (int32_t)strlen(text); }
int32_t glass_glyph_advance(struct kwl_server *s, enum glass_size size, unsigned index) { (void)s; (void)size; (void)index; return 8; }
void glass_draw_glyph(struct kwl_server *s, struct kwl_list *c, enum glass_size size, unsigned index, int32_t x, int32_t y, const float *color) { (void)s; (void)c; (void)size; (void)index; (void)x; (void)y; (void)color; }

void
glass_draw_text(
	struct kwl_server *s,
	struct kwl_list *c,
	enum glass_size size,
	int32_t x,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	struct test_text *drawn;

	(void)s;
	(void)c;
	if (test_text_count >= TEST_DRAWN)
		return;
	drawn = &test_texts[test_text_count++];
	(void)snprintf(drawn->words, sizeof(drawn->words), "%s", text);
	drawn->x = x;
	drawn->baseline = baseline;
	drawn->limit = limit;
	drawn->size = (unsigned)size;
	memcpy(drawn->colour, color, sizeof(drawn->colour));
}

void
glass_draw_text_centred(
	struct kwl_server *s,
	struct kwl_list *c,
	enum glass_size size,
	int32_t centre,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	glass_draw_text(s, c, size, centre, baseline, text, limit, color);
}

void
glass_draw_icon(
	struct kwl_server *s,
	struct kwl_list *c,
	unsigned icon,
	int32_t x,
	int32_t y,
	unsigned pixels,
	const float *color)
{
	struct test_icon *drawn;

	(void)s;
	(void)c;
	if (test_icon_count >= TEST_DRAWN)
		return;
	drawn = &test_icons[test_icon_count++];
	drawn->icon = icon;
	drawn->x = x;
	drawn->y = y;
	drawn->pixels = pixels;
	memcpy(drawn->colour, color, sizeof(drawn->colour));
}

void
glass_draw_solid(
	struct kwl_server *s,
	struct kwl_list *c,
	float x,
	float y,
	float width,
	float height,
	float radius,
	const float *color)
{
	struct test_solid *drawn;

	(void)s;
	(void)c;
	(void)radius;
	if (test_solid_count >= TEST_DRAWN)
		return;
	drawn = &test_solids[test_solid_count++];
	drawn->x = x;
	drawn->y = y;
	drawn->width = width;
	drawn->height = height;
	memcpy(drawn->colour, color, sizeof(drawn->colour));
}

void
glass_draw_battery(
	struct kwl_server *s,
	struct kwl_list *c,
	int32_t x,
	int32_t middle,
	int percent,
	unsigned plugged,
	const float *ink)
{
	(void)s;
	(void)c;
	(void)ink;
	stub_battery_x = x;
	stub_battery_middle = middle;
	stub_battery_percent = percent;
	stub_battery_plugged = plugged;
	stub_batteries++;
}
void glass_shape_init(struct glass_shape *shape, float x, float y, float width, float height) { memset(shape, 0, sizeof(*shape)); shape->quad[0] = x; shape->quad[1] = y; shape->quad[2] = width; shape->quad[3] = height; }
void glass_shape_draw(struct kwl_server *s, struct kwl_list *c, const struct glass_shape *shape) { (void)s; (void)c; (void)shape; }
void kwl_batch_flush(struct kwl_server *s, struct kwl_list *c) { (void)s; (void)c; }
int32_t kwl_compose_pass_pixel(const struct kwl_server *s, int32_t plane) { (void)s; return plane; }
void kwl_list_set_scissor(struct kwl_list *list, uint32_t first, uint32_t count, const VkRect2D *scissors) { (void)list; (void)first; (void)count; (void)scissors; }
void kwl_accent_colour(const struct kwl_server *s, int dark, unsigned part, float alpha, float *out) { (void)s; (void)dark; out[0] = (float)part; out[1] = 0.0f; out[2] = 0.0f; out[3] = alpha; }
unsigned kwl_accent_as_is(struct kwl_server *s) { (void)s; return 0U; }
void kwl_accent_done(struct kwl_server *s, unsigned previous) { (void)s; (void)previous; }
void kwl_hover_probe(struct kwl_server *s, int32_t x, int32_t y, int32_t w, int32_t h) { (void)s; (void)x; (void)y; (void)w; (void)h; }
/* As the bar's: plugged in on AC or while charging. */
unsigned kwl_shell_battery_plugged(const struct kwl_server *s) { return s->power.source == KL_BACKEND_POWER_SOURCE_AC || s->power.charging != 0U ? 1U : 0U; }

/* The timers, kept by their names. */
void
kwl_timer_init(
	struct kwl_timer *timer,
	const char *name,
	kwl_timer_fire_fn *fire)
{
	memset(timer, 0, sizeof(*timer));
	timer->name = name;
	timer->fire = fire;
	timer->due_ms = UINT64_MAX;
	if (stub_timer_count < 8U)
		stub_timers[stub_timer_count++] = timer;
}

void
kwl_timer_set(
	struct kwl_server *s,
	struct kwl_timer *timer,
	uint64_t at_ms)
{
	(void)s;
	timer->due_ms = at_ms;
}

uint64_t kwl_milliseconds(void) { return stub_now; }

/* The outputs, Alt, damage and the overlay. */
int kwl_output_rect(struct kwl_server *s, unsigned slot, struct kwl_plane_rect *rect) { (void)s; (void)slot; rect->x = 0; rect->y = 0; rect->width = 1920U; rect->height = 1080U; return 1; }
int kwl_input_alt_held(const struct kwl_server *s) { (void)s; return 0; }
void kwl_damage_rect(struct kwl_server *s, int32_t left, int32_t top, int32_t right, int32_t bottom) { (void)s; (void)left; (void)top; (void)right; (void)bottom; stub_damages++; }
void kwl_overlay_box_add_shadowed(struct kwl_overlay_box *box, int32_t x, int32_t y, uint32_t width, uint32_t height, int32_t drop, int32_t margin) { (void)box; (void)x; (void)y; (void)width; (void)height; (void)drop; (void)margin; }
int kwl_spawn(struct kwl_server *s, const char *command, kwl_spawn_fn *then, void *context) { (void)s; (void)command; (void)then; (void)context; return 0; }
void kwl_glass_raise(struct kwl_server *s, struct kwl_object *surface) { (void)s; (void)surface; }


/* The backend's power, run as the job asks it (the stub runs a job at once). */
int
kl_backend_power_strategy_get(
	unsigned *strategy,
	uint32_t *generation)
{
	stub_gets++;
	if (stub_unsupported)
		return ENOTSUP;
	*strategy = stub_strategy;
	*generation = stub_generation;
	return 0;
}

int
kl_backend_power_strategy_set(
	unsigned strategy,
	uint32_t *generation)
{
	stub_sets++;
	stub_set_last = strategy;
	if (stub_unsupported)
		return ENOTSUP;
	stub_strategy = strategy;
	stub_generation++;
	*generation = stub_generation;
	return 0;
}

int
kwl_io_device_submit(
	struct kwl_server *s,
	struct kwl_lane_job *job,
	const struct kwl_lane_ops *ops,
	uint64_t cancel_key)
{
	(void)s;
	(void)job;
	(void)ops;
	(void)cancel_key;
	return EAGAIN;
}

/* The other popups and what the top pages read. */
void kwl_network_panel_state(unsigned *usable, unsigned *on, char *text, size_t size) { *usable = 0U; *on = 0U; (void)snprintf(text, size, "%s", ""); }
void kwl_network_tile_words(char *text, size_t size) { (void)snprintf(text, size, "%s", ""); }
int kwl_network_is_open(void) { return 0; }
void kwl_network_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; }
unsigned kwl_network_open_output(void) { return KWL_PLANE_SLOTS; }
int kwl_bluetooth_is_open(void) { return 0; }
void kwl_bluetooth_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; }
unsigned kwl_bluetooth_open_output(void) { return KWL_PLANE_SLOTS; }
int kwl_bluetooth_bar_width(void) { return 0; }
void kwl_bluetooth_panel_state(unsigned *usable, unsigned *on, char *text, size_t size) { *usable = 0U; *on = 0U; (void)snprintf(text, size, "Off"); }
int kwl_cloud_is_open(void) { return 0; }
unsigned kwl_cloud_open_output(void) { return KWL_PLANE_SLOTS; }
void kwl_cloud_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; }
int kwl_online_bar_width(struct kwl_server *s) { (void)s; return 0; }
void kwl_online_bar_panel_brief(char *text, size_t size) { (void)snprintf(text, size, "%s", ""); }
int kwl_volume_is_open(void) { return 0; }
void kwl_volume_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; }
unsigned kwl_volume_open_output(void) { return KWL_PLANE_SLOTS; }
void kwl_volume_panel_state(unsigned *value, unsigned *muted, int *sound) { *value = 50U; *muted = 0U; *sound = 1; }
int kwl_volume_output_name(char *text, size_t size) { (void)snprintf(text, size, "Speaker"); return 0; }
int32_t kwl_ime_indicator_width(struct kwl_server *s) { (void)s; return 0; }
unsigned kwl_record_phase(void) { return KWL_RECORD_IDLE; }
int kwl_record_panel_is_open(void) { return 0; }
unsigned kwl_record_panel_open_output(void) { return KWL_PLANE_SLOTS; }
void kwl_record_panel_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; }
unsigned kwl_recording_bar_state(void) { return 0U; }
void kwl_notify_log_show(struct kwl_server *s) { (void)s; }
size_t kwl_notify_log_length(void) { return 0U; }
int kwl_notify_log_showing(void) { return 0; }
void kwl_notify_log_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; }
struct kwl_notify_model *kwl_notify_model(void) { return &stub_model; }
size_t kwl_notify_log(const struct kwl_notify_model *model, const struct kwl_notification **log, size_t capacity) { (void)model; (void)log; (void)capacity; return 0U; }
void kwl_arrange_menu_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; }
unsigned kwl_arrange_menu_open_output(void) { return KWL_PLANE_SLOTS; }

/* Checks one thing, said on the test's own output. */
static void
check(
	int good,
	const char *what)
{
	if (!good)
		test_failures++;
	(void)dprintf(test_output, "%s: %s\n", good ? "ok" : "FAIL", what);
}

/* Reads the log written since a mark into a static buffer. */
static const char *
log_since(
	long mark)
{
	static char text[65536];
	size_t got;

	(void)fflush(stdout);
	(void)fseek(test_log, mark, SEEK_SET);
	got = fread(text, 1U, sizeof(text) - 1U, test_log);
	text[got] = '\0';
	(void)fseek(test_log, 0L, SEEK_END);
	return text;
}

/* Marks the log's end. */
static long
log_mark(void)
{
	(void)fflush(stdout);
	(void)fseek(test_log, 0L, SEEK_END);
	return ftell(test_log);
}

/* Tells whether the log since a mark has a piece of text. */
static int
logged(
	long mark,
	const char *piece)
{
	return strstr(log_since(mark), piece) != NULL;
}

/* Finds the text with these words, or NULL. */
static const struct test_text *
text_of(
	const char *words)
{
	unsigned index;

	for (index = 0U; index < test_text_count; index++) {
		if (strcmp(test_texts[index].words, words) == 0)
			return &test_texts[index];
	}
	return NULL;
}

/* Tells whether a text is drawn with these words, place, and colour. */
static int
text_at(
	const char *words,
	int32_t x,
	int32_t baseline,
	const float *colour)
{
	const struct test_text *drawn;

	drawn = text_of(words);
	if (drawn == NULL || drawn->x != x || drawn->baseline != baseline)
		return 0;
	if (colour != NULL && memcmp(drawn->colour, colour, sizeof(drawn->colour)) != 0)
		return 0;
	return 1;
}

/* Finds an item of a list by its name and number, or NULL. */
static const struct kwl_status_item *
item_of(
	const struct kwl_status_list *list,
	const char *name,
	unsigned index)
{
	unsigned at;

	for (at = 0U; at < list->count; at++) {
		if (strcmp(list->items[at].name, name) == 0 && list->items[at].index == index)
			return &list->items[at];
	}
	return NULL;
}

/* Tells whether an item stands where it should. */
static int
item_is(
	const struct kwl_status_item *item,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	if (item == NULL)
		return 0;
	return item->rect.x == x && item->rect.y == y && item->rect.width == width && item->rect.height == height;
}


/* Lays out one pane of the page at its width. */
static void
layout(
	unsigned pane,
	struct kwl_status_list *list)
{
	int32_t width;

	width = 224;
	if (pane == 1U)
		width = 308;
	list->count = 0U;
	list->height = 0;
	kwl_status_power_page.layout(&server, pane, width, list);
}

/* Draws one pane of the page at its contents' place, keeping what is drawn. */
static void
draw(
	unsigned pane)
{
	static struct kwl_status_list list;
	struct kwl_status_area area;
	struct kwl_list command;

	layout(pane, &list);
	memset(&command, 0, sizeof(command));
	area.x = 1322;
	area.width = 224;
	if (pane == 1U) {
		area.x = 1570;
		area.width = 308;
	}
	area.y = 118;
	area.top = 118;
	area.height = 202;
	test_text_count = 0U;
	test_icon_count = 0U;
	test_solid_count = 0U;
	stub_batteries = 0U;
	kwl_status_power_page.draw(&server, &command, pane, &area, &list);
}

/* Takes a press on the place of a mode. */
static void
choose(
	unsigned strategy)
{
	static struct kwl_status_list list;
	const struct kwl_status_item *item;
	struct kwl_status_item copy;

	layout(1U, &list);
	item = item_of(&list, "mode", strategy);
	if (item == NULL)
		return;
	copy = *item;
	kwl_status_power_page.act(&server, &copy, 1);
}

/* Closes everything and opens the popup on the page. */
static void
reopen(void)
{
	kwl_bar_popups_dismiss(&server, KWL_BAR_POPUP_NONE, "test");
	server.pointer_output = KWL_PLANE_ANCHOR;
	kwl_status_panel_open_page(&server, KWL_PLANE_ANCHOR, KWL_STATUS_POWER, "test");
}

/* The page before it shows: layout and drawing read no file and ask nothing. */
static void
test_quiet(void)
{
	static struct kwl_status_list list;

	layout(0U, &list);
	layout(1U, &list);
	draw(0U);
	draw(1U);
	check(power_view.loaded == 0 && stub_gets == 0U && stub_sets == 0U, "layout and drawing read nothing");
}

/* The left pane: the battery, the charge and the state. */
static void
test_left(void)
{
	static struct kwl_status_list list;
	const struct test_text *drawn;

	server.power.percent = 82;
	server.power.charging = 0U;
	server.power.source = KL_BACKEND_POWER_SOURCE_BATTERY;
	layout(0U, &list);
	check(list.count == 0U && list.height == 100, "left: no place, 100 high");

	/* The picture's middle 24 down, the charge's baseline at 66 and the state's at 90, 10 in. */
	draw(0U);
	check(stub_batteries == 1U && stub_battery_x == 1332 && stub_battery_middle == 118 + 24 && stub_battery_percent == 82 && stub_battery_plugged == 0U, "left: the battery");
	drawn = text_of("82%");
	check(drawn != NULL && drawn->size == (unsigned)SIZE_TITLE && drawn->x == 1332 && drawn->baseline == 118 + 66, "left: the charge as a title");
	check(text_at("On battery", 1332, 118 + 90, kwl_status_soft), "left: on battery");

	/* Plugged in, then charging. */
	server.power.source = KL_BACKEND_POWER_SOURCE_AC;
	draw(0U);
	check(text_of("Plugged in") != NULL && stub_battery_plugged == 1U, "left: plugged in");
	server.power.charging = 1U;
	draw(0U);
	check(text_of("Charging") != NULL && text_of("Plugged in") == NULL, "left: charging");

	/* A source not known is not called AC. */
	server.power.charging = 0U;
	server.power.source = KL_BACKEND_POWER_SOURCE_UNKNOWN;
	draw(0U);
	check(text_of("On battery") != NULL && text_of("Plugged in") == NULL, "left: unknown with a battery is on battery");

	/* Without a battery: "Plugged in" alone on AC, nothing otherwise. */
	server.power.percent = -1;
	server.power.source = KL_BACKEND_POWER_SOURCE_AC;
	draw(0U);
	check(stub_batteries == 0U && test_text_count == 1U && text_at("Plugged in", 1332, 118 + 23, kwl_status_soft), "no battery: plugged in alone");
	server.power.source = KL_BACKEND_POWER_SOURCE_UNKNOWN;
	draw(0U);
	check(stub_batteries == 0U && test_text_count == 0U, "no battery, unknown: nothing");
	server.power.percent = 82;
	server.power.source = KL_BACKEND_POWER_SOURCE_AC;
}

/* The modes, the choice and what it keeps. */
static void
test_modes(void)
{
	static struct kwl_status_list list;
	const struct test_text *drawn;
	char path[512];
	char conf[128];
	size_t got;
	FILE *file;

	check(strcmp(kwl_status_power_page.word, "power") == 0 && strcmp(kwl_status_power_page.settings, "power") == 0, "its word and Settings' page");
	check(kwl_status_power_page.split == KWL_STATUS_SIDE && kwl_status_power_page.cards == 1U, "a narrow left pane and the rest");
	check(strcmp(kwl_status_power_page.title(), "Power Mode") == 0 && kwl_status_power_page.head == NULL, "its title, and no head control");

	/* The page comes: the strategy is read once. */
	stub_strategy = KL_BACKEND_POWER_STRATEGY_BALANCED;
	stub_gets = 0U;
	reopen();
	check(kwl_status_panel_showing(KWL_STATUS_POWER) && kwl_status_panel_has(KWL_STATUS_POWER) && stub_gets == 1U && stub_sets == 0U, "opening reads the strategy once");

	/* A heading of 28 and three rows of 36: 136 high. */
	layout(1U, &list);
	check(list.count == 3U && list.height == 136, "right: three places in 136");
	check(item_is(item_of(&list, "mode", KL_BACKEND_POWER_STRATEGY_POWERSAVE), 0, 28, 308, 36), "right: power saving");
	check(item_is(item_of(&list, "mode", KL_BACKEND_POWER_STRATEGY_BALANCED), 0, 64, 308, 36), "right: balanced");
	check(item_is(item_of(&list, "mode", KL_BACKEND_POWER_STRATEGY_PERFORMANCE), 0, 100, 308, 36), "right: performance");

	/* A row without an icon starts its name 12 in, on the baseline 18 + 5. */
	draw(1U);
	check(text_at("Power Mode", 1580, 118 + 19, kwl_status_soft), "right: the heading");
	check(text_at("Power Saving", 1582, 118 + 28 + 23, NULL) && text_at("Balanced", 1582, 118 + 64 + 23, NULL) && text_at("Performance", 1582, 118 + 100 + 23, NULL), "right: the three names");
	check(test_icon_count == 0U, "right: no icons");
	check(power_view.current_strategy == KL_BACKEND_POWER_STRATEGY_BALANCED, "balanced is in force");

	/* On AC a choice is kept for AC, set, and saved; the popup stays open. */
	server.power.source = KL_BACKEND_POWER_SOURCE_AC;
	choose(KL_BACKEND_POWER_STRATEGY_PERFORMANCE);
	check(stub_sets == 1U && stub_set_last == KL_BACKEND_POWER_STRATEGY_PERFORMANCE, "AC: the choice is set");
	check(power_view.ac_strategy == KL_BACKEND_POWER_STRATEGY_PERFORMANCE && power_view.battery_strategy == KL_BACKEND_POWER_STRATEGY_BALANCED, "AC: kept for AC alone");
	check(power_view.current_strategy == KL_BACKEND_POWER_STRATEGY_PERFORMANCE && kwl_status_panel_showing(KWL_STATUS_POWER), "the popup stays open");
	(void)snprintf(path, sizeof(path), "%s/.config/keiland/power.conf", getenv("HOME"));
	file = fopen(path, "r");
	got = 0U;
	if (file != NULL) {
		got = fread(conf, 1U, sizeof(conf) - 1U, file);
		(void)fclose(file);
	}
	conf[got] = '\0';
	check(strcmp(conf, "ac=performance\nbattery=balanced\n") == 0, "the preference is saved");

	/* On battery, kept for the battery. */
	server.power.source = KL_BACKEND_POWER_SOURCE_BATTERY;
	choose(KL_BACKEND_POWER_STRATEGY_POWERSAVE);
	check(stub_sets == 2U && power_view.battery_strategy == KL_BACKEND_POWER_STRATEGY_POWERSAVE && power_view.ac_strategy == KL_BACKEND_POWER_STRATEGY_PERFORMANCE, "battery: kept for the battery alone");

	/* The chosen row's ground and check follow. */
	draw(1U);
	drawn = text_of("Power Saving");
	check(drawn != NULL && test_solid_count >= 1U && test_solids[0].y == (float)(118 + 28 + 2), "the chosen row's ground is on power saving");
}

/* A press through the popup reaches a mode, and the log names the place "mode". */
static void
test_press(void)
{
	long mark;

	mark = log_mark();
	reopen();
	stub_sets = 0U;
	/* The third row of the right pane: 1570 on, 118 + 100 to 118 + 136. */
	server.pointer_x = 1600;
	server.pointer_y = 118 + 118;
	(void)kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 1U);
	(void)kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 0U);
	check(stub_sets == 1U && stub_set_last == KL_BACKEND_POWER_STRATEGY_PERFORMANCE, "a press through the popup chooses the mode");
	check(logged(mark, "KWL STATUS item name=mode x=1570 y=146 width=308 height=36") && logged(mark, "KWL STATUS act name=mode\n"), "the log names mode");
}

/* A machine whose mode cannot be changed. */
static void
test_unsupported(void)
{
	static struct kwl_status_list list;

	stub_unsupported = 1;
	reopen();
	check(power_view.unsupported == 1, "unsupported is learned on opening");

	/* One line of 22, no heading and no place. */
	layout(1U, &list);
	check(list.count == 0U && list.height == 22, "right: no place");
	draw(1U);
	check(test_text_count == 1U && text_at("This mode cannot be changed.", 1580, 118 + 16, kwl_status_soft), "right: the words alone");
	stub_unsupported = 0;
}

int
main(
	int argc,
	char **argv)
{
	if (argc < 2)
		return 2;

	/* The log goes to a file, the checks to the terminal. */
	test_output = dup(1);
	if (freopen(argv[1], "w", stdout) == NULL)
		return 2;
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	test_log = fopen(argv[1], "r");
	if (test_log == NULL)
		return 2;

	memset(&server, 0, sizeof(server));
	stub_compose.scissor_now.extent.width = 1920U;
	stub_compose.scissor_now.extent.height = 1080U;
	server.compose = &stub_compose;
	server.power.percent = 82;
	server.power.source = KL_BACKEND_POWER_SOURCE_AC;
	server.glass = 1U;
	kwl_status_panel_place(&server, KWL_PLANE_ANCHOR, 1700, 0, 120, 1900);

	test_quiet();
	test_left();
	test_modes();
	test_press();
	test_unsupported();

	if (test_failures != 0U) {
		(void)dprintf(test_output, "power-page-host-test: %u FAIL\n", test_failures);
		return 1;
	}
	(void)dprintf(test_output, "PASS\n");
	return 0;
}
