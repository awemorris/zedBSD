/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the game mode at each scale of the output
 * (userland/desktop/wayland/scanout.c, scanout-rules.c, viewport.c).
 *
 * At a scale the window fills a logical output smaller than the display's
 * pixels.  It checks, at 100, 125, 150 and 200 %, that a fullscreen game
 * whose image has the display's pixels goes straight to the display, by a
 * viewport's destination of the logical size or by its buffer scale; that
 * an image a pixel off, of the logical size or shown in part does not, nor
 * a window a unit short; that a turned output, a popup, a sub-surface and a
 * menu still compose it, and a moving pointer a video only; and that a
 * change of the scale ends the game mode.
 */

#include "tests/wayland-scanout-host.h"

/* The scales checked, in 120ths. */
static const unsigned scales[] = { 120U, 150U, 180U, 240U };

/* A surface over the game, its role, and the client both belong to. */
static struct kwl_object above;
static struct kwl_object above_role;
static struct kwl_object above_popup;
static struct kwl_client client;

static void scale_set(unsigned scale120);
static void scale_sizes(unsigned scale120);
static void scale_covered(unsigned scale120);
static void scale_leave(void);

int
main(
	void)
{
	unsigned index;

	/* The game on the only display. */
	scene_start();
	window.client = &client;
	above.kind = KWL_SURFACE;
	above.current = &image;
	above_role.top = &above_popup;
	above_popup.kind = KWL_POPUP;

	/* Each scale: the image's size, and what keeps a window composed. */
	for (index = 0U; index < sizeof(scales) / sizeof(scales[0]); index++) {
		printf("scale %u %%: the output is %u by %u\n", scales[index] * 100U / KWL_SCALE_ONE, kwl_scale_logical(1920U, scales[index]),
		    kwl_scale_logical(1080U, scales[index]));
		scale_sizes(scales[index]);
		scale_covered(scales[index]);
	}

	/* The buffer scale instead of a viewport, where the scale is whole. */
	scale_set(240U);
	window.destination[0] = 0;
	window.destination[1] = 0;
	window.buffer_scale = 2U;
	pass("200 %, a buffer scale of two", 1U);
	window.buffer_scale = 0U;

	/* A mode the scale does not divide: the logical size is rounded, the image still has the mode's pixels. */
	server.pixel_width = 1366U;
	server.pixel_height = 768U;
	compose.mode_width = 1366U;
	compose.mode_height = 768U;
	server.width = kwl_scale_logical(1366U, 150U);
	server.height = kwl_scale_logical(768U, 150U);
	server.scale120 = 150U;
	window.destination[0] = (int32_t)server.width;
	window.destination[1] = (int32_t)server.height;
	image.gpu_width = 1366U;
	image.gpu_height = 768U;
	game.game_width = 1366U;
	game.game_height = 768U;
	pass("125 % of 1366 by 768", 1U);
	scene_start();

	/* The scale changes in the game mode. */
	scale_leave();

	/* The result. */
	printf("wayland-scanout-scale-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}

/* Shows the output at a scale, and gives the game an image of the display's pixels for the whole logical output. */
static void
scale_set(
	unsigned scale120)
{
	/* The logical output. */
	server.scale120 = scale120;
	server.width = kwl_scale_logical(1920U, scale120);
	server.height = kwl_scale_logical(1080U, scale120);

	/* The image, its viewport and the chain it came from. */
	window.destination[0] = (int32_t)server.width;
	window.destination[1] = (int32_t)server.height;
	memset(window.source, 0, sizeof(window.source));
	image.gpu_width = 1920U;
	image.gpu_height = 1080U;
	game.game_width = 1920U;
	game.game_height = 1080U;
}

/* Checks the sizes of a window's image and viewport at a scale. */
static void
scale_sizes(
	unsigned scale120)
{
	VkFormat format;
	unsigned enters;

	/* The display's pixels for the whole output: straight, and the chain is lent the images. */
	scale_set(scale120);
	pass("the display's pixels in a viewport", 1U);
	format = scanout_lendable(&server, &window);
	check(format == VK_FORMAT_B8G8R8A8_UNORM, "the display's pixels in a viewport", "the images are lent");

	/* No viewport: the image is the output's size at 100 % only. */
	window.destination[0] = 0;
	window.destination[1] = 0;
	enters = 0U;
	if (scale120 == KWL_SCALE_ONE)
		enters = 1U;
	pass("the display's pixels without a viewport", enters);

	/* An image of the logical size, which the compositor draws scaled. */
	image.gpu_width = server.width;
	image.gpu_height = server.height;
	game.game_width = server.width;
	game.game_height = server.height;
	pass("an image of the logical size", enters);

	/* An image a pixel narrower, and one a pixel higher. */
	scale_set(scale120);
	image.gpu_width = 1919U;
	game.game_width = 1919U;
	pass("an image a pixel narrower", 0U);
	scale_set(scale120);
	image.gpu_height = 1081U;
	game.game_height = 1081U;
	pass("an image a pixel higher", 0U);

	/* The image fits, the chain told last does not. */
	scale_set(scale120);
	game.game_height = 1079U;
	pass("a chain of another size", 0U);

	/* A window a unit short of the output. */
	scale_set(scale120);
	window.destination[1]--;
	pass("a window a unit short", 0U);

	/* A part of the image (in 256ths of a unit). */
	scale_set(scale120);
	window.source[2] = 1280 * 256;
	window.source[3] = 720 * 256;
	pass("a part of the image", 0U);

	/* Back to the image that fits. */
	scale_set(scale120);
}

/* Checks what keeps a window composed at a scale though its image fits. */
static void
scale_covered(
	unsigned scale120)
{
	/* A turned output: the display's 180 degrees, the compositor's quarter turn. */
	scale_set(scale120);
	compose.scanout_rotation = 180U;
	pass("an output turned by the display", 0U);
	compose.scanout_rotation = 0U;
	compose.turn_rotation = 90U;
	pass("an output turned by the compositor", 0U);
	compose.turn_rotation = 0U;

	/* A popup and a sub-surface of a client over the window. */
	server.clients = &client;
	client.objects = &above;
	above.role = &above_role;
	pass("a popup over it", 0U);
	above.role = NULL;
	above.sub_role = &above_role;
	pass("a sub-surface over it", 0U);
	above.sub_role = NULL;
	client.objects = NULL;
	server.clients = NULL;

	/* A menu of the compositor's. */
	menu_open = 1;
	pass("a menu over it", 0U);
	menu_open = 0;

	/* A moving pointer: a game hides it, a video is composed under it. */
	server.pointer_x++;
	pass("the pointer moves over a game", 1U);
	server.pointer_x++;
	window.content_type = KWL_SCANOUT_CONTENT_VIDEO;
	pass("the pointer moves over a video", 0U);
	window.content_type = 0U;
	pass("no content type", 0U);
	window.content_type = KWL_SCANOUT_CONTENT_GAME;
	window.fullscreen = 0U;
	pass("a window that is not fullscreen", 0U);
	window.fullscreen = 1U;

	/* Nothing over it any more. */
	pass("alone again", 1U);
}

/* Checks the game mode as the scale changes under it: it ends, and comes back with an image that fits. */
static void
scale_leave(
	void)
{
	static struct kwl_game_chain chain;
	int direct;

	/* In the game mode at 125 %: it goes on. */
	scale_set(150U);
	chain.flight = -1;
	chain.shown = 1U;
	server.scanout = &chain;
	server.scanout_surface = &window;
	direct = kwl_scanout_pass(&server, &window);
	check(direct == 1 && server.scanout == &chain, "game mode at 125 %", "it goes on");

	/* The scale becomes 150 %, the window still of the old size. */
	server.scale120 = 180U;
	server.width = kwl_scale_logical(1920U, 180U);
	server.height = kwl_scale_logical(1080U, 180U);
	direct = kwl_scanout_pass(&server, &window);
	check(direct == 0 && server.scanout == NULL && releases == 1U, "the scale changes", "it ends");
	check(server.scanout_reason == KWL_SCANOUT_SIZE, "the scale changes", "the reason");

	/* The window takes the new size. */
	scale_set(180U);
	pass("the window fits the new scale", 1U);
}
