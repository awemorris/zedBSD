/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The security key dialog's picture (key-ask-picture.h).
 *
 * The key, its port and the hand are rounded boxes on a plane of 240 by 160,
 * scaled to the room the card gives.  The arrow and the USB mark are a
 * character and an icon of the atlas, so that no picture is loaded and no
 * shader added.  Each picture has a shape of its own (a finger on the key for
 * a touch, a key outside its port with an arrow for putting it in), not a
 * colour alone; the dark appearance turns the grey colours over and keeps the
 * gold and the blue.
 */

#include "glass.h"
#include "compose.h"

#include "userland/desktop/wayland/key-ask-picture.h"
#include "userland/desktop/wayland/key-states.h"

/* The plane the picture is drawn on, the widest it may be taken for, and the most it grows. */
#define KEY_PICTURE_WIDTH	240.0f
#define KEY_PICTURE_HEIGHT	160.0f
#define KEY_PICTURE_FIT		250.0f
#define KEY_PICTURE_GROWTH	1.25f

/* The plane's x that is put in the middle of the room: the key's in most pictures, the port's and the key's in INSERT. */
#define KEY_PICTURE_MIDDLE	97.0f
#define KEY_PICTURE_APART	132.0f

/* A scaled plane to draw on: the server and its commands, the plane's corner and the scale. */
struct key_picture {
	struct kwl_server *server;
	struct kwl_list *command;
	float x;
	float y;
	float scale;
};

