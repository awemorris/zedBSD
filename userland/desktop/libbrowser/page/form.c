/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Forms: typing into the focused text control, the
 * activation of buttons, checkboxes and radio buttons, and a form's
 * submission.
 *
 * A text control takes the characters a key types, and Backspace and
 * Delete edit at its caret; the arrows, Home and End move the caret, and
 * with Shift held select.  The page hears of each edit first (beforeinput,
 * then textInput with a text that goes in), can cancel it, and can change
 * anything meanwhile, so the element, its value and its caret are read
 * again after each event; a change then fires input.  The activation of a
 * submit button, or the implicit submission of a text field, hands the form
 * to the script side of the form's window, which fires the events, gathers
 * the entries and navigates (a form's submission is done there, in one
 * place, for the click, for submit() and for requestSubmit()).
 *
 * A press of the main button or a tap in a text control places its caret,
 * and the drag after it selects: by characters, by words after a double
 * click, by the field or the textarea's paragraph after a triple one; with
 * Shift the press extends the selection.  A read-only control is selected in
 * too.  A drag held outside the control goes on by itself, which scrolls it.
 * The page hears of the changes (selectionchange, and select at the
 * release of what the drag selected).  A selection a script makes, or an
 * input method that starts composing, ends the drag.
 *
 * A slider (input type=range) takes the value under a press of the main
 * button and follows its drag, and the arrows, Page Up, Page Down, Home
 * and End move it while it has the focus; each new value fires input, and
 * change fires after a key and when the press is let go.  A finger does the
 * same once it goes along the slider; one that goes across it is the page's
 * scroll (page_touch_action).
 *
 * An input method composes text in a text field or a textarea (not a
 * password field): the text being composed stands in the value, in place of
 * what was selected, and is shown underlined; the text it commits takes its
 * place, after the bytes it asks to delete around the caret.  The page hears
 * compositionstart, then for each text compositionupdate, beforeinput and
 * input (and textInput for the last one), and compositionend once the
 * composition ends.  The undo keeps a whole composition as one edit, recorded
 * when it ends.
 */

#include "page/page.h"
#include "text/emoji.h"
#include "userland/desktop/artwork/compose.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most characters a field takes when maxlength says nothing: what a script can read as one string. */
#define FORM_LENGTH_MAX		VM_STRING_LENGTH_MAX

/* How near the top or the bottom of a list box the pointer of a drag scrolls it, and how far past the pointer it shows (pixels). */
#define FORM_LIST_BELT 20

/* How near a slider's thumb is held by a tick (CSS pixels), and the most ticks looked at. */
#define FORM_RANGE_SNAP		5
#define FORM_RANGE_TICKS	1000

/* How far a finger on a slider goes before its way is known and the value follows it (pixels of the view, the gestures' own slop), and how far apart the points are that tell how a slider lies on the screen (pixels). */
#define FORM_RANGE_SLOP 8
#define FORM_RANGE_PROBE 64

/* How a text goes into a control: typed, pasted or dropped. */
enum form_text {
	FORM_TEXT_TYPED,
	FORM_TEXT_PASTED,
	FORM_TEXT_DROPPED
};

/* The editing a key asks of a text control. */
enum form_edit {
	FORM_EDIT_NONE,
	FORM_EDIT_BACKSPACE,
	FORM_EDIT_DELETE,
	FORM_EDIT_WORD_BACKSPACE,
	FORM_EDIT_WORD_DELETE,
	FORM_EDIT_LINE_BACKSPACE,
	/* The moves of the caret, from FORM_EDIT_LEFT to FORM_EDIT_DOWN. */
	FORM_EDIT_LEFT,
	FORM_EDIT_RIGHT,
	FORM_EDIT_WORD_LEFT,
	FORM_EDIT_WORD_RIGHT,
	FORM_EDIT_HOME,
	FORM_EDIT_END,
	FORM_EDIT_START,
	FORM_EDIT_FINISH,
	FORM_EDIT_UP,
	FORM_EDIT_DOWN,
	/* The moves of a textarea's caret by the lines it shows. */
	FORM_EDIT_PAGE_UP,
	FORM_EDIT_PAGE_DOWN,
	FORM_EDIT_NEWLINE
};

/* The move of its value a key asks of a slider. */
enum form_range_move {
	FORM_RANGE_NONE,
	FORM_RANGE_STEP_DOWN,
	FORM_RANGE_STEP_UP,
	FORM_RANGE_PAGE_DOWN,
	FORM_RANGE_PAGE_UP,
	FORM_RANGE_LOWEST,
	FORM_RANGE_HIGHEST
};

/* A DOM key name that edits, and how. */
struct form_key {
	const char *name;
	int edit;
};

/* A line of a textarea: its place in the text shown, and the part of the value it shows (there: the text has the line). */
struct form_row {
	int there;
	struct layout_text_line line;
	size_t first;
	size_t last;
};

/*
 * The lines of a textarea around its caret, set as the display list sets
 * them, for the keys that move the caret by line.  found is 0 for a textarea
 * that is not drawn; whoever asked for them releases the text shown.
 */
struct form_rows {
	int found;
	int wraps;
	struct layout_tree *tree;
	const struct layout_box *box;
	struct text_font font;
	struct layout_shown shown;
	struct form_row previous;
	struct form_row current;
	struct form_row next;
};

/*
 * Where a point of the document lands in a text control: offset is the
 * boundary of the value nearest it, under the start of the character it is
 * on (the line's last when it is past the line, offset on a line without
 * one), soft_end whether offset is the end of a line that wraps, and outside
 * whether it is out of the content box, to a side of a field or above or
 * below a textarea.
 */
struct form_place {
	size_t offset;
	size_t under;
	int soft_end;
	int outside;
};

/* Where a control's selection stood, against which an edit's selectionchange is decided. */
struct form_selection {
	size_t anchor;
	size_t caret;
	int backward;
};

/*
 * The keys a text control acts on.  The table is constant for the life of
 * the program and ends with a NULL name.
 */
static const struct form_key form_keys[] = {
	{ "Backspace", FORM_EDIT_BACKSPACE },
	{ "Delete", FORM_EDIT_DELETE },
	{ "ArrowLeft", FORM_EDIT_LEFT },
	{ "ArrowRight", FORM_EDIT_RIGHT },
	{ "ArrowUp", FORM_EDIT_UP },
	{ "ArrowDown", FORM_EDIT_DOWN },
	{ "PageUp", FORM_EDIT_PAGE_UP },
	{ "PageDown", FORM_EDIT_PAGE_DOWN },
	{ "Home", FORM_EDIT_HOME },
	{ "End", FORM_EDIT_END },
	{ "Enter", FORM_EDIT_NEWLINE },
	{ NULL, FORM_EDIT_NONE }
};

/*
 * The input types that read as text fields to dom_control_kind but are
 * widgets of their own: nobody types their value, and they do not block
 * implicit submission (as in Chromium).  Lower case, ending with NULL.
 */
static const char *const form_widget_types[] = {
	"color", "file", "date", "month", "week", "time", "datetime-local", NULL
};

static struct dom_element *form_editable(struct page *page);
static int form_secret(const struct dom_element *element);
static int form_row_hidden(struct page *page, const struct dom_element *element);
static int form_move_page(struct page *page, struct dom_element *element, int edit, int extend);
static int form_typing(const char *text);
static int form_list_box_key(struct page *page, struct dom_element *select, const char *key, const char *text, long rows, unsigned modifiers, int *handled);
static int form_list_bar_at(struct page *page, struct dom_element *select, int point_x, int point_y, const struct layout_box **out_box, struct layout_list_bar *bar, layout_unit *out_x, layout_unit *out_y);
static int form_is_text(int kind);
static int form_widget(const struct dom_element *element);
static int form_number(const struct dom_element *element);
static void form_number_keep(const struct wb_units *value, size_t caret, struct wb_units *typed);
static void form_number_step_place(double number, double base, double step, double *index, int *aligned);
static int form_number_decimals(double number, int *decimals);
static int form_number_step_value(const struct dom_element *element, const struct wb_units *value, int up, struct wb_units *out, int *moved);
static int form_number_step(struct page *page, struct dom_element *element, int up);
static int form_edit_of(const char *key, unsigned modifiers);
static const char *form_removal(int edit);
static int form_type(struct page *page, struct dom_element *element, const struct wb_units *text);
static int form_paste(struct page *page, struct dom_element *element, const struct wb_units *text, int how);
static int form_new_line(struct page *page, struct dom_element *element);
static int form_offer(struct page *page, struct dom_element *element, const struct wb_units *text, int *refused);
static int form_insert(struct page *page, struct dom_element *element, const struct wb_units *text, int how);
static int form_fit(struct dom_element *element, const struct wb_units *value, size_t start, size_t end, struct wb_units *typed);
static int form_splice(struct dom_element *element, struct wb_units *value, size_t start, size_t end, const uint16_t *data, size_t length);
static int form_exec_insert_chunk(struct page *page, struct dom_element *element, const uint16_t *data, size_t length, const char *break_type);
static int form_collect_fragment_text(const struct dom_node *root, struct wb_units *out);
static int form_edit_key(struct page *page, struct dom_element *element, const char *key, const char *text, unsigned modifiers, int edit, int *handled);
static int form_move(struct page *page, struct dom_element *element, int edit, int extend);
static int form_turned(struct page *page, struct dom_element *element, const struct wb_units *value, int edit);
static size_t form_move_in_value(const struct dom_control *control, const struct wb_units *value, int kind, int edit, int extend);
static int form_move_in_lines(struct page *page, struct dom_element *element, int edit, const struct wb_units *value, size_t *target, int *line_end, int32_t *goal, int *vertical);
static int form_rows_of(struct page *page, struct dom_element *element, const struct wb_units *value, struct form_rows *rows);
static int form_row_set(struct dom_element *element, const struct form_rows *rows, const struct form_row *row, struct layout_units_line *ordered, layout_unit *lead);
static int form_caret_column(struct dom_element *element, const struct form_rows *rows, size_t caret, layout_unit *column);
static int form_row_near(struct dom_element *element, const struct form_rows *rows, const struct form_row *row, const struct wb_units *value, layout_unit column, size_t *offset);
static int form_caret_tell(struct page *page, struct dom_element *element, unsigned what);
static int form_select_all(struct page *page, struct dom_element *element);
static int form_compose(struct page *page, struct dom_element *element, const char *text, int begin, int cursor);
static int form_compose_update(struct page *page, struct dom_element *element, const struct wb_units *composed, size_t begin_units, size_t cursor_units);
static int form_compose_start(struct page *page, struct dom_element *element);
static int form_compose_told(struct page *page, struct dom_element *element, const struct wb_units *text);
static int form_compose_over(struct page *page, struct dom_element *element);
static int form_compose_goes(struct page *page, const struct dom_element *element);
static int form_compose_range(struct dom_element *element, size_t *start, size_t *end, int *found);
static int form_compose_select(struct page *page, struct dom_element *element);
static int form_compose_put(struct page *page, struct dom_element *element, const uint16_t *data, size_t length);
static int form_compose_note(struct page *page, struct dom_element *element);
static int form_compose_fit(struct dom_element *element, const struct wb_units *text, struct wb_units *fit, size_t *start, size_t *end, int *found);
static int form_compose_commit(struct page *page, struct dom_element *element, const struct wb_units *text);
static int form_compose_enter(struct page *page, struct dom_element *element, const struct wb_units *text);
static int form_compose_cut_short(struct dom_element *element, struct wb_units *composed, int *cut);
static int form_cut(struct page *page, struct dom_element *element, int script);
static int form_commit(struct page *page, struct dom_element *element, const char *text, uint32_t before, uint32_t after);
static int form_commit_text(struct page *page, struct dom_element *element, const char *text, uint32_t before, uint32_t after);
static int form_remove_around(struct page *page, struct dom_element *element, uint32_t before, uint32_t after);
static int form_compose_finish(struct page *page, struct dom_element *element);
static int form_edit(struct page *page, struct dom_element *element, int edit);
static int form_before(struct page *page, struct dom_element *element, const char *input_type, const struct wb_units *data, int composing, int *canceled);
static int form_changed(struct page *page, struct dom_element *element, const char *input_type, const uint16_t *data, size_t length, int composing, const struct form_selection *stood);
static void form_selection_note(const struct dom_element *element, struct form_selection *selection);
static int form_reachable(struct page *page, const struct dom_element *element);
static int form_types(const struct dom_element *element);
static int form_holds_text(const struct dom_element *element);
static int form_keeps_focus(struct page *page, const struct dom_element *element);
static size_t form_step_back(const struct wb_units *units, size_t offset);
static size_t form_step_on(const struct wb_units *units, size_t offset);
static size_t form_erase_back(const struct wb_units *units, size_t offset);
static size_t form_limit(const struct dom_element *element);
static struct dom_element *form_default_button(struct dom_element *form, int enabled);
static int form_blocks_submission(const struct dom_element *element);
static int form_blocking_fields(struct dom_element *form);
static int form_disabled(const struct dom_element *element);
static int form_toggle(struct page *page, struct dom_element *element);
static int form_mode_purpose(const struct dom_element *element, int *purpose);
static const struct dom_node *form_next(const struct dom_node *node, const struct dom_node *root);
static int form_equal_folded(const struct vm_string *string, const char *ascii);
static int form_delete_around(struct page *page, struct dom_element *element, uint32_t before, uint32_t after, int *changed);
static int form_cut_selection(struct page *page, struct dom_element *element, int kind, int *changed);
static int form_replace(struct page *page, struct dom_element *element, int kind, struct wb_units *value, size_t start, size_t end, const uint16_t *data, size_t length);
static void form_collapse_unmoved(struct dom_control *control, size_t caret);
static int form_drawn(struct page *page, const struct dom_element *element);
static int form_undo_kind(int edit);
static size_t form_utf8_length(const struct wb_units *units, size_t start, size_t end);
static int form_line_at(const struct layout_tree *tree, const struct css_style *style, layout_unit room, const struct layout_shown *shown, layout_unit target, layout_unit line, struct layout_text_line *found_row, int *wraps, size_t *first, size_t *last);
static int form_offset_near(const struct layout_units_line *line, const struct layout_shown *shown, const struct wb_units *value, int kind, size_t first, size_t last, layout_unit target, size_t *best, size_t *under);
static int form_place_of(struct page *page, struct dom_element *element, int x, int y, struct form_place *place, int *found);
static int form_text_follow(struct page *page);
static int form_text_extend(struct page *page, const struct wb_units *value, const struct form_place *place);
static int form_text_taken(const struct page *page, const struct dom_control *control);
static void form_text_range(const struct dom_element *element, enum page_text_unit unit, const struct wb_units *value, const struct form_place *place, size_t *start, size_t *end);
static int form_paint_selection(struct paint_list *list, const struct layout_tree *tree, struct dom_element *element);
static int form_paint_selected_line(struct paint_list *list, const struct dom_control *control, const struct layout_box *box, const struct layout_text_lines *lines, const struct layout_text_line *row, int rtl, size_t start, size_t end, layout_unit top, layout_unit space);
static int form_paint_highlight(struct paint_list *list, const struct dom_control *control, const struct layout_box *box, layout_unit left, layout_unit right, layout_unit top);
static void form_textarea_reveal(struct page *page, struct dom_element *element);
static int form_range_move_of(struct page *page, const struct dom_element *element, const char *key);
static int form_range_step(struct page *page, struct dom_element *element, int move, int *changed);
static int form_range_ready(struct page *page, const struct dom_element *element);
static int form_range_upright(struct page *page, const struct dom_element *element, int x, int y);
static int form_range_point(struct page *page, struct dom_element *element, const struct page_pointer *pointer, int pressed);
static int form_range_value(struct dom_element *element, struct wb_units *units, double *value);
static int form_range_set(struct page *page, struct dom_element *element, double value, int pending, int *changed);
static int form_range_snap(struct dom_element *element, const struct layout_box *box, const struct layout_range *range_box, double along, double *ratio);

/*
 * What is selected in a text control, as UTF-16 into units, which it
 * initializes (the caller releases it on either outcome).  A password's
 * text is never given: *kept says that the control keeps it to itself.
 */
int
page_control_selection(
	struct dom_element *element,
	struct wb_units *units,
	int *kept)
{
	struct dom_control *control;
	struct wb_units value;
	size_t start;
	size_t end;
	int backward;
	int kind;
	int error;

	/* A password stays in its field. */
	wb_units_init(units);
	*kept = 0;
	kind = dom_control_kind(element);
	if (kind == DOM_CONTROL_PASSWORD) {
		*kept = 1;
		return 0;
	}

	/* Nothing selected. */
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;
	if (control->caret == control->anchor)
		return 0;

	/* The part of the value the selection covers. */
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error == 0) {
		dom_control_selection(control, value.length, &start, &end, &backward);
		if (end > start)
			error = wb_units_append(units, value.data + start, end - start);
	}
	wb_units_release(&value);
	if (error != 0)
		return error;

	/* Succeeded: the text that is selected. */
	return 0;
}

/* Selects all of a text control's value (the caret at its end). */
int
page_control_select_all(
	struct page *page,
	struct dom_element *element)
{
	int holds;
	int error;

	/* The element is kept alive across the page's listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* What an input method was composing goes into the value first, and is selected with it. */
	error = page_compose_commit(page, element);
	holds = form_holds_text(element);
	if (error == 0 && holds)
		error = form_select_all(page, element);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: all is selected. */
	return 0;
}

/*
 * Selects all the options of the list box with the focus: from the first to the last that a person can choose, as a
 * move with Shift does, telling input and change.  One that is not multiple keeps its selection.  *handled says that a
 * list box has the focus, so nothing else is to be selected.
 */
int
page_list_select_all(
	struct page *page,
	int *handled)
{
	struct dom_element *select;
	struct dom_element *first;
	struct dom_element *last;
	int changed;

	/* Only a select shown as rows (a closed one has no selection of its own to extend). */
	*handled = 0;
	select = page_focused_element(page);
	if (select == NULL || !dom_element_is(&select->node, DOM_NS_HTML, DOM_TAG_SELECT) || dom_select_list_rows(select) == 0)
		return 0;
	*handled = 1;

	/* A single one holds one option, and a disabled one cannot be changed. */
	if (dom_attribute_ascii(select, "multiple") == NULL || bind_element_disabled(select))
		return 0;

	/* The ends of the range. */
	first = page_select_step(page, select, NULL, PAGE_SELECT_FIRST);
	last = page_select_step(page, select, NULL, PAGE_SELECT_LAST);
	if (first == NULL || last == NULL)
		return 0;

	/* All between them, which the next keys start from. */
	dom_select_remember(select);
	changed = dom_select_choose(select, last, first, DOM_SELECT_RANGE);
	page->list_anchor = first;
	page->list_end = last;
	if (!changed)
		return 0;

	/* The change is told here: a release of the button tells only what comes after it. */
	dom_select_remember(select);

	/* Reports how telling the change ended. */
	return page_select_changed(page, select);
}

/*
 * Selects what the keyboard's focus selects when Tab reaches a text
 * control: all of a field's value (a read-only one's too), while a textarea
 * keeps the selection it had when the focus left it, at first its start.
 * A disabled control is left alone.
 */
int
page_text_enter(
	struct page *page)
{
	struct dom_element *element;
	int holds;
	int disabled;
	int kind;
	int error;

	/* Only a text control with the focus has a selection. */
	element = page_focused_element(page);
	if (element == NULL)
		return 0;
	holds = form_holds_text(element);
	if (!holds)
		return 0;
	disabled = form_disabled(element);
	if (disabled)
		return 0;

	/* A textarea's selection stays where it was, which the page paints again. */
	kind = dom_control_kind(element);
	if (kind == DOM_CONTROL_TEXTAREA) {
		page->focus_generation++;
		return 0;
	}

	/* A field's value is all selected. */
	error = page_control_select_all(page, element);
	if (error != 0)
		return error;

	/* Succeeded: the field's value is selected. */
	return 0;
}

/* Takes what is selected out of a text control for a cut: the person's own is told first (beforeinput) and can be canceled; a script's is not. */
int
page_control_cut(
	struct page *page,
	struct dom_element *element,
	int script)
{
	int error;

	/* The element is kept alive across the page's listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* What an input method composed goes into the value first, so that a clause it selected is not all that is cut. */
	error = form_compose_finish(page, element);
	if (error == 0)
		error = form_cut(page, element, script);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the selection is out of the value, or the page kept it. */
	return 0;
}

/*
 * Deletes the selection or one grapheme cluster backward or forward in a text control
 * for execCommand.
 *
 * Finishes any active composition first, skips beforeinput, updates the value
 * and caret, and fires input only when the value changed.  Sets *done to 1 when
 * the control is editable even if the caret was already at the boundary.
 */
int
page_control_delete(
	struct page *page,
	struct dom_element *element,
	int forward,
	int *done)
{
	struct dom_control *control;
	struct wb_units value;
	struct form_selection stood;
	const char *input_type;
	size_t caret;
	size_t start;
	size_t end;
	size_t selected_start;
	size_t selected_end;
	int backward;
	int types;
	int keeps;
	int kind;
	int changed;
	int error;

	/* Refuses disabled or read-only controls. */
	*done = 0;
	types = form_types(element);
	if (!types)
		return 0;

	/* Finishes any active IME composition before deleting. */
	error = form_compose_finish(page, element);
	if (error != 0)
		return error;

	/* Confirms the control still keeps focus and accepts edits after compositionend. */
	keeps = form_keeps_focus(page, element);
	if (!keeps)
		return 0;
	types = form_types(element);
	if (!types)
		return 0;

	/* Reads the current value and caret state. */
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&value);
		return error;
	}

	/* Computes the range to remove: the active selection, or one cluster in the requested direction. */
	caret = control->caret;
	if (caret > value.length)
		caret = value.length;
	start = caret;
	end = caret;
	dom_control_selection(control, value.length, &selected_start, &selected_end, &backward);
	kind = dom_control_kind(element);
	if (selected_end > selected_start) {
		caret = selected_start;
		start = selected_start;
		end = selected_end;
	} else if (!forward) {
		if (kind == DOM_CONTROL_PASSWORD)
			start = form_step_back(&value, start);
		else
			start = form_erase_back(&value, start);
	} else {
		if (kind == DOM_CONTROL_PASSWORD)
			end = form_step_on(&value, end);
		else if (end < value.length)
			end = text_cluster_end(value.data, value.length, end);
	}

	/* Removes the range and updates the control value when non-empty. */
	form_selection_note(element, &stood);
	changed = 0;
	if (end > start) {
		error = form_replace(page, element, forward ? BIND_EDIT_FORWARD : BIND_EDIT_BACKWARD, &value, start, end, NULL, 0);
		changed = 1;
	}
	wb_units_release(&value);
	if (error != 0)
		return error;

	/* A removal that found nothing collapses the caret where it is, and schedules repaint either way. */
	if (!changed)
		form_collapse_unmoved(control, caret);
	page->focus_generation++;
	form_textarea_reveal(page, element);
	*done = 1;

	/* Fires input only when the value actually changed. */
	if (changed) {
		input_type = "deleteContentBackward";
		if (forward)
			input_type = "deleteContentForward";
		error = form_changed(page, element, input_type, NULL, 0, 0, &stood);
		if (error != 0)
			return error;
	}

	/* Succeeded: the control deletion completed. */
	return 0;
}

/*
 * Inserts text into a text control for execCommand('insertText').
 *
 * Finishes any active composition first, skips beforeinput, replaces line
 * breaks with spaces in single-line inputs, splits lines in textareas, respects
 * maxlength, and fires input for each mutating step.
 */
int
page_control_insert_text(
	struct page *page,
	struct dom_element *element,
	const struct wb_units *text,
	int *done)
{
	static const uint16_t line_feed = 0x0aU;
	struct wb_units normalized;
	size_t index;
	size_t segment_start;
	size_t segment_length;
	uint16_t unit;
	int types;
	int keeps;
	int kind;
	int connected;
	int error;

	/* Refuses disabled or read-only controls. */
	*done = 0;
	types = form_types(element);
	if (!types)
		return 0;

	/* Finishes any active IME composition before inserting. */
	error = form_compose_finish(page, element);
	if (error != 0)
		return error;

	/* Confirms the control still keeps focus and accepts edits after compositionend. */
	keeps = form_keeps_focus(page, element);
	if (!keeps)
		return 0;
	types = form_types(element);
	if (!types)
		return 0;

	/* Marks the command as handled for this control. */
	*done = 1;
	kind = dom_control_kind(element);

	/* Handles an empty string: deletes any active selection and fires input with empty string data. */
	if (text == NULL || text->length == 0) {
		error = form_exec_insert_chunk(page, element, NULL, 0, NULL);
		return error;
	}

	/* Single-line inputs replace CR, LF, and CRLF with a single space and insert in one step. */
	if (kind != DOM_CONTROL_TEXTAREA) {
		wb_units_init(&normalized);
		error = 0;
		for (index = 0; index < text->length && normalized.length < FORM_LENGTH_MAX && error == 0; index++) {
			unit = text->data[index];
			if (unit == 0x0dU && index + 1U < text->length && text->data[index + 1U] == 0x0aU)
				continue;
			if (unit == 0x0dU || unit == 0x0aU)
				unit = 0x20U;
			error = wb_units_append(&normalized, &unit, 1);
		}
		if (error == 0)
			error = form_exec_insert_chunk(page, element, normalized.data, normalized.length, NULL);
		wb_units_release(&normalized);
		return error;
	}

	/* Textareas insert each text segment and each newline as separate steps. */
	index = 0;
	while (index < text->length) {
		connected = dom_is_connected(&element->node);
		if (!connected)
			return 0;
		types = form_types(element);
		if (!types)
			return 0;

		/* Scans a contiguous run of non-newline UTF-16 units. */
		segment_start = index;
		while (index < text->length && text->data[index] != 0x0aU && text->data[index] != 0x0dU)
			index++;
		segment_length = index - segment_start;
		if (segment_length > 0) {
			error = form_exec_insert_chunk(page, element, text->data + segment_start, segment_length, NULL);
			if (error != 0)
				return error;
			continue;
		}

		/* Consumes one line break (CRLF counts as one) and inserts LF. */
		if (text->data[index] == 0x0dU && index + 1U < text->length && text->data[index + 1U] == 0x0aU)
			index += 2U;
		else
			index++;
		error = form_exec_insert_chunk(page, element, &line_feed, 1, "insertText");
		if (error != 0)
			return error;
	}

	/* Succeeded: the control text insertion completed. */
	return 0;
}

/*
 * Breaks the line in a text control for execCommand('insertParagraph') and
 * ('insertLineBreak'), input_type being the one its input event tells.
 *
 * Finishes any active composition first and skips beforeinput.  A textarea
 * takes a line break in place of what is selected; a field of one line takes
 * nothing, yet the command is handled.
 */
int
page_control_break(
	struct page *page,
	struct dom_element *element,
	const char *input_type,
	int *done)
{
	static const uint16_t line_feed = 0x0aU;
	int types;
	int keeps;
	int kind;
	int error;

	/* Refuses disabled or read-only controls. */
	*done = 0;
	types = form_types(element);
	if (!types)
		return 0;

	/* Finishes any active IME composition before inserting. */
	error = form_compose_finish(page, element);
	if (error != 0)
		return error;

	/* Confirms the control still keeps focus and accepts edits after compositionend. */
	keeps = form_keeps_focus(page, element);
	if (!keeps)
		return 0;
	types = form_types(element);
	if (!types)
		return 0;

	/* Only a textarea has lines. */
	*done = 1;
	kind = dom_control_kind(element);
	if (kind != DOM_CONTROL_TEXTAREA)
		return 0;

	/* The line break, in place of what is selected. */
	error = form_exec_insert_chunk(page, element, &line_feed, 1, input_type);
	if (error != 0)
		return error;

	/* Succeeded: the textarea holds the line break. */
	return 0;
}

/*
 * Inserts HTML into a text control for execCommand('insertHTML').
 *
 * Parses the HTML in a detached div context, extracts its plain text while
 * skipping <style> subtrees, and delegates insertion to page_control_insert_text.
 */
int
page_control_insert_html(
	struct page *page,
	struct dom_element *element,
	const struct wb_units *html,
	int *done)
{
	struct dom_element *context;
	struct vm_string *tag_name;
	struct html_parser *parser;
	struct dom_element *root;
	struct wb_units text;
	int types;
	int error;

	/* Refuses disabled or read-only controls. */
	*done = 0;
	types = form_types(element);
	if (!types)
		return 0;

	/* Handles empty HTML directly. */
	if (html == NULL || html->length == 0)
		return page_control_insert_text(page, element, html, done);

	/* Parses the HTML fragment in a detached div context. */
	tag_name = vm_atom_from_ascii(page->heap, "div");
	if (tag_name == NULL)
		return ENOMEM;
	context = dom_element_create(element->node.document, DOM_NS_HTML, tag_name, NULL);
	if (context == NULL)
		return ENOMEM;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&context);
	if (error != 0)
		return error;
	error = html_parser_create_fragment(&parser, context, 0);
	if (error != 0) {
		vm_heap_remove_root(page->heap, (struct vm_cell **)&context);
		return error;
	}
	error = html_parser_feed(parser, html->data, html->length);
	if (error == 0)
		error = html_parser_finish(parser);

	/* Extracts text nodes from the parsed fragment, skipping <style> elements. */
	wb_units_init(&text);
	if (error == 0) {
		root = html_parser_fragment_root(parser);
		if (root != NULL)
			error = form_collect_fragment_text(&root->node, &text);
	}
	html_parser_destroy(parser);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&context);
	if (error == 0)
		error = page_control_insert_text(page, element, &text, done);
	wb_units_release(&text);
	if (error != 0)
		return error;

	/* Succeeded: the parsed text was inserted into the control. */
	return 0;
}

/*
 * Pastes text into the focused text control (nothing when none takes
 * typing, or when it is not of the document named): beforeinput and
 * textInput offer the text as it was copied; a field gets a space for each
 * line break.
 */
int
page_control_paste(
	struct page *page,
	const struct dom_document *document,
	const struct wb_units *text)
{
	struct dom_element *element;
	int error;

	/* The control with the focus now (a paste listener may have moved it), in the document the paste was for. */
	element = form_editable(page);
	if (element == NULL || element->node.document != document)
		return 0;

	/* The text goes in. */
	error = form_paste(page, element, text, FORM_TEXT_PASTED);
	if (error != 0)
		return error;

	/* Succeeded: the text is pasted, or the page refused it. */
	return 0;
}

/* Tells whether a drag of text can be dropped into an element: a text control that takes typing. */
int
page_control_drops(
	const struct dom_element *element)
{
	return form_types(element);
}

/*
 * Gives the offset of a text control's value nearest a point of the document,
 * where a drop there would land; *found is 0 for a control with no place
 * (not drawn).
 */
int
page_control_place(
	struct page *page,
	struct dom_element *element,
	int x,
	int y,
	size_t *offset,
	int *found)
{
	struct form_place place;
	int error;

	/* The boundary under the point. */
	*offset = 0;
	error = form_place_of(page, element, x, y, &place, found);
	if (error != 0)
		return error;
	if (*found)
		*offset = place.offset;

	/* Succeeded: the place is told. */
	return 0;
}

/*
 * Puts the text of a drag into the focused text control at an offset of its
 * value (nothing when the control is not the focused one that takes typing),
 * as a paste goes in but with insertFromDrop, and selects what went in.
 */
int
page_control_drop(
	struct page *page,
	struct dom_element *element,
	size_t offset,
	const struct wb_units *text)
{
	struct dom_control *control;
	struct wb_units value;
	size_t length_before;
	size_t length_after;
	size_t start;
	size_t end;
	int backward;
	int keeps;
	int error;

	/* Only the control that has the focus and takes typing. */
	if (element != form_editable(page))
		return 0;
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;

	/* What an input method was composing goes into the value first. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;
	error = form_compose_finish(page, element);

	/* The caret where the drop landed. */
	wb_units_init(&value);
	if (error == 0)
		error = dom_control_value(element, &value);
	length_before = value.length;
	if (offset > length_before)
		offset = length_before;
	if (error == 0)
		dom_control_collapse(control, offset);

	/* The text goes in there. */
	if (error == 0)
		error = form_paste(page, element, text, FORM_TEXT_DROPPED);

	/* What went in is selected, when the listeners left the value and the caret as the insert made them. */
	keeps = 0;
	if (error == 0)
		keeps = form_keeps_focus(page, element);
	if (keeps)
		error = dom_control_value(element, &value);
	if (keeps && error == 0) {
		length_after = value.length;
		dom_control_selection(control, length_after, &start, &end, &backward);
		if (length_after > length_before && start == end && end == offset + (length_after - length_before)) {
			dom_control_select(control, offset, end, 0);
			page->focus_generation++;
			error = bind_text_selection_tell(page_input_window(page, &element->node), element, BIND_TEXT_TELL_SELECT | BIND_TEXT_TELL_CHANGED);
		}
	}
	wb_units_release(&value);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the text is dropped, or the page refused it. */
	return 0;
}

/*
 * Puts copied or dragged text into a text control (FORM_TEXT_PASTED or
 * FORM_TEXT_DROPPED): beforeinput and textInput offer the text as it is, and
 * a field gets a space for each line break.
 */
