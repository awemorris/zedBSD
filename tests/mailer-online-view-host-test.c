/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for Mail's view of the accounts the resident keeps
 * (mailer/shown.c, mailer/store.c, mailer/view.c): the folders' order and
 * depth, the words of each message, the side the store gives, choosing a
 * folder, opening a message and its body, what stays chosen after a new
 * list, what an account does not allow, the folded folders, the form when
 * there is no account, and pictures of the window.
 *
 * The view is drawn into a canvas with libkeiland's UI and clicked like a
 * window; the words and icons it draws are noted by wrapping kl_text_draw,
 * kl_text_draw_fit and kl_icon_draw (the link uses --wrap).  What the view
 * asks of the window is taken from its queue.
 *
 *     mailer-online-view-host-test FONT FALLBACK PICTURE_DIR
 *
 * Prints a line for each failure; the last line is
 * "mailer-online-view: PASS" or "mailer-online-view: FAIL (N)".
 */

#include "userland/desktop/mailer/account-read.h"
#include "userland/desktop/mailer/mailer.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The window's height, and the widths the tests draw it at. */
#define TEST_HEIGHT		740
#define TEST_WIDE		1180
#define TEST_NARROW		899

/* The reader's left edge at the default widths, and the list's. */
#define TEST_READER_LEFT	560
#define TEST_LIST_LEFT		220

/* The most words and icons one frame's notes keep. */
#define TEST_NOTES_MAX		2048

/* The most requests taken at once. */
#define TEST_TAKEN_MAX		16

/* The ids of the two accounts of the resident the tests use. */
#define TEST_ACCOUNT		"0123456789abcdef0123456789abcdef"
#define TEST_OTHER_ACCOUNT	"fedcba9876543210fedcba9876543210"

/* The time the shown forms are made at. */
#define TEST_WHEN		1790000000

/*
 * The window of a test: the view, its input, the canvas it is drawn into,
 * and the clock.
 */
struct harness {
	struct ml_view view;
	struct kl_ui *ui;
	struct kl_canvas canvas;
	struct kl_style style;
	uint32_t *pixels;
	int width;
	uint64_t now;
};

/*
 * One word or icon a frame drew: where, and the words (empty for an icon,
 * whose kind is then icon).
 */
struct note {
	char words[256];
	int x;
	int y;
	int icon;
};

/*
 * A view of one account being built by hand: the folders, the messages and
 * the room their words take.
 */
struct sample {
	struct mr_view view;
	struct mb_folder folders[340];
	struct mr_line lines[80];
	struct mb_person people[60];
	char names[340][24];
	char keys[80][64];
	char subjects[80][64];
	char senders[80][64];
};

int __real_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __real_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
void __real_kl_icon_draw(struct kl_canvas *canvas, enum kl_icon icon, float x, float y, float size, kl_color color);
int __wrap_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __wrap_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
void __wrap_kl_icon_draw(struct kl_canvas *canvas, enum kl_icon icon, float x, float y, float size, kl_color color);
void keiui_theme_set(unsigned appearance, unsigned accent);
unsigned kl_appearance_get(const struct kl_appearance *appearance);

/* Checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The fonts, loaded once. */
static struct kl_text test_font;

/* The appearance the theme and kl_theme_follow take. */
static unsigned test_appearance = KL_APPEARANCE_LIGHT;

/* The words and icons of the last frame. */
static struct note test_notes[TEST_NOTES_MAX];
static size_t test_note_count;

/* The requests taken by the last take. */
static struct ml_request test_taken[TEST_TAKEN_MAX];
static size_t test_taken_count;

static void check(const char *name, int condition);
static void note_add(const char *words, size_t length, int x, int y, int icon);
static const struct note *note_find(const char *words, int from_x);
static const struct note *note_last(const char *words, int to_x);
static int drew(const char *words, int from_x);
static int drew_icon(enum kl_icon icon, int from_x);
static int harness_open(struct harness *h, int width);
static void harness_close(struct harness *h);
static void harness_size(struct harness *h, int width);
static void draw(struct harness *h);
static void click(struct harness *h, int x, int y);
static int click_words(struct harness *h, const char *words, int from_x);
static size_t take(struct harness *h);
static size_t taken_of(unsigned action);
static void sample_start(struct sample *s, const char *id, const char *address);
static void sample_folder(struct sample *s, const char *stream, const char *name, const char *parent, enum mb_role role, long unread);
static void sample_usual_folders(struct sample *s);
static void sample_message(struct sample *s, const char *sender, const char *subject, const char *preview, long long date);
static void sample_of(struct sample *s, const char *stream);
static struct ml_shown *sample_shown(struct sample *s);
static void sample_put(struct sample *s, unsigned allowed);
static void add_hand_account(void);
static void add_hand_message(uint32_t uid, const char *subject);
static void body_put(const char *key, unsigned state, const char *words, const char *file, const char *code, const char *reason);
static void test_folders_and_words(void);
static void test_two_sides(void);
static void test_choose_folder(void);
static void test_open_and_body(void);
static void test_stays_chosen(void);
static void test_not_allowed(void);
static void test_folded_folders(void);
static void test_no_account_by_hand(void);
static void draw_low(struct harness *h, int height);
static void test_service_rows(void);
static void test_service_presses(void);
static void test_service_keys(void);
static void offers_set(struct harness *h, unsigned services);
static void test_service_offers(void);
static void test_form_hints(void);
static void pictures_services(const char *directory, unsigned appearance, const char *name);
static void test_pictures(const char *directory);
static void picture(struct harness *h, const char *directory, const char *name, int glass);

/*
 * Runs the tests and prints the result.
 */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* The fonts and the pictures' directory. */
	if (argc != 4) {
		fprintf(stderr, "usage: %s FONT FALLBACK PICTURE_DIR\n", argv[0]);
		return 2;
	}

	/* The fonts, once. */
	error = kl_text_open(&test_font, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "cannot open the fonts: %d\n", error);
		return 2;
	}

	/* Each group, from an empty store. */
	test_folders_and_words();
	test_two_sides();
	test_choose_folder();
	test_open_and_body();
	test_stays_chosen();
	test_not_allowed();
	test_folded_folders();
	test_no_account_by_hand();
	test_service_rows();
	test_service_presses();
	test_service_keys();
	test_service_offers();
	test_form_hints();
	test_pictures(argv[3]);
	ml_store_release();
	kl_text_close(&test_font);

	/* The result. */
	printf("%u checks\n", test_checks);
	if (test_failures != 0U) {
		printf("mailer-online-view: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Every check held. */
	printf("mailer-online-view: PASS\n");
	return 0;
}

/*
 * The view's log, shown only when asked by the environment.
 */
void
ml_log(
	const char *format,
	...)
{
	const char *shown;
	va_list arguments;

	/* Printed with MAIL_TEST_LOG set. */
	shown = getenv("MAIL_TEST_LOG");
	if (shown == NULL)
		return;
	printf("MAIL ");
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	printf("\n");
}

/*
 * The host's appearance: the one the test set.
 */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	UNUSED_PARAMETER(appearance);

	/* Light or dark. */
	return test_appearance;
}

/*
 * Notes a word the view draws, then draws it.
 */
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
	int drawn;

	/* The note, then the drawing. */
	note_add(string, length, x, baseline, -1);
	drawn = __real_kl_text_draw(text, canvas, x, baseline, string, length, pixels, bold, color);
	return drawn;
}

/*
 * Notes a word drawn cut to a width, then draws it.
 */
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
	size_t length;
	int drawn;

	/* The note, then the drawing. */
	length = strlen(string);
	note_add(string, length, x, baseline, -1);
	drawn = __real_kl_text_draw_fit(text, canvas, x, baseline, string, pixels, bold, width, color);
	return drawn;
}

/*
 * Notes an icon the view draws, then draws it.
 */
void
__wrap_kl_icon_draw(
	struct kl_canvas *canvas,
	enum kl_icon icon,
	float x,
	float y,
	float size,
	kl_color color)
{
	/* The note, then the drawing. */
	note_add("", 0U, (int)x, (int)y, (int)icon);
	__real_kl_icon_draw(canvas, icon, x, y, size, color);
}

/* Counts a check and prints it when it failed. */
static void
check(
	const char *name,
	int condition)
{
	/* One more check. */
	test_checks++;
	if (condition)
		return;

	/* It failed. */
	test_failures++;
	printf("FAIL: %s\n", name);
}

/* Keeps one note of the frame. */
static void
note_add(
	const char *words,
	size_t length,
	int x,
	int y,
	int icon)
{
	struct note *kept;

	/* No more room: the frame's first ones are enough. */
	if (test_note_count == TEST_NOTES_MAX)
		return;

	/* The words, cut to the note's room. */
	kept = &test_notes[test_note_count];
	if (length >= sizeof(kept->words))
		length = sizeof(kept->words) - 1U;
	memcpy(kept->words, words, length);
	kept->words[length] = '\0';
	kept->x = x;
	kept->y = y;
	kept->icon = icon;
	test_note_count++;
}

/* Gives the first note of exactly these words drawn at from_x or right of it. */
static const struct note *
note_find(
	const char *words,
	int from_x)
{
	size_t index;
	int differs;

	/* Each word of the frame. */
	for (index = 0; index < test_note_count; index++) {
		if (test_notes[index].icon != -1 || test_notes[index].x < from_x)
			continue;
		differs = strcmp(test_notes[index].words, words);
		if (differs == 0)
			return &test_notes[index];
	}

	/* Not drawn. */
	return NULL;
}

