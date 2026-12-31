/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that the file manager's tasks (userland/desktop/files/
 * task.c, unchanged) never lose a file's contents: after each move, move to
 * the trash, replacement or copy, every content written before is still in
 * some file below the case's directory (the trash is there too, since HOME
 * is), or the task failed and left it where it was.  Two sources that would
 * go to one place are told before the question, and both arrive under names
 * of their own.  An item replaced by a source that does not arrive goes back
 * to its name, or stays in the trash and is counted when the name is taken.
 *
 * The argument is a directory below build/tmp; each case makes a new one in
 * it and nothing is removed by the check itself.
 */

#include "userland/desktop/files/ops.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PATH_SIZE 4096

/* The number of failed checks, and the directory the cases are made in. */
static int failures;
static char base_folder[PATH_SIZE];

/* The directory of the case that runs. */
static char root[PATH_SIZE];

static void begin(const char *name);
static void put(const char *name, const char *content);
static void put_large(const char *name);
static const char *at(const char *name);
static void expect(int condition, const char *what);
static void survives(const char *content);
static int find_content(const char *folder, const char *content);
static int holds(const char *name, const char *content);
static struct fm_task *make_task(unsigned kind, const char *first, const char *second, const char *destination);
static void plan(struct fm_task *task);
static void run(struct fm_task *task);
static void check_rename_new(void);
static void check_two_moves(void);
static void check_two_trash(void);
static void check_two_replace(void);
static void check_two_copies(void);
static void check_two_restored(void);
static void check_pair_asked(void);
static void check_pair_skipped(void);
static void check_pair_merged(void);
static void check_pair_in_place(void);
static void check_long_name(const char *name, const char *piece, size_t count);
static void check_not_copied(void);
static void check_gone_after_plan(void);
static void check_cancelled_replace(void);
static void check_part_replace(void);
static void check_other_at_half_copy(void);
static void check_place_taken(void);
static void check_late_target(void);
static void check_late_trash(void);
static void check_source_gone(void);
static void check_missing_source(const char *name, unsigned kind, unsigned collision, int trash);
static void check_spelled_self(const char *name, const char *spelled);
static void check_holding(void);
static void check_self_target(void);
static void check_into_itself(void);
static void check_trash_of_trash(void);
static void check_no_trash(void);
static void check_replace_forever_file(void);
static void check_replace_forever_folder(void);
static void check_replace_forever_failures(void);
static void check_replace_forever_cancel(int folder);
static int count_entries(const char *name);

/* The log is not read here. */
void
fm_log(
	const char *format,
	...)
{
	(void)format;
}

/* Runs every case; the last line is PASS or FAIL. */
int
main(
	int argc,
	char **argv)
{
	char *resolved;
	char *below;

	/* The directory for the cases, which must be below build/tmp. */
	if (argc != 2)
		return 2;
	resolved = realpath(argv[1], NULL);
	if (resolved == NULL)
		return 2;
	below = strstr(resolved, "/build/tmp/");
	if (below == NULL) {
		printf("FAIL %s is not below build/tmp\n", resolved);
		return 2;
	}

	/* The cases are made there. */
	snprintf(base_folder, sizeof(base_folder), "%s", resolved);
	free(resolved);
	unsetenv("XDG_DATA_HOME");

	/* The cases. */
	check_rename_new();
	check_two_moves();
	check_two_trash();
	check_two_replace();
	check_two_copies();
	check_two_restored();
	check_pair_asked();
	check_pair_skipped();
	check_pair_merged();
	check_pair_in_place();
	check_long_name("long-name", "n", 250U);
	check_long_name("long-wide-name", "\xe3\x81\x82", 84U);
	check_not_copied();
	check_gone_after_plan();
	check_cancelled_replace();
	check_part_replace();
	check_other_at_half_copy();
	check_place_taken();
	check_late_target();
	check_late_trash();
	check_source_gone();
	check_missing_source("missing-move", FM_TASK_MOVE, FM_COLLISION_REPLACE, 1);
	check_missing_source("missing-copy", FM_TASK_COPY, FM_COLLISION_REPLACE, 1);
	check_missing_source("missing-forever", FM_TASK_MOVE, FM_COLLISION_REPLACE_FOREVER, 1);
	check_missing_source("missing-forever-no-trash", FM_TASK_COPY, FM_COLLISION_REPLACE_FOREVER, 0);
	check_spelled_self("spelled-slashes", "dst//x");
	check_spelled_self("spelled-dot", "dst/./x");
	check_spelled_self("spelled-dotdot", "dst/../dst/x");
	check_spelled_self("spelled-link", "l/x");
	check_holding();
	check_self_target();
	check_into_itself();
	check_trash_of_trash();
	check_no_trash();
	check_replace_forever_file();
	check_replace_forever_folder();
	check_replace_forever_failures();
	check_replace_forever_cancel(0);
	check_replace_forever_cancel(1);

	/* Tells how it went. */
	if (failures != 0) {
		printf("FAIL %d\n", failures);
		return 1;
	}

	/* Succeeded. */
	printf("PASS\n");
	return 0;
}

