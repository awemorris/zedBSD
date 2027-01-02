/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Cloud storage integration for Files: tracks mounted cloud folders and
 * their accounts' state, per-folder sync marks (moving and failed), and
 * away state from lstat blocks via libonline's ol_watch client, and draws
 * the sidebar cloud icon and item state badges.  Its begin, tick and end also
 * drive the servers of Remote Files (servers.c), with or without a cloud.
 */

#include "files.h"
#include "mounts.h"
#include "userland/desktop/paths.h"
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
#define CLOUD_OP_TRASH			259U
#define CLOUD_OP_DOWNLOAD		262U
#define CLOUD_OP_FREE			263U

/* Trash batch limits keeping each control frame well below the 64 KiB cap. */
#define CLOUD_TRASH_BATCH_MAX		64U
#define CLOUD_TRASH_BYTES_MAX		32768U

/*
 * Download and free-space requests out at once: half of the watcher's send
 * queue, whose other half is left to MOUNTS, MARKS, FRONT and TRASH.
 */
#define CLOUD_OP_SENT_MAX		16U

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
 * A single-path request (download or free space), kept from its asking to its
 * reply in fm_cloud's op_reqs, which owns it.
 */
struct cloud_op_req {
	uint32_t request;		/* the number it was sent with; 0: not sent yet */
	unsigned op;
	int folder;			/* 1: path was a folder of the listing when it was asked */
	char *path;
	struct cloud_op_req *next;
};

/*
 * In-flight service trash batch tracking paths and service display name.
 */
struct cloud_trash_batch {
	uint32_t request;
	char service[64];
	char **paths;
	size_t count;
	struct cloud_trash_batch *next;
};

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
	char download_path[FM_PATH_MAX];
	char download_error[160];
	int mounts_dirty;
	/*
	 * The single-path requests in the order asked, those sent before those
	 * waiting.  op_reqs_tail is the link the next one goes into, and
	 * op_sent counts those sent and not yet answered.
	 */
	struct cloud_op_req *op_reqs;
	struct cloud_op_req **op_reqs_tail;
	unsigned op_sent;
	/*
	 * What the FREE requests still in op_reqs and those already answered
	 * with them have freed and kept, and whether one of them told an error.
	 * All zero while no FREE is out.
	 */
	int64_t free_count;
	int64_t free_busy;
	int free_failed;
	struct cloud_trash_batch *trash_reqs;
	/* The last status received, which only fm_cloud_tick writes. */
	struct ol_status status;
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

/* The account's phases and errors that mean its folder could not be synced. */
static const char *const cloud_failed_phases[] = { "sign_in", "denied", "full", "broken" };
static const char *const cloud_failed_errors[] = { "denied", "full", "damaged", "mount", "crowded" };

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
static void cloud_account_state(const struct ol_status_account *entry, unsigned *mark, int *quiet);
static int cloud_apply_status(const struct fm_cloud *cloud, struct fm_cloud_place *places, size_t count);
static void cloud_parse_mounts(struct fm_app *app, struct fm_cloud *cloud, const char *json);
static void cloud_parse_marks(struct fm_app *app, struct fm_cloud *cloud, const char *json);
static void cloud_parse_download(struct fm_app *app, struct fm_cloud *cloud, const char *path, int folder, const char *json);
static const char *cloud_download_words(int folder);
static void cloud_parse_free(struct fm_app *app, struct fm_cloud *cloud, int folder, const char *json);
static void cloud_take_free(struct fm_app *app, struct fm_cloud *cloud, int folder, struct mj_value *root);
static int cloud_free_pending(const struct fm_cloud *cloud);
static void cloud_free_forget(struct fm_cloud *cloud);
static int cloud_is_folder(const struct fm_app *app, const char *path);
static void cloud_parse_trash(struct fm_app *app, struct cloud_trash_batch *batch, const char *json);
static const char *cloud_mount_service(const struct fm_cloud *cloud, const char *path);
static void cloud_reload_active(struct fm_app *app);
static int cloud_ask(struct fm_cloud *cloud, unsigned op, int folder, const char *path);
static void cloud_send_op_reqs(struct fm_app *app, struct fm_cloud *cloud);
static int cloud_send_op_req(struct fm_cloud *cloud, const struct cloud_op_req *node, uint32_t *request);
static void cloud_finish_op_req(struct fm_app *app, struct fm_cloud *cloud, struct cloud_op_req *node, const char *json);
static struct cloud_op_req *cloud_unlink_op_req(struct fm_cloud *cloud, struct cloud_op_req **link);
static struct cloud_op_req *cloud_take_op_req(struct fm_cloud *cloud, uint32_t request);
static void cloud_free_op_reqs(struct fm_cloud *cloud);
static void cloud_free_op_req(struct cloud_op_req *node);
static void cloud_free_trash_batch(struct cloud_trash_batch *batch);
static void cloud_drain_trash_fallback(struct fm_app *app, struct fm_cloud *cloud);
static void cloud_free_trash_reqs(struct fm_cloud *cloud);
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

	/* The servers of Remote Files are watched with or without the cloud. */
	fm_servers_begin(app);

	/* Allocates the per-window cloud state. */
	cloud = calloc(1, sizeof(*cloud));
	if (cloud == NULL)
		return ENOMEM;

	/* The first request asked goes into the empty list's head. */
	cloud->op_reqs_tail = &cloud->op_reqs;

	/* Gives the window its cloud state and what asks of it. */
	app->cloud = cloud;
	app->cloud_inside = fm_cloud_inside;
	app->cloud_trash = fm_cloud_trash;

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
 * Reports whether entry is a folder inside a cloud storage folder and not
 * that folder's own top, which is the account's: such a folder is downloaded
 * and freed as a whole.
 */
