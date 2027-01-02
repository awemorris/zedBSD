/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the solid look (userland/desktop/wayland/settings.c,
 * glass.c): how a session comes to draw it, and how it draws.
 *
 * S1 checks the choice: the command line's --solid is desktop.look's default,
 * the file's value comes over it unless the command line's look is fixed, the
 * plain look and the login screen never draw it, and a change after the start
 * leaves the look as it is.
 *
 * S2 checks the drawing's rules: the shapes the glass is drawn as (an opaque
 * grey the glass's alpha tints, the dark glass a dark grey drawn light, no
 * blur, the rest as asked), the wallpaper's one colour, a wallpaper chosen
 * refused, no backdrop, and the windows' opacity fixed.
 *
 * S3 checks the dark appearance's ground: which glass takes the system bar's
 * black, and what that black is at the opacities the glass is asked with; and
 * that a warning's words read there (WCAG 2: 4.5 to 1) on the brightest grey
 * the dark glass is drawn.
 *
 * The expected values are worked out from the rules written in settings.c
 * and glass.c and the design, not from the output.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -Iapps/keiland/include -no-pie -Wl,--unresolved-symbols=ignore-all \
 *    -fsanitize=address,undefined tests/wayland-glass-solid-host-test.c \
 *    -o <out> -pthread -lm && <out>
 */

#include "userland/desktop/settings-keys/settings-keys.c"
#include "userland/desktop/wayland/settings-store.c"
#include "userland/desktop/wayland/settings.c"
#include "userland/desktop/wayland/glass.c"
#include "userland/desktop/wayland/backdrop.c"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void check_int(long long got, long long want, const char *name);
static struct kwl_server *make_server(unsigned glass, unsigned greeter, unsigned option, const char *file);
static void free_server(struct kwl_server *server);
static void check_float(float got, float want, const char *name);
static void case_choice(void);
static void case_shapes(void);
static void case_dark_ground(void);
static void case_dark_text(void);
static float text_contrast(const float *color, float grey);
static void case_ground(void);
static void case_refusals(void);
static void case_opacity(void);

/*
 * Stub of the host image creation: the wallpaper is not made on the host.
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
	return VK_ERROR_INITIALIZATION_FAILED;
}

int
main(void)
{
	case_choice();
	case_shapes();
	case_dark_ground();
	case_dark_text();
	case_ground();
	case_refusals();
	case_opacity();

	printf("glass-solid host test: %u checks, %u failures\n", checks, failures);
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
 * Records the check that a colour channel is the wanted one, to a thousandth.
 */
static void
check_float(
	float got,
	float want,
	const char *name)
{
	checks++;
	if (got > want - 0.001f && got < want + 0.001f)
		return;

	failures++;
	printf("FAIL: %s: got %f, want %f\n", name, (double)got, (double)want);
}

/*
 * Makes a server whose settings are opened as a session does at its start,
 * up to desktop.look: the command line's option is the default, the file
 * (NULL: none) is read over it.
 */
static struct kwl_server *
make_server(
	unsigned glass,
	unsigned greeter,
	unsigned option,
	const char *file)
{
	struct kwl_server *server;
	struct kwl_settings_store *store;
	const char *folder;
	char home[256];
	char path[300];
	FILE *conf;

	/* The server and the store. */
	server = calloc(1, sizeof(*server));
	store = calloc(1, sizeof(*store));
	if (server == NULL || store == NULL) {
		printf("FAIL: no memory\n");
		exit(1);
	}
	server->glass = glass;
	server->greeter = greeter;
	server->glass_solid = option;

	/* A home under the build's own folder, with the file the case wants. */
	folder = getenv("TMPDIR");
	if (folder == NULL || folder[0] != '/')
		folder = "/nonexistent";
	(void)snprintf(home, sizeof(home), "%s/solid-home", folder);
	(void)snprintf(path, sizeof(path), "%s/.config", home);
	(void)mkdir(home, 0700);
	(void)mkdir(path, 0700);
	(void)snprintf(path, sizeof(path), "%s/.config/keiland", home);
	(void)mkdir(path, 0700);
	(void)snprintf(path, sizeof(path), "%s/.config/keiland/desktop.conf", home);
	if (file == NULL) {
		(void)unlink(path);
	} else {
		conf = fopen(path, "w");
		if (conf == NULL) {
			printf("FAIL: cannot write %s\n", path);
			exit(1);
		}
		(void)fputs(file, conf);
		(void)fclose(conf);
	}

	/* What kwl_settings_open does before the look is made, for this key. */
	(void)kwl_settings_store_open(store, home);
	settings_look_default(store, server);
	(void)kwl_settings_store_load(store);
	server->settings = store;
	settings_apply(server, "desktop.look", 1);
	return server;
}