static int
form_paste(
	struct page *page,
	struct dom_element *element,
	const struct wb_units *text,
	int how)
{
	const char *input_type;
	struct wb_units line;
	size_t index;
	uint16_t unit;
	int canceled;
	int keeps;
	int kind;
	int error;

	/* The name the events give the edit. */
	input_type = "insertFromPaste";
	if (how == FORM_TEXT_DROPPED)
		input_type = "insertFromDrop";

	/* What an input method was composing goes into the value first. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;
	error = form_compose_finish(page, element);

	/* beforeinput, then textInput. */
	canceled = 0;
	if (error == 0)
		error = form_before(page, element, input_type, text, 0, &canceled);
	keeps = form_keeps_focus(page, element);
	if (error == 0 && !canceled && keeps)
		error = form_offer(page, element, text, &canceled);

	/* The line breaks of a field's text: a space for each, one for a CR LF.  No control takes more than FORM_LENGTH_MAX, so the rest of a longer text is not read. */
	wb_units_init(&line);
	kind = dom_control_kind(element);
	if (error == 0 && !canceled && keeps) {
		for (index = 0; index < text->length && line.length < FORM_LENGTH_MAX && error == 0; index++) {
			unit = text->data[index];
			if (unit == 0x0dU && index + 1U < text->length && text->data[index + 1U] == 0x0aU)
				continue;
			if (unit == 0x0dU)
				unit = 0x0aU;
			if (unit == 0x0aU && kind != DOM_CONTROL_TEXTAREA)
				unit = 0x20U;
			error = wb_units_append(&line, &unit, 1);
		}

		/* The text goes in. */
		if (error == 0)
			error = form_insert(page, element, &line, how);
	}
	wb_units_release(&line);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the text is in, or the page refused it. */
	return 0;
}

/* The focused element when it is a text control that takes typing (NULL otherwise). */
struct dom_element *
page_control_editable(
	struct page *page)
{
	struct dom_element *element;

	/* The same control the keys would type into. */
	element = form_editable(page);
	return element;
}

/* Tells a text control's page that an undo or a redo is about to change it (beforeinput); *canceled says that a listener refused it. */
int
page_control_history_before(
	struct page *page,
	struct dom_element *element,
	const char *input_type,
	int *canceled)
{
	int error;

	/* The event, which carries no data. */
	error = form_before(page, element, input_type, NULL, 0, canceled);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the change to come. */
	return 0;
}

/* Paints a text control again after an undo or a redo and tells its page (input). */
int
page_control_history_input(
	struct page *page,
	struct dom_element *element,
	const char *input_type)
{
	struct form_selection stood;
	int error;

	/* The restore told the selection it put back, so none is told again here. */
	form_selection_note(element, &stood);

	/* The event, which carries no data. */
	error = form_changed(page, element, input_type, NULL, 0, 0, &stood);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the change. */
	return 0;
}

/*
 * Puts part of a text control's value back for an undo or a redo
 * (bind_host.control_restore): count units at at become text, and the
 * selection is set.  Nothing changes for a control that takes no typing now or
 * is not drawn, for one whose value a script or a reset made another since the
 * edit (serial), or for a range past the value's end.
 */
int
page_control_restore(
	void *context,
	struct dom_element *element,
	size_t at,
	size_t count,
	const uint16_t *text,
	size_t length,
	size_t start,
	size_t end,
	int backward,
	uint32_t serial)
{
	struct page *page;
	struct dom_control *control;
	struct wb_units value;
	struct wb_units next;
	unsigned what;
	int types;
	int drawn;
	int error;

	/* The page of the control's document. */
	page = page_of_document(context, element->node.document);

	/* A value made another since the edit takes none of it back. */
	control = element->control;
	if (control == NULL || control->text_serial != serial)
		return 0;

	/* A control that takes no typing now, or is not drawn, stays as it is. */
	types = form_types(element);
	if (!types)
		return 0;
	drawn = form_drawn(page, element);
	if (!drawn)
		return 0;

	/* The value the change is made in; a range past its end is not one of its edits. */
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&value);
		return error;
	}
	if (at > value.length || count > value.length - at) {
		wb_units_release(&value);
		return 0;
	}

	/* The part before, the text given back, the part after. */
	wb_units_init(&next);
	error = 0;
	if (at > 0)
		error = wb_units_append(&next, value.data, at);
	if (error == 0 && length > 0)
		error = wb_units_append(&next, text, length);
	if (error == 0 && value.length > at + count)
		error = wb_units_append(&next, value.data + at + count, value.length - at - count);
	wb_units_release(&value);
	if (error == 0)
		error = dom_control_set_value(element, next.data, next.length);
	wb_units_release(&next);
	if (error != 0)
		return error;

	/* The selection the edit had, within the value; it closes the joining of edits. */
	control = element->control;
	if (end > control->value.length)
		end = control->value.length;
	if (start > end)
		start = end;
	dom_control_select(control, start, end, backward);

	/* The control is painted again, a textarea shows the caret's line, and the page hears of the selection. */
	page->focus_generation++;
	form_textarea_reveal(page, element);
	what = BIND_TEXT_TELL_CHANGED;
	if (end > start)
		what |= BIND_TEXT_TELL_SELECT;
	error = bind_text_selection_tell(page_input_window(page, &element->node), element, what);
	if (error != 0)
		return error;

	/* Succeeded: the value holds the change. */
	return 0;
}

/* The focused element when it is a control whose value is a text the user edits, read-only and disabled ones too (NULL otherwise). */
struct dom_element *
page_focused_text(
	struct page *page)
{
	struct dom_element *element;
	int holds;

	/* The focused element, when it holds a text. */
	element = page_focused_element(page);
	if (element == NULL)
		return NULL;
	holds = form_holds_text(element);
	if (!holds)
		return NULL;
	return element;
}

/* Tells whether a text control takes typing now (neither disabled nor read-only). */
int
page_control_types(
	const struct dom_element *element)
{
	return form_types(element);
}

/*
 * Tells whether the focused element takes typing: a text field, a
 * password field or a textarea that is neither disabled nor read-only, or
 * an editing host.
 */
int
page_is_editing(
	struct page *page)
{
	struct dom_element *element;
	int host;

	/* The focused control that takes typing, if any. */
	element = form_editable(page);
	if (element != NULL)
		return 1;

	/* The focused element is an editing host. */
	element = page_focused_element(page);
	if (element == NULL)
		return 0;
	host = dom_element_editing_host(element);
	if (host)
		return 1;

	/* The focus is not in anything that takes typing. */
	return 0;
}

/*
 * Does what a key does in the focused text control: types its text, or
 * moves the caret (the arrows, Home, End; with Shift they select, with
 * Control the arrows go by words and Home and End to the value's ends) or
 * deletes (Backspace and Delete, a word with Control; Enter in a textarea
 * starts a new line).  Without a control, the focused editing host takes it
 * (editing.c).  Control+Z, Control+Shift+Z and Control+Y undo and redo the
 * edits (history-edit.c) wherever the focus is; code is the key's place, for a
 * layout of other letters (NULL: unknown).  *handled says whether the key was
 * one of theirs; the others keep their default action.
 */
int
page_edit_key(
	struct page *page,
	const char *key,
	const char *code,
	const char *text,
	unsigned modifiers,
	int *handled)
{
	struct dom_element *element;
	unsigned held;
	int typing;
	int letter;
	int redo;
	int edit;
	int kind;
	int error;

	/* Undo and redo are the window's, whatever has the focus. */
	*handled = 0;
	held = modifiers & (BIND_MOD_CTRL | BIND_MOD_SHIFT | BIND_MOD_ALT | BIND_MOD_META);
	letter = 0;
	if (key != NULL && (held == BIND_MOD_CTRL || held == (BIND_MOD_CTRL | BIND_MOD_SHIFT)))
		letter = page_key_letter(key, code);
	redo = -1;
	if (letter == 'z' && held == BIND_MOD_CTRL) {
		redo = 0;
	} else if (letter == 'z' || (letter == 'y' && held == BIND_MOD_CTRL)) {
		redo = 1;
	}
	if (redo >= 0) {
		error = page_history(page, NULL, redo, 0, handled);
		if (error != 0)
			return error;
		if (*handled)
			return 0;
	}

	/* A date or time input's fields take their keys. */
	error = page_datetime_key(page, key, text, modifiers, handled);
	if (error != 0)
		return error;
	if (*handled)
		return 0;

	/* The arrows open the list of a field's (or a color input's) suggestions, when it has a row to show. */
	if (key != NULL && held == 0U && (strcmp(key, "ArrowDown") == 0 || strcmp(key, "ArrowUp") == 0)) {
		error = page_suggest_arrow(page, page_focused_element(page), handled);
		if (error != 0)
			return error;
		if (*handled)
			return 0;
	}

	/* Only a text control or an editing host with the focus takes the other keys. */
	element = form_editable(page);
	if (element == NULL) {
		error = page_editing_key(page, key, letter, text, modifiers, handled);
		if (error != 0)
			return error;

		/* Succeeded: the host's key is carried out, or nobody's. */
		return 0;
	}

	/* A key held with Control, Alt or Meta is a command, not typing. */
	typing = text != NULL && text[0] != '\0';
	if ((modifiers & (BIND_MOD_CTRL | BIND_MOD_ALT | BIND_MOD_META)) != 0U)
		typing = 0;

	/* The editing keys, some of them commands. */
	edit = FORM_EDIT_NONE;
	if (!typing)
		edit = form_edit_of(key, modifiers);
	if (!typing && edit == FORM_EDIT_NONE && form_number(element) && key != NULL && (modifiers & BIND_MOD_META) == 0U) {
		if (strcmp(key, "ArrowUp") == 0)
			edit = FORM_EDIT_UP;
		else if (strcmp(key, "ArrowDown") == 0)
			edit = FORM_EDIT_DOWN;
	}

	/* Page Up and Down are a textarea's own; in a field they scroll the page. */
	kind = dom_control_kind(element);
	if (kind != DOM_CONTROL_TEXTAREA && (edit == FORM_EDIT_PAGE_UP || edit == FORM_EDIT_PAGE_DOWN))
		edit = FORM_EDIT_NONE;
	if (!typing && edit == FORM_EDIT_NONE)
		return 0;

	/* The key, while the element is kept alive across the page's listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;
	error = form_edit_key(page, element, key, typing ? text : NULL, modifiers, edit, handled);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the key is carried out, or is not the control's. */
	return 0;
}

/*
 * Carries out the activation of a form control (a click on it, or Enter or
 * Space on it): a checkbox or radio button changes, a submit button (or a
 * text field, by implicit submission) submits its form, which the form's
 * window does through its script side, a reset button resets its form, and a
 * file input asks the program for files.
 * *handled says the element is a control with an activation (a checkbox or
 * radio button, a file input, or a submit or reset button with a form owner);
 * *found is always 0 (no location is given in href, which is not used).
 */
int
page_activate_control(
	struct page *page,
	struct dom_element *element,
	int implicit,
	struct wb_buffer *href,
	int *found,
	int *handled)
{
	struct dom_element *form;
	struct dom_element *submitter;
	struct bind_mouse mouse;
	int kind;
	int type;
	int field;
	int disabled;
	int canceled;
	int blocking;
	int error;

	UNUSED_PARAMETER(href);

	/* Nothing is done until the element is known to be a control. */
	*found = 0;
	*handled = 0;
	kind = dom_control_kind(element);
	if (kind == DOM_CONTROL_NONE)
		return 0;

	/* A disabled control does nothing (its own attribute, or a disabled fieldset around it). */
	disabled = dom_element_disabled(element);
	if (disabled)
		return 0;

	/* A PDF viewer's buttons and its page number are the viewer's own: no form of it is submitted. */
	if (element->node.document->pdf != NULL && (implicit || kind == DOM_CONTROL_SUBMIT || kind == DOM_CONTROL_BUTTON)) {
		*handled = 1;
		page_pdf_activate(element);
		return 0;
	}

	/* A file input asks the program for the person's files. */
	if (!implicit && kind == DOM_CONTROL_TEXT) {
		type = dom_input_type(element);
		if (type == DOM_INPUT_FILE) {
			*handled = 1;
			error = page_file_open(page, element);
			return error;
		}
	}

	/* A checkbox or a radio button changes (by implicit submission, Enter on one submits its form below). */
	field = form_blocks_submission(element);
	if ((kind == DOM_CONTROL_CHECKBOX || kind == DOM_CONTROL_RADIO) && !implicit) {
		*handled = 1;
		error = form_toggle(page, element);
		return error;
	}

	/* A reset button with a form owner resets the form (its window fires the reset event). */
	if (kind == DOM_CONTROL_RESET) {
		form = dom_form_owner(element);
		if (form == NULL)
			return 0;
		*handled = 1;
		error = bind_reset_form(page_input_window(page, &form->node), form, &canceled);
		return error;
	}

	/* Only a submit button, or a field by implicit submission, submits. */
	submitter = NULL;
	if (kind == DOM_CONTROL_SUBMIT)
		submitter = element;
	if (implicit && (kind == DOM_CONTROL_TEXT || kind == DOM_CONTROL_PASSWORD || kind == DOM_CONTROL_CHECKBOX || kind == DOM_CONTROL_RADIO || kind == DOM_CONTROL_RANGE))
		submitter = element;
	if (submitter == NULL)
		return 0;

	/* The form it belongs to (its form attribute counts); a control outside a form submits nothing, and has no activation. */
	form = dom_form_owner(element);
	if (form == NULL)
		return 0;
	*handled = 1;

	/*
	 * A field submits through its form's default button: that button's click
	 * is fired, and a form with no such button submits without one unless
	 * it has more than one field that blocks implicit submission.  A
	 * disabled default button submits nothing.  A checkbox, a radio button,
	 * a slider or an input drawn as a field here only (a date or a time)
	 * submits through the first submit button that is not disabled, and
	 * not without one.
	 */
	if (submitter != element || kind != DOM_CONTROL_SUBMIT) {
		submitter = form_default_button(form, !field);
		if (submitter == NULL && !field)
			return 0;
		if (submitter == NULL) {
			blocking = form_blocking_fields(form);
			if (blocking > 1)
				return 0;
		}

		if (submitter != NULL) {
			disabled = dom_element_disabled(submitter);
			if (disabled)
				return 0;
			memset(&mouse, 0, sizeof(mouse));
			error = bind_fire_pointer_event(page_input_window(page, &submitter->node), &submitter->node, "click", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, &mouse, NULL, NULL, &canceled);
			if (error != 0)
				return error;
			if (canceled)
				return 0;
		}
	}

	/*
	 * The form's window submits it, as a script's click does: the submit
	 * event, the entry list and the navigation are the prelude's, which
	 * navigates the window its target names (the view hears of a navigation
	 * of the page's own document as of any other the scripts ask for).
	 */
	error = bind_submit_form(page_input_window(page, &form->node), form, submitter, 1, &canceled);
	if (error != 0)
		return error;

	/* Succeeded: the control is activated. */
	return 0;
}

/*
 * Takes the main button's press or a tap in a text control that has the
 * focus, a read-only one too: the caret goes to the character boundary
 * nearest the point, or with Shift the selection grows to it, or a double
 * click takes the word there and a triple click the field or the textarea's
 * paragraph.  The drag after it starts from what was taken.
 */
int
page_text_press(
	struct page *page,
	struct dom_element *element,
	const struct page_pointer *pointer)
{
	struct dom_element *focused;
	struct dom_control *control;
	struct form_place place;
	struct wb_units value;
	enum page_text_unit unit;
	size_t start;
	size_t end;
	size_t low;
	size_t high;
	int holds;
	int disabled;
	int found;
	int changed;
	int taken;
	int error;

	/* A date or time input's press chooses a field. */
	error = page_datetime_press(page, element, pointer, &taken);
	if (error != 0 || taken)
		return error;

	/* Only a text control takes it. */
	holds = form_holds_text(element);
	if (!holds)
		return 0;

	/* What an input method was composing goes into the value before the caret moves. */
	error = page_compose_commit(page, element);
	if (error != 0)
		return error;

	/* The listeners of that may have moved the focus on or changed the control. */
	focused = page_focused_element(page);
	if (focused != element)
		return 0;
	holds = form_holds_text(element);
	if (!holds)
		return 0;
	disabled = form_disabled(element);
	if (disabled)
		return 0;
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;

	/* The control shows its caret or its selection anew, whatever comes of the press. */
	page->focus_generation++;

	/* Where the press landed. */
	error = form_place_of(page, element, pointer->x, pointer->y, &place, &found);
	if (error != 0)
		return error;
	if (!found)
		return 0;

	/* The value, and the selection within it. */
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&value);
		return error;
	}
	dom_control_clamp(control, value.length);

	/* A press of the secondary button inside the field's selection keeps it, for the menu to act on. */
	if (pointer->button == BROWSER_BUTTON_SECONDARY && control->caret != control->anchor) {
		low = control->anchor;
		high = control->caret;
		if (control->caret < control->anchor) {
			low = control->caret;
			high = control->anchor;
		}
		if (place.offset >= low && place.offset <= high) {
			wb_units_release(&value);
			return 0;
		}
	}

	/* What the press takes: with Shift what is between the anchor and the point, else the caret, a word or a line. */
	unit = PAGE_TEXT_CHARACTER;
	start = place.offset;
	end = place.offset;
	if (pointer->contact == 0U && (pointer->modifiers & BIND_MOD_SHIFT) != 0U) {
		start = control->anchor;
		end = control->anchor;
	} else if (pointer->contact == 0U && pointer->clicks >= 2) {
		unit = PAGE_TEXT_LINE;
		if (pointer->clicks == 2)
			unit = PAGE_TEXT_WORD;
		form_text_range(element, unit, &value, &place, &start, &end);
	}

	/* The drag that may follow, and the selection the press makes. */
	page->text_drag.element = element;
	page->text_drag.unit = unit;
	page->text_drag.start = start;
	page->text_drag.end = end;
	page->text_drag.x = pointer->x;
	page->text_drag.y = pointer->y;
	page->text_drag.client_x = pointer->client_x;
	page->text_drag.client_y = pointer->client_y;
	page->text_drag.due = 0.0;
	changed = form_text_extend(page, &value, &place);
	wb_units_release(&value);
	if (!changed)
		return 0;

	/* The page hears that the selection changed. */
	error = bind_text_selection_tell(page_input_window(page, &element->node), element, BIND_TEXT_TELL_CHANGED);
	if (error != 0)
		return error;

	/* Succeeded: the press is in the control. */
	return 0;
}

/*
 * Extends the selection of a text control to where the pointer moved with
 * the main button held (a move with the button let go ends the drag).
 */
int
page_text_drag(
	struct page *page,
	const struct page_pointer *pointer)
{
	int error;

	/* Only while a press drags, and the button is held. */
	if (page->text_drag.element == NULL)
		return 0;
	if ((pointer->buttons & 1U) == 0U) {
		page_text_forget(page);
		return 0;
	}

	/* The selection goes to the pointer's place. */
	page->text_drag.x = pointer->x;
	page->text_drag.y = pointer->y;
	page->text_drag.client_x = pointer->client_x;
	page->text_drag.client_y = pointer->client_y;
	error = form_text_follow(page);
	if (error != 0)
		return error;

	/* Succeeded: the selection follows the pointer. */
	return 0;
}

/* Goes on with a drag held outside its text control, at the pointer's last place, once the page's time has come (page_text_drag's due). */
int
page_text_scroll(
	struct page *page)
{
	int error;

	/* Only while a press drags. */
	if (page->text_drag.element == NULL) {
		page->text_drag.due = 0.0;
		return 0;
	}

	/* The selection goes on from where the pointer is over the control as it has scrolled. */
	error = form_text_follow(page);
	if (error != 0)
		return error;

	/* Succeeded: the drag went on. */
	return 0;
}

/*
 * Ends a text control's drag at the release of the main button, after the
 * click: the selection reaches the place of the release when the pointer
 * moved there, and the page hears of what the drag selected (select).
 */
int
page_text_release(
	struct page *page,
	const struct page_pointer *pointer)
{
	struct dom_element *element;
	struct dom_control *control;
	int taken;
	int error;

	/* Only a press that drags has something to end. */
	if (page->text_drag.element == NULL)
		return 0;

	/* What a script selected or an input method composes is left as it is, and no select is told of it. */
	element = page->text_drag.element;
	control = element->control;
	taken = form_text_taken(page, control);
	if (taken) {
		page_text_forget(page);
		return 0;
	}

	/* The last step, unless the pointer stayed where it was in the viewport: a scroll alone does not move the selection. */
	if (pointer->client_x != page->text_drag.client_x || pointer->client_y != page->text_drag.client_y) {
		page->text_drag.x = pointer->x;
		page->text_drag.y = pointer->y;
		page->text_drag.client_x = pointer->client_x;
		page->text_drag.client_y = pointer->client_y;
		error = form_text_follow(page);
		if (error != 0) {
			page_text_forget(page);
			return error;
		}
	}

	/* The page hears of a selection the drag made, once. */
	element = page->text_drag.element;
	error = 0;
	if (element != NULL && page->text_drag.selected) {
		control = element->control;
		if (control->caret != control->anchor)
			error = bind_text_selection_tell(page_input_window(page, &element->node), element, BIND_TEXT_TELL_SELECT);
	}
	page_text_forget(page);
	if (error != 0)
		return error;

	/* Succeeded: the drag is over. */
	return 0;
}

/* Ends a text control's drag, keeping the selection as it is. */
void
page_text_forget(
	struct page *page)
{
	/* Nothing is pressed. */
	memset(&page->text_drag, 0, sizeof(page->text_drag));
}

/*
 * Puts the focused text field's caret after its text (the program moved the
 * focus there to fill it in, so what goes in goes at the end).
 * A textarea keeps the selection it had when the focus left it, at first
 * its start.
 */
int
page_caret_to_end(
	struct page *page)
{
	struct dom_element *element;
	struct dom_control *control;
	struct wb_units value;
	int error;

	/* Only a text control with the focus has a caret. */
	element = form_editable(page);
	if (element == NULL)
		return 0;
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;

	/* A textarea's selection stays where it was. */
	if (dom_control_kind(element) == DOM_CONTROL_TEXTAREA) {
		page->focus_generation++;
		return 0;
	}

	/* The value's length is where the caret goes. */
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error == 0)
		dom_control_collapse(control, value.length);
	wb_units_release(&value);
	if (error != 0)
		return error;

	/* Succeeded: the caret is at the end, which the page paints again. */
	page->focus_generation++;
	return 0;
}

/*
 * Adds the caret of the focused text control to the display list just made,
 * while the view has its program's focus: a one pixel line where the
 * display list placed it, or, when text is selected in the control, the
 * highlight of the selection in its place.
 */
int
page_paint_caret(
	struct page *page)
{
	/* The caret of a control of the page's own document (an iframe's document draws its own, page_paint_frame_focus). */
	return page_paint_caret_in(page, &page->paint, &page->layout, page->document);
}

/*
 * Adds the caret of the focused text control to a display list just made
 * of a document laid out in a tree, when the control is of that document
 * and the view has its program's focus; a selection in it is highlighted in
 * place of the caret.
 */
int
page_paint_caret_in(
	struct page *page,
	struct paint_list *list,
	const struct layout_tree *tree,
	const struct dom_document *document)
{
	struct dom_element *element;
	struct dom_control *control;
	const struct layout_box *box;
	size_t first;
	uint32_t pin;
	struct paint_around around;
	int holds;
	int disabled;
	int seen;
	int types;
	int error;

	/* Only while the view has the focus. */
	if (!page->window_focused)
		return 0;

	/* The focused text control of the document: a read-only one shows its selection too, a disabled one nothing. */
	element = page_focused_element(page);
	if (element == NULL || element->control == NULL || element->node.document != document)
		return 0;
	holds = form_holds_text(element);
	if (!holds)
		return 0;
	disabled = form_disabled(element);
	if (disabled)
		return 0;
	control = element->control;
	if (!control->drawn)
		return 0;

	/* Nothing is drawn over a control that is not seen (one drawn before keeps drawn set). */
	box = layout_box_of(tree, &element->node);
	if (box != NULL) {
		seen = page_box_seen(box);
		if (!seen)
			return 0;
	}

	/* A selection is highlighted in place of the caret (not while text is composed, whose chosen part the underline shows). */
	if (control->caret != control->anchor && control->compose_length == 0) {
		error = form_paint_selection(list, tree, element);
		if (error != 0)
			return error;

		/* Succeeded: the selection is drawn. */
		return 0;
	}

	/* A caret only where typing goes (a read-only control has none). */
	types = form_types(element);
	if (!types)
		return 0;

	/* A kana input's block stands for the line. */
	if (list->caret_blocked)
		return 0;

	/* Composed text on its grounds may show no caret. */
	if (control->caret_off)
		return 0;

	/* A textarea's caret on a line out of its content box (scrolled away, or below what it shows) is not drawn, as that line is not. */
	if (dom_control_kind(element) == DOM_CONTROL_TEXTAREA && (control->caret_top + control->caret_height <= control->content_y ||
	    control->caret_top >= control->content_y + control->content_height))
		return 0;

	/* Cut as the control's content is: by the clipping boxes around it and its own padding box. */
	error = paint_around_begin(list, tree, box, 1, &around);
	if (error != 0)
		return error;

	/* The caret, a pixel wide, in its color (caret-color, or the text's). */
	first = list->items.count;
	error = paint_add_rect(list, control->caret_x, control->caret_top, LAYOUT_UNIT, control->caret_height, control->caret_color);
	if (error != 0)
		return error;

	/* The caret moves as the box of its control does, and the clips end. */
	pin = 0;
	if (box != NULL)
		pin = layout_pin_of(tree, box);
	paint_pin_items(list, first, pin);
	error = paint_around_end(list, &around, pin);
	if (error != 0)
		return error;

	/* Succeeded: the caret is drawn. */
	return 0;
}

/*
 * Finds what the caret is a block in while the keys type kana: the focused
 * text field or textarea that takes typing (not a password's, which takes no
 * input method), or the editing host that takes an input method's text; NULL
 * when the caret is the usual line, as when the view has not its program's
 * focus, something is selected, the keys type something else, or composed
 * text shows no cursor (the input method hides it, or a part of it is chosen).
 */
struct dom_element *
form_caret_block(
	struct page *page)
{
	struct dom_element *element;
	struct dom_element *host;
	struct dom_control *control;
	struct bind_window *window;
	struct dom_node *start;
	struct dom_node *end;
	uint32_t start_offset;
	uint32_t end_offset;
	int backward;
	int found;
	int types;
	int kind;

	/* Only in kana input, where the view has its program's focus. */
	if (!page->window_focused || page->text_mode != PAGE_TEXT_MODE_KANA)
		return NULL;

	/* A text field or a textarea that takes typing, with nothing selected, and a cursor shown in what is composed. */
	element = page_focused_element(page);
	if (element != NULL) {
		kind = dom_control_kind(element);
		if (kind != DOM_CONTROL_NONE) {
			types = form_types(element);
			if (!types || kind == DOM_CONTROL_PASSWORD)
				return NULL;

			/* A field not yet drawn has no state yet, which is one with the caret alone. */
			control = dom_control_of(element);
			if (control == NULL || control->caret != control->anchor)
				return NULL;

			/* Nor while the input method hides the composed text's cursor. */
			if (control->compose_length != 0 && !control->compose_caret)
				return NULL;

			/* The block is in the control. */
			return element;
		}
	}

	/* Else the editing host, with a cursor shown in what is composed. */
	host = page_editing_host(page);
	if (host == NULL ||
	    (page->editing.composing &&
	     !page->editing.caret))
		return NULL;

	/* Its document's selection, collapsed. */
	window = page->window;
	if (host->node.document != page->document)
		window = host->node.document->view;

	/* The selection's ends. */
	found = bind_selection_points(window, &start, &start_offset, &end, &end_offset, &backward);
	if (!found ||
	    start != end ||
	    start_offset != end_offset)
		return NULL;

	/* Succeeded: the block is in the host. */
	return host;
}

/*
 * Tells the page what the keys type into its view's text input.  The page is
 * painted again only when that changes how its caret looks.  No script hears
 * of it.
 */
void
page_text_mode(
	struct page *page,
	unsigned mode)
{
	struct dom_element *before;
	struct dom_element *after;

	/* No change is nothing to do. */
	if (page->text_mode == mode)
		return;

	/* A block that comes or goes is painted. */
	before = form_caret_block(page);
	page->text_mode = mode;
	after = form_caret_block(page);
	if (before != after)
		page->focus_generation++;
}

/*
 * Finds the focused control that takes an input method's text: a text
 * field, a password field or a textarea that takes typing; NULL otherwise.
 * A password field takes committed text but none composed in it
 * (page_compose_element).
 */
struct dom_element *
page_text_element(
	struct page *page)
{
	struct dom_element *element;

	/* The focused control that takes typing, if any. */
	element = form_editable(page);
	return element;
}

/*
 * Finds the focused control an input method composes in: a text field or a
 * textarea that takes typing (a password field, and one whose type was
 * changed to show the password, takes none); NULL otherwise.
 */
struct dom_element *
page_compose_element(
	struct page *page)
{
	struct dom_element *element;
	int secret;

	/* The focused control that takes typing, if any. */
	element = form_editable(page);
	if (element == NULL)
		return NULL;

	/* A password field is typed into key by key only. */
	secret = form_secret(element);
	if (secret)
		return NULL;

	/* The control an input method may compose in. */
	return element;
}

/*
 * Gives what an input method reads around the focused control's caret:
 * its value as UTF-8 into text, the caret's byte offset in
 * it (no text and offset 0 while something is selected), and what the
 * control is for (PAGE_PURPOSE_*: by its inputmode, else
 * by its type) with its hints (a textarea is PAGE_HINT_MULTILINE).  A
 * password field (or one that was, now showing the password) is told as one (a PIN with inputmode numeric), hidden and
 * sensitive, and its value is not read.  Returns 1 with them, 0 when the
 * focus takes no input method's text, or a negative errno value.
 */
int
page_compose_context(
	struct page *page,
	struct wb_buffer *text,
	size_t *caret,
	int *purpose,
	unsigned *hints)
{
	static const char *const types[] = { "number", "tel", "email", "url" };
	static const int type_purposes[] = { PAGE_PURPOSE_NUMBER, PAGE_PURPOSE_PHONE, PAGE_PURPOSE_EMAIL, PAGE_PURPOSE_URL };
	struct dom_element *element;
	struct dom_control *control;
	struct vm_string *mode;
	struct vm_string *type;
	struct wb_units value;
	size_t before;
	size_t index;
	size_t start;
	size_t end;
	int composed;
	int secret;
	int kind;
	int same;
	int error;

	/* The control that takes an input method's text. */
	*caret = 0;
	*purpose = PAGE_PURPOSE_NORMAL;
	*hints = 0U;
	element = page_text_element(page);
	if (element == NULL) {
		/* An editing host: the run of text around its caret, its inputmode, and it may have several lines. */
		element = page_editing_host(page);
		if (element == NULL)
			return 0;

		/* The run of text around its caret, and what it is for. */
		page_editing_context(page, element, text, caret);
		(void)form_mode_purpose(element, purpose);
		*hints = PAGE_HINT_MULTILINE;
		return 1;
	}
	control = element->control;
	if (control == NULL)
		return 0;

	/* A password field is told by what it is alone: its value never leaves the control. */
	kind = dom_control_kind(element);
	secret = form_secret(element);
	if (secret) {
		*purpose = PAGE_PURPOSE_PASSWORD;
		mode = dom_attribute_ascii(element, "inputmode");
		if (mode != NULL) {
			same = form_equal_folded(mode, "numeric");
			if (same)
				*purpose = PAGE_PURPOSE_PIN;
		}

		*hints = PAGE_HINT_HIDDEN | PAGE_HINT_SENSITIVE;
		return 1;
	}

	/*
	 * The text the input method composes is not told: it has it itself, and
	 * its caret is where it composes.  While something else is selected no
	 * text is told either: a deletion before the caret would take the
	 * selection first and then more, so the input method must find no text
	 * of its own before the caret.
	 */
	if (control->caret == control->anchor || control->compose_length != 0) {
		/* Its value (its own, or its default before it was changed). */
		wb_units_init(&value);
		error = dom_control_value(element, &value);
		if (error != 0) {
			wb_units_release(&value);
			return -error;
		}

		/* Without the composed text, the caret at its start. */
		composed = dom_control_composed(control, value.length, &start, &end);
		if (composed) {
			memmove(value.data + start, value.data + end, (value.length - end) * sizeof(uint16_t));
			value.length -= end - start;
		}

		/* Before the caret, then the rest, as UTF-8. */
		before = control->caret;
		if (composed)
			before = start;

		/* Never past the value's end. */
		if (before > value.length)
			before = value.length;

		/* Told unless something else is selected. */
		if (composed || control->caret == control->anchor) {
			error = wb_units_to_utf8(value.data, before, text);
			if (error == 0) {
				*caret = text->length;

				/* An empty value has no storage to point into. */
				if (value.length > before)
					error = wb_units_to_utf8(value.data + before, value.length - before, text);
			}
		}

		/* The value is not needed after. */
		wb_units_release(&value);
		if (error != 0)
			return -error;
	}

	/* A textarea is of several lines. */
	if (kind == DOM_CONTROL_TEXTAREA)
		*hints |= PAGE_HINT_MULTILINE;

	/* Its inputmode, which says it best. */
	same = form_mode_purpose(element, purpose);
	if (same)
		return 1;

	/* Else its type. */
	type = dom_attribute_ascii(element, "type");
	if (type != NULL) {
		for (index = 0; index < sizeof(types) / sizeof(types[0]); index++) {
			same = form_equal_folded(type, types[index]);
			if (same) {
				*purpose = type_purposes[index];
				return 1;
			}
		}
	}

	/* Succeeded: plain text. */
	return 1;
}

