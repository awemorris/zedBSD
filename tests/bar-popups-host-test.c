/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for bar popup mutual exclusion, pill toggle, bar-press
 * dismissal, per-output retreat dismissal, and Esc release suppression.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. -Iapps/keiland/include \
 *    -Iuserland/desktop/wayland tests/bar-popups-host-test.c \
 *    userland/desktop/wayland/status-panel.c -lm -o <out> && <out>
 */

#include "glass.h"
#include "ime.h"
#include "notify-view.h"
#include "record.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int stub_network_open;
static unsigned stub_network_output;
static int stub_bluetooth_open;
static unsigned stub_bluetooth_output;
static int stub_volume_open;
static unsigned stub_volume_output;
static int stub_arrange_open;
static unsigned stub_arrange_output;
static int stub_notify_log_open;

static int32_t stub_island_x;
static int32_t stub_island_top;
static int stub_island_placed;

int
kwl_network_is_open(void)
{
	return stub_network_open;
}

void
kwl_network_dismiss(struct kwl_server *server, const char *via)
{
	(void)server;
	(void)via;
	stub_network_open = 0;
}

unsigned
kwl_network_open_output(void)
{
	return stub_network_open ? stub_network_output : KWL_PLANE_SLOTS;
}

int
kwl_bluetooth_is_open(void)
{
	return stub_bluetooth_open;
}

void
kwl_bluetooth_dismiss(struct kwl_server *server, const char *via)
{
	(void)server;
	(void)via;
	stub_bluetooth_open = 0;
}

unsigned
kwl_bluetooth_open_output(void)
{
	return stub_bluetooth_open ? stub_bluetooth_output : KWL_PLANE_SLOTS;
}

int
kwl_volume_is_open(void)
{
	return stub_volume_open;
}

void
kwl_volume_dismiss(struct kwl_server *server, const char *via)
{
	(void)server;
	(void)via;
	stub_volume_open = 0;
}

unsigned
kwl_volume_open_output(void)
{
	return stub_volume_open ? stub_volume_output : KWL_PLANE_SLOTS;
}

void
kwl_arrange_menu_dismiss(struct kwl_server *server, const char *via)
{
	(void)server;
	(void)via;
	stub_arrange_open = 0;
}

unsigned
kwl_arrange_menu_open_output(void)
{
	return stub_arrange_open ? stub_arrange_output : KWL_PLANE_SLOTS;
}

void
kwl_notify_log_show(struct kwl_server *server)
{
	(void)server;
	stub_notify_log_open = 1;
}

size_t
kwl_notify_log_length(void)
{
	return 0U;
}

void
kwl_notify_log_dismiss(struct kwl_server *server, const char *via)
{
	(void)server;
	(void)via;
	stub_notify_log_open = 0;
}

void
kwl_volume_panel_state(unsigned *value, unsigned *muted, int *sound)
{
	if (value != NULL)
		*value = 50U;
	if (muted != NULL)
		*muted = 0U;
	if (sound != NULL)
		*sound = 1;
}

void
kwl_volume_panel_slide(struct kwl_server *server, unsigned value, unsigned final)
{
	(void)server;
	(void)value;
	(void)final;
}

void
kwl_volume_panel_mute(struct kwl_server *server)
{
	(void)server;
}

void
kwl_network_panel_state(unsigned *usable, unsigned *on, char *text, size_t size)
{
	if (usable != NULL)
		*usable = 1U;
	if (on != NULL)
		*on = 1U;
	if (text != NULL && size > 0U)
		text[0] = '\0';
}

void
kwl_network_panel_switch(struct kwl_server *server)
{
	(void)server;
}

void
kwl_network_panel_open(struct kwl_server *server, unsigned slot)
{
	(void)server;
	stub_network_open = 1;
	stub_network_output = slot;
}

void
kwl_bluetooth_panel_state(unsigned *usable, unsigned *on, char *text, size_t size)
{
	if (usable != NULL)
		*usable = 1U;
	if (on != NULL)
		*on = 0U;
	if (text != NULL && size > 0U)
		text[0] = '\0';
}

void
kwl_bluetooth_panel_switch(struct kwl_server *server)
{
	(void)server;
}

void
kwl_bluetooth_panel_open(struct kwl_server *server, unsigned slot)
{
	(void)server;
	stub_bluetooth_open = 1;
	stub_bluetooth_output = slot;
}

unsigned
kwl_recording_bar_state(
	void)
{
	/* Nothing is recorded. */
	return 0U;
}

int
kwl_bluetooth_bar_width(void)
{
	return 20;
}

int
kwl_online_bar_width(struct kwl_server *server)
{
	(void)server;
	return 0;
}

void
kwl_online_bar_panel_state(unsigned *usable, unsigned *on, unsigned *alert, char *text, size_t size)
{
	if (usable != NULL)
		*usable = 0U;
	if (on != NULL)
		*on = 0U;
	if (alert != NULL)
		*alert = 0U;
	if (text != NULL && size > 0U)
		text[0] = '\0';
}

