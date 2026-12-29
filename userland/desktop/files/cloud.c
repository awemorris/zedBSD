/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Cloud storage integration for Files: tracks mounted cloud folders,
 * per-folder sync marks (moving and failed), and away state from lstat
 * blocks via libonline's ol_watch client, and draws the sidebar cloud
 * icon and item state badges.
 */

#include "files.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

/* Cloud daemon control opcodes above OL_OP_KIND_BASE. */
#define CLOUD_OP_MARKS			257U
#define CLOUD_OP_MOUNTS			258U
#define CLOUD_OP_DOWNLOAD		262U

/* Limits and timing intervals in milliseconds. */
#define CLOUD_MARKS_MAX			512U
#define CLOUD_MARKS_INTERVAL_MS		1000LL
#define CLOUD_FRONT_INTERVAL_MS		45000LL
#define CLOUD_ANSWER_TIMEOUT_MS		2000LL

/* Drawing geometry and stroke constants matching the desktop line icons. */
#define CLOUD_STROKE			0.085f
#define CLOUD_STROKE_MIN		1.2f
#define CLOUD_ARC_STEPS			16
#define CLOUD_PI			3.14159265f

/* Colors for the three cloud state badges. */
#define CLOUD_COLOR_BLUE		KL_RGB(0x2563eb)
#define CLOUD_COLOR_RED			KL_RGB(0xdc2626)
#define CLOUD_COLOR_WHITE		KL_RGB(0xffffff)
#define CLOUD_COLOR_BORDER		KL_RGBA(0x0f1a33, 55)

/*
 * Per-window cloud daemon watcher state and cached folder marks.
 *
 * Owned by fm_app and used only on the main thread except for cloud_notify,
 * which invokes the registered wake callback from ol_watch's thread.
 */
struct fm_cloud {
	struct ol_watch *watch;
	struct fm_cloud_place mounts[FM_CLOUD_PLACES];
	size_t mount_count;
	int running;
	uint64_t status_version;
	uint32_t mounts_req;
	uint32_t marks_req;
	int marks_pending;
	int64_t last_marks_ms;
	int64_t marks_sent_ms;
	int64_t last_front_ms;
	char marks_folder[FM_PATH_MAX];
	char *moving[CLOUD_MARKS_MAX];
	size_t moving_count;
	char *failed[CLOUD_MARKS_MAX];
	size_t failed_count;
	uint32_t download_req;
	char download_path[FM_PATH_MAX];
	char download_error[160];
	int mounts_dirty;
};

/*
 * Drawing pen for path-based cloud icons and badges.
 */
struct cloud_pen {
	struct kl_canvas *canvas;
	float x;
	float y;
	float size;
	float thickness;
	kl_color color;
};

static void cloud_notify(void *context);
static int64_t cloud_now_ms(void);
static void cloud_clear_marks(struct fm_cloud *cloud);
static void cloud_free_list(char **items, size_t *count);
static int cloud_list_has(char *const *items, size_t count, const char *name);
static int cloud_parent_matches(const char *path, const char *folder);
static int cloud_prefix_match(const char *mount_path, const char *path);
static void cloud_send_mounts(struct fm_cloud *cloud);
static void cloud_send_marks(struct fm_cloud *cloud, int64_t now_ms);
static void cloud_send_front(struct fm_cloud *cloud, int64_t now_ms);
static void cloud_handle_answer(struct fm_app *app, struct fm_cloud *cloud, uint32_t request, const char *json);
static void cloud_parse_mounts(struct fm_app *app, struct fm_cloud *cloud, const char *json);
static void cloud_parse_marks(struct fm_app *app, struct fm_cloud *cloud, const char *json);
static void cloud_parse_download(struct fm_app *app, struct fm_cloud *cloud, const char *json);
static void cloud_read_names(struct mj_value *root, const char *key, char **out, size_t *out_count);
static const struct fm_location *cloud_visible_location(const struct fm_app *app);
static void cloud_segment(const struct cloud_pen *pen, float x0, float y0, float x1, float y1);
static void cloud_arc(const struct cloud_pen *pen, float cx, float cy, float radius, float from, float to);
static void cloud_outline(const struct cloud_pen *pen, float scale, float ox, float oy);
static void cloud_draw_away(struct kl_canvas *canvas, float x, float y, float size);
static void cloud_draw_moving(struct kl_canvas *canvas, float x, float y, float size);
static void cloud_draw_failed(struct kl_canvas *canvas, float x, float y, float size);

/*
 * Starts watching the cloud sync daemon without blocking if it is absent.
 *
 * Returns 0 on success or when no daemon directory is available, or ENOMEM
 * if state allocation fails.
 */
int
fm_cloud_begin(
	struct fm_app *app)
{
	static const char *const kinds[] = { "cloud" };
	struct fm_cloud *cloud;
	int error;

	/* Leaves cloud state absent when no application pointer is provided. */
	if (app == NULL)
		return EINVAL;

	/* Releases any prior watcher before creating a fresh one. */
	fm_cloud_end(app);

	/* Allocates the per-window cloud state. */
	cloud = calloc(1, sizeof(*cloud));
	if (cloud == NULL)
		return ENOMEM;
	app->cloud = cloud;

	/* Starts the asynchronous control watcher; missing HOME leaves it inert. */
	error = ol_watch_open(kinds, 1U, "files", cloud_notify, app, &cloud->watch);
	if (error != 0)
		cloud->watch = NULL;

	/* Succeeded: Files starts immediately whether or not the daemon is running. */
	return 0;
}

