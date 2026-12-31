/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Works one Remote Desktop connection window on the host: the window's own
 * source with the compositor's side, the cards and the session stood in for,
 * given keys as a user would give them, and what it sent to the server, drew
 * and asked of the compositor read back.
 *
 *   rdp-session-window-host-test
 */

#include "userland/desktop/rdp/session-window.c"

#include <assert.h>
#include <stdio.h>

#define SCREEN_WIDTH	1920U
#define SCREEN_HEIGHT	1080U

/* The colour the stand-in session draws the picture in. */
#define PICTURE_COLOUR	0xff123456U

#define KEY_A		30U
#define KEY_ALT		56U
#define KEY_RIGHT_ALT	100U
#define KEY_CTRL	29U
#define KEY_RIGHT_CTRL	97U
#define KEY_SHIFT	42U
#define KEY_HOME	102U
#define KEY_PAGE_UP	104U
#define KEY_END		107U
#define KEY_PAGE_DOWN	109U
#define KEY_DELETE	111U

/* One key sent to the server. */
struct sent_key {
	uint16_t scancode;
	uint16_t flags;
};

/* What the stand-ins saw, and what they answer. */
static struct {
	/* The window. */
	int fullscreen;			/* What the compositor last configured. */
	unsigned fullscreen_asked;	/* How many times the window asked for a change. */
	int fullscreen_wanted;		/* The last change asked. */
	uint32_t width;
	uint32_t height;
	unsigned closed;

	/* The menu. */
	int menu_error;
	unsigned menus;
	size_t menu_count;
	struct kl_menu_entry menu[4];
	uint32_t action;		/* The last action whose state was set. */
	unsigned action_state;
	unsigned action_states;

	/* The session. */
	int start_error;
	unsigned started;
	unsigned stopped;
	unsigned cancelled;
	unsigned resizes;
	uint32_t resize_width;
	uint32_t resize_height;
	int framed;			/* The server's picture has come. */
	struct sent_key keys[64];
	unsigned key_count;

	/* The pictures: what the next take says is new, and what was shown. */
	uint32_t present_mode;		/* The window's options.present. */
	uint32_t picture_width;
	uint32_t picture_height;
	int next_kind;			/* RDP_APP_FRAME_* of the next take that is not asked for all. */
	struct kl_rect next_part;
	int taken_whole;		/* The last take's whole argument. */
	unsigned takes;
	int present_error;		/* What the next present returns, once. */
	unsigned presents;		/* Picture presents (by parts). */
	unsigned present_count;		/* The parts of the last one. */
	struct kl_rect present_part;
	unsigned cards;			/* Whole presents of a card. */
	unsigned resizes_asked;		/* kl_window_present_resize calls. */
} seen;

static char window_storage;
static char session_storage;
static struct rdp_app app;
static struct rdp_session_window *current;
static int failures;

struct kl_ui *
kl_ui_create(void)
{
	static char ui_storage;

	return (struct kl_ui *)&ui_storage;
}

void
kl_ui_destroy(struct kl_ui *ui)
{
	(void)ui;
}

int
kl_ui_window_input(struct kl_ui *ui, const struct kl_window_event *event)
{
	(void)ui;
	(void)event;
	return 0;
}

void
kl_ui_window_text(struct kl_ui *ui, struct kl_window *window)
{
	(void)ui;
	(void)window;
}

int
kl_canvas_init(struct kl_canvas *canvas, uint32_t *pixels, size_t stride, int width, int height)
{
	(void)canvas;
	(void)pixels;
	(void)stride;
	(void)width;
	(void)height;
	return 0;
}

void
kl_canvas_release(struct kl_canvas *canvas)
{
	(void)canvas;
}

const struct kl_theme *
kl_theme_default(void)
{
	return NULL;
}

const char *
kl_tr(const char *english)
{
	return english;
}

struct kl_window *
kl_app_window_create(struct kl_app *kl, const struct kl_window_options *options)
{
	(void)kl;
	seen.present_mode = options->present;
	return (struct kl_window *)&window_storage;
}

void
kl_window_close(struct kl_window *window)
{
	(void)window;
	seen.closed++;
}

