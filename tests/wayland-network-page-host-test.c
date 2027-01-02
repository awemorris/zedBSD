/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the Wi-Fi page of the system indicator's popup
 * (userland/desktop/wayland/network.c): where its places stand, what it
 * draws on each side, what a press, a key and the head's switch do, that it
 * holds the scans and reads the details only while it shows, that the
 * typed key is wiped by every way the page can go, and that its lines in
 * the log name no network, key or address.  The popup's frame is the real
 * one; the daemon, the glass and the rest of the desktop are stubs.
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

#include "userland/desktop/wayland/network.c"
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

/* What the daemon and the system extension were asked. */
static unsigned stub_requests;
static unsigned stub_request_last;
static char stub_request_ssid[64];
static unsigned stub_scanning;
static unsigned stub_scanning_calls;
static unsigned stub_saved_asks;
static unsigned stub_saves;
static unsigned stub_window_keys;
static unsigned stub_changed;
static struct kl_backend_network_state stub_state;
static struct kl_backend_network_ap stub_scan[8];
static size_t stub_scan_count;
static char stub_save_ssid[64];
static char stub_save_key[80];
static unsigned stub_damages;

/* The time, and the timers armed by name. */
static uint64_t stub_now = 5000U;
static struct kwl_timer *stub_timers[8];
static unsigned stub_timer_count;

/* The gpu's record the frame cuts in, and the server. */
static struct kwl_compose stub_compose;
static struct kwl_notify_model stub_model;
static struct kwl_server server;

/* How high the pane a draw() goes into is: the popup's 202, or more to see what lies under it. */
static int32_t test_pane_height = 202;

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

/* The daemon. */
int
kl_backend_network_request(
	struct kl_backend_network *network,
	unsigned request,
	const char *ssid)
{
	(void)network;
	stub_requests++;
	stub_request_last = request;
	(void)snprintf(stub_request_ssid, sizeof(stub_request_ssid), "%s", ssid == NULL ? "" : ssid);
	return 0;
}

int
kl_backend_network_set_scanning(
	struct kl_backend_network *network,
	unsigned scanning)
{
	(void)network;
	stub_scanning = scanning;
	stub_scanning_calls++;
	return 0;
}

/* The notification of a failed join. */
uint32_t kwl_notify_system_post(struct kwl_server *s, const char *title, const char *body, unsigned flags, const char *command) { (void)s; (void)title; (void)body; (void)flags; (void)command; return 1U; }

/* The system extension's thread. */
void kwl_system_bar_saved(struct kwl_server *s) { (void)s; stub_saved_asks++; }
int kl_backend_network_update(struct kl_backend_network *n, unsigned *changed) { (void)n; *changed = stub_changed; return 0; }
void kl_backend_network_get_state(const struct kl_backend_network *n, struct kl_backend_network_state *state) { (void)n; *state = stub_state; }
size_t kl_backend_network_get_scan(const struct kl_backend_network *n, struct kl_backend_network_ap *aps, size_t capacity) { (void)n; (void)capacity; memcpy(aps, stub_scan, stub_scan_count * sizeof(aps[0])); return stub_scan_count; }
void kwl_system_network_changed(struct kwl_server *s, unsigned changed) { (void)s; (void)changed; }

int
kwl_system_bar_save_key(
	struct kwl_server *s,
	const char *ssid,
	const char *key)
{
	(void)s;
	stub_saves++;
	(void)snprintf(stub_save_ssid, sizeof(stub_save_ssid), "%s", ssid);
	(void)snprintf(stub_save_key, sizeof(stub_save_key), "%s", key);
	return 0;
}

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

/* The other popups and what the top pages read. */
int kwl_bluetooth_bar_width(void) { return 0; }
void kwl_bluetooth_panel_state(unsigned *usable, unsigned *on, char *text, size_t size) { *usable = 0U; *on = 0U; (void)snprintf(text, size, "Off"); }
int kwl_cloud_is_open(void) { return 0; }
unsigned kwl_cloud_open_output(void) { return KWL_PLANE_SLOTS; }
void kwl_cloud_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; }
int kwl_online_bar_width(struct kwl_server *s) { (void)s; return 0; }
void kwl_online_bar_panel_brief(char *text, size_t size) { (void)snprintf(text, size, "%s", ""); }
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

