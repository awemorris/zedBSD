/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Files' extraction of archives: the names it takes, the command of each
 * kind, the folder it makes beside an archive, what it does with each way a
 * program can end, the cancel, the queue and the undo.
 *
 * The programs are started through a stand-in for libkeiland's processes
 * (posix_spawnp and pipes), so the real extract.c runs real children: a
 * stand-in "unzip" (tests/files-extract-host-test.sh writes it) that runs
 * the archive as a script, and the system's tar.
 *
 *   files-extract-host-test WORK_DIR FAKE_PATH
 *
 * FAKE_PATH is the PATH the children are started with (the stand-in unzip
 * first).
 */

#include "files.h"

#include <keiland/keiland.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define UNUSED_PARAMETER(x)	((void)(x))

/* How long a child is waited for (ms). */
#define TEST_WAIT_MS		20000

/* One stream of a child: what was read and not yet taken. */
struct test_stream {
	int descriptor;
	int ended;
	char bytes[65536];
	size_t count;
};

/* A child, as the program's kl_process. */
struct kl_process {
	pid_t child;
	struct test_stream output;
	struct test_stream errors;
	int reaped;
	int status;
};

extern char **environ;

static struct fm_app *test_app;
static char test_message[1024];
static int test_failures;
static int test_checks;
static int test_reloads;
static const char *test_path;

static void check(const char *what, int holds);
static void test_names(const char *work);
static void test_openers(const char *work);
static void test_folders(const char *work);
static void test_collapse(const char *work);
static void test_failures_of_children(const char *work);
static void test_cancel(const char *work);
static void test_undo(const char *work);
static void test_tar(const char *work);
static void test_strange_names(const char *work);
static void set_folder(const char *folder);
static void make_folder(const char *path);
static void write_file(const char *path, const char *text);
static int file_is(const char *path, const char *text);
static int file_is_archive_kept(const char *folder, const char *name);
static int exists(const char *path);
static int is_folder(const char *path);
static void join(char *out, size_t size, const char *folder, const char *name);
static void run_extraction(void);
static void run_tasks(void);
static void extract(const char *folder, const char *name, const char *script);
static void stream_fill(struct test_stream *stream);

