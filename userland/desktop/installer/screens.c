/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The installer's screens, drawn with libkeiland's widgets in one panel:
 * the screen's title at the top with Cancel at its right, its content in
 * a scrolled pane, and a bar at the foot with Back, a dot a step, the
 * reason Next is not offered, and Next.  A dialog stands over the whole
 * window while it shows.  Every control is recorded for the log
 * (inst_control) as it is drawn.
 */

#include "installer.h"

#include "userland/desktop/artwork/mark.h"

#include <uapi/block.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The panel's margin, the pane's inset, the bar's height and the room between the parts. */
#define SCREEN_MARGIN		12
#define SCREEN_INSET		28
#define SCREEN_BAR		64
#define SCREEN_GAP		14

/* The rows of a choice, a card's padding, the dots of the steps and the mark. */
#define SCREEN_ROW		58
#define SCREEN_ROW_SMALL	40
#define SCREEN_PAD		16
#define SCREEN_DOT		8
#define SCREEN_DOT_GAP		10
#define SCREEN_MARK		88U
#define SCREEN_MARK_MAX		128U

/* The text sizes: the body, the small, a row's title. */
#define SCREEN_TEXT		14U
#define SCREEN_TEXT_SMALL	13U
#define SCREEN_TEXT_TITLE	15U

/* The lines of a choice's detail at most, in a row made higher for them. */
#define SCREEN_DETAIL_LINES	4

/* The lines of a licence a page shows at most. */
#define SCREEN_LICENSE_LINES	64

/* The lines a summary under the title may take when it is wrapped. */
#define SCREEN_SUMMARY_LINES	3

/*
 * The recovery code's boxes: how many characters a box has, the room of a
 * character (every one the same), a box's padding, the room between boxes,
 * its height and its text's size.
 */
#define SCREEN_CODE_GROUP	4U
#define SCREEN_CODE_CELL	18
#define SCREEN_CODE_PAD		8
#define SCREEN_CODE_GAP		10
#define SCREEN_CODE_HEIGHT	48
#define SCREEN_CODE_TEXT	22U

/* The widgets' ids: each kind of control has its own, rows an index each. */
enum screen_id {
	SCREEN_ID_NEXT = 1,
	SCREEN_ID_BACK,
	SCREEN_ID_CANCEL,
	SCREEN_ID_RETRY,
	SCREEN_ID_RELEASE,
	SCREEN_ID_RELEASES_RETRY,
	SCREEN_ID_DISK,
	SCREEN_ID_RELOAD,
	SCREEN_ID_HANDLING,
	SCREEN_ID_PART,
	SCREEN_ID_ROOM,
	SCREEN_ID_DELETE,
	SCREEN_ID_SIZE,
	SCREEN_ID_USE_ALL,
	SCREEN_ID_USE_HALF,
	SCREEN_ID_ITEM,
	SCREEN_ID_LICENSES,
	SCREEN_ID_AGREE,
	SCREEN_ID_PACKAGES,
	SCREEN_ID_LICENSE_BEFORE,
	SCREEN_ID_LICENSE_AFTER,
	SCREEN_ID_PAGE_BEFORE,
	SCREEN_ID_PAGE_AFTER,
	SCREEN_ID_LICENSE_CLOSE,
	SCREEN_ID_FIELD,
	SCREEN_ID_PIN,
	SCREEN_ID_PIN_GO,
	SCREEN_ID_PIN_KEY,
	SCREEN_ID_PIN_PLAIN,
	SCREEN_ID_SIGNIN,
	SCREEN_ID_AUTOLOGIN,
	SCREEN_ID_ERASE,
	SCREEN_ID_START_OVER,
	SCREEN_ID_CLOSE,
	SCREEN_ID_REBOOT,
	SCREEN_ID_DIALOG,
	SCREEN_ID_BLOCK,
	SCREEN_ID_PANE
};

/* The steps of an installation (admin/session.c's names) and their words. */
static const char *const screen_steps[][2] = {
	{ "check", "Checking the plan" },
	{ "claim", "Preparing the disk" },
	{ "table", "Writing the partition table" },
	{ "format", "Formatting the partitions" },
	{ "mount", "Mounting the system's partition" },
	{ "unpack", "Copying the system" },
	{ "packages", "Installing the default packages" },
	{ "settings", "Writing the settings" },
	{ "sync", "Writing everything to the disk" },
	{ "esp", "Making the disk start" },
	{ "finish", "Finishing" }
};

/* The dots of the steps: the screens a person may walk (S9 to S11 are the end's); a screen skipped keeps its dot. */
#define SCREEN_WALKED		11

static void screen_ground(struct inst_app *app, struct kl_rect *panel);
static int screen_title(struct inst_app *app, const struct kl_rect *panel, const char *title, const char *summary, int wrapped);
static int screen_title_width(const struct kl_rect *panel, int cancel_width);
static int screen_summary_wraps(const struct inst_app *app);
static int screen_summary_extra(struct inst_app *app, const struct kl_rect *panel, const char *summary);
static void screen_bar(struct inst_app *app, const struct kl_rect *panel);
static void screen_pane(struct inst_app *app, uint64_t now_us);
static int screen_body(struct inst_app *app, int x, int top, int width, uint64_t now_us);
static void screen_dialog(struct inst_app *app);
static int screen_lines(struct inst_app *app, int x, int top, int width, const char *text, unsigned pixels, int bold, kl_color color, int most);
static int screen_card(struct inst_app *app, int x, int top, int width, const char *title, const char *text, kl_color edge);
static int screen_choice_height(struct inst_app *app, int width, const char *detail);
static int screen_choice(struct inst_app *app, uint32_t id, uint32_t index, const struct kl_rect *rect, int selected, int enabled, const char *title, const char *detail, const char *name);
static int screen_button(struct inst_app *app, uint32_t id, int x, int y, const char *label, unsigned flags, const char *name, int *width);
static void screen_mark(struct inst_app *app, int x, int y, unsigned pixels);
static int screen_welcome(struct inst_app *app, int x, int top, int width);
static int screen_releases(struct inst_app *app, int x, int top, int width);
static int screen_disks(struct inst_app *app, int x, int top, int width);
static int screen_handling(struct inst_app *app, int x, int top, int width);
static int screen_damaged(struct inst_app *app, int x, int top, int width);
static int screen_free(struct inst_app *app, int x, int top, int width);
static int screen_free_part(struct inst_app *app, const struct inst_disk *disk, const struct inst_part *part, uint32_t index, int x, int top, int width);
static int screen_free_room(struct inst_app *app, const struct inst_disk *disk, const struct inst_room *room, uint32_t index, uint64_t least, int x, int top, int width);
static int screen_free_size(struct inst_app *app, const struct inst_disk *disk, int x, int top, int width);
static int screen_items(struct inst_app *app, int x, int top, int width);
static int screen_license(struct inst_app *app, int x, int top, int width);
static int screen_user(struct inst_app *app, int x, int top, int width);
static int screen_pin(struct inst_app *app, int x, int top, int width);
static void screen_pin_digit(struct kl_field *field, char digit);
static void screen_pin_erase(struct kl_field *field);
static int screen_password(struct inst_app *app, int x, int top, int width);
static int screen_code(struct inst_app *app, int x, int top, int width);
static const char *screen_chip_reason(const char *word);
static int screen_confirm(struct inst_app *app, int x, int top, int width);
static void screen_confirm_free(struct inst_app *app, const struct inst_disk *disk, int x, int *top, int width);
static int screen_agree(struct inst_app *app, int x, int top, const char *words);
static int screen_progress(struct inst_app *app, int x, int top, int width, uint64_t now_us);
static int screen_failed(struct inst_app *app, int x, int top, int width);
static int screen_done(struct inst_app *app, int x, int top, int width);
static void screen_titles(const struct inst_app *app, const char **title, const char **summary, char *named, size_t size);
static const struct inst_disk *screen_disk(const struct inst_app *app);
static void screen_disk_line(const struct inst_app *app, const struct inst_disk *disk, char *text, size_t size);
static int screen_field_row(struct inst_app *app, uint32_t index, int x, int top, int width, const char *label, struct kl_field *field, const char *placeholder, const char *name);
static int screen_packages_row(struct inst_app *app, int x, int top, int width);
static int screen_item_row(struct inst_app *app, unsigned item, int x, int top, int width, int depth);
static const char *screen_step_words(const char *name);
static const char *screen_state_words(const char *state);
static void screen_summary_row(struct inst_app *app, int x, int *top, int width, const char *label, const char *value);

/*
 * Draws the frame: the ground, the panel, the screen's title and
 * content, the bar, and a dialog over them.
 */
void
inst_draw(
	struct inst_app *app,
	uint64_t now_us)
{
	const char *summary;
	const char *title;
	char named[192];
	struct kl_rect panel;
	struct kl_rect block;
	int wrapped;
	int extra;

	/* The ground and the panel. */
	screen_ground(app, &panel);

	/* The title's words, and the room a summary of several lines takes more than one. */
	screen_titles(app, &title, &summary, named, sizeof(named));
	wrapped = screen_summary_wraps(app);
	extra = 0;
	if (wrapped)
		extra = screen_summary_extra(app, &panel, summary);

	/* The pane between the title and the bar; its controls are recorded first (under what stands on its edges). */
	app->content.x = panel.x + SCREEN_INSET;
	app->content.y = panel.y + 22 + 62 + extra;
	app->content.width = panel.width - 2 * SCREEN_INSET;
	app->content.height = panel.y + panel.height - SCREEN_BAR - 6 - app->content.y;
	screen_pane(app, now_us);

	/* The title's and the bar's ground take the presses meant for nothing (a control scrolled under them). */
	block.x = panel.x;
	block.y = panel.y;
	block.width = panel.width;
	block.height = app->content.y - panel.y;
	(void)kl_ui_hit_still(app->ui, SCREEN_ID_BLOCK, 0U, &block);
	block.y = app->content.y + app->content.height;
	block.height = panel.y + panel.height - block.y;
	(void)kl_ui_hit_still(app->ui, SCREEN_ID_BLOCK, 1U, &block);

	/* The title, and the bar. */
	(void)screen_title(app, &panel, title, summary, wrapped);
	screen_bar(app, &panel);

	/* A dialog over everything. */
	screen_dialog(app);
}

/* Draws the window's ground and the panel; gives the panel. */
static void
screen_ground(
	struct inst_app *app,
	struct kl_rect *panel)
{
	const struct kl_theme *theme;
	struct kl_rect whole;

	/* A quiet gradient under the panel. */
	theme = app->style.theme;
	whole.x = 0;
	whole.y = 0;
	whole.width = (int)app->logical_width;
	whole.height = (int)app->logical_height;
	kl_canvas_gradient(&app->canvas, &whole, theme->ground_top, theme->ground_bottom);

	/* The panel. */
	panel->x = SCREEN_MARGIN;
	panel->y = SCREEN_MARGIN;
	panel->width = (int)app->logical_width - 2 * SCREEN_MARGIN;
	panel->height = (int)app->logical_height - 2 * SCREEN_MARGIN;
	kl_panel(&app->style, panel, 0);
}

/*
 * Draws the screen's title and summary, and Cancel at the right; returns the
 * edge below.  A wrapped summary takes the lines it needs, else it is one.
 */
static int
screen_title(
	struct inst_app *app,
	const struct kl_rect *panel,
	const char *title,
	const char *summary,
	int wrapped)
{
	const struct kl_theme *theme;
	unsigned flags;
	int cancel_width;
	int width;
	int bottom;
	int enabled;
	int pressed;

	/* Cancel, at the top right, while there is something to cancel. */
	cancel_width = 0;
	if (app->screen != INST_S10 && app->screen != INST_S11) {
		enabled = 1;
		if (app->screen == INST_S9 && app->stop_asked)
			enabled = 0;
		(void)screen_button(app, SCREEN_ID_CANCEL, 0, 0, kl_tr("Cancel"), 0U, NULL, &cancel_width);

		/* A Cancel that cannot be pressed is faded. */
		flags = 0U;
		if (!enabled)
			flags = KL_BUTTON_DISABLED;
		pressed = screen_button(app, SCREEN_ID_CANCEL, panel->x + panel->width - SCREEN_INSET - cancel_width, panel->y + 22, kl_tr("Cancel"), flags, "cancel", NULL);
		if (pressed)
			inst_cancel_asked(app);
	}

	/* The title and its summary, a wrapped one under the title. */
	theme = app->style.theme;
	width = screen_title_width(panel, cancel_width);
	if (wrapped) {
		bottom = kl_header(&app->style, panel->x + SCREEN_INSET, panel->y + 22, width, title, NULL);
		bottom = screen_lines(app, panel->x + SCREEN_INSET, bottom + 2, width, summary, SCREEN_TEXT_TITLE, 0, theme->text_secondary,
				      SCREEN_SUMMARY_LINES);
	} else {
		bottom = kl_header(&app->style, panel->x + SCREEN_INSET, panel->y + 22, width, title, summary);
	}

	/* Reports the edge below them. */
	return bottom;
}

/* Gives the room of the title and summary: the panel's, less Cancel at the right. */
static int
screen_title_width(
	const struct kl_rect *panel,
	int cancel_width)
{
	/* The panel inside its insets, a gap left before Cancel. */
	return panel->width - 2 * SCREEN_INSET - cancel_width - 16;
}

/* Reports whether the screen shown is one of a Secure PIN's, whose summary may take several lines. */
static int
screen_summary_wraps(
	const struct inst_app *app)
{
	/* The recovery code's page, and the PIN's and the password's of a Secure PIN. */
	if (app->screen == INST_S7D)
		return 1;
	if (app->secure && (app->screen == INST_S7B || app->screen == INST_S7C))
		return 1;

	/* The others keep one line. */
	return 0;
}

/* Gives the height a summary's lines after the first take. */
static int
screen_summary_extra(
	struct inst_app *app,
	const struct kl_rect *panel,
	const char *summary)
{
	struct kl_text_line metrics;
	size_t done;
	int cancel_width;
	int width;
	int lines;
	int extra;

	/* The summary's room, as screen_title gives it. */
	cancel_width = kl_button_width(&app->style, kl_tr("Cancel"));
	width = screen_title_width(panel, cancel_width);

	/* Each line after the first, broken as screen_lines breaks them. */
	kl_text_metrics(&app->text, SCREEN_TEXT_TITLE, &metrics);
	extra = 0;
	done = 0;
	for (lines = 1; lines < SCREEN_SUMMARY_LINES; lines++) {
		done += kl_text_break(&app->text, summary + done, SCREEN_TEXT_TITLE, 0, width);
		while (summary[done] == ' ')
			done++;
		if (summary[done] == '\0')
			break;
		extra += metrics.height + 4;
	}

	/* Reports the room. */
	return extra;
}

