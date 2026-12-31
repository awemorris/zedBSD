/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check for the installer's free spaces: the free ranges of a disk
 * with and without partitions marked for deletion, the refusals of the
 * ways of using a disk, S4's choice and marks, the sizes of the three
 * partitions, the request sent and what S10 lists; and the words and
 * colours that S2, S3, S8 and the deletion's dialog draw (screens.c, the
 * widgets and the canvas stubbed).  The expected numbers are worked out by
 * hand from the layouts given here.
 */

#include "userland/desktop/installer/flow.c"

#include <uapi/block.h>
#include <uapi/gpt-type.h>

#include "userland/desktop/artwork/mark.h"

#include <stdio.h>
#include <string.h>

/* The base unit's bytes the catalog of the test holds. */
#define TEST_BASE_BYTES		(4ULL * INST_GIB)

/* The most texts one drawn frame records, and the longest of one. */
#define TEST_TEXTS		128U
#define TEST_TEXT_MAX		512U

/* The colours of the theme that the checks tell apart. */
#define TEST_ACCENT		KL_RGB(0x0000aa)
#define TEST_DANGER		KL_RGB(0xaa0000)
#define TEST_BAD		KL_RGB(0xcc2200)

/* One text a frame drew, with its colour. */
struct test_drawn {
	char text[TEST_TEXT_MAX];
	kl_color color;
};

/* Count of failed assertions reported by the run. */
static int test_failures;

/* The application under test. */
static struct inst_app test_app;

/* The last request the flow sent to the helper. */
static char test_request[INST_REQUEST_MAX];

/* The texts of the last frame drawn, and the colours of the dialog it showed (0 with none). */
static struct test_drawn test_drawn[TEST_TEXTS];
static unsigned test_drawn_count;
static kl_color test_dialog_accent;
static char test_dialog_button[TEST_TEXT_MAX];

/* The theme the frames are drawn with. */
static const struct kl_theme test_theme = {
	.accent = TEST_ACCENT,
	.danger = TEST_DANGER,
	.bad = TEST_BAD,
	.control_height = 30,
	.switch_width = 40,
	.switch_height = 22
};

static void test_check(int condition, const char *what);
static void test_disk(uint32_t sector_bytes, uint64_t mib, const char *table);
static void test_part(unsigned slot, uint64_t start_mib, uint64_t end_mib, const char *type);
static void test_part_sectors(unsigned slot, uint64_t start, uint64_t sectors, const char *type);
static void test_mark(unsigned slot);
static void test_rooms(const char *what, uint32_t sector_bytes, unsigned count, const uint64_t (*expected)[2]);
static void test_windows(uint32_t sector_bytes);
static void test_off_grid(uint32_t sector_bytes);
static void test_chosen(void);
static void test_refusals(void);
static void test_refusal(const char *what, const char *got, const char *expected);
static void test_next(const char *what, enum inst_screen screen, const char *expected);
static void test_size_field(const char *what, const char *expected);
static void test_sizes(void);
static void test_order(void);
static void test_default_room(void);
static void test_marks(void);
static void test_request_text(void);
static void test_field_values(void);
static void test_parse(void);
static void test_switch_ways(void);
static void test_damaged(void);
static void test_delete_dialog(void);
static void test_failed_disk(void);
static void test_failed_draw(const char *what, const char *state, const char *fail, int unchanged);
static void test_draw(enum inst_screen screen);
static const struct test_drawn *test_find(const char *words);
static void test_record(const char *text, size_t length, kl_color color);

/*
 * Stubs for installer symbols outside flow.c and disk.c.
 */
void
inst_log(
	const char *format,
	...)
{
	/* Discards log output during the host test. */
	(void)format;
}

int
inst_helper_probe(
	struct inst_app *app)
{
	/* Pretends the helper started a probe. */
	(void)app;
	return 0;
}

int
inst_helper_releases(
	struct inst_app *app)
{
	/* Pretends the helper started a release listing. */
	(void)app;
	return 0;
}

int
inst_helper_download(
	struct inst_app *app,
	const char *tag)
{
	/* Pretends the helper started a download. */
	(void)app;
	(void)tag;
	return 0;
}

void
inst_helper_stop(
	struct inst_app *app)
{
	/* Nothing to stop in the host test. */
	(void)app;
}

int
inst_helper_request(
	struct inst_app *app,
	uint32_t disk,
	enum inst_job job,
	const char *request)
{
	/* Keeps the request for the checks. */
	(void)app;
	(void)disk;
	(void)job;
	(void)snprintf(test_request, sizeof(test_request), "%s", request);
	return 0;
}

int
inst_helper_passkey(
	struct inst_app *app,
	const char *request)
{
	/* No security chip is asked in this test. */
	(void)app;
	(void)request;
	return 0;
}

void
inst_helper_end_session(
	struct inst_app *app)
{
	/* No session runs in the host test. */
	(void)app;
}

int
inst_helper_busy(
	const struct inst_app *app)
{
	/* The stub helper is never busy. */
	(void)app;
	return 0;
}

int
inst_catalog_read(
	struct inst_catalog *catalog)
{
	/* Pretends the catalog could not be read. */
	(void)catalog;
	return -1;
}

void
inst_catalog_choose(
	struct inst_catalog *catalog)
{
	/* Nothing to close over in the host test. */
	(void)catalog;
}

int
inst_item_by_dependency(
	const struct inst_catalog *catalog,
	unsigned item)
{
	/* No item depends on another in the host test. */
	(void)catalog;
	(void)item;
	return 0;
}

int
inst_catalog_unit_find(
	const struct inst_catalog *catalog,
	const char *name)
{
	int same;

	/* The only unit of the test is the base. */
	(void)catalog;
	same = strcmp(name, "base");
	if (same == 0)
		return 0;
	return -1;
}

int
inst_catalog_has(
	const struct inst_catalog *catalog,
	const char *unit)
{
	/* No firmware is selected in the host test. */
	(void)catalog;
	(void)unit;
	return 0;
}

void
inst_packages_read(
	struct inst_app *app)
{
	/* Leaves the package list empty in the host test. */
	(void)app;
}

uint64_t
kl_clock_us(void)
{
	/* Returns a constant timestamp. */
	return 0ULL;
}

void
kl_scroll_move_to(
	struct kl_scroll *scroll,
	double x,
	double y,
	int glide,
	uint64_t now_us)
{
	/* No UI scroller exists in the host test. */
	(void)scroll;
	(void)x;
	(void)y;
	(void)glide;
	(void)now_us;
}

