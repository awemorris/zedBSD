/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The second level of Cloud Storage in the system bar: the popup under the
 * cloud icon, opened from the status panel's row.  It shows the
 * accounts, the files that could not be synced with their reason and what
 * can be done, the files being synced and the ones synced lately.  A press
 * on a file that could not be synced replaces the popup's contents with
 * that file's page (with "Back"), where it is started over, renamed, moved
 * to a local folder or, after a question, discarded.
 *
 * The data comes from the backend's copies of the cloud daemon's replies
 * (parsed on the backend's thread, never here); this file only lays out,
 * draws and asks.  A file is always named by its account and key, so a
 * press on a row that went away never reaches another file.
 *
 * The popup is laid out into two lists as it draws: the things drawn and
 * the places pressed.  A press or a key acts on what was drawn.
 *
 * Log: "KWL CLOUD bar open", "KWL CLOUD bar close via=V", "KWL CLOUD act
 * kind=K" and "KWL CLOUD answer kind=K error=N".  No file name, address,
 * folder or reason is logged.
 */

#include "kwl.h"
#include "glass.h"
#include "data.h"

#include "userland/desktop/paths.h"
#include "userland/desktop/wayland/backend/keiland-backend.h"
#include "userland/desktop/libonline/words.h"

#include <keiland/keiland_online_account.h>
#include <keiland/keiland_tr.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* The popup's width, padding, row heights and corners. */
#define CLOUD_WIDTH		392
#define CLOUD_PADDING		14
#define CLOUD_EDGE		8
#define CLOUD_DROP		6
#define CLOUD_ROW		44
#define CLOUD_ACCOUNT		70
#define CLOUD_HEADER		24
#define CLOUD_MOVING		40
#define CLOUD_RECENT		28
#define CLOUD_SEPARATOR		11
#define CLOUD_BUTTON		32
#define CLOUD_WIDE_BUTTON	44
#define CLOUD_LINE		18
#define CLOUD_BAR_ROOM		10
#define CLOUD_NOTE_ROOM		20
#define CLOUD_RADIUS		12.0f

/* The switch, as the status panel draws it. */
#define CLOUD_SWITCH_WIDTH	52
#define CLOUD_SWITCH_HEIGHT	32
#define CLOUD_KNOB		26

/* The most things drawn and places pressed, accounts, requests waiting and failures kept. */
#define CLOUD_ELEMENTS		320U
#define CLOUD_HITS		96U
#define CLOUD_ACCOUNTS		16U
#define CLOUD_SENT		24U
#define CLOUD_FAILURES		24U

/* How often the lists are asked again while open, and how long an answer is waited for. */
#define CLOUD_REFRESH_MS	1000ULL
#define CLOUD_SILENT_MS		5000ULL

/* The evdev codes the popup reads. */
#define CLOUD_KEY_ESC		1U
#define CLOUD_KEY_BACKSPACE	14U
#define CLOUD_KEY_TAB		15U
#define CLOUD_KEY_ENTER		28U
#define CLOUD_KEY_SPACE		57U
#define CLOUD_KEY_KPENTER	96U
#define CLOUD_KEY_UP		103U
#define CLOUD_KEY_LEFT		105U
#define CLOUD_KEY_RIGHT		106U
#define CLOUD_KEY_DOWN		108U
#define CLOUD_KEYS		58U

/* The seat's Shift and Caps Lock bits. */
#define CLOUD_SHIFT		0x1U
#define CLOUD_CAPS		0x2U

/* The longest new name typed, and the most lines a paragraph wraps to. */
#define CLOUD_NAME_MAX		159U
#define CLOUD_WRAP_LINES	4U

/* Settings on its cloud page, and on the page's list of files. */
#define CLOUD_SETTINGS_COMMAND	KEILAND_BINDIR "/settings cloud"
#define CLOUD_FILES_COMMAND	KEILAND_BINDIR "/settings cloud files"

/* What the popup shows: the lists, one file's page, its name field, or the question before discarding. */
enum cloud_view_kind {
	CLOUD_VIEW_LIST,
	CLOUD_VIEW_DETAIL,
	CLOUD_VIEW_RENAME,
	CLOUD_VIEW_CONFIRM
};

/* What a drawn thing is. */
enum cloud_element_kind {
	CLOUD_TEXT,
	CLOUD_RULE,
	CLOUD_BOX,
	CLOUD_BUTTON_FACE,
	CLOUD_SWITCH_FACE,
	CLOUD_BADGE,
	CLOUD_PROGRESS,
	CLOUD_FIELD
};

/* What stands under an account's state: nothing, the bar of a list, or the note of a first list. */
enum cloud_extra {
	CLOUD_EXTRA_NONE,
	CLOUD_EXTRA_BAR,
	CLOUD_EXTRA_NOTE
};

/* The colours a drawn thing takes. */
enum cloud_tone {
	CLOUD_DARK,
	CLOUD_SOFT,
	CLOUD_RED,
	CLOUD_ACCENT,
	CLOUD_WHITE,
	CLOUD_MICROSOFT,
	CLOUD_GOOGLE
};

/* The looks of a button. */
enum cloud_button_style {
	CLOUD_STYLE_PLAIN,
	CLOUD_STYLE_PRIMARY,
	CLOUD_STYLE_DANGER,
	CLOUD_STYLE_DIM
};

/* One drawn thing of the popup as laid out: its place on the desktop, its colour and its text. */
struct cloud_element {
	unsigned kind;
	unsigned tone;
	unsigned style;
	enum glass_size size;
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t height;
	float fraction;
	unsigned on;
	char text[224];
};

/* A request sent and not yet answered: its row is drawn faded. */
struct cloud_sent {
	unsigned active;
	char account[33];
	char key[65];
};

/* A request the daemon refused, said under its row until the popup closes. */
struct cloud_failure {
	unsigned active;
	char account[33];
	char key[65];
	int error;
	char word[33];
};

/* The number of rows of each list to show, and of lines of a file's details, so that the popup fits. */
struct cloud_limits {
	unsigned accounts;
	unsigned failed;
	unsigned moving;
	unsigned recent;
	unsigned detail_lines;
};

/*
 * The popup.  Only the event loop's thread touches it.
 *
 * open and output say whether it shows and on which output's bar.  files,
 * accounts, infos and status are the latest copies of the backend's data,
 * taken while it is open.  elements and hits are the last layout: a press
 * acts on hits, so on what was drawn.  view and detail_account/detail_key
 * name the file whose page shows; sent and failures are this opening's
 * requests.  Closing clears everything but the timer's record.
 */
static struct {
	unsigned open;
	unsigned output;
	int32_t menu_x;
	int32_t menu_y;
	int32_t menu_height;
	int32_t cursor;

	struct kl_backend_online_files files;
	struct kl_backend_online_account accounts[CLOUD_ACCOUNTS];
	size_t account_count;
	struct kl_backend_online_account_info infos[CLOUD_ACCOUNTS];
	size_t info_count;
	struct kl_backend_online_status status;

	unsigned stale;
	unsigned waiting;
	unsigned silent;
	uint64_t requested_at;
	struct kwl_timer timer;

	struct cloud_sent sent[CLOUD_SENT];
	struct cloud_failure failures[CLOUD_FAILURES];
	char moved_account[33];
	char moved_key[65];
	char moved_path[256];

	unsigned view;
	char detail_account[33];
	char detail_key[65];
	char name_field[CLOUD_NAME_MAX + 1U];
	unsigned name_selected;

	unsigned focus_shown;
	unsigned focus_action;
	char focus_account[33];
	char focus_key[65];

	struct cloud_element elements[CLOUD_ELEMENTS];
	unsigned element_count;
	struct kwl_cloud_hit hits[CLOUD_HITS];
	unsigned hit_count;
} cloud_view;

/* The characters each key types into the name field, without and with Shift (US layout, as the network's key field); 0 for none. */
static const char cloud_plain_keys[CLOUD_KEYS] = {
	0, 0, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 0, 0,
	'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', 0, 0,
	'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\',
	'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0, 0, 0, ' '
};
static const char cloud_shifted_keys[CLOUD_KEYS] = {
	0, 0, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', 0, 0,
	'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', 0, 0,
	'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|',
	'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0, 0, 0, ' '
};

static void cloud_open_on(struct kwl_server *server, unsigned slot);
static void cloud_close(struct kwl_server *server, const char *via);
static void cloud_forget(void);
static void cloud_request(struct kwl_server *server);
static void cloud_timer_set(struct kwl_server *server);
static void cloud_take_answers(struct kl_backend_online_status_watch *watch);
static void cloud_read(void);
static void cloud_layout(struct kwl_server *server);
static void cloud_build(struct kwl_server *server, const struct cloud_limits *limits);
static void cloud_build_list(struct kwl_server *server, const struct cloud_limits *limits);
static void cloud_build_title(void);
static void cloud_build_account(struct kwl_server *server, const struct kl_backend_online_account *account);
static void cloud_build_account_extra(const struct kl_backend_online_account_info *info, unsigned extra, int32_t y, int32_t x, int32_t width);
static void cloud_build_failed(struct kwl_server *server, unsigned limit);
static void cloud_build_failed_row(struct kwl_server *server, const struct kl_backend_online_file *file);
static void cloud_build_moving(struct kwl_server *server, unsigned limit);
static unsigned cloud_build_moving_way(struct kwl_server *server, unsigned way, unsigned room);
static void cloud_build_moving_row(struct kwl_server *server, const struct kl_backend_online_file *file);
static void cloud_build_recent(struct kwl_server *server, unsigned limit);
static void cloud_build_detail(struct kwl_server *server, const struct kl_backend_online_file *file, unsigned detail_lines);
static void cloud_build_actions(const struct kl_backend_online_file *file, unsigned sent);
static void cloud_build_rename(struct kwl_server *server);
static void cloud_build_confirm(struct kwl_server *server, const struct kl_backend_online_file *file);
static void cloud_build_details(struct kwl_server *server, const struct kl_backend_online_file *file, unsigned limit);
static struct cloud_element *cloud_add(unsigned kind, int32_t x, int32_t y, int32_t width, int32_t height);
static void cloud_text(int32_t x, int32_t y, int32_t height, int32_t width, enum glass_size size, unsigned tone, const char *text);
static void cloud_text_middle(struct kwl_server *server, int32_t x, int32_t y, int32_t height, int32_t width, enum glass_size size, unsigned tone, const char *text);
static void cloud_paragraph(struct kwl_server *server, unsigned tone, const char *text);
static void cloud_rule(void);
static void cloud_hit(unsigned action, int32_t x, int32_t y, int32_t width, int32_t height, const char *account, const char *key, const char *path, unsigned focusable);
static int32_t cloud_button(struct kwl_server *server, int32_t right, int32_t y, int32_t row, const char *label, unsigned style, unsigned action, const char *account, const char *key);
static void cloud_wide_button(const char *label, unsigned style, unsigned action, const char *account, const char *key);
static const struct kl_backend_online_file *cloud_find(const char *account, const char *key);
static unsigned cloud_count_section(unsigned section);
static const struct kl_backend_online_file *cloud_section_item(unsigned section, unsigned index);
static unsigned cloud_section_total(unsigned section);
static void cloud_more_row(unsigned hidden);
static void cloud_file_name(const struct kl_backend_online_file *file, char *name, size_t room);
static void cloud_reason(const struct kl_backend_online_file *file, char *reason, size_t room);
static void cloud_error_text(int error, const char *word, char *text, size_t room);
static const struct cloud_failure *cloud_failure_of(const char *account, const char *key);
static unsigned cloud_is_sent(const char *account, const char *key);
static const char *cloud_service_name(const struct kl_backend_online_account *account);
static void cloud_account_problem(const struct kl_backend_online_account *account, const struct kl_backend_online_account_info *info, char *text, size_t room, const char **button);
static unsigned cloud_account_offline(const struct kl_backend_online_account_info *info);
static unsigned cloud_account_unanswered(const struct kl_backend_online_account_info *info);
static unsigned cloud_account_state(const struct kl_backend_online_account_info *info, char *text, size_t room);
static void cloud_account_rest(const struct kl_backend_online_account_info *info, char *text, size_t room);
static const struct kl_backend_online_account_info *cloud_info_of(const char *id);
static void cloud_bytes(int64_t bytes, char *text, size_t room);
static void cloud_clock(int64_t seconds, const char *format, char *text, size_t room);
static void cloud_middle_elide(struct kwl_server *server, enum glass_size size, const char *text, int32_t width, char *out, size_t room);
static void cloud_suggest_name(const char *name, char *out, size_t room);
static void cloud_act(struct kwl_server *server, const struct kwl_cloud_hit *hit);
static void cloud_send(struct kwl_server *server, unsigned op, const char *account, const char *key, const char *name);
static void cloud_show_detail(struct kwl_server *server, const char *account, const char *key, unsigned view);
static void cloud_back(struct kwl_server *server);
static void cloud_submit_name(struct kwl_server *server);
static void cloud_open_folder(struct kwl_server *server, const char *path);
static void cloud_spawned(struct kwl_server *server, pid_t pid, int error, void *context);
static const struct kwl_cloud_hit *cloud_hit_at(int32_t x, int32_t y);
static const struct kwl_cloud_hit *cloud_focused(void);
static void cloud_focus_on(const struct kwl_cloud_hit *hit);
static void cloud_focus_step(struct kwl_server *server, int step);
static void cloud_type(struct kwl_server *server, uint32_t key);
static void cloud_draw_element(struct kwl_server *server, struct kwl_list *command, const struct cloud_element *element);
static void cloud_draw_button(struct kwl_server *server, struct kwl_list *command, const struct cloud_element *element);
static void cloud_draw_switch(struct kwl_server *server, struct kwl_list *command, const struct cloud_element *element);
static void cloud_colour(struct kwl_server *server, unsigned tone, float *colour);

/*
 * Opens the popup on an output's bar, as a press on the status panel's Cloud
 * Storage row does.
 */
void
kwl_cloud_open(
	struct kwl_server *server,
	unsigned slot)
{
	cloud_open_on(server, slot);
}

/* Tells whether the popup is open. */
int
kwl_cloud_is_open(
	void)
{
	/* Open. */
	if (cloud_view.open)
		return 1;
	return 0;
}

/* Returns the output slot the popup is open on, or KWL_PLANE_SLOTS. */
unsigned
kwl_cloud_open_output(
	void)
{
	if (!cloud_view.open)
		return KWL_PLANE_SLOTS;
	return cloud_view.output;
}

/* Dismisses the popup when open. */
void
kwl_cloud_dismiss(
	struct kwl_server *server,
	const char *via)
{
	if (!cloud_view.open)
		return;
	cloud_close(server, via);
}

/* Gives the place on the desktop the popup and its shadow cover.  Returns 0 when it is closed. */
int
kwl_cloud_box(
	struct kwl_server *server,
	struct kwl_overlay_box *box)
{
	memset(box, 0, sizeof(*box));
	if (!cloud_view.open)
		return 0;

	/* Laid out as it draws. */
	cloud_layout(server);
	kwl_overlay_box_add_shadowed(box, cloud_view.menu_x, cloud_view.menu_y, CLOUD_WIDTH, (uint32_t)cloud_view.menu_height, CLOUD_DROP, 40);

	/* Succeeded: the popup's place. */
	return 1;
}

/* Draws the open popup: its shadow, its glass and its things, the place under the pointer and the keyboard's place lit. */
void
kwl_cloud_draw_menu(
	struct kwl_server *server,
	struct kwl_list *command)
{
	static const float lit[4] = { 0.12f, 0.16f, 0.24f, 0.07f };
	struct glass_shape shape;
	const struct kwl_cloud_hit *over;
	const struct kwl_cloud_hit *focused;
	const struct kwl_cloud_hit *hit;
	float accent[4];
	unsigned index;

	/* Only an open popup, on the output whose bar opened it. */
	if (!cloud_view.open || cloud_view.output != server->view_output)
		return;

	/* The things for the data as last read. */
	cloud_layout(server);

	/* The shadow. */
	glass_shape_init(&shape, (float)cloud_view.menu_x, (float)cloud_view.menu_y + (float)CLOUD_DROP, (float)CLOUD_WIDTH, (float)cloud_view.menu_height);
	shape.quad[0] -= 40.0f;
	shape.quad[1] -= 40.0f;
	shape.quad[2] += 80.0f;
	shape.quad[3] += 80.0f;
	shape.mode = MODE_SHADOW;
	shape.radius = CLOUD_RADIUS;
	shape.soft = 18.0f;
	shape.color[0] = 0.10f;
	shape.color[1] = 0.18f;
	shape.color[2] = 0.35f;
	shape.color[3] = 0.24f;
	glass_shape_draw(server, command, &shape);

	/* The glass, as white as the other menus of the bar. */
	glass_shape_init(&shape, (float)cloud_view.menu_x, (float)cloud_view.menu_y, (float)CLOUD_WIDTH, (float)cloud_view.menu_height);
	shape.mode = MODE_GLASS;
	shape.radius = CLOUD_RADIUS;
	shape.color[0] = 1.0f;
	shape.color[1] = 1.0f;
	shape.color[2] = 1.0f;
	shape.color[3] = 0.86f;
	shape.edge = 0.85f;
	glass_shape_draw(server, command, &shape);

	/* The place under the pointer is lit a little. */
	over = cloud_hit_at(server->pointer_x, server->pointer_y);
	for (index = 0; index < cloud_view.hit_count; index++) {
		hit = &cloud_view.hits[index];
		kwl_hover_probe(server, hit->x, hit->y, hit->width, hit->height);
		if (hit == over)
			glass_draw_solid(server, command, (float)hit->x, (float)hit->y, (float)hit->width, (float)hit->height, 8.0f, lit);
	}

	/* Each thing, in the order laid out. */
	for (index = 0; index < cloud_view.element_count; index++)
		cloud_draw_element(server, command, &cloud_view.elements[index]);

	/* A ring of the accent around the keyboard's place. */
	focused = cloud_focused();
	if (cloud_view.focus_shown != 0U && focused != NULL) {
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 1.0f, accent);
		glass_draw_solid(server, command, (float)focused->x, (float)focused->y, (float)focused->width, 2.0f, 1.0f, accent);
		glass_draw_solid(server, command, (float)focused->x, (float)(focused->y + focused->height - 2), (float)focused->width, 2.0f, 1.0f, accent);
		glass_draw_solid(server, command, (float)focused->x, (float)focused->y, 2.0f, (float)focused->height, 1.0f, accent);
		glass_draw_solid(server, command, (float)(focused->x + focused->width - 2), (float)focused->y, 2.0f, (float)focused->height, 1.0f, accent);
	}
}

