/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the plain look's text resources (the look's record when it
 * is made for the plain look: userland/desktop/wayland/glass.c).
 *
 * It checks the rules that choose how a shape is drawn without a wallpaper
 * (which mode a glass shape is drawn in, which descriptor set a shape without
 * one of its own binds), and that a record marked for the plain look refuses
 * every use of the wallpaper and its blurred copy (nothing is made, nothing is
 * handed out) while a glass look's record is used as before.  The expected
 * values are worked out from the rules written in glass.c, not from its output.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -Iuserland/desktop/include -no-pie -Wl,--unresolved-symbols=ignore-all \
 *    -fsanitize=address,undefined tests/wayland-plain-lite-host-test.c \
 *    -o <out> -pthread -lm && <out>
 */

#include "userland/desktop/wayland/glass.c"

#include <stdio.h>
#include <stdlib.h>

/* How many images the stubbed host image creation was asked for. */
static unsigned images_created;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void check_int(long long got, long long want, const char *name);
static void case_mode(void);
static void case_set(void);
static void case_record(void);
static void case_blur_job(void);
static void case_shapes(void);
static void case_lite(void);

/*
 * Stub of the host image creation: the wallpaper's code must not reach it on
 * the plain look; it only counts the calls.
 */
VkResult
kwl_host_image_create(
	struct kwl_compose *compose,
	uint32_t width,
	uint32_t height,
	VkSampler sampler,
	struct kwl_import *image)
{
	(void)compose;
	(void)width;
	(void)height;
	(void)sampler;
	(void)image;
	images_created++;
	return VK_ERROR_INITIALIZATION_FAILED;
}

int
main(void)
{
	case_mode();
	case_set();
	case_record();
	case_blur_job();
	case_shapes();
	case_lite();

	printf("plain-lite host test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	printf("PASS\n");
	return 0;
}

/*
 * Records one check.
 */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (condition)
		return;

	failures++;
	printf("FAIL: %s\n", name);
}

/*
 * Records the check that a number is the wanted one.
 */
static void
check_int(
	long long got,
	long long want,
	const char *name)
{
	checks++;
	if (got == want)
		return;

	failures++;
	printf("FAIL: %s: got %lld, want %lld\n", name, got, want);
}

/*
 * G1: the mode a shape is drawn in.
 *
 * The glass look draws every mode as asked.  The plain look's text resources
 * draw the glass (mode 0, and the dark glass, mode -1) as a solid (3), a
 * shadow (1) and a blur (6) not at all (-2), and every other mode as asked.
 */
static void
case_mode(void)
{
	check(glass_lite_mode(MODE_GLASS, 0) == MODE_GLASS, "G1 glass look: glass");
	check(glass_lite_mode(-1.0f, 0) == -1.0f, "G1 glass look: dark glass");
	check(glass_lite_mode(MODE_SHADOW, 0) == MODE_SHADOW, "G1 glass look: shadow");
	check(glass_lite_mode(MODE_IMAGE, 0) == MODE_IMAGE, "G1 glass look: image");
	check(glass_lite_mode(MODE_SOLID, 0) == MODE_SOLID, "G1 glass look: solid");
	check(glass_lite_mode(MODE_RING, 0) == MODE_RING, "G1 glass look: ring");
	check(glass_lite_mode(MODE_TEXT, 0) == MODE_TEXT, "G1 glass look: text");
	check(glass_lite_mode(MODE_BLUR, 0) == MODE_BLUR, "G1 glass look: blur");

	check(glass_lite_mode(MODE_GLASS, 1) == MODE_SOLID, "G1 plain: glass is solid");
	check(glass_lite_mode(-1.0f, 1) == MODE_SOLID, "G1 plain: dark glass is solid");
	check(glass_lite_mode(MODE_SHADOW, 1) == -2.0f, "G1 plain: shadow is not drawn");
	check(glass_lite_mode(MODE_BLUR, 1) == -2.0f, "G1 plain: blur is not drawn");
	check(glass_lite_mode(MODE_IMAGE, 1) == MODE_IMAGE, "G1 plain: image");
	check(glass_lite_mode(MODE_SOLID, 1) == MODE_SOLID, "G1 plain: solid");
	check(glass_lite_mode(MODE_RING, 1) == MODE_RING, "G1 plain: ring");
	check(glass_lite_mode(MODE_TEXT, 1) == MODE_TEXT, "G1 plain: text");
}

/*
 * G2: the descriptor set a shape binds.
 *
 * Arguments: mode, lite, own, backdrop, atlas, tiles.  Results: 0 its own, 1
 * the backdrop's, 2 the blurred wallpaper's, 3 the atlas's, 4 the tiles', -1
 * none.
 */
