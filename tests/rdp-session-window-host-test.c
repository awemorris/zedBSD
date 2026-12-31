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
 * and asked of the compositor read back.  The clipboard is stood in for too:
 * what is offered, what is taken into it and what is read from it for the
 * server.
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

/* The number the stand-in gives the first read of the clipboard. */
#define PASTE_NUMBER	7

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
	int present_stuck;		/* Every present is out of date. */
	unsigned redraws;		/* The window's own posts to be drawn again. */
	uint32_t post_code;		/* The last one's code. */
	int ends;			/* rdp_app_session_end says the session is over. */

	/* The clipboard. */
	int own;			/* The clipboard holds the window's own text. */
	int can_paste;			/* It holds a text at all. */
	unsigned offers;		/* What was told the session. */
	int offered;
	char board[64];			/* The stand-in clipboard. */
	size_t board_length;
	unsigned copies;
	unsigned found;			/* What the next take answers with. */
	const char *server_text;
	unsigned gives;
	int given_none;
	char given[64];
	size_t given_length;
	int paste_error;		/* What a paste start returns. */
	unsigned paste_starts;
	unsigned paste_ends;
	unsigned paste_selection;
	char paste_type[32];
	size_t paste_limit;
	const char *local_text;		/* What a read that ended brings. */
} seen;

/* The stand-in window and session: only their addresses are used. */
static char window_storage;
static char session_storage;

/* The app the windows belong to, the window under test and the checks that failed. */
static struct rdp_app app;
static struct rdp_session_window *current;
static int failures;

static void check(int ok, const char *what);
static void window_open(const char *password);
static void window_free(void);
static void reset(void);
static void picture_come(void);
static void input(unsigned kind, uint32_t code, int pressed, int repeated);
static void down(uint32_t key);
static void repeat(uint32_t key);
static void up(uint32_t key);
static void check_sent(const struct sent_key *want, unsigned count, const char *what);
static void test_keys(void);
static void choose_fullscreen(void);
static void configure(int fullscreen, uint32_t width, uint32_t height);
static void test_menu(void);
static void test_fullscreen(void);
static void test_leave(void);
static void window_picture(void);
static void test_replaced(void);
static void change(int x, int y, int width, int height);
static uint32_t pixel(uint32_t x, uint32_t y);
static void check_part(int x, int y, int width, int height, const char *what);
static void test_picture(void);
static void test_present_failures(void);
static void redraw(void);
static void test_redraw(void);
static void selection(int has_text);
static void pasted(int32_t number, int code);
static void clip_come(unsigned found, const char *text);
static void focus(int has);
static void test_clip_offers(void);
static void test_clip_focus(void);
static void test_clip_paste(void);
static void test_clip_leave(void);

/*
 * Stands in for the widgets: one object that nothing is done with.
 */
struct kl_ui *
kl_ui_create(
	void)
{
	static char ui_storage;

	/* The address stands for the object. */
	return (struct kl_ui *)&ui_storage;
}

/*
 * Stands in: the stand-in widgets hold nothing to free.
 */
void
kl_ui_destroy(
	struct kl_ui *ui)
{
	(void)ui;
}

/*
 * Stands in: the widgets take no input.
 */
int
kl_ui_window_input(
	struct kl_ui *ui,
	const struct kl_window_event *event)
{
	(void)ui;
	(void)event;
	return 0;
}

/*
 * Stands in: no text input is under way.
 */
void
kl_ui_window_text(
	struct kl_ui *ui,
	struct kl_window *window)
{
	(void)ui;
	(void)window;
}

/*
 * Stands in: the stand-in cards draw nothing.
 */
int
kl_canvas_init(
	struct kl_canvas *canvas,
	uint32_t *pixels,
	size_t stride,
	int width,
	int height)
{
	(void)canvas;
	(void)pixels;
	(void)stride;
	(void)width;
	(void)height;
	return 0;
}

/*
 * Stands in: the stand-in canvas holds nothing.
 */
void
kl_canvas_release(
	struct kl_canvas *canvas)
{
	(void)canvas;
}

/*
 * Stands in: no theme is read.
 */
