/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Form controls (ws074-p032): which kind of control an element is, and the
 * state the user changes -- a text control's value and caret, a checkbox's
 * checkedness -- kept beside the element until the element dies.
 *
 * A control follows its content attributes (value, checked, a textarea's
 * text) until the user or the page changes it; from then on its own state
 * is what it shows and what a form submits, as the HTML Standard's dirty
 * value flag and dirty checkedness flag say.
 */

#include "dom/dom.h"
#include "net/net.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * One type attribute value and the kind of input it makes.  The types this
 * pass does not draw on their own (email, search, url, number and the
 * rest) are text fields, as a browser shows them without their widgets.
 */
struct control_type {
	const char *name;
	int kind;
};

/*
 * What a file input says in one language: its button for one file and for
 * several, what stands while nothing is chosen, and what follows the number of
 * several chosen files.  The texts are UTF-8.
 */
struct control_file_words {
	const char *button;
	const char *button_several;
	const char *none;
	const char *several;
};

/* The words in English, which any other language takes, then in Japanese.  Constant for the life of the program. */
static const struct control_file_words control_file_languages[] = {
    {"Choose File", "Choose Files", "No file chosen", " files"},
    {"\xe3\x83\x95\xe3\x82\xa1\xe3\x82\xa4\xe3\x83\xab\xe3\x82\x92\xe9\x81\xb8\xe6\x8a\x9e",
    "\xe3\x83\x95\xe3\x82\xa1\xe3\x82\xa4\xe3\x83\xab\xe3\x82\x92\xe9\x81\xb8\xe6\x8a\x9e",
    "\xe9\x81\xb8\xe6\x8a\x9e\xe3\x81\x95\xe3\x82\x8c\xe3\x81\xa6\xe3\x81\x84\xe3\x81\xbe\xe3\x81\x9b\xe3\x82\x93",
    " \xe5\x80\x8b\xe3\x81\xae\xe3\x83\x95\xe3\x82\xa1\xe3\x82\xa4\xe3\x83\xab"}};

/*
 * The input types by their names in lower case.  The table is constant for
 * the life of the program and ends with a NULL name.
 */
static const struct control_type control_types[] = {
    {"text", DOM_CONTROL_TEXT},
    {"search", DOM_CONTROL_TEXT},
    {"email", DOM_CONTROL_TEXT},
    {"url", DOM_CONTROL_TEXT},
    {"tel", DOM_CONTROL_TEXT},
    {"number", DOM_CONTROL_TEXT},
    {"password", DOM_CONTROL_PASSWORD},
    {"button", DOM_CONTROL_BUTTON},
    {"submit", DOM_CONTROL_SUBMIT},
    {"image", DOM_CONTROL_SUBMIT},
    {"reset", DOM_CONTROL_RESET},
    {"checkbox", DOM_CONTROL_CHECKBOX},
    {"radio", DOM_CONTROL_RADIO},
    {"hidden", DOM_CONTROL_HIDDEN},
    {"range", DOM_CONTROL_RANGE},
    {NULL, DOM_CONTROL_NONE}};

static int control_equal_folded(const struct vm_string *string, const char *ascii);
static int control_range_constraint_name(const struct vm_string *name);
static int control_text_of(const struct dom_node *node, struct wb_units *out);
static int control_collapse(const struct wb_units *text, struct wb_units *out);
static void control_normalize_newlines(struct wb_units *units);
static void control_files_clear(struct dom_control *control);
static int control_value_mode(int type);
static int control_units_are(const struct wb_units *units, const struct vm_string *text);
static void control_value_forget(struct dom_element *element);
static int control_type_to_attribute(struct dom_element *element);
static int control_type_resanitize(struct dom_element *element, int old_type, int type);

/* Where an input type keeps its value (control_value_mode). */
#define CONTROL_VALUE_OWN		0
#define CONTROL_VALUE_ATTRIBUTE		1
#define CONTROL_VALUE_FILE		2
static const struct control_file_words *control_words(void);
static int control_utf8(const char *text, struct wb_units *out);
static int control_selected_by(struct dom_element *element);
static int control_validity(struct dom_element *element);

/*
 * Classifies an element's current native form-control kind.
 *
 * Missing or unknown input types are text fields; buttons submit by default.
 * Textarea and select retain their own kinds; other elements have no control.
 */
int
dom_control_kind(
	const struct dom_element *element)
{
	struct vm_string *type;
	size_t index;
	int same;
	const struct vm_string *command;
	const struct vm_string *command_for;

	/* Only HTML elements are form controls. */
	if (element->ns != DOM_NS_HTML)
		return DOM_CONTROL_NONE;

	/* A textarea and a select are always one. */
	if (element->tag == DOM_TAG_TEXTAREA)
		return DOM_CONTROL_TEXTAREA;

	/* A select owns its option state independently of any type attribute. */
	if (element->tag == DOM_TAG_SELECT)
		return DOM_CONTROL_SELECT;

	/* A <button> submits unless its type makes it a plain or a reset button. */
	type = dom_attribute_ascii(element, "type");
	if (element->tag == DOM_TAG_BUTTON) {
		/* Only an actual type attribute can override the button's submit default. */
		if (type != NULL) {
			/* The plain button type suppresses submission behavior. */
			same = control_equal_folded(type, "button");
			if (same)
				return DOM_CONTROL_BUTTON;

			/* The reset type selects the established form-reset behavior. */
			same = control_equal_folded(type, "reset");
			if (same)
				return DOM_CONTROL_RESET;
		}

		/* With no submit type of its own, a button that names a command or a command's element does not submit. */
		same = 0;
		if (type != NULL)
			same = control_equal_folded(type, "submit");
		command = dom_attribute_ascii(element, "command");
		command_for = dom_attribute_ascii(element, "commandfor");
		if (!same && (command != NULL || command_for != NULL))
			return DOM_CONTROL_BUTTON;

		/* The default type. */
		return DOM_CONTROL_SUBMIT;
	}

	/* Anything else but an <input> is not a control. */
	if (element->tag != DOM_TAG_INPUT)
		return DOM_CONTROL_NONE;

	/* No type is a text field. */
	if (type == NULL)
		return DOM_CONTROL_TEXT;

	/* The type's kind, by its name in any case. */
	for (index = 0; control_types[index].name != NULL; index++) {
		/* Content input types match their ordinary ASCII names without case sensitivity. */
		same = control_equal_folded(type, control_types[index].name);
		if (same)
			return control_types[index].kind;
	}

	/* Succeeded: an unknown content type uses the ordinary text-field default. */
	return DOM_CONTROL_TEXT;
}

/*
 * Resolves an element's control state or creates its first clean state.
 *
 * Clean state follows content attributes; allocation failure returns NULL.
 */
struct dom_control *
dom_control_of(
	struct dom_element *element)
{
	struct dom_control *control;

	/* The state already made. */
	if (element->control != NULL)
		return element->control;

	/* A new, clean state. */
	control = calloc(1, sizeof(*control));
	if (control == NULL)
		return NULL;

	/* Clean native text state starts without an independently owned value buffer. */
	wb_units_init(&control->value);
	wb_units_init(&control->unedited);
	wb_units_init(&control->compose_replaced);
	wb_units_init(&control->composed);
	wb_units_init(&control->file_name);

	/* The element owns it from now on. */
	element->control = control;

	/* Succeeded: the element retains this clean control until normal finalization. */
	return control;
}

