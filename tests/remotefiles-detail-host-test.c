/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Works the list and the details of Remote Files' window as a user would, with
 * the daemon's client faked: every state of a server and what stands without
 * one, the words of each reason, long names, a list that changes under the
 * user, and the ways of disconnecting and removing with the requests they
 * leave.  The buttons, the switches and the text drawn are read through the
 * linker's --wrap.  Pictures of the states are left in OUTDIR.
 *
 *   remotefiles-detail-host-test OUTDIR FONT FALLBACK
 */

#include "tests/remotefiles-client-fake.h"
#include "userland/desktop/remotefiles/act.h"
#include "userland/desktop/remotefiles/view.h"
#include "userland/desktop/remotefiles/view-text.h"
#include "userland/desktop/remotefiles/words.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIDEST		1600
#define TALLEST		900
#define DRAWN_ROOM	16384
#define BUTTONS_MOST	32
#define SWITCHES_MOST	4

#define ALPHA		"00000000000000a1"
#define BETA		"00000000000000b1"

enum look {
	LOOK_LIGHT,
	LOOK_DARK,
	LOOK_GLASS
};

/* A button or a switch of the last frame. */
struct seen_button {
	char label[64];
	struct kl_rect rect;
	unsigned flags;
};

struct seen_switch {
	int x;
	int y;
	int on;
	unsigned flags;
};

void keiui_theme_set(unsigned appearance, unsigned accent);
unsigned kl_appearance_get(const struct kl_appearance *appearance);

int __real_kl_button(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *rect, const char *label, unsigned flags);
int __real_keiui_button(struct kl_ui *ui, const struct kl_style *style, uint32_t id, uint32_t index, const struct kl_rect *rect, const char *label, unsigned flags);
int __real_kl_switch(struct kl_ui *ui, const struct kl_style *style, uint32_t id, int x, int y, int *on, unsigned flags);
int __real_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __real_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);

static struct kl_text text;
static struct kl_ui *ui;
static struct kl_canvas canvas;
static struct kl_style style;
static uint32_t pixels[WIDEST * TALLEST];
static struct rf_view *view;
static struct rf_act *act;
static const char *out_dir;
static int failures;
static int width = 860;
static int height = TALLEST;
static unsigned appearance = KL_APPEARANCE_LIGHT;
static uint64_t now = 1000000U;

static struct seen_button buttons[BUTTONS_MOST];
static size_t button_count;
static struct seen_switch switches[SWITCHES_MOST];
static size_t switch_count;
static char drawn[DRAWN_ROOM];
static int tracked_y;
static const char *tracked;
static char launched[256];

unsigned
kl_appearance_get(const struct kl_appearance *told)
{
	(void)told;
	return appearance;
}

int
kl_launch(struct kl_app *app, const struct kl_launch_options *options)
{
	(void)app;
	(void)snprintf(launched, sizeof(launched), "%s %s", options->argv[0], options->argv[1]);
	return 0;
}

/* Keeps a button of the frame. */
static void
note_button(const struct kl_rect *rect, const char *label, unsigned flags)
{
	if (button_count >= BUTTONS_MOST)
		return;
	(void)snprintf(buttons[button_count].label, sizeof(buttons[0].label), "%s", label);
	buttons[button_count].rect = *rect;
	buttons[button_count].flags = flags;
	button_count++;
}

/* Keeps a text of the frame, spaces left out so that wrapped lines join. */
static void
note_text(const char *string, size_t length, int baseline)
{
	size_t used;
	size_t index;

	used = strlen(drawn);
	for (index = 0U; index < length && string[index] != '\0' && used + 2U < sizeof(drawn); index++) {
		if (string[index] != ' ')
			drawn[used++] = string[index];
	}
	drawn[used++] = '|';
	drawn[used] = '\0';
	if (tracked != NULL && strncmp(string, tracked, strlen(tracked)) == 0 && length >= strlen(tracked))
		tracked_y = baseline;
}

int
__wrap_kl_button(struct kl_ui *given, const struct kl_style *look, uint32_t id, const struct kl_rect *rect, const char *label, unsigned flags)
{
	note_button(rect, label, flags);
	return __real_kl_button(given, look, id, rect, label, flags);
}

int
__wrap_keiui_button(struct kl_ui *given, const struct kl_style *look, uint32_t id, uint32_t index, const struct kl_rect *rect, const char *label, unsigned flags)
{
	note_button(rect, label, flags);
	return __real_keiui_button(given, look, id, index, rect, label, flags);
}

