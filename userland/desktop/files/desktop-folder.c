/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The folder Files shows as the desktop, followed while it runs.
 *
 * The user's directories' file (user-dirs.h) names the desktop folder, and
 * says when it is an online account's.  Files looks at the file as often as
 * it checks the folder it shows.  A normal window lists the new folder in
 * its sidebar.  The desktop changes to it once nothing is being done on it,
 * so that no name being typed and no drag goes to another folder.
 *
 * An account's folder can be shown when a cloud storage folder of that
 * account holds it; the folder itself is not asked about, since a folder a
 * server holds could hold up the window.  Until then nothing of it is read,
 * laid out or written: nothing at first, after a second words with a turning
 * mark, and after twenty seconds a card whose button goes back to the
 * desktop of this computer.
 */

#include "files.h"

#include "userland/desktop/user-dirs-write.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* How long a folder is waited for before the words, and before the card. */
#define FOLDER_WORDS_MS		1000U
#define FOLDER_CARD_MS		20000U

/* The turning mark: how often it is drawn again, and how long one turn takes. */
#define FOLDER_SPIN_MS		100U
#define FOLDER_TURN_MS		1000U

/* The words' chip (libkeiland's chip, with the mark before the words). */
#define FOLDER_CHIP_HEIGHT	32
#define FOLDER_CHIP_PADDING	14
#define FOLDER_CHIP_RADIUS	10.0f
#define FOLDER_CHIP_TEXT	13U
#define FOLDER_CHIP_REACH	12	/* how far its shadow goes past it */

/* The mark: its ring, and the arc that turns on it, made of this many straight pieces. */
#define FOLDER_MARK_SIZE	16
#define FOLDER_MARK_GAP		8
#define FOLDER_MARK_RADIUS	8.0f
#define FOLDER_MARK_WIDTH	2.0f
#define FOLDER_MARK_PIECES	8
#define FOLDER_TURN_ANGLE	6.2831853f

/* The card (the same as a question's), and its button. */
#define FOLDER_CARD_WIDTH	400
#define FOLDER_CARD_HEIGHT	164
#define FOLDER_BUTTON_WIDTH	104
#define FOLDER_BUTTON_HEIGHT	32

/* The keys the waiting desktop answers (evdev). */
#define FOLDER_KEY_ENTER	28U
#define FOLDER_KEY_V		47U
#define FOLDER_KEY_N		49U
#define FOLDER_KEY_KPENTER	96U

static void folder_look(struct fm_app *app);
static int folder_dirs_path(const char *home, char *path, size_t size);
static void folder_follow(struct fm_app *app);
static int folder_gate_open(const struct fm_app *app);
static int folder_read(struct fm_app *app);
static int folder_available(const struct fm_app *app);
static void folder_switch(struct fm_app *app);
static void folder_discard(struct fm_desktop *desk);
static void folder_service(struct fm_app *app);
static const char *folder_name(const struct fm_app *app);
static void folder_waiting(struct fm_app *app);
static void folder_preparing(struct fm_app *app);
static void folder_press(struct fm_app *app, const struct fm_event *event);
static void folder_key(struct fm_app *app, const struct fm_event *event);
static void folder_light(struct fm_app *app, const struct fm_event *event);
static void folder_local(struct fm_app *app);
static int folder_inside(const struct kl_rect *rect, int x, int y);
static void folder_chip(struct fm_app *app, struct kl_canvas *canvas);
static void folder_mark(struct fm_app *app, struct kl_canvas *canvas, float centre_x, float centre_y);
static void folder_card(struct fm_app *app, struct kl_canvas *canvas);

/*
 * Starts following the desktop folder: what the user's directories' file
 * says now.  An account's folder is waited for until the account's cloud
 * storage folder is told of.  A desktop opened on a folder named on the
 * command line follows nothing.
 */
void
fm_desktop_folder_begin(
	struct fm_app *app)
{
	struct fm_desktop *desk;
	struct fm_tab *tab;

	/* A folder named on the command line stays. */
	if (app->dirs_seen < 0)
		return;

	/* The file as it is now, which later looks are compared with. */
	folder_look(app);
	app->dirs_pending = 0;

