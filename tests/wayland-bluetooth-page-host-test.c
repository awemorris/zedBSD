/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the Bluetooth page of the system indicator's popup
 * (userland/desktop/wayland/bluetooth-bar.c): what stands on each side for
 * the devices and the state, what a press asks of the service and what the
 * row says while it waits, the failures, the watching of the state, and
 * that its lines in the log name no device or address.  The popup's frame
 * is the real one; the service, the glass and the rest of the desktop are
 * stubs.
 *
 * The expected places are worked out by hand from the measures of the popup
 * (the comments show the arithmetic), not taken from what the code prints.
 * The stub text is eight units a byte wide, and the accent's stub writes the
 * part it was asked for into the colour.
 *
 * The output is 1920x1080, the bar 44 high and the status pill ends at 1900,
 * so the popup is 600x292 at 1300,50; the two panes are halves, their
 * contents 266 wide at 1322,118 and at 1612,118, both 202 high.
 */

#include "userland/desktop/wayland/bluetooth-bar.c"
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

/* The service: its state and devices, what it was asked, what it answers, and its watching. */
static struct kl_backend_bluetooth_state stub_state;
static struct kl_backend_bluetooth_device stub_devices[KL_BACKEND_BT_DEVICES_MAX];
static size_t stub_device_count;
static unsigned stub_requests;
static unsigned stub_request_last;
static char stub_request_address[KL_BACKEND_BT_ADDRESS_MAX];
static unsigned stub_request_type;
static int stub_request_error;
static unsigned stub_answered;
static int stub_answer_error;
static unsigned stub_watch_calls;
static unsigned stub_watching;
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

void glass_draw_battery(struct kwl_server *s, struct kwl_list *c, int32_t x, int32_t middle, int percent, unsigned plugged, const float *ink) { (void)s; (void)c; (void)x; (void)middle; (void)percent; (void)plugged; (void)ink; }
void glass_shape_init(struct glass_shape *shape, float x, float y, float width, float height) { memset(shape, 0, sizeof(*shape)); shape->quad[0] = x; shape->quad[1] = y; shape->quad[2] = width; shape->quad[3] = height; }
void glass_shape_draw(struct kwl_server *s, struct kwl_list *c, const struct glass_shape *shape) { (void)s; (void)c; (void)shape; }
void kwl_batch_flush(struct kwl_server *s, struct kwl_list *c) { (void)s; (void)c; }
int32_t kwl_compose_pass_pixel(const struct kwl_server *s, int32_t plane) { (void)s; return plane; }
void kwl_list_set_scissor(struct kwl_list *list, uint32_t first, uint32_t count, const VkRect2D *scissors) { (void)list; (void)first; (void)count; (void)scissors; }
void kwl_accent_colour(const struct kwl_server *s, int dark, unsigned part, float alpha, float *out) { (void)s; (void)dark; out[0] = (float)part; out[1] = 0.0f; out[2] = 0.0f; out[3] = alpha; }
unsigned kwl_accent_as_is(struct kwl_server *s) { (void)s; return 0U; }
void kwl_accent_done(struct kwl_server *s, unsigned previous) { (void)s; (void)previous; }
void kwl_hover_probe(struct kwl_server *s, int32_t x, int32_t y, int32_t w, int32_t h) { (void)s; (void)x; (void)y; (void)w; (void)h; }
unsigned kwl_shell_battery_plugged(const struct kwl_server *s) { (void)s; return 0U; }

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


/* The service. */
size_t
kwl_bluetooth_view(
	struct kl_backend_bluetooth_state *state,
	struct kl_backend_bluetooth_device *devices,
	size_t capacity)
{
	size_t count;

	*state = stub_state;
	count = stub_device_count;
	if (count > capacity)
		count = capacity;
	memcpy(devices, stub_devices, count * sizeof(devices[0]));
	return stub_device_count;
}

void kwl_bluetooth_bar_watch(unsigned on) { stub_watch_calls++; stub_watching = on; }

int
kwl_bluetooth_bar_request(
	unsigned request,
	const char *address,
	unsigned type)
{
	stub_requests++;
	stub_request_last = request;
	(void)snprintf(stub_request_address, sizeof(stub_request_address), "%s", address == NULL ? "" : address);
	stub_request_type = type;
	return stub_request_error;
}

