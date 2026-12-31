/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The desktop's look as Settings keeps it: the desktop's settings
 * (libkeiland's kl_settings_*, which the compositor holds and puts into
 * effect at once), the pictures the Wallpaper page offers with their small
 * copies, and the file systems the Storage page shows (read by the desktop;
 * machine.c asks for them).
 *
 * Settings sets a key when the user has chosen: a picture clicked, a
 * slider let go.  A change made elsewhere (the system bar, another
 * Settings) comes as a change the watch hears; nothing reads a file.
 *
 * The pictures' small copies are read by a thread of their own: the Wallpaper
 * page is shown at once with a stand-in in each tile, and each tile fills as
 * its copy is ready.  A picture of the user's own chosen on the page is kept
 * in the user's wallpaper folder (wallpaper-own.c), and the folder's pictures
 * are listed with the others.
 */

#include "settings.h"

#include "userland/desktop/paths.h"
#include "../preview/client.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* A parameter a function does not use. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* How often the window's thread looks for finished small copies while they are being read, in milliseconds. */
#define LOOK_LOAD_POLL_MS	40

/* The windows' opacity: its range and its default, in percent. */
#define LOOK_OPACITY_MIN	85
#define LOOK_OPACITY_MAX	100

/* The input's keys: their ranges and defaults, as the compositor takes them (userland/desktop/wayland/preferences.c). */
#define LOOK_SPEED_MIN		25
#define LOOK_SPEED_MAX		300
#define LOOK_MOUSE_SPEED	150
#define LOOK_MOUSE_ACCEL	3
#define LOOK_PAD_SPEED		100
#define LOOK_PAD_ACCEL		2
#define LOOK_PAD_SCROLL		100
#define LOOK_RATE_MIN		5
#define LOOK_RATE_MAX		60
#define LOOK_RATE_DEFAULT	25
#define LOOK_DELAY_MIN		150
#define LOOK_DELAY_MAX		1000
#define LOOK_DELAY_DEFAULT	400
/* The minutes without input before a sleep, as the compositor takes them (settings-keys.c power.sleep.*). */
#define LOOK_SLEEP_AC		0
#define LOOK_SLEEP_BATTERY	0

/* The pictures: the default (the session's --wallpaper) and the folder of the others. */
#define LOOK_DEFAULT_PICTURE	KEILAND_DATADIR "/keiland/wallpaper.png"
#define LOOK_PICTURES		KEILAND_DATADIR "/keiland/wallpapers"

/* A picture's small copy, in pixels. */
#define LOOK_THUMB_WIDTH	240
#define LOOK_THUMB_HEIGHT	150

/* The bytes of two pictures compared at a time. */
#define LOOK_COMPARE_BYTES	4096U

/* A file name the page lists at most (with its ending). */
#define LOOK_NAME_MAX		64U

/* How many of the pictures shipped, and of the user's own, the page lists (the default comes on top). */
#define LOOK_SHIPPED_MAX	15U
#define LOOK_OWN_MAX		8U

/* A name of the user's own picture, with its ending: a kept one is at most 67 bytes, one put there by hand may be longer. */
#define LOOK_OWN_NAME_MAX	256U

/* The application the file chooser's window is shown as. */
#define LOOK_APPLICATION	"settings"

/*
 * A picture file found in the folder: its name, the length of the name
 * without the ending, and the ending's rank (1 for .png, the first kept
 * when two files have the same name otherwise).
 */
struct look_found {
	char name[LOOK_NAME_MAX];
	size_t stem;
	unsigned rank;
};

/*
 * A picture of the user's own found in the wallpaper folder: its name and
 * when it was written (the newest are listed first).
 */
struct look_own {
	char name[LOOK_OWN_NAME_MAX];
	time_t written;
};

/*
 * The endings of the pictures the page lists, in the order kept when two
 * files differ only in it (PNG and JPEG).
 */
static const char *const look_endings[] = { ".png", ".jpg", ".jpeg" };

static void look_read(struct se_app *app);
static void look_changed(void *data, const char *key, const char *value, unsigned flags);
static void look_language(void *data, const char *language);
static int look_write(struct se_app *app, const char *key, const char *value);
static void look_failed_message(struct se_look *look, int error);
static int look_same_file(const char *left, const char *right);
static void look_add_picture(struct se_app *app, const char *path, const char *name);
static void look_load_start(struct se_app *app);
static void look_load_run(void *argument);
static void look_load_take(struct se_app *app);
static void look_load_stop(struct se_app *app);
static void look_shown_name(char *shown, size_t size, const char *file, size_t stem);
static unsigned look_found_add(struct look_found *found, unsigned count, const char *name);
static int look_thumbnail(const char *path, struct kl_image *image);
static int look_compare_names(const void *left, const void *right);
static void look_list(struct se_app *app);
static void look_list_own(struct se_app *app);
static void look_list_shipped(struct se_app *app);
static unsigned look_own_found(struct look_own *own, unsigned count, unsigned most, const char *name, time_t written);
static void look_add_own(struct se_app *app, const char *folder, const char *name);
static void look_rescan(struct se_app *app);
static void look_chosen(void *data, struct kl_file_chooser *chooser, unsigned result, const char *path, size_t filter);
static int look_take_picture(struct se_app *app, const char *from);

/*
 * Opens the desktop's settings on the window's display and reads what the
 * look's pages show.  Without Keiland's extension nothing can be changed,
 * and the pages say so.
 */
void
se_look_open(
	struct se_app *app,
	struct wl_display *display)
{
	struct se_look *look;
	char value[KL_SETTINGS_VALUE_MAX];
	int error;

	/* Nothing read yet. */
	look = &app->look;
	look->opacity = LOOK_OPACITY_MAX;
	look->frosted = 1;
	look->solid = 0;
	look->mouse_speed = LOOK_MOUSE_SPEED;
	look->mouse_acceleration = LOOK_MOUSE_ACCEL;
	look->mouse_natural = 0;
	look->touchpad_speed = LOOK_PAD_SPEED;
	look->touchpad_acceleration = LOOK_PAD_ACCEL;
	look->touchpad_natural = 1;
	look->touchpad_scroll_speed = LOOK_PAD_SCROLL;
	look->repeat_rate = LOOK_RATE_DEFAULT;
	look->ime_method = 0;
	look->repeat_delay = LOOK_DELAY_DEFAULT;
	look->sleep_ac = LOOK_SLEEP_AC;
	look->sleep_battery = LOOK_SLEEP_BATTERY;
	look->lock_minutes = 0;
	look->wallpaper[0] = '\0';

