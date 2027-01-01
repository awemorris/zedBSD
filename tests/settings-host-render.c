/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Drives Settings' user interface on the host without Wayland or Vulkan and
 * writes rendered frames as binary PPM images.
 *
 *   settings-render [OPTION]... ACTION...
 *
 * Options:
 *   --font=PATH        font file (default userland/desktop/fonts/mahora/Mahora-Regular.ttf)
 *   --fallback=PATH    font for the glyphs the font lacks (a host CJK font; none by default)
 *   --size=WxH         canvas dimensions (default SE_WIDTH x SE_HEIGHT)
 *   --page=WORD        initial page word (default home)
 *   --network=SCENARIO fake network scenario (wifi, down; default wifi)
 *   --cloud=SCENE      fake online accounts (settings-host-stubs.c; default three)
 *   --cloud-result=R   how a change of an account's uses ends (ok, sign-in, failed, offline, hold)
 *   --lang=CODE        draw in a language of userland/desktop/locale (default English)
 *   --dark             select dark appearance
 *   --glass            draw on the compositor's glass: the ground clear, the panes tinted
 *
 * Actions:
 *   move=X,Y  click=X,Y  scroll=PIXELS  key=CODE[:MODS]  control=N
 *   repeat=CODE (a held key's repeat)
 *   action=N  draw=PATH  hits  state  cloud=EVENT (settings-host-stubs.c)
 *   raw=PATH  (the frame with its alpha: R, G, B, A bytes, premultiplied)
 *   panels    (the parts of the frame that stand on the glass)
 */

#include "settings.h"

#include "ui/internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void host_network_fake(struct se_app *app, const char *scenario);
void host_set_appearance(unsigned mode);
void host_cloud_fake(const char *scene, const char *result);
void host_cloud_event(const char *name);

static void
host_event(
	struct se_app *app,
	unsigned type,
	int x,
	int y,
	uint32_t button,
	int pressed,
	uint32_t key,
	uint32_t modifiers)
{
	struct se_event event;

	memset(&event, 0, sizeof(event));
	event.type = type;
	event.x = x;
	event.y = y;
	event.button = button;
	event.pressed = pressed;
	event.key = key;
	event.modifiers = modifiers;
	event.time = app->now;
	se_ui_event(app, &event);
}

static int
host_write_ppm(const char *path, const uint32_t *pixels, int width, int height)
{
	FILE *file;
	uint32_t pixel;
	unsigned alpha;
	unsigned char rgb[3];
	int index;
	int channel;

	file = fopen(path, "wb");
	if (file == NULL)
		return -1;
	fprintf(file, "P6\n%d %d\n255\n", width, height);
	for (index = 0; index < width * height; index++) {
		pixel = pixels[index];
		alpha = pixel >> 24;
		for (channel = 0; channel < 3; channel++)
			rgb[channel] = (unsigned char)(((pixel >> (16 - 8 * channel)) & 0xffU) + (0xd8U * (255U - alpha)) / 255U);
		fwrite(rgb, 1, 3, file);
	}
	fclose(file);
	return 0;
}

/* Writes a frame as it is handed to the compositor: four bytes a pixel, premultiplied. */
static int
host_write_raw(const char *path, const uint32_t *pixels, int width, int height)
{
	FILE *file;
	unsigned char rgba[4];
	int index;

	file = fopen(path, "wb");
	if (file == NULL)
		return -1;
	for (index = 0; index < width * height; index++) {
		rgba[0] = (unsigned char)(pixels[index] >> 16);
		rgba[1] = (unsigned char)(pixels[index] >> 8);
		rgba[2] = (unsigned char)pixels[index];
		rgba[3] = (unsigned char)(pixels[index] >> 24);
		fwrite(rgba, 1, 4, file);
	}
	fclose(file);
	return 0;
}

int
main(int argc, char **argv)
{
	struct se_panel panels[SE_PANELS];
	size_t panel_count;
	size_t panel;
	int glass;
	static struct se_app app;
	static struct kl_text text;
	struct kl_canvas canvas;
	struct se_titlebar_state titlebar;
	struct se_event wheel;
	struct se_event held;
	struct se_menu_state menu;
	const struct se_page *page;
	const char *font;
	const char *fallback;
	const char *scenario;
	const char *cloud_scene;
	const char *cloud_result;
	const char *language;
	const char *env_home;
	char home[1024];
	uint32_t *pixels;
	unsigned start;
	unsigned code;
	unsigned mods;
	int width;
	int height;
	int x;
	int y;
	int index;
	int error;

	font = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fallback = NULL;
	width = SE_WIDTH;
	height = SE_HEIGHT;
	start = SE_PAGE_HOME;
	scenario = "wifi";
	cloud_scene = "three";
	cloud_result = "ok";
	language = NULL;
	glass = 0;
	for (index = 1; index < argc && strncmp(argv[index], "--", 2) == 0; index++) {
		if (strncmp(argv[index], "--font=", 7) == 0)
			font = argv[index] + 7;
		if (strncmp(argv[index], "--fallback=", 11) == 0)
			fallback = argv[index] + 11;
		if (strncmp(argv[index], "--size=", 7) == 0)
			(void)sscanf(argv[index] + 7, "%dx%d", &width, &height);
		if (strncmp(argv[index], "--network=", 10) == 0)
			scenario = argv[index] + 10;
		if (strncmp(argv[index], "--lang=", 7) == 0)
			language = argv[index] + 7;
		if (strncmp(argv[index], "--cloud=", 8) == 0)
			cloud_scene = argv[index] + 8;
		if (strncmp(argv[index], "--cloud-result=", 15) == 0)
			cloud_result = argv[index] + 15;
		if (strcmp(argv[index], "--dark") == 0) {
			host_set_appearance(KL_APPEARANCE_DARK);
			keiui_theme_set(KL_APPEARANCE_DARK, KL_ACCENT_BLUE);
			se_palette_set();
		}
		if (strcmp(argv[index], "--glass") == 0)
			glass = 1;
		if (strncmp(argv[index], "--page=", 7) == 0) {
			page = se_page_find(argv[index] + 7);
			if (page != NULL)
				start = page->id;
		}
	}

	kl_text_companions(
		"userland/desktop/fonts/mahora/Mahora-Bold.ttf",
		"userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf");
	error = kl_text_open(&text, font, fallback);
	if (error != 0) {
		fprintf(stderr, "font %s: %d\n", font, error);
		return 1;
	}
	pixels = calloc((size_t)width * (size_t)height, sizeof(uint32_t));
	if (pixels == NULL)
		return 1;
	error = kl_canvas_init(&canvas, pixels, (size_t)width, width, height);
	if (error != 0)
		return 1;

	(void)snprintf(app.about.system, sizeof(app.about.system), "%s", "Host test");
	(void)snprintf(app.about.kernel, sizeof(app.about.kernel), "%s", "Host kernel");
	(void)snprintf(app.about.machine, sizeof(app.about.machine), "%s", "host");
	(void)snprintf(app.about.graphics, sizeof(app.about.graphics), "%s", "Host test (no GPU)");
	(void)snprintf(app.about.display, sizeof(app.about.display), "%dx%d", width, height);
	app.now = 3723000U;
	app.glass = glass;
	host_network_fake(&app, scenario);
	host_cloud_fake(cloud_scene, cloud_result);

	/* The colours of the appearance chosen, as Settings takes them at its start. */
	se_palette_set();

	env_home = getenv("HOST_HOME");
	if (env_home != NULL && env_home[0] != '\0') {
		(void)snprintf(home, sizeof(home), "%s", env_home);
	} else {
		if (getcwd(home, sizeof(home) - 64) == NULL)
			return 1;
		strcat(home, "/build/tmp/settings-host-home");
	}
	(void)mkdir(home, 0700);
	setenv("HOME", home, 1);

	se_look_open(&app, NULL);
	se_ui_init(&app, &text, start);
	if (language != NULL)
		(void)kl_tr_open_directory("userland/desktop/locale", "settings", language);
	if (getenv("HOST_ADMIN") != NULL) {
		app.system = (struct kl_system *)&app;
		app.kl_app = (struct kl_app *)&app;
	}
	se_ui_draw(&app, &canvas);

	for (; index < argc; index++) {
		if (app.system != NULL) {
			se_system_poll(&app);
			se_display_poll(&app);
		}
		se_cloud_poll(&app);
		/* A list of licenses or a text being read is taken before the next action. */
		while (se_licenses_wait(&app) >= 0) {
			(void)usleep(2000);
			se_licenses_poll(&app);
		}
		if (app.dirty != 0)
			se_ui_draw(&app, &canvas);
		if (sscanf(argv[index], "move=%d,%d", &x, &y) == 2) {
			host_event(&app, SE_EVENT_MOTION, x, y, 0, 0, 0, 0);
		} else if (sscanf(argv[index], "click=%d,%d", &x, &y) == 2) {
			host_event(&app, SE_EVENT_MOTION, x, y, 0, 0, 0, 0);
			host_event(&app, SE_EVENT_BUTTON, x, y, SE_BUTTON_LEFT, 1, 0, 0);
			host_event(&app, SE_EVENT_BUTTON, x, y, SE_BUTTON_LEFT, 0, 0, 0);
		} else if (sscanf(argv[index], "scroll=%d", &y) == 1) {
			memset(&wheel, 0, sizeof(wheel));
			wheel.type = SE_EVENT_AXIS;
			wheel.x = app.layout.page.x + 40;
			wheel.y = app.layout.page.y + 40;
			wheel.scroll = y;
			se_ui_event(&app, &wheel);
		} else if (sscanf(argv[index], "key=%u:%u", &code, &mods) == 2) {
			host_event(&app, SE_EVENT_KEY, 0, 0, 0, 1, code, mods);
			host_event(&app, SE_EVENT_KEY, 0, 0, 0, 0, code, mods);
		} else if (sscanf(argv[index], "key=%u", &code) == 1) {
			host_event(&app, SE_EVENT_KEY, 0, 0, 0, 1, code, 0);
			host_event(&app, SE_EVENT_KEY, 0, 0, 0, 0, code, 0);
		} else if (sscanf(argv[index], "repeat=%u", &code) == 1) {
			memset(&held, 0, sizeof(held));
			held.type = SE_EVENT_KEY;
			held.pressed = 1;
			held.repeat = 1;
			held.key = code;
			se_ui_event(&app, &held);
		} else if (sscanf(argv[index], "control=%u", &code) == 1) {
			for (x = app.hit_count - 1; x >= 0; x--) {
				if (app.hits[x].kind == SE_HIT_CONTROL && app.hits[x].index == (int)code)
					break;
			}
			if (x < 0) {
				fprintf(stderr, "no control %u\n", code);
				return 2;
			}
			y = app.hits[x].rect.y + app.hits[x].rect.height / 2;
			code = (unsigned)(app.hits[x].rect.x + app.hits[x].rect.width / 2);
			host_event(&app, SE_EVENT_MOTION, (int)code, y, 0, 0, 0, 0);
			host_event(&app, SE_EVENT_BUTTON, (int)code, y, SE_BUTTON_LEFT, 1, 0, 0);
			host_event(&app, SE_EVENT_BUTTON, (int)code, y, SE_BUTTON_LEFT, 0, 0, 0);
		} else if (sscanf(argv[index], "action=%u", &code) == 1) {
			se_ui_action(&app, code);
		} else if (strncmp(argv[index], "draw=", 5) == 0) {
			while (se_look_wait(&app) >= 0) {
				(void)usleep(10000);
				se_look_poll(&app, app.now);
			}
			se_cloud_poll(&app);
			se_storage_poll(&app, app.now);
			while (se_storage_wait(&app) >= 0) {
				(void)usleep(10000);
				app.now += 10U;
				se_storage_poll(&app, app.now);
			}
			se_ui_draw(&app, &canvas);
			if (app.dirty != 0)
				se_ui_draw(&app, &canvas);
			error = host_write_ppm(argv[index] + 5, pixels, width, height);
			if (error != 0)
				return 1;
		} else if (strncmp(argv[index], "raw=", 4) == 0) {
			error = host_write_raw(argv[index] + 4, pixels, width, height);
			if (error != 0)
				return 1;
		} else if (strcmp(argv[index], "panels") == 0) {
			panel_count = se_ui_panels(&app, panels, SE_PANELS);
			for (panel = 0; panel < panel_count; panel++)
				printf("%d,%d,%d,%d,%d\n",
					panels[panel].rect.x, panels[panel].rect.y,
					panels[panel].rect.width, panels[panel].rect.height,
					(int)panels[panel].radius);
		} else if (strcmp(argv[index], "hits") == 0) {
			for (x = 0; x < app.hit_count; x++)
				printf("HIT kind=%u index=%d x=%d y=%d w=%d h=%d\n",
					app.hits[x].kind, app.hits[x].index,
					app.hits[x].rect.x, app.hits[x].rect.y,
					app.hits[x].rect.width, app.hits[x].rect.height);
		} else if (strncmp(argv[index], "cloud=", 6) == 0) {
			host_cloud_event(argv[index] + 6);
			se_cloud_poll(&app);
		} else if (strcmp(argv[index], "state") == 0) {
			se_ui_titlebar_state(&app, &titlebar);
			se_ui_menu_state(&app, &menu);
			printf("STATE page=%s back=%d forward=%d parts=%d last=%s sidebar=%d menu-page=%u search=%d query=%s results=%u focus=%u\n",
				se_pages[app.page].word, titlebar.can_back, titlebar.can_forward,
				titlebar.part_count, titlebar.parts[titlebar.part_count - 1],
				titlebar.sidebar, menu.page, app.search.active,
				titlebar.query, app.search.count, titlebar.focus_serial);
		} else {
			fprintf(stderr, "unknown action %s\n", argv[index]);
			return 2;
		}
		se_ui_draw(&app, &canvas);
	}

	se_look_close(&app);
	se_storage_close(&app);
	se_cloud_close(&app);
	kl_canvas_release(&canvas);
	free(pixels);
	kl_text_close(&text);
	return 0;
}
