/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The background tasks of files: copy, move, move to
 * the trash, put back, delete, duplicate and link.
 *
 * A task runs inside the main loop a slice of time at a time, so the
 * window keeps answering while a large folder is copied.  It first plans
 * its steps -- making a folder, copying a file, renaming, removing --
 * walking the folders a few entries at a time, and then carries the steps
 * out in order, a large file in chunks.  A move within one file system is
 * one rename; across file systems it is a copy followed by the removal of
 * what the copy took, item by item: each file or link only once its copy is
 * on the disk and only while it has not changed since the copy began, each
 * folder only once it is empty.  What could not be copied, or appeared or
 * changed after, stays where it was, so a failure never loses the only copy.
 * A rename never replaces what is at its target.
 *
 * Names that are taken are not overwritten unless the user chose to: by
 * default the copy gets the next free name ("Report 2.pdf", or "Report
 * copy.pdf" for a duplicate).  A name an earlier source of the same task
 * takes counts as taken, and a source that would replace what an earlier
 * one puts there keeps both instead.  A copy or a move may instead replace
 * the item there or skip the source, as its collisions table says.  A
 * replaced item whose source fails or is cancelled before it arrives is put
 * back from the trash.  A replaced item goes to the trash first, by steps
 * planned before the source's, so that undo can put it back; when there is
 * no trash the source is not moved or copied and nothing is removed.  A
 * replacement for good without a trash puts the new item on the disk under a
 * hidden name, swaps it into the name, and only then deletes the old item and,
 * for a move, the source; a copy that never takes the name is removed.  A
 * folder whose name a folder has may be merged into it: the source is
 * replaced in the task by its contents, each going into that folder and
 * asked about again when its own name is taken; a move removes the emptied
 * folder at the end.
 */

#include "ops.h"
#include "mounts.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>

/*
 * What task_resolve found for a source: its target is ready, it is
 * skipped, or the item it replaces is being removed first.
 */
enum task_target {
	TASK_TARGET_READY,
	TASK_TARGET_SKIP,
	TASK_TARGET_REMOVING
};

/*
 * The mark in a task's failed table of a source whose folder or trash record
 * could not be made: nothing more of it is done.  A plain failure is 1, and
 * a planning failure while removing a permanently replaced folder is 4 so it
 * does not block the swap that installs the new item.
 */
#define TASK_BLOCKED		2
#define TASK_CLEANUP_FAILED	4

/*
 * The longest name an item keeps in a trash: with a number added twice (by
 * the task and by the trash) and ".trashinfo" for its record, it fits in the
 * 255 bytes of a name.
 */
#define TASK_TRASH_BASE		231U

/* How many steps a task's table grows by, and how many walks. */
#define TASK_GROWTH		256U
#define TASK_WALK_GROWTH	16U

/*
 * How much of a move's copy is written before it is put on the disk, so that
 * the last sync of a large file does not hold everything written before it.
 */
#define TASK_SYNC_BYTES		(16U * 1024U * 1024U)

/*
 * How long the last sync of a copy takes to be taken as slow, in the
 * milliseconds of fm_ops_clock.
 */
#define TASK_SYNC_SLOW_MS	30000U

/* The largest list of extended attribute names, and the largest value, a copy carries. */
#define TASK_XATTR_NAMES	4096U
#define TASK_XATTR_VALUE	65536U

/*
 * The number the next task is given.
 *
 * It only increases, so a task is known by its number in the log for the
 * whole run; it starts at 1 so that 0 means no task.
 */
static unsigned task_next_id = 1U;

static int task_plan(struct fm_task *task, uint64_t deadline);
static void task_settle_drop(struct fm_task *task);
static int task_plan_source(struct fm_task *task);
static int task_resolve(struct fm_task *task, size_t owner, const char *source, const char *suffix, char *target, size_t size, unsigned *outcome);
static void task_plan_replace_finish(struct fm_task *task);
static void task_clear_replace(struct fm_task *task);
static int task_temp_name(const struct fm_task *task, const char *folder, const char *base, const char *other, char *path, size_t size);
static uint32_t task_random_u32(void);
static int task_plan_walk(struct fm_task *task);
static int task_plan_copy(struct fm_task *task, const char *source, const char *target, const struct stat *status);
static int task_plan_transfer(struct fm_task *task, const char *source, const char *target, const struct stat *status);
static int task_plan_removals(struct fm_task *task, size_t first, int guarded);
static int task_plan_syncs(struct fm_task *task, size_t first);
static void task_plan_record(struct fm_task *task);
static void task_sync_folder(struct fm_task *task, const struct fm_step *step);
static void task_finish_folder(const struct fm_task *task, const struct fm_step *step);
static void task_rmdir_empty(const char *path);
static void task_remove_moved(struct fm_task *task, struct fm_step *step);
static int task_unchanged(const struct fm_step *copy, const char *path, const struct stat *status);
static void task_fail_changed(struct fm_task *task, size_t owner, const char *path);
static int task_walk_finish(struct fm_task *task, int error);
static int task_plan_delete(struct fm_task *task, const char *source, const char *target, const struct stat *status, int guarded);
static int task_plan_trash(struct fm_task *task, const char *trash, const char *source, const struct stat *status, char *trashed, size_t size);
static int task_push_walk(struct fm_task *task, const char *source, const char *target, int post_order);
static struct fm_step *task_add(struct fm_task *task, unsigned kind, const char *source, const char *target);
static int task_run(struct fm_task *task, uint64_t deadline);
static int task_run_step(struct fm_task *task, struct fm_step *step, uint64_t deadline);
static int task_aside_step(const struct fm_task *task, const struct fm_step *step);
static void task_drop_record(const struct fm_task *task, const struct fm_step *step);
static int task_copy_follows(const struct fm_task *task, const struct fm_step *step);
static int task_copy_chunk(struct fm_task *task, struct fm_step *step, uint64_t deadline);
static int task_copy_settle(struct fm_task *task, struct fm_step *step, const char *kept);
static void task_copy_xattrs(int in, int out);
static void task_copy_close(struct fm_task *task, int keep);
static void task_fail(struct fm_task *task, size_t owner, int error, const char *path);
static void task_fail_cleanup(struct fm_task *task, size_t owner, int error, const char *path);
static void task_note_mount(struct fm_task *task);
static char *task_join(const char *folder, const char *name);
static const char *task_base(const char *path);
static int task_nameless(const char *path);
static int task_parent(const char *path, char *parent, size_t size);
static int task_parent_device(const char *path, dev_t *device);
static int task_same_folder(const char *left, const char *right);
static int task_inside(const char *folder, const struct stat *item);
static int task_in_trash(const char *path);
static int task_holds_source(const struct fm_task *task, const char *target, const struct stat *item);
static int task_mixed(const struct fm_task *task);
static void task_trash_base(const char *path, char *base, size_t size);
static int task_trash_record(const char *trash, const char *name, char *path, size_t size);
static void task_put_back(struct fm_task *task);
static void task_clear_staged(const struct fm_task *task, size_t owner);
static void task_drop_empty_records(const struct fm_task *task);
static void task_note_trashless(struct fm_task *task);
static int task_step_reached(const struct fm_task *task, size_t owner, const char *path);
static int task_unique_name(const struct fm_task *task, const char *folder, const char *name, const char *suffix, char *path, size_t size);
static int task_taken(const struct fm_task *task, const char *path);
static int task_taken_under(const struct fm_task *task, const char *path);
static int task_mkdir_parents(const char *path);
static int task_grow(struct fm_task *task, size_t count);
static int task_read_names(const char *folder, char ***names, size_t *count);
static void task_free_names(char **names, size_t count);
static int task_compare_names(const void *left, const void *right);
static int task_plan_merged(struct fm_task *task);
static int task_merge_tables(const char *source, const char *target, char *const *names, size_t count, char ***items, char ***folders);

/*
 * Copies a path into a fixed buffer without truncating.
 *
 * Returns 0 on success, or ENAMETOOLONG with dst cleared when src does not fit.
 */
int
fm_path_copy(
	char *dst,
	size_t size,
	const char *src)
{
	size_t length;

	/* Refuses a missing buffer or empty size. */
	if (dst == NULL || size == 0U)
		return ENAMETOOLONG;

	/* Treats NULL as an empty path. */
	if (src == NULL) {
		dst[0] = '\0';
		return 0;
	}

	/* Refuses a path that does not fit with its terminator. */
	length = strlen(src);
	if (length >= size) {
		dst[0] = '\0';
		return ENAMETOOLONG;
	}

	/* Copies the path and its terminator. */
	memcpy(dst, src, length + 1U);
	return 0;
}

/*
 * Joins a folder and a name into a fixed buffer without truncating.
 *
 * Returns 0 on success, or ENAMETOOLONG with dst cleared when the result does not fit.
 */
int
fm_path_join(
	char *dst,
	size_t size,
	const char *folder,
	const char *name)
{
	int root;
	int written;

	/* Refuses a missing buffer or empty size. */
	if (dst == NULL || size == 0U)
		return ENAMETOOLONG;

	/* Formats the joined path, avoiding a double slash after root. */
	root = strcmp(folder, "/");
	if (root == 0)
		written = snprintf(dst, size, "/%s", name);
	else
		written = snprintf(dst, size, "%s/%s", folder, name);
	if (written < 0 || (size_t)written >= size) {
		dst[0] = '\0';
		return ENAMETOOLONG;
	}

	/* Succeeded: the joined path fits. */
	return 0;
}

/*
 * Writes the parent directory of a path into a fixed buffer without truncating.
 *
 * Returns 0 on success, or ENAMETOOLONG with parent cleared when the parent does not fit.
 */
int
fm_path_parent(
	const char *path,
	char *parent,
	size_t size)
{
	const char *slash;
	size_t length;

	/* Refuses a missing buffer or empty size. */
	if (parent == NULL || size < 2U) {
		if (parent != NULL && size > 0U)
			parent[0] = '\0';
		return ENAMETOOLONG;
	}

	/* Items at or without a leading slash live under root. */
	slash = strrchr(path, '/');
	if (slash == NULL || slash == path) {
		parent[0] = '/';
		parent[1] = '\0';
		return 0;
	}

	/* Refuses a parent prefix that does not fit. */
	length = (size_t)(slash - path);
	if (length >= size) {
		parent[0] = '\0';
		return ENAMETOOLONG;
	}

	/* Copies the parent prefix. */
	memcpy(parent, path, length);
	parent[length] = '\0';
	return 0;
}

/*
 * Makes a task of a kind over sources (absolute paths, copied) into a
 * destination folder (the trash for a move to the trash; unused for a put
 * back or a delete); NULL when memory runs out or a pre-detectable path
 * exceeds FM_OPS_PATH_MAX (with errno set to ENAMETOOLONG).
 *
 * FM_TASK_DROP makes a move that its plan turns into a copy when any source
 * lies on another file system than the folder it goes into.
 */
struct fm_task *
fm_task_new(
	unsigned kind,
	char *const *sources,
	size_t count,
	const char *destination)
{
	struct fm_task *task;
	const char *base;
	size_t dest_length;
	size_t src_length;
	size_t base_length;
	size_t index;
	int by_default;
	int needs_dest_join;
	int error;

	/* Validates pre-detectable path lengths before creating the task. */
	dest_length = 0U;
	if (destination != NULL) {
		dest_length = strlen(destination);
		if (dest_length >= FM_OPS_PATH_MAX) {
			errno = ENAMETOOLONG;
			return NULL;
		}
	}

	/* A drop starts as a move; no file system is asked here. */
	by_default = 0;
	if (kind == FM_TASK_DROP) {
		by_default = 1;
		kind = FM_TASK_MOVE;
	}

	needs_dest_join = 0;
	if (kind == FM_TASK_COPY || kind == FM_TASK_MOVE || kind == FM_TASK_DUPLICATE || kind == FM_TASK_LINK)
		needs_dest_join = 1;
	if (kind == FM_TASK_TRASH && dest_length > 0U && dest_length + 18U >= FM_OPS_PATH_MAX) {
		errno = ENAMETOOLONG;
		return NULL;
	}

	/* Checks each top-level source and its destination path before starting. */
	for (index = 0; index < count; index++) {
		src_length = strlen(sources[index]);
		if (src_length >= FM_OPS_PATH_MAX) {
			errno = ENAMETOOLONG;
			return NULL;
		}
		if (needs_dest_join != 0 && dest_length > 0U) {
			base = task_base(sources[index]);
			base_length = strlen(base);
			if (base_length >= 256U || dest_length + 1U + base_length >= FM_OPS_PATH_MAX) {
				errno = ENAMETOOLONG;
				return NULL;
			}
		}
	}

	/* The task, planning. */
	task = calloc(1, sizeof(*task));
	if (task == NULL) {
		errno = ENOMEM;
		return NULL;
	}
	task->id = task_next_id;
	task_next_id++;
	task->kind = kind;
	task->by_default = by_default;
	task->state = FM_TASK_PLANNING;
	task->copy_in = -1;
	task->copy_out = -1;
	if (destination != NULL) {
		error = fm_path_copy(task->destination, sizeof(task->destination), destination);
		if (error != 0) {
			fm_task_free(task);
			errno = error;
			return NULL;
		}
	}

	/* The tables of sources, results and failures. */
	task->sources = calloc(count + 1U, sizeof(task->sources[0]));
	task->results = calloc(count + 1U, sizeof(task->results[0]));
	task->failed = calloc(count + 1U, 1U);
	task->collisions = calloc(count + 1U, 1U);
	task->replaced = calloc(count + 1U, sizeof(task->replaced[0]));
	task->backups = calloc(count + 1U, sizeof(task->backups[0]));
	task->folders = calloc(count + 1U, sizeof(task->folders[0]));
	if (task->sources == NULL ||
	    task->results == NULL ||
	    task->failed == NULL ||
	    task->collisions == NULL ||
	    task->replaced == NULL ||
	    task->backups == NULL ||
	    task->folders == NULL) {
		fm_task_free(task);
		return NULL;
	}

	/* The sources, copied. */
	for (index = 0; index < count; index++) {
		task->sources[index] = strdup(sources[index]);
		if (task->sources[index] == NULL) {
			fm_task_free(task);
			return NULL;
		}

		/* One more source is kept. */
		task->source_count++;
	}

	/* Whether two of one name can go into one folder. */
	task->mixed = task_mixed(task);

	/* Succeeded: the task plans at its first step. */
	return task;
}

/*
 * Moves a task on for about a budget of milliseconds.
 *
 * Returns 1 while there is more to do, 0 once the task is finished (done
 * or cancelled).
 */
int
fm_task_step(
	struct fm_task *task,
	uint64_t budget_ms)
{
	uint64_t deadline;
	int more;

	/* A finished task has nothing to do. */
	if (task->state == FM_TASK_DONE || task->state == FM_TASK_CANCELLED)
		return 0;

	/* The time the slice ends. */
	deadline = fm_ops_clock() + budget_ms;

	/* Planning, until the plan is whole or the time is up. */
	if (task->state == FM_TASK_PLANNING) {
		more = task_plan(task, deadline);
		if (more != 0)
			return 1;
		task->state = FM_TASK_RUNNING;
	}

	/* Carrying out the steps. */
	more = task_run(task, deadline);
	if (more != 0)
		return 1;

	/* What was replaced by a source that did not arrive goes back; records of nothing go. */
	task_put_back(task);
	task_drop_empty_records(task);
	task_note_trashless(task);

	/* Succeeded: every step was carried out, or a cancelled task's old item is deleted. */
	task->state = task->clearing != 0 ? FM_TASK_CANCELLED : FM_TASK_DONE;
	return 0;
}

/*
 * Stops a task: a file being copied is removed, the steps not yet carried
 * out are not.  The exception is the old item of a permanent replacement
 * whose new item has the name: the task stays running, and fm_task_step
 * deletes it and then ends the task as cancelled.
 */
void
fm_task_cancel(
	struct fm_task *task)
{
	/* A finished task stays as it is. */
	if (task->state == FM_TASK_DONE || task->state == FM_TASK_CANCELLED)
		return;

	/* The half-copied file goes. */
	task_copy_close(task, 0);

	/* The next step deletes an old item moved aside: the task goes on with such steps only. */
	task->clearing = task->step_index < task->step_count && task_aside_step(task, &task->steps[task->step_index]);
	if (task->clearing != 0)
		return;

	/* What the task was replacing goes back, and the task ends. */
	task_put_back(task);
	task_drop_empty_records(task);
	task_note_trashless(task);
	task->state = FM_TASK_CANCELLED;
}

/*
 * Frees a task and everything it holds (its open folders and files too).
 */
void
fm_task_free(
	struct fm_task *task)
{
	size_t index;

	/* Nothing to free. */
	if (task == NULL)
		return;

	/* A file being copied is closed (and its half copy removed). */
	task_copy_close(task, 0);

	/* The folders still open, with their paths. */
	for (index = 0; index < task->walk_count; index++) {
		if (task->walks[index].directory != NULL)
			closedir(task->walks[index].directory);
		free(task->walks[index].source);
		free(task->walks[index].target);
	}

	/* The table of walks. */
	free(task->walks);

	/* The steps' paths and the table. */
	for (index = 0; index < task->step_count; index++) {
		free(task->steps[index].source);
		free(task->steps[index].target);
		free(task->steps[index].link_source);
	}

	/* A trash record or replacement state not yet planned. */
	free(task->record);
	task_clear_replace(task);

	/* The table of steps. */
	free(task->steps);

	/* The sources, the results, the replaced items' places in the trash and the sources' own folders. */
	for (index = 0; index < task->source_count; index++) {
		free(task->sources[index]);
		if (task->results != NULL)
			free(task->results[index]);
		if (task->replaced != NULL)
			free(task->replaced[index]);
		if (task->backups != NULL)
			free(task->backups[index]);
		if (task->folders != NULL)
			free(task->folders[index]);
	}

	/* The folders a move merged. */
	for (index = 0; index < task->merged_count; index++)
		free(task->merged[index]);

	/* The paths a cut's paste was made from. */
	for (index = 0; index < task->cut_count; index++)
		free(task->cut_paths[index]);
	free(task->cut_paths);

	/* The tables themselves. */
	free(task->sources);
	free(task->results);
	free(task->failed);
	free(task->collisions);
	free(task->replaced);
	free(task->backups);
	free(task->folders);
	free(task->merged);
	free(task->trashless);
	free(task);
}

/*
 * Tells whether a source of a task went through to its end: planned whole,
 * every step of it carried out and none failed.  A task cancelled part way
 * leaves the sources it did not finish out of this.
 */
int
fm_task_done(
	const struct fm_task *task,
	size_t index)
{
	size_t limit;

	/* Only a source of the task that did not fail. */
	if (index >= task->source_count || task->failed[index] != 0)
		return 0;

	/* The sources before the first one not wholly planned (a folder still walked). */
	limit = task->source_index;
	if (task->walk_count != 0U && task->walks[0].owner < limit)
		limit = task->walks[0].owner;
	if (task->replace_pending != 0 && task->replace_owner < limit)
		limit = task->replace_owner;
	if (task->record != NULL && task->record_owner < limit)
		limit = task->record_owner;

	/* And before the source of the first step not carried out. */
	if (task->step_index < task->step_count && task->steps[task->step_index].owner < limit)
		limit = task->steps[task->step_index].owner;

	/* Reports whether this one is among them. */
	if (index >= limit)
		return 0;

	/* The source is finished. */
	return 1;
}

/*
 * Lists the items of a partially-moved source that were copied and removed
 * from the source, as (from, to) tables of pointers into task->steps (the
 * caller frees the tables, not the strings).  A removed folder stands for
 * its contents.  Returns 0, or ENOMEM.
 */
int
fm_task_moved(
	const struct fm_task *task,
	size_t index,
	char ***from,
	char ***to,
	size_t *count)
{
	const struct fm_step *step;
	const struct fm_step *copy;
	const char *source;
	const char *last_dir;
	char **sources;
	char **targets;
	size_t at;
	size_t kept;
	size_t last_dir_len;
	int done;
	int cmp;

	*from = NULL;
	*to = NULL;
	*count = 0U;

	/* Only a partially-failed move or trash task has individually-moved items to collect. */
	if (index >= task->source_count || (task->kind != FM_TASK_MOVE && task->kind != FM_TASK_TRASH))
		return 0;

	/* A finished source is recorded whole by its caller, and an empty plan moved nothing. */
	done = fm_task_done(task, index);
	if (done != 0 || task->step_count == 0U)
		return 0;

	/* Allocates pointer tables for the moved pairs. */
	sources = calloc(task->step_count + 1U, sizeof(char *));
	targets = calloc(task->step_count + 1U, sizeof(char *));
	if (sources == NULL || targets == NULL) {
		free(sources);
		free(targets);
		return ENOMEM;
	}

	/*
	 * Walks removal steps in reverse.  Because task_plan_walk plans in
	 * depth-first LIFO order, a removed RMDIR folder is immediately
	 * followed in reverse by all of its descendants, so comparing only
	 * against the last kept RMDIR folder is O(N).  A file covers nothing
	 * and never updates last_dir.
	 */
	kept = 0U;
	last_dir = NULL;
	last_dir_len = 0U;
	for (at = task->step_count; at > 0U; at--) {
		step = &task->steps[at - 1U];
		if (step->owner != index || step->copied == 0U || step->done == 0)
			continue;
		copy = &task->steps[step->copied - 1U];
		source = copy->link_source != NULL ? copy->link_source : copy->source;
		if (source == NULL || copy->target == NULL || copy->staged != 0)
			continue;
		if (last_dir != NULL) {
			cmp = strncmp(source, last_dir, last_dir_len);
			if (cmp == 0 && source[last_dir_len] == '/')
				continue;
		}
		sources[kept] = (char *)source;
		targets[kept] = copy->target;
		kept++;
		if (step->kind == FM_STEP_RMDIR) {
			last_dir = source;
			last_dir_len = strlen(source);
		}
	}

	/* Nothing from this source was both copied and removed. */
	if (kept == 0U) {
		free(sources);
		free(targets);
		return 0;
	}

	*from = sources;
	*to = targets;
	*count = kept;
	return 0;
}

/*
 * Names what a kind of task does, for the log and the status pill.
 */
const char *
fm_task_verb(
	unsigned kind)
{
	/* Each kind's verb. */
	switch (kind) {
	case FM_TASK_COPY:
		return "copy";
	case FM_TASK_MOVE:
		return "move";
	case FM_TASK_TRASH:
		return "trash";
	case FM_TASK_RESTORE:
		return "restore";
	case FM_TASK_DELETE:
		return "delete";
	case FM_TASK_DUPLICATE:
		return "duplicate";
	case FM_TASK_LINK:
		return "link";
	default:
		break;
	}

	/* A kind this program does not know. */
	return "task";
}

/*
 * Tells whether a source of a copy or a move would land on a name its
 * destination already has (another item than the source itself), or one
 * only an earlier source gives it (see fm_task_doubled): 1 when it would,
 * 0 otherwise.
 */
int
fm_task_collides(
	const struct fm_task *task,
	size_t index)
{
	struct stat status;
	char path[2 * FM_OPS_PATH_MAX + 32];
	char parent[FM_OPS_PATH_MAX];
	int nameless;
	int written;
	int taken;
	int same;
	int doubled;

	/* Only a copy and a move can meet a taken name. */
	if (task->kind != FM_TASK_COPY && task->kind != FM_TASK_MOVE)
		return 0;
	if (index >= task->source_count)
		return 0;

	/* A path without a name of its own would name the destination itself; the plan refuses it. */
	nameless = task_nameless(task->sources[index]);
	if (nameless != 0)
		return 0;

	/* The path the source would take under its own name. */
	written = snprintf(path, sizeof(path), "%s/%s", fm_task_folder(task, index), task_base(task->sources[index]));
	if (written < 0 || (size_t)written >= sizeof(path))
		return 0;

	/* The source itself (a copy or a move into its own folder, however the two paths spell it) is not in the way. */
	task_parent(task->sources[index], parent, sizeof(parent));
	same = task_same_folder(parent, fm_task_folder(task, index));
	if (same != 0)
		return 0;

	/* An earlier source of the task takes the name. */
	doubled = fm_task_doubled(task, index);
	if (doubled != 0)
		return 1;

	/* Nothing there: the name is free. */
	taken = lstat(path, &status);
	if (taken != 0)
		return 0;

	/* Succeeded: another item has the name. */
	return 1;
}

/*
 * Tells whether a source of a copy or a move would land where another
 * source of the same task is or lands, so that replacing would take that
 * one's item: the item at the source's place is a source itself, an earlier
 * source of the same name into the same folder takes the name (a free one,
 * or one it replaces), or earlier sources are merged into what is at the
 * place.  Such a source can only keep both or be skipped.  Returns 1 when
 * it would, 0 otherwise.
 */
int
fm_task_doubled(
	const struct fm_task *task,
	size_t index)
{
	struct stat status;
	struct stat other_status;
	char path[2 * FM_OPS_PATH_MAX + 32];
	const char *folder;
	const char *other;
	const char *base;
	const char *other_base;
	size_t at;
	size_t length;
	int nameless;
	int written;
	int differs;
	int same;
	int absent;
	int error;

	/* Only sources from several folders of a copy or a move can meet each other. */
	if (task->kind != FM_TASK_COPY && task->kind != FM_TASK_MOVE)
		return 0;
	if (index >= task->source_count || task->mixed == 0)
		return 0;
	nameless = task_nameless(task->sources[index]);
	if (nameless != 0)
		return 0;

	/* The source's place, and whether something is there now. */
	folder = fm_task_folder(task, index);
	base = task_base(task->sources[index]);
	written = snprintf(path, sizeof(path), "%s/%s", folder, base);
	if (written < 0 || (size_t)written >= sizeof(path))
		return 0;
	length = strlen(path);
	absent = lstat(path, &status);

	/* Each other source. */
	for (at = 0; at < task->source_count; at++) {
		if (at == index)
			continue;

		/* One that is the item at the place. */
		other_base = task_base(task->sources[at]);
		differs = strcmp(other_base, base);
		if (differs == 0 && absent == 0) {
			error = lstat(task->sources[at], &other_status);
			if (error == 0 && other_status.st_dev == status.st_dev && other_status.st_ino == status.st_ino)
				return 1;
		}

		/* The rest is about what earlier sources put somewhere. */
		if (at > index || task->collisions[at] == FM_COLLISION_SKIP)
			continue;

		/* One whose items are merged into the folder at the place, or below it. */
		other = fm_task_folder(task, at);
		differs = strncmp(other, path, length);
		if (differs == 0 && (other[length] == '\0' || other[length] == '/'))
			return 1;

		/* One of the same name into the same folder. */
		differs = strcmp(other_base, base);
		if (differs != 0)
			continue;
		same = task_same_folder(other, folder);
		if (same == 0)
			continue;

		/* It takes the name when nothing has it, or when it replaces what does. */
		if (absent != 0 || task->collisions[at] == FM_COLLISION_REPLACE)
			return 1;
	}

	/* No other source is or lands there. */
	return 0;
}

/*
 * Tells whether a source of a copy or a move can be merged into what has
 * its name in the destination: both are folders (not links to
 * folders), and neither holds the other.  1 when it can, 0 otherwise.
 */
int
fm_task_can_merge(
	const struct fm_task *task,
	size_t index)
{
	struct stat status;
	struct stat target_status;
	char target[2 * FM_OPS_PATH_MAX + 32];
	dev_t device;
	int collides;
	int written;
	int error;
	int folder;
	int inside;
	int doubled;

	/* Only a source whose name is taken by another item, not by an earlier source. */
	collides = fm_task_collides(task, index);
	if (collides == 0)
		return 0;
	doubled = fm_task_doubled(task, index);
	if (doubled != 0)
		return 0;

	/* The source is a folder. */
	error = lstat(task->sources[index], &status);
	if (error != 0)
		return 0;
	folder = S_ISDIR(status.st_mode);
	if (folder == 0)
		return 0;

	/* A move does not take a mount's contents away one by one (a drop from a mount copies them). */
	if (task->kind == FM_TASK_MOVE && task->by_default == 0) {
		error = task_parent_device(task->sources[index], &device);
		if (error != 0 || device != status.st_dev)
			return 0;
	}

	/* The item with its name is a folder too. */
	written = snprintf(target, sizeof(target), "%s/%s", fm_task_folder(task, index), task_base(task->sources[index]));
	if (written < 0 || (size_t)written >= sizeof(target))
		return 0;
	error = lstat(target, &target_status);
	if (error != 0)
		return 0;
	folder = S_ISDIR(target_status.st_mode);
	if (folder == 0)
		return 0;

	/* A folder that holds the other, either way round, would be merged into itself. */
	inside = task_inside(target, &status);
	if (inside != 0)
		return 0;
	inside = task_inside(task->sources[index], &target_status);
	if (inside != 0)
		return 0;

	/* Succeeded: the two folders can be merged. */
	return 1;
}

/*
 * Merges a source folder into the folder with its name in the source's
 * destination: at its place in the task the source is
 * replaced by the items it holds, sorted by name, each going into that
 * folder and keeping both until an answer says otherwise.  A move also
 * keeps the source folder to remove once it is empty.
 *
 * Returns 0 with how many items took the source's place, or an errno
 * value with the task unchanged.
 */
int
fm_task_merge(
	struct fm_task *task,
	size_t index,
	size_t *added)
{
	char target[2 * FM_OPS_PATH_MAX + 32];
	char **names;
	char **items;
	char **item_folders;
	char **merged;
	char *merged_source;
	size_t name_count;
	size_t name_index;
	size_t count;
	size_t tail;
	int can_merge;
	int written;
	int error;

	/* Nothing is added until the merge is whole. */
	*added = 0U;

	/* Only two folders merge. */
	can_merge = fm_task_can_merge(task, index);
	if (can_merge == 0)
		return EINVAL;

	/* The folder the source merges into. */
	written = snprintf(target, sizeof(target), "%s/%s", fm_task_folder(task, index), task_base(task->sources[index]));
	if (written < 0 || (size_t)written >= sizeof(target))
		return ENAMETOOLONG;

	/* The names of the items the source holds, sorted. */
	error = task_read_names(task->sources[index], &names, &name_count);
	if (error != 0)
		return error;

	/* Each item's path in the source, and the merged folder it goes into; the names are not needed after. */
	error = task_merge_tables(task->sources[index], target, names, name_count, &items, &item_folders);
	task_free_names(names, name_count);
	if (error != 0)
		return error;

	/* A move keeps the source folder, removed once its contents have moved. */
	merged_source = NULL;
	if (task->kind == FM_TASK_MOVE) {
		merged_source = strdup(task->sources[index]);
		if (merged_source == NULL) {
			task_free_names(items, name_count);
			task_free_names(item_folders, name_count);
			return ENOMEM;
		}

		/* Room for it among the merged folders. */
		merged = realloc(task->merged, (task->merged_count + 1U) * sizeof(task->merged[0]));
		if (merged == NULL) {
			free(merged_source);
			task_free_names(items, name_count);
			task_free_names(item_folders, name_count);
			return ENOMEM;
		}

		/* The grown table of merged folders. */
		task->merged = merged;
	}

	/* Room in the task's tables for the items in place of the source. */
	count = task->source_count - 1U + name_count;
	error = task_grow(task, count);
	if (error != 0) {
		free(merged_source);
		task_free_names(items, name_count);
		task_free_names(item_folders, name_count);
		return error;
	}

	/* The source and its own folder go; it has no result and replaced nothing yet. */
	free(task->sources[index]);
	free(task->folders[index]);
	free(task->results[index]);
	free(task->replaced[index]);
	free(task->backups[index]);

	/* The sources after it move along to make room for the items. */
	tail = task->source_count - index - 1U;
	memmove(&task->sources[index + name_count], &task->sources[index + 1U], tail * sizeof(task->sources[0]));
	memmove(&task->folders[index + name_count], &task->folders[index + 1U], tail * sizeof(task->folders[0]));
	memmove(&task->results[index + name_count], &task->results[index + 1U], tail * sizeof(task->results[0]));
	memmove(&task->replaced[index + name_count], &task->replaced[index + 1U], tail * sizeof(task->replaced[0]));
	memmove(&task->backups[index + name_count], &task->backups[index + 1U], tail * sizeof(task->backups[0]));
	memmove(&task->failed[index + name_count], &task->failed[index + 1U], tail * sizeof(task->failed[0]));
	memmove(&task->collisions[index + name_count], &task->collisions[index + 1U], tail * sizeof(task->collisions[0]));

	/* The items in the source's place, each into the merged folder, keeping both until answered. */
	for (name_index = 0; name_index < name_count; name_index++) {
		task->sources[index + name_index] = items[name_index];
		task->folders[index + name_index] = item_folders[name_index];
		task->results[index + name_index] = NULL;
		task->replaced[index + name_index] = NULL;
		task->backups[index + name_index] = NULL;
		task->failed[index + name_index] = 0;
		task->collisions[index + name_index] = FM_COLLISION_KEEP_BOTH;
	}

	/* The entries past the new end are empty, as the tables' terminators. */
	task->sources[count] = NULL;
	task->folders[count] = NULL;
	task->results[count] = NULL;
	task->replaced[count] = NULL;
	task->backups[count] = NULL;
	task->source_count = count;

	/* The moved folder to remove at the end. */
	if (merged_source != NULL) {
		task->merged[task->merged_count] = merged_source;
		task->merged_count++;
	}

	/* The items came from another folder than the sources around them, maybe. */
	task->mixed = task_mixed(task);

	/* The tables go; the paths in them now belong to the task. */
	free(items);
	free(item_folders);

	/* Succeeded: the items stand where the source stood. */
	*added = name_count;
	return 0;
}

/*
 * Returns the folder a source of a task goes into: its own when it has one
 * (a merged folder's items, a redo's pairs), else the task's
 * destination.
 */
const char *
fm_task_folder(
	const struct fm_task *task,
	size_t index)
{
	/* A source past the table, or without a folder of its own, goes to the destination. */
	if (task->folders == NULL || index >= task->source_count)
		return task->destination;
	if (task->folders[index] == NULL)
		return task->destination;

	/* Reports the source's own folder. */
	return task->folders[index];
}

/*
 * Gives a source of a task a folder of its own to go into, in place of the
 * destination (a redo puts each item where it first went).
 * Returns 0, or an errno value.
 */
int
fm_task_set_folder(
	struct fm_task *task,
	size_t index,
	const char *folder)
{
	char *copy;

	/* Only a source of the task. */
	if (index >= task->source_count)
		return EINVAL;

	/* The folder, copied. */
	copy = strdup(folder);
	if (copy == NULL)
		return ENOMEM;

	/* Succeeded: it replaces the one the source had. */
	free(task->folders[index]);
	task->folders[index] = copy;
	return 0;
}

/*
 * Adds a folder to remove at the end of a move task when empty (deepest
 * first when added in creation order).  Returns 0, or an errno value.
 */
int
fm_task_add_empty_folder(
	struct fm_task *task,
	const char *folder)
{
	char **grown;
	char *copy;

	/* Copies the path first so the task's table is left intact on failure. */
	if (task == NULL || folder == NULL)
		return EINVAL;
	copy = strdup(folder);
	if (copy == NULL)
		return ENOMEM;

	/* Appends the folder to the empty-folder cleanup list. */
	grown = realloc(task->merged, (task->merged_count + 1U) * sizeof(task->merged[0]));
	if (grown == NULL) {
		free(copy);
		return ENOMEM;
	}

	task->merged = grown;
	task->merged[task->merged_count] = copy;
	task->merged_count++;

	/* Succeeded: the folder will be removed if empty when the task ends. */
	return 0;
}

/*
 * Makes a folder and the folders above it that are missing (mkdir -p).
 * Returns 0 once the folder is there, or an errno value.
 */
int
fm_ops_mkdir_parents(
	const char *path)
{
	int error;

	/* The folders, one level at a time. */
	error = task_mkdir_parents(path);
	if (error != 0)
		return error;

	/* Succeeded: the folder is there. */
	return 0;
}

/*
 * Renames an item to a path nothing is at, never replacing what is there.
 * Returns 0, or an errno value (EEXIST when something is at the target).
 *
 * Where the system has a rename that refuses a taken target
 * (RENAME_NOREPLACE) the refusal and the rename are one step.  Without it,
 * or on a file system that does not support it, the target is looked at
 * first and then renamed to: what another program makes at the target
 * between the two is still replaced.  A hard link followed by an unlink
 * would close that gap only for files, and not where hard links are not
 * allowed, so it is not used.
 */
int
fm_ops_rename_new(
	const char *source,
	const char *target)
{
	struct stat status;
	int error;

#ifdef RENAME_NOREPLACE
	/* The system's own refusal of a taken target. */
	error = renameat2(AT_FDCWD, source, AT_FDCWD, target, RENAME_NOREPLACE);
	if (error == 0)
		return 0;

	/* Only a system or file system without the flag goes on to the look first. */
	if (errno != ENOSYS && errno != EINVAL && errno != ENOTSUP)
		return errno;
#endif

	/* Refuses a target something is at, or one that cannot be looked at. */
	error = lstat(target, &status);
	if (error == 0)
		return EEXIST;
	if (errno != ENOENT)
		return errno;

	/* The rename to the free target. */
	error = rename(source, target);
	if (error != 0)
		return errno;

	/* Succeeded: the item has its new path. */
	return 0;
}

/*
 * Finds a free path for a name in a folder: the name itself, or with the
 * suffix (" copy" for a duplicate), then with a number ("name 2.ext",
 * "name copy 2.ext").  A folder's name keeps its dots whole.
 *
 * Returns 0, or ENAMETOOLONG when no such path fits.
 */
int
fm_unique_name(
	const char *folder,
	const char *name,
	const char *suffix,
	char *path,
	size_t size)
{
	int error;

	/* Only what is on the disk takes a name. */
	error = task_unique_name(NULL, folder, name, suffix, path, size);
	if (error != 0)
		return error;

	/* Succeeded: the path is free. */
	return 0;
}

/*
 * Returns a monotonic time in milliseconds.
 */
uint64_t
fm_ops_clock(void)
{
	struct timespec now;
	int status;

	/* The monotonic clock. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return 0U;

	/* Reports it in milliseconds. */
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/* Plans until the plan is whole (0) or the deadline passes (1). */
static int
task_plan(
	struct fm_task *task,
	uint64_t deadline)
{
	uint64_t now;
	int error;

	/* A drop first learns whether it moves or copies. */
	if (task->by_default != 0)
		task_settle_drop(task);

	/* Walks and sources, one at a time (a failure is recorded with its source and the plan goes on). */
	for (;;) {
		/* A folder being walked goes on first, then permanent replacement finish, then the next source. */
		if (task->walk_count != 0U) {
			(void)task_plan_walk(task);
		} else if (task->replace_pending != 0) {
			/* Finishes a permanent replacement once its source has been staged. */
			task_plan_replace_finish(task);
			task->source_index++;
		} else if (task->record != NULL) {
			/* The record of an item put back goes after the whole of it. */
			task_plan_record(task);
		} else if (task->source_index < task->source_count) {
			error = task_plan_source(task);

			/* A source that failed is not planned again for the item it was replacing. */
			if (error != 0) {
				task->replacing = 0;
				task_clear_replace(task);
			}

			/* A source whose replaced item is being removed or swapped waits before advancing. */
			if (task->replacing == 0 && task->replace_pending == 0)
				task->source_index++;
		} else if (task->kind == FM_TASK_MOVE && task->merged_count != 0U && task->merged_planned == 0) {
			/* Last, the folders a move merged are removed once empty. */
			(void)task_plan_merged(task);
		} else {
			return 0;
		}

		/* The time is up: the rest in the next slice. */
		now = fm_ops_clock();
		if (now >= deadline)
			return 1;
	}
}

/*
 * Decides what a drop does, once, before its first step: it copies when any
 * source lies on another file system than the folder it goes into leads to
 * (through a link too), or cannot be looked at for another reason than being
 * gone, and stays a move otherwise.  A source that is gone, or whose folder
 * cannot be looked at, decides nothing: the plan tells its failure.
 */
static void
task_settle_drop(
	struct fm_task *task)
{
	struct stat folder;
	struct stat status;
	const char *into;
	const char *last;
	size_t index;
	int error;

	/* Decided once. */
	task->by_default = 0;

	/* Each source against the folder it goes into, looked at again only when it changes. */
	last = NULL;
	for (index = 0; index < task->source_count; index++) {
		into = fm_task_folder(task, index);
		if (last == NULL || strcmp(into, last) != 0) {
			last = NULL;
			error = stat(into, &folder);
			if (error != 0)
				continue;
			last = into;
		}

		/* A gone source says nothing; an unknown one, or one elsewhere, stays where it is. */
		error = lstat(task->sources[index], &status);
		if (error != 0 && (errno == ENOENT || errno == ENOTDIR))
			continue;
		if (error != 0 || status.st_dev != folder.st_dev) {
			task->kind = FM_TASK_COPY;
			return;
		}
	}

	/* The folders merged away, which alone say it when they held nothing. */
	if (task->merged_count == 0U)
		return;
	error = stat(task->destination, &folder);
	if (error != 0)
		return;
	for (index = 0; index < task->merged_count; index++) {
		error = lstat(task->merged[index], &status);
		if (error != 0 && (errno == ENOENT || errno == ENOTDIR))
			continue;
		if (error != 0 || status.st_dev != folder.st_dev) {
			task->kind = FM_TASK_COPY;
			return;
		}
	}
}

/* Plans the steps of the next source (a folder's contents follow in the walk); nonzero on failure. */
static int
task_plan_source(
	struct fm_task *task)
{
	struct stat status;
	struct stat target_status;
	struct fm_step *step;
	char target[2 * FM_OPS_PATH_MAX + 32];
	char parent[FM_OPS_PATH_MAX];
	char original[FM_OPS_PATH_MAX];
	char trash[FM_OPS_PATH_MAX];
	const char *source;
	const char *suffix;
	const char *folder;
	size_t owner;
	time_t deleted;
	dev_t device;
	unsigned outcome;
	int same_device;
	int same_folder;
	int in_trash;
	int nameless;
	int error;
	int trash_error;
	int record_error;

	/* The source and the folder it goes into (a copy's or a move's); its steps are its own. */
	owner = task->source_index;
	task->owner = owner;
	source = task->sources[owner];
	folder = fm_task_folder(task, owner);

	/* Refuses a path that does not end in an item's name: joined to a folder it is the folder itself, or the one above. */
	nameless = task_nameless(source);
	if (nameless != 0) {
		task_fail(task, owner, EINVAL, source);
		return -1;
	}

	/* What the source is (a deleted trash item whose record alone was left cleans up that record). */
	error = lstat(source, &status);
	if (error != 0) {
		error = errno;
		if (error == ENOENT && task->kind == FM_TASK_DELETE) {
			trash_error = fm_trash_of(source, trash, sizeof(trash));
			if (trash_error == 0) {
				task_trash_record(trash, task_base(source), target, sizeof(target));
				record_error = lstat(target, &target_status);
				if (record_error == 0) {
					task->results[owner] = strdup(source);
					task->record = strdup(target);
					task->record_owner = owner;
					if (task->record == NULL) {
						task_fail(task, owner, ENOMEM, target);
						return -1;
					}

					/* Succeeded: only the leftover record remains to remove. */
					return 0;
				}
			}
		}

		task_fail(task, owner, error, source);
		return -1;
	}

	/* Each kind plans differently. */
	switch (task->kind) {
	case FM_TASK_COPY:
	case FM_TASK_DUPLICATE:
		/* A folder cannot be copied into itself. */
		error = task_inside(folder, &status);
		if (error != 0) {
			task_fail(task, owner, EINVAL, source);
			return -1;
		}

		/* The target in the destination, as the name's collision says, then the copy of the tree. */
		suffix = NULL;
		if (task->kind == FM_TASK_DUPLICATE)
			suffix = " copy";
		error = task_resolve(task, owner, source, suffix, target, sizeof(target), &outcome);
		if (error != 0) {
			task_fail(task, owner, error, source);
			return -1;
		}

		/* A skipped source, or one whose replaced item is removed first, plans nothing of its own now. */
		if (outcome != TASK_TARGET_READY)
			return 0;

		/* The copy goes to the real target (or its staging path when permanently replacing); the tree is planned. */
		if (task->replace_pending != 0)
			task->results[owner] = strdup(task->replace_target);
		else
			task->results[owner] = strdup(target);
		error = task_plan_copy(task, source, target, &status);
		break;
	case FM_TASK_MOVE:
		/* An item already in the destination stays where it is. */
		task_parent(source, parent, sizeof(parent));
		same_folder = task_same_folder(parent, folder);
		if (same_folder != 0) {
			task->results[owner] = strdup(source);
			return 0;
		}

		/* A folder cannot be moved into itself. */
		error = task_inside(folder, &status);
		if (error != 0) {
			task_fail(task, owner, EINVAL, source);
			return -1;
		}

		/* The target in the destination, as the name's collision says. */
		error = task_resolve(task, owner, source, NULL, target, sizeof(target), &outcome);
		if (error != 0) {
			task_fail(task, owner, error, source);
			return -1;
		}

		/* A skipped source, or one whose replaced item is removed first, plans nothing of its own now. */
		if (outcome != TASK_TARGET_READY)
			return 0;

		/* The item goes to the real target (or its staging path when permanently replacing). */
		if (task->replace_pending != 0)
			task->results[owner] = strdup(task->replace_target);
		else
			task->results[owner] = strdup(target);

		/* Within one file system a rename; across (and moving out of cloud), a copy and removal. */
		same_device = 0;
		error = stat(folder, &target_status);
		if (error == 0 && target_status.st_dev == status.st_dev)
			same_device = 1;
		if (fm_mounts_is_cloud(source) != 0 && fm_mounts_is_cloud(folder) == 0)
			same_device = 0;
		if (same_device != 0 && task->replace_pending != 0) {
			/* The source is not moved aside: the swap renames it straight to the name. */
			free(task->replace_staging);
			task->replace_staging = strdup(source);
			error = 0;
			if (task->replace_staging == NULL)
				error = ENOMEM;
		} else if (same_device != 0) {
			step = task_add(task, FM_STEP_RENAME, source, target);
			error = 0;
			if (step == NULL)
				error = ENOMEM;
		} else if (task->replace_pending != 0) {
			/* Only the copy: the source goes after the swap. */
			error = task_plan_copy(task, source, target, &status);
		} else {
			error = task_plan_transfer(task, source, target, &status);
		}

		/* The move is planned. */
		break;
	case FM_TASK_TRASH:
		/* An item in a trash already stays, with the record of where it was (an undo takes back what was put there). */
		in_trash = 0;
		if (task->undoing == 0)
			in_trash = task_in_trash(source);
		if (in_trash != 0) {
			task->results[owner] = strdup(source);
			break;
		}

		/*
		 * The item into its trash: its volume's, or the home trash;
		 * the destination when neither is there.
		 */
		error = fm_trash_for(source, trash, sizeof(trash));
		if (error != 0)
			error = fm_path_copy(trash, sizeof(trash), task->destination);

		/* The item into that trash, with the record of where it was. */
		if (error == 0)
			error = task_plan_trash(task, trash, source, &status, target, sizeof(target));
		if (error == 0)
			task->results[owner] = strdup(target);

		/* The move into the trash is planned. */
		break;
	case FM_TASK_RESTORE:
		/* The trash the item is in (a volume's), else the destination. */
		error = fm_trash_of(source, trash, sizeof(trash));
		if (error != 0)
			error = fm_path_copy(trash, sizeof(trash), task->destination);
		if (error != 0) {
			task_fail(task, owner, error, source);
			return -1;
		}

		/* Where the item was, from its record in that trash. */
		error = fm_trash_info_read(trash, task_base(source), original, sizeof(original), &deleted);
		if (error != 0) {
			task_fail(task, owner, error, source);
			return -1;
		}

		/* A free name in the folder it was in (made again if it is gone). */
		error = task_parent(original, parent, sizeof(parent));
		if (error != 0) {
			task_fail(task, owner, error, source);
			return -1;
		}
		(void)task_mkdir_parents(parent);
		error = task_unique_name(task, parent, task_base(original), NULL, target, sizeof(target));
		if (error != 0) {
			task_fail(task, owner, error, source);
			return -1;
		}

		/* The item goes there. */
		task->results[owner] = strdup(target);

		/* The item back: a rename, or a copy and a removal across file systems. */
		same_device = 0;
		error = stat(parent, &target_status);
		if (error == 0 && target_status.st_dev == status.st_dev)
			same_device = 1;
		if (same_device != 0) {
			step = task_add(task, FM_STEP_RENAME, source, target);
			error = 0;
			if (step == NULL)
				error = ENOMEM;
		} else {
			error = task_plan_transfer(task, source, target, &status);
		}

		/* The record goes once the item is back, after every step of it (a folder's contents are planned later). */
		if (error == 0)
			error = task_trash_record(trash, task_base(source), target, sizeof(target));
		if (error == 0) {
			task->record = strdup(target);
			task->record_owner = owner;
			if (task->record == NULL)
				error = ENOMEM;
		}
		break;
	case FM_TASK_DELETE:
		/* A mount is not emptied: what is in it is another file system's. */
		error = task_parent_device(source, &device);
		if (error == 0 && device != status.st_dev) {
			task_fail(task, owner, EBUSY, source);
			task_note_mount(task);
			return -1;
		}

		/* The folder it is in could not be looked at. */
		if (error != 0)
			break;

		/* The tree, children before their folders; a trashed item's record goes once all of it is gone. */
		task->results[owner] = strdup(source);
		error = task_plan_delete(task, source, NULL, &status, 0);
		if (error == 0) {
			trash_error = fm_trash_of(source, trash, sizeof(trash));
			if (trash_error == 0) {
				trash_error = task_trash_record(trash, task_base(source), target, sizeof(target));
				if (trash_error == 0) {
					record_error = lstat(target, &target_status);
					if (record_error == 0) {
						task->record = strdup(target);
						task->record_owner = owner;
						if (task->record == NULL)
							error = ENOMEM;
					}
				}
			}
		}
		break;
	case FM_TASK_LINK:
		/* A symbolic link to the source under a free name. */
		error = task_unique_name(task, task->destination, task_base(source), NULL, target, sizeof(target));
		if (error != 0) {
			task_fail(task, owner, error, source);
			return -1;
		}

		/* The link goes there. */
		task->results[owner] = strdup(target);
		step = task_add(task, FM_STEP_SYMLINK, source, target);
		error = 0;
		if (step == NULL)
			error = ENOMEM;
		break;
	default:
		error = EINVAL;
		break;
	}

	/* Reports a source that could not be planned. */
	if (error != 0) {
		task_fail(task, owner, error, source);
		return -1;
	}

	/* Succeeded: the source's first steps are planned. */
	return 0;
}

/*
 * Finds where a source of a task goes in its destination, as the source's
 * collision choice says: the next free name (keep both, or a name nobody
 * has), nowhere (skip), or the taken name itself once the item there is
 * removed (replace): its removal is planned now, and the source is planned
 * again next with outcome ready.  Returns 0 with the outcome, or an errno
 * value.
 */
static int
task_resolve(
	struct fm_task *task,
	size_t owner,
	const char *source,
	const char *suffix,
	char *target,
	size_t size,
	unsigned *outcome)
{
	struct stat status;
	char trash[FM_OPS_PATH_MAX];
	char trashed[2 * FM_OPS_PATH_MAX + 32];
	char staging[2 * FM_OPS_PATH_MAX + 32];
	char backup[2 * FM_OPS_PATH_MAX + 32];
	const char *folder;
	unsigned collision;
	int collides;
	int written;
	int inside;
	int taken;
	int absent;
	int missing;
	int error;

	/* Ready unless said otherwise; the source goes into its own folder or the destination. */
	*outcome = TASK_TARGET_READY;
	folder = fm_task_folder(task, owner);

	/* The replaced item's removal is planned: the source takes its name. */
	if (task->replacing != 0) {
		task->replacing = 0;
		written = snprintf(target, size, "%s/%s", folder, task_base(source));
		if (written < 0 || (size_t)written >= size)
			return ENAMETOOLONG;
		return 0;
	}

	/* What the user chose for this source's name, and whether it is taken. */
	collision = task->collisions[owner];
	collides = fm_task_collides(task, owner);

	/* A free name, or a choice to keep both, takes the next free name. */
	if (collides == 0 || collision == FM_COLLISION_KEEP_BOTH) {
		error = task_unique_name(task, folder, task_base(source), suffix, target, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* A skipped source goes nowhere; it is not a failure. */
	if (collision == FM_COLLISION_SKIP) {
		*outcome = TASK_TARGET_SKIP;
		task->skip_count++;
		return 0;
	}

	/* The item that has the name, which the source replaces. */
	written = snprintf(target, size, "%s/%s", folder, task_base(source));
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;

	/* An item there that is the folder the source goes into, or holds it or any source, cannot be replaced: they would go with it. */
	absent = lstat(target, &status);
	missing = errno;
	if (absent == 0) {
		inside = task_inside(folder, &status);
		if (inside != 0)
			return EINVAL;
		inside = task_holds_source(task, target, &status);
		if (inside != 0)
			return EINVAL;
	}

	/* What an earlier source of the task puts there is not replaced: both are kept. */
	taken = task_taken(task, target);
	if (taken == 0)
		taken = task_taken_under(task, target);
	if (taken != 0) {
		error = task_unique_name(task, folder, task_base(source), suffix, target, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* There is nothing to replace. */
	if (absent != 0)
		return missing;

	/*
	 * Moves the replaced item to its trash when one is available, so undo
	 * can put it back.  A permanent replacement still tries the trash
	 * first and only replaces in place without trash when confirmed.
	 */
	error = fm_trash_for(target, trash, sizeof(trash));
	if (error == 0) {
		error = task_plan_trash(task, trash, target, &status, trashed, sizeof(trashed));
		if (error != 0)
			return error;

		/* Where the replaced item waits, for undo. */
		task->replaced[owner] = strdup(trashed);

		/*
		 * The next planning of this source is its own: replacing tells
		 * task_resolve to give it the name just freed.
		 */
		task->replacing = 1;
		*outcome = TASK_TARGET_REMOVING;

		/* Succeeded: the replaced item's removal is planned. */
		return 0;
	}

	/* Without confirmation to delete permanently, a missing trash refuses replacement. */
	if (collision != FM_COLLISION_REPLACE_FOREVER)
		return error;

	/* Chooses two distinct temporary names in the same folder for staging and backup. */
	error = task_temp_name(task, folder, task_base(source), NULL, staging, sizeof(staging));
	if (error != 0)
		return error;
	error = task_temp_name(task, folder, task_base(source), staging, backup, sizeof(backup));
	if (error != 0)
		return error;

	/* Keeps the permanent replacement state so swap and cleanup are planned after staging. */
	task->replace_target = strdup(target);
	task->replace_staging = strdup(staging);
	task->replace_backup = strdup(backup);
	task->backups[owner] = strdup(backup);
	if (task->replace_target == NULL ||
	    task->replace_staging == NULL ||
	    task->replace_backup == NULL ||
	    task->backups[owner] == NULL) {
		task_clear_replace(task);
		free(task->backups[owner]);
		task->backups[owner] = NULL;
		return ENOMEM;
	}

	task->replace_owner = owner;
	task->replace_is_dir = S_ISDIR(status.st_mode) ? 1 : 0;
	task->replace_device = status.st_dev;
	task->replace_pending = 1;
	task->replace_first = task->step_count;

	/* Directs the source's copy or move into the staging path first. */
	error = fm_path_copy(target, size, staging);
	if (error != 0) {
		task_clear_replace(task);
		return error;
	}

	/* Succeeded: the source stages into a temporary name before the swap. */
	return 0;
}

/*
 * Plans the end of a permanent replacement once its source has been staged:
 * the staged copy written to the disk, the swap, the new name written, then
 * the old item deleted and, for a move by copy, the source removed.  Nothing
 * after a step that fails is carried out.
 */
static void
task_plan_replace_finish(
	struct fm_task *task)
{
	struct fm_step *step;
	struct fm_walk *walk;
	size_t owner;
	size_t first;
	int has_copy;
	int error;

	/* Nothing to plan when no permanent replacement is pending. */
	if (task->replace_pending == 0)
		return;
	owner = task->replace_owner;
	task->owner = owner;

	/* Skips the swap when staging itself failed during planning. */
	if ((task->failed[owner] & (1 | TASK_BLOCKED)) != 0) {
		task_clear_replace(task);
		return;
	}

	/* A copy is on the disk before anything of the old item moves. */
	first = task->replace_first;
	has_copy = task->step_count > first;
	if (has_copy != 0) {
		error = task_plan_syncs(task, first);
		if (error != 0) {
			task_fail(task, owner, error, task->replace_target);
			task_clear_replace(task);
			return;
		}
	}

	/* Moves the original item aside, moves the staged item into place, then deletes the original. */
	step = task_add(task, FM_STEP_RENAME, task->replace_target, task->replace_backup);
	if (step == NULL) {
		task_fail(task, owner, ENOMEM, task->replace_target);
		task_clear_replace(task);
		return;
	}
	step->guarded = 1;

	step = task_add(task, FM_STEP_RENAME, task->replace_staging, task->replace_target);
	if (step == NULL) {
		task_fail(task, owner, ENOMEM, task->replace_target);
		task_clear_replace(task);
		return;
	}
	step->guarded = 1;

	/* The new item's name is on the disk before the old item and the source go. */
	if (has_copy != 0) {
		step = task_add(task, FM_STEP_SYNC, fm_task_folder(task, owner), NULL);
		if (step == NULL) {
			task_fail(task, owner, ENOMEM, task->replace_target);
			task_clear_replace(task);
			return;
		}
		step->copied = first + 1U;
		step->guarded = 1;
	}

	/*
	 * A moved source goes last.  Its walk is put under the old item's, so
	 * that it is planned after it.
	 */
	if (has_copy != 0 && task->kind == FM_TASK_MOVE) {
		error = task_push_walk(task, task->sources[owner], NULL, 0);
		if (error != 0) {
			task_fail(task, owner, error, task->sources[owner]);
			task_clear_replace(task);
			return;
		}
		walk = &task->walks[task->walk_count - 1U];
		walk->removal = 1;
		walk->first = first;
		walk->swapped = 1;
	}

	/* Removes the moved-aside original item only if both renames succeeded. */
	if (task->replace_is_dir == 0) {
		step = task_add(task, FM_STEP_UNLINK, task->replace_backup, NULL);
		if (step == NULL) {
			task_fail_cleanup(task, owner, ENOMEM, task->replace_backup);
			task_clear_replace(task);
			return;
		}

		/* Keeps the moved-aside file intact if any prior step failed. */
		step->guarded = 1;
	} else {
		error = task_push_walk(task, task->replace_target, task->replace_backup, 1);
		if (error != 0) {
			task_fail_cleanup(task, owner, error, task->replace_backup);
			task_clear_replace(task);
			return;
		}

		/* Marks the deletion walk guarded so planning errors do not block the rename swap. */
		task->walks[task->walk_count - 1U].guarded = 1;
		task->walks[task->walk_count - 1U].device = task->replace_device;
	}

	/* Clears the staging metadata now that the finishing steps are planned. */
	task_clear_replace(task);
}

/* Releases the temporary paths held while planning a permanent replacement. */
static void
task_clear_replace(
	struct fm_task *task)
{
	/* Frees any buffered paths and clears the pending flag. */
	free(task->replace_target);
	free(task->replace_staging);
	free(task->replace_backup);
	task->replace_target = NULL;
	task->replace_staging = NULL;
	task->replace_backup = NULL;
	task->replace_pending = 0;
	task->replace_is_dir = 0;
	task->replace_first = 0U;
}

/* Chooses a hidden temporary path (.name.hex) in folder that does not exist or collide. */
static int
task_temp_name(
	const struct fm_task *task,
	const char *folder,
	const char *base,
	const char *other,
	char *path,
	size_t size)
{
	struct stat status;
	size_t folder_len;
	size_t stem_len;
	size_t max_stem;
	unsigned attempt;
	uint32_t token;
	int root;
	int written;
	int taken;

	/* Computes the longest UTF-8 prefix of base that fits both NAME_MAX and path buffers. */
	folder_len = strlen(folder);
	root = strcmp(folder, "/");
	if (root == 0)
		folder_len = 0U;
	max_stem = 255U - 10U;
	if (folder_len + 12U >= FM_OPS_PATH_MAX || folder_len + 12U >= size)
		return ENAMETOOLONG;
	if (FM_OPS_PATH_MAX - 1U - folder_len - 11U < max_stem)
		max_stem = FM_OPS_PATH_MAX - 1U - folder_len - 11U;
	if (size - 1U - folder_len - 11U < max_stem)
		max_stem = size - 1U - folder_len - 11U;

	/* Truncates at a UTF-8 character boundary. */
	stem_len = strlen(base);
	if (stem_len > max_stem) {
		stem_len = max_stem;
		while (stem_len > 0U && ((unsigned char)base[stem_len] & 0xc0U) == 0x80U)
			stem_len--;
	}
	if (stem_len == 0U)
		return ENAMETOOLONG;

	/* Tries random suffixes until one is free on disk and in the task plan. */
	for (attempt = 0U; attempt < 1000U; attempt++) {
		token = task_random_u32();
		if (root == 0)
			written = snprintf(path, size, "/.%.*s.%08x", (int)stem_len, base, (unsigned)token);
		else
			written = snprintf(path, size, "%s/.%.*s.%08x", folder, (int)stem_len, base, (unsigned)token);
		if (written < 0 || (size_t)written >= size || (size_t)written >= FM_OPS_PATH_MAX)
			return ENAMETOOLONG;

		/* Avoids matching the companion temporary name. */
		if (other != NULL && strcmp(path, other) == 0)
			continue;

		/* Skips any name already on disk or claimed by the task. */
		taken = lstat(path, &status);
		if (taken == 0 || errno != ENOENT)
			continue;
		if (task != NULL && task_taken(task, path) != 0)
			continue;

		/* Succeeded: temporary path is unused. */
		return 0;
	}

	/* Exhausted random candidates without finding an unused name. */
	return EEXIST;
}

/* Generates a 32-bit random value for temporary file names. */
static uint32_t
task_random_u32(void)
{
	static uint32_t fallback_state;
	struct timespec now;
	uint32_t value;
	ssize_t got;
	int fd;

	/* Prefers the kernel entropy pool when readable. */
	value = 0U;
	fd = open("/dev/urandom", O_RDONLY);
	if (fd >= 0) {
		got = read(fd, &value, sizeof(value));
		close(fd);
		if (got == (ssize_t)sizeof(value))
			return value;
	}

	/* Mixes monotonic clock, process ID, and a counter when entropy device is unavailable. */
	clock_gettime(CLOCK_MONOTONIC, &now);
	fallback_state = fallback_state * 1664525U + 1013904223U;
	value = fallback_state ^ (uint32_t)now.tv_nsec ^ (uint32_t)now.tv_sec ^ (uint32_t)getpid();

	/* Succeeded: returns a non-deterministic token. */
	return value;
}

/*
 * Plans the next entry of the folder being walked, or finishes the folder;
 * nonzero on failure.  Every failure is recorded with its source, so that
 * nothing whose copy was not planned is taken for copied.
 */
static int
task_plan_walk(
	struct fm_task *task)
{
	struct fm_walk *walk;
	struct dirent *item;
	struct stat status;
	char *source;
	char *target;
	size_t owner;
	int mount;
	int error;
	int dot;

	/* The folder's entries are the folder's source's steps. */
	walk = &task->walks[task->walk_count - 1U];
	owner = walk->owner;
	task->owner = owner;

	/* A moved folder's removals, now that its copy is planned. */
	if (walk->removal != 0) {
		error = task_plan_removals(task, walk->first, walk->swapped);
		if (error != 0)
			task_fail(task, owner, error, walk->source);
		(void)task_walk_finish(task, error);
		return error;
	}

	/* The folder, opened the first time it is walked. */
	if (walk->directory == NULL) {
		walk->directory = opendir(walk->source);
		if (walk->directory == NULL) {
			if (walk->guarded != 0)
				task_fail_cleanup(task, owner, errno, walk->source);
			else
				task_fail(task, owner, errno, walk->source);
			error = task_walk_finish(task, -1);
			return error;
		}
	}

	/* The next entry but . and .., or the end of the folder. */
	for (;;) {
		errno = 0;
		item = readdir(walk->directory);
		if (item == NULL && errno != 0) {
			/* A listing that stopped early is not the end of the folder. */
			if (walk->guarded != 0)
				task_fail_cleanup(task, owner, errno, walk->source);
			else
				task_fail(task, owner, errno, walk->source);
			error = task_walk_finish(task, -1);
			return error;
		}

		/* The end of the folder. */
		if (item == NULL) {
			error = task_walk_finish(task, 0);
			return error;
		}

		/* The folder itself and its parent are not entries. */
		dot = 0;
		if (item->d_name[0] == '.' && item->d_name[1] == '\0')
			dot = 1;
		if (item->d_name[0] == '.' && item->d_name[1] == '.' && item->d_name[2] == '\0')
			dot = 1;
		if (dot == 0)
			break;
	}

	/* The entry's paths. */
	source = task_join(walk->source, item->d_name);
	if (source == NULL) {
		task_fail(task, owner, ENOMEM, walk->source);
		return ENOMEM;
	}

	/* Where its copy goes, for a folder being copied. */
	target = NULL;
	if (walk->target != NULL) {
		target = task_join(walk->target, item->d_name);
		if (target == NULL) {
			task_fail(task, owner, ENOMEM, source);
			free(source);
			return ENOMEM;
		}
	}

	/* Rejects a child whose source or destination path exceeds the path limit without stopping siblings. */
	if (strlen(source) >= FM_OPS_PATH_MAX || (target != NULL && strlen(target) >= FM_OPS_PATH_MAX)) {
		walk->had_error = 1;
		if (walk->guarded != 0)
			task_fail_cleanup(task, owner, ENAMETOOLONG, source);
		else
			task_fail(task, owner, ENAMETOOLONG, source);
		free(source);
		free(target);
		return ENAMETOOLONG;
	}

	/* What the entry is, and its steps (a folder's contents are walked next, which may move the walks); a removal leaves a mount alone. */
	mount = 0;
	error = lstat(source, &status);
	if (error != 0) {
		error = errno;
	} else if (walk->post_order != 0 && status.st_dev != walk->device) {
		error = EBUSY;
		mount = 1;
	} else if (walk->post_order != 0) {
		error = task_plan_delete(task, source, target, &status, walk->guarded);
	} else {
		error = task_plan_copy(task, source, target, &status);
	}

	/* A failed entry is recorded: it stays, and so do the folders above it. */
	if (error != 0) {
		task->walks[task->walk_count - 1U].had_error = 1;
		if (task->walks[task->walk_count - 1U].guarded != 0)
			task_fail_cleanup(task, owner, error, source);
		else
			task_fail(task, owner, error, source);
		if (mount != 0)
			task_note_mount(task);
	}

	/* The paths are not needed any more. */
	free(source);
	free(target);

	/* Reports a failed entry. */
	if (error != 0)
		return error;

	/* Succeeded: the entry is planned. */
	return 0;
}

/* Closes the folder at the top of the walk stack; a folder being removed is removed after its contents. */
static int
task_walk_finish(
	struct fm_task *task,
	int error)
{
	struct fm_walk *walk;
	struct fm_step *step;
	const char *remove_path;

	/* The folder is closed. */
	walk = &task->walks[task->walk_count - 1U];
	if (walk->directory != NULL)
		closedir(walk->directory);
	walk->directory = NULL;

	/* A folder whose contents were copied without walk errors gets its mode, times, and attributes. */
	if (walk->post_order == 0 &&
	    walk->removal == 0 &&
	    walk->target != NULL &&
	    walk->mkdir_step != 0U &&
	    error == 0 &&
	    walk->had_error == 0) {
		task->owner = walk->owner;
		step = task_add(task, FM_STEP_FOLDER_DONE, walk->source, walk->target);
		if (step == NULL) {
			error = ENOMEM;
			task_fail(task, walk->owner, error, walk->target);
		} else {
			step->mode = walk->mode;
			step->modified = walk->modified;
			step->accessed = walk->accessed;
			step->mkdir_step = walk->mkdir_step;
		}
	}

	/* A folder whose contents were removed is removed itself, unless a child failed inside it. */
	if (walk->post_order != 0 && error == 0 && walk->had_error == 0) {
		remove_path = walk->source;
		if (walk->target != NULL)
			remove_path = walk->target;
		step = task_add(task, FM_STEP_RMDIR, remove_path, NULL);
		if (step == NULL) {
			error = ENOMEM;
			if (walk->guarded != 0)
				task_fail_cleanup(task, walk->owner, error, remove_path);
			else
				task_fail(task, walk->owner, error, remove_path);
		} else {
			step->guarded = walk->guarded;
		}
	}

	/* Propagates a child failure upward so parent folders are not scheduled for rmdir either. */
	if ((error != 0 || walk->had_error != 0) && task->walk_count > 1U)
		task->walks[task->walk_count - 2U].had_error = 1;

	/* The walk goes off the stack. */
	free(walk->source);
	free(walk->target);
	task->walk_count--;

	/* Reports how the folder ended. */
	if (error != 0)
		return error;

	/* Succeeded: the folder is planned. */
	return 0;
}

/*
 * Plans an item's move by copying it and removing the source.  The removals
 * are of the steps of the copy, never of what a second look at the source
 * finds: for a folder they are planned by an entry on the walk stack under
 * its copy, reached once the whole copy is planned.
 */
static int
task_plan_transfer(
	struct fm_task *task,
	const char *source,
	const char *target,
	const struct stat *status)
{
	struct fm_walk *walk;
	size_t first;
	int error;
	int folder;

	/* The steps from here on are the copy's. */
	first = task->step_count;

	/* A folder: the removals' entry under the copy's walk. */
	folder = S_ISDIR(status->st_mode);
	if (folder != 0) {
		error = task_push_walk(task, source, NULL, 0);
		if (error != 0)
			return error;
		walk = &task->walks[task->walk_count - 1U];
		walk->removal = 1;
		walk->first = first;
		error = task_plan_copy(task, source, target, status);
		if (error != 0)
			return error;
		return 0;
	}

	/* Anything else: the copy, then the removal. */
	error = task_plan_copy(task, source, target, status);
	if (error != 0)
		return error;
	error = task_plan_removals(task, first, 0);
	if (error != 0)
		return error;

	/* Succeeded: the move is planned. */
	return 0;
}

/*
 * Plans the removals of what the copying steps from an index on copy, the
 * last copied first (a folder's contents before the folder), once the
 * folders they copied into are on the disk.  Guarded removals follow a swap:
 * the folders were written before it, under names that are gone by then, and
 * nothing is removed once the source has failed.  What was copied out of a
 * mount is not removed there: the mount is told as a failure.
 */
static int
task_plan_removals(
	struct fm_task *task,
	size_t first,
	int guarded)
{
	struct fm_step *step;
	const char *path;
	const char *kept;
	dev_t device;
	size_t index;
	unsigned kind;
	unsigned removal;
	int error;

	/* The new names are on the disk before any source goes. */
	error = 0;
	if (guarded == 0)
		error = task_plan_syncs(task, first);
	if (error != 0)
		return error;

	/* Nothing was copied. */
	if (task->step_count == first)
		return 0;

	/* The file system the item itself is on, by the folder it is in. */
	path = task->steps[first].source;
	if (task->steps[first].link_source != NULL)
		path = task->steps[first].link_source;
	error = task_parent_device(path, &device);
	if (error != 0)
		return error;

	/* Each copying step, from the last back to the first. */
	kept = NULL;
	for (index = task->step_count; index > first; index--) {
		kind = task->steps[index - 1U].kind;
		if (kind == FM_STEP_COPY) {
			removal = FM_STEP_UNLINK;
			path = task->steps[index - 1U].source;
		} else if (kind == FM_STEP_SYMLINK) {
			removal = FM_STEP_UNLINK;
			path = task->steps[index - 1U].link_source;
		} else if (kind == FM_STEP_MKDIR) {
			removal = FM_STEP_RMDIR;
			path = task->steps[index - 1U].source;
		} else {
			continue;
		}

		/* A link whose path could not be kept is not removed. */
		if (path == NULL)
			continue;

		/* What is in a mount stays; the last one seen is the mount itself. */
		if (task->steps[index - 1U].device != device) {
			kept = path;
			continue;
		}

		/* The copying step's source goes after it; the removal knows which step copied it. */
		task->steps[index - 1U].moved = 1;
		step = task_add(task, removal, path, NULL);
		if (step == NULL)
			return ENOMEM;
		step->copied = index;
		step->guarded = guarded;
	}

	/* The mount is told, as an item that did not go. */
	if (kept != NULL) {
		task_fail(task, task->owner, EBUSY, kept);
		task_note_mount(task);
	}

	/* Succeeded: the removals are planned. */
	return 0;
}

/*
 * Plans writing to the disk each folder the copying steps from an index on
 * put something in: the folder the first of them copied into, then each
 * folder made.
 */
static int
task_plan_syncs(
	struct fm_task *task,
	size_t first)
{
	struct fm_step *step;
	char folder[FM_OPS_PATH_MAX];
	size_t index;
	size_t end;
	unsigned kind;

	/* Nothing was copied. */
	end = task->step_count;
	if (end == first)
		return 0;

	/* The folder the item itself was copied into, when it was. */
	task_parent(task->steps[first].target, folder, sizeof(folder));
	step = task_add(task, FM_STEP_SYNC, folder, NULL);
	if (step == NULL)
		return ENOMEM;
	step->copied = first + 1U;

	/* Each folder made, when it was. */
	for (index = first; index < end; index++) {
		kind = task->steps[index].kind;
		if (kind != FM_STEP_MKDIR)
			continue;
		step = task_add(task, FM_STEP_SYNC, task->steps[index].target, NULL);
		if (step == NULL)
			return ENOMEM;
		step->copied = index + 1U;
	}

	/* Succeeded: the folders are planned. */
	return 0;
}

/* Plans the removal of the trash record of an item put back, after all of its other steps. */
static void
task_plan_record(
	struct fm_task *task)
{
	struct fm_step *step;

	/* The step of the source whose record waits. */
	task->owner = task->record_owner;
	step = task_add(task, FM_STEP_UNTRASHINFO, task->record, NULL);
	if (step == NULL)
		task_fail(task, task->owner, ENOMEM, task->record);

	/* The record waits no more. */
	free(task->record);
	task->record = NULL;
}

/* Plans the copy of one item (a folder's contents are walked afterwards); nonzero on failure. */
static int
task_plan_copy(
	struct fm_task *task,
	const char *source,
	const char *target,
	const struct stat *status)
{
	struct fm_step *step;
	struct fm_walk *walk;
	char link[FM_OPS_PATH_MAX];
	ssize_t length;
	size_t mkdir_step;
	int regular;
	int folder;
	int link_kind;
	int error;

	/* A folder: made writable first, then its contents walked, then restored to its mode and times. */
	folder = S_ISDIR(status->st_mode);
	if (folder != 0) {
		step = task_add(task, FM_STEP_MKDIR, source, target);
		if (step == NULL)
			return ENOMEM;
		step->device = status->st_dev;
		step->mode = status->st_mode & 07777;
		step->modified = status->st_mtime;
		step->accessed = status->st_atime;
		step->staged = task->replace_pending;
		mkdir_step = task->step_count;
		error = task_push_walk(task, source, target, 0);
		if (error != 0)
			return error;
		walk = &task->walks[task->walk_count - 1U];
		walk->mode = step->mode;
		walk->modified = step->modified;
		walk->accessed = step->accessed;
		walk->mkdir_step = mkdir_step;
		return 0;
	}

	/* A symbolic link: a link to the same text. */
	link_kind = S_ISLNK(status->st_mode);
	if (link_kind != 0) {
		length = readlink(source, link, sizeof(link) - 1U);
		if (length < 0)
			return errno;
		link[length] = '\0';
		step = task_add(task, FM_STEP_SYMLINK, link, target);
		if (step == NULL)
			return ENOMEM;
		step->device = status->st_dev;
		step->staged = task->replace_pending;
		step->link_source = strdup(source);
		if (step->link_source == NULL)
			return ENOMEM;
		return 0;
	}

	/* Anything but a plain file (a device, a pipe) is not copied. */
	regular = S_ISREG(status->st_mode);
	if (regular == 0)
		return ENOTSUP;

	/* A file: its bytes, mode and times. */
	step = task_add(task, FM_STEP_COPY, source, target);
	if (step == NULL)
		return ENOMEM;
	step->device = status->st_dev;
	step->size = (uint64_t)status->st_size;
	step->mode = status->st_mode & 07777;
	step->modified = status->st_mtime;
	step->accessed = status->st_atime;
	step->staged = task->replace_pending;
	task->bytes_total += step->size;
	if (fm_mounts_is_cloud(source) != 0 && status->st_size > 0 && status->st_blocks == 0)
		task->has_away = 1;

	/* Succeeded: the file's copy is planned. */
	return 0;
}

/* Plans the removal of one item (a folder after its contents, which are walked afterwards); nonzero on failure. */
static int
task_plan_delete(
	struct fm_task *task,
	const char *source,
	const char *target,
	const struct stat *status,
	int guarded)
{
	struct fm_step *step;
	const char *remove_path;
	int folder;
	int error;

	/* A folder: its contents first, walked; the folder when the walk ends. */
	folder = S_ISDIR(status->st_mode);
	if (folder != 0) {
		error = task_push_walk(task, source, target, 1);
		if (error != 0)
			return error;
		task->walks[task->walk_count - 1U].guarded = guarded;
		task->walks[task->walk_count - 1U].device = status->st_dev;
		return 0;
	}

	/* Anything else is unlinked (at its moved-aside path when permanently replacing). */
	remove_path = source;
	if (target != NULL)
		remove_path = target;
	step = task_add(task, FM_STEP_UNLINK, remove_path, NULL);
	if (step == NULL)
		return ENOMEM;
	step->guarded = guarded;

	/* Succeeded: the removal is planned. */
	return 0;
}

/*
 * Plans the move of one item into a trash: the record of where it was,
 * then the item into the trash's files under a free name (a rename, or a
 * copy and a removal across file systems).  The item's path in the trash
 * is written to trashed; nonzero on failure.
 */
static int
task_plan_trash(
	struct fm_task *task,
	const char *trash,
	const char *source,
	const struct stat *status,
	char *trashed,
	size_t size)
{
	struct stat trash_status;
	struct fm_step *step;
	char name[FM_OPS_PATH_MAX];
	char base[TASK_TRASH_BASE + 1U];
	char wanted[FM_OPS_PATH_MAX];
	char record[2 * FM_OPS_PATH_MAX + 32];
	char files[FM_OPS_PATH_MAX + 8];
	unsigned number;
	int same_device;
	int inside;
	int written;
	int taken;
	int error;

	/* A trash inside the item would go into itself (across file systems, copied into it and then removed). */
	inside = task_inside(trash, status);
	if (inside != 0)
		return EINVAL;

	/* A name in the trash nothing has, nor an earlier source of the task takes. */
	written = snprintf(files, sizeof(files), "%s/files", trash);
	if (written < 0 || (size_t)written >= sizeof(files))
		return ENAMETOOLONG;
	task_trash_base(source, base, sizeof(base));
	error = fm_path_copy(wanted, sizeof(wanted), base);
	if (error != 0)
		return error;
	for (number = 2U; ; number++) {
		error = fm_trash_name(trash, wanted, name, sizeof(name));
		if (error != 0)
			return error;
		written = snprintf(trashed, size, "%s/%s", files, name);
		if (written < 0 || (size_t)written >= size || (size_t)written >= FM_OPS_PATH_MAX)
			return ENAMETOOLONG;
		taken = task_taken(task, trashed);
		if (taken == 0)
			break;

		/* The next numbered name to ask for. */
		if (number == 10000U)
			return EEXIST;
		written = snprintf(wanted, sizeof(wanted), "%s.%u", base, number);
		if (written < 0 || (size_t)written >= sizeof(wanted))
			return ENAMETOOLONG;
	}

	/* The record of where the item was. */
	written = snprintf(record, sizeof(record), "%s/info/%s.trashinfo", trash, name);
	if (written < 0 || (size_t)written >= sizeof(record) || (size_t)written >= FM_OPS_PATH_MAX)
		return ENAMETOOLONG;
	step = task_add(task, FM_STEP_TRASHINFO, source, record);
	if (step == NULL)
		return ENOMEM;

	/* Within one file system a rename, across (or from cloud), a copy and removal. */
	same_device = 0;
	error = stat(files, &trash_status);
	if (error == 0 && trash_status.st_dev == status->st_dev)
		same_device = 1;
	if (fm_mounts_is_cloud(source) != 0)
		same_device = 0;
	if (same_device != 0) {
		step = task_add(task, FM_STEP_RENAME, source, trashed);
		if (step == NULL)
			return ENOMEM;
	} else {
		error = task_plan_transfer(task, source, trashed, status);
		if (error != 0)
			return error;
	}

	/* Succeeded: the move into the trash is planned. */
	return 0;
}

/* Puts a folder on the walk stack (opened when it is walked); nonzero when memory runs out. */
static int
task_push_walk(
	struct fm_task *task,
	const char *source,
	const char *target,
	int post_order)
{
	struct fm_walk *grown;
	struct fm_walk *walk;
	size_t capacity;

	/* Room for one more folder. */
	if (task->walk_count == task->walk_capacity) {
		capacity = task->walk_capacity + TASK_WALK_GROWTH;
		grown = realloc(task->walks, capacity * sizeof(task->walks[0]));
		if (grown == NULL)
			return ENOMEM;
		task->walks = grown;
		task->walk_capacity = capacity;
	}

	/* The folder, its paths copied, owned by the source being planned. */
	walk = &task->walks[task->walk_count];
	memset(walk, 0, sizeof(*walk));
	walk->post_order = post_order;
	walk->owner = task->owner;
	walk->source = strdup(source);
	if (walk->source == NULL)
		return ENOMEM;
	if (target != NULL) {
		walk->target = strdup(target);
		if (walk->target == NULL) {
			free(walk->source);
			return ENOMEM;
		}
	}

	/* Succeeded: it is walked next. */
	task->walk_count++;
	return 0;
}

/* Adds a step after the others; NULL when memory runs out. */
static struct fm_step *
task_add(
	struct fm_task *task,
	unsigned kind,
	const char *source,
	const char *target)
{
	struct fm_step *grown;
	struct fm_step *step;
	size_t capacity;

	/* Room for one more step. */
	if (task->step_count == task->step_capacity) {
		capacity = task->step_capacity + TASK_GROWTH;
		grown = realloc(task->steps, capacity * sizeof(task->steps[0]));
		if (grown == NULL)
			return NULL;
		task->steps = grown;
		task->step_capacity = capacity;
	}

	/* The step, its paths copied, owned by the source being planned. */
	step = &task->steps[task->step_count];
	memset(step, 0, sizeof(*step));
	step->kind = kind;
	step->owner = task->owner;
	step->source = strdup(source);
	if (step->source == NULL)
		return NULL;
	if (target != NULL) {
		step->target = strdup(target);
		if (step->target == NULL) {
			free(step->source);
			return NULL;
		}
	}

	/* Every step but the making and removing of folders and records counts as one item. */
	if (kind != FM_STEP_MKDIR &&
	    kind != FM_STEP_FOLDER_DONE &&
	    kind != FM_STEP_RMDIR &&
	    kind != FM_STEP_RMDIR_EMPTY &&
	    kind != FM_STEP_TRASHINFO &&
	    kind != FM_STEP_UNTRASHINFO &&
	    kind != FM_STEP_SYNC)
		task->files_total++;

	/* Succeeded: the step is planned. */
	task->step_count++;
	return step;
}

/* Carries out steps until they are all done (0) or the deadline passes (1). */
static int
task_run(
	struct fm_task *task,
	uint64_t deadline)
{
	struct fm_step *step;
	uint64_t now;
	int more;

	/* Each step in order. */
	while (task->step_index < task->step_count) {
		step = &task->steps[task->step_index];

		/* A cancelled task ends at the first step that does not delete the old item. */
		if (task->clearing != 0 && task_aside_step(task, step) == 0)
			return 0;

		/* A step not finished in this slice goes on in the next. */
		more = task_run_step(task, step, deadline);
		if (more != 0)
			return 1;
		task->step_index++;

		/* The time is up: the rest in the next slice, except a trash record right after its item. */
		now = fm_ops_clock();
		if (now >= deadline) {
			if (task->step_index < task->step_count &&
			    task->steps[task->step_index].kind == FM_STEP_UNTRASHINFO)
				continue;
			return task->step_index < task->step_count;
		}
	}

	/* Every step is done. */
	return 0;
}

/*
 * Tells whether a step deletes an old item a permanent replacement moved
 * aside, or puts the new item's name on the disk before that.  These steps
 * come only after the renames, and are skipped when one of those failed.
 */
static int
task_aside_step(
	const struct fm_task *task,
	const struct fm_step *step)
{
	const char *backup;
	size_t length;
	int differs;

	/* Only a source that moved an old item aside has them. */
	if (step->owner >= task->source_count || task->backups == NULL || task->backups[step->owner] == NULL)
		return 0;
	if (step->kind == FM_STEP_SYNC)
		return step->guarded;
	if (step->kind != FM_STEP_UNLINK && step->kind != FM_STEP_RMDIR)
		return 0;

	/* A removal of the item aside or of something in it. */
	backup = task->backups[step->owner];
	length = strlen(backup);
	differs = strncmp(step->source, backup, length);
	return differs == 0 && (step->source[length] == '\0' || step->source[length] == '/');
}

/* Carries out one step; returns 1 when a copy goes on in the next slice. */
static int
task_run_step(
	struct fm_task *task,
	struct fm_step *step,
	uint64_t deadline)
{
	const char *failed_path;
	int copying;
	int status;
	int error;

	/* A source blocked by a folder or record that could not be made has nothing more done. */
	if (step->owner < task->source_count && (task->failed[step->owner] & TASK_BLOCKED) != 0)
		return 0;

	/* A guarded swap or cleanup step does not run if its source failed earlier. */
	if (step->guarded != 0 &&
	    step->owner < task->source_count &&
	    (task->failed[step->owner] & (1 | TASK_BLOCKED)) != 0)
		return 0;

	/* A folder a move copied into goes to the disk. */
	if (step->kind == FM_STEP_SYNC) {
		task_sync_folder(task, step);
		return 0;
	}

	/* Applies mode, timestamps, and extended attributes to a copied folder after its children finish. */
	if (step->kind == FM_STEP_FOLDER_DONE) {
		task_finish_folder(task, step);
		return 0;
	}

	/* A moved item's removal takes only what was copied whole and has not changed since. */
	if (step->copied != 0U) {
		task_remove_moved(task, step);
		return 0;
	}

	/*
	 * A source that failed keeps what it has: a replacing source must not
	 * move once the item in its way could not be moved away, and the trash's
	 * record of an item that was not put back whole stays.
	 */
	if ((step->kind == FM_STEP_RENAME || step->kind == FM_STEP_UNTRASHINFO) &&
	    (task->failed[step->owner] & (1 | TASK_BLOCKED)) != 0)
		return 0;

	/* No record is written for a failed item that will not reach a trash; what is copied there needs one. */
	if (step->kind == FM_STEP_TRASHINFO && (task->failed[step->owner] & (1 | TASK_BLOCKED)) != 0) {
		copying = task_copy_follows(task, step);
		if (copying == 0)
			return 0;
	}

	/* Each kind of step. */
	status = 0;
	switch (step->kind) {
	case FM_STEP_MKDIR:
		status = mkdir(step->target, step->mode | 0700);
		break;
	case FM_STEP_COPY:
		return task_copy_chunk(task, step, deadline);
	case FM_STEP_SYMLINK:
		status = symlink(step->source, step->target);
		break;
	case FM_STEP_RENAME:
		/* The item goes to a path nothing is at; what is there is never replaced. */
		status = fm_ops_rename_new(step->source, step->target);
		if (status != 0) {
			errno = status;
			status = -1;
		}

		/* The item is renamed. */
		break;
	case FM_STEP_UNLINK:
		status = unlink(step->source);
		break;
	case FM_STEP_RMDIR:
		status = rmdir(step->source);
		break;
	case FM_STEP_TRASHINFO:
		status = fm_trash_info_write(step->target, step->source, time(NULL));
		if (status != 0) {
			errno = status;
			status = -1;
		}

		/* The record is written. */
		break;
	case FM_STEP_UNTRASHINFO:
		status = unlink(step->source);
		break;
	case FM_STEP_RMDIR_EMPTY:
		/* Removes the folder when empty (ignoring non-empty/missing) and drops any matching trash record. */
		task_rmdir_empty(step->source);
		return 0;
	default:
		break;
	}

	/* A failed step is counted against its source. */
	if (status != 0) {
		error = errno;

		/* An item that did not move into a trash leaves no record there. */
		if (step->kind == FM_STEP_RENAME)
			task_drop_record(task, step);

		/* The failure, about where the item was going when it was going somewhere, or what stays of a move. */
		failed_path = step->source;
		if (step->link_source != NULL)
			failed_path = step->link_source;
		if (step->target != NULL && step->moved == 0)
			failed_path = step->target;
		task_fail(task, step->owner, error, failed_path);

		/* A folder another made, or no record in a trash: nothing more of this source is done. */
		if (step->kind == FM_STEP_TRASHINFO || (step->kind == FM_STEP_MKDIR && error == EEXIST))
			task->failed[step->owner] |= TASK_BLOCKED;
		return 0;
	}

	/* The step succeeded; a removal of what it copied may follow. */
	step->done = 1;

	/* Succeeded: one more item is done (folders and records are not counted). */
	if (step->kind != FM_STEP_MKDIR &&
	    step->kind != FM_STEP_FOLDER_DONE &&
	    step->kind != FM_STEP_RMDIR &&
	    step->kind != FM_STEP_TRASHINFO &&
	    step->kind != FM_STEP_UNTRASHINFO)
		task->files_done++;
	return 0;
}

/* Applies a source folder's mode, timestamps, and extended attributes to a newly created folder. */
static void
task_finish_folder(
	const struct fm_task *task,
	const struct fm_step *step)
{
	struct timespec times[2];
	int in;
	int out;
	int status;

	/* Skips folders this task did not create (for instance existing folders during merge or mkdir failures). */
	if (step->mkdir_step != 0U && task->steps[step->mkdir_step - 1U].done == 0)
		return;

	/* Opens the created folder without following symbolic links. */
	out = open(step->target, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
	if (out < 0)
		return;

	/* Copies extended attributes from the source folder when it can be opened. */
	in = open(step->source, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
	if (in >= 0) {
		task_copy_xattrs(in, out);
		(void)close(in);
	}

	/* Restores access and modification times, then mode (after attributes/times in case mode drops write permission). */
	times[0].tv_sec = step->accessed;
	times[0].tv_nsec = 0;
	times[1].tv_sec = step->modified;
	times[1].tv_nsec = 0;
	status = futimens(out, times);
	(void)status;
	status = fchmod(out, step->mode);
	(void)status;
	(void)close(out);
}

/* Removes an empty folder created during a move without failing if non-empty, and cleans up any trash record. */
static void
task_rmdir_empty(
	const char *path)
{
	char trash[FM_OPS_PATH_MAX];
	char record[2 * FM_OPS_PATH_MAX + 32];
	int status;

	/* Leaves a non-empty or already-removed folder alone without reporting an error. */
	status = rmdir(path);
	if (status != 0)
		return;

	/* If this was a top-level folder inside a Trash, removes its .trashinfo file too. */
	if (fm_trash_of(path, trash, sizeof(trash)) == 0 &&
	    task_trash_record(trash, task_base(path), record, sizeof(record)) == 0)
		(void)unlink(record);
}

/* Tells whether the step after this one copies something of the same source. */
static int
task_copy_follows(
	const struct fm_task *task,
	const struct fm_step *step)
{
	const struct fm_step *next;

	/* Only a step with one after it. */
	next = step + 1;
	if (next >= task->steps + task->step_count || next->owner != step->owner)
		return 0;

	/* A folder made, a file or a link copied. */
	if (next->kind == FM_STEP_MKDIR ||
	    next->kind == FM_STEP_COPY ||
	    next->kind == FM_STEP_SYMLINK)
		return 1;

	/* Anything else moves or removes. */
	return 0;
}

/*
 * Writes a folder a move copied into to the disk.  A folder that cannot be
 * written blocks the source: none of it is removed.  A file system with no
 * sync of folders has nothing to write here.
 */
static void
task_sync_folder(
	struct fm_task *task,
	const struct fm_step *step)
{
	const struct fm_step *copy;
	const char *kept;
	int descriptor;
	int status;
	int error;

	/* Nothing was put there. */
	copy = &task->steps[step->copied - 1U];
	if (copy->done == 0)
		return;

	/* The folder's new names on the disk. */
	error = 0;
	descriptor = open(step->source, O_RDONLY | O_DIRECTORY);
	if (descriptor < 0) {
		error = errno;
	} else {
		status = fsync(descriptor);
		if (status != 0 && errno != EINVAL && errno != EOPNOTSUPP)
			error = errno;
		(void)close(descriptor);
	}

	/* The names are on the disk. */
	if (error == 0)
		return;

	/* The source stays whole; what stays is named. */
	kept = copy->source;
	if (copy->link_source != NULL)
		kept = copy->link_source;
	task_fail(task, step->owner, error, kept);
	task->failed[step->owner] = TASK_BLOCKED;
}

/*
 * Removes what a move copied, only when its copy succeeded and it is as it
 * was when the copy began.  A change between this look and the removal is
 * the one thing not seen.  A folder is removed only when empty: what could
 * not be copied, or came after, keeps it.
 */
static void
task_remove_moved(
	struct fm_task *task,
	struct fm_step *step)
{
	const struct fm_step *copy;
	struct stat status;
	int unchanged;
	int error;

	/* What was not copied whole stays where it is (its copy's failure is counted). */
	copy = &task->steps[step->copied - 1U];
	if (copy->done == 0)
		return;

	/* A folder, once empty. */
	if (step->kind == FM_STEP_RMDIR) {
		error = rmdir(step->source);
		if (error == 0) {
			step->done = 1;
			return;
		}
		error = errno;

		/* Left holding what failed (busy with a mount in it), or else what came after the copy. */
		if ((error == ENOTEMPTY || error == EEXIST || error == EBUSY) && task->failed[step->owner] != 0)
			return;
		task_fail(task, step->owner, error, step->source);
		return;
	}

	/* A file or link already gone needs no removal. */
	error = lstat(step->source, &status);
	if (error != 0) {
		if (errno != ENOENT)
			task_fail(task, step->owner, errno, step->source);
		return;
	}

	/* One that changed since its copy began stays. */
	unchanged = task_unchanged(copy, step->source, &status);
	if (unchanged == 0) {
		task_fail_changed(task, step->owner, step->source);
		return;
	}

	/* The removal of what is now in the destination. */
	error = unlink(step->source);
	if (error != 0) {
		size_t path_len;
		int is_link;

		error = errno;
		path_len = strlen(step->source);
		is_link = 0;
		if (path_len >= 5U &&
		    step->source[path_len - 5U] != '/' &&
		    step->source[path_len - 4U] == '.' &&
		    (step->source[path_len - 3U] == 'u' || step->source[path_len - 3U] == 'U') &&
		    (step->source[path_len - 2U] == 'r' || step->source[path_len - 2U] == 'R') &&
		    (step->source[path_len - 1U] == 'l' || step->source[path_len - 1U] == 'L'))
			is_link = 1;
		if (error == EPERM && task->kind == FM_TASK_MOVE &&
		    (is_link != 0 || fm_mounts_is_cloud(step->source) != 0)) {
			/* Remove only the newly written copy after source removal was refused with EPERM. */
			if (copy->target != NULL)
				(void)unlink(copy->target);
			task->error_cloud_link = 1;
			if (task->sources != NULL &&
			    step->owner < task->source_count &&
			    task->sources[step->owner] != NULL &&
			    strcmp(task->sources[step->owner], step->source) == 0 &&
			    task->results != NULL) {
				free(task->results[step->owner]);
				task->results[step->owner] = NULL;
			}
		}
		task_fail(task, step->owner, error, step->source);
		return;
	}

	/* One more item is done. */
	step->done = 1;
	task->files_done++;
}

/* Tells whether a moved file or link is as it was when its copy was made. */
static int
task_unchanged(
	const struct fm_step *copy,
	const char *path,
	const struct stat *status)
{
	char link[FM_OPS_PATH_MAX];
	ssize_t length;
	int regular;
	int link_kind;
	int differs;

	/* A link: the same text as the one made. */
	if (copy->kind == FM_STEP_SYMLINK) {
		link_kind = S_ISLNK(status->st_mode);
		if (link_kind == 0)
			return 0;
		length = readlink(path, link, sizeof(link) - 1U);
		if (length < 0)
			return 0;
		link[length] = '\0';
		differs = strcmp(link, copy->source);
		if (differs != 0)
			return 0;
		return 1;
	}

	/* A file: the same one, as long and unwritten since. */
	regular = S_ISREG(status->st_mode);
	if (regular == 0)
		return 0;
	if (status->st_dev != copy->device || status->st_ino != copy->inode)
		return 0;
	if ((uint64_t)status->st_size != copy->started_size)
		return 0;
	if (status->st_mtim.tv_sec != copy->started_time.tv_sec ||
	    status->st_mtim.tv_nsec != copy->started_time.tv_nsec)
		return 0;

	/* It is the same. */
	return 1;
}

/* Records that a source stays because it changed while it was being moved. */
static void
task_fail_changed(
	struct fm_task *task,
	size_t owner,
	const char *path)
{
	int first;

	/* Whether this is the failure that is told. */
	first = 0;
	if (task->error == 0)
		first = 1;

	/* Counted like any failure. */
	task_fail(task, owner, EBUSY, path);
	if (first != 0)
		task->error_changed = 1;
}

/*
 * Removes the trash record written just before a rename into that trash
 * failed (the record is the step before, about the same item).
 */
static void
task_drop_record(
	const struct fm_task *task,
	const struct fm_step *step)
{
	const struct fm_step *record;
	int differs;

	/* Only a step with one before it. */
	if (step == task->steps)
		return;

	/* The record of the same item for the same source. */
	record = step - 1;
	if (record->kind != FM_STEP_TRASHINFO || record->owner != step->owner)
		return;
	differs = strcmp(record->source, step->source);
	if (differs != 0)
		return;

	/* The record goes; the item is where it was. */
	(void)unlink(record->target);
}

/* Copies a file a chunk at a time until it is done (0) or the deadline passes (1). */
static int
task_copy_chunk(
	struct fm_task *task,
	struct fm_step *step,
	uint64_t deadline)
{
	struct timespec times[2];
	struct stat started;
	struct stat made;
	const char *kept;
	uint64_t now;
	char *buffer;
	ssize_t got;
	ssize_t put;
	size_t done;
	int status;

	/* The files, opened when the copy starts (the target must not exist). */
	if (task->copy_in < 0) {
		task->copy_in = open(step->source, O_RDONLY);
		if (task->copy_in < 0) {
			task_fail(task, step->owner, errno, step->source);
			return 0;
		}

		/* The file as the copy starts, to tell later whether it changed. */
		status = fstat(task->copy_in, &started);
		if (status != 0) {
			task_fail(task, step->owner, errno, step->source);
			close(task->copy_in);
			task->copy_in = -1;
			return 0;
		}

		/* Which file, how long, and when it last changed. */
		step->device = started.st_dev;
		step->inode = started.st_ino;
		step->started_size = (uint64_t)started.st_size;
		step->started_time = started.st_mtim;
		if (fm_mounts_is_cloud(step->source) != 0 && started.st_size > 0 && started.st_blocks == 0)
			task->cloud_fetching = 1;
		else
			task->cloud_fetching = 0;

		/* The target, which must not exist yet. */
		task->copy_out = open(step->target, O_WRONLY | O_CREAT | O_EXCL, 0600);
		if (task->copy_out < 0) {
			task_fail(task, step->owner, errno, step->target);
			close(task->copy_in);
			task->copy_in = -1;
			return 0;
		}

		/* Which file was made: only that one is removed if the copy is not kept. */
		task->made_device = 0;
		task->made_inode = 0;
		status = fstat(task->copy_out, &made);
		if (status != 0) {
			task_fail(task, step->owner, errno, step->target);
			task_copy_close(task, 0);
			return 0;
		}

		/* Kept until the copy ends. */
		task->made_device = made.st_dev;
		task->made_inode = made.st_ino;

		/* Nothing is copied yet. */
		task->copy_done = 0;
	}

	/* What a failure on the copy's side names: for a move, what stays. */
	kept = step->target;
	if (step->moved != 0)
		kept = step->source;

	/* A copy written whole, waiting only for its sync, goes on there. */
	if (task->copy_settling != 0)
		return task_copy_settle(task, step, kept);

	/* A buffer for the chunks. */
	buffer = malloc(FM_TASK_CHUNK);
	if (buffer == NULL) {
		task_fail(task, step->owner, ENOMEM, kept);
		task_copy_close(task, 0);
		return 0;
	}

	/* Chunks until the end of the file or of the slice. */
	for (;;) {
		got = read(task->copy_in, buffer, FM_TASK_CHUNK);
		if (got < 0) {
			task_fail(task, step->owner, errno, step->source);
			free(buffer);
			task_copy_close(task, 0);
			return 0;
		}

		/* The end of the file ends the copy. */
		if (got == 0)
			break;

		/* The chunk written in full. */
		done = 0;
		while (done < (size_t)got) {
			put = write(task->copy_out, buffer + done, (size_t)got - done);
			if (put <= 0) {
				task_fail(task, step->owner, errno, kept);
				free(buffer);
				task_copy_close(task, 0);
				return 0;
			}

			/* On to the rest of the chunk. */
			done += (size_t)put;
		}

		/* The chunk counts. */
		task->copy_done += (uint64_t)got;
		task->bytes_done += (uint64_t)got;

		/* A move's or a replacement's copy goes to the disk as it grows, not all at its end. */
		if ((step->moved != 0 || step->staged != 0) && task->copy_done / TASK_SYNC_BYTES != (task->copy_done - (uint64_t)got) / TASK_SYNC_BYTES) {
			status = fdatasync(task->copy_out);
			if (status != 0) {
				task_fail(task, step->owner, errno, kept);
				free(buffer);
				task_copy_close(task, 0);
				return 0;
			}
		}

		/* The slice is up: the rest of the file in the next. */
		now = fm_ops_clock();
		if (now >= deadline) {
			free(buffer);
			return 1;
		}
	}

	/* The buffer is not needed any more. */
	free(buffer);

	/* The copy gets the source's mode, times and extended attributes. */
	status = fchmod(task->copy_out, step->mode);
	(void)status;
	task_copy_xattrs(task->copy_in, task->copy_out);
	times[0].tv_sec = step->accessed;
	times[0].tv_nsec = 0;
	times[1].tv_sec = step->modified;
	times[1].tv_nsec = 0;
	status = futimens(task->copy_out, times);
	(void)status;

	/* A moved file that was shorter or longer than as its copy started changed under it. */
	if (step->moved != 0 && task->copy_done != step->started_size) {
		task_fail_changed(task, step->owner, step->source);
		task_copy_close(task, 0);
		return 0;
	}

	/* The copy is written: what is left is to put it on the disk and close it. */
	return task_copy_settle(task, step, kept);
}

/*
 * Syncs a copy written whole and closes it (0, the step done or failed), or
 * gives the slice back to sync it again (1).
 */
static int
task_copy_settle(
	struct fm_task *task,
	struct fm_step *step,
	const char *kept)
{
	uint64_t before;
	uint64_t after;
	int status;

	/* A move's copy is on the disk before its source can go, a replacement's before the old item can. */
	if (step->moved != 0 || step->staged != 0) {
		before = fm_ops_clock();
		status = fsync(task->copy_out);
		if (status != 0) {
			task_fail(task, step->owner, errno, kept);
			task_copy_close(task, 0);
			return 0;
		}

		/*
		 * A file system that sends to a server may answer 0 while bytes
		 * are still on their way; an answer that came soon says that they
		 * arrived.
		 */
		after = fm_ops_clock();
		if (after - before >= TASK_SYNC_SLOW_MS) {
			task->copy_settling = 1;
			return 1;
		}
	}

	/* The close reports a write the file system could not keep. */
	status = close(task->copy_out);
	task->copy_out = -1;
	if (status != 0) {
		task_fail(task, step->owner, errno, kept);
		task_copy_close(task, 0);
		return 0;
	}

	/* Succeeded: the file is copied and closed. */
	task_copy_close(task, 1);
	step->done = 1;
	task->files_done++;
	return 0;
}

/* Copies the extended attributes of one open file to another (those that cannot be set are left out). */
static void
task_copy_xattrs(
	int in,
	int out)
{
	char *names;
	char *value;
	ssize_t length;
	ssize_t size;
	size_t at;
	int status;

	/* The names of the source's attributes. */
	names = malloc(TASK_XATTR_NAMES);
	if (names == NULL)
		return;
	length = flistxattr(in, names, TASK_XATTR_NAMES);
	if (length <= 0) {
		free(names);
		return;
	}

	/* A buffer for one value at a time. */
	value = malloc(TASK_XATTR_VALUE);
	if (value == NULL) {
		free(names);
		return;
	}

	/* Each name (they are NUL-separated) and its value. */
	for (at = 0; at < (size_t)length; at += strlen(names + at) + 1U) {
		size = fgetxattr(in, names + at, value, TASK_XATTR_VALUE);
		if (size < 0)
			continue;
		status = fsetxattr(out, names + at, value, (size_t)size, 0);
		(void)status;
	}

	/* The buffers go. */
	free(value);
	free(names);
}

/* Closes the files of a copy; a copy not kept (failed or cancelled) is removed. */
static void
task_copy_close(
	struct fm_task *task,
	int keep)
{
	struct fm_step *step;
	struct stat status;
	int error;

	task->cloud_fetching = 0;
	task->copy_settling = 0;

	/* No copy is open. */
	if (task->copy_in < 0)
		return;

	/* Both files closed. */
	close(task->copy_in);
	task->copy_in = -1;
	if (task->copy_out >= 0)
		close(task->copy_out);
	task->copy_out = -1;

	/* A copy kept, or no step of a copy, leaves the target as it is. */
	if (keep != 0 || task->step_index >= task->step_count)
		return;
	step = &task->steps[task->step_index];
	if (step->kind != FM_STEP_COPY || step->target == NULL)
		return;

	/* A half copy is not left behind; another program's file of its name stays. */
	error = lstat(step->target, &status);
	if (error == 0 && status.st_dev == task->made_device && status.st_ino == task->made_inode)
		(void)unlink(step->target);
}

/* Records a failure of a source: the first one's reason and path are kept for the message. */
static void
task_fail(
	struct fm_task *task,
	size_t owner,
	int error,
	const char *path)
{
	size_t length;

	/* The source failed (a block stays). */
	if (owner < task->source_count && (task->failed[owner] & (1 | TASK_BLOCKED)) == 0)
		task->failed[owner] |= 1;
	task->error_count++;

	/* The first failure is the one told. */
	if (task->error != 0)
		return;
	task->error = error;
	if (task->error == 0)
		task->error = EIO;

	/* Copies the path for display, never splitting a UTF-8 sequence at the buffer limit. */
	length = strlen(path);
	if (length >= sizeof(task->error_path)) {
		length = sizeof(task->error_path) - 1U;
		while (length > 0U && ((unsigned char)path[length] & 0xc0U) == 0x80U)
			length--;
	}
	memcpy(task->error_path, path, length);
	task->error_path[length] = '\0';
}

/* Records a cleanup failure when deleting a permanently replaced item without blocking the swap. */
static void
task_fail_cleanup(
	struct fm_task *task,
	size_t owner,
	int error,
	const char *path)
{
	size_t length;

	/* Marks cleanup failure separately from staging or swap failures. */
	if (owner < task->source_count)
		task->failed[owner] |= TASK_CLEANUP_FAILED;
	task->error_count++;

	/* Keeps the first failure's reason and path. */
	if (task->error != 0)
		return;
	task->error = error;
	if (task->error == 0)
		task->error = EIO;

	/* Copies the path for display without splitting a UTF-8 sequence. */
	length = strlen(path);
	if (length >= sizeof(task->error_path)) {
		length = sizeof(task->error_path) - 1U;
		while (length > 0U && ((unsigned char)path[length] & 0xc0U) == 0x80U)
			length--;
	}
	memcpy(task->error_path, path, length);
	task->error_path[length] = '\0';
}

/* Marks the failure just recorded as a mount left where it is. */
static void
task_note_mount(
	struct fm_task *task)
{
	/* The first failure is the one told. */
	if (task->error_count == 1U)
		task->error_mount = 1;
	task->mount_count++;
}

/* Joins a folder and a name into an allocated path. */
static char *
task_join(
	const char *folder,
	const char *name)
{
	size_t length;
	char *path;
	int root;

	/* The folder, a slash (unless the folder is the root) and the name. */
	length = strlen(folder) + strlen(name) + 2U;
	path = malloc(length);
	if (path == NULL)
		return NULL;
	root = strcmp(folder, "/");
	if (root == 0)
		snprintf(path, length, "/%s", name);
	else
		snprintf(path, length, "%s/%s", folder, name);

	/* Reports the joined path. */
	return path;
}

/* Returns the last part of a path. */
static const char *
task_base(
	const char *path)
{
	const char *slash;

	/* After the last slash. */
	slash = strrchr(path, '/');
	if (slash == NULL)
		return path;

	/* Reports the part after it. */
	return slash + 1;
}

/* Tells whether a path ends in no item's name: in a slash, or in "." or "..". */
static int
task_nameless(
	const char *path)
{
	const char *name;
	int match;

	/* Nothing after the last slash. */
	name = task_base(path);
	if (name[0] == '\0')
		return 1;

	/* The folder itself. */
	match = strcmp(name, ".");
	if (match == 0)
		return 1;

	/* The folder above. */
	match = strcmp(name, "..");
	if (match == 0)
		return 1;

	/* The path ends in a name. */
	return 0;
}

/* Writes the folder a path is in ("/" for the root's items); returns ENAMETOOLONG if truncated. */
static int
task_parent(
	const char *path,
	char *parent,
	size_t size)
{
	int error;

	/* Delegates to the shared parent helper. */
	error = fm_path_parent(path, parent, size);
	if (error != 0)
		return error;

	/* Succeeded: parent directory written. */
	return 0;
}

/* Gives the file system of the folder an item is in: an item on another one is a mount.  Returns 0 or an errno value. */
static int
task_parent_device(
	const char *path,
	dev_t *device)
{
	struct stat status;
	char parent[FM_OPS_PATH_MAX];
	int error;

	/* No file system until the folder is found. */
	*device = 0;

	/* The folder the item is in, through a link too. */
	error = task_parent(path, parent, sizeof(parent));
	if (error != 0)
		return error;
	error = stat(parent, &status);
	if (error != 0)
		return errno;

	/* Succeeded: its file system. */
	*device = status.st_dev;
	return 0;
}

/* Tells whether two paths lead to one folder (through links too); 0 also when one leads nowhere. */
static int
task_same_folder(
	const char *left,
	const char *right)
{
	struct stat left_status;
	struct stat right_status;
	int error;

	/* What each leads to. */
	error = stat(left, &left_status);
	if (error != 0)
		return 0;
	error = stat(right, &right_status);
	if (error != 0)
		return 0;

	/* Two folders are one when their device and number are. */
	if (left_status.st_dev != right_status.st_dev)
		return 0;
	if (left_status.st_ino != right_status.st_ino)
		return 0;

	/* The same folder. */
	return 1;
}

/* Tells whether an item is in a trash of this computer, at any depth (never in a cloud service's folders). */
static int
task_in_trash(
	const char *path)
{
	char current[FM_OPS_PATH_MAX];
	char trash[FM_OPS_PATH_MAX];
	char *slash;
	int error;

	/* The service has a trash of its own. */
	error = fm_path_copy(current, sizeof(current), path);
	if (error != 0 || fm_mounts_is_cloud(path) != 0)
		return 0;

	/* The item, then each folder above it. */
	do {
		error = fm_trash_of(current, trash, sizeof(trash));
		if (error == 0)
			return 1;
		slash = strrchr(current, '/');
		if (slash != NULL)
			*slash = '\0';
	} while (slash != NULL);

	/* No trash holds it. */
	return 0;
}

/*
 * Tells whether a folder is an item or inside it, going up from the folder
 * to the root through the file system, so that a link or another spelling
 * of the path hides nothing.  1 also when that cannot be told.
 */
static int
task_inside(
	const char *folder,
	const struct stat *item)
{
	struct stat status;
	struct stat below;
	char path[2 * FM_OPS_PATH_MAX + 32];
	size_t length;
	int directory;
	int written;
	int error;

	/* Only a folder holds anything. */
	directory = S_ISDIR(item->st_mode);
	if (directory == 0)
		return 0;

	/* The folder itself, then each one above it. */
	written = snprintf(path, sizeof(path), "%s", folder);
	if (written < 0 || (size_t)written >= sizeof(path))
		return 1;
	length = (size_t)written;
	memset(&below, 0, sizeof(below));
	for (;;) {
		error = stat(path, &status);
		if (error != 0)
			return 1;
		if (status.st_dev == item->st_dev && status.st_ino == item->st_ino)
			return 1;

		/* The root is its own parent: the item was not on the way. */
		if (status.st_dev == below.st_dev && status.st_ino == below.st_ino)
			return 0;
		below = status;

		/* One folder up. */
		if (length + 4U > sizeof(path))
			return 1;
		memcpy(path + length, "/..", 4U);
		length += 3U;
	}
}

/*
 * Tells whether an item in the way of a source is a source of the task
 * itself, or holds one: it would go with the item.
 */
static int
task_holds_source(
	const struct fm_task *task,
	const char *target,
	const struct stat *item)
{
	struct stat status;
	char parent[FM_OPS_PATH_MAX];
	char checked[FM_OPS_PATH_MAX];
	size_t index;
	int directory;
	int differs;
	int inside;
	int error;

	/* A source of the same name that is the item itself. */
	for (index = 0; index < task->source_count; index++) {
		differs = strcmp(task_base(task->sources[index]), task_base(target));
		if (differs != 0)
			continue;
		error = lstat(task->sources[index], &status);
		if (error != 0)
			continue;
		if (status.st_dev == item->st_dev && status.st_ino == item->st_ino)
			return 1;
	}

	/* Only a folder holds anything. */
	directory = S_ISDIR(item->st_mode);
	if (directory == 0)
		return 0;

	/* The folder each source is in (one folder's sources once). */
	checked[0] = '\0';
	for (index = 0; index < task->source_count; index++) {
		task_parent(task->sources[index], parent, sizeof(parent));
		differs = strcmp(parent, checked);
		if (differs == 0)
			continue;
		inside = task_inside(parent, item);
		if (inside != 0)
			return 1;
		memcpy(checked, parent, sizeof(checked));
	}

	/* None is inside. */
	return 0;
}

/*
 * Finds a free path as fm_unique_name does; for a task being planned, a path
 * an earlier source of it takes is not free either.
 */
static int
task_unique_name(
	const struct fm_task *task,
	const char *folder,
	const char *name,
	const char *suffix,
	char *path,
	size_t size)
{
	struct stat status;
	const char *dot;
	char base[FM_OPS_PATH_MAX];
	char extension[FM_OPS_PATH_MAX];
	size_t length;
	int written;
	int taken;
	int folder_name;
	int planned;
	unsigned number;

	/* A folder's name is not split (its dots are part of it). */
	written = snprintf(path, size, "%s/%s", folder, name);
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;
	folder_name = 0;
	planned = 0;
	taken = lstat(path, &status);
	if (taken == 0)
		folder_name = S_ISDIR(status.st_mode);
	else if (task != NULL)
		planned = task_taken(task, path);

	/* A name only the task takes is split as the source being planned is. */
	if (planned != 0) {
		taken = lstat(task->sources[task->owner], &status);
		if (taken == 0)
			folder_name = S_ISDIR(status.st_mode);
	}

	/* The name's stem and extension (a leading dot is not an extension). */
	dot = strrchr(name, '.');
	if (dot == NULL || dot == name || folder_name != 0)
		dot = name + strlen(name);
	length = (size_t)(dot - name);
	if (length >= sizeof(base))
		return ENAMETOOLONG;
	memcpy(base, name, length);
	base[length] = '\0';
	if (fm_path_copy(extension, sizeof(extension), dot) != 0)
		return ENAMETOOLONG;
	if (suffix == NULL)
		suffix = "";

	/* The name with its suffix, then with 2, 3, ... until one is free. */
	for (number = 1; number < 10000U; number++) {
		if (number == 1U)
			written = snprintf(path, size, "%s/%s%s%s", folder, base, suffix, extension);
		else
			written = snprintf(path, size, "%s/%s%s %u%s", folder, base, suffix, number, extension);
		if (written < 0 || (size_t)written >= size || (size_t)written >= FM_OPS_PATH_MAX)
			return ENAMETOOLONG;
		if (strlen(task_base(path)) >= 256U)
			return ENAMETOOLONG;

		/* A path something is at is not free. */
		taken = lstat(path, &status);
		if (taken == 0)
			continue;

		/* Nor one an earlier source of the task takes. */
		planned = 0;
		if (task != NULL)
			planned = task_taken(task, path);
		if (planned == 0)
			return 0;
	}

	/* Ten thousand copies of one name: give up. */
	return EEXIST;
}

/* Tells whether the sources come from more than one folder. */
static int
task_mixed(
	const struct fm_task *task)
{
	char first[FM_OPS_PATH_MAX];
	char parent[FM_OPS_PATH_MAX];
	size_t index;
	int differs;

	/* No sources, one folder. */
	if (task->source_count == 0U)
		return 0;

	/* Each source's folder against the first's. */
	task_parent(task->sources[0], first, sizeof(first));
	for (index = 1U; index < task->source_count; index++) {
		task_parent(task->sources[index], parent, sizeof(parent));
		differs = strcmp(parent, first);
		if (differs != 0)
			return 1;
	}

	/* All from one. */
	return 0;
}

/*
 * Gives an item's name as a trash keeps it: whole, or cut to fit with no
 * UTF-8 character left in part.  The whole name stays in the record.
 */
static void
task_trash_base(
	const char *path,
	char *base,
	size_t size)
{
	const char *name;
	size_t length;

	/* As much of the name as fits. */
	name = task_base(path);
	length = strlen(name);
	if (length >= size) {
		length = size - 1U;

		/* Back to the start of the character the cut fell in. */
		while (length > 0U && ((unsigned char)name[length] & 0xc0U) == 0x80U)
			length--;
	}

	/* The name, cut there. */
	memcpy(base, name, length);
	base[length] = '\0';
}

/* Formats the .trashinfo record path for a named item in a trash directory. */
static int
task_trash_record(
	const char *trash,
	const char *name,
	char *path,
	size_t size)
{
	int written;

	/* Formats the record path and refuses truncation. */
	written = snprintf(path, size, "%s/info/%s.trashinfo", trash, name);
	if (written < 0 || (size_t)written >= size || (size_t)written >= FM_OPS_PATH_MAX) {
		if (size > 0U)
			path[0] = '\0';
		return ENAMETOOLONG;
	}

	/* Succeeded: record path fits. */
	return 0;
}

/*
 * Puts back each item a source replaced when that source did not arrive and
 * the item's place is free.  Only an item this task moved into a trash is
 * put back; one that cannot be (its place is taken, or its trash is on
 * another file system) stays there and is counted.
 */
static void
task_put_back(
	struct fm_task *task)
{
	char target[2 * FM_OPS_PATH_MAX + 32];
	char files[FM_OPS_PATH_MAX];
	char trash[FM_OPS_PATH_MAX];
	char record[2 * FM_OPS_PATH_MAX + 32];
	size_t index;
	int reached;
	int written;
	int done;
	int error;

	/* Each source that replaced something and did not finish. */
	for (index = 0; index < task->source_count; index++) {
		done = fm_task_done(task, index);
		if (done != 0)
			continue;

		/* Restores an item moved aside during permanent replacement if the new item never arrived. */
		if (task->backups != NULL && task->backups[index] != NULL) {
			reached = task_step_reached(task, index, task->backups[index]);
			if (reached != 0) {
				written = snprintf(target, sizeof(target), "%s/%s", fm_task_folder(task, index), task_base(task->sources[index]));
				if (written >= 0 && (size_t)written < sizeof(target)) {
					if (task_step_reached(task, index, target) == 0) {
						error = fm_ops_rename_new(task->backups[index], target);
						if (error == 0) {
							free(task->backups[index]);
							task->backups[index] = NULL;
						}
					}
				}
			}
		}

		/* A copy made under a temporary name that never took the name goes. */
		written = snprintf(target, sizeof(target), "%s/%s", fm_task_folder(task, index), task_base(task->sources[index]));
		if (written >= 0 && (size_t)written < sizeof(target) && task_step_reached(task, index, target) == 0)
			task_clear_staged(task, index);

		if (task->replaced[index] == NULL)
			continue;

		/* The item went into the trash only if a step of the source took it there. */
		reached = task_step_reached(task, index, task->replaced[index]);
		if (reached == 0)
			continue;

		/* Back to its name, never over what is there now. */
		error = ENAMETOOLONG;
		written = snprintf(target, sizeof(target), "%s/%s", fm_task_folder(task, index), task_base(task->sources[index]));
		if (written >= 0 && (size_t)written < sizeof(target))
			error = fm_ops_rename_new(task->replaced[index], target);
		if (error != 0) {
			task->stranded++;
			continue;
		}

		/* Its record in the trash goes with it. */
		if (task_parent(task->replaced[index], files, sizeof(files)) == 0 &&
		    task_parent(files, trash, sizeof(trash)) == 0 &&
		    task_trash_record(trash, task_base(task->replaced[index]), record, sizeof(record)) == 0)
			(void)unlink(record);

		/* Nothing is replaced for this source now. */
		free(task->replaced[index]);
		task->replaced[index] = NULL;
	}
}

/*
 * Removes what a permanent replacement's copy made under its temporary name,
 * for a source whose swap never happened (the source is then whole).  Only
 * what the source's own copying steps made goes, the last made first, never
 * by listing: a folder holding something another put there stays.  A failure
 * leaves what it could not remove and changes nothing of the task's error.
 */
static void
task_clear_staged(
	const struct fm_task *task,
	size_t owner)
{
	const struct fm_step *step;
	struct stat status;
	size_t index;
	int error;

	/* A folder given a read-only mode gets its owner's bits back, so that what was made in it can go. */
	for (index = 0; index < task->step_count; index++) {
		step = &task->steps[index];
		if (step->owner != owner || step->staged == 0 || step->done == 0 || step->kind != FM_STEP_MKDIR)
			continue;
		error = lstat(step->target, &status);
		if (error == 0 && S_ISDIR(status.st_mode))
			(void)chmod(step->target, (status.st_mode & 07777) | S_IRWXU);
	}

	/* What was made, the last first. */
	for (index = task->step_count; index > 0U; index--) {
		step = &task->steps[index - 1U];
		if (step->owner != owner || step->staged == 0 || step->done == 0)
			continue;
		if (step->kind == FM_STEP_MKDIR)
			(void)rmdir(step->target);
		else
			(void)unlink(step->target);
	}
}

/*
 * Removes each trash record the task wrote for an item that never reached
 * the trash (its copy there failed or was cancelled before anything of it
 * arrived).
 */
static void
task_drop_empty_records(
	const struct fm_task *task)
{
	struct stat status;
	const struct fm_step *step;
	char info[FM_OPS_PATH_MAX];
	char trash[FM_OPS_PATH_MAX];
	char item[2 * FM_OPS_PATH_MAX + 32];
	const char *name;
	size_t suffix;
	size_t length;
	size_t index;
	int done;
	int error;

	/* Each record written for a source that did not finish. */
	suffix = strlen(".trashinfo");
	for (index = 0; index < task->step_count; index++) {
		step = &task->steps[index];
		if (step->kind != FM_STEP_TRASHINFO || step->done == 0)
			continue;
		done = fm_task_done(task, step->owner);
		if (done != 0)
			continue;

		/* The item the record is about, in the trash's files. */
		name = task_base(step->target);
		length = strlen(name);
		if (length <= suffix)
			continue;
		if (task_parent(step->target, info, sizeof(info)) != 0)
			continue;
		if (task_parent(info, trash, sizeof(trash)) != 0)
			continue;
		error = snprintf(item, sizeof(item), "%s/files/%.*s", trash, (int)(length - suffix), name);
		if (error < 0 || (size_t)error >= sizeof(item))
			continue;

		/* A record of nothing goes. */
		error = lstat(item, &status);
		if (error != 0 && errno == ENOENT)
			(void)unlink(step->target);
	}
}

/*
 * Notes, as a copy or a duplicate ends, which of its results lie where there
 * is no trash: undo could not move those to one.  It asks the file system of
 * each result, so it runs where the task ran.  Without memory nothing is
 * noted, and none of the results is undone.
 */
static void
task_note_trashless(
	struct fm_task *task)
{
	char trash[FM_OPS_PATH_MAX];
	size_t index;
	int done;
	int error;

	/* Only a copy that will be recorded is undone by moving what it made to the trash, and it is noted once. */
	if (task->kind != FM_TASK_COPY && task->kind != FM_TASK_DUPLICATE)
		return;
	if (task->undoing == 1)
		return;
	if (task->trashless != NULL)
		return;

	/* One mark for each source (none is set yet). */
	task->trashless = calloc(task->source_count + 1U, sizeof(task->trashless[0]));
	if (task->trashless == NULL)
		return;

	/* The results of the sources that finished. */
	for (index = 0; index < task->source_count; index++) {
		if (task->results[index] == NULL)
			continue;
		done = fm_task_done(task, index);
		if (done == 0)
			continue;
		error = fm_trash_for(task->results[index], trash, sizeof(trash));
		if (error != 0)
			task->trashless[index] = 1U;
	}
}

/* Tells whether a step of a source that succeeded put something at a path. */
static int
task_step_reached(
	const struct fm_task *task,
	size_t owner,
	const char *path)
{
	const struct fm_step *step;
	size_t index;
	int differs;

	/* Each step of the source. */
	for (index = 0; index < task->step_count; index++) {
		step = &task->steps[index];
		if (step->owner != owner || step->done == 0 || step->target == NULL)
			continue;
		differs = strcmp(step->target, path);
		if (differs == 0)
			return 1;
	}

	/* None did. */
	return 0;
}

/*
 * Tells whether a source already planned takes a path: where it goes, or
 * where the item it replaces waits in the trash.
 */
static int
task_taken(
	const struct fm_task *task,
	const char *path)
{
	const char *base;
	const char *paths[3];
	size_t index;
	size_t which;
	int differs;

	/* Each source's paths; a name that differs is soon seen. */
	base = task_base(path);
	for (index = 0; index < task->source_count; index++) {
		paths[0] = task->results[index];
		paths[1] = task->replaced[index];
		paths[2] = task->backups != NULL ? task->backups[index] : NULL;
		for (which = 0; which < 3U; which++) {
			if (paths[which] == NULL)
				continue;
			differs = strcmp(task_base(paths[which]), base);
			if (differs != 0)
				continue;
			differs = strcmp(paths[which], path);
			if (differs == 0)
				return 1;
		}
	}

	/* Also reserves the pending staging path while a permanent replacement is planned. */
	if (task->replace_pending != 0 && task->replace_staging != NULL) {
		differs = strcmp(task->replace_staging, path);
		if (differs == 0)
			return 1;
	}

	/* None takes it. */
	return 0;
}

/* Tells whether a source already planned goes below a folder. */
static int
task_taken_under(
	const struct fm_task *task,
	const char *path)
{
	size_t index;
	size_t length;
	int differs;

	/* Each source's place against the folder's path and a slash. */
	length = strlen(path);
	for (index = 0; index < task->source_count; index++) {
		if (task->results[index] == NULL)
			continue;
		differs = strncmp(task->results[index], path, length);
		if (differs == 0 && task->results[index][length] == '/')
			return 1;
	}

	/* None does. */
	return 0;
}

/* Makes a folder and the folders above it that are missing (mkdir -p); nonzero when it cannot. */
static int
task_mkdir_parents(
	const char *path)
{
	char partial[FM_OPS_PATH_MAX];
	size_t index;
	int error;
	int status;

	/* Refuses a path that does not fit before creating any parent folder. */
	error = fm_path_copy(partial, sizeof(partial), path);
	if (error != 0)
		return error;

	/* Each prefix that ends at a slash, and the whole path. */
	for (index = 1; partial[index] != '\0'; index++) {
		if (partial[index] != '/')
			continue;
		partial[index] = '\0';
		(void)mkdir(partial, 0755);
		partial[index] = '/';
	}

	/* The whole path, which must be a folder now. */
	status = mkdir(partial, 0755);
	if (status != 0 && errno != EEXIST)
		return errno;

	/* Succeeded: the folder is there. */
	return 0;
}

/*
 * Grows the task's tables of sources (and their results, failures,
 * answers, replaced items and folders) to hold count sources and a
 * terminator; the entries already there stay.  Returns 0, or ENOMEM with
 * the tables as large as they could be made and their contents unchanged.
 */
static int
task_grow(
	struct fm_task *task,
	size_t count)
{
	char **paths;
	unsigned char *flags;
	size_t size;

	/* One entry more than the sources, for the terminator. */
	size = count + 1U;

	/* The sources. */
	paths = realloc(task->sources, size * sizeof(task->sources[0]));
	if (paths == NULL)
		return ENOMEM;
	task->sources = paths;

	/* Where each went. */
	paths = realloc(task->results, size * sizeof(task->results[0]));
	if (paths == NULL)
		return ENOMEM;
	task->results = paths;

	/* What each replaced. */
	paths = realloc(task->replaced, size * sizeof(task->replaced[0]));
	if (paths == NULL)
		return ENOMEM;
	task->replaced = paths;

	/* What each temporarily backed up during permanent replacement. */
	paths = realloc(task->backups, size * sizeof(task->backups[0]));
	if (paths == NULL)
		return ENOMEM;
	task->backups = paths;

	/* The folder each goes into. */
	paths = realloc(task->folders, size * sizeof(task->folders[0]));
	if (paths == NULL)
		return ENOMEM;
	task->folders = paths;

	/* Which failed. */
	flags = realloc(task->failed, size);
	if (flags == NULL)
		return ENOMEM;
	task->failed = flags;

	/* What each does with a taken name. */
	flags = realloc(task->collisions, size);
	if (flags == NULL)
		return ENOMEM;
	task->collisions = flags;

	/* Succeeded: every table holds count sources. */
	return 0;
}

/*
 * Reads the names of the items a folder holds (not . and ..), sorted, into
 * an allocated table.  Returns 0 with the table and its length, or an
 * errno value with nothing allocated.
 */
static int
task_read_names(
	const char *folder,
	char ***names,
	size_t *count)
{
	DIR *directory;
	struct dirent *entry;
	char **table;
	char **grown;
	size_t capacity;
	size_t length;
	int dot;
	int error;

	/* Nothing read yet. */
	*names = NULL;
	*count = 0U;

	/* The folder. */
	directory = opendir(folder);
	if (directory == NULL)
		return errno;

	/* Each entry but the folder itself and its parent, the table grown as it fills. */
	table = NULL;
	capacity = 0U;
	length = 0U;
	error = 0;
	for (;;) {
		errno = 0;
		entry = readdir(directory);
		if (entry == NULL) {
			error = errno;
			break;
		}

		/* The folder itself and its parent are not items. */
		dot = 0;
		if (entry->d_name[0] == '.' && entry->d_name[1] == '\0')
			dot = 1;
		if (entry->d_name[0] == '.' && entry->d_name[1] == '.' && entry->d_name[2] == '\0')
			dot = 1;
		if (dot != 0)
			continue;

		/* Room for one more name and the terminator. */
		if (length + 1U >= capacity) {
			capacity += TASK_WALK_GROWTH;
			grown = realloc(table, capacity * sizeof(table[0]));
			if (grown == NULL) {
				error = ENOMEM;
				break;
			}

			/* The grown table. */
			table = grown;
		}

		/* The name, copied; one more is kept. */
		table[length] = strdup(entry->d_name);
		if (table[length] == NULL) {
			error = ENOMEM;
			break;
		}

		/* The table holds one more name. */
		length++;
	}

	/* The folder is closed however the reading ended. */
	closedir(directory);

	/* A failure leaves nothing behind. */
	if (error != 0) {
		task_free_names(table, length);
		return error;
	}

	/* The names in order, so that the items are asked about as the folder lists them. */
	if (length > 1U)
		qsort(table, length, sizeof(table[0]), task_compare_names);

	/* Succeeded: the table and its length. */
	*names = table;
	*count = length;
	return 0;
}

/* Frees a table of names and the names in it. */
static void
task_free_names(
	char **names,
	size_t count)
{
	size_t index;

	/* No table, nothing to free. */
	if (names == NULL)
		return;

	/* Each name, then the table. */
	for (index = 0; index < count; index++)
		free(names[index]);
	free(names);
}

/* Orders two names of a table (for qsort) by their bytes. */
static int
task_compare_names(
	const void *left,
	const void *right)
{
	const char *const *left_name;
	const char *const *right_name;
	int order;

	/* The table's entries are pointers to the names. */
	left_name = left;
	right_name = right;
	order = strcmp(*left_name, *right_name);

	/* Reports the order. */
	return order;
}

/*
 * Plans the removal of the folders a move merged into others, once their
 * contents have moved: the deepest first, and each only when
 * it is empty then (an item left behind keeps its folder).
 */
static int
task_plan_merged(
	struct fm_task *task)
{
	struct fm_step *step;
	size_t index;

	/* The steps belong to no source. */
	task->owner = task->source_count;

	/* The latest merged first: a folder merged inside another was merged after it. */
	for (index = task->merged_count; index > 0U; index--) {
		step = task_add(task, FM_STEP_RMDIR_EMPTY, task->merged[index - 1U], NULL);
		if (step == NULL) {
			task_fail(task, task->owner, ENOMEM, task->merged[index - 1U]);
			task->merged_planned = 1;
			return ENOMEM;
		}
	}

	/* Succeeded: the removals are planned. */
	task->merged_planned = 1;
	return 0;
}

/*
 * Builds the tables of a merged folder's items: each item's
 * path in the source folder, and a copy of the folder it merges into for
 * each.  Returns 0 with both tables, or ENOMEM with neither.
 */
static int
task_merge_tables(
	const char *source,
	const char *target,
	char *const *names,
	size_t count,
	char ***items,
	char ***folders)
{
	char **paths;
	char **copies;
	size_t index;

	/* Nothing is given back until both are whole. */
	*items = NULL;
	*folders = NULL;

	/* The table of paths. */
	paths = calloc(count + 1U, sizeof(paths[0]));
	if (paths == NULL)
		return ENOMEM;

	/* The table of folders. */
	copies = calloc(count + 1U, sizeof(copies[0]));
	if (copies == NULL) {
		free(paths);
		return ENOMEM;
	}

	/* Each item's path and folder; a failure frees what was made. */
	for (index = 0; index < count; index++) {
		/* The item's path in the source. */
		paths[index] = task_join(source, names[index]);
		if (paths[index] == NULL) {
			task_free_names(paths, count);
			task_free_names(copies, count);
			return ENOMEM;
		}

		/* The folder it goes into. */
		copies[index] = strdup(target);
		if (copies[index] == NULL) {
			task_free_names(paths, count);
			task_free_names(copies, count);
			return ENOMEM;
		}
	}

	/* Succeeded: both tables. */
	*items = paths;
	*folders = copies;
	return 0;
}
