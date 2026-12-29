/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the removals of the Cloud page (settings/cloud-leave.c) on the
 * fake online accounts of tests/settings-host-stubs.c, against stand-in
 * daemons on their control sockets that answer as told: every count of what
 * can be copied and what would be lost with every answer of the popup, the
 * steps with the daemons and the account service, each failure and what it
 * takes back, leaving the copies when a daemon does not answer, and the
 * cards of copies left.  Run by settings-cloud-leave-host-test.sh.
 *
 *   settings-cloud-leave-host-test HOMEDIR PICTUREDIR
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
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void host_network_fake(struct se_app *app, const char *scenario);
void host_cloud_fake(const char *scene, const char *result);
void host_cloud_event(const char *name);
int host_cloud_removals(void);
int host_cloud_use_changes(void);

/* The page's controls (settings/page-cloud.c) and the popup's (settings/dialog.c). */
#define ACCOUNT_FIRST	100
#define PART_DETAILS	3
#define ORPHAN_FIRST	400
#define ERASE_FIRST	500
#define PRIMARY		9012
#define CANCEL		9011
#define CHOICE		9030

#define CHECK(condition) check((condition) != 0, #condition, __LINE__)

/* The most requests a stand-in daemon remembers, and how long a state may take to arrive. */
#define SEEN		64
#define WAIT_MS		8000

/* The first account of the fake list, and one the list does not have. */
#define ACCOUNT_ID	"00000000000000000000000000000001"
#define ORPHAN_ID	"00000000000000000000000000000009"

/*
 * A stand-in daemon: its thread's own server on the kind's socket, the
 * status it reports, how it answers each step (the first count and the later
 * ones apart), and the requests it saw.
 */
struct fake {
	const char *kind;
	pthread_t thread;
	pthread_mutex_t lock;
	int running;
	int stop;
	int ready;
	int dirty;
	char path[512];
	char *status;
	size_t status_length;
	int mute;
	int unsent_error;
	unsigned unsent_calls;
	int copy[2];
	int lost[2];
	int hold_error;
	int keep_error;
	int keep_lost;
	int keep_mute;
	int forget_error;
	unsigned forget_refusals;
	unsigned seen_op[SEEN];
	int seen_use[SEEN];
	int64_t seen_through[SEEN];
	unsigned seen;
};

static struct fake fakes[3];
static const char *const fake_kinds[3] = { "mail", "calendar", "cloud" };

static struct se_app app;
static struct kl_text text;
static struct kl_canvas canvas;
static uint32_t *pixels;
static int width;
static int height;
static const char *picture_directory;
static const char *home_directory;
static unsigned case_number;
static char case_home[512];
static int failures;
static int checks;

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

/* Answers one request as the stand-in daemon is told to. */
static void
fake_answer(
	struct fake *fake,
	struct ol_control_server *server,
	const struct ol_control_request *request,
	int use,
	int64_t through)
{
	char json[256];
	unsigned call;
	int error;
	int mute;
	int copy;
	int lost;

	pthread_mutex_lock(&fake->lock);
	if (fake->seen < SEEN) {
		fake->seen_op[fake->seen] = request->op;
		fake->seen_use[fake->seen] = use;
		fake->seen_through[fake->seen] = through;
		fake->seen++;
	}
	error = 0;
	mute = 0;
	json[0] = '\0';
	switch (request->op) {
	case OL_OP_UNSENT:
		call = fake->unsent_calls > 0U ? 1U : 0U;
		fake->unsent_calls++;
		error = fake->unsent_error;
		mute = fake->mute;
		copy = fake->copy[call];
		lost = fake->lost[call];
		snprintf(json, sizeof(json),
		    "{\"through\":%u,\"stay\":\"\",\"copy\":%d,\"bytes\":%d,\"lost\":%d,\"items\":[]}",
		    10U + call, copy, copy * 500, lost);
		break;
	case OL_OP_HOLD:
		error = fake->hold_error;
		break;
	case OL_OP_KEEP:
		error = fake->keep_error;
		mute = fake->keep_mute;
		lost = fake->keep_lost >= 0 ? fake->keep_lost : fake->lost[1];
		snprintf(json, sizeof(json), "{\"error\":0,\"name\":\"%s-kept\",\"count\":%d,\"lost\":%d,\"through\":50}",
		    fake->kind, fake->copy[1], lost);
		break;
	case OL_OP_FORGET:
		if (fake->forget_refusals > 0U) {
			fake->forget_refusals--;
			error = fake->forget_error;
		}
		break;
	default:
		break;
	}
	pthread_mutex_unlock(&fake->lock);

	if (mute != 0)
		return;
	if (error != 0 || json[0] == '\0') {
		(void)ol_control_server_reply_error(server, request->client_id, request->request, error);
		return;
	}
	(void)ol_control_server_reply(server, request->client_id, request->op, request->request, json, strlen(json));
}