/* The inks: the words, the key, its port, the metal of its plug, the gold, the ring around it, the hand. */
static const float key_picture_ink[4] = { 0.10f, 0.14f, 0.22f, 1.0f };
static const float key_picture_body[4] = { 0.24f, 0.29f, 0.38f, 1.0f };
static const float key_picture_port[4] = { 0.54f, 0.58f, 0.66f, 1.0f };
static const float key_picture_metal[4] = { 0.67f, 0.70f, 0.76f, 1.0f };
static const float key_picture_gold[4] = { 0.86f, 0.65f, 0.23f, 1.0f };
static const float key_picture_gold_light[4] = { 0.94f, 0.78f, 0.41f, 1.0f };
static const float key_picture_blue[4] = { 0.20f, 0.44f, 0.86f, 1.0f };
static const float key_picture_ring[4] = { 0.20f, 0.44f, 0.86f, 0.35f };
static const float key_picture_halo[4] = { 0.20f, 0.44f, 0.86f, 0.18f };
static const float key_picture_hole[4] = { 0.99f, 0.96f, 0.965f, 1.0f };
static const float key_picture_skin[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
static const float key_picture_nail[4] = { 0.875f, 0.898f, 0.933f, 1.0f };
static const float key_picture_white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

static void key_picture_box(const struct key_picture *picture, float x, float y, float width, float height, float radius, const float *ink);
static void key_picture_port_at(const struct key_picture *picture, float y, float height);
static void key_picture_key_at(const struct key_picture *picture, float x, float y, int out);
static void key_picture_disc_at(const struct key_picture *picture, float x, float y);
static void key_picture_hand_at(const struct key_picture *picture, float x, float y);
static void key_picture_usb_at(const struct key_picture *picture, float x, float y);

/* Draws a picture in the rectangle given. */
void
kwl_key_picture_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned picture,
	const int32_t *rect)
{
	struct key_picture plane;
	float scale;
	float other;
	float middle;
	float origin;
	int32_t width;

	/* Nothing to draw without a picture or a room. */
	if (picture == KWL_KEY_PICTURE_NONE || rect[2] <= 0 || rect[3] <= 0)
		return;

	/* As large as the room allows, but no more than the pictures grow. */
	scale = (float)rect[3] / KEY_PICTURE_HEIGHT;
	other = (float)rect[2] / KEY_PICTURE_FIT;
	if (other < scale)
		scale = other;
	if (scale > KEY_PICTURE_GROWTH)
		scale = KEY_PICTURE_GROWTH;

	/* The plane's point put in the middle of the room, which is nearer its right with a key apart from its port. */
	middle = KEY_PICTURE_MIDDLE;
	if (picture == KWL_KEY_PICTURE_INSERT || picture == KWL_KEY_PICTURE_REPLUG)
		middle = KEY_PICTURE_APART;

	/* The plane in the middle of the room's height. */
	plane.server = server;
	plane.command = command;
	plane.scale = scale;
	plane.x = (float)rect[0] + (float)rect[2] / 2.0f - middle * scale;
	plane.y = (float)rect[1] + ((float)rect[3] - KEY_PICTURE_HEIGHT * scale) / 2.0f;

	/* Two keys, each with a ring around its disc. */
	if (picture == KWL_KEY_PICTURE_TOUCH_MANY) {
		key_picture_port_at(&plane, 4.0f, 64.0f);
		key_picture_port_at(&plane, 80.0f, 64.0f);
		key_picture_usb_at(&plane, 24.0f, 20.0f);
		key_picture_usb_at(&plane, 24.0f, 96.0f);
		key_picture_key_at(&plane, 48.0f, 8.0f, 0);
		key_picture_key_at(&plane, 48.0f, 84.0f, 0);
		key_picture_box(&plane, 76.0f, 8.0f, 56.0f, 56.0f, 28.0f, key_picture_ring);
		key_picture_disc_at(&plane, 104.0f, 36.0f);
		key_picture_box(&plane, 76.0f, 84.0f, 56.0f, 56.0f, 28.0f, key_picture_ring);
		key_picture_disc_at(&plane, 104.0f, 112.0f);
		return;
	}

	/* One key with a finger on its disc. */
	if (picture == KWL_KEY_PICTURE_TOUCH) {
		key_picture_port_at(&plane, 4.0f, 112.0f);
		key_picture_key_at(&plane, 48.0f, 32.0f, 0);
		key_picture_box(&plane, 58.0f, 14.0f, 92.0f, 92.0f, 46.0f, key_picture_halo);
		key_picture_box(&plane, 72.0f, 28.0f, 64.0f, 64.0f, 32.0f, key_picture_ring);
		key_picture_disc_at(&plane, 104.0f, 60.0f);
		key_picture_hand_at(&plane, 104.0f, 62.0f);
		key_picture_usb_at(&plane, 25.0f, 28.0f);
		return;
	}

	/* A key beside its port, with an arrow into it. */
	if (picture == KWL_KEY_PICTURE_INSERT || picture == KWL_KEY_PICTURE_REPLUG) {
		key_picture_port_at(&plane, 24.0f, 112.0f);
		key_picture_key_at(&plane, 118.0f, 52.0f, 1);
		key_picture_disc_at(&plane, 174.0f, 80.0f);
		width = glass_text_width(server, SIZE_ICON, "\xe2\x86\x90");
		origin = plane.x + 66.0f * scale;
		glass_draw_text(server, command, SIZE_ICON, (int32_t)origin - width / 2, (int32_t)(plane.y + 80.0f * scale) + 12,
		    "\xe2\x86\x90", width, key_picture_blue);
		key_picture_usb_at(&plane, 25.0f, 48.0f);
		return;
	}

	/* A key in its port alone. */
	key_picture_port_at(&plane, 4.0f, 112.0f);
	key_picture_key_at(&plane, 48.0f, 32.0f, 0);
	key_picture_disc_at(&plane, 104.0f, 60.0f);
	key_picture_usb_at(&plane, 25.0f, 28.0f);
}

/* Draws a rounded box of the plane. */
static void
key_picture_box(
	const struct key_picture *picture,
	float x,
	float y,
	float width,
	float height,
	float radius,
	const float *ink)
{
	glass_draw_solid(
		picture->server,
		picture->command,
		picture->x + x * picture->scale,
		picture->y + y * picture->scale,
		width * picture->scale,
		height * picture->scale,
		radius * picture->scale,
		ink);
}