void
kl_ui_clear_focus(
	struct kl_ui *ui)
{
	/* No UI focus exists in the host test. */
	(void)ui;
}

void
kl_field_set(
	struct kl_field *field,
	const char *text)
{
	/* Stores the text in the field. */
	(void)snprintf(field->text, sizeof(field->text), "%s", text);
	field->length = strlen(field->text);
}

void
kl_field_set_limit(
	struct kl_field *field,
	size_t limit)
{
	/* Records the field length limit. */
	field->limit = limit;
}

struct kl_system *
kl_app_system(
	struct kl_app *app)
{
	/* No system object exists in the host test. */
	(void)app;
	return NULL;
}

int
kl_system_power_action(
	struct kl_system *system,
	unsigned action,
	uint32_t *request)
{
	/* Power actions are unsupported in the host test. */
	(void)system;
	(void)action;
	(void)request;
	return ENOTSUP;
}

void
inst_control(
	struct inst_app *app,
	const char *name,
	const struct kl_rect *rect,
	int enabled)
{
	/* No log of the controls in the host test. */
	(void)app;
	(void)name;
	(void)rect;
	(void)enabled;
}

int
inst_license_load(
	struct inst_app *app,
	unsigned index)
{
	/* No licence file in the host test. */
	(void)app;
	(void)index;
	return 0;
}

void
inst_license_close(
	struct inst_app *app)
{
	/* No licence is open in the host test. */
	(void)app;
}

/* The canvas draws nothing. */
void
kl_canvas_circle(struct kl_canvas *canvas, float cx, float cy, float radius, kl_color color)
{
	(void)canvas;
	(void)cx;
	(void)cy;
	(void)radius;
	(void)color;
}

void
kl_canvas_clip_pop(struct kl_canvas *canvas)
{
	(void)canvas;
}

void
kl_canvas_clip_push(struct kl_canvas *canvas, const struct kl_rect *rect)
{
	(void)canvas;
	(void)rect;
}

void
kl_canvas_fill(struct kl_canvas *canvas, const struct kl_rect *rect, kl_color color)
{
	(void)canvas;
	(void)rect;
	(void)color;
}

void
kl_canvas_gradient(struct kl_canvas *canvas, const struct kl_rect *rect, kl_color top, kl_color bottom)
{
	(void)canvas;
	(void)rect;
	(void)top;
	(void)bottom;
}

void
kl_canvas_mask(struct kl_canvas *canvas, int x, int y, const uint8_t *mask, int width, int height, size_t stride, kl_color color)
{
	(void)canvas;
	(void)x;
	(void)y;
	(void)mask;
	(void)width;
	(void)height;
	(void)stride;
	(void)color;
}

void
kl_canvas_ring(struct kl_canvas *canvas, float cx, float cy, float radius, float thickness, float fraction, kl_color color)
{
	(void)canvas;
	(void)cx;
	(void)cy;
	(void)radius;
	(void)thickness;
	(void)fraction;
	(void)color;
}

void
kl_canvas_round(struct kl_canvas *canvas, float x, float y, float width, float height, float radius, kl_color color)
{
	(void)canvas;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	(void)radius;
	(void)color;
}

void
kl_canvas_round_border(struct kl_canvas *canvas, float x, float y, float width, float height, float radius, float thickness, kl_color color)
{
	(void)canvas;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	(void)radius;
	(void)thickness;
	(void)color;
}

kl_color
kl_color_mix(kl_color from, kl_color to, float amount)
{
	(void)to;
	(void)amount;
	return from;
}

void
kl_mark_raster(unsigned layer, unsigned pixels, uint8_t *coverage, size_t stride)
{
	(void)layer;
	(void)pixels;
	(void)coverage;
	(void)stride;
}

/* The widgets draw nothing and are not pressed; the dialog's colours and main button are kept. */
int
kl_header(const struct kl_style *style, int x, int y, int width, const char *title, const char *summary)
{
	(void)style;
	(void)x;
	(void)width;
	test_record(title, strlen(title), 0U);
	(void)summary;
	return y + 60;
}

int
kl_button(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *rect, const char *label, unsigned flags)
{
	(void)ui;
	(void)style;
	(void)id;
	(void)rect;
	(void)label;
	(void)flags;
	return 0;
}

int
kl_button_width(const struct kl_style *style, const char *label)
{
	(void)style;
	(void)label;
	return 80;
}

int
kl_dialog(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *area, const char *title, const char *body, const char *const *labels, int count)
{
	(void)ui;
	(void)id;
	(void)area;
	(void)title;
	(void)body;
	(void)count;
	test_dialog_accent = style->theme->accent;
	(void)snprintf(test_dialog_button, sizeof(test_dialog_button), "%s", labels[0]);
	return -1;
}

unsigned
kl_field(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *rect, struct kl_field *field, const char *placeholder)
{
	(void)ui;
	(void)style;
	(void)id;
	(void)rect;
	(void)field;
	(void)placeholder;
	return 0U;
}

void
kl_panel(const struct kl_style *style, const struct kl_rect *rect, int sidebar)
{
	(void)style;
	(void)rect;
	(void)sidebar;
}

void
kl_progress(const struct kl_style *style, const struct kl_rect *rect, double fraction, uint64_t now_us)
{
	(void)style;
	(void)rect;
	(void)fraction;
	(void)now_us;
}

int
kl_row(const struct kl_style *style, int x, int y, int width, const char *label, const char *value, int last)
{
	(void)style;
	(void)x;
	(void)width;
	(void)label;
	(void)value;
	(void)last;
	return y + 30;
}

int
kl_scroll_draw_bars(const struct kl_scroll *scroll, struct kl_canvas *canvas, const struct kl_rect *viewport, const struct kl_theme *theme, uint64_t now_us)
{
	(void)scroll;
	(void)canvas;
	(void)viewport;
	(void)theme;
	(void)now_us;
	return 0;
}

void
kl_scroll_set_size(struct kl_scroll *scroll, double content_width, double content_height, double viewport_width, double viewport_height)
{
	(void)scroll;
	(void)content_width;
	(void)content_height;
	(void)viewport_width;
	(void)viewport_height;
}

int
kl_switch(struct kl_ui *ui, const struct kl_style *style, uint32_t id, int x, int y, int *on, unsigned flags)
{
	(void)ui;
	(void)style;
	(void)id;
	(void)x;
	(void)y;
	(void)on;
	(void)flags;
	return 0;
}

/* The text is one line whatever its width, and each draw is recorded with its colour. */
size_t
kl_text_break(struct kl_text *text, const char *string, unsigned pixels, int bold, int width)
{
	(void)text;
	(void)pixels;
	(void)bold;
	(void)width;
	return strlen(string);
}