/*
 * Copies up to capacity active cloud storage places and returns how many
 * were copied.
 */
size_t
fm_cloud_places(
	const struct fm_app *app,
	struct fm_cloud_place *places,
	size_t capacity)
{
	const struct fm_cloud *cloud;
	size_t count;

	/* Reports nothing when the watcher or daemon is inactive. */
	if (app == NULL || app->cloud == NULL)
		return 0U;
	cloud = app->cloud;
	if (cloud->running == 0 || cloud->mount_count == 0U)
		return 0U;

	/* Copies as many places as fit in the caller's array. */
	count = cloud->mount_count;
	if (places == NULL || capacity == 0U)
		return count;
	if (count > capacity)
		count = capacity;
	memcpy(places, cloud->mounts, count * sizeof(places[0]));

	/* Succeeded: returns the number of cloud places copied. */
	return count;
}

/*
 * Reports whether path lies inside one of the known cloud storage folders
 * using prefix comparison only without touching disk.
 */
int
fm_cloud_inside(
	const struct fm_app *app,
	const char *path)
{
	const struct fm_cloud *cloud;
	size_t index;
	int match;

	/* Paths outside any known cloud mount return zero immediately. */
	if (app == NULL || app->cloud == NULL || path == NULL)
		return 0;
	cloud = app->cloud;

	/* Checks each known cloud mount root by path prefix. */
	for (index = 0U; index < cloud->mount_count; index++) {
		match = cloud_prefix_match(cloud->mounts[index].path, path);
		if (match != 0)
			return 1;
	}

	/* Not inside any cloud mount. */
	return 0;
}

/*
 * Reports the cloud badge state for entry with priority FAILED > MOVING > AWAY.
 */
unsigned
fm_cloud_mark(
	const struct fm_app *app,
	const struct fm_entry *entry)
{
	const struct fm_cloud *cloud;
	int inside;
	int parent;
	int is_failed;
	int is_moving;
	int away;

	/* Ignores incomplete entries or entries outside cloud folders. */
	if (app == NULL || app->cloud == NULL || entry == NULL)
		return FM_CLOUD_NONE;
	if (entry->path == NULL || entry->name == NULL)
		return FM_CLOUD_NONE;
	inside = fm_cloud_inside(app, entry->path);
	if (inside == 0)
		return FM_CLOUD_NONE;

	/* Applies daemon-reported marks only for direct children of the queried folder. */
	cloud = app->cloud;
	parent = 0;
	if (cloud->marks_folder[0] != '\0')
		parent = cloud_parent_matches(entry->path, cloud->marks_folder);
	if (parent != 0) {
		is_failed = cloud_list_has(cloud->failed, cloud->failed_count, entry->name);
		if (is_failed != 0)
			return FM_CLOUD_FAILED;
		is_moving = cloud_list_has(cloud->moving, cloud->moving_count, entry->name);
		if (is_moving != 0)
			return FM_CLOUD_MOVING;
	}

	/* Away is determined solely from stat metadata on regular non-empty files. */
	away = fm_cloud_away(app, entry);
	if (away != 0)
		return FM_CLOUD_AWAY;

	/* Present on this computer and not syncing or failed. */
	return FM_CLOUD_NONE;
}

/*
 * Polls completed control socket notifications and refreshes mounts,
 * folder marks, and FRONT keepalives on the main thread without blocking.
 */
void
fm_cloud_tick(
	struct fm_app *app)
{
	struct fm_cloud *cloud;
	struct ol_status status;
	const struct fm_location *location;
	struct fm_tab *tab;
	char account[33];
	char *answer_json;
	uint32_t request;
	size_t kind;
	int64_t now_ms;
	int changed;
	int was_running;
	int store_changed;
	int inside;
	int same;
	int got;
	int slot;
	int in_cloud;

	/* Nothing to poll when no watcher was opened. */
	if (app == NULL || app->cloud == NULL || app->cloud->watch == NULL)
		return;
	cloud = app->cloud;
	now_ms = cloud_now_ms();

	/* Consumes daemon connection and status version updates. */
	changed = ol_watch_get(cloud->watch, 0U, &status);
	if (changed != 0) {
		was_running = cloud->running;
		cloud->running = status.running;
		if (cloud->running == 0) {
			/* Clears stale marks and sidebar mounts when the daemon disappears. */
			cloud_clear_marks(cloud);
			cloud->marks_req = 0U;
			cloud->mounts_req = 0U;
			cloud->last_front_ms = 0;
			cloud->status_version = status.version;
			if (app->places.cloud_count != 0) {
				fm_places_set_cloud(&app->places, NULL, 0U);
				fm_places_init(&app->places, app->home);
				app->dirty = 1;
			}
		} else if (was_running == 0 || status.version != cloud->status_version) {
			cloud->status_version = status.version;
			cloud_send_mounts(cloud);
			if (cloud->marks_folder[0] != '\0')
				cloud->marks_pending = 1;
		}
	}

	/* Drains store-changed notifications to refresh marks and directory listing. */
	store_changed = 0;
	for (;;) {
		got = ol_watch_store_changed(cloud->watch, 0U, account);
		if (got == 0)
			break;
		store_changed = 1;
		if (cloud->marks_folder[0] != '\0')
			cloud->marks_pending = 1;
	}

	/* Consumes every completed reply queued by the watcher thread. */
	for (;;) {
		got = ol_watch_answer(cloud->watch, &kind, &request, &answer_json);
		if (got == 0)
			break;
		cloud_handle_answer(app, cloud, request, answer_json);
		free(answer_json);
	}

