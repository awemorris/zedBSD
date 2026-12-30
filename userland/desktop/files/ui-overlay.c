/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What files draws over its window: the question asked before
 * an action that cannot be undone (delete for good, empty the
 * trash) or before a removable medium is mounted, and the list of running operations opened from the titlebar's
 * progress ring.
 */

#include "files.h"

#include <stdio.h>
#include <string.h>

/* The question's card. */
#define OVERLAY_DIALOG_WIDTH	400
#define OVERLAY_DIALOG_HEIGHT	164
#define OVERLAY_BUTTON_WIDTH	104
#define OVERLAY_BUTTON_HEIGHT	32

/* The question about a taken name's card, wider for a folder's four answers, and the "apply to all" box. */
#define OVERLAY_COLLISION_WIDTH		460
#define OVERLAY_MERGE_WIDTH		520
#define OVERLAY_COLLISION_HEIGHT	200
#define OVERLAY_CHECK_SIZE		16

/* A task that copies at least this many bytes counts bytes rather than items. */
#define OVERLAY_BYTES_SHOWN	(16ULL * 1000ULL * 1000ULL)

/* The tasks' list: its width and the height of a task's row. */
#define OVERLAY_TASKS_WIDTH	320
#define OVERLAY_TASK_ROW	58

static void overlay_button(struct fm_app *app, struct kl_canvas *canvas, int x, int y, const char *label, int index, int primary);
static void overlay_button_wide(struct fm_app *app, struct kl_canvas *canvas, int x, int y, int width, const char *label, int index, int primary);
static void overlay_card(struct fm_app *app, struct kl_canvas *canvas, int x, int y, int width, int height);
static void overlay_collision(struct fm_app *app, struct kl_canvas *canvas);
static void overlay_mount(struct fm_app *app, struct kl_canvas *canvas);
static void overlay_check(struct fm_app *app, struct kl_canvas *canvas, int x, int y, const char *label, int checked);
static void overlay_task_text(const struct fm_task *task, char *text, size_t size);
static void overlay_extract_row(struct fm_app *app, struct kl_canvas *canvas, int left, int row);

/*
 * Draws what is over the window now: the question, when one is asked.
 */
void
fm_overlay_draw(
	struct fm_app *app,
	struct kl_canvas *canvas)
{
	struct kl_rect whole;
	char title[128];
	char detail[256];
	char items[32];
	const char *action;
	const char *name;
	int x;
	int y;

	/* No question, nothing over the window. */
	if (app->dialog == FM_DIALOG_NONE)
		return;

	/* The window dimmed; a click on it goes nowhere. */
	whole.x = 0;
	whole.y = 0;
	whole.width = app->width;
	whole.height = app->height;
	kl_canvas_fill(canvas, &whole, KL_RGBA(0x1b2233, 60));
	fm_ui_hit(app, &whole, FM_HIT_OVERLAY, 0);

	/* A taken name has a question of its own. */
	if (app->dialog == FM_DIALOG_COLLISION) {
		overlay_collision(app, canvas);
		return;
	}

	/* So has a medium to be mounted. */
	if (app->dialog == FM_DIALOG_MOUNT) {
		overlay_mount(app, canvas);
		return;
	}

	/* The question's words: what is deleted, and that it cannot be undone (or that the files stay, for Recents). */
	fm_dir_items_text((long)app->dialog_count, items, sizeof(items));
	if (app->dialog == FM_DIALOG_CLEAR_RECENTS) {
		snprintf(title, sizeof(title), "%s", kl_tr("Clear Recents?"));
		(void)kl_tr_format(detail, sizeof(detail), kl_tr("The {1} leave the recent list; the files stay."), items, (const char *)NULL);
	} else if (app->dialog == FM_DIALOG_EMPTY_TRASH) {
		snprintf(title, sizeof(title), "%s", kl_tr("Empty the Trash?"));
		(void)kl_tr_format(detail, sizeof(detail), kl_tr("The {1} in the Trash will be deleted for good."), items, (const char *)NULL);
	} else if (app->dialog_count == 1U) {
		name = strrchr(app->dialog_paths[0], '/');
		if (name == NULL)
			name = app->dialog_paths[0];
		else
			name++;
		(void)kl_tr_format(title, sizeof(title), kl_tr("Delete \"{1}\" for good?"), name, (const char *)NULL);
		snprintf(detail, sizeof(detail), "%s", kl_tr("It will not go to the Trash and can't be brought back."));
	} else {
		(void)kl_tr_format(title, sizeof(title), kl_tr("Delete {1} for good?"), items, (const char *)NULL);
		snprintf(detail, sizeof(detail), "%s", kl_tr("They will not go to the Trash and can't be brought back."));
	}