	/* The settings; without them the pages still show the defaults. */
	look->settings = kl_settings_open(display, NULL);
	if (look->settings == NULL) {
		look->open_error = errno;
		se_log("LOOK none errno=%d", look->open_error);
		return;
	}

	/* Whether the compositor's settings can be changed here (Keiland's extension). */
	error = kl_settings_get(look->settings, "mouse.speed", value, sizeof(value), NULL);
	look->writable = 0;
	if (error != ENOTSUP)
		look->writable = 1;

	/* Reads what they hold. */
	look_read(app);

	/* Watches the changes made elsewhere from now on. */
	(void)kl_settings_watch(look->settings, "", look_changed, app, NULL);

	/* Settings' own words follow the display language while it runs. */
	error = kl_tr_follow(look->settings, "settings", look_language, app);
	if (error != 0)
		se_log("LOOK language errno=%d", error);

	/* The log line the tests read. */
	se_log("LOOK open opacity=%d wallpaper=%s writable=%d", look->opacity, look->wallpaper, look->writable);
}

/*
 * Takes the compositor's changes the window's display read (the watch shows
 * them) and the answers to the keys set, a failure shown on the page.
 */
void
se_look_poll(
	struct se_app *app,
	uint64_t now)
{
	struct se_look *look;
	uint32_t request;
	int taken;
	int error;

	UNUSED_PARAMETER(now);

	/* The pictures' small copies finished since the last round go to their tiles. */
	look_load_take(app);

	/* Nothing to follow. */
	look = &app->look;
	if (look->settings == NULL)
		return;

	/* Takes the changes; a watch draws them (look_changed). */
	(void)kl_settings_dispatch(look->settings);

	/* Takes each answer; a refusal is shown. */
	for (;;) {
		/* No answer left ends the round. */
		taken = kl_settings_take_result(look->settings, &request, &error);
		if (!taken)
			break;

		/* The log line the tests read. */
		se_log("LOOK result request=%u error=%d", request, error);

		/* An answer that the setting was changed needs nothing shown. */
		if (error == 0)
			continue;

		/* Shows the refusal on the page. */
		look_failed_message(look, error);
		look->message_bad = 1;
		app->dirty = 1;
	}
}

/*
 * Reports how long the main loop may sleep for the look: a short while
 * when the pictures' small copies are being read, so that each tile fills
 * soon after its copy is ready, and -1 (no limit) otherwise.
 */
int
se_look_wait(
	const struct se_app *app)
{
	/* No thread is reading pictures: the look has nothing due. */
	if (app->look.loader.running == 0)
		return -1;

	/* Succeeded: the next look for finished copies. */
	return LOOK_LOAD_POLL_MS;
}

/*
 * Closes the preferences and frees the pictures' small copies.
 */
void
se_look_close(
	struct se_app *app)
{
	struct se_look *look;
	unsigned index;

	/* A file chooser still open goes before the window it belongs to. */
	if (app->look.chooser != NULL)
		kl_file_chooser_destroy(app->look.chooser);
	app->look.chooser = NULL;

	/* A thread still reading pictures is stopped and joined first. */
	look_load_stop(app);

	/* The small copies. */
	look = &app->look;
	for (index = 0; index < look->wallpaper_count; index++)
		kl_image_release(&look->wallpapers[index].thumbnail);
	look->wallpaper_count = 0;

	/* Closes the settings. */
	if (look->settings != NULL)
		kl_settings_close(look->settings);
	look->settings = NULL;
}

/*
 * Sets the windows' opacity (85 to 100 percent), which the compositor puts into
 * effect at once.
 */
void
se_look_set_opacity(
	struct se_app *app,
	int percent)
{
	char value[16];
	int error;

	/* Within the range. */
	if (percent < LOOK_OPACITY_MIN)
		percent = LOOK_OPACITY_MIN;
	if (percent > LOOK_OPACITY_MAX)
		percent = LOOK_OPACITY_MAX;
	app->look.opacity = percent;

	/*
	 * The key, always set: the desktop's default opacity is the session's
	 * command line's, which need not be 100.
	 */
	(void)snprintf(value, sizeof(value), "%d", percent);
	error = look_write(app, "window.opacity", value);

	/* The log line the tests read. */
	se_log("LOOK set key=window.opacity value=%d error=%d", percent, error);
}

/*
 * Sets a whole number under a key, which the compositor puts into effect at once
 * (always set: fallback is only the page's own idea of the default).
 */
void
se_look_set_number(
	struct se_app *app,
	const char *key,
	int value,
	int fallback)
{
	char text[16];
	int error;

	UNUSED_PARAMETER(fallback);

	/* Sets the key to the number. */
	(void)snprintf(text, sizeof(text), "%d", value);
	error = look_write(app, key, text);

	/* The log line the tests read. */
	se_log("LOOK set key=%s value=%d error=%d", key, value, error);
}

/*
 * Chooses a picture of the Wallpaper page by its index (the default's, or
 * index -1 when there is no default picture, removes the key).
 */
void
se_look_set_wallpaper(
	struct se_app *app,
	int index)
{
	struct se_look *look;
	const char *path;
	int error;

	/* The default puts the key back at its default; any other picture is set. */
	look = &app->look;
	path = NULL;
	if (index >= 0 && (unsigned)index < look->wallpaper_count) {
		if (index != 0 || look->has_default == 0)
			path = look->wallpapers[index].path;
	}

	/* The key, and what the page shows chosen. */
	error = look_write(app, "wallpaper", path);
	if (error == 0) {
		look->wallpaper[0] = '\0';
		if (path != NULL)
			(void)snprintf(look->wallpaper, sizeof(look->wallpaper), "%s", path);
	}

	/* The log line the tests read. */
	se_log("LOOK set key=wallpaper value=%s error=%d", look->wallpaper, error);
}