int
kl_text_center(unsigned pixels, int top, int height)
{
	(void)pixels;
	(void)height;
	return top;
}

int
kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color)
{
	(void)text;
	(void)canvas;
	(void)baseline;
	(void)pixels;
	(void)bold;
	test_record(string, length, color);
	return x;
}

int
kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color)
{
	(void)text;
	(void)canvas;
	(void)baseline;
	(void)pixels;
	(void)bold;
	(void)width;
	test_record(string, strlen(string), color);
	return x;
}

void
kl_text_metrics(struct kl_text *text, unsigned pixels, struct kl_text_line *line)
{
	(void)text;
	(void)pixels;
	line->ascent = 11;
	line->descent = 3;
	line->height = 14;
}

int
kl_text_width(struct kl_text *text, const char *string, size_t length, unsigned pixels, int bold)
{
	(void)text;
	(void)string;
	(void)pixels;
	(void)bold;
	return (int)length;
}

unsigned
kl_ui_hit(struct kl_ui *ui, uint32_t id, uint32_t index, const struct kl_rect *rect)
{
	(void)ui;
	(void)id;
	(void)index;
	(void)rect;
	return 0U;
}

unsigned
kl_ui_hit_still(struct kl_ui *ui, uint32_t id, uint32_t index, const struct kl_rect *rect)
{
	(void)ui;
	(void)id;
	(void)index;
	(void)rect;
	return 0U;
}

void
kl_ui_set_focus(struct kl_ui *ui, uint32_t id, uint32_t index)
{
	(void)ui;
	(void)id;
	(void)index;
}

void
kl_ui_scroll_region(struct kl_ui *ui, uint32_t id, const struct kl_rect *rect, struct kl_scroll *scroll)
{
	(void)ui;
	(void)id;
	(void)rect;
	(void)scroll;
}

/*
 * Runs the checks.
 */
int
main(void)
{
	/* The catalog: the base unit's size. */
	memset(&test_app, 0, sizeof(test_app));
	test_app.catalog.unit[0].bytes = TEST_BASE_BYTES;
	test_app.catalog.unit_count = 1U;

	/* Runs the suites and summarizes the result. */
	test_windows(512U);
	test_windows(4096U);
	test_off_grid(512U);
	test_off_grid(4096U);
	test_chosen();
	test_refusals();
	test_sizes();
	test_order();
	test_default_room();
	test_marks();
	test_request_text();
	test_field_values();
	test_parse();
	test_switch_ways();
	test_damaged();
	test_delete_dialog();
	test_failed_disk();
	printf("installer-free-space-host-test: %s (%d failures)\n",
	       test_failures == 0 ? "PASS" : "FAIL",
	       test_failures);
	if (test_failures != 0)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
}

/* Records one assertion outcome. */
static void
test_check(
	int condition,
	const char *what)
{
	/* Prints ok or FAIL and counts failures. */
	if (condition) {
		printf("ok %s\n", what);
		return;
	}
	printf("FAIL %s\n", what);
	test_failures++;
}

/* Makes the probe hold one disk of a size in MiB, with no partitions and no marks. */
static void
test_disk(
	uint32_t sector_bytes,
	uint64_t mib,
	const char *table)
{
	struct inst_disk *disk;

	/* An empty probe of one disk. */
	memset(&test_app.probe, 0, sizeof(test_app.probe));
	test_app.removed_count = 0U;
	test_app.has_room = 0;
	disk = &test_app.probe.disk[0];
	(void)snprintf(disk->name, sizeof(disk->name), "nvme0n1");
	disk->registration = 7U;
	disk->sector_bytes = sector_bytes;
	disk->sectors = mib * INST_MIB / sector_bytes;
	(void)snprintf(disk->table, sizeof(disk->table), "%s", table);
	test_app.probe.disk_count = 1U;
}

/* Adds a partition between two places given in MiB. */
static void
test_part(
	unsigned slot,
	uint64_t start_mib,
	uint64_t end_mib,
	const char *type)
{
	uint64_t per;

	/* The sectors of a MiB on the disk. */
	per = INST_MIB / test_app.probe.disk[0].sector_bytes;
	test_part_sectors(slot, start_mib * per, (end_mib - start_mib) * per, type);
}

/* Adds a partition given in sectors. */
static void
test_part_sectors(
	unsigned slot,
	uint64_t start,
	uint64_t sectors,
	const char *type)
{
	struct inst_part *part;

	/* The next partition of the disk. */
	part = &test_app.probe.part[test_app.probe.part_count];
	part->disk = 7U;
	part->slot = slot;
	part->start = start;
	part->sectors = sectors;
	(void)snprintf(part->type, sizeof(part->type), "%s", type);
	(void)snprintf(part->partuuid, sizeof(part->partuuid), "11111111-2222-4333-8444-%012u", slot);
	test_app.probe.part_count++;
	test_app.probe.disk[0].part_count++;
}

/* Marks the partition of a slot for deletion. */
static void
test_mark(
	unsigned slot)
{
	unsigned i;

	/* The partition with the slot. */
	for (i = 0; i < test_app.probe.part_count; i++) {
		if (test_app.probe.part[i].slot != slot)
			continue;
		inst_tuple_of(&test_app.probe.part[i], &test_app.removed[test_app.removed_count]);
		test_app.removed_count++;
	}
}

/* Checks the free ranges: each as its first and last-plus-one place in MiB. */
static void
test_rooms(
	const char *what,
	uint32_t sector_bytes,
	unsigned count,
	const uint64_t (*expected)[2])
{
	struct inst_room room[16];
	uint64_t per;
	unsigned found;
	unsigned i;
	int matched;

	/* The ranges the installer finds. */
	found = inst_rooms(&test_app, &test_app.probe.disk[0], room, 16U);
	per = INST_MIB / sector_bytes;
	matched = found == count;
	for (i = 0; matched && i < count; i++) {
		if (room[i].start != expected[i][0] * per || room[i].sectors != (expected[i][1] - expected[i][0]) * per)
			matched = 0;
	}
	if (!matched) {
		printf("  found %u:", found);
		for (i = 0; i < found; i++)
			printf(" [%llu,+%llu]", (unsigned long long)room[i].start, (unsigned long long)room[i].sectors);
		printf("\n");
	}
	test_check(matched, what);
}