	/* The card in the middle of the window: libkeiland's white panel. */
	x = (app->width - OVERLAY_DIALOG_WIDTH) / 2;
	y = (app->height - OVERLAY_DIALOG_HEIGHT) / 2;
	overlay_card(app, canvas, x, y, OVERLAY_DIALOG_WIDTH, OVERLAY_DIALOG_HEIGHT);

	/* The title and the detail. */
	(void)kl_text_draw_fit(app->text, canvas, x + 24, y + 40, title, 16U, 1, OVERLAY_DIALOG_WIDTH - 48, FM_COLOR_TEXT);
	(void)kl_text_draw_fit(app->text, canvas, x + 24, y + 70, detail, 13U, 0, OVERLAY_DIALOG_WIDTH - 48, FM_COLOR_TEXT_SECONDARY);

	/* Cancel, and the action in red. */
	action = kl_tr("Delete");
	if (app->dialog == FM_DIALOG_EMPTY_TRASH)
		action = kl_tr("Empty");
	if (app->dialog == FM_DIALOG_CLEAR_RECENTS)
		action = kl_tr("Clear");
	overlay_button(app, canvas, x + OVERLAY_DIALOG_WIDTH - 24 - 2 * OVERLAY_BUTTON_WIDTH - 10, y + OVERLAY_DIALOG_HEIGHT - 24 - OVERLAY_BUTTON_HEIGHT, "Cancel", FM_BUTTON_CANCEL, 0);
	overlay_button(app, canvas, x + OVERLAY_DIALOG_WIDTH - 24 - OVERLAY_BUTTON_WIDTH, y + OVERLAY_DIALOG_HEIGHT - 24 - OVERLAY_BUTTON_HEIGHT, action, FM_BUTTON_CONFIRM, 1);
}

/*
 * Draws the list of running operations (opened by the titlebar's progress
 * ring) with its top right corner at (x, y): each with what it does, how
 * far it is, a bar and a cancel button.
 */
void
fm_tasks_draw(
	struct fm_app *app,
	struct kl_canvas *canvas,
	int x,
	int y)
{
	const struct fm_task *task;
	struct kl_rect cancel;
	char text[160];
	float fraction;
	int extracting;
	int height;
	int left;
	int row;
	int index;

	/* The card, as tall as the tasks and the archive being extracted. */
	height = 16 + app->task_count * OVERLAY_TASK_ROW;
	extracting = fm_extract_text(app, text, sizeof(text));
	if (extracting != 0)
		height += OVERLAY_TASK_ROW;
	left = x - OVERLAY_TASKS_WIDTH;
	overlay_card(app, canvas, left, y, OVERLAY_TASKS_WIDTH, height);

	/* Each task: its words, its bar and its cancel button. */
	for (index = 0; index < app->task_count; index++) {
		task = app->tasks[index];
		row = y + 8 + index * OVERLAY_TASK_ROW;
		overlay_task_text(task, text, sizeof(text));
		(void)kl_text_draw_fit(app->text, canvas, left + 16, row + 22, text, 13U, 0, OVERLAY_TASKS_WIDTH - 64, FM_COLOR_TEXT);

		/* The bar: the bytes and the items done over all of them. */
		fraction = 0.0f;
		if (task->bytes_total + task->files_total != 0U)
			fraction = (float)(task->bytes_done + task->files_done * 4096U) / (float)(task->bytes_total + task->files_total * 4096U);
		if (fraction > 1.0f)
			fraction = 1.0f;
		kl_canvas_round(canvas, (float)left + 16.0f, (float)row + 34.0f, OVERLAY_TASKS_WIDTH - 64.0f, 6.0f, 3.0f, FM_COLOR_RAIL);
		kl_canvas_round(canvas, (float)left + 16.0f, (float)row + 34.0f, (OVERLAY_TASKS_WIDTH - 64.0f) * fraction, 6.0f, 3.0f, FM_COLOR_ACCENT);

		/* The cancel button at the row's right. */
		cancel.x = left + OVERLAY_TASKS_WIDTH - 40;
		cancel.y = row + 12;
		cancel.width = 26;
		cancel.height = 26;
		fm_icon_button(app, canvas, FM_WIDGET_ICON, FM_BUTTON_TASK_CANCEL + index, &cancel, KL_ICON_CLOSE, 16, KL_BUTTON_ROUND | KL_BUTTON_QUIET);
		fm_ui_hit(app, &cancel, FM_HIT_BUTTON, FM_BUTTON_TASK_CANCEL + index);
	}

	/* The archive being extracted, last. */
	if (extracting != 0)
		overlay_extract_row(app, canvas, left, y + 8 + app->task_count * OVERLAY_TASK_ROW);
}

