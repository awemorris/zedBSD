/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Native boundaries retain actual nodes and repair them through weak DOM mutation delivery. */

#include "bind/internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>

/* Shared mutation actions keep typed argument conversion and root cleanup in one implementation. */
enum range_action {
	RANGE_START,
	RANGE_END,
	RANGE_START_BEFORE,
	RANGE_START_AFTER,
	RANGE_END_BEFORE,
	RANGE_END_AFTER,
	RANGE_SELECT_NODE,
	RANGE_SELECT_CONTENTS
};

/* Each inherited accessor reads genuine native boundary state rather than visible expandos. */
enum range_field {
	RANGE_START_CONTAINER,
	RANGE_END_CONTAINER,
	RANGE_START_OFFSET,
	RANGE_END_OFFSET,
	RANGE_COLLAPSED,
	RANGE_ANCESTOR
};

/* A boundary counts UTF16 units in character data or ordinary children in other containers. */
struct range_point {
	struct dom_node *node;
	uint32_t offset;
	/*
	 * In a live range only: the child at the boundary's offset when the container has children, NULL at the end or in
	 * character data. It is set by the commit and kept by the insertion, removal, split and merge notifications; a child
	 * that left the container is detected by range_child_known and the boundary falls back to counting from the start.
	 */
	struct dom_node *child;
};

/* Each native range retains its creator Document and both endpoint graphs without a raw realm. */
struct range_state {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	struct dom_document *document;
	struct range_point start;
	struct range_point end;
	struct dom_removal_subscription *subscription;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct range_state, cell) == offsetof(struct vm_native, cell),
	       "range_state cell matches vm_native");
_Static_assert(offsetof(struct range_state, native_object) == offsetof(struct vm_native, object),
	       "range_state native_object matches vm_native");
#endif

/* One immutable contents interval refers only to source and destination graphs retained by callee roots. */
struct range_clone_frame {
	struct range_point start;
	struct range_point end;
	struct dom_node *output;
	struct dom_node *next;
};

/* An extraction frame snapshots its first and after-last original child before moves renumber siblings. */
struct range_extract_frame {
	struct range_point start;
	struct range_point end;
	struct dom_node *output;
	struct dom_node *next;
	struct dom_node *stop;
};

/* Fixed DOM nodes kept alive across allocations in one Range mutation or extraction. */
struct range_node_roots {
	struct dom_node *nodes[6];
};

