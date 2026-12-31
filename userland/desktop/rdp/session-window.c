/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One connection window: it asks for a password when it has none, starts the
 * session, shows the cards of session-view.c until the server's picture
 * comes, sends the keyboard and pointer to it, and after it ends shows why,
 * asks about a certificate or a password, or closes.
 *
 * The window keeps one copy of the password only until it is used: it is
 * erased on every session end except certificate prompts, once a certificate
 * is trusted and passed to the session, once frames arrive, and when the
 * window closes.  A window closed while its session runs keeps its record
 * until the session's last post.
 *
 * The picture is shown through the GPU when there is one, and only the
 * rectangle the server changed is drawn and shown again.
 *
 * The View menu's Full Screen (F11) makes the window fill the screen and
 * takes it back.  It is carried out by the window itself, so it works
 * whether the server answers or not.
 *
 * The keys the desktop keeps for itself (the Windows key, Alt+Tab, Alt+Space,
 * Ctrl+Alt+Del) reach the server through the keys rdp_key_substitute gives,
 * in a window and in full screen alike.
 *
 * The text clipboard goes both ways.  Another program's copy is offered to
 * the server and read only when the server pastes; the server's copy is
 * taken into this side's clipboard only while the window has the keyboard,
 * since the compositor takes it from no other window.
 */

#include "app.h"
#include "rdp-client.h"
#include "session-view.h"

#include "userland/desktop/librdp/rdp.h"

#include <crypto/crypto.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The ground where the server's picture does not reach. */
#define SESSION_GROUND		0xff181c20U

/* The keys held down that are told apart. */
#define SESSION_HELD_MAX	32U

/* The window's menu: View and, in it, Full Screen, with the action it sends and its shortcut F11 (an XKB keysym). */
#define SESSION_MENU_VIEW		1U
#define SESSION_MENU_FULLSCREEN		2U
#define SESSION_MENU_ACTION_FULLSCREEN	1U
#define SESSION_KEY_F11			0xffc8U

/* The scancodes of the held keys that choose a replaced key; Ctrl's and Alt's extended forms carry the flag above. */
#define SESSION_SCAN_CTRL		0x1dU
#define SESSION_SCAN_LEFT_ALT		0x38U
#define SESSION_SCAN_LEFT_SHIFT		0x2aU
#define SESSION_SCAN_RIGHT_SHIFT	0x36U

/* The evdev keys of the replaced keys that are treated apart. */
#define SESSION_KEY_HOME		102U
#define SESSION_KEY_PAGE_UP		104U
#define SESSION_KEY_PAGE_DOWN		109U

/* How far a touch pad's fingers scroll for one notch of the server's wheel (logical pixels; the window does not follow the compositor's scale). */
#define SESSION_NOTCH_PIXELS	60.0

/* The window's own post: draw once more after a present that was out of date. */
#define SESSION_POST_REDRAW		0x72647064U

/*
 * One connection window's record: rdp_session_window_open makes it, and it
 * lives until its window is closed and its session, if one ran, has ended.
 */
struct rdp_session_window {
	struct rdp_app *app;
	struct kl_window *window;		/* NULL once the user closed it. */
	struct kl_ui *ui;
	struct rdp_host_entry target;		/* The one copy of the password. */
	struct session_view view;
	struct rdp_app_session *session;	/* NULL while a card asks or tells. */
	char pin[RDP_KNOWN_FINGERPRINT];	/* The fingerprint remembered at the last connection. */
	uint32_t *pixels;
	size_t capacity;
	uint32_t width;
	uint32_t height;
	int picture;				/* The server's picture is shown instead of a card. */
	int dirty;				/* The window must be drawn. */
	int whole;				/* All of the window's pixels must be drawn and shown again. */
	int part_any;				/* part holds what was not shown yet. */
	struct kl_rect part;			/* The rectangle of the picture that is new and not yet shown. */
	int menu;				/* The window shows the View menu. */
	uint32_t held[SESSION_HELD_MAX];	/* The held keys' scancodes, with their flags above. */
	unsigned held_count;
	uint32_t replaced;			/* The key whose press was last replaced, while it may repeat; 0 else. */
	double scroll_way;			/* The touch pad's fingers' way down not yet sent as a notch. */
	int focused;				/* The window has the keyboard. */
	int32_t paste;				/* The read of this side's clipboard for the server; 0 without one. */
	int redraw_posted;			/* A present out of date already asked to be drawn again. */
};

static void session_free(struct rdp_session_window *w);
static void session_close(struct rdp_session_window *w);
static void session_card(struct rdp_session_window *w, enum session_card card);
static void session_connect(struct rdp_session_window *w);
static void session_act(struct rdp_session_window *w, enum session_action action);
static void session_ended(struct rdp_session_window *w);
static void session_resize(struct rdp_session_window *w);
static void session_menu(struct rdp_session_window *w);
static void session_menu_state(struct rdp_session_window *w);
static void session_fullscreen_toggle(struct rdp_session_window *w);
static enum session_action session_draw(struct rdp_session_window *w);
static void session_show_picture(struct rdp_session_window *w);
static void session_ground(struct rdp_session_window *w, const struct kl_rect *picture);
static void session_part_add(struct rdp_session_window *w, const struct kl_rect *part);
static void session_key(struct rdp_session_window *w, const struct kl_window_event *event);
static int session_replace_key(struct rdp_session_window *w, const struct kl_window_event *event);
static void session_pointer(struct rdp_session_window *w, const struct kl_window_event *event);
static void session_wheel(struct rdp_session_window *w, int down, uint16_t x, uint16_t y);
static void session_release_held(struct rdp_session_window *w);
static void session_redraw_soon(struct rdp_session_window *w);
static void session_clip(struct rdp_session_window *w);
static void session_paste_done(struct rdp_session_window *w, const struct kl_window_event *event);
static void session_paste_drop(struct rdp_session_window *w);
static uint64_t session_now_us(void);