/* The FNV-1a of a name, 32 bits, as a network's place is numbered. */
static unsigned
hash_of(
	const char *name)
{
	uint32_t hash;

	hash = 2166136261U;
	for (; *name != '\0'; name++)
		hash = (hash ^ (unsigned char)*name) * 16777619U;
	return hash;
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

/* Tells whether every byte of the typed key is zero and the field is shut. */
static int
key_gone(void)
{
	size_t index;

	for (index = 0U; index < sizeof(network_view.key); index++) {
		if (network_view.key[index] != '\0')
			return 0;
	}
	return network_view.key_length == 0U && !network_view.key_open;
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
	kwl_status_wifi_page.layout(&server, pane, width, list);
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
	area.height = test_pane_height;
	test_text_count = 0U;
	test_icon_count = 0U;
	test_solid_count = 0U;
	kwl_status_wifi_page.draw(&server, &command, pane, &area, &list);
}

/* Draws the whole popup, as the compositor does. */
static void
draw_popup(void)
{
	struct kwl_list command;

	memset(&command, 0, sizeof(command));
	test_text_count = 0U;
	test_icon_count = 0U;
	test_solid_count = 0U;
	kwl_status_panel_draw(&server, &command);
}

/* The state of a joined machine with a scan of five networks, one of them saved. */
static void
set_connected(void)
{
	static const struct {
		const char *ssid;
		int rssi;
		unsigned secured;
	} scan[] = {
		{ "home-5g", -50, 1U },
		{ "home-2g", -60, 1U },
		{ "cafe-guest", -70, 0U },
		{ "office", -80, 1U },
		{ "far", -90, 1U }
	};
	unsigned index;

	memset(&network_view.state, 0, sizeof(network_view.state));
	network_view.state.reachable = 1U;
	network_view.state.connected = 1U;
	network_view.state.kind = KL_BACKEND_NETWORK_WIFI;
	network_view.state.wifi = KL_BACKEND_WIFI_CONNECTED;
	(void)snprintf(network_view.state.ssid, sizeof(network_view.state.ssid), "home-5g");
	(void)snprintf(network_view.state.wired, sizeof(network_view.state.wired), "ue0");
	network_view.scan_count = 5U;
	for (index = 0U; index < 5U; index++) {
		(void)snprintf(network_view.scan[index].ssid, sizeof(network_view.scan[index].ssid), "%s", scan[index].ssid);
		network_view.scan[index].rssi = scan[index].rssi;
		network_view.scan[index].secured = scan[index].secured;
	}
	network_view.saved_count = 1U;
	(void)snprintf(network_view.saved[0], sizeof(network_view.saved[0]), "home-2g");
	network_view.scan_fresh = 1U;
	network_view.heard = 1U;
	network_view.grace_over = 1U;
	network_view.failure[0] = '\0';
	network_view.connecting[0] = '\0';
	network_view.joining[0] = '\0';
	network_view.switch_wanted = 0U;
	network_view.info_count = 4U;
	memset(network_view.info_rows, 0, sizeof(network_view.info_rows));
	(void)snprintf(network_view.info_rows[0].value, sizeof(network_view.info_rows[0].value), "Wi-Fi");
	(void)snprintf(network_view.info_rows[1].label, sizeof(network_view.info_rows[1].label), "Network");
	(void)snprintf(network_view.info_rows[1].value, sizeof(network_view.info_rows[1].value), "home-5g");
	(void)snprintf(network_view.info_rows[2].label, sizeof(network_view.info_rows[2].label), "Status");
	(void)snprintf(network_view.info_rows[2].value, sizeof(network_view.info_rows[2].value), "Connected");
	(void)snprintf(network_view.info_rows[3].label, sizeof(network_view.info_rows[3].label), "IPv4 address");
	(void)snprintf(network_view.info_rows[3].value, sizeof(network_view.info_rows[3].value), "192.168.1.23");
}

/* A key goes where the compositor sends a key of the keyboard: the network's handler, then the popup's. */
static void
seat_key(
	uint32_t key,
	uint32_t state)
{
	int taken;

	if (kwl_bar_popups_take_esc_release(key, state))
		return;
	taken = kwl_network_key(&server, key, state);
	if (taken)
		return;
	(void)kwl_status_panel_key(&server, key, state);
}

/*
 * A key of the on-screen keyboard, sent on as keyboard.c sends it: the
 * compositor's field first, and only a key it does not take to the window.
 */
static void
osk_key(
	uint32_t key,
	uint32_t state)
{
	if (server.glass && kwl_network_key(&server, key, state))
		return;
	stub_window_keys++;
}

/* Presses and lets go a key. */
static void
tap(
	uint32_t key)
{
	seat_key(key, 1U);
	seat_key(key, 0U);
}

/* The left button at a point. */
static void
click(
	int32_t x,
	int32_t y)
{
	server.pointer_x = x;
	server.pointer_y = y;
	(void)kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 1U);
	(void)kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 0U);
}

/* Closes everything, sets the joined state and opens the popup on the Wi-Fi page. */
static void
reopen(void)
{
	kwl_bar_popups_dismiss(&server, KWL_BAR_POPUP_NONE, "test");
	network_key_close();
	set_connected();
	stub_requests = 0U;
	server.modifiers = 0U;
	server.pointer_output = KWL_PLANE_ANCHOR;
	kwl_status_panel_open_page(&server, KWL_PLANE_ANCHOR, KWL_STATUS_WIFI, "test");
}

/* Opens the key field of "office" and types eight keys: s e c r e t 1 2. */
static void
open_key(void)
{
	static const uint32_t keys[] = { 31U, 18U, 46U, 19U, 18U, 20U, 2U, 3U };
	unsigned index;

	reopen();
	/* The office row is the third listed: 118 + 28 + 2 * 36 = 218 to 254, middle 236. */
	click(1700, 236);
	for (index = 0U; index < 8U; index++)
		tap(keys[index]);
}