/*
 * Frees a server made.
 */
static void
free_server(
	struct kwl_server *server)
{
	kwl_settings_store_close(server->settings);
	free(server->settings);
	free(server);
}

/*
 * S1: how the look is chosen.
 *
 * No option and no file: glass (0).  The option alone: solid (1).  The file's
 * value over the option, either way.  The plain look (no glass) and the login
 * screen never solid, whatever the option and the file say.  A look the
 * command line fixed (--simple, --glass) holds against the file, either way,
 * and the solid one still makes the windows opaque.  A change made after the
 * start (starting 0) does not move the look in use.  The key is a
 * number of 0 to 1, kept in the file, and the store has room for the table.
 */
static void
case_choice(void)
{
	const struct kl_settings_key *key;
	struct kwl_settings_entry *entry;
	struct kwl_server *server;
	int error;

	server = make_server(1U, 0U, 0U, NULL);
	check_int(server->glass_solid, 0, "S1 glass, no option, no file: glass");
	free_server(server);

	server = make_server(1U, 0U, 1U, NULL);
	check_int(server->glass_solid, 1, "S1 glass, --solid: solid");
	free_server(server);

	server = make_server(1U, 0U, 1U, "desktop.look=0\n");
	check_int(server->glass_solid, 0, "S1 glass, --solid, file 0: glass");
	free_server(server);

	server = make_server(1U, 0U, 0U, "desktop.look=1\n");
	check_int(server->glass_solid, 1, "S1 glass, file 1: solid");
	free_server(server);

	server = make_server(1U, 0U, 0U, "desktop.look=7\n");
	check_int(server->glass_solid, 1, "S1 glass, file 7 moved into the range: solid");
	free_server(server);

	server = make_server(1U, 0U, 0U, "desktop.look=x\n");
	check_int(server->glass_solid, 0, "S1 glass, file not a number: glass");
	free_server(server);

	server = make_server(0U, 0U, 1U, "desktop.look=1\n");
	check_int(server->glass_solid, 0, "S1 plain look, option and file: never solid");
	free_server(server);

	server = make_server(1U, 1U, 1U, "desktop.look=1\n");
	check_int(server->glass_solid, 0, "S1 login screen, option and file: never solid");
	free_server(server);

	/* A fixed solid look holds against a file that says glass, and its windows are opaque. */
	server = make_server(1U, 0U, 1U, "desktop.look=0\n");
	server->look_fixed = 1U;
	server->glass_solid = 1U;
	settings_apply(server, "desktop.look", 1);
	check_int(server->glass_solid, 1, "S1 fixed solid, file 0: solid");
	check_float(server->window_opacity, 1.0f, "S1 fixed solid: opaque windows");
	free_server(server);

	/* A fixed glass look holds against a file that says solid. */
	server = make_server(1U, 0U, 0U, "desktop.look=1\n");
	server->look_fixed = 1U;
	server->glass_solid = 0U;
	settings_apply(server, "desktop.look", 1);
	check_int(server->glass_solid, 0, "S1 fixed glass, file 1: glass");
	free_server(server);

	/* A change after the start is the next login's: the look in use stays. */
	server = make_server(1U, 0U, 0U, NULL);
	error = kwl_settings_store_choose(server->settings, "desktop.look", "1");
	check_int(error, 0, "S1 runtime choose is accepted");
	settings_apply(server, "desktop.look", 0);
	check_int(server->glass_solid, 0, "S1 runtime change to 1 leaves glass");
	entry = kwl_settings_store_find(server->settings, "desktop.look");
	check(entry != NULL && entry->chosen && strcmp(entry->value, "1") == 0, "S1 runtime change is held in the store");
	free_server(server);

	server = make_server(1U, 0U, 1U, NULL);
	error = kwl_settings_store_choose(server->settings, "desktop.look", "0");
	check_int(error, 0, "S1 runtime choose 0 is accepted");
	settings_apply(server, "desktop.look", 0);
	check_int(server->glass_solid, 1, "S1 runtime change to 0 leaves solid");
	free_server(server);

	/* The pure rule. */
	check_int(settings_look_solid(1U, 0U, 1), 1, "S1 rule: glass, session, 1");
	check_int(settings_look_solid(1U, 0U, 0), 0, "S1 rule: glass, session, 0");
	check_int(settings_look_solid(0U, 0U, 1), 0, "S1 rule: no glass");
	check_int(settings_look_solid(1U, 1U, 1), 0, "S1 rule: greeter");

	/* The key: a kept 0..1 number, default 0, and room in the store. */
	key = kl_settings_key_find("desktop.look");
	check(key != NULL, "S1 key exists");
	if (key != NULL) {
		check_int(key->type, KL_SETTINGS_TYPE_INT, "S1 key is an int");
		check_int(key->minimum, 0, "S1 key minimum");
		check_int(key->maximum, 1, "S1 key maximum");
		check_int(key->fallback, 0, "S1 key default");
		check_int(key->resolver, KL_SETTINGS_RESOLVER_COMPOSITOR, "S1 key resolver");
		check((key->flags & KL_SETTINGS_KEY_KEPT) != 0U, "S1 key is kept");
	}
	server = make_server(1U, 0U, 0U, NULL);
	check(server->settings->count < KWL_SETTINGS_ENTRIES, "S1 the store has room beyond the table");
	check(kwl_settings_store_find(server->settings, "phone.backend") != NULL, "S1 an old key is still held");
	check(kwl_settings_store_find(server->settings, "power.lock") != NULL, "S1 the last compositor key is still held");
	free_server(server);
}

