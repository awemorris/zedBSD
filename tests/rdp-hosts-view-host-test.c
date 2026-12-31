/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Draws the Remote Desktop window of the saved connections into pictures, in
 * English and Japanese, wide and narrow, with no, a few and many saved
 * connections; then works it with keys and clicks as a user would, writing
 * what it asks to write with the program's own files and reading them back.
 *
 *   rdp-hosts-view-host-test OUTDIR FONT FALLBACK
 */

#include "userland/desktop/rdp/hosts-view.h"
#include "userland/desktop/rdp/store.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The password typed, which must not be found anywhere it is not kept. */
#define SECRET		"hunter2secret"

/* Where the list's rows and New Connection are in the window. */
#define ROW_TOP		53
#define ROW_HEIGHT	62
#define ROW_X		120
#define NEW_X		100

#define KEY_1		2U
#define KEY_2		3U
#define KEY_A		30U
#define KEY_S		31U
#define KEY_BACKSPACE	14U
#define KEY_TAB		15U

/* The English texts of the window, with their Japanese. */
static const char *const texts[][2] = {
	{ "Saved Connections", "保存した接続" },
	{ "New Connection", "新しい接続" },
	{ "Enter the password and press Connect.", "パスワードを入れて、接続を押してください。" },
	{ "Name", "名前" },
	{ "Address", "アドレス" },
	{ "Port", "ポート" },
	{ "User Name", "ユーザー名" },
	{ "Domain", "ドメイン" },
	{ "None (only when needed)", "なし（必要な場合だけ）" },
	{ "Password", "パスワード" },
	{ "The password is not saved.", "パスワードは保存しません。" },
	{ "Delete", "削除" },
	{ "Save Changes", "変更を保存" },
	{ "Save", "保存" },
	{ "Connect", "接続" },
	{ "Cancel", "キャンセル" },
	{ "Discard", "破棄" },
	{ "Save the changes?", "変更を保存しますか?" },
	{ "Delete {1}?", "{1} を削除しますか?" },
	{ "The saved connection is removed. The remembered certificate stays.", "保存した接続を削除します。覚えた証明書は残ります。" },
	{ "Enter an address.", "アドレスを入れてください。" },
	{ "The address cannot be used.", "このアドレスは使えません。" },
	{ "The port must be from 1 to 65535.", "ポートは 1 から 65535 の数にしてください。" },
	{ "This text has characters that cannot be used.", "使えない字が入っています。" },
};
#define TEXTS (sizeof(texts) / sizeof(texts[0]))

/* The text, widgets, canvas and style the window is drawn with, and the frame's pixels. */
static struct kl_text text;
static struct kl_ui *ui;
static struct kl_canvas canvas;
static struct kl_style style;
static uint32_t pixels[1000 * 700];

/* The view under test. */
static struct hosts_view view;

/* The folder of the pictures, the folder of the saved connections and the checks that failed. */
static const char *out_dir;
static char folder[1024];
static int failures;

/* The window's size and the time of the next input. */
static int width = 940;
static int height = 620;
static uint64_t now = 1000000U;

static void check(int ok, const char *what);
static enum hosts_action draw(void);
static void settle(void);
static enum hosts_action press(uint32_t key);
static void tab(int count);
static enum hosts_action click(int x, int y);
static enum hosts_action click_row(int row);
static enum hosts_action click_new(void);
static void entry_set(struct rdp_host_entry *entry, const char *name, const char *host, uint16_t port, const char *user, const char *domain);
static void list_three(struct rdp_host_list *list);
static void view_start(const struct rdp_host_list *list);
static void write_picture(const char *name);
static void write_catalog(const char *directory);
static void scene(const char *name, const char *language, int which);
static void test_pictures(const char *catalogs);
static int holds_secret(const void *data, size_t size);
static size_t file_read(char *out, size_t size);
static long file_row(const struct rdp_host_list *file, const struct rdp_host_entry *shown);
static enum hosts_action window_save(void);
static void window_delete(void);
static void start_saved(void);
static void type_secret(void);
static void test_save_delete(void);
static void test_unsaved(void);
static void test_connect(void);
static void test_entry(void);
static void test_locked(void);
static void test_narrow(void);
static void test_release(void);

/*
 * The host has no compositor: the light appearance.
 */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;
	return KL_APPEARANCE_LIGHT;
}

/*
 * Draws the pictures and works the view as a user would.
 */
