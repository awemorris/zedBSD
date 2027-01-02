/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the Cloud Storage popup of the system bar (cloud-bar.c) over
 * the zedBSD backend (online-zedbsd.c) and a fake cloud daemon on a control
 * socket: the layout for few and many files on several screens, every press
 * and key of the popup, closing, the question before discarding, a daemon
 * that does not answer or answers wrongly, and nothing drawn while closed.
 *
 * Built and run by tests/wayland-cloud-bar-host-test.sh.
 */

#include "kwl.h"
#include "glass.h"
#include "data.h"

#include "userland/desktop/paths.h"
#include "userland/desktop/wayland/backend/keiland-backend.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/words.h"
#include "userland/desktop/mediastorage/json.h"

#include <keiland/keiland_online_account.h>
#include <keiland/keiland_tr.h>

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define TEST_WAIT_MS	8000U
#define TEST_ACTIONS	32U
#define TEST_HELD	32U
#define TEST_TEXTS	256U
#define TEST_BARS	64U
#define TEST_HITS	128U
#define TEST_REPLY	(64U * 1024U)

#define TEST_KEY_ESC		1U
#define TEST_KEY_Q		16U
#define TEST_KEY_W		17U
#define TEST_KEY_DOT		52U
#define TEST_KEY_TAB		15U
#define TEST_KEY_ENTER	28U
#define TEST_KEY_SPACE	57U

/* What the fake daemon does with the requests for the lists. */
enum srv_mode {
	SRV_NORMAL,
	SRV_SILENT,
	SRV_BROKEN,
	SRV_BIG
};

/* One action request the fake daemon took. */
struct srv_action {
	unsigned op;
	char account[33];
	char key[65];
	char name[160];
};

/* A reply the fake daemon is holding back. */
struct srv_held {
	uint64_t client_id;
	unsigned op;
	uint32_t request;
};

/* One drawn text, with the place its letters take (the fake font's width, cut at the limit). */
struct test_text {
	char text[256];
	int32_t x;
	int32_t baseline;
	int32_t width;
	unsigned red;
};

/* One drawn solid of the height of a progress bar: its track, then its filled part. */
struct test_bar {
	int32_t x;
	int32_t y;
	int32_t width;
};

static unsigned test_checks;
static unsigned test_failures;

static uint64_t clock_offset;
static unsigned screen_width = 1280U;
static unsigned screen_height = 800U;
static struct test_text texts[TEST_TEXTS];
static unsigned text_count;
static struct test_bar bars[TEST_BARS];
static unsigned bar_count;
static unsigned solid_count;
static unsigned shown_busy_stub = 1U;
static unsigned shape_count;
static struct kwl_overlay_box popup_box;
static struct kwl_cloud_hit hits[TEST_HITS];
static unsigned hit_count;

static char spawn_command[1300];
static unsigned spawn_calls;
static char clipboard[1024];
static unsigned dismiss_calls;
static unsigned dismiss_keep;
static unsigned kick_calls;
static unsigned switch_calls;
static unsigned esc_suppress_calls;
static unsigned icon_width_stub = 24U;
static struct kl_backend_online_status_watch *watch;
static struct kl_backend_online_account stub_accounts[2];
static size_t stub_account_count = 2U;

static struct {
	pthread_mutex_t lock;
	pthread_t thread;
	int running;
	int stop;
	int ready;
	char sock_path[256];
	char *status_json;
	size_t status_len;
	unsigned status_dirty;
	enum srv_mode mode;
	unsigned failed;
	unsigned moving;
	unsigned recent;
	unsigned reversed;
	unsigned long_names;
	char removed[4][65];
	unsigned removed_count;
	unsigned hold_actions;
	unsigned release_actions;
	int action_error;
	char action_word[33];
	char action_path[256];
	struct srv_held held[TEST_HELD];
	unsigned held_count;
	struct srv_action actions[TEST_ACTIONS];
	unsigned action_count;
	unsigned files_requests;
} srv;

static void check(int ok, const char *what);
static uint64_t real_ms(void);
static const struct kwl_cloud_hit *find_hit(unsigned action, const char *key);

/*
 * Stubs for the compositor and glass helpers the popup calls.
 */
uint64_t
kwl_milliseconds(
	void)
{
	return real_ms() + clock_offset;
}

void
kwl_timer_wake_at(
	struct kwl_server *server,
	struct kwl_timer *timer,
	const char *name,
	uint64_t at_ms)
{
	(void)server;
	(void)timer;
	(void)name;
	(void)at_ms;
}

const char *
kl_tr(
	const char *msgid)
{
	return msgid;
}

int
kl_tr_format(
	char *out,
	size_t size,
	const char *pattern,
	...)
{
	const char *args[8];
	const char *arg;
	const char *at;
	unsigned count;
	unsigned number;
	size_t used;
	va_list ap;

	count = 0U;
	va_start(ap, pattern);
	for (arg = va_arg(ap, const char *); arg != NULL && count < 8U; arg = va_arg(ap, const char *))
		args[count++] = arg;
	va_end(ap);

	used = 0U;
	for (at = pattern; *at != '\0' && used + 1U < size; at++) {
		if (at[0] == '{' && at[1] >= '1' && at[1] <= '8' && at[2] == '}') {
			number = (unsigned)(at[1] - '1');
			if (number < count) {
				(void)snprintf(out + used, size - used, "%s", args[number]);
				used = strlen(out);
				at += 2;
				continue;
			}
		}

		out[used++] = *at;
		out[used] = '\0';
	}

	out[used] = '\0';
	return 0;
}

int32_t
glass_text_width(
	struct kwl_server *server,
	enum glass_size size,
	const char *text)
{
	const unsigned char *at;
	int32_t width;

	(void)server;
	(void)size;
	width = 0;
	for (at = (const unsigned char *)text; *at != '\0'; at++) {
		if ((*at & 0xc0U) != 0x80U)
			width += 7;
	}

	return width;
}

void
glass_draw_text(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	int32_t x,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	int32_t width;

	(void)command;
	if (text_count >= TEST_TEXTS)
		return;
	(void)snprintf(texts[text_count].text, sizeof(texts[0].text), "%s", text);
	texts[text_count].baseline = baseline;
	texts[text_count].x = x;
	width = glass_text_width(server, size, text);
	if (width > limit)
		width = limit;
	texts[text_count].width = width;
	texts[text_count].red = color[0] > 0.70f && color[1] < 0.20f;
	text_count++;
}

void
glass_draw_solid(
	struct kwl_server *server,
	struct kwl_list *command,
	float x,
	float y,
	float width,
	float height,
	float radius,
	const float *color)
{
	(void)server;
	(void)command;
	(void)radius;
	(void)color;
	if (height == 5.0f && bar_count < TEST_BARS) {
		bars[bar_count].x = (int32_t)x;
		bars[bar_count].y = (int32_t)y;
		bars[bar_count].width = (int32_t)width;
		bar_count++;
	}

	solid_count++;
}

void
glass_shape_init(
	struct glass_shape *shape,
	float x,
	float y,
	float width,
	float height)
{
	memset(shape, 0, sizeof(*shape));
	shape->quad[0] = x;
	shape->quad[1] = y;
	shape->quad[2] = width;
	shape->quad[3] = height;
}

void
glass_shape_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct glass_shape *shape)
{
	(void)server;
	(void)command;
	(void)shape;
	shape_count++;
}

void
kwl_hover_probe(
	struct kwl_server *server,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	(void)server;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
}

void
kwl_accent_colour(
	const struct kwl_server *server,
	int dark_ground,
	unsigned part,
	float alpha,
	float *out)
{
	(void)server;
	(void)dark_ground;
	(void)part;
	out[0] = 0.2f;
	out[1] = 0.4f;
	out[2] = 0.9f;
	out[3] = alpha;
}

unsigned
kwl_accent_as_is(
	struct kwl_server *server)
{
	(void)server;
	return 0U;
}

void
kwl_accent_done(
	struct kwl_server *server,
	unsigned previous)
{
	(void)server;
	(void)previous;
}

int
kwl_output_rect(
	struct kwl_server *server,
	unsigned slot,
	struct kwl_plane_rect *rect)
{
	(void)server;
	(void)slot;
	rect->x = 0;
	rect->y = 0;
	rect->width = screen_width;
	rect->height = screen_height;
	return 1;
}

void
kwl_overlay_box_add_shadowed(
	struct kwl_overlay_box *box,
	int32_t x,
	int32_t y,
	uint32_t width,
	uint32_t height,
	int32_t drop,
	int32_t margin)
{
	(void)box;
	(void)drop;
	(void)margin;
	popup_box.x = x;
	popup_box.y = y;
	popup_box.width = width;
	popup_box.height = height;
}