/*
 * Finds the pictures the Wallpaper page offers (once, when the page is
 * first shown): the default first, then the user's own, newest first, then
 * the folder's, by name, without the one the default is a copy of.  Their
 * small copies are read by a thread of their own and fill the tiles as
 * they are ready.
 */
void
se_look_scan(
	struct se_app *app)
{
	/* Once. */
	if (app->look.scanned != 0)
		return;
	app->look.scanned = 1;

	/* The list of the pictures. */
	look_list(app);

	/* The log line the tests read. */
	se_log("LOOK pictures count=%u", app->look.wallpaper_count);

	/* The small copies, read while the page is already shown. */
	look_load_start(app);
}

/*
 * Asks for a picture of the user's own, in libkeiland's file chooser over
 * the window; the one chosen is kept and set (look_chosen).  While a chooser
 * is open no other one opens.
 */
void
se_look_choose_picture(
	struct se_app *app)
{
	static const struct kl_file_chooser_listener listener = {
		look_chosen
	};
	struct kl_file_chooser_options options;
	struct kl_file_filter filters[1];
	struct xdg_toplevel *toplevel;
	struct wl_display *display;
	struct se_look *look;
	struct stat status;
	const char *home;
	char folder[PATH_MAX];
	int written;
	int found;

	/* Without settings that can be changed a picture could not be set. */
	look = &app->look;
	if (look->settings == NULL || !look->writable) {
		(void)snprintf(look->message, sizeof(look->message), "%s", kl_tr("These settings cannot be changed on this desktop."));
		look->message_bad = 1;
		app->dirty = 1;
		return;
	}

	/* One chooser at a time. */
	if (look->chooser != NULL)
		return;

	/* It starts in the user's Pictures folder, when there is one. */
	memset(&options, 0, sizeof(options));
	home = getenv("HOME");
	if (home != NULL && home[0] == '/') {
		written = snprintf(folder, sizeof(folder), "%s/Pictures", home);
		found = -1;
		if (written > 0 && (size_t)written < sizeof(folder))
			found = stat(folder, &status);
		if (found == 0 && S_ISDIR(status.st_mode))
			options.folder = folder;
	}

	/* Pictures of the two kinds a wallpaper may be. */
	filters[0].label = kl_tr("Pictures");
	filters[0].extensions = "png jpg jpeg";
	options.mode = KL_FILE_CHOOSER_OPEN;
	options.application = LOOK_APPLICATION;
	options.filters = filters;
	options.filter_count = sizeof(filters) / sizeof(filters[0]);

	/* The chooser's window over Settings'. */
	display = kl_app_display(app->kl_app);
	toplevel = kl_window_toplevel(app->kl_window);
	look->chooser = kl_file_chooser_open(display, toplevel, &options, &listener, app);
	if (look->chooser == NULL) {
		se_log("LOOK chooser errno=%d", errno);
		look_failed_message(look, errno);
		look->message_bad = 1;
		app->dirty = 1;
	}
}

/*
 * Keeps a picture named by another program (Image Viewer, Files) and sets it
 * as the wallpaper, saying how it went on the page; NULL says its name was
 * too long to be handed over.
 */
void
se_look_set_picture(
	struct se_app *app,
	const char *path)
{
	struct se_look *look;
	int error;

	/* Told on the page whatever happens. */
	look = &app->look;
	app->dirty = 1;

	/* Without settings that can be changed a picture could not be set. */
	if (look->settings == NULL || !look->writable) {
		(void)snprintf(look->message, sizeof(look->message), "%s", kl_tr("These settings cannot be changed on this desktop."));
		look->message_bad = 1;
		return;
	}

	/* A path that did not fit the line handed over. */
	if (path == NULL) {
		(void)snprintf(look->message, sizeof(look->message), "%s", kl_tr("The picture's name is too long."));
		look->message_bad = 1;
		return;
	}

	/* Kept and set; a failure has been told already. */
	error = look_take_picture(app, path);
	if (error != 0)
		return;
	(void)snprintf(look->message, sizeof(look->message), "%s", kl_tr("Wallpaper changed"));
	look->message_bad = 0;
}

/*
 * Keeps the file systems Home's and Storage's tiles show fresh: the desktop
 * reads them (machine.c); a page that draws them asks for a new reading every
 * two seconds and shows the last one.
 */
void
se_look_volumes(
	struct se_app *app)
{
	/* The file systems are wanted while the page shows them. */
	se_machine_want(app, KL_MACHINE_FILESYSTEMS);
}

/*
 * Names the picture chosen for Home's tile: the default's name, or the
 * chosen file's name as the Wallpaper page's tiles show it.
 */
void
se_look_wallpaper_name(
	const struct se_app *app,
	char *name,
	size_t size)
{
	const char *file;
	const char *ending;
	const char *slash;
	size_t stem;
	unsigned index;
	int differs;

	/* No key: the default. */
	if (app->look.wallpaper[0] == '\0') {
		(void)kl_tr_format(name, size, kl_tr("{1} (default)"), kl_tr("Tokyo Morning"), (const char *)NULL);
		return;
	}

	/* A picture the page found has its name. */
	for (index = 0; index < app->look.wallpaper_count; index++) {
		differs = strcmp(app->look.wallpapers[index].path, app->look.wallpaper);
		if (differs == 0) {
			(void)snprintf(name, size, "%s", app->look.wallpapers[index].name);
			return;
		}
	}

	/* Else the file's name, the part after the last slash. */
	file = app->look.wallpaper;
	slash = strrchr(file, '/');
	if (slash != NULL)
		file = slash + 1;

	/* Without its ending, whichever it is; a name that only starts with a dot is kept whole. */
	stem = strlen(file);
	ending = strrchr(file, '.');
	if (ending != NULL && ending != file)
		stem = (size_t)(ending - file);

	/* Succeeded: the name as a tile shows it. */
	look_shown_name(name, size, file, stem);
}

/* Reads the look's keys from the settings (the compositor's values, its defaults included). */
static void
look_read(
	struct se_app *app)
{
	struct se_look *look;
	unsigned flags;
	int error;

	/* Without the settings the defaults stay. */
	if (app->look.settings == NULL)
		return;