int
main(
	int argc,
	char **argv)
{
	char catalogs[1024];

	/* The pictures' folder and the two fonts. */
	if (argc != 4) {
		fprintf(stderr, "usage: rdp-hosts-view-host-test OUTDIR FONT FALLBACK\n");
		return 2;
	}

	/* The catalog, and a folder for the saved connections. */
	out_dir = argv[1];
	(void)snprintf(catalogs, sizeof(catalogs), "%s/tr", out_dir);
	write_catalog(catalogs);
	(void)snprintf(folder, sizeof(folder), "%s/config.XXXXXX", out_dir);
	assert(mkdtemp(folder) != NULL);

	assert(kl_text_open(&text, argv[2], argv[3]) == 0);
	style.text = &text;
	style.theme = kl_theme_default();
	style.glass = 0;

	/* The pictures, then each way of working the view. */
	test_pictures(catalogs);
	test_save_delete();
	test_unsaved();
	test_connect();
	test_entry();
	test_locked();
	test_narrow();
	test_release();

	/* Let go of what was made. */
	kl_canvas_release(&canvas);
	kl_text_close(&text);
	if (failures != 0) {
		printf("rdp-hosts-view: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded. */
	printf("rdp-hosts-view: PASS\n");
	return 0;
}

/* Records a check that did not hold. */
static void
check(
	int ok,
	const char *what)
{
	if (ok)
		return;

	/* Say which check it was. */
	printf("FAIL: %s\n", what);
	failures++;
}

/* Draws one frame. */
static enum hosts_action
draw(
	void)
{
	kl_canvas_release(&canvas);
	assert(kl_canvas_init(&canvas, pixels, (size_t)width, width, height) == 0);
	style.canvas = &canvas;
	now += 20000U;
	return hosts_view_draw(&view, ui, &style, width, height, now);
}

/* Draws frames until the view has nothing more to show. */
static void
settle(
	void)
{
	(void)draw();
	(void)draw();
	(void)draw();
}

/* Presses a key and draws the frame that answers it. */
static enum hosts_action
press(
	uint32_t key)
{
	(void)kl_ui_key(ui, key, 1, 0U);
	(void)kl_ui_key(ui, key, 0, 0U);
	return draw();
}

/* Moves the keyboard on by Tab, count times. */
static void
tab(
	int count)
{
	int index;

	/* One press of Tab each. */
	for (index = 0; index < count; index++)
		(void)kl_ui_key(ui, KEY_TAB, 1, 0U);
}

/* Clicks a point and draws the frame that answers it. */
static enum hosts_action
click(
	int x,
	int y)
{
	now += 500000U;
	(void)kl_ui_pointer_motion(ui, x, y);
	(void)kl_ui_pointer_button(ui, 1, now);
	(void)kl_ui_pointer_button(ui, 0, now);
	return draw();
}

/* Clicks a saved connection's row. */
static enum hosts_action
click_row(
	int row)
{
	return click(ROW_X, ROW_TOP + ROW_HEIGHT * row + ROW_HEIGHT / 2);
}

/* Clicks New Connection at the list's foot. */
static enum hosts_action
click_new(
	void)
{
	return click(NEW_X, 12 + (height - 24) - 45 + 15);
}

/* Fills one entry. */
static void
entry_set(
	struct rdp_host_entry *entry,
	const char *name,
	const char *host,
	uint16_t port,
	const char *user,
	const char *domain)
{
	memset(entry, 0, sizeof(*entry));
	(void)snprintf(entry->name, sizeof(entry->name), "%s", name);
	(void)snprintf(entry->host_name, sizeof(entry->host_name), "%s", host);
	entry->port = port;
	(void)snprintf(entry->user, sizeof(entry->user), "%s", user);
	(void)snprintf(entry->domain, sizeof(entry->domain), "%s", domain);
}

/* The three connections of the sample. */
static void
list_three(
	struct rdp_host_list *list)
{
	memset(list, 0, sizeof(*list));
	list->count = 3U;
	entry_set(&list->entries[0], "書斎の zedBSD", "desk.example", 3389U, "awe", "");
	entry_set(&list->entries[1], "開発機", "192.0.2.20", 3390U, "dev", "");
	entry_set(&list->entries[2], "会社の PC", "pc7.example", 3389U, "tanaka", "OFFICE");
	list->entries[0].width = 1280U;
	list->entries[0].height = 800U;
}

/* Starts a view of a list, with a fresh input. */
static void
view_start(
	const struct rdp_host_list *list)
{
	if (ui != NULL) {
		kl_ui_destroy(ui);
		hosts_view_release(&view);
	}

	/* A new input and a view of the list. */
	ui = kl_ui_create();
	assert(ui != NULL);
	assert(hosts_view_init(&view, list) == 0);
	settle();
}

/* Writes the canvas as a PPM picture. */
static void
write_picture(
	const char *name)
{
	char path[2048];
	FILE *file;
	uint32_t pixel;
	int x;
	int y;

	/* The size line, then the pixels as red, green and blue. */
	(void)snprintf(path, sizeof(path), "%s/%s.ppm", out_dir, name);
	file = fopen(path, "wb");
	assert(file != NULL);
	fprintf(file, "P6\n%d %d\n255\n", width, height);
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			pixel = pixels[y * width + x];
			fputc((int)((pixel >> 16) & 0xffU), file);
			fputc((int)((pixel >> 8) & 0xffU), file);
			fputc((int)(pixel & 0xffU), file);
		}
	}

	assert(fclose(file) == 0);
}

