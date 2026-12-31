/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The file operations of files: background tasks (copy, move,
 * trash, restore, delete), the trash (freedesktop.org Trash specification),
 * the undo history and the clipboard of files.
 *
 * Nothing here draws or knows about windows; the host tests run it in
 * temporary folders.
 */

#ifndef FILES_OPS_H
#define FILES_OPS_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

/* The longest path the operations handle, with the terminating NUL (FM_PATH_MAX of files.h). */
#define FM_OPS_PATH_MAX		1024

/* How many tasks run or wait at once, how many steps of undo are kept, and how many empty folders an undo tracks. */
#define FM_TASKS		8
#define FM_UNDO_DEPTH		64
#define FM_UNDO_FOLDERS_MAX	4096U

/* How many bytes of a file one step of a copy moves. */
#define FM_TASK_CHUNK		(256U * 1024U)

/*
 * The kinds of task.
 */
enum fm_task_kind {
	FM_TASK_COPY,
	FM_TASK_MOVE,
	FM_TASK_TRASH,
	FM_TASK_RESTORE,
	FM_TASK_DELETE,
	FM_TASK_DUPLICATE,
	FM_TASK_LINK,
	FM_TASK_DROP		/* asked of fm_task_new alone: a move that becomes a copy when any of its sources is on another file system */
};

/*
 * What a copy or a move does with a name its destination already has:
 * keep both (the next free name, the default), replace
 * the item there, or skip the source.  A folder whose name a folder has
 * may instead be merged into it: its contents go into
 * that folder, each asked about again when its own name is taken there.
 */
enum fm_collision {
	FM_COLLISION_KEEP_BOTH,
	FM_COLLISION_REPLACE,
	FM_COLLISION_SKIP,
	FM_COLLISION_MERGE,
	FM_COLLISION_REPLACE_FOREVER
};

/*
 * Where a task is: planning its steps (walking the folders), carrying
 * them out, or finished (done, or cancelled part way).
 */
enum fm_task_state {
	FM_TASK_PLANNING,
	FM_TASK_RUNNING,
	FM_TASK_DONE,
	FM_TASK_CANCELLED
};

/*
 * The kinds of step a task is made of, carried out in order.
 */
enum fm_step_kind {
	FM_STEP_MKDIR,
	FM_STEP_FOLDER_DONE,
	FM_STEP_COPY,
	FM_STEP_SYMLINK,
	FM_STEP_RENAME,
	FM_STEP_UNLINK,
	FM_STEP_RMDIR,
	FM_STEP_TRASHINFO,
	FM_STEP_UNTRASHINFO,
	FM_STEP_RMDIR_EMPTY,
	FM_STEP_SYNC
};

/*
 * One step: what to do from where to where.  mode and times are what a
 * made folder or a copied file gets; size is what a copy moves; owner is
 * the index of the source the step belongs to.
 *
 * Across file systems a move copies and then removes.  Its copying steps are
 * marked moved, and each removal names (copied, one past the index; 0 for a
 * removal the user asked for) the step that copied what it removes: only
 * what was copied whole and has not changed since is removed.  Before the
 * removals, a sync step writes each folder the copies were made in to the
 * disk (its source is the folder, and copied names the step that made what
 * is in it).
 */
struct fm_step {
	unsigned kind;
	size_t owner;
	char *source;
	char *target;
	uint64_t size;
	mode_t mode;
	time_t modified;
	time_t accessed;

	/* Whether this copying step's source is removed after it, and the removal's copying step. */
	int moved;
	size_t copied;

	/* One past the FM_STEP_MKDIR step index for FM_STEP_FOLDER_DONE. */
	size_t mkdir_step;

	/* Whether the step succeeded, and whether it is skipped if its owner failed. */
	int done;
	int guarded;

	/* Whether this copying step writes under a temporary name that a swap renames: it is on the disk before the swap, and undo cannot name where it went. */
	int staged;

	/* The link a moved symbolic link's copy was read from (its source is the link's text). */
	char *link_source;

