/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the installer's window as drawn (installer/screens.c, with
 * libkeiland's drawing, text and widgets): pictures of S3, S4 and S8 for a
 * disk whose table cannot be read, a disk of another system and a free
 * space on it, in English and Japanese, at the window's usual size.  The
 * probe is given to the installer as the helper's lines, and the choices are
 * made through the same functions the screens call.  Watched: the texts
 * drawn (that each warning is drawn whole, and that no row's title or detail
 * is cut), where the switch that agrees to what is erased and Install stand,
 * and whether Install is offered.
 *
 *   installer-view-host-test OUTDIR FONT FALLBACK
 */

#include "userland/desktop/installer/installer.h"

#include <keiland/keiland_appearance.h>
#include <keiland/keiland_text.h>
#include <keiland/keiland_theme.h>
#include <keiland/keiland_tr.h>

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The window's usual size (main.c's), and the smallest it takes. */
#define TEST_WIDTH		980
#define TEST_HEIGHT		700
#define TEST_SMALL_WIDTH	640
#define TEST_SMALL_HEIGHT	480

/* The largest picture: the usual size at 150 percent. */
#define TEST_PIXELS_MAX	(1500L * 1100L)

/* The texts of one frame kept, and their room. */
#define TEST_DRAWN_ROOM	32768

/* The registration of the test's disk. */
#define TEST_DISK	7U

void keiui_theme_set(unsigned appearance, unsigned accent);

int __real_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __wrap_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __real_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
int __wrap_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);

/* The failures counted; the run fails when it is not zero. */
static int test_failures;

/* Every text the last frame drew, the spaces left out, and the rows cut. */
static char test_text_drawn[TEST_DRAWN_ROOM];
static size_t test_text_used;
static int test_cut;

/* The texts the last frame drew to fit a width (the rows' labels), the spaces left out, each on its own line. */
static char test_labels[TEST_DRAWN_ROOM];
static size_t test_labels_used;

/* The window under test. */
static struct inst_app test_app;
static uint32_t test_pixels[TEST_PIXELS_MAX];
static uint64_t test_now = 1000000U;
static const char *test_out;
static const char *test_language = "en";
static int test_width = TEST_WIDTH;
static int test_height = TEST_HEIGHT;
static unsigned test_scale = 96U;

static void test_start(void);
static void test_release(void);
static void test_frame(void);
static void test_probe_disk(const char *table, int entries, int windows);
static void test_probe_line(const char *format, ...);
static void test_choose_disk(void);
static void test_to_confirm(int whole);
static void test_write(const char *name);
static void test_report(const char *name);
static void test_expect_words(const char *name, const char *english);
static void test_expect_label(const char *name, const char *english);
static const struct inst_logged *test_control(const char *name);
static void test_expect(int condition, const char *what);
static void test_damaged_whole(void);
static void test_windows_disk(void);
static void test_free(void);
static void test_free_then_damaged(int empty_disk);
static void test_busy(void);
static void test_user(void);
static void test_refusal(const char *pin, const char *pin_again, const char *english, const char *what);

/*
 * Runs the pictures in each language and size.
 */