/* A port of the computer, and the slot the key's plug goes into. */
static void
key_picture_port_at(
	const struct key_picture *picture,
	float y,
	float height)
{
	key_picture_box(picture, 14.0f, y, 34.0f, height, 8.0f, key_picture_port);
	key_picture_box(picture, 41.0f, y + height / 2.0f - 19.0f, 7.0f, 38.0f, 2.0f, key_picture_ink);
}

/* A key: its body and the hole for a ring at its end, with its plug out at the left when it is not in a port. */
static void
key_picture_key_at(
	const struct key_picture *picture,
	float x,
	float y,
	int out)
{
	if (out) {
		key_picture_box(picture, x - 34.0f, y + 13.0f, 36.0f, 30.0f, 3.0f, key_picture_metal);
		key_picture_box(picture, x - 26.0f, y + 19.0f, 9.0f, 6.0f, 1.0f, key_picture_body);
		key_picture_box(picture, x - 26.0f, y + 31.0f, 9.0f, 6.0f, 1.0f, key_picture_body);
	}

	/* The body and the hole. */
	key_picture_box(picture, x, y, 132.0f, 56.0f, 14.0f, key_picture_body);
	key_picture_box(picture, x + 108.0f, y + 20.0f, 16.0f, 16.0f, 8.0f, key_picture_hole);
}

/* The gold part that is touched, centred on a point. */
static void
key_picture_disc_at(
	const struct key_picture *picture,
	float x,
	float y)
{
	key_picture_box(picture, x - 17.0f, y - 17.0f, 34.0f, 34.0f, 17.0f, key_picture_gold);
	key_picture_box(picture, x - 12.0f, y - 12.0f, 24.0f, 24.0f, 12.0f, key_picture_gold_light);
}

/* A hand pointing at a point: the outline first, the finger and the palm inside it, the nail and the creases. */
static void
key_picture_hand_at(
	const struct key_picture *picture,
	float x,
	float y)
{
	key_picture_box(picture, x - 19.0f, y + 44.0f, 86.0f, 56.0f, 22.0f, key_picture_ink);
	key_picture_box(picture, x - 19.0f, y - 8.0f, 38.0f, 90.0f, 19.0f, key_picture_ink);
	key_picture_box(picture, x - 16.0f, y + 47.0f, 80.0f, 50.0f, 19.0f, key_picture_skin);
	key_picture_box(picture, x - 16.0f, y - 5.0f, 32.0f, 84.0f, 16.0f, key_picture_skin);
	key_picture_box(picture, x - 10.0f, y + 1.0f, 20.0f, 20.0f, 9.0f, key_picture_nail);
	key_picture_box(picture, x + 15.0f, y + 47.0f, 3.0f, 18.0f, 1.5f, key_picture_ink);
	key_picture_box(picture, x + 31.0f, y + 47.0f, 3.0f, 16.0f, 1.5f, key_picture_ink);
	key_picture_box(picture, x + 47.0f, y + 49.0f, 3.0f, 14.0f, 1.5f, key_picture_ink);
}

/* The USB mark on a key, centred on a point. */
static void
key_picture_usb_at(
	const struct key_picture *picture,
	float x,
	float y)
{
	struct kwl_server *server;
	unsigned pixels;

	/* Only with the atlas the icon is in. */
	server = picture->server;
	if (server->compose == NULL || server->compose->glass == NULL)
		return;

	/* A square of 18 of the plane, the mark white on the key. */
	pixels = (unsigned)(18.0f * picture->scale + 0.5f);
	glass_draw_icon(
		server,
		picture->command,
		GLASS_ICON_USB,
		(int32_t)(picture->x + (x - 9.0f) * picture->scale),
		(int32_t)(picture->y + (y - 9.0f) * picture->scale),
		pixels,
		key_picture_white);
}
