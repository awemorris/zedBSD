/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests of Text Editor's words in Japanese: its dialogs, the messages
 * at the bottom of the frame (composed ones among them), and a long file
 * name, which must leave the message whole UTF-8.
 *
 *   sh tests/textedit-words-host-test.sh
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

static int test_passed;
static int test_failed;

static struct te_text font;
static struct te_app editor;

static void check(int ok, const char *name);
static void check_string(const char *got, const char *expected, const char *name);
static void check_message(const char *expected, const char *name);
static void fresh(const char *document);
static void test_dialogs(void);
static void test_messages(const char *work);
static int utf8_whole(const char *string);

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

	if (argc != 2) {
		fprintf(stderr, "usage: textedit-words-host-test WORK-FOLDER\n");
		return 2;
	}
	status = te_text_open(&font, "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf", "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf");
	if (status != 0)
		return 2;
	te_app_init(&editor, &font, &font, WIDTH, HEIGHT);
	status = kl_tr_open_directory("userland/desktop/locale", "textedit", "ja");
	if (status != 0)
		return 2;

	test_dialogs();
	test_messages(argv[1]);

	te_app_release(&editor);
	kl_tr_close();
	printf("textedit-words-host-test: %d checks, %d failed\n", test_passed + test_failed, test_failed);
	if (test_failed != 0)
		return 1;
	printf("textedit-words-host-test: PASS\n");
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

static void
check_string(
	const char *got,
	const char *expected,
	const char *name)
{
	int same;

	same = strcmp(got, expected);
	if (same != 0)
		printf("     got \"%s\"\n", got);
	check(same == 0, name);
}

static void
check_message(
	const char *expected,
	const char *name)
{
	check_string(editor.message, expected, name);
	editor.message[0] = '\0';
}

/* A new editor with a document typed in it. */
static void
fresh(
	const char *document)
{
	static struct te_event event;

	te_app_release(&editor);
	te_app_init(&editor, &font, &font, WIDTH, HEIGHT);
	if (document[0] == '\0')
		return;
	memset(&event, 0, sizeof(event));
	event.type = TE_EVENT_TEXT;
	snprintf(event.text, sizeof(event.text), "%s", document);
	te_app_event(&editor, &event);
}

/* Every dialog's title, words and buttons. */
static void
test_dialogs(
	void)
{
	const char *const *labels;
	const char *words;
	char title[TE_PATH_MAX + 256];
	int count;

	check_string(te_app_name(&editor), "名称未設定", "the name of a new document");

	fresh("x");
	te_app_action(&editor, TE_ACTION_CLOSE);
	te_app_dialog_words(&editor, title, sizeof(title), &words, &labels, &count);
	check_string(title, "\xe2\x80\x9c名称未設定\xe2\x80\x9d の変更を保存しますか？", "unsaved: the title");
	check_string(words, "保存しないと変更は失われます。", "unsaved: the words");
	check(count == 3, "unsaved: three buttons");
	check_string(labels[0], "保存", "unsaved: Save");
	check_string(labels[1], "保存しない", "unsaved: Don't Save");
	check_string(labels[2], "キャンセル", "unsaved: Cancel");

	editor.dialog = TE_DIALOG_CHANGED;
	te_app_dialog_words(&editor, title, sizeof(title), &words, &labels, &count);
	check_string(title, "\xe2\x80\x9c名称未設定\xe2\x80\x9d はディスク上で変更されています。", "changed: the title");
	check_string(words, "ここのテキストで上書きしますか？", "changed: the words");
	check_string(labels[0], "上書き", "changed: Overwrite");

	editor.dialog = TE_DIALOG_READ_ONLY;
	te_app_dialog_words(&editor, title, sizeof(title), &words, &labels, &count);
	check_string(title, "\xe2\x80\x9c名称未設定\xe2\x80\x9d は読み取り専用です。", "read-only: the title");
	check_string(labels[0], "別名で保存...", "read-only: Save As");

	editor.dialog = TE_DIALOG_ABOUT;
	te_app_dialog_words(&editor, title, sizeof(title), &words, &labels, &count);
	check_string(title, "テキストエディタ", "about: the title");
	check(strstr(words, "テキストエディタです。") != NULL && strstr(words, "zedBSD") != NULL, "about: the words name the system");
	check_string(labels[0], "OK", "about: OK");
}

/* The messages, fixed and composed, and a long name. */
static void
test_messages(
	const char *work)
{
	static char long_name[256];
	char path[TE_PATH_MAX];
	FILE *file;
	int whole;
	int error;

	fresh("");
	te_app_message(&editor, "Saved");
	check_message("保存しました", "a saved message");

	/* A folder opened says so, with its name. */
	snprintf(path, sizeof(path), "%s/folder", work);
	mkdir(path, 0755);
	(void)te_app_open(&editor, path);
	check_message("\xe2\x80\x9c" "folder\xe2\x80\x9d はフォルダです。", "a folder says so");

	/* A file that cannot be listed says why. */
	snprintf(path, sizeof(path), "%s/missing/inner", work);
	fresh("x");
	error = te_app_save(&editor, path);
	check(error != 0, "a save into a missing folder fails");
	check_message("\xe2\x80\x9c" "inner\xe2\x80\x9d を保存できません: そのようなファイルやディレクトリはありません", "a save error says why");

	/* One place and three replaced. */
	fresh("a");
	te_app_replace(&editor, "a", "b", 1);
	check_message("1 か所を置き換えました", "one place replaced");
	fresh("aaa");
	te_app_replace(&editor, "a", "b", 1);
	check_message("3 か所を置き換えました", "three places replaced");
	te_app_replace(&editor, "zz", "b", 1);
	check_message("\xe2\x80\x9czz\xe2\x80\x9d は見つかりません", "no matches");

	/* A name of 255 bytes leaves the message whole. */
	memset(long_name, 0, sizeof(long_name));
	while (strlen(long_name) + 3U < sizeof(long_name))
		strcat(long_name, "あ");
	snprintf(path, sizeof(path), "%s/%s", work, long_name);
	mkdir(path, 0755);
	fresh("");
	(void)te_app_open(&editor, path);
	whole = utf8_whole(editor.message);
	check(whole, "a long name leaves whole UTF-8");
	check(strstr(editor.message, "はフォルダです。") != NULL, "a long name is said whole");

	/* A file that is no text says so. */
	snprintf(path, sizeof(path), "%s/binary.bin", work);
	file = fopen(path, "w");
	if (file != NULL) {
		fwrite("\0\1\2\3", 1U, 4U, file);
		fclose(file);
	}
	fresh("");
	(void)te_app_open(&editor, path);
	check_message("\xe2\x80\x9c" "binary.bin\xe2\x80\x9d はプレーンテキストのファイルではありません。", "a binary file says so");
}

/* Whether a string is complete UTF-8. */
static int
utf8_whole(
	const char *string)
{
	const unsigned char *at;
	int follow;

	at = (const unsigned char *)string;
	while (*at != '\0') {
		if (*at < 0x80U)
			follow = 0;
		else if ((*at & 0xe0U) == 0xc0U)
			follow = 1;
		else if ((*at & 0xf0U) == 0xe0U)
			follow = 2;
		else if ((*at & 0xf8U) == 0xf0U)
			follow = 3;
		else
			return 0;
		at++;
		while (follow > 0) {
			if ((*at & 0xc0U) != 0x80U)
				return 0;
			at++;
			follow--;
		}
	}
	return 1;
}
