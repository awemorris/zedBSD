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
 * space on it, and of the user's, the PIN's and the password's pages, in
 * English and Japanese, at the window's usual size.  The pages of a
 * computer with a security chip (the Secure PIN, the password that may be
 * left out, the recovery code) are drawn in every language: the chip's node
 * is a file of the test (INST_SECURITY_NODE), and passkey's answers are
 * given to the flow as its lines.  The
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
#include <keiland/keiland_ui.h>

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

/* The room of the log kept, to look for secrets in it. */
#define TEST_LOG_ROOM		65536

/* The line passkey answers make-line with, and the PIN typed for it. */
#define TEST_LINE	"alice:1000:tpm:1:o:cGFyZW50:cHVibGlj:cHJpdmF0ZQ:20000101"
#define TEST_PIN	"4829"

void keiui_theme_set(unsigned appearance, unsigned accent);

int __real_passkey_recovery_make(char *code);
int __wrap_passkey_recovery_make(char *code);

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

/* What the installer logged, the requests it sent and the passkey requests it made, with the error to give one. */
static char test_log[TEST_LOG_ROOM];
static size_t test_log_used;
static char test_install_request[INST_REQUEST_MAX];
static char test_passkey_request[256];
static unsigned test_passkey_count;
static int test_passkey_error;

/* The error the next recovery codes fail with (0 for the real ones). */
static int test_recovery_error;

static void test_node(int present);
static void test_secure(void);
static void test_secure_page(void);
static void test_secure_choice(void);
static void test_secure_code(void);
static void test_secure_code_failed(void);
static void test_secure_password(void);
static void test_secure_failure(const char *answer, const char *reason);
static void test_secure_refusals(void);
static void test_secure_plain(void);
static void test_secure_start(void);
static void test_secure_make(void);
static void test_answer(const char *line);
static void test_layout(const char *name);
static void test_expect_shown(const char *name, const char *english);
static int test_shown(const char *text);
static int test_zero(const void *memory, size_t size);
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
static void test_pin(void);
static void test_pin_typing(void);
static void test_pin_keys(void);
static void test_pin_back(void);
static void test_password(void);
static void test_bad_pin(const char *pin);
static void test_type_pin(const char *pin);
static void test_press(const char *name);
static void test_scroll_to(const char *name);
static void test_key(uint32_t code);

/*
 * Runs the pictures in each language and size.
 */
int
main(
	int argc,
	char **argv)
{
	static const char *const languages[] = {"en", "ja", "de", "es", "fr", "zh"};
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
			test_node(0);

			/* The pages that exist without a security chip, in English and Japanese. */
			if (language < 2U) {
				test_damaged_whole();
				test_windows_disk();
				test_free();
				test_free_then_damaged(0);
				test_free_then_damaged(1);
				test_busy();
				test_pin();
			}

			/* The pages of a computer with a security chip, in every language. */
			test_secure();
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

/*
 * S7a without secrets, S7b the PIN on its own page with its keys, S7c the
 * password on its own, and what S8 says of them.
 */
static void
test_pin(void)
{
	const struct inst_logged *control;
	unsigned roots;
	unsigned i;
	int same;

	test_start();
	test_probe_disk("gpt", 5, 1);
	test_choose_disk();
	test_to_confirm(1);
	inst_show(&test_app, INST_S7A);
	test_frame();
	test_report("s7a-user");
	control = test_control("user");
	test_expect(control != NULL, "s7a: the user name's field is drawn");
	control = test_control("hostname");
	test_expect(control != NULL, "s7a: the computer's name's field is drawn");
	control = test_control("pin");
	test_expect(control == NULL, "s7a: no PIN's field");
	control = test_control("password");
	test_expect(control == NULL, "s7a: no password's field");

	/* Root is given no password, so no field of it is drawn. */
	roots = 0;
	for (i = 0; i < test_app.drawn_count; i++) {
		same = strncmp(test_app.drawn[i].name, "root", 4U);
		if (same == 0)
			roots++;
	}
	test_expect(roots == 0U, "s7a: no field for root");

	/* Next goes to the PIN, which opens empty. */
	inst_next(&test_app);
	test_expect(test_app.screen == INST_S7B, "s7a: Next goes to the PIN");
	test_pin_typing();
	test_pin_keys();
	test_pin_back();
	test_password();
}

/* S7b's two typings: a shape refused, a difference that starts over, a match that goes on. */
static void
test_pin_typing(void)
{
	static const char *const keys[] = {
		"pin-1", "pin-2", "pin-3", "pin-4", "pin-5", "pin-6", "pin-7", "pin-8", "pin-9", "pin-0", "pin-ok", "pin-erase", "pin-go"
	};
	const struct inst_logged *control;
	const char *reason;
	struct kl_rect caret;
	unsigned i;
	int wanted;

	test_frame();
	test_report("s7b-pin");
	test_expect(test_app.pin.length == 0U && test_app.pin_second == 0, "s7b: opens empty at the first typing");
	test_expect(test_app.content_height <= test_app.content.height, "s7b: the whole page is seen without scrolling");
	test_expect(test_app.pin.plain == 1 && test_app.pin.secret == 1, "s7b: the PIN's field is plain and secret");
	test_expect(test_app.pin_again.plain == 1 && test_app.pin_again.secret == 1, "s7b: the second field too");
	wanted = kl_ui_text_wanted(test_app.ui, &caret);
	test_expect(wanted == 0, "s7b: no input method for the PIN");
	wanted = kl_ui_text_secret(test_app.ui, &caret);
	test_expect(wanted == 0, "s7b: no keyboard on the screen for the PIN");
	control = test_control("pin");
	test_expect(control != NULL, "s7b: the field is drawn");
	for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		control = test_control(keys[i]);
		test_expect(control != NULL, "s7b: each key is drawn");
	}

	/* Next is always faded, with no reason. */
	control = test_control("next");
	test_expect(control != NULL && !control->enabled, "s7b: Next is faded");
	reason = inst_next_refusal(&test_app);
	test_expect(reason != NULL && reason[0] == '\0', "s7b: Next has no reason");

	/* Shapes that are refused: the field is empty again and the page says why. */
	test_bad_pin("");
	test_bad_pin("123");
	test_bad_pin("12a4");

	/* A first typing that holds: the second one, empty. */
	test_type_pin("4829");
	test_expect(test_app.screen == INST_S7B && test_app.pin_second == 1, "s7b: the second typing follows");
	test_expect(test_app.pin_again.length == 0U, "s7b: the second typing starts empty");
	test_frame();
	test_report("s7b-pin-again");
	test_expect_label("s7b-pin-again", "Type it once more.");
	test_expect_words("s7b-pin-again", "The same digits again");

	/* A second typing that differs: back to the first, both empty. */
	test_type_pin("4828");
	test_expect(test_app.screen == INST_S7B && test_app.pin_second == 0, "s7b: a difference goes back to the first typing");
	test_expect(test_app.pin.length == 0U && test_app.pin_again.length == 0U, "s7b: both are empty after a difference");
	test_frame();
	test_report("s7b-pin-differ");
	test_expect_label("s7b-pin-differ", "The two do not match. Choose again.");
}