/* Gives the last note of exactly these words drawn left of to_x. */
static const struct note *
note_last(
	const char *words,
	int to_x)
{
	const struct note *found;
	size_t index;
	int differs;

	/* Each word of the frame. */
	found = NULL;
	for (index = 0; index < test_note_count; index++) {
		if (test_notes[index].icon != -1 || test_notes[index].x >= to_x)
			continue;
		differs = strcmp(test_notes[index].words, words);
		if (differs == 0)
			found = &test_notes[index];
	}

	/* The last one, or none. */
	return found;
}

/* Tells whether the last frame drew words holding a part, at from_x or right of it. */
static int
drew(
	const char *words,
	int from_x)
{
	const char *found;
	size_t index;

	/* Each word of the frame. */
	for (index = 0; index < test_note_count; index++) {
		if (test_notes[index].icon != -1 || test_notes[index].x < from_x)
			continue;
		found = strstr(test_notes[index].words, words);
		if (found != NULL)
			return 1;
	}

	/* Not drawn. */
	return 0;
}

/* Tells whether the last frame drew an icon at from_x or right of it. */
static int
drew_icon(
	enum kl_icon icon,
	int from_x)
{
	size_t index;

	/* Each icon of the frame. */
	for (index = 0; index < test_note_count; index++) {
		if (test_notes[index].icon == (int)icon && test_notes[index].x >= from_x)
			return 1;
	}

	/* Not drawn. */
	return 0;
}

/* Opens a window of a width with the view's first state. */
static int
harness_open(
	struct harness *h,
	int width)
{
	int error;

	/* The view and its input. */
	memset(h, 0, sizeof(*h));
	error = ml_view_init(&h->view);
	if (error != 0)
		return error;
	h->ui = kl_ui_create();
	if (h->ui == NULL)
		return ENOMEM;
	kl_ui_set_scale(h->ui, KL_SCALE_BASE);

	/* The canvas at the largest width, then the width asked. */
	h->pixels = calloc(1600U * TEST_HEIGHT, sizeof(h->pixels[0]));
	if (h->pixels == NULL)
		return ENOMEM;
	h->now = 1000000U;
	harness_size(h, width);
	h->style.text = &test_font;
	h->style.theme = kl_theme_default();

	/* The first frames. */
	draw(h);
	return 0;
}

/* Closes a test's window. */
static void
harness_close(
	struct harness *h)
{
	/* The canvas, the input and the view. */
	kl_canvas_release(&h->canvas);
	free(h->pixels);
	kl_ui_destroy(h->ui);
	ml_view_release(&h->view);
}

/* Gives the window another width. */
static void
harness_size(
	struct harness *h,
	int width)
{
	int error;

	/* A canvas of the width over the same pixels. */
	if (h->width != 0)
		kl_canvas_release(&h->canvas);
	h->width = width;
	error = kl_canvas_init(&h->canvas, h->pixels, (size_t)width, width, TEST_HEIGHT);
	if (error != 0) {
		printf("FAIL: canvas %d\n", error);
		exit(1);
	}

	/* The view draws into it. */
	h->style.canvas = &h->canvas;
}

/* Draws one frame and notes what it drew. */
static void
draw(
	struct harness *h)
{
	/* The frame's notes start empty. */
	test_note_count = 0;
	h->now += 16000U;
	kl_ui_begin(h->ui, h->now);
	ml_view_draw(&h->view, h->ui, &h->style, h->width, TEST_HEIGHT, h->now);
	(void)kl_ui_end(h->ui, h->now);
}

/* Presses and releases the pointer at a place, and draws what came of it. */
static void
click(
	struct harness *h,
	int x,
	int y)
{
	/* The pointer there, and a frame that lights it. */
	h->now += 500000U;
	(void)kl_ui_pointer_motion(h->ui, (double)x, (double)y);
	draw(h);

	/* Pressed and released; the frame after takes the click. */
	(void)kl_ui_pointer_button(h->ui, 1, h->now);
	draw(h);
	(void)kl_ui_pointer_button(h->ui, 0, h->now + 1000U);
	draw(h);
	draw(h);
}

/* Clicks where the last frame drew words (at from_x or right of it); 0 when it did not. */
static int
click_words(
	struct harness *h,
	const char *words,
	int from_x)
{
	const struct note *found;

	/* Where the words are. */
	found = note_find(words, from_x);
	if (found == NULL)
		return 0;
	click(h, found->x + 3, found->y - 4);
	return 1;
}

/* Takes every request the view queued. */
static size_t
take(
	struct harness *h)
{
	int taken;

	/* Each one. */
	test_taken_count = 0;
	while (test_taken_count < TEST_TAKEN_MAX) {
		taken = ml_view_take_request(&h->view, &test_taken[test_taken_count]);
		if (!taken)
			break;
		test_taken_count++;
	}

	/* How many. */
	return test_taken_count;
}

/* Counts the requests of one action among those taken. */
static size_t
taken_of(
	unsigned action)
{
	size_t found;
	size_t index;

	/* Each one. */
	found = 0;
	for (index = 0; index < test_taken_count; index++) {
		if (test_taken[index].action == action)
			found++;
	}

	/* The count. */
	return found;
}

/* Starts a sample of an account with no folder and no message. */
static void
sample_start(
	struct sample *s,
	const char *id,
	const char *address)
{
	/* The account's card. */
	memset(s, 0, sizeof(*s));
	(void)snprintf(s->view.card.id, sizeof(s->view.card.id), "%s", id);
	(void)snprintf(s->view.card.address, sizeof(s->view.card.address), "%s", address);
	s->view.card.service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	s->view.folders = s->folders;
	s->view.lines = s->lines;
}

/* Adds a folder to a sample. */
static void
sample_folder(
	struct sample *s,
	const char *stream,
	const char *name,
	const char *parent,
	enum mb_role role,
	long unread)
{
	struct mb_folder *folder;
	size_t at;

	/* The next folder, with its own words. */
	at = s->view.folder_count;
	folder = &s->folders[at];
	(void)snprintf(folder->stream, sizeof(folder->stream), "%s", stream);
	(void)snprintf(s->names[at], sizeof(s->names[at]), "%s", name);
	folder->id = s->names[at];
	folder->name = s->names[at];
	(void)snprintf(folder->parent, sizeof(folder->parent), "%s", parent);
	folder->role = role;
	folder->unread = unread;
	s->view.folder_count = at + 1U;
}

/* Adds the six folders that play a part, two of the user's and one in one of them. */
static void
sample_usual_folders(
	struct sample *s)
{
	/* The parts, in no order, then the user's. */
	sample_folder(s, "junk", "Junk Email", "", MB_ROLE_JUNK, 0);
	sample_folder(s, "inbox", "Posteingang", "", MB_ROLE_INBOX, 2);
	sample_folder(s, "trash", "Deleted Items", "", MB_ROLE_TRASH, 0);
	sample_folder(s, "sent", "Sent Items", "", MB_ROLE_SENT, 0);
	sample_folder(s, "archive", "Archive", "", MB_ROLE_ARCHIVE, 0);
	sample_folder(s, "drafts", "Drafts", "", MB_ROLE_DRAFTS, 0);
	sample_folder(s, "projects", "Projects", "", MB_ROLE_NONE, 3);
	sample_folder(s, "atlas", "Atlas", "projects", MB_ROLE_NONE, 1);
	sample_folder(s, "news", "Newsletters", "", MB_ROLE_NONE, 0);
}

/* Adds a message at the end of a sample's list, unread. */
static void
sample_message(
	struct sample *s,
	const char *sender,
	const char *subject,
	const char *preview,
	long long date)
{
	struct mr_line *line;
	size_t at;

	/* The next line, with its own words. */
	at = s->view.count;
	line = &s->lines[at];
	(void)snprintf(s->keys[at], sizeof(s->keys[at]), "i/%s/%s", s->view.stream, subject);
	(void)snprintf(s->senders[at], sizeof(s->senders[at]), "%s", sender);
	(void)snprintf(s->subjects[at], sizeof(s->subjects[at]), "%s", subject);
	line->key = s->keys[at];
	line->item.from.name = s->senders[at];
	line->item.from.address = "sender@example.com";
	line->item.subject = s->subjects[at];
	line->item.preview = (char *)preview;
	line->item.date = date;
	s->view.count = at + 1U;
}

/* Says which folder a sample's messages are of. */
static void
sample_of(
	struct sample *s,
	const char *stream)
{
	/* The folder of the messages added after. */
	(void)snprintf(s->view.stream, sizeof(s->view.stream), "%s", stream);
	s->view.count = 0;
}

/* Makes the shown form of a sample. */
static struct ml_shown *
sample_shown(
	struct sample *s)
{
	struct ml_shown *shown;
	int error;

	/* Made as the reader's thread makes it. */
	shown = NULL;
	error = ml_shown_make(&s->view, TEST_WHEN, &shown);
	if (error != 0) {
		printf("FAIL: ml_shown_make %d\n", error);
		exit(1);
	}

	/* The caller's. */
	return shown;
}

/* Gives the store a sample, allowing what is asked. */
static void
sample_put(
	struct sample *s,
	unsigned allowed)
{
	struct ml_shown *shown;
	int error;

	/* Made, then taken by the store. */
	shown = sample_shown(s);
	shown->allowed = allowed;
	error = ml_online_put(shown);
	if (error != 0) {
		printf("FAIL: ml_online_put %d\n", error);
		exit(1);
	}
}