/*
 * Opens a connection window for target; it connects at once, or first asks for
 * the password the target lacks.
 */
int
rdp_session_window_open(
	struct rdp_app *app,
	const struct rdp_host_entry *target)
{
	struct rdp_session_window *w;
	struct kl_window_options options;
	unsigned slot;
	int error;

	/* A free place among the windows. */
	for (slot = 0U; slot < RDP_SESSIONS_MAX; slot++) {
		if (app->sessions[slot] == NULL)
			break;
	}

	/* Every place taken: no more windows. */
	if (slot == RDP_SESSIONS_MAX)
		return EBUSY;

	/* The record, all zero. */
	w = (struct rdp_session_window *)calloc(1U, sizeof(*w));
	if (w == NULL)
		return ENOMEM;

	/* The window keeps its own copy of the target. */
	w->app = app;
	w->target = *target;
	w->ui = kl_ui_create();
	if (w->ui == NULL) {
		session_free(w);
		return ENOMEM;
	}

	/* The window, named after the computer. */
	memset(&options, 0, sizeof(options));
	options.application = "rdp";
	options.title = w->target.name[0] != '\0' ? w->target.name : w->target.host_name;
	options.width = w->target.width;
	options.height = w->target.height;
	options.present = KL_PRESENT_VULKAN;
	errno = 0;
	w->window = kl_app_window_create(app->app, &options);
	if (w->window == NULL) {
		error = errno != 0 ? errno : EIO;
		session_free(w);
		return error;
	}

	/* The View menu, where the compositor shows menus. */
	session_menu(w);
	w->width = w->target.width;
	w->height = w->target.height;
	session_resize(w);
	if (w->pixels == NULL) {
		kl_window_close(w->window);
		session_free(w);
		return ENOMEM;
	}

	/* The record is the program's from here on. */
	app->sessions[slot] = w;

	/* What the cards show. */
	w->view.target = &w->target;
	if (w->target.password[0] == '\0')
		session_card(w, SESSION_CARD_SIGN_IN);
	else
		session_connect(w);

	/* Succeeded: the window is open. */
	return 0;
}

/*
 * Finds the connection window of a kl_window, or NULL.
 */
struct rdp_session_window *
rdp_session_window_of(
	struct rdp_app *app,
	const struct kl_window *window)
{
	unsigned slot;

	/* No window is no connection's. */
	if (window == NULL)
		return NULL;

	/* The record that holds this window. */
	for (slot = 0U; slot < RDP_SESSIONS_MAX; slot++) {
		if (app->sessions[slot] != NULL && app->sessions[slot]->window == window)
			return app->sessions[slot];
	}

	/* The window is another kind's. */
	return NULL;
}

/*
 * Takes a post of a session: a new frame, its clipboard, or its end.  A post of no window's session is dropped.
 */
void
rdp_session_window_post(
	struct rdp_app *app,
	uint32_t code,
	const void *session)
{
	struct rdp_session_window *w;
	unsigned slot;
	int ready;

	/* The window whose session posted. */
	w = NULL;
	for (slot = 0U; slot < RDP_SESSIONS_MAX; slot++) {
		if (app->sessions[slot] != NULL && session != NULL &&
		    (const void *)app->sessions[slot]->session == session) {
			w = app->sessions[slot];
			break;
		}
	}

	/* A post of a session no window holds is dropped. */
	if (w == NULL)
		return;

	/* The session ended. */
	if (code == RDP_APP_POST_END) {
		session_ended(w);
		return;
	}

	/* Its clipboard has something. */
	if (code == RDP_APP_POST_CLIP) {
		session_clip(w);
		return;
	}

	/* The first frame takes the card's place; the server then takes the keys, not the text input. */
	if (w->window == NULL)
		return;

	/* The first frame. */
	if (!w->picture) {
		ready = rdp_app_session_frame_size(w->session, NULL, NULL);
		if (!ready)
			return;

		/* The picture takes the window, and the password is no longer needed. */
		w->picture = 1;
		w->whole = 1;
		w->part_any = 0;
		OPENSSL_cleanse(w->target.password, sizeof(w->target.password));
		session_view_wipe(&w->view);
		kl_window_text_input(w->window, 0);
	}

	/* The window is drawn again with what came. */
	w->dirty = 1;
}

/*
 * Takes one input of a connection window.
 */