/*
 * Shows text an input method is composing at the focused control's caret
 * (an empty text ends the composing), with its cursor cursor bytes into it
 * (past the end when negative) and its chosen part from begin bytes to the
 * cursor (none when begin is negative or not before the cursor).  Line
 * breaks are dropped and the text goes into the value, in place of what was
 * composed before or else of what is selected; the page hears of the
 * composition (compositionstart, compositionupdate, beforeinput and input,
 * and compositionend when it ends so).  An editing host takes the text into
 * its document instead (editing.c).
 */
int
page_compose(
	struct page *page,
	const char *text,
	int begin,
	int cursor)
{
	struct dom_element *element;
	int error;

	/* A composition a script ended is over before this one. */
	error = page_compose_settle(page);
	if (error != 0)
		return error;

	/* A control an input method composes in shows it; without one an editing host may hear of it (editing.c). */
	element = page_compose_element(page);
	if (element == NULL) {
		error = page_editing_compose(page, text, begin, cursor);
		if (error != 0)
			return error;
		return 0;
	}

	/* The text, while the element is kept alive across the page's listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;
	error = form_compose(page, element, text, begin, cursor);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the composed text is in the value. */
	return 0;
}

/*
 * Commits an input method's text to the focused control: before and after
 * bytes of UTF-8 are deleted around the caret, and the text goes in at the
 * caret in place of what was being composed.  The deletion and the text are
 * an edit each, which the page hears of and can cancel; a text that ends a
 * composition is part of it (insertCompositionText) and is followed by
 * compositionend.
 */
int
page_commit_text(
	struct page *page,
	const char *text,
	uint32_t before,
	uint32_t after)
{
	struct dom_element *element;
	int error;

	/* A composition a script ended is over before this text. */
	error = page_compose_settle(page);
	if (error != 0)
		return error;

	/* A control that takes an input method's text takes it; without one an editing host may hear of it. */
	element = page_text_element(page);
	if (element == NULL) {
		/* The deletion around a host's caret, then the text; no text and nothing to delete ends the composing. */
		if (before != 0U || after != 0U)
			error = page_editing_delete(page, before, after);
		if (error == 0 && text[0] != '\0')
			error = page_editing_commit(page, text);
		else if (error == 0 && before == 0U && after == 0U)
			error = page_editing_compose(page, "", -1, -1);
		if (error != 0)
			return error;
		return 0;
	}

	/* The text, while the element is kept alive across the page's listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;
	error = form_commit(page, element, text, before, after);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the text is committed. */
	return 0;
}

/*
 * Ends the composition the page was told of when it can no longer go on: a
 * script set the control's value (what was composed is gone), or made the
 * control one that takes no input method's text (what was composed goes into
 * the value of one that still has a text).
 */
int
page_compose_settle(
	struct page *page)
{
	struct dom_element *element;
	struct dom_element *composes;
	struct dom_element *host;
	int error;

	/* A composition in an editing host goes on while the host still takes it. */
	if (page->editing.composing) {
		host = page_editing_host(page);
		if (host != page->editing.host) {
			error = page_editing_end(page, PAGE_EDITING_END);
			if (error != 0)
				return error;
		}
		return 0;
	}

	/* The focused control the page was told of a composition in. */
	element = page_focused_element(page);
	if (element == NULL || element->control == NULL || !element->control->composing)
		return 0;

	/* It goes on while its text is there and the control takes more. */
	composes = page_compose_element(page);
	if (composes == element && element->control->compose_length != 0)
		return 0;

	/* It ends. */
	error = page_compose_commit(page, element);
	if (error != 0)
		return error;

	/* Succeeded: the page heard that the composition ended. */
	return 0;
}

/* Gives UTF-8 text as UTF-16 into units, which it initializes (the caller releases it on either outcome); without its line breaks unless lines says so. */
int
page_text_units(
	const char *text,
	int lines,
	struct wb_units *units)
{
	size_t length;
	size_t index;
	size_t kept;
	int error;

	/* The text. */
	wb_units_init(units);
	length = strlen(text);
	error = wb_utf8_to_units((const unsigned char *)text, length, units);
	if (error != 0)
		return error;
	if (lines)
		return 0;

	/* Without its line breaks. */
	kept = 0;
	for (index = 0; index < units->length; index++) {
		if (units->data[index] == 0x0aU || units->data[index] == 0x0dU)
			continue;
		units->data[kept] = units->data[index];
		kept++;
	}
	units->length = kept;

	/* Succeeded: the text is in units. */
	return 0;
}

/* Ends what an input method was composing in a control that loses the focus. */
void
page_compose_end(
	struct page *page,
	struct dom_element *element)
{
	/* An editing host's composition ends without events. */
	if (element != NULL && element == page->editing.host) {
		(void)page_editing_end(page, PAGE_EDITING_DROP);
		return;
	}

	/* A control that was not composing has nothing to end; an element that left the page hears nothing. */
	if (element == NULL || element->control == NULL)
		return;
	element->control->composing = 0;
	if (element->control->compose_length == 0)
		return;

	/*
	 * The composed text stays in the value, unrecorded, so the edits before
	 * no longer apply to it; the session's change tells the program that the
	 * input method's own composing must go too.
	 */
	element->control->compose_length = 0;
	element->control->text_serial++;
	page->document->compose_session++;
	page->focus_generation++;
}

/*
 * Puts what an input method was composing in a control the focus leaves
 * into its value at the caret, as typing would (the page hears of the
 * edit); nothing when it composes nothing.
 */
int
page_compose_commit(
	struct page *page,
	struct dom_element *element)
{
	int error;

	/* What an input method composes in an editing host ends with the focus, even when no element had it. */
	error = page_editing_end(page, PAGE_EDITING_END);
	if (error != 0)
		return error;

	/* No control has nothing to commit. */
	if (element == NULL)
		return 0;

	/* What it was composing goes into its value, while the element is kept alive across the page's listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;
	error = form_compose_finish(page, element);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the control composes nothing now. */
	return 0;
}

/*
 * Commits what the user typed into a text control, when the focus leaves
 * it or Enter is pressed in it: change fires if the value is not the one
 * it had before the user's first edit since the last commit (whatever a
 * script set it to in between), as in Chromium.  Nothing for a control the
 * user did not edit.
 */
int
page_edit_commit(
	struct page *page,
	struct dom_element *element)
{
	struct wb_units before;
	struct wb_units value;
	int canceled;
	int kind;
	int edited;
	int same;
	int error;

	/* Only edits of the user's are committed. */
	if (element == NULL)
		return 0;
	wb_units_init(&before);
	edited = dom_control_take_edit(element, &before);
	if (!edited)
		return 0;

	/* The value before them and the value now, as scripts read both. */
	wb_units_init(&value);
	same = 0;
	error = bind_input_sanitize(element, &before);
	if (error == 0)
		error = dom_control_value(element, &value);
	if (error == 0)
		error = bind_input_sanitize(element, &value);
	if (error == 0 && value.length == before.length)
		same = value.length == 0 || memcmp(value.data, before.data, value.length * sizeof(uint16_t)) == 0;
	wb_units_release(&before);
	wb_units_release(&value);
	if (error != 0)
		return error;

	/*
	 * The commit is the user's interaction with the control (:user-valid, :user-invalid), also of edits that came back to the
	 * value before them; the change listeners see it.  A slider's is not one (Chromium).
	 */
	kind = dom_control_kind(element);
	if (kind != DOM_CONTROL_RANGE)
		dom_control_set_user_validity(element, 1);

	/* The same value is no change. */
	if (same)
		return 0;

	/* change, which bubbles and cannot be canceled. */
	error = bind_fire_event(page_input_window(page, &element->node), &element->node, "change", BIND_EVENT_BUBBLES, &canceled);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the change. */
	return 0;
}

/*
 * Replaces a text control's whole value with a choice of the person's (a
 * suggestion), as one edit undo takes back; no event is fired.  Returns 0 or
 * an error number.
 */
int
page_control_replace_value(
	struct page *page,
	struct dom_element *element,
	const uint16_t *units,
	size_t length)
{
	struct wb_units value;
	int error;

	/* The value it has, which goes. */
	if (dom_control_of(element) == NULL)
		return ENOMEM;
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error == 0)
		error = form_replace(page, element, BIND_EDIT_PASTE, &value, 0, value.length, units, length);
	wb_units_release(&value);
	if (error != 0)
		return error;

	/* Succeeded: the control holds the new value. */
	return 0;
}

/*
 * Writes a wrap=hard textarea's submission value with line feeds inserted at
 * its visual soft-wrap boundaries.
 *
 * Leaves *wrapped as 0 when the textarea is disconnected or has no laid-out
 * box, so the caller can fall back to the unwrapped control value.
 */
int
page_textarea_wrapped_value(
	void *context,
	struct dom_element *element,
	struct wb_units *out,
	int *wrapped)
{
	struct page *page;
	struct layout_tree *tree;
	const struct layout_box *box;
	struct wb_units value;
	struct layout_shown shown;
	struct layout_text_lines lines;
	struct layout_text_line row;
	layout_unit left;
	layout_unit top;
	size_t source_start;
	size_t source_end;
	uint16_t newline;
	int connected;
	int laid_out;
	int in_tree;
	int found;
	int error;

	/* Defaults to unwrapped until a laid-out box supplies line breaks. */
	page = (struct page *)context;
	*wrapped = 0;
	if (page == NULL || element == NULL)
		return 0;
	connected = dom_is_connected(&element->node);
	if (!connected)
		return 0;

	/* Brings layout up to date before reading the textarea's box geometry. */
	laid_out = page_layout_current(page);
	if (!laid_out || !page->laid_out)
		return 0;

	/* Locates the textarea's layout box in its owning document's tree. */
	in_tree = page_frame_tree(page, element->node.document, &tree, &left, &top);
	if (!in_tree)
		return 0;
	box = layout_box_of(tree, &element->node);
	if (box == NULL || box->style == NULL)
		return 0;

	/* Reads the normalized API value without mutating the control state. */
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&value);
		return error;
	}

	/* Empty text needs no line walk. */
	wb_units_clear(out);
	if (value.length == 0) {
		wb_units_release(&value);
		*wrapped = 1;
		return 0;
	}

	/* Applies text-transform only for visual line breaking while copying original units. */
	layout_shown_init(&shown);
	error = layout_shown_transform(box->style->text_transform, value.data, value.length, &shown);
	if (error != 0) {
		layout_shown_release(&shown);
		wb_units_release(&value);
		return error;
	}

	/* Walks each visual line and appends a line feed at every soft wrap and hard break. */
	newline = 0x0aU;
	layout_text_lines_begin(&lines, tree, box->style, box->width, shown.text.data, shown.text.length);
	for (;;) {
		error = layout_text_lines_next(&lines, &row, &found);
		if (error != 0 || !found)
			break;
		source_start = layout_shown_source(&shown, row.start);
		source_end = layout_shown_source(&shown, row.end);
		if (source_end > source_start) {
			error = wb_units_append(out, value.data + source_start, source_end - source_start);
			if (error != 0)
				break;
		}
		if (row.soft || row.end < shown.text.length) {
			error = wb_units_append(out, &newline, 1);
			if (error != 0)
				break;
		}
	}

	/* Releases temporary text buffers before reporting the outcome. */
	layout_shown_release(&shown);
	wb_units_release(&value);
	if (error != 0)
		return error;

	/* Succeeded: out holds the visually wrapped submission value. */
	*wrapped = 1;
	return 0;
}

/* Does what a key does in a text control (page_edit_key): text is what it types (NULL: nothing), edit how it edits otherwise. */
static int
form_edit_key(
	struct page *page,
	struct dom_element *element,
	const char *key,
	const char *text,
	unsigned modifiers,
	int edit,
	int *handled)
{
	struct wb_units typed;
	struct dom_element *editable;
	int canceled;
	int number;
	int extend;
	int kind;
	int error;

	/* A number's arrows up and down step its value unless an input method is composing. */
	number = form_number(element);
	if (number && (edit == FORM_EDIT_UP || edit == FORM_EDIT_DOWN)) {
		if (element->control != NULL && element->control->composing) {
			*handled = 0;
			return 0;
		}
		*handled = 1;
		error = form_number_step(page, element, edit == FORM_EDIT_UP);
		return error;
	}

	/* What an input method was composing goes into the value before the key's own edit. */
	error = form_compose_finish(page, element);
	if (error != 0)
		return error;
	editable = form_editable(page);
	if (editable != element) {
		*handled = 1;
		return 0;
	}

	/* Text the key types goes in at the caret; Enter is a line break whatever text comes with it. */
	kind = dom_control_kind(element);
	if (text != NULL && strcmp(key, "Enter") != 0) {
		*handled = 1;
		error = page_text_units(text, 1, &typed);
		if (error == 0)
			error = form_type(page, element, &typed);
		wb_units_release(&typed);
		return error;
	}

	/* A new line in a textarea. */
	if (text != NULL || edit == FORM_EDIT_NEWLINE) {
		if (kind == DOM_CONTROL_TEXTAREA) {
			*handled = 1;
			error = form_new_line(page, element);
			return error;
		}

		/* In a field the page hears of the line break, and Enter keeps its default action (the submission) unless that is canceled or the focus left the field. */
		error = form_before(page, element, "insertLineBreak", NULL, 0, &canceled);
		if (error != 0)
			return error;
		editable = page_focused_element(page);
		if (canceled || editable != element)
			*handled = 1;
		return 0;
	}

	/* A move of the caret, which selects with Shift. */
	*handled = 1;
	if (edit >= FORM_EDIT_LEFT && edit <= FORM_EDIT_DOWN) {
		extend = 0;
		if ((modifiers & BIND_MOD_SHIFT) != 0U)
			extend = 1;
		error = form_move(page, element, edit, extend);
		return error;
	}

	/* Page Up and Down, which move the caret and the text by the same lines. */
	if (edit == FORM_EDIT_PAGE_UP || edit == FORM_EDIT_PAGE_DOWN) {
		extend = 0;
		if ((modifiers & BIND_MOD_SHIFT) != 0U)
			extend = 1;
		error = form_move_page(page, element, edit == FORM_EDIT_PAGE_DOWN ? FORM_EDIT_DOWN : FORM_EDIT_UP, extend);
		return error;
	}

	/* The other edits. */
	error = form_edit(page, element, edit);
	if (error != 0)
		return error;

	/* Succeeded: the key was the control's. */
	return 0;
}

/*
 * Shows the text an input method composes in a control (page_compose): it
 * stands in the value, in place of what was composed before or else of what is
 * selected, with its cursor and its chosen part selected. The page hears of
 * it between the keydown and keyup of the key an input method takes.  A
 * cursor of KA_COMPOSE_BARE is at begin, in text composed bare.
 */
static int
form_compose(
	struct page *page,
	struct dom_element *element,
	const char *text,
	int begin,
	int cursor)
{
	struct dom_control *control;
	struct dom_element *composes;
	struct wb_units composed;
	struct wb_units before;
	struct wb_units chosen;
	size_t length;
	size_t cursor_units;
	size_t begin_units;
	size_t start;
	size_t end;
	int found;
	int caret;
	int bare;
	int differs;
	int error;

	/* Text composed bare has its cursor at begin. */
	bare = 0;
	if (begin >= 0 && cursor == KA_COMPOSE_BARE) {
		cursor = begin;
		bare = 1;
	}

	/* The text as UTF-16, without line breaks (it shows on one line). */
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;
	error = page_text_units(text, 0, &composed);
	if (error != 0) {
		wb_units_release(&composed);
		return error;
	}

	/* The input method's cursor shows unless it hides it or a part is chosen. */
	caret = 0;
	if (cursor >= 0 &&
	    !(begin >= 0 && begin < cursor))
		caret = 1;

	/* The cursor in units: as many as the bytes before it make (the end when it is hidden or past it). */
	length = strlen(text);
	if (cursor < 0 || (size_t)cursor > length)
		cursor = (int)length;
	wb_units_init(&before);
	error = wb_utf8_to_units((const unsigned char *)text, (size_t)cursor, &before);
	cursor_units = before.length;
	wb_units_release(&before);

	/* The chosen part's start in units (at the cursor when there is none). */
	begin_units = cursor_units;
	if (error == 0 && begin >= 0 && begin < cursor) {
		wb_units_init(&chosen);
		error = wb_utf8_to_units((const unsigned char *)text, (size_t)begin, &chosen);
		if (chosen.length < cursor_units)
			begin_units = chosen.length;
		wb_units_release(&chosen);
	}

	/* A dropped line break may have left the cursor past the end. */
	if (cursor_units > composed.length)
		cursor_units = composed.length;
	if (begin_units > cursor_units)
		begin_units = cursor_units;

	/* Nothing composed and nothing to compose is nothing to tell. */
	if (error != 0 || (!control->composing && composed.length == 0)) {
		wb_units_release(&composed);
		return error;
	}

	/* Whether the cursor shows, and whether the text is bare, are only drawn: a change of them alone tells the page nothing. */
	if (control->compose_caret != caret || control->compose_bare != bare) {
		control->compose_caret = caret;
		control->compose_bare = bare;
		page->focus_generation++;
	}

	/* Neither is the text composed already, with its cursor where it is. */
	if (control->composing && composed.length == control->composed.length && cursor_units == control->compose_cursor && begin_units == control->compose_begin) {
		differs = 0;
		if (composed.length != 0)
			differs = memcmp(composed.data, control->composed.data, composed.length * sizeof(uint16_t));
		error = form_compose_range(element, &start, &end, &found);
		if (error != 0 || (differs == 0 && found)) {
			wb_units_release(&composed);
			return error;
		}
	}

	/* The key; a listener of it that set the value ends the composition told so far, as between two updates. */
	error = page_process_key(page, "keydown");
	if (error == 0)
		error = page_compose_settle(page);

	/* The composition, while the control still takes it and there is something to tell, then the key's release. */
	composes = page_compose_element(page);
	if (error == 0 && composes == element && (control->composing || composed.length != 0))
		error = form_compose_update(page, element, &composed, begin_units, cursor_units);
	if (error == 0)
		error = page_process_key(page, "keyup");
	wb_units_release(&composed);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the text. */
	return 0;
}

/* Carries out the composition of a text in a control, between the key's events (form_compose, form_commit_text). */
static int
form_compose_update(
	struct page *page,
	struct dom_element *element,
	const struct wb_units *composed,
	size_t begin_units,
	size_t cursor_units)
{
	struct dom_control *control;
	struct form_selection stood;
	int canceled;
	int refused;
	int goes;
	int error;

	/* The first text starts a composition; a later one replaces what is composed, which is selected meanwhile as the browsers have it. */
	control = element->control;
	form_selection_note(element, &stood);
	if (!control->composing) {
		error = form_compose_start(page, element);
	} else {
		error = form_compose_select(page, element);
	}

	/* The page hears of the text, then of the edit, unless a listener ended the composition. */
	goes = form_compose_goes(page, element);
	if (error == 0 && goes)
		error = form_compose_told(page, element, composed);
	goes = form_compose_goes(page, element);
	if (error == 0 && goes)
		error = form_before(page, element, "insertCompositionText", composed, 1, &canceled);
	goes = form_compose_goes(page, element);
	if (error != 0 || !goes) {
		return error;
	}

	/* The text goes into the value, its chosen part selected; maxlength and a number's filter wait for the commit. */
	error = form_compose_put(page, element, composed->data, composed->length);
	if (error != 0)
		return error;
	if (cursor_units > control->compose_length)
		cursor_units = control->compose_length;
	if (begin_units > cursor_units)
		begin_units = cursor_units;
	control->compose_begin = begin_units;
	control->compose_cursor = cursor_units;
	dom_control_select(control, control->compose_start + begin_units, control->compose_start + cursor_units, 0);
	form_textarea_reveal(page, element);

	/* No text ends the composing: it is offered as an empty one, and input carries none. */
	if (composed->length == 0) {
		error = form_compose_note(page, element);
		if (error == 0)
			error = form_offer(page, element, composed, &refused);
		goes = form_compose_goes(page, element);
		if (error == 0 && goes) {
			error = form_changed(page, element, "insertCompositionText", NULL, 0, 1, &stood);
			if (error == 0)
				error = form_compose_over(page, element);
		}
		return error;
	}

	/* The page hears of the change. */
	error = form_changed(page, element, "insertCompositionText", composed->data, composed->length, 1, &stood);
	if (error != 0)
		return error;

	/* Succeeded: the composed text is in the value. */
	return 0;
}

/* Tells the page that an input method starts to compose in a control, with the text that is selected there. */
static int
form_compose_start(
	struct page *page,
	struct dom_element *element)
{
	struct dom_control *control;
	struct wb_units value;
	const uint16_t *selected;
	size_t start;
	size_t end;
	int backward;
	int error;

	/* The selection of the value. */
	control = element->control;
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&value);
		return error;
	}
	dom_control_selection(control, value.length, &start, &end, &backward);

	/* Its text (an empty value has none to point into). */
	selected = NULL;
	if (end > start)
		selected = value.data + start;

	/* The page hears of it; from now on it is owed the end. */
	control->composing = 1;
	control->compose_length = 0;
	control->compose_begin = 0;
	control->compose_cursor = 0;
	wb_units_clear(&control->composed);
	wb_units_clear(&control->compose_replaced);
	error = bind_fire_composition_event(page_input_window(page, &element->node), &element->node, "compositionstart", selected, end - start);
	wb_units_release(&value);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the composition. */
	return 0;
}

/* Tells the page the text an input method composes in a control now, which compositionend tells again. */
static int
form_compose_told(
	struct page *page,
	struct dom_element *element,
	const struct wb_units *text)
{
	int skipped;
	int error;

	/* The text is kept. */
	wb_units_clear(&element->control->composed);
	error = wb_units_append(&element->control->composed, text->data, text->length);
	if (error != 0)
		return error;

	/* The event, when somebody hears it. */
	skipped = bind_event_skip(page_input_window(page, &element->node), &element->node, "compositionupdate");
	if (skipped)
		return 0;
	error = bind_fire_composition_event(page_input_window(page, &element->node), &element->node, "compositionupdate", text->data, text->length);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the text. */
	return 0;
}

/* Tells the page that the composition it was told of in a control ended, with the text it was last told of; nothing when it was told of none. */
static int
form_compose_over(
	struct page *page,
	struct dom_element *element)
{
	struct wb_units text;
	int reachable;
	int error;

	/* Told once. */
	if (!element->control->composing)
		return 0;

	/* Composed text still unrecorded (a listener took the control away) is the value's own from now on, an edit like any other. */
	if (element->control->compose_length != 0) {
		error = form_compose_note(page, element);
		if (error != 0)
			return error;
	}
	element->control->composing = 0;

	/* A composition that ends, committed or not, is where the undo's joining of edits stops. */
	element->control->undo_open = 0;

	/* A control whose window is gone hears nothing. */
	reachable = form_reachable(page, element);
	if (!reachable)
		return 0;

	/* The event, whose text is the caller's as a listener may start another composition. */
	wb_units_init(&text);
	error = wb_units_append(&text, element->control->composed.data, element->control->composed.length);
	if (error == 0)
		error = bind_fire_composition_event(page_input_window(page, &element->node), &element->node, "compositionend", text.data, text.length);
	wb_units_release(&text);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the end. */
	return 0;
}

/* Tells whether a control's composition goes on: the page is owed its end and the control still takes text with the focus. */
static int
form_compose_goes(
	struct page *page,
	const struct dom_element *element)
{
	int keeps;

	/* Ended already. */
	if (!element->control->composing)
		return 0;

	/* A control being blurred has no focus, which is not another one's. */
	keeps = form_keeps_focus(page, element);
	if (!keeps)
		return 0;

	/* Succeeded: it goes on. */
	return 1;
}

/* Finds the part of a control's value that an input method composes: *found says there is one, from *start to *end. */
static int
form_compose_range(
	struct dom_element *element,
	size_t *start,
	size_t *end,
	int *found)
{
	struct wb_units value;
	int error;

	/* A control that composes none has no value to read. */
	*found = 0;
	*start = 0;
	*end = 0;
	if (element->control->compose_length == 0)
		return 0;

	/* The range, within the value as it is. */
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error == 0)
		*found = dom_control_composed(element->control, value.length, start, end);
	wb_units_release(&value);
	if (error != 0)
		return error;

	/* Succeeded: the composed part is found, or there is none. */
	return 0;
}

/* Selects what an input method composes in a control, which is about to be replaced. */
static int
form_compose_select(
	struct page *page,
	struct dom_element *element)
{
	size_t start;
	size_t end;
	int found;
	int error;

	/* The composed part, if the value still holds it. */
	error = form_compose_range(element, &start, &end, &found);
	if (error != 0)
		return error;
	if (!found)
		return 0;

	/* The control is painted again with it selected. */
	dom_control_select(element->control, start, end, 0);
	page->focus_generation++;

	/* Succeeded: it is selected. */
	return 0;
}

/*
 * Puts a text where an input method composes in a control: in place of what it
 * composed, or else of what is selected, which is kept for the undo.  The text
 * is the composition's from then on, the caret after it.
 */
static int
form_compose_put(
	struct page *page,
	struct dom_element *element,
	const uint16_t *data,
	size_t length)
{
	struct dom_control *control;
	struct wb_units value;
	size_t start;
	size_t end;
	size_t kept;
	size_t inserted;
	int backward;
	int composed;
	int error;

	/* The value as it is. */
	control = element->control;
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&value);
		return error;
	}

	/* The first text takes the place of the selection, which the undo gives back. */
	composed = dom_control_composed(control, value.length, &start, &end);
	if (!composed) {
		dom_control_selection(control, value.length, &start, &end, &backward);
		wb_units_clear(&control->compose_replaced);
		if (end > start)
			error = wb_units_append(&control->compose_replaced, value.data + start, end - start);
		if (error != 0) {
			wb_units_release(&value);
			return error;
		}
		control->compose_before_start = start;
		control->compose_before_end = end;
		control->compose_before_backward = backward;
		control->compose_open = control->undo_open;
	}

	/* The text goes in. */
	kept = value.length - (end - start);
	error = form_splice(element, &value, start, end, data, length);
	wb_units_release(&value);
	if (error != 0)
		return error;

	/* What the control keeps of it (a textarea's line breaks are all made line feeds) is what is composed. */
	inserted = 0;
	if (control->value.length > kept)
		inserted = control->value.length - kept;
	control->compose_start = start;
	control->compose_length = inserted;
	dom_control_collapse(control, start + inserted);
	page->focus_generation++;

	/* Succeeded: the value holds the text. */
	return 0;
}

/*
 * Records for the undo what a composition made of a control's value, as one
 * edit, and forgets where it stands: the text is the value's own from now on.
 * Called before the input event of the composition's end.
 */
static int
form_compose_note(
	struct page *page,
	struct dom_element *element)
{
	struct dom_control *control;
	struct wb_units value;
	const uint16_t *went;
	size_t start;
	size_t end;
	size_t inserted;
	int composed;
	int reachable;
	int error;

	/* What stands where the composition is. */
	control = element->control;
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&value);
		return error;
	}
	composed = dom_control_composed(control, value.length, &start, &end);
	went = NULL;
	inserted = 0;
	if (composed) {
		went = value.data + start;
		inserted = end - start;
	}

	/* A control the page shows no more records nothing, and the edits before no longer apply to its value. */
	reachable = form_reachable(page, element);
	if (!reachable) {
		control->text_serial++;
	} else if (inserted != 0 || control->compose_replaced.length != 0) {
		error = bind_undo_note(page_input_window(page, &element->node), element, BIND_EDIT_COMPOSE, control->compose_start,
		    control->compose_replaced.data, control->compose_replaced.length, went, inserted, control->compose_before_start,
		    control->compose_before_end, control->compose_before_backward, control->text_serial, control->compose_open);
	}
	wb_units_release(&value);
	if (error != 0)
		return error;

	/* The composition's text is the value's, and the next edit is a step of its own. */
	control->compose_length = 0;
	control->undo_open = 0;

	/* Succeeded: the history holds the composition. */
	return 0;
}

/*
 * Gives in fit (initialized) what a control takes of a text put where an input
 * method composes, or of what is selected when it composes none: *found says
 * it composes, and *start and *end what the text replaces.
 */
static int
form_compose_fit(
	struct dom_element *element,
	const struct wb_units *text,
	struct wb_units *fit,
	size_t *start,
	size_t *end,
	int *found)
{
	struct wb_units value;
	int backward;
	int error;

	/* The whole text. */
	wb_units_clear(fit);
	error = wb_units_append(fit, text->data, text->length);
	if (error != 0)
		return error;

	/* What it replaces in the value as it is now. */
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&value);
		return error;
	}
	*found = dom_control_composed(element->control, value.length, start, end);
	if (!*found)
		dom_control_selection(element->control, value.length, start, end, &backward);

	/* No more of it than the control takes. */
	error = form_fit(element, &value, *start, *end, fit);
	wb_units_release(&value);
	if (error != 0)
		return error;

	/* Succeeded: fit holds what goes in. */
	return 0;
}

/*
 * Ends a composition in a control with the text it commits, in place of what
 * was composed: the page hears of it as of typing, and compositionend.  What
 * maxlength leaves no room for is cut from it, and a number input takes only
 * what can make a number.
 */
static int
form_compose_commit(
	struct page *page,
	struct dom_element *element,
	const struct wb_units *text)
{
	struct dom_control *control;
	int ending;
	int error;

	/* The page hears of the text and it goes in; a listener that ends the composition meanwhile commits nothing more. */
	control = element->control;
	ending = control->compose_ending;
	control->compose_ending = 1;
	error = form_compose_enter(page, element, text);
	control->compose_ending = ending;
	if (error != 0)
		return error;

	/* The composition is over. */
	error = form_compose_over(page, element);
	if (error != 0)
		return error;

	/* Succeeded: the composition has ended. */
	return 0;
}

/* Tells the page of a committed text and puts it in (form_compose_commit), stopping where a listener ended the composition. */
static int
form_compose_enter(
	struct page *page,
	struct dom_element *element,
	const struct wb_units *text)
{
	static const uint16_t empty_unit[1] = { 0 };
	struct wb_units fit;
	struct form_selection stood;
	const uint16_t *data;
	size_t start;
	size_t end;
	int found;
	int canceled;
	int refused;
	int goes;
	int error;

	/* What was composed is selected; the page hears of the text, then of the edit, with the whole of it. */
	form_selection_note(element, &stood);
	error = form_compose_select(page, element);
	if (error == 0)
		error = form_compose_told(page, element, text);
	goes = form_compose_goes(page, element);
	if (error != 0 || !goes)
		return error;
	error = form_before(page, element, "insertCompositionText", text, 1, &canceled);
	goes = form_compose_goes(page, element);
	if (error != 0 || !goes)
		return error;

	/* textInput offers what the control takes of it, and can refuse it: what was composed stays. */
	wb_units_init(&fit);
	error = form_compose_fit(element, text, &fit, &start, &end, &found);
	if (error == 0)
		error = form_offer(page, element, &fit, &refused);
	goes = form_compose_goes(page, element);
	if (error != 0 || !goes) {
		wb_units_release(&fit);
		return error;
	}
	if (refused) {
		wb_units_release(&fit);
		error = form_compose_range(element, &start, &end, &found);
		if (error != 0 || !found)
			return error;
		dom_control_collapse(element->control, end);
		error = form_compose_note(page, element);
		return error;
	}

	/* The listeners may have changed the value: what goes in is cut from the whole text again. */
	error = form_compose_fit(element, text, &fit, &start, &end, &found);
	if (error != 0 || (fit.length == 0 && !found && start == end)) {
		wb_units_release(&fit);
		return error;
	}
	error = form_compose_put(page, element, fit.data, fit.length);
	if (error == 0)
		error = form_compose_note(page, element);
	if (error == 0) {
		form_textarea_reveal(page, element);
		data = fit.data;
		if (fit.length == 0)
			data = empty_unit;
		error = form_changed(page, element, "insertCompositionText", data, fit.length, 1, &stood);
	}
	wb_units_release(&fit);
	if (error != 0)
		return error;

	/* Succeeded: the text is in the value. */
	return 0;
}

/* Gives in composed (initialized) the text an input method composes in a control, and says whether the control takes less of it than it holds. */
static int
form_compose_cut_short(
	struct dom_element *element,
	struct wb_units *composed,
	int *cut)
{
	struct wb_units value;
	struct wb_units fit;
	size_t start;
	size_t end;
	int found;
	int differs;
	int error;

	/* The composed text. */
	*cut = 0;
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	found = 0;
	if (error == 0)
		found = dom_control_composed(element->control, value.length, &start, &end);
	if (error == 0 && found)
		error = wb_units_append(composed, value.data + start, end - start);
	wb_units_release(&value);
	if (error != 0 || !found)
		return error;

	/* What the control would take of it. */
	wb_units_init(&fit);
	error = form_compose_fit(element, composed, &fit, &start, &end, &found);
	if (error == 0) {
		differs = fit.length != composed->length;
		if (!differs && fit.length != 0)
			differs = memcmp(fit.data, composed->data, fit.length * sizeof(uint16_t));
		if (differs)
			*cut = 1;
	}
	wb_units_release(&fit);
	if (error != 0)
		return error;

	/* Succeeded: cut says whether it must be cut. */
	return 0;
}