const struct kl_theme *
kl_theme_default(
	void)
{
	return NULL;
}

/*
 * Stands in: the words stay in English.
 */
const char *
kl_tr(
	const char *english)
{
	return english;
}

/*
 * Stands in for a new window and records how it asks to be presented.
 */
struct kl_window *
kl_app_window_create(
	struct kl_app *kl,
	const struct kl_window_options *options)
{
	(void)kl;
	seen.present_mode = options->present;
	return (struct kl_window *)&window_storage;
}

/*
 * Counts the windows closed.
 */
void
kl_window_close(
	struct kl_window *window)
{
	(void)window;
	seen.closed++;
}

/*
 * Answers with the size the stand-in compositor configured.
 */
int
kl_window_present_resize(
	struct kl_window *window,
	uint32_t *width,
	uint32_t *height)
{
	(void)window;
	seen.resizes_asked++;
	*width = seen.width;
	*height = seen.height;
	return 0;
}

/*
 * Counts a whole present of a card.
 */
int
kl_window_present(
	struct kl_window *window,
	const uint32_t *pixels,
	size_t stride)
{
	(void)window;
	(void)pixels;
	(void)stride;
	seen.cards++;
	if (seen.present_stuck)
		return EAGAIN;

	/* Otherwise it is shown. */
	return 0;
}

/*
 * Records a present of the picture by its parts.
 */
int
kl_window_present_parts(
	struct kl_window *window,
	const uint32_t *pixels,
	size_t stride,
	const struct kl_rect *parts,
	unsigned count)
{
	int error;

	/* Record the present and its first part. */
	(void)window;
	(void)pixels;
	(void)stride;
	seen.presents++;
	seen.present_count = count;
	memset(&seen.present_part, 0, sizeof(seen.present_part));
	if (count != 0U)
		seen.present_part = parts[0];

	/* Fail once as the test asked, or for as long as it is stuck. */
	error = seen.present_error;
	seen.present_error = 0;
	if (seen.present_stuck)
		error = EAGAIN;

	/* The error asked for, if any. */
	return error;
}

/*
 * Stands in: text input is not looked at.
 */
void
kl_window_text_input(
	struct kl_window *window,
	int enabled)
{
	(void)window;
	(void)enabled;
}

/*
 * Records a change of full screen asked of the compositor.
 */
void
kl_window_set_fullscreen(
	struct kl_window *window,
	int fullscreen)
{
	(void)window;
	seen.fullscreen_asked++;
	seen.fullscreen_wanted = fullscreen;
}

/*
 * Answers what the compositor last configured.
 */
int
kl_window_fullscreen(
	const struct kl_window *window)
{
	(void)window;
	return seen.fullscreen;
}

/*
 * Keeps the menu the window gave.
 */
int
kl_window_set_menu(
	struct kl_window *window,
	const struct kl_menu_entry *entries,
	size_t count)
{
	(void)window;
	seen.menus++;
	if (seen.menu_error != 0)
		return seen.menu_error;

	/* Keep the entries as given. */
	assert(count <= sizeof(seen.menu) / sizeof(seen.menu[0]));
	seen.menu_count = count;
	memcpy(seen.menu, entries, count * sizeof(entries[0]));
	return 0;
}

/*
 * Records an action's new state.
 */
int
kl_window_set_action_state(
	struct kl_window *window,
	uint32_t action,
	unsigned state)
{
	(void)window;
	seen.action = action;
	seen.action_state = state;
	seen.action_states++;
	return 0;
}

/*
 * Records the card shown and when.
 */
void
session_view_show(
	struct session_view *view,
	struct kl_ui *ui,
	enum session_card card,
	uint64_t now_us)
{
	(void)ui;
	view->card = card;
	view->shown_us = now_us;
}

/*
 * Stands in: the cards draw nothing and nothing is clicked.
 */
enum session_action
session_view_draw(
	struct session_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height,
	uint64_t now_us)
{
	(void)view;
	(void)ui;
	(void)style;
	(void)width;
	(void)height;
	(void)now_us;
	return SESSION_ACTION_NONE;
}

/*
 * Stands in: no key works a card.
 */