/* Adds an account by hand. */
static void
add_hand_account(void)
{
	struct ml_account_config config;

	/* A name and an address; no server is used. */
	memset(&config, 0, sizeof(config));
	(void)snprintf(config.name, sizeof(config.name), "%s", "Alex Example");
	(void)snprintf(config.address, sizeof(config.address), "%s", "alex@example.net");
	(void)ml_store_add_account(&config);
}

/* Adds a message by hand to the inbox of the first account, unread. */
static void
add_hand_message(
	uint32_t uid,
	const char *subject)
{
	static struct ml_parsed parsed;
	static char words[] = "Words of the message by hand.";
	int error;

	/* As the mail thread reads it. */
	memset(&parsed, 0, sizeof(parsed));
	(void)snprintf(parsed.from_name, sizeof(parsed.from_name), "%s", "Bo");
	(void)snprintf(parsed.from_address, sizeof(parsed.from_address), "%s", "bo@example.net");
	(void)snprintf(parsed.subject, sizeof(parsed.subject), "%s", subject);
	parsed.date = TEST_WHEN - 100;
	parsed.body = words;
	error = ml_store_add_parsed(0, ML_INBOX, uid, ML_UNREAD, &parsed, TEST_WHEN);
	if (error != 0) {
		printf("FAIL: ml_store_add_parsed %d\n", error);
		exit(1);
	}
}

/* Gives the store what is known of a message's body. */
static void
body_put(
	const char *key,
	unsigned state,
	const char *words,
	const char *file,
	const char *code,
	const char *reason)
{
	static struct mr_body body;
	int error;

	/* The body as the reader's thread gives it. */
	memset(&body, 0, sizeof(body));
	body.state = state;
	(void)snprintf(body.word, sizeof(body.word), "%s", reason);
	body.parsed.body = (char *)words;
	(void)snprintf(body.parsed.file_name, sizeof(body.parsed.file_name), "%s", file);
	body.parsed.file_size = 2048;
	(void)snprintf(body.parsed.code, sizeof(body.parsed.code), "%s", code);
	error = ml_online_body(key, &body);
	check("body taken", error == 0);
}

/* Checks the folders' order and depth and every word of the messages (V1). */
static void
test_folders_and_words(void)
{
	static struct sample s;
	static const char *const roles[6] = { "Inbox", "Sent", "Drafts", "Archive", "Trash", "Junk" };
	const struct ml_message *message;
	struct ml_shown *shown;
	struct ml_place *place;
	char stream[24];
	char parent[24];
	char name[24];
	size_t found;
	size_t index;
	size_t at;
	int differs;
	int ok;

	/* The usual ones, then a three deep tree, an orphan, a child of the inbox, a ring, thirteen deep, and more up to forty. */
	ml_store_release();
	sample_start(&s, TEST_ACCOUNT, "taro@example.com");
	sample_usual_folders(&s);
	sample_folder(&s, "a", "A", "", MB_ROLE_NONE, 0);
	sample_folder(&s, "ab", "B", "a", MB_ROLE_NONE, 0);
	sample_folder(&s, "abc", "C", "ab", MB_ROLE_NONE, 0);
	sample_folder(&s, "orphan", "Orphan", "nowhere", MB_ROLE_NONE, 0);
	sample_folder(&s, "kid", "InInbox", "inbox", MB_ROLE_NONE, 0);
	sample_folder(&s, "ring1", "Ring1", "ring2", MB_ROLE_NONE, 0);
	sample_folder(&s, "ring2", "Ring2", "ring1", MB_ROLE_NONE, 0);
	for (index = 0; index < 13U; index++) {
		(void)snprintf(stream, sizeof(stream), "d%zu", index);
		(void)snprintf(name, sizeof(name), "D%zu", index);
		parent[0] = '\0';
		if (index != 0U)
			(void)snprintf(parent, sizeof(parent), "d%zu", index - 1U);
		sample_folder(&s, stream, name, parent, MB_ROLE_NONE, 0);
	}

	/* The rest of the forty. */
	for (index = s.view.folder_count; index < 40U; index++) {
		(void)snprintf(stream, sizeof(stream), "m%zu", index);
		(void)snprintf(name, sizeof(name), "More%zu", index);
		sample_folder(&s, stream, name, "", MB_ROLE_NONE, -1);
	}

	/* The shown form. */
	shown = sample_shown(&s);
	check("V1 service name", strcmp(shown->name, "Entra ID") == 0);
	check("V1 address", strcmp(shown->address, "taro@example.com") == 0);
	check("V1 allowed none", shown->allowed == 0U);
	check("V1 none dropped", shown->place_count == 40U);

	/* Each folder once. */
	ok = 1;
	for (index = 0; index < s.view.folder_count; index++) {
		found = 0;
		for (at = 0; at < shown->place_count; at++) {
			differs = strcmp(shown->places[at].stream, s.folders[index].stream);
			if (differs == 0)
				found++;
		}
		if (found != 1U)
			ok = 0;
	}
	check("V1 each folder once", ok);

	/* The parts first, in their order, with English names. */
	ok = 1;
	for (index = 0; index < 6U && index < shown->place_count; index++) {
		place = &shown->places[index];
		differs = strcmp(place->name, roles[index]);
		if (differs != 0 || place->role != (unsigned)index + 1U || place->depth != 0U)
			ok = 0;
	}
	check("V1 parts first", ok);
	check("V1 inbox unread", shown->places[0].unread == 2);

	/* The trees, the orphan, the inbox's child, the ring and the deep chain. */
	for (at = 0; at < shown->place_count; at++) {
		place = &shown->places[at];
		differs = strcmp(place->stream, "a");
		if (differs == 0) {
			check("V1 a top", place->depth == 0U);
			check("V1 b follows a", strcmp(shown->places[at + 1U].stream, "ab") == 0 && shown->places[at + 1U].depth == 1U);
			check("V1 c follows b", strcmp(shown->places[at + 2U].stream, "abc") == 0 && shown->places[at + 2U].depth == 2U);
		}
		if (strcmp(place->stream, "orphan") == 0)
			check("V1 orphan top", place->depth == 0U);
		if (strcmp(place->stream, "kid") == 0)
			check("V1 child of a part top", place->depth == 0U);
		if (strcmp(place->stream, "d10") == 0)
			check("V1 tenth deep", place->depth == 10U);
		if (strcmp(place->stream, "d11") == 0 || strcmp(place->stream, "d12") == 0)
			check("V1 deeper at the top", place->depth == 0U && at >= shown->place_count - 4U);
		if (strcmp(place->stream, "ring1") == 0 || strcmp(place->stream, "ring2") == 0)
			check("V1 ring at the top", place->depth == 0U && at >= shown->place_count - 4U);
	}
	ml_shown_free(shown);

	/* The messages: a sender with no name, sixty receivers, no subject, a draft with no sender. */
	sample_start(&s, TEST_ACCOUNT, "taro@example.com");
	s.view.card.service = 99U;
	sample_usual_folders(&s);
	sample_of(&s, "drafts");
	sample_message(&s, "Ann", "one", "The first\npreview", TEST_WHEN - 60);
	s.lines[0].item.from.name = NULL;
	sample_message(&s, "Ann", "two", "Second", TEST_WHEN - 120);
	for (index = 0; index < 50U; index++) {
		s.people[index].name = "Cy";
		s.people[index].address = "cy@example.com";
	}
	s.lines[1].item.to = s.people;
	s.lines[1].item.to_count = 50U;
	s.lines[1].item.more = 10;
	s.lines[1].item.cc = s.people;
	s.lines[1].item.cc_count = 1U;
	s.lines[1].item.read = 1;
	s.lines[1].item.file = 1;
	s.lines[1].item.message_id = "<id@example.com>";
	s.lines[1].marks = MR_WAITING;
	sample_message(&s, "Ann", "three", "", 0);
	s.lines[2].item.subject = NULL;
	s.lines[2].item.from.name = NULL;
	s.lines[2].item.from.address = NULL;
	shown = sample_shown(&s);
	check("V1 other service is the address", strcmp(shown->name, "taro@example.com") == 0);
	check("V1 three messages", shown->message_count == 3U && strcmp(shown->stream, "drafts") == 0);
	message = &shown->messages[0];
	check("V1 name from address", strcmp(message->from_name, "sender@example.com") == 0);
	check("V1 key", strcmp(message->key, "i/drafts/one") == 0);
	check("V1 preview and body", strcmp(message->preview, "The first\npreview") == 0 && strcmp(message->body, message->preview) == 0);
	check("V1 not asked", message->body_state == MB_BODY_NOT_ASKED && message->body_reason == NULL);
	check("V1 of no hand folder", message->account == -1 && message->folder == ML_FOLDERS && message->uid == 0U);
	check("V1 unread no file", message->flags == ML_UNREAD);
	check("V1 dates", message->date_short[0] != '\0' && message->date_long[0] != '\0');
	message = &shown->messages[1];
	check("V1 receivers", strncmp(message->to, "Cy <cy@example.com>, Cy <cy@example.com>", 40) == 0);
	check("V1 more receivers", strstr(message->to, "> (+10)") != NULL);
	check("V1 copy", strcmp(message->cc, "Cy <cy@example.com>") == 0);
	check("V1 read with a file", message->flags == ML_ATTACHMENT);
	check("V1 id and marks", strcmp(message->message_id, "<id@example.com>") == 0 && message->marks == MR_WAITING);
	message = &shown->messages[2];
	check("V1 no subject", strcmp(message->subject, "(No subject)") == 0);
	check("V1 no sender", message->from_name[0] == '\0' && message->from_address[0] == '\0' && message->to[0] == '\0');
	check("V1 no date", message->date_short[0] == '\0' && message->message_id == NULL);
	ml_shown_free(shown);
}