/* S7b typed with the keys on the screen, with real presses, and with the computer's keyboard. */
static void
test_pin_keys(void)
{
	int same;

	/* Digits press into the field; a seventh is not taken. */
	inst_show(&test_app, INST_S7A);
	inst_next(&test_app);
	test_frame();
	test_press("pin-4");
	test_press("pin-8");
	test_press("pin-2");
	test_press("pin-9");
	same = strcmp(test_app.pin.text, "4829");
	test_expect(same == 0, "s7b: the keys type the digits");

	/* The field keeps the keyboard after a key on the screen. */
	test_key(2U);
	same = strcmp(test_app.pin.text, "48291");
	test_expect(same == 0, "s7b: the computer's keyboard types after a key on the screen");
	test_press("pin-2");
	test_press("pin-3");
	test_press("pin-4");
	test_expect(test_app.pin.length == 6U, "s7b: no seventh digit");
	test_press("pin-erase");
	test_press("pin-erase");
	same = strcmp(test_app.pin.text, "4829");
	test_expect(same == 0, "s7b: erase takes the last digit");

	/* OK ends the first typing; the arrow ends the second. */
	test_press("pin-ok");
	test_expect(test_app.pin_second == 1, "s7b: OK ends a typing");
	test_press("pin-4");
	test_press("pin-8");
	test_press("pin-2");
	test_press("pin-9");
	test_press("pin-go");
	test_expect(test_app.screen == INST_S7C, "s7b: the arrow ends the second typing");

	/* Enter in the field ends a typing too. */
	inst_show(&test_app, INST_S7A);
	inst_next(&test_app);
	test_frame();
	test_key(5U);
	test_key(9U);
	test_key(3U);
	test_key(10U);
	same = strcmp(test_app.pin.text, "4829");
	test_expect(same == 0, "s7b: the computer's keyboard types from the start");
	test_key(KL_KEY_ENTER);
	test_expect(test_app.pin_second == 1, "s7b: Enter ends a typing");
}

/* Back from each step of S7b and S7c, and the PIN typed again. */
static void
test_pin_back(void)
{
	/* From the second typing to the first, then to S7a. */
	inst_show(&test_app, INST_S7A);
	inst_next(&test_app);
	test_type_pin("4829");
	inst_back(&test_app);
	test_expect(test_app.screen == INST_S7B && test_app.pin_second == 0, "s7b: Back from the second typing");
	test_expect(test_app.pin.length == 0U, "s7b: the first typing is empty again");
	inst_back(&test_app);
	test_expect(test_app.screen == INST_S7A, "s7b: Back from the first typing");

	/* From S7c to the first typing, which starts empty. */
	inst_next(&test_app);
	test_type_pin("4829");
	test_type_pin("4829");
	test_expect(test_app.screen == INST_S7C, "s7b: a match goes to the password");
	inst_back(&test_app);
	test_expect(test_app.screen == INST_S7B && test_app.pin_second == 0, "s7c: Back goes to the PIN");
	test_expect(test_app.pin.length == 0U && test_app.pin_again.length == 0U, "s7c: the PIN is typed again");
	test_type_pin("4829");
	test_type_pin("4829");
}