/*
 * A disk of the Windows shape of 100000 MiB: an ESP [1,101), a reserved
 * partition [101,117), data [117,40117), free [40117,60117), data
 * [60117,99000), free [99000,99200), recovery [99200,99950) and free up
 * to the last MiB, which the backup table keeps.
 */
static void
test_windows(
	uint32_t sector_bytes)
{
	static const uint64_t none[][2] = { { 40117, 60117 }, { 99000, 99200 }, { 99950, 99999 } };
	static const uint64_t last_data[][2] = { { 40117, 99200 }, { 99950, 99999 } };
	static const uint64_t both_ends[][2] = { { 40117, 99999 } };
	static const uint64_t first_data[][2] = { { 117, 60117 }, { 99000, 99200 }, { 99950, 99999 } };
	static const uint64_t all[][2] = { { 1, 99999 } };
	char what[128];

	/* The layout. */
	test_disk(sector_bytes, 100000U, "gpt");
	test_part(1U, 1U, 101U, KERN_GPT_TYPE_EFI_SYSTEM);
	test_part(2U, 101U, 117U, KERN_GPT_TYPE_MICROSOFT_RESERVED);
	test_part(3U, 117U, 40117U, KERN_GPT_TYPE_BASIC_DATA);
	test_part(4U, 60117U, 99000U, KERN_GPT_TYPE_BASIC_DATA);
	test_part(5U, 99200U, 99950U, KERN_GPT_TYPE_WINDOWS_RECOVERY);

	/* No mark: the three free ranges. */
	(void)snprintf(what, sizeof(what), "%u: rooms with no mark", sector_bytes);
	test_rooms(what, sector_bytes, 3U, none);

	/* The last data marked joins the free range before and after it. */
	test_mark(4U);
	(void)snprintf(what, sizeof(what), "%u: the last data marked joins both sides", sector_bytes);
	test_rooms(what, sector_bytes, 2U, last_data);

	/* The recovery marked too: one range to the end. */
	test_mark(5U);
	(void)snprintf(what, sizeof(what), "%u: the recovery marked too", sector_bytes);
	test_rooms(what, sector_bytes, 1U, both_ends);

	/* The first data alone: the range begins after the reserved partition. */
	test_app.removed_count = 0U;
	test_mark(3U);
	(void)snprintf(what, sizeof(what), "%u: the first data marked", sector_bytes);
	test_rooms(what, sector_bytes, 3U, first_data);

	/* Every partition marked: the whole disk between its first and last MiB. */
	test_mark(1U);
	test_mark(2U);
	test_mark(4U);
	test_mark(5U);
	(void)snprintf(what, sizeof(what), "%u: every partition marked", sector_bytes);
	test_rooms(what, sector_bytes, 1U, all);
}

/* A partition off the MiB grid cuts its neighbours' free ranges inwards. */
static void
test_off_grid(
	uint32_t sector_bytes)
{
	static const uint64_t expected[][2] = { { 1, 200 }, { 301, 999 } };
	static const uint64_t marked[][2] = { { 1, 999 } };
	char what[128];
	uint64_t per;

	/* One partition from 200 MiB and 3 sectors to 300 MiB and 3 sectors, on 1000 MiB. */
	per = INST_MIB / sector_bytes;
	test_disk(sector_bytes, 1000U, "gpt");
	test_part_sectors(1U, 200U * per + 3U, 100U * per, KERN_GPT_TYPE_BASIC_DATA);
	(void)snprintf(what, sizeof(what), "%u: off-grid partition", sector_bytes);
	test_rooms(what, sector_bytes, 2U, expected);

	/* Marked, it leaves the disk whole. */
	test_mark(1U);
	(void)snprintf(what, sizeof(what), "%u: off-grid partition marked", sector_bytes);
	test_rooms(what, sector_bytes, 1U, marked);
}

/* The chosen free range is the one starting where it was chosen. */
static void
test_chosen(void)
{
	struct inst_room room;
	int chosen;

	/* A partition [1000,2000) on 4000 MiB, with 512-byte sectors. */
	test_disk(512U, 4000U, "gpt");
	test_part(1U, 1000U, 2000U, KERN_GPT_TYPE_BASIC_DATA);

	/* No choice. */
	chosen = inst_room_chosen(&test_app, &test_app.probe.disk[0], &room);
	test_check(chosen == 0, "no room chosen");

	/* The range after the partition. */
	test_app.has_room = 1;
	test_app.room_start = 2000U * 2048U;
	chosen = inst_room_chosen(&test_app, &test_app.probe.disk[0], &room);
	test_check(chosen == 1 && room.sectors == 1999U * 2048U, "chosen room found");

	/* A start no range has any more. */
	test_app.room_start = 1500U * 2048U;
	chosen = inst_room_chosen(&test_app, &test_app.probe.disk[0], &room);
	test_check(chosen == 0, "a gone room is not chosen");

	/* The partition is removed only while marked. */
	chosen = inst_part_removed(&test_app, &test_app.probe.part[0]);
	test_check(chosen == 0, "an unmarked partition");
	test_mark(1U);
	chosen = inst_part_removed(&test_app, &test_app.probe.part[0]);
	test_check(chosen == 1, "a marked partition");
}

/* Checks a refusal against the words expected (NULL for none). */
static void
test_refusal(
	const char *what,
	const char *got,
	const char *expected)
{
	int matched;

	/* Both none, or the same words. */
	matched = 0;
	if (got == NULL && expected == NULL)
		matched = 1;
	if (got != NULL && expected != NULL && strcmp(got, expected) == 0)
		matched = 1;
	if (!matched)
		printf("  got: %s\n", got != NULL ? got : "(none)");
	test_check(matched, what);
}

/*
 * The refusals of S2 and S3.  The base unit of 4 GiB needs a root of
 * 4 GiB, a tenth and 1 GiB (5798205849 bytes, 5529.6 MiB); with 512 MiB of
 * ESP and 16 GiB of swap a free space needs 22425.6 MiB, so 22426 MiB.
 */
