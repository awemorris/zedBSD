/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of userland/base/bootconfirm (confirm.c, copy.c and login.c).
 *
 * A directory stands for the volume, and another for /boot on the root
 * partition.  write, fsync, unlinkat, renameat, sync and an openat for writing
 * are counted, so that a child process can stop just before the n-th of them
 * (and, for a write, halfway through it), which is what a power cut leaves.
 * They can also be made to fail or to do nothing.  The volume's free space, the
 * mark of the graphical login, the accounting records and init's answer are
 * stood in for.
 *
 *   sh tests/bootconfirm-host-test.sh [WORKDIR]
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <syslog.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>

#include "bootloader/common/boot-choice.h"
#include "bootloader/common/boot-config-edit.h"

static int test_openat(int directory, const char *name, int flags, ...);
static ssize_t test_write(int descriptor, const void *bytes, size_t size);
static int test_fsync(int descriptor);
static int test_unlinkat(int directory, const char *name, int flags);
static int test_renameat(int from_directory, const char *from, int to_directory, const char *to);
static void test_sync(void);
static int test_fstatvfs(int descriptor, struct statvfs *information);
static struct dirent *test_readdir(DIR *stream);
static void test_syslog(int priority, const char *format, ...);

/* The mark of the graphical login, on a file of the test's own. */
static char test_mark_path[PATH_MAX];

#define openat(...) test_openat(__VA_ARGS__)
#define write(...) test_write(__VA_ARGS__)
#define fsync(descriptor) test_fsync(descriptor)
#define unlinkat(...) test_unlinkat(__VA_ARGS__)
#define renameat(...) test_renameat(__VA_ARGS__)
#define sync() test_sync()
#define fstatvfs(...) test_fstatvfs(__VA_ARGS__)
#define readdir(stream) test_readdir(stream)
#define syslog(...) test_syslog(__VA_ARGS__)
#define CONFIRM_LOGIN_MARK test_mark_path

#include "userland/base/bootconfirm/confirm.c"
#include "userland/base/bootconfirm/copy.c"
#include "userland/base/bootconfirm/login.c"

#undef openat
#undef write
#undef fsync
#undef unlinkat
#undef renameat
#undef sync
#undef fstatvfs
#undef readdir
#undef syslog

/* The exit status of a child stopped in the middle, as by a power cut. */
#define CUT_STATUS 77

/* The largest file the test keeps. */
#define TEXT_SIZE 512

/* What one of the four files holds in a test state. */
enum token { T_NONE, T_OLD, T_NEW, T_BEFORE, T_BROKEN, T_HALF };

/* What the mark holds: nothing, the trial's hash, another one, or half a line. */
enum mark_token { M_NONE, M_MATCH, M_OTHER, M_TORN };

#define OLD_TEXT "kernel=rootpart:/boot/vmunix\nrootpart=PARTUUID=0F3C2B6A-7D51-4E0B-9A47-2C1D5E8F6A90\nlogin=graphical\n"
#define NEW_TEXT "kernel=vmunix-new\nnew.option=0123456789012345678901234567890123456789\n"
#define BEFORE_TEXT "kernel=vmunix-before\nlogin=console\n"
#define BROKEN_TEXT "kernel=\"vmunix\"\n"

/* One state of the volume. */
struct test_state {
	enum token zedbsd;
	enum token backup;
	enum token trial;
	enum mark_token mark;
};

/* A start, what it is run with, and what the run leaves. */
struct test_case {
	const char *name;
	struct test_state before;
	int booted;
	struct test_state after;
	enum confirm_end end;
};

static const char *work_root;
static unsigned directory_count;
static unsigned failures;
static unsigned checks;

static long call_count;
static long cut_at;
static int cut_half;
static long change_count;
static long fsync_count;
static long fsync_fail_at;
static int corrupt_write;
static long write_count;
static long write_fail_at;
static long corrupt_write_at;
static uint64_t free_clusters;
static int statvfs_fail;
static int ignore_unlink;
static int readdir_fail;
static const char *open_fail_name;
static int open_fail_error;
static int rename_fail;
static void (*rename_hook)(void);
static char events[64];
static int revert_on;
static char revert_path[PATH_MAX];
static char revert_text[TEXT_SIZE];
static char log_text[8192];
static void (*unlink_hook)(void);
static int greeter_answer;
static pid_t greeter_process;
static unsigned greeter_asks;
static unsigned waits_counted;
static int lock_free_while_waiting;
static int lock_held_while_stepping;
static char lock_path[PATH_MAX];

static void
check(
	int condition,
	const char *format,
	...)
{
	va_list arguments;

	checks++;
	if (condition)
		return;

	failures++;
	if (failures > 40)
		return;
	printf("FAIL: ");
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	printf("\n");
}

/* Notes what a call did, for the tests that look at the order. */
static void
note(
	char event)
{
	size_t used;

	used = strlen(events);
	if (used + 1 < sizeof(events)) {
		events[used] = event;
		events[used + 1] = '\0';
	}
}

static void
cut_here(
	void)
{
	call_count++;
	if (cut_at != 0 && call_count == cut_at)
		_exit(CUT_STATUS);
}

static int
test_openat(
	int directory,
	const char *name,
	int flags,
	...)
{
	va_list arguments;
	mode_t mode;

	mode = 0;
	if ((flags & O_CREAT) != 0) {
		va_start(arguments, flags);
		mode = va_arg(arguments, mode_t);
		va_end(arguments);
	}

	/* Only an open that may change the volume is a place to cut: reading leaves it as it was. */
	if ((flags & (O_WRONLY | O_RDWR | O_CREAT)) != 0) {
		cut_here();
		change_count++;
		note('O');
	}
	if (open_fail_name != NULL && strcasecmp(name, open_fail_name) == 0) {
		errno = open_fail_error;
		return -1;
	}

	return openat(directory, name, flags, mode);
}

static ssize_t
test_write(
	int descriptor,
	const void *bytes,
	size_t size)
{
	char altered[TEXT_SIZE * 2];
	ssize_t written;

	call_count++;
	change_count++;
	write_count++;
	note('W');
	if (cut_at != 0 && call_count == cut_at) {
		if (cut_half) {
			written = write(descriptor, bytes, size / 2);
			(void)written;
		}
		_exit(CUT_STATUS);
	}

	/* A volume that fills up takes a part of the write and then refuses it. */
	if (write_fail_at != 0 && write_count == write_fail_at) {
		written = write(descriptor, bytes, size / 2);
		(void)written;
		errno = ENOSPC;
		return -1;
	}

	if ((corrupt_write || (corrupt_write_at != 0 && write_count == corrupt_write_at)) &&
	    size > 0 && size < sizeof(altered)) {
		memcpy(altered, bytes, size);
		altered[0] ^= 1;
		return write(descriptor, altered, size);
	}

	return write(descriptor, bytes, size);
}

static void
revert_file(
	void)
{
	FILE *file;

	file = fopen(revert_path, "w");
	if (file == NULL)
		return;
	fputs(revert_text, file);
	fclose(file);
}

static int
test_fsync(
	int descriptor)
{
	struct stat information;
	int status;

	cut_here();
	change_count++;
	fsync_count++;
	if (fstat(descriptor, &information) == 0 && S_ISDIR(information.st_mode))
		note('D');
	else
		note('F');
	if (fsync_fail_at != 0 && fsync_count == fsync_fail_at) {
		errno = EIO;
		return -1;
	}

	/* The test's files need not reach the disk, and waiting for them is slow. */
	status = 0;
	if (revert_on && fstat(descriptor, &information) == 0 && S_ISDIR(information.st_mode))
		revert_file();

	return status;
}

static int
test_unlinkat(
	int directory,
	const char *name,
	int flags)
{
	cut_here();
	change_count++;
	if (unlink_hook != NULL)
		unlink_hook();
	if (ignore_unlink)
		return 0;

	return unlinkat(directory, name, flags);
}

static int
test_renameat(
	int from_directory,
	const char *from,
	int to_directory,
	const char *to)
{
	cut_here();
	change_count++;
	note('R');
	if (rename_hook != NULL)
		rename_hook();
	if (rename_fail) {
		errno = EIO;
		return -1;
	}

	return renameat(from_directory, from, to_directory, to);
}

/* The test's files need not reach the disk. */
static void
test_sync(
	void)
{
	cut_here();
	note('S');
}

static int
test_fstatvfs(
	int descriptor,
	struct statvfs *information)
{
	(void)descriptor;
	if (statvfs_fail) {
		errno = EIO;
		return -1;
	}
	memset(information, 0, sizeof(*information));
	information->f_bsize = 4096;
	information->f_frsize = 4096;
	information->f_bavail = free_clusters;
	information->f_bfree = free_clusters;
	return 0;
}

static struct dirent *
test_readdir(
	DIR *stream)
{
	if (readdir_fail) {
		errno = EIO;
		return NULL;
	}

	return readdir(stream);
}

static void
test_syslog(
	int priority,
	const char *format,
	...)
{
	va_list arguments;
	size_t used;

	(void)priority;
	used = strlen(log_text);
	va_start(arguments, format);
	vsnprintf(log_text + used, sizeof(log_text) - used, format, arguments);
	va_end(arguments);
	used = strlen(log_text);
	if (used + 1 < sizeof(log_text)) {
		log_text[used] = '\n';
		log_text[used + 1] = '\0';
	}
}

static void
reset_hooks(
	void)
{
	call_count = 0;
	cut_at = 0;
	cut_half = 0;
	change_count = 0;
	fsync_count = 0;
	fsync_fail_at = 0;
	corrupt_write = 0;
	write_count = 0;
	write_fail_at = 0;
	corrupt_write_at = 0;
	free_clusters = 1048576;
	statvfs_fail = 0;
	ignore_unlink = 0;
	readdir_fail = 0;
	open_fail_name = NULL;
	open_fail_error = EIO;
	rename_fail = 0;
	rename_hook = NULL;
	events[0] = '\0';
	revert_on = 0;
	log_text[0] = '\0';
	unlink_hook = NULL;
}

/* The text of a token; NULL for a file that is not there. */
static const char *
token_text(
	enum token token)
{
	static char half[TEXT_SIZE];

	switch (token) {
	case T_OLD:
		return OLD_TEXT;
	case T_NEW:
		return NEW_TEXT;
	case T_BEFORE:
		return BEFORE_TEXT;
	case T_BROKEN:
		return BROKEN_TEXT;
	case T_HALF:
		strcpy(half, NEW_TEXT);
		half[strlen(NEW_TEXT) / 2] = '\0';
		return half;
	default:
		return NULL;
	}
}

static void
mark_text_of(
	const char *trial,
	char *text)
{
	zbl_boot_mark_text(zbl_boot_hash(trial, strlen(trial)), text);
	text[ZBL_BOOT_MARK_LENGTH] = '\0';
}

static void
put_file(
	const char *directory,
	const char *name,
	const char *text)
{
	char path[PATH_MAX];
	FILE *file;

	snprintf(path, sizeof(path), "%s/%s", directory, name);
	file = fopen(path, "w");
	if (file == NULL) {
		perror(path);
		exit(1);
	}
	fputs(text, file);
	fclose(file);
}

/* A new empty directory of its own. */
static void
new_directory(
	char *directory,
	size_t size)
{
	directory_count++;
	snprintf(directory, size, "%s/v%05u", work_root, directory_count);
	if (mkdir(directory, 0755) != 0) {
		perror(directory);
		exit(1);
	}
}