	/* The opacity, 100 when not known. */
	look = &app->look;
	look->opacity = kl_settings_get_int(look->settings, "window.opacity", LOOK_OPACITY_MAX);

	/* A mouse, the touch pads and the keyboards. */
	look->mouse_speed = kl_settings_get_int(look->settings, "mouse.speed", LOOK_MOUSE_SPEED);
	look->mouse_acceleration = kl_settings_get_int(look->settings, "mouse.acceleration", LOOK_MOUSE_ACCEL);
	look->mouse_natural = kl_settings_get_int(look->settings, "mouse.natural", 0);
	look->touchpad_speed = kl_settings_get_int(look->settings, "touchpad.speed", LOOK_PAD_SPEED);
	look->touchpad_acceleration = kl_settings_get_int(look->settings, "touchpad.acceleration", LOOK_PAD_ACCEL);
	look->touchpad_natural = kl_settings_get_int(look->settings, "touchpad.natural", 1);
	look->touchpad_scroll_speed = kl_settings_get_int(look->settings, "touchpad.scroll-speed", LOOK_PAD_SCROLL);
	look->repeat_rate = kl_settings_get_int(look->settings, "keyboard.repeat.rate", LOOK_RATE_DEFAULT);
	look->repeat_delay = kl_settings_get_int(look->settings, "keyboard.repeat.delay", LOOK_DELAY_DEFAULT);
	look->swap_ctrl_caps = kl_settings_get_int(look->settings, "keyboard.swap.ctrl_caps", 0);
	look->swap_alt_super = kl_settings_get_int(look->settings, "keyboard.swap.alt_super", 0);
	look->keyboard_layout = kl_settings_get_int(look->settings, "keyboard.layout", 0);

	/* The input method chosen on the Languages page (Japanese unless chosen otherwise). */
	look->ime_method = kl_settings_get_int(look->settings, "ime.method", 0);

	/* The display language chosen there (English unless chosen otherwise). */
	look->ui_language = kl_settings_get_int(look->settings, "ui.language", 0);

	/* The appearance, light unless dark is chosen. */
	look->dark = kl_settings_get_int(look->settings, "appearance.dark", 0);

	/* The accent colour, blue unless another is chosen. */
	look->accent = kl_settings_get_int(look->settings, "appearance.accent", 0);

	/* The windows' glass panels, frosted unless chosen solid. */
	look->frosted = kl_settings_get_int(look->settings, "window.frosted", 1);

	/* The look chosen for the next sign-in, glass unless solid is chosen. */
	look->solid = kl_settings_get_int(look->settings, "desktop.look", 0);

	/* The minutes without input before a sleep (30 on the adapter, 15 on battery). */
	look->sleep_ac = kl_settings_get_int(look->settings, "power.sleep.ac", LOOK_SLEEP_AC);
	look->sleep_battery = kl_settings_get_int(look->settings, "power.sleep.battery", LOOK_SLEEP_BATTERY);

	/* The minutes without input before the screen locks (never unless chosen). */
	look->lock_minutes = kl_settings_get_int(look->settings, "power.lock", 0);

	/*
	 * The picture: the chosen one, or none (empty) for the default.  flags
	 * starts at the default, so that a value never read counts as one.
	 */
	flags = KL_SETTINGS_DEFAULT;
	error = kl_settings_get(look->settings, "wallpaper", look->wallpaper, sizeof(look->wallpaper), &flags);
	if (error != 0 ||
	    (flags & KL_SETTINGS_DEFAULT) != 0U ||
	    look->wallpaper[0] != '/')
		look->wallpaper[0] = '\0';
}

/* Shows a change made elsewhere (the system bar, another Settings); a drag in progress keeps its own value. */
static void
look_changed(
	void *data,
	const char *key,
	const char *value,
	unsigned flags)
{
	struct se_app *app;

	UNUSED_PARAMETER(value);
	UNUSED_PARAMETER(flags);

	/* A drag leads until it ends. */
	app = data;
	if (app->look.dragging != 0)
		return;

	/* Reads the new values, and draws them. */
	look_read(app);
	app->dirty = 1;

	/* The log line the tests read. */
	se_log("LOOK changed key=%s opacity=%d wallpaper=%s", key, app->look.opacity, app->look.wallpaper);
}

/* Draws the window again in the display language its catalogs were read in (kl_tr_follow). */
static void
look_language(
	void *data,
	const char *language)
{
	struct se_app *app;

	/* Every word is drawn again, and the window's title told; the log line the tests read. */
	app = data;
	app->dirty = 1;
	if (app->kl_window != NULL)
		kl_window_set_title(app->kl_window, kl_tr("Settings"));
	se_log("LOOK language=%s", language);
}

/*
 * Sets a key of the desktop's settings (the Welcome's welcome.done); a
 * failure is shown on the page.  Returns 0 or an errno value.
 */
int
se_look_set(
	struct se_app *app,
	const char *key,
	const char *value)
{
	/* As the look's own keys are set. */
	return look_write(app, key, value);
}

/* Sets a key (or puts it back at its default when value is NULL); a failure is shown on the page. Returns 0 or an errno value. */
static int
look_write(
	struct se_app *app,
	const char *key,
	const char *value)
{
	struct se_look *look;
	int error;

	/* Without Keiland's extension nothing can be changed. */
	look = &app->look;
	if (look->settings == NULL || !look->writable) {
		(void)snprintf(look->message, sizeof(look->message), "%s", kl_tr("These settings cannot be changed on this desktop."));
		look->message_bad = 1;
		return ENOTSUP;
	}

	/* The key, or back to its default. */
	if (value != NULL) {
		error = kl_settings_set(look->settings, key, value, NULL);
	} else {
		error = kl_settings_reset(look->settings, key, NULL);
	}

	/* A failure is shown; a success clears the last message. */
	look->message[0] = '\0';
	look->message_bad = 0;
	if (error != 0) {
		look_failed_message(look, error);
		look->message_bad = 1;
		return error;
	}

	/* Draws the page with the message cleared. */
	app->dirty = 1;

	/* Succeeded: the compositor puts it into effect, and the watch hears it back. */
	return 0;
}