	/* Tracks the single visible folder for MARKS and 45-second FRONT updates. */
	location = cloud_visible_location(app);
	inside = 0;
	if (location != NULL && location->kind == FM_LOCATION_FOLDER)
		inside = fm_cloud_inside(app, location->path);
	if (inside == 0) {
		if (cloud->marks_folder[0] != '\0') {
			cloud->marks_folder[0] = '\0';
			cloud_clear_marks(cloud);
			cloud->marks_req = 0U;
			cloud->marks_pending = 0;
			cloud->last_front_ms = 0;
			app->dirty = 1;
		}
		return;
	}

	/* Enters a new cloud folder: clears previous folder marks and queries immediately. */
	same = strcmp(location->path, cloud->marks_folder);
	if (same != 0) {
		snprintf(cloud->marks_folder, sizeof(cloud->marks_folder), "%s", location->path);
		cloud_clear_marks(cloud);
		cloud->marks_req = 0U;
		cloud->marks_pending = 1;
		cloud->last_marks_ms = 0;
		cloud->last_front_ms = 0;
		app->dirty = 1;
	}

	/* Reloads the folder when the daemon reported a store change inside it. */
	if (store_changed != 0 && app->tab_count > 0 && app->tabs[app->tab_index] != NULL) {
		for (slot = 0; slot < FM_THUMBS; slot++) {
			in_cloud = fm_cloud_inside(app, app->thumbs[slot].path);
			if (app->thumbs[slot].failed != 0 && in_cloud != 0)
				app->thumbs[slot].path[0] = '\0';
		}
		tab = app->tabs[app->tab_index];
		fm_ui_reload(app, tab);
		app->dirty = 1;
	}

	/* Without a running daemon, clears any leftover marks and skips sending requests. */
	if (cloud->running == 0) {
		if (cloud->moving_count != 0U || cloud->failed_count != 0U) {
			cloud_clear_marks(cloud);
			app->dirty = 1;
		}
		return;
	}

	/* Drops stale marks if an in-flight MARKS request receives no timely reply. */
	if (cloud->marks_req != 0U && now_ms - cloud->marks_sent_ms >= CLOUD_ANSWER_TIMEOUT_MS) {
		cloud->marks_req = 0U;
		if (cloud->moving_count != 0U || cloud->failed_count != 0U) {
			cloud_clear_marks(cloud);
			app->dirty = 1;
		}
	}

	/* Rate-limits MARKS queries to at most once per second while in the folder. */
	if (cloud->marks_pending != 0 &&
	    cloud->marks_req == 0U &&
	    (cloud->last_marks_ms == 0 || now_ms - cloud->last_marks_ms >= CLOUD_MARKS_INTERVAL_MS))
		cloud_send_marks(cloud, now_ms);

	/* Sends FRONT every 45 seconds while viewing a cloud folder. */
	if (cloud->last_front_ms == 0 || now_ms - cloud->last_front_ms >= CLOUD_FRONT_INTERVAL_MS)
		cloud_send_front(cloud, now_ms);
}

/*
 * Closes the cloud sync watcher and frees all cached marks and mounts.
 */
void
fm_cloud_end(
	struct fm_app *app)
{
	struct fm_cloud *cloud;

	/* Nothing to release when cloud state was never initialized. */
	if (app == NULL || app->cloud == NULL)
		return;
	cloud = app->cloud;

	/* Stops the watcher thread before freeing cached arrays. */
	if (cloud->watch != NULL)
		ol_watch_close(cloud->watch);
	cloud_clear_marks(cloud);
	free(cloud);
	app->cloud = NULL;
}

/*
 * Reports whether entry is a regular non-empty cloud file with zero blocks
 * allocated on this computer.
 */
int
fm_cloud_away(
	const struct fm_app *app,
	const struct fm_entry *entry)
{
	int inside;
	int regular;

	/* Folders, links, zero-byte files, and non-cloud files are never away. */
	if (app == NULL || entry == NULL || entry->path == NULL)
		return 0;
	if (entry->folder != 0 || entry->link != 0)
		return 0;
	regular = S_ISREG(entry->mode);
	if (regular == 0)
		return 0;
	if (entry->size == 0U || entry->blocks != 0U)
		return 0;

	/* Only files inside a known cloud mount can be away. */
	inside = fm_cloud_inside(app, entry->path);
	if (inside == 0)
		return 0;

	/* Succeeded: stat metadata shows no bytes are stored locally yet. */
	return 1;
}

/*
 * Reports whether path refers to an away cloud file using lstat only.
 */
int
fm_cloud_path_away(
	const struct fm_app *app,
	const char *path)
{
	struct stat status;
	int inside;
	int regular;
	int error;

	/* Avoids touching disk for any path outside cloud folders. */
	if (app == NULL || path == NULL)
		return 0;
	inside = fm_cloud_inside(app, path);
	if (inside == 0)
		return 0;

	/* Inspects only inode metadata without opening the file body. */
	error = lstat(path, &status);
	if (error != 0)
		return 0;
	regular = S_ISREG(status.st_mode);
	if (regular == 0)
		return 0;
	if (status.st_size <= 0 || status.st_blocks != 0)
		return 0;

	/* Succeeded: file has positive size and zero local blocks. */
	return 1;
}

/*
 * Sends a download request for path to the cloud sync daemon.
 *
 * Returns 0 if queued, ENOTCONN if no daemon is connected, or an errno value.
 */