/* Writes the Japanese catalog, DIRECTORY/ja/rdp.tr. */
static void
write_catalog(
	const char *directory)
{
	char path[2048];
	FILE *file;
	size_t index;

	/* The folder of the language, then its catalog. */
	(void)mkdir(directory, 0700);
	(void)snprintf(path, sizeof(path), "%s/ja", directory);
	(void)mkdir(path, 0700);
	(void)snprintf(path, sizeof(path), "%s/ja/rdp.tr", directory);
	file = fopen(path, "w");
	assert(file != NULL);
	for (index = 0; index < TEXTS; index++)
		fprintf(file, "msg\t%s\t%s\n", texts[index][0], texts[index][1]);

	assert(fclose(file) == 0);
}

/* One scene of the pictures: what is in the list and what is shown of it. */
static void
scene(
	const char *name,
	const char *language,
	int which)
{
	static struct rdp_host_list list;
	static const int sizes[][2] = { { 940, 620 }, { 560, 640 }, { 360, 640 } };
	struct rdp_host_entry entry;
	char picture[128];
	char host[64];
	char label[128];
	size_t size;
	unsigned index;
	enum hosts_action action;

	/* The scene at every window size. */
	for (size = 0U; size < 3U; size++) {
		width = sizes[size][0];
		height = sizes[size][1];
		memset(&list, 0, sizeof(list));
		if (which == 1 || which >= 5)
			list_three(&list);

		/* As many connections as the list holds. */
		if (which == 2) {
			list.count = RDP_HOSTS_MAX;
			for (index = 0U; index < RDP_HOSTS_MAX; index++) {
				(void)snprintf(host, sizeof(host), "host%u.example", index);
				(void)snprintf(label, sizeof(label), "Machine %u", index + 1U);
				entry_set(&list.entries[index], label, host, 3389U, "user", "");
			}
		}

		/* Names longer than the list and the card. */
		if (which == 3) {
			list.count = 2U;
			entry_set(&list.entries[0], "An extraordinarily long name of a computer that goes on and on without end",
			    "a-very-long-host-name-that-does-not-fit.in.the.list.example.org", 65535U, "a-user-with-a-long-name", "A-LONG-DOMAIN");
			entry_set(&list.entries[1], "とても長い名前の日本語のコンピュータで一覧の幅に入りきらないもの",
			    "nihongo.example", 3389U, "利用者", "会社");
		}

		/* Show it. */
		view_start(&list);
		(void)snprintf(picture, sizeof(picture), "%s-%dx%d-%s", language, width, height, name);

		/* The sample as drawn: a password typed in its field. */
		if (which == 1) {
			(void)press(KEY_S);
			(void)press(KEY_S);
			(void)press(KEY_S);
			(void)press(KEY_S);
			(void)press(KEY_S);
			(void)press(KEY_S);
			(void)press(KEY_S);
			(void)press(KEY_S);
		}

		/* A field that cannot be used, with its message. */
		if (which == 5) {
			kl_field_set(&view.port, "65536");
			assert(hosts_view_entry(&view, &entry) == EINVAL);
		}

		/* The two questions. */
		if (which == 6) {
			(void)press(KEY_A);
			kl_field_set(&view.name, "changed");
			action = click_row(1);
			check(view.asking == HOSTS_ASKING_UNSAVED && action == HOSTS_ACTION_NONE, "picture: unsaved question");
		}

		/* And before deleting one. */
		if (which == 7) {
			tab(1);
			(void)press(KL_KEY_ENTER);
			check(view.asking == HOSTS_ASKING_DELETE, "picture: delete question");
		}

		/* Let the question settle. */
		settle();

		/* In the widest window every part fits without scrolling. */
		if (width == 940 && which != 2)
			check(view.scroll.content_height <= view.scroll.viewport_height, "the card fits in 940x620");

		/* Keep the picture to look at. */
		write_picture(picture);
	}

	/* Back to the wide window. */
	width = 940;
	height = 620;
}