int
kwl_spawn(
	struct kwl_server *server,
	const char *command,
	kwl_spawn_fn *then,
	void *context)
{
	(void)server;
	(void)then;
	(void)context;
	spawn_calls++;
	(void)snprintf(spawn_command, sizeof(spawn_command), "%s", command);
	return 0;
}

int
kwl_clipboard_offer_text(
	struct kwl_server *server,
	const char *text,
	size_t length)
{
	(void)server;
	(void)snprintf(clipboard, sizeof(clipboard), "%.*s", (int)length, text);
	return 0;
}

void
kwl_bar_popups_dismiss(
	struct kwl_server *server,
	unsigned keep,
	const char *via)
{
	dismiss_calls++;
	dismiss_keep = keep;
	if (keep != KWL_BAR_POPUP_CLOUD)
		kwl_cloud_dismiss(server, via);
}

void
kwl_bar_popups_esc_suppress(
	void)
{
	esc_suppress_calls++;
}

struct kl_backend_online_status_watch *
kwl_online_bar_watch(
	void)
{
	return watch;
}

int
kwl_online_bar_width(
	struct kwl_server *server)
{
	(void)server;
	return (int)icon_width_stub;
}

int
kwl_online_bar_icon_place(
	unsigned slot,
	int32_t *x,
	int32_t *top,
	int32_t *width)
{
	(void)slot;
	*x = (int32_t)screen_width - 200;
	*top = 0;
	*width = (int32_t)icon_width_stub;
	return 1;
}

void
kwl_online_bar_panel_state(
	unsigned *usable,
	unsigned *on,
	unsigned *alert,
	char *text,
	size_t size)
{
	*usable = 1U;
	*on = 1U;
	*alert = 0U;
	if (text != NULL && size > 0U)
		text[0] = '\0';
}

unsigned
kwl_online_bar_shown_busy(
	void)
{
	return shown_busy_stub;
}

void
kwl_online_bar_panel_switch(
	struct kwl_server *server)
{
	(void)server;
	switch_calls++;
}

size_t
kwl_online_daemons_get_accounts(
	struct kl_backend_online_account *list,
	size_t capacity)
{
	size_t count;

	count = stub_account_count;
	if (count > capacity)
		count = capacity;
	memcpy(list, stub_accounts, count * sizeof(list[0]));
	return count;
}

void
kwl_online_daemons_kick(
	struct kwl_server *server,
	unsigned use)
{
	(void)server;
	(void)use;
	kick_calls++;
}

/*
 * The fake daemon.
 */

/* Appends to a reply, never past its room. */
static void
srv_append(char *out, size_t *used, const char *format, ...)
{
	va_list ap;
	int written;

	if (*used >= TEST_REPLY - 1U)
		return;
	va_start(ap, format);
	written = vsnprintf(out + *used, TEST_REPLY - *used, format, ap);
	va_end(ap);
	if (written > 0)
		*used += (size_t)written;
	if (*used >= TEST_REPLY)
		*used = TEST_REPLY - 1U;
}

/* Writes the key of the failed file at a place: state, waiting and download failures by turns. */
static void
srv_failed_key(unsigned place, char *key, size_t room)
{
	static const char kinds[] = "qwf";

	(void)snprintf(key, room, "%c:%u", kinds[place % 3U], place);
}

/* Writes one failed file. */
static void
srv_failed_entry(char *out, size_t *used, unsigned place)
{
	static const char *const word_list[] = { "name", "offline", "refused", "zzz-unknown" };
	char key[65];
	char name[400];
	char padding[1024];
	unsigned index;

	srv_failed_key(place, key, sizeof(key));
	(void)snprintf(name, sizeof(name), "SECRETNAME-%u.txt", place);
	if (place == 0U)
		(void)snprintf(name, sizeof(name), "bad:name?.txt");
	if (place == 4U)
		name[0] = '\0';
	if (srv.long_names != 0U) {
		(void)snprintf(name, sizeof(name), "SECRETNAME %u \xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xd8\xa7\xd9\x84\xd8\xb9\xd8\xb1\xd8\xa8\xd9\x8a\xd8\xa9 ", place);
		while (strlen(name) < 120U)
			(void)strcat(name, "\xe9\x95\xb7\xe3\x81\x84");
	}

	padding[0] = '\0';
	if (srv.mode == SRV_BIG) {
		for (index = 0U; index < sizeof(padding) - 1U; index++)
			padding[index] = 'x';
		padding[sizeof(padding) - 1U] = '\0';
	}

	srv_append(out, used, "{\"account\":\"%s\",\"key\":\"%s\",\"name\":\"%s\",\"place\":\"SECRETPLACE/%u\",\"word\":\"%s\",\"size\":2500000,\"old\":%u,\"count\":%u,\"trying\":%s,\"can\":[\"retry\",\"rename\",\"move\",\"discard\"],\"detail\":{\"status\":409,\"code\":\"nameAlreadyExists\",\"text\":\"SECRETREASON %s\"}}",
	    place % 2U == 0U ? "a1" : "a2", key, name, place, word_list[place % 4U],
	    place == 0U ? 1700000000U : 0U, place == 2U ? 5U : 1U, place == 2U ? "true" : "false", padding);
}

/* Builds the reply to one request for a list. */
static size_t
srv_files_reply(const char *section, char *out)
{
	unsigned total;
	unsigned index;
	unsigned place;
	unsigned sent;
	unsigned skip;
	unsigned at;
	size_t used;
	char key[65];

	used = 0U;
	total = srv.recent;
	if (strcmp(section, "failed") == 0)
		total = srv.failed;
	if (strcmp(section, "moving") == 0)
		total = srv.moving;

	srv_append(out, &used, "{\"files\":[");
	sent = 0U;
	for (index = 0U; index < total && sent < 24U; index++) {
		place = index;
		if (srv.reversed != 0U)
			place = total - 1U - index;
		if (strcmp(section, "failed") == 0) {
			srv_failed_key(place, key, sizeof(key));
			skip = 0U;
			for (at = 0U; at < srv.removed_count; at++) {
				if (strcmp(srv.removed[at], key) == 0)
					skip = 1U;
			}
			if (skip != 0U)
				continue;
		}

		if (sent > 0U)
			srv_append(out, &used, ",");
		if (strcmp(section, "failed") == 0) {
			srv_failed_entry(out, &used, place);
		} else if (strcmp(section, "moving") == 0) {
			srv_append(out, &used, "{\"account\":\"a1\",\"key\":\"m:%u\",\"name\":\"moving-%u.bin\",\"up\":%s,\"done\":1000000,\"total\":4000000,\"behind\":\"%s\"}",
			    place, place, place % 2U == 0U ? "true" : "false", place == 1U ? "first.bin" : "");
		} else {
			srv_append(out, &used, "{\"account\":\"a2\",\"key\":\"r:%u\",\"name\":\"recent-%u.doc\",\"kind\":\"%s\",\"time\":1700000000,\"place\":\"/home/user/Documents\"}",
			    place, place, place == 0U ? "restored" : (place == 1U ? "up" : "down"));
		}

		sent++;
	}

	srv_append(out, &used, "],\"total\":%u}", total);
	return used;
}

/* Keeps an action request and answers it, or holds its answer. */
static void
srv_take_action(struct ol_control_server *server, const struct ol_control_request *req)
{
	struct srv_action *action;
	struct mj_value *root;
	const char *text;
	char reply[600];
	int length;

	if (srv.action_count < TEST_ACTIONS) {
		action = &srv.actions[srv.action_count++];
		memset(action, 0, sizeof(*action));
		action->op = req->op;
		root = NULL;
		if (ol_json_parse(req->json, req->length, &root) == 0) {
			text = ol_json_text(root, "account");
			if (text != NULL)
				(void)snprintf(action->account, sizeof(action->account), "%s", text);
			text = ol_json_text(root, "key");
			if (text != NULL)
				(void)snprintf(action->key, sizeof(action->key), "%s", text);
			text = ol_json_text(root, "name");
			if (text != NULL)
				(void)snprintf(action->name, sizeof(action->name), "%s", text);
			mj_free(root);
		}
	}

	if (srv.hold_actions != 0U && srv.held_count < TEST_HELD) {
		srv.held[srv.held_count].client_id = req->client_id;
		srv.held[srv.held_count].op = req->op;
		srv.held[srv.held_count].request = req->request;
		srv.held_count++;
		return;
	}

	length = snprintf(reply, sizeof(reply), "{\"error\":%d,\"word\":\"%s\",\"path\":\"%s\"}", srv.action_error, srv.action_word, srv.action_path);
	(void)ol_control_server_reply(server, req->client_id, req->op, req->request, reply, (size_t)length);
}