/*
 * Handles a pointer button (a finger's press arrives the same way) while the
 * popup is open: a press outside closes it and goes no further, and a press
 * on a place acts.  Returns 1 when the button was the popup's.
 */
int
kwl_cloud_button(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	const struct kwl_cloud_hit *hit;

	/* A closed popup takes nothing; the icon's press opens it (online-bar.c). */
	if (!cloud_view.open)
		return 0;

	/* While it is open, releases are the popup's. */
	if (state == 0U)
		return 1;

	/* A press outside the popup closes it and goes no further. */
	if (server->pointer_x < cloud_view.menu_x ||
	    server->pointer_x >= cloud_view.menu_x + CLOUD_WIDTH ||
	    server->pointer_y < cloud_view.menu_y ||
	    server->pointer_y >= cloud_view.menu_y + cloud_view.menu_height) {
		cloud_close(server, "outside");
		return 1;
	}

	/* A left press on a place acts; the keyboard's ring goes. */
	hit = cloud_hit_at(server->pointer_x, server->pointer_y);
	if (hit != NULL && button == KWL_BUTTON_LEFT) {
		cloud_view.focus_shown = 0U;
		cloud_focus_on(hit);
		cloud_act(server, hit);
	}

	return 1;
}

/*
 * Handles a key while the popup is open: Esc goes back from a file's page or
 * closes the popup, Tab and the arrows move among the places, Enter and Space
 * press the one chosen, and the name field takes what is typed.  Enter never
 * discards.  Returns 1 when the key was the popup's.
 */
int
kwl_cloud_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	const struct kwl_cloud_hit *focused;
	unsigned enter;
	unsigned shift;
	int step;

	/* A closed popup takes no key; releases and the other keys are the popup's while it is open. */
	if (!cloud_view.open)
		return 0;
	if (state == 0U)
		return 1;

	/* Esc: back to the lists from a file's page, else closed. */
	if (key == CLOUD_KEY_ESC) {
		if (cloud_view.view != CLOUD_VIEW_LIST) {
			cloud_back(server);
			return 1;
		}

		cloud_close(server, "key");
		kwl_bar_popups_esc_suppress();
		return 1;
	}

	/* Tab and the arrows move the keyboard's place (Shift+Tab backwards). */
	step = 0;
	shift = 0U;
	if ((server->modifiers & CLOUD_SHIFT) != 0U)
		shift = 1U;
	if (key == CLOUD_KEY_TAB) {
		step = 1;
		if (shift != 0U)
			step = -1;
	}

	if (key == CLOUD_KEY_DOWN)
		step = 1;
	if (key == CLOUD_KEY_UP)
		step = -1;
	if (cloud_view.view != CLOUD_VIEW_RENAME) {
		if (key == CLOUD_KEY_RIGHT)
			step = 1;
		if (key == CLOUD_KEY_LEFT)
			step = -1;
	}

	if (step != 0) {
		cloud_focus_step(server, step);
		return 1;
	}

	/* Enter and Space press the place chosen; in the name field they type and finish. */
	enter = 0U;
	if (key == CLOUD_KEY_ENTER || key == CLOUD_KEY_KPENTER)
		enter = 1U;
	focused = cloud_focused();
	if (cloud_view.view == CLOUD_VIEW_RENAME) {
		if (enter != 0U) {
			if (cloud_view.focus_shown != 0U && focused != NULL && focused->action == KWL_CLOUD_CANCEL) {
				cloud_act(server, focused);
			} else {
				cloud_submit_name(server);
			}

			return 1;
		}

		cloud_type(server, key);
		return 1;
	}

	if (enter == 0U && key != CLOUD_KEY_SPACE)
		return 1;
	if (cloud_view.focus_shown == 0U || focused == NULL)
		return 1;

	/* Discarding is never one Enter away. */
	if (enter != 0U && focused->action == KWL_CLOUD_CONFIRM_DISCARD)
		return 1;

	cloud_act(server, focused);
	return 1;
}

/* Follows the pointer while the popup is open (the place under it is lit).  Returns 1 when the motion was the popup's. */
int
kwl_cloud_motion(
	struct kwl_server *server)
{
	(void)server;

	/* A closed popup does not follow the pointer. */
	if (!cloud_view.open)
		return 0;
	return 1;
}

/*
 * Takes what the backend found (bits of KL_BACKEND_ONLINE_CHANGED_*): the
 * answers to requests always, and, while open, new lists and a reason to ask
 * again.
 */
void
kwl_cloud_bar_changed(
	struct kwl_server *server,
	unsigned changed)
{
	struct kl_backend_online_status_watch *watch;
	int error;

	watch = kwl_online_bar_watch();
	if (watch == NULL)
		return;

	/* Answers are taken even when closed, so the queue does not keep old ones. */
	if ((changed & KL_BACKEND_ONLINE_CHANGED_ACTION) != 0U)
		cloud_take_answers(watch);
	if (!cloud_view.open)
		return;

	/* New lists: an answer arrived, and one that brought nothing means the daemon is not answering. */
	if ((changed & KL_BACKEND_ONLINE_CHANGED_FILES) != 0U) {
		error = kl_backend_online_files_get(watch, &cloud_view.files);
		cloud_view.waiting = 0U;
		cloud_view.silent = 0U;
		if (error != 0 || cloud_view.files.ready == 0U)
			cloud_view.silent = 1U;
		server->dirty = 1;
	}

	/* The state or the stored tables changed: the lists are asked again soon. */
	if ((changed & (KL_BACKEND_ONLINE_CHANGED_STATUS | KL_BACKEND_ONLINE_CHANGED_STORE | KL_BACKEND_ONLINE_CHANGED_ACTION)) != 0U) {
		cloud_view.stale = 1U;
		server->dirty = 1;
	}

	cloud_timer_set(server);
}

/*
 * Looks after the popup once a pass: closed by the lock or when the icon
 * goes, the lists asked again (at most once a second), and a daemon that did
 * not answer noticed.
 */
void
kwl_cloud_bar_tick(
	struct kwl_server *server)
{
	uint64_t now;
	int shown;

	/* Only an open popup. */
	if (!cloud_view.open)
		return;

	/* The lock, the login screen, or no cloud storage any more: the popup goes. */
	shown = kwl_online_bar_width(server);
	if (server->locked || server->greeter || shown == 0) {
		cloud_close(server, "state");
		return;
	}

	/* Asked again while something changed, never more than once a second. */
	now = kwl_milliseconds();
	if (cloud_view.stale != 0U && now >= cloud_view.requested_at + CLOUD_REFRESH_MS)
		cloud_request(server);

	/* An answer that did not come in time. */
	if (cloud_view.waiting != 0U && now >= cloud_view.requested_at + CLOUD_SILENT_MS) {
		cloud_view.waiting = 0U;
		cloud_view.silent = 1U;
		server->dirty = 1;
	}

	cloud_timer_set(server);
}

/* Gives the number of places of the popup as last laid out. */
unsigned
kwl_cloud_hit_count(
	void)
{
	if (!cloud_view.open)
		return 0U;
	return cloud_view.hit_count;
}

/* Gives one place of the popup as last laid out.  Returns 0 for no such place. */
int
kwl_cloud_hit_get(
	unsigned index,
	struct kwl_cloud_hit *hit)
{
	if (!cloud_view.open || index >= cloud_view.hit_count)
		return 0;

	*hit = cloud_view.hits[index];

	/* Succeeded: the place copied. */
	return 1;
}

/* Opens the popup, forgetting the last opening, and asks the daemon. */
static void
cloud_open_on(
	struct kwl_server *server,
	unsigned slot)
{
	/* Only one bar popup at a time. */
	kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_CLOUD, "other");

	cloud_forget();
	cloud_view.open = 1U;
	cloud_view.output = slot;
	server->dirty = 1;
	printf("KWL CLOUD bar open\n");

	cloud_request(server);
	cloud_timer_set(server);
}

/* Closes the popup; nothing of its requests is kept. */
static void
cloud_close(
	struct kwl_server *server,
	const char *via)
{
	cloud_forget();
	server->dirty = 1;
	cloud_timer_set(server);
	printf("KWL CLOUD bar close via=%s\n", via);
}

/* Clears the popup's memory of one opening. */
static void
cloud_forget(
	void)
{
	struct kwl_timer timer;

	/* The timer's record stays; the rest starts again from nothing. */
	timer = cloud_view.timer;
	memset(&cloud_view, 0, sizeof(cloud_view));
	cloud_view.timer = timer;
}

/* Asks the daemon for the three lists. */
static void
cloud_request(
	struct kwl_server *server)
{
	struct kl_backend_online_status_watch *watch;
	int error;

	cloud_view.stale = 0U;
	cloud_view.requested_at = kwl_milliseconds();

	/* No watcher means no cloud storage here. */
	watch = kwl_online_bar_watch();
	if (watch == NULL) {
		cloud_view.silent = 1U;
		return;
	}

	error = kl_backend_online_files_request(watch);
	if (error != 0) {
		cloud_view.silent = 1U;
		server->dirty = 1;
		return;
	}

	cloud_view.waiting = 1U;
}

/* Asks for a pass of the loop at the next time the popup has something to do by itself. */
static void
cloud_timer_set(
	struct kwl_server *server)
{
	uint64_t at;

	/* Nothing while closed. */
	at = UINT64_MAX;
	if (cloud_view.open != 0U) {
		if (cloud_view.stale != 0U)
			at = cloud_view.requested_at + CLOUD_REFRESH_MS;
		if (cloud_view.waiting != 0U && cloud_view.requested_at + CLOUD_SILENT_MS < at)
			at = cloud_view.requested_at + CLOUD_SILENT_MS;
	}