int
kl_window_present_resize(struct kl_window *window, uint32_t *width, uint32_t *height)
{
	(void)window;
	seen.resizes_asked++;
	*width = seen.width;
	*height = seen.height;
	return 0;
}

int
kl_window_present(struct kl_window *window, const uint32_t *pixels, size_t stride)
{
	(void)window;
	(void)pixels;
	(void)stride;
	seen.cards++;
	return 0;
}

int
kl_window_present_parts(struct kl_window *window, const uint32_t *pixels, size_t stride, const struct kl_rect *parts, unsigned count)
{
	int error;

	(void)window;
	(void)pixels;
	(void)stride;
	seen.presents++;
	seen.present_count = count;
	memset(&seen.present_part, 0, sizeof(seen.present_part));
	if (count != 0U)
		seen.present_part = parts[0];
	error = seen.present_error;
	seen.present_error = 0;
	return error;
}

void
kl_window_text_input(struct kl_window *window, int enabled)
{
	(void)window;
	(void)enabled;
}

void
kl_window_set_fullscreen(struct kl_window *window, int fullscreen)
{
	(void)window;
	seen.fullscreen_asked++;
	seen.fullscreen_wanted = fullscreen;
}

int
kl_window_fullscreen(const struct kl_window *window)
{
	(void)window;
	return seen.fullscreen;
}

int
kl_window_set_menu(struct kl_window *window, const struct kl_menu_entry *entries, size_t count)
{
	(void)window;
	seen.menus++;
	if (seen.menu_error != 0)
		return seen.menu_error;
	assert(count <= sizeof(seen.menu) / sizeof(seen.menu[0]));
	seen.menu_count = count;
	memcpy(seen.menu, entries, count * sizeof(entries[0]));
	return 0;
}

int
kl_window_set_action_state(struct kl_window *window, uint32_t action, unsigned state)
{
	(void)window;
	seen.action = action;
	seen.action_state = state;
	seen.action_states++;
	return 0;
}

void
session_view_show(struct session_view *view, struct kl_ui *ui, enum session_card card, uint64_t now_us)
{
	(void)ui;
	view->card = card;
	view->shown_us = now_us;
}

enum session_action
session_view_draw(struct session_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height, uint64_t now_us)
{
	(void)view;
	(void)ui;
	(void)style;
	(void)width;
	(void)height;
	(void)now_us;
	return SESSION_ACTION_NONE;
}

enum session_action
session_view_key(const struct session_view *view, uint32_t key, int repeated, uint64_t now_us)
{
	(void)view;
	(void)key;
	(void)repeated;
	(void)now_us;
	return SESSION_ACTION_NONE;
}

int
session_view_holds(const struct session_view *view, uint32_t key, int repeated, uint64_t now_us)
{
	(void)view;
	(void)key;
	(void)repeated;
	(void)now_us;
	return 0;
}

void
session_view_wipe(struct session_view *view)
{
	(void)view;
}

int
rdp_app_session_start(struct kl_app *kl, struct kl_window *window, const struct rdp_app_target *target, struct rdp_app_session **out)
{
	(void)kl;
	(void)window;
	(void)target;
	if (seen.start_error != 0)
		return seen.start_error;
	seen.started++;
	*out = (struct rdp_app_session *)&session_storage;
	return 0;
}

void
rdp_app_session_stop(struct rdp_app_session *session)
{
	(void)session;
	seen.stopped++;
}

void
rdp_app_session_cancel(struct rdp_app_session *session)
{
	(void)session;
	seen.cancelled++;
}

int
rdp_app_session_end(struct rdp_app_session *session, struct rdp_app_end *end)
{
	(void)session;
	memset(end, 0, sizeof(*end));
	return 0;
}

int
rdp_app_session_connected(struct rdp_app_session *session)
{
	(void)session;
	return 0;
}

void
rdp_app_session_send_key(struct rdp_app_session *session, uint16_t scancode, uint16_t flags)
{
	(void)session;
	assert(seen.key_count < sizeof(seen.keys) / sizeof(seen.keys[0]));
	seen.keys[seen.key_count].scancode = scancode;
	seen.keys[seen.key_count].flags = flags;
	seen.key_count++;
}

