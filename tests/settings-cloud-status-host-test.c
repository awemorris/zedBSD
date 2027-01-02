/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the sync lines of the Cloud page (settings/cloud.c and
 * settings/page-cloud.c) on the fake online accounts of
 * tests/settings-host-stubs.c: the sentence of every state of a daemon, and
 * the page against stand-in daemons on their control sockets: open, lose
 * and find them again, the requests of the buttons and the keyboard, a
 * refusal and its passing, and a card within narrow and wide windows.  Run
 * by settings-cloud-status-host-test.sh.
 *
 *   settings-cloud-status-host-test LIBEXECDIR PICTUREDIR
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

/* The page's controls (settings/page-cloud.c). */
#define ACCOUNT_FIRST	100
#define ACCOUNT_PARTS	8
#define PART_DETAILS	3
#define PART_SYNC	5
#define PART_PAUSE	6

#define CHECK(condition) check((condition) != 0, #condition, __LINE__)

/* The most requests a stand-in daemon remembers, and how long a state may take to arrive. */
#define SEEN		32
#define WAIT_MS		8000

/*
 * A stand-in daemon: its thread's own server on the kind's socket, the
 * status it reports, the error it answers requests with, and the requests
 * it saw with their accounts.
 */
struct fake {
	const char *kind;
	pthread_t thread;
	pthread_mutex_t lock;
	int running;
	int stop;
	int ready;
	int dirty;
	int error;
	char path[256];
	char *status;
	size_t status_length;
	unsigned seen_op[SEEN];
	char seen_id[SEEN][33];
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
static const char *libexec_directory;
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

/* Answers the requests that came and keeps them. */
static void
fake_requests(
	struct fake *fake,
	struct ol_control_server *server)
{
	struct ol_control_request request;
	struct mj_value *root;
	const char *id;
	int error;
	int parsed;