	kwl_timer_wake_at(server, &cloud_view.timer, "cloud-bar", at);
}

/* Takes every answer that arrived to the popup's requests. */
static void
cloud_take_answers(
	struct kl_backend_online_status_watch *watch)
{
	struct kl_backend_online_action_result result;
	struct cloud_sent *sent;
	struct cloud_failure *failure;
	unsigned index;
	int taken;
	int differs;

	for (;;) {
		taken = kl_backend_online_action_take(watch, &result);
		if (taken == 0)
			return;

		printf("KWL CLOUD answer kind=%u error=%d\n", result.op, result.error);
		if (!cloud_view.open)
			continue;

		/* The row is no longer waiting. */
		for (index = 0; index < CLOUD_SENT; index++) {
			sent = &cloud_view.sent[index];
			differs = strcmp(sent->account, result.account);
			if (sent->active == 0U || differs != 0)
				continue;
			differs = strcmp(sent->key, result.key);
			if (differs == 0)
				sent->active = 0U;
		}

		/* A refusal is kept to say under the row. */
		if (result.error != 0) {
			for (index = 0; index < CLOUD_FAILURES; index++) {
				failure = &cloud_view.failures[index];
				if (failure->active != 0U)
					continue;
				failure->active = 1U;
				failure->error = result.error;
				(void)snprintf(failure->account, sizeof(failure->account), "%s", result.account);
				(void)snprintf(failure->key, sizeof(failure->key), "%s", result.key);
				(void)snprintf(failure->word, sizeof(failure->word), "%s", result.word);
				break;
			}

			continue;
		}

		/* A file moved to a local folder leaves where it went to say. */
		if (result.op == KL_BACKEND_ONLINE_OP_MOVE_LOCAL && result.path[0] != '\0') {
			(void)snprintf(cloud_view.moved_account, sizeof(cloud_view.moved_account), "%s", result.account);
			(void)snprintf(cloud_view.moved_key, sizeof(cloud_view.moved_key), "%s", result.key);
			(void)snprintf(cloud_view.moved_path, sizeof(cloud_view.moved_path), "%s", result.path);
		}
	}
}

/* Copies the accounts with cloud storage and the daemon's state. */
static void
cloud_read(
	void)
{
	struct kl_backend_online_account accounts[KL_BACKEND_ACCOUNTS_MAX];
	struct kl_backend_online_status_watch *watch;
	size_t count;
	size_t index;

	/* The accounts whose storage use is on. */
	cloud_view.account_count = 0U;
	count = kwl_online_daemons_get_accounts(accounts, KL_BACKEND_ACCOUNTS_MAX);
	for (index = 0; index < count; index++) {
		if ((accounts[index].uses & KL_ONLINE_USE_STORAGE) == 0U)
			continue;
		if (cloud_view.account_count >= CLOUD_ACCOUNTS)
			break;
		cloud_view.accounts[cloud_view.account_count++] = accounts[index];
	}

	/* What the daemon says of them. */
	cloud_view.info_count = 0U;
	memset(&cloud_view.status, 0, sizeof(cloud_view.status));
	watch = kwl_online_bar_watch();
	if (watch == NULL)
		return;
	cloud_view.info_count = kl_backend_online_status_accounts(watch, cloud_view.infos, CLOUD_ACCOUNTS);
	(void)kl_backend_online_status_get(watch, KL_BACKEND_ONLINE_CLOUD, &cloud_view.status);
}

/*
 * Lays the popup out under the icon it opened from, with as many rows of
 * each list as fit the output: the recent rows go first, then the moving
 * ones, then the failed ones down to one, then the accounts.
 */
static void
cloud_layout(
	struct kwl_server *server)
{
	struct kwl_plane_rect output;
	struct cloud_limits limits;
	const struct kl_backend_online_file *file;
	int32_t icon_x;
	int32_t top;
	int32_t icon_width;
	int32_t room;
	int placed;
	int differs;

	cloud_read();

	/* Under the icon, inside its output. */
	(void)kwl_output_rect(server, cloud_view.output, &output);
	placed = kwl_online_bar_icon_place(cloud_view.output, &icon_x, &top, &icon_width);
	if (placed == 0) {
		icon_x = output.x + (int32_t)output.width;
		top = output.y;
		icon_width = 0;
	}

	cloud_view.menu_x = icon_x + icon_width - CLOUD_WIDTH + 60;
	if (cloud_view.menu_x + CLOUD_WIDTH > output.x + (int32_t)output.width - CLOUD_EDGE)
		cloud_view.menu_x = output.x + (int32_t)output.width - CLOUD_EDGE - CLOUD_WIDTH;
	if (cloud_view.menu_x < output.x + CLOUD_EDGE)
		cloud_view.menu_x = output.x + CLOUD_EDGE;
	cloud_view.menu_y = top + KWL_GLASS_BAR + CLOUD_DROP;
	room = output.y + (int32_t)output.height - cloud_view.menu_y - CLOUD_EDGE;

	/* A file whose page shows but that is gone: back to the lists, unless its move is being said. */
	if (cloud_view.view != CLOUD_VIEW_LIST) {
		file = cloud_find(cloud_view.detail_account, cloud_view.detail_key);
		differs = strcmp(cloud_view.detail_key, cloud_view.moved_key);
		if (file == NULL && (differs != 0 || cloud_view.moved_path[0] == '\0'))
			cloud_view.view = CLOUD_VIEW_LIST;
	}

	/* As many rows as fit, taking from the least important list first. */
	limits.accounts = (unsigned)cloud_view.account_count;
	limits.failed = cloud_count_section(KL_BACKEND_ONLINE_SECTION_FAILED);
	limits.moving = cloud_count_section(KL_BACKEND_ONLINE_SECTION_MOVING);
	limits.recent = cloud_count_section(KL_BACKEND_ONLINE_SECTION_RECENT);
	limits.detail_lines = 8U;
	for (;;) {
		cloud_build(server, &limits);
		if (cloud_view.menu_height <= room)
			break;
		if (cloud_view.view != CLOUD_VIEW_LIST) {
			if (limits.detail_lines == 0U)
				break;
			limits.detail_lines--;
			continue;
		}

		if (limits.recent > 0U) {
			limits.recent--;
		} else if (limits.moving > 0U) {
			limits.moving--;
		} else if (limits.failed > 1U) {
			limits.failed--;
		} else if (limits.accounts > 1U) {
			limits.accounts--;
		} else {
			break;
		}
	}
}

/* Builds the popup's things and places for one choice of limits, and its height. */
static void
cloud_build(
	struct kwl_server *server,
	const struct cloud_limits *limits)
{
	const struct kl_backend_online_file *file;

	cloud_view.element_count = 0U;
	cloud_view.hit_count = 0U;
	cloud_view.cursor = CLOUD_PADDING - 4;

	if (cloud_view.view == CLOUD_VIEW_LIST) {
		cloud_build_list(server, limits);
	} else {
		file = cloud_find(cloud_view.detail_account, cloud_view.detail_key);
		cloud_build_detail(server, file, limits->detail_lines);
	}

	cloud_view.menu_height = cloud_view.cursor + CLOUD_PADDING - 4;
}

/* Builds the lists: the title and switch, the accounts, the failed, moving and recent files, and the settings. */
static void
cloud_build_list(
	struct kwl_server *server,
	const struct cloud_limits *limits)
{
	unsigned index;
	unsigned hidden;
	int32_t left;
	int32_t y;
	char moved[224];

	cloud_build_title();
	cloud_rule();
	left = cloud_view.menu_x + CLOUD_PADDING;

	/* A daemon that is not running or not answering: only that, and a way to start it. */
	if (cloud_view.status.running == 0U || cloud_view.silent != 0U) {
		y = cloud_view.menu_y + cloud_view.cursor;
		cloud_text(left, y, CLOUD_ROW, 220, SIZE_BAR, CLOUD_RED, kl_tr("Sync is not running"));
		(void)cloud_button(server, cloud_view.menu_x + CLOUD_WIDTH - CLOUD_PADDING, y, CLOUD_ROW, kl_tr("Start"), CLOUD_STYLE_PLAIN, KWL_CLOUD_START, "", "");
		cloud_view.cursor += CLOUD_ROW;
	} else {
		/* The accounts. */
		for (index = 0; index < limits->accounts && index < cloud_view.account_count; index++)
			cloud_build_account(server, &cloud_view.accounts[index]);
		hidden = (unsigned)cloud_view.account_count - index;
		if (hidden > 0U)
			cloud_more_row(hidden);

		/* Where the last moved file went. */
		if (cloud_view.moved_path[0] != '\0') {
			y = cloud_view.menu_y + cloud_view.cursor;
			(void)kl_tr_format(moved, sizeof(moved), kl_tr("Moved to \"{1}\""), cloud_view.moved_path, (const char *)NULL);
			cloud_text_middle(server, left, y, CLOUD_ROW, 260, SIZE_BAR, CLOUD_DARK, moved);
			(void)cloud_button(server, cloud_view.menu_x + CLOUD_WIDTH - CLOUD_PADDING, y, CLOUD_ROW, kl_tr("Open"), CLOUD_STYLE_PLAIN, KWL_CLOUD_OPEN_FOLDER, "", "");
			(void)snprintf(cloud_view.hits[cloud_view.hit_count - 1U].path, sizeof(cloud_view.hits[0].path), "%s", cloud_view.moved_path);
			cloud_view.cursor += CLOUD_ROW;
		}

		/* The three lists. */
		cloud_build_failed(server, limits->failed);
		cloud_build_moving(server, limits->moving);
		cloud_build_recent(server, limits->recent);
	}

	/* The settings. */
	cloud_rule();
	y = cloud_view.menu_y + cloud_view.cursor;
	cloud_text(left, y, CLOUD_ROW, CLOUD_WIDTH - 2 * CLOUD_PADDING, SIZE_BAR, CLOUD_DARK, kl_tr("Cloud settings..."));
	cloud_hit(KWL_CLOUD_SETTINGS, left - 6, y, CLOUD_WIDTH - 2 * CLOUD_PADDING + 12, CLOUD_ROW, "", "", "", 1U);
	cloud_view.cursor += CLOUD_ROW;
}

/* Builds the title and the switch the status panel's row also has. */
static void
cloud_build_title(
	void)
{
	struct cloud_element *element;
	unsigned usable;
	unsigned on;
	unsigned alert;
	int32_t y;
	int32_t x;

	y = cloud_view.menu_y + cloud_view.cursor;
	cloud_text(cloud_view.menu_x + CLOUD_PADDING, y, CLOUD_ROW, CLOUD_WIDTH - 2 * CLOUD_PADDING - CLOUD_SWITCH_WIDTH - 12, SIZE_TITLE, CLOUD_DARK, kl_tr("Cloud Storage Sync"));

	kwl_online_bar_panel_state(&usable, &on, &alert, NULL, 0U);
	x = cloud_view.menu_x + CLOUD_WIDTH - CLOUD_PADDING - CLOUD_SWITCH_WIDTH;
	element = cloud_add(CLOUD_SWITCH_FACE, x, y + (CLOUD_ROW - CLOUD_SWITCH_HEIGHT) / 2, CLOUD_SWITCH_WIDTH, CLOUD_SWITCH_HEIGHT);
	if (element != NULL) {
		element->on = on;
		element->style = usable;
	}

	if (usable != 0U)
		cloud_hit(KWL_CLOUD_SWITCH, x - 8, y, CLOUD_SWITCH_WIDTH + 16, CLOUD_ROW, "", "", "", 1U);
	cloud_view.cursor += CLOUD_ROW;
}

/* Builds one account's row: its badge, service and address, and under them always its state now. */
static void
cloud_build_account(
	struct kwl_server *server,
	const struct kl_backend_online_account *account)
{
	const struct kl_backend_online_account_info *info;
	struct cloud_element *element;
	const char *button;
	const char *letter;
	char state[160];
	unsigned tone;
	unsigned extra;
	int32_t y;
	int32_t left;
	int32_t width;
	int32_t right;

	y = cloud_view.menu_y + cloud_view.cursor;
	left = cloud_view.menu_x + CLOUD_PADDING;
	right = cloud_view.menu_x + CLOUD_WIDTH - CLOUD_PADDING;

	/* The badge: the service's initial on its colour. */
	tone = CLOUD_MICROSOFT;
	letter = "O";
	if (account->service == KL_ONLINE_SERVICE_GOOGLE) {
		tone = CLOUD_GOOGLE;
		letter = "G";
	}

	element = cloud_add(CLOUD_BADGE, left, y + (CLOUD_ACCOUNT - 26) / 2, 26, 26);
	if (element != NULL) {
		element->tone = tone;
		(void)snprintf(element->text, sizeof(element->text), "%s", letter);
	}

	/* The service and the address. */
	info = cloud_info_of(account->id);
	button = NULL;
	cloud_account_problem(account, info, state, sizeof(state), &button);
	width = right - left - 36;
	if (button != NULL)
		width -= 100;
	cloud_text(left + 36, y + 5, 22, width, SIZE_BAR, CLOUD_DARK, cloud_service_name(account));
	cloud_text_middle(server, left + 36, y + 25, 20, width, SIZE_BAR, CLOUD_SOFT, account->address);

	/* Its state: a problem, or else what it does or when it last synced. */
	tone = CLOUD_RED;
	extra = CLOUD_EXTRA_NONE;
	if (state[0] == '\0') {
		tone = CLOUD_SOFT;
		extra = cloud_account_state(info, state, sizeof(state));
	}
	cloud_text(left + 36, y + 45, 20, width, SIZE_BAR, tone, state);

	if (button != NULL)
		(void)cloud_button(server, right, y, CLOUD_ACCOUNT, button, CLOUD_STYLE_PLAIN, KWL_CLOUD_SIGN_IN, account->id, "");
	cloud_view.cursor += CLOUD_ACCOUNT;

	/* The bar or the note under the state, which makes the account's row taller. */
	cloud_build_account_extra(info, extra, y + CLOUD_ACCOUNT - 2, left + 36, width);
}