static void *
srv_thread_fn(void *arg)
{
	static char reply[TEST_REPLY];
	struct ol_control_server *server;
	struct pollfd pfds[64];
	struct ol_control_request req;
	struct mj_value *root;
	const char *section;
	char *status_copy;
	size_t status_len;
	size_t length;
	size_t nfds;
	unsigned index;
	int stop_now;
	int dirty;
	int error;

	(void)arg;
	server = NULL;
	error = ol_control_server_open(srv.sock_path, "cloud", &server);
	if (error != 0)
		return NULL;

	(void)pthread_mutex_lock(&srv.lock);
	srv.ready = 1;
	(void)pthread_mutex_unlock(&srv.lock);

	for (;;) {
		(void)pthread_mutex_lock(&srv.lock);
		stop_now = srv.stop;
		dirty = (int)srv.status_dirty;
		srv.status_dirty = 0U;
		status_len = srv.status_len;
		status_copy = NULL;
		if (srv.status_json != NULL) {
			status_copy = malloc(status_len + 1U);
			if (status_copy != NULL)
				memcpy(status_copy, srv.status_json, status_len + 1U);
		}
		(void)pthread_mutex_unlock(&srv.lock);

		if (stop_now != 0) {
			free(status_copy);
			break;
		}
		if (dirty != 0)
			ol_control_server_notify_status(server);

		nfds = ol_control_server_fill_poll(server, pfds, 64U);
		if (nfds > 0U)
			(void)poll(pfds, (nfds_t)nfds, 10);
		else
			(void)usleep(10000U);

		(void)ol_control_server_step(server, pfds, nfds, (int64_t)real_ms(), status_copy, status_len);
		while (ol_control_server_take(server, &req) != 0) {
			(void)pthread_mutex_lock(&srv.lock);
			if (req.op == OL_OP_KIND_BASE) {
				srv.files_requests++;
				section = "recent";
				root = NULL;
				if (ol_json_parse(req.json, req.length, &root) == 0 && ol_json_text(root, "section") != NULL)
					section = ol_json_text(root, "section");
				if (srv.mode == SRV_BROKEN) {
					(void)ol_control_server_reply(server, req.client_id, req.op, req.request, "{nope", 5U);
				} else if (srv.mode != SRV_SILENT) {
					length = srv_files_reply(section, reply);
					(void)ol_control_server_reply(server, req.client_id, req.op, req.request, reply, length);
				}
				if (root != NULL)
					mj_free(root);
			} else if (req.op == KL_BACKEND_ONLINE_OP_RENAME || req.op == KL_BACKEND_ONLINE_OP_MOVE_LOCAL ||
			    req.op == KL_BACKEND_ONLINE_OP_AGAIN || req.op == KL_BACKEND_ONLINE_OP_DROP) {
				srv_take_action(server, &req);
			} else {
				(void)ol_control_server_reply_error(server, req.client_id, req.request, 0);
			}
			(void)pthread_mutex_unlock(&srv.lock);
			free(req.json);
		}

		(void)pthread_mutex_lock(&srv.lock);
		if (srv.release_actions != 0U) {
			for (index = 0U; index < srv.held_count; index++) {
				length = (size_t)snprintf(reply, sizeof(reply), "{\"error\":0}");
				(void)ol_control_server_reply(server, srv.held[index].client_id, srv.held[index].op, srv.held[index].request, reply, length);
			}
			srv.held_count = 0U;
			srv.release_actions = 0U;
		}
		(void)pthread_mutex_unlock(&srv.lock);

		(void)ol_control_server_flush_watches(server, (int64_t)real_ms(), status_copy, status_len);
		free(status_copy);
	}

	ol_control_server_close(server);
	return NULL;
}

/* Publishes the daemon's state: the first account as given, the second idle and never synced. */
static void
srv_set_account(const char *phase, int64_t last, unsigned pending, unsigned blocked, const char *error, int paused)
{
	struct ol_status_account accounts[2];
	char *json;
	size_t len;

	memset(accounts, 0, sizeof(accounts));
	accounts[0].last = last;
	accounts[0].pending = pending;
	accounts[0].blocked = blocked;
	accounts[0].paused = paused;
	(void)snprintf(accounts[0].error, sizeof(accounts[0].error), "%s", error);
	(void)snprintf(accounts[0].id, sizeof(accounts[0].id), "a1");
	(void)snprintf(accounts[1].id, sizeof(accounts[1].id), "a2");
	(void)snprintf(accounts[0].phase, sizeof(accounts[0].phase), "%s", phase);
	(void)snprintf(accounts[1].phase, sizeof(accounts[1].phase), "idle");
	accounts[0].total = -1;
	accounts[1].total = -1;
	json = NULL;
	len = 0U;
	if (ol_status_to_json("cloud", accounts, 2U, &json, &len) != 0)
		return;

	(void)pthread_mutex_lock(&srv.lock);
	free(srv.status_json);
	srv.status_json = json;
	srv.status_len = len;
	srv.status_dirty = 1U;
	(void)pthread_mutex_unlock(&srv.lock);
}

/* Publishes the daemon's state with the first account's work as given; the second is idle and never synced. */
static void
srv_set_work(const struct ol_status_account *first)
{
	struct ol_status_account accounts[2];
	char *json;
	size_t len;

	memset(accounts, 0, sizeof(accounts));
	accounts[0] = *first;
	(void)snprintf(accounts[0].id, sizeof(accounts[0].id), "a1");
	(void)snprintf(accounts[1].id, sizeof(accounts[1].id), "a2");
	(void)snprintf(accounts[1].phase, sizeof(accounts[1].phase), "idle");
	accounts[0].total = -1;
	accounts[1].total = -1;
	ol_work_clear(&accounts[1].work);
	json = NULL;
	len = 0U;
	if (ol_status_to_json("cloud", accounts, 2U, &json, &len) != 0)
		return;

	(void)pthread_mutex_lock(&srv.lock);
	free(srv.status_json);
	srv.status_json = json;
	srv.status_len = len;
	srv.status_dirty = 1U;
	(void)pthread_mutex_unlock(&srv.lock);
}

/* Makes the first account's state: a phase and an error, with no work. */
static struct ol_status_account
work_account(const char *phase, const char *error, int64_t last)
{
	struct ol_status_account account;

	memset(&account, 0, sizeof(account));
	(void)snprintf(account.phase, sizeof(account.phase), "%s", phase);
	(void)snprintf(account.error, sizeof(account.error), "%s", error);
	account.last = last;
	ol_work_clear(&account.work);
	return account;
}

/* Publishes two idle accounts. */
static void
srv_set_status(void)
{
	srv_set_account("idle", 0, 0U, 0U, "", 0);
}

static void
srv_start(void)
{
	uint64_t deadline;
	int ready;

	srv.stop = 0;
	srv.ready = 0;
	srv.running = 1;
	(void)pthread_create(&srv.thread, NULL, srv_thread_fn, NULL);
	deadline = real_ms() + TEST_WAIT_MS;
	for (;;) {
		(void)pthread_mutex_lock(&srv.lock);
		ready = srv.ready;
		(void)pthread_mutex_unlock(&srv.lock);
		if (ready != 0 || real_ms() >= deadline)
			break;
		(void)usleep(5000U);
	}
	check(ready != 0, "fake cloud control server started");
}

static void
srv_stop(void)
{
	if (srv.running == 0)
		return;
	(void)pthread_mutex_lock(&srv.lock);
	srv.stop = 1;
	(void)pthread_mutex_unlock(&srv.lock);
	(void)pthread_join(srv.thread, NULL);
	srv.running = 0;
}

/* Sets what the daemon holds. */
static void
srv_files(unsigned failed, unsigned moving, unsigned recent)
{
	(void)pthread_mutex_lock(&srv.lock);
	srv.mode = SRV_NORMAL;
	srv.failed = failed;
	srv.moving = moving;
	srv.recent = recent;
	srv.reversed = 0U;
	srv.long_names = 0U;
	srv.removed_count = 0U;
	srv.hold_actions = 0U;
	srv.action_error = 0;
	srv.action_word[0] = '\0';
	srv.action_path[0] = '\0';
	srv.action_count = 0U;
	(void)pthread_mutex_unlock(&srv.lock);
}

static unsigned
srv_action_count(void)
{
	unsigned count;

	(void)pthread_mutex_lock(&srv.lock);
	count = srv.action_count;
	(void)pthread_mutex_unlock(&srv.lock);
	return count;
}

static struct srv_action
srv_action_at(unsigned index)
{
	struct srv_action action;

	(void)pthread_mutex_lock(&srv.lock);
	action = srv.actions[index];
	(void)pthread_mutex_unlock(&srv.lock);
	return action;
}

/*
 * The driver.
 */

static uint64_t
real_ms(void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000ULL + (uint64_t)now.tv_nsec / 1000000ULL;
}

static void
check(int ok, const char *what)
{
	test_checks++;
	if (!ok) {
		test_failures++;
		printf("FAIL: %s\n", what);
	}
}