int
fm_cloud_download(
	struct fm_app *app,
	const char *path)
{
	struct fm_cloud *cloud;
	struct mj_value *root;
	char *payload;
	size_t length;
	uint32_t request;
	int error;

	/* Validates arguments and active daemon connection. */
	if (app == NULL || app->cloud == NULL || path == NULL)
		return EINVAL;
	cloud = app->cloud;
	snprintf(cloud->download_path, sizeof(cloud->download_path), "%s", path);
	cloud->download_error[0] = '\0';
	if (cloud->watch == NULL || cloud->running == 0) {
		snprintf(cloud->download_error, sizeof(cloud->download_error), "%s", kl_tr("Could not download this file."));
		app->dirty = 1;
		return ENOTCONN;
	}

	/* Formats the download request JSON safely. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_text(root, "path", path);
	if (error != 0) {
		mj_free(root);
		return error;
	}
	payload = NULL;
	length = 0U;
	error = ol_json_write(root, &payload, &length);
	mj_free(root);
	if (error != 0)
		return error;

	/* Queues op 262 to the cloud daemon. */
	request = 0U;
	error = ol_watch_send(cloud->watch, 0U, CLOUD_OP_DOWNLOAD, payload, &request);
	free(payload);
	if (error != 0) {
		snprintf(cloud->download_error, sizeof(cloud->download_error), "%s", kl_tr("Could not download this file."));
		app->dirty = 1;
		return error;
	}
	cloud->download_req = request;
	app->dirty = 1;

	/* Succeeded: download request queued. */
	return 0;
}

/*
 * Returns the latest download error message for path, or NULL if none.
 */
const char *
fm_cloud_download_error(
	const struct fm_app *app,
	const char *path)
{
	const struct fm_cloud *cloud;
	int match;

	/* Reports no message unless it belongs to the inspected file. */
	if (app == NULL || app->cloud == NULL || path == NULL)
		return NULL;
	cloud = app->cloud;
	if (cloud->download_error[0] == '\0')
		return NULL;
	match = strcmp(cloud->download_path, path);
	if (match != 0)
		return NULL;

	/* Succeeded: error text for this file. */
	return cloud->download_error;
}

/*
 * Registers a callback invoked from ol_watch's thread when daemon state arrives.
 */
void
fm_cloud_set_wake(
	struct fm_app *app,
	void (*wake)(void *context),
	void *context)
{
	/* Stores the wake callback on the application state. */
	if (app == NULL)
		return;
	app->cloud_wake = wake;
	app->cloud_wake_context = context;
}

/*
 * Reports milliseconds until the next cloud timer work, or -1 if none is due.
 */
int
fm_cloud_due(
	const struct fm_app *app,
	uint64_t now)
{
	const struct fm_cloud *cloud;
	const struct fm_location *location;
	int64_t now_ms;
	int64_t next_ms;
	int64_t remain;
	int inside;

	/* Unused parameter reserved for caller loop symmetry. */
	(void)now;

	/* Sleeps indefinitely when no cloud folder is active. */
	if (app == NULL || app->cloud == NULL)
		return -1;
	cloud = app->cloud;
	location = cloud_visible_location(app);
	inside = 0;
	if (location != NULL && location->kind == FM_LOCATION_FOLDER)
		inside = fm_cloud_inside(app, location->path);
	if (inside == 0 || cloud->running == 0)
		return -1;

	/* Picks the earliest pending MARKS retry, timeout check, or FRONT keepalive. */
	now_ms = cloud_now_ms();
	next_ms = cloud->last_front_ms + CLOUD_FRONT_INTERVAL_MS;
	if (cloud->last_front_ms == 0)
		next_ms = now_ms;
	if (cloud->marks_pending != 0 && cloud->marks_req == 0U) {
		if (cloud->last_marks_ms == 0)
			next_ms = now_ms;
		else if (cloud->last_marks_ms + CLOUD_MARKS_INTERVAL_MS < next_ms)
			next_ms = cloud->last_marks_ms + CLOUD_MARKS_INTERVAL_MS;
	}
	if (cloud->marks_req != 0U && cloud->marks_sent_ms + CLOUD_ANSWER_TIMEOUT_MS < next_ms)
		next_ms = cloud->marks_sent_ms + CLOUD_ANSWER_TIMEOUT_MS;

	/* Clamps negative remaining time to zero. */
	remain = next_ms - now_ms;
	if (remain < 0)
		remain = 0;

	/* Reports milliseconds until the next cloud action. */
	return (int)remain;
}

/*
 * Draws the cloud outline icon in a square box of size at (x, y).
 */
void
fm_cloud_draw_icon(
	struct kl_canvas *canvas,
	float x,
	float y,
	float size,
	kl_color color)
{
	struct cloud_pen pen;

	/* Ignores calls without a target canvas or visible box. */
	if (canvas == NULL || size <= 0.0f)
		return;

	/* Sets up the pen with the same stroke ratio as the desktop line icons. */
	pen.canvas = canvas;
	pen.x = x;
	pen.y = y;
	pen.size = size;
	pen.color = color;
	pen.thickness = size * CLOUD_STROKE;
	if (pen.thickness < CLOUD_STROKE_MIN)
		pen.thickness = CLOUD_STROKE_MIN;

	/* Draws the cloud outline centered in the square box. */
	cloud_outline(&pen, 1.0f, 0.0f, 0.0f);
}

/*
 * Draws one cloud state badge (away, moving, or failed) of diameter size
 * at (x, y).
 */
