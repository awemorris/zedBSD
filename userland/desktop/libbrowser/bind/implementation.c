/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * DOMImplementation associates creation with a Document without confusing its
 * platform brand with a Node. Script-created Documents keep traced prototype
 * snapshots rather than raw pointers to an explicitly retired Window.
 */

#include "base/encoding.h"
#include "bind/internal.h"
#include "html/html.h"
#include "js/builtin.h"
#include "xml/dom.h"

#include <errno.h>
#include <string.h>

/* One collectible implementation retains its associated Document and realm prototypes. */
struct implementation_state {
	struct vm_cell cell;
	struct dom_document *document;
	struct vm_object *prototypes;
};

static void implementation_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static int implementation_document(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int implementation_html_document(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int implementation_doctype(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int implementation_has_feature(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int implementation_parse(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int implementation_xml_error(struct vm_heap *heap, struct xml_document *partial, const struct xml_error *failure, enum dom_document_content content, struct dom_document **document);
static int implementation_script_has_source(struct dom_element *script);
static int implementation_settle(struct dom_node *root, int connected, int xml, int depth);

/* Implementation cells trace their associated graph until the last wrapper is dropped. */
static const struct vm_cell_type implementation_type = {
    "dom-implementation", implementation_trace, NULL, VM_CELL_FIXED };

/* The immutable operation table describes only the implemented creation foundation. */
static const struct bind_operation implementation_operations[] = {
    {"createDocument", 2, implementation_document},
    {"createHTMLDocument", 0, implementation_html_document},
    {"createDocumentType", 3, implementation_doctype},
    {"hasFeature", 0, implementation_has_feature},
    {NULL, 0, NULL}};

/* The interface object has no public constructor and cannot impersonate a Node. */
const struct bind_interface bind_dom_implementation_interface = {
    "DOMImplementation", BIND_NO_PARENT, 0, NULL, NULL, implementation_operations, NULL};

static int implementation_this(struct vm_realm *realm, vm_value this_value, struct implementation_state **state);
static int implementation_of_document(struct vm_realm *realm, struct dom_document *document, vm_value *result);
static int implementation_snapshot(struct vm_realm *realm, struct dom_document *document, struct vm_object **snapshot);

/*
 * Returns the actual Document's cached implementation with its own prototype graph.
 */
int
bind_document_implementation(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Branding precedes allocation and prevents borrowed non-Document access. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* A real Element or DocumentType still cannot stand for a Document. */
	if (node->type != DOM_DOCUMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the Document's object, or the failure to make it. */
	return implementation_of_document(realm, (struct dom_document *)node, result);
}

/*
 * Makes an empty Document without a window, standing where the objects of a
 * given document's nodes are made: with its prototypes, its hooks and its
 * context.  Scripts are off in it, and defaultView is null.
 *
 * The caller roots the source, and the new document before its next allocation.
 */
int
bind_document_windowless(
	struct vm_realm *realm,
	struct dom_document *source,
	struct dom_document **created)
{
	struct implementation_state *state;
	struct dom_document *document;
	vm_value wrapper;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &wrapper);

	/* The source's implementation keeps the prototypes a document made from it takes. */
	status = implementation_of_document(realm, source, &wrapper);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = implementation_this(realm, wrapper, &state);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The new document. */
	document = dom_document_create(state->document->heap);
	if (document == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* The hooks of a document script made: no view, the source's prototypes, policy and context. */
	document->binding_prototypes = state->prototypes;
	document->attribute_changed = bind_environment_attribute_mutation;
	document->style_admitted = state->document->style_admitted;
	document->slot_changed = bind_mutation_slot_changed;
	document->context = state->document->context;
	dom_document_hooks_follow(document);

	/* Succeeded: the caller receives the empty document. */
	*created = document;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Gives a Document's implementation, which is made the first time. */
static int
implementation_of_document(
	struct vm_realm *realm,
	struct dom_document *document,
	vm_value *result)
{
	struct implementation_state *state;
	struct vm_object *prototypes;
	struct vm_object *wrapper;
	struct vm_cell *roots[2];
	vm_value prototype;
	unsigned index;
	unsigned registered;
	size_t mark;
	int status;

	/* SameObject caching preserves user expandos and repeated getter identity. */
	if (document->implementation != NULL) {
		*result = vm_value_cell(document->implementation);
		return 0;
	}

	/* Builds a private prototype snapshot before publishing a cached wrapper. */
	status = implementation_snapshot(realm, document, &prototypes);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &prototype);

	/* Keep the unpublished snapshot and native brand live during wrapper construction. */
	roots[0] = &prototypes->cell;
	roots[1] = NULL;
	registered = 0;
	for (index = 0; index < 2U; index++) {
		status = vm_heap_add_root(document->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* Allocates the independent native brand before creating its script wrapper. */
	state = vm_heap_alloc(document->heap, &implementation_type, sizeof(*state));
	if (state == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* The private brand is unpublished until its script wrapper is complete. */
	roots[1] = &state->cell;

	/* Keeps the associated Document and prototype graph reachable through the brand. */
	state->document = document;
	state->prototypes = prototypes;

	/* Reads the receiver Document's own DOMImplementation prototype. */
	status = vm_object_get(document->heap, prototypes, vm_value_int32(BIND_DOM_IMPLEMENTATION), &prototype);
	if (status != 0)
		goto cleanup;

	/* Gives the wrapper the receiver Document's own platform prototype. */
	wrapper = vm_object_create(document->heap, vm_object_of(prototype));
	if (wrapper == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Publishes the complete graph only after all allocations succeed. */
	wrapper->kind = VM_KIND_PLATFORM;
	wrapper->internal = vm_value_cell(state);
	document->implementation = wrapper;
	*result = vm_value_cell(wrapper);

cleanup:
	/* The published Document now traces the wrapper and all private state. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(document->heap, &roots[registered]);
	}

	/* Failed construction leaves no cached implementation object. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the Document's stable implementation object is available. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Retains the associated Document and every prototype needed by its factories. */
static void
implementation_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct implementation_state *state;

	/* The brand's graph contains no manual Window pointer or permanent root. */
	state = (struct implementation_state *)cell;
	vm_visit_fixed(visitor, &state->document->node.cell);
	VM_HEAP_VISIT_FIELD(visitor->heap, state->prototypes);

	/* Succeeded: both retained graphs participate in this collection. */
	return;
}

/* Requires the native implementation brand before converting caller arguments. */
static int
implementation_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct implementation_state **state)
{
	struct vm_object *wrapper;
	struct vm_cell *cell;
	int valid;
	int status;

	/* Primitive values cannot carry the private platform brand. */
	valid = vm_value_is_object(this_value);
	if (!valid) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Prototype inheritance alone supplies no native state. */
	wrapper = vm_object_of(this_value);
	valid = vm_value_is_cell(wrapper->internal);
	if (wrapper->kind != VM_KIND_PLATFORM || !valid) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Node cells and other platform objects are distinct from implementations. */
	cell = vm_value_as_cell(wrapper->internal);
	if (cell->type != &implementation_type) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Publishes the validated native brand without converting caller arguments. */
	*state = (struct implementation_state *)cell;

	/* Succeeded: the native implementation supplies its associated Document. */
	return 0;
}

/* Snapshots prototypes as private data properties, without mutable global lookups. */
static int
implementation_snapshot(
	struct vm_realm *realm,
	struct dom_document *document,
	struct vm_object **snapshot)
{
	struct bind_window *window;
	vm_value made;
	struct vm_cell *root;
	unsigned index;
	int written;
	size_t mark;
	int status;

	/* A factory-created Document already has an immutable internal realm snapshot. */
	if (document->binding_prototypes != NULL) {
		*snapshot = document->binding_prototypes;
		return 0;
	}

	/* An ordinary Document uses its actual owning view, even through a borrowed getter. */
	window = bind_document_window(document);
	if (window == NULL)
		window = bind_window_of(realm);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);

	/* Allocates an unexposed holder for the originating realm's prototypes. */
	made = vm_value_cell(vm_object_create(document->heap, NULL));
	if (made == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	root = vm_value_as_cell(made);
	status = vm_heap_add_root(document->heap, &root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Each independent data property retains an existing realm prototype. */
	for (index = 0; index < BIND_INTERFACES; index++) {
		status = vm_object_set(document->heap, vm_object_of(made), vm_value_int32((int32_t)index), vm_value_cell(window->prototypes[index]), &written);
		if (status != 0)
			goto cleanup;

		/* A fresh private object must accept every prototype entry. */
		if (!written) {
			status = EINVAL;
			goto cleanup;
		}
	}

	/* Past the prototypes, the window's anchor, by which a document made from the snapshot finds that window. */
	status = vm_object_set(document->heap, vm_object_of(made), vm_value_int32((int32_t)BIND_INTERFACES), vm_value_cell(window->realm->anchor), &written);
	if (status == 0 && !written)
		status = EINVAL;
	if (status != 0)
		goto cleanup;

	/* Lends the completed snapshot to the implementation's traced state. */
	*snapshot = vm_object_now(vm_object_of(made));

cleanup:
	/* The caller roots the returned snapshot before another VM allocation. */
	vm_heap_remove_root(document->heap, &root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: no script can mutate the snapshot object through the public API. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Creates a detached XML Document, adopting a supplied doctype only after validation. */
static int
implementation_document(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct implementation_state *state;
	struct dom_document *document;
	struct dom_element *element;
	struct dom_node *doctype;
	struct vm_string *uri;
	struct vm_string *qualified;
	struct vm_cell *roots[3];
	struct wb_units units;
	vm_value given;
	unsigned index;
	unsigned registered;
	int matches;
	int status;

	/* The receiver's native brand determines factory prototype identity. */
	status = implementation_this(realm, this_value, &state);
	if (status != 0)
		return status;

	/* Namespace and qualified name are required, even for an empty Document. */
	if (count < 2) {
		status = vm_throw_type_error(realm, "createDocument requires two arguments.");
		return status;
	}

	/* Converted input and the unpublished Document stay live across later allocations. */
	roots[0] = NULL;
	roots[1] = NULL;
	roots[2] = NULL;
	registered = 0;
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* Converts a nullable namespace once, before the qualified name. */
	uri = NULL;
	given = args[0];
	if (given != VM_VALUE_NULL && given != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, given, &uri);
		if (status != 0)
			goto cleanup;

		/* An empty namespace is normalized to no namespace. */
		if (uri->length == 0)
			uri = NULL;
		if (uri != NULL)
			roots[0] = &uri->cell;
	}

	/* LegacyNullToEmptyString preserves null's historical empty-root meaning. */
	given = args[1];
	if (given == VM_VALUE_NULL) {
		qualified = vm_atom_from_ascii(realm->heap, "");
		if (qualified == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
	} else {
		wb_units_init(&units);
		status = bind_value_to_units(realm, given, &units);
		if (status != 0) {
			wb_units_release(&units);
			goto cleanup;
		}
		qualified = vm_atom_from_units(realm->heap, units.data, units.length);
		wb_units_release(&units);
		if (qualified == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
	}

	/* Nullable DocumentType conversion rejects nodes of any other native kind. */
	doctype = NULL;
	given = js_argument(args, count, 2);
	if (given != VM_VALUE_NULL && given != VM_VALUE_UNDEFINED) {
		doctype = bind_node_of(given);
		if (doctype == NULL || doctype->type != DOM_DOCUMENT_TYPE) {
			status = vm_throw_type_error(realm, "The doctype is not a DocumentType.");
			goto cleanup;
		}
	}

	/* A detached Document has no view, but its prototypes retain its relevant realm. */
	status = bind_document_windowless(realm, state->document, &document);
	if (status != 0)
		goto cleanup;

	/* Protect the new Document until its wrapper and root are installed. */
	roots[1] = &document->node.cell;
	document->content = DOM_CONTENT_XML;

	/* Only the exact HTML/SVG namespace identities select their XML MIME types. */
	if (uri != NULL) {
		matches = vm_string_equal_ascii(uri, "http://www.w3.org/1999/xhtml");
		if (matches) {
			document->content = DOM_CONTENT_XHTML;
		} else {
			matches = vm_string_equal_ascii(uri, "http://www.w3.org/2000/svg");
			if (matches)
				document->content = DOM_CONTENT_SVG;
		}
	}

	/* Empty names leave the Document empty without running namespace extraction. */
	element = NULL;
	if (qualified->length != 0) {
		struct vm_string *prefix;
		struct vm_string *local;

		status = bind_validate_and_extract(realm, uri, qualified, 3, &prefix, &local);
		if (status != 0)
			goto cleanup;
		status = bind_create_element_ns(realm, document, uri, qualified, &element);
		if (status != 0)
			goto cleanup;
		roots[2] = &element->node.cell;
	}

	/* All fallible result allocation precedes detachment of an existing doctype. */
	status = bind_wrap(bind_window_of(realm), &document->node, result);
	if (status != 0)
		goto cleanup;

	/* Moving the only supplied doctype retains wrapper identity and updates ownership. */
	if (doctype != NULL) {
		dom_remove(doctype);
		doctype->document = document;
		dom_node_barrier(doctype, document);
		dom_append_child(&document->node, doctype);
	}

	/* The already-created root follows the doctype in the new document tree. */
	if (element != NULL)
		dom_append_child(&document->node, &element->node);

cleanup:
	/* The published wrapper or DOM tree now owns each completed cell. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Failed construction leaves the caller's result unpublished. */
	if (status != 0)
		return status;

	/* Succeeded: the detached XML Document is fully assembled. */
	return 0;
}

/* Makes an empty XML Document of the window's realm (new Document()), a subclass's when new.target is one. */
int
bind_document_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_object *prototype;
	vm_value implementation;
	vm_value names[2];
	vm_value made;
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	window = bind_window_of(realm);
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &implementation);
	vm_pin_local(realm->heap, &made);

	/* The Document createDocument makes without a namespace or a root. */
	status = implementation_of_document(realm, window->document, &implementation);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	names[0] = VM_VALUE_NULL;
	names[1] = VM_VALUE_NULL;
	status = implementation_document(realm, implementation, names, 2, &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* It is a plain Document, not an XMLDocument. */
	status = vm_construct_prototype(realm, realm->new_target, window->prototypes[BIND_DOCUMENT], &prototype);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	vm_object_put_prototype(realm->heap, vm_object_now(vm_object_of(made)), prototype);

	/* Succeeded: the Document is made. */
	*result = made;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Appends a new HTML element of a name to a parent node, reporting it (NULL when the heap is exhausted). */
static struct dom_element *
implementation_html_child(
	struct dom_document *document,
	struct dom_node *parent,
	const char *name)
{
	struct vm_string *local;
	struct dom_element *element;

	local = vm_atom_from_ascii(document->heap, name);
	if (local == NULL)
		return NULL;
	element = dom_element_create(document, DOM_NS_HTML, local, NULL);
	if (element == NULL)
		return NULL;
	dom_append_child(parent, &element->node);
	return element;
}

/* Creates a detached HTML Document: a doctype, html, head, the title when one is given, and body. */
static int
implementation_html_document(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct implementation_state *state;
	struct dom_document *document;
	struct dom_element *root;
	struct dom_element *head;
	struct dom_element *title;
	struct dom_node *doctype;
	struct dom_node *text;
	struct vm_string *name;
	struct vm_string *empty;
	struct vm_string *given;
	struct vm_cell *roots[3];
	struct wb_units units;
	unsigned index;
	unsigned registered;
	int status;

	/* The receiver's native brand determines factory prototype identity. */
	status = implementation_this(realm, this_value, &state);
	if (status != 0)
		return status;

	/* The unpublished Document and the converted title stay live across later allocations. */
	roots[0] = NULL;
	roots[1] = NULL;
	roots[2] = NULL;
	registered = 0;
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* The title is converted first, when there is one (undefined means none). */
	given = NULL;
	if (count > 0 && args[0] != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, args[0], &given);
		if (status != 0)
			goto cleanup;
		roots[0] = &given->cell;
	}

	/* A detached HTML Document has no view, but its prototypes retain its relevant realm. */
	status = bind_document_windowless(realm, state->document, &document);
	if (status != 0)
		goto cleanup;
	roots[1] = &document->node.cell;

	/* The doctype, then the root with its head (and title) and body. */
	name = vm_atom_from_ascii(document->heap, "html");
	empty = vm_atom_from_ascii(document->heap, "");
	if (name == NULL || empty == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	doctype = dom_doctype_create(document, name, empty, empty);
	if (doctype == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	dom_append_child(&document->node, doctype);
	root = implementation_html_child(document, &document->node, "html");
	if (root == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	head = implementation_html_child(document, &root->node, "head");
	if (head == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	if (given != NULL) {
		title = implementation_html_child(document, &head->node, "title");
		if (title == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
		wb_units_init(&units);
		status = vm_string_append_units(given, &units);
		if (status != 0) {
			wb_units_release(&units);
			goto cleanup;
		}
		text = dom_text_create(document, units.data, units.length);
		wb_units_release(&units);
		if (text == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
		dom_append_child(&title->node, text);
	}
	if (implementation_html_child(document, &root->node, "body") == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Publishes the Document's wrapper. */
	status = bind_wrap(bind_window_of(realm), &document->node, result);

cleanup:
	/* The published wrapper or DOM tree now owns each completed cell. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}
	return status;
}

/* Answers hasFeature, which the DOM keeps for old pages: true whatever is asked, and the arguments are not read. */
static int
implementation_has_feature(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct implementation_state *state;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an implementation answers. */
	status = implementation_this(realm, this_value, &state);
	if (status != 0)
		return status;

	/* Succeeded. */
	*result = VM_VALUE_TRUE;
	return 0;
}

/* Creates a branded DocumentType with once-only ordered DOMString conversions. */
static int
implementation_doctype(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct implementation_state *state;
	struct dom_node *doctype;
	struct vm_string *name;
	struct vm_string *public_id;
	struct vm_string *system_id;
	struct vm_cell *roots[3];
	size_t index;
	unsigned slot;
	unsigned registered;
	uint16_t unit;
	int status;

	/* Native branding takes precedence over argument conversion. */
	status = implementation_this(realm, this_value, &state);
	if (status != 0)
		return status;

	/* All three IDL strings are required. */
	if (count < 3) {
		status = vm_throw_type_error(realm, "createDocumentType requires three arguments.");
		return status;
	}

	/* Each converted string survives the next conversion and native allocation. */
	roots[0] = NULL;
	roots[1] = NULL;
	roots[2] = NULL;
	registered = 0;
	for (slot = 0; slot < 3U; slot++) {
		status = vm_heap_add_root(realm->heap, &roots[slot]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* Converts the name before either identifier can run script conversion. */
	status = bind_to_string(realm, args[0], &name);
	if (status != 0)
		goto cleanup;
	roots[0] = &name->cell;

	/* Converts the public identifier before evaluating the system identifier. */
	status = bind_to_string(realm, args[1], &public_id);
	if (status != 0)
		goto cleanup;
	roots[1] = &public_id->cell;

	/* Converts the system identifier only after both preceding conversions succeed. */
	status = bind_to_string(realm, args[2], &system_id);
	if (status != 0)
		goto cleanup;
	roots[2] = &system_id->cell;

	/* Current DOM doctype syntax allows empty names but forbids these code units. */
	for (index = 0; index < name->length; index++) {
		unit = vm_string_at(name, index);
		if (unit == 0 ||
		    unit == '\t' ||
		    unit == '\n' ||
		    unit == '\f' ||
		    unit == '\r' ||
		    unit == ' ' ||
		    unit == '>') {
			status = bind_throw_dom(realm, "InvalidCharacterError", "The doctype name is not valid.");
			goto cleanup;
		}
	}

	/* Native node allocation retains the associated Document and all converted strings. */
	doctype = dom_doctype_create(state->document, name, public_id, system_id);
	if (doctype == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Publishes the receiver Document's ordinary DocumentType wrapper. */
	status = bind_wrap(bind_window_of(realm), doctype, result);
	if (status != 0)
		goto cleanup;

cleanup:
	/* The published DocumentType wrapper traces the three converted strings. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* A conversion or wrapper error leaves no completed DocumentType result. */
	if (status != 0)
		return status;

	/* Succeeded: the new detached DocumentType is available. */
	return 0;
}

/* The URI of the namespace a failed XML parse names its error element in. */
#define IMPLEMENTATION_PARSER_ERROR_URI "http://www.mozilla.org/newlayout/xml/parsererror.xml"

/* Whether a script element has something to run when it joins a document: a file it names or a non-empty text. */
static int
implementation_script_has_source(
	struct dom_element *script)
{
	struct dom_node *child;
	struct vm_string *source;
	const struct dom_character_data *data;

	/* A file named by the element (an HTML one's src, an SVG one's href) is the source. */
	source = dom_script_source(script);
	if (source != NULL)
		return 1;

	/* Otherwise a text child with characters does. */
	for (child = script->node.first_child; child != NULL; child = child->next) {
		if (child->type != DOM_TEXT && child->type != DOM_CDATA_SECTION)
			continue;
		data = (const struct dom_character_data *)child;
		if (data->data.length != 0)
			return 1;
	}

	/* Nothing to run. */
	return 0;
}

/*
 * Marks what a parse made for a document that has no browsing context: a
 * script in the tree that has a source is already started, so it stays inert
 * when it moves; every other element stops being parser-created, so a later
 * insertion treats it as an ordinary one.  A template's contents and a shadow
 * tree are walked too.  xml tells that the XML parser made the tree: it started
 * the scripts of the templates' contents as well.
 */
static int
implementation_settle(
	struct dom_node *root,
	int connected,
	int xml,
	int depth)
{
	struct dom_element *element;
	struct dom_node *node;
	struct bind_window *toggle_window;
	int script;
	int has;
	int status;

	/* Stops at the parser's maximum nesting. */
	if (depth > 512)
		return 0;

	/* Visits every node below the root in tree order. */
	for (node = bind_following(root, root); node != NULL; node = bind_following(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)node;

		/* A script with a source in the tree is already started; any other script is left for a later insertion. */
		script = dom_element_is(node, DOM_NS_HTML, DOM_TAG_SCRIPT) || dom_element_is(node, DOM_NS_SVG, DOM_TAG_SCRIPT);
		if (script && connected) {
			has = implementation_script_has_source(element);
			if (has)
				node->flags |= DOM_NODE_SCRIPT_STARTED;
			else
				node->flags &= ~(uint32_t)DOM_NODE_PARSER_CREATED;
		} else {
			node->flags &= ~(uint32_t)DOM_NODE_PARSER_CREATED;
		}

		/* A details element parsed with open queues its initial toggle task once the document's hooks are live. */
		if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_DETAILS) && dom_attribute_ascii(element, "open") != NULL) {
			toggle_window = bind_document_window(node->document);
			if (toggle_window != NULL && !toggle_window->detached) {
				status = bind_details_queue_toggle(toggle_window, element);
				if (status != 0)
					return status;
			}
		}

		/* A template's contents are never connected, but an XML parse started their scripts; a shadow tree is as connected as its host. */
		if (element->content != NULL) {
			status = implementation_settle(element->content, xml, xml, depth + 1);
			if (status != 0)
				return status;
		}
		if (element->shadow_root != NULL) {
			status = implementation_settle(element->shadow_root, connected, xml, depth + 1);
			if (status != 0)
				return status;
		}
	}

	/* Succeeded: every script and element is marked. */
	return 0;
}

/*
 * parseDocument(string, type, unsafe, url, mime, encoding): the document a DOMParser
 * makes, with no browsing context and no script run.  The unsafe form (what
 * Document.parseHTMLUnsafe asks for) makes declarative shadow roots and has
 * the URL about:blank.  A url and a mime, when given, make a response's
 * document: it has that URL and MIME type, and XML that is not well formed
 * gives null.  An encoding, when given (the number of an enum wb_encoding), is
 * the encoding the text was decoded from, which characterSet reports.
 */
static int
implementation_parse(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct implementation_state *state;
	struct bind_window *window;
	struct dom_document *owner;
	struct dom_document *document;
	struct html_parser *parser;
	struct xml_document *model;
	struct xml_error failure;
	struct vm_string *type;
	struct vm_string *href;
	struct vm_string *url;
	struct vm_string *mime;
	struct vm_cell *roots[5];
	struct wb_units units;
	struct wb_buffer utf8;
	enum dom_document_content content;
	vm_value wrapper;
	double encoding_number;
	unsigned index;
	unsigned registered;
	int xml;
	int unsafe;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &wrapper);

	/* Roots the converted strings, the new document and the implementation's wrapper. */
	roots[0] = NULL;
	roots[1] = NULL;
	roots[2] = NULL;
	roots[3] = NULL;
	roots[4] = NULL;
	url = NULL;
	mime = NULL;
	registered = 0;
	wb_units_init(&units);
	wb_buffer_init(&utf8);
	for (index = 0; index < 5U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* The page's own document supplies the prototypes, through the implementation its script cannot replace. */
	window = bind_window_of(realm);
	owner = window->document;
	status = implementation_of_document(realm, owner, &wrapper);
	if (status != 0)
		goto cleanup;
	roots[3] = vm_value_as_cell(wrapper);
	status = implementation_this(realm, wrapper, &state);
	if (status != 0)
		goto cleanup;

	/* Converts the string, to units for either parser, and then the type, in the order of the arguments. */
	status = bind_value_to_units(realm, js_argument(args, count, 0), &units);
	if (status != 0)
		goto cleanup;
	status = bind_to_string(realm, js_argument(args, count, 1), &type);
	if (status != 0)
		goto cleanup;
	roots[1] = &type->cell;

	/* Only the five supported types are accepted, spelled exactly. */
	xml = 1;
	if (vm_string_equal_ascii(type, "text/html")) {
		xml = 0;
		content = DOM_CONTENT_HTML;
	} else if (vm_string_equal_ascii(type, "text/xml") || vm_string_equal_ascii(type, "application/xml")) {
		content = DOM_CONTENT_XML;
	} else if (vm_string_equal_ascii(type, "application/xhtml+xml")) {
		content = DOM_CONTENT_XHTML;
	} else if (vm_string_equal_ascii(type, "image/svg+xml")) {
		content = DOM_CONTENT_SVG;
	} else {
		status = vm_throw_type_error(realm, "The provided value is not a valid enum value of type DOMParserSupportedType.");
		goto cleanup;
	}
	unsafe = js_argument(args, count, 2) == VM_VALUE_TRUE;

	/* A response's document: its own URL and MIME type, and no document when the XML is not well formed. */
	if (js_argument(args, count, 3) != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, js_argument(args, count, 3), &url);
		if (status != 0)
			goto cleanup;
		roots[4] = &url->cell;
	}
	if (js_argument(args, count, 4) != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, js_argument(args, count, 4), &mime);
		if (status != 0)
			goto cleanup;
		roots[0] = &mime->cell;
	}

	/* HTML: the whole-document parser with scripting off, and no script hook. */
	document = NULL;
	if (!xml) {
		document = dom_document_create(owner->heap);
		if (document == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
		roots[2] = &document->node.cell;
		status = html_parser_create(&parser, document, 0);
		if (status != 0)
			goto cleanup;
		html_parser_set_shadow_roots(parser, unsafe);
		html_parser_set_detached(parser);
		status = html_parser_feed(parser, units.data, units.length);
		if (status == 0)
			status = html_parser_finish(parser);
		html_parser_destroy(parser);
		if (status != 0)
			goto cleanup;
	} else {
		/* XML: the strict parser over the text as UTF-8, whose declared encoding name is not a promise about bytes. */
		status = wb_units_to_utf8(units.data, units.length, &utf8);
		if (status != 0)
			goto cleanup;
		model = NULL;
		memset(&failure, 0, sizeof(failure));
		status = xml_document_parse_flags(&model, utf8.data, utf8.length,
		    mime == NULL ? (XML_PARSE_DECODED | XML_PARSE_PARTIAL) : XML_PARSE_DECODED, &failure);
		if (status == 0) {
			status = xml_document_project(owner->heap, model, content, &document);
			xml_document_destroy(model);
		} else if (status != ENOMEM && mime != NULL) {
			xml_document_destroy(model);
			*result = VM_VALUE_NULL;
			status = 0;
			goto cleanup;
		} else if (status != ENOMEM) {
			status = implementation_xml_error(owner->heap, model, &failure, content, &document);
			xml_document_destroy(model);
		} else {
			xml_document_destroy(model);
		}
		if (status != 0)
			goto cleanup;
		roots[2] = &document->node.cell;
	}

	/* Prototypes and context follow the page's; the view stays NULL, so scripting is off and defaultView is null. */
	document->binding_prototypes = state->prototypes;
	document->attribute_changed = bind_environment_attribute_mutation;
	document->style_admitted = owner->style_admitted;
	document->slot_changed = bind_mutation_slot_changed;
	document->context = owner->context;
	dom_document_hooks_follow(document);

	/* The parse was done before the document was under the page's policy, so its style attributes are asked now. */
	status = bind_csp_styles_made(&document->node);
	if (status != 0)
		goto cleanup;
	document->resource_mime = mime != NULL ? mime : type;

	/* The encoding the text was decoded from, when it is told; any other value is ignored. */
	if (vm_value_is_number(js_argument(args, count, 5))) {
		encoding_number = vm_value_as_number(js_argument(args, count, 5));
		if (encoding_number >= 0.0 && encoding_number < (double)WB_ENCODING_COUNT && encoding_number == (double)(int)encoding_number)
			document->character_set = (int)encoding_number;
	}

	/* The URL is the page's, except for the unsafe form, which is about:blank. */
	if (url != NULL) {
		document->resource_url = url;
	} else if (!unsafe) {
		href = owner->resource_url;
		if (href == NULL) {
			status = bind_location_part(window, BIND_LOCATION_HREF, &wrapper);
			if (status != 0)
				goto cleanup;
			status = bind_to_string(realm, wrapper, &href);
			if (status != 0)
				goto cleanup;
		}
		document->resource_url = href;
	}

	/* Scripts and elements are marked, and the document is published. */
	status = implementation_settle(&document->node, 1, xml, 0);
	if (status != 0)
		goto cleanup;
	status = bind_wrap(window, &document->node, result);

cleanup:
	/* The published wrapper or DOM tree now owns each completed cell. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}
	wb_units_release(&units);
	wb_buffer_release(&utf8);
	return status;
}

/*
 * Builds a DOMParser XML error document from the parser's partial model and a
 * parsererror element placed where browsers report it.
 */
static int
implementation_xml_error(
	struct vm_heap *heap,
	struct xml_document *partial,
	const struct xml_error *failure,
	enum dom_document_content content,
	struct dom_document **document)
{
	struct dom_document *err_doc;
	struct dom_document *recovered;
	struct dom_element *root;
	struct dom_element *html_el;
	struct dom_element *head_el;
	struct dom_element *body_el;
	struct dom_node *err_node;
	struct dom_node *walk;
	struct vm_string *tag_name;
	struct vm_cell *roots[3];
	size_t i;
	int status;
	unsigned registered;

	/* Roots temporary documents before projecting and assembling the error document. */
	*document = NULL;
	roots[0] = NULL;
	roots[1] = NULL;
	roots[2] = NULL;
	registered = 0;
	status = 0;
	for (i = 0; i < 3U; i++) {
		status = vm_heap_add_root(heap, &roots[i]);
		if (status != 0)
			break;
		registered++;
	}

	err_doc = NULL;
	recovered = NULL;
	if (status == 0)
		status = xml_document_error(heap, failure, IMPLEMENTATION_PARSER_ERROR_URI, content, &err_doc);
	if (status == 0) {
		roots[0] = &err_doc->node.cell;
		if (partial != NULL && partial->node.first_child != NULL) {
			status = xml_document_project(heap, partial, content, &recovered);
			if (status == 0)
				roots[1] = &recovered->node.cell;
		}
	}
	if (status != 0)
		goto cleanup;

	/* Finds the recovered root element, if any. */
	root = NULL;
	if (recovered != NULL) {
		for (walk = recovered->node.first_child; walk != NULL; walk = walk->next) {
			if (walk->type == DOM_ELEMENT) {
				root = (struct dom_element *)walk;
				break;
			}
		}
	}

	err_node = err_doc->node.first_child;
	if (err_node != NULL) {
		dom_remove(err_node);
		roots[2] = &err_node->cell;
	}

	/* Non-SVG recovered roots keep their tree with parsererror as the root's first child. */
	if (root != NULL && root->ns != DOM_NS_SVG) {
		if (err_node != NULL) {
			status = dom_adopt(recovered, err_node);
			if (status != 0)
				goto cleanup;
			dom_insert_before(&root->node, err_node, root->node.first_child);
		}
		*document = recovered;
		goto cleanup;
	}

	/* Missing roots and SVG roots are wrapped in an XHTML document containing parsererror. */
	tag_name = vm_atom_from_ascii(heap, "html");
	if (tag_name == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	html_el = dom_element_create(err_doc, DOM_NS_HTML, tag_name, NULL);
	if (html_el == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	dom_append_child(&err_doc->node, &html_el->node);

	if (root != NULL) {
		tag_name = vm_atom_from_ascii(heap, "head");
		if (tag_name == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
		head_el = dom_element_create(err_doc, DOM_NS_HTML, tag_name, NULL);
		if (head_el == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
		dom_append_child(&html_el->node, &head_el->node);
	}

	tag_name = vm_atom_from_ascii(heap, "body");
	if (tag_name == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	body_el = dom_element_create(err_doc, DOM_NS_HTML, tag_name, NULL);
	if (body_el == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	dom_append_child(&html_el->node, &body_el->node);
	if (err_node != NULL)
		dom_append_child(&body_el->node, err_node);
	if (root != NULL) {
		dom_remove(&root->node);
		status = dom_adopt(err_doc, &root->node);
		if (status != 0)
			goto cleanup;
		dom_append_child(&body_el->node, &root->node);
	}
	*document = err_doc;

cleanup:
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(heap, &roots[registered]);
	}
	return status;
}

/* Adds the natives of DOMParser (parseDocument) and XMLSerializer (serializeXml) to the object the prelude is given. */
int
bind_implementation_natives(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	struct vm_function *function;
	vm_value natives_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	natives_value = vm_value_cell(natives);
	vm_pin_argument(realm->heap, &natives_value);

	/* The native, made and put on the prelude's object. */
	status = js_builtin_function(realm, "parseDocument", 3, implementation_parse, NULL, &function);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = js_builtin_value(realm, vm_object_of(natives_value), "parseDocument", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The native XMLSerializer writes with. */
	status = js_builtin_function(realm, "serializeXml", 1, bind_xml_serialize, NULL, &function);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = js_builtin_value(realm, vm_object_of(natives_value), "serializeXml", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The native getHTML() writes with. */
	status = js_builtin_function(realm, "getHTML", 2, bind_get_html, NULL, &function);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = js_builtin_value(realm, vm_object_of(natives_value), "getHTML", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The native the engine's editing puts markup with, which asks no TrustedHTML of it. */
	status = js_builtin_function(realm, "putMarkup", 2, bind_markup_put, NULL, &function);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = js_builtin_value(realm, vm_object_of(natives_value), "putMarkup", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The native the prelude's sinks judge a page's string with. */
	status = js_builtin_function(realm, "trustedString", 3, bind_trusted_string, NULL, &function);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = js_builtin_value(realm, vm_object_of(natives_value), "trustedString", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The native innerText judges a script's text with. */
	status = js_builtin_function(realm, "trustedInnerText", 2, bind_trusted_inner_text, NULL, &function);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = js_builtin_value(realm, vm_object_of(natives_value), "trustedInnerText", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The native innerText asks whether the content of an element is skipped with. */
	status = js_builtin_function(realm, "skipsContent", 1, bind_skips_content, NULL, &function);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = js_builtin_value(realm, vm_object_of(natives_value), "skipsContent", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the prelude has the natives. */
	return vm_pin_return(realm->heap, mark, 0);
}