/* Runs the backend and the popup as the event loop does, for a time. */
static void
pump(struct kwl_server *server, unsigned ms)
{
	uint64_t deadline;
	unsigned changed;

	deadline = real_ms() + ms;
	do {
		changed = 0U;
		if (kl_backend_online_status_update(watch, &changed) == 0 && changed != 0U)
			kwl_cloud_bar_changed(server, changed);
		kwl_cloud_bar_tick(server);
		(void)usleep(5000U);
	} while (real_ms() < deadline);
}

/* Draws the popup and keeps what was drawn and where presses land. */
static void
draw(struct kwl_server *server)
{
	struct kwl_overlay_box box;
	struct kwl_list command;
	unsigned index;

	memset(&command, 0, sizeof(command));
	text_count = 0U;
	bar_count = 0U;
	solid_count = 0U;
	shape_count = 0U;
	memset(&popup_box, 0, sizeof(popup_box));
	kwl_cloud_draw_menu(server, &command);
	(void)kwl_cloud_box(server, &box);
	hit_count = 0U;
	for (index = 0U; index < kwl_cloud_hit_count() && index < TEST_HITS; index++)
		(void)kwl_cloud_hit_get(index, &hits[hit_count++]);
}

/* Opens the popup afresh and waits for the lists. */
static void
reopen(struct kwl_server *server)
{
	kwl_cloud_dismiss(server, "test");
	server->pointer_x = 0;
	server->pointer_y = 0;
	kwl_cloud_open(server, KWL_PLANE_ANCHOR);
	pump(server, 250U);
	draw(server);
}

/* Lets replies arrive and draws again. */
static void
settle(struct kwl_server *server)
{
	pump(server, 200U);
	draw(server);
}

static int
drawn(const char *part)
{
	unsigned index;

	for (index = 0U; index < text_count; index++) {
		if (strstr(texts[index].text, part) != NULL)
			return 1;
	}

	return 0;
}

static const struct kwl_cloud_hit *
find_hit(unsigned action, const char *key)
{
	unsigned index;

	for (index = 0U; index < hit_count; index++) {
		if (hits[index].action == action && (key == NULL || strcmp(hits[index].key, key) == 0) && hits[index].focusable != 0U)
			return &hits[index];
	}

	return NULL;
}

/* Presses and releases at the middle of a place, then draws again. */
static int
press(struct kwl_server *server, unsigned action, const char *key)
{
	const struct kwl_cloud_hit *hit;

	hit = find_hit(action, key);
	if (hit == NULL)
		return 0;
	server->pointer_x = hit->x + hit->width / 2;
	server->pointer_y = hit->y + hit->height / 2;
	(void)kwl_cloud_button(server, KWL_BUTTON_LEFT, 1U);
	(void)kwl_cloud_button(server, KWL_BUTTON_LEFT, 0U);
	settle(server);
	return 1;
}

static void
key_press(struct kwl_server *server, uint32_t key)
{
	(void)kwl_cloud_key(server, key, 1U);
	(void)kwl_cloud_key(server, key, 0U);
}

/* Tabs until the ring is on a place (found by what Enter would do there). */
static int
tab_to(struct kwl_server *server, unsigned action)
{
	unsigned turn;
	unsigned index;
	unsigned place;
	unsigned seen;

	/* Counts the focusable places up to the wanted one and tabs that many times. */
	seen = 0U;
	place = 0U;
	for (index = 0U; index < hit_count; index++) {
		if (hits[index].focusable == 0U)
			continue;
		if (hits[index].action == action) {
			place = seen + 1U;
			break;
		}
		seen++;
	}

	for (turn = 0U; turn < place; turn++)
		key_press(server, TEST_KEY_TAB);
	draw(server);
	return place != 0U;
}

/* Every place inside the popup, the popup inside the screen, places at least 44 high and not on one another. */
static void
check_layout(const char *what)
{
	const struct kwl_cloud_hit *a;
	const struct kwl_cloud_hit *b;
	unsigned index;
	unsigned other;
	int inside;
	int tall;
	int apart;
	int in_screen;
	int texts_in;

	in_screen = popup_box.width > 0U && popup_box.x >= 0 && popup_box.y >= 0 &&
	    popup_box.x + (int32_t)popup_box.width <= (int32_t)screen_width &&
	    popup_box.y + (int32_t)popup_box.height <= (int32_t)screen_height;
	inside = 1;
	tall = 1;
	apart = 1;
	for (index = 0U; index < hit_count; index++) {
		a = &hits[index];
		if (a->x < popup_box.x || a->y < popup_box.y ||
		    a->x + a->width > popup_box.x + (int32_t)popup_box.width + 1 ||
		    a->y + a->height > popup_box.y + (int32_t)popup_box.height)
			inside = 0;
		if (a->height < 44)
			tall = 0;
		for (other = index + 1U; other < hit_count; other++) {
			b = &hits[other];
			if (a->x < b->x + b->width && b->x < a->x + a->width &&
			    a->y < b->y + b->height && b->y < a->y + a->height)
				apart = 0;
		}
	}

	texts_in = 1;
	for (index = 0U; index < text_count; index++) {
		if (texts[index].baseline < popup_box.y || texts[index].baseline > popup_box.y + (int32_t)popup_box.height)
			texts_in = 0;
	}

	if (!(in_screen && inside && tall && apart && texts_in))
		printf("layout %s %ux%u: screen=%d inside=%d tall=%d apart=%d texts=%d box=%d,%d %ux%u\n", what, screen_width, screen_height,
		    in_screen, inside, tall, apart, texts_in, popup_box.x, popup_box.y, (unsigned)popup_box.width, (unsigned)popup_box.height);
	check(in_screen && inside && tall && apart && texts_in, what);
}

/* The number of failed rows shown (each has a focusable way to its page). */
static unsigned
failed_rows(void)
{
	unsigned index;
	unsigned count;

	count = 0U;
	for (index = 0U; index < hit_count; index++) {
		if (hits[index].action == KWL_CLOUD_DETAIL && hits[index].focusable != 0U)
			count++;
	}

	return count;
}

static void
test_layout(struct kwl_server *server)
{
	static const unsigned counts[] = { 0U, 1U, 3U, 32U, 1000U };
	static const unsigned screens[][2] = { { 1024U, 600U }, { 1280U, 800U }, { 1920U, 1080U }, { 1920U, 1080U } };
	char more[64];
	unsigned screen;
	unsigned index;
	unsigned rows;
	unsigned names;

	for (screen = 0U; screen < 4U; screen++) {
		screen_width = screens[screen][0];
		screen_height = screens[screen][1];
		for (index = 0U; index < 5U; index++) {
			for (names = 0U; names < 2U; names++) {
				srv_files(counts[index], counts[index] > 3U ? 3U : counts[index], counts[index] > 3U ? 3U : counts[index]);
				(void)pthread_mutex_lock(&srv.lock);
				srv.long_names = names;
				(void)pthread_mutex_unlock(&srv.lock);
				reopen(server);
				check_layout("list");
				rows = failed_rows();
				if (counts[index] == 0U) {
					check(!drawn("Files that could not be synced") && rows == 0U, "no failed heading without failures");
					continue;
				}

				check(rows >= 1U, "at least one failed row");
				if (counts[index] > rows) {
					(void)snprintf(more, sizeof(more), "%u more", counts[index] - rows);
					check(drawn(more), "the rest is counted");
				}
				if (names != 0U)
					check(drawn("\xe2\x80\xa6"), "long names are elided");

				/* The first file's page fits too. */
				(void)press(server, KWL_CLOUD_DETAIL, "q:0");
				check_layout("detail");
				(void)press(server, KWL_CLOUD_DISCARD, "q:0");
				check_layout("confirm");
			}
		}
	}

	screen_width = 1280U;
	screen_height = 800U;
}