int
main(
	int argc,
	char **argv)
{
	char work[FM_PATH_MAX];
	char trash[FM_PATH_MAX];
	int index;

	if (argc != 3) {
		fprintf(stderr, "usage: files-extract-host-test WORK_DIR FAKE_PATH\n");
		return 2;
	}
	if (realpath(argv[1], work) == NULL) {
		perror(argv[1]);
		return 2;
	}
	test_path = argv[2];
	setenv("PATH", test_path, 1);
	join(trash, sizeof(trash), work, "data");
	make_folder(trash);
	setenv("XDG_DATA_HOME", trash, 1);
	join(trash, sizeof(trash), work, "config");
	make_folder(trash);
	setenv("XDG_CONFIG_HOME", trash, 1);
	setenv("HOME", work, 1);
	signal(SIGPIPE, SIG_IGN);

	/* An application with one tab showing a folder. */
	test_app = calloc(1U, sizeof(*test_app));
	if (test_app == NULL)
		return 2;
	test_app->tabs[0] = calloc(1U, sizeof(struct fm_tab));
	if (test_app->tabs[0] == NULL)
		return 2;
	test_app->tab_count = 1;
	test_app->tabs[0]->history_count = 1;
	test_app->tabs[0]->history[0].location.kind = FM_LOCATION_FOLDER;

	test_names(work);
	test_openers(work);
	test_folders(work);
	test_collapse(work);
	test_failures_of_children(work);
	test_cancel(work);
	test_undo(work);
	test_tar(work);
	test_strange_names(work);

	/* The queue is empty, and nothing is left running. */
	check("idle at the end", test_app->extract.process == NULL && test_app->extract.waiting_count == 0);
	fm_extract_close(test_app);
	fm_actions_release(test_app);
	fm_undo_free(&test_app->undo);
	fm_paths_free(test_app->select_paths, test_app->select_count);
	for (index = 0; index < test_app->tab_count; index++)
		free(test_app->tabs[index]);
	free(test_app);

	printf("%d checks, %d failures\n", test_checks, test_failures);
	if (test_failures != 0) {
		printf("files-extract-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}
	printf("files-extract-host-test: PASS\n");
	return 0;
}

static void
check(
	const char *what,
	int holds)
{
	test_checks++;
	if (holds) {
		printf("PASS %s\n", what);
		return;
	}
	test_failures++;
	printf("FAIL %s (message: %s)\n", what, test_message);
}

/* The archives' endings, the folder's name, the command. */
static void
test_names(
	const char *work)
{
	static const struct {
		const char *name;
		const char *folder;	/* NULL: not an archive */
	} names[] = {
		{ "a.zip", "a" },
		{ "A.ZIP", "A" },
		{ "b.tar.gz", "b" },
		{ "c.tgz", "c" },
		{ "d.tar", "d" },
		{ ".zip", "Archive" },
		{ "..zip", "Archive" },
		{ "...zip", "Archive" },
		{ "x.docx", NULL },
		{ "y.gz", NULL },
		{ "zip", NULL },
		{ "写真.zip", "写真" }
	};
	char folder[FM_PATH_MAX];
	char path[FM_PATH_MAX];
	char name[FM_NAME_MAX];
	const char *argv[8];
	size_t index;
	int error;
	int holds;

	join(folder, sizeof(folder), work, "names");
	make_folder(folder);
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		join(path, sizeof(path), folder, names[index].name);
		write_file(path, "x");
		name[0] = '\0';
		error = fm_extract_name(path, name, sizeof(name));
		if (names[index].folder == NULL) {
			holds = fm_extract_is_archive(path) == 0 && error == EINVAL;
		} else {
			holds = fm_extract_is_archive(path) == 1 && error == 0 && strcmp(name, names[index].folder) == 0;
		}
		check(names[index].name, holds);
	}

	/* A folder of an archive's name is not one; neither is a path that is not there. */
	join(path, sizeof(path), folder, "z.zip");
	make_folder(path);
	check("folder z.zip is no archive", fm_extract_is_archive(path) == 0);
	join(path, sizeof(path), folder, "gone.zip");
	check("missing file is no archive", fm_extract_is_archive(path) == 0);

	/* The commands. */
	error = fm_extract_command("/w/a.ZIP", "/w/a", argv);
	holds = error == 0 && strcmp(argv[0], "unzip") == 0 && strcmp(argv[1], "-o") == 0 && strcmp(argv[2], "-d") == 0 &&
	    strcmp(argv[3], "/w/a") == 0 && strcmp(argv[4], "/w/a.ZIP") == 0 && argv[5] == NULL;
	check("zip command", holds);
	error = fm_extract_command("/w/b.tar.gz", "/w/b", argv);
	holds = error == 0 && strcmp(argv[0], "tar") == 0 && strcmp(argv[1], "-x") == 0 && strcmp(argv[2], "-v") == 0 &&
	    strcmp(argv[3], "-f") == 0 && strcmp(argv[4], "/w/b.tar.gz") == 0 && strcmp(argv[5], "-C") == 0 &&
	    strcmp(argv[6], "/w/b") == 0 && argv[7] == NULL;
	check("tar command", holds);
	check("no command for a docx", fm_extract_command("/w/x.docx", "/w/x", argv) == EINVAL);
}

/* The ways a file is offered: Extract first for an archive, never for a document whose contents are a zip. */
static void
test_openers(
	const char *work)
{
	struct ow_way ways[FM_OPENERS];
	struct fm_mime mime;
	char path[FM_PATH_MAX];
	int count;
	int index;
	int offered;

	memset(&mime, 0, sizeof(mime));
	mime.type = "application/zip";
	mime.kind = "ZIP archive";
	join(path, sizeof(path), work, "names/a.zip");
	count = fm_apps_for(path, &mime, S_IFREG | 0644, ways, FM_OPENERS);
	if (access("/usr/bin/unzip", X_OK) == 0) {
		check("Extract first for a zip", count > 1 && fm_apps_is_extract(&ways[0]) == 1 && strcmp(ways[0].name, "Extract") == 0);
		check("the pager after it", count > 1 && strcmp(ways[1].name, "Terminal (less)") == 0);
	}
	join(path, sizeof(path), work, "names/x.docx");
	count = fm_apps_for(path, &mime, S_IFREG | 0644, ways, FM_OPENERS);
	offered = 0;
	for (index = 0; index < count; index++) {
		if (fm_apps_is_extract(&ways[index]))
			offered = 1;
	}
	check("no Extract for a docx", offered == 0 && count > 0);
}

/* A folder beside the archive, never one that was there. */
static void
test_folders(
	const char *work)
{
	char folder[FM_PATH_MAX];
	char path[FM_PATH_MAX];
	char kept[FM_PATH_MAX];

	join(folder, sizeof(folder), work, "folders");
	make_folder(folder);
	join(path, sizeof(path), folder, "photos");
	make_folder(path);
	join(kept, sizeof(kept), folder, "photos/mine.txt");
	write_file(kept, "mine\n");

	extract(folder, "photos.zip", "echo new > \"$1/mine.txt\"; echo '  inflating: mine.txt'");
	join(path, sizeof(path), folder, "photos 2/mine.txt");
	check("a free name beside the folder there", file_is(path, "new\n"));
	check("the folder there is untouched", file_is(kept, "mine\n"));
	check("extracted message", strcmp(test_message, "Extracted \"photos.zip\"") == 0);
	check("the archive stays", file_is_archive_kept(folder, "photos.zip"));
	check("an undo is kept", test_app->undo.undo_count == 1);
	check("lines counted", test_app->extract.lines == 1U);
	check("the new folder is selected", test_app->select_count == 1U && strstr(test_app->select_paths[0], "/folders/photos 2") != NULL);
	fm_undo_free(&test_app->undo);

	/* A second time: the next free name. */
	extract(folder, "photos.zip", "echo again > \"$1/again.txt\"");
	join(path, sizeof(path), folder, "photos 3/again.txt");
	check("the next free name", file_is(path, "again\n"));
	fm_undo_free(&test_app->undo);
}

/* A folder of the folder's own name, alone, is moved up; anything else is left as it is. */
static void
test_collapse(
	const char *work)
{
	char folder[FM_PATH_MAX];
	char path[FM_PATH_MAX];
	char other[FM_PATH_MAX];
	struct stat status;

	join(folder, sizeof(folder), work, "collapse");
	make_folder(folder);

	extract(folder, "one.zip", "mkdir \"$1/one\" && echo a > \"$1/one/a\" && echo b > \"$1/one/.hidden\"");
	join(path, sizeof(path), folder, "one/a");
	join(other, sizeof(other), folder, "one/.hidden");
	check("one level when the folder holds one of its name", file_is(path, "a\n") && file_is(other, "b\n"));
	join(path, sizeof(path), folder, "one/one");
	check("no second level left", exists(path) == 0);

	extract(folder, "two.zip", "mkdir \"$1/two\" && echo a > \"$1/b\"");
	join(path, sizeof(path), folder, "two/two");
	join(other, sizeof(other), folder, "two/b");
	check("two entries stay as they are", is_folder(path) && file_is(other, "a\n"));

	extract(folder, "name.zip", "mkdir \"$1/different\"");
	join(path, sizeof(path), folder, "name/different");
	check("another name stays as it is", is_folder(path));

	extract(folder, "link.zip", "ln -s .. \"$1/link\"");
	join(path, sizeof(path), folder, "link/link");
	check("a link of the name is not moved up", lstat(path, &status) == 0 && S_ISLNK(status.st_mode));

	extract(folder, "file.zip", "echo a > \"$1/file\"");
	join(path, sizeof(path), folder, "file/file");
	check("a file of the name stays", file_is(path, "a\n"));
	fm_undo_free(&test_app->undo);
}

/* Each way a program can fail. */
static void
test_failures_of_children(
	const char *work)
{
	char folder[FM_PATH_MAX];
	char path[FM_PATH_MAX];
	int root;

	join(folder, sizeof(folder), work, "fail");
	make_folder(folder);

	extract(folder, "part.zip", "echo a > \"$1/a\"; echo 'unzip: a bad member' >&2; exit 3");
	join(path, sizeof(path), folder, "part/a");
	check("a partial failure keeps what came", file_is(path, "a\n"));
	check("partial message", strcmp(test_message, "Some items in \"part.zip\" couldn't be extracted.") == 0);
	check("partial undo", test_app->undo.undo_count == 1);
	fm_undo_free(&test_app->undo);

	extract(folder, "none.zip", "exit 3");
	join(path, sizeof(path), folder, "none");
	check("a total failure removes the empty folder", exists(path) == 0);
	check("failure message", strcmp(test_message, "Couldn't extract \"none.zip\".") == 0);
	check("no undo for nothing", test_app->undo.undo_count == 0);
	check("the archive stays after a failure", file_is_archive_kept(folder, "none.zip"));

	extract(folder, "norun.zip", "exit 127");
	check("a program that cannot run", strcmp(test_message, "This system can't open ZIP archives.") == 0);

	/* No program at all. */
	setenv("PATH", "/nonexistent", 1);
	extract(folder, "tool.zip", "exit 0");
	join(path, sizeof(path), folder, "tool");
	check("a missing program removes the folder", exists(path) == 0);
	check("a missing program is said", strcmp(test_message, "This system can't open ZIP archives.") == 0);
	setenv("PATH", test_path, 1);

	/* A folder that cannot be written (root writes anywhere). */
	root = getuid() == 0;
	if (!root) {
		join(folder, sizeof(folder), work, "fail/closed");
		make_folder(folder);
		join(path, sizeof(path), folder, "c.zip");
		write_file(path, "exit 0\n");
		chmod(folder, 0555);
		set_folder(folder);
		test_message[0] = '\0';
		fm_extract_add(test_app, path);
		run_extraction();
		chmod(folder, 0755);
		check("an unwritable folder is said", strncmp(test_message, "Couldn't extract \"c.zip\": ", 26U) == 0);
		join(path, sizeof(path), folder, "c");
		check("no folder made there", exists(path) == 0);
	}

	/* In the trash nothing is extracted. */
	join(folder, sizeof(folder), work, "fail");
	join(path, sizeof(path), folder, "none.zip");
	set_folder(folder);
	test_app->tabs[0]->history[0].location.kind = FM_LOCATION_TRASH;
	fm_extract_add(test_app, path);
	check("the trash is refused", strcmp(test_message, "Put it back first to extract it.") == 0 && test_app->extract.process == NULL);
	test_app->tabs[0]->history[0].location.kind = FM_LOCATION_FOLDER;
}

/* Cancel: the child stops, what came stays, those waiting never start. */
static void
test_cancel(
	const char *work)
{
	char folder[FM_PATH_MAX];
	char path[FM_PATH_MAX];
	char second[FM_PATH_MAX];
	char first[FM_PATH_MAX];
	int waited;

	join(folder, sizeof(folder), work, "cancel");
	make_folder(folder);
	join(path, sizeof(path), folder, "slow.zip");
	write_file(path, "echo a > \"$1/a\"; sleep 30; echo b > \"$1/b\"\n");
	join(second, sizeof(second), folder, "next.zip");
	write_file(second, "echo c > \"$1/c\"\n");
	set_folder(folder);
	fm_extract_add(test_app, path);
	fm_extract_add(test_app, second);
	check("the second waits", test_app->extract.process != NULL && test_app->extract.waiting_count == 1);
	check("the progress is shown", test_app->show_tasks != 0);
	join(first, sizeof(first), folder, "slow/a");
	for (waited = 0; waited < TEST_WAIT_MS && !exists(first); waited += 10)
		usleep(10000);
	fm_extract_cancel(test_app);
	run_extraction();
	check("what came stays", file_is(first, "a\n"));
	join(path, sizeof(path), folder, "slow/b");
	check("the child was stopped", exists(path) == 0);
	join(path, sizeof(path), folder, "next");
	check("the waiting one never started", exists(path) == 0);
	check("stopped message", strcmp(test_message, "Stopped. What was extracted is in \"slow\".") == 0);

	/* A cancel before anything came removes the empty folder. */
	join(path, sizeof(path), folder, "empty.zip");
	write_file(path, "sleep 30\n");
	fm_extract_add(test_app, path);
	fm_extract_cancel(test_app);
	run_extraction();
	join(path, sizeof(path), folder, "empty");
	check("an empty folder goes on cancel", exists(path) == 0 && strcmp(test_message, "Stopped.") == 0);

	/* The queue runs in order. */
	join(path, sizeof(path), folder, "first.zip");
	write_file(path, "echo 1 > \"$1/x\"\n");
	join(second, sizeof(second), folder, "second.zip");
	write_file(second, "test -f \"$1/../first/x\" && echo 2 > \"$1/x\"\n");
	fm_extract_add(test_app, path);
	fm_extract_add(test_app, second);
	run_extraction();
	join(path, sizeof(path), folder, "second/x");
	check("one after the other", file_is(path, "2\n"));
	fm_undo_free(&test_app->undo);
}

/* Undo sends the folder to the trash; there is nothing to redo. */
static void
test_undo(
	const char *work)
{
	char folder[FM_PATH_MAX];
	char path[FM_PATH_MAX];
	char trashed[FM_PATH_MAX];

	join(folder, sizeof(folder), work, "undo");
	make_folder(folder);
	extract(folder, "back.zip", "echo a > \"$1/a\"");
	join(path, sizeof(path), folder, "back/a");
	check("extracted before undo", file_is(path, "a\n"));
	fm_action_undo(test_app, 0);
	run_tasks();
	join(path, sizeof(path), folder, "back");
	check("undo moves the folder away", exists(path) == 0);
	join(trashed, sizeof(trashed), work, "data/Trash/files/back/a");
	check("to the trash", file_is(trashed, "a\n"));
	check("the archive stays after undo", file_is_archive_kept(folder, "back.zip"));
	test_message[0] = '\0';
	fm_action_undo(test_app, 1);
	run_tasks();
	check("nothing to redo", strcmp(test_message, "Nothing to undo or redo") == 0 && exists(path) == 0);
}

/* The system's tar: a compressed archive of one folder of its name. */
static void
test_tar(
	const char *work)
{
	char folder[FM_PATH_MAX];
	char path[FM_PATH_MAX];
	char command[2 * FM_PATH_MAX + 128];
	int status;

	join(folder, sizeof(folder), work, "tar");
	make_folder(folder);
	join(path, sizeof(path), folder, "src");
	make_folder(path);
	join(path, sizeof(path), folder, "src/pack");
	make_folder(path);
	join(path, sizeof(path), folder, "src/pack/f");
	write_file(path, "f\n");
	snprintf(command, sizeof(command), "cd '%s' && /usr/bin/tar -czf pack.tar.gz -C src pack", folder);
	status = system(command);
	check("made a tar.gz", status == 0);
	join(path, sizeof(path), folder, "pack.tar.gz");
	set_folder(folder);
	fm_extract_add(test_app, path);
	run_extraction();
	join(path, sizeof(path), folder, "pack/f");
	check("tar extracts, one level", file_is(path, "f\n"));
	check("tar lines counted", test_app->extract.lines == 2U);
	fm_undo_free(&test_app->undo);
}

/* A name with spaces, quotes, $() and a line's end reaches the program as it is. */
static void
test_strange_names(
	const char *work)
{
	static const char name[] = "a \"b\" $(touch RAN) 'c'\nd.zip";
	static const char stem[] = "a \"b\" $(touch RAN) 'c'\nd";
	char folder[FM_PATH_MAX];
	char path[FM_PATH_MAX];
	char inner[FM_PATH_MAX];

	join(folder, sizeof(folder), work, "strange");
	make_folder(folder);
	join(path, sizeof(path), folder, name);
	write_file(path, "echo a > \"$1/a\"\n");
	set_folder(folder);
	fm_extract_add(test_app, path);
	run_extraction();
	join(inner, sizeof(inner), folder, stem);
	join(path, sizeof(path), inner, "a");
	check("strange name extracted", file_is(path, "a\n"));
	join(path, sizeof(path), folder, "RAN");
	check("no shell read the name", exists(path) == 0 && access("RAN", F_OK) != 0);
	fm_undo_free(&test_app->undo);
}

/* Tells whether an archive still holds what was written into it. */
static int
file_is_archive_kept(
	const char *folder,
	const char *name)
{
	char path[FM_PATH_MAX];
	struct stat status;

	join(path, sizeof(path), folder, name);
	return stat(path, &status) == 0 && S_ISREG(status.st_mode) && status.st_size > 0;
}

static void
set_folder(
	const char *folder)
{
	snprintf(test_app->tabs[0]->history[0].location.path, sizeof(test_app->tabs[0]->history[0].location.path), "%s", folder);
}

static void
make_folder(
	const char *path)
{
	if (mkdir(path, 0755) != 0 && errno != EEXIST) {
		perror(path);
		exit(2);
	}
}

static void
write_file(
	const char *path,
	const char *text)
{
	FILE *file;

	file = fopen(path, "w");
	if (file == NULL) {
		perror(path);
		exit(2);
	}
	fputs(text, file);
	fclose(file);
}

static int
file_is(
	const char *path,
	const char *text)
{
	char bytes[256];
	FILE *file;
	size_t count;

	file = fopen(path, "r");
	if (file == NULL)
		return 0;
	count = fread(bytes, 1U, sizeof(bytes) - 1U, file);
	fclose(file);
	bytes[count] = '\0';
	return strcmp(bytes, text) == 0;
}

static int
exists(
	const char *path)
{
	struct stat status;

	return lstat(path, &status) == 0;
}

static int
is_folder(
	const char *path)
{
	struct stat status;

	return lstat(path, &status) == 0 && S_ISDIR(status.st_mode);
}

static void
join(
	char *out,
	size_t size,
	const char *folder,
	const char *name)
{
	if ((size_t)snprintf(out, size, "%s/%s", folder, name) >= size) {
		fprintf(stderr, "path too long\n");
		exit(2);
	}
}

/* Ticks until nothing is being extracted. */
static void
run_extraction(void)
{
	int waited;

	for (waited = 0; waited < TEST_WAIT_MS; waited += 10) {
		test_app->now += 10U;
		if (fm_extract_tick(test_app) == 0)
			return;
		usleep(10000);
	}
	check("the extraction ends in time", 0);
	fm_extract_close(test_app);
}

/* Ticks until no file task runs. */
static void
run_tasks(void)
{
	int waited;

	for (waited = 0; waited < TEST_WAIT_MS; waited += 10) {
		test_app->now += 10U;
		if (fm_actions_tick(test_app) == 0)
			return;
		usleep(10000);
	}
	check("the tasks end in time", 0);
}

/* Writes an archive (a script for the stand-in unzip) and extracts it. */
static void
extract(
	const char *folder,
	const char *name,
	const char *script)
{
	char path[FM_PATH_MAX];

	join(path, sizeof(path), folder, name);
	write_file(path, script);
	set_folder(folder);
	test_message[0] = '\0';
	fm_extract_add(test_app, path);
	run_extraction();
}

/* Reads what a child's stream has, without waiting. */
static void
stream_fill(
	struct test_stream *stream)
{
	struct pollfd watch;
	ssize_t got;

	while (stream->ended == 0 && stream->count < sizeof(stream->bytes)) {
		watch.fd = stream->descriptor;
		watch.events = POLLIN;
		if (poll(&watch, 1, 0) <= 0)
			return;
		got = read(stream->descriptor, stream->bytes + stream->count, sizeof(stream->bytes) - stream->count);
		if (got <= 0) {
			stream->ended = 1;
			return;
		}
		stream->count += (size_t)got;
	}
}

/* The stand-in for libkeiland's processes: posix_spawnp with two pipes. */
int
kl_process_start(
	struct kl_app *app,
	const struct kl_process_options *options,
	struct kl_process **made)
{
	posix_spawn_file_actions_t actions;
	posix_spawnattr_t attributes;
	struct kl_process *process;
	int out[2];
	int err[2];
	int error;

	UNUSED_PARAMETER(app);
	*made = NULL;
	process = calloc(1U, sizeof(*process));
	if (process == NULL || pipe(out) != 0 || pipe(err) != 0)
		return ENOMEM;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, out[1], 1);
	posix_spawn_file_actions_adddup2(&actions, err[1], 2);
	posix_spawn_file_actions_addclose(&actions, out[0]);
	posix_spawn_file_actions_addclose(&actions, err[0]);
	posix_spawnattr_init(&attributes);
	posix_spawnattr_setpgroup(&attributes, 0);
	posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
	error = posix_spawnp(&process->child, options->argv[0], &actions, &attributes, (char *const *)options->argv, environ);
	posix_spawnattr_destroy(&attributes);
	posix_spawn_file_actions_destroy(&actions);
	close(out[1]);
	close(err[1]);
	if (error != 0) {
		close(out[0]);
		close(err[0]);
		free(process);
		return error;
	}
	process->output.descriptor = out[0];
	process->errors.descriptor = err[0];
	*made = process;
	return 0;
}

