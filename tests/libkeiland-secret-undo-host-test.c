/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that a secret field of libkeiland (a password) has no
 * history: what is typed, erased and pasted in it is recorded nowhere, and
 * undo and redo do nothing, while a field that is not secret records each
 * change.  The real field.c is included, so that its input functions can be
 * called; the history and the clipboard are stubs.  Built and run by
 * libkeiland-secret-undo-host-test.sh.
 */

#include <stdio.h>
#include <string.h>

#include "userland/desktop/libkeiland/ui/field.c"

/* The widget the field is, in the test. */
#define TEST_WIDGET	7U

/* How many changes went in the history, how many were asked back, and how many checks failed. */
static unsigned test_records;
static unsigned test_undos;
static unsigned test_failures;

/* The command the next key is. */
static unsigned test_command;

static void test_check(int ok, const char *what);
static void test_field(int secret);

int
main(void)
{
	test_field(0);
	test_field(1);

	/* Succeeded or failed, as the last line. */
	if (test_failures != 0U) {
		printf("FAIL (%u checks)\n", test_failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* The command of a key: the one the test set. */
unsigned
keiui_edit_command(
	uint32_t code,
	unsigned modifiers)
{
	(void)code;
	(void)modifiers;
	return test_command;
}

/* The history, which only counts. */
void
keiui_edit_record(
	struct kl_ui *ui,
	uint32_t id,
	const char *before,
	size_t before_length,
	size_t caret_before,
	size_t anchor_before,
	const char *after,
	size_t after_length)
{
	(void)ui;
	(void)id;
	(void)before;
	(void)before_length;
	(void)caret_before;
	(void)anchor_before;
	(void)after;
	(void)after_length;
	test_records++;
}

/* A change taken back, which only counts. */
int
keiui_edit_undo(
	struct kl_ui *ui,
	uint32_t id,
	int redo,
	char *text,
	size_t *length,
	size_t capacity,
	size_t *caret,
	size_t *anchor)
{
	(void)ui;
	(void)id;
	(void)redo;
	(void)text;
	(void)length;
	(void)capacity;
	(void)caret;
	(void)anchor;
	test_undos++;
	return 1;
}

/* The clipboard's text. */
size_t
keiui_edit_paste(
	struct kl_ui *ui,
	char *text,
	size_t size)
{
	(void)ui;
	(void)size;
	strcpy(text, "xyz");
	return 3U;
}

/* A copy to the clipboard, which the test does not make. */
void
keiui_edit_copy(
	struct kl_ui *ui,
	const char *text,
	size_t length)
{
	(void)ui;
	(void)text;
	(void)length;
}

/* A word's end, which the test does not ask for. */
size_t
keiui_edit_word(
	const char *text,
	size_t length,
	size_t at,
	int forward)
{
	(void)text;
	(void)length;
	(void)forward;
	return at;
}

/* Counts a check that failed, and says which. */
static void
test_check(
	int ok,
	const char *what)
{
	/* Nothing is said of a check that holds. */
	if (ok)
		return;
	test_failures++;
	printf("check failed: %s\n", what);
}

/* Types, pastes, undoes and redoes in a field; only one that is not secret has a history. */
static void
test_field(
	int secret)
{
	static struct kl_field field;
	struct keiui_input input;
	unsigned changes;
	unsigned expected;

	/* An empty field, and the changes a history would have. */
	memset(&field, 0, sizeof(field));
	field.secret = secret;
	test_records = 0U;
	test_undos = 0U;
	expected = secret ? 0U : 1U;

	/* A text typed. */
	memset(&input, 0, sizeof(input));
	input.kind = KEIUI_INPUT_COMMIT;
	strcpy(input.text, "ab");
	test_command = KEIUI_EDIT_NONE;
	changes = field_take(NULL, TEST_WIDGET, &field, &input);
	test_check((changes & KL_FIELD_CHANGED) != 0U && strcmp(field.text, "ab") == 0, "the text is typed");
	test_check(test_records == expected, "the history of a text typed");

	/* A paste. */
	memset(&input, 0, sizeof(input));
	input.kind = KEIUI_INPUT_KEY;
	test_command = KEIUI_EDIT_PASTE;
	changes = field_take(NULL, TEST_WIDGET, &field, &input);
	test_check((changes & KL_FIELD_CHANGED) != 0U && strcmp(field.text, "abxyz") == 0, "the text is pasted");
	test_check(test_records == 2U * expected, "the history of a paste");

	/* Undo and redo. */
	test_command = KEIUI_EDIT_UNDO;
	changes = field_take(NULL, TEST_WIDGET, &field, &input);
	test_check((changes != 0U) == (secret == 0), "undo changes only a field that is not secret");
	test_command = KEIUI_EDIT_REDO;
	(void)field_take(NULL, TEST_WIDGET, &field, &input);
	test_check(test_undos == 2U * expected, "the history is asked only for a field that is not secret");
	test_check(strcmp(field.text, "abxyz") == 0, "the text stays");
}