/* The places and the words of each side. */
static void
test_left(void)
{
	static struct kwl_status_list list;
	float accent_strong[4] = { (float)KWL_ACCENT_TEXT, 0.0f, 0.0f, 1.0f };
	const struct test_text *drawn;

	set_connected();
	layout(0U, &list);
	/* Icon 30, name 26, state 22, gap 8: the button at 86, 30 high, its word's width plus 28 = 108. */
	check(list.count == 1U, "left: only the disconnect button takes a press");
	check(item_is(item_of(&list, "disconnect", 0U), 10, 86, 108, 30), "left: disconnect at 10,86 108x30");
	/* The button ends at 116, gap 8: one detail of 24 (the name and the status stand above) and the wired line of 24 end at 172. */
	check(list.height == 172, "left: the pane is 172 high");

	draw(0U);
	/* The fan is lit four parts for -50 dBm, 5 below the top of its 30. */
	check(icon_at(GLASS_ICON_WIFI_4, 1332, 123) != NULL && icon_at(GLASS_ICON_WIFI_4, 1332, 123)->colour[0] == (float)KWL_ACCENT_TEXT, "left: the fan in the accent");
	drawn = text_of("home-5g");
	check(drawn != NULL && drawn->size == (unsigned)SIZE_TITLE && drawn->x == 1332 && memcmp(drawn->colour, kwl_status_ink, sizeof(kwl_status_ink)) == 0, "left: the name as a title");
	check(text_at("Connected", 1332, 118 + 56 + 16, kwl_status_soft), "left: Connected under it");
	check(text_at("Disconnect", 1332 + 54, 118 + 86 + 20, accent_strong), "left: the button's word");
	check(text_at("IPv4 address", 1332, 118 + 124 + 17, kwl_status_soft), "left: a detail's label");
	/* "192.168.1.23" is 96 wide: its value ends at 1536. */
	check(text_at("192.168.1.23", 1536 - 96, 118 + 124 + 17, kwl_status_ink), "left: a detail's value at the right");
	check(text_of("home-5g") != NULL && text_of("Network") == NULL, "left: the network's name is not a detail");
	check(text_of("Status") == NULL, "left: nor is the status");
	check(text_at("Wired (ue0): connected", 1332, 118 + 148 + 17, kwl_status_soft), "left: the wired line");
	check(text_of("Connected")->limit == 204, "left: cut at the pane");

	/* Not joined: the state on up to two lines, no button. */
	set_connected();
	network_view.state.connected = 0U;
	network_view.state.kind = KL_BACKEND_NETWORK_NONE;
	network_view.state.wifi = KL_BACKEND_WIFI_DISCONNECTED;
	network_view.info_count = 0U;
	layout(0U, &list);
	check(list.count == 0U, "left: no button when not joined");
	/* Icon 30, one state line of 22, gap 8, the wired line 24 = 84. */
	check(list.height == 84, "left: not joined, 84 high");
	draw(0U);
	check(text_at("Not connected", 1332, 118 + 30 + 16, kwl_status_soft), "left: the state");

	/* Being joined: the name waited for. */
	set_connected();
	(void)snprintf(network_view.connecting, sizeof(network_view.connecting), "office");
	layout(0U, &list);
	check(list.count == 0U, "left: no button while joining another");
	draw(0U);
	check(text_of("Connecting to office...") != NULL && text_of("home-5g") == NULL, "left: the network waited for");

	/* A long name wraps the state: "Connecting to office hall" is 200 wide, and more would pass the pane's 204. */
	set_connected();
	(void)snprintf(network_view.connecting, sizeof(network_view.connecting), "office hall of the third");
	draw(0U);
	check(text_at("Connecting to office hall", 1332, 118 + 30 + 16, kwl_status_soft), "left: a long state's first line");
	check(text_at("of the third...", 1332, 118 + 52 + 16, kwl_status_soft), "left: and its second");

	/* A cable alone. */
	set_connected();
	network_view.state.kind = KL_BACKEND_NETWORK_WIRED;
	network_view.state.wifi = KL_BACKEND_WIFI_ABSENT;
	network_view.state.ssid[0] = '\0';
	network_view.info_count = 0U;
	draw(0U);
	check(icon_at(GLASS_ICON_WIRED, 1332, 123) != NULL, "left: the cable's icon");
	check(text_of("No Wi-Fi hardware") != NULL, "left: no radio says so");

	/* A failure, in the warning's colour, while the field is shut. */
	set_connected();
	(void)snprintf(network_view.failure, sizeof(network_view.failure), "Cannot join home-2g: no saved key");
	draw(0U);
	/* "Cannot join home-2g: no" is 184 wide; " saved" would take it past the pane's 204. */
	drawn = text_of("Cannot join home-2g: no");
	check(drawn != NULL && memcmp(drawn->colour, kwl_status_warning, sizeof(kwl_status_warning)) == 0, "left: the failure in the warning colour");
	check(text_of("saved key") != NULL, "left: and its rest under it");
	network_view.key_open = 1U;
	(void)snprintf(network_view.key_ssid, sizeof(network_view.key_ssid), "office");
	draw(0U);
	drawn = text_of("Cannot join home-2g: no");
	check(drawn == NULL, "left: the failure is by the field while it is open");
	network_key_close();
}