/* Draws the bar at the foot: Back, the dots, the reason Next waits, and Next (or the last screens' buttons). */
static void
screen_bar(
	struct inst_app *app,
	const struct kl_rect *panel)
{
	const struct kl_theme *theme;
	const char *reason;
	const char *label;
	struct kl_rect line;
	kl_color color;
	unsigned flags;
	int button_y;
	int next_width;
	int left;
	int right;
	int dots_width;
	int dots_x;
	int step;
	int width;
	int y;
	int pressed;

	/* A thin line over the bar. */
	theme = app->style.theme;
	y = panel->y + panel->height - SCREEN_BAR;
	line.x = panel->x + SCREEN_INSET;
	line.y = y;
	line.width = panel->width - 2 * SCREEN_INSET;
	line.height = 1;
	kl_canvas_fill(&app->canvas, &line, theme->separator);
	button_y = y + (SCREEN_BAR - theme->control_height) / 2;
	left = panel->x + SCREEN_INSET;
	right = panel->x + panel->width - SCREEN_INSET;

	/* The last screens: their own buttons at the right. */
	if (app->screen == INST_S10 || app->screen == INST_S11) {
		(void)screen_button(app, SCREEN_ID_CLOSE, 0, 0, kl_tr("Close"), 0U, NULL, &width);
		pressed = screen_button(app, SCREEN_ID_CLOSE, right - width, button_y, kl_tr("Close"), 0U, "close", NULL);
		if (pressed)
			app->quit = 1;
		right -= width + 10;
		if (app->screen == INST_S10) {
			(void)screen_button(app, SCREEN_ID_START_OVER, 0, 0, kl_tr("Start over"), 0U, NULL, &width);
			pressed = screen_button(app, SCREEN_ID_START_OVER, right - width, button_y, kl_tr("Start over"), KL_BUTTON_PRIMARY, "start-over", NULL);
			if (pressed)
				inst_start_over(app);
		} else {
			(void)screen_button(app, SCREEN_ID_REBOOT, 0, 0, kl_tr("Restart"), 0U, NULL, &width);
			pressed = screen_button(app, SCREEN_ID_REBOOT, right - width, button_y, kl_tr("Restart"), KL_BUTTON_PRIMARY, "reboot", NULL);
			if (pressed)
				inst_reboot(app);
		}

		/* The last screens have no Back nor Next. */
		return;
	}

	/* The progress has no Back nor Next. */
	if (app->screen == INST_S9)
		return;

	/* Back, but on the first screen; faded while the security chip works. */
	if (app->screen != INST_S1) {
		flags = 0U;
		if (app->screen == INST_S7B && app->pin_note == INST_PIN_MAKING)
			flags = KL_BUTTON_DISABLED;
		pressed = screen_button(app, SCREEN_ID_BACK, left, button_y, kl_tr("Back"), flags, "back", &width);
		if (pressed)
			inst_back(app);
		left += width + 12;
	}

	/* Next ("Install" on S8, which writes), faded with its reason when the screen is not ready. */
	reason = inst_next_refusal(app);
	label = kl_tr("Next");
	flags = KL_BUTTON_PRIMARY;
	if (app->screen == INST_S7D)
		label = kl_tr("I Wrote It Down");
	if (app->screen == INST_S8) {
		label = kl_tr("Install");
		flags = KL_BUTTON_DANGER;
	}

	/* A screen that is not ready fades Next. */
	if (reason != NULL)
		flags |= KL_BUTTON_DISABLED;

	/* Measures the button, then draws it at the right. */
	(void)screen_button(app, SCREEN_ID_NEXT, 0, 0, label, 0U, NULL, &next_width);
	pressed = screen_button(app, SCREEN_ID_NEXT, right - next_width, button_y, label, flags, "next", NULL);
	if (pressed)
		inst_next(app);
	right -= next_width + 14;

	/* The reason, in the middle's place: on the buttons' line when it takes one, else in two lines around it. */
	if (reason != NULL && reason[0] != '\0') {
		width = kl_text_width(&app->text, reason, strlen(reason), SCREEN_TEXT_SMALL, 0);
		if (width <= right - left) {
			(void)kl_text_draw(&app->text, &app->canvas, left, kl_text_center(SCREEN_TEXT_SMALL, button_y, theme->control_height), reason,
					   strlen(reason), SCREEN_TEXT_SMALL, 0, theme->text_secondary);
			return;
		}

		/* Two lines. */
		(void)screen_lines(app, left, y + 14, right - left, reason, SCREEN_TEXT_SMALL, 0, theme->text_secondary, 2);
		return;
	}

	/* The dots, in the middle, when they fit. */
	dots_width = SCREEN_WALKED * SCREEN_DOT + (SCREEN_WALKED - 1) * SCREEN_DOT_GAP;
	dots_x = panel->x + (panel->width - dots_width) / 2;
	if (dots_x < left || dots_x + dots_width > right)
		return;
	for (step = 0; step < SCREEN_WALKED; step++) {
		color = theme->text_faint;
		if (step == (int)app->screen)
			color = theme->accent;
		kl_canvas_circle(&app->canvas, (float)(dots_x + step * (SCREEN_DOT + SCREEN_DOT_GAP) + SCREEN_DOT / 2), (float)(y + SCREEN_BAR / 2),
				 (float)SCREEN_DOT / 2.0f, color);
	}
}

/* Draws the pane: its content scrolled, clipped to it, with the scroll's bar. */
static void
screen_pane(
	struct inst_app *app,
	uint64_t now_us)
{
	int bottom;
	int top;

	/* The viewport takes the wheel and a finger's drag; the content stands on it. */
	kl_ui_scroll_region(app->ui, SCREEN_ID_PANE, &app->content, &app->scroll);
	kl_canvas_clip_push(&app->canvas, &app->content);
	top = app->content.y - (int)app->scroll.y;
	bottom = screen_body(app, app->content.x, top, app->content.width - 12, now_us);
	kl_canvas_clip_pop(&app->canvas);

	/* The content's height for the next frame's scroll, and its bar. */
	app->content_height = bottom - top + SCREEN_GAP;
	kl_scroll_set_size(&app->scroll, (double)app->content.width, (double)app->content_height, (double)app->content.width,
			   (double)app->content.height);
	(void)kl_scroll_draw_bars(&app->scroll, &app->canvas, &app->content, app->style.theme, now_us);
}

/* Draws the content of the screen shown; returns the edge below it. */
static int
screen_body(
	struct inst_app *app,
	int x,
	int top,
	int width,
	uint64_t now_us)
{
	/* By the screen. */
	switch (app->screen) {
	case INST_S1:
		return screen_welcome(app, x, top, width);
	case INST_S1A:
		return screen_releases(app, x, top, width);
	case INST_S2:
		return screen_disks(app, x, top, width);
	case INST_S3:
		return screen_handling(app, x, top, width);
	case INST_S4:
		return screen_free(app, x, top, width);
	case INST_S7:
		if (app->license_view)
			return screen_license(app, x, top, width);
		return screen_items(app, x, top, width);
	case INST_S7A:
		return screen_user(app, x, top, width);
	case INST_S7B:
		return screen_pin(app, x, top, width);
	case INST_S7C:
		return screen_password(app, x, top, width);
	case INST_S7D:
		return screen_code(app, x, top, width);
	case INST_S8:
		return screen_confirm(app, x, top, width);
	case INST_S9:
		return screen_progress(app, x, top, width, now_us);
	case INST_S10:
		return screen_failed(app, x, top, width);
	default:
		break;
	}

	/* S11. */
	return screen_done(app, x, top, width);
}

/* Draws the dialog shown, and takes its answer. */
static void
screen_dialog(
	struct inst_app *app)
{
	static const char *const labels_cancel[] = { "Cancel installation", "Keep going" };
	static const char *const labels_delete[] = { "Delete", "Cancel" };
	static const char *const labels_leave[] = { "Leave out", "Keep" };
	static const char *const labels_install[] = { "Install", "Not yet" };
	static const char *const labels_stop[] = { "Stop", "Keep going" };
	const struct inst_disk *disk;
	const struct inst_part *part;
	const char *const *english;
	const char *labels[2];
	const char *title;
	char body[512];
	char line[256];
	struct kl_rect whole;
	struct kl_theme warning_theme;
	struct kl_style drawn_style;
	size_t used;
	int chosen;
	int esp;
	int i;

	/* The dialog shown, its words. */
	disk = screen_disk(app);
	body[0] = '\0';
	switch (app->dialog) {
	case INST_DIALOG_CANCEL:
		title = kl_tr("Cancel the installation?");
		(void)snprintf(body, sizeof(body), "%s", kl_tr("Nothing more is written. What was already written to the disk stays."));
		english = labels_cancel;
		break;
	case INST_DIALOG_DELETE:
		/* The partition, as the screen shows it. */
		part = NULL;
		if (app->has_selected)
			part = inst_part_find(&app->probe, &app->selected);

		/* Its line, when the disk still has it. */
		line[0] = '\0';
		if (part != NULL && disk != NULL)
			inst_part_line(disk, part, line, sizeof(line));

		/* The words of the dialog. */
		title = kl_tr("Delete this partition?");
		(void)kl_tr_format(body, sizeof(body), kl_tr("{1}. The partition and everything on it are erased when you install."), line, (const char *)NULL);

		/* Another system may start from an EFI system partition. */
		esp = 0;
		if (part != NULL)
			esp = inst_part_esp(part);

		/* An EFI system partition gets one more sentence. */
		if (esp) {
			used = strlen(body);
			(void)snprintf(body + used, sizeof(body) - used, " %s", kl_tr("Other systems on this disk may need it to start."));
		}

		/* The buttons' words. */
		english = labels_delete;
		break;
	case INST_DIALOG_DROP_DESKTOP:
		title = kl_tr("Leave the desktop out?");
		(void)snprintf(body, sizeof(body), "%s", kl_tr("The installed system then has only the console's login, without the graphical desktop."));
		english = labels_leave;
		break;
	case INST_DIALOG_DROP_FIRMWARE:
		title = kl_tr("Leave the firmware out?");
		(void)snprintf(body, sizeof(body), "%s", kl_tr("Devices that need firmware, such as Wi-Fi and graphics, may not work."));
		english = labels_leave;
		break;
	case INST_DIALOG_START:
		title = kl_tr("Write to the disk now?");
		line[0] = '\0';
		if (disk != NULL)
			(void)snprintf(line, sizeof(line), "%s", disk->name);
		(void)kl_tr_format(body, sizeof(body), kl_tr("The installation starts and writes to {1}."), line, (const char *)NULL);
		english = labels_install;
		break;
	case INST_DIALOG_STOP:
		title = kl_tr("Stop the installation?");
		(void)snprintf(body, sizeof(body), "%s", kl_tr("It stops at the end of the step it is in. The disk is left partly written and does not start."));
		english = labels_stop;
		break;
	default:
		return;
	}

	/* The buttons in the language. */
	for (i = 0; i < 2; i++)
		labels[i] = kl_tr(english[i]);

	/* Deleting is dangerous: its main button is drawn as S8's Install is. */
	drawn_style = app->style;
	if (app->dialog == INST_DIALOG_DELETE) {
		warning_theme = *app->style.theme;
		warning_theme.accent = warning_theme.danger;
		warning_theme.accent_ink = KL_RGB(0xffffff);
		drawn_style.theme = &warning_theme;
	}

	/* The dialog over the window; Enter chooses the main button, Esc the last. */
	whole.x = 0;
	whole.y = 0;
	whole.width = (int)app->logical_width;
	whole.height = (int)app->logical_height;
	chosen = kl_dialog(app->ui, &drawn_style, SCREEN_ID_DIALOG, &whole, title, body, labels, 2);
	if (chosen >= 0)
		inst_dialog_answer(app, chosen);
}

/*
 * Draws a text broken into lines of a column, at most so many; returns the
 * edge below the last line.
 */
static int
screen_lines(
	struct inst_app *app,
	int x,
	int top,
	int width,
	const char *text,
	unsigned pixels,
	int bold,
	kl_color color,
	int most)
{
	struct kl_text_line metrics;
	size_t done;
	size_t length;
	int baseline;
	int lines;

	/* Each line of the column, its words kept whole. */
	kl_text_metrics(&app->text, pixels, &metrics);
	baseline = top + metrics.ascent;
	done = 0;
	for (lines = 0; text[done] != '\0' && lines < most; lines++) {
		length = kl_text_break(&app->text, text + done, pixels, bold, width);
		if (length == 0U)
			break;
		(void)kl_text_draw(&app->text, &app->canvas, x, baseline, text + done, length, pixels, bold, color);
		done += length;
		while (text[done] == ' ' || text[done] == '\n')
			done++;
		baseline += metrics.height + 4;
	}

	/* Reports the edge below the lines. */
	return baseline - metrics.ascent;
}

/* Draws a card with a bold title and a text (an edge of a colour for a warning); returns the edge below. */
static int
screen_card(
	struct inst_app *app,
	int x,
	int top,
	int width,
	const char *title,
	const char *text,
	kl_color edge)
{
	const struct kl_theme *theme;
	struct kl_rect nowhere;
	int height;
	int y;

	/* The card's height, from its text's lines (measured by drawing them where the clip shows nothing). */
	theme = app->style.theme;
	nowhere.x = 0;
	nowhere.y = 0;
	nowhere.width = 0;
	nowhere.height = 0;
	kl_canvas_clip_push(&app->canvas, &nowhere);
	y = screen_lines(app, x + SCREEN_PAD, top + SCREEN_PAD, width - 2 * SCREEN_PAD, title, SCREEN_TEXT_TITLE, 1, theme->text, 3);
	y = screen_lines(app, x + SCREEN_PAD, y + 6, width - 2 * SCREEN_PAD, text, SCREEN_TEXT, 0, theme->text_secondary, 12);
	kl_canvas_clip_pop(&app->canvas);
	height = y - top + SCREEN_PAD;

	/* The card, then its words. */
	kl_canvas_round(&app->canvas, (float)x, (float)top, (float)width, (float)height, theme->card_radius, theme->card);
	kl_canvas_round_border(&app->canvas, (float)x, (float)top, (float)width, (float)height, theme->card_radius, 1.5f, edge);
	y = screen_lines(app, x + SCREEN_PAD, top + SCREEN_PAD, width - 2 * SCREEN_PAD, title, SCREEN_TEXT_TITLE, 1, theme->text, 3);
	(void)screen_lines(app, x + SCREEN_PAD, y + 6, width - 2 * SCREEN_PAD, text, SCREEN_TEXT, 0, theme->text_secondary, 12);

	/* Reports the edge below the card. */
	return top + height;
}