	/* What it says; a file that cannot be read leaves the folder the program started on. */
	desk = &app->desk;
	(void)folder_read(app);

	/* This computer's folder is shown as the program started it. */
	if (desk->account[0] == '\0')
		return;

	/* An account's folder is waited for, with nothing of it read. */
	tab = fm_ui_tab(app);
	fm_ui_unread(tab);
	folder_service(app);
	desk->waiting = 1;
	desk->waiting_since = app->now;
	desk->waiting_stage = 0;
	app->dirty = 1;
	fm_log("DESKTOP folder path=%s cloud=1 waiting=1", desk->folder);

	/* Succeeded: the account's folder is waited for. */
	return;
}

/*
 * Follows the desktop folder: with look (the two-second check of the folder
 * shown) the user's directories' file is looked at; on the desktop a new
 * folder, or one that can be shown now or no longer, is changed to, and the
 * waiting moves on.
 */
void
fm_desktop_folder_tick(
	struct fm_app *app,
	int look)
{
	/* A folder named on the command line stays. */
	if (app->dirs_seen < 0)
		return;

	/* The file, as often as the folder shown. */
	if (look)
		folder_look(app);

	/* A normal window has no folder of the desktop to change. */
	if (!app->desktop)
		return;

	/* The folder shown, and then what is drawn while it is waited for. */
	folder_follow(app);
	if (app->desk.waiting)
		folder_waiting(app);

	/* Succeeded: the desktop is on the folder the file names, or waits for it. */
	return;
}

/*
 * Reports when the waiting desktop has something to do next (the words, the
 * card, the mark's turn), on the clock of app->now; UINT64_MAX when nothing
 * is timed.
 */
uint64_t
fm_desktop_folder_due(
	const struct fm_app *app)
{
	const struct fm_desktop *desk;
	uint64_t due;

	/* Only a desktop that waits, before its card. */
	desk = &app->desk;
	if (!app->desktop || !desk->waiting || desk->waiting_stage > 1)
		return UINT64_MAX;

	/* The words' time. */
	if (desk->waiting_stage < 1)
		return desk->waiting_since + FOLDER_WORDS_MS;

	/* The card's time, or the mark's next turn while the words are drawn. */
	due = desk->waiting_since + FOLDER_CARD_MS;
	if (desk->chip.width > 0 && desk->spun_at + FOLDER_SPIN_MS < due)
		due = desk->spun_at + FOLDER_SPIN_MS;

	/* The sooner of the two. */
	return due;
}

/*
 * Draws the desktop while its folder is waited for, and returns 1 then: the
 * frame is done but for the message and the question over it.  A turn of
 * the mark alone is drawn over the last frame, in the words' chip only.
 */
int
fm_desktop_folder_draw(
	struct fm_app *app,
	struct kl_canvas *canvas)
{
	struct fm_desktop *desk;
	struct kl_rect part;
	int turned;
	int message;

	/* Nothing to do for a folder that is shown. */
	desk = &app->desk;
	if (!desk->waiting)
		return 0;

	/* A turn of the mark alone: nothing else asked for a frame, and the words are what the last one drew. */
	message = app->message[0] != '\0' && app->now < app->message_until;
	turned = 0;
	if (app->dirty == 0 &&
	    app->damage_pending != 0 &&
	    desk->waiting_stage == 1 &&
	    desk->chip.width > 0 &&
	    app->dialog == FM_DIALOG_NONE &&
	    !message &&
	    app->width == canvas->width &&
	    app->height == canvas->height)
		turned = 1;

	/* The frame's size, no clickable part yet, and the widgets' frame. */
	app->damage_pending = 0;
	app->width = canvas->width;
	app->height = canvas->height;
	app->hit_count = 0;
	app->frame_partial = 0;
	memset(&app->frame_part, 0, sizeof(app->frame_part));
	app->frame_part_count = 0;
	(void)fm_widgets_begin(app);