int
__wrap_kl_switch(struct kl_ui *given, const struct kl_style *look, uint32_t id, int x, int y, int *on, unsigned flags)
{
	if (switch_count < SWITCHES_MOST) {
		switches[switch_count].x = x;
		switches[switch_count].y = y;
		switches[switch_count].on = *on;
		switches[switch_count].flags = flags;
		switch_count++;
	}
	return __real_kl_switch(given, look, id, x, y, on, flags);
}

int
__wrap_kl_text_draw(struct kl_text *faces, struct kl_canvas *on, int x, int baseline, const char *string, size_t length, unsigned size, int bold, kl_color color)
{
	note_text(string, length, baseline);
	return __real_kl_text_draw(faces, on, x, baseline, string, length, size, bold, color);
}

int
__wrap_kl_text_draw_fit(struct kl_text *faces, struct kl_canvas *on, int x, int baseline, const char *string, unsigned size, int bold, int room, kl_color color)
{
	note_text(string, strlen(string), baseline);
	return __real_kl_text_draw_fit(faces, on, x, baseline, string, size, bold, room, color);
}

static void
check(int ok, const char *what)
{
	if (ok)
		return;
	printf("FAIL: %s\n", what);
	failures++;
}

/* Tells whether the last frame drew a text, its spaces aside. */
static int
shows(const char *wanted)
{
	char squeezed[2048];
	char joined[DRAWN_ROOM];
	size_t used;
	size_t index;
	size_t at;

	used = 0U;
	for (index = 0U; wanted[index] != '\0' && used + 1U < sizeof(squeezed); index++) {
		if (wanted[index] != ' ')
			squeezed[used++] = wanted[index];
	}
	squeezed[used] = '\0';

	/* The lines of one text join across the marks between them. */
	at = 0U;
	for (index = 0U; drawn[index] != '\0'; index++) {
		if (drawn[index] != '|')
			joined[at++] = drawn[index];
	}
	joined[at] = '\0';
	return strstr(joined, squeezed) != NULL;
}

/* The button of a label drawn last, which is the one on top (a question's lies over the details). */
static struct seen_button *
button(const char *label)
{
	size_t index;

	for (index = button_count; index > 0U; index--) {
		if (strcmp(buttons[index - 1U].label, label) == 0)
			return &buttons[index - 1U];
	}
	return NULL;
}

/* Draws one frame and carries out what was chosen, as the window does. */
static void
draw(void)
{
	struct rf_draw frame;
	struct rf_view_wish wish;
	enum rf_view_asking asked;
	char id[RF_SERVER_ID_SIZE];

	kl_canvas_release(&canvas);
	assert(kl_canvas_init(&canvas, pixels, (size_t)width, width, height) == 0);
	style.canvas = &canvas;
	now += 20000U;
	button_count = 0U;
	switch_count = 0U;
	drawn[0] = '\0';
	memset(&frame, 0, sizeof(frame));
	frame.ui = ui;
	frame.style = &style;
	frame.now_us = now;
	rf_view_draw(view, &frame, fake_rf_client(), width, height, &wish);
	rf_act_do(act, view, fake_rf_client(), &wish, NULL);
	if (rf_view_agreed(view, &asked, id))
		rf_act_sure(act, view, fake_rf_client(), asked, id);
}

static void
settle(void)
{
	draw();
	draw();
	draw();
}

/* A click after a pause, then the frames that answer it. */
static void
click(int x, int y)
{
	now += 1000000U;
	(void)kl_ui_pointer_motion(ui, x, y);
	(void)kl_ui_pointer_button(ui, 1, now);
	(void)kl_ui_pointer_button(ui, 0, now);
	draw();
	settle();
}

/* Clicks the button of a label in the last frame; 0 when it is not there. */
static int
press(const char *label)
{
	struct seen_button *found;

	found = button(label);
	if (found == NULL) {
		printf("note: no button %s\n", label);
		return 0;
	}
	click(found->rect.x + found->rect.width / 2, found->rect.y + found->rect.height / 2);
	return 1;
}

/* The daemon's answer to a request, the last one when back is 1. */
static void
answer_back(uint32_t back, int error, uint32_t busy)
{
	struct rf_client_result *result;

	result = &fake_client.results[fake_client.result_count++];
	memset(result, 0, sizeof(*result));
	result->ticket = fake_client.next_ticket - back;
	result->error = error;
	result->busy = busy;
	rf_act_step(act, view, fake_rf_client(), RF_CLIENT_CHANGED_RESULTS);
	settle();
}

static void
answer(int error, uint32_t busy)
{
	answer_back(1U, error, busy);
}