/* S7c, S8's words of the sign-in and root, and the secrets forgotten once sent. */
static void
test_password(void)
{
	const struct inst_logged *control;
	const char *reason;
	int same;

	kl_field_set(&test_app.password, "");
	kl_field_set(&test_app.password_again, "");
	test_frame();
	test_report("s7c-password");
	control = test_control("password");
	test_expect(control != NULL, "s7c: the password's field is drawn");
	control = test_control("password-again");
	test_expect(control != NULL, "s7c: the second field is drawn");
	control = test_control("next");
	test_expect(control != NULL && !control->enabled, "s7c: Next waits for the password");
	reason = inst_next_refusal(&test_app);
	same = 1;
	if (reason != NULL)
		same = strcmp(reason, kl_tr("Type a password for the user."));
	test_expect(same == 0, "s7c: an empty password is refused");
	kl_field_set(&test_app.password, "alice123");
	kl_field_set(&test_app.password_again, "alice124");
	reason = inst_next_refusal(&test_app);
	same = 1;
	if (reason != NULL)
		same = strcmp(reason, kl_tr("The user's two passwords differ."));
	test_expect(same == 0, "s7c: two passwords that differ are refused");
	kl_field_set(&test_app.password_again, "alice123");
	inst_next(&test_app);
	test_expect(test_app.screen == INST_S8, "s7c: Next goes to Confirm");
	test_frame();
	test_report("s8-signin");
	test_expect_label("s8-signin", "Sign-in");
	test_expect_words("s8-signin", "PIN and a password");
	test_expect_label("s8-signin", "Root");
	test_expect_words("s8-signin", "Locked. Use sudo.");

	/* A system without sudo gives root the user's password. */
	test_app.catalog.sudo_unit[0] = '\0';
	test_frame();
	test_expect_words("s8-signin", "The user's password");
	(void)snprintf(test_app.catalog.sudo_unit, sizeof(test_app.catalog.sudo_unit), "%s", test_app.catalog.unit[0].name);

	/* Back keeps what was typed. */
	inst_back(&test_app);
	test_expect(test_app.screen == INST_S7C, "s8: Back goes to the password");
	same = strcmp(test_app.password.text, "alice123");
	test_expect(same == 0, "s8: the password stays typed");

	/* The request sent forgets the PIN and the password; a new attempt types the PIN again. */
	inst_next(&test_app);
	test_app.erase_agreed = 1;
	inst_next(&test_app);
	inst_dialog_answer(&test_app, 0);
	test_expect(test_app.screen == INST_S9, "s8: the installation starts");
	test_expect(test_app.pin.length == 0U && test_app.password.length == 0U, "s9: the secrets are gone");
	test_expect(test_app.pin.plain == 1 && test_app.pin.secret == 1, "s9: the PIN's field stays plain and secret");
	inst_start_over(&test_app);
	inst_show(&test_app, INST_S7A);
	inst_next(&test_app);
	test_expect(test_app.screen == INST_S7B && test_app.pin_second == 0, "start over: the PIN from the first typing");
	test_expect(test_app.pin.length == 0U && test_app.pin.plain == 1, "start over: the PIN's field is empty and plain");
}

/* Puts the security chip's node there, or takes it away (a rename: nothing is removed). */
static void
test_node(
	int present)
{
	static const char node[] = INST_SECURITY_NODE;
	char away[1024];
	FILE *file;

	(void)snprintf(away, sizeof(away), "%s.away", node);
	if (!present) {
		(void)rename(node, away);
		return;
	}
	file = fopen(node, "w");
	if (file == NULL) {
		test_expect(0, "the node's file");
		return;
	}
	fclose(file);
}

/* The pages of a computer with a security chip, then nothing secret in the log. */
static void
test_secure(void)
{
	test_node(1);
	test_log_used = 0;
	test_log[0] = '\0';
	test_secure_page();
	test_secure_choice();
	test_secure_code();
	test_secure_code_failed();
	test_secure_password();
	test_secure_refusals();
	test_secure_plain();

	/* Neither the PIN, the line nor a code was logged (test_secure_code looks for the codes). */
	test_expect(strstr(test_log, TEST_PIN) == NULL, "log: no PIN");
	test_expect(strstr(test_log, "tpm:") == NULL, "log: no line");
	test_node(0);
}