/*
 * Writes a control's current native value into cleared output storage.
 *
 * Dirty state overrides textarea text or the input value attribute;
 * an absent clean value remains empty.
 */
int
dom_control_value(
	struct dom_element *element,
	struct wb_units *out)
{
	struct vm_string *attribute;
	size_t index;
	uint16_t unit;
	int error;

	/* A dirty value is the control's own. */
	wb_units_clear(out);

	/* Dirty state or initialized state remains independent of later default text and attribute changes. */
	if (element->control != NULL && (element->control->dirty || element->control->value_initialized)) {
		error = wb_units_append(out, element->control->value.data, element->control->value.length);
		if (error != 0)
			return error;

		/* A textarea's API value normalizes CRLF and standalone CR to LF. */
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_TEXTAREA)
			control_normalize_newlines(out);

		/* Succeeded: the caller receives the control's owned value. */
		return 0;
	}

	/* A textarea's default value is its text, normalized for the API value. */
	if (element->tag == DOM_TAG_TEXTAREA) {
		error = control_text_of(&element->node, out);
		if (error != 0)
			return error;
		if (element->ns == DOM_NS_HTML)
			control_normalize_newlines(out);

		/* Succeeded: the caller receives the textarea's normalized default text. */
		return 0;
	}

	/* An input's default value is its value attribute. */
	attribute = dom_attribute_ascii(element, "value");

	/* The attribute's units. */
	for (index = 0; attribute != NULL && index < attribute->length; index++) {
		/* Copies each actual attribute unit without changing its owning atom. */
		unit = vm_string_at(attribute, index);
		error = wb_units_append(out, &unit, 1);
		if (error != 0)
			return error;
	}

	/* An input shows it as its type's sanitization makes it (a value of the control's own was when it was set, or is what the user is typing). */
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_INPUT)
		return dom_input_sanitize(element, out);

	/* Succeeded: the attribute's value is written. */
	return 0;
}

/*
 * Computes a textarea's API value length in UTF-16 code units without copying
 * its text storage.
 *
 * Dirty textareas keep LF-normalized owned storage, so their length is read
 * directly; clean textareas count direct Text children while collapsing CRLF
 * pairs across node boundaries.
 */
size_t
dom_textarea_text_length(
	const struct dom_element *element)
{
	const struct dom_character_data *text;
	const struct dom_node *child;
	size_t length;
	size_t index;
	uint16_t unit;
	int prev_cr;

	/* Dirty storage is already LF-normalized for HTML textareas. */
	if (element->control != NULL && element->control->dirty)
		return element->control->value.length;

	/* Counts direct Text children without allocating, collapsing CRLF pairs. */
	length = 0;
	prev_cr = 0;
	for (child = element->node.first_child; child != NULL; child = child->next) {
		if (child->type != DOM_TEXT)
			continue;
		text = (const struct dom_character_data *)child;
		for (index = 0; index < text->data.length; index++) {
			unit = text->data.data[index];
			if (prev_cr && unit == '\n') {
				prev_cr = 0;
				continue;
			}
			prev_cr = 0;
			if (unit == '\r')
				prev_cr = 1;
			length++;
		}
	}

	/* Reports the normalized UTF-16 code unit count. */
	return length;
}

/*
 * Tells what the selectors that read a control's value see of it: whether
 * its placeholder shows in place of an empty value (:placeholder-shown),
 * and how the value stands to its range (:in-range, :out-of-range).
 */
static int
control_selected_by(
	struct dom_element *element)
{
	const struct dom_control *control;
	int empty;

	/* The placeholder shows while the value is empty (a clean value is its default, which counts as another answer until it is replaced). */
	control = element->control;
	empty = 0;
	if (dom_attribute_ascii(element, "placeholder") != NULL)
		empty = control->dirty ? control->value.length == 0 : 2;
	return empty * 4 + dom_control_range(element);
}

/*
 * Tells how a control stands to the :valid, :invalid, :user-valid and
 * :user-invalid of its document's sheets (0 when no sheet asks), or less
 * than 0 when that is not known.
 */
static int
control_validity(
	struct dom_element *element)
{
	const struct dom_document *document;

	/* Only the style engine knows whether a sheet asks. */
	document = element->node.document;
	if (document->control_validity == NULL)
		return -1;
	return document->control_validity(document->control_validity_context, element);
}

/*
 * Replaces a control's native value with what the user made it, and sets
 * its dirty state and caret.
 *
 * The content value attribute no longer overrides the completed replacement.
 */
int
dom_control_set_value(
	struct dom_element *element,
	const uint16_t *units,
	size_t length)
{
	struct dom_control *control;
	int selected;
	int validity;
	int now;
	int error;

	/* The state that holds the value. */
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;

	/* The user's first edit since change was told of keeps the value it began from. */
	if (!control->edited) {
		error = dom_control_value(element, &control->unedited);
		if (error != 0)
			return error;
		control->edited = 1;
	}

	/* The new value replaces the old. */
	selected = control_selected_by(element);
	validity = control_validity(element);
	wb_units_clear(&control->value);
	error = wb_units_append(&control->value, units, length);
	if (error != 0)
		return error;

	/* Keeps dirty textarea storage LF-normalized so its length matches the API value. */
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_TEXTAREA)
		control_normalize_newlines(&control->value);

	/*
	 * dirty tells the submission and the painting that the value is the
	 * control's own now, whatever the value attribute says.
	 */
	control->dirty = 1;
	control->value_initialized = 0;
	control->user_edited = 1;
	dom_control_collapse(control, control->value.length);

	/* What an input method composed is not where it was in a new value; the input method puts its range back itself. */
	control->compose_length = 0;

	/*
	 * The styles are computed again only when a selector that reads the
	 * value can answer otherwise now: most keys change none, and the caller
	 * paints the new text without a layout.  A control with dir may change
	 * its auto directionality, and a validity that is not known may be
	 * another one.
	 */
	now = control_validity(element);
	if (control_selected_by(element) != selected || dom_attribute_ascii(element, "dir") != NULL)
		dom_note_change(&element->node, DOM_CHANGE_STATE, NULL, NULL);
	else if (now != validity || now < 0)
		dom_note_change(&element->node, DOM_CHANGE_VALIDITY, NULL, NULL);

	/* Succeeded: the control has its new value. */
	return 0;
}

/*
 * Keeps whether setCustomValidity left a control with a message, and has
 * the styles that read its validity computed again when that changed.
 * Returns 0 or ENOMEM.
 */
int
dom_control_set_custom_error(
	struct dom_element *element,
	int custom)
{
	struct dom_control *control;
	int validity;
	int now;

	/* A control that has no state yet has no message to take back. */
	custom = custom != 0;
	if (element->control == NULL && !custom)
		return 0;

	/* The state that holds the message's presence. */
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;
	if (control->custom_error == custom)
		return 0;
	validity = control_validity(element);
	control->custom_error = custom;

	/* A message can leave the answer as it was (the control is invalid without it, or no sheet asks). */
	now = control_validity(element);
	if (now != validity || now < 0)
		dom_note_change(&element->node, DOM_CHANGE_VALIDITY, NULL, NULL);
	return 0;
}

/*
 * Keeps the validity flags (DOM_VALIDITY_*) a form-associated custom element
 * gave itself, and has the styles that read its validity computed again when
 * that changed.  Returns 0 or ENOMEM.
 */