void
kwl_online_bar_panel_switch(struct kwl_server *server)
{
	(void)server;
}

void
kwl_online_bar_panel_open(struct kwl_server *server, unsigned slot)
{
	(void)server;
	(void)slot;
}

int
kwl_cloud_is_open(void)
{
	return 0;
}

unsigned
kwl_cloud_open_output(void)
{
	return KWL_PLANE_SLOTS;
}

void
kwl_cloud_dismiss(struct kwl_server *server, const char *via)
{
	(void)server;
	(void)via;
}

/* Nothing is recorded, and the panel's row starts nothing. */
unsigned
kwl_record_phase(void)
{
	return KWL_RECORD_IDLE;
}

void
kwl_record_toggle(struct kwl_server *server, const char *why)
{
	(void)server;
	(void)why;
}

/* Reports whether the notifications' log is open. */
int
kwl_notify_log_showing(void)
{
	return stub_notify_log_open;
}

/* The screen recording's panel is never open here. */
int
kwl_record_panel_is_open(void)
{
	return 0;
}

unsigned
kwl_record_panel_open_output(void)
{
	return KWL_PLANE_SLOTS;
}

void
kwl_record_panel_dismiss(struct kwl_server *server, const char *via)
{
	(void)server;
	(void)via;
}

int
kwl_ime_indicator_width(struct kwl_server *server)
{
	(void)server;
	return 24;
}

int
kwl_ime_panel_label(struct kwl_server *server, char *text, size_t size)
{
	(void)server;
	if (text != NULL && size > 0U)
		text[0] = '\0';
	return 0;
}

void
kwl_ime_panel_next(struct kwl_server *server)
{
	(void)server;
}

int
kwl_input_alt_held(const struct kwl_server *server)
{
	(void)server;
	return 0;
}

int
kwl_output_rect(struct kwl_server *server, unsigned slot, struct kwl_plane_rect *rect)
{
	(void)server;
	(void)slot;
	rect->x = 0;
	rect->y = 0;
	rect->width = 1920U;
	rect->height = 1080U;
	return 1;
}

void
kwl_plane_place(struct kwl_plane_places *places, unsigned slot, int32_t x, int32_t y)
{
	(void)places;
	(void)slot;
	stub_island_x = x;
	stub_island_top = y;
	stub_island_placed = 1;
}

int
kwl_plane_placed(const struct kwl_plane_places *places, unsigned slot, int32_t *x, int32_t *y)
{
	(void)places;
	(void)slot;
	if (!stub_island_placed)
		return 0;
	if (x != NULL)
		*x = stub_island_x;
	if (y != NULL)
		*y = stub_island_top;
	return 1;
}

void
kwl_accent_colour(const struct kwl_server *server, int dark_ground, unsigned part, float alpha, float *out)
{
	(void)server;
	(void)dark_ground;
	(void)part;
	(void)alpha;
	if (out != NULL) {
		out[0] = 0.0f;
		out[1] = 0.0f;
		out[2] = 0.0f;
		out[3] = 1.0f;
	}
}

unsigned
kwl_accent_as_is(struct kwl_server *server)
{
	(void)server;
	return 0U;
}

void
kwl_accent_done(struct kwl_server *server, unsigned previous)
{
	(void)server;
	(void)previous;
}

int
kwl_text_width(const struct kwl_server *server, const char *text, int size, int bold)
{
	(void)server;
	(void)text;
	(void)size;
	(void)bold;
	return 40;
}

int
kwl_list_add_rect(struct kwl_list *list, int32_t x, int32_t y, int32_t width, int32_t height, uint32_t colour)
{
	(void)list;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	(void)colour;
	return 0;
}

int
kwl_list_add_round(struct kwl_list *list, int32_t x, int32_t y, int32_t width, int32_t height, float radius, uint32_t colour)
{
	(void)list;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	(void)radius;
	(void)colour;
	return 0;
}

int
kwl_list_add_text(struct kwl_list *list, int32_t x, int32_t y, const char *text, int size, int bold, uint32_t colour)
{
	(void)list;
	(void)x;
	(void)y;
	(void)text;
	(void)size;
	(void)bold;
	(void)colour;
	return 0;
}

int
kwl_list_add_icon(struct kwl_list *list, int32_t x, int32_t y, unsigned icon, int size, uint32_t colour)
{
	(void)list;
	(void)x;
	(void)y;
	(void)icon;
	(void)size;
	(void)colour;
	return 0;
}

void
glass_shape_init(struct glass_shape *shape, float x, float y, float width, float height)
{
	(void)shape;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
}

void
glass_shape_draw(struct kwl_server *server, struct kwl_list *command, const struct glass_shape *shape)
{
	(void)server;
	(void)command;
	(void)shape;
}

void
glass_draw_solid(struct kwl_server *server, struct kwl_list *command, float x, float y, float width, float height, float radius, const float *color)
{
	(void)server;
	(void)command;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	(void)radius;
	(void)color;
}

int32_t
glass_text_width(struct kwl_server *server, enum glass_size size, const char *text)
{
	(void)server;
	(void)size;
	(void)text;
	return 40;
}

