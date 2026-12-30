/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The record Image Viewer leaves in the trash names the whole path of the
 * image, however the image was named when it was opened: Files puts it
 * back where the record says.  Undo puts the images moved back where they
 * were, never over a file that is there.
 *
 *   test FOLDER	an empty folder of the test's own
 */

#include "userland/desktop/imageview/imageview.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;

static void check_record(const char *given, const char *expected);
static void check_undo(const char *root);
static void make_file(const char *path);
static void write_file(const char *path, const char *text);
static void expect(int condition, const char *what);
static int holds(const char *path, const char *text);
static int move_away(const char *path, char *trashed, char *record);

/* Runs the checks. */
int
main(
	int argc,
	char **argv)
{
	char root[1024];
	char expected[2048];

	/* The folder is the home, and holds the trash. */
	if (argc < 2 || chdir(argv[1]) != 0 || getcwd(root, sizeof(root)) == NULL)
		return 2;
	setenv("HOME", root, 1);
	unsetenv("XDG_DATA_HOME");
	(void)mkdir("Pictures", 0755);

	/* Undo, before anything else is moved. */
	check_undo(root);

	/* A path from the working folder. */
	snprintf(expected, sizeof(expected), "Path=%s/Pictures/a.png\n", root);
	check_record("Pictures/a.png", expected);

	/* A bare name. */
	snprintf(expected, sizeof(expected), "Path=%s/b.png\n", root);
	check_record("b.png", expected);

	/* A path through the parent. */
	snprintf(expected, sizeof(expected), "Path=%s/c.png\n", root);
	check_record("Pictures/../c.png", expected);

	/* The outcome. */
	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* Moves a new file to the trash, and compares the path its record names. */
static void
check_record(
	const char *given,
	const char *expected)
{
	char trashed[4096];
	char record[8192];
	char text[4096];
	const char *base;
	char *files;
	FILE *file;
	size_t length;
	int error;

	/* The file, into the trash. */
	make_file(given);
	error = iv_share_trash(given, trashed, sizeof(trashed));
	files = error == 0 ? strstr(trashed, "/files/") : NULL;
	if (files == NULL || access(trashed, F_OK) != 0 || access(given, F_OK) == 0) {
		printf("FAIL %s: not in the trash (error %d)\n", given, error);
		failures++;
		return;
	}

	/* Its record, read whole. */
	base = files + strlen("/files/");
	snprintf(record, sizeof(record), "%.*s/info/%s.trashinfo", (int)(files - trashed), trashed, base);
	file = fopen(record, "r");
	length = 0;
	if (file != NULL) {
		length = fread(text, 1, sizeof(text) - 1, file);
		fclose(file);
	}
	text[length] = '\0';

	/* The path it names. */
	if (strstr(text, expected) == NULL) {
		printf("FAIL %s: want %s got %s\n", given, expected, text);
		failures++;
	}
}

/* Makes a small file. */
static void
make_file(
	const char *path)
{
	/* A few bytes are enough: nothing decodes it. */
	write_file(path, "image");
}

/* Writes a file of the given text. */
static void
write_file(
	const char *path,
	const char *text)
{
	FILE *file;

	/* The whole text, or the test cannot go on. */
	file = fopen(path, "w");
	if (file == NULL)
		exit(2);
	fputs(text, file);
	fclose(file);
}

/* Counts and names a check that does not hold. */
static void
expect(
	int condition,
	const char *what)
{
	/* A check that holds says nothing. */
	if (condition)
		return;

	/* One that does not is named. */
	printf("FAIL %s\n", what);
	failures++;
}

/* Tells whether a file is there with exactly the given text. */
static int
holds(
	const char *path,
	const char *text)
{
	char read_text[256];
	size_t length;
	FILE *file;

	/* A file that is not there holds nothing. */
	file = fopen(path, "r");
	if (file == NULL)
		return 0;

	/* Its whole text, compared. */
	length = fread(read_text, 1, sizeof(read_text) - 1, file);
	fclose(file);
	read_text[length] = '\0';
	if (strcmp(read_text, text) != 0)
		return 0;

	/* The same. */
	return 1;
}

/* Moves a file to the trash, giving its path there and its record's; returns nonzero when it went. */
static int
move_away(
	const char *path,
	char *trashed,
	char *record)
{
	char *files;
	int error;

	/* The file, into the trash. */
	error = iv_share_trash(path, trashed, 4096);
	if (error != 0)
		return 0;

	/* The record beside it. */
	files = strstr(trashed, "/files/");
	if (files == NULL)
		return 0;
	snprintf(record, 4096, "%.*s/info/%s.trashinfo", (int)(files - trashed), trashed, files + strlen("/files/"));
	return 1;
}

/* Puts images back in every way it can go (the folder is empty of them again after). */
static void
check_undo(
	const char *root)
{
	char trashed[4096];
	char record[4096];
	char other[4096];
	char other_record[4096];
	char path[1024];
	char expected[2048];
	char name[64];
	char first[4096];
	char first_record[4096];
	int moved;
	int back;
	int index;
	int error;

	/* Nothing was moved yet. */
	expect(iv_share_can_undo() == 0, "nothing: can undo");
	error = iv_share_undo(path, sizeof(path));
	expect(error == ENOENT, "nothing: ENOENT");

	/* One image back: the same bytes, nothing left in the trash, a whole path. */
	write_file("Pictures/a.png", "first");
	moved = move_away("Pictures/a.png", trashed, record);
	expect(moved && iv_share_can_undo() == 1, "one: moved");
	error = iv_share_undo(path, sizeof(path));
	snprintf(expected, sizeof(expected), "%s/Pictures/a.png", root);
	expect(error == 0, "one: undone");
	expect(strcmp(path, expected) == 0, "one: absolute path");
	expect(holds("Pictures/a.png", "first"), "one: same bytes");
	expect(access(trashed, F_OK) != 0, "one: gone from trash files");
	expect(access(record, F_OK) != 0, "one: record gone");
	expect(iv_share_can_undo() == 0, "one: nothing left");

	/* Two images, the newest first. */
	write_file("Pictures/b.png", "second");
	moved = move_away("Pictures/a.png", trashed, record);
	expect(moved, "two: a moved");
	moved = move_away("Pictures/b.png", other, other_record);
	expect(moved, "two: b moved");
	error = iv_share_undo(path, sizeof(path));
	expect(error == 0 && strstr(path, "/b.png") != NULL && holds("Pictures/b.png", "second"), "two: b first");
	expect(access("Pictures/a.png", F_OK) != 0, "two: a still away");
	error = iv_share_undo(path, sizeof(path));
	expect(error == 0 && strstr(path, "/a.png") != NULL && holds("Pictures/a.png", "first"), "two: then a");

	/* Another file where it was: nothing is touched, and it goes back once the file is moved aside. */
	moved = move_away("Pictures/a.png", trashed, record);
	expect(moved, "taken: moved");
	write_file("Pictures/a.png", "other");
	error = iv_share_undo(path, sizeof(path));
	expect(error == EEXIST, "taken: EEXIST");
	expect(holds("Pictures/a.png", "other"), "taken: the other file as it was");
	expect(holds(trashed, "first") && access(record, F_OK) == 0, "taken: still in the trash with its record");
	expect(rename("Pictures/a.png", "Pictures/aside.png") == 0, "taken: moved aside");
	error = iv_share_undo(path, sizeof(path));
	expect(error == 0 && holds("Pictures/a.png", "first"), "taken: then back");
	expect(holds("Pictures/aside.png", "other"), "taken: the aside file kept");

	/* The trash's file gone. */
	moved = move_away("Pictures/b.png", trashed, record);
	expect(moved, "emptied: moved");
	expect(unlink(trashed) == 0, "emptied: removed from the trash");
	error = iv_share_undo(path, sizeof(path));
	expect(error == ENOENT && iv_share_can_undo() == 0, "emptied: ENOENT and forgotten");

	/* Another file of the same name in the trash (the record names another path). */
	write_file("Pictures/b.png", "second");
	moved = move_away("Pictures/b.png", trashed, record);
	expect(moved, "replaced: moved");
	snprintf(expected, sizeof(expected), "[Trash Info]\nPath=%s/elsewhere.png\nDeletionDate=2026-01-01T00:00:00\n", root);
	write_file(record, expected);
	error = iv_share_undo(path, sizeof(path));
	expect(error == ENOENT && iv_share_can_undo() == 0, "replaced: ENOENT and forgotten");
	expect(holds(trashed, "second") && access(record, F_OK) == 0, "replaced: the trash as it was");
	expect(access("Pictures/b.png", F_OK) != 0, "replaced: nothing put back");

	/* The folder it was in gone: told apart, and kept to try again. */
	expect(mkdir("Gone", 0755) == 0, "gone: folder");
	write_file("Gone/g.png", "gone");
	moved = move_away("Gone/g.png", trashed, record);
	expect(moved && rmdir("Gone") == 0, "gone: moved and folder removed");
	error = iv_share_undo(path, sizeof(path));
	expect(error == ENOTDIR && iv_share_can_undo() == 1, "gone: ENOTDIR and remembered");
	expect(holds(trashed, "gone"), "gone: still in the trash");
	expect(mkdir("Gone", 0755) == 0, "gone: folder back");
	error = iv_share_undo(path, sizeof(path));
	expect(error == 0 && holds("Gone/g.png", "gone"), "gone: then back");

	/* Seventeen: sixteen come back, the oldest stays in the trash. */
	first[0] = '\0';
	for (index = 0; index < 17; index++) {
		snprintf(name, sizeof(name), "Pictures/n%d.png", index);
		write_file(name, name);
		moved = move_away(name, trashed, record);
		expect(moved, "seventeen: moved");
		if (index == 0) {
			snprintf(first, sizeof(first), "%s", trashed);
			snprintf(first_record, sizeof(first_record), "%s", record);
		}
	}
	back = 0;
	for (index = 0; index < 16; index++) {
		error = iv_share_undo(path, sizeof(path));
		snprintf(name, sizeof(name), "Pictures/n%d.png", 16 - index);
		if (error == 0 && holds(name, name))
			back++;
	}
	expect(back == 16, "seventeen: sixteen back");
	error = iv_share_undo(path, sizeof(path));
	expect(error == ENOENT, "seventeen: the oldest forgotten");
	expect(holds(first, "Pictures/n0.png") && access(first_record, F_OK) == 0, "seventeen: the oldest still in the trash");
}