/* Builds what stands under an account's state (an enum cloud_extra) at y, and makes room for it. */
static void
cloud_build_account_extra(
	const struct kl_backend_online_account_info *info,
	unsigned extra,
	int32_t y,
	int32_t x,
	int32_t width)
{
	struct cloud_element *element;

	/* The thin bar of a list whose whole is known, filled to its percent. */
	if (extra == CLOUD_EXTRA_BAR) {
		element = cloud_add(CLOUD_PROGRESS, x, y, width, 5);
		if (element != NULL)
			element->fraction = (float)info->work.list_percent / 100.0f;
		cloud_view.cursor += CLOUD_BAR_ROOM;
		return;
	}

	/* The note of a first list: what is not there yet has not been deleted. */
	if (extra == CLOUD_EXTRA_NOTE) {
		cloud_text(x, y, CLOUD_LINE, width, SIZE_BAR, CLOUD_SOFT, kl_tr("Some files do not appear until this finishes."));
		cloud_view.cursor += CLOUD_NOTE_ROOM;
	}
}

/* Builds the files that could not be synced: the heading with "try all", the rows and how many more. */
static void
cloud_build_failed(
	struct kwl_server *server,
	unsigned limit)
{
	const struct kl_backend_online_file *file;
	const struct cloud_failure *failure;
	char heading[160];
	char number[16];
	char said[160];
	unsigned total;
	unsigned shown;
	unsigned index;
	int32_t y;
	int32_t left;
	int32_t right;
	int32_t width;

	total = cloud_section_total(KL_BACKEND_ONLINE_SECTION_FAILED);
	if (total == 0U)
		return;

	cloud_rule();
	y = cloud_view.menu_y + cloud_view.cursor;
	left = cloud_view.menu_x + CLOUD_PADDING;
	right = cloud_view.menu_x + CLOUD_WIDTH - CLOUD_PADDING;
	(void)snprintf(number, sizeof(number), "%u", total);
	(void)kl_tr_format(heading, sizeof(heading), kl_tr("Files that could not be synced: {1}"), number, (const char *)NULL);
	cloud_text(left, y, CLOUD_ROW, 220, SIZE_BAR, CLOUD_SOFT, heading);
	width = glass_text_width(server, SIZE_BAR, kl_tr("Try all again"));
	cloud_text(right - width, y, CLOUD_ROW, width + 2, SIZE_BAR, CLOUD_ACCENT, kl_tr("Try all again"));
	cloud_hit(KWL_CLOUD_AGAIN_ALL, right - width - 8, y, width + 16, CLOUD_ROW, "", "", "", 1U);
	cloud_view.cursor += CLOUD_ROW;

	/* A refusal of "try all" is said under the heading. */
	failure = NULL;
	for (index = 0; index < cloud_view.account_count && failure == NULL; index++)
		failure = cloud_failure_of(cloud_view.accounts[index].id, "");
	if (failure != NULL) {
		cloud_error_text(failure->error, failure->word, said, sizeof(said));
		cloud_text(left, cloud_view.menu_y + cloud_view.cursor, CLOUD_LINE, right - left, SIZE_BAR, CLOUD_RED, said);
		cloud_view.cursor += CLOUD_LINE;
	}

	shown = 0U;
	for (index = 0; index < limit; index++) {
		file = cloud_section_item(KL_BACKEND_ONLINE_SECTION_FAILED, index);
		if (file == NULL)
			break;
		cloud_build_failed_row(server, file);
		shown++;
	}

	if (total > shown)
		cloud_more_row(total - shown);
}

/* Builds one failed file's row: its name and reason, one button, and the chevron to its page. */
static void
cloud_build_failed_row(
	struct kwl_server *server,
	const struct kl_backend_online_file *file)
{
	const struct cloud_failure *failure;
	const char *label;
	char name[192];
	char reason[192];
	unsigned action;
	unsigned sent;
	unsigned tone;
	int32_t y;
	int32_t left;
	int32_t right;
	int32_t button_left;
	int32_t width;
	int differs;

	y = cloud_view.menu_y + cloud_view.cursor;
	left = cloud_view.menu_x + CLOUD_PADDING;
	right = cloud_view.menu_x + CLOUD_WIDTH - CLOUD_PADDING;
	sent = cloud_is_sent(file->account, file->key);

	/* The chevron to the file's page. */
	cloud_text(right - 10, y, CLOUD_ROW, 12, SIZE_TITLE, CLOUD_DARK, "\xe2\x80\xba");
	cloud_hit(KWL_CLOUD_DETAIL, right - 16, y, 22, CLOUD_ROW, file->account, file->key, "", 0U);

	/* The one button: renaming for a name, else starting over; none while waiting. */
	label = NULL;
	action = KWL_CLOUD_AGAIN;
	differs = strcmp(file->word, "name");
	if (differs == 0 && (file->can & KL_BACKEND_ONLINE_CAN_RENAME) != 0U) {
		label = kl_tr("Rename");
		action = KWL_CLOUD_RENAME;
	} else if ((file->can & KL_BACKEND_ONLINE_CAN_RETRY) != 0U) {
		label = kl_tr("Try Again");
	}

	button_left = right - 18;
	if (label != NULL && sent == 0U)
		button_left = cloud_button(server, right - 18, y, CLOUD_ROW, label, CLOUD_STYLE_PLAIN, action, file->account, file->key);

	/* The name over the reason, faded while a request waits; a refusal replaces the reason. */
	width = button_left - 8 - left;
	cloud_file_name(file, name, sizeof(name));
	tone = CLOUD_DARK;
	if (sent != 0U)
		tone = CLOUD_SOFT;
	cloud_text_middle(server, left, y + 2, 22, width, SIZE_BAR, tone, name);
	cloud_reason(file, reason, sizeof(reason));
	failure = cloud_failure_of(file->account, file->key);
	if (failure != NULL)
		cloud_error_text(failure->error, failure->word, reason, sizeof(reason));
	tone = CLOUD_RED;
	if (sent != 0U)
		tone = CLOUD_SOFT;
	cloud_text(left, y + 22, 20, width, SIZE_BAR, tone, reason);
	cloud_hit(KWL_CLOUD_DETAIL, left - 6, y, button_left - left, CLOUD_ROW, file->account, file->key, "", 1U);
	cloud_view.cursor += CLOUD_ROW;
}

/* Builds the files being synced: those sent, then those fetched, each under its heading, and how many more. */
static void
cloud_build_moving(
	struct kwl_server *server,
	unsigned limit)
{
	const struct kl_backend_online_work *work;
	unsigned total;
	unsigned shown;

	/* Nothing listed and nothing counted: no part for them. */
	total = cloud_section_total(KL_BACKEND_ONLINE_SECTION_MOVING);
	work = &cloud_view.status.work;
	if (total == 0U && work->up_all <= 0 && work->down_all <= 0)
		return;

	/* The two ways, sharing the rows that fit. */
	cloud_rule();
	shown = cloud_build_moving_way(server, KWL_CLOUD_WAY_UP, limit);
	shown += cloud_build_moving_way(server, KWL_CLOUD_WAY_DOWN, limit - shown);

	/* The rows left out are counted once, at the end. */
	if (total > shown)
		cloud_more_row(total - shown);
}

/*
 * Builds one way's heading and at most room of its files' rows (way is
 * KWL_CLOUD_WAY_UP or KWL_CLOUD_WAY_DOWN).  A way with no count and no file
 * has no heading.  Returns the rows built.
 */
static unsigned
cloud_build_moving_way(
	struct kwl_server *server,
	unsigned way,
	unsigned room)
{
	const struct kl_backend_online_work *work;
	const struct kl_backend_online_file *file;
	char heading[160];
	unsigned up;
	unsigned found;
	unsigned shown;
	unsigned index;
	int64_t all;

	/* What the daemon counts for this way. */
	work = &cloud_view.status.work;
	up = 1U;
	all = work->up_all;
	if (way == KWL_CLOUD_WAY_DOWN) {
		up = 0U;
		all = work->down_all;
	}

	/* The files of the daemon's list that go this way. */
	found = 0U;
	for (index = 0U;; index++) {
		file = cloud_section_item(KL_BACKEND_ONLINE_SECTION_MOVING, index);
		if (file == NULL)
			break;
		if (file->up == up)
			found++;
	}

	if (all <= 0 && found == 0U)
		return 0U;

	/* The heading says how far the way is, in the row's words of the status panel. */
	kwl_cloud_way_words(work, way, 0U, heading, sizeof(heading));
	cloud_text(cloud_view.menu_x + CLOUD_PADDING, cloud_view.menu_y + cloud_view.cursor, CLOUD_HEADER, CLOUD_WIDTH - 2 * CLOUD_PADDING, SIZE_BAR, CLOUD_SOFT, heading);
	cloud_view.cursor += CLOUD_HEADER;

	/* The rows that fit. */
	shown = 0U;
	for (index = 0U; shown < room; index++) {
		file = cloud_section_item(KL_BACKEND_ONLINE_SECTION_MOVING, index);
		if (file == NULL)
			break;
		if (file->up != up)
			continue;
		cloud_build_moving_row(server, file);
		shown++;
	}

	/* Succeeded: the rows of this way. */
	return shown;
}

/* Builds one file being synced: name, direction and bytes, and a bar or what it waits behind. */
static void
cloud_build_moving_row(
	struct kwl_server *server,
	const struct kl_backend_online_file *file)
{
	struct cloud_element *element;
	char name[192];
	char done[32];
	char all[32];
	char amount[96];
	char behind[224];
	const char *arrow;
	int32_t y;
	int32_t left;
	int32_t right;
	int32_t width;

	y = cloud_view.menu_y + cloud_view.cursor;
	left = cloud_view.menu_x + CLOUD_PADDING;
	right = cloud_view.menu_x + CLOUD_WIDTH - CLOUD_PADDING;

	/* The bytes at the right, with the direction. */
	arrow = "\xe2\x86\x93";
	if (file->up != 0U)
		arrow = "\xe2\x86\x91";
	cloud_bytes(file->done, done, sizeof(done));
	cloud_bytes(file->total, all, sizeof(all));
	(void)snprintf(amount, sizeof(amount), "%s %s / %s", arrow, done, all);
	width = glass_text_width(server, SIZE_BAR, amount);
	cloud_text(right - width, y + 4, 20, width + 2, SIZE_BAR, CLOUD_SOFT, amount);

	cloud_file_name(file, name, sizeof(name));
	cloud_text_middle(server, left, y + 4, 20, right - width - 10 - left, SIZE_BAR, CLOUD_DARK, name);

	/* A change waiting behind another says so instead of a bar. */
	if (file->behind[0] != '\0') {
		(void)kl_tr_format(behind, sizeof(behind), kl_tr("Waiting for {1} first"), file->behind, (const char *)NULL);
		cloud_text(left, y + 22, 18, right - left, SIZE_BAR, CLOUD_SOFT, behind);
	} else {
		element = cloud_add(CLOUD_PROGRESS, left, y + 30, right - left, 5);
		if (element != NULL && file->total > 0)
			element->fraction = (float)((double)file->done / (double)file->total);
	}

	cloud_view.cursor += CLOUD_MOVING;
}

/* Builds the files synced lately; a restored file's row opens its folder. */
static void
cloud_build_recent(
	struct kwl_server *server,
	unsigned limit)
{
	const struct kl_backend_online_file *file;
	char name[192];
	char when[32];
	char right_text[96];
	unsigned total;
	unsigned index;
	unsigned restored;
	int32_t y;
	int32_t left;
	int32_t right;
	int32_t width;
	int32_t height;
	int differs;

	total = cloud_section_total(KL_BACKEND_ONLINE_SECTION_RECENT);
	if (total == 0U || limit == 0U)
		return;

	cloud_rule();
	left = cloud_view.menu_x + CLOUD_PADDING;
	right = cloud_view.menu_x + CLOUD_WIDTH - CLOUD_PADDING;
	cloud_text(left, cloud_view.menu_y + cloud_view.cursor, CLOUD_HEADER, 260, SIZE_BAR, CLOUD_SOFT, kl_tr("Recently synced files"));
	cloud_view.cursor += CLOUD_HEADER;

	for (index = 0; index < limit; index++) {
		file = cloud_section_item(KL_BACKEND_ONLINE_SECTION_RECENT, index);
		if (file == NULL)
			break;
		y = cloud_view.menu_y + cloud_view.cursor;

		/* The time, after the direction, or what happened. */
		cloud_clock(file->time, "%H:%M", when, sizeof(when));
		restored = 0U;
		differs = strcmp(file->kind, "restored");
		if (differs == 0)
			restored = 1U;
		(void)snprintf(right_text, sizeof(right_text), "\xe2\x86\x93 %s", when);
		differs = strcmp(file->kind, "up");
		if (differs == 0)
			(void)snprintf(right_text, sizeof(right_text), "\xe2\x86\x91 %s", when);
		differs = strcmp(file->kind, "removed");
		if (differs == 0)
			(void)snprintf(right_text, sizeof(right_text), "%s %s", kl_tr("Removed"), when);
		if (restored != 0U)
			(void)snprintf(right_text, sizeof(right_text), "%s", kl_tr("Restored file"));

		height = CLOUD_RECENT;
		if (restored != 0U)
			height = CLOUD_ROW;
		width = glass_text_width(server, SIZE_BAR, right_text);
		cloud_text(right - width, y, height, width + 2, SIZE_BAR, CLOUD_SOFT, right_text);
		cloud_file_name(file, name, sizeof(name));
		cloud_text_middle(server, left, y, height, right - width - 10 - left, SIZE_BAR, CLOUD_DARK, name);
		if (restored != 0U)
			cloud_hit(KWL_CLOUD_OPEN_FOLDER, left - 6, y, right - left + 12, height, file->account, file->key, file->place, 1U);
		cloud_view.cursor += height;
	}
}

/*
 * Builds one file's page: back, its name and place, why it could not be
 * synced and what helps, then the buttons, the name field or the question,
 * and the details the service gave.
 */