void
rdp_app_session_send_mouse(struct rdp_app_session *session, uint16_t flags, uint16_t x, uint16_t y)
{
	(void)session;
	(void)flags;
	(void)x;
	(void)y;
}

void
rdp_app_session_request_resize(struct rdp_app_session *session, uint32_t width, uint32_t height)
{
	(void)session;
	seen.resizes++;
	seen.resize_width = width;
	seen.resize_height = height;
}

int
rdp_app_session_take_frame(struct rdp_app_session *session, uint32_t *pixels, uint32_t width, uint32_t height, int whole, struct kl_rect *part)
{
	int kind;
	int x;
	int y;

	(void)session;
	seen.takes++;
	seen.taken_whole = whole;
	kind = seen.next_kind;
	seen.next_kind = RDP_APP_FRAME_NONE;
	if (whole)
		kind = RDP_APP_FRAME_WHOLE;
	if (kind == RDP_APP_FRAME_NONE)
		return kind;
	if (kind == RDP_APP_FRAME_WHOLE) {
		part->x = 0;
		part->y = 0;
		part->width = (int)(seen.picture_width < width ? seen.picture_width : width);
		part->height = (int)(seen.picture_height < height ? seen.picture_height : height);
	} else {
		*part = seen.next_part;
	}
	for (y = part->y; y < part->y + part->height; y++) {
		for (x = part->x; x < part->x + part->width; x++)
			pixels[(size_t)y * width + (size_t)x] = PICTURE_COLOUR;
	}
	return kind;
}

int
rdp_app_session_frame_size(struct rdp_app_session *session, uint32_t *width, uint32_t *height)
{
	(void)session;
	(void)width;
	(void)height;
	return seen.framed;
}

int
rdp_store_known_load(const char *folder, const char *host, uint16_t port, char *fingerprint, size_t size)
{
	(void)folder;
	(void)host;
	(void)port;
	(void)size;
	fingerprint[0] = '\0';
	return 0;
}

int
rdp_store_known_save(const char *folder, const char *host, uint16_t port, const char *fingerprint)
{
	(void)folder;
	(void)host;
	(void)port;
	(void)fingerprint;
	return 0;
}

void
OPENSSL_cleanse(void *memory, size_t length)
{
	memset(memory, 0, length);
}

/* Records a check that did not hold. */
static void
check(int ok, const char *what)
{
	if (ok)
		return;
	printf("FAIL: %s\n", what);
	failures++;
}

/* Opens a window for a computer, with a password or without (the sign-in card). */
static void
window_open(const char *password)
{
	struct rdp_host_entry target;
	int error;

	memset(&target, 0, sizeof(target));
	(void)snprintf(target.name, sizeof(target.name), "desk");
	(void)snprintf(target.host_name, sizeof(target.host_name), "desk.example");
	(void)snprintf(target.password, sizeof(target.password), "%s", password);
	target.port = 3389U;
	target.width = 1280U;
	target.height = 720U;
	error = rdp_session_window_open(&app, &target);
	assert(error == 0);
	current = rdp_session_window_of(&app, (struct kl_window *)&window_storage);
	assert(current != NULL);
}

/* Frees the window's record. */
static void
window_free(void)
{
	session_free(current);
	current = NULL;
}

/* Starts again with nothing seen and no window. */
static void
reset(void)
{
	memset(&seen, 0, sizeof(seen));
	seen.width = 1280U;
	seen.height = 720U;
	seen.picture_width = 640U;
	seen.picture_height = 480U;
}

/* The server's first frame arrives. */
static void
picture_come(void)
{
	seen.framed = 1;
	rdp_session_window_post(&app, RDP_APP_POST_FRAME, &session_storage);
}

/* Gives the window one input. */
static void
input(unsigned kind, uint32_t code, int pressed, int repeated)
{
	struct kl_window_event event;

	memset(&event, 0, sizeof(event));
	event.kind = kind;
	event.code = code;
	event.pressed = pressed;
	event.repeated = repeated;
	rdp_session_window_event(current, &event);
}