/* Checks that the store gives the side chosen and that mail by hand goes to its own (V2). */
static void
test_two_sides(void)
{
	static struct sample s;
	const struct ml_message *messages;
	char ids[2][33];
	size_t count;
	size_t index;
	long found;

	/* One account by hand with a message, one of the resident with two. */
	ml_store_release();
	add_hand_account();
	add_hand_message(1, "by hand");
	sample_start(&s, TEST_ACCOUNT, "taro@example.com");
	sample_usual_folders(&s);
	sample_of(&s, "inbox");
	sample_message(&s, "Ann", "first", "p1", TEST_WHEN - 10);
	sample_message(&s, "Ann", "second", "p2", TEST_WHEN - 20);
	sample_put(&s, 0U);

	/* The resident's side gives its two; by hand, the one. */
	ml_online_choose(TEST_ACCOUNT, "inbox");
	messages = ml_messages(&count);
	check("V2 resident side", count == 2U && strcmp(messages[0].subject, "first") == 0);
	check("V2 find", ml_online_find("i/inbox/second") == 1L);

	/* Mail by hand arrives while the resident's side is chosen. */
	check("V2 unread by hand", ml_store_unread(0, ML_INBOX) == 1U);
	add_hand_message(2, "later by hand");
	check("V2 unread by hand grows", ml_store_unread(0, ML_INBOX) == 2U);
	found = ml_store_find(0, ML_INBOX, 2);
	check("V2 hand find", found == 1L && ml_store_last_uid(0, ML_INBOX) == 2U);
	messages = ml_messages(&count);
	check("V2 shown unchanged", count == 2U && strcmp(messages[1].subject, "second") == 0);

	/* Another folder of the account: none until its list comes; a gone account: none. */
	ml_online_choose(TEST_ACCOUNT, "sent");
	(void)ml_messages(&count);
	check("V2 other folder empty", count == 0U && ml_store_at(0) == NULL);
	ml_online_choose(TEST_OTHER_ACCOUNT, "inbox");
	(void)ml_messages(&count);
	check("V2 gone account empty", count == 0U);

	/* By hand again. */
	ml_online_choose("", "");
	messages = ml_messages(&count);
	check("V2 hand side", count == 2U && messages[0].key == NULL && messages[0].body_state == MB_BODY_THERE);

	/* Kept and dropped by id; a put of the same id replaces. */
	sample_start(&s, TEST_OTHER_ACCOUNT, "jiro@example.com");
	sample_usual_folders(&s);
	sample_put(&s, 0U);
	check("V2 two resident", ml_online_count() == 2U);
	sample_put(&s, 0U);
	check("V2 same id replaced", ml_online_count() == 2U);
	(void)snprintf(ids[0], sizeof(ids[0]), "%s", TEST_OTHER_ACCOUNT);
	(void)snprintf(ids[1], sizeof(ids[1]), "%s", TEST_ACCOUNT);
	ml_online_keep((const char (*)[33])ids, 2U);
	check("V2 order kept", ml_online_count() == 2U && strcmp(ml_online(0)->id, TEST_OTHER_ACCOUNT) == 0);
	ml_online_keep((const char (*)[33])ids, 1U);
	check("V2 others dropped", ml_online_count() == 1U && ml_online(1) == NULL);

	/* The day's words are written again in both lists. */
	for (index = 0; index < 2U; index++)
		(void)ml_store_redate(TEST_WHEN + (time_t)index * 86400);
	ml_online_choose("", "");
	messages = ml_messages(&count);
	check("V2 redated", count == 2U && messages[0].date_short[0] != '\0');
}

/* Checks choosing a folder of the resident and the lists that come (V3). */
static void
test_choose_folder(void)
{
	static struct sample s;
	static struct harness h;
	const struct ml_message *messages;
	const struct note *row;
	size_t count;

	/* One account by hand and one of the resident, its inbox given. */
	ml_store_release();
	add_hand_account();
	add_hand_message(1, "by hand");
	sample_start(&s, TEST_ACCOUNT, "taro@example.com");
	sample_usual_folders(&s);
	sample_of(&s, "inbox");
	sample_message(&s, "Ann", "resident mail", "hello", TEST_WHEN - 10);
	sample_put(&s, 0U);
	if (harness_open(&h, TEST_WIDE) != 0) {
		check("V3 open", 0);
		return;
	}
	(void)take(&h);
	check("V3 by hand at first", h.view.online[0] == '\0');
	check("V3 sidebar draws the account", drew("Entra ID", 0) && drew("taro@example.com", 0));
	check("V3 other folders folded", drew("Other Folders", 0) && !drew("Newsletters", 0));

	/* The resident's Sent (the last "Sent" of the sidebar). */
	row = note_last("Sent", TEST_LIST_LEFT);
	check("V3 resident sent row", row != NULL && row != note_find("Sent", 0));
	if (row == NULL) {
		harness_close(&h);
		return;
	}
	click(&h, row->x + 3, row->y - 4);

	/* Asked, waiting, and nothing of the old list. */
	(void)take(&h);
	check("V3 place asked", taken_of(ML_ACTION_PLACE) == 1U && strcmp(h.view.stream, "sent") == 0 && strcmp(h.view.online, TEST_ACCOUNT) == 0);
	check("V3 getting", drew("Getting mail...", TEST_LIST_LEFT));
	check("V3 nothing of the inbox", !drew("resident mail", TEST_LIST_LEFT));

	/* The folder's list comes: its rows, with the receivers where the sender stands. */
	sample_of(&s, "sent");
	sample_message(&s, "Me", "sent one", "bye", TEST_WHEN - 30);
	s.people[0].name = "Dee";
	s.people[0].address = "dee@example.com";
	s.lines[0].item.to = s.people;
	s.lines[0].item.to_count = 1U;
	sample_put(&s, 0U);
	draw(&h);
	check("V3 row drawn", drew("sent one", TEST_LIST_LEFT) && !drew("Getting mail...", TEST_LIST_LEFT));
	check("V3 to whom", drew("To: Dee <dee@example.com>", TEST_LIST_LEFT));
	check("V3 counts", drew("Entra ID \xc2\xb7 1 messages, 0 unread", TEST_LIST_LEFT));

	/* The Trash; then a late list of Sent comes, and does not show. */
	row = note_last("Trash", TEST_LIST_LEFT);
	if (row != NULL)
		click(&h, row->x + 3, row->y - 4);
	(void)take(&h);
	check("V3 trash asked", taken_of(ML_ACTION_PLACE) == 1U && strcmp(h.view.stream, "trash") == 0);
	sample_put(&s, 0U);
	draw(&h);
	check("V3 late list not shown", drew("Getting mail...", TEST_LIST_LEFT) && !drew("sent one", TEST_LIST_LEFT));
	sample_of(&s, "trash");
	sample_message(&s, "Ann", "thrown", "gone", TEST_WHEN - 40);
	sample_put(&s, 0U);
	draw(&h);
	check("V3 trash shown", drew("thrown", TEST_LIST_LEFT));

	/* The search narrows by the preview. */
	kl_field_set(&h.view.search, "GON");
	draw(&h);
	check("V3 search preview", drew("thrown", TEST_LIST_LEFT));
	kl_field_set(&h.view.search, "nothing like this");
	draw(&h);
	check("V3 search nothing", !drew("thrown", TEST_LIST_LEFT) && drew("No messages", TEST_LIST_LEFT));
	kl_field_set(&h.view.search, "sender@example");
	draw(&h);
	check("V3 search address", drew("thrown", TEST_LIST_LEFT));
	kl_field_set(&h.view.search, "");

	/* Back to the inbox by hand: the hand list again. */
	draw(&h);
	(void)click_words(&h, "Inbox", 0);
	(void)take(&h);
	messages = ml_messages(&count);
	check("V3 by hand again", h.view.online[0] == '\0' && count == 1U && messages[0].key == NULL);
	check("V3 by hand row", drew("by hand", TEST_LIST_LEFT));
	harness_close(&h);
}