/* Says on the page that a setting could not be changed, with its errno value. */
static void
look_failed_message(
	struct se_look *look,
	int error)
{
	char number[16];

	/* The sentence of the language, the number in its place. */
	(void)snprintf(number, sizeof(number), "%d", error);
	(void)kl_tr_format(look->message, sizeof(look->message), kl_tr("The setting could not be changed (error {1})."), number, (const char *)NULL);
}

/* Lists the pictures the page offers: the default, the user's own, the folder's. */
static void
look_list(
	struct se_app *app)
{
	struct se_look *look;

	/* The default picture, when the image has one (tile 0; else tile 0 is the drawn landscape). */
	look = &app->look;
	look_add_picture(app, LOOK_DEFAULT_PICTURE, "Tokyo Morning");
	look->has_default = 1;

	/* The user's own, then the ones shipped. */
	look_list_own(app);
	look_list_shipped(app);
}

/*
 * Lists the pictures of the user's wallpaper folder, the newest first, at
 * most LOOK_OWN_MAX.  The picture set is always listed: one of the folder
 * that did not make it takes the last place, and one from elsewhere comes
 * before them.
 */
static void
look_list_own(
	struct se_app *app)
{
	struct look_own own[LOOK_OWN_MAX];
	struct se_look *look;
	struct dirent *entry;
	struct stat status;
	DIR *directory;
	char folder[PATH_MAX];
	char path[PATH_MAX];
	const char *current;
	const char *name;
	size_t length;
	unsigned count;
	unsigned most;
	unsigned index;
	int differs;
	int inside;
	int outside;
	int listed;
	int found;
	int error;

	/* Where they are. */
	look = &app->look;
	error = se_wallpaper_own_folder(folder, sizeof(folder));
	if (error != 0)
		folder[0] = '\0';

	/* The picture set: one of the folder, or one from elsewhere that is no other of the page's. */
	current = look->wallpaper;
	length = strlen(folder);
	inside = 0;
	name = NULL;
	if (length != 0U) {
		differs = strncmp(current, folder, length);
		if (differs == 0 && current[length] == '/' && strchr(current + length + 1U, '/') == NULL) {
			inside = 1;
			name = current + length + 1U;
		}
	}
	outside = 0;
	if (current[0] != '\0' && inside == 0) {
		differs = strncmp(current, LOOK_PICTURES "/", strlen(LOOK_PICTURES "/"));
		if (differs != 0) {
			found = strcmp(current, LOOK_DEFAULT_PICTURE);
			if (found != 0)
				outside = 1;
		}
	}

	/* One from elsewhere comes first, and takes one of the user's places. */
	most = LOOK_OWN_MAX;
	if (outside != 0) {
		found = stat(current, &status);
		if (found == 0 && S_ISREG(status.st_mode)) {
			look_add_own(app, NULL, current);
			most--;
		}
	}

	/* The folder's pictures, the newest kept. */
	count = 0U;
	directory = NULL;
	if (length != 0U)
		directory = opendir(folder);
	while (directory != NULL) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (entry->d_name[0] == '.' || strlen(entry->d_name) >= LOOK_OWN_NAME_MAX)
			continue;
		(void)snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
		found = stat(path, &status);
		if (found != 0 || !S_ISREG(status.st_mode))
			continue;
		count = look_own_found(own, count, most, entry->d_name, status.st_mtime);
	}
	if (directory != NULL)
		(void)closedir(directory);

	/* The picture set, when it is of the folder and was not kept, takes the last place. */
	if (inside != 0 && name != NULL && strlen(name) < LOOK_OWN_NAME_MAX) {
		listed = 0;
		for (index = 0; index < count; index++) {
			differs = strcmp(own[index].name, name);
			if (differs == 0)
				listed = 1;
		}
		found = stat(current, &status);
		if (listed == 0 && found == 0 && S_ISREG(status.st_mode)) {
			if (count == most)
				count--;
			(void)snprintf(own[count].name, sizeof(own[count].name), "%s", name);
			own[count].written = status.st_mtime;
			count++;
		}
	}

	/* Each in turn. */
	for (index = 0; index < count; index++)
		look_add_own(app, folder, own[index].name);
}

/*
 * Keeps a file of the user's folder among the newest when it is a picture by
 * its ending: the list is in the order shown, newest first and by name for
 * the same time, of at most most.  Returns how many it holds now.
 */
static unsigned
look_own_found(
	struct look_own *own,
	unsigned count,
	unsigned most,
	const char *name,
	time_t written)
{
	size_t length;
	size_t ending;
	unsigned place;
	unsigned index;
	unsigned kept;
	int picture;
	int differs;

	/* A picture's ending, after a name. */
	length = strlen(name);
	picture = 0;
	for (index = 0; index < sizeof(look_endings) / sizeof(look_endings[0]); index++) {
		ending = strlen(look_endings[index]);
		if (length <= ending)
			continue;
		differs = strcmp(name + length - ending, look_endings[index]);
		if (differs == 0)
			picture = 1;
	}
	if (picture == 0)
		return count;

	/* Its place: after the newer ones, and after the same time's earlier names. */
	for (place = 0U; place < count; place++) {
		if (written > own[place].written)
			break;
		if (written < own[place].written)
			continue;
		differs = strcmp(name, own[place].name);
		if (differs < 0)
			break;
	}
	if (place >= most)
		return count;

	/* The later ones move down, the last one falling off a full list. */
	kept = count;
	if (kept == most)
		kept--;
	memmove(&own[place + 1U], &own[place], (size_t)(kept - place) * sizeof(own[0]));
	(void)snprintf(own[place].name, sizeof(own[place].name), "%s", name);
	own[place].written = written;

	/* Succeeded: the list as long as it may be. */
	return kept + 1U;
}

