/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Script click owns its recursion guard and pending activation across arbitrary listeners. */

#include "bind/internal.h"

#include <errno.h>
#include <string.h>

static int click_html(const struct dom_element *element, int tag);
static int click_kind(struct dom_element *element);
struct click_activation;
static int click_event(struct bind_window *window, struct dom_element *element, const char *type, int interface, unsigned flags, struct vm_cell **root, int *canceled);
static struct dom_element *click_target(struct dom_node *node, int bubbles, int composed);
static int click_activates(struct dom_element *element);
static int click_begin(struct bind_window *window, struct click_activation *activation, struct dom_element *element, struct dom_node *origin, int composed);
static int click_follow(struct bind_window *window, struct dom_element *element, struct dom_node *origin, int composed, int user);
static int click_end(struct bind_window *window, struct click_activation *activation, int canceled, int status);
static void click_release(struct bind_window *window, struct click_activation *activation, unsigned count);
static int click_restore(struct dom_element *element, struct dom_element *previous, int checked, int indeterminate);
static int click_submit(struct bind_window *window, struct dom_element *element, int *activated);
static int click_link(struct dom_element *element);
static int click_space(char c);
static struct vm_string *click_base_target(struct dom_document *document);
static int click_dangling(const struct vm_string *target);
static int click_target_kind(struct dom_element *element, struct dom_element *submitter);
static int click_notify(struct bind_window *window, struct dom_element *element, int old_checked, struct vm_cell **root);

/* The kinds of target: none (empty or _self), a keyword that is not a frame's name, a frame's name. */
#define CLICK_TARGET_NONE 0
#define CLICK_TARGET_KEYWORD 1
#define CLICK_TARGET_FRAME 2

/* The keywords a target may be, in lower case. */
static const struct {
	const char *name;
	int kind;
} click_keywords[] = {
	{"_self", CLICK_TARGET_NONE},
	{"_top", CLICK_TARGET_KEYWORD},
	{"_parent", CLICK_TARGET_KEYWORD},
	{"_blank", CLICK_TARGET_KEYWORD},
};

/* One click's activation: its target, the radio it may uncheck, and the state a cancellation restores. */
struct click_activation {
	struct dom_element *element;
	struct dom_element *previous;
	struct dom_node *origin;
	struct vm_cell *roots[4];
	int composed;
	int kind;
	int checked;
	int indeterminate;
};

/*
 * Clicks an element for a script (click()): fires an untrusted, bubbling,
 * cancelable click at it, with its activation around the dispatch.
 */
int
bind_click(
	struct bind_window *window,
	struct dom_element *element)
{
	struct bind_window *view;
	struct bind_event *event;
	struct vm_cell *roots[2];
	vm_value value;
	vm_value target;
	int disabled;
	int canceled;
	int status;

	/* A disabled built-in or an already executing click has no script-visible side effect. */
	disabled = dom_element_disabled(element);
	if (disabled || element->click_in_progress)
		return 0;

	/* The click event, rooted with the element until its dispatch ends. */
	status = bind_event_prepare(window, &element->node, BIND_POINTER_EVENT, "click", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, &value, &target, &event);
	if (status != 0)
		return status;
	bind_event_set_pointer(event, NULL);
	roots[0] = &element->node.cell;
	roots[1] = vm_value_as_cell(value);
	status = vm_heap_add_root(window->realm->heap, &roots[0]);
	if (status != 0)
		return status;
	status = vm_heap_add_root(window->realm->heap, &roots[1]);
	if (status != 0) {
		vm_heap_remove_root(window->realm->heap, &roots[0]);
		return status;
	}

	/* A script's click is untrusted; its view is the window of the element's document, and none when that document has no window (a template's contents). */
	event->trusted = 0;
	view = element->node.document->view;
	if (view != NULL) {
		event->view = vm_value_cell(view->realm->global);
		vm_heap_barrier(window->realm->heap, &event->cell, view->realm->global);
	}

	/* The guard covers click, cancellation and the activation's listeners. */
	element->click_in_progress = 1;
	status = bind_click_dispatch(window, target, value, &canceled);
	element->click_in_progress = 0;
	vm_heap_remove_root(window->realm->heap, &roots[1]);
	vm_heap_remove_root(window->realm->heap, &roots[0]);
	if (status != 0)
		return status;