/* Commits an input method's text to a control (page_commit_text), between the key's events. */
static int
form_commit(
	struct page *page,
	struct dom_element *element,
	const char *text,
	uint32_t before,
	uint32_t after)
{
	struct dom_control *control;
	int error;

	/* A deletion around the caret alone is no key's, as in an editing host. */
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;
	if (text[0] == '\0' && !control->composing) {
		error = form_commit_text(page, element, text, before, after);
		return error;
	}

	/* The key; a listener of it that set the value ends the composition told so far. */
	error = page_process_key(page, "keydown");
	if (error == 0)
		error = page_compose_settle(page);

	/* The commit, then the key's release. */
	if (error == 0)
		error = form_commit_text(page, element, text, before, after);
	if (error == 0)
		error = page_process_key(page, "keyup");
	if (error != 0)
		return error;

	/* Succeeded: the text is committed. */
	return 0;
}

/* Carries out the commit of a text to a control, between the key's events (form_commit). */
static int
form_commit_text(
	struct page *page,
	struct dom_element *element,
	const char *text,
	uint32_t before,
	uint32_t after)
{
	struct dom_control *control;
	struct dom_element *composes;
	struct wb_units committed;
	struct wb_units nothing;
	int deletes;
	int error;

	/* A composition that nothing takes the place of, or that bytes around the caret are deleted with, is taken out first. */
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;
	deletes = 0;
	if (before != 0U || after != 0U)
		deletes = 1;
	composes = page_compose_element(page);
	if (control->composing && composes == element && (text[0] == '\0' || deletes)) {
		wb_units_init(&nothing);
		error = form_compose_update(page, element, &nothing, 0, 0);
		if (error != 0)
			return error;
	}

	/* The bytes around the caret it asks to delete, unless a listener took the control away. */
	if (deletes) {
		composes = page_text_element(page);
		error = 0;
		if (composes == element)
			error = form_remove_around(page, element, before, after);
		if (error != 0)
			return error;
	}

	/* No text is no more. */
	if (text[0] == '\0')
		return 0;

	/* A control a listener took away, or that takes no more text, gets none. */
	composes = page_text_element(page);
	if (composes != element) {
		error = form_compose_over(page, element);
		return error;
	}

	/* The text ends a composition when there is one; else it goes in like typing. */
	error = page_text_units(text, 1, &committed);
	if (error == 0) {
		if (control->composing) {
			error = form_compose_commit(page, element, &committed);
		} else {
			error = form_type(page, element, &committed);
		}
	}
	wb_units_release(&committed);
	if (error != 0)
		return error;

	/* Succeeded: the text is committed. */
	return 0;
}

/*
 * Takes what is selected in a control, and before and after bytes of UTF-8
 * around its caret, out of its value for an input method: an edit the page
 * hears of, and can cancel.
 */
static int
form_remove_around(
	struct page *page,
	struct dom_element *element,
	uint32_t before,
	uint32_t after)
{
	struct dom_control *control;
	struct dom_element *composes;
	struct form_selection stood;
	const char *kind;
	int canceled;
	int changed;
	int cut;
	int error;

	/* What the removal is called: of what follows the caret when only that is asked for. */
	control = element->control;
	kind = "deleteContentBackward";
	if (before == 0U && after != 0U && control->caret == control->anchor)
		kind = "deleteContentForward";

	/* The page hears of it first. */
	error = form_before(page, element, kind, NULL, 0, &canceled);
	if (error != 0)
		return error;
	composes = page_text_element(page);
	if (canceled || composes != element)
		return 0;

	/* What is selected, then the bytes around the caret. */
	form_selection_note(element, &stood);
	error = form_cut_selection(page, element, BIND_EDIT_AROUND, &cut);
	if (error != 0)
		return error;
	error = form_delete_around(page, element, before, after, &changed);
	if (error != 0)
		return error;
	if (!changed && !cut)
		return 0;

	/* The page hears of the change. */
	error = form_changed(page, element, kind, NULL, 0, 0, &stood);
	if (error != 0)
		return error;

	/* Succeeded: the text is out of the value. */
	return 0;
}

/*
 * Ends what an input method was composing in a control, the text staying in
 * the value: compositionend fires, and the undo records it; nothing when it
 * composes nothing.  A text the control does not take whole (past maxlength,
 * or not of a number) is committed instead, which cuts it.
 */
static int
form_compose_finish(
	struct page *page,
	struct dom_element *element)
{
	struct dom_control *control;
	struct wb_units composed;
	size_t start;
	size_t end;
	int found;
	int keeps;
	int cut;
	int error;

	/* Nothing composed. */
	control = element->control;
	if (control == NULL || !control->composing)
		return 0;

	/* The session's change tells the program that the input method's own composing must go too, as the page took it. */
	page->document->compose_session++;
	error = form_compose_range(element, &start, &end, &found);
	if (error != 0)
		return error;

	/* What the control takes only part of is committed, unless that is what is being told now. */
	keeps = form_keeps_focus(page, element);
	if (found && keeps && !control->compose_ending) {
		wb_units_init(&composed);
		cut = 0;
		error = form_compose_cut_short(element, &composed, &cut);
		if (error == 0 && cut) {
			error = form_compose_commit(page, element, &composed);
			wb_units_release(&composed);
			return error;
		}
		wb_units_release(&composed);
		if (error != 0)
			return error;
	}

	/* The text stays: the caret goes to its end unless a script moved it, and the undo records the composition. */
	if (found) {
		if (control->anchor == start + control->compose_begin && control->caret == start + control->compose_cursor)
			dom_control_collapse(control, end);
		error = form_compose_note(page, element);
		if (error != 0)
			return error;
		page->focus_generation++;
	} else {
		/* A script dropped what was composed, which ends empty. */
		wb_units_clear(&control->composed);
	}

	/* The composition is over. */
	error = form_compose_over(page, element);
	if (error != 0)
		return error;

	/* Succeeded: the composed text is in the value. */
	return 0;
}

/* Finds the focused element when it is a text control that takes typing (NULL otherwise). */
static struct dom_element *
form_editable(
	struct page *page)
{
	struct dom_element *element;
	int types;

	/* The focused element, still in the document that has the focus (the page's own, or an iframe's). */
	element = page_focused_element(page);
	if (element == NULL)
		return NULL;

	/* A control that takes typing. */
	types = form_types(element);
	if (!types)
		return NULL;

	/* The control. */
	return element;
}

/*
 * Tells whether a text control holds a secret: a password field, or one that
 * was until a page's "show the password" changed its type.
 */
static int
form_secret(
	const struct dom_element *element)
{
	int kind;

	/* A password field. */
	kind = dom_control_kind(element);
	if (kind == DOM_CONTROL_PASSWORD)
		return 1;

	/* One that was. */
	if (element->control != NULL && element->control->was_password)
		return 1;

	/* An ordinary field. */
	return 0;
}

/* Tells whether an element is a control whose value is a text the user edits: a text control, and not a widget that reads as a text field (a color, a file, a date or a time). */
static int
form_holds_text(
	const struct dom_element *element)
{
	int kind;
	int text;
	int widget;

	/* A text control. */
	kind = dom_control_kind(element);
	text = form_is_text(kind);
	if (!text)
		return 0;

	/* Not a widget. */
	widget = form_widget(element);
	return !widget;
}

/* Tells whether an element is a text control that takes typing: neither a widget, nor disabled, nor read-only. */
static int
form_types(
	const struct dom_element *element)
{
	struct vm_string *read_only;
	int holds;
	int disabled;

	/* A text control that is no widget. */
	holds = form_holds_text(element);
	if (!holds)
		return 0;

	/* Neither disabled nor read-only. */
	disabled = form_disabled(element);
	if (disabled)
		return 0;
	read_only = dom_attribute_ascii(element, "readonly");
	if (read_only != NULL)
		return 0;

	/* The control takes typing. */
	return 1;
}

/* Tells whether an element's document is still shown, so that its window can be told of an edit: the page's own, or one of an iframe the page shows. */
static int
form_reachable(
	struct page *page,
	const struct dom_element *element)
{
	int shown;

	/* The page's own window stays. */
	if (element->node.document == page->document)
		return 1;

	/* An iframe's goes with it. */
	(void)page_frame_owner(page, element->node.document, &shown);
	return shown;
}

/*
 * Tells whether a text control may still be edited after the page's
 * listeners ran for an edit of it: it is in the document and takes typing,
 * and the focus did not go to another element (a removal is not carried out
 * in one the page did not hear about).
 */
static int
form_keeps_focus(
	struct page *page,
	const struct dom_element *element)
{
	const struct dom_element *focused;
	int reachable;
	int connected;
	int types;

	/* Still a text control of a document the page shows. */
	reachable = form_reachable(page, element);
	if (!reachable)
		return 0;
	connected = dom_is_connected(&element->node);
	if (!connected)
		return 0;
	types = form_types(element);
	if (!types)
		return 0;

	/* With the focus, or without another that has it. */
	focused = page_focused_element(page);
	return focused == NULL || focused == element;
}

/* Tells whether a kind of control is edited as text. */
static int
form_is_text(
	int kind)
{
	/* A field, a password field, a textarea. */
	if (kind == DOM_CONTROL_TEXT)
		return 1;
	if (kind == DOM_CONTROL_PASSWORD)
		return 1;
	if (kind == DOM_CONTROL_TEXTAREA)
		return 1;

	/* The other kinds are not. */
	return 0;
}

/* Tells whether an element is an input of one of the widget types (form_widget_types). */
static int
form_widget(
	const struct dom_element *element)
{
	struct vm_string *type;
	size_t index;
	int same;

	/* Only an input with a type is one. */
	if (element->tag != DOM_TAG_INPUT)
		return 0;
	type = dom_attribute_ascii(element, "type");
	if (type == NULL)
		return 0;

	/* The type's name, in any case. */
	for (index = 0; form_widget_types[index] != NULL; index++) {
		same = form_equal_folded(type, form_widget_types[index]);
		if (same)
			return 1;
	}

	/* Another type. */
	return 0;
}

/* Tells whether an element is a number input (its type in any case). */
static int
form_number(
	const struct dom_element *element)
{
	struct vm_string *type;
	int same;

	/* Only an input with a type is one. */
	if (element->tag != DOM_TAG_INPUT)
		return 0;
	type = dom_attribute_ascii(element, "type");
	if (type == NULL)
		return 0;

	/* The type's name. */
	same = form_equal_folded(type, "number");
	return same;
}

/*
 * Keeps of text typed into a number input what Chromium lets in: the
 * digits, one point with no exponent before it, one exponent (e or E),
 * and a sign while there is no exponent, else just after it (a minus also
 * at the start); full-width digits, point and signs (an input method's)
 * become ASCII.  value is the value without its selection, caret where
 * the text goes in.
 */
static void
form_number_keep(
	const struct wb_units *value,
	size_t caret,
	struct wb_units *typed)
{
	size_t index;
	size_t kept;
	uint16_t unit;
	uint16_t last;
	int point;
	int exponent;
	int exponent_before;
	int keep;

	/* What the value has: a point, an exponent, and whether one is before the caret. */
	point = 0;
	exponent = 0;
	exponent_before = 0;
	for (index = 0; index < value->length; index++) {
		unit = value->data[index];
		if (unit == '.')
			point = 1;
		if (unit == 'e' || unit == 'E') {
			exponent = 1;
			if (index < caret)
				exponent_before = 1;
		}
	}

	/* The character before the caret, which a sign after an exponent needs. */
	last = 0;
	if (caret > 0 && caret <= value->length)
		last = value->data[caret - 1];

	/* Character by character, what may go in where the text has got to. */
	kept = 0;
	for (index = 0; index < typed->length; index++) {
		unit = typed->data[index];
		if ((unit >= 0xff10U && unit <= 0xff19U) || unit == 0xff0bU || unit == 0xff0dU || unit == 0xff0eU)
			unit = (uint16_t)(unit - 0xfee0U);
		keep = 0;
		if (unit >= '0' && unit <= '9')
			keep = 1;
		else if (unit == '.')
			keep = !point && !exponent_before;
		else if (unit == 'e' || unit == 'E')
			keep = !exponent;
		else if (unit == '-')
			keep = !exponent || (caret == 0 && kept == 0) || last == 'e' || last == 'E';
		else if (unit == '+')
			keep = !exponent || last == 'e' || last == 'E';
		if (!keep)
			continue;
		if (unit == '.')
			point = 1;
		if (unit == 'e' || unit == 'E') {
			exponent = 1;
			exponent_before = 1;
		}
		typed->data[kept] = unit;
		kept++;
		last = unit;
	}

	/* The text is what was kept. */
	typed->length = kept;
}

/* Places a number on the steps counted from a base, matching decimal steps within a few units in the last place. */
static void
form_number_step_place(
	double number,
	double base,
	double step,
	double *index,
	int *aligned)
{
	double difference;
	double slack;

	/* A binary fraction misses a decimal step by the rounding of its parts. */
	difference = number - base;
	*index = floor(difference / step + 0.5);
	slack = 4.0 * DBL_EPSILON * fmax(fabs(number), fabs(base));
	*aligned = fabs(difference - *index * step) <= slack;
	if (!*aligned)
		*index = floor(difference / step);
}

/* Counts the digits after the point of a number's shortest decimal text. */
static int
form_number_decimals(
	double number,
	int *decimals)
{
	struct wb_buffer text;
	size_t index;
	int after;
	int exponent;
	int negative;
	int point;
	int error;

	/* The number as scripts write it. */
	*decimals = 0;
	wb_buffer_init(&text);
	error = vm_number_to_text(number, 10, &text);
	if (error != 0) {
		wb_buffer_release(&text);
		return error;
	}

	/* The digits after the point, then the exponent moves it. */
	after = 0;
	point = 0;
	exponent = 0;
	negative = 0;
	for (index = 0; index < text.length && text.data[index] != 'e'; index++) {
		if (text.data[index] == '.')
			point = 1;
		else if (point)
			after++;
	}
	for (index++; index < text.length; index++) {
		if (text.data[index] == '-')
			negative = 1;
		else if (text.data[index] >= '0' && text.data[index] <= '9')
			exponent = exponent * 10 + (text.data[index] - '0');
	}
	wb_buffer_release(&text);
	after += negative ? exponent : -exponent;

	/* Succeeded: the count is read. */
	*decimals = after > 0 ? after : 0;
	return 0;
}

/* Computes the next value of a number input for an up or down arrow key; *moved says whether a new value was produced. */
static int
form_number_step_value(
	const struct dom_element *element,
	const struct wb_units *value,
	int up,
	struct wb_units *out,
	int *moved)
{
	struct vm_string *step_text;
	double step;
	double base;
	double low;
	double high;
	double smallest;
	double largest;
	double current;
	double result;
	double index;
	double scale;
	double scaled;
	int any;
	int has_low;
	int has_high;
	int had_number;
	int aligned;
	int decimals;
	int base_decimals;
	int finite;
	int error;

	/* The step size: step=any and invalid or missing steps move by 1. */
	*moved = 0;
	step = 1.0;
	step_text = dom_attribute_ascii(element, "step");
	any = step_text != NULL && form_equal_folded(step_text, "any");
	if (!any) {
		error = dom_input_attribute_number(element, DOM_INPUT_NUMBER, "step", &step);
		if (error == ENOMEM)
			return error;
		if (error != 0 || step <= 0.0)
			step = 1.0;
	}

	/* The step base is min, else the value attribute, else 0. */
	base = 0.0;
	low = 0.0;
	error = dom_input_attribute_number(element, DOM_INPUT_NUMBER, "min", &low);
	if (error == ENOMEM)
		return error;
	has_low = error == 0;
	if (has_low) {
		base = low;
	} else {
		error = dom_input_attribute_number(element, DOM_INPUT_NUMBER, "value", &base);
		if (error == ENOMEM)
			return error;
		if (error != 0)
			base = 0.0;
	}

	/* The upper bound, when present. */
	high = 0.0;
	error = dom_input_attribute_number(element, DOM_INPUT_NUMBER, "max", &high);
	if (error == ENOMEM)
		return error;
	has_high = error == 0;

	/* The first and last aligned steps within the bounds (step=any has no steps to align to). */
	smallest = low;
	if (has_low && !any) {
		form_number_step_place(low, base, step, &index, &aligned);
		if (!aligned)
			index += 1.0;
		smallest = base + index * step;
	}
	largest = high;
	if (has_high && !any) {
		form_number_step_place(high, base, step, &index, &aligned);
		largest = base + index * step;
	}

	/* The value to start from: an empty or unreadable value starts at 0, or where one step reaches the nearest bound. */
	current = 0.0;
	had_number = 0;
	if (value->length != 0) {
		error = dom_input_number(DOM_INPUT_NUMBER, value->data, value->length, &current);
		if (error == ENOMEM)
			return error;
		if (error == 0)
			had_number = 1;
		else
			current = 0.0;
	}
	if (!had_number) {
		if (has_low)
			current = fmax(current, up ? low - step : low + step);
		if (has_high)
			current = fmin(current, up ? high - step : high + step);
	}

	/* Moves by one step, snapping an unaligned value first, then clamps to max and min. */
	aligned = 1;
	if (!any)
		form_number_step_place(current, base, step, &index, &aligned);
	if (aligned)
		result = up ? current + step : current - step;
	else if (up)
		result = base + (index + 1.0) * step;
	else
		result = base + index * step;
	if (has_high && result > high)
		result = largest;
	if (has_low && result < low)
		result = smallest;

	/* A value beyond the bound the key moves toward goes to the bound itself. */
	if (up && has_low && current < low)
		result = low;
	if (!up && has_high && current > high)
		result = high;

	/* Rounds binary floating-point noise away from a stepped value (a bound is taken as it is written). */
	if (result != current && result != low && result != high) {
		error = form_number_decimals(step, &decimals);
		if (error != 0)
			return error;
		error = form_number_decimals(any ? current : base, &base_decimals);
		if (error != 0)
			return error;
		if (base_decimals > decimals)
			decimals = base_decimals;
		if (decimals <= 20) {
			scale = pow(10.0, (double)decimals);
			scaled = result * scale;
			if (fabs(scaled) < 9e15)
				result = floor(scaled + 0.5) / scale;
		}
	}

	/* Rejects non-finite results, moves in the wrong direction, and unchanged numbers. */
	finite = isfinite(result);
	if (!finite)
		return 0;
	if ((up && result < current) || (!up && result > current))
		return 0;
	if (had_number && result == current)
		return 0;

	/* Formats the stepped number. */
	error = dom_input_number_text(DOM_INPUT_NUMBER, result, out);
	if (error != 0)
		return error;

	/* Succeeded: out holds the new value. */
	*moved = 1;
	return 0;
}

/* Steps a number input's value for an up or down arrow key, firing beforeinput, input, and change. */
static int
form_number_step(
	struct page *page,
	struct dom_element *element,
	int up)
{
	struct wb_units current;
	struct wb_units next;
	struct wb_units ignored;
	int moved;
	int same;
	int canceled;
	int connected;
	int reachable;
	int error;

	/* Computes the stepped value from the current one. */
	wb_units_init(&current);
	wb_units_init(&next);
	moved = 0;
	error = dom_control_value(element, &current);
	if (error == 0)
		error = form_number_step_value(element, &current, up, &next, &moved);
	same = 0;
	if (error == 0 && moved && next.length == current.length)
		same = next.length == 0 || memcmp(next.data, current.data, next.length * sizeof(uint16_t)) == 0;
	wb_units_release(&current);
	if (error != 0 || !moved || same) {
		wb_units_release(&next);
		return error;
	}

	/* Tells the page before changing the value; a canceled beforeinput leaves everything untouched. */
	error = form_before(page, element, "insertText", NULL, 0, &canceled);
	if (error != 0 || canceled) {
		wb_units_release(&next);
		return error;
	}

	/* A listener that disconnected the element stops the update before writing or firing input. */
	connected = dom_is_connected(&element->node);
	reachable = form_reachable(page, element);
	if (!connected || !reachable) {
		wb_units_release(&next);
		return 0;
	}

	/* Writes the stepped value, collapses the caret at the end, and clears the pending edit so blur does not repeat change. */
	error = dom_control_set_value(element, next.data, next.length);
	wb_units_release(&next);
	if (error != 0)
		return error;

	/* A step is not undone, and the edits before it no longer apply to the value. */
	element->control->text_serial++;
	wb_units_init(&ignored);
	(void)dom_control_take_edit(element, &ignored);
	wb_units_release(&ignored);

	/* Repaints the control and fires a plain input Event. */
	page->focus_generation++;
	error = bind_fire_event(page_input_window(page, &element->node), &element->node, "input", BIND_EVENT_BUBBLES | BIND_EVENT_COMPOSED, &canceled);
	if (error != 0)
		return error;

	/* Fires change if the element is still connected in a shown document. */
	connected = dom_is_connected(&element->node);
	reachable = form_reachable(page, element);
	if (connected && reachable) {
		dom_control_set_user_validity(element, 1);
		error = bind_fire_event(page_input_window(page, &element->node), &element->node, "change", BIND_EVENT_BUBBLES, &canceled);
		if (error != 0)
			return error;
	}

	/* Succeeded: the number input stepped. */
	return 0;
}

/* Finds how a DOM key name edits with the modifiers held (FORM_EDIT_NONE for a key that does not). */
static int
form_edit_of(
	const char *key,
	unsigned modifiers)
{
	size_t index;
	int differs;

	/* No key with Alt or Meta edits. */
	if (key == NULL || (modifiers & (BIND_MOD_ALT | BIND_MOD_META)) != 0U)
		return FORM_EDIT_NONE;

	/* With Control, Backspace and Delete take a word (with Shift, Backspace takes the line up to the caret), the arrows go by words, Home and End to the value's ends. */
	if ((modifiers & BIND_MOD_CTRL) != 0U) {
		if (strcmp(key, "Backspace") == 0) {
			if ((modifiers & BIND_MOD_SHIFT) != 0U)
				return FORM_EDIT_LINE_BACKSPACE;
			return FORM_EDIT_WORD_BACKSPACE;
		}
		if (strcmp(key, "Delete") == 0 && (modifiers & BIND_MOD_SHIFT) == 0U)
			return FORM_EDIT_WORD_DELETE;
		if (strcmp(key, "ArrowLeft") == 0)
			return FORM_EDIT_WORD_LEFT;
		if (strcmp(key, "ArrowRight") == 0)
			return FORM_EDIT_WORD_RIGHT;
		if (strcmp(key, "Home") == 0)
			return FORM_EDIT_START;
		if (strcmp(key, "End") == 0)
			return FORM_EDIT_FINISH;
		return FORM_EDIT_NONE;
	}

	/* The table's names. */
	for (index = 0; form_keys[index].name != NULL; index++) {
		differs = strcmp(key, form_keys[index].name);
		if (differs == 0)
			return form_keys[index].edit;
	}

	/* A key that does not edit. */
	return FORM_EDIT_NONE;
}

/* Gives the inputType of the removal an editing key makes (NULL for one that removes nothing). */
static const char *
form_removal(
	int edit)
{
	/* By the key, whatever is selected. */
	switch (edit) {
	case FORM_EDIT_BACKSPACE:
		return "deleteContentBackward";
	case FORM_EDIT_DELETE:
		return "deleteContentForward";
	case FORM_EDIT_WORD_BACKSPACE:
		return "deleteWordBackward";
	case FORM_EDIT_WORD_DELETE:
		return "deleteWordForward";
	case FORM_EDIT_LINE_BACKSPACE:
		return "deleteSoftLineBackward";
	default:
		return NULL;
	}
}

/*
 * Types text into a control: the page hears of it (beforeinput, textInput)
 * and can cancel it, then it goes in at the caret and input fires.
 */
static int
form_type(
	struct page *page,
	struct dom_element *element,
	const struct wb_units *text)
{
	int canceled;
	int error;

	/* beforeinput. */
	error = form_before(page, element, "insertText", text, 0, &canceled);
	if (error != 0)
		return error;
	if (canceled)
		return 0;

	/* textInput. */
	error = form_offer(page, element, text, &canceled);
	if (error != 0)
		return error;
	if (canceled)
		return 0;

	/* The text goes in, and the page hears of the change. */
	error = form_insert(page, element, text, FORM_TEXT_TYPED);
	if (error != 0)
		return error;

	/* Succeeded: the text is typed. */
	return 0;
}

/* Starts a new line in a textarea: like typing a line feed, which the page hears of as a line break. */
static int
form_new_line(
	struct page *page,
	struct dom_element *element)
{
	static const uint16_t line_feed = 0x0aU;
	struct wb_units text;
	int canceled;
	int keeps;
	int error;

	/* beforeinput. */
	error = form_before(page, element, "insertLineBreak", NULL, 0, &canceled);
	if (error != 0)
		return error;
	keeps = form_keeps_focus(page, element);
	if (canceled || !keeps)
		return 0;

	/* textInput, whose text is the line feed, then the line feed goes in. */
	wb_units_init(&text);
	error = wb_units_append(&text, &line_feed, 1);
	canceled = 0;
	if (error == 0)
		error = form_offer(page, element, &text, &canceled);
	if (error == 0 && !canceled)
		error = form_insert(page, element, &text, FORM_TEXT_TYPED);
	wb_units_release(&text);
	if (error != 0)
		return error;

	/* Succeeded: the line is started. */
	return 0;
}

/*
 * Offers the text about to go into a control to the page (textInput);
 * *refused says that a listener canceled it, or that the control cannot take
 * it any more after the listeners of the edit's events (out of the document,
 * disabled, read-only, or no text control now; one that only lost the focus
 * still takes it).
 */
static int
form_offer(
	struct page *page,
	struct dom_element *element,
	const struct wb_units *text,
	int *refused)
{
	int connected;
	int reachable;
	int types;
	int skipped;
	int error;

	/* A control whose window went hears nothing more. */
	*refused = 1;
	reachable = form_reachable(page, element);
	if (!reachable)
		return 0;

	/* The event, when somebody hears it. */
	skipped = bind_event_skip(page_input_window(page, &element->node), &element->node, "textInput");
	if (!skipped) {
		error = bind_fire_text_event(page_input_window(page, &element->node), &element->node, text->data, text->length, refused);
		if (error != 0)
			return error;
		if (*refused)
			return 0;
	}

	/* The control as the listeners left it. */
	*refused = 1;
	reachable = form_reachable(page, element);
	if (!reachable)
		return 0;
	connected = dom_is_connected(&element->node);
	if (!connected)
		return 0;
	types = form_types(element);
	if (!types)
		return 0;

	/* Succeeded: the control takes the text. */
	*refused = 0;
	return 0;
}

/*
 * Inserts text at a control's caret in place of what is selected (a
 * single-line field drops line breaks, a number input what makes no
 * number), up to its maxlength, and fires input: not when nothing goes in
 * and nothing was selected.  The value and the caret are read here, after
 * what the listeners of the edit's events did to them.
 */
static int
form_insert(
	struct page *page,
	struct dom_element *element,
	const struct wb_units *text,
	int how)
{
	struct dom_control *control;
	struct wb_units value;
	struct wb_units typed;
	struct form_selection stood;
	size_t caret;
	size_t end;
	int edit;
	int backward;
	int error;

	/* The text. */
	wb_units_init(&typed);
	error = wb_units_append(&typed, text->data, text->length);
	if (error != 0) {
		wb_units_release(&typed);
		return error;
	}

	/* The value as it is, with its caret. */
	control = dom_control_of(element);
	wb_units_init(&value);
	error = ENOMEM;
	if (control != NULL)
		error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&typed);
		wb_units_release(&value);
		return error;
	}

	/* What is selected goes first: the text takes its place (an empty selection is the caret). */
	dom_control_selection(control, value.length, &caret, &end, &backward);

	/* No more of it than the control takes. */
	error = form_fit(element, &value, caret, end, &typed);
	if (error != 0) {
		wb_units_release(&typed);
		wb_units_release(&value);
		return error;
	}

	/* Nothing to put in and nothing selected is no change, and no input. */
	if (typed.length == 0 && end == caret) {
		wb_units_release(&typed);
		wb_units_release(&value);
		return 0;
	}

	/* How the undo keeps the edit: pasted text apart, a lone line break as one. */
	edit = BIND_EDIT_INSERT;
	if (how != FORM_TEXT_TYPED) {
		edit = BIND_EDIT_PASTE;
	} else if (typed.length == 1 && (typed.data[0] == 0x0aU || typed.data[0] == 0x0dU)) {
		edit = BIND_EDIT_LINE_BREAK;
	}

	/* The new value: the part before the caret, the text, the part after, the caret after the text. */
	form_selection_note(element, &stood);
	error = form_replace(page, element, edit, &value, caret, end, typed.data, typed.length);
	wb_units_release(&value);
	if (error != 0) {
		wb_units_release(&typed);
		return error;
	}

	/* A textarea shows the line the caret went to. */
	form_textarea_reveal(page, element);

	/* The page hears of the change: a line break, the text put in, or only what was selected taken away. */
	if (how == FORM_TEXT_PASTED) {
		error = form_changed(page, element, "insertFromPaste", typed.data, typed.length, 0, &stood);
	} else if (how == FORM_TEXT_DROPPED) {
		error = form_changed(page, element, "insertFromDrop", typed.data, typed.length, 0, &stood);
	} else if (typed.length == 0) {
		error = form_changed(page, element, "deleteContentBackward", NULL, 0, 0, &stood);
	} else if (typed.length == 1 && (typed.data[0] == 0x0aU || typed.data[0] == 0x0dU)) {
		error = form_changed(page, element, "insertLineBreak", NULL, 0, 0, &stood);
	} else {
		error = form_changed(page, element, "insertText", typed.data, typed.length, 0, &stood);
	}
	wb_units_release(&typed);
	if (error != 0)
		return error;

	/* Succeeded: the text is in. */
	return 0;
}

/*
 * Leaves in typed what a control takes of it in place of the units from start
 * to end of value: a single-line field takes no line break, a number input
 * only what can make a number, and no control more than its maxlength leaves
 * room for.
 */
static int
form_fit(
	struct dom_element *element,
	const struct wb_units *value,
	size_t start,
	size_t end,
	struct wb_units *typed)
{
	struct wb_units rest;
	size_t limit;
	size_t room;
	size_t index;
	size_t kept;
	int single_line;
	int number;
	int kind;
	int error;

	/* A textarea keeps the line breaks; another field drops them. */
	single_line = 1;
	kind = dom_control_kind(element);
	if (kind == DOM_CONTROL_TEXTAREA)
		single_line = 0;
	kept = 0;
	for (index = 0; index < typed->length; index++) {
		if (single_line && typed->data[index] == 0x0aU)
			continue;
		if (single_line && typed->data[index] == 0x0dU)
			continue;
		typed->data[kept] = typed->data[index];
		kept++;
	}

	/* The text is as long as what was kept. */
	typed->length = kept;

	/* What the value keeps once the replaced part is gone, which the new text is counted against. */
	wb_units_init(&rest);
	error = 0;
	if (start > 0)
		error = wb_units_append(&rest, value->data, start);
	if (error == 0 && value->length > end)
		error = wb_units_append(&rest, value->data + end, value->length - end);
	if (error != 0) {
		wb_units_release(&rest);
		return error;
	}

	/* A number input takes only what can make a number. */
	number = form_number(element);
	if (number)
		form_number_keep(&rest, start, typed);

	/* No more than maxlength leaves room for. */
	limit = form_limit(element);
	room = 0;
	if (rest.length < limit)
		room = limit - rest.length;
	if (typed->length > room)
		typed->length = room;
	wb_units_release(&rest);

	/* Succeeded: typed holds what goes in. */
	return 0;
}

/*
 * Puts data in place of the units from start to end of a control's value (value
 * holds the value as it is, and is changed here), the caret after what went in.
 */
static int
form_splice(
	struct dom_element *element,
	struct wb_units *value,
	size_t start,
	size_t end,
	const uint16_t *data,
	size_t length)
{
	size_t kept;
	int error;

	/* The new value: the part before, data, the part after. */
	kept = value->length - (end - start);
	error = 0;
	if (length > end - start)
		error = wb_units_reserve(value, length - (end - start));
	if (error != 0)
		return error;
	if (value->length > end)
		memmove(value->data + start + length, value->data + end, (value->length - end) * sizeof(uint16_t));
	if (length > 0)
		memcpy(value->data + start, data, length * sizeof(uint16_t));
	value->length = kept + length;

	/* The control takes it (which puts the caret at the end), and the caret goes after what went in. */
	error = dom_control_set_value(element, value->data, value->length);
	if (error != 0)
		return error;
	dom_control_collapse(element->control, start + length);

	/* Succeeded: the control holds the value. */
	return 0;
}