/* A volume holding a state, its names in capitals when upper is set. */
static void
make_volume(
	const struct test_state *state,
	int upper,
	char *directory,
	size_t size)
{
	char mark[ZBL_BOOT_MARK_LENGTH + 1];
	const char *trial;

	new_directory(directory, size);
	if (state->zedbsd != T_NONE)
		put_file(directory, upper ? "ZEDBSD.CFG" : "zedbsd.cfg", token_text(state->zedbsd));
	if (state->backup != T_NONE)
		put_file(directory, upper ? "ZEDBSD.BAK" : "zedbsd.bak", token_text(state->backup));
	if (state->trial != T_NONE)
		put_file(directory, upper ? "ZEDTRY.CFG" : "zedtry.cfg", token_text(state->trial));

	trial = token_text(state->trial);
	if (trial == NULL)
		trial = NEW_TEXT;
	switch (state->mark) {
	case M_MATCH:
		mark_text_of(trial, mark);
		put_file(directory, upper ? "ZEDTRY.OK" : "zedtry.ok", mark);
		break;
	case M_OTHER:
		mark_text_of(OLD_TEXT "x", mark);
		put_file(directory, upper ? "ZEDTRY.OK" : "zedtry.ok", mark);
		break;
	case M_TORN:
		put_file(directory, upper ? "ZEDTRY.OK" : "zedtry.ok", "0123");
		break;
	default:
		break;
	}
}

/*
 * Reads the file of that name in any case.  Returns how many names match and
 * gives the text of the first; a count above one is a duplicate.
 */
static unsigned
get_file(
	const char *directory,
	const char *name,
	char *text,
	size_t size)
{
	char path[PATH_MAX];
	DIR *stream;
	struct dirent *entry;
	unsigned count;
	FILE *file;
	size_t length;

	count = 0;
	text[0] = '\0';
	stream = opendir(directory);
	if (stream == NULL) {
		perror(directory);
		exit(1);
	}
	for (;;) {
		entry = readdir(stream);
		if (entry == NULL)
			break;
		if (strcasecmp(entry->d_name, name) != 0)
			continue;
		count++;
		if (count > 1)
			continue;
		snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
		file = fopen(path, "r");
		if (file == NULL) {
			perror(path);
			exit(1);
		}
		length = fread(text, 1, size - 1, file);
		text[length] = '\0';
		fclose(file);
	}
	closedir(stream);
	return count;
}

/* Checks one file against a token: absent, or its whole text, under one name. */
static void
check_file(
	const char *what,
	const char *directory,
	const char *name,
	const char *expected)
{
	char text[TEXT_SIZE];
	unsigned count;

	count = get_file(directory, name, text, sizeof(text));
	if (expected == NULL) {
		check(count == 0, "%s: %s should be absent (%u)", what, name, count);
		return;
	}
	check(count == 1, "%s: %s has %u names", what, name, count);
	check(strcmp(text, expected) == 0, "%s: %s holds \"%s\"", what, name, text);
}

static void
check_volume(
	const char *what,
	const char *directory,
	const struct test_state *state)
{
	char mark[ZBL_BOOT_MARK_LENGTH + 1];
	const char *trial;

	check_file(what, directory, "zedbsd.cfg", token_text(state->zedbsd));
	check_file(what, directory, "zedbsd.bak", token_text(state->backup));
	check_file(what, directory, "zedtry.cfg", token_text(state->trial));
	trial = token_text(state->trial);
	if (trial == NULL)
		trial = NEW_TEXT;
	switch (state->mark) {
	case M_MATCH:
		mark_text_of(trial, mark);
		check_file(what, directory, "zedtry.ok", mark);
		break;
	case M_OTHER:
		mark_text_of(OLD_TEXT "x", mark);
		check_file(what, directory, "zedtry.ok", mark);
		break;
	case M_TORN:
		check_file(what, directory, "zedtry.ok", "0123");
		break;
	default:
		check_file(what, directory, "zedtry.ok", NULL);
		break;
	}
}

/* Checks that no two names differ only in the case of their letters. */
static void
check_no_twins(
	const char *what,
	const char *directory)
{
	static const char *const names[] = { "zedbsd.cfg", "zedbsd.bak", "zedtry.cfg", "zedtry.ok", "zedbsd.bad", "zedbak.tmp" };
	char text[TEXT_SIZE];
	unsigned index;

	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++)
		check(get_file(directory, names[index], text, sizeof(text)) <= 1, "%s: two names for %s", what, names[index]);
}

/* The state of one file as the loader sees it. */
static enum zbl_boot_file_state
seen_as(
	const char *directory,
	const char *name,
	char *text,
	size_t size)
{
	static struct zbl_config_workspace workspace;
	struct zbl_config_report report;
	int usable;

	if (get_file(directory, name, text, size) == 0)
		return ZBL_BOOT_FILE_ABSENT;
	usable = zbl_config_check(text, strlen(text), ZBL_CONFIG_FOR_BOOT, "0000-0000", &workspace, &report);
	if (usable)
		return ZBL_BOOT_FILE_GOOD;
	return ZBL_BOOT_FILE_REJECTED;
}

/* The text of the configuration the loader would boot, "" for none. */
static void
loader_choice(
	const char *directory,
	char *chosen,
	size_t size)
{
	struct zbl_boot_files files;
	struct zbl_boot_choice choice;
	char zedbsd[TEXT_SIZE];
	char backup[TEXT_SIZE];
	char trial[TEXT_SIZE];
	char mark[TEXT_SIZE];
	uint64_t hash;
	int parsed;

	memset(&files, 0, sizeof(files));
	files.zedbsd = seen_as(directory, "zedbsd.cfg", zedbsd, sizeof(zedbsd));
	files.backup = seen_as(directory, "zedbsd.bak", backup, sizeof(backup));
	files.trial = seen_as(directory, "zedtry.cfg", trial, sizeof(trial));
	files.mark = ZBL_BOOT_FILE_ABSENT;
	if (get_file(directory, "zedtry.ok", mark, sizeof(mark)) != 0) {
		parsed = zbl_boot_mark_parse(mark, strlen(mark), &hash);
		files.mark = parsed ? ZBL_BOOT_FILE_GOOD : ZBL_BOOT_FILE_REJECTED;
		if (parsed && files.trial == ZBL_BOOT_FILE_GOOD && hash == zbl_boot_hash(trial, strlen(trial)))
			files.mark_names_trial = 1;
	}
	if (files.zedbsd == ZBL_BOOT_FILE_GOOD && files.trial == ZBL_BOOT_FILE_GOOD && strcmp(zedbsd, trial) == 0)
		files.zedbsd_is_trial = 1;
	if (files.backup == ZBL_BOOT_FILE_GOOD && files.zedbsd == ZBL_BOOT_FILE_GOOD && strcmp(backup, zedbsd) == 0)
		files.backup_is_zedbsd = 1;

	zbl_boot_choose(&files, &choice);
	chosen[0] = '\0';
	if (choice.source == ZBL_BOOT_SOURCE_ZEDBSD)
		snprintf(chosen, size, "%s", zedbsd);
	if (choice.source == ZBL_BOOT_SOURCE_BACKUP)
		snprintf(chosen, size, "%s", backup);
	if (choice.source == ZBL_BOOT_SOURCE_TRIAL)
		snprintf(chosen, size, "%s", trial);
}

static void
open_volume(
	const char *directory,
	struct confirm_volume *volume)
{
	volume->directory = open(directory, O_RDONLY | O_DIRECTORY);
	volume->lock = -1;
	if (volume->directory < 0) {
		perror(directory);
		exit(1);
	}
}

static int
answer_reached(
	void *context)
{
	(void)context;
	waits_counted++;
	return 1;
}

static int
answer_unknown(
	void *context)
{
	(void)context;
	waits_counted++;
	return -1;
}

/* Runs the steps on a directory with the given facts. */
static int
run_on(
	const char *directory,
	int booted,
	int (*callback)(void *),
	enum confirm_end *end)
{
	struct confirm_volume volume;
	int error;

	open_volume(directory, &volume);
	error = confirm_run(&volume, booted, callback, NULL, end);
	close(volume.directory);
	return error;
}

/*
 * Runs the steps in a child that stops before the n-th counted call, halfway
 * through a write when half is set.  Returns 1 when it was stopped.
 */
static int
run_cut(
	const char *directory,
	int booted,
	long n,
	int half)
{
	struct confirm_volume volume;
	enum confirm_end end;
	pid_t child;
	int status;

	fflush(stdout);
	child = fork();
	if (child < 0) {
		perror("fork");
		exit(1);
	}
	if (child == 0) {
		reset_hooks();
		cut_at = n;
		cut_half = half;
		open_volume(directory, &volume);
		(void)confirm_run(&volume, booted, answer_reached, NULL, &end);
		_exit(0);
	}
	if (waitpid(child, &status, 0) != child) {
		perror("waitpid");
		exit(1);
	}
	if (WIFEXITED(status) && WEXITSTATUS(status) == CUT_STATUS)
		return 1;
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
		return 0;
	check(0, "a run ended with status %x", status);
	return 0;
}

static const struct test_case cases[] = {
	{ "usual start", { T_OLD, T_BEFORE, T_NONE, M_NONE }, 0, { T_OLD, T_BEFORE, T_NONE, M_NONE }, CONFIRM_NOTHING },
	{ "usual start without backup", { T_OLD, T_NONE, T_NONE, M_NONE }, 0, { T_OLD, T_NONE, T_NONE, M_NONE }, CONFIRM_NOTHING },
	{ "trial reached the login", { T_OLD, T_BEFORE, T_NEW, M_NONE }, 1, { T_NEW, T_OLD, T_NONE, M_NONE }, CONFIRM_KEPT },
	{ "trial not what started", { T_OLD, T_BEFORE, T_NEW, M_NONE }, 0, { T_OLD, T_BEFORE, T_NONE, M_NONE }, CONFIRM_DISCARDED },
	{ "trial without a backup yet", { T_OLD, T_NONE, T_NEW, M_NONE }, 1, { T_NEW, T_OLD, T_NONE, M_NONE }, CONFIRM_KEPT },
	{ "broken backup replaced", { T_OLD, T_BROKEN, T_NEW, M_NONE }, 1, { T_NEW, T_OLD, T_NONE, M_NONE }, CONFIRM_KEPT },
	{ "broken usual file, backup kept", { T_BROKEN, T_BEFORE, T_NEW, M_NONE }, 1, { T_NEW, T_BEFORE, T_NONE, M_NONE }, CONFIRM_KEPT },
	{ "no usual file", { T_NONE, T_BEFORE, T_NEW, M_NONE }, 1, { T_NEW, T_BEFORE, T_NONE, M_NONE }, CONFIRM_KEPT },
	{ "nothing but the trial", { T_NONE, T_NONE, T_NEW, M_NONE }, 1, { T_NEW, T_NONE, T_NONE, M_NONE }, CONFIRM_KEPT },
	{ "broken trial dropped", { T_OLD, T_BEFORE, T_BROKEN, M_NONE }, 1, { T_OLD, T_BEFORE, T_NONE, M_NONE }, CONFIRM_DISCARDED },
	{ "committed, copy pending", { T_OLD, T_OLD, T_NEW, M_MATCH }, 1, { T_NEW, T_OLD, T_NONE, M_NONE }, CONFIRM_KEPT },
	{ "committed, usual file half written", { T_HALF, T_OLD, T_NEW, M_MATCH }, 0, { T_NEW, T_OLD, T_NONE, M_NONE }, CONFIRM_KEPT },
	{ "committed, copy done", { T_NEW, T_OLD, T_NEW, M_MATCH }, 0, { T_NEW, T_OLD, T_NONE, M_NONE }, CONFIRM_KEPT },
	{ "torn mark", { T_OLD, T_BEFORE, T_NEW, M_TORN }, 1, { T_NEW, T_OLD, T_NONE, M_NONE }, CONFIRM_KEPT },
	{ "mark without a trial", { T_OLD, T_BEFORE, T_NONE, M_MATCH }, 0, { T_OLD, T_BEFORE, T_NONE, M_NONE }, CONFIRM_NOTHING },
	{ "torn mark without a trial", { T_NONE, T_BEFORE, T_NONE, M_TORN }, 0, { T_NONE, T_BEFORE, T_NONE, M_NONE }, CONFIRM_NOTHING },
	{ "mark of another trial", { T_OLD, T_BEFORE, T_NEW, M_OTHER }, 0, { T_OLD, T_BEFORE, T_NONE, M_NONE }, CONFIRM_DISCARDED },
	{ "trial already the usual file", { T_NEW, T_OLD, T_NEW, M_NONE }, 0, { T_NEW, T_OLD, T_NONE, M_NONE }, CONFIRM_KEPT },
	{ "both broken", { T_BROKEN, T_BEFORE, T_BROKEN, M_NONE }, 1, { T_BROKEN, T_BEFORE, T_NONE, M_NONE }, CONFIRM_DISCARDED },
	{ "mark of a broken trial", { T_HALF, T_OLD, T_BROKEN, M_MATCH }, 1, { T_HALF, T_OLD, T_NONE, M_NONE }, CONFIRM_DISCARDED },
	{ "trial not started, no backup", { T_OLD, T_NONE, T_NEW, M_NONE }, 0, { T_OLD, T_NONE, T_NONE, M_NONE }, CONFIRM_DISCARDED },
	{ "broken usual file alone", { T_BROKEN, T_BEFORE, T_NONE, M_NONE }, 1, { T_BROKEN, T_BEFORE, T_NONE, M_NONE }, CONFIRM_NOTHING },
	{ "broken usual and backup", { T_BROKEN, T_BROKEN, T_NEW, M_NONE }, 1, { T_NEW, T_BROKEN, T_NONE, M_NONE }, CONFIRM_KEPT },
	{ "backup already the usual file", { T_OLD, T_OLD, T_NEW, M_NONE }, 1, { T_NEW, T_OLD, T_NONE, M_NONE }, CONFIRM_KEPT },
};