/* The list of the other networks. */
static void
test_right(void)
{
	static struct kwl_status_list list;
	const struct test_text *drawn;

	set_connected();
	layout(1U, &list);
	/* The heading 28, then four networks of 36 (the joined one left out). */
	check(list.count == 4U, "right: four networks");
	check(item_is(item_of(&list, "network", hash_of("home-2g")), 0, 28, 308, 36), "right: the first at 28");
	check(item_is(item_of(&list, "network", hash_of("cafe-guest")), 0, 64, 308, 36), "right: the second at 64");
	check(item_is(item_of(&list, "network", hash_of("office")), 0, 100, 308, 36), "right: the third at 100");
	check(item_is(item_of(&list, "network", hash_of("far")), 0, 136, 308, 36), "right: the fourth at 136");
	check(list.height == 172, "right: the pane is 172 high");

	draw(1U);
	check(text_at("Other Networks", 1570 + 10, 118 + 19, kwl_status_soft), "right: the heading while joined");
	check(text_of("home-5g") == NULL, "right: the joined one is not listed");
	/* A row's fan 10 from its left, 8 from its top: -60 is three parts, -70 two, -80 and -90 one. */
	check(icon_at(GLASS_ICON_WIFI_3, 1580, 118 + 28 + 8) != NULL, "right: three parts for -60");
	check(icon_at(GLASS_ICON_WIFI_2, 1580, 118 + 64 + 8) != NULL, "right: two parts for -70");
	check(icon_at(GLASS_ICON_WIFI_1, 1580, 118 + 100 + 8) != NULL, "right: one part for -80");
	check(icon_at(GLASS_ICON_WIFI_4, 1580, 118 + 28 + 8) != NULL, "right: the faint whole fan under it");
	drawn = text_of("Saved");
	check(drawn != NULL && drawn->baseline == 118 + 28 + 23, "right: Saved on the saved one");
	/* The lock: 10 from the right, 16 high, middle of the row. */
	check(icon_at(GLASS_ICON_LOCK, 1570 + 308 - 26, 118 + 28 + 10) != NULL, "right: a lock on a network that asks for a key");
	check(icon_at(GLASS_ICON_LOCK, 1570 + 308 - 26, 118 + 100 + 10) != NULL, "right: and on the third");
	check(icon_at(GLASS_ICON_LOCK, 1570 + 308 - 26, 118 + 64 + 10) == NULL, "right: none on an open one");

	/* Not joined: every network is listed under "Networks". */
	set_connected();
	network_view.state.connected = 0U;
	network_view.state.wifi = KL_BACKEND_WIFI_DISCONNECTED;
	network_view.state.ssid[0] = '\0';
	layout(1U, &list);
	check(list.count == 5U && item_of(&list, "network", hash_of("home-5g")) != NULL, "right: all when not joined");
	draw(1U);
	check(text_of("Networks") != NULL && text_of("Other Networks") == NULL, "right: the heading when not joined");

	/* Radio off, absent, and no daemon: the heading and the state. */
	set_connected();
	network_view.state.wifi = KL_BACKEND_WIFI_OFF;
	network_view.state.connected = 0U;
	layout(1U, &list);
	check(list.count == 0U && list.height == 64, "right: off lists nothing, 28 and 36");
	draw(1U);
	check(text_of("Networks") != NULL && text_at("Wi-Fi is off", 1580, 118 + 28 + 23, kwl_status_soft), "right: off says so");
	network_view.state.wifi = KL_BACKEND_WIFI_ABSENT;
	draw(1U);
	check(text_of("No Wi-Fi hardware") != NULL, "right: no radio says so");
	network_view.state.reachable = 0U;
	draw(1U);
	check(text_of("Service not available") != NULL, "right: no daemon says so");

	/* No scan yet, then one that found nothing. */
	set_connected();
	network_view.state.connected = 0U;
	network_view.state.wifi = KL_BACKEND_WIFI_SEARCHING;
	network_view.scan_count = 0U;
	network_view.scan_fresh = 0U;
	draw(1U);
	check(text_of("Looking for networks...") != NULL, "right: looking");
	network_view.scan_fresh = 1U;
	draw(1U);
	check(text_of("No networks found") != NULL, "right: nothing found");
}