/* Takes the requests that came. */
static void
fake_requests(
	struct fake *fake,
	struct ol_control_server *server)
{
	struct ol_control_request request;
	struct mj_value *root;
	int64_t use;
	int64_t through;
	int parsed;

	while (ol_control_server_take(server, &request) != 0) {
		root = NULL;
		use = -1;
		through = -1;
		parsed = ol_json_parse(request.json, request.length, &root);
		if (parsed == 0) {
			(void)ol_json_integer(root, "use", &use);
			(void)ol_json_integer(root, "through", &through);
			mj_free(root);
		}
		fake_answer(fake, server, &request, (int)use, through);
		free(request.json);
	}
}

/* A stand-in daemon's loop. */
static void *
fake_thread(
	void *argument)
{
	struct fake *fake;
	struct ol_control_server *server;
	struct pollfd polls[32];
	char *status;
	size_t length;
	size_t count;
	int stop;
	int dirty;

	fake = argument;
	server = NULL;
	if (ol_control_server_open(fake->path, fake->kind, &server) != 0)
		return NULL;
	pthread_mutex_lock(&fake->lock);
	fake->ready = 1;
	pthread_mutex_unlock(&fake->lock);

	for (;;) {
		pthread_mutex_lock(&fake->lock);
		stop = fake->stop;
		dirty = fake->dirty;
		fake->dirty = 0;
		length = fake->status_length;
		status = NULL;
		if (fake->status != NULL)
			status = strdup(fake->status);
		pthread_mutex_unlock(&fake->lock);
		if (stop != 0) {
			free(status);
			break;
		}
		if (dirty != 0)
			ol_control_server_notify_status(server);
		count = ol_control_server_fill_poll(server, polls, 32U);
		if (count > 0U)
			(void)poll(polls, (nfds_t)count, 20);
		else
			usleep(20000);
		(void)ol_control_server_step(server, polls, count, clock_ms(), status, length);
		fake_requests(fake, server);
		(void)ol_control_server_flush_watches(server, clock_ms(), status, length);
		free(status);
	}
	ol_control_server_close(server);
	return NULL;
}

/* Gives a stand-in daemon its status: one account in a phase. */
static void
fake_status(
	struct fake *fake,
	const char *id,
	const char *phase)
{
	struct ol_status_account account;
	char *json;
	size_t length;

	memset(&account, 0, sizeof(account));
	snprintf(account.id, sizeof(account.id), "%s", id);
	snprintf(account.phase, sizeof(account.phase), "%s", phase);
	account.total = -1;
	json = NULL;
	length = 0U;
	if (ol_status_to_json(fake->kind, &account, 1U, &json, &length) != 0)
		exit(1);
	pthread_mutex_lock(&fake->lock);
	free(fake->status);
	fake->status = json;
	fake->status_length = length;
	fake->dirty = 1;
	pthread_mutex_unlock(&fake->lock);
}

static void
fake_start(
	struct fake *fake)
{
	char directory[256];
	int ready;

	if (ol_kind_directory(fake->kind, directory, sizeof(directory)) != 0)
		exit(1);
	snprintf(fake->path, sizeof(fake->path), "%s/control.sock", directory);
	fake->stop = 0;
	fake->ready = 0;
	CHECK(pthread_create(&fake->thread, NULL, fake_thread, fake) == 0);
	fake->running = 1;
	for (;;) {
		pthread_mutex_lock(&fake->lock);
		ready = fake->ready;
		pthread_mutex_unlock(&fake->lock);
		if (ready != 0)
			break;
		usleep(5000);
	}
}

static void
fake_stop(
	struct fake *fake)
{
	if (fake->running == 0)
		return;
	pthread_mutex_lock(&fake->lock);
	fake->stop = 1;
	pthread_mutex_unlock(&fake->lock);
	pthread_join(fake->thread, NULL);
	fake->running = 0;
}

