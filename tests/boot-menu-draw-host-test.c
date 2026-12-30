/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the drawing of the loader menu and of the start hint.
 *
 * The test stands in for the menu: its zbl_menu_page() and zbl_menu_row()
 * give the screens it describes.  The drawing files are built so that their
 * text goes through test_text_draw(), which records each text's box.  The
 * expected sizes are worked out here from the description of the screens, not
 * taken from the code under test.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bootloader/common/boot-menu-draw.h"

/* The most texts one drawing records. */
#define RECORD_MAX	4096U

/* The pixels kept around a picture to see that nothing is written past it. */
#define GUARD		8U

/* The value of the guard pixels. */
#define GUARD_VALUE	0x5a5a5a5aU

/* The colours the screens are described in. */
#define COLOR_GROUND		0xffffffU
#define COLOR_INK		0x1f2835U
#define COLOR_SOFT		0x5d6a80U
#define COLOR_SELECTED		0x2f6fb7U
#define COLOR_SELECTED_OFF	0xd3e1f1U
#define COLOR_SELECTED_NAME	0xffffffU
#define COLOR_SELECTED_OFF_NAME	0x5b6778U
#define COLOR_CURSOR		0x2f6fb7U

/* One text the drawing drew: what, how, and the box it takes within the clip. */
struct recorded {
	char text[1100];
	const struct zbl_font *font;
	uint32_t color;
	int left;
	int top;
	int right;
	int bottom;
	int clip_left;
	int clip_top;
	int clip_right;
	int clip_bottom;
	int cut;
};

/* One row of a screen as the test describes it. */
struct row_spec {
	enum zbl_menu_row_kind kind;
	enum zbl_menu_mark mark;
	int off;
	int turns;
	const char *name;
	const char *detail;
};

/* A screen: its words, and its rows either in a table or made by a function. */
struct scene {
	const char *name;
	const char *title;
	const char *sub;
	const char *warning;
	const char *line;
	const char *note;
	const char *enter;
	const char *space;
	int narrows;
	int console;
	size_t rows;
	size_t selected;
	const struct row_spec *table;
	void (*make)(size_t index, struct zbl_menu_row *row);
};

/* A screen size the drawing is run at. */
struct size_spec {
	uint32_t width;
	uint32_t height;
};

/* A rectangle: the bounds of the pixels of one colour, or a panel. */
struct rect {
	int left;
	int top;
	int right;
	int bottom;
	int found;
};

/* The texts of the drawing being checked. */
static struct recorded records[RECORD_MAX];

/* How many records are used. */
static unsigned record_count;

/* The screen the fake menu gives. */
static const struct scene *shown;

/* The failures of the run. */
static unsigned failures;

/* The menu the drawing is handed; the fake functions never look inside it. */
static struct zbl_menu fake_menu;

/* The texts the long screens are made of; filled at the start. */
static char long_line[4097];
static char long_warning[256];
static char long_sub[256];
static char long_note[256];
static char long_name[128];
static char long_detail[128];
static char long_typed[128];

static const struct size_spec sizes[] = {
	{ 640U, 400U }, { 640U, 480U }, { 1280U, 800U }, { 1366U, 768U }, { 1920U, 1080U },
	{ 1920U, 1200U }, { 1200U, 1920U }, { 2880U, 1800U }, { 3440U, 1440U }, { 3840U, 2160U }
};

#define SIZE_COUNT	(sizeof(sizes) / sizeof(sizes[0]))

static const struct row_spec main_rows[] = {
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Start zedBSD", "NVMe disk" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Choose what to start", "kernel, system, options" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Recovery", "repair without the installed system" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Command line", "" },
	{ ZBL_MENU_ROW_GAP, ZBL_MENU_MARK_NONE, 0, 0, "", "" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Firmware settings", "" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Restart", "" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Turn off", "" }
};

static const struct row_spec choose_rows[] = {
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Kernel", "vmunix" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "System", "zedBSD partition" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 1, 0, "Data", "in the partition" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Options", "none added" },
	{ ZBL_MENU_ROW_GAP, ZBL_MENU_MARK_NONE, 0, 0, "", "" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Start once", "" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Save and start", "becomes the usual start" }
};

static const struct row_spec options_rows[] = {
	{ ZBL_MENU_ROW_GROUP, ZBL_MENU_MARK_NONE, 0, 0, "Built in", "" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_CHECK_OFF, 0, 0, "Show kernel messages", "kmsg=console" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_CHECK_ON, 0, 0, "Text login, no desktop", "login=console" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_CHECK_OFF, 0, 0, "Stay on the error screen after a crash", "panic.action=halt" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_CHECK_ON, 0, 1, "Detailed messages from", "kmsg.debug=i915" },
	{ ZBL_MENU_ROW_GROUP, ZBL_MENU_MARK_NONE, 0, 0, "From zedbsd.cfg", "" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_CHECK_OFF, 0, 0, "Do not start the Intel GPU driver", "i915.start=manual" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_CHECK_OFF, 0, 0, "Leave the CPU speed to the firmware", "cpuperf=off" },
	{ ZBL_MENU_ROW_GROUP, ZBL_MENU_MARK_NONE, 0, 0, "Other", "" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Type options", "name=value name=value" }
};

static const struct row_spec system_rows[] = {
	{ ZBL_MENU_ROW_GROUP, ZBL_MENU_MARK_NONE, 0, 0, "Installed", "" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_RADIO_ON, 0, 0, "zedBSD partition", "NVMe disk, 459 GB" },
	{ ZBL_MENU_ROW_GROUP, ZBL_MENU_MARK_NONE, 0, 0, "NVMe disk, EFI partition", "" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_RADIO_OFF, 0, 0, "rootfs-UAT-35.img", "read-only image, 312 MB" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_RADIO_OFF, 1, 0, "rootfs-UAT-34.img", "read-only image, 308 MB" }
};

static const struct row_spec save_rows[] = {
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Save and start", "" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Cancel", "" }
};