/* The head, the title and what a press asks for. */
static void
test_head_and_act(void)
{
	static struct kwl_status_list list;
	struct kwl_status_head head;

	check(kwl_status_wifi_page.split == KWL_STATUS_SIDE && kwl_status_wifi_page.cards == 1U, "page: a side pane and cards");
	check(strcmp(kwl_status_wifi_page.word, "wifi") == 0 && strcmp(kwl_status_wifi_page.settings, "wifi") == 0, "page: its words");
	set_connected();
	check(strcmp(kwl_status_wifi_page.title(), "Wi-Fi") == 0, "page: the title with a radio");
	memset(&head, 0, sizeof(head));
	kwl_status_wifi_page.head(&server, &head);
	check(head.kind == KWL_STATUS_HEAD_SWITCH && head.usable == 1U && head.on == 1U, "head: a switch that is on");
	stub_requests = 0U;
	kwl_status_wifi_page.head_act(&server);
	check(stub_requests == 1U && stub_request_last == KL_BACKEND_NETWORK_REQUEST_WIFI_OFF, "head: pressing turns Wi-Fi off");
	network_view.switch_wanted = 0U;
	network_view.state.wifi = KL_BACKEND_WIFI_OFF;
	memset(&head, 0, sizeof(head));
	kwl_status_wifi_page.head(&server, &head);
	check(head.on == 0U, "head: off");
	network_view.state.wifi = KL_BACKEND_WIFI_ABSENT;
	memset(&head, 0, sizeof(head));
	kwl_status_wifi_page.head(&server, &head);
	check(head.kind == KWL_STATUS_HEAD_NONE, "head: none without a radio");
	check(strcmp(kwl_status_wifi_page.title(), "Network") == 0, "page: the title without a radio");

	/* The button, a saved network, and one that needs a key. */
	set_connected();
	layout(0U, &list);
	stub_requests = 0U;
	kwl_status_wifi_page.act(&server, item_of(&list, "disconnect", 0U), 0);
	check(stub_requests == 1U && stub_request_last == KL_BACKEND_NETWORK_REQUEST_DISCONNECT, "act: disconnect");
	set_connected();
	layout(1U, &list);
	stub_requests = 0U;
	kwl_status_wifi_page.act(&server, item_of(&list, "network", hash_of("home-2g")), 0);
	check(stub_requests == 1U && stub_request_last == KL_BACKEND_NETWORK_REQUEST_JOIN && strcmp(stub_request_ssid, "home-2g") == 0, "act: a saved network is joined");
	set_connected();
	layout(1U, &list);
	stub_requests = 0U;
	kwl_status_wifi_page.act(&server, item_of(&list, "network", hash_of("cafe-guest")), 0);
	check(stub_requests == 1U && strcmp(stub_request_ssid, "cafe-guest") == 0, "act: an open network is joined");
	set_connected();
	layout(1U, &list);
	stub_requests = 0U;
	kwl_status_wifi_page.act(&server, item_of(&list, "network", hash_of("office")), 0);
	check(stub_requests == 0U && network_view.key_open && strcmp(network_view.key_ssid, "office") == 0, "act: one that needs a key asks for it");
	network_key_close();

	/* The list changed between the press and its release: another network stands there. */
	set_connected();
	layout(1U, &list);
	(void)snprintf(network_view.scan[1].ssid, sizeof(network_view.scan[1].ssid), "new");
	(void)snprintf(network_view.scan[2].ssid, sizeof(network_view.scan[2].ssid), "home-2g");
	stub_requests = 0U;
	kwl_status_wifi_page.act(&server, item_of(&list, "network", hash_of("home-2g")), 0);
	check(stub_requests == 0U && !network_view.key_open, "act: a row that holds another network does nothing");
	set_connected();
	layout(1U, &list);
	network_view.scan_count = 1U;
	stub_requests = 0U;
	kwl_status_wifi_page.act(&server, item_of(&list, "network", hash_of("office")), 0);
	check(stub_requests == 0U && !network_view.key_open, "act: a network that went does nothing");
}

/* The key field under its network, and its drawing. */
static void
test_field(void)
{
	static struct kwl_status_list list;

	set_connected();
	network_view.key_open = 1U;
	(void)snprintf(network_view.key_ssid, sizeof(network_view.key_ssid), "office");
	(void)snprintf(network_view.key, sizeof(network_view.key), "abc");
	network_view.key_length = 3U;
	layout(1U, &list);
	/* office at 100-136; the words 28, the field 36, the keys' line 28 end at 228; far at 228. */
	check(item_is(item_of(&list, "network", hash_of("far")), 0, 228, 308, 36), "field: the next network under it");
	check(list.height == 264, "field: 264 high");
	check(list.count == 4U, "field: it takes no press");
	draw(1U);
	check(text_at("Key for office", 1580, 118 + 136 + 19, kwl_status_soft), "field: whose key");
	check(text_of("\xe2\x97\x8f\xe2\x97\x8f\xe2\x97\x8f|") != NULL, "field: a dot for each character");
	check(text_of("abc") == NULL && text_of("abc|") == NULL, "field: the key is not drawn");
	check(text_of("Enter: join   Esc: cancel") != NULL, "field: how to finish");

	/* A failure under the field, one line of 22. */
	(void)snprintf(network_view.failure, sizeof(network_view.failure), "The key must be 8 to 63 characters");
	layout(1U, &list);
	check(item_is(item_of(&list, "network", hash_of("far")), 0, 250, 308, 36), "field: the failure under it");
	test_pane_height = 400;
	draw(1U);
	check(text_of("The key must be 8 to 63 characters") != NULL && memcmp(text_of("The key must be 8 to 63 characters")->colour, kwl_status_warning, sizeof(kwl_status_warning)) == 0, "field: the failure in the warning colour");
	network_view.failure[0] = '\0';
	test_pane_height = 202;

	/* The network went from the scan: the field stays at the list's end (28 + 3 * 36 = 136, and 92 more). */
	network_view.scan_count = 3U;
	layout(1U, &list);
	check(list.count == 2U && list.height == 28 + 2 * 36 + 28 + 36 + 28, "field: at the end when its network went");
	draw(1U);
	check(text_of("Key for office") != NULL, "field: still named");

	network_key_close();
}

