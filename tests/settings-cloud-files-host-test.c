/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the files view of the Cloud page (settings/cloud-files.c and
 * settings/page-cloud-files.c) on the fake online accounts of
 * tests/settings-host-stubs.c against a stand-in cloud daemon on its control
 * socket: the card and the list with 0, 1, 33 and 10,000 rows, a list that
 * changes while it is fetched, the row and the scroll kept by account and
 * key, every operation and its refusals, the popups, the keyboard alone, a
 * daemon that stops and comes back, answers that are broken, and pictures in
 * six languages.  Run by settings-cloud-files-host-test.sh.
 *
 *   settings-cloud-files-host-test PICTUREDIR
 */

#include "settings.h"

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/json.h"

#include <keiland/keiland.h>
#include <keiland/keiland_online_account.h>

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

void host_network_fake(struct se_app *app, const char *scenario);
void host_cloud_fake(const char *scene, const char *result);
const char *host_cloud_copied(void);
const char *host_cloud_launched(void);

/* The daemon's operations. */
#define OP_LIST		(OL_OP_KIND_BASE + 0U)
#define OP_RENAME	(OL_OP_KIND_BASE + 4U)
#define OP_MOVE		(OL_OP_KIND_BASE + 5U)
#define OP_AGAIN	(OL_OP_KIND_BASE + 8U)
#define OP_DROP		(OL_OP_KIND_BASE + 9U)

/* The popup's answers (settings/dialog.c). */
#define DIALOG_CANCEL	9011
#define DIALOG_PRIMARY	9012

#define CHECK(condition) check((condition) != 0, #condition, __LINE__)

/* The most rows the fake holds, a page of them, and how long a state may take to arrive. */
#define ROWS		10010
#define PAGE		32
#define SEEN		64
#define WAIT_MS		60000

/* How the fake answers the list. */
enum {
	ANSWER_GOOD,
	ANSWER_TEXT,
	ANSWER_ARRAY,
	ANSWER_ODD,
	ANSWER_STUCK,
	ANSWER_ERROR,
	ANSWER_SILENT
};

struct row {
	int alive;
	unsigned account;
	char key[32];
	char name[64];
	const char *word;
	long long old;
	unsigned can;
	unsigned count;
	unsigned holding;
	int detail;
};

struct request {
	unsigned op;
	char account[33];
	char key[32];
	char name[64];
};

/* The stand-in daemon, all under its lock. */
static struct {
	pthread_t thread;
	pthread_mutex_t lock;
	int running;
	int stop;
	int ready;
	int changed;
	int status_dirty;
	char path[256];
	char *status;
	size_t status_length;
	struct row rows[ROWS];
	unsigned count;
	unsigned extra;
	int answer;
	int error;
	const char *word;
	int drop_on_page;
	unsigned lists;
	unsigned pages_after;
	struct request seen[SEEN];
	unsigned seen_count;
} fake;

static struct se_app app;
static struct kl_text text;
static struct kl_canvas canvas;
static uint32_t *pixels;
static int width;
static int height;
static const char *picture_directory;
static int failures;
static int checks;
static int64_t ahead;

/* Counts a check and prints one that failed. */
static void
check(
	int passed,
	const char *what,
	int line)
{
	checks++;
	if (!passed) {
		failures++;
		printf("CHECK FAILED line %d: %s\n", line, what);
	}
}

/* Reports the monotonic clock in milliseconds. */
static int64_t
clock_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* The id of an account of the fake accounts (1 or 2). */
static void
account_id(
	unsigned account,
	char *id)
{
	snprintf(id, 33, "%032x", account);
}

/* Appends a row's JSON. */
static size_t
row_json(
	const struct row *row,
	char *out,
	size_t room)
{
	static const char *const cans[4] = { "retry", "rename", "move", "discard" };
	char id[33];
	char list[64];
	char detail[256];
	unsigned index;
	size_t used;

	account_id(row->account, id);
	list[0] = '\0';
	for (index = 0U; index < 4U; index++) {
		if ((row->can & (1U << index)) != 0U) {
			used = strlen(list);
			snprintf(list + used, sizeof(list) - used, "%s\"%s\"", used != 0U ? "," : "", cans[index]);
		}
	}
	detail[0] = '\0';
	if (row->detail != 0)
		snprintf(detail, sizeof(detail), ",\"detail\":{\"status\":409,\"code\":\"zqdetail-code\",\"text\":\"zqdetail message\",\"time\":1700000000}");
	return (size_t)snprintf(out, room,
	    "{\"account\":\"%s\",\"key\":\"%s\",\"name\":\"%s\",\"place\":\"zqplace/reports\",\"size\":2048,"
	    "\"folder\":\"%s\",\"word\":\"%s\",\"old\":%lld,\"count\":%u,\"holding\":%u,\"can\":[%s]%s}",
	    id, row->key, row->name, strcmp(row->key, "q:8") == 0 ? "zqpart/reports" : "/zqmount/zqfolder", row->word, row->old, row->count, row->holding, list, detail);
}

/* Answers one page of the list, under the lock. */
static void
answer_list(
	struct ol_control_server *server,
	const struct ol_control_request *request,
	struct mj_value *root)
{
	static char json[60000];
	const char *after;
	unsigned at;
	unsigned start;
	unsigned alive;
	unsigned sent;
	unsigned more;
	size_t used;