void
rdp_session_window_event(
	struct rdp_session_window *w,
	const struct kl_window_event *event)
{
	int own;

	/* Closing the window stops its session. */
	if (event->kind == KL_WINDOW_CLOSE) {
		session_close(w);
		return;
	}

	/* The window's own wish to draw once more. */
	if (event->kind == KL_WINDOW_POST && event->code == SESSION_POST_REDRAW) {
		w->dirty = 1;
		return;
	}

	/* This side's clipboard, read for the server; the card's own pastes have other numbers. */
	if (event->kind == KL_WINDOW_PASTE && w->paste != 0 && event->id == w->paste) {
		session_paste_done(w, event);
		return;
	}

	/* The menu's Full Screen (F11 is its shortcut), on a card as over the picture. */
	if (event->kind == KL_WINDOW_ACTION && event->code == SESSION_MENU_ACTION_FULLSCREEN) {
		session_fullscreen_toggle(w);
		return;
	}

	/* A new size, also the compositor's own leaving of full screen; the menu shows which it is. */
	if (event->kind == KL_WINDOW_RESIZE) {
		session_resize(w);
		if (w->session != NULL)
			rdp_app_session_request_resize(w->session, w->width, w->height);

		/* The menu shows whether the window fills the screen. */
		session_menu_state(w);
		w->dirty = 1;
		return;
	}

	/* A window that loses the keyboard releases what the server holds. */
	if (event->kind == KL_WINDOW_FOCUS) {
		w->focused = event->pressed;
		if (!event->pressed)
			session_release_held(w);
	}

	/* A new clipboard is offered to the server, but not the text the window itself put there. */
	if (event->kind == KL_WINDOW_SELECTION && event->code == KL_SELECTION_CLIPBOARD && w->session != NULL) {
		own = kl_window_selection_own(w->window, KL_SELECTION_CLIPBOARD);
		if (!own)
			rdp_app_session_clip_offer(w->session, event->pressed);
	}

	/* The keys go to the server or the card. */
	if (event->kind == KL_WINDOW_KEY) {
		session_key(w, event);
		return;
	}

	/* The server's picture takes the pointer; a card's widgets take the input otherwise. */
	if (w->picture) {
		session_pointer(w, event);
		return;
	}

	/* The card's widgets take the rest, and the card is drawn again. */
	(void)kl_ui_window_input(w->ui, event);
	w->dirty = 1;
}

/*
 * Draws the windows that changed, and does what their cards were told.
 */
void
rdp_session_windows_draw(
	struct rdp_app *app)
{
	struct rdp_session_window *w;
	enum session_action action;
	unsigned slot;
	unsigned pass;

	/* Every window that changed. */
	for (slot = 0U; slot < RDP_SESSIONS_MAX; slot++) {
		/* A choice made in a card may change the card: it is drawn once more. */
		for (pass = 0U; pass < 2U; pass++) {
			w = app->sessions[slot];
			if (w == NULL || w->window == NULL || !w->dirty)
				break;

			/* The card or the picture, and what the card was told. */
			action = session_draw(w);
			if (action == SESSION_ACTION_NONE)
				break;

			/* What was chosen is done. */
			session_act(w, action);
		}
	}
}

/*
 * Marks every window to be drawn again (the theme or the language changed).
 */
void
rdp_session_windows_mark(
	struct rdp_app *app)
{
	unsigned slot;

	/* Every record is drawn again as a whole. */
	for (slot = 0U; slot < RDP_SESSIONS_MAX; slot++) {
		if (app->sessions[slot] == NULL)
			continue;

		/* Its pixels are all new. */
		app->sessions[slot]->dirty = 1;
		app->sessions[slot]->whole = 1;

		/* The menu's words are in the display language too. */
		if (app->sessions[slot]->window != NULL)
			session_menu(app->sessions[slot]);
	}
}

/*
 * Counts the records of connection windows, and among them the windows still open.
 */
unsigned
rdp_session_windows_count(
	const struct rdp_app *app,
	unsigned *open)
{
	unsigned count;
	unsigned slot;

	/* Nothing counted yet. */
	count = 0U;
	*open = 0U;
	for (slot = 0U; slot < RDP_SESSIONS_MAX; slot++) {
		if (app->sessions[slot] == NULL)
			continue;

		/* A window still open counts both ways. */
		count++;
		if (app->sessions[slot]->window != NULL)
			(*open)++;
	}

	/* Succeeded: the records, with the open windows in *open. */
	return count;
}

/*
 * Erases every password before the program ends without waiting for its sessions.
 */
void
rdp_session_windows_abandon(
	struct rdp_app *app)
{
	unsigned slot;

	/* Every record's password and fields. */
	for (slot = 0U; slot < RDP_SESSIONS_MAX; slot++) {
		if (app->sessions[slot] == NULL)
			continue;

		/* Erased in place. */
		OPENSSL_cleanse(app->sessions[slot]->target.password, sizeof(app->sessions[slot]->target.password));
		session_view_wipe(&app->sessions[slot]->view);
	}
}

/* Frees a record with no session and no window, and its password. */
static void
session_free(
	struct rdp_session_window *w)
{
	unsigned slot;

	/* Its place is free again. */
	for (slot = 0U; slot < RDP_SESSIONS_MAX; slot++) {
		if (w->app->sessions[slot] == w)
			w->app->sessions[slot] = NULL;
	}

	/* The password goes before the memory does. */
	OPENSSL_cleanse(w->target.password, sizeof(w->target.password));
	session_view_wipe(&w->view);
	if (w->ui != NULL)
		kl_ui_destroy(w->ui);

	/* The pixels and the record. */
	free(w->pixels);
	free(w);
}

/* Closes the window; a running session is told to stop and its record waits for the end. */
static void
session_close(
	struct rdp_session_window *w)
{
	OPENSSL_cleanse(w->target.password, sizeof(w->target.password));
	session_view_wipe(&w->view);
	session_release_held(w);
	session_paste_drop(w);
	if (w->session != NULL)
		rdp_app_session_cancel(w->session);

	/* The window goes; the record stays while a session still runs. */
	kl_window_close(w->window);
	w->window = NULL;
	if (w->session == NULL)
		session_free(w);
}