/* S7a's Next on a computer with a chip, the two typings, passkey asked, its page dimmed while it works. */
static void
test_secure_page(void)
{
	const struct inst_logged *control;
	unsigned made;

	test_secure_start();
	test_expect(test_app.screen == INST_S7B && test_app.secure == 1, "secure: S7b is the Secure PIN's");
	test_expect(test_app.no_password == 1, "secure: the start is without a password");
	test_frame();
	test_report("s7b-secure");
	test_layout("s7b-secure");
	test_expect_label("s7b-secure", "Choose a Secure PIN");
	test_expect_shown("s7b-secure", "Four to six digits to sign in with. This computer's security chip protects them.");
	test_expect_shown("s7b-secure", "Use a PIN Instead");
	control = test_control("pin-plain");
	test_expect(control != NULL && control->enabled, "secure: Use a PIN Instead is offered");
	if (test_width >= TEST_WIDTH)
		test_expect(test_app.content_height <= test_app.content.height, "secure: the page is seen whole at the usual size");

	/* The second typing that matches asks passkey for the line; nothing more is sent. */
	made = test_passkey_count;
	test_secure_make();
	test_expect(test_passkey_count == made + 1U, "secure: passkey is asked once");
	test_expect(strcmp(test_passkey_request, "make-line\nalice\n1000\n" TEST_PIN "\n") == 0, "secure: the request of make-line");
	test_expect(test_app.screen == INST_S7B && test_app.pin_note == INST_PIN_MAKING, "secure: S7b waits");
	test_expect(test_app.pin.length == 0U && test_app.pin_again.length == 0U, "secure: the digits are gone");
	test_frame();
	test_report("s7b-secure-making");
	test_layout("s7b-secure-making");
	test_expect_shown("s7b-secure-making", "Setting up the security chip. This can take a few seconds...");
	control = test_control("pin-1");
	test_expect(control != NULL && !control->enabled, "making: the keys are faded");
	control = test_control("pin-go");
	test_expect(control != NULL && !control->enabled, "making: the arrow is faded");
	control = test_control("pin");
	test_expect(control != NULL && !control->enabled, "making: the field is faded");
	control = test_control("back");
	test_expect(control != NULL && !control->enabled, "making: Back is faded");
	control = test_control("pin-plain");
	test_expect(control != NULL && !control->enabled, "making: Use a PIN Instead is faded");

	/* Back, a press of a key and a typing's end do nothing while passkey works. */
	inst_back(&test_app);
	test_expect(test_app.screen == INST_S7B && test_app.pin_note == INST_PIN_MAKING, "making: Back does nothing");
	test_press("pin-1");
	test_expect(test_app.pin.length == 0U && test_app.pin_again.length == 0U, "making: a key types nothing");
	inst_pin_submit(&test_app);
	test_expect(test_passkey_count == made + 1U, "making: no second request");

	/* The line comes: the password's page, the line kept for the installation. */
	test_answer("ok line=" TEST_LINE);
	test_expect(test_app.screen == INST_S7C, "secure: the line made goes to the password");
	test_expect(strcmp(test_app.secure_pin, TEST_LINE) == 0, "secure: the line is kept");
}

/* S7c's two choices, the fields only for the second. */
static void
test_secure_choice(void)
{
	const struct inst_logged *control;
	const char *reason;

	test_secure_start();
	test_secure_make();
	test_answer("ok line=" TEST_LINE);
	test_frame();
	test_report("s7c-secure");
	test_layout("s7c-secure");
	test_expect_shown("s7c-secure", "With the Secure PIN, a password is not required.");
	test_expect_shown("s7c-secure", "Go without a password");
	test_expect_shown("s7c-secure", "A recovery code comes next. SSH and the text screen take no password.");
	test_expect_shown("s7c-secure", "Choose a password");
	test_expect_shown("s7c-secure", "It also works for SSH and the text screen.");
	control = test_control("password");
	test_expect(control == NULL, "s7c: no field without a password");
	reason = inst_next_refusal(&test_app);
	test_expect(reason == NULL, "s7c: without a password, Next is offered");

	/* The second choice brings the two fields, which must hold a password. */
	test_press("password-choose");
	test_expect(test_app.no_password == 0, "s7c: the password is chosen");
	test_report("s7c-secure-password");
	test_layout("s7c-secure-password");
	control = test_control("password");
	test_expect(control != NULL, "s7c: the field is drawn");
	control = test_control("password-again");
	test_expect(control != NULL, "s7c: the second field is drawn");
	reason = inst_next_refusal(&test_app);
	test_expect(reason != NULL, "s7c: a password must be typed");

	/* And back to the first. */
	test_press("password-none");
	test_expect(test_app.no_password == 1, "s7c: no password again");
	control = test_control("password");
	test_expect(control == NULL, "s7c: the field is gone");
}

