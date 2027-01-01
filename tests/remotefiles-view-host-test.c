/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Draws the view of Remote Files' window into pictures, wide and narrow, in
 * the light and dark looks and on glass, checking that its two panels stand
 * apart; then works it with keys and clicks as a user would and reads what it
 * says the user chose.  The daemon's client is the fake one.
 *
 *   remotefiles-view-host-test OUTDIR FONT FALLBACK
 */

#include "tests/remotefiles-client-fake.h"
#include "userland/desktop/panes/panes.h"
#include "userland/desktop/remotefiles/view.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HEIGHT		560
#define WIDEST		1600
#define ROW_HEIGHT	56
#define ROWS_TOP	(12 + 28 + 8 + 32 + 8)	/* the first row of the opaque list */
#define KEY_N		49U
#define FORM_CANCEL	401U	/* the widget of the form's Cancel (form.c) */

enum look {
	LOOK_LIGHT,
	LOOK_DARK,
	LOOK_GLASS
};

void keiui_theme_set(unsigned appearance, unsigned accent);
unsigned kl_appearance_get(const struct kl_appearance *appearance);

static struct kl_text text;
static struct kl_ui *ui;
static struct kl_canvas canvas;
static struct kl_style style;
static uint32_t pixels[WIDEST * HEIGHT];
static struct rf_view *view;
static const char *out_dir;
static struct rf_view_wish chosen;
static int failures;
static int width = 860;
static unsigned appearance = KL_APPEARANCE_LIGHT;
static uint64_t now = 1000000U;

unsigned
kl_appearance_get(const struct kl_appearance *told)
{
	(void)told;
	return appearance;
}

/* Records a check that did not hold. */
static void
check(int ok, const char *what)
{
	if (ok)
		return;
	printf("FAIL: %s\n", what);
	failures++;
}

/* Draws one frame and keeps what it says was chosen. */
static void
draw(void)
{
	struct rf_draw frame;
	struct rf_view_wish wish;

	kl_canvas_release(&canvas);
	assert(kl_canvas_init(&canvas, pixels, (size_t)width, width, HEIGHT) == 0);
	style.canvas = &canvas;
	now += 20000U;
	memset(&frame, 0, sizeof(frame));
	frame.ui = ui;
	frame.style = &style;
	frame.now_us = now;
	rf_view_draw(view, &frame, fake_rf_client(), width, HEIGHT, &wish);
	if (wish.action != RF_VIEW_NOTHING)
		chosen = wish;
}

/* Draws frames until the view has nothing more to show. */
static void
settle(void)
{
	draw();
	draw();
	draw();
}

/* A click after a pause, then the frames that answer it; forgets the choice before. */
static void
click_after(uint64_t pause, int x, int y)
{
	now += pause;
	(void)kl_ui_pointer_motion(ui, x, y);
	(void)kl_ui_pointer_button(ui, 1, now);
	(void)kl_ui_pointer_button(ui, 0, now);
	draw();
	draw();
}

static void
click(int x, int y)
{
	memset(&chosen, 0, sizeof(chosen));
	click_after(1000000U, x, y);
}

/* Gives the view a key no widget took; returns what it said. */
static int
key(uint32_t code, unsigned modifiers)
{
	struct kl_event event;
	int took;

	memset(&event, 0, sizeof(event));
	event.kind = KL_EVENT_KEY;
	event.code = code;
	event.modifiers = modifiers;
	memset(&chosen, 0, sizeof(chosen));
	took = rf_view_key(view, fake_rf_client(), &event, &chosen);
	settle();
	return took;
}

/* Presses the form's Cancel with the keyboard. */
static void
press_cancel(void)
{
	kl_ui_set_focus(ui, FORM_CANCEL, 0U);
	draw();
	now += 1000000U;
	(void)kl_ui_key(ui, KL_KEY_ENTER, 1, 0U);
	draw();
	draw();
}

/* Starts a view on the fake client as it is now, in one look. */
static void
view_start(int new_width, enum look look)
{
	if (ui != NULL) {
		kl_ui_destroy(ui);
		rf_view_close(view);
	}
	width = new_width;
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
	rf_view_show_waiting(view, fake_rf_client());
	memset(&chosen, 0, sizeof(chosen));
	settle();
}

/* Writes the canvas as a PPM picture, what is clear shown over a blue ground. */
static void
write_picture(const char *name)
{
	char path[2048];
	FILE *file;
	uint32_t pixel;
	uint32_t alpha;
	uint32_t ground;
	uint32_t value;
	int shift;
	int x;
	int y;

	(void)snprintf(path, sizeof(path), "%s/%s.ppm", out_dir, name);
	file = fopen(path, "wb");
	assert(file != NULL);
	fprintf(file, "P6\n%d %d\n255\n", width, HEIGHT);
	for (y = 0; y < HEIGHT; y++) {
		for (x = 0; x < width; x++) {
			pixel = pixels[y * width + x];
			alpha = pixel >> 24;
			ground = 0x5a7a9aU;
			for (shift = 16; shift >= 0; shift -= 8) {
				value = ((pixel >> shift) & 0xffU) + (((ground >> shift) & 0xffU) * (255U - alpha)) / 255U;
				if (value > 255U)
					value = 255U;
				fputc((int)value, file);
			}
		}
	}
	assert(fclose(file) == 0);
}