static void
case_set(void)
{
	int mode;
	float modes[7];

	modes[0] = MODE_GLASS;
	modes[1] = MODE_SHADOW;
	modes[2] = MODE_IMAGE;
	modes[3] = MODE_SOLID;
	modes[4] = MODE_RING;
	modes[5] = MODE_TEXT;
	modes[6] = MODE_BLUR;

	/* A shape's own image comes first, on either look, whatever else exists. */
	for (mode = 0; mode < 7; mode++) {
		check_int(glass_lite_set(modes[mode], 0, 1, 1, 1, 1), 0, "G2 glass look: own first");
		check_int(glass_lite_set(modes[mode], 1, 1, 1, 1, 1), 0, "G2 plain: own first");
		check_int(glass_lite_set(modes[mode], 1, 1, 0, 0, 0), 0, "G2 plain: own with nothing else");
	}

	/* Then the backdrop's. */
	for (mode = 0; mode < 7; mode++) {
		check_int(glass_lite_set(modes[mode], 0, 0, 1, 1, 1), 1, "G2 glass look: backdrop");
		check_int(glass_lite_set(modes[mode], 1, 0, 1, 1, 1), 1, "G2 plain: backdrop");
	}

	/* The glass look's blurred wallpaper otherwise, for every mode, as it always was. */
	for (mode = 0; mode < 7; mode++) {
		check_int(glass_lite_set(modes[mode], 0, 0, 0, 0, 0), 2, "G2 glass look: blurred");
		check_int(glass_lite_set(modes[mode], 0, 0, 0, 1, 1), 2, "G2 glass look: blurred with atlas");
	}

	/* The plain look: a solid or a ring binds the atlas's set, else the tiles'. */
	check_int(glass_lite_set(MODE_SOLID, 1, 0, 0, 1, 1), 3, "G2 plain: solid, atlas");
	check_int(glass_lite_set(MODE_RING, 1, 0, 0, 1, 1), 3, "G2 plain: ring, atlas");
	check_int(glass_lite_set(MODE_SOLID, 1, 0, 0, 1, 0), 3, "G2 plain: solid, atlas only");
	check_int(glass_lite_set(MODE_SOLID, 1, 0, 0, 0, 1), 4, "G2 plain: solid, tiles only");
	check_int(glass_lite_set(MODE_RING, 1, 0, 0, 0, 1), 4, "G2 plain: ring, tiles only");
	check_int(glass_lite_set(MODE_SOLID, 1, 0, 0, 0, 0), -1, "G2 plain: solid, no set");
	check_int(glass_lite_set(MODE_RING, 1, 0, 0, 0, 0), -1, "G2 plain: ring, no set");

	/* The plain look draws no other shape without an image of its own. */
	check_int(glass_lite_set(MODE_IMAGE, 1, 0, 0, 1, 1), -1, "G2 plain: image without an image");
	check_int(glass_lite_set(MODE_TEXT, 1, 0, 0, 1, 1), -1, "G2 plain: text without an image");
	check_int(glass_lite_set(MODE_GLASS, 1, 0, 0, 1, 1), -1, "G2 plain: glass without an image");
	check_int(glass_lite_set(MODE_SHADOW, 1, 0, 0, 1, 1), -1, "G2 plain: shadow without an image");
	check_int(glass_lite_set(MODE_BLUR, 1, 0, 0, 1, 1), -1, "G2 plain: blur without an image");
}

/*
 * Makes a server with a compositor and a look's record, of the plain look or
 * a glass look's, with a wallpaper and a blurred copy that look made.
 */
static struct kwl_server *
make_server(
	unsigned lite)
{
	struct kwl_server *server;
	struct kwl_compose *compose;
	struct kwl_glass *glass;

	/* The server, its compositor and the record. */
	server = calloc(1, sizeof(*server));
	compose = calloc(1, sizeof(*compose));
	glass = calloc(1, sizeof(*glass));
	if (server == NULL || compose == NULL || glass == NULL) {
		printf("FAIL: no memory\n");
		exit(1);
	}
	server->compose = compose;
	compose->glass = glass;
	glass->lite = lite;

	/* The images a glass look would have made. */
	glass->wallpaper.image = (VkImage)(uintptr_t)0x10;
	glass->wallpaper.set = (VkDescriptorSet)(uintptr_t)0x20;
	glass->wallpaper.version = 7U;
	glass->blurred.image = (VkImage)(uintptr_t)0x30;
	glass->blurred.set = (VkDescriptorSet)(uintptr_t)0x40;
	return server;
}

/*
 * Frees a server made.
 */