/* Gives the height of a choice's row that shows all of its detail: SCREEN_ROW, and more for each line after the first. */
static int
screen_choice_height(
	struct inst_app *app,
	int width,
	const char *detail)
{
	struct kl_text_line metrics;
	size_t done;
	int lines;
	int height;

	/* The first line has its room; each other, broken as screen_lines breaks it, adds its own. */
	kl_text_metrics(&app->text, SCREEN_TEXT_SMALL, &metrics);
	height = SCREEN_ROW;
	done = 0;
	for (lines = 1; lines < SCREEN_DETAIL_LINES; lines++) {
		done += kl_text_break(&app->text, detail + done, SCREEN_TEXT_SMALL, 0, width - 54);
		while (detail[done] == ' ')
			done++;

		/* No more lines to add. */
		if (detail[done] == '\0')
			break;

		/* This line's height. */
		height += metrics.height + 4;
	}

	/* Reports the row's height. */
	return height;
}

/*
 * Draws a row of a choice: a ring (filled when selected), its title and its
 * detail (a line, or as many as a row made higher has room for), lit under
 * the pointer; faded and unpressable when not enabled.  Reports 1 when it
 * was clicked.
 */
static int
screen_choice(
	struct inst_app *app,
	uint32_t id,
	uint32_t index,
	const struct kl_rect *rect,
	int selected,
	int enabled,
	const char *title,
	const char *detail,
	const char *name)
{
	const struct kl_theme *theme;
	struct kl_text_line metrics;
	kl_color ground;
	kl_color edge;
	kl_color ink;
	kl_color secondary;
	unsigned hit;
	float border;
	float cx;
	float cy;

	/* Its input, while it is enabled. */
	theme = app->style.theme;
	hit = 0;
	if (enabled)
		hit = kl_ui_hit(app->ui, id, index, rect);
	inst_control(app, name, rect, enabled);

	/* Its ground: the card's, lit under the pointer, the accent's edge when selected. */
	ground = theme->card;
	if ((hit & KL_HIT_HOT) != 0U)
		ground = kl_color_mix(theme->card, theme->accent, 0.08f);
	edge = theme->card_edge;
	border = 1.0f;
	if (selected) {
		edge = theme->accent;
		border = 2.0f;
	}

	/* The row's body and its border. */
	kl_canvas_round(&app->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, theme->control_radius, ground);
	kl_canvas_round_border(&app->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, theme->control_radius, border, edge);

	/* The ring at the left, faded when the row cannot be chosen. */
	cx = (float)(rect->x + 22);
	cy = (float)(rect->y + rect->height / 2);
	secondary = theme->text_secondary;
	if (!enabled)
		secondary = theme->text_faint;
	kl_canvas_ring(&app->canvas, cx, cy, 8.0f, 1.5f, 1.0f, secondary);
	if (selected)
		kl_canvas_circle(&app->canvas, cx, cy, 5.0f, theme->accent);

	/* The title in full ink, and the detail under it in the secondary ink; both faint when not enabled. */
	ink = theme->text;
	if (!enabled)
		ink = theme->text_faint;
	if (detail == NULL || detail[0] == '\0') {
		(void)kl_text_draw_fit(&app->text, &app->canvas, rect->x + 42, kl_text_center(SCREEN_TEXT_TITLE, rect->y, rect->height), title,
				       SCREEN_TEXT_TITLE, 1, rect->width - 54, ink);
	} else if (rect->height > SCREEN_ROW) {
		kl_text_metrics(&app->text, SCREEN_TEXT_SMALL, &metrics);
		(void)kl_text_draw_fit(&app->text, &app->canvas, rect->x + 42, rect->y + SCREEN_ROW / 2 - 4, title, SCREEN_TEXT_TITLE, 1,
				       rect->width - 54, ink);
		(void)screen_lines(app, rect->x + 42, rect->y + SCREEN_ROW / 2 + 15 - metrics.ascent, rect->width - 54, detail,
				   SCREEN_TEXT_SMALL, 0, secondary, SCREEN_DETAIL_LINES);
	} else {
		(void)kl_text_draw_fit(&app->text, &app->canvas, rect->x + 42, rect->y + rect->height / 2 - 4, title, SCREEN_TEXT_TITLE, 1,
				       rect->width - 54, ink);
		(void)kl_text_draw_fit(&app->text, &app->canvas, rect->x + 42, rect->y + rect->height / 2 + 15, detail, SCREEN_TEXT_SMALL, 0,
				       rect->width - 54, secondary);
	}

	/* Reports a click (the frame it changes is drawn next). */
	if ((hit & KL_HIT_CLICKED) != 0U) {
		app->dirty = 1;
		return 1;
	}

	/* Not clicked. */
	return 0;
}

/*
 * Draws a button of its own width at a place (recorded for the log when
 * named, measured only when name is NULL and width asked); reports 1 when
 * it was pressed.
 */
static int
screen_button(
	struct inst_app *app,
	uint32_t id,
	int x,
	int y,
	const char *label,
	unsigned flags,
	const char *name,
	int *width)
{
	struct kl_rect rect;
	int pressed;

	/* Its size. */
	rect.x = x;
	rect.y = y;
	rect.width = kl_button_width(&app->style, label);
	rect.height = app->style.theme->control_height;
	if (width != NULL)
		*width = rect.width;

	/* Only measured. */
	if (name == NULL)
		return 0;

	/* The button, and its place for the log. */
	pressed = kl_button(app->ui, &app->style, id, &rect, label, flags);
	inst_control(app, name, &rect, (flags & KL_BUTTON_DISABLED) == 0U);
	if ((flags & KL_BUTTON_DISABLED) != 0U)
		return 0;

	/* Reports a press (the frame it changes is drawn next). */
	if (pressed)
		app->dirty = 1;
	return pressed;
}

/* Draws the system's mark (the same colours as Settings' About). */
static void
screen_mark(
	struct inst_app *app,
	int x,
	int y,
	unsigned pixels)
{
	/*
	 * The layers at the size drawn last (zero before the first); another
	 * size renders them again.  They live for the program's run.
	 */
	static uint8_t layers[KL_MARK_LAYERS][SCREEN_MARK_MAX * SCREEN_MARK_MAX];
	static unsigned layers_pixels;
	unsigned layer;

	/* A size the layers hold. */
	if (pixels > SCREEN_MARK_MAX)
		pixels = SCREEN_MARK_MAX;

	/* The layers at this size. */
	if (layers_pixels != pixels) {
		for (layer = 0; layer < KL_MARK_LAYERS; layer++)
			kl_mark_raster(layer, pixels, layers[layer], pixels);
		layers_pixels = pixels;
	}

	/* Each layer in its colour of the glass look. */
	for (layer = 0; layer < KL_MARK_LAYERS; layer++)
		kl_canvas_mask(&app->canvas, x, y, layers[layer], (int)pixels, (int)pixels, pixels, kl_mark_colour(KL_MARK_LOOK_GLASS, layer));
}

/* S1: the mark, what the installer does, the warning, the network, and the probe's state. */
static int
screen_welcome(
	struct inst_app *app,
	int x,
	int top,
	int width)
{
	const struct kl_theme *theme;
	char words[256];
	int pressed;
	int y;

	/* The mark and the greeting beside it. */
	theme = app->style.theme;
	screen_mark(app, x, top, SCREEN_MARK);
	(void)kl_tr_format(words, sizeof(words), kl_tr("{1} will be installed on a disk of this computer."), app->os_name, (const char *)NULL);
	y = screen_lines(app, x + (int)SCREEN_MARK + 24, top + 18, width - (int)SCREEN_MARK - 24, words, 20U, 1, theme->text, 2);
	(void)screen_lines(app, x + (int)SCREEN_MARK + 24, y + 6, width - (int)SCREEN_MARK - 24,
			   kl_tr("The installer asks which release, which disk, how to use it and what to install, then writes it. Nothing is written before you confirm."),
			   SCREEN_TEXT, 0, theme->text_secondary, 4);
	y = top + (int)SCREEN_MARK + SCREEN_GAP + 6;

	/* The warning. */
	y = screen_card(app, x, y, width, kl_tr("Back up your data first"),
			kl_tr("Installing may erase what is on the disk you choose. Copy anything you want to keep to another place before you go on."),
			theme->card_edge);

	/* The network the system comes through. */
	y = screen_card(app, x, y + SCREEN_GAP, width, kl_tr("Connect to the Internet"),
			kl_tr("The system is downloaded from its published releases on GitHub and checked before it is installed. Connect this computer to a network first."),
			theme->card_edge);
	y += SCREEN_GAP;

	/* The probe: running, failed (with Retry), or not on UEFI. */
	if (app->probe_state == 1) {
		y = screen_lines(app, x, y, width, kl_tr("Looking at the disks..."), SCREEN_TEXT, 0, theme->text_secondary, 1);
	} else if (app->probe_state == 3) {
		(void)snprintf(words, sizeof(words), "%s %s", kl_tr("The disks could not be read:"), app->probe_message);
		y = screen_lines(app, x, y, width, words, SCREEN_TEXT, 0, theme->bad, 3);
		pressed = screen_button(app, SCREEN_ID_RETRY, x, y + 8, kl_tr("Try again"), 0U, "retry", NULL);
		if (pressed)
			inst_probe_again(app);
		y += 8 + theme->control_height;
	} else if (app->probe_state == 2 && !app->probe.uefi) {
		y = screen_lines(app, x, y, width, kl_tr("This computer was not started with UEFI. The installer installs only on a computer started with UEFI."),
				 SCREEN_TEXT, 0, theme->bad, 3);
	}

	/* The language. */
	y = screen_lines(app, x, y + 6, width, kl_tr("The installer's words follow the desktop's language (Settings, Languages)."), SCREEN_TEXT_SMALL, 0,
			 theme->text_faint, 2);

	/* Reports the edge below. */
	return y;
}

/*
 * S1a: the published releases offered, one chosen (the newest at first),
 * and the download of its system: under way, done, or why it failed.
 */
static int
screen_releases(
	struct inst_app *app,
	int x,
	int top,
	int width)
{
	const struct kl_theme *theme;
	const struct inst_release *release;
	struct kl_rect rect;
	char title[INST_TAG_MAX + 32U];
	char detail[192];
	char size[32];
	char done[32];
	char date[16];
	char name[INST_TAG_MAX + 16U];
	char words[INST_MESSAGE_MAX + 64U];
	unsigned i;
	int downloading;
	int clicked;
	int selected;
	int pressed;
	int same;
	int y;

	/* What the screen is for. */
	theme = app->style.theme;
	(void)kl_tr_format(words, sizeof(words), kl_tr("{1} is installed from one of its published releases. The newest is chosen; choose another to install it instead."),
			   app->os_name, (const char *)NULL);
	y = screen_lines(app, x, top, width, words, SCREEN_TEXT, 0, theme->text_secondary, 3);
	y += 10;

	/* The list's state: asked, failed (with Try again), or empty. */
	if (app->releases_state == 0 || app->releases_state == 1) {
		y = screen_lines(app, x, y, width, kl_tr("Looking for the releases..."), SCREEN_TEXT, 0, theme->text_secondary, 1);
		return y;
	}
	if (app->releases_state == 3) {
		(void)snprintf(words, sizeof(words), "%s %s", kl_tr("The releases could not be read:"), app->releases_message);
		y = screen_lines(app, x, y, width, words, SCREEN_TEXT, 0, theme->bad, 3);
		pressed = screen_button(app, SCREEN_ID_RELEASES_RETRY, x, y + 8, kl_tr("Try again"), 0U, "releases-retry", NULL);
		if (pressed)
			inst_releases_again(app);
		return y + 8 + theme->control_height;
	}
	if (app->release_count == 0U) {
		(void)kl_tr_format(words, sizeof(words), kl_tr("No release of {1} for this computer has been published yet, so there is nothing to install."),
				   app->os_name, (const char *)NULL);
		y = screen_lines(app, x, y, width, words, SCREEN_TEXT, 0, theme->text, 3);
		pressed = screen_button(app, SCREEN_ID_RELEASES_RETRY, x, y + 8, kl_tr("Look again"), 0U, "releases-retry", NULL);
		if (pressed)
			inst_releases_again(app);
		return y + 8 + theme->control_height;
	}

	/* Each release: its tag, its date and the size of its system; none is chosen while one downloads. */
	downloading = app->download_state == 1;
	for (i = 0; i < app->release_count; i++) {
		release = &app->release[i];
		(void)snprintf(title, sizeof(title), "%s", release->tag);
		if (i == 0U)
			(void)snprintf(title, sizeof(title), "%s (%s)", release->tag, kl_tr("newest"));
		inst_bytes_text(release->bytes, size, sizeof(size));
		(void)snprintf(date, sizeof(date), "%.10s", release->date);
		(void)snprintf(detail, sizeof(detail), "%s %s, %s %s", kl_tr("Published"), date, kl_tr("download"), size);
		rect.x = x;
		rect.y = y;
		rect.width = width;
		rect.height = SCREEN_ROW;
		(void)snprintf(name, sizeof(name), "release-%s", release->tag);
		selected = app->release_chosen == (int)i;
		clicked = screen_choice(app, SCREEN_ID_RELEASE, i, &rect, selected, !downloading, title, detail, name);
		if (clicked)
			inst_release_choose(app, i);

		/* The next row, below this one. */
		y += SCREEN_ROW + 8;
	}

	/* The download of the release chosen. */
	same = 1;
	if (app->release_chosen >= 0)
		same = strcmp(app->download_tag, app->release[app->release_chosen].tag);
	if (app->download_state == 1) {
		inst_bytes_text(app->download_done, done, sizeof(done));
		inst_bytes_text(app->download_total, size, sizeof(size));
		(void)kl_tr_format(words, sizeof(words), kl_tr("Downloading {1}: {2} of {3}"), app->download_tag, done, size, (const char *)NULL);
		y = screen_lines(app, x, y + 4, width, words, SCREEN_TEXT, 0, theme->text, 2);
	} else if (app->download_state == 2 && same == 0) {
		(void)kl_tr_format(words, sizeof(words), kl_tr("{1} is downloaded and checked."), app->download_tag, (const char *)NULL);
		y = screen_lines(app, x, y + 4, width, words, SCREEN_TEXT, 0, theme->good, 2);
	} else if (app->download_state == 3) {
		(void)snprintf(words, sizeof(words), "%s %s", kl_tr("The system could not be downloaded:"), app->download_message);
		y = screen_lines(app, x, y + 4, width, words, SCREEN_TEXT, 0, theme->bad, 3);
		y = screen_lines(app, x, y + 4, width, kl_tr("Next tries again."), SCREEN_TEXT_SMALL, 0, theme->text_secondary, 1);
	} else {
		y = screen_lines(app, x, y + 4, width, kl_tr("Next downloads the system of the release chosen and checks it."), SCREEN_TEXT_SMALL, 0,
				 theme->text_secondary, 2);
	}

	/* Reports the edge below. */
	return y;
}