	/* A moved file as its copy started: which file, how long, and when it last changed.  The device is any copied item's, from the plan on. */
	dev_t device;
	ino_t inode;
	uint64_t started_size;
	struct timespec started_time;
};

/*
 * A folder being walked while a task plans its steps: the folder's open
 * directory, its path and where its copy goes.
 */
struct fm_walk {
	void *directory;
	char *source;
	char *target;
	int post_order;
	size_t owner;

	/* The file system of a folder being removed: what is on another one is mounted there, and stays. */
	dev_t device;

	/* Not a folder to walk: the removals of a moved folder, planned once its copy is, of the steps from first on. */
	int removal;
	size_t first;

	/* Whether those removals follow a swap: they are guarded, and the folders were synced before it. */
	int swapped;

	/* Set when a child inside this folder failed during planning so post-order rmdir is skipped. */
	int had_error;
	int guarded;

	/* Attributes of the copied folder to apply once its children are done. */
	mode_t mode;
	time_t modified;
	time_t accessed;
	size_t mkdir_step;
};

/* The pool of threads and its jobs (work.h). */
struct fm_work;
struct fm_work_pool;

/* How far a task is, for the window; a copy the task's thread puts out. */
struct fm_task_progress {
	unsigned kind;
	unsigned state;
	uint64_t files_total;
	uint64_t files_done;
	uint64_t bytes_total;
	uint64_t bytes_done;
	int has_away;
	int cloud_fetching;
};

/*
 * One background task.
 *
 * The sources are copied in at the start; the steps are planned a slice at
 * a time (a deep folder is walked over several rounds of the main loop) and
 * then carried out a slice at a time, a large file in chunks.  results
 * pairs each source with where it went (for undo and for selecting the
 * outcome).
 *
 * While a job carries the task out (task-run.c), only the job touches it,
 * except work, which is the window's, and progress and stop, which are under
 * the job's lock; id, sources, source_count, destination and undoing do not
 * change once it started.  While a look at its names runs (actions.c), only
 * the look changes it, and not its kind, state or figures, which the window
 * reads for the status.
 */
struct fm_task {
	unsigned id;
	unsigned kind;
	unsigned state;

	/* Whether the move is only what a drop does by default, until the plan has compared the file systems. */
	int by_default;

	/* What it works on, and the folder it works into. */
	char **sources;
	size_t source_count;
	char destination[FM_OPS_PATH_MAX];

	/* The steps, planned and carried out. */
	struct fm_step *steps;
	size_t step_count;
	size_t step_capacity;
	size_t step_index;

	/* The walk of the source being planned: the next source, the source whose steps are being planned, and the folders open. */
	size_t source_index;
	size_t owner;
	struct fm_walk *walks;
	size_t walk_count;
	size_t walk_capacity;

	/* The file being copied: its descriptors (-1 when none) and how far it is. */
	int copy_in;
	int copy_out;
	uint64_t copy_done;

	/* Whether the copy's bytes, mode and times are all written and only its sync is still to be answered soon. */
	int copy_settling;

	/* Which file the copy made (a half copy is removed only while its name is still that file). */
	dev_t made_device;
	ino_t made_inode;

	/* How far the task is. */
	uint64_t files_total;
	uint64_t files_done;
	uint64_t bytes_total;
	uint64_t bytes_done;

	/* Where each source went (NULL for one that failed or was skipped), in the sources' order, and which sources failed. */
	char **results;
	unsigned char *failed;

	/*
	 * What each source does with a name the destination has
	 * (FM_COLLISION_*; zero, keep both, unless the caller sets it before the
	 * first step), whether the item a replacing source removes has just been
	 * planned (the same source is planned again for its own steps), and how
	 * many sources were skipped.
	 */
	unsigned char *collisions;
	int replacing;
	unsigned skip_count;

	/* Whether the sources come from more than one folder, so that two of one name can go into one. */
	int mixed;

	/* How many replaced items stay in the trash because their sources did not arrive. */
	unsigned stranded;

