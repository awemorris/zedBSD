/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the three top pages of the system indicator's popup
 * (userland/desktop/wayland/status-top.c, with the display's tile and light
 * box of status-display.c): their places, what they draw and what a press, a
 * drag or the wheel asks for.  The states of the network, Bluetooth, the
 * cloud, the sound, the displays, the input method, the recording, the power
 * and the notifications are stubs the cases set, and the drawing calls of
 * the glass are stubs that keep what they are asked to draw.
 *
 * The expected places are worked out by hand from the measures of the popup
 * (the comments show the arithmetic), not taken from what the code prints.
 * The stub text is eight units a byte wide, and the accent's stub writes the
 * part it was asked for into the colour.
 *
 * TEST_NETWORK and TEST_VOLUME build the checks of the two names the pages
 * ask of network.c and volume.c instead.
 */

#if defined(TEST_NETWORK)

#include "userland/desktop/wayland/network.c"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* The checks failed. */
static unsigned test_failures;

/* The words are as the source has them. */
const char *
kl_tr(
	const char *text)
{
	return text;
}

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
	(void)snprintf(text, size, "%.*s%s%s", (int)(place - format), format, value, place + 3);
	return 0;
}

/* Checks one thing. */
static void
check(
	int good,
	const char *what,
	const char *text)
{
	/* Counted when it fails. */
	if (!good)
		test_failures++;
	printf("%s: %s (%s)\n", good ? "ok" : "FAIL", what, text);
}

/* Runs the checks of the network's words for a tile. */
int
main(
	void)
{
	char text[128];

	/* A joined network: its name alone. */
	network_view.state.reachable = 1;
	network_view.state.wifi = KL_BACKEND_WIFI_CONNECTED;
	(void)snprintf(network_view.state.ssid, sizeof(network_view.state.ssid), "home-5g");
	kwl_network_tile_words(text, sizeof(text));
	check(strcmp(text, "home-5g") == 0, "joined: the network's name alone", text);

	/* Any other state reads as the switch's line. */
	network_view.state.wifi = KL_BACKEND_WIFI_OFF;
	kwl_network_tile_words(text, sizeof(text));
	check(strcmp(text, "Wi-Fi is off") == 0, "off: the state", text);
	network_view.state.wifi = KL_BACKEND_WIFI_CONNECTING;
	kwl_network_tile_words(text, sizeof(text));
	check(strcmp(text, "Connecting to home-5g...") == 0, "connecting: the state", text);

	/* A machine without a radio shows its cable. */
	network_view.state.wifi = KL_BACKEND_WIFI_ABSENT;
	(void)snprintf(network_view.state.wired, sizeof(network_view.state.wired), "ue0");
	kwl_network_tile_words(text, sizeof(text));
	check(strcmp(text, "Wired (ue0): connected") == 0, "no radio: the cable", text);

	/* The outcome. */
	if (test_failures != 0U)
		return 1;
	printf("PASS\n");
	return 0;
}

#elif defined(TEST_VOLUME)

#include "userland/desktop/wayland/volume.c"

#include <stdio.h>
#include <string.h>

/* The checks failed. */
static unsigned test_failures;

/* Checks one thing. */
static void
check(
	int good,
	const char *what,
	const char *text)
{
	/* Counted when it fails. */
	if (!good)
		test_failures++;
	printf("%s: %s (%s)\n", good ? "ok" : "FAIL", what, text);
}

/* Runs the checks of the sound's output name. */
int
main(
	void)
{
	char text[KL_BACKEND_AUDIO_NAME_MAX];
	int error;

	/* An input and an output share a number; the output is the one named. */
	volume_view.endpoint_count = 3U;
	volume_view.endpoints[0].id = 2U;
	volume_view.endpoints[0].kind = KL_BACKEND_AUDIO_KIND_INPUT;
	(void)snprintf(volume_view.endpoints[0].name, sizeof(volume_view.endpoints[0].name), "Microphone");
	volume_view.endpoints[1].id = 1U;
	volume_view.endpoints[1].kind = KL_BACKEND_AUDIO_KIND_OUTPUT;
	(void)snprintf(volume_view.endpoints[1].name, sizeof(volume_view.endpoints[1].name), "HDMI");
	volume_view.endpoints[2].id = 2U;
	volume_view.endpoints[2].kind = KL_BACKEND_AUDIO_KIND_OUTPUT;
	(void)snprintf(volume_view.endpoints[2].name, sizeof(volume_view.endpoints[2].name), "Speakers");

	/* The chosen output. */
	volume_view.state.output_id = 2U;
	error = kwl_volume_output_name(text, sizeof(text));
	check(error == 0 && strcmp(text, "Speakers") == 0, "the chosen output's name", text);

	/* No output chosen. */
	volume_view.state.output_id = 0U;
	(void)snprintf(text, sizeof(text), "old");
	error = kwl_volume_output_name(text, sizeof(text));
	check(error == ENOENT && text[0] == '\0', "no chosen output", text);

	/* A chosen one the service does not list. */
	volume_view.state.output_id = 7U;
	(void)snprintf(text, sizeof(text), "old");
	error = kwl_volume_output_name(text, sizeof(text));
	check(error == ENOENT && text[0] == '\0', "an output not listed", text);

	/* The outcome. */
	if (test_failures != 0U)
		return 1;
	printf("PASS\n");
	return 0;
}

#else

#include "userland/desktop/wayland/status-top.c"
#include "userland/desktop/wayland/status-draw.c"
#include "userland/desktop/wayland/status-rules.c"
#include "userland/desktop/wayland/status-display.c"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* The most drawing calls one case makes. */
#define TEST_DRAWN	128U

/* The most calls to the states' actions one case makes. */
#define TEST_CALLS	16U

/* What was asked of the glass. */
enum test_kind {
	TEST_SOLID,
	TEST_TEXT,
	TEST_CENTRED,
	TEST_ICON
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
	int32_t limit;
	unsigned size;
	unsigned icon;
	unsigned pixels;
};