void
fm_cloud_draw_badge(
	struct kl_canvas *canvas,
	float x,
	float y,
	float size,
	unsigned mark)
{
	/* Draws nothing when the item has no badge or canvas is missing. */
	if (canvas == NULL || size <= 0.0f || mark == FM_CLOUD_NONE)
		return;

	/* Dispatches by badge kind. */
	switch (mark) {
	case FM_CLOUD_AWAY:
		cloud_draw_away(canvas, x, y, size);
		break;
	case FM_CLOUD_MOVING:
		cloud_draw_moving(canvas, x, y, size);
		break;
	case FM_CLOUD_FAILED:
		cloud_draw_failed(canvas, x, y, size);
		break;
	default:
		break;
	}
}

/*
 * Draws an entry's cloud badge at the bottom-right corner of its icon box
 * when its mark is non-zero.
 */
void
fm_cloud_draw_entry_badge(
	const struct fm_app *app,
	struct kl_canvas *canvas,
	const struct fm_entry *entry,
	float x,
	float y,
	float size)
{
	unsigned mark;
	float diameter;

	/* Skips drawing when the item carries no cloud badge. */
	mark = fm_cloud_mark(app, entry);
	if (mark == FM_CLOUD_NONE)
		return;

	/* Draws the 22-unit badge anchored at the icon's bottom-right corner. */
	diameter = 22.0f;
	fm_cloud_draw_badge(canvas, x + size - diameter + 3.0f, y + size - diameter + 3.0f, diameter, mark);
}

/* Wakes the main event loop when the watcher thread receives an update. */
static void
cloud_notify(
	void *context)
{
	struct fm_app *app;

	/* Calls the optional window wake callback without touching UI state. */
	app = context;
	if (app != NULL && app->cloud_wake != NULL)
		app->cloud_wake(app->cloud_wake_context);
}

/* Reads monotonic milliseconds (zero if unavailable). */
static int64_t
cloud_now_ms(void)
{
	struct timespec ts;
	int error;

	/* Uses CLOCK_MONOTONIC so rate-limits are immune to wall-clock jumps. */
	error = clock_gettime(CLOCK_MONOTONIC, &ts);
	if (error != 0)
		return 0;

	/* Converts seconds and nanoseconds to milliseconds. */
	return (int64_t)ts.tv_sec * 1000LL + (int64_t)ts.tv_nsec / 1000000LL;
}

/* Frees all cached moving and failed item names. */
static void
cloud_clear_marks(
	struct fm_cloud *cloud)
{
	/* Clears both lists cleanly. */
	cloud_free_list(cloud->moving, &cloud->moving_count);
	cloud_free_list(cloud->failed, &cloud->failed_count);
}

/* Frees every string in a fixed-capacity name table. */
static void
cloud_free_list(
	char **items,
	size_t *count)
{
	size_t index;

	/* Releases each allocated basename and resets the count. */
	for (index = 0U; index < *count; index++) {
		free(items[index]);
		items[index] = NULL;
	}
	*count = 0U;
}

/* Tells whether name appears in a list of cached basenames. */
static int
cloud_list_has(
	char *const *items,
	size_t count,
	const char *name)
{
	size_t index;
	int match;

	/* Scans the per-folder mark list for an exact basename match. */
	for (index = 0U; index < count; index++) {
		if (items[index] == NULL)
			continue;
		match = strcmp(items[index], name);
		if (match == 0)
			return 1;
	}

	/* Not listed. */
	return 0;
}

/* Tells whether path is a direct child of folder. */
static int
cloud_parent_matches(
	const char *path,
	const char *folder)
{
	size_t folder_len;
	const char *rest;
	int match;

	/* Handles root and non-root folders cleanly. */
	folder_len = strlen(folder);
	if (folder_len == 0U)
		return 0;
	if (folder_len == 1U && folder[0] == '/') {
		if (path[0] != '/' || path[1] == '\0')
			return 0;
		if (strchr(path + 1, '/') != NULL)
			return 0;
		return 1;
	}

	/* Requires folder as a strict parent prefix followed by a single component. */
	match = strncmp(path, folder, folder_len);
	if (match != 0 || path[folder_len] != '/')
		return 0;
	rest = path + folder_len + 1U;
	if (rest[0] == '\0' || strchr(rest, '/') != NULL)
		return 0;

	/* Direct child of folder. */
	return 1;
}

/* Tells whether path equals mount_path or lies inside it. */
static int
cloud_prefix_match(
	const char *mount_path,
	const char *path)
{
	size_t mount_len;
	int match;

	/* Ignores empty mount paths. */
	mount_len = strlen(mount_path);
	if (mount_len == 0U)
		return 0;
	while (mount_len > 1U && mount_path[mount_len - 1U] == '/')
		mount_len--;
	if (mount_len == 1U && mount_path[0] == '/')
		return path[0] == '/';

	/* Matches exact mount root or a descendant separated by '/'. */
	match = strncmp(path, mount_path, mount_len);
	if (match != 0)
		return 0;
	if (path[mount_len] != '\0' && path[mount_len] != '/')
		return 0;

	/* Inside this cloud mount. */
	return 1;
}

/* Sends a MOUNTS query to the cloud daemon. */
static void
cloud_send_mounts(
	struct fm_cloud *cloud)
{
	uint32_t request;
	int error;

	/* Avoids stacking duplicate MOUNTS requests. */
	if (cloud->mounts_req != 0U)
		return;
	request = 0U;
	error = ol_watch_send(cloud->watch, 0U, CLOUD_OP_MOUNTS, "{}", &request);
	if (error == 0)
		cloud->mounts_req = request;
}