	fake.lists++;
	after = root != NULL ? ol_json_text(root, "after") : NULL;
	if (after != NULL)
		fake.pages_after++;
	if (after != NULL && fake.drop_on_page >= 0) {
		fake.rows[fake.drop_on_page].alive = 0;
		fake.drop_on_page = -1;
	}
	if (fake.answer == ANSWER_SILENT)
		return;
	if (fake.answer == ANSWER_TEXT) {
		(void)ol_control_server_reply(server, request->client_id, request->op, request->request, "not json", 8U);
		return;
	}
	if (fake.answer == ANSWER_ARRAY) {
		(void)ol_control_server_reply(server, request->client_id, request->op, request->request, "[1,2]", 5U);
		return;
	}
	if (fake.answer == ANSWER_ERROR) {
		(void)ol_control_server_reply(server, request->client_id, request->op, request->request, "{\"error\":5}", 11U);
		return;
	}

	/* After the key named; an unknown one ends the list. */
	start = 0U;
	if (after != NULL && fake.answer != ANSWER_STUCK) {
		start = fake.count;
		for (at = 0U; at < fake.count; at++) {
			if (fake.rows[at].alive != 0 && strcmp(fake.rows[at].key, after) == 0) {
				start = at + 1U;
				break;
			}
		}
	}
	alive = fake.extra;
	for (at = 0U; at < fake.count; at++)
		alive += fake.rows[at].alive != 0 ? 1U : 0U;
	used = (size_t)snprintf(json, sizeof(json), "{\"total\":%u,\"files\":[", alive);
	sent = 0U;
	more = 0U;
	if (fake.answer == ANSWER_ODD)
		used += (size_t)snprintf(json + used, sizeof(json) - used,
		    "{\"name\":\"zqfile-nokey\"},7,{\"account\":\"x\",\"key\":\"0123456789012345678901234567890123456789\"},");
	for (at = start; at < fake.count; at++) {
		if (fake.rows[at].alive == 0)
			continue;
		if (sent == PAGE) {
			more = 1U;
			break;
		}
		if (sent != 0U)
			json[used++] = ',';
		used += row_json(&fake.rows[at], json + used, sizeof(json) - used);
		sent++;
	}
	if (fake.answer == ANSWER_STUCK)
		more = 1U;
	used += (size_t)snprintf(json + used, sizeof(json) - used, "],\"more\":%u}", more);
	(void)ol_control_server_reply(server, request->client_id, request->op, request->request, json, used);
}

/* Answers an action and keeps it, under the lock. */
static void
answer_action(
	struct ol_control_server *server,
	const struct ol_control_request *request,
	struct mj_value *root)
{
	struct request *seen;
	const char *said;
	char json[256];
	unsigned at;
	char id[33];

	seen = &fake.seen[fake.seen_count < SEEN ? fake.seen_count++ : SEEN - 1U];
	memset(seen, 0, sizeof(*seen));
	seen->op = request->op;
	said = root != NULL ? ol_json_text(root, "account") : NULL;
	snprintf(seen->account, sizeof(seen->account), "%s", said != NULL ? said : "");
	said = root != NULL ? ol_json_text(root, "key") : NULL;
	snprintf(seen->key, sizeof(seen->key), "%s", said != NULL ? said : "");
	said = root != NULL ? ol_json_text(root, "name") : NULL;
	snprintf(seen->name, sizeof(seen->name), "%s", said != NULL ? said : "");

	if (fake.error != 0 || fake.word != NULL) {
		snprintf(json, sizeof(json), "{\"error\":%d,\"word\":\"%s\"}", fake.error, fake.word != NULL ? fake.word : "");
		(void)ol_control_server_reply(server, request->client_id, request->op, request->request, json, strlen(json));
		return;
	}
	for (at = 0U; at < fake.count; at++) {
		account_id(fake.rows[at].account, id);
		if (fake.rows[at].alive != 0 && strcmp(seen->account, id) == 0 &&
		    (seen->key[0] == '\0' || strcmp(seen->key, fake.rows[at].key) == 0))
			fake.rows[at].alive = 0;
	}
	if (request->op == OP_MOVE)
		snprintf(json, sizeof(json), "{\"error\":0,\"path\":\"/home/u/Documents/zqmoved\",\"count\":1}");
	else
		snprintf(json, sizeof(json), "{\"error\":0}");
	(void)ol_control_server_reply(server, request->client_id, request->op, request->request, json, strlen(json));
}

/* The stand-in daemon's loop. */
static void *
fake_thread(
	void *argument)
{
	struct ol_control_server *server;
	struct ol_control_request request;
	struct mj_value *root;
	struct pollfd polls[32];
	char *status;
	size_t length;
	size_t count;
	int parsed;
	int stop;
	char id[33];

	(void)argument;
	server = NULL;
	if (ol_control_server_open(fake.path, "cloud", &server) != 0)
		return NULL;
	pthread_mutex_lock(&fake.lock);
	fake.ready = 1;
	pthread_mutex_unlock(&fake.lock);

	for (;;) {
		pthread_mutex_lock(&fake.lock);
		stop = fake.stop;
		if (fake.status_dirty != 0) {
			ol_control_server_notify_status(server);
			fake.status_dirty = 0;
		}
		if (fake.changed != 0) {
			account_id(1U, id);
			ol_control_server_notify_store(server, id, (uint64_t)fake.changed);
			fake.changed = 0;
		}
		length = fake.status_length;
		status = fake.status != NULL ? strdup(fake.status) : NULL;
		pthread_mutex_unlock(&fake.lock);
		if (stop != 0) {
			free(status);
			break;
		}
		count = ol_control_server_fill_poll(server, polls, 32U);
		if (count > 0U)
			(void)poll(polls, (nfds_t)count, 2);
		else
			usleep(2000);
		(void)ol_control_server_step(server, polls, count, clock_ms(), status, length);
		while (ol_control_server_take(server, &request) != 0) {
			root = NULL;
			parsed = ol_json_parse(request.json, request.length, &root);
			pthread_mutex_lock(&fake.lock);
			if (request.op == OP_LIST)
				answer_list(server, &request, parsed == 0 ? root : NULL);
			else if (request.op == OP_RENAME || request.op == OP_MOVE || request.op == OP_AGAIN || request.op == OP_DROP)
				answer_action(server, &request, parsed == 0 ? root : NULL);
			else
				(void)ol_control_server_reply_error(server, request.client_id, request.request, 0);
			pthread_mutex_unlock(&fake.lock);
			if (parsed == 0)
				mj_free(root);
			free(request.json);
		}
		(void)ol_control_server_flush_watches(server, clock_ms(), status, length);
		free(status);
	}
	ol_control_server_close(server);
	return NULL;
}