/* The page's comings and goings: the scans held and the details read only while it shows. */
static void
test_lifecycle(void)
{
	struct kwl_timer *info;
	unsigned index;

	kwl_bar_popups_dismiss(&server, KWL_BAR_POPUP_NONE, "test");
	set_connected();
	network_view.scan_holders = 0U;
	stub_saved_asks = 0U;
	stub_scanning_calls = 0U;
	stub_now = 7000U;
	kwl_status_panel_open_page(&server, KWL_PLANE_ANCHOR, KWL_STATUS_WIFI, "test");
	check(kwl_status_panel_showing(KWL_STATUS_WIFI), "life: the page opens");
	check(stub_saved_asks == 1U, "life: the saved networks and details are asked for");
	check(network_view.scan_holders == 1U && stub_scanning == 1U && stub_scanning_calls == 1U, "life: the scans are held once");
	check(network_view.scan_fresh == 0U && network_view.info_count == 0U, "life: nothing read yet");
	info = NULL;
	for (index = 0U; index < stub_timer_count; index++) {
		if (strcmp(stub_timers[index]->name, "network-info") == 0)
			info = stub_timers[index];
	}
	check(info != NULL && info->due_ms == 8000U, "life: the next reading in a second");
	if (info == NULL)
		return;
	stub_now = 8000U;
	info->fire(&server, info);
	check(stub_saved_asks == 2U && info->due_ms == 9000U, "life: it reads again while it shows");

	/* Moving to a top page ends both, once. */
	kwl_status_panel_go(&server, KWL_STATUS_CONTROLS);
	check(network_view.scan_holders == 0U && stub_scanning == 0U && stub_scanning_calls == 2U, "life: leaving releases the scans");
	check(info->due_ms == UINT64_MAX, "life: and stops the reading");
	kwl_status_wifi_page.closed(&server);
	check(network_view.scan_holders == 0U && stub_scanning_calls == 2U, "life: leaving twice releases once");
	info->fire(&server, info);
	check(stub_saved_asks == 2U && info->due_ms == UINT64_MAX, "life: a late timer reads nothing");

	/* Again, and closed. */
	kwl_status_panel_go(&server, KWL_STATUS_WIFI);
	check(network_view.scan_holders == 1U && stub_scanning == 1U, "life: back on the page");
	kwl_status_panel_dismiss(&server, "test");
	check(network_view.scan_holders == 0U && stub_scanning == 0U && info->due_ms == UINT64_MAX, "life: closing releases them");

	/* The key field with no page is no secret; the page with the field is. */
	set_connected();
	network_view.page_open = 0U;
	network_view.key_open = 0U;
	check(kwl_network_secret() == 0, "secret: no page, no field");
	network_view.key_open = 1U;
	check(kwl_network_secret() == 0, "secret: a field with nothing showing");
	network_view.page_open = 1U;
	network_view.key_open = 0U;
	check(kwl_network_secret() == 0, "secret: a page without a field");
	network_view.key_open = 1U;
	check(kwl_network_secret() == 1, "secret: the page's field");
	network_view.page_open = 0U;
	network_view.key_open = 0U;
}

/* The on-screen keyboard's keys go into the open field alone, and to the window while it is shut. */
static void
test_osk_keys(void)
{
	open_key();
	stub_window_keys = 0U;
	osk_key(30U, 1U);
	osk_key(30U, 0U);
	check(network_view.key_length == 9U && stub_window_keys == 0U, "osk: a character goes into the field alone");

	/* Shut, the keys are the window's again. */
	network_key_close();
	osk_key(30U, 1U);
	osk_key(30U, 0U);
	check(stub_window_keys == 2U, "osk: with the field shut a key goes to the window");
}

/*
 * News of a state or a scan that leaves the bar's icon as it was draws only
 * the popup again; news that changes the icon draws the frame.
 */
static void
test_tick(void)
{
	kwl_bar_popups_dismiss(&server, KWL_BAR_POPUP_NONE, "test");
	set_connected();
	network_view.opened = 1U;
	kwl_status_panel_open_page(&server, KWL_PLANE_ANCHOR, KWL_STATUS_WIFI, "test");
	stub_state = network_view.state;
	memcpy(stub_scan, network_view.scan, 5U * sizeof(stub_scan[0]));

	/* A weaker network goes: the joined one's signal, and so its fan, are as before. */
	stub_scan_count = 4U;
	stub_changed = KL_BACKEND_NETWORK_CHANGED_SCAN;
	server.woken = 1;
	server.dirty = 0;
	stub_damages = 0U;
	kwl_network_tick(&server);
	check(network_view.scan_count == 4U && server.dirty == 0 && stub_damages != 0U, "tick: a list draws only the popup");

	/* The joined network grows weak (-50 to -80): the fan changes. */
	stub_scan[0].rssi = -80;
	server.dirty = 0;
	kwl_network_tick(&server);
	check(server.dirty != 0, "tick: a changed fan draws the frame");

	/* Wi-Fi goes off: the icon changes. */
	stub_state.wifi = KL_BACKEND_WIFI_OFF;
	stub_state.connected = 0U;
	stub_changed = KL_BACKEND_NETWORK_CHANGED_STATE;
	server.dirty = 0;
	kwl_network_tick(&server);
	check(server.dirty != 0, "tick: Wi-Fi off draws the frame");
	server.woken = 0;
	kwl_bar_popups_dismiss(&server, KWL_BAR_POPUP_NONE, "test");
}