/* Presses a key. */
static void
down(uint32_t key)
{
	input(KL_WINDOW_KEY, key, 1, 0);
}

/* A held key repeats. */
static void
repeat(uint32_t key)
{
	input(KL_WINDOW_KEY, key, 1, 1);
}

/* Releases a key. */
static void
up(uint32_t key)
{
	input(KL_WINDOW_KEY, key, 0, 0);
}

/* Compares what was sent with a list of count keys, and forgets it. */
static void
check_sent(const struct sent_key *want, unsigned count, const char *what)
{
	unsigned index;
	int same;

	same = 1;
	if (seen.key_count != count)
		same = 0;
	for (index = 0U; same && index < count; index++) {
		if (seen.keys[index].scancode != want[index].scancode || seen.keys[index].flags != want[index].flags)
			same = 0;
	}
	if (!same) {
		printf("FAIL: %s: sent", what);
		for (index = 0U; index < seen.key_count; index++)
			printf(" %02x/%x", seen.keys[index].scancode, seen.keys[index].flags);
		printf("\n");
		failures++;
	}
	seen.key_count = 0U;
}

/* The keys as they are sent without any replacement. */
static void
test_keys(void)
{
	static const struct sent_key plain[] = { { 0x1EU, 0U }, { 0x1EU, 1U } };
	static const struct sent_key held[] = { { 0x1DU, 0U }, { 0x1EU, 0U } };
	static const struct sent_key released[] = { { 0x1EU, 1U }, { 0x1DU, 1U } };
	static const struct sent_key repeated[] = { { 0x1EU, 0U }, { 0x1EU, 0U }, { 0x1EU, 1U } };

	reset();
	window_open("secret");
	check(seen.started == 1U, "a window with a password connects");

	/* A card takes no key to the server. */
	down(KEY_A);
	up(KEY_A);
	check_sent(NULL, 0U, "a card sends nothing");

	picture_come();
	down(KEY_A);
	up(KEY_A);
	check_sent(plain, 2U, "a key goes and comes back");

	/* A held key's repeats go as presses. */
	down(KEY_A);
	repeat(KEY_A);
	up(KEY_A);
	check_sent(repeated, 3U, "a repeat is sent again");

	/* A key never sent is not released. */
	up(KEY_A);
	check_sent(NULL, 0U, "a release without a press is not sent");

	/* Losing the keyboard releases what is held. */
	down(KEY_CTRL);
	down(KEY_A);
	check_sent(held, 2U, "keys held");
	input(KL_WINDOW_FOCUS, 0U, 0, 0);
	check_sent(released, 2U, "focus lost releases them");
	window_free();
}

/* Gives the window the menu's Full Screen choice (F11 comes so too). */
static void
choose_fullscreen(void)
{
	input(KL_WINDOW_ACTION, SESSION_MENU_ACTION_FULLSCREEN, 0, 0);
}

/* The compositor configures the window at a size, full screen or not. */
static void
configure(int fullscreen, uint32_t width, uint32_t height)
{
	seen.fullscreen = fullscreen;
	seen.width = width;
	seen.height = height;
	input(KL_WINDOW_RESIZE, 0U, 0, 0);
}

/* The window's menu: View with Full Screen, sent once, and again with the language. */
static void
test_menu(void)
{
	reset();
	window_open("secret");
	check(seen.menus == 1U, "a window gets its menu once");
	check(seen.menu_count == 2U, "two entries");
	check(seen.menu[0].parent == KL_MENU_ROOT && seen.menu[0].type == KL_MENU_ITEM_SUBMENU, "a submenu");
	check(strcmp(seen.menu[0].label, "View") == 0, "View");
	check(seen.menu[1].parent == seen.menu[0].id && seen.menu[1].type == KL_MENU_ITEM_CHECKBOX, "a checkbox in it");
	check(strcmp(seen.menu[1].label, "Full Screen") == 0, "Full Screen");
	check(seen.menu[1].role == KL_MENU_ROLE_FULLSCREEN, "its role");
	check(seen.menu[1].keysym == 0xffc8U && seen.menu[1].modifiers == 0U, "F11");
	check(seen.action_states == 1U && seen.action_state == 0U, "unchecked at first");
	rdp_session_windows_mark(&app);
	check(seen.menus == 2U && seen.action_states == 2U, "sent again when the words change");
	window_free();

	/* Without the System Menu the window opens as before. */
	reset();
	seen.menu_error = ENOTSUP;
	window_open("secret");
	check(current != NULL && seen.started == 1U, "a window without a menu connects");
	configure(0, 1000U, 700U);
	check(seen.action_states == 0U, "no state without a menu");
	rdp_session_windows_mark(&app);
	check(seen.action_states == 0U, "still no state");
	window_free();
}