static void
fake_start(void)
{
	char directory[192];
	struct ol_status_account account;
	int ready;
	char *json;
	size_t length;

	if (ol_kind_directory("cloud", directory, sizeof(directory)) != 0)
		exit(1);
	snprintf(fake.path, sizeof(fake.path), "%s/control.sock", directory);
	memset(&account, 0, sizeof(account));
	account_id(1U, account.id);
	snprintf(account.phase, sizeof(account.phase), "idle");
	account.total = -1;
	account.last = 1700000000;
	if (ol_status_to_json("cloud", &account, 1U, &json, &length) != 0)
		exit(1);
	pthread_mutex_lock(&fake.lock);
	free(fake.status);
	fake.status = json;
	fake.status_length = length;
	fake.stop = 0;
	fake.ready = 0;
	fake.status_dirty = 1;
	pthread_mutex_unlock(&fake.lock);
	CHECK(pthread_create(&fake.thread, NULL, fake_thread, NULL) == 0);
	fake.running = 1;
	for (;;) {
		pthread_mutex_lock(&fake.lock);
		ready = fake.ready;
		pthread_mutex_unlock(&fake.lock);
		if (ready != 0)
			break;
		usleep(5000);
	}
}

static void
fake_stop(void)
{
	if (fake.running == 0)
		return;
	pthread_mutex_lock(&fake.lock);
	fake.stop = 1;
	pthread_mutex_unlock(&fake.lock);
	pthread_join(fake.thread, NULL);
	fake.running = 0;
}

/* Fills the fake with plain rows that may be tried again, moved and discarded. */
static void
fake_rows(
	unsigned count)
{
	struct row *row;
	unsigned index;

	pthread_mutex_lock(&fake.lock);
	memset(fake.rows, 0, sizeof(fake.rows));
	for (index = 0U; index < count; index++) {
		row = &fake.rows[index];
		row->alive = 1;
		row->account = 1U;
		snprintf(row->key, sizeof(row->key), "q:%u", index + 1U);
		snprintf(row->name, sizeof(row->name), "zqfile-%05u.txt", index + 1U);
		row->word = "invalid";
		row->can = SE_CLOUD_CAN_RETRY | SE_CLOUD_CAN_MOVE | SE_CLOUD_CAN_DISCARD;
		row->old = 1700000000LL;
	}
	fake.count = count;
	fake.extra = 0U;
	fake.answer = ANSWER_GOOD;
	fake.error = 0;
	fake.word = NULL;
	fake.drop_on_page = -1;
	fake.seen_count = 0U;
	fake.lists = 0U;
	fake.pages_after = 0U;
	pthread_mutex_unlock(&fake.lock);
}

/* Has the fake tell that its store changed. */
static void
fake_changed(void)
{
	static int serial;

	pthread_mutex_lock(&fake.lock);
	fake.changed = ++serial + 1;
	pthread_mutex_unlock(&fake.lock);
}

static unsigned
fake_lists(void)
{
	unsigned lists;

	pthread_mutex_lock(&fake.lock);
	lists = fake.lists;
	pthread_mutex_unlock(&fake.lock);
	return lists;
}

static unsigned
fake_seen(void)
{
	unsigned count;

	pthread_mutex_lock(&fake.lock);
	count = fake.seen_count;
	pthread_mutex_unlock(&fake.lock);
	return count;
}

/* Tells whether the request at an index is an operation on a row of an account. */
static int
fake_request_is(
	unsigned index,
	unsigned op,
	unsigned account,
	const char *key)
{
	char id[33];
	int same;

	account_id(account, id);
	pthread_mutex_lock(&fake.lock);
	same = index < fake.seen_count && fake.seen[index].op == op &&
	    strcmp(fake.seen[index].account, id) == 0 && strcmp(fake.seen[index].key, key) == 0;
	pthread_mutex_unlock(&fake.lock);
	return same;
}

/* Draws a frame after taking what the fake answered, the time moving as the clock does. */
static void
draw(void)
{
	app.now = (uint64_t)(clock_ms() + ahead);
	se_cloud_poll(&app);
	se_ui_tick(&app, app.now);
	se_ui_draw(&app, &canvas);
	if (app.dirty != 0)
		se_ui_draw(&app, &canvas);
}

/* Draws until a condition holds or the wait ends. */
#define UNTIL(condition) do { \
	int64_t end = clock_ms() + WAIT_MS; \
	for (;;) { \
		draw(); \
		if (condition) \
			break; \
		if (clock_ms() > end) \
			break; \
		usleep(2000); \
	} \
	CHECK(condition); \
} while (0)