static const struct row_spec failed_rows[] = {
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Start the kernel before", "vmunix.old" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Choose what to start", "" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Recovery", "" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Command line", "" },
	{ ZBL_MENU_ROW_GAP, ZBL_MENU_MARK_NONE, 0, 0, "", "" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "Restart", "" }
};

static const struct row_spec typed_rows[] = {
	{ ZBL_MENU_ROW_TYPED, ZBL_MENU_MARK_NONE, 0, 0, "xe.native=off display.mode=1920x1080", "" }
};

static const struct row_spec long_typed_rows[] = {
	{ ZBL_MENU_ROW_TYPED, ZBL_MENU_MARK_NONE, 0, 0, long_typed, "" }
};

static const struct row_spec long_rows[] = {
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_RADIO_ON, 0, 0, long_name, long_detail },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, long_name, "short" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 0, 0, "short", long_detail },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_CHECK_ON, 0, 1, long_name, long_detail },
	{ ZBL_MENU_ROW_GROUP, ZBL_MENU_MARK_NONE, 0, 0, long_name, "" },
	{ ZBL_MENU_ROW_ITEM, ZBL_MENU_MARK_NONE, 1, 0, long_name, long_detail }
};

static void make_list(size_t index, struct zbl_menu_row *row);
static void make_console(size_t index, struct zbl_menu_row *row);
static void fail(const struct scene *scene, const struct size_spec *size, const char *what);
static int base_width(const struct size_spec *size);
static int share(const struct size_spec *size, int hundredths);
static int font_px(const struct size_spec *size, int hundredths, int em);
static void panel_of(const struct size_spec *size, struct rect *panel);
static void draw_scene(const struct scene *scene, const struct size_spec *size, uint32_t **buffer);
static void check_scene(const struct scene *scene, const struct size_spec *size);
static void check_colors(const struct size_spec *size);
static void check_boxes(const struct scene *scene, const struct size_spec *size, const struct rect *panel);
static void check_words(const struct scene *scene, const struct size_spec *size);
static void check_selected(const struct scene *scene, const struct size_spec *size, const uint32_t *pixels, const struct rect *panel);
static void check_scroll(const struct scene *scene, const struct size_spec *size, const struct rect *highlight, int frame_top, int frame_bottom, int item);
static void check_console(const struct scene *scene, const struct size_spec *size, const uint32_t *pixels);
static int record_starts(const char *word);
static int record_is(const char *word);
static void bounds_of(const uint32_t *pixels, const struct size_spec *size, uint32_t color, struct rect *rect);
static void check_hint(const struct size_spec *size, int on_picture, unsigned done, unsigned whole);
static void pictures(const char *directory);
static void write_ppm(const char *path, const uint32_t *pixels, uint32_t width, uint32_t height);
static void fill_texts(char *bytes, size_t count, const char *pattern);

int test_text_draw(struct zbl_canvas *canvas, const struct zbl_font *font, int pixels, int left, int baseline, uint32_t color, const char *text, size_t length);

/* Records a text's box as the drawing would take it, then draws it. */
int
test_text_draw(
	struct zbl_canvas *canvas,
	const struct zbl_font *font,
	int pixels,
	int left,
	int baseline,
	uint32_t color,
	const char *text,
	size_t length)
{
	struct recorded *record;
	int em;
	int size;
	int width;
	int ascent;
	int descent;
	int top;
	int bottom;
	int right;

	/* Works out the box from the face's own measures at the size drawn. */
	em = (int)font->em;
	size = pixels;
	if (size > em)
		size = em;
	if (size < 8)
		size = 8;
	width = zbl_text_width(font, pixels, text, length);
	ascent = (font->ascent * size + em - 1) / em;
	descent = (-font->descent * size + em - 1) / em;
	top = baseline - ascent;
	bottom = baseline + descent;
	right = left + width;

	/* Keeps the box within the clip, when anything of it is left. */
	if (length != 0U && record_count < RECORD_MAX) {
		record = &records[record_count];
		record->cut = 0;
		record->left = left;
		record->top = top;
		record->right = right;
		record->bottom = bottom;
		if (record->left < canvas->clip_left) {
			record->left = canvas->clip_left;
			record->cut = 1;
		}
		if (record->top < canvas->clip_top) {
			record->top = canvas->clip_top;
			record->cut = 1;
		}
		if (record->right > canvas->clip_right) {
			record->right = canvas->clip_right;
			record->cut = 1;
		}
		if (record->bottom > canvas->clip_bottom) {
			record->bottom = canvas->clip_bottom;
			record->cut = 1;
		}
		if (record->left < record->right && record->top < record->bottom) {
			record->font = font;
			record->color = color;
			record->clip_left = canvas->clip_left;
			record->clip_top = canvas->clip_top;
			record->clip_right = canvas->clip_right;
			record->clip_bottom = canvas->clip_bottom;
			snprintf(record->text, sizeof(record->text), "%.*s", (int)length, text);
			record_count++;
		}
	}

	/* Draws it. */
	return zbl_text_draw(canvas, font, pixels, left, baseline, color, text, length);
}