/* The drawing calls of the case so far, and how many there were. */
static struct test_drawn test_drawn[TEST_DRAWN];
static unsigned test_draws;

/* What the pages asked for, one word each with its value, in order. */
static char test_calls[TEST_CALLS][64];
static unsigned test_call_count;

/* The state of every stub, set by each case. */
struct test_state {
	unsigned wifi_usable;
	unsigned wifi_on;
	const char *wifi_words;
	int bluetooth_width;
	unsigned bluetooth_usable;
	unsigned bluetooth_on;
	int cloud_width;
	unsigned cloud_on;
	unsigned cloud_alert;
	const char *cloud_words;
	const char *cloud_brief;
	unsigned volume;
	unsigned muted;
	int sound;
	const char *output;
	int32_t ime_width;
	unsigned phase;
	int percent;
	unsigned notices;
	unsigned displays;
	unsigned internal;
	unsigned light;
	int light_error;
	unsigned popup_slot;
	uint64_t now;
};

/* The state of the case. */
static struct test_state test_state;

/* The compositor the pages are drawn for. */
static struct kwl_server test_server;

/* The notifications, newest first, as the stub log gives them. */
static struct kwl_notification test_notices[5];

/* The timer the light's keeping armed, or NULL, and the time it is due. */
static struct kwl_timer *test_timer;
static uint64_t test_timer_at;

/* The model the stub log is asked of; only its address is used. */
static struct kwl_notify_model test_model;

/* A pane's list, as the frame keeps it. */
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

/* Keeps one call of the states' actions. */
static void
test_call(
	const char *word,
	unsigned value)
{
	if (test_call_count >= TEST_CALLS)
		return;
	(void)snprintf(test_calls[test_call_count], sizeof(test_calls[0]), "%s %u", word, value);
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
	(void)radius;
	drawn = test_record(TEST_SOLID, color);
	drawn->x = x;
	drawn->y = y;
	drawn->width = width;
	drawn->height = height;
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
	drawn->icon = icon;
	drawn->pixels = pixels;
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

/* Nothing of the pages asks for a hover. */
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

/* The words are as the source has them. */
const char *
kl_tr(
	const char *text)
{
	return text;
}

/* One or more. */
const char *
kl_trn(
	const char *one,
	const char *more,
	unsigned long number)
{
	if (number == 1UL)
		return one;
	return more;
}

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

	va_start(list, format);
	value = va_arg(list, const char *);
	va_end(list);
	place = strstr(format, "{1}");
	(void)snprintf(text, size, "%.*s%s%s", (int)(place - format), format, value, place + 3);
	return 0;
}

/* The network. */
void
kwl_network_panel_state(
	unsigned *usable,
	unsigned *on,
	char *text,
	size_t size)
{
	*usable = test_state.wifi_usable;
	*on = test_state.wifi_on;
	(void)snprintf(text, size, "%s", test_state.wifi_words);
}

void
kwl_network_tile_words(
	char *text,
	size_t size)
{
	(void)snprintf(text, size, "%s", test_state.wifi_words);
}

void
kwl_network_panel_switch(
	struct kwl_server *server)
{
	(void)server;
	test_call("wifi-switch", 0U);
}

/* Bluetooth. */
int
kwl_bluetooth_bar_width(
	void)
{
	return test_state.bluetooth_width;
}

void
kwl_bluetooth_panel_state(
	unsigned *usable,
	unsigned *on,
	char *text,
	size_t size)
{
	*usable = test_state.bluetooth_usable;
	*on = test_state.bluetooth_on;
	(void)snprintf(text, size, "%s", "On");
}

void
kwl_bluetooth_panel_switch(
	struct kwl_server *server)
{
	(void)server;
	test_call("bluetooth-switch", 0U);
}

/* The cloud. */
int
kwl_online_bar_width(
	struct kwl_server *server)
{
	(void)server;
	return test_state.cloud_width;
}

void
kwl_online_bar_panel_state(
	unsigned *usable,
	unsigned *on,
	unsigned *alert,
	char *text,
	size_t size)
{
	*usable = 1U;
	*on = test_state.cloud_on;
	*alert = test_state.cloud_alert;
	(void)snprintf(text, size, "%s", test_state.cloud_words);
}

void
kwl_online_bar_panel_brief(
	char *text,
	size_t size)
{
	(void)snprintf(text, size, "%s", test_state.cloud_brief);
}

void
kwl_online_bar_panel_switch(
	struct kwl_server *server)
{
	(void)server;
	test_call("cloud-switch", 0U);
}

/* The sound. */
void
kwl_volume_panel_state(
	unsigned *value,
	unsigned *muted,
	int *sound)
{
	*value = test_state.volume;
	*muted = test_state.muted;
	*sound = test_state.sound;
}

int
kwl_volume_output_name(
	char *text,
	size_t size)
{
	text[0] = '\0';
	if (test_state.output == NULL)
		return ENOENT;
	(void)snprintf(text, size, "%s", test_state.output);
	return 0;
}

void
kwl_volume_panel_mute(
	struct kwl_server *server)
{
	(void)server;
	test_call("mute", 0U);
}

void
kwl_volume_panel_slide(
	struct kwl_server *server,
	unsigned value,
	unsigned final)
{
	(void)server;
	if (final != 0U)
		test_call("final", value);
	else
		test_call("step", value);
}

/* The input method. */
int32_t
kwl_ime_indicator_width(
	struct kwl_server *server)
{
	(void)server;
	return test_state.ime_width;
}

int
kwl_ime_panel_label(
	struct kwl_server *server,
	char *label,
	size_t size)
{
	(void)server;
	(void)snprintf(label, size, "%s", "JA");
	return 1;
}

void
kwl_ime_panel_next(
	struct kwl_server *server)
{
	(void)server;
	test_call("ime-next", 0U);
}