static void
free_server(
	struct kwl_server *server)
{
	free(server->compose->glass);
	free(server->compose);
	free(server);
}

/*
 * G3: a record of the plain look makes no wallpaper and hands none out; a
 * glass look's record hands out its images.
 */
static void
case_record(void)
{
	struct kwl_server *server;
	unsigned before;

	before = images_created;

	/* The plain look's record. */
	server = make_server(1U);
	check_int(kwl_glass_landscape(server), ENODEV, "G3 landscape");
	check_int(kwl_glass_wallpaper_begin(server, "/nonexistent"), ENODEV, "G3 wallpaper begin");
	check_int(kwl_glass_resize(server), 0, "G3 resize");
	check(glass_wallpaper_set(server) == VK_NULL_HANDLE, "G3 wallpaper set");
	check(glass_blurred(server) == NULL, "G3 blurred");
	check(kwl_glass_wallpaper(server) == NULL, "G3 wallpaper");
	check_int(kwl_glass_lite(server), 1, "G4 lite record");
	check_int(images_created, before, "G3 no image was made");
	check_int(server->dirty, 0, "G3 resize leaves the output alone");
	free_server(server);

	/* A glass look's record gives its images as it did. */
	server = make_server(0U);
	check(glass_wallpaper_set(server) == (VkDescriptorSet)(uintptr_t)0x20, "G3 glass look: wallpaper set");
	check(glass_blurred(server) == &server->compose->glass->blurred, "G3 glass look: blurred");
	check(kwl_glass_wallpaper(server) == &server->compose->glass->wallpaper, "G3 glass look: wallpaper");
	check_int(kwl_glass_lite(server), 0, "G4 glass record");
	free_server(server);

	/* No record, no compositor. */
	server = make_server(0U);
	free(server->compose->glass);
	server->compose->glass = NULL;
	check_int(kwl_glass_lite(server), 0, "G4 no record");
	check_int(kwl_glass_landscape(server), ENODEV, "G4 no record: landscape");
	check(glass_blurred(server) == NULL, "G4 no record: blurred");
	check(kwl_glass_wallpaper(server) == NULL, "G4 no record: wallpaper");
	free(server->compose);
	server->compose = NULL;
	check_int(kwl_glass_lite(server), 0, "G4 no compositor");
	free(server);
}

/*
 * G3: a blur job that arrives after the look became the plain look's is
 * dropped with ENODEV, writes no image and answers the request.
 */
static void
case_blur_job(void)
{
	struct kwl_server *server;
	struct glass_blur_job *job;
	unsigned before;

	before = images_created;

	/* The job: a request of the settings for a picture. */
	job = calloc(1, sizeof(*job));
	if (job == NULL) {
		printf("FAIL: no memory\n");
		exit(1);
	}
	job->width = 1280U;
	job->height = 720U;
	job->block = 4U;
	job->answer = 1U;
	snprintf(job->path, sizeof(job->path), "%s", "/nonexistent");

	/* The plain look's record has nowhere to put it. */
	memset(&glass_answer, 0, sizeof(glass_answer));
	server = make_server(1U);
	blur_apply(server, job);
	check_int(glass_answer.done, 1, "G3 job answered");
	check_int(glass_answer.error, ENODEV, "G3 job answered ENODEV");
	check_int(images_created, before, "G3 job made no image");
	check_int(server->dirty, 0, "G3 job did not ask for a frame");
	check_int(server->compose->glass->wallpaper.version, 7, "G3 job left the wallpaper");
	free_server(server);
	free(job);
}

/*
 * G5: a shadow and a blur are not drawn on the plain look: the draw returns
 * before it reaches anything of the compositor (the stubs of this test are
 * absent, so reaching one ends the test).
 */
static void
case_shapes(void)
{
	struct kwl_server *server;
	struct glass_shape shape;

	server = make_server(1U);

	glass_shape_init(&shape, 0.0f, 0.0f, 10.0f, 10.0f);
	shape.mode = MODE_SHADOW;
	glass_shape_draw(server, NULL, &shape);
	shape.mode = MODE_BLUR;
	glass_shape_draw(server, NULL, &shape);
	check(1, "G5 shadow and blur are not drawn");

	free_server(server);
}

/*
 * G4: the look's record is marked by kwl_glass_lite only for the plain look.
 */
static void
case_lite(void)
{
	struct kwl_server *server;

	server = make_server(1U);
	server->compose->glass->lite = 0U;
	check_int(kwl_glass_lite(server), 0, "G4 lite cleared");
	server->compose->glass->lite = 1U;
	check_int(kwl_glass_lite(server), 1, "G4 lite set");
	free_server(server);
}