/* Counts the requests of one op a daemon saw. */
static unsigned
saw(
	unsigned part,
	unsigned op)
{
	struct fake *fake;
	unsigned index;
	unsigned count;

	fake = &fakes[part];
	count = 0U;
	pthread_mutex_lock(&fake->lock);
	for (index = 0U; index < fake->seen; index++) {
		if (fake->seen_op[index] == op)
			count++;
	}
	pthread_mutex_unlock(&fake->lock);
	return count;
}

/* The "use" or "through" of the last request of one op. */
static int64_t
last_of(
	unsigned part,
	unsigned op,
	int through)
{
	struct fake *fake;
	unsigned index;
	int64_t value;

	fake = &fakes[part];
	value = -2;
	pthread_mutex_lock(&fake->lock);
	for (index = 0U; index < fake->seen; index++) {
		if (fake->seen_op[index] == op)
			value = through != 0 ? fake->seen_through[index] : fake->seen_use[index];
	}
	pthread_mutex_unlock(&fake->lock);
	return value;
}

/* Draws a frame after taking what the fakes answered. */
static void
draw(void)
{
	se_cloud_poll(&app);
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
		usleep(10000); \
	} \
	CHECK(condition); \
} while (0)

/* Moves the application's clock on, as the loop's tick does. */
static void
tick(
	uint64_t ms)
{
	se_ui_tick(&app, app.now + ms);
	draw();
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

/* Writes the record of an account in a daemon's directory of this case. */
static void
record(
	unsigned part,
	const char *id,
	const char *address)
{
	char path[1024];
	char directory[512];
	FILE *file;

	if (ol_kind_directory(fake_kinds[part], directory, sizeof(directory)) != 0)
		exit(1);
	snprintf(path, sizeof(path), "%s/%s", directory, id);
	(void)mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/%s/account.json", directory, id);
	file = fopen(path, "w");
	if (file == NULL)
		exit(1);
	fprintf(file, "{\"id\":\"%s\",\"service\":1,\"address\":\"%s\",\"uses\":7}", id, address);
	fclose(file);
}

/* The path of a file in a daemon's directory of an account. */
static int
there(
	unsigned part,
	const char *name)
{
	char path[1024];
	char directory[512];

	if (ol_kind_directory(fake_kinds[part], directory, sizeof(directory)) != 0)
		return 0;
	snprintf(path, sizeof(path), "%s/%s/%s", directory, ACCOUNT_ID, name);
	return access(path, F_OK) == 0;
}

/* Starts a case in a home of its own: the daemons' directories of the account, and their stand-ins untouched. */
static void
prepare(void)
{
	unsigned part;

	case_number++;
	snprintf(case_home, sizeof(case_home), "%s/%u", home_directory, case_number);
	(void)mkdir(case_home, 0700);
	setenv("HOME", case_home, 1);
	for (part = 0U; part < 3U; part++) {
		record(part, ACCOUNT_ID, "hanako@example.co.jp");
		fakes[part].mute = 0;
		fakes[part].unsent_error = 0;
		fakes[part].unsent_calls = 0U;
		fakes[part].copy[0] = fakes[part].copy[1] = 0;
		fakes[part].lost[0] = fakes[part].lost[1] = 0;
		fakes[part].hold_error = 0;
		fakes[part].keep_error = 0;
		fakes[part].keep_lost = -1;
		fakes[part].keep_mute = 0;
		fakes[part].forget_error = 0;
		fakes[part].forget_refusals = 0U;
		fakes[part].seen = 0U;
		fake_status(&fakes[part], ACCOUNT_ID, "idle");
	}
}

/* Gives every stand-in the same counts, first and later. */
static void
counts(
	unsigned part,
	int copy,
	int lost)
{
	fakes[part].copy[0] = fakes[part].copy[1] = copy;
	fakes[part].lost[0] = fakes[part].lost[1] = lost;
}

/* Opens the Cloud page of a scene in a window of a width, with the daemons answering. */
static void
open_page(
	int new_width,
	const char *language,
	const char *scene)
{
	unsigned part;

	for (part = 0U; part < 3U; part++)
		fake_start(&fakes[part]);
	width = new_width;
	height = 800;
	pixels = calloc((size_t)width * (size_t)height, sizeof(uint32_t));
	if (pixels == NULL || kl_canvas_init(&canvas, pixels, (size_t)width, width, height) != 0)
		exit(1);
	memset(&app, 0, sizeof(app));
	app.now = 3723000U;
	host_network_fake(&app, "wifi");
	host_cloud_fake(scene, "ok");
	se_palette_set();
	se_look_open(&app, NULL);
	se_ui_init(&app, &text, SE_PAGE_HOME);
	if (language != NULL)
		(void)kl_tr_open_directory("userland/desktop/locale", "settings", language);
	app.kl_app = NULL;
	app.kl_window = (struct kl_window *)&app;
	se_ui_go(&app, SE_PAGE_CLOUD);
	draw();
	UNTIL(app.cloud.sync.status[0].running != 0 && app.cloud.sync.status[1].running != 0 &&
	    app.cloud.sync.status[2].running != 0 && app.cloud.sync.status[0].count == 1U &&
	    app.cloud.sync.status[1].count == 1U && app.cloud.sync.status[2].count == 1U &&
	    app.cloud.listing == SE_CLOUD_LISTED);
}

static void
close_page(void)
{
	unsigned part;

	se_dialog_close(&app);
	se_cloud_close(&app);
	se_look_close(&app);
	se_storage_close(&app);
	kl_scroller_destroy(app.kinetic.scroller);
	kl_canvas_release(&canvas);
	free(pixels);
	for (part = 0U; part < 3U; part++)
		fake_stop(&fakes[part]);
}

/* Asks to remove the first account from its details. */
static void
remove_account(void)
{
	CHECK(click(ACCOUNT_FIRST + PART_DETAILS));
	CHECK(click(CANCEL));
}

/* Tells whether a text is made of whole UTF-8 characters. */
static int
whole(
	const char *text)
{
	const unsigned char *byte;
	unsigned follow;

	follow = 0U;
	for (byte = (const unsigned char *)text; *byte != '\0'; byte++) {
		if (follow != 0U) {
			if ((*byte & 0xc0U) != 0x80U)
				return 0;
			follow--;
			continue;
		}
		if ((*byte & 0x80U) == 0U)
			continue;
		if ((*byte & 0xe0U) == 0xc0U)
			follow = 1U;
		else if ((*byte & 0xf0U) == 0xe0U)
			follow = 2U;
		else if ((*byte & 0xf8U) == 0xf0U)
			follow = 3U;
		else
			return 0;
	}
	return follow == 0U;
}

/* Tells whether the popup's answers are all on the window. */
static int
answers_fit(void)
{
	int index;
	int i;

	draw();
	for (i = 0; i < 3; i++) {
		index = hit_of(i == 0 ? PRIMARY : (i == 1 ? CHOICE : CANCEL));
		if (index < 0)
			continue;
		if (app.hits[index].rect.y < 0 || app.hits[index].rect.y + app.hits[index].rect.height > height ||
		    app.hits[index].rect.x < 0 || app.hits[index].rect.x + app.hits[index].rect.width > width)
			return 0;
	}
	return 1;
}

/* Waits for the removal to reach a step. */
#define STEP(s) UNTIL(app.cloud.leave.state == (s))

/* Presses the account service's answer to the removal and waits for the end. */
static void
account_removed(void)
{
	host_cloud_event("removed");
	draw();
	draw();
}

/* Nothing to lose: the plain question, and every step in order. */
static void
test_nothing(void)
{
	int before;
	unsigned part;

	prepare();
	open_page(1180, NULL, "work");
	before = host_cloud_removals();
	remove_account();
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(strstr(app.dialog.body, "are erased") != NULL);
	CHECK(strstr(app.dialog.body, "withdrawn on Microsoft's page.") != NULL);
	CHECK(app.dialog.choice[0] == '\0');
	CHECK(strcmp(app.dialog.primary, "Remove Account") == 0);
	CHECK(click(PRIMARY));
	STEP(SE_CLOUD_LEAVE_ACCOUNT);
	CHECK(host_cloud_removals() == before + 1);
	for (part = 0U; part < 3U; part++) {
		CHECK(saw(part, OL_OP_UNSENT) == 2U);
		CHECK(saw(part, OL_OP_HOLD) == 1U);
		CHECK(saw(part, OL_OP_KEEP) == 0U);
		CHECK(saw(part, OL_OP_FORGET) == 1U);
		CHECK(saw(part, OL_OP_UNFORGET) == 0U);
		CHECK(last_of(part, OL_OP_HOLD, 0) == 0);
		CHECK(last_of(part, OL_OP_FORGET, 1) == 11);
	}
	account_removed();
	CHECK(app.cloud.leave.state == SE_CLOUD_LEAVE_NONE);
	CHECK(!app.dialog.open);
	CHECK(app.cloud.count == 0U);
	close_page();
}

/* Things to copy: three answers, Enter decides nothing, and Tab and Space choose. */
static void
test_copy(void)
{
	int before;

	prepare();
	counts(0U, 2, 0);
	counts(2U, 3, 0);
	open_page(1180, NULL, "work");
	before = host_cloud_removals();
	remove_account();
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(strcmp(app.dialog.primary, "Copy and Remove") == 0);
	CHECK(strcmp(app.dialog.choice, "Remove Without Copying") == 0);
	CHECK(strstr(app.dialog.body, "5 items (2.5 KB)") != NULL);
	CHECK(strstr(app.dialog.body, "2 drafts and messages waiting to be sent") != NULL);
	CHECK(strstr(app.dialog.body, "3 files") != NULL);
	CHECK(strstr(app.dialog.note, "Without a copy, 5 items are lost.") != NULL);
	CHECK(answers_fit());
	picture("copy");
	key(SE_KEY_ENTER);
	CHECK(app.cloud.leave.state == SE_CLOUD_LEAVE_CHOOSE);
	key(SE_KEY_SPACE);
	CHECK(app.cloud.leave.state == SE_CLOUD_LEAVE_CHOOSE);
	key(SE_KEY_TAB);
	CHECK(app.dialog.button_focus == PRIMARY);
	key(SE_KEY_SPACE);
	STEP(SE_CLOUD_LEAVE_ACCOUNT);
	CHECK(saw(0U, OL_OP_KEEP) == 1U && saw(1U, OL_OP_KEEP) == 0U && saw(2U, OL_OP_KEEP) == 1U);
	CHECK(last_of(0U, OL_OP_FORGET, 1) == 50 && last_of(1U, OL_OP_FORGET, 1) == 11);
	CHECK(host_cloud_removals() == before + 1);
	account_removed();
	STEP(SE_CLOUD_LEAVE_DONE);
	CHECK(strstr(app.dialog.body, "mail-kept") != NULL && strstr(app.dialog.body, "cloud-kept") != NULL);
	CHECK(click(CANCEL));
	CHECK(!app.dialog.open);
	close_page();
}

/* Only what would be lost: two answers, chosen by a button. */
static void
test_lost(void)
{
	prepare();
	counts(0U, 0, 1);
	open_page(1180, NULL, "work");
	remove_account();
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(app.dialog.choice[0] == '\0');
	CHECK(strcmp(app.dialog.primary, "Remove Account") == 0);
	CHECK(strstr(app.dialog.body, "1 change such as read marks") != NULL);
	key(SE_KEY_ENTER);
	CHECK(app.cloud.leave.state == SE_CLOUD_LEAVE_CHOOSE);
	CHECK(click(PRIMARY));
	STEP(SE_CLOUD_LEAVE_ACCOUNT);
	CHECK(saw(0U, OL_OP_KEEP) == 0U);
	close_page();
}

/* Both, without a copy: no KEEP; and more lost than shown is asked about again, then cancelled. */
static void
test_without(void)
{
	int before;

	prepare();
	counts(0U, 2, 1);
	open_page(1180, NULL, "work");
	remove_account();
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(app.dialog.choice[0] != '\0');
	CHECK(click(CHOICE));
	STEP(SE_CLOUD_LEAVE_ACCOUNT);
	CHECK(saw(0U, OL_OP_KEEP) == 0U && last_of(0U, OL_OP_FORGET, 1) == 11);
	close_page();

	prepare();
	counts(0U, 2, 0);
	fakes[0].lost[1] = 4;
	open_page(1180, NULL, "work");
	before = host_cloud_removals();
	remove_account();
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(click(CHOICE));
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(strstr(app.dialog.body, "4 changes") != NULL);
	CHECK(saw(0U, OL_OP_FORGET) == 0U);
	CHECK(click(CANCEL));
	CHECK(!app.dialog.open);
	UNTIL(saw(0U, OL_OP_RELEASE) == 1U && saw(1U, OL_OP_RELEASE) == 1U && saw(2U, OL_OP_RELEASE) == 1U);
	CHECK(host_cloud_removals() == before);
	close_page();
}

/* A copy that fails releases everything; a copy that finds more lost asks again, the copy kept. */
static void
test_keep(void)
{
	int before;

	prepare();
	counts(0U, 2, 0);
	fakes[0].keep_error = ENOSPC;
	open_page(1180, NULL, "work");
	before = host_cloud_removals();
	remove_account();
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(click(PRIMARY));
	STEP(SE_CLOUD_LEAVE_FAILED);
	CHECK(strstr(app.dialog.body, "not enough space") != NULL);
	UNTIL(saw(0U, OL_OP_RELEASE) == 1U && saw(2U, OL_OP_RELEASE) == 1U);
	CHECK(saw(0U, OL_OP_FORGET) == 0U && host_cloud_removals() == before);
	CHECK(app.dialog.choice[0] == '\0');
	close_page();

	prepare();
	counts(0U, 2, 0);
	fakes[0].keep_lost = 3;
	open_page(1180, NULL, "work");
	remove_account();
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(click(PRIMARY));
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(app.cloud.leave.copied != 0);
	CHECK(app.dialog.choice[0] == '\0' && strcmp(app.dialog.primary, "Remove Account") == 0);
	CHECK(strstr(app.dialog.body, "3 changes") != NULL);
	CHECK(click(PRIMARY));
	STEP(SE_CLOUD_LEAVE_ACCOUNT);
	CHECK(saw(0U, OL_OP_KEEP) == 1U && last_of(0U, OL_OP_FORGET, 1) == 50);
	close_page();

	/* A copy under way may be cancelled. */
	prepare();
	counts(0U, 2, 0);
	fakes[0].keep_mute = 1;
	open_page(1180, NULL, "work");
	remove_account();
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(click(PRIMARY));
	STEP(SE_CLOUD_LEAVE_KEEP);
	CHECK(strstr(app.dialog.busy_text, "Copying") != NULL);
	CHECK(click(CANCEL));
	CHECK(!app.dialog.open);
	UNTIL(saw(0U, OL_OP_RELEASE) == 1U);
	close_page();
}

/* A mark refused because something came since: all taken back and asked again. */
static void
test_again(void)
{
	int before;

	prepare();
	counts(0U, 0, 1);
	fakes[1].forget_error = EAGAIN;
	fakes[1].forget_refusals = 1U;
	open_page(1180, NULL, "work");
	before = host_cloud_removals();
	remove_account();
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(click(PRIMARY));
	UNTIL(saw(0U, OL_OP_UNFORGET) == 1U && saw(0U, OL_OP_UNSENT) == 3U);
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(host_cloud_removals() == before);
	CHECK(click(PRIMARY));
	STEP(SE_CLOUD_LEAVE_ACCOUNT);
	CHECK(host_cloud_removals() == before + 1);
	close_page();
}

/* Files in use: two answers, nothing asked of the account service, and Try Again goes on. */
static void
test_busy(void)
{
	int before;
	unsigned round;

	prepare();
	fakes[2].unsent_error = EBUSY;
	open_page(1180, NULL, "work");
	before = host_cloud_removals();
	remove_account();
	STEP(SE_CLOUD_LEAVE_FAILED);
	CHECK(strstr(app.dialog.body, "in use") != NULL);
	CHECK(strcmp(app.dialog.primary, "Try Again") == 0);
	CHECK(app.dialog.choice[0] == '\0');
	fakes[2].unsent_error = 0;
	CHECK(click(PRIMARY));
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(host_cloud_removals() == before);
	close_page();

	/* Busy at the hold: asked again for a while, then all released and said. */
	prepare();
	counts(0U, 0, 1);
	fakes[2].hold_error = EBUSY;
	open_page(1180, NULL, "work");
	before = host_cloud_removals();
	remove_account();
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(click(PRIMARY));
	for (round = 0U; round < 200U && app.cloud.leave.state == SE_CLOUD_LEAVE_HOLD; round++) {
		tick(500U);
		usleep(20000);
	}
	STEP(SE_CLOUD_LEAVE_FAILED);
	CHECK(strstr(app.dialog.body, "in use") != NULL);
	CHECK(saw(2U, OL_OP_HOLD) >= 3U);
	UNTIL(saw(0U, OL_OP_RELEASE) >= 1U);
	CHECK(host_cloud_removals() == before);
	close_page();
}

/* A daemon that does not answer: the copies may be left, a token in each before the account goes. */
static void
test_silent(void)
{
	int before;
	char path[1024];
	char directory[512];

	prepare();
	fakes[1].mute = 1;
	open_page(1180, NULL, "work");
	before = host_cloud_removals();
	remove_account();
	STEP(SE_CLOUD_LEAVE_CHECK);
	tick(91000U);
	STEP(SE_CLOUD_LEAVE_FAILED);
	CHECK(strstr(app.dialog.body, "does not answer") != NULL);
	CHECK(strcmp(app.dialog.choice, "Remove and Leave the Copy") == 0);
	CHECK(strstr(app.dialog.note, "Nothing is erased.") != NULL);
	picture("silent");
	CHECK(host_cloud_removals() == before);
	key(SE_KEY_ENTER);
	CHECK(app.cloud.leave.state == SE_CLOUD_LEAVE_FAILED);
	CHECK(click(CHOICE));
	STEP(SE_CLOUD_LEAVE_ACCOUNT);
	CHECK(host_cloud_removals() == before + 1);
	CHECK(there(0U, "stay.json") && there(1U, "stay.json") && there(2U, "stay.json"));
	CHECK(saw(0U, OL_OP_FORGET) == 0U);
	account_removed();
	STEP(SE_CLOUD_LEAVE_DONE);
	CHECK(strstr(app.dialog.body, "The copy stays.") != NULL);
	close_page();

	/* A token that cannot be written: the account service is not asked. */
	prepare();
	fakes[1].mute = 1;
	open_page(1180, NULL, "work");
	before = host_cloud_removals();
	remove_account();
	tick(91000U);
	STEP(SE_CLOUD_LEAVE_FAILED);
	if (ol_kind_directory("cloud", directory, sizeof(directory)) != 0)
		exit(1);
	snprintf(path, sizeof(path), "%s/%s", directory, ACCOUNT_ID);
	CHECK(chmod(path, 0500) == 0);
	CHECK(click(CHOICE));
	STEP(SE_CLOUD_LEAVE_FAILED);
	CHECK(strstr(app.dialog.body, "cannot save") != NULL);
	CHECK(host_cloud_removals() == before);
	CHECK(chmod(path, 0700) == 0);
	close_page();
}

/* The account service failing, and its connection lost: taken back. */
static void
test_account_service(void)
{
	prepare();
	open_page(1180, NULL, "work");
	remove_account();
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(click(PRIMARY));
	STEP(SE_CLOUD_LEAVE_ACCOUNT);
	CHECK(!click(CANCEL));
	host_cloud_event("remove-failed");
	STEP(SE_CLOUD_LEAVE_FAILED);
	CHECK(strstr(app.dialog.body, "could not be removed") != NULL);
	UNTIL(saw(0U, OL_OP_UNFORGET) == 1U && saw(0U, OL_OP_RELEASE) == 1U);
	close_page();

	prepare();
	open_page(1180, NULL, "work");
	remove_account();
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(click(PRIMARY));
	STEP(SE_CLOUD_LEAVE_ACCOUNT);
	host_cloud_event("lost");
	STEP(SE_CLOUD_LEAVE_FAILED);
	UNTIL(saw(2U, OL_OP_UNFORGET) == 1U && saw(2U, OL_OP_RELEASE) == 1U);
	close_page();
}

/* Turning a use off: that daemon alone, the HOLD naming the use, no question with nothing to lose. */
static void
test_turn_off(void)
{
	int uses;
	int removals;

	prepare();
	open_page(1180, NULL, "work");
	uses = host_cloud_use_changes();
	removals = host_cloud_removals();
	CHECK(click(ACCOUNT_FIRST + 0));
	UNTIL(app.cloud.leave.state == SE_CLOUD_LEAVE_NONE && host_cloud_use_changes() == uses + 1);
	CHECK(saw(0U, OL_OP_FORGET) == 1U && saw(0U, OL_OP_HOLD) == 1U);
	CHECK(last_of(0U, OL_OP_HOLD, 0) == 1);
	CHECK(saw(1U, OL_OP_UNSENT) == 0U && saw(2U, OL_OP_UNSENT) == 0U);
	CHECK(host_cloud_removals() == removals);
	CHECK(!app.dialog.open);
	close_page();

	prepare();
	counts(2U, 1, 0);
	open_page(1180, NULL, "work");
	CHECK(click(ACCOUNT_FIRST + 2));
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(strstr(app.dialog.title, "Turn off Storage for") != NULL);
	CHECK(strcmp(app.dialog.primary, "Copy and Turn Off") == 0);
	CHECK(strcmp(app.dialog.choice, "Turn Off Without Copying") == 0);
	CHECK(strstr(app.dialog.body, "sign-in information") == NULL);
	key(SE_KEY_ESC);
	CHECK(!app.dialog.open);
	close_page();
}

/* The cards of copies left: of an account not listed, and of a use that is off. */
static void
test_left(void)
{
	int removals;

	prepare();
	record(0U, ORPHAN_ID, "old@example.org");
	fake_status(&fakes[0], ORPHAN_ID, "missing");
	open_page(1180, NULL, "work");
	UNTIL(app.cloud.orphan_count == 1U);
	CHECK(strcmp(app.cloud.orphans[0].address, "old@example.org") == 0);
	CHECK(hit_of(ORPHAN_FIRST) >= 0);
	picture("orphan");
	removals = host_cloud_removals();
	CHECK(click(ORPHAN_FIRST));
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(strstr(app.dialog.title, "Erase the copy of old@example.org?") != NULL);
	CHECK(strcmp(app.dialog.primary, "Erase the Copy") == 0);
	CHECK(click(PRIMARY));
	UNTIL(app.cloud.leave.state == SE_CLOUD_LEAVE_NONE);
	CHECK(saw(0U, OL_OP_FORGET) == 1U && saw(1U, OL_OP_UNSENT) == 0U);
	CHECK(host_cloud_removals() == removals);
	close_page();

	/* The Apple account's storage is off and kept as missing. */
	prepare();
	fake_status(&fakes[0], ACCOUNT_ID, "missing");
	open_page(1180, NULL, "work");
	app.cloud.accounts[0].uses = 0x6U;
	draw();
	CHECK(hit_of(ERASE_FIRST + 0) >= 0);
	picture("copy-left");
	CHECK(click(ERASE_FIRST + 0));
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(saw(0U, OL_OP_UNSENT) == 1U && saw(2U, OL_OP_UNSENT) == 0U);
	CHECK(click(PRIMARY));
	UNTIL(app.cloud.leave.state == SE_CLOUD_LEAVE_NONE);
	CHECK(last_of(0U, OL_OP_HOLD, 0) == 1);
	close_page();
}

/* The window's end while the daemons are held: released. */
static void
test_window(void)
{
	prepare();
	counts(0U, 2, 0);
	fakes[0].keep_mute = 1;
	open_page(1180, NULL, "work");
	remove_account();
	STEP(SE_CLOUD_LEAVE_CHOOSE);
	CHECK(click(PRIMARY));
	STEP(SE_CLOUD_LEAVE_KEEP);
	se_cloud_leave_end(&app);
	CHECK(app.cloud.leave.state == SE_CLOUD_LEAVE_NONE);
	UNTIL(saw(0U, OL_OP_RELEASE) == 1U);
	close_page();
}

/* The popup in every language in a narrow and a wide window. */
static void
test_languages(void)
{
	static const char *const languages[] = { "en", "ja", "de", "fr", "es", "zh" };
	static const int widths[] = { 480, 800 };
	char name[64];
	unsigned language;
	unsigned size;

	for (language = 0U; language < sizeof(languages) / sizeof(languages[0]); language++) {
		for (size = 0U; size < 2U; size++) {
			prepare();
			counts(0U, 2, 1);
			counts(1U, 1, 0);
			counts(2U, 3, 2);
			open_page(widths[size], language == 0U ? NULL : languages[language], "work");
			remove_account();
			STEP(SE_CLOUD_LEAVE_CHOOSE);
			CHECK(answers_fit());
			CHECK(whole(app.dialog.body) && whole(app.dialog.note));
			CHECK(strlen(app.dialog.body) + 4U < sizeof(app.dialog.body));
			snprintf(name, sizeof(name), "popup-%s-%d", languages[language], widths[size]);
			picture(name);
			close_page();
		}
	}
}

int
main(
	int argc,
	char **argv)
{
	const char *fallback;
	unsigned index;

	if (argc != 3)
		return 2;
	home_directory = argv[1];
	picture_directory = argv[2];
	setvbuf(stdout, NULL, _IOLBF, 0);
	for (index = 0U; index < 3U; index++) {
		fakes[index].kind = fake_kinds[index];
		pthread_mutex_init(&fakes[index].lock, NULL);
	}
	fallback = "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf";
	if (access(fallback, R_OK) != 0)
		fallback = NULL;
	kl_text_companions("userland/desktop/fonts/mahora/Mahora-Bold.ttf", "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf");
	if (kl_text_open(&text, "userland/desktop/fonts/mahora/Mahora-Regular.ttf", fallback) != 0)
		return 2;

	test_nothing();
	test_copy();
	test_lost();
	test_without();
	test_keep();
	test_again();
	test_busy();
	test_silent();
	test_account_service();
	test_turn_off();
	test_left();
	test_window();
	test_languages();

	for (index = 0U; index < 3U; index++)
		free(fakes[index].status);
	kl_text_close(&text);
	printf("checks %d, failed %d\n", checks, failures);
	printf("settings-cloud-leave: %s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}