static void
cloud_build_detail(
	struct kwl_server *server,
	const struct kl_backend_online_file *file,
	unsigned detail_lines)
{
	const struct cloud_failure *failure;
	const struct ol_word *word;
	const char *service;
	char line[256];
	char name[192];
	char said[160];
	char size[32];
	char number[16];
	unsigned index;
	unsigned sent;
	unsigned moved;
	int32_t left;
	int32_t width;
	int32_t y;

	left = cloud_view.menu_x + CLOUD_PADDING;
	width = CLOUD_WIDTH - 2 * CLOUD_PADDING;

	/* Back to the lists. */
	y = cloud_view.menu_y + cloud_view.cursor;
	(void)snprintf(line, sizeof(line), "\xe2\x80\xb9 %s", kl_tr("Back"));
	cloud_text(left, y, CLOUD_ROW, 120, SIZE_BAR, CLOUD_ACCENT, line);
	cloud_hit(KWL_CLOUD_BACK, left - 6, y, 96, CLOUD_ROW, "", "", "", 1U);
	cloud_view.cursor += CLOUD_ROW;

	/* A moved file says only where to, even while an older list still has it. */
	moved = 0U;
	if (cloud_view.moved_path[0] != '\0' &&
	    strcmp(cloud_view.moved_account, cloud_view.detail_account) == 0 &&
	    strcmp(cloud_view.moved_key, cloud_view.detail_key) == 0)
		moved = 1U;
	if (file == NULL || moved != 0U) {
		(void)kl_tr_format(line, sizeof(line), kl_tr("Moved to \"{1}\""), cloud_view.moved_path, (const char *)NULL);
		cloud_paragraph(server, CLOUD_DARK, line);
		cloud_view.cursor += 6;
		cloud_wide_button(kl_tr("Open"), CLOUD_STYLE_PLAIN, KWL_CLOUD_OPEN_FOLDER, "", "");
		(void)snprintf(cloud_view.hits[cloud_view.hit_count - 1U].path, sizeof(cloud_view.hits[0].path), "%s", cloud_view.moved_path);
		return;
	}

	/* The name, then the service, the folder and the size. */
	cloud_file_name(file, name, sizeof(name));
	cloud_text_middle(server, left, cloud_view.menu_y + cloud_view.cursor, 24, width, SIZE_TITLE, CLOUD_DARK, name);
	cloud_view.cursor += 24;
	service = "";
	for (index = 0; index < cloud_view.account_count; index++) {
		if (strcmp(cloud_view.accounts[index].id, file->account) == 0)
			service = cloud_service_name(&cloud_view.accounts[index]);
	}

	cloud_bytes(file->size, size, sizeof(size));
	(void)snprintf(line, sizeof(line), "%s / %s - %s", service, file->place, size);
	cloud_text_middle(server, left, cloud_view.menu_y + cloud_view.cursor, CLOUD_LINE, width, SIZE_BAR, CLOUD_SOFT, line);
	cloud_view.cursor += CLOUD_LINE + 6;

	/* Why, and what helps. */
	cloud_reason(file, said, sizeof(said));
	cloud_paragraph(server, CLOUD_RED, said);
	word = ol_word_find(file->word);
	if (word->next[0] != '\0')
		cloud_paragraph(server, CLOUD_DARK, kl_tr(word->next));
	if (file->count > 1U) {
		(void)snprintf(number, sizeof(number), "%u", (unsigned)file->count);
		(void)kl_tr_format(line, sizeof(line), kl_tr("{1} items"), number, (const char *)NULL);
		cloud_paragraph(server, CLOUD_SOFT, line);
	}

	if (file->trying != 0U)
		cloud_paragraph(server, CLOUD_SOFT, kl_tr("Retrying automatically."));

	/* The last request's refusal. */
	failure = cloud_failure_of(file->account, file->key);
	if (failure != NULL) {
		cloud_error_text(failure->error, failure->word, said, sizeof(said));
		cloud_paragraph(server, CLOUD_RED, said);
	}

	cloud_view.cursor += 6;
	sent = cloud_is_sent(file->account, file->key);
	if (cloud_view.view == CLOUD_VIEW_RENAME) {
		cloud_build_rename(server);
	} else if (cloud_view.view == CLOUD_VIEW_CONFIRM) {
		cloud_build_confirm(server, file);
	} else {
		cloud_build_actions(file, sent);
	}

	cloud_build_details(server, file, detail_lines);
}

/* Builds the buttons of what can be done with a file, faded while a request waits. */
static void
cloud_build_actions(
	const struct kl_backend_online_file *file,
	unsigned sent)
{
	unsigned style;

	if ((file->can & KL_BACKEND_ONLINE_CAN_RETRY) != 0U) {
		style = CLOUD_STYLE_PRIMARY;
		if (sent != 0U)
			style = CLOUD_STYLE_DIM;
		cloud_wide_button(kl_tr("Start Over"), style, KWL_CLOUD_AGAIN, file->account, file->key);
	}

	style = CLOUD_STYLE_PLAIN;
	if (sent != 0U)
		style = CLOUD_STYLE_DIM;
	if ((file->can & KL_BACKEND_ONLINE_CAN_RENAME) != 0U)
		cloud_wide_button(kl_tr("Rename..."), style, KWL_CLOUD_RENAME, file->account, file->key);
	if ((file->can & KL_BACKEND_ONLINE_CAN_MOVE) != 0U)
		cloud_wide_button(kl_tr("Move to a local folder"), style, KWL_CLOUD_MOVE, file->account, file->key);

	style = CLOUD_STYLE_DANGER;
	if (sent != 0U)
		style = CLOUD_STYLE_DIM;
	if ((file->can & KL_BACKEND_ONLINE_CAN_DISCARD) != 0U)
		cloud_wide_button(kl_tr("Discard Changes..."), style, KWL_CLOUD_DISCARD, file->account, file->key);
}

/* Builds the name field with its two buttons. */
static void
cloud_build_rename(
	struct kwl_server *server)
{
	struct cloud_element *element;
	int32_t left;
	int32_t right;
	int32_t y;
	int32_t width;

	left = cloud_view.menu_x + CLOUD_PADDING;
	right = cloud_view.menu_x + CLOUD_WIDTH - CLOUD_PADDING;
	y = cloud_view.menu_y + cloud_view.cursor;
	element = cloud_add(CLOUD_FIELD, left, y + 4, right - left, CLOUD_ROW - 8);
	if (element != NULL) {
		element->on = cloud_view.name_selected;
		(void)snprintf(element->text, sizeof(element->text), "%s", cloud_view.name_field);
	}

	cloud_view.cursor += CLOUD_ROW;

	y = cloud_view.menu_y + cloud_view.cursor;
	width = cloud_button(server, right, y, CLOUD_ROW, kl_tr("Change"), CLOUD_STYLE_PRIMARY, KWL_CLOUD_CHANGE, cloud_view.detail_account, cloud_view.detail_key);
	(void)cloud_button(server, width - 8, y, CLOUD_ROW, kl_tr("Cancel"), CLOUD_STYLE_PLAIN, KWL_CLOUD_CANCEL, cloud_view.detail_account, cloud_view.detail_key);
	cloud_view.cursor += CLOUD_ROW;
}

/* Builds the question before discarding, which says what is lost. */
static void
cloud_build_confirm(
	struct kwl_server *server,
	const struct kl_backend_online_file *file)
{
	char name[192];
	char line[320];
	char date[32];
	int32_t right;
	int32_t y;

	cloud_file_name(file, name, sizeof(name));
	(void)kl_tr_format(line, sizeof(line), kl_tr("Discard the changes to \"{1}\"?"), name, (const char *)NULL);
	cloud_paragraph(server, CLOUD_DARK, line);

	/* The service's version stays, or nothing does. */
	if (file->old > 0) {
		cloud_clock(file->old, "%Y-%m-%d", date, sizeof(date));
		(void)kl_tr_format(line, sizeof(line), kl_tr("It goes back to the version of {1}. Your changes on this computer are lost."), date, (const char *)NULL);
	} else {
		(void)snprintf(line, sizeof(line), "%s", kl_tr("This file is not kept anywhere."));
	}

	cloud_paragraph(server, CLOUD_DARK, line);

	right = cloud_view.menu_x + CLOUD_WIDTH - CLOUD_PADDING;
	y = cloud_view.menu_y + cloud_view.cursor;
	right = cloud_button(server, right, y, CLOUD_ROW, kl_tr("Discard"), CLOUD_STYLE_DANGER, KWL_CLOUD_CONFIRM_DISCARD, file->account, file->key);
	(void)cloud_button(server, right - 8, y, CLOUD_ROW, kl_tr("Cancel"), CLOUD_STYLE_PLAIN, KWL_CLOUD_CANCEL, file->account, file->key);
	cloud_view.cursor += CLOUD_ROW;
}

/* Builds the service's details with "Copy", as many lines as the limit. */
static void
cloud_build_details(
	struct kwl_server *server,
	const struct kl_backend_online_file *file,
	unsigned limit)
{
	const char *at;
	const char *end;
	struct cloud_element *element;
	char line[224];
	size_t length;
	unsigned lines;
	unsigned count;
	int32_t left;
	int32_t right;
	int32_t width;
	int32_t y;
	int32_t height;

	if (file->detail_lines[0] == '\0' || limit == 0U)
		return;

	/* How many lines show. */
	count = 0U;
	for (at = file->detail_lines; *at != '\0'; at++) {
		if (*at == '\n')
			count++;
	}

	if (at > file->detail_lines && at[-1] != '\n')
		count++;
	if (count > limit)
		count = limit;

	left = cloud_view.menu_x + CLOUD_PADDING;
	right = cloud_view.menu_x + CLOUD_WIDTH - CLOUD_PADDING;
	cloud_view.cursor += 6;
	height = CLOUD_ROW + (int32_t)count * CLOUD_LINE + 6;
	element = cloud_add(CLOUD_BOX, left, cloud_view.menu_y + cloud_view.cursor, right - left, height);
	if (element != NULL)
		element->tone = CLOUD_SOFT;

	/* The heading with "Copy". */
	y = cloud_view.menu_y + cloud_view.cursor;
	cloud_text(left + 10, y, CLOUD_ROW, 140, SIZE_BAR, CLOUD_DARK, kl_tr("Details"));
	width = glass_text_width(server, SIZE_BAR, kl_tr("Copy"));
	cloud_text(right - 10 - width, y, CLOUD_ROW, width + 2, SIZE_BAR, CLOUD_ACCENT, kl_tr("Copy"));
	cloud_hit(KWL_CLOUD_COPY, right - 18 - width, y, width + 16, CLOUD_ROW, file->account, file->key, "", 1U);
	cloud_view.cursor += CLOUD_ROW;

	/* The lines. */
	at = file->detail_lines;
	for (lines = 0U; lines < count; lines++) {
		end = strchr(at, '\n');
		length = strlen(at);
		if (end != NULL)
			length = (size_t)(end - at);
		if (length >= sizeof(line))
			length = sizeof(line) - 1U;
		memcpy(line, at, length);
		line[length] = '\0';
		cloud_text(left + 10, cloud_view.menu_y + cloud_view.cursor, CLOUD_LINE, right - left - 20, SIZE_BAR, CLOUD_SOFT, line);
		cloud_view.cursor += CLOUD_LINE;
		if (end == NULL)
			break;
		at = end + 1;
	}

	cloud_view.cursor += 6;
}

/* Adds a drawn thing; NULL when there is no room. */
static struct cloud_element *
cloud_add(
	unsigned kind,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	struct cloud_element *element;

	if (cloud_view.element_count >= CLOUD_ELEMENTS)
		return NULL;

	element = &cloud_view.elements[cloud_view.element_count++];
	memset(element, 0, sizeof(*element));
	element->kind = kind;
	element->x = x;
	element->y = y;
	element->width = width;
	element->height = height;
	element->size = SIZE_BAR;

	/* Succeeded: the thing to fill in. */
	return element;
}

/* Adds a line of text, centred in a band of a height. */
static void
cloud_text(
	int32_t x,
	int32_t y,
	int32_t height,
	int32_t width,
	enum glass_size size,
	unsigned tone,
	const char *text)
{
	struct cloud_element *element;

	element = cloud_add(CLOUD_TEXT, x, y, width, height);
	if (element == NULL)
		return;

	element->size = size;
	element->tone = tone;
	(void)snprintf(element->text, sizeof(element->text), "%s", text);
}

/* Adds a line of text that loses its middle when it does not fit. */
static void
cloud_text_middle(
	struct kwl_server *server,
	int32_t x,
	int32_t y,
	int32_t height,
	int32_t width,
	enum glass_size size,
	unsigned tone,
	const char *text)
{
	char fitted[224];

	cloud_middle_elide(server, size, text, width, fitted, sizeof(fitted));
	cloud_text(x, y, height, width, size, tone, fitted);
}

/* Adds a paragraph at the cursor, wrapped to the popup's width. */
static void
cloud_paragraph(
	struct kwl_server *server,
	unsigned tone,
	const char *text)
{
	char line[224];
	const char *at;
	size_t length;
	size_t fit;
	size_t space;
	unsigned lines;
	int32_t width;
	int32_t measured;

	width = CLOUD_WIDTH - 2 * CLOUD_PADDING;
	at = text;
	for (lines = 0U; lines < CLOUD_WRAP_LINES && *at != '\0'; lines++) {
		/* The longest start that fits, cut after a whole character. */
		length = strlen(at);
		if (length >= sizeof(line))
			length = sizeof(line) - 1U;
		fit = length;
		for (;;) {
			while (fit > 0U && ((unsigned char)at[fit] & 0xc0U) == 0x80U)
				fit--;
			memcpy(line, at, fit);
			line[fit] = '\0';
			measured = glass_text_width(server, SIZE_BAR, line);
			if (measured <= width || fit <= 1U)
				break;
			fit--;
		}

		/* Broken at a space when there is one, for words written apart. */
		if (at[fit] != '\0') {
			for (space = fit; space > fit / 2U; space--) {
				if (line[space - 1U] == ' ') {
					fit = space;
					line[fit] = '\0';
					break;
				}
			}
		}

		cloud_text(cloud_view.menu_x + CLOUD_PADDING, cloud_view.menu_y + cloud_view.cursor, CLOUD_LINE, width, SIZE_BAR, tone, line);
		cloud_view.cursor += CLOUD_LINE;
		at += fit;
		while (*at == ' ')
			at++;
	}
}

