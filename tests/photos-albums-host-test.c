/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks renaming, deleting and taking photos out of Photos' albums against
 * a library of its own under HOME_DIR, with the real mediastorage program
 * (built for the host by photos-albums-host-test.sh): the rows that take a
 * photo out of an album (X) and delete an album (D) leave every photo's
 * record and file, the other albums and the fields mediastorage does not
 * know.
 *
 *   photos-albums-host-test MEDIASTORAGE HOME_DIR
 *
 * Built with -DPHOTOS_ALBUMS_STUBS it is the stand-ins mediastorage's import
 * and notice need instead.  Nothing outside HOME_DIR is written.
 */

#ifdef PHOTOS_ALBUMS_STUBS

#include "userland/desktop/photos/photos.h"
#include "userland/desktop/mediastorage/notify.h"

#include <errno.h>

/* mediastorage's import is not run by these checks. */
int
ph_import(
	const char *root,
	const char *source,
	struct ph_import_result *result)
{
	(void)root;
	(void)source;
	(void)result;
	return ENOTSUP;
}

/* Nothing was left by an import. */
void
ph_import_clean(
	const char *root)
{
	(void)root;
}

/* No compositor is told. */
void
media_db_notify(void)
{
}

#else

#include "userland/desktop/photos/photos.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* The photos' and the albums' ids of the library the checks make. */
#define PHOTO_1		"11111111111111111111111111111111"
#define PHOTO_2		"22222222222222222222222222222222"
#define PHOTO_3		"33333333333333333333333333333333"
#define ALBUM_TRIP	"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define ALBUM_TESTS	"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
#define UNKNOWN_ID	"99999999999999999999999999999999"

/* The files of the three photos, under the library. */
static const char *const photo_files[3] = {
	"Files/2026/01/01/one.png",
	"Files/2026/01/02/two.png",
	"Files/2026/01/03/three.png"
};

static int checks;
static int failures;

/* The host's program, the library and the file of an update's rows. */
static const char *mediastorage;
static char library_root[PH_PATH_MAX];
static char rows_path[PH_PATH_MAX];
static char output_path[PH_PATH_MAX];

static void expect(int good, const char *what);
static void library_write(void);
static void file_write(const char *path, const char *text);
static char *file_read(const char *path);
static int run(const char *command, const char *rows);
static void reload(void);
static const struct ph_album *album_of(const char *id);
static void check_files(const char *what);
static void check_cli(void);

/*
 * Runs the checks.
 */