/* A rename to a path something is at is refused; to a free path it moves. */
static void
check_rename_new(void)
{
	int error;

	begin("rename-new");
	put("f", "A");
	put("g", "B");
	error = fm_ops_rename_new(at("f"), at("g"));
	expect(error == EEXIST, "a taken target is refused");
	expect(holds("f", "A") && holds("g", "B"), "both stay");
	error = fm_ops_rename_new(at("f"), at("h"));
	expect(error == 0 && holds("h", "A"), "a free target is taken");
}

/* Two items of one name moved at once. */
static void
check_two_moves(void)
{
	struct fm_task *task;

	begin("two-moves");
	put("a/x", "A");
	put("b/x", "B");
	task = make_task(FM_TASK_MOVE, "a/x", "b/x", "dst");
	run(task);
	expect(task->error_count == 0U, "no failure");
	expect(holds("dst/x", "A") && holds("dst/x 2", "B"), "both arrive");
	fm_task_free(task);
}

/* Two items of one name moved to the trash at once. */
static void
check_two_trash(void)
{
	struct fm_task *task;

	begin("two-trash");
	put("a/x", "A");
	put("b/x", "B");
	task = make_task(FM_TASK_TRASH, "a/x", "b/x", "home/.local/share/Trash");
	run(task);
	expect(task->error_count == 0U, "no failure");
	expect(holds("home/.local/share/Trash/files/x", "A") && holds("home/.local/share/Trash/files/x.2", "B"), "both are in the trash");
	fm_task_free(task);
}

/* Two items of one name replacing an item of that name. */
static void
check_two_replace(void)
{
	struct fm_task *task;

	begin("two-replace");
	put("a/x", "A");
	put("b/x", "B");
	put("dst/x", "old");
	task = make_task(FM_TASK_MOVE, "a/x", "b/x", "dst");
	task->collisions[0] = FM_COLLISION_REPLACE;
	task->collisions[1] = FM_COLLISION_REPLACE;
	run(task);
	expect(task->error_count == 0U, "no failure");
	expect(holds("dst/x", "A") && holds("dst/x 2", "B"), "the second keeps both");
	expect(holds("home/.local/share/Trash/files/x", "old"), "the replaced item is in the trash");
	fm_task_free(task);
}

/* Two items of one name copied at once. */
static void
check_two_copies(void)
{
	struct fm_task *task;

	begin("two-copies");
	put("a/x", "A");
	put("b/x", "B");
	task = make_task(FM_TASK_COPY, "a/x", "b/x", "dst");
	run(task);
	expect(holds("a/x", "A") && holds("b/x", "B"), "the originals stay");
	expect(holds("dst/x", "A") && holds("dst/x 2", "B"), "both are copied");
	fm_task_free(task);
}

/* Two trashed items of one place put back at once. */
static void
check_two_restored(void)
{
	struct fm_task *task;

	begin("two-restored");
	put("a/x", "first");
	task = make_task(FM_TASK_TRASH, "a/x", NULL, "home/.local/share/Trash");
	run(task);
	fm_task_free(task);
	put("a/x", "second");
	task = make_task(FM_TASK_TRASH, "a/x", NULL, "home/.local/share/Trash");
	run(task);
	fm_task_free(task);
	task = make_task(FM_TASK_RESTORE, "home/.local/share/Trash/files/x", "home/.local/share/Trash/files/x.2", "home/.local/share/Trash");
	run(task);
	expect(task->error_count == 0U, "no failure");
	expect(holds("a/x", "first") && holds("a/x 2", "second"), "both are back");
	fm_task_free(task);
}

/*
 * Two sources going to one place are told before the question: the second
 * cannot replace or merge; sources of one folder are not.
 */
static void
check_pair_asked(void)
{
	struct fm_task *task;

	/* A free name: the first takes it. */
	begin("pair-asked");
	put("a/x", "A");
	put("b/x", "B");
	put("a/y", "Y");
	task = make_task(FM_TASK_MOVE, "a/x", "b/x", "dst");
	expect(fm_task_collides(task, 0U) == 0 && fm_task_doubled(task, 0U) == 0, "the first is free");
	expect(fm_task_collides(task, 1U) != 0 && fm_task_doubled(task, 1U) != 0, "the second is asked");
	task->collisions[0] = FM_COLLISION_SKIP;
	expect(fm_task_doubled(task, 1U) == 0, "a skipped one takes nothing");
	fm_task_free(task);

	/* A taken name: replaced by the first, the second cannot replace it too. */
	put("dst/x", "old");
	task = make_task(FM_TASK_MOVE, "a/x", "b/x", "dst");
	expect(fm_task_collides(task, 1U) != 0 && fm_task_doubled(task, 1U) == 0, "the second may replace the old item");
	task->collisions[0] = FM_COLLISION_REPLACE;
	expect(fm_task_doubled(task, 1U) != 0, "but not what the first puts there");
	fm_task_free(task);

	/* One folder's sources never meet. */
	task = make_task(FM_TASK_MOVE, "a/x", "a/y", "dst");
	expect(fm_task_doubled(task, 1U) == 0, "one folder");
	fm_task_free(task);
}