/* Full Screen by the menu: the request, the check mark, the server told the new size. */
static void
test_fullscreen(void)
{
	reset();
	window_open("secret");
	picture_come();

	choose_fullscreen();
	check(seen.fullscreen_asked == 1U && seen.fullscreen_wanted == 1, "asks for full screen");
	configure(1, SCREEN_WIDTH, SCREEN_HEIGHT);
	check(seen.action == SESSION_MENU_ACTION_FULLSCREEN && seen.action_state == KL_ACTION_CHECKED, "checked");
	check(seen.resizes == 1U && seen.resize_width == SCREEN_WIDTH && seen.resize_height == SCREEN_HEIGHT, "the server is asked for the screen's size once");

	choose_fullscreen();
	check(seen.fullscreen_asked == 2U && seen.fullscreen_wanted == 0, "asks for a window again");
	configure(0, 1280U, 720U);
	check(seen.action_state == 0U, "unchecked");

	/* The compositor takes the window out of full screen itself. */
	choose_fullscreen();
	configure(1, SCREEN_WIDTH, SCREEN_HEIGHT);
	configure(0, 1280U, 720U);
	check(seen.action_state == 0U, "unchecked after the compositor's leaving");
	choose_fullscreen();
	check(seen.fullscreen_wanted == 1, "and full screen is asked again");
	window_free();
}

/* Leaving full screen never waits for the server: on a card, while connecting, and when it went silent. */
static void
test_leave(void)
{
	/* The password card: there is no session at all. */
	reset();
	window_open("");
	check(seen.started == 0U, "the card connects nothing");
	seen.fullscreen = 1;
	choose_fullscreen();
	check(seen.fullscreen_asked == 1U && seen.fullscreen_wanted == 0, "leaves from the card");
	check(seen.stopped == 0U && seen.cancelled == 0U, "without a session to stop");
	window_free();

	/* Connecting, with nothing arriving. */
	reset();
	window_open("secret");
	seen.fullscreen = 1;
	choose_fullscreen();
	check(seen.fullscreen_asked == 1U && seen.fullscreen_wanted == 0, "leaves while connecting");
	check(seen.stopped == 0U && seen.cancelled == 0U, "the session is left running");
	window_free();

	/* The picture came and then the server went silent. */
	reset();
	window_open("secret");
	picture_come();
	seen.fullscreen = 1;
	choose_fullscreen();
	check(seen.fullscreen_asked == 1U && seen.fullscreen_wanted == 0, "leaves a silent server");
	check(seen.stopped == 0U && seen.cancelled == 0U, "the session is left as it is");
	check_sent(NULL, 0U, "no key is sent for the menu");
	window_free();
}

/* Opens a window that shows the server's picture, with no key sent yet. */
static void
window_picture(void)
{
	reset();
	window_open("secret");
	picture_come();
}