int
main(
	int argc,
	char **argv)
{
	static const char *const languages[] = {"en", "ja"};
	static const struct {
		int width;
		int height;
		unsigned scale;
	} sizes[] = {
		{TEST_WIDTH, TEST_HEIGHT, 96U},
		{TEST_WIDTH, TEST_HEIGHT, 144U},
		{TEST_SMALL_WIDTH, TEST_SMALL_HEIGHT, 96U}
	};
	size_t language;
	size_t size;
	int error;

	if (argc != 4) {
		fprintf(stderr, "usage: installer-view-host-test OUTDIR FONT FALLBACK\n");
		return 2;
	}
	test_out = argv[1];
	error = kl_text_open(&test_app.text, argv[2], argv[3]);
	if (error != 0) {
		fprintf(stderr, "installer-view-host-test: cannot open the fonts\n");
		return 2;
	}
	keiui_theme_set(KL_APPEARANCE_LIGHT, 0U);

	for (language = 0; language < sizeof(languages) / sizeof(languages[0]); language++) {
		test_language = languages[language];
		error = kl_tr_open_directory("userland/desktop/locale", "installer", test_language);
		if (language != 0U)
			test_expect(error == 0, "the catalog opens");
		for (size = 0; size < sizeof(sizes) / sizeof(sizes[0]); size++) {
			test_width = sizes[size].width;
			test_height = sizes[size].height;
			test_scale = sizes[size].scale;
			test_damaged_whole();
			test_windows_disk();
			test_free();
			test_free_then_damaged(0);
			test_free_then_damaged(1);
			test_busy();
			test_user();
		}
		kl_tr_close();
	}
	test_release();
	kl_text_close(&test_app.text);

	if (test_failures != 0) {
		printf("installer-view-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	printf("installer-view-host-test: PASS\n");
	return 0;
}

/* S3 and S8 of a disk whose table cannot be read, the whole disk chosen. */
static void
test_damaged_whole(void)
{
	const struct inst_logged *agree;
	const char *reason;

	test_start();
	test_probe_disk("damaged", 0, 0);
	test_choose_disk();
	inst_show(&test_app, INST_S3);
	inst_way_choose(&test_app, 1);
	test_frame();
	test_report("s3-damaged");
	test_expect_words("s3-damaged",
			  "The partition table of this disk cannot be read. The disk may look empty, but another system or data may still be on it. Using the whole disk erases all of it.");

	test_to_confirm(1);
	test_frame();
	reason = inst_next_refusal(&test_app);
	test_expect(reason != NULL, "s8-damaged: Install waits for the agreement");
	test_report("s8-damaged");
	test_expect_words("s8-damaged",
			  "The partition table of this disk cannot be read. The disk may look empty, but another system or data may still be on it. Using the whole disk erases all of it.");
	test_expect_words("s8-damaged", "Erase the disk and anything still on it");

	/* The agreement given, Install is offered. */
	agree = test_control("erase-agree");
	test_expect(agree != NULL, "s8-damaged: the switch is drawn");
	test_app.erase_agreed = 1;
	test_frame();
	reason = inst_next_refusal(&test_app);
	test_expect(reason == NULL, "s8-damaged: agreed, Install is offered");
	test_report("s8-damaged-agreed");
}

/* S3 of a disk of another system (two basic data partitions, room left). */
static void
test_windows_disk(void)
{
	test_start();
	test_probe_disk("gpt", 5, 1);
	test_choose_disk();
	inst_show(&test_app, INST_S3);
	test_frame();
	test_report("s3-windows");
	inst_way_choose(&test_app, 0);
	test_frame();
	test_report("s3-windows-free");
}

/* S4 and S8 of a free space, one partition marked for deletion. */
static void
test_free(void)
{
	struct inst_tuple tuple;
	const char *reason;

	test_start();
	test_probe_disk("gpt", 5, 1);
	test_choose_disk();
	inst_show(&test_app, INST_S3);
	inst_way_choose(&test_app, 0);
	inst_next(&test_app);
	test_frame();
	test_report("s4-free");

	/* Partition 4 (the second basic data) marked for deletion. */
	inst_tuple_of(&test_app.probe.part[3], &tuple);
	test_app.selected = tuple;
	test_app.has_selected = 1;
	inst_part_mark(&test_app, 1);
	test_frame();
	test_report("s4-free-marked");

	test_to_confirm(0);
	test_frame();
	test_report("s8-free-marked");
	reason = inst_next_refusal(&test_app);
	test_expect(reason != NULL, "s8-free: Install waits for the agreement to delete");
	test_app.erase_agreed = 1;
	test_frame();
	reason = inst_next_refusal(&test_app);
	test_expect(reason == NULL, "s8-free: agreed, Install is offered");
}

/*
 * S8 of a free space, then a new list in which the table cannot be read:
 * Install is not offered and the reason says why.  With empty_disk the free
 * space starts at the disk's first MiB, where the list of a damaged disk
 * starts too.
 */
static void
test_free_then_damaged(
	int empty_disk)
{
	const char *reason;
	const char *name;

	test_start();
	if (empty_disk)
		test_probe_disk("gpt", 0, 0);
	else
		test_probe_disk("gpt", 5, 1);
	test_choose_disk();
	inst_show(&test_app, INST_S3);
	inst_way_choose(&test_app, 0);
	inst_next(&test_app);
	test_to_confirm(0);
	test_frame();
	reason = inst_next_refusal(&test_app);
	test_expect(reason == NULL, "s8-free: Install is offered before the table changes");

	test_probe_disk("damaged", 0, 0);
	test_frame();
	reason = inst_next_refusal(&test_app);
	name = "s8-free-turned-damaged";
	if (empty_disk)
		name = "s8-free-empty-turned-damaged";
	test_report(name);
	test_expect(reason != NULL, "the table turned damaged: Install is not offered");
	if (reason != NULL)
		printf("installer-view-host-test: %s %s: reason: %s\n", test_language, name, reason);
}

/* S10 of a disk that another program has open: the words are the catalog's. */
static void
test_busy(void)
{
	static const char *const busy = "another program is using the disk";
	int same;

	test_start();
	test_probe_disk("gpt", 5, 1);
	test_choose_disk();
	(void)snprintf(test_app.fail_step, sizeof(test_app.fail_step), "table");
	(void)snprintf(test_app.fail_text, sizeof(test_app.fail_text), "%s", busy);
	test_app.fail_errno = EBUSY;
	inst_show(&test_app, INST_S10);
	test_frame();
	test_report("s10-busy");
	test_expect_words("s10-busy", busy);
	same = strcmp(test_language, "en");
	if (same != 0) {
		same = strcmp(kl_tr(busy), busy);
		test_expect(same != 0, "s10-busy: the words are translated");
	}
}

/* S7a: the user's fields, the PIN's two entries among them, and the PIN's refusals. */
static void
test_user(void)
{
	const struct inst_logged *control;
	unsigned roots;
	unsigned i;
	int same;

	test_start();
	test_probe_disk("gpt", 5, 1);
	test_choose_disk();
	test_to_confirm(0);
	inst_show(&test_app, INST_S7A);
	test_frame();
	test_report("s7a-user");
	test_expect_label("s7a-user", "PIN");
	test_expect_label("s7a-user", "PIN again");
	control = test_control("pin");
	test_expect(control != NULL, "s7a: the PIN's field is drawn");
	control = test_control("pin-again");
	test_expect(control != NULL, "s7a: the PIN's second field is drawn");
	/* Root is given no password, so no field of it is drawn. */
	roots = 0;
	for (i = 0; i < test_app.drawn_count; i++) {
		same = strncmp(test_app.drawn[i].name, "root", 4U);
		if (same == 0)
			roots++;
	}
	test_expect(roots == 0U, "s7a: no field for root");

	/* Four to six digits, typed twice alike. */
	test_refusal("4829", "4829", NULL, "s7a: a PIN of four digits is taken");
	test_refusal("123456", "123456", NULL, "s7a: a PIN of six digits is taken");
	test_refusal("", "", "The PIN is four to six digits.", "s7a: an empty PIN is refused");
	test_refusal("123", "123", "The PIN is four to six digits.", "s7a: a PIN of three digits is refused");
	test_refusal("12a4", "12a4", "The PIN is four to six digits.", "s7a: a PIN with a letter is refused");
	test_refusal("4829", "4828", "The two PINs differ.", "s7a: two PINs that differ are refused");

	/* The field takes no seventh digit. */
	kl_field_set(&test_app.pin, "1234567");
	test_expect(test_app.pin.length == 6U, "s7a: the PIN's field holds six digits at most");
}

/* Checks what S7a says of the two PINs: english is the reason, or NULL when the answers are taken. */
static void
test_refusal(
	const char *pin,
	const char *pin_again,
	const char *english,
	const char *what)
{
	const char *reason;
	int refused;
	int same;

	kl_field_set(&test_app.pin, pin);
	kl_field_set(&test_app.pin_again, pin_again);
	reason = NULL;
	refused = inst_user_refusal(&test_app, &reason);
	if (english == NULL) {
		test_expect(refused == 0, what);
		return;
	}
	same = 1;
	if (reason != NULL)
		same = strcmp(reason, kl_tr(english));
	test_expect(refused != 0 && same == 0, what);
}

/* The window and the installer as the program sets them up, then the first screens' data. */
static void
test_start(void)
{
	static const struct {
		const char *id;
		const char *label;
		const char *unit;
		int fallback;
	} items[] = {
		{"base", "Base System", "base", 2},
		{"desktop", "Keiland Desktop", "desktop", 1},
		{"firmware", "Firmware", "firmware", 1},
		{"openssh", "OpenSSH", "network-openssh", 1},
		{"openssl", "OpenSSL and CA certificates", "security-openssl", 1},
		{"fonts", "Fonts", "fonts", 1}
	};
	struct inst_item *item;
	struct inst_unit *unit;
	struct kl_text text;
	unsigned i;
	int error;

	/* Keeps the fonts opened by main across the zeroing. */
	text = test_app.text;
	test_release();
	memset(&test_app, 0, sizeof(test_app));
	test_app.text = text;
	test_app.pending_item = -1;
	test_app.ui = kl_ui_create();
	error = kl_scroll_init(&test_app.scroll, KL_SCROLL_Y);
	if (test_app.ui == NULL || error != 0) {
		printf("installer-view-host-test: cannot start\n");
		exit(2);
	}
	test_app.scale = test_scale;
	kl_ui_set_scale(test_app.ui, test_scale);
	test_app.style.text = &test_app.text;
	test_app.style.theme = kl_theme_default();
	test_app.style.canvas = &test_app.canvas;
	test_app.style.glass = 0;
	test_app.logical_width = (uint32_t)test_width;
	test_app.logical_height = (uint32_t)test_height;
	test_app.width = (uint32_t)(test_width * (int)test_scale / 96);
	test_app.height = (uint32_t)(test_height * (int)test_scale / 96);
	inst_flow_start(&test_app);
	(void)snprintf(test_app.os_name, sizeof(test_app.os_name), "zedBSD");

	/* The index's items, each a unit of 500 MiB (4 GiB for the base). */
	for (i = 0; i < sizeof(items) / sizeof(items[0]); i++) {
		unit = &test_app.catalog.unit[i];
		(void)snprintf(unit->name, sizeof(unit->name), "%s", items[i].unit);
		unit->bytes = 500ULL * INST_MIB;
		if (i == 0U)
			unit->bytes = 4ULL * INST_GIB;
		unit->entries = 1000U;
		item = &test_app.catalog.item[i];
		(void)snprintf(item->id, sizeof(item->id), "%s", items[i].id);
		(void)snprintf(item->label, sizeof(item->label), "%s", items[i].label);
		item->parent = -1;
		item->fallback = items[i].fallback;
		item->chosen = 1;
		item->unit[0] = i;
		item->unit_count = 1U;
	}
	test_app.catalog.unit_count = i;
	test_app.catalog.item_count = i;
	test_app.catalog.read = 1;
	inst_catalog_choose(&test_app.catalog);
	test_app.license_agreed = 1;
	(void)snprintf(test_app.packages, sizeof(test_app.packages), "chromium");
	test_app.packages_chosen = 1;
}

/* Frees what the last installer under test holds (not the fonts). */
static void
test_release(void)
{
	if (test_app.ui == NULL)
		return;
	kl_ui_destroy(test_app.ui);
	test_app.ui = NULL;
	kl_scroll_release(&test_app.scroll);
	if (test_app.canvas_made)
		kl_canvas_release(&test_app.canvas);
	test_app.canvas_made = 0;
}

/*
 * A new list of one disk of 1 TiB: the Windows shape (ESP, reserved, two
 * basic data partitions around a free space, a recovery partition at the
 * end) or no partition, with the table as said.
 */
static void
test_probe_disk(
	const char *table,
	int entries,
	int windows)
{
	static const char *const part_type[] = {
		"c12a7328-f81f-11d2-ba4b-00a0c93ec93b",
		"e3c9e316-0b5c-4db8-817d-f92df00215ae",
		"ebd0a0a2-b9e5-4433-87c0-68b6b72699c7",
		"ebd0a0a2-b9e5-4433-87c0-68b6b72699c7",
		"de94bba4-06d1-4d40-a16a-bfd50179d6ac"
	};
	static const struct {
		unsigned long long start_mib;
		unsigned long long mib;
		const char *name;
		const char *label;
		const char *filesystem;
	} parts[] = {
		{1ULL, 100ULL, "EFI system partition", "SYSTEM", "fat32"},
		{101ULL, 16ULL, "Microsoft reserved partition", "-", "-"},
		{117ULL, 307200ULL, "Basic data partition", "Windows", "ntfs"},
		{512117ULL, 460800ULL, "Basic data partition", "Data", "ntfs"},
		{973000ULL, 750ULL, "Windows recovery", "-", "ntfs"}
	};
	unsigned i;

	memset(&test_app.incoming, 0, sizeof(test_app.incoming));
	test_probe_line("firmware\tuefi");
	test_probe_line("memory\t17179869184");
	test_probe_line("disk\tnvme0n1\t%u\tnvme\t512\t2147483648\t0\t0\t%s\t0\t%d\t%064d", TEST_DISK, table, entries,
			0);
	if (windows && entries > 0) {
		for (i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
			test_probe_line("part\t%u\t%u\t%llu\t%llu\t%s\t11111111-2222-4333-8444-%012u\t0\tnvme0n1p%u\t%s\t-\t0\t0\t%s\t%s",
					TEST_DISK, i + 1U, parts[i].start_mib * 2048ULL, parts[i].mib * 2048ULL,
					part_type[i], i + 1U, i + 1U, parts[i].filesystem, parts[i].name, parts[i].label);
		}
	}
	test_probe_line("end");
}

/* Gives one line of the helper's probe to the flow. */
static void
test_probe_line(
	const char *format,
	...)
{
	char line[1024];
	va_list arguments;

	va_start(arguments, format);
	(void)vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	inst_flow_line(&test_app, INST_JOB_PROBE, line);
}

/* The test's disk chosen on S2. */
static void
test_choose_disk(void)
{
	inst_disk_choose(&test_app, TEST_DISK);
}

/* The screens between the choice and S8, the fields filled. */
static void
test_to_confirm(
	int whole)
{
	test_app.whole = whole;
	kl_field_set(&test_app.user, "alice");
	kl_field_set(&test_app.fullname, "Alice");
	kl_field_set(&test_app.password, "alice123");
	kl_field_set(&test_app.password_again, "alice123");
	kl_field_set(&test_app.pin, "4829");
	kl_field_set(&test_app.pin_again, "4829");
	kl_field_set(&test_app.hostname, "zedbsd");
	inst_show(&test_app, INST_S8);
}

/* Draws one frame as main.c does. */
static void
test_frame(void)
{
	int error;

	if ((long)test_app.width * (long)test_app.height > TEST_PIXELS_MAX) {
		printf("installer-view-host-test: picture too large\n");
		exit(2);
	}
	if (test_app.canvas_made)
		kl_canvas_release(&test_app.canvas);
	error = kl_canvas_init(&test_app.canvas, test_pixels, (size_t)test_app.width, (int)test_app.width,
			       (int)test_app.height);
	if (error != 0)
		exit(2);
	test_app.canvas_made = 1;
	kl_canvas_set_scale(&test_app.canvas, test_scale);
	memset(test_pixels, 0, (size_t)test_app.width * (size_t)test_app.height * sizeof(test_pixels[0]));

	/* Twice, so the content's height of the first frame sizes the scroll of the second. */
	test_text_used = 0;
	test_cut = 0;
	test_app.drawn_count = 0;
	test_now += 20000U;
	kl_ui_begin(test_app.ui, test_now);
	inst_draw(&test_app, test_now);
	(void)kl_ui_end(test_app.ui, test_now);
	test_text_used = 0;
	test_labels_used = 0;
	test_labels[test_labels_used++] = '\n';
	test_cut = 0;
	test_app.drawn_count = 0;
	test_now += 20000U;
	kl_ui_begin(test_app.ui, test_now);
	inst_draw(&test_app, test_now);
	(void)kl_ui_end(test_app.ui, test_now);
	test_text_drawn[test_text_used] = '\0';
	test_labels[test_labels_used] = '\0';
}

/* Writes the picture, and says what stands where. */
static void
test_report(
	const char *name)
{
	const struct inst_logged *control;
	char file[256];
	int bottom;
	int scroll;

	(void)snprintf(file, sizeof(file), "%s-%s-%dx%d-%u", test_language, name, test_width, test_height, test_scale);
	test_write(file);
	scroll = test_app.content_height - test_app.content.height;
	printf("installer-view-host-test: %s: content %d of %d%s, rows cut %d", file, test_app.content_height,
	       test_app.content.height, scroll > 0 ? " (scrolls)" : "", test_cut);
	control = test_control("erase-agree");
	if (control != NULL) {
		bottom = control->rect.y + control->rect.height;
		printf(", agree switch at y %d..%d, %s", control->rect.y, bottom,
		       bottom <= test_app.content.y + test_app.content.height ? "in sight" : "below the pane");
	}
	control = test_control("next");
	if (control != NULL)
		printf(", next %s y %d..%d of %d", control->enabled ? "on" : "off", control->rect.y,
		       control->rect.y + control->rect.height, test_height);
	printf("\n");

	/* Rows cut at the usual size are a failure, and on S3 at any size; elsewhere at the small size they are only reported. */
	if (test_cut != 0 && (test_width >= TEST_WIDTH || strncmp(name, "s3-", 3U) == 0)) {
		printf("installer-view-host-test: FAIL %s: a row's title or detail is cut\n", file);
		test_failures++;
	}
}

/* The translated words are all drawn (the spaces and line breaks left out). */
static void
test_expect_words(
	const char *name,
	const char *english)
{
	const char *words;
	char squeezed[1024];
	size_t used;
	size_t i;

	words = kl_tr(english);
	used = 0;
	for (i = 0; words[i] != '\0' && used + 1U < sizeof(squeezed); i++) {
		if (words[i] == ' ' || words[i] == '\n')
			continue;
		squeezed[used++] = words[i];
	}
	squeezed[used] = '\0';
	if (strstr(test_text_drawn, squeezed) == NULL) {
		printf("installer-view-host-test: FAIL %s %s %dx%d-%u: not drawn whole: %s\n", test_language, name,
		       test_width, test_height, test_scale, words);
		test_failures++;
	}
}

/* Expects a text drawn to fit as a row's label, whole and alone. */
static void
test_expect_label(
	const char *name,
	const char *english)
{
	const char *words;
	char line[256];
	size_t used;
	size_t i;

	words = kl_tr(english);
	used = 0;
	line[used++] = '\n';
	for (i = 0; words[i] != '\0' && used + 2U < sizeof(line); i++) {
		if (words[i] == ' ' || words[i] == '\n')
			continue;
		line[used++] = words[i];
	}
	line[used++] = '\n';
	line[used] = '\0';
	if (strstr(test_labels, line) == NULL) {
		printf("installer-view-host-test: FAIL %s %s %dx%d-%u: no label: %s\n", test_language, name,
		       test_width, test_height, test_scale, words);
		test_failures++;
	}
}

/* The control of the last frame by its name. */
static const struct inst_logged *
test_control(
	const char *name)
{
	unsigned i;

	for (i = 0; i < test_app.drawn_count; i++) {
		if (strcmp(test_app.drawn[i].name, name) == 0)
			return &test_app.drawn[i];
	}

	return NULL;
}

/* Watches the texts drawn (the spaces left out). */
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
	size_t i;

	for (i = 0; i < length && test_text_used + 1U < sizeof(test_text_drawn); i++) {
		if (string[i] != ' ' && string[i] != '\n')
			test_text_drawn[test_text_used++] = string[i];
	}

	return __real_kl_text_draw(text, canvas, x, baseline, string, length, pixels, bold, color);
}

/* Watches the rows that cut their text to fit. */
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
	size_t i;

	for (i = 0; string[i] != '\0' && test_labels_used + 2U < sizeof(test_labels); i++) {
		if (string[i] != ' ' && string[i] != '\n')
			test_labels[test_labels_used++] = string[i];
	}
	if (test_labels_used + 1U < sizeof(test_labels))
		test_labels[test_labels_used++] = '\n';

	if (kl_text_width(text, string, strlen(string), pixels, bold) > width) {
		test_cut++;
		printf("installer-view-host-test: note: cut to %d: %s\n", width, string);
	}

	return __real_kl_text_draw_fit(text, canvas, x, baseline, string, pixels, bold, width, color);
}