int
kl_process_read_line(
	struct kl_process *process,
	unsigned stream,
	char *line,
	size_t size)
{
	struct test_stream *from;
	char *end;
	size_t length;
	size_t taken;

	from = stream == KL_PROCESS_OUTPUT ? &process->output : &process->errors;
	stream_fill(from);
	end = memchr(from->bytes, '\n', from->count);
	if (end != NULL) {
		length = (size_t)(end - from->bytes);
		taken = length + 1U;
	} else if (from->ended && from->count != 0U) {
		length = from->count;
		taken = from->count;
	} else {
		return 0;
	}
	if (length >= size)
		length = size - 1U;
	memcpy(line, from->bytes, length);
	line[length] = '\0';
	memmove(from->bytes, from->bytes + taken, from->count - taken);
	from->count -= taken;
	return KL_PROCESS_LINE;
}

unsigned
kl_process_exit(
	const struct kl_process *process,
	int *code)
{
	struct kl_process *running;
	int status;

	running = (struct kl_process *)process;
	if (code != NULL)
		*code = 0;
	if (running->reaped == 0) {
		stream_fill(&running->output);
		stream_fill(&running->errors);
		if (running->output.ended == 0 || running->errors.ended == 0)
			return KL_PROCESS_RUNNING;
		if (waitpid(running->child, &status, WNOHANG) != running->child)
			return KL_PROCESS_RUNNING;
		running->reaped = 1;
		running->status = status;
	}
	if (WIFSIGNALED(running->status)) {
		if (code != NULL)
			*code = WTERMSIG(running->status);
		return KL_PROCESS_SIGNALED;
	}
	if (code != NULL)
		*code = WEXITSTATUS(running->status);
	return KL_PROCESS_EXITED;
}