/* Gives the words of the screen described. */
void
zbl_menu_page(
	const struct zbl_menu *menu,
	struct zbl_menu_page *page)
{
	(void)menu;
	page->title = shown->title;
	page->sub = shown->sub;
	page->warning = shown->warning;
	page->line = shown->line;
	page->note = shown->note;
	page->enter = shown->enter;
	page->space = shown->space;
	page->narrows = shown->narrows;
	page->console = shown->console;
	page->rows = shown->rows;
	page->selected = shown->selected;
}

/* Gives a row of the screen described. */
void
zbl_menu_row(
	const struct zbl_menu *menu,
	size_t index,
	struct zbl_menu_row *row)
{
	const struct row_spec *spec;

	(void)menu;
	row->kind = ZBL_MENU_ROW_GAP;
	row->mark = ZBL_MENU_MARK_NONE;
	row->off = 0;
	row->turns = 0;
	row->name[0] = '\0';
	row->detail[0] = '\0';
	if (index >= shown->rows)
		return;
	if (shown->table == NULL) {
		shown->make(index, row);
		return;
	}

	spec = &shown->table[index];
	row->kind = spec->kind;
	row->mark = spec->mark;
	row->off = spec->off;
	row->turns = spec->turns;
	snprintf(row->name, sizeof(row->name), "%s", spec->name);
	snprintf(row->detail, sizeof(row->detail), "%s", spec->detail);
}

/* Makes one item of a long list. */
static void
make_list(
	size_t index,
	struct zbl_menu_row *row)
{
	row->kind = ZBL_MENU_ROW_ITEM;
	row->mark = ZBL_MENU_MARK_RADIO_OFF;
	snprintf(row->name, sizeof(row->name), "vmunix-%06zu", index);
	snprintf(row->detail, sizeof(row->detail), "Dec %zu 18:00", index % 28U + 1U);
}

/* Makes one line of the command line's output; the last is the line being typed. */
static void
make_console(
	size_t index,
	struct zbl_menu_row *row)
{
	row->kind = ZBL_MENU_ROW_TEXT;
	if (index + 1U == shown->rows) {
		row->kind = ZBL_MENU_ROW_TYPED;
		snprintf(row->name, sizeof(row->name), "> %s", shown->selected % 2U == 0U ? long_typed + 40 : "kernel vmunix");
		return;
	}

	if (index % 11U == 3U) {
		row->name[0] = '\0';
		return;
	}
	if (index % 7U == 2U) {
		snprintf(row->name, sizeof(row->name), "%s", long_name);
		return;
	}
	snprintf(row->name, sizeof(row->name), "output line %zu", index);
}

#define WARN_TEXT "The kernel and the system image are not of the same version. The system may not start."
#define LINE_TEXT "kernel=rootpart:/boot/vmunix rootpart=PARTUUID=a8836ca0-91d2-4a1b-b7c3 swap0=PARTUUID=db1b3227-1111 login=graphical"
#define NOTE_TEXT "zedBSD starts in 60 seconds unless a key is pressed."

static const struct scene scenes[] = {
	{ "main", "zedBSD", "Choose what to do. Nothing here changes the disk unless you save it.", "", "", NOTE_TEXT, "choose", "", 0, 0, 8U, 0U, main_rows, NULL },
	{ "choose", "Choose what to start", "Start once keeps the saved settings as they are.", WARN_TEXT, LINE_TEXT, "", "choose", "", 0, 0, 7U, 0U, choose_rows, NULL },
	{ "options", "Options", "Added to the ones zedbsd.cfg always has.", "", LINE_TEXT, "", "choose", "turn on or off", 0, 0, 10U, 4U, options_rows, NULL },
	{ "system", "System", "An image is the whole system in one read-only file.", "", "", "", "choose", "", 0, 0, 5U, 3U, system_rows, NULL },
	{ "system-off", "System", "An image is the whole system in one read-only file.", "boot0= names another partition, so an image cannot be chosen.", "", "", "choose", "", 0, 0, 5U, 4U, system_rows, NULL },
	{ "save", "Save as the usual start?", "Written to zedbsd.cfg on the EFI partition. The file there now is kept as zedbsd.bak.", "If the system does not come up with the new settings, the next start uses the old ones.", LINE_TEXT, "", "choose", "", 0, 0, 2U, 0U, save_rows, NULL },
	{ "failed", "zedBSD could not be started", "The kernel /boot/vmunix was not found on the zedBSD partition.", "", "", "", "choose", "", 0, 0, 6U, 0U, failed_rows, NULL },
	{ "typed", "Type options", "One or more of name=value, with a blank between them.", "", "Example: xe.native=off display.mode=1920x1080", "", "keep", "", 0, 0, 1U, 0U, typed_rows, NULL },
	{ "typed-long", "Type options", "One or more of name=value, with a blank between them.", "", "Example: xe.native=off display.mode=1920x1080", "", "keep", "", 0, 0, 1U, 0U, long_typed_rows, NULL },
	{ "list-first", "Kernel", "Newest first. Type part of a name to narrow the list.", "", "", "", "choose", "", 1, 0, 1160U, 0U, NULL, make_list },
	{ "list-middle", "Kernel", "Newest first. Type part of a name to narrow the list.", "", "", "", "choose", "", 1, 0, 1160U, 580U, NULL, make_list },
	{ "list-last", "Kernel", "Newest first. Type part of a name to narrow the list.", "", "", "", "choose", "", 1, 0, 1160U, 1159U, NULL, make_list },
	{ "list-second-last", "Kernel", "Newest first. Type part of a name to narrow the list.", "", "", "", "choose", "", 1, 0, 1160U, 1158U, NULL, make_list },
	{ "long", "Kernel", "Newest first.", "", "", "", "choose", "turn on or off", 1, 0, 6U, 0U, long_rows, NULL },
	{ "long-off", "Kernel", "Newest first.", "", "", "", "choose", "", 1, 0, 6U, 5U, long_rows, NULL },
	{ "all-long", "Options", long_sub, long_warning, long_line, long_note, "choose", "turn on or off", 1, 0, 1160U, 580U, NULL, make_list },
	{ "console-empty", "Command line", "Everything the menu does, typed.", "", "", "", "choose", "", 0, 1, 0U, 0U, NULL, make_console },
	{ "console-5", "Command line", "Everything the menu does, typed.", "", "", "", "choose", "", 0, 1, 5U, 4U, NULL, make_console },
	{ "console-600", "Command line", "Everything the menu does, typed.", "", "", "", "choose", "", 0, 1, 600U, 599U, NULL, make_console },
	{ "console-short", "Command line", "Everything the menu does, typed.", "", "", "", "choose", "", 0, 1, 2U, 1U, NULL, make_console },
	{ "none", "Recovery", "Starts a system image from the EFI partition.", "", "", "", "choose", "", 0, 0, 0U, 0U, main_rows, NULL }
};

