/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that a composed video is drawn where the overlay's plane
 * would show it (userland/desktop/wayland/subsurface.c, overlay.c): at
 * 100 %, 125 % and 150 %, the quad the pass draws covers the same physical
 * pixels as the plane's destination and takes the plane's source rectangle
 * over the buffer's size; left of or above the output, it stays within half
 * a pixel of its place and takes the plane's at every unit; on a head, in an
 * animation, or drawn elsewhere than its place in its window (by more than a
 * unit), it keeps the drawing's own place.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -no-pie -Wl,--unresolved-symbols=ignore-all \
 *    tests/wayland-video-place-host-test.c userland/desktop/wayland/subsurface.c \
 *    userland/desktop/wayland/overlay.c userland/desktop/wayland/compose-bind.c \
 *    userland/desktop/wayland/viewport.c userland/desktop/wayland/objects.c \
 *    userland/desktop/wayland/client-units.c \
 *    -o <out> -pthread -lm && <out>
 */

#include "userland/desktop/wayland/kwl.h"
#include "userland/desktop/wayland/compose.h"
#include "userland/desktop/wayland/subsurface.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The buffer of the video, and its size. */
#define VIDEO_WIDTH	640U
#define VIDEO_HEIGHT	360U

/* The compositor, its window, the video below the window and its buffer. */
static struct kwl_server server;
static struct kwl_client client;
static struct kwl_object window;
static struct kwl_object video;
static struct kwl_object buffer;
static struct kwl_import import;

/* The last quad drawn: which call, its place and its part of the picture. */
static int drawn_place;
static int drawn_whole;
static float last_place[4];
static float last_uv[4];

/* The window's body the glass look gives, when a case uses it. */
static int32_t body_x;
static int32_t body_y;
static uint32_t body_width;
static uint32_t body_height;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void test_reset(unsigned scale120);
static void test_draw(float x, float y, float scale);
static void case_same_pixels_as_the_plane(void);
static void case_source_of_a_viewport(void);
static void case_glass_body(void);
static void case_left_of_the_output(void);
static void case_a_little_more_than_a_unit(void);
static void case_elsewhere_keeps_its_place(void);

/* The imported image of a surface's buffer. */
const struct kwl_import *
kwl_compose_surface_image(
	const struct kwl_object *surface)
{
	(void)surface;
	return &import;
}

/* Keeps the whole-unit drawing. */
void
kwl_compose_image_quad(
	struct kwl_server *drawn_server,
	struct kwl_list *command,
	const struct kwl_import *image,
	int32_t x,
	int32_t y,
	uint32_t width,
	uint32_t height,
	const float *uv)
{
	(void)drawn_server;
	(void)command;
	(void)image;
	drawn_whole++;
	last_place[0] = (float)x;
	last_place[1] = (float)y;
	last_place[2] = (float)width;
	last_place[3] = (float)height;
	memcpy(last_uv, uv, sizeof(last_uv));
}

/* Keeps the drawing at a place in floats. */
void
kwl_compose_image_quad_place(
	struct kwl_server *drawn_server,
	struct kwl_list *command,
	const struct kwl_import *image,
	const float *place,
	const float *uv)
{
	(void)drawn_server;
	(void)command;
	(void)image;
	drawn_place++;
	memcpy(last_place, place, sizeof(last_place));
	memcpy(last_uv, uv, sizeof(last_uv));
}

/* The window's body in the glass look. */
void
kwl_glass_body_rect(
	struct kwl_server *drawn_server,
	const struct kwl_object *surface,
	int32_t *x,
	int32_t *y,
	uint32_t *width,
	uint32_t *height)
{
	(void)drawn_server;
	(void)surface;
	*x = body_x;
	*y = body_y;
	*width = body_width;
	*height = body_height;
}