/* Writes the frame as a PPM file. */
static void
test_write(
	const char *name)
{
	char path[1024];
	FILE *file;
	uint32_t pixel;
	int x;
	int y;

	(void)snprintf(path, sizeof(path), "%s/%s.ppm", test_out, name);
	file = fopen(path, "wb");
	if (file == NULL) {
		test_expect(0, "picture file");
		return;
	}
	fprintf(file, "P6\n%d %d\n255\n", test_app.canvas.width, test_app.canvas.height);
	for (y = 0; y < test_app.canvas.height; y++) {
		for (x = 0; x < test_app.canvas.width; x++) {
			pixel = test_pixels[(size_t)y * test_app.canvas.stride + (size_t)x];
			fputc((int)((pixel >> 16) & 0xffU), file);
			fputc((int)((pixel >> 8) & 0xffU), file);
			fputc((int)(pixel & 0xffU), file);
		}
	}
	fclose(file);
}

/* Counts a failure. */
static void
test_expect(
	int condition,
	const char *what)
{
	if (condition)
		return;
	printf("installer-view-host-test: FAIL %s %dx%d-%u: %s\n", test_language, test_width, test_height, test_scale,
	       what);
	test_failures++;
}

/* The program's log and its controls, as main.c keeps them. */
void
inst_log(
	const char *format,
	...)
{
	(void)format;
}