/* Inserts one text chunk into a text control for a script's command; break_type is NULL for text, else the inputType a line break tells. */
static int
form_exec_insert_chunk(
	struct page *page,
	struct dom_element *element,
	const uint16_t *data,
	size_t length,
	const char *break_type)
{
	static const uint16_t empty_unit[1] = { 0 };
	const char *input_type;
	int edit;
	struct dom_control *control;
	struct wb_units value;
	struct wb_units typed;
	struct form_selection stood;
	size_t caret;
	size_t end;
	size_t inserted;
	const uint16_t *event_data;
	int backward;
	int error;

	/* Copies the chunk into a mutable buffer for filtering and truncation. */
	wb_units_init(&typed);
	if (length > 0) {
		error = wb_units_append(&typed, data, length);
		if (error != 0) {
			wb_units_release(&typed);
			return error;
		}
	}

	/* Reads the control's current value and selection. */
	control = dom_control_of(element);
	wb_units_init(&value);
	error = ENOMEM;
	if (control != NULL)
		error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&typed);
		wb_units_release(&value);
		return error;
	}
	dom_control_selection(control, value.length, &caret, &end, &backward);

	/* Applies number-input filtering and maxlength truncation. */
	error = form_fit(element, &value, caret, end, &typed);
	if (error != 0) {
		wb_units_release(&typed);
		wb_units_release(&value);
		return error;
	}

	/* Skips mutation and input event when nothing is inserted and nothing was selected. */
	if (typed.length == 0 && end == caret) {
		wb_units_release(&typed);
		wb_units_release(&value);
		return 0;
	}

	/* Writes the new value and collapses the caret after the inserted text. */
	form_selection_note(element, &stood);
	inserted = typed.length;
	edit = BIND_EDIT_INSERT;
	input_type = "insertText";
	if (break_type != NULL) {
		edit = BIND_EDIT_LINE_BREAK;
		input_type = break_type;
	}
	error = form_replace(page, element, edit, &value, caret, end, typed.data, typed.length);
	wb_units_release(&value);
	if (error != 0) {
		wb_units_release(&typed);
		return error;
	}

	/* Reveals the caret in a textarea and fires input. */
	form_textarea_reveal(page, element);
	if (break_type != NULL) {
		event_data = NULL;
		inserted = 0;
	} else if (inserted > 0) {
		event_data = typed.data;
	} else {
		event_data = empty_unit;
	}
	error = form_changed(page, element, input_type, event_data, inserted, 0, &stood);
	wb_units_release(&typed);
	if (error != 0)
		return error;

	/* Succeeded: the chunk was applied. */
	return 0;
}

/* Takes what is selected out of a text control for a cut, told as page_control_cut says. */
static int
form_cut(
	struct page *page,
	struct dom_element *element,
	int script)
{
	struct form_selection stood;
	int canceled;
	int changed;
	int keeps;
	int error;

	/* beforeinput, whose listeners may have changed the control. */
	if (!script) {
		error = form_before(page, element, "deleteByCut", NULL, 0, &canceled);
		if (error != 0)
			return error;
		if (canceled)
			return 0;
	}
	keeps = form_keeps_focus(page, element);
	if (!keeps)
		return 0;

	/* The selection goes, and the page hears of it. */
	form_selection_note(element, &stood);
	error = form_cut_selection(page, element, BIND_EDIT_CUT, &changed);
	if (error != 0)
		return error;
	form_textarea_reveal(page, element);
	if (!changed)
		return 0;
	error = form_changed(page, element, "deleteByCut", NULL, 0, 0, &stood);
	if (error != 0)
		return error;

	/* Succeeded: the selection is out of the value. */
	return 0;
}

/* Collects text node contents from a parsed fragment while skipping <style> subtrees. */
static int
form_collect_fragment_text(
	const struct dom_node *root,
	struct wb_units *out)
{
	const struct dom_node *child;
	const struct dom_character_data *cdata;
	int is_style;
	int error;

	/* Walks children in tree order. */
	for (child = root->first_child; child != NULL; child = child->next) {
		if (child->type == DOM_TEXT) {
			cdata = (const struct dom_character_data *)child;
			if (cdata->data.length > 0) {
				error = wb_units_append(out, cdata->data.data, cdata->data.length);
				if (error != 0)
					return error;
			}
		} else if (child->type == DOM_ELEMENT) {
			is_style = dom_element_is(child, DOM_NS_HTML, DOM_TAG_STYLE);
			if (!is_style) {
				error = form_collect_fragment_text(child, out);
				if (error != 0)
					return error;
			}
		}
	}

	/* Succeeded: text collected. */
	return 0;
}

/*
 * Carries out a key that removes text at a control's caret.  The page hears
 * of the removal first and can cancel it, even one that finds nothing to remove; the
 * value and the caret are read after that.
 */
static int
form_edit(
	struct page *page,
	struct dom_element *element,
	int edit)
{
	struct dom_control *control;
	struct wb_units value;
	struct form_selection stood;
	const char *removal;
	size_t caret;
	size_t start;
	size_t end;
	size_t selected_start;
	size_t selected_end;
	int backward;
	int canceled;
	int changed;
	int keeps;
	int kind;
	int pressed;
	int error;

	/* A removal is told by the key, before a selection changes what the key does. */
	pressed = edit;
	removal = form_removal(edit);
	if (removal != NULL) {
		error = form_before(page, element, removal, NULL, 0, &canceled);
		if (error != 0)
			return error;
		keeps = form_keeps_focus(page, element);
		if (canceled || !keeps)
			return 0;
	}

	/* The value and the caret. */
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&value);
		return error;
	}

	/* A caret past the value's end comes back to it. */
	caret = control->caret;
	if (caret > value.length)
		caret = value.length;

	/* The range the key removes, and where the caret goes. */
	start = caret;
	end = caret;
	dom_control_selection(control, value.length, &selected_start, &selected_end, &backward);
	kind = dom_control_kind(element);
	if (selected_end > selected_start) {
		/* With a selection, a deletion takes it. */
		caret = selected_start;
		start = selected_start;
		end = selected_end;
		edit = FORM_EDIT_NONE;
	}
	switch (edit) {
	case FORM_EDIT_BACKSPACE:
		/* What the caret stands after (an emoji's sequence goes whole); a password's characters one at a time. */
		if (kind == DOM_CONTROL_PASSWORD)
			start = form_step_back(&value, start);
		else
			start = form_erase_back(&value, start);
		break;
	case FORM_EDIT_DELETE:
		/* The cluster after the caret; a password's characters one at a time. */
		if (kind == DOM_CONTROL_PASSWORD)
			end = form_step_on(&value, end);
		else if (end < value.length)
			end = text_cluster_end(value.data, value.length, end);
		break;
	case FORM_EDIT_WORD_BACKSPACE:
		/* The word before the caret; a password's words are not told. */
		start = 0;
		if (kind != DOM_CONTROL_PASSWORD)
			start = page_word_before(&value, caret);
		break;
	case FORM_EDIT_WORD_DELETE:
		/* The word after the caret. */
		end = value.length;
		if (kind != DOM_CONTROL_PASSWORD)
			end = page_word_after(&value, caret);
		break;
	case FORM_EDIT_LINE_BACKSPACE:
		/* The line up to the caret, or the line break before it at the line's start. */
		while (start > 0 && value.data[start - 1U] != 0x0aU)
			start--;
		if (start == caret && kind == DOM_CONTROL_PASSWORD)
			start = form_step_back(&value, start);
		else if (start == caret)
			start = form_erase_back(&value, start);
		break;
	default:
		break;
	}

	/* A removal takes the range out, and the caret stays at its start. */
	form_selection_note(element, &stood);
	changed = 0;
	if (end > start) {
		error = form_replace(page, element, form_undo_kind(pressed), &value, start, end, NULL, 0);
		changed = 1;
	}

	/* The value is the control's own again. */
	wb_units_release(&value);
	if (error != 0)
		return error;

	/* The caret's new place, which the page paints again (in view in a textarea); a removal that took nothing moves no caret. */
	if (!changed)
		form_collapse_unmoved(control, caret);
	page->focus_generation++;
	form_textarea_reveal(page, element);

	/* A removal is a change the page hears of. */
	if (changed) {
		error = form_changed(page, element, removal, NULL, 0, 0, &stood);
		if (error != 0)
			return error;
	}

	/* Succeeded: the edit is done. */
	return 0;
}

/*
 * Moves a text control's caret as a key does (with extend, Shift, the other
 * end of the selection stays): along the line by characters or words, to the
 * ends of the line or of the value, or to the line above or below in a
 * textarea.  A key that moves nothing is neither painted nor told.
 */
static int
form_move(
	struct page *page,
	struct dom_element *element,
	int edit,
	int extend)
{
	struct dom_control *control;
	struct wb_units value;
	size_t target;
	size_t stays;
	int32_t goal;
	int vertical;
	int line_end;
	int changed;
	int kind;
	int error;

	/* The value, and the caret within it. */
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&value);
		return error;
	}
	dom_control_clamp(control, value.length);

	/* In a line set from the right, the arrows along it go the other way. */
	edit = form_turned(page, element, &value, edit);

	/* Where the key puts the caret; a textarea's lines are walked for Home, End and the arrows up and down. */
	kind = dom_control_kind(element);
	target = control->caret;
	line_end = 0;
	goal = 0;
	vertical = 0;
	if (kind == DOM_CONTROL_TEXTAREA && (edit == FORM_EDIT_HOME || edit == FORM_EDIT_END || edit == FORM_EDIT_UP || edit == FORM_EDIT_DOWN))
		error = form_move_in_lines(page, element, edit, &value, &target, &line_end, &goal, &vertical);
	else
		target = form_move_in_value(control, &value, kind, edit, extend);
	wb_units_release(&value);
	if (error != 0)
		return error;

	/* The anchor stays while Shift extends. */
	stays = target;
	if (extend)
		stays = control->anchor;
	changed = 0;
	if (target != control->caret || stays != control->anchor || line_end != control->line_end)
		changed = 1;

	/* The selection from the anchor to the caret, backward when the caret is before it. */
	if (changed) {
		if (target < stays)
			dom_control_select(control, target, stays, 1);
		else
			dom_control_select(control, stays, target, 0);
		control->line_end = line_end;
	}

	/* Only the arrows up and down keep the column for the next of them. */
	control->goal_set = vertical;
	if (vertical)
		control->goal_x = goal;
	if (!changed)
		return 0;

	/* The page paints the caret's new place, and hears of the selection. */
	error = form_caret_tell(page, element, BIND_TEXT_TELL_SELECT | BIND_TEXT_TELL_CHANGED);
	if (error != 0)
		return error;

	/* Succeeded: the caret has moved. */
	return 0;
}

/*
 * Moves a textarea's caret up or down by the lines that fill seven eighths of what it shows (at least one), and its text
 * by as much, so that the caret stays where it is on the screen.
 */
static int
form_move_page(
	struct page *page,
	struct dom_element *element,
	int edit,
	int extend)
{
	struct page_scroll_state state;
	const struct layout_box *box;
	struct layout_tree *tree;
	layout_unit left;
	layout_unit top;
	layout_unit line;
	layout_unit ascent;
	double goal;
	int moves;
	int rows;
	int placed;
	int error;

	/* The textarea's box; one that is not shown keeps its caret. */
	placed = page_layout_current(page);
	if (placed)
		placed = page_frame_tree(page, element->node.document, &tree, &left, &top);
	if (!placed)
		return 0;
	box = layout_box_of(tree, &element->node);
	if (box == NULL || box->style == NULL)
		return 0;

	/* The lines a page is, and where its text goes with them. */
	error = layout_control_line(tree, box->style, &line, &ascent);
	if (error != 0)
		return error;
	rows = 1;
	if (line > 0)
		rows = (int)((box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM]) / 8 * 7 / line);
	if (rows < 1)
		rows = 1;
	goal = (double)layout_to_px(line) * rows;
	if (edit == FORM_EDIT_UP)
		goal = -goal;
	(void)page_user_scroll_range(tree, element, &state);
	goal += state.y;

	/* The caret goes a line at a time, and keeps its column. */
	for (moves = 0; moves < rows; moves++) {
		error = form_move(page, element, edit, extend);
		if (error != 0)
			return error;
	}

	/* Succeeded: the text follows, from where the caret's moves have scrolled it. */
	(void)page_scroll_move(page, &element->node, 0.0, goal - element->scroll_y * state.zoom, NULL);
	return 0;
}

/* Gives the arrow along a line that does in a control what a key asks: the other one in a line set from the right. */
static int
form_turned(
	struct page *page,
	struct dom_element *element,
	const struct wb_units *value,
	int edit)
{
	struct layout_tree *tree;
	const struct layout_box *box;
	struct dom_control *control;
	layout_unit left;
	layout_unit top;
	size_t start;
	int placed;
	int rtl;

	/* Only the arrows along a line, in a control drawn on the page. */
	if (edit != FORM_EDIT_LEFT && edit != FORM_EDIT_RIGHT && edit != FORM_EDIT_WORD_LEFT && edit != FORM_EDIT_WORD_RIGHT)
		return edit;
	if (!page->laid_out)
		return edit;
	placed = page_frame_tree(page, element->node.document, &tree, &left, &top);
	if (!placed)
		return edit;
	box = layout_box_of(tree, &element->node);
	if (box == NULL || box->style == NULL)
		return edit;

	/* The direction of the field, or of the caret's paragraph in a textarea. */
	control = element->control;
	start = 0;
	if (dom_control_kind(element) == DOM_CONTROL_TEXTAREA)
		start = control->caret;
	rtl = layout_control_rtl(element, box->style, value->data, value->length, start);
	if (!rtl)
		return edit;

	/* The other way. */
	if (edit == FORM_EDIT_LEFT)
		return FORM_EDIT_RIGHT;
	if (edit == FORM_EDIT_RIGHT)
		return FORM_EDIT_LEFT;
	if (edit == FORM_EDIT_WORD_LEFT)
		return FORM_EDIT_WORD_RIGHT;
	return FORM_EDIT_WORD_LEFT;
}

/*
 * Finds where a move that does not go by the lines of a textarea puts the
 * caret: a field's Home and End and arrows up and down, the value's ends,
 * a character or a word on either side.  A password's words are not told.
 */
static size_t
form_move_in_value(
	const struct dom_control *control,
	const struct wb_units *value,
	int kind,
	int edit,
	int extend)
{
	size_t caret;
	size_t anchor;
	int selected;

	/* Without Shift, a selection goes to its end on the side of an arrow along the line. */
	caret = control->caret;
	anchor = control->anchor;
	selected = 0;
	if (!extend && caret != anchor)
		selected = 1;

	/* By the key. */
	switch (edit) {
	case FORM_EDIT_LEFT:
		/* One cluster back; a password's characters one at a time. */
		if (selected)
			return caret < anchor ? caret : anchor;
		if (kind == DOM_CONTROL_PASSWORD)
			return form_step_back(value, caret);
		return text_cluster_start(value->data, value->length, caret);
	case FORM_EDIT_RIGHT:
		/* One cluster on; a password's characters one at a time. */
		if (selected)
			return caret < anchor ? anchor : caret;
		if (kind == DOM_CONTROL_PASSWORD)
			return form_step_on(value, caret);
		if (caret < value->length)
			return text_cluster_end(value->data, value->length, caret);
		return caret;
	case FORM_EDIT_WORD_LEFT:
		if (kind == DOM_CONTROL_PASSWORD)
			return 0;
		return page_word_before(value, caret);
	case FORM_EDIT_WORD_RIGHT:
		if (kind == DOM_CONTROL_PASSWORD)
			return value->length;
		return page_word_after(value, caret);
	case FORM_EDIT_END:
	case FORM_EDIT_FINISH:
	case FORM_EDIT_DOWN:
		return value->length;
	default:
		return 0;
	}
}

/*
 * Finds where Home, End or an arrow up or down puts a textarea's caret: the
 * ends of the line it shows on, or the place on the line above or below
 * nearest the column the arrows keep (*goal, told when *vertical), or the
 * value's ends past the first and the last line.  *line_end says that the
 * caret shows at the end of a line that wraps.  A textarea that is not drawn
 * has only the lines its line feeds make.
 */
static int
form_move_in_lines(
	struct page *page,
	struct dom_element *element,
	int edit,
	const struct wb_units *value,
	size_t *target,
	int *line_end,
	int32_t *goal,
	int *vertical)
{
	struct dom_control *control;
	const struct form_row *row;
	struct form_rows rows;
	layout_unit column;
	size_t offset;
	size_t caret;
	int error;

	/* The lines around the caret. */
	control = element->control;
	caret = control->caret;
	error = form_rows_of(page, element, value, &rows);
	if (error != 0) {
		layout_shown_release(&rows.shown);
		return error;
	}

	/* The ends of the line, by its line feeds when it is not drawn. */
	offset = caret;
	if (edit == FORM_EDIT_HOME) {
		if (rows.found) {
			offset = rows.current.first;
		} else {
			while (offset > 0 && value->data[offset - 1U] != 0x0aU)
				offset--;
		}
	} else if (edit == FORM_EDIT_END) {
		if (rows.found) {
			offset = rows.current.last;
			*line_end = rows.current.line.soft;
		} else {
			while (offset < value->length && value->data[offset] != 0x0aU)
				offset++;
		}
	} else if (!rows.found) {
		/* The arrows up and down stay where they are without lines. */
		*line_end = control->line_end;
	} else {
		/* The column the arrows keep, or the caret's. */
		*vertical = 1;
		column = control->goal_x;
		if (!control->goal_set)
			error = form_caret_column(element, &rows, caret, &column);
		*goal = column;

		/* The line above or below, past the first and the last the value's ends. */
		row = &rows.next;
		offset = value->length;
		if (edit == FORM_EDIT_UP) {
			row = &rows.previous;
			offset = 0;
		}
		if (error == 0 && row->there) {
			error = form_row_near(element, &rows, row, value, column, &offset);
			if (error == 0 && row->line.soft && offset == row->last)
				*line_end = 1;
		}
	}
	layout_shown_release(&rows.shown);
	if (error != 0)
		return error;

	/* Succeeded: the caret's place is found. */
	*target = offset;
	return 0;
}

/*
 * Walks a textarea's lines as the display list sets them up to the one after
 * the line the caret shows on, keeping that one and those on either side.
 * The caller releases rows->shown on either outcome.
 */
static int
form_rows_of(
	struct page *page,
	struct dom_element *element,
	const struct wb_units *value,
	struct form_rows *rows)
{
	struct dom_control *control;
	struct layout_text_lines lines;
	struct form_row row;
	layout_unit left;
	layout_unit top;
	size_t caret;
	int placed;
	int found;
	int error;

	/* Only a textarea drawn on the page has lines. */
	memset(rows, 0, sizeof(*rows));
	layout_shown_init(&rows->shown);
	control = element->control;
	if (!control->drawn || !page->laid_out)
		return 0;
	placed = page_frame_tree(page, element->node.document, &rows->tree, &left, &top);
	if (!placed)
		return 0;
	rows->box = layout_box_of(rows->tree, &element->node);
	if (rows->box == NULL || rows->box->style == NULL)
		return 0;

	/* The text as it is shown, and the caret's place in it. */
	error = layout_shown_transform(rows->box->style->text_transform, value->data, value->length, &rows->shown);
	if (error != 0)
		return error;
	caret = layout_shown_unit(&rows->shown, control->caret);

	/* Each line until the one after the caret's. */
	layout_text_lines_begin(&lines, rows->tree, rows->box->style, control->content_width, rows->shown.text.data, rows->shown.text.length);
	rows->wraps = lines.wrap;
	rows->font = lines.font;
	for (;;) {
		error = layout_text_lines_next(&lines, &row.line, &found);
		if (error != 0)
			return error;
		if (!found)
			break;
		row.there = 1;
		row.first = layout_shown_source(&rows->shown, row.line.start);
		row.last = layout_shown_source(&rows->shown, row.line.end);
		if (rows->found) {
			rows->next = row;
			break;
		}
		if (caret >= row.line.start && (caret < row.line.end || (caret == row.line.end && (!row.line.soft || control->line_end)))) {
			rows->current = row;
			rows->found = 1;
			continue;
		}
		rows->previous = row;
	}

	/* Succeeded: the lines are told. */
	return 0;
}

/* Orders the runs of a textarea's line as the display list does, and tells how far from the box's left it starts. */
static int
form_row_set(
	struct dom_element *element,
	const struct form_rows *rows,
	const struct form_row *row,
	struct layout_units_line *ordered,
	layout_unit *lead)
{
	const struct css_style *style;
	int rtl;
	int error;

	/* The line in its paragraph's direction. */
	style = rows->box->style;
	rtl = layout_control_rtl(element, style, rows->shown.text.data, rows->shown.text.length, row->line.start);
	error = layout_units_line_begin(ordered, rows->tree->text, &rows->font, rows->shown.text.data, rows->shown.text.length, row->line.start, row->line.end, rtl);
	if (error != 0)
		return error;

	/* Where text-align puts it. */
	*lead = layout_control_row_lead(style, ordered, element->control->content_width, row->line.soft, rows->wraps);
	return 0;
}

/* Tells how far from the box's left the caret stands on its line. */
static int
form_caret_column(
	struct dom_element *element,
	const struct form_rows *rows,
	size_t caret,
	layout_unit *column)
{
	struct layout_units_line ordered;
	layout_unit lead;
	layout_unit place;
	int error;

	/* The caret's line, and the caret's place on it. */
	error = form_row_set(element, rows, &rows->current, &ordered, &lead);
	if (error != 0)
		return error;
	error = layout_units_line_x(&ordered, layout_shown_unit(&rows->shown, caret), &place);
	layout_units_line_end(&ordered);
	if (error != 0)
		return error;

	/* Succeeded: the column is measured. */
	*column = lead + place;
	return 0;
}

/* Finds the place of the value on a textarea's line nearest a column, from the box's left. */
static int
form_row_near(
	struct dom_element *element,
	const struct form_rows *rows,
	const struct form_row *row,
	const struct wb_units *value,
	layout_unit column,
	size_t *offset)
{
	struct layout_units_line ordered;
	layout_unit lead;
	size_t under;
	int error;

	/* The line, and the boundary on it nearest the column. */
	error = form_row_set(element, rows, row, &ordered, &lead);
	if (error != 0)
		return error;
	error = form_offset_near(&ordered, &rows->shown, value, DOM_CONTROL_TEXTAREA, row->first, row->last, column - lead, offset, &under);
	layout_units_line_end(&ordered);
	if (error != 0)
		return error;

	/* Succeeded: the place is found. */
	return 0;
}

/* Paints a control's caret or selection after the user moved it, its line in view, and tells the control of it (BIND_TEXT_TELL_*; select only for a selection). */
static int
form_caret_tell(
	struct page *page,
	struct dom_element *element,
	unsigned what)
{
	int error;

	/* Nothing selected has no select. */
	if (element->control->caret == element->control->anchor)
		what &= ~BIND_TEXT_TELL_SELECT;

	/* The control is painted again, and a textarea shows the caret's line. */
	page->focus_generation++;
	form_textarea_reveal(page, element);

	/* The events, after the task. */
	error = bind_text_selection_tell(page_input_window(page, &element->node), element, what);
	if (error != 0)
		return error;

	/* Succeeded: the control is told. */
	return 0;
}

/* Selects all of a control's value, its caret at the end, and tells it when that changes the selection. */
static int
form_select_all(
	struct page *page,
	struct dom_element *element)
{
	struct dom_control *control;
	struct wb_units value;
	unsigned what;
	size_t length;
	size_t start;
	size_t end;
	int backward;
	int error;

	/* The value's length, and what is selected now. */
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	length = value.length;
	wb_units_release(&value);
	if (error != 0)
		return error;
	dom_control_selection(control, length, &start, &end, &backward);
	if (start == 0 && end == length && !backward)
		return 0;

	/* All of it, painted again without scrolling, and told. */
	dom_control_select(control, 0, length, 0);
	page->focus_generation++;
	what = BIND_TEXT_TELL_CHANGED;
	if (length > 0)
		what |= BIND_TEXT_TELL_SELECT;
	error = bind_text_selection_tell(page_input_window(page, &element->node), element, what);
	if (error != 0)
		return error;

	/* Succeeded: all is selected. */
	return 0;
}

/* Finds the offset one character before another in UTF-16 text (both halves of a surrogate pair). */
static size_t
form_step_back(
	const struct wb_units *units,
	size_t offset)
{
	uint16_t unit;

	/* The start has nothing before it. */
	if (offset == 0)
		return 0;

	/* One unit back, and one more when it is the second half of a pair. */
	offset--;
	if (offset == 0)
		return 0;
	unit = units->data[offset];
	if (unit >= 0xdc00U && unit <= 0xdfffU)
		offset--;

	/* The character's start. */
	return offset;
}

/* Finds the offset one character after another in UTF-16 text (both halves of a surrogate pair). */
static size_t
form_step_on(
	const struct wb_units *units,
	size_t offset)
{
	uint16_t unit;

	/* The end has nothing after it. */
	if (offset >= units->length)
		return units->length;

	/* One unit on, and one more when the next is the second half of a pair. */
	offset++;
	if (offset >= units->length)
		return units->length;
	unit = units->data[offset];
	if (unit >= 0xdc00U && unit <= 0xdfffU)
		offset++;

	/* The next character's start. */
	return offset;
}

/*
 * Finds where what Backspace removes before an offset starts: the last
 * character or emoji sequence of the cluster there, with the variation
 * selectors after it (a combining mark or a skin tone that is not part of a
 * sequence goes by itself).
 */
static size_t
form_erase_back(
	const struct wb_units *units,
	size_t offset)
{
	size_t at;
	size_t last;
	size_t step;

	/* The start has nothing before it. */
	if (offset == 0)
		return 0;

	/* The sequences and characters of the cluster up to the offset, the last one's start kept. */
	at = text_cluster_start(units->data, units->length, offset);
	last = at;
	while (at < offset) {
		last = at;
		(void)text_emoji_sequence(units->data, offset, at, &step);
		at += step;

		/* A variation selector belongs to what it follows. */
		while (at < offset && units->data[at] >= 0xfe00U && units->data[at] <= 0xfe0fU)
			at++;
	}

	/* Succeeded: the start of the last of them. */
	return last;
}

/*
 * Tells the page that the user is about to edit a control: it gets
 * beforeinput, with the text that would go in (NULL: none); *canceled says
 * that a listener canceled the edit (one of a composition cannot be).
 */
static int
form_before(
	struct page *page,
	struct dom_element *element,
	const char *input_type,
	const struct wb_units *data,
	int composing,
	int *canceled)
{
	static const uint16_t empty[1] = { 0 };
	struct bind_input input;
	struct bind_window *window;
	int skipped;
	int error;

	/* Nobody to hear it is nobody to cancel it. */
	*canceled = 0;
	window = page_input_window(page, &element->node);
	skipped = bind_event_skip(window, &element->node, "beforeinput");
	if (skipped)
		return 0;

	/* The edit. */
	memset(&input, 0, sizeof(input));
	input.type = "beforeinput";
	input.input_type = input_type;
	if (data != NULL) {
		input.data = data->data;
		input.length = data->length;
		if (input.data == NULL)
			input.data = empty;
	}
	input.composing = composing;
	input.cancelable = !composing;

	/* The event. */
	error = bind_fire_input_event(window, &element->node, &input, canceled);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the edit to come. */
	return 0;
}

/*
 * Tells the page that a text control's value changed: it is painted again, it
 * gets selectionchange after the task when the edit left the selection
 * elsewhere than stood says, and it gets input, an InputEvent of the edit.
 */
static int
form_changed(
	struct page *page,
	struct dom_element *element,
	const char *input_type,
	const uint16_t *data,
	size_t length,
	int composing,
	const struct form_selection *stood)
{
	struct bind_input input;
	struct bind_window *window;
	struct form_selection after;
	int canceled;
	int skipped;
	int error;

	/* The control is painted again with its new value. */
	page->focus_generation++;

	/* A selection the edit moved is told, whether or not anybody hears input. */
	window = page_input_window(page, &element->node);
	form_selection_note(element, &after);
	if (after.anchor != stood->anchor || after.caret != stood->caret || after.backward != stood->backward) {
		error = bind_text_selection_tell(window, element, BIND_TEXT_TELL_CHANGED);
		if (error != 0)
			return error;
	}

	/* input is told when somebody hears it. */
	skipped = bind_event_skip(window, &element->node, "input");
	if (skipped) {
		page_suggest_edited(page, element);
		return 0;
	}

	/* input, which bubbles, is composed and cannot be canceled. */
	memset(&input, 0, sizeof(input));
	input.type = "input";
	input.input_type = input_type;
	input.data = data;
	input.length = length;
	input.composing = composing;
	error = bind_fire_input_event(window, &element->node, &input, &canceled);
	if (error != 0)
		return error;

	/* The field's suggestions follow what it holds now. */
	page_suggest_edited(page, element);

	/* Succeeded: the page heard of it. */
	return 0;
}

/* Notes where a text control's selection stands (all zero for an element that holds no control's state). */
static void
form_selection_note(
	const struct dom_element *element,
	struct form_selection *selection)
{
	const struct dom_control *control;

	/* Nothing held is a caret at the start. */
	memset(selection, 0, sizeof(*selection));
	control = element->control;
	if (control == NULL)
		return;
	selection->anchor = control->anchor;
	selection->caret = control->caret;
	selection->backward = control->backward;
}

/* Gives the purpose an element's inputmode says, when it says one; returns 0 and leaves *purpose otherwise. */
static int
form_mode_purpose(
	const struct dom_element *element,
	int *purpose)
{
	static const char *const modes[] = { "numeric", "decimal", "tel", "email", "url" };
	static const int mode_purposes[] = { PAGE_PURPOSE_DIGITS, PAGE_PURPOSE_NUMBER, PAGE_PURPOSE_PHONE, PAGE_PURPOSE_EMAIL, PAGE_PURPOSE_URL };
	struct vm_string *mode;
	size_t index;
	int same;

	/* No inputmode says nothing. */
	mode = dom_attribute_ascii(element, "inputmode");
	if (mode == NULL)
		return 0;

	/* The purpose of the mode it names. */
	for (index = 0; index < sizeof(modes) / sizeof(modes[0]); index++) {
		same = form_equal_folded(mode, modes[index]);
		if (same) {
			*purpose = mode_purposes[index];
			return 1;
		}
	}

	/* Another mode says no purpose. */
	return 0;
}

/* Reads a control's maxlength (the most characters it takes; a large number when it has none or it does not apply). */
static size_t
form_limit(
	const struct dom_element *element)
{
	struct vm_string *attribute;
	size_t index;
	size_t number;
	uint16_t unit;
	int numeric;

	/* maxlength holds for a text-like field and a textarea, not for a number input. */
	numeric = form_number(element);
	if (numeric)
		return FORM_LENGTH_MAX;

	/* No maxlength is no limit worth the name. */
	attribute = dom_attribute_ascii(element, "maxlength");
	if (attribute == NULL || attribute->length == 0)
		return FORM_LENGTH_MAX;

	/* The digits (a value that is not a number is no limit). */
	number = 0;
	for (index = 0; index < attribute->length; index++) {
		unit = vm_string_at(attribute, index);
		if (unit < '0' || unit > '9')
			return FORM_LENGTH_MAX;
		if (number < FORM_LENGTH_MAX / 10U)
			number = number * 10U + (size_t)(unit - '0');
		else
			number = FORM_LENGTH_MAX;
	}

	/* The limit. */
	return number;
}