/* S2: a row each disk, with why one cannot be chosen; Reload. */
static int
screen_disks(
	struct inst_app *app,
	int x,
	int top,
	int width)
{
	const struct inst_disk *disk;
	const char *reason;
	struct kl_rect rect;
	char title[192];
	char detail[256];
	char name[32];
	const char *table;
	int none_differs;
	int damaged;
	unsigned flags;
	unsigned i;
	int clicked;
	int selected;
	int enabled;
	int pressed;
	int y;

	/* Each disk. */
	y = top;
	for (i = 0; i < app->probe.disk_count; i++) {
		disk = &app->probe.disk[i];
		screen_disk_line(app, disk, title, sizeof(title));

		/* The detail: why the disk cannot be chosen, else its partition table. */
		reason = inst_disk_refusal(app, disk);
		if (reason != NULL) {
			(void)snprintf(detail, sizeof(detail), "%s", kl_tr(reason));
		} else {
			/* The table's name, or "none" in the language shown when the disk has no table. */
			table = disk->table;
			none_differs = strcmp(disk->table, "none");
			if (disk->table[0] == '\0' || none_differs == 0)
				table = kl_tr("none");

			/* The line under the disk's name. */
			(void)snprintf(detail, sizeof(detail), "%s: %s, %u %s", kl_tr("Partition table"), table, disk->entries, kl_tr("partitions"));

			/* A table that cannot be read has no partitions to count. */
			damaged = inst_disk_damaged(disk);
			if (damaged)
				(void)snprintf(detail, sizeof(detail), "%s: %s", kl_tr("Partition table"), kl_tr("damaged"));
		}

		/* The row, chosen when it is the disk now selected. */
		rect.x = x;
		rect.y = y;
		rect.width = width;
		rect.height = SCREEN_ROW;
		(void)snprintf(name, sizeof(name), "disk-%s", disk->name);
		selected = app->disk == disk->registration;
		enabled = reason == NULL;
		clicked = screen_choice(app, SCREEN_ID_DISK, i, &rect, selected, enabled, title, detail, name);
		if (clicked) {
			inst_disk_choose(app, disk->registration);
			inst_log("DISK chosen name=%s registration=%u", disk->name, (unsigned)disk->registration);
		}

		/* The next row, below this one. */
		y += SCREEN_ROW + 8;
	}

	/* No disk at all. */
	if (app->probe.disk_count == 0U && app->probe_state == 2)
		y = screen_lines(app, x, y, width, kl_tr("No disk was found. Connect one, then press Reload."), SCREEN_TEXT, 0, app->style.theme->text_secondary, 2);

	/* Reload: the disks asked for again. */
	flags = 0U;
	enabled = inst_helper_busy(app);
	if (enabled)
		flags = KL_BUTTON_DISABLED;
	pressed = screen_button(app, SCREEN_ID_RELOAD, x, y + 6, kl_tr("Reload"), flags, "reload", NULL);
	if (pressed)
		inst_probe_again(app);

	/* Reports the edge below. */
	return y + 6 + app->style.theme->control_height;
}

/* S3: the whole disk, or a free space on it (with why not), and what the whole disk erases. */
static int
screen_handling(
	struct inst_app *app,
	int x,
	int top,
	int width)
{
	const struct kl_theme *theme;
	const struct inst_disk *disk;
	const struct inst_part *part;
	const char *reason;
	const char *detail;
	struct kl_rect rect;
	char line[256];
	unsigned i;
	int clicked;
	int damaged;
	int selected;
	int enabled;
	int y;

	/* The disk. */
	theme = app->style.theme;
	disk = screen_disk(app);
	if (disk == NULL)
		return top;

	/* The whole disk, or why not. */
	reason = inst_whole_refusal(app, disk);
	enabled = 0;
	if (reason == NULL)
		enabled = 1;

	/* What the row says. */
	if (reason != NULL)
		detail = kl_tr(reason);
	else
		detail = kl_tr("Every partition on the disk is erased; an EFI system partition, a swap partition and the system's partition are made.");

	/* The row, as tall as its detail. */
	rect.x = x;
	rect.y = top;
	rect.width = width;
	rect.height = screen_choice_height(app, width, detail);

	/* The row, filled when it is the way chosen. */
	selected = 0;
	if (app->whole == 1)
		selected = 1;

	/* Drawn, and taken when clicked. */
	clicked = screen_choice(app, SCREEN_ID_HANDLING, 0U, &rect, selected, enabled, kl_tr("Use the whole disk"), detail, "whole");
	if (clicked)
		inst_way_choose(app, 1);

	/* The rows below follow it. */
	y = top + rect.height + 8;

	/* A table that cannot be read lists nothing, and the disk may still hold much. */
	damaged = inst_disk_damaged(disk);
	if (damaged && enabled)
		y = screen_damaged(app, x + 42, y + 4, width - 42) + 8;

	/* What it erases. */
	if (disk->part_count > 0U) {
		y = screen_lines(app, x + 42, y + 4, width - 42, kl_tr("These partitions are erased:"), SCREEN_TEXT_SMALL, 1, theme->bad, 1);
		for (i = 0; i < disk->part_count; i++) {
			part = &app->probe.part[disk->first_part + i];
			inst_part_line(disk, part, line, sizeof(line));
			y = screen_lines(app, x + 54, y + 2, width - 54, line, SCREEN_TEXT_SMALL, 0, theme->text_secondary, 1);
		}

		/* Room between the list and the next choice. */
		y += 8;
	}

	/* A free space, or why not. */
	reason = inst_free_refusal(app, disk);
	enabled = reason == NULL;
	if (reason != NULL)
		detail = kl_tr(reason);
	else
		detail = kl_tr("Keep the partitions there are. The system goes into a free space, in the size you choose.");

	/* The second row, as tall as its detail. */
	rect.y = y + 6;
	rect.height = screen_choice_height(app, width, detail);

	/* The row, filled when it is the way chosen. */
	selected = 0;
	if (app->whole == 0)
		selected = 1;

	/* Drawn, and taken when clicked. */
	clicked = screen_choice(app, SCREEN_ID_HANDLING, 1U, &rect, selected, enabled, kl_tr("Use free space on the disk"), detail, "free");
	if (clicked)
		inst_way_choose(app, 0);

	/* Reports the edge below. */
	return rect.y + rect.height;
}

/* The warning of a disk whose partition table cannot be read, in the colour of danger; returns the edge below. */
static int
screen_damaged(
	struct inst_app *app,
	int x,
	int top,
	int width)
{
	int y;

	/* The words say what the screen cannot show. */
	y = screen_lines(app, x, top, width,
			 kl_tr("The partition table of this disk cannot be read. The disk may look empty, but another system or data may still be on it. Using the whole disk erases all of it."),
			 SCREEN_TEXT, 1, app->style.theme->bad, 6);

	/* Reports the edge below. */
	return y;
}

/*
 * S4: the partitions and the free spaces in the disk's order, Delete or
 * Keep for a partition selected, the size asked of a free space chosen,
 * and another installation that stays.  Nothing is written here.
 */
static int
screen_free(
	struct inst_app *app,
	int x,
	int top,
	int width)
{
	const struct kl_theme *theme;
	const struct inst_disk *disk;
	const struct inst_part *part;
	struct inst_room room[INST_ROOMS_MAX];
	struct inst_room taken;
	char words[256];
	unsigned order[INST_PARTS_MAX];
	unsigned held;
	unsigned rooms;
	unsigned next_room;
	unsigned i;
	unsigned j;
	uint64_t least;
	int removed;
	int other;
	int chosen;
	int pressed;
	int y;

	/* The disk. */
	theme = app->style.theme;
	disk = screen_disk(app);
	if (disk == NULL)
		return top;

	/* What to do here. */
	y = screen_lines(app, x, top, width, kl_tr("Choose the free space to install in. Delete a partition to make room; nothing is written before you confirm."),
			 SCREEN_TEXT, 0, theme->text_secondary, 3);
	y += 10;

	/* The partitions by their first sectors. */
	for (i = 0; i < disk->part_count; i++) {
		order[i] = disk->first_part + i;
		for (j = i; j > 0U && app->probe.part[order[j - 1U]].start > app->probe.part[order[j]].start; j--) {
			held = order[j];
			order[j] = order[j - 1U];
			order[j - 1U] = held;
		}
	}

	/* The partitions, each free space before the first partition that reaches past its start. */
	rooms = inst_rooms(app, disk, room, INST_ROOMS_MAX);
	least = inst_free_least_bytes(app);
	next_room = 0U;
	for (i = 0; i < disk->part_count; i++) {
		part = &app->probe.part[order[i]];
		while (next_room < rooms && room[next_room].start < part->start + part->sectors) {
			y = screen_free_room(app, disk, &room[next_room], next_room, least, x, y, width);
			next_room++;
		}

		/* The partition's own row. */
		y = screen_free_part(app, disk, part, i, x, y, width);
	}

	/* The free spaces after the last partition. */
	while (next_room < rooms) {
		y = screen_free_room(app, disk, &room[next_room], next_room, least, x, y, width);
		next_room++;
	}

	/* A gap before what follows. */
	y += 4;

	/* The partition selected: delete it, or keep one marked. */
	part = NULL;
	if (app->has_selected)
		part = inst_part_find(&app->probe, &app->selected);

	/* A partition selected gets its button. */
	if (part != NULL) {
		removed = inst_part_removed(app, part);
		if (removed) {
			pressed = screen_button(app, SCREEN_ID_DELETE, x, y, kl_tr("Keep partition"), 0U, "keep", NULL);
			if (pressed)
				inst_part_mark(app, 0);
		} else {
			pressed = screen_button(app, SCREEN_ID_DELETE, x, y, kl_tr("Delete partition"), KL_BUTTON_DANGER, "delete", NULL);
			if (pressed)
				app->dialog = INST_DIALOG_DELETE;
		}

		/* Below the button. */
		y += theme->control_height + 10;
	}

	/* The free space chosen: the size asked of it. */
	chosen = inst_room_chosen(app, disk, &taken);
	if (chosen)
		y = screen_free_size(app, disk, x, y, width);

	/* Another installation that stays is started from the firmware. */
	other = inst_other_install(app, disk);
	if (other) {
		(void)kl_tr_format(words, sizeof(words), kl_tr("Another installation of {1} on this disk stays. To start it, choose it in the firmware's boot menu."),
				   app->os_name, (const char *)NULL);
		y = screen_lines(app, x, y + 4, width, words, SCREEN_TEXT, 0, theme->text_secondary, 3);
	}

	/* Reports the edge below. */
	return y;
}

/* Draws a partition's row on S4; returns the edge below. */
static int
screen_free_part(
	struct inst_app *app,
	const struct inst_disk *disk,
	const struct inst_part *part,
	uint32_t index,
	int x,
	int top,
	int width)
{
	struct inst_tuple tuple;
	struct kl_rect rect;
	char title[256];
	char detail[256];
	char name[32];
	int selected;
	int removed;
	int clicked;

	/* The detail: a partition deleted, or one the system holds mounted. */
	inst_part_line(disk, part, title, sizeof(title));
	detail[0] = '\0';
	removed = inst_part_removed(app, part);
	if (removed)
		(void)snprintf(detail, sizeof(detail), "%s", kl_tr("Deleted when you install"));
	else if (part->mounted)
		(void)snprintf(detail, sizeof(detail), "%s", kl_tr("Mounted now (it is unmounted before a write)"));

	/* A row with a detail is taller. */
	rect.x = x;
	rect.y = top;
	rect.width = width;
	rect.height = SCREEN_ROW_SMALL;
	if (detail[0] != '\0')
		rect.height = SCREEN_ROW;

	/* The row is selected when it is the partition selected. */
	selected = 0;
	if (app->has_selected) {
		inst_tuple_of(part, &tuple);
		selected = inst_tuple_same(&tuple, &app->selected);
	}

	/* A click selects the partition, and no free space with it. */
	(void)snprintf(name, sizeof(name), "part-%u", part->slot);
	clicked = screen_choice(app, SCREEN_ID_PART, index, &rect, selected, 1, title, detail, name);
	if (clicked) {
		inst_tuple_of(part, &app->selected);
		app->has_selected = 1;
		app->has_room = 0;
		inst_log("PART selected slot=%u", part->slot);
	}

	/* Reports the edge below, with the gap to the next row. */
	return top + rect.height + 6;
}

/* Draws a free space's row on S4, faded when too small; returns the edge below. */
static int
screen_free_room(
	struct inst_app *app,
	const struct inst_disk *disk,
	const struct inst_room *room,
	uint32_t index,
	uint64_t least,
	int x,
	int top,
	int width)
{
	struct kl_rect rect;
	const char *detail;
	char title[256];
	char name[32];
	char size[32];
	uint64_t bytes;
	int selected;
	int enabled;
	int clicked;

	/* Its size. */
	bytes = room->sectors * disk->sector_bytes;
	inst_bytes_text(bytes, size, sizeof(size));
	(void)snprintf(title, sizeof(title), "%s  %s", kl_tr("Free space"), size);

	/* One too small for the system is shown but not chosen. */
	enabled = 1;
	detail = NULL;
	rect.height = SCREEN_ROW_SMALL;
	if (bytes < least) {
		enabled = 0;
		detail = kl_tr("Too small");
		rect.height = SCREEN_ROW;
	}

	/* The row. */
	rect.x = x;
	rect.y = top;
	rect.width = width;
	selected = 0;
	if (app->has_room && app->room_start == room->start)
		selected = 1;

	/* The row's name, by the free space's place. */
	(void)snprintf(name, sizeof(name), "room-%u", index);
	clicked = screen_choice(app, SCREEN_ID_ROOM, index, &rect, selected, enabled, title, detail, name);
	if (clicked)
		inst_room_choose(app, room);

	/* Reports the edge below, with the gap to the next row. */
	return top + rect.height + 6;
}