/* Draws for a while. */
static void
settle(
	int milliseconds)
{
	int64_t end;

	end = clock_ms() + milliseconds;
	while (clock_ms() < end) {
		draw();
		usleep(5000);
	}
}

static void
event(
	unsigned type,
	int x,
	int y,
	int pressed,
	uint32_t key,
	uint32_t modifiers)
{
	struct se_event input;

	memset(&input, 0, sizeof(input));
	input.type = type;
	input.x = x;
	input.y = y;
	if (type == SE_EVENT_BUTTON)
		input.button = SE_BUTTON_LEFT;
	input.pressed = pressed;
	input.key = key;
	input.modifiers = modifiers;
	input.time = app.now;
	se_ui_event(&app, &input);
}

static void
key(
	uint32_t code)
{
	event(SE_EVENT_KEY, 0, 0, 1, code, 0);
	event(SE_EVENT_KEY, 0, 0, 0, code, 0);
	draw();
}

/* The last frame's click region of a control; -1 when it has none. */
static int
hit_of(
	int control)
{
	int index;

	for (index = app.hit_count - 1; index >= 0; index--) {
		if (app.hits[index].kind == SE_HIT_CONTROL && app.hits[index].index == control)
			return index;
	}
	return -1;
}

static int
click(
	int control)
{
	int index;
	int x;
	int y;

	draw();
	index = hit_of(control);
	if (index < 0)
		return 0;
	x = app.hits[index].rect.x + app.hits[index].rect.width / 2;
	y = app.hits[index].rect.y + app.hits[index].rect.height / 2;
	event(SE_EVENT_MOTION, x, y, 0, 0, 0);
	event(SE_EVENT_BUTTON, x, y, 1, 0, 0);
	event(SE_EVENT_BUTTON, x, y, 0, 0, 0);
	draw();
	return 1;
}

/* The control of a part of a row (no key: of no row) in the last frame; -1 when it was not drawn. */
static int
control_of(
	unsigned part,
	const char *row_key)
{
	const struct se_cloud_file_target *target;
	unsigned index;

	for (index = 0U; index < app.cloud.files.hit_count; index++) {
		target = &app.cloud.files.hits[index];
		if (target->part == part && strcmp(target->key, row_key) == 0 &&
		    hit_of(SE_CLOUD_FILES_FIRST + (int)index) >= 0)
			return SE_CLOUD_FILES_FIRST + (int)index;
	}
	return -1;
}

static int
press(
	unsigned part,
	const char *row_key)
{
	int control;

	draw();
	control = control_of(part, row_key);
	if (control < 0)
		return 0;
	return click(control);
}

/* The top of a row's head in the window, or -100000 when it is not drawn. */
static int
row_y(
	const char *row_key)
{
	int control;

	draw();
	control = control_of(SE_CLOUD_FILE_HEAD, row_key);
	if (control < 0)
		return -100000;
	return app.hits[hit_of(control)].rect.y;
}

/* Scrolls down until a row is drawn. */
static void
scroll_to(
	const char *row_key)
{
	int tries;

	app.page_scroll = 0;
	for (tries = 0; tries < 400 && row_y(row_key) == -100000; tries++)
		app.page_scroll += 200;
	app.page_scroll += 100;
	draw();
}

/* Tells whether every control of the frame is inside the window and the page's pane, side to side. */
static int
within(void)
{
	int index;

	draw();
	for (index = 0; index < app.hit_count; index++) {
		if (app.hits[index].kind != SE_HIT_CONTROL)
			continue;
		if (app.dialog.open) {
			if (app.hits[index].index < 9000 || app.hits[index].index > 9040)
				continue;
			if (app.hits[index].rect.x < 0 || app.hits[index].rect.x + app.hits[index].rect.width > width ||
			    app.hits[index].rect.y < 0 || app.hits[index].rect.y + app.hits[index].rect.height > height)
				return 0;
			continue;
		}
		if (app.hits[index].index < SE_CLOUD_FILES_FIRST)
			continue;
		if (app.hits[index].rect.x < app.layout.page.x ||
		    app.hits[index].rect.x + app.hits[index].rect.width > app.layout.page.x + app.layout.page.width - 32)
			return 0;
	}
	return 1;
}

/* Writes the frame as a picture. */
static void
picture(
	const char *name)
{
	char path[512];
	FILE *file;
	uint32_t pixel;
	unsigned alpha;
	unsigned char rgb[3];
	int index;
	int channel;

	draw();
	snprintf(path, sizeof(path), "%s/%s.ppm", picture_directory, name);
	file = fopen(path, "wb");
	if (file == NULL)
		return;
	fprintf(file, "P6\n%d %d\n255\n", width, height);
	for (index = 0; index < width * height; index++) {
		pixel = pixels[index];
		alpha = pixel >> 24;
		for (channel = 0; channel < 3; channel++)
			rgb[channel] = (unsigned char)(((pixel >> (16 - 8 * channel)) & 0xffU) + (0xd8U * (255U - alpha)) / 255U);
		fwrite(rgb, 1, 3, file);
	}
	fclose(file);
}

/* Opens the Cloud page in a window of a size. */
static void
start(
	int new_width,
	int new_height,
	const char *language)
{
	width = new_width;
	height = new_height;
	pixels = calloc((size_t)width * (size_t)height, sizeof(uint32_t));
	if (pixels == NULL || kl_canvas_init(&canvas, pixels, (size_t)width, width, height) != 0)
		exit(1);
	memset(&app, 0, sizeof(app));
	app.now = (uint64_t)clock_ms();
	host_network_fake(&app, "wifi");
	host_cloud_fake("three", "ok");
	se_palette_set();
	se_look_open(&app, NULL);
	se_ui_init(&app, &text, SE_PAGE_HOME);
	if (language != NULL)
		(void)kl_tr_open_directory("userland/desktop/locale", "settings", language);
	app.kl_app = NULL;
	app.kl_window = (struct kl_window *)&app;
	se_ui_go(&app, SE_PAGE_CLOUD);
	draw();
	draw();
}