/* Finds a form's default button: the first submit button in tree order whose form owner it is (NULL when it has none). */
static struct dom_element *
form_default_button(
	struct dom_element *form,
	int enabled)
{
	const struct dom_node *root;
	const struct dom_node *node;
	struct dom_element *element;
	int kind;

	/* The tree the form is in (a button outside the form may name it), in tree order. */
	root = &form->node;
	while (root->parent != NULL)
		root = root->parent;
	for (node = root->first_child; node != NULL; node = form_next(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;

		/* The first submit button the form owns is the default one (with enabled, the first that is not disabled). */
		element = (struct dom_element *)node;
		kind = dom_control_kind(element);
		if (kind == DOM_CONTROL_SUBMIT && dom_form_owner(element) == form && (!enabled || !dom_element_disabled(element)))
			return element;
	}

	/* The form has no submit button. */
	return NULL;
}

/*
 * Tells whether an element is a field that blocks implicit submission: a
 * text-like input or a password field, disabled, read-only or hidden as it
 * may be.  The date and time inputs, range, color and file do not block,
 * as in Chromium (though the HTML Standard counts the date and time ones).
 */
static int
form_blocks_submission(
	const struct dom_element *element)
{
	int kind;
	int widget;

	/* Only an input is such a field; a password field always is. */
	if (element->tag != DOM_TAG_INPUT)
		return 0;
	kind = dom_control_kind(element);
	if (kind == DOM_CONTROL_PASSWORD)
		return 1;
	if (kind != DOM_CONTROL_TEXT)
		return 0;

	/* A text field is one unless it is a widget drawn as a text field here only. */
	widget = form_widget(element);
	if (widget)
		return 0;

	/* A text-like field. */
	return 1;
}

/* Counts the fields a form owns that block implicit submission, up to two (only "more than one" matters). */
static int
form_blocking_fields(
	struct dom_element *form)
{
	const struct dom_node *root;
	const struct dom_node *node;
	struct dom_element *element;
	struct dom_element *owner;
	int blocks;
	int count;

	/* The tree the form is in (a field outside the form may name it), in tree order. */
	root = &form->node;
	while (root->parent != NULL)
		root = root->parent;
	count = 0;
	for (node = root->first_child; node != NULL && count < 2; node = form_next(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)node;
		blocks = form_blocks_submission(element);
		if (!blocks)
			continue;
		owner = dom_form_owner(element);
		if (owner == form)
			count++;
	}

	/* The count, at most two. */
	return count;
}

/* Tells whether a control is disabled: its own disabled attribute (fieldsets are not looked at in this pass). */
static int
form_disabled(
	const struct dom_element *element)
{
	struct vm_string *disabled;

	/* The disabled attribute's presence. */
	disabled = dom_attribute_ascii(element, "disabled");
	if (disabled != NULL)
		return 1;

	/* The control is enabled. */
	return 0;
}

/*
 * Changes a checkbox (checked or not) or checks a radio button and clears
 * the others of its group (the same name in the same form), then fires
 * input and change.
 */
static int
form_toggle(
	struct page *page,
	struct dom_element *element)
{
	int canceled;
	int checked;
	int kind;
	int error;

	/*
	 * The control's own checkedness counts from now on, not the checked
	 * attribute.  A checkbox flips; a radio button is checked and the others
	 * of its group (the same name and the same form owner) are cleared; a
	 * checked radio button stays checked.
	 */
	checked = dom_control_checked(element);
	kind = dom_control_kind(element);
	error = 0;
	if (kind == DOM_CONTROL_CHECKBOX)
		error = dom_input_set_checked(element, !checked, 1);
	else if (!checked)
		error = dom_input_set_checked(element, 1, 1);
	if (error != 0)
		return error;

	/* The control is painted again. */
	page->focus_generation++;

	/* input and change, which bubble; only input is composed. */
	error = bind_fire_event(page_input_window(page, &element->node), &element->node, "input", BIND_EVENT_BUBBLES | BIND_EVENT_COMPOSED, &canceled);
	if (error != 0)
		return error;

	/* The user's change is an interaction with the control (:user-valid, :user-invalid), which the change listeners see. */
	dom_control_set_user_validity(element, 1);
	error = bind_fire_event(page_input_window(page, &element->node), &element->node, "change", BIND_EVENT_BUBBLES, &canceled);
	if (error != 0)
		return error;

	/* Succeeded: the control changed. */
	return 0;
}

/* Finds the node after another in tree order within a root (NULL at the end). */
static const struct dom_node *
form_next(
	const struct dom_node *node,
	const struct dom_node *root)
{
	/* The first child, when there is one. */
	if (node->first_child != NULL)
		return node->first_child;

	/* Otherwise the next sibling of the node or of the nearest ancestor that has one. */
	while (node != NULL && node != root) {
		if (node->next != NULL)
			return node->next;
		node = node->parent;
	}

	/* The end of the root. */
	return NULL;
}

/* Tells whether a string is an ASCII word in any case (the word is in lower case). */
static int
form_equal_folded(
	const struct vm_string *string,
	const char *ascii)
{
	size_t length;
	size_t index;
	uint16_t unit;

	/* The lengths must agree. */
	length = strlen(ascii);
	if (string->length != length)
		return 0;

	/* Each unit, folded to lower case. */
	for (index = 0; index < length; index++) {
		unit = vm_string_at(string, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		if (unit != (uint16_t)(unsigned char)ascii[index])
			return 0;
	}

	/* The same word. */
	return 1;
}

/*
 * Deletes before and after bytes of the value's UTF-8 around its caret,
 * whole characters only (no more than the value has); *changed says
 * whether anything went.
 */
static int
form_delete_around(
	struct page *page,
	struct dom_element *element,
	uint32_t before,
	uint32_t after,
	int *changed)
{
	struct dom_control *control;
	struct wb_units value;
	size_t caret;
	size_t start;
	size_t end;
	size_t step;
	size_t bytes;
	int error;

	/* Nothing to delete. */
	*changed = 0;
	if (before == 0U && after == 0U)
		return 0;

	/* The value and the caret. */
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&value);
		return error;
	}
	caret = control->caret;
	if (caret > value.length)
		caret = value.length;

	/* Characters before the caret until their bytes cover before. */
	start = caret;
	bytes = 0;
	while (start > 0 && bytes < before) {
		step = form_step_back(&value, start);
		bytes += form_utf8_length(&value, step, start);
		start = step;
	}

	/* And after it until theirs cover after. */
	end = caret;
	bytes = 0;
	while (end < value.length && bytes < after) {
		step = form_step_on(&value, end);
		bytes += form_utf8_length(&value, end, step);
		end = step;
	}

	/* The range goes, and the caret stays at its start. */
	if (end > start) {
		error = form_replace(page, element, BIND_EDIT_AROUND, &value, start, end, NULL, 0);
		if (error == 0)
			*changed = 1;
	}

	/* The value is the control's own again. */
	wb_units_release(&value);
	if (error != 0)
		return error;

	/* Succeeded: the bytes asked for are deleted. */
	return 0;
}

/* Takes what is selected in a control out of its value, the caret at its place; *changed says something went. */
static int
form_cut_selection(
	struct page *page,
	struct dom_element *element,
	int kind,
	int *changed)
{
	struct dom_control *control;
	struct wb_units value;
	size_t start;
	size_t end;
	int backward;
	int error;

	/* Nothing selected, nothing goes. */
	*changed = 0;
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;
	if (control->caret == control->anchor)
		return 0;

	/* The value and the selection in it. */
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&value);
		return error;
	}
	dom_control_selection(control, value.length, &start, &end, &backward);

	/* The selection goes, and the caret stays at its start. */
	if (end > start) {
		error = form_replace(page, element, kind, &value, start, end, NULL, 0);
		if (error == 0)
			*changed = 1;
	} else {
		dom_control_collapse(control, start);
	}

	/* The value is the control's own again. */
	wb_units_release(&value);
	if (error != 0)
		return error;

	/* Succeeded: nothing is selected. */
	return 0;
}

/*
 * Puts data in place of the units from start to end of a control's value (value
 * holds the value as it is, and is changed here), the caret after what went in,
 * and records it as one edit of kind (a BIND_EDIT_*) for undo, before any
 * listener of the page runs.
 */
static int
form_replace(
	struct page *page,
	struct dom_element *element,
	int kind,
	struct wb_units *value,
	size_t start,
	size_t end,
	const uint16_t *data,
	size_t length)
{
	struct dom_control *control;
	struct wb_units removed;
	const uint16_t *went;
	size_t before_start;
	size_t before_end;
	size_t kept;
	size_t inserted;
	int before_backward;
	int open;
	int error;

	/* What the edit finds: whether it may join the one before, and what is selected. */
	control = element->control;
	open = control->undo_open;
	dom_control_selection(control, value->length, &before_start, &before_end, &before_backward);

	/* What goes, which the undo gives back. */
	wb_units_init(&removed);
	if (end > start) {
		error = wb_units_append(&removed, value->data + start, end - start);
		if (error != 0) {
			wb_units_release(&removed);
			return error;
		}
	}

	/* The new value goes into the control, the caret after what went in. */
	kept = value->length - (end - start);
	error = form_splice(element, value, start, end, data, length);
	if (error != 0) {
		wb_units_release(&removed);
		return error;
	}

	/* What went in, as the control keeps it (a textarea's line breaks are all made line feeds). */
	inserted = 0;
	if (control->value.length > kept)
		inserted = control->value.length - kept;
	went = NULL;
	if (inserted > 0)
		went = control->value.data + start;

	/* The edit goes into the window's history, unless it neither took nor put anything. */
	error = 0;
	if (removed.length != 0 || inserted != 0) {
		error = bind_undo_note(page_input_window(page, &element->node), element, kind, start, removed.data, removed.length, went, inserted,
		    before_start, before_end, before_backward, control->text_serial, open);
	}
	wb_units_release(&removed);
	if (error != 0)
		return error;

	/* The next edit may join this one until the selection moves; a cut's and a paste's stay their own, and so does a composition's last text. */
	control->undo_open = 1;
	if (kind == BIND_EDIT_CUT || kind == BIND_EDIT_PASTE || kind == BIND_EDIT_COMPOSE)
		control->undo_open = 0;

	/* Succeeded: the value holds the edit, and the history too. */
	return 0;
}

/* Puts the caret where a removal that found nothing to take leaves it; one that moves nothing still lets the next edit join the one before. */
static void
form_collapse_unmoved(
	struct dom_control *control,
	size_t caret)
{
	int open;

	/* Only a caret already there, with nothing selected, keeps the edits joined. */
	open = 0;
	if (control->caret == caret && control->anchor == caret)
		open = control->undo_open;
	dom_control_collapse(control, caret);
	control->undo_open = open;
}

/* Tells whether an element is drawn: it has a box, or its document has no layout to tell. */
static int
form_drawn(
	struct page *page,
	const struct dom_element *element)
{
	struct layout_tree *tree;
	const struct layout_box *box;
	layout_unit left;
	layout_unit top;
	int laid_out;
	int in_tree;

	/* Without a layout nothing can be told. */
	laid_out = page_layout_current(page);
	if (!laid_out || !page->laid_out)
		return 1;

	/* The layout of the element's document. */
	in_tree = page_frame_tree(page, element->node.document, &tree, &left, &top);
	if (!in_tree)
		return 1;

	/* An element without a box is not drawn (display: none). */
	box = layout_box_of(tree, &element->node);
	if (box == NULL)
		return 0;

	/* Succeeded: the element is drawn. */
	return 1;
}

/* Gives the BIND_EDIT_* of the removal an editing key makes. */
static int
form_undo_kind(
	int edit)
{
	/* By the key, whatever is selected. */
	switch (edit) {
	case FORM_EDIT_DELETE:
		return BIND_EDIT_FORWARD;
	case FORM_EDIT_WORD_BACKSPACE:
	case FORM_EDIT_LINE_BACKSPACE:
		return BIND_EDIT_WORD_BACKWARD;
	case FORM_EDIT_WORD_DELETE:
		return BIND_EDIT_WORD_FORWARD;
	default:
		return BIND_EDIT_BACKWARD;
	}
}

/* Counts the bytes a run of UTF-16 units takes in UTF-8. */
static size_t
form_utf8_length(
	const struct wb_units *units,
	size_t start,
	size_t end)
{
	uint32_t code_point;
	size_t used;
	size_t bytes;

	/* Each character's bytes. */
	bytes = 0;
	while (start < end) {
		used = wb_utf16_decode(units->data + start, end - start, &code_point);
		if (used == 0)
			used = 1;
		if (code_point < 0x80U)
			bytes += 1;
		else if (code_point < 0x800U)
			bytes += 2;
		else if (code_point < 0x10000U)
			bytes += 3;
		else
			bytes += 4;
		start += used;
	}

	/* The run's length in UTF-8. */
	return bytes;
}

/*
 * Finds the characters of a textarea's value on the line at a height from
 * its text's top, as the display list sets its lines in the text its
 * text-transform makes (a line ends at a line feed, which is not on it, or
 * where the text wraps): above the first line, none at the value's start;
 * below the last, none at its end.  They are places in the value.
 */
static int
form_line_at(
	const struct layout_tree *tree,
	const struct css_style *style,
	layout_unit room,
	const struct layout_shown *shown,
	layout_unit target,
	layout_unit line,
	struct layout_text_line *found_row,
	int *wraps,
	size_t *first,
	size_t *last)
{
	struct layout_text_lines lines;
	struct layout_text_line row;
	size_t count;
	int found;
	int error;

	/* Above the first line. */
	found_row->start = 0;
	found_row->end = 0;
	found_row->soft = 0;
	*wraps = 0;
	*first = 0;
	*last = 0;
	if (target < 0)
		return 0;

	/* The line the height is in, counted from the top. */
	count = 0;
	if (line > 0)
		count = (size_t)(target / line);

	/* That line's characters, when the text has it. */
	layout_text_lines_begin(&lines, tree, style, room, shown->text.data, shown->text.length);
	*wraps = lines.wrap;
	for (;;) {
		error = layout_text_lines_next(&lines, &row, &found);
		if (error != 0)
			return error;
		if (!found)
			break;
		if (count == 0) {
			*found_row = row;
			*first = layout_shown_source(shown, row.start);
			*last = layout_shown_source(shown, row.end);
			return 0;
		}
		count--;
	}

	/* Below the last line. */
	found_row->start = shown->text.length;
	found_row->end = shown->text.length;
	found_row->soft = 0;
	*first = layout_shown_source(shown, shown->text.length);
	*last = *first;
	return 0;
}

/*
 * Finds the boundary of the value (from first to last, those the line shows) nearest a point target from the line's
 * left: in the run the point is on, character by character in the run's order, past one when the point is beyond the
 * middle of what it became.  One at a run's edge is told as the place whose caret is drawn there.  *under is the
 * start of the character the point is on (the run's last when it is past the run, the place itself in an empty one).
 */
static int
form_offset_near(
	const struct layout_units_line *line,
	const struct layout_shown *shown,
	const struct wb_units *value,
	int kind,
	size_t first,
	size_t last,
	layout_unit target,
	size_t *best,
	size_t *under)
{
	const struct layout_units_run *run;
	struct layout_units_walk walk;
	layout_unit distance;
	layout_unit pen;
	layout_unit reached;
	layout_unit advance;
	size_t at;
	size_t low;
	size_t high;
	size_t index;
	size_t next;
	size_t edge;
	uint32_t code_point;
	int turned;
	int right;
	int error;

	/* The run the point is on, and the part of the value it shows. */
	at = layout_units_line_run(line, target);
	run = &line->runs[at];
	low = layout_shown_source(shown, run->start);
	if (low < first)
		low = first;
	high = layout_shown_source(shown, run->end);
	if (high > last)
		high = last;
	if (high < low)
		high = low;

	/* The point from the run's start: a turned run starts at its right. */
	turned = run->level & 1;
	distance = target - run->x;
	if (turned)
		distance = run->x + run->width - target;

	/* Walks the run's characters, which gives where each of them ends, its letters joined as drawn. */
	pen = 0;
	*best = low;
	*under = low;
	layout_units_begin(&walk, line->text, line->font, line->units, line->length, run->start, run->end);
	for (index = low; index < high; index = next) {
		/* A password's units are bullets, a character at a time; other text is passed a cluster at a time. */
		if (kind == DOM_CONTROL_PASSWORD)
			next = index + wb_utf16_decode(value->data + index, high - index, &code_point);
		else
			next = text_cluster_end(value->data, high, index);
		error = layout_units_to(&walk, layout_shown_unit(shown, next), &reached);
		if (error != 0)
			return error;
		advance = reached - pen;
		if (distance >= pen)
			*under = index;
		if (distance < pen + advance / 2)
			break;
		pen += advance;
		*best = next;
	}

	/* At the run's edge, the place whose caret is drawn there. */
	if (*best != low && *best != high)
		return 0;
	right = turned;
	if (*best == high)
		right = !turned;
	edge = layout_units_line_edge(line, at, right);
	*best = layout_shown_source(shown, edge);
	if (*best < first)
		*best = first;
	if (*best > last)
		*best = last;

	/* Succeeded: the boundary is found. */
	return 0;
}

/*
 * Finds where a point of the document lands in a text control, using the
 * geometry the display list recorded: the nearest boundary of the line the
 * point is on (a textarea's line by its height) and the character under it.
 * A point out of the content box is taken no further than a line's height
 * past it, so that a drag held out there goes on a line (or a few
 * characters) at a time.  *found is 0 for a control that is not drawn.
 */
static int
form_place_of(
	struct page *page,
	struct dom_element *element,
	int x,
	int y,
	struct form_place *place,
	int *found)
{
	struct layout_tree *tree;
	struct dom_control *control;
	const struct layout_box *box;
	struct text_font font;
	struct wb_units value;
	struct layout_shown shown;
	struct layout_text_line row;
	struct layout_units_line ordered;
	layout_unit left;
	layout_unit top;
	layout_unit point_x;
	layout_unit point_y;
	layout_unit low;
	layout_unit high;
	layout_unit target;
	layout_unit lead;
	layout_unit line;
	layout_unit ascent;
	size_t index;
	size_t first;
	size_t last;
	size_t best;
	size_t under;
	int wraps;
	int rtl;
	int kind;
	int error;
	int placed;

	/* Only a text control drawn on the page has places. */
	*found = 0;
	kind = dom_control_kind(element);
	if (kind != DOM_CONTROL_TEXT && kind != DOM_CONTROL_PASSWORD && kind != DOM_CONTROL_TEXTAREA)
		return 0;
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;
	if (!control->drawn || !page->laid_out)
		return 0;

	/* The layout of its document (an iframe's is placed on the page apart), and its box there. */
	point_x = (layout_unit)x * LAYOUT_UNIT;
	point_y = (layout_unit)y * LAYOUT_UNIT;
	placed = page_frame_tree_at(page, element->node.document, point_x, point_y, &tree, &left, &top);
	if (!placed)
		return 0;
	box = layout_box_of(tree, &element->node);
	if (box == NULL || box->style == NULL)
		return 0;

	/* The point in its document, any transform of the boxes undone (none is under a box scaled to nothing). */
	point_x -= left;
	point_y -= top;
	placed = layout_point_into(box, &point_x, &point_y);
	if (!placed)
		return 0;

	/* The height of a line of its text. */
	error = layout_control_line(tree, box->style, &line, &ascent);
	if (error != 0)
		return error;

	/* Whether the point is out of the content box along the way the control scrolls, taken at most a line past it. */
	place->outside = 0;
	if (kind == DOM_CONTROL_TEXTAREA) {
		low = control->content_y;
		high = low + control->content_height;
		if (point_y < low || point_y >= high)
			place->outside = 1;
		if (point_y < low - line)
			point_y = low - line;
		if (point_y > high + line)
			point_y = high + line;
	} else {
		low = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
		high = low + control->content_width;
		if (point_x < low || point_x >= high)
			place->outside = 1;
		if (point_x < low - line)
			point_x = low - line;
		if (point_x > high + line)
			point_x = high + line;
	}

	/* The point from the text's start, as the text was scrolled. */
	target = point_x - control->content_x + control->scroll_x;
	layout_control_font(tree, box->style, &font);

	/* The value, and the text its text-transform makes of it (a password's units as bullets). */
	wb_units_init(&value);
	layout_shown_init(&shown);
	error = dom_control_value(element, &value);
	if (error == 0)
		error = layout_shown_transform(box->style->text_transform, value.data, value.length, &shown);
	if (error == 0 && kind == DOM_CONTROL_PASSWORD) {
		for (index = 0; index < shown.text.length; index++)
			shown.text.data[index] = 0x2022U;
	}
	if (error != 0) {
		layout_shown_release(&shown);
		wb_units_release(&value);
		return error;
	}

	/* The characters the point can fall between: a field's all, a textarea's on the line the point is on. */
	first = 0;
	last = value.length;
	row.start = 0;
	row.end = shown.text.length;
	row.soft = 0;
	wraps = 0;
	if (kind == DOM_CONTROL_TEXTAREA) {
		error = form_line_at(tree, box->style, control->content_width, &shown,
		    point_y - control->content_y + layout_place_from_px((float)(element->scroll_y * box->style->zoom_base)),
		    line, &row, &wraps, &first, &last);
		if (error != 0) {
			layout_shown_release(&shown);
			wb_units_release(&value);
			return error;
		}
	}

	/* The line's direction (a field's is its value's, which a password's bullets do not tell) and its runs. */
	if (kind == DOM_CONTROL_TEXTAREA)
		rtl = layout_control_rtl(element, box->style, shown.text.data, shown.text.length, row.start);
	else
		rtl = layout_control_rtl(element, box->style, value.data, value.length, 0);
	error = layout_units_line_begin(&ordered, tree->text, &font, shown.text.data, shown.text.length, row.start, row.end, rtl);
	if (error != 0) {
		layout_shown_release(&shown);
		wb_units_release(&value);
		return error;
	}

	/* Where the display list placed it: a field's place is in its content's, a textarea's row has its own. */
	lead = 0;
	if (kind == DOM_CONTROL_TEXTAREA)
		lead = layout_control_row_lead(box->style, &ordered, control->content_width, row.soft, wraps);

	/* The boundary nearest the point, and the character under it. */
	error = form_offset_near(&ordered, &shown, &value, kind, first, last, target - lead, &best, &under);

	/* The value is no longer needed. */
	layout_units_line_end(&ordered);
	layout_shown_release(&shown);
	wb_units_release(&value);
	if (error != 0)
		return error;

	/* Succeeded: the place is told. */
	place->offset = best;
	place->under = under;
	place->soft_end = 0;
	if (kind == DOM_CONTROL_TEXTAREA && row.soft && best == last)
		place->soft_end = 1;
	*found = 1;
	return 0;
}

/*
 * Extends a text control's drag to the pointer's last place, and sets the
 * time it goes on by itself while that place is outside the control and not
 * at an end of the value.  A control that lost the focus or stopped taking
 * a selection ends the drag.
 */
static int
form_text_follow(
	struct page *page)
{
	struct dom_element *element;
	struct dom_element *focused;
	struct dom_control *control;
	struct form_place place;
	struct wb_units value;
	int holds;
	int disabled;
	int taken;
	int found;
	int changed;
	int error;

	/* The control dragged in must still be the focused text control. */
	element = page->text_drag.element;
	page->text_drag.due = 0.0;
	focused = page_focused_element(page);
	holds = form_holds_text(element);
	disabled = form_disabled(element);
	if (focused != element || !holds || disabled) {
		page_text_forget(page);
		return 0;
	}
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;

	/* A script's selection or an input method's composing ends the drag. */
	taken = form_text_taken(page, control);
	if (taken) {
		page_text_forget(page);
		return 0;
	}

	/* Where the pointer is in the control, as the page is laid out now. */
	(void)page_layout_current(page);
	error = form_place_of(page, element, page->text_drag.x, page->text_drag.y, &place, &found);
	if (error != 0)
		return error;
	if (!found)
		return 0;

	/* The selection from what the press took to there, within the value as it is now. */
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&value);
		return error;
	}
	dom_control_clamp(control, value.length);
	changed = form_text_extend(page, &value, &place);
	if (place.outside && place.offset != 0 && place.offset != value.length)
		page->text_drag.due = page->now + PAGE_TEXT_SCROLL_MS;
	wb_units_release(&value);
	if (!changed)
		return 0;

	/* The page paints it, a textarea scrolls to the caret's line, and hears of it. */
	error = form_caret_tell(page, element, BIND_TEXT_TELL_CHANGED);
	if (error != 0)
		return error;

	/* Succeeded: the selection is extended. */
	return 0;
}

/*
 * Selects from what a press took (text_drag's start and end) to what a place
 * takes: the whole of both, the caret at the place's side; tells whether the
 * selection changed.
 */
static int
form_text_extend(
	struct page *page,
	const struct wb_units *value,
	const struct form_place *place)
{
	struct dom_control *control;
	size_t start;
	size_t end;
	size_t low;
	size_t high;
	size_t caret;
	size_t anchor;
	int line_end;

	/* What the place takes, and what the press took within the value as it is now. */
	control = page->text_drag.element->control;
	form_text_range(page->text_drag.element, page->text_drag.unit, value, place, &low, &high);
	start = page->text_drag.start;
	if (start > value->length)
		start = value->length;
	end = page->text_drag.end;
	if (end > value->length)
		end = value->length;

	/* The two together: backward, with the caret at the front, when the place is before what the press took. */
	caret = control->caret;
	anchor = control->anchor;
	line_end = control->line_end;
	if (low < start) {
		dom_control_select(control, low, end, 1);
	} else {
		if (high < end)
			high = end;
		dom_control_select(control, start, high, 0);
	}

	/* A caret at the end of a line that wraps shows on that line. */
	if (page->text_drag.unit == PAGE_TEXT_CHARACTER && place->soft_end && control->caret == place->offset)
		control->line_end = 1;

	/* The selection as the drag leaves it, and what the release tells of. */
	page->text_drag.caret = control->caret;
	page->text_drag.anchor = control->anchor;
	page->text_drag.selected = 0;
	if (control->caret != control->anchor)
		page->text_drag.selected = 1;

	/* Whether anything moved. */
	if (control->caret != caret || control->anchor != anchor || control->line_end != line_end)
		return 1;
	return 0;
}

/* Tells whether a drag's control was taken from it: an input method composes in it, or its selection is not the one the drag last left. */
static int
form_text_taken(
	const struct page *page,
	const struct dom_control *control)
{
	/* A composition goes on from the caret, not from the drag. */
	if (control->composing)
		return 1;

	/* A selection made meanwhile (by a script, or by a key). */
	if (control->caret != page->text_drag.caret || control->anchor != page->text_drag.anchor)
		return 1;

	/* The drag's own. */
	return 0;
}

/*
 * Gives what a place takes of a value: the place itself by characters; by
 * words the word under it; by lines a field's whole value and a textarea's
 * paragraph (with its line feed).  A password's words are not told, so a
 * double click takes all of it.
 */
static void
form_text_range(
	const struct dom_element *element,
	enum page_text_unit unit,
	const struct wb_units *value,
	const struct form_place *place,
	size_t *start,
	size_t *end)
{
	size_t low;
	size_t high;
	int kind;

	/* By characters. */
	*start = place->offset;
	*end = place->offset;
	if (unit == PAGE_TEXT_CHARACTER)
		return;

	/* A word. */
	kind = dom_control_kind(element);
	if (unit == PAGE_TEXT_WORD && kind != DOM_CONTROL_PASSWORD) {
		page_word_around(value, place->under, start, end);
		return;
	}

	/* The whole value of a field or a password. */
	*start = 0;
	*end = value->length;
	if (unit == PAGE_TEXT_WORD || kind != DOM_CONTROL_TEXTAREA)
		return;

	/* Back to the start of the textarea's paragraph. */
	low = place->under;
	while (low > 0 && value->data[low - 1U] != '\n')
		low--;

	/* On past its line feed. */
	high = place->under;
	while (high < value->length && value->data[high] != '\n')
		high++;
	if (high < value->length)
		high++;

	/* The paragraph. */
	*start = low;
	*end = high;
}

/*
 * Highlights the selected text of a control, line by line where its display
 * list put the lines, cut to its content box; nothing for an empty selection.
 */
static int
form_paint_selection(
	struct paint_list *list,
	const struct layout_tree *tree,
	struct dom_element *element)
{
	struct dom_control *control;
	const struct layout_box *box;
	struct wb_units value;
	struct layout_shown shown;
	struct layout_text_lines lines;
	struct layout_text_line row;
	struct text_glyph glyph;
	struct text_metrics metrics;
	struct paint_around around;
	layout_unit line;
	layout_unit ascent;
	layout_unit top;
	layout_unit space;
	size_t start;
	size_t end;
	size_t index;
	size_t first;
	uint32_t pin;
	int backward;
	int field_rtl;
	int rtl;
	int found;
	int error;

	/* A ::selection rule's colors are drawn with the field's text. */
	if (tree->selection_control == element)
		return 0;

	/* The control's box, without which nothing is drawn. */
	control = element->control;
	box = layout_box_of(tree, &element->node);
	if (box == NULL)
		return 0;

	/* The value, the selection in it, and the text shown with where the selection is in that. */
	wb_units_init(&value);
	layout_shown_init(&shown);
	start = 0;
	end = 0;
	field_rtl = 0;
	error = dom_control_value(element, &value);
	if (error == 0) {
		dom_control_selection(control, value.length, &start, &end, &backward);
		error = layout_shown_transform(box->style->text_transform, value.data, value.length, &shown);
		field_rtl = layout_control_rtl(element, box->style, value.data, value.length, 0);
	}
	wb_units_release(&value);
	if (error != 0) {
		layout_shown_release(&shown);
		return error;
	}

	/* The selection's ends in the text shown. */
	start = layout_shown_unit(&shown, start);
	end = layout_shown_unit(&shown, end);

	/* A password shows a bullet for each unit, as it is drawn. */
	if (box->control == DOM_CONTROL_PASSWORD) {
		for (index = 0; index < shown.text.length; index++)
			shown.text.data[index] = 0x2022U;
	}

	/* Nothing is selected in the text shown. */
	if (end <= start) {
		layout_shown_release(&shown);
		return 0;
	}

	/* The lines as they are drawn, and the width of a space, which a selected line feed takes. */
	layout_text_lines_begin(&lines, tree, box->style, control->content_width, shown.text.data, shown.text.length);
	error = text_glyph(tree->text, &lines.font, 0x20U, 0, &glyph);
	if (error != 0) {
		layout_shown_release(&shown);
		return error;
	}
	space = (layout_unit)glyph.advance_units;

	/* Cut as the control's content is: by the clipping boxes around it and its own padding box. */
	error = paint_around_begin(list, tree, box, 1, &around);
	if (error != 0) {
		layout_shown_release(&shown);
		return error;
	}

	/* A field has one line, where its caret is drawn; a textarea's are walked down from its content box's top. */
	first = list->items.count;
	if (box->control != DOM_CONTROL_TEXTAREA) {
		row.start = 0;
		row.end = shown.text.length;
		row.soft = 0;
		error = form_paint_selected_line(list, control, box, &lines, &row, field_rtl, start, end, control->caret_top, space);
	} else {
		/* The first line's top, as the display list places it. */
		error = layout_control_line(tree, box->style, &line, &ascent);
		if (error == 0)
			error = text_font_metrics(tree->text, &lines.font, &metrics);
		top = 0;
		if (error == 0) {
			top = control->content_y - layout_place_from_px((float)(element->scroll_y * box->style->zoom_base)) + ascent -
			    (layout_unit)metrics.ascent * LAYOUT_UNIT;
		}

		/* Each line until the selection or the content box is past; the ones above the box are not measured. */
		while (error == 0) {
			error = layout_text_lines_next(&lines, &row, &found);
			if (error != 0 || !found)
				break;
			if (top >= control->content_y + control->content_height || row.start >= end)
				break;
			if (top + control->caret_height > control->content_y) {
				rtl = layout_control_rtl(element, box->style, shown.text.data, shown.text.length, row.start);
				error = form_paint_selected_line(list, control, box, &lines, &row, rtl, start, end, top, space);
			}
			top += line;
		}
	}
	layout_shown_release(&shown);
	if (error != 0)
		return error;

	/* The highlight moves as the box of its control does, and the clips end. */
	pin = layout_pin_of(tree, box);
	paint_pin_items(list, first, pin);
	error = paint_around_end(list, &around, pin);
	if (error != 0)
		return error;

	/* Succeeded: the selection is highlighted. */
	return 0;
}

/*
 * Highlights what of a line of a control's text is selected (from start to
 * end of the text), run by run in the order they show (those that touch as
 * one), and the room of a space past its end, in its direction, when the line
 * feed that ends it is selected; top is the line's.
 */
static int
form_paint_selected_line(
	struct paint_list *list,
	const struct dom_control *control,
	const struct layout_box *box,
	const struct layout_text_lines *lines,
	const struct layout_text_line *row,
	int rtl,
	size_t start,
	size_t end,
	layout_unit top,
	layout_unit space)
{
	struct layout_units_line ordered;
	layout_unit origin;
	layout_unit left;
	layout_unit right;
	layout_unit span_left;
	layout_unit span_right;
	size_t from;
	size_t to;
	size_t index;
	int broken;
	int pending;
	int error;

	/* The part of the line selected. */
	from = start;
	if (from < row->start)
		from = row->start;
	to = end;
	if (to > row->end)
		to = row->end;

	/* A line that a line feed ends shows that feed as selected, even when the line is empty. */
	broken = 0;
	if (!row->soft && row->end < lines->length && start <= row->end && end > row->end)
		broken = 1;

	/* Nothing of the line is selected. */
	if (from > to)
		return 0;
	if (from == to && !broken)
		return 0;

	/* The line as it is drawn, from where its left stands on the page, scrolled. */
	error = layout_units_line_begin(&ordered, lines->text, &lines->font, lines->units, lines->length, row->start, row->end, rtl);
	if (error != 0)
		return error;
	origin = control->content_x - control->scroll_x;
	if (box->control == DOM_CONTROL_TEXTAREA)
		origin += layout_control_row_lead(box->style, &ordered, control->content_width, row->soft, lines->wrap);

	/* The line feed's space at the left of a right-to-left line, then each run's part, joined to the one it touches. */
	pending = 0;
	left = 0;
	right = 0;
	if (broken && rtl) {
		left = origin - space;
		right = origin;
		pending = 1;
	}
	for (index = 0; index < ordered.count && error == 0; index++) {
		error = layout_units_run_span(&ordered, index, from, to, &span_left, &span_right);
		if (error != 0 || span_right <= span_left)
			continue;
		span_left += origin;
		span_right += origin;
		if (pending && span_left <= right) {
			right = span_right;
			continue;
		}
		if (pending)
			error = form_paint_highlight(list, control, box, left, right, top);
		left = span_left;
		right = span_right;
		pending = 1;
	}

	/* The line feed's space at the right of another line. */
	if (error == 0 && broken && !rtl) {
		span_left = origin + ordered.width;
		if (pending && span_left <= right) {
			right = span_left + space;
		} else {
			if (pending)
				error = form_paint_highlight(list, control, box, left, right, top);
			left = span_left;
			right = span_left + space;
			pending = 1;
		}
	}
	layout_units_line_end(&ordered);
	if (error != 0)
		return error;

	/* The last part. */
	if (pending) {
		error = form_paint_highlight(list, control, box, left, right, top);
		if (error != 0)
			return error;
	}

	/* Succeeded: the line's selection is highlighted. */
	return 0;
}

/* Paints a highlight from left to right on the line at top, cut at the control's content box. */
static int
form_paint_highlight(
	struct paint_list *list,
	const struct dom_control *control,
	const struct layout_box *box,
	layout_unit left,
	layout_unit right,
	layout_unit top)
{
	layout_unit edge;
	layout_unit upper;
	layout_unit lower;
	int error;

	/* Cut at the content box, past which a long line's text would reach into the padding. */
	edge = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	if (left < edge)
		left = edge;
	if (right > edge + control->content_width)
		right = edge + control->content_width;
	upper = top;
	if (upper < control->content_y)
		upper = control->content_y;
	lower = top + control->caret_height;
	if (lower > control->content_y + control->content_height)
		lower = control->content_y + control->content_height;
	if (right <= left || lower <= upper)
		return 0;

	/* The highlight, over the text as a page's selection is. */
	error = paint_add_rect(list, left, upper, right - left, lower - upper, PAGE_SELECTION_COLOR);
	if (error != 0)
		return error;

	/* Succeeded: the part is highlighted. */
	return 0;
}