/* Sends a MARKS query for the currently visible cloud folder. */
static void
cloud_send_marks(
	struct fm_cloud *cloud,
	int64_t now_ms)
{
	struct mj_value *root;
	char *payload;
	size_t length;
	uint32_t request;
	int error;

	/* Builds {"path": ...} cleanly for arbitrary folder names. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return;
	error = ol_json_set_text(root, "path", cloud->marks_folder);
	if (error != 0) {
		mj_free(root);
		return;
	}
	payload = NULL;
	length = 0U;
	error = ol_json_write(root, &payload, &length);
	mj_free(root);
	if (error != 0)
		return;

	/* Sends op 257 and records the rate-limit and timeout timestamps. */
	request = 0U;
	error = ol_watch_send(cloud->watch, 0U, CLOUD_OP_MARKS, payload, &request);
	free(payload);
	if (error == 0) {
		cloud->marks_req = request;
		cloud->marks_pending = 0;
		cloud->last_marks_ms = now_ms;
		cloud->marks_sent_ms = now_ms;
	}
}

/* Sends a FRONT keepalive to keep the daemon polling the visible folder. */
static void
cloud_send_front(
	struct fm_cloud *cloud,
	int64_t now_ms)
{
	uint32_t request;
	int error;

	/* Sends OL_OP_FRONT and records its timestamp regardless of reply. */
	request = 0U;
	error = ol_watch_send(cloud->watch, 0U, OL_OP_FRONT, "{}", &request);
	if (error == 0)
		cloud->last_front_ms = now_ms;
}

/* Dispatches one reply frame received from ol_watch_answer. */
static void
cloud_handle_answer(
	struct fm_app *app,
	struct fm_cloud *cloud,
	uint32_t request,
	const char *json)
{
	/* Matches reply request IDs against outstanding requests. */
	if (request == cloud->mounts_req) {
		cloud->mounts_req = 0U;
		cloud_parse_mounts(app, cloud, json);
	} else if (request == cloud->marks_req) {
		cloud->marks_req = 0U;
		cloud_parse_marks(app, cloud, json);
	} else if (request == cloud->download_req) {
		cloud->download_req = 0U;
		cloud_parse_download(app, cloud, json);
	}
}

/* Parses a MOUNTS reply and refreshes sidebar places. */
static void
cloud_parse_mounts(
	struct fm_app *app,
	struct fm_cloud *cloud,
	const char *json)
{
	struct fm_cloud_place parsed[FM_CLOUD_PLACES];
	struct mj_value *root;
	struct mj_value *arr;
	struct mj_value *item;
	const char *service;
	const char *path;
	int64_t err;
	size_t index;
	size_t count;
	int same;

	/* Parses the JSON object; invalid replies leave prior mounts untouched. */
	if (json == NULL)
		return;
	root = NULL;
	same = ol_json_parse(json, strlen(json), &root);
	if (same != 0)
		return;
	same = ol_json_integer(root, "error", &err);
	if (same == 0 && err != 0) {
		mj_free(root);
		return;
	}

	/* Reads the mounts array up to FM_CLOUD_PLACES. */
	arr = ol_json_array(root, "mounts");
	if (arr == NULL) {
		mj_free(root);
		return;
	}
	memset(parsed, 0, sizeof(parsed));
	count = 0U;
	for (index = 0U; index < arr->size && count < FM_CLOUD_PLACES; index++) {
		item = arr->items[index];
		if (item == NULL || item->type != MJ_OBJECT)
			continue;
		service = ol_json_text(item, "service");
		path = ol_json_text(item, "path");
		if (path == NULL || path[0] == '\0')
			continue;
		if (service == NULL)
			service = "";
		snprintf(parsed[count].service, sizeof(parsed[count].service), "%s", service);
		snprintf(parsed[count].path, sizeof(parsed[count].path), "%s", path);
		count++;
	}
	mj_free(root);

	/* Publishes the updated mounts to the sidebar only when the list changed. */
	same = 0;
	if (count == cloud->mount_count &&
	    (count == 0U || memcmp(parsed, cloud->mounts, count * sizeof(parsed[0])) == 0))
		same = 1;
	if (same != 0 && (int)count == app->places.cloud_count)
		return;
	if (count > 0U)
		memcpy(cloud->mounts, parsed, count * sizeof(parsed[0]));
	cloud->mount_count = count;
	fm_places_set_cloud(&app->places, cloud->mounts, cloud->running != 0 ? cloud->mount_count : 0U);
	fm_places_init(&app->places, app->home);
	app->dirty = 1;
}

/* Parses a MARKS reply, clearing previous marks on error. */
static void
cloud_parse_marks(
	struct fm_app *app,
	struct fm_cloud *cloud,
	const char *json)
{
	struct mj_value *root;
	int64_t err;
	int error;

	/* Clears previous marks when the daemon did not supply a valid answer. */
	cloud_clear_marks(cloud);
	if (json == NULL) {
		app->dirty = 1;
		return;
	}
	root = NULL;
	error = ol_json_parse(json, strlen(json), &root);
	if (error != 0) {
		app->dirty = 1;
		return;
	}
	error = ol_json_integer(root, "error", &err);
	if (error == 0 && err != 0) {
		mj_free(root);
		app->dirty = 1;
		return;
	}

	/* Loads the new moving and failed name lists. */
	cloud_read_names(root, "moving", cloud->moving, &cloud->moving_count);
	cloud_read_names(root, "failed", cloud->failed, &cloud->failed_count);
	mj_free(root);
	app->dirty = 1;
}

