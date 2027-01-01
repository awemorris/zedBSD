/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Ordinary-tree form ownership follows current ancestry, IDs and explicit form attributes. */

#include "dom/dom.h"
#include "base/encoding.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int form_html(const struct dom_element *element, int tag);
static struct dom_node *form_root(struct dom_node *node);
static struct dom_node *form_next(struct dom_node *node, struct dom_node *root);
static int form_image(const struct dom_element *element);
static struct dom_element *form_numbered(struct dom_node *root, uint32_t number);
static int form_html_node(const struct dom_node *node, int tag);
static void form_past_remove(struct dom_past_names *names, size_t index);
static struct dom_past_names *form_past_names(struct dom_element *form);
static int form_edit_state(const struct dom_element *element);
static int form_edit_designed(const struct dom_element *element);
static int form_equal_folded(const struct vm_string *string, const char *ascii);
static int form_reset_control(struct dom_element *element);
static int form_user_judged(const struct dom_element *element);

/* The most units of a label of accept-charset that is looked at; a longer one names no encoding. */
#define FORM_LABEL_MAX	64U

/* What an element's contenteditable says of it: nothing of its own, editable, or not editable. */
#define FORM_EDIT_INHERIT	0
#define FORM_EDIT_ON		1
#define FORM_EDIT_OFF		2

/*
 * Returns the encoding a form is submitted in.
 *
 * It is the first label of the form's accept-charset (separated by ASCII
 * white space and commas) that names an encoding, else the encoding of the
 * form's document; replacement and UTF-16 are UTF-8.  This is the HTML
 * Standard's "pick an encoding for the form".
 */
int
dom_form_encoding(
	const struct dom_element *form)
{
	struct vm_string *label;
	uint16_t token[FORM_LABEL_MAX];
	size_t index;
	size_t length;
	uint16_t unit;
	int encoding;

	/* The labels of accept-charset, in order. */
	label = dom_attribute_ascii(form, "accept-charset");
	length = 0;
	for (index = 0; label != NULL && index <= label->length; index++) {
		unit = 0;
		if (index < label->length)
			unit = vm_string_at(label, index);

		/* A label ends at white space, a comma or the end of the value. */
		if (index == label->length || unit == ' ' || unit == '\t' || unit == '\n' || unit == '\f' || unit == '\r' || unit == ',') {
			encoding = WB_ENCODING_NONE;
			if (length != 0 && length <= FORM_LABEL_MAX)
				encoding = wb_encoding_from_label(token, length);
			if (encoding != WB_ENCODING_NONE)
				return wb_encoding_output(encoding);
			length = 0;
			continue;
		}

		/* A label too long to name an encoding is counted but not kept. */
		if (length < FORM_LABEL_MAX)
			token[length] = unit;
		length++;
	}

	/* The document's encoding. */
	encoding = WB_ENCODING_UTF_8;
	if (form->node.document != NULL)
		encoding = form->node.document->character_set;
	return wb_encoding_output(encoding);
}

/*
 * Classifies built-in listed controls by actual namespace and exact local name.
 */
int
dom_form_listed(
	const struct dom_element *element)
{
	int listed;

	/* A NULL optional control never supplies a form-associated category. */
	if (element == NULL)
		return 0;

	/* A form-associated custom element is a listed control whatever its name is. */
	if ((element->node.flags & DOM_NODE_FORM_CUSTOM) != 0U)
		return 1;

	/* Each built-in listed tag must also carry its exact HTML namespace local name. */
	switch (element->tag) {
	case DOM_TAG_BUTTON:
	case DOM_TAG_FIELDSET:
	case DOM_TAG_INPUT:
	case DOM_TAG_OBJECT:
	case DOM_TAG_OUTPUT:
	case DOM_TAG_SELECT:
	case DOM_TAG_TEXTAREA:
		listed = form_html(element, element->tag);
		if (!listed)
			return 0;

		/* Succeeded: this built-in is listed independently of disabled/name/type state. */
		return 1;
	default:
		break;
	}

	/* Refuses ordinary elements, images, legacy tags and custom elements that are not form-associated. */
	return 0;
}

/*
 * Classifies form.elements members, retaining listed controls except image inputs.
 */
int
dom_form_control_member(
	const struct dom_element *element)
{
	int listed;
	int image;

	/* Hidden, disabled, unnamed and fieldset controls remain listed members. */
	listed = dom_form_listed(element);
	if (!listed)
		return 0;

	/* Image inputs are listed but excluded from the historical form.elements collection. */
	image = form_image(element);
	if (image)
		return 0;

	/* Succeeded: this listed built-in can occur in its owning form's controls collection. */
	return 1;
}

/*
 * Resolves a control's form. Connected listed controls honor the first matching
 * ID for their form attribute; otherwise the nearest actual HTML form ancestor
 * owns them, and without one the form the parser gave them. No state is cached.
 */
