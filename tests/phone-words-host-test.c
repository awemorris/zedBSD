/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A host test of Phone's words: the same messages kept and drawn in English
 * and in Japanese.  The drawn strings are recorded at the text renderer; the
 * message files of the two runs have to be the same bytes, so that a change
 * of language never leaves a file that cannot be read.
 *
 *   test FOLDER FONT FALLBACK LOCALE
 */

/* The view's own static functions are checked, so it is built in here. */
#include "userland/desktop/phone/view.c"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <sys/stat.h>
#include <time.h>

#define WIDTH	900
#define HEIGHT	600

/* The day of the first messages (Monday 28 December 2020, 10:30 UTC). */
#define OLD_TIME	1609151400

int __real_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __real_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
int __wrap_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __wrap_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);

static int failures;
static int checks;

/* Every string drawn since the last reset, one on a line. */
static char drawn[65536];
static size_t drawn_length;

/* Counts one check and reports it when it fails. */
static void
check(
	int ok,
	const char *what)
{
	checks++;
	if (ok)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* Records a string the view drew. */
static void
record(
	const char *string,
	size_t length)
{
	if (drawn_length + length + 3U >= sizeof(drawn))
		return;
	memcpy(drawn + drawn_length, string, length);
	drawn_length += length;
	drawn[drawn_length++] = '\n';
	drawn[drawn_length] = '\0';
}

/* The renderer, recording first. */
int
__wrap_kl_text_draw(
	struct kl_text *text,
	struct kl_canvas *canvas,
	int x,
	int baseline,
	const char *string,
	size_t length,
	unsigned pixels,
	int bold,
	kl_color color)
{
	record(string, length);
	return __real_kl_text_draw(text, canvas, x, baseline, string, length, pixels, bold, color);
}

/* The fitting renderer, recording first. */
int
__wrap_kl_text_draw_fit(
	struct kl_text *text,
	struct kl_canvas *canvas,
	int x,
	int baseline,
	const char *string,
	unsigned pixels,
	int bold,
	int width,
	kl_color color)
{
	record(string, strlen(string));
	return __real_kl_text_draw_fit(text, canvas, x, baseline, string, pixels, bold, width, color);
}

/* Reports whether a whole string (or a part of one) was drawn. */
static int
was_drawn(
	const char *words)
{
	return strstr(drawn, words) != NULL;
}

/* Reports whether a string was drawn exactly, as a line of its own. */
static int
was_drawn_alone(
	const char *words)
{
	char line[256];
	size_t length;

	(void)snprintf(line, sizeof(line), "\n%s\n", words);
	length = strlen(words);
	if (strncmp(drawn, words, length) == 0 && drawn[length] == '\n')
		return 1;
	return strstr(drawn, line) != NULL;
}

/* The program's log. */
void
ph_log(
	const char *format,
	...)
{
	(void)format;
}

/* The appearance the widgets ask: light. */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;
	return 0U;
}

/* No preview is made in a host test. */
int
preview_picture_begin(
	const char *input,
	const struct preview_request *request,
	struct preview_pending *pending)
{
	(void)input;
	(void)request;
	(void)pending;
	return ENOTSUP;
}

/* No preview comes. */
int
preview_picture_follow(
	struct preview_pending *pending,
	struct preview_picture *picture,
	int *error)
{
	(void)pending;
	(void)picture;
	(void)error;
	return 0;
}

/* No preview to give up. */
void
preview_picture_cancel(
	struct preview_pending *pending)
{
	(void)pending;
}

/* The previews the view draws: none here. */
int
ph_preview(
	const char *path,
	int side,
	int cover,
	struct kl_image *image)
{
	(void)path;
	(void)side;
	(void)cover;
	(void)image;
	return ENOENT;
}

/* No picture to adopt. */
void
ph_preview_adopt(
	struct preview_picture *picture,
	struct kl_image *image)
{
	(void)picture;
	(void)image;
}

/* No unsent files. */
size_t
ph_draft_count(
	const struct ph_view *shown,
	const char *contact)
{
	(void)shown;
	(void)contact;
	return 0U;
}

/* No unsent file to remove. */
void
ph_draft_remove(
	struct ph_view *shown,
	size_t index)
{
	(void)shown;
	(void)index;
}

/* No unsent file to release. */
void
ph_draft_release(
	struct ph_view *shown)
{
	(void)shown;
}

/* The row with this name, or -1. */
static long
row_named(
	const char *name)
{
	const struct ph_contact *contacts;
	size_t count;
	size_t index;

	contacts = ph_contacts(&count);
	for (index = 0; index < count; index++) {
		if (strcmp(contacts[index].name, name) == 0)
			return (long)index;
	}
	return -1;
}