/*
 * Draws the row of the archive being extracted: what it is, how many items
 * the program has named (there is no total to draw a bar of) and a cancel
 * button.
 */
static void
overlay_extract_row(
	struct fm_app *app,
	struct kl_canvas *canvas,
	int left,
	int row)
{
	struct kl_rect cancel;
	char number[32];
	char count[64];
	char text[160];
	size_t length;
	int width;

	/* What is being extracted. */
	(void)fm_extract_text(app, text, sizeof(text));
	(void)kl_text_draw_fit(app->text, canvas, left + 16, row + 22, text, 13U, 0, OVERLAY_TASKS_WIDTH - 64, FM_COLOR_TEXT);

	/* The items so far, at the right of the line below. */
	snprintf(number, sizeof(number), "%lu", app->extract.lines);
	(void)kl_tr_format(count, sizeof(count), kl_trn("{1} item", "{1} items", app->extract.lines), number, (const char *)NULL);
	length = strlen(count);
	width = kl_text_width(app->text, count, length, 12U, 0);
	(void)kl_text_draw(app->text, canvas, left + OVERLAY_TASKS_WIDTH - 16 - width, row + 44, count, length, 12U, 0, FM_COLOR_TEXT_SECONDARY);

	/* The cancel button at the row's right. */
	cancel.x = left + OVERLAY_TASKS_WIDTH - 40;
	cancel.y = row + 12;
	cancel.width = 26;
	cancel.height = 26;
	fm_icon_button(app, canvas, FM_WIDGET_ICON, FM_BUTTON_EXTRACT_CANCEL, &cancel, KL_ICON_CLOSE, 16, KL_BUTTON_ROUND | KL_BUTTON_QUIET);
	fm_ui_hit(app, &cancel, FM_HIT_BUTTON, FM_BUTTON_EXTRACT_CANCEL);
}

/*
 * Writes what a running task is doing: "Copying 120 of 450 items".
 */
void
fm_task_text(
	const struct fm_task *task,
	char *text,
	size_t size)
{
	/* The task's words. */
	overlay_task_text(task, text, size);
}

/* Draws a button of the question: a light one, or the primary one in red. */
static void
overlay_button(
	struct fm_app *app,
	struct kl_canvas *canvas,
	int x,
	int y,
	const char *label,
	int index,
	int primary)
{
	/* The standard dialog button width, and the label in the display language. */
	overlay_button_wide(app, canvas, x, y, OVERLAY_BUTTON_WIDTH, kl_tr(label), index, primary);
}