/* Lists one picture of the user's: the file name in folder, or the whole path name when folder is NULL. */
static void
look_add_own(
	struct se_app *app,
	const char *folder,
	const char *name)
{
	char path[PATH_MAX];
	char shown[LOOK_NAME_MAX];
	const char *file;
	const char *slash;
	const char *ending;
	size_t stem;
	int written;

	/* The path, which a tile's room must hold. */
	if (folder != NULL)
		written = snprintf(path, sizeof(path), "%s/%s", folder, name);
	else
		written = snprintf(path, sizeof(path), "%s", name);
	if (written < 0 || written >= (int)SE_PATH)
		return;

	/* Shown by the file's name without its ending. */
	file = path;
	slash = strrchr(path, '/');
	if (slash != NULL)
		file = slash + 1;
	stem = strlen(file);
	ending = strrchr(file, '.');
	if (ending != NULL && ending != file)
		stem = (size_t)(ending - file);
	look_shown_name(shown, sizeof(shown), file, stem);
	look_add_picture(app, path, shown);
}

/*
 * Lists the folder's pictures (PNG and JPEG files), at most
 * LOOK_SHIPPED_MAX; of two files with the same name but the ending, one is
 * listed.
 */
static void
look_list_shipped(
	struct se_app *app)
{
	struct look_found found[LOOK_SHIPPED_MAX];
	struct se_look *look;
	struct dirent *entry;
	char path[SE_PATH];
	char name[LOOK_NAME_MAX];
	DIR *folder;
	unsigned count;
	unsigned index;
	int differs;
	int same;

	/* The names in the folder that are pictures. */
	look = &app->look;
	count = 0;
	folder = opendir(LOOK_PICTURES);
	while (folder != NULL) {
		entry = readdir(folder);
		if (entry == NULL)
			break;

		/* A picture's name is kept (or replaces a file of the same name) while the list has room. */
		count = look_found_add(found, count, entry->d_name);
	}

	/* The folder is not needed any more. */
	if (folder != NULL)
		(void)closedir(folder);

	/* By file name, each with its small copy and the name its tile shows. */
	qsort(found, count, sizeof(found[0]), look_compare_names);
	for (index = 0; index < count; index++) {
		(void)snprintf(path, sizeof(path), "%s/%.63s", LOOK_PICTURES, found[index].name);

		/* The default is a copy of one of them: that one is not listed again, unless it is the picture chosen. */
		differs = strcmp(path, look->wallpaper);
		same = 0;
		if (differs != 0)
			same = look_same_file(path, LOOK_DEFAULT_PICTURE);
		if (same)
			continue;

		/* The picture, by the name its tile shows. */
		look_shown_name(name, sizeof(name), found[index].name, found[index].stem);
		look_add_picture(app, path, name);
	}
}

/*
 * Lists the pictures again (one was added): the thread reading small copies
 * is joined first, so that no copy lands in another tile, and the page finds
 * them when it is drawn next.
 */
static void
look_rescan(
	struct se_app *app)
{
	struct se_look *look;
	unsigned index;

	/* The thread first. */
	look_load_stop(app);

	/* The small copies of the tiles. */
	look = &app->look;
	for (index = 0; index < look->wallpaper_count; index++)
		kl_image_release(&look->wallpapers[index].thumbnail);
	look->wallpaper_count = 0;
	look->scanned = 0;
	app->dirty = 1;
}

/* The chooser answered: the picture chosen (none when cancelled) is kept and set, and the chooser goes. */
static void
look_chosen(
	void *data,
	struct kl_file_chooser *chooser,
	unsigned result,
	const char *path,
	size_t filter)
{
	struct se_app *app;
	char chosen[PATH_MAX];

	UNUSED_PARAMETER(filter);

	/* The path, copied before the chooser it belongs to goes. */
	app = data;
	chosen[0] = '\0';
	if (result == KL_FILE_CHOOSER_CHOSEN && path != NULL)
		(void)snprintf(chosen, sizeof(chosen), "%s", path);
	kl_file_chooser_destroy(chooser);
	if (chooser == app->look.chooser)
		app->look.chooser = NULL;
	app->dirty = 1;

	/* Cancelled: nothing changes. */
	if (chosen[0] == '\0')
		return;
	look_take_picture(app, chosen);
}

/*
 * Keeps a picture chosen and sets it as the wallpaper.  One that cannot be
 * read as a picture, or cannot be kept, is told on the page and nothing
 * changes.  Returns 0 or an errno value.
 */
static int
look_take_picture(
	struct se_app *app,
	const char *from)
{
	struct se_look *look;
	struct kl_image image;
	char kept[SE_PATH];
	const char *name;
	int error;

	/* A damaged picture is told before anything is copied (a preview that cannot run proves nothing). */
	look = &app->look;
	error = look_thumbnail(from, &image);
	if (error == 0)
		kl_image_release(&image);
	if (error != EINVAL && error != EFBIG)
		error = se_wallpaper_own_keep(from, kept, sizeof(kept));
	else
		error = EINVAL;

	/* The log line the tests read. */
	name = "";
	if (error == 0)
		name = strrchr(kept, '/') + 1;
	se_log("LOOK own kept=%s error=%d", name, error);

	/* A refusal is shown. */
	if (error != 0) {
		if (error == EINVAL)
			(void)snprintf(look->message, sizeof(look->message), "%s", kl_tr("This picture cannot be used as a wallpaper."));
		else
			(void)kl_tr_format(look->message, sizeof(look->message), kl_tr("The picture could not be saved: {1}"), strerror(error), (const char *)NULL);
		look->message_bad = 1;
		return error;
	}

	/* Set, and shown chosen. */
	error = look_write(app, "wallpaper", kept);
	if (error == 0)
		(void)snprintf(look->wallpaper, sizeof(look->wallpaper), "%s", kept);
	se_log("LOOK set key=wallpaper value=%s error=%d", look->wallpaper, error);

	/* The page lists the new picture. */
	look_rescan(app);

	/* Succeeded: set, or told on the page why not. */
	return error;
}

/* Adds a picture to the page's list, its small copy still to be read (the tile shows a stand-in until then). */
static void
look_add_picture(
	struct se_app *app,
	const char *path,
	const char *name)
{
	struct se_wallpaper *wallpaper;

	/* A full list keeps the pictures it has. */
	if (app->look.wallpaper_count == SE_WALLPAPERS)
		return;

	/* The picture's names. */
	wallpaper = &app->look.wallpapers[app->look.wallpaper_count];
	memset(wallpaper, 0, sizeof(*wallpaper));
	(void)snprintf(wallpaper->path, sizeof(wallpaper->path), "%s", path);
	(void)snprintf(wallpaper->name, sizeof(wallpaper->name), "%s", name);

	/* The loader fills its small copy later; until then the tile waits for it. */
	wallpaper->pending = 1;
	app->look.wallpaper_count++;
}