	while (ol_control_server_take(server, &request) != 0) {
		root = NULL;
		id = NULL;
		parsed = ol_json_parse(request.json, request.length, &root);
		if (parsed == 0)
			id = ol_json_text(root, "account");
		pthread_mutex_lock(&fake->lock);
		if (fake->seen < SEEN) {
			fake->seen_op[fake->seen] = request.op;
			snprintf(fake->seen_id[fake->seen], sizeof(fake->seen_id[0]), "%s", id != NULL ? id : "");
			fake->seen++;
		}
		error = fake->error;
		pthread_mutex_unlock(&fake->lock);
		(void)ol_control_server_reply_error(server, request.client_id, request.request, error);
		if (parsed == 0)
			mj_free(root);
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

/* Gives a stand-in daemon its status: one account (none when id is NULL). */
static void
fake_status(
	struct fake *fake,
	const struct ol_status_account *account)
{
	char *json;
	size_t length;

	json = NULL;
	length = 0U;
	if (ol_status_to_json(fake->kind, account, account != NULL ? 1U : 0U, &json, &length) != 0)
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
	char directory[192];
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

/* Counts the requests of one kind a daemon saw for one account. */
static unsigned
fake_saw(
	struct fake *fake,
	unsigned op,
	const char *id)
{
	unsigned index;
	unsigned count;

	count = 0U;
	pthread_mutex_lock(&fake->lock);
	for (index = 0U; index < fake->seen; index++) {
		if (fake->seen_op[index] == op && strcmp(fake->seen_id[index], id) == 0)
			count++;
	}
	pthread_mutex_unlock(&fake->lock);
	return count;
}

static void
fake_forget(void)
{
	unsigned index;

	for (index = 0U; index < 3U; index++) {
		pthread_mutex_lock(&fakes[index].lock);
		fakes[index].seen = 0U;
		pthread_mutex_unlock(&fakes[index].lock);
	}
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

/* Opens the Cloud page in a window of a width, with a scene of accounts. */
static void
start(
	int new_width,
	const char *language,
	const char *scene)
{
	width = new_width;
	height = 900;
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

/* A daemon's status of the first account. */
static struct ol_status_account
entry_of(
	const char *phase,
	int64_t last,
	uint32_t pending,
	uint32_t blocked,
	const char *error)
{
	struct ol_status_account entry;

	memset(&entry, 0, sizeof(entry));
	snprintf(entry.id, sizeof(entry.id), "%032x", 1);
	snprintf(entry.phase, sizeof(entry.phase), "%s", phase);
	entry.last = last;
	entry.pending = pending;
	entry.blocked = blocked;
	entry.total = -1;
	ol_work_clear(&entry.work);
	snprintf(entry.error, sizeof(entry.error), "%s", error);
	return entry;
}

/* Puts a list of the service under way on a status: the items known and their whole (-1: unknown). */
static void
work_lists(
	struct ol_status_account *entry,
	int64_t done,
	int64_t total)
{
	entry->work.listing = 1;
	entry->work.list_done = done;
	entry->work.list_total = total;
}

/* Puts files being sent and fetched on a status, with the percents of their bytes (-1: unknown). */
static void
work_moves(
	struct ol_status_account *entry,
	int64_t up_files,
	int64_t up_all,
	int up_percent,
	int64_t down_files,
	int64_t down_all,
	int down_percent,
	int percent)
{
	entry->work.up_files = up_files;
	entry->work.up_all = up_all;
	entry->work.up_percent = up_percent;
	entry->work.down_files = down_files;
	entry->work.down_all = down_all;
	entry->work.down_percent = down_percent;
	entry->work.percent = percent;
}

/* Says one state and compares the sentence and its kind. */
static void
line_is(
	const struct ol_status_account *entry,
	int running,
	int64_t now,
	unsigned part,
	int kind,
	const char *words,
	int line)
{
	struct se_cloud_account account;
	struct ol_status status;
	char said[512];
	int got;

	memset(&account, 0, sizeof(account));
	snprintf(account.id, sizeof(account.id), "%032x", 1);
	account.state = KL_ONLINE_OK;
	memset(&status, 0, sizeof(status));
	status.running = running;
	if (entry != NULL) {
		status.count = 1U;
		status.accounts[0] = *entry;
	}
	got = se_cloud_sync_line(&account, part, &status, now, said, sizeof(said));
	checks++;
	if (got != kind || strcmp(said, words) != 0) {
		failures++;
		printf("CHECK FAILED line %d: got %d \"%s\", wanted %d \"%s\"\n", line, got, said, kind, words);
	}
}

#define LINE(entry, kind, words) line_is(&(entry), 1, now, 0U, (kind), (words), __LINE__)
#define PART_LINE(entry, part, kind, words) line_is(&(entry), 1, now, (part), (kind), (words), __LINE__)

/* Every row of the table of sentences, and the edges of its numbers. */
static void
test_lines(void)
{
	struct ol_status_account e;
	struct se_cloud_account account;
	struct ol_status status;
	struct tm parts;
	char said[512];
	int64_t now;
	int64_t today;
	int64_t yesterday;

	/* Noon of one day; 10:32 that day and the day before. */
	memset(&parts, 0, sizeof(parts));
	parts.tm_year = 126;
	parts.tm_mon = 2;
	parts.tm_mday = 15;
	parts.tm_hour = 12;
	parts.tm_isdst = -1;
	now = (int64_t)mktime(&parts);
	parts.tm_hour = 10;
	parts.tm_min = 32;
	parts.tm_isdst = -1;
	today = (int64_t)mktime(&parts);
	parts.tm_mday = 14;
	parts.tm_isdst = -1;
	yesterday = (int64_t)mktime(&parts);

	/* A sign-in: nothing. */
	memset(&account, 0, sizeof(account));
	account.state = KL_ONLINE_SIGN_IN;
	memset(&status, 0, sizeof(status));
	CHECK(se_cloud_sync_line(&account, 0U, &status, now, said, sizeof(said)) == SE_CLOUD_LINE_NONE);
	CHECK(said[0] == '\0');

	/* A daemon that does not run, whatever it last said. */
	e = entry_of("idle", today, 3U, 3U, "full");
	line_is(&e, 0, now, 0U, SE_CLOUD_LINE_PLAIN, "Syncing is not running", __LINE__);

	/* Removal under way, before the pause and the refusals. */
	e = entry_of("held", today, 2U, 2U, "");
	e.paused = 1;
	LINE(e, SE_CLOUD_LINE_PLAIN, "Getting ready to remove");
	e = entry_of("keeping", today, 0U, 0U, "");
	LINE(e, SE_CLOUD_LINE_PLAIN, "Getting ready to remove");

	/* Off, with 0, 1 and 2 changes kept; before the blocked ones. */
	e = entry_of("paused", today, 0U, 0U, "");
	LINE(e, SE_CLOUD_LINE_PLAIN, "Off");
	e = entry_of("paused", today, 1U, 1U, "");
	LINE(e, SE_CLOUD_LINE_PLAIN, "Off \xc2\xb7 1 change kept");
	e = entry_of("idle", today, 2U, 0U, "");
	e.paused = 1;
	LINE(e, SE_CLOUD_LINE_PLAIN, "Off \xc2\xb7 2 changes kept");

	/* Blocked changes, 1 and 2, naming the use's app. */
	e = entry_of("denied", today, 1U, 1U, "denied");
	LINE(e, SE_CLOUD_LINE_BAD, "1 change could not be saved. Open Mail to check it.");
	e = entry_of("idle", today, 2U, 2U, "");
	PART_LINE(e, 1U, SE_CLOUD_LINE_BAD, "2 changes could not be saved. Open Calendar to check them.");
	PART_LINE(e, 2U, SE_CLOUD_LINE_BAD, "2 changes could not be saved. Open Files to check them.");

	/* The account's troubles, by phase or by word. */
	e = entry_of("denied", today, 0U, 0U, "denied");
	LINE(e, SE_CLOUD_LINE_BAD, "This cannot be used with this account.");
	e = entry_of("idle", today, 0U, 0U, "denied");
	LINE(e, SE_CLOUD_LINE_BAD, "This cannot be used with this account.");
	e = entry_of("full", today, 0U, 0U, "full");
	LINE(e, SE_CLOUD_LINE_BAD, "The service is out of storage.");

	/* A damaged record, also while it is fetched again; a newer one; another. */
	e = entry_of("broken", today, 0U, 0U, "damaged");
	LINE(e, SE_CLOUD_LINE_BAD, "The record on this computer was damaged, so it is being fetched again.");
	e = entry_of("syncing", today, 0U, 0U, "damaged");
	LINE(e, SE_CLOUD_LINE_BAD, "The record on this computer was damaged, so it is being fetched again.");
	e = entry_of("broken", today, 0U, 0U, "newer");
	LINE(e, SE_CLOUD_LINE_BAD, "This record was created by a newer version and cannot sync here. Update the system to continue. Nothing was erased.");
	e = entry_of("broken", today, 0U, 0U, "");
	LINE(e, SE_CLOUD_LINE_BAD, "It cannot be saved on this computer. Check the free space.");

	/* The folder of the clouds, by the reason. */
	e = entry_of("broken", today, 0U, 0U, "cloud_folder");
	LINE(e, SE_CLOUD_LINE_BAD, "~/Cloud is a link or a file, not a folder, so the cloud files cannot be shown. Rename it or move it to another folder.");
	e = entry_of("broken", today, 0U, 0U, "cloud_access");
	LINE(e, SE_CLOUD_LINE_BAD, "The folder ~/Cloud cannot be created or changed, so the cloud files cannot be shown. Check the permissions of the home folder and of ~/Cloud.");
	e = entry_of("broken", today, 0U, 0U, "disk");
	LINE(e, SE_CLOUD_LINE_BAD, "This computer is out of storage. Free up some space on this computer.");

	/* The cloud's folder. */
	e = entry_of("idle", today, 0U, 0U, "mount");
	PART_LINE(e, 2U, SE_CLOUD_LINE_BAD, "A folder cannot be created in this location. Check Settings.");
	e = entry_of("idle", today, 0U, 0U, "crowded");
	PART_LINE(e, 2U, SE_CLOUD_LINE_BAD, "There are too many files, so only some are shown.");

	/* Offline, with and without a sync before. */
	e = entry_of("offline", today, 0U, 0U, "offline");
	LINE(e, SE_CLOUD_LINE_PLAIN, "Offline (last synced 10:32)");
	e = entry_of("offline", 0, 0U, 0U, "offline");
	LINE(e, SE_CLOUD_LINE_PLAIN, "Offline");

	/* Under way: the progress, then the changes to send, then the sync. */
	e = entry_of("syncing", today, 5U, 0U, "");
	e.total = 200;
	e.done = 30;
	LINE(e, SE_CLOUD_LINE_PLAIN, "Syncing (30 of 200)");
	e = entry_of("syncing", today, 1U, 0U, "");
	LINE(e, SE_CLOUD_LINE_PLAIN, "Sending 1 change");
	e = entry_of("waiting", today, 120U, 0U, "service");
	LINE(e, SE_CLOUD_LINE_PLAIN, "Sending 120 changes");
	e = entry_of("syncing", today, 0U, 0U, "");
	LINE(e, SE_CLOUD_LINE_PLAIN, "Syncing");
	e = entry_of("syncing", today, 0U, 0U, "");
	e.total = 0;
	LINE(e, SE_CLOUD_LINE_PLAIN, "Syncing");

	/* A list under way: the items alone, with the whole of the last one, and never past 99. */
	e = entry_of("syncing", 0, 0U, 0U, "");
	work_lists(&e, 120500, -1);
	PART_LINE(e, 2U, SE_CLOUD_LINE_PLAIN, "Listing 120,500 items");
	work_lists(&e, 120500, 249300);
	PART_LINE(e, 2U, SE_CLOUD_LINE_PLAIN, "Listing 120,500 of about 249,300 items (48%)");
	work_lists(&e, 249300, 249300);
	PART_LINE(e, 2U, SE_CLOUD_LINE_PLAIN, "Listing 249,300 of about 249,300 items (99%)");
	work_lists(&e, 999, 0);
	PART_LINE(e, 2U, SE_CLOUD_LINE_PLAIN, "Listing 999 items");

	/* A list that waits for the service, and one stopped by the network or the switch. */
	e = entry_of("waiting", 0, 0U, 0U, "service");
	work_lists(&e, 120500, 249300);
	PART_LINE(e, 2U, SE_CLOUD_LINE_PLAIN, "Waiting for the service (120,500 items so far)");
	e = entry_of("offline", 0, 0U, 0U, "offline");
	work_lists(&e, 120500, 249300);
	PART_LINE(e, 2U, SE_CLOUD_LINE_PLAIN, "Offline - the list is not complete (120,500 items)");
	e = entry_of("idle", today, 0U, 0U, "offline");
	work_lists(&e, 1000, -1);
	PART_LINE(e, 2U, SE_CLOUD_LINE_PLAIN, "Offline - the list is not complete (1,000 items)");
	e = entry_of("paused", today, 0U, 0U, "");
	work_lists(&e, 120500, 249300);
	PART_LINE(e, 2U, SE_CLOUD_LINE_PLAIN, "Off - the list is not complete (120,500 items)");
	e = entry_of("paused", today, 2U, 0U, "");
	work_lists(&e, 120500, -1);
	PART_LINE(e, 2U, SE_CLOUD_LINE_PLAIN, "Off \xc2\xb7 2 changes kept");

	/* Files sent, fetched and both, with and without a percent. */
	e = entry_of("idle", today, 0U, 0U, "");
	work_moves(&e, 3, 12, 45, 0, 0, -1, 45);
	PART_LINE(e, 2U, SE_CLOUD_LINE_PLAIN, "Uploading 3 of 12 (45%)");
	work_moves(&e, 3, 12, -1, 0, 0, -1, -1);
	PART_LINE(e, 2U, SE_CLOUD_LINE_PLAIN, "Uploading 3 of 12");
	work_moves(&e, 1200, 2500, 48, 0, 0, -1, 48);
	PART_LINE(e, 2U, SE_CLOUD_LINE_PLAIN, "Uploading 1,200 of 2,500 (48%)");
	work_moves(&e, 0, 0, -1, 3, 12, 45, 45);
	PART_LINE(e, 2U, SE_CLOUD_LINE_PLAIN, "Downloading 3 of 12 (45%)");
	work_moves(&e, 0, 0, -1, 3, 12, -1, -1);
	PART_LINE(e, 2U, SE_CLOUD_LINE_PLAIN, "Downloading 3 of 12");
	work_moves(&e, 3, 12, 45, 2, 8, 20, 38);
	PART_LINE(e, 2U, SE_CLOUD_LINE_PLAIN, "Syncing 5 of 20 (38%)");
	work_moves(&e, 3, 12, -1, 2, 8, -1, -1);
	PART_LINE(e, 2U, SE_CLOUD_LINE_PLAIN, "Syncing 5 of 20");

	/* A fault stays said over the files being sent. */
	e = entry_of("syncing", today, 1U, 1U, "");
	work_moves(&e, 3, 12, 45, 0, 0, -1, 45);
	PART_LINE(e, 2U, SE_CLOUD_LINE_BAD, "1 change could not be saved. Open Files to check it.");
	e = entry_of("full", today, 0U, 0U, "full");
	work_moves(&e, 3, 12, 45, 0, 0, -1, 45);
	PART_LINE(e, 2U, SE_CLOUD_LINE_BAD, "The service is out of storage.");

	/* The storage's total is of bytes, so it is not said as items; the mail's is. */
	e = entry_of("syncing", today, 0U, 0U, "");
	e.total = 200;
	e.done = 30;
	PART_LINE(e, 2U, SE_CLOUD_LINE_PLAIN, "Syncing");
	LINE(e, SE_CLOUD_LINE_PLAIN, "Syncing (30 of 200)");

	/* Never through once: getting ready, or trying again after the service's failure. */
	e = entry_of("idle", 0, 0U, 0U, "");
	LINE(e, SE_CLOUD_LINE_PLAIN, "Getting ready");
	e = entry_of("syncing", 0, 0U, 0U, "");
	LINE(e, SE_CLOUD_LINE_PLAIN, "Getting ready");
	e = entry_of("waiting", 0, 0U, 0U, "service");
	LINE(e, SE_CLOUD_LINE_PLAIN, "Trying again");
	e = entry_of("waiting", 0, 0U, 0U, "");
	LINE(e, SE_CLOUD_LINE_PLAIN, "Getting ready");
	line_is(NULL, 1, now, 0U, SE_CLOUD_LINE_PLAIN, "Getting ready", __LINE__);

	/* At rest: today, another day, and waiting for the service after once. */
	e = entry_of("idle", today, 0U, 0U, "");
	LINE(e, SE_CLOUD_LINE_PLAIN, "Last synced 10:32");
	e = entry_of("idle", yesterday, 0U, 0U, "");
	LINE(e, SE_CLOUD_LINE_PLAIN, "Last synced 2026-03-14");
	e = entry_of("waiting", today, 0U, 0U, "service");
	LINE(e, SE_CLOUD_LINE_PLAIN, "Last synced 10:32");
}

/* Sets the status of all three daemons for the first account. */
static void
all_idle(void)
{
	struct ol_status_account e;
	unsigned index;

	e = entry_of("idle", (int64_t)time(NULL), 0U, 0U, "");
	for (index = 0U; index < 3U; index++)
		fake_status(&fakes[index], &e);
}

/* Leaves the list of files that could not be synced out of the waits, which are its own test's. */
static void
files_quiet(void)
{
	app.cloud.files.stale = 0U;
	app.cloud.files.fetching = 0U;
}

/* The page against the stand-in daemons. */
static void
test_page(void)
{
	struct ol_status_account e;
	char id[33];
	char path[512];
	int first;
	int hit;
	int details;
	int count;

	snprintf(id, sizeof(id), "%032x", 1);
	first = ACCOUNT_FIRST;

	/* The calendar's daemon is installed but does not run. */
	fake_start(&fakes[0]);
	fake_start(&fakes[2]);
	all_idle();
	start(1180, NULL, "work");
	CHECK(app.cloud.sync.installed == 0x7U);
	UNTIL(app.cloud.sync.status[0].running != 0 && app.cloud.sync.status[2].running != 0 &&
	    app.cloud.sync.status[0].count == 1U && app.cloud.sync.status[2].count == 1U);
	CHECK(app.cloud.sync.status[1].running == 0);
	CHECK(hit_of(first + PART_SYNC) >= 0);
	CHECK(hit_of(first + PART_PAUSE) >= 0);
	picture("page-1180");

	/* Sync Now goes to each running daemon, naming the account. */
	fake_forget();
	CHECK(click(first + PART_SYNC));
	UNTIL(fake_saw(&fakes[0], OL_OP_SYNC, id) == 1U && fake_saw(&fakes[2], OL_OP_SYNC, id) == 1U);
	CHECK(fake_saw(&fakes[1], OL_OP_SYNC, id) == 0U);
	CHECK(app.cloud.accounts[0].failed_until == 0U);

	/* Stop: each running daemon is told, and the card follows its word. */
	fake_forget();
	CHECK(click(first + PART_PAUSE));
	UNTIL(fake_saw(&fakes[0], OL_OP_PAUSE, id) == 1U && fake_saw(&fakes[2], OL_OP_PAUSE, id) == 1U);
	e = entry_of("paused", 1, 2U, 0U, "");
	e.paused = 1;
	fake_status(&fakes[0], &e);
	fake_status(&fakes[2], &e);
	UNTIL(se_cloud_sync_paused(&app, &app.cloud.accounts[0]) != 0);
	CHECK(hit_of(first + PART_SYNC) < 0);
	CHECK(hit_of(first + PART_PAUSE) >= 0);
	picture("page-paused");

	/* Start again. */
	fake_forget();
	CHECK(click(first + PART_PAUSE));
	UNTIL(fake_saw(&fakes[0], OL_OP_RESUME, id) == 1U && fake_saw(&fakes[2], OL_OP_RESUME, id) == 1U);
	all_idle();
	UNTIL(se_cloud_sync_paused(&app, &app.cloud.accounts[0]) == 0);

	/* A refusal is said for five seconds. */
	fakes[2].error = EPERM;
	CHECK(click(first + PART_SYNC));
	UNTIL(app.cloud.accounts[0].failed_until != 0U);
	CHECK(app.cloud.accounts[0].failed_until == app.now + SE_CLOUD_FAILED_MS);
	files_quiet();
	CHECK(se_cloud_wait(&app, app.now) == (int)SE_CLOUD_FAILED_MS);
	CHECK(se_ui_wait(&app, app.now) == (int)SE_CLOUD_FAILED_MS);
	picture("page-failed");
	se_ui_tick(&app, app.now + SE_CLOUD_FAILED_MS - 1U);
	CHECK(app.cloud.accounts[0].failed_until != 0U);
	se_ui_tick(&app, app.now + 2U);
	CHECK(app.cloud.accounts[0].failed_until == 0U);
	files_quiet();
	CHECK(se_cloud_wait(&app, app.now) == -1);
	fakes[2].error = 0;

	/* The keyboard: Tab reaches Sync Now then Stop after the switches, and Enter presses. */
	app.cloud.focus = 0;
	draw();
	for (count = 0; count < 20 && app.cloud.focus != first + 2; count++)
		key(SE_KEY_TAB);
	CHECK(app.cloud.focus == first + 2);
	key(SE_KEY_TAB);
	CHECK(app.cloud.focus == first + PART_SYNC);
	fake_forget();
	key(SE_KEY_ENTER);
	UNTIL(fake_saw(&fakes[0], OL_OP_SYNC, id) == 1U);
	key(SE_KEY_TAB);
	CHECK(app.cloud.focus == first + PART_PAUSE);

	/* A daemon goes, and comes back. */
	fake_stop(&fakes[0]);
	UNTIL(app.cloud.sync.status[0].running == 0);
	CHECK(hit_of(first + PART_SYNC) >= 0);
	fake_start(&fakes[0]);
	all_idle();
	UNTIL(app.cloud.sync.status[0].running != 0);

	/* With no daemon the buttons do nothing. */
	fake_stop(&fakes[0]);
	fake_stop(&fakes[2]);
	UNTIL(app.cloud.sync.status[0].running == 0 && app.cloud.sync.status[2].running == 0);
	CHECK(hit_of(first + PART_SYNC) < 0);
	CHECK(hit_of(first + PART_PAUSE) < 0);
	picture("page-stopped");

	/* A use whose daemon is not installed has no line, and the Welcome none at all. */
	stop();
	snprintf(path, sizeof(path), "%s/calendarsync", libexec_directory);
	CHECK(chmod(path, 0644) == 0);
	fake_start(&fakes[0]);
	all_idle();
	start(1180, NULL, "work");
	CHECK(app.cloud.sync.installed == 0x5U);
	UNTIL(app.cloud.sync.status[0].running != 0);
	app.welcome = 1;
	draw();
	CHECK(hit_of(first + PART_SYNC) < 0);
	CHECK(hit_of(first + PART_PAUSE) < 0);
	app.welcome = 0;
	stop();
	CHECK(chmod(path, 0755) == 0);

	/* An account that waits for a sign-in has no buttons. */
	start(1180, NULL, "three");
	UNTIL(app.cloud.sync.status[0].running != 0);
	CHECK(hit_of(ACCOUNT_FIRST + ACCOUNT_PARTS + PART_SYNC) < 0);
	CHECK(hit_of(ACCOUNT_FIRST + ACCOUNT_PARTS + PART_PAUSE) < 0);
	CHECK(hit_of(first + PART_SYNC) >= 0);
	stop();

	/* Narrow and wide windows, in each language: the buttons stay within the page. */
	e = entry_of("idle", 1, 3U, 3U, "");
	fake_start(&fakes[2]);
	fake_status(&fakes[0], &e);
	fake_status(&fakes[2], &e);
	{
		static const char *const languages[] = { NULL, "ja", "de", "fr", "es", "zh" };
		static const int widths[] = { 480, 800 };
		char name[64];
		size_t language;
		size_t size;
		int control;

		for (language = 0; language < sizeof(languages) / sizeof(languages[0]); language++) {
			for (size = 0; size < 2U; size++) {
				start(widths[size], languages[language], "work");
				UNTIL(app.cloud.sync.status[0].running != 0 && app.cloud.sync.status[2].running != 0);
				draw();
				/* The Details button ends at the card's margin. */
				details = hit_of(first + PART_DETAILS);
				CHECK(details >= 0);
				for (control = first + PART_SYNC; control <= first + PART_PAUSE; control++) {
					hit = hit_of(control);
					CHECK(hit >= 0);
					if (hit >= 0 && details >= 0) {
						CHECK(app.hits[hit].rect.x >= app.layout.page.x);
						CHECK(app.hits[hit].rect.x + app.hits[hit].rect.width <= app.hits[details].rect.x + app.hits[details].rect.width);
					}
				}
				snprintf(name, sizeof(name), "%s-%d", languages[language] != NULL ? languages[language] : "en", widths[size]);
				picture(name);
				kl_tr_close();
				stop();
			}
		}
	}
	fake_stop(&fakes[0]);
	fake_stop(&fakes[2]);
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
	libexec_directory = argv[1];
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

	test_lines();
	test_page();

	for (index = 0U; index < 3U; index++)
		free(fakes[index].status);
	kl_text_close(&text);
	printf("checks %d, failed %d\n", checks, failures);
	printf("settings-cloud-status: %s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}