int
dom_control_set_internals(
	struct dom_element *element,
	unsigned flags)
{
	struct dom_control *control;
	int validity;
	int now;

	/* An element that has no state yet and is given no flag has nothing to change. */
	if (element->control == NULL && flags == 0U)
		return 0;

	/* The state that holds the flags. */
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;
	if (control->internals_flags == flags)
		return 0;
	validity = control_validity(element);
	control->internals_flags = flags;

	/* A change of the flags can leave the answer as it was (still invalid, or no sheet asks). */
	now = control_validity(element);
	if (now != validity || now < 0)
		dom_note_change(&element->node, DOM_CHANGE_VALIDITY, NULL, NULL);

	/* Succeeded: the flags are kept. */
	return 0;
}

/*
 * Ends the user's edits of a control: moves the value it had before the
 * first of them into before (which gives up its own), and reports 1; 0
 * when the user edited nothing since the last call.
 */
int
dom_control_take_edit(
	struct dom_element *element,
	struct wb_units *before)
{
	struct dom_control *control;

	/* No edit. */
	control = element->control;
	if (control == NULL || !control->edited)
		return 0;

	/* The next edit begins from the value it finds. */
	wb_units_release(before);
	*before = control->unedited;
	wb_units_init(&control->unedited);
	control->edited = 0;
	return 1;
}

/*
 * Sets a control's selection: from start to end (start <= end), the caret
 * at its start when backward, else at its end.
 */
void
dom_control_select(
	struct dom_control *control,
	size_t start,
	size_t end,
	int backward)
{
	/* The caret is the end the selection was made toward. */
	if (backward) {
		control->anchor = end;
		control->caret = start;
	} else {
		control->anchor = start;
		control->caret = end;
	}
	control->backward = backward;

	/* A new selection starts over: where the caret shows at a wrap, and the column the arrows up and down keep. */
	control->line_end = 0;
	control->goal_set = 0;

	/* The next edit of the user's is not joined to the one before the selection moved. */
	control->undo_open = 0;
}

/* Puts a control's caret at an offset with nothing selected. */
void
dom_control_collapse(
	struct dom_control *control,
	size_t offset)
{
	/* An empty selection there, forward. */
	dom_control_select(control, offset, offset, 0);
}

/* Brings a control's caret and selection back within a value length units long. */
void
dom_control_clamp(
	struct dom_control *control,
	size_t length)
{
	/* Both ends past the value come back to its end. */
	if (control->caret > length)
		control->caret = length;
	if (control->anchor > length)
		control->anchor = length;
}

/*
 * Reads a control's selection within a value length units long: where it
 * starts and ends (equal when nothing is selected: the caret) and whether
 * it is backward.
 */
void
dom_control_selection(
	const struct dom_control *control,
	size_t length,
	size_t *start,
	size_t *end,
	int *backward)
{
	size_t caret;
	size_t anchor;

	/* Both ends, within the value. */
	caret = control->caret;
	if (caret > length)
		caret = length;
	anchor = control->anchor;
	if (anchor > length)
		anchor = length;

	/* The lower is the start. */
	*start = caret < anchor ? caret : anchor;
	*end = caret < anchor ? anchor : caret;
	*backward = control->backward;
}

/*
 * Finds the part of a value length units long that an input method composes:
 * 1 with its start and end, 0 when it composes none or the part is not within
 * the value.
 */
int
dom_control_composed(
	const struct dom_control *control,
	size_t length,
	size_t *start,
	size_t *end)
{
	/* No composed text. */
	*start = 0;
	*end = 0;
	if (control->compose_length == 0)
		return 0;

	/* A range past the value is not read. */
	if (control->compose_start > length || control->compose_length > length - control->compose_start)
		return 0;

	/* Succeeded: the composed part of the value. */
	*start = control->compose_start;
	*end = control->compose_start + control->compose_length;
	return 1;
}

/*
 * Writes a button's current native label into cleared output storage.
 *
 * The value attribute overrides Submit, Reset or the plain button's empty label.  An image button without its picture
 * shows its alt attribute, even an empty one, or else its title, before the value.
 */
int
dom_control_label(
	const struct dom_element *element,
	struct wb_units *out)
{
	struct vm_string *attribute;
	const char *fallback;
	size_t index;
	uint16_t unit;
	int kind;
	int error;

	/* A value attribute is the label, but for an image button's alternative text. */
	wb_units_clear(out);
	attribute = NULL;
	if (element->tag == DOM_TAG_INPUT && dom_input_type(element) == DOM_INPUT_IMAGE) {
		attribute = dom_attribute_ascii(element, "alt");
		if (attribute == NULL)
			attribute = dom_attribute_ascii(element, "title");
	}
	if (attribute == NULL)
		attribute = dom_attribute_ascii(element, "value");
	if (attribute != NULL) {
		/* Copies the complete content value instead of a default button-kind label. */
		for (index = 0; index < attribute->length; index++) {
			/* Appends each actual attribute unit in its original order. */
			unit = vm_string_at(attribute, index);
			error = wb_units_append(out, &unit, 1);
			if (error != 0)
				return error;
		}

		/* The attribute's text is the whole label. */
		return 0;
	}

	/* The kind's own label (a plain button has none). */
	kind = dom_control_kind(element);
	fallback = "";
	if (kind == DOM_CONTROL_SUBMIT)
		fallback = "Submit";

	/* Only an actual reset kind overrides the remaining empty default. */
	if (kind == DOM_CONTROL_RESET)
		fallback = "Reset";

