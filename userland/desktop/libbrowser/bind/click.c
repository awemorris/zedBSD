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
struct click_place;
static int click_event(struct bind_window *window, struct dom_element *element, const char *type, int interface, unsigned flags, int *canceled);
static struct dom_element *click_target(struct dom_node *node, int bubbles, int composed);
static int click_activates(struct dom_element *element, struct dom_node *origin, int composed);
static int click_input_activates(struct dom_element *element);
static int click_input_picker(struct dom_element *element);
static int click_element(struct vm_cover cover, struct bind_window *window, struct dom_element *element, const struct click_place *place);
static struct dom_element *click_label_control(struct dom_element *label, struct dom_node *origin, int composed);
static int click_interactive(struct dom_element *element);
static struct dom_element *click_summary_details(struct dom_element *summary, struct dom_node *origin);
static int click_label(struct bind_window *window, struct dom_element *label, struct dom_node *origin, int composed, const struct click_place *place);
static int click_summary(struct bind_window *window, struct dom_element *summary, struct dom_node *origin);
static int click_toggle(struct bind_window *window, struct dom_element *details);
static int click_begin(struct bind_window *window, struct click_activation *activation, struct dom_element *element, struct dom_node *origin, int composed);
static int click_follow(struct bind_window *window, struct dom_element *element, struct dom_node *origin, int composed, int user);
static int click_end(struct bind_window *window, struct click_activation *activation, int canceled, int status);
static void click_release(struct bind_window *window, struct click_activation *activation, unsigned count);
static int click_restore(struct dom_element *element, struct dom_element *previous, int checked, int indeterminate);
static int click_submit(struct bind_window *window, struct dom_element *element, int user, int *activated);
static int click_picker(struct bind_window *window, struct dom_element *element);
static int click_link(struct dom_element *element);
static int click_space(char c);
static struct vm_string *click_base_target(struct dom_document *document);
static int click_dangling(const struct vm_string *target);
static int click_target_kind(struct dom_element *element, struct dom_element *submitter);
static int click_notify(struct bind_window *window, struct dom_element *element, int old_checked, int user);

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

/* What a click that stands for another (a label's) takes from it: its trust and its place, in the event's units (scaled) or the page's. */
struct click_place {
	int trusted;
	/* Whether the click takes no focus to the control. */
	int unfocused;
	int scaled;
	struct bind_mouse mouse;
	double screen_x;
	double screen_y;
};

/* What an activation keeps from the collector: its element, the radio before, the click's node, and the realm of the window it runs in. */
#define CLICK_ROOTS		4U

/* One click's activation: its target, the radio it may uncheck, and the state a cancellation restores. */
struct click_activation {
	struct dom_element *element;
	struct dom_element *previous;
	struct dom_node *origin;
	struct click_place place;
	struct vm_cell *roots[CLICK_ROOTS];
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
	return bind_click_covered(VM_COVER_NONE, window, element);
}

int
bind_click_covered(
	struct vm_cover cover,
	struct bind_window *window,
	struct dom_element *element)
{
	return click_element(cover, window, element, NULL);
}

/*
 * Clicks an element with its activation around the dispatch: for a script (place NULL), an untrusted
 * click with no place; for a click it stands for (a label's), one as trusted as that one, at its place.
 */
