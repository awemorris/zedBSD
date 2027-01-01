/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Works the Remote Desktop window of the saved connections on the host: the
 * window's own source with the compositor's side and the connection windows
 * stood in for, given keys as a user would give them, and its files read back.
 *
 *   rdp-hosts-window-host-test OUTDIR FONT FALLBACK
 */

#include "userland/desktop/rdp/hosts-window.c"

#include <assert.h>
#include <unistd.h>
#include <sys/stat.h>

/* The password typed, and the evdev codes of the keys pressed. */
#define SECRET		"hunter2"
#define KEY_1		2U
#define KEY_2		3U
#define KEY_A		30U
#define KEY_B		48U
#define KEY_E		18U
#define KEY_H		35U
#define KEY_N		49U
#define KEY_R		19U
#define KEY_T		20U
#define KEY_U		22U
#define KEY_TAB		15U

/* What the stand-ins saw. */
static struct {
	struct kl_window_options options;
	char title[64];
	unsigned created;
	unsigned closed;
	unsigned presented;
	size_t panels;
	struct kl_glass_panel panel[HOSTS_PANELS];
	unsigned scale;
	int see_through;
	unsigned sessions;
	int session_error;
	struct rdp_host_entry session;
} seen;

/* The one window's storage: the code under test only passes its address. */
static char window_storage;

/* The program the window belongs to, and the script's scratch directory. */
static struct rdp_app app;
static char base[512];

/* The checks that failed so far. */
static int failures;

/* The stand-in clock, in microseconds. */
static uint64_t now = 1000000U;

static void check(int ok, const char *what);
static void settle(void);
static void send(unsigned kind, uint32_t code, int pressed, int repeated, unsigned modifiers);
static void press(uint32_t key, unsigned modifiers);
static void tab(int count);
static void type_secret(void);
static int holds_secret(const void *data, size_t size);
static void folder_new(void);
static size_t file_read(char *out, size_t size);
static void entry_set(struct rdp_host_entry *entry, const char *name, const char *host);
static void save_list(const char *first, const char *second);
static void reopen(void);
static void test_open(void);
static void test_connect(void);
static void test_save(void);
static void test_delete(void);
static void test_new_and_close(void);
static void test_locked(void);

/*
 * Stands in for the window: keeps its options and title.
 */
struct kl_window *
kl_app_window_create(
	struct kl_app *kl,
	const struct kl_window_options *options)
{
	(void)kl;
	seen.created++;
	seen.options = *options;
	(void)snprintf(seen.title, sizeof(seen.title), "%s", options->title);
	return (struct kl_window *)&window_storage;
}

/*
 * Stands in for closing the window, and counts it.
 */
void
kl_window_close(
	struct kl_window *window)
{
	(void)window;
	seen.closed++;
}

/*
 * Stands in for following the scale.
 */
int
kl_window_follow_scale(
	struct kl_window *window)
{
	(void)window;
	return 0;
}

/*
 * Gives the scale the case set.
 */
unsigned
kl_window_scale(
	const struct kl_window *window)
{
	(void)window;
	return seen.scale;
}

/*
 * Stands in for the pacing.
 */
int
kl_window_set_pacing(
	struct kl_window *window,
	unsigned flags,
	unsigned max_fps)
{
	(void)window;
	(void)flags;
	(void)max_fps;
	return 0;
}

/*
 * A frame is never waited for.
 */
int
kl_window_frame_wait(
	const struct kl_window *window,
	uint64_t now_us)
{
	(void)window;
	(void)now_us;
	return 0;
}

/*
 * Gives the window's size at the case's scale.
 */
int
kl_window_present_resize(
	struct kl_window *window,
	uint32_t *width,
	uint32_t *height)
{
	(void)window;
	*width = HOSTS_WINDOW_WIDTH;
	*height = HOSTS_WINDOW_HEIGHT;
	if (seen.scale != 0U) {
		*width = HOSTS_WINDOW_WIDTH * seen.scale / KL_SCALE_BASE;
		*height = HOSTS_WINDOW_HEIGHT * seen.scale / KL_SCALE_BASE;
	}

	/* The size is the case's. */
	return 0;
}