	/* Its characters, which are ASCII. */
	for (index = 0; fallback[index] != '\0'; index++) {
		/* Each established default-label byte is one ordinary ASCII unit. */
		unit = (uint16_t)(unsigned char)fallback[index];
		error = wb_units_append(out, &unit, 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the default label is written. */
	return 0;
}

/*
 * Finds the first actual selected option for painting and ordinary form value consumption.
 */
struct dom_element *
dom_select_chosen(
	struct dom_element *select)
{
	struct dom_node *node;
	struct dom_element *option;

	/* The consumer observes owned state without changing a script's explicit empty selection. */
	node = dom_select_option_next(&select->node, NULL);
	while (node != NULL) {
		/* The live option's own selected state decides whether it is displayed. */
		option = (struct dom_element *)node;
		if (option->option_selected)
			return option;

		/* Advances in the select's actual option order without mutating selection. */
		node = dom_select_option_next(&select->node, node);
	}

	/* Succeeded: the actual list has no selection, including an explicitly cleared single select. */
	return NULL;
}

/*
 * Writes an option's collapsed native label into cleared output storage: its
 * label attribute when it has one that is not the empty string, else its text
 * (the HTML Standard's label of an option).
 *
 * Leading and trailing whitespace is trimmed; internal runs become one space.
 */
int
dom_option_text(
	const struct dom_element *option,
	struct wb_units *out)
{
	struct vm_string *attribute;
	struct wb_units text;
	size_t index;
	uint16_t unit;
	int error;

	/* The option's label attribute, unless it is absent or empty; then the option's text. */
	wb_units_clear(out);
	wb_units_init(&text);
	attribute = dom_attribute_ascii(option, "label");
	if (attribute != NULL && attribute->length != 0) {
		error = 0;
		for (index = 0; index < attribute->length && error == 0; index++) {
			unit = vm_string_at(attribute, index);
			error = wb_units_append(&text, &unit, 1);
		}
	} else {
		error = control_text_of(&option->node, &text);
	}
	if (error != 0) {
		wb_units_release(&text);
		return error;
	}

	/* Its words, a run of spaces between them as one. */
	error = control_collapse(&text, out);
	wb_units_release(&text);
	if (error != 0)
		return error;

	/* Succeeded: the label is written. */
	return 0;
}

/*
 * Writes an option's value into cleared output storage: its value attribute,
 * or its text (never its label attribute) with the whitespace collapsed.
 */
int
dom_option_value(
	const struct dom_element *option,
	struct wb_units *out)
{
	struct vm_string *attribute;
	struct wb_units text;
	size_t index;
	uint16_t unit;
	int error;

	/* The attribute, as it is. */
	wb_units_clear(out);
	attribute = dom_attribute_ascii(option, "value");
	if (attribute != NULL) {
		error = 0;
		for (index = 0; index < attribute->length && error == 0; index++) {
			unit = vm_string_at(attribute, index);
			error = wb_units_append(out, &unit, 1);
		}
		return error;
	}

	/* Else the text of the option. */
	wb_units_init(&text);
	error = control_text_of(&option->node, &text);
	if (error == 0)
		error = control_collapse(&text, out);
	wb_units_release(&text);
	return error;
}

/*
 * Gives the datalist an input's list attribute names, or NULL: the first
 * element of the input's tree with that id, if it is a datalist, for the
 * types that offer suggestions.
 */
struct dom_element *
dom_input_datalist(
	const struct dom_element *input)
{
	struct dom_element *candidate;
	struct dom_node *root;
	struct dom_element *target;
	struct vm_string *reference;
	int type;

	/* Only an input of a type that offers suggestions has a list. */
	if (input->ns != DOM_NS_HTML || input->tag != DOM_TAG_INPUT)
		return NULL;
	type = dom_input_type(input);
	if (type == DOM_INPUT_PASSWORD || type > DOM_INPUT_COLOR)
		return NULL;
	reference = dom_attribute_ascii(input, "list");
	if (reference == NULL || reference->length == 0)
		return NULL;

	/* The first element in tree order with the id decides, whether it is a datalist or not. */
	target = (struct dom_element *)input;
	for (root = &target->node; root->parent != NULL; root = root->parent)
		;
	candidate = dom_tree_element_by_id(root, reference, 0, reference->length);
	if (candidate == NULL || candidate->ns != DOM_NS_HTML || candidate->tag != DOM_TAG_DATALIST)
		return NULL;

	/* Succeeded: the datalist. */
	return candidate;
}

/*
 * Tells whether a text field shows the indicator of its suggestions: a text,
 * search, URL, telephone, e-mail or number input whose datalist has an option
 * with a value that is not disabled.
 */
int
dom_input_suggests(
	const struct dom_element *input)
{
	struct dom_element *list;
	const struct dom_element *option;
	struct dom_node *node;
	struct wb_units value;
	int type;
	int found;

	/* Only the typed types that offer suggestions. */
	list = dom_input_datalist(input);
	if (list == NULL)
		return 0;
	type = dom_input_type(input);
	if (type != DOM_INPUT_TEXT && type != DOM_INPUT_SEARCH && type != DOM_INPUT_URL && type != DOM_INPUT_TEL &&
	    type != DOM_INPUT_EMAIL && type != DOM_INPUT_NUMBER)
		return 0;

	/* Any option with something to give. */
	wb_units_init(&value);
	found = 0;
	node = list->node.first_child;
	while (node != NULL && !found) {
		option = node->type == DOM_ELEMENT ? (const struct dom_element *)node : NULL;
		if (option != NULL && option->ns == DOM_NS_HTML && option->tag == DOM_TAG_OPTION &&
		    dom_attribute_ascii(option, "disabled") == NULL)
			found = dom_option_value(option, &value) == 0 && value.length != 0U;

		/* The next node in tree order within the list. */
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != &list->node && node->next == NULL)
			node = node->parent;
		node = node == &list->node ? NULL : node->next;
	}
	wb_units_release(&value);
	return found;
}

/*
 * Finds the places of a slider's ticks, the values of its datalist's options
 * within its ends, as parts of the way from its least to its most (0 to 1).
 * At most max of them go into ratios; *count says how many.  Returns 0 or an
 * error number.
 */
int
dom_range_ticks(
	const struct dom_element *input,
	double *ratios,
	size_t max,
	size_t *count)
{
	struct dom_element *list;
	const struct dom_element *option;
	struct dom_node *node;
	struct dom_range range;
	struct wb_units value;
	double number;
	double span;
	size_t found;
	int error;

	/* Only a slider with a list, whose ends are apart, has any. */
	*count = 0;
	list = dom_input_datalist(input);
	if (list == NULL || dom_input_type(input) != DOM_INPUT_RANGE)
		return 0;
	error = dom_input_range(input, &range);
	if (error != 0)
		return error;
	span = range.maximum - range.minimum;
	if (!(span > 0.0))
		return 0;

	/* Each option in tree order, a value that is a number between the ends. */
	wb_units_init(&value);
	found = 0;
	node = list->node.first_child;
	while (node != NULL && found < max && error == 0) {
		option = node->type == DOM_ELEMENT ? (const struct dom_element *)node : NULL;
		if (option != NULL && option->ns == DOM_NS_HTML && option->tag == DOM_TAG_OPTION &&
		    dom_attribute_ascii(option, "disabled") == NULL) {
			error = dom_option_value(option, &value);
			if (error == 0 && value.length != 0U &&
			    dom_input_number(DOM_INPUT_RANGE, value.data, value.length, &number) == 0 &&
			    number >= range.minimum && number <= range.maximum)
				ratios[found++] = (number - range.minimum) / span;
		}

		/* The next node in tree order within the list. */
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != &list->node && node->next == NULL)
			node = node->parent;
		node = node == &list->node ? NULL : node->next;
	}
	wb_units_release(&value);
	if (error != 0)
		return error;

	/* Succeeded: the places are written. */
	*count = found;
	return 0;
}

/*
 * Writes an optgroup's label attribute into cleared output storage; an
 * optgroup without one has an empty label.
 */
int
dom_optgroup_label(
	const struct dom_element *optgroup,
	struct wb_units *out)
{
	struct vm_string *attribute;
	size_t index;
	uint16_t unit;
	int error;