/* The second of a pair skipped stays. */
static void
check_pair_skipped(void)
{
	struct fm_task *task;

	begin("pair-skipped");
	put("a/x", "A");
	put("b/x", "B");
	task = make_task(FM_TASK_MOVE, "a/x", "b/x", "dst");
	task->collisions[1] = FM_COLLISION_SKIP;
	run(task);
	expect(task->error_count == 0U && task->skip_count == 1U, "one is skipped");
	expect(holds("dst/x", "A") && holds("b/x", "B"), "the skipped one stays");
	fm_task_free(task);
}

/* A folder merged into one a later source would replace keeps that one from replacing it. */
static void
check_pair_merged(void)
{
	struct fm_task *task;
	size_t added;
	int error;

	begin("pair-merged");
	mkdir(at("a/d"), 0755);
	put("a/d/m", "M");
	mkdir(at("b/d"), 0755);
	put("b/d/n", "N");
	mkdir(at("dst/d"), 0755);
	task = make_task(FM_TASK_MOVE, "a/d", "b/d", "dst");
	error = fm_task_merge(task, 0U, &added);
	expect(error == 0 && added == 1U, "the first is merged");
	expect(fm_task_doubled(task, 1U) != 0 && fm_task_can_merge(task, 1U) == 0, "the second cannot replace or merge");
	task->collisions[1] = FM_COLLISION_REPLACE;
	run(task);
	expect(task->error_count == 0U, "no failure");
	expect(holds("dst/d/m", "M") && holds("dst/d 2/n", "N"), "both arrive");
	fm_task_free(task);
}

/* A name too long for a record still goes to the trash and comes back whole, also when replaced. */
static void
check_long_name(
	const char *name,
	const char *piece,
	size_t count)
{
	struct fm_task *task;
	char item[PATH_SIZE];
	char source[PATH_SIZE + 8];
	char target[PATH_SIZE + 8];
	char trashed[PATH_SIZE + 512];
	size_t at_byte;
	size_t index;

	/* The name, a piece repeated. */
	begin(name);
	at_byte = 0U;
	for (index = 0; index < count; index++) {
		snprintf(item + at_byte, sizeof(item) - at_byte, "%s", piece);
		at_byte += strlen(piece);
	}

	/* To the trash and back. */
	snprintf(source, sizeof(source), "a/%s", item);
	put(source, "long");
	task = make_task(FM_TASK_TRASH, source, NULL, "home/.local/share/Trash");
	run(task);
	expect(task->error_count == 0U && task->results[0] != NULL, "it is trashed");
	snprintf(trashed, sizeof(trashed), "%s", task->results[0] + strlen(root) + 1U);
	fm_task_free(task);
	task = make_task(FM_TASK_RESTORE, trashed, NULL, "home/.local/share/Trash");
	run(task);
	expect(task->error_count == 0U && holds(source, "long"), "it comes back under its whole name");
	fm_task_free(task);

	/* Replaced by another of the name. */
	snprintf(target, sizeof(target), "dst/%s", item);
	put(target, "old");
	task = make_task(FM_TASK_MOVE, source, NULL, "dst");
	task->collisions[0] = FM_COLLISION_REPLACE;
	run(task);
	expect(task->error_count == 0U && holds(target, "long"), "it replaces");
	survives("old");
	fm_task_free(task);
}

/* A replacement by what cannot be copied leaves the item as it was. */
static void
check_not_copied(void)
{
	struct fm_task *task;

	begin("not-copied");
	put("dst/x", "old");
	expect(mkfifo(at("a/x"), 0644) == 0, "a pipe");
	task = make_task(FM_TASK_COPY, "a/x", NULL, "dst");
	task->collisions[0] = FM_COLLISION_REPLACE;
	run(task);
	expect(task->error_count == 1U && task->stranded == 0U, "the copy fails");
	expect(holds("dst/x", "old"), "the item is back");
	expect(count_entries("home/.local/share/Trash/info") == 0, "no record stays");
	fm_task_free(task);
}

/* A source that goes after the plan leaves the replaced item as it was. */
static void
check_gone_after_plan(void)
{
	struct fm_task *task;

	begin("gone-after-plan");
	put("dst/x", "old");
	put("a/x", "A");
	task = make_task(FM_TASK_COPY, "a/x", NULL, "dst");
	task->collisions[0] = FM_COLLISION_REPLACE;
	plan(task);
	expect(rename(at("a/x"), at("a/moved")) == 0, "the source goes");
	run(task);
	expect(task->error_count == 1U, "the copy fails");
	expect(holds("dst/x", "old") && holds("a/moved", "A"), "the item is back");
	fm_task_free(task);
}

/* A replacement cancelled part way leaves the replaced item as it was. */
static void
check_cancelled_replace(void)
{
	struct fm_task *task;

	begin("cancelled-replace");
	put("dst/big", "old");
	put_large("a/big");
	task = make_task(FM_TASK_COPY, "a/big", NULL, "dst");
	task->collisions[0] = FM_COLLISION_REPLACE;
	plan(task);
	while (task->copy_in < 0 && fm_task_step(task, 0U) != 0)
		continue;
	expect(task->copy_in >= 0, "the copy is under way");
	fm_task_cancel(task);
	expect(holds("dst/big", "old"), "the item is back");
	fm_task_free(task);
}