static void
step(void)
{
	rf_act_step(act, view, fake_rf_client(), RF_CLIENT_CHANGED_SERVERS);
	settle();
}

/* The last request made, or "". */
static const char *
last_request(void)
{
	if (fake_client.request_count == 0U)
		return "";
	return fake_client.requests[fake_client.request_count - 1U];
}

static void
start(int new_width, int new_height, enum look look)
{
	if (ui != NULL) {
		kl_ui_destroy(ui);
		rf_view_close(view);
		rf_act_close(act);
	}
	width = new_width;
	height = new_height;
	appearance = KL_APPEARANCE_LIGHT;
	if (look == LOOK_DARK)
		appearance = KL_APPEARANCE_DARK;
	keiui_theme_set(appearance, 0U);
	style.theme = kl_theme_default();
	style.text = &text;
	style.glass = look == LOOK_GLASS;
	ui = kl_ui_create();
	assert(ui != NULL);
	assert(rf_view_open(&view) == 0);
	assert(rf_act_open(NULL, &act) == 0);
	launched[0] = '\0';
	rf_view_show_waiting(view, fake_rf_client());
	settle();
}

static void
write_picture(const char *name)
{
	char path[2048];
	FILE *file;
	uint32_t pixel;
	uint32_t alpha;
	uint32_t value;
	int shift;
	int x;
	int y;

	(void)snprintf(path, sizeof(path), "%s/%s.ppm", out_dir, name);
	file = fopen(path, "wb");
	assert(file != NULL);
	fprintf(file, "P6\n%d %d\n255\n", width, height);
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			pixel = pixels[y * width + x];
			alpha = pixel >> 24;
			for (shift = 16; shift >= 0; shift -= 8) {
				value = ((pixel >> shift) & 0xffU) + (((0x5a7a9aU >> shift) & 0xffU) * (255U - alpha)) / 255U;
				if (value > 255U)
					value = 255U;
				fputc((int)value, file);
			}
		}
	}
	assert(fclose(file) == 0);
}

/* One server of a phase, with what the daemon tells of it. */
static struct rf_client_server *
one(const char *phase, const char *error)
{
	struct rf_client_server *server;

	fake_reset();
	server = fake_server(ALPHA, "nas", phase, error);
	(void)snprintf(server->entry.place.host, sizeof(server->entry.place.host), "nas");
	(void)snprintf(server->entry.place.user, sizeof(server->entry.place.user), "awe");
	(void)snprintf(server->entry.place.folder, sizeof(server->entry.place.folder), "/data");
	server->entry.automatic = 1;
	server->entry.remember = 1;
	if (strcmp(phase, "connected") == 0) {
		(void)snprintf(server->now.path, sizeof(server->now.path), "%s/Servers/nas", getenv("HOME") != NULL ? getenv("HOME") : "/home/user");
		server->now.total = 2000000000000ULL;
		server->now.left = 412000000000ULL;
	}
	return server;
}