/*
 * S2: the shape the solid look draws for a shape asked for.
 *
 * Glass is the opaque light grey (0.93, 0.94, 0.96) moved towards the glass's
 * colour by its alpha: white at 0.34 gives 0.93 + 0.07 * 0.34 and so on; at
 * alpha 0 the grey itself, at 1 the colour itself.  Its edge goes, its alpha
 * is 1 and its opacity stays.  The dark glass (mode -1, or glass asked to be
 * dark) is the dark grey (0.15, 0.16, 0.18) tinted the same way, drawn light.
 * The blur is not drawn; shadows, images, solids, outlines and text are as
 * asked.
 */
static void
case_shapes(void)
{
	struct glass_shape in;
	struct glass_shape out;
	float modes[5];
	unsigned index;
	int drawn;

	/* White glass at 0.34. */
	glass_shape_init(&in, 10.0f, 20.0f, 100.0f, 50.0f);
	in.mode = MODE_GLASS;
	in.color[0] = 1.0f;
	in.color[1] = 1.0f;
	in.color[2] = 1.0f;
	in.color[3] = 0.34f;
	in.edge = 0.8f;
	in.opacity = 0.7f;
	in.radius = 14.0f;
	drawn = glass_solid_shape(&in, &out);
	check_int(drawn, 1, "S2 glass is drawn");
	check_int((long long)out.mode, (long long)MODE_SOLID, "S2 glass becomes a solid");
	check_float(out.color[0], 0.9538f, "S2 white glass red");
	check_float(out.color[1], 0.9604f, "S2 white glass green");
	check_float(out.color[2], 0.9736f, "S2 white glass blue");
	check_float(out.color[3], 1.0f, "S2 glass alpha is 1");
	check_float(out.edge, 0.0f, "S2 glass has no edge");
	check_float(out.opacity, 0.7f, "S2 glass keeps its opacity");
	check_float(out.radius, 14.0f, "S2 glass keeps its radius");
	check_float(out.quad[2], 100.0f, "S2 glass keeps its quad");
	check_int(out.light, 0, "S2 light glass is not drawn light");

	/* Alpha 0 is the grey; alpha 1 the colour. */
	in.color[3] = 0.0f;
	(void)glass_solid_shape(&in, &out);
	check_float(out.color[0], 0.93f, "S2 alpha 0 is the grey: red");
	check_float(out.color[2], 0.96f, "S2 alpha 0 is the grey: blue");
	in.color[0] = 0.2f;
	in.color[1] = 0.3f;
	in.color[2] = 0.4f;
	in.color[3] = 1.0f;
	(void)glass_solid_shape(&in, &out);
	check_float(out.color[0], 0.2f, "S2 alpha 1 is the colour: red");
	check_float(out.color[1], 0.3f, "S2 alpha 1 is the colour: green");
	check_float(out.color[2], 0.4f, "S2 alpha 1 is the colour: blue");

	/* The dark glass, as mode -1 and as glass asked to be dark. */
	glass_shape_init(&in, 0.0f, 0.0f, 10.0f, 10.0f);
	in.mode = -1.0f;
	in.color[3] = 0.5f;
	drawn = glass_solid_shape(&in, &out);
	check_int(drawn, 1, "S2 dark glass is drawn");
	check_int((long long)out.mode, (long long)MODE_SOLID, "S2 dark glass becomes a solid");
	check_float(out.color[0], 0.075f, "S2 dark glass red");
	check_float(out.color[1], 0.08f, "S2 dark glass green");
	check_float(out.color[2], 0.09f, "S2 dark glass blue");
	check_float(out.color[3], 1.0f, "S2 dark glass alpha is 1");
	check_int(out.light, 1, "S2 dark glass is drawn light");
	check_int(out.dark_glass, 0, "S2 dark glass flag is gone");

	glass_shape_init(&in, 0.0f, 0.0f, 10.0f, 10.0f);
	in.mode = MODE_GLASS;
	in.dark_glass = 1U;
	in.color[0] = 0.5f;
	in.color[1] = 0.5f;
	in.color[2] = 0.5f;
	in.color[3] = 0.0f;
	(void)glass_solid_shape(&in, &out);
	check_float(out.color[0], 0.15f, "S2 asked-dark glass at alpha 0: red");
	check_float(out.color[2], 0.18f, "S2 asked-dark glass at alpha 0: blue");
	check_int(out.light, 1, "S2 asked-dark glass is drawn light");
	check_int(out.dark_glass, 0, "S2 asked-dark flag is gone");

	/* The blur is not drawn. */
	glass_shape_init(&in, 0.0f, 0.0f, 10.0f, 10.0f);
	in.mode = MODE_BLUR;
	drawn = glass_solid_shape(&in, &out);
	check_int(drawn, 0, "S2 blur is not drawn");

	/* The others are as asked. */
	modes[0] = MODE_SHADOW;
	modes[1] = MODE_IMAGE;
	modes[2] = MODE_SOLID;
	modes[3] = MODE_RING;
	modes[4] = MODE_TEXT;
	for (index = 0; index < 5U; index++) {
		glass_shape_init(&in, 1.0f, 2.0f, 30.0f, 40.0f);
		in.mode = modes[index];
		in.color[0] = 0.25f;
		in.color[3] = 0.5f;
		in.edge = 0.4f;
		in.dark_glass = 1U;
		drawn = glass_solid_shape(&in, &out);
		check_int(drawn, 1, "S2 other shapes are drawn");
		check(memcmp(&in, &out, sizeof(in)) == 0, "S2 other shapes are as asked");
	}
}