/* A folder that only partly arrives keeps the replaced one in the trash, counted. */
static void
check_part_replace(void)
{
	struct fm_task *task;

	begin("part-replace");
	mkdir(at("dst/d"), 0755);
	put("dst/d/old", "old");
	mkdir(at("a/d"), 0755);
	put("a/d/f", "F");
	put("a/d/g", "G");
	task = make_task(FM_TASK_COPY, "a/d", NULL, "dst");
	task->collisions[0] = FM_COLLISION_REPLACE;
	plan(task);
	expect(rename(at("a/d/f"), at("a/f")) == 0, "a file goes");
	run(task);
	expect(task->error_count == 1U && task->stranded == 1U, "it stays in the trash, counted");
	expect(holds("home/.local/share/Trash/files/d/old", "old") && holds("dst/d/g", "G"), "both are there");
	fm_task_free(task);
}

/* A cancel leaves another program's file that took the half copy's name. */
static void
check_other_at_half_copy(void)
{
	struct fm_task *task;

	begin("other-at-half-copy");
	put("dst/big", "old");
	put_large("a/big");
	task = make_task(FM_TASK_COPY, "a/big", NULL, "dst");
	task->collisions[0] = FM_COLLISION_REPLACE;
	plan(task);
	while (task->copy_in < 0 && fm_task_step(task, 0U) != 0)
		continue;
	expect(task->copy_in >= 0, "the copy is under way");
	expect(unlink(at("dst/big")) == 0, "another program removes the half copy");
	put("dst/big", "other");
	fm_task_cancel(task);
	expect(holds("dst/big", "other"), "its file stays");
	expect(task->stranded == 1U, "the replaced item stays in the trash, counted");
	expect(holds("home/.local/share/Trash/files/big", "old"), "it is there");
	fm_task_free(task);
}

/* A replacement that fails does not put the item back over a file made at its place. */
static void
check_place_taken(void)
{
	struct fm_task *task;

	begin("place-taken");
	put("dst/x", "old");
	put("a/x", "A");
	task = make_task(FM_TASK_COPY, "a/x", NULL, "dst");
	task->collisions[0] = FM_COLLISION_REPLACE;
	plan(task);
	while (access(at("dst/x"), F_OK) == 0 && fm_task_step(task, 0U) != 0)
		continue;
	expect(access(at("dst/x"), F_OK) != 0 && task->copy_in < 0, "the item is in the trash, the copy not started");
	put("dst/x", "late");
	run(task);
	expect(task->error_count == 1U && task->error == EEXIST, "the copy fails");
	expect(holds("dst/x", "late"), "the late file stays");
	expect(task->stranded == 1U && holds("home/.local/share/Trash/files/x", "old"), "the item stays in the trash, counted");
	fm_task_free(task);
}

/* A source already in the destination keeps the other of its name from replacing it. */
static void
check_pair_in_place(void)
{
	struct fm_task *task;

	begin("pair-in-place");
	put("dst/x", "kept");
	put("a/x", "A");
	task = make_task(FM_TASK_MOVE, "a/x", "dst/x", "dst");
	expect(fm_task_doubled(task, 0U) != 0, "the one before it is asked");
	fm_task_free(task);
	task = make_task(FM_TASK_MOVE, "dst/x", "a/x", "dst");
	expect(fm_task_doubled(task, 1U) != 0, "the one after it is asked");
	run(task);
	expect(task->error_count == 0U, "no failure");
	expect(holds("dst/x", "kept") && holds("dst/x 2", "A"), "both are there");
	fm_task_free(task);
}

/* A file that appears at the target after the plan is not replaced. */
static void
check_late_target(void)
{
	struct fm_task *task;

	begin("late-target");
	put("a/x", "A");
	task = make_task(FM_TASK_MOVE, "a/x", NULL, "dst");
	plan(task);
	put("dst/x", "late");
	run(task);
	expect(task->error_count == 1U && task->error == EEXIST, "the move is refused");
	expect(holds("a/x", "A") && holds("dst/x", "late"), "both stay");
	fm_task_free(task);
}

/* A rename into the trash that is refused leaves no record there. */
static void
check_late_trash(void)
{
	struct fm_task *task;

	begin("late-trash");
	put("a/x", "A");
	task = make_task(FM_TASK_TRASH, "a/x", NULL, "home/.local/share/Trash");
	plan(task);
	mkdir(at("home/.local"), 0755);
	mkdir(at("home/.local/share"), 0755);
	mkdir(at("home/.local/share/Trash"), 0700);
	mkdir(at("home/.local/share/Trash/files"), 0700);
	mkdir(at("home/.local/share/Trash/info"), 0700);
	put("home/.local/share/Trash/files/x", "late");
	run(task);
	expect(task->error_count == 1U && task->error == EEXIST, "the move is refused");
	expect(holds("a/x", "A") && holds("home/.local/share/Trash/files/x", "late"), "both stay");
	expect(count_entries("home/.local/share/Trash/info") == 0, "no record is left");
	fm_task_free(task);
}