/* The keys while the field is open. */
static void
test_keys(void)
{
	long mark;
	int taken;

	open_key();
	check(network_view.key_open && network_view.key_length == 8U && strcmp(network_view.key, "secret12") == 0, "keys: typed into the field");
	check(kwl_network_secret() == 1, "keys: a secret");
	tap(15U);
	tap(105U);
	tap(106U);
	tap(103U);
	tap(108U);
	check(kwl_status_panel_showing(KWL_STATUS_WIFI) && network_view.key_open && network_view.key_length == 8U, "keys: Tab and the arrows are the field's");
	tap(14U);
	check(network_view.key_length == 7U, "keys: Backspace");

	/* Too short: said, and the field stays; the release is taken. */
	tap(28U);
	check(network_view.key_open && stub_saves == 0U, "keys: Enter on a short key saves nothing");
	tap(3U);
	stub_saves = 0U;
	taken = kwl_network_key(&server, 28U, 1U);
	check(taken == 1 && stub_saves == 1U && strcmp(stub_save_ssid, "office") == 0 && strcmp(stub_save_key, "secret12") == 0, "keys: Enter saves and joins");
	check(key_gone() && kwl_status_panel_showing(KWL_STATUS_WIFI), "keys: and wipes the key");
	taken = kwl_network_key(&server, 28U, 2U);
	check(taken == 1 && stub_saves == 1U && !network_view.key_open, "keys: an Enter held on does nothing more");
	taken = kwl_network_key(&server, 28U, 0U);
	check(taken == 1, "keys: the release of Enter is taken");
	taken = kwl_network_key(&server, 30U, 1U);
	check(taken == 0, "keys: with the field shut a key goes on");

	/* A repeat types again; that of a key pressed before the field opened does not. */
	open_key();
	(void)kwl_network_key(&server, 30U, 1U);
	(void)kwl_network_key(&server, 30U, 2U);
	check(network_view.key_length == 10U, "keys: a repeat types again");
	taken = kwl_network_key(&server, 28U, 2U);
	check(taken == 1 && network_view.key_open && stub_saves == 1U, "keys: the repeat of an earlier press does nothing");

	/* A press with the field shut keeps its own release. */
	network_key_close();
	taken = kwl_network_key(&server, 30U, 1U);
	check(taken == 0, "keys: pressed again with the field shut");
	taken = kwl_network_key(&server, 30U, 0U);
	check(taken == 0, "keys: its release follows it");

	/* Esc shuts the field alone, its release taken; the next Esc closes the popup. */
	open_key();
	taken = kwl_network_key(&server, 1U, 1U);
	check(taken == 1 && key_gone() && kwl_status_panel_showing(KWL_STATUS_WIFI), "keys: Esc shuts the field alone");
	taken = kwl_network_key(&server, 1U, 0U);
	check(taken == 1, "keys: its release is taken");
	tap(1U);
	check(!kwl_status_panel_is_open(), "keys: the next Esc closes the popup");

	/* The plain look gives the popup the key without the network's handler first. */
	open_key();
	mark = log_mark();
	taken = kwl_status_panel_key(&server, 30U, 1U);
	(void)kwl_status_panel_key(&server, 30U, 0U);
	check(taken == 1 && network_view.key_length == 9U, "keys: the popup's way types into the field");
	(void)kwl_status_panel_key(&server, 1U, 1U);
	(void)kwl_status_panel_key(&server, 1U, 0U);
	check(key_gone() && kwl_status_panel_showing(KWL_STATUS_WIFI), "keys: the popup's Esc shuts the field alone");
	check(!logged(mark, "secret12"), "keys: nothing typed is logged");
}

/* Every way the popup and the page go wipes the typed key. */
static void
test_wipe(void)
{
	open_key();
	click(100, 500);
	check(!kwl_status_panel_is_open() && key_gone() && kwl_network_secret() == 0 && network_view.scan_holders == 0U, "wipe: a press outside");

	open_key();
	tap(1U);
	check(key_gone() && kwl_network_secret() == 0, "wipe: Esc");
	tap(1U);
	check(network_view.scan_holders == 0U && !kwl_status_panel_is_open(), "wipe: Esc again leaves the page");

	open_key();
	kwl_bar_popups_dismiss(&server, KWL_BAR_POPUP_NONE, "lock");
	check(!kwl_status_panel_is_open() && key_gone() && network_view.scan_holders == 0U, "wipe: the lock");

	open_key();
	kwl_bar_popups_dismiss_output(&server, KWL_PLANE_ANCHOR, "retreat");
	check(!kwl_status_panel_is_open() && key_gone() && network_view.scan_holders == 0U, "wipe: the output goes");

	open_key();
	kwl_status_panel_go(&server, KWL_STATUS_CONTROLS);
	check(kwl_status_panel_showing(KWL_STATUS_CONTROLS) && key_gone() && network_view.scan_holders == 0U, "wipe: the page moves");

	open_key();
	kwl_status_panel_toggle(&server, KWL_STATUS_CONTROLS, "key");
	check(!kwl_status_panel_is_open() && key_gone() && network_view.scan_holders == 0U, "wipe: the right Super");

	/* Super+N goes on past the field to the popup, which closes. */
	open_key();
	server.modifiers = 0x40U;
	seat_key(49U, 1U);
	server.modifiers = 0U;
	check(!kwl_status_panel_is_open() && key_gone() && network_view.scan_holders == 0U, "wipe: Super+N");

	/* Settings in the head. */
	open_key();
	draw_popup();
	kwl_status_panel_settings(&server);
	check(!kwl_status_panel_is_open() && key_gone() && network_view.scan_holders == 0U, "wipe: Settings");
}