/* Adds a separating line at the cursor. */
static void
cloud_rule(
	void)
{
	(void)cloud_add(CLOUD_RULE, cloud_view.menu_x + CLOUD_PADDING, cloud_view.menu_y + cloud_view.cursor + CLOUD_SEPARATOR / 2, CLOUD_WIDTH - 2 * CLOUD_PADDING, 1);
	cloud_view.cursor += CLOUD_SEPARATOR;
}

/* Adds a place a press or the keyboard acts on. */
static void
cloud_hit(
	unsigned action,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height,
	const char *account,
	const char *key,
	const char *path,
	unsigned focusable)
{
	struct kwl_cloud_hit *hit;

	if (cloud_view.hit_count >= CLOUD_HITS)
		return;

	hit = &cloud_view.hits[cloud_view.hit_count++];
	memset(hit, 0, sizeof(*hit));
	hit->action = action;
	hit->x = x;
	hit->y = y;
	hit->width = width;
	hit->height = height;
	hit->focusable = focusable;
	(void)snprintf(hit->account, sizeof(hit->account), "%s", account);
	(void)snprintf(hit->key, sizeof(hit->key), "%s", key);
	(void)snprintf(hit->path, sizeof(hit->path), "%s", path);
}

/* Adds a small button ending at right in a row; returns its left edge. */
static int32_t
cloud_button(
	struct kwl_server *server,
	int32_t right,
	int32_t y,
	int32_t row,
	const char *label,
	unsigned style,
	unsigned action,
	const char *account,
	const char *key)
{
	struct cloud_element *element;
	int32_t width;
	int32_t x;

	width = glass_text_width(server, SIZE_BAR, label) + 24;
	if (width < 64)
		width = 64;
	x = right - width;

	element = cloud_add(CLOUD_BUTTON_FACE, x, y + (row - CLOUD_BUTTON) / 2, width, CLOUD_BUTTON);
	if (element != NULL) {
		element->style = style;
		(void)snprintf(element->text, sizeof(element->text), "%s", label);
	}

	cloud_hit(action, x, y, width, row, account, key, "", 1U);

	/* Succeeded: where the button starts. */
	return x;
}

/* Adds a button as wide as the popup at the cursor; a faded one takes no press. */
static void
cloud_wide_button(
	const char *label,
	unsigned style,
	unsigned action,
	const char *account,
	const char *key)
{
	struct cloud_element *element;
	int32_t x;
	int32_t width;
	int32_t y;

	x = cloud_view.menu_x + CLOUD_PADDING;
	width = CLOUD_WIDTH - 2 * CLOUD_PADDING;
	y = cloud_view.menu_y + cloud_view.cursor;
	element = cloud_add(CLOUD_BUTTON_FACE, x, y + 3, width, CLOUD_WIDE_BUTTON - 6);
	if (element != NULL) {
		element->style = style;
		(void)snprintf(element->text, sizeof(element->text), "%s", label);
	}

	if (style != CLOUD_STYLE_DIM)
		cloud_hit(action, x, y, width, CLOUD_WIDE_BUTTON, account, key, "", 1U);
	cloud_view.cursor += CLOUD_WIDE_BUTTON;
}

/* Finds a file by account and key; NULL when the lists no longer have it. */
static const struct kl_backend_online_file *
cloud_find(
	const char *account,
	const char *key)
{
	const struct kl_backend_online_file *file;
	unsigned index;

	for (index = 0; index < cloud_view.files.count; index++) {
		file = &cloud_view.files.items[index];
		if (file->section == KL_BACKEND_ONLINE_SECTION_RECENT)
			continue;
		if (strcmp(file->account, account) == 0 && strcmp(file->key, key) == 0)
			return file;
	}

	/* Not in the lists. */
	return NULL;
}

/* Counts the rows of a list that were received. */
static unsigned
cloud_count_section(
	unsigned section)
{
	unsigned count;
	unsigned index;

	count = 0U;
	for (index = 0; index < cloud_view.files.count; index++) {
		if (cloud_view.files.items[index].section == section)
			count++;
	}

	return count;
}

/* Gives a list's row by its place in the list; NULL past the end. */
static const struct kl_backend_online_file *
cloud_section_item(
	unsigned section,
	unsigned place)
{
	unsigned seen;
	unsigned index;

	seen = 0U;
	for (index = 0; index < cloud_view.files.count; index++) {
		if (cloud_view.files.items[index].section != section)
			continue;
		if (seen == place)
			return &cloud_view.files.items[index];
		seen++;
	}

	/* Past the list. */
	return NULL;
}

/* Gives how many files a list has at the daemon, at least as many as were received. */
static unsigned
cloud_section_total(
	unsigned section)
{
	unsigned total;
	unsigned count;

	total = cloud_view.files.recent_total;
	if (section == KL_BACKEND_ONLINE_SECTION_FAILED)
		total = cloud_view.files.failed_total;
	if (section == KL_BACKEND_ONLINE_SECTION_MOVING)
		total = cloud_view.files.moving_total;

	count = cloud_count_section(section);
	if (count > total)
		total = count;
	return total;
}

/* Adds the row that says how many more there are, which opens the whole list. */
static void
cloud_more_row(
	unsigned hidden)
{
	char number[16];
	char line[96];
	int32_t y;

	y = cloud_view.menu_y + cloud_view.cursor;
	(void)snprintf(number, sizeof(number), "%u", hidden);
	(void)kl_tr_format(line, sizeof(line), kl_tr("{1} more"), number, (const char *)NULL);
	cloud_text(cloud_view.menu_x + CLOUD_PADDING, y, CLOUD_ROW, 240, SIZE_BAR, CLOUD_ACCENT, line);
	cloud_hit(KWL_CLOUD_MORE, cloud_view.menu_x + CLOUD_PADDING - 6, y, CLOUD_WIDTH - 2 * CLOUD_PADDING + 12, CLOUD_ROW, "", "", "", 1U);
	cloud_view.cursor += CLOUD_ROW;
}

/* Gives a file's name; one the daemon could not name is said by its key's number. */
static void
cloud_file_name(
	const struct kl_backend_online_file *file,
	char *name,
	size_t room)
{
	const char *number;

	if (file->name[0] != '\0') {
		(void)snprintf(name, room, "%s", file->name);
		return;
	}

	number = strchr(file->key, ':');
	if (number != NULL) {
		number++;
	} else {
		number = file->key;
	}

	(void)kl_tr_format(name, room, kl_tr("A file with no known name {1}"), number, (const char *)NULL);
}

/* Gives a file's reason in words; one not known says the reply was not expected. */
static void
cloud_reason(
	const struct kl_backend_online_file *file,
	char *reason,
	size_t room)
{
	const struct ol_word *word;

	word = ol_word_find(file->word);
	(void)snprintf(reason, room, "%s", kl_tr(word->reason));
}

/* Gives the words for a request the daemon refused. */
static void
cloud_error_text(
	int error,
	const char *word,
	char *text,
	size_t room)
{
	const struct ol_word *known;
	const char *said;

	/* The daemon's reason word, when it gave one. */
	if (word[0] != '\0') {
		known = ol_word_find(word);
		(void)snprintf(text, room, "%s", kl_tr(known->reason));
		return;
	}

	said = kl_tr("The request failed.");
	if (error == EBUSY)
		said = kl_tr("This item is still in use.");
	if (error == ENOTCONN)
		said = kl_tr("Sync is not running");
	if (error == ENOSPC)
		said = kl_tr("This computer is out of storage.");
	if (error == EEXIST)
		said = kl_tr("This name is already used.");
	(void)snprintf(text, room, "%s", said);
}

/* Finds the refusal kept for a file, NULL when none. */
static const struct cloud_failure *
cloud_failure_of(
	const char *account,
	const char *key)
{
	const struct cloud_failure *failure;
	unsigned index;

	/* The newest one kept says the last word. */
	for (index = CLOUD_FAILURES; index > 0U; index--) {
		failure = &cloud_view.failures[index - 1U];
		if (failure->active == 0U)
			continue;
		if (strcmp(failure->account, account) == 0 && strcmp(failure->key, key) == 0)
			return failure;
	}

	return NULL;
}

/* Tells whether a request for a file (or for all of an account's) is waiting for its answer. */
static unsigned
cloud_is_sent(
	const char *account,
	const char *key)
{
	const struct cloud_sent *sent;
	unsigned index;

	for (index = 0; index < CLOUD_SENT; index++) {
		sent = &cloud_view.sent[index];
		if (sent->active == 0U || strcmp(sent->account, account) != 0)
			continue;
		if (sent->key[0] == '\0' || strcmp(sent->key, key) == 0)
			return 1U;
	}

	return 0U;
}

/* Gives the service's name of an account's storage. */
static const char *
cloud_service_name(
	const struct kl_backend_online_account *account)
{
	if (account->service == KL_ONLINE_SERVICE_GOOGLE)
		return kl_tr("Google Drive");

	return "OneDrive";
}

/* Says what an account needs, empty when nothing, and the button that helps. */
static void
cloud_account_problem(
	const struct kl_backend_online_account *account,
	const struct kl_backend_online_account_info *info,
	char *text,
	size_t room,
	const char **button)
{
	const struct ol_word *word;
	const char *phase;
	unsigned offline;
	unsigned unanswered;

	text[0] = '\0';
	*button = NULL;
	phase = "";
	if (info != NULL)
		phase = info->phase;

	if (account->sign_in != 0 || strcmp(phase, "sign_in") == 0) {
		(void)snprintf(text, room, "%s", kl_tr("Sign in again"));
		*button = kl_tr("Sign in");
		return;
	}

	/* A stopped account says that it is off, not what it met before. */
	if (info != NULL && info->paused != 0)
		return;

	word = NULL;
	if (strcmp(phase, "denied") == 0)
		word = ol_word_find("denied");
	if (strcmp(phase, "full") == 0)
		word = ol_word_find("full");
	if (strcmp(phase, "broken") == 0)
		word = ol_word_find("damaged");
	/*
	 * Being offline, and a list or a first round that waits for the
	 * service's answer, are no warnings: the account's state says them.
	 */
	if (word == NULL && info != NULL) {
		offline = cloud_account_offline(info);
		unanswered = cloud_account_unanswered(info);
		if (offline != 0U)
			return;
		if (unanswered != 0U && (info->work.listing != 0U || info->last == 0))
			return;
	}

	if (info != NULL && info->error[0] != '\0')
		word = ol_word_find(info->error);
	if (word != NULL) {
		(void)snprintf(text, room, "%s", kl_tr(word->reason));
		*button = kl_tr("Settings");
	}
}

/* Tells whether an account is without a connection (1) or not (0). */
static unsigned
cloud_account_offline(
	const struct kl_backend_online_account_info *info)
{
	int compared;

	/* The phase says so while nothing runs. */
	compared = strcmp(info->phase, "offline");
	if (compared == 0)
		return 1U;

	/* A round that met it for one part of the account leaves only the word. */
	compared = strcmp(info->error, "offline");
	if (compared == 0)
		return 1U;

	/* Succeeded: it has its connection. */
	return 0U;
}

/* Tells whether an account waits for an answer of the service that did not come (1) or not (0). */
static unsigned
cloud_account_unanswered(
	const struct kl_backend_online_account_info *info)
{
	int compared;

	/* Only a waiting account waits; another keeps the word of a trouble it met. */
	compared = strcmp(info->phase, "waiting");
	if (compared != 0)
		return 0U;

	compared = strcmp(info->error, "service");
	if (compared != 0)
		return 0U;

	/* Succeeded: it waits for the answer. */
	return 1U;
}

/*
 * Says what an account without a warning does now, or when it last synced,
 * in the first of these that holds; never empty.  Returns what stands under
 * the words (an enum cloud_extra).
 */
static unsigned
cloud_account_state(
	const struct kl_backend_online_account_info *info,
	char *text,
	size_t room)
{
	char number[32];
	unsigned waiting;
	unsigned syncing;
	unsigned preparing;
	unsigned held;
	unsigned stopped;
	unsigned offline;
	unsigned unanswered;
	unsigned shown_busy;
	int compared;

	/* The daemon has not taken the account up. */
	if (info == NULL) {
		(void)snprintf(text, room, "%s", kl_tr("Getting ready"));
		return CLOUD_EXTRA_NONE;
	}

	/* Names the phases the words depend on, and whether a check has gone on long enough to be shown. */
	waiting = 0U;
	compared = strcmp(info->phase, "waiting");
	if (compared == 0)
		waiting = 1U;
	syncing = 0U;
	compared = strcmp(info->phase, "syncing");
	if (compared == 0)
		syncing = 1U;
	shown_busy = kwl_online_bar_shown_busy();

	/*
	 * An account that never finished a round prepares: while the daemon
	 * reads its own record of it, and during the first moment of a first
	 * check, as the status panel's row says it.
	 */
	preparing = 0U;
	if (info->last == 0 && info->paused == 0 && info->work.listing == 0U) {
		if (waiting != 0U && info->error[0] == '\0')
			preparing = 1U;
		else if (syncing != 0U && shown_busy == 0U && info->work.up_all <= 0 && info->work.down_all <= 0)
			preparing = 1U;
	}

	if (preparing != 0U) {
		(void)snprintf(text, room, "%s", kl_tr("Getting ready"));
		return CLOUD_EXTRA_NONE;
	}

	/* The account is being removed from the daemon. */
	held = 0U;
	compared = strcmp(info->phase, "held");
	if (compared == 0)
		held = 1U;
	compared = strcmp(info->phase, "keeping");
	if (compared == 0)
		held = 1U;
	if (held != 0U) {
		(void)snprintf(text, room, "%s", kl_tr("Getting ready to remove"));
		return CLOUD_EXTRA_NONE;
	}

	/* The count of a list that stopped before it was through. */
	kwl_cloud_number(info->work.list_done, number, sizeof(number));

	/* Stopped by the user: what waits to be sent, else a list left unfinished. */
	stopped = 0U;
	compared = strcmp(info->phase, "paused");
	if (info->paused != 0 || compared == 0)
		stopped = 1U;
	if (stopped != 0U) {
		if (info->pending > 0U) {
			(void)snprintf(number, sizeof(number), "%u", info->pending);
			(void)kl_tr_format(text, room, kl_tr("Off - {1} changes waiting"), number, (const char *)NULL);
		} else if (info->work.listing != 0U) {
			(void)kl_tr_format(text, room, kl_tr("Off - the list is not complete ({1} items)"), number, (const char *)NULL);
		} else {
			(void)snprintf(text, room, "%s", kl_tr("Off"));
		}

		return CLOUD_EXTRA_NONE;
	}

	/* Nothing moves without a connection. */
	offline = cloud_account_offline(info);
	if (offline != 0U) {
		if (info->work.listing != 0U) {
			(void)kl_tr_format(text, room, kl_tr("Offline - the list is not complete ({1} items)"), number, (const char *)NULL);
		} else {
			(void)snprintf(text, room, "%s", kl_tr("Offline"));
		}

		return CLOUD_EXTRA_NONE;
	}

	/* The service gave no answer: a list waits for it, or a first round tries again. */
	unanswered = cloud_account_unanswered(info);
	if (unanswered != 0U && info->work.listing != 0U) {
		(void)kl_tr_format(text, room, kl_tr("Waiting for the service ({1} items so far)"), number, (const char *)NULL);
		return CLOUD_EXTRA_NONE;
	}
	if (unanswered != 0U && info->last == 0) {
		(void)snprintf(text, room, "%s", kl_tr("Trying again"));
		return CLOUD_EXTRA_NONE;
	}

	/* A list under way: its bar when the whole is known, else the note on a first list. */
	if (info->work.listing != 0U) {
		kwl_cloud_list_words(&info->work, 0U, text, room);
		if (info->work.list_percent >= 0)
			return CLOUD_EXTRA_BAR;
		if (info->work.first != 0U)
			return CLOUD_EXTRA_NOTE;
		return CLOUD_EXTRA_NONE;
	}

	/*
	 * Files or changes under way (the headings below count them), or a
	 * check that has gone on long enough to be shown.  The daemon counts the
	 * refused changes among the pending ones; those do not wait to be sent.
	 */
	if (info->work.up_all > 0 || info->work.down_all > 0 || info->pending > info->blocked ||
	    (syncing != 0U && shown_busy != 0U)) {
		(void)snprintf(text, room, "%s", kl_tr("Syncing..."));
		return CLOUD_EXTRA_NONE;
	}

	/* Nothing under way. */
	cloud_account_rest(info, text, room);
	return CLOUD_EXTRA_NONE;
}