/* Checks opening a message and its body's coming (V4). */
static void
test_open_and_body(void)
{
	static struct sample s;
	static struct harness h;
	const struct note *reason;
	struct mr_body body;

	/* The resident alone, its inbox given. */
	ml_store_release();
	sample_start(&s, TEST_ACCOUNT, "taro@example.com");
	sample_usual_folders(&s);
	sample_of(&s, "inbox");
	sample_message(&s, "Ann", "lunch", "Shall we meet at noon?", TEST_WHEN - 10);
	sample_message(&s, "Bo", "report", "The numbers are in.", TEST_WHEN - 20);
	sample_put(&s, 0U);
	if (harness_open(&h, TEST_WIDE) != 0) {
		check("V4 open", 0);
		return;
	}
	(void)take(&h);

	/* Clicked: one request, the preview and the wait; the unread mark stays. */
	check("V4 row", click_words(&h, "lunch", TEST_LIST_LEFT));
	(void)take(&h);
	check("V4 one body asked", taken_of(ML_ACTION_BODY) == 1U && test_taken_count == 1U);
	check("V4 getting", drew("Getting the message...", TEST_READER_LEFT) && drew("Shall we meet", TEST_READER_LEFT));
	check("V4 stays unread", (ml_store_at(h.view.selected)->flags & ML_UNREAD) != 0U);

	/* The body comes: words, file and code. */
	body_put("i/inbox/lunch", MB_BODY_THERE, "Noon at the corner table.\nSee you.", "menu.pdf", "482913", "");
	draw(&h);
	check("V4 words", drew("Noon at the corner table.", TEST_READER_LEFT) && !drew("Getting the message", 0));
	check("V4 file", drew("menu.pdf", TEST_READER_LEFT) && drew("File, 2 KB", TEST_READER_LEFT));
	check("V4 code", drew("482913", TEST_READER_LEFT));
	check("V4 row keeps preview", drew("Shall we meet at noon?", TEST_LIST_LEFT));

	/* Words alone are asked for again. */
	body_put("i/inbox/report", MB_BODY_TEXT, "Words only here.", "", "", "");
	check("V4 second row", click_words(&h, "report", TEST_LIST_LEFT));
	(void)take(&h);
	check("V4 words only asked", taken_of(ML_ACTION_BODY) == 1U && drew("Words only here.", TEST_READER_LEFT));

	/* A failure: the reason and Try Again, which asks. */
	body_put("i/inbox/report", MB_BODY_FAILED, "", "", "", "damaged");
	draw(&h);
	check("V4 reason", drew("The saved record is damaged.", TEST_READER_LEFT));
	check("V4 preview again", drew("The numbers are in.", TEST_READER_LEFT));
	reason = note_find("Try Again", TEST_READER_LEFT);
	check("V4 try again", reason != NULL);
	if (reason != NULL)
		click(&h, reason->x + 3, reason->y - 4);
	(void)take(&h);
	check("V4 asked again", taken_of(ML_ACTION_BODY) == 1U);

	/* A body for a message not shown is refused. */
	memset(&body, 0, sizeof(body));
	check("V4 unknown key", ml_online_body("i/inbox/nothing", &body) == ENOENT);
	harness_close(&h);
}

/* Checks that the message chosen stays chosen with its scroll over a new list (V5). */
static void
test_stays_chosen(void)
{
	static struct sample s;
	static struct harness h;
	static char words[4096];
	char key[MB_KEY_ROOM];
	char ids[1][33];
	double scroll;
	long index;
	size_t at;

	/* A long body. */
	at = 0;
	for (index = 0; index < 80; index++)
		at += (size_t)snprintf(words + at, sizeof(words) - at, "Line %ld of the long body.\n", index);

	/* Chosen, its body there, scrolled. */
	ml_store_release();
	sample_start(&s, TEST_ACCOUNT, "taro@example.com");
	sample_usual_folders(&s);
	sample_of(&s, "inbox");
	sample_message(&s, "Ann", "older", "p", TEST_WHEN - 100);
	sample_message(&s, "Bo", "oldest", "q", TEST_WHEN - 200);
	sample_put(&s, 0U);
	if (harness_open(&h, TEST_WIDE) != 0) {
		check("V5 open", 0);
		return;
	}
	(void)click_words(&h, "older", TEST_LIST_LEFT);
	body_put("i/inbox/older", MB_BODY_THERE, words, "", "", "");
	draw(&h);
	kl_scroll_move_to(&h.view.reader_scroll, 0.0, 300.0, 0, h.now);
	draw(&h);
	scroll = h.view.reader_scroll.y;
	check("V5 scrolled", scroll > 250.0);

	/* A new list with one more on top: the key found, the body given again. */
	(void)snprintf(key, sizeof(key), "%s", ml_store_at(h.view.selected)->key);
	sample_of(&s, "inbox");
	sample_message(&s, "Cy", "newest", "r", TEST_WHEN - 1);
	sample_message(&s, "Ann", "older", "p", TEST_WHEN - 100);
	sample_message(&s, "Bo", "oldest", "q", TEST_WHEN - 200);
	sample_put(&s, 0U);
	h.view.selected = ml_online_find(key);
	body_put(key, MB_BODY_THERE, words, "", "", "");
	draw(&h);
	check("V5 same message", h.view.selected == 1L && drew("Line 14 of the long body.", TEST_READER_LEFT));
	check("V5 same scroll", h.view.reader_scroll.y == scroll);

	/* A list without it: nothing chosen. */
	sample_of(&s, "inbox");
	sample_message(&s, "Cy", "newest", "r", TEST_WHEN - 1);
	sample_put(&s, 0U);
	h.view.selected = ml_online_find(key);
	draw(&h);
	check("V5 gone", h.view.selected == -1L && drew("No message selected", TEST_READER_LEFT));

	/* The account goes: the view moves to another's inbox. */
	sample_start(&s, TEST_OTHER_ACCOUNT, "jiro@example.com");
	sample_usual_folders(&s);
	sample_put(&s, 0U);
	(void)snprintf(ids[0], sizeof(ids[0]), "%s", TEST_OTHER_ACCOUNT);
	(void)take(&h);
	ml_online_keep((const char (*)[33])ids, 1U);
	draw(&h);
	(void)take(&h);
	check("V5 other account", strcmp(h.view.online, TEST_OTHER_ACCOUNT) == 0 && strcmp(h.view.stream, "inbox") == 0 && taken_of(ML_ACTION_PLACE) == 1U);
	harness_close(&h);

	/* The chosen account goes while one by hand is there: the hand inbox. */
	ml_store_release();
	add_hand_account();
	sample_start(&s, TEST_ACCOUNT, "taro@example.com");
	sample_usual_folders(&s);
	sample_put(&s, 0U);
	if (harness_open(&h, TEST_WIDE) != 0) {
		check("V5 open hand", 0);
		return;
	}
	ml_view_place(&h.view, TEST_ACCOUNT, "inbox");
	draw(&h);
	ml_online_keep(NULL, 0U);
	draw(&h);
	check("V5 to the hand inbox", h.view.online[0] == '\0' && h.view.account == 0 && h.view.folder == ML_INBOX);
	harness_close(&h);
}

/* Checks the tools and the menu of an account that allows nothing, and one that allows all (V6). */
static void
test_not_allowed(void)
{
	static struct sample s;
	static struct harness h;
	static const unsigned actions[5] = { ML_ACTION_NEW, ML_ACTION_REPLY, ML_ACTION_REPLY_ALL, ML_ACTION_ARCHIVE, ML_ACTION_DELETE };
	static const char *const kept[2] = { "sent", "drafts" };
	static const char *const names[2] = { "Sent", "Drafts" };
	const struct note *row;
	size_t index;

	/* Nothing allowed. */
	ml_store_release();
	sample_start(&s, TEST_ACCOUNT, "taro@example.com");
	sample_usual_folders(&s);
	sample_of(&s, "inbox");
	sample_message(&s, "Ann", "mail", "p", TEST_WHEN - 10);
	sample_put(&s, 0U);
	if (harness_open(&h, TEST_WIDE) != 0) {
		check("V6 open", 0);
		return;
	}
	(void)click_words(&h, "mail", TEST_LIST_LEFT);
	(void)take(&h);
	check("V6 no write tools", !drew("Reply", TEST_READER_LEFT) && !drew("Forward", TEST_READER_LEFT));
	check("V6 no move tools", !drew_icon(KL_ICON_TRASH, TEST_READER_LEFT) && !drew_icon(KL_ICON_FOLDER_LINE, TEST_READER_LEFT));
	for (index = 0; index < 5U; index++) {
		h.view.notice[0] = '\0';
		ml_view_action(&h.view, actions[index], h.now);
		check("V6 notice", strcmp(h.view.notice, "This account can only be read for now.") == 0);
	}
	(void)take(&h);
	check("V6 no request", test_taken_count == 0U && !h.view.composing && h.view.selected == 0L);
	harness_close(&h);

	/* Both allowed: every tool, the message read and marked. */
	sample_put(&s, ML_ALLOW_CHANGE | ML_ALLOW_SEND);
	if (harness_open(&h, TEST_WIDE) != 0) {
		check("V6 open allowed", 0);
		return;
	}
	(void)click_words(&h, "mail", TEST_LIST_LEFT);
	(void)take(&h);
	check("V6 read", taken_of(ML_ACTION_SEEN) == 1U && taken_of(ML_ACTION_BODY) == 1U);
	check("V6 tools", drew("Reply", TEST_READER_LEFT) && drew("Reply All", TEST_READER_LEFT) && drew("Forward", TEST_READER_LEFT));
	check("V6 move tools", drew_icon(KL_ICON_TRASH, TEST_READER_LEFT) && drew_icon(KL_ICON_FOLDER_LINE, TEST_READER_LEFT));
	ml_view_action(&h.view, ML_ACTION_NEW, h.now);
	check("V6 new written", h.view.composing);
	harness_close(&h);

	/* A sent message and a draft are deleted, but not archived. */
	for (index = 0; index < 2U; index++) {
		ml_store_release();
		sample_start(&s, TEST_ACCOUNT, "taro@example.com");
		sample_usual_folders(&s);
		sample_of(&s, kept[index]);
		sample_message(&s, "Ann", "mail", "p", TEST_WHEN - 10);
		sample_put(&s, ML_ALLOW_CHANGE | ML_ALLOW_SEND);
		if (harness_open(&h, TEST_WIDE) != 0) {
			check("V6 open kept", 0);
			return;
		}
		(void)take(&h);
		row = note_last(names[index], TEST_LIST_LEFT);
		if (row != NULL)
			click(&h, row->x + 3, row->y - 4);
		(void)take(&h);
		sample_put(&s, ML_ALLOW_CHANGE | ML_ALLOW_SEND);
		draw(&h);
		(void)click_words(&h, "mail", TEST_LIST_LEFT);
		(void)take(&h);
		check("V6 kept folder", strcmp(h.view.stream, kept[index]) == 0 && h.view.selected == 0L);
		check("V6 no archive tool", drew_icon(KL_ICON_TRASH, TEST_READER_LEFT) && !drew_icon(KL_ICON_FOLDER_LINE, TEST_READER_LEFT));
		ml_view_action(&h.view, ML_ACTION_ARCHIVE, h.now);
		check("V6 archive told", strcmp(h.view.notice, "Sent messages and drafts cannot be archived.") == 0);
		(void)take(&h);
		check("V6 not archived", taken_of(ML_ACTION_ARCHIVE) == 0U && h.view.selected == 0L);
		ml_view_action(&h.view, ML_ACTION_DELETE, h.now);
		(void)take(&h);
		check("V6 deleted", taken_of(ML_ACTION_DELETE) == 1U);
		harness_close(&h);
	}
}