/* S7d's code, kept while the pages are walked, new with a new PIN, sent in the request and forgotten. */
static void
test_secure_code(void)
{
	char code[PASSKEY_RECOVERY_SIZE];
	char expected[128];
	char shown[64];
	const struct inst_logged *control;
	unsigned i;

	test_secure_start();
	test_secure_make();
	test_answer("ok line=" TEST_LINE);
	inst_next(&test_app);
	test_expect(test_app.screen == INST_S7D, "code: Next without a password shows the code");
	test_expect(strlen(test_app.recovery) == PASSKEY_RECOVERY_LENGTH, "code: a code is made");
	(void)memcpy(code, test_app.recovery, sizeof(code));
	test_frame();
	test_report("s7d-code");
	test_layout("s7d-code");
	test_expect_label("s7d-code", "Your recovery code");
	test_expect_shown("s7d-code", "Write this code down. It is the only way in when the security chip stops working, and it is not shown again.");
	test_expect_shown("s7d-code", "I Wrote It Down");
	test_expect(test_shown(code), "code: the code is drawn whole");
	control = test_control("recovery-code");
	test_expect(control != NULL, "code: the boxes are drawn");

	/* Forward to Confirm and back again: the same code. */
	inst_next(&test_app);
	test_expect(test_app.screen == INST_S8, "code: I Wrote It Down goes to Confirm");
	test_frame();
	test_report("s8-secure");
	test_layout("s8-secure");
	test_expect_shown("s8-secure", "Secure PIN, no password");
	test_expect_shown("s8-secure", "Locked. Use sudo.");
	test_app.catalog.sudo_unit[0] = '\0';
	test_frame();
	test_expect_shown("s8-secure", "Locked.");
	(void)snprintf(test_app.catalog.sudo_unit, sizeof(test_app.catalog.sudo_unit), "%s", test_app.catalog.unit[0].name);
	inst_back(&test_app);
	test_expect(test_app.screen == INST_S7D, "code: Back from Confirm shows the code");
	inst_back(&test_app);
	test_expect(test_app.screen == INST_S7C, "code: Back from the code");
	inst_next(&test_app);
	test_expect(strcmp(test_app.recovery, code) == 0, "code: the same code again");

	/* A new PIN makes a new code. */
	inst_back(&test_app);
	inst_back(&test_app);
	test_expect(test_app.screen == INST_S7B && test_app.secure == 1, "code: Back to the Secure PIN");
	test_expect(test_zero(test_app.recovery, sizeof(test_app.recovery)) && test_zero(test_app.secure_pin, sizeof(test_app.secure_pin)),
		    "code: a new PIN forgets the line and the code");
	test_secure_make();
	test_answer("ok line=" TEST_LINE);
	test_expect(test_app.no_password == 1, "code: still without a password");
	inst_next(&test_app);
	test_expect(strcmp(test_app.recovery, code) != 0, "code: another code");
	(void)memcpy(code, test_app.recovery, sizeof(code));

	/* The request holds the code and the line, and nothing secret stays. */
	inst_next(&test_app);
	test_app.erase_agreed = 1;
	test_install_request[0] = '\0';
	inst_next(&test_app);
	inst_dialog_answer(&test_app, 0);
	test_expect(test_app.screen == INST_S9, "code: the installation starts");
	(void)snprintf(expected, sizeof(expected), " recovery 20:%s secure-pin %u:%s ", code, (unsigned)strlen(TEST_LINE), TEST_LINE);
	test_expect(strstr(test_install_request, expected) != NULL, "code: the request's recovery code and line");
	test_expect(strstr(test_install_request, " password ") == NULL && strstr(test_install_request, " pin ") == NULL,
		    "code: no password and no PIN sent");
	test_expect(test_zero(test_app.recovery, sizeof(test_app.recovery)), "s9: the code is gone");
	test_expect(test_zero(test_app.secure_pin, sizeof(test_app.secure_pin)), "s9: the line is gone");
	test_expect(test_zero(test_app.pin.text, sizeof(test_app.pin.text)) && test_zero(test_app.password.text, sizeof(test_app.password.text)),
		    "s9: the PIN and the password are gone");

	/* The code, grouped or not, was not logged. */
	test_expect(strstr(test_log, code) == NULL, "log: no code");
	for (i = 0; i + 4U <= PASSKEY_RECOVERY_LENGTH; i += 4U) {
		(void)snprintf(shown, sizeof(shown), "%.4s %.4s", code, code + 4);
		test_expect(strstr(test_log, shown) == NULL, "log: no part of the code");
	}
	memset(code, 0, sizeof(code));
}

/* A code that cannot be made: the password's page takes a password instead. */
static void
test_secure_code_failed(void)
{
	const struct inst_logged *control;
	const char *reason;

	test_secure_start();
	test_secure_make();
	test_answer("ok line=" TEST_LINE);
	test_recovery_error = EIO;
	inst_next(&test_app);
	test_recovery_error = 0;
	test_expect(test_app.screen == INST_S7C, "no code: the password's page stays");
	test_expect(test_app.no_password == 0, "no code: a password is wanted");
	test_frame();
	control = test_control("password");
	test_expect(control != NULL, "no code: the field is drawn");
	control = test_control("password-again");
	test_expect(control != NULL, "no code: the second field is drawn");
	reason = inst_next_refusal(&test_app);
	test_expect(reason != NULL, "no code: Next waits for the password");

	/* The password typed, the Secure PIN goes on to Confirm with it. */
	kl_field_set(&test_app.password, "alice123");
	kl_field_set(&test_app.password_again, "alice123");
	inst_next(&test_app);
	test_expect(test_app.screen == INST_S8, "no code: a password goes to Confirm");
	test_expect(test_app.secure == 1, "no code: still a Secure PIN");
	test_expect(test_zero(test_app.recovery, sizeof(test_app.recovery)), "no code: no code is kept");
}