#define SCENE_COUNT	(sizeof(scenes) / sizeof(scenes[0]))

/* Reports one failure. */
static void
fail(
	const struct scene *scene,
	const struct size_spec *size,
	const char *what)
{
	failures++;
	if (failures <= 40U)
		printf("FAIL %s %ux%u: %s\n", scene == NULL ? "hint" : scene->name, size->width, size->height, what);
}

/* The base width: the smaller of the width and the height times 16 / 9, at least 1185. */
static int
base_width(
	const struct size_spec *size)
{
	int base;
	int tall;

	base = (int)size->width;
	tall = (int)(size->height * 16U / 9U);
	if (tall < base)
		base = tall;
	if (base < 1185)
		base = 1185;
	return base;
}

/* A share of the base width given in hundredths of a hundredth, rounded. */
static int
share(
	const struct size_spec *size,
	int hundredths)
{
	return (base_width(size) * hundredths + 5000) / 10000;
}

/* A text size: the share, at least 16 and no more than the face's em. */
static int
font_px(
	const struct size_spec *size,
	int hundredths,
	int em)
{
	int pixels;

	pixels = share(size, hundredths);
	if (pixels < 16)
		pixels = 16;
	if (pixels > em)
		pixels = em;
	return pixels;
}

/* The panel: 52 shares wide at most, in the middle, with the margins above and below. */
static void
panel_of(
	const struct size_spec *size,
	struct rect *panel)
{
	int width;
	int margin;

	width = share(size, 5200);
	if (width > (int)size->width - share(size, 200))
		width = (int)size->width - share(size, 200);
	margin = share(size, 400);
	if (margin > (int)size->height / 14)
		margin = (int)size->height / 14;
	panel->left = ((int)size->width - width) / 2;
	panel->right = panel->left + width;
	panel->top = margin;
	panel->bottom = (int)size->height - margin;
	panel->found = 1;
}

/* Draws a screen into a new picture with guard pixels around it. */
static void
draw_scene(
	const struct scene *scene,
	const struct size_spec *size,
	uint32_t **buffer)
{
	struct zbl_canvas canvas;
	size_t stride;
	size_t count;
	size_t index;
	uint32_t *memory;

	stride = size->width + 2U * GUARD;
	count = stride * (size->height + 2U * GUARD);
	memory = malloc(count * sizeof(*memory));
	if (memory == NULL) {
		printf("out of memory\n");
		exit(2);
	}
	for (index = 0U; index < count; index++)
		memory[index] = GUARD_VALUE;

	shown = scene;
	record_count = 0U;
	zbl_canvas_init(&canvas, memory + GUARD * stride + GUARD, size->width, size->height, (uint32_t)stride);
	zbl_menu_draw(&fake_menu, &canvas);
	*buffer = memory;
}

/* Draws one screen and checks all that must hold of it. */
static void
check_scene(
	const struct scene *scene,
	const struct size_spec *size)
{
	struct rect panel;
	uint32_t *memory;
	uint32_t *again;
	uint32_t *pixels;
	size_t stride;
	size_t x;
	size_t y;
	size_t rows;
	size_t index;
	int outside;
	int drawn;
	int guard;

	stride = size->width + 2U * GUARD;
	rows = size->height + 2U * GUARD;
	draw_scene(scene, size, &memory);
	pixels = memory + GUARD * stride + GUARD;
	panel_of(size, &panel);

	/* The guard pixels stay, and the picture outside the panel is white. */
	guard = 0;
	outside = 0;
	drawn = 0;
	for (y = 0U; y < rows; y++) {
		for (x = 0U; x < stride; x++) {
			if (x < GUARD || x >= GUARD + size->width || y < GUARD || y >= GUARD + size->height) {
				if (memory[y * stride + x] != GUARD_VALUE)
					guard = 1;
				continue;
			}
			if (memory[y * stride + x] != COLOR_GROUND)
				drawn = 1;
			if ((int)(x - GUARD) < panel.left || (int)(x - GUARD) >= panel.right || (int)(y - GUARD) < panel.top || (int)(y - GUARD) >= panel.bottom) {
				if (memory[y * stride + x] != COLOR_GROUND)
					outside = 1;
			}
		}
	}
	if (guard)
		fail(scene, size, "wrote past the picture");
	if (outside)
		fail(scene, size, "a pixel outside the panel is not white");
	if (!drawn)
		fail(scene, size, "nothing was drawn");

	check_boxes(scene, size, &panel);
	check_words(scene, size);
	if (scene->console)
		check_console(scene, size, pixels);
	else
		check_selected(scene, size, pixels, &panel);

	/* The same input draws the same picture. */
	draw_scene(scene, size, &again);
	for (index = 0U; index < stride * rows; index++) {
		if (memory[index] != again[index]) {
			fail(scene, size, "the second drawing differs");
			break;
		}
	}
	free(again);
	free(memory);
}