/* Draws the size asked of the free space chosen, its buttons and what it is made into; returns the edge below. */
static int
screen_free_size(
	struct inst_app *app,
	const struct inst_disk *disk,
	int x,
	int top,
	int width)
{
	const struct kl_theme *theme;
	const char *reason;
	const char *label;
	struct kl_rect rect;
	char words[256];
	char esp_size[32];
	char swap_size[32];
	char root_size[32];
	uint64_t swap_bytes;
	uint64_t bytes;
	unsigned changes;
	int button_width;
	int pressed;
	int sized;
	int y;

	/* The label and the field. */
	theme = app->style.theme;
	label = kl_tr("Size");
	(void)kl_text_draw(&app->text, &app->canvas, x, kl_text_center(SCREEN_TEXT, top, theme->control_height), label, strlen(label), SCREEN_TEXT, 0,
			   theme->text);
	rect.x = x + kl_text_width(&app->text, label, strlen(label), SCREEN_TEXT, 0) + 12;
	rect.y = top;
	rect.width = 160;
	rect.height = theme->control_height;
	changes = kl_field(app->ui, &app->style, SCREEN_ID_SIZE, &rect, &app->room_size, label);
	inst_control(app, "size", &rect, 1);
	if (changes != 0U)
		app->dirty = 1;

	/* All of the free space, or half of it. */
	pressed = screen_button(app, SCREEN_ID_USE_ALL, rect.x + rect.width + 10, top, kl_tr("Use all"), 0U, "use-all", &button_width);
	if (pressed)
		inst_room_use(app, 0);

	/* Half of the free space. */
	pressed = screen_button(app, SCREEN_ID_USE_HALF, rect.x + rect.width + 20 + button_width, top, kl_tr("Use half"), 0U, "use-half", NULL);
	if (pressed)
		inst_room_use(app, 1);

	/* What follows goes below the buttons. */
	y = top + theme->control_height + 8;

	/* What the size is made into, while it may be installed (Next says why when it may not). */
	sized = inst_free_size(app, &bytes, &reason);
	if (sized) {
		swap_bytes = inst_whole_swap_bytes(app, disk);
		inst_bytes_text(INST_ESP_BYTES, esp_size, sizeof(esp_size));
		inst_bytes_text(swap_bytes, swap_size, sizeof(swap_size));
		inst_bytes_text(bytes - INST_ESP_BYTES - swap_bytes, root_size, sizeof(root_size));
		(void)kl_tr_format(words, sizeof(words), kl_tr("EFI system partition {1}, swap {2}, system {3}"), esp_size, swap_size, root_size,
				   (const char *)NULL);
		y = screen_lines(app, x, y, width, words, SCREEN_TEXT_SMALL, 0, theme->text_secondary, 2);
	}

	/* Reports the edge below. */
	return y + 4;
}

/* S7: the items (the base required, the others on and off), the firmware's licences, the sizes. */
static int
screen_items(
	struct inst_app *app,
	int x,
	int top,
	int width)
{
	const struct kl_theme *theme;
	const struct inst_item *item;
	const struct inst_disk *disk;
	const char *reason;
	struct kl_rect rect;
	char needed[32];
	char room[32];
	char words[256];
	const char *agree_text;
	uint64_t bytes;
	uint64_t disk_bytes;
	uint64_t swap_bytes;
	uint64_t free_bytes;
	unsigned i;
	int firmware;
	int sized;
	int depth;
	int pressed;
	int loaded;
	int changed;
	int y;

	/* The top items and the packages' under them ("Other packages" open or closed). */
	theme = app->style.theme;
	y = top;
	for (i = 0; i < app->catalog.item_count; i++) {
		item = &app->catalog.item[i];
		depth = 0;
		if (item->parent >= 0) {
			depth = 1;
			if (app->catalog.item[item->parent].parent >= 0) {
				depth = 2;
				if (!app->other_open)
					continue;
			}
		}

		/* The row, and the edge below it. */
		y = screen_item_row(app, i, x, y, width, depth);
	}

	/* The default packages, which the helper installs after the units. */
	y = screen_packages_row(app, x, y, width);

	/* The firmware's licences, read and agreed. */
	firmware = inst_catalog_has(&app->catalog, "firmware");
	if (firmware && app->catalog.license_count > 0U) {
		y += 10;
		y = screen_lines(app, x, y, width, kl_tr("The firmware comes under its makers' licences. Read them, and agree to install the firmware."), SCREEN_TEXT, 0,
				 theme->text_secondary, 2);
		pressed = screen_button(app, SCREEN_ID_LICENSES, x, y + 6, kl_tr("Read the licences"), 0U, "licenses", NULL);
		if (pressed) {
			loaded = inst_license_load(app, 0U);
			if (loaded == 0) {
				app->license_view = 1;
				kl_scroll_move_to(&app->scroll, 0.0, 0.0, 0, kl_clock_us());
			}
		}

		/* The switch that agrees to the licences, beside the button. */
		rect.x = x + 240;
		rect.y = y + 6 + (theme->control_height - theme->switch_height) / 2;
		rect.width = theme->switch_width;
		rect.height = theme->switch_height;
		changed = kl_switch(app->ui, &app->style, SCREEN_ID_AGREE, rect.x, rect.y, &app->license_agreed, 0U);
		if (changed)
			app->dirty = 1;
		inst_control(app, "license-agree", &rect, 1);

		/* The words beside the switch. */
		agree_text = kl_tr("I agree to the firmware's licences");
		(void)kl_text_draw(&app->text, &app->canvas, rect.x + rect.width + 12, kl_text_center(SCREEN_TEXT, y + 6, theme->control_height),
				   agree_text, strlen(agree_text), SCREEN_TEXT, 0, theme->text);
		y += 6 + theme->control_height;
	}

	/* What it takes, and the room there is. */
	inst_bytes_text(inst_root_needed(app, 0), needed, sizeof(needed));
	(void)snprintf(room, sizeof(room), "%s", "-");
	disk = screen_disk(app);
	if (disk != NULL) {
		disk_bytes = inst_disk_bytes(disk);
		swap_bytes = inst_whole_swap_bytes(app, disk);
		bytes = 0;
		if (app->whole == 1 && disk_bytes > INST_ESP_BYTES + swap_bytes + 2U * INST_MIB)
			bytes = disk_bytes - INST_ESP_BYTES - swap_bytes - 2U * INST_MIB;

		/* A free space: the size asked, when it may be installed. */
		sized = 0;
		if (app->whole == 0)
			sized = inst_free_size(app, &free_bytes, &reason);

		/* What the two other partitions leave of it. */
		if (sized)
			bytes = free_bytes - INST_ESP_BYTES - swap_bytes;

		/* The root's room, as text. */
		inst_bytes_text(bytes, room, sizeof(room));
	}

	/* The sentence that sets the need against the room. */
	(void)kl_tr_format(words, sizeof(words), kl_tr("Needs {1} (with room to spare); the system's partition has {2}."), needed, room, (const char *)NULL);
	y = screen_lines(app, x, y + 14, width, words, SCREEN_TEXT, 1, theme->text, 2);

	/* Reports the edge below. */
	return y;
}

/*
 * Draws the row of the default packages: "Default packages:" and their
 * names, what they take, and a switch that leaves them out.  Nothing is
 * drawn when the helper's settings name none.  Returns the edge below.
 */
static int
screen_packages_row(
	struct inst_app *app,
	int x,
	int top,
	int width)
{
	const struct kl_theme *theme;
	struct kl_rect rect;
	char label[INST_PACKAGES_MAX + 64U];
	char size[32];
	int changed;

	/* No package to offer. */
	if (app->packages[0] == '\0')
		return top;

	/* The label with the names, and what the packages take. */
	theme = app->style.theme;
	(void)kl_tr_format(label, sizeof(label), kl_tr("Default packages: {1}"), app->packages, (const char *)NULL);
	inst_bytes_text(INST_PACKAGES_BYTES, size, sizeof(size));
	(void)kl_text_draw_fit(&app->text, &app->canvas, x, kl_text_center(SCREEN_TEXT, top, SCREEN_ROW_SMALL), label, SCREEN_TEXT, 1, width - 220,
			       theme->text);
	(void)kl_text_draw_fit(&app->text, &app->canvas, x + width - 210, kl_text_center(SCREEN_TEXT_SMALL, top, SCREEN_ROW_SMALL), size, SCREEN_TEXT_SMALL,
			       0, 150, theme->text_secondary);

	/* The switch. */
	rect.x = x + width - theme->switch_width - 4;
	rect.y = top + (SCREEN_ROW_SMALL - theme->switch_height) / 2;
	rect.width = theme->switch_width;
	rect.height = theme->switch_height;
	changed = kl_switch(app->ui, &app->style, SCREEN_ID_PACKAGES, rect.x, rect.y, &app->packages_chosen, 0U);
	inst_control(app, "packages", &rect, 1);
	if (changed)
		app->dirty = 1;

	/* Reports the edge below. */
	return top + SCREEN_ROW_SMALL;
}

/*
 * Draws an item's row: its label, what it takes, a switch (fixed for the
 * base and for an item another needs), and "Show" for a heading that
 * opens.  Returns the edge below.
 */
static int
screen_item_row(
	struct inst_app *app,
	unsigned item,
	int x,
	int top,
	int width,
	int depth)
{
	const struct kl_theme *theme;
	const struct inst_item *entry;
	struct kl_rect rect;
	char detail[192];
	char size[32];
	char name[80];
	const char *toggle_label;
	uint64_t bytes;
	unsigned flags;
	unsigned j;
	int dependency;
	int on;
	int changed;
	int indent;
	int same;
	int pressed;

	/* The heading of the packages: a title, and "Other packages" opens. */
	theme = app->style.theme;
	entry = &app->catalog.item[item];
	indent = depth * 24;
	(void)snprintf(name, sizeof(name), "item-%s", entry->id);
	if (entry->unit_count == 0U) {
		same = strcmp(entry->id, "other");
		if (same != 0) {
			(void)screen_lines(app, x + indent, top + 14, width - indent, kl_tr(entry->label), SCREEN_TEXT_TITLE, 1, theme->text, 1);
			return top + 40;
		}

		/* "Other packages": its title, and a button that opens or closes the list. */
		(void)kl_text_draw_fit(&app->text, &app->canvas, x + indent, kl_text_center(SCREEN_TEXT, top, SCREEN_ROW_SMALL), kl_tr(entry->label),
				       SCREEN_TEXT, 0, width - indent - 120, theme->text);

		/* The button says what pressing it does to the list. */
		toggle_label = kl_tr("Show");
		if (app->other_open)
			toggle_label = kl_tr("Hide");
		pressed = screen_button(app, SCREEN_ID_ITEM, x + width - 100, top + (SCREEN_ROW_SMALL - theme->control_height) / 2, toggle_label, 0U, name, NULL);
		if (pressed)
			inst_item_toggle(app, item);
		return top + SCREEN_ROW_SMALL;
	}

	/* What it takes, and why it cannot be turned off. */
	bytes = 0;
	for (j = 0; j < entry->unit_count; j++)
		bytes += app->catalog.unit[entry->unit[j]].bytes;
	inst_bytes_text(bytes, size, sizeof(size));
	dependency = inst_item_by_dependency(&app->catalog, item);
	if (entry->fallback == 2)
		(void)snprintf(detail, sizeof(detail), "%s, %s", size, kl_tr("required"));
	else if (dependency)
		(void)snprintf(detail, sizeof(detail), "%s, %s", size, kl_tr("comes with another item"));
	else
		(void)snprintf(detail, sizeof(detail), "%s", size);

	/* The label and the detail. */
	(void)kl_text_draw_fit(&app->text, &app->canvas, x + indent, kl_text_center(SCREEN_TEXT, top, SCREEN_ROW_SMALL), kl_tr(entry->label), SCREEN_TEXT,
			       depth == 0, width - indent - 220, theme->text);
	(void)kl_text_draw_fit(&app->text, &app->canvas, x + width - 210, kl_text_center(SCREEN_TEXT_SMALL, top, SCREEN_ROW_SMALL), detail, SCREEN_TEXT_SMALL,
			       0, 150, theme->text_secondary);

	/* The switch. */
	on = entry->chosen || dependency;
	flags = 0;
	if (entry->fallback == 2 || dependency)
		flags = KL_BUTTON_DISABLED;
	rect.x = x + width - theme->switch_width - 4;
	rect.y = top + (SCREEN_ROW_SMALL - theme->switch_height) / 2;
	rect.width = theme->switch_width;
	rect.height = theme->switch_height;
	changed = kl_switch(app->ui, &app->style, SCREEN_ID_ITEM + 1000U + item, rect.x, rect.y, &on, flags);
	inst_control(app, name, &rect, flags == 0U);
	if (changed && flags == 0U)
		inst_item_toggle(app, item);

	/* Reports the edge below. */
	return top + SCREEN_ROW_SMALL;
}