static void
test_actions(struct kwl_server *server)
{
	const struct kwl_cloud_hit *hit;
	struct srv_action action;
	int32_t x;
	int32_t y;
	char expected[65];

	/* Retry, on each kind of row, by its key. */
	srv_files(3U, 3U, 3U);
	reopen(server);
	check(press(server, KWL_CLOUD_AGAIN, "w:1"), "retry button on a cleanup row");
	check(srv_action_count() == 1U, "one request per press");
	action = srv_action_at(0U);
	check(action.op == KL_BACKEND_ONLINE_OP_AGAIN && strcmp(action.key, "w:1") == 0 && strcmp(action.account, "a2") == 0, "retry names the account and key");
	check(press(server, KWL_CLOUD_AGAIN, "f:2"), "retry button on a download row");
	action = srv_action_at(1U);
	check(action.op == KL_BACKEND_ONLINE_OP_AGAIN && strcmp(action.key, "f:2") == 0, "retry of a download failure");

	/* "Try all again": one request per account, without a key. */
	srv_files(3U, 0U, 0U);
	reopen(server);
	check(press(server, KWL_CLOUD_AGAIN_ALL, NULL), "try all button");
	check(srv_action_count() == 2U, "try all asks each account");
	check(srv_action_at(0U).key[0] == '\0' && srv_action_at(1U).key[0] == '\0', "try all has no key");

	/* Rename: the field starts with a usable name; typing replaces it. */
	srv_files(3U, 0U, 0U);
	reopen(server);
	check(press(server, KWL_CLOUD_RENAME, "q:0"), "rename button on a name row");
	check(find_hit(KWL_CLOUD_CHANGE, "q:0") != NULL && find_hit(KWL_CLOUD_CANCEL, "q:0") != NULL, "rename view");
	key_press(server, TEST_KEY_ENTER);
	settle(server);
	action = srv_action_at(0U);
	check(srv_action_count() == 1U && action.op == KL_BACKEND_ONLINE_OP_RENAME && strcmp(action.name, "bad_name_.txt") == 0, "rename sends the suggested name");
	srv_files(3U, 0U, 0U);
	reopen(server);
	(void)press(server, KWL_CLOUD_RENAME, "q:0");
	key_press(server, TEST_KEY_Q);
	key_press(server, TEST_KEY_DOT);
	key_press(server, TEST_KEY_W);
	draw(server);
	check(drawn("q.w"), "typed name is drawn");
	check(press(server, KWL_CLOUD_CHANGE, "q:0"), "change button");
	action = srv_action_at(0U);
	check(action.op == KL_BACKEND_ONLINE_OP_RENAME && strcmp(action.name, "q.w") == 0, "rename sends what was typed");
	srv_files(3U, 0U, 0U);
	reopen(server);
	(void)press(server, KWL_CLOUD_RENAME, "q:0");
	check(press(server, KWL_CLOUD_CANCEL, "q:0"), "cancel button");
	check(srv_action_count() == 0U && find_hit(KWL_CLOUD_CHANGE, NULL) == NULL, "cancel sends nothing");

	/* Copy, then move to a local folder: where it went and "Open". */
	srv_files(3U, 0U, 0U);
	(void)pthread_mutex_lock(&srv.lock);
	(void)snprintf(srv.action_path, sizeof(srv.action_path), "/home/user/Documents/kept here");
	(void)pthread_mutex_unlock(&srv.lock);
	reopen(server);
	(void)press(server, KWL_CLOUD_DETAIL, "q:0");
	clipboard[0] = '\0';
	check(press(server, KWL_CLOUD_COPY, "q:0"), "copy button");
	check(strstr(clipboard, "SECRETREASON") != NULL, "copy takes the details");
	check(press(server, KWL_CLOUD_MOVE, "q:0"), "move button");
	action = srv_action_at(0U);
	check(action.op == KL_BACKEND_ONLINE_OP_MOVE_LOCAL && strcmp(action.key, "q:0") == 0, "move request");
	check(drawn("Moved to \"/home/user/Documents/kept"), "says where it went");
	spawn_calls = 0U;
	check(press(server, KWL_CLOUD_OPEN_FOLDER, NULL), "open button");
	check(spawn_calls == 1U && strstr(spawn_command, "'/home/user/Documents/kept here'") != NULL, "opens the folder, quoted");

	/* A refusal is said under the row; the busy word; then gone on the next open. */
	srv_files(3U, 0U, 0U);
	(void)pthread_mutex_lock(&srv.lock);
	srv.action_error = EBUSY;
	(void)pthread_mutex_unlock(&srv.lock);
	reopen(server);
	(void)press(server, KWL_CLOUD_AGAIN, "w:1");
	check(drawn("This item is still in use."), "refusal shown");
	reopen(server);
	check(!drawn("This item is still in use."), "refusal gone on the next open");

	/* A pending row loses its button; a row gone before its answer touches no other file. */
	srv_files(3U, 0U, 0U);
	(void)pthread_mutex_lock(&srv.lock);
	srv.hold_actions = 1U;
	(void)pthread_mutex_unlock(&srv.lock);
	reopen(server);
	(void)press(server, KWL_CLOUD_AGAIN, "w:1");
	check(find_hit(KWL_CLOUD_AGAIN, "w:1") == NULL, "no second request while one waits");
	(void)pthread_mutex_lock(&srv.lock);
	(void)snprintf(srv.removed[0], sizeof(srv.removed[0]), "w:1");
	srv.removed_count = 1U;
	(void)pthread_mutex_unlock(&srv.lock);
	kl_backend_online_files_request(watch);
	settle(server);
	check(find_hit(KWL_CLOUD_DETAIL, "w:1") == NULL, "the removed row is gone");
	(void)pthread_mutex_lock(&srv.lock);
	srv.release_actions = 1U;
	(void)pthread_mutex_unlock(&srv.lock);
	settle(server);
	check(srv_action_count() == 1U && !drawn("The request failed."), "nothing else was sent or failed");

	/* A press acts on what is drawn, even when newer lists arrived; after a draw, on the new ones. */
	srv_files(3U, 0U, 0U);
	reopen(server);
	hit = find_hit(KWL_CLOUD_AGAIN, "w:1");
	check(hit != NULL, "row before the shift");
	if (hit == NULL)
		return;
	x = hit->x + hit->width / 2;
	y = hit->y + hit->height / 2;
	(void)pthread_mutex_lock(&srv.lock);
	srv.reversed = 1U;
	(void)pthread_mutex_unlock(&srv.lock);
	kl_backend_online_files_request(watch);
	pump(server, 200U);
	server->pointer_x = x;
	server->pointer_y = y;
	(void)kwl_cloud_button(server, KWL_BUTTON_LEFT, 1U);
	settle(server);
	check(srv_action_count() == 1U && strcmp(srv_action_at(0U).key, "w:1") == 0, "press acts on the row drawn");
	reopen(server);
	expected[0] = '\0';
	for (hit = hits; hit < hits + hit_count; hit++) {
		if (hit->action == KWL_CLOUD_AGAIN && x >= hit->x && x < hit->x + hit->width && y >= hit->y && y < hit->y + hit->height)
			(void)snprintf(expected, sizeof(expected), "%s", hit->key);
	}
	if (expected[0] != '\0') {
		server->pointer_x = x;
		server->pointer_y = y;
		(void)kwl_cloud_button(server, KWL_BUTTON_LEFT, 1U);
		settle(server);
		check(srv_action_count() == 2U && strcmp(srv_action_at(1U).key, expected) == 0, "after a redraw the press acts on the new row");
	}

	/* The other places: switch, settings, more, restored file and an account that must sign in. */
	srv_files(3U, 3U, 3U);
	reopen(server);
	switch_calls = 0U;
	check(press(server, KWL_CLOUD_SWITCH, NULL) && switch_calls == 1U, "switch");
	spawn_calls = 0U;
	check(press(server, KWL_CLOUD_OPEN_FOLDER, "r:0") && spawn_calls == 1U && strstr(spawn_command, "'/home/user/Documents'") != NULL, "restored file opens its folder");
	reopen(server);
	spawn_calls = 0U;
	check(press(server, KWL_CLOUD_SETTINGS, NULL), "settings row");
	check(spawn_calls == 1U && strcmp(spawn_command, KEILAND_BINDIR "/settings cloud") == 0 && !kwl_cloud_is_open(), "settings opens and closes");
	srv_files(32U, 0U, 0U);
	reopen(server);
	spawn_calls = 0U;
	check(press(server, KWL_CLOUD_MORE, NULL), "more row");
	check(spawn_calls == 1U && strcmp(spawn_command, KEILAND_BINDIR "/settings cloud files") == 0, "more opens the whole list");
	stub_accounts[1].sign_in = 1;
	srv_files(0U, 0U, 0U);
	reopen(server);
	spawn_calls = 0U;
	check(drawn("Sign in again") && press(server, KWL_CLOUD_SIGN_IN, NULL), "sign in button");
	check(spawn_calls == 1U && strcmp(spawn_command, KEILAND_BINDIR "/settings cloud") == 0, "sign in goes to settings");
	stub_accounts[1].sign_in = 0;

	/* The moving rows: the bar or what it waits behind. */
	srv_files(0U, 3U, 0U);
	reopen(server);
	check(drawn("Uploading") && drawn("Downloading") && drawn("Waiting for first.bin first"), "moving rows");

	/* An unnamed file is said by its key's number; unknown words say refused; the service's words. */
	srv_files(32U, 0U, 0U);
	screen_height = 1080U;
	reopen(server);
	check(drawn("A file with no known name 4"), "unnamed file");
	check(drawn(ol_word_find("refused")->reason), "unknown word says refused");
	screen_height = 800U;
}