/* Checks the folded folders and scrolling to the last of many (V7). */
static void
test_folded_folders(void)
{
	static struct sample s;
	static struct harness h;
	const struct note *fold;
	char stream[24];
	char name[24];
	size_t index;

	/* The parts and 300 folders of the user's, four unread among them. */
	ml_store_release();
	sample_start(&s, TEST_ACCOUNT, "taro@example.com");
	sample_folder(&s, "inbox", "Inbox", "", MB_ROLE_INBOX, 7);
	for (index = 0; index < 300U; index++) {
		(void)snprintf(stream, sizeof(stream), "u%zu", index);
		(void)snprintf(name, sizeof(name), "Folder%zu", index);
		sample_folder(&s, stream, name, "", MB_ROLE_NONE, index < 4U ? 1 : -1);
	}
	sample_of(&s, "inbox");
	sample_put(&s, 0U);
	if (harness_open(&h, TEST_WIDE) != 0) {
		check("V7 open", 0);
		return;
	}
	fold = note_find("Other Folders", 0);
	check("V7 fold row", fold != NULL && drew_icon(KL_ICON_DISCLOSURE, 0));
	check("V7 fold count", note_find("4", 0) != NULL);
	check("V7 folded", !drew("Folder0", 0));
	if (fold == NULL) {
		harness_close(&h);
		return;
	}
	click(&h, fold->x + 3, fold->y - 4);
	check("V7 opened", drew("Folder0", 0));

	/* To the last (the folders' height is the last frame's). */
	draw(&h);
	kl_scroll_move_to(&h.view.sidebar_scroll, 0.0, 100000.0, 0, h.now);
	draw(&h);
	draw(&h);
	check("V7 last row", drew("Folder299", 0) && !drew("Folder0", 0));
	kl_scroll_move_to(&h.view.sidebar_scroll, 0.0, 0.0, 0, h.now);
	draw(&h);
	(void)click_words(&h, "Other Folders", 0);
	check("V7 closed", !drew("Folder0", 0) && note_find("Other Folders", 0) != NULL);
	harness_close(&h);
}

/* Checks the three panes with a resident account only, and the form with none (V8). */
static void
test_no_account_by_hand(void)
{
	static struct sample s;
	static struct harness h;

	/* No account at all: the form. */
	ml_store_release();
	if (harness_open(&h, TEST_WIDE) != 0) {
		check("V8 open empty", 0);
		return;
	}
	check("V8 form", drew("Add an Account", 0));

	/* The resident's account comes: three panes, its inbox asked. */
	sample_start(&s, TEST_ACCOUNT, "taro@example.com");
	sample_usual_folders(&s);
	sample_put(&s, 0U);
	draw(&h);
	draw(&h);
	(void)take(&h);
	check("V8 no form", !drew("Add an Account", 0) && drew("Entra ID", 0));
	check("V8 inbox asked", taken_of(ML_ACTION_PLACE) == 1U && strcmp(h.view.stream, "inbox") == 0);
	check("V8 reader pane", drew("No message selected", TEST_READER_LEFT));
	check("V8 waiting", drew("Getting mail...", TEST_LIST_LEFT));

	/* Add Account still opens the form, with Cancel to go back. */
	ml_view_action(&h.view, ML_ACTION_ADD_ACCOUNT, h.now);
	draw(&h);
	check("V8 add account", drew("Add an Account", 0) && drew("Cancel", 0));
	ml_view_action(&h.view, ML_ACTION_CANCEL, h.now);
	draw(&h);
	check("V8 cancelled", !drew("Add an Account", 0));
	harness_close(&h);
}

/* Draws one frame of a window of a height no larger than the canvas's. */
static void
draw_low(
	struct harness *h,
	int height)
{
	/* The frame's notes start empty. */
	test_note_count = 0;
	h->now += 16000U;
	kl_ui_begin(h->ui, h->now);
	ml_view_draw(&h->view, h->ui, &h->style, h->width, height, h->now);
	(void)kl_ui_end(h->ui, h->now);
}

/* Checks the rows the page of a new account offers (V10). */
static void
test_service_rows(void)
{
	static struct harness h;

	/* No account at all, asked to add one. */
	ml_store_release();
	if (harness_open(&h, TEST_WIDE) != 0) {
		check("V10 open", 0);
		return;
	}
	ml_view_action(&h.view, ML_ACTION_ADD_ACCOUNT, h.now);
	draw(&h);
	check("V10 page", drew("Add an Account", 0) && drew("Choose the mail you use.", 0));
	check("V10 the two Microsoft services", drew("Entra ID (Azure AD)", 0) && drew("Work or school account", 0) && drew("Microsoft Account", 0) && drew("Outlook.com, Hotmail", 0));
	check("V10 other", drew("Other (IMAP)", 0) && drew("Enter the servers' names and a password", 0));
	check("V10 google", drew("Google Account", 0) && drew("Gmail", 0));
	check("V10 no service the resident cannot keep", !drew("Apple Account", 0) && !drew("iCloud Mail", 0));
	check("V10 where the others sign in", drew("The others sign in", 0));
	check("V10 no form", !drew("IMAP server", 0));
	check("V10 no cancel", !drew("Cancel", 0) && !drew("Back", 0));
	harness_close(&h);
}

/* Checks what pressing the rows and Back does (V11). */
static void
test_service_presses(void)
{
	static struct harness h;

	/* No account at all, asked to add one. */
	ml_store_release();
	if (harness_open(&h, TEST_WIDE) != 0) {
		check("V11 open", 0);
		return;
	}
	ml_view_action(&h.view, ML_ACTION_ADD_ACCOUNT, h.now);
	draw(&h);
	(void)take(&h);

	/* A service's row asks the window for Settings; the page stays. */
	check("V11 press", click_words(&h, "Microsoft Account", 0));
	(void)take(&h);
	check("V11 one request", taken_of(ML_ACTION_ADD_SERVICE) == 1U && test_taken_count == 1U && test_taken[0].message == (long)KL_ONLINE_SERVICE_MICROSOFT_PERSONAL);
	check("V11 page stays", drew("Choose the mail you use.", 0));

	/* Once Settings was opened, the last line says so. */
	h.view.asked = 1;
	draw(&h);
	check("V11 finish words", drew("Finish signing in in Settings.", 0) && !drew("The others sign in", 0));
	h.view.asked = 0;

	/* Other: the form, with Back and no Cancel. */
	check("V11 other", click_words(&h, "Other (IMAP)", 0));
	draw(&h);
	check("V11 form", drew("IMAP server", 0) && drew("Back", 0) && !drew("Cancel", 0));

	/* What was written stays over Back. */
	kl_field_set(&h.view.setup_name, "Alex");
	check("V11 back", click_words(&h, "Back", 0));
	draw(&h);
	check("V11 list again", drew("Choose the mail you use.", 0) && h.view.setup_name.length == 4U);
	harness_close(&h);

	/* With an account there, the list can be cancelled, and Add Account starts over with empty fields. */
	add_hand_account();
	if (harness_open(&h, TEST_WIDE) != 0) {
		check("V11 open with an account", 0);
		return;
	}
	ml_view_action(&h.view, ML_ACTION_ADD_ACCOUNT, h.now);
	draw(&h);
	kl_field_set(&h.view.setup_name, "Alex");
	check("V11 cancel offered", drew("Cancel", 0));
	check("V11 cancel", click_words(&h, "Cancel", 0));
	draw(&h);
	check("V11 cancelled", !drew("Choose the mail you use.", 0) && !h.view.adding);
	ml_view_action(&h.view, ML_ACTION_ADD_ACCOUNT, h.now);
	draw(&h);
	check("V11 fields empty", drew("Choose the mail you use.", 0) && h.view.setup_name.length == 0U && h.view.choice == -1);

	/* Edit Account shows the form of the account at once. */
	ml_view_action(&h.view, ML_ACTION_CANCEL, h.now);
	ml_view_action(&h.view, ML_ACTION_EDIT_ACCOUNT, h.now);
	draw(&h);
	check("V11 edit form", drew("Edit Account", 0) && drew("Remove Account", 0) && drew("Cancel", 0) && !drew("Back", 0));
	harness_close(&h);
}