/*
 * The ground of the screen is white, the selected row's ground is blue and the
 * text on the ground is dark.
 */
static void
check_colors(
	const struct size_spec *size)
{
	const struct scene *scene;
	uint32_t *memory;
	uint32_t *pixels;
	struct rect highlight;
	unsigned i;
	int title;
	int sub;

	/* The first screen is the main one, its first row selected. */
	scene = &scenes[0];
	draw_scene(scene, size, &memory);
	pixels = memory + GUARD * (size->width + 2U * GUARD) + GUARD;
	if (pixels[0] != COLOR_GROUND)
		fail(scene, size, "the top left pixel is not white");

	bounds_of(pixels, size, COLOR_SELECTED, &highlight);
	if (!highlight.found)
		fail(scene, size, "the selected row's ground is not blue");

	title = 0;
	sub = 0;
	for (i = 0U; i < record_count; i++) {
		if (strcmp(records[i].text, scene->title) == 0 && records[i].color == COLOR_INK)
			title = 1;
		if (strncmp(records[i].text, scene->sub, 6U) == 0 && records[i].color == COLOR_SOFT)
			sub = 1;
	}
	if (!title)
		fail(scene, size, "the title is not dark");
	if (!sub)
		fail(scene, size, "the line under the title is not dark grey");
	free(memory);
}

/* Every text lies within the panel and no two overlap. */
static void
check_boxes(
	const struct scene *scene,
	const struct size_spec *size,
	const struct rect *panel)
{
	const struct recorded *a;
	const struct recorded *b;
	char what[160];
	unsigned i;
	unsigned j;

	for (i = 0U; i < record_count; i++) {
		a = &records[i];
		if (a->left < panel->left || a->right > panel->right || a->top < panel->top || a->bottom > panel->bottom) {
			snprintf(what, sizeof(what), "\"%.60s\" leaves the panel", a->text);
			fail(scene, size, what);
		}
		for (j = i + 1U; j < record_count; j++) {
			b = &records[j];
			if (a->left < b->right && b->left < a->right && a->top < b->bottom && b->top < a->bottom) {
				snprintf(what, sizeof(what), "\"%.50s\" overlaps \"%.50s\"", a->text, b->text);
				fail(scene, size, what);
			}
		}
	}
}

/* Reports whether a recorded text starts with a word. */
static int
record_starts(
	const char *word)
{
	unsigned i;

	for (i = 0U; i < record_count; i++) {
		if (strncmp(records[i].text, word, strlen(word)) == 0)
			return 1;
	}
	return 0;
}

/* Reports whether a recorded text is exactly a word. */
static int
record_is(
	const char *word)
{
	unsigned i;

	for (i = 0U; i < record_count; i++) {
		if (strcmp(records[i].text, word) == 0)
			return 1;
	}
	return 0;
}

/* The title, the line under it, the warning and every pair of the key guide are drawn. */
static void
check_words(
	const struct scene *scene,
	const struct size_spec *size)
{
	char word[64];
	const char *texts[3];
	const char *keys[10];
	unsigned count;
	unsigned i;
	size_t length;

	texts[0] = scene->title;
	texts[1] = scene->sub;
	texts[2] = scene->warning;
	for (i = 0U; i < 3U; i++) {
		if (texts[i][0] == '\0')
			continue;
		length = strcspn(texts[i], " ");
		if (length >= 12U)
			length = 12U;
		snprintf(word, sizeof(word), "%.*s", (int)length, texts[i]);
		if (!record_starts(word)) {
			snprintf(word, sizeof(word), "text %u is missing", i);
			fail(scene, size, word);
		}
	}

	count = 0U;
	if (scene->console) {
		keys[count++] = "Enter";
		keys[count++] = "run";
		keys[count++] = "Esc";
		keys[count++] = "back to the menu";
	} else {
		keys[count++] = "move";
		keys[count++] = "Enter";
		keys[count++] = scene->enter;
		if (scene->space[0] != '\0') {
			keys[count++] = "Space";
			keys[count++] = scene->space;
		}
		if (scene->narrows) {
			keys[count++] = "A-Z";
			keys[count++] = "narrow";
		}
		keys[count++] = "Esc";
		keys[count++] = "back";
	}
	/* A typed line too long for its row shows its end. */
	if (scene->table == long_typed_rows) {
		length = strlen(long_typed);
		for (i = 0U; i < record_count; i++) {
			if (strlen(records[i].text) >= 8U && strcmp(records[i].text + strlen(records[i].text) - 8U, long_typed + length - 8U) == 0)
				break;
		}
		if (i == record_count)
			fail(scene, size, "the end of a long typed line is not drawn");
	}
	for (i = 0U; i < count; i++) {
		if (!record_is(keys[i])) {
			snprintf(word, sizeof(word), "key guide \"%.30s\" is missing", keys[i]);
			fail(scene, size, word);
		}
	}
}