/* Tells whether two files hold the same bytes (1); one that cannot be read is not the same as any (0). */
static int
look_same_file(
	const char *left,
	const char *right)
{
	unsigned char one[LOOK_COMPARE_BYTES];
	unsigned char other[LOOK_COMPARE_BYTES];
	struct stat left_status;
	struct stat right_status;
	FILE *left_file;
	FILE *right_file;
	size_t left_count;
	size_t right_count;
	int status;
	int same;

	/* Files of different sizes are not read. */
	status = stat(left, &left_status);
	if (status == 0)
		status = stat(right, &right_status);
	if (status != 0 || left_status.st_size != right_status.st_size)
		return 0;

	/* Both, side by side. */
	left_file = fopen(left, "rbe");
	right_file = fopen(right, "rbe");
	same = 0;
	if (left_file != NULL && right_file != NULL)
		same = 1;
	while (same) {
		/* A part of each, the same as long as both go on. */
		left_count = fread(one, 1U, sizeof(one), left_file);
		right_count = fread(other, 1U, sizeof(other), right_file);
		if (left_count != right_count || memcmp(one, other, left_count) != 0)
			same = 0;
		if (left_count < sizeof(one))
			break;
	}

	/* A file whose reading failed proves nothing. */
	if (same && (ferror(left_file) || ferror(right_file)))
		same = 0;
	if (left_file != NULL)
		(void)fclose(left_file);
	if (right_file != NULL)
		(void)fclose(right_file);

	/* Whether every byte was the same. */
	return same;
}

/*
 * Starts the thread that reads the listed pictures' small copies.  When
 * no thread can be started, the pictures are listed without small copies
 * (their tiles show the drawn stand-in) rather than holding the page.
 */
static void
look_load_start(
	struct se_app *app)
{
	struct kl_thread_options options;
	struct se_look_loader *loader;
	unsigned index;
	int error;

	/* The paths the thread reads, its own copies, so that it shares nothing else with the page. */
	loader = &app->look.loader;
	memset(loader, 0, sizeof(*loader));
	loader->count = app->look.wallpaper_count;
	for (index = 0; index < loader->count; index++)
		(void)snprintf(loader->paths[index], sizeof(loader->paths[index]), "%s", app->look.wallpapers[index].path);

	/* The lock the thread hands each finished copy over under. */
	error = kl_mutex_init(&loader->lock);
	if (error == 0) {
		/* The thread; running says it must be joined. */
		loader->running = 1;
		memset(&options, 0, sizeof(options));
		options.name = "settings-look";
		options.run = look_load_run;
		options.argument = loader;
		options.priority = KL_THREAD_PRIORITY_NORMAL;
		error = kl_thread_start(&options, &loader->thread);
		if (error != 0) {
			loader->running = 0;
			kl_mutex_destroy(&loader->lock);
		}
	}

	/* Without a thread, no picture waits for a small copy any more. */
	if (error != 0) {
		for (index = 0; index < app->look.wallpaper_count; index++)
			app->look.wallpapers[index].pending = 0;
		app->dirty = 1;
		se_log("LOOK loader error=%d", error);
		return;
	}

	/* The log line the tests read. */
	se_log("LOOK loader started count=%u", loader->count);
}

/*
 * The loader's thread: reads each picture's small copy in the page's
 * order (so the tiles fill from the first) and hands it over under the
 * lock.  It ends early when the window closes.
 */
static void
look_load_run(
	void *argument)
{
	struct se_look_loader *loader;
	struct kl_image image;
	struct timespec started;
	struct timespec finished;
	unsigned index;
	long milliseconds;
	int stopping;
	int error;

	/* The loader the window's thread started this thread with. */
	loader = argument;

	/* Each picture in turn, until every one is read or the window closes. */
	for (index = 0; index < loader->count; index++) {
		/* A closing window asks the thread to end between pictures. */
		kl_mutex_lock(&loader->lock);

		stopping = loader->stopping;

		kl_mutex_unlock(&loader->lock);

		/* The window is closing: the rest are not read. */
		if (stopping != 0)
			break;

		/* The small copy, timed for the log (a slow disk shows as a late tile). */
		memset(&image, 0, sizeof(image));
		(void)clock_gettime(CLOCK_MONOTONIC, &started);
		error = look_thumbnail(loader->paths[index], &image);
		(void)clock_gettime(CLOCK_MONOTONIC, &finished);
		milliseconds = (long)(finished.tv_sec - started.tv_sec) * 1000L + (finished.tv_nsec - started.tv_nsec) / 1000000L;

		/*
		 * The copy (empty when the picture could not be read) is handed
		 * over; done tells the window's thread it may take it.
		 */
		kl_mutex_lock(&loader->lock);

		loader->images[index] = image;
		loader->errors[index] = error;
		loader->milliseconds[index] = milliseconds;
		loader->done[index] = 1;

		kl_mutex_unlock(&loader->lock);
	}

	/* Succeeded: the thread ends and waits to be joined. */
}

/*
 * Moves the small copies the loader has finished to their tiles and asks
 * for a frame; once every copy is taken, the thread is joined.
 */
static void
look_load_take(
	struct se_app *app)
{
	struct se_look_loader *loader;
	struct se_wallpaper *wallpaper;
	unsigned index;
	unsigned taken;

	/* No thread is reading pictures. */
	loader = &app->look.loader;
	if (loader->running == 0)
		return;

	/* Each copy finished and not yet taken goes to its tile. */
	taken = 0;
	kl_mutex_lock(&loader->lock);