static void
stop(void)
{
	se_dialog_close(&app);
	se_cloud_close(&app);
	se_look_close(&app);
	se_storage_close(&app);
	kl_scroller_destroy(app.kinetic.scroller);
	kl_canvas_release(&canvas);
	free(pixels);
}

/* Waits until the list is whole with a count of rows. */
#define LIST(n) UNTIL(app.cloud.files.loaded != 0U && app.cloud.files.fetching == 0U && app.cloud.files.count == (size_t)(n))

/* The card of the accounts' page, and the list of 0, 1, 33 and 10,000 rows. */
static void
test_sizes(void)
{
	int64_t began;

	/* None: no card. */
	fake_rows(0U);
	start(1100, 900, NULL);
	UNTIL(app.cloud.files.loaded != 0U);
	CHECK(app.cloud.files.total == 0U);
	CHECK(hit_of(SE_CLOUD_FILES_SHOW) < 0);

	/* One: the card counts it, and its button opens the view. */
	fake_rows(1U);
	fake_changed();
	UNTIL(app.cloud.files.total == 1U);
	UNTIL(hit_of(SE_CLOUD_FILES_SHOW) >= 0);
	picture("card");
	CHECK(click(SE_CLOUD_FILES_SHOW));
	CHECK(app.cloud.files.view != 0U);
	LIST(1);
	UNTIL(control_of(SE_CLOUD_FILE_HEAD, "q:1") >= 0);
	CHECK(control_of(SE_CLOUD_FILE_ALL, "") >= 0);
	CHECK(control_of(SE_CLOUD_FILE_BACK, "") >= 0);
	picture("view-one");

	/* Back to the accounts, and none left: the empty view says so. */
	CHECK(press(SE_CLOUD_FILE_BACK, ""));
	CHECK(app.cloud.files.view == 0U);
	fake_rows(0U);
	fake_changed();
	UNTIL(app.cloud.files.total == 0U);
	se_cloud_files_show(&app);
	LIST(0);
	CHECK(control_of(SE_CLOUD_FILE_ALL, "") < 0);
	picture("view-none");

	/* One more than a page: a second page is asked after the last of the first. */
	fake_rows(33U);
	fake_changed();
	LIST(33);
	CHECK(app.cloud.files.total == 33U);
	CHECK(fake.pages_after == 1U);

	/* The most, asked page by page, only what is in the pane drawn. */
	fake_rows(10000U);
	fake.extra = 5U;
	began = clock_ms();
	fake_changed();
	LIST(SE_CLOUD_FILES_MAX);
	CHECK(app.cloud.files.total == 10005U);
	CHECK(app.cloud.files.hit_count < 80U);
	printf("10000 rows fetched in %lld ms\n", (long long)(clock_ms() - began));
	app.page_scroll = 1000000;
	draw();
	draw();
	CHECK(app.cloud.files.hit_count < 80U);
	picture("view-most");
	stop();
}

/* The open row and the scroll kept by account and key, and a row that goes while fetched. */
static void
test_refresh(void)
{
	struct row moved;
	int before;
	int after;
	unsigned index;

	fake_rows(200U);
	start(1100, 900, NULL);
	se_cloud_files_show(&app);
	LIST(200);
	scroll_to("q:100");
	CHECK(press(SE_CLOUD_FILE_HEAD, "q:100"));
	CHECK(strcmp(app.cloud.files.open.key, "q:100") == 0);
	before = row_y("q:100");
	CHECK(before != -100000);

	/* Rows before it go and one moves ahead: the row stays where it was. */
	pthread_mutex_lock(&fake.lock);
	for (index = 0U; index < 20U; index++)
		fake.rows[index * 3U].alive = 0;
	moved = fake.rows[150];
	memmove(&fake.rows[2], &fake.rows[1], 149U * sizeof(fake.rows[0]));
	fake.rows[1] = moved;
	pthread_mutex_unlock(&fake.lock);
	fake_changed();
	LIST(180);
	after = row_y("q:100");
	CHECK(after == before);
	CHECK(strcmp(app.cloud.files.open.key, "q:100") == 0);
	CHECK(control_of(SE_CLOUD_FILE_AGAIN, "q:100") >= 0);

	/* It goes: it is closed. */
	pthread_mutex_lock(&fake.lock);
	for (index = 0U; index < fake.count; index++) {
		if (strcmp(fake.rows[index].key, "q:100") == 0)
			fake.rows[index].alive = 0;
	}
	pthread_mutex_unlock(&fake.lock);
	fake_changed();
	LIST(179);
	CHECK(app.cloud.files.open.key[0] == '\0');

	/* The last row of the first page goes before the second is asked: what came is shown, then all of it again. */
	fake_rows(100U);
	pthread_mutex_lock(&fake.lock);
	fake.drop_on_page = 31;
	pthread_mutex_unlock(&fake.lock);
	fake_changed();
	UNTIL(app.cloud.files.total == 99U && app.cloud.files.count <= 99U && app.cloud.files.fetching == 0U);
	fake_changed();
	LIST(99);
	stop();
}