	/*
	 * Where the item each source replaced went in the trash (NULL when it
	 * replaced nothing), in the sources' order; undo puts these back.
	 * backups holds the temporary path of an item moved aside during a
	 * permanent replacement when there is no trash, so a failure before
	 * the new item arrives can restore it.
	 */
	char **replaced;
	char **backups;

	/* State of a permanent replacement's second planning phase (after the source tree is copied). */
	int replace_pending;
	size_t replace_owner;
	int replace_is_dir;
	dev_t replace_device;
	char *replace_target;
	char *replace_staging;
	char *replace_backup;

	/* The first step of the staged copy (the step count when nothing was copied). */
	size_t replace_first;

	/*
	 * The folder each source goes into when it is not the destination
	 * (NULL for the destination), in the sources' order: the contents of a
	 * merged folder go into the folder they merge with, and a redo puts
	 * each item back where it went.
	 */
	char **folders;

	/*
	 * The folders a move merged into others, in the order
	 * they were merged: once their contents have moved they are removed
	 * when empty, the deepest first.  Whether that removal is planned.
	 */
	char **merged;
	size_t merged_count;
	int merged_planned;

	/* The first failure: its errno value and the path it was about. */
	int error;
	char error_path[FM_OPS_PATH_MAX];
	int error_changed;
	int error_cloud_link;

	/* How many of the failures are mounts left where they are (another file system's, so nothing in them is removed), and whether the first is one. */
	unsigned mount_count;
	int error_mount;

	int has_away;
	int cloud_fetching;

	/* The trash record of an item being put back, removed by a step planned after all of its others. */
	char *record;
	size_t record_owner;
	unsigned error_count;

	/* How its outcome is recorded: 0 as a new change, 1 not at all (an undo), 2 as a change redone. */
	int undoing;

	/* The job that carries the task out (NULL before it starts and once taken), what it told last and whether it is to stop (both under the job's lock). */
	struct fm_work *work;
	struct fm_task_progress progress;
	int stop;

	/* Cancelled after a permanent replacement's new item took its name: only the old item is still deleted. */
	int clearing;

	/* For a copy that ended, which results have no trash to undo into (NULL until then). */
	unsigned char *trashless;

	/* Whether the names it would take are still to be looked at. */
	int unlooked;

	/*
	 * For the paste of a cut, the paths the clipboard held (NULL
	 * otherwise), in the window's hands: until the task is queued the
	 * same cut is not pasted again, and when it is queued the clipboard is
	 * emptied if it still holds that cut.
	 */
	char **cut_paths;
	size_t cut_count;
};

/*
 * The kinds of change the undo history keeps.
 */
enum fm_undo_kind {
	FM_UNDO_MOVE,
	FM_UNDO_COPY,
	FM_UNDO_TRASH,
	FM_UNDO_RESTORE,
	FM_UNDO_RENAME,
	FM_UNDO_NEW_FOLDER,
	FM_UNDO_EXTRACT		/* the folder an archive was extracted into; undone only, to the trash */
};

/*
 * One change of the history: what it was and the paths it concerned, as
 * pairs (where from, where to).  For a rename, the old and the new path.  A copy or a
 * move that replaced items keeps, per pair, where the replaced item went
 * in the trash (NULL for none; the table is NULL when nothing was
 * replaced), so that undo puts it back.
 */
struct fm_undo_item {
	unsigned kind;
	size_t count;
	char **from;
	char **to;
	char **replaced;
	char **folders;
	size_t folder_count;
};

/*
 * The undo and redo histories of a window (the newest last).
 */
struct fm_undo {
	struct fm_undo_item undo[FM_UNDO_DEPTH];
	int undo_count;
	struct fm_undo_item redo[FM_UNDO_DEPTH];
	int redo_count;
};

/*
 * The clipboard's modes.
 */
enum fm_clip_mode {
	FM_CLIP_NONE,
	FM_CLIP_COPY,
	FM_CLIP_CUT
};

