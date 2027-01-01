/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the ground a title bar's button has under the pointer
 * (userland/desktop/wayland/shell.c's draw_sign), with the drawing faked.
 *
 * The ground of maximize and minimize is white, except on the solid title
 * bar of the light appearance, which is white itself: there it is the bars'
 * lit colour.  Close is red everywhere.
 */

#include "userland/desktop/wayland/shell.c"

#include <stdio.h>

/* The server whose look is drawn. */
static struct kwl_server test_server;

/* The colour and the size of the first box drawn. */
static float test_colour[4];
static float test_width;
static unsigned test_boxes;

/* The checks failed. */
static unsigned test_failures;

/* The fakes: a box drawn, and the shapes of the signs, which are not looked at. */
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
	(void)server;
	(void)command;
	(void)x;
	(void)y;
	(void)height;
	(void)radius;
	if (test_boxes == 0U) {
		memcpy(test_colour, color, sizeof(test_colour));
		test_width = width;
	}
	test_boxes++;
}

/* A shape. */
void
glass_shape_init(
	struct glass_shape *shape,
	float x,
	float y,
	float width,
	float height)
{
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	memset(shape, 0, sizeof(*shape));
}

/* Draws nothing. */
void
glass_shape_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct glass_shape *shape)
{
	(void)server;
	(void)command;
	(void)shape;
}

/* Draws nothing. */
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
	(void)server;
	(void)command;
	(void)size;
	(void)index;
	(void)x;
	(void)baseline;
	(void)color;
}

/* A glyph's width. */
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

/* Draws a button under the pointer in a look, and checks the red and the opacity of its ground. */
static void
check(
	const char *what,
	int button,
	int dark,
	unsigned solid,
	unsigned docked,
	float red,
	float opacity)
{
	static const float ink[4] = { 0.12f, 0.16f, 0.24f, 1.0f };

	/* The button at half the title bar's fade. */
	test_server.dark = dark;
	test_server.panels_opaque = solid;
	test_server.keep_colours = docked;
	test_boxes = 0;
	draw_sign(&test_server, NULL, button, 100, 20, 0U, 1U, 0.5f, ink);

	/* Its ground is the first box, as wide as the button. */
	if (test_boxes == 0U ||
	    test_width != (float)BUTTON_WIDTH ||
	    fabsf(test_colour[0] - red) > 0.001f ||
	    fabsf(test_colour[3] - opacity * 0.5f) > 0.001f) {
		test_failures++;
		fprintf(stderr, "FAIL %s: red %.3f opacity %.3f\n", what, (double)test_colour[0], (double)test_colour[3]);
	}
}

int
main(void)
{
	/* The solid title bar of the light appearance. */
	check("maximize, light and solid", BUTTON_MAXIMIZE, 0, 1U, 0U, 0.12f, 0.10f);
	check("minimize, light and solid", BUTTON_MINIMIZE, 0, 1U, 0U, 0.12f, 0.10f);
	check("close, light and solid", BUTTON_CLOSE, 0, 1U, 0U, 0.91f, 0.95f);

	/* Every other look keeps the white. */
	check("maximize, light and frosted", BUTTON_MAXIMIZE, 0, 0U, 0U, 1.0f, 0.70f);
	check("maximize, dark and solid", BUTTON_MAXIMIZE, 1, 1U, 0U, 1.0f, 0.70f);
	check("maximize, dark and frosted", BUTTON_MAXIMIZE, 1, 0U, 0U, 1.0f, 0.70f);
	check("maximize, in the system bar", BUTTON_MAXIMIZE, 0, 1U, 1U, 1.0f, 0.70f);

	/* The verdict. */
	if (test_failures != 0U)
		return 1;
	printf("wayland-titlebar-hover: PASS\n");
	return 0;
}