/* The cases that replace an unusable usual file, which keeps it as zedbsd.bad. */
static const char *
broken_kept_by(
	const char *name)
{
	if (strcmp(name, "broken usual file, backup kept") == 0 ||
	    strcmp(name, "broken usual and backup") == 0)
		return BROKEN_TEXT;
	return NULL;
}

/* (a) and (c): the files a run leaves and how it says it ended. */
static void
test_table(
	int upper)
{
	const struct test_case *entry;
	char directory[PATH_MAX];
	char what[128];
	enum confirm_end end;
	size_t index;
	int error;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		entry = &cases[index];
		reset_hooks();
		make_volume(&entry->before, upper, directory, sizeof(directory));
		snprintf(what, sizeof(what), "%s%s", entry->name, upper ? " (capitals)" : "");
		error = run_on(directory, entry->booted, answer_reached, &end);
		check(error == 0, "%s: error %d, log %s", what, error, log_text);
		check(end == entry->end, "%s: ended %d, expected %d", what, (int)end, (int)entry->end);
		check_volume(what, directory, &entry->after);
		check_file(what, directory, "zedbsd.bad", broken_kept_by(entry->name));
		check_no_twins(what, directory);
	}
}

/* A start the cut test begins from, and what keeping the trial leaves. */
struct cut_start {
	const char *name;
	struct test_state before;
	enum token usual_after;
	enum token backup_after;
	enum token chosen_before;
};

static const struct cut_start cut_starts[] = {
	{ "usual with backup", { T_OLD, T_BEFORE, T_NEW, M_NONE }, T_NEW, T_OLD, T_OLD },
	{ "usual without backup", { T_OLD, T_NONE, T_NEW, M_NONE }, T_NEW, T_OLD, T_OLD },
	{ "broken usual file", { T_BROKEN, T_BEFORE, T_NEW, M_NONE }, T_NEW, T_BEFORE, T_BEFORE },
};

/* Checks that what the loader would start is the old or the new, whole. */
static void
check_choice(
	const char *what,
	const char *directory,
	enum token before)
{
	char chosen[TEXT_SIZE];
	int old_one;
	int new_one;

	loader_choice(directory, chosen, sizeof(chosen));
	old_one = strcmp(chosen, token_text(before)) == 0;
	new_one = strcmp(chosen, NEW_TEXT) == 0;
	check(old_one || new_one, "%s: the loader would start \"%s\"", what, chosen);
}

/*
 * The unusable usual file is kept whole before the mark stands and before the
 * usual file is written over.
 */
static void
check_kept_first(
	const char *what,
	const char *directory)
{
	char usual[TEXT_SIZE];
	char mark[TEXT_SIZE];
	uint64_t hash;
	int marked;

	(void)get_file(directory, "zedbsd.cfg", usual, sizeof(usual));
	marked = 0;
	if (get_file(directory, "zedtry.ok", mark, sizeof(mark)) != 0)
		marked = zbl_boot_mark_parse(mark, strlen(mark), &hash);
	if (marked || strcmp(usual, BROKEN_TEXT) != 0)
		check_file(what, directory, "zedbsd.bad", BROKEN_TEXT);
}

/* The backup is the one before the run or the one the run makes, never a part of either. */
static void
check_backup_whole(
	const char *what,
	const char *directory,
	enum token before,
	enum token after)
{
	char text[TEXT_SIZE];
	const char *old_text;
	const char *new_text;
	unsigned count;
	int old_one;
	int new_one;

	count = get_file(directory, "zedbsd.bak", text, sizeof(text));
	old_text = token_text(before);
	if (count == 0) {
		check(old_text == NULL, "%s: zedbsd.bak is gone", what);
		return;
	}
	old_one = old_text != NULL && strcmp(text, old_text) == 0;
	new_text = token_text(after);
	new_one = new_text != NULL && strcmp(text, new_text) == 0;
	check(old_one || new_one, "%s: zedbsd.bak holds \"%s\"", what, text);
}

/*
 * (b) and (c): every cut of a confirming run, and of the run after it, leaves
 * a volume the loader starts whole, and a next run finishes the work.
 */
static unsigned
test_cuts(
	int upper)
{
	const struct cut_start *start;
	struct test_state after;
	char directory[PATH_MAX];
	char second[PATH_MAX];
	char third[PATH_MAX];
	char what[160];
	char chosen[TEXT_SIZE];
	char again[TEXT_SIZE];
	enum confirm_end end;
	unsigned cuts;
	size_t index;
	long n;
	long m;
	int half;
	int error;

	cuts = 0;
	for (index = 0; index < sizeof(cut_starts) / sizeof(cut_starts[0]); index++) {
		start = &cut_starts[index];
		after.zedbsd = start->usual_after;
		after.backup = start->backup_after;
		after.trial = T_NONE;
		after.mark = M_NONE;
		for (half = 0; half <= 1; half++) {
			for (n = 1; n < 200; n++) {
				reset_hooks();
				make_volume(&start->before, upper, directory, sizeof(directory));
				if (upper && start->before.zedbsd == T_BROKEN)
					put_file(directory, "ZEDBSD.BAD", "kept before\n");
				if (!run_cut(directory, 1, n, half))
					break;
				cuts++;
				snprintf(what, sizeof(what), "%s cut %ld%s%s", start->name, n, half ? " half" : "", upper ? " capitals" : "");
				check_choice(what, directory, start->chosen_before);
				check_no_twins(what, directory);
				if (start->before.zedbsd == T_BROKEN)
					check_kept_first(what, directory);
				check_backup_whole(what, directory, start->before.backup, start->backup_after);

				/* The same start goes on, as when only the program died. */
				make_volume(&start->before, upper, second, sizeof(second));
				if (upper && start->before.zedbsd == T_BROKEN)
					put_file(second, "ZEDBSD.BAD", "kept before\n");
				(void)run_cut(second, 1, n, half);
				reset_hooks();
				error = run_on(second, 1, answer_reached, &end);
				check(error == 0, "%s: going on: error %d, %s", what, error, log_text);
				check_volume(what, second, &after);
				check_file(what, second, "zedbsd.bad", start->before.zedbsd == T_BROKEN ? BROKEN_TEXT : NULL);
				check_file(what, second, "zedbak.tmp", NULL);
				check_no_twins(what, second);

				/* The next start after a power cut: the trial variable is gone. */
				loader_choice(directory, chosen, sizeof(chosen));
				reset_hooks();
				error = run_on(directory, 0, answer_reached, &end);
				check(error == 0, "%s: next start: error %d, %s", what, error, log_text);
				check_file(what, directory, "zedtry.cfg", NULL);
				check_file(what, directory, "zedtry.ok", NULL);
				check_file(what, directory, "zedbsd.cfg", strcmp(chosen, BEFORE_TEXT) == 0 ? BROKEN_TEXT : chosen);
				loader_choice(directory, again, sizeof(again));
				check(strcmp(again, chosen) == 0, "%s: next start changed what starts", what);

				/* A second cut, during that next run. */
				for (m = 1; m < 200; m++) {
					reset_hooks();
					make_volume(&start->before, upper, third, sizeof(third));
					(void)run_cut(third, 1, n, half);
					loader_choice(third, chosen, sizeof(chosen));
					if (!run_cut(third, 0, m, half))
						break;
					cuts++;
					loader_choice(third, again, sizeof(again));
					check(strcmp(again, chosen) == 0, "%s second cut %ld: what starts changed to \"%s\"", what, m, again);
					reset_hooks();
					error = run_on(third, 0, answer_reached, &end);
					check(error == 0, "%s second cut %ld: error %d, %s", what, m, error, log_text);
					check_file(what, third, "zedtry.cfg", NULL);
					check_file(what, third, "zedtry.ok", NULL);
					loader_choice(third, again, sizeof(again));
					check(strcmp(again, chosen) == 0, "%s second cut %ld: at the end, what starts changed", what, m);
					check_no_twins(what, third);
				}
			}
			check(n < 200, "%s: the cuts did not end", start->name);
		}
	}
	return cuts;
}

/* The log holds a line with the words. */
static int
logged(
	const char *words)
{
	return strstr(log_text, words) != NULL;
}