/* The presses' log is not under test: the option alone decides a frame's line. */
int
kwl_log_frames(
	struct kwl_server *server)
{
	return server->log_frames != 0U;
}

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	case_same_pixels_as_the_plane();
	case_source_of_a_viewport();
	case_glass_body();
	case_left_of_the_output();
	case_a_little_more_than_a_unit();
	case_elsewhere_keeps_its_place();

	/* Reports the tally. */
	printf("wayland-video-place-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/*
 * Draws the video at several places and scales, and holds the drawn quad,
 * mapped by the pass as compose.c maps it, against the plane's boxes.
 */
static void
case_same_pixels_as_the_plane(
	void)
{
	static const unsigned scales[] = { 120U, 150U, 180U };
	struct kwl_overlay_box source;
	struct kwl_overlay_box destination;
	float pixels[4];
	unsigned scale;
	int32_t x;
	int boxed;
	char name[96];

	for (scale = 0U; scale < 3U; scale++) {
		for (x = 0; x < 12; x++) {
			/* A window and a video at odd places and sizes. */
			test_reset(scales[scale]);
			window.x = x;
			window.y = x * 3 + 1;
			video.sub_x = 1;
			video.sub_y = 5;
			video.destination[0] = 641 + x;
			video.destination[1] = 362 + x;
			test_draw((float)window.x, (float)window.y, 1.0f);
			snprintf(name, sizeof(name), "same pixels: drawn at the plane's place (%u, %d)", scales[scale], (int)x);
			check(drawn_place == 1 && drawn_whole == 0, name);

			boxed = kwl_overlay_video_boxes(&server, &window, &video, &source, &destination);
			check(boxed != 0, "same pixels: boxes");
			kwl_compose_pass_rect(&server, last_place, pixels);
			snprintf(name, sizeof(name), "same pixels: the pass covers the destination (%u, %d)", scales[scale], (int)x);
			check(pixels[0] == (float)destination.x && pixels[1] == (float)destination.y &&
			    pixels[2] == (float)destination.width && pixels[3] == (float)destination.height, name);
			check(last_uv[0] == 0.0f && last_uv[1] == 0.0f && last_uv[2] == 1.0f && last_uv[3] == 1.0f, "same pixels: the whole picture");
		}
	}

	/*
	 * At 125 %, a window at (1,1) with the video 1 unit in and 642x362
	 * large: the plane's pixels are 3,3 803x453, the corners of 2,2
	 * 642x362 rounded apart would be 802 wide.
	 */
	test_reset(150U);
	window.x = 1;
	window.y = 1;
	video.sub_x = 1;
	video.sub_y = 1;
	video.destination[0] = 642;
	video.destination[1] = 362;
	test_draw(1.0f, 1.0f, 1.0f);
	kwl_compose_pass_rect(&server, last_place, pixels);
	check(pixels[0] == 3.0f && pixels[1] == 3.0f && pixels[2] == 803.0f && pixels[3] == 453.0f, "same pixels: 125 %");
}

/* A viewport's part of the picture is taken on even pixels, as the plane takes it. */
static void
case_source_of_a_viewport(
	void)
{
	test_reset(120U);
	video.source[0] = 11 * 256;
	video.source[1] = 13 * 256;
	video.source[2] = 301 * 256;
	video.source[3] = 201 * 256;
	video.destination[0] = 301;
	video.destination[1] = 201;
	test_draw(0.0f, 0.0f, 1.0f);

	/* 11, 13, 301x201 become 10, 12, 300x200 of 640x360. */
	check(drawn_place == 1, "viewport: drawn at the plane's place");
	check(last_uv[0] == 10.0f / 640.0f && last_uv[1] == 12.0f / 360.0f, "viewport: its left top");
	check(last_uv[2] == 310.0f / 640.0f && last_uv[3] == 212.0f / 360.0f, "viewport: its right bottom");
}

/* In the glass look, a window drawn larger than its size keeps the plane's place. */
static void
case_glass_body(
	void)
{
	struct kwl_overlay_box source;
	struct kwl_overlay_box destination;
	float pixels[4];

	test_reset(150U);
	server.glass = 1U;
	window.destination[0] = 800;
	window.destination[1] = 600;
	body_x = 31;
	body_y = 57;
	body_width = 1000U;
	body_height = 750U;
	video.sub_x = 3;
	video.sub_y = 7;
	video.destination[0] = 321;
	video.destination[1] = 181;
	test_draw(31.0f, 57.0f, 1.25f);
	check(drawn_place == 1, "glass: drawn at the plane's place");
	(void)kwl_overlay_video_boxes(&server, &window, &video, &source, &destination);
	kwl_compose_pass_rect(&server, last_place, pixels);
	check(pixels[0] == (float)destination.x && pixels[1] == (float)destination.y &&
	    pixels[2] == (float)destination.width && pixels[3] == (float)destination.height, "glass: the destination");
}

/*
 * A window moved past the left and top of the output, a unit at a time, at
 * 100 % and 110 %: the video is always at the plane's place, within half a
 * pixel of its position times the scale.
 */
static void
case_left_of_the_output(
	void)
{
	static const unsigned scales[] = { 120U, 132U };
	float pixels[4];
	double ideal;
	unsigned scale;
	int32_t x;
	char name[96];

	for (scale = 0U; scale < 2U; scale++) {
		for (x = -300; x < 0; x++) {
			test_reset(scales[scale]);
			window.x = x;
			window.y = x;
			video.destination[0] = 641;
			video.destination[1] = 361;
			test_draw((float)x, (float)x, 1.0f);
			snprintf(name, sizeof(name), "left: the plane's place (%u, %d)", scales[scale], (int)x);
			check(drawn_place == 1 && drawn_whole == 0, name);

			kwl_compose_pass_rect(&server, last_place, pixels);
			ideal = (double)x * (double)scales[scale] / 120.0;
			snprintf(name, sizeof(name), "left: within half a pixel (%u, %d): %.2f %.2f", scales[scale], (int)x, pixels[0], pixels[1]);
			check(fabs((double)pixels[0] - ideal) <= 0.501 && fabs((double)pixels[1] - ideal) <= 0.501, name);
		}
	}
}

/* A drawing up to a unit from the plane's place takes it; one a little further, or larger, keeps its own. */
static void
case_a_little_more_than_a_unit(
	void)
{
	test_reset(120U);
	window.x = 100;
	window.y = 100;
	video.destination[0] = 640;
	video.destination[1] = 360;

	/* Within a unit. */
	test_draw(100.75f, 99.25f, 1.0f);
	check(drawn_place == 1 && drawn_whole == 0, "unit: within");

	/* A unit and a half off across, then down. */
	test_draw(101.5f, 100.0f, 1.0f);
	check(drawn_place == 1 && drawn_whole == 1, "unit: left");
	test_draw(100.0f, 98.5f, 1.0f);
	check(drawn_place == 1 && drawn_whole == 2, "unit: top");

	/* A unit and a half wider, then taller. */
	kwl_subsurface_draw(&server, NULL, &window, 100.0f, 100.0f, 641.5f / 640.0f, 1.0f, 0U);
	check(drawn_place == 1 && drawn_whole == 3, "unit: width");
	kwl_subsurface_draw(&server, NULL, &window, 100.0f, 100.0f, 1.0f, 361.5f / 360.0f, 0U);
	check(drawn_place == 1 && drawn_whole == 4, "unit: height");
}

/* A head's pass, an animation, and a window drawn moved or small keep the drawing's place. */
static void
case_elsewhere_keeps_its_place(
	void)
{
	test_reset(150U);
	window.x = 100;
	window.y = 100;
	video.destination[0] = 640;
	video.destination[1] = 360;

	/* A head's pass. */
	server.view_width = 1920U;
	test_draw(100.0f, 100.0f, 1.0f);
	check(drawn_place == 0 && drawn_whole == 1, "elsewhere: a head");

	/* An animation of its window. */
	server.view_width = 0U;
	server.anim = &window;
	test_draw(100.0f, 100.0f, 1.0f);
	check(drawn_place == 0 && drawn_whole == 2, "elsewhere: an animation");

	/* Drawn away from its place (a workspace sliding). */
	server.anim = NULL;
	test_draw(400.0f, 100.0f, 1.0f);
	check(drawn_place == 0 && drawn_whole == 3 && last_place[0] == 400.0f, "elsewhere: moved");

	/* Drawn small (a switcher's picture). */
	test_draw(100.0f, 100.0f, 0.25f);
	check(drawn_place == 0 && drawn_whole == 4 && last_place[2] == 160.0f, "elsewhere: small");

	/* Back at its place. */
	test_draw(100.0f, 100.0f, 1.0f);
	check(drawn_place == 1 && drawn_whole == 4, "elsewhere: back in place");
}

/* Counts a check, naming one that failed. */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (condition != 0)
		return;
	failures++;
	printf("FAIL %s\n", name);
}

/* A window of one video below it, on an output at the given scale, in the plain look. */
static void
test_reset(
	unsigned scale120)
{
	memset(&server, 0, sizeof(server));
	memset(&client, 0, sizeof(client));
	memset(&window, 0, sizeof(window));
	memset(&video, 0, sizeof(video));
	memset(&buffer, 0, sizeof(buffer));
	memset(&import, 0, sizeof(import));
	server.scale120 = scale120;
	import.width = VIDEO_WIDTH;
	import.height = VIDEO_HEIGHT;
	import.nv12 = 1U;
	buffer.kind = KWL_BUFFER;
	buffer.client = &client;
	buffer.import = &import;
	window.kind = KWL_SURFACE;
	window.client = &client;
	window.sub_children = &video;
	video.kind = KWL_SURFACE;
	video.client = &client;
	video.sub_parent = &window;
	video.sub_role = &buffer;
	video.current = &buffer;
	drawn_place = 0;
	drawn_whole = 0;
}

/* Draws the window's videos below it as a window's drawing does. */
static void
test_draw(
	float x,
	float y,
	float scale)
{
	kwl_subsurface_draw(&server, NULL, &window, x, y, scale, scale, 0U);
}