/* Safe path helpers (task.c): fail with ENAMETOOLONG instead of truncating. */
int fm_path_copy(char *dst, size_t size, const char *src);
int fm_path_join(char *dst, size_t size, const char *folder, const char *name);
int fm_path_parent(const char *path, char *parent, size_t size);

/* The tasks (task.c). */
struct fm_task *fm_task_new(unsigned kind, char *const *sources, size_t count, const char *destination);
int fm_task_step(struct fm_task *task, uint64_t budget_ms);
void fm_task_cancel(struct fm_task *task);
void fm_task_free(struct fm_task *task);
const char *fm_task_verb(unsigned kind);
int fm_task_collides(const struct fm_task *task, size_t index);
int fm_task_doubled(const struct fm_task *task, size_t index);
int fm_task_can_merge(const struct fm_task *task, size_t index);
int fm_task_merge(struct fm_task *task, size_t index, size_t *added);
int fm_task_done(const struct fm_task *task, size_t index);
int fm_task_moved(const struct fm_task *task, size_t index, char ***from, char ***to, size_t *count);
const char *fm_task_folder(const struct fm_task *task, size_t index);
int fm_task_set_folder(struct fm_task *task, size_t index, const char *folder);
int fm_task_add_empty_folder(struct fm_task *task, const char *folder);
int fm_ops_mkdir_parents(const char *path);
int fm_ops_rename_new(const char *source, const char *target);
int fm_unique_name(const char *folder, const char *name, const char *suffix, char *path, size_t size);
uint64_t fm_ops_clock(void);

/* Carrying a task out on a thread, or in the caller without one (task-run.c). */
/* Starts carrying a task out on a thread of the pool; without a pool nothing starts.  Returns 0 or an errno value. */
int fm_task_begin(struct fm_task *task, struct fm_work_pool *pool);
/* Moves a task on: takes the job's end, or without a job works for the budget.  Returns 1 while there is more. */
int fm_task_go_on(struct fm_task *task, uint64_t budget_ms);
/* Stops a task: at once without a job, else when the call it is in returns. */
void fm_task_stop(struct fm_task *task);
/* Waits, without a limit, until the task's job has ended.  Without a job only a cancelled task's deletion of an old item is done here. */
void fm_task_wait(struct fm_task *task);
/* Copies how far a task is. */
void fm_task_told(const struct fm_task *task, struct fm_task_progress *progress);

/* The trash (trash.c). */
int fm_trash_path(char *path, size_t size);
int fm_trash_info_read(const char *trash, const char *name, char *original, size_t size, time_t *deleted);
int fm_trash_info_write(const char *path, const char *original, time_t deleted);
int fm_trash_name(const char *trash, const char *base, char *name, size_t size);
int fm_trash_for(const char *item, char *trash, size_t size);
int fm_trash_of(const char *item, char *trash, size_t size);
int fm_trash_list(char ***trashes, size_t *count);

/* The undo history (undo.c). */
void fm_undo_push(struct fm_undo *history, unsigned kind, size_t count, char *const *from, char *const *to);
void fm_undo_set_replaced(struct fm_undo *history, char *const *replaced, size_t count);
void fm_undo_set_folders(struct fm_undo *history, char *const *folders, size_t count);
void fm_undo_push_item(struct fm_undo *history, struct fm_undo_item *item);
void fm_undo_push_redo(struct fm_undo *history, struct fm_undo_item *item);
int fm_undo_take(struct fm_undo *history, int redo, struct fm_undo_item *item);
void fm_undo_item_free(struct fm_undo_item *item);
void fm_undo_free(struct fm_undo *history);

/* The clipboard (clip.c). */
int fm_clip_set(unsigned mode, char *const *paths, size_t count);
int fm_clip_get(unsigned *mode, char ***paths, size_t *count);
int fm_clip_is_cut(char *const *paths, size_t count);
void fm_clip_clear(void);
void fm_paths_free(char **paths, size_t count);

#endif