enum session_action
session_view_key(
	const struct session_view *view,
	uint32_t key,
	int repeated,
	uint64_t now_us)
{
	(void)view;
	(void)key;
	(void)repeated;
	(void)now_us;
	return SESSION_ACTION_NONE;
}

/*
 * Stands in: no key is held back by a card.
 */
int
session_view_holds(
	const struct session_view *view,
	uint32_t key,
	int repeated,
	uint64_t now_us)
{
	(void)view;
	(void)key;
	(void)repeated;
	(void)now_us;
	return 0;
}

/*
 * Stands in: the stand-in card holds no password.
 */
void
session_view_wipe(
	struct session_view *view)
{
	(void)view;
}

/*
 * Stands in for a new session, or fails as the test asks.
 */
int
rdp_app_session_start(
	struct kl_app *kl,
	struct kl_window *window,
	const struct rdp_app_target *target,
	struct rdp_app_session **out)
{
	(void)kl;
	(void)window;
	(void)target;
	if (seen.start_error != 0)
		return seen.start_error;

	/* A new session. */
	seen.started++;
	*out = (struct rdp_app_session *)&session_storage;
	return 0;
}

/*
 * Counts the sessions stopped.
 */
void
rdp_app_session_stop(
	struct rdp_app_session *session)
{
	(void)session;
	seen.stopped++;
}

/*
 * Counts the sessions cancelled.
 */
void
rdp_app_session_cancel(
	struct rdp_app_session *session)
{
	(void)session;
	seen.cancelled++;
}

/*
 * Answers whether the test has ended the session.
 */
int
rdp_app_session_end(
	struct rdp_app_session *session,
	struct rdp_app_end *end)
{
	(void)session;
	memset(end, 0, sizeof(*end));
	return seen.ends;
}

/*
 * Stands in: the connection is not reported.
 */
int
rdp_app_session_connected(
	struct rdp_app_session *session)
{
	(void)session;
	return 0;
}

/*
 * Records a key sent to the server.
 */
void
rdp_app_session_send_key(
	struct rdp_app_session *session,
	uint16_t scancode,
	uint16_t flags)
{
	(void)session;
	assert(seen.key_count < sizeof(seen.keys) / sizeof(seen.keys[0]));
	seen.keys[seen.key_count].scancode = scancode;
	seen.keys[seen.key_count].flags = flags;
	seen.key_count++;
}

/*
 * Stands in: the pointer is not looked at.
 */
void
rdp_app_session_send_mouse(
	struct rdp_app_session *session,
	uint16_t flags,
	uint16_t x,
	uint16_t y)
{
	(void)session;
	(void)flags;
	(void)x;
	(void)y;
}

/*
 * Records a new size asked of the server.
 */
void
rdp_app_session_request_resize(
	struct rdp_app_session *session,
	uint32_t width,
	uint32_t height)
{
	(void)session;
	seen.resizes++;
	seen.resize_width = width;
	seen.resize_height = height;
}

/*
 * Draws the part of the stand-in picture that is new.
 */
int
rdp_app_session_take_frame(
	struct rdp_app_session *session,
	uint32_t *pixels,
	uint32_t width,
	uint32_t height,
	int whole,
	struct kl_rect *part)
{
	int kind;
	uint32_t width_taken;
	uint32_t height_taken;
	int x;
	int y;

	/* Record the take and pick what is new; asked for all, it is all. */
	(void)session;
	seen.takes++;
	seen.taken_whole = whole;
	kind = seen.next_kind;
	seen.next_kind = RDP_APP_FRAME_NONE;
	if (whole)
		kind = RDP_APP_FRAME_WHOLE;

	/* Nothing new draws nothing. */
	if (kind == RDP_APP_FRAME_NONE)
		return kind;

	/* All of the picture as far as the window goes, or the part that changed. */
	if (kind == RDP_APP_FRAME_WHOLE) {
		part->x = 0;
		part->y = 0;
		if (seen.picture_width < width)
			width_taken = seen.picture_width;
		else
			width_taken = width;

		/* And of the height. */
		if (seen.picture_height < height)
			height_taken = seen.picture_height;
		else
			height_taken = height;

		/* The part is the picture as far as it was taken. */
		part->width = (int)width_taken;
		part->height = (int)height_taken;
	} else {
		*part = seen.next_part;
	}