static int
click_element(
	struct vm_cover cover,
	struct bind_window *window,
	struct dom_element *element,
	const struct click_place *place)
{
	struct vm_heap *heap;
	struct bind_event *event;
	struct vm_cell *roots[2];
	vm_value value;
	vm_value target;
	vm_value kept_realm;
	int disabled;
	int canceled;
	size_t mark;
	int status;

	/* A disabled built-in or an already executing click has no script-visible side effect. */
	disabled = dom_element_disabled(element);
	if (disabled || element->click_in_progress)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &target);
	vm_pin_local(heap, &value);
	vm_pin_local(heap, &kept_realm);
	if (window->realm->managed)
		vm_keep(&kept_realm, window->realm);

	/* The click event, rooted with the element until its dispatch ends. */
	status = bind_event_prepare(window, &element->node, BIND_POINTER_EVENT, "click", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, &value, &target, &event);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	bind_event_set_pointer(event, NULL);
	roots[0] = &element->node.cell;
	roots[1] = vm_value_as_cell(value);
	status = vm_heap_add_root(heap, &roots[0]);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	status = vm_heap_add_root(heap, &roots[1]);
	if (status != 0) {
		vm_heap_remove_root(heap, &roots[0]);
		return vm_pin_return(heap, mark, status);
	}

	/* A script's click is untrusted and has no place; one that stands for another is as trusted as it, at its place. */
	event->trusted = 0;
	if (place != NULL && place->scaled) {
		event->mouse = place->mouse;
		event->screen_x = place->screen_x;
		event->screen_y = place->screen_y;
	} else if (place != NULL) {
		bind_event_set_mouse(window, event, &place->mouse);
	}
	if (place != NULL) {
		event->trusted = place->trusted;
		event->detail = vm_value_int32(place->mouse.detail);
	}

	/* The guard covers click, cancellation and the activation's listeners. */
	element->click_in_progress = 1;
	status = bind_click_dispatch_covered(cover, window, target, value, &canceled);
	element->click_in_progress = 0;
	vm_heap_remove_root(heap, &roots[1]);
	vm_heap_remove_root(heap, &roots[0]);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the click is dispatched and its activation done. */
	return vm_pin_return(heap, mark, 0);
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
	return bind_click_dispatch_covered(VM_COVER_NONE, window, target, event_value, canceled);
}

int
bind_click_dispatch_covered(
	struct vm_cover cover,
	struct bind_window *window,
	vm_value target,
	vm_value event_value,
	int *canceled)
{
	struct click_activation activation;
	struct vm_heap *heap;
	struct bind_window *owner;
	struct bind_event *event;
	struct dom_element *element;
	struct dom_node *node;
	vm_value kept_realm;
	size_t mark;
	int status;

	/* The element the click activates, if it is a click. */
	event = bind_event_of(event_value);
	node = bind_node_of(target);
	element = NULL;
	if (node != NULL && bind_event_is_mouse(event->interface) && vm_string_equal_ascii(event->type, "click"))
		element = click_target(node, event->bubbles, event->composed);

	/* Nothing to activate: only the dispatch, passing the caller's cover through. */
	if (element == NULL) {
		status = bind_dispatch_covered(cover, window, target, event_value, canceled);
		return status;
	}

	/* The activation runs in the window of the element's document. */
	owner = window;
	if (element->node.document->view != NULL)
		owner = element->node.document->view;

	/* Keeps in slots what is read after a call that may collect. */
	heap = node->document->heap;
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &event_value);
	vm_pin_argument(heap, &target);
	vm_pin_local(heap, &kept_realm);
	if (window->realm->managed)
		vm_keep(&kept_realm, window->realm);

	/* The activation before, the dispatch, and the activation after. */
	status = click_begin(owner, &activation, element, node, event->composed);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	activation.place.trusted = event->trusted;
	activation.place.unfocused = 0;
	activation.place.scaled = 1;
	activation.place.mouse = event->mouse;
	activation.place.screen_x = event->screen_x;
	activation.place.screen_y = event->screen_y;
	*canceled = 1;
	status = bind_dispatch_covered(cover, window, target, event_value, canceled);
	status = click_end(owner, &activation, *canceled, status);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the event is dispatched and the element activated. */
	return vm_pin_return(heap, mark, 0);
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
		if (walk->type == DOM_ELEMENT && click_activates((struct dom_element *)walk, node, composed))
			return (struct dom_element *)walk;
		if (!bubbles)
			break;
	}
	return NULL;
}

/*
 * Tells whether an element has an activation of its own for a click at origin: an input that takes it, a
 * button, a link, a label that clicks its labeled control for it, or the summary of a details that opens or
 * closes it.
 */
static int
click_activates(
	struct dom_element *element,
	struct dom_node *origin,
	int composed)
{
	if (click_html(element, DOM_TAG_INPUT))
		return click_input_activates(element);
	if (click_html(element, DOM_TAG_BUTTON))
		return 1;
	if (click_html(element, DOM_TAG_LABEL))
		return click_label_control(element, origin, composed) != NULL;
	if (click_html(element, DOM_TAG_SUMMARY))
		return click_summary_details(element, origin) != NULL;
	return click_link(element);
}