/* Shows a card in place of the picture. */
static void
session_card(
	struct rdp_session_window *w,
	enum session_card card)
{
	session_release_held(w);
	w->picture = 0;
	w->dirty = 1;
	session_view_show(&w->view, w->ui, card, session_now_us());
}

/*
 * Starts a session with the window's password, after the certificate
 * remembered for the server is read; without it nothing is sent.
 */
static void
session_connect(
	struct rdp_session_window *w)
{
	struct rdp_app_target target;
	const char *user;
	int has_text;
	int error;

	/* The card forgets what the last session said. */
	w->view.refused = 0;
	w->view.connected = 0;
	w->view.store_error = 0;
	memset(&w->view.end, 0, sizeof(w->view.end));

	/* The certificate remembered for this computer, or none. */
	error = rdp_store_known_load(w->app->folder, w->target.host_name, w->target.port, w->pin, sizeof(w->pin));
	if (error != 0) {
		OPENSSL_cleanse(w->target.password, sizeof(w->target.password));
		session_view_wipe(&w->view);
		w->view.store_error = error;
		session_card(w, SESSION_CARD_ENDED);
		return;
	}

	/* The name is the target's, else what was typed on the sign-in card. */
	user = w->target.user[0] != '\0' ? w->target.user : w->view.user.text;

	/* The session's target, with the one copy of the password it needs. */
	memset(&target, 0, sizeof(target));
	(void)snprintf(target.host, sizeof(target.host), "%s", w->target.host_name);
	target.port = w->target.port;
	(void)snprintf(target.user, sizeof(target.user), "%.*s", (int)(sizeof(target.user) - 1U), user);
	(void)snprintf(target.domain, sizeof(target.domain), "%s", w->target.domain);
	memcpy(target.password, w->target.password, sizeof(target.password));
	target.password[sizeof(target.password) - 1U] = '\0';
	target.width = w->width;
	target.height = w->height;
	target.verify = RDP_VERIFY_PIN;
	(void)snprintf(target.pin, sizeof(target.pin), "%s", w->pin);

	/* The session starts behind the connecting card. */
	session_card(w, SESSION_CARD_CONNECTING);
	error = rdp_app_session_start(w->app->app, w->window, &target, &w->session);
	OPENSSL_cleanse(target.password, sizeof(target.password));
	if (error != 0) {
		OPENSSL_cleanse(w->target.password, sizeof(w->target.password));
		session_view_wipe(&w->view);
		w->session = NULL;
		w->view.end.reason = RDP_END_MEMORY;
		session_card(w, SESSION_CARD_ENDED);
		return;
	}

	/* A text already in this side's clipboard is offered once the server's clipboard starts. */
	has_text = kl_window_can_paste(w->window);
	rdp_app_session_clip_offer(w->session, has_text);
}

/* Does what a card was told; the record may be freed. */
static void
session_act(
	struct rdp_session_window *w,
	enum session_action action)
{
	size_t length;
	int error;

	/* Each choice of a card. */
	switch (action) {
	case SESSION_ACTION_CLOSE:
		session_close(w);
		return;
	case SESSION_ACTION_RETRY:
		/* The password typed on the sign-in card moves to the window's copy. */
		if (w->view.card == SESSION_CARD_SIGN_IN) {
			length = w->view.password.length;
			if (length >= sizeof(w->target.password))
				length = sizeof(w->target.password) - 1U;

			/* The window keeps the password typed, and the field is erased. */
			OPENSSL_cleanse(w->target.password, sizeof(w->target.password));
			memcpy(w->target.password, w->view.password.text, length);
			session_view_wipe(&w->view);
			session_connect(w);
			return;
		}

		/* Retrying from an ended card asks for the password again rather than reconnecting silently. */
		OPENSSL_cleanse(w->target.password, sizeof(w->target.password));
		session_view_wipe(&w->view);
		w->view.refused = 0;
		session_card(w, SESSION_CARD_SIGN_IN);
		return;
	case SESSION_ACTION_TRUST:
		/* The fingerprint the card showed is the one remembered. */
		error = rdp_store_known_save(w->app->folder, w->target.host_name, w->target.port, w->view.end.fingerprint);
		if (error != 0) {
			OPENSSL_cleanse(w->target.password, sizeof(w->target.password));
			session_view_wipe(&w->view);
			w->view.store_error = error;
			session_card(w, SESSION_CARD_ENDED);
			return;
		}

		/* The fingerprint is saved, so this connection passes it. */
		session_connect(w);
		OPENSSL_cleanse(w->target.password, sizeof(w->target.password));
		session_view_wipe(&w->view);
		return;
	case SESSION_ACTION_NONE:
		break;
	}
}

/* Reads why the session ended, joins it, and shows the card that follows. */
static void
session_ended(
	struct rdp_session_window *w)
{
	struct rdp_app_end end;
	int connected;
	int arrived;
	int ended;

	/* A post of a session still running changes nothing. */
	ended = rdp_app_session_end(w->session, &end);
	if (!ended)
		return;

	/* The desktop arrived when the session says so or its picture shows. */
	connected = 0;
	arrived = rdp_app_session_connected(w->session);
	if (arrived != 0 || w->picture)
		connected = 1;

	/* The session is joined and gone before the next card. */
	session_release_held(w);
	session_paste_drop(w);
	rdp_app_session_stop(w->session);
	w->session = NULL;

	/* A window already closed only waited for this. */
	if (w->window == NULL) {
		session_free(w);
		return;
	}