/* S7's licence viewer: the licence, a page at a time, the licences before and after, Close. */
static int
screen_license(
	struct inst_app *app,
	int x,
	int top,
	int width)
{
	const struct kl_theme *theme;
	const struct inst_license *license;
	const char *base;
	char words[256];
	char number[32];
	char count[32];
	struct kl_text_line metrics;
	char piece[512];
	size_t fitted;
	size_t done;
	size_t length;
	size_t end;
	size_t limit;
	unsigned flags;
	int baseline;
	int lines;
	int bx;
	int w;
	int y;
	int pressed;

	/* Which licence. */
	theme = app->style.theme;
	license = &app->catalog.license[app->license_index];
	base = strrchr(license->path, '/');
	if (base != NULL)
		base = base + 1;
	else
		base = license->path;
	(void)snprintf(number, sizeof(number), "%u", app->license_index + 1U);
	(void)snprintf(count, sizeof(count), "%u", app->catalog.license_count);
	(void)kl_tr_format(words, sizeof(words), kl_tr("Licence {1} of {2}: {3}, {4}"), number, count, license->package, base, (const char *)NULL);
	y = screen_lines(app, x, top, width, words, SCREEN_TEXT_TITLE, 1, theme->text, 2);

	/* The buttons: the licence before and after, the page before and after, Close. */
	bx = x;

	/* The licence before, faded on the first. */
	flags = 0U;
	if (app->license_index == 0U)
		flags = KL_BUTTON_DISABLED;
	pressed = screen_button(app, SCREEN_ID_LICENSE_BEFORE, bx, y + 6, kl_tr("Previous licence"), flags, "license-before", &w);
	if (pressed)
		(void)inst_license_load(app, app->license_index - 1U);
	bx += w + 8;

	/* The licence after, faded on the last. */
	flags = 0U;
	if (app->license_index + 1U >= app->catalog.license_count)
		flags = KL_BUTTON_DISABLED;
	pressed = screen_button(app, SCREEN_ID_LICENSE_AFTER, bx, y + 6, kl_tr("Next licence"), flags, "license-after", &w);
	if (pressed)
		(void)inst_license_load(app, app->license_index + 1U);
	bx += w + 8;

	/* The page before, faded on the first page. */
	flags = 0U;
	if (app->license_depth == 0U)
		flags = KL_BUTTON_DISABLED;
	pressed = screen_button(app, SCREEN_ID_PAGE_BEFORE, bx, y + 6, kl_tr("Previous page"), flags, "page-before", &w);
	bx += w + 8;
	if (pressed) {
		app->license_depth--;
		app->license_offset = app->license_history[app->license_depth];
	}

	/* The page after, faded on the last page. */
	flags = 0U;
	if (app->license_page_end >= app->license_length)
		flags = KL_BUTTON_DISABLED;
	pressed = screen_button(app, SCREEN_ID_PAGE_AFTER, bx, y + 6, kl_tr("Next page"), flags, "page-after", &w);
	bx += w + 8;
	if (pressed) {
		if (app->license_depth < sizeof(app->license_history) / sizeof(app->license_history[0])) {
			app->license_history[app->license_depth] = app->license_offset;
			app->license_depth++;
		}

		/* The next page starts where this one ended. */
		app->license_offset = app->license_page_end;
	}

	/* Back to the items: the viewer closes. */
	pressed = screen_button(app, SCREEN_ID_LICENSE_CLOSE, bx, y + 6, kl_tr("Back to the items"), KL_BUTTON_PRIMARY, "license-close", &w);
	if (pressed) {
		app->license_view = 0;
		inst_license_close(app);
		return y;
	}

	/* The page starts below the buttons. */
	y += 6 + theme->control_height + 12;

	/* The page: lines broken to the column, a newline ending one. */
	if (app->license_text == NULL)
		return y;
	kl_text_metrics(&app->text, SCREEN_TEXT_SMALL, &metrics);
	baseline = y + metrics.ascent;
	done = app->license_offset;
	for (lines = 0; done < app->license_length && lines < SCREEN_LICENSE_LINES; lines++) {
		/* The rest of the text's line, at most a piece. */
		end = done;
		while (end < app->license_length && app->license_text[end] != '\n')
			end++;
		limit = end;
		if (limit > done && app->license_text[limit - 1U] == '\r')
			limit--;
		length = limit - done;
		if (length >= sizeof(piece))
			length = sizeof(piece) - 1U;
		memcpy(piece, app->license_text + done, length);
		piece[length] = '\0';

		/* As much of it as the column takes (a word longer than the column is cut). */
		if (length > 0U) {
			fitted = kl_text_break(&app->text, piece, SCREEN_TEXT_SMALL, 0, width);
			if (fitted == 0U || fitted > length)
				fitted = length;
			(void)kl_text_draw(&app->text, &app->canvas, x, baseline, piece, fitted, SCREEN_TEXT_SMALL, 0, theme->text_secondary);
			done += fitted;
			while (done < limit && app->license_text[done] == ' ')
				done++;
		}

		/* The end of the text's line is passed. */
		if (done >= limit)
			done = end;
		if (done == end && done < app->license_length)
			done++;
		baseline += metrics.height + 2;
	}

	/* Where the next page starts. */
	app->license_page_end = done;

	/* Reports the edge below. */
	return baseline;
}

/* S7a: the user, the automatic login and the computer's name. */
static int
screen_user(
	struct inst_app *app,
	int x,
	int top,
	int width)
{
	const struct kl_theme *theme;
	struct kl_rect rect;
	int changed;
	int y;

	/* The fields. */
	theme = app->style.theme;
	y = screen_field_row(app, 0U, x, top, width, kl_tr("User name"), &app->user, kl_tr("small letters, such as alice"), "user");
	y = screen_field_row(app, 1U, x, y, width, kl_tr("Full name"), &app->fullname, kl_tr("Optional"), "fullname");
	y = screen_field_row(app, 2U, x, y, width, kl_tr("Computer's name"), &app->hostname, "zedbsd", "hostname");

	/* The automatic login: the installed system always starts at the desktop's login. */
	(void)kl_row(&app->style, x - 20, y, width + 20, kl_tr("Log in automatically"), "", 1);
	rect.x = x + 220;
	rect.y = y + (40 - theme->switch_height) / 2;
	rect.width = theme->switch_width;
	rect.height = theme->switch_height;

	/* The switch, and a redraw when it was turned. */
	changed = kl_switch(app->ui, &app->style, SCREEN_ID_AUTOLOGIN, rect.x, rect.y, &app->autologin, 0U);
	if (changed)
		app->dirty = 1;
	inst_control(app, "autologin", &rect, 1);
	y += 40;

	/* The user's rights. */
	y = screen_lines(app, x, y + 8, width, kl_tr("The user is an administrator of the installed system (the wheel group)."), SCREEN_TEXT_SMALL, 0,
			 theme->text_secondary, 2);

	/* Reports the edge below. */
	return y;
}

/*
 * S7b: the PIN in a card: its field with the arrow at its right, a line that
 * says what is expected, and the keys 1 to 9, OK, 0 and erase.  Above the
 * card, what the security chip does or why it made no Secure PIN; under a
 * Secure PIN's card, "Use a PIN Instead".  While the chip works, the card
 * and that button are faded.
 */
static int
screen_pin(
	struct inst_app *app,
	int x,
	int top,
	int width)
{
	/* The keys in order: the digits, OK ('o'), 0 and erase ('e'). */
	static const char keys[] = "123456789o0e";
	static const char *const names[] = {
		"pin-1", "pin-2", "pin-3", "pin-4", "pin-5", "pin-6", "pin-7", "pin-8", "pin-9", "pin-ok", "pin-0", "pin-erase"
	};
	const struct kl_theme *theme;
	struct kl_field *field;
	const char *placeholder;
	const char *banner;
	const char *note;
	const char *label;
	kl_color color;
	struct kl_rect rect;
	char digit[2];
	unsigned changes;
	unsigned flags;
	unsigned i;
	int card_width;
	int card_height;
	int card_top;
	int inner_x;
	int inner_width;
	int key_width;
	int plain_width;
	int plain;
	int making;
	int submit;
	int chosen;
	int pressed;
	int bottom;
	int y;

	/* What the security chip does, or why it made no Secure PIN, above the card. */
	theme = app->style.theme;
	making = app->pin_note == INST_PIN_MAKING;
	banner = NULL;
	color = theme->text_secondary;
	if (making) {
		banner = kl_tr("Setting up the security chip. This can take a few seconds...");
	} else if (app->pin_word[0] != '\0') {
		banner = kl_tr(screen_chip_reason(app->pin_word));
		color = theme->bad;
	}
	card_top = top;
	if (banner != NULL)
		card_top = screen_lines(app, x, top, width, banner, SCREEN_TEXT, 0, color, 3) + 8;

	/* The card, in the middle of the pane. */
	card_width = width;
	if (card_width > 380)
		card_width = 380;
	card_height = SCREEN_PAD + 40 + 8 + 20 + 6 + 4 * 40 + 3 * 6 + SCREEN_PAD;
	rect.x = x + (width - card_width) / 2;
	rect.y = card_top;
	rect.width = card_width;
	rect.height = card_height;
	kl_canvas_round(&app->canvas, (float)rect.x, (float)rect.y, (float)rect.width, (float)rect.height, theme->card_radius, theme->card);
	kl_canvas_round_border(&app->canvas, (float)rect.x, (float)rect.y, (float)rect.width, (float)rect.height, theme->card_radius, 1.0f,
			       theme->card_edge);
	inner_x = rect.x + SCREEN_PAD;
	inner_width = card_width - 2 * SCREEN_PAD;
	y = card_top + SCREEN_PAD;

	/* The field of the typing shown, which holds the keyboard from the start. */
	field = &app->pin;
	placeholder = kl_tr("New PIN");
	if (app->pin_second) {
		field = &app->pin_again;
		placeholder = kl_tr("The same digits again");
	}
	if (app->pin_focus && !making) {
		kl_ui_set_focus(app->ui, SCREEN_ID_PIN, 0U);
		app->pin_focus = 0;
	}
	rect.x = inner_x;
	rect.y = y;
	rect.width = inner_width - 60;
	rect.height = 40;

	/* While the chip works, the field is a faded box that takes nothing. */
	changes = 0U;
	if (making) {
		kl_canvas_round(&app->canvas, (float)rect.x, (float)rect.y, (float)rect.width, (float)rect.height, theme->control_radius,
				kl_color_mix(theme->card, theme->card_edge, 0.5f));
		kl_canvas_round_border(&app->canvas, (float)rect.x, (float)rect.y, (float)rect.width, (float)rect.height, theme->control_radius,
				       1.0f, theme->card_edge);
	} else {
		changes = kl_field(app->ui, &app->style, SCREEN_ID_PIN, &rect, field, placeholder);
	}
	inst_control(app, "pin", &rect, !making);
	if (changes != 0U)
		app->dirty = 1;
	submit = 0;
	if ((changes & KL_FIELD_SUBMITTED) != 0U)
		submit = 1;

	/* The arrow at its right. */
	rect.x = inner_x + inner_width - 52;
	rect.width = 52;
	flags = KL_BUTTON_PRIMARY;
	if (making)
		flags |= KL_BUTTON_DISABLED;
	pressed = kl_button(app->ui, &app->style, SCREEN_ID_PIN_GO, &rect, "\xe2\x86\x92", flags);
	inst_control(app, "pin-go", &rect, !making);
	if (pressed)
		submit = 1;
	y += 40 + 8;

	/* The line under them, whose room stays also when there is nothing to say. */
	note = NULL;
	color = theme->text_secondary;
	switch (app->pin_note) {
	case INST_PIN_AGAIN:
		note = kl_tr("Type it once more.");
		break;
	case INST_PIN_SHAPE:
		note = kl_tr("Use four to six digits.");
		color = theme->bad;
		break;
	case INST_PIN_DIFFER:
		note = kl_tr("The two do not match. Choose again.");
		color = theme->bad;
		break;
	default:
		break;
	}
	if (note != NULL)
		(void)kl_text_draw_fit(&app->text, &app->canvas, inner_x, kl_text_center(SCREEN_TEXT_SMALL, y, 20), note, SCREEN_TEXT_SMALL, 0,
				       inner_width, color);
	y += 20 + 6;

	/* The keys, three across. */
	key_width = (inner_width - 2 * 6) / 3;
	chosen = -1;
	flags = 0U;
	if (making)
		flags = KL_BUTTON_DISABLED;
	for (i = 0; keys[i] != '\0'; i++) {
		rect.x = inner_x + (int)(i % 3U) * (key_width + 6);
		rect.y = y + (int)(i / 3U) * (40 + 6);
		rect.width = key_width;
		rect.height = 40;
		digit[0] = keys[i];
		digit[1] = '\0';
		label = digit;
		if (keys[i] == 'o')
			label = "OK";
		if (keys[i] == 'e')
			label = "\xe2\x86\x90";
		pressed = kl_button(app->ui, &app->style, SCREEN_ID_PIN_KEY + 100U * (i + 1U), &rect, label, flags);
		inst_control(app, names[i], &rect, !making);
		if (pressed)
			chosen = (int)i;
	}

	/* Under a Secure PIN's card, the way to a PIN without the chip. */
	bottom = card_top + card_height;
	plain = 0;
	if (app->secure) {
		(void)screen_button(app, SCREEN_ID_PIN_PLAIN, 0, 0, kl_tr("Use a PIN Instead"), 0U, NULL, &plain_width);
		plain = screen_button(app, SCREEN_ID_PIN_PLAIN, x + (width - plain_width) / 2, bottom + 12, kl_tr("Use a PIN Instead"), flags,
				      "pin-plain", NULL);
		bottom += 12 + theme->control_height;
	}

	/* What was pressed is done once every key is drawn (the field it changes may be another then). */
	if (chosen >= 0) {
		app->pin_focus = 1;
		app->dirty = 1;
		if (keys[chosen] == 'o') {
			submit = 1;
		} else if (keys[chosen] == 'e') {
			screen_pin_erase(field);
		} else {
			screen_pin_digit(field, keys[chosen]);
		}
	}
	if (submit)
		inst_pin_submit(app);
	if (plain)
		inst_pin_plain(app);

	/* Reports the edge below the card and its button. */
	return bottom;
}

/* Types a digit into a field of the PIN; a full field takes no more. */
static void
screen_pin_digit(
	struct kl_field *field,
	char digit)
{
	char typed[16];
	size_t length;

	/* The text with the digit after it; the field's limit cuts it. */
	length = field->length;
	if (length + 2U > sizeof(typed))
		return;
	memcpy(typed, field->text, length);
	typed[length] = digit;
	typed[length + 1U] = '\0';
	kl_field_set(field, typed);
	memset(typed, 0, sizeof(typed));
}

/* Takes the last character from a field of the PIN. */
static void
screen_pin_erase(
	struct kl_field *field)
{
	char kept[16];
	size_t length;

	/* The text without its last character (all of its bytes). */
	length = field->length;
	while (length > 0U && ((unsigned char)field->text[length - 1U] & 0xc0U) == 0x80U)
		length--;
	if (length > 0U)
		length--;
	if (length + 1U > sizeof(kept))
		return;
	memcpy(kept, field->text, length);
	kept[length] = '\0';
	kl_field_set(field, kept);
	memset(kept, 0, sizeof(kept));
}

/*
 * S7c: the password, typed twice.  With a Secure PIN, first the choice to
 * go without one, the fields shown only for the other choice.
 */
static int
screen_password(
	struct inst_app *app,
	int x,
	int top,
	int width)
{
	struct kl_rect rect;
	const char *detail;
	int clicked;
	int y;

	/* The two choices of a Secure PIN. */
	y = top;
	if (app->secure) {
		detail = kl_tr("A recovery code comes next. SSH and the text screen take no password.");
		rect.x = x;
		rect.y = y;
		rect.width = width;
		rect.height = screen_choice_height(app, width, detail);
		clicked = screen_choice(app, SCREEN_ID_SIGNIN, 0U, &rect, app->no_password, 1, kl_tr("Go without a password"), detail,
					"password-none");
		if (clicked)
			app->no_password = 1;
		y += rect.height + 8;

		/* The other one, which also serves outside the desktop. */
		detail = kl_tr("It also works for SSH and the text screen.");
		rect.y = y;
		rect.height = screen_choice_height(app, width, detail);
		clicked = screen_choice(app, SCREEN_ID_SIGNIN, 1U, &rect, !app->no_password, 1, kl_tr("Choose a password"), detail,
					"password-choose");
		if (clicked)
			app->no_password = 0;
		y += rect.height + SCREEN_GAP;

		/* No password, no fields. */
		if (app->no_password)
			return y;
	}

	/* The two fields. */
	y = screen_field_row(app, 3U, x, y, width, kl_tr("Password"), &app->password, kl_tr("The user's password"), "password");
	y = screen_field_row(app, 4U, x, y, width, kl_tr("Password again"), &app->password_again, kl_tr("The same again"), "password-again");

	/* Reports the edge below. */
	return y;
}