/*
 * S3: the ground of the windows and the popups in the dark appearance.
 *
 * White glass takes the bar's black (0.07, 0.094, 0.14 at 0.64), and denser
 * glass covers the rest with the solid look's dark grey (0.15, 0.16, 0.18):
 * at 1 that is 0.07 * 0.64 + 0.15 * 0.36 = 0.0988, 0.11776 and 0.1544, the
 * bar of the solid look.  The light appearance, a shape kept light, colours
 * kept as they are, a glass that asks to be dark, the wash of a whole screen
 * and a glass of another colour do not take it.
 */
static void
case_dark_ground(void)
{
	struct kwl_server *server;
	struct glass_shape shape;
	float color[4];
	int taken;

	/* A glass look's server in the dark appearance, and a window's white glass. */
	server = make_server(1U, 0U, 0U, "");
	server->dark = 1;
	glass_shape_init(&shape, 0.0f, 0.0f, 10.0f, 10.0f);
	shape.mode = MODE_GLASS;
	shape.color[0] = 1.0f;
	shape.color[1] = 1.0f;
	shape.color[2] = 1.0f;
	shape.color[3] = 0.34f;
	taken = glass_ground_dark(server, &shape);
	check_int(taken, 1, "S3 white glass takes the bar's black");

	/* A shape kept light does not. */
	shape.light = 1U;
	taken = glass_ground_dark(server, &shape);
	check_int(taken, 0, "S3 a light shape does not");
	shape.light = 0U;

	/* Nor does a glass that asks to be dark: it has the bar's colours itself. */
	shape.dark_glass = 1U;
	taken = glass_ground_dark(server, &shape);
	check_int(taken, 0, "S3 dark glass does not");
	shape.dark_glass = 0U;

	/* Nor the wash of a whole screen, which the cards on it stand out from. */
	shape.wash = 1U;
	taken = glass_ground_dark(server, &shape);
	check_int(taken, 0, "S3 a whole screen's wash does not");
	shape.wash = 0U;

	/* Nor a solid colour. */
	shape.mode = MODE_SOLID;
	taken = glass_ground_dark(server, &shape);
	check_int(taken, 0, "S3 a solid does not");
	shape.mode = MODE_GLASS;

	/* Nor the glass between a window's cards, which has no colour. */
	shape.color[1] = 0.0f;
	taken = glass_ground_dark(server, &shape);
	check_int(taken, 0, "S3 glass of another colour does not");
	shape.color[1] = 1.0f;

	/* Nor anything while the colours are kept. */
	server->keep_colours = 1U;
	taken = glass_ground_dark(server, &shape);
	check_int(taken, 0, "S3 kept colours do not");
	server->keep_colours = 0U;

	/* Nor anything in the light appearance. */
	server->dark = 0;
	taken = glass_ground_dark(server, &shape);
	check_int(taken, 0, "S3 the light appearance does not");
	free_server(server);

	/* Thin glass is the bar's glass exactly. */
	glass_ground_color(0.34f, color);
	check_float(color[0], 0.07f, "S3 thin glass red");
	check_float(color[1], 0.094f, "S3 thin glass green");
	check_float(color[2], 0.14f, "S3 thin glass blue");
	check_float(color[3], 0.64f, "S3 thin glass covers as the bar does");

	/* Opaque glass is the solid look's bar. */
	glass_ground_color(1.0f, color);
	check_float(color[0], 0.0988f, "S3 opaque glass red");
	check_float(color[1], 0.11776f, "S3 opaque glass green");
	check_float(color[2], 0.1544f, "S3 opaque glass blue");
	check_float(color[3], 1.0f, "S3 opaque glass is opaque");
}

