/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar's editor (editor.h): the card of an event or a memo, its fields
 * and its pages for the calendar, the repeat and the alert, and keeping or
 * removing it through the store.  A repeating event is kept or deleted for
 * one turn, for that turn and the later ones, or for all, as the user
 * answers; changed or deleted turns a new repeat would lose are told first.
 *
 * An account's event is opened as the feed reads it, and what the user does
 * with it (or a new event in an account's calendar) is not written here: it
 * is made into a wish (wish.h) the window hands to the feed, and the editor
 * stays open until the answer comes.  Fields the service does not allow to
 * be changed are only shown.
 *
 * The times are shown in the system's zone and written back on the clock of
 * the event's own zone.  A repeat the editor cannot show, and alerts it
 * cannot show, are left as they are unless others are chosen; only what was
 * changed is written.
 */

#include "calendar.h"
#include "labels.h"
#include "editor.h"
#include "event-text.h"
#include "model.h"
#include "undo.h"
#include "wish.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The buttons' height at the bottom, a row's height and the widths of the date and time fields. */
#define CAL_EDIT_BUTTONS	32
#define CAL_EDIT_ROW		34
#define CAL_EDIT_LABEL		44
#define CAL_DATE_WIDTH		122
#define CAL_TIME_WIDTH		66

/* The least height of the details, which take what room is left. */
#define CAL_EDIT_DETAILS	72

/* The years a date written in the editor may be in. */
#define CAL_EDIT_YEAR_FIRST	1900
#define CAL_EDIT_YEAR_LAST	2999

/* What may be done with a local or a new event: all the editor does. */
#define CAL_MAY_ALL		(CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM)

/* The room of the web page's row and its line under the details. */
#define CAL_EDIT_WEB_ROOM	(CAL_EDIT_ROW + 36)

/* The room of one line of details only shown. */
#define CAL_PARAGRAPH_LINE	1024U

/* The largest interval and number of times a repeat may take here. */
#define CAL_EDIT_INTERVAL_MOST	99
#define CAL_EDIT_TIMES_MOST	999

/* The titles of a new event, by calendar. */
static const char *const editor_titles[CAL_LISTS] = { "New Work Event", "New Personal Event", "New Family Event", "New Study Event" };

/* The alerts offered for a timed event and for one of the whole day, in minutes before the start. */
static const int editor_alarms_timed[] = { CAL_ALARM_NONE, 0, 5, 10, 30, 60, 1440 };
static const int editor_alarms_day[] = { CAL_ALARM_NONE, -540, 900, 9540 };

/* The weekdays, Sunday first, as written in a rule. */
static const char *const editor_weekday_codes[7] = { "SU", "MO", "TU", "WE", "TH", "FR", "SA" };

/* What an interval counts. */
static const char *const editor_units[6] = { "", "days", "weeks", "months", "months", "years" };
static const char *const editor_freqs[6] = { "", "DAILY", "WEEKLY", "MONTHLY", "MONTHLY", "YEARLY" };

static void editor_reset(struct cal_view *view);
static int editor_turn_values(const struct ce_group *group, const char *name, struct ce_event **values);
static void editor_load(struct cal_view *view, const struct ce_group *group);
static void editor_marks(struct cal_view *view, const struct ce_group *group, const struct ce_event *values);
static int editor_is_new(const struct cal_view *view);
static void editor_opened_notices(struct cal_view *view, unsigned marks, uint64_t now_us);
static void editor_send(struct cal_view *view, const struct ce_event *values, unsigned fields, const char *rule, unsigned reach, const struct cal_date *date, uint64_t now_us);
static struct cal_wish *editor_wish_of(const struct cal_view *view, unsigned kind, unsigned reach);
static void editor_wait(struct cal_view *view, struct cal_wish *wish, const struct cal_date *date);
static void editor_system_zone(struct ce_event *event);
static void editor_words_only(const struct kl_style *style, const struct kl_rect *rect, const char *text);
static void editor_paragraph(const struct kl_style *style, const struct kl_rect *rect, const char *text);
static int editor_account_choices(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y, int top, uint64_t now_us);
static void editor_form_read(struct cal_view *view, const struct ce_group *group);
static void editor_when(struct ce_when *when, const struct ce_when *old, int all_day, const struct cal_date *date, int minute);
static void editor_zone_date(const struct cal_view *view, const struct cal_date *date, int minute, struct cal_date *zoned);
static void editor_anchor(const struct cal_view *view, struct cal_date *date);
static long long editor_minutes(const struct cal_date *date, int minute);
static void editor_from_minutes(long long minutes, struct cal_date *date, int *minute);
static void editor_follow_start(struct cal_view *view, struct kl_ui *ui);
static void editor_shift_end(struct cal_view *view);
static void editor_page(struct cal_view *view, struct kl_ui *ui, int page);
static void editor_answer_send(struct cal_view *view, unsigned answer, unsigned reach, uint64_t now_us);
static void editor_memo(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static int editor_main(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int top, int bottom, uint64_t now_us);
static int editor_when_rows(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y, int top, uint64_t now_us);
static int editor_zone_line(const struct cal_view *view, const struct kl_style *style, int x, int y, int width);
static int editor_calendar_page(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int top, uint64_t now_us);
static int editor_alert_page(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int top, uint64_t now_us);
static int editor_repeat_page(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int top, uint64_t now_us);
static int editor_weekdays(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y);
static void editor_weekday_toggle(struct cal_view *view, int weekday);
static unsigned editor_days_shown(const struct cal_view *view);
static int editor_ends(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y, int top, uint64_t now_us);
static void editor_kind_choose(struct cal_view *view, int kind);
static void editor_form_fill(struct cal_view *view);
static int editor_header(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int top, const char *name);
static int editor_row(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *rect, const char *label, const char *value);
static int editor_option(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *rect, const char *label, int chosen);
static void editor_repeat_label(const struct cal_view *view, int kind, char *text, size_t size);
static void editor_buttons(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static int editor_fixed_when(const struct cal_view *view, const struct kl_style *style, int x, int y);
static int editor_ask_page(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int top, uint64_t now_us);
static void editor_ask(struct cal_view *view, struct kl_ui *ui, int question);
static void editor_answer(struct cal_view *view, struct kl_ui *ui, uint32_t pressed, uint64_t now_us);
static void editor_agree_nothing(struct cal_view *view);
static unsigned editor_parted_turns(const struct cal_view *view, const struct ce_edit *edit);
static const char *editor_link(const struct cal_view *view);
static int editor_under(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y, int top, int meeting, const char *link, uint64_t now_us);
static int editor_web_rows(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y, int top, uint64_t now_us);
static long editor_resolve(struct cal_view *view, uint64_t now_us);
static void editor_save(struct cal_view *view, struct kl_ui *ui, unsigned reach, uint64_t now_us);
static int editor_read_times(struct cal_view *view, struct cal_date *start_date, int *start, struct cal_date *end_date, int *end, uint64_t now_us);
static int editor_read_form(struct cal_view *view, struct cal_repeat_form *form, const struct cal_date *anchor, uint64_t now_us);
static int editor_form_changed(const struct cal_repeat_form *form, const struct cal_repeat_form *was);
static void editor_form_text(const struct cal_repeat_form *form, const struct cal_date *anchor, char *text, size_t size);
static int editor_words(struct cal_view *view, struct ce_event *values, unsigned *fields, uint64_t now_us);
static int editor_notes(struct cal_view *view, struct ce_event *values, unsigned *fields, uint64_t now_us);
static int editor_keep(struct cal_view *view, struct ce_event *values, unsigned fields, const char *rule, unsigned reach, long *kept);
static int editor_series(const struct cal_view *view);
static void editor_copy_button(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int top);
static int editor_copy_page(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int top, uint64_t now_us);
static void editor_copy_send(struct cal_view *view, uint64_t now_us);
static unsigned editor_offers(const struct cal_view *view, const struct ce_edit *edit, int moved_calendar);
static void editor_refused(struct cal_view *view, int error, uint64_t now_us);
static void editor_focus(struct cal_view *view, uint32_t id);
static struct kl_field *editor_field_of(struct cal_view *view, uint32_t id);
static void editor_delete(struct cal_view *view, struct kl_ui *ui, unsigned reach, uint64_t now_us);
static int editor_parse_date(const char *text, struct cal_date *date);
static int editor_field_date(const struct kl_field *field, const struct cal_date *filled, struct cal_date *date);
static void editor_set_date(struct kl_field *field, const struct cal_date *date);
static void editor_set_time(struct kl_field *field, int minute);
static int editor_parse_minute(const char *text, int *minute);
static int editor_parse_number(const char *text, int most, int *number);
static const char *editor_weekday_letter(int weekday);
static int editor_button_width(const struct kl_style *style, const char *label);
static int editor_buttons_height(const struct cal_view *view, const struct kl_style *style, const struct kl_rect *area);
static const char *editor_ordinal_words(int nth);
static const char *editor_special_words(unsigned frequency);

/*
 * Reports the title a new event of a calendar takes.
 */
const char *
editor_title(
	unsigned list)
{
	if (list >= CAL_LISTS)
		return kl_tr("New Event");
	return kl_tr(editor_titles[list]);
}

/*
 * Opens the editor on a new event of a calendar on a day, with its title
 * and the hour from 9.
 */
void
editor_new(
	struct cal_view *view,
	unsigned list,
	const struct cal_date *date)
{
	struct cal_item item;

	/* The new event's values: its title and the hour from 9. */
	memset(&item, 0, sizeof(item));
	item.list = list;
	item.date = *date;
	item.start = CAL_NEW_START;
	item.end = CAL_NEW_END;
	(void)snprintf(item.title, sizeof(item.title), "%s", editor_title(list));
	editor_unsaved(view, &item);

	/* Nothing of it is the user's yet. */
	view->edit_changed = 0;
	cal_log("EDIT new list=%s", cal_list_log(list));
}

/*
 * Opens the editor on an event that is not kept yet, with what it holds:
 * its title, day, whether all day, times, calendar and details.  Unsaved,
 * it counts as changed, so that no text dropped later throws it away.
 */
void
editor_unsaved(
	struct cal_view *view,
	const struct cal_item *item)
{
	struct ce_event *values;
	struct cal_date end;
	int error;

	/* Nothing of the event before. */
	editor_reset(view);

	/* The values: a floating time, and an alert ten minutes before unless all day. */
	values = ce_event_new();
	if (values == NULL)
		return;
	end = item->date;
	if (item->all_day)
		cal_add_days(&end, 1);
	editor_when(&values->start, NULL, item->all_day, &item->date, item->start);
	editor_when(&values->end, NULL, item->all_day, &end, item->end < item->start ? item->start : item->end);
	error = ce_event_text(&values->title, item->title);
	if (error == 0 && item->text != NULL && item->text[0] != '\0')
		error = ce_event_text(&values->notes, item->text);
	if (error != 0) {
		ce_event_free(values);
		return;
	}
	if (!item->all_day) {
		values->alarms[0] = 10;
		values->alarm_count = 1U;
	}

	/* The editor on them. */
	view->edit = *item;
	view->edit.memo = 0;
	view->edit.text = NULL;
	view->edit_index = -1;
	view->editing = 1;
	view->edit_values = values;
	editor_load(view, NULL);
	view->edit_changed = 1;
}

/*
 * Opens a kept item in the editor: an event's turn with its values; a memo
 * kept on a day can only be deleted.
 */
void
editor_open(
	struct cal_view *view,
	long index,
	const struct view_entry *turn,
	uint64_t now_us)
{
	const struct cal_item *items;
	const struct ce_group *group;
	struct ce_event *values;
	size_t count;
	int error;

	/* An account's event is opened by editor_open_account, with what the feed read. */
	if (turn != NULL && turn->account)
		return;

	/* An item that is there, with its series or event. */
	items = cal_items(&count);
	if (index < 0 || (size_t)index >= count)
		return;
	group = cal_store_group(index);
	if (group == NULL || group->master == NULL)
		return;

	/* The turn opened, as it is. */
	values = NULL;
	error = editor_turn_values(group, turn != NULL ? turn->name : "", &values);
	if (error != 0) {
		cal_view_notice(view, kl_tr("The event could not be opened."), now_us);
		return;
	}

	/* Its fields. */
	editor_reset(view);
	view->edit = items[index];
	view->edit.text = NULL;
	view->edit_index = index;
	view->editing = 1;
	view->edit_values = values;
	view->edit_number = cal_store_number(index);
	(void)ce_group_copy(group, &view->edit_group);
	if (turn != NULL)
		(void)snprintf(view->edit_name, sizeof(view->edit_name), "%s", turn->name);

	editor_marks(view, group, values);
	if (!items[index].memo)
		editor_load(view, group);

	/* What the user should know before changing it. */
	if (!items[index].memo)
		editor_opened_notices(view, turn != NULL ? turn->marks : 0U, now_us);
	cal_log("EDIT open index=%ld memo=%d", index, items[index].memo);
}

/*
 * Opens the editor on the turn of an account's event pressed in the months
 * (the view holds its name and marks).  In a calendar that is only read, or
 * with others in the event, it is only shown.
 */
void
editor_open_account(
	struct cal_view *view,
	const struct cal_opened *opened,
	uint64_t now_us)
{
	struct ce_event *values;
	struct ce_group *group;
	const char *title;
	unsigned may;
	char *key;
	char *etag;
	int error;

	/* Copies of the turn, its series, its key and its version, to outlive the snapshot. */
	if (opened == NULL || opened->group == NULL || opened->group->master == NULL || opened->key == NULL)
		return;
	values = NULL;
	group = NULL;
	key = NULL;
	etag = NULL;
	error = editor_turn_values(opened->group, view->open_name, &values);
	if (error == 0)
		error = ce_group_copy(opened->group, &group);
	if (error == 0) {
		key = strdup(opened->key);
		if (key == NULL)
			error = ENOMEM;
	}
	if (error == 0 && opened->etag != NULL) {
		etag = strdup(opened->etag);
		if (etag == NULL)
			error = ENOMEM;
	}
	if (error != 0) {
		ce_event_free(values);
		ce_group_free(group);
		free(key);
		cal_view_notice(view, kl_tr("The event could not be opened."), now_us);
		return;
	}

	/* The editor on them. */
	editor_reset(view);
	memset(&view->edit, 0, sizeof(view->edit));
	view->edit.list = CAL_WORK;
	title = values->title != NULL ? values->title : "";
	(void)snprintf(view->edit.title, sizeof(view->edit.title), "%s", title);
	view->edit_index = -1;
	view->edit_foreign = 1;
	view->editing = 1;
	view->edit_values = values;
	view->edit_group = group;
	view->edit_key = key;
	view->edit_etag = etag;
	(void)snprintf(view->edit_name, sizeof(view->edit_name), "%s", view->open_name);
	(void)snprintf(view->edit_calendar, sizeof(view->edit_calendar), "%s", opened->calendar);
	(void)snprintf(view->edit_calendar_name, sizeof(view->edit_calendar_name), "%s", opened->calendar_name);
	view->edit_can_write = opened->can_write;
	view->edit_alarm_before = opened->alarm_before;

	/* What may be done: nothing in a calendar only read. */
	may = values->can & CAL_MAY_ALL;
	if (!opened->can_write)
		may = 0U;
	view->edit_may = may;

	/* Its fields. */
	editor_marks(view, group, values);
	if ((may & CE_CAN_WHEN) == 0U)
		view->edit_fixed = 1;
	editor_load(view, group);
	editor_opened_notices(view, view->open_marks, now_us);
	cal_log("EDIT open account may=%u", may);
}

/*
 * Gives the wish waiting to be handed to the feed: 1 with it, the caller's.
 */
int
editor_take_wish(
	struct cal_view *view,
	struct cal_wish **wish)
{
	if (view->edit_wish == NULL)
		return 0;
	*wish = view->edit_wish;
	view->edit_wish = NULL;

	return 1;
}

/*
 * Takes the feed's answer to the wish: the editor closes when the changes
 * were put, and says why not otherwise.  An editor closed or on another
 * event since takes no notice.
 */
void
editor_wish_done(
	struct cal_view *view,
	int error,
	int half,
	uint64_t now_us)
{
	int removal;

	if (!view->editing || !view->edit_waits)
		return;
	view->edit_waits = 0;
	view->again = 1;
	removal = view->edit_wish_kind == CAL_WISH_REMOVE;

	/* An answer put shows on the event, which stays open. */
	if (view->edit_wish_kind == CAL_WISH_ANSWER) {
		if (error != 0) {
			editor_refused(view, error, now_us);
			return;
		}
		view->edit_values->answer = view->edit_answer;
		if (view->edit_reach != CE_REACH_ONE)
			view->edit_group->master->answer = view->edit_answer;
		cal_view_notice(view, kl_tr("Your answer will be sent."), now_us);
		return;
	}

	/* A series parted with only its new part put is shown twice, and closes. */
	if (half != 0) {
		view->editing = 0;
		cal_view_notice(view, kl_tr("The new repeat was made, but the old one could not be cut short."), now_us);
		return;
	}
	if (error != 0 && removal && error != ESTALE && error != ENOENT && error != ENOSPC) {
		cal_view_notice(view, kl_tr("It could not be deleted."), now_us);
		return;
	}
	if (error != 0) {
		editor_refused(view, error, now_us);
		return;
	}

	/* A new day is chosen and brought into view. */
	if (!removal && !cal_same_day(&view->edit_wish_date, &view->edit.date)) {
		cal_view_select(view, &view->edit_wish_date, now_us);
		cal_view_reveal(view, &view->edit_wish_date);
	}

	/* The editor closes. */
	view->editing = 0;
	if (removal)
		cal_view_notice(view, kl_tr("Deleted."), now_us);
	else
		cal_view_notice(view, kl_tr("Event saved."), now_us);
}

/*
 * Gives the web page asked for since the last time: 1 with it.
 */
int
editor_take_link(
	struct cal_view *view,
	char *link,
	size_t room)
{
	const char *asked;
	int length;

	if (!view->edit_link_asked)
		return 0;
	view->edit_link_asked = 0;
	if (!view->editing)
		return 0;
	asked = editor_link(view);
	if (asked == NULL)
		return 0;
	length = snprintf(link, room, "%s", asked);
	if (length < 0 || (size_t)length >= room)
		return 0;

	return 1;
}

/*
 * Scrolls the editor to a widget that has just taken the keyboard.
 */
void
editor_reveal(
	struct cal_view *view,
	struct kl_ui *ui,
	uint32_t id,
	const struct kl_rect *rect,
	int top,
	uint64_t now_us)
{
	struct kl_rect content;

	if (view->edit_shown == id || !kl_ui_has_focus(ui, id, 0U))
		return;
	view->edit_shown = id;
	content = *rect;
	content.x = 0;
	content.y = rect->y - top;
	kl_scroll_reveal(&view->edit_scroll, &content, now_us);
	view->again = 1;
}

/*
 * Takes a press in the meeting's part: the page of all the people, or an
 * answer.  A series asks for which turns first; the answer the event has is
 * not sent again.
 */
void
editor_meeting_pressed(
	struct cal_view *view,
	struct kl_ui *ui,
	uint32_t id,
	uint64_t now_us)
{
	unsigned answer;
	int series;

	if (id == CAL_ID_EDIT_PEOPLE) {
		editor_page(view, ui, CAL_PAGE_PEOPLE);
		return;
	}
	answer = CE_ANSWER_YES + (unsigned)(id - CAL_ID_EDIT_ANSWER);
	if (view->edit_waits || answer == view->edit_values->answer)
		return;
	series = editor_series(view);
	if (series) {
		view->edit_answer = answer;
		editor_ask(view, ui, CAL_ASK_ANSWER);
		return;
	}
	editor_answer_send(view, answer, CE_REACH_ALL, now_us);
}

/*
 * Draws a text in lines cut at a space or before an ideograph where one is,
 * from the baseline y while above bottom; returns the next line's baseline.
 */
int
editor_wrap(
	const struct kl_style *style,
	int x,
	int y,
	int width,
	int bottom,
	const char *text,
	uint32_t size,
	kl_color color)
{
	char line[CAL_PARAGRAPH_LINE];
	size_t length;
	size_t next;
	size_t at;
	size_t cut;
	size_t space;
	uint32_t point;
	int used;

	length = strlen(text);
	at = 0U;
	for (; at < length && y < bottom; y += 18) {
		/* The characters that fit, to the end of the line. */
		cut = at;
		space = 0U;
		used = 0;
		while (cut < length && text[cut] != '\n' && cut - at < sizeof(line) - 8U) {
			next = cut;
			point = kl_utf8_next(text, length, &next);

			/* Japanese and Chinese are written without spaces: a line may also break before an ideograph. */
			if (cut > at && point >= 0x4e00U && point <= 0x9fffU)
				space = cut;
			used += kl_text_width(style->text, text + cut, next - cut, size, 0);
			if (used > width && cut > at)
				break;
			if (text[cut] == ' ')
				space = cut;
			cut = next;
		}
		if (cut < length && text[cut] != '\n' && space > at)
			cut = space;
		memcpy(line, text + at, cut - at);
		line[cut - at] = '\0';
		(void)kl_text_draw(style->text, style->canvas, x, y, line, strlen(line), size, 0, color);

		/* The next line starts after the break. */
		at = cut;
		if (at < length && (text[at] == '\n' || text[at] == ' '))
			at++;
	}

	return y;
}

/*
 * Goes back from one of the editor's pages to the event, or closes the card
 * while its changes are being put.  Returns 1 when it did either.
 */
int
editor_escape(
	struct cal_view *view)
{
	/* While the changes are being put, the card is closed; they are put all the same. */
	if (view->editing && view->edit_waits) {
		view->editing = 0;
		view->again = 1;
		return 1;
	}

	/* Only a page other than the event's. */
	if (!view->editing || view->edit_page == CAL_PAGE_MAIN)
		return 0;
	if (view->edit_page == CAL_PAGE_COPY)
		cal_copy_give_up(view);

	/* The event again, from its top; what was agreed to is asked again. */
	editor_agree_nothing(view);
	view->edit_confirm = CAL_ASK_NONE;
	view->edit_page = CAL_PAGE_MAIN;
	view->edit_top = 1;
	view->again = 1;
	return 1;
}

/*
 * Frees what the editor holds.
 */
void
editor_release(
	struct cal_view *view)
{
	ce_group_free(view->edit_group);
	view->edit_group = NULL;
	ce_event_free(view->edit_values);
	view->edit_values = NULL;
	free(view->edit_key);
	view->edit_key = NULL;
	free(view->edit_etag);
	view->edit_etag = NULL;
	cal_wish_free(view->edit_wish);
	view->edit_wish = NULL;
}

/*
 * Draws the editor: the event (or a memo's words with Delete and Cancel),
 * or one of its pages; what does not fit scrolls, and the buttons stay at
 * the bottom.
 */
void
editor_draw(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct kl_field *focused;
	struct kl_rect region;
	int content;
	int bottom;
	int top;
	int end;

	/* The field asked to take the keyboard, its text all selected (typing replaces it). */
	if (view->edit_focus != 0U) {
		focused = editor_field_of(view, view->edit_focus);
		if (focused != NULL) {
			focused->anchor = 0U;
			focused->caret = focused->length;
		}
		kl_ui_set_focus(ui, view->edit_focus, 0U);
		view->edit_focus = 0U;
	}

	/* A memo has no pages. */
	if (view->edit.memo) {
		editor_memo(view, ui, style, area, now_us);
		return;
	}

	/* The end follows a start changed and left. */
	editor_follow_start(view, ui);

	/* The room that scrolls: down to the buttons on the event, to the bottom on a page. */
	bottom = area->y + area->height;
	if (view->edit_page == CAL_PAGE_MAIN)
		bottom -= editor_buttons_height(view, style, area) + 10;
	region.x = area->x;
	region.y = area->y;
	region.width = area->width;
	region.height = bottom - area->y;

	/* Its scroll, from the top on a page just opened. */
	kl_scroll_set_size(&view->edit_scroll, (double)region.width, (double)view->edit_content, (double)region.width, (double)region.height);
	if (view->edit_top) {
		kl_scroll_move_to(&view->edit_scroll, 0.0, 0.0, 0, now_us);
		view->edit_top = 0;
		view->edit_shown = 0U;
	}
	kl_ui_scroll_region(ui, CAL_ID_EDIT_SCROLL, &region, &view->edit_scroll);
	kl_canvas_clip_push(style->canvas, &region);
	top = area->y - (int)view->edit_scroll.y;

	/* The page. */
	switch (view->edit_page) {
	case CAL_PAGE_CALENDAR:
		end = editor_calendar_page(view, ui, style, area, top, now_us);
		break;
	case CAL_PAGE_ALERT:
		end = editor_alert_page(view, ui, style, area, top, now_us);
		break;
	case CAL_PAGE_REPEAT:
		end = editor_repeat_page(view, ui, style, area, top, now_us);
		break;
	case CAL_PAGE_ASK:
		end = editor_ask_page(view, ui, style, area, top, now_us);
		break;
	case CAL_PAGE_COPY:
		end = editor_copy_page(view, ui, style, area, top, now_us);
		break;
	case CAL_PAGE_PEOPLE:
		end = editor_header(view, ui, style, area, top, kl_tr("People"));
		end = meeting_page(view, style, area, end);
		break;
	default:
		end = editor_main(view, ui, style, area, top, bottom, now_us);
		break;
	}
	kl_canvas_clip_pop(style->canvas);
	(void)kl_scroll_draw_bars(&view->edit_scroll, style->canvas, &region, style->theme, now_us);

	/* A content of another height is scrolled by it in the next frame. */
	content = end - top;
	if (content != view->edit_content) {
		view->edit_content = content;
		view->again = 1;
	}

	/* The buttons under the event. */
	if (view->edit_page == CAL_PAGE_MAIN)
		editor_buttons(view, ui, style, area, now_us);

	/* A closed editor leaves the panel to the next frame. */
	if (!view->editing)
		view->again = 1;
}

/*
 * Draws the editor as a card over the months' card (a window too narrow
 * for the panel), at its right, as tall as the months less its inset; under
 * the card, the months take no click while it is open.
 */
void
editor_over(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *main,
	uint64_t now_us)
{
	struct kl_rect card;
	struct kl_rect editor;
	const struct pn_look *look;

	/* The months' card takes the clicks the editor's card does not. */
	(void)kl_ui_hit(ui, CAL_ID_EDIT_VEIL, 0U, main);

	/* The card: fixed overlay width and inset at the right, even on glass. */
	look = cal_view_look(view);
	card.width = CAL_OVER_WIDTH;
	if (card.width > main->width - 2 * CAL_OVER_INSET)
		card.width = main->width - 2 * CAL_OVER_INSET;
	card.x = main->x + main->width - CAL_OVER_INSET - card.width;
	card.y = main->y + CAL_OVER_INSET;
	card.height = main->height - 2 * CAL_OVER_INSET;
	view->edit_card = card;

	/* Opaque over the months even on glass: the shadow, the card and its edge. */
	kl_canvas_shadow(style->canvas, (float)card.x, (float)card.y + 2.0f, (float)card.width, (float)card.height, look->radius, 10.0f, style->theme->shadow);
	kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, look->radius, CAL_COLOR_SURFACE);
	kl_canvas_round_border(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, look->radius, 1.0f, style->theme->panel_edge);

	/* The editor within it, inset as in the panel. */
	editor.x = card.x + 14;
	editor.y = card.y + 14;
	editor.width = card.width - 28;
	editor.height = card.height - 28;
	editor_draw(view, ui, style, &editor, now_us);
}

/*
 * Gives the day and minute a start is shown at: the system's clock, unless a
 * date or a time of no known zone.
 */
void
editor_shown(
	const struct ce_when *when,
	struct cal_date *date,
	int *minute)
{
	struct ce_time clock;
	int east;

	clock = when->clock;
	if (!when->all_day && when->zone != NULL)
		ce_zone_clock(ce_zone_system(), ce_zone_instant(when->zone, &when->clock, NULL), &clock, &east);
	date->year = clock.year;
	date->month = clock.month;
	date->day = clock.day;
	*minute = clock.hour * 60 + clock.minute;
}

/*
 * Gives the day and minute an end is shown at; an event of the whole day ends
 * on its last day.
 */
void
editor_values_end(
	const struct ce_event *values,
	struct cal_date *date,
	int *minute)
{
	struct cal_date start;
	int start_minute;

	editor_shown(&values->end, date, minute);
	if (!values->start.all_day)
		return;
	editor_shown(&values->start, &start, &start_minute);
	if (ce_days(date->year, date->month, date->day) > ce_days(start.year, start.month, start.day))
		cal_add_days(date, -1);
}

/*
 * Writes a day with its weekday, month and year, as the language writes it.
 */
void
editor_long_date(
	char *text,
	size_t size,
	const struct cal_date *date)
{
	char day[16];
	char year[16];

	(void)snprintf(day, sizeof(day), "%d", date->day);
	(void)snprintf(year, sizeof(year), "%d", date->year);
	(void)kl_tr_format(text, size, kl_trc("weekday date", "{1} {2} {3} {4}"), cal_weekday_label(cal_weekday(date)), day, cal_month_label(date->month), year, NULL);
}

/*
 * Writes the words of an alert of an event: minutes before the start, none,
 * or those left as they are (CAL_ALARM_*).
 */
void
editor_alarm_words(
	const struct ce_event *values,
	int all_day,
	int alarm,
	char *text,
	size_t size)
{
	int days;
	int at;
	char number[24];
	char clock_text[16];

	if (alarm == CAL_ALARM_NONE) {
		(void)snprintf(text, size, "%s", kl_tr("None"));
		return;
	}
	if (alarm == CAL_ALARM_KEEP) {
		if ((values->marks & CE_ALARM_DEFAULT) != 0U) {
			(void)snprintf(text, size, "%s", kl_tr("The calendar's default"));
		} else if (values->alarm_count > 1U) {
			(void)snprintf(number, sizeof(number), "%u", values->alarm_count);
			(void)kl_tr_format(text, size, kl_trn("{1} alert", "{1} alerts", values->alarm_count), number, NULL);
		} else {
			(void)snprintf(text, size, "%s", kl_tr("A special alert"));
		}
		return;
	}

	/* For the whole day: the day and the time of day. */
	if (all_day) {
		at = -alarm;
		days = at >= 0 ? at / 1440 : -((-at + 1439) / 1440);
		at -= days * 1440;
		(void)snprintf(clock_text, sizeof(clock_text), "%d:%02d", at / 60, at % 60);
		if (days == 0) {
			(void)kl_tr_format(text, size, kl_tr("On the day at {1}"), clock_text, NULL);
		} else if (days == -1) {
			(void)kl_tr_format(text, size, kl_tr("The day before at {1}"), clock_text, NULL);
		} else if (days == -7) {
			(void)kl_tr_format(text, size, kl_tr("A week before at {1}"), clock_text, NULL);
		} else if (days < 0) {
			(void)snprintf(number, sizeof(number), "%d", -days);
			(void)kl_tr_format(text, size, kl_trn("{1} day before at {2}", "{1} days before at {2}", (unsigned long)-days), number, clock_text, NULL);
		} else {
			(void)snprintf(number, sizeof(number), "%d", days);
			(void)kl_tr_format(text, size, kl_trn("{1} day after at {2}", "{1} days after at {2}", (unsigned long)days), number, clock_text, NULL);
		}
		return;
	}

	/* For a time: so long before (or after) the start. */
	if (alarm == 0) {
		(void)snprintf(text, size, "%s", kl_tr("When it starts"));
	} else if (alarm < 0) {
		(void)snprintf(number, sizeof(number), "%d", -alarm);
		(void)kl_tr_format(text, size, kl_trn("{1} minute after", "{1} minutes after", (unsigned long)-alarm), number, NULL);
	} else if (alarm % 1440 == 0) {
		(void)snprintf(number, sizeof(number), "%d", alarm / 1440);
		(void)kl_tr_format(text, size, kl_trn("{1} day before", "{1} days before", (unsigned long)(alarm / 1440)), number, NULL);
	} else if (alarm % 60 == 0) {
		(void)snprintf(number, sizeof(number), "%d", alarm / 60);
		(void)kl_tr_format(text, size, kl_trn("{1} hour before", "{1} hours before", (unsigned long)(alarm / 60)), number, NULL);
	} else {
		(void)snprintf(number, sizeof(number), "%d", alarm);
		(void)kl_tr_format(text, size, kl_trn("{1} minute before", "{1} minutes before", (unsigned long)alarm), number, NULL);
	}
}

/*
 * Reads a series' rule into the repeat the editor shows, for a series shown
 * from date: the form, the day its rule counts from, and words for a repeat
 * the form cannot show.
 */
void
editor_rule_form(
	const struct ce_group *group,
	const struct cal_date *date,
	struct cal_repeat_form *form,
	struct cal_date *anchor,
	char *words,
	size_t room)
{
	const struct ce_rule *rule;
	const struct ce_event *master;
	struct ce_time clock;
	int64_t instant;
	unsigned bits;
	int days_in_month;
	int weekday;
	int nth;
	int plain;
	int east;
	unsigned i;

	/* Once, unless the series says otherwise. */
	memset(form, 0, sizeof(*form));
	form->kind = CAL_REPEAT_NEVER;
	form->interval = 1;
	form->ends = CAL_ENDS_NEVER;
	form->count = 10;
	*anchor = *date;
	if (group != NULL && (group->rule_count != 0 || group->date_count != 0)) {
		form->kind = CAL_REPEAT_KEEP;
		master = group->master;
		anchor->year = master->start.clock.year;
		anchor->month = master->start.clock.month;
		anchor->day = master->start.clock.day;
	}
	form->until = *anchor;
	cal_add_months(&form->until, 3);
	(void)snprintf(words, room, "%s", kl_tr("A special repeat"));

	/* Only one rule, with no added dates, may be shown. */
	if (form->kind != CAL_REPEAT_KEEP || group->rule_count != 1 || group->date_count != 0)
		return;
	rule = &group->rules[0];
	if (rule->freq >= CE_FREQ_DAILY && rule->freq <= CE_FREQ_YEARLY)
		(void)snprintf(words, room, "%s", editor_special_words(rule->freq));

	/* The parts every form leaves out, and numbers the fields take. */
	plain = rule->strange == 0 && rule->position_count == 0 && rule->year_day_count == 0 && rule->week_count == 0 &&
		rule->interval >= 1 && rule->interval <= CAL_EDIT_INTERVAL_MOST && rule->count <= CAL_EDIT_TIMES_MOST;
	weekday = cal_weekday(anchor);
	days_in_month = cal_days_in_month(anchor->year, anchor->month);

	/* Its kind, as far as the parts it gives are the editor's. */
	bits = 0U;
	for (i = 0; i < rule->day_count; i++) {
		if (rule->days[i].nth == 0)
			bits |= 1U << rule->days[i].weekday;
	}
	switch (plain ? rule->freq : 0U) {
	case CE_FREQ_DAILY:
		if (rule->day_count == 0 && rule->month_day_count == 0 && rule->months == 0U)
			form->kind = CAL_REPEAT_DAILY;
		break;
	case CE_FREQ_WEEKLY:
		if (rule->month_day_count != 0 || rule->months != 0U)
			break;
		for (i = 0; i < rule->day_count; i++) {
			if (rule->days[i].nth != 0)
				break;
		}
		if (i == rule->day_count) {
			form->kind = CAL_REPEAT_WEEKLY;
			form->days = bits == (1U << weekday) ? 0U : bits;
		}
		break;
	case CE_FREQ_MONTHLY:
		if (rule->months != 0U)
			break;
		if (rule->day_count == 0 && (rule->month_day_count == 0 || (rule->month_day_count == 1 && rule->month_days[0] == anchor->day))) {
			form->kind = CAL_REPEAT_MONTHLY_DAY;
			break;
		}
		if (rule->day_count != 1 || rule->month_day_count != 0 || rule->days[0].weekday != weekday)
			break;
		nth = rule->days[0].nth;
		if (nth >= 1 && nth <= 4 && nth == (anchor->day - 1) / 7 + 1) {
			form->kind = CAL_REPEAT_MONTHLY_WEEKDAY;
		} else if (nth == -1 && anchor->day + 7 > days_in_month) {
			form->kind = CAL_REPEAT_MONTHLY_WEEKDAY;
			form->last = 1;
		}
		break;
	case CE_FREQ_YEARLY:
		if (rule->day_count != 0 || (rule->months != 0U && rule->months != (1U << anchor->month)))
			break;
		if (rule->month_day_count == 0 || (rule->month_day_count == 1 && rule->month_days[0] == anchor->day))
			form->kind = CAL_REPEAT_YEARLY;
		break;
	default:
		break;
	}

	/* How often, and when it stops (a moment read on the series' own clock). */
	if (form->kind != CAL_REPEAT_KEEP) {
		form->interval = (int)rule->interval;
		if (rule->has_until != 0) {
			clock = rule->until;
			if (rule->until_utc != 0) {
				instant = ce_zone_instant(ce_zone_utc(), &rule->until, NULL);
				ce_zone_clock(group->master->start.zone != NULL ? group->master->start.zone : ce_zone_system(), instant, &clock, &east);
			}
			form->ends = CAL_ENDS_DATE;
			form->until.year = clock.year;
			form->until.month = clock.month;
			form->until.day = clock.day;
		} else if (rule->count != 0) {
			form->ends = CAL_ENDS_COUNT;
			form->count = (int)rule->count;
		}
	}
}

/*
 * Writes the words of a kind of repeat counting from a day; last takes the
 * last weekday of a month, and special is what a repeat the form cannot show
 * is called.
 */
void
editor_repeat_words(
	int kind,
	const struct cal_date *anchor,
	int last,
	const char *special,
	char *text,
	size_t size)
{
	const char *weekday;
	int days;
	int nth;
	char number[24];

	switch (kind) {
	case CAL_REPEAT_NEVER:
		(void)snprintf(text, size, "%s", kl_tr("Never"));
		break;
	case CAL_REPEAT_DAILY:
		(void)snprintf(text, size, "%s", kl_tr("Every day"));
		break;
	case CAL_REPEAT_WEEKLY:
		(void)snprintf(text, size, "%s", kl_tr("Every week"));
		break;
	case CAL_REPEAT_MONTHLY_DAY:
		(void)snprintf(number, sizeof(number), "%d", anchor->day);
		(void)kl_tr_format(text, size, kl_tr("Every month on day {1}"), number, NULL);
		break;
	case CAL_REPEAT_MONTHLY_WEEKDAY:
		days = cal_days_in_month(anchor->year, anchor->month);
		nth = (anchor->day - 1) / 7 + 1;
		if (nth > 4 || (last && anchor->day + 7 > days))
			nth = 5;
		weekday = cal_weekday_label(cal_weekday(anchor));
		(void)kl_tr_format(text, size, editor_ordinal_words(nth), weekday, NULL);
		break;
	case CAL_REPEAT_YEARLY:
		(void)snprintf(number, sizeof(number), "%d", anchor->day);
		(void)kl_tr_format(text, size, kl_tr("Every year on {1} {2}"), cal_month_label(anchor->month), number, NULL);
		break;
	default:
		(void)snprintf(text, size, "%s", special);
		break;
	}
}

/* Forgets the event of the editor and every change of it. */
static void
editor_reset(
	struct cal_view *view)
{
	editor_release(view);
	view->edit_number = 0;
	view->edit_foreign = 0;
	view->edit_calendar[0] = '\0';
	view->edit_calendar_name[0] = '\0';
	view->edit_may = CAL_MAY_ALL;
	view->edit_can_write = 1;
	view->edit_alarm_before = 0;
	view->edit_waits = 0;
	view->edit_repeats = 0;
	view->edit_fixed = 0;
	view->edit_confirm = CAL_ASK_NONE;
	view->edit_offer = 0U;
	view->edit_reach = 0U;
	view->edit_lost_changed = 0U;
	view->edit_lost_gone = 0U;
	editor_agree_nothing(view);
	view->edit_notes_touched = 0;
	view->edit_link_asked = 0;
	view->edit_answer = CE_ANSWER_NONE;
	view->edit_meeting_room = 0;
	view->edit_changed = 0;
	view->edit_text_changed = 0;
	view->edit_text_rest = 0U;
	view->edit_name[0] = '\0';
	view->edit_alarm_chosen = 0;
	view->edit_words[0] = '\0';
	if (!view->copying.sheet)
		cal_copy_give_up(view);
	view->edit_page = CAL_PAGE_MAIN;
	view->edit_top = 1;
	view->edit_content = 0;
}

/*
 * Makes the values of the turn of a name: its changed turn, else the master
 * standing at it (a single event is its master).
 */
static int
editor_turn_values(
	const struct ce_group *group,
	const char *name,
	struct ce_event **values)
{
	const struct ce_event *master;
	struct ce_event *copy;
	struct ce_time clock;
	int64_t length;
	int64_t instant;
	int series;
	int all_day;
	int east;
	int error;
	size_t i;

	/* A turn changed on its own. */
	master = group->master;
	for (i = 0; i < group->change_count; i++) {
		if (name[0] != '\0' && strcmp(group->changes[i]->original, name) == 0) {
			error = ce_event_copy(group->changes[i], values);
			return error;
		}
	}

	/* The master, at the turn's own start. */
	error = ce_event_copy(master, &copy);
	if (error != 0)
		return error;
	series = group->rule_count != 0 || group->date_count != 0;
	if (series && name[0] != '\0') {
		error = ce_name_read(name, &clock, &all_day);
		if (error != 0 || all_day != master->start.all_day) {
			ce_event_free(copy);
			return EINVAL;
		}
		copy->start.clock = clock;
		copy->start.instant = CE_NO_INSTANT;

		/* Its end as long after it as the master's: whole days, or seconds. */
		if (all_day) {
			copy->end.clock = clock;
			length = ce_days(master->end.clock.year, master->end.clock.month, master->end.clock.day) -
				 ce_days(master->start.clock.year, master->start.clock.month, master->start.clock.day);
			ce_clock_add(&copy->end.clock, length, 0);
		} else {
			length = ce_when_instant(&master->end, NULL) - ce_when_instant(&master->start, NULL);
			instant = ce_when_instant(&copy->start, NULL) + length;
			ce_zone_clock(copy->end.zone != NULL ? copy->end.zone : ce_zone_system(), instant, &copy->end.clock, &east);
		}
		copy->end.instant = CE_NO_INSTANT;
	}

	/* Succeeded: the turn's values. */
	*values = copy;
	return 0;
}

/*
 * Marks whether the event repeats and whether its days and times are only
 * shown: a series whose rules are only partly understood, or in a zone nobody
 * knows, one changed turn without its series and an end this program cannot
 * read keep their days and times.
 */
static void
editor_marks(
	struct cal_view *view,
	const struct ce_group *group,
	const struct ce_event *values)
{
	const struct ce_event *master;
	int series;

	master = group->master;
	series = group->rule_count != 0 || group->date_count != 0;
	view->edit_repeats = series || group->spread != 0 || group->change_count != 0 || master->original[0] != '\0';
	view->edit_fixed = (master->marks & CE_END_UNREAD) != 0U || (values->marks & CE_END_UNREAD) != 0U || master->original[0] != '\0' || group->spread != 0;
	if (series && ((group->partly & CE_PARTLY_STRANGE) != 0U || (master->start.zone == NULL && master->start.zone_name[0] != '\0')))
		view->edit_fixed = 1;
}

/* Tells whether the editor holds an event not kept anywhere yet (not a file's item, nor an account's event). */
static int
editor_is_new(
	const struct cal_view *view)
{
	return view->edit_index < 0 && !view->edit_foreign;
}

/* Says what is not shown whole of an event just opened, its turn's marks given. */
static void
editor_opened_notices(
	struct cal_view *view,
	unsigned marks,
	uint64_t now_us)
{
	if (view->edit_text_rest != 0U)
		cal_view_notice(view, kl_tr("Only the start of the details is shown."), now_us);
	if (view->edit_repeats && (marks & CAL_TURN_PARTLY) != 0U)
		cal_view_notice(view, kl_tr("Only some of its repeats are shown."), now_us);
}

/* Fills the editor's fields from the values of the turn, and the repeat from its series. */
static void
editor_load(
	struct cal_view *view,
	const struct ce_group *group)
{
	const struct ce_event *values;
	struct cal_date start_date;
	struct cal_date end_date;
	const char *text;
	char clean[CAL_TEXT_MAX];
	size_t length;
	size_t back;
	int start;
	int end;
	int cut;

	values = view->edit_values;

	/* The title and the place, and what they held. */
	kl_field_set(&view->edit_title, values->title != NULL ? values->title : "");
	memcpy(view->edit_title_was, view->edit_title.text, sizeof(view->edit_title_was));
	kl_field_set(&view->edit_place, values->place != NULL ? values->place : "");
	memcpy(view->edit_place_was, view->edit_place.text, sizeof(view->edit_place_was));

	/* The days and times as shown; an event of the whole day holds 9 to 10 for when it is turned off. */
	editor_shown(&values->start, &start_date, &start);
	editor_values_end(values, &end_date, &end);
	view->edit.all_day = values->start.all_day;
	view->edit.date = start_date;
	view->edit_end_day = end_date;
	if (values->start.all_day) {
		start = CAL_NEW_START;
		end = CAL_NEW_END;
	}
	view->edit.start = start;
	view->edit.end = end;
	view->edit_first = start;
	view->edit_last = end;
	editor_set_date(&view->edit_date, &start_date);
	editor_set_date(&view->edit_end_date, &end_date);
	editor_set_time(&view->edit_start, start);
	editor_set_time(&view->edit_end, end);
	view->edit_seen_date = start_date;
	view->edit_seen_minute = start;

	/* The words; a long text's start alone, cut before a character (a CR LF stays whole). */
	text = values->notes != NULL ? values->notes : "";
	length = strlen(text);
	view->edit_text_rest = 0U;
	if (length > CAL_TEXT_MAX - 1U) {
		length = CAL_TEXT_MAX - 1U;
		for (back = 0U; back < 3U && ((unsigned char)text[length] & 0xc0U) == 0x80U; back++)
			length--;
		if (text[length - 1U] == '\r' && text[length] == '\n')
			length--;
		view->edit_text_rest = length;
	}
	(void)cal_text_clean(clean, sizeof(clean), text, length, &cut);
	kl_text_area_set(&view->edit_text, clean);
	view->edit_text_changed = 0;
	view->edit_changed = 0;

	/* The alert: one the editor knows, none, or those there left as they are. */
	view->edit_alarm = CAL_ALARM_KEEP;
	if ((values->marks & CE_ALARM_DEFAULT) == 0U) {
		if (values->alarm_count == 0U)
			view->edit_alarm = CAL_ALARM_NONE;
		else if (values->alarm_count == 1U)
			view->edit_alarm = values->alarms[0];
	}
	view->edit_alarm_was = view->edit_alarm;

	/* The repeat. */
	editor_form_read(view, group);
	editor_form_fill(view);
}

/* Reads a series' rule into the repeat the editor shows. */
static void
editor_form_read(
	struct cal_view *view,
	const struct ce_group *group)
{
	editor_rule_form(group, &view->edit.date, &view->edit_repeat, &view->edit_anchor, view->edit_words, sizeof(view->edit_words));
	view->edit_repeat_was = view->edit_repeat;
}

/* Makes a start or end of a day and minute shown, on the clock of the zone the old one was in. */
static void
editor_when(
	struct ce_when *when,
	const struct ce_when *old,
	int all_day,
	const struct cal_date *date,
	int minute)
{
	struct ce_time clock;
	int east;

	memset(&clock, 0, sizeof(clock));
	clock.year = date->year;
	clock.month = date->month;
	clock.day = date->day;
	if (!all_day) {
		clock.hour = minute / 60;
		clock.minute = minute % 60;
	}

	memset(when, 0, sizeof(*when));
	when->all_day = all_day;
	when->instant = CE_NO_INSTANT;
	if (!all_day && old != NULL && !old->all_day) {
		when->zone = old->zone;
		memcpy(when->zone_name, old->zone_name, sizeof(when->zone_name));
	}
	if (when->zone != NULL)
		ce_zone_clock(when->zone, ce_zone_instant(ce_zone_system(), &clock, NULL), &clock, &east);
	when->clock = clock;
}

/* The day a start shown falls on in the event's zone. */
static void
editor_zone_date(
	const struct cal_view *view,
	const struct cal_date *date,
	int minute,
	struct cal_date *zoned)
{
	struct ce_when when;

	editor_when(&when, &view->edit_values->start, view->edit.all_day, date, minute);
	zoned->year = when.clock.year;
	zoned->month = when.clock.month;
	zoned->day = when.clock.day;
}

/* The day the repeat counts from: the series' own, or the start written when that was changed. */
static void
editor_anchor(
	const struct cal_view *view,
	struct cal_date *date)
{
	struct cal_date start;
	int minute;
	int error;

	/* The start written, or the one filled. */
	error = editor_field_date(&view->edit_date, &view->edit.date, &start);
	if (error != 0)
		start = view->edit.date;
	error = editor_parse_minute(view->edit_start.text, &minute);
	if (error != 0 || view->edit.all_day)
		minute = view->edit.start;

	/* Unmoved, the series' own day; else the new start's, in its zone. */
	if (cal_same_day(&start, &view->edit.date) && minute == view->edit.start)
		*date = view->edit_anchor;
	else
		editor_zone_date(view, &start, minute, date);
}

/* The minutes of a day and minute, to measure and move by. */
static long long
editor_minutes(
	const struct cal_date *date,
	int minute)
{
	return (long long)ce_days(date->year, date->month, date->day) * 1440 + minute;
}

/* The day and minute of a number of minutes. */
static void
editor_from_minutes(
	long long minutes,
	struct cal_date *date,
	int *minute)
{
	long long days;

	days = minutes / 1440;
	if (minutes < days * 1440)
		days--;
	ce_days_date((int64_t)days, &date->year, &date->month, &date->day);
	*minute = (int)(minutes - days * 1440);
}

/* Moves the end with a start changed, once the start's fields are left. */
static void
editor_follow_start(
	struct cal_view *view,
	struct kl_ui *ui)
{
	if (kl_ui_has_focus(ui, CAL_ID_EDIT_DATE, 0U) || kl_ui_has_focus(ui, CAL_ID_EDIT_START, 0U))
		return;
	editor_shift_end(view);
}

/* Moves the end by as much as the start moved since it was last followed, keeping the length. */
static void
editor_shift_end(
	struct cal_view *view)
{
	struct cal_date date;
	struct cal_date end_date;
	long long delta;
	int minute;
	int end;
	int error;

	if (view->edit_fixed || view->edit.memo)
		return;

	/* The start written; nothing moves while it cannot be read. */
	error = editor_field_date(&view->edit_date, &view->edit.date, &date);
	if (error != 0)
		return;
	minute = view->edit_seen_minute;
	if (!view->edit.all_day) {
		error = editor_parse_minute(view->edit_start.text, &minute);
		if (error != 0)
			return;
	}
	delta = editor_minutes(&date, minute) - editor_minutes(&view->edit_seen_date, view->edit_seen_minute);
	if (delta == 0)
		return;
	view->edit_seen_date = date;
	view->edit_seen_minute = minute;
	view->again = 1;

	/* The end written, moved as far. */
	error = editor_field_date(&view->edit_end_date, &view->edit_end_day, &end_date);
	if (error != 0)
		return;
	end = view->edit.end;
	if (!view->edit.all_day) {
		error = editor_parse_minute(view->edit_end.text, &end);
		if (error != 0)
			return;
	}
	editor_from_minutes(editor_minutes(&end_date, end) + delta, &end_date, &end);
	editor_set_date(&view->edit_end_date, &end_date);
	if (!view->edit.all_day)
		editor_set_time(&view->edit_end, end);
}

/* Opens a page of the editor, from its top. */
static void
editor_page(
	struct cal_view *view,
	struct kl_ui *ui,
	int page)
{
	/* A copy left before it was kept leaves nothing behind. */
	if (view->edit_page == CAL_PAGE_COPY && page != CAL_PAGE_COPY)
		cal_copy_give_up(view);

	view->edit_page = page;
	view->edit_top = 1;
	view->again = 1;
	kl_ui_clear_focus(ui);
}

/* Draws a memo kept on a day: its words, Delete and Cancel. */
static void
editor_memo(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct kl_rect button;
	char line[96];
	int clicked;
	int x;
	int y;

	/* The heading, the day and the words. */
	x = area->x + 4;
	y = area->y + 22;
	cal_label_draw(style, x, y, kl_tr("Memo"), 18U, 1, style->theme->text);
	editor_long_date(line, sizeof(line), &view->edit.date);
	(void)kl_text_draw_fit(style->text, style->canvas, x, y + 20, line, 12U, 0, area->width - 8, style->theme->text_secondary);
	(void)kl_text_draw_fit(style->text, style->canvas, x, y + 56, view->edit.title, 13U, 0, area->width - 8, style->theme->text);

	/* Cancel closes, Delete removes it. */
	button.width = editor_button_width(style, kl_tr("Cancel"));
	button.height = 32;
	button.y = y + 76;
	button.x = area->x + area->width - 4 - button.width;
	clicked = kl_button(ui, style, CAL_ID_EDIT_CANCEL, &button, kl_tr("Cancel"), 0U);
	if (clicked) {
		view->editing = 0;
		cal_log("EDIT cancel");
	}
	button.x = area->x + 4;
	button.width = editor_button_width(style, kl_tr("Delete"));
	clicked = kl_button(ui, style, CAL_ID_EDIT_DELETE, &button, kl_tr("Delete"), 0U);
	if (clicked)
		editor_delete(view, ui, CE_REACH_ALL, now_us);
	if (!view->editing)
		view->again = 1;
}

/* Draws the event's page; returns where its content ends. */
static int
editor_main(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int top,
	int bottom,
	uint64_t now_us)
{
	struct kl_rect field;
	struct cal_date date;
	const char *heading;
	const char *words;
	char line[96];
	unsigned changes;
	int clicked;
	int error;
	const char *link;
	int focused;
	int rich;
	int cut;
	int web;
	int meeting;
	int people;
	int answerable;
	int x;
	int y;

	/* The title of the editor and the day. */
	x = area->x + 4;
	y = top + 22;
	heading = editor_is_new(view) ? kl_tr("New Event") : kl_tr("Edit Event");
	(void)kl_text_draw(style->text, style->canvas, x, y, heading, strlen(heading), 18U, 1, style->theme->text);
	editor_copy_button(view, ui, style, area, top);
	error = editor_field_date(&view->edit_date, &view->edit.date, &date);
	line[0] = '\0';
	if (error == 0)
		editor_long_date(line, sizeof(line), &date);
	(void)kl_text_draw_fit(style->text, style->canvas, x, y + 20, line, 12U, 0, area->width - 8, style->theme->text_secondary);
	y += 36;
	if (view->edit_repeats && view->edit_group != NULL && (view->edit_group->partly & CE_PARTLY_STRANGE) != 0U) {
		(void)kl_text_draw_fit(style->text, style->canvas, x, y + 14, kl_tr("Only part of this repeat can be shown."), 12U, 0, area->width - 8, style->theme->text_secondary);
		y += 22;
	}

	/* An account's event that can only be looked at, and not answered either, says why. */
	answerable = meeting_answerable(view);
	if (view->edit_foreign && view->edit_may == 0U && !answerable) {
		words = view->edit_can_write ? kl_tr("This event can only be looked at.") : kl_tr("This calendar can only be looked at.");
		(void)kl_text_draw_fit(style->text, style->canvas, x, y + 14, words, 12U, 0, area->width - 8, style->theme->text_secondary);
		y += 22;
	}

	/* The title. */
	field.x = x;
	field.y = y;
	field.width = area->width - 8;
	field.height = 32;
	if ((view->edit_may & CE_CAN_CHANGE) != 0U) {
		changes = kl_field(ui, style, CAL_ID_EDIT_TITLE, &field, &view->edit_title, kl_tr("Title"));
		if ((changes & KL_FIELD_CHANGED) != 0U)
			view->edit_changed = 1;
		editor_reveal(view, ui, CAL_ID_EDIT_TITLE, &field, top, now_us);
	} else {
		editor_words_only(style, &field, view->edit_title.text);
	}
	y += 42;

	/* Its days and times. */
	y = editor_when_rows(view, ui, style, area, y, top, now_us);

	/* The rows that open a page: the calendar, the repeat and the alert. */
	field.x = x;
	field.width = area->width - 8;
	field.height = CAL_EDIT_ROW - 2;
	field.y = y;
	words = view->edit_calendar[0] != '\0' ? view->edit_calendar_name : cal_list_label(view->edit.list);
	clicked = 0;
	if (view->edit_foreign)
		(void)editor_row(NULL, style, CAL_ID_EDIT_CALENDAR, &field, kl_tr("Calendar"), words);
	else
		clicked = editor_row(ui, style, CAL_ID_EDIT_CALENDAR, &field, kl_tr("Calendar"), words);
	if (clicked)
		editor_page(view, ui, CAL_PAGE_CALENDAR);
	editor_reveal(view, ui, CAL_ID_EDIT_CALENDAR, &field, top, now_us);
	y += CAL_EDIT_ROW;
	field.y = y;
	editor_repeat_label(view, view->edit_repeat.kind, line, sizeof(line));
	clicked = 0;
	if (view->edit_fixed)
		(void)editor_row(NULL, style, CAL_ID_EDIT_REPEAT, &field, kl_tr("Repeat"), line);
	else
		clicked = editor_row(ui, style, CAL_ID_EDIT_REPEAT, &field, kl_tr("Repeat"), line);
	if (clicked)
		editor_page(view, ui, CAL_PAGE_REPEAT);
	editor_reveal(view, ui, CAL_ID_EDIT_REPEAT, &field, top, now_us);
	y += CAL_EDIT_ROW;
	field.y = y;
	editor_alarm_words(view->edit_values, view->edit.all_day, view->edit_alarm, line, sizeof(line));
	clicked = 0;
	if ((view->edit_may & CE_CAN_ALARM) != 0U)
		clicked = editor_row(ui, style, CAL_ID_EDIT_ALERT, &field, kl_tr("Alert"), line);
	else
		(void)editor_row(NULL, style, CAL_ID_EDIT_ALERT, &field, kl_tr("Alert"), line);
	if (clicked)
		editor_page(view, ui, CAL_PAGE_ALERT);
	editor_reveal(view, ui, CAL_ID_EDIT_ALERT, &field, top, now_us);
	y += CAL_EDIT_ROW + 4;

	/* The place. */
	field.y = y;
	field.height = 32;
	if ((view->edit_may & CE_CAN_CHANGE) != 0U) {
		changes = kl_field(ui, style, CAL_ID_EDIT_PLACE, &field, &view->edit_place, kl_tr("Location"));
		if ((changes & KL_FIELD_CHANGED) != 0U)
			view->edit_changed = 1;
		editor_reveal(view, ui, CAL_ID_EDIT_PLACE, &field, top, now_us);
	} else {
		editor_words_only(style, &field, view->edit_place.text);
	}
	y += 40;

	/* Formatted details once touched say that a change removes the formatting. */
	rich = view->edit_foreign && (view->edit_values->marks & CE_NOTES_RICH) != 0U;
	if (rich && view->edit_notes_touched) {
		(void)kl_text_draw_fit(style->text, style->canvas, area->x + 6, y + 12, kl_tr("Changing the details removes their formatting."), 11U, 0, area->width - 12, style->theme->text_secondary);
		y += 18;
	}

	/* The details, in the room left above the buttons, the meeting's part and the event's web page. */
	link = editor_link(view);
	web = link != NULL ? CAL_EDIT_WEB_ROOM : 0;
	meeting = meeting_shown(view);
	people = meeting ? view->edit_meeting_room : 0;
	field.y = y;
	field.height = bottom - y - 6 - web - people;
	if (field.height < CAL_EDIT_DETAILS)
		field.height = CAL_EDIT_DETAILS;

	/* An account's details are only shown where only their start is held. */
	cut = view->edit_foreign && (view->edit_values->marks & CE_NOTES_CUT) != 0U;
	if ((view->edit_may & CE_CAN_NOTES) == 0U || cut) {
		editor_paragraph(style, &field, view->edit_text.text);
		y = field.y + field.height + 6;
		return editor_under(view, ui, style, area, y, top, meeting, link, now_us);
	}
	changes = kl_text_area(ui, style, CAL_ID_EDIT_TEXT, &field, &view->edit_text, kl_tr("Details"));
	if ((changes & KL_FIELD_CHANGED) != 0U) {
		view->edit_text_changed = 1;
		view->edit_changed = 1;
	}
	editor_reveal(view, ui, CAL_ID_EDIT_TEXT, &field, top, now_us);
	focused = kl_ui_has_focus(ui, CAL_ID_EDIT_TEXT, 0U);
	if (rich && focused && !view->edit_notes_touched) {
		view->edit_notes_touched = 1;
		view->again = 1;
	}

	/* Where the content ends. */
	y = field.y + field.height + 6;
	return editor_under(view, ui, style, area, y, top, meeting, link, now_us);
}

/*
 * Draws what comes under the details: the meeting's part and the event's web
 * page.  The room the meeting takes is kept for the next frame's details.
 * Returns where the content ends.
 */
static int
editor_under(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y,
	int top,
	int meeting,
	const char *link,
	uint64_t now_us)
{
	int end;

	if (meeting) {
		end = meeting_draw(view, ui, style, area, y, top, now_us);
		if (end - y != view->edit_meeting_room) {
			view->edit_meeting_room = end - y;
			view->again = 1;
		}
		y = end;
	}
	if (link != NULL)
		y = editor_web_rows(view, ui, style, area, y, top, now_us);

	/* Succeeded: the content ends here. */
	return y;
}

/* Draws whether all day, the start and the end, and the event's zone when it is another. */
static int
editor_when_rows(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y,
	int top,
	uint64_t now_us)
{
	struct kl_rect field;
	struct kl_field *date;
	struct kl_field *time;
	const char *label;
	unsigned changes;
	uint32_t date_id;
	uint32_t time_id;
	int clicked;
	int row;
	int on;
	int x;
	int label_width;
	int width;

	/* Days and times that cannot be changed here are shown as words. */
	x = area->x + 4;
	if (view->edit_fixed)
		return editor_fixed_when(view, style, x, y);

	/* Whether all day. */
	cal_label_draw(style, x, y + 18, kl_tr("All day"), 13U, 0, style->theme->text);
	on = view->edit.all_day;
	clicked = kl_switch(ui, style, CAL_ID_EDIT_ALL_DAY, x + area->width - 60, y, &on, 0U);
	if (clicked) {
		view->edit.all_day = on;
		view->edit_changed = 1;

		/* A new event's alert follows: none for the whole day, ten minutes before a time. */
		if (editor_is_new(view) && !view->edit_alarm_chosen)
			view->edit_alarm = on ? CAL_ALARM_NONE : 10;
	}
	field.x = x + area->width - 60;
	field.y = y;
	field.width = 44;
	field.height = 24;
	editor_reveal(view, ui, CAL_ID_EDIT_ALL_DAY, &field, top, now_us);
	y += 36;

	/* The room of the labels: the wider of the two, no narrower than the English ones. */
	label_width = kl_text_width(style->text, kl_tr("Starts"), strlen(kl_tr("Starts")), 13U, 0);
	width = kl_text_width(style->text, kl_tr("Ends"), strlen(kl_tr("Ends")), 13U, 0);
	if (width > label_width)
		label_width = width;
	if (label_width < CAL_EDIT_LABEL)
		label_width = CAL_EDIT_LABEL;

	/* The start and the end, with their times while not all day. */
	for (row = 0; row < 2; row++) {
		label = row == 0 ? kl_tr("Starts") : kl_tr("Ends");
		date = row == 0 ? &view->edit_date : &view->edit_end_date;
		time = row == 0 ? &view->edit_start : &view->edit_end;
		date_id = row == 0 ? CAL_ID_EDIT_DATE : CAL_ID_EDIT_END_DATE;
		time_id = row == 0 ? CAL_ID_EDIT_START : CAL_ID_EDIT_END;
		cal_label_draw(style, x, y + 21, label, 13U, 0, style->theme->text_secondary);
		field.x = x + label_width + 4;
		field.y = y;
		field.width = CAL_DATE_WIDTH;
		field.height = 32;
		changes = kl_field(ui, style, date_id, &field, date, "2026-12-31");
		if ((changes & KL_FIELD_CHANGED) != 0U) {
			/* The day under the title is drawn again. */
			view->edit_changed = 1;
			view->again = 1;
		}
		editor_reveal(view, ui, date_id, &field, top, now_us);
		if (!view->edit.all_day) {
			field.x += CAL_DATE_WIDTH + 8;
			field.width = CAL_TIME_WIDTH;
			changes = kl_field(ui, style, time_id, &field, time, row == 0 ? "09:00" : "10:00");
			if ((changes & KL_FIELD_CHANGED) != 0U)
				view->edit_changed = 1;
			editor_reveal(view, ui, time_id, &field, top, now_us);
		}
		y += 40;
	}

	/* The start as the event's own zone has it. */
	y = editor_zone_line(view, style, x, y, area->width - 8);

	/* The rows after the times. */
	return y;
}

/* Draws the start in the event's zone, when its clock differs from the one shown; returns where the next row begins. */
static int
editor_zone_line(
	const struct cal_view *view,
	const struct kl_style *style,
	int x,
	int y,
	int width)
{
	const struct ce_zone *zone;
	struct ce_when when;
	struct ce_time shown;
	struct cal_date date;
	struct cal_date zoned;
	const char *name;
	const char *city;
	char place[64];
	char line[128];
	int64_t instant;
	int minute;
	int error;
	int east;
	size_t i;
	char number[24];
	char clock_text[16];

	/* Only a timed event in a zone. */
	if (view->edit.all_day || view->edit_values->start.all_day || view->edit_values->start.zone == NULL)
		return y;
	zone = view->edit_values->start.zone;

	/* The start written, there and here. */
	error = editor_field_date(&view->edit_date, &view->edit.date, &date);
	if (error == 0)
		error = editor_parse_minute(view->edit_start.text, &minute);
	if (error != 0)
		return y;
	editor_when(&when, &view->edit_values->start, 0, &date, minute);
	instant = ce_zone_instant(zone, &when.clock, NULL);
	ce_zone_clock(ce_zone_system(), instant, &shown, &east);
	if (shown.day == when.clock.day && shown.hour == when.clock.hour && shown.minute == when.clock.minute)
		return y;

	/* The zone's city, as its name ends. */
	name = ce_zone_name(zone);
	city = strrchr(name, '/');
	city = city != NULL ? city + 1 : name;
	(void)snprintf(place, sizeof(place), "%s", city);
	for (i = 0; place[i] != '\0'; i++) {
		if (place[i] == '_')
			place[i] = ' ';
	}

	/* The line. */
	zoned.year = when.clock.year;
	zoned.month = when.clock.month;
	zoned.day = when.clock.day;
	(void)snprintf(number, sizeof(number), "%d", zoned.day);
	(void)snprintf(clock_text, sizeof(clock_text), "%02d:%02d", when.clock.hour, when.clock.minute);
	(void)kl_tr_format(line, sizeof(line), kl_tr("{1}: {2} {3} {4}, {5}"), place, cal_weekday_label(cal_weekday(&zoned)), number, cal_month_label(zoned.month), clock_text, NULL);
	(void)kl_text_draw_fit(style->text, style->canvas, x, y + 12, line, 12U, 0, width, style->theme->text_secondary);

	return y + 22;
}

/* Draws the calendars to choose from; returns where the content ends. */
static int
editor_calendar_page(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int top,
	uint64_t now_us)
{
	const struct cal_calendar *calendars;
	unsigned lists[CAL_LOCAL_MAX];
	struct kl_rect row;
	kl_color color;
	size_t calendar_count;
	size_t count;
	size_t at;
	uint32_t id;
	unsigned list;
	int clicked;
	int chosen;
	int y;

	y = editor_header(view, ui, style, area, top, kl_tr("Calendar"));
	row.x = area->x + 4;
	row.width = area->width - 8;
	row.height = CAL_EDIT_ROW - 2;
	calendars = cal_picture_calendars(cal_model_take(), &calendar_count);
	count = cal_lists_sorted(lists);
	for (at = 0; at < count; at++) {
		/* The four keep their places; a folder's is known by its number. */
		list = lists[at];
		id = CAL_ID_EDIT_OPTION + (uint32_t)list;
		if (list >= CAL_LISTS)
			id = CAL_ID_EDIT_LOCAL + (uint32_t)list;
		color = cal_list_color(list);
		if (calendars != NULL && list < calendar_count && calendars[list].key[0] != '\0')
			color = calendars[list].color;

		/* The calendar's color dot, then its name. */
		row.y = y;
		chosen = view->edit_calendar[0] == '\0' && list == view->edit.list;
		clicked = editor_option(ui, style, id, &row, NULL, chosen);
		kl_canvas_circle(style->canvas, (float)row.x + 14.0f, (float)row.y + 16.0f, 5.0f, color);
		(void)kl_text_draw_fit(style->text, style->canvas, row.x + 26, row.y + 21, cal_list_label(list), 13U, 0, row.width - 50, style->theme->text);
		editor_reveal(view, ui, id, &row, top, now_us);
		if (clicked) {
			if (view->edit.list != list || view->edit_calendar[0] != '\0')
				view->edit_changed = 1;
			view->edit.list = list;
			view->edit_calendar[0] = '\0';
			view->edit_calendar_name[0] = '\0';
			view->edit_alarm_before = 0;
			editor_page(view, ui, CAL_PAGE_MAIN);
		}
		y += CAL_EDIT_ROW;
	}

	/* A new event may also go to an account's calendar. */
	if (editor_is_new(view))
		y = editor_account_choices(view, ui, style, area, y, top, now_us);

	return y;
}

/* Draws the accounts' calendars that can be written, under their addresses; returns where the content ends. */
static int
editor_account_choices(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y,
	int top,
	uint64_t now_us)
{
	const struct cal_calendar *calendars;
	const struct cal_picture *picture;
	const char *heading;
	struct kl_rect row;
	uint32_t id;
	size_t count;
	size_t i;
	int different;
	int clicked;
	int chosen;

	/* The calendars of the picture: the local ones first, then the accounts'. */
	picture = cal_model_take();
	calendars = cal_picture_calendars(picture, &count);
	heading = "";
	row.x = area->x + 4;
	row.width = area->width - 8;
	row.height = CAL_EDIT_ROW - 2;
	for (i = CAL_LOCAL_MAX; i < count; i++) {
		if (!calendars[i].can_write)
			continue;

		/* The account's address above its first. */
		different = strcmp(calendars[i].heading, heading);
		if (different != 0) {
			heading = calendars[i].heading;
			(void)kl_text_draw_fit(style->text, style->canvas, row.x + 4, y + 18, heading, 11U, 0, row.width - 8, style->theme->text_faint);
			y += 24;
		}

		/* The calendar's color dot, then its name. */
		row.y = y;
		id = CAL_ID_EDIT_ACCOUNT + (uint32_t)(i - CAL_LOCAL_MAX);
		different = strcmp(view->edit_calendar, calendars[i].key);
		chosen = different == 0;
		clicked = editor_option(ui, style, id, &row, NULL, chosen);
		kl_canvas_circle(style->canvas, (float)row.x + 14.0f, (float)row.y + 16.0f, 5.0f, calendars[i].color);
		(void)kl_text_draw_fit(style->text, style->canvas, row.x + 26, row.y + 21, calendars[i].name, 13U, 0, row.width - 50, style->theme->text);
		editor_reveal(view, ui, id, &row, top, now_us);
		y += CAL_EDIT_ROW;
		if (!clicked)
			continue;

		/* Chosen; an alert after the start is dropped where only one before may be. */
		if (!chosen)
			view->edit_changed = 1;
		(void)snprintf(view->edit_calendar, sizeof(view->edit_calendar), "%s", calendars[i].key);
		(void)snprintf(view->edit_calendar_name, sizeof(view->edit_calendar_name), "%s", calendars[i].name);
		view->edit_alarm_before = calendars[i].alarm_before;
		if (view->edit_alarm_before && view->edit_alarm < 0 && view->edit_alarm != CAL_ALARM_NONE && view->edit_alarm != CAL_ALARM_KEEP)
			view->edit_alarm = CAL_ALARM_NONE;
		editor_page(view, ui, CAL_PAGE_MAIN);
	}

	return y;
}

/* Draws the alerts to choose from, and the one there when it is none of them; returns where the content ends. */
static int
editor_alert_page(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int top,
	uint64_t now_us)
{
	const int *alarms;
	struct kl_rect row;
	char line[96];
	char now[64];
	size_t count;
	size_t i;
	int listed;
	int clicked;
	int after;
	int y;

	y = editor_header(view, ui, style, area, top, kl_tr("Alert"));
	alarms = view->edit.all_day ? editor_alarms_day : editor_alarms_timed;
	count = view->edit.all_day ? sizeof(editor_alarms_day) / sizeof(editor_alarms_day[0]) : sizeof(editor_alarms_timed) / sizeof(editor_alarms_timed[0]);

	/* The alert there, when the list has not it. */
	listed = 0;
	for (i = 0; i < count; i++) {
		after = view->edit_alarm_before && alarms[i] < 0 && alarms[i] != CAL_ALARM_NONE;
		if (alarms[i] == view->edit_alarm && !after)
			listed = 1;
	}
	if (!listed) {
		editor_alarm_words(view->edit_values, view->edit.all_day, view->edit_alarm, now, sizeof(now));
		(void)kl_tr_format(line, sizeof(line), kl_tr("Now: {1}"), now, NULL);
		(void)kl_text_draw_fit(style->text, style->canvas, area->x + 4, y + 16, line, 13U, 0, area->width - 8, style->theme->text_secondary);
		y += 28;
	}

	/* The alerts offered. */
	row.x = area->x + 4;
	row.width = area->width - 8;
	row.height = CAL_EDIT_ROW - 2;
	for (i = 0; i < count; i++) {
		after = view->edit_alarm_before && alarms[i] < 0 && alarms[i] != CAL_ALARM_NONE;
		if (after)
			continue;
		row.y = y;
		editor_alarm_words(view->edit_values, view->edit.all_day, alarms[i], line, sizeof(line));
		clicked = editor_option(ui, style, CAL_ID_EDIT_OPTION + (uint32_t)i, &row, line, alarms[i] == view->edit_alarm);
		editor_reveal(view, ui, CAL_ID_EDIT_OPTION + (uint32_t)i, &row, top, now_us);
		if (clicked) {
			if (view->edit_alarm != alarms[i])
				view->edit_changed = 1;
			view->edit_alarm = alarms[i];
			view->edit_alarm_chosen = 1;
			editor_page(view, ui, CAL_PAGE_MAIN);
		}
		y += CAL_EDIT_ROW;
	}

	return y;
}

/* Draws the kinds of repeat and, for a repeat, its weekdays, interval and end; returns where the content ends. */
static int
editor_repeat_page(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int top,
	uint64_t now_us)
{
	struct kl_rect row;
	struct kl_rect field;
	char line[96];
	unsigned changes;
	int clicked;
	int kind;
	int x;
	int y;
	int width;

	y = editor_header(view, ui, style, area, top, kl_tr("Repeat"));
	x = area->x + 4;

	/* A repeat the editor cannot show stays unless another is chosen. */
	if (view->edit_repeat.kind == CAL_REPEAT_KEEP) {
		(void)kl_tr_format(line, sizeof(line), kl_tr("Now: {1}"), view->edit_words, NULL);
		(void)kl_text_draw_fit(style->text, style->canvas, x, y + 16, line, 13U, 0, area->width - 8, style->theme->text_secondary);
		y += 28;
	}

	/* The kinds. */
	row.x = x;
	row.width = area->width - 8;
	row.height = CAL_EDIT_ROW - 2;
	for (kind = CAL_REPEAT_NEVER; kind <= CAL_REPEAT_YEARLY; kind++) {
		row.y = y;
		editor_repeat_label(view, kind, line, sizeof(line));
		clicked = editor_option(ui, style, CAL_ID_EDIT_OPTION + (uint32_t)kind, &row, line, kind == view->edit_repeat.kind);
		editor_reveal(view, ui, CAL_ID_EDIT_OPTION + (uint32_t)kind, &row, top, now_us);
		if (clicked)
			editor_kind_choose(view, kind);
		if (clicked && kind == CAL_REPEAT_NEVER)
			editor_page(view, ui, CAL_PAGE_MAIN);
		y += CAL_EDIT_ROW;
	}
	if (view->edit_repeat.kind <= CAL_REPEAT_NEVER)
		return y;

	/* A weekly repeat's days. */
	y += 6;
	if (view->edit_repeat.kind == CAL_REPEAT_WEEKLY)
		y = editor_weekdays(view, ui, style, area, y);

	/* Every so many. */
	cal_label_draw(style, x, y + 21, kl_tr("Every"), 13U, 0, style->theme->text);
	width = kl_text_width(style->text, kl_tr("Every"), strlen(kl_tr("Every")), 13U, 0) + 8;
	if (width < 52)
		width = 52;
	field.x = x + width;
	field.y = y;
	field.width = 48;
	field.height = 32;
	changes = kl_field(ui, style, CAL_ID_EDIT_INTERVAL, &field, &view->edit_interval, "1");
	if ((changes & KL_FIELD_CHANGED) != 0U)
		view->edit_changed = 1;
	if ((changes & KL_FIELD_CANCELLED) != 0U)
		editor_page(view, ui, CAL_PAGE_MAIN);
	editor_reveal(view, ui, CAL_ID_EDIT_INTERVAL, &field, top, now_us);
	cal_label_draw(style, field.x + field.width + 10, y + 21, kl_tr(editor_units[view->edit_repeat.kind]), 13U, 0, style->theme->text);
	y += 42;

	/* When it stops. */
	y = editor_ends(view, ui, style, area, y, top, now_us);

	return y;
}

/* Draws the seven weekdays, those the repeat takes filled; returns where the next row begins. */
static int
editor_weekdays(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y)
{
	struct kl_rect button;
	unsigned days;
	unsigned flags;
	int clicked;
	int step;
	int i;

	days = editor_days_shown(view);
	step = (area->width - 8) / 7;
	button.y = y;
	button.width = step - 4;
	if (button.width > 34)
		button.width = 34;
	button.height = 32;
	for (i = 0; i < 7; i++) {
		button.x = area->x + 4 + i * step;
		flags = (days & (1U << i)) != 0U ? KL_BUTTON_PRIMARY : 0U;
		clicked = kl_button(ui, style, CAL_ID_EDIT_WEEKDAY + (uint32_t)i, &button, editor_weekday_letter(i), flags);
		if (clicked)
			editor_weekday_toggle(view, i);
	}

	return y + 42;
}

/*
 * Turns a weekday of a weekly repeat on or off (one stays).  A start that
 * is then on none of them moves, with the end, to the next that is.
 */
static void
editor_weekday_toggle(
	struct cal_view *view,
	int weekday)
{
	struct cal_date anchor;
	struct cal_date start;
	unsigned days;
	int moved;
	int error;

	days = editor_days_shown(view);
	if (days == (1U << weekday))
		return;
	days ^= 1U << weekday;
	view->edit_repeat.days = days;
	view->edit_changed = 1;
	view->again = 1;

	/* The days until one of them. */
	editor_anchor(view, &anchor);
	for (moved = 0; moved < 7; moved++) {
		if ((days & (1U << ((cal_weekday(&anchor) + moved) % 7))) != 0U)
			break;
	}
	if (moved == 0)
		return;
	error = editor_field_date(&view->edit_date, &view->edit.date, &start);
	if (error != 0)
		return;
	cal_add_days(&start, moved);
	editor_set_date(&view->edit_date, &start);
	editor_shift_end(view);
}

/* The weekdays of a weekly repeat: those chosen, else the start's. */
static unsigned
editor_days_shown(
	const struct cal_view *view)
{
	struct cal_date anchor;

	if (view->edit_repeat.days != 0U)
		return view->edit_repeat.days;
	editor_anchor(view, &anchor);

	return 1U << cal_weekday(&anchor);
}

/* Draws when a repeat stops: never, on a date or after some times; returns where the content ends. */
static int
editor_ends(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y,
	int top,
	uint64_t now_us)
{
	static const char *const labels[3] = { "Never ends", "Ends on a date", "Ends after some times" };
	struct kl_rect row;
	struct kl_rect field;
	unsigned changes;
	int clicked;
	int ends;
	int x;

	x = area->x + 4;
	row.x = x;
	row.width = area->width - 8;
	row.height = CAL_EDIT_ROW - 2;
	for (ends = CAL_ENDS_NEVER; ends <= CAL_ENDS_COUNT; ends++) {
		row.y = y;
		clicked = editor_option(ui, style, CAL_ID_EDIT_ENDS + (uint32_t)ends, &row, kl_tr(labels[ends]), ends == view->edit_repeat.ends);
		editor_reveal(view, ui, CAL_ID_EDIT_ENDS + (uint32_t)ends, &row, top, now_us);
		if (clicked && view->edit_repeat.ends != ends) {
			view->edit_repeat.ends = ends;
			view->edit_changed = 1;
			view->again = 1;
		}
		y += CAL_EDIT_ROW;
		if (ends != view->edit_repeat.ends || ends == CAL_ENDS_NEVER)
			continue;

		/* The date or the number of times, under its choice. */
		field.x = x + 26;
		field.y = y;
		field.width = ends == CAL_ENDS_DATE ? CAL_DATE_WIDTH : 56;
		field.height = 32;
		if (ends == CAL_ENDS_DATE) {
			changes = kl_field(ui, style, CAL_ID_EDIT_UNTIL, &field, &view->edit_until, "2026-12-31");
			editor_reveal(view, ui, CAL_ID_EDIT_UNTIL, &field, top, now_us);
		} else {
			changes = kl_field(ui, style, CAL_ID_EDIT_TIMES, &field, &view->edit_times, "10");
			editor_reveal(view, ui, CAL_ID_EDIT_TIMES, &field, top, now_us);
			cal_label_draw(style, field.x + field.width + 10, y + 21, kl_tr("times"), 13U, 0, style->theme->text);
		}
		if ((changes & KL_FIELD_CHANGED) != 0U)
			view->edit_changed = 1;
		if ((changes & KL_FIELD_CANCELLED) != 0U)
			editor_page(view, ui, CAL_PAGE_MAIN);
		y += 38;
	}

	return y;
}

/* Takes a kind of repeat, filling its numbers for a repeat just chosen. */
static void
editor_kind_choose(
	struct cal_view *view,
	int kind)
{
	if (view->edit_repeat.kind == kind)
		return;

	/* A kind other than the one there starts with every one, or with every one it had. */
	view->edit_repeat.kind = kind;
	view->edit_repeat.days = 0U;
	view->edit_repeat.last = 0;
	view->edit_changed = 1;
	view->again = 1;

	/* The fields, from the numbers. */
	editor_form_fill(view);
}

/* Writes a repeat's numbers into its fields. */
static void
editor_form_fill(
	struct cal_view *view)
{
	char text[16];

	(void)snprintf(text, sizeof(text), "%d", view->edit_repeat.interval);
	kl_field_set(&view->edit_interval, text);
	editor_set_date(&view->edit_until, &view->edit_repeat.until);
	(void)snprintf(text, sizeof(text), "%d", view->edit_repeat.count);
	kl_field_set(&view->edit_times, text);
}

/* Draws "..." at the right of the heading of an event there is, which opens the page of its copy. */
static void
editor_copy_button(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int top)
{
	struct kl_ui *pressable;
	struct kl_rect button;
	int clicked;

	if (!view->copying.offered || editor_is_new(view) || view->edit.memo)
		return;
	button.width = 36;
	button.height = 28;
	button.x = area->x + area->width - button.width - 4;
	button.y = top + 2;
	pressable = view->edit_waits ? NULL : ui;
	clicked = kl_button(pressable, style, CAL_ID_COPY_OPEN, &button, "\xe2\x80\xa6", KL_BUTTON_QUIET);
	if (!clicked)
		return;
	view->copying.sheet = 0;
	view->copying.lacks = 0U;
	editor_page(view, ui, CAL_PAGE_COPY);
}

/* Draws the page of the event's copy; what is not saved is not copied, so it waits for that. */
static int
editor_copy_page(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int top,
	uint64_t now_us)
{
	const struct ce_group *group;
	const struct ce_event *master;
	struct cal_copy_offer offer;
	const char *zone;
	int pressed;
	int end;
	int y;

	y = editor_header(view, ui, style, area, top, kl_tr("Copy to..."));
	group = view->edit_group;
	memset(&offer, 0, sizeof(offer));
	if (view->edit_changed)
		offer.why = kl_tr("Save or cancel your changes first.");
	offer.series = editor_series(view);
	offer.computer_only = cal_copy_spans(group);

	/* A repeating event of no zone of its own is named by the system's. */
	if (offer.series && group != NULL && group->master != NULL) {
		master = group->master;
		zone = ce_zone_name(ce_zone_system());
		offer.zone_needed = !master->start.all_day && master->start.zone == NULL && master->start.zone_name[0] == '\0' && zone[0] == '\0';
	}

	pressed = cal_copy_draw(view, ui, style, area, y, &offer, now_us, &end);
	if (pressed == CAL_COPY_CHOSEN)
		editor_copy_send(view, now_us);
	if (pressed == CAL_COPY_CLOSED)
		editor_page(view, ui, CAL_PAGE_MAIN);

	return end;
}

/* Makes the wish of the event open to be copied where the page chose. */
static void
editor_copy_send(
	struct cal_view *view,
	uint64_t now_us)
{
	const struct ce_group *group;
	struct cal_wish *wish;
	long index;
	int foreign;
	int error;

	wish = cal_wish_new();
	if (wish == NULL) {
		cal_view_copied(view, ENOMEM, 0U, NULL, now_us);
		return;
	}

	/* An account's event is read again by the feed; this computer's goes with its file. */
	error = 0;
	if (view->edit_foreign) {
		(void)snprintf(wish->source, sizeof(wish->source), "%s", view->edit_calendar);
		wish->key = strdup(view->edit_key != NULL ? view->edit_key : "");
		if (wish->key == NULL)
			error = ENOMEM;
	} else {
		index = editor_resolve(view, now_us);
		if (index < 0) {
			cal_wish_free(wish);
			cal_copy_give_up(view);
			return;
		}
		group = cal_store_group(index);
		error = ce_group_copy(group, &wish->group);
		foreign = 0;
		if (error == 0)
			error = cal_store_copy_source(index, &wish->raw, &foreign);
		if (foreign != 0)
			wish->lacks = CAL_COPY_OTHER;
	}
	if (error != 0) {
		cal_wish_free(wish);
		cal_view_copied(view, error, 0U, NULL, now_us);
		return;
	}

	cal_copy_send(view, wish, now_us);
}

/* Draws a page's way back and its name; returns where its rows begin. */
static int
editor_header(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int top,
	const char *name)
{
	struct kl_rect button;
	char label[64];
	int clicked;

	(void)snprintf(label, sizeof(label), "\xe2\x80\xb9 %s", name);
	button.x = area->x;
	button.y = top;
	button.width = kl_button_width(style, label);
	button.height = 32;
	clicked = kl_button(ui, style, CAL_ID_EDIT_BACK, &button, label, KL_BUTTON_QUIET);
	if (clicked)
		editor_page(view, ui, CAL_PAGE_MAIN);

	return top + 44;
}

/*
 * Draws a row that opens a page: its label, its value and a mark.  Returns
 * 1 when pressed (ui NULL draws a row that cannot be).
 */
static int
editor_row(
	struct kl_ui *ui,
	const struct kl_style *style,
	uint32_t id,
	const struct kl_rect *rect,
	const char *label,
	const char *value)
{
	int clicked;
	int width;

	clicked = kl_button(ui, style, id, rect, "", KL_BUTTON_QUIET);
	cal_label_draw(style, rect->x + 10, rect->y + 21, label, 13U, 0, style->theme->text_secondary);
	width = kl_text_width(style->text, label, strlen(label), 13U, 0) + 22;
	if (width < 78)
		width = 78;
	(void)kl_text_draw_fit(style->text, style->canvas, rect->x + width, rect->y + 21, value, 13U, 0, rect->width - width - 20, style->theme->text);
	if (ui != NULL)
		(void)kl_text_draw(style->text, style->canvas, rect->x + rect->width - 14, rect->y + 21, "\xe2\x80\xba", strlen("\xe2\x80\xba"), 15U, 0, style->theme->text_secondary);

	return clicked;
}

/* Draws a choice of a page, the chosen one filled and marked.  Returns 1 when pressed. */
static int
editor_option(
	struct kl_ui *ui,
	const struct kl_style *style,
	uint32_t id,
	const struct kl_rect *rect,
	const char *label,
	int chosen)
{
	int clicked;

	if (chosen)
		kl_canvas_round(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, 8.0f, style->theme->selection);
	clicked = kl_button(ui, style, id, rect, "", KL_BUTTON_QUIET);
	if (label != NULL)
		(void)kl_text_draw_fit(style->text, style->canvas, rect->x + 10, rect->y + 21, label, 13U, 0, rect->width - 34, style->theme->text);
	if (chosen)
		(void)kl_text_draw(style->text, style->canvas, rect->x + rect->width - 20, rect->y + 21, "\xe2\x9c\x93", strlen("\xe2\x9c\x93"), 13U, 0, style->theme->text);

	return clicked;
}

/* Words for a kind of repeat counting from the start's day. */
static void
editor_repeat_label(
	const struct cal_view *view,
	int kind,
	char *text,
	size_t size)
{
	struct cal_date anchor;

	editor_anchor(view, &anchor);
	editor_repeat_words(kind, &anchor, view->edit_repeat.last, view->edit_words, text, size);
}

/*
 * Draws Delete at the left, Cancel and Save at the right; a repeating
 * event's ask how far first.  An event only looked at has Close alone, and
 * while a wish waits neither Delete nor Save can be pressed.
 */
static void
editor_buttons(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct kl_rect button;
	struct kl_ui *pressable;
	const char *cancel;
	int view_only;
	int clicked;
	int series;
	int cancel_width;
	int save_width;
	int height;

	button.height = 32;
	button.y = area->y + area->height - CAL_EDIT_BUTTONS;
	height = editor_buttons_height(view, style, area);
	view_only = view->edit_foreign && view->edit_may == 0U;
	pressable = view->edit_waits ? NULL : ui;

	/* Delete, for one kept that may be, on a row of its own where the three do not fit in one. */
	if (!editor_is_new(view) && (view->edit_may & CE_CAN_DELETE) != 0U) {
		button.x = area->x + 4;
		button.y = area->y + area->height - height;
		button.width = editor_button_width(style, kl_tr("Delete"));
		clicked = kl_button(pressable, style, CAL_ID_EDIT_DELETE, &button, kl_tr("Delete"), 0U);
		series = editor_series(view);
		if (clicked && series) {
			editor_agree_nothing(view);
			view->edit_offer = editor_offers(view, NULL, 0);
			editor_ask(view, ui, CAL_ASK_DELETE);
		} else if (clicked) {
			editor_agree_nothing(view);
			editor_delete(view, ui, CE_REACH_ALL, now_us);
		}
	}

	/* Cancel closes the editor, at the right edge when there is no Save. */
	button.y = area->y + area->height - CAL_EDIT_BUTTONS;
	cancel = view_only ? kl_tr("Close") : kl_tr("Cancel");
	cancel_width = editor_button_width(style, cancel);
	save_width = view_only ? 0 : editor_button_width(style, kl_tr("Save")) + 6;
	button.width = cancel_width;
	button.x = area->x + area->width - 4 - cancel_width - save_width;
	clicked = kl_button(ui, style, CAL_ID_EDIT_CANCEL, &button, cancel, 0U);
	if (clicked) {
		view->editing = 0;
		cal_log("EDIT cancel");
	}
	if (view_only)
		return;

	/* Save keeps the event. */
	button.x += button.width + 6;
	button.width = save_width - 6;
	clicked = kl_button(pressable, style, CAL_ID_EDIT_SAVE, &button, kl_tr("Save"), KL_BUTTON_PRIMARY);
	if (clicked) {
		editor_agree_nothing(view);
		editor_save(view, ui, 0U, now_us);
	}
}

/*
 * Draws the days and times of an event whose days and times are not changed
 * here, as words.  Returns where the next row begins.
 */
static int
editor_fixed_when(
	const struct cal_view *view,
	const struct kl_style *style,
	int x,
	int y)
{
	char line[96];
	const struct cal_date *date;
	const struct cal_date *end;
	int same;
	char from[24];
	char to[24];
	char first[16];
	char last[16];

	date = &view->edit.date;
	end = &view->edit_end_day;
	same = cal_same_day(date, end);
	(void)snprintf(from, sizeof(from), "%04d-%02d-%02d", date->year, date->month, date->day);
	(void)snprintf(to, sizeof(to), "%04d-%02d-%02d", end->year, end->month, end->day);
	(void)snprintf(first, sizeof(first), "%02d:%02d", view->edit_first / 60, view->edit_first % 60);
	(void)snprintf(last, sizeof(last), "%02d:%02d", view->edit_last / 60, view->edit_last % 60);
	if (view->edit.all_day && same)
		(void)kl_tr_format(line, sizeof(line), kl_tr("{1}  All day"), from, NULL);
	else if (view->edit.all_day)
		(void)kl_tr_format(line, sizeof(line), kl_tr("{1} to {2}"), from, to, NULL);
	else if (same)
		(void)kl_tr_format(line, sizeof(line), kl_tr("{1}  {2} to {3}"), from, first, last, NULL);
	else
		(void)kl_tr_format(line, sizeof(line), kl_tr("{1} {2} to {3} {4}"), from, first, to, last, NULL);
	(void)kl_text_draw_fit(style->text, style->canvas, x, y + 18, line, 13U, 0, 260, style->theme->text_secondary);

	return y + 34;
}

/* Opens the question on a repeating event. */
static void
editor_ask(
	struct cal_view *view,
	struct kl_ui *ui,
	int question)
{
	view->edit_confirm = question;
	editor_page(view, ui, CAL_PAGE_ASK);
}

/* Draws the question the editor asks and takes its answer; returns where the content ends. */
static int
editor_ask_page(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int top,
	uint64_t now_us)
{
	uint32_t pressed;
	int end;

	pressed = cal_ask_page(view, ui, style, area, top, &end);
	if (pressed != 0U)
		editor_answer(view, ui, pressed, now_us);

	return end;
}

/* Takes the button of the question page pressed: the reach, or a question agreed to. */
static void
editor_answer(
	struct cal_view *view,
	struct kl_ui *ui,
	uint32_t pressed,
	uint64_t now_us)
{
	unsigned reach;

	switch (pressed) {
	case CAL_ID_EDIT_ONE:
	case CAL_ID_EDIT_LATER:
	case CAL_ID_EDIT_DELETE_ALL:
		reach = CE_REACH_ALL;
		if (pressed == CAL_ID_EDIT_ONE)
			reach = CE_REACH_ONE;
		if (pressed == CAL_ID_EDIT_LATER)
			reach = CE_REACH_LATER;
		editor_agree_nothing(view);
		if (view->edit_confirm == CAL_ASK_DELETE)
			editor_delete(view, ui, reach, now_us);
		else
			editor_save(view, ui, reach, now_us);
		break;
	case CAL_ID_EDIT_CONTINUE:
		if (view->edit_confirm == CAL_ASK_TELL) {
			view->edit_agreed |= CAL_AGREED_TELL;
			view->edit_tell = 1;
		} else {
			view->edit_agreed |= CAL_AGREED_LOST;
		}
		editor_save(view, ui, view->edit_reach, now_us);
		break;
	case CAL_ID_EDIT_ANSWER_ONE:
		editor_answer_send(view, view->edit_answer, CE_REACH_ONE, now_us);
		break;
	case CAL_ID_EDIT_ANSWER_ALL:
		editor_answer_send(view, view->edit_answer, CE_REACH_ALL, now_us);
		break;
	case CAL_ID_EDIT_TELL:
	case CAL_ID_EDIT_QUIET:
		view->edit_agreed |= CAL_AGREED_TELL;
		view->edit_tell = pressed == CAL_ID_EDIT_TELL;
		editor_delete(view, ui, view->edit_reach, now_us);
		break;
	default:
		(void)editor_escape(view);
		break;
	}
}

/*
 * Makes the wish of an answer to the turn opened or to the whole series, and
 * waits for the feed; the editor stays open with the event's fields as they are.
 */
static void
editor_answer_send(
	struct cal_view *view,
	unsigned answer,
	unsigned reach,
	uint64_t now_us)
{
	struct cal_wish *wish;

	wish = editor_wish_of(view, CAL_WISH_ANSWER, reach);
	if (wish == NULL) {
		editor_refused(view, ENOMEM, now_us);
		return;
	}
	wish->answer = answer;
	if (reach != CE_REACH_ONE)
		wish->name[0] = '\0';
	view->edit_answer = answer;
	view->edit_reach = reach;
	editor_wait(view, wish, &view->edit.date);
	cal_log("EVENT wish kind=%u reach=%u answer=%u", CAL_WISH_ANSWER, reach, answer);
}

/* Forgets what was agreed to, so that it is asked again. */
static void
editor_agree_nothing(
	struct cal_view *view)
{
	view->edit_agreed = 0U;
	view->edit_tell = 0;
}

/*
 * Counts the turns changed on their own that a later part takes into its new
 * series, where the service makes them like the others again; 0 where the
 * series is not parted or cannot be.
 */
static unsigned
editor_parted_turns(
	const struct cal_view *view,
	const struct ce_edit *edit)
{
	struct ce_group *kept;
	struct ce_group *made;
	unsigned count;
	int error;

	/* The two series as the change would part them. */
	kept = NULL;
	made = NULL;
	error = ce_group_change(view->edit_group, CE_REACH_LATER, view->edit_name, edit, "lost", &kept, &made);
	if (error != 0)
		return 0U;
	count = 0U;
	if (made != NULL)
		count = (unsigned)made->change_count;
	ce_group_free(kept);
	ce_group_free(made);

	/* Succeeded: the number is given. */
	return count;
}

/* Tells whether the item opened is a series. */
static int
editor_series(
	const struct cal_view *view)
{
	const struct ce_group *group;

	group = view->edit_group;
	if (editor_is_new(view) || group == NULL)
		return 0;

	/* An account's series its service spread is one too: its reach is asked. */
	if (view->edit_foreign && group->spread != 0)
		return 1;

	return group->rule_count != 0 || group->date_count != 0;
}

/*
 * The reaches a change (NULL for a delete) of the turn opened may have, as
 * the series takes them: not one turn for a new repeat or calendar, not the
 * later turns from the first turn or where they cannot be parted.
 */
static unsigned
editor_offers(
	const struct cal_view *view,
	const struct ce_edit *edit,
	int moved_calendar)
{
	struct ce_group *kept;
	struct ce_group *made;
	unsigned offers;
	int error;

	offers = 1U << CE_REACH_ALL;
	if (edit == NULL || ((edit->fields & CE_F_RULE) == 0U && !moved_calendar))
		offers |= 1U << CE_REACH_ONE;

	/* The later turns: asked of the series itself. */
	kept = NULL;
	made = NULL;
	if (edit == NULL)
		error = ce_group_remove(view->edit_group, CE_REACH_LATER, view->edit_name, &kept);
	else
		error = ce_group_change(view->edit_group, CE_REACH_LATER, view->edit_name, edit, "later", &kept, &made);
	if (error == 0 && kept != NULL && (edit == NULL || made != NULL))
		offers |= 1U << CE_REACH_LATER;
	ce_group_free(kept);
	ce_group_free(made);

	/* Parting an account's series changes its times. */
	if (view->edit_foreign && (view->edit_may & CE_CAN_WHEN) == 0U)
		offers &= ~(1U << CE_REACH_LATER);

	return offers;
}

/*
 * Finds the item the editor opened, as the files are now: -1 with a notice
 * when it is gone or was changed elsewhere.
 */
static long
editor_resolve(
	struct cal_view *view,
	uint64_t now_us)
{
	const struct ce_group *group;
	long index;
	int same;

	index = cal_store_index(view->edit_number);
	group = cal_store_group(index);
	same = 0;
	if (group != NULL && view->edit_group != NULL)
		same = ce_group_same(group, view->edit_group);
	if (!same) {
		cal_view_notice(view, kl_tr("This event was changed elsewhere. Open it again."), now_us);
		cal_log("EVENT changed elsewhere index=%ld", index);
		return -1L;
	}

	return index;
}

/*
 * Keeps the event of the editor (read from its fields) and closes the
 * editor.  A repeating event is asked how far first (reach 0), and told of
 * turns it would lose unless agreed.
 */
static void
editor_save(
	struct cal_view *view,
	struct kl_ui *ui,
	unsigned reach,
	uint64_t now_us)
{
	struct cal_date start_date;
	struct cal_date end_date;
	struct cal_date anchor;
	struct cal_date was_end_date;
	struct cal_date was_start_date;
	struct cal_repeat_form form;
	struct ce_event *values;
	struct cal_date after;
	struct ce_edit edit;
	const char *zone;
	char rule[256];
	size_t count;
	unsigned fields;
	unsigned more;
	int moved_calendar;
	int new_event;
	int series;
	long index;
	long kept;
	int was_start;
	int was_end;
	int start;
	int end;
	int moved;
	int error;

	/* Nothing more while the wish before waits. */
	if (view->edit_waits)
		return;

	/* The end follows a start still being written. */
	editor_shift_end(view);

	/* The item the editor opened, unless it was changed elsewhere. */
	if (view->edit_index >= 0) {
		index = editor_resolve(view, now_us);
		if (index < 0)
			return;
		view->edit_index = index;
	}

	/* Its days and times as written. */
	start_date = view->edit.date;
	end_date = view->edit_end_day;
	start = view->edit.start;
	end = view->edit.end;
	if (!view->edit_fixed) {
		error = editor_read_times(view, &start_date, &start, &end_date, &end, now_us);
		if (error != 0)
			return;
	}

	/* The repeat and its end as written. */
	form = view->edit_repeat;
	editor_anchor(view, &anchor);
	if (form.kind > CAL_REPEAT_NEVER) {
		error = editor_read_form(view, &form, &anchor, now_us);
		if (error != 0)
			return;
	}

	/* The turn as written, from the turn as it was. */
	error = ce_event_copy(view->edit_values, &values);
	if (error != 0) {
		editor_refused(view, error, now_us);
		return;
	}
	fields = 0U;
	error = editor_words(view, values, &fields, now_us);
	if (error == 0)
		error = editor_notes(view, values, &fields, now_us);
	if (error != 0) {
		ce_event_free(values);
		return;
	}

	/* New days or times, against those filled. */
	editor_shown(&view->edit_values->start, &was_start_date, &was_start);
	editor_values_end(view->edit_values, &was_end_date, &was_end);
	moved = editor_is_new(view) || view->edit.all_day != view->edit_values->start.all_day ||
		!cal_same_day(&start_date, &was_start_date) || !cal_same_day(&end_date, &was_end_date) ||
		(!view->edit.all_day && (start != was_start || end != was_end));
	if (moved && !view->edit_fixed) {
		after = end_date;
		if (view->edit.all_day)
			cal_add_days(&after, 1);
		editor_when(&values->start, &view->edit_values->start, view->edit.all_day, &start_date, start);
		editor_when(&values->end, &view->edit_values->end, view->edit.all_day, &after, end);
		fields |= CE_F_WHEN;
	}

	/* A new alert. */
	if (view->edit_alarm != CAL_ALARM_KEEP && (editor_is_new(view) || view->edit_alarm != view->edit_alarm_was)) {
		values->alarm_count = 0U;
		values->marks &= ~(CE_ALARM_DEFAULT | CE_ALARM_NONE | CE_ALARM_UNWRITTEN);
		if (view->edit_alarm != CAL_ALARM_NONE) {
			values->alarms[0] = view->edit_alarm;
			values->alarm_count = 1U;
		}
		fields |= CE_F_ALARMS;
	}

	/* A new repeat. */
	rule[0] = '\0';
	if (form.kind != CAL_REPEAT_KEEP && editor_form_changed(&form, &view->edit_repeat_was)) {
		if (form.kind != CAL_REPEAT_NEVER)
			editor_form_text(&form, &anchor, rule, sizeof(rule));
		fields |= CE_F_RULE;
	}

	/* A new repeat in an account needs the name of the system's zone. */
	if (view->edit_calendar[0] != '\0' && editor_is_new(view) && rule[0] != '\0') {
		zone = ce_zone_name(ce_zone_system());
		if (zone[0] == '\0') {
			ce_event_free(values);
			cal_view_notice(view, kl_tr("Choose a time zone in Settings to repeat this event."), now_us);
			return;
		}
	}

	/* A repeating event: how far the change reaches, and what it would lose. */
	moved_calendar = view->edit_index >= 0 && cal_items(&count)[view->edit_index].list != view->edit.list;
	series = editor_series(view);
	edit.event = values;
	edit.fields = fields;
	edit.rule = rule;
	if (series && fields != 0U && reach == 0U) {
		view->edit_offer = editor_offers(view, &edit, moved_calendar);
		ce_event_free(values);
		editor_ask(view, ui, CAL_ASK_SAVE);
		return;
	}
	if (reach == 0U)
		reach = CE_REACH_ALL;
	if (series && (view->edit_agreed & CAL_AGREED_LOST) == 0U && fields != 0U && reach != CE_REACH_ONE) {
		view->edit_lost_changed = 0U;
		view->edit_lost_gone = 0U;
		error = ce_group_lost(view->edit_group, reach, view->edit_name, &edit, &view->edit_lost_changed, &view->edit_lost_gone);
		if (error != 0) {
			view->edit_lost_changed = 0U;
			view->edit_lost_gone = 0U;
		}

		/*
		 * An account's later turns become a new series: it takes the removed
		 * turns, but no turn changed on its own, even one on the new repeat,
		 * and not the series's other things.
		 */
		more = 0U;
		if (view->edit_foreign && reach == CE_REACH_LATER) {
			view->edit_lost_gone = 0U;
			view->edit_lost_changed += editor_parted_turns(view, &edit);
			more = view->edit_group->master->more;
		}
		if (view->edit_lost_changed + view->edit_lost_gone != 0U || more != 0U) {
			view->edit_reach = reach;
			ce_event_free(values);
			editor_ask(view, ui, CAL_ASK_LOST);
			return;
		}
	}

	/* Who the service tells of an account's event, asked before anything is kept. */
	new_event = editor_is_new(view);
	if (view->edit_calendar[0] != '\0' && !new_event && fields != 0U && (view->edit_agreed & CAL_AGREED_TELL) == 0U) {
		cal_tell_of(view->edit_group, reach, view->edit_name, 0, fields, &view->edit_question);
		if (view->edit_question.what != CAL_TELL_NONE) {
			view->edit_reach = reach;
			ce_event_free(values);
			editor_ask(view, ui, CAL_ASK_TELL);
			return;
		}
	}

	/* An account's is made into a wish; the editor stays until the answer. */
	if (view->edit_calendar[0] != '\0') {
		editor_send(view, values, fields, rule, reach, &start_date, now_us);
		ce_event_free(values);
		return;
	}

	/* Kept. */
	kept = view->edit_index;
	error = editor_keep(view, values, fields, rule, reach, &kept);
	ce_event_free(values);
	cal_log("EVENT saved index=%ld list=%s date=%04d-%02d-%02d all_day=%d start=%d end=%d error=%d", kept, cal_list_log(view->edit.list), start_date.year, start_date.month, start_date.day, view->edit.all_day, start, end, error);
	if (error != 0) {
		/* The event again, to mend what was refused. */
		view->edit_confirm = CAL_ASK_NONE;
		if (view->edit_page == CAL_PAGE_ASK)
			view->edit_page = CAL_PAGE_MAIN;
		view->again = 1;
		editor_refused(view, error, now_us);
		return;
	}

	/* A new day is chosen and brought into view. */
	if (!cal_same_day(&start_date, &view->edit.date)) {
		cal_view_select(view, &start_date, now_us);
		cal_view_reveal(view, &start_date);
	}

	/* The editor closes. */
	view->editing = 0;
	cal_view_notice(view, kl_tr("Event saved."), now_us);
}

/* Reads the days and times written; a notice and the field at fault otherwise. */
static int
editor_read_times(
	struct cal_view *view,
	struct cal_date *start_date,
	int *start,
	struct cal_date *end_date,
	int *end,
	uint64_t now_us)
{
	uint32_t at;
	int error;

	/* The days. */
	at = CAL_ID_EDIT_DATE;
	error = editor_field_date(&view->edit_date, &view->edit.date, start_date);
	if (error == 0) {
		at = CAL_ID_EDIT_END_DATE;
		error = editor_field_date(&view->edit_end_date, &view->edit_end_day, end_date);
	}
	if (error != 0) {
		cal_view_notice(view, kl_tr("Write the date as 2026-12-31."), now_us);
		editor_focus(view, at);
		return error;
	}

	/* The times, while not all day. */
	if (!view->edit.all_day) {
		at = CAL_ID_EDIT_START;
		error = editor_parse_minute(view->edit_start.text, start);
		if (error == 0) {
			at = CAL_ID_EDIT_END;
			error = editor_parse_minute(view->edit_end.text, end);
		}
		if (error != 0) {
			cal_view_notice(view, kl_tr("Write the times as 09:30."), now_us);
			editor_focus(view, at);
			return error;
		}
	}

	/* The end is not before the start. */
	if (view->edit.all_day && editor_minutes(end_date, 0) < editor_minutes(start_date, 0)) {
		cal_view_notice(view, kl_tr("The end is before the start."), now_us);
		editor_focus(view, CAL_ID_EDIT_END_DATE);
		return EINVAL;
	}
	if (!view->edit.all_day && editor_minutes(end_date, *end) < editor_minutes(start_date, *start)) {
		cal_view_notice(view, kl_tr("The end is before the start."), now_us);
		editor_focus(view, cal_same_day(start_date, end_date) ? CAL_ID_EDIT_END : CAL_ID_EDIT_END_DATE);
		return EINVAL;
	}

	/* Succeeded: the days and times. */
	return 0;
}

/* Reads a repeat's interval and end written; a notice and the repeat's page otherwise. */
static int
editor_read_form(
	struct cal_view *view,
	struct cal_repeat_form *form,
	const struct cal_date *anchor,
	uint64_t now_us)
{
	const char *wrong;
	uint32_t at;
	int error;

	/* The fields as they were filled hold the numbers. */
	wrong = NULL;
	at = CAL_ID_EDIT_INTERVAL;
	if (view->edit_interval.length != 0U) {
		error = editor_parse_number(view->edit_interval.text, CAL_EDIT_INTERVAL_MOST, &form->interval);
		if (error != 0)
			wrong = kl_tr("Write the interval as 1 to 99.");
	}
	if (wrong == NULL && form->ends == CAL_ENDS_COUNT) {
		at = CAL_ID_EDIT_TIMES;
		error = editor_parse_number(view->edit_times.text, CAL_EDIT_TIMES_MOST, &form->count);
		if (error != 0)
			wrong = kl_tr("Write the number of times as 1 to 999.");
	}
	if (wrong == NULL && form->ends == CAL_ENDS_DATE) {
		at = CAL_ID_EDIT_UNTIL;
		error = editor_parse_date(view->edit_until.text, &form->until);
		if (error != 0)
			wrong = kl_tr("Write the date as 2026-12-31.");
		else if (editor_minutes(&form->until, 0) < editor_minutes(anchor, 0))
			wrong = kl_tr("The repeat ends before it starts.");
	}
	if (wrong == NULL)
		return 0;

	/* The field at fault, on the repeat's page. */
	cal_view_notice(view, wrong, now_us);
	view->edit_page = CAL_PAGE_REPEAT;
	editor_focus(view, at);
	return EINVAL;
}

/* Tells whether a repeat written differs from the one there. */
static int
editor_form_changed(
	const struct cal_repeat_form *form,
	const struct cal_repeat_form *was)
{
	if (form->kind != was->kind)
		return 1;
	if (form->kind <= CAL_REPEAT_NEVER)
		return 0;
	if (form->interval != was->interval || form->ends != was->ends)
		return 1;
	if (form->ends == CAL_ENDS_COUNT && form->count != was->count)
		return 1;
	if (form->ends == CAL_ENDS_DATE && !cal_same_day(&form->until, &was->until))
		return 1;
	if (form->kind == CAL_REPEAT_WEEKLY && form->days != was->days)
		return 1;
	if (form->kind == CAL_REPEAT_MONTHLY_WEEKDAY && form->last != was->last)
		return 1;

	return 0;
}

/* Writes a repeat as a rule counting from a day. */
static void
editor_form_text(
	const struct cal_repeat_form *form,
	const struct cal_date *anchor,
	char *text,
	size_t size)
{
	unsigned days;
	size_t used;
	int first;
	int nth;
	int i;

	/* How often. */
	used = (size_t)snprintf(text, size, "FREQ=%s", editor_freqs[form->kind]);
	if (form->interval > 1)
		used += (size_t)snprintf(text + used, size - used, ";INTERVAL=%d", form->interval);

	/* When it stops. */
	if (form->ends == CAL_ENDS_COUNT)
		used += (size_t)snprintf(text + used, size - used, ";COUNT=%d", form->count);
	else if (form->ends == CAL_ENDS_DATE)
		used += (size_t)snprintf(text + used, size - used, ";UNTIL=%04d%02d%02d", form->until.year, form->until.month, form->until.day);

	/* The weekdays of a week, or the place of a weekday in a month. */
	if (form->kind == CAL_REPEAT_WEEKLY) {
		days = form->days != 0U ? form->days : 1U << cal_weekday(anchor);
		first = 1;
		for (i = 0; i < 7; i++) {
			if ((days & (1U << i)) == 0U)
				continue;
			used += (size_t)snprintf(text + used, size - used, "%s%s", first ? ";BYDAY=" : ",", editor_weekday_codes[i]);
			first = 0;
		}
	} else if (form->kind == CAL_REPEAT_MONTHLY_WEEKDAY) {
		nth = (anchor->day - 1) / 7 + 1;
		if (nth > 4 || (form->last && anchor->day + 7 > cal_days_in_month(anchor->year, anchor->month)))
			nth = -1;
		(void)snprintf(text + used, size - used, ";BYDAY=%d%s", nth, editor_weekday_codes[cal_weekday(anchor)]);
	}
}

/* Puts a new title and place into the values, saying which changed. */
static int
editor_words(
	struct cal_view *view,
	struct ce_event *values,
	unsigned *fields,
	uint64_t now_us)
{
	const char *title;
	int error;

	/* The title; none written takes the calendar's. */
	error = 0;
	if (editor_is_new(view) || strcmp(view->edit_title.text, view->edit_title_was) != 0) {
		title = view->edit_title.length != 0U ? view->edit_title.text : editor_title(view->edit.list);
		error = ce_event_text(&values->title, title);
		*fields |= CE_F_TITLE;
	}

	/* The place. */
	if (error == 0 && strcmp(view->edit_place.text, view->edit_place_was) != 0) {
		error = ce_event_text(&values->place, view->edit_place.text);
		*fields |= CE_F_PLACE;
	}
	if (error != 0) {
		editor_refused(view, error, now_us);
		return error;
	}

	/* Succeeded: the words are in. */
	return 0;
}

/*
 * Puts the details typed into the values: the area's, with the words that
 * did not fit in it after them.  Words cut when read are not written.
 */
static int
editor_notes(
	struct cal_view *view,
	struct ce_event *values,
	unsigned *fields,
	uint64_t now_us)
{
	const char *old;
	char *joined;
	size_t shown;
	size_t rest;
	int error;

	if (!editor_is_new(view) && !view->edit_text_changed)
		return 0;
	if (!editor_is_new(view) && (values->marks & CE_NOTES_CUT) != 0U) {
		editor_refused(view, EMSGSIZE, now_us);
		return EMSGSIZE;
	}

	/* The area's words, and those not shown. */
	old = view->edit_values->notes;
	joined = NULL;
	if (view->edit_text_rest == 0U || old == NULL) {
		error = 0;
		if (strcmp(view->edit_text.text, old != NULL ? old : "") != 0)
			error = ce_event_text(&values->notes, view->edit_text.text);
		else
			return 0;
	} else {
		shown = view->edit_text.length;
		rest = strlen(old + view->edit_text_rest);
		joined = malloc(shown + rest + 1U);
		error = joined == NULL ? ENOMEM : 0;
		if (error == 0) {
			memcpy(joined, view->edit_text.text, shown);
			memcpy(joined + shown, old + view->edit_text_rest, rest + 1U);
			error = strlen(joined) > CE_NOTES_MAX ? EMSGSIZE : ce_event_text(&values->notes, joined);
		}
		free(joined);
	}
	if (error != 0) {
		editor_refused(view, error, now_us);
		return error;
	}
	*fields |= CE_F_NOTES;

	/* Succeeded: the details are in. */
	return 0;
}

/*
 * Keeps the values: a new event with its repeat in a file of its own, or
 * the changes of the fields said into the series of the one opened, as far
 * as the reach (with no change but the calendar, the file moves).  *kept is
 * its index, or the later series' when the series was parted.
 */
static int
editor_keep(
	struct cal_view *view,
	struct ce_event *values,
	unsigned fields,
	const char *rule,
	unsigned reach,
	long *kept)
{
	const struct cal_item *items;
	struct ce_group *group;
	struct ce_group *changed;
	struct ce_group *made;
	struct ce_edit edit;
	unsigned was;
	char uid[96];
	size_t count;
	int error;

	items = cal_items(&count);
	changed = NULL;
	made = NULL;
	edit.event = values;
	edit.fields = fields;
	edit.rule = rule;

	/* A new event, with its repeat.  Every write is the next change after a deletion. */
	if (editor_is_new(view)) {
		cal_view_undo_commit(view);
		group = ce_group_new();
		if (group == NULL)
			return ENOMEM;
		ce_event_free(group->master);
		group->master = NULL;
		error = ce_event_copy(values, &group->master);
		if (error == 0) {
			cal_store_uid(uid, sizeof(uid));
			error = ce_event_text(&group->master->uid, uid);
		}
		if (error == 0 && (fields & CE_F_RULE) != 0U && rule[0] != '\0') {
			edit.fields = CE_F_RULE;
			error = ce_group_change(group, CE_REACH_ALL, NULL, &edit, NULL, &changed, &made);
		}
		if (error == 0)
			error = cal_store_put(-1, view->edit.list, changed != NULL ? changed : group, kept);
		ce_group_free(group);
		ce_group_free(changed);
		ce_group_free(made);
		return error;
	}

	/* Nothing changed: nothing to write. */
	was = items[view->edit_index].list;
	if (fields == 0U && was == view->edit.list)
		return 0;

	/* Changes to the series or event, as far as they reach. */
	cal_view_undo_commit(view);
	error = 0;
	cal_store_uid(uid, sizeof(uid));
	if (fields != 0U)
		error = ce_group_change(cal_store_group(view->edit_index), reach, view->edit_name, &edit, uid, &changed, &made);
	if (error == 0 && made != NULL) {
		/* Two series: the later in a file of its own, moved if its calendar changed. */
		error = cal_store_part(view->edit_index, changed, made, kept);
		if (error == 0 && was != view->edit.list)
			error = cal_store_put(*kept, view->edit.list, NULL, kept);
	} else if (error == 0) {
		/* One turn alone keeps the event's calendar. */
		error = cal_store_put(view->edit_index, reach == CE_REACH_ONE ? was : view->edit.list, changed, kept);
	}
	ce_group_free(changed);
	ce_group_free(made);
	return error;
}

/* Makes a wish of the values as written and waits for the feed; nothing changed closes at once. */
static void
editor_send(
	struct cal_view *view,
	const struct ce_event *values,
	unsigned fields,
	const char *rule,
	unsigned reach,
	const struct cal_date *date,
	uint64_t now_us)
{
	struct cal_wish *wish;
	unsigned kind;
	int new_event;
	int error;

	new_event = editor_is_new(view);
	if (!new_event && fields == 0U) {
		view->editing = 0;
		cal_view_notice(view, kl_tr("Event saved."), now_us);
		return;
	}

	/* The new values; a new event's times in the system's zone. */
	kind = new_event ? CAL_WISH_CREATE : CAL_WISH_EDIT;
	wish = editor_wish_of(view, kind, reach);
	error = wish == NULL ? ENOMEM : 0;
	if (error == 0)
		error = ce_event_copy(values, &wish->event);
	if (error != 0) {
		cal_wish_free(wish);
		editor_refused(view, error, now_us);
		return;
	}
	if (new_event)
		editor_system_zone(wish->event);
	wish->fields = fields;
	(void)snprintf(wish->rule, sizeof(wish->rule), "%s", rule);
	editor_wait(view, wish, date);
	cal_log("EVENT wish kind=%u reach=%u fields=%u", kind, reach, fields);
}

/* A wish of the event opened, with the event as it was opened unless new; NULL without memory. */
static struct cal_wish *
editor_wish_of(
	const struct cal_view *view,
	unsigned kind,
	unsigned reach)
{
	struct cal_wish *wish;
	int error;

	wish = cal_wish_new();
	if (wish == NULL)
		return NULL;
	wish->kind = kind;
	wish->reach = reach;
	(void)snprintf(wish->calendar, sizeof(wish->calendar), "%s", view->edit_calendar);
	(void)snprintf(wish->name, sizeof(wish->name), "%s", view->edit_name);
	if (kind == CAL_WISH_CREATE)
		return wish;
	wish->tell = view->edit_tell;

	wish->key = strdup(view->edit_key);
	error = ce_group_copy(view->edit_group, &wish->group);
	if (view->edit_etag != NULL)
		wish->etag = strdup(view->edit_etag);
	if (wish->key == NULL || error != 0 || (view->edit_etag != NULL && wish->etag == NULL)) {
		cal_wish_free(wish);
		return NULL;
	}

	return wish;
}

/* Keeps a wish for the window to take, and waits for its answer on the event's page. */
static void
editor_wait(
	struct cal_view *view,
	struct cal_wish *wish,
	const struct cal_date *date)
{
	/* A new change after a deletion held. */
	cal_view_undo_commit(view);
	cal_wish_free(view->edit_wish);
	view->edit_wish = wish;
	view->edit_wish_kind = wish->kind;
	view->edit_wish_date = *date;
	view->edit_waits = 1;
	view->edit_confirm = CAL_ASK_NONE;
	if (view->edit_page == CAL_PAGE_ASK)
		view->edit_page = CAL_PAGE_MAIN;
	view->again = 1;
}

/* Puts a new account event's times in the system's zone; where it has no name, at the same moment of UTC. */
static void
editor_system_zone(
	struct ce_event *event)
{
	struct ce_when *when;
	const struct ce_zone *zone;
	const char *name;
	int64_t instant;
	int east;
	int i;

	for (i = 0; i < 2; i++) {
		when = i == 0 ? &event->start : &event->end;
		if (when->all_day || when->zone != NULL || when->zone_name[0] != '\0')
			continue;
		zone = ce_zone_system();
		name = ce_zone_name(zone);
		if (name[0] == '\0') {
			instant = ce_zone_instant(zone, &when->clock, NULL);
			zone = ce_zone_utc();
			ce_zone_clock(zone, instant, &when->clock, &east);
			name = ce_zone_name(zone);
		}
		when->zone = zone;
		(void)snprintf(when->zone_name, sizeof(when->zone_name), "%s", name);
		when->instant = CE_NO_INSTANT;
	}
}

/* Draws a field's text where it cannot be written. */
static void
editor_words_only(
	const struct kl_style *style,
	const struct kl_rect *rect,
	const char *text)
{
	kl_canvas_round_border(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, 8.0f, 1.0f, style->theme->row_separator);
	(void)kl_text_draw_fit(style->text, style->canvas, rect->x + 10, rect->y + 21, text, 13U, 0, rect->width - 20, style->theme->text_secondary);
}

/* Draws details that cannot be written, in lines cut at a space where one is, as far as their room goes. */
static void
editor_paragraph(
	const struct kl_style *style,
	const struct kl_rect *rect,
	const char *text)
{
	kl_canvas_round_border(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, 8.0f, 1.0f, style->theme->row_separator);
	kl_canvas_clip_push(style->canvas, rect);
	(void)editor_wrap(style, rect->x + 10, rect->y + 20, rect->width - 20, rect->y + rect->height, text, 13U, style->theme->text_secondary);
	kl_canvas_clip_pop(style->canvas);
}

/* The web page of an account's event whose attachments or meeting are only there; NULL without one that may be opened. */
static const char *
editor_link(
	const struct cal_view *view)
{
	const struct ce_event *master;
	const char *link;
	unsigned more;
	size_t at;
	int order;

	if (!view->edit_foreign || view->edit_values == NULL || view->edit_group == NULL)
		return NULL;
	master = view->edit_group->master;
	more = view->edit_values->more | master->more;
	if ((more & (CE_MORE_ATTACHMENTS | CE_MORE_ONLINE)) == 0U)
		return NULL;
	link = view->edit_values->link;
	if (link == NULL || link[0] == '\0')
		link = master->link;
	if (link == NULL)
		return NULL;

	/* Only a secure web page, with nothing a command line could take apart. */
	order = strncmp(link, "https://", 8U);
	if (order != 0 || link[8] == '\0' || link[8] == '/')
		return NULL;
	for (at = 0U; link[at] != '\0'; at++) {
		if ((unsigned char)link[at] <= 0x20U || link[at] == 0x7f)
			return NULL;
	}

	return link;
}

/* Draws the row that opens the event's web page, and what is there; returns where the content ends. */
static int
editor_web_rows(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y,
	int top,
	uint64_t now_us)
{
	struct kl_rect row;
	int clicked;

	row.x = area->x + 4;
	row.y = y;
	row.width = area->width - 8;
	row.height = CAL_EDIT_ROW - 2;
	clicked = kl_button(ui, style, CAL_ID_EDIT_WEB, &row, kl_tr("Open on the Web"), 0U);
	editor_reveal(view, ui, CAL_ID_EDIT_WEB, &row, top, now_us);
	if (clicked)
		view->edit_link_asked = 1;
	y = editor_wrap(style, area->x + 6, y + CAL_EDIT_ROW + 12, area->width - 12, y + CAL_EDIT_WEB_ROOM, kl_tr("Attachments and online meetings open there."), 11U, style->theme->text_secondary);

	return y;
}

/* Says why a change could not be kept, and opens the page where it may be fixed. */
static void
editor_refused(
	struct cal_view *view,
	int error,
	uint64_t now_us)
{
	/* Some errors of an account's event say what only an account can have. */
	if (view->edit_calendar[0] != '\0' && error == ENOENT) {
		cal_view_notice(view, kl_tr("This account was removed."), now_us);
		return;
	}
	if (view->edit_calendar[0] != '\0' && error == EACCES)
		error = ENOTSUP;

	switch (error) {
	case ENOTSUP:
		cal_view_notice(view, kl_tr("This event cannot be changed that way here."), now_us);
		break;
	case ESTALE:
		cal_model_rescan();
		cal_view_notice(view, kl_tr("This event was changed elsewhere. Open it again."), now_us);
		break;
	case ENOSPC:
		cal_view_notice(view, kl_tr("There is no room left to keep the event."), now_us);
		break;
	case EMSGSIZE:
		cal_view_notice(view, kl_tr("The details are too long to keep."), now_us);
		break;
	case EDOM:
		cal_view_notice(view, kl_tr("Choose the weekdays again."), now_us);
		view->edit_page = CAL_PAGE_REPEAT;
		view->edit_top = 1;
		view->again = 1;
		break;
	default:
		cal_view_notice(view, kl_tr("The event could not be kept."), now_us);
		break;
	}
}

/* Asks for a field to take the keyboard in the next frame. */
static void
editor_focus(
	struct cal_view *view,
	uint32_t id)
{
	view->edit_focus = id;
	view->edit_shown = 0U;
	view->again = 1;
}

/* The field of an id, or NULL. */
static struct kl_field *
editor_field_of(
	struct cal_view *view,
	uint32_t id)
{
	switch (id) {
	case CAL_ID_EDIT_TITLE:
		return &view->edit_title;
	case CAL_ID_EDIT_DATE:
		return &view->edit_date;
	case CAL_ID_EDIT_START:
		return &view->edit_start;
	case CAL_ID_EDIT_END_DATE:
		return &view->edit_end_date;
	case CAL_ID_EDIT_END:
		return &view->edit_end;
	case CAL_ID_EDIT_INTERVAL:
		return &view->edit_interval;
	case CAL_ID_EDIT_UNTIL:
		return &view->edit_until;
	case CAL_ID_EDIT_TIMES:
		return &view->edit_times;
	default:
		return NULL;
	}
}

/* Deletes the item of the editor, or the turns the reach says, and closes the editor. */
static void
editor_delete(
	struct cal_view *view,
	struct kl_ui *ui,
	unsigned reach,
	uint64_t now_us)
{
	struct ce_group *left;
	long index;
	struct cal_wish *wish;
	int error;

	/* Nothing more while the wish before waits. */
	if (view->edit_waits)
		return;

	/* An account's event is removed by the feed, once who is told is agreed to. */
	if (view->edit_foreign) {
		if ((view->edit_agreed & CAL_AGREED_TELL) == 0U) {
			cal_tell_of(view->edit_group, reach, view->edit_name, 1, 0U, &view->edit_question);
			if (view->edit_question.what != CAL_TELL_NONE) {
				view->edit_reach = reach;
				editor_ask(view, ui, CAL_ASK_TELL);
				return;
			}
		}
		wish = editor_wish_of(view, CAL_WISH_REMOVE, reach);
		if (wish == NULL) {
			cal_view_notice(view, kl_tr("It could not be deleted."), now_us);
			return;
		}

		/* A single event or a whole series is held for a while, so that it may be taken back; turns are sent at once. */
		if (reach != CE_REACH_ALL) {
			editor_wait(view, wish, &view->edit.date);
			return;
		}
		cal_view_undo_hold(view, wish, now_us);
		view->editing = 0;
		view->edit_confirm = CAL_ASK_NONE;
		view->edit_page = CAL_PAGE_MAIN;
		cal_log("EVENT delete held reach=%u", reach);
		return;
	}

	/* The item the editor opened, unless it was changed elsewhere. */
	index = editor_resolve(view, now_us);
	if (index < 0)
		return;
	view->edit_index = index;

	/* Removed: some turns written out of the series, or the whole.  It is the next change after a deletion. */
	cal_view_undo_commit(view);
	left = NULL;
	error = 0;
	if (reach != CE_REACH_ALL)
		error = ce_group_remove(cal_store_group(view->edit_index), reach, view->edit_name, &left);
	if (error == 0 && left != NULL)
		error = cal_store_delete_turns(view->edit_index, left);
	else if (error == 0)
		error = cal_store_delete(view->edit_index);
	ce_group_free(left);
	cal_log("EVENT deleted index=%ld error=%d", view->edit_index, error);
	if (error == ESTALE) {
		cal_model_rescan();
		cal_view_notice(view, kl_tr("This event was changed elsewhere. Open it again."), now_us);
		return;
	}
	if (error != 0) {
		view->edit_confirm = CAL_ASK_NONE;
		view->edit_page = CAL_PAGE_MAIN;
		view->again = 1;
		cal_view_notice(view, kl_tr("It could not be deleted."), now_us);
		return;
	}

	/* The editor closes, and the deletion may be taken back for a while. */
	view->editing = 0;
	view->edit_index = -1;
	cal_view_undo_offer(view, now_us);
}

/* Reads a date "YYYY-MM-DD" of a day there is, in the years the editor takes; EINVAL for anything else. */
static int
editor_parse_date(
	const char *text,
	struct cal_date *date)
{
	int year;
	int month;
	int day;
	int days;
	int i;

	/* Ten characters: digits with a '-' after the year and after the month. */
	for (i = 0; i < 10; i++) {
		if (i == 4 || i == 7) {
			if (text[i] != '-')
				return EINVAL;
		} else if (text[i] < '0' || text[i] > '9') {
			return EINVAL;
		}
	}
	if (text[10] != '\0')
		return EINVAL;

	/* Their values. */
	year = (text[0] - '0') * 1000 + (text[1] - '0') * 100 + (text[2] - '0') * 10 + (text[3] - '0');
	month = (text[5] - '0') * 10 + (text[6] - '0');
	day = (text[8] - '0') * 10 + (text[9] - '0');
	if (year < CAL_EDIT_YEAR_FIRST || year > CAL_EDIT_YEAR_LAST || month < 1 || month > 12)
		return EINVAL;
	days = cal_days_in_month(year, month);
	if (day < 1 || day > days)
		return EINVAL;

	/* Succeeded: the day. */
	date->year = year;
	date->month = month;
	date->day = day;
	return 0;
}

/*
 * Reads the day of a date field: the day filled while the field is as it
 * was filled (another program's may be outside the years the editor takes),
 * else the day written, within those years; EINVAL for anything else.
 */
static int
editor_field_date(
	const struct kl_field *field,
	const struct cal_date *filled,
	struct cal_date *date)
{
	char text[32];
	int same;
	int error;

	/* Left as it was filled. */
	(void)snprintf(text, sizeof(text), "%04d-%02d-%02d", filled->year, filled->month, filled->day);
	same = strcmp(field->text, text);
	if (same == 0) {
		*date = *filled;
		return 0;
	}

	/* A day written over it. */
	error = editor_parse_date(field->text, date);
	if (error != 0)
		return error;

	/* Succeeded: the day written. */
	return 0;
}

/* Writes a day into a date field. */
static void
editor_set_date(
	struct kl_field *field,
	const struct cal_date *date)
{
	char text[32];

	(void)snprintf(text, sizeof(text), "%04d-%02d-%02d", date->year, date->month, date->day);
	kl_field_set(field, text);
}

/* Writes a minute of the day into a time field. */
static void
editor_set_time(
	struct kl_field *field,
	int minute)
{
	char text[16];

	(void)snprintf(text, sizeof(text), "%02d:%02d", minute / 60, minute % 60);
	kl_field_set(field, text);
}

/* Reads a time "H:MM" or "HH:MM" as minutes of the day; EINVAL for anything else. */
static int
editor_parse_minute(
	const char *text,
	int *minute)
{
	int hour;
	int minutes;
	int read;

	/* The hour and the minutes. */
	read = sscanf(text, "%d:%d", &hour, &minutes);
	if (read != 2)
		return EINVAL;
	if (hour < 0 || hour > 23 || minutes < 0 || minutes > 59)
		return EINVAL;

	/* Succeeded: the minutes of the day. */
	*minute = hour * 60 + minutes;
	return 0;
}

/* Reads a whole number from 1 to the most; EINVAL for anything else. */
static int
editor_parse_number(
	const char *text,
	int most,
	int *number)
{
	int value;
	size_t i;

	value = 0;
	for (i = 0; text[i] != '\0'; i++) {
		if (text[i] < '0' || text[i] > '9' || value > most)
			return EINVAL;
		value = value * 10 + (text[i] - '0');
	}
	if (i == 0U || value < 1 || value > most)
		return EINVAL;

	/* Succeeded: the number. */
	*number = value;
	return 0;
}

/* The letter on a weekday's button (0 is Sunday). */
static const char *
editor_weekday_letter(
	int weekday)
{
	switch (weekday) {
	case 0:
		return kl_trc("Sunday", "S");
	case 1:
		return kl_trc("Monday", "M");
	case 2:
		return kl_trc("Tuesday", "T");
	case 3:
		return kl_trc("Wednesday", "W");
	case 4:
		return kl_trc("Thursday", "T");
	case 5:
		return kl_trc("Friday", "F");
	default:
		return kl_trc("Saturday", "S");
	}
}

/* The width of a button of the editor: its words, and no narrower than the others. */
static int
editor_button_width(
	const struct kl_style *style,
	const char *label)
{
	int width;

	/* A label whose margins still leave room keeps the usual width. */
	width = kl_button_width(style, label);
	if (width <= 72 + 16)
		width = 72;

	/* The width of the button. */
	return width;
}

/*
 * The height of the buttons under the event: two rows where Delete, Cancel
 * and Save do not fit side by side in the language's words, one otherwise.
 */
static int
editor_buttons_height(
	const struct cal_view *view,
	const struct kl_style *style,
	const struct kl_rect *area)
{
	int width;

	if (editor_is_new(view) || (view->edit_may & CE_CAN_DELETE) == 0U)
		return CAL_EDIT_BUTTONS;
	width = editor_button_width(style, kl_tr("Delete")) + editor_button_width(style, kl_tr("Cancel")) + editor_button_width(style, kl_tr("Save"));
	if (width + 12 <= area->width - 8)
		return CAL_EDIT_BUTTONS;

	/* Succeeded: Delete takes the row above. */
	return 2 * CAL_EDIT_BUTTONS + 6;
}

/* The words for a repeat on the nth weekday of a month (5: the last), {1} being the weekday. */
static const char *
editor_ordinal_words(
	int nth)
{
	switch (nth) {
	case 1:
		return kl_tr("Every month on the first {1}");
	case 2:
		return kl_tr("Every month on the second {1}");
	case 3:
		return kl_tr("Every month on the third {1}");
	case 4:
		return kl_tr("Every month on the fourth {1}");
	default:
		return kl_tr("Every month on the last {1}");
	}
}

/* The words for a repeat the pages cannot show. */
static const char *
editor_special_words(
	unsigned frequency)
{
	switch (frequency) {
	case CE_FREQ_DAILY:
		return kl_tr("A special daily repeat");
	case CE_FREQ_WEEKLY:
		return kl_tr("A special weekly repeat");
	case CE_FREQ_MONTHLY:
		return kl_tr("A special monthly repeat");
	case CE_FREQ_YEARLY:
		return kl_tr("A special yearly repeat");
	default:
		return kl_tr("A special repeat");
	}
}