/* Draws a button of the question with an explicit width. */
static void
overlay_button_wide(
	struct fm_app *app,
	struct kl_canvas *canvas,
	int x,
	int y,
	int width,
	const char *label,
	int index,
	int primary)
{
	struct kl_rect rect;
	unsigned flags;

	/* libkeiland's button (1: danger, the action that loses something; 2: primary, the default). */
	rect.x = x;
	rect.y = y;
	rect.width = width;
	rect.height = OVERLAY_BUTTON_HEIGHT;
	flags = 0U;
	if (primary == 1)
		flags = KL_BUTTON_DANGER;
	else if (primary == 2)
		flags = KL_BUTTON_PRIMARY;
	fm_button(app, canvas, &rect, label, index, flags);
}

/*
 * Draws the question about a taken name: which name, where, and
 * the answers Skip, Keep Both (the default, Enter) and Replace (red), with
 * "apply to all" when more names of the operation are taken.  When a
 * folder meets a folder, Merge is offered too and is the default.
 */
static void
overlay_collision(
	struct fm_app *app,
	struct kl_canvas *canvas)
{
	const struct fm_task *task;
	const char *name;
	const char *folder;
	const char *replace_label;
	char title[FM_PATH_MAX + 32];
	char where[FM_PATH_MAX + 64];
	char question[192];
	char all[128];
	char number[24];
	size_t left;
	int merge;
	int doubled;
	int width;
	int replace_width;
	int x;
	int y;
	int buttons_y;
	int right;

	/* The name asked about. */
	task = app->collision_task;
	if (task == NULL)
		return;
	name = strrchr(task->sources[app->collision_index], '/');
	if (name == NULL)
		name = task->sources[app->collision_index];
	else
		name++;

	/* The folder it goes into (a merged folder's, for its contents), by its own name. */
	folder = strrchr(fm_task_folder(task, app->collision_index), '/');
	if (folder == NULL || folder[1] == '\0')
		folder = fm_task_folder(task, app->collision_index);
	else
		folder++;

	/* The words: permanent delete confirmation, or normal collision question. */
	merge = fm_task_can_merge(task, app->collision_index);
	doubled = fm_task_doubled(task, app->collision_index);
	if (app->collision_forever != 0) {
		(void)kl_tr_format(title, sizeof(title), kl_tr("\"{1}\" can't be moved to the Trash"), name, (const char *)NULL);
		snprintf(where, sizeof(where), "%s", kl_tr("The disk it is on has no Trash. Replacing it deletes it now."));
		snprintf(question, sizeof(question), "%s", kl_tr("This can't be undone."));
	} else if (doubled != 0) {
		(void)kl_tr_format(title, sizeof(title), kl_tr("Two items named \"{1}\""), name, (const char *)NULL);
		(void)kl_tr_format(where, sizeof(where), kl_tr("Another item goes into \"{1}\" under this name."), folder, (const char *)NULL);
		snprintf(question, sizeof(question), "%s", kl_tr("Keep both, or skip this one?"));
	} else if (merge != 0) {
		(void)kl_tr_format(title, sizeof(title), kl_tr("A folder named \"{1}\" already exists"), name, (const char *)NULL);
		(void)kl_tr_format(where, sizeof(where), kl_tr("There is already a folder with this name in \"{1}\"."), folder, (const char *)NULL);
		snprintf(question, sizeof(question), "%s", kl_tr("Merge the folders, or replace it with the new one?"));
	} else {
		(void)kl_tr_format(title, sizeof(title), kl_tr("\"{1}\" already exists"), name, (const char *)NULL);
		(void)kl_tr_format(where, sizeof(where), kl_tr("An item with this name is already in \"{1}\"."), folder, (const char *)NULL);
		snprintf(question, sizeof(question), "%s", kl_tr("Replace it with the new one, or keep both?"));
	}

	/* The card in the middle of the window, wider for four answers or permanent delete wording. */
	width = OVERLAY_COLLISION_WIDTH;
	if (merge != 0 || app->collision_forever != 0)
		width = OVERLAY_MERGE_WIDTH;
	x = (app->width - width) / 2;
	y = (app->height - OVERLAY_COLLISION_HEIGHT) / 2;
	overlay_card(app, canvas, x, y, width, OVERLAY_COLLISION_HEIGHT);

