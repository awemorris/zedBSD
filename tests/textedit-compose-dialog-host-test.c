/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests of Text Editor's composed text when a dialog or the file chooser
 * opens: the text goes into the document at the cursor as one step of undo,
 * in place of a selection, and the unsaved changes it makes are asked about.
 * The bytes and places expected are worked out from the document.
 *
 *   sh tests/textedit-compose-dialog-host-test.sh
 */

#include "textedit.h"

#include <keiland/keiland.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define WIDTH		900
#define HEIGHT		680

/* The composed text "kana" in hiragana, 6 bytes. */
#define KANA		"\xe3\x81\x8b\xe3\x81\xaa"

static int test_passed;
static int test_failed;

static struct te_text font;
static struct te_app editor;

static void check(int ok, const char *name);
static int fake_choose(void *data, int saving, const char *folder, const char *name);
static void open_document(const char *document, size_t cursor);
static void compose(void);
static int body_is(const char *expected);
static void test_panels(void);
static void test_saves(void);
static void test_unsaved(void);
static void test_selection(void);
static void test_nothing_composed(void);
static void test_read_only(const char *path);
static int file_is(const char *path, const char *expected);

/* Text Editor's log and clock. */
void
te_log(const char *format, ...)
{
	(void)format;
}

uint64_t
te_clock(void)
{
	return 1000U;
}

const char *
kl_tr_language(void)
{
	return "ja";
}

unsigned
kl_appearance_get(const struct kl_appearance *appearance)
{
	(void)appearance;
	return KL_APPEARANCE_LIGHT;
}

int
main(
	int argc,
	char **argv)
{
	int status;

	status = te_text_open(&font, "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf", "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf");
	if (status != 0)
		return 2;
	te_app_init(&editor, &font, &font, WIDTH, HEIGHT);

	test_panels();
	test_saves();
	test_unsaved();
	test_selection();
	test_nothing_composed();
	if (argc > 1)
		test_read_only(argv[1]);

	te_app_release(&editor);
	printf("textedit-compose-dialog-host-test: %d checks, %d failed\n", test_passed + test_failed, test_failed);
	if (test_failed != 0)
		return 1;
	printf("textedit-compose-dialog: PASS\n");
	return 0;
}

static void
check(
	int ok,
	const char *name)
{
	if (ok)
		test_passed++;
	else
		test_failed++;
	printf("%s %s\n", ok ? "ok" : "FAIL", name);
}

/* The window's file chooser: opens, and answers nothing. */
static int
fake_choose(
	void *data,
	int saving,
	const char *folder,
	const char *name)
{
	(void)data;
	(void)saving;
	(void)folder;
	(void)name;
	return 0;
}

/* A document typed in, with the cursor at a byte, and a chooser at hand. */
static void
open_document(
	const char *document,
	size_t cursor)
{
	static struct te_event event;

	te_app_release(&editor);
	te_app_init(&editor, &font, &font, WIDTH, HEIGHT);
	editor.host.choose = fake_choose;
	memset(&event, 0, sizeof(event));
	event.type = TE_EVENT_TEXT;
	snprintf(event.text, sizeof(event.text), "%s", document);
	if (document[0] != '\0')
		te_app_event(&editor, &event);
	editor.cursor = cursor;
	editor.anchor = cursor;
}

/* The input method composes the two kana, all of them selected. */
static void
compose(
	void)
{
	snprintf(editor.preedit, sizeof(editor.preedit), "%s", KANA);
	editor.preedit_begin = 0;
	editor.preedit_end = 6;
}

/* Whether the document is exactly the bytes. */
static int
body_is(
	const char *expected)
{
	char body[256];
	size_t length;

	length = te_buffer_length(&editor.buffer);
	if (length >= sizeof(body))
		return 0;
	te_buffer_copy(&editor.buffer, 0, length, body);
	body[length] = '\0';
	return strcmp(body, expected) == 0;
}

/* Find, Replace and About take the composed text into the document, one step of undo. */
static void
test_panels(
	void)
{
	static const struct {
		enum te_action action;
		enum te_dialog dialog;
		const char *name;
	} panels[] = {
		{ TE_ACTION_FIND, TE_DIALOG_FIND, "find" },
		{ TE_ACTION_REPLACE, TE_DIALOG_REPLACE, "replace" },
		{ TE_ACTION_ABOUT, TE_DIALOG_ABOUT, "about" },
	};
	char name[64];
	unsigned index;

	for (index = 0U; index < sizeof(panels) / sizeof(panels[0]); index++) {
		open_document("abcd", 2U);
		compose();
		te_app_action(&editor, panels[index].action);
		snprintf(name, sizeof(name), "%s: the composed text is in the document", panels[index].name);
		check(body_is("ab" KANA "cd"), name);
		snprintf(name, sizeof(name), "%s: the cursor after it", panels[index].name);
		check(editor.cursor == 8U && editor.anchor == 8U, name);
		snprintf(name, sizeof(name), "%s: nothing composed any more", panels[index].name);
		check(editor.preedit[0] == '\0', name);
		snprintf(name, sizeof(name), "%s: the composition is to be ended", panels[index].name);
		check(editor.compose_ended == 1, name);
		snprintf(name, sizeof(name), "%s: the dialog", panels[index].name);
		check(editor.dialog == panels[index].dialog, name);
		te_edit_undo(&editor);
		snprintf(name, sizeof(name), "%s: one undo takes it back", panels[index].name);
		check(body_is("abcd"), name);
	}
}