int
fm_cloud_folder(
	const struct fm_app *app,
	const struct fm_entry *entry)
{
	const struct fm_cloud *cloud;
	const char *top;
	size_t length;
	size_t index;
	int inside;
	int differs;

	/* Nothing to look at without the cloud state and an entry with a path. */
	if (app == NULL ||
	    app->cloud == NULL ||
	    entry == NULL ||
	    entry->path == NULL)
		return 0;

	/* Only a folder itself, not a link to one. */
	if (entry->folder == 0 || entry->link != 0)
		return 0;

	/* Refuses a folder outside the cloud. */
	inside = fm_cloud_inside(app, entry->path);
	if (inside == 0)
		return 0;

	/* Refuses an account's top folder, whose path the daemon may end with '/'. */
	cloud = app->cloud;
	for (index = 0U; index < cloud->mount_count; index++) {
		/* Measures the top's path without its trailing slashes. */
		top = cloud->mounts[index].path;
		length = strlen(top);
		while (length > 1U && top[length - 1U] == '/')
			length--;

		/* The entry is this top when nothing follows it. */
		differs = strncmp(entry->path, top, length);
		if (differs == 0 && entry->path[length] == '\0')
			return 0;
	}

	/* Succeeded: a folder inside an account's. */
	return 1;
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

	/* Nothing to poll without the window. */
	if (app == NULL)
		return;

	/* The servers have their own watch. */
	fm_servers_tick(app);

	/* Nothing to poll when no watcher was opened. */
	if (app->cloud == NULL || app->cloud->watch == NULL)
		return;
	cloud = app->cloud;
	now_ms = cloud_now_ms();

	/* Consumes daemon connection and status version updates. */
	changed = ol_watch_get(cloud->watch, 0U, &status);
	if (changed != 0) {
		was_running = cloud->running;
		cloud->running = status.running;
		if (cloud->running == 0) {
			/* Clears stale marks and sidebar mounts and falls back pending trash batches. */
			cloud_clear_marks(cloud);
			cloud->marks_req = 0U;
			cloud->mounts_req = 0U;
			cloud->last_front_ms = 0;
			cloud->status_version = status.version;
			memset(&cloud->status, 0, sizeof(cloud->status));
			cloud_drain_trash_fallback(app, cloud);
			if (cloud->op_reqs != NULL) {
				cloud_free_op_reqs(cloud);
				fm_ui_message(app, kl_tr("You are offline."));
			}
			if (app->places.cloud_count != 0) {
				fm_places_set_cloud(&app->places, NULL, 0U);
				fm_places_init(&app->places, app->home);
				app->dirty = 1;
			}
		} else if (was_running == 0 || status.version != cloud->status_version) {
			cloud->status_version = status.version;

			/* Marks the sidebar's cloud rows from the accounts' state before the mounts answer. */
			cloud->status = status;
			changed = cloud_apply_status(cloud, cloud->mounts, cloud->mount_count);
			if (changed != 0 && app->places.cloud_count != 0) {
				fm_places_set_cloud(&app->places, cloud->mounts, cloud->mount_count);
				fm_places_init(&app->places, app->home);
				app->dirty = 1;
			}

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

	/* Sends requests still waiting into the room the replies made, whatever folder is shown. */
	cloud_send_op_reqs(app, cloud);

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

	/* Nothing to release without the window. */
	if (app == NULL)
		return;

	/* The servers' watch ends with it. */
	fm_servers_end(app);

	/* Nothing more to release when cloud state was never initialized. */
	if (app->cloud == NULL)
		return;
	cloud = app->cloud;

	/* Stops the watcher thread before freeing cached arrays. */
	if (cloud->watch != NULL)
		ol_watch_close(cloud->watch);
	cloud_free_op_reqs(cloud);
	cloud_free_trash_reqs(cloud);
	cloud_clear_marks(cloud);
	free(cloud);
	app->cloud = NULL;
	app->cloud_inside = NULL;
	app->cloud_trash = NULL;
	fm_mounts_set_cloud(NULL, 0U);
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
 * Sends a download request for path to the cloud sync daemon, or keeps it to
 * be sent after those asked before it.
 *
 * Returns 0 if sent or waiting, ENOTCONN if no daemon is connected, or an
 * errno value.
 */
int
fm_cloud_download(
	struct fm_app *app,
	const char *path)
{
	struct fm_cloud *cloud;
	const char *words;
	int folder;
	int error;

	/* Validates arguments and active daemon connection. */
	if (app == NULL || app->cloud == NULL || path == NULL)
		return EINVAL;
	cloud = app->cloud;

	/* A failure is told of a folder or of a file. */
	folder = cloud_is_folder(app, path);
	words = cloud_download_words(folder);
	snprintf(cloud->download_path, sizeof(cloud->download_path), "%s", path);
	cloud->download_error[0] = '\0';
	if (cloud->watch == NULL || cloud->running == 0) {
		snprintf(cloud->download_error, sizeof(cloud->download_error), "%s", words);
		app->dirty = 1;
		return ENOTCONN;
	}

	/* Keeps the request behind those asked before it. */
	error = cloud_ask(cloud, CLOUD_OP_DOWNLOAD, folder, path);
	if (error != 0) {
		snprintf(cloud->download_error, sizeof(cloud->download_error), "%s", words);
		app->dirty = 1;
		return error;
	}

	/* Sends what there is room for; the rest goes as replies come. */
	cloud_send_op_reqs(app, cloud);
	app->dirty = 1;

	/* Succeeded: the download request is sent or waits its turn. */
	return 0;
}

/*
 * Sends a free-space request for path (op 263) to the cloud sync daemon, or
 * keeps it to be sent after those asked before it.
 *
 * Returns 0 if sent or waiting, ENOTCONN if no daemon is connected, or an
 * errno value.
 */
int
fm_cloud_free(
	struct fm_app *app,
	const char *path)
{
	struct fm_cloud *cloud;
	int folder;
	int pending;
	int error;

	/* Validates arguments and active daemon connection. */
	if (app == NULL || app->cloud == NULL || path == NULL)
		return EINVAL;
	cloud = app->cloud;
	if (cloud->watch == NULL || cloud->running == 0) {
		fm_ui_message(app, kl_tr("You are offline."));
		return ENOTCONN;
	}

	/* The reply is told as a folder's or as a file's. */
	folder = cloud_is_folder(app, path);

	/* Keeps the request behind those asked before it. */
	error = cloud_ask(cloud, CLOUD_OP_FREE, folder, path);
	if (error != 0) {
		/* These words stay over the sum of the requests still out. */
		pending = cloud_free_pending(cloud);
		if (pending != 0)
			cloud->free_failed = 1;
		fm_ui_message(app, kl_tr("Could not free up space."));
		return error;
	}

	/* Sends what there is room for; the rest goes as replies come. */
	cloud_send_op_reqs(app, cloud);
	app->dirty = 1;

	/* Succeeded: the free request is sent or waits its turn. */
	return 0;
}

/*
 * Opens the Settings app on the cloud files sync details page.
 */
int
fm_cloud_details(
	struct fm_app *app)
{
	char *arguments[4];

	/* Launches Settings without blocking the Files window. */
	(void)app;
	arguments[0] = KEILAND_BINDIR "/settings";
	arguments[1] = "cloud";
	arguments[2] = "files";
	arguments[3] = NULL;
	return fm_apps_spawn(arguments);
}

/*
 * Sends cloud items to the service trash in batches bounded by item count
 * (64) and total path byte length (32 KiB), falling back to home trash if
 * the daemon is absent or cannot handle them.
 */
int
fm_cloud_trash(
	struct fm_app *app,
	char *const *paths,
	size_t count)
{
	struct fm_cloud *cloud;
	struct mj_value *root;
	struct mj_value *arr;
	struct mj_value *str;
	struct cloud_trash_batch *batch;
	const char *service;
	const char *next_service;
	char *payload;
	size_t offset;
	size_t batch_count;
	size_t batch_bytes;
	size_t item_len;
	size_t idx;
	uint32_t request;
	int same_service;
	int error;

	/* Ignores empty selections. */
	if (app == NULL || paths == NULL || count == 0U)
		return 0;
	cloud = app->cloud;
	if (cloud == NULL || cloud->watch == NULL || cloud->running == 0)
		return fm_action_trash_fallback(app, paths, count);

	/* Sends contiguous same-service batches obeying count <= 64 and bytes <= 32 KiB. */
	offset = 0U;
	while (offset < count) {
		service = cloud_mount_service(cloud, paths[offset]);
		batch_count = 0U;
		batch_bytes = 0U;
		while (offset + batch_count < count && batch_count < CLOUD_TRASH_BATCH_MAX) {
			next_service = cloud_mount_service(cloud, paths[offset + batch_count]);
			same_service = strcmp(service, next_service);
			if (batch_count > 0U && same_service != 0)
				break;
			item_len = strlen(paths[offset + batch_count]) + 1U;
			if (batch_count > 0U && batch_bytes + item_len > CLOUD_TRASH_BYTES_MAX)
				break;
			batch_bytes += item_len;
			batch_count++;
		}

		root = mj_new(MJ_OBJECT);
		arr = mj_new(MJ_ARRAY);
		if (root == NULL || arr == NULL) {
			mj_free(root);
			mj_free(arr);
			return fm_action_trash_fallback(app, paths + offset, count - offset);
		}
		if (mj_attach(root, "paths", arr) != 0) {
			mj_free(root);
			mj_free(arr);
			return fm_action_trash_fallback(app, paths + offset, count - offset);
		}
		for (idx = 0U; idx < batch_count; idx++) {
			str = mj_new(MJ_STRING);
			if (str == NULL) {
				mj_free(root);
				return fm_action_trash_fallback(app, paths + offset, count - offset);
			}
			str->text = strdup(paths[offset + idx]);
			if (str->text == NULL) {
				mj_free(str);
				mj_free(root);
				return fm_action_trash_fallback(app, paths + offset, count - offset);
			}
			mj_append(arr, str);
		}
		payload = NULL;
		item_len = 0U;
		error = ol_json_write(root, &payload, &item_len);
		mj_free(root);
		if (error != 0)
			return fm_action_trash_fallback(app, paths + offset, count - offset);

		request = 0U;
		error = ol_watch_send(cloud->watch, 0U, CLOUD_OP_TRASH, payload, &request);
		free(payload);
		if (error != 0)
			return fm_action_trash_fallback(app, paths + offset, count - offset);

		batch = calloc(1, sizeof(*batch));
		if (batch == NULL) {
			/* Reply cannot be tracked individually; leave fallback to caller on failure. */
			return ENOMEM;
		}
		batch->request = request;
		snprintf(batch->service, sizeof(batch->service), "%s", service);
		batch->paths = calloc(batch_count, sizeof(batch->paths[0]));
		if (batch->paths == NULL) {
			free(batch);
			return ENOMEM;
		}
		for (idx = 0U; idx < batch_count; idx++) {
			batch->paths[idx] = strdup(paths[offset + idx]);
			if (batch->paths[idx] == NULL) {
				cloud_free_trash_batch(batch);
				return ENOMEM;
			}
			batch->count++;
		}
		batch->next = cloud->trash_reqs;
		cloud->trash_reqs = batch;
		offset += batch_count;
	}

	app->dirty = 1;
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
	struct cloud_op_req *op_req;
	struct cloud_trash_batch **prev;
	struct cloud_trash_batch *batch;

	/* Matches reply request IDs against outstanding requests. */
	if (request == cloud->mounts_req) {
		cloud->mounts_req = 0U;
		cloud_parse_mounts(app, cloud, json);
		return;
	}
	if (request == cloud->marks_req) {
		cloud->marks_req = 0U;
		cloud_parse_marks(app, cloud, json);
		return;
	}

	/* Dispatches per-request download/free operations cleanly even when several are queued. */
	op_req = cloud_take_op_req(cloud, request);
	if (op_req != NULL) {
		cloud_finish_op_req(app, cloud, op_req, json);
		return;
	}

	/* Dispatches completed op 259 TRASH batch replies. */
	for (prev = &cloud->trash_reqs; *prev != NULL; prev = &(*prev)->next) {
		batch = *prev;
		if (batch->request == request) {
			*prev = batch->next;
			cloud_parse_trash(app, batch, json);
			cloud_free_trash_batch(batch);
			return;
		}
	}
}

/*
 * Tells how an account's sidebar row looks: failed, quiet (offline or turned
 * off), or syncing, in that order; a NULL entry has neither.
 */
static void
cloud_account_state(
	const struct ol_status_account *entry,
	unsigned *mark,
	int *quiet)
{
	size_t index;
	int match;

	/* An account the daemon does not report has nothing to show. */
	*mark = FM_CLOUD_NONE;
	*quiet = 0;
	if (entry == NULL)
		return;

	/* A change that could not be saved, or a phase or error that stops the sync, is a failure. */
	if (entry->blocked > 0U) {
		*mark = FM_CLOUD_FAILED;
		return;
	}
	for (index = 0U; index < sizeof(cloud_failed_phases) / sizeof(cloud_failed_phases[0]); index++) {
		match = strcmp(entry->phase, cloud_failed_phases[index]);
		if (match == 0) {
			*mark = FM_CLOUD_FAILED;
			return;
		}
	}
	for (index = 0U; index < sizeof(cloud_failed_errors) / sizeof(cloud_failed_errors[0]); index++) {
		match = strcmp(entry->error, cloud_failed_errors[index]);
		if (match == 0) {
			*mark = FM_CLOUD_FAILED;
			return;
		}
	}

	/* An offline or turned off account is shown quiet, without a mark. */
	match = strcmp(entry->phase, "offline");
	if (match != 0)
		match = strcmp(entry->error, "offline");
	if (match != 0)
		match = strcmp(entry->phase, "paused");
	if (match == 0 || entry->paused != 0) {
		*quiet = 1;
		return;
	}

	/* A sync with something to send or to fetch is moving; a periodic check with neither is not. */
	match = strcmp(entry->phase, "syncing");
	if (match == 0 && (entry->pending > 0U || entry->total > 0))
		*mark = FM_CLOUD_MOVING;
}

/*
 * Gives each place its account's mark and quietness from the last status.
 * Returns 1 when any place changed, else 0.
 */
static int
cloud_apply_status(
	const struct fm_cloud *cloud,
	struct fm_cloud_place *places,
	size_t count)
{
	const struct ol_status_account *entry;
	size_t index;
	size_t account;
	unsigned mark;
	int quiet;
	int match;
	int changed;

	/* Each place takes the state of the account it belongs to. */
	changed = 0;
	for (index = 0U; index < count; index++) {
		entry = NULL;
		for (account = 0U; account < cloud->status.count; account++) {
			match = strcmp(cloud->status.accounts[account].id, places[index].account);
			if (match == 0) {
				entry = &cloud->status.accounts[account];
				break;
			}
		}
		cloud_account_state(entry, &mark, &quiet);
		if (places[index].mark != mark || places[index].quiet != quiet)
			changed = 1;
		places[index].mark = mark;
		places[index].quiet = quiet;
	}

	/* Succeeded: the places show the accounts' state. */
	return changed;
}

/* Parses a MOUNTS reply and refreshes sidebar places. */
static void
cloud_parse_mounts(
	struct fm_app *app,
	struct fm_cloud *cloud,
	const char *json)
{
	struct fm_cloud_place parsed[FM_CLOUD_PLACES];
	const char *cloud_paths[FM_CLOUD_PLACES];
	struct mj_value *root;
	struct mj_value *arr;
	struct mj_value *item;
	const char *account;
	const char *service;
	const char *path;
	int64_t err;
	size_t count;
	size_t idx;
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
	for (item = arr->child; item != NULL && count < FM_CLOUD_PLACES; item = item->next) {
		if (item->type != MJ_OBJECT)
			continue;
		account = ol_json_text(item, "account");
		service = ol_json_text(item, "service");
		path = ol_json_text(item, "path");
		if (path == NULL || path[0] == '\0')
			continue;
		if (account == NULL)
			account = "";
		if (service == NULL)
			service = "";
		snprintf(parsed[count].account, sizeof(parsed[count].account), "%s", account);
		snprintf(parsed[count].service, sizeof(parsed[count].service), "%s", service);
		snprintf(parsed[count].path, sizeof(parsed[count].path), "%s", path);
		count++;
	}
	mj_free(root);

	/* The marks come first, so a mounts answer does not erase them. */
	(void)cloud_apply_status(cloud, parsed, count);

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
	for (idx = 0U; idx < cloud->mount_count; idx++)
		cloud_paths[idx] = cloud->mounts[idx].path;
	fm_mounts_set_cloud(cloud_paths, cloud->mount_count);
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

/* Parses a DOWNLOAD reply and stores any error message for preview and status pill. */
static void
cloud_parse_download(
	struct fm_app *app,
	struct fm_cloud *cloud,
	const char *path,
	int folder,
	const char *json)
{
	struct mj_value *root;
	const char *message;
	const char *shown;
	int64_t err;
	int error;
	int same_path;

	/* Clears any prior message for the matching preview item before checking the reply. */
	same_path = (path != NULL && strcmp(cloud->download_path, path) == 0);
	if (same_path != 0)
		cloud->download_error[0] = '\0';
	if (json == NULL) {
		shown = cloud_download_words(folder);
		if (same_path != 0)
			snprintf(cloud->download_error, sizeof(cloud->download_error), "%s", shown);
		fm_ui_message(app, shown);
		app->dirty = 1;
		return;
	}
	root = NULL;
	error = ol_json_parse(json, strlen(json), &root);
	if (error != 0) {
		shown = cloud_download_words(folder);
		if (same_path != 0)
			snprintf(cloud->download_error, sizeof(cloud->download_error), "%s", shown);
		fm_ui_message(app, shown);
		app->dirty = 1;
		return;
	}
	error = ol_json_integer(root, "error", &err);
	if (error == 0 && err != 0) {
		message = ol_json_text(root, "message");
		if (err == ENETUNREACH || err == ENOTCONN || err == EHOSTUNREACH)
			shown = kl_tr("You are offline.");
		else if (err == ENOSPC)
			shown = kl_tr("Not enough free space on this computer.");
		else if (message != NULL && message[0] != '\0')
			shown = message;
		else
			shown = cloud_download_words(folder);
		if (same_path != 0)
			snprintf(cloud->download_error, sizeof(cloud->download_error), "%s", shown);
		fm_ui_message(app, shown);
	} else {
		cloud_reload_active(app);
	}
	mj_free(root);
	app->dirty = 1;
}

/* Names what could not be downloaded. */
static const char *
cloud_download_words(
	int folder)
{
	/* A folder is told as one. */
	if (folder != 0)
		return kl_tr("Could not download this folder.");

	/* Succeeded: a file's words. */
	return kl_tr("Could not download this file.");
}

/*
 * Parses a FREE reply.  The numbers of the requests out together are summed;
 * the last of them says what was kept, or that there was nothing, unless an
 * error was told, and reads the folder again.
 */
static void
cloud_parse_free(
	struct fm_app *app,
	struct fm_cloud *cloud,
	int folder,
	const char *json)
{
	struct mj_value *root;
	int pending;
	int error;

	/* Tells what went wrong, or adds what this request freed and kept. */
	root = NULL;
	if (json == NULL) {
		cloud->free_failed = 1;
		fm_ui_message(app, kl_tr("You are offline."));
	} else {
		error = ol_json_parse(json, strlen(json), &root);
		if (error != 0) {
			cloud->free_failed = 1;
			fm_ui_message(app, kl_tr("Could not free up space."));
		} else {
			/* Takes the words or the numbers of the parsed reply. */
			cloud_take_free(app, cloud, folder, root);
			mj_free(root);
		}
	}

	/* The window is drawn again with whatever was said. */
	app->dirty = 1;

	/* The others still out answer first. */
	pending = cloud_free_pending(cloud);
	if (pending != 0)
		return;

	/* The sum's words, when no error's words stand. */
	if (cloud->free_failed == 0) {
		if (cloud->free_busy > 0)
			fm_ui_message(app, kl_tr("Some files were kept because they are open or still syncing."));
		else if (cloud->free_count == 0)
			fm_ui_message(app, kl_tr("Nothing here takes up space on this computer."));
	}
	cloud_free_forget(cloud);

	/* What went is shown, after an error too: some may have gone before it. */
	cloud_reload_active(app);
}

/* Takes one parsed FREE reply: an error's words, or its numbers into the sum. */
static void
cloud_take_free(
	struct fm_app *app,
	struct fm_cloud *cloud,
	int folder,
	struct mj_value *root)
{
	const char *message;
	const char *shown;
	int64_t err;
	int64_t count;
	int64_t busy;
	int error;

	/* A reply without an error brings the numbers freed and kept; one absent is none. */
	err = 0;
	error = ol_json_integer(root, "error", &err);
	if (error != 0 || err == 0) {
		count = 0;
		error = ol_json_integer(root, "count", &count);
		if (error == 0)
			cloud->free_count += count;
		busy = 0;
		error = ol_json_integer(root, "busy", &busy);
		if (error == 0)
			cloud->free_busy += busy;
		return;
	}

	/* A folder answered busy keeps files for the reasons the sum's words give, not one file in use. */
	message = ol_json_text(root, "message");
	if (err == EBUSY && folder != 0)
		shown = kl_tr("Some files were kept because they are open or still syncing.");
	else if (err == EBUSY)
		shown = kl_tr("This file is in use and cannot be freed.");
	else if (err == ENETUNREACH ||
		 err == ENOTCONN ||
		 err == EHOSTUNREACH)
		shown = kl_tr("You are offline.");
	else if (err == ENOSPC)
		shown = kl_tr("Not enough free space on this computer.");
	else if (message != NULL && message[0] != '\0')
		shown = message;
	else
		shown = kl_tr(strerror((int)err));

	/* Shows them, and keeps the sum's words from taking their place. */
	cloud->free_failed = 1;
	fm_ui_message(app, shown);
}

/* Tells whether a FREE request still waits for its reply. */
static int
cloud_free_pending(
	const struct fm_cloud *cloud)
{
	const struct cloud_op_req *node;

	/* Looks for one among the requests out. */
	for (node = cloud->op_reqs; node != NULL; node = node->next) {
		if (node->op == CLOUD_OP_FREE)
			return 1;
	}

	/* None is out. */
	return 0;
}

/* Starts the sum of the FREE replies anew. */
static void
cloud_free_forget(
	struct fm_cloud *cloud)
{
	/* Nothing freed, kept or failed yet. */
	cloud->free_count = 0;
	cloud->free_busy = 0;
	cloud->free_failed = 0;
}

/* Tells whether path is a folder among the active tab's entries, without touching the disk. */
static int
cloud_is_folder(
	const struct fm_app *app,
	const char *path)
{
	const struct fm_tab *tab;
	size_t index;
	int differs;

	/* Nothing is listed without an active tab. */
	if (app->tab_count <= 0 ||
	    app->tab_index < 0 ||
	    app->tab_index >= app->tab_count)
		return 0;

	/* Nor in a tab that is not there. */
	tab = app->tabs[app->tab_index];
	if (tab == NULL)
		return 0;

	/* Finds the entry of that path. */
	for (index = 0U; index < tab->listing.count; index++) {
		/* An entry without a path is not the one. */
		if (tab->listing.entries[index].path == NULL)
			continue;

		/* Compares the entry's path with the one asked. */
		differs = strcmp(tab->listing.entries[index].path, path);
		if (differs != 0)
			continue;

		/* The entry is found: a folder, or not one. */
		if (tab->listing.entries[index].folder != 0)
			return 1;
		return 0;
	}

	/* Not listed here. */
	return 0;
}

/* Parses one TRASH reply batch, reloads the listing, and handles refused paths. */
static void
cloud_parse_trash(
	struct fm_app *app,
	struct cloud_trash_batch *batch,
	const char *json)
{
	struct mj_value *root;
	struct mj_value *done;
	struct mj_value *refused;
	struct mj_value *item;
	const char *path;
	char **fallback;
	size_t fallback_count;
	size_t done_count;
	int64_t err;
	int64_t top_err;
	int saw_eperm;
	int other_err;
	char message[512];

	/* Reloads the folder whenever a service trash batch settles. */
	if (json == NULL) {
		(void)fm_action_trash_fallback(app, batch->paths, batch->count);
		return;
	}
	root = NULL;
	if (ol_json_parse(json, strlen(json), &root) != 0) {
		(void)fm_action_trash_fallback(app, batch->paths, batch->count);
		return;
	}
	top_err = 0;
	if (ol_json_integer(root, "error", &top_err) == 0 && top_err != 0) {
		mj_free(root);
		if (top_err == EPERM)
			fm_ui_message(app, kl_tr("Please delete this item from the cloud website."));
		else
			(void)fm_action_trash_fallback(app, batch->paths, batch->count);
		return;
	}

	/* Counts service-trashed paths and partitions refused paths. */
	done_count = 0U;
	done = ol_json_array(root, "done");
	if (done != NULL) {
		for (item = done->child; item != NULL; item = item->next)
			done_count++;
	}

	fallback = calloc(batch->count + 1U, sizeof(fallback[0]));
	fallback_count = 0U;
	saw_eperm = 0;
	other_err = 0;
	refused = ol_json_array(root, "refused");
	if (refused != NULL) {
		for (item = refused->child; item != NULL; item = item->next) {
			if (item->type != MJ_OBJECT)
				continue;
			path = ol_json_text(item, "path");
			if (path == NULL || path[0] == '\0')
				continue;
			err = 0;
			if (ol_json_integer(item, "error", &err) != 0 || err == 0)
				continue;
			if (err == ENOTEMPTY || err == EBUSY) {
				if (fallback != NULL) {
					fallback[fallback_count] = strdup(path);
					if (fallback[fallback_count] != NULL)
						fallback_count++;
				}
			} else if (err == EPERM) {
				saw_eperm = 1;
			} else if (other_err == 0) {
				other_err = (int)err;
			}
		}
	}
	mj_free(root);

	/* Refreshes the directory listing once per completed batch reply. */
	cloud_reload_active(app);

	/* Announces moved items without adding undo history. */
	if (done_count > 0U) {
		if (batch->service[0] != '\0')
			(void)kl_tr_format(message, sizeof(message), kl_tr("Moved to {1} Trash"), batch->service, (const char *)NULL);
		else
			snprintf(message, sizeof(message), "%s", kl_tr("Moved to the Trash"));
		fm_ui_message(app, message);
	}

	/* Falls back local-only or busy items to home trash, and reports website-only refusals. */
	if (fallback_count > 0U) {
		(void)fm_action_trash_fallback(app, fallback, fallback_count);
		fm_paths_free(fallback, fallback_count);
	} else {
		free(fallback);
	}
	if (saw_eperm != 0)
		fm_ui_message(app, kl_tr("Please delete this item from the cloud website."));
	else if (other_err != 0 && done_count == 0U && fallback_count == 0U)
		fm_ui_message(app, kl_tr(strerror(other_err)));
	app->dirty = 1;
}

/* Finds the display service name for path from active cloud mounts. */
static const char *
cloud_mount_service(
	const struct fm_cloud *cloud,
	const char *path)
{
	size_t index;

	if (cloud == NULL || path == NULL)
		return "";
	for (index = 0U; index < cloud->mount_count; index++) {
		if (cloud_prefix_match(cloud->mounts[index].path, path) != 0)
			return cloud->mounts[index].service;
	}
	return "";
}

/* Reloads the active tab when one exists. */
static void
cloud_reload_active(
	struct fm_app *app)
{
	if (app == NULL || app->tab_count <= 0 || app->tab_index < 0 || app->tab_index >= app->tab_count)
		return;
	if (app->tabs[app->tab_index] != NULL)
		fm_ui_reload(app, app->tabs[app->tab_index]);
}

/* Puts a download or free-space request, not yet sent, at the end of the list. */
static int
cloud_ask(
	struct fm_cloud *cloud,
	unsigned op,
	int folder,
	const char *path)
{
	struct cloud_op_req *node;

	/* Allocates the request. */
	node = calloc(1, sizeof(*node));
	if (node == NULL)
		return ENOMEM;

	/* Copies the path, which the listing may drop before the request is sent. */
	node->path = strdup(path);
	if (node->path == NULL) {
		free(node);
		return ENOMEM;
	}

	/* Records what is asked. */
	node->op = op;
	node->folder = folder;

	/* Appends it, so that requests go in the order asked. */
	*cloud->op_reqs_tail = node;
	cloud->op_reqs_tail = &node->next;

	/* Succeeded: the list owns the request. */
	return 0;
}

/*
 * Sends the waiting requests in the order asked while there is room for them.
 * One that cannot be sent at all is told as one no reply came for.
 */
static void
cloud_send_op_reqs(
	struct fm_app *app,
	struct fm_cloud *cloud)
{
	struct cloud_op_req **link;
	struct cloud_op_req *node;
	uint32_t request;
	int error;

	/* Nothing goes out without a daemon. */
	if (cloud->watch == NULL || cloud->running == 0)
		return;

	/* Walks from the head past those sent to those waiting. */
	link = &cloud->op_reqs;
	while (*link != NULL && cloud->op_sent < CLOUD_OP_SENT_MAX) {
		/* A request with a number is out already. */
		node = *link;
		if (node->request != 0U) {
			link = &node->next;
			continue;
		}

		/* Sends it; a full send queue is tried again at a later tick, in the same order. */
		request = 0U;
		error = cloud_send_op_req(cloud, node, &request);
		if (error == EAGAIN)
			return;

		/* A sent request waits for the reply with its number. */
		if (error == 0) {
			node->request = request;
			cloud->op_sent++;
			link = &node->next;
			continue;
		}

		/*
		 * Takes it out before its failure is told, as the sum of FREE looks
		 * at the list, and walks it from the head again afterwards.
		 */
		node = cloud_unlink_op_req(cloud, link);
		cloud_finish_op_req(app, cloud, node, NULL);
		link = &cloud->op_reqs;
	}
}

/* Sends one request as {"path": path} and gives the number it was queued with. */
static int
cloud_send_op_req(
	struct fm_cloud *cloud,
	const struct cloud_op_req *node,
	uint32_t *request)
{
	struct mj_value *root;
	char *payload;
	size_t length;
	int error;

	/* Builds the object with the path. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_text(root, "path", node->path);
	if (error != 0) {
		mj_free(root);
		return error;
	}

	/* Writes it out as text. */
	payload = NULL;
	length = 0U;
	error = ol_json_write(root, &payload, &length);
	mj_free(root);
	if (error != 0)
		return error;

	/* Queues it to the cloud daemon. */
	error = ol_watch_send(cloud->watch, 0U, node->op, payload, request);
	free(payload);
	if (error != 0)
		return error;

	/* Succeeded: the request is on its way. */
	return 0;
}

/* Tells the reply of a request taken out of the list (NULL: none came) and frees it. */
static void
cloud_finish_op_req(
	struct fm_app *app,
	struct fm_cloud *cloud,
	struct cloud_op_req *node,
	const char *json)
{
	/* A download and a free-space request have their own words. */
	if (node->op == CLOUD_OP_DOWNLOAD)
		cloud_parse_download(app, cloud, node->path, node->folder, json);
	else if (node->op == CLOUD_OP_FREE)
		cloud_parse_free(app, cloud, node->folder, json);

	/* The request is over. */
	cloud_free_op_req(node);
}

/* Takes the request at link out of the list and returns it. */
static struct cloud_op_req *
cloud_unlink_op_req(
	struct fm_cloud *cloud,
	struct cloud_op_req **link)
{
	struct cloud_op_req *node;

	/* Joins the list over the request. */
	node = *link;
	*link = node->next;

	/* The list ends earlier when the last one went. */
	if (node->next == NULL)
		cloud->op_reqs_tail = link;

	/* Cuts the request loose from those after it. */
	node->next = NULL;

	/* Succeeded: the caller owns the request. */
	return node;
}

/* Removes and returns the sent request the reply numbered request answers, if tracked. */
static struct cloud_op_req *
cloud_take_op_req(
	struct fm_cloud *cloud,
	uint32_t request)
{
	struct cloud_op_req **link;
	struct cloud_op_req *node;

	/* No reply answers a request not sent yet, whose number is zero. */
	if (request == 0U)
		return NULL;

	/* Looks for the request with that number. */
	for (link = &cloud->op_reqs; *link != NULL; link = &(*link)->next) {
		/* Takes the one sent with the reply's number. */
		if ((*link)->request == request) {
			node = cloud_unlink_op_req(cloud, link);

			/* An answered request leaves room for a waiting one. */
			cloud->op_sent--;
			return node;
		}
	}

	/* The reply is of another kind of request. */
	return NULL;
}

/* Frees all single-path requests, sent and waiting, and with them the sum of their FREE replies. */
static void
cloud_free_op_reqs(
	struct fm_cloud *cloud)
{
	struct cloud_op_req *node;

	/* Drops each request from the head. */
	while (cloud->op_reqs != NULL) {
		node = cloud_unlink_op_req(cloud, &cloud->op_reqs);
		cloud_free_op_req(node);
	}

	/* No request is out any more, and the sum starts anew. */
	cloud->op_sent = 0U;
	cloud_free_forget(cloud);
}

/* Frees one request and its copied path. */
static void
cloud_free_op_req(
	struct cloud_op_req *node)
{
	/* Releases the path before the request that holds it. */
	free(node->path);
	free(node);
}

/* Frees one trash batch record and its copied paths. */
static void
cloud_free_trash_batch(
	struct cloud_trash_batch *batch)
{
	if (batch == NULL)
		return;
	fm_paths_free(batch->paths, batch->count);
	free(batch);
}

/* Moves pending service-trash batches into home trash when the daemon goes away. */
static void
cloud_drain_trash_fallback(
	struct fm_app *app,
	struct fm_cloud *cloud)
{
	struct cloud_trash_batch *batch;

	while (cloud->trash_reqs != NULL) {
		batch = cloud->trash_reqs;
		cloud->trash_reqs = batch->next;
		(void)fm_action_trash_fallback(app, batch->paths, batch->count);
		cloud_free_trash_batch(batch);
	}
}

/* Frees all pending trash batches without running fallback actions. */
static void
cloud_free_trash_reqs(
	struct fm_cloud *cloud)
{
	struct cloud_trash_batch *batch;

	while (cloud->trash_reqs != NULL) {
		batch = cloud->trash_reqs;
		cloud->trash_reqs = batch->next;
		cloud_free_trash_batch(batch);
	}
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

	/* Leaves the array empty when the field is absent. */
	*out_count = 0U;
	arr = ol_json_array(root, key);
	if (arr == NULL)
		return;

	/* Stores each non-empty string up to CLOUD_MARKS_MAX. */
	for (item = arr->child; item != NULL && *out_count < CLOUD_MARKS_MAX; item = item->next) {
		if (item->type != MJ_STRING || item->text == NULL || item->text[0] == '\0')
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