	/* The chip and its shadow alone, cleared and drawn again. */
	if (turned) {
		part = desk->chip;
		part.x -= FOLDER_CHIP_REACH;
		part.y -= FOLDER_CHIP_REACH;
		part.width += 2 * FOLDER_CHIP_REACH;
		part.height += 2 * FOLDER_CHIP_REACH;
		kl_canvas_clip_push(canvas, &part);
		kl_canvas_clear(canvas);
		folder_chip(app, canvas);
		kl_canvas_clip_pop(canvas);

		/* Only that part of the window changes. */
		app->frame_partial = 1;
		app->frame_part = part;
		return 1;
	}

	/* The whole frame: clear, so that the wallpaper shows. */
	kl_canvas_clear(canvas);
	desk->chip.width = 0;
	desk->local_button.width = 0;

	/* The words, unless a message speaks, or the card. */
	if (desk->waiting_stage == 1 && !message)
		folder_chip(app, canvas);
	if (desk->waiting_stage == 2)
		folder_card(app, canvas);

	/* Succeeded: the caller draws the message and the question over it. */
	return 1;
}

/*
 * Takes an input while the desktop's folder is waited for, and returns 1
 * then: nothing is done to a folder that is not shown.  A drop (it has no
 * target then), a question and the choice of a wallpaper pass.
 */
int
fm_desktop_folder_event(
	struct fm_app *app,
	const struct fm_event *event)
{
	/* A folder shown takes its input itself. */
	if (!app->desk.waiting)
		return 0;

	/* A question takes the pointer and the keys until it is answered. */
	if (app->dialog != FM_DIALOG_NONE && event->type != FM_EVENT_ACTION)
		return 0;

	/* Each kind of input. */
	switch (event->type) {
	case FM_EVENT_DROP_ENTER:
	case FM_EVENT_DROP_MOTION:
	case FM_EVENT_DROP_LEAVE:
	case FM_EVENT_DROP:
	case FM_EVENT_DROP_ACTION:
	case FM_EVENT_DRAG_DONE:
		return 0;
	case FM_EVENT_BUTTON:
		folder_press(app, event);
		break;
	case FM_EVENT_MOTION:
	case FM_EVENT_LEAVE:
		folder_light(app, event);
		break;
	case FM_EVENT_KEY:
		if (event->pressed)
			folder_key(app, event);
		break;
	case FM_EVENT_ACTION:
		if (event->action == FM_ACTION_CHANGE_WALLPAPER)
			return 0;

		/* Pasting and making a folder say why nothing happens. */
		if (event->action == FM_ACTION_NEW_FOLDER || event->action == FM_ACTION_PASTE)
			folder_preparing(app);
		break;
	default:
		break;
	}

	/* Succeeded: the input is taken. */
	return 1;
}

/*
 * Looks at the user's directories' file: a file changed since the last look
 * makes a normal window list its places again, and the desktop read it.
 * The first look only notes how the file is.
 */
static void
folder_look(
	struct fm_app *app)
{
	struct stat status;
	char path[USER_DIRS_ROOM];
	struct timespec modified;
	off_t size;
	ino_t inode;
	int first;
	int error;

	/* How the file is now; a file that is not there is all zero. */
	memset(&modified, 0, sizeof(modified));
	size = 0;
	inode = 0;
	error = folder_dirs_path(app->home, path, sizeof(path));
	if (error == 0) {
		error = stat(path, &status);
		if (error == 0) {
			modified = status.st_mtim;
			size = status.st_size;
			inode = status.st_ino;
		}
	}

	/* The same as the last look. */
	first = app->dirs_seen == 0;
	if (!first &&
	    modified.tv_sec == app->dirs_modified.tv_sec &&
	    modified.tv_nsec == app->dirs_modified.tv_nsec &&
	    size == app->dirs_size &&
	    inode == app->dirs_inode)
		return;

	/* Noted for the next look. */
	app->dirs_seen = 1;
	app->dirs_modified = modified;
	app->dirs_size = size;
	app->dirs_inode = inode;
	if (first)
		return;

	/* The desktop reads it once it may change; a window lists the Desktop's folder of now. */
	if (app->desktop) {
		app->dirs_pending = 1;
	} else {
		fm_places_init(&app->places, app->home);
		app->dirty = 1;
	}

	/* Succeeded: the change is taken up. */
	return;
}