/* A source that goes away while its replacement is planned ends the task, and the item in the way stays. */
static void
check_source_gone(void)
{
	struct fm_task *task;
	unsigned round;
	int more;

	begin("source-gone");
	put("a/x", "A");
	put("dst/x", "old");
	task = make_task(FM_TASK_MOVE, "a/x", NULL, "dst");
	task->collisions[0] = FM_COLLISION_REPLACE;
	while (task->replacing == 0 && task->state == FM_TASK_PLANNING)
		fm_task_step(task, 0U);
	expect(rename(at("a/x"), at("a/gone")) == 0, "the source goes away");
	more = 1;
	for (round = 0; more != 0 && round < 1000U; round++)
		more = fm_task_step(task, 1000U);
	expect(more == 0, "the task ends");
	expect(task->error_count == 1U, "one failure");
	expect(holds("dst/x", "old") && holds("a/gone", "A"), "the item in the way stays");
	fm_task_free(task);
}

/*
 * A source that is gone before the task plans it fails as such, and nothing
 * of the item in its way is touched: not moved to the trash, nor removed.
 */
static void
check_missing_source(
	const char *name,
	unsigned kind,
	unsigned collision,
	int trash)
{
	struct fm_task *task;

	begin(name);
	put("dst/x", "old");
	if (trash == 0)
		setenv("HOME", "", 1);
	task = make_task(kind, "a/x", NULL, "dst");
	task->collisions[0] = (unsigned char)collision;
	run(task);
	expect(task->error_count == 1U && task->error == ENOENT, "the source is reported missing");
	expect(task->step_count == 0U, "nothing is planned");
	expect(holds("dst/x", "old"), "the item in the way stays at its place");
	expect(count_entries("dst") == 1, "nothing else is left beside it");
	expect(count_entries("home/.local/share/Trash/files") == 0, "nothing goes to the trash");
	setenv("HOME", at("home"), 1);
	fm_task_free(task);
}

/* An item spelled another way, moved into its own folder with "replace", stays. */
static void
check_spelled_self(
	const char *name,
	const char *spelled)
{
	struct fm_task *task;
	int collides;

	begin(name);
	put("dst/x", "X");
	expect(symlink("dst", at("l")) == 0, "a link to the folder");
	task = make_task(FM_TASK_MOVE, spelled, NULL, "dst");
	collides = fm_task_collides(task, 0U);
	expect(collides == 0, "no question about itself");
	task->collisions[0] = FM_COLLISION_REPLACE;
	run(task);
	expect(task->error_count == 0U && holds("dst/x", "X"), "it stays");
	expect(count_entries("home/.local/share/Trash/files") == 0, "nothing goes to the trash");
	fm_task_free(task);
}

/* A folder in the way that holds another source is not replaced. */
static void
check_holding(void)
{
	struct fm_task *task;

	begin("holding");
	mkdir(at("a/sub"), 0755);
	mkdir(at("dst/sub"), 0755);
	put("a/sub/n", "N");
	put("dst/sub/s", "S");
	task = make_task(FM_TASK_MOVE, "a/sub", "dst/sub/s", "dst");
	task->collisions[0] = FM_COLLISION_REPLACE;
	plan(task);
	expect(task->error_count == 1U && task->error == EINVAL, "the replacement is refused");
	run(task);
	survives("N");
	survives("S");
	fm_task_free(task);
}

/* A source is not replaced by another source of its name. */
static void
check_self_target(void)
{
	struct fm_task *task;

	begin("self-target");
	put("dst/x", "kept");
	put("a/x", "A");
	task = make_task(FM_TASK_MOVE, "dst/x", "a/x", "dst");
	task->collisions[1] = FM_COLLISION_REPLACE;
	run(task);
	expect(task->error_count == 1U && task->error == EINVAL, "the replacement is refused");
	expect(holds("dst/x", "kept") && holds("a/x", "A"), "both stay");
	fm_task_free(task);
}

/* A folder is not copied into itself by way of a link. */
static void
check_into_itself(void)
{
	struct fm_task *task;

	begin("into-itself");
	put("a/x", "A");
	mkdir(at("a/in"), 0755);
	expect(symlink("a", at("l")) == 0, "a link to the folder");
	task = make_task(FM_TASK_COPY, "a", NULL, "l/in");
	plan(task);
	expect(task->error_count == 1U && task->error == EINVAL && task->step_count == 0U, "refused");
	fm_task_free(task);
}

/* A folder that holds the trash does not go into it. */
static void
check_trash_of_trash(void)
{
	struct fm_task *task;

	begin("trash-of-trash");
	put("a/x", "A");
	task = make_task(FM_TASK_TRASH, "home", NULL, "home/.local/share/Trash");
	plan(task);
	expect(task->error_count == 1U && task->error == EINVAL && task->step_count == 0U, "refused");
	fm_task_free(task);
}