	/* The attribute's units, in order. */
	wb_units_clear(out);
	attribute = dom_attribute_ascii(optgroup, "label");
	if (attribute == NULL)
		return 0;
	for (index = 0; index < attribute->length; index++) {
		unit = vm_string_at(attribute, index);
		error = wb_units_append(out, &unit, 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the label is written. */
	return 0;
}

/*
 * Reports a checkbox's or radio's current native checkedness.
 *
 * Initialized or dirty state overrides the default checked attribute.
 */
int
dom_control_checked(
	const struct dom_element *element)
{
	struct vm_string *attribute;

	/* Current initialized group state and dirty script state both override defaults. */
	if (element->control != NULL &&
	    (element->control->checked_dirty || element->control->checked_initialized))
		return element->control->checked;

	/* Otherwise the attribute's presence. */
	attribute = dom_attribute_ascii(element, "checked");
	if (attribute == NULL)
		return 0;

	/* Succeeded: the actual default checked attribute is present. */
	return 1;
}

/*
 * Releases an element's owned control state during native finalization.
 */
void
dom_control_free(
	struct dom_element *element)
{
	/* An element without a state has nothing to free. */
	if (element->control == NULL)
		return;

	/* The value's units, those before the user's edits and the text being composed and the one last told of, the fields of a date, then the state. */
	wb_units_release(&element->control->value);
	wb_units_release(&element->control->unedited);
	wb_units_release(&element->control->compose_replaced);
	wb_units_release(&element->control->composed);
	wb_units_release(&element->control->file_name);
	free(element->control->datetime);
	if (element->control->check_cache_free != NULL)
		element->control->check_cache_free(element->control->check_cache);
	free(element->control);
	element->control = NULL;

	/* Succeeded: the element owns no control buffer or stale state pointer. */
	return;
}

/*
 * Resolves an element's no-namespace attribute by its exact ASCII name.
 *
 * HTML parsing already folds attribute names; absence returns NULL.
 */
struct vm_string *
dom_attribute_ascii(
	const struct dom_element *element,
	const char *name)
{
	const struct dom_attribute *attribute;
	size_t index;
	int same;

	/* Each attribute in no namespace, by its name. */
	for (index = 0; index < element->attribute_count; index++) {
		/* Namespaced attributes cannot impersonate ordinary HTML content attributes. */
		attribute = &element->attributes[index];
		if (attribute->ns != DOM_NS_NONE)
			continue;

		/* The actual interned local name must match this complete ASCII name. */
		same = vm_string_equal_ascii(attribute->name, name);
		if (same)
			return attribute->value;
	}

	/* Succeeded: the actual no-namespace attribute inventory contains no matching name. */
	return NULL;
}

/*
 * Finds the file a script element names: an HTML one's src, an SVG one's href
 * or else its xlink:href (SVG 2).  Returns NULL when it names none, or for an
 * element of another namespace.
 */
struct vm_string *
dom_script_source(
	const struct dom_element *script)
{
	const struct dom_attribute *attribute;
	struct vm_string *linked;
	size_t index;
	int same;

	/* An HTML script names its file with src. */
	if (script->ns == DOM_NS_HTML)
		return dom_attribute_ascii(script, "src");
	if (script->ns != DOM_NS_SVG)
		return NULL;

	/* An SVG script names it with href, which outweighs the older xlink:href. */
	linked = NULL;
	for (index = 0; index < script->attribute_count; index++) {
		attribute = &script->attributes[index];
		same = vm_string_equal_ascii(attribute->name, "href");
		if (!same)
			continue;
		if (attribute->ns == DOM_NS_NONE)
			return attribute->value;
		if (attribute->ns == DOM_NS_XLINK)
			linked = attribute->value;
	}

	/* The xlink:href, or none. */
	return linked;
}

/*
 * Prepares input text before changing its owned value or dirty state.
 */
int
dom_input_set_value(
	struct dom_element *element,
	const uint16_t *units,
	size_t length)
{
	struct dom_control *control;
	struct wb_units prepared;
	struct wb_units previous;
	int same;
	int status;

	/* The old value stays intact if preparing complete replacement storage fails. */
	wb_units_init(&prepared);
	status = wb_units_append(&prepared, units, length);
	if (status != 0) {
		wb_units_release(&prepared);
		return status;
	}

	/* A textarea keeps its own value with LF line endings so offsets match its API value. */
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_TEXTAREA)
		control_normalize_newlines(&prepared);

	/* A value equal to the current one keeps the selection; only a new value puts the caret after it. */
	wb_units_init(&previous);
	status = dom_control_value(element, &previous);
	if (status != 0) {
		wb_units_release(&previous);
		wb_units_release(&prepared);
		return status;
	}
	same = previous.length == prepared.length && (prepared.length == 0 || memcmp(previous.data, prepared.data, prepared.length * sizeof(uint16_t)) == 0);
	wb_units_release(&previous);

	/* The element publishes new owned state only after all required storage exists. */
	control = dom_control_of(element);
	if (control == NULL) {
		wb_units_release(&prepared);
		return ENOMEM;
	}

	/* Publish complete owned text with its matching dirty flag and caret. */
	previous = control->value;
	control->value = prepared;
	control->dirty = 1;
	control->value_initialized = 0;
	control->user_edited = 0;
	if (!same) {
		dom_control_collapse(control, control->value.length);

		/* The edits of the value before cannot be undone in the new one. */
		control->text_serial++;

		/*
		 * Another value ends what an input method was composing; the session's
		 * change tells the program that the input method's own composing must go too.
		 */
		if (control->compose_length != 0) {
			element->node.document->compose_session++;
			control->compose_length = 0;
		}
	}
	wb_units_release(&previous);

	/* Painting and submission only need a state change when the visible text changed. */
	if (!same)
		dom_note_change(&element->node, DOM_CHANGE_STATE, NULL, NULL);

	/* A date input's fields follow the value, the same one or an invalid one too. */
	dom_datetime_read(element);

	/* Succeeded: replacement storage is owned by the input and the old value is released. */
	return 0;
}

/*
 * Copies a dirty input or textarea value into independent native clone storage.
 */
int
dom_input_clone_value(
	struct dom_element *destination,
	const struct dom_element *source)
{
	struct dom_control *control;
	int matched;
	int status;

	/* Only HTML input and textarea elements carry dirty text control values across cloning. */
	if (source->ns != DOM_NS_HTML)
		return 0;

	/* Exact local-name identity excludes folded XML spellings from this clone behavior. */
	matched = 0;
	if (source->tag == DOM_TAG_INPUT)
		matched = vm_string_equal_ascii(source->local_name, "input");
	else if (source->tag == DOM_TAG_TEXTAREA)
		matched = vm_string_equal_ascii(source->local_name, "textarea");
	if (!matched)
		return 0;

	/* A file input's chosen files go with its clone; a list never changes, so the two share it. */
	if (source->control != NULL && source->control->file_count != 0) {
		status = dom_input_set_files(destination,
					     source->control->files,
					     source->control->file_count,
					     source->control->file_name.data,
					     source->control->file_name.length);
		if (status != 0)
			return status;
	}

	/* Clean controls follow copied attributes or child text unless a range constraint initialized their value. */
	if (source->control == NULL || (!source->control->dirty && !source->control->value_initialized))
		return 0;

	/* Range-initialized clean state copies its value without setting the dirty flag. */
	if (!source->control->dirty) {
		control = dom_control_of(destination);
		if (control == NULL)
			return ENOMEM;
		wb_units_clear(&control->value);
		status = wb_units_append(&control->value, source->control->value.data, source->control->value.length);
		if (status != 0)
			return status;
		control->value_initialized = 1;
		return 0;
	}

	/* Prepares independent replacement storage; on allocation failure destination remains untouched. */
	status = dom_input_set_value(destination, source->control->value.data, source->control->value.length);
	if (status != 0)
		return status;

	/* Cloning resets the selection to the start of the value per the HTML cloning steps. */
	dom_control_collapse(destination->control, 0);

	/* Succeeded: the clone owns an independent dirty value buffer with selection at (0, 0). */
	return 0;
}

/*
 * Captures an input's current sanitized value before its type changes, or a
 * range input's before min, max, or step does, without setting the dirty value
 * flag.  Returns 0 or ENOMEM.
 */
int
dom_input_range_before_attribute(
	struct dom_element *element,
	const struct vm_string *name)
{
	struct dom_control *control;
	struct wb_units current;
	const struct vm_string *attribute;
	int status;
	int type;
	int type_changes;

	/* Only HTML inputs have types and values to keep. */
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_INPUT)
		return 0;