/* (d): a volume that does not take the writes, and reads that fail. */
static void
test_failures(
	void)
{
	static const struct test_state trial = { T_OLD, T_BEFORE, T_NEW, M_NONE };
	static const struct test_state marked = { T_OLD, T_OLD, T_NEW, M_MATCH };
	char directory[PATH_MAX];
	enum confirm_end end;
	int error;

	/* The backup reverts after each directory sync: the same step comes back. */
	reset_hooks();
	make_volume(&trial, 0, directory, sizeof(directory));
	revert_on = 1;
	snprintf(revert_path, sizeof(revert_path), "%s/zedbsd.bak", directory);
	snprintf(revert_text, sizeof(revert_text), "%s", BEFORE_TEXT);
	error = run_on(directory, 1, answer_reached, &end);
	check(error != 0, "a volume that does not keep the writes: ran to the end");
	check(end != CONFIRM_KEPT, "a volume that does not keep the writes: says kept");
	check(logged("copy-backup"), "the step is not named: %s", log_text);
	revert_on = 0;
	check_choice("reverting volume", directory, T_OLD);
	check_file("reverting volume", directory, "zedbsd.cfg", OLD_TEXT);

	/* A write that stores other bytes is seen by reading back. */
	reset_hooks();
	make_volume(&trial, 0, directory, sizeof(directory));
	corrupt_write = 1;
	error = run_on(directory, 1, answer_reached, &end);
	check(error == EIO, "a corrupting write: error %d", error);
	check(logged("copy-backup"), "the step is not named: %s", log_text);
	check_choice("corrupting write", directory, T_OLD);
	check_file("corrupting write", directory, "zedbsd.cfg", OLD_TEXT);
	check_file("corrupting write", directory, "zedtry.cfg", NEW_TEXT);
	check_file("corrupting write", directory, "zedtry.ok", NULL);
	check_file("corrupting write", directory, "zedbsd.bak", BEFORE_TEXT);
	check_file("corrupting write", directory, "zedbak.tmp", NULL);

	/* A sync that fails ends the run, and what starts is whole. */
	reset_hooks();
	make_volume(&trial, 0, directory, sizeof(directory));
	fsync_fail_at = 1;
	error = run_on(directory, 1, answer_reached, &end);
	check(error == EIO, "a failing sync: error %d", error);
	check_choice("failing sync", directory, T_OLD);
	check_file("failing sync", directory, "zedtry.ok", NULL);
	check_file("failing sync", directory, "zedbsd.bak", BEFORE_TEXT);
	check_file("failing sync", directory, "zedbak.tmp", NULL);

	/* The mark's sync fails after the backup: the mark may or may not stand. */
	reset_hooks();
	make_volume(&trial, 0, directory, sizeof(directory));
	fsync_fail_at = 4;
	error = run_on(directory, 1, answer_reached, &end);
	check(error == EIO, "a failing sync of the mark: error %d", error);
	check(logged("write-mark"), "the step is not named: %s", log_text);
	check_choice("failing sync of the mark", directory, T_OLD);
	check_file("failing sync of the mark", directory, "zedbsd.bak", OLD_TEXT);

	/* A removal that does nothing is reported, not repeated for ever. */
	reset_hooks();
	make_volume(&marked, 0, directory, sizeof(directory));
	ignore_unlink = 1;
	error = run_on(directory, 1, answer_reached, &end);
	check(error != 0, "a removal that does nothing: ran to the end");
	check(logged("remove-mark"), "the step is not named: %s", log_text);

	/* A directory that cannot be read: nothing is changed. */
	reset_hooks();
	make_volume(&trial, 0, directory, sizeof(directory));
	readdir_fail = 1;
	error = run_on(directory, 1, answer_reached, &end);
	check(error == EIO, "an unreadable directory: error %d", error);
	check(end == CONFIRM_STOPPED, "an unreadable directory: ended %d", (int)end);
	check(change_count == 0, "an unreadable directory: %ld changes", change_count);
	readdir_fail = 0;
	check_volume("unreadable directory", directory, &trial);

	/* A trial that cannot be read: nothing is changed, and it is named. */
	reset_hooks();
	make_volume(&trial, 0, directory, sizeof(directory));
	open_fail_name = "zedtry.cfg";
	error = run_on(directory, 1, answer_reached, &end);
	check(error == 0 && end == CONFIRM_STOPPED, "an unreadable trial: error %d end %d", error, (int)end);
	check(change_count == 0, "an unreadable trial: %ld changes", change_count);
	check(logged("zedtry.cfg"), "the file is not named: %s", log_text);
	open_fail_name = NULL;
	check_volume("unreadable trial", directory, &trial);

	/* A mark that cannot be read: the same. */
	reset_hooks();
	make_volume(&marked, 0, directory, sizeof(directory));
	open_fail_name = "zedtry.ok";
	error = run_on(directory, 1, answer_reached, &end);
	check(error == 0 && end == CONFIRM_STOPPED, "an unreadable mark: error %d end %d", error, (int)end);
	check(change_count == 0, "an unreadable mark: %ld changes", change_count);
	open_fail_name = NULL;
	check_volume("unreadable mark", directory, &marked);

	/* A backup that cannot be read is not written over. */
	reset_hooks();
	make_volume(&trial, 0, directory, sizeof(directory));
	open_fail_name = "zedbsd.bak";
	error = run_on(directory, 1, answer_reached, &end);
	check(error == 0 && end == CONFIRM_STOPPED, "an unreadable backup: error %d end %d", error, (int)end);
	check(change_count == 0, "an unreadable backup: %ld changes", change_count);
	open_fail_name = NULL;
	check_volume("unreadable backup", directory, &trial);
}

/* The bytes of a file too long to be a configuration, of the given size. */
static unsigned char *
long_bytes(
	size_t size)
{
	static unsigned char bytes[65537];
	size_t index;

	for (index = 0; index < size; index++)
		bytes[index] = (unsigned char)(index * 31U + 7U);
	return bytes;
}

static void
put_bytes(
	const char *directory,
	const char *name,
	const void *bytes,
	size_t size)
{
	char path[PATH_MAX];
	FILE *file;

	snprintf(path, sizeof(path), "%s/%s", directory, name);
	file = fopen(path, "w");
	if (file == NULL || fwrite(bytes, 1, size, file) != size) {
		perror(path);
		exit(1);
	}
	fclose(file);
}

/* Checks that the one file of that name, in any case, holds these bytes. */
static void
check_bytes(
	const char *what,
	const char *directory,
	const char *name,
	const void *bytes,
	size_t size)
{
	static unsigned char found[65540];
	char path[PATH_MAX];
	DIR *stream;
	struct dirent *entry;
	unsigned count;
	size_t length;
	FILE *file;

	count = 0;
	length = 0;
	stream = opendir(directory);
	if (stream == NULL) {
		perror(directory);
		exit(1);
	}
	for (;;) {
		entry = readdir(stream);
		if (entry == NULL)
			break;
		if (strcasecmp(entry->d_name, name) != 0)
			continue;
		count++;
		snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
		file = fopen(path, "r");
		if (file == NULL) {
			perror(path);
			exit(1);
		}
		length = fread(found, 1, sizeof(found), file);
		fclose(file);
	}
	closedir(stream);
	check(count == 1, "%s: %s has %u names", what, name, count);
	check(length == size, "%s: %s has %zu bytes, expected %zu", what, name, length, size);
	check(length != size || memcmp(found, bytes, size) == 0, "%s: %s holds other bytes", what, name);
}

/* How many times the log holds the words. */
static unsigned
logged_count(
	const char *words)
{
	const char *at;
	unsigned count;

	count = 0;
	at = strstr(log_text, words);
	while (at != NULL) {
		count++;
		at = strstr(at + 1, words);
	}
	return count;
}

/* A volume with an unusable usual file and a new trial; the backup is optional. */
static void
make_broken_volume(
	const void *usual,
	size_t size,
	int backup,
	int upper,
	char *directory,
	size_t length)
{
	struct test_state state = { T_NONE, T_NONE, T_NEW, M_NONE };

	if (backup)
		state.backup = T_BEFORE;
	make_volume(&state, upper, directory, length);
	put_bytes(directory, upper ? "ZEDBSD.CFG" : "zedbsd.cfg", usual, size);
}

/* The confirmation went through and the unusable file was kept, byte for byte. */
static void
kept_case(
	const char *what,
	const void *usual,
	size_t size,
	int backup,
	int upper,
	const char *before)
{
	char directory[PATH_MAX];
	enum confirm_end end;
	int error;

	make_broken_volume(usual, size, backup, upper, directory, sizeof(directory));
	if (before != NULL)
		put_file(directory, upper ? "ZEDBSD.BAD" : "zedbsd.bad", before);
	error = run_on(directory, 1, answer_reached, &end);
	check(error == 0 && end == CONFIRM_KEPT, "%s: error %d end %d, %s", what, error, (int)end, log_text);
	check_file(what, directory, "zedbsd.cfg", NEW_TEXT);
	check_file(what, directory, "zedbsd.bak", backup ? BEFORE_TEXT : NULL);
	check_file(what, directory, "zedtry.cfg", NULL);
	check_file(what, directory, "zedtry.ok", NULL);
	check_bytes(what, directory, "zedbsd.bad", usual, size);
	check_no_twins(what, directory);
	check(logged("the unusable zedbsd.cfg was kept as zedbsd.bad"), "%s: not logged: %s", what, log_text);
}

/*
 * The confirmation went through, the failure to keep the file was logged once,
 * and zedbsd.bad is left as expected (NULL for absent).
 */
static void
unkept_case(
	const char *what,
	const char *directory,
	const char *expected)
{
	enum confirm_end end;
	int error;

	error = run_on(directory, 1, answer_reached, &end);
	check(error == 0 && end == CONFIRM_KEPT, "%s: error %d end %d, %s", what, error, (int)end, log_text);
	check_file(what, directory, "zedbsd.cfg", NEW_TEXT);
	check_file(what, directory, "zedbsd.bak", BEFORE_TEXT);
	check_file(what, directory, "zedtry.cfg", NULL);
	check_file(what, directory, "zedtry.ok", NULL);
	check_file(what, directory, "zedbsd.bad", expected);
	check(logged_count("the unusable zedbsd.cfg could not be kept as zedbsd.bad: ") == 1, "%s: logged: %s", what, log_text);
}

/* A replaced usual file that cannot be used is kept as zedbsd.bad. */
static void
test_broken(
	void)
{
	static const struct test_state marked = { T_BROKEN, T_OLD, T_NEW, M_MATCH };
	static const struct test_state good = { T_OLD, T_BEFORE, T_NEW, M_NONE };
	static const struct test_state other = { T_BROKEN, T_BEFORE, T_NEW, M_NONE };
	char directory[PATH_MAX];
	unsigned char *bytes;
	enum confirm_end end;
	int error;
	int backup;
	int at;

	/* (a) With and without a backup, short and long, over an old zedbsd.bad. */
	for (backup = 0; backup <= 1; backup++) {
		reset_hooks();
		kept_case("short", BROKEN_TEXT, strlen(BROKEN_TEXT), backup, 0, NULL);
		reset_hooks();
		kept_case("over an old one", BROKEN_TEXT, strlen(BROKEN_TEXT), backup, 0, "kept before\n");
		bytes = long_bytes(5000);
		reset_hooks();
		kept_case("5000 bytes", bytes, 5000, backup, 0, NULL);
		bytes = long_bytes(65536);
		reset_hooks();
		kept_case("65536 bytes", bytes, 65536, backup, 0, NULL);
	}

	/* (d) Only capitals: the one file is replaced under its name. */
	reset_hooks();
	kept_case("capitals", BROKEN_TEXT, strlen(BROKEN_TEXT), 1, 1, "kept before\n");

	/* (b) One byte too long: nothing is copied, and an old one is left. */
	bytes = long_bytes(65537);
	reset_hooks();
	make_broken_volume(bytes, 65537, 1, 0, directory, sizeof(directory));
	unkept_case("65537 bytes", directory, NULL);
	reset_hooks();
	make_broken_volume(bytes, 65537, 1, 0, directory, sizeof(directory));
	put_file(directory, "zedbsd.bad", "kept before\n");
	unkept_case("65537 bytes, an old one", directory, "kept before\n");

	/* The copy and the new mark and usual file need one and two clusters. */
	reset_hooks();
	make_broken_volume(BROKEN_TEXT, strlen(BROKEN_TEXT), 1, 0, directory, sizeof(directory));
	free_clusters = 2;
	unkept_case("too little room", directory, NULL);
	reset_hooks();
	make_broken_volume(BROKEN_TEXT, strlen(BROKEN_TEXT), 1, 0, directory, sizeof(directory));
	free_clusters = 3;
	error = run_on(directory, 1, answer_reached, &end);
	check(error == 0 && end == CONFIRM_KEPT, "just enough room: error %d end %d", error, (int)end);
	check_file("just enough room", directory, "zedbsd.bad", BROKEN_TEXT);
	reset_hooks();
	make_broken_volume(BROKEN_TEXT, strlen(BROKEN_TEXT), 1, 0, directory, sizeof(directory));
	put_file(directory, "zedbsd.bad", "kept before\n");
	free_clusters = 2;
	error = run_on(directory, 1, answer_reached, &end);
	check(error == 0 && end == CONFIRM_KEPT, "room of the old one: error %d end %d", error, (int)end);
	check_file("room of the old one", directory, "zedbsd.bad", BROKEN_TEXT);
	reset_hooks();
	make_broken_volume(BROKEN_TEXT, strlen(BROKEN_TEXT), 1, 0, directory, sizeof(directory));
	put_file(directory, "zedbsd.bad", "kept before\n");
	free_clusters = 1;
	unkept_case("too little room with an old one", directory, "kept before\n");
	reset_hooks();
	make_broken_volume(BROKEN_TEXT, strlen(BROKEN_TEXT), 1, 0, directory, sizeof(directory));
	statvfs_fail = 1;
	unkept_case("room unknown", directory, NULL);

	/* A write or a sync that fails leaves no half of it. */
	reset_hooks();
	make_broken_volume(BROKEN_TEXT, strlen(BROKEN_TEXT), 1, 0, directory, sizeof(directory));
	write_fail_at = 1;
	unkept_case("a full volume", directory, NULL);
	for (at = 1; at <= 2; at++) {
		reset_hooks();
		make_broken_volume(BROKEN_TEXT, strlen(BROKEN_TEXT), 1, 0, directory, sizeof(directory));
		fsync_fail_at = at;
		unkept_case(at == 1 ? "a failing sync of the copy" : "a failing sync of its entry", directory, NULL);
	}
	reset_hooks();
	make_broken_volume(BROKEN_TEXT, strlen(BROKEN_TEXT), 1, 0, directory, sizeof(directory));
	corrupt_write_at = 1;
	unkept_case("a corrupting write", directory, NULL);
	reset_hooks();
	make_broken_volume(BROKEN_TEXT, strlen(BROKEN_TEXT), 1, 0, directory, sizeof(directory));
	open_fail_name = "zedbsd.bad";
	unkept_case("a copy that cannot be opened", directory, NULL);
	open_fail_name = NULL;

	/* (c) A good usual file, a start without the trial and a committed one keep nothing. */
	reset_hooks();
	make_volume(&good, 0, directory, sizeof(directory));
	put_file(directory, "zedbsd.bad", "kept before\n");
	error = run_on(directory, 1, answer_reached, &end);
	check(error == 0 && end == CONFIRM_KEPT, "a good usual file: error %d end %d", error, (int)end);
	check_file("a good usual file", directory, "zedbsd.bad", "kept before\n");
	reset_hooks();
	make_volume(&other, 0, directory, sizeof(directory));
	put_file(directory, "zedbsd.bad", "kept before\n");
	error = run_on(directory, 0, answer_reached, &end);
	check(error == 0 && end == CONFIRM_DISCARDED, "another start: error %d end %d", error, (int)end);
	check_file("another start", directory, "zedbsd.bad", "kept before\n");
	reset_hooks();
	make_volume(&marked, 0, directory, sizeof(directory));
	put_file(directory, "zedbsd.bad", "kept before\n");
	error = run_on(directory, 0, answer_reached, &end);
	check(error == 0 && end == CONFIRM_KEPT, "a committed trial: error %d end %d", error, (int)end);
	check_file("a committed trial", directory, "zedbsd.bad", "kept before\n");
	check_file("a committed trial", directory, "zedbsd.cfg", NEW_TEXT);
}