/* A Secure PIN and a password: no code page, the words, the request. */
static void
test_secure_password(void)
{
	char expected[160];

	test_secure_start();
	test_secure_make();
	test_answer("ok line=" TEST_LINE);
	test_app.no_password = 0;
	kl_field_set(&test_app.password, "alice123");
	kl_field_set(&test_app.password_again, "alice123");
	inst_next(&test_app);
	test_expect(test_app.screen == INST_S8, "password: no code page");
	test_expect(test_zero(test_app.recovery, sizeof(test_app.recovery)), "password: no code is made");
	test_frame();
	test_report("s8-secure-password");
	test_expect_shown("s8-secure-password", "Secure PIN and a password");
	inst_back(&test_app);
	test_expect(test_app.screen == INST_S7C, "password: Back from Confirm goes to the password");
	inst_next(&test_app);
	test_app.erase_agreed = 1;
	test_install_request[0] = '\0';
	inst_next(&test_app);
	inst_dialog_answer(&test_app, 0);
	(void)snprintf(expected, sizeof(expected), " password 8:alice123 secure-pin %u:%s ", (unsigned)strlen(TEST_LINE), TEST_LINE);
	test_expect(strstr(test_install_request, expected) != NULL, "password: the request's password and line");
	test_expect(strstr(test_install_request, " recovery ") == NULL && strstr(test_install_request, " pin ") == NULL,
		    "password: no code and no PIN sent");
}

/* A refusal of passkey's (or none at all): the PIN's page with the reason, and the installation of a PIN. */
static void
test_secure_failure(
	const char *answer,
	const char *reason)
{
	const struct inst_logged *control;

	test_secure_start();
	test_secure_make();
	if (answer != NULL)
		test_answer(answer);
	else
		inst_flow_ended(&test_app, INST_JOB_SECURE_PIN, 1);
	test_expect(test_app.screen == INST_S7B && test_app.secure == 0 && test_app.no_password == 0, "failure: the PIN's page");
	test_expect(test_app.pin_note == INST_PIN_CHIP && test_app.pin_second == 0, "failure: the digits are typed again");
	test_expect(test_zero(test_app.secure_pin, sizeof(test_app.secure_pin)), "failure: no line");
	test_frame();
	test_report("s7b-failure");
	test_layout("s7b-failure");
	test_expect_label("s7b-failure", "Choose a PIN");
	test_expect_shown("s7b-failure", reason);
	control = test_control("pin-plain");
	test_expect(control == NULL, "failure: no button for a PIN instead");
	control = test_control("pin-1");
	test_expect(control != NULL && control->enabled, "failure: the keys work");

	/* The reason stays while the digits are typed. */
	test_type_pin(TEST_PIN);
	test_frame();
	test_expect_shown("s7b-failure", reason);
	test_type_pin(TEST_PIN);
	test_expect(test_app.screen == INST_S7C, "failure: the PIN goes on to the password");
	test_frame();
	control = test_control("password-none");
	test_expect(control == NULL, "failure: no choice without a password");
}

/* Each word passkey may refuse with, no answer, a passkey that cannot be started, and an answer that comes too late. */
static void
test_secure_refusals(void)
{
	static const char *const no_answer = "The security chip did not answer. Choose a PIN instead.";
	static const char *const owned = "Another system has locked the security chip, so the Secure PIN cannot be used.";
	static const char *const unfit = "This security chip cannot hold a Secure PIN.";
	static const char *const locked = "The security chip takes no new PIN for now. Choose a PIN instead.";

	test_secure_failure("fail device", no_answer);
	test_secure_failure("fail busy", no_answer);
	test_secure_failure("fail internal", no_answer);
	test_secure_failure(NULL, no_answer);
	test_secure_failure("fail chip-owned", owned);
	test_secure_failure("fail chip-unfit", unfit);
	test_secure_failure("fail chip-none", unfit);
	test_secure_failure("fail bad-request", unfit);
	test_secure_failure("fail chip-locked", locked);

	/* A passkey that cannot be asked is as one that did not answer. */
	test_secure_start();
	test_passkey_error = EBUSY;
	test_secure_make();
	test_passkey_error = 0;
	test_expect(test_app.screen == INST_S7B && test_app.secure == 0 && test_app.pin_note == INST_PIN_CHIP, "busy: the PIN's page");
	test_frame();
	test_expect_shown("s7b-busy", no_answer);

	/* An answer after the page was left (Cancel) is thrown away. */
	test_secure_start();
	test_secure_make();
	inst_cancel_asked(&test_app);
	inst_dialog_answer(&test_app, 0);
	test_expect(test_app.screen == INST_S10, "late: cancelled");
	test_answer("ok line=" TEST_LINE);
	test_expect(test_app.screen == INST_S10, "late: the answer changes nothing");
	test_expect(test_zero(test_app.secure_pin, sizeof(test_app.secure_pin)), "late: no line is kept");
}