	/* Erases the window's password on every end except certificate prompts. */
	if (end.reason != RDP_END_CERT_UNKNOWN && end.reason != RDP_END_CERT_CHANGED) {
		OPENSSL_cleanse(w->target.password, sizeof(w->target.password));
		session_view_wipe(&w->view);
	}

	/* The card after the session says how it ended. */
	w->view.end = end;
	w->view.connected = connected;
	w->view.refused = 0;
	w->view.store_error = 0;
	switch (end.reason) {
	case RDP_END_CANCELLED:
		session_close(w);
		return;
	case RDP_END_CERT_UNKNOWN:
		session_card(w, SESSION_CARD_CERT_NEW);
		return;
	case RDP_END_CERT_CHANGED:
		(void)snprintf(w->view.known, sizeof(w->view.known), "%s", w->pin);
		session_card(w, SESSION_CARD_CERT_CHANGED);
		return;
	case RDP_END_AUTH:
		w->view.refused = 1;
		session_card(w, SESSION_CARD_SIGN_IN);
		return;
	default:
		session_card(w, SESSION_CARD_ENDED);
		return;
	}
}

/* Takes the window's new size and the pixels for it. */
static void
session_resize(
	struct rdp_session_window *w)
{
	uint32_t width;
	uint32_t height;
	uint32_t *pixels;
	size_t need;
	int error;

	/* A closed window has no size. */
	if (w->window == NULL)
		return;

	/* New pixels, or a new swapchain, hold nothing that was shown. */
	w->whole = 1;
	w->part_any = 0;
	width = w->width;
	height = w->height;
	error = kl_window_present_resize(w->window, &width, &height);
	if (error != 0 || width == 0U || height == 0U) {
		width = w->width;
		height = w->height;
	}

	/* Pixels for the new size; they only grow. */
	need = (size_t)width * (size_t)height;
	if (need > w->capacity) {
		pixels = (uint32_t *)realloc(w->pixels, need * sizeof(*pixels));
		if (pixels == NULL) {
			/* Nothing is drawn until a size fits: the old pixels are too small for the window's buffer. */
			free(w->pixels);
			w->pixels = NULL;
			w->capacity = 0U;
			return;
		}

		/* The new pixels are the window's. */
		w->pixels = pixels;
		w->capacity = need;
	}

	/* The size the window draws at. */
	w->width = width;
	w->height = height;
}

/* Gives the window its View menu, in the display language; without the System Menu it has none and works as before. */
static void
session_menu(
	struct rdp_session_window *w)
{
	struct kl_menu_entry entries[2];
	int error;

	/* The View menu. */
	memset(entries, 0, sizeof(entries));
	entries[0].id = SESSION_MENU_VIEW;
	entries[0].parent = KL_MENU_ROOT;
	entries[0].type = KL_MENU_ITEM_SUBMENU;
	entries[0].label = kl_tr("View");
	entries[0].role = KL_MENU_ROLE_NONE;

	/* Full Screen, with F11, checked while the window fills the screen. */
	entries[1].id = SESSION_MENU_FULLSCREEN;
	entries[1].parent = SESSION_MENU_VIEW;
	entries[1].type = KL_MENU_ITEM_CHECKBOX;
	entries[1].label = kl_tr("Full Screen");
	entries[1].action = SESSION_MENU_ACTION_FULLSCREEN;
	entries[1].role = KL_MENU_ROLE_FULLSCREEN;
	entries[1].keysym = SESSION_KEY_F11;

	/* A compositor without the System Menu shows none. */
	error = kl_window_set_menu(w->window, entries, sizeof(entries) / sizeof(entries[0]));
	if (error != 0)
		return;

	/* Succeeded: the menu is shown, checked as the window is now. */
	w->menu = 1;
	session_menu_state(w);
}

/* Checks the menu's Full Screen as the window is now. */
static void
session_menu_state(
	struct rdp_session_window *w)
{
	unsigned state;
	int fullscreen;

	/* Nothing to show without a menu. */
	if (!w->menu)
		return;

	/* The state the compositor configured last, never one remembered here. */
	state = 0U;
	fullscreen = kl_window_fullscreen(w->window);
	if (fullscreen)
		state = KL_ACTION_CHECKED;

	/* The item's check follows it. */
	(void)kl_window_set_action_state(w->window, SESSION_MENU_ACTION_FULLSCREEN, state);
}

/* Makes the window fill the screen, or takes it back to a window; the server is not waited for. */
static void
session_fullscreen_toggle(
	struct rdp_session_window *w)
{
	int fullscreen;

	/* Asks for the other state; the compositor's answer comes as a new size. */
	fullscreen = kl_window_fullscreen(w->window);
	kl_window_set_fullscreen(w->window, !fullscreen);
}

/* Draws the picture or the card; returns what the card was told. */
static enum session_action
session_draw(
	struct rdp_session_window *w)
{
	struct kl_canvas canvas;
	struct kl_style style;
	enum session_action action;
	int error;

	/* Drawn now; without pixels there is nothing to draw. */
	w->dirty = 0;
	action = SESSION_ACTION_NONE;
	if (w->pixels == NULL)
		return action;

	/* The server's picture takes the card's place. */
	if (w->picture) {
		session_show_picture(w);
		return action;
	}

	/* The card, drawn over all of the window. */
	error = kl_canvas_init(&canvas, w->pixels, (size_t)w->width, (int)w->width, (int)w->height);
	if (error != 0)
		return action;

	/* The card is laid out on the window's pixels. */
	memset(&style, 0, sizeof(style));
	style.canvas = &canvas;
	style.text = &w->app->text;
	style.theme = kl_theme_default();
	action = session_view_draw(&w->view, w->ui, &style, (int)w->width, (int)w->height, session_now_us());
	kl_canvas_release(&canvas);