/* The bounds of the pixels of one colour. */
static void
bounds_of(
	const uint32_t *pixels,
	const struct size_spec *size,
	uint32_t color,
	struct rect *rect)
{
	size_t stride;
	int x;
	int y;

	stride = size->width + 2U * GUARD;
	rect->found = 0;
	rect->left = 0;
	rect->top = 0;
	rect->right = 0;
	rect->bottom = 0;
	for (y = 0; y < (int)size->height; y++) {
		for (x = 0; x < (int)size->width; x++) {
			if (pixels[(size_t)y * stride + (size_t)x] != color)
				continue;
			if (!rect->found) {
				rect->found = 1;
				rect->left = x;
				rect->top = y;
				rect->right = x + 1;
				rect->bottom = y + 1;
				continue;
			}
			if (x < rect->left)
				rect->left = x;
			if (x >= rect->right)
				rect->right = x + 1;
			rect->bottom = y + 1;
		}
	}
}

/* The selected row is wholly in the rows' frame, with its colour, and the list stops at its ends. */
static void
check_selected(
	const struct scene *scene,
	const struct size_spec *size,
	const uint32_t *pixels,
	const struct rect *panel)
{
	const struct recorded *name;
	struct zbl_menu_row row;
	struct rect highlight;
	uint32_t color;
	unsigned i;
	int item;
	int line;
	int text;
	int content_left;
	int content_right;

	if (scene->selected >= scene->rows)
		return;
	shown = scene;
	zbl_menu_row(&fake_menu, scene->selected, &row);
	if (row.kind != ZBL_MENU_ROW_ITEM && row.kind != ZBL_MENU_ROW_TYPED)
		return;
	color = row.off ? COLOR_SELECTED_OFF : COLOR_SELECTED;

	/* The height of an item: a line of 1.4 times its text, and .42 above and below. */
	text = font_px(size, 135, 64);
	line = (text * 14 + 5) / 10;
	item = line + 2 * share(size, 42);

	bounds_of(pixels, size, color, &highlight);
	if (!highlight.found) {
		fail(scene, size, "no pixel of the selected row's colour");
		return;
	}
	if (highlight.bottom - highlight.top != item)
		fail(scene, size, "the selected row is not wholly drawn");
	content_left = panel->left + share(size, 220);
	content_right = panel->right - share(size, 220);
	if (highlight.left != content_left || highlight.right != content_right)
		fail(scene, size, "the selected row is not as wide as the panel's inside");

	/* The frame of the rows is the clip the selected row's name is drawn in. */
	name = NULL;
	for (i = 0U; i < record_count; i++) {
		if (records[i].color == COLOR_SELECTED_NAME || records[i].color == COLOR_SELECTED_OFF_NAME)
			name = &records[i];
	}
	if (name == NULL) {
		fail(scene, size, "the selected row's name is not drawn");
		return;
	}
	if (highlight.top < name->clip_top || highlight.bottom > name->clip_bottom)
		fail(scene, size, "the selected row leaves the rows' frame");

	check_scroll(scene, size, &highlight, name->clip_top, name->clip_bottom, item);
}

/* The long list stops at its ends and keeps a middle row in the middle. */
static void
check_scroll(
	const struct scene *scene,
	const struct size_spec *size,
	const struct rect *highlight,
	int frame_top,
	int frame_bottom,
	int item)
{
	int twice;

	if (scene->make != make_list || scene->line[0] != '\0')
		return;
	if (scene->selected == 0U && highlight->top != frame_top)
		fail(scene, size, "the first row is not at the frame's top");
	if (scene->selected + 1U == scene->rows && highlight->bottom != frame_bottom)
		fail(scene, size, "the last row is not at the frame's bottom");
	if (scene->selected + 2U == scene->rows && frame_bottom - frame_top >= 3 * item && highlight->bottom != frame_bottom - item)
		fail(scene, size, "the second last row does not stop at the end");
	if (scene->selected == 580U) {
		twice = (highlight->top + highlight->bottom) - (frame_top + frame_bottom);
		if (twice < -2 || twice > 2)
			fail(scene, size, "a middle row is not in the middle");
	}
}

/* The command line ends at the bottom, shows no half line, and has its cursor. */
static void
check_console(
	const struct scene *scene,
	const struct size_spec *size,
	const uint32_t *pixels)
{
	const struct recorded *lowest;
	struct zbl_menu_row row;
	struct rect cursor;
	unsigned i;
	size_t length;
	size_t tail;
	int line;

	lowest = NULL;
	for (i = 0U; i < record_count; i++) {
		if (records[i].font != &zbl_font_mono)
			continue;
		if (records[i].cut)
			fail(scene, size, "a line of the command line is cut");
		if (lowest == NULL || records[i].top >= lowest->top)
			lowest = &records[i];
	}
	if (scene->rows == 0U)
		return;
	if (lowest == NULL) {
		fail(scene, size, "the command line is empty");
		return;
	}

	/* The last line drawn is the end of the typed line. */
	shown = scene;
	zbl_menu_row(&fake_menu, scene->rows - 1U, &row);
	length = strlen(row.name);
	tail = strlen(lowest->text);
	if (tail > length || strcmp(row.name + length - tail, lowest->text) != 0)
		fail(scene, size, "the typed line is not at the bottom");

	/* The cursor is there, at the bottom of the lines. */
	bounds_of(pixels, size, COLOR_CURSOR, &cursor);
	if (!cursor.found) {
		fail(scene, size, "no cursor");
		return;
	}
	line = (font_px(size, 110, 48) * 155 + 50) / 100;
	if (cursor.bottom > lowest->clip_bottom || cursor.bottom <= lowest->clip_bottom - line)
		fail(scene, size, "the cursor is not on the last line");
}