/*
 * The words of a saturated colour in the dark appearance: the warning's deep
 * red is lightened until it reads and stays red, a light accent and the greys
 * are left alone.
 */
static void
case_dark_text(void)
{
	static const float warning[4] = { 0.72f, 0.12f, 0.10f, 1.0f };
	static const float accent[4] = { 0.51f, 0.71f, 1.0f, 1.0f };
	static const float soft[4] = { 0.66f, 0.62f, 0.54f, 0.6f };
	float color[4];

	/* The warning does not read as the light appearance draws it. */
	glass_dark_color(warning, color);
	check(text_contrast(color, 0.15f) < 4.5f, "the deep red is dark on the dark glass");

	/* It reads as text, from black up to the brightest dark glass, and is still red. */
	glass_dark_text_color(color);
	check(text_contrast(color, 0.0f) >= 4.5f, "the warning reads on black");
	check(text_contrast(color, 0.2f) >= 4.5f, "the warning reads on the brightest dark glass");
	check(color[0] > color[1] + 0.2f && color[0] > color[2] + 0.2f, "the warning is still red");
	check_float(color[3], 1.0f, "the warning's opacity");

	/* An accent's light text colour is as it was. */
	memcpy(color, accent, sizeof(color));
	glass_dark_text_color(color);
	check(memcmp(color, accent, sizeof(color)) == 0, "a light accent is left as it is");

	/* A grey is as it was, however dark. */
	memcpy(color, soft, sizeof(color));
	glass_dark_text_color(color);
	check(memcmp(color, soft, sizeof(color)) == 0, "a grey is left as it is");
}