static void
test_refusals(void)
{
	const struct inst_disk *disk;
	const char *gpt_only;
	uint64_t least;

	/* The smallest size of a free space. */
	least = inst_free_least_bytes(&test_app);
	test_check(least == 22426ULL * INST_MIB, "the least free size");

	/* S2: the free space's size and the first and last MiB (22428 MiB). */
	disk = &test_app.probe.disk[0];
	test_disk(512U, 22428U, "gpt");
	test_refusal("S2 just large enough", inst_disk_refusal(&test_app, disk), NULL);
	test_app.probe.disk[0].sectors--;
	test_refusal("S2 one sector less", inst_disk_refusal(&test_app, disk), "This disk is too small.");

	/* S3 whole: 512 MiB, 16 GiB, 5529.6 MiB and 3 MiB (22428.6 MiB). */
	test_disk(512U, 22429U, "gpt");
	test_refusal("whole just large enough", inst_whole_refusal(&test_app, disk), NULL);
	test_disk(512U, 22428U, "gpt");
	test_refusal("whole a MiB short", inst_whole_refusal(&test_app, disk), "The disk is too small to use this way.");

	/* S3 free: no GPT, and a table with restrictions. */
	gpt_only = "Free space can be used only on a disk with a GPT partition table. Use the whole disk instead.";
	test_disk(512U, 100000U, "mbr");
	test_refusal("free on MBR", inst_free_refusal(&test_app, disk), gpt_only);
	test_disk(512U, 100000U, "none");
	test_refusal("free without a table", inst_free_refusal(&test_app, disk), gpt_only);
	test_disk(512U, 100000U, "gpt");
	test_app.probe.disk[0].restrictions = 1U;
	test_refusal("free on a table with one damaged copy", inst_free_refusal(&test_app, disk),
		     "One of the two copies of the disk's partition table is damaged. \"diskpart repair\" in a terminal can repair it.");
	test_app.probe.disk[0].restrictions = 2U;
	test_refusal("free on a table the editor cannot change", inst_free_refusal(&test_app, disk), "The disk's partition table cannot be edited here.");
	test_app.probe.disk[0].restrictions = 3U;
	test_refusal("free on a table with both restrictions", inst_free_refusal(&test_app, disk), "The disk's partition table cannot be edited here.");

	/* S3 free: another installation and an ESP not read are no reason. */
	test_disk(512U, 100000U, "gpt");
	test_part(1U, 1U, 101U, KERN_GPT_TYPE_EFI_SYSTEM);
	test_part(2U, 101U, 2000U, KERN_GPT_TYPE_ZEDBSD_UFS);
	test_app.probe.part[1].fat = 1;
	test_app.probe.part[1].cfg = INST_YES;
	test_app.probe.part[1].zedbsd_loader = INST_YES;
	test_refusal("free beside another installation", inst_free_refusal(&test_app, disk), NULL);
}

/* Checks why Next is not offered on a screen (NULL when it is). */
static void
test_next(
	const char *what,
	enum inst_screen screen,
	const char *expected)
{
	const char *reason;

	/* The screen's refusal. */
	test_app.screen = screen;
	reason = inst_next_refusal(&test_app);
	test_refusal(what, reason, expected);
}

/* Checks the text of the size field. */
static void
test_size_field(
	const char *what,
	const char *expected)
{
	int same;

	/* The field holds exactly it. */
	same = strcmp(test_app.room_size.text, expected);
	if (same != 0)
		printf("  field: %s\n", test_app.room_size.text);
	test_check(same == 0, what);
}

/*
 * The sizes of a free space: of T MiB the ESP takes 512, the swap
 * partition 16384, and the root the rest.  The smallest is 22426 MiB,
 * told as 22 GiB.
 */
static void
test_sizes(void)
{
	static const uint64_t table[][2] = { { 204800, 187904 }, { 65536, 48640 }, { 32768, 15872 }, { 22528, 5632 } };
	const char *reason;
	char text[32];
	char what[128];
	uint64_t bytes;
	uint64_t swap;
	unsigned i;
	int sized;

	/* A disk of 300000 MiB with an ESP: one free space of 299898 MiB, chosen. */
	test_disk(512U, 300000U, "gpt");
	test_part(1U, 1U, 101U, KERN_GPT_TYPE_EFI_SYSTEM);
	test_app.probe.disk[0].entries = 1U;
	test_app.disk = 7U;
	test_app.whole = 0;
	test_app.has_room = 1;
	test_app.room_start = 101U * 2048U;
	swap = inst_whole_swap_bytes(&test_app, &test_app.probe.disk[0]);
	test_check(swap == 16384ULL * INST_MIB, "the swap partition is 16 GiB");

	/* Each row of the table. */
	for (i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
		(void)snprintf(text, sizeof(text), "%llu MiB", (unsigned long long)table[i][0]);
		kl_field_set(&test_app.room_size, text);
		sized = inst_free_size(&test_app, &bytes, &reason);
		(void)snprintf(what, sizeof(what), "size %llu MiB taken", (unsigned long long)table[i][0]);
		test_check(sized == 1 && bytes == table[i][0] * INST_MIB, what);
		bytes = flow_root_bytes(&test_app);
		(void)snprintf(what, sizeof(what), "root of %llu MiB is %llu MiB", (unsigned long long)table[i][0], (unsigned long long)table[i][1]);
		test_check(bytes == table[i][1] * INST_MIB, what);
	}

	/* The smallest, and 1 MiB less. */
	kl_field_set(&test_app.room_size, "22426 MiB");
	test_next("the smallest size", INST_S4, NULL);
	kl_field_set(&test_app.room_size, "22425 MiB");
	test_next("a MiB below the smallest", INST_S4, "At least 22 GiB is needed. Choose a larger size, or delete a partition.");
	test_next("the same on S8", INST_S8, "At least 22 GiB is needed. Choose a larger size, or delete a partition.");
}

/* S3's and S4's reasons in their order. */
static void
test_order(void)
{
	const char *table_full;

	/* A free space of 299898 MiB; nothing chosen and a text not read. */
	table_full = "The disk's partition table has no room for three more partitions. Delete a partition.";
	test_disk(512U, 300000U, "gpt");
	test_part(1U, 1U, 101U, KERN_GPT_TYPE_EFI_SYSTEM);
	test_app.disk = 7U;
	test_app.whole = -1;
	test_next("S3 nothing chosen", INST_S3, "Choose how to use the disk.");
	test_app.whole = 0;
	test_next("S3 free", INST_S3, NULL);

	/* The table's room comes first: 14 entries stay, and 3 more do not fit in 16. */
	test_app.probe.disk[0].entries = 14U;
	test_app.has_room = 0;
	kl_field_set(&test_app.room_size, "junk");
	test_next("S4 table full", INST_S4, table_full);

	/* One of them deleted leaves 13. */
	test_mark(1U);
	test_next("S4 no room chosen", INST_S4, "Choose a free space.");
	test_app.removed_count = 0U;
	test_app.probe.disk[0].entries = 1U;

	/* Then the text, then the fit. */
	test_app.has_room = 1;
	test_app.room_start = 101U * 2048U;
	test_next("S4 text not read", INST_S4, "Enter a size, such as 100 GiB.");
	kl_field_set(&test_app.room_size, "299899 MiB");
	test_next("S4 more than the free space", INST_S4, "The size does not fit in the free space chosen.");
	kl_field_set(&test_app.room_size, "299898 MiB");
	test_next("S4 all of the free space", INST_S4, NULL);
}