	/* Succeeded: the click is dispatched and its activation done. */
	return 0;
}

/*
 * Dispatches an event at a target, with the activation of the element it
 * activates when it is a click (a MouseEvent of type click): a checkbox or
 * radio changes before the listeners and back if one cancels; otherwise a
 * submit button submits its form, or the link is followed.
 */
int
bind_click_dispatch(
	struct bind_window *window,
	vm_value target,
	vm_value event_value,
	int *canceled)
{
	struct click_activation activation;
	struct bind_window *owner;
	struct bind_event *event;
	struct dom_element *element;
	struct dom_node *node;
	int status;

	/* The element the click activates, if it is a click. */
	event = bind_event_of(event_value);
	node = bind_node_of(target);
	element = NULL;
	if (node != NULL && bind_event_is_mouse(event->interface) && vm_string_equal_ascii(event->type, "click"))
		element = click_target(node, event->bubbles, event->composed);

	/* Nothing to activate: only the dispatch. */
	if (element == NULL) {
		status = bind_dispatch(window, target, event_value, canceled);
		return status;
	}

	/* The activation runs in the window of the element's document. */
	owner = window;
	if (element->node.document->view != NULL)
		owner = element->node.document->view;

	/* The activation before, the dispatch, and the activation after. */
	status = click_begin(owner, &activation, element, node, event->composed);
	if (status != 0)
		return status;
	*canceled = 1;
	status = bind_dispatch(window, target, event_value, canceled);
	status = click_end(owner, &activation, *canceled, status);
	if (status != 0)
		return status;

	/* Succeeded: the event is dispatched and the element activated. */
	return 0;
}

/*
 * Finds the element a click at a node activates: the node, if it has an
 * activation of its own, or else, for a click that bubbles, its nearest
 * ancestor (in the path of the event) that has one.  NULL for none.
 */
static struct dom_element *
click_target(
	struct dom_node *node,
	int bubbles,
	int composed)
{
	struct dom_node *walk;

	for (walk = node; walk != NULL; walk = dom_event_parent(walk, node, composed)) {
		if (walk->type == DOM_ELEMENT && click_activates((struct dom_element *)walk))
			return (struct dom_element *)walk;
		if (!bubbles)
			break;
	}
	return NULL;
}

/* Tells whether an element has an activation of its own: an input, a button or a link. */
static int
click_activates(
	struct dom_element *element)
{
	if (click_html(element, DOM_TAG_INPUT) || click_html(element, DOM_TAG_BUTTON))
		return 1;
	return click_link(element);
}

/*
 * Starts an activation before the click's dispatch: notes the state, roots
 * the element and the radio it may uncheck, and changes a checkbox or radio.
 * On failure nothing stays rooted.
 */
static int
click_begin(
	struct bind_window *window,
	struct click_activation *activation,
	struct dom_element *element,
	struct dom_node *origin,
	int composed)
{
	unsigned index;
	int status;

	/* Snapshot native state before callbacks can change any member or ownership relation. */
	activation->element = element;
	activation->origin = origin;
	activation->composed = composed;
	activation->kind = click_kind(element);
	activation->checked = dom_control_checked(element);
	activation->indeterminate = 0;
	if (element->control != NULL)
		activation->indeterminate = element->control->indeterminate;
	activation->previous = NULL;
	if (activation->kind == DOM_CONTROL_RADIO)
		activation->previous = dom_input_checked_radio(element);

	/* Fixed root slots remain registered until every activation callback has completed. */
	activation->roots[0] = &element->node.cell;
	activation->roots[1] = NULL;
	if (activation->previous != NULL)
		activation->roots[1] = &activation->previous->node.cell;
	activation->roots[2] = NULL;
	activation->roots[3] = &origin->cell;
	for (index = 0; index < 4U; index++) {
		status = vm_heap_add_root(window->realm->heap, &activation->roots[index]);
		if (status != 0) {
			click_release(window, activation, index);
			return status;
		}
	}

	/* Checkbox listeners observe the flipped checkedness and cleared indeterminateness. */
	if (activation->kind == DOM_CONTROL_CHECKBOX) {
		status = dom_input_set_checked(element, !activation->checked, 1);
		if (status != 0) {
			click_release(window, activation, 4U);
			return status;
		}
		element->control->indeterminate = 0;
	} else if (activation->kind == DOM_CONTROL_RADIO) {
		status = dom_input_set_checked(element, 1, 1);
		if (status != 0) {
			click_release(window, activation, 4U);
			return status;
		}
	}

	/* Succeeded: the activation is ready for the dispatch. */
	return 0;
}