/* The recording. */
unsigned
kwl_record_phase(
	void)
{
	return test_state.phase;
}

void
kwl_record_toggle(
	struct kwl_server *server,
	const char *why)
{
	(void)server;
	test_call(why, 1U);
}

/* The power. */
const char *
kwl_power_menu_strategy_label(
	void)
{
	return "Balanced";
}

/* The notifications. */
struct kwl_notify_model *
kwl_notify_model(
	void)
{
	return &test_model;
}

size_t
kwl_notify_log(
	const struct kwl_notify_model *model,
	const struct kwl_notification **log,
	size_t capacity)
{
	size_t index;

	(void)model;
	for (index = 0; index < test_state.notices && index < capacity; index++)
		log[index] = &test_notices[index];
	return test_state.notices;
}

/* The frame. */
void
kwl_status_panel_go(
	struct kwl_server *server,
	enum kwl_status_page page)
{
	(void)server;
	test_call("go", (unsigned)page);
}

void
kwl_status_panel_dismiss(
	struct kwl_server *server,
	const char *via)
{
	(void)server;
	test_call(via, 2U);
}

/* The displays shown: the built-in panel at 150% on the anchor, then an outside one at 100%. */
size_t
kwl_displays_briefs(
	struct kwl_server *server,
	struct kwl_display_brief *briefs,
	size_t capacity)
{
	size_t index;

	(void)server;
	for (index = 0U; index < test_state.displays && index < capacity; index++) {
		memset(&briefs[index], 0, sizeof(briefs[index]));
		briefs[index].key = index == 0U ? "a:edp:1" : "b:dp:2";
		briefs[index].internal = index == 0U ? test_state.internal : 0U;
		briefs[index].slot = (unsigned)index;
		briefs[index].scale = index == 0U ? 150U : 100U;
	}

	return index;
}

/* The panel's light. */
int
kwl_displays_light(
	struct kwl_server *server,
	unsigned *percent)
{
	(void)server;
	if (test_state.light_error != 0)
		return test_state.light_error;
	*percent = test_state.light;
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
	if (final != 0U)
		test_call("light-final", percent);
	else
		test_call("light-step", percent);
	return 0;
}

unsigned
kwl_status_panel_open_output(
	void)
{
	return test_state.popup_slot;
}