	/* The type before a change of it, for what follows the change (dom_input_type_changed). */
	type_changes = vm_string_equal_ascii(name, "type");
	if (type_changes)
		element->node.document->input_type_before = dom_input_type(element);

	/* Only range inputs preserve their current value across min, max, and step mutations; a type hands its value to the next. */
	type = dom_input_type(element);
	if (type_changes) {
		if (control_value_mode(type) != CONTROL_VALUE_OWN)
			return 0;
	} else if (type != DOM_INPUT_RANGE || !control_range_constraint_name(name)) {
		return 0;
	}

	/* A control that already owns its value keeps it as is. */
	if (element->control != NULL && (element->control->dirty || element->control->value_initialized))
		return 0;

	/* Read the current sanitized value before the attribute changes. */
	wb_units_init(&current);
	status = dom_control_value(element, &current);
	if (status == 0 && type == DOM_INPUT_COLOR && element->node.document->color_sanitize != NULL)
		status = element->node.document->color_sanitize(&current);
	if (status != 0) {
		wb_units_release(&current);
		return status;
	}

	/* The value attribute's own text needs no copy for the next type. */
	attribute = dom_attribute_ascii(element, "value");
	if (type_changes && control_units_are(&current, attribute)) {
		wb_units_release(&current);
		return 0;
	}

	/* Store the value on the control without setting dirty. */
	control = dom_control_of(element);
	if (control == NULL) {
		wb_units_release(&current);
		return ENOMEM;
	}
	wb_units_release(&control->value);
	control->value = current;
	control->value_initialized = 1;

	/* Succeeded: the pre-change range value is retained. */
	return 0;
}

/*
 * Updates a range input's stored value after a no-namespace content attribute
 * changes: value clears clean initialized state, and min, max, or step
 * re-sanitizes the stored value (dom_input_type_changed does for a type).
 */
void
dom_input_range_after_attribute(
	struct dom_element *element,
	const struct vm_string *name)
{
	struct dom_control *control;
	struct wb_units sanitized;
	int status;
	int type;

	/* Only HTML input elements with control state need updating. */
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_INPUT)
		return;
	control = element->control;
	if (control == NULL)
		return;

	/* A date input's fields follow a change of its type, and of its value attribute while it gives the value. */
	if (vm_string_equal_ascii(name, "type") || (vm_string_equal_ascii(name, "value") && !control->dirty))
		dom_datetime_read(element);

	/* Updating the value attribute while clean discards the cached range value. */
	if (vm_string_equal_ascii(name, "value")) {
		if (!control->dirty && control->value_initialized) {
			control->value_initialized = 0;
			wb_units_clear(&control->value);
		}
		return;
	}

	/* Leaving the range state while clean discards the cached range value. */
	if (vm_string_equal_ascii(name, "type")) {
		/* An input that is no file input any more forgets its chosen files. */
		type = dom_input_type(element);
		if (type != DOM_INPUT_FILE)
			control_files_clear(control);
		return;
	}

	/* Re-sanitize the stored range value against the new min, max, or step, and an email value against multiple. */
	type = dom_input_type(element);
	if (type == DOM_INPUT_RANGE) {
		if (!control_range_constraint_name(name))
			return;
		if (!control->dirty && !control->value_initialized)
			return;
	} else if (type == DOM_INPUT_EMAIL) {
		if (!vm_string_equal_ascii(name, "multiple") || !control->dirty)
			return;
	} else {
		return;
	}

	wb_units_init(&sanitized);
	status = wb_units_append(&sanitized, control->value.data, control->value.length);
	if (status == 0)
		status = dom_input_sanitize(element, &sanitized);
	if (status == 0) {
		wb_units_release(&control->value);
		control->value = sanitized;
		control->compose_length = 0;
		dom_control_clamp(control, control->value.length);
	} else {
		wb_units_release(&sanitized);
	}
}

/*
 * Keeps the files a file input holds: the page's FileList of count files (NULL
 * with count 0: none), the first named by the units.  The styles and the layout
 * that show them are made again when what they show changed; an element that
 * is no file input is left alone.  Returns 0 or ENOMEM.
 */
int
dom_input_set_files(
	struct dom_element *element,
	struct vm_object *files,
	size_t count,
	const uint16_t *name,
	size_t length)
{
	struct dom_control *control;
	struct wb_units copy;
	int validity;
	int now;
	int type;
	int same;
	int differs;
	int error;

	/* Only an HTML input of the file type holds files. */
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_INPUT)
		return 0;
	type = dom_input_type(element);
	if (type != DOM_INPUT_FILE)
		return 0;

	/* An input without state holds no file to take out. */
	if (files == NULL && element->control == NULL)
		return 0;

	/* Copies the name before anything changes, so that a failure leaves the input as it was. */
	wb_units_init(&copy);
	error = wb_units_append(&copy, name, length);
	if (error != 0) {
		wb_units_release(&copy);
		return error;
	}

	/* The state that holds the files. */
	control = dom_control_of(element);
	if (control == NULL) {
		wb_units_release(&copy);
		return ENOMEM;
	}

	/* What the input shows is the number of files and the first one's name. */
	same = 0;
	if (control->file_count == count && control->file_name.length == copy.length) {
		differs = 0;
		if (copy.length != 0)
			differs = memcmp(control->file_name.data, copy.data, copy.length * sizeof(uint16_t));
		if (differs == 0)
			same = 1;
	}

	/* Publishes the list, its count and the first name. */
	validity = control_validity(element);
	control->files = files;
	control->file_count = count;
	wb_units_release(&control->file_name);
	control->file_name = copy;
	if (files != NULL)
		dom_node_barrier(&element->node, files);

	/* Has what shows them made again, or else what reads the validity. */
	now = control_validity(element);
	if (!same)
		dom_note_change(&element->node, DOM_CHANGE_STATE, NULL, NULL);
	else if (now != validity || now < 0)
		dom_note_change(&element->node, DOM_CHANGE_VALIDITY, NULL, NULL);

	/* Succeeded: the input holds the files. */
	return 0;
}

/*
 * Writes the value a script reads of a file input into cleared output storage:
 * empty, or "C:\fakepath\" and the first file's name.  Returns 0 or ENOMEM.
 */
int
dom_input_file_value(
	const struct dom_element *element,
	struct wb_units *out)
{
	static const uint16_t prefix[] = {'C', ':', '\\', 'f', 'a', 'k', 'e', 'p', 'a', 't', 'h', '\\'};
	const struct dom_control *control;
	int error;

	/* Without a chosen file the value is empty. */
	wb_units_clear(out);
	control = element->control;
	if (control == NULL || control->file_count == 0)
		return 0;

	/* The path a page is told in place of the real one, then the name. */
	error = wb_units_append(out, prefix, sizeof(prefix) / sizeof(prefix[0]));
	if (error != 0)
		return error;
	error = wb_units_append(out, control->file_name.data, control->file_name.length);
	if (error != 0)
		return error;

	/* Succeeded: the value is written. */
	return 0;
}

/*
 * Writes the label of a file input's button into cleared output storage, in the
 * user's language; an input that takes several files says so.  Returns 0 or
 * ENOMEM.
 */