/*
 * Tells whether an input takes a click's activation, which then follows no link around it: a checkbox, a
 * radio button, a file or color input, or a submit, image or reset button with a form owner.  A field, a plain
 * button and a submit button outside a form leave the click to the link they are in.
 */
static int
click_input_activates(
	struct dom_element *element)
{
	int kind;

	kind = click_kind(element);
	if (kind == DOM_CONTROL_CHECKBOX || kind == DOM_CONTROL_RADIO)
		return 1;
	if (kind == DOM_CONTROL_SUBMIT || kind == DOM_CONTROL_RESET)
		return dom_form_owner(element) != NULL;
	return click_input_picker(element);
}

/* Tells whether an input's type (in any case) is file or color, whose activation is to show a picker. */
static int
click_input_picker(
	struct dom_element *element)
{
	static const char *const names[] = {"file", "color", NULL};
	struct vm_string *type;
	const char *name;
	uint16_t character;
	size_t index;
	size_t at;

	type = dom_attribute_ascii(element, "type");
	if (type == NULL)
		return 0;
	for (index = 0; names[index] != NULL; index++) {
		name = names[index];
		for (at = 0; name[at] != '\0' && at < type->length; at++) {
			character = vm_string_at(type, at);
			if (character >= 'A' && character <= 'Z')
				character = (uint16_t)(character - 'A' + 'a');
			if (character != (uint16_t)(unsigned char)name[at])
				break;
		}
		if (name[at] == '\0' && at == type->length)
			return 1;
	}
	return 0;
}

/*
 * Finds the labeled control a label clicks for a click at origin: none when it has none, when the click is
 * in the control, or in interactive content inside the label (a link, a field, another label, and so on).
 * A disabled control is found: the label takes the click, which then does nothing.
 */
static struct dom_element *
click_label_control(
	struct dom_element *label,
	struct dom_node *origin,
	int composed)
{
	struct dom_element *control;
	struct dom_node *walk;
	int inside;

	control = dom_label_control(label);
	if (control == NULL)
		return NULL;
	inside = 1;
	for (walk = origin; walk != NULL; walk = dom_event_parent(walk, origin, composed)) {
		if (walk == &control->node)
			return NULL;
		if (walk == &label->node)
			inside = 0;
		if (inside && walk->type == DOM_ELEMENT && click_interactive((struct dom_element *)walk))
			return NULL;
	}
	return control;
}

/* Tells whether an element is interactive content, which keeps a click from the label around it. */
static int
click_interactive(
	struct dom_element *element)
{
	if (click_html(element, DOM_TAG_A))
		return dom_attribute_ascii(element, "href") != NULL;
	if (click_html(element, DOM_TAG_AUDIO) || click_html(element, DOM_TAG_VIDEO))
		return dom_attribute_ascii(element, "controls") != NULL;
	if (click_html(element, DOM_TAG_IMG) || click_html(element, DOM_TAG_OBJECT))
		return dom_attribute_ascii(element, "usemap") != NULL;
	if (click_html(element, DOM_TAG_INPUT))
		return click_kind(element) != DOM_CONTROL_HIDDEN;
	return click_html(element, DOM_TAG_BUTTON) || click_html(element, DOM_TAG_DETAILS) || click_html(element, DOM_TAG_EMBED) ||
	    click_html(element, DOM_TAG_IFRAME) || click_html(element, DOM_TAG_LABEL) || click_html(element, DOM_TAG_SELECT) ||
	    click_html(element, DOM_TAG_TEXTAREA);
}

/* Finds the details a summary opens or closes for a click at origin: its parent, when it is that details' first summary and the click is not at a form control. */
static struct dom_element *
click_summary_details(
	struct dom_element *summary,
	struct dom_node *origin)
{
	struct dom_element *details;
	struct dom_element *at;
	struct dom_node *child;