/* Draws the hint into its rectangle and checks the bar, the fill, the text and what is left. */
static void
check_hint(
	const struct size_spec *size,
	int on_picture,
	unsigned done,
	unsigned whole)
{
	static const char *const words = "Press any key for the start menu";
	struct zbl_menu_box box;
	struct zbl_canvas canvas;
	uint32_t *memory;
	uint32_t *pixels;
	size_t stride;
	size_t count;
	size_t index;
	uint32_t background;
	uint32_t bar;
	uint32_t fill;
	uint32_t ink;
	const uint32_t *row;
	int bar_width;
	int bar_height;
	int bar_left;
	int bar_top;
	int filled;
	int x;
	int y;
	int touched;
	int fills;
	int radius;

	background = 0x123456U;
	bar = on_picture ? 0xd3d5d9U : 0x2b323dU;
	fill = on_picture ? 0x2f6fb7U : 0x7fb2eaU;
	ink = on_picture ? 0x2f394cU : 0xedf1f6U;

	zbl_menu_hint_box(size->width, size->height, &box);
	if (box.width <= 0 || box.height <= 0 || box.left < 0 || box.top < 0 || box.left + box.width > (int)size->width || box.top + box.height > (int)size->height) {
		fail(NULL, size, "the box is not on the screen");
		return;
	}
	if (box.top + box.height != (int)size->height - share(size, 500))
		fail(NULL, size, "the space below the bar");

	stride = (size_t)box.width + 2U * GUARD;
	count = stride * ((size_t)box.height + 2U * GUARD);
	memory = malloc(count * sizeof(*memory));
	if (memory == NULL) {
		printf("out of memory\n");
		exit(2);
	}
	for (index = 0U; index < count; index++)
		memory[index] = GUARD_VALUE;
	pixels = memory + GUARD * stride + GUARD;
	for (y = 0; y < box.height; y++) {
		for (x = 0; x < box.width; x++)
			pixels[(size_t)y * stride + (size_t)x] = background;
	}
	record_count = 0U;
	zbl_canvas_init(&canvas, pixels, (uint32_t)box.width, (uint32_t)box.height, (uint32_t)stride);
	zbl_menu_hint_draw(&canvas, size->width, size->height, on_picture, done, whole);

	for (index = 0U; index < count; index++) {
		x = (int)(index % stride) - (int)GUARD;
		y = (int)(index / stride) - (int)GUARD;
		if (x >= 0 && x < box.width && y >= 0 && y < box.height)
			continue;
		if (memory[index] != GUARD_VALUE) {
			fail(NULL, size, "wrote past the box");
			break;
		}
	}

	bar_width = share(size, 1200);
	bar_height = share(size, 28);
	if (bar_height < 2)
		bar_height = 2;
	bar_left = ((int)size->width - bar_width) / 2 - box.left;
	bar_top = box.height - bar_height;
	radius = bar_height / 2;
	filled = (int)((uint64_t)bar_width * (done < whole ? done : whole) / whole);

	/* The bar's middle row has the bar's width, its fill starting at the left. */
	row = pixels + (size_t)(bar_top + bar_height / 2) * stride;
	touched = 0;
	for (x = 0; x < box.width; x++) {
		if (row[x] != background)
			touched++;
	}
	if (touched != bar_width)
		fail(NULL, size, "the bar's width");
	fills = 0;
	for (y = 0; y < box.height; y++) {
		for (x = 0; x < box.width; x++) {
			if (pixels[(size_t)y * stride + (size_t)x] == fill && y >= bar_top)
				fills++;
		}
	}
	if (filled == 0 && fills != 0)
		fail(NULL, size, "a fill with nothing done");
	if (filled > radius) {
		if (filled < bar_width - radius) {
			if (row[bar_left + filled - 1] != fill || row[bar_left + filled] != bar)
				fail(NULL, size, "the fill's width");
		} else if (row[bar_left + bar_width - 1 - radius] != fill) {
			fail(NULL, size, "the full fill");
		}
	}

	/* The room between the text and the bar keeps what the picture held. */
	for (y = bar_top - share(size, 100); y < bar_top; y++) {
		if (y < 0) {
			fail(NULL, size, "no room between the text and the bar");
			break;
		}
		for (x = 0; x < box.width; x++) {
			if (pixels[(size_t)y * stride + (size_t)x] != background) {
				fail(NULL, size, "the room between the text and the bar is drawn on");
				y = bar_top;
				break;
			}
		}
	}

	/* The text is the hint, in the middle, inside the box and above the bar. */
	if (record_count != 1U || strcmp(records[0].text, words) != 0 || records[0].color != ink) {
		fail(NULL, size, "the hint's text");
	} else {
		x = zbl_text_width(&zbl_font_regular, font_px(size, 115, 64), words, strlen(words));
		if (records[0].left + box.left < ((int)size->width - x) / 2 - 1 || records[0].left + box.left > ((int)size->width - x) / 2 + 1)
			fail(NULL, size, "the text is not in the middle");
		if (records[0].cut || records[0].bottom > bar_top - share(size, 100))
			fail(NULL, size, "the text's box");
	}
	free(memory);
}