/* S4 opens with the largest free space that is enough, and Use half stays enough. */
static void
test_default_room(void)
{
	/* Free spaces of 29899 MiB at 101 and 39999 MiB at 60000. */
	test_disk(512U, 100000U, "gpt");
	test_part(1U, 1U, 101U, KERN_GPT_TYPE_EFI_SYSTEM);
	test_part(2U, 30000U, 60000U, KERN_GPT_TYPE_BASIC_DATA);
	test_app.disk = 7U;
	test_app.whole = 0;
	test_app.screen = INST_S3;
	inst_next(&test_app);
	test_check(test_app.screen == INST_S4 && test_app.has_room && test_app.room_start == 60000U * 2048U, "the largest free space chosen");
	test_size_field("its whole size, a tenth cut down", "39.0 GiB");

	/* Half is below the smallest; 21.9 GiB would read back short of it. */
	inst_room_use(&test_app, 1);
	test_size_field("half would be too small, so the smallest in GiB", "22.0 GiB");
	inst_room_use(&test_app, 0);
	test_size_field("all again", "39.0 GiB");

	/* S4 left and entered again keeps what was typed. */
	kl_field_set(&test_app.room_size, "30000 MiB");
	inst_back(&test_app);
	inst_next(&test_app);
	test_size_field("the size typed stays", "30000 MiB");

	/* A free space of 200 GiB is written in GiB, its half too. */
	test_disk(512U, 204902U, "gpt");
	test_part(1U, 1U, 101U, KERN_GPT_TYPE_EFI_SYSTEM);
	test_app.screen = INST_S3;
	inst_next(&test_app);
	test_size_field("200 GiB", "200 GiB");
	inst_room_use(&test_app, 1);
	test_size_field("half of it", "100 GiB");

	/* No free space that is enough: nothing is chosen. */
	test_disk(512U, 20000U, "gpt");
	test_app.screen = INST_S3;
	inst_next(&test_app);
	test_check(test_app.screen == INST_S4 && !test_app.has_room, "nothing chosen when nothing is enough");
	test_next("then a free space is asked", INST_S4, "Choose a free space.");
}

/*
 * Marks on a disk of 100000 MiB: an ESP [1,101), data [101,40101), free
 * [40101,60101), data [60101,99000) and free [99000,99999).
 */
static void
test_marks(void)
{
	test_disk(512U, 100000U, "gpt");
	test_part(1U, 1U, 101U, KERN_GPT_TYPE_EFI_SYSTEM);
	test_part(2U, 101U, 40101U, KERN_GPT_TYPE_BASIC_DATA);
	test_part(3U, 60101U, 99000U, KERN_GPT_TYPE_BASIC_DATA);
	test_app.probe.disk[0].entries = 3U;
	test_app.disk = 7U;
	test_app.whole = 0;
	test_app.screen = INST_S3;
	inst_next(&test_app);
	test_check(!test_app.has_room, "20000 MiB is not enough");

	/* The last data deleted: the selection moves to the joined space. */
	inst_tuple_of(&test_app.probe.part[2], &test_app.selected);
	test_app.has_selected = 1;
	test_app.erase_agreed = 1;
	test_app.dialog = INST_DIALOG_DELETE;
	inst_dialog_answer(&test_app, 0);
	test_check(test_app.removed_count == 1U && !test_app.has_selected && !test_app.erase_agreed, "marked, the agreement asked again");
	test_check(test_app.has_room && test_app.room_start == 40101U * 2048U, "the joined space chosen");
	test_size_field("all 59898 MiB of it", "58.4 GiB");

	/* The dialog's other answer marks nothing. */
	inst_tuple_of(&test_app.probe.part[1], &test_app.selected);
	test_app.has_selected = 1;
	test_app.dialog = INST_DIALOG_DELETE;
	inst_dialog_answer(&test_app, 1);
	test_check(test_app.removed_count == 1U, "cancelled marks nothing");

	/* S8 asks for the agreement. */
	test_app.has_selected = 0;
	test_next("S8 without the agreement", INST_S8, "Agree that the partitions listed are deleted.");
	test_app.erase_agreed = 1;
	test_next("S8 agreed", INST_S8, NULL);

	/* Kept again: the space that begins where the chosen one did. */
	inst_tuple_of(&test_app.probe.part[2], &test_app.selected);
	test_app.has_selected = 1;
	inst_part_mark(&test_app, 0);
	test_check(test_app.removed_count == 0U && !test_app.erase_agreed && !test_app.has_selected, "kept again");
	test_check(test_app.has_room && test_app.room_start == 40101U * 2048U, "the space at the old start chosen");
	test_size_field("its 20000 MiB", "19.5 GiB");

	/* A partition gone at a new list takes its mark and the agreement. */
	inst_tuple_of(&test_app.probe.part[2], &test_app.selected);
	test_app.has_selected = 1;
	inst_part_mark(&test_app, 1);
	test_app.erase_agreed = 1;
	test_app.incoming = test_app.probe;
	test_app.incoming.part_count = 2U;
	test_app.incoming.disk[0].part_count = 2U;
	flow_probe_read(&test_app);
	test_check(test_app.removed_count == 0U && !test_app.erase_agreed, "the gone partition's mark goes");

	/* Another disk forgets them. */
	inst_disk_choose(&test_app, 8U);
	test_check(test_app.removed_count == 0U && !test_app.has_room && !test_app.has_selected && test_app.disk == 8U, "another disk");
}