/* The keys the desktop keeps for itself go as other keys, in a window and in full screen alike. */
static void
test_replaced(void)
{
	static const struct sent_key alt_tab[] = { { 0x38U, 0U }, { 0x0fU, 0U }, { 0x0fU, 1U }, { 0x38U, 1U } };
	static const struct sent_key twice[] = { { 0x38U, 0U }, { 0x0fU, 0U }, { 0x0fU, 1U }, { 0x0fU, 0U }, { 0x0fU, 1U }, { 0x38U, 1U } };
	static const struct sent_key back_tab[] = { { 0x38U, 0U }, { 0x2aU, 0U }, { 0x0fU, 0U }, { 0x0fU, 1U }, { 0x2aU, 1U },
		{ 0x2aU, 0U }, { 0x0fU, 0U }, { 0x0fU, 1U }, { 0x2aU, 1U }, { 0x38U, 1U } };
	static const struct sent_key windows_key[] = { { 0x38U, 0U }, { 0x1dU, 0U }, { 0x38U, 1U }, { 0x1dU, 1U }, { 0x5bU, 2U }, { 0x5bU, 3U } };
	static const struct sent_key space[] = { { 0x38U, 0U }, { 0x39U, 0U }, { 0x39U, 1U }, { 0x38U, 1U } };
	static const struct sent_key del[] = { { 0x1dU, 0U }, { 0x38U, 0U }, { 0x53U, 2U }, { 0x53U, 3U } };
	static const struct sent_key released[] = { { 0x38U, 1U }, { 0x1dU, 1U } };
	static const struct sent_key right_del[] = { { 0x1dU, 2U }, { 0x38U, 0U }, { 0x53U, 2U }, { 0x53U, 3U } };
	static const struct sent_key right_released[] = { { 0x38U, 1U }, { 0x1dU, 3U } };
	static const struct sent_key altgr[] = { { 0x38U, 2U }, { 0x47U, 2U }, { 0x47U, 3U }, { 0x38U, 3U } };
	static const struct sent_key alt_shift_home[] = { { 0x2aU, 0U }, { 0x38U, 0U }, { 0x47U, 2U }, { 0x47U, 3U }, { 0x38U, 1U }, { 0x2aU, 1U } };
	static const struct sent_key home[] = { { 0x47U, 2U }, { 0x47U, 2U }, { 0x47U, 3U } };

	/* Alt+PageUp is Alt+Tab, and again while the key is held. */
	window_picture();
	down(KEY_ALT);
	down(KEY_PAGE_UP);
	up(KEY_PAGE_UP);
	up(KEY_ALT);
	check_sent(alt_tab, 4U, "Alt+PageUp");
	down(KEY_ALT);
	down(KEY_PAGE_UP);
	repeat(KEY_PAGE_UP);
	up(KEY_PAGE_UP);
	up(KEY_ALT);
	check_sent(twice, 6U, "Alt+PageUp held");

	/* Alt+PageDown is Alt+Shift+Tab, and again while the key is held. */
	down(KEY_ALT);
	down(KEY_PAGE_DOWN);
	repeat(KEY_PAGE_DOWN);
	up(KEY_PAGE_DOWN);
	up(KEY_ALT);
	check_sent(back_tab, 10U, "Alt+PageDown held");

	/* Alt+Home is the Windows key, once however long it is held; Alt's release is not sent again. */
	down(KEY_ALT);
	down(KEY_HOME);
	repeat(KEY_HOME);
	repeat(KEY_HOME);
	up(KEY_HOME);
	up(KEY_ALT);
	check_sent(windows_key, 6U, "Alt+Home");

	/* Alt+Delete is Alt+Space, once. */
	down(KEY_ALT);
	down(KEY_DELETE);
	repeat(KEY_DELETE);
	up(KEY_DELETE);
	up(KEY_ALT);
	check_sent(space, 4U, "Alt+Delete");

	/* Ctrl+Alt+End is Ctrl+Alt+Del, with either Ctrl; only the keys held are released after. */
	down(KEY_CTRL);
	down(KEY_ALT);
	down(KEY_END);
	repeat(KEY_END);
	check_sent(del, 4U, "Ctrl+Alt+End");
	input(KL_WINDOW_FOCUS, 0U, 0, 0);
	check_sent(released, 2U, "focus lost after Ctrl+Alt+End");
	down(KEY_RIGHT_CTRL);
	down(KEY_ALT);
	down(KEY_END);
	up(KEY_END);
	check_sent(right_del, 4U, "Ctrl+Alt+End with the right Ctrl");
	input(KL_WINDOW_FOCUS, 0U, 0, 0);
	check_sent(right_released, 2U, "focus lost releases the right Ctrl");

	/* The right Alt is AltGr and replaces nothing; neither does Alt with Shift before Home. */
	down(KEY_RIGHT_ALT);
	down(KEY_HOME);
	up(KEY_HOME);
	up(KEY_RIGHT_ALT);
	check_sent(altgr, 4U, "AltGr+Home");
	down(KEY_SHIFT);
	down(KEY_ALT);
	down(KEY_HOME);
	up(KEY_HOME);
	up(KEY_ALT);
	up(KEY_SHIFT);
	check_sent(alt_shift_home, 6U, "Alt+Shift+Home");

	/* After a replaced Home, a Home on its own repeats as any key. */
	down(KEY_ALT);
	down(KEY_HOME);
	up(KEY_HOME);
	up(KEY_ALT);
	seen.key_count = 0U;
	down(KEY_HOME);
	repeat(KEY_HOME);
	up(KEY_HOME);
	check_sent(home, 3U, "Home after Alt+Home");

	/* Full screen changes nothing of it. */
	configure(1, SCREEN_WIDTH, SCREEN_HEIGHT);
	down(KEY_ALT);
	down(KEY_PAGE_UP);
	up(KEY_PAGE_UP);
	up(KEY_ALT);
	check_sent(alt_tab, 4U, "Alt+PageUp in full screen");
	window_free();

	/* A card sends nothing of it. */
	reset();
	window_open("secret");
	down(KEY_ALT);
	down(KEY_HOME);
	up(KEY_HOME);
	up(KEY_ALT);
	check_sent(NULL, 0U, "a card sends no replacement");
	window_free();
}