/*
 * Gives the contrast (WCAG 2) of a colour with a darker grey.
 */
static float
text_contrast(
	const float *color,
	float grey)
{
	float luminance;
	float ground;

	/* The luminances, with the exponent of 2.2 for the curve. */
	luminance = 0.2126f * powf(color[0], 2.2f) + 0.7152f * powf(color[1], 2.2f) + 0.0722f * powf(color[2], 2.2f);
	ground = powf(grey, 2.2f);
	return (luminance + 0.05f) / (ground + 0.05f);
}

/*
 * S2: the wallpaper's colour.
 *
 * In the solid look every pixel of the ground is the one colour (0.31, 0.36,
 * 0.43), wherever it is and whatever the output's size; in the glass look the
 * landscape's pixels differ from place to place.
 */
static void
case_ground(void)
{
	float first[3];
	float other[3];
	uint32_t places[5][2];
	unsigned index;

	places[0][0] = 0U;
	places[0][1] = 0U;
	places[1][0] = 100U;
	places[1][1] = 50U;
	places[2][0] = 1279U;
	places[2][1] = 719U;
	places[3][0] = 640U;
	places[3][1] = 400U;
	places[4][0] = 30U;
	places[4][1] = 690U;

	glass_ground_solid = 1U;
	for (index = 0; index < 5U; index++) {
		wallpaper_pixel(places[index][0], places[index][1], 1280U, 720U, other);
		check_float(other[0], 0.31f, "S2 ground red");
		check_float(other[1], 0.36f, "S2 ground green");
		check_float(other[2], 0.43f, "S2 ground blue");
	}
	wallpaper_pixel(5U, 5U, 640U, 360U, other);
	check_float(other[0], 0.31f, "S2 ground at another size");

	glass_ground_solid = 0U;
	wallpaper_pixel(places[0][0], places[0][1], 1280U, 720U, first);
	wallpaper_pixel(places[3][0], places[3][1], 1280U, 720U, other);
	check(first[0] != other[0] || first[1] != other[1] || first[2] != other[2], "S2 landscape differs from place to place");
}

/*
 * S2: the solid look answers a chosen wallpaper with ENOTSUP, makes no
 * backdrop, and tells itself apart from the plain look and the glass look.
 */