static void
test_discard(struct kwl_server *server)
{
	struct srv_action action;

	srv_files(3U, 0U, 0U);
	reopen(server);
	(void)press(server, KWL_CLOUD_DETAIL, "q:0");
	check(press(server, KWL_CLOUD_DISCARD, "q:0"), "discard button");
	check(srv_action_count() == 0U, "one press does not discard");
	check(drawn("It goes back to the version of"), "with an older version, says it goes back");

	/* Enter never discards: not on Cancel, not on Discard. */
	key_press(server, TEST_KEY_ENTER);
	settle(server);
	check(srv_action_count() == 0U, "Enter alone does not discard");
	reopen(server);
	(void)press(server, KWL_CLOUD_DETAIL, "q:0");
	(void)press(server, KWL_CLOUD_DISCARD, "q:0");
	check(tab_to(server, KWL_CLOUD_CONFIRM_DISCARD), "discard reachable by Tab");
	key_press(server, TEST_KEY_ENTER);
	settle(server);
	check(srv_action_count() == 0U, "Enter on Discard does not discard");

	check(press(server, KWL_CLOUD_CONFIRM_DISCARD, "q:0"), "confirm button");
	action = srv_action_at(0U);
	check(srv_action_count() == 1U && action.op == KL_BACKEND_ONLINE_OP_DROP && strcmp(action.key, "q:0") == 0, "discard sends the request");

	srv_files(3U, 0U, 0U);
	reopen(server);
	(void)press(server, KWL_CLOUD_DETAIL, "w:1");
	(void)press(server, KWL_CLOUD_DISCARD, "w:1");
	check(drawn("This file is not kept anywhere."), "without an older version, says it is lost");
	check(press(server, KWL_CLOUD_CANCEL, "w:1") && srv_action_count() == 0U, "cancel keeps the file");
}

static void
test_closing(struct kwl_server *server)
{
	srv_files(3U, 0U, 0U);
	dismiss_calls = 0U;
	reopen(server);
	check(kwl_cloud_is_open() && dismiss_calls > 0U && dismiss_keep == KWL_BAR_POPUP_CLOUD, "opening closes the other popups");
	check(kwl_cloud_open_output() == KWL_PLANE_ANCHOR, "open on its output");

	/* Esc from a page goes back, Esc from the lists closes. */
	(void)press(server, KWL_CLOUD_DETAIL, "q:0");
	key_press(server, TEST_KEY_ESC);
	draw(server);
	check(kwl_cloud_is_open() && find_hit(KWL_CLOUD_DETAIL, "q:0") != NULL, "Esc goes back to the lists");
	esc_suppress_calls = 0U;
	key_press(server, TEST_KEY_ESC);
	check(!kwl_cloud_is_open() && esc_suppress_calls == 1U, "Esc closes");

	/* A press outside, the lock, the login screen, the icon's end, another popup. */
	reopen(server);
	server->pointer_x = 1;
	server->pointer_y = 700;
	check(kwl_cloud_button(server, KWL_BUTTON_LEFT, 1U) == 1 && !kwl_cloud_is_open(), "a press outside closes");
	reopen(server);
	server->locked = 1;
	kwl_cloud_bar_tick(server);
	check(!kwl_cloud_is_open(), "the lock closes");
	server->locked = 0;
	reopen(server);
	server->greeter = 1;
	kwl_cloud_bar_tick(server);
	check(!kwl_cloud_is_open(), "the login screen closes");
	server->greeter = 0;
	reopen(server);
	icon_width_stub = 0U;
	kwl_cloud_bar_tick(server);
	check(!kwl_cloud_is_open(), "no cloud storage closes");
	icon_width_stub = 24U;
	reopen(server);
	kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_VOLUME, "other");
	check(!kwl_cloud_is_open(), "another popup closes it");

	/* Keyboard alone: Tab to the settings row and Enter. */
	reopen(server);
	spawn_calls = 0U;
	check(tab_to(server, KWL_CLOUD_SETTINGS), "settings reachable by Tab");
	key_press(server, TEST_KEY_ENTER);
	check(spawn_calls == 1U && !kwl_cloud_is_open(), "Enter presses");
	reopen(server);
	switch_calls = 0U;
	(void)tab_to(server, KWL_CLOUD_SWITCH);
	key_press(server, TEST_KEY_SPACE);
	check(switch_calls == 1U, "Space presses");

	/* Closed: nothing drawn, nothing taken. */
	kwl_cloud_dismiss(server, "test");
	draw(server);
	check(text_count == 0U && shape_count == 0U && solid_count == 0U && popup_box.width == 0U, "closed draws nothing");
	check(kwl_cloud_button(server, KWL_BUTTON_LEFT, 1U) == 0 && kwl_cloud_key(server, TEST_KEY_ESC, 1U) == 0 && kwl_cloud_motion(server) == 0, "closed takes no input");
}

static void
test_daemon_trouble(struct kwl_server *server)
{
	uint64_t before;
	uint64_t spent;

	/* No answer: after five seconds, not running, and "Start" tries the daemons again. */
	srv_files(3U, 0U, 0U);
	(void)pthread_mutex_lock(&srv.lock);
	srv.mode = SRV_SILENT;
	(void)pthread_mutex_unlock(&srv.lock);
	kwl_cloud_dismiss(server, "test");
	kwl_cloud_open(server, KWL_PLANE_ANCHOR);
	pump(server, 100U);
	before = real_ms();
	draw(server);
	spent = real_ms() - before;
	check(spent < 200U, "drawing does not wait for the daemon");
	clock_offset += 6000U;
	kwl_cloud_bar_tick(server);
	draw(server);
	check(drawn("Sync is not running"), "no answer says not running");
	kick_calls = 0U;
	check(press(server, KWL_CLOUD_START, NULL) && kick_calls == 1U, "start tries the daemons");
	check_layout("not running");

	/* A reply that is not JSON. */
	(void)pthread_mutex_lock(&srv.lock);
	srv.mode = SRV_BROKEN;
	(void)pthread_mutex_unlock(&srv.lock);
	reopen(server);
	check(drawn("Sync is not running"), "broken replies say not running");

	/* Replies near the protocol's limit. */
	srv_files(1000U, 3U, 3U);
	(void)pthread_mutex_lock(&srv.lock);
	srv.mode = SRV_BIG;
	(void)pthread_mutex_unlock(&srv.lock);
	reopen(server);
	check(drawn("Files that could not be synced: 1000"), "large replies are read");
	check_layout("large");

	/* The daemon goes away. */
	srv_files(3U, 0U, 0U);
	reopen(server);
	srv_stop();
	pump(server, 500U);
	draw(server);
	check(drawn("Sync is not running"), "a lost daemon says not running");
}

/* The text drawn one line under a text, or "" when nothing is there. */
static const char *
drawn_under(const char *part)
{
	unsigned index;
	unsigned other;

	for (index = 0U; index < text_count; index++) {
		if (strstr(texts[index].text, part) == NULL)
			continue;
		for (other = index + 1U; other < text_count; other++) {
			if (texts[other].baseline == texts[index].baseline + 20)
				return texts[other].text;
		}
	}

	return "";
}

/* One state of the first account and what the popup says under its address. */
struct state_case {
	const char *name;
	const char *phase;
	const char *error;
	int synced;		/* 0 never, 1 today, 2 in 2001 */
	unsigned pending;
	unsigned blocked;
	int paused;
	unsigned shown_busy;
	int listing;
	int first;
	int64_t list_total;
	int64_t up_all;
	int64_t down_all;
	const char *says;
	unsigned red;		/* 1: a warning, with a button */
	unsigned bar;		/* 1: the thin bar under the state */
	unsigned note;		/* 1: the line saying that files are missing */
};

#define NOTE_WORDS	"Some files do not appear until this finishes."