	for (index = 0; index < loader->count; index++) {
		/* A copy the thread has not finished, or one already taken, stays. */
		if (loader->done[index] == 0)
			continue;
		if (loader->taken[index] != 0)
			continue;

		/* The tile owns the copy now; the loader's slot is emptied. */
		wallpaper = &app->look.wallpapers[index];
		wallpaper->thumbnail = loader->images[index];
		memset(&loader->images[index], 0, sizeof(loader->images[index]));
		wallpaper->read = 0;
		if (loader->errors[index] == 0)
			wallpaper->read = 1;

		/* The tile stops waiting, and the count says when the thread may be joined. */
		wallpaper->pending = 0;
		loader->taken[index] = 1;
		loader->taken_count++;
		taken++;
		se_log("LOOK picture path=%s error=%d ms=%ld", wallpaper->path, loader->errors[index], loader->milliseconds[index]);
	}

	kl_mutex_unlock(&loader->lock);

	/* A tile that filled is drawn. */
	if (taken != 0)
		app->dirty = 1;

	/* Some copies are still being read. */
	if (loader->taken_count < loader->count)
		return;

	/* Every copy is taken: the thread has ended, or is about to, and is joined. */
	(void)kl_thread_join(loader->thread);
	loader->thread = NULL;
	kl_mutex_destroy(&loader->lock);
	loader->running = 0;

	/* The log line the tests read. */
	se_log("LOOK pictures ready count=%u", loader->count);
}

/*
 * Stops a thread still reading pictures (the window is closing): asks it
 * to end between pictures, joins it, and frees the copies it finished
 * that no tile took.
 */
static void
look_load_stop(
	struct se_app *app)
{
	struct se_look_loader *loader;
	unsigned index;

	/* No thread is reading pictures. */
	loader = &app->look.loader;
	if (loader->running == 0)
		return;

	/* stopping tells the thread to read no further picture. */
	kl_mutex_lock(&loader->lock);

	loader->stopping = 1;

	kl_mutex_unlock(&loader->lock);

	/* The thread ends after the picture it is reading. */
	(void)kl_thread_join(loader->thread);
	loader->thread = NULL;
	kl_mutex_destroy(&loader->lock);
	loader->running = 0;

	/* The copies no tile took are freed. */
	for (index = 0; index < loader->count; index++) {
		if (loader->done[index] != 0 && loader->taken[index] == 0)
			kl_image_release(&loader->images[index]);
	}
}

/* Writes the name a picture is shown by: the first stem bytes of its file's name, a space for each hyphen. */
static void
look_shown_name(
	char *shown,
	size_t size,
	const char *file,
	size_t stem)
{
	char *hyphen;

	/* The name without its ending, cut to the room given. */
	(void)snprintf(shown, size, "%.*s", (int)stem, file);

	/* Each hyphen, which stands for a space in a file's name, becomes one. */
	for (;;) {
		hyphen = strchr(shown, '-');
		if (hyphen == NULL)
			break;
		*hyphen = ' ';
	}
}

/*
 * Keeps a file name the folder holds when it is a picture's (one of
 * look_endings, a name before it, short enough): added while the list has
 * room for it, or in place of a file with the same name
 * and a later ending.  Returns how many names the list holds now.
 */
static unsigned
look_found_add(
	struct look_found *found,
	unsigned count,
	const char *name)
{
	size_t length;
	size_t ending;
	size_t stem;
	unsigned rank;
	unsigned index;
	int differs;

	/* A name short enough to keep. */
	length = strlen(name);
	if (length >= LOOK_NAME_MAX)
		return count;

	/* Its ending, by rank; a name that is only an ending is not a picture's. */
	rank = 0;
	stem = 0;
	for (index = 0; rank == 0U && index < sizeof(look_endings) / sizeof(look_endings[0]); index++) {
		ending = strlen(look_endings[index]);
		if (length <= ending)
			continue;
		differs = strcmp(name + length - ending, look_endings[index]);
		if (differs == 0) {
			rank = index + 1U;
			stem = length - ending;
		}
	}

	/* Another file is not a picture's. */
	if (rank == 0U)
		return count;

	/* A file of the same name: the earlier ending stays. */
	for (index = 0; index < count; index++) {
		if (found[index].stem != stem)
			continue;
		differs = strncmp(found[index].name, name, stem);
		if (differs != 0)
			continue;
		if (rank < found[index].rank) {
			(void)snprintf(found[index].name, sizeof(found[index].name), "%s", name);
			found[index].rank = rank;
		}

		/* Either way the list holds as many as before. */
		return count;
	}

	/* A new picture, while the list has room. */
	if (count >= LOOK_SHIPPED_MAX)
		return count;
	(void)snprintf(found[count].name, sizeof(found[count].name), "%s", name);
	found[count].stem = stem;
	found[count].rank = rank;

	/* Succeeded: one more picture. */
	return count + 1U;
}

/*
 * Makes the small copy of a picture (LOOK_THUMB_WIDTH by LOOK_THUMB_HEIGHT,
 * the middle of the picture in the tile's proportions): keiland-preview makes
 * it in a sandbox (on FreeBSD, until Capsicum, in this process), and Settings
 * reads back only the PPM it wrote.  Returns 0 or an errno value.
 */
static int
look_thumbnail(
	const char *path,
	struct kl_image *image)
{
	struct preview_request request;
	struct preview_picture picture;
	int error;

	/* The tile's size, cut to it. */
	memset(image, 0, sizeof(*image));
	memset(&request, 0, sizeof(request));
	request.width = LOOK_THUMB_WIDTH;
	request.height = LOOK_THUMB_HEIGHT;
	request.cover = 1;
	error = preview_picture(path, &request, &picture);
	if (error != 0)
		return error;

	/* The image takes its pixels (no padding between the rows). */
	image->pixels = picture.pixels;
	image->width = picture.width;
	image->height = picture.height;
	image->stride = (size_t)picture.width;
	return 0;
}

/* Orders two pictures found by their names without the ending, as strcmp does (for qsort). */
static int
look_compare_names(
	const void *left,
	const void *right)
{
	const struct look_found *a;
	const struct look_found *b;
	size_t shorter;
	int order;

	/* The common part of the names first. */
	a = left;
	b = right;
	shorter = a->stem;
	if (b->stem < shorter)
		shorter = b->stem;
	order = strncmp(a->name, b->name, shorter);

	/* Then the shorter name before the longer. */
	if (order == 0 && a->stem < b->stem)
		order = -1;
	if (order == 0 && a->stem > b->stem)
		order = 1;

	/* Succeeded: the order. */
	return order;
}