/* Every row of the state table: the words, the buttons and the card. */
static void
test_states(void)
{
	struct rf_client_server *server;

	(void)one("off", "");
	start(860, TALLEST, LOOK_LIGHT);
	check(shows("Not connected") && button("Connect") != NULL && button("Disconnect") == NULL, "off");
	check(button("Edit") != NULL && (button("Edit")->flags & KL_BUTTON_DISABLED) == 0U, "off: Edit on");
	check(button("Remove") != NULL && !shows("Disconnect first"), "off: Remove");
	check(shows("sftp://awe@nas/data") && shows("~/Servers/nas") && !shows("Free Space"), "off: places");
	check(shows("The files can be read, but not changed.") && !shows("Details"), "off: read only");
	check(press("Connect") && strcmp(last_request(), "connect " ALPHA " 0") == 0, "off: Connect asks");

	(void)one("failed", "canceled");
	start(860, TALLEST, LOOK_LIGHT);
	check(shows("Not connected") && !shows("Could not connect") && button("Connect") != NULL, "canceled");

	(void)one("connecting", "");
	start(860, TALLEST, LOOK_LIGHT);
	check(shows("Connecting...") && button("Cancel") != NULL && button("Connect") == NULL, "connecting");
	check(press("Cancel") && strcmp(last_request(), "disconnect " ALPHA " now") == 0, "connecting: Cancel gives up");

	(void)one("connected", "");
	start(860, TALLEST, LOOK_LIGHT);
	check(shows("Connected") && button("Open in Files") != NULL && button("Disconnect") != NULL, "connected");
	check((button("Open in Files")->flags & KL_BUTTON_PRIMARY) != 0U, "connected: the main button");
	check(button("Edit") != NULL && (button("Edit")->flags & KL_BUTTON_DISABLED) != 0U, "connected: Edit off");
	check(shows("Disconnect first to change the address or the name."), "connected: why");
	check(shows("Free Space") && shows("412.0 GB free of 2.0 TB") && shows("~/Servers/nas"), "connected: space");
	check(press("Open in Files") && strstr(launched, "/usr/bin/files ") == launched && strstr(launched, "/Servers/nas") != NULL, "connected: opens Files");

	server = one("offline", "route");
	(void)snprintf(server->now.detail, sizeof(server->now.detail), "No route to host");
	start(860, TALLEST, LOOK_LIGHT);
	check(shows("Offline") && shows("\"nas\" cannot be reached. Check the network.") && shows("Trying again by itself."), "offline: card");
	check(button("Try Again") != NULL && button("Disconnect") != NULL && button("Details") != NULL, "offline: buttons");
	check(!shows("No route to host") && press("Details") && shows("No route to host"), "offline: Details opens");
	check(press("Details") && !shows("No route to host"), "offline: Details closes");
	check(press("Try Again") && strcmp(last_request(), "connect " ALPHA " 0") == 0, "offline: Try Again");

	(void)one("question", "");
	start(860, TALLEST, LOOK_LIGHT);
	check(shows("Needs an answer") && button("Connect") != NULL, "question without one");

	server = one("failed", "password");
	(void)snprintf(server->now.detail, sizeof(server->now.detail), "password: access denied");
	start(860, TALLEST, LOOK_LIGHT);
	check(shows("Could not connect") && shows("The user name or the password is not right."), "failed: reason");
	check(press("Details") && shows("access denied") && !shows("password: access"), "failed: the head word goes");

	(void)one("failed", "guest");
	start(860, TALLEST, LOOK_LIGHT);
	check(shows("nas does not know the name \"awe\", but it lets guests in.") && button("Details") == NULL, "failed: guest, no words to open");
}

/* Without a server, and with a daemon that is not there. */
static void
test_without(void)
{
	fake_reset();
	start(860, TALLEST, LOOK_LIGHT);
	check(shows("No servers yet") && shows("Add a server to open its files like a folder of this computer."), "none");
	check(button("Add Server") != NULL && fake_client.request_count == 0U, "none: nothing is asked of the daemon");
	click(button("Add Server")->rect.x + 10, button("Add Server")->rect.y + 10);
	check(shows("New Server"), "none: Add Server opens the form");

	(void)one("off", "");
	fake_client.state = RF_CLIENT_STARTING;
	start(860, TALLEST, LOOK_LIGHT);
	check(shows("Starting...") && shows("nas"), "starting: words, the list kept");
	check(button("Connect") != NULL && (button("Connect")->flags & KL_BUTTON_DISABLED) != 0U, "starting: grey");
	(void)press("Connect");
	check(fake_client.request_count == 0U, "starting: a grey button asks nothing");

	(void)one("off", "");
	fake_client.state = RF_CLIENT_ABSENT;
	start(860, TALLEST, LOOK_LIGHT);
	check(shows("Remote Files did not start.") && button("Try Again") != NULL && button("Connect") == NULL, "absent");
	check(press("Try Again") && strcmp(last_request(), "need") == 0, "absent: Try Again");

	/* A narrow window shows the list alone, which says why too. */
	start(340, TALLEST, LOOK_LIGHT);
	check(button("Try Again") == NULL && shows("Remote Files did not start."), "absent, narrow: the list says why");

	fake_reset();
	fake_client.broken = 1;
	start(860, TALLEST, LOOK_LIGHT);
	check(shows("The list of servers cannot be read, so it is left as it is."), "broken");
	check(button("Add Server") != NULL && (button("Add Server")->flags & KL_BUTTON_DISABLED) != 0U, "broken: grey");
}

/* Every word's sentence, filled. */
static void
word_is(const char *scheme, const char *word, const char *wanted)
{
	struct rf_registration entry;
	char said[512];

	memset(&entry, 0, sizeof(entry));
	(void)snprintf(entry.name, sizeof(entry.name), "Work");
	(void)snprintf(entry.place.scheme, sizeof(entry.place.scheme), "%s", scheme);
	(void)snprintf(entry.place.host, sizeof(entry.place.host), "h.example");
	(void)snprintf(entry.place.place, sizeof(entry.place.place), "Photos");
	(void)snprintf(entry.place.user, sizeof(entry.place.user), "ann");
	rf_word_say(word, &entry, said, sizeof(said));
	if (strcmp(said, wanted) != 0)
		printf("note: %s: %s\n", word, said);
	check(strcmp(said, wanted) == 0, word);
}