static const struct state_case state_cases[] = {
	{ "never synced, waiting", "waiting", "", 0, 0U, 0U, 0, 1U, 0, 0, -1, 0, 0, "Getting ready", 0U, 0U, 0U },
	{ "never synced, waiting, changes held", "waiting", "", 0, 2U, 0U, 0, 1U, 0, 0, -1, 0, 0, "Getting ready", 0U, 0U, 0U },
	{ "a first check, not yet shown", "syncing", "", 0, 0U, 0U, 0, 0U, 0, 0, -1, 0, 0, "Getting ready", 0U, 0U, 0U },
	{ "a first check gone on", "syncing", "", 0, 0U, 0U, 0, 1U, 0, 0, -1, 0, 0, "Syncing...", 0U, 0U, 0U },
	{ "held", "held", "", 1, 0U, 0U, 0, 1U, 0, 0, -1, 0, 0, "Getting ready to remove", 0U, 0U, 0U },
	{ "keeping", "keeping", "", 1, 0U, 0U, 0, 1U, 0, 0, -1, 0, 0, "Getting ready to remove", 0U, 0U, 0U },
	{ "off with changes", "paused", "", 0, 3U, 0U, 1, 1U, 0, 0, -1, 0, 0, "Off - 3 changes waiting", 0U, 0U, 0U },
	{ "off with changes and a list", "paused", "", 0, 3U, 0U, 1, 1U, 1, 1, -1, 0, 0, "Off - 3 changes waiting", 0U, 0U, 0U },
	{ "off during a list", "paused", "", 0, 0U, 0U, 1, 1U, 1, 1, -1, 0, 0, "Off - the list is not complete (120,500 items)", 0U, 0U, 0U },
	{ "off", "paused", "", 1, 0U, 0U, 1, 1U, 0, 0, -1, 0, 0, "Off", 0U, 0U, 0U },
	{ "off, never synced", "waiting", "", 0, 0U, 0U, 1, 1U, 0, 0, -1, 0, 0, "Off", 0U, 0U, 0U },
	{ "off after a service error", "paused", "service", 1, 0U, 0U, 1, 1U, 0, 0, -1, 0, 0, "Off", 0U, 0U, 0U },
	{ "offline during a list", "offline", "offline", 0, 0U, 0U, 0, 1U, 1, 1, -1, 0, 0, "Offline - the list is not complete (120,500 items)", 0U, 0U, 0U },
	{ "offline", "offline", "offline", 1, 0U, 0U, 0, 1U, 0, 0, -1, 0, 0, "Offline", 0U, 0U, 0U },
	{ "offline without an error", "offline", "", 1, 0U, 0U, 0, 1U, 0, 0, -1, 0, 0, "Offline", 0U, 0U, 0U },
	{ "no answer during a list", "waiting", "service", 0, 0U, 0U, 0, 1U, 1, 1, -1, 0, 0, "Waiting for the service (120,500 items so far)", 0U, 0U, 0U },
	{ "no answer during a later list", "waiting", "service", 1, 0U, 0U, 0, 1U, 1, 0, 249300, 0, 0, "Waiting for the service (120,500 items so far)", 0U, 0U, 0U },
	{ "no answer, never synced", "waiting", "service", 0, 0U, 0U, 0, 1U, 0, 0, -1, 0, 0, "Trying again", 0U, 0U, 0U },
	{ "no answer, never synced, with changes", "waiting", "service", 0, 2U, 0U, 0, 1U, 0, 0, -1, 3, 0, "Trying again", 0U, 0U, 0U },
	{ "no answer after a sync", "waiting", "service", 1, 0U, 0U, 0, 1U, 0, 0, -1, 0, 0, "The service is having trouble.", 1U, 0U, 0U },
	{ "a list of a known whole", "syncing", "", 1, 0U, 0U, 0, 1U, 1, 0, 249300, 0, 0, "Listing 120,500 of about 249,300 items (48%)", 0U, 1U, 0U },
	{ "a first list", "syncing", "", 0, 0U, 0U, 0, 1U, 1, 1, -1, 0, 0, "Listing 120,500 items", 0U, 0U, 1U },
	{ "a later list of an unknown whole", "syncing", "", 1, 0U, 0U, 0, 1U, 1, 0, -1, 0, 0, "Listing 120,500 items", 0U, 0U, 0U },
	{ "a list with changes", "syncing", "", 1, 2U, 0U, 0, 1U, 1, 0, -1, 12, 0, "Listing 120,500 items", 0U, 0U, 0U },
	{ "sending", "idle", "", 1, 0U, 0U, 0, 0U, 0, 0, -1, 12, 0, "Syncing...", 0U, 0U, 0U },
	{ "fetching", "idle", "", 1, 0U, 0U, 0, 0U, 0, 0, -1, 0, 8, "Syncing...", 0U, 0U, 0U },
	{ "changes waiting", "idle", "", 1, 2U, 0U, 0, 0U, 0, 0, -1, 0, 0, "Syncing...", 0U, 0U, 0U },
	{ "changes waiting beside refused ones", "syncing", "", 1, 5U, 2U, 0, 0U, 0, 0, -1, 0, 0, "Syncing...", 0U, 0U, 0U },
	{ "a check gone on", "syncing", "", 1, 0U, 0U, 0, 1U, 0, 0, -1, 0, 0, "Syncing...", 0U, 0U, 0U },
	{ "a short check", "syncing", "", 1, 0U, 0U, 0, 0U, 0, 0, -1, 0, 0, "Up to date \xc2\xb7 Last synced ", 0U, 0U, 0U },
	{ "only refused changes left", "idle", "", 1, 2U, 2U, 0, 1U, 0, 0, -1, 0, 0, "2 items could not be synced", 0U, 0U, 0U },
	{ "at rest", "idle", "", 1, 0U, 0U, 0, 1U, 0, 0, -1, 0, 0, "Up to date \xc2\xb7 Last synced ", 0U, 0U, 0U },
	{ "at rest, never synced", "idle", "", 0, 0U, 0U, 0, 1U, 0, 0, -1, 0, 0, "Up to date", 0U, 0U, 0U },
	{ "at rest after a wait", "waiting", "", 1, 0U, 0U, 0, 1U, 0, 0, -1, 0, 0, "Up to date \xc2\xb7 Last synced ", 0U, 0U, 0U },
	{ "at rest, synced long ago", "idle", "", 2, 0U, 0U, 0, 1U, 0, 0, -1, 0, 0, "Up to date \xc2\xb7 Last synced 2001-09-0", 0U, 0U, 0U },
	{ "sign in", "sign_in", "sign_in", 1, 0U, 0U, 0, 1U, 0, 0, -1, 0, 0, "Sign in again", 1U, 0U, 0U }
};

/* Publishes the first account as one case says. */
static void
publish_case(const struct state_case *state, int64_t last)
{
	struct ol_status_account account;

	account = work_account(state->phase, state->error, last);
	account.pending = state->pending;
	account.blocked = state->blocked;
	account.paused = state->paused;
	if (state->listing != 0) {
		account.work.listing = 1;
		account.work.list_done = 120500;
		account.work.list_total = state->list_total;
		account.work.first = state->first;
	}

	account.work.up_all = state->up_all;
	account.work.down_all = state->down_all;
	srv_set_work(&account);
}

/* The text of the popup's that starts with a part, or NULL. */
static const struct test_text *
text_of(const char *part)
{
	unsigned index;

	for (index = 0U; index < text_count; index++) {
		if (strstr(texts[index].text, part) != NULL)
			return &texts[index];
	}

	return NULL;
}

/* No text lies on another, and no bar lies on a text; the badge's letter stands on its square. */
static void
check_apart(const char *what)
{
	const struct test_text *a;
	const struct test_text *b;
	unsigned index;
	unsigned other;
	unsigned bar;
	int apart;

	apart = 1;
	for (index = 0U; index < text_count; index++) {
		a = &texts[index];
		for (other = index + 1U; other < text_count; other++) {
			b = &texts[other];
			if (a->x < b->x + b->width && b->x < a->x + a->width &&
			    a->baseline - 13 < b->baseline + 4 && b->baseline - 13 < a->baseline + 4) {
				apart = 0;
				printf("overlap %s: \"%s\" and \"%s\"\n", what, a->text, b->text);
			}
		}

		for (bar = 0U; bar < bar_count; bar++) {
			if (a->x < bars[bar].x + bars[bar].width && bars[bar].x < a->x + a->width &&
			    a->baseline - 13 < bars[bar].y + 5 && bars[bar].y < a->baseline + 4) {
				apart = 0;
				printf("overlap %s: \"%s\" and a bar\n", what, a->text);
			}
		}
	}

	check(apart, what);
}

/* Prints where the things of the popup lie, to be looked over by eye. */
static void
print_picture(const char *what)
{
	unsigned index;

	printf("picture %s: popup %d,%d %ux%u\n", what, popup_box.x, popup_box.y, (unsigned)popup_box.width, (unsigned)popup_box.height);
	for (index = 0U; index < text_count; index++)
		printf("  text %4d,%4d w=%3d \"%s\"\n", texts[index].x - popup_box.x, texts[index].baseline - popup_box.y, texts[index].width, texts[index].text);
	for (index = 0U; index < bar_count; index++)
		printf("  bar  %4d,%4d w=%3d\n", bars[index].x - popup_box.x, bars[index].y - popup_box.y, bars[index].width);
}