	/* A click at a form control inside does not toggle. */
	if (origin->type == DOM_ELEMENT) {
		at = (struct dom_element *)origin;
		if (click_html(at, DOM_TAG_INPUT) || click_html(at, DOM_TAG_BUTTON) || click_html(at, DOM_TAG_SELECT) ||
		    click_html(at, DOM_TAG_TEXTAREA) || click_html(at, DOM_TAG_FIELDSET) || click_html(at, DOM_TAG_OUTPUT) ||
		    click_html(at, DOM_TAG_OBJECT))
			return NULL;
	}

	/* An HTML details parent, whose first summary child it is. */
	if (summary->node.parent == NULL || summary->node.parent->type != DOM_ELEMENT)
		return NULL;
	details = (struct dom_element *)summary->node.parent;
	if (!click_html(details, DOM_TAG_DETAILS))
		return NULL;
	for (child = details->node.first_child; child != NULL; child = child->next) {
		if (child->type == DOM_ELEMENT && click_html((struct dom_element *)child, DOM_TAG_SUMMARY))
			break;
	}
	if (child != &summary->node)
		return NULL;
	return details;
}

/*
 * A label's activation for a click at origin: its labeled control takes the focus and a click like that
 * one (place).  Nothing for a label that no longer has one for it.
 */
static int
click_label(
	struct bind_window *window,
	struct dom_element *label,
	struct dom_node *origin,
	int composed,
	const struct click_place *place)
{
	struct dom_element *control;
	int focuses;
	int how;
	int status;

	/* The control, held while the focus's listeners and the click's run. */
	control = click_label_control(label, origin, composed);
	if (control == NULL)
		return 0;
	status = vm_heap_add_root(window->realm->heap, (struct vm_cell **)&control);
	if (status != 0)
		return status;

	/* A click of the user (a press of the mouse) focuses the control as the mouse does; label.click() as a script's focus(). */
	how = BIND_FOCUS_SCRIPT;
	if (place != NULL && place->trusted)
		how = BIND_FOCUS_MOUSE;

	/* The focus, which the page keeps (nothing for a control that cannot take it), then the click. */
	status = 0;
	focuses = window->host.focus != NULL && control->node.document == window->document;
	if (place != NULL && place->unfocused)
		focuses = 0;
	if (focuses)
		status = window->host.focus(window->host.context, control, how);
	if (status == 0)
		status = click_element(VM_COVER_NONE, window, control, place);
	vm_heap_remove_root(window->realm->heap, (struct vm_cell **)&control);
	return status;
}

/* A summary's activation for a click at origin: its details opens or closes, and a toggle event follows. */
static int
click_summary(
	struct bind_window *window,
	struct dom_element *summary,
	struct dom_node *origin)
{
	struct dom_element *details;

	details = click_summary_details(summary, origin);
	if (details == NULL)
		return 0;
	return click_toggle(window, details);
}

/*
 * The activation of the summary a details shows in place of a summary child it lacks, for a click of the user there
 * (fired and not canceled): the details opens or closes, unless the click's listeners gave it a summary.
 */
int
bind_click_made_summary(
	struct bind_window *window,
	struct dom_element *details)
{
	struct dom_node *child;

	if (!click_html(details, DOM_TAG_DETAILS))
		return 0;
	for (child = details->node.first_child; child != NULL; child = child->next) {
		if (child->type == DOM_ELEMENT && click_html((struct dom_element *)child, DOM_TAG_SUMMARY))
			return 0;
	}
	if (details->node.document->view != NULL)
		window = details->node.document->view;
	return click_toggle(window, details);
}

/* Opens a details that is closed, closes one that is open, and queues its toggle event. */
static int
click_toggle(
	struct bind_window *window,
	struct dom_element *details)
{
	struct vm_string *name;
	struct vm_string *value;
	int status;

	/* The details and the attribute's name, held while the attribute changes. */
	status = vm_heap_add_root(window->realm->heap, (struct vm_cell **)&details);
	if (status != 0)
		return status;
	name = vm_atom_from_ascii(window->realm->heap, "open");
	status = name == NULL ? ENOMEM : vm_heap_add_root(window->realm->heap, (struct vm_cell **)&name);
	if (status != 0) {
		vm_heap_remove_root(window->realm->heap, (struct vm_cell **)&details);
		return status;
	}