	/* A buffer still read by the compositor is drawn again after its events. */
	error = kl_window_present(w->window, w->pixels, (size_t)w->width);
	if (error == EAGAIN) {
		session_resize(w);
		session_redraw_soon(w);
	} else {
		w->redraw_posted = 0;
		if (error == EBUSY)
			w->dirty = 1;
	}

	/* The field with the keyboard tells the compositor where it is. */
	kl_ui_window_text(w->ui, w->window);

	/* Succeeded: what the card was told. */
	return action;
}

/*
 * Draws what is new of the server's picture and shows it: all of the window
 * when its pixels must be drawn again, else the rectangle not shown yet.
 */
static void
session_show_picture(
	struct rdp_session_window *w)
{
	const struct kl_rect *parts;
	struct kl_rect part;
	unsigned count;
	int kind;
	int error;

	/* What is new of the picture, at its place from the top left of the window. */
	memset(&part, 0, sizeof(part));
	kind = rdp_app_session_take_frame(w->session, w->pixels, w->width, w->height, w->whole, &part);
	if (kind == RDP_APP_FRAME_WHOLE)
		w->whole = 1;

	/* The whole window with the ground around the picture, or the rectangle not shown yet. */
	parts = NULL;
	count = 0U;
	if (w->whole) {
		session_ground(w, &part);
	} else {
		if (kind == RDP_APP_FRAME_PART)
			session_part_add(w, &part);

		/* A frame that changed nothing shows nothing. */
		if (!w->part_any)
			return;

		/* Only the rectangle is shown. */
		parts = &w->part;
		count = 1U;
	}

	/* What was shown is not owed any more. */
	error = kl_window_present_parts(w->window, w->pixels, (size_t)w->width, parts, count);
	if (error != EAGAIN)
		w->redraw_posted = 0;

	/* Shown: nothing is owed. */
	if (error == 0) {
		w->whole = 0;
		w->part_any = 0;
		return;
	}

	/* A buffer still read by the compositor keeps what is owed, shown after its events. */
	if (error == EBUSY) {
		w->dirty = 1;
		return;
	}

	/* Anything else loses it: all of the window is drawn again, at the size it now has after EAGAIN. */
	w->whole = 1;
	if (error == EAGAIN) {
		session_resize(w);
		session_redraw_soon(w);
	}
}

/* Paints the ground where the picture, at the window's top left, does not reach. */
static void
session_ground(
	struct rdp_session_window *w,
	const struct kl_rect *picture)
{
	uint32_t from;
	uint32_t x;
	uint32_t y;

	/* A row beside the picture starts at its right edge, a row below it at the left. */
	for (y = 0U; y < w->height; y++) {
		from = 0U;
		if (y < (uint32_t)picture->height)
			from = (uint32_t)picture->width;

		/* The rest of the row is ground. */
		for (x = from; x < w->width; x++)
			w->pixels[(size_t)y * w->width + x] = SESSION_GROUND;
	}
}

/* Grows the rectangle not yet shown to hold part too. */
static void
session_part_add(
	struct rdp_session_window *w,
	const struct kl_rect *part)
{
	int right;
	int bottom;

	/* The first one is kept as it is. */
	if (!w->part_any) {
		w->part = *part;
		w->part_any = 1;
		return;
	}

	/* Else the rectangle around both. */
	right = w->part.x + w->part.width;
	if (part->x + part->width > right)
		right = part->x + part->width;

	/* And the bottom edge. */
	bottom = w->part.y + w->part.height;
	if (part->y + part->height > bottom)
		bottom = part->y + part->height;

	/* The left and top edges move out to the new one. */
	if (part->x < w->part.x)
		w->part.x = part->x;

	/* The top edge the same way. */
	if (part->y < w->part.y)
		w->part.y = part->y;

	/* The size from the two far edges. */
	w->part.width = right - w->part.x;
	w->part.height = bottom - w->part.y;
}

/* A key: the server's while its picture shows, else the card's. */
static void
session_key(
	struct rdp_session_window *w,
	const struct kl_window_event *event)
{
	enum session_action action;
	uint64_t now;
	uint16_t scan;
	uint16_t flags;
	uint32_t held;
	unsigned i;
	int mapped;
	int kept;
	int replaced;

	/* The picture shows: the server has the key. */
	if (w->picture) {
		/* A key the desktop keeps for itself goes as the keys that stand for it. */
		if (event->pressed) {
			replaced = session_replace_key(w, event);
			if (replaced)
				return;
		}

		/* A key with no scancode goes nowhere. */
		mapped = rdp_evdev_to_scancode(event->code, &scan, &flags);
		if (!mapped)
			return;

		/* The key as the table of held keys knows it. */
		held = (uint32_t)scan | ((uint32_t)flags << 16);
		for (i = 0U; i < w->held_count; i++) {
			if (w->held[i] == held)
				break;
		}

		/* A press the table has no room for is not sent, so no key stays held. */
		if (event->pressed) {
			if (i == w->held_count) {
				if (w->held_count == SESSION_HELD_MAX)
					return;

				/* The server holds it from now on. */
				w->held[w->held_count++] = held;
			}

			/* A repeat is sent as a press again. */
			rdp_app_session_send_key(w->session, scan, flags);
			return;
		}

		/* Only a key the server was told of is released. */
		if (i == w->held_count)
			return;

		/* The last one takes its place in the table. */
		w->held[i] = w->held[--w->held_count];
		rdp_app_session_send_key(w->session, scan, (uint16_t)(flags | RDP_KBD_FLAG_RELEASE));
		return;
	}

	/* The card: its own keys first, then the widgets for what it lets through. */
	now = session_now_us();
	if (event->pressed) {
		action = session_view_key(&w->view, event->code, event->repeated, now);
		if (action != SESSION_ACTION_NONE) {
			session_act(w, action);
			return;
		}

		/* A key the view keeps does not reach the widgets. */
		kept = session_view_holds(&w->view, event->code, event->repeated, now);
		if (kept)
			return;
	}

	/* The widgets take it, and the card is drawn again. */
	(void)kl_ui_window_input(w->ui, event);
	w->dirty = 1;
}