/* Checks the keyboard on the page and a small window (V12). */
static void
test_service_keys(void)
{
	static struct harness h;
	const struct note *row;
	const struct note *cancel;

	/* No account at all: Up and Down stop at the ends, Enter presses, Esc does not close. */
	ml_store_release();
	if (harness_open(&h, TEST_WIDE) != 0) {
		check("V12 open", 0);
		return;
	}
	ml_view_action(&h.view, ML_ACTION_ADD_ACCOUNT, h.now);
	draw(&h);
	(void)take(&h);
	ml_view_key(&h.view, KL_KEY_UP, 0U, h.now);
	check("V12 up stops at the top", h.view.choice == 0);
	ml_view_key(&h.view, KL_KEY_ESC, 0U, h.now);
	draw(&h);
	check("V12 esc keeps the page", drew("Choose the mail you use.", 0) && h.view.adding);
	ml_view_action(&h.view, ML_ACTION_ADD_ACCOUNT, h.now);
	draw(&h);
	ml_view_key(&h.view, KL_KEY_DOWN, 0U, h.now);
	ml_view_key(&h.view, KL_KEY_DOWN, 0U, h.now);
	ml_view_key(&h.view, KL_KEY_DOWN, 0U, h.now);
	draw(&h);
	ml_view_key(&h.view, KL_KEY_DOWN, 0U, h.now);
	ml_view_key(&h.view, KL_KEY_DOWN, 0U, h.now);
	check("V12 down stops at the bottom", h.view.choice == 3);
	ml_view_key(&h.view, KL_KEY_ENTER, 0U, h.now);
	draw(&h);
	check("V12 enter on other", drew("IMAP server", 0));
	harness_close(&h);

	/* Enter on a service asks for it; with an account there, Esc closes. */
	add_hand_account();
	if (harness_open(&h, TEST_WIDE) != 0) {
		check("V12 open with an account", 0);
		return;
	}
	ml_view_action(&h.view, ML_ACTION_ADD_ACCOUNT, h.now);
	draw(&h);
	(void)take(&h);
	ml_view_key(&h.view, KL_KEY_DOWN, 0U, h.now);
	ml_view_key(&h.view, KL_KEY_ENTER, 0U, h.now);
	(void)take(&h);
	check("V12 enter on a service", taken_of(ML_ACTION_ADD_SERVICE) == 1U && test_taken[0].message == (long)KL_ONLINE_SERVICE_MICROSOFT_WORK);
	ml_view_key(&h.view, KL_KEY_ESC, 0U, h.now);
	draw(&h);
	check("V12 esc closes", !drew("Choose the mail you use.", 0) && !h.view.adding);

	/* A narrow and low window: every row and Cancel inside it. */
	ml_view_action(&h.view, ML_ACTION_ADD_ACCOUNT, h.now);
	harness_size(&h, TEST_NARROW);
	draw_low(&h, 500);
	row = note_find("Other (IMAP)", 0);
	cancel = note_find("Cancel", 0);
	check("V12 low rows", row != NULL && row->y < 500 && note_find("Microsoft Account", 0) != NULL && note_find("Google Account", 0) != NULL);
	check("V12 low cancel", cancel != NULL && cancel->y < 500);
	harness_close(&h);
}

/* Gives the view an answer of the online accounts that can add services. */
static void
offers_set(
	struct harness *h,
	unsigned services)
{
	/* No account with its mail off. */
	memset(&h->view.offers, 0, sizeof(h->view.offers));
	h->view.offers.known = 1;
	h->view.offers.services = services;
}

/* Checks the rows the online accounts allow and the rows of an account whose mail is off (V13). */
static void
test_service_offers(void)
{
	static struct harness h;
	static uint32_t short_pixels[TEST_WIDE * TEST_HEIGHT];
	char address[ML_TEXT_MAX];
	char words[ML_TEXT_MAX + 64];
	size_t at;
	size_t index;
	int icon_x;
	int differs;
	int x;
	int y;

	/* No account at all, asked to add one: before an answer, every row. */
	ml_store_release();
	if (harness_open(&h, TEST_WIDE) != 0) {
		check("V13 open", 0);
		return;
	}
	ml_view_action(&h.view, ML_ACTION_ADD_ACCOUNT, h.now);
	draw(&h);
	(void)take(&h);
	check("V13 unknown", drew("Entra ID (Azure AD)", 0) && drew("Microsoft Account", 0) && drew("Google Account", 0) && drew("Other (IMAP)", 0));

	/* A choice made before the answer is none once the rows change. */
	ml_view_key(&h.view, KL_KEY_DOWN, 0U, h.now);
	ml_view_key(&h.view, KL_KEY_DOWN, 0U, h.now);
	ml_view_key(&h.view, KL_KEY_DOWN, 0U, h.now);
	check("V13 third row chosen", h.view.choice == 2);

	/* No service can be added: Other alone, and no words about the others. */
	offers_set(&h, 0U);
	draw(&h);
	check("V13 other only", drew("Other (IMAP)", 0) && !drew("Microsoft Account", 0) && !drew("Google Account", 0) && !drew("Entra ID (Azure AD)", 0));
	check("V13 no words below", !drew("The others sign in", 0));
	check("V13 choice dropped", h.view.choice == -1);

	/* One service: two rows, the second is Other. */
	offers_set(&h, 1U << KL_ONLINE_SERVICE_MICROSOFT_PERSONAL);
	draw(&h);
	check("V13 one service", drew("Microsoft Account", 0) && drew("Other (IMAP)", 0) && !drew("Google Account", 0) && drew("The others sign in", 0));
	ml_view_key(&h.view, KL_KEY_DOWN, 0U, h.now);
	ml_view_key(&h.view, KL_KEY_DOWN, 0U, h.now);
	check("V13 second chosen", h.view.choice == 1);
	ml_view_key(&h.view, KL_KEY_ENTER, 0U, h.now);
	draw(&h);
	(void)take(&h);
	check("V13 enter on other", drew("IMAP server", 0) && taken_of(ML_ACTION_ADD_SERVICE) == 0U);
	ml_view_action(&h.view, ML_ACTION_ADD_ACCOUNT, h.now);

	/* An account whose mail is off: its row is there though the service cannot be added, and says so. */
	offers_set(&h, 0U);
	(void)snprintf(h.view.offers.off[KL_ONLINE_SERVICE_MICROSOFT_PERSONAL], sizeof(h.view.offers.off[0]), "%s", "jiro@example.org");
	draw(&h);
	check("V13 mail off row", drew("Microsoft Account", 0) && drew("jiro@example.org is signed in. Turn on Mail in Settings.", 0) && !drew("Outlook.com, Hotmail", 0));
	check("V13 press the row", click_words(&h, "Microsoft Account", 0));
	(void)take(&h);
	check("V13 asked for", taken_of(ML_ACTION_ADD_SERVICE) == 1U && test_taken[0].message == (long)KL_ONLINE_SERVICE_MICROSOFT_PERSONAL);

	/* A long address is cut inside its card: nothing right of the row's mark changes. */
	draw(&h);
	icon_x = 0;
	for (index = 0; index < test_note_count; index++) {
		if (test_notes[index].icon == (int)KL_ICON_DISCLOSURE && test_notes[index].x > icon_x)
			icon_x = test_notes[index].x;
	}
	check("V13 mark found", icon_x != 0);
	memcpy(short_pixels, h.pixels, sizeof(short_pixels));
	for (at = 0; at < 200U; at++)
		address[at] = 'm';
	address[at] = '\0';
	(void)snprintf(h.view.offers.off[KL_ONLINE_SERVICE_MICROSOFT_PERSONAL], sizeof(h.view.offers.off[0]), "%s", address);
	draw(&h);
	(void)snprintf(words, sizeof(words), "%s is signed in. Turn on Mail in Settings.", address);
	check("V13 long address drawn", drew(words, 0));
	differs = 0;
	for (y = 0; y < TEST_HEIGHT; y++) {
		for (x = icon_x; x < TEST_WIDE; x++) {
			if (h.pixels[y * TEST_WIDE + x] != short_pixels[y * TEST_WIDE + x])
				differs = 1;
		}
	}
	check("V13 long address cut", !differs);
	harness_close(&h);
}