/* The field is revealed once it is drawn, and a press on the failure's frame keeps the scroll. */
static void
test_reveal(void)
{
	struct kwl_timer *reveal;
	unsigned index;

	reopen();
	stub_now = 9000U;
	click(1700, 236);
	draw_popup();
	reveal = NULL;
	for (index = 0U; index < stub_timer_count; index++) {
		if (strcmp(stub_timers[index]->name, "network-reveal") == 0)
			reveal = stub_timers[index];
	}
	check(reveal != NULL && reveal->due_ms == 9000U, "reveal: asked once the field is drawn");
	if (reveal == NULL)
		return;
	reveal->due_ms = UINT64_MAX;
	reveal->fire(&server, reveal);
	/* The row and the field, 100 to 228, in a window of 202: 26 down. */
	check(kwl_status_panel_view.scroll[1] == 26, "reveal: the field is seen");
	draw_popup();
	check(reveal->due_ms == UINT64_MAX, "reveal: only once");
	kwl_status_panel_dismiss(&server, "test");
}

/* A join's answer shows on the page: a refused key asks again under its network, which is scrolled to. */
static void
test_answers(void)
{
	struct kwl_timer *reveal;
	unsigned index;

	reopen();
	stub_now = 11000U;
	network_view.connecting[0] = '\0';
	(void)snprintf(network_view.joining, sizeof(network_view.joining), "office");
	network_view.joining_typed = 1U;
	network_finished(&server, KL_BACKEND_NETWORK_REQUEST_JOIN, EACCES);
	check(network_view.key_open && strcmp(network_view.key_ssid, "office") == 0 && network_view.key_length == 0U, "answers: a refused key asks again");
	test_pane_height = 400;
	draw(1U);
	test_pane_height = 202;
	check(text_of("office did not accept the key") != NULL, "answers: and says so under the field");
	reveal = NULL;
	for (index = 0U; index < stub_timer_count; index++) {
		if (strcmp(stub_timers[index]->name, "network-reveal") == 0)
			reveal = stub_timers[index];
	}
	check(reveal != NULL && reveal->due_ms == 11000U, "answers: the field is scrolled to");

	/* A field an answer left open while no page showed is found when the page comes. */
	kwl_bar_popups_dismiss(&server, KWL_BAR_POPUP_NONE, "test");
	(void)snprintf(network_view.joining, sizeof(network_view.joining), "office");
	network_finished(&server, KL_BACKEND_NETWORK_REQUEST_JOIN, EACCES);
	kwl_status_panel_open_page(&server, KWL_PLANE_ANCHOR, KWL_STATUS_WIFI, "test");
	check(network_view.key_open && network_view.reveal_pending == 1U, "answers: a field left open is scrolled to");
	kwl_status_panel_dismiss(&server, "test");
	check(key_gone(), "answers: and wiped with the page");
}

/* The page's lines in the log name no network or address. */
static void
test_log_clean(void)
{
	struct kl_backend_network_link link;
	char dns[1][KL_BACKEND_NETWORK_ADDRESS_MAX];
	long mark;
	unsigned damages;

	kwl_bar_popups_dismiss(&server, KWL_BAR_POPUP_NONE, "test");
	set_connected();
	kwl_status_panel_open_page(&server, KWL_PLANE_ANCHOR, KWL_STATUS_WIFI, "test");
	(void)snprintf(network_view.state.interface, sizeof(network_view.state.interface), "wl0");
	memset(&link, 0, sizeof(link));
	(void)snprintf(link.name, sizeof(link.name), "wl0");
	link.up = 1U;
	link.running = 1U;
	(void)snprintf(link.address, sizeof(link.address), "192.168.1.23");
	(void)snprintf(dns[0], sizeof(dns[0]), "192.168.1.1");
	mark = log_mark();
	damages = stub_damages;
	kwl_network_details(&server, &link, 1U, (const char (*)[KL_BACKEND_NETWORK_ADDRESS_MAX])dns, 1U);
	check(network_view.info_count > 2U && stub_damages > damages, "log: the details are read and drawn again");
	check(logged(mark, "KWL NETWORK info rows="), "log: their number is said");
	draw_popup();
	check(!logged(mark, "192.168.") && !logged(mark, "home-") && !logged(mark, "office") && !logged(mark, "info row "), "log: no name or address");
	kwl_status_panel_dismiss(&server, "test");
}

/* Runs the checks. */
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
	network_view.watch = (struct kl_backend_network *)&stub_model;
	kwl_status_panel_place(&server, KWL_PLANE_ANCHOR, 1700, 0, 120, 1900);

	test_left();
	test_right();
	test_head_and_act();
	test_field();
	test_lifecycle();
	test_keys();
	test_osk_keys();
	test_tick();
	test_wipe();
	test_reveal();
	test_answers();
	test_log_clean();

	if (test_failures != 0U) {
		(void)dprintf(test_output, "network-page-host-test: %u FAIL\n", test_failures);
		return 1;
	}
	(void)dprintf(test_output, "PASS\n");
	return 0;
}