/* Writes the path of the user's directories' file (as user_dirs_desktop finds it); 0, or ENAMETOOLONG. */
static int
folder_dirs_path(
	const char *home,
	char *path,
	size_t size)
{
	const char *config;
	int written;

	/* The configuration directory the user set, which counts only as an absolute path; else .config in the home. */
	config = getenv("XDG_CONFIG_HOME");
	if (config != NULL && config[0] == '/') {
		written = snprintf(path, size, "%s/user-dirs.dirs", config);
	} else {
		written = snprintf(path, size, "%s/.config/user-dirs.dirs", home);
	}

	/* A path that does not fit is no file. */
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;

	/* Succeeded: the file's path is written. */
	return 0;
}

/*
 * Changes the desktop to another folder when the file names one, or when the
 * account's folder can be shown now or no longer, once nothing is being done
 * on the desktop.
 */
static void
folder_follow(
	struct fm_app *app)
{
	int moved;
	int available;
	int open;

	/* A name, a question or a drag under way keeps the folder it began on. */
	open = folder_gate_open(app);
	if (!open)
		return;

	/* Another folder named by the file. */
	moved = 0;
	if (app->dirs_pending) {
		app->dirs_pending = 0;
		moved = folder_read(app);
	}

	/* A shown folder that can still be shown, or a waited one that still cannot, stays. */
	available = folder_available(app);
	if (!moved && available == !app->desk.waiting)
		return;
	folder_switch(app);

	/* Succeeded: the desktop is on the folder of now. */
	return;
}

/* Tells whether the desktop may change its folder: nothing is being typed, asked, pressed, dragged or dropped on it. */
static int
folder_gate_open(
	const struct fm_app *app)
{
	const struct fm_desktop *desk;

	/* A name being typed, a question, a menu's choice to carry out. */
	if (app->focus == FM_FOCUS_RENAME ||
	    app->dialog != FM_DIALOG_NONE ||
	    app->request != FM_REQUEST_NONE)
		return 0;

	/* A drop or a drag under way. */
	if (app->drop_active || app->drop_asking || app->drag_outside)
		return 0;

	/* A press, a drag of items or a rubber band. */
	desk = &app->desk;
	if (desk->pressing || desk->dragging || desk->band)
		return 0;

	/* The folder may change. */
	return 1;
}

/* Reads what the file says of the desktop's folder; 1 when it names another folder or account than before. */
static int
folder_read(
	struct fm_app *app)
{
	struct user_dirs_cloud cloud;
	struct fm_desktop *desk;
	const char *account;
	int same_folder;
	int same_account;
	int error;

	/* A file that cannot be read leaves the folder as it is. */
	error = user_dirs_cloud_read(app->home, &cloud);
	if (error != 0) {
		fm_log("DESKTOP folder error=%d", error);
		return 0;
	}

	/* This computer's folder has no account. */
	account = "";
	if (cloud.on)
		account = cloud.account;

	/* The same folder of the same account changes nothing. */
	desk = &app->desk;
	same_folder = strcmp(desk->folder, cloud.folder);
	same_account = strcmp(desk->account, account);
	if (same_folder == 0 && same_account == 0)
		return 0;

	/* The new ones are kept; the reader gives them in the room the desktop has. */
	snprintf(desk->folder, sizeof(desk->folder), "%s", cloud.folder);
	snprintf(desk->account, sizeof(desk->account), "%s", account);
	return 1;
}

/*
 * Tells whether the desktop's folder can be shown: this computer's always,
 * an account's when a cloud storage folder of that account holds it.
 */
static int
folder_available(
	const struct fm_app *app)
{
	/* Kept out of the stack for its size; only the window's thread asks. */
	static struct fm_cloud_place places[FM_CLOUD_PLACES];
	const struct fm_desktop *desk;
	size_t count;
	size_t index;
	size_t length;
	int differs;

	/* This computer's folder. */
	desk = &app->desk;
	if (desk->account[0] == '\0')
		return 1;

	/* A cloud storage folder of the account that is the folder or holds it. */
	count = fm_cloud_places(app, places, FM_CLOUD_PLACES);
	for (index = 0; index < count; index++) {
		differs = strcmp(places[index].account, desk->account);
		if (differs != 0)
			continue;

		/* Its path without the slashes at its end. */
		length = strlen(places[index].path);
		while (length > 1U && places[index].path[length - 1U] == '/')
			length--;
		if (length == 0U)
			continue;

		/* The folder itself, or one under it. */
		differs = strncmp(desk->folder, places[index].path, length);
		if (differs != 0)
			continue;
		if (desk->folder[length] == '\0' || desk->folder[length] == '/')
			return 1;
	}

	/* No such folder: not yet. */
	return 0;
}