/* (e) A backup that cannot be written leaves the usual file as it was. */
static void
test_full_backup(
	void)
{
	static const struct test_state with = { T_OLD, T_BEFORE, T_NEW, M_NONE };
	static const struct test_state without = { T_OLD, T_NONE, T_NEW, M_NONE };
	const struct test_state *states[] = { &with, &without };
	char directory[PATH_MAX];
	enum confirm_end end;
	unsigned index;
	int error;

	for (index = 0; index < 2; index++) {
		reset_hooks();
		make_volume(states[index], 0, directory, sizeof(directory));
		write_fail_at = 1;
		error = run_on(directory, 1, answer_reached, &end);
		check(error == ENOSPC, "a full volume at the backup: error %d", error);
		check_file("a full volume at the backup", directory, "zedbsd.cfg", OLD_TEXT);
		check_file("a full volume at the backup", directory, "zedtry.cfg", NEW_TEXT);
		check_file("a full volume at the backup", directory, "zedtry.ok", NULL);
		check_file("a full volume at the backup", directory, "zedbsd.bak", index == 0 ? BEFORE_TEXT : NULL);
		check_file("a full volume at the backup", directory, "zedbak.tmp", NULL);
	}
}

/* The backup is written under a second name and takes its own name only when whole. */
static void
test_backup_replace(
	void)
{
	static const struct test_state with = { T_OLD, T_BEFORE, T_NEW, M_NONE };
	static const struct test_state kept = { T_NEW, T_OLD, T_NONE, M_NONE };
	char directory[PATH_MAX];
	char junk[TEXT_SIZE];
	enum confirm_end end;
	int upper;
	int error;

	/* A rename that fails keeps the backup, whatever the case of its name. */
	for (upper = 0; upper <= 1; upper++) {
		reset_hooks();
		make_volume(&with, upper, directory, sizeof(directory));
		rename_fail = 1;
		error = run_on(directory, 1, answer_reached, &end);
		check(error == EIO, "a failing rename: error %d", error);
		check(logged("copy-backup"), "the step is not named: %s", log_text);
		check_file("a failing rename", directory, "zedbsd.bak", BEFORE_TEXT);
		check_file("a failing rename", directory, "zedbak.tmp", NULL);
		check_file("a failing rename", directory, "zedbsd.cfg", OLD_TEXT);
		check_file("a failing rename", directory, "zedtry.cfg", NEW_TEXT);
		check_file("a failing rename", directory, "zedtry.ok", NULL);
		check_no_twins("a failing rename", directory);
	}

	/* A second file an earlier run left, longer than the new one, is written over. */
	memset(junk, 'x', sizeof(junk) - 1);
	junk[sizeof(junk) - 1] = '\0';
	for (upper = 0; upper <= 1; upper++) {
		reset_hooks();
		make_volume(&with, upper, directory, sizeof(directory));
		put_file(directory, upper ? "ZEDBAK.TMP" : "zedbak.tmp", junk);
		error = run_on(directory, 1, answer_reached, &end);
		check(error == 0 && end == CONFIRM_KEPT, "a left second file: error %d end %d", error, (int)end);
		check_volume("a left second file", directory, &kept);
		check_file("a left second file", directory, "zedbak.tmp", NULL);
		check_no_twins("a left second file", directory);
	}
}

/* A usual file that is a directory is not copied. */
static void
test_broken_directory(
	void)
{
	static const struct test_state fresh = { T_NONE, T_BEFORE, T_NEW, M_NONE };
	char directory[PATH_MAX];
	char path[PATH_MAX];
	enum confirm_end end;

	reset_hooks();
	make_volume(&fresh, 0, directory, sizeof(directory));
	snprintf(path, sizeof(path), "%s/zedbsd.cfg", directory);
	if (mkdir(path, 0755) != 0) {
		perror(path);
		exit(1);
	}
	(void)run_on(directory, 1, answer_reached, &end);
	check(logged_count("could not be kept as zedbsd.bad: it is not a file") == 1, "a directory: logged: %s", log_text);
	check_file("a directory", directory, "zedbsd.bad", NULL);
}

/* A usual start reads and writes nothing and asks nothing. */
static void
test_usual_start(
	void)
{
	static const struct test_state usual = { T_OLD, T_BEFORE, T_NONE, M_NONE };
	static const struct test_state alone = { T_BROKEN, T_NONE, T_NONE, M_NONE };
	char directory[PATH_MAX];
	enum confirm_end end;
	int error;

	reset_hooks();
	waits_counted = 0;
	make_volume(&usual, 0, directory, sizeof(directory));
	error = run_on(directory, 0, answer_reached, &end);
	check(error == 0 && end == CONFIRM_NOTHING, "a usual start: error %d end %d", error, (int)end);
	check(change_count == 0, "a usual start changes the volume %ld times", change_count);
	check(waits_counted == 0, "a usual start asks for the login");

	reset_hooks();
	make_volume(&alone, 1, directory, sizeof(directory));
	error = run_on(directory, 0, answer_reached, &end);
	check(error == 0 && end == CONFIRM_NOTHING, "a broken usual file: error %d end %d", error, (int)end);
	check(change_count == 0, "a broken usual file is changed");
}

/* (f): when it is not known what started, nothing waits and nothing is dropped. */
static void
test_unknown(
	void)
{
	static const struct test_state fresh = { T_OLD, T_BEFORE, T_NEW, M_NONE };
	static const struct test_state marked = { T_OLD, T_OLD, T_NEW, M_MATCH };
	static const struct test_state done = { T_NEW, T_OLD, T_NEW, M_NONE };
	static const struct test_state finished = { T_NEW, T_OLD, T_NONE, M_NONE };
	char directory[PATH_MAX];
	enum confirm_end end;
	int error;

	reset_hooks();
	make_volume(&fresh, 0, directory, sizeof(directory));
	error = run_on(directory, 1, answer_unknown, &end);
	check(error == 0 && end == CONFIRM_WAITS, "unknown, new trial: error %d end %d", error, (int)end);
	check(change_count == 0, "unknown, new trial: changed");
	check_volume("unknown, new trial", directory, &fresh);

	reset_hooks();
	make_volume(&marked, 0, directory, sizeof(directory));
	error = run_on(directory, 1, answer_unknown, &end);
	check(error == 0 && end == CONFIRM_KEPT, "unknown, committed: error %d end %d", error, (int)end);
	check_volume("unknown, committed", directory, &finished);

	reset_hooks();
	make_volume(&done, 0, directory, sizeof(directory));
	error = run_on(directory, 1, answer_unknown, &end);
	check(error == 0 && end == CONFIRM_KEPT, "unknown, copy done: error %d end %d", error, (int)end);
	check_volume("unknown, copy done", directory, &finished);
}

/* (g): bootconfirm -n. */
static void
test_drop(
	void)
{
	static const struct test_state matched = { T_OLD, T_BEFORE, T_NEW, M_MATCH };
	static const struct test_state broken = { T_BROKEN, T_BEFORE, T_NEW, M_MATCH };
	static const struct test_state fresh = { T_OLD, T_BEFORE, T_NEW, M_NONE };
	static const struct test_state dropped = { T_OLD, T_BEFORE, T_NONE, M_NONE };
	static const struct test_state nothing = { T_OLD, T_BEFORE, T_NONE, M_NONE };
	static const struct test_state torn = { T_BROKEN, T_BEFORE, T_NEW, M_TORN };
	static const struct test_state torn_dropped = { T_BROKEN, T_BEFORE, T_NONE, M_NONE };
	static struct confirm_state state;
	struct confirm_volume volume;
	char directory[PATH_MAX];
	enum confirm_drop_end end;
	long n;
	int error;
	int half;
	pid_t child;
	int status;

	reset_hooks();
	make_volume(&matched, 0, directory, sizeof(directory));
	open_volume(directory, &volume);
	error = confirm_drop(&volume, 0, &state, &end);
	check(error == 0 && end == CONFIRM_DROP_REFUSED, "a committed trial: error %d end %d", error, (int)end);
	check(change_count == 0, "a refused drop changes the volume");
	check(strcmp((const char *)state.zedbsd.text, OLD_TEXT) == 0 && state.zedbsd.size == strlen(OLD_TEXT), "the usual file is not given");
	error = confirm_drop(&volume, 1, &state, &end);
	check(error == 0 && end == CONFIRM_DROPPED, "a forced drop: error %d end %d", error, (int)end);
	close(volume.directory);
	check_volume("forced drop", directory, &dropped);

	reset_hooks();
	make_volume(&broken, 0, directory, sizeof(directory));
	open_volume(directory, &volume);
	error = confirm_drop(&volume, 1, &state, &end);
	check(error == 0 && end == CONFIRM_DROP_BROKEN, "a broken usual file: error %d end %d", error, (int)end);
	check(change_count == 0, "a broken usual file: changed");
	close(volume.directory);
	check_volume("drop with a broken usual file", directory, &broken);

	reset_hooks();
	make_volume(&fresh, 1, directory, sizeof(directory));
	open_volume(directory, &volume);
	error = confirm_drop(&volume, 0, &state, &end);
	check(error == 0 && end == CONFIRM_DROPPED, "a new trial: error %d end %d", error, (int)end);
	close(volume.directory);
	check_volume("drop of a new trial", directory, &dropped);

	reset_hooks();
	make_volume(&torn, 0, directory, sizeof(directory));
	open_volume(directory, &volume);
	error = confirm_drop(&volume, 0, &state, &end);
	check(error == 0 && end == CONFIRM_DROPPED, "a torn mark: error %d end %d", error, (int)end);
	close(volume.directory);
	check_volume("drop of a torn mark", directory, &torn_dropped);

	reset_hooks();
	make_volume(&nothing, 0, directory, sizeof(directory));
	open_volume(directory, &volume);
	error = confirm_drop(&volume, 0, &state, &end);
	check(error == 0 && end == CONFIRM_DROP_NONE, "nothing to drop: error %d end %d", error, (int)end);
	check(change_count == 0, "nothing to drop: changed");
	close(volume.directory);

	reset_hooks();
	make_volume(&matched, 0, directory, sizeof(directory));
	open_volume(directory, &volume);
	readdir_fail = 1;
	error = confirm_drop(&volume, 1, &state, &end);
	check(error == EIO, "an unreadable directory: error %d", error);
	check(change_count == 0, "an unreadable directory: changed");
	readdir_fail = 0;
	close(volume.directory);

	/* Cut anywhere, the mark goes before the trial and what starts is whole. */
	for (half = 0; half <= 1; half++) {
		for (n = 1; n < 100; n++) {
			reset_hooks();
			make_volume(&matched, 0, directory, sizeof(directory));
			fflush(stdout);
			child = fork();
			if (child == 0) {
				cut_at = n;
				cut_half = half;
				open_volume(directory, &volume);
				(void)confirm_drop(&volume, 1, &state, &end);
				_exit(0);
			}
			(void)waitpid(child, &status, 0);
			if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
				break;
			check(WIFEXITED(status) && WEXITSTATUS(status) == CUT_STATUS, "drop cut %ld: status %x", n, status);
			{
				char text[TEXT_SIZE];
				char chosen[TEXT_SIZE];
				unsigned trials;
				unsigned marks;

				trials = get_file(directory, "zedtry.cfg", text, sizeof(text));
				marks = get_file(directory, "zedtry.ok", text, sizeof(text));
				check(trials != 0 || marks == 0, "drop cut %ld: the mark outlived the trial", n);
				loader_choice(directory, chosen, sizeof(chosen));
				check(strcmp(chosen, OLD_TEXT) == 0 || strcmp(chosen, NEW_TEXT) == 0, "drop cut %ld: starts \"%s\"", n, chosen);
			}
			reset_hooks();
			open_volume(directory, &volume);
			error = confirm_drop(&volume, 1, &state, &end);
			check(error == 0, "drop cut %ld: again: error %d", n, error);
			close(volume.directory);
			check_volume("drop after a cut", directory, &dropped);
		}
	}
}