void
glass_draw_text(struct kwl_server *server, struct kwl_list *command, enum glass_size size, int32_t x, int32_t baseline, const char *text, int32_t limit, const float *color)
{
	(void)server;
	(void)command;
	(void)size;
	(void)x;
	(void)baseline;
	(void)text;
	(void)limit;
	(void)color;
}

void
glass_draw_text_centred(struct kwl_server *server, struct kwl_list *command, enum glass_size size, int32_t centre, int32_t baseline, const char *text, int32_t limit, const float *color)
{
	(void)server;
	(void)command;
	(void)size;
	(void)centre;
	(void)baseline;
	(void)text;
	(void)limit;
	(void)color;
}

/* The panel's other neighbours, which these checks do not reach. */
void
glass_draw_icon(struct kwl_server *server, struct kwl_list *command, unsigned icon, int32_t x, int32_t y, unsigned pixels, const float *color)
{
	(void)server;
	(void)command;
	(void)icon;
	(void)x;
	(void)y;
	(void)pixels;
	(void)color;
}

void
kwl_glass_raise(struct kwl_server *server, struct kwl_object *surface)
{
	(void)server;
	(void)surface;
}

void
kwl_overlay_box_add_shadowed(struct kwl_overlay_box *box, int32_t x, int32_t y, uint32_t width, uint32_t height, int32_t drop, int32_t margin)
{
	(void)box;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	(void)drop;
	(void)margin;
}

int
kwl_spawn(struct kwl_server *server, const char *command, kwl_spawn_fn *then, void *context)
{
	(void)server;
	(void)command;
	(void)then;
	(void)context;
	return 0;
}

void
kwl_volume_panel_open(struct kwl_server *server, unsigned slot)
{
	(void)server;
	(void)slot;
}

void
kwl_power_menu_open(struct kwl_server *server, unsigned slot)
{
	(void)server;
	(void)slot;
}

void
kwl_power_menu_dismiss(struct kwl_server *server, const char *via)
{
	(void)server;
	(void)via;
}

int
kwl_power_menu_is_open(void)
{
	return 0;
}

unsigned
kwl_power_menu_open_output(void)
{
	return KWL_PLANE_SLOTS;
}

const char *
kl_tr(const char *msgid)
{
	return msgid;
}

const char *
kl_trn(const char *singular, const char *plural, unsigned long count)
{
	return count == 1UL ? singular : plural;
}

int
kl_tr_format(char *out, size_t size, const char *pattern, ...)
{
	/* The words themselves are not looked at here. */
	return snprintf(out, size, "%s", pattern);
}

int
main(void)
{
	struct kwl_server server;
	int taken;

	memset(&server, 0, sizeof(server));
	kwl_status_panel_place(&server, 0U, 1700, 0, 120, 1900);

	/* (a) Wi-Fi menu is open; clicking the pill closes it, returns 1, and leaves panel closed. */
	stub_network_open = 1;
	stub_network_output = 0U;
	server.pointer_output = 0U;
	server.pointer_x = 1750;
	server.pointer_y = 10;
	taken = kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 1U);
	assert(taken == 1);
	assert(stub_network_open == 0);
	assert(kwl_status_panel_is_open() == 0);

	/* (b) Wi-Fi menu is open; opening volume dismisses Wi-Fi. */
	stub_network_open = 1;
	stub_network_output = 0U;
	kwl_bar_popups_dismiss(&server, KWL_BAR_POPUP_VOLUME, "other");
	assert(stub_network_open == 0);

	/* (c) slot 1 popup closes on dismiss_output(1); slot 0 popup remains. */
	stub_network_open = 1;
	stub_network_output = 0U;
	stub_volume_open = 1;
	stub_volume_output = 1U;
	kwl_bar_popups_dismiss_output(&server, 1U, "retreat");
	assert(stub_volume_open == 0);
	assert(stub_network_open == 1);
	stub_network_open = 0;

	/* (d) Press on bar outside the pill dismisses open popup and returns 0. */
	stub_bluetooth_open = 1;
	stub_bluetooth_output = 0U;
	server.pointer_output = 0U;
	server.pointer_x = 100;
	server.pointer_y = 10;
	taken = kwl_bar_popups_bar_press(&server, KWL_BUTTON_LEFT, 1U);
	assert(taken == 0);
	assert(stub_bluetooth_open == 0);

	/* (e) Esc press on open status panel suppresses the matching Esc release once. */
	server.pointer_x = 1750;
	server.pointer_y = 10;
	taken = kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 1U);
	assert(taken == 1);
	assert(kwl_status_panel_is_open() == 1);
	taken = kwl_status_panel_key(&server, 1U, 1U);
	assert(taken == 1);
	assert(kwl_status_panel_is_open() == 0);
	assert(kwl_bar_popups_take_esc_release(1U, 0U) == 1);
	assert(kwl_bar_popups_take_esc_release(1U, 0U) == 0);

	printf("bar-popups-host-test: PASS\n");
	return 0;
}