/* Use a PIN Instead, the Secure PIN again from the user's page, and the computers that have no Secure PIN. */
static void
test_secure_plain(void)
{
	const struct inst_logged *control;

	test_secure_start();
	test_frame();
	test_type_pin(TEST_PIN);
	test_frame();
	test_scroll_to("pin-plain");
	test_press("pin-plain");
	test_expect(test_app.screen == INST_S7B && test_app.secure == 0 && test_app.no_password == 0, "plain: a PIN's page");
	test_expect(test_app.pin_second == 0 && test_app.pin.length == 0U, "plain: what was typed is gone");
	test_frame();
	test_report("s7b-plain");
	test_expect_label("s7b-plain", "Choose a PIN");
	control = test_control("pin-plain");
	test_expect(control == NULL, "plain: the button is gone");

	/* Back to the user and Next again starts from the Secure PIN. */
	inst_back(&test_app);
	test_expect(test_app.screen == INST_S7A, "plain: Back to the user");
	inst_next(&test_app);
	test_expect(test_app.screen == INST_S7B && test_app.secure == 1 && test_app.no_password == 1, "plain: the Secure PIN again");

	/* A removable disk has none: the pages as they were. */
	test_secure_start();
	(void)snprintf(test_app.probe.disk[0].kind, sizeof(test_app.probe.disk[0].kind), "removable");
	inst_back(&test_app);
	inst_next(&test_app);
	test_expect(test_app.secure == 0 && test_app.no_password == 0, "removable: no Secure PIN");
	test_frame();
	test_expect_label("s7b-removable", "Choose a PIN");
	control = test_control("pin-plain");
	test_expect(control == NULL, "removable: no button");

	/* A computer without a chip has none either. */
	test_node(0);
	test_secure_start();
	test_expect(test_app.secure == 0, "no chip: no Secure PIN");
	test_secure_make();
	test_expect(test_app.screen == INST_S7C, "no chip: the password's page");
	test_node(1);
}

/* A computer's installer at S7b: the fields of S7a filled and Next pressed. */
static void
test_secure_start(void)
{
	test_start();
	test_probe_disk("gpt", 5, 1);
	test_choose_disk();
	test_to_confirm(1);
	kl_field_set(&test_app.password, "");
	kl_field_set(&test_app.password_again, "");
	inst_show(&test_app, INST_S7A);
	inst_next(&test_app);
}

/* The PIN typed twice alike. */
static void
test_secure_make(void)
{
	test_type_pin(TEST_PIN);
	test_type_pin(TEST_PIN);
}

/* passkey's line, and the end of its process. */
static void
test_answer(
	const char *line)
{
	char copy[256];

	(void)snprintf(copy, sizeof(copy), "%s", line);
	inst_flow_line(&test_app, INST_JOB_SECURE_PIN, copy);
	inst_flow_ended(&test_app, INST_JOB_SECURE_PIN, 0);
}

/* The controls of the frame stand inside the pane across, and none over another. */
static void
test_layout(
	const char *name)
{
	const struct inst_logged *first;
	const struct inst_logged *second;
	unsigned i;
	unsigned j;
	int bar;

	for (i = 0; i < test_app.drawn_count; i++) {
		first = &test_app.drawn[i];
		bar = strcmp(first->name, "next") == 0 || strcmp(first->name, "back") == 0 || strcmp(first->name, "cancel") == 0;
		if (!bar && (first->rect.x < test_app.content.x || first->rect.x + first->rect.width > test_app.content.x + test_app.content.width)) {
			printf("installer-view-host-test: FAIL %s %s %dx%d-%u: %s leaves the pane across\n", test_language, name,
			       test_width, test_height, test_scale, first->name);
			test_failures++;
		}
		for (j = i + 1U; j < test_app.drawn_count; j++) {
			second = &test_app.drawn[j];
			bar = strcmp(first->name, "next") == 0 || strcmp(first->name, "back") == 0 || strcmp(first->name, "cancel") == 0;
			if (bar || strcmp(second->name, "next") == 0 || strcmp(second->name, "back") == 0 || strcmp(second->name, "cancel") == 0)
				continue;
			if (first->rect.x < second->rect.x + second->rect.width && second->rect.x < first->rect.x + first->rect.width &&
			    first->rect.y < second->rect.y + second->rect.height && second->rect.y < first->rect.y + first->rect.height) {
				printf("installer-view-host-test: FAIL %s %s %dx%d-%u: %s over %s\n", test_language, name,
				       test_width, test_height, test_scale, first->name, second->name);
				test_failures++;
			}
		}
	}
}

/* The translated words are drawn whole, as a line's text or as a row's label. */
static void
test_expect_shown(
	const char *name,
	const char *english)
{
	const char *words;

	words = kl_tr(english);
	if (!test_shown(words)) {
		printf("installer-view-host-test: FAIL %s %s %dx%d-%u: not drawn whole: %s\n", test_language, name,
		       test_width, test_height, test_scale, words);
		test_failures++;
	}
}