void
inst_control(
	struct inst_app *app,
	const char *name,
	const struct kl_rect *rect,
	int enabled)
{
	struct inst_logged *control;

	if (app->drawn_count >= INST_LOGGED_MAX)
		return;
	control = &app->drawn[app->drawn_count];
	memset(control, 0, sizeof(*control));
	(void)snprintf(control->name, sizeof(control->name), "%s", name);
	control->rect = *rect;
	control->enabled = enabled;
	app->drawn_count++;
}

void
inst_redraw(
	struct inst_app *app)
{
	app->dirty = 1;
}

/* The helper's processes: none run here. */
int
inst_helper_probe(
	struct inst_app *app)
{
	(void)app;
	return 0;
}

int
inst_helper_releases(
	struct inst_app *app)
{
	(void)app;
	return 0;
}

int
inst_helper_download(
	struct inst_app *app,
	const char *tag)
{
	(void)app;
	(void)tag;
	return 0;
}

void
inst_helper_stop(
	struct inst_app *app)
{
	(void)app;
}

int
inst_helper_request(
	struct inst_app *app,
	uint32_t disk,
	enum inst_job job,
	const char *request)
{
	(void)app;
	(void)disk;
	(void)job;
	(void)request;
	return 0;
}

void
inst_helper_end_session(
	struct inst_app *app)
{
	(void)app;
}

int
inst_helper_busy(
	const struct inst_app *app)
{
	(void)app;
	return 0;
}

void
inst_packages_read(
	struct inst_app *app)
{
	(void)app;
}

/* The clock the flow times with: the test's frames. */
uint64_t
kl_clock_us(void)
{
	return test_now;
}

/* The desktop's appearance: the light one. */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;
	return KL_APPEARANCE_LIGHT;
}

/* The desktop's power actions are not taken here. */
struct kl_system *
kl_app_system(
	struct kl_app *app)
{
	(void)app;
	return NULL;
}

int
kl_system_power_action(
	struct kl_system *system,
	unsigned action,
	uint32_t *request)
{
	(void)system;
	(void)action;
	(void)request;
	return ENOTSUP;
}