/*
 * Ends an activation after the click's dispatch, which ended with status:
 * a failed or canceled click restores the state; another notifies a
 * checkbox or radio, submits a submit button's form or follows the link.
 * The roots are released whatever happens.
 */
static int
click_end(
	struct bind_window *window,
	struct click_activation *activation,
	int canceled,
	int status)
{
	struct dom_element *element;
	int restored;
	int submitted;

	/* A failed or canceled dispatch restores the native state. */
	element = activation->element;
	if (status != 0 || canceled) {
		restored = click_restore(element, activation->previous, activation->checked, activation->indeterminate);
		if (status == 0)
			status = restored;
		click_release(window, activation, 4U);
		return status;
	}

	/* A checkbox or radio notifies its change. */
	status = click_notify(window, element, activation->checked, &activation->roots[2]);

	/* A submit button submits its form. */
	submitted = 0;
	if (status == 0)
		status = click_submit(window, element, &submitted);

	/* A link the click landed in is followed, unless a submit button with a form owner took the activation. */
	if (status == 0 && !submitted)
		status = click_follow(window, element, activation->origin, activation->composed, 0);

	/* The roots, released whatever happened. */
	click_release(window, activation, 4U);
	return status;
}

/* Releases the first count roots of an activation. */
static void
click_release(
	struct bind_window *window,
	struct click_activation *activation,
	unsigned count)
{
	unsigned index;

	for (index = 0; index < count; index++)
		vm_heap_remove_root(window->realm->heap, &activation->roots[index]);
}

/*
 * Follows the link that is a clicked element or its nearest ancestor in the path of the click (the one
 * of an event at origin).
 *
 * A click's activation behavior; an input's own activation is the only one it has.
 */
static int
click_follow(
	struct bind_window *window,
	struct dom_element *element,
	struct dom_node *origin,
	int composed,
	int user)
{
	struct dom_node *walk;
	int status;

	/* An input has its own activation. */
	if (click_html(element, DOM_TAG_INPUT))
		return 0;

	/* The nearest inclusive ancestor that is a link. */
	for (walk = &element->node; walk != NULL; walk = dom_event_parent(walk, origin, composed)) {
		if (walk->type == DOM_ELEMENT && click_link((struct dom_element *)walk))
			break;
	}

	/* No link: nothing to follow. */
	if (walk == NULL)
		return 0;

	/* The session history navigates. */
	status = bind_follow_hyperlink(window, (struct dom_element *)walk, user);
	if (status != 0)
		return status;

	/* Succeeded: the link is followed. */
	return 0;
}

/*
 * Follows the link that is a clicked element or its nearest ancestor (a click of the user is composed).
 */
int
bind_click_follow(
	struct bind_window *window,
	struct dom_element *element,
	int user)
{
	return click_follow(window, element, &element->node, 1, user);
}

/*
 * Finds the element a click of the user at a node activates (the click
 * bubbles and is composed): the node, or its nearest ancestor in the path
 * of the click that has an activation of its own.  NULL for none.
 */
struct dom_element *
bind_click_activator(
	struct dom_node *node)
{
	return click_target(node, 1, 1);
}

/*
 * Tells whether the link that is an element or its nearest ancestor names a
 * browsing context to open in: a target that is not empty and not _self.
 */
int
bind_click_targeted(
	struct dom_element *element)
{
	struct dom_node *walk;

	/* An input has its own activation. */
	if (click_html(element, DOM_TAG_INPUT))
		return 0;

	/* The nearest inclusive ancestor that is a link. */
	for (walk = &element->node; walk != NULL; walk = dom_event_parent(walk, &element->node, 1)) {
		if (walk->type == DOM_ELEMENT && click_link((struct dom_element *)walk))
			break;
	}
	if (walk == NULL)
		return 0;