/* S7d: the recovery code in five boxes of four characters, each character in the same room. */
static int
screen_code(
	struct inst_app *app,
	int x,
	int top,
	int width)
{
	const struct kl_theme *theme;
	struct kl_rect rect;
	char character[2];
	size_t length;
	size_t i;
	unsigned in_box;
	int box_width;
	int total;
	int boxes;
	int box_x;
	int character_width;
	int baseline;

	/* The boxes a code takes, in the middle of the pane. */
	theme = app->style.theme;
	length = strlen(app->recovery);
	boxes = (int)((length + SCREEN_CODE_GROUP - 1U) / SCREEN_CODE_GROUP);
	box_width = (int)SCREEN_CODE_GROUP * SCREEN_CODE_CELL + 2 * SCREEN_CODE_PAD;
	total = boxes * box_width + (boxes - 1) * SCREEN_CODE_GAP;
	rect.x = x + (width - total) / 2;
	rect.y = top + 4;
	rect.width = total;
	rect.height = SCREEN_CODE_HEIGHT;
	inst_control(app, "recovery-code", &rect, 1);

	/* Each character, in the middle of its room of its box. */
	baseline = kl_text_center(SCREEN_CODE_TEXT, rect.y, rect.height);
	box_x = rect.x;
	in_box = 0U;
	for (i = 0; i < length; i++) {
		if (in_box == 0U) {
			kl_canvas_round(&app->canvas, (float)box_x, (float)rect.y, (float)box_width, (float)rect.height, theme->control_radius,
					theme->card);
			kl_canvas_round_border(&app->canvas, (float)box_x, (float)rect.y, (float)box_width, (float)rect.height,
					       theme->control_radius, 1.0f, theme->card_edge);
		}
		character[0] = app->recovery[i];
		character[1] = '\0';
		character_width = kl_text_width(&app->text, character, 1U, SCREEN_CODE_TEXT, 0);
		(void)kl_text_draw(&app->text, &app->canvas,
				   box_x + SCREEN_CODE_PAD + (int)in_box * SCREEN_CODE_CELL + (SCREEN_CODE_CELL - character_width) / 2, baseline,
				   character, 1U, SCREEN_CODE_TEXT, 0, theme->text);

		/* A full box is followed by the next. */
		in_box++;
		if (in_box == SCREEN_CODE_GROUP) {
			in_box = 0U;
			box_x += box_width + SCREEN_CODE_GAP;
		}
	}
	memset(character, 0, sizeof(character));

	/* Reports the edge below. */
	return rect.y + rect.height;
}

/* Gives why no Secure PIN was made, by passkey's word for it. */
static const char *
screen_chip_reason(
	const char *word)
{
	static const struct {
		const char *word;
		const char *reason;
	} reasons[] = {
		{ "device", "The security chip did not answer. Choose a PIN instead." },
		{ "busy", "The security chip did not answer. Choose a PIN instead." },
		{ "internal", "The security chip did not answer. Choose a PIN instead." },
		{ "chip-owned", "Another system has locked the security chip, so the Secure PIN cannot be used." },
		{ "chip-locked", "The security chip takes no new PIN for now. Choose a PIN instead." }
	};
	size_t index;
	int same;

	/* The word among those with words of their own. */
	for (index = 0; index < sizeof(reasons) / sizeof(reasons[0]); index++) {
		same = strcmp(word, reasons[index].word);
		if (same == 0)
			return reasons[index].reason;
	}

	/* Any other: the chip is not one a Secure PIN can use. */
	return "This security chip cannot hold a Secure PIN.";
}

/* Draws a row of a label and a field; returns the edge below. */
static int
screen_field_row(
	struct inst_app *app,
	uint32_t index,
	int x,
	int top,
	int width,
	const char *label,
	struct kl_field *field,
	const char *placeholder,
	const char *name)
{
	struct kl_rect rect;
	unsigned changes;

	/* The label at the left, the field at its right. */
	(void)kl_text_draw_fit(&app->text, &app->canvas, x, kl_text_center(SCREEN_TEXT, top, 44), label, SCREEN_TEXT, 0, 210, app->style.theme->text);
	rect.x = x + 220;
	rect.y = top + (44 - app->style.theme->control_height) / 2;
	rect.width = width - 220;
	if (rect.width > 420)
		rect.width = 420;
	rect.height = app->style.theme->control_height;
	changes = kl_field(app->ui, &app->style, SCREEN_ID_FIELD + 100U * (index + 1U), &rect, field, placeholder);
	inst_control(app, name, &rect, 1);
	if (changes != 0U)
		app->dirty = 1;
	if ((changes & KL_FIELD_SUBMITTED) != 0U)
		inst_next(app);

	/* Reports the edge below. */
	return top + 44;
}

/* S8: everything the installation does, the disk's erasure agreed, before Install. */
static int
screen_confirm(
	struct inst_app *app,
	int x,
	int top,
	int width)
{
	const struct kl_theme *theme;
	const struct inst_disk *disk;
	const struct inst_part *part;
	const struct inst_item *item;
	char line[512];
	char text[256];
	char esp_size[32];
	char swap_size[32];
	const char *separator;
	const char *automatic;
	const char *signin;
	size_t used;
	size_t room;
	unsigned i;
	unsigned removed;
	int dependency;
	const char *root;
	int damaged;
	int sudo;
	int y;

	/* The disk. */
	theme = app->style.theme;
	disk = screen_disk(app);
	if (disk == NULL)
		return top;
	y = top;
	screen_disk_line(app, disk, line, sizeof(line));
	screen_summary_row(app, x, &y, width, kl_tr("Disk"), line);

	/* The layout. */
	if (app->whole == 1) {
		inst_bytes_text(INST_ESP_BYTES, esp_size, sizeof(esp_size));
		inst_bytes_text(inst_whole_swap_bytes(app, disk), swap_size, sizeof(swap_size));
		(void)kl_tr_format(line, sizeof(line), kl_tr("The whole disk: an EFI system partition of {1}, a swap partition of {2}, the system's partition in the rest"),
				   esp_size, swap_size, (const char *)NULL);
		screen_summary_row(app, x, &y, width, kl_tr("Partitions"), line);
		for (i = 0; i < disk->part_count; i++) {
			part = &app->probe.part[disk->first_part + i];
			inst_part_line(disk, part, text, sizeof(text));
			(void)snprintf(line, sizeof(line), "%s %s", kl_tr("Erased:"), text);
			y = screen_lines(app, x + 220, y, width - 220, line, SCREEN_TEXT_SMALL, 0, theme->bad, 2) + 2;
		}
	} else {
		screen_confirm_free(app, disk, x, &y, width);
	}

	/* The loader's place. */
	screen_summary_row(app, x, &y, width, kl_tr("Loader"), "\\EFI\\BOOT\\BOOTX64.EFI");

	/* The items. */
	used = 0;
	line[0] = '\0';
	for (i = 0; i < app->catalog.item_count; i++) {
		item = &app->catalog.item[i];

		/* A heading, and an item that is neither chosen nor needed, are not listed. */
		if (item->unit_count == 0U)
			continue;
		dependency = inst_item_by_dependency(&app->catalog, i);
		if (!item->chosen && !dependency)
			continue;

		/* The label, after a comma unless it is the first. */
		separator = "";
		if (used > 0U)
			separator = ", ";
		room = 0U;
		if (used < sizeof(line))
			room = sizeof(line) - used;
		used += (size_t)snprintf(line + used, room, "%s%s", separator, kl_tr(item->label));
		if (used >= sizeof(line))
			break;
	}

	/* The items installed. */
	screen_summary_row(app, x, &y, width, kl_tr("Install"), line);

	/* The default packages, when they are kept. */
	if (app->packages[0] != '\0' && app->packages_chosen)
		screen_summary_row(app, x, &y, width, kl_tr("Packages"), app->packages);

	/* The user, and whether the desktop logs in by itself. */
	separator = "";
	automatic = "";
	if (app->autologin) {
		separator = ", ";
		automatic = kl_tr("logs in automatically");
	}

	/* The user's line. */
	(void)snprintf(line, sizeof(line), "%s%s%s", app->user.text, separator, automatic);
	screen_summary_row(app, x, &y, width, kl_tr("User"), line);
	signin = kl_tr("PIN and a password");
	if (app->secure)
		signin = kl_tr("Secure PIN and a password");
	if (app->no_password)
		signin = kl_tr("Secure PIN, no password");
	screen_summary_row(app, x, &y, width, kl_tr("Sign-in"), signin);

	/* Root is locked where sudo is installed, and has the user's password, if any, elsewhere. */
	root = kl_tr("The user's password");
	if (app->no_password)
		root = kl_tr("Locked.");
	sudo = inst_catalog_has(&app->catalog, app->catalog.sudo_unit);
	if (sudo)
		root = kl_tr("Locked. Use sudo.");
	screen_summary_row(app, x, &y, width, kl_tr("Root"), root);
	screen_summary_row(app, x, &y, width, kl_tr("Computer's name"), app->hostname.text);

	/* The whole disk's erasure, or the deletion of the partitions listed, agreed. */
	removed = inst_removed_on(app, disk);
	if (app->whole == 1) {
		y += 8;
		y = screen_lines(app, x, y, width, kl_tr("Everything on the disk is erased."), SCREEN_TEXT_TITLE, 1, theme->bad, 1);

		/* A table that cannot be read is agreed to with its warning. */
		damaged = inst_disk_damaged(disk);
		if (damaged) {
			y = screen_damaged(app, x, y + 6, width);
			y = screen_agree(app, x, y + 8, kl_tr("Erase the disk and anything still on it"));
		} else {
			y = screen_agree(app, x, y + 8, kl_tr("Erase the disk"));
		}
	} else if (removed > 0U) {
		y = screen_agree(app, x, y + 8, kl_tr("Delete the partitions listed"));
	}

	/* Reports the edge below. */
	return y;
}

/*
 * S8's rows of a free space: the three partitions made in it, the
 * partitions deleted, and how many stay.
 */
static void
screen_confirm_free(
	struct inst_app *app,
	const struct inst_disk *disk,
	int x,
	int *top,
	int width)
{
	const struct kl_theme *theme;
	const struct inst_part *part;
	const char *reason;
	struct inst_room room;
	char line[512];
	char text[256];
	char words[256];
	char room_size[32];
	char esp_size[32];
	char swap_size[32];
	char root_size[32];
	char number[32];
	uint64_t swap_bytes;
	uint64_t bytes;
	unsigned removed;
	unsigned kept;
	unsigned i;
	int marked;
	int chosen;
	int sized;

	/* The free space and the three partitions made in the size asked. */
	theme = app->style.theme;
	line[0] = '\0';
	sized = inst_free_size(app, &bytes, &reason);
	chosen = inst_room_chosen(app, disk, &room);
	if (sized && chosen) {
		swap_bytes = inst_whole_swap_bytes(app, disk);
		inst_bytes_text(room.sectors * disk->sector_bytes, room_size, sizeof(room_size));
		inst_bytes_text(INST_ESP_BYTES, esp_size, sizeof(esp_size));
		inst_bytes_text(swap_bytes, swap_size, sizeof(swap_size));
		inst_bytes_text(bytes - INST_ESP_BYTES - swap_bytes, root_size, sizeof(root_size));
		(void)kl_tr_format(line, sizeof(line),
				   kl_tr("In a free space of {1}: an EFI system partition of {2}, a swap partition of {3}, the system's partition of {4}"),
				   room_size, esp_size, swap_size, root_size, (const char *)NULL);
	}

	/* The row, empty when there is nothing to say. */
	screen_summary_row(app, x, top, width, kl_tr("Partitions"), line);

	/* The partitions deleted, in the warning's colour and words. */
	for (i = 0; i < disk->part_count; i++) {
		part = &app->probe.part[disk->first_part + i];
		marked = inst_part_removed(app, part);
		if (!marked)
			continue;

		/* Its line, as S4 showed it. */
		inst_part_line(disk, part, text, sizeof(text));
		(void)snprintf(line, sizeof(line), "%s %s", kl_tr("Deleted:"), text);
		*top = screen_lines(app, x + 220, *top, width - 220, line, SCREEN_TEXT_SMALL, 0, theme->bad, 2) + 2;
	}

	/* How many stay. */
	removed = inst_removed_on(app, disk);
	kept = 0U;
	if (disk->entries > removed)
		kept = disk->entries - removed;

	/* The count of those that stay. */
	if (kept > 0U) {
		(void)snprintf(number, sizeof(number), "%u", kept);
		(void)kl_tr_format(words, sizeof(words), kl_trn("{1} partition stays as it is.", "{1} partitions stay as they are.", kept), number,
				   (const char *)NULL);
		*top = screen_lines(app, x + 220, *top + 2, width - 220, words, SCREEN_TEXT_SMALL, 0, theme->text_secondary, 2) + 6;
	}
}

/* Draws S8's switch that agrees to what is erased, with its words; returns the edge below. */
static int
screen_agree(
	struct inst_app *app,
	int x,
	int top,
	const char *words)
{
	const struct kl_theme *theme;
	struct kl_rect rect;
	int changed;

	/* The switch. */
	theme = app->style.theme;
	rect.x = x;
	rect.y = top;
	rect.width = theme->switch_width;
	rect.height = theme->switch_height;
	changed = kl_switch(app->ui, &app->style, SCREEN_ID_ERASE, rect.x, rect.y, &app->erase_agreed, 0U);
	if (changed)
		app->dirty = 1;

	/* The control's place, recorded for the log. */
	inst_control(app, "erase-agree", &rect, 1);

	/* The words beside it. */
	(void)kl_text_draw(&app->text, &app->canvas, rect.x + rect.width + 12, kl_text_center(SCREEN_TEXT, rect.y, rect.height), words, strlen(words),
			   SCREEN_TEXT, 0, theme->text);

	/* Reports the edge below. */
	return rect.y + rect.height + 6;
}

/* Draws a row of a summary: its label and its value broken into lines. */
static void
screen_summary_row(
	struct inst_app *app,
	int x,
	int *top,
	int width,
	const char *label,
	const char *value)
{
	int bottom;

	/* The label, and the value at its right. */
	(void)kl_text_draw_fit(&app->text, &app->canvas, x, *top + 16, label, SCREEN_TEXT, 1, 210, app->style.theme->text);
	bottom = screen_lines(app, x + 220, *top + 2, width - 220, value, SCREEN_TEXT, 0, app->style.theme->text_secondary, 4);
	if (bottom < *top + 28)
		bottom = *top + 28;
	*top = bottom + 6;
}