/* Every scene in English and Japanese. */
static void
test_pictures(
	const char *catalogs)
{
	static const char *const names[] = { "empty", "three", "many", "long", "new", "bad-port", "ask-unsaved", "ask-delete" };
	static const char *const languages[] = { "en", "ja" };
	static struct rdp_host_list list;
	char picture[64];
	int language;
	int index;

	/* Each language, every scene. */
	for (language = 0; language < 2; language++) {
		if (language == 0) {
			kl_tr_close();
		} else {
			assert(kl_tr_open_directory(catalogs, "rdp", "ja") == 0);
			assert(strcmp(kl_tr("Password"), "Password") != 0);
		}

		/* Every scene but the new one, which is drawn over a list below. */
		for (index = 0; index < 8; index++) {
			if (index != 4) {
				scene(names[index], languages[language], index);
				continue;
			}
		}

		/* A new connection over a list. */
		list_three(&list);
		view_start(&list);
		(void)click_new();
		settle();
		check(view.selected == -1, "picture: new over the list");
		(void)snprintf(picture, sizeof(picture), "%s-940x620-%s", languages[language], names[4]);
		write_picture(picture);
	}

	/* Back to English. */
	kl_tr_close();
}

/* Tells whether a buffer holds the secret anywhere. */
static int
holds_secret(
	const void *data,
	size_t size)
{
	const unsigned char *bytes;
	size_t length;
	size_t at;
	int differs;

	/* Compare at every place the secret would fit. */
	bytes = data;
	length = strlen(SECRET);
	for (at = 0U; at + length <= size; at++) {
		differs = memcmp(bytes + at, SECRET, length);
		if (differs == 0)
			return 1;
	}

	/* Not found. */
	return 0;
}

/* Reads the saved connections' file whole. */
static size_t
file_read(
	char *out,
	size_t size)
{
	char path[2048];
	FILE *file;
	size_t length;

	/* No file yet reads as nothing. */
	(void)snprintf(path, sizeof(path), "%s/rdp-hosts", folder);
	file = fopen(path, "r");
	if (file == NULL)
		return 0U;

	/* The text, ending in a zero byte. */
	length = fread(out, 1U, size - 1U, file);
	out[length] = '\0';
	(void)fclose(file);
	return length;
}

/* The row of the file's connection that equals the one shown, or -1. */
static long
file_row(
	const struct rdp_host_list *file,
	const struct rdp_host_entry *shown)
{
	const struct rdp_host_entry *entry;
	unsigned index;
	int name_differs;
	int host_differs;
	int user_differs;
	int domain_differs;

	/* Compare what is shown with each connection of the file. */
	for (index = 0U; index < file->count; index++) {
		entry = &file->entries[index];
		name_differs = strcmp(entry->name, shown->name);
		host_differs = strcmp(entry->host_name, shown->host_name);
		user_differs = strcmp(entry->user, shown->user);
		domain_differs = strcmp(entry->domain, shown->domain);
		if (name_differs == 0 && host_differs == 0 && entry->port == shown->port && user_differs == 0 && domain_differs == 0)
			return (long)index;
	}

	/* No connection of the file is the one shown. */
	return -1;
}

/* Does what the window does for HOSTS_ACTION_SAVE, and checks no password is written. */
static enum hosts_action
window_save(
	void)
{
	static struct rdp_host_list file;
	static char bytes[65536];
	struct rdp_host_entry entry;
	long row;
	int error;
	enum hosts_action action;

	/* What the view would save. */
	error = hosts_view_entry(&view, &entry);
	if (error != 0)
		return HOSTS_ACTION_NONE;

	/* The file as it is now. */
	assert(rdp_store_hosts_load(folder, &file) == 0);
	row = -1;
	if (view.selected >= 0)
		row = file_row(&file, &view.list.entries[view.selected]);

	/* A new connection goes at the end. */
	if (row < 0) {
		assert(file.count < RDP_HOSTS_MAX);
		row = (long)file.count++;
	}

	/* Write the file. */
	file.entries[row] = entry;
	assert(rdp_store_hosts_save(folder, &file) == 0);

	/* The list handed back still carries the password, which the view must not keep. */
	action = hosts_view_saved(&view, &file, row);
	check(!holds_secret(view.list.entries, sizeof(view.list.entries)), "no password in the view's list");
	(void)file_read(bytes, sizeof(bytes));
	check(!holds_secret(bytes, strlen(bytes)), "no password in the file");
	settle();
	return action;
}

/* Does what the window does for HOSTS_ACTION_DELETE. */
static void
window_delete(
	void)
{
	static struct rdp_host_list file;
	long row;

	assert(rdp_store_hosts_load(folder, &file) == 0);
	row = file_row(&file, &view.list.entries[view.selected]);
	assert(row >= 0);
	memmove(&file.entries[row], &file.entries[row + 1], (file.count - (size_t)row - 1U) * sizeof(file.entries[0]));
	file.count--;
	assert(rdp_store_hosts_save(folder, &file) == 0);
	hosts_view_deleted(&view, &file);
	settle();
}