int
main(
	int argc,
	char **argv)
{
	if (argc < 3) {
		printf("usage: photos-albums-host-test MEDIASTORAGE HOME_DIR\n");
		return 2;
	}
	mediastorage = argv[1];
	(void)snprintf(library_root, sizeof(library_root), "%s/Pictures/Media", argv[2]);
	(void)snprintf(rows_path, sizeof(rows_path), "%s/rows", argv[2]);
	(void)snprintf(output_path, sizeof(output_path), "%s/snapshot", argv[2]);

	check_cli();

	if (failures != 0) {
		printf("photos-albums-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("photos-albums-host-test: PASS (%d checks)\n", checks);
	return 0;
}

/* The log of the program under test, not asked for. */
void
ph_log(
	const char *format,
	...)
{
	(void)format;
}

/* Counts a check, and says one that failed. */
static void
expect(
	int good,
	const char *what)
{
	checks++;
	if (good)
		return;
	failures++;
	printf("FAIL %s\n", what);
}

/* Writes a whole file. */
static void
file_write(
	const char *path,
	const char *text)
{
	FILE *output;

	output = fopen(path, "w");
	if (output == NULL) {
		printf("cannot write %s\n", path);
		exit(2);
	}
	(void)fputs(text, output);
	(void)fclose(output);
}

/* Reads a whole file (NULL when it is not there). */
static char *
file_read(
	const char *path)
{
	static char text[4][65536];
	static int next;
	FILE *input;
	size_t got;
	char *held;

	input = fopen(path, "r");
	if (input == NULL)
		return NULL;
	held = text[next];
	next = (next + 1) % 4;
	got = fread(held, 1U, sizeof(text[0]) - 1U, input);
	held[got] = '\0';
	(void)fclose(input);
	return held;
}

/* Makes the library anew: three photos with their files, two albums, one field mediastorage does not know. */
static void
library_write(void)
{
	static const char *const ids[3] = {PHOTO_1, PHOTO_2, PHOTO_3};
	static char json[8192];
	char path[PH_PATH_MAX * 2U];
	char command[PH_PATH_MAX * 2U];
	size_t used;
	size_t index;

	(void)snprintf(command, sizeof(command), "mkdir -p '%s/Files/2026/01/01' '%s/Files/2026/01/02' '%s/Files/2026/01/03'",
	    library_root, library_root, library_root);
	if (system(command) != 0)
		exit(2);
	used = (size_t)snprintf(json, sizeof(json), "{\"version\":1,\"media\":[");
	for (index = 0U; index < 3U; index++) {
		(void)snprintf(path, sizeof(path), "%s/%s", library_root, photo_files[index]);
		file_write(path, "picture");
		used += (size_t)snprintf(json + used, sizeof(json) - used,
		    "%s{\"id\":\"%s\",\"sha256\":\"%064zu\",\"path\":\"%s\",\"original_name\":\"p.png\",\"size\":7,\"taken\":%zu,"
		    "\"imported\":1,\"width\":0,\"height\":0,\"favorite\":0,\"turns\":0}",
		    index == 0U ? "" : ",", ids[index], index + 1U, photo_files[index], 1000000U - index);
	}
	(void)snprintf(json + used, sizeof(json) - used,
	    "],\"albums\":[{\"id\":\"%s\",\"name\":\"Trip\",\"members\":[\"%s\",\"%s\",\"%s\"],\"color\":\"red\"},"
	    "{\"id\":\"%s\",\"name\":\"Tests\",\"members\":[\"%s\"]}]}\n",
	    ALBUM_TRIP, PHOTO_1, PHOTO_2, PHOTO_3, ALBUM_TESTS, PHOTO_1);
	(void)snprintf(path, sizeof(path), "%s/metadata.db", library_root);
	file_write(path, json);
}

/* Runs mediastorage on the library with rows on its input: its exit status; the snapshot goes to a file. */
static int
run(
	const char *command,
	const char *rows)
{
	char line[PH_PATH_MAX * 5U];
	int status;

	file_write(rows_path, rows);
	(void)snprintf(line, sizeof(line), "'%s' %s '--root=%s' --no-notify < '%s' > '%s' 2>/dev/null",
	    mediastorage, command, library_root, rows_path, output_path);
	status = system(line);
	if (!WIFEXITED(status))
		return -1;
	return WEXITSTATUS(status);
}

/* Reads the library again, as Photos does on opening. */
static void
reload(void)
{
	char root[PH_PATH_MAX];
	FILE *input;
	int status;

	status = run("list", "");
	expect(status == 0, "the library is listed");
	ph_library_release();
	input = fopen(output_path, "r");
	expect(input != NULL, "a snapshot was written");
	if (input == NULL)
		return;
	status = ph_snapshot_read(input, root, sizeof(root));
	(void)fclose(input);
	expect(status == 0, "the snapshot is read");
}

/* The album of an id (NULL when the library has none). */
static const struct ph_album *
album_of(
	const char *id)
{
	const struct ph_album *albums;
	size_t count;
	size_t index;

	albums = ph_albums(&count);
	for (index = 0U; index < count; index++) {
		if (strcmp(albums[index].id, id) == 0)
			return &albums[index];
	}
	return NULL;
}

/* Every photo keeps its record and its file. */
static void
check_files(
	const char *what)
{
	char path[PH_PATH_MAX * 2U];
	struct stat status;
	size_t count;
	size_t index;
	char *text;

	(void)ph_photos(&count);
	expect(count == 3U, what);
	for (index = 0U; index < 3U; index++) {
		(void)snprintf(path, sizeof(path), "%s/%s", library_root, photo_files[index]);
		expect(stat(path, &status) == 0, what);
		text = file_read(path);
		expect(text != NULL && strcmp(text, "picture") == 0, what);
	}
}

/* The two new rows of mediastorage apply, and what they leave alone. */
static void
check_cli(void)
{
	const struct ph_album *album;
	char database[PH_PATH_MAX * 2U];
	char *before;
	char *after;
	int status;

	library_write();
	(void)snprintf(database, sizeof(database), "%s/metadata.db", library_root);

	/* One photo out of one album. */
	status = run("apply", "X\t" ALBUM_TRIP "\t" PHOTO_2 "\n");
	expect(status == 0, "X is applied");
	reload();
	album = album_of(ALBUM_TRIP);
	expect(album != NULL && album->count == 2U, "Trip has two photos left");
	expect(album != NULL && ph_album_has(album, PHOTO_1) && ph_album_has(album, PHOTO_3), "the others stay in Trip");
	album = album_of(ALBUM_TESTS);
	expect(album != NULL && album->count == 1U, "Tests is as it was");
	check_files("X keeps every photo");
	after = file_read(database);
	expect(after != NULL && strstr(after, "\"color\"") != NULL && strstr(after, "\"red\"") != NULL, "X keeps the unknown field");

	/* A row for what is not there changes nothing and succeeds. */
	before = file_read(database);
	status = run("apply", "X\t" UNKNOWN_ID "\t" PHOTO_1 "\n" "X\t" ALBUM_TRIP "\t" UNKNOWN_ID "\n" "X\t" ALBUM_TRIP "\t" PHOTO_2 "\n"
	    "D\t" UNKNOWN_ID "\n");
	expect(status == 0, "rows for what is not there succeed");
	after = file_read(database);
	expect(before != NULL && after != NULL && strcmp(before, after) == 0, "and leave the database as it was");

	/* An album deleted; its photos stay, the other album and its unknown field too. */
	status = run("apply", "D\t" ALBUM_TESTS "\n");
	expect(status == 0, "D is applied");
	reload();
	expect(album_of(ALBUM_TESTS) == NULL, "the album is gone");
	album = album_of(ALBUM_TRIP);
	expect(album != NULL && album->count == 2U, "Trip stays");
	check_files("D keeps every photo");
	after = file_read(database);
	expect(after != NULL && strstr(after, "Tests") == NULL && strstr(after, "\"red\"") != NULL, "only its record left the database");

	/* The last album, and one that does not exist any more. */
	status = run("apply", "D\t" ALBUM_TRIP "\n" "D\t" ALBUM_TESTS "\n" "X\t" ALBUM_TRIP "\t" PHOTO_1 "\n");
	expect(status == 0, "the last album is deleted");
	reload();
	expect(album_of(ALBUM_TRIP) == NULL, "no album is left");
	check_files("and every photo stays");

	/* A row mediastorage does not know refuses the whole update. */
	library_write();
	before = file_read(database);
	status = run("apply", "D\t" ALBUM_TESTS "\n" "Z\t" ALBUM_TRIP "\n");
	expect(status != 0, "an unknown row is refused");
	after = file_read(database);
	expect(before != NULL && after != NULL && strcmp(before, after) == 0, "and nothing is written");

	/* A database that cannot be read is left as it is. */
	file_write(database, "{\"version\":1,\"media\":[");
	status = run("apply", "D\t" ALBUM_TESTS "\n");
	expect(status != 0, "a broken database is refused");
	after = file_read(database);
	expect(after != NULL && strcmp(after, "{\"version\":1,\"media\":[") == 0, "and not replaced");
}

#endif