	/* Open closes, closed opens. */
	if (dom_attribute_ascii(details, "open") != NULL) {
		status = dom_element_remove_attribute(details, name);
	} else {
		value = vm_string_fixed_utf8(window->realm->heap, "", 0U);
		if (value == NULL) {
			status = ENOMEM;
		} else {
			status = dom_element_set_attribute(details, name, value);
		}
	}
	if (status == 0)
		status = bind_details_queue_toggle(window, details);
	vm_heap_remove_root(window->realm->heap, (struct vm_cell **)&name);
	vm_heap_remove_root(window->realm->heap, (struct vm_cell **)&details);
	return status;
}

/*
 * Carries out, for a click of the user at an element (fired and not canceled, at the place mouse gives), the
 * activation of the label or summary that is the nearest element around it with one of its own: the label
 * clicks its labeled control, the summary opens or closes its details.  selected says the click's press selected
 * text there: the label then leaves the control alone, or clicks it without the focus when the click is the second
 * of a double click or a later one.  *handled says one took the click, which then follows no link.
 */
int
bind_click_activate(
	struct bind_window *window,
	struct dom_element *element,
	const struct bind_mouse *mouse,
	int selected,
	int *handled)
{
	struct dom_element *found;
	struct bind_window *owner;
	struct click_place place;

	/* The nearest element with an activation of its own, when it is a label or a summary. */
	*handled = 0;
	found = click_target(&element->node, 1, 1);
	if (found == NULL || (!click_html(found, DOM_TAG_LABEL) && !click_html(found, DOM_TAG_SUMMARY)))
		return 0;
	*handled = 1;

	/* It runs in the window of its document. */
	owner = window;
	if (found->node.document->view != NULL)
		owner = found->node.document->view;
	if (click_html(found, DOM_TAG_LABEL)) {
		memset(&place, 0, sizeof(place));
		place.trusted = 1;
		place.mouse = *mouse;

		/* A press that selected text was for the text; a double click's clicks the control, which takes no focus from the word. */
		if (selected && mouse->detail <= 1)
			return 0;
		place.unfocused = selected;
		return click_label(owner, found, &element->node, 1, &place);
	}
	return click_summary(owner, found, &element->node);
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
	activation->roots[2] = &origin->cell;

	/* The window is freed with a managed realm, which a listener can cut off from the element and its document. */
	activation->roots[3] = NULL;
	if (window->realm->managed)
		activation->roots[3] = &window->realm->cell;

	for (index = 0; index < CLICK_ROOTS; index++) {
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
			click_release(window, activation, CLICK_ROOTS);
			return status;
		}
		element->control->indeterminate = 0;
	} else if (activation->kind == DOM_CONTROL_RADIO) {
		status = dom_input_set_checked(element, 1, 1);
		if (status != 0) {
			click_release(window, activation, CLICK_ROOTS);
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
		click_release(window, activation, CLICK_ROOTS);
		return status;
	}

	/* A label clicks its control; a summary opens or closes its details. */
	if (click_html(element, DOM_TAG_LABEL) || click_html(element, DOM_TAG_SUMMARY)) {
		if (click_html(element, DOM_TAG_LABEL))
			status = click_label(window, element, activation->origin, activation->composed, &activation->place);
		else
			status = click_summary(window, element, activation->origin);
		click_release(window, activation, CLICK_ROOTS);
		return status;
	}

	/* A checkbox or radio notifies its change. */
	status = click_notify(window, element, activation->checked, activation->place.trusted);

	/* A submit button submits its form, a reset button resets it.  A trusted click (a label's for the user's) is the user's: the submission or the link followed says so. */
	submitted = 0;
	if (status == 0)
		status = click_submit(window, element, activation->place.trusted, &submitted);

	/* A file or a color input shows its picker. */
	if (status == 0)
		status = click_picker(window, element);

	/* A link the click landed in is followed, unless a submit or reset button with a form owner took the activation. */
	if (status == 0 && !submitted)
		status = click_follow(window, element, activation->origin, activation->composed, activation->place.trusted);

	/* The roots, released whatever happened. */
	click_release(window, activation, CLICK_ROOTS);
	return status;
}