/* A view on the three sample connections, written to the file first. */
static void
start_saved(
	void)
{
	static struct rdp_host_list list;

	/* Saved, then read back, as the program would have them. */
	list_three(&list);
	assert(rdp_store_hosts_save(folder, &list) == 0);
	assert(rdp_store_hosts_load(folder, &list) == 0);
	view_start(&list);
}

/* Types the secret into the password's field, which has the keyboard. */
static void
type_secret(
	void)
{
	static const char *const keys = "hunter2secret";
	static const unsigned codes[26] = {
		30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50,
		49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44
	};
	const char *at;
	uint32_t code;

	/* The letters and the digit of the secret. */
	for (at = keys; *at != '\0'; at++) {
		if (*at == '2')
			code = KEY_2;
		else
			code = codes[*at - 'a'];

		/* Press its key. */
		(void)press(code);
	}
}

/* Choosing, typing, saving, the new connection and deleting. */
static void
test_save_delete(
	void)
{
	static struct rdp_host_list file;
	struct rdp_host_entry entry;
	static char before[65536];
	static char after[65536];
	enum hosts_action action;

	/* The first connection is shown, its password empty. */
	start_saved();
	check(view.selected == 0, "the first connection is shown");
	check(strcmp(view.address.text, "desk.example") == 0, "its fields are filled");
	check(!hosts_view_changed(&view), "nothing changed at first");

	/* The keyboard starts on the password, which does not count as a change. */
	type_secret();
	check(strcmp(view.password.text, SECRET) == 0, "typing into the password");
	check(!hosts_view_changed(&view), "the password alone is no change");
	check(view.password.secret == 1, "the password is secret");
	check(!holds_secret(&view.name, sizeof(view.name)) && !holds_secret(&view.address, sizeof(view.address)), "the password is in no other field");

	/* Save is off without changes: Tab goes from the password to Delete, then Connect. */
	tab(2);
	action = press(KL_KEY_ENTER);
	check(action == HOSTS_ACTION_CONNECT, "Connect is next when Save is off");

	/* The entry carries the password and the saved desktop's size. */
	assert(hosts_view_entry(&view, &entry) == 0);
	check(strcmp(entry.password, SECRET) == 0, "the entry has the password");
	check(entry.width == 1280U && entry.height == 800U, "the desktop's size stays");

	/* Choosing another row erases the password. */
	action = click_row(1);
	check(view.selected == 1 && view.asking == HOSTS_ASKING_NONE, "a click chooses a row");
	check(view.password.length == 0U && !holds_secret(&view.password, sizeof(view.password)), "a new row has no password");
	check(strcmp(view.port.text, "3390") == 0, "its port is shown");

	/* Editing the name and saving it. */
	(void)click_row(0);
	(void)file_read(before, sizeof(before));
	kl_field_set(&view.name, "Study");
	settle();
	check(hosts_view_changed(&view), "an edited name is a change");
	/* Password -> Delete -> Save -> Connect. */
	kl_ui_set_focus(ui, 8U, 0U);
	settle();
	type_secret();
	tab(2);
	action = press(KL_KEY_ENTER);
	check(action == HOSTS_ACTION_SAVE, "Save Changes pressed");
	check(window_save() == HOSTS_ACTION_NONE, "a plain save keeps the window");
	check(view.selected == 0 && strcmp(view.name.text, "Study") == 0 && !hosts_view_changed(&view), "the saved connection is shown");
	check(strcmp(view.password.text, SECRET) == 0, "the password stays after a save");
	assert(rdp_store_hosts_load(folder, &file) == 0);
	check(file.count == 3U && strcmp(file.entries[0].name, "Study") == 0, "the change is in the file");
	check(file.entries[0].width == 1280U, "the file keeps the desktop's size");

	/* A new connection, typed from its address. */
	(void)click_new();
	settle();
	check(view.selected == -1, "New Connection");
	check(view.password.length == 0U, "a new connection has no password");
	check(!hosts_view_changed(&view), "an untouched new connection is no change");
	(void)press(KEY_A);
	(void)press(KEY_A);
	check(strcmp(view.address.text, "aa") == 0, "the address has the keyboard");
	(void)press(KEY_BACKSPACE);
	check(strcmp(view.address.text, "a") == 0, "editing");
	kl_field_set(&view.address, "new.example");
	settle();
	kl_ui_set_focus(ui, 8U, 0U);
	settle();
	type_secret();
	/* Password -> Save -> Connect. */
	tab(1);
	action = press(KL_KEY_ENTER);
	check(action == HOSTS_ACTION_SAVE, "Save of a new connection");
	(void)window_save();
	assert(rdp_store_hosts_load(folder, &file) == 0);
	check(file.count == 4U && strcmp(file.entries[3].host_name, "new.example") == 0, "the new one is appended");
	check(strcmp(file.entries[3].name, "new.example") == 0, "its name is its address");
	check(view.selected == 3, "the new one is shown");

	/* Delete asks; Esc keeps.  From the password, Tab goes to Delete. */
	(void)click_row(1);
	kl_ui_set_focus(ui, 8U, 0U);
	settle();
	(void)file_read(before, sizeof(before));
	tab(1);
	action = press(KL_KEY_ENTER);
	check(view.asking == HOSTS_ASKING_DELETE && action == HOSTS_ACTION_NONE, "Delete asks first");
	settle();
	action = press(KL_KEY_ESC);
	settle();
	check(action == HOSTS_ACTION_NONE && view.asking == HOSTS_ASKING_NONE, "Esc keeps the connection");
	(void)file_read(after, sizeof(after));
	check(strcmp(before, after) == 0, "the file is untouched");

	/* Delete, then Enter on the question. */
	kl_ui_set_focus(ui, 8U, 0U);
	settle();
	tab(1);
	(void)press(KL_KEY_ENTER);
	settle();
	action = press(KL_KEY_ENTER);
	check(action == HOSTS_ACTION_DELETE, "Delete answered");
	window_delete();
	assert(rdp_store_hosts_load(folder, &file) == 0);
	check(file.count == 3U && strcmp(file.entries[1].host_name, "pc7.example") == 0, "the row is removed");
	check(view.selected == 1 && view.password.length == 0U, "the next one takes its place");
}