/*
 * Changes the desktop to its folder of now: what was kept of the last one
 * goes (so that nothing of it is written for another), and the folder is
 * gone to, or waited for when it cannot be shown yet.
 */
static void
folder_switch(
	struct fm_app *app)
{
	struct fm_location location;
	struct fm_desktop *desk;
	struct fm_tab *tab;
	int available;
	int error;

	/* The places and the frame's record of the folder left. */
	desk = &app->desk;
	folder_discard(desk);
	folder_service(app);
	app->dirty = 1;

	/* A turn of the mark asked for and not drawn yet goes with the frame drawn whole. */
	app->damage_pending = 0;

	/* A folder that cannot be shown yet is waited for, with nothing of it read. */
	available = folder_available(app);
	if (!available) {
		tab = fm_ui_tab(app);
		fm_ui_unread(tab);
		fm_ui_select_drop(app);
		desk->waiting = 1;
		desk->waiting_since = app->now;
		desk->waiting_stage = 0;
	} else {
		desk->waiting = 0;
		memset(&location, 0, sizeof(location));
		location.kind = FM_LOCATION_FOLDER;
		error = fm_path_copy(location.path, sizeof(location.path), desk->folder);
		if (error == 0)
			fm_ui_go(app, &location);
	}

	/* The change, for the tests. */
	fm_log("DESKTOP folder path=%s cloud=%d waiting=%d", desk->folder, desk->account[0] != '\0', desk->waiting);

	/* Succeeded: the desktop is on its folder of now. */
	return;
}

/* Forgets the places and the frame kept for the folder left; the saved places are read again from the new one's file. */
static void
folder_discard(
	struct fm_desktop *desk)
{
	/* The places and the names they were shown by. */
	free(desk->places);
	free(desk->saved);
	free(desk->shown);
	desk->places = NULL;
	desk->saved = NULL;
	desk->shown = NULL;
	desk->place_count = 0;
	desk->saved_count = 0;
	desk->shown_count = 0;

	/* Nothing laid out, so that the next frame lays out anew. */
	desk->loaded = 0;
	desk->width = 0;
	desk->height = 0;
	desk->laid_count = 0;
	desk->laid_modified = 0;
	desk->laid_names = 0U;
	desk->laid_error = 0;

	/* No kept frame, no last click, and no waiting frame. */
	desk->logged = 0;
	desk->painted = 0;
	desk->click_index = -1;
	desk->press_open = 0;
	desk->chip.width = 0;
	desk->local_button.width = 0;
	desk->button_lit = 0;

	/* Succeeded: nothing of the folder left is kept. */
	return;
}

/* Notes the service's name for the words: the folder's name under Cloud in the home, empty for a folder elsewhere. */
static void
folder_service(
	struct fm_app *app)
{
	struct fm_desktop *desk;
	char prefix[USER_DIRS_ROOM];
	const char *name;
	const char *slash;
	size_t home_length;
	size_t length;
	int written;
	int differs;

	/* No name until one is found. */
	desk = &app->desk;
	desk->service[0] = '\0';

	/* <home>/Cloud/, without a second slash after a home that ends with one. */
	home_length = strlen(app->home);
	while (home_length > 0U && app->home[home_length - 1U] == '/')
		home_length--;
	written = snprintf(prefix, sizeof(prefix), "%.*s/Cloud/", (int)home_length, app->home);
	if (written < 0 || (size_t)written >= sizeof(prefix))
		return;
	differs = strncmp(desk->folder, prefix, (size_t)written);
	if (differs != 0)
		return;