	/* Draw that part. */
	for (y = part->y; y < part->y + part->height; y++) {
		for (x = part->x; x < part->x + part->width; x++)
			pixels[(size_t)y * width + (size_t)x] = PICTURE_COLOUR;
	}

	/* The kind of the frame taken. */
	return kind;
}

/*
 * Answers whether the server's picture has come.
 */
int
rdp_app_session_frame_size(
	struct rdp_app_session *session,
	uint32_t *width,
	uint32_t *height)
{
	(void)session;
	(void)width;
	(void)height;
	return seen.framed;
}

/*
 * Stands in: no computer has a known certificate.
 */
int
rdp_store_known_load(
	const char *folder,
	const char *host,
	uint16_t port,
	char *fingerprint,
	size_t size)
{
	(void)folder;
	(void)host;
	(void)port;
	(void)size;
	fingerprint[0] = '\0';
	return 0;
}

/*
 * Stands in: nothing is kept.
 */
int
rdp_store_known_save(
	const char *folder,
	const char *host,
	uint16_t port,
	const char *fingerprint)
{
	(void)folder;
	(void)host;
	(void)port;
	(void)fingerprint;
	return 0;
}

/*
 * Records the window's own posts.
 */
int
kl_window_post(
	struct kl_window *window,
	uint32_t code,
	void *data)
{
	(void)window;
	(void)data;
	seen.redraws++;
	seen.post_code = code;
	return 0;
}

/*
 * Answers whether the clipboard holds the window's own text.
 */
int
kl_window_selection_own(
	const struct kl_window *window,
	unsigned which)
{
	(void)window;
	assert(which == KL_SELECTION_CLIPBOARD);
	return seen.own;
}

/*
 * Answers whether the clipboard holds a text.
 */
int
kl_window_can_paste(
	const struct kl_window *window)
{
	(void)window;
	return seen.can_paste;
}

/*
 * Keeps the text the window puts into the clipboard.
 */
int
kl_window_copy_items(
	struct kl_window *window,
	const struct kl_drag_data *items,
	size_t count,
	unsigned flags)
{
	(void)window;
	assert(count == 1U && flags == 0U);
	assert(strcmp(items[0].type, "text/plain") == 0);
	assert(items[0].length <= sizeof(seen.board));
	seen.copies++;
	memcpy(seen.board, items[0].data, items[0].length);
	seen.board_length = items[0].length;
	return 0;
}

/*
 * Records a read of the clipboard and gives it its number.
 */
int
kl_window_paste_start(
	struct kl_window *window,
	unsigned selection,
	const char *type,
	size_t limit,
	int32_t *number)
{
	(void)window;
	seen.paste_starts++;
	seen.paste_selection = selection;
	(void)snprintf(seen.paste_type, sizeof(seen.paste_type), "%s", type);
	seen.paste_limit = limit;
	if (seen.paste_error != 0)
		return seen.paste_error;

	/* The read's number. */
	*number = PASTE_NUMBER;
	return 0;
}

/*
 * Gives what the read of the clipboard brought.
 */
int
kl_window_paste_data(
	const struct kl_window *window,
	int32_t number,
	const void **data,
	size_t *length)
{
	(void)window;
	assert(number == PASTE_NUMBER);
	*data = seen.local_text;
	*length = strlen(seen.local_text);
	return 0;
}

/*
 * Counts the reads let go.
 */
void
kl_window_paste_end(
	struct kl_window *window,
	int32_t number)
{
	(void)window;
	assert(number == PASTE_NUMBER);
	seen.paste_ends++;
}

/*
 * Records what the server was offered.
 */
void
rdp_app_session_clip_offer(
	struct rdp_app_session *session,
	int has_text)
{
	(void)session;
	seen.offers++;
	seen.offered = has_text;
}

/*
 * Gives what the test says the server's clipboard brought.
 */