/* The three answers to the question about unsaved changes, and the window's close. */
static void
test_unsaved(
	void)
{
	static struct rdp_host_list file;
	static char before[65536];
	static char after[65536];
	enum hosts_action action;

	/* A change to the user, to be asked about. */
	start_saved();
	(void)file_read(before, sizeof(before));
	kl_field_set(&view.user, "other");
	settle();

	/* Cancel. */
	(void)click_row(1);
	settle();
	check(view.asking == HOSTS_ASKING_UNSAVED && view.selected == 0 && view.rows.selected == 0, "leaving changes asks");
	(void)press(KL_KEY_ESC);
	settle();
	check(view.asking == HOSTS_ASKING_NONE && view.selected == 0 && strcmp(view.user.text, "other") == 0, "Cancel keeps the changes");

	/* Discard: Tab to the second button. */
	(void)click_row(1);
	settle();
	tab(2);
	action = press(KL_KEY_ENTER);
	settle();
	check(action == HOSTS_ACTION_NONE && view.selected == 1 && view.asking == HOSTS_ASKING_NONE, "Discard goes to the other row");
	(void)click_row(0);
	settle();
	check(strcmp(view.user.text, "awe") == 0, "the discarded change is gone");
	(void)file_read(after, sizeof(after));
	check(strcmp(before, after) == 0, "nothing was written");

	/* Save: written, then the row asked for. */
	kl_field_set(&view.user, "other");
	settle();
	(void)click_row(2);
	settle();
	action = press(KL_KEY_ENTER);
	check(action == HOSTS_ACTION_SAVE && view.leaving, "Save answered");
	(void)window_save();
	check(view.selected == 2 && strcmp(view.address.text, "pc7.example") == 0, "then the other row");
	assert(rdp_store_hosts_load(folder, &file) == 0);
	check(strcmp(file.entries[0].user, "other") == 0, "the change was written");

	/* A new connection with changes, left for a row. */
	(void)click_new();
	kl_field_set(&view.address, "x.example");
	settle();
	(void)click_row(0);
	settle();
	check(view.asking == HOSTS_ASKING_UNSAVED && view.selected == -1, "leaving a typed new one asks");
	(void)press(KL_KEY_ESC);
	settle();

	/* The window's close with nothing to lose. */
	start_saved();
	hosts_view_close(&view);
	check(draw() == HOSTS_ACTION_CLOSE, "close without changes");

	/* With changes: Esc stays, Discard closes, Save saves and closes. */
	start_saved();
	kl_field_set(&view.name, "kept");
	hosts_view_close(&view);
	settle();
	check(view.asking == HOSTS_ASKING_UNSAVED, "close asks");
	action = press(KL_KEY_ESC);
	check(action == HOSTS_ACTION_NONE && view.asking == HOSTS_ASKING_NONE, "Esc keeps the window");
	hosts_view_close(&view);
	settle();
	tab(2);
	action = press(KL_KEY_ENTER);
	check(action == HOSTS_ACTION_CLOSE, "Discard closes");

	/* With changes: Enter on the question saves, and then closes. */
	start_saved();
	kl_field_set(&view.name, "kept");
	hosts_view_close(&view);
	settle();
	action = press(KL_KEY_ENTER);
	check(action == HOSTS_ACTION_SAVE, "Save before closing");
	check(window_save() == HOSTS_ACTION_CLOSE, "closes after the save");
	assert(rdp_store_hosts_load(folder, &file) == 0);
	check(strcmp(file.entries[0].name, "kept") == 0, "the change is saved before closing");
}