static void
case_refusals(void)
{
	struct kwl_server *server;
	struct kwl_compose *compose;
	struct kwl_glass *glass;
	int error;

	server = calloc(1, sizeof(*server));
	compose = calloc(1, sizeof(*compose));
	glass = calloc(1, sizeof(*glass));
	if (server == NULL || compose == NULL || glass == NULL) {
		printf("FAIL: no memory\n");
		exit(1);
	}
	server->compose = compose;
	compose->glass = glass;
	server->glass = 1U;

	/* The glass look: a path that is not there is the file's error, the backdrop is tried. */
	check_int(kwl_glass_solid(server), 0, "S2 glass look is not solid");
	error = kwl_glass_wallpaper_begin(server, "/nonexistent/solid-test.ppm");
	check_int(error, ENOENT, "S2 glass look: the file's error");

	/* The solid look. */
	server->glass_solid = 1U;
	check_int(kwl_glass_solid(server), 1, "S2 solid look is solid");
	error = kwl_glass_wallpaper_begin(server, "/nonexistent/solid-test.ppm");
	check_int(error, ENOTSUP, "S2 solid look refuses a wallpaper");
	check_int((int)settings_result_of(error), (int)KL_SYSTEM_RESULT_UNSUPPORTED, "S3 the refusal reaches Settings as unsupported");
	error = kwl_backdrop_begin(server, NULL);
	check_int(error, 0, "S2 solid look has no backdrop");
	check_int(compose->backdrop.state, BACKDROP_UNTRIED, "S2 solid look does not try the backdrop's images");

	/* Only the glass look is solid. */
	server->glass = 0U;
	check_int(kwl_glass_solid(server), 0, "S2 no glass look is not solid");

	/* The plain look's record has no wallpaper at all. */
	server->glass = 1U;
	glass->lite = 1U;
	error = kwl_glass_wallpaper_begin(server, "/nonexistent/solid-test.ppm");
	check_int(error, ENODEV, "S2 plain look: no wallpaper, as before");

	free(glass);
	free(compose);
	free(server);
}

/*
 * S2: the windows are opaque in the solid look whatever the settings hold,
 * and as the settings say in the glass look.
 *
 * The file holds an opacity of 90 and frosted panels: the glass look has 0.9
 * and frosted panels (panels_opaque 0); the solid look 1.0 and opaque panels.
 * The settings keep the values chosen either way.
 */
static void
case_opacity(void)
{
	struct kwl_settings_entry *entry;
	struct kwl_server *server;

	server = make_server(1U, 0U, 0U, "window.opacity=90\nwindow.frosted=1\n");
	check_float(server->window_opacity, 0.9f, "S2 glass look: the chosen opacity");
	check_int(server->panels_opaque, 0, "S2 glass look: frosted panels");
	free_server(server);

	server = make_server(1U, 0U, 0U, "window.opacity=90\nwindow.frosted=1\ndesktop.look=1\n");
	check_int(server->glass_solid, 1, "S2 solid look chosen by the file");
	check_float(server->window_opacity, 1.0f, "S2 solid look: opaque windows");
	check_int(server->panels_opaque, 1, "S2 solid look: opaque panels");
	entry = kwl_settings_store_find(server->settings, "window.opacity");
	check(entry != NULL && entry->chosen && strcmp(entry->value, "90") == 0, "S2 solid look keeps the chosen opacity");
	entry = kwl_settings_store_find(server->settings, "window.frosted");
	check(entry != NULL && entry->chosen && strcmp(entry->value, "1") == 0, "S2 solid look keeps the frosted choice");
	free_server(server);

	server = make_server(1U, 0U, 1U, NULL);
	check_float(server->window_opacity, 1.0f, "S2 --solid: opaque windows");
	check_int(server->panels_opaque, 1, "S2 --solid: opaque panels");
	free_server(server);
}