/* The server has a new picture, of which this rectangle changed. */
static void
change(int x, int y, int width, int height)
{
	seen.next_kind = RDP_APP_FRAME_PART;
	seen.next_part.x = x;
	seen.next_part.y = y;
	seen.next_part.width = width;
	seen.next_part.height = height;
	rdp_session_window_post(&app, RDP_APP_POST_FRAME, &session_storage);
}

/* The pixel the window keeps at a place. */
static uint32_t
pixel(uint32_t x, uint32_t y)
{
	return current->pixels[(size_t)y * current->width + x];
}

/* The last present was of this one rectangle. */
static void
check_part(int x, int y, int width, int height, const char *what)
{
	check(seen.present_count == 1U && seen.present_part.x == x && seen.present_part.y == y &&
	      seen.present_part.width == width && seen.present_part.height == height, what);
}

/* A window of the desktop's GPU shows what changed, and all of it when its pixels are new. */
static void
test_picture(void)
{
	reset();
	window_open("secret");
	check(seen.present_mode == KL_PRESENT_VULKAN, "the window asks for the GPU");
	rdp_session_windows_draw(&app);
	check(seen.cards == 1U && seen.presents == 0U, "the card is shown whole");

	/* The first picture after the card: all of the window, the ground to the right and below. */
	picture_come();
	rdp_session_windows_draw(&app);
	check(seen.presents == 1U && seen.present_count == 0U, "all of the window after the card");
	check(seen.taken_whole == 1, "all of the picture is taken");
	check(pixel(0U, 0U) == PICTURE_COLOUR && pixel(639U, 479U) == PICTURE_COLOUR, "the picture");
	check(pixel(640U, 0U) == SESSION_GROUND && pixel(1279U, 479U) == SESSION_GROUND, "the ground to the right");
	check(pixel(0U, 480U) == SESSION_GROUND && pixel(1279U, 719U) == SESSION_GROUND, "the ground below");

	/* A rectangle changes: that rectangle alone. */
	change(10, 20, 8, 16);
	rdp_session_windows_draw(&app);
	check(seen.presents == 2U && seen.taken_whole == 0, "a change is shown");
	check_part(10, 20, 8, 16, "by its rectangle");

	/* A post with nothing new in the window shows nothing. */
	seen.next_kind = RDP_APP_FRAME_NONE;
	rdp_session_window_post(&app, RDP_APP_POST_FRAME, &session_storage);
	rdp_session_windows_draw(&app);
	check(seen.presents == 2U, "nothing new is not shown");

	/* A larger server screen: all of the window, the ground around it. */
	seen.picture_width = 800U;
	seen.picture_height = 600U;
	seen.next_kind = RDP_APP_FRAME_WHOLE;
	rdp_session_window_post(&app, RDP_APP_POST_FRAME, &session_storage);
	rdp_session_windows_draw(&app);
	check(seen.presents == 3U && seen.present_count == 0U, "all of a new size");
	check(pixel(799U, 599U) == PICTURE_COLOUR && pixel(800U, 0U) == SESSION_GROUND &&
	      pixel(0U, 600U) == SESSION_GROUND, "the ground around the new size");

	/* The window's own new size: all of it. */
	configure(0, 1000U, 700U);
	rdp_session_windows_draw(&app);
	check(seen.presents == 4U && seen.present_count == 0U && seen.taken_whole == 1, "all after a resize");

	/* The theme: all of it. */
	rdp_session_windows_mark(&app);
	rdp_session_windows_draw(&app);
	check(seen.presents == 5U && seen.present_count == 0U && seen.taken_whole == 1, "all after the theme");
	window_free();
}