/* The ways to connect. */
static void
test_connect(
	void)
{
	static struct rdp_host_list none;
	enum hosts_action action;
	int x;
	int y;

	/* Enter in the password's field. */
	start_saved();
	action = press(KL_KEY_ENTER);
	check(action == HOSTS_ACTION_CONNECT, "Enter in a field connects");

	/* A double click on a row. */
	start_saved();
	x = ROW_X;
	y = ROW_TOP + ROW_HEIGHT * 2 + ROW_HEIGHT / 2;
	action = click(x, y);
	check(action == HOSTS_ACTION_NONE && view.selected == 2, "a single click does not connect");
	now -= 400000U;
	action = click(x, y);
	check(action == HOSTS_ACTION_CONNECT, "a double click connects");

	/* Enter on the list after a click gave it the keyboard. */
	start_saved();
	(void)click_row(1);
	action = press(KL_KEY_ENTER);
	check(action == HOSTS_ACTION_CONNECT && view.selected == 1, "Enter on the list connects");

	/* A double click that asks about changes does not connect. */
	start_saved();
	kl_field_set(&view.name, "edited");
	settle();
	action = click(x, y);
	now -= 400000U;
	check(click(x, y) == HOSTS_ACTION_NONE && view.asking == HOSTS_ASKING_UNSAVED && action == HOSTS_ACTION_NONE, "no connect over the question");

	/* No connection saved: the address has the keyboard. */
	view_start(&none);
	check(view.selected == -1, "an empty list shows a new one");
	(void)press(KEY_A);
	check(view.address.length == 1U, "with the keyboard on its address");
}

/* What the address, port and other fields make. */
static void
test_entry(
	void)
{
	struct rdp_host_entry entry;
	static struct rdp_host_list none;

	/* The address in every form. */
	view_start(&none);

	/* A user and an IPv6 address with its port. */
	kl_field_set(&view.address, "awe@[::1]:3390");
	check(hosts_view_entry(&view, &entry) == 0, "awe@[::1]:3390");
	check(strcmp(entry.host_name, "::1") == 0 && entry.port == 3390U && strcmp(entry.user, "awe") == 0, "split IPv6");
	check(strcmp(view.address.text, "::1") == 0 && strcmp(view.port.text, "3390") == 0 && strcmp(view.user.text, "awe") == 0, "the fields show the split");
	check(strcmp(entry.name, "::1") == 0, "the name is the address");

	/* A domain, a user and a name. */
	kl_field_set(&view.port, "4000");
	kl_field_set(&view.address, "CORP\\bob@pc");
	check(hosts_view_entry(&view, &entry) == 0, "CORP\\bob@pc");
	check(strcmp(entry.host_name, "pc") == 0 && strcmp(entry.user, "bob") == 0 && strcmp(entry.domain, "CORP") == 0, "split domain");
	check(entry.port == 4000U, "the port typed stays when the address names none");

	/* A port in the address. */
	kl_field_set(&view.address, "h.example:1");
	check(hosts_view_entry(&view, &entry) == 0 && entry.port == 1U, "port 1 in the address");

	/* Brackets without a port. */
	kl_field_set(&view.address, "[fe80::1]");
	check(hosts_view_entry(&view, &entry) == 0 && strcmp(entry.host_name, "fe80::1") == 0 && entry.port == 1U, "brackets without a port");

	/* Blanks around the address and the name. */
	kl_field_set(&view.address, "  spaced.example  ");
	kl_field_set(&view.name, "  A name  ");
	check(hosts_view_entry(&view, &entry) == 0 && strcmp(entry.host_name, "spaced.example") == 0 && strcmp(entry.name, "A name") == 0, "blanks are left out");

	/* A port out of range. */
	kl_field_set(&view.address, "host:70000");
	check(hosts_view_entry(&view, &entry) == EINVAL && view.bad == HOSTS_BAD_ADDRESS, "a bad port in the address");
	check(strcmp(view.message, "The address cannot be used.") == 0, "its message");

	/* No address at all. */
	kl_field_set(&view.address, "");
	check(hosts_view_entry(&view, &entry) == EINVAL && strcmp(view.message, "Enter an address.") == 0, "no address");

	/* Ports on their own. */
	kl_field_set(&view.address, "ok.example");
	kl_field_set(&view.port, "0");
	check(hosts_view_entry(&view, &entry) == EINVAL && view.bad == HOSTS_BAD_PORT, "port 0");
	check(strcmp(view.message, "The port must be from 1 to 65535.") == 0, "port message");
	kl_field_set(&view.port, "65536");
	check(hosts_view_entry(&view, &entry) == EINVAL, "port 65536");
	kl_field_set(&view.port, "12a");
	check(hosts_view_entry(&view, &entry) == EINVAL, "port 12a");
	kl_field_set(&view.port, "65535");
	check(hosts_view_entry(&view, &entry) == 0 && entry.port == 65535U && view.bad == 0U && view.message[0] == '\0', "port 65535");
	kl_field_set(&view.port, "");
	check(hosts_view_entry(&view, &entry) == 0 && entry.port == 3389U, "an empty port is 3389");

	/* Characters that a field cannot hold. */
	kl_field_set(&view.name, "a\nb");
	check(hosts_view_entry(&view, &entry) == EINVAL && view.bad == HOSTS_BAD_NAME, "a line break in the name");
	check(strcmp(view.message, "This text has characters that cannot be used.") == 0, "its message");
	kl_field_set(&view.name, "");
	kl_field_set(&view.user, "a\rb");
	check(hosts_view_entry(&view, &entry) == EINVAL && view.bad == HOSTS_BAD_USER, "a return in the user");
	kl_field_set(&view.user, "");
	kl_field_set(&view.domain, "a\x7f");
	check(hosts_view_entry(&view, &entry) == EINVAL && view.bad == HOSTS_BAD_DOMAIN, "DEL in the domain");
	kl_field_set(&view.domain, "");
	kl_field_set(&view.address, "a\nb");
	check(hosts_view_entry(&view, &entry) == EINVAL && view.bad == HOSTS_BAD_ADDRESS, "a line break in the address");

	/* A change to a field takes its red edge and the message back. */
	settle();
	kl_ui_set_focus(ui, 4U, 0U);
	settle();
	(void)press(KEY_A);
	check(view.bad == 0U && view.message[0] == '\0', "typing takes the message back");

	/* A long name made from a long address is cut at a character. */
	kl_field_set(&view.address, "ああああああああああああああああああああああああああああああああああああああああああああああああ.example");
	kl_field_set(&view.name, "");
	check(hosts_view_entry(&view, &entry) == 0 && strlen(entry.name) <= 127U && strlen(entry.name) % 3U == 0U, "a long name is cut whole");
}