/* The request of a free installation and of the whole disk, and what S10 lists. */
static void
test_request_text(void)
{
	static const char digest[] = "0000000000000000000000000000000000000000000000000000000000000000";
	char expected[1024];
	int same;

	/* The disk of the marks, the last data deleted, 58.4 GiB (59801 MiB) of the joined space of 59898 MiB. */
	test_disk(512U, 100000U, "gpt");
	test_part(1U, 1U, 101U, KERN_GPT_TYPE_EFI_SYSTEM);
	test_part(2U, 101U, 40101U, KERN_GPT_TYPE_BASIC_DATA);
	test_part(3U, 60101U, 99000U, KERN_GPT_TYPE_BASIC_DATA);
	(void)snprintf(test_app.probe.disk[0].digest, sizeof(test_app.probe.disk[0].digest), "%s", digest);
	test_app.probe.disk[0].entries = 3U;
	test_app.disk = 7U;
	test_app.whole = 0;
	test_app.write_count = 0U;
	inst_tuple_of(&test_app.probe.part[2], &test_app.selected);
	test_app.has_selected = 1;
	inst_part_mark(&test_app, 1);
	test_app.erase_agreed = 1;
	test_app.packages[0] = '\0';
	flow_install(&test_app);
	(void)snprintf(expected, sizeof(expected),
		       "install disk 7 nvme0n1 512 204800000 %s free 82126848 122472448 536870912 17179869184 delete 1 "
		       "7:123086848:79665152:11111111-2222-4333-8444-000000000003 units 0 user ", digest);
	same = strncmp(test_request, expected, strlen(expected));
	if (same != 0)
		printf("  request: %s\n", test_request);
	test_check(same == 0, "the free request");

	/* The table written: the deletion and the three partitions are listed. */
	flow_install_line(&test_app, (char[]){ "STATE table written" });
	test_check(test_app.write_count == 2U, "two lines listed");
	test_refusal("the deleted partition", test_app.writes[0], "Deleted: 3  38.0 GiB  Microsoft basic data");
	test_refusal("the three made", test_app.writes[1], "Three partitions were made in the free space.");

	/* The whole disk's request is as before, and lists nothing. */
	test_app.screen = INST_S8;
	test_app.whole = 1;
	test_app.write_count = 0U;
	flow_install(&test_app);
	(void)snprintf(expected, sizeof(expected), "install disk 7 nvme0n1 512 204800000 %s whole 536870912 17179869184 units 0 user ", digest);
	same = strncmp(test_request, expected, strlen(expected));
	if (same != 0)
		printf("  request: %s\n", test_request);
	test_check(same == 0, "the whole disk's request");
	flow_install_line(&test_app, (char[]){ "STATE table written, reload-failed" });
	test_check(test_app.write_count == 0U, "nothing listed for the whole disk");
}

/*
 * A free space of 22426 MiB (21.9004 GiB) is the smallest: 21.9 GiB reads
 * back short and 22.0 GiB is past it, so it is written in MiB.  A free
 * space of 138956 MiB (135.699 GiB) is written 135.6 GiB, which reads back
 * 138854 MiB, within it.
 */
static void
test_field_values(void)
{
	uint64_t bytes;
	int error;

	/* The smallest free space that holds the installation. */
	test_disk(512U, 22428U, "gpt");
	test_app.disk = 7U;
	test_app.whole = 0;
	test_app.screen = INST_S3;
	inst_next(&test_app);
	test_size_field("the smallest free space in MiB", "22426 MiB");
	test_next("and it may be installed", INST_S4, NULL);

	/* A larger one, cut down to a tenth. */
	test_disk(512U, 138958U, "gpt");
	test_app.screen = INST_S3;
	inst_next(&test_app);
	test_size_field("135.6 GiB of 138956 MiB", "135.6 GiB");
	error = inst_size_parse(test_app.room_size.text, &bytes);
	test_check(error == 0 && bytes == 138854ULL * INST_MIB, "which reads back within it");
}

/* What is no size is refused. */
static void
test_parse(void)
{
	static const char *const refused[] = { "nan", "NaN GiB", "-nan", "inf", "infinity GiB", "-inf", "-1 GiB", "0", "" };
	char what[128];
	uint64_t bytes;
	unsigned i;
	int error;

	/* Each text. */
	for (i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
		error = inst_size_parse(refused[i], &bytes);
		(void)snprintf(what, sizeof(what), "\"%s\" is no size", refused[i]);
		test_check(error == EINVAL, what);
	}

	/* A size is still read. */
	error = inst_size_parse(" 135.6 GiB ", &bytes);
	test_check(error == 0 && bytes == 138854ULL * INST_MIB, "a size is read");
}

/*
 * A partition marked on S4 stays marked while S3's way is the whole disk
 * and back; what was agreed to is asked again, and S8 lists the partition.
 */
static void
test_switch_ways(void)
{
	const struct test_drawn *drawn;

	/* A disk of the Windows shape with the data marked. */
	test_disk(512U, 100000U, "gpt");
	test_part(1U, 1U, 101U, KERN_GPT_TYPE_EFI_SYSTEM);
	test_part(3U, 60101U, 99000U, KERN_GPT_TYPE_BASIC_DATA);
	test_app.probe.disk[0].entries = 2U;
	test_app.disk = 7U;
	test_app.whole = 0;
	test_app.screen = INST_S3;
	inst_next(&test_app);
	inst_tuple_of(&test_app.probe.part[1], &test_app.selected);
	test_app.has_selected = 1;
	inst_part_mark(&test_app, 1);
	test_app.erase_agreed = 1;

	/* To the whole disk: the agreement goes, the mark stays. */
	inst_way_choose(&test_app, 1);
	test_check(test_app.whole == 1 && !test_app.erase_agreed && test_app.removed_count == 1U, "whole: the mark stays, the agreement goes");
	test_app.erase_agreed = 1;
	inst_way_choose(&test_app, 1);
	test_check(test_app.erase_agreed, "the same way keeps the agreement");

	/* Back to the free space: asked again. */
	inst_way_choose(&test_app, 0);
	test_check(!test_app.erase_agreed && test_app.removed_count == 1U, "free again: the mark stays, the agreement asked again");
	test_next("S8 asks again", INST_S8, "Agree that the partitions listed are deleted.");

	/* S8 lists the partition marked, in the colour of the warning. */
	test_draw(INST_S8);
	drawn = test_find("Deleted: 3  38.0 GiB  Microsoft basic data");
	test_check(drawn != NULL && drawn->color == TEST_BAD, "S8 lists the partition deleted");
}

/*
 * A disk whose table cannot be read: S2 says so, S3 refuses a free space
 * and warns of the whole disk, S8 warns again above the agreement, and a
 * table that became unread takes the agreement.
 */