/*
 * Gives whether the case's window is see-through.
 */
int
kl_window_see_through(
	const struct kl_window *window)
{
	(void)window;
	return seen.see_through;
}

/*
 * Keeps the panels of glass for the checks.
 */
int
kl_window_set_glass(
	struct kl_window *window,
	const struct kl_glass_panel *panels,
	size_t count)
{
	(void)window;
	seen.panels = count;
	assert(count <= HOSTS_PANELS);
	memcpy(seen.panel, panels, count * sizeof(panels[0]));
	return 0;
}

/*
 * Counts the frames shown.
 */
int
kl_window_present_parts(
	struct kl_window *window,
	const uint32_t *pixels,
	size_t stride,
	const struct kl_rect *parts,
	unsigned count)
{
	(void)window;
	(void)pixels;
	(void)stride;
	(void)parts;
	(void)count;
	seen.presented++;
	return 0;
}

/*
 * Gives the widgets a key.
 */
int
kl_ui_window_input(
	struct kl_ui *ui,
	const struct kl_window_event *event)
{
	if (event->kind == KL_WINDOW_KEY) {
		(void)kl_ui_key(ui, event->code, event->pressed, event->modifiers);
		return 1;
	}

	/* The key went to the widgets. */
	return 0;
}

/*
 * The text input is not followed.
 */
void
kl_ui_window_text(
	struct kl_ui *ui,
	struct kl_window *window)
{
	(void)ui;
	(void)window;
}

/*
 * A clock that moves on at each look.
 */
uint64_t
kl_clock_us(
	void)
{
	now += 20000U;
	return now;
}

/*
 * Stands in for a connection window: keeps its target, or fails as the case asks.
 */
int
rdp_session_window_open(
	struct rdp_app *program,
	const struct rdp_host_entry *target)
{
	(void)program;
	if (seen.session_error != 0)
		return seen.session_error;

	/* Keeps the target for the checks. */
	seen.sessions++;
	seen.session = *target;
	return 0;
}

/*
 * The light appearance.
 */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;
	return KL_APPEARANCE_LIGHT;
}

/*
 * Runs every case with the font the script names.
 */