int
kl_process_kill(
	struct kl_process *process,
	unsigned how)
{
	UNUSED_PARAMETER(how);
	/* The script and the sleep it started. */
	if (process->reaped == 0)
		kill(-process->child, SIGTERM);
	return 0;
}

void
kl_process_close(
	struct kl_process *process)
{
	int status;

	if (process->reaped == 0)
		(void)waitpid(process->child, &status, 0);
	close(process->output.descriptor);
	close(process->errors.descriptor);
	free(process);
}

/* What the window's parts would do, as far as the extraction and the undo need. */
struct fm_tab *
fm_ui_tab(
	struct fm_app *app)
{
	return app->tabs[app->tab_index];
}

void
fm_ui_message(
	struct fm_app *app,
	const char *message)
{
	UNUSED_PARAMETER(app);
	snprintf(test_message, sizeof(test_message), "%s", message);
}

void
fm_ui_message_typed(
	struct fm_app *app,
	const char *before,
	const char *typed,
	const char *after)
{
	UNUSED_PARAMETER(app);
	snprintf(test_message, sizeof(test_message), "%s%s%s", before, typed, after);
}

void
fm_ui_reload(
	struct fm_app *app,
	struct fm_tab *tab)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(tab);
	test_reloads++;
}

void
fm_log(
	const char *format,
	...)
{
	va_list arguments;

	va_start(arguments, format);
	printf("LOG ");
	vprintf(format, arguments);
	printf("\n");
	va_end(arguments);
}