/* Save of an untitled document and Save As take it too, before the chooser. */
static void
test_saves(
	void)
{
	static const enum te_action actions[] = { TE_ACTION_SAVE, TE_ACTION_SAVE_AS };
	static const char *const names[] = { "save", "save as" };
	char name[64];
	unsigned index;

	for (index = 0U; index < 2U; index++) {
		open_document("abcd", 2U);
		compose();
		te_app_action(&editor, actions[index]);
		snprintf(name, sizeof(name), "%s: the chooser", names[index]);
		check(editor.choosing == 1, name);
		snprintf(name, sizeof(name), "%s: the composed text is in the document", names[index]);
		check(body_is("ab" KANA "cd"), name);
	}
}

/* Composed text alone in an unchanged document is asked about, not lost. */
static void
test_unsaved(
	void)
{
	static const enum te_action actions[] = { TE_ACTION_CLOSE, TE_ACTION_QUIT, TE_ACTION_NEW, TE_ACTION_OPEN };
	static const char *const names[] = { "close", "quit", "new", "open" };
	char name[64];
	unsigned index;

	for (index = 0U; index < 4U; index++) {
		open_document("", 0U);
		te_undo_mark_saved(&editor.undo);
		compose();
		te_app_action(&editor, actions[index]);
		snprintf(name, sizeof(name), "%s: the unsaved dialog", names[index]);
		check(editor.dialog == TE_DIALOG_UNSAVED, name);
		snprintf(name, sizeof(name), "%s: the window stays", names[index]);
		check(editor.want_close == 0, name);
		snprintf(name, sizeof(name), "%s: the text is in the document", names[index]);
		check(body_is(KANA), name);
	}
}

/* The composed text takes the selection's place. */
static void
test_selection(
	void)
{
	open_document("abcd", 1U);
	editor.anchor = 3U;
	compose();
	te_app_action(&editor, TE_ACTION_FIND);
	check(body_is("a" KANA "d"), "a selection gives way to the composed text");
}

/* With nothing composed nothing changes, and no step of undo is added. */
static void
test_nothing_composed(
	void)
{
	open_document("abcd", 2U);
	te_app_action(&editor, TE_ACTION_FIND);
	check(body_is("abcd") && editor.cursor == 2U, "nothing composed: the document and the cursor stay");
	check(editor.compose_ended == 0, "nothing composed: no composition to end");
	te_edit_undo(&editor);
	check(body_is(""), "nothing composed: one undo takes back the typing");
}

/* Whether a file holds exactly the bytes. */
static int
file_is(
	const char *path,
	const char *expected)
{
	char held[64];
	size_t length;
	FILE *file;

	file = fopen(path, "r");
	if (file == NULL)
		return 0;
	length = fread(held, 1, sizeof(held) - 1U, file);
	fclose(file);
	held[length] = '\0';
	return strcmp(held, expected) == 0;
}

/* A read-only file is never replaced: Save tells of it and leads to Save As, closing waits, and a file that may be written is saved. */
static void
test_read_only(
	const char *path)
{
	static struct te_event event;
	FILE *file;

	/* Root may write to it all the same. */
	if (geteuid() == 0)
		return;

	/* The file, read-only, opened and typed into. */
	(void)chmod(path, 0644);
	file = fopen(path, "w");
	check(file != NULL, "read-only: the file");
	if (file == NULL)
		return;
	fputs("kept", file);
	fclose(file);
	(void)chmod(path, 0444);
	open_document("", 0U);
	check(te_app_open(&editor, path) == 0, "read-only: opened");
	memset(&event, 0, sizeof(event));
	event.type = TE_EVENT_TEXT;
	snprintf(event.text, sizeof(event.text), "new");
	te_app_event(&editor, &event);

	/* Save. */
	te_app_action(&editor, TE_ACTION_SAVE);
	check(editor.dialog == TE_DIALOG_READ_ONLY, "read-only: save tells of it");
	check(file_is(path, "kept"), "read-only: the file is as it was");
	te_app_dialog_choose(&editor, 0);
	check(editor.choosing == 1 && editor.choosing_save == 1, "read-only: its button is Save As");
	editor.choosing = 0;

	/* Closing with the changes to be saved: the window waits, and Cancel keeps it. */
	te_app_action(&editor, TE_ACTION_CLOSE);
	te_app_dialog_choose(&editor, 0);
	check(editor.dialog == TE_DIALOG_READ_ONLY && editor.want_close == 0, "read-only: closing asks too");
	te_app_dialog_choose(&editor, 1);
	check(editor.want_close == 0 && editor.after == TE_AFTER_NOTHING, "read-only: cancel keeps the window");

	/* Save As onto a read-only file from another document. */
	open_document("other", 0U);
	check(te_app_save(&editor, path) != 0 && editor.dialog == TE_DIALOG_NONE, "read-only: save as onto it is refused");
	check(file_is(path, "kept"), "read-only: still as it was");

	/* Writable again: saved. */
	(void)chmod(path, 0644);
	check(te_app_save(&editor, path) == 0, "writable: saved");
	check(file_is(path, "other"), "writable: the text is in the file");
}