/* The clock and the timers. */
uint64_t
kwl_milliseconds(
	void)
{
	return test_state.now;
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

/* A machine with everything, sound on at 40. */
static void
reset(
	void)
{
	memset(&test_state, 0, sizeof(test_state));
	test_state.wifi_usable = 1U;
	test_state.wifi_on = 1U;
	test_state.wifi_words = "home-5g";
	test_state.bluetooth_width = 20;
	test_state.bluetooth_usable = 1U;
	test_state.bluetooth_on = 1U;
	test_state.cloud_width = 1;
	test_state.cloud_on = 1U;
	test_state.cloud_words = "Synced";
	test_state.cloud_brief = "";
	test_state.volume = 40U;
	test_state.sound = 1;
	test_state.output = "Speakers";
	test_state.ime_width = 24;
	test_state.phase = KWL_RECORD_IDLE;
	test_state.percent = 82;
	test_server.power.percent = test_state.percent;
	test_server.dirty = 0U;
	test_draws = 0U;
	test_call_count = 0U;

	/* No display shown unless a case says so, and no light held. */
	test_state.internal = 1U;
	test_state.light = 78U;
	test_state.now = 1000U;
	test_timer = NULL;
	memset(&display_view, 0, sizeof(display_view));
	memset(&display_keep_timer, 0, sizeof(display_keep_timer));
}

/* Lays a pane of a page out as the frame does. */
static void
lay(
	const struct kwl_status_page_ops *ops,
	unsigned pane,
	int32_t width)
{
	test_list.count = 0U;
	test_list.height = 0;
	ops->layout(&test_server, pane, width, &test_list);
}

/* Draws a pane as the frame does, its contents' origin at 100, 200. */
static void
draw(
	const struct kwl_status_page_ops *ops,
	unsigned pane,
	int32_t width)
{
	struct kwl_status_area area;

	area.x = 100;
	area.y = 200;
	area.width = width;
	area.top = 200;
	area.height = 1000;
	test_draws = 0U;
	ops->draw(&test_server, NULL, pane, &area, &test_list);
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

/* Finds a drawn text, or NULL. */
static const struct test_drawn *
text_of(
	const char *text)
{
	unsigned index;

	for (index = 0U; index < test_draws; index++) {
		if ((test_drawn[index].kind == TEST_TEXT || test_drawn[index].kind == TEST_CENTRED) &&
		    strcmp(test_drawn[index].text, text) == 0)
			return &test_drawn[index];
	}

	return NULL;
}

/* Finds a drawn icon, or NULL. */
static const struct test_drawn *
icon_of(
	unsigned icon)
{
	unsigned index;

	for (index = 0U; index < test_draws; index++) {
		if (test_drawn[index].kind == TEST_ICON && test_drawn[index].icon == icon)
			return &test_drawn[index];
	}

	return NULL;
}

/* Tells whether a drawn text stands at x and its baseline, with this limit. */
static int
text_at(
	const char *text,
	float x,
	float baseline,
	int32_t limit)
{
	const struct test_drawn *drawn;

	drawn = text_of(text);
	if (drawn == NULL)
		return 0;
	if (drawn->x != x || drawn->y != baseline || drawn->limit != limit)
		return 0;
	return 1;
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

/* Tells whether a drawn thing has a colour of the page's (ink, soft or warning) at an alpha. */
static int
coloured(
	const struct test_drawn *drawn,
	const float *colour,
	float alpha)
{
	if (drawn == NULL)
		return 0;
	if (drawn->color[0] != colour[0] || drawn->color[1] != colour[1] || drawn->color[2] != colour[2])
		return 0;
	return drawn->color[3] > alpha - 0.001f && drawn->color[3] < alpha + 0.001f;
}

/* Presses an item of the list, x from its left. */
static void
press(
	const struct kwl_status_page_ops *ops,
	const char *name,
	int32_t x)
{
	const struct kwl_status_item *item;

	test_call_count = 0U;
	item = item_of(name);
	if (item == NULL)
		return;
	ops->act(&test_server, item, x);
}

/* Tells whether what the pages asked for is these calls. */
static int
called(
	const char *first,
	const char *second)
{
	unsigned count;

	count = 0U;
	if (first != NULL)
		count++;
	if (second != NULL)
		count++;
	if (test_call_count != count)
		return 0;
	if (first != NULL && strcmp(test_calls[0], first) != 0)
		return 0;
	if (second != NULL && strcmp(test_calls[1], second) != 0)
		return 0;
	return 1;
}

/* Gives "go <page>" as the calls keep it. */
static const char *
go_to(
	unsigned page)
{
	static char words[32];

	(void)snprintf(words, sizeof(words), "go %u", page);
	return words;
}

/* What the pages are. */
static void
case_pages(
	void)
{
	const struct kwl_status_page_ops *pages[4];
	unsigned index;

	pages[0] = &kwl_status_controls_page;
	pages[1] = &kwl_status_news_page;
	pages[2] = &kwl_status_more_page;
	pages[3] = &kwl_status_news_alone_page;
	check(strcmp(pages[0]->word, "controls") == 0 && pages[0]->split == KWL_STATUS_ONE && pages[0]->cards == 0U, "controls: word, one pane, no card");
	check(strcmp(pages[1]->word, "news") == 0 && pages[1]->split == KWL_STATUS_HALF && pages[1]->cards == 1U, "news: word, halves, cards");
	check(strcmp(pages[2]->word, "more") == 0 && pages[2]->split == KWL_STATUS_ONE && pages[2]->cards == 0U, "more: word, one pane, no card");
	check(strcmp(pages[3]->word, "news") == 0 && pages[3]->split == KWL_STATUS_ONE && pages[3]->cards == 1U, "news alone: word, one pane, card");
	check(strcmp(pages[0]->title(), "Controls") == 0, "controls: title");
	check(strcmp(pages[1]->title(), "Cloud and Notifications") == 0, "news: title");
	check(strcmp(pages[2]->title(), "More") == 0, "more: title");
	check(strcmp(pages[3]->title(), "Notifications") == 0, "news alone: title");
	for (index = 0U; index < 4U; index++)
		check(pages[index]->settings == NULL, "a top page names no page of Settings");
}

/* The controls of a machine with everything, 568 wide. */
static void
case_controls_full(
	void)
{
	const struct kwl_status_item *item;

	reset();
	lay(&kwl_status_controls_page, 0U, 568);

	/* Three tiles: (568 - 2*10) / 3 = 182, the last 568 - 2*192 = 184. */
	check(test_list.count == 9U, "nine places");
	check(item_is(0U, "wifi", 0, 0, 182, 106), "the Wi-Fi tile");
	check(item_is(1U, "wifi-more", 138, 0, 44, 44), "its corner");
	check(item_is(2U, "bluetooth", 192, 0, 182, 106), "the Bluetooth tile");
	check(item_is(3U, "bluetooth-more", 330, 0, 44, 44), "its corner");
	check(item_is(4U, "cloud", 384, 0, 184, 106), "the cloud tile");
	check(item_is(5U, "cloud-more", 524, 0, 44, 44), "its corner");

	/* The sound's box 10 below the tiles: y = 116, its track at 116 + 54 = 170, 568 - 28 = 540 wide. */
	check(item_is(6U, "mute", 0, 116, 44, 44), "the mute button");
	check(item_is(7U, "sound-more", 44, 116, 524, 44), "the rest of the upper line");
	check(item_is(8U, "volume", 14, 170, 540, 28), "the track");
	item = item_of("volume");
	check(item != NULL && item->flags == (KWL_STATUS_ITEM_SLIDER | KWL_STATUS_ITEM_WHEEL), "the track is a slider whose wheel is the page's");
	item = item_of("wifi");
	check(item != NULL && item->radius == KWL_STATUS_CARD_RADIUS, "a tile's corners are the card's");
	check(test_list.height == 210, "106 + 10 + 94 high");

	/* The lit Wi-Fi tile: the accent's card, its icon at 12 and words in the accent's ink. */
	draw(&kwl_status_controls_page, 0U, 568);
	check(test_drawn[0].kind == TEST_SOLID && test_drawn[0].x == 100.0f && test_drawn[0].width == 182.0f && accent(&test_drawn[0], KWL_ACCENT_FILL, 1.0f), "a lit card is the accent's fill");
	check(icon_of(GLASS_ICON_WIFI_4) != NULL && icon_of(GLASS_ICON_WIFI_4)->x == 112.0f && icon_of(GLASS_ICON_WIFI_4)->y == 212.0f && accent(icon_of(GLASS_ICON_WIFI_4), KWL_ACCENT_INK, 1.0f), "its icon");
	check(text_at("Wi-Fi", 112.0f, 266.0f, 158) && accent(text_of("Wi-Fi"), KWL_ACCENT_INK, 1.0f), "its name");
	check(text_at("home-5g", 112.0f, 288.0f, 158) && accent(text_of("home-5g"), KWL_ACCENT_INK, 0.85f), "its state");
	check(text_at("\xe2\x80\xba", 260.0f, 228.0f, 44) && accent(text_of("\xe2\x80\xba"), KWL_ACCENT_INK, 1.0f), "its corner's mark");
	check(text_at("Bluetooth", 304.0f, 266.0f, 158), "Bluetooth's name");
	check(icon_of(GLASS_ICON_BLUETOOTH) != NULL && icon_of(GLASS_ICON_CLOUD) != NULL, "the other icons");
	check(text_at("Cloud", 496.0f, 266.0f, 160), "the cloud's name");

	/* The sound's upper line: the speaker, "Volume", the output and the mark; the slider on its track. */
	check(icon_of(GLASS_ICON_VOLUME_2) != NULL && icon_of(GLASS_ICON_VOLUME_2)->x == 110.0f && icon_of(GLASS_ICON_VOLUME_2)->y == 326.0f && accent(icon_of(GLASS_ICON_VOLUME_2), KWL_ACCENT_TEXT, 1.0f), "the speaker");
	check(text_of("Volume") != NULL && coloured(text_of("Volume"), kwl_status_ink, 1.0f), "the box's name");
	check(text_of("Speakers") != NULL && coloured(text_of("Speakers"), kwl_status_soft, 1.0f), "the output's name");
}

/* A machine without Bluetooth, the cloud, a battery or an input method. */
static void
case_controls_bare(
	void)
{
	reset();
	test_state.bluetooth_width = 0;
	test_state.cloud_width = 0;
	test_state.ime_width = 0;
	test_server.power.percent = -1;
	lay(&kwl_status_controls_page, 0U, 568);
	check(test_list.count == 5U, "five places");
	check(item_is(0U, "wifi", 0, 0, 568, 106), "one tile takes the width");
	check(item_is(1U, "wifi-more", 524, 0, 44, 44), "its corner");
	check(item_is(2U, "mute", 0, 116, 44, 44), "the sound below");
	check(item_is(4U, "volume", 14, 170, 540, 28), "the track");
}

/* A machine without a radio: the cable's tile opens the page. */
static void
case_controls_no_radio(
	void)
{
	reset();
	test_state.wifi_usable = 0U;
	test_state.wifi_on = 0U;
	test_state.wifi_words = "Wired (ue0): connected";
	lay(&kwl_status_controls_page, 0U, 568);
	draw(&kwl_status_controls_page, 0U, 568);
	check(text_of("Network") != NULL && text_of("Wi-Fi") == NULL, "no radio: named Network");
	check(coloured(text_of("Network"), kwl_status_ink, 0.45f), "its name is faint");
	check(coloured(text_of("Wired (ue0): connected"), kwl_status_soft, 0.45f), "its state is faint");
	check(accent(icon_of(GLASS_ICON_WIRED), KWL_ACCENT_TEXT, 0.45f), "the cable's icon, faint");
	check(test_drawn[0].color[0] == 1.0f && test_drawn[0].color[3] > 0.9f, "the card is not faint");
	press(&kwl_status_controls_page, "wifi", 10);
	check(called(go_to(KWL_STATUS_WIFI), NULL), "a press opens the page");
}

/* Presses on the tiles and their corners. */
static void
case_controls_act(
	void)
{
	reset();
	lay(&kwl_status_controls_page, 0U, 568);
	press(&kwl_status_controls_page, "wifi", 10);
	check(called("wifi-switch 0", NULL), "Wi-Fi's switch");
	check(test_server.dirty != 0U, "the switch is shown at once");
	press(&kwl_status_controls_page, "bluetooth", 10);
	check(called("bluetooth-switch 0", NULL), "Bluetooth's switch");
	press(&kwl_status_controls_page, "cloud", 10);
	check(called("cloud-switch 0", NULL), "the cloud's switch");
	press(&kwl_status_controls_page, "wifi-more", 10);
	check(called(go_to(KWL_STATUS_WIFI), NULL), "the Wi-Fi page");
	press(&kwl_status_controls_page, "bluetooth-more", 10);
	check(called(go_to(KWL_STATUS_BLUETOOTH), NULL), "the Bluetooth page");
	press(&kwl_status_controls_page, "cloud-more", 10);
	check(called(go_to(KWL_STATUS_CLOUD), NULL), "the cloud page");
	press(&kwl_status_controls_page, "mute", 10);
	check(called("mute 0", NULL), "mute");
	press(&kwl_status_controls_page, "sound-more", 10);
	check(called(go_to(KWL_STATUS_SOUND), NULL), "the sound page");

	/* A tile that is not there any more does nothing: the second place now names the cloud. */
	test_state.bluetooth_width = 0;
	press(&kwl_status_controls_page, "bluetooth", 10);
	check(called(NULL, NULL), "a tile gone in between does nothing");

	/* A radio that cannot be switched any more opens its page. */
	reset();
	lay(&kwl_status_controls_page, 0U, 568);
	test_state.bluetooth_usable = 0U;
	press(&kwl_status_controls_page, "bluetooth", 10);
	check(called(go_to(KWL_STATUS_BLUETOOTH), NULL), "the state is read again at the press");
}

/* The slider and the wheel. */
static void
case_controls_sound(
	void)
{
	const struct kwl_status_item *item;

	reset();
	lay(&kwl_status_controls_page, 0U, 568);

	/* The knob's middle travels 540 - 28 = 512; x = 14 + 256 is the middle. */
	item = item_of("volume");
	if (item == NULL) {
		check(0, "the track is there");
		return;
	}

	test_call_count = 0U;
	kwl_status_controls_page.slide(&test_server, item, 270, 0U);
	check(called("step 50", NULL), "a drag's step");
	test_call_count = 0U;
	kwl_status_controls_page.slide(&test_server, item, 270, 1U);
	check(called("final 50", NULL), "a drag's end");

	/* Five a step, kept within 0 and 100, over each of the box's three places. */
	test_state.volume = 98U;
	test_call_count = 0U;
	kwl_status_controls_page.wheel(&test_server, item, 1);
	check(called("final 100", NULL), "up from 98 stops at 100");
	test_state.volume = 2U;
	test_call_count = 0U;
	item = item_of("mute");
	kwl_status_controls_page.wheel(&test_server, item, -1);
	check(called("final 0", NULL), "down from 2 stops at 0");
	test_state.volume = 40U;
	test_call_count = 0U;
	item = item_of("sound-more");
	kwl_status_controls_page.wheel(&test_server, item, 2);
	check(called("final 50", NULL), "two steps up are ten");
	test_call_count = 0U;
	item = item_of("wifi");
	kwl_status_controls_page.wheel(&test_server, item, 2);
	check(called(NULL, NULL), "the wheel over a tile does nothing");

	/* Muted, without an output named, and without sound. */
	test_state.muted = 1U;
	lay(&kwl_status_controls_page, 0U, 568);
	draw(&kwl_status_controls_page, 0U, 568);
	check(text_of("Muted") != NULL && icon_of(GLASS_ICON_VOLUME_MUTED) != NULL, "muted");
	test_state.muted = 0U;
	test_state.output = NULL;
	draw(&kwl_status_controls_page, 0U, 568);
	check(text_of("40%") != NULL, "without an output: the volume");
	test_state.sound = 0;
	draw(&kwl_status_controls_page, 0U, 568);
	check(text_of("No sound") != NULL, "no sound");
}

/* Long words. */
static void
case_controls_words(
	void)
{
	reset();
	test_state.wifi_words = "a network with a very long name indeed";
	test_state.cloud_words = "Syncing 124 of 200 files now";
	test_state.cloud_brief = "62%";
	lay(&kwl_status_controls_page, 0U, 568);
	draw(&kwl_status_controls_page, 0U, 568);
	check(text_at("a network with a very long name indeed", 112.0f, 288.0f, 158), "a long network name is cut at the tile");
	check(text_at("62%", 496.0f, 288.0f, 160) && text_of("Syncing 124 of 200 files now") == NULL, "the cloud's shorter words");

	/* No shorter form: the words as they are. */
	test_state.cloud_brief = "";
	draw(&kwl_status_controls_page, 0U, 568);
	check(text_of("Syncing 124 of 200 files now") != NULL, "no shorter form");

	/* An alert: its icon and the words' colour. */
	test_state.cloud_on = 0U;
	test_state.cloud_alert = 1U;
	test_state.cloud_words = "Failed";
	draw(&kwl_status_controls_page, 0U, 568);
	check(icon_of(GLASS_ICON_CLOUD_ALERT) != NULL && coloured(text_of("Failed"), kwl_status_warning, 1.0f), "an alert");
}

/* The narrow popup: two columns. */
static void
case_controls_narrow(
	void)
{
	reset();
	lay(&kwl_status_controls_page, 0U, 352);

	/* (352 - 10) / 2 = 171; the third tile on a second row, 106 + 10 = 116; the box at 232. */
	check(item_is(0U, "wifi", 0, 0, 171, 106), "first tile");
	check(item_is(2U, "bluetooth", 181, 0, 171, 106), "second tile");
	check(item_is(4U, "cloud", 0, 116, 171, 106), "third tile on the next row");
	check(item_is(6U, "mute", 0, 232, 44, 44), "the sound below two rows");
	check(item_is(7U, "sound-more", 44, 232, 308, 44), "its upper line");
	check(item_is(8U, "volume", 14, 286, 324, 28), "its track");
	check(test_list.height == 326, "two rows of tiles and the box");
}

/* The display's tile, and the light's box beside the sound's. */
static void
case_controls_display(
	void)
{
	const struct kwl_status_item *item;

	reset();
	test_state.displays = 2U;
	lay(&kwl_status_controls_page, 0U, 568);

	/* Four tiles: (568 - 3*10) / 4 = 134, the last 568 - 3*144 = 136. */
	check(test_list.count == 12U, "twelve places");
	check(item_is(0U, "wifi", 0, 0, 134, 106) && item_is(4U, "cloud", 288, 0, 134, 106), "the tiles narrow to four");
	check(item_is(6U, "display", 432, 0, 136, 106), "the display tile, with no corner");

	/* The two boxes: (568 - 10) / 2 = 279, the light's from 289; both 94 high at y = 116. */
	check(item_is(7U, "mute", 0, 116, 44, 44) && item_is(8U, "sound-more", 44, 116, 235, 44), "the sound's upper line");
	check(item_is(9U, "volume", 14, 170, 251, 28), "the sound's track");
	check(item_is(10U, "brightness-more", 289, 116, 279, 44), "the light's upper line");
	check(item_is(11U, "brightness", 303, 170, 251, 28), "the light's track");
	item = item_of("brightness");
	check(item != NULL && item->flags == (KWL_STATUS_ITEM_SLIDER | KWL_STATUS_ITEM_WHEEL), "the light's track is a slider that takes the wheel");
	check(test_list.height == 210, "106 + 10 + 94 high");

	/* The tile's words, unlit; its mark like a corner's, 22 left of the tile's right edge. */
	draw(&kwl_status_controls_page, 0U, 568);
	check(text_of("Display") != NULL && coloured(text_of("Display"), kwl_status_ink, 1.0f), "the display tile's name, unlit");
	check(text_of("Scale 150%") != NULL && icon_of(GLASS_ICON_MONITOR) != NULL, "the scale of the display the popup is on");

	/* The light's box at 389, 316: the sun at 10, the name at 48, the value before the mark. */
	check(icon_of(GLASS_ICON_SUN) != NULL && icon_of(GLASS_ICON_SUN)->x == 399.0f && icon_of(GLASS_ICON_SUN)->y == 326.0f, "the sun");
	check(text_of("Brightness") != NULL && text_of("Brightness")->x == 437.0f && text_of("Brightness")->y == 344.0f, "the box's name");
	check(text_of("78%") != NULL && text_of("78%")->x == 598.0f && coloured(text_of("78%"), kwl_status_soft, 1.0f), "the light's value");

	/* On the other output the tile says that display's scale. */
	test_state.popup_slot = 1U;
	draw(&kwl_status_controls_page, 0U, 568);
	check(text_of("Scale 100%") != NULL, "the popup's display's scale");
	test_state.popup_slot = 0U;

	/* Presses: the tile and the light's line open the page. */
	press(&kwl_status_controls_page, "display", 10);
	check(called(go_to(KWL_STATUS_DISPLAY), NULL), "the display tile opens the page");
	press(&kwl_status_controls_page, "brightness-more", 10);
	check(called(go_to(KWL_STATUS_DISPLAY), NULL), "the light's line opens the page");
	press(&kwl_status_controls_page, "sound-more", 10);
	check(called(go_to(KWL_STATUS_SOUND), NULL), "the sound page still");

	/* A drag of the light: the ends of the knob's way, 14 and 251 - 14 = 237, are 0 and 100; only the end keeps it. */
	item = item_of("brightness");
	if (item == NULL) {
		check(0, "the light's track is there");
		return;
	}

	test_call_count = 0U;
	kwl_status_controls_page.slide(&test_server, item, 14, 0U);
	check(called("light-step 0", NULL), "a drag's step sets the light only");
	test_call_count = 0U;
	kwl_status_controls_page.slide(&test_server, item, 237, 1U);
	check(called("light-final 100", NULL), "the drag's end keeps it");

	/* The wheel: five a step, not kept until 400 ms after the last one, going on from the value asked for. */
	test_state.now = 5000U;
	test_call_count = 0U;
	kwl_status_controls_page.wheel(&test_server, item, 1);
	check(called("light-step 83", NULL) && test_timer != NULL && test_timer_at == 5400U, "a step up from 78, kept later");
	test_state.now = 5100U;
	test_call_count = 0U;
	item = item_of("brightness-more");
	kwl_status_controls_page.wheel(&test_server, item, -1);
	check(called("light-step 78", NULL) && test_timer_at == 5500U, "the next step from the value asked for");
	test_call_count = 0U;
	if (test_timer != NULL)
		test_timer->fire(&test_server, test_timer);
	check(called("light-final 78", NULL), "kept once the wheel stops");

	/* Past the ends. */
	test_state.now = 9000U;
	test_state.light = 98U;
	test_call_count = 0U;
	kwl_status_controls_page.wheel(&test_server, item, 1);
	check(called("light-step 100", NULL), "up from 98 stops at 100");
	test_state.now = 20000U;
	test_state.light = 3U;
	test_call_count = 0U;
	kwl_status_controls_page.wheel(&test_server, item, -1);
	check(called("light-step 0", NULL), "down from 3 stops at 0");

	/* No light that can be set: the sound takes the width. */
	reset();
	test_state.displays = 2U;
	test_state.light_error = ENOTSUP;
	lay(&kwl_status_controls_page, 0U, 568);
	check(test_list.count == 10U && item_is(9U, "volume", 14, 170, 540, 28), "without a light the sound is full width");
	reset();
	test_state.displays = 1U;
	test_state.internal = 0U;
	lay(&kwl_status_controls_page, 0U, 568);
	check(test_list.count == 10U && item_of("brightness") == NULL, "an outside display has no light box");

	/* The narrow popup: four tiles in two rows, then the light under the sound. */
	reset();
	test_state.displays = 1U;
	lay(&kwl_status_controls_page, 0U, 352);
	check(item_is(6U, "display", 181, 116, 171, 106), "the display tile on the second row");
	check(item_is(9U, "volume", 14, 286, 324, 28), "the sound full width");
	check(item_is(10U, "brightness-more", 0, 336, 352, 44) && item_is(11U, "brightness", 14, 390, 324, 28), "the light under it");
	check(test_list.height == 430, "two rows and two boxes");
}

/* The more page. */
static void
case_more(
	void)
{
	reset();
	lay(&kwl_status_more_page, 0U, 568);
	check(test_list.count == 3U, "three tiles, no corners");
	check(item_is(0U, "input", 0, 0, 182, 106) && item_is(1U, "record", 192, 0, 182, 106) && item_is(2U, "battery", 384, 0, 184, 106), "input, recording and power mode");
	check(test_list.height == 106, "one row");

	/* The input method's letters stand where an icon does; the power tile opens a page. */
	draw(&kwl_status_more_page, 0U, 568);
	check(text_of("JA") != NULL && text_of("JA")->x == 112.0f && text_of("JA")->size == SIZE_TITLE, "the language's letters");
	check(text_of("Input") != NULL && text_of("Press to change") != NULL, "the input tile's words");
	check(text_of("Screen Recording") != NULL && text_of("Press to start") != NULL && icon_of(GLASS_ICON_RECORD) != NULL, "the recording tile");
	check(text_of("Power Mode") != NULL && text_of("Balanced") != NULL && icon_of(GLASS_ICON_POWER_MODE) != NULL, "the power tile");
	check(text_of("\xe2\x80\xba") != NULL && text_of("\xe2\x80\xba")->x == 646.0f, "only the power tile has the mark");

	press(&kwl_status_more_page, "input", 10);
	check(called("ime-next 0", NULL), "the next language");
	press(&kwl_status_more_page, "record", 10);
	check(called("item 2", "status 1"), "the popup goes, then the recording starts");
	press(&kwl_status_more_page, "battery", 10);
	check(called(go_to(KWL_STATUS_POWER), NULL), "the power page");

	/* The recording's phases. */
	test_state.phase = KWL_RECORD_RUNNING;
	draw(&kwl_status_more_page, 0U, 568);
	check(text_of("Press to stop") != NULL && accent(text_of("Screen Recording"), KWL_ACCENT_INK, 1.0f), "running: lit, press to stop");
	press(&kwl_status_more_page, "record", 10);
	check(called("item 2", "status 1"), "running: a press stops it");
	test_state.phase = KWL_RECORD_COUNTING;
	draw(&kwl_status_more_page, 0U, 568);
	check(text_of("Press to stop") != NULL, "counting: press to stop");
	test_state.phase = KWL_RECORD_SAVING;
	draw(&kwl_status_more_page, 0U, 568);
	check(text_of("Saving the recording\xe2\x80\xa6") != NULL && coloured(text_of("Screen Recording"), kwl_status_ink, 0.45f), "saving: faint");
	press(&kwl_status_more_page, "record", 10);
	check(called(NULL, NULL), "saving: a press does nothing");

	/* Without an input method and a battery: the recording alone. */
	reset();
	test_state.ime_width = 0;
	test_server.power.percent = -1;
	lay(&kwl_status_more_page, 0U, 568);
	check(test_list.count == 1U && item_is(0U, "record", 0, 0, 568, 106), "the recording alone");
}

/* The second page. */
static void
case_news(
	void)
{
	unsigned index;

	reset();
	lay(&kwl_status_news_page, 0U, 266);
	check(test_list.count == 1U && item_is(0U, "cloud-more", 0, 0, 266, 86) && test_list.height == 86, "the cloud's pane is one place");
	test_state.cloud_alert = 1U;
	test_state.cloud_words = "Failed";
	draw(&kwl_status_news_page, 0U, 266);
	check(icon_of(GLASS_ICON_CLOUD) != NULL && icon_of(GLASS_ICON_CLOUD)->pixels == 20U && accent(icon_of(GLASS_ICON_CLOUD), KWL_ACCENT_TEXT, 1.0f), "the cloud's head icon");
	check(text_of("Cloud") != NULL && text_of("Cloud")->size == SIZE_TITLE, "the cloud's head");
	check(text_of("Failed") != NULL && text_of("Failed")->y == 258.0f && coloured(text_of("Failed"), kwl_status_warning, 1.0f), "an alert's words, at 58");
	press(&kwl_status_news_page, "cloud-more", 10);
	check(called(go_to(KWL_STATUS_CLOUD), NULL), "the cloud page");

	/* No notification. */
	reset();
	lay(&kwl_status_news_page, 1U, 266);
	check(test_list.count == 1U && item_is(0U, "notifications", 0, 0, 266, 38) && test_list.height == 86, "no notification: the head alone");
	draw(&kwl_status_news_page, 1U, 266);
	check(text_of("Notifications") != NULL && text_of("No notifications") != NULL && text_of("No notifications")->y == 258.0f && coloured(text_of("No notifications"), kwl_status_soft, 1.0f), "none said at 58");
	check(icon_of(GLASS_ICON_BELL) != NULL && accent(icon_of(GLASS_ICON_BELL), KWL_ACCENT_TEXT, 1.0f), "the bell");

	/* Five notifications, the newest three shown; the third has no application's name. */
	memset(test_notices, 0, sizeof(test_notices));
	for (index = 0U; index < 5U; index++) {
		(void)snprintf(test_notices[index].app, sizeof(test_notices[index].app), "App%u", index);
		(void)snprintf(test_notices[index].title, sizeof(test_notices[index].title), "Title%u", index);
		(void)snprintf(test_notices[index].body, sizeof(test_notices[index].body), "Body%u\nMore", index);
	}

	test_notices[2].app[0] = '\0';
	test_state.notices = 5U;
	lay(&kwl_status_news_page, 1U, 266);
	check(test_list.count == 4U && item_is(1U, "notice", 0, 38, 266, 48) && item_is(3U, "notice", 0, 134, 266, 48) && test_list.height == 182, "three rows of 48");
	check(test_list.items[3].index == 2U, "the row's number");
	draw(&kwl_status_news_page, 1U, 266);
	check(text_of("5 notifications") != NULL, "the count");
	check(text_of("App0") != NULL && text_of("App0")->y == 257.0f && coloured(text_of("App0"), kwl_status_ink, 1.0f), "the application's name");
	check(text_of("Title0") != NULL && text_of("Title0")->y == 276.0f && coloured(text_of("Title0"), kwl_status_soft, 1.0f), "the title below");
	check(text_of("Title2") != NULL && text_of("Title2")->y == 353.0f && coloured(text_of("Title2"), kwl_status_ink, 1.0f), "no application: the title first");
	check(text_of("Body2") != NULL && text_of("Body2")->y == 372.0f, "then the body's first line");
	check(text_of("App3") == NULL && text_of("Title3") == NULL, "no fourth row");
	press(&kwl_status_news_page, "notice", 10);
	check(called(go_to(KWL_STATUS_NOTIFICATIONS), NULL), "a row opens the page");
	press(&kwl_status_news_page, "notifications", 10);
	check(called(go_to(KWL_STATUS_NOTIFICATIONS), NULL), "the head opens the page");

	/* One notification. */
	test_state.notices = 1U;
	lay(&kwl_status_news_page, 1U, 266);
	draw(&kwl_status_news_page, 1U, 266);
	check(text_of("1 notification") != NULL && test_list.height == 86, "one notification");

	/* Without cloud storage the notifications take the page. */
	test_state.notices = 5U;
	lay(&kwl_status_news_alone_page, 0U, 556);
	check(test_list.count == 4U && item_is(0U, "notifications", 0, 0, 556, 38) && test_list.height == 182, "the page alone");
	draw(&kwl_status_news_alone_page, 0U, 556);
	check(text_of("5 notifications") != NULL, "its count");
	press(&kwl_status_news_alone_page, "notice", 10);
	check(called(go_to(KWL_STATUS_NOTIFICATIONS), NULL), "its rows open the page");
}

/* Runs the cases. */
int
main(
	void)
{
	case_pages();
	case_controls_full();
	case_controls_bare();
	case_controls_no_radio();
	case_controls_act();
	case_controls_sound();
	case_controls_words();
	case_controls_narrow();
	case_controls_display();
	case_more();
	case_news();

	/* The outcome. */
	printf("status-top host test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	printf("PASS\n");
	return 0;
}

#endif