/* Checks the line of the form that names the row for an address (V14). */
static void
test_form_hints(void)
{
	static const struct {
		const char *address;
		const char *words;
	} table[] = {
		{ "a@outlook.com", "For this address, go back and choose Microsoft Account." },
		{ "a@hotmail.com", "For this address, go back and choose Microsoft Account." },
		{ "a@live.com", "For this address, go back and choose Microsoft Account." },
		{ "a@msn.com", "For this address, go back and choose Microsoft Account." },
		{ "A@OutLook.COM", "For this address, go back and choose Microsoft Account." },
		{ "a@gmail.com", "For this address, go back and choose Google Account." },
		{ "a@googlemail.com", "For this address, go back and choose Google Account." },
		{ "a@icloud.com", "With iCloud, use an app-specific password made at account.apple.com." },
		{ "a@me.com", "With iCloud, use an app-specific password made at account.apple.com." },
		{ "a@mac.com", "With iCloud, use an app-specific password made at account.apple.com." },
		{ "a@gmail.com.example.net", NULL },
		{ "a@example.net", NULL },
		{ "outlook.com", NULL },
		{ "a@", NULL },
		{ "", NULL }
	};
	static const char usual[] = "Mail reads with IMAP and sends with SMTP. With Gmail, use an app password.";
	static struct harness h;
	const char *words;
	size_t index;
	int shown;

	/* The form of a new account. */
	ml_store_release();
	if (harness_open(&h, TEST_WIDE) != 0) {
		check("V14 open", 0);
		return;
	}
	ml_view_action(&h.view, ML_ACTION_ADD_ACCOUNT, h.now);
	h.view.choosing = 0;

	/* Each address: Apple has no row, so its addresses have the password's words. */
	for (index = 0; index < sizeof(table) / sizeof(table[0]); index++) {
		kl_field_set(&h.view.setup_address, table[index].address);
		draw(&h);
		words = table[index].words;
		if (words == NULL)
			words = usual;
		shown = drew(words, 0);
		if (!shown)
			printf("V14 row %zu\n", index);
		check("V14 hint", shown);
	}

	/* A service that cannot be added has no row to name. */
	offers_set(&h, 1U << KL_ONLINE_SERVICE_MICROSOFT_PERSONAL);
	kl_field_set(&h.view.setup_address, "a@gmail.com");
	draw(&h);
	check("V14 no google row", drew(usual, 0));
	offers_set(&h, 0U);
	kl_field_set(&h.view.setup_address, "a@outlook.com");
	draw(&h);
	check("V14 no outlook row", drew(usual, 0));
	harness_close(&h);

	/* The form of an account edited keeps the usual words. */
	add_hand_account();
	if (harness_open(&h, TEST_WIDE) != 0) {
		check("V14 open edit", 0);
		return;
	}
	ml_view_action(&h.view, ML_ACTION_EDIT_ACCOUNT, h.now);
	kl_field_set(&h.view.setup_address, "a@gmail.com");
	draw(&h);
	check("V14 edit", drew("Edit Account", 0) && drew(usual, 0));
	harness_close(&h);
}

/* Writes pictures of the page of a new account, wide on glass and narrow (V9). */
static void
pictures_services(
	const char *directory,
	unsigned appearance,
	const char *name)
{
	static struct harness h;
	char file[64];
	int narrow;
	int width;

	/* Each width. */
	test_appearance = appearance;
	keiui_theme_set(test_appearance, 0U);
	for (narrow = 0; narrow < 2; narrow++) {
		width = TEST_WIDE;
		if (narrow != 0)
			width = TEST_NARROW;
		ml_store_release();
		add_hand_account();
		if (harness_open(&h, width) != 0) {
			check("V9 open services", 0);
			return;
		}
		h.view.glass = !narrow;
		ml_view_action(&h.view, ML_ACTION_ADD_ACCOUNT, h.now);
		draw(&h);
		ml_view_key(&h.view, KL_KEY_DOWN, 0U, h.now);
		draw(&h);
		(void)snprintf(file, sizeof(file), "services-%s-%s", narrow ? "narrow" : "wide", name);
		picture(&h, directory, file, !narrow);
		harness_close(&h);
	}
}

/* Writes pictures of the window: wide and narrow, opaque and glass, light and dark, and with other pane widths (V9). */
static void
test_pictures(
	const char *directory)
{
	static struct sample s;
	static struct harness h;
	static const char *const names[2] = { "light", "dark" };
	static const unsigned appearances[2] = { KL_APPEARANCE_LIGHT, KL_APPEARANCE_DARK };
	static char words[] = "Hello Taro,\n\nThe draft of the plan is attached. Please look at the second page before Friday, "
	    "and tell me whether the dates still work for your team.\n\nThank you,\nAnn";
	char name[64];
	size_t index;
	int mode;

	/* One account by hand and two folders' worth of the resident's. */
	ml_store_release();
	add_hand_account();
	add_hand_message(1, "Weekly report");
	sample_start(&s, TEST_ACCOUNT, "taro@example.com");
	sample_usual_folders(&s);
	sample_folder(&s, "long", "A very long folder name for the quarterly budget reviews", "projects", MB_ROLE_NONE, 12);
	sample_folder(&s, "deep", "Deeper", "long", MB_ROLE_NONE, 1234);
	sample_of(&s, "inbox");
	sample_message(&s, "Ann Smith", "Plan for next quarter", "The draft of the plan is attached. Please look at it.", TEST_WHEN - 600);
	s.lines[0].item.file = 1;
	sample_message(&s, "Bo Long Name Who Writes Very Long Names Indeed", "A subject that goes on and on past the width of the list", "And a preview that goes on as long as the subject does.", TEST_WHEN - 90000);
	sample_message(&s, "Accounts", "Your sign-in code", "Use 482913 to sign in.", TEST_WHEN - 260000);
	s.lines[2].item.read = 1;
	s.people[0].name = "Taro Yamada";
	s.people[0].address = "taro@example.com";
	for (index = 0; index < 3U; index++) {
		s.lines[index].item.to = s.people;
		s.lines[index].item.to_count = 1U;
	}

	/* Each appearance, from a list whose bodies are not there. */
	for (index = 0; index < 2U; index++) {
		test_appearance = appearances[index];
		keiui_theme_set(test_appearance, 0U);
		sample_put(&s, 0U);
		for (mode = 0; mode < 2; mode++) {
			if (harness_open(&h, TEST_WIDE) != 0) {
				check("V9 open", 0);
				return;
			}
			h.view.glass = mode;
			ml_view_place(&h.view, TEST_ACCOUNT, "inbox");
			h.view.unfolded = 1U;
			draw(&h);
			(void)click_words(&h, "Plan for next quarter", TEST_LIST_LEFT);
			body_put("i/inbox/Plan for next quarter", MB_BODY_THERE, words, "quarter-plan.pdf", "", "");
			draw(&h);
			(void)snprintf(name, sizeof(name), "wide-%s-%s", names[index], mode ? "glass" : "opaque");
			picture(&h, directory, name, mode);

			/* The folders scrolled to the deepest, at the narrowest pane. */
			h.view.panes.panes[0].chosen = 180;
			draw(&h);
			kl_scroll_move_to(&h.view.sidebar_scroll, 0.0, 100000.0, 0, h.now);
			draw(&h);
			(void)snprintf(name, sizeof(name), "folders-%s-%s", names[index], mode ? "glass" : "opaque");
			picture(&h, directory, name, mode);

			/* The panes dragged narrow and wide. */
			h.view.panes.panes[0].chosen = 180;
			h.view.panes.panes[1].chosen = 260;
			draw(&h);
			draw(&h);
			(void)snprintf(name, sizeof(name), "panes-narrow-%s-%s", names[index], mode ? "glass" : "opaque");
			picture(&h, directory, name, mode);
			h.view.panes.panes[0].chosen = 360;
			h.view.panes.panes[1].chosen = 600;
			draw(&h);
			draw(&h);
			(void)snprintf(name, sizeof(name), "panes-wide-%s-%s", names[index], mode ? "glass" : "opaque");
			picture(&h, directory, name, mode);
			harness_close(&h);
		}

		/* The narrow window: the list, then the reader with a body on its way and a failed one. */
		if (harness_open(&h, TEST_NARROW) != 0) {
			check("V9 open narrow", 0);
			return;
		}
		ml_view_place(&h.view, TEST_ACCOUNT, "inbox");
		draw(&h);
		draw(&h);
		(void)snprintf(name, sizeof(name), "narrow-list-%s", names[index]);
		picture(&h, directory, name, 0);
		(void)click_words(&h, "Your sign-in code", 0);
		(void)snprintf(name, sizeof(name), "narrow-getting-%s", names[index]);
		picture(&h, directory, name, 0);
		body_put("i/inbox/Your sign-in code", MB_BODY_FAILED, "", "", "", "offline");
		draw(&h);
		(void)snprintf(name, sizeof(name), "narrow-failed-%s", names[index]);
		picture(&h, directory, name, 0);
		harness_close(&h);
	}

	/* The page of a new account. */
	pictures_services(directory, KL_APPEARANCE_LIGHT, "light");
	pictures_services(directory, KL_APPEARANCE_DARK, "dark");

	/* Back to light. */
	test_appearance = KL_APPEARANCE_LIGHT;
	keiui_theme_set(test_appearance, 0U);
}

/*
 * Writes the window's pixels as a PPM picture; on glass the desktop between
 * the cards is stood in for by a plain color under them.
 */
static void
picture(
	struct harness *h,
	const char *directory,
	const char *name,
	int glass)
{
	char path[1024];
	FILE *file;
	uint32_t pixel;
	unsigned alpha;
	unsigned under[3];
	unsigned char rgb[3];
	size_t index;
	size_t count;
	int channel;

	/* The file of the picture. */
	(void)snprintf(path, sizeof(path), "%s/%s.ppm", directory, name);
	file = fopen(path, "wb");
	if (file == NULL) {
		check("V9 picture file", 0);
		return;
	}

	/* What lies under glass: a soft blue-grey. */
	under[0] = 96;
	under[1] = 128;
	under[2] = 160;

	/* The pixels over it (they are premultiplied ARGB). */
	fprintf(file, "P6\n%d %d\n255\n", h->width, TEST_HEIGHT);
	count = (size_t)h->width * TEST_HEIGHT;
	for (index = 0; index < count; index++) {
		pixel = h->pixels[index];
		alpha = pixel >> 24;
		for (channel = 0; channel < 3; channel++) {
			rgb[channel] = (unsigned char)(pixel >> (16 - 8 * channel));
			if (glass)
				rgb[channel] = (unsigned char)(rgb[channel] + under[channel] * (255U - alpha) / 255U);
		}
		(void)fwrite(rgb, 1U, 3U, file);
	}

	/* Closed. */
	(void)fclose(file);
}