	/* The title and the two lines under it. */
	(void)kl_text_draw_fit(app->text, canvas, x + 24, y + 40, title, 16U, 1, width - 48, FM_COLOR_TEXT);
	(void)kl_text_draw_fit(app->text, canvas, x + 24, y + 68, where, 13U, 0, width - 48, FM_COLOR_TEXT_SECONDARY);
	(void)kl_text_draw_fit(app->text, canvas, x + 24, y + 88, question, 13U, 0, width - 48, FM_COLOR_TEXT_SECONDARY);

	/* "Apply to all" when more names than this one are taken. */
	left = fm_action_collision_left(app);
	if (left > 1U) {
		snprintf(number, sizeof(number), "%lu", (unsigned long)left);
		(void)kl_tr_format(all, sizeof(all), kl_tr("Apply to all {1} conflicts"), number, (const char *)NULL);
		overlay_check(app, canvas, x + 24, y + 110, all, app->collision_all);
	}

	/*
	 * From the right: on the permanent-delete confirmation screen Delete and
	 * Replace (red), Keep Both (the default) and Skip; otherwise for two
	 * folders Merge (the default), Replace (red), Keep Both and Skip; for
	 * two items of the operation Keep Both (the default) and Skip;
	 * otherwise Replace, Keep Both (the default) and Skip.
	 */
	buttons_y = y + OVERLAY_COLLISION_HEIGHT - 24 - OVERLAY_BUTTON_HEIGHT;
	right = x + width - 24;
	if (app->collision_forever != 0) {
		replace_label = kl_tr("Delete and Replace");
		replace_width = fm_button_width(app, replace_label);
		if (replace_width < OVERLAY_BUTTON_WIDTH)
			replace_width = OVERLAY_BUTTON_WIDTH;
		overlay_button_wide(app, canvas, right - replace_width, buttons_y, replace_width, replace_label, FM_BUTTON_REPLACE, 1);
		right -= replace_width + 10;
		overlay_button(app, canvas, right - OVERLAY_BUTTON_WIDTH, buttons_y, "Keep Both", FM_BUTTON_KEEP_BOTH, 2);
		right -= OVERLAY_BUTTON_WIDTH + 10;
		overlay_button(app, canvas, right - OVERLAY_BUTTON_WIDTH, buttons_y, "Skip", FM_BUTTON_SKIP, 0);
		return;
	}

	if (merge != 0) {
		overlay_button(app, canvas, right - OVERLAY_BUTTON_WIDTH, buttons_y, "Merge", FM_BUTTON_MERGE, 2);
		right -= OVERLAY_BUTTON_WIDTH + 10;
		overlay_button(app, canvas, right - OVERLAY_BUTTON_WIDTH, buttons_y, "Replace", FM_BUTTON_REPLACE, 1);
		right -= OVERLAY_BUTTON_WIDTH + 10;
		overlay_button(app, canvas, right - OVERLAY_BUTTON_WIDTH, buttons_y, "Keep Both", FM_BUTTON_KEEP_BOTH, 0);
	} else {
		if (doubled == 0) {
			overlay_button(app, canvas, right - OVERLAY_BUTTON_WIDTH, buttons_y, "Replace", FM_BUTTON_REPLACE, 1);
			right -= OVERLAY_BUTTON_WIDTH + 10;
		}

		/* Keep Both, the default. */
		overlay_button(app, canvas, right - OVERLAY_BUTTON_WIDTH, buttons_y, "Keep Both", FM_BUTTON_KEEP_BOTH, 2);
	}

	/* Skip, leftmost of the answers. */
	right -= OVERLAY_BUTTON_WIDTH + 10;
	overlay_button(app, canvas, right - OVERLAY_BUTTON_WIDTH, buttons_y, "Skip", FM_BUTTON_SKIP, 0);
}