int
dom_input_file_button(
	const struct dom_element *element,
	struct wb_units *out)
{
	const struct control_file_words *words;
	const char *button;
	struct vm_string *multiple;
	struct vm_string *folder;
	int error;

	/* The words of the user's language. */
	wb_units_clear(out);
	words = control_words();

	/* The label for one file or several (a folder gives several). */
	button = words->button;
	multiple = dom_attribute_ascii(element, "multiple");
	folder = dom_attribute_ascii(element, "webkitdirectory");
	if (multiple != NULL || folder != NULL)
		button = words->button_several;
	error = control_utf8(button, out);
	if (error != 0)
		return error;

	/* Succeeded: the label is written. */
	return 0;
}

/*
 * Writes what a file input shows beside its button into cleared output storage:
 * with none set, or while nothing is chosen, the words for that; the one file's
 * name; or how many files there are.  Returns 0 or ENOMEM.
 */
int
dom_input_file_shown(
	const struct dom_element *element,
	int none,
	struct wb_units *out)
{
	const struct control_file_words *words;
	const struct dom_control *control;
	char number[32];
	size_t count;
	int error;

	/* The number of chosen files; none asked means the words for nothing chosen. */
	wb_units_clear(out);
	words = control_words();
	control = element->control;
	count = 0;
	if (!none && control != NULL)
		count = control->file_count;

	/* Nothing chosen. */
	if (count == 0) {
		error = control_utf8(words->none, out);
		if (error != 0)
			return error;

		/* Succeeded: the words for nothing chosen are written. */
		return 0;
	}

	/* One file is named as it is. */
	if (count == 1) {
		error = wb_units_append(out, control->file_name.data, control->file_name.length);
		if (error != 0)
			return error;

		/* Succeeded: the name is written. */
		return 0;
	}

	/* Several are counted. */
	snprintf(number, sizeof(number), "%lu", (unsigned long)count);
	error = control_utf8(number, out);
	if (error != 0)
		return error;
	error = control_utf8(words->several, out);
	if (error != 0)
		return error;

	/* Succeeded: the count is written. */
	return 0;
}

/*
 * Tells whether the selection API serves an input type: text, search, url,
 * tel and password.
 */
int
dom_input_type_selects(
	int type)
{
	return type == DOM_INPUT_TEXT || type == DOM_INPUT_SEARCH || type == DOM_INPUT_URL ||
	    type == DOM_INPUT_TEL || type == DOM_INPUT_PASSWORD;
}

/*
 * Finishes a change of an input's type, whose attribute is already the new
 * one (old_type: the DOM_INPUT_* it was).  A value moves into the value
 * attribute or comes back from it as the two types' value modes say, a value
 * of the control's own is sanitized as the new type does, a radio button
 * takes the check of its group and the selection starts over for a type that
 * gains one.  The user's edits so far are no change to tell of as the focus
 * leaves (as in Chromium).  The caller roots the element.  Returns 0 or ENOMEM.
 */
int
dom_input_type_changed(
	struct dom_element *element,
	int old_type)
{
	struct dom_control *control;
	int type;
	int old_mode;
	int mode;
	int checked;
	int status;

	/* The same kind of type changes nothing. */
	type = dom_input_type(element);
	if (type == old_type)
		return 0;
	old_mode = control_value_mode(old_type);
	mode = control_value_mode(type);

	/* The value: to the value attribute, from it, none for a file, or re-sanitized. */
	status = 0;
	if (old_mode == CONTROL_VALUE_OWN && mode == CONTROL_VALUE_ATTRIBUTE) {
		status = control_type_to_attribute(element);
	} else if ((old_mode != CONTROL_VALUE_OWN && mode == CONTROL_VALUE_OWN) || mode == CONTROL_VALUE_FILE) {
		control_value_forget(element);
	} else if (old_mode == CONTROL_VALUE_OWN && mode == CONTROL_VALUE_OWN) {
		status = control_type_resanitize(element, old_type, type);
	}
	if (status != 0)
		return status;

	/* A password shown by changing its field's type is a password still, for as long as the field lives. */
	if (old_type == DOM_INPUT_PASSWORD) {
		control = dom_control_of(element);
		if (control == NULL)
			return ENOMEM;
		control->was_password = 1;
	}

	/* A radio button that comes checked takes the check of the others of its group. */
	control = element->control;
	checked = 0;
	if (type == DOM_INPUT_RADIO)
		checked = dom_control_checked(element);
	if (checked) {
		status = dom_input_set_checked(element, 1, control != NULL && control->checked_dirty);
		if (status != 0)
			return status;
		control = element->control;
	}

	/* A type that has a selection where the one before had none starts it at the start. */
	if (control != NULL && !dom_input_type_selects(old_type) && dom_input_type_selects(type))
		dom_control_collapse(control, 0);

	/* A change is told of what the user edits from here on. */
	if (control != NULL && control->edited) {
		status = dom_control_value(element, &control->unedited);
		if (status != 0)
			return status;
	}

	/* What is drawn and the date fields follow the new type. */
	dom_note_change(&element->node, DOM_CHANGE_STATE, NULL, NULL);
	dom_datetime_read(element);

	/* Succeeded: the input holds what the new type makes of it. */
	return 0;
}

/* Tells where an input type keeps its value: its own, in the value attribute, or a list of files. */
static int
control_value_mode(
	int type)
{
	switch (type) {
	case DOM_INPUT_HIDDEN:
	case DOM_INPUT_CHECKBOX:
	case DOM_INPUT_RADIO:
	case DOM_INPUT_SUBMIT:
	case DOM_INPUT_IMAGE:
	case DOM_INPUT_RESET:
	case DOM_INPUT_BUTTON:
		return CONTROL_VALUE_ATTRIBUTE;
	case DOM_INPUT_FILE:
		return CONTROL_VALUE_FILE;
	default:
		break;
	}

	/* Succeeded: every other type holds a value of its own. */
	return CONTROL_VALUE_OWN;
}

/* Drops the value a control holds: the value attribute gives it from now on. */
static void
control_value_forget(
	struct dom_element *element)
{
	struct dom_control *control;

	control = element->control;
	if (control == NULL)
		return;

	/* An input method's composing text goes with the value. */
	if (control->compose_length != 0) {
		element->node.document->compose_session++;
		control->compose_length = 0;
	}
	wb_units_clear(&control->value);
	control->dirty = 0;
	control->value_initialized = 0;
	control->user_edited = 0;

	/* The edits of that value cannot be undone in another one. */
	control->text_serial++;
}

/*
 * Writes a value the control holds of its own into the value attribute, which
 * gives the value of the new type, and drops it from the control.
 */
static int
control_type_to_attribute(
	struct dom_element *element)
{
	struct dom_control *control;
	struct dom_document *document;
	struct vm_string *value;
	struct vm_string *name;
	struct vm_cell *roots[2];
	unsigned registered;
	unsigned index;
	int status;

	/* A clean value is the value attribute already; an empty one is not written. */
	control = element->control;
	if (control == NULL || !control->dirty || control->value.length == 0) {
		control_value_forget(element);
		return 0;
	}