struct dom_element *
dom_form_owner(
	const struct dom_element *element)
{
	struct dom_node *node;
	struct dom_node *root;
	struct dom_element *candidate;
	struct vm_string *reference;
	struct vm_string *id;
	int listed;
	int associated;
	int same;
	int actual;
	int connected;

	/* Only listed built-ins and historical images participate in this scoped model. */
	if (element == NULL)
		return NULL;

	/* Determine form association from native categories rather than script properties. */
	listed = dom_form_listed(element);
	associated = listed;
	if (!associated)
		associated = form_html(element, DOM_TAG_IMG);

	/* Ordinary elements have no form owner even when nested inside a form. */
	if (!associated)
		return NULL;

	/* The element's own tree (a shadow tree ends at its shadow root) is searched for the ID. */
	root = form_root((struct dom_node *)&element->node);
	connected = dom_is_connected(&element->node);
	reference = NULL;

	/* Only listed controls honor an explicit form attribute. */
	if (listed)
		reference = dom_attribute_ascii(element, "form");

	/* Resolve a connected explicit reference without falling back to ancestry. */
	if (reference != NULL && connected) {
		/* An empty explicit attribute has no matching nonempty ID and never falls back. */
		if (reference->length == 0)
			return NULL;

		/* The first matching ID wins even when it belongs to a non-form or foreign node. */
		node = root;
		while (node != NULL) {
			/* Only elements can supply the first matching ID in tree order. */
			if (node->type == DOM_ELEMENT) {
				candidate = (struct dom_element *)node;
				id = dom_attribute_ascii(candidate, "id");

				/* Empty or absent IDs cannot match the nonempty explicit reference. */
				if (id != NULL && id->length != 0) {
					same = vm_string_equal(id, reference);
					if (same) {
						actual = form_html(candidate, DOM_TAG_FORM);
						if (!actual)
							return NULL;

						/* Succeeded: this first matching ID denotes an actual HTML form. */
						return candidate;
					}
				}
			}

			/* Tree order ignores template content because it is not a descendant subtree. */
			node = form_next(node, root);
		}

		/* A connected explicit attribute that misses never delegates to ancestry. */
		return NULL;
	}

	/* Detached explicit references and nonlisted images use ordinary live ancestry. */
	for (node = element->node.parent;
	     node != NULL;
	     node = node->parent) {
		/* Non-element ancestors cannot supply an HTML form identity. */
		if (node->type != DOM_ELEMENT)
			continue;

		/* Return the nearest actual HTML form rather than a folded-tag lookalike. */
		candidate = (struct dom_element *)node;
		actual = form_html(candidate, DOM_TAG_FORM);
		if (actual)
			return candidate;
	}

	/* The form the parser gave the control, when it is still in the control's tree. */
	if (element->parser_form != 0U) {
		candidate = form_numbered(root, element->parser_form);
		return candidate;
	}

	/* Exhausted: no actual form ancestor currently owns this associated built-in. */
	return NULL;
}

/*
 * Makes a form the owner of a control that the parser put elsewhere (a form
 * in a table is left empty, and its controls go into the cells).  A control
 * that has a form around it keeps that one.  The form gets a number the first
 * time, and the control holds it.
 */
void
dom_form_parser_owns(
	struct dom_element *form,
	struct dom_element *control)
{
	struct dom_document *document;
	struct dom_element *owner;

	/* A form ancestor owns the control already. */
	owner = dom_form_owner(control);
	if (owner != NULL)
		return;

	/* The form's number, one for every control it is given. */
	document = control->node.document;
	if (form->parser_form == 0U) {
		document->parser_forms++;
		form->parser_form = document->parser_forms;
	}
	control->parser_form = form->parser_form;

	/* The form's list of controls has another member. */
	document->listed_generation++;
}

/*
 * Ends the parser's say over the controls under root (a subtree that went out
 * of a tree) whose form did not go out with them; they have no form after
 * that, also when they are put back.
 */
void
dom_form_parser_leaves(
	struct dom_node *root)
{
	struct dom_node *node;
	struct dom_element *element;
	struct dom_element *form;
	int is_form;

	/* Each control of the subtree that holds a number is looked at. */
	for (node = root; node != NULL; node = form_next(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)node;
		if (element->parser_form == 0U)
			continue;

		/* A form's number is its own. */
		is_form = form_html(element, DOM_TAG_FORM);
		if (is_form)
			continue;

		/* The form is under root too, or the control leaves it. */
		form = form_numbered(root, element->parser_form);
		if (form == NULL)
			element->parser_form = 0U;
	}
}