/* S9: the step, the bar, the unit, the time, the warning. */
static int
screen_progress(
	struct inst_app *app,
	int x,
	int top,
	int width,
	uint64_t now_us)
{
	const struct kl_theme *theme;
	struct kl_rect bar;
	char words[256];
	char number[16];
	char total[16];
	char done[32];
	char all[32];
	char clock[32];
	const char *step_words;
	double fraction;
	uint64_t seconds;
	unsigned done_steps;
	size_t length;
	int same;
	int y;

	/* The step. */
	theme = app->style.theme;
	(void)snprintf(number, sizeof(number), "%u", app->step);
	(void)snprintf(total, sizeof(total), "%u", app->steps);
	step_words = kl_tr("Starting");
	if (app->step_name[0] != '\0')
		step_words = kl_tr(screen_step_words(app->step_name));
	(void)kl_tr_format(words, sizeof(words), kl_tr("Step {1} of {2}: {3}"), number, total, step_words, (const char *)NULL);
	if (app->stop_asked) {
		length = strlen(words);
		(void)snprintf(words + length, sizeof(words) - length, " (%s)", kl_tr("stopping"));
	}

	/* The step, drawn large. */
	y = screen_lines(app, x, top + 10, width, words, 18U, 1, theme->text, 2);

	/* The bar: the steps, the unpacking by its bytes within its step. */
	fraction = 0.0;
	if (app->steps > 0U) {
		done_steps = 0U;
		if (app->step > 0U)
			done_steps = app->step - 1U;
		fraction = ((double)done_steps) / (double)app->steps;
	}

	/* Unpacking adds the bytes done within its step. */
	same = strcmp(app->step_name, "unpack");
	if (app->bytes_total > 0U && same == 0)
		fraction += ((double)app->bytes_done / (double)app->bytes_total) / (double)app->steps;
	bar.x = x;
	bar.y = y + 16;
	bar.width = width;
	bar.height = 8;
	kl_progress(&app->style, &bar, fraction, now_us);
	y = bar.y + bar.height + 16;

	/* The unit, the bytes and the time it has taken. */
	if (same == 0 && app->unit_name[0] != '\0') {
		inst_bytes_text(app->bytes_done, done, sizeof(done));
		inst_bytes_text(app->bytes_total, all, sizeof(all));
		(void)kl_tr_format(words, sizeof(words), kl_tr("{1}: {2} of {3}"), app->unit_name, done, all, (const char *)NULL);
		y = screen_lines(app, x, y, width, words, SCREEN_TEXT, 0, theme->text_secondary, 1);
	}

	/* The time since the installation was sent. */
	seconds = (now_us - app->started_us) / 1000000U;
	(void)snprintf(clock, sizeof(clock), "%llu:%02llu", (unsigned long long)(seconds / 60U), (unsigned long long)(seconds % 60U));
	(void)kl_tr_format(words, sizeof(words), kl_tr("Time so far: {1}"), clock, (const char *)NULL);
	y = screen_lines(app, x, y + 4, width, words, SCREEN_TEXT, 0, theme->text_secondary, 1);

	/* The warning. */
	y = screen_card(app, x, y + SCREEN_GAP, width, kl_tr("Do not turn off or restart the computer"),
			kl_tr("The disk is being written. Turning the computer off now leaves the disk partly written."),
			theme->card_edge);

	/* Reports the edge below. */
	return y;
}

/* S10: failed or cancelled, the step and its reason, and what the disk holds now. */
static int
screen_failed(
	struct inst_app *app,
	int x,
	int top,
	int width)
{
	const struct kl_theme *theme;
	char words[512];
	unsigned i;
	int same_check;
	int same_start;
	int y;

	/* What happened. */
	theme = app->style.theme;
	y = top;
	if (app->fail_step[0] != '\0') {
		(void)kl_tr_format(words, sizeof(words), kl_tr("At the step {1}: {2}"), kl_tr(screen_step_words(app->fail_step)), kl_tr(app->fail_text), (const char *)NULL);
		if (!app->canceled)
			y = screen_lines(app, x, y, width, words, SCREEN_TEXT, 0, theme->bad, 4) + 8;
		else
			y = screen_lines(app, x, y, width, words, SCREEN_TEXT, 0, theme->text_secondary, 4) + 8;
	}

	/* The changes written to the table, or none: none too when the helper said the installation wrote nothing. */
	y = screen_lines(app, x, y + 4, width, kl_tr("What the disk holds now"), SCREEN_TEXT_TITLE, 1, theme->text, 1) + 4;
	if (app->write_count == 0U &&
	    (app->fail_step[0] == '\0' ||
	     app->disk_unchanged))
		y = screen_lines(app, x + 12, y, width - 12, kl_tr("The disk was not changed."), SCREEN_TEXT, 0, theme->text_secondary, 2);

	/* Each change written. */
	for (i = 0; i < app->write_count; i++)
		y = screen_lines(app, x + 12, y + 2, width - 12, app->writes[i], SCREEN_TEXT, 0, theme->text_secondary, 2);

	/* An installation that began: the table and the partitions may have changed. */
	same_check = strcmp(app->fail_step, "check");
	same_start = strcmp(app->fail_step, "start");
	if (app->fail_step[0] != '\0' &&
	    same_check != 0 &&
	    same_start != 0 &&
	    !app->disk_unchanged) {
		y = screen_lines(app, x + 12, y + 2, width - 12,
				 kl_tr("The installation began: the partition table and the partitions may have been changed and formatted. The installed system does not start, for its start was not written. A restart may be needed before the disk is used again."),
				 SCREEN_TEXT, 0, theme->text_secondary, 5);
	}

	/* What the disk holds, as the helper reported it. */
	for (i = 0; i < app->state_count; i++)
		y = screen_lines(app, x + 12, y + 2, width - 12, screen_state_words(app->states[i]), SCREEN_TEXT_SMALL, 0, theme->text_faint, 2);

	/* What to do. */
	y = screen_lines(app, x, y + 12, width, kl_tr("Start over to choose again, or close the installer and keep using the desktop."), SCREEN_TEXT, 0,
			 theme->text_secondary, 2);

	/* Reports the edge below. */
	return y;
}

/* S11: done; how to start the installed system, the user, the rule of the image. */
static int
screen_done(
	struct inst_app *app,
	int x,
	int top,
	int width)
{
	const struct kl_theme *theme;
	char words[512];
	int zedbsd;
	int entry;
	int same;
	int y;

	/* How to start it: the firmware's boot entry, or else the loader's place, decides the words. */
	theme = app->style.theme;
	zedbsd = strstr(app->loader_path, "ZEDBSD") != NULL;
	entry = 0;
	same = strcmp(app->boot_entry, "none");
	if (app->boot_entry[0] != '\0' && same != 0)
		entry = 1;
	screen_mark(app, x, top, 64U);
	(void)kl_tr_format(words, sizeof(words), kl_tr("{1} is installed."), app->os_name, (const char *)NULL);
	y = screen_lines(app, x + 84, top + 20, width - 84, words, 20U, 1, theme->text, 1);
	y = top + 64 + SCREEN_GAP;
	if (entry) {
		(void)kl_tr_format(words, sizeof(words),
				   kl_tr("{1} was added to the firmware's boot menu, first in its boot order. Restart to start {1}; to start another system, choose it in the firmware's boot menu."),
				   app->os_name, (const char *)NULL);
	} else if (zedbsd) {
		(void)kl_tr_format(words, sizeof(words),
				   kl_tr("The disk already had a loader, which was kept. Restart and choose {1} in the firmware's boot menu (\\EFI\\ZEDBSD\\BOOTX64.EFI on the disk)."),
				   app->os_name, (const char *)NULL);
	} else {
		(void)kl_tr_format(words, sizeof(words),
				   kl_tr("Restart and choose the disk in the firmware's boot menu; the firmware's settings can make it the first to start."),
				   app->os_name, (const char *)NULL);
	}

	/* The card that says how to start it. */
	y = screen_card(app, x, y, width, kl_tr("Start the installed system"), words, theme->accent);

	/* The user. */
	(void)kl_tr_format(words, sizeof(words), kl_tr("Log in as {1} the way you chose."), app->installed_user, (const char *)NULL);
	y = screen_lines(app, x, y + SCREEN_GAP, width, words, SCREEN_TEXT, 0, theme->text, 2);

	/* The drive this system was started from. */
	y = screen_card(app, x, y + SCREEN_GAP, width, kl_tr("Remove the drive this system started from"),
			kl_tr("Once the installed system starts, remove the USB drive or disk this system was started from. Until it is removed the firmware may start from it again."),
			theme->accent);

	/* A restart that failed. */
	if (app->power_message[0] != '\0')
		y = screen_lines(app, x, y + 8, width, app->power_message, SCREEN_TEXT, 0, theme->bad, 2);

	/* What Close does. */
	y = screen_lines(app, x, y + 8, width, kl_tr("Close goes back to the desktop of the system started now."), SCREEN_TEXT_SMALL, 0, theme->text_faint, 2);

	/* Reports the edge below. */
	return y;
}

/* Gives the title and the summary of the screen shown. */
static void
screen_titles(
	const struct inst_app *app,
	const char **title,
	const char **summary,
	char *named,
	size_t size)
{
	/* By the screen. */
	*summary = NULL;
	switch (app->screen) {
	case INST_S1:
		*title = kl_tr("Welcome");
		(void)kl_tr_format(named, size, kl_tr("Install {1} on this computer"), app->os_name, (const char *)NULL);
		*summary = named;
		break;
	case INST_S1A:
		*title = kl_tr("Release");
		(void)kl_tr_format(named, size, kl_tr("The release of {1} to install"), app->os_name, (const char *)NULL);
		*summary = named;
		break;
	case INST_S2:
		*title = kl_tr("Choose a disk");
		(void)kl_tr_format(named, size, kl_tr("The disk {1} is installed on"), app->os_name, (const char *)NULL);
		*summary = named;
		break;
	case INST_S3:
		*title = kl_tr("How to use the disk");
		*summary = kl_tr("The whole disk, or a free space on it");
		break;
	case INST_S4:
		*title = kl_tr("Free space");
		*summary = kl_tr("Where the system goes, and how much it may use");
		break;
	case INST_S7:
		*title = kl_tr("What to install");
		*summary = kl_tr("The base system, the desktop, the firmware and packages");
		break;
	case INST_S7A:
		*title = kl_tr("User");
		*summary = kl_tr("The user and the computer's name");
		break;
	case INST_S7B:
		*title = kl_tr("Choose a PIN");
		*summary = kl_tr("Four to six digits to sign in with.");
		if (app->secure) {
			*title = kl_tr("Choose a Secure PIN");
			*summary = kl_tr("Four to six digits to sign in with. This computer's security chip protects them.");
		}
		break;
	case INST_S7C:
		*title = kl_tr("Password");
		*summary = kl_tr("For SSH, the text screen, and when the PIN cannot be used.");
		if (app->secure)
			*summary = kl_tr("With the Secure PIN, a password is not required.");
		break;
	case INST_S7D:
		*title = kl_tr("Your recovery code");
		*summary = kl_tr("Write this code down. It is the only way in when the security chip stops working, and it is not shown again.");
		break;
	case INST_S8:
		*title = kl_tr("Confirm");
		*summary = kl_tr("Nothing is written before Install");
		break;
	case INST_S9:
		*title = kl_tr("Installing");
		(void)kl_tr_format(named, size, kl_tr("{1} is being written to the disk"), app->os_name, (const char *)NULL);
		*summary = named;
		break;
	case INST_S10:
		if (app->canceled)
			*title = kl_tr("The installation was cancelled");
		else
			*title = kl_tr("The installation failed");
		*summary = kl_tr("The installed system does not start");
		if (app->fail_step[0] == '\0' || app->disk_unchanged)
			*summary = kl_tr("Nothing was installed");

		break;
	default:
		*title = kl_tr("Done");
		*summary = kl_tr("The installation has finished");
		break;
	}
}

/* Gives the disk chosen, as the last probe told it, or NULL. */
static const struct inst_disk *
screen_disk(
	const struct inst_app *app)
{
	/* None chosen. */
	if (app->disk == 0U)
		return NULL;

	/* The disk, unless it went. */
	return inst_disk_find(&app->probe, app->disk);
}

/* Writes a disk's line: its name, its kind, its size, removable. */
static void
screen_disk_line(
	const struct inst_app *app,
	const struct inst_disk *disk,
	char *text,
	size_t size)
{
	const char *kind;
	const char *sectors;
	char bytes[32];
	uint64_t disk_bytes;
	int same;

	/* The application is not needed to write the line. */
	(void)app;

	/* The kind as people know it (AHCI's disks are IDE's kind). */
	kind = kl_tr("SATA/IDE");
	same = strcmp(disk->kind, "nvme");
	if (same == 0) {
		kind = "NVMe";
	} else {
		same = strcmp(disk->kind, "removable");
		if (same == 0)
			kind = kl_tr("USB or removable");
	}

	/* Its size, and the sector size when it is the large one. */
	disk_bytes = inst_disk_bytes(disk);
	inst_bytes_text(disk_bytes, bytes, sizeof(bytes));
	sectors = "";
	if (disk->sector_bytes == 4096U)
		sectors = kl_tr("(4096-byte sectors)");
	(void)snprintf(text, size, "%s  %s  %s  %s", disk->name, kind, bytes, sectors);
}

/* Gives the words of an installation's step by its name, or the name. */
static const char *
screen_step_words(
	const char *name)
{
	unsigned i;
	int same;

	/* Each step. */
	for (i = 0; i < sizeof(screen_steps) / sizeof(screen_steps[0]); i++) {
		same = strcmp(name, screen_steps[i][0]);
		if (same == 0)
			return screen_steps[i][1];
	}

	/* A step without words. */
	return name;
}

/* Gives what the helper's word for a state of the disk means, in the language shown; a word not known as it is. */
static const char *
screen_state_words(
	const char *state)
{
	static const struct {
		const char *state;
		const char *words;
	} states[] = {
		{ "table written", "The partition table was written." },
		{ "table written, reload-failed", "The partition table was written; the running system uses it after a restart." },
		{ "formatted", "The partitions were formatted." },
		{ "root-still-mounted", "The new system's partition is still mounted; a restart frees it." },
		{ "esp-still-mounted", "The EFI system partition is still mounted; a restart frees it." }
	};
	size_t index;
	int same;

	/* The word among those the helper says. */
	for (index = 0; index < sizeof(states) / sizeof(states[0]); index++) {
		same = strcmp(state, states[index].state);
		if (same == 0)
			return kl_tr(states[index].words);
	}

	/* Another word. */
	return state;
}
