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
 * know.  Photos' window code (main.c, built into this test) sends what the
 * model lost: a removal stays noted until an update that carried it is
 * saved, also across a failed update and one made while another is under
 * way.  Then the window itself is used: the album card, the keys typed in
 * it, a click on an album of the card, a right click on an album in the
 * lists, the Album menu's actions and the deletion's question, ending with
 * the library read again as on the next opening.  Each step's frame is
 * written as a PNG under SHOTS_DIR.
 *
 *   photos-albums-host-test MEDIASTORAGE HOME_DIR FONT FALLBACK SHOTS_DIR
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

#define main photos_unused_main
#include "userland/desktop/photos/main.c"
#undef main

#include <sys/stat.h>
#include <sys/wait.h>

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

/* The window of Photos under test. */
static struct ph_window window_under_test;

/* The update the compositor holds: its rows, its number (0 for none) and the number to give the next. */
static char update_rows[65536];
static uint32_t update_request;
static uint32_t update_next = 1U;
static int update_answer_ready;
static int update_answer;

/* The window's size, its frames' folder, and the context menu asked for last (its items; -1 for none). */
#define WINDOW_WIDTH	1040
#define WINDOW_HEIGHT	700
static const char *shots_folder;
static int popup_items = -1;
static uint64_t frame_now = 1000000000U;

static void expect(int good, const char *what);
static void library_write(void);
static void file_write(const char *path, const char *text);
static char *file_read(const char *path);
static int run(const char *command, const char *rows);
static void reload(void);
static const struct ph_album *album_of(const char *id);
static void check_files(const char *what);
static void check_cli(void);
static void window_open(void);
static void update_finish(int error);
static int update_has(const char *row);
static void check_sending(void);
static void check_window(const char *font, const char *fallback);
static void view_start(void);
static void frame(void);
static void shot(const char *name);
static void key(uint32_t code, unsigned modifiers);
static void type(const char *text);
static void act(unsigned action);
static void click(double x, double y);
static void right_click(const char *name);
static void save(void);
static const struct ph_album *album_named(const char *name);
static void expect_notice(const char *notice, const char *what);

/*
 * Runs the checks.
 */