/* Says what is left of an account at rest: the changes the service refused, else when it last synced. */
static void
cloud_account_rest(
	const struct kl_backend_online_account_info *info,
	char *text,
	size_t room)
{
	char number[16];
	char today[16];
	char when[16];
	int same;

	/* Only changes that the service refused are left. */
	if (info->blocked > 0U) {
		(void)snprintf(number, sizeof(number), "%u", info->blocked);
		(void)kl_tr_format(text, room, kl_tr("{1} items could not be synced"), number, (const char *)NULL);
		return;
	}

	/* A sync of today by its time, another day's by its date, as Settings says it. */
	(void)snprintf(text, room, "%s", kl_tr("Up to date"));
	cloud_clock(info->last, "%Y-%m-%d", when, sizeof(when));
	if (when[0] == '\0')
		return;
	cloud_clock((int64_t)time(NULL), "%Y-%m-%d", today, sizeof(today));
	same = strcmp(when, today);
	if (same == 0)
		cloud_clock(info->last, "%H:%M", when, sizeof(when));
	(void)kl_tr_format(text, room, kl_tr("Up to date \xc2\xb7 Last synced {1}"), when, (const char *)NULL);
}

/* Gives what the daemon says of an account, NULL when it says nothing. */
static const struct kl_backend_online_account_info *
cloud_info_of(
	const char *id)
{
	size_t index;

	for (index = 0; index < cloud_view.info_count; index++) {
		if (strcmp(cloud_view.infos[index].id, id) == 0)
			return &cloud_view.infos[index];
	}

	return NULL;
}

/* Writes a number of bytes in KB, MB or GB. */
static void
cloud_bytes(
	int64_t bytes,
	char *text,
	size_t room)
{
	double value;

	value = (double)bytes / 1000000000.0;
	if (bytes >= 1000000000) {
		(void)snprintf(text, room, "%.1f GB", value);
		return;
	}

	value = (double)bytes / 1000000.0;
	if (bytes >= 10000000) {
		(void)snprintf(text, room, "%.0f MB", value);
		return;
	}

	if (bytes >= 1000000) {
		(void)snprintf(text, room, "%.1f MB", value);
		return;
	}

	value = (double)bytes / 1000.0;
	(void)snprintf(text, room, "%.0f KB", value);
}

/* Writes a time of the user's clock in a format; nothing for no time. */
static void
cloud_clock(
	int64_t seconds,
	const char *format,
	char *text,
	size_t room)
{
	struct tm when;
	struct tm *broken;
	time_t at;
	size_t written;

	text[0] = '\0';
	if (seconds <= 0)
		return;

	at = (time_t)seconds;
	broken = localtime_r(&at, &when);
	if (broken == NULL)
		return;

	written = strftime(text, room, format, &when);
	if (written == 0U)
		text[0] = '\0';
}

/* Fits a text into a width by taking characters out of its middle, with an ellipsis. */
static void
cloud_middle_elide(
	struct kwl_server *server,
	enum glass_size size,
	const char *text,
	int32_t width,
	char *out,
	size_t room)
{
	size_t length;
	size_t head;
	size_t tail;
	size_t keep;
	int32_t measured;

	(void)snprintf(out, room, "%s", text);
	measured = glass_text_width(server, size, out);
	if (measured <= width)
		return;

	/* Fewer characters kept each turn, more at the start than at the end, whole characters only. */
	length = strlen(text);
	for (keep = length - 1U; keep > 0U; keep--) {
		head = keep - keep / 3U;
		tail = length - keep / 3U;
		while (head > 0U && ((unsigned char)text[head] & 0xc0U) == 0x80U)
			head--;
		while (tail < length && ((unsigned char)text[tail] & 0xc0U) == 0x80U)
			tail++;
		if (head + 3U + (length - tail) >= room)
			continue;
		memcpy(out, text, head);
		(void)snprintf(out + head, room - head, "\xe2\x80\xa6%s", text + tail);
		measured = glass_text_width(server, size, out);
		if (measured <= width)
			return;
	}
}

/* Gives a name the service takes in place of one it refused: the refused characters and the trailing dots and spaces go. */
static void
cloud_suggest_name(
	const char *name,
	char *out,
	size_t room)
{
	static const char refused[] = "\"*:<>?/\\|";
	const char *found;
	size_t length;
	size_t index;

	(void)snprintf(out, room, "%s", name);
	for (index = 0; out[index] != '\0'; index++) {
		found = strchr(refused, out[index]);
		if (found != NULL || (unsigned char)out[index] < 0x20U)
			out[index] = '_';
	}

	length = strlen(out);
	while (length > 0U && (out[length - 1U] == ' ' || out[length - 1U] == '.'))
		out[--length] = '\0';
}

/* Does what a place asks. */
static void
cloud_act(
	struct kwl_server *server,
	const struct kwl_cloud_hit *hit)
{
	const struct kl_backend_online_file *file;
	struct kwl_cloud_hit chosen;
	size_t index;
	int error;

	/* The place is copied: acting may lay the popup out again. */
	chosen = *hit;
	printf("KWL CLOUD act kind=%u\n", chosen.action);
	server->dirty = 1;

	switch (chosen.action) {
	case KWL_CLOUD_SWITCH:
		kwl_online_bar_panel_switch(server);
		return;
	case KWL_CLOUD_SIGN_IN:
	case KWL_CLOUD_SETTINGS:
		error = kwl_spawn(server, CLOUD_SETTINGS_COMMAND, cloud_spawned, NULL);
		if (error != 0)
			printf("KWL CLOUD spawn error=%d\n", error);
		cloud_close(server, "settings");
		return;
	case KWL_CLOUD_MORE:
		error = kwl_spawn(server, CLOUD_FILES_COMMAND, cloud_spawned, NULL);
		if (error != 0)
			printf("KWL CLOUD spawn error=%d\n", error);
		cloud_close(server, "settings");
		return;
	case KWL_CLOUD_AGAIN_ALL:
		for (index = 0; index < cloud_view.account_count; index++)
			cloud_send(server, KL_BACKEND_ONLINE_OP_AGAIN, cloud_view.accounts[index].id, "", NULL);
		return;
	case KWL_CLOUD_AGAIN:
		cloud_send(server, KL_BACKEND_ONLINE_OP_AGAIN, chosen.account, chosen.key, NULL);
		return;
	case KWL_CLOUD_RENAME:
		cloud_show_detail(server, chosen.account, chosen.key, CLOUD_VIEW_RENAME);
		return;
	case KWL_CLOUD_DETAIL:
		cloud_show_detail(server, chosen.account, chosen.key, CLOUD_VIEW_DETAIL);
		return;
	case KWL_CLOUD_BACK:
		cloud_back(server);
		return;
	case KWL_CLOUD_MOVE:
		cloud_send(server, KL_BACKEND_ONLINE_OP_MOVE_LOCAL, chosen.account, chosen.key, NULL);
		return;
	case KWL_CLOUD_DISCARD:
		cloud_show_detail(server, chosen.account, chosen.key, CLOUD_VIEW_CONFIRM);
		return;
	case KWL_CLOUD_CONFIRM_DISCARD:
		cloud_send(server, KL_BACKEND_ONLINE_OP_DROP, chosen.account, chosen.key, NULL);
		cloud_view.view = CLOUD_VIEW_DETAIL;
		return;
	case KWL_CLOUD_CANCEL:
		cloud_view.view = CLOUD_VIEW_DETAIL;
		cloud_view.focus_action = KWL_CLOUD_BACK;
		cloud_view.focus_account[0] = '\0';
		cloud_view.focus_key[0] = '\0';
		return;
	case KWL_CLOUD_CHANGE:
		cloud_submit_name(server);
		return;
	case KWL_CLOUD_COPY:
		file = cloud_find(chosen.account, chosen.key);
		if (file == NULL)
			return;
		error = kwl_clipboard_offer_text(server, file->detail_lines, strlen(file->detail_lines));
		if (error != 0)
			printf("KWL CLOUD copy error=%d\n", error);
		return;
	case KWL_CLOUD_OPEN_FOLDER:
		cloud_open_folder(server, chosen.path);
		return;
	case KWL_CLOUD_START:
		kwl_online_daemons_kick(server, KL_ONLINE_USE_STORAGE);
		cloud_view.silent = 0U;
		cloud_view.stale = 1U;
		cloud_timer_set(server);
		return;
	default:
		return;
	}
}

/* Sends one request for a file (or all of an account's with an empty key) and fades its row. */
static void
cloud_send(
	struct kwl_server *server,
	unsigned op,
	const char *account,
	const char *key,
	const char *name)
{
	struct kl_backend_online_status_watch *watch;
	struct cloud_failure *failure;
	struct cloud_sent *sent;
	unsigned index;
	int error;

	watch = kwl_online_bar_watch();
	if (watch == NULL || account[0] == '\0')
		return;

	/* The last refusal of this file is old news. */
	for (index = 0; index < CLOUD_FAILURES; index++) {
		failure = &cloud_view.failures[index];
		if (failure->active != 0U && strcmp(failure->account, account) == 0 && strcmp(failure->key, key) == 0)
			failure->active = 0U;
	}

	error = kl_backend_online_cloud_action(watch, op, account, key[0] != '\0' ? key : NULL, name);
	if (error != 0) {
		for (index = 0; index < CLOUD_FAILURES; index++) {
			failure = &cloud_view.failures[index];
			if (failure->active != 0U)
				continue;
			failure->active = 1U;
			failure->error = error;
			failure->word[0] = '\0';
			(void)snprintf(failure->account, sizeof(failure->account), "%s", account);
			(void)snprintf(failure->key, sizeof(failure->key), "%s", key);
			break;
		}

		return;
	}

	for (index = 0; index < CLOUD_SENT; index++) {
		sent = &cloud_view.sent[index];
		if (sent->active != 0U)
			continue;
		sent->active = 1U;
		(void)snprintf(sent->account, sizeof(sent->account), "%s", account);
		(void)snprintf(sent->key, sizeof(sent->key), "%s", key);
		break;
	}

	server->dirty = 1;
}

/* Shows one file's page, or its name field or question; the keyboard starts on the safe place. */
static void
cloud_show_detail(
	struct kwl_server *server,
	const char *account,
	const char *key,
	unsigned view)
{
	const struct kl_backend_online_file *file;

	file = cloud_find(account, key);
	if (file == NULL)
		return;

	cloud_view.view = view;
	(void)snprintf(cloud_view.detail_account, sizeof(cloud_view.detail_account), "%s", account);
	(void)snprintf(cloud_view.detail_key, sizeof(cloud_view.detail_key), "%s", key);

	cloud_view.focus_action = KWL_CLOUD_BACK;
	cloud_view.focus_account[0] = '\0';
	cloud_view.focus_key[0] = '\0';
	if (view == CLOUD_VIEW_CONFIRM) {
		cloud_view.focus_action = KWL_CLOUD_CANCEL;
		(void)snprintf(cloud_view.focus_account, sizeof(cloud_view.focus_account), "%s", account);
		(void)snprintf(cloud_view.focus_key, sizeof(cloud_view.focus_key), "%s", key);
	}

	if (view == CLOUD_VIEW_RENAME) {
		cloud_suggest_name(file->name, cloud_view.name_field, sizeof(cloud_view.name_field));
		cloud_view.name_selected = 1U;
		cloud_view.focus_action = 0U;
	}

	server->dirty = 1;
}

/* Goes back from a file's page to the lists, the keyboard on the file's row. */
static void
cloud_back(
	struct kwl_server *server)
{
	cloud_view.view = CLOUD_VIEW_LIST;
	cloud_view.focus_action = KWL_CLOUD_DETAIL;
	(void)snprintf(cloud_view.focus_account, sizeof(cloud_view.focus_account), "%s", cloud_view.detail_account);
	(void)snprintf(cloud_view.focus_key, sizeof(cloud_view.focus_key), "%s", cloud_view.detail_key);
	server->dirty = 1;
}