/* Draws a check box with its label at (x, y), clickable as FM_BUTTON_APPLY_ALL. */
static void
overlay_check(
	struct fm_app *app,
	struct kl_canvas *canvas,
	int x,
	int y,
	const char *label,
	int checked)
{
	struct kl_rect rect;
	kl_color edge;
	int width;

	/* The outline, darker under the pointer. */
	edge = KL_RGB(0xb8c2d2);
	if (app->hover_kind == FM_HIT_BUTTON && app->hover_index == FM_BUTTON_APPLY_ALL)
		edge = KL_RGB(0x8a97ab);

	/* The box: blue and ticked when on, an outline when off. */
	if (checked != 0) {
		kl_canvas_round(canvas, (float)x, (float)y, OVERLAY_CHECK_SIZE, OVERLAY_CHECK_SIZE, 4.0f, FM_COLOR_ACCENT);
		kl_canvas_line(canvas, (float)x + 4.0f, (float)y + 8.5f, (float)x + 7.0f, (float)y + 11.5f, 2.0f, FM_COLOR_ACCENT_INK);
		kl_canvas_line(canvas, (float)x + 7.0f, (float)y + 11.5f, (float)x + 12.5f, (float)y + 5.0f, 2.0f, FM_COLOR_ACCENT_INK);
	} else {
		kl_canvas_round(canvas, (float)x, (float)y, OVERLAY_CHECK_SIZE, OVERLAY_CHECK_SIZE, 4.0f, FM_COLOR_PANEL);
		kl_canvas_round_border(canvas, (float)x, (float)y, OVERLAY_CHECK_SIZE, OVERLAY_CHECK_SIZE, 4.0f, 1.5f, edge);
	}

	/* The label beside it. */
	(void)kl_text_draw(app->text, canvas, x + OVERLAY_CHECK_SIZE + 8, kl_text_center(13U, y, OVERLAY_CHECK_SIZE), label, strlen(label), 13U, 0, FM_COLOR_TEXT);

	/* The box and the label can be clicked. */
	width = kl_text_width(app->text, label, strlen(label), 13U, 0);
	rect.x = x;
	rect.y = y - 4;
	rect.width = OVERLAY_CHECK_SIZE + 8 + width;
	rect.height = OVERLAY_CHECK_SIZE + 8;
	fm_ui_hit(app, &rect, FM_HIT_BUTTON, FM_BUTTON_APPLY_ALL);
}

/* Writes a task's words: its verb, and how many of its items are done. */
static void
overlay_task_text(
	const struct fm_task *task,
	char *text,
	size_t size)
{
	const char *verb;
	char done[32];
	char total[32];

	/* While fetching away cloud files, say so instead of copying bytes. */
	if (task->cloud_fetching != 0 || (task->kind == FM_TASK_TRASH && task->has_away != 0 && task->state == FM_TASK_PLANNING)) {
		snprintf(text, size, "%s", kl_tr("Fetching from the cloud..."));
		return;
	}

	/* The verb of each kind, as the status says it. */
	switch (task->kind) {
	case FM_TASK_COPY:
		verb = "Copying";
		break;
	case FM_TASK_MOVE:
		verb = "Moving";
		break;
	case FM_TASK_TRASH:
		verb = "Moving to the Trash";
		break;
	case FM_TASK_RESTORE:
		verb = "Putting back";
		break;
	case FM_TASK_DELETE:
		verb = "Deleting";
		break;
	case FM_TASK_DUPLICATE:
		verb = "Duplicating";
		break;
	default:
		verb = "Linking";
		break;
	}

	/* While planning, only the verb; then how many items are done of how many. */
	if (task->state == FM_TASK_PLANNING) {
		snprintf(text, size, "%s...", kl_tr(verb));
		return;
	}

	/* A large copy counts its bytes. */
	if (task->bytes_total >= OVERLAY_BYTES_SHOWN) {
		fm_dir_size_text(task->bytes_done, done, sizeof(done));
		fm_dir_size_text(task->bytes_total, total, sizeof(total));
		(void)kl_tr_format(text, size, kl_tr("{1} {2} of {3}"), kl_tr(verb), done, total, (const char *)NULL);
		return;
	}

	/* Otherwise its items. */
	fm_dir_items_text((long)task->files_total, total, sizeof(total));
	snprintf(done, sizeof(done), "%llu", (unsigned long long)task->files_done);
	(void)kl_tr_format(text, size, kl_tr("{1} {2} of {3}"), kl_tr(verb), done, total, (const char *)NULL);
}