static void
test_words(void)
{
	struct rf_registration entry;
	char said[512];

	word_is("sftp", "name", "The server \"h.example\" could not be found.");
	word_is("sftp", "refused", "\"h.example\" does not accept connections on port 22.");
	word_is("smb", "refused", "\"h.example\" does not accept connections on port 445.");
	word_is("sftp", "route", "\"h.example\" cannot be reached. Check the network.");
	word_is("sftp", "slow", "\"h.example\" is not answering.");
	word_is("sftp", "password", "The user name or the password is not right.");
	word_is("sftp", "method", "\"h.example\" does not offer a way to sign in that this computer knows.");
	word_is("sftp", "key-changed", "The key of \"h.example\" is not the one seen before. Someone may be posing as it, or it was set up again.");
	word_is("smb", "share", "\"h.example\" has no shared folder named \"Photos\".");
	word_is("sftp", "version", "\"h.example\" and this computer have no way to connect in common.");
	word_is("smb", "version", "\"h.example\" is too old. SMB 2.1 or later is needed.");
	word_is("sftp", "folder", "The folder is not there.");
	word_is("smb", "guest", "h.example does not know the name \"ann\", but it lets guests in.");
	word_is("sftp", "access", "The server does not let you open this folder.");
	word_is("sftp", "occupied", "\"~/Servers/Work\" is not empty, so the server cannot be shown there.");
	word_is("sftp", "many", "Too many servers are connected already.");
	word_is("sftp", "no-files", "\"h.example\" does not offer its files over SFTP.");
	word_is("smb", "no-files", "The connection did not work.");
	word_is("sftp", "lost", "The connection to \"h.example\" ended.");
	word_is("sftp", "mount", "The server could not be shown as a folder.");
	word_is("sftp", "nothing-known", "The connection did not work.");

	/* A guest without a user is the desktop's. */
	memset(&entry, 0, sizeof(entry));
	(void)snprintf(entry.place.scheme, sizeof(entry.place.scheme), "smb");
	(void)snprintf(entry.place.host, sizeof(entry.place.host), "h");
	assert(setenv("USER", "bob", 1) == 0);
	rf_word_say("guest", &entry, said, sizeof(said));
	check(strcmp(said, "h does not know the name \"bob\", but it lets guests in.") == 0, "guest without a user");

	/* The sizes. */
	rf_text_size(0U, said, sizeof(said));
	check(strcmp(said, "0.0 KB") == 0, "size 0");
	rf_text_size(1500U, said, sizeof(said));
	check(strcmp(said, "1.5 KB") == 0, "size 1500");
	rf_text_size(999999U, said, sizeof(said));
	check(strcmp(said, "1000.0 KB") == 0, "size 999999");
	rf_text_size(412000000000ULL, said, sizeof(said));
	check(strcmp(said, "412.0 GB") == 0, "size 412 GB");
	rf_text_size(5000000000000000ULL, said, sizeof(said));
	check(strcmp(said, "5000.0 TB") == 0, "size beyond TB");
}

/* A name and server's words of the longest length. */
static void
test_long(void)
{
	struct rf_client_server *server;
	char long_name[256];
	size_t index;

	memset(long_name, 'n', sizeof(long_name) - 1U);
	long_name[sizeof(long_name) - 1U] = '\0';
	server = one("failed", "access");
	(void)snprintf(server->entry.name, sizeof(server->entry.name), "%s", long_name);
	for (index = 0U; index + 1U < sizeof(server->now.detail); index++)
		server->now.detail[index] = (char)('a' + (int)(index % 26U));
	start(340, 560, LOOK_LIGHT);
	click(20, 20 + 40);
	rf_view_show(view, ALPHA);
	settle();
	check(shows("The server does not let you open this folder."), "long: the reason");
	(void)press("Details");
	check(shows("abcdefghij"), "long: the words are drawn");
	write_picture("detail-340-long");
}