/* The servers of the sample: one connected, one offline, one that failed. */
static void
sample(void)
{
	struct rf_client_server *server;

	fake_reset();
	server = fake_server("00000000000000b1", "beta", "offline", "");
	(void)snprintf(server->entry.place.host, sizeof(server->entry.place.host), "beta.example");
	(void)fake_server("00000000000000a1", "alpha", "connected", "");
	(void)fake_server("00000000000000c1", "書斎の台", "off", "");
}

/* Checks the panels' places against the pixels of the frame. */
static void
check_panels(enum look look, const char *what)
{
	struct kl_glass_panel panels[4];
	uint32_t pixel;
	size_t count;
	int gap;
	int middle;

	gap = 12;
	if (look == LOOK_GLASS)
		gap = 8;
	count = rf_view_panels(view, width, HEIGHT, panels, 4U);
	if (width < 680) {
		check(count == 1U && panels[0].x == 0 && panels[0].y == 0 && panels[0].width == width && panels[0].height == HEIGHT, what);
		return;
	}

	/* Two cards from edge to edge of the window with the gap between them. */
	check(count == 2U, what);
	if (count != 2U)
		return;
	check(panels[0].x == 0 && panels[1].x - (panels[0].x + panels[0].width) == gap, what);
	check(panels[1].x + panels[1].width == width, what);
	check(panels[0].y == 0 && panels[0].height == HEIGHT, what);
	check(panels[1].y == 0 && panels[1].height == HEIGHT, what);

	/* Nothing is drawn as a card in the gap. */
	middle = panels[0].x + panels[0].width + gap / 2;
	pixel = pixels[40 * width + middle];
	if (look == LOOK_GLASS)
		check((pixel >> 24) == 0U, what);
	else
		check(pixel != pixels[40 * width + panels[1].x + panels[1].width - 40], what);
}

/* Every width in every look, with the list, without servers and with the form. */
static void
test_pictures(void)
{
	static const int widths[] = { 340, 679, 680, 860, 1600 };
	static const char *const looks[] = { "light", "dark", "glass" };
	char name[128];
	size_t at;
	int look;

	for (look = 0; look < 3; look++) {
		for (at = 0U; at < sizeof(widths) / sizeof(widths[0]); at++) {
			sample();
			view_start(widths[at], (enum look)look);
			(void)snprintf(name, sizeof(name), "view-%d-%s", widths[at], looks[look]);
			write_picture(name);
			check_panels((enum look)look, name);
		}

		/* No server yet, and a server's details and the form in a narrow window. */
		fake_reset();
		view_start(860, (enum look)look);
		(void)snprintf(name, sizeof(name), "view-860-%s-empty", looks[look]);
		write_picture(name);
		sample();
		view_start(340, (enum look)look);
		rf_view_show(view, "00000000000000a1");
		settle();
		(void)snprintf(name, sizeof(name), "view-340-%s-detail", looks[look]);
		write_picture(name);
		rf_view_show_new(view);
		settle();
		(void)snprintf(name, sizeof(name), "view-340-%s-new", looks[look]);
		write_picture(name);
	}
}