unsigned
rdp_app_session_clip_take(
	struct rdp_app_session *session,
	char **text,
	size_t *len)
{
	unsigned found;

	/* Say what was found, once. */
	(void)session;
	found = seen.found;
	seen.found = 0U;
	*text = NULL;
	*len = 0U;
	if ((found & RDP_APP_CLIP_TEXT) != 0U) {
		*len = strlen(seen.server_text);
		*text = strdup(seen.server_text);
		assert(*text != NULL);
	}

	/* What the server's clipboard brought. */
	return found;
}

/*
 * Keeps the text given to the server, or that there was none.
 */
void
rdp_app_session_clip_give(
	struct rdp_app_session *session,
	const char *text,
	size_t len)
{
	(void)session;
	seen.gives++;
	seen.given_none = 0;
	seen.given_length = 0U;
	memset(seen.given, 0, sizeof(seen.given));
	if (text == NULL) {
		seen.given_none = 1;
		return;
	}

	/* Keep the text. */
	assert(len < sizeof(seen.given));
	memcpy(seen.given, text, len);
	seen.given_length = len;
}

/*
 * Stands in for OpenSSL's: clears the memory.
 */
void
OPENSSL_cleanse(
	void *memory,
	size_t length)
{
	memset(memory, 0, length);
}

/*
 * Runs every test and reports whether all held.
 */