/* Parses a DOWNLOAD reply and stores any error message for the preview pane. */
static void
cloud_parse_download(
	struct fm_app *app,
	struct fm_cloud *cloud,
	const char *json)
{
	struct mj_value *root;
	const char *message;
	int64_t err;
	int error;

	/* Clears any prior message before checking the reply. */
	cloud->download_error[0] = '\0';
	if (json == NULL) {
		snprintf(cloud->download_error, sizeof(cloud->download_error), "%s", kl_tr("Could not download this file."));
		app->dirty = 1;
		return;
	}
	root = NULL;
	error = ol_json_parse(json, strlen(json), &root);
	if (error != 0) {
		snprintf(cloud->download_error, sizeof(cloud->download_error), "%s", kl_tr("Could not download this file."));
		app->dirty = 1;
		return;
	}
	error = ol_json_integer(root, "error", &err);
	if (error == 0 && err != 0) {
		message = ol_json_text(root, "message");
		if (message != NULL && message[0] != '\0')
			snprintf(cloud->download_error, sizeof(cloud->download_error), "%s", message);
		else
			snprintf(cloud->download_error, sizeof(cloud->download_error), "%s", kl_tr("Could not download this file."));
	}
	mj_free(root);
	app->dirty = 1;
}

/* Copies up to CLOUD_MARKS_MAX string entries from a JSON array field. */
static void
cloud_read_names(
	struct mj_value *root,
	const char *key,
	char **out,
	size_t *out_count)
{
	struct mj_value *arr;
	struct mj_value *item;
	size_t index;

	/* Leaves the array empty when the field is absent. */
	*out_count = 0U;
	arr = ol_json_array(root, key);
	if (arr == NULL)
		return;

	/* Stores each non-empty string up to CLOUD_MARKS_MAX. */
	for (index = 0U; index < arr->size && *out_count < CLOUD_MARKS_MAX; index++) {
		item = arr->items[index];
		if (item == NULL || item->type != MJ_STRING || item->text == NULL || item->text[0] == '\0')
			continue;
		out[*out_count] = strdup(item->text);
		if (out[*out_count] == NULL)
			break;
		(*out_count)++;
	}
}

/* Returns the currently active tab's location, or NULL if no tab is open. */
static const struct fm_location *
cloud_visible_location(
	const struct fm_app *app)
{
	const struct fm_tab *tab;

	/* Guards against partially initialized or closing app instances. */
	if (app == NULL || app->tab_count <= 0 || app->tab_index < 0 || app->tab_index >= app->tab_count)
		return NULL;
	tab = app->tabs[app->tab_index];
	if (tab == NULL || tab->history_count <= 0 || tab->history_index < 0 || tab->history_index >= tab->history_count)
		return NULL;

	/* Returns the active visit's location. */
	return &tab->history[tab->history_index].location;
}

/* Draws a line segment between two normalized coordinates in a pen box. */
static void
cloud_segment(
	const struct cloud_pen *pen,
	float x0,
	float y0,
	float x1,
	float y1)
{
	/* Draws the scaled segment at the pen's stroke width. */
	kl_canvas_line(pen->canvas,
		       pen->x + x0 * pen->size,
		       pen->y + y0 * pen->size,
		       pen->x + x1 * pen->size,
		       pen->y + y1 * pen->size,
		       pen->thickness,
		       pen->color);
}

/* Draws a circular arc between two clockwise angles from twelve o'clock. */
static void
cloud_arc(
	const struct cloud_pen *pen,
	float cx,
	float cy,
	float radius,
	float from,
	float to)
{
	float points[2 * (2 * (CLOUD_ARC_STEPS + 1))];
	float center_x;
	float center_y;
	float outer;
	float inner;
	float angle;
	int step;
	int count;

	/* Computes inner and outer polygon edge points for the band. */
	center_x = pen->x + cx * pen->size;
	center_y = pen->y + cy * pen->size;
	outer = radius * pen->size + pen->thickness * 0.5f;
	inner = radius * pen->size - pen->thickness * 0.5f;
	if (inner < 0.0f)
		inner = 0.0f;

	count = 0;
	for (step = 0; step <= CLOUD_ARC_STEPS; step++) {
		angle = from + (to - from) * (float)step / (float)CLOUD_ARC_STEPS;
		points[2 * count] = center_x + outer * sinf(angle);
		points[2 * count + 1] = center_y - outer * cosf(angle);
		count++;
	}
	for (step = CLOUD_ARC_STEPS; step >= 0; step--) {
		angle = from + (to - from) * (float)step / (float)CLOUD_ARC_STEPS;
		points[2 * count] = center_x + inner * sinf(angle);
		points[2 * count + 1] = center_y - inner * cosf(angle);
		count++;
	}

	/* Fills the arc band with round end caps. */
	kl_canvas_polygon(pen->canvas, points, count, pen->color);
	kl_canvas_circle(pen->canvas, center_x + radius * pen->size * sinf(from), center_y - radius * pen->size * cosf(from), pen->thickness * 0.5f, pen->color);
	kl_canvas_circle(pen->canvas, center_x + radius * pen->size * sinf(to), center_y - radius * pen->size * cosf(to), pen->thickness * 0.5f, pen->color);
}