/* The list changes a hundred times: the choice and the scroll stay. */
static void
test_churn(void)
{
	struct rf_client_server held;
	char id[RF_SERVER_ID_SIZE];
	char name[32];
	int index;
	int first_y;
	int turn;
	int moved;

	fake_reset();
	for (index = 0; index < 20; index++) {
		(void)snprintf(id, sizeof(id), "00000000000000%02x", 0x10 + index);
		(void)snprintf(name, sizeof(name), "server%02d", index);
		(void)fake_server(id, name, "off", "");
	}
	start(860, 420, LOOK_LIGHT);

	/* The list is scrolled, and a row chosen. */
	(void)kl_ui_pointer_motion(ui, 100, 200);
	(void)kl_ui_axis(ui, &(struct kl_window_event){ .kind = KL_WINDOW_AXIS, .dy = 300.0, .x = 100.0, .y = 200.0, .time_us = now, .arrival_us = now });
	for (index = 0; index < 60; index++) {
		now += 16000U;
		draw();
	}
	rf_view_show(view, "000000000000001a");
	settle();
	check(!shows("server00"), "the list is scrolled");

	/* A row that is not the chosen one, whose name the details do not repeat. */
	tracked = "server08";
	tracked_y = -1;
	draw();
	first_y = tracked_y;
	check(first_y > 0, "the watched row is drawn");

	moved = 0;
	for (turn = 0; turn < 100; turn++) {
		held = fake_client.servers[0];
		memmove(&fake_client.servers[0], &fake_client.servers[1], (fake_client.server_count - 1U) * sizeof(held));
		fake_client.servers[fake_client.server_count - 1U] = held;
		tracked_y = -1;
		draw();
		if (tracked_y != first_y)
			moved++;
	}
	tracked = NULL;
	check(moved == 0, "the row does not move while the list changes");
	check(press("Connect") && strcmp(last_request(), "connect 000000000000001a 0") == 0, "the chosen one stays chosen");
}

/* The switches ask to save, show the new value, and go back on a failure. */
static void
test_switches(void)
{
	(void)one("off", "");
	start(860, TALLEST, LOOK_LIGHT);
	check(switch_count == 2U && switches[0].on == 1 && switches[1].on == 1, "two switches on");
	click(switches[0].x + 10, switches[0].y + 10);
	check(strcmp(last_request(), "save " ALPHA " auto=0 remember=1") == 0, "the first switch asks");
	check(switch_count == 2U && switches[0].on == 0 && switches[1].on == 1, "it shows the new value");
	click(switches[1].x + 10, switches[1].y + 10);
	check(strcmp(last_request(), "save " ALPHA " auto=0 remember=0") == 0, "the second keeps the first");
	answer(EIO, 0U);
	check(switches[0].on == 1 && switches[1].on == 1, "a failure takes the values back");
	check(shows("It could not be done:"), "and is said");
	click(switches[0].x + 10, switches[0].y + 10);
	fake_client.servers[0].entry.automatic = 0;
	step();
	check(switches[0].on == 0, "the list's value stands once it comes");
}

/* Disconnecting, with and without files open. */
static void
test_disconnect(void)
{
	(void)one("connected", "");
	start(860, TALLEST, LOOK_LIGHT);
	check(press("Disconnect") && strcmp(last_request(), "disconnect " ALPHA " ask") == 0, "Disconnect asks first");
	answer(0, 0U);
	check(!shows("Disconnect nas?"), "nothing open: no question");

	(void)one("connected", "");
	start(860, TALLEST, LOOK_LIGHT);
	(void)press("Disconnect");
	answer(0, 2U);
	check(shows("Disconnect nas?") && shows("2 files are open. The programs that use them will get errors."), "busy: asked");
	write_picture("detail-860-busy");
	check(press("Cancel") && fake_client.request_count == 1U, "busy: Cancel keeps it");

	(void)press("Disconnect");
	answer(0, 1U);
	check(shows("1 file is open. The program that uses it will get errors."), "busy: the singular");
	check(press("Disconnect Anyway") && strcmp(last_request(), "disconnect " ALPHA " now") == 0, "busy: Anyway");

	(void)one("connected", "");
	start(860, TALLEST, LOOK_LIGHT);
	(void)press("Disconnect");
	answer(EALREADY, 0U);
	check(!shows("It could not be done:") && fake_client.request_count == 1U, "one already under way is quiet");

	(void)press("Disconnect");
	fake_server_drop(ALPHA);
	answer(0, 3U);
	check(!shows("Disconnect nas?"), "a server gone meanwhile asks nothing");
}