int
kwl_bluetooth_bar_answer(
	int *error)
{
	if (!stub_answered)
		return 0;
	stub_answered = 0U;
	*error = stub_answer_error;
	return 1;
}

/* The other popups and what the top pages read. */
void kwl_network_panel_state(unsigned *usable, unsigned *on, char *text, size_t size) { *usable = 0U; *on = 0U; (void)snprintf(text, size, "%s", ""); }
void kwl_network_tile_words(char *text, size_t size) { (void)snprintf(text, size, "%s", ""); }
int kwl_network_is_open(void) { return 0; }
void kwl_network_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; }
unsigned kwl_network_open_output(void) { return KWL_PLANE_SLOTS; }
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
const char *kwl_power_menu_strategy_label(void) { return "Balanced"; }

/* The display's parts of the popup (status-display.c) are not part of this check: no page, no tile and no light box. */
const struct kwl_status_page_ops kwl_status_display_page;
unsigned kwl_status_display_words(struct kwl_server *s, char *label, size_t label_size, char *words, size_t words_size) { (void)s; (void)label; (void)label_size; (void)words; (void)words_size; return 0U; }
int32_t kwl_status_display_boxes(struct kwl_server *s, int32_t width, int32_t top, struct kwl_status_rect *light) { (void)s; memset(light, 0, sizeof(*light)); light->y = top; light->height = KWL_STATUS_SLIDER_HEIGHT; return width; }
void kwl_status_display_light_layout(struct kwl_status_list *list, const struct kwl_status_rect *light) { (void)list; (void)light; }
void kwl_status_display_light_draw(struct kwl_server *s, struct kwl_list *command, const struct kwl_status_area *area, const struct kwl_status_rect *light) { (void)s; (void)command; (void)area; (void)light; }
void kwl_status_display_light_act(struct kwl_server *s, const struct kwl_status_item *item) { (void)s; (void)item; }
void kwl_status_display_light_slide(struct kwl_server *s, const struct kwl_status_item *item, int32_t x, unsigned final) { (void)s; (void)item; (void)x; (void)final; }
void kwl_status_display_light_wheel(struct kwl_server *s, const struct kwl_status_item *item, int32_t steps) { (void)s; (void)item; (void)steps; }
int kwl_power_menu_is_open(void) { return 0; }
unsigned kwl_power_menu_open_output(void) { return KWL_PLANE_SLOTS; }
void kwl_power_menu_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; }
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