/*
 * Scrolls a textarea, as little as it takes, so that the line its caret is
 * on is wholly in its content box (after a key edited its value or moved
 * the caret), with its lines set as the display list sets them.
 */
static void
form_textarea_reveal(
	struct page *page,
	struct dom_element *element)
{
	struct layout_tree *tree;
	const struct layout_box *box;
	struct dom_control *control;
	struct wb_units value;
	struct layout_shown shown;
	struct layout_text_lines lines;
	struct layout_text_line row;
	layout_unit left;
	layout_unit top;
	layout_unit line;
	layout_unit ascent;
	layout_unit at;
	layout_unit start;
	layout_unit height;
	layout_unit next;
	size_t caret;
	double zoom;
	int found;
	int error;

	/* A textarea laid out on the page, and its line. */
	control = dom_control_of(element);
	if (control == NULL || dom_control_kind(element) != DOM_CONTROL_TEXTAREA || !page->laid_out ||
	    !page_frame_tree(page, element->node.document, &tree, &left, &top))
		return;
	box = layout_box_of(tree, &element->node);
	if (box == NULL || box->style == NULL || layout_control_line(tree, box->style, &line, &ascent) != 0)
		return;

	/* The top of the caret's line below the text's top (at a wrap, the line after), and the height of all the lines. */
	wb_units_init(&value);
	layout_shown_init(&shown);
	error = dom_control_value(element, &value);
	if (error == 0)
		error = layout_shown_transform(box->style->text_transform, value.data, value.length, &shown);
	caret = layout_shown_unit(&shown, control->caret < value.length ? control->caret : value.length);
	wb_units_release(&value);
	start = -1;
	height = 0;
	layout_text_lines_begin(&lines, tree, box->style, control->drawn ? control->content_width : box->width, shown.text.data,
	    shown.text.length);
	while (error == 0) {
		error = layout_text_lines_next(&lines, &row, &found);
		if (error != 0 || !found)
			break;
		if (start < 0 && caret >= row.start && (caret < row.end || (caret == row.end && (!row.soft || control->line_end))))
			start = height;
		height = layout_pen_advance(height, line);
	}
	layout_shown_release(&shown);
	if (error != 0 || start < 0)
		return;

	/*
	 * Not past the last line (a deletion may have taken lines away), and as little as brings the whole line into the
	 * content box; the element keeps its document's CSS pixels.
	 */
	zoom = box->style->zoom_base > 0.0f ? (double)box->style->zoom_base : 1.0;
	at = layout_place_from_px((float)(element->scroll_y * zoom));
	next = at;
	if (next > height - box->height)
		next = height - box->height;
	if (next < 0)
		next = 0;
	if (start + line > next + box->height)
		next = start + line - box->height;
	if (start < next)
		next = start;
	if (next == at)
		return;
	element->scroll_y = (double)layout_to_px(next) / zoom;
	dom_note_change(&element->node, DOM_CHANGE_SCROLL, NULL, NULL);
	(void)bind_note_scroll(&element->node, 1);
}

/*
 * Brings a textarea's caret line into view within its content box, laying out
 * the page first when needed (e.g. when focus() runs before the first paint).
 */
void
page_textarea_reveal(
	struct page *page,
	struct dom_element *element)
{
	if (element == NULL || dom_control_kind(element) != DOM_CONTROL_TEXTAREA)
		return;
	if (!page->laid_out)
		(void)page_layout_current(page);
	form_textarea_reveal(page, element);
}

/*
 * Finds the row of a list box under a point in document coordinates: the
 * option or optgroup drawn there, or the node itself when it is not a
 * select drawn as a list box or the point is on no row (below the last, or
 * on the room of its scroll bar).
 */
struct dom_node *
page_hit_list_box(
	const struct layout_tree *tree,
	struct dom_node *node,
	layout_unit x,
	layout_unit y)
{
	const struct layout_box *box;
	struct dom_element *element;
	struct dom_node *row;
	const struct layout_list_row *entry;
	struct dom_node *found;
	layout_unit left;
	layout_unit top;
	struct layout_list_bar bar;
	size_t cursor;
	int nested;

	if (node == NULL || node->type != DOM_ELEMENT)
		return node;
	element = (struct dom_element *)node;
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_SELECT || dom_select_list_rows(element) == 0)
		return node;
	box = layout_box_of(tree, node);
	if (box == NULL || box->control != DOM_CONTROL_SELECT || box->list_rows == NULL)
		return node;
	if (!page_box_content_origin(tree, box, node, &left, &top))
		return node;
	if (!layout_point_into(box, &x, &y))
		return node;
	layout_list_bar(box, 0, &bar);
	x -= left + bar.rows_x;
	y -= top;
	if (x < 0 || x >= box->width - bar.width || y < 0 || y >= box->height)
		return node;
	y += layout_place_from_px((float)(element->scroll_y * box->style->zoom_eff));

	/* The option under the point; an optgroup's padding is the optgroup's, and a gap between rows is the select's. */
	found = node;
	cursor = 0;
	for (row = dom_select_row_next(node, NULL, &nested); row != NULL; row = dom_select_row_next(node, row, &nested)) {
		entry = layout_list_row_match(box->list_rows, row, &cursor);
		if (entry == NULL || y < entry->y || y >= entry->y + entry->height || x < entry->x || x >= box->width - bar.width - entry->inset)
			continue;
		if (!entry->group)
			return row;
		found = row;
	}
	return found;
}

/* Scrolls a list box so that the row of an option is wholly shown (as little as it takes). */
static void
form_list_reveal(
	struct page *page,
	struct dom_element *select,
	struct dom_element *option)
{
	struct layout_tree *tree;
	const struct layout_box *box;
	const struct layout_list_row *entry;
	layout_unit left;
	layout_unit top;
	layout_unit height;
	layout_unit start;
	layout_unit shown;
	layout_unit next;
	float zoom;

	if (!page_frame_tree(page, select->node.document, &tree, &left, &top))
		return;
	box = layout_box_of(tree, &select->node);
	if (box == NULL || box->control != DOM_CONTROL_SELECT || box->style == NULL)
		return;
	entry = layout_list_row_find(box->list_rows, &option->node);
	if (entry == NULL)
		return;
	height = entry->height;
	zoom = box->style->zoom_eff > 0.0f ? box->style->zoom_eff : 1.0f;
	start = entry->y;
	shown = layout_place_from_px((float)(select->scroll_y * zoom));
	next = shown;
	if (start < shown)
		next = start;
	else if (start + height > shown + box->height)
		next = start + height - box->height;
	if (next == shown)
		return;
	select->scroll_y = (double)layout_to_px(next) / zoom;
	dom_note_change(&select->node, DOM_CHANGE_SCROLL, NULL, NULL);
	(void)bind_note_scroll(&select->node, 1);
}

/*
 * What the main button's press does in a list box after the focus moved (the default action of mousedown): the option
 * under it is chosen (alone, toggled with Ctrl, or the range from the last chosen with Shift in a multiple select) and
 * its row is scrolled into view.  The drag goes on choosing (page_list_box_drag), and the release fires input and
 * change when the selection differs from the one before the press (page_list_box_release).
 */
int
page_list_box_press(
	struct page *page,
	const struct page_pointer *pointer)
{
	struct dom_node *node;
	struct dom_node *owner;
	struct dom_element *select;
	struct dom_element *option;
	int how;

	page->list_pressed = NULL;
	page->list_scrolling = 0;
	page->list_scroll_due = 0.0;

	/* The option under the point of the page as the listeners before this left it. */
	(void)page_layout_current(page);
	node = page_input_element_at(page, pointer->x, pointer->y, 1);
	if (node == NULL || !dom_element_is(node, DOM_NS_HTML, DOM_TAG_OPTION))
		return 0;
	owner = dom_option_select(node);
	if (owner == NULL)
		return 0;
	select = (struct dom_element *)owner;
	option = (struct dom_element *)node;
	if (dom_select_list_rows(select) == 0 || dom_element_disabled(select) || dom_element_disabled(option))
		return 0;
	how = DOM_SELECT_ONLY;
	if ((pointer->modifiers & BIND_MOD_CTRL) != 0U)
		how = DOM_SELECT_TOGGLE;
	else if ((pointer->modifiers & BIND_MOD_SHIFT) != 0U)
		how = DOM_SELECT_RANGE;
	dom_select_remember(select);
	(void)dom_select_choose(select, option, page->list_anchor, how);
	if (how != DOM_SELECT_RANGE || page->list_anchor == NULL || dom_option_select(&page->list_anchor->node) != owner)
		page->list_anchor = option;
	page->list_end = option;

	/* The drag gives the range from the anchor what the press gave the option; a press with Ctrl keeps the others. */
	page->list_pressed = select;
	page->list_state = how == DOM_SELECT_TOGGLE ? option->option_selected : 1;
	page->list_keep = how == DOM_SELECT_TOGGLE;
	form_list_reveal(page, select, option);
	return 0;
}

/*
 * The mouse moves with the main button held after a press chose in a list box, and mousemove was not canceled (its
 * default action): the options from the anchor to the one under the pointer take what the press gave (page_list_box_
 * press), and once the pointer was over the list box, it scrolls while the pointer is near or past its top or bottom.
 */
int
page_list_box_drag(
	struct page *page,
	const struct page_pointer *pointer)
{
	struct dom_element *select;
	struct dom_node *node;

	if (page->list_pressed == NULL || (pointer->buttons & 1U) == 0U)
		return 0;

	/* The boxes as the listeners of the move left them (the select is read after the layout). */
	(void)page_layout_current(page);
	select = page->list_pressed;
	if (!dom_is_connected(&select->node) || dom_select_list_rows(select) == 0 || dom_element_disabled(select))
		return 0;
	page->list_x = pointer->x;
	page->list_y = pointer->y;
	node = page_input_element_at(page, pointer->x, pointer->y, 1);
	if (node == &select->node)
		page->list_scrolling = 1;
	if (node != NULL && dom_element_is(node, DOM_NS_HTML, DOM_TAG_OPTION) && dom_option_select(node) == &select->node) {
		page->list_scrolling = 1;
		page->list_end = (struct dom_element *)node;
		if (page->list_anchor != NULL && dom_option_select(&page->list_anchor->node) == &select->node)
			(void)dom_select_drag(select, page->list_anchor, (struct dom_element *)node, page->list_state, page->list_keep);
	}
	if (page->list_scrolling && page->list_scroll_due == 0.0)
		page->list_scroll_due = page->now + PAGE_LIST_SCROLL_MS;
	return 0;
}

/*
 * A step of a drag's scroll of a list box (list_scroll_due came): the list box scrolls by as much as it takes to show
 * the point FORM_LIST_BELT pixels past the pointer, when the pointer is within that of the top or the bottom of its
 * border box or past it.  The next step is due when it moved; one that cannot move waits for the pointer's next move.
 */
int
page_list_box_scroll(
	struct page *page)
{
	struct dom_element *select;
	struct layout_tree *tree;
	const struct layout_box *box;
	layout_unit left;
	layout_unit top;
	layout_unit content_x;
	layout_unit content_y;
	layout_unit x;
	layout_unit y;
	layout_unit belt;
	layout_unit low;
	layout_unit high;
	layout_unit delta;
	int placed;

	page->list_scroll_due = 0.0;
	select = page->list_pressed;
	if (select == NULL || !page->list_scrolling || (page->pointers[0].buttons & 1U) == 0U)
		return 0;
	x = (layout_unit)page->list_x * LAYOUT_UNIT;
	y = (layout_unit)page->list_y * LAYOUT_UNIT;
	placed = page_frame_tree_at(page, select->node.document, x, y, &tree, &left, &top);
	if (!placed)
		return 0;
	box = layout_box_of(tree, &select->node);
	if (box == NULL || box->control != DOM_CONTROL_SELECT || !page_box_content_origin(tree, box, &select->node, &content_x, &content_y))
		return 0;
	x = (layout_unit)page->list_x * LAYOUT_UNIT - left;
	y = (layout_unit)page->list_y * LAYOUT_UNIT - top;
	if (!layout_point_into(box, &x, &y))
		return 0;

	/* The point past the pointer, from the padding box's top or bottom (as the pointer is from the border box's). */
	y -= content_y;
	belt = layout_from_px((float)FORM_LIST_BELT);
	low = -box->padding[CSS_TOP];
	high = box->height + box->padding[CSS_BOTTOM];
	delta = 0;
	if (y < low - box->border[CSS_TOP] + belt && y - belt < low)
		delta = y - belt - low;
	else if (y > high + box->border[CSS_BOTTOM] - belt && y + belt + LAYOUT_UNIT > high)
		delta = y + belt + LAYOUT_UNIT - high;
	if (delta == 0 || !page_scroll_move(page, &select->node, 0.0, (double)layout_to_px(delta), NULL))
		return 0;
	page->list_scroll_due = page->now + PAGE_LIST_SCROLL_MS;
	return 0;
}

/*
 * Fires input, then change if the select is still connected, for a selection the person made (a release in a list box,
 * or a key on a closed select); the caller has checked that it differs from the one before.
 */
int
page_select_changed(
	struct page *page,
	struct dom_element *select)
{
	int ignored;
	int error;

	error = vm_heap_add_root(page->heap, (struct vm_cell **)&select);
	if (error != 0)
		return error;
	page->focus_generation++;
	error = bind_fire_event(page_input_window(page, &select->node), &select->node, "input", BIND_EVENT_BUBBLES | BIND_EVENT_COMPOSED, &ignored);
	if (error == 0 && dom_is_connected(&select->node)) {
		/* The user's choice is an interaction with the select (:user-valid, :user-invalid), which the change listeners see. */
		dom_control_set_user_validity(select, 1);
		error = bind_fire_event(page_input_window(page, &select->node), &select->node, "change", BIND_EVENT_BUBBLES, &ignored);
	}
	vm_heap_remove_root(page->heap, (struct vm_cell **)&select);
	return error;
}

/* The main button's release after a press chose in a list box: input and change when the selection differs from the one before the press, unless mouseup was canceled. */
int
page_list_box_release(
	struct page *page,
	int canceled)
{
	struct dom_element *select;

	select = page->list_pressed;
	page->list_pressed = NULL;
	page->list_scrolling = 0;
	page->list_scroll_due = 0.0;
	if (select == NULL || canceled || !page_pointer_shows(page, &select->node) || !dom_select_changed_since(select))
		return 0;
	return page_select_changed(page, select);
}

/*
 * What the main button's press does on the scroll bar of a list box, after the focus moved (the default action of
 * mousedown): an arrow moves the list by a row, the track by as much as the box shows toward the press, and the thumb
 * is taken, to be moved by the drag (page_list_bar_drag).  Nothing is chosen.
 */
void
page_list_bar_press(
	struct page *page,
	const struct page_pointer *pointer)
{
	struct dom_node *node;
	struct dom_element *select;
	struct layout_list_bar bar;
	const struct layout_box *box;
	layout_unit x;
	layout_unit y;
	double step;
	int placed;

	page->bar_pressed = NULL;

	/* The list box under the point (its bar is the select's own: no row is there). */
	(void)page_layout_current(page);
	node = page_input_element_at(page, pointer->x, pointer->y, 1);
	if (node == NULL || !dom_element_is(node, DOM_NS_HTML, DOM_TAG_SELECT))
		return;
	select = (struct dom_element *)node;
	placed = form_list_bar_at(page, select, pointer->x, pointer->y, &box, &bar, &x, &y);
	if (!placed || x < bar.x || x >= bar.x + bar.width || y < 0 || y >= bar.height)
		return;

	/* The arrows, then the thumb, then the track on either side of it (a box with no room for a thumb has only arrows). */
	if (y < bar.button) {
		step = -(double)layout_to_px(box->list_rows->item);
	} else if (y >= bar.height - bar.button) {
		step = (double)layout_to_px(box->list_rows->item);
	} else if (bar.thumb <= 0) {
		return;
	} else if (y >= bar.thumb_at && y < bar.thumb_at + bar.thumb) {
		page->bar_pressed = select;
		page->bar_offset = y - bar.thumb_at;
		return;
	} else if (y < bar.thumb_at) {
		step = -(double)layout_to_px(bar.height);
	} else {
		step = (double)layout_to_px(bar.height);
	}
	(void)page_scroll_move(page, &select->node, 0.0, step, NULL);
}

/*
 * The mouse moves with the main button held on a list box's thumb: the list scrolls so that the thumb stays under the
 * pointer, wherever the pointer is.
 */
void
page_list_bar_drag(
	struct page *page,
	const struct page_pointer *pointer)
{
	struct dom_element *select;
	struct page_scroll_state state;
	struct layout_list_bar bar;
	const struct layout_box *box;
	struct layout_tree *tree;
	layout_unit left;
	layout_unit top;
	layout_unit x;
	layout_unit y;
	layout_unit place;
	layout_unit room;
	double target;
	int placed;
	int ranged;

	select = page->bar_pressed;
	if (select == NULL || (pointer->buttons & 1U) == 0U)
		return;

	/* A script may have taken the list out, made it a menu, disabled it or taken its bar away. */
	(void)page_layout_current(page);
	placed = form_list_bar_at(page, select, pointer->x, pointer->y, &box, &bar, &x, &y);
	if (!placed || bar.thumb <= 0) {
		page->bar_pressed = NULL;
		return;
	}
	if (!page_frame_tree_at(page, select->node.document, (layout_unit)pointer->x * LAYOUT_UNIT, (layout_unit)pointer->y * LAYOUT_UNIT, &tree, &left, &top))
		return;
	ranged = page_user_scroll_range(tree, select, &state);
	room = bar.track - bar.thumb;
	if (!ranged || room <= 0)
		return;

	/* The place of the thumb on its track, and the scroll that puts it there. */
	place = y - page->bar_offset - bar.track_at;
	if (place < 0)
		place = 0;
	if (place > room)
		place = room;
	target = state.low_y + (double)place / (double)room * (state.high_y - state.low_y);
	(void)page_scroll_move(page, &select->node, 0.0, target - state.y, NULL);
}

/* The main button's release lets go of a list box's thumb. */
void
page_list_bar_release(
	struct page *page)
{
	page->bar_pressed = NULL;
}

/*
 * Finds the scroll bar of a list box that can be used and where a point of the page is from the bar's top (x from the
 * content box's left, as the bar's own places are).  Returns 0 for one that is not a list box, is disabled, has no box
 * or no bar.
 */
static int
form_list_bar_at(
	struct page *page,
	struct dom_element *select,
	int point_x,
	int point_y,
	const struct layout_box **out_box,
	struct layout_list_bar *bar,
	layout_unit *out_x,
	layout_unit *out_y)
{
	const struct layout_box *box;
	struct layout_tree *tree;
	layout_unit left;
	layout_unit top;
	layout_unit content_x;
	layout_unit content_y;
	layout_unit x;
	layout_unit y;

	if (!dom_is_connected(&select->node) || dom_select_list_rows(select) == 0 || dom_element_disabled(select))
		return 0;
	x = (layout_unit)point_x * LAYOUT_UNIT;
	y = (layout_unit)point_y * LAYOUT_UNIT;
	if (!page_frame_tree_at(page, select->node.document, x, y, &tree, &left, &top))
		return 0;
	box = layout_box_of(tree, &select->node);
	if (box == NULL || box->control != DOM_CONTROL_SELECT || box->list_rows == NULL ||
	    !page_box_content_origin(tree, box, &select->node, &content_x, &content_y))
		return 0;
	x = (layout_unit)point_x * LAYOUT_UNIT - left;
	y = (layout_unit)point_y * LAYOUT_UNIT - top;
	if (!layout_point_into(box, &x, &y))
		return 0;
	layout_list_bar(box, layout_place_from_px((float)(select->scroll_y * box->style->zoom_eff)), bar);
	if (bar->width <= 0)
		return 0;
	*out_box = box;
	*out_x = x - content_x;
	*out_y = y - content_y - bar->top;
	return 1;
}

/*
 * What the main button's press does on a slider, before the focus moves (the default action of mousedown): the value
 * becomes the one under the pointer, unless the press is on the thumb.  The drag goes on moving it (page_range_drag),
 * and the release fires change (page_range_release).
 */
int
page_range_press(
	struct page *page,
	const struct page_pointer *pointer)
{
	struct dom_node *node;
	struct dom_element *element;
	struct wb_units before;
	int connected;
	int kind;
	int disabled;
	int error;

	/* No slider and no media track is pressed until the point is on one. */
	page->range_pressed = NULL;
	page->media_pressed = NULL;
	page->media_sought = 0;

	/* The element the mouse's press was on, as for the focus: the listeners of mousedown may have put another there.  A finger's tap has the point alone. */
	node = NULL;
	if (pointer->contact == 0U)
		node = page->pointers[0].pressed;
	if (node == NULL || !dom_is_connected(node))
		node = page_input_element_at(page, pointer->x, pointer->y, 1);
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (struct dom_element *)node;
	kind = dom_control_kind(element);
	if (kind != DOM_CONTROL_RANGE) {
		/* The track of a media element's controls is pressed and dragged as a slider is. */
		page_media_track_press(page, element, pointer);
		return 0;
	}

	/* A disabled one takes nothing. */
	disabled = dom_element_disabled(element);
	if (disabled)
		return 0;

	/* It is kept for the drag and the release, painted pressed, then takes the value under the press. */
	page->range_pressed = element;
	page->focus_generation++;

	/* The mouse is the slider's while it is dragged (a tap has no drag). */
	if (pointer->contact == 0U)
		page_pointer_drag(page, element);
	error = form_range_point(page, element, pointer, 1);
	if (error != 0)
		return error;

	/* If input detached the slider or changed its type, stop tracking it and drop its pending edit before any blur. */
	element = page->range_pressed;
	if (element != NULL) {
		connected = dom_is_connected(&element->node);
		kind = dom_control_kind(element);
		if (!connected || kind != DOM_CONTROL_RANGE) {
			page->range_pressed = NULL;
			page_pointer_drag(page, NULL);
			wb_units_init(&before);
			dom_control_take_edit(element, &before);
			wb_units_release(&before);
		}
	}

	/* Succeeded: the press is on the slider. */
	return 0;
}

/*
 * The mouse moves with the main button held after a press on a slider, and mousemove was not canceled (its default
 * action): the value becomes the one under the pointer, wherever the pointer is.
 */
int
page_range_drag(
	struct page *page,
	const struct page_pointer *pointer)
{
	int held;
	int error;

	/* Only a press on a slider whose button is still held, and while the slider has the mouse its press gave it. */
	if (!page->pointers[0].capture_thumb || (pointer->buttons & 1U) == 0U)
		return 0;

	/* The listeners of the move may have made it a slider that cannot be dragged. */
	held = page_range_held(page);
	if (!held)
		return 0;

	/* The track of a media element's controls follows the pointer. */
	if (page->media_pressed != NULL) {
		page_media_track_drag(page, pointer);
		return 0;
	}

	/* The value under the pointer. */
	error = form_range_point(page, page->range_pressed, pointer, 0);
	if (error != 0)
		return error;

	/* Succeeded: the slider followed the pointer. */
	return 0;
}

/* Tells whether the slider the main button was pressed on can still be dragged: a script may have taken it out, made it something else, disabled it or taken its box away. */
int
page_range_held(
	struct page *page)
{
	int ready;

	/* A media element whose track is pressed. */
	if (page->media_pressed != NULL) {
		ready = page_media_track_held(page, page->media_pressed);
		return ready;
	}

	/* The slider pressed. */
	if (page->range_pressed == NULL)
		return 0;
	ready = form_range_ready(page, page->range_pressed);
	return ready;
}

/*
 * The main button's release after a press on a slider: change when the value is not the one from before the press.  A
 * canceled mouseup does not stop it (as in Chromium), as the value has moved already.
 */
int
page_range_release(
	struct page *page)
{
	struct dom_element *element;
	struct wb_units before;
	int shown;
	int kind;
	int error;

	/* A media element's track is let go. */
	page_media_track_release(page);

	/* No press on a slider. */
	element = page->range_pressed;
	if (element == NULL)
		return 0;

	/* The listeners of change may take the element out, so it stays a root while they run. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;
	page->range_pressed = NULL;

	/* The mouse is no longer the slider's. */
	page_pointer_drag(page, NULL);

	/* It is painted at rest again. */
	page->focus_generation++;

	/* A slider the page no longer shows (a script took it or its iframe out), or made something else, has nothing to commit; drop its pending edit so a later blur does not fire change. */
	shown = page_pointer_shows(page, &element->node);
	kind = dom_control_kind(element);
	if (shown && kind == DOM_CONTROL_RANGE) {
		error = page_edit_commit(page, element);
	} else {
		wb_units_init(&before);
		dom_control_take_edit(element, &before);
		wb_units_release(&before);
	}
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the press is over. */
	return 0;
}

/*
 * What a finger does after its pointerdown on the element its pointer keeps as a slider (state->slider): one that is a
 * slider, which no other finger has, is the finger's until it is lifted, and takes the value under it, even on the
 * thumb; any other is not the finger's.
 */
int
page_range_touch_down(
	struct page *page,
	struct page_pointer_state *state,
	const struct page_pointer *pointer)
{
	struct dom_element *element;
	size_t index;
	int track;
	int ready;
	int error;

	/* The listeners may have let the finger go. */
	element = state->slider;
	if (element == NULL)
		return 0;

	/* An enabled slider, as the listeners left it. */
	ready = element->node.type == DOM_ELEMENT;
	if (ready)
		ready = form_range_ready(page, element);

	/* Or a media element whose controls' track is under the finger. */
	track = 0;
	if (!ready && element->node.type == DOM_ELEMENT) {
		track = page_media_track_hit(page, element, pointer->x, pointer->y);
		ready = track;
	}

	/* That no other finger has. */
	for (index = 1; index < PAGE_POINTERS_MAX; index++) {
		if (&page->pointers[index] != state && page->pointers[index].used && page->pointers[index].slider == element)
			ready = 0;
	}
	if (!ready) {
		state->slider = NULL;
		return 0;
	}

	/* The finger's from now on, which has gone nowhere yet. */
	state->slider_x = pointer->client_x;
	state->slider_y = pointer->client_y;
	state->slider_way = PAGE_SLIDE_NONE;

	/* A media seeks to the time under it. */
	if (track) {
		(void)page_media_track_finger(page, element, PAGE_TOUCH_DOWN, pointer);
		return 0;
	}

	/* The value under it. */
	error = form_range_point(page, element, pointer, 0);
	if (error != 0)
		return error;

	/* Succeeded: the finger has the slider. */
	return 0;
}

/*
 * The finger of a slider moved, after its pointermove: once it went far enough to tell its way, the value follows it
 * when it went along the slider, and stays, for as long as the finger is down, when it went across.  A slider that was
 * taken out or made something else is no longer the finger's; a disabled one, or one without a box, only does not move.
 */
int
page_range_touch_move(
	struct page *page,
	struct page_pointer_state *state,
	const struct page_pointer *pointer)
{
	struct dom_element *element;
	int connected;
	int track;
	int upright;
	int ready;
	int down;
	int far;
	int kind;
	int dx;
	int dy;
	int error;

	/* The finger's slider, while it is one. */
	element = state->slider;
	if (element == NULL)
		return 0;
	connected = dom_is_connected(&element->node);
	kind = dom_control_kind(element);
	track = 0;
	if (kind != DOM_CONTROL_RANGE)
		track = page_media_track_held(page, element);
	if (!connected ||
	    (kind != DOM_CONTROL_RANGE && !track)) {
		state->slider = NULL;
		(void)page_media_track_finger(page, element, PAGE_TOUCH_UP, pointer);
		return 0;
	}

	/* A slider that can be moved now; the track of a media's controls always can. */
	if (!track) {
		ready = form_range_ready(page, element);
		if (!ready)
			return 0;
	}

	/* Its way: the longer of the two on the screen (along the slider when they are as long: the finger is the page's still, or it is taken away next). */
	if (state->slider_way == PAGE_SLIDE_NONE) {
		dx = abs(pointer->client_x - state->slider_x);
		dy = abs(pointer->client_y - state->slider_y);
		far = dx * dx + dy * dy >= FORM_RANGE_SLOP * FORM_RANGE_SLOP;
		if (!far)
			return 0;
		upright = 0;
		if (!track)
			upright = form_range_upright(page, element, pointer->x, pointer->y);
		down = dy >= dx;
		state->slider_way = PAGE_SLIDE_ACROSS;
		if (upright == down || dx == dy)
			state->slider_way = PAGE_SLIDE_ALONG;
	}
	if (state->slider_way != PAGE_SLIDE_ALONG)
		return 0;

	/* The media follows the finger. */
	if (track) {
		(void)page_media_track_finger(page, element, PAGE_TOUCH_MOVE, pointer);
		return 0;
	}

	/* The value under it. */
	error = form_range_point(page, element, pointer, 0);
	if (error != 0)
		return error;

	/* Succeeded: the slider followed the finger. */
	return 0;
}

/* The finger of a slider is gone: change when the value is not the one from before it went down (not of a slider that is disabled now, taken out or something else). */
int
page_range_touch_up(
	struct page *page,
	struct page_pointer_state *state)
{
	struct dom_element *element;
	struct wb_units before;
	int shown;
	int disabled;
	int track;
	int kind;
	int error;

	/* The finger's slider, no longer its. */
	element = state->slider;
	state->slider = NULL;
	if (element == NULL)
		return 0;

	/* The track of a media's controls is let go. */
	track = page_media_track_finger(page, element, PAGE_TOUCH_UP, NULL);
	if (track)
		return 0;

	/* A slider the page no longer shows, or that is one no more or takes no input, has nothing to commit. */
	shown = page_pointer_shows(page, &element->node);
	disabled = dom_element_disabled(element);
	kind = dom_control_kind(element);
	if (!shown || disabled || kind != DOM_CONTROL_RANGE) {
		wb_units_init(&before);
		dom_control_take_edit(element, &before);
		wb_units_release(&before);
		return 0;
	}

	/* The listeners of change may take the element out, so it stays a root while they run. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;
	error = page_edit_commit(page, element);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the finger let go of the slider. */
	return 0;
}

/* Tells the pans a slider leaves to the browser (CSS_TOUCH_ALLOW_*) at a point of the page: the ones across it, as it lies on the screen. */
unsigned
page_range_pan(
	struct page *page,
	const struct dom_element *element,
	int x,
	int y)
{
	int upright;

	/* A slider up the screen leaves the sideways ones, another the ones up and down. */
	upright = form_range_upright(page, element, x, y);
	if (upright)
		return CSS_TOUCH_ALLOW_PAN_LEFT | CSS_TOUCH_ALLOW_PAN_RIGHT;
	return CSS_TOUCH_ALLOW_PAN_UP | CSS_TOUCH_ALLOW_PAN_DOWN;
}

/*
 * What a key does to the slider that has the focus: the arrows move it a step, Page Up and Page Down a tenth of its
 * range (at least a step), Home and End to its ends; a new value fires input and change.  Ctrl and Shift change
 * nothing; a key with Alt or Meta is left to the program.  *handled says whether the key was the slider's, even one
 * that could not move it further (the page does not scroll then either).
 */
int
page_range_key(
	struct page *page,
	const char *key,
	unsigned modifiers,
	int *handled)
{
	struct dom_element *element;
	int canceled;
	int disabled;
	int changed;
	int kind;
	int move;
	int error;

	/* A key held with Alt or Meta is a command. */
	*handled = 0;
	if ((modifiers & (BIND_MOD_ALT | BIND_MOD_META)) != 0U)
		return 0;

	/* Only an enabled slider with the focus takes keys (a read-only one too, as readonly does not apply to it). */
	element = page_focused_element(page);
	if (element == NULL)
		return 0;
	kind = dom_control_kind(element);
	if (kind != DOM_CONTROL_RANGE)
		return 0;
	disabled = dom_element_disabled(element);
	if (disabled)
		return 0;

	/* The keys that move it. */
	move = form_range_move_of(page, element, key);
	if (move == FORM_RANGE_NONE)
		return 0;
	*handled = 1;

	/* The listeners of input and change may take the element out, so it stays a root while they run. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* The new value and input. */
	changed = 0;
	error = form_range_step(page, element, move, &changed);

	/* Then change, which a key does not wait for, even when input reverted the value or changed the element. */
	if (error == 0 && changed)
		error = bind_fire_event(page_input_window(page, &element->node), &element->node, "change", BIND_EVENT_BUBBLES, &canceled);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the key was the slider's. */
	return 0;
}

/* Tells whether a row of a select (its option or optgroup) is shown: neither it nor its parent optgroup has display: none. */
int
page_option_shown(
	struct page *page,
	const struct dom_node *row)
{
	const struct dom_node *parent;

	/* Only element rows are checked; non-option/optgroup rows stay shown. */
	if (row == NULL || row->type != DOM_ELEMENT)
		return 0;
	if (!dom_element_is(row, DOM_NS_HTML, DOM_TAG_OPTION) &&
	    !dom_element_is(row, DOM_NS_HTML, DOM_TAG_OPTGROUP))
		return 1;

	/* The row itself is hidden when its computed display is none. */
	if (form_row_hidden(page, (const struct dom_element *)row))
		return 0;

	/* An option inside a hidden or display: none optgroup is not shown either. */
	if (dom_element_is(row, DOM_NS_HTML, DOM_TAG_OPTION)) {
		parent = row->parent;
		if (parent != NULL && dom_element_is(parent, DOM_NS_HTML, DOM_TAG_OPTGROUP) &&
		    form_row_hidden(page, (const struct dom_element *)parent))
			return 0;
	}

	/* Succeeded: the row is shown. */
	return 1;
}