/*
 * Sends the keys that stand for a key the desktop keeps for itself and
 * returns 1 when this press is taken; 0 when the key goes as it is.  The key
 * itself is not held, so its release goes nowhere.
 */
static int
session_replace_key(
	struct rdp_session_window *w,
	const struct kl_window_event *event)
{
	struct rdp_key_step steps[RDP_KEY_STEPS_MAX];
	unsigned count;
	unsigned kept;
	unsigned i;
	uint32_t scan;
	int ctrl;
	int alt;
	int shift;

	/* A new press ends the repeats of the key replaced before. */
	if (!event->repeated)
		w->replaced = 0U;

	/* A held replaced key is sent once; only Alt+PageUp and Alt+PageDown go on, walking the windows. */
	if (event->repeated &&
	    event->code == w->replaced &&
	    event->code != SESSION_KEY_PAGE_UP &&
	    event->code != SESSION_KEY_PAGE_DOWN)
		return 1;

	/* What is held at the server: either Ctrl, the left Alt (the right one is AltGr), either Shift. */
	ctrl = 0;
	alt = 0;
	shift = 0;
	for (i = 0U; i < w->held_count; i++) {
		scan = w->held[i] & 0xffffU;
		if (scan == SESSION_SCAN_CTRL)
			ctrl = 1;

		/* The left Alt. */
		if (w->held[i] == SESSION_SCAN_LEFT_ALT)
			alt = 1;

		/* Either Shift. */
		if (w->held[i] == SESSION_SCAN_LEFT_SHIFT || w->held[i] == SESSION_SCAN_RIGHT_SHIFT)
			shift = 1;
	}

	/* The keys that stand for this one, if it is one of them. */
	count = rdp_key_substitute(event->code, ctrl, alt, shift, steps);
	if (count == 0U)
		return 0;

	/* In order, as the server must see them. */
	for (i = 0U; i < count; i++)
		rdp_app_session_send_key(w->session, steps[i].scancode, steps[i].flags);

	/* The repeats of this key are known from now on. */
	w->replaced = event->code;

	/* Home's keys let go of the left Alt at the server, so its release is not sent again. */
	if (event->code == SESSION_KEY_HOME) {
		kept = 0U;
		for (i = 0U; i < w->held_count; i++) {
			if (w->held[i] == SESSION_SCAN_LEFT_ALT)
				continue;

			/* The others stay in their order. */
			w->held[kept] = w->held[i];
			kept++;
		}

		/* The table is shorter by what went. */
		w->held_count = kept;
	}

	/* Succeeded: the press was replaced. */
	return 1;
}

/* The pointer, to the server. */
static void
session_pointer(
	struct rdp_session_window *w,
	const struct kl_window_event *event)
{
	uint16_t flags;
	uint16_t x;
	uint16_t y;
	int down;

	/* The position, held to what the protocol carries. */
	x = 0U;
	if (event->x >= 65535.0)
		x = 65535U;
	else if (event->x > 0.0)
		x = (uint16_t)event->x;

	/* The same for the height. */
	y = 0U;
	if (event->y >= 65535.0)
		y = 65535U;
	else if (event->y > 0.0)
		y = (uint16_t)event->y;

	/* A movement. */
	if (event->kind == KL_WINDOW_MOTION) {
		rdp_app_session_send_mouse(w->session, RDP_PTR_FLAG_MOVE, x, y);
		return;
	}

	/* A button: the server's wheel has its own. */
	if (event->kind == KL_WINDOW_BUTTON) {
		flags = 0U;
		if (event->code == KL_BUTTON_LEFT)
			flags = RDP_PTR_FLAG_BUTTON1;
		else if (event->code == KL_BUTTON_RIGHT)
			flags = RDP_PTR_FLAG_BUTTON2;
		else if (event->code == KL_BUTTON_MIDDLE)
			flags = RDP_PTR_FLAG_BUTTON3;

		/* A button the server has no flag for is not sent. */
		if (flags == 0U)
			return;

		/* A press or a release. */
		if (event->pressed)
			flags |= RDP_PTR_FLAG_DOWN;

		/* Sent at the place it happened. */
		rdp_app_session_send_mouse(w->session, flags, x, y);
		return;
	}

	/* Fingers lifted from the touch pad leave no way behind. */
	if (event->kind == KL_WINDOW_AXIS_STOP)
		w->scroll_way = 0.0;

	/* Only a way up or down turns the server's wheel. */
	if (event->kind != KL_WINDOW_AXIS || event->dy == 0.0)
		return;

	/* A wheel's turn is one notch. */
	if (event->axis_source != KL_AXIS_SOURCE_FINGER) {
		down = 0;
		if (event->dy > 0.0)
			down = 1;

		/* Turns it that way. */
		session_wheel(w, down, x, y);
		return;
	}

	/* A touch pad's fingers turn a notch for each length they go; a turn the other way starts again. */
	if ((w->scroll_way > 0.0 && event->dy < 0.0) || (w->scroll_way < 0.0 && event->dy > 0.0))
		w->scroll_way = 0.0;

	/* The way so far, and a notch for each length of it. */
	w->scroll_way += event->dy;
	while (w->scroll_way >= SESSION_NOTCH_PIXELS) {
		w->scroll_way -= SESSION_NOTCH_PIXELS;
		session_wheel(w, 1, x, y);
	}
	while (w->scroll_way <= -SESSION_NOTCH_PIXELS) {
		w->scroll_way += SESSION_NOTCH_PIXELS;
		session_wheel(w, 0, x, y);
	}
}