/* Makes the store's folders, the reserved conversation of no caller ID among them, and keeps the same messages. */
static int
fill(
	const char *root,
	time_t today)
{
	char path[1024];
	long index;
	size_t item;
	int error;

	/* The reserved folder before the store opens, as a withheld call leaves it. */
	(void)mkdir(root, 0700);
	(void)snprintf(path, sizeof(path), "%s/messages", root);
	(void)mkdir(path, 0700);
	(void)snprintf(path, sizeof(path), "%s/messages/w", root);
	(void)mkdir(path, 0700);

	ph_store_set_country("81");
	error = ph_store_open(root);
	if (error != 0)
		return error;

	/* Alice: a text sent long ago, a missed call then, and one of today. */
	error = ph_store_add_contact("Alice", "090-1111-2222", &index);
	error |= ph_store_add_item(index, PH_TEXT, PH_SMS, 1, OLD_TIME, PH_STATE_SENT, "hello", NULL, &item);
	/* The file written again, now with the state's words as its detail. */
	error |= ph_store_set_state(index, item, PH_STATE_SENT, NULL);
	error |= ph_store_add_item(index, PH_CALL, PH_LINE, 0, OLD_TIME + 60, PH_STATE_MISSED, NULL, NULL, &item);
	error |= ph_store_add_item(index, PH_TEXT, PH_SMS, 0, today, PH_STATE_READ, "today", NULL, &item);

	/* A contact of the user's that happens to be named as the app. */
	error |= ph_store_add_contact("Phone", "080-3333-4444", &index);
	error |= ph_store_add_item(index, PH_TEXT, PH_SMS, 0, 3000, PH_STATE_READ, "hi", NULL, &item);

	/* The conversation of no caller ID. */
	index = row_named("No caller ID");
	if (index < 0)
		return ENOENT;
	error |= ph_store_add_item(index, PH_TEXT, PH_SMS, 0, OLD_TIME, PH_STATE_READ, "who", NULL, &item);
	return error;
}

/* Draws Alice's conversation with a call ringing from no number, recording its strings. */
static void
draw(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style)
{
	long index;
	int round;

	index = row_named("Alice");
	check(index >= 0, "Alice is kept");
	ph_view_select(view, index);
	memset(&view->calls[0], 0, sizeof(view->calls[0]));
	view->calls[0].state = KL_PHONE_CALL_INCOMING;
	view->call_count = 1U;
	for (round = 0; round < 2; round++) {
		drawn_length = 0;
		drawn[0] = '\0';
		kl_ui_begin(ui, 1000000U + (uint64_t)round * 16000U);
		ph_view_draw(view, ui, style, WIDTH, HEIGHT, 1000000U + (uint64_t)round * 16000U);
		(void)kl_ui_end(ui, 1000000U + (uint64_t)round * 16000U);
	}
}

/* Checks the dates of Alice's first and last messages. */
static void
dates(
	const char *old_words,
	const char *today_words)
{
	const struct ph_contact *contacts;
	char day[64];
	size_t count;
	long index;
	int same;

	index = row_named("Alice");
	contacts = ph_contacts(&count);
	view_day(&contacts[index].items[0], day, sizeof(day));
	same = strcmp(day, old_words);
	check(same == 0, "an old day's date");
	view_day(&contacts[index].items[contacts[index].item_count - 1U], day, sizeof(day));
	same = strcmp(day, today_words);
	check(same == 0, "today");
}

/* Tells whether the search's words find the conversation of a name. */
static int
search_finds(
	struct ph_view *view,
	const char *words,
	const char *name)
{
	const struct ph_contact *contacts;
	size_t indices[64];
	size_t found;
	size_t count;
	size_t i;
	int same;
	int finds;

	/* The contacts the search shows, looked through for the name. */
	kl_field_set(&view->search, words);
	found = view_filtered(view, indices, sizeof(indices) / sizeof(indices[0]));
	contacts = ph_contacts(&count);
	finds = 0;
	for (i = 0; i < found; i++) {
		same = strcmp(contacts[indices[i]].name, name);
		if (same == 0)
			finds = 1;
	}

	/* The search left empty. */
	kl_field_set(&view->search, "");
	return finds;
}