/* Without a trash a replacement is refused, and nothing is removed. */
static void
check_no_trash(void)
{
	struct fm_task *task;
	size_t index;
	int removals;

	begin("no-trash");
	mkdir(at("dst/d"), 0755);
	put("dst/d/old", "old");
	put("dst/x", "old x");
	mkdir(at("a/d"), 0755);
	put("a/d/new", "new");
	put("a/x", "A");
	setenv("HOME", "", 1);
	task = make_task(FM_TASK_MOVE, "a/x", "a/d", "dst");
	task->collisions[0] = FM_COLLISION_REPLACE;
	task->collisions[1] = FM_COLLISION_REPLACE;
	plan(task);
	removals = 0;
	for (index = 0; index < task->step_count; index++) {
		if (task->steps[index].kind == FM_STEP_UNLINK || task->steps[index].kind == FM_STEP_RMDIR)
			removals++;
	}

	/* A plan that would remove is not carried out. */
	expect(removals == 0, "no removal is planned");
	expect(task->error_count == 2U, "both are refused");
	if (removals == 0)
		run(task);
	expect(holds("dst/x", "old x") && holds("dst/d/old", "old"), "the items in the way stay");
	expect(holds("a/x", "A") && holds("a/d/new", "new"), "the sources stay");
	setenv("HOME", at("home"), 1);
	fm_task_free(task);
}

/* Without a trash, a confirmed permanent replacement replaces a file and leaves no temporary files. */
static void
check_replace_forever_file(void)
{
	struct fm_task *task;

	begin("replace-forever-file");
	put("dst/x", "old x");
	put("a/x", "new x");
	setenv("HOME", "", 1);
	task = make_task(FM_TASK_COPY, "a/x", NULL, "dst");
	task->collisions[0] = FM_COLLISION_REPLACE_FOREVER;
	run(task);
	expect(task->error_count == 0U, "no failure");
	expect(task->replaced[0] == NULL, "nothing recorded in trash");
	expect(holds("dst/x", "new x"), "new content replaces old");
	expect(holds("a/x", "new x"), "source copy remains");
	expect(count_entries("dst") == 1, "no temporary files left in dst");
	setenv("HOME", at("home"), 1);
	fm_task_free(task);
}

/* Without a trash, a confirmed permanent replacement replaces a folder tree and leaves no temporary files. */
static void
check_replace_forever_folder(void)
{
	struct fm_task *task;

	begin("replace-forever-folder");
	mkdir(at("dst/d"), 0755);
	mkdir(at("dst/d/old_sub"), 0755);
	put("dst/d/old_sub/f", "old inner");
	put("dst/d/old", "old root");
	mkdir(at("a/d"), 0755);
	mkdir(at("a/d/new_sub"), 0755);
	put("a/d/new_sub/g", "new inner");
	put("a/d/new", "new root");
	setenv("HOME", "", 1);
	task = make_task(FM_TASK_MOVE, "a/d", NULL, "dst");
	task->collisions[0] = FM_COLLISION_REPLACE_FOREVER;
	run(task);
	expect(task->error_count == 0U, "no failure");
	expect(task->replaced[0] == NULL, "nothing recorded in trash");
	expect(holds("dst/d/new", "new root") && holds("dst/d/new_sub/g", "new inner"), "new folder tree arrived");
	expect(count_entries("dst") == 1, "no temporary files left in dst");
	expect(count_entries("a") == 0, "source moved away");
	setenv("HOME", at("home"), 1);
	fm_task_free(task);
}