/* Removing: asked, disconnected when shown here, then removed. */
static void
test_remove(void)
{
	(void)one("off", "");
	start(860, TALLEST, LOOK_LIGHT);
	check(press("Remove") && shows("Remove nas?") && shows("The files on the server stay as they are."), "Remove asks");
	write_picture("detail-860-remove");
	check(press("Cancel") && fake_client.request_count == 0U, "Cancel removes nothing");
	(void)press("Remove");
	check(press("Remove") && fake_client.request_count == 1U && strcmp(last_request(), "remove " ALPHA " 0") == 0, "an off one is removed");

	/* A connected one goes through a disconnection, and waits until it is gone from here. */
	(void)one("connected", "");
	start(860, TALLEST, LOOK_LIGHT);
	(void)press("Remove");
	(void)press("Remove");
	check(fake_client.request_count == 1U && strcmp(last_request(), "disconnect " ALPHA " ask") == 0, "connected: disconnect first");
	answer(0, 0U);
	check(fake_client.request_count == 1U, "still shown here: not removed yet");
	fake_client.servers[0].now.path[0] = '\0';
	(void)snprintf(fake_client.servers[0].now.phase, sizeof(fake_client.servers[0].now.phase), "off");
	step();
	check(fake_client.request_count == 2U && strcmp(last_request(), "remove " ALPHA " 0") == 0, "then removed");
	step();
	check(fake_client.request_count == 2U, "once");

	/* Files open: asked, ended now, then removed. */
	(void)one("connected", "");
	start(860, TALLEST, LOOK_LIGHT);
	(void)press("Remove");
	(void)press("Remove");
	answer(0, 4U);
	check(shows("Disconnect nas?"), "remove: busy asks");
	(void)press("Disconnect Anyway");
	check(strcmp(last_request(), "disconnect " ALPHA " now") == 0, "remove: now");
	fake_client.servers[0].now.path[0] = '\0';
	(void)snprintf(fake_client.servers[0].now.phase, sizeof(fake_client.servers[0].now.phase), "off");
	answer(0, 0U);
	check(strcmp(last_request(), "remove " ALPHA " 0") == 0 && fake_client.request_count == 3U, "remove: after now");

	/* A removal while a disconnection is under way goes on with that one. */
	(void)one("connected", "");
	start(860, TALLEST, LOOK_LIGHT);
	(void)press("Disconnect");
	(void)press("Remove");
	(void)press("Remove");
	answer(EALREADY, 0U);
	check(fake_client.request_count == 2U && !shows("It could not be done:"), "EALREADY is quiet");
	fake_client.servers[0].now.path[0] = '\0';
	(void)snprintf(fake_client.servers[0].now.phase, sizeof(fake_client.servers[0].now.phase), "off");
	answer_back(2U, 0, 0U);
	check(fake_client.request_count == 3U && strcmp(last_request(), "remove " ALPHA " 0") == 0, "and the removal follows");

	/* A server that left the list meanwhile. */
	(void)one("connected", "");
	start(860, TALLEST, LOOK_LIGHT);
	(void)press("Remove");
	(void)press("Remove");
	fake_server_drop(ALPHA);
	answer(0, 0U);
	check(fake_client.request_count == 1U && !shows("It could not be done:"), "gone: nothing said, nothing removed");
}

/* The states in every width and look, to look at. */
static void
test_pictures(void)
{
	static const int widths[] = { 340, 679, 680, 860, 1600 };
	static const char *const looks[] = { "light", "dark", "glass" };
	static const char *const phases[] = { "connected", "offline", "failed", "question", "off" };
	struct rf_client_server *server;
	char name[128];
	size_t at;
	size_t phase;
	int look;

	for (look = 0; look < 3; look++) {
		for (at = 0U; at < sizeof(widths) / sizeof(widths[0]); at++) {
			server = one("failed", "password");
			(void)snprintf(server->now.detail, sizeof(server->now.detail), "password: the server refused the password");
			(void)fake_server(BETA, "web01", "off", "");
			(void)fake_server("00000000000000c1", "office", "connected", "");
			start(widths[at], 560, (enum look)look);
			rf_view_show(view, ALPHA);
			settle();
			(void)press("Details");
			(void)snprintf(name, sizeof(name), "detail-%d-%s-failed", widths[at], looks[look]);
			write_picture(name);
		}
		for (phase = 0U; phase < sizeof(phases) / sizeof(phases[0]); phase++) {
			server = one(phases[phase], phase == 1U ? "route" : (phase == 2U ? "key-changed" : ""));
			(void)fake_server(BETA, "web01", "off", "");
			start(860, 560, (enum look)look);
			rf_view_show(view, ALPHA);
			settle();
			(void)snprintf(name, sizeof(name), "detail-860-%s-%s", looks[look], phases[phase]);
			write_picture(name);
		}
		fake_reset();
		start(860, 560, (enum look)look);
		(void)snprintf(name, sizeof(name), "detail-860-%s-none", looks[look]);
		write_picture(name);
	}
}