/* Each account always says its state under its address, in every state and on every screen. */
static void
test_states(struct kwl_server *server)
{
	static const unsigned screens[][2] = { { 1024U, 600U }, { 1280U, 800U }, { 1920U, 1080U } };
	const struct state_case *state;
	const struct test_text *said;
	const struct test_text *note;
	struct tm parts;
	char expected[96];
	char clock_text[16];
	const char *says;
	unsigned index;
	unsigned screen;
	time_t now;
	time_t last;
	int same;

	srv_files(0U, 0U, 0U);
	for (index = 0U; index < sizeof(state_cases) / sizeof(state_cases[0]); index++) {
		state = &state_cases[index];
		now = time(NULL);
		last = 0;
		clock_text[0] = '\0';
		if (state->synced == 1) {
			last = now;
			(void)strftime(clock_text, sizeof(clock_text), "%H:%M", localtime_r(&last, &parts));
		}
		if (state->synced == 2)
			last = 1000000000;
		(void)snprintf(expected, sizeof(expected), "%s", state->says);
		if (strncmp(expected, "Up to date \xc2\xb7", 13U) == 0 && state->synced == 1)
			(void)snprintf(expected, sizeof(expected), "%s%s", state->says, clock_text);

		shown_busy_stub = state->shown_busy;
		publish_case(state, (int64_t)last);
		for (screen = 0U; screen < 3U; screen++) {
			screen_width = screens[screen][0];
			screen_height = screens[screen][1];
			reopen(server);
			if (screen == 0U)
				settle(server);
			says = drawn_under("SECRETADDRESS@example.com");
			same = strcmp(says, expected);
			if (state->synced == 2)
				same = strncmp(says, expected, strlen(expected));
			if (same != 0)
				printf("state %s: \"%s\", not \"%s\"\n", state->name, says, expected);
			check(same == 0, "the account says its state under its address");
			check(strcmp(drawn_under("SECRETADDRESS@example.org"), "Up to date") == 0, "the other account says its own");
			check_layout("state");
			check_apart(state->name);

			/* The warning colour and the button come together, only for a real warning. */
			said = text_of(expected);
			if (said != NULL && said->red != state->red)
				printf("state %s: red=%u\n", state->name, said->red);
			check(said != NULL && said->red == state->red, "the warning colour is for warnings");
			if ((find_hit(KWL_CLOUD_SIGN_IN, NULL) != NULL) != (state->red != 0U))
				printf("state %s: button\n", state->name);
			check((find_hit(KWL_CLOUD_SIGN_IN, NULL) != NULL) == (state->red != 0U), "a warning has the button, others not");

			/* The bar of a list with a known whole: its filled part is the percent. */
			if ((bar_count > 0U) != (state->bar != 0U))
				printf("state %s: %u bars\n", state->name, bar_count);
			check((bar_count > 0U) == (state->bar != 0U), "a bar only when the whole is known");
			if (state->bar != 0U) {
				said = text_of(expected);
				check(bar_count == 2U && said != NULL && bars[0].x == said->x && bars[0].y == said->baseline + 8,
				    "the bar is under the state, where the text starts");
				check(bar_count == 2U && bars[1].width == bars[0].width * 48 / 100, "the bar is filled to the percent");
			}

			/* The note of a first list. */
			note = text_of(NOTE_WORDS);
			if ((note != NULL) != (state->note != 0U))
				printf("state %s: note=%d\n", state->name, note != NULL);
			check((note != NULL) == (state->note != 0U), "the note only for a first list");
		}
	}

	shown_busy_stub = 1U;
	screen_width = 1280U;
	screen_height = 800U;

	/* An account the daemon says nothing of prepares. */
	(void)snprintf(stub_accounts[0].id, sizeof(stub_accounts[0].id), "zz");
	srv_set_status();
	settle(server);
	reopen(server);
	check(strcmp(drawn_under("SECRETADDRESS@example.com"), "Getting ready") == 0, "an unknown account prepares");
	(void)snprintf(stub_accounts[0].id, sizeof(stub_accounts[0].id), "a1");

	srv_set_status();
	settle(server);
}

/* The files sent and fetched stand under two headings, and what cannot fit is counted once. */
static void
test_headings(struct kwl_server *server)
{
	const struct test_text *up;
	const struct test_text *down;
	const struct test_text *first;
	const struct test_text *second;
	const struct test_text *third;
	struct ol_status_account account;
	unsigned index;
	unsigned more;

	/* Two files go up and one comes down; the counts of the status head them. */
	account = work_account("idle", "", 100);
	account.work.up_files = 1;
	account.work.up_all = 2;
	account.work.up_percent = 45;
	account.work.down_files = 0;
	account.work.down_all = 1;
	account.work.down_percent = 10;
	account.work.percent = 30;
	srv_set_work(&account);
	srv_files(0U, 3U, 0U);
	reopen(server);
	settle(server);
	up = text_of("Uploading 1 of 2 (45%)");
	down = text_of("Downloading 0 of 1 (10%)");
	first = text_of("moving-0.bin");
	third = text_of("moving-2.bin");
	second = text_of("moving-1.bin");
	check(up != NULL && down != NULL && first != NULL && second != NULL && third != NULL, "two headings and three rows");
	if (up != NULL && down != NULL && first != NULL && second != NULL && third != NULL) {
		check(up->baseline < first->baseline && first->baseline < third->baseline &&
		    third->baseline < down->baseline && down->baseline < second->baseline, "the ways are apart, sending first");
	}
	check_apart("headings");
	print_picture("files going and coming (F)");

	/* Without counts yet only the ways are said, and a way without files and rows not at all. */
	account = work_account("idle", "", 100);
	srv_set_work(&account);
	srv_files(0U, 3U, 0U);
	reopen(server);
	settle(server);
	check(text_of("Uploading") != NULL && text_of("Downloading") != NULL && !drawn("Uploading ") && !drawn("Downloading "),
	    "rows without counts have bare headings");
	srv_files(0U, 1U, 0U);
	reopen(server);
	settle(server);
	check(text_of("Uploading") != NULL && text_of("Downloading") == NULL, "no heading for a way with nothing");

	/* The counts head the way even before the rows come. */
	account.work.up_files = 3;
	account.work.up_all = 12;
	account.work.up_percent = 45;
	account.work.percent = 45;
	srv_set_work(&account);
	srv_files(0U, 0U, 0U);
	reopen(server);
	settle(server);
	check(drawn("Uploading 3 of 12 (45%)") && !drawn("Downloading"), "the counts alone give the heading");

	/* Too many rows for the screen: one line says how many are left out. */
	srv_files(0U, 32U, 0U);
	screen_height = 600U;
	reopen(server);
	settle(server);
	more = 0U;
	for (index = 0U; index < text_count; index++) {
		if (strstr(texts[index].text, " more") != NULL)
			more++;
	}
	check(more == 1U, "what is left out is counted once");
	check_layout("many moving");
	check_apart("many moving");

	/* A low screen: one account with a first list and its note fits. */
	srv_files(0U, 0U, 0U);
	account = work_account("syncing", "", 0);
	account.work.listing = 1;
	account.work.list_done = 120500;
	account.work.first = 1;
	srv_set_work(&account);
	stub_account_count = 1U;
	screen_height = 300U;
	reopen(server);
	settle(server);
	check(drawn(NOTE_WORDS), "the note shows on a low screen");
	check_layout("low screen");
	print_picture("a first list (B)");

	account.work.list_total = 249300;
	account.work.first = 0;
	account.last = 100;
	srv_set_work(&account);
	reopen(server);
	settle(server);
	check_layout("low screen, a bar");
	print_picture("a list of a known whole (C)");

	stub_account_count = 2U;
	screen_height = 800U;
	srv_set_status();
	settle(server);
}

int
main(
	int argc,
	char **argv)
{
	static struct kwl_server server;
	const char *home;

	(void)argc;
	(void)argv;
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	home = getenv("HOME");
	if (home == NULL)
		return 2;

	memset(&server, 0, sizeof(server));
	server.width = 1280U;
	server.height = 800U;
	server.view_output = KWL_PLANE_ANCHOR;
	server.pointer_output = KWL_PLANE_ANCHOR;

	(void)snprintf(stub_accounts[0].id, sizeof(stub_accounts[0].id), "a1");
	(void)snprintf(stub_accounts[0].address, sizeof(stub_accounts[0].address), "SECRETADDRESS@example.com");
	stub_accounts[0].uses = KL_ONLINE_USE_STORAGE;
	(void)snprintf(stub_accounts[1].id, sizeof(stub_accounts[1].id), "a2");
	(void)snprintf(stub_accounts[1].address, sizeof(stub_accounts[1].address), "SECRETADDRESS@example.org");
	stub_accounts[1].uses = KL_ONLINE_USE_STORAGE;
	stub_accounts[1].service = KL_ONLINE_SERVICE_GOOGLE;

	(void)pthread_mutex_init(&srv.lock, NULL);
	(void)snprintf(srv.sock_path, sizeof(srv.sock_path), "%s/.local/share/keiland/cloud/control.sock", home);
	srv_set_status();
	srv_start();

	watch = kl_backend_online_status_open();
	check(watch != NULL, "watcher opened");
	if (watch == NULL)
		return 1;
	pump(&server, 300U);

	test_layout(&server);
	test_states(&server);
	test_headings(&server);
	test_actions(&server);
	test_discard(&server);
	test_closing(&server);
	test_daemon_trouble(&server);

	kwl_cloud_dismiss(&server, "test");
	kl_backend_online_status_close(watch);
	srv_stop();
	free(srv.status_json);
	(void)pthread_mutex_destroy(&srv.lock);

	printf("cloud-bar: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}