int fm_rename_start(struct fm_app *a, const char *n, size_t s) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(n); UNUSED_PARAMETER(s); return 0; }
void fm_devices_mount_answer(struct fm_app *a, int c) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(c); }
int kl_launch(struct kl_app *a, const struct kl_launch_options *o) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(o); return 0; }
struct kl_settings *kl_settings_open(struct wl_display *d, const char *a) { UNUSED_PARAMETER(d); UNUSED_PARAMETER(a); return NULL; }
void kl_settings_close(struct kl_settings *s) { UNUSED_PARAMETER(s); }
int kl_settings_get(const struct kl_settings *s, const char *k, char *v, size_t z, unsigned *f) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(k); UNUSED_PARAMETER(v); UNUSED_PARAMETER(z); if (f != NULL) *f = 0U; return ENOENT; }
int kl_settings_set(struct kl_settings *s, const char *k, const char *v, uint32_t *r) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(k); UNUSED_PARAMETER(v); UNUSED_PARAMETER(r); return 0; }
int kl_settings_reset(struct kl_settings *s, const char *k, uint32_t *r) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(k); UNUSED_PARAMETER(r); return 0; }
int kl_recent_clear(void) { return 0; }
uint32_t kl_utf8_next(const char *s, size_t n, size_t *i) { UNUSED_PARAMETER(n); return (unsigned char)s[(*i)++]; }