/* Failure at copy, rename 1, rename 2, or backup deletion always leaves either old or new intact. */
static void
check_replace_forever_failures(void)
{
	struct fm_task *task;
	struct stat st;

	/* Failure mid-copy leaves the existing destination folder intact. */
	begin("replace-forever-fail-copy");
	mkdir(at("dst/d"), 0755);
	put("dst/d/old", "old folder");
	mkdir(at("a/d"), 0755);
	put("a/d/ok", "ok file");
	put("a/d/bad", "bad file");
	chmod(at("a/d/bad"), 0000);
	setenv("HOME", "", 1);
	task = make_task(FM_TASK_COPY, "a/d", NULL, "dst");
	task->collisions[0] = FM_COLLISION_REPLACE_FOREVER;
	run(task);
	chmod(at("a/d/bad"), 0644);
	expect(task->error_count != 0U, "copy failure reported");
	expect(holds("dst/d/old", "old folder"), "original folder untouched after copy failure");
	setenv("HOME", at("home"), 1);
	fm_task_free(task);

	/* Failure at first rename (target -> backup) leaves original at target and new staged. */
	begin("replace-forever-fail-rename1");
	put("dst/x", "old r1");
	put("a/x", "new r1");
	setenv("HOME", "", 1);
	task = make_task(FM_TASK_COPY, "a/x", NULL, "dst");
	task->collisions[0] = FM_COLLISION_REPLACE_FOREVER;
	plan(task);
	while (task->step_index < task->step_count &&
	       task->steps[task->step_index].kind != FM_STEP_RENAME)
		fm_task_step(task, 0U);
	expect(task->step_index < task->step_count, "reached rename 1");
	chmod(at("dst"), 0555);
	run(task);
	chmod(at("dst"), 0755);
	expect(task->error_count != 0U, "rename 1 failure reported");
	expect(holds("dst/x", "old r1"), "original stays at target on rename 1 failure");
	survives("new r1");
	setenv("HOME", at("home"), 1);
	fm_task_free(task);

	/* Failure at second rename (staging -> target) leaves original intact (restored or backed up) and new staged. */
	begin("replace-forever-fail-rename2");
	put("dst/x", "old r2");
	put("a/x", "new r2");
	setenv("HOME", "", 1);
	task = make_task(FM_TASK_COPY, "a/x", NULL, "dst");
	task->collisions[0] = FM_COLLISION_REPLACE_FOREVER;
	plan(task);
	while (task->step_index < task->step_count &&
	       task->steps[task->step_index].kind != FM_STEP_RENAME)
		fm_task_step(task, 0U);
	/* Step once more to complete rename 1 (target -> backup) and stop before rename 2. */
	fm_task_step(task, 0U);
	expect(task->step_index < task->step_count && task->steps[task->step_index].kind == FM_STEP_RENAME, "reached rename 2");
	chmod(at("dst"), 0555);
	run(task);
	chmod(at("dst"), 0755);
	expect(task->error_count != 0U, "rename 2 failure reported");
	survives("old r2");
	survives("new r2");
	setenv("HOME", at("home"), 1);
	fm_task_free(task);

	/* Failure deleting backup leaves complete new item at target and complete old item in backup. */
	begin("replace-forever-fail-unlink");
	put("dst/x", "old del");
	put("a/x", "new del");
	setenv("HOME", "", 1);
	task = make_task(FM_TASK_COPY, "a/x", NULL, "dst");
	task->collisions[0] = FM_COLLISION_REPLACE_FOREVER;
	plan(task);
	while (task->step_index < task->step_count &&
	       task->steps[task->step_index].kind != FM_STEP_UNLINK)
		fm_task_step(task, 0U);
	expect(task->step_index < task->step_count && task->steps[task->step_index].kind == FM_STEP_UNLINK, "reached backup unlink");
	chmod(at("dst"), 0555);
	run(task);
	chmod(at("dst"), 0755);
	expect(task->error_count != 0U, "unlink failure reported");
	expect(lstat(at("dst/x"), &st) == 0 && holds("dst/x", "new del"), "new item complete at target");
	survives("old del");
	setenv("HOME", at("home"), 1);
	fm_task_free(task);
}

/* Counts the entries of a folder of the case (0 when it is not there). */
static int
count_entries(
	const char *name)
{
	DIR *directory;
	struct dirent *entry;
	int count;

	/* Every entry but the folder itself and its parent. */
	directory = opendir(at(name));
	if (directory == NULL)
		return 0;
	count = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0)
			count++;
	}

	/* Reports how many there are. */
	closedir(directory);
	return count;
}

/*
 * A permanent replacement within one file system, cancelled after each of its
 * steps in turn: the name has the old item and the source is where it was, or
 * it has the new one and at most the old one is aside.  The source is never
 * moved to a hidden name, and a hidden file from before stays.
 */
static void
check_replace_forever_cancel(
	int folder)
{
	struct fm_task *task;
	const char *source_file;
	const char *target_file;
	unsigned calls;
	unsigned step;
	int entries;
	int more;

	/* The content of a file, or of a folder's file. */
	source_file = folder != 0 ? "a/n/x" : "a/n";
	target_file = folder != 0 ? "dst/n/x" : "dst/n";

	/* Until the task ends before it is cancelled. */
	more = 1;
	for (calls = 0U; more != 0 && calls < 64U; calls++) {
		begin("replace-forever-cancel");
		if (folder != 0) {
			mkdir(at("a/n"), 0755);
			mkdir(at("dst/n"), 0755);
		}
		put(source_file, "new same");
		put(target_file, "old same");
		put("dst/.n.12345678", "before");
		setenv("HOME", "", 1);
		task = make_task(FM_TASK_MOVE, "a/n", NULL, "dst");
		task->collisions[0] = FM_COLLISION_REPLACE_FOREVER;
		plan(task);
		for (step = 0U; step < calls && more != 0; step++)
			more = fm_task_step(task, 0U);
		fm_task_cancel(task);

		entries = count_entries("dst");
		expect(holds("dst/.n.12345678", "before"), "an older hidden file stays");
		if (holds(target_file, "new same")) {
			expect(!holds(source_file, "new same"), "the source moved");
			expect(entries == 2 || (entries == 3 && more != 0), "only the old item may be aside");
		} else {
			expect(holds(target_file, "old same"), "the name keeps the old item");
			expect(holds(source_file, "new same"), "the source stays where it was");
			expect(entries == 2, "no hidden name is left");
		}
		/* A file aside is whole; a folder aside may be part deleted. */
		if (entries == 3 && folder == 0)
			survives("old same");
		setenv("HOME", at("home"), 1);
		fm_task_free(task);
	}

	expect(more == 0, "the task ends");
}