/* A question of the chosen server, which the daemon holds. */
static void
asked(uint32_t number, enum rf_ask_kind kind, const char *subject, int again)
{
	struct rf_client_question *question;

	question = &fake_client.questions[0];
	fake_client.question_count = 1U;
	memset(question, 0, sizeof(*question));
	question->number = number;
	(void)snprintf(question->id, sizeof(question->id), ALPHA);
	(void)snprintf(question->name, sizeof(question->name), "nas");
	question->kind = kind;
	(void)snprintf(question->subject, sizeof(question->subject), "%s", subject);
	(void)snprintf(question->detail, sizeof(question->detail), "SHA256:0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOP");
	question->again = again;
}

/* The cards of the questions, and a server that lets guests in. */
static void
test_cards(void)
{
	static const int widths[] = { 340, 680, 860 };
	static const char *const looks[] = { "light", "dark", "glass" };
	static const char *const long_host = "kenji@a-very-long-name-of-a-server-that-does-not-fit-on-one-line.example.internal";
	char name[128];
	size_t at;
	int look;

	(void)one("failed", "guest");
	start(860, TALLEST, LOOK_LIGHT);
	check(shows("What is sent and received as a guest is not protected."), "guest: said");
	check(press("Connect as Guest") && strcmp(last_request(), "connect " ALPHA " 1") == 0, "guest: asks as a guest");

	(void)one("question", "");
	asked(7U, RF_ASK_PASSWORD, "awe@nas", 0);
	start(860, TALLEST, LOOK_LIGHT);
	check(shows("Sign in to nas") && shows("awe@nas") && !shows("was not right"), "card: password");
	check(button("Connect") != NULL && button("Cancel") != NULL && button("Disconnect") == NULL, "card: its buttons only");
	check(press("Cancel") && strcmp(last_request(), "cancel 7") == 0, "card: Cancel gives up");
	check(!shows("Sign in to nas"), "card: gone once given up");

	for (look = 0; look < 3; look++) {
		for (at = 0U; at < sizeof(widths) / sizeof(widths[0]); at++) {
			(void)one("question", "");
			asked(8U, RF_ASK_PASSWORD, long_host, 1);
			start(widths[at], 640, (enum look)look);
			rf_view_show(view, ALPHA);
			settle();
			check(shows(long_host) && shows("The password was not right. Try again."), "card: the whole of a long host");
			(void)snprintf(name, sizeof(name), "card-%d-%s-password", widths[at], looks[look]);
			write_picture(name);

			(void)one("question", "");
			asked(9U, RF_ASK_PASSPHRASE, "/home/kenji/.ssh/a-key-file-with-a-long-name/id_ed25519", 1);
			start(widths[at], 640, (enum look)look);
			rf_view_show(view, ALPHA);
			settle();
			check(shows("The passphrase was not right. Try again."), "card: passphrase again");
			(void)snprintf(name, sizeof(name), "card-%d-%s-passphrase", widths[at], looks[look]);
			write_picture(name);

			(void)one("question", "");
			asked(10U, RF_ASK_NEW_KEY, "nas.example", 0);
			start(widths[at], 640, (enum look)look);
			rf_view_show(view, ALPHA);
			settle();
			check(shows("nas.example is new to this computer") && shows("SHA256:0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOP"), "card: new key");
			(void)snprintf(name, sizeof(name), "card-%d-%s-newkey", widths[at], looks[look]);
			write_picture(name);
		}
		(void)one("failed", "guest");
		start(860, 560, (enum look)look);
		(void)snprintf(name, sizeof(name), "card-860-%s-guest", looks[look]);
		write_picture(name);
	}
}

int
main(int argc, char **argv)
{
	if (argc != 4) {
		fprintf(stderr, "usage: remotefiles-detail-host-test OUTDIR FONT FALLBACK\n");
		return 2;
	}
	out_dir = argv[1];
	assert(kl_text_open(&text, argv[2], argv[3]) == 0);

	test_words();
	test_states();
	test_without();
	test_long();
	test_churn();
	test_switches();
	test_disconnect();
	test_remove();
	test_pictures();
	test_cards();

	kl_ui_destroy(ui);
	rf_view_close(view);
	rf_act_close(act);
	kl_canvas_release(&canvas);
	kl_text_close(&text);
	if (failures != 0) {
		printf("remotefiles-detail: FAIL (%d)\n", failures);
		return 1;
	}
	printf("remotefiles-detail: PASS\n");
	return 0;
}