	/* The next part of the path. */
	name = desk->folder + written;
	slash = strchr(name, '/');
	length = strlen(name);
	if (slash != NULL)
		length = (size_t)(slash - name);
	if (length == 0U || length >= sizeof(desk->service))
		return;
	memcpy(desk->service, name, length);
	desk->service[length] = '\0';

	/* Succeeded: the words can name the service. */
	return;
}

/* Reports what the words call the account's storage. */
static const char *
folder_name(
	const struct fm_app *app)
{
	const char *name;

	/* The service's name, else the storage's kind. */
	if (app->desk.service[0] != '\0')
		return app->desk.service;
	name = kl_tr("cloud storage");
	return name;
}

/* Moves the waiting on: the words, then the card, and the mark's turns while the words are drawn. */
static void
folder_waiting(
	struct fm_app *app)
{
	struct fm_desktop *desk;
	uint64_t waited;
	int stage;

	/* A wait begun before the first tick (the program's start) is timed from it. */
	desk = &app->desk;
	if (desk->waiting_since == 0U)
		desk->waiting_since = app->now;

	/* How long it has been. */
	waited = 0U;
	if (app->now > desk->waiting_since)
		waited = app->now - desk->waiting_since;
	stage = 0;
	if (waited >= FOLDER_WORDS_MS)
		stage = 1;
	if (waited >= FOLDER_CARD_MS)
		stage = 2;

	/* Another stage draws the whole frame. */
	if (stage != desk->waiting_stage) {
		desk->waiting_stage = stage;
		desk->spun_at = app->now;
		app->dirty = 1;
		return;
	}

	/* The mark turns only while its chip is drawn. */
	if (stage != 1 || desk->chip.width <= 0)
		return;
	if (app->now < desk->spun_at + FOLDER_SPIN_MS)
		return;
	desk->spun_at = app->now;
	fm_ui_damage(app, &desk->chip);

	/* Succeeded: a turn of the mark is asked for. */
	return;
}

/* Says that the account's folder is being got ready (what pasting or a new folder would do cannot be done yet). */
static void
folder_preparing(
	struct fm_app *app)
{
	char words[256];
	const char *name;

	/* The words with the service's name. */
	name = folder_name(app);
	(void)kl_tr_format(words, sizeof(words), kl_tr("Getting the {1} desktop ready..."), name, (const char *)NULL);
	fm_ui_message(app, words);

	/* Succeeded: the user was told. */
	return;
}

/* Takes a press of a button while waiting: only the card's button does anything. */
static void
folder_press(
	struct fm_app *app,
	const struct fm_event *event)
{
	int inside;

	/* The widgets see it, so that the button is drawn pressed. */
	fm_widgets_input(app, event);
	app->dirty = 1;
	if (event->button != FM_BUTTON_LEFT || !event->pressed)
		return;

	/* The card's button, where it was drawn. */
	inside = folder_inside(&app->desk.local_button, event->x, event->y);
	if (inside)
		folder_local(app);

	/* Succeeded: the press is taken. */
	return;
}

/* Takes a key while waiting: Enter presses the card's button; pasting and a new folder say why nothing happens. */
static void
folder_key(
	struct fm_app *app,
	const struct fm_event *event)
{
	/* Enter, once the card is shown. */
	if (event->key == FOLDER_KEY_ENTER || event->key == FOLDER_KEY_KPENTER) {
		if (app->desk.local_button.width > 0)
			folder_local(app);
		return;
	}

	/* Ctrl+V, and Ctrl+Shift+N. */
	if ((event->modifiers & FM_MOD_CTRL) == 0U)
		return;
	if (event->key == FOLDER_KEY_V)
		folder_preparing(app);
	if (event->key == FOLDER_KEY_N && (event->modifiers & FM_MOD_SHIFT) != 0U)
		folder_preparing(app);

	/* Succeeded: the key is taken. */
	return;
}

/* Follows the pointer while waiting, so that the card's button lights under it. */
static void
folder_light(
	struct fm_app *app,
	const struct fm_event *event)
{
	struct fm_desktop *desk;
	int lit;

	/* The widgets follow the pointer. */
	fm_widgets_input(app, event);

	/* A frame only when the button lights or goes dark. */
	desk = &app->desk;
	lit = 0;
	if (event->type == FM_EVENT_MOTION)
		lit = folder_inside(&desk->local_button, event->x, event->y);
	if (lit == desk->button_lit)
		return;
	desk->button_lit = lit;
	app->dirty = 1;

	/* Succeeded: the button is drawn again. */
	return;
}