/* The buttons of a row and of all, their refusals and the popups. */
static void
test_actions(void)
{
	unsigned seen;

	fake_rows(8U);
	pthread_mutex_lock(&fake.lock);
	fake.rows[1].word = "name";
	fake.rows[1].can = SE_CLOUD_CAN_RETRY | SE_CLOUD_CAN_RENAME;
	snprintf(fake.rows[1].name, sizeof(fake.rows[1].name), "zqfile a:b. ");
	fake.rows[2].old = 0;
	fake.rows[3].detail = 1;
	fake.rows[3].holding = 2U;
	fake.rows[3].count = 4U;
	fake.rows[4].word = "offline";
	fake.rows[5].word = "busy";
	fake.rows[5].name[0] = '\0';
	fake.rows[6].account = 2U;
	pthread_mutex_unlock(&fake.lock);
	start(1100, 900, NULL);
	se_cloud_files_show(&app);
	LIST(8);
	picture("view-mixed");
	/* The user's rows come first, the ones tried again after them. */
	CHECK(app.cloud.files.automatic_from == 6U);
	CHECK(strcmp(app.cloud.files.rows[app.cloud.files.order[6]].key, "q:5") == 0);
	CHECK(strcmp(app.cloud.files.rows[app.cloud.files.order[7]].key, "q:6") == 0);

	/* A refusal is said under the row until another request. */
	pthread_mutex_lock(&fake.lock);
	fake.error = EBUSY;
	pthread_mutex_unlock(&fake.lock);
	CHECK(press(SE_CLOUD_FILE_BUTTON, "q:1"));
	UNTIL(app.cloud.files.failed != NULL);
	CHECK(strcmp(app.cloud.files.failed, "This item is still in use.") == 0);
	CHECK(fake_request_is(0U, OP_AGAIN, 1U, "q:1"));
	picture("view-refused");
	pthread_mutex_lock(&fake.lock);
	fake.error = 0;
	fake.word = "name";
	fake.seen_count = 0U;
	pthread_mutex_unlock(&fake.lock);
	UNTIL(se_cloud_files_sent_for(&app, se_cloud_files_find(&app, app.cloud.files.failed_account, "q:1")) == 0U);
	CHECK(press(SE_CLOUD_FILE_BUTTON, "q:1"));
	UNTIL(fake_seen() == 1U);
	UNTIL(app.cloud.files.failed != NULL && strcmp(app.cloud.files.failed, "This item is still in use.") != 0);
	pthread_mutex_lock(&fake.lock);
	fake.word = NULL;
	fake.seen_count = 0U;
	pthread_mutex_unlock(&fake.lock);

	/* Trying again takes it out of the list. */
	CHECK(press(SE_CLOUD_FILE_BUTTON, "q:1"));
	LIST(7);
	CHECK(fake_request_is(0U, OP_AGAIN, 1U, "q:1"));

	/* A name the service refuses is renamed, a usable one suggested and selected. */
	seen = fake_seen();
	CHECK(press(SE_CLOUD_FILE_BUTTON, "q:2"));
	CHECK(app.dialog.open != 0);
	CHECK(strcmp(app.dialog.primary, "Change") == 0);
	CHECK(strcmp(se_dialog_text(&app, 0U), "zqfile a_b") == 0);
	CHECK(app.dialog.fields[0].anchor == 0U);
	CHECK(within());
	picture("popup-rename");
	key(SE_KEY_ESC);
	CHECK(app.dialog.open == 0);
	CHECK(fake_seen() == seen);
	CHECK(press(SE_CLOUD_FILE_BUTTON, "q:2"));
	key(SE_KEY_ENTER);
	CHECK(app.dialog.open == 0);
	UNTIL(fake_seen() == seen + 1U);
	CHECK(fake_request_is(seen, OP_RENAME, 1U, "q:2"));
	CHECK(strcmp(fake.seen[seen].name, "zqfile a_b") == 0);
	LIST(6);

	/* The open box: details are copied, and a move says its folder. */
	CHECK(press(SE_CLOUD_FILE_HEAD, "q:4"));
	CHECK(press(SE_CLOUD_FILE_COPY, "q:4"));
	CHECK(strstr(host_cloud_copied(), "zqdetail message") != NULL);
	CHECK(strstr(host_cloud_copied(), "zqfile") == NULL);
	picture("view-open");
	seen = fake_seen();
	CHECK(press(SE_CLOUD_FILE_OPEN, "q:4"));
	CHECK(strstr(host_cloud_launched(), "/zqmount/zqfolder") != NULL);
	CHECK(fake_seen() == seen);
	CHECK(press(SE_CLOUD_FILE_MOVE, "q:4"));
	UNTIL(app.cloud.files.moved[0] != '\0');
	CHECK(fake_request_is(seen, OP_MOVE, 1U, "q:4"));
	LIST(5);
	CHECK(press(SE_CLOUD_FILE_OPEN_MOVED, ""));
	CHECK(strstr(host_cloud_launched(), "zqmoved") != NULL);
	picture("view-moved");

	/* Discarding asks, and only its own button does it. */
	seen = fake_seen();
	CHECK(press(SE_CLOUD_FILE_HEAD, "q:8"));
	CHECK(!press(SE_CLOUD_FILE_OPEN, "q:8"));
	CHECK(press(SE_CLOUD_FILE_DISCARD, "q:8"));
	CHECK(app.dialog.open != 0);
	CHECK(strstr(app.dialog.body, "goes back to the version of 2023-11-14") != NULL);
	CHECK(strcmp(app.dialog.primary, "Cancel") == 0);
	CHECK(within());
	picture("popup-discard");
	key(SE_KEY_ENTER);
	CHECK(app.dialog.open == 0);
	CHECK(press(SE_CLOUD_FILE_DISCARD, "q:8"));
	key(SE_KEY_ESC);
	CHECK(app.dialog.open == 0);
	CHECK(press(SE_CLOUD_FILE_DISCARD, "q:8"));
	CHECK(click(DIALOG_PRIMARY));
	CHECK(app.dialog.open == 0);
	settle(200);
	CHECK(fake_seen() == seen);
	CHECK(press(SE_CLOUD_FILE_DISCARD, "q:8"));
	CHECK(click(DIALOG_CANCEL));
	UNTIL(fake_seen() == seen + 1U);
	CHECK(fake_request_is(seen, OP_DROP, 1U, "q:8"));
	LIST(4);
	CHECK(press(SE_CLOUD_FILE_HEAD, "q:3"));
	CHECK(press(SE_CLOUD_FILE_DISCARD, "q:3"));
	CHECK(strstr(app.dialog.body, "not kept anywhere") != NULL);
	picture("popup-discard-none");
	key(SE_KEY_ESC);

	/* Try all again: once for each account that has rows. */
	pthread_mutex_lock(&fake.lock);
	fake.seen_count = 0U;
	pthread_mutex_unlock(&fake.lock);
	CHECK(press(SE_CLOUD_FILE_ALL, ""));
	LIST(0);
	CHECK(fake_seen() == 2U);
	CHECK(fake_request_is(0U, OP_AGAIN, 1U, "") || fake_request_is(1U, OP_AGAIN, 1U, ""));
	CHECK(fake_request_is(0U, OP_AGAIN, 2U, "") || fake_request_is(1U, OP_AGAIN, 2U, ""));
	stop();
}