/* Draws a cloud outline scaled and offset inside a pen box. */
static void
cloud_outline(
	const struct cloud_pen *pen,
	float scale,
	float ox,
	float oy)
{
	struct cloud_pen inner;

	/* Transforms the pen into the sub-box for the cloud shape. */
	inner.canvas = pen->canvas;
	inner.x = pen->x + ox * pen->size;
	inner.y = pen->y + oy * pen->size;
	inner.size = pen->size * scale;
	inner.thickness = pen->thickness;
	inner.color = pen->color;

	/* Bottom base and left, top, and right rounded puffs. */
	cloud_segment(&inner, 0.27f, 0.74f, 0.74f, 0.74f);
	cloud_arc(&inner, 0.27f, 0.58f, 0.16f, CLOUD_PI, 1.85f * CLOUD_PI);
	cloud_arc(&inner, 0.49f, 0.42f, 0.21f, 1.40f * CLOUD_PI, 2.55f * CLOUD_PI);
	cloud_arc(&inner, 0.74f, 0.58f, 0.16f, 0.15f * CLOUD_PI, CLOUD_PI);
}

/* Draws the away badge: white circle with a blue cloud and downward arrow. */
static void
cloud_draw_away(
	struct kl_canvas *canvas,
	float x,
	float y,
	float size)
{
	struct cloud_pen pen;
	float radius;
	float cx;
	float cy;

	/* White circular background with a subtle rim. */
	radius = size * 0.5f;
	cx = x + radius;
	cy = y + radius;
	kl_canvas_circle(canvas, cx, cy, radius, CLOUD_COLOR_BORDER);
	kl_canvas_circle(canvas, cx, cy, radius - 0.8f, CLOUD_COLOR_WHITE);

	/* Blue cloud outline and small downward arrow inside it. */
	pen.canvas = canvas;
	pen.x = x;
	pen.y = y;
	pen.size = size;
	pen.color = CLOUD_COLOR_BLUE;
	pen.thickness = size * CLOUD_STROKE;
	if (pen.thickness < CLOUD_STROKE_MIN)
		pen.thickness = CLOUD_STROKE_MIN;

	cloud_outline(&pen, 0.72f, 0.14f, 0.08f);
	cloud_segment(&pen, 0.50f, 0.48f, 0.50f, 0.78f);
	cloud_segment(&pen, 0.38f, 0.66f, 0.50f, 0.78f);
	cloud_segment(&pen, 0.62f, 0.66f, 0.50f, 0.78f);
}

/* Draws the moving badge: white circle with static blue circular arrows. */
static void
cloud_draw_moving(
	struct kl_canvas *canvas,
	float x,
	float y,
	float size)
{
	struct cloud_pen pen;
	float radius;
	float cx;
	float cy;
	float arrow[6];

	/* White circular background with a subtle rim. */
	radius = size * 0.5f;
	cx = x + radius;
	cy = y + radius;
	kl_canvas_circle(canvas, cx, cy, radius, CLOUD_COLOR_BORDER);
	kl_canvas_circle(canvas, cx, cy, radius - 0.8f, CLOUD_COLOR_WHITE);

	/* Two opposing blue arcs with small arrowheads. */
	pen.canvas = canvas;
	pen.x = x;
	pen.y = y;
	pen.size = size;
	pen.color = CLOUD_COLOR_BLUE;
	pen.thickness = size * CLOUD_STROKE;
	if (pen.thickness < CLOUD_STROKE_MIN)
		pen.thickness = CLOUD_STROKE_MIN;

	cloud_arc(&pen, 0.50f, 0.50f, 0.28f, 0.15f * CLOUD_PI, 0.90f * CLOUD_PI);
	cloud_arc(&pen, 0.50f, 0.50f, 0.28f, 1.15f * CLOUD_PI, 1.90f * CLOUD_PI);

	/* Upper-right arrowhead pointing clockwise. */
	arrow[0] = x + 0.76f * size;
	arrow[1] = y + 0.42f * size;
	arrow[2] = x + 0.82f * size;
	arrow[3] = y + 0.58f * size;
	arrow[4] = x + 0.66f * size;
	arrow[5] = y + 0.52f * size;
	kl_canvas_polygon(canvas, arrow, 3, CLOUD_COLOR_BLUE);

	/* Lower-left arrowhead pointing clockwise. */
	arrow[0] = x + 0.24f * size;
	arrow[1] = y + 0.58f * size;
	arrow[2] = x + 0.18f * size;
	arrow[3] = y + 0.42f * size;
	arrow[4] = x + 0.34f * size;
	arrow[5] = y + 0.48f * size;
	kl_canvas_polygon(canvas, arrow, 3, CLOUD_COLOR_BLUE);
}

/* Draws the failed badge: solid red circle with a white exclamation mark. */
static void
cloud_draw_failed(
	struct kl_canvas *canvas,
	float x,
	float y,
	float size)
{
	struct cloud_pen pen;
	float radius;
	float cx;
	float cy;

	/* Solid red circle background. */
	radius = size * 0.5f;
	cx = x + radius;
	cy = y + radius;
	kl_canvas_circle(canvas, cx, cy, radius, CLOUD_COLOR_RED);

	/* White exclamation stroke and dot centered in the badge. */
	pen.canvas = canvas;
	pen.x = x;
	pen.y = y;
	pen.size = size;
	pen.color = CLOUD_COLOR_WHITE;
	pen.thickness = size * 0.11f;
	if (pen.thickness < 1.5f)
		pen.thickness = 1.5f;

	cloud_segment(&pen, 0.50f, 0.26f, 0.50f, 0.56f);
	kl_canvas_circle(canvas, x + 0.50f * size, y + 0.72f * size, pen.thickness * 0.55f, CLOUD_COLOR_WHITE);
}