/*
 * The card's button: the desktop goes back to this computer's folder, and
 * shows it at once.
 */
static void
folder_local(
	struct fm_app *app)
{
	int moved;
	int error;

	/* Only the account the card spoke of is turned off; one set since is followed instead. */
	error = user_dirs_cloud_off(app->home, app->desk.account);
	if (error != 0) {
		fm_ui_message(app, kl_tr(strerror(error)));
		return;
	}

	/* This computer's folder, now. */
	moved = folder_read(app);
	if (moved)
		folder_switch(app);

	/* Succeeded: the desktop shows this computer's folder. */
	return;
}

/* Tells whether a point is in a rectangle (an empty one holds none). */
static int
folder_inside(
	const struct kl_rect *rect,
	int x,
	int y)
{
	/* Each side. */
	if (x < rect->x || x >= rect->x + rect->width)
		return 0;
	if (y < rect->y || y >= rect->y + rect->height)
		return 0;

	/* The point is in it. */
	return 1;
}

/* Draws the words in the middle of the desktop: a chip as libkeiland's, with the turning mark before the words. */
static void
folder_chip(
	struct fm_app *app,
	struct kl_canvas *canvas)
{
	struct fm_desktop *desk;
	struct kl_style style;
	struct kl_rect chip;
	char words[256];
	const char *name;
	size_t length;
	kl_color ground;
	int width;
	int baseline;

	/* The words with the service's name. */
	desk = &app->desk;
	name = folder_name(app);
	(void)kl_tr_format(words, sizeof(words), kl_tr("Getting the {1} desktop ready..."), name, (const char *)NULL);
	length = strlen(words);

	/* As wide as the mark and the words, in the middle. */
	width = kl_text_width(app->text, words, length, FOLDER_CHIP_TEXT, 0);
	chip.width = width + 2 * FOLDER_CHIP_PADDING + FOLDER_MARK_SIZE + FOLDER_MARK_GAP;
	chip.height = FOLDER_CHIP_HEIGHT;
	chip.x = (canvas->width - chip.width) / 2;
	chip.y = (canvas->height - chip.height) / 2;
	desk->chip = chip;

	/* A white chip with an edge and a soft shadow. */
	fm_style(app, canvas, &style);
	ground = kl_theme_follow(KL_RGBA(0xffffff, 240), KL_RGBA(0x2c313b, 240));
	kl_canvas_shadow(canvas, (float)chip.x, (float)chip.y + 2.0f, (float)chip.width, (float)chip.height, FOLDER_CHIP_RADIUS, 8.0f, style.theme->shadow);
	kl_canvas_round(canvas, (float)chip.x, (float)chip.y, (float)chip.width, (float)chip.height, FOLDER_CHIP_RADIUS, ground);
	kl_canvas_round_border(canvas, (float)chip.x, (float)chip.y, (float)chip.width, (float)chip.height, FOLDER_CHIP_RADIUS, 1.0f, style.theme->panel_edge);

	/* The mark, and the words after it. */
	folder_mark(app, canvas, (float)(chip.x + FOLDER_CHIP_PADDING + FOLDER_MARK_SIZE / 2), (float)chip.y + (float)chip.height / 2.0f);
	baseline = kl_text_center(FOLDER_CHIP_TEXT, chip.y, chip.height);
	(void)kl_text_draw(app->text, canvas, chip.x + FOLDER_CHIP_PADDING + FOLDER_MARK_SIZE + FOLDER_MARK_GAP, baseline, words, length, FOLDER_CHIP_TEXT, 0, style.theme->text);

	/* Succeeded: the words are drawn. */
	return;
}