/*
 * Draws the question whether to mount a removable medium: its name, size
 * and file system, that its programs cannot be run, Cancel and Mount.
 */
static void
overlay_mount(
	struct fm_app *app,
	struct kl_canvas *canvas)
{
	const struct fm_device *device;
	char title[128];
	char detail[192];
	char size[32];
	const char *system;
	int same;
	int x;
	int y;

	/* The medium asked about (the question stays empty if it went; Cancel or Esc closes it). */
	device = fm_devices_find(app, app->device_confirm);
	title[0] = '\0';
	detail[0] = '\0';
	if (device != NULL) {
		(void)kl_tr_format(title, sizeof(title), kl_tr("Mount \"{1}\"?"), device->name, (const char *)NULL);

		/* Its size and file system, as far as the desktop told them. */
		size[0] = '\0';
		if (device->bytes != 0U)
			fm_dir_size_text(device->bytes, size, sizeof(size));
		system = "";
		same = strcmp(device->fs, "fat");
		if (same == 0)
			system = "FAT";
		same = strcmp(device->fs, "ufs");
		if (same == 0)
			system = "UFS";
		if (size[0] != '\0' && system[0] != '\0') {
			snprintf(detail, sizeof(detail), "%s, %s. %s", size, system, kl_tr("Programs on it can't be run."));
		} else if (size[0] != '\0') {
			snprintf(detail, sizeof(detail), "%s. %s", size, kl_tr("Programs on it can't be run."));
		} else {
			snprintf(detail, sizeof(detail), "%s", kl_tr("Programs on it can't be run."));
		}
	}

	/* The card in the middle of the window. */
	x = (app->width - OVERLAY_DIALOG_WIDTH) / 2;
	y = (app->height - OVERLAY_DIALOG_HEIGHT) / 2;
	overlay_card(app, canvas, x, y, OVERLAY_DIALOG_WIDTH, OVERLAY_DIALOG_HEIGHT);

	/* The title and the detail. */
	(void)kl_text_draw_fit(app->text, canvas, x + 24, y + 40, title, 16U, 1, OVERLAY_DIALOG_WIDTH - 48, FM_COLOR_TEXT);
	(void)kl_text_draw_fit(app->text, canvas, x + 24, y + 70, detail, 13U, 0, OVERLAY_DIALOG_WIDTH - 48, FM_COLOR_TEXT_SECONDARY);

	/* Cancel, and Mount in blue, the default (not red: mounting loses nothing). */
	overlay_button(app, canvas, x + OVERLAY_DIALOG_WIDTH - 24 - 2 * OVERLAY_BUTTON_WIDTH - 10, y + OVERLAY_DIALOG_HEIGHT - 24 - OVERLAY_BUTTON_HEIGHT, "Cancel", FM_BUTTON_CANCEL, 0);
	overlay_button(app, canvas, x + OVERLAY_DIALOG_WIDTH - 24 - OVERLAY_BUTTON_WIDTH, y + OVERLAY_DIALOG_HEIGHT - 24 - OVERLAY_BUTTON_HEIGHT, "Mount", FM_BUTTON_CONFIRM, 2);
}

/* Draws a question's or the operations' card: libkeiland's white panel with its shadow and edge. */
static void
overlay_card(
	struct fm_app *app,
	struct kl_canvas *canvas,
	int x,
	int y,
	int width,
	int height)
{
	struct kl_style style;
	struct kl_rect rect;

	/* Opaque over the dimmed window (never the glass's veil). */
	fm_style(app, canvas, &style);
	style.glass = 0;
	rect.x = x;
	rect.y = y;
	rect.width = width;
	rect.height = height;
	kl_panel(&style, &rect, 0);
}