int
main(
	void)
{
	test_keys();
	test_menu();
	test_fullscreen();
	test_leave();
	test_replaced();
	test_picture();
	test_present_failures();
	test_redraw();
	test_clip_offers();
	test_clip_focus();
	test_clip_paste();
	test_clip_leave();

	/* Report the checks that failed. */
	if (failures != 0) {
		printf("rdp-session-window: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded. */
	printf("rdp-session-window: PASS\n");
	return 0;
}

/* Records a check that did not hold. */
static void
check(
	int ok,
	const char *what)
{
	if (ok)
		return;

	/* Say which check it was. */
	printf("FAIL: %s\n", what);
	failures++;
}

/* Opens a window for a computer, with a password or without (the sign-in card). */
static void
window_open(
	const char *password)
{
	struct rdp_host_entry target;
	int error;

	/* A computer on the standard port with the password given. */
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
window_free(
	void)
{
	session_free(current);
	current = NULL;
}

/* Starts again with nothing seen and no window. */
static void
reset(
	void)
{
	memset(&seen, 0, sizeof(seen));
	seen.width = 1280U;
	seen.height = 720U;
	seen.picture_width = 640U;
	seen.picture_height = 480U;
}

/* The server's first frame arrives. */
static void
picture_come(
	void)
{
	seen.framed = 1;
	rdp_session_window_post(&app, RDP_APP_POST_FRAME, &session_storage);
}

/* Gives the window one input. */
static void
input(
	unsigned kind,
	uint32_t code,
	int pressed,
	int repeated)
{
	struct kl_window_event event;

	/* The event as the window would give it. */
	memset(&event, 0, sizeof(event));
	event.kind = kind;
	event.code = code;
	event.pressed = pressed;
	event.repeated = repeated;
	rdp_session_window_event(current, &event);
}

/* Presses a key. */
static void
down(
	uint32_t key)
{
	input(KL_WINDOW_KEY, key, 1, 0);
}

/* A held key repeats. */
static void
repeat(
	uint32_t key)
{
	input(KL_WINDOW_KEY, key, 1, 1);
}

/* Releases a key. */
static void
up(
	uint32_t key)
{
	input(KL_WINDOW_KEY, key, 0, 0);
}

/* Compares what was sent with a list of count keys, and forgets it. */
static void
check_sent(
	const struct sent_key *want,
	unsigned count,
	const char *what)
{
	unsigned index;
	int same;

	/* The keys sent must be those of the list, in order. */
	same = 1;
	if (seen.key_count != count)
		same = 0;

	/* Each key in its place. */
	for (index = 0U; same && index < count; index++) {
		if (seen.keys[index].scancode != want[index].scancode || seen.keys[index].flags != want[index].flags)
			same = 0;
	}

	/* Print what was sent when it is not. */
	if (!same) {
		printf("FAIL: %s: sent", what);
		for (index = 0U; index < seen.key_count; index++)
			printf(" %02x/%x", seen.keys[index].scancode, seen.keys[index].flags);

		/* End the line and count the failure. */
		printf("\n");
		failures++;
	}

	/* What was sent is now accounted for. */
	seen.key_count = 0U;
}

/* The keys as they are sent without any replacement. */
static void
test_keys(
	void)
{
	static const struct sent_key plain[] = { { 0x1EU, 0U }, { 0x1EU, 1U } };
	static const struct sent_key held[] = { { 0x1DU, 0U }, { 0x1EU, 0U } };
	static const struct sent_key released[] = { { 0x1EU, 1U }, { 0x1DU, 1U } };
	static const struct sent_key repeated[] = { { 0x1EU, 0U }, { 0x1EU, 0U }, { 0x1EU, 1U } };

	/* A window with its card shown. */
	reset();
	window_open("secret");
	check(seen.started == 1U, "a window with a password connects");

	/* A card takes no key to the server. */
	down(KEY_A);
	up(KEY_A);
	check_sent(NULL, 0U, "a card sends nothing");

	/* The server's picture comes, and keys go to it. */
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
choose_fullscreen(
	void)
{
	input(KL_WINDOW_ACTION, SESSION_MENU_ACTION_FULLSCREEN, 0, 0);
}

/* The compositor configures the window at a size, full screen or not. */
static void
configure(
	int fullscreen,
	uint32_t width,
	uint32_t height)
{
	seen.fullscreen = fullscreen;
	seen.width = width;
	seen.height = height;
	input(KL_WINDOW_RESIZE, 0U, 0, 0);
}

/* The window's menu: View with Full Screen, sent once, and again with the language. */
static void
test_menu(
	void)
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
test_fullscreen(
	void)
{
	reset();
	window_open("secret");
	picture_come();

	/* Into full screen. */
	choose_fullscreen();
	check(seen.fullscreen_asked == 1U && seen.fullscreen_wanted == 1, "asks for full screen");
	configure(1, SCREEN_WIDTH, SCREEN_HEIGHT);
	check(seen.action == SESSION_MENU_ACTION_FULLSCREEN && seen.action_state == KL_ACTION_CHECKED, "checked");
	check(seen.resizes == 1U && seen.resize_width == SCREEN_WIDTH && seen.resize_height == SCREEN_HEIGHT, "the server is asked for the screen's size once");

	/* Back into a window. */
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
test_leave(
	void)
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
window_picture(
	void)
{
	reset();
	window_open("secret");
	picture_come();
}

/* The keys the desktop keeps for itself go as other keys, in a window and in full screen alike. */
static void
test_replaced(
	void)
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
change(
	int x,
	int y,
	int width,
	int height)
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
pixel(
	uint32_t x,
	uint32_t y)
{
	return current->pixels[(size_t)y * current->width + x];
}

/* The last present was of this one rectangle. */
static void
check_part(
	int x,
	int y,
	int width,
	int height,
	const char *what)
{
	check(seen.present_count == 1U && seen.present_part.x == x && seen.present_part.y == y &&
	      seen.present_part.width == width && seen.present_part.height == height, what);
}

/* A window of the desktop's GPU shows what changed, and all of it when its pixels are new. */
static void
test_picture(
	void)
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
test_present_failures(
	void)
{
	unsigned resizes;

	/* The first picture is shown. */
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

/* Delivers the window's own post to draw again. */
static void
redraw(
	void)
{
	input(KL_WINDOW_POST, SESSION_POST_REDRAW, 0, 0);
}

/* A present out of date is drawn again after one post of the window's own, not round and round. */
static void
test_redraw(
	void)
{
	/* The picture: one post, and the next draw shows all of it. */
	reset();
	window_open("secret");
	picture_come();
	rdp_session_windows_draw(&app);
	check(seen.redraws == 0U, "a picture shown asks for nothing");
	seen.present_error = EAGAIN;
	change(10, 20, 8, 16);
	rdp_session_windows_draw(&app);
	check(seen.redraws == 1U && seen.post_code == SESSION_POST_REDRAW, "out of date posts once");
	redraw();
	rdp_session_windows_draw(&app);
	check(seen.presents == 3U && seen.present_count == 0U && current->dirty == 0, "the post draws all of it");

	/* Out of date every time: one post, then only input draws. */
	seen.present_stuck = 1;
	change(10, 20, 8, 16);
	rdp_session_windows_draw(&app);
	check(seen.redraws == 2U, "a new one posts again after a success");
	redraw();
	rdp_session_windows_draw(&app);
	change(10, 20, 8, 16);
	rdp_session_windows_draw(&app);
	check(seen.redraws == 2U, "no post while it stays out of date");
	seen.present_stuck = 0;
	change(10, 20, 8, 16);
	rdp_session_windows_draw(&app);
	check(current->dirty == 0, "shown at last");
	window_free();

	/* A card out of date posts once too. */
	reset();
	window_open("secret");
	seen.present_stuck = 1;
	rdp_session_windows_draw(&app);
	check(seen.redraws == 1U, "a card out of date posts");
	redraw();
	rdp_session_windows_draw(&app);
	check(seen.redraws == 1U && seen.cards == 2U, "and does not go round");
	window_free();
}

/* Gives the window a change of the clipboard. */
static void
selection(
	int has_text)
{
	input(KL_WINDOW_SELECTION, KL_SELECTION_CLIPBOARD, has_text, 0);
}

/* Gives the window the end of a read of the clipboard. */
static void
pasted(
	int32_t number,
	int code)
{
	struct kl_window_event event;

	/* The event as the window would give it. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_PASTE;
	event.id = number;
	event.code = (uint32_t)code;
	rdp_session_window_event(current, &event);
}

/* The session has something of the server's clipboard. */
static void
clip_come(
	unsigned found,
	const char *text)
{
	seen.found = found;
	seen.server_text = text;
	rdp_session_window_post(&app, RDP_APP_POST_CLIP, &session_storage);
}

/* The keyboard comes or goes. */
static void
focus(
	int has)
{
	input(KL_WINDOW_FOCUS, 0U, has, 0);
}

/* What is offered to the server: another program's clipboard, not the window's own. */
static void
test_clip_offers(
	void)
{
	/* A text already there when the session starts. */
	reset();
	seen.can_paste = 1;
	window_open("secret");
	check(seen.offers == 1U && seen.offered == 1, "a text there is offered at the connection");
	window_free();

	/* A text copied after the connection is offered. */
	reset();
	window_open("secret");
	check(seen.offers == 1U && seen.offered == 0, "none there, none offered");
	selection(1);
	check(seen.offers == 2U && seen.offered == 1, "another program's copy is offered");
	selection(0);
	check(seen.offers == 3U && seen.offered == 0, "and that there is no text");
	seen.own = 1;
	selection(1);
	check(seen.offers == 3U, "the window's own copy is not sent back");
	window_free();

	/* A card with no session offers nothing. */
	reset();
	window_open("");
	selection(1);
	check(seen.offers == 0U, "no session, no offer");
	window_free();
}

/* The server's text becomes this side's clipboard only with the keyboard. */
static void
test_clip_focus(
	void)
{
	static const char before[] = "what was here before";

	/* A window showing the picture. */
	reset();
	window_open("secret");
	picture_come();
	memcpy(seen.board, before, sizeof(before));
	seen.board_length = sizeof(before);

	/* Without the keyboard nothing is called and the clipboard stays as it was. */
	clip_come(RDP_APP_CLIP_TEXT, "from the server");
	focus(1);
	focus(0);
	clip_come(RDP_APP_CLIP_TEXT, "from the server");
	check(seen.copies == 0U, "no copy without the keyboard");
	check(seen.board_length == sizeof(before) && memcmp(seen.board, before, sizeof(before)) == 0,
	      "the clipboard is byte for byte as it was");

	/* With it, one copy of the same bytes. */
	focus(1);
	clip_come(RDP_APP_CLIP_TEXT, "from the server");
	check(seen.copies == 1U && seen.board_length == 15U && memcmp(seen.board, "from the server", 15U) == 0,
	      "one copy with the keyboard");

	/* An empty text changes nothing. */
	clip_come(RDP_APP_CLIP_TEXT, "");
	check(seen.copies == 1U, "an empty text is not copied");

	/* A post with nothing does nothing. */
	clip_come(0U, NULL);
	check(seen.copies == 1U && seen.paste_starts == 0U && seen.gives == 0U, "an empty post does nothing");
	window_free();
}

/* The server pastes: this side's clipboard is read and given. */
static void
test_clip_paste(
	void)
{
	static const int failures_of_read[] = { ETIMEDOUT, EFBIG };
	unsigned index;

	/* A window showing the picture. */
	reset();
	window_open("secret");
	picture_come();
	seen.local_text = "this side's text";
	clip_come(RDP_APP_CLIP_WANTED, NULL);
	check(seen.paste_starts == 1U && seen.paste_selection == KL_SELECTION_CLIPBOARD &&
	      strcmp(seen.paste_type, "text/plain") == 0 && seen.paste_limit == RDP_CLIP_TEXT_MAX,
	      "the clipboard is read");
	clip_come(RDP_APP_CLIP_WANTED, NULL);
	check(seen.paste_starts == 1U && seen.gives == 0U, "one read answers a second wish");
	pasted(PASTE_NUMBER + 1, 0);
	check(seen.gives == 0U && seen.paste_ends == 0U, "another read's end is not ours");
	pasted(PASTE_NUMBER, 0);
	check(seen.gives == 1U && seen.given_none == 0 && strcmp(seen.given, "this side's text") == 0 &&
	      seen.given_length == strlen("this side's text"), "its text is given");
	check(seen.paste_ends == 1U, "and the read let go once");
	pasted(PASTE_NUMBER, 0);
	check(seen.gives == 1U && seen.paste_ends == 1U, "a later end is ignored");

	/* A read that did not end well is no text. */
	for (index = 0U; index < sizeof(failures_of_read) / sizeof(failures_of_read[0]); index++) {
		seen.gives = 0U;
		seen.paste_ends = 0U;
		clip_come(RDP_APP_CLIP_WANTED, NULL);
		pasted(PASTE_NUMBER, failures_of_read[index]);
		check(seen.gives == 1U && seen.given_none == 1 && seen.paste_ends == 1U, "a failed read gives none");
	}

	/* A read that cannot start is no text either. */
	seen.gives = 0U;
	seen.paste_ends = 0U;
	seen.paste_error = ENOENT;
	clip_come(RDP_APP_CLIP_WANTED, NULL);
	check(seen.gives == 1U && seen.given_none == 1 && seen.paste_ends == 0U, "no read, no text");
	window_free();
}

/* A read under way is let go when the window closes or the session ends. */
static void
test_clip_leave(
	void)
{
	/* The window closes: its record waits for the session's end. */
	reset();
	window_open("secret");
	picture_come();
	seen.local_text = "late";
	clip_come(RDP_APP_CLIP_WANTED, NULL);
	input(KL_WINDOW_CLOSE, 0U, 0, 0);
	check(seen.paste_ends == 1U, "closing lets the read go");
	pasted(PASTE_NUMBER, 0);
	check(seen.gives == 0U && seen.paste_ends == 1U, "its end is ignored");
	clip_come(RDP_APP_CLIP_TEXT | RDP_APP_CLIP_WANTED, "late server text");
	check(seen.copies == 0U && seen.paste_starts == 1U && seen.gives == 1U && seen.given_none == 1,
	      "a closed window takes no text and has none to give");
	window_free();

	/* The session ends. */
	reset();
	window_open("secret");
	picture_come();
	seen.local_text = "late";
	clip_come(RDP_APP_CLIP_WANTED, NULL);
	seen.ends = 1;
	rdp_session_window_post(&app, RDP_APP_POST_END, &session_storage);
	check(seen.paste_ends == 1U && seen.stopped == 1U, "the end lets the read go");
	pasted(PASTE_NUMBER, 0);
	check(seen.gives == 0U && seen.paste_ends == 1U, "and its end is ignored");
	window_free();
}