static int range_surround(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_surround_native(struct vm_realm *realm, struct range_state *state, struct dom_node *parent, struct range_node_roots *roots);
static int range_surround_partial(struct vm_realm *realm, struct range_state *state);
static int range_extract(struct vm_realm *realm, struct range_state *state, vm_value *fragment);
static int range_extract_contents(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_extract_interval(struct vm_realm *realm, struct range_state *state, struct range_point start, struct range_point end, struct dom_node *output, struct dom_node **pending);
static int range_extract_prepare(struct vm_realm *realm, struct range_point start, struct range_point end, struct dom_node *output, struct range_extract_frame *frame);
static int range_extract_collapse(struct range_state *state, struct range_point start, struct range_point end);
static int range_extract_move(struct vm_realm *realm, struct dom_node *node, struct dom_node *output, struct dom_node **pending);
static int range_delete_contents(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_delete_apply(struct vm_realm *realm, struct range_state *state, struct dom_node **pending);
static int range_delete_collect(struct range_point start, struct range_point end, struct wb_vector *nodes);
static struct dom_node *range_after_subtree(struct dom_node *root, struct dom_node *node);
static int range_clone_contents(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_clone_slice(struct vm_realm *realm, struct dom_node *source, uint32_t begin, uint32_t end, struct dom_node *output, struct dom_node **pending);
static int range_contained(struct dom_node *node, struct range_point start, struct range_point end);
static int range_clone_prepare(struct vm_realm *realm, struct range_point start, struct range_point end, struct dom_node *output, struct range_clone_frame *frame, struct dom_node **pending);
static int range_clone_interval(struct vm_realm *realm, struct range_point start, struct range_point end, struct dom_node *output, struct dom_node **pending);
static void range_trace(struct vm_visitor *visitor, struct vm_cell *cell);
#if VM_HEAP_NEW
static void range_finalize_native(struct vm_heap *heap, struct vm_native *native);
#else
static void range_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static int range_commit(struct range_state *state, struct range_point start, struct range_point end);
static void range_text_split(void *context, struct dom_node *node, struct dom_node *created, uint32_t offset);
static void range_repair_split(struct range_point *point, struct dom_node *node, struct dom_node *created, struct dom_node *parent, uint32_t offset);
static void range_text_merge(void *context, struct dom_node *node, struct dom_node *merged, size_t offset);
static void range_repair_merge(struct range_point *point, struct dom_node *node, struct dom_node *merged, struct dom_node *parent, size_t offset);
static int range_insert(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_insert_native(struct vm_realm *realm, struct range_state *state, struct dom_node *node, struct range_node_roots *roots);
static void range_removed(void *context, struct dom_node *node);
static void range_inserted(void *context, struct dom_node *node);
static void range_repair_insert(struct range_point *point, struct dom_node *node, struct dom_node *parent);
static void range_data_changed(void *context, struct dom_node *node, size_t offset, size_t removed, size_t added);
static void range_repair_data(struct range_point *point, struct dom_node *node, size_t offset, size_t removed, size_t added);
static void range_repair_point(struct range_point *point, struct dom_node *node, struct dom_node *parent, size_t *index);
static int range_create(struct vm_realm *realm, struct dom_document *document, vm_value *result);
static int range_this(struct vm_realm *realm, vm_value receiver, struct range_state **out);
static int range_construct(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_read(struct vm_realm *realm, vm_value receiver, enum range_field field, vm_value *result);
static int range_change(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, enum range_action action, vm_value *result);
static int range_apply(struct vm_realm *realm, struct range_state *state, struct dom_node *node, uint32_t offset, enum range_action action);
static int range_execute(struct vm_realm *realm, struct range_state *state, struct dom_node *node, const vm_value *args, unsigned count, enum range_action action);
static struct dom_node *range_root(struct dom_node *node);
static struct dom_node *range_ancestor(struct dom_node *left, struct dom_node *right);
static size_t range_length(struct dom_node *node);
static size_t range_index(struct dom_node *node);
static struct dom_node *range_child_at(struct dom_node *container, uint32_t offset);
static int range_child_known(const struct range_point *point);
static int range_precedes(const struct range_point *point, struct dom_node *node);
static int range_compare(struct range_point left, struct range_point right);
static void range_unroot(struct vm_heap *heap, struct vm_cell **roots, unsigned count);
static void range_nodes_visit(struct vm_visitor *visitor, void *context);
static int range_startContainer(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_endContainer(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_startOffset(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_endOffset(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_collapsed(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_commonAncestorContainer(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_setStart(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_setEnd(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_setStartBefore(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_setStartAfter(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_setEndBefore(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_setEndAfter(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_selectNode(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_selectNodeContents(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_collapse(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_detach(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_clone(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_compare_boundaries(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_stringify(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_require(struct vm_realm *realm, const char *operation, unsigned required, unsigned count);
static int range_node_argument(struct vm_realm *realm, const char *operation, vm_value value, struct dom_node **node);
static int range_point_argument(struct vm_realm *realm, const char *operation, struct range_state *state, const vm_value *args, unsigned count, int *side, int *same_tree);
static int range_refuse_node(struct vm_realm *realm, const char *operation, const struct vm_string *name);
static int range_compare_point(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_point_in_range(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_intersects_node(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_contextual_fragment(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int range_append_text(struct range_state *state, struct dom_character_data *text, struct wb_units *units);
static struct dom_node *range_next_node(struct dom_node *root, struct dom_node *node);

#if VM_HEAP_NEW
/*
 * The shared native body class of a live Range: owns one weak removal token
 * until arbitrary-order finalization and never moves because the document's
 * removal registry keeps the state's address as a weak context.
 */
static const struct vm_native_class range_class = {
	{ "range-state", range_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	range_finalize_native,
	NULL,
	0U
};
#else
/* Each collectible native state owns one weak token until its arbitrary-order finalization. */
/* Made old and never moved: the document's removal registry keeps the state's address as a weak context. */
static const struct vm_cell_type range_type = { "range-state", range_trace, range_finalize, VM_CELL_PRETENURE };
#endif

/* createContextualFragment is a place that takes HTML, so a document may ask it for TrustedHTML. */
static const struct bind_trusted_sink range_contextual_html = {
	BIND_TRUSTED_HTML, "Failed to execute 'createContextualFragment' on 'Range'", "Range createContextualFragment", 0
};

/* Boundary core accessors are inherited by the concrete native Range interface. */
static const struct bind_attribute abstract_range_attributes[] = {
	{ "startContainer", range_startContainer, NULL },
	{ "endContainer", range_endContainer, NULL },
	{ "startOffset", range_startOffset, NULL },
	{ "endOffset", range_endOffset, NULL },
	{ "collapsed", range_collapsed, NULL },
	{ NULL, NULL, NULL }
};

/* The concrete range computes the common ordinary ancestor of its native endpoint containers. */
static const struct bind_attribute range_attributes[] = {
	{ "commonAncestorContainer", range_commonAncestorContainer, NULL },
	{ NULL, NULL, NULL }
};

/* Native boundary, comparison, stringification and concrete insertion operations share genuine Range state. */
static const struct bind_operation range_operations[] = {
	{ "setStart", 2, range_setStart },
	{ "setEnd", 2, range_setEnd },
	{ "setStartBefore", 1, range_setStartBefore },
	{ "setStartAfter", 1, range_setStartAfter },
	{ "setEndBefore", 1, range_setEndBefore },
	{ "setEndAfter", 1, range_setEndAfter },
	{ "selectNode", 1, range_selectNode },
	{ "selectNodeContents", 1, range_selectNodeContents },
	{ "collapse", 0, range_collapse },
	{ "detach", 0, range_detach },
	{ "cloneRange", 0, range_clone },
	{ "compareBoundaryPoints", 2, range_compare_boundaries },
	{ "toString", 0, range_stringify },
	{ "insertNode", 1, range_insert },
	{ "cloneContents", 0, range_clone_contents },
	{ "deleteContents", 0, range_delete_contents },
	{ "extractContents", 0, range_extract_contents },
	{ "surroundContents", 1, range_surround },
	{ "comparePoint", 2, range_compare_point },
	{ "isPointInRange", 2, range_point_in_range },
	{ "intersectsNode", 1, range_intersects_node },
	{ "createContextualFragment", 1, range_contextual_fragment },
	{ NULL, 0, NULL }
};

/* Historical comparison mode constants remain readonly on constructor and prototype. */
static const struct bind_constant range_constants[] = {
	{ "START_TO_START", 0 },
	{ "START_TO_END", 1 },
	{ "END_TO_END", 2 },
	{ "END_TO_START", 3 },
	{ NULL, 0 }
};

/* AbstractRange can only be supplied through a genuine concrete native implementation. */
const struct bind_interface bind_abstract_range_interface = {
	"AbstractRange", BIND_NO_PARENT, 0, NULL, abstract_range_attributes, NULL, NULL
};

/* Range constructors associate an initial document boundary with their actual current Window. */
const struct bind_interface bind_range_interface = {
	"Range", BIND_ABSTRACT_RANGE, 0, range_construct, range_attributes, range_operations, range_constants
};

/*
 * Gives the boundary points of the Range a wrapper object holds (the
 * window's selection keeps that object).  Returns 0 for anything else.
 */
int
bind_range_points(
	struct vm_cell *range,
	struct dom_node **start,
	uint32_t *start_offset,
	struct dom_node **end,
	uint32_t *end_offset)
{
	struct vm_object *object;
	struct range_state *state;
	struct vm_cell *cell;
	int actual;

	/* A platform object with a range state of its own. */
	object = vm_object_of(vm_value_cell(range));
	actual = vm_value_is_cell(object->internal);
	if (object->kind != VM_KIND_PLATFORM || !actual)
		return 0;
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &range_class.cell)
		return 0;
#else
	if (cell->type != &range_type)
		return 0;
#endif

	/* The two points. */
	state = (struct range_state *)cell;
	*start = state->start.node;
	*start_offset = state->start.offset;
	*end = state->end.node;
	*end_offset = state->end.offset;

	/* Succeeded: a range's points. */
	return 1;
}

/*
 * Makes a live Range of the window's document between two points of it, both
 * in the document, as the engine marks text of its own.
 */
int
bind_range_between(
	struct bind_window *window,
	struct dom_node *start,
	uint32_t start_offset,
	struct dom_node *end,
	uint32_t end_offset,
	vm_value *result)
{
	struct range_state *state;
	struct range_point from;
	struct range_point to;
	struct vm_object *wrapper;
	int status;

	/* A Range as new Range() makes one, then its two points together. */
	status = range_create(window->realm, window->document, result);
	if (status != 0)
		return status;
	wrapper = vm_object_of(*result);
	state = (struct range_state *)vm_value_as_cell(wrapper->internal);
	memset(&from, 0, sizeof(from));
	from.node = start;
	from.offset = start_offset;
	memset(&to, 0, sizeof(to));
	to.node = end;
	to.offset = end_offset;
	status = range_commit(state, from, to);
	if (status != 0)
		return status;

	/* Succeeded: the Range covers the text. */
	return 0;
}

/* Tells whether the Range a wrapper object holds covers anything of a node (a collapsed one covers nothing, and one of another tree none of the node). */
int
bind_range_meets(
	struct vm_cell *range,
	struct dom_node *node)
{
	struct range_point start;
	struct range_point end;
	struct range_point before;
	struct range_point after;
	struct dom_node *node_root;
	struct dom_node *root;
	int found;
	int order;

	/* The two points of the range. */
	memset(&start, 0, sizeof(start));
	memset(&end, 0, sizeof(end));
	found = bind_range_points(range, &start.node, &start.offset, &end.node, &end.offset);
	if (!found || (start.node == end.node && start.offset == end.offset))
		return 0;

	/* A node of its tree, which has a place in a parent. */
	node_root = range_root(node);
	root = range_root(start.node);
	if (node->parent == NULL || node_root != root)
		return 0;

	/* The node's start before the end of the range, and its end after the start of the range. */
	memset(&before, 0, sizeof(before));
	before.node = node->parent;
	before.offset = (uint32_t)range_index(node);
	after = before;
	after.offset++;
	order = range_compare(before, end);
	if (order >= 0)
		return 0;
	order = range_compare(after, start);
	if (order <= 0)
		return 0;

	/* Succeeded: some of the node is in the range. */
	return 1;
}

/*
 * Creates a native range initially collapsed at its actual receiver Document.
 */
int
bind_create_range(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A real Document identity precedes prototype selection and every native allocation. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;

	/* Ordinary nodes cannot supply a Document factory receiver. */
	if (node->type != DOM_DOCUMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The factory belongs to the receiver Document rather than the method borrower's Window. */
	status = range_create(realm, (struct dom_document *)node, result);
	if (status != 0)
		return status;

	/* Succeeded: an independent native range retains its actual creator and endpoint graph. */
	return 0;
}

/* Surrounds a genuine native interval while retaining every participant through host GC. */
static int
range_surround(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct range_state *state;
	struct dom_node *parent;
	struct dom_node *source;
	struct vm_cell *state_root;
	struct range_node_roots node_roots;
	int status;

	/* Receiver branding precedes required typed argument conversion. */
	*result = VM_VALUE_UNDEFINED;
	status = range_this(realm, receiver, &state);
	if (status != 0)
		return status;

	/* A missing parent cannot enter the native surround algorithm. */
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Range.surroundContents requires a Node.");
		return status;
	}

	/* Establish actual native identity without script-visible property conversion. */
	status = bind_argument_node(realm, args[0], &parent);
	if (status != 0)
		return status;

	/* Foreign collector cells cannot participate in this graph. */
	if (parent->document->heap != realm->heap)
		return EINVAL;

	/* Retains the Range state and all fixed DOM nodes across surround and insertion. */
	source = range_root(state->start.node);
	state_root = &state->cell;
	status = vm_heap_add_root(realm->heap, &state_root);
	if (status != 0)
		return status;
	node_roots.nodes[0] = parent;
	node_roots.nodes[1] = state->start.node;
	node_roots.nodes[2] = NULL;
	node_roots.nodes[3] = NULL;
	node_roots.nodes[4] = NULL;
	node_roots.nodes[5] = source;
	status = vm_root_add(realm->heap, range_nodes_visit, &node_roots, VM_ROOT_FIXED_ONLY);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &state_root);
		return status;
	}

	/* Output ownership stays separate from insertion scratch and current removed-child slots. */
	status = range_surround_native(realm, state, parent, &node_roots);
	vm_root_remove(realm->heap, range_nodes_visit, &node_roots);
	vm_heap_remove_root(realm->heap, &state_root);
	if (status != 0)
		return status;

	/* Succeeded: the actual parent encloses the selected content and is itself selected. */
	return 0;
}

/* Executes normative surround ordering using the existing native mutation operations. */
static int
range_surround_native(
	struct vm_realm *realm,
	struct range_state *state,
	struct dom_node *parent,
	struct range_node_roots *roots)
{
	struct dom_node *fragment;
	vm_value extracted;
	size_t mark;
	int status;

	/* Partial non-Text refusal precedes invalid parent kind checks and extraction. */
	status = range_surround_partial(realm, state);
	if (status != 0)
		return status;

	/* CharacterData parents deliberately reach the later native insertion or append refusal. */
	if (parent->type == DOM_DOCUMENT ||
	    parent->type == DOM_DOCUMENT_TYPE ||
	    parent->type == DOM_DOCUMENT_FRAGMENT) {
		status = bind_throw_dom(realm, "InvalidNodeTypeError", "This node kind cannot surround Range content.");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &extracted);

	/* Extraction supplies actual moved identities and native live boundary repair. */
	status = range_extract(realm, state, &extracted);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	fragment = bind_node_of(extracted);
	if (fragment == NULL)
		return vm_pin_return(realm->heap, mark, EINVAL);

	/* The output remains alive even when insertion overwrites its reference and parent scratch roots. */
	roots->nodes[4] = fragment;

	/* Clear ordinary children using real removal, frame retirement, weak repair and one owner notice. */
	status = bind_replace_all(realm, parent, NULL);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The current start may differ after extraction and clearing an ancestor parent. */
	roots->nodes[1] = state->start.node;
	status = range_insert_native(realm, state, parent, roots);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Append validates cycles and parent kind before transferring all extracted original identities. */
	status = bind_insert(realm, parent, fragment, NULL);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Final selection uses the actual post-insertion parent and index, never visible point fields. */
	status = range_execute(realm, state, parent, NULL, 0, RANGE_SELECT_NODE);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: all seven surround steps completed in their observable order. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Rejects native endpoint ancestor branches that are partially contained and not Text. */
static int
range_surround_partial(
	struct vm_realm *realm,
	struct range_state *state)
{
	struct dom_node *ancestor;
	struct dom_node *node;
	int status;

	/* Only ancestors on one endpoint path below the common ancestor are partially contained. */
	ancestor = range_ancestor(state->start.node, state->end.node);
	if (ancestor == NULL)
		return EINVAL;

	/* Text is the only permitted partially contained node kind on the start path. */
	for (node = state->start.node; node != ancestor; node = node->parent) {
		if (node->type != DOM_TEXT && node->type != DOM_CDATA_SECTION) {
			status = bind_throw_dom(realm, "InvalidStateError", "A non-Text node is partially contained in this Range.");
			return status;
		}
	}

	/* The end path has the same rule, including partial Comment refusal. */
	for (node = state->end.node; node != ancestor; node = node->parent) {
		if (node->type != DOM_TEXT && node->type != DOM_CDATA_SECTION) {
			status = bind_throw_dom(realm, "InvalidStateError", "A non-Text node is partially contained in this Range.");
			return status;
		}
	}

	/* Succeeded: every partial branch is Text and the source is still unchanged. */
	return 0;
}

/* Extracts a genuine native interval into a Fragment of its current start Document. */
static int
range_extract_contents(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct range_state *state;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The genuine private Range brand is checked before any output allocation. */
	status = range_this(realm, receiver, &state);
	if (status != 0)
		return status;

	/* Succeeded: the Fragment of the interval, or the failure to extract it. */
	return range_extract(realm, state, result);
}

/* Moves what a Range selects into a new Fragment, and gives the Fragment's wrapper. */
static int
range_extract(
	struct vm_realm *realm,
	struct range_state *state,
	vm_value *result)
{
	struct dom_node *fragment;
	struct vm_cell *state_root;
	struct range_node_roots node_roots;
	struct bind_window *window;
	int status;

	/* Original endpoints survive collapse, and the complete source root owns unvisited nodes. */
	state_root = &state->cell;
	status = vm_heap_add_root(realm->heap, &state_root);
	if (status != 0)
		return status;
	node_roots.nodes[0] = state->start.node;
	node_roots.nodes[1] = state->end.node;
	node_roots.nodes[2] = range_root(state->start.node);
	node_roots.nodes[3] = NULL;
	node_roots.nodes[4] = NULL;
	node_roots.nodes[5] = NULL;
	status = vm_root_add(realm->heap, range_nodes_visit, &node_roots, VM_ROOT_FIXED_ONLY);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &state_root);
		return status;
	}

	/* The actual current start owner, not Range creator or calling realm, owns the Fragment. */
	fragment = dom_fragment_create(state->start.node->document);
	if (fragment == NULL) {
		vm_root_remove(realm->heap, range_nodes_visit, &node_roots);
		vm_heap_remove_root(realm->heap, &state_root);
		return ENOMEM;
	}

	/* The output root owns all subsequent shells and moved native children. */
	node_roots.nodes[3] = fragment;

	/* What leaves a template's contents stays of their inert document. */
	if (bind_template_inert(state->start.node))
		fragment->flags |= DOM_NODE_TEMPLATE_INERT;

	/* Equivalent nested intervals transfer original identities into the rooted output graph. */
	status = range_extract_interval(realm, state, state->start, state->end, fragment, &node_roots.nodes[4]);
	if (status != 0) {
		vm_root_remove(realm->heap, range_nodes_visit, &node_roots);
		vm_heap_remove_root(realm->heap, &state_root);
		return status;
	}

	/* The custom elements in a complete Fragment are built before the call returns; it is wrapped in the actual owner realm. */
	window = bind_window_of(realm);
	status = bind_mutation_made(window, fragment);
	if (status == 0)
		status = bind_wrap(window, fragment, result);
	vm_root_remove(realm->heap, range_nodes_visit, &node_roots);
	vm_heap_remove_root(realm->heap, &state_root);
	if (status != 0)
		return status;

	/* Succeeded: full selected content owns moved nodes and partial independent shells. */
	return 0;
}

/* Transfers a supported interval through checked iterative partial-branch frames. */
static int
range_extract_interval(
	struct vm_realm *realm,
	struct range_state *state,
	struct range_point start,
	struct range_point end,
	struct dom_node *output,
	struct dom_node **pending)
{
	struct wb_vector frames;
	struct range_extract_frame initial;
	struct range_extract_frame child_frame;
	struct range_extract_frame *frame;
	struct range_point child_start;
	struct range_point child_end;
	struct dom_node *child;
	struct dom_node *copy;
	size_t length;
	int contains_start;
	int contains_end;
	int status;

	/* A collapsed Range returns the already-created empty Fragment without source work. */
	if (start.node == end.node && start.offset == end.offset)
		return 0;

	/* One native CharacterData container produces an exact copy before data deletion. */
	if (start.node == end.node &&
	    (start.node->type == DOM_TEXT ||
	        start.node->type == DOM_CDATA_SECTION ||
	        start.node->type == DOM_PROCESSING_INSTRUCTION ||
	        start.node->type == DOM_COMMENT)) {
		status = range_clone_slice(realm, start.node, start.offset, end.offset, output, pending);
		if (status != 0)
			return status;
		status = bind_character_data_replace(start.node, start.offset, end.offset - start.offset, NULL, 0);
		if (status != 0)
			return status;

		/* Succeeded: the ordinary data hook collapses the live Range in its own container. */
		return 0;
	}

	/* Preflight doctype and frame storage before original Range collapse or source mutation. */
	wb_vector_init(&frames, sizeof(struct range_extract_frame));
	status = range_extract_prepare(realm, start, end, output, &initial);
	if (status != 0) {
		wb_vector_release(&frames);
		return status;
	}

	/* Allocate the initial frame before the original Range point is changed. */
	status = wb_vector_push(&frames, &initial);
	if (status != 0) {
		wb_vector_release(&frames);
		return status;
	}

	/* Publish the normative collapse before partial data deletion or moving any source node. */
	status = range_extract_collapse(state, start, end);
	if (status != 0) {
		wb_vector_release(&frames);
		return status;
	}

	/* Each parent resumes its next original sibling after a partial child interval finishes. */
	while (frames.count != 0) {
		frame = wb_vector_at(&frames, frames.count - 1U);
		child = frame->next;
		if (child == NULL || child == frame->stop) {
			wb_vector_pop(&frames);
			continue;
		}

		/* Save the next sibling before a move, checked push or nested interval can change links. */
		frame->next = child->next;
		contains_start = dom_is_inclusive_ancestor(child, frame->start.node);
		contains_end = dom_is_inclusive_ancestor(child, frame->end.node);
		if (contains_start || contains_end) {
			/* Native child length bounds every equivalent recursive interval. */
			length = range_length(child);
			if (length > UINT32_MAX) {
				wb_vector_release(&frames);
				return EINVAL;
			}

			/* Immutable original endpoints select the complete suffix or prefix in this branch. */
			child_start.node = child;
			child_start.offset = 0;
			if (contains_start)
				child_start = frame->start;
			child_end.node = child;
			child_end.offset = (uint32_t)length;
			if (contains_end)
				child_end = frame->end;

			/* CharacterData is copied with exact code units, then shortened in the source. */
			if (child->type == DOM_TEXT ||
			    child->type == DOM_CDATA_SECTION ||
			    child->type == DOM_PROCESSING_INSTRUCTION ||
			    child->type == DOM_COMMENT) {
				status = range_clone_slice(realm, child, child_start.offset, child_end.offset, frame->output, pending);
				if (status != 0) {
					wb_vector_release(&frames);
					return status;
				}

				/* The native original retains only unselected code units after the copied slice exists. */
				status = bind_character_data_replace(child, child_start.offset, child_end.offset - child_start.offset, NULL, 0);
				if (status != 0) {
					wb_vector_release(&frames);
					return status;
				}

				/* This exact partial slice has no descendant frame. */
				continue;
			}

			/* A shallow genuine native shell retains attributes/control state without source children. */
			status = bind_clone_node(realm, child->document, child, 0, NULL, &copy);
			if (status != 0) {
				wb_vector_release(&frames);
				return status;
			}

			/* The complete shell joins the output graph before its nested selected interval; a copied image starts loading. */
			*pending = copy;
			dom_append_child(frame->output, copy);
			status = bind_images_adopted(copy);
			if (status != 0) {
				wb_vector_release(&frames);
				return status;
			}
			status = range_extract_prepare(realm, child_start, child_end, copy, &child_frame);
			if (status != 0) {
				wb_vector_release(&frames);
				return status;
			}

			/* Checked growth may relocate the parent frame, whose next sibling is already saved. */
			status = wb_vector_push(&frames, &child_frame);
			if (status != 0) {
				wb_vector_release(&frames);
				return status;
			}

			/* The copied branch is rooted by output while this parent resumes afterward. */
			continue;
		}

		/* Every remaining child inside the frozen interval was fully contained before earlier moves changed indexes. */
		status = range_extract_move(realm, child, frame->output, pending);
		if (status != 0) {
			wb_vector_release(&frames);
			return status;
		}
	}

	/* Every immutable frame has reached its final original sibling. */
	wb_vector_release(&frames);

	/* Succeeded: output contains copied partial shells and original complete subtrees. */
	return 0;
}

/* Preflights a direct interval's doctype and representable native child boundaries. */
static int
range_extract_prepare(
	struct vm_realm *realm,
	struct range_point start,
	struct range_point end,
	struct dom_node *output,
	struct range_extract_frame *frame)
{
	struct dom_node *ancestor;
	struct dom_node *child;
	size_t length;
	size_t start_length;
	size_t end_length;
	int contained;
	int contains_start;
	int contains_end;
	int status;

	/* Immutable frame points remain separate from the original Range's live collapse. */
	frame->start = start;
	frame->end = end;
	frame->output = output;
	frame->next = NULL;
	frame->stop = NULL;
	start_length = range_length(start.node);
	end_length = range_length(end.node);
	if (start_length > UINT32_MAX || end_length > UINT32_MAX ||
	    start.offset > start_length || end.offset > end_length)
		return EINVAL;

	/* Both immutable endpoints must still share one ordinary source tree. */
	ancestor = range_ancestor(start.node, end.node);
	if (ancestor == NULL)
		return EINVAL;

	/* A whole contained doctype cannot enter an output DocumentFragment. */
	for (child = ancestor->first_child; child != NULL; child = child->next) {
		length = range_length(child);
		if (length > UINT32_MAX)
			return EINVAL;
		contained = range_contained(child, start, end);
		if (contained && child->type == DOM_DOCUMENT_TYPE) {
			status = bind_throw_dom(realm, "HierarchyRequestError", "Range extraction cannot contain a DocumentType.");
			return status;
		}

		/* Freeze the selected sibling interval before source removals renumber its indexes. */
		contains_start = dom_is_inclusive_ancestor(child, start.node);
		contains_end = dom_is_inclusive_ancestor(child, end.node);
		if (contained || contains_start || contains_end) {
			if (frame->next == NULL)
				frame->next = child;
			frame->stop = child->next;
		}
	}

	/* Succeeded: this original interval can be traversed without flattening identities. */
	return 0;
}

/* Collapses the original Range at the DOM-specified point before any source mutation. */
static int
range_extract_collapse(
	struct range_state *state,
	struct range_point start,
	struct range_point end)
{
	struct range_point point;
	struct dom_node *reference;
	struct dom_node *parent;
	size_t index;
	int ancestor;
	int status;

	/* A start container enclosing the end keeps its original boundary tuple. */
	point = start;
	ancestor = dom_is_inclusive_ancestor(start.node, end.node);
	if (!ancestor) {
		/* Find the first start-side branch directly below the shared ancestor. */
		reference = start.node;
		while (reference->parent != NULL) {
			ancestor = dom_is_inclusive_ancestor(reference->parent, end.node);
			if (ancestor)
				break;
			reference = reference->parent;
		}

		/* Unsupported disconnected graphs cannot supply a surrounding collapse point. */
		parent = reference->parent;
		if (parent == NULL)
			return EINVAL;
		index = range_index(reference);
		if (index >= UINT32_MAX)
			return EINVAL;

		/* The original parent position just after this branch precedes all source mutations. */
		point.node = parent;
		point.offset = (uint32_t)(index + 1U);
	}

	/* Subscription preparation is checked before either native point changes. */
	status = range_commit(state, point, point);
	if (status != 0)
		return status;

	/* Succeeded: later weak repairs may adjust the one collapsed tuple together. */
	return 0;
}

/* Moves one complete native identity after notifying its actual source owner. */
static int
range_extract_move(
	struct vm_realm *realm,
	struct dom_node *node,
	struct dom_node *output,
	struct dom_node **pending)
{
	struct dom_node *parent;
	struct bind_window *window;
	int status;

	/* A selected node must still belong to its captured source parent. */
	parent = node->parent;
	if (parent == NULL)
		return EINVAL;

	/* The pending slot protects a detached node through frame teardown and record allocation. */
	*pending = node;
	window = bind_window_of(realm);
	if (parent->document->view != NULL)
		window = parent->document->view;
	status = bind_remove_node(window, node);
	if (status != 0)
		return status;

	/* The rooted output Fragment owns this original identity after native insertion. */
	dom_append_child(output, node);
	*pending = NULL;

	/* Succeeded: the source observer has the removed identity and output has the node. */
	return 0;
}

/* Deletes a genuine private Range interval through the ordinary native DOM mutation path. */
static int
range_delete_contents(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct range_state *state;
	struct vm_cell *state_root;
	struct range_node_roots node_roots;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Branding is checked before any result publication or source mutation. */
	status = range_this(realm, receiver, &state);
	if (status != 0)
		return status;

	/* The original endpoint graphs and ordinary source root outlive live point collapse. */
	state_root = &state->cell;
	status = vm_heap_add_root(realm->heap, &state_root);
	if (status != 0)
		return status;
	node_roots.nodes[0] = state->start.node;
	node_roots.nodes[1] = state->end.node;
	node_roots.nodes[2] = NULL;
	node_roots.nodes[3] = range_root(state->start.node);
	node_roots.nodes[4] = NULL;
	node_roots.nodes[5] = NULL;
	status = vm_root_add(realm->heap, range_nodes_visit, &node_roots, VM_ROOT_FIXED_ONLY);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &state_root);
		return status;
	}

	/* Native removal and observer allocation run under callee-owned participants. */
	status = range_delete_apply(realm, state, &node_roots.nodes[2]);
	vm_root_remove(realm->heap, range_nodes_visit, &node_roots);
	vm_heap_remove_root(realm->heap, &state_root);
	if (status != 0)
		return status;

	/* Succeeded: deletion has no returned content. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Applies the original interval's deletion order while retaining each detached node. */
static int
range_delete_apply(
	struct vm_realm *realm,
	struct range_state *state,
	struct dom_node **pending)
{
	struct wb_vector nodes;
	struct range_point start;
	struct range_point end;
	struct range_point collapse;
	struct dom_node *reference;
	struct dom_node *node;
	struct dom_node *parent;
	struct bind_window *window;
	struct dom_node **entry;
	size_t index;
	size_t start_length;
	size_t end_length;
	int ancestor;
	int status;

	/* Collapsed intervals do not allocate, notify or change native generations. */
	start = state->start;
	end = state->end;
	if (start.node == end.node && start.offset == end.offset)
		return 0;

	/* The same CharacterData container deletes one exact selected UTF16 interval. */
	if (start.node == end.node &&
	    (start.node->type == DOM_TEXT ||
	        start.node->type == DOM_CDATA_SECTION ||
	        start.node->type == DOM_PROCESSING_INSTRUCTION ||
	        start.node->type == DOM_COMMENT)) {
		status = bind_character_data_replace(start.node, start.offset, end.offset - start.offset, NULL, 0);
		if (status != 0)
			return status;

		/* Succeeded: the existing weak data repair collapses every affected live boundary. */
		return 0;
	}

	/* Collect topmost contained nodes before any collapse or removed link changes traversal. */
	wb_vector_init(&nodes, sizeof(struct dom_node *));
	status = range_delete_collect(start, end, &nodes);
	if (status != 0) {
		wb_vector_release(&nodes);
		return status;
	}

	/* Reject unsupported or stale partial data points before publishing any collapse. */
	start_length = range_length(start.node);
	end_length = range_length(end.node);
	if (start_length > UINT32_MAX || end_length > UINT32_MAX ||
	    start.offset > start_length || end.offset > end_length) {
		wb_vector_release(&nodes);
		return EINVAL;
	}

	/* The original start remains the collapse point when it contains the end. */
	collapse = start;
	ancestor = dom_is_inclusive_ancestor(start.node, end.node);
	if (!ancestor) {
		/* Find the first start-side branch directly below the shared ancestor. */
		reference = start.node;
		while (reference->parent != NULL) {
			ancestor = dom_is_inclusive_ancestor(reference->parent, end.node);
			if (ancestor)
				break;
			reference = reference->parent;
		}

		/* A malformed or unsupported disconnected graph must fail before native mutation. */
		parent = reference->parent;
		if (parent == NULL) {
			wb_vector_release(&nodes);
			return EINVAL;
		}

		/* The point just after that branch is representable in the existing Range offset type. */
		index = range_index(reference);
		if (index >= UINT32_MAX) {
			wb_vector_release(&nodes);
			return EINVAL;
		}

		/* The collapse keeps the next sibling position in the original parent. */
		collapse.node = parent;
		collapse.offset = (uint32_t)(index + 1U);
	}

	/* The DOM algorithm publishes the collapsed Range before any partial data or child mutation. */
	status = range_commit(state, collapse, collapse);
	if (status != 0) {
		wb_vector_release(&nodes);
		return status;
	}

	/* Remove the original start suffix while its native UTF16 buffer and points still exist. */
	if (start.node->type == DOM_TEXT ||
	    start.node->type == DOM_CDATA_SECTION ||
	    start.node->type == DOM_PROCESSING_INSTRUCTION ||
	    start.node->type == DOM_COMMENT) {
		status = bind_character_data_replace(start.node, start.offset, start_length - start.offset, NULL, 0);
		if (status != 0) {
			wb_vector_release(&nodes);
			return status;
		}
	}

	/* Each snapshot node is detached in original tree order and reported after complete unlink. */
	for (index = 0; index < nodes.count; index++) {
		entry = wb_vector_at(&nodes, index);
		node = *entry;
		parent = node->parent;
		if (parent == NULL) {
			wb_vector_release(&nodes);
			return EINVAL;
		}

		/* The removed graph remains alive through iframe teardown and observer allocations. */
		*pending = node;
		window = bind_window_of(realm);
		if (parent->document->view != NULL)
			window = parent->document->view;
		status = bind_remove_node(window, node);
		if (status != 0) {
			wb_vector_release(&nodes);
			return status;
		}

		/* A complete observer record now owns any detached node it reports. */
		*pending = NULL;
	}

	/* Remove the original end prefix after contained children have detached. */
	if (end.node->type == DOM_TEXT ||
	    end.node->type == DOM_CDATA_SECTION ||
	    end.node->type == DOM_PROCESSING_INSTRUCTION ||
	    end.node->type == DOM_COMMENT) {
		status = bind_character_data_replace(end.node, 0, end.offset, NULL, 0);
		if (status != 0) {
			wb_vector_release(&nodes);
			return status;
		}
	}

	/* The C snapshot is no longer needed once all original nodes have been removed. */
	wb_vector_release(&nodes);

	/* Succeeded: the current collapsed Range reflects all live native repairs. */
	return 0;
}

/* Collects only highest contained ancestors in original tree order using checked C storage. */
static int
range_delete_collect(
	struct range_point start,
	struct range_point end,
	struct wb_vector *nodes)
{
	struct dom_node *root;
	struct dom_node *node;
	size_t length;
	int contained;
	int status;

	/* The endpoints must still have one actual ordinary ancestor before any mutation. */
	root = range_ancestor(start.node, end.node);
	if (root == NULL)
		return EINVAL;

	/* Descend only partial branches; a contained ancestor owns its whole subtree removal. */
	node = root->first_child;
	while (node != NULL) {
		length = range_length(node);
		if (length > UINT32_MAX)
			return EINVAL;

		/* Whole contained descendants require only the highest ancestor in the snapshot. */
		contained = range_contained(node, start, end);
		if (contained) {
			status = wb_vector_push(nodes, &node);
			if (status != 0)
				return status;

			/* Skip descendants that move with their already selected ancestor. */
			node = range_after_subtree(root, node);
			continue;
		}

		/* Other branches may contain a later whole node even when this parent is partial. */
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}

		/* A leaf has no selected descendant, so resume at the next sibling branch. */
		node = range_after_subtree(root, node);
	}

	/* Succeeded: every selected node is independent of the others' parent links. */
	return 0;
}

/* Advances after an entire subtree without descending into nodes already selected for removal. */
static struct dom_node *
range_after_subtree(
	struct dom_node *root,
	struct dom_node *node)
{
	/* Ascend until a following sibling exists within the original common ancestor. */
	while (node != root) {
		if (node->next != NULL)
			return node->next;
		node = node->parent;
	}

	/* Succeeded: traversal of the ordinary common ancestor is complete. */
	return NULL;
}

/* Clones a genuine native interval into a Fragment belonging to its current start owner. */
static int
range_clone_contents(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct range_state *state;
	struct dom_node *fragment;
	struct vm_cell *state_root;
	struct range_node_roots node_roots;
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Private native state precedes allocation and ignores visible boundary properties. */
	status = range_this(realm, receiver, &state);
	if (status != 0)
		return status;

	/* State retains the complete original graph; output and pending copies retain new participants. */
	state_root = &state->cell;
	status = vm_heap_add_root(realm->heap, &state_root);
	if (status != 0)
		return status;
	node_roots.nodes[0] = NULL;
	node_roots.nodes[1] = NULL;
	node_roots.nodes[2] = NULL;
	node_roots.nodes[3] = NULL;
	node_roots.nodes[4] = NULL;
	node_roots.nodes[5] = NULL;
	status = vm_root_add(realm->heap, range_nodes_visit, &node_roots, VM_ROOT_FIXED_ONLY);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &state_root);
		return status;
	}

	/* The actual current start Document supplies Fragment ownership independently of the creator. */
	fragment = dom_fragment_create(state->start.node->document);
	if (fragment == NULL) {
		vm_root_remove(realm->heap, range_nodes_visit, &node_roots);
		vm_heap_remove_root(realm->heap, &state_root);
		return ENOMEM;
	}

	/* Retain every copied shell and linked descendant before further allocation. */
	node_roots.nodes[0] = fragment;
	status = range_clone_interval(realm, state->start, state->end, fragment, &node_roots.nodes[1]);
	if (status != 0) {
		vm_root_remove(realm->heap, range_nodes_visit, &node_roots);
		vm_heap_remove_root(realm->heap, &state_root);
		return status;
	}

	/* A copy of a template's contents is of their inert document too; another one's images start loading. */
	if (bind_template_inert(state->start.node))
		fragment->flags |= DOM_NODE_TEMPLATE_INERT;
	status = bind_images_adopted(fragment);
	if (status != 0) {
		vm_root_remove(realm->heap, range_nodes_visit, &node_roots);
		vm_heap_remove_root(realm->heap, &state_root);
		return status;
	}

	/* The copied custom elements are built before the call returns; wrapping retains the Fragment through wrapper allocation. */
	window = bind_window_of(realm);
	status = bind_mutation_made(window, fragment);
	if (status == 0)
		status = bind_wrap(window, fragment, result);
	vm_root_remove(realm->heap, range_nodes_visit, &node_roots);
	vm_heap_remove_root(realm->heap, &state_root);
	if (status != 0)
		return status;

	/* Succeeded: the caller receives a complete independent native content graph. */
	return 0;
}

/* Copies exact UTF16 selection into a distinct node of the source's genuine native kind. */
static int
range_clone_slice(
	struct vm_realm *realm,
	struct dom_node *source,
	uint32_t begin,
	uint32_t end,
	struct dom_node *output,
	struct dom_node **pending)
{
	struct dom_node *copy;
	int status;

	/* The shared helper preserves native character kind and exact same-owner data. */
	status = bind_clone_node(realm, source->document, source, 0, NULL, &copy);
	if (status != 0)
		return status;
	*pending = copy;

	/* Prefix deletion and retained suffix truncation do not allocate after copying. */
	status = dom_text_replace(copy, 0, begin, NULL, 0);
	if (status != 0)
		return status;
	status = dom_text_truncate(copy, (size_t)end - begin);
	if (status != 0)
		return status;

	/* Even an empty selected slice retains its genuine Text or Comment node identity. */
	dom_append_child(output, copy);

	/* Succeeded: the selected exact code units belong to the linked independent copy. */
	return 0;
}

/* Identifies fully contained native nodes using strict boundary ordering in one ordinary tree. */
static int
range_contained(
	struct dom_node *node,
	struct range_point start,
	struct range_point end)
{
	struct range_point point;
	size_t length;
	int order;

	/* A node's first internal point must follow the interval's start. */
	point.node = node;
	point.offset = 0;
	order = range_compare(point, start);
	if (order <= 0)
		return 0;

	/* Supported interval graphs represent every native length with an unsigned boundary offset. */
	length = range_length(node);
	if (length > UINT32_MAX)
		return 0;
	point.offset = (uint32_t)length;
	order = range_compare(point, end);
	if (order >= 0)
		return 0;

	/* Succeeded: both internal boundary points lie strictly inside this native interval. */
	return 1;
}

/* Prepares one immutable interval after handling collapsed or same-character selections. */
static int
range_clone_prepare(
	struct vm_realm *realm,
	struct range_point start,
	struct range_point end,
	struct dom_node *output,
	struct range_clone_frame *frame,
	struct dom_node **pending)
{
	struct dom_node *ancestor;
	struct dom_node *child;
	int contained;
	int status;

	/* Exhausted frames have no next child, including exact collapsed intervals. */
	frame->start = start;
	frame->end = end;
	frame->output = output;
	frame->next = NULL;
	if (start.node == end.node && start.offset == end.offset)
		return 0;

	/* CharacterData in one container is copied as an exact selected native slice. */
	if (start.node == end.node &&
	    (start.node->type == DOM_TEXT ||
	        start.node->type == DOM_CDATA_SECTION ||
	        start.node->type == DOM_PROCESSING_INSTRUCTION ||
	        start.node->type == DOM_COMMENT)) {
		status = range_clone_slice(realm, start.node, start.offset, end.offset, output, pending);
		if (status != 0)
			return status;

		/* Succeeded: this interval needs no child traversal frame. */
		return 0;
	}

	/* Actual parent graphs determine the common ancestor without visible property access. */
	ancestor = range_ancestor(start.node, end.node);
	if (ancestor == NULL)
		return EINVAL;

	/* Preflight every contained doctype before any child clone can change conservative generation. */
	for (child = ancestor->first_child; child != NULL; child = child->next) {
		contained = range_contained(child, start, end);
		if (contained && child->type == DOM_DOCUMENT_TYPE) {
			status = bind_throw_dom(realm, "HierarchyRequestError", "Range contents cannot contain a DocumentType.");
			return status;
		}
	}

	/* The immutable interval traverses direct children in actual tree order. */
	frame->next = ancestor->first_child;

	/* Succeeded: native preflight and the complete ordinary traversal boundary are ready. */
	return 0;
}

/* Copies all partial shells and fully contained subtrees without recursive interval descent. */
static int
range_clone_interval(
	struct vm_realm *realm,
	struct range_point start,
	struct range_point end,
	struct dom_node *output,
	struct dom_node **pending)
{
	struct wb_vector frames;
	struct range_clone_frame initial;
	struct range_clone_frame child_frame;
	struct range_clone_frame *frame;
	struct range_point child_start;
	struct range_point child_end;
	struct dom_node *child;
	struct dom_node *copy;
	size_t length;
	int contains_start;
	int contains_end;
	int contained;
	int status;

	/* Checked native vector storage owns traversal only; participant graphs have explicit roots. */
	wb_vector_init(&frames, sizeof(struct range_clone_frame));
	status = range_clone_prepare(realm, start, end, output, &initial, pending);
	if (status != 0) {
		wb_vector_release(&frames);
		return status;
	}

	/* Retain the initial traversal in checked native storage. */
	status = wb_vector_push(&frames, &initial);
	if (status != 0) {
		wb_vector_release(&frames);
		return status;
	}

	/* Each unfinished interval resumes its following sibling after a partial child frame retires. */
	while (frames.count != 0) {
		frame = wb_vector_at(&frames, frames.count - 1U);
		child = frame->next;
		if (child == NULL) {
			wb_vector_pop(&frames);
			continue;
		}

		/* Advance the source frame before a push can invalidate its C vector address. */
		frame->next = child->next;
		contains_start = dom_is_inclusive_ancestor(child, frame->start.node);
		contains_end = dom_is_inclusive_ancestor(child, frame->end.node);

		/* Partially contained branches retain a shallow shell even when their selected contents are empty. */
		if (contains_start || contains_end) {
			/* Supported native lengths fit the unsigned interval tuples constructed below. */
			length = range_length(child);
			if (length > UINT32_MAX) {
				wb_vector_release(&frames);
				return EINVAL;
			}

			/* A start branch ends at its complete child boundary unless it also contains the end. */
			child_start.node = child;
			child_start.offset = 0;
			if (contains_start)
				child_start = frame->start;

			/* An end branch begins at zero and ends at the original immutable end tuple. */
			child_end.node = child;
			child_end.offset = (uint32_t)length;
			if (contains_end)
				child_end = frame->end;

			/* Partial character nodes preserve exact slice identity, including zero selected code units. */
			if (child->type == DOM_TEXT ||
			    child->type == DOM_CDATA_SECTION ||
			    child->type == DOM_PROCESSING_INSTRUCTION ||
			    child->type == DOM_COMMENT) {
				status = range_clone_slice(realm, child, child_start.offset, child_end.offset, frame->output, pending);
				if (status != 0) {
					wb_vector_release(&frames);
					return status;
				}

				/* This complete character slice has no descendant frame. */
				continue;
			}

			/* Complete shallow initialization preserves native names, attributes and supported control state. */
			status = bind_clone_node(realm, child->document, child, 0, NULL, &copy);
			if (status != 0) {
				wb_vector_release(&frames);
				return status;
			}

			/* Output ownership protects the shell through preparation, allocation and subsequent descent. */
			*pending = copy;
			dom_append_child(frame->output, copy);
			status = range_clone_prepare(realm, child_start, child_end, copy, &child_frame, pending);
			if (status != 0) {
				wb_vector_release(&frames);
				return status;
			}

			/* The next descent can move vector storage, so the old frame is no longer used. */
			status = wb_vector_push(&frames, &child_frame);
			if (status != 0) {
				wb_vector_release(&frames);
				return status;
			}

			/* Resume this source sibling only after the partial child frame finishes. */
			continue;
		}

		/* Fully contained children copy their complete ordinary and supported template graphs. */
		contained = range_contained(child, frame->start, frame->end);
		if (contained) {
			status = bind_clone_node(realm, child->document, child, 1, NULL, &copy);
			if (status != 0) {
				wb_vector_release(&frames);
				return status;
			}

			/* Retain the complete deep copy before its native link joins the output graph. */
			*pending = copy;
			dom_append_child(frame->output, copy);
		}
	}

	/* All interval frames are finished; only the complete rooted output graph remains. */
	wb_vector_release(&frames);

	/* Succeeded: native contents are copied in ordinary tree order with exact partial shells. */
	return 0;
}

/* Reads the actual native startContainer through the shared boundary accessor. */
static int
range_startContainer(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Native state branding is independent of mutable wrapper properties. */
	status = range_read(realm, receiver, RANGE_START_CONTAINER, result);
	if (status != 0)
		return status;

	/* Succeeded: the requested native boundary property is available. */
	return 0;
}

/* Reads the actual native endContainer through the shared boundary accessor. */
static int
range_endContainer(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Native state branding is independent of mutable wrapper properties. */
	status = range_read(realm, receiver, RANGE_END_CONTAINER, result);
	if (status != 0)
		return status;

	/* Succeeded: the requested native boundary property is available. */
	return 0;
}

/* Reads the actual native startOffset through the shared boundary accessor. */
static int
range_startOffset(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Native state branding is independent of mutable wrapper properties. */
	status = range_read(realm, receiver, RANGE_START_OFFSET, result);
	if (status != 0)
		return status;

	/* Succeeded: the requested native boundary property is available. */
	return 0;
}

/* Reads the actual native endOffset through the shared boundary accessor. */
static int
range_endOffset(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Native state branding is independent of mutable wrapper properties. */
	status = range_read(realm, receiver, RANGE_END_OFFSET, result);
	if (status != 0)
		return status;

	/* Succeeded: the requested native boundary property is available. */
	return 0;
}

/* Reads the actual native collapsed through the shared boundary accessor. */
static int
range_collapsed(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Native state branding is independent of mutable wrapper properties. */
	status = range_read(realm, receiver, RANGE_COLLAPSED, result);
	if (status != 0)
		return status;

	/* Succeeded: the requested native boundary property is available. */
	return 0;
}

/* Reads the actual native commonAncestorContainer through the shared boundary accessor. */
static int
range_commonAncestorContainer(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Native state branding is independent of mutable wrapper properties. */
	status = range_read(realm, receiver, RANGE_ANCESTOR, result);
	if (status != 0)
		return status;

	/* Succeeded: the requested native boundary property is available. */
	return 0;
}

/* Applies setStart using current native node identity, ancestry and offsets. */
static int
range_setStart(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The shared path validates typed arguments and retains conversion participants. */
	status = range_change(realm, receiver, args, count, RANGE_START, result);
	if (status != 0)
		return status;

	/* Succeeded: the requested boundary operation has updated genuine native state. */
	return 0;
}

/* Applies setEnd using current native node identity, ancestry and offsets. */
static int
range_setEnd(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The shared path validates typed arguments and retains conversion participants. */
	status = range_change(realm, receiver, args, count, RANGE_END, result);
	if (status != 0)
		return status;

	/* Succeeded: the requested boundary operation has updated genuine native state. */
	return 0;
}

/* Applies setStartBefore using current native node identity, ancestry and offsets. */
static int
range_setStartBefore(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The shared path validates typed arguments and retains conversion participants. */
	status = range_change(realm, receiver, args, count, RANGE_START_BEFORE, result);
	if (status != 0)
		return status;

	/* Succeeded: the requested boundary operation has updated genuine native state. */
	return 0;
}

/* Applies setStartAfter using current native node identity, ancestry and offsets. */
static int
range_setStartAfter(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The shared path validates typed arguments and retains conversion participants. */
	status = range_change(realm, receiver, args, count, RANGE_START_AFTER, result);
	if (status != 0)
		return status;

	/* Succeeded: the requested boundary operation has updated genuine native state. */
	return 0;
}

/* Applies setEndBefore using current native node identity, ancestry and offsets. */
static int
range_setEndBefore(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The shared path validates typed arguments and retains conversion participants. */
	status = range_change(realm, receiver, args, count, RANGE_END_BEFORE, result);
	if (status != 0)
		return status;

	/* Succeeded: the requested boundary operation has updated genuine native state. */
	return 0;
}

/* Applies setEndAfter using current native node identity, ancestry and offsets. */
static int
range_setEndAfter(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The shared path validates typed arguments and retains conversion participants. */
	status = range_change(realm, receiver, args, count, RANGE_END_AFTER, result);
	if (status != 0)
		return status;

	/* Succeeded: the requested boundary operation has updated genuine native state. */
	return 0;
}

/* Applies selectNode using current native node identity, ancestry and offsets. */
static int
range_selectNode(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The shared path validates typed arguments and retains conversion participants. */
	status = range_change(realm, receiver, args, count, RANGE_SELECT_NODE, result);
	if (status != 0)
		return status;

	/* Succeeded: the requested boundary operation has updated genuine native state. */
	return 0;
}

/* Applies selectNodeContents using current native node identity, ancestry and offsets. */
static int
range_selectNodeContents(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The shared path validates typed arguments and retains conversion participants. */
	status = range_change(realm, receiver, args, count, RANGE_SELECT_CONTENTS, result);
	if (status != 0)
		return status;

	/* Succeeded: the requested boundary operation has updated genuine native state. */
	return 0;
}

/* Retains creator and current endpoint Documents through the actual native node graph. */
static void
range_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct range_state *state;

	/* Each native endpoint can belong to an owner distinct from the range's original creator. */
	state = (struct range_state *)cell;
	if (state->document != NULL)
		vm_visit_fixed(visitor, &state->document->node.cell);
	if (state->start.node != NULL)
		vm_visit_fixed(visitor, &state->start.node->cell);
	if (state->end.node != NULL)
		vm_visit_fixed(visitor, &state->end.node->cell);
	if (state->start.child != NULL)
		vm_visit_fixed(visitor, &state->start.child->cell);
	if (state->end.child != NULL)
		vm_visit_fixed(visitor, &state->end.child->cell);
}

/* Publishes a complete native range through its actual Document's relevant interface prototype. */
static int
range_create(
	struct vm_realm *realm,
	struct dom_document *document,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_object *prototype;
	struct vm_object *wrapper;
	struct range_state *state;
	struct vm_cell *roots[2];
	vm_value snapshot;
	size_t mark;
	int status;

	/* A foreign heap cannot share traced native cells with this embedding. */
	if (document->heap != realm->heap)
		return EINVAL;

	/* Root the creator and the pending state before either native allocation. */
	roots[0] = &document->node.cell;
	roots[1] = NULL;
	status = vm_heap_add_root(realm->heap, &roots[0]);
	if (status != 0)
		return status;

	/* Unwind the creator slot if registration of the pending state fails. */
	status = vm_heap_add_root(realm->heap, &roots[1]);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &roots[0]);
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &snapshot);

	/* XML factory snapshots remain independent of any current Window view. */
	if (document->binding_prototypes != NULL) {
		status = vm_object_get(realm->heap, document->binding_prototypes, vm_value_int32(BIND_RANGE), &snapshot);
		if (status != 0) {
			range_unroot(realm->heap, roots, 2);
			return vm_pin_return(realm->heap, mark, status);
		}

		/* Missing prototypes cannot publish a partly initialized native factory result. */
		if (snapshot == VM_VALUE_UNDEFINED) {
			range_unroot(realm->heap, roots, 2);
			return vm_pin_return(realm->heap, mark, EINVAL);
		}

		/* The actual XML factory snapshot owns this concrete native prototype. */
		prototype = vm_object_of(snapshot);
	} else {
		/* Borrowed factories use the receiver's actual owner before the caller fallback. */
		window = bind_document_window(document);

		/* A receiver without a view uses the invoking binding owner as its fallback. */
		if (window == NULL)
			window = bind_window_of(realm);

		/* An embedding without a binding owner cannot provide native interface methods. */
		if (window == NULL) {
			range_unroot(realm->heap, roots, 2);
			return vm_pin_return(realm->heap, mark, EINVAL);
		}

		/* The receiver Document chooses the concrete interface from its actual Window. */
		prototype = window->prototypes[BIND_RANGE];
	}

	/* The initialized state becomes rooted before the wrapper allocation can collect. */
#if VM_HEAP_NEW
	state = (struct range_state *)(void *)vm_native_new(document->heap, &range_class, sizeof(*state));
#else
	state = vm_heap_alloc(document->heap, &range_type, sizeof(*state));
#endif
	if (state == NULL) {
		range_unroot(realm->heap, roots, 2);
		return vm_pin_return(realm->heap, mark, ENOMEM);
	}

	/* Initialize both boundaries before publishing this traced state. */
	state->document = document;
	state->start.node = &document->node;
	state->start.offset = 0;
	state->start.child = NULL;
	state->end = state->start;
	state->subscription = NULL;
	roots[1] = &state->cell;

	/* Register only a weak removal edge after the rooted native state is fully initialized. */
	status = range_commit(state, state->start, state->end);
	if (status != 0) {
		range_unroot(realm->heap, roots, 2);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Only a complete native graph is published as a branded platform object. */
	wrapper = vm_object_create(document->heap, prototype);
	if (wrapper == NULL) {
		range_unroot(realm->heap, roots, 2);
		return vm_pin_return(realm->heap, mark, ENOMEM);
	}

	/* Publish the complete state with a private native platform brand. */
	wrapper->kind = VM_KIND_PLATFORM;
	wrapper->internal = vm_value_cell(state);
	*result = vm_value_cell(wrapper);
	range_unroot(realm->heap, roots, 2);

	/* Succeeded: the result wrapper now owns its native creator and endpoint graph. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Constructs a range at the current global object's actual associated Document. */
static int
range_construct(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(receiver);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The constructor ignores extra arguments and obtains only the actual current binding owner. */
	window = bind_window_of(realm);
	if (window == NULL)
		return EINVAL;

	/* Publish the complete independent range at the associated Document start. */
	status = range_create(realm, window->document, result);
	if (status != 0)
		return status;

	/* Succeeded: new Range() is collapsed at its current Window's Document start. */
	return 0;
}

/* Rejects prototype lookalikes and platform objects whose native cell is not a range. */
static int
range_this(
	struct vm_realm *realm,
	vm_value receiver,
	struct range_state **out)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int actual;
	int status;

	/* Only a real platform object can carry a private range state. */
	actual = vm_value_is_object(receiver);
	if (!actual) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Inspect actual platform storage independently of the visible prototype chain. */
	object = vm_object_of(receiver);
	actual = vm_value_is_cell(object->internal);
	if (object->kind != VM_KIND_PLATFORM || !actual) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* A genuine Node or iterator cannot borrow native range accessors. */
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &range_class.cell) {
#else
	if (cell->type != &range_type) {
#endif
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the caller may operate on this genuine private native boundary state. */
	*out = (struct range_state *)cell;
	return 0;
}

/* Reads a genuine native boundary field while wrapping actual current node owners. */
static int
range_read(
	struct vm_realm *realm,
	vm_value receiver,
	enum range_field field,
	vm_value *result)
{
	struct range_state *state;
	struct dom_node *node;
	struct bind_window *window;
	int collapsed;
	int status;

	/* Native brands precede current endpoint and common-ancestor observations. */
	status = range_this(realm, receiver, &state);
	if (status != 0)
		return status;

	/* Unsigned offsets use exact Number values even above the signed-int32 boundary. */
	if (field == RANGE_START_OFFSET || field == RANGE_END_OFFSET) {
		/* Choose the requested native unsigned offset without consulting wrapper properties. */
		if (field == RANGE_START_OFFSET) {
			*result = vm_value_number((double)state->start.offset);
		} else {
			*result = vm_value_number((double)state->end.offset);
		}

		/* Succeeded: the actual unsigned endpoint offset has no signed alias. */
		return 0;
	}

	/* Collapsed depends on both actual native containers and offsets. */
	if (field == RANGE_COLLAPSED) {
		collapsed = 0;
		if (state->start.node == state->end.node && state->start.offset == state->end.offset)
			collapsed = 1;

		/* Publish the callback-free native equality observation. */
		*result = vm_value_boolean(collapsed);

		/* Succeeded: script-visible endpoint expandos have no effect on native equality. */
		return 0;
	}

	/* Node wrappers resolve their actual Document view or private XML snapshot. */
	node = state->start.node;
	if (field == RANGE_END_CONTAINER)
		node = state->end.node;

	/* The common container follows the deepest actual shared ancestry. */
	if (field == RANGE_ANCESTOR)
		node = range_ancestor(state->start.node, state->end.node);

	/* Wrap the actual current node owner using the invoking binding as its fallback. */
	window = bind_window_of(realm);
	status = bind_wrap_or_null(window, node, result);
	if (status != 0)
		return status;

	/* Succeeded: actual container identity is preserved across borrowed getter calls. */
	return 0;
}

/* Applies typed boundary methods while protecting every participant through offset conversion. */
static int
range_change(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	enum range_action action,
	vm_value *result)
{
	struct range_state *state;
	struct dom_node *node;
	struct vm_cell *roots[3];
	vm_value offset;
	unsigned required;
	unsigned index;
	int cell;
	int status;

	/* Native receiver branding precedes required argument and WebIDL conversions. */
	*result = VM_VALUE_UNDEFINED;
	status = range_this(realm, receiver, &state);
	if (status != 0)
		return status;

	/* Explicit endpoint setters require an offset in addition to the typed Node. */
	required = 1;
	if (action == RANGE_START || action == RANGE_END)
		required = 2;

	/* Missing required arguments reject before observable numeric conversion. */
	if (count < required) {
		status = vm_throw_type_error(realm, "The range operation is missing a required argument.");
		return status;
	}

	/* The first typed Node is established before numeric conversion of the second argument. */
	status = bind_argument_node(realm, args[0], &node);
	if (status != 0)
		return status;

	/* Cells from another collector cannot participate in this native boundary graph. */
	if (node->document->heap != realm->heap)
		return EINVAL;

	/* Retain genuine native state and every cell-valued participant in conversion. */
	offset = js_argument(args, count, 1);
	roots[0] = &state->cell;
	roots[1] = &node->cell;
	roots[2] = NULL;
	cell = vm_value_is_cell(offset);
	if (cell)
		roots[2] = vm_value_as_cell(offset);

	/* Reentrant conversion may detach endpoints, target and argument from all other roots. */
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0) {
			range_unroot(realm->heap, roots, index);
			return status;
		}
	}

	/* Resolve actual current node length, parent and ancestry only after conversion. */
	status = range_execute(realm, state, node, args, count, action);
	range_unroot(realm->heap, roots, 3);
	if (status != 0)
		return status;

	/* Succeeded: native endpoints are updated and no temporary root slot remains registered. */
	return 0;
}

/* Resolves one operation's current target container and offset without consulting script fields. */
static int
range_execute(
	struct vm_realm *realm,
	struct range_state *state,
	struct dom_node *node,
	const vm_value *args,
	unsigned count,
	enum range_action action)
{
	struct dom_node *parent;
	struct range_point start;
	struct range_point end;
	size_t length;
	size_t position;
	uint32_t offset;
	int status;

	/* Explicit endpoint offsets undergo exactly one WebIDL unsigned-long conversion. */
	if (action == RANGE_START || action == RANGE_END) {
		status = vm_to_uint32(realm, js_argument(args, count, 1), &offset);
		if (status != 0)
			return status;

		/* Validate the converted point against current native type, length and ordering. */
		status = range_apply(realm, state, node, offset, action);
		if (status != 0)
			return status;

		/* Succeeded: current converted boundary ordering is reflected in native state. */
		return 0;
	}

	/* Contents selection rejects doctypes before reading their otherwise empty native length. */
	if (action == RANGE_SELECT_CONTENTS) {
		if (node->type == DOM_DOCUMENT_TYPE) {
			status = bind_throw_dom(realm, "InvalidNodeTypeError", "A doctype cannot contain range boundaries.");
			return status;
		}

		/* Character data uses UTF16 units; ordinary containers use actual current children. */
		length = range_length(node);
		if (length > UINT32_MAX)
			return EOVERFLOW;

		/* Commit the complete current contents interval only after validating its native length. */
		start.node = node;
		start.offset = 0;
		end.node = node;
		end.offset = (uint32_t)length;
		status = range_commit(state, start, end);
		if (status != 0)
			return status;

		/* Succeeded: the complete current node contents supply both native boundaries. */
		return 0;
	}

	/* Relative boundaries and selectNode require an actual current parent. */
	parent = node->parent;
	if (parent == NULL) {
		status = bind_throw_dom(realm, "InvalidNodeTypeError", "A parentless node has no surrounding boundary.");
		return status;
	}

	/* Resolve the current surrounding child interval before mutating either endpoint. */
	position = range_index(node);
	if (position >= UINT32_MAX)
		return EOVERFLOW;
	offset = (uint32_t)position;

	/* Selecting a node preserves its parent's complete one-child interval. */
	if (action == RANGE_SELECT_NODE) {
		start.node = parent;
		start.offset = offset;
		end.node = parent;
		end.offset = offset + 1U;
		status = range_commit(state, start, end);
		if (status != 0)
			return status;

		/* Succeeded: the native selection surrounds exactly this actual current child. */
		return 0;
	}

	/* After-boundaries count the supplied node itself; before-boundaries do not. */
	if (action == RANGE_START_AFTER || action == RANGE_END_AFTER)
		offset++;

	/* Choose which endpoint this relative boundary operation updates. */
	if (action == RANGE_START_BEFORE || action == RANGE_START_AFTER) {
		action = RANGE_START;
	} else {
		action = RANGE_END;
	}

	/* Validate and order the actual parent boundary before its native commit. */
	status = range_apply(realm, state, parent, offset, action);
	if (status != 0)
		return status;

	/* Succeeded: actual parent/index ancestry determines the relative native boundary. */
	return 0;
}

/* Validates a current native point before preserving or collapsing the opposite endpoint. */
static int
range_apply(
	struct vm_realm *realm,
	struct range_state *state,
	struct dom_node *node,
	uint32_t offset,
	enum range_action action)
{
	struct range_point point;
	struct range_point other;
	struct range_point start;
	struct range_point end;
	struct dom_node *root;
	struct dom_node *other_root;
	size_t length;
	int collapse;
	int comparison;
	int status;

	/* Actual invalid container type precedes native index validation. */
	if (node->type == DOM_DOCUMENT_TYPE) {
		status = bind_throw_dom(realm, "InvalidNodeTypeError", "A doctype cannot contain range boundaries.");
		return status;
	}

	/* Validate the requested offset against the current native container length. */
	length = range_length(node);
	if ((size_t)offset > length) {
		char message[160];

		if (node->type == DOM_TEXT || node->type == DOM_CDATA_SECTION ||
		    node->type == DOM_COMMENT || node->type == DOM_PROCESSING_INSTRUCTION)
			snprintf(message, sizeof(message),
			    "Failed to execute '%s' on 'Range': The offset %u is larger than the node's length (%lu).",
			    action == RANGE_START ? "setStart" : "setEnd",
			    (unsigned)offset, (unsigned long)length);
		else
			snprintf(message, sizeof(message),
			    "Failed to execute '%s' on 'Range': There is no child at offset %u.",
			    action == RANGE_START ? "setStart" : "setEnd", (unsigned)offset);
		status = bind_throw_dom(realm, "IndexSizeError", message);
		return status;
	}

	/* Prepare the requested native tuple and identify the opposite endpoint. */
	point.node = node;
	point.offset = offset;
	other = state->start;
	if (action == RANGE_START)
		other = state->end;

	/* Different current tree roots collapse the opposite endpoint regardless of creation Document. */
	root = range_root(node);
	other_root = range_root(other.node);
	collapse = 0;
	if (root != other_root) {
		collapse = 1;
	} else {
		comparison = range_compare(point, other);
		if (action == RANGE_START && comparison > 0)
			collapse = 1;

		/* An end before its existing start collapses the start to that requested end. */
		if (action == RANGE_END && comparison < 0)
			collapse = 1;
	}

	/* Prepare both prospective tuples before any checked subscription replacement. */
	start = state->start;
	end = state->end;
	if (action == RANGE_START) {
		/* A crossed or disconnected start replaces the opposite endpoint. */
		if (collapse)
			end = point;

		/* The requested start defines the prospective current owner. */
		start = point;
	} else {
		/* A crossed or disconnected end replaces the opposite endpoint. */
		if (collapse)
			start = point;

		/* The requested end preserves the start's owner unless both points collapse. */
		end = point;
	}

	/* Subscription preparation can fail without exposing either prospective boundary. */
	status = range_commit(state, start, end);
	if (status != 0)
		return status;

	/* Succeeded: both native endpoint fields preserve the requested current boundary relation. */
	return 0;
}

/* Collapses to the actual start when true, otherwise to the actual end without numeric conversion. */
static int
range_collapse(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct range_state *state;
	struct range_point point;
	int start;
	int status;

	/* Native receiver validation precedes the callback-free optional Boolean conversion. */
	*result = VM_VALUE_UNDEFINED;
	status = range_this(realm, receiver, &state);
	if (status != 0)
		return status;

	/* Optional Boolean conversion chooses the original start or the default end without user callbacks. */
	start = vm_to_boolean(js_argument(args, count, 0));
	if (start) {
		point = state->start;
	} else {
		point = state->end;
	}

	/* Reassociate the current start container without changing the original creator. */
	status = range_commit(state, point, point);
	if (status != 0)
		return status;

	/* Succeeded: both endpoint tuples now equal the selected original native tuple. */
	return 0;
}

/* Preserves legacy detach as a branded no-op without invalidating native boundaries. */
static int
range_detach(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct range_state *state;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Detach has no active/inactive lifecycle flag and does not release the endpoint graph. */
	status = range_this(realm, receiver, &state);
	if (status != 0)
		return status;

	/* Succeeded: this genuine range remains usable after the compatibility no-op. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Clones genuine native points into a separately owned live state in the source's relevant realm. */
static int
range_clone(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct range_state *source;
	struct range_state *copy;
	struct vm_object *wrapper;
	struct vm_cell *roots[2];
	vm_value cloned;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Source creator and native fields remain authoritative after wrapper prototype pollution. */
	*result = VM_VALUE_UNDEFINED;
	status = range_this(realm, receiver, &source);
	if (status != 0)
		return status;

	/* Protect source points and pending publication through real factory allocation and collection. */
	roots[0] = &source->cell;
	roots[1] = NULL;
	status = vm_heap_add_root(realm->heap, &roots[0]);
	if (status != 0)
		return status;

	/* The second slot keeps a complete pending wrapper separate from the public result. */
	status = vm_heap_add_root(realm->heap, &roots[1]);
	if (status != 0) {
		range_unroot(realm->heap, roots, 1);
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &cloned);

	/* Ordinary and borrowed calls both choose the source's original Document/XML prototype owner. */
	cloned = VM_VALUE_UNDEFINED;
	status = range_create(realm, source->document, &cloned);
	if (status != 0) {
		range_unroot(realm->heap, roots, 2);
		return status;
	}

	/* The new wrapper privately owns a distinct initialized native state and weak token. */
	roots[1] = vm_value_as_cell(cloned);
	wrapper = vm_object_of(vm_value_cell(roots[1]));
	copy = (struct range_state *)vm_value_as_cell(wrapper->internal);
	status = range_commit(copy, source->start, source->end);
	if (status != 0) {
		range_unroot(realm->heap, roots, 2);
		return status;
	}

	/* Publish only the complete independently live clone after its current-owner subscription agrees. */
	*result = cloned;
	range_unroot(realm->heap, roots, 2);

	/* Succeeded: future setters and removals can update either native range independently. */
	return 0;
}

/* Converts numeric mode before the typed source, then compares actual current native points without mutation. */
static int
range_compare_boundaries(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct range_state *state;
	struct range_state *source;
	struct range_point point;
	struct range_point other;
	struct dom_node *root;
	struct dom_node *source_root;
	struct vm_cell *roots[3];
	uint32_t converted;
	unsigned how;
	unsigned index;
	int cell;
	int comparison;
	int status;

	/* Genuine receiver identity precedes all required argument and mode conversions. */
	*result = VM_VALUE_UNDEFINED;
	status = range_this(realm, receiver, &state);
	if (status != 0)
		return status;

	/* Both mode and source are required even when an omitted value could numerically become zero. */
	if (count < 2U) {
		status = vm_throw_type_error(realm, "Boundary comparison requires a mode and a Range.");
		return status;
	}

	/* The source wrapper may lose all other references during first-argument numeric conversion. */
	roots[0] = &state->cell;
	roots[1] = NULL;
	roots[2] = NULL;
	cell = vm_value_is_cell(args[0]);
	if (cell)
		roots[1] = vm_value_as_cell(args[0]);

	/* Retain a genuine source or an unconverted cell before its later typed-interface conversion. */
	cell = vm_value_is_cell(args[1]);
	if (cell)
		roots[2] = vm_value_as_cell(args[1]);

	/* Every partially registered slot unwinds before an allocation failure returns. */
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0) {
			range_unroot(realm->heap, roots, index);
			return status;
		}
	}

	/* Low sixteen bits implement unsigned-short modulo after exactly one ToNumber conversion. */
	status = vm_to_uint32(realm, args[0], &converted);
	if (status != 0) {
		range_unroot(realm->heap, roots, 3);
		return status;
	}

	/* Typed source conversion follows the first numeric conversion and precedes algorithm errors. */
	how = converted & 0xFFFFU;
	status = range_this(realm, args[1], &source);
	if (status != 0) {
		range_unroot(realm->heap, roots, 3);
		return status;
	}

	/* Unsupported modes reject before checking whether the actual current ordinary roots differ. */
	if (how > 3U) {
		status = bind_throw_dom(realm, "NotSupportedError", "The range comparison mode is unsupported.");
		range_unroot(realm->heap, roots, 3);
		return status;
	}

	/* Conversion callbacks may have changed either range's points or their actual current roots. */
	root = range_root(state->start.node);
	source_root = range_root(source->start.node);
	if (root != source_root) {
		status = bind_throw_dom(realm, "WrongDocumentError", "The ranges have different ordinary roots.");
		range_unroot(realm->heap, roots, 3);
		return status;
	}

	/* Historical mode names order this range's tuple against the source range's tuple. */
	point = state->start;
	other = source->start;
	if (how == 1U || how == 2U)
		point = state->end;

	/* END_TO_END and END_TO_START both select the source's end tuple. */
	if (how == 2U || how == 3U)
		other = source->end;

	/* Native comparison observes current ancestry and unsigned offsets without invoking script. */
	comparison = range_compare(point, other);
	*result = vm_value_int32(comparison);
	range_unroot(realm->heap, roots, 3);

	/* Succeeded: negative, equal or positive order was reported without changing either range. */
	return 0;
}

/* Throws the TypeError of an operation of Range called with too few arguments. */
static int
range_require(
	struct vm_realm *realm,
	const char *operation,
	unsigned required,
	unsigned count)
{
	const char *plural;
	char message[160];
	int status;

	/* Enough arguments. */
	if (count >= required)
		return 0;

	/* One argument, or several. */
	plural = "arguments";
	if (required == 1U)
		plural = "argument";
	snprintf(message, sizeof(message), "Failed to execute '%s' on 'Range': %u %s required, but only %u present.",
		 operation, required, plural, count);
	status = vm_throw_type_error(realm, message);
	return status;
}

/* Takes the node argument of an operation of Range, a TypeError for a value that is no node. */
static int
range_node_argument(
	struct vm_realm *realm,
	const char *operation,
	vm_value value,
	struct dom_node **node)
{
	char message[160];
	int status;

	/* A node, or the error of another kind of value. */
	*node = bind_node_of(value);
	if (*node == NULL) {
		snprintf(message, sizeof(message), "Failed to execute '%s' on 'Range': parameter 1 is not of type 'Node'.", operation);
		status = vm_throw_type_error(realm, message);
		return status;
	}

	/* Cells from another collector cannot be compared with this range's. */
	if ((*node)->document->heap != realm->heap)
		return EINVAL;

	/* Succeeded: the node is found. */
	return 0;
}

/*
 * Takes the (node, offset) point of comparePoint and isPointInRange and tells
 * whether its tree is the range's (same_tree) and, when it is, where it is
 * beside the range (side -1, 0 or 1).  A point of the range's tree must be a
 * valid boundary, or the operation throws.
 */
static int
range_point_argument(
	struct vm_realm *realm,
	const char *operation,
	struct range_state *state,
	const vm_value *args,
	unsigned count,
	int *side,
	int *same_tree)
{
	struct dom_node *node;
	struct dom_node *root;
	struct dom_node *range_tree;
	struct range_point point;
	struct vm_cell *roots[3];
	uint32_t offset;
	unsigned index;
	size_t length;
	char message[160];
	int from_start;
	int from_end;
	int cell;
	int status;

	/* Both arguments, and the node first. */
	status = range_require(realm, operation, 2U, count);
	if (status != 0)
		return status;
	status = range_node_argument(realm, operation, args[0], &node);
	if (status != 0)
		return status;

	/* The range, the node and the offset stay rooted while the offset's conversion runs script. */
	roots[0] = &state->cell;
	roots[1] = &node->cell;
	roots[2] = NULL;
	cell = vm_value_is_cell(args[1]);
	if (cell)
		roots[2] = vm_value_as_cell(args[1]);
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0) {
			range_unroot(realm->heap, roots, index);
			return status;
		}
	}
	status = vm_to_uint32(realm, args[1], &offset);
	range_unroot(realm->heap, roots, 3);
	if (status != 0)
		return status;

	/* A point of another tree is neither before nor after the range. */
	*side = 0;
	*same_tree = 0;
	root = range_root(node);
	range_tree = range_root(state->start.node);
	if (root != range_tree)
		return 0;
	*same_tree = 1;

	/* A doctype holds no boundary, and an offset must be within the node. */
	if (node->type == DOM_DOCUMENT_TYPE) {
		status = range_refuse_node(realm, operation, ((struct dom_doctype *)node)->name);
		return status;
	}
	length = range_length(node);
	if ((size_t)offset > length) {
		snprintf(message, sizeof(message), "Failed to execute '%s' on 'Range': There is no child at offset %u.", operation, (unsigned)offset);
		status = bind_throw_dom(realm, "IndexSizeError", message);
		return status;
	}

	/* Before the start, after the end, or between them. */
	point.node = node;
	point.offset = offset;
	point.child = NULL;
	from_start = range_compare(point, state->start);
	from_end = range_compare(point, state->end);
	if (from_start < 0)
		*side = -1;
	else if (from_end > 0)
		*side = 1;

	/* Succeeded: the point is placed. */
	return 0;
}

/* Throws the InvalidNodeTypeError that names the doctype an operation was given. */
static int
range_refuse_node(
	struct vm_realm *realm,
	const char *operation,
	const struct vm_string *name)
{
	struct wb_buffer message;
	int status;

	/* The message quotes the doctype's name. */
	wb_buffer_init(&message);
	status = wb_buffer_printf(&message, "Failed to execute '%s' on 'Range': The node provided is of type '", operation);
	if (status != 0) {
		wb_buffer_release(&message);
		return status;
	}
	status = vm_string_to_utf8(name, &message);
	if (status != 0) {
		wb_buffer_release(&message);
		return status;
	}
	status = wb_buffer_append_string(&message, "'.");
	if (status != 0) {
		wb_buffer_release(&message);
		return status;
	}

	/* The exception. */
	status = bind_throw_dom(realm, "InvalidNodeTypeError", wb_buffer_string(&message));
	wb_buffer_release(&message);
	return status;
}

/* Reports whether a point is before, within or after the range (comparePoint: -1, 0, 1). */
static int
range_compare_point(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct range_state *state;
	int side;
	int same_tree;
	int status;

	/* The range and the point. */
	*result = VM_VALUE_UNDEFINED;
	status = range_this(realm, receiver, &state);
	if (status != 0)
		return status;
	status = range_point_argument(realm, "comparePoint", state, args, count, &side, &same_tree);
	if (status != 0)
		return status;

	/* A point of another tree cannot be compared. */
	if (!same_tree) {
		status = bind_throw_dom(realm, "WrongDocumentError",
		    "Failed to execute 'comparePoint' on 'Range': The node provided and the Range are not in the same tree.");
		return status;
	}

	/* Succeeded: the side is reported. */
	*result = vm_value_int32(side);
	return 0;
}

/* Reports whether a point is within the range (isPointInRange). */
static int
range_point_in_range(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct range_state *state;
	int side;
	int same_tree;
	int inside;
	int status;

	/* The range and the point. */
	*result = VM_VALUE_UNDEFINED;
	status = range_this(realm, receiver, &state);
	if (status != 0)
		return status;
	status = range_point_argument(realm, "isPointInRange", state, args, count, &side, &same_tree);
	if (status != 0)
		return status;

	/* Within: in the same tree and neither before nor after. */
	inside = 0;
	if (same_tree && side == 0)
		inside = 1;

	/* Succeeded: the answer is reported. */
	*result = vm_value_boolean(inside);
	return 0;
}

/* Reports whether any of a node is within the range (intersectsNode). */
static int
range_intersects_node(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct range_state *state;
	struct dom_node *node;
	struct dom_node *root;
	struct dom_node *range_tree;
	struct range_point before;
	struct range_point after;
	size_t index;
	int from_start;
	int from_end;
	int intersects;
	int status;

	/* The range and the node. */
	*result = VM_VALUE_UNDEFINED;
	status = range_this(realm, receiver, &state);
	if (status != 0)
		return status;
	status = range_require(realm, "intersectsNode", 1U, count);
	if (status != 0)
		return status;
	status = range_node_argument(realm, "intersectsNode", args[0], &node);
	if (status != 0)
		return status;

	/* A node of another tree does not intersect, and the root of the range's tree does. */
	root = range_root(node);
	range_tree = range_root(state->start.node);
	intersects = 0;
	if (root == range_tree) {
		if (node->parent == NULL) {
			intersects = 1;
		} else {
			/* Its start in its parent before the end, and its end after the start. */
			index = range_index(node);
			before.node = node->parent;
			before.offset = (uint32_t)index;
			before.child = NULL;
			after = before;
			after.offset++;
			from_end = range_compare(before, state->end);
			from_start = range_compare(after, state->start);
			if (from_end < 0 && from_start > 0)
				intersects = 1;
		}
	}

	/* Succeeded: the answer is reported. */
	*result = vm_value_boolean(intersects);
	return 0;
}

/* Parses a fragment in the context of the range's start (createContextualFragment). */
static int
range_contextual_fragment(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct range_state *state;
	struct vm_string *string;
	struct dom_node *node;
	struct dom_node *fragment;
	struct vm_cell *roots[3];
	vm_value text;
	size_t mark;
	unsigned index;
	int cell;
	int status;

	/* The range, and the one argument. */
	*result = VM_VALUE_UNDEFINED;
	status = range_this(realm, receiver, &state);
	if (status != 0)
		return status;
	status = range_require(realm, "createContextualFragment", 1U, count);
	if (status != 0)
		return status;

	/* The range and the argument stay rooted while the conversion and the parser run. */
	roots[0] = &state->cell;
	roots[1] = NULL;
	roots[2] = NULL;
	cell = vm_value_is_cell(args[0]);
	if (cell)
		roots[1] = vm_value_as_cell(args[0]);
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0) {
			range_unroot(realm->heap, roots, index);
			return status;
		}
	}

	/* A document that asks for TrustedHTML judges the argument before it is converted; script may run. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &text);
	text = args[0];
	status = bind_trusted_apply(realm, state->start.node->document, &range_contextual_html, &text);
	if (status != 0)
		goto cleanup;
	status = bind_to_string(realm, text, &string);
	if (status != 0)
		goto cleanup;
	roots[1] = &string->cell;

	/* The context is the start as it is now, after the conversion's script. */
	node = state->start.node;
	roots[2] = &node->cell;
	status = bind_markup_contextual_fragment(realm, node, vm_value_cell(string), &fragment);
	if (status != 0)
		goto cleanup;
	roots[2] = &fragment->cell;

	/* The custom elements of the fragment are built before the call returns. */
	status = bind_mutation_made(bind_window_of(realm), fragment);
	if (status != 0)
		goto cleanup;

	/* The fragment's object. */
	status = bind_wrap(bind_window_of(realm), fragment, result);

cleanup:
	/* No root or pin outlives the call. */
	range_unroot(realm->heap, roots, 3);
	status = vm_pin_return(realm->heap, mark, status);
	if (status != 0)
		return status;

	/* Succeeded: the fragment is reported. */
	return 0;
}

/* Copies selected actual Text units before publishing a new independently owned VM string. */
static int
range_stringify(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct range_state *state;
	struct dom_node *root;
	struct dom_node *node;
	struct vm_cell *state_root;
	struct wb_units units;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Native receiver branding excludes prototype lookalikes and visible boundary expandos. */
	status = range_this(realm, receiver, &state);
	if (status != 0)
		return status;

	/* Explicit state ownership also protects native creator/endpoints during final string allocation. */
	state_root = &state->cell;
	status = vm_heap_add_root(realm->heap, &state_root);
	if (status != 0)
		return status;

	/* Ordinary native preorder excludes separate template content and has no depth truncation. */
	wb_units_init(&units);
	root = range_root(state->start.node);
	node = root;
	while (node != NULL) {
		/* Only Text contributes data; comments, tags and layout have no string content here. */
		if (node->type == DOM_TEXT || node->type == DOM_CDATA_SECTION) {
			status = range_append_text(state, (struct dom_character_data *)node, &units);
			if (status != 0) {
				wb_units_release(&units);
				vm_heap_remove_root(realm->heap, &state_root);
				return status;
			}
		}

		/* Native links determine the next actual node without visible childNodes properties. */
		node = range_next_node(root, node);
	}

	/* The copied independent units remain valid even if VM allocation collects unrelated native graphs. */
	status = bind_units(realm, units.data, units.length, result);
	wb_units_release(&units);
	vm_heap_remove_root(realm->heap, &state_root);
	if (status != 0)
		return status;

	/* Succeeded: selected native UTF16 text was published without changing the original range. */
	return 0;
}

/* Appends one full or partial actual Text node while excluding text outside the native interval. */
static int
range_append_text(
	struct range_state *state,
	struct dom_character_data *text,
	struct wb_units *units)
{
	struct range_point point;
	struct dom_node *node;
	size_t begin;
	size_t end;
	size_t count;
	int comparison;
	int status;

	/* This finite foundation uses uint32-representable native points for Text containment. */
	node = &text->node;
	if (text->data.length > UINT32_MAX)
		return EOVERFLOW;

	/* Start and end Text nodes contribute exactly their selected UTF16 suffix, prefix or same-node slice. */
	begin = 0;
	end = text->data.length;
	if (node == state->start.node)
		begin = state->start.offset;

	/* Equal start/end Text containers apply both limits without duplicating their data. */
	if (node == state->end.node)
		end = state->end.offset;

	/* Other Text nodes contribute only when both of their actual native endpoints lie inside the range. */
	if (node != state->start.node && node != state->end.node) {
		point.node = node;
		point.offset = 0;
		comparison = range_compare(point, state->start);
		if (comparison <= 0)
			return 0;

		/* The complete Text interval must also precede the requested native end point. */
		point.offset = (uint32_t)text->data.length;
		comparison = range_compare(point, state->end);
		if (comparison >= 0)
			return 0;
	}

	/* Unsupported stale CharacterData mutation cannot turn invalid native offsets into an out-of-bounds read. */
	if (begin > text->data.length ||
	    end > text->data.length ||
	    begin > end)
		return EINVAL;

	/* Empty intervals avoid pointer arithmetic on an empty native buffer. */
	count = end - begin;
	if (count == 0)
		return 0;

	/* UTF16 concatenation must fit both the native unit count and its byte allocation arithmetic. */
	if (count > SIZE_MAX - units->length)
		return EOVERFLOW;

	/* The buffer's count cannot overflow when converted into bytes for reserve and copy. */
	if (units->length + count > SIZE_MAX / sizeof(uint16_t))
		return EOVERFLOW;

	/* Copy only actual native data after validating the complete selected interval. */
	status = wb_units_append(units, text->data.data + begin, count);
	if (status != 0)
		return status;

	/* Succeeded: this selected Text contributes its exact UTF16 units in tree order. */
	return 0;
}

/* Advances ordinary preorder within one actual root without crossing separate fragments. */
static struct dom_node *
range_next_node(
	struct dom_node *root,
	struct dom_node *node)
{
	/* Descendants precede every following sibling in ordinary native tree order. */
	if (node->first_child != NULL)
		return node->first_child;

	/* Ascend until a following sibling exists inside this actual ordinary root. */
	while (node != root) {
		/* A following sibling is the next node after this complete subtree. */
		if (node->next != NULL)
			return node->next;

		/* The next ancestor may have the next following sibling. */
		node = node->parent;
	}

	/* Succeeded: every actual node within the root has been visited. */
	return NULL;
}

#if VM_HEAP_NEW
/* Releases only the independently owned C token without touching a possibly finalized Document. */
static void
range_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct range_state *state;

	UNUSED_PARAMETER(heap);

	/* Unpublished allocation failures and fully constructed ranges share exact token cleanup. */
	state = (struct range_state *)(void *)native;
	dom_removal_unsubscribe(state->subscription);
	state->subscription = NULL;

	/* Succeeded: no weak Document callback can reach this reclaimed native state. */
	return;
}
#else
/* Releases only the independently owned C token without touching a possibly finalized Document. */
static void
range_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct range_state *state;

	UNUSED_PARAMETER(heap);

	/* Unpublished allocation failures and fully constructed ranges share exact token cleanup. */
	state = (struct range_state *)cell;
	dom_removal_unsubscribe(state->subscription);
	state->subscription = NULL;

	/* Succeeded: no weak Document callback can reach this reclaimed native state. */
	return;
}
#endif

/* Inserts a typed native Node while retaining state and actual mutation participants through host GC. */
static int
range_insert(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct range_state *state;
	struct dom_node *node;
	struct vm_cell *state_root;
	struct range_node_roots node_roots;
	int status;

	/* Genuine Range branding precedes required arguments and typed Node conversion. */
	*result = VM_VALUE_UNDEFINED;
	status = range_this(realm, receiver, &state);
	if (status != 0)
		return status;

	/* A missing incoming Node cannot enter the native insertion algorithm. */
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Range.insertNode requires a Node.");
		return status;
	}

	/* Convert the required native Node before starting the insertion algorithm. */
	status = bind_argument_node(realm, args[0], &node);
	if (status != 0)
		return status;

	/* Incoming native cells must belong to this collector. */
	if (node->document->heap != realm->heap)
		return EINVAL;

	/* Native state and snapshots remain owned even after split or removal changes the current endpoints. */
	state_root = &state->cell;
	status = vm_heap_add_root(realm->heap, &state_root);
	if (status != 0)
		return status;
	node_roots.nodes[0] = node;
	node_roots.nodes[1] = state->start.node;
	node_roots.nodes[2] = NULL;
	node_roots.nodes[3] = NULL;
	node_roots.nodes[4] = NULL;
	node_roots.nodes[5] = NULL;
	status = vm_root_add(realm->heap, range_nodes_visit, &node_roots, VM_ROOT_FIXED_ONLY);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &state_root);
		return status;
	}

	/* Shared actual DOM mutation hooks may collect without an outer VM receiver call frame. */
	status = range_insert_native(realm, state, node, &node_roots);
	vm_root_remove(realm->heap, range_nodes_visit, &node_roots);
	vm_heap_remove_root(realm->heap, &state_root);
	if (status != 0)
		return status;

	/* Succeeded: the actual node or Fragment was inserted and current native collapse was reconciled. */
	return 0;
}

/* Performs validated insertion in the actual start container, never through script-visible point fields. */
static int
range_insert_native(
	struct vm_realm *realm,
	struct range_state *state,
	struct dom_node *node,
	struct range_node_roots *roots)
{
	struct dom_node *container;
	struct dom_node *reference;
	struct dom_node *parent;
	struct range_point end;
	uint32_t index;
	size_t position;
	size_t count;
	int status;

	/* Comment starts, parentless Text and self-container insertion cannot identify an admissible parent. */
	container = state->start.node;
	if (container->type == DOM_COMMENT ||
	    container->type == DOM_PROCESSING_INSTRUCTION ||
	    ((container->type == DOM_TEXT ||
	      container->type == DOM_CDATA_SECTION) &&
	     container->parent == NULL) ||
	    container == node) {
		status = bind_throw_dom(realm, "HierarchyRequestError", "The Range start cannot receive this node.");
		return status;
	}

	/* Text splits at its own reference; other containers use their actual child boundary. */
	if (container->type == DOM_TEXT || container->type == DOM_CDATA_SECTION) {
		reference = container;
	} else {
		/* Only native ordinary child links select the reference at the current offset. */
		reference = container->first_child;
		index = 0;
		while (reference != NULL && index < state->start.offset) {
			reference = reference->next;
			index++;
		}
	}

	/* The reference determines an actual parent that survives later removal and callbacks. */
	parent = container;
	if (reference != NULL) {
		parent = reference->parent;
		roots->nodes[2] = reference;
	}

	/* The actual parent remains alive even if split or removal changes all current endpoint containers. */
	roots->nodes[3] = parent;

	/* Whole pre-insertion validity must succeed before the original Text can be split. */
	status = bind_validate_insert(realm, parent, node, reference);
	if (status != 0)
		return status;

	/* The shared rooted helper returns the actual suffix and repairs every existing live Range. */
	if (container->type == DOM_TEXT || container->type == DOM_CDATA_SECTION) {
		status = bind_split_text(realm, container, state->start.offset, &reference);
		if (status != 0)
			return status;
		roots->nodes[2] = reference;
	}

	/* Moving a node before itself uses its next sibling before original removal occurs. */
	if (reference == node) {
		reference = node->next;
		roots->nodes[2] = reference;
	}

	/* Checked adoption prepares destination ownership before original removal, then detaches exactly once. */
	status = bind_adopt_with_removal(realm, parent, node);
	if (status != 0)
		return status;

	/* Native post-removal links supply the final inserted interval's end position. */
	if (reference == NULL) {
		position = range_length(parent);
	} else {
		/* A callback that invalidated the reference cannot supply an index in this parent. */
		if (reference->parent != parent) {
			status = bind_throw_dom(realm, "NotFoundError", "The Range insertion reference left its parent.");
			return status;
		}

		/* Count the reference only after its actual parent has been verified. */
		position = range_index(reference);
	}

	/* A Fragment contributes its current children rather than one container node. */
	count = 1;
	if (node->type == DOM_DOCUMENT_FRAGMENT)
		count = range_length(node);

	/* This finite native implementation accepts only representable resulting child boundaries. */
	if (position > UINT32_MAX || count > UINT32_MAX - position)
		return EINVAL;
	end.node = parent;
	end.offset = (uint32_t)(position + count);

	/* Ordinary insertion supplies destination repair, checked environment work and actual owner host hooks. */
	status = bind_insert(realm, parent, node, reference);
	if (status != 0)
		return status;

	/* Collapse is tested after actual split, original removal and insertion have repaired this state. */
	if (state->start.node == state->end.node && state->start.offset == state->end.offset) {
		status = range_commit(state, state->start, end);
		if (status != 0)
			return status;
	}

	/* Succeeded: the native Range describes the actual inserted interval when formerly collapsed. */
	return 0;
}

/* The write barrier after the boundaries of a live range moved: the nodes they name, with no allocation since. */
static void
range_barrier(
	struct range_state *state)
{
	struct vm_heap *heap;

	/* A range that was never committed names nothing. */
	if (state->start.node == NULL)
		return;
	heap = state->start.node->document->heap;
	vm_heap_barrier(heap, &state->cell, state->start.node);
	vm_heap_barrier(heap, &state->cell, state->start.child);
	vm_heap_barrier(heap, &state->cell, state->end.node);
	vm_heap_barrier(heap, &state->cell, state->end.child);
}

/* Prepares the actual current Document subscription before publishing either prospective boundary. */
static int
range_commit(
	struct range_state *state,
	struct range_point start,
	struct range_point end)
{
	struct dom_removal_subscription *subscription;
	struct dom_removal_subscription *previous;
	struct dom_document *document;
	struct range_point old_start;
	struct range_point old_end;
	int matches;
	int moved;
	int status;

	/* Actual current endpoint ownership determines removal delivery independently of creation. */
	document = start.node->document;
	subscription = state->subscription;
	matches = dom_removal_matches_document(subscription, document);
	if (!matches) {
		status = dom_removal_subscribe(document, state, range_removed, &subscription);
		if (status != 0)
			return status;

		/* Optional pure repairs follow this same token during checked adoption and finalization. */
		dom_removal_set_updates(subscription, range_inserted, range_data_changed);
		dom_removal_set_split(subscription, range_text_split);
		dom_removal_set_merge(subscription, range_text_merge);
	}

	/* The children that follow the boundaries are found before the commit. */
	start.child = range_child_at(start.node, start.offset);
	end.child = range_child_at(end.node, end.offset);

	/* No script, collector or DOM notification can run between preparation and this native commit. */
	previous = state->subscription;
	old_start = state->start;
	old_end = state->end;
	state->start = start;
	state->end = end;
	range_barrier(state);
	state->subscription = subscription;
	dom_removal_rebind_root(subscription, start.node);

	/* The old weak token is released only after the new native graph and association are complete. */
	if (!matches)
		dom_removal_unsubscribe(previous);

	/* A highlight of the range is painted again where it now stands (this runs no script and no collector). */
	moved = old_start.node != start.node || old_start.offset != start.offset || old_end.node != end.node || old_end.offset != end.offset;
	if (moved)
		bind_highlights_moved(document->view);

	/* Succeeded: both current endpoints and their one weak removal subscription agree. */
	return 0;
}

/* Repairs both endpoints while the original parent, ancestry and sibling links remain intact. */
static void
range_removed(
	void *context,
	struct dom_node *node)
{
	struct range_state *state;
	struct dom_node *parent;
	size_t index;

	/* Parentless operations supply no surrounding boundary and perform no mutation. */
	parent = node->parent;
	if (parent == NULL)
		return;

	/* Inclusive removed descendants relocate before parent offsets are decremented. */
	state = context;
	index = SIZE_MAX;
	range_repair_point(&state->start, node, parent, &index);
	range_repair_point(&state->end, node, parent, &index);
	range_barrier(state);

	/* Only the weak associated node changes during notification; no list or owner count changes. */
	dom_removal_rebind_root(state->subscription, state->start.node);

	/* Succeeded: checked adoption now sees the repaired actual start rather than a removed descendant. */
	return;
}

/* Transfers attached split Text points and advances equal surrounding parent boundaries. */
static void
range_text_split(
	void *context,
	struct dom_node *node,
	struct dom_node *created,
	uint32_t offset)
{
	struct range_state *state;
	struct dom_node *parent;

	/* Detached Text keeps its containers and is repaired only by suffix data truncation. */
	parent = node->parent;
	if (parent == NULL)
		return;

	/* Both native points obey the same special split transfer independently. */
	state = context;
	range_repair_split(&state->start, node, created, parent, offset);
	range_repair_split(&state->end, node, created, parent, offset);
	range_barrier(state);
	dom_removal_rebind_root(state->subscription, state->start.node);

	/* Succeeded: later detached adoption follows the actual post-split start container. */
	return;
}

/* Preserves equal Text offsets while moving following units or an equal parent boundary. */
static void
range_repair_split(
	struct range_point *point,
	struct dom_node *node,
	struct dom_node *created,
	struct dom_node *parent,
	uint32_t offset)
{
	size_t index;

	/* Only units strictly following the split move into the new same-Document Text. */
	if (point->node == node && point->offset > offset) {
		point->node = created;
		point->offset -= offset;
		return;
	}

	/* Only a boundary between the parent's children can move. */
	if (point->node != parent || point->offset == UINT32_MAX)
		return;

	/* Ordinary insertion already repaired greater parent offsets; the equal trailing offset moves once now. */
	if (range_child_known(point)) {
		if (point->child == created) {
			point->offset++;
			point->child = created->next;
		}
		return;
	}
	index = range_index(created);
	if (point->offset == index)
		point->offset++;

	/* Succeeded: unrelated, earlier and equal Text boundaries retain their original tuples. */
	return;
}

/* Transfers boundaries of an absorbed following Text and of its parent position to the surviving Text. */
static void
range_text_merge(
	void *context,
	struct dom_node *node,
	struct dom_node *merged,
	size_t offset)
{
	struct range_state *state;
	struct dom_node *parent;

	/* The absorbed Text is still attached, and its position identifies the equal parent boundary. */
	parent = merged->parent;
	if (parent == NULL)
		return;

	/* Both native points obey the same merge transfer independently. */
	state = context;
	range_repair_merge(&state->start, node, merged, parent, offset);
	range_repair_merge(&state->end, node, merged, parent, offset);
	range_barrier(state);
	dom_removal_rebind_root(state->subscription, state->start.node);

	/* Succeeded: later detached adoption follows the actual post-merge start container. */
	return;
}

/* Moves absorbed Text offsets and the equal parent boundary into the surviving Text. */
static void
range_repair_merge(
	struct range_point *point,
	struct dom_node *node,
	struct dom_node *merged,
	struct dom_node *parent,
	size_t offset)
{
	int equal;

	/* Offsets beyond the representable range cannot be shifted. */
	if (offset > UINT32_MAX)
		return;

	/* Units of the absorbed Text follow the surviving Text's former characters. */
	if (point->node == merged) {
		if (point->offset > UINT32_MAX - (uint32_t)offset)
			return;
		point->node = node;
		point->offset += (uint32_t)offset;
		return;
	}

	/* The parent boundary at the absorbed Text lands at the join; later boundaries follow the removal. */
	if (point->node != parent)
		return;
	if (range_child_known(point))
		equal = point->child == merged;
	else
		equal = point->offset == range_index(merged);
	if (equal) {
		point->node = node;
		point->offset = (uint32_t)offset;
		point->child = NULL;
	}

	/* Succeeded: unrelated boundaries retain their original tuples. */
	return;
}

/* Shifts only surrounding parent boundaries strictly after the actual inserted child. */
static void
range_inserted(
	void *context,
	struct dom_node *node)
{
	struct range_state *state;
	struct dom_node *parent;

	/* Completed links provide the ordinary insertion position without visible script properties. */
	parent = node->parent;
	if (parent == NULL)
		return;

	/* Equal offsets stay before the new child; a following representable start gains one sibling. */
	state = context;
	range_repair_insert(&state->start, node, parent);
	range_repair_insert(&state->end, node, parent);
	range_barrier(state);

	/* Succeeded: endpoint containers and the token's weak root association remain unchanged. */
	return;
}

/* Repairs both matching CharacterData endpoints after the complete UTF16 replacement. */
static void
range_data_changed(
	void *context,
	struct dom_node *node,
	size_t offset,
	size_t removed,
	size_t added)
{
	struct range_state *state;

	/* Native tuple repair needs neither a wrapper nor allocation or registry mutation. */
	state = context;
	range_repair_data(&state->start, node, offset, removed, added);
	range_repair_data(&state->end, node, offset, removed, added);

	/* Succeeded: both points retain the same actual container and current-owner subscription. */
	return;
}

/* Clamps a point inside the replaced interval or shifts a point following that interval. */
static void
range_repair_data(
	struct range_point *point,
	struct dom_node *node,
	size_t offset,
	size_t removed,
	size_t added)
{
	size_t limit;
	size_t shifted;

	/* Unrelated containers and offsets before or at the replacement retain their boundary. */
	if (point->node != node || point->offset <= offset)
		return;

	/* Invalid embedding lengths cannot overflow the interval comparison. */
	if (removed > SIZE_MAX - offset)
		return;
	limit = offset + removed;

	/* A point inside or at the removed suffix becomes the replacement's start. */
	if (point->offset <= limit) {
		point->offset = (uint32_t)offset;
		return;
	}

	/* A following point gains inserted units after losing the removed units. */
	shifted = point->offset - removed;
	if (added > UINT32_MAX - shifted)
		return;
	point->offset = (uint32_t)(shifted + added);

	/* Succeeded: the updated offset counts the committed native UTF16 buffer. */
	return;
}

/* Relocates one removed inclusive descendant or shifts its parent's following child offset. */
static void
range_repair_point(
	struct range_point *point,
	struct dom_node *node,
	struct dom_node *parent,
	size_t *index)
{
	struct dom_node *ancestor;

	/* Original ordinary ancestry identifies endpoints inside the subtree being removed. */
	ancestor = point->node;
	while (ancestor != NULL) {
		/* Inclusive descendants become the old parent's position before the removed child. */
		if (ancestor == node) {
			if (*index == SIZE_MAX)
				*index = range_index(node);
			if (*index > UINT32_MAX)
				return;
			point->node = parent;
			point->offset = (uint32_t)*index;
			point->child = node->next;
			return;
		}

		/* The next original ancestor may be the removed subtree root. */
		ancestor = ancestor->parent;
	}

	/* Only a boundary between the parent's children can move. */
	if (point->node != parent)
		return;

	/* The boundary before the removed child now precedes its next sibling. */
	if (point->child == node) {
		point->child = node->next;
		return;
	}

	/* Offsets after this child lose one preceding sibling; equal or earlier offsets do not. */
	if (range_precedes(point, node))
		point->offset--;

	/* Succeeded: unrelated containers and offsets keep their original boundary point. */
	return;
}

/* Shifts a boundary between the parent's children that follows the inserted child. */
static void
range_repair_insert(
	struct range_point *point,
	struct dom_node *node,
	struct dom_node *parent)
{
	/* Only a representable boundary between the parent's children can move. */
	if (point->node != parent || point->offset == UINT32_MAX)
		return;

	/* A child put right before the boundary's child stays after the boundary. */
	if (range_child_known(point) && node->next == point->child) {
		point->child = node;
		return;
	}

	/* A child put before the boundary moves it by one. */
	if (range_precedes(point, node))
		point->offset++;
}

/* Finds the child after a boundary between children, NULL at the end or in character data. */
static struct dom_node *
range_child_at(
	struct dom_node *container,
	uint32_t offset)
{
	struct dom_node *child;

	if (dom_is_character_data(container))
		return NULL;
	child = container->first_child;
	while (child != NULL && offset != 0) {
		child = child->next;
		offset--;
	}
	return child;
}

/* Reports whether a boundary's recorded child is still one of its container's children. */
static int
range_child_known(
	const struct range_point *point)
{
	if (point->child == NULL)
		return 1;
	return point->child->parent == point->node;
}

/* Reports whether a child of the boundary's container has an index below the boundary's offset. */
static int
range_precedes(
	const struct range_point *point,
	struct dom_node *node)
{
	struct dom_node *forward;
	struct dom_node *ahead;
	uint32_t remaining;
	int known;

	known = range_child_known(point);
	ahead = NULL;
	if (known) {
		if (point->child == node)
			return 0;
		if (point->child == NULL)
			return 1;
		ahead = node->next;
	}
	forward = point->node->first_child;
	remaining = point->offset;
	for (;;) {
		if (known) {
			if (ahead == point->child)
				return 1;
			if (ahead == NULL)
				return 0;
			ahead = ahead->next;
		}
		if (remaining == 0 || forward == NULL)
			return 0;
		if (forward == node)
			return 1;
		forward = forward->next;
		remaining--;
	}
}

/* Finds a current ordinary root without crossing a Document or separate template fragment. */
static struct dom_node *
range_root(
	struct dom_node *node)
{
	/* Ordinary parent links determine the current root independently of node.document. */
	while (node->parent != NULL)
		node = node->parent;

	/* Succeeded: this node is the actual current ordinary root. */
	return node;
}

/* Finds the deepest shared current ancestor, including either supplied container itself. */
static struct dom_node *
range_ancestor(
	struct dom_node *left,
	struct dom_node *right)
{
	struct dom_node *candidate;
	struct dom_node *node;

	/* Search nearest left ancestors first, preserving the deepest shared ordinary container. */
	candidate = left;
	while (candidate != NULL) {
		node = right;
		while (node != NULL) {
			/* The first matching left ancestor is the deepest shared container. */
			if (node == candidate)
				return candidate;

			/* Continue toward the right root until this candidate is found. */
			node = node->parent;
		}

		/* The next ancestor may contain the other endpoint's branch. */
		candidate = candidate->parent;
	}

	/* Unsupported intervening mutations may separate roots until a later live-repair increment. */
	return NULL;
}

/* Counts actual UTF16 units or ordinary direct children according to native container type. */
static size_t
range_length(
	struct dom_node *node)
{
	struct dom_character_data *data;
	struct dom_node *child;
	size_t length;

	/* Text and comments expose their actual character buffer rather than script-visible data. */
	if (node->type == DOM_TEXT ||
	    node->type == DOM_CDATA_SECTION ||
	    node->type == DOM_PROCESSING_INSTRUCTION ||
	    node->type == DOM_COMMENT) {
		data = (struct dom_character_data *)node;
		return data->data.length;
	}

	/* Ordinary node length counts current direct children, excluding separate template contents. */
	length = 0;
	child = node->first_child;
	while (child != NULL) {
		length++;
		child = child->next;
	}

	/* Succeeded: current direct child count supplies this container's native boundary limit. */
	return length;
}

/* Counts current preceding siblings without reading visible childNodes or node indices. */
static size_t
range_index(
	struct dom_node *node)
{
	size_t index;

	/* Only actual preceding siblings contribute to the native child position. */
	index = 0;
	node = node->previous;
	while (node != NULL) {
		index++;
		node = node->previous;
	}

	/* Succeeded: this exact child position precedes every following sibling. */
	return index;
}

/* Compares two native boundary points known to share an ordinary tree root. */
static int
range_compare(
	struct range_point left,
	struct range_point right)
{
	struct dom_node *ancestor;
	struct dom_node *left_branch;
	struct dom_node *right_branch;
	struct dom_node *node;
	size_t index;

	/* Offsets in one actual container are compared directly. */
	if (left.node == right.node) {
		/* A lower offset in the same container is the earlier point. */
		if (left.offset < right.offset)
			return -1;

		/* A higher offset in the same container is the later point. */
		if (left.offset > right.offset)
			return 1;

		/* Equal native tuples describe the same boundary point. */
		return 0;
	}

	/* A left ancestor's child boundary orders the entire right descendant branch. */
	node = right.node;
	while (node->parent != NULL) {
		/* The left container encloses this exact right descendant branch. */
		if (node->parent == left.node) {
			index = range_index(node);
			if (index < (size_t)left.offset)
				return 1;

			/* This left boundary lies before the enclosed right branch. */
			return -1;
		}

		/* Continue toward a possible containing left endpoint. */
		node = node->parent;
	}

	/* A right ancestor's child boundary orders the entire left descendant branch symmetrically. */
	node = left.node;
	while (node->parent != NULL) {
		/* The right container encloses this exact left descendant branch. */
		if (node->parent == right.node) {
			index = range_index(node);
			if (index < (size_t)right.offset)
				return -1;

			/* This right boundary lies before the enclosed left branch. */
			return 1;
		}

		/* Continue toward a possible containing right endpoint. */
		node = node->parent;
	}

	/* Disjoint endpoint branches are ordered by their actual common ancestor's child links. */
	ancestor = range_ancestor(left.node, right.node);
	left_branch = left.node;
	while (left_branch->parent != ancestor)
		left_branch = left_branch->parent;

	/* Resolve the distinct right branch beneath the same actual ancestor. */
	right_branch = right.node;
	while (right_branch->parent != ancestor)
		right_branch = right_branch->parent;

	/* A right branch among preceding siblings makes the left boundary later. */
	node = left_branch->previous;
	while (node != NULL) {
		/* A preceding right branch places the left point after the right point. */
		if (node == right_branch)
			return 1;
		node = node->previous;
	}

	/* Succeeded: the left branch occurs before the distinct right branch. */
	return -1;
}

/* Releases exactly the slots registered by one construction or boundary invocation. */
static void
range_unroot(
	struct vm_heap *heap,
	struct vm_cell **roots,
	unsigned count)
{
	unsigned index;

	/* Temporary slots retain nothing after normal, conversion or allocation-error exits. */
	for (index = 0; index < count; index++)
		vm_heap_remove_root(heap, &roots[index]);
}

/* Visits the fixed DOM nodes kept alive during a Range mutation or extraction. */
static void
range_nodes_visit(
	struct vm_visitor *visitor,
	void *context)
{
	struct range_node_roots *roots;
	unsigned index;

	/* Every slot holds either NULL or a fixed DOM node. */
	roots = context;
	for (index = 0; index < 6U; index++)
		vm_visit_fixed(visitor, roots->nodes[index]);
}