/* A frame that was not shown is not lost. */
static void
test_present_failures(void)
{
	unsigned resizes;

	reset();
	window_open("secret");
	picture_come();
	rdp_session_windows_draw(&app);
	check(seen.presents == 1U, "the first picture");

	/* The compositor holds every buffer: kept, and not drawn again before its events. */
	seen.present_error = EBUSY;
	change(10, 20, 8, 16);
	rdp_session_windows_draw(&app);
	check(seen.presents == 2U && current->dirty == 1, "busy, one try");

	/* Another change before the next try: the rectangle around both. */
	change(100, 200, 16, 8);
	rdp_session_windows_draw(&app);
	check(seen.presents == 3U, "tried again");
	check_part(10, 20, 106, 188, "with both changes");

	/* Nothing new after a busy present: the kept rectangle still goes. */
	seen.present_error = EBUSY;
	change(1, 2, 3, 4);
	rdp_session_windows_draw(&app);
	seen.next_kind = RDP_APP_FRAME_NONE;
	current->dirty = 1;
	rdp_session_windows_draw(&app);
	check(seen.presents == 5U, "tried again with nothing new");
	check_part(1, 2, 3, 4, "with the kept rectangle");

	/* A whole frame that was busy stays whole. */
	seen.present_error = EBUSY;
	seen.next_kind = RDP_APP_FRAME_WHOLE;
	rdp_session_window_post(&app, RDP_APP_POST_FRAME, &session_storage);
	rdp_session_windows_draw(&app);
	change(10, 20, 8, 16);
	rdp_session_windows_draw(&app);
	check(seen.presents == 7U && seen.present_count == 0U && seen.taken_whole == 1, "a busy whole frame stays whole");

	/* A swapchain out of date: the size is taken again and all of it drawn. */
	resizes = seen.resizes_asked;
	seen.present_error = EAGAIN;
	change(10, 20, 8, 16);
	rdp_session_windows_draw(&app);
	check(seen.presents == 8U && seen.resizes_asked == resizes + 1U && current->dirty == 1, "out of date resizes");
	rdp_session_windows_draw(&app);
	check(seen.presents == 9U && seen.present_count == 0U && seen.taken_whole == 1, "and draws all of it");

	/* Another error draws all of it at the next post, without trying at once. */
	seen.present_error = EIO;
	change(10, 20, 8, 16);
	rdp_session_windows_draw(&app);
	check(seen.presents == 10U && current->dirty == 0, "an error is not tried at once");
	change(10, 20, 8, 16);
	rdp_session_windows_draw(&app);
	check(seen.presents == 11U && seen.present_count == 0U, "all of it at the next post");
	window_free();
}

int
main(void)
{
	test_keys();
	test_menu();
	test_fullscreen();
	test_leave();
	test_replaced();
	test_picture();
	test_present_failures();

	if (failures != 0) {
		printf("rdp-session-window: FAIL (%d)\n", failures);
		return 1;
	}
	printf("rdp-session-window: PASS\n");
	return 0;
}