int
main(
	int argc,
	char **argv)
{
	if (argc < 6) {
		printf("usage: photos-albums-host-test MEDIASTORAGE HOME_DIR FONT FALLBACK SHOTS_DIR\n");
		return 2;
	}
	mediastorage = argv[1];
	(void)snprintf(library_root, sizeof(library_root), "%s/Pictures/Media", argv[2]);
	(void)snprintf(rows_path, sizeof(rows_path), "%s/rows", argv[2]);
	(void)snprintf(output_path, sizeof(output_path), "%s/snapshot", argv[2]);

	shots_folder = argv[5];

	check_cli();
	check_sending();
	check_window(argv[3], argv[4]);

	if (failures != 0) {
		printf("photos-albums-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("photos-albums-host-test: PASS (%d checks)\n", checks);
	return 0;
}

/* The stand-in for the compositor: it takes an update's rows and holds them until the check answers. */
int
kl_system_media_apply_begin(
	struct kl_system *system,
	int descriptor,
	uint32_t *request)
{
	ssize_t got;
	size_t used;

	(void)system;
	used = 0U;
	for (;;) {
		got = read(descriptor, update_rows + used, sizeof(update_rows) - 1U - used);
		if (got <= 0)
			break;
		used += (size_t)got;
	}
	update_rows[used] = '\0';
	update_request = update_next++;
	update_answer_ready = 0;
	*request = update_request;
	return 0;
}

/* The stand-in for the compositor's answers: the one the check gave, once. */
int
kl_system_media_take(
	struct kl_system *system,
	uint32_t *request,
	int *error,
	int *descriptor)
{
	(void)system;
	if (!update_answer_ready)
		return 0;
	update_answer_ready = 0;
	*request = update_request;
	*error = update_answer;
	*descriptor = -1;
	return 1;
}

/* The stand-in for the clock. */
uint64_t
kl_clock_us(void)
{
	return 1000000000U;
}

/* The stand-in for the compositor's context menu: its items are noted. */
int
kl_window_popup_menu(
	struct kl_window *window,
	const struct kl_menu_entry *entries,
	size_t count,
	int x,
	int y)
{
	(void)window;
	(void)entries;
	(void)x;
	(void)y;
	popup_items = (int)count;
	return 0;
}

/* Stand-ins for what only a turn of a photo and the desktop's colours reach. */
int
ph_turn(
	const struct kl_image *picture,
	int turns,
	struct kl_image *turned)
{
	(void)picture;
	(void)turns;
	(void)turned;
	return ENOTSUP;
}

unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;
	return 0U;
}

/* The media worker's stand-ins: idle, and nothing asked of it matters here. */
int
ph_media_worker_busy(void)
{
	return 0;
}

int
ph_media_worker_queue(
	const char *path,
	int notice)
{
	(void)path;
	(void)notice;
	return 0;
}

int
ph_media_worker_remove(
	const char (*ids)[PH_ID_SIZE],
	size_t count)
{
	(void)ids;
	(void)count;
	return 0;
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

/* The window anew, on the library read, with the compositor reached. */
static void
window_open(void)
{
	memset(&window_under_test, 0, sizeof(window_under_test));
	window_under_test.system = (struct kl_system *)&window_under_test;
	update_request = 0U;
	update_rows[0] = '\0';
}

/* Ends the update under way: with error 0 mediastorage saves its rows first. */
static void
update_finish(
	int error)
{
	int status;

	if (error == 0) {
		status = run("apply", update_rows);
		expect(status == 0, "mediastorage saves the update");
	}
	update_answer = error;
	update_answer_ready = 1;
	ph_marks_taken(&window_under_test);
}

/* Whether the update holds a row, whole. */
static int
update_has(
	const char *row)
{
	const char *found;

	found = strstr(update_rows, row);
	return found != NULL && (found == update_rows || found[-1] == '\n');
}

/* The removals reach the database once, also past a failure and an update under way. */
static void
check_sending(void)
{
	const struct ph_album *album;
	const char *album_id;
	const char *photo_id;
	size_t count;
	size_t index;
	size_t trip;
	int status;
	int more;

	library_write();
	reload();
	window_open();
	trip = (size_t)(album_of(ALBUM_TRIP) - ph_albums(&count));

	/* One photo out of Trip: the update says only that, so no other album is made again. */
	status = ph_album_drop(trip, PHOTO_2);
	expect(status == 0, "the photo is taken out of the model");
	expect(ph_album_drop(trip, PHOTO_2) == ENOENT, "and not twice");
	window_under_test.view.save = 1;
	ph_marks(&window_under_test);
	expect(update_has("X\t" ALBUM_TRIP "\t" PHOTO_2 "\n"), "the update takes it out");
	expect(strstr(update_rows, "A\t") == NULL && strstr(update_rows, "M\t") == NULL, "and writes no album");

	/* The update fails: the person is told, and the removal waits. */
	update_finish(EIO);
	expect(window_under_test.marks_failed == 1, "the failure is kept");
	expect(strcmp(window_under_test.view.notice, "The media changes could not be saved.") == 0, "and said");

	/* The next save carries it again (as a refresh asks). */
	update_rows[0] = '\0';
	window_under_test.view.save = 1;
	ph_marks(&window_under_test);
	expect(update_has("X\t" ALBUM_TRIP "\t" PHOTO_2 "\n"), "the next update takes it out again");

	/* An album deleted while that update is under way waits for the next one. */
	index = (size_t)(album_of(ALBUM_TESTS) - ph_albums(&count));
	status = ph_album_delete(index);
	expect(status == 0, "Tests is deleted");
	window_under_test.view.save = 1;
	ph_marks(&window_under_test);
	expect(strstr(update_rows, "D\t") == NULL, "no second update while one is under way");
	update_finish(0);
	more = ph_unlinked_row(0U, &album_id, &photo_id);
	expect(more == 1 && strcmp(album_id, ALBUM_TESTS) == 0 && photo_id[0] == '\0', "the deletion is still noted");
	expect(ph_unlinked_row(1U, &album_id, &photo_id) == 0, "and the saved removal is not");
	ph_marks(&window_under_test);
	expect(update_has("D\t" ALBUM_TESTS "\n"), "the next update deletes it");
	expect(strstr(update_rows, "X\t") == NULL, "and only that");
	update_finish(0);
	expect(ph_unlinked_row(0U, &album_id, &photo_id) == 0, "nothing is left to save");
	reload();
	album = album_of(ALBUM_TRIP);
	expect(album != NULL && album->count == 2U && !ph_album_has(album, PHOTO_2), "the database has Trip without the photo");
	expect(album_of(ALBUM_TESTS) == NULL, "and no Tests");
	check_files("every photo stays");

	/* Taken out and put back before the save: it stays in the album. */
	trip = (size_t)(album_of(ALBUM_TRIP) - ph_albums(&count));
	status = ph_album_drop(trip, PHOTO_1);
	expect(status == 0, "a photo is taken out");
	status = ph_album_add(trip, PHOTO_1);
	expect(status == 0, "and put back");
	window_under_test.view.save = 1;
	ph_marks(&window_under_test);
	update_finish(0);
	reload();
	album = album_of(ALBUM_TRIP);
	expect(album != NULL && ph_album_has(album, PHOTO_1), "it is in the album");

	/* A removal noted outlives the library read again; an album deleted needs none of its own. */
	trip = (size_t)(album_of(ALBUM_TRIP) - ph_albums(&count));
	status = ph_album_drop(trip, PHOTO_3);
	expect(status == 0, "another photo is taken out");
	ph_library_release();
	more = ph_unlinked_row(0U, &album_id, &photo_id);
	expect(more == 1 && strcmp(photo_id, PHOTO_3) == 0, "the note outlives the library");
	reload();
	trip = (size_t)(album_of(ALBUM_TRIP) - ph_albums(&count));
	status = ph_album_delete(trip);
	expect(status == 0, "then the album is deleted");
	window_under_test.view.save = 1;
	ph_marks(&window_under_test);
	expect(update_has("D\t" ALBUM_TRIP "\n") && strstr(update_rows, "X\t") == NULL && strstr(update_rows, "A\t") == NULL,
	    "the update deletes the album and writes nothing of it");
	update_finish(0);
	reload();
	expect(album_of(ALBUM_TRIP) == NULL, "it is gone");
	check_files("and every photo stays");
	ph_library_release();
}

/* The view of the window on the library as read. */
static void
view_start(void)
{
	struct kl_image picture;
	struct ph_result result;
	static const uint32_t colours[3] = {0xff5b8def, 0xfff2a65a, 0xff5bbd72};
	size_t count;
	size_t index;
	int pixel;
	int status;

	status = ph_view_reset(&window_under_test.view);
	expect(status == 0, "the view starts");

	/* A plain picture for each thumbnail, so that the frames show which is which. */
	(void)ph_photos(&count);
	for (index = 0U; index < count; index++) {
		status = kl_image_create(&picture, PH_THUMB_SIDE, PH_THUMB_SIDE);
		if (status != 0)
			continue;
		for (pixel = 0; pixel < PH_THUMB_SIDE * PH_THUMB_SIDE; pixel++)
			picture.pixels[pixel] = colours[index % 3U];
		memset(&result, 0, sizeof(result));
		result.photo = index;
		result.generation = window_under_test.view.generation;
		result.image = picture;
		ph_view_result(&window_under_test.view, &result);
	}
}

/* Draws one frame and gives the view the keys no widget took, as ph_draw does. */
static void
frame(void)
{
	struct kl_event event;
	int taken;

	frame_now += 16000U;
	ph_draw_view(&window_under_test, frame_now);
	for (;;) {
		taken = kl_ui_take(window_under_test.ui, &event);
		if (!taken)
			break;
		if (event.kind == KL_EVENT_KEY && !ph_confirming(&window_under_test))
			ph_view_key(&window_under_test.view, event.code, event.modifiers, frame_now);
	}
}

/* Writes the frame drawn as a PNG. */
static void
shot(
	const char *name)
{
	unsigned char *png;
	char path[PH_PATH_MAX];
	FILE *output;
	size_t size;
	int status;

	frame();
	frame();
	status = kl_picture_png(window_under_test.pixels, WINDOW_WIDTH, WINDOW_HEIGHT, WINDOW_WIDTH, &png, &size);
	expect(status == 0, "the frame is written");
	if (status != 0)
		return;
	(void)snprintf(path, sizeof(path), "%s/%s.png", shots_folder, name);
	output = fopen(path, "w");
	if (output != NULL) {
		(void)fwrite(png, 1U, size, output);
		(void)fclose(output);
	}
	free(png);
}

/* One key pressed and released, and a frame that takes it. */
static void
key(
	uint32_t code,
	unsigned modifiers)
{
	(void)kl_ui_key(window_under_test.ui, code, 1, modifiers);
	(void)kl_ui_key(window_under_test.ui, code, 0, modifiers);
	frame();
}

/* Types letters, digits and spaces, by their key codes. */
static void
type(
	const char *text)
{
	static const char letters[] = "qwertyuiopasdfghjklzxcvbnm";
	static const uint32_t codes[] = {
		16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 30, 31, 32, 33, 34, 35, 36, 37, 38, 44, 45, 46, 47, 48, 49, 50
	};
	const char *found;
	unsigned modifiers;
	uint32_t code;
	char lower;

	for (; *text != '\0'; text++) {
		modifiers = 0U;
		lower = *text;
		if (lower >= 'A' && lower <= 'Z') {
			modifiers = KL_MOD_SHIFT;
			lower = (char)(lower - 'A' + 'a');
		}
		found = strchr(letters, lower);
		code = 57U;
		if (lower >= '1' && lower <= '9')
			code = 2U + (uint32_t)(lower - '1');
		else if (lower == '0')
			code = 11U;
		else if (lower != ' ' && found != NULL)
			code = codes[found - letters];
		key(code, modifiers);
	}
}

/* An action of the menu, then a frame. */
static void
act(
	unsigned action)
{
	ph_view_action(&window_under_test.view, action, frame_now);
	frame();
}

/* A click of the left button at a place of the window. */
static void
click(
	double x,
	double y)
{
	(void)kl_ui_pointer_motion(window_under_test.ui, x, y);
	frame();
	(void)kl_ui_pointer_button(window_under_test.ui, 1, frame_now);
	frame();
	(void)kl_ui_pointer_button(window_under_test.ui, 0, frame_now);
	frame();
	frame();
}

/* A right click on the row of the album of a name in the lists (the albums are in the order of their names). */
static void
right_click(
	const char *name)
{
	struct kl_window_event event;
	const struct kl_rect *area;
	const struct ph_album *albums;
	size_t count;
	int album_row;

	albums = ph_albums(&count);
	album_row = (int)(album_named(name) - albums);
	area = &window_under_test.view.lists_area;
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_BUTTON;
	event.code = KL_BUTTON_RIGHT;
	event.pressed = 1;
	event.x = area->x + 60;
	event.y = area->y + 2 * 44 + 36 + album_row * 52 + 20;
	popup_items = -1;
	(void)ph_album_context(&window_under_test, &event);
	frame();
}

/* Sends what changed, the compositor's stand-in saving it. */
static void
save(void)
{
	ph_marks(&window_under_test);
	expect(window_under_test.marks_request != 0U, "an update is sent");
	update_finish(0);
}

/* The album of a name (NULL when there is none). */
static const struct ph_album *
album_named(
	const char *name)
{
	const struct ph_album *albums;
	size_t count;
	size_t index;

	albums = ph_albums(&count);
	for (index = 0U; index < count; index++) {
		if (strcmp(albums[index].name, name) == 0)
			return &albums[index];
	}
	return NULL;
}

/* The notice shown. */
static void
expect_notice(
	const char *notice,
	const char *what)
{
	int same;

	same = strcmp(window_under_test.view.notice, notice);
	expect(same == 0, what);
	if (same != 0)
		printf("  notice \"%s\"\n", window_under_test.view.notice);
}

/*
 * Makes an album, adds photos, renames it, takes photos out, deletes it and
 * opens the library again, using the window.
 */
static void
check_window(
	const char *font,
	const char *fallback)
{
	static uint32_t pixels[WINDOW_WIDTH * WINDOW_HEIGHT];
	struct ph_window *photos;
	struct ph_view_keep keep;
	const struct ph_album *album;
	size_t count;
	int status;

	/* The library and the window: its text, widgets and canvas, without a compositor. */
	library_write();
	reload();
	window_open();
	photos = &window_under_test;
	status = kl_text_open(&photos->text, font, fallback);
	expect(status == 0, "the fonts open");
	status = ph_view_init(&photos->view);
	expect(status == 0, "the view is made");
	photos->ui = kl_ui_create();
	photos->pixels = pixels;
	photos->scale = KL_SCALE_BASE;
	photos->width = WINDOW_WIDTH;
	photos->height = WINDOW_HEIGHT;
	photos->logical_width = WINDOW_WIDTH;
	photos->logical_height = WINDOW_HEIGHT;
	status = kl_canvas_init(&photos->canvas, pixels, WINDOW_WIDTH, WINDOW_WIDTH, WINDOW_HEIGHT);
	expect(status == 0 && photos->ui != NULL, "the window is drawn on");
	photos->style.canvas = &photos->canvas;
	photos->style.text = &photos->text;
	photos->style.theme = kl_theme_default();
	view_start();
	frame();
	shot("01-timeline");

	/* Without an album shown, the others ask for one. */
	act(PH_ACTION_ALBUM_RENAME);
	expect_notice("Choose an album first.", "rename needs an album");
	act(PH_ACTION_ALBUM_DELETE);
	expect(photos->view.delete_album[0] == '\0', "delete needs an album");
	act(PH_ACTION_ALBUM_REMOVE);
	expect_notice("Choose an album first.", "remove needs an album");

	/* New Album... makes an empty album and shows it. */
	act(PH_ACTION_ALBUM_NEW);
	type("Holiday");
	shot("02-new-album");
	key(KL_KEY_ENTER, 0U);
	album = album_named("Holiday");
	expect(album != NULL && album->count == 0U, "Holiday is made, empty");
	expect(photos->view.adding == 0 && photos->view.list == PH_LIST_ALBUM, "and shown");
	shot("03-empty-album");
	save();

	/* Two photos added to it, with a click on it in the card. */
	photos->view.list = PH_LIST_TIMELINE;
	photos->view.grid_valid = 0;
	ph_pick_only(&photos->view, 0);
	ph_pick_toggle(&photos->view, 1);
	act(PH_ACTION_ALBUM);
	shot("04-add-card");
	click(WINDOW_WIDTH / 2, (WINDOW_HEIGHT - (160 + 3 * 36)) / 2 + 48 + 16);
	album = album_named("Holiday");
	expect(album != NULL && album->count == 2U, "two photos are in Holiday");
	expect_notice("Added 2 photos to Holiday", "and said");
	save();

	/* A right click on Holiday shows it and offers its menu; Rename Album... there. */
	right_click("Holiday");
	expect(popup_items == 2, "the menu has two items");
	expect(photos->view.list == PH_LIST_ALBUM && strcmp(ph_albums(&count)[photos->view.album].name, "Holiday") == 0, "Holiday is shown");
	act(PH_ACTION_ALBUM_RENAME);
	shot("05-rename-card");
	type("Trip 2026");
	key(KL_KEY_ENTER, 0U);
	album = album_named("Trip 2026");
	expect(album != NULL && album->count == 2U, "the album has the new name, typed over the old");
	expect(photos->view.list == PH_LIST_ALBUM && strcmp(ph_albums(&count)[photos->view.album].name, "Trip 2026") == 0, "and stays shown");
	shot("06-renamed");
	save();

	/* A blank name is refused, the card stays, and Esc closes it. */
	act(PH_ACTION_ALBUM_RENAME);
	type("   ");
	key(KL_KEY_ENTER, 0U);
	expect(photos->view.adding == 1, "the card stays for a blank name");
	expect_notice("That name cannot be an album's.", "and says why");
	shot("07-blank-name");
	key(KL_KEY_ESC, 0U);
	expect(photos->view.adding == 0 && album_named("Trip 2026") != NULL, "Esc closes it, the name kept");

	/* The card that renames stays through a reread of the library. */
	act(PH_ACTION_ALBUM_RENAME);
	ph_view_remember(&photos->view, &keep);
	reload();
	status = ph_view_reset(&photos->view);
	expect(status == 0, "the view starts again");
	ph_view_restore(&photos->view, &keep);
	expect(photos->view.adding == 1 && photos->view.card_kind == PH_CARD_RENAME, "the rename card stays through a reread");
	key(KL_KEY_ESC, 0U);
	view_start();
	right_click("Trip 2026");
	expect(photos->view.list == PH_LIST_ALBUM && strcmp(ph_albums(&count)[photos->view.album].name, "Trip 2026") == 0, "a right click shows it again");

	/* Remove from Album takes the two photos selected out. */
	ph_pick_only(&photos->view, 0);
	ph_pick_toggle(&photos->view, 1);
	act(PH_ACTION_ALBUM_REMOVE);
	album = album_named("Trip 2026");
	expect(album != NULL && album->count == 0U, "the photos are out of the album");
	expect_notice("Removed 2 photos from Trip 2026", "and said");
	check_files("and stay in the library");
	shot("08-removed");
	save();
	reload();
	view_start();
	album = album_named("Trip 2026");
	expect(album != NULL && album->count == 0U, "the database has the album empty");

	/* Delete Album... asks; Esc keeps it, Delete (Enter) deletes it alone. */
	photos->view.list = PH_LIST_TIMELINE;
	right_click("Trip 2026");
	act(PH_ACTION_ALBUM_DELETE);
	shot("09-delete-question");
	key(KL_KEY_ESC, 0U);
	expect(photos->view.delete_album[0] == '\0' && album_named("Trip 2026") != NULL, "Cancel keeps the album");
	act(PH_ACTION_ALBUM_DELETE);
	key(KL_KEY_ENTER, 0U);
	expect(album_named("Trip 2026") == NULL, "Delete deletes it");
	expect(photos->view.list == PH_LIST_TIMELINE, "and shows the Timeline");
	check_files("with every photo kept");
	shot("10-deleted");
	save();

	/* Opened again, the album is gone and the photos are all there. */
	reload();
	view_start();
	expect(album_named("Trip 2026") == NULL && album_named("Holiday") == NULL, "the album is gone on the next opening");
	expect(album_named("Trip") != NULL && album_named("Tests") != NULL, "the other albums are there");
	check_files("as are the photos");
	shot("11-reopened");

	/* The window goes. */
	ph_view_release(&photos->view);
	kl_ui_destroy(photos->ui);
	kl_canvas_release(&photos->canvas);
	kl_text_close(&photos->text);
	ph_library_release();
}

#endif
