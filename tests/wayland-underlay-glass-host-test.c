/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what the compositor draws over a video below the
 * desktop (userland/desktop/wayland/glass.c, plain-bar.c, compose.c), with
 * lavapipe:
 * the display shows the desktop's picture over the video by its
 * premultiplied alpha, so a menu drawn over the punched hole (cleared to
 * nothing) must give, over the video, the same picture as the menu drawn
 * over the composed video; its glass samples the blurred wallpaper, not
 * what lies under it.  And the solid look's menu and the plain look's bar
 * and menu cover the hole wholly (alpha 1).  And the punch of a window's
 * picture writes only the pixels its rounded box covers wholly, at 100 %
 * and at 150 %, a sheet's top corners square.  And the box given for what
 * is drawn at the pointer (a drag's icon or badge, its mark, the cursor) is
 * the rectangle of the pixels its drawing writes.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -Iapps/keiland/include \
 *    -Ibuild/keiland-linux/include -no-pie -Wl,--unresolved-symbols=ignore-all \
 *    tests/wayland-underlay-glass-host-test.c userland/desktop/wayland/shm.c \
 *    userland/desktop/wayland/compose-bind.c userland/desktop/wayland/draw-list.c \
 *    userland/desktop/wayland/batch.c userland/desktop/wayland/glass-map.c \
 *    userland/desktop/wayland/secret-log.c \
 *    userland/desktop/wayland/shell.c userland/desktop/wayland/cursor.c \
 *    userland/desktop/wayland/viewport.c userland/desktop/wayland/theme.c \
 *    userland/desktop/wayland/bridge.c userland/desktop/wayland/overlay.c \
 *    userland/desktop/wayland/overlay-state.c userland/desktop/wayland/objects.c \
 *    userland/desktop/wayland/system-dialog.c \
 *    -lvulkan -lm -pthread -o <out> && <out>
 */

#include "userland/desktop/wayland/compose.c"
#include "userland/desktop/wayland/glass.c"
#include "userland/desktop/wayland/plain-bar.c"

#include <stdlib.h>

/* The size of the picture drawn into, and of the wallpaper's and atlas's images. */
#define TARGET_SIZE	64U
#define IMAGE_SIZE	4U

/* The wallpaper's colour, as the bytes B, G, R. */
#define TEXEL_BLUE	200U
#define TEXEL_GREEN	120U
#define TEXEL_RED	40U

/* Stops the run when a Vulkan call fails: nothing after it can be checked. */
#define MUST(call) must((call), #call, __LINE__)

/* What a check draws over the cleared target. */
enum drawing {
	DRAW_MENU,
	DRAW_PLAIN_BAR,
	DRAW_PUNCH,
	DRAW_POINTER
};

/* The punch a check draws: the window's place, its radius and raise, and the video's place. */
struct punch {
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
	float radius;
	float raise;
	int32_t video_x;
	int32_t video_y;
	uint32_t video_width;
	uint32_t video_height;
};

/* What is at the pointer in a check: the pointer's place between units, the scale, and what is shown. */
struct pointer_case {
	const char *what;
	int32_t x;
	int32_t y;
	int32_t fraction;
	unsigned scale120;
	unsigned glass;
	unsigned dragging;
	unsigned icon;
	unsigned state;
	unsigned cursor;
	unsigned shape;
	unsigned plane_shown;
	unsigned exact;
};

/* The compositor's state the shapes are drawn with. */
static struct kwl_server server;
static struct kwl_compose compose;
static struct kwl_glass glass;

/* The punch drawn, and the image punched: every texel of one colour. */
static const struct punch *punching;
static struct kwl_import picture;

/* The target drawn into: its pass, image, framebuffer, and the buffer the pixels are read through. */
static VkRenderPass target_pass;
static VkImage target;
static VkImageView target_view;
static VkFramebuffer framebuffer;
static VkBuffer readback;
static VkDeviceMemory readback_memory;
static uint8_t *pixels;

/* The command buffer of one check. */
static VkCommandBuffer command;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void must(VkResult result, const char *what, int line);
static void check(int condition, const char *name);
static void setup(void);
static void setup_target(void);
static uint32_t memory_for(uint32_t bits, VkMemoryPropertyFlags wanted);
static void make_image(struct kwl_import *image);
static void draw(enum drawing drawing, const float *ground);
static void draw_menu(struct kwl_list *list);
static const uint8_t *pixel(uint32_t x, uint32_t y);
static void case_menu_over_hole(void);
static void case_solid_covers(void);
static void case_plain_covers(void);
static void case_punch_corners(void);
static void punch_case(const char *what, const struct punch *punch, unsigned scale120);
static int punch_expected(const struct punch *punch, unsigned scale120, uint32_t x, uint32_t y);
static float snapped(float logical, unsigned scale120);
static void case_pointer_box(void);
static void pointer_box(const struct pointer_case *pointer);

/* The fence type the backend's frames use (glass.c's users do not reach it). */
VkExternalFenceHandleTypeFlagBits
kl_backend_gpu_frame_fence_type(
	void)
{
	/* No export. */
	return (VkExternalFenceHandleTypeFlagBits)0;
}

/* The admin action's dialog does not show. */
int
kwl_admin_ask_showing(
	void)
{
	/* Not shown. */
	return 0;
}

/* Nor does the security key's. */
int
kwl_key_ask_showing(
	void)
{
	/* Not shown. */
	return 0;
}

/* No game fills the output. */
int
kwl_scanout_cursor_hidden(
	struct kwl_server *owner)
{
	(void)owner;

	/* The cursor shows. */
	return 0;
}

/* The presses' log is not under test: the option alone decides a frame's line. */
int
kwl_log_frames(
	struct kwl_server *server)
{
	return server->log_frames != 0U;
}

/* No screen recording's area covers the display. */
int
kwl_record_panel_covers(
	void)
{
	/* Not covered. */
	return 0;
}

/* Nothing secret is typed here. */
int
kwl_input_secret(
	struct kwl_server *server)
{
	(void)server;
	return 0;
}

/* Nothing secret is on the screen here. */
int
kwl_pointer_hidden(
	struct kwl_server *server)
{
	(void)server;
	return 0;
}

int
main(
	void)
{
	setup();
	case_menu_over_hole();
	case_solid_covers();
	case_plain_covers();
	case_punch_corners();
	case_pointer_box();
	printf("wayland-underlay-glass-host-test: %u checks, %u failures\n", checks, failures);
	return failures != 0U;
}

/*
 * The glass look's menu over the hole, then over the video, composed: the
 * picture over the video is the hole's plus the video where its alpha lets
 * it through.
 */
static void
case_menu_over_hole(
	void)
{
	static const float video[4] = { 0.8f, 0.3f, 0.1f, 1.0f };
	static const float nothing[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	static const uint32_t points[5][2] = { { 32U, 32U }, { 17U, 32U }, { 12U, 50U }, { 46U, 46U }, { 2U, 2U } };
	uint8_t hole[5][4];
	const uint8_t *out;
	unsigned index;
	unsigned channel;
	int wanted;
	int near;
	char name[160];
	float under;

	server.glass = 1U;
	server.glass_solid = 0U;
	draw(DRAW_MENU, nothing);
	for (index = 0U; index < 5U; index++)
		memcpy(hole[index], pixel(points[index][0], points[index][1]), 4U);
	draw(DRAW_MENU, video);
	for (index = 0U; index < 5U; index++) {
		out = pixel(points[index][0], points[index][1]);
		near = 1;
		for (channel = 0U; channel < 3U; channel++) {
			/* The target's bytes are B, G, R. */
			under = video[2U - channel] * 255.0f;
			wanted = (int)((float)hole[index][channel] + under * (float)(255 - hole[index][3]) / 255.0f + 0.5f);
			if (abs((int)out[channel] - wanted) > 2)
				near = 0;
		}
		snprintf(name, sizeof(name), "menu over the hole at %u,%u: %u %u %u, hole %u %u %u alpha %u",
		    points[index][0], points[index][1], out[0], out[1], out[2], hole[index][0], hole[index][1], hole[index][2], hole[index][3]);
		check(near, name);
	}

	/* The points are what they are meant to be: the glass, partly clear, the shadow and nothing. */
	check(hole[0][3] == 255U, "the glass covers the hole with the wallpaper, as it covers the video composed");
	check(hole[3][3] > 0U && hole[3][3] < 255U, "the glass's rounded corner lets a part through");
	check(hole[2][3] > 0U && hole[2][3] < 100U, "the shadow darkens the hole a little");
	check(hole[4][3] == 0U, "outside the menu the hole stays");
}

/* The solid look's menu over the hole covers it wholly, in both appearances. */
static void
case_solid_covers(
	void)
{
	static const float nothing[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	unsigned dark;

	server.glass = 1U;
	server.glass_solid = 1U;
	for (dark = 0U; dark < 2U; dark++) {
		server.dark = dark;
		draw(DRAW_MENU, nothing);
		check(pixel(32U, 32U)[3] == 255U, "the solid menu covers the hole");
		check(pixel(17U, 32U)[3] == 255U, "the solid menu's edge covers the hole");
		check(pixel(2U, 2U)[3] == 0U, "outside the solid menu the hole stays");
	}
	server.glass_solid = 0U;
	server.dark = 0U;
}

/* The plain look's bar and a menu of its text resources cover the hole wholly, in both appearances. */
static void
case_plain_covers(
	void)
{
	static const float nothing[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	unsigned dark;

	server.glass = 0U;
	glass.lite = 1U;
	for (dark = 0U; dark < 2U; dark++) {
		server.dark = dark;
		draw(DRAW_PLAIN_BAR, nothing);
		check(pixel(32U, KWL_PLAIN_BAR_HEIGHT / 2U)[3] == 255U, "the plain bar covers the hole");
		check(pixel(32U, KWL_PLAIN_BAR_HEIGHT - 1U)[3] == 255U, "the plain bar's foot covers the hole");
		check(pixel(32U, TARGET_SIZE - 2U)[3] == 0U, "under the plain bar the hole stays");
		draw(DRAW_MENU, nothing);
		check(pixel(32U, 32U)[3] == 255U, "a plain menu covers the hole");
	}
	server.dark = 0U;
	glass.lite = 0U;
}

/* The punch keeps the window's rounded corners, at 100 % and 150 %, and a sheet's top ones square. */
static void
case_punch_corners(
	void)
{
	static const struct punch window = { 8, 8, 48U, 44U, 14.0f, 0.0f, 0, 0, 64U, 64U };
	static const struct punch sheet = { 8, 8, 48U, 44U, 14.0f, 28.0f, 0, 0, 64U, 64U };
	static const struct punch part = { 8, 8, 48U, 44U, 14.0f, 0.0f, 10, 12, 20U, 48U };
	static const struct punch square = { 8, 8, 48U, 44U, 0.0f, 0.0f, 0, 0, 64U, 64U };
	static const struct punch scaled = { 4, 4, 34U, 30U, 9.0f, 0.0f, 0, 0, 64U, 64U };

	punch_case("a window", &window, KWL_SCALE_ONE);
	punch_case("a sheet", &sheet, KWL_SCALE_ONE);
	punch_case("a video in part of a window", &part, KWL_SCALE_ONE);
	punch_case("a square window", &square, KWL_SCALE_ONE);
	punch_case("a window at 150 %", &scaled, 180U);
	server.scale120 = 0U;
	server.pixel_width = 0U;
	server.pixel_height = 0U;
	server.overlay_active = 0U;
	server.overlay_below = 0U;
}

/* Every pixel of one punch over a red ground: the image where it is to be written, the ground elsewhere. */
static void
punch_case(
	const char *what,
	const struct punch *punch,
	unsigned scale120)
{
	static const float red[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
	const uint8_t *out;
	uint32_t x;
	uint32_t y;
	unsigned wrong;
	unsigned written;
	int wanted;
	int got;
	char name[160];

	server.scale120 = scale120;
	server.pixel_width = TARGET_SIZE;
	server.pixel_height = TARGET_SIZE;
	server.overlay_active = 1U;
	server.overlay_below = 1U;
	server.overlay_log_x = punch->video_x;
	server.overlay_log_y = punch->video_y;
	server.overlay_log_w = punch->video_width;
	server.overlay_log_h = punch->video_height;
	punching = punch;
	draw(DRAW_PUNCH, red);

	wrong = 0U;
	written = 0U;
	for (y = 0U; y < TARGET_SIZE; y++) {
		for (x = 0U; x < TARGET_SIZE; x++) {
			out = pixel(x, y);
			got = out[0] == TEXEL_BLUE && out[1] == TEXEL_GREEN && out[2] == TEXEL_RED;
			wanted = punch_expected(punch, scale120, x, y);
			written += (unsigned)wanted;
			if (got != wanted)
				wrong++;
		}
	}
	snprintf(name, sizeof(name), "the punch of %s: %u pixels wrong, %u to be written", what, wrong, written);
	check(wrong == 0U && written > 0U, name);
}

/*
 * Whether the punch writes a pixel: its centre in the window's place and
 * the video's, and the window's rounded box covering it wholly (the shader's
 * signed distance -0.5 or less).
 */
static int
punch_expected(
	const struct punch *punch,
	unsigned scale120,
	uint32_t x,
	uint32_t y)
{
	float left;
	float top;
	float right;
	float bottom;
	float box_top;
	float px;
	float py;
	float radius;
	float half_width;
	float half_height;
	float qx;
	float qy;
	float distance;

	px = (float)x + 0.5f;
	py = (float)y + 0.5f;
	left = snapped((float)punch->x, scale120);
	right = snapped((float)(punch->x + (int32_t)punch->width), scale120);
	top = snapped((float)punch->y, scale120);
	bottom = snapped((float)(punch->y + (int32_t)punch->height), scale120);
	box_top = snapped((float)punch->y - punch->raise, scale120);
	if (px < left || px > right || py < top || py > bottom)
		return 0;
	if (px < snapped((float)punch->video_x, scale120) ||
	    px > snapped((float)(punch->video_x + (int32_t)punch->video_width), scale120) ||
	    py < snapped((float)punch->video_y, scale120) ||
	    py > snapped((float)(punch->video_y + (int32_t)punch->video_height), scale120))
		return 0;

	radius = punch->radius * (float)scale120 / (float)KWL_SCALE_ONE;
	half_width = (right - left) * 0.5f;
	half_height = (bottom - box_top) * 0.5f;
	qx = fabsf(px - (left + half_width)) - half_width + radius;
	qy = fabsf(py - (box_top + half_height)) - half_height + radius;
	distance = sqrtf(fmaxf(qx, 0.0f) * fmaxf(qx, 0.0f) + fmaxf(qy, 0.0f) * fmaxf(qy, 0.0f)) + fminf(fmaxf(qx, qy), 0.0f) - radius;

	/* A pixel exactly at -0.5 is covered wholly. */
	return distance <= -0.4999f;
}

/* The pixel a logical position is shown at. */
static float
snapped(
	float logical,
	unsigned scale120)
{
	return floorf(logical * (float)scale120 / (float)KWL_SCALE_ONE + 0.5f);
}

/* The box of what is drawn at the pointer, for each kind of it, against its drawing. */
static void
case_pointer_box(
	void)
{
	static const struct pointer_case pointers[] = {
		/* what, place, between units, scale, glass, dragging, icon, state, cursor (1 the arrow, 2 a client's), shape, plane shown, exact */
		{ "the arrow", 20, 24, 0, KWL_SCALE_ONE, 1U, 0U, 0U, 0U, 1U, 0U, 0U, 1U },
		{ "the arrow between units", 20, 24, 96, 180U, 1U, 0U, 0U, 0U, 1U, 0U, 0U, 0U },
		{ "a shape with its hotspot", 40, 40, 0, KWL_SCALE_ONE, 1U, 0U, 0U, 0U, 1U, 1U, 0U, 1U },
		{ "a client's cursor", 30, 30, 0, KWL_SCALE_ONE, 1U, 0U, 0U, 0U, 2U, 0U, 0U, 1U },
		{ "a client's cursor on the plain look", 30, 30, 0, KWL_SCALE_ONE, 0U, 0U, 0U, 0U, 2U, 0U, 0U, 1U },
		{ "a cursor on its plane", 30, 30, 0, KWL_SCALE_ONE, 1U, 0U, 0U, 0U, 1U, 0U, 1U, 1U },
		{ "no cursor", 30, 30, 0, KWL_SCALE_ONE, 1U, 0U, 0U, 0U, 0U, 0U, 0U, 1U },
		{ "a drag's badge", 10, 12, 0, KWL_SCALE_ONE, 1U, 1U, 0U, KWL_DND_STATE_MOVE, 0U, 0U, 0U, 1U },
		{ "a drag's badge and the copy mark", 10, 12, 0, KWL_SCALE_ONE, 1U, 1U, 0U, KWL_DND_STATE_COPY, 0U, 0U, 0U, 1U },
		{ "a drag's badge and arrow", 10, 12, 0, KWL_SCALE_ONE, 1U, 1U, 0U, KWL_DND_STATE_NEUTRAL, 1U, 0U, 0U, 1U },
		{ "a drag's badge at 150 %", 6, 7, 0, 180U, 1U, 1U, 0U, KWL_DND_STATE_REFUSED, 0U, 0U, 0U, 0U },
		{ "a drag's icon", 30, 30, 0, KWL_SCALE_ONE, 1U, 1U, 1U, KWL_DND_STATE_MOVE, 0U, 0U, 0U, 1U },
		{ "a drag's icon and the ask mark", 20, 20, 0, KWL_SCALE_ONE, 1U, 1U, 1U, KWL_DND_STATE_ASK, 0U, 0U, 0U, 1U },
		{ "a drag's icon and the refused mark", 20, 20, 0, KWL_SCALE_ONE, 1U, 1U, 1U, KWL_DND_STATE_REFUSED, 1U, 0U, 0U, 1U },
		{ "a drag's icon on the plain look", 20, 20, 0, KWL_SCALE_ONE, 0U, 1U, 1U, KWL_DND_STATE_COPY, 0U, 0U, 0U, 1U },
		{ "a drag without an icon on the plain look", 20, 20, 0, KWL_SCALE_ONE, 0U, 1U, 0U, KWL_DND_STATE_COPY, 0U, 0U, 0U, 1U }
	};
	size_t index;

	for (index = 0U; index < sizeof(pointers) / sizeof(pointers[0]); index++)
		pointer_box(&pointers[index]);
}

/*
 * One kind of what is drawn at the pointer: every pixel its drawing writes
 * lies in the box given, and at 100 % the box is no larger than they are.
 */
static void
pointer_box(
	const struct pointer_case *pointer)
{
	static const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	static struct kwl_object cursor;
	static struct kwl_object icon;
	static struct kwl_object shown;
	struct kwl_overlay_box box;
	const uint8_t *out;
	int32_t left;
	int32_t top;
	int32_t right;
	int32_t bottom;
	int32_t box_left;
	int32_t box_top;
	int32_t box_right;
	int32_t box_bottom;
	uint32_t x;
	uint32_t y;
	unsigned index;
	int given;
	int fits;
	char name[200];

	/* The clients' images: the icon moved by its attach offsets. */
	memset(&shown, 0, sizeof(shown));
	shown.import = &picture;
	memset(&cursor, 0, sizeof(cursor));
	cursor.current = &shown;
	memset(&icon, 0, sizeof(icon));
	icon.current = &shown;
	icon.offset_x = -7;
	icon.offset_y = -5;

	/* The compositor's state. */
	server.pointer_x = pointer->x;
	server.pointer_y = pointer->y;
	server.pointer_fraction_x = pointer->fraction;
	server.pointer_fraction_y = pointer->fraction;
	server.pointer_unmoved = 0U;
	server.scale120 = pointer->scale120;
	server.cursor_scale120 = pointer->scale120;
	server.pixel_width = TARGET_SIZE;
	server.pixel_height = TARGET_SIZE;
	server.glass = pointer->glass;
	server.dnd_active = pointer->dragging;
	server.dnd_state = pointer->state;
	server.dnd_icon = pointer->icon != 0U ? &icon : NULL;
	server.arrow = &picture;
	server.cursor_hidden = pointer->cursor == 0U;
	server.cursor_surface = pointer->cursor == 2U ? &cursor : NULL;
	server.cursor_hotspot_x = 3;
	server.cursor_hotspot_y = 2;
	server.cursor_shape = 0U;
	for (index = 0U; index < KWL_CURSOR_IMAGES; index++)
		server.cursor_images[index] = pointer->shape != 0U ? &picture : NULL;
	if (pointer->shape != 0U)
		server.cursor_shape = 9U;
	compose.cursor_plane.shown = pointer->plane_shown;

	/* The pixels the drawing writes. */
	draw(DRAW_POINTER, clear);
	left = (int32_t)TARGET_SIZE;
	top = (int32_t)TARGET_SIZE;
	right = 0;
	bottom = 0;
	for (y = 0U; y < TARGET_SIZE; y++) {
		for (x = 0U; x < TARGET_SIZE; x++) {
			out = pixel(x, y);
			if (out[3] == 0U)
				continue;
			if ((int32_t)x < left)
				left = (int32_t)x;
			if ((int32_t)x + 1 > right)
				right = (int32_t)x + 1;
			if ((int32_t)y < top)
				top = (int32_t)y;
			if ((int32_t)y + 1 > bottom)
				bottom = (int32_t)y + 1;
		}
	}

	/* The box given, in pixels. */
	given = kwl_compose_cursor_box(&server, &box);
	box_left = (int32_t)snapped((float)box.x, pointer->scale120);
	box_top = (int32_t)snapped((float)box.y, pointer->scale120);
	box_right = (int32_t)snapped((float)(box.x + (int32_t)box.width), pointer->scale120);
	box_bottom = (int32_t)snapped((float)(box.y + (int32_t)box.height), pointer->scale120);
	if (right == 0) {
		fits = given == 0;
	} else if (pointer->exact != 0U) {
		fits = given && box_left == left && box_top == top && box_right == right && box_bottom == bottom;
	} else {
		fits = given && box_left <= left && box_top <= top && box_right >= right && box_bottom >= bottom;
	}
	snprintf(name, sizeof(name), "the box of %s: drawn %d,%d-%d,%d, given %d %d,%d-%d,%d", pointer->what,
	    (int)left, (int)top, (int)right, (int)bottom, given,
	    (int)box_left, (int)box_top, (int)box_right, (int)box_bottom);
	check(fits, name);
}

/* Draws one thing over the target cleared to the premultiplied ground, and copies the pixels out. */
static void
draw(
	enum drawing drawing,
	const float *ground)
{
	static struct kwl_list list;
	float strip[4];
	float hairline[4];
	VkCommandBufferBeginInfo begin;
	VkRenderPassBeginInfo pass;
	VkClearValue clear;
	VkViewport viewport;
	VkRect2D scissor;
	VkDeviceSize offset;
	VkMemoryBarrier barrier;
	VkBufferImageCopy copy;
	VkSubmitInfo submit;
	/* The display list of this drawing alone, with nothing bound. */
	kwl_list_reset(&list);
	kwl_compose_bind_forget(&compose);
	if (drawing == DRAW_PLAIN_BAR) {
		plain_bar_strip_colours(&server, strip, hairline);
		glass_draw_solid(&server, &list, 0.0f, 0.0f, (float)TARGET_SIZE, (float)KWL_PLAIN_BAR_HEIGHT, 0.0f, strip);
		glass_draw_solid(&server, &list, 0.0f, (float)(KWL_PLAIN_BAR_HEIGHT - 1), (float)TARGET_SIZE, 1.0f, 0.0f, hairline);
	} else if (drawing == DRAW_PUNCH) {
		kwl_compose_underlay_punch(&server, &list, &picture, punching->x, punching->y,
		    punching->width, punching->height, NULL, punching->radius, punching->raise);
	} else if (drawing == DRAW_POINTER) {
		compose_cursor(&server, &list);
	} else {
		draw_menu(&list);
	}

	/* The target cleared to the ground, the list drawn, and the pixels copied out. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	MUST(vkResetCommandBuffer(command, 0U));
	MUST(vkBeginCommandBuffer(command, &begin));
	memset(&clear, 0, sizeof(clear));
	memcpy(clear.color.float32, ground, sizeof(clear.color.float32));
	memset(&pass, 0, sizeof(pass));
	pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	pass.renderPass = target_pass;
	pass.framebuffer = framebuffer;
	pass.renderArea.extent.width = TARGET_SIZE;
	pass.renderArea.extent.height = TARGET_SIZE;
	pass.clearValueCount = 1U;
	pass.pClearValues = &clear;
	vkCmdBeginRenderPass(command, &pass, VK_SUBPASS_CONTENTS_INLINE);
	memset(&viewport, 0, sizeof(viewport));
	viewport.width = (float)TARGET_SIZE;
	viewport.height = (float)TARGET_SIZE;
	viewport.maxDepth = 1.0f;
	vkCmdSetViewport(command, 0U, 1U, &viewport);
	scissor = compose.scissor_now;
	vkCmdSetScissor(command, 0U, 1U, &scissor);
	offset = 0U;
	vkCmdBindVertexBuffers(command, 0U, 1U, &compose.corners, &offset);
	kwl_list_replay(&list, command);
	vkCmdEndRenderPass(command);
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 1U, &barrier, 0U, NULL, 0U, NULL);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = TARGET_SIZE;
	copy.imageExtent.height = TARGET_SIZE;
	copy.imageExtent.depth = 1U;
	vkCmdCopyImageToBuffer(command, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1U, &copy);
	MUST(vkEndCommandBuffer(command));
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &command;
	MUST(vkQueueSubmit(compose.queue, 1U, &submit, VK_NULL_HANDLE));
	MUST(vkQueueWaitIdle(compose.queue));
}

/* The menu as the network's: its shadow, then its glass. */
static void
draw_menu(
	struct kwl_list *list)
{
	struct glass_shape shape;

	glass_shape_init(&shape, 16.0f, 22.0f, 32.0f, 32.0f);
	shape.quad[0] -= 8.0f;
	shape.quad[1] -= 8.0f;
	shape.quad[2] += 16.0f;
	shape.quad[3] += 16.0f;
	shape.mode = MODE_SHADOW;
	shape.radius = 8.0f;
	shape.soft = 6.0f;
	shape.color[0] = 0.10f;
	shape.color[1] = 0.18f;
	shape.color[2] = 0.35f;
	shape.color[3] = 0.24f;
	glass_shape_draw(&server, list, &shape);

	glass_shape_init(&shape, 16.0f, 16.0f, 32.0f, 32.0f);
	shape.mode = MODE_GLASS;
	shape.radius = 8.0f;
	shape.color[0] = 1.0f;
	shape.color[1] = 1.0f;
	shape.color[2] = 1.0f;
	shape.color[3] = 0.86f;
	shape.edge = 0.85f;
	glass_shape_draw(&server, list, &shape);
}

/* One pixel of the last drawing, as the bytes B, G, R, A. */
static const uint8_t *
pixel(
	uint32_t x,
	uint32_t y)
{
	return pixels + ((size_t)y * TARGET_SIZE + x) * 4U;
}

/*
 * A host image of the compositor's (shm.c), every texel the colour with
 * its alpha byte 255, copied into the image the shaders sample.
 */
static void
make_image(
	struct kwl_import *image)
{
	VkCommandBufferBeginInfo begin;
	VkMemoryBarrier barrier;
	VkImageCopy copy;
	VkSubmitInfo submit;
	unsigned char *row;
	uint32_t x;
	uint32_t y;

	memset(image, 0, sizeof(*image));
	MUST(kwl_host_image_create(&compose, IMAGE_SIZE, IMAGE_SIZE, compose.sampler, image));
	for (y = 0U; y < IMAGE_SIZE; y++) {
		row = (unsigned char *)image->map + (size_t)y * image->row_pitch;
		for (x = 0U; x < IMAGE_SIZE; x++) {
			row[x * 4U] = TEXEL_BLUE;
			row[x * 4U + 1U] = TEXEL_GREEN;
			row[x * 4U + 2U] = TEXEL_RED;
			row[x * 4U + 3U] = 255U;
		}
	}

	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	MUST(vkResetCommandBuffer(command, 0U));
	MUST(vkBeginCommandBuffer(command, &begin));
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 1U, &barrier, 0U, NULL, 0U, NULL);
	memset(&copy, 0, sizeof(copy));
	copy.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.srcSubresource.layerCount = 1U;
	copy.dstSubresource = copy.srcSubresource;
	copy.extent.width = IMAGE_SIZE;
	copy.extent.height = IMAGE_SIZE;
	copy.extent.depth = 1U;
	vkCmdCopyImage(command, image->staging, VK_IMAGE_LAYOUT_GENERAL, image->image, VK_IMAGE_LAYOUT_GENERAL, 1U, &copy);
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 1U, &barrier, 0U, NULL, 0U, NULL);
	MUST(vkEndCommandBuffer(command));
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &command;
	MUST(vkQueueSubmit(compose.queue, 1U, &submit, VK_NULL_HANDLE));
	MUST(vkQueueWaitIdle(compose.queue));
}

/*
 * The host's software Vulkan, and the compositor's own layouts, sets,
 * samplers and pipelines on it.
 */
static void
setup(
	void)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo instance_info;
	VkDeviceQueueCreateInfo queue_info;
	VkDeviceCreateInfo device_info;
	VkCommandBufferAllocateInfo allocate;
	VkQueueFamilyProperties families[16];
	uint32_t count;
	uint32_t index;
	float priority;

	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&instance_info, 0, sizeof(instance_info));
	instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	instance_info.pApplicationInfo = &application;
	MUST(vkCreateInstance(&instance_info, NULL, &compose.instance));
	count = 1U;
	(void)vkEnumeratePhysicalDevices(compose.instance, &count, &compose.physical);
	if (count == 0U) {
		printf("wayland-underlay-glass-host-test: no Vulkan device\n");
		exit(1);
	}

	/* A queue that draws. */
	count = 16U;
	vkGetPhysicalDeviceQueueFamilyProperties(compose.physical, &count, families);
	for (index = 0U; index < count; index++) {
		if ((families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0U) {
			compose.family = index;
			break;
		}
	}
	priority = 1.0f;
	memset(&queue_info, 0, sizeof(queue_info));
	queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue_info.queueFamilyIndex = compose.family;
	queue_info.queueCount = 1U;
	queue_info.pQueuePriorities = &priority;
	memset(&device_info, 0, sizeof(device_info));
	device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	device_info.queueCreateInfoCount = 1U;
	device_info.pQueueCreateInfos = &queue_info;
	MUST(vkCreateDevice(compose.physical, &device_info, NULL, &compose.device));
	vkGetDeviceQueue(compose.device, compose.family, 0U, &compose.queue);

	/* The compositor's own objects. */
	compose.format = VK_FORMAT_B8G8R8A8_UNORM;
	MUST(compose_objects(&compose));
	MUST(compose_pass(&compose));
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = compose.pool;
	allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocate.commandBufferCount = 1U;
	MUST(vkAllocateCommandBuffers(compose.device, &allocate, &command));

	/* The server's plane is the target, at 100 %. */
	server.compose = &compose;
	server.width = TARGET_SIZE;
	server.height = TARGET_SIZE;
	compose.scissor_now.extent.width = TARGET_SIZE;
	compose.scissor_now.extent.height = TARGET_SIZE;
	compose.pass_area = compose.scissor_now;
	setup_target();

	/* The look's images: the blurred wallpaper the glass samples, and the atlas a solid binds. */
	/* No pictured shadows (glass-map.c): the shadow is drawn by the shader. */
	compose.glass_maps.failed = 1;
	compose.glass = &glass;
	make_image(&glass.blurred);
	make_image(&picture);
	make_image(&glass.atlas.image);
}

/* The image drawn into, in a pass like the compositor's own (so its pipelines are compatible), and its read-back buffer. */
static void
setup_target(
	void)
{
	VkAttachmentDescription attachment;
	VkAttachmentReference reference;
	VkSubpassDescription subpass;
	VkSubpassDependency dependency;
	VkRenderPassCreateInfo pass;
	VkImageCreateInfo image;
	VkImageViewCreateInfo view;
	VkFramebufferCreateInfo frame;
	VkBufferCreateInfo buffer;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	VkDeviceMemory memory;
	void *map;

	memset(&attachment, 0, sizeof(attachment));
	attachment.format = compose.format;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	memset(&reference, 0, sizeof(reference));
	reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1U;
	subpass.pColorAttachments = &reference;
	memset(&dependency, 0, sizeof(dependency));
	dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
	dependency.dstSubpass = 0U;
	dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	memset(&pass, 0, sizeof(pass));
	pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	pass.attachmentCount = 1U;
	pass.pAttachments = &attachment;
	pass.subpassCount = 1U;
	pass.pSubpasses = &subpass;
	pass.dependencyCount = 1U;
	pass.pDependencies = &dependency;
	MUST(vkCreateRenderPass(compose.device, &pass, NULL, &target_pass));

	memset(&image, 0, sizeof(image));
	image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image.imageType = VK_IMAGE_TYPE_2D;
	image.format = compose.format;
	image.extent.width = TARGET_SIZE;
	image.extent.height = TARGET_SIZE;
	image.extent.depth = 1U;
	image.mipLevels = 1U;
	image.arrayLayers = 1U;
	image.samples = VK_SAMPLE_COUNT_1_BIT;
	image.tiling = VK_IMAGE_TILING_OPTIMAL;
	image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	MUST(vkCreateImage(compose.device, &image, NULL, &target));
	vkGetImageMemoryRequirements(compose.device, target, &requirements);
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = memory_for(requirements.memoryTypeBits, 0U);
	MUST(vkAllocateMemory(compose.device, &allocate, NULL, &memory));
	MUST(vkBindImageMemory(compose.device, target, memory, 0U));
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = target;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = compose.format;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	MUST(vkCreateImageView(compose.device, &view, NULL, &target_view));
	memset(&frame, 0, sizeof(frame));
	frame.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	frame.renderPass = target_pass;
	frame.attachmentCount = 1U;
	frame.pAttachments = &target_view;
	frame.width = TARGET_SIZE;
	frame.height = TARGET_SIZE;
	frame.layers = 1U;
	MUST(vkCreateFramebuffer(compose.device, &frame, NULL, &framebuffer));

	memset(&buffer, 0, sizeof(buffer));
	buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer.size = TARGET_SIZE * TARGET_SIZE * 4U;
	buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	MUST(vkCreateBuffer(compose.device, &buffer, NULL, &readback));
	vkGetBufferMemoryRequirements(compose.device, readback, &requirements);
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = memory_for(requirements.memoryTypeBits,
	    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	MUST(vkAllocateMemory(compose.device, &allocate, NULL, &readback_memory));
	MUST(vkBindBufferMemory(compose.device, readback, readback_memory, 0U));
	MUST(vkMapMemory(compose.device, readback_memory, 0U, VK_WHOLE_SIZE, 0U, &map));
	pixels = map;
}

/* A memory type the object accepts with the wanted properties. */
static uint32_t
memory_for(
	uint32_t bits,
	VkMemoryPropertyFlags wanted)
{
	VkPhysicalDeviceMemoryProperties properties;
	uint32_t index;

	vkGetPhysicalDeviceMemoryProperties(compose.physical, &properties);
	for (index = 0U; index < properties.memoryTypeCount; index++) {
		if ((bits & (1U << index)) != 0U && (properties.memoryTypes[index].propertyFlags & wanted) == wanted)
			return index;
	}
	printf("wayland-underlay-glass-host-test: no memory type\n");
	exit(1);
}

/* Stops the run when a Vulkan call failed. */
static void
must(
	VkResult result,
	const char *what,
	int line)
{
	if (result == VK_SUCCESS)
		return;
	printf("wayland-underlay-glass-host-test: %s failed (%d) at line %d\n", what, (int)result, line);
	exit(1);
}

/* Counts a check and names the one that failed. */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL %s\n", name);
}