/* Finds an icon drawn at a place, or NULL. */
static const struct test_icon *
icon_at(
	unsigned icon,
	int32_t x,
	int32_t y)
{
	unsigned index;

	for (index = 0U; index < test_icon_count; index++) {
		if (test_icons[index].icon == icon && test_icons[index].x == x && test_icons[index].y == y)
			return &test_icons[index];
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


/* Finds the item of a pane with a number, or NULL. */
static const struct kwl_status_item *
item_numbered(
	const struct kwl_status_list *list,
	unsigned index)
{
	return item_of(list, "device", index);
}

/* The number a device's place has: FNV-1a of its address, the type mixed in. */
static unsigned
hash_of(
	const char *address,
	unsigned type)
{
	uint32_t hash;

	hash = 2166136261U;
	for (; *address != '\0'; address++)
		hash = (hash ^ (unsigned char)*address) * 16777619U;
	return (hash ^ type) * 16777619U;
}

/* Lays out one pane of the page at its width. */
static void
layout(
	unsigned pane,
	struct kwl_status_list *list)
{
	list->count = 0U;
	list->height = 0;
	kwl_status_bluetooth_page.layout(&server, pane, 266, list);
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
	if (pane == 1U)
		area.x = 1612;
	area.width = 266;
	area.y = 118;
	area.top = 118;
	area.height = 2000;
	test_text_count = 0U;
	test_icon_count = 0U;
	test_solid_count = 0U;
	kwl_status_bluetooth_page.draw(&server, &command, pane, &area, &list);
}

/* Takes a press on a place of a pane as laid out now. */
static void
act(
	unsigned pane,
	unsigned index)
{
	static struct kwl_status_list list;
	const struct kwl_status_item *item;
	struct kwl_status_item copy;

	layout(pane, &list);
	item = item_numbered(&list, index);
	if (item == NULL)
		return;
	copy = *item;
	kwl_status_bluetooth_page.act(&server, &copy, 1);
}

/* Adds a device the service knows. */
static void
add_device(
	const char *name,
	const char *address,
	unsigned kind,
	unsigned paired,
	unsigned connected,
	int battery)
{
	struct kl_backend_bluetooth_device *device;

	device = &stub_devices[stub_device_count++];
	memset(device, 0, sizeof(*device));
	(void)snprintf(device->name, sizeof(device->name), "%s", name);
	(void)snprintf(device->address, sizeof(device->address), "%s", address);
	device->type = 1U;
	device->kind = kind;
	device->paired = paired;
	device->connected = connected;
	device->battery = battery;
}

/* A machine with its controller on: two connected devices, two others and one never paired. */
static void
set_on(void)
{
	memset(&stub_state, 0, sizeof(stub_state));
	stub_state.reachable = 1U;
	stub_state.state = KL_BACKEND_BT_ON;
	stub_state.power = 1U;
	stub_state.features = KL_BACKEND_BT_CAN_POWER | KL_BACKEND_BT_CAN_CONNECT;
	stub_device_count = 0U;
	add_device("Headphones", "00:11:22:33:44:01", KL_BACKEND_BT_KIND_AUDIO, 1U, 1U, 80);
	add_device("Mouse", "00:11:22:33:44:02", KL_BACKEND_BT_KIND_MOUSE, 1U, 1U, -1);
	add_device("Keyboard", "00:11:22:33:44:03", KL_BACKEND_BT_KIND_KEYBOARD, 1U, 0U, -1);
	add_device("Car", "00:11:22:33:44:04", KL_BACKEND_BT_KIND_AUDIO, 1U, 0U, -1);
	add_device("Stranger", "00:11:22:33:44:05", KL_BACKEND_BT_KIND_PHONE, 0U, 0U, -1);
}

/* Closes everything, sets the machine and opens the popup on the page. */
static void
reopen(void)
{
	kwl_bar_popups_dismiss(&server, KWL_BAR_POPUP_NONE, "test");
	set_on();
	stub_requests = 0U;
	stub_request_error = 0;
	stub_answered = 0U;
	server.pointer_output = KWL_PLANE_ANCHOR;
	kwl_status_panel_open_page(&server, KWL_PLANE_ANCHOR, KWL_STATUS_BLUETOOTH, "test");
}

/* The page, its places and its words. */
static void
test_places(void)
{
	static struct kwl_status_list list;
	const struct test_text *drawn;
	float soft[4];

	memcpy(soft, kwl_status_soft, sizeof(soft));
	reopen();
	check(kwl_status_panel_showing(KWL_STATUS_BLUETOOTH) && kwl_status_panel_has(KWL_STATUS_BLUETOOTH), "the page is the popup's");
	check(strcmp(kwl_status_bluetooth_page.word, "bluetooth") == 0 && strcmp(kwl_status_bluetooth_page.settings, "bluetooth") == 0, "its word and Settings' page");
	check(kwl_status_bluetooth_page.split == KWL_STATUS_HALF && kwl_status_bluetooth_page.cards == 1U, "two halves in cards");
	check(strcmp(kwl_status_bluetooth_page.title(), "Bluetooth") == 0, "its title");

	/* A heading of 28, then the two connected rows of 36: 100 high. */
	layout(0U, &list);
	check(list.count == 2U && list.height == 100, "left: two places in 100");
	check(item_is(item_numbered(&list, hash_of("00:11:22:33:44:01", 1U)), 0, 28, 266, 36), "left: the headphones' row");
	check(item_is(item_numbered(&list, hash_of("00:11:22:33:44:02", 1U)), 0, 64, 266, 36), "left: the mouse's row");
	check(strcmp(list.items[0].name, "device") == 0, "the places are named device");
	layout(1U, &list);
	check(list.count == 2U && list.height == 100, "right: two places in 100");
	check(item_is(item_numbered(&list, hash_of("00:11:22:33:44:03", 1U)), 0, 28, 266, 36), "right: the keyboard's row");
	check(item_is(item_numbered(&list, hash_of("00:11:22:33:44:04", 1U)), 0, 64, 266, 36), "right: the car's row");

	/* The heading at 10,19; a row's icon at 10 and (36 - 20) / 2 down, its name at 40 on the baseline 18 + 5. */
	draw(0U);
	check(text_at("Connected Devices", 1332, 118 + 19, kwl_status_soft), "left: the heading");
	check(icon_at(GLASS_ICON_HEADPHONES, 1332, 118 + 28 + 8) != NULL && icon_at(GLASS_ICON_MOUSE, 1332, 118 + 64 + 8) != NULL, "left: the icons of their kinds");
	check(text_at("Headphones", 1362, 118 + 28 + 23, NULL), "left: the headphones' name");
	/* The battery ends 12 from the right: 1322 + 266 - 12 = 1576, 24 wide. */
	check(text_at("80%", 1552, 118 + 28 + 23, soft), "left: the battery at the right");
	check(text_of("Stranger") == NULL && text_of("Keyboard") == NULL, "left: only the connected");
	check(test_text_count == 4U, "left: the heading, two names and one battery");
	draw(1U);
	check(text_at("Other Devices", 1622, 118 + 19, kwl_status_soft), "right: the heading");
	check(icon_at(GLASS_ICON_KEYBOARD, 1622, 118 + 28 + 8) != NULL && icon_at(GLASS_ICON_HEADPHONES, 1622, 118 + 64 + 8) != NULL, "right: the icons of their kinds");
	check(text_at("Car", 1652, 118 + 64 + 23, NULL) && text_of("Stranger") == NULL, "right: the paired not connected");
	drawn = text_of("80%");
	check(drawn == NULL, "right: no battery");
}

/* A controller without anything, and one with many. */
static void
test_counts(void)
{
	static struct kwl_status_list list;
	char address[KL_BACKEND_BT_ADDRESS_MAX];
	unsigned index;

	reopen();
	stub_device_count = 0U;
	layout(0U, &list);
	check(list.count == 0U && list.height == 64, "none: no place on the left, 64 high");
	draw(0U);
	check(text_at("Nothing connected", 1332, 118 + 28 + 23, kwl_status_soft), "none: nothing connected");
	layout(1U, &list);
	check(list.count == 0U && list.height == 64, "none: no place on the right");
	draw(1U);
	check(text_at("No other devices", 1622, 118 + 28 + 23, kwl_status_soft), "none: no other devices");

	/* One connected device alone. */
	add_device("One", "00:11:22:33:44:0a", KL_BACKEND_BT_KIND_OTHER, 1U, 1U, 0);
	layout(0U, &list);
	check(list.count == 1U && list.height == 64, "one: one row");
	draw(0U);
	check(icon_at(GLASS_ICON_BLUETOOTH, 1332, 154) != NULL && text_of("0%") != NULL, "one: the plain icon and a battery of 0");

	/* Thirty paired devices all listed: 28 + 30 * 36 = 1108. */
	stub_device_count = 0U;
	for (index = 0U; index < 30U; index++) {
		(void)snprintf(address, sizeof(address), "00:11:22:33:55:%02x", index);
		add_device("Pad", address, KL_BACKEND_BT_KIND_OTHER, 1U, 0U, -1);
	}
	layout(1U, &list);
	check(list.count == 30U && list.height == 1108, "thirty: all in the right pane");

	/* Each kind's icon. */
	stub_device_count = 0U;
	for (index = 0U; index < 6U; index++) {
		(void)snprintf(address, sizeof(address), "00:11:22:33:66:%02x", index);
		add_device("K", address, index, 1U, 1U, -1);
	}
	draw(0U);
	check(test_icon_count == 6U && test_icons[0].icon == GLASS_ICON_BLUETOOTH && test_icons[1].icon == GLASS_ICON_KEYBOARD && test_icons[2].icon == GLASS_ICON_MOUSE, "kinds: other, keyboard, mouse");
	check(test_icons[3].icon == GLASS_ICON_HEADPHONES && test_icons[4].icon == GLASS_ICON_PHONE && test_icons[5].icon == GLASS_ICON_MONITOR, "kinds: audio, phone, computer");
}

/* A state that is not on, and a controller that cannot be switched or connect. */
static void
test_states(void)
{
	static struct kwl_status_list list;
	struct kwl_status_head head;

	reopen();
	memset(&head, 0, sizeof(head));
	kwl_status_bluetooth_page.head(&server, &head);
	check(head.kind == KWL_STATUS_HEAD_SWITCH && head.usable == 1U && head.on == 1U, "head: the switch on");

	/* Off: the state alone at the left, the heading alone at the right, no place. */
	stub_state.state = KL_BACKEND_BT_OFF;
	stub_state.power = 0U;
	layout(0U, &list);
	check(list.count == 0U && list.height == 36, "off: the state's line");
	draw(0U);
	check(text_at("Bluetooth is off", 1332, 118 + 23, kwl_status_soft) && test_text_count == 1U && test_icon_count == 0U, "off: nothing else at the left");
	layout(1U, &list);
	check(list.count == 0U && list.height == 28, "off: the heading alone");
	draw(1U);
	check(text_at("Other Devices", 1622, 118 + 19, kwl_status_soft) && test_text_count == 1U, "off: nothing else at the right");
	memset(&head, 0, sizeof(head));
	kwl_status_bluetooth_page.head(&server, &head);
	check(head.kind == KWL_STATUS_HEAD_SWITCH && head.on == 0U, "off: the switch off");

	/* A controller that starts: its switch cannot be used. */
	stub_state.state = KL_BACKEND_BT_STARTING;
	memset(&head, 0, sizeof(head));
	kwl_status_bluetooth_page.head(&server, &head);
	check(head.kind == KWL_STATUS_HEAD_SWITCH && head.usable == 0U, "starting: a faint switch");

	/* A service that cannot turn it off has no switch; one that cannot connect, no place. */
	set_on();
	stub_state.features = KL_BACKEND_BT_CAN_CONNECT;
	memset(&head, 0, sizeof(head));
	kwl_status_bluetooth_page.head(&server, &head);
	check(head.kind == KWL_STATUS_HEAD_NONE, "no power: no switch");
	stub_state.features = KL_BACKEND_BT_CAN_POWER;
	layout(0U, &list);
	check(list.count == 0U && list.height == 100, "no connect: the rows without places");

	/* The head's switch asks the service; a busy service says so. */
	reopen();
	kwl_status_bluetooth_page.head_act(&server);
	check(stub_requests == 1U && stub_request_last == KL_BACKEND_BT_POWER_OFF, "head: the switch asks for off");
	reopen();
	stub_request_error = EBUSY;
	kwl_status_bluetooth_page.head_act(&server);
	draw(0U);
	check(text_of("Bluetooth is busy. Try again.") != NULL, "head: a busy service is said");
}

/* A press on a row, the waiting, and the failures. */
static void
test_requests(void)
{
	static struct kwl_status_list list;
	const struct test_text *name;
	unsigned first;
	unsigned third;

	first = hash_of("00:11:22:33:44:01", 1U);
	third = hash_of("00:11:22:33:44:03", 1U);

	/* The left disconnects, the right connects. */
	reopen();
	act(0U, first);
	check(stub_requests == 1U && stub_request_last == KL_BACKEND_BT_DISCONNECT && strcmp(stub_request_address, "00:11:22:33:44:01") == 0 && stub_request_type == 1U, "left: a press disconnects");
	reopen();
	act(1U, third);
	check(stub_requests == 1U && stub_request_last == KL_BACKEND_BT_CONNECT && strcmp(stub_request_address, "00:11:22:33:44:03") == 0, "right: a press connects");

	/* Waiting: the row faint with "...", and a press does nothing. */
	draw(1U);
	name = text_of("Keyboard");
	check(name != NULL && name->colour[3] == 0.45f, "waiting: a faint name");
	check(text_of("\xe2\x80\xa6") != NULL, "waiting: the dots at the right");
	act(1U, third);
	check(stub_requests == 1U, "waiting: a press asks nothing");
	draw(0U);
	name = text_of("Headphones");
	check(name != NULL && name->colour[3] == 1.0f, "waiting: the other rows as they are");

	/* Ten seconds pass without an answer. */
	stub_now += 9999U;
	kwl_bluetooth_bar_tick(&server);
	check(bar_view.pending_index == third, "waiting: held for 9999 ms");
	stub_now += 1U;
	kwl_bluetooth_bar_tick(&server);
	draw(1U);
	check(text_of("\xe2\x80\xa6") == NULL, "waiting: ends after 10 s");

	/* An answer ends it; a failed one is said. */
	reopen();
	act(1U, third);
	stub_answered = 1U;
	stub_answer_error = 0;
	kwl_bluetooth_bar_tick(&server);
	draw(1U);
	check(text_of("\xe2\x80\xa6") == NULL && text_of("The request failed.") == NULL, "answer: done");
	reopen();
	act(1U, third);
	stub_answered = 1U;
	stub_answer_error = EIO;
	kwl_bluetooth_bar_tick(&server);
	draw(1U);
	check(text_of("\xe2\x80\xa6") == NULL, "failed answer: the waiting ends");
	draw(0U);
	check(text_at("The request failed.", 1332, 118 + 100 + 16, kwl_status_warning), "failed answer: said under the list");

	/* A request that cannot be sent: busy, or another failure; nothing waits. */
	reopen();
	stub_request_error = EBUSY;
	act(1U, third);
	draw(0U);
	check(text_of("Bluetooth is busy. Try again.") != NULL && bar_view.pending_index == 0U, "busy: said, nothing waits");
	layout(0U, &list);
	check(list.height == 100 + 22, "busy: one line of 22 under the rows");
	reopen();
	stub_request_error = EIO;
	act(0U, first);
	draw(0U);
	check(text_of("The request failed.") != NULL, "error: said");

	/* The device went, or turned over, between the press and its release. */
	reopen();
	layout(0U, &list);
	stub_devices[0].connected = 0U;
	kwl_status_bluetooth_page.act(&server, item_numbered(&list, first), 1);
	check(stub_requests == 0U, "a device disconnected meanwhile is left alone");
	reopen();
	layout(0U, &list);
	stub_device_count = 0U;
	kwl_status_bluetooth_page.act(&server, item_numbered(&list, first), 1);
	check(stub_requests == 0U, "a device that went is left alone");
}

/* The watching of the state: once for the menu or the page, and let go with the last. */
static void
test_watch(void)
{
	reopen();
	kwl_bar_popups_dismiss(&server, KWL_BAR_POPUP_NONE, "test");
	stub_watch_calls = 0U;
	reopen();
	check(stub_watch_calls == 1U && stub_watching == 1U, "the page watches");
	kwl_status_panel_dismiss(&server, "test");
	check(stub_watch_calls == 2U && stub_watching == 0U, "closed, it lets go");

	/* A page that comes while the menu is open leaves the watching to the menu, and the last lets go. */
	kwl_bluetooth_panel_open(&server, KWL_PLANE_ANCHOR);
	stub_watch_calls = 0U;
	kwl_status_bluetooth_page.opened(&server);
	check(stub_watch_calls == 0U, "menu open: the page asks nothing more");
	kwl_status_bluetooth_page.closed(&server);
	check(stub_watch_calls == 0U && stub_watching == 1U, "menu open: the page's going keeps it");
	kwl_status_bluetooth_page.opened(&server);
	kwl_bluetooth_dismiss(&server, "test");
	check(stub_watching == 1U && stub_watch_calls == 0U, "page open: the menu's going keeps it");
	kwl_status_bluetooth_page.closed(&server);
	check(stub_watching == 0U && stub_watch_calls == 1U, "then the page lets go");

	/* A controller that goes takes the popup to the controls. */
	reopen();
	stub_state.state = KL_BACKEND_BT_ABSENT;
	kwl_bluetooth_bar_tick(&server);
	check(kwl_status_panel_showing(KWL_STATUS_CONTROLS) && stub_watching == 0U, "no controller: back to the controls");
}

/* The log: the frame's word for the places, and no device's name or address. */
static void
test_log_clean(void)
{
	long mark;
	struct kwl_status_rect rect;
	static struct kwl_status_list list;

	mark = log_mark();
	reopen();
	layout(0U, &list);
	rect = list.items[0].rect;
	server.pointer_x = 1322 + rect.x + 20;
	server.pointer_y = 118 + rect.y + 18;
	(void)kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 1U);
	(void)kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 0U);
	check(stub_requests == 1U, "a press through the popup reaches the row");
	check(logged(mark, "KWL STATUS item name=device x=1322 y=146 width=266 height=36") && logged(mark, "KWL STATUS act name=device\n"), "the log names device");
	check(!logged(mark, "Headphones") && !logged(mark, "00:11:22"), "no name or address in the log");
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
	server.glass = 1U;
	kwl_status_panel_place(&server, KWL_PLANE_ANCHOR, 1700, 0, 120, 1900);

	test_places();
	test_counts();
	test_states();
	test_requests();
	test_watch();
	test_log_clean();

	if (test_failures != 0U) {
		(void)dprintf(test_output, "bluetooth-page-host-test: %u FAIL\n", test_failures);
		return 1;
	}
	(void)dprintf(test_output, "PASS\n");
	return 0;
}