/* Reports whether a text (its spaces and line breaks left out) was drawn in the last frame. */
static int
test_shown(
	const char *text)
{
	char squeezed[1024];
	size_t used;
	size_t i;

	used = 0;
	for (i = 0; text[i] != '\0' && used + 1U < sizeof(squeezed); i++) {
		if (text[i] == ' ' || text[i] == '\n')
			continue;
		squeezed[used++] = text[i];
	}
	squeezed[used] = '\0';
	if (strstr(test_text_drawn, squeezed) != NULL)
		return 1;
	if (strstr(test_labels, squeezed) != NULL)
		return 1;

	return 0;
}

/* Reports whether every byte of a memory is zero. */
static int
test_zero(
	const void *memory,
	size_t size)
{
	const unsigned char *bytes;
	size_t i;

	bytes = memory;
	for (i = 0; i < size; i++) {
		if (bytes[i] != 0U)
			return 0;
	}

	return 1;
}

/* A first typing of a shape S7b refuses. */
static void
test_bad_pin(
	const char *pin)
{
	kl_field_set(&test_app.pin, pin);
	inst_pin_submit(&test_app);
	test_expect(test_app.screen == INST_S7B && test_app.pin_second == 0, "s7b: a bad shape stays on the first typing");
	test_expect(test_app.pin.length == 0U, "s7b: a bad shape empties the field");
	test_frame();
	test_report("s7b-pin-shape");
	test_expect_label("s7b-pin-shape", "Use four to six digits.");
}

/* Puts digits in the field of the typing S7b is on, and ends it. */
static void
test_type_pin(
	const char *pin)
{
	struct kl_field *field;

	field = &test_app.pin;
	if (test_app.pin_second)
		field = &test_app.pin_again;
	kl_field_set(field, pin);
	inst_pin_submit(&test_app);
}

/* Presses the middle of a control of the last frame with the pointer, and draws the frames that carry it out. */
static void
test_press(
	const char *name)
{
	const struct inst_logged *control;
	double x;
	double y;

	control = test_control(name);
	if (control == NULL) {
		test_expect(0, name);
		return;
	}
	x = (double)(control->rect.x + control->rect.width / 2);
	y = (double)(control->rect.y + control->rect.height / 2);
	(void)kl_ui_pointer_motion(test_app.ui, x, y);
	test_frame();
	(void)kl_ui_pointer_button(test_app.ui, 1, test_now);
	test_frame();
	(void)kl_ui_pointer_button(test_app.ui, 0, test_now);
	test_frame();
}

/* Scrolls the pane until a control of it is seen, as a person would before pressing it. */
static void
test_scroll_to(
	const char *name)
{
	const struct inst_logged *control;
	int below;

	control = test_control(name);
	if (control == NULL) {
		test_expect(0, name);
		return;
	}
	below = control->rect.y + control->rect.height - (test_app.content.y + test_app.content.height);
	if (below <= 0)
		return;
	kl_scroll_move_to(&test_app.scroll, 0.0, test_app.scroll.y + (double)below, 0, test_now);
	test_frame();
}

/* A key of the computer's keyboard, and the frames that carry it out. */
static void
test_key(
	uint32_t code)
{
	(void)kl_ui_key(test_app.ui, code, 1, 0U);
	test_frame();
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
	(void)snprintf(test_app.catalog.sudo_unit, sizeof(test_app.catalog.sudo_unit), "%s", items[0].unit);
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

	/* The panel reaches the window's edges: the pane stands 28 from the sides, and 70 over the foot. */
	test_expect(test_app.content.x == 28 && test_app.content.width == test_width - 56, "the pane's sides");
	test_expect(test_app.content.y + test_app.content.height == test_height - 70, "the pane's foot");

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

/* Makes a recovery code, or fails when the test asks for it. */
int
__wrap_passkey_recovery_make(
	char *code)
{
	if (test_recovery_error != 0) {
		code[0] = '\0';
		return test_recovery_error;
	}

	return __real_passkey_recovery_make(code);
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
	va_list arguments;
	int written;

	if (test_log_used + 1U >= sizeof(test_log))
		return;
	va_start(arguments, format);
	written = vsnprintf(test_log + test_log_used, sizeof(test_log) - test_log_used, format, arguments);
	va_end(arguments);
	if (written > 0)
		test_log_used += (size_t)written;
	if (test_log_used + 1U < sizeof(test_log)) {
		test_log[test_log_used++] = '\n';
		test_log[test_log_used] = '\0';
	} else {
		test_log_used = sizeof(test_log) - 1U;
	}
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
	if (job == INST_JOB_INSTALL)
		(void)snprintf(test_install_request, sizeof(test_install_request), "%s", request);
	return 0;
}

int
inst_helper_passkey(
	struct inst_app *app,
	const char *request)
{
	(void)app;
	if (test_passkey_error != 0)
		return test_passkey_error;
	test_passkey_count++;
	(void)snprintf(test_passkey_request, sizeof(test_passkey_request), "%s", request);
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