/* Makes a new directory for a case, with HOME and the folders in it. */
static void
begin(
	const char *name)
{
	char pattern[PATH_SIZE + 64];
	const char *made;

	/* The case's own directory. */
	snprintf(pattern, sizeof(pattern), "%s/%s-XXXXXX", base_folder, name);
	made = mkdtemp(pattern);
	if (made == NULL) {
		printf("FAIL cannot make %s\n", pattern);
		exit(1);
	}

	/* The folders every case may use, and HOME for the trash. */
	snprintf(root, sizeof(root), "%s", made);
	mkdir(at("home"), 0755);
	mkdir(at("a"), 0755);
	mkdir(at("b"), 0755);
	mkdir(at("dst"), 0755);
	setenv("HOME", at("home"), 1);
}

/* Writes a file of the case with the content given. */
static void
put(
	const char *name,
	const char *content)
{
	FILE *file;

	/* The file, written whole. */
	file = fopen(at(name), "w");
	if (file == NULL) {
		printf("FAIL cannot write %s\n", at(name));
		exit(1);
	}

	/* The content goes in it. */
	fputs(content, file);
	fclose(file);
}

/* Writes a file of the case too large to be copied in one slice. */
static void
put_large(
	const char *name)
{
	char block[4096];
	FILE *file;
	int index;

	/* The file, a few chunks long. */
	file = fopen(at(name), "w");
	if (file == NULL) {
		printf("FAIL cannot write %s\n", at(name));
		exit(1);
	}

	/* The blocks go in it. */
	memset(block, 'B', sizeof(block));
	for (index = 0; index < 256; index++)
		fwrite(block, 1U, sizeof(block), file);
	fclose(file);
}

/* The path of a name in the case's directory (a few stay valid at once). */
static const char *
at(
	const char *name)
{
	static char paths[8][PATH_SIZE + 256];
	static unsigned next;
	char *path;

	/* The next of the buffers. */
	path = paths[next];
	next = (next + 1U) % 8U;
	snprintf(path, sizeof(paths[0]), "%s/%s", root, name);
	return path;
}

/* Counts a check that did not hold. */
static void
expect(
	int condition,
	const char *what)
{
	/* A check that held says nothing. */
	if (condition != 0)
		return;

	/* Told with the case's directory. */
	printf("not held in %s: %s\n", root, what);
	failures++;
}

/* A content must still be in some file of the case. */
static void
survives(
	const char *content)
{
	char what[64];

	snprintf(what, sizeof(what), "content %s survives", content);
	expect(find_content(root, content), what);
}

/* Tells whether some file below a folder holds exactly the content. */
static int
find_content(
	const char *folder,
	const char *content)
{
	DIR *directory;
	struct dirent *entry;
	struct stat status;
	char path[PATH_SIZE + 512];
	char buffer[64];
	FILE *file;
	size_t length;
	int found;

	/* The folder's entries, files read and folders walked. */
	directory = opendir(folder);
	if (directory == NULL)
		return 0;
	found = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL || found != 0)
			break;
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
		if (lstat(path, &status) != 0)
			continue;
		if (S_ISDIR(status.st_mode)) {
			found = find_content(path, content);
			continue;
		}

		/* A file's bytes, compared whole. */
		file = fopen(path, "r");
		if (file == NULL)
			continue;
		length = fread(buffer, 1U, sizeof(buffer), file);
		fclose(file);
		if (length == strlen(content) && memcmp(buffer, content, length) == 0)
			found = 1;
	}

	/* Reports whether it was found. */
	closedir(directory);
	return found;
}

/* Tells whether the file of a name in the case holds exactly the content. */
static int
holds(
	const char *name,
	const char *content)
{
	char buffer[64];
	FILE *file;
	size_t length;

	/* The file's bytes, compared whole. */
	file = fopen(at(name), "r");
	if (file == NULL)
		return 0;
	length = fread(buffer, 1U, sizeof(buffer), file);
	fclose(file);
	if (length != strlen(content) || memcmp(buffer, content, length) != 0)
		return 0;

	/* It does. */
	return 1;
}

/* Makes a task over one or two sources of the case into a folder of the case. */
static struct fm_task *
make_task(
	unsigned kind,
	const char *first,
	const char *second,
	const char *destination)
{
	struct fm_task *task;
	char *sources[2];
	size_t count;

	/* The sources' paths. */
	sources[0] = (char *)at(first);
	count = 1U;
	if (second != NULL) {
		sources[1] = (char *)at(second);
		count = 2U;
	}

	/* The task. */
	task = fm_task_new(kind, sources, count, at(destination));
	if (task == NULL) {
		printf("FAIL no task\n");
		exit(1);
	}

	/* Succeeded. */
	return task;
}

/* Plans a task and stops before its first step is carried out. */
static void
plan(
	struct fm_task *task)
{
	/* One planning move at a time, until every source and walk is planned. */
	while (task->state == FM_TASK_PLANNING) {
		if (task->source_index >= task->source_count && task->walk_count == 0U)
			break;
		fm_task_step(task, 0U);
	}
}

/* Carries a task out to its end. */
static void
run(
	struct fm_task *task)
{
	while (fm_task_step(task, 1000U) != 0)
		continue;
}