static void
test_damaged(void)
{
	static const char warning[] = "The partition table of this disk cannot be read. The disk may look empty, but another system or data may still be on it. Using the whole disk erases all of it.";
	const struct test_drawn *drawn;
	const struct inst_disk *disk;

	/* The disk as the probe tells it: no partitions. */
	test_disk(512U, 100000U, "damaged");
	disk = &test_app.probe.disk[0];
	test_app.probe.uefi = 1;
	test_app.probe_state = 2;
	test_app.disk = 7U;
	test_app.whole = -1;
	test_refusal("no free space of a table unread", inst_free_refusal(&test_app, disk),
		     "The disk's partition table is damaged, so its free space is not known. \"diskpart repair\" in a terminal shows whether it can be repaired.");
	test_refusal("the whole disk may be used", inst_whole_refusal(&test_app, disk), NULL);

	/* S2 names the damage and counts no partitions. */
	test_draw(INST_S2);
	test_check(test_find("Partition table: damaged") != NULL, "S2 says damaged");

	/* S3 warns under the whole disk, before it is chosen too. */
	test_draw(INST_S3);
	drawn = test_find(warning);
	test_check(drawn != NULL && drawn->color == TEST_BAD, "S3 warns of the whole disk");

	/* S8 warns, and its agreement names what it takes. */
	inst_way_choose(&test_app, 1);
	test_next("S8 asks for the agreement", INST_S8, "Agree that everything on the disk is erased.");
	test_draw(INST_S8);
	drawn = test_find(warning);
	test_check(drawn != NULL && drawn->color == TEST_BAD, "S8 warns of the whole disk");
	test_check(test_find("Erase the disk and anything still on it") != NULL, "S8's agreement names what it takes");

	/* A disk that reads well has neither. */
	test_disk(512U, 100000U, "gpt");
	test_draw(INST_S8);
	test_check(test_find(warning) == NULL && test_find("Erase the disk") != NULL, "no warning on a table that reads");
	test_draw(INST_S3);
	test_check(test_find(warning) == NULL, "none on S3 either");

	/* A new list that finds the table unread takes the agreement given. */
	test_app.erase_agreed = 1;
	test_app.incoming = test_app.probe;
	(void)snprintf(test_app.incoming.disk[0].table, sizeof(test_app.incoming.disk[0].table), "damaged");
	flow_probe_read(&test_app);
	test_check(!test_app.erase_agreed, "the agreement is asked again with the warning");

	/* Found unread again: what was agreed with the warning stays. */
	test_app.erase_agreed = 1;
	test_app.incoming = test_app.probe;
	flow_probe_read(&test_app);
	test_check(test_app.erase_agreed, "a second reading keeps it");
}

/* The deletion's dialog has its main button in the colour of danger; the others keep the accent. */
static void
test_delete_dialog(void)
{
	/* The dialog of a partition selected. */
	test_disk(512U, 100000U, "gpt");
	test_part(1U, 1U, 101U, KERN_GPT_TYPE_EFI_SYSTEM);
	test_app.disk = 7U;
	test_app.whole = 0;
	inst_tuple_of(&test_app.probe.part[0], &test_app.selected);
	test_app.has_selected = 1;
	test_app.dialog = INST_DIALOG_DELETE;
	test_dialog_accent = 0;
	test_draw(INST_S4);
	test_check(test_dialog_accent == TEST_DANGER && strcmp(test_dialog_button, "Delete") == 0, "Delete is drawn as dangerous");

	/* Another dialog keeps the accent, and the style is left as it was. */
	test_app.dialog = INST_DIALOG_CANCEL;
	test_dialog_accent = 0;
	test_draw(INST_S4);
	test_check(test_dialog_accent == TEST_ACCENT && test_app.style.theme->accent == TEST_ACCENT, "the others keep the accent");
	test_app.dialog = INST_DIALOG_NONE;
}

/*
 * What S10 says of the disk after a failure: unchanged only on the helper's
 * word, the warning of a begun installation otherwise, and on a second
 * attempt after one that may have written.
 */
static void
test_failed_disk(void)
{
	/* The disk refused as busy before any write. */
	test_failed_draw("busy", "STATE disk unchanged", "FAIL table 16 another program is using the disk", 1);
	test_check(test_app.state_count == 0U, "busy: the helper's word is not listed");

	/* A failure after the table was written. */
	test_failed_draw("after the table", "STATE table written", "FAIL format 5 Input/output error", 0);

	/* A failure whose writes are not known. */
	test_failed_draw("unknown", NULL, "FAIL table 5 Input/output error", 0);

	/* A busy disk on the next attempt, after one that may have written. */
	test_failed_draw("busy again", "STATE disk unchanged", "FAIL table 16 another program is using the disk", 0);
}

/* Starts over, gives the helper's lines of an installation's failure and checks what S10 says of the disk. */
static void
test_failed_draw(
	const char *what,
	const char *state,
	const char *fail,
	int unchanged)
{
	static const char began[] = "The installation began: the partition table and the partitions may have been changed and formatted. "
		"The installed system does not start, for its start was not written. A restart may be needed before the disk is used again.";
	char line[256];
	char name[128];
	int said;
	int warned;

	/* The attempt, on the whole disk. */
	inst_start_over(&test_app);
	test_app.whole = 1;
	if (state != NULL) {
		(void)snprintf(line, sizeof(line), "%s", state);
		flow_install_line(&test_app, line);
	}
	(void)snprintf(line, sizeof(line), "%s", fail);
	flow_install_line(&test_app, line);

	/* One of the two sentences, never both. */
	test_draw(INST_S10);
	said = test_find("The disk was not changed.") != NULL;
	warned = test_find(began) != NULL;
	(void)snprintf(name, sizeof(name), "%s: S10 says of the disk what is known", what);
	test_check(said == unchanged && warned == !unchanged, name);
}

/* Draws one frame of a screen, keeping its texts. */
static void
test_draw(
	enum inst_screen screen)
{
	/* A window of the installer's size and the test's theme. */
	test_app.screen = screen;
	test_app.style.theme = &test_theme;
	test_app.logical_width = 900U;
	test_app.logical_height = 640U;
	test_drawn_count = 0U;
	inst_draw(&test_app, 0ULL);
}

/* Gives the text of the last frame that is exactly `words`, or NULL. */
static const struct test_drawn *
test_find(
	const char *words)
{
	unsigned i;
	int same;

	/* Each text drawn. */
	for (i = 0; i < test_drawn_count; i++) {
		same = strcmp(test_drawn[i].text, words);
		if (same == 0)
			return &test_drawn[i];
	}

	/* Not drawn. */
	return NULL;
}

/* Keeps one drawn text while there is room. */
static void
test_record(
	const char *text,
	size_t length,
	kl_color color)
{
	struct test_drawn *drawn;

	/* The next place. */
	if (test_drawn_count >= TEST_TEXTS)
		return;
	drawn = &test_drawn[test_drawn_count];
	if (length >= sizeof(drawn->text))
		length = sizeof(drawn->text) - 1U;
	memcpy(drawn->text, text, length);
	drawn->text[length] = '\0';
	drawn->color = color;
	test_drawn_count++;
}