/* Draws the turning mark: a faint ring, and a quarter of it in the accent colour going round with the time. */
static void
folder_mark(
	struct fm_app *app,
	struct kl_canvas *canvas,
	float centre_x,
	float centre_y)
{
	struct kl_style style;
	float points[4 * (FOLDER_MARK_PIECES + 1)];
	float inner;
	float start;
	float angle;
	unsigned index;
	unsigned back;

	/* The ring. */
	fm_style(app, canvas, &style);
	kl_canvas_ring(canvas, centre_x, centre_y, FOLDER_MARK_RADIUS, FOLDER_MARK_WIDTH, 1.0f, style.theme->track);

	/* Where the turn is now. */
	start = FOLDER_TURN_ANGLE * (float)(app->now % FOLDER_TURN_MS) / (float)FOLDER_TURN_MS;

	/* The arc: its outer edge forward, its inner edge back. */
	inner = FOLDER_MARK_RADIUS - FOLDER_MARK_WIDTH;
	for (index = 0; index <= FOLDER_MARK_PIECES; index++) {
		angle = start + FOLDER_TURN_ANGLE / 4.0f * (float)index / (float)FOLDER_MARK_PIECES;
		back = 2U * FOLDER_MARK_PIECES + 1U - index;
		points[2U * index] = centre_x + FOLDER_MARK_RADIUS * sinf(angle);
		points[2U * index + 1U] = centre_y - FOLDER_MARK_RADIUS * cosf(angle);
		points[2U * back] = centre_x + inner * sinf(angle);
		points[2U * back + 1U] = centre_y - inner * cosf(angle);
	}
	kl_canvas_polygon(canvas, points, 2 * (FOLDER_MARK_PIECES + 1), style.theme->accent);

	/* Succeeded: the mark is drawn. */
	return;
}

/* Draws the card that offers this computer's desktop, as a question's card, the window not dimmed. */
static void
folder_card(
	struct fm_app *app,
	struct kl_canvas *canvas)
{
	struct fm_desktop *desk;
	struct kl_style style;
	struct kl_rect card;
	struct kl_rect button;
	char title[256];
	char detail[512];
	const char *name;
	const char *rest;
	const char *label;
	size_t first;
	int width;

	/* libkeiland's white panel in the middle. */
	desk = &app->desk;
	card.width = FOLDER_CARD_WIDTH;
	card.height = FOLDER_CARD_HEIGHT;
	card.x = (canvas->width - card.width) / 2;
	card.y = (canvas->height - card.height) / 2;
	fm_style(app, canvas, &style);
	style.glass = 0;
	kl_panel(&style, &card, 0);

	/* What is wrong, and that the files stay. */
	name = folder_name(app);
	(void)kl_tr_format(title, sizeof(title), kl_tr("The {1} desktop cannot be shown"), name, (const char *)NULL);
	(void)kl_tr_format(detail, sizeof(detail), kl_tr("Your files are still in {1}. It comes back by itself when it can be shown."), name, (const char *)NULL);
	width = card.width - 48;
	(void)kl_text_draw_fit(app->text, canvas, card.x + 24, card.y + 40, title, 16U, 1, width, FM_COLOR_TEXT);

	/* The detail on two lines. */
	first = kl_text_break(app->text, detail, 13U, 0, width);
	(void)kl_text_draw(app->text, canvas, card.x + 24, card.y + 68, detail, first, 13U, 0, FM_COLOR_TEXT_SECONDARY);
	rest = detail + first;
	while (*rest == ' ')
		rest++;
	if (*rest != '\0')
		(void)kl_text_draw_fit(app->text, canvas, card.x + 24, card.y + 86, rest, 13U, 0, width, FM_COLOR_TEXT_SECONDARY);

	/* The button at the bottom right, wider when its words need it. */
	label = kl_tr("Use the Desktop on This Computer");
	button.width = fm_button_width(app, label);
	if (button.width < FOLDER_BUTTON_WIDTH)
		button.width = FOLDER_BUTTON_WIDTH;
	button.height = FOLDER_BUTTON_HEIGHT;
	button.x = card.x + card.width - 24 - button.width;
	button.y = card.y + card.height - 24 - button.height;
	fm_button(app, canvas, &button, label, FM_BUTTON_LOCAL_DESKTOP, 0U);
	desk->local_button = button;

	/* Succeeded: the card is drawn. */
	return;
}