/* The keyboard alone: from the accounts into the view, a row, its box, and out. */
static void
test_keys(void)
{
	int count;

	fake_rows(3U);
	start(1100, 900, NULL);
	UNTIL(app.cloud.files.total == 3U);
	for (count = 0; count < 40 && app.cloud.focus != SE_CLOUD_FILES_SHOW; count++)
		key(SE_KEY_TAB);
	CHECK(app.cloud.focus == SE_CLOUD_FILES_SHOW);
	key(SE_KEY_ENTER);
	CHECK(app.cloud.files.view != 0U);
	LIST(3);
	key(SE_KEY_TAB);
	CHECK(app.cloud.files.focus.part == SE_CLOUD_FILE_BACK);
	key(SE_KEY_TAB);
	CHECK(app.cloud.files.focus.part == SE_CLOUD_FILE_ALL);
	key(SE_KEY_TAB);
	CHECK(app.cloud.files.focus.part == SE_CLOUD_FILE_HEAD);
	CHECK(strcmp(app.cloud.files.focus.key, "q:1") == 0);
	key(SE_KEY_ENTER);
	CHECK(strcmp(app.cloud.files.open.key, "q:1") == 0);
	key(SE_KEY_TAB);
	CHECK(app.cloud.files.focus.part == SE_CLOUD_FILE_BUTTON);
	key(SE_KEY_TAB);
	CHECK(app.cloud.files.focus.part == SE_CLOUD_FILE_AGAIN);
	key(SE_KEY_TAB);
	CHECK(app.cloud.files.focus.part == SE_CLOUD_FILE_MOVE);
	key(SE_KEY_TAB);
	CHECK(app.cloud.files.focus.part == SE_CLOUD_FILE_DISCARD);
	picture("view-keyboard");
	key(SE_KEY_TAB);
	CHECK(app.cloud.files.focus.part == SE_CLOUD_FILE_OPEN);
	key(SE_KEY_TAB);
	CHECK(app.cloud.files.focus.part == SE_CLOUD_FILE_HEAD);
	CHECK(strcmp(app.cloud.files.focus.key, "q:2") == 0);
	key(SE_KEY_UP);
	CHECK(app.cloud.files.focus.part == SE_CLOUD_FILE_OPEN);
	key(SE_KEY_UP);
	CHECK(app.cloud.files.focus.part == SE_CLOUD_FILE_DISCARD);
	CHECK(strcmp(app.cloud.files.focus.key, "q:1") == 0);
	key(SE_KEY_ENTER);
	CHECK(app.dialog.open != 0);
	key(SE_KEY_ENTER);
	CHECK(app.dialog.open == 0);
	CHECK(fake_seen() == 0U);
	key(SE_KEY_ESC);
	CHECK(app.cloud.files.focus.part == SE_CLOUD_FILE_NONE);

	/* Leaving the page leaves the view. */
	se_ui_go(&app, SE_PAGE_HOME);
	draw();
	CHECK(app.cloud.files.view == 0U);
	stop();

	/* The page not shown asks for nothing. */
	fake_rows(3U);
	start(1100, 900, NULL);
	UNTIL(app.cloud.files.total == 3U);
	se_ui_go(&app, SE_PAGE_HOME);
	settle(200);
	count = (int)fake_lists();
	fake_changed();
	settle(1500);
	CHECK((int)fake_lists() == count);
	CHECK(se_cloud_files_wait(&app, app.now) == -1);
	stop();
}