	/* The two strings live across the allocations and the attribute's notification. */
	document = element->node.document;
	roots[0] = NULL;
	roots[1] = NULL;
	registered = 0;
	status = 0;
	for (index = 0; index < 2U && status == 0; index++) {
		status = vm_heap_add_root(document->heap, &roots[index]);
		if (status == 0)
			registered++;
	}
	if (status != 0)
		goto cleanup;
	value = vm_string_fixed_units(document->heap, control->value.data, control->value.length);
	if (value == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[0] = &value->cell;
	name = vm_atom_from_ascii(document->heap, "value");
	if (name == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[1] = &name->cell;

	/* The attribute takes the value, and the control holds none. */
	status = dom_element_set_attribute(element, name, value);
	if (status == 0)
		control_value_forget(element);

cleanup:
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(document->heap, &roots[registered]);
	}

	/* Succeeded or out of memory. */
	return status;
}

/*
 * Sanitizes a value the control holds of its own as the new type does; a
 * color field's value is first written as the field showed it.
 */
static int
control_type_resanitize(
	struct dom_element *element,
	int old_type,
	int type)
{
	struct dom_control *control;
	struct dom_document *document;
	struct wb_units value;
	int same;
	int status;

	/* A clean value no type before left is made from the attribute when it is read; only a shorter one can leave the selection past its end. */
	control = element->control;
	if (control == NULL)
		return 0;
	wb_units_init(&value);
	if (!control->dirty && !control->value_initialized) {
		status = dom_control_value(element, &value);
		if (status == 0)
			dom_control_clamp(control, value.length);
		wb_units_release(&value);
		return status;
	}

	/* A copy is made to the new type's form, a color's by CSS in a document that can read it. */
	document = element->node.document;
	status = wb_units_append(&value, control->value.data, control->value.length);
	if (status == 0 && old_type == DOM_INPUT_COLOR && document->color_sanitize != NULL)
		status = document->color_sanitize(&value);
	if (status == 0 && type == DOM_INPUT_COLOR && document->color_sanitize != NULL)
		status = document->color_sanitize(&value);
	if (status == 0 && type != DOM_INPUT_COLOR)
		status = dom_input_sanitize(element, &value);

	/* A clean value stays one: the value attribute replaces it when it changes. */
	if (status == 0 && !control->dirty) {
		wb_units_release(&control->value);
		control->value = value;
		dom_control_clamp(control, control->value.length);
		return 0;
	}

	/* A value that changed is stored, with the caret after it. */
	if (status == 0) {
		same = value.length == control->value.length &&
		    (value.length == 0 || memcmp(value.data, control->value.data, value.length * sizeof(uint16_t)) == 0);
		if (!same)
			status = dom_input_set_value(element, value.data, value.length);
	}
	wb_units_release(&value);
	return status;
}

/* Tells whether units are the text of an attribute, or none for one that is not there (NULL). */
static int
control_units_are(
	const struct wb_units *units,
	const struct vm_string *text)
{
	size_t index;

	/* As long as it. */
	if (text == NULL)
		return units->length == 0;
	if (units->length != text->length)
		return 0;

	/* Every unit the same. */
	for (index = 0; index < units->length; index++) {
		if (units->data[index] != vm_string_at(text, index))
			return 0;
	}
	return 1;
}

/* Tells whether an attribute name is one of a range input's constraint attributes. */
static int
control_range_constraint_name(
	const struct vm_string *name)
{
	if (vm_string_equal_ascii(name, "min"))
		return 1;
	if (vm_string_equal_ascii(name, "max"))
		return 1;
	if (vm_string_equal_ascii(name, "step"))
		return 1;

	return 0;
}

/* Picks the words a file input shows in the user's language. */
static const struct control_file_words *
control_words(void)
{
	unsigned long language;
	unsigned long japanese;

	/* The language of the user, as the date inputs' tables number it. */
	language = dom_datetime_language(net_language());
	japanese = dom_datetime_language("ja");
	if (language == japanese)
		return &control_file_languages[1];

	/* Succeeded: any other language reads as English. */
	return &control_file_languages[0];
}

/* Appends a UTF-8 text to units as UTF-16.  Returns 0 or ENOMEM. */
static int
control_utf8(
	const char *text,
	struct wb_units *out)
{
	size_t length;
	int error;

	/* The bytes of the text. */
	length = strlen(text);
	error = wb_utf8_to_units((const unsigned char *)text, length, out);
	if (error != 0)
		return error;

	/* Succeeded: the text is at the end. */
	return 0;
}

/* Takes the chosen files out of the state of an input that is no file input any more. */
static void
control_files_clear(
	struct dom_control *control)
{
	/* No list, no file and no name. */
	control->files = NULL;
	control->file_count = 0;
	wb_units_clear(&control->file_name);
}

/* Tells whether a string is an ASCII word in any case (the word is in lower case). */
static int
control_equal_folded(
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
		/* Only uppercase ASCII units participate in case folding for type names. */
		unit = vm_string_at(string, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');

		/* Any unmatched folded unit rejects the complete ordinary type name. */
		if (unit != (uint16_t)(unsigned char)ascii[index])
			return 0;
	}

	/* Succeeded: every folded unit matches the complete ordinary type name. */
	return 1;
}

/*
 * Appends a text with its leading and trailing whitespace dropped and each run
 * of it inside as one space (the HTML Standard's ASCII whitespace).
 */
static int
control_collapse(
	const struct wb_units *text,
	struct wb_units *out)
{
	static const uint16_t space = 0x20U;
	size_t index;
	uint16_t unit;
	int pending;
	int is_space;
	int error;

	/* Each character, a run of spaces kept as one space between words. */
	pending = 0;
	for (index = 0; index < text->length; index++) {
		unit = text->data[index];
		is_space = 0;

		/* The HTML Standard's ASCII whitespace. */
		switch (unit) {
		case ' ':
		case '\t':
		case '\n':
		case '\r':
		case '\f':
			is_space = 1;
			break;
		default:
			break;
		}

		/* Whitespace waits to become one space before the next word. */
		if (is_space) {
			pending = 1;
			continue;
		}

		/* A space goes before a word that follows another. */
		if (pending && out->length != 0) {
			error = wb_units_append(out, &space, 1);
			if (error != 0)
				return error;
		}
		pending = 0;
		error = wb_units_append(out, &unit, 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the words are written. */
	return 0;
}

/* Appends the text of a node's text children (a textarea's default value). */
static int
control_text_of(
	const struct dom_node *node,
	struct wb_units *out)
{
	const struct dom_character_data *text;
	const struct dom_node *child;
	int error;

	/* Each text child in order (a textarea holds only text). */
	for (child = node->first_child; child != NULL; child = child->next) {
		/* Only direct Text children contribute to this existing default-value operation. */
		if (child->type != DOM_TEXT)
			continue;

		/* Copies the actual character storage without borrowing it past the append. */
		text = (const struct dom_character_data *)child;
		error = wb_units_append(out, text->data.data, text->data.length);
		if (error != 0)
			return error;
	}

	/* Succeeded: the text is appended. */
	return 0;
}

/* Normalizes CRLF and standalone CR line endings in a textarea value to LF in place. */
static void
control_normalize_newlines(
	struct wb_units *units)
{
	size_t read;
	size_t write;
	uint16_t unit;

	/* Collapses each CR LF pair and turns every remaining CR into LF. */
	write = 0;
	for (read = 0; read < units->length; read++) {
		unit = units->data[read];
		if (unit == '\r') {
			if (read + 1 < units->length && units->data[read + 1] == '\n')
				read++;
			unit = '\n';
		}
		units->data[write++] = unit;
	}
	units->length = write;
}