/* bootconfirm -y. */
static void
test_keep(
	void)
{
	static const struct test_state fresh = { T_OLD, T_BEFORE, T_NEW, M_NONE };
	static const struct test_state kept = { T_NEW, T_OLD, T_NONE, M_NONE };
	static const struct test_state none = { T_OLD, T_BEFORE, T_NONE, M_TORN };
	static const struct test_state broken = { T_OLD, T_BEFORE, T_BROKEN, M_NONE };
	struct confirm_volume volume;
	char directory[PATH_MAX];
	enum confirm_end end;
	enum zbl_boot_file_state trial;
	int error;

	reset_hooks();
	waits_counted = 0;
	make_volume(&fresh, 0, directory, sizeof(directory));
	open_volume(directory, &volume);
	error = confirm_keep(&volume, &end, &trial);
	check(error == 0 && end == CONFIRM_KEPT && trial == ZBL_BOOT_FILE_GOOD, "keep: error %d end %d trial %d", error, (int)end, (int)trial);
	close(volume.directory);
	check_volume("keep", directory, &kept);

	reset_hooks();
	make_volume(&none, 0, directory, sizeof(directory));
	open_volume(directory, &volume);
	error = confirm_keep(&volume, &end, &trial);
	check(error == 0 && trial == ZBL_BOOT_FILE_ABSENT, "keep without a trial: error %d trial %d", error, (int)trial);
	check(change_count == 0, "keep without a trial changes the volume");
	close(volume.directory);
	check_volume("keep without a trial", directory, &none);

	reset_hooks();
	make_volume(&broken, 0, directory, sizeof(directory));
	open_volume(directory, &volume);
	error = confirm_keep(&volume, &end, &trial);
	check(error == 0 && trial == ZBL_BOOT_FILE_REJECTED, "keep of a broken trial: error %d trial %d", error, (int)trial);
	check(change_count == 0, "keep of a broken trial changes the volume");
	close(volume.directory);
	check_volume("keep of a broken trial", directory, &broken);
}

/* The bytes of the variable that names a trial. */
static void
variable_of(
	const char *text,
	unsigned char bytes[8])
{
	uint64_t hash;
	unsigned index;

	hash = zbl_boot_hash(text, strlen(text));
	for (index = 0; index < 8; index++)
		bytes[index] = (unsigned char)(hash >> (index * 8));
}

/* Whether the variable says this start used the trial. */
static void
test_variable(
	void)
{
	static const struct test_state fresh = { T_OLD, T_BEFORE, T_NEW, M_NONE };
	static const struct test_state usual = { T_OLD, T_BEFORE, T_NONE, M_NONE };
	static struct confirm_state state;
	struct confirm_volume volume;
	char directory[PATH_MAX];
	unsigned char new_bytes[8];
	unsigned char old_bytes[8];

	variable_of(NEW_TEXT, new_bytes);
	variable_of(OLD_TEXT, old_bytes);

	reset_hooks();
	make_volume(&fresh, 0, directory, sizeof(directory));
	open_volume(directory, &volume);
	check(confirm_state_read(&volume, &state) == 0, "reading the state");
	check(confirm_trial_booted(&state, 0, new_bytes, 8) == CONFIRM_TRIAL_YES, "the trial's hash");
	check(confirm_trial_booted(&state, 0, old_bytes, 8) == CONFIRM_TRIAL_NO, "another hash");
	check(confirm_trial_booted(&state, 0, new_bytes, 4) == CONFIRM_TRIAL_NO, "a short variable");
	check(confirm_trial_booted(&state, ERANGE, new_bytes, 8) == CONFIRM_TRIAL_NO, "a long variable");
	check(confirm_trial_booted(&state, ENOENT, new_bytes, 0) == CONFIRM_TRIAL_NO, "no variable");
	check(confirm_trial_booted(&state, EOPNOTSUPP, new_bytes, 0) == CONFIRM_TRIAL_UNKNOWN, "no variables at all");
	check(confirm_trial_booted(&state, EIO, new_bytes, 0) == CONFIRM_TRIAL_UNKNOWN, "a failing read");
	check(!confirm_trial_elsewhere(&state, 0, new_bytes, 8), "the trial's hash is not another volume");
	check(confirm_trial_elsewhere(&state, 0, old_bytes, 8), "another hash, with a trial there");
	check(!confirm_trial_elsewhere(&state, ENOENT, new_bytes, 0), "no variable is no other volume");
	close(volume.directory);

	make_volume(&usual, 0, directory, sizeof(directory));
	open_volume(directory, &volume);
	check(confirm_state_read(&volume, &state) == 0, "reading the state");
	check(!confirm_trial_elsewhere(&state, 0, old_bytes, 8), "the usual file's hash after a confirmation");
	check(confirm_trial_elsewhere(&state, 0, new_bytes, 8), "a hash of no file here");
	check(confirm_trial_booted(&state, 0, new_bytes, 8) == CONFIRM_TRIAL_NO, "no trial here");
	close(volume.directory);

	reset_hooks();
	make_volume(&fresh, 0, directory, sizeof(directory));
	open_volume(directory, &volume);
	open_fail_name = "zedtry.cfg";
	(void)confirm_state_read(&volume, &state);
	check(confirm_trial_booted(&state, 0, new_bytes, 8) == CONFIRM_TRIAL_UNKNOWN, "an unreadable trial");
	open_fail_name = NULL;
	close(volume.directory);
}