/* Sends the name typed for the file whose page shows, when it can be a name. */
static void
cloud_submit_name(
	struct kwl_server *server)
{
	const char *slash;

	slash = strchr(cloud_view.name_field, '/');
	if (cloud_view.name_field[0] == '\0' || slash != NULL) {
		server->dirty = 1;
		return;
	}

	cloud_send(server, KL_BACKEND_ONLINE_OP_RENAME, cloud_view.detail_account, cloud_view.detail_key, cloud_view.name_field);
	cloud_view.view = CLOUD_VIEW_DETAIL;
	cloud_view.focus_action = KWL_CLOUD_BACK;
	cloud_view.focus_account[0] = '\0';
	cloud_view.focus_key[0] = '\0';
}

/* Starts Files on a folder; a place that is not a path opens the user's Documents. */
static void
cloud_open_folder(
	struct kwl_server *server,
	const char *path)
{
	char command[1200];
	size_t used;
	size_t index;
	int written;
	int error;

	if (path[0] != '/') {
		error = kwl_spawn(server, KEILAND_BINDIR "/files \"$HOME/Documents\"", cloud_spawned, NULL);
		if (error != 0)
			printf("KWL CLOUD spawn error=%d\n", error);
		cloud_close(server, "files");
		return;
	}

	/* The path is single-quoted for the shell, each quote of its own closed, escaped and opened again. */
	written = snprintf(command, sizeof(command), "%s '", KEILAND_BINDIR "/files");
	if (written < 0 || (size_t)written >= sizeof(command))
		return;
	used = (size_t)written;
	for (index = 0; path[index] != '\0' && used + 6U < sizeof(command); index++) {
		if (path[index] == '\'') {
			memcpy(command + used, "'\\''", 4U);
			used += 4U;
			continue;
		}

		command[used++] = path[index];
	}

	command[used++] = '\'';
	command[used] = '\0';
	error = kwl_spawn(server, command, cloud_spawned, NULL);
	if (error != 0)
		printf("KWL CLOUD spawn error=%d\n", error);
	cloud_close(server, "files");
}

/* Logs a program's start from the popup, without its arguments. */
static void
cloud_spawned(
	struct kwl_server *server,
	pid_t pid,
	int error,
	void *context)
{
	(void)server;
	(void)context;
	if (error != 0) {
		printf("KWL CLOUD spawn pid=-1 errno=%d\n", error);
		return;
	}

	printf("KWL CLOUD spawn pid=%ld\n", (long)pid);
}

/* Gives the place a point is on, NULL for none. */
static const struct kwl_cloud_hit *
cloud_hit_at(
	int32_t x,
	int32_t y)
{
	const struct kwl_cloud_hit *hit;
	unsigned index;

	for (index = 0; index < cloud_view.hit_count; index++) {
		hit = &cloud_view.hits[index];
		if (x >= hit->x && x < hit->x + hit->width && y >= hit->y && y < hit->y + hit->height)
			return hit;
	}

	return NULL;
}

/* Gives the keyboard's place among the places laid out, NULL for none. */
static const struct kwl_cloud_hit *
cloud_focused(
	void)
{
	const struct kwl_cloud_hit *hit;
	unsigned index;

	for (index = 0; index < cloud_view.hit_count; index++) {
		hit = &cloud_view.hits[index];
		if (hit->focusable == 0U || hit->action != cloud_view.focus_action)
			continue;
		if (strcmp(hit->account, cloud_view.focus_account) == 0 && strcmp(hit->key, cloud_view.focus_key) == 0)
			return hit;
	}

	return NULL;
}

/* Keeps the keyboard's place by what it does and to which file, so it follows the row. */
static void
cloud_focus_on(
	const struct kwl_cloud_hit *hit)
{
	cloud_view.focus_action = hit->action;
	(void)snprintf(cloud_view.focus_account, sizeof(cloud_view.focus_account), "%s", hit->account);
	(void)snprintf(cloud_view.focus_key, sizeof(cloud_view.focus_key), "%s", hit->key);
}

/* Moves the keyboard's place forward or back; the first press only shows it. */
static void
cloud_focus_step(
	struct kwl_server *server,
	int step)
{
	const struct kwl_cloud_hit *focused;
	int count;
	int place;
	int turn;

	count = (int)cloud_view.hit_count;
	if (count == 0)
		return;

	/* Where it is now; before the first press, only shown where it already is. */
	focused = cloud_focused();
	server->dirty = 1;
	if (cloud_view.focus_shown == 0U && focused != NULL) {
		cloud_view.focus_shown = 1U;
		return;
	}

	cloud_view.focus_shown = 1U;
	place = -1;
	if (step < 0)
		place = count;
	if (focused != NULL)
		place = (int)(focused - cloud_view.hits);

	for (turn = 0; turn < count; turn++) {
		place = (place + step + count) % count;
		if (cloud_view.hits[place].focusable != 0U) {
			cloud_focus_on(&cloud_view.hits[place]);
			return;
		}
	}
}

/* Types one key into the name field: the first key replaces the selected name. */
static void
cloud_type(
	struct kwl_server *server,
	uint32_t key)
{
	char character;
	size_t length;
	unsigned shift;

	server->dirty = 1;
	length = strlen(cloud_view.name_field);

	/* Backspace takes back the selection, or the last character. */
	if (key == CLOUD_KEY_BACKSPACE) {
		if (cloud_view.name_selected != 0U) {
			cloud_view.name_field[0] = '\0';
			cloud_view.name_selected = 0U;
			return;
		}

		while (length > 0U && ((unsigned char)cloud_view.name_field[length - 1U] & 0xc0U) == 0x80U)
			length--;
		if (length > 0U)
			length--;
		cloud_view.name_field[length] = '\0';
		return;
	}

	/* The arrows only end the selection; the cursor stays at the end. */
	if (key == CLOUD_KEY_LEFT || key == CLOUD_KEY_RIGHT) {
		cloud_view.name_selected = 0U;
		return;
	}

	if (key >= CLOUD_KEYS)
		return;

	/* Shift, and Caps Lock for the letters. */
	shift = 0U;
	if ((server->modifiers & CLOUD_SHIFT) != 0U)
		shift = 1U;
	character = cloud_plain_keys[key];
	if ((server->locked_modifiers & CLOUD_CAPS) != 0U && character >= 'a' && character <= 'z')
		shift = shift == 0U;
	if (shift != 0U)
		character = cloud_shifted_keys[key];
	if (character == 0)
		return;

	if (cloud_view.name_selected != 0U) {
		length = 0U;
		cloud_view.name_selected = 0U;
	}

	if (length >= CLOUD_NAME_MAX)
		return;
	cloud_view.name_field[length] = character;
	cloud_view.name_field[length + 1U] = '\0';
}

/* Draws one thing. */
static void
cloud_draw_element(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct cloud_element *element)
{
	static const float line[4] = { 0.12f, 0.16f, 0.24f, 0.16f };
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	static const float field[4] = { 1.0f, 1.0f, 1.0f, 0.95f };
	static const float detail[4] = { 0.93f, 0.95f, 0.97f, 0.9f };
	static const float track[4] = { 0.62f, 0.66f, 0.72f, 0.4f };
	float colour[4];
	float accent[4];
	unsigned kept;
	int32_t width;

	switch (element->kind) {
	case CLOUD_TEXT:
		cloud_colour(server, element->tone, colour);
		glass_draw_text(server, command, element->size, element->x, element->y + element->height / 2 + 5, element->text, element->width, colour);
		return;
	case CLOUD_RULE:
		glass_draw_solid(server, command, (float)element->x, (float)element->y, (float)element->width, 1.0f, 0.0f, line);
		return;
	case CLOUD_BOX:
		glass_draw_solid(server, command, (float)element->x, (float)element->y, (float)element->width, (float)element->height, 9.0f, detail);
		return;
	case CLOUD_BUTTON_FACE:
		cloud_draw_button(server, command, element);
		return;
	case CLOUD_SWITCH_FACE:
		cloud_draw_switch(server, command, element);
		return;
	case CLOUD_BADGE:
		cloud_colour(server, element->tone, colour);
		kept = kwl_accent_as_is(server);
		glass_draw_solid(server, command, (float)element->x, (float)element->y, (float)element->width, (float)element->height, 7.0f, colour);
		width = glass_text_width(server, SIZE_BAR, element->text);
		glass_draw_text(server, command, SIZE_BAR, element->x + (element->width - width) / 2, element->y + element->height / 2 + 5, element->text, element->width, white);
		kwl_accent_done(server, kept);
		return;
	case CLOUD_PROGRESS:
		glass_draw_solid(server, command, (float)element->x, (float)element->y, (float)element->width, (float)element->height, 2.5f, track);
		if (element->fraction > 0.0f) {
			kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 1.0f, accent);
			width = (int32_t)((float)element->width * (element->fraction > 1.0f ? 1.0f : element->fraction));
			kept = kwl_accent_as_is(server);
			glass_draw_solid(server, command, (float)element->x, (float)element->y, (float)width, (float)element->height, 2.5f, accent);
			kwl_accent_done(server, kept);
		}

		return;
	case CLOUD_FIELD:
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 0.70f, accent);
		kept = kwl_accent_as_is(server);
		glass_draw_solid(server, command, (float)(element->x - 1), (float)(element->y - 1), (float)(element->width + 2), (float)(element->height + 2), 8.0f, accent);
		kwl_accent_done(server, kept);
		glass_draw_solid(server, command, (float)element->x, (float)element->y, (float)element->width, (float)element->height, 7.0f, field);
		width = glass_text_width(server, SIZE_BAR, element->text);
		if (width > element->width - 16)
			width = element->width - 16;
		if (element->on != 0U && width > 0) {
			kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 0.30f, accent);
			glass_draw_solid(server, command, (float)(element->x + 8), (float)(element->y + 6), (float)width, (float)(element->height - 12), 3.0f, accent);
		}

		cloud_colour(server, CLOUD_DARK, colour);
		glass_draw_text(server, command, SIZE_BAR, element->x + 8, element->y + element->height / 2 + 5, element->text, element->width - 16, colour);
		glass_draw_solid(server, command, (float)(element->x + 8 + width), (float)(element->y + 8), 1.0f, (float)(element->height - 16), 0.0f, colour);
		return;
	default:
		return;
	}
}

/* Draws a button: a pale or accent face with its label in the middle. */
static void
cloud_draw_button(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct cloud_element *element)
{
	static const float face[4] = { 1.0f, 1.0f, 1.0f, 0.95f };
	static const float faded[4] = { 1.0f, 1.0f, 1.0f, 0.45f };
	static const float edge[4] = { 0.12f, 0.16f, 0.24f, 0.25f };
	float colour[4];
	float accent[4];
	unsigned kept;
	unsigned tone;
	int32_t width;

	if (element->style == CLOUD_STYLE_PRIMARY) {
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 1.0f, accent);
		kwl_accent_colour(server, server->dark, KWL_ACCENT_INK, 1.0f, colour);
		kept = kwl_accent_as_is(server);
		glass_draw_solid(server, command, (float)element->x, (float)element->y, (float)element->width, (float)element->height, 9.0f, accent);
		width = glass_text_width(server, SIZE_BAR, element->text);
		glass_draw_text(server, command, SIZE_BAR, element->x + (element->width - width) / 2, element->y + element->height / 2 + 5, element->text, element->width, colour);
		kwl_accent_done(server, kept);
		return;
	}

	glass_draw_solid(server, command, (float)(element->x - 1), (float)(element->y - 1), (float)(element->width + 2), (float)(element->height + 2), 10.0f, edge);
	glass_draw_solid(server, command, (float)element->x, (float)element->y, (float)element->width, (float)element->height, 9.0f, element->style == CLOUD_STYLE_DIM ? faded : face);
	tone = CLOUD_DARK;
	if (element->style == CLOUD_STYLE_DANGER)
		tone = CLOUD_RED;
	if (element->style == CLOUD_STYLE_DIM)
		tone = CLOUD_SOFT;
	cloud_colour(server, tone, colour);
	width = glass_text_width(server, SIZE_BAR, element->text);
	glass_draw_text(server, command, SIZE_BAR, element->x + (element->width - width) / 2, element->y + element->height / 2 + 5, element->text, element->width, colour);
}

/* Draws the switch as the status panel draws it, faded while it cannot be switched. */
static void
cloud_draw_switch(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct cloud_element *element)
{
	float track[4] = { 0.62f, 0.66f, 0.72f, 1.0f };
	float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	unsigned kept;
	int32_t knob;
	float fade;

	fade = 1.0f;
	if (element->style == 0U)
		fade = 0.35f;

	knob = element->x + 3;
	if (element->on != 0U) {
		knob = element->x + element->width - 3 - CLOUD_KNOB;
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 1.0f, track);
	}

	track[3] *= fade;
	white[3] *= fade;
	kept = kwl_accent_as_is(server);
	glass_draw_solid(server, command, (float)element->x, (float)element->y, (float)element->width, (float)element->height, (float)element->height / 2.0f, track);
	glass_draw_solid(server, command, (float)knob, (float)(element->y + 3), (float)CLOUD_KNOB, (float)CLOUD_KNOB, (float)CLOUD_KNOB / 2.0f, white);
	kwl_accent_done(server, kept);
}

/* Gives the colour of a tone. */
static void
cloud_colour(
	struct kwl_server *server,
	unsigned tone,
	float *colour)
{
	static const float tones[7][4] = {
		{ 0.12f, 0.16f, 0.24f, 1.0f },
		{ 0.36f, 0.41f, 0.50f, 1.0f },
		{ 0.72f, 0.12f, 0.10f, 1.0f },
		{ 0.12f, 0.36f, 0.82f, 1.0f },
		{ 1.0f, 1.0f, 1.0f, 1.0f },
		{ 0.29f, 0.44f, 0.66f, 1.0f },
		{ 0.35f, 0.57f, 0.41f, 1.0f }
	};

	/* The accent's tone follows the user's accent colour. */
	memcpy(colour, tones[tone], sizeof(tones[0]));
	if (tone == CLOUD_ACCENT)
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 1.0f, colour);
}