/* One run: fills a store, draws it and checks its words. */
static void
run(
	const char *root,
	time_t today,
	struct kl_text *text,
	int japanese)
{
	static uint32_t pixels[WIDTH * HEIGHT];
	static struct ph_view view;
	struct kl_canvas canvas;
	struct kl_style style;
	struct kl_ui *ui;
	int error;

	error = fill(root, today);
	check(error == 0, "the store is filled");
	error = kl_canvas_init(&canvas, pixels, WIDTH, WIDTH, HEIGHT);
	ui = kl_ui_create();
	check(error == 0 && ui != NULL, "a canvas and the input");
	memset(&view, 0, sizeof(view));
	error = ph_view_init(&view);
	check(error == 0, "the view");
	memset(&style, 0, sizeof(style));
	style.canvas = &canvas;
	style.text = text;
	style.theme = kl_theme_default();
	draw(&view, ui, &style);

	if (japanese) {
		dates("12月28日 (月)", "今日");
		check(was_drawn("12月28日 (月)"), "the day in the timeline");
		check(was_drawn("送信済み"), "the sent text's state");
		check(was_drawn_alone("応答") && was_drawn_alone("拒否"), "the call's buttons");
		check(was_drawn_alone("不明な発信者"), "the unknown caller");
		check(was_drawn("不在着信"), "the missed call");
		check(was_drawn("電話 \xc2\xb7 10:31"), "the carrier's channel");
		check(was_drawn_alone("番号非通知") && !was_drawn("No caller ID"), "the reserved conversation");
		check(search_finds(&view, "番号非通知", "No caller ID"), "found by the name shown");
		check(search_finds(&view, "caller ID", "No caller ID"), "found by the English name");
		check(!search_finds(&view, "Alice", "No caller ID"), "not found by another's name");
		check(was_drawn_alone("Phone"), "a contact named Phone keeps its name");
		ph_view_notice(&view, "A number is needed.", 0U);
		check(strcmp(view.notice, "番号が必要です。") == 0, "a notice");
	} else {
		dates("Mon, 28 Dec", "Today");
		check(was_drawn("Mon, 28 Dec") && was_drawn("Sent") && was_drawn_alone("Answer"), "English as before");
		check(was_drawn_alone("No caller ID") && was_drawn_alone("Phone"), "the names in English");
		check(search_finds(&view, "no caller", "No caller ID"), "found by the name shown");
	}

	ph_view_release(&view);
	kl_ui_destroy(ui);
	kl_canvas_release(&canvas);
	ph_store_close();
}

/* The most message and contact files a run keeps. */
#define FILES_MAX	64
#define FILE_BYTES	4096

/* The bytes of one run's files. */
struct kept_files {
	char bytes[FILES_MAX][FILE_BYTES];
	int count;
};

/* Adds every file under a folder to the run's files (their names hold the time and a serial, so only the bytes are kept). */
static void
collect(
	const char *folder,
	struct kept_files *files)
{
	struct dirent *entry;
	struct stat status;
	char path[2048];
	DIR *directory;
	FILE *stream;
	size_t length;
	int error;

	directory = opendir(folder);
	check(directory != NULL, "a store folder opens");
	if (directory == NULL)
		return;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		(void)snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
		error = stat(path, &status);
		if (error != 0)
			continue;
		if (S_ISDIR(status.st_mode)) {
			collect(path, files);
			continue;
		}
		if (files->count == FILES_MAX) {
			check(0, "too many files");
			break;
		}
		stream = fopen(path, "rb");
		if (stream == NULL)
			continue;
		length = fread(files->bytes[files->count], 1, FILE_BYTES - 1, stream);
		files->bytes[files->count][length] = '\0';
		files->count++;
		(void)fclose(stream);
	}
	(void)closedir(directory);
}

/* Orders two files by their bytes. */
static int
by_bytes(
	const void *first,
	const void *second)
{
	return strcmp(first, second);
}

/* Compares two stores' files, whatever their names; returns how many were compared. */
static int
compare(
	const char *first,
	const char *second)
{
	static struct kept_files left;
	static struct kept_files right;
	int index;
	int channel;

	collect(first, &left);
	collect(second, &right);
	check(left.count == right.count, "the same number of files in both languages");
	if (left.count != right.count)
		return 0;
	qsort(left.bytes, (size_t)left.count, FILE_BYTES, by_bytes);
	qsort(right.bytes, (size_t)right.count, FILE_BYTES, by_bytes);
	channel = 0;
	for (index = 0; index < left.count; index++) {
		check(strcmp(left.bytes[index], right.bytes[index]) == 0, "the same bytes");
		if (strstr(right.bytes[index], "Detail: Sent\n") != NULL)
			channel = 1;
	}
	check(channel, "the sent state is kept in English");
	return left.count;
}

/* Runs the checks. */
int
main(
	int argc,
	char **argv)
{
	struct kl_text text;
	char english[1024];
	char japanese[1024];
	time_t today;
	int files;
	int error;

	if (argc != 5) {
		fprintf(stderr, "usage: %s directory font fallback locale\n", argv[0]);
		return 2;
	}
	(void)setenv("TZ", "UTC", 1);
	tzset();
	today = time(NULL);
	error = kl_text_open(&text, argv[2], argv[3]);
	if (error != 0)
		return 2;

	(void)snprintf(english, sizeof(english), "%s/en", argv[1]);
	(void)snprintf(japanese, sizeof(japanese), "%s/ja", argv[1]);
	run(english, today, &text, 0);
	error = kl_tr_open_directory(argv[4], "phone", "ja");
	check(error == 0, "open ja");
	run(japanese, today, &text, 1);

	/* What is kept never holds a translation. */
	files = compare(english, japanese);
	check(files >= 5, "the message files were compared");

	kl_tr_close();
	kl_text_close(&text);
	printf("phone-words: %d checks, %d failed\n", checks, failures);
	if (failures != 0)
		printf("phone-words: FAIL (%d)\n", failures);
	else
		printf("phone-words: PASS\n");
	(void)fflush(stdout);
	return failures != 0;
}