/* Reports whether another process can lock the lock file now. */
static int
lock_is_free(
	void)
{
	struct flock lock;
	pid_t child;
	int descriptor;
	int status;

	fflush(stdout);
	child = fork();
	if (child == 0) {
		descriptor = open(lock_path, O_RDWR);
		memset(&lock, 0, sizeof(lock));
		lock.l_type = F_WRLCK;
		lock.l_whence = SEEK_SET;
		_exit(fcntl(descriptor, F_SETLK, &lock) == 0 ? 0 : 1);
	}
	(void)waitpid(child, &status, 0);
	return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static int
answer_looking_at_the_lock(
	void *context)
{
	(void)context;
	lock_free_while_waiting = lock_is_free();
	return 1;
}

static void
look_at_the_lock(
	void)
{
	if (!lock_is_free())
		lock_held_while_stepping = 1;
}

/* The steps hold the lock and the wait does not. */
static void
test_lock(
	void)
{
	static const struct test_state fresh = { T_OLD, T_BEFORE, T_NEW, M_NONE };
	struct confirm_volume volume;
	char directory[PATH_MAX];
	enum confirm_end end;
	int error;

	reset_hooks();
	make_volume(&fresh, 0, directory, sizeof(directory));
	snprintf(lock_path, sizeof(lock_path), "%s/lock", directory);
	open_volume(directory, &volume);
	volume.lock = open(lock_path, O_RDWR | O_CREAT, 0600);
	lock_free_while_waiting = 0;
	lock_held_while_stepping = 0;
	unlink_hook = look_at_the_lock;
	error = confirm_run(&volume, 1, answer_looking_at_the_lock, NULL, &end);
	check(error == 0 && end == CONFIRM_KEPT, "with a lock: error %d end %d", error, (int)end);
	check(lock_free_while_waiting, "the lock is held while waiting");
	check(lock_held_while_stepping, "the lock is not held while stepping");
	check(lock_is_free(), "the lock is held after the run");
	unlink_hook = NULL;
	close(volume.lock);
	close(volume.directory);
}

/* The usual file another person writes while the login is waited for. */
#define COPY_TEXT "kernel=rootpart:/boot/vmunix\nrootpart=PARTUUID=0F3C2B6A-7D51-4E0B-9A47-2C1D5E8F6A90\nlogin=console\n"

/* The answers of the waited-for login, and what happens while it is waited for. */
static int wait_zeros;
static int wait_answer;
static void (*wait_hook)(void);
static char hook_volume[PATH_MAX];
static char hook_root[PATH_MAX];

static int
copy_answer(
	void *context)
{
	(void)context;
	waits_counted++;
	if (wait_zeros > 0) {
		wait_zeros--;
		return 0;
	}
	if (wait_hook != NULL)
		wait_hook();
	return wait_answer;
}

static void
reset_copy(
	void)
{
	reset_hooks();
	waits_counted = 0;
	wait_zeros = 0;
	wait_answer = 1;
	wait_hook = NULL;
}

/* A volume with a valid usual file that names a root, and a directory for /boot holding u (NULL for none). */
static void
make_copy_start(
	const struct test_state *state,
	const char *copy,
	char *volume,
	char *root,
	size_t size)
{
	make_volume(state, 0, volume, size);
	new_directory(root, size);
	if (copy != NULL)
		put_file(root, "zedbsd.cfg", copy);
}

static int
copy_on(
	const char *volume_directory,
	const char *root_directory)
{
	struct confirm_volume volume;
	int descriptor;
	int error;

	open_volume(volume_directory, &volume);
	descriptor = open(root_directory, O_RDONLY | O_DIRECTORY);
	if (descriptor < 0) {
		perror(root_directory);
		exit(1);
	}
	error = copy_run(&volume, descriptor, copy_answer, NULL);
	close(descriptor);
	close(volume.directory);
	return error;
}

/* The copy is a regular file of these bytes, and no half written one is left. */
static void
check_copied(
	const char *what,
	const char *root,
	const char *expected)
{
	char path[PATH_MAX + 32];
	struct stat information;

	check_file(what, root, "zedbsd.cfg", expected);
	snprintf(path, sizeof(path), "%s/zedbsd.cfg", root);
	check(lstat(path, &information) == 0 && S_ISREG(information.st_mode), "%s: the copy is not a regular file", what);
	snprintf(path, sizeof(path), "%s/zedbsd.cfg.new", root);
	check(lstat(path, &information) != 0, "%s: a second file is left", what);
}

/* A copy that is the usual file already: nothing is written or waited for. */
static void
test_copy_same(
	void)
{
	static const struct test_state usual = { T_OLD, T_BEFORE, T_NONE, M_NONE };
	char volume[PATH_MAX];
	char root[PATH_MAX];
	int upper;
	int error;

	for (upper = 0; upper <= 1; upper++) {
		reset_copy();
		make_volume(&usual, upper, volume, sizeof(volume));
		new_directory(root, sizeof(root));
		put_file(root, "zedbsd.cfg", OLD_TEXT);
		error = copy_on(volume, root);
		check(error == 0, "same: error %d", error);
		check(change_count == 0, "same: %ld changes", change_count);
		check(waits_counted == 0, "same: the login was waited for");
		check_volume("same", volume, &usual);
		check_copied("same", root, OLD_TEXT);
	}
}

/* A missing or different copy is replaced after the login. */
static void
test_copy_differs(
	void)
{
	static const struct test_state usual = { T_OLD, T_BEFORE, T_NONE, M_NONE };
	static char longer[TEXT_SIZE];
	static char big[5001];
	const char *copies[] = { NULL, BEFORE_TEXT, "", "kernel=vmunix\n", longer, big };
	char volume[PATH_MAX];
	char root[PATH_MAX];
	char path[PATH_MAX + 32];
	char victim[PATH_MAX + 32];
	char text[TEXT_SIZE];
	char same_length[TEXT_SIZE];
	unsigned index;
	int error;

	snprintf(longer, sizeof(longer), "%sx=1\n", OLD_TEXT);
	memset(big, 'a', sizeof(big) - 1);
	big[sizeof(big) - 1] = '\0';
	for (index = 0; index < sizeof(copies) / sizeof(copies[0]); index++) {
		reset_copy();
		make_copy_start(&usual, copies[index], volume, root, sizeof(volume));
		error = copy_on(volume, root);
		check(error == 0, "differs %u: error %d, %s", index, error, log_text);
		check(waits_counted == 1, "differs %u: %u waits", index, waits_counted);
		check_copied("differs", root, OLD_TEXT);
		check_volume("differs", volume, &usual);
		check(logged_count("zedbsd.cfg was copied to the root partition") == 1, "differs %u: logged: %s", index, log_text);
		check(strcmp(events, "OWFSRDS") == 0, "differs %u: the calls were %s", index, events);
	}

	/* The same length with one other byte. */
	snprintf(same_length, sizeof(same_length), "%s", OLD_TEXT);
	same_length[strlen(same_length) - 2] = 'X';
	reset_copy();
	make_copy_start(&usual, same_length, volume, root, sizeof(volume));
	error = copy_on(volume, root);
	check(error == 0, "same length: error %d", error);
	check_copied("same length", root, OLD_TEXT);

	/* A second file left by an earlier run is written over. */
	reset_copy();
	make_copy_start(&usual, BEFORE_TEXT, volume, root, sizeof(volume));
	put_file(root, "zedbsd.cfg.new", "a longer left over than the configuration itself, to be cut down to size by the next run..............................\n");
	error = copy_on(volume, root);
	check(error == 0, "left over: error %d", error);
	check_copied("left over", root, OLD_TEXT);

	/* A copy that is a symbolic link is replaced, and what it points at is left alone. */
	reset_copy();
	make_copy_start(&usual, NULL, volume, root, sizeof(volume));
	snprintf(victim, sizeof(victim), "%s/victim", root);
	put_file(root, "victim", OLD_TEXT "y=2\n");
	snprintf(path, sizeof(path), "%s/zedbsd.cfg", root);
	if (symlink(victim, path) != 0) {
		perror(path);
		exit(1);
	}
	error = copy_on(volume, root);
	check(error == 0, "a link: error %d", error);
	check_copied("a link", root, OLD_TEXT);
	(void)get_file(root, "victim", text, sizeof(text));
	check(strcmp(text, OLD_TEXT "y=2\n") == 0, "a link: the file pointed at was written");
}

/* A copy that must not be written: nothing is changed and the login is not asked. */
static void
test_copy_not_wanted(
	void)
{
	static const struct test_state states[] = {
		{ T_OLD, T_BEFORE, T_NEW, M_NONE },
		{ T_OLD, T_BEFORE, T_BROKEN, M_NONE },
		{ T_OLD, T_BEFORE, T_NEW, M_MATCH },
		{ T_OLD, T_BEFORE, T_NONE, M_MATCH },
		{ T_OLD, T_BEFORE, T_NONE, M_TORN },
		{ T_BROKEN, T_BEFORE, T_NONE, M_NONE },
		{ T_NONE, T_BEFORE, T_NONE, M_NONE },
		{ T_NEW, T_OLD, T_NONE, M_NONE },
		{ T_BEFORE, T_OLD, T_NONE, M_NONE },
	};
	static const struct test_state usual = { T_OLD, T_BEFORE, T_NONE, M_NONE };
	char volume[PATH_MAX];
	char root[PATH_MAX];
	unsigned index;
	int copy;
	int error;

	for (index = 0; index < sizeof(states) / sizeof(states[0]); index++) {
		for (copy = 0; copy <= 1; copy++) {
			reset_copy();
			make_copy_start(&states[index], copy ? BEFORE_TEXT : NULL, volume, root, sizeof(volume));
			error = copy_on(volume, root);
			check(error == 0, "not wanted %u: error %d", index, error);
			check(change_count == 0, "not wanted %u: %ld changes", index, change_count);
			check(waits_counted == 0, "not wanted %u: the login was waited for", index);
			check_file("not wanted", root, "zedbsd.cfg", copy ? BEFORE_TEXT : NULL);
			check_volume("not wanted", volume, &states[index]);
		}
	}

	/* A usual file that cannot be read. */
	reset_copy();
	make_copy_start(&usual, BEFORE_TEXT, volume, root, sizeof(volume));
	open_fail_name = "zedbsd.cfg";
	error = copy_on(volume, root);
	check(error == 0, "unreadable usual file: error %d", error);
	check(change_count == 0 && waits_counted == 0, "unreadable usual file: %ld changes, %u waits", change_count, waits_counted);
	open_fail_name = NULL;
	check_file("unreadable usual file", root, "zedbsd.cfg", BEFORE_TEXT);
}

static void
change_usual(
	void)
{
	put_file(hook_volume, "zedbsd.cfg", COPY_TEXT);
}

static void
break_usual(
	void)
{
	put_file(hook_volume, "zedbsd.cfg", BROKEN_TEXT);
}

static void
start_trial(
	void)
{
	put_file(hook_volume, "zedtry.cfg", NEW_TEXT);
}

static void
copy_by_another(
	void)
{
	put_file(hook_root, "zedbsd.cfg", OLD_TEXT);
}

/* The files are read again after the wait, and what they hold then is what counts. */
static void
test_copy_waits(
	void)
{
	static const struct test_state usual = { T_OLD, T_BEFORE, T_NONE, M_NONE };
	static const struct {
		const char *name;
		void (*hook)(void);
		const char *copy_after;
	} cases_after_wait[] = {
		{ "changed", change_usual, COPY_TEXT },
		{ "broken", break_usual, BEFORE_TEXT },
		{ "trial", start_trial, BEFORE_TEXT },
		{ "copied by another", copy_by_another, OLD_TEXT },
	};
	char volume[PATH_MAX];
	char root[PATH_MAX];
	unsigned index;
	int error;

	for (index = 0; index < sizeof(cases_after_wait) / sizeof(cases_after_wait[0]); index++) {
		reset_copy();
		make_copy_start(&usual, BEFORE_TEXT, volume, root, sizeof(volume));
		snprintf(hook_volume, sizeof(hook_volume), "%s", volume);
		snprintf(hook_root, sizeof(hook_root), "%s", root);
		wait_hook = cases_after_wait[index].hook;
		error = copy_on(volume, root);
		check(error == 0, "%s during the wait: error %d", cases_after_wait[index].name, error);
		check_file(cases_after_wait[index].name, root, "zedbsd.cfg", cases_after_wait[index].copy_after);
		if (strcmp(cases_after_wait[index].name, "changed") != 0)
			check(change_count == 0, "%s during the wait: %ld changes", cases_after_wait[index].name, change_count);
	}

	/* The login is asked until it answers. */
	reset_copy();
	make_copy_start(&usual, BEFORE_TEXT, volume, root, sizeof(volume));
	wait_zeros = 2;
	error = copy_on(volume, root);
	check(error == 0 && waits_counted == 3, "asked again: error %d, %u waits", error, waits_counted);
	check_copied("asked again", root, OLD_TEXT);

	/* A login that cannot be told leaves the copy alone. */
	reset_copy();
	make_copy_start(&usual, BEFORE_TEXT, volume, root, sizeof(volume));
	wait_answer = -1;
	error = copy_on(volume, root);
	check(error == 0 && change_count == 0, "no login: error %d, %ld changes", error, change_count);
	check_file("no login", root, "zedbsd.cfg", BEFORE_TEXT);
}

/* Each call that can fail leaves the old copy, is logged once, and changes nothing else. */
static void
test_copy_failures(
	void)
{
	static const struct test_state usual = { T_OLD, T_BEFORE, T_NONE, M_NONE };
	static const struct {
		const char *name;
		int error;
		const char *copy_after;
	} failures_of[] = {
		{ "a full file system", ENOSPC, BEFORE_TEXT },
		{ "a failing sync of the file", EIO, BEFORE_TEXT },
		{ "a corrupting write", EIO, BEFORE_TEXT },
		{ "a failing rename", EIO, BEFORE_TEXT },
		{ "a second file that cannot be opened", EIO, BEFORE_TEXT },
		{ "a failing sync of the directory", EIO, OLD_TEXT },
	};
	char volume[PATH_MAX];
	char root[PATH_MAX];
	unsigned index;
	int error;

	for (index = 0; index < sizeof(failures_of) / sizeof(failures_of[0]); index++) {
		reset_copy();
		make_copy_start(&usual, BEFORE_TEXT, volume, root, sizeof(volume));
		if (index == 0)
			write_fail_at = 1;
		if (index == 1)
			fsync_fail_at = 1;
		if (index == 2)
			corrupt_write = 1;
		if (index == 3)
			rename_fail = 1;
		if (index == 4)
			open_fail_name = "zedbsd.cfg.new";
		if (index == 5)
			fsync_fail_at = 2;
		error = copy_on(volume, root);
		open_fail_name = NULL;
		check(error == failures_of[index].error, "%s: error %d", failures_of[index].name, error);
		check_file(failures_of[index].name, root, "zedbsd.cfg", failures_of[index].copy_after);
		check_volume(failures_of[index].name, volume, &usual);
		check(logged_count("the copy of zedbsd.cfg on the root partition could not be written: ") == 1, "%s: logged: %s", failures_of[index].name, log_text);
	}

	/* A read only root is not reported. */
	reset_copy();
	make_copy_start(&usual, BEFORE_TEXT, volume, root, sizeof(volume));
	open_fail_name = "zedbsd.cfg.new";
	open_fail_error = EROFS;
	error = copy_on(volume, root);
	open_fail_name = NULL;
	check(error == EROFS, "read only: error %d", error);
	check(log_text[0] == '\0', "read only: logged: %s", log_text);
	check_file("read only", root, "zedbsd.cfg", BEFORE_TEXT);
}

/* A second file that is a symbolic link is not written through. */
static void
test_copy_link(
	void)
{
	static const struct test_state usual = { T_OLD, T_BEFORE, T_NONE, M_NONE };
	char volume[PATH_MAX];
	char root[PATH_MAX];
	char path[PATH_MAX + 32];
	char victim[PATH_MAX + 32];
	char text[TEXT_SIZE];
	struct stat information;
	int exists;
	int error;

	for (exists = 0; exists <= 1; exists++) {
		reset_copy();
		make_copy_start(&usual, BEFORE_TEXT, volume, root, sizeof(volume));
		snprintf(victim, sizeof(victim), "%s/victim", root);
		if (exists)
			put_file(root, "victim", "victim\n");
		snprintf(path, sizeof(path), "%s/zedbsd.cfg.new", root);
		if (symlink(victim, path) != 0) {
			perror(path);
			exit(1);
		}
		error = copy_on(volume, root);
		check(error != 0, "a linked second file: ran to the end");
		check_file("a linked second file", root, "zedbsd.cfg", BEFORE_TEXT);
		check(lstat(path, &information) == 0 && S_ISLNK(information.st_mode), "a linked second file: the link is gone");
		if (exists) {
			(void)get_file(root, "victim", text, sizeof(text));
			check(strcmp(text, "victim\n") == 0, "a linked second file: the victim holds \"%s\"", text);
		} else {
			check(lstat(victim, &information) != 0, "a linked second file: the target was made");
		}
		check_volume("a linked second file", volume, &usual);
	}
}

/*
 * Every cut of a copying run leaves the old copy or the new one, the volume as
 * it was, and the next run finishes the copy.  A copy run makes seven counted
 * calls: the open for writing, the write, the sync of the file, the first
 * sync, the rename, the sync of the directory and the last sync.
 */
static unsigned
test_copy_cuts(
	void)
{
	static const struct test_state usual = { T_OLD, T_BEFORE, T_NONE, M_NONE };
	static const char *const olds[] = { NULL, BEFORE_TEXT };
	char volume[PATH_MAX];
	char root[PATH_MAX];
	char text[TEXT_SIZE];
	unsigned cuts;
	unsigned index;
	unsigned count;
	pid_t child;
	int status;
	int half;
	long n;
	int error;

	cuts = 0;
	for (index = 0; index < sizeof(olds) / sizeof(olds[0]); index++) {
		for (half = 0; half <= 1; half++) {
			for (n = 1; n < 100; n++) {
				reset_copy();
				make_copy_start(&usual, olds[index], volume, root, sizeof(volume));
				fflush(stdout);
				child = fork();
				if (child == 0) {
					cut_at = n;
					cut_half = half;
					(void)copy_on(volume, root);
					_exit(0);
				}
				(void)waitpid(child, &status, 0);
				if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
					break;
				check(WIFEXITED(status) && WEXITSTATUS(status) == CUT_STATUS, "copy cut %ld: status %x", n, status);
				cuts++;
				count = get_file(root, "zedbsd.cfg", text, sizeof(text));
				check((count == 0 && olds[index] == NULL) ||
				      (count == 1 && olds[index] != NULL && strcmp(text, olds[index]) == 0) ||
				      (count == 1 && strcmp(text, OLD_TEXT) == 0), "copy cut %ld%s: the copy is \"%s\"", n, half ? " half" : "", text);
				check_volume("copy cut", volume, &usual);

				reset_copy();
				error = copy_on(volume, root);
				check(error == 0, "copy cut %ld: again: error %d, %s", n, error, log_text);
				check_copied("after a copy cut", root, OLD_TEXT);
				check_volume("after a copy cut", volume, &usual);
			}
			check(n == 8, "copy cuts: %ld points, expected 7", n - 1);
		}
	}
	return cuts;
}

/* The lock is not held while the login is waited for and is held while the copy is written. */
static void
test_copy_lock(
	void)
{
	static const struct test_state usual = { T_OLD, T_BEFORE, T_NONE, M_NONE };
	struct confirm_volume volume;
	char directory[PATH_MAX];
	char root[PATH_MAX];
	int descriptor;
	int error;

	reset_copy();
	make_copy_start(&usual, BEFORE_TEXT, directory, root, sizeof(directory));
	snprintf(lock_path, sizeof(lock_path), "%.4000s/lock", directory);
	open_volume(directory, &volume);
	volume.lock = open(lock_path, O_RDWR | O_CREAT, 0600);
	descriptor = open(root, O_RDONLY | O_DIRECTORY);
	lock_free_while_waiting = 0;
	lock_held_while_stepping = 0;
	rename_hook = look_at_the_lock;
	error = copy_run(&volume, descriptor, answer_looking_at_the_lock, NULL);
	check(error == 0, "copy with a lock: error %d", error);
	check(lock_free_while_waiting, "the lock is held while the copy waits");
	check(lock_held_while_stepping, "the lock is not held while the copy is written");
	check(lock_is_free(), "the lock is held after the copy");
	rename_hook = NULL;
	close(descriptor);
	close(volume.lock);
	close(volume.directory);
}

static int
fake_greeter(
	pid_t *service)
{
	greeter_asks++;
	if (!greeter_answer)
		return 0;
	*service = greeter_process;
	return 1;
}

static void
make_mark(
	const char *path)
{
	FILE *file;

	file = fopen(path, "w");
	if (file == NULL) {
		perror(path);
		exit(1);
	}
	fclose(file);
}

/* Records in the accounting file, as init and getty write them. */
static void
put_records(
	const char *path,
	const struct utmpx *records,
	unsigned count)
{
	FILE *file;

	file = fopen(path, "w");
	if (file == NULL) {
		perror(path);
		exit(1);
	}
	fwrite(records, sizeof(*records), count, file);
	fclose(file);
	utmpxname(path);
}

static struct utmpx
record_of(
	short type,
	const char *line,
	pid_t process)
{
	struct utmpx record;

	memset(&record, 0, sizeof(record));
	record.ut_type = type;
	record.ut_pid = process;
	strncpy(record.ut_line, line, sizeof(record.ut_line) - 1);
	return record;
}

/* Starts a watch on a graphical login whose init answers as told. */
static void
watch_graphical(
	struct confirm_login *login)
{
	confirm_login_start(login, 1);
	login->greeter = fake_greeter;
	greeter_answer = 1;
	greeter_process = 100;
}

/* (e): when this start has come to the login. */
static void
test_login(
	void)
{
	struct confirm_login login;
	struct utmpx records[2];
	char directory[PATH_MAX];
	char moved[PATH_MAX + 16];
	char other[PATH_MAX + 16];
	char utmp[PATH_MAX + 16];
	struct timespec times[2];
	pid_t child;
	int status;

	new_directory(directory, sizeof(directory));
	snprintf(test_mark_path, sizeof(test_mark_path), "%s/login-shown", directory);
	snprintf(moved, sizeof(moved), "%s/moved", directory);
	snprintf(other, sizeof(other), "%s/other", directory);
	snprintf(utmp, sizeof(utmp), "%s/utmp", directory);

	/* Five seconds with the mark there and the greeter running. */
	watch_graphical(&login);
	make_mark(test_mark_path);
	check(!confirm_login_reached(&login, 1000), "at once");
	check(!confirm_login_reached(&login, 5999), "before five seconds");
	check(confirm_login_reached(&login, 6000), "after five seconds");

	/* Gone after four seconds, and back: counted again. */
	watch_graphical(&login);
	check(!confirm_login_reached(&login, 0), "at once");
	check(!confirm_login_reached(&login, 4000), "four seconds");
	rename(test_mark_path, moved);
	greeter_asks = 0;
	check(!confirm_login_reached(&login, 4500), "without a mark");
	check(greeter_asks == 0, "init is asked without a mark");
	make_mark(test_mark_path);
	check(!confirm_login_reached(&login, 5000), "back");
	check(!confirm_login_reached(&login, 9999), "not yet five seconds since it came back");
	check(confirm_login_reached(&login, 10000), "five seconds since it came back");

	/* Another file in its place. */
	watch_graphical(&login);
	check(!confirm_login_reached(&login, 0), "at once");
	make_mark(other);
	rename(test_mark_path, moved);
	rename(other, test_mark_path);
	check(!confirm_login_reached(&login, 5000), "a different file");
	check(!confirm_login_reached(&login, 9999), "not yet");
	check(confirm_login_reached(&login, 10000), "the new file for five seconds");

	/* The same file with another time. */
	watch_graphical(&login);
	check(!confirm_login_reached(&login, 0), "at once");
	memset(times, 0, sizeof(times));
	times[0].tv_sec = 1000;
	times[1].tv_sec = 1000;
	utimensat(AT_FDCWD, test_mark_path, times, 0);
	check(!confirm_login_reached(&login, 5000), "another time");
	check(confirm_login_reached(&login, 10000), "that time for five seconds");

	/* The greeter not running, another process, no answer. */
	watch_graphical(&login);
	check(!confirm_login_reached(&login, 0), "at once");
	greeter_answer = 0;
	check(!confirm_login_reached(&login, 3000), "not running");
	greeter_answer = 1;
	check(!confirm_login_reached(&login, 6000), "running again");
	check(!confirm_login_reached(&login, 10999), "not yet");
	check(confirm_login_reached(&login, 11000), "five seconds running");
	watch_graphical(&login);
	check(!confirm_login_reached(&login, 0), "at once");
	greeter_process = 101;
	check(!confirm_login_reached(&login, 5000), "another process");
	check(!confirm_login_reached(&login, 9999), "not yet");
	check(confirm_login_reached(&login, 10000), "five seconds as one process");

	/* init's own answer when there is no init to ask. */
	confirm_login_start(&login, 1);
	check(!confirm_login_reached(&login, 0), "no init");
	check(!confirm_login_reached(&login, 60000), "no init, later");

	/* Graphical without a mark: a console and a pty login do not count. */
	rename(test_mark_path, moved);
	records[0] = record_of(USER_PROCESS, "console", getpid());
	records[1] = record_of(USER_PROCESS, "ttyp0", getpid());
	put_records(utmp, records, 2);
	watch_graphical(&login);
	check(!confirm_login_reached(&login, 0), "no mark");
	check(!confirm_login_reached(&login, 60000), "no mark, later");

	/* Console: getty's record, a login, and the ones that do not count. */
	confirm_login_start(&login, 0);
	records[0] = record_of(LOGIN_PROCESS, "console", getpid());
	put_records(utmp, records, 1);
	check(confirm_login_reached(&login, 0), "getty waits on the console");
	records[0] = record_of(USER_PROCESS, "console", getpid());
	put_records(utmp, records, 1);
	check(confirm_login_reached(&login, 0), "logged in on the console");
	child = fork();
	if (child == 0)
		_exit(0);
	(void)waitpid(child, &status, 0);
	records[0] = record_of(LOGIN_PROCESS, "console", child);
	put_records(utmp, records, 1);
	check(!confirm_login_reached(&login, 0), "a process that is gone");
	records[0] = record_of(USER_PROCESS, "ttyp0", getpid());
	put_records(utmp, records, 1);
	check(!confirm_login_reached(&login, 0), "a login on a pty");
	records[0] = record_of(DEAD_PROCESS, "console", getpid());
	put_records(utmp, records, 1);
	check(!confirm_login_reached(&login, 0), "a dead record");
	put_records(utmp, records, 0);
	check(!confirm_login_reached(&login, 0), "no records");
}

int
main(
	int argc,
	char **argv)
{
	static char half[TEXT_SIZE];
	static struct zbl_config_workspace workspace;
	struct zbl_config_report report;
	unsigned cuts;

	if (argc != 2) {
		fprintf(stderr, "usage: %s WORKDIR\n", argv[0]);
		return 2;
	}
	work_root = argv[1];
	signal(SIGPIPE, SIG_IGN);

	/* The test's own samples: half of the new settings reads as settings. */
	strcpy(half, token_text(T_HALF));
	check(zbl_config_check(half, strlen(half), ZBL_CONFIG_FOR_BOOT, "0000-0000", &workspace, &report), "half of the new text is valid");
	check(!zbl_config_check(BROKEN_TEXT, strlen(BROKEN_TEXT), ZBL_CONFIG_FOR_BOOT, "0000-0000", &workspace, &report), "the broken text is not valid");

	test_table(0);
	test_table(1);
	cuts = test_cuts(0);
	cuts += test_cuts(1);
	test_failures();
	test_broken();
	test_broken_directory();
	test_full_backup();
	test_backup_replace();
	test_usual_start();
	test_unknown();
	test_drop();
	test_keep();
	test_variable();
	test_lock();
	test_copy_same();
	test_copy_differs();
	test_copy_not_wanted();
	test_copy_waits();
	test_copy_failures();
	test_copy_link();
	cuts += test_copy_cuts();
	test_copy_lock();
	test_login();

	printf("%u checks, %u cuts, %u failures\n", checks, cuts, failures);
	if (failures != 0)
		return 1;
	return 0;
}