/* One notch of the server's wheel at a place, down or up. */
static void
session_wheel(
	struct rdp_session_window *w,
	int down,
	uint16_t x,
	uint16_t y)
{
	uint16_t flags;

	/* A turn down or up, of one notch. */
	flags = RDP_PTR_FLAG_WHEEL;
	if (down)
		flags |= (uint16_t)(120U & 0x01FFU);
	else
		flags |= (uint16_t)(RDP_PTR_FLAG_WHEEL_NEGATIVE | ((-120) & 0x00FFU));

	/* Sent at the pointer's place. */
	rdp_app_session_send_mouse(w->session, flags, x, y);
}

/* Releases every key the server holds. */
static void
session_release_held(
	struct rdp_session_window *w)
{
	uint16_t scan;
	uint16_t flags;

	/* Each key in the table is released, the last first. */
	while (w->held_count > 0U) {
		w->held_count--;
		scan = (uint16_t)(w->held[w->held_count] & 0xffffU);
		flags = (uint16_t)(w->held[w->held_count] >> 16);
		if (w->session != NULL)
			rdp_app_session_send_key(w->session, scan, (uint16_t)(flags | RDP_KBD_FLAG_RELEASE));
	}
}

/*
 * A present out of date is drawn again after one post of the window's own: with
 * no other input it would wait.  Out of date again, it waits for input, so that
 * it does not go round without end.
 */
static void
session_redraw_soon(
	struct rdp_session_window *w)
{
	w->dirty = 1;
	if (w->redraw_posted)
		return;

	/* A post that fails leaves the window to its next input. */
	w->redraw_posted = 1;
	(void)kl_window_post(w->window, SESSION_POST_REDRAW, NULL);
}

/* The session's clipboard: the server's text, or its wish for this side's. */
static void
session_clip(
	struct rdp_session_window *w)
{
	struct kl_drag_data item;
	char *text;
	size_t len;
	unsigned found;
	int32_t number;
	int error;

	/* What the session told. */
	found = rdp_app_session_clip_take(w->session, &text, &len);

	/*
	 * The server's text becomes this side's clipboard only while the window
	 * has the keyboard.  Without it the text is dropped: kept for later, it
	 * would take the place of what the user copied since.
	 */
	if ((found & RDP_APP_CLIP_TEXT) != 0U) {
		if (w->window != NULL && w->focused && len != 0U) {
			memset(&item, 0, sizeof(item));
			item.type = "text/plain";
			item.data = text;
			item.length = len;
			(void)kl_window_copy_items(w->window, &item, 1U, 0U);
		}

		/* The text is erased once copied or dropped. */
		OPENSSL_cleanse(text, len);
		free(text);
	}

	/* A read already under way answers this wish too. */
	if ((found & RDP_APP_CLIP_WANTED) == 0U || w->paste != 0)
		return;

	/* Reads this side's clipboard; its input brings the text. */
	error = ENOENT;
	if (w->window != NULL)
		error = kl_window_paste_start(w->window, KL_SELECTION_CLIPBOARD, "text/plain", RDP_CLIP_TEXT_MAX, &number);

	/* A read that cannot start is answered with no text. */
	if (error != 0) {
		rdp_app_session_clip_give(w->session, NULL, 0U);
		return;
	}

	/* The answer comes with the read's end. */
	w->paste = number;
}

/* The read ended: its text, or that there is none, goes to the server. */
static void
session_paste_done(
	struct rdp_session_window *w,
	const struct kl_window_event *event)
{
	const void *data;
	size_t length;
	int error;

	/* The bytes of the read, when it gave any. */
	data = NULL;
	length = 0U;
	error = (int)event->code;
	if (error == 0)
		error = kl_window_paste_data(w->window, w->paste, &data, &length);

	/* Nothing read, too long a text, or one that did not come is no text. */
	if (error == 0)
		rdp_app_session_clip_give(w->session, (const char *)data, length);
	else
		rdp_app_session_clip_give(w->session, NULL, 0U);

	/* The read is over. */
	session_paste_drop(w);
}

/* Lets the read of this side's clipboard go, when one is under way. */
static void
session_paste_drop(
	struct rdp_session_window *w)
{
	if (w->paste == 0)
		return;

	/* Ends the read. */
	kl_window_paste_end(w->window, w->paste);
	w->paste = 0;
}

/* The monotonic clock in microseconds, for the card's first half second. */
static uint64_t
session_now_us(void)
{
	struct timespec now;
	int failed;

	/* Without a clock no card counts as new. */
	failed = clock_gettime(CLOCK_MONOTONIC, &now);
	if (failed != 0)
		return 0U;

	/* Succeeded. */
	return (uint64_t)now.tv_sec * 1000000U + (uint64_t)now.tv_nsec / 1000U;
}