	/* Its target, by the rules of its document. */
	return bind_target_named((struct dom_element *)walk, NULL);
}

/*
 * Tells whether the target an a, area or form element's activation names
 * (with a submitter's formtarget) is a browsing context to open in: one
 * that is not empty and not _self.
 */
int
bind_target_named(
	struct dom_element *element,
	struct dom_element *submitter)
{
	return click_target_kind(element, submitter) != CLICK_TARGET_NONE;
}

/*
 * Tells whether that target is the name of a frame: not empty, not one of
 * _self, _top, _parent and _blank (in any case), and not a name that is
 * _blank in effect.  In the page's own document _top and _parent are the
 * document itself, and _blank is it too, as there is no tab to open.
 */
int
bind_target_frame(
	struct dom_element *element,
	struct dom_element *submitter)
{
	return click_target_kind(element, submitter) == CLICK_TARGET_FRAME;
}

/* Classifies the target of an activation (CLICK_TARGET_*). */
static int
click_target_kind(
	struct dom_element *element,
	struct dom_element *submitter)
{
	struct vm_string *target;
	struct wb_buffer text;
	const char *chars;
	size_t first;
	size_t last;
	size_t index;
	size_t keyword;
	int kind;
	int blank;

	/* The target, without the ASCII white space around it; a name made _blank is a keyword. */
	target = bind_element_target(element, submitter, &blank);
	if (blank)
		return CLICK_TARGET_KEYWORD;
	if (target == NULL)
		return CLICK_TARGET_NONE;
	wb_buffer_init(&text);
	if (vm_string_to_utf8(target, &text) != 0) {
		wb_buffer_release(&text);
		return CLICK_TARGET_NONE;
	}
	chars = wb_buffer_string(&text);
	first = 0;
	last = text.length;
	while (first < last && click_space(chars[first]))
		first++;
	while (last > first && click_space(chars[last - 1U]))
		last--;

	/* Empty opens in the element's own context. */
	if (first == last) {
		wb_buffer_release(&text);
		return CLICK_TARGET_NONE;
	}

	/* _self (in any case) too; _top, _parent and _blank are keywords; any other name is a frame's. */
	kind = CLICK_TARGET_FRAME;
	for (keyword = 0; keyword < sizeof(click_keywords) / sizeof(click_keywords[0]); keyword++) {
		const char *word;
		size_t length;

		word = click_keywords[keyword].name;
		length = strlen(word);
		if (last - first != length)
			continue;
		for (index = 0; index < length; index++) {
			char c;

			c = chars[first + index];
			if (c >= 'A' && c <= 'Z')
				c = (char)(c - 'A' + 'a');
			if (c != word[index])
				break;
		}
		if (index == length) {
			kind = click_keywords[keyword].kind;
			break;
		}
	}
	wb_buffer_release(&text);
	return kind;
}

/*
 * Finds the target an element's activation names: a submitter's formtarget,
 * else the element's own target, and when that is absent or empty the
 * target of the first HTML base element of its document that has one.  A
 * name with a tab or a line break and a "<" is _blank (*blank is set).
 * NULL when nothing names one.  An element that is not HTML (SVG's a) has
 * only its own target.
 */
struct vm_string *
bind_element_target(
	struct dom_element *element,
	struct dom_element *submitter,
	int *blank)
{
	struct vm_string *target;

	/* The submitter's formtarget takes the place of the form's target. */
	*blank = 0;
	target = NULL;
	if (submitter != NULL)
		target = dom_attribute_ascii(submitter, "formtarget");
	if (target == NULL)
		target = dom_attribute_ascii(element, "target");
	if (element->ns != DOM_NS_HTML)
		return target;

	/* Absent or empty, the document's default target. */
	if (target == NULL || target->length == 0)
		target = click_base_target(element->node.document);

	/* A name that looks like the rest of a cut markup opens in a new context. */
	if (target != NULL && click_dangling(target))
		*blank = 1;
	return target;
}