int
main(
	int argc,
	char **argv)
{
	static struct kl_text text;

	/* The output directory and the two fonts come from the script. */
	if (argc != 4) {
		fprintf(stderr, "usage: rdp-hosts-window-host-test OUTDIR FONT FALLBACK\n");
		return 2;
	}

	/* The window's text, opened on the fonts. */
	(void)snprintf(base, sizeof(base), "%s", argv[1]);
	assert(kl_text_open(&text, argv[2], argv[3]) == 0);
	app.text = text;

	/* Each case starts on its own folder. */
	test_open();
	test_connect();
	test_save();
	test_delete();
	test_new_and_close();
	test_locked();

	/* The text goes, and the result is told. */
	kl_text_close(&app.text);
	if (failures != 0) {
		printf("rdp-hosts-window: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("rdp-hosts-window: PASS\n");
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

	/* Counts and names it. */
	printf("FAIL: %s\n", what);
	failures++;
}

/* Draws the frames that are due. */
static void
settle(
	void)
{
	int round;

	/* A few passes draw what is due. */
	for (round = 0; round < 4; round++)
		rdp_hosts_window_draw(&app);
}

/* Gives the window one input, then draws. */
static void
send(
	unsigned kind,
	uint32_t code,
	int pressed,
	int repeated,
	unsigned modifiers)
{
	struct kl_window_event event;
	struct rdp_hosts_window *w;

	/* The window, when one is open. */
	w = rdp_hosts_window_of(&app, (struct kl_window *)&window_storage);
	if (w == NULL)
		return;

	/* The event with what was given. */
	memset(&event, 0, sizeof(event));
	event.kind = kind;
	event.code = code;
	event.pressed = pressed;
	event.repeated = repeated;
	event.modifiers = modifiers;
	rdp_hosts_window_event(w, &event);
	settle();
}

/* Presses and releases a key. */
static void
press(
	uint32_t key,
	unsigned modifiers)
{
	send(KL_WINDOW_KEY, key, 1, 0, modifiers);
	send(KL_WINDOW_KEY, key, 0, 0, modifiers);
}

/* Presses Tab count times. */
static void
tab(
	int count)
{
	int index;

	/* One press each. */
	for (index = 0; index < count; index++)
		press(KEY_TAB, 0U);
}

/* Types "hunter2". */
static void
type_secret(
	void)
{
	static const uint32_t keys[] = { KEY_H, KEY_U, 49U, KEY_T, KEY_E, KEY_R, KEY_2 };
	size_t index;

	/* The password's letters and digit. */
	for (index = 0; index < sizeof(keys) / sizeof(keys[0]); index++)
		press(keys[index], 0U);
}

/* Tells whether bytes hold the password. */
static int
holds_secret(
	const void *data,
	size_t size)
{
	const char *bytes;
	size_t index;
	int differs;

	/* Looks for the password at every offset. */
	bytes = (const char *)data;
	for (index = 0; index + sizeof(SECRET) - 1U <= size; index++) {
		differs = memcmp(bytes + index, SECRET, sizeof(SECRET) - 1U);
		if (differs == 0)
			return 1;
	}

	/* Succeeded: the file is read. */
	return 0;
}

/* A new folder for the program's files. */
static void
folder_new(
	void)
{
	(void)snprintf(app.folder, sizeof(app.folder), "%s/config.XXXXXX", base);
	assert(mkdtemp(app.folder) != NULL);
}

/* Reads the connections' file. */
static size_t
file_read(
	char *out,
	size_t size)
{
	char path[1200];
	FILE *file;
	size_t length;

	/* The path in the case's folder. */
	(void)snprintf(path, sizeof(path), "%s/rdp-hosts", app.folder);
	file = fopen(path, "r");
	if (file == NULL) {
		out[0] = '\0';
		return 0;
	}

	/* The whole file, ended by a NUL. */
	length = fread(out, 1, size - 1U, file);
	out[length] = '\0';
	(void)fclose(file);
	return length;
}

/* Fills one entry. */
static void
entry_set(
	struct rdp_host_entry *entry,
	const char *name,
	const char *host)
{
	memset(entry, 0, sizeof(*entry));
	(void)snprintf(entry->name, sizeof(entry->name), "%s", name);
	(void)snprintf(entry->host_name, sizeof(entry->host_name), "%s", host);
	entry->port = 3389U;
}

/* Writes a list of one or two connections. */
static void
save_list(
	const char *first,
	const char *second)
{
	static struct rdp_host_list list;

	/* One or two entries. */
	memset(&list, 0, sizeof(list));
	entry_set(&list.entries[0], first, "one.example");
	list.count = 1U;
	if (second != NULL) {
		entry_set(&list.entries[1], second, "two.example");
		list.count = 2U;
	}

	/* The list is written as the program writes it. */
	assert(rdp_store_hosts_save(app.folder, &list) == 0);
}

/* Closes the window and opens it on the folder as it now is. */
static void
reopen(
	void)
{
	rdp_hosts_window_close(&app);
	assert(rdp_hosts_window_open(&app) == 0);
	settle();
}

/* The window's look and one-at-a-time. */
static void
test_open(
	void)
{
	folder_new();
	memset(&seen, 0, sizeof(seen));
	seen.see_through = 1;
	reopen();
	check(seen.created == 1U, "one window is made");
	assert(rdp_hosts_window_open(&app) == 0);
	check(seen.created == 1U, "a second open makes none");
	check(strcmp(seen.title, "Remote Desktop") == 0, "its title");
	check(strcmp(seen.options.application, "rdp") == 0, "its application");
	check(seen.options.width == 940U && seen.options.height == 620U, "its size");
	check(seen.options.present == KL_PRESENT_VULKAN, "it is shown through Vulkan");
	check(seen.presented > 0U, "a frame is shown");
	check(rdp_hosts_window_wait(&app) == -1, "nothing is waited for when drawn");
	check(seen.panels == 2U, "two panels of glass");
	check(seen.panel[0].x == 0 && seen.panel[0].y == 0 && seen.panel[0].width == 270 && seen.panel[0].height == 620 && seen.panel[0].radius == 16, "the list's glass");
	check(seen.panel[1].x == 282 && seen.panel[1].y == 0 && seen.panel[1].width == 658 && seen.panel[1].height == 620, "the card's glass");
	check(rdp_hosts_window_of(&app, NULL) == NULL, "another window is not it");

	/* At 150 % the glass is in pixels. */
	seen.scale = 144U;
	reopen();
	check(seen.panel[0].x == 0 && seen.panel[0].width == 405 && seen.panel[0].radius == 24, "the glass at 150 percent");
	rdp_hosts_window_close(&app);
	check(app.hosts == NULL, "closed");
}

/* Connecting passes the password once and keeps the window. */
static void
test_connect(
	void)
{
	folder_new();
	memset(&seen, 0, sizeof(seen));
	reopen();

	/* A new connection starts at its address: "ab", Tab to the password, Enter. */
	press(KEY_A, 0U);
	press(KEY_B, 0U);
	tab(4);
	type_secret();
	check(strcmp(app.hosts->view.password.text, SECRET) == 0, "the password is typed");
	press(KL_KEY_ENTER, 0U);
	check(seen.sessions == 1U, "Enter connects");
	check(strcmp(seen.session.host_name, "ab") == 0, "to the typed address");
	check(strcmp(seen.session.password, SECRET) == 0, "with the password");
	check(seen.session.width == 1280U && seen.session.height == 720U, "at the default size");
	check(!holds_secret(app.hosts, sizeof(*app.hosts)), "the password is erased here");
	check(app.hosts != NULL, "the window stays");

	/* A held Enter connects no more. */
	send(KL_WINDOW_KEY, KL_KEY_ENTER, 1, 1, 0U);
	send(KL_WINDOW_KEY, KL_KEY_ENTER, 1, 1, 0U);
	check(seen.sessions == 1U, "a held Enter connects only once");

	/* An empty password goes as it is. */
	send(KL_WINDOW_KEY, KL_KEY_ENTER, 0, 0, 0U);
	press(KL_KEY_ENTER, 0U);
	check(seen.sessions == 2U && seen.session.password[0] == '\0', "an empty password is passed");

	/* Every window in use. */
	seen.session_error = EBUSY;
	type_secret();
	press(KL_KEY_ENTER, 0U);
	check(strcmp(app.hosts->view.message, "Up to 8 connections can be open at once.") == 0, "too many connections");
	check(strcmp(app.hosts->view.password.text, SECRET) == 0, "the password stays when none opened");
	seen.session_error = ENOMEM;
	press(KL_KEY_ENTER, 0U);
	check(strncmp(app.hosts->view.message, "The connection could not be opened: ", 36) == 0, "another failure is told");
	rdp_hosts_window_abandon(&app);
	check(!holds_secret(app.hosts, sizeof(*app.hosts)), "abandon erases the password");
	rdp_hosts_window_close(&app);
}

/* Saving writes only the connection shown into the file as it is now. */
static void
test_save(
	void)
{
	static struct rdp_host_list file;
	static char bytes[65536];
	int index;
	char name[16];

	/* A fresh folder and nothing seen yet. */
	folder_new();
	memset(&seen, 0, sizeof(seen));
	reopen();

	/* A new one: address, password, then Save (Tab from the password). */
	press(KEY_A, 0U);
	tab(4);
	type_secret();
	tab(1);
	press(KL_KEY_ENTER, 0U);
	assert(rdp_store_hosts_load(app.folder, &file) == 0);
	check(file.count == 1U && strcmp(file.entries[0].host_name, "a") == 0, "the new one is written");
	(void)file_read(bytes, sizeof(bytes));
	check(!holds_secret(bytes, strlen(bytes)), "no password in the file");
	check(app.hosts->view.selected == 0, "and shown");
	check(seen.sessions == 0U, "saving does not connect");

	/* Another program adds one; the edit keeps it. */
	save_list("first", NULL);
	reopen();
	save_list("first", "added");
	kl_field_set(&app.hosts->view.name, "renamed");
	hosts_act(app.hosts, HOSTS_ACTION_SAVE);
	assert(rdp_store_hosts_load(app.folder, &file) == 0);
	check(file.count == 2U && strcmp(file.entries[0].name, "renamed") == 0 && strcmp(file.entries[1].name, "added") == 0, "the other change is kept");

	/* One that is gone from the file is added again. */
	save_list("first", NULL);
	reopen();
	save_list("other", NULL);
	kl_field_set(&app.hosts->view.name, "mine");
	hosts_act(app.hosts, HOSTS_ACTION_SAVE);
	assert(rdp_store_hosts_load(app.folder, &file) == 0);
	check(file.count == 2U && strcmp(file.entries[0].name, "other") == 0 && strcmp(file.entries[1].name, "mine") == 0, "a gone one is added");
	check(app.hosts->view.selected == 1, "and shown");

	/* A file with no room left. */
	memset(&file, 0, sizeof(file));
	for (index = 0; index < (int)RDP_HOSTS_MAX; index++) {
		(void)snprintf(name, sizeof(name), "h%d", index);
		entry_set(&file.entries[index], name, name);
	}

	/* As many entries as the file holds. */
	file.count = RDP_HOSTS_MAX;
	assert(rdp_store_hosts_save(app.folder, &file) == 0);
	reopen();
	press(KEY_N, KL_MOD_CTRL);
	press(KEY_A, 0U);
	hosts_act(app.hosts, HOSTS_ACTION_SAVE);
	check(strcmp(app.hosts->view.message, "The list of connections is full.") == 0, "a full list is told");
	assert(rdp_store_hosts_load(app.folder, &file) == 0);
	check(file.count == RDP_HOSTS_MAX, "and the file is as it was");
	rdp_hosts_window_close(&app);
}

/* Deleting takes the connection shown out of the file as it is now. */
static void
test_delete(
	void)
{
	static struct rdp_host_list file;

	/* A fresh folder and two connections. */
	folder_new();
	memset(&seen, 0, sizeof(seen));
	save_list("first", "second");
	reopen();
	hosts_act(app.hosts, HOSTS_ACTION_DELETE);
	assert(rdp_store_hosts_load(app.folder, &file) == 0);
	check(file.count == 1U && strcmp(file.entries[0].name, "second") == 0, "the one shown is deleted");
	check(app.hosts->view.list.count == 1U && strcmp(app.hosts->view.name.text, "second") == 0, "the next is shown");

	/* One already gone is only dropped from the list. */
	save_list("third", NULL);
	hosts_act(app.hosts, HOSTS_ACTION_DELETE);
	assert(rdp_store_hosts_load(app.folder, &file) == 0);
	check(file.count == 1U && strcmp(file.entries[0].name, "third") == 0, "nothing else is deleted");
	check(strcmp(app.hosts->view.name.text, "third") == 0, "the file's list is shown");
	rdp_hosts_window_close(&app);
}

/* Ctrl+N, the question's keys, and closing. */
static void
test_new_and_close(
	void)
{
	static struct rdp_host_list file;

	/* A fresh folder and two connections. */
	folder_new();
	memset(&seen, 0, sizeof(seen));
	save_list("first", "second");
	reopen();
	check(app.hosts->view.selected == 0, "the first is shown");
	press(KEY_N, KL_MOD_CTRL);
	check(app.hosts->view.selected == -1, "Ctrl+N starts a new one");
	press(KEY_A, 0U);
	check(strcmp(app.hosts->view.address.text, "a") == 0, "with the keyboard on the address");

	/* With changes, Ctrl+N asks; a held key answers nothing. */
	press(KEY_N, KL_MOD_CTRL);
	check(app.hosts->view.asking == HOSTS_ASKING_NONE, "Ctrl+N on a new one keeps it");
	send(KL_WINDOW_CLOSE, 0U, 0, 0, 0U);
	check(app.hosts != NULL && app.hosts->view.asking == HOSTS_ASKING_UNSAVED, "closing asks");
	send(KL_WINDOW_KEY, KL_KEY_ENTER, 1, 1, 0U);
	press(KEY_N, KL_MOD_CTRL);
	check(app.hosts != NULL && app.hosts->view.asking == HOSTS_ASKING_UNSAVED, "held Enter and Ctrl+N leave the question");
	rdp_hosts_window_close(&app);

	/* Without changes the window closes at once. */
	seen.closed = 0U;
	reopen();
	seen.closed = 0U;
	send(KL_WINDOW_CLOSE, 0U, 0, 0, 0U);
	check(app.hosts == NULL && seen.closed == 1U, "a close closes");

	/* Saving from the close confirmation writes the change and closes the window. */
	seen.closed = 0U;
	reopen();
	seen.closed = 0U;
	kl_field_set(&app.hosts->view.name, "saved-on-close");
	send(KL_WINDOW_CLOSE, 0U, 0, 0, 0U);
	check(app.hosts != NULL && app.hosts->view.asking == HOSTS_ASKING_UNSAVED, "close asks after edit");
	press(KL_KEY_ENTER, 0U);
	check(app.hosts == NULL && seen.closed == 1U, "save from close closes the window");
	assert(rdp_store_hosts_load(app.folder, &file) == 0);
	check(file.count == 2U && strcmp(file.entries[0].name, "saved-on-close") == 0, "save from close writes the edit");
}

/* A file that cannot be read or holds too many is never written. */
static void
test_locked(
	void)
{
	static char before[65536];
	static char after[65536];
	static struct rdp_host_list file;
	char path[1200];
	FILE *out;
	int index;

	/* A directory in the file's place cannot be read. */
	folder_new();
	memset(&seen, 0, sizeof(seen));
	(void)snprintf(path, sizeof(path), "%s/rdp-hosts", app.folder);
	assert(mkdir(path, 0700) == 0);
	reopen();
	check(app.hosts->view.locked == 1, "an unreadable file locks");
	check(strncmp(app.hosts->view.message, "The connections could not be read: ", 35) == 0, "and says so");
	press(KEY_A, 0U);
	press(KL_KEY_ENTER, 0U);
	check(seen.sessions == 1U, "connecting still works");

	/* A file of more connections than the window holds. */
	folder_new();
	(void)snprintf(path, sizeof(path), "%s/rdp-hosts", app.folder);
	out = fopen(path, "w");
	assert(out != NULL);
	for (index = 0; index <= (int)RDP_HOSTS_MAX; index++)
		(void)fprintf(out, "Host h%d\n    HostName h%d.example\n", index, index);

	/* The file is closed before the window reads it. */
	(void)fclose(out);
	reopen();
	check(app.hosts->view.locked == 1 && strncmp(app.hosts->view.message, "The list has more connections", 29) == 0, "too many lock");
	(void)file_read(before, sizeof(before));
	hosts_act(app.hosts, HOSTS_ACTION_DELETE);
	kl_field_set(&app.hosts->view.name, "x");
	hosts_act(app.hosts, HOSTS_ACTION_SAVE);
	(void)file_read(after, sizeof(after));
	check(strcmp(before, after) == 0, "the file is not written");

	/* The file turning unreadable after the window opened. */
	folder_new();
	save_list("first", NULL);
	reopen();
	(void)snprintf(path, sizeof(path), "%s/rdp-hosts", app.folder);
	out = fopen(path, "w");
	assert(out != NULL);
	for (index = 0; index <= (int)RDP_HOSTS_MAX; index++)
		(void)fprintf(out, "Host h%d\n    HostName h%d.example\n", index, index);

	/* The file is closed before the delete reads it. */
	(void)fclose(out);
	hosts_act(app.hosts, HOSTS_ACTION_DELETE);
	check(app.hosts->view.locked == 1, "found too many at writing");
	assert(rdp_store_hosts_load(app.folder, &file) == 0);
	check(file.dropped != 0U, "and left alone");
	rdp_hosts_window_close(&app);
}