/* Opens the picker of an HTML input of type file or color (host.open_picker), for the person's action; any other element does nothing. */
static int
click_picker(
	struct bind_window *window,
	struct dom_element *element)
{
	int input;
	int type;
	int acted;
	int status;

	/* Only a file or a color input, and only where the host has pickers. */
	input = click_html(element, DOM_TAG_INPUT);
	if (!input)
		return 0;
	type = dom_input_type(element);
	if ((type != DOM_INPUT_FILE && type != DOM_INPUT_COLOR) || window->host.open_picker == NULL)
		return 0;

	/* A color input's opens only for the person's action, which it uses up; the page checks a file input's. */
	if (type == DOM_INPUT_COLOR) {
		acted = bind_window_activation_take(window, 1);
		if (!acted)
			return 0;
	}

	/* The page opens it, or asks the program. */
	status = window->host.open_picker(window->host.context, element);
	if (status != 0)
		return status;

	/* Succeeded: the picker is open, or the chooser asked. */
	return 0;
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
 * A click's activation behavior; an input that takes the click (click_input_activates) follows no link.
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

	/* An input that takes the click follows no link. */
	if (click_html(element, DOM_TAG_INPUT) && click_input_activates(element))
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
 * Changes the checkbox or radio button a click of the user activates before the click is dispatched (a checkbox
 * flips and loses its indeterminateness, a radio button is checked), noting in state what a cancellation restores;
 * another element changes nothing (state->element NULL).
 */
int
bind_click_pre_activate(
	struct bind_click_state *state,
	struct dom_element *element)
{
	int kind;
	int status;

	/* Only a checkbox or a radio button changes before the listeners. */
	state->element = NULL;
	state->previous = NULL;
	state->checked = 0;
	state->indeterminate = 0;
	kind = click_kind(element);
	if (kind != DOM_CONTROL_CHECKBOX && kind != DOM_CONTROL_RADIO)
		return 0;

	/* The state before, which a cancellation restores. */
	state->checked = dom_control_checked(element);
	if (element->control != NULL)
		state->indeterminate = element->control->indeterminate;
	if (kind == DOM_CONTROL_RADIO)
		state->previous = dom_input_checked_radio(element);

	/* The change the listeners see. */
	if (kind == DOM_CONTROL_CHECKBOX) {
		status = dom_input_set_checked(element, !state->checked, 1);
		if (status != 0)
			return status;
		element->control->indeterminate = 0;
	} else {
		status = dom_input_set_checked(element, 1, 1);
		if (status != 0)
			return status;
	}
	state->element = element;