/* The target of the first HTML base element of a document that has one (NULL for none). */
static struct vm_string *
click_base_target(
	struct dom_document *document)
{
	struct dom_node *walk;
	struct dom_element *element;
	struct vm_string *target;

	/* A document that never held a base has none. */
	if (document == NULL || document->base_generation == 0)
		return NULL;

	/* The first in tree order with a target attribute, even an empty one. */
	for (walk = bind_following(&document->node, &document->node);
	     walk != NULL;
	     walk = bind_following(walk, &document->node)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)walk;
		if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_BASE)
			continue;
		target = dom_attribute_ascii(element, "target");
		if (target != NULL)
			return target;
	}

	/* No base has one. */
	return NULL;
}

/* Tells whether a target holds an ASCII tab or line break and a "<". */
static int
click_dangling(
	const struct vm_string *target)
{
	size_t index;
	uint16_t unit;
	int space;
	int less;

	space = 0;
	less = 0;
	for (index = 0; index < target->length; index++) {
		unit = vm_string_at(target, index);
		if (unit == '\t' || unit == '\n' || unit == '\r')
			space = 1;
		else if (unit == '<')
			less = 1;
	}
	return space && less;
}

/* Tells whether a character is ASCII white space. */
static int
click_space(
	char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r';
}

/* Tells whether a form control is disabled, by its own disabled attribute or a disabled fieldset's (outside its first legend). */
int
bind_element_disabled(
	struct dom_element *element)
{
	return dom_element_disabled(element);
}

/* Tells whether an element is a hyperlink: an HTML a or area, or an SVG a. */
static int
click_link(
	struct dom_element *element)
{
	int html;
	int svg;

	/* The HTML links. */
	html = click_html(element, DOM_TAG_A) || click_html(element, DOM_TAG_AREA);
	if (html)
		return 1;

	/* SVG's a element. */
	svg = element->ns == DOM_NS_SVG && vm_string_equal_ascii(element->local_name, "a");
	if (svg)
		return 1;

	/* Anything else is not a link. */
	return 0;
}

/* Distinguishes actual HTML local names from folded XML tags or foreign namespaces. */
static int
click_html(
	const struct dom_element *element,
	int tag)
{
	const char *name;
	int same;

	/* Internal tag numbers alone cannot authorize native form-control behavior. */
	if (element->ns != DOM_NS_HTML || element->tag != tag)
		return 0;

	/* Verifies case-sensitive local identity rather than only the folded tag number. */
	name = dom_tag_name(tag);
	same = vm_string_equal_ascii(element->local_name, name);
	if (!same)
		return 0;

	/* Succeeded: the element has this exact HTML local identity. */
	return 1;
}

/* Selects checkbox/radio behavior from actual input identity and current content type. */
static int
click_kind(
	struct dom_element *element)
{
	int control;
	int kind;

	/* Script type expandos and uppercase XML input or button never acquire control activation. */
	control = click_html(element, DOM_TAG_INPUT) || click_html(element, DOM_TAG_BUTTON);
	if (!control)
		return DOM_CONTROL_NONE;

	/* Returns the genuine control kind for this current HTML input. */
	kind = dom_control_kind(element);

	/* Succeeded: the caller receives the current native input kind. */
	return kind;
}

/* Prepares and roots one event before native dispatch can invoke arbitrary callbacks. */
static int
click_event(
	struct bind_window *window,
	struct dom_element *element,
	const char *type,
	int interface,
	unsigned flags,
	struct vm_cell **root,
	int *canceled)
{
	struct bind_event *event;
	vm_value value;
	vm_value target;
	int status;

	/* The target wrapper is already retained by its explicitly rooted native node. */
	status = bind_event_prepare(window, &element->node, interface, type, flags, &value, &target, &event);
	if (status != 0)
		return status;

	/* The registered slot retains the prepared event across listener callbacks. */
	*root = vm_value_as_cell(value);

	/* Script click is untrusted; activation-generated input/change retain trusted defaults. */
	if (bind_event_is_mouse(interface)) {
		event->trusted = 0;
		event->view = vm_value_cell(window->realm->global);
		vm_heap_barrier(window->realm->heap, &event->cell, window->realm->global);
	}

	/* The root slot follows this event through every listener and dispatcher checkpoint. */
	status = bind_dispatch(window, target, value, canceled);
	if (status != 0)
		return status;

	/* Succeeded: every listener saw the retained actual event graph. */
	return 0;
}