/* A daemon that stops and comes back, and answers that are broken. */
static void
test_trouble(void)
{
	unsigned lists;

	fake_rows(5U);
	start(1100, 900, NULL);
	se_cloud_files_show(&app);
	LIST(5);
	fake_stop();
	UNTIL(app.cloud.sync.status[2].running == 0);
	CHECK(app.cloud.files.count == 5U);
	CHECK(control_of(SE_CLOUD_FILE_ALL, "") < 0);
	CHECK(control_of(SE_CLOUD_FILE_BUTTON, "q:1") < 0);
	picture("view-stopped");
	fake_start();
	UNTIL(app.cloud.sync.status[2].running != 0);
	UNTIL(control_of(SE_CLOUD_FILE_BUTTON, "q:1") >= 0);

	/* Broken answers keep what is shown. */
	pthread_mutex_lock(&fake.lock);
	fake.answer = ANSWER_TEXT;
	pthread_mutex_unlock(&fake.lock);
	lists = fake_lists();
	fake_changed();
	UNTIL(fake_lists() > lists);
	settle(200);
	CHECK(app.cloud.files.count == 5U && app.cloud.files.fetching == 0U);
	pthread_mutex_lock(&fake.lock);
	fake.answer = ANSWER_ARRAY;
	pthread_mutex_unlock(&fake.lock);
	lists = fake_lists();
	fake_changed();
	UNTIL(fake_lists() > lists);
	settle(200);
	CHECK(app.cloud.files.count == 5U && app.cloud.files.fetching == 0U);
	pthread_mutex_lock(&fake.lock);
	fake.answer = ANSWER_ERROR;
	pthread_mutex_unlock(&fake.lock);
	lists = fake_lists();
	fake_changed();
	UNTIL(fake_lists() > lists);
	settle(200);
	CHECK(app.cloud.files.count == 5U && app.cloud.files.fetching == 0U);

	/* Rows that cannot be named are left out. */
	pthread_mutex_lock(&fake.lock);
	fake.answer = ANSWER_ODD;
	fake.rows[4].alive = 0;
	pthread_mutex_unlock(&fake.lock);
	fake_changed();
	LIST(4);

	/* A daemon that goes on with the same page ends the fetch. */
	fake_rows(40U);
	pthread_mutex_lock(&fake.lock);
	fake.answer = ANSWER_STUCK;
	pthread_mutex_unlock(&fake.lock);
	fake_changed();
	UNTIL(app.cloud.files.count >= 32U && app.cloud.files.fetching == 0U);
	CHECK(app.cloud.files.count <= 64U);

	/* One that stays silent is given up after a while. */
	fake_rows(5U);
	pthread_mutex_lock(&fake.lock);
	fake.answer = ANSWER_SILENT;
	pthread_mutex_unlock(&fake.lock);
	lists = fake_lists();
	fake_changed();
	UNTIL(fake_lists() > lists);
	CHECK(app.cloud.files.fetching != 0U);
	CHECK(se_cloud_files_wait(&app, app.now) > 0);
	ahead += 11000;
	draw();
	CHECK(app.cloud.files.fetching == 0U);
	stop();
}

/* The view and its popups in each language, at two sizes. */
static void
test_languages(void)
{
	static const char *const languages[] = { NULL, "ja", "de", "fr", "es", "zh" };
	static const int widths[] = { 900, 1280, 480 };
	static const int heights[] = { 600, 800, 900 };
	char name[64];
	const char *language;
	size_t which;
	size_t size;

	fake_rows(4U);
	pthread_mutex_lock(&fake.lock);
	fake.rows[1].word = "name";
	fake.rows[1].can = SE_CLOUD_CAN_RETRY | SE_CLOUD_CAN_RENAME;
	fake.rows[2].detail = 1;
	fake.rows[2].holding = 3U;
	fake.rows[2].can = 15U;
	fake.rows[3].word = "offline";
	pthread_mutex_unlock(&fake.lock);
	for (which = 0U; which < sizeof(languages) / sizeof(languages[0]); which++) {
		language = languages[which] != NULL ? languages[which] : "en";
		for (size = 0U; size < 3U; size++) {
			start(widths[size], heights[size], languages[which]);
			se_cloud_files_show(&app);
			LIST(4);
			CHECK(within());
			snprintf(name, sizeof(name), "%s-%d-list", language, widths[size]);
			picture(name);
			CHECK(press(SE_CLOUD_FILE_HEAD, "q:3"));
			CHECK(within());
			snprintf(name, sizeof(name), "%s-%d-open", language, widths[size]);
			picture(name);
			CHECK(press(SE_CLOUD_FILE_DISCARD, "q:3"));
			CHECK(app.dialog.open != 0);
			CHECK(within());
			snprintf(name, sizeof(name), "%s-%d-discard", language, widths[size]);
			picture(name);
			key(SE_KEY_ESC);
			CHECK(press(SE_CLOUD_FILE_BUTTON, "q:2"));
			CHECK(within());
			key(SE_KEY_ESC);
			kl_tr_close();
			stop();
		}
	}
}

int
main(
	int argc,
	char **argv)
{
	const char *fallback;

	if (argc != 2)
		return 2;
	picture_directory = argv[1];
	setvbuf(stdout, NULL, _IOLBF, 0);
	pthread_mutex_init(&fake.lock, NULL);
	fallback = "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf";
	if (access(fallback, R_OK) != 0)
		fallback = NULL;
	kl_text_companions("userland/desktop/fonts/mahora/Mahora-Bold.ttf", "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf");
	if (kl_text_open(&text, "userland/desktop/fonts/mahora/Mahora-Regular.ttf", fallback) != 0)
		return 2;

	fake_rows(0U);
	fake_start();
	test_sizes();
	test_refresh();
	test_actions();
	test_keys();
	test_trouble();
	test_languages();
	fake_stop();

	free(fake.status);
	kl_text_close(&text);
	printf("checks %d, failed %d\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