/* A file that cannot be written: Save and Delete are off. */
static void
test_locked(
	void)
{
	static struct rdp_host_list list;
	enum hosts_action action;
	int round;

	/* A list with dropped entries, then a locked file. */
	for (round = 0; round < 2; round++) {
		list_three(&list);
		if (round == 0)
			list.dropped = 1U;

		/* Draw it. */
		view_start(&list);
		if (round == 1)
			view.locked = 1;

		/* Changed, but only Connect can be pressed. */
		kl_field_set(&view.name, "changed");
		settle();
		tab(1);
		action = press(KL_KEY_ENTER);
		check(action == HOSTS_ACTION_CONNECT && view.asking == HOSTS_ASKING_NONE, "only Connect can be pressed");
	}
}

/* A narrow window scrolls the card to the widget with the keyboard. */
static void
test_narrow(
	void)
{
	static struct rdp_host_list list;
	int index;

	/* A narrow, tall window. */
	width = 360;
	height = 640;
	list_three(&list);
	view_start(&list);
	kl_field_set(&view.name, "changed");
	settle();
	check(view.scroll.content_height > view.scroll.viewport_height, "the narrow card is taller than the window");
	tab(3);
	for (index = 0; index < 30; index++)
		(void)draw();

	/* The card moved to show them. */
	check(view.scroll.y > 0.0, "the card scrolls to the buttons");
	write_picture("en-360x640-scrolled");
	width = 940;
	height = 620;
}

/* Nothing of the password stays in a view let go. */
static void
test_release(
	void)
{
	const unsigned char *bytes;
	size_t index;

	/* Type the secret, then let the view go. */
	start_saved();
	type_secret();
	check(strcmp(view.password.text, SECRET) == 0, "the password is typed");
	kl_ui_destroy(ui);
	ui = NULL;
	hosts_view_release(&view);
	bytes = (const unsigned char *)&view.password;
	for (index = 0U; index < sizeof(view.password); index++) {
		if (bytes[index] != 0U)
			break;
	}

	/* No byte of the field is left. */
	check(index == sizeof(view.password), "the password's field is all zero");
	check(!holds_secret(&view, sizeof(view)), "no password anywhere in the view");
}