/* The wide window: the list's rows and button, the keys and the form. */
static void
test_wide(void)
{
	sample();
	view_start(860, LOOK_LIGHT);

	/* The first in the order of the names is shown; Enter opens a connected one. */
	check(key(KL_KEY_ENTER, 0U) == 1, "Enter is taken");
	check(chosen.action == RF_VIEW_OPEN && strcmp(chosen.id, "00000000000000a1") == 0, "Enter opens the first");

	/* A click picks a row and chooses nothing; Enter then connects it. */
	click(112, ROWS_TOP + ROW_HEIGHT + ROW_HEIGHT / 2);
	check(chosen.action == RF_VIEW_NOTHING, "a click chooses nothing");
	draw();
	check(key(KL_KEY_ESC, 0U) == 0, "no form for Esc in a wide window");

	/* A double click connects a server that is not connected. */
	click(112, ROWS_TOP + ROW_HEIGHT + ROW_HEIGHT / 2);
	click_after(100000U, 112, ROWS_TOP + ROW_HEIGHT + ROW_HEIGHT / 2);
	check(chosen.action == RF_VIEW_CONNECT && strcmp(chosen.id, "00000000000000b1") == 0, "a double click connects");

	/* Delete asks to remove the one shown. */
	check(key(KL_KEY_DELETE, 0U) == 1, "Delete is taken");
	check(chosen.action == RF_VIEW_REMOVE && strcmp(chosen.id, "00000000000000b1") == 0, "Delete removes the one shown");

	/* Ctrl+N opens the form, in which Enter chooses nothing; Esc leaves it. */
	check(key(KEY_N, KL_MOD_CTRL) == 1, "Ctrl+N is taken");
	check(key(KL_KEY_ENTER, 0U) == 0, "Enter in the form is not the view's");
	check(rf_view_leave(view) == 1, "a form without changes lets the window close");
	check(key(KL_KEY_ESC, 0U) == 0, "and it is gone");
	check(key(KEY_N, KL_MOD_CTRL) == 1, "Ctrl+N again");
	check(key(KL_KEY_ESC, 0U) == 1, "Esc leaves the form");
	check(key(KL_KEY_ESC, 0U) == 0, "once");

	/* Add Server opens the form and Cancel closes it. */
	click(112, 48 + 16);
	check(key(KL_KEY_ENTER, 0U) == 0, "Add Server opened the form");
	press_cancel();
	check(key(KL_KEY_ENTER, 0U) == 1, "Cancel closed it");

	/* A list that cannot be read takes no new server. */
	fake_client.broken = 1;
	settle();
	click(112, 48 + 16);
	check(key(KL_KEY_ENTER, 0U) == 1, "Add Server is off");
	check(key(KEY_N, KL_MOD_CTRL) == 1, "Ctrl+N is taken but");
	check(key(KL_KEY_ESC, 0U) == 0, "opens no form");
	fake_client.broken = 0;

	/* The one shown leaving the list gives its place to the next. */
	rf_view_show(view, "00000000000000a1");
	settle();
	fake_server_drop("00000000000000a1");
	settle();
	(void)key(KL_KEY_ENTER, 0U);
	check(chosen.action == RF_VIEW_CONNECT && strcmp(chosen.id, "00000000000000b1") == 0, "the next one is shown");

	/* A server asked for before the list holds it is waited for. */
	rf_view_show(view, "00000000000000d1");
	settle();
	check(key(KL_KEY_ENTER, 0U) == 0, "nothing to do with one on its way");
	(void)fake_server("00000000000000d1", "delta", "off", "");
	settle();
	(void)key(KL_KEY_ENTER, 0U);
	check(chosen.action == RF_VIEW_CONNECT && strcmp(chosen.id, "00000000000000d1") == 0, "and shown once it is there");
}

/* Which server is shown first: one that asks, then one that failed. */
static void
test_waiting(void)
{
	/* A failure the user did not ask for is shown before the first name. */
	sample();
	(void)fake_server("00000000000000e1", "echo", "failed", "refused");
	view_start(860, LOOK_LIGHT);
	(void)key(KL_KEY_ENTER, 0U);
	check(strcmp(chosen.id, "00000000000000e1") == 0, "the failed one is shown");

	/* A question comes before a failure. */
	(void)fake_server("00000000000000f1", "foxtrot", "question", "");
	view_start(860, LOOK_LIGHT);
	(void)key(KL_KEY_ENTER, 0U);
	check(strcmp(chosen.id, "00000000000000f1") == 0, "the asking one is shown");

	/* A connection given up is no failure. */
	sample();
	(void)fake_server("00000000000000e1", "echo", "failed", "canceled");
	view_start(860, LOOK_LIGHT);
	(void)key(KL_KEY_ENTER, 0U);
	check(strcmp(chosen.id, "00000000000000a1") == 0, "a canceled one is passed over");
}

/* The narrow window: one panel at a time. */
static void
test_narrow(void)
{
	sample();
	view_start(340, LOOK_LIGHT);
	check(key(KL_KEY_DELETE, 0U) == 0, "the list shows no server chosen");

	/* A row opens its details; Esc goes back. */
	click(112, ROWS_TOP + ROW_HEIGHT / 2);
	check(key(KL_KEY_DELETE, 0U) == 1 && chosen.action == RF_VIEW_REMOVE && strcmp(chosen.id, "00000000000000a1") == 0, "the row's details");
	check(key(KL_KEY_ESC, 0U) == 1, "Esc goes back to the list");
	check(key(KL_KEY_DELETE, 0U) == 0, "the list again");

	/* The same row opens again, and the back button goes back. */
	click(112, ROWS_TOP + ROW_HEIGHT / 2);
	check(key(KL_KEY_ESC, 0U) == 1, "the row opened again");
	click(112, ROWS_TOP + ROW_HEIGHT / 2);
	click(38, 38);
	check(key(KL_KEY_DELETE, 0U) == 0, "the back button shows the list");

	/* The form from the list, left by Cancel, goes back to the list. */
	click(112, 48 + 16);
	check(key(KL_KEY_DELETE, 0U) == 0, "the form is shown");
	press_cancel();
	check(key(KL_KEY_ESC, 0U) == 0, "Cancel goes back to the list");
}

int
main(int argc, char **argv)
{
	if (argc != 4) {
		fprintf(stderr, "usage: remotefiles-view-host-test OUTDIR FONT FALLBACK\n");
		return 2;
	}
	out_dir = argv[1];
	assert(kl_text_open(&text, argv[2], argv[3]) == 0);

	test_pictures();
	test_wide();
	test_waiting();
	test_narrow();

	kl_ui_destroy(ui);
	rf_view_close(view);
	kl_canvas_release(&canvas);
	kl_text_close(&text);
	if (failures != 0) {
		printf("remotefiles-view: FAIL (%d)\n", failures);
		return 1;
	}
	printf("remotefiles-view: PASS\n");
	return 0;
}