/* Writes a picture as a PPM file. */
static void
write_ppm(
	const char *path,
	const uint32_t *pixels,
	uint32_t width,
	uint32_t height)
{
	FILE *file;
	uint32_t x;
	uint32_t y;
	uint32_t pixel;

	file = fopen(path, "wb");
	if (file == NULL) {
		printf("cannot write %s\n", path);
		exit(2);
	}
	fprintf(file, "P6\n%u %u\n255\n", width, height);
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++) {
			pixel = pixels[(size_t)y * (width + 2U * GUARD) + x];
			fputc((int)((pixel >> 16) & 0xffU), file);
			fputc((int)((pixel >> 8) & 0xffU), file);
			fputc((int)(pixel & 0xffU), file);
		}
	}
	fclose(file);
}

/* Writes pictures of the screens and of the hint at a few sizes. */
static void
pictures(
	const char *directory)
{
	static const struct size_spec shots[] = {
		{ 640U, 400U }, { 640U, 480U }, { 1366U, 768U }, { 1920U, 1080U }, { 3840U, 2160U }, { 1200U, 1920U }
	};
	static const char *const names[] = { "main", "choose", "options", "system", "system-off", "save", "failed", "typed", "list-middle", "long", "all-long", "console-600" };
	struct zbl_menu_box box;
	struct zbl_canvas canvas;
	char path[512];
	uint32_t *memory;
	uint32_t *screen;
	size_t stride;
	size_t count;
	size_t index;
	size_t s;
	size_t n;
	size_t k;
	int on_picture;

	for (s = 0U; s < sizeof(shots) / sizeof(shots[0]); s++) {
		for (n = 0U; n < sizeof(names) / sizeof(names[0]); n++) {
			for (k = 0U; k < SCENE_COUNT; k++) {
				if (strcmp(scenes[k].name, names[n]) != 0)
					continue;
				draw_scene(&scenes[k], &shots[s], &memory);
				stride = shots[s].width + 2U * GUARD;
				snprintf(path, sizeof(path), "%s/%s-%ux%u.ppm", directory, names[n], shots[s].width, shots[s].height);
				write_ppm(path, memory + GUARD * stride + GUARD, shots[s].width, shots[s].height);
				free(memory);
			}
		}

		/* The hint over a black screen and over a light one. */
		for (on_picture = 0; on_picture < 2; on_picture++) {
			stride = shots[s].width + 2U * GUARD;
			count = stride * (shots[s].height + 2U * GUARD);
			memory = malloc(count * sizeof(*memory));
			if (memory == NULL)
				exit(2);
			for (index = 0U; index < count; index++)
				memory[index] = on_picture ? 0xeceff3U : 0U;
			screen = memory + GUARD * stride + GUARD;
			zbl_menu_hint_box(shots[s].width, shots[s].height, &box);
			zbl_canvas_init(&canvas, screen + (size_t)box.top * stride + box.left, (uint32_t)box.width, (uint32_t)box.height, (uint32_t)stride);
			zbl_menu_hint_draw(&canvas, shots[s].width, shots[s].height, on_picture, 2U, 3U);
			snprintf(path, sizeof(path), "%s/hint%s-%ux%u.ppm", directory, on_picture ? "-picture" : "", shots[s].width, shots[s].height);
			write_ppm(path, screen, shots[s].width, shots[s].height);
			free(memory);
		}
	}
}

/* Fills a buffer with a pattern repeated, cut to count bytes. */
static void
fill_texts(
	char *bytes,
	size_t count,
	const char *pattern)
{
	size_t length;
	size_t i;

	length = strlen(pattern);
	for (i = 0U; i < count; i++)
		bytes[i] = pattern[i % length];
	bytes[count] = '\0';
}

int
main(
	int argc,
	char **argv)
{
	size_t s;
	size_t n;
	unsigned checks;

	fill_texts(long_line, 4096U, "name.of.a.setting=a-value-that-goes-on-and-on ");
	fill_texts(long_warning, 255U, "Something is not right with the settings. ");
	fill_texts(long_sub, 255U, "Words under the title of the screen. ");
	fill_texts(long_note, 255U, "A note about what happens next. ");
	fill_texts(long_name, 127U, "a-very-long-name-of-a-file-");
	fill_texts(long_detail, 127U, "right-hand-words-without-end-");
	fill_texts(long_typed, 127U, "xe.native=off ");

	checks = 0U;
	for (s = 0U; s < SIZE_COUNT; s++) {
		check_colors(&sizes[s]);
		checks++;
		for (n = 0U; n < SCENE_COUNT; n++) {
			check_scene(&scenes[n], &sizes[s]);
			checks++;
		}
		check_hint(&sizes[s], 0, 0U, 1000U);
		check_hint(&sizes[s], 0, 500U, 1000U);
		check_hint(&sizes[s], 0, 1000U, 1000U);
		check_hint(&sizes[s], 1, 500U, 1000U);
		check_hint(&sizes[s], 1, 5000000U, 100000000U);
		checks += 5U;
	}

	if (argc > 1)
		pictures(argv[1]);

	if (failures != 0U) {
		printf("FAIL: %u failures\n", failures);
		return 1;
	}
	printf("checks: %u\n", checks);
	printf("PASS\n");
	return 0;
}