/* Finds the form of a number under root, or NULL. */
static struct dom_element *
form_numbered(
	struct dom_node *root,
	uint32_t number)
{
	struct dom_node *node;
	struct dom_element *candidate;
	int actual;

	/* In tree order; a number is given to one form only. */
	for (node = root; node != NULL; node = form_next(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;
		candidate = (struct dom_element *)node;
		if (candidate->parser_form != number)
			continue;
		actual = form_html(candidate, DOM_TAG_FORM);
		if (actual)
			return candidate;
	}

	/* Not found: the form is in another tree. */
	return NULL;
}

/* Tells whether an element is labelable: a button, meter, output, progress, select, textarea, or an input that is not hidden. */
int
dom_form_labelable(
	const struct dom_element *element)
{
	struct vm_string *type;

	/* A form-associated custom element takes a label as a control does. */
	if ((element->node.flags & DOM_NODE_FORM_CUSTOM) != 0U)
		return 1;

	switch (element->tag) {
	case DOM_TAG_INPUT:
		if (!form_html(element, DOM_TAG_INPUT))
			return 0;
		type = dom_attribute_ascii(element, "type");
		if (type != NULL && form_equal_folded(type, "hidden"))
			return 0;
		return 1;
	case DOM_TAG_BUTTON:
	case DOM_TAG_METER:
	case DOM_TAG_OUTPUT:
	case DOM_TAG_PROGRESS:
	case DOM_TAG_SELECT:
	case DOM_TAG_TEXTAREA:
		return form_html(element, element->tag);
	default:
		break;
	}

	/* Succeeded: other elements are not labelable. */
	return 0;
}

/*
 * Finds a label's labeled control.  With a for attribute it is the first
 * element of the label's tree whose ID is the attribute's value, when that
 * element is labelable; a label in neither a document nor a shadow tree
 * labels nothing by ID.  Without one it is the label's first labelable
 * descendant in tree order.
 */
struct dom_element *
dom_label_control(
	const struct dom_element *label)
{
	struct dom_node *self;
	struct dom_node *root;
	struct dom_node *node;
	struct dom_element *candidate;
	struct vm_string *reference;
	struct vm_string *id;
	int connected;

	/* Without a for attribute, the first labelable descendant. */
	self = (struct dom_node *)&label->node;
	reference = dom_attribute_ascii(label, "for");
	if (reference == NULL) {
		for (node = form_next(self, self); node != NULL; node = form_next(node, self)) {
			if (node->type == DOM_ELEMENT && dom_form_labelable((struct dom_element *)node))
				return (struct dom_element *)node;
		}
		return NULL;
	}

	/* An ID is looked up only in a document or a shadow tree; no element has the empty ID. */
	root = form_root(self);
	connected = dom_is_connected(self);
	if ((!connected && dom_shadow_of(root) == NULL) || reference->length == 0)
		return NULL;

	/* The first element in tree order with the ID decides, labelable or not. */
	for (node = root; node != NULL; node = form_next(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;
		candidate = (struct dom_element *)node;
		id = dom_attribute_ascii(candidate, "id");
		if (id != NULL && vm_string_equal(id, reference)) {
			if (!dom_form_labelable(candidate))
				return NULL;
			return candidate;
		}
	}

	/* No element has the ID. */
	return NULL;
}

/*
 * Finds the form an element's form IDL attribute reports: a legend's parent
 * fieldset's form owner, an option's select's (the option's parent, or its
 * parent optgroup's parent), a label's labeled control's, and otherwise the
 * element's own form owner.
 */
struct dom_element *
dom_form_reported_owner(
	const struct dom_element *element)
{
	struct dom_node *parent;
	struct dom_element *control;

	/* A legend reports for its parent fieldset only. */
	parent = element->node.parent;
	if (form_html(element, DOM_TAG_LEGEND)) {
		if (!form_html_node(parent, DOM_TAG_FIELDSET))
			return NULL;
		return dom_form_owner((const struct dom_element *)parent);
	}

	/* An option reports for the select it is in, directly or through one optgroup. */
	if (form_html(element, DOM_TAG_OPTION)) {
		if (form_html_node(parent, DOM_TAG_OPTGROUP))
			parent = parent->parent;
		if (!form_html_node(parent, DOM_TAG_SELECT))
			return NULL;
		return dom_form_owner((const struct dom_element *)parent);
	}

	/* A label reports for its labeled control (meter and progress have no owner). */
	if (form_html(element, DOM_TAG_LABEL)) {
		control = dom_label_control(element);
		if (control == NULL)
			return NULL;
		return dom_form_owner(control);
	}

	/* Succeeded: a listed control reports its own owner. */
	return dom_form_owner(element);
}

/*
 * Maps a name to the one element it found in a form's past names map,
 * replacing an entry with the same name (the new entry is the youngest).
 */
int
dom_form_past_name_set(
	struct dom_element *form,
	struct vm_string *name,
	struct dom_element *element)
{
	struct dom_past_names *names;
	struct dom_past_name *grown;
	size_t capacity;
	size_t index;
	int same;

	/* The map is made the first time a name is remembered. */
	names = form_past_names(form);
	if (names == NULL)
		return ENOMEM;

	/* An entry with the same name is replaced; the same mapping stays where it is. */
	for (index = 0; index < names->count; index++) {
		same = vm_string_equal(names->entries[index].name, name);
		if (!same)
			continue;
		if (names->entries[index].element == element && index + 1U == names->count)
			return 0;
		form_past_remove(names, index);
		break;
	}

	/* Room for one more entry. */
	if (names->count == names->capacity) {
		capacity = names->capacity == 0 ? 4U : names->capacity * 2U;
		grown = realloc(names->entries, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		names->entries = grown;
		names->capacity = capacity;
	}

	/* Succeeded: the entry is the youngest. */
	names->entries[names->count].name = name;
	names->entries[names->count].element = element;
	names->count++;
	dom_node_barrier(&form->node, name);
	dom_node_barrier(&form->node, element);
	return 0;
}

/*
 * Finds the element a name maps to in a form's past names map, NULL for
 * none; entries of an element the form no longer owns are dropped first.
 */
struct dom_element *
dom_form_past_name_get(
	struct dom_element *form,
	const struct vm_string *name)
{
	size_t index;
	int same;

	/* An element that changed its form owner leaves the map. */
	dom_form_past_names_prune(form);
	if (form->past_names == NULL)
		return NULL;
	for (index = 0; index < form->past_names->count; index++) {
		same = vm_string_equal(form->past_names->entries[index].name, name);
		if (same)
			return form->past_names->entries[index].element;
	}

	/* No entry has the name. */
	return NULL;
}

/*
 * Drops the entries of elements whose form owner is no longer the form.
 */
void
dom_form_past_names_prune(
	struct dom_element *form)
{
	struct dom_past_names *names;
	size_t index;

	/* A form that remembered no name has nothing to drop. */
	names = form->past_names;
	if (names == NULL)
		return;

	/* Each entry in turn; a removed entry's successor takes its index. */
	index = 0;
	while (index < names->count) {
		if (dom_form_owner(names->entries[index].element) != form) {
			form_past_remove(names, index);
			continue;
		}
		index++;
	}
}

/*
 * Gives the elements a name of a form is looked for among: the controls and
 * the images it owns, in tree order.  The list is the form's, made again when
 * the tree or an attribute that decides an owner has changed since; it holds
 * until the next change of the Document.  Returns 0 or ENOMEM.
 */
int
dom_form_members(
	struct dom_element *form,
	struct dom_element *const **members,
	size_t *count)
{
	struct dom_document *document;
	struct dom_past_names *names;
	struct dom_element **grown;
	struct dom_element *element;
	struct dom_element *owner;
	struct dom_node *root;
	struct dom_node *node;
	size_t capacity;
	int member;

	/* The list is kept beside the past names. */
	*members = NULL;
	*count = 0;
	names = form_past_names(form);
	if (names == NULL)
		return ENOMEM;

	/* The list made before is still the form's. */
	document = form->node.document;
	if (names->members_document == document && names->members_generation == document->listed_generation) {
		*members = names->members;
		*count = names->member_count;
		return 0;
	}

	/* The whole tree, as a control outside the form may name it. */
	names->members_document = NULL;
	names->member_count = 0;
	root = form_root(&form->node);
	for (node = root; node != NULL; node = form_next(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;

		/* A control or an image. */
		element = (struct dom_element *)node;
		member = dom_form_control_member(element);
		if (!member)
			member = dom_form_image_member(element);

		/* Nothing else has a name in a form. */
		if (!member)
			continue;

		/* Its owner costs more to find, so it is asked for last. */
		owner = dom_form_owner(element);
		if (owner != form)
			continue;

		/* Room for one more member. */
		if (names->member_count == names->member_capacity) {
			capacity = 8U;
			if (names->member_capacity != 0)
				capacity = names->member_capacity * 2U;

			/* The array grows; the old one stays when there is no memory. */
			grown = realloc(names->members, capacity * sizeof(*grown));
			if (grown == NULL)
				return ENOMEM;

			/* The list is in the larger array. */
			names->members = grown;
			names->member_capacity = capacity;
		}

		/* The form keeps the member. */
		names->members[names->member_count] = element;
		names->member_count++;
		dom_node_barrier(&form->node, element);
	}

	/* Succeeded: the list holds until the Document's next change. */
	names->members_document = document;
	names->members_generation = document->listed_generation;
	dom_node_barrier(&form->node, document);
	*members = names->members;
	*count = names->member_count;
	return 0;
}

/* Tells whether an element is an HTML img, which a form's names reach though form.elements does not hold it. */
int
dom_form_image_member(
	const struct dom_element *element)
{
	int image;

	/* The exact HTML element. */
	image = form_html(element, DOM_TAG_IMG);
	return image;
}

/* Gives a form's record of its past names and its members, made the first time; NULL when there is no memory. */
static struct dom_past_names *
form_past_names(
	struct dom_element *form)
{
	/* Made once, and freed with the form. */
	if (form->past_names == NULL)
		form->past_names = calloc(1U, sizeof(*form->past_names));

	/* NULL when there was no memory. */
	return form->past_names;
}

/* Removes one entry, keeping the order of the others. */
static void
form_past_remove(
	struct dom_past_names *names,
	size_t index)
{
	/* The younger entries move down by one. */
	memmove(&names->entries[index], &names->entries[index + 1U], (names->count - index - 1U) * sizeof(*names->entries));
	names->count--;
}

/* The internal tag enum is folded, so an XML uppercase local name needs an extra check. */
static int
form_html(
	const struct dom_element *element,
	int tag)
{
	const char *name;
	int same;

	/* Neither a foreign namespace nor another built-in tag can implement this HTML role. */
	if (element->ns != DOM_NS_HTML || element->tag != tag)
		return 0;

	/* Require the exact local name because XML elements preserve letter case. */
	name = dom_tag_name(tag);
	same = vm_string_equal_ascii(element->local_name, name);
	if (!same)
		return 0;

	/* Succeeded: both actual namespace and case-sensitive local name identify this role. */
	return 1;
}

/* Tells whether a node, which may be NULL, is an actual HTML element of the tag. */
static int
form_html_node(
	const struct dom_node *node,
	int tag)
{
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	return form_html((const struct dom_element *)node, tag);
}


/* Finds the root of the element's own tree (a shadow root for a node in a shadow tree). */
static struct dom_node *
form_root(
	struct dom_node *node)
{
	/* Detached elements and fragments can retain ownerDocument without being connected. */
	while (node->parent != NULL)
		node = node->parent;

	/* Succeeded: the actual root supplies the connected-versus-detached decision. */
	return node;
}

/* Walks current preorder links without including an independent template-content tree. */
static struct dom_node *
form_next(
	struct dom_node *node,
	struct dom_node *root)
{
	/* A real child begins the next subtree. */
	if (node->first_child != NULL)
		return node->first_child;

	/* Climb until a sibling appears, stopping before leaving the original tree. */
	while (node != root) {
		/* A sibling starts the next subtree before another ancestor is visited. */
		if (node->next != NULL)
			return node->next;

		/* Search the current parent without crossing the original traversal root. */
		node = node->parent;
	}

	/* Exhausted: no further element can supply the explicit form reference. */
	return NULL;
}

/* Recognizes the enumerated image state without allocating or accepting whitespace keywords. */
static int
form_image(
	const struct dom_element *element)
{
	struct vm_string *type;
	const char *keyword;
	size_t index;
	uint16_t unit;

	/* Only actual listed HTML input elements can have the historical image exclusion. */
	if (element->tag != DOM_TAG_INPUT)
		return 0;

	/* The image keyword must occupy the complete actual type attribute. */
	type = dom_attribute_ascii(element, "type");
	if (type == NULL || type->length != 5U)
		return 0;

	/* ASCII case-insensitive enumerated matching does not trim invalid content values. */
	keyword = "image";
	for (index = 0; index < 5U; index++) {
		/* Fold only ASCII uppercase units without accepting locale-dependent aliases. */
		unit = vm_string_at(type, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + ('a' - 'A'));

		/* Reject the first unit which differs from the canonical image spelling. */
		if (unit != (unsigned char)keyword[index])
			return 0;
	}

	/* Succeeded: the input type attribute denotes the image state. */
	return 1;
}

/* Compares a string with ASCII lower case letters, folding the string's ASCII upper case letters. */
static int
form_equal_folded(
	const struct vm_string *string,
	const char *ascii)
{
	size_t index;
	uint16_t unit;

	/* The lengths must agree before any unit is read. */
	if (string->length != strlen(ascii))
		return 0;

	/* Each unit, with its ASCII upper case folded. */
	for (index = 0; index < string->length; index++) {
		unit = vm_string_at(string, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + ('a' - 'A'));
		if (unit != (unsigned char)ascii[index])
			return 0;
	}

	/* Succeeded: the string spells the keyword. */
	return 1;
}

/*
 * Reads an HTML element's contenteditable attribute: FORM_EDIT_ON (empty,
 * "true" or "plaintext-only", in any ASCII case), FORM_EDIT_OFF ("false"),
 * or FORM_EDIT_INHERIT (none, or another value).  The body of a document in
 * designMode that says nothing is on: it is the document's editing host.
 */
static int
form_edit_state(
	const struct dom_element *element)
{
	struct vm_string *value;

	/* No attribute inherits. */
	value = dom_attribute_ascii(element, "contenteditable");
	if (value == NULL)
		return form_edit_designed(element) ? FORM_EDIT_ON : FORM_EDIT_INHERIT;

	/* The keywords. */
	if (value->length == 0 || form_equal_folded(value, "true") || form_equal_folded(value, "plaintext-only"))
		return FORM_EDIT_ON;
	if (form_equal_folded(value, "false"))
		return FORM_EDIT_OFF;

	/* Any other value inherits. */
	return form_edit_designed(element) ? FORM_EDIT_ON : FORM_EDIT_INHERIT;
}

/* Tells whether an element is the <body> of the root of a document in designMode. */
static int
form_edit_designed(
	const struct dom_element *element)
{
	const struct dom_node *root;

	/* The document's mode, then the element's place. */
	if (element->node.document == NULL || !element->node.document->design_mode)
		return 0;
	if (!dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_BODY))
		return 0;
	root = element->node.parent;
	return root != NULL && root->parent == &element->node.document->node;
}

/*
 * Tells whether an HTML element is editable: the nearest of it and its
 * ancestors with a contenteditable state of its own decides, and the walk
 * ends (not editable) at a parent that is not an HTML element (an SVG or
 * MathML element, a shadow root, a fragment or the document).
 */
int
dom_element_editable(
	const struct dom_element *element)
{
	const struct dom_node *node;
	int state;

	/* Each HTML element from the element upward. */
	node = &element->node;
	while (node != NULL && node->type == DOM_ELEMENT && ((const struct dom_element *)node)->ns == DOM_NS_HTML) {
		/* The first state of its own decides. */
		state = form_edit_state((const struct dom_element *)node);
		if (state == FORM_EDIT_ON)
			return 1;
		if (state == FORM_EDIT_OFF)
			return 0;
		node = node->parent;
	}

	/* The walk left the HTML elements without a state: not editable. */
	return 0;
}

/*
 * Tells whether an element is edited where it is: as dom_element_editable
 * finds, and in a document in designMode also where no contenteditable decides.
 */
int
dom_element_edited(
	const struct dom_element *element)
{
	const struct dom_node *node;
	int state;

	/* The nearest state of its own decides. */
	for (node = &element->node; node != NULL && node->type == DOM_ELEMENT && ((const struct dom_element *)node)->ns == DOM_NS_HTML; node = node->parent) {
		state = form_edit_state((const struct dom_element *)node);
		if (state != FORM_EDIT_INHERIT)
			return state == FORM_EDIT_ON;
	}

	/* None does: the document's mode. */
	return element->node.document != NULL && element->node.document->design_mode;
}

/*
 * Tells whether an iframe's scrolling attribute ("no", "off" or "noscroll",
 * in any ASCII case) keeps the person from scrolling the document it shows;
 * scripts scroll it still.
 */
int
dom_iframe_still(
	const struct dom_element *element)
{
	struct vm_string *value;

	/* No attribute lets it scroll. */
	value = dom_attribute_ascii(element, "scrolling");
	if (value == NULL)
		return 0;
	return form_equal_folded(value, "no") || form_equal_folded(value, "off") || form_equal_folded(value, "noscroll");
}

/*
 * Tells whether an element is an editing host: an HTML element its own
 * contenteditable makes editable, whose parent is not editable (a host
 * inside an editable region is part of it).
 */
int
dom_element_editing_host(
	const struct dom_element *element)
{
	const struct dom_node *parent;
	int editable;

	/* Its own attribute makes it editable. */
	if (element->ns != DOM_NS_HTML)
		return 0;
	if (form_edit_state(element) != FORM_EDIT_ON)
		return 0;

	/* A parent that is an editable HTML element makes it a part of that region. */
	parent = element->node.parent;
	if (parent != NULL && parent->type == DOM_ELEMENT && ((const struct dom_element *)parent)->ns == DOM_NS_HTML) {
		editable = dom_element_editable((const struct dom_element *)parent);
		if (editable)
			return 0;
	}

	/* No editable parent: the element is a host. */
	return 1;
}

/*
 * Tells whether an element's own contenteditable is "plaintext-only", in any
 * ASCII case: an editing host that keeps its text as plain lines.
 */
int
dom_element_editing_plain(
	const struct dom_element *element)
{
	struct vm_string *value;
	int plain;

	/* No attribute keeps none. */
	value = dom_attribute_ascii(element, "contenteditable");
	if (value == NULL)
		return 0;

	/* Succeeded: whether the attribute says plain text. */
	plain = form_equal_folded(value, "plaintext-only");
	return plain;
}

/*
 * Finds the editing host of an editable element: the outermost element of
 * its editable region that its own contenteditable makes editable.  Returns
 * NULL for an element that is not editable.
 */
struct dom_element *
dom_editing_host_of(
	const struct dom_element *element)
{
	const struct dom_node *node;
	const struct dom_element *host;
	int state;

	/* Each HTML element from the element upward, until a state turns editing off. */
	host = NULL;
	node = &element->node;
	while (node != NULL && node->type == DOM_ELEMENT && ((const struct dom_element *)node)->ns == DOM_NS_HTML) {
		state = form_edit_state((const struct dom_element *)node);
		if (state == FORM_EDIT_OFF)
			break;
		if (state == FORM_EDIT_ON)
			host = (const struct dom_element *)node;
		node = node->parent;
	}

	/* Succeeded: the last element that turned editing on, if any. */
	return (struct dom_element *)host;
}

/*
 * Checks effective disabling of a form control: its own disabled attribute,
 * a disabled optgroup parent for an option, or a disabled fieldset ancestor
 * that does not hold it in its first legend.
 */
int
dom_element_disabled(
	const struct dom_element *element)
{
	const struct dom_element *ancestor;
	const struct dom_node *node;
	const struct dom_node *child;
	const struct dom_node *legend;
	const struct dom_node *path;
	struct vm_string *attribute;
	int control;
	int fieldset;
	int actual;

	/* Only the built-in disabling-capable controls honor their disabled attribute. */
	control = 0;

	/* Selects only HTML interfaces that implement built-in disabling. */
	switch (element->tag) {
	case DOM_TAG_INPUT:
	case DOM_TAG_BUTTON:
	case DOM_TAG_SELECT:
	case DOM_TAG_TEXTAREA:
	case DOM_TAG_FIELDSET:
	case DOM_TAG_OPTGROUP:
	case DOM_TAG_OPTION:
		control = form_html(element, element->tag);
		break;
	default:
		break;
	}

	/* A form-associated custom element is disabled as a control is, by its attribute or by a fieldset. */
	if ((element->node.flags & DOM_NODE_FORM_CUSTOM) != 0U)
		control = 1;

	/* An ordinary element's unrelated disabled attribute does not disable it. */
	if (!control)
		return 0;

	/* An eligible control's own disabled attribute disables it. */
	attribute = dom_attribute_ascii(element, "disabled");
	if (attribute != NULL)
		return 1;

	/* An option is also disabled when it is a child of a disabled optgroup. */
	if (element->tag == DOM_TAG_OPTION) {
		node = element->node.parent;
		if (node != NULL && node->type == DOM_ELEMENT) {
			ancestor = (const struct dom_element *)node;
			actual = form_html(ancestor, DOM_TAG_OPTGROUP);
			if (actual) {
				attribute = dom_attribute_ascii(ancestor, "disabled");
				if (attribute != NULL)
					return 1;
			}
		}
		return 0;
	}

	/* Optgroups do not inherit fieldset disabling like interactive controls. */
	if (element->tag == DOM_TAG_OPTGROUP)
		return 0;

	/* Each disabled ancestor independently decides whether its first legend exempts this node. */
	for (node = element->node.parent; node != NULL; node = node->parent) {
		/* A fragment or non-element ancestor cannot be a disabling fieldset. */
		if (node->type != DOM_ELEMENT)
			continue;

		/* An actual HTML fieldset can impose inherited disabling. */
		ancestor = (const struct dom_element *)node;
		fieldset = form_html(ancestor, DOM_TAG_FIELDSET);
		if (!fieldset)
			continue;

		/* Only a disabled ancestor needs a legend exception check. */
		attribute = dom_attribute_ascii(ancestor, "disabled");
		if (attribute == NULL)
			continue;

		/* Only the first direct actual HTML legend supplies an exception subtree. */
		legend = NULL;
		for (child = node->first_child; child != NULL; child = child->next) {
			/* Non-elements and foreign legends do not occupy the first legend slot. */
			if (child->type != DOM_ELEMENT)
				continue;

			/* The first genuine HTML legend alone occupies the exemption slot. */
			actual = form_html((const struct dom_element *)child, DOM_TAG_LEGEND);
			if (actual) {
				legend = child;
				break;
			}
		}

		/* Climb to this ancestor's direct child to test the legend exception. */
		path = &element->node;
		while (path->parent != node)
			path = path->parent;

		/* An ordinary child outside the first legend subtree remains disabled. */
		if (path != legend)
			return 1;
	}

	/* No own attribute or non-exempt disabled fieldset disables it. */
	return 0;
}

/*
 * Tells whether an element is read-write for :read-write: a text-like input
 * or a textarea that is neither read-only nor disabled, or an editable HTML
 * element.
 */
int
dom_element_read_write(
	const struct dom_element *element)
{
	struct vm_string *attribute;
	int kind;
	int disabled;

	/* Only HTML elements are in either state. */
	if (element->ns != DOM_NS_HTML)
		return 0;

	/* An input of a type whose value the user types, or a textarea. */
	if (element->tag == DOM_TAG_INPUT || element->tag == DOM_TAG_TEXTAREA) {
		kind = dom_control_kind(element);
		if (kind != DOM_CONTROL_TEXT && kind != DOM_CONTROL_PASSWORD && kind != DOM_CONTROL_TEXTAREA)
			return 0;

		/* The types that read as text here but are not typed into. */
		attribute = dom_attribute_ascii(element, "type");
		if (element->tag == DOM_TAG_INPUT && attribute != NULL) {
			if (form_equal_folded(attribute, "file") || form_equal_folded(attribute, "color"))
				return 0;
		}

		/* Neither read-only nor disabled. */
		attribute = dom_attribute_ascii(element, "readonly");
		if (attribute != NULL)
			return 0;
		disabled = dom_element_disabled(element);
		if (disabled)
			return 0;
		return 1;
	}

	/* Any other element is read-write when it is editable. */
	return dom_element_editable(element);
}

/*
 * Puts each control a form owns back to its default (the form's reset, after its reset event was not canceled): an
 * input's value and checkedness follow its attributes again, a textarea's value its text, and a select's options
 * their selected attributes.  The controls are taken in tree order, so of radio buttons checked by default the last
 * stays checked.
 */
int
dom_form_reset(
	struct dom_element *form)
{
	struct dom_node *root;
	struct dom_node *node;
	struct dom_element *element;
	int judged;
	int status;

	/* Each listed control of the form's own tree that it owns (a form attribute counts). */
	root = form_root(&form->node);
	for (node = root; node != NULL; node = form_next(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)node;
		if (!dom_form_listed(element) || dom_form_owner(element) != form)
			continue;

		/* A reset control is one the user has not interacted with (:user-valid, :user-invalid). */
		judged = form_user_judged(element);
		if (judged)
			dom_control_set_user_validity(element, 0);

		/* Its value, checkedness or selection goes back to its default. */
		status = form_reset_control(element);
		if (status != 0)
			return status;
	}

	/* Succeeded: the form's controls have their defaults. */
	return 0;
}

/*
 * Keeps whether the user interacted with a control (it fired change for
 * the user) or tried to submit its form, which :user-valid and
 * :user-invalid read.  The styles are computed again when that changes.
 */
void
dom_control_set_user_validity(
	struct dom_element *element,
	int value)
{
	int interacted;

	/* Any value but zero says the user did. */
	interacted = 0;
	if (value != 0)
		interacted = 1;

	/* The same answer leaves the styles as they are. */
	if (element->user_validity == interacted)
		return;

	/* Only styles read it, so no box is made again for it. */
	element->user_validity = interacted;
	dom_note_change(&element->node, DOM_CHANGE_VALIDITY, NULL, NULL);
}

/*
 * Marks every input, textarea and select a form owns as one the user
 * interacted with, when a submission of the form is tried.
 */
void
dom_form_set_user_validity(
	struct dom_element *form)
{
	struct dom_node *root;
	struct dom_node *node;
	struct dom_element *element;
	struct dom_element *owner;
	int listed;
	int judged;

	/* Each listed control of the form's own tree that it owns (a form attribute counts). */
	root = form_root(&form->node);
	for (node = root; node != NULL; node = form_next(node, root)) {
		/* Only an element can be a control. */
		if (node->type != DOM_ELEMENT)
			continue;

		/* Only an element a form lists can be owned by it. */
		element = (struct dom_element *)node;
		listed = dom_form_listed(element);
		if (!listed)
			continue;

		/* A control that another form owns, or none does, is left. */
		owner = dom_form_owner(element);
		if (owner != form)
			continue;

		/* A button or a fieldset is never one :user-valid or :user-invalid matches. */
		judged = form_user_judged(element);
		if (judged)
			dom_control_set_user_validity(element, 1);
	}
}

/* Tells whether an element is one :user-valid and :user-invalid can match: an input, a textarea or a select. */
static int
form_user_judged(
	const struct dom_element *element)
{
	int html;

	/* An input. */
	html = form_html(element, DOM_TAG_INPUT);
	if (html)
		return 1;

	/* A textarea. */
	html = form_html(element, DOM_TAG_TEXTAREA);
	if (html)
		return 1;

	/* A select, or no control of the three. */
	html = form_html(element, DOM_TAG_SELECT);
	return html;
}

/* Puts one control back to its default (an input, a textarea or a select; another has no state to reset). */
static int
form_reset_control(
	struct dom_element *element)
{
	struct dom_control *control;
	struct dom_node *node;
	struct dom_element *option;
	struct wb_units value;
	struct wb_units previous;
	int default_checked;
	int undo_open;
	int differs;
	int kind;
	int status;

	/* A select's options follow their selected attributes again, then the select's rules choose. */
	if (form_html(element, DOM_TAG_SELECT)) {
		for (node = dom_select_option_next(&element->node, NULL); node != NULL; node = dom_select_option_next(&element->node, node)) {
			option = (struct dom_element *)node;
			option->option_dirty = 0;
			option->option_selected = dom_attribute_ascii(option, "selected") != NULL;
		}
		dom_select_reset(&element->node);
		dom_note_change(&element->node, DOM_CHANGE_STATE, NULL, NULL);
		return 0;
	}

	/* Only an input and a textarea have a value and checkedness of their own. */
	if (!form_html(element, DOM_TAG_INPUT) && !form_html(element, DOM_TAG_TEXTAREA))
		return 0;

	/* The value follows the attribute (or a textarea's text) again. */
	control = element->control;
	if (control != NULL) {
		/* A file input's chosen files go back to none. */
		status = dom_input_set_files(element, NULL, 0U, NULL, 0U);
		if (status != 0)
			return status;

		/* The value as it is, to tell whether the default is another one. */
		wb_units_init(&previous);
		status = dom_control_value(element, &previous);
		if (status != 0) {
			wb_units_release(&previous);
			return status;
		}
		undo_open = control->undo_open;

		control->dirty = 0;
		control->value_initialized = 0;
		control->user_edited = 0;
		wb_units_clear(&control->value);
		control->checked_dirty = 0;
		wb_units_init(&value);
		status = dom_control_value(element, &value);
		if (status == 0)
			dom_control_collapse(control, value.length);
		differs = 1;
		if (status == 0 && value.length == previous.length)
			differs = value.length != 0 && memcmp(value.data, previous.data, value.length * sizeof(uint16_t)) != 0;
		wb_units_release(&value);
		wb_units_release(&previous);
		if (status != 0)
			return status;

		/* A date input's fields are those of the default again. */
		dom_datetime_read(element);

		/* A reset to the same value keeps the undo of the edits before, and leaves the next edit joined to them as before. */
		if (differs) {
			control->text_serial++;

			/* Another value ends what an input method was composing, which the input method must drop too. */
			if (control->compose_length != 0) {
				element->node.document->compose_session++;
				control->compose_length = 0;
			}
		} else {
			control->undo_open = undo_open;
		}
	}

	/* A checkbox's or radio button's checkedness follows its checked attribute again (a radio button checked so unchecks the rest of its group). */
	kind = dom_control_kind(element);
	if (form_html(element, DOM_TAG_INPUT) && (kind == DOM_CONTROL_CHECKBOX || kind == DOM_CONTROL_RADIO)) {
		default_checked = dom_attribute_ascii(element, "checked") != NULL;
		status = dom_input_set_checked(element, default_checked, 0);
		if (status != 0)
			return status;
		/* Later changes of the attribute are followed (a radio button checked by default keeps its group unchecked). */
		if (kind == DOM_CONTROL_CHECKBOX || !default_checked)
			element->control->checked_initialized = 0;
	}

	/* Painting and submission see the default state. */
	dom_note_change(&element->node, DOM_CHANGE_STATE, NULL, NULL);
	return 0;
}