	/* Succeeded: the control changed before the dispatch. */
	return 0;
}

/*
 * Ends what bind_click_pre_activate began, after the click's dispatch: a canceled click restores the state; another
 * fires input and change at a checkbox or radio button that changed and is still in its document.
 */
int
bind_click_post_activate(
	struct bind_window *window,
	struct bind_click_state *state,
	int canceled)
{
	int status;

	/* Nothing changed before the dispatch. */
	if (state->element == NULL)
		return 0;

	/* A canceled click restores the state before it. */
	if (canceled)
		return click_restore(state->element, state->previous, state->checked, state->indeterminate);

	/* The notifications, in the window of the element's document. */
	if (state->element->node.document->view != NULL)
		window = state->element->node.document->view;
	status = click_notify(window, state->element, state->checked, 1);
	if (status != 0)
		return status;

	/* Succeeded: activation notifications are delivered. */
	return 0;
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

	/* An input that takes the click follows no link. */
	if (click_html(element, DOM_TAG_INPUT) && click_input_activates(element))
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

/* Tells whether an element is a hyperlink: an HTML a or area with an href, or an SVG a with an href or an xlink:href. */
static int
click_link(
	struct dom_element *element)
{
	const struct dom_attribute *attribute;
	size_t index;
	int matches;

	/* The HTML links; one without an href leaves the click to what it is in. */
	matches = click_html(element, DOM_TAG_A) || click_html(element, DOM_TAG_AREA);
	if (matches)
		return dom_attribute_ascii(element, "href") != NULL;

	/* SVG's a element; nothing else is a link. */
	matches = element->ns == DOM_NS_SVG && vm_string_equal_ascii(element->local_name, "a");
	if (!matches)
		return 0;

	/* Its href, of no namespace or of XLink's. */
	for (index = 0; index < element->attribute_count; index++) {
		attribute = &element->attributes[index];
		if (attribute->ns != DOM_NS_NONE && attribute->ns != DOM_NS_XLINK)
			continue;

		/* The one that names where the link goes. */
		matches = vm_string_equal_ascii(attribute->name, "href");
		if (matches)
			return 1;
	}

	/* It names nothing to go to. */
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

/* Prepares and pins one event before native dispatch can invoke arbitrary callbacks. */
static int
click_event(
	struct bind_window *window,
	struct dom_element *element,
	const char *type,
	int interface,
	unsigned flags,
	int *canceled)
{
	struct bind_event *event;
	vm_value value;
	vm_value target;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &target);
	vm_pin_local(window->realm->heap, &value);

	/* The target wrapper is already retained by its explicitly rooted native node. */
	status = bind_event_prepare(window, &element->node, interface, type, flags, &value, &target, &event);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Script click is untrusted; activation-generated input/change retain trusted defaults. */
	if (bind_event_is_mouse(interface)) {
		event->trusted = 0;
		event->view = vm_value_cell(window->realm->global);
		vm_heap_barrier(window->realm->heap, &event->cell, window->realm->global);
	}

	/* The pinned value follows this event through every listener and dispatcher checkpoint. */
	status = bind_dispatch(window, target, value, canceled);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: every listener saw the retained actual event graph. */
	return vm_pin_return(window->realm->heap, mark, 0);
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

/* Emits native activation notifications only for a connected eligible current control (user: the user's click made the change). */
static int
click_notify(
	struct bind_window *window,
	struct dom_element *element,
	int old_checked,
	int user)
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
	status = click_event(window, element, "input", BIND_EVENT, BIND_EVENT_BUBBLES | BIND_EVENT_COMPOSED, &canceled);
	if (status != 0)
		return status;

	/* The user's change is an interaction with the control (:user-valid, :user-invalid), which the change listeners see. */
	if (user)
		dom_control_set_user_validity(element, 1);

	/* Delivers change only after input listeners finish successfully. */
	status = click_event(window, element, "change", BIND_EVENT, BIND_EVENT_BUBBLES, &canceled);
	if (status != 0)
		return status;

	/* Succeeded: connected current activation delivered input followed by change. */
	return 0;
}

/* Submits the form of a current actual input or button Submit button, or resets that of a Reset button (user: the user started it); sets activated when the button took the activation. */
static int
click_submit(
	struct bind_window *window,
	struct dom_element *element,
	int user,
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
	if (kind != DOM_CONTROL_SUBMIT && kind != DOM_CONTROL_RESET)
		return 0;

	/* A listener can disable this nonmutable submit input before activation begins. */
	disabled = dom_element_disabled(element);
	if (disabled)
		return 0;

	/* Recomputes the submitter's live form owner after arbitrary click listeners. */
	form = dom_form_owner(element);
	if (form == NULL)
		return 0;

	/* A reset button resets its form, wherever the form is. */
	if (kind == DOM_CONTROL_RESET) {
		*activated = 1;
		return bind_reset_form(window, form, &canceled);
	}

	/* Only a connected submitter (in a shadow tree or not) of an actual browsing document has submission events here. */
	connected = dom_is_connected(&element->node);
	if (!connected || element->node.document->view == NULL)
		return 0;

	/* The actual form guard and submitter graph remain retained through arbitrary submit callbacks. */
	*activated = 1;
	status = bind_submit_form(window, form, element, user, &canceled);
	if (status != 0)
		return status;

	/* Succeeded: the submission was handed to the form's window, or canceled by a listener. */
	return 0;
}