/* Restores checkbox state or the retained radio only when it still belongs to the current group. */
static int
click_restore(
	struct dom_element *element,
	struct dom_element *previous,
	int checked,
	int indeterminate)
{
	int kind;
	int same;
	int status;

	/* Current type controls cancellation after a listener changes the input. */
	kind = click_kind(element);
	if (kind == DOM_CONTROL_CHECKBOX) {
		status = dom_input_set_checked(element, checked, 0);
		if (status != 0)
			return status;

		/* Restores indeterminateness after checkedness has been restored. */
		element->control->indeterminate = indeterminate;

		/* Succeeded: both checkbox state fields match the preactivation snapshot. */
		return 0;
	}

	/* Other current input types have no selected cancellation behavior in this increment. */
	if (kind != DOM_CONTROL_RADIO)
		return 0;

	/* Current ordinary group membership decides which radio can be restored. */
	same = dom_input_same_radio_group(element, previous);
	if (same) {
		status = dom_input_set_checked(previous, 1, 0);
		if (status != 0)
			return status;
	} else {
		status = dom_input_set_checked(element, 0, 0);
		if (status != 0)
			return status;
	}

	/* Restore uses current ordinary membership, retaining existing dirty flags. */
	return 0;
}

/* Emits native activation notifications only for a connected eligible current control. */
static int
click_notify(
	struct bind_window *window,
	struct dom_element *element,
	int old_checked,
	struct vm_cell **root)
{
	int connected;
	int kind;
	int checked;
	int canceled;
	int status;

	/* A type changed by click listeners can remove checkbox/radio activation behavior. */
	kind = click_kind(element);
	if (kind != DOM_CONTROL_CHECKBOX && kind != DOM_CONTROL_RADIO)
		return 0;

	/* An already selected or listener-unchecked radio produces no value-change notifications. */
	if (kind == DOM_CONTROL_RADIO) {
		checked = dom_control_checked(element);
		if (old_checked || !checked)
			return 0;
	}

	/* Detached and independent template trees can toggle but cannot emit activation notifications; a shadow tree of a document is connected. */
	connected = dom_is_connected(&element->node);
	if (!connected)
		return 0;

	/* Input precedes change; both bubble and neither can cancel completed activation; only input is composed. */
	status = click_event(window, element, "input", BIND_EVENT, BIND_EVENT_BUBBLES | BIND_EVENT_COMPOSED, root, &canceled);
	if (status != 0)
		return status;

	/* Delivers change only after input listeners finish successfully. */
	status = click_event(window, element, "change", BIND_EVENT, BIND_EVENT_BUBBLES, root, &canceled);
	if (status != 0)
		return status;

	/* Succeeded: connected current activation delivered input followed by change. */
	return 0;
}

/* Submits the form of a current actual input or button Submit button; sets activated when the button took the activation. */
static int
click_submit(
	struct bind_window *window,
	struct dom_element *element,
	int *activated)
{
	struct dom_element *form;
	int connected;
	int kind;
	int disabled;
	int canceled;
	int status;

	/* Current type and ordinary live owner are recomputed after every click listener. */
	*activated = 0;
	kind = click_kind(element);
	if (kind != DOM_CONTROL_SUBMIT)
		return 0;

	/* A listener can disable this nonmutable submit input before activation begins. */
	disabled = dom_element_disabled(element);
	if (disabled)
		return 0;

	/* Recomputes the submitter's live form owner after arbitrary click listeners. */
	form = dom_form_owner(element);
	if (form == NULL)
		return 0;

	/* Only a connected submitter (in a shadow tree or not) of an actual browsing document has submission events here. */
	connected = dom_is_connected(&element->node);
	if (!connected || element->node.document->view == NULL)
		return 0;

	/* The actual form guard and submitter graph remain retained through arbitrary submit callbacks. */
	*activated = 1;
	status = bind_submit_form(window, form, element, 0, &canceled);
	if (status != 0)
		return status;

	/* Succeeded: the submission was handed to the form's window, or canceled by a listener. */
	return 0;
}