/* Tells whether a row is an option a person can choose: listed, not disabled, and not in a disabled optgroup. */
int
page_option_choosable(
	struct page *page,
	const struct dom_node *row)
{
	if (row == NULL || !dom_element_is(row, DOM_NS_HTML, DOM_TAG_OPTION) || !page_option_shown(page, row))
		return 0;
	if (dom_element_disabled((const struct dom_element *)row))
		return 0;
	return 1;
}

/*
 * Finds the option a key moves to from an option of a select: the next or previous one a person can choose (from NULL:
 * the first for next, none for previous), or the first or the last one.  Returns NULL when there is none.
 */
struct dom_element *
page_select_step(
	struct page *page,
	struct dom_element *select,
	struct dom_element *from,
	int how)
{
	struct dom_node *row;
	struct dom_node *last;
	int nested;
	int passed;
	int here;

	/* Nothing is before nothing. */
	if (how == PAGE_SELECT_PREVIOUS && from == NULL)
		return NULL;

	/* The rows in order: the first one after from (next), the last one before it (previous), or the first or last of all. */
	last = NULL;
	passed = from == NULL;
	for (row = dom_select_row_next(&select->node, NULL, &nested); row != NULL; row = dom_select_row_next(&select->node, row, &nested)) {
		here = from != NULL && row == &from->node;
		if (how == PAGE_SELECT_PREVIOUS && here)
			return (struct dom_element *)last;
		if (page_option_choosable(page, row)) {
			if (how == PAGE_SELECT_FIRST || (how == PAGE_SELECT_NEXT && passed))
				return (struct dom_element *)row;
			last = row;
		}
		if (here)
			passed = 1;
	}
	if (how == PAGE_SELECT_LAST)
		return (struct dom_element *)last;
	return NULL;
}

/*
 * Finds the option a key moves to by a number of rows from an option of a select (Page Down and Page Up): every row
 * passed counts, an optgroup's label and an option left out as well; the first option a person can choose once that
 * many rows are passed is it, and at the end of the rows the last one seen.  direction is PAGE_SELECT_NEXT or
 * PAGE_SELECT_PREVIOUS; from NULL is before the first row (nothing for previous).  Returns NULL when there is none.
 */
struct dom_element *
page_select_skip(
	struct page *page,
	struct dom_element *select,
	struct dom_element *from,
	int direction,
	long rows)
{
	struct dom_node *row;
	struct dom_node *seen;
	struct dom_node *found;
	long index;
	long at;
	int nested;

	/* Where from is among the rows (-1 before the first). */
	at = -1;
	index = 0;
	for (row = dom_select_row_next(&select->node, NULL, &nested); row != NULL; row = dom_select_row_next(&select->node, row, &nested)) {
		if (from != NULL && row == &from->node)
			at = index;
		index++;
	}
	if (from != NULL && at < 0)
		return NULL;
	if (direction == PAGE_SELECT_PREVIOUS && from == NULL)
		return NULL;

	/* Next: the first one that is rows away or more, else the last one.  Previous: the nearest one that is rows away or more, else the farthest one. */
	seen = NULL;
	found = NULL;
	index = 0;
	for (row = dom_select_row_next(&select->node, NULL, &nested); row != NULL; row = dom_select_row_next(&select->node, row, &nested)) {
		if (direction == PAGE_SELECT_NEXT && index > at && page_option_choosable(page, row)) {
			seen = row;
			if (index - at >= rows)
				return (struct dom_element *)row;
		}
		if (direction == PAGE_SELECT_PREVIOUS && index < at && page_option_choosable(page, row)) {
			if (seen == NULL)
				seen = row;
			if (at - index >= rows)
				found = row;
		}
		index++;
	}
	if (direction == PAGE_SELECT_PREVIOUS && found != NULL)
		return (struct dom_element *)found;
	return (struct dom_element *)seen;
}

/*
 * Adds the character a key typed to the text being typed at a select (a pause
 * of a second starts it again), and reports what to look for: the first
 * length units of page->select_typed, and repeated when it is one character
 * typed over again (the options beginning with it then come in turn).
 * Returns 0 when the text is not one printable character.
 */
int
page_select_typed(
	struct page *page,
	const char *text,
	size_t *length,
	int *repeated)
{
	uint32_t code_point;
	size_t capacity;
	size_t index;

	*length = 0;
	*repeated = 0;

	/* One printable character is typed (a control character is not text). */
	if (text == NULL || text[0] == '\0')
		return 0;
	if (wb_utf8_decode((const unsigned char *)text, strlen(text), &code_point) == 0U || code_point < 0x20U || code_point == 0x7fU)
		return 0;

	/* A pause ends the text typed so far; the character joins it as UTF-16 units (what does not fit is dropped). */
	capacity = sizeof(page->select_typed) / sizeof(page->select_typed[0]);
	if (page->now - page->select_typed_at > 1000.0)
		page->select_typed_length = 0;
	if (code_point >= 0x10000U) {
		if (page->select_typed_length + 2U <= capacity) {
			page->select_typed[page->select_typed_length++] = (uint16_t)(0xd800U + ((code_point - 0x10000U) >> 10));
			page->select_typed[page->select_typed_length++] = (uint16_t)(0xdc00U + ((code_point - 0x10000U) & 0x3ffU));
		}
	} else if (page->select_typed_length < capacity) {
		page->select_typed[page->select_typed_length++] = (uint16_t)code_point;
	}
	page->select_typed_at = page->now;

	/* The same character typed over again is one character of text, searched from the next option. */
	*length = page->select_typed_length;
	*repeated = *length > 0U;
	for (index = 1; index < *length; index++) {
		if (page->select_typed[index] != page->select_typed[0])
			*repeated = 0;
	}
	if (*repeated)
		*length = 1;

	/* Succeeded: there is something to look for. */
	return *length != 0U;
}

/*
 * Tells whether the label of an option begins with the typed units: an ASCII
 * letter in either case, any other unit the same.
 */
int
page_select_label_begins(
	const struct dom_element *option,
	const uint16_t *typed,
	size_t length)
{
	struct wb_units label;
	size_t index;
	uint16_t a;
	uint16_t b;
	int same;

	wb_units_init(&label);
	if (dom_option_text(option, &label) != 0 || label.length < length) {
		wb_units_release(&label);
		return 0;
	}
	same = 1;
	for (index = 0; index < length && same; index++) {
		a = label.data[index];
		b = typed[index];
		if (a >= 'A' && a <= 'Z')
			a = (uint16_t)(a - 'A' + 'a');
		if (b >= 'A' && b <= 'Z')
			b = (uint16_t)(b - 'A' + 'a');
		same = a == b;
	}
	wb_units_release(&label);
	return same;
}

/*
 * Finds the option that typing a character at a select takes to: the text typed (the characters typed within a second
 * of one another) is the start of its label, searched from the option the selection is at, round to the ones before it.
 * When the same character was typed over again, it is searched from the option after that one, so that the options
 * beginning with it come in turn.  Returns NULL when the text is not one printable character, or no option a person
 * can choose matches.
 */
struct dom_element *
page_select_typeahead(
	struct page *page,
	struct dom_element *select,
	struct dom_element *from,
	const char *text)
{
	struct dom_node *row;
	size_t count;
	size_t start;
	size_t number;
	size_t length;
	unsigned pass;
	int nested;
	int repeated;
	int typed;

	/* The text typed so far with this character. */
	typed = page_select_typed(page, text, &length, &repeated);
	if (!typed)
		return NULL;

	/* How many options can be chosen, and how many of them come before from. */
	count = 0;
	start = 0;
	for (row = dom_select_row_next(&select->node, NULL, &nested); row != NULL; row = dom_select_row_next(&select->node, row, &nested)) {
		if (from != NULL && row == &from->node)
			start = count;
		if (page_option_choosable(page, row))
			count++;
	}
	if (count == 0U)
		return NULL;
	if (repeated && from != NULL && page_option_choosable(page, &from->node))
		start++;
	if (start >= count)
		start = 0;

	/* From start to the last option, then from the first up to start. */
	for (pass = 0; pass < 2U; pass++) {
		number = 0;
		for (row = dom_select_row_next(&select->node, NULL, &nested); row != NULL; row = dom_select_row_next(&select->node, row, &nested)) {
			if (!page_option_choosable(page, row))
				continue;
			if (((pass == 0U && number >= start) || (pass == 1U && number < start)) &&
			    page_select_label_begins((const struct dom_element *)row, page->select_typed, length))
				return (struct dom_element *)row;
			number++;
		}
	}
	return NULL;
}

/* Tells whether the text of a key begins with a character that shows (not a control). */
static int
form_typing(
	const char *text)
{
	uint32_t code_point;
	size_t used;

	if (text == NULL || text[0] == '\0')
		return 0;
	used = wb_utf8_decode((const unsigned char *)text, strlen(text), &code_point);
	if (used == 0U || code_point < 0x20U || code_point == 0x7fU)
		return 0;

	/* It shows. */
	return 1;
}

/*
 * The default action of a key at a closed select (a drop-down menu): the arrows, Page Up and Down, Home and End move
 * the selection, and a typed character takes it to the option whose label begins with the text typed; each change the
 * person makes fires input and change.  Enter, Space (when it is not typing) and Alt with Down or Up open the picker,
 * and do not reach the page's scrolling or activation either.  A list box takes the keys that move its selection
 * (form_list_box_key).  *handled says the key was the select's.
 */
int
page_select_key(
	struct page *page,
	const char *key,
	const char *text,
	unsigned modifiers,
	int *handled)
{
	struct dom_element *select;
	struct dom_element *chosen;
	struct dom_element *target;
	long rows;
	int how;
	int typing;
	int error;

	*handled = 0;
	select = page_focused_element(page);
	if (select == NULL || !dom_element_is(&select->node, DOM_NS_HTML, DOM_TAG_SELECT) || bind_element_disabled(select))
		return 0;

	/* A list box has keys of its own. */
	rows = dom_select_list_rows(select);
	if (rows != 0) {
		error = form_list_box_key(page, select, key, text, rows, modifiers, handled);
		return error;
	}

	/* Alt with Down or Up opens the menu; any other key with Ctrl, Alt or Meta is the program's. */
	if ((modifiers & BIND_MOD_ALT) != 0U && (modifiers & (BIND_MOD_CTRL | BIND_MOD_META)) == 0U &&
	    (strcmp(key, "ArrowDown") == 0 || strcmp(key, "ArrowUp") == 0)) {
		*handled = 1;
		return page_picker_open(page, select);
	}
	if ((modifiers & (BIND_MOD_CTRL | BIND_MOD_ALT | BIND_MOD_META)) != 0U)
		return 0;

	/* The key: where it moves the selection, nothing, or a character typed. */
	how = PAGE_SELECT_NEXT;
	rows = 1;
	typing = 0;
	if (strcmp(key, "ArrowDown") == 0 || strcmp(key, "ArrowRight") == 0 || strcmp(key, "PageDown") == 0) {
		how = PAGE_SELECT_NEXT;
		if (key[0] == 'P')
			rows = 3;
	} else if (strcmp(key, "ArrowUp") == 0 || strcmp(key, "ArrowLeft") == 0 || strcmp(key, "PageUp") == 0) {
		how = PAGE_SELECT_PREVIOUS;
		if (key[0] == 'P')
			rows = 3;
	} else if (strcmp(key, "Home") == 0) {
		how = PAGE_SELECT_FIRST;
	} else if (strcmp(key, "End") == 0) {
		how = PAGE_SELECT_LAST;
	} else if (strcmp(key, "Enter") == 0) {
		/* Enter opens the menu (it does not submit the form). */
		*handled = 1;
		return page_picker_open(page, select);
	} else if (strcmp(key, " ") == 0) {
		/* Space is a character of the text typed while one is being typed, and opens the menu otherwise (it must not scroll the page). */
		if (page->select_typed_length == 0U || page->now - page->select_typed_at > 1000.0) {
			*handled = 1;
			return page_picker_open(page, select);
		}
		typing = 1;
	} else {
		typing = form_typing(text);
		if (!typing)
			return 0;
	}

	/* A key with a name moves the selection without Shift (a typed character may have it); with Shift it is consumed so it does not scroll the page. */
	if (!typing && (modifiers & BIND_MOD_SHIFT) != 0U) {
		*handled = 1;
		return 0;
	}
	*handled = 1;

	/* Where the selection goes from the option it is at. */
	chosen = dom_select_chosen(select);
	if (typing)
		target = page_select_typeahead(page, select, chosen, text);
	else if (rows > 1)
		target = page_select_skip(page, select, chosen, how, rows);
	else
		target = page_select_step(page, select, chosen, how);
	if (target == NULL || target == chosen)
		return 0;

	/* The person chose it: input and change. */
	dom_select_remember(select);
	(void)dom_select_choose(select, target, NULL, DOM_SELECT_ONLY);
	if (!dom_select_changed_since(select))
		return 0;
	return page_select_changed(page, select);
}

/* Tells whether a select row element has computed display: none (falling back to hidden when style is unavailable). */
static int
form_row_hidden(
	struct page *page,
	const struct dom_element *element)
{
	struct css_style *style;
	int hidden;
	int error;

	/* Uses the element's cascaded style when the page is available. */
	if (page != NULL) {
		style = malloc(sizeof(*style));
		if (style != NULL) {
			error = page_cascaded_style(page, (struct dom_element *)element, style);
			hidden = error == 0 && style->display == CSS_DISPLAY_NONE;
			free(style);
			if (error == 0)
				return hidden;
		}
	}

	/* Falls back to the HTML hidden attribute when no style is available. */
	if (dom_attribute_ascii(element, "hidden") != NULL)
		return 1;
	return 0;
}

/*
 * The default action of a key at a list box (a select shown as rows): the arrows move the selection by an option, Page
 * Up and Down by the rows shown less one, Home and End take it to the first and last; in a multiple one, Shift selects
 * from the anchor to there.  A typed character takes the selection to the option whose label begins with the text
 * typed.  An arrow past an end, and a key with Ctrl, Alt or Meta, is left to the page.  A selection that changed fires
 * input and change.
 */
static int
form_list_box_key(
	struct page *page,
	struct dom_element *select,
	const char *key,
	const char *text,
	long rows,
	unsigned modifiers,
	int *handled)
{
	struct dom_element *current;
	struct dom_element *anchor;
	struct dom_element *target;
	struct dom_node *owner;
	int multiple;
	int changed;
	int typing;
	int going;
	int held;
	int how;

	/* A key with Ctrl, Alt or Meta is the program's. */
	if ((modifiers & (BIND_MOD_CTRL | BIND_MOD_ALT | BIND_MOD_META)) != 0U)
		return 0;

	/* The keys move from the first selected option; in a multiple one from where the last move ended, while it is selected. */
	multiple = dom_attribute_ascii(select, "multiple") != NULL;
	current = dom_select_chosen(select);
	owner = NULL;
	if (multiple && page->list_end != NULL && page->list_end->option_selected)
		owner = dom_option_select(&page->list_end->node);
	if (owner == &select->node)
		current = page->list_end;

	/* Where the key goes; from no option, the up keys start at an end of the list, and a page past an end stays there. */
	target = NULL;
	if (strcmp(key, "ArrowDown") == 0) {
		target = page_select_step(page, select, current, PAGE_SELECT_NEXT);
	} else if (strcmp(key, "ArrowUp") == 0) {
		how = current == NULL ? PAGE_SELECT_LAST : PAGE_SELECT_PREVIOUS;
		target = page_select_step(page, select, current, how);
	} else if (strcmp(key, "Home") == 0) {
		target = page_select_step(page, select, current, PAGE_SELECT_FIRST);
	} else if (strcmp(key, "End") == 0) {
		target = page_select_step(page, select, current, PAGE_SELECT_LAST);
	} else if (strcmp(key, "PageDown") == 0) {
		target = page_select_skip(page, select, current, PAGE_SELECT_NEXT, rows - 1);
		if (target == NULL)
			target = current;
	} else if (strcmp(key, "PageUp") == 0) {
		if (current == NULL)
			target = page_select_step(page, select, NULL, PAGE_SELECT_FIRST);
		else
			target = page_select_skip(page, select, current, PAGE_SELECT_PREVIOUS, rows - 1);
		if (target == NULL)
			target = current;
	} else {
		/* A character is typed; Space is one of the text while some is being typed, and does nothing otherwise. */
		typing = form_typing(text);
		if (typing) {
			*handled = 1;
			going = page->select_typed_length != 0U && page->now - page->select_typed_at <= 1000.0;
			if (strcmp(key, " ") != 0 || going)
				target = page_select_typeahead(page, select, current, text);
			if (target == NULL || target == current)
				return 0;
		}
	}

	/* A key that goes nowhere, and any other key, is not the list box's. */
	if (target == NULL)
		return 0;
	*handled = 1;

	/* Shift in a multiple one selects the range from the anchor, which stays; any other move selects the target alone. */
	how = DOM_SELECT_ONLY;
	anchor = target;
	if (multiple && (modifiers & BIND_MOD_SHIFT) != 0U) {
		how = DOM_SELECT_RANGE;
		owner = NULL;
		if (page->list_anchor != NULL && page->list_anchor->option_selected)
			owner = dom_option_select(&page->list_anchor->node);
		if (owner == &select->node)
			anchor = page->list_anchor;
		else if (current != NULL)
			anchor = current;
	}

	/*
	 * The person chose it: the list shows the row, and the change is told.  While the button holds the list box, what
	 * the press remembered stays unless this key moves the selection, so that the release still tells the press's change.
	 */
	held = page->list_pressed == select;
	if (!held)
		dom_select_remember(select);
	changed = dom_select_choose(select, target, anchor, how);
	page->list_anchor = anchor;
	page->list_end = target;
	(void)page_layout_current(page);
	form_list_reveal(page, select, target);
	if (!changed)
		return 0;

	/* This change is told now: the release tells only what a drag changes after it (the listeners' changes among them). */
	dom_select_remember(select);

	/* Reports how telling the change ended. */
	return page_select_changed(page, select);
}

/*
 * Finds the move a key asks of a slider.  An arrow follows the way its thumb goes: across, the right arrow moves to
 * the higher values unless the line runs from the right (or the slider is sideways-lr); up and down, the arrow toward
 * the end the value grows toward in a vertical writing mode, and up in a horizontal one.
 */
static int
form_range_move_of(
	struct page *page,
	const struct dom_element *element,
	const char *key)
{
	struct layout_tree *tree;
	const struct layout_box *box;
	const struct css_style *style;
	layout_unit left;
	layout_unit top;
	int left_raises;
	int up_raises;
	int differs;
	int shown;

	/* The keys that do not depend on how the slider lies. */
	differs = strcmp(key, "PageUp");
	if (!differs)
		return FORM_RANGE_PAGE_UP;
	differs = strcmp(key, "PageDown");
	if (!differs)
		return FORM_RANGE_PAGE_DOWN;
	differs = strcmp(key, "Home");
	if (!differs)
		return FORM_RANGE_LOWEST;
	differs = strcmp(key, "End");
	if (!differs)
		return FORM_RANGE_HIGHEST;

	/* How the slider lies, from its box as the listeners of keydown left it (one without a box lies across, left to right). */
	style = NULL;
	(void)page_layout_current(page);
	shown = page_frame_tree(page, element->node.document, &tree, &left, &top);
	if (shown) {
		box = layout_box_of(tree, &element->node);
		if (box != NULL)
			style = box->style;
	}
	left_raises = 0;
	up_raises = 1;
	if (style != NULL && style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
		left_raises = layout_range_reversed(style);
	} else if (style != NULL) {
		up_raises = layout_range_reversed(style);
		if (style->writing_sideways == 1)
			left_raises = 1;
	}

	/* The arrows. */
	differs = strcmp(key, "ArrowLeft");
	if (!differs)
		return left_raises ? FORM_RANGE_STEP_UP : FORM_RANGE_STEP_DOWN;
	differs = strcmp(key, "ArrowRight");
	if (!differs)
		return left_raises ? FORM_RANGE_STEP_DOWN : FORM_RANGE_STEP_UP;
	differs = strcmp(key, "ArrowUp");
	if (!differs)
		return up_raises ? FORM_RANGE_STEP_UP : FORM_RANGE_STEP_DOWN;
	differs = strcmp(key, "ArrowDown");
	if (!differs)
		return up_raises ? FORM_RANGE_STEP_DOWN : FORM_RANGE_STEP_UP;

	/* Any other key is not the slider's. */
	return FORM_RANGE_NONE;
}

/*
 * Moves a slider's value as a key asks; *changed says whether it moved.  A step of a slider with step=any is a
 * hundredth of its range.  The halves of the range are divided first, as two ends far apart have no finite distance.
 */
static int
form_range_step(
	struct page *page,
	struct dom_element *element,
	int move,
	int *changed)
{
	struct dom_range range;
	struct wb_units units;
	double value;
	double step;
	double leap;
	int error;

	/* The range and the value it holds. */
	*changed = 0;
	error = dom_input_range(element, &range);
	if (error != 0)
		return error;
	wb_units_init(&units);
	error = form_range_value(element, &units, &value);
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* A step, and the leap of Page Up and Page Down. */
	step = range.step;
	if (step <= 0.0)
		step = range.maximum / 100.0 - range.minimum / 100.0;
	leap = range.maximum / 10.0 - range.minimum / 10.0;
	if (leap < step)
		leap = step;

	/* Where the key takes the value. */
	switch (move) {
	case FORM_RANGE_STEP_DOWN:
		value -= step;
		break;
	case FORM_RANGE_STEP_UP:
		value += step;
		break;
	case FORM_RANGE_PAGE_DOWN:
		value -= leap;
		break;
	case FORM_RANGE_PAGE_UP:
		value += leap;
		break;
	case FORM_RANGE_LOWEST:
		value = range.minimum;
		break;
	case FORM_RANGE_HIGHEST:
		value = range.maximum;
		break;
	default:
		return 0;
	}

	/* Within the ends (a sum past the largest number too). */
	if (value < range.minimum)
		value = range.minimum;
	if (value > range.maximum)
		value = range.maximum;

	/* The value, rounded to a step, and input; the key fires change itself. */
	error = form_range_set(page, element, value, 0, changed);
	if (error != 0)
		return error;

	/* Succeeded: the key is carried out. */
	return 0;
}

/* Tells whether an element is a slider that can be moved: in its document, enabled, and with a box in the page as it is now. */
static int
form_range_ready(
	struct page *page,
	const struct dom_element *element)
{
	struct layout_tree *tree;
	const struct layout_box *box;
	layout_unit left;
	layout_unit top;
	int connected;
	int disabled;
	int placed;
	int kind;

	/* A slider in its document. */
	connected = dom_is_connected(&element->node);
	if (!connected)
		return 0;
	kind = dom_control_kind(element);
	if (kind != DOM_CONTROL_RANGE)
		return 0;

	/* That takes input. */
	disabled = dom_element_disabled(element);
	if (disabled)
		return 0;

	/* With a box in the page as it is now. */
	(void)page_layout_current(page);
	placed = page_frame_tree(page, element->node.document, &tree, &left, &top);
	if (!placed)
		return 0;
	box = layout_box_of(tree, &element->node);
	if (box == NULL)
		return 0;

	/* Succeeded: it can be moved. */
	return 1;
}

/*
 * Tells whether a slider lies up and down the screen, at a point of the page: its writing mode says how it lies in its
 * own box, and a point beside that one and a point below it, with the transforms undone, which way the screen's axes go
 * there.  A slider without a box lies across.
 */
static int
form_range_upright(
	struct page *page,
	const struct dom_element *element,
	int x,
	int y)
{
	struct layout_tree *tree;
	const struct layout_box *box;
	layout_unit left;
	layout_unit top;
	layout_unit at_x[3];
	layout_unit at_y[3];
	double beside;
	double below;
	int placed;
	int index;

	/* The slider's box. */
	placed = page_frame_tree_at(page, element->node.document, (layout_unit)x * LAYOUT_UNIT, (layout_unit)y * LAYOUT_UNIT, &tree, &left, &top);
	if (!placed)
		return 0;
	box = layout_box_of(tree, &element->node);
	if (box == NULL || box->style == NULL)
		return 0;

	/* The point, one beside it and one below it, in the slider's own place (a box mapped to nothing has none). */
	for (index = 0; index < 3; index++) {
		at_x[index] = (layout_unit)x * LAYOUT_UNIT - left;
		at_y[index] = (layout_unit)y * LAYOUT_UNIT - top;
		if (index == 1)
			at_x[index] += FORM_RANGE_PROBE * LAYOUT_UNIT;
		if (index == 2)
			at_y[index] += FORM_RANGE_PROBE * LAYOUT_UNIT;
		placed = layout_point_into(box, &at_x[index], &at_y[index]);
		if (!placed)
			return 0;
	}

	/* How far each takes the value along the slider. */
	if (box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
		beside = fabs((double)at_x[1] - (double)at_x[0]);
		below = fabs((double)at_x[2] - (double)at_x[0]);
	} else {
		beside = fabs((double)at_y[1] - (double)at_y[0]);
		below = fabs((double)at_y[2] - (double)at_y[0]);
	}

	/* The one that takes it further is the way it lies. */
	return below > beside;
}

/*
 * Gives a slider the value under a point: the thumb's middle moves along the content box, half a thumb inside each of
 * its ends.  A press on the thumb keeps the value, as does a slider no longer than its thumb.
 */
static int
form_range_point(
	struct page *page,
	struct dom_element *element,
	const struct page_pointer *pointer,
	int pressed)
{
	struct layout_tree *tree;
	const struct layout_box *box;
	struct layout_range range_box;
	struct dom_range range;
	layout_unit left;
	layout_unit top;
	layout_unit content_x;
	layout_unit content_y;
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	double along;
	double shown;
	double ratio;
	int changed;
	int placed;
	int error;

	/* The slider's box, laid out as the listeners left the page. */
	(void)page_layout_current(page);
	x = (layout_unit)pointer->x * LAYOUT_UNIT;
	y = (layout_unit)pointer->y * LAYOUT_UNIT;
	placed = page_frame_tree_at(page, element->node.document, x, y, &tree, &left, &top);
	if (!placed)
		return 0;
	box = layout_box_of(tree, &element->node);
	if (box == NULL || box->control != DOM_CONTROL_RANGE || box->style == NULL)
		return 0;
	placed = page_box_content_origin(tree, box, &element->node, &content_x, &content_y);
	if (!placed)
		return 0;

	/* The point from the content box's corner, any transform of the boxes undone (none is under a box scaled to nothing). */
	x = (layout_unit)pointer->x * LAYOUT_UNIT - left;
	y = (layout_unit)pointer->y * LAYOUT_UNIT - top;
	placed = layout_point_into(box, &x, &y);
	if (!placed)
		return 0;
	x -= content_x;
	y -= content_y;

	/* The track and the thumb, as they are painted for the value the slider shows. */
	error = dom_input_range_ratio(element, &shown);
	if (error != 0)
		return error;
	layout_range_place(box, shown, &range_box);

	/* A thumb that is not there, or has no way to go, keeps the value. */
	if (!range_box.has_thumb || range_box.travel <= 0)
		return 0;

	/* The thumb's border box. */
	width = range_box.thumb.border[CSS_LEFT] + range_box.thumb.padding[CSS_LEFT] + range_box.thumb.width +
	    range_box.thumb.padding[CSS_RIGHT] + range_box.thumb.border[CSS_RIGHT];
	height = range_box.thumb.border[CSS_TOP] + range_box.thumb.padding[CSS_TOP] + range_box.thumb.height +
	    range_box.thumb.padding[CSS_BOTTOM] + range_box.thumb.border[CSS_BOTTOM];

	/* A press on the thumb keeps the value, and so does one on the pixel its start falls in. */
	if (pressed &&
	    x + LAYOUT_UNIT > range_box.thumb.x &&
	    x <= range_box.thumb.x + width &&
	    y + LAYOUT_UNIT > range_box.thumb.y &&
	    y <= range_box.thumb.y + height)
		return 0;

	/* The point the thumb's middle goes to, along the slider. */
	if (range_box.vertical) {
		along = (double)y - (double)range_box.from - (double)height / 2.0;
	} else {
		along = (double)x - (double)range_box.from - (double)width / 2.0;
	}

	/* How far along the point is, from the end the value grows from. */
	ratio = along / (double)range_box.travel;
	if (ratio < 0.0)
		ratio = 0.0;
	if (ratio > 1.0)
		ratio = 1.0;
	if (range_box.reversed)
		ratio = 1.0 - ratio;

	/* A tick close by holds the thumb. */
	error = form_range_snap(element, box, &range_box, along, &ratio);
	if (error != 0)
		return error;

	/* The value there (the ends weighed apart, as two ends far apart have no finite distance), rounded to a step, and input. */
	error = dom_input_range(element, &range);
	if (error != 0)
		return error;
	error = form_range_set(page, element, range.minimum * (1.0 - ratio) + range.maximum * ratio, 1, &changed);
	if (error != 0)
		return error;

	/* Succeeded: the slider has the value under the point. */
	return 0;
}

/*
 * Takes a slider's ratio to the nearest tick of its datalist within 5 CSS
 * pixels of where the thumb's middle goes (along, in layout units from the
 * start of its way); ratio is left alone with none that near.
 */
static int
form_range_snap(
	struct dom_element *element,
	const struct layout_box *box,
	const struct layout_range *range_box,
	double along,
	double *ratio)
{
	double ratios[FORM_RANGE_TICKS];
	double nearest;
	double distance;
	double place;
	size_t count;
	size_t index;
	int error;

	error = dom_range_ticks(element, ratios, FORM_RANGE_TICKS, &count);
	if (error != 0 || count == 0U)
		return error;
	nearest = (double)layout_from_px((float)FORM_RANGE_SNAP * box->style->zoom_eff);
	for (index = 0; index < count; index++) {
		place = (range_box->reversed ? 1.0 - ratios[index] : ratios[index]) * (double)range_box->travel;
		distance = fabs(place - along);
		if (distance <= nearest) {
			nearest = distance;
			*ratio = ratios[index];
		}
	}
	return 0;
}

/* Reads a slider's value as scripts read it, as text into units (which the caller releases) and as a number. */
static int
form_range_value(
	struct dom_element *element,
	struct wb_units *units,
	double *value)
{
	int error;

	/* The value, sanitized: always a number within the ends. */
	error = dom_control_value(element, units);
	if (error != 0)
		return error;
	error = dom_input_sanitize(element, units);
	if (error != 0)
		return error;
	error = dom_input_number(DOM_INPUT_RANGE, units->data, units->length, value);
	if (error != 0)
		return error;

	/* Succeeded: the value is read. */
	return 0;
}

/*
 * Gives a slider a number (rounded to a step, as a script's value is) and, when that is another value, paints it
 * again and fires input; *changed says whether it was.  pending keeps the value from before for the commit that
 * fires change later (a drag's); without it the caller fires change itself, and a focus that leaves during input
 * (a listener that takes the slider out) commits nothing.  The caller keeps the element a root: input runs listeners.
 */
static int
form_range_set(
	struct page *page,
	struct dom_element *element,
	double value,
	int pending,
	int *changed)
{
	struct wb_buffer text;
	struct wb_units next;
	struct wb_units current;
	struct wb_units before;
	double held;
	size_t index;
	uint16_t unit;
	int differs;
	int same;
	int canceled;
	int error;

	/* The number's text. */
	*changed = 0;
	same = 0;
	wb_buffer_init(&text);
	wb_units_init(&next);
	wb_units_init(&current);
	error = vm_number_to_text(value, 10, &text);
	for (index = 0; error == 0 && index < text.length; index++) {
		unit = text.data[index];
		error = wb_units_append(&next, &unit, 1);
	}

	/* The value it would be, and the one it holds. */
	if (error == 0)
		error = dom_input_sanitize(element, &next);
	if (error == 0)
		error = form_range_value(element, &current, &held);

	/* The same text is the same value. */
	if (error == 0 && next.length == current.length) {
		differs = 0;
		if (next.length != 0)
			differs = memcmp(next.data, current.data, next.length * sizeof(uint16_t));
		if (differs == 0)
			same = 1;
	}

	/* Only another value is given. */
	if (error == 0 && !same)
		error = dom_control_set_value(element, next.data, next.length);
	wb_buffer_release(&text);
	wb_units_release(&next);
	wb_units_release(&current);
	if (error != 0)
		return error;
	if (same)
		return 0;

	/* An edit nobody commits later ends before the listeners of input run. */
	if (!pending) {
		wb_units_init(&before);
		(void)dom_control_take_edit(element, &before);
		wb_units_release(&before);
	}

	/* The slider is painted again, and input bubbles and is composed. */
	*changed = 1;
	page->focus_generation++;
	error = bind_fire_event(page_input_window(page, &element->node), &element->node, "input", BIND_EVENT_BUBBLES | BIND_EVENT_COMPOSED, &canceled);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the new value. */
	return 0;
}
