/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Live collections derive membership and virtual properties from current DOM links. */

#include "bind/internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

/* Native live lists represent direct children, document descendants, owned controls or ordered table rows. */
enum collection_kind {
	COLLECTION_CHILDREN,
	COLLECTION_LINKS,
	COLLECTION_FORMS,
	COLLECTION_CONTROLS,
	COLLECTION_RADIO,
	COLLECTION_RADIO_IMAGES,
	COLLECTION_TABLE_BODIES,
	COLLECTION_TABLE_ROWS,
	COLLECTION_SECTION_ROWS,
	COLLECTION_ROW_CELLS,
	COLLECTION_MAP_AREAS,
	COLLECTION_OPTIONS,
	COLLECTION_IMAGES,
	COLLECTION_SCRIPTS,
	COLLECTION_EMPTY_NODE_LIST,
	COLLECTION_CHILD_NODES,
	COLLECTION_TAG_NAME,
	COLLECTION_CLASS_NAME,
	COLLECTION_ELEMENT_NAME,
	COLLECTION_DOCUMENT_NAMED,
	/* The window's named property of several matches: the elements of the name as an id, or as a name of an embed, form, img or object. */
	COLLECTION_WINDOW_NAMED,
	COLLECTION_ALL,
	COLLECTION_NAMESPACE_NAME,
	COLLECTION_ANCHORS,
	COLLECTION_EMBEDS,
	COLLECTION_APPLETS,
	COLLECTION_LABELS,
	COLLECTION_SELECTED_OPTIONS,
	COLLECTION_FIELDSET,
	COLLECTION_DATALIST,
	COLLECTION_STATIC
};

/* The cached position and length are valid for the cache's Document and the generation the members follow. */
#define COLLECTION_CACHE_NODE 1U
#define COLLECTION_CACHE_LENGTH 2U

/*
 * How many lists that scripts asked for by a name a node remembers: enough
 * for the names a page goes on asking for, few enough to look through each
 * time.
 */
#define COLLECTION_QUERIES 32U

/* The members of a static NodeList, fixed when it was made. */
struct collection_nodes {
	struct vm_cell cell;
	uint32_t count;
	struct dom_node *nodes[];
};

/* A wrapper retains its actual root and therefore its relevant Document owner. */
struct collection_state {
	struct vm_cell cell;
	struct dom_node *root;
	enum collection_kind kind;
	/* Duplicate lists retain their original exact name across attribute mutations. */
	struct vm_string *name;
	/* The folded name (a vm_string, getElementsByTagName), the class atoms (an array, getElementsByClassName) or the members of a static list (struct collection_nodes). */
	struct vm_cell *filter;
	/* Per-name cached RadioNodeList wrappers owned by a form's controls collection (collected with the form). */
	struct vm_object *radio_cache;
	struct vm_object *radio_images_cache;
	/*
	 * In a node's children collection, the lists scripts asked the node for
	 * by a name, the latest first; in such a list, the next one of its node.
	 */
	struct vm_object *queries;
	/* A position remembered while what the members follow in the root's Document has not changed (collection_cached kinds). */
	struct dom_document *cache_document;
	struct dom_node *cache_node;
	uint32_t cache_generation;
	uint32_t cache_index;
	uint32_t cache_length;
	unsigned cache_valid;
};

static void collection_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void collection_nodes_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static int collection_index_key(struct vm_heap *heap, uint32_t index, struct wb_vector *keys);
static int collection_get_own(struct vm_object *object, vm_value key, struct vm_property *property);
static int collection_own_keys(struct vm_heap *heap, struct vm_object *object, struct wb_vector *keys);
static int collection_define(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *handled, int *done);
static int collection_delete(struct vm_heap *heap, struct vm_object *object, vm_value key, int *handled, int *deleted);
static int collection_prevent_extensions(struct vm_object *object, int *allowed);
static int select_get_own(struct vm_object *object, vm_value key, struct vm_property *property);
static int select_own_keys(struct vm_heap *heap, struct vm_object *object, struct wb_vector *keys);
static int select_define(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *handled, int *done);
static int select_delete(struct vm_heap *heap, struct vm_object *object, vm_value key, int *handled, int *deleted);
static int collection_length(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int collection_item(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int collection_named_item(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int all_item(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int controls_named_item(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int node_list_length(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int node_list_item(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int form_elements(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int form_length(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int radio_value_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int radio_value_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int table_bodies(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int table_rows(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int section_rows(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int row_cells(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int map_areas(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int options_length_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int options_length_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int options_index_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int options_index_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int options_add(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int options_remove(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int options_select(struct vm_realm *realm, vm_value receiver, struct collection_state **state, vm_value *select);
static int form_get_own(struct vm_object *object, vm_value key, struct vm_property *property);
static int form_own_keys(struct vm_heap *heap, struct vm_object *object, struct wb_vector *keys);
static int form_define(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *handled, int *done);
static int form_delete(struct vm_heap *heap, struct vm_object *object, vm_value key, int *handled, int *deleted);
static int document_named_get_own(struct vm_object *object, vm_value key, struct vm_property *property);
static int document_named_own_keys(struct vm_heap *heap, struct vm_object *object, struct wb_vector *keys);
static int document_named_define(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *handled, int *done);
static int document_named_delete(struct vm_heap *heap, struct vm_object *object, vm_value key, int *handled, int *deleted);
static int document_frame_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int document_named_name(struct dom_document *document, vm_value key, struct vm_string **name);
static struct bind_window *document_browsing_window(struct dom_document *document);
static struct dom_document *document_named_owner(struct vm_object *object);
static int document_named_order(struct vm_object *object, struct wb_vector *keys, size_t beginning);
static int document_named_has(struct vm_object *object, vm_value key);

/* No raw realm or Window lifetime participates in collection reachability. */
static const struct vm_cell_type collection_type = { "html-collection", collection_trace, NULL, VM_CELL_FIXED };
static const struct vm_cell_type collection_nodes_type = { "static-node-list", collection_nodes_trace, NULL, VM_CELL_SIZED | VM_CELL_FIXED };

/* Legacy data properties remain virtual and collection objects remain extensible. */
static const struct vm_native_operations collection_native = {
	collection_get_own,
	collection_own_keys,
	collection_define,
	collection_delete,
	collection_prevent_extensions, NULL, NULL
};

/* A form's wrapper shows its controls by index and its controls and images by name, before its prototype's members. */
const struct vm_native_operations bind_form_native = {
	form_get_own,
	form_own_keys,
	form_define,
	form_delete,
	collection_prevent_extensions, NULL, NULL
};

/* A select's wrapper shows its options by index, as its options collection does, before its prototype's members. */
const struct vm_native_operations bind_select_native = {
	select_get_own,
	select_own_keys,
	select_define,
	select_delete,
	collection_prevent_extensions, NULL, NULL
};

/* An HTML document's object shows the names of its images, forms, embeds, frames and objects before its prototype's members. */
const struct vm_native_operations bind_document_named_native = {
	document_named_get_own,
	document_named_own_keys,
	document_named_define,
	document_named_delete,
	NULL, NULL, NULL
};

/* Length is inherited, leaving named-member visibility to the legacy algorithm. */
static const struct bind_attribute collection_attributes[] = {
	{ "length", collection_length, NULL },
	{ NULL, NULL, NULL }
};

/* Missing members report null through methods and undefined through property access. */
static const struct bind_operation collection_operations[] = {
	{ "item", 1, collection_item },
	{ "namedItem", 1, collection_named_item },
	{ NULL, 0, NULL }
};

/* Only native DOM accessors can construct genuine collection wrappers. */
const struct bind_interface bind_html_collection_interface = {
	"HTMLCollection", BIND_NO_PARENT, 0, NULL, collection_attributes, collection_operations, NULL
};

/* item accepts an index or a name, and a missing or undefined argument gives null. */
static const struct bind_operation all_operations[] = {
	{ "item", 0, all_item },
	{ "namedItem", 1, collection_named_item },
	{ NULL, 0, NULL }
};

/* document.all: the live list of every element, which is falsy and undefined by typeof. */
const struct bind_interface bind_html_all_collection_interface = {
	"HTMLAllCollection", BIND_NO_PARENT, 0, NULL, collection_attributes, all_operations, NULL
};

/* An options collection's length and selected index act on its select. */
static const struct bind_attribute options_attributes[] = {
	{ "length", options_length_get, options_length_set },
	{ "selectedIndex", options_index_get, options_index_set },
	{ NULL, NULL, NULL }
};

/* Adding and removing options are the select's own operations. */
static const struct bind_operation options_operations[] = {
	{ "add", 1, options_add },
	{ "remove", 1, options_remove },
	{ NULL, 0, NULL }
};

/* Options inherit item and namedItem; an index can also be set (collection_define). */
const struct bind_interface bind_html_options_collection_interface = {
	"HTMLOptionsCollection", BIND_HTML_COLLECTION, 0, NULL, options_attributes, options_operations, NULL
};

/* Controls use the inherited indexed API but replace duplicate-name selection. */
static const struct bind_operation controls_operations[] = {
	{ "namedItem", 1, controls_named_item },
	{ NULL, 0, NULL }
};

/* Indexed NodeList core stays separate from HTMLCollection's legacy named getter. */
static const struct bind_attribute node_list_attributes[] = {
	{ "length", node_list_length, NULL },
	{ NULL, NULL, NULL }
};

/* Radio duplicate lists inherit branded indexed access from NodeList. */
static const struct bind_operation node_list_operations[] = {
	{ "item", 1, node_list_item },
	{ NULL, 0, NULL }
};

/* Each form caches its elements wrapper while its length observes that live list. */
static const struct bind_attribute form_attributes[] = {
	{ "elements", form_elements, NULL },
	{ "length", form_length, NULL },
	/* The link types a form knows are those of an a element. */
	{ "relList", bind_anchor_rel_list_get, bind_anchor_rel_list_set },
	{ NULL, NULL, NULL }
};

/* Only an actual form can produce an owner-filtered native collection. */
const struct bind_interface bind_html_form_element_interface = {
	"HTMLFormElement", BIND_HTML_ELEMENT, 0, NULL, form_attributes, NULL, NULL
};

/* Ordinary collections retain their base API through this more specific prototype. */
const struct bind_interface bind_html_form_controls_collection_interface = {
	"HTMLFormControlsCollection", BIND_HTML_COLLECTION, 0, NULL, NULL, controls_operations, NULL
};

/* The indexed core is native; iterable methods are a separate recorded increment. */
const struct bind_interface bind_node_list_interface = {
	"NodeList", BIND_NO_PARENT, 0, NULL, node_list_attributes, node_list_operations, NULL
};

/* List values use actual radio checkedness and content values, never member expandos. */
static const struct bind_attribute radio_attributes[] = {
	{ "value", radio_value_get, radio_value_set },
	{ NULL, NULL, NULL }
};

/* Duplicate lists are live even when their original name later has zero matches. */
const struct bind_interface bind_radio_node_list_interface = {
	"RadioNodeList", BIND_NODE_LIST, 0, NULL, radio_attributes, NULL, NULL
};

/* Each native table has distinct cached wrappers for bodies and logically ordered rows. */
static const struct bind_attribute table_attributes[] = {
	{ "caption", bind_table_caption_get, bind_table_caption_set },
	{ "tHead", bind_table_head_get, bind_table_head_set },
	{ "tFoot", bind_table_foot_get, bind_table_foot_set },
	{ "tBodies", table_bodies, NULL },
	{ "rows", table_rows, NULL },
	{ NULL, NULL, NULL }
};

/* Native structural methods preserve current first-child identity and canonical insertion positions. */
static const struct bind_operation table_operations[] = {
	{ "createTBody", 0, bind_table_body_create },
	{ "insertRow", 0, bind_table_row_insert },
	{ "deleteRow", 1, bind_table_row_delete },
	{ "createCaption", 0, bind_table_caption_create },
	{ "deleteCaption", 0, bind_table_caption_delete },
	{ "createTHead", 0, bind_table_head_create },
	{ "deleteTHead", 0, bind_table_head_delete },
	{ "createTFoot", 0, bind_table_foot_create },
	{ "deleteTFoot", 0, bind_table_foot_delete },
	{ NULL, 0, NULL }
};

/* Every actual table section exposes the same direct-child row contract. */
static const struct bind_attribute section_attributes[] = {
	{ "rows", section_rows, NULL },
	{ NULL, NULL, NULL }
};

/* Native section mutations operate on direct rows rather than script-visible expandos. */
static const struct bind_operation section_operations[] = {
	{ "insertRow", 0, bind_section_row_insert },
	{ "deleteRow", 1, bind_section_row_delete },
	{ NULL, 0, NULL }
};

/* Cells include actual direct td/th children without following nested tables. */
static const struct bind_attribute row_attributes[] = {
	{ "rowIndex", bind_row_index, NULL },
	{ "sectionRowIndex", bind_row_section_index, NULL },
	{ "cells", row_cells, NULL },
	{ NULL, NULL, NULL }
};

/* Native cell mutations operate on the row's direct td and th children. */
static const struct bind_operation row_operations[] = {
	{ "insertCell", 0, bind_row_cell_insert },
	{ "deleteCell", 1, bind_row_cell_delete },
	{ NULL, 0, NULL }
};

/* Table construction remains native to DOM creation rather than direct script construction. */
const struct bind_interface bind_html_table_element_interface = {
	"HTMLTableElement", BIND_HTML_ELEMENT, 0, NULL, table_attributes, table_operations, NULL
};

/* Thead, tbody and tfoot share one exact native section brand. */
const struct bind_interface bind_html_table_section_element_interface = {
	"HTMLTableSectionElement", BIND_HTML_ELEMENT, 0, NULL, section_attributes, section_operations, NULL
};

/* Actual tr nodes inherit ordinary HTMLElement behavior and native live cells. */
const struct bind_interface bind_html_table_row_element_interface = {
	"HTMLTableRowElement", BIND_HTML_ELEMENT, 0, NULL, row_attributes, row_operations, NULL
};

/* A map's areas are its descendant HTML area elements, nested ones included. */
static const struct bind_attribute map_attributes[] = {
	{ "areas", map_areas, NULL },
	{ NULL, NULL, NULL }
};

/* Actual map elements own one SameObject live area collection. */
const struct bind_interface bind_html_map_element_interface = {
	"HTMLMapElement", BIND_HTML_ELEMENT, 0, NULL, map_attributes, NULL, NULL
};

static int collection_create(struct vm_realm *realm, struct dom_node *root, enum collection_kind kind, struct vm_string *name, struct vm_object **out);
static int collection_children(struct vm_realm *realm, struct dom_node *node);
static int collection_query(struct vm_realm *realm, struct dom_node *root, enum collection_kind kind, struct vm_string *name, vm_value filter, vm_value *result);
static int collection_query_same(const struct collection_state *state, enum collection_kind kind, const struct vm_string *name, vm_value filter);
static int collection_radio_cached(struct dom_node *root, enum collection_kind kind, struct vm_string *name, struct vm_object **out);
static int collection_named_cached(struct vm_object **lists, struct dom_document *document, enum collection_kind kind, vm_value key, struct vm_string *name, struct vm_object **out);
static int collection_this_document(struct vm_realm *realm, vm_value receiver, struct dom_document **document);
static int collection_document_list(struct vm_realm *realm, struct dom_document *document, struct vm_object **cache, enum collection_kind kind, vm_value *result);
static int collection_labels(struct vm_realm *realm, vm_value receiver, int tag, vm_value *result);
static int collection_labels_scope(const struct dom_node *root);
static int collection_element_list(struct vm_realm *realm, struct dom_node *node, struct vm_object **cache, enum collection_kind kind, vm_value *result);
static int collection_indexed_property(struct collection_state *state, uint32_t index, struct vm_object *holder, struct vm_property *property);
static int collection_index_keys(struct vm_heap *heap, struct collection_state *state, struct wb_vector *keys);
static int collection_option_define(struct vm_realm *realm, struct dom_node *select, uint32_t index, const struct vm_descriptor *descriptor, int *done);
static int select_options_state(struct vm_realm *realm, struct dom_element *select, struct collection_state **out);
static int collection_this(struct vm_realm *realm, vm_value receiver, int list, struct collection_state **out);
static struct dom_node *collection_next(struct collection_state *state, struct dom_node *node);
static struct dom_node *collection_previous(struct collection_state *state, struct dom_node *node);
static int collection_matches(struct collection_state *state, struct dom_node *node);
static struct dom_node *collection_index(struct collection_state *state, uint32_t index);
static struct dom_node *collection_named(struct collection_state *state, struct vm_string *name);
static int collection_name_key(struct vm_heap *heap, struct vm_object *object, struct vm_string *name, struct wb_vector *keys);
static struct dom_node *collection_root(struct collection_state *state);
static int collection_name_matches(struct dom_node *node, struct vm_string *name);
static int collection_named_value(struct collection_state *state, struct vm_string *name, vm_value *result);
static int collection_read_length(struct collection_state *state, vm_value *result);
static int collection_read_item(struct vm_realm *realm, struct collection_state *state, const vm_value *args, unsigned count, vm_value *result);
static int collection_table_html(const struct dom_node *node, int tag);
static int collection_section_rank(const struct dom_node *node);
static struct dom_node *collection_table_next(struct collection_state *state, struct dom_node *node);
static struct dom_node *collection_table_previous(struct collection_state *state, struct dom_node *node);
static int collection_table_get(struct vm_realm *realm, vm_value receiver, enum collection_kind kind, vm_value *result);
static int collection_radio(enum collection_kind kind);
static int collection_node_list(enum collection_kind kind);
static int collection_cached(struct collection_state *state);
static int form_count(struct dom_element *form, struct vm_string *name, int counts[2], struct dom_node *first[2]);
static int form_named(struct dom_element *form, struct vm_string *name, vm_value *result);
static int form_supported(struct dom_element *form, struct vm_string *name);
static int form_name_key(struct vm_heap *heap, struct vm_object *object, struct vm_string *name, struct wb_vector *keys);

/*
 * Reports the next actual row using the live table collection's native logical order.
 * Native mutation/index algorithms use this bridge without observing script properties.
 */
struct dom_node *
bind_table_row_next(
	struct dom_node *table,
	struct dom_node *previous)
{
	struct collection_state state = {0};
	struct dom_node *node;

	/* The ordered walker reads only its current root, without storing or allocating traversal state. */
	state.root = table;
	node = collection_table_next(&state, previous);

	/* Succeeded: the next current native row, or exhaustion, is available. */
	return node;
}

/*
 * Reports the same live direct-element collection on every ParentNode observation.
 */
int
bind_children(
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

	/* ParentNode is implemented by Documents, Elements and DocumentFragments only. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	if (node->type != DOM_DOCUMENT &&
	    node->type != DOM_ELEMENT &&
	    node->type != DOM_DOCUMENT_FRAGMENT) {
		status = bind_throw_illegal(realm);
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the requested native exception is installed. */
		return VM_THROWN;
	}

	/* Makes the node's one list, the first time. */
	status = collection_children(realm, node);
	if (status != 0)
		return status;

	/* Succeeded: the node retains the identity of its live element list. */
	*result = vm_value_cell(node->children_collection);
	return 0;
}

/*
 * Reports the same live NodeList of child nodes on every observation.
 */
int
bind_child_nodes(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct vm_object *wrapper;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Every kind of node has child nodes, the empty ones included. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;

	/* Publish the cache only after its complete native wrapper has been allocated. */
	if (node->child_nodes_collection == NULL) {
		status = collection_create(realm, node, COLLECTION_CHILD_NODES, NULL, &wrapper);
		if (status != 0)
			return status;
		node->child_nodes_collection = wrapper;
		dom_node_barrier(node, wrapper);
	}

	/* Succeeded: the node retains the identity of its live child node list. */
	*result = vm_value_cell(node->child_nodes_collection);
	return 0;
}

/*
 * Reports the live collection of the descendant elements with a qualified name.
 */
int
bind_collection_tag_name(
	struct vm_realm *realm,
	struct dom_node *root,
	struct vm_string *name,
	struct vm_string *lower,
	vm_value *result)
{
	int status;

	/* Both spellings tell one list of the node from another. */
	status = collection_query(realm, root, COLLECTION_TAG_NAME, name, vm_value_cell(lower), result);
	if (status != 0)
		return status;

	/* Succeeded: the list is reported. */
	return 0;
}

/*
 * Reports the live collection of the descendant elements of a namespace and a local name.
 */
int
bind_collection_namespace_name(
	struct vm_realm *realm,
	struct dom_node *root,
	struct vm_string *local,
	struct vm_string *space,
	vm_value *result)
{
	int status;

	/* The local name and the namespace tell one list of the node from another. */
	status = collection_query(realm, root, COLLECTION_NAMESPACE_NAME, local, vm_value_cell(space), result);
	if (status != 0)
		return status;

	/* Succeeded: the list is reported. */
	return 0;
}

/*
 * Reports the live collection of the descendant elements that have every class of a list.
 */
int
bind_collection_class_name(
	struct vm_realm *realm,
	struct dom_node *root,
	struct vm_object *names,
	vm_value *result)
{
	int status;

	/* The classes, in the order they were given, tell one list of the node from another. */
	status = collection_query(realm, root, COLLECTION_CLASS_NAME, NULL, vm_value_cell(names), result);
	if (status != 0)
		return status;

	/* Succeeded: the list is reported. */
	return 0;
}

/*
 * Reports the live NodeList of the HTML elements of a document that have a name attribute.
 */
int
bind_collection_element_name(
	struct vm_realm *realm,
	struct dom_node *root,
	struct vm_string *name,
	vm_value *result)
{
	struct vm_string *atom;
	int status;

	/* The name's one spelling in memory, by which a list of the name is found again. */
	atom = vm_atom_from_text(realm->heap, vm_text_of_string(name));
	if (atom == NULL)
		return ENOMEM;

	/* The list of the name. */
	status = collection_query(realm, root, COLLECTION_ELEMENT_NAME, atom, VM_VALUE_UNDEFINED, result);
	if (status != 0)
		return status;

	/* Succeeded: the list is reported. */
	return 0;
}

/*
 * Reports the same live collection of descendant HTML anchors and areas with href.
 */
int
bind_document_links(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_document *document;
	struct vm_object *wrapper;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Borrowing the getter never permits an Element to masquerade as a Document. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	if (node->type != DOM_DOCUMENT) {
		status = bind_throw_illegal(realm);
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the requested native exception is installed. */
		return VM_THROWN;
	}

	/* A Document owns its SameObject cache without retaining unrelated query lists. */
	document = (struct dom_document *)node;
	if (document->links_collection == NULL) {
		status = collection_create(realm, node, COLLECTION_LINKS, NULL, &wrapper);
		if (status != 0)
			return status;

		/* Publish only the successfully constructed complete wrapper into its traced cache. */
		document->links_collection = wrapper;
	}

	/* Succeeded: the current links remain observable through this saved wrapper. */
	*result = vm_value_cell(document->links_collection);
	return 0;
}

/*
 * Reports the same live collection of descendant HTML forms.
 */
int
bind_document_forms(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_document *document;
	struct vm_object *wrapper;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Borrowing the getter never permits an Element to masquerade as a Document. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	if (node->type != DOM_DOCUMENT) {
		status = bind_throw_illegal(realm);
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the requested native exception is installed. */
		return VM_THROWN;
	}

	/* A Document owns its SameObject cache without retaining unrelated query lists. */
	document = (struct dom_document *)node;
	if (document->forms_collection == NULL) {
		status = collection_create(realm, node, COLLECTION_FORMS, NULL, &wrapper);
		if (status != 0)
			return status;

		/* Publish only the successfully constructed complete wrapper into its traced cache. */
		document->forms_collection = wrapper;
	}

	/* Succeeded: the current forms remain observable through this saved wrapper. */
	*result = vm_value_cell(document->forms_collection);
	return 0;
}

/*
 * Reports the same live collection of descendant HTML img elements.
 */
int
bind_document_images(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_document *document;
	struct vm_object *wrapper;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Borrowing the getter never permits an Element to masquerade as a Document. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	if (node->type != DOM_DOCUMENT) {
		status = bind_throw_illegal(realm);
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the requested native exception is installed. */
		return VM_THROWN;
	}

	/* A Document owns its SameObject cache without retaining unrelated query lists. */
	document = (struct dom_document *)node;
	if (document->images_collection == NULL) {
		status = collection_create(realm, node, COLLECTION_IMAGES, NULL, &wrapper);
		if (status != 0)
			return status;

		/* Publish only the successfully constructed complete wrapper into its traced cache. */
		document->images_collection = wrapper;
	}

	/* Succeeded: the current images remain observable through this saved wrapper. */
	*result = vm_value_cell(document->images_collection);
	return 0;
}

/*
 * Reports the same live collection of every descendant element (document.all).
 */
int
bind_document_all(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_document *document;
	struct vm_object *wrapper;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Borrowing the getter never permits an Element to masquerade as a Document. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	if (node->type != DOM_DOCUMENT) {
		status = bind_throw_illegal(realm);
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the requested native exception is installed. */
		return VM_THROWN;
	}

	/* A Document owns its SameObject cache. */
	document = (struct dom_document *)node;
	if (document->all_collection == NULL) {
		status = collection_create(realm, node, COLLECTION_ALL, NULL, &wrapper);
		if (status != 0)
			return status;

		/* Publish only the successfully constructed complete wrapper into its traced cache. */
		document->all_collection = wrapper;
	}

	/* Succeeded: the current elements remain observable through this saved wrapper. */
	*result = vm_value_cell(document->all_collection);
	return 0;
}

/*
 * Reports the same live collection of descendant HTML script elements.
 */
int
bind_document_scripts(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_document *document;
	struct vm_object *wrapper;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Borrowing the getter never permits an Element to masquerade as a Document. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	if (node->type != DOM_DOCUMENT) {
		status = bind_throw_illegal(realm);
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the requested native exception is installed. */
		return VM_THROWN;
	}

	/* A Document owns its SameObject cache without retaining unrelated query lists. */
	document = (struct dom_document *)node;
	if (document->scripts_collection == NULL) {
		status = collection_create(realm, node, COLLECTION_SCRIPTS, NULL, &wrapper);
		if (status != 0)
			return status;

		/* Publish only the successfully constructed complete wrapper into its traced cache. */
		document->scripts_collection = wrapper;
	}

	/* Succeeded: the current scripts remain observable through this saved wrapper. */
	*result = vm_value_cell(document->scripts_collection);
	return 0;
}

/*
 * Reports the same live collection of the HTML a elements that have a name
 * attribute (document.anchors).
 */
int
bind_document_anchors(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The Document whose list is asked for. */
	status = collection_this_document(realm, receiver, &document);
	if (status != 0)
		return status;

	/* Its saved list, made the first time. */
	status = collection_document_list(realm, document, &document->anchors_collection, COLLECTION_ANCHORS, result);
	if (status != 0)
		return status;

	/* Succeeded: the collection is reported. */
	return 0;
}

/*
 * Reports the same live collection of the HTML embed elements
 * (document.embeds and document.plugins).
 */
int
bind_document_embeds(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The Document whose list is asked for. */
	status = collection_this_document(realm, receiver, &document);
	if (status != 0)
		return status;

	/* Its saved list, made the first time. */
	status = collection_document_list(realm, document, &document->embeds_collection, COLLECTION_EMBEDS, result);
	if (status != 0)
		return status;

	/* Succeeded: the collection is reported. */
	return 0;
}

/*
 * Reports the same collection of applets, which is always empty
 * (document.applets).
 */
int
bind_document_applets(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The Document whose list is asked for. */
	status = collection_this_document(realm, receiver, &document);
	if (status != 0)
		return status;

	/* Its saved list, made the first time. */
	status = collection_document_list(realm, document, &document->applets_collection, COLLECTION_APPLETS, result);
	if (status != 0)
		return status;

	/* Succeeded: the collection is reported. */
	return 0;
}

/*
 * Returns the select's traced SameObject live native options collection.
 */
int
bind_select_options(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;
	struct vm_object *wrapper;
	int actual;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Actual namespace and local case establish the getter brand before cache access. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	actual = collection_table_html(node, DOM_TAG_SELECT);
	if (!actual) {
		status = bind_throw_illegal(realm);
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the requested native exception is installed. */
		return VM_THROWN;
	}

	/* The validated select owns the cache, independently of its current wrapper prototype. */
	element = (struct dom_element *)node;

	/* Publish only a fully constructed native wrapper into the root's traced cache. */
	if (element->options_collection == NULL) {
		status = collection_create(realm, node, COLLECTION_OPTIONS, NULL, &wrapper);
		if (status != 0)
			return status;

		/* Publish only the successfully constructed complete wrapper into its traced cache. */
		element->options_collection = wrapper;
		dom_node_barrier(node, wrapper);
	}

	/* Succeeded: subsequent reads preserve wrapper identity while membership stays live. */
	*result = vm_value_cell(element->options_collection);
	return 0;
}

/* Reports the labels of an input element (labels). */
int
bind_input_labels_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The shared list, for this element's brand. */
	status = collection_labels(realm, receiver, DOM_TAG_INPUT, result);
	return status;
}

/* Reports the labels of a textarea element (labels). */
int
bind_textarea_labels_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The shared list, for this element's brand. */
	status = collection_labels(realm, receiver, DOM_TAG_TEXTAREA, result);
	return status;
}

/* Reports the labels of a select element (labels). */
int
bind_select_labels_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The shared list, for this element's brand. */
	status = collection_labels(realm, receiver, DOM_TAG_SELECT, result);
	return status;
}

/* Reports the labels of a button element (labels). */
int
bind_button_labels_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The shared list, for this element's brand. */
	status = collection_labels(realm, receiver, DOM_TAG_BUTTON, result);
	return status;
}

/* Reports the labels of an output element (labels). */
int
bind_output_labels_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The shared list, for this element's brand. */
	status = collection_labels(realm, receiver, DOM_TAG_OUTPUT, result);
	return status;
}

/* Reports the labels of a progress element (labels). */
int
bind_progress_labels_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The shared list, for this element's brand. */
	status = collection_labels(realm, receiver, DOM_TAG_PROGRESS, result);
	return status;
}

/* Reports the labels of a meter element (labels). */
int
bind_meter_labels_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The shared list, for this element's brand. */
	status = collection_labels(realm, receiver, DOM_TAG_METER, result);
	return status;
}

/*
 * Gives the labels of an element (the same list each time, or null when it
 * takes none, as an input of the hidden state), for a getter that already
 * checked its receiver.  Returns 0 or ENOMEM.
 */
int
bind_element_labels(
	struct vm_realm *realm,
	struct dom_node *node,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_control *control;
	struct vm_object *wrapper;
	int labelable;
	int status;

	/* An element that takes no label has none to list. */
	element = (struct dom_element *)node;
	labelable = dom_form_labelable(element);
	if (!labelable) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* The list is kept with the control's state. */
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;
	if (control->labels_collection == NULL) {
		status = collection_create(realm, node, COLLECTION_LABELS, NULL, &wrapper);
		if (status != 0)
			return status;
		control->labels_collection = wrapper;
		dom_node_barrier(node, wrapper);
	}

	/* Succeeded: the list is live over the control's tree. */
	*result = vm_value_cell(control->labels_collection);
	return 0;
}

/* Reports the options a select has selected (selectedOptions), the same collection each time. */
int
bind_select_selected_options(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;
	struct vm_object *wrapper;
	int actual;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver is an actual select. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	actual = collection_table_html(node, DOM_TAG_SELECT);
	if (!actual) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The collection the select keeps. */
	element = (struct dom_element *)node;
	if (element->rows_collection == NULL) {
		status = collection_create(realm, node, COLLECTION_SELECTED_OPTIONS, NULL, &wrapper);
		if (status != 0)
			return status;
		element->rows_collection = wrapper;
		dom_node_barrier(node, wrapper);
	}

	/* Succeeded: the collection is live over the options' selectedness. */
	*result = vm_value_cell(element->rows_collection);
	return 0;
}

/* Reports the listed elements in a fieldset (elements), the same collection each time. */
int
bind_fieldset_elements(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;
	int actual;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver is an actual fieldset. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	actual = collection_table_html(node, DOM_TAG_FIELDSET);
	if (!actual) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the fieldset's live collection. */
	element = (struct dom_element *)node;
	status = collection_element_list(realm, node, &element->controls_collection, COLLECTION_FIELDSET, result);
	return status;
}

/* Reports the options in a datalist (options), the same collection each time. */
int
bind_datalist_options(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;
	int actual;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver is an actual datalist. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	actual = collection_table_html(node, DOM_TAG_DATALIST);
	if (!actual) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the datalist's live collection. */
	element = (struct dom_element *)node;
	status = collection_element_list(realm, node, &element->cells_collection, COLLECTION_DATALIST, result);
	return status;
}

/*
 * Creates a genuine immutable-empty NodeList core in the owning Document's realm.
 */
int
bind_empty_node_list(
	struct bind_window *window,
	vm_value *result)
{
	struct vm_object *wrapper;
	int status;

	/* The native backing keeps the relevant owner and never traverses later DOM changes. */
	status = collection_create(window->realm, &window->document->node, COLLECTION_EMPTY_NODE_LIST, NULL, &wrapper);
	if (status != 0)
		return status;

	/* Succeeded: prototype, brand, indexed access and item belong to native NodeList storage. */
	*result = vm_value_cell(wrapper);
	return 0;
}

/*
 * Creates a static NodeList of the given nodes, owned by the owner's Document.
 * The caller keeps the nodes reachable for the duration of the call.
 */
int
bind_static_node_list(
	struct vm_realm *realm,
	struct dom_node *owner,
	struct dom_node *const *nodes,
	size_t count,
	vm_value *result)
{
	struct collection_nodes *list;
	struct collection_state *state;
	struct vm_object *wrapper;
	struct vm_heap *heap;
	struct vm_cell *owner_root;
	struct vm_cell *list_root;
	size_t index;
	int owner_added;
	int list_added;
	int status;

	/* The member count must fit the list's length and its storage size. */
	if (count > UINT32_MAX || count > (SIZE_MAX - sizeof(*list)) / sizeof(list->nodes[0]))
		return EOVERFLOW;

	/* The owner stays alive while the list and its wrapper are allocated. */
	heap = owner->document->heap;
	owner_root = &owner->cell;
	owner_added = 0;
	list_added = 0;
	list_root = NULL;
	status = vm_heap_add_root(heap, &owner_root);
	if (status != 0)
		return status;
	owner_added = 1;

	/* The members are copied into a traced cell. */
	list = vm_heap_alloc(heap, &collection_nodes_type, sizeof(*list) + count * sizeof(list->nodes[0]));
	if (list == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	list->count = (uint32_t)count;
	for (index = 0; index < count; index++)
		list->nodes[index] = nodes[index];
	list_root = &list->cell;
	status = vm_heap_add_root(heap, &list_root);
	if (status != 0)
		goto cleanup;
	list_added = 1;

	/* The wrapper takes the list without any allocation in between. */
	status = collection_create(realm, owner, COLLECTION_STATIC, NULL, &wrapper);
	if (status != 0)
		goto cleanup;
	state = (struct collection_state *)vm_value_as_cell(wrapper->internal);
	state->filter = &list->cell;
	vm_heap_barrier(heap, &state->cell, list);
	*result = vm_value_cell(wrapper);

cleanup:
	/* Only the roots that were registered are released. */
	if (list_added)
		vm_heap_remove_root(heap, &list_root);
	if (owner_added)
		vm_heap_remove_root(heap, &owner_root);

	/* Succeeded: the wrapper holds the owner and the members. */
	return status;
}

/*
 * Finds what a name of the Window stands for (HTML, named access on the
 * Window object), frames aside: the elements whose id is the name, and the
 * embed, form, img and object elements whose name attribute is it.  One is
 * the element; several are a live HTMLCollection, the same object for as long
 * as the window shows the document.  The key is the property's, a string or an
 * index.  Reports 1 and *value, 0 when nothing has the name, or a negative
 * errno.
 */
int
bind_window_named_items(
	struct bind_window *window,
	vm_value key,
	vm_value *value)
{
	struct collection_state state;
	struct vm_string *name;
	struct dom_element *by_id;
	struct dom_element *by_name;
	struct dom_node *only;
	struct dom_node *node;
	struct vm_object *wrapper;
	unsigned ids;
	unsigned names;
	unsigned matched;
	int id_status;
	int name_status;
	int found;
	int matches;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_argument(window->realm->heap, &key);

	/* The name the key stands for. */
	found = document_named_name(window->document, key, &name);
	if (found <= 0)
		return vm_pin_return(window->realm->heap, mark, found);

	/* The two tables of the document: a name neither has costs these two lookups alone. */
	id_status = dom_document_named_id(window->document, name, &by_id, &ids);
	name_status = dom_document_named(window->document, name, &by_name, &names);
	only = NULL;
	matched = 0;
	if (id_status == 0 && name_status == 0) {
		if (ids == 0U && names == 0U)
			return vm_pin_return(window->realm->heap, mark, 0);

		/*
		 * Two ids are several: the table of ids counts every element of the document's tree with the id, and each of
		 * those is a member of the list.  One element is the answer when one table alone has it (a frame is not one by
		 * its name), or when both have the same one.
		 */
		if (ids == 2U) {
			matched = 2;
		} else if (names == 0U) {
			only = &by_id->node;
			matched = 1;
		} else if (ids == 0U && names == 1U && by_name->tag != DOM_TAG_IFRAME) {
			only = &by_name->node;
			matched = 1;
		} else if (ids == 1U && names == 1U && by_id == by_name) {
			only = &by_id->node;
			matched = 1;
		}
	}

	/* Otherwise (the tables do not tell, or could not be made) a walk finds the first two matches. */
	if (matched == 0U) {
		memset(&state, 0, sizeof(state));
		state.root = &window->document->node;
		state.kind = COLLECTION_WINDOW_NAMED;
		state.name = name;
		node = collection_next(&state, NULL);
		while (node != NULL && matched < 2U) {
			/* The first match is the answer unless a second one follows. */
			matches = collection_matches(&state, node);
			if (matches) {
				matched++;
				if (matched == 1U)
					only = node;
			}
			node = collection_next(&state, node);
		}
	}

	/* The walk may find nothing: the tables count names that do not stand for anything here (a frame's). */
	if (matched == 0U)
		return vm_pin_return(window->realm->heap, mark, 0);

	/* Several: the list the window keeps for the name. */
	if (matched == 2U) {
		status = collection_named_cached(&window->named_lists, window->document, COLLECTION_WINDOW_NAMED, key, name, &wrapper);
		if (status != 0) {
			found = -status;
			return vm_pin_return(window->realm->heap, mark, found);
		}
		*value = vm_value_cell(wrapper);
		return vm_pin_return(window->realm->heap, mark, 1);
	}

	/* Succeeded: the one element's own object. */
	status = bind_wrap(window, only, value);
	if (status != 0) {
		found = -status;
		return vm_pin_return(window->realm->heap, mark, found);
	}
	return vm_pin_return(window->realm->heap, mark, 1);
}

/* Marks the members of a static NodeList. */
static void
collection_nodes_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct collection_nodes *list;
	uint32_t index;

	/* Each member is kept alive by the list, whether or not it is still in a document. */
	list = (struct collection_nodes *)cell;
	for (index = 0; index < list->count; index++)
		vm_visit_fixed(visitor, &list->nodes[index]->cell);
}

/* Marks the root even when no external variable retains a Node or Document wrapper. */
static void
collection_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct collection_state *state;

	/* Its Document edge also retains managed owners and XML prototype snapshots. */
	state = (struct collection_state *)cell;
	vm_visit_fixed(visitor, &state->root->cell);

	/* Only duplicate lists retain a string filter in addition to their owning form. */
	VM_HEAP_VISIT_FIELD(visitor->heap, state->name);

	/* The name filter and the remembered position are traced so a stale cache never aliases a reused address. */
	vm_heap_visit(visitor->heap, &state->filter);
	VM_HEAP_VISIT_FIELD(visitor->heap, state->radio_cache);
	VM_HEAP_VISIT_FIELD(visitor->heap, state->radio_images_cache);
	VM_HEAP_VISIT_FIELD(visitor->heap, state->queries);
	if (state->cache_document != NULL)
		vm_visit_fixed(visitor, &state->cache_document->node.cell);
	if (state->cache_node != NULL)
		vm_visit_fixed(visitor, &state->cache_node->cell);

	/* Succeeded: every collection-owned DOM edge is traced. */
	return;
}

/* Makes a node's children collection, which the node keeps, unless it has it already. */
static int
collection_children(
	struct vm_realm *realm,
	struct dom_node *node)
{
	struct vm_object *wrapper;
	int status;

	/* It was asked for before. */
	if (node->children_collection != NULL)
		return 0;

	/* The node keeps only a complete wrapper. */
	status = collection_create(realm, node, COLLECTION_CHILDREN, NULL, &wrapper);
	if (status != 0)
		return status;
	node->children_collection = wrapper;
	dom_node_barrier(node, wrapper);

	/* Succeeded: the node has its list. */
	return 0;
}

/*
 * Reports the list of a node's descendants that a script asked for by a name:
 * the one the node remembers for the same question, so that a script gets one
 * object for it, else a new one.  The name and a filter that is no list are
 * atoms; a filter that is a list holds atoms.
 */
static int
collection_query(
	struct vm_realm *realm,
	struct dom_node *root,
	enum collection_kind kind,
	struct vm_string *name,
	vm_value filter,
	vm_value *result)
{
	struct collection_state *state;
	struct collection_state *first;
	struct vm_object *wrapper;
	struct vm_heap *heap;
	vm_value held;
	unsigned number;
	size_t mark;
	int same;
	int status;

	/* The name and the filter are used after calls that may collect. */
	heap = root->document->heap;
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &filter);
	vm_pin_local(heap, &held);
	if (name != NULL)
		held = vm_value_cell(name);

	/* The node's children collection leads to the lists it remembers. */
	status = collection_children(realm, root);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* The one of the same question; those past the most a node remembers are let go of. */
	state = (struct collection_state *)vm_value_as_cell(vm_object_now(root->children_collection)->internal);
	for (number = 0; state->queries != NULL; number++) {
		if (number == COLLECTION_QUERIES) {
			state->queries = NULL;
			break;
		}

		/* The next list, and whether it answers this question. */
		wrapper = vm_object_now(state->queries);
		state = (struct collection_state *)vm_value_as_cell(wrapper->internal);
		same = collection_query_same(state, kind, name, filter);
		if (same) {
			*result = vm_value_cell(wrapper);
			return vm_pin_return(heap, mark, 0);
		}
	}

	/* A new one, which keeps the name and the filter. */
	status = collection_create(realm, root, kind, name, &wrapper);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	state = (struct collection_state *)vm_value_as_cell(wrapper->internal);
	if (filter != VM_VALUE_UNDEFINED) {
		state->filter = vm_value_as_cell(filter);
		vm_heap_barrier_value(heap, &state->cell, filter);
	}

	/* It goes in front of those the node remembers. */
	first = (struct collection_state *)vm_value_as_cell(vm_object_now(root->children_collection)->internal);
	state->queries = first->queries;
	if (state->queries != NULL)
		vm_heap_barrier(heap, &state->cell, state->queries);
	first->queries = wrapper;
	vm_heap_barrier(heap, &first->cell, wrapper);
	*result = vm_value_cell(wrapper);

	/* Succeeded: the list is new. */
	return vm_pin_return(heap, mark, 0);
}

/* Tells whether a list a node remembers answers a question: the kind and the name are the same, and so is the filter (a list of classes class by class). */
static int
collection_query_same(
	const struct collection_state *state,
	enum collection_kind kind,
	const struct vm_string *name,
	vm_value filter)
{
	struct vm_object *asked;
	struct vm_object *kept;
	uint32_t index;

	/* Another kind of question, or another name. */
	if (state->kind != kind || state->name != name)
		return 0;

	/* No filter, or one that is an atom, is the same cell or another. */
	if (kind == COLLECTION_ELEMENT_NAME)
		return 1;
	if (kind != COLLECTION_CLASS_NAME)
		return state->filter == vm_value_as_cell(filter);

	/* The classes are atoms: the same ones in the same order. */
	asked = vm_object_of(filter);
	kept = vm_object_of(vm_value_cell(state->filter));
	if (asked->length != kept->length)
		return 0;
	for (index = 0; index < asked->length; index++) {
		if (vm_object_elements(asked)[index] != vm_object_elements(kept)[index])
			return 0;
	}

	/* Every class is the same. */
	return 1;
}

/* Builds the wrapper in its root's relevant realm rather than a borrowed getter's realm. */
static int
collection_create(
	struct vm_realm *realm,
	struct dom_node *root,
	enum collection_kind kind,
	struct vm_string *name,
	struct vm_object **out)
{
	struct dom_document *document;
	struct vm_heap *heap;
	struct bind_window *window;
	struct collection_state *state;
	struct vm_object *prototype;
	struct vm_object *wrapper;
	struct vm_cell *roots[3];
	unsigned registered;
	unsigned slot;
	vm_value snapshot;
	int index;
	int kept;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(root->document->heap);
	vm_pin_local(root->document->heap, &snapshot);

	/* Native construction owns its root, captured name and unpublished state until wrapper publication. */
	heap = root->document->heap;
	roots[0] = &root->cell;
	roots[1] = NULL;
	if (name != NULL)
		roots[1] = &name->cell;
	roots[2] = NULL;
	registered = 0;
	status = 0;
	for (slot = 0; slot < 3U; slot++) {
		status = vm_heap_add_root(heap, &roots[slot]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* The root's owner supplies the specific interface for each native collection kind. */
	index = BIND_HTML_COLLECTION;
	if (kind == COLLECTION_CONTROLS)
		index = BIND_HTML_FORM_CONTROLS_COLLECTION;
	if (collection_radio(kind))
		index = BIND_RADIO_NODE_LIST;

	/* document.all has its own interface, which is not an HTMLCollection. */
	if (kind == COLLECTION_ALL)
		index = BIND_HTML_ALL_COLLECTION;

	/* The other live NodeLists use the base NodeList prototype. */
	if (collection_node_list(kind) && !collection_radio(kind))
		index = BIND_NODE_LIST;

	/* Attribute mutations own empty NodeLists with the genuine base prototype. */
	if (kind == COLLECTION_EMPTY_NODE_LIST)
		index = BIND_NODE_LIST;

	/* Option collections retain their existing native interface. */
	if (kind == COLLECTION_OPTIONS)
		index = BIND_HTML_OPTIONS_COLLECTION;

	/* XML nodes retain the original interface prototypes independently of any live view. */
	document = root->document;
	if (document->binding_prototypes != NULL) {
		status = vm_object_get(heap, document->binding_prototypes, vm_value_int32(index), &snapshot);
		if (status != 0)
			goto cleanup;
		if (snapshot == VM_VALUE_UNDEFINED) {
			status = EINVAL;
			goto cleanup;
		}

		/* The checked owner snapshot supplies the exact relevant interface prototype. */
		prototype = vm_object_of(snapshot);
	} else {
		/* Parser Documents retain an actual binding owner while their graph is usable. */
		window = bind_document_window(document);
		if (window == NULL && realm != NULL)
			window = bind_window_of(realm);

		/* An embedding with neither view nor supplied realm cannot create a wrapper. */
		if (window == NULL) {
			status = EINVAL;
			goto cleanup;
		}

		/* A real binding owner supplies this interface without observing script properties. */
		prototype = window->prototypes[index];
	}

	/* A list its root keeps for its own life is made among the old cells; one a script asked for by a name is not. */
	kept = kind != COLLECTION_TAG_NAME && kind != COLLECTION_NAMESPACE_NAME && kind != COLLECTION_CLASS_NAME && kind != COLLECTION_ELEMENT_NAME && kind != COLLECTION_EMPTY_NODE_LIST && kind != COLLECTION_STATIC;

	/* Allocate the independent state while its owner and captured name remain rooted. */
	if (kept)
		vm_heap_pretenure_begin(document->heap);
	state = vm_heap_alloc(document->heap, &collection_type, sizeof(*state));
	if (kept)
		vm_heap_pretenure_end(document->heap);
	if (state == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Initialize the complete state before rooting it across wrapper allocation. */
	state->root = root;
	state->kind = kind;
	state->name = name;
	roots[2] = &state->cell;

	/* A normal object trace preserves its internal cell and relevant prototype. */
	if (kept)
		vm_heap_pretenure_begin(document->heap);
	wrapper = vm_object_create(document->heap, prototype);
	if (kept)
		vm_heap_pretenure_end(document->heap);
	if (wrapper == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Publish the complete internal edge before releasing native construction ownership. */
	wrapper->kind = VM_KIND_PLATFORM;
	wrapper->internal = vm_value_cell(state);
	wrapper->native_operations = &collection_native;

	/* document.all alone behaves as undefined under typeof, ToBoolean and ==. */
	if (kind == COLLECTION_ALL)
		wrapper->flags |= VM_OBJECT_HTMLDDA;

	/* Return storage receives only a completely constructed genuine wrapper. */
	*out = wrapper;

cleanup:
	/* No completed or failed constructor leaves a root pointing into its returned C stack. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(heap, &roots[registered]);
	}

	/* Unpublished construction failures never supply a usable output wrapper. */
	if (status != 0)
		return vm_pin_return(root->document->heap, mark, status);

	/* Succeeded: only the complete wrapper can pass the native collection brand check. */
	return vm_pin_return(root->document->heap, mark, 0);
}

/* Finds the Document a Document-only list getter was called on, throwing a TypeError otherwise. */
static int
collection_this_document(
	struct vm_realm *realm,
	vm_value receiver,
	struct dom_document **document)
{
	struct dom_node *node;
	int status;

	/* An Element never stands for a Document. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	if (node->type != DOM_DOCUMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the Document is found. */
	*document = (struct dom_document *)node;
	return 0;
}

/* Reports a Document's list of one kind, made the first time and kept in the Document's cache field. */
static int
collection_document_list(
	struct vm_realm *realm,
	struct dom_document *document,
	struct vm_object **cache,
	enum collection_kind kind,
	vm_value *result)
{
	struct vm_object *wrapper;
	int status;

	/* The Document owns its SameObject cache. */
	if (*cache == NULL) {
		status = collection_create(realm, &document->node, kind, NULL, &wrapper);
		if (status != 0)
			return status;

		/* Publish only the complete wrapper into the traced cache. */
		*cache = wrapper;
	}

	/* Succeeded: the saved wrapper is reported. */
	*result = vm_value_cell(*cache);
	return 0;
}

/* Rejects prototype lookalikes and every other kind of platform object. */
static int
collection_this(
	struct vm_realm *realm,
	vm_value receiver,
	int list,
	struct collection_state **out)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int valid;
	int status;

	/* Check the actual object before inspecting its private native cell. */
	valid = vm_value_is_object(receiver);
	if (!valid) {
		status = bind_throw_illegal(realm);
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the requested native exception is installed. */
		return VM_THROWN;
	}

	/* Only a genuine native operation table permits internal-cell inspection. */
	object = vm_object_of(receiver);
	if (object->native_operations != &collection_native) {
		status = bind_throw_illegal(realm);
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the requested native exception is installed. */
		return VM_THROWN;
	}

	/* The private cell type independently confirms the collection brand. */
	valid = vm_value_is_cell(object->internal);
	if (!valid) {
		status = bind_throw_illegal(realm);
		if (status != VM_THROWN)
			return status;

		/* Succeeded: an absent native private cell is rejected by a real exception. */
		return VM_THROWN;
	}

	/* Inspect only a verified native cell before comparing its private type. */
	cell = vm_value_as_cell(object->internal);
	if (cell->type != &collection_type) {
		status = bind_throw_illegal(realm);
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the requested native exception is installed. */
		return VM_THROWN;
	}

	/* NodeList and HTMLCollection are independent brands despite shared storage helpers. */
	if (list) {
		/* NodeList operations accept both duplicate live lists and immutable empty lists. */
		if (!collection_node_list(((struct collection_state *)cell)->kind)) {
			status = bind_throw_illegal(realm);
			if (status != VM_THROWN)
				return status;

			/* Succeeded: the requested native exception is installed. */
			return VM_THROWN;
		}

		/* Radio-only accessors reject a genuine base NodeList as well as lookalikes. */
		if (list == 2 && !collection_radio(((struct collection_state *)cell)->kind)) {
			status = bind_throw_illegal(realm);
			if (status != VM_THROWN)
				return status;

			/* Succeeded: the distinct RadioNodeList brand is enforced. */
			return VM_THROWN;
		}
	} else {
		/* HTMLCollection methods cannot read either genuine NodeList kind. */
		if (collection_node_list(((struct collection_state *)cell)->kind)) {
			status = bind_throw_illegal(realm);
			if (status != VM_THROWN)
				return status;

			/* Succeeded: the requested native exception is installed. */
			return VM_THROWN;
		}
	}

	/* Succeeded: native methods may read this genuine collection state. */
	*out = (struct collection_state *)cell;
	return 0;
}

/* Advances through current sibling links or descendant preorder without entering templates. */
static struct dom_node *
collection_next(
	struct collection_state *state,
	struct dom_node *node)
{
	struct dom_node *root;
	int scope;

	/* A static empty NodeList and document.applets never gain members when their owner Document changes. */
	if (state->kind == COLLECTION_EMPTY_NODE_LIST || state->kind == COLLECTION_STATIC || state->kind == COLLECTION_APPLETS)
		return NULL;

	/* Native options use the same current membership as typed numeric addition. */
	if (state->kind == COLLECTION_OPTIONS || state->kind == COLLECTION_SELECTED_OPTIONS) {
		node = dom_select_option_next(state->root, node);

		/* Succeeded: the pure iterator supplied the next eligible member or exhaustion. */
		return node;
	}

	/* Table rows follow logical group order rather than an unrestricted descendant traversal. */
	if (state->kind == COLLECTION_TABLE_ROWS) {
		node = collection_table_next(state, node);

		/* Succeeded: the pure native walker reports the next current row or exhaustion. */
		return node;
	}

	/* Owner-based lists include outside controls in the form's current tree root. */
	root = collection_root(state);
	if (node == NULL && state->kind == COLLECTION_LABELS) {
		/* A detached tree that is no shadow tree has no labels. */
		scope = collection_labels_scope(root);
		if (!scope)
			return NULL;
	}
	if (node == NULL) {
		if (state->kind == COLLECTION_CONTROLS || collection_radio(state->kind))
			return root;
		return root->first_child;
	}

	/* Children never includes descendants below a direct child. */
	if (state->kind == COLLECTION_CHILDREN ||
	    state->kind == COLLECTION_CHILD_NODES ||
	    state->kind == COLLECTION_TABLE_BODIES ||
	    state->kind == COLLECTION_SECTION_ROWS ||
	    state->kind == COLLECTION_ROW_CELLS)
		return node->next;
	if (node->first_child != NULL)
		return node->first_child;

	/* Climb until a following subtree appears, stopping at the actual root. */
	while (node != root) {
		if (node->next != NULL)
			return node->next;
		node = node->parent;
	}

	/* Succeeded: traversal is exhausted within this rooted collection. */
	return NULL;
}

/*
 * Steps back through the members' candidates in the reverse of the order
 * collection_next visits them, from the last one when node is NULL; only the
 * kinds collection_cached remembers are walked this way.
 * The root a form's lists start at is never one of their members (it has no
 * parent to be owned through, and it is not connected), so it is not visited.
 */
static struct dom_node *
collection_previous(
	struct collection_state *state,
	struct dom_node *node)
{
	struct dom_node *root;
	struct dom_node *owner;

	/* Table rows step back through their groups' order. */
	if (state->kind == COLLECTION_TABLE_ROWS) {
		node = collection_table_previous(state, node);

		/* Succeeded: the pure native walker reports the previous current row or exhaustion. */
		return node;
	}

	/* Children, child nodes and the table, section and row lists visit only the root's direct children. */
	root = collection_root(state);
	if (state->kind == COLLECTION_CHILDREN ||
	    state->kind == COLLECTION_CHILD_NODES ||
	    state->kind == COLLECTION_TABLE_BODIES ||
	    state->kind == COLLECTION_SECTION_ROWS ||
	    state->kind == COLLECTION_ROW_CELLS) {
		if (node == NULL)
			return root->last_child;
		return node->previous;
	}

	/* The other kinds visit the root's descendants, so the step back ends at a preceding subtree's last descendant. */
	for (;;) {
		if (node == NULL) {
			node = root->last_child;
			if (node == NULL)
				return NULL;
			while (node->last_child != NULL)
				node = node->last_child;
		} else if (node->previous != NULL) {
			node = node->previous;
			while (node->last_child != NULL)
				node = node->last_child;
		} else {
			node = node->parent;
			if (node == root)
				return NULL;
		}

		/* Options keep only the descendants the select currently owns, as its forward iterator does. */
		if (state->kind != COLLECTION_OPTIONS)
			return node;
		owner = dom_option_select(node);
		if (owner == root)
			return node;
	}
}

/* Classifies all canonical uint32 indices even when the VM stores larger ones as strings. */
int
bind_legacy_index_key(
	vm_value key,
	uint32_t *index)
{
	struct vm_string *string;
	uint64_t number;
	size_t offset;
	uint16_t unit;
	int indexed;
	int is_string;

	/* Common indices use the VM's already normalized nonnegative int32 keys. */
	indexed = vm_value_is_array_index(key, index);
	if (indexed)
		return 1;
	is_string = vm_value_is_string(key);
	if (!is_string)
		return 0;
	string = (struct vm_string *)vm_value_as_cell(key);
	if (string->length == 0 || string->length > 10U)
		return 0;

	/* Leading zeroes are names, while the single zero is a valid canonical index. */
	unit = vm_string_at(string, 0);
	if (string->length > 1U && unit == '0')
		return 0;

	/* Ten decimal digits fit the wide accumulator before checking the array-index ceiling. */
	number = 0;
	for (offset = 0; offset < string->length; offset++) {
		unit = vm_string_at(string, offset);
		if (unit < '0' || unit > '9')
			return 0;
		number = number * 10U + (uint64_t)(unit - '0');
	}

	/* UINT32_MAX itself is a supported name candidate rather than an array index. */
	if (number >= UINT32_MAX)
		return 0;

	/* Succeeded: the complete unsigned index has no signed-int32 alias. */
	*index = (uint32_t)number;
	return 1;
}

/* Selects elements without conflating XML case or foreign namespace identities. */
static int
collection_matches(
	struct collection_state *state,
	struct dom_node *node)
{
	struct dom_element *element;
	struct vm_string *href;
	struct dom_element *owner;
	struct vm_object *names;
	struct vm_string *atom;
	uint32_t position;
	int same;
	int member;

	/* A NodeList of child nodes holds every kind of node, doctypes, text and comments included. */
	if (state->kind == COLLECTION_CHILD_NODES)
		return 1;

	/* Text, comments and doctypes cannot occur in an HTMLCollection. */
	if (node->type != DOM_ELEMENT)
		return 0;
	if (state->kind == COLLECTION_CHILDREN)
		return 1;

	/* document.all holds every descendant element of every namespace. */
	if (state->kind == COLLECTION_ALL)
		return 1;

	/* The name and class lists look at every namespace and every descendant element. */
	if (state->kind == COLLECTION_TAG_NAME)
		return bind_qualified_name_matches((struct dom_element *)node, state->name, (struct vm_string *)state->filter);
	if (state->kind == COLLECTION_CLASS_NAME) {
		names = vm_object_of(vm_value_cell(state->filter));
		if (names->length == 0)
			return 0;
		for (position = 0; position < names->length; position++) {
			atom = (struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_now(names))[position]);
			same = bind_element_has_class((struct dom_element *)node, atom);
			if (!same)
				return 0;
		}

		/* Succeeded: the element has every class of the list. */
		return 1;
	}
	/* The namespace lists take the local name and the namespace exactly, or "*" for any. */
	if (state->kind == COLLECTION_NAMESPACE_NAME) {
		element = (struct dom_element *)node;
		same = vm_string_equal_ascii(state->name, "*");
		if (!same) {
			same = vm_string_equal(element->local_name, state->name);
			if (!same)
				return 0;
		}

		/* An empty namespace asked for stands for no namespace. */
		atom = (struct vm_string *)state->filter;
		same = vm_string_equal_ascii(atom, "*");
		if (same)
			return 1;
		if (atom->length == 0) {
			if (element->ns != DOM_NS_NONE || element->namespace_uri != NULL)
				return 0;
			return 1;
		}

		/* Succeeded: the element's namespace is the one asked for, or not. */
		same = bind_namespace_is(element->ns, element->namespace_uri, atom);
		return same;
	}

	/* The anchors are the HTML a elements that have a name attribute, whose value may be empty. */
	if (state->kind == COLLECTION_ANCHORS) {
		element = (struct dom_element *)node;
		if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_A)
			return 0;
		href = dom_attribute_ascii(element, "name");
		return href != NULL;
	}

	/* The embeds (document.plugins too) are the HTML embed elements. */
	if (state->kind == COLLECTION_EMBEDS) {
		element = (struct dom_element *)node;
		return element->ns == DOM_NS_HTML && element->tag == DOM_TAG_EMBED;
	}
	if (state->kind == COLLECTION_ELEMENT_NAME) {
		if (((struct dom_element *)node)->ns != DOM_NS_HTML)
			return 0;
		href = dom_attribute_ascii((struct dom_element *)node, "name");
		if (href == NULL)
			return 0;
		return vm_string_equal(href, state->name);
	}

	/* A document's named members: the elements that answer to the name as an id or a name. */
	if (state->kind == COLLECTION_DOCUMENT_NAMED) {
		href = dom_named_key((struct dom_element *)node, 0);
		if (href != NULL && vm_string_equal(href, state->name))
			return 1;
		href = dom_named_key((struct dom_element *)node, 1);
		return href != NULL && vm_string_equal(href, state->name);
	}

	/* A window's named members: an id of any namespace, or a name of an embed, form, img or object (a frame's name is not one). */
	if (state->kind == COLLECTION_WINDOW_NAMED) {
		element = (struct dom_element *)node;
		href = dom_attribute_ascii(element, "id");
		if (href != NULL && vm_string_equal(href, state->name))
			return 1;
		if (element->tag == DOM_TAG_IFRAME)
			return 0;
		href = dom_named_key(element, 0);
		return href != NULL && vm_string_equal(href, state->name);
	}

	/* Ordinary live form ownership can include controls outside the form subtree. */
	element = (struct dom_element *)node;
	if (state->kind == COLLECTION_RADIO_IMAGES) {
		same = vm_string_equal_ascii(element->local_name, "img");
		if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_IMG || !same)
			return 0;
		owner = dom_form_owner(element);
		if (owner != (struct dom_element *)state->root)
			return 0;
		same = collection_name_matches(node, state->name);
		if (!same)
			return 0;

		/* Succeeded: this image of the form has the list's name. */
		return 1;
	}
	if (state->kind == COLLECTION_CONTROLS || state->kind == COLLECTION_RADIO) {
		member = dom_form_control_member(element);
		if (!member)
			return 0;
		owner = dom_form_owner(element);
		if (owner != (struct dom_element *)state->root)
			return 0;

		/* Duplicate lists apply their captured exact name to current associated members. */
		if (state->kind == COLLECTION_RADIO) {
			same = collection_name_matches(node, state->name);
			if (!same)
				return 0;
		}

		/* Succeeded: this current member belongs to this form and optional name filter. */
		return 1;
	}

	/* The pure option iterator already excluded every foreign or blocked descendant. */
	if (state->kind == COLLECTION_OPTIONS)
		return 1;

	/* Local names are case-sensitive in XML even though the internal tag enum folds them. */
	element = (struct dom_element *)node;
	if (element->ns != DOM_NS_HTML)
		return 0;

	/* HTML forms do not require a control, name, id or particular content attribute. */
	if (state->kind == COLLECTION_FORMS) {
		same = vm_string_equal_ascii(element->local_name, "form");
		if (!same)
			return 0;

		/* Succeeded: this descendant is an HTML namespace form with exact local case. */
		return 1;
	}

	/* Image membership depends on exact native namespace and local name, independently of attributes. */
	if (state->kind == COLLECTION_IMAGES) {
		same = vm_string_equal_ascii(element->local_name, "img");
		if (!same)
			return 0;

		/* Succeeded: this current descendant is an actual HTML namespace img element. */
		return 1;
	}

	/* Script membership, like images, depends only on the HTML namespace and the exact local name. */
	if (state->kind == COLLECTION_SCRIPTS) {
		same = vm_string_equal_ascii(element->local_name, "script");
		if (!same)
			return 0;

		/* Succeeded: this current descendant is an actual HTML namespace script element. */
		return 1;
	}

	/* A datalist's options, disabled ones and those inside other elements included. */
	if (state->kind == COLLECTION_DATALIST) {
		same = collection_table_html(node, DOM_TAG_OPTION);
		return same;
	}

	/* A fieldset's listed elements, an image input included, whatever form they belong to. */
	if (state->kind == COLLECTION_FIELDSET) {
		element = (struct dom_element *)node;
		if (element->ns != DOM_NS_HTML)
			return 0;
		if ((node->flags & DOM_NODE_FORM_CUSTOM) != 0U)
			return 1;
		switch (element->tag) {
		case DOM_TAG_BUTTON:
		case DOM_TAG_FIELDSET:
		case DOM_TAG_INPUT:
		case DOM_TAG_OBJECT:
		case DOM_TAG_OUTPUT:
		case DOM_TAG_SELECT:
		case DOM_TAG_TEXTAREA:
			same = collection_table_html(node, element->tag);
			return same;
		default:
			return 0;
		}
	}

	/* The selected options of a select's list. */
	if (state->kind == COLLECTION_SELECTED_OPTIONS) {
		element = (struct dom_element *)node;
		return element->option_selected != 0;
	}

	/* A control's labels are the HTML label elements whose labeled control it is. */
	if (state->kind == COLLECTION_LABELS) {
		same = collection_table_html(node, DOM_TAG_LABEL);
		if (!same)
			return 0;
		owner = dom_label_control((struct dom_element *)node);
		return owner == (struct dom_element *)state->root;
	}

	/* A map's areas are its HTML area descendants of the exact local name, whatever their attributes. */
	if (state->kind == COLLECTION_MAP_AREAS) {
		same = collection_table_html(node, DOM_TAG_AREA);
		if (!same)
			return 0;

		/* Succeeded: this current descendant is an actual HTML namespace area element. */
		return 1;
	}

	/* Table-family lists reuse native legacy properties with tightly scoped actual membership. */
	if (state->kind == COLLECTION_TABLE_BODIES) {
		same = collection_table_html(node, DOM_TAG_TBODY);
		if (!same)
			return 0;

		/* Succeeded: this actual native candidate satisfies the requested membership. */
		return 1;
	}

	/* The ordered iterator supplies only direct actual table rows from eligible sections. */
	if (state->kind == COLLECTION_TABLE_ROWS || state->kind == COLLECTION_SECTION_ROWS) {
		same = collection_table_html(node, DOM_TAG_TR);
		if (!same)
			return 0;

		/* Succeeded: this actual native candidate satisfies the requested membership. */
		return 1;
	}

	/* A row's direct cells can be td or th, but no other direct child or descendant. */
	if (state->kind == COLLECTION_ROW_CELLS) {
		same = collection_table_html(node, DOM_TAG_TD);
		if (same)
			return 1;
		same = collection_table_html(node, DOM_TAG_TH);
		if (!same)
			return 0;

		/* Succeeded: this actual native candidate satisfies the requested membership. */
		return 1;
	}

	/* Links independently require exact anchor or area local names. */
	same = vm_string_equal_ascii(element->local_name, "a");
	if (!same) {
		same = vm_string_equal_ascii(element->local_name, "area");
		if (!same)
			return 0;
	}

	/* Attribute presence, including an empty value, establishes link membership. */
	href = dom_attribute_ascii(element, "href");
	if (href == NULL)
		return 0;

	/* Succeeded: this HTML anchor or area currently carries a href attribute. */
	return 1;
}

/* Finds an indexed member without allocating or caching a snapshot of its tree. */
static struct dom_node *
collection_index(
	struct collection_state *state,
	uint32_t index)
{
	struct dom_node *node;
	struct dom_node *from;
	struct collection_nodes *list;
	uint32_t position;
	uint32_t distance;
	int backward;
	int cached;
	int matches;

	/* A static list reads its fixed members directly. */
	if (state->kind == COLLECTION_STATIC) {
		list = (struct collection_nodes *)state->filter;
		if (index < list->count)
			return list->nodes[index];
		return NULL;
	}

	/* A remembered length rules out an index past the end without a walk. */
	cached = collection_cached(state);
	if (cached && (state->cache_valid & COLLECTION_CACHE_LENGTH) != 0 && index >= state->cache_length)
		return NULL;

	/* Count from the nearest known point: the start, the remembered member in either direction, or the end. */
	from = NULL;
	position = 0;
	distance = index;
	backward = 0;
	if (cached && (state->cache_valid & COLLECTION_CACHE_NODE) != 0) {
		if (index == state->cache_index)
			return state->cache_node;
		if (index > state->cache_index) {
			from = state->cache_node;
			position = state->cache_index;
			distance = index - state->cache_index;
		} else if (cached && state->cache_index - index < distance) {
			from = state->cache_node;
			position = state->cache_index;
			distance = state->cache_index - index;
			backward = 1;
		}
	}
	if (cached && (state->cache_valid & COLLECTION_CACHE_LENGTH) != 0 && state->cache_length - index < distance) {
		from = NULL;
		position = state->cache_length;
		backward = 1;
	}

	/* Count current members back in reverse tree order from the remembered one or the end. */
	if (backward) {
		node = collection_previous(state, from);
		while (node != NULL) {
			matches = collection_matches(state, node);
			if (matches) {
				position--;
				if (index == position)
					goto found;
			}

			/* Continue through the current rooted links before this candidate. */
			node = collection_previous(state, node);
		}

		/* A remembered point that no longer agrees with the tree falls back to a count from the start. */
		from = NULL;
		position = 0;
	}

	/* Count only current members in their actual tree order, from the start or after the remembered one. */
	if (from != NULL) {
		node = collection_next(state, from);
		position++;
	} else {
		node = collection_next(state, NULL);
		position = 0;
	}
	while (node != NULL) {
		matches = collection_matches(state, node);
		if (matches) {
			if (index == position)
				goto found;
			position++;
		}

		/* Continue through the current rooted links after this candidate. */
		node = collection_next(state, node);
	}

	/* The walk reached the end: the count is the length. */
	if (cached) {
		state->cache_length = position;
		state->cache_valid |= COLLECTION_CACHE_LENGTH;
	}

	/* Succeeded: no indexed member exists, permitting ordinary property fallback. */
	return NULL;

found:
	/* Remember the member so that a nearby index starts its count here. */
	if (cached) {
		state->cache_node = node;
		vm_heap_barrier(node->document->heap, &state->cell, node);
		state->cache_index = index;
		state->cache_valid |= COLLECTION_CACHE_NODE;
	}

	/* Succeeded: the indexed current member was counted. */
	return node;
}

/* Chooses the first id or HTML name match in tree order, without global id priority. */
static struct dom_node *
collection_named(
	struct collection_state *state,
	struct vm_string *name)
{
	struct dom_node *firsts[2];
	struct dom_node *node;
	struct dom_element *element;
	struct vm_string *attribute;
	int counts[2];
	int matches;
	int same;
	int status;

	/* An empty key never matches an empty id or name. */
	if (name->length == 0)
		return NULL;

	/* A form's controls are looked through in the form's own list (without memory for one, in the tree). */
	if (state->kind == COLLECTION_CONTROLS) {
		status = form_count((struct dom_element *)state->root, name, counts, firsts);
		if (status == 0)
			return firsts[0];
	}

	/* Attribute mutation is observed each time, including changes on detached roots. */
	node = collection_next(state, NULL);
	while (node != NULL) {
		matches = collection_matches(state, node);
		if (matches) {
			element = (struct dom_element *)node;
			attribute = dom_attribute_ascii(element, "id");
			if (attribute != NULL) {
				same = vm_string_equal(attribute, name);
				if (same)
					return node;
			}

			/* Only HTML namespace elements expose name attributes as member names. */
			if (element->ns == DOM_NS_HTML) {
				attribute = dom_attribute_ascii(element, "name");
				if (attribute != NULL) {
					same = vm_string_equal(attribute, name);
					if (same)
						return node;
				}
			}
		}

		/* Continue through the current rooted links after this candidate. */
		node = collection_next(state, node);
	}

	/* Succeeded: no current member carries this exact nonempty key. */
	return NULL;
}

/* Real own expandos and prototype properties hide legacy names without invoking getters. */
int
bind_legacy_name_visible(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key)
{
	struct vm_object *prototype;
	struct vm_property property;
	vm_value prototype_value;
	size_t mark;
	int found;

	/* This explicit ordinary bypass avoids recursively dispatching this collection. */
	found = vm_object_get_own_ordinary(object, key, &property);
	if (found != 0)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &key);
	vm_pin_local(heap, &prototype_value);

	/* An own property anywhere on the prototype chain wins over a legacy member name. */
	prototype = vm_object_prototype(vm_object_now(object));
	while (prototype != NULL) {
		prototype_value = vm_value_cell(prototype);
		found = vm_object_get_own(heap, prototype, key, &property);
		if (found < 0)
			return vm_pin_return(heap, mark, found);
		if (found != 0)
			return vm_pin_return(heap, mark, 0);
		prototype = vm_object_prototype(vm_object_of(prototype_value));
	}

	/* Succeeded: absent ordinary properties allow the legacy name to become visible. */
	return vm_pin_return(heap, mark, 1);
}

/* Supplies caller-owned readonly virtual data records for current indices and visible names. */
static int
collection_get_own(
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	struct vm_heap *heap;
	struct collection_state *state;
	struct dom_node *node;
	vm_value object_value;
	uint32_t index;
	size_t mark;
	int is_index;
	int is_string;
	int visible;
	int status;

	/* Supported indices take precedence; missing numeric indices never fall through to names. */
	object = vm_object_now(object);
	state = (struct collection_state *)vm_value_as_cell(object->internal);
	is_index = bind_legacy_index_key(key, &index);
	if (is_index) {
		status = collection_indexed_property(state, index, object, property);
		return status;
	}

	/* Duplicate lists expose indices only, leaving every nonindex key ordinary. */
	if (collection_node_list(state->kind))
		return 0;

	/* Symbols are ordinary expandos rather than legacy member names. */
	is_string = vm_value_is_string(key);
	if (!is_string)
		return 0;

	/* Keeps the wrapper and key across the visibility walk and member wrapping. */
	heap = state->root->document->heap;
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &key);
	object_value = vm_value_cell(object);
	vm_pin_argument(heap, &object_value);

	visible = bind_legacy_name_visible(heap, vm_object_of(object_value), key);
	if (visible <= 0)
		return vm_pin_return(heap, mark, visible);

	/* Returning missing lets the VM inspect its actual ordinary own storage. */
	node = collection_named(state, (struct vm_string *)vm_value_as_cell(key));
	if (node == NULL)
		return vm_pin_return(heap, mark, 0);

	/* Node wrappers resolve the actual owner or private XML snapshot without a raw realm. */
	if (state->kind == COLLECTION_CONTROLS) {
		status = collection_named_value(state, (struct vm_string *)vm_value_as_cell(key), &property->temporary);
	} else {
		status = bind_wrap(NULL, node, &property->temporary);
	}

	/* A failed member or duplicate wrapper never publishes a partial descriptor. */
	if (status != 0) {
		status = -status;
		return vm_pin_return(heap, mark, status);
	}
	property->holder = vm_object_of(object_value);
	property->value = &property->temporary;
	property->attributes = VM_PROPERTY_CONFIGURABLE;

	/* Succeeded: this descriptor owns its temporary value until the caller consumes it. */
	return vm_pin_return(heap, mark, 1);
}

/* Appends a visible supported name; final native/ordinary key merging removes duplicates. */
static int
collection_name_key(
	struct vm_heap *heap,
	struct vm_object *object,
	struct vm_string *name,
	struct wb_vector *keys)
{
	vm_value key;
	int visible;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &key);

	/* No empty attribute creates a legacy supported property name. */
	if (name == NULL || name->length == 0)
		return vm_pin_return(heap, mark, 0);
	status = vm_key_from_string(heap, name, &key);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	visible = bind_legacy_name_visible(heap, object, key);
	if (visible < 0) {
		status = -visible;
		return vm_pin_return(heap, mark, status);
	}
	if (!visible)
		return vm_pin_return(heap, mark, 0);

	/* VM merging preserves the first appearance of each normalized key. */
	status = wb_vector_push(keys, &key);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: this visible name contributes to the ordered native key prefix. */
	return vm_pin_return(heap, mark, 0);
}

/* Appends one index's key, normalized exactly as script access does. */
static int
collection_index_key(
	struct vm_heap *heap,
	uint32_t index,
	struct wb_vector *keys)
{
	vm_value key;
	char text[11];
	int printed;
	int status;

	/* Decimal keys preserve full uint32 index identity instead of signed-int32 aliases. */
	printed = snprintf(text, sizeof(text), "%u", (unsigned)index);
	if (printed < 0 || (size_t)printed >= sizeof(text))
		return EINVAL;

	/* Normalize common keys exactly as script access does, preserving native deduplication. */
	if (index <= INT32_MAX) {
		key = vm_value_int32((int32_t)index);
	} else {
		key = vm_key_from_ascii(heap, text);
		if (key == VM_VALUE_EMPTY)
			return ENOMEM;
	}

	/* The key prefix observes the same normalized identity as property lookup. */
	status = wb_vector_push(keys, &key);
	if (status != 0)
		return status;

	/* Succeeded: the key is appended. */
	return 0;
}

/* Enumerates current numeric indices before tree-ordered nonenumerable member names. */
static int
collection_own_keys(
	struct vm_heap *heap,
	struct vm_object *object,
	struct wb_vector *keys)
{
	struct collection_state *state;
	struct dom_node *node;
	struct dom_element *element;
	struct collection_nodes *list;
	struct vm_string *name;
	uint32_t index;
	int matches;
	vm_value object_value;
	size_t mark;
	int status;

	/* A static list has an index key for each fixed member and no names. */
	state = (struct collection_state *)vm_value_as_cell(vm_object_now(object)->internal);
	if (state->kind == COLLECTION_STATIC) {
		list = (struct collection_nodes *)state->filter;
		for (index = 0; index < list->count; index++) {
			status = collection_index_key(heap, index, keys);
			if (status != 0)
				return status;
		}
		return 0;
	}

	/* The index keys of the current members. */
	status = collection_index_keys(heap, state, keys);
	if (status != 0)
		return status;

	/* NodeList has no legacy supported property names. */
	if (collection_node_list(state->kind))
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(heap);
	object_value = vm_value_cell(object);
	vm_pin_argument(heap, &object_value);

	/* Each current member contributes its id, followed by its HTML namespace name. */
	node = collection_next(state, NULL);
	while (node != NULL) {
		matches = collection_matches(state, node);
		if (matches) {
			element = (struct dom_element *)node;
			name = dom_attribute_ascii(element, "id");
			status = collection_name_key(heap, vm_object_of(object_value), name, keys);
			if (status != 0)
				return vm_pin_return(heap, mark, status);

			/* Foreign names never contribute, although foreign ids still do. */
			if (element->ns == DOM_NS_HTML) {
				name = dom_attribute_ascii(element, "name");
				status = collection_name_key(heap, vm_object_of(object_value), name, keys);
				if (status != 0)
					return vm_pin_return(heap, mark, status);
			}
		}

		/* Continue through the current rooted links after this candidate. */
		node = collection_next(state, node);
	}

	/* Succeeded: ordinary strings and symbols are appended by the VM afterward. */
	return vm_pin_return(heap, mark, 0);
}

/* Refuses indexed setters and unshadowed supported names, leaving ordinary expandos intact. */
static int
collection_define(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	const struct vm_descriptor *descriptor,
	int *handled,
	int *done)
{
	struct collection_state *state;
	struct dom_node *node;
	struct vm_property property;
	uint32_t index;
	int is_index;
	int is_string;
	int found;
	int status;

	/* Every canonical numeric index refuses definition, even beyond the current list, but an options collection's. */
	*handled = 0;
	*done = 0;
	state = (struct collection_state *)vm_value_as_cell(vm_object_now(object)->internal);
	is_index = bind_legacy_index_key(key, &index);
	if (is_index) {
		*handled = 1;

		/* Only an options collection has an indexed setter. */
		if (state->kind != COLLECTION_OPTIONS)
			return 0;
		status = collection_option_define(realm, state->root, index, descriptor, done);
		return status;
	}

	/* An ordinary own expando remains independent when DOM changes later add the name. */
	is_string = vm_value_is_string(key);
	if (!is_string)
		return 0;
	found = vm_object_get_own_ordinary(object, key, &property);
	if (found != 0)
		return 0;

	/* NodeList permits ordinary string expandos even when they match member ids or names. */
	if (collection_node_list(state->kind))
		return 0;

	/* A supported member name has no named setter even when a prototype hides it. */
	node = collection_named(state, (struct vm_string *)vm_value_as_cell(key));
	if (node != NULL)
		*handled = 1;

	/* Succeeded: the VM can distinguish native refusal from ordinary fallback. */
	return 0;
}

/* Virtual configurable descriptors still have no legacy indexed or named deleter. */
static int
collection_delete(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	int *handled,
	int *deleted)
{
	struct collection_state *state;
	struct vm_property property;
	struct dom_node *node;
	uint32_t index;
	int is_index;
	int found;

	UNUSED_PARAMETER(heap);

	/* Missing numeric indices succeed, and currently supported numeric indices stay. */
	*handled = 1;
	*deleted = 1;
	state = (struct collection_state *)vm_value_as_cell(vm_object_now(object)->internal);
	is_index = bind_legacy_index_key(key, &index);
	if (is_index) {
		node = collection_index(state, index);
		if (node != NULL)
			*deleted = 0;
		return 0;
	}

	/* Only a currently visible virtual named descriptor refuses deletion. */
	found = collection_get_own(object, key, &property);
	if (found < 0)
		return -found;
	if (found != 0) {
		*deleted = 0;
		return 0;
	}

	/* A hidden or absent name leaves deletion to ordinary own storage. */
	*handled = 0;

	/* Succeeded: hidden names and ordinary properties use ordinary deletion rules. */
	return 0;
}

/* Legacy platform objects cannot be sealed while their membership remains live. */
static int
collection_prevent_extensions(
	struct vm_object *object,
	int *allowed)
{
	UNUSED_PARAMETER(object);

	/* Refusal precedes every integrity operation's flag or descriptor mutation. */
	*allowed = 0;

	/* Succeeded: the VM observes the specified refusal without altering the object. */
	return 0;
}

/* Counts members from the current tree rather than a stored array length. */
static int
collection_length(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct collection_state *state;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The HTMLCollection brand excludes duplicate NodeList wrappers. */
	status = collection_this(realm, receiver, 0, &state);
	if (status != 0)
		return status;

	/* Count current members without a cached snapshot. */
	status = collection_read_length(state, result);
	if (status != 0)
		return status;

	/* Succeeded: this collection reports its live unsigned length. */
	return 0;
}

/* Counts native members independently of the public interface brand. */
static int
collection_read_length(
	struct collection_state *state,
	vm_value *result)
{
	struct collection_nodes *list;
	struct dom_node *node;
	uint32_t length;
	int cached;
	int matches;

	/* A static list's length is fixed. */
	if (state->kind == COLLECTION_STATIC) {
		list = (struct collection_nodes *)state->filter;
		*result = vm_value_number((double)list->count);
		return 0;
	}

	/* A length remembered for this tree is current. */
	cached = collection_cached(state);
	if (cached && (state->cache_valid & COLLECTION_CACHE_LENGTH) != 0) {
		*result = vm_value_number((double)state->cache_length);
		return 0;
	}

	/* Overflow is an error rather than an unsigned wrap into an empty collection. */
	length = 0;
	node = collection_next(state, NULL);
	while (node != NULL) {
		matches = collection_matches(state, node);
		if (matches) {
			if (length == UINT32_MAX)
				return EOVERFLOW;
			length++;
		}

		/* Continue through the current rooted links after this candidate. */
		node = collection_next(state, node);
	}

	/* Remember the count until the tree changes. */
	if (cached) {
		state->cache_length = length;
		state->cache_valid |= COLLECTION_CACHE_LENGTH;
	}

	/* Succeeded: the full unsigned member count is returned without int32 truncation. */
	*result = vm_value_number((double)length);
	return 0;
}

/* Finds the select of an options collection and its wrapper, which receives the select's own operations. */
static int
options_select(
	struct vm_realm *realm,
	vm_value receiver,
	struct collection_state **state,
	vm_value *select)
{
	int status;

	/* Only a genuine options collection, not another HTMLCollection. */
	status = collection_this(realm, receiver, 0, state);
	if (status != 0)
		return status;
	if ((*state)->kind != COLLECTION_OPTIONS) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The select's wrapper, in its own document's realm. */
	status = bind_wrap(NULL, (*state)->root, select);
	if (status != 0)
		return status;

	/* Succeeded: the operations can act on the select. */
	return 0;
}

/* Reads the length of an options collection. */
static int
options_length_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct collection_state *state;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The getter takes only an options collection. */
	status = collection_this(realm, receiver, 0, &state);
	if (status != 0)
		return status;
	if (state->kind != COLLECTION_OPTIONS) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the live count of the select's options. */
	status = collection_read_length(state, result);
	return status;
}

/* Sets the length of an options collection, shortening or padding the select's list. */
static int
options_length_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct collection_state *state;
	vm_value select;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &select);

	/* The select acts on the converted length. */
	*result = VM_VALUE_UNDEFINED;
	status = options_select(realm, receiver, &state, &select);
	if (status != 0)
		return status;
	status = bind_select_length_set(realm, state->root, js_argument(args, count, 0));
	return status;
}

/* Reads the select's selected index. */
static int
options_index_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct collection_state *state;
	vm_value select;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &select);

	/* The select's own getter. */
	status = options_select(realm, receiver, &state, &select);
	if (status != 0)
		return status;
	status = vm_native_run(realm, bind_select_index_get, select, args, count, result);
	return status;
}

/* Sets the select's selected index. */
static int
options_index_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct collection_state *state;
	vm_value select;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &select);

	/* The select's own setter. */
	status = options_select(realm, receiver, &state, &select);
	if (status != 0)
		return status;
	status = vm_native_run(realm, bind_select_index_set, select, args, count, result);
	return status;
}

/* Adds an option or an optgroup to the select. */
static int
options_add(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct collection_state *state;
	vm_value select;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &select);

	/* The select's own add. */
	status = options_select(realm, receiver, &state, &select);
	if (status != 0)
		return status;
	status = vm_native_run(realm, bind_select_add, select, args, count, result);
	return status;
}

/* Removes the option at an index; unlike the select's remove, the index is required. */
static int
options_remove(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct collection_state *state;
	vm_value select;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &select);

	/* Without an index nothing is removed (the select's remove() would take the select itself). */
	status = options_select(realm, receiver, &state, &select);
	if (status != 0)
		return status;
	if (count == 0) {
		status = vm_throw_type_error(realm, "HTMLOptionsCollection.remove requires an index.");
		return status;
	}
	status = vm_native_run(realm, bind_select_remove, select, args, count, result);
	return status;
}

/* Applies one unsigned conversion after branding, then observes the current indexed member. */
static int
collection_item(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct collection_state *state;
	int status;

	/* Native receiver identity is established before user argument conversion. */
	status = collection_this(realm, receiver, 0, &state);
	if (status != 0)
		return status;

	/* The common indexed algorithm converts once and then reads current members. */
	status = collection_read_item(realm, state, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: this HTMLCollection returned its current member or null. */
	return 0;
}

/* Applies one unsigned conversion after branding and then observes live membership. */
static int
collection_read_item(
	struct vm_realm *realm,
	struct collection_state *state,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	uint32_t index;
	struct vm_cell *state_root;
	int status;

	/* A required argument is checked before invoking its conversion. */
	if (count == 0) {
		status = vm_throw_type_error(realm, "HTMLCollection.item requires an index.");
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the requested native exception is installed. */
		return VM_THROWN;
	}

	/* The native callee retains genuine state through user conversion and result publication. */
	state_root = &state->cell;
	status = vm_heap_add_root(realm->heap, &state_root);
	if (status != 0)
		return status;

	/* Conversion may mutate membership and therefore precedes the live search. */
	status = vm_to_uint32(realm, args[0], &index);
	if (status != 0)
		goto cleanup;

	/* Missing members are null through this method, unlike missing own properties. */
	node = collection_index(state, index);
	if (node == NULL) {
		*result = VM_VALUE_NULL;
	} else {
		/* Resolve the member in its actual owning Document prototype graph. */
		status = bind_wrap(NULL, node, result);
		if (status != 0)
			goto cleanup;
	}

cleanup:
	/* Conversion errors, missing members and complete publication release the same native ownership. */
	vm_heap_remove_root(realm->heap, &state_root);
	if (status != 0)
		return status;

	/* Succeeded: conversion-time DOM changes are reflected in the returned Node. */
	return 0;
}

/* Applies one string conversion after branding, then finds the current first named member. */
static int
collection_named_item(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct collection_state *state;
	struct dom_node *node;
	struct vm_string *name;
	struct vm_cell *state_root;
	int status;

	/* Actual native branding precedes a potentially side-effecting DOMString conversion. */
	status = collection_this(realm, receiver, 0, &state);
	if (status != 0)
		return status;
	if (count == 0) {
		status = vm_throw_type_error(realm, "HTMLCollection.namedItem requires a name.");
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the requested native exception is installed. */
		return VM_THROWN;
	}

	/* The native callee retains genuine state through user conversion and result publication. */
	state_root = &state->cell;
	status = vm_heap_add_root(realm->heap, &state_root);
	if (status != 0)
		return status;

	/* Conversion may mutate names and therefore precedes the live search. */
	status = vm_to_string(realm, args[0], &name);
	if (status != 0)
		goto cleanup;

	/* No global id priority overrides an earlier matching HTML name attribute. */
	node = collection_named(state, name);
	if (node == NULL) {
		*result = VM_VALUE_NULL;
	} else {
		/* Resolve the member in its actual owning Document prototype graph. */
		status = bind_wrap(NULL, node, result);
		if (status != 0)
			goto cleanup;
	}

cleanup:
	/* Conversion errors, missing members and complete publication release the same native ownership. */
	vm_heap_remove_root(realm->heap, &state_root);
	if (status != 0)
		return status;

	/* Succeeded: this first current member carries the exact requested id or HTML name. */
	return 0;
}

/* Finds a member of document.all by an index or a name, whichever the argument spells. */
static int
all_item(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct collection_state *state;
	struct dom_node *node;
	struct vm_string *name;
	struct vm_cell *state_root;
	uint32_t index;
	int indexed;
	int status;

	/* Native receiver identity is established before user argument conversion. */
	status = collection_this(realm, receiver, 0, &state);
	if (status != 0)
		return status;

	/* No argument, or undefined, finds nothing. */
	*result = VM_VALUE_NULL;
	if (count == 0 || args[0] == VM_VALUE_UNDEFINED)
		return 0;

	/* The native callee retains genuine state through user conversion and result publication. */
	state_root = &state->cell;
	status = vm_heap_add_root(realm->heap, &state_root);
	if (status != 0)
		return status;

	/* A canonical index of the converted string selects by position, anything else by id or name. */
	status = vm_to_string(realm, args[0], &name);
	if (status != 0)
		goto cleanup;
	indexed = bind_legacy_index_key(vm_value_cell(name), &index);
	if (indexed)
		node = collection_index(state, index);
	else
		node = collection_named(state, name);

	/* Resolve the member in its actual owning Document prototype graph. */
	if (node != NULL) {
		status = bind_wrap(NULL, node, result);
		if (status != 0)
			goto cleanup;
	}

cleanup:
	/* Conversion errors, missing members and complete publication release the same native ownership. */
	vm_heap_remove_root(realm->heap, &state_root);
	if (status != 0)
		return status;

	/* Succeeded: the current member or null. */
	return 0;
}

/* Owner-based membership follows the form after it moves to a different tree root. */
static struct dom_node *
collection_root(
	struct collection_state *state)
{
	struct dom_node *root;

	/* Ordinary descendant collections keep their original explicit root. */
	root = state->root;
	if (state->kind != COLLECTION_CONTROLS && state->kind != COLLECTION_LABELS && !collection_radio(state->kind))
		return root;

	/* Connected external controls and detached subtree controls share this actual root. */
	while (root->parent != NULL)
		root = root->parent;

	/* Succeeded: membership is bounded by the form's current tree. */
	return root;
}

/* Counts a member once even when both its id and its name match the same key. */
static int
collection_name_matches(
	struct dom_node *node,
	struct vm_string *name)
{
	struct dom_element *element;
	struct vm_string *attribute;
	int same;

	/* The empty string never denotes a supported member name. */
	if (name->length == 0)
		return 0;

	/* Actual members are elements; no-namespace ids take part independently of names. */
	element = (struct dom_element *)node;
	attribute = dom_attribute_ascii(element, "id");
	if (attribute != NULL) {
		same = vm_string_equal(attribute, name);
		if (same)
			return 1;
	}

	/* Only actual HTML members expose name content attributes as collection names. */
	if (element->ns != DOM_NS_HTML)
		return 0;
	attribute = dom_attribute_ascii(element, "name");
	if (attribute == NULL)
		return 0;
	same = vm_string_equal(attribute, name);
	if (!same)
		return 0;

	/* Succeeded: this one member matches at least one of its two attributes. */
	return 1;
}

/* Returns the cached RadioNodeList for a form and name, creating and storing it on the form's controls collection if absent. */
static int
collection_radio_cached(
	struct dom_node *root,
	enum collection_kind kind,
	struct vm_string *name,
	struct vm_object **out)
{
	struct dom_element *form;
	struct vm_heap *heap;
	struct vm_object *controls;
	struct collection_state *controls_state;
	struct vm_object *cache;
	struct vm_object *made;
	vm_value cache_value;
	vm_value found;
	vm_value wrapper;
	size_t mark;
	int status;

	/* Only form elements cache per-name RadioNodeLists. */
	if (root->type != DOM_ELEMENT) {
		status = collection_create(NULL, root, kind, name, out);
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	form = (struct dom_element *)root;
	heap = root->document->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &cache_value);
	vm_pin_local(heap, &found);
	vm_pin_local(heap, &wrapper);

	/* Ensures the form owns its controls collection so the cache dies with the form. */
	if (form->controls_collection == NULL) {
		status = collection_create(NULL, root, COLLECTION_CONTROLS, NULL, &controls);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
		form->controls_collection = controls;
		dom_node_barrier(root, controls);
	}
	controls = form->controls_collection;
	controls_state = (struct collection_state *)vm_value_as_cell(vm_object_now(controls)->internal);

	/* Selects or creates the null-prototype map for controls or images. */
	cache = kind == COLLECTION_RADIO_IMAGES ? controls_state->radio_images_cache : controls_state->radio_cache;
	if (cache == NULL) {
		cache = vm_object_create(heap, NULL);
		if (cache == NULL)
			return vm_pin_return(heap, mark, ENOMEM);
		if (kind == COLLECTION_RADIO_IMAGES)
			controls_state->radio_images_cache = cache;
		else
			controls_state->radio_cache = cache;
		vm_heap_barrier(heap, &controls_state->cell, &cache->cell);
	}
	cache_value = vm_value_cell(vm_object_now(cache));

	/* Returns the existing cached RadioNodeList when present. */
	found = VM_VALUE_UNDEFINED;
	status = vm_object_get(heap, vm_object_of(cache_value), vm_value_cell(name), &found);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	if (vm_value_is_object(found)) {
		*out = vm_object_of(found);
		return vm_pin_return(heap, mark, 0);
	}

	/* Creates and caches a new live RadioNodeList for this form and name. */
	status = collection_create(NULL, root, kind, name, &made);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	wrapper = vm_value_cell(made);
	status = vm_object_define(heap, vm_object_of(cache_value), vm_value_cell(name), wrapper, VM_PROPERTY_DEFAULT);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	*out = vm_object_of(wrapper);

	/* Succeeded: the cached live RadioNodeList is returned. */
	return vm_pin_return(heap, mark, 0);
}

/*
 * Gives the live list of a kind and name under a document that a window keeps
 * in *lists, so that two reads of the name give the same object; makes it, and
 * the map, the first time, or again when the window showed another document.
 * The map is kept by the property's key: the name of a number is a new string
 * at every read, its key is not.
 */
static int
collection_named_cached(
	struct vm_object **lists,
	struct dom_document *document,
	enum collection_kind kind,
	vm_value key,
	struct vm_string *name,
	struct vm_object **out)
{
	struct vm_heap *heap;
	struct vm_object *map;
	struct vm_object *wrapper;
	struct collection_state *state;
	vm_value kept;
	vm_value lists_value;
	vm_value found;
	vm_value wrapper_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	heap = document->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &kept);
	vm_pin_local(heap, &lists_value);
	vm_pin_local(heap, &found);
	vm_pin_local(heap, &wrapper_value);
	vm_pin_argument(heap, &key);
	vm_keep(&kept, name);

	/* The map of names, which has no prototype. */
	map = *lists;
	if (map == NULL) {
		map = vm_object_create(heap, NULL);
		if (map == NULL)
			return vm_pin_return(heap, mark, ENOMEM);
	}
	lists_value = vm_value_cell(vm_object_now(map));

	/* The list kept for the name, when it is of this document. */
	found = VM_VALUE_UNDEFINED;
	status = vm_object_get(heap, vm_object_of(lists_value), key, &found);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	if (vm_value_is_object(found)) {
		wrapper = vm_object_of(found);
		state = (struct collection_state *)vm_value_as_cell(wrapper->internal);
		if (state->root == &document->node) {
			*lists = vm_object_of(lists_value);
			*out = wrapper;
			return vm_pin_return(heap, mark, 0);
		}
	}

	/* A new live list, kept for the name. */
	status = collection_create(NULL, &document->node, kind, name, &wrapper);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	wrapper_value = vm_value_cell(wrapper);
	status = vm_object_define(heap, vm_object_of(lists_value), key, wrapper_value, VM_PROPERTY_DEFAULT);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: *lists holds the current map and *out is the list of the name. */
	*lists = vm_object_of(lists_value);
	*out = vm_object_of(wrapper_value);
	return vm_pin_return(heap, mark, 0);
}

/* Resolves a controls name to null, one member, or a live duplicate list. */
static int
collection_named_value(
	struct collection_state *state,
	struct vm_string *name,
	vm_value *result)
{
	struct dom_node *firsts[2];
	struct vm_object *wrapper;
	int counts[2];
	int status;

	/* The controls of the name, up to two. */
	status = form_count((struct dom_element *)state->root, name, counts, firsts);
	if (status != 0)
		return status;

	/* The cached list captures the name, retaining no snapshot of its current members. */
	if (counts[0] > 1) {
		status = collection_radio_cached(state->root, COLLECTION_RADIO, name, &wrapper);
		if (status != 0)
			return status;
		*result = vm_value_cell(wrapper);
		return 0;
	}

	/* Methods distinguish an empty match from a missing virtual named property. */
	if (firsts[0] == NULL) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* A single match resolves through its actual Document's cached Node wrapper. */
	status = bind_wrap(NULL, firsts[0], result);
	if (status != 0)
		return status;

	/* Succeeded: exactly one current associated member has this name. */
	return 0;
}

/* Overrides HTMLCollection's first-match method with controls' duplicate-list result. */
static int
controls_named_item(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct collection_state *state;
	struct vm_string *name;
	struct vm_cell *roots[2];
	unsigned registered;
	int status;

	/* The more specific brand precedes argument count and every user conversion. */
	status = collection_this(realm, receiver, 0, &state);
	if (status != 0)
		return status;
	if (state->kind != COLLECTION_CONTROLS) {
		status = bind_throw_illegal(realm);
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the requested native exception is installed. */
		return VM_THROWN;
	}

	/* A required DOMString must be supplied before conversion can run. */
	if (count == 0) {
		status = vm_throw_type_error(realm, "HTMLFormControlsCollection.namedItem requires a name.");
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the requested native exception is installed. */
		return VM_THROWN;
	}

	/* The native callee retains genuine state and converted name through result publication. */
	roots[0] = &state->cell;
	roots[1] = NULL;
	registered = 0U;
	for (registered = 0U; registered < 2U; registered++) {
		status = vm_heap_add_root(realm->heap, &roots[registered]);
		if (status != 0)
			goto cleanup;
	}

	/* Conversion-time DOM changes are observed by the subsequent current-member search. */
	status = bind_to_string(realm, args[0], &name);
	if (status != 0)
		goto cleanup;
	roots[1] = &name->cell;
	status = collection_named_value(state, name, result);
	if (status != 0)
		goto cleanup;

cleanup:
	/* Conversion errors, missing members and complete publication release the same native ownership. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}
	if (status != 0)
		return status;

	/* Succeeded: this lookup returned the current single, duplicate or empty result. */
	return 0;
}

/* Reports the live length of a genuine duplicate NodeList, rejecting HTMLCollections. */
static int
node_list_length(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct collection_state *state;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A NodeList prototype lookalike cannot access native collection storage. */
	status = collection_this(realm, receiver, 1, &state);
	if (status != 0)
		return status;
	status = collection_read_length(state, result);
	if (status != 0)
		return status;

	/* Succeeded: even a saved list with zero or one remaining member stays live. */
	return 0;
}

/* Reuses indexed conversion while preserving NodeList's independent native brand. */
static int
node_list_item(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct collection_state *state;
	int status;

	/* Rejecting a borrowed receiver precedes the caller's conversion side effects. */
	status = collection_this(realm, receiver, 1, &state);
	if (status != 0)
		return status;
	status = collection_read_item(realm, state, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: this duplicate list returned its current member or null. */
	return 0;
}

/* Publishes a SameObject controls wrapper only for an actual HTML form element. */
static int
form_elements(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;
	struct vm_object *wrapper;
	int form;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Namespace and local case establish this interface independently of prototypes. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	if (node->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the requested native exception is installed. */
		return VM_THROWN;
	}

	/* A foreign or uppercase XML form cannot borrow this branded getter. */
	element = (struct dom_element *)node;
	form = vm_string_equal_ascii(element->local_name, "form");
	if (element->ns != DOM_NS_HTML || !form) {
		status = bind_throw_illegal(realm);
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the requested native exception is installed. */
		return VM_THROWN;
	}

	/* Allocate a complete native wrapper before publishing the form's traced cache. */
	if (element->controls_collection == NULL) {
		status = collection_create(realm, node, COLLECTION_CONTROLS, NULL, &wrapper);
		if (status != 0)
			return status;

		/* Publish only the successfully constructed complete wrapper into its traced cache. */
		element->controls_collection = wrapper;
		dom_node_barrier(node, wrapper);
	}

	/* Succeeded: subsequent observations of this form return the same live collection. */
	*result = vm_value_cell(element->controls_collection);
	return 0;
}

/* Gives a control's labels, the same list each time, or null when it takes none (an input of the hidden state). */
static int
collection_labels(
	struct vm_realm *realm,
	vm_value receiver,
	int tag,
	vm_value *result)
{
	struct dom_node *node;
	int actual;
	int status;

	/* The receiver is an actual HTML element of the getter's interface. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	actual = collection_table_html(node, tag);
	if (!actual) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The list of that element. */
	status = bind_element_labels(realm, node, result);
	return status;
}

/* Tells whether a control's tree can hold its labels: a document it is in, or a shadow tree. */
static int
collection_labels_scope(
	const struct dom_node *root)
{
	const struct dom_shadow_root *shadow;

	/* A document's tree. */
	if (root->type == DOM_DOCUMENT)
		return 1;

	/* Succeeded: a shadow tree holds its labels, and another detached tree none. */
	shadow = dom_shadow_of(root);
	return shadow != NULL;
}

/* Gives the property of an index of a list: the member there, enumerable (and writable for an options list's). */
static int
collection_indexed_property(
	struct collection_state *state,
	uint32_t index,
	struct vm_object *holder,
	struct vm_property *property)
{
	struct dom_node *node;
	vm_value holder_value;
	size_t mark;
	int status;

	/* A missing member leaves the index to the VM's ordinary storage. */
	node = collection_index(state, index);
	if (node == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(node->document->heap);
	holder_value = vm_value_cell(holder);
	vm_pin_argument(node->document->heap, &holder_value);

	status = bind_wrap(NULL, node, &property->temporary);
	if (status != 0) {
		status = -status;
		return vm_pin_return(node->document->heap, mark, status);
	}

	/* An options list's indices have a setter, so they are writable. */
	property->holder = vm_object_of(holder_value);
	property->value = &property->temporary;
	property->attributes = VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE;
	if (state->kind == COLLECTION_OPTIONS)
		property->attributes |= VM_PROPERTY_WRITABLE;

	/* Succeeded: the member at the index. */
	return vm_pin_return(node->document->heap, mark, 1);
}

/* Appends the index keys of a list's current members, in order. */
static int
collection_index_keys(
	struct vm_heap *heap,
	struct collection_state *state,
	struct wb_vector *keys)
{
	struct dom_node *node;
	uint32_t index;
	int matches;
	int status;

	/* Decimal keys preserve full uint32 index identity instead of signed-int32 aliases. */
	index = 0;
	node = collection_next(state, NULL);
	while (node != NULL) {
		matches = collection_matches(state, node);
		if (matches) {
			if (index == UINT32_MAX)
				return EOVERFLOW;
			status = collection_index_key(heap, index, keys);
			if (status != 0)
				return status;
			index++;
		}

		/* Continue through the current rooted links after this candidate. */
		node = collection_next(state, node);
	}

	/* Succeeded: one key for each member. */
	return 0;
}

/* Defines an index of a select's list, as its options collection's indexed setter does; *done is set when it ran. */
static int
collection_option_define(
	struct vm_realm *realm,
	struct dom_node *select,
	uint32_t index,
	const struct vm_descriptor *descriptor,
	int *done)
{
	vm_value value;
	int status;

	/* Only a data descriptor, from a caller that can take an exception, reaches the indexed setter. */
	if (realm == NULL)
		return 0;
	if ((descriptor->has & (VM_HAS_GET | VM_HAS_SET)) != 0U)
		return 0;
	if ((descriptor->has & (VM_HAS_VALUE | VM_HAS_WRITABLE)) == 0U)
		return 0;
	value = VM_VALUE_UNDEFINED;
	if ((descriptor->has & VM_HAS_VALUE) != 0U)
		value = descriptor->value;
	status = bind_select_option_set(realm, select, index, value);
	if (status != 0)
		return status;

	/* Succeeded: the setter ran. */
	*done = 1;
	return 0;
}

/*
 * Reports the number of a select's options through its options collection,
 * which remembers it until the tree changes.  0 or an errno.
 */
int
bind_select_length(
	struct vm_realm *realm,
	struct dom_element *select,
	vm_value *result)
{
	struct collection_state *state;
	int status;

	/* The collection's length. */
	status = select_options_state(realm, select, &state);
	if (status != 0)
		return status;
	status = collection_read_length(state, result);
	if (status != 0)
		return status;

	/* Succeeded: the length. */
	return 0;
}

/*
 * Gives a select's option of an index, or NULL past the end, through its
 * options collection, which starts from where the last read was.  0 or an
 * errno.
 */
int
bind_select_option(
	struct vm_realm *realm,
	struct dom_element *select,
	uint32_t index,
	struct dom_node **out)
{
	struct collection_state *state;
	int status;

	/* The collection's member. */
	status = select_options_state(realm, select, &state);
	if (status != 0)
		return status;
	*out = collection_index(state, index);

	/* Succeeded: the option, or none. */
	return 0;
}

/* Gives the state of a select's options collection, making the collection the first time.  0 or an errno. */
static int
select_options_state(
	struct vm_realm *realm,
	struct dom_element *select,
	struct collection_state **out)
{
	struct vm_object *wrapper;
	vm_value collection;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(select->node.document->heap);
	vm_pin_local(select->node.document->heap, &collection);

	/* The collection the select keeps, the same one its options getter gives. */
	status = collection_element_list(realm, &select->node, &select->options_collection, COLLECTION_OPTIONS, &collection);
	if (status != 0)
		return vm_pin_return(select->node.document->heap, mark, status);
	wrapper = vm_object_of(collection);

	/* Succeeded: its state. */
	*out = (struct collection_state *)vm_value_as_cell(wrapper->internal);
	return vm_pin_return(select->node.document->heap, mark, 0);
}

/* A select's own property of an index is the option there; its other properties are ordinary. */
static int
select_get_own(
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	struct dom_element *select;
	struct collection_state *state;
	vm_value object_value;
	uint32_t index;
	size_t mark;
	int is_index;
	int status;

	/* Only indices are virtual. */
	is_index = bind_legacy_index_key(key, &index);
	if (!is_index)
		return 0;

	/* Keeps the select wrapper across options collection creation. */
	object = vm_object_now(object);
	select = (struct dom_element *)vm_value_as_cell(object->internal);
	mark = vm_pin_enter(select->node.document->heap);
	object_value = vm_value_cell(object);
	vm_pin_argument(select->node.document->heap, &object_value);

	/* Resolves the options collection and builds the indexed property descriptor. */
	status = select_options_state(NULL, select, &state);
	if (status != 0) {
		status = -status;
		return vm_pin_return(select->node.document->heap, mark, status);
	}
	status = collection_indexed_property(state, index, vm_object_of(object_value), property);

	/* Succeeded or out of range: reports the indexed option lookup outcome. */
	return vm_pin_return(select->node.document->heap, mark, status);
}

/* A select's virtual keys are the indices of its options. */
static int
select_own_keys(
	struct vm_heap *heap,
	struct vm_object *object,
	struct wb_vector *keys)
{
	struct collection_state *state;
	int status;

	/* The ordinary keys are appended by the VM afterward. */
	status = select_options_state(NULL, (struct dom_element *)vm_value_as_cell(vm_object_now(object)->internal), &state);
	if (status != 0)
		return status;
	status = collection_index_keys(heap, state, keys);
	return status;
}

/* Setting an index of a select puts an option there or takes one away, as its options collection does. */
static int
select_define(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	const struct vm_descriptor *descriptor,
	int *handled,
	int *done)
{
	struct dom_node *select;
	struct dom_node *option;
	vm_value value;
	char message[160];
	uint32_t index;
	int is_index;
	int is_option;
	int status;

	/* Other keys are ordinary. */
	*handled = 0;
	*done = 0;
	is_index = bind_legacy_index_key(key, &index);
	if (!is_index)
		return 0;
	*handled = 1;

	/* A value that is no option, nor the removal that null and undefined ask for, is refused with the select's words. */
	if (realm != NULL && (descriptor->has & VM_HAS_VALUE) != 0U) {
		value = descriptor->value;
		if (value != VM_VALUE_NULL && value != VM_VALUE_UNDEFINED) {
			option = bind_node_of(value);
			is_option = collection_table_html(option, DOM_TAG_OPTION);
			if (!is_option) {
				snprintf(message, sizeof(message),
				    "Failed to set an indexed property [%u] on 'HTMLSelectElement': parameter 2 is not of type 'HTMLOptionElement'.", (unsigned)index);
				status = vm_throw_type_error(realm, message);
				return status;
			}
		}
	}
	select = (struct dom_node *)vm_value_as_cell(vm_object_now(object)->internal);
	status = collection_option_define(realm, select, index, descriptor, done);
	return status;
}

/* An index with an option stays (deleting it is refused); a missing one deletes, and other keys are ordinary. */
static int
select_delete(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	int *handled,
	int *deleted)
{
	struct collection_state *state;
	struct dom_node *node;
	uint32_t index;
	int is_index;
	int status;

	UNUSED_PARAMETER(heap);

	/* Other keys are ordinary. */
	*handled = 0;
	is_index = bind_legacy_index_key(key, &index);
	if (!is_index)
		return 0;
	*handled = 1;
	status = select_options_state(NULL, (struct dom_element *)vm_value_as_cell(vm_object_now(object)->internal), &state);
	if (status != 0)
		return status;
	node = collection_index(state, index);
	*deleted = node == NULL;

	/* Succeeded: the answer for the index. */
	return 0;
}

/* Gives the collection of a kind that an element keeps in one of its slots, making it the first time. */
static int
collection_element_list(
	struct vm_realm *realm,
	struct dom_node *node,
	struct vm_object **cache,
	enum collection_kind kind,
	vm_value *result)
{
	struct vm_object *wrapper;
	int status;

	/* The element owns its SameObject cache. */
	if (*cache == NULL) {
		status = collection_create(realm, node, kind, NULL, &wrapper);
		if (status != 0)
			return status;
		*cache = wrapper;
		dom_node_barrier(node, wrapper);
	}

	/* Succeeded: the saved wrapper is reported. */
	*result = vm_value_cell(*cache);
	return 0;
}

/* Uses the same membership as elements while preserving the form getter's brand. */
static int
form_length(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_object *wrapper;
	struct collection_state *state;
	vm_value collection;
	int status;

	/* The collection is what the form's own getter gives. */
	vm_pin_local(realm->heap, &collection);

	/* The actual form getter checks namespace, local name and complete cache identity. */
	status = vm_native_run(realm, form_elements, receiver, args, count, &collection);
	if (status != 0)
		return status;
	wrapper = vm_object_of(collection);
	state = (struct collection_state *)vm_value_as_cell(wrapper->internal);

	/* Count directly without reading a script-shadowed length or invoking user getters. */
	status = collection_read_length(state, result);
	if (status != 0)
		return status;

	/* Succeeded: form.length uses the same current controls as the native elements getter. */
	return 0;
}

/* Finds the first current checked actual radio and exposes its raw value or on default. */
static int
radio_value_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct collection_state *state;
	struct dom_node *node;
	struct dom_element *element;
	struct vm_string *value;
	int matches;
	int radio;
	int checked;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The indexed NodeList brand currently denotes genuine RadioNodeList state. */
	status = collection_this(realm, receiver, 2, &state);
	if (status != 0)
		return status;

	/* Current member order and actual DOM state determine the first checked radio. */
	node = collection_next(state, NULL);
	while (node != NULL) {
		matches = collection_matches(state, node);
		if (matches) {
			element = (struct dom_element *)node;
			radio = dom_input_is_radio(element);
			if (radio) {
				checked = dom_control_checked(element);
				if (checked) {
					value = dom_attribute_ascii(element, "value");
					if (value != NULL) {
						*result = vm_value_cell(value);
						return 0;
					}

					/* An absent value differs from a present empty value. */
					status = bind_string(realm, "on", result);
					if (status != 0)
						return status;
					return 0;
				}
			}
		}

		/* Continue through current associated controls rather than a saved member snapshot. */
		node = collection_next(state, node);
	}

	/* A list with no checked actual radio exposes the empty string. */
	status = bind_string(realm, "", result);
	if (status != 0)
		return status;

	/* Succeeded: no current checked radio contributes a list value. */
	return 0;
}

/* Checks the first current actual radio whose content value matches one converted string. */
static int
radio_value_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct collection_state *state;
	struct dom_node *node;
	struct dom_element *element;
	struct vm_string *text;
	vm_value argument;
	struct vm_string *value;
	int matches;
	int radio;
	int same;
	struct vm_cell *state_root;
	int status;

	/* Native identity precedes DOMString conversion, which may mutate the entire live list. */
	*result = VM_VALUE_UNDEFINED;
	status = collection_this(realm, receiver, 2, &state);
	if (status != 0)
		return status;

	/* The native callee retains genuine state through user conversion and result publication. */
	state_root = &state->cell;
	status = vm_heap_add_root(realm->heap, &state_root);
	if (status != 0)
		return status;

	/* Convert once while preserving the callee-owned live collection state. */
	argument = js_argument(args, count, 0);
	status = bind_to_string(realm, argument, &text);
	if (status != 0)
		goto cleanup;

	/* The first matching actual radio wins even if another member has the same value. */
	node = collection_next(state, NULL);
	while (node != NULL) {
		matches = collection_matches(state, node);
		if (matches) {
			element = (struct dom_element *)node;
			radio = dom_input_is_radio(element);
			if (radio) {
				value = dom_attribute_ascii(element, "value");
				if (value == NULL) {
					same = vm_string_equal_ascii(text, "on");
				} else {
					same = vm_string_equal(text, value);
				}

				/* Direct checkedness assignment preserves the input's independent dirty flag. */
				if (same) {
					status = dom_input_set_checked(element, 1, 0);
					if (status != 0)
						goto cleanup;
					goto cleanup;
				}
			}
		}

		/* A conversion-time rename, removal or owner change is observed during this search. */
		node = collection_next(state, node);
	}

cleanup:
	/* Conversion errors, missing members and complete publication release the same native ownership. */
	vm_heap_remove_root(realm->heap, &state_root);
	if (status != 0)
		return status;

	/* Succeeded: an unmatched string leaves every current checkedness state unchanged. */
	return 0;
}

/* Recognizes exact actual HTML table-family nodes independently of folded tag numbers. */
static int
collection_table_html(
	const struct dom_node *node,
	int tag)
{
	const struct dom_element *element;
	const char *name;
	int same;

	/* Text, absent nodes and foreign namespaces cannot supply native table members. */
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)node;
	if (element->ns != DOM_NS_HTML || element->tag != tag)
		return 0;
	name = dom_tag_name(tag);
	same = vm_string_equal_ascii(element->local_name, name);
	if (!same)
		return 0;

	/* Succeeded: this actual native candidate satisfies the requested membership. */
	return 1;
}

/* Classifies actual sections by the order in which their direct rows occur in table.rows. */
static int
collection_section_rank(
	const struct dom_node *node)
{
	int section;

	/* Every direct thead contributes before ordinary body and direct table rows. */
	section = collection_table_html(node, DOM_TAG_THEAD);
	if (section)
		return 1;
	section = collection_table_html(node, DOM_TAG_TBODY);
	if (section)
		return 2;
	section = collection_table_html(node, DOM_TAG_TFOOT);
	if (section)
		return 3;

	/* Succeeded: an unrelated, foreign or uppercase XML section contributes no table rows. */
	return 0;
}

/* Walks eligible direct rows in thead, mixed body/direct and tfoot groups without snapshots. */
static struct dom_node *
collection_table_next(
	struct collection_state *state,
	struct dom_node *node)
{
	struct dom_node *root;
	struct dom_node *child;
	struct dom_node *row;
	struct dom_node *parent;
	int rank;
	int section;
	int actual;

	/* The first observation begins at the table's current first child in the header group. */
	root = state->root;
	child = root->first_child;
	rank = 1;

	/* A preceding eligible row fixes the current group and the next direct table child. */
	if (node != NULL) {
		parent = node->parent;
		if (parent == root) {
			/* Direct table rows share the middle group's actual table-child order. */
			rank = 2;
			child = node->next;
		} else {
			/* A row no longer in one of this table's sections gives no place to go on from. */
			if (parent == NULL || parent->parent != root)
				return NULL;
			rank = collection_section_rank(parent);
			if (rank == 0)
				return NULL;

			/* Remaining direct rows in this section precede the next eligible section. */
			for (row = node->next;
			     row != NULL;
			     row = row->next) {
				actual = collection_table_html(row, DOM_TAG_TR);
				if (actual)
					return row;
			}

			/* The completed actual section determines the group without storing traversal state. */
			child = parent->next;
		}
	}

	/* Each group scans only direct table children; nested or wrapped rows never participate. */
	for (;
	     rank <= 3;
	     rank++) {
		/* In-group table child order interleaves direct tr and tbody rows only for the middle group. */
		while (child != NULL) {
			if (rank == 2) {
				actual = collection_table_html(child, DOM_TAG_TR);
				if (actual)
					return child;
			}

			/* A matching actual section contributes only its direct actual tr children. */
			section = collection_section_rank(child);
			if (section == rank) {
				for (row = child->first_child;
				     row != NULL;
				     row = row->next) {
					actual = collection_table_html(row, DOM_TAG_TR);
					if (actual)
						return row;
				}
			}

			/* Empty sections, non-elements and unrelated children consume no row index. */
			child = child->next;
		}

		/* The next group restarts from the current table child list in actual tree order. */
		child = root->first_child;
	}

	/* Succeeded: all header, body/direct and footer rows in this current table are exhausted. */
	return NULL;
}

/* Walks eligible direct rows back from the footer group to the header group, the reverse of collection_table_next. */
static struct dom_node *
collection_table_previous(
	struct collection_state *state,
	struct dom_node *node)
{
	struct dom_node *root;
	struct dom_node *child;
	struct dom_node *row;
	struct dom_node *parent;
	int rank;
	int section;
	int actual;

	/* The first observation begins at the table's current last child in the footer group. */
	root = state->root;
	child = root->last_child;
	rank = 3;

	/* A following eligible row fixes the current group and the previous direct table child. */
	if (node != NULL) {
		parent = node->parent;
		if (parent == root) {
			/* Direct table rows share the middle group's actual table-child order. */
			rank = 2;
			child = node->previous;
		} else {
			/* A row no longer in one of this table's sections gives no place to go back from. */
			if (parent == NULL || parent->parent != root)
				return NULL;
			rank = collection_section_rank(parent);
			if (rank == 0)
				return NULL;

			/* Earlier direct rows in this section follow the previous eligible section in reverse. */
			for (row = node->previous;
			     row != NULL;
			     row = row->previous) {
				actual = collection_table_html(row, DOM_TAG_TR);
				if (actual)
					return row;
			}

			/* The completed actual section determines the group, as in the forward walk. */
			child = parent->previous;
		}
	}

	/* Each group scans only direct table children from the last; nested or wrapped rows never participate. */
	for (;
	     rank >= 1;
	     rank--) {
		/* In-group table child order interleaves direct tr and tbody rows only for the middle group. */
		while (child != NULL) {
			if (rank == 2) {
				actual = collection_table_html(child, DOM_TAG_TR);
				if (actual)
					return child;
			}

			/* A matching actual section contributes only its direct actual tr children, last first. */
			section = collection_section_rank(child);
			if (section == rank) {
				for (row = child->last_child;
				     row != NULL;
				     row = row->previous) {
					actual = collection_table_html(row, DOM_TAG_TR);
					if (actual)
						return row;
				}
			}

			/* Empty sections, non-elements and unrelated children consume no row index. */
			child = child->previous;
		}

		/* The previous group restarts from the current table child list's last child. */
		child = root->last_child;
	}

	/* Succeeded: all footer, body/direct and header rows before the given one are exhausted. */
	return NULL;
}

/* Publishes a complete native wrapper into the correctly branded root's separate cache. */
static int
collection_table_get(
	struct vm_realm *realm,
	vm_value receiver,
	enum collection_kind kind,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;
	struct vm_object **cache;
	struct vm_object *wrapper;
	int actual;
	int status;

	/* A receiver's actual DOM identity is checked before any cache or collection is observed. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	if (node->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the required illegal-receiver exception is installed. */
		return VM_THROWN;
	}

	/* Only the checked Element can own a specific table-family cache. */
	element = (struct dom_element *)node;

	/* Each selected collection kind has one exact root brand and one independently traced cache. */
	switch (kind) {
	case COLLECTION_TABLE_BODIES:
		actual = collection_table_html(node, DOM_TAG_TABLE);
		cache = &element->bodies_collection;
		break;
	case COLLECTION_TABLE_ROWS:
		actual = collection_table_html(node, DOM_TAG_TABLE);
		cache = &element->rows_collection;
		break;
	case COLLECTION_SECTION_ROWS:
		actual = collection_section_rank(node);
		cache = &element->rows_collection;
		break;
	case COLLECTION_ROW_CELLS:
		actual = collection_table_html(node, DOM_TAG_TR);
		cache = &element->cells_collection;
		break;
	case COLLECTION_MAP_AREAS:
		/* A map is never a row, so it keeps its areas where a row keeps its cells. */
		actual = collection_table_html(node, DOM_TAG_MAP);
		cache = &element->cells_collection;
		break;
	default:
		return EINVAL;
	}

	/* Foreign elements and prototype forgeries cannot allocate a native table collection. */
	if (!actual) {
		status = bind_throw_illegal(realm);
		if (status != VM_THROWN)
			return status;

		/* Succeeded: the required illegal-receiver exception is installed. */
		return VM_THROWN;
	}

	/* Construct a wrapper only after the exact root brand and cache were selected. */
	if (*cache == NULL) {
		status = collection_create(realm, node, kind, NULL, &wrapper);
		if (status != 0)
			return status;

		/* Publish only the successfully constructed complete wrapper into its traced cache. */
		*cache = wrapper;
		dom_node_barrier(node, wrapper);
	}

	/* Succeeded: the cached wrapper observes current links in its root's relevant realm. */
	*result = vm_value_cell(*cache);
	return 0;
}

/* Returns this actual table's SameObject direct tbody collection. */
static int
table_bodies(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The shared cache path rejects another root brand before constructing the live collection. */
	status = collection_table_get(realm, receiver, COLLECTION_TABLE_BODIES, result);
	if (status != 0)
		return status;

	/* Succeeded: the correctly branded root supplies its complete SameObject live collection. */
	return 0;
}

/* Returns this actual table's SameObject logically ordered row collection. */
static int
table_rows(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The shared cache path rejects another root brand before constructing the live collection. */
	status = collection_table_get(realm, receiver, COLLECTION_TABLE_ROWS, result);
	if (status != 0)
		return status;

	/* Succeeded: the correctly branded root supplies its complete SameObject live collection. */
	return 0;
}

/* Returns this actual section's SameObject direct tr collection. */
static int
section_rows(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The shared cache path rejects another root brand before constructing the live collection. */
	status = collection_table_get(realm, receiver, COLLECTION_SECTION_ROWS, result);
	if (status != 0)
		return status;

	/* Succeeded: the correctly branded root supplies its complete SameObject live collection. */
	return 0;
}

/* Returns this actual row's SameObject direct td/th collection. */
static int
row_cells(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The shared cache path rejects another root brand before constructing the live collection. */
	status = collection_table_get(realm, receiver, COLLECTION_ROW_CELLS, result);
	if (status != 0)
		return status;

	/* Succeeded: the correctly branded root supplies its complete SameObject live collection. */
	return 0;
}

/* Returns this actual map's SameObject descendant area collection. */
static int
map_areas(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The shared cache path rejects another root brand before constructing the live collection. */
	status = collection_table_get(realm, receiver, COLLECTION_MAP_AREAS, result);
	if (status != 0)
		return status;

	/* Succeeded: the correctly branded root supplies its complete SameObject live collection. */
	return 0;
}

/* Tells whether a kind is a NodeList rather than an HTMLCollection. */
static int
collection_node_list(
	enum collection_kind kind)
{
	/* Duplicate lists, the empty list, child nodes, a control's labels and getElementsByName are NodeLists. */
	if (collection_radio(kind) ||
	    kind == COLLECTION_LABELS ||
	    kind == COLLECTION_EMPTY_NODE_LIST ||
	    kind == COLLECTION_STATIC ||
	    kind == COLLECTION_CHILD_NODES ||
	    kind == COLLECTION_ELEMENT_NAME)
		return 1;
	return 0;
}

/*
 * Tells whether the kind remembers a position and a length, and drops them
 * when what its members follow in the Document it was read in has changed,
 * or that Document is not the root's Document.
 */
static int
collection_cached(
	struct collection_state *state)
{
	struct dom_document *document;
	uint32_t generation;

	/*
	 * A state on the stack (one walk for an element that has no collection yet) is no heap cell: it remembers
	 * nothing, so no write barrier takes it for an owner, and the nodes it walks are kept by their tree.
	 */
	if (state->cell.type == NULL)
		return 0;

	/*
	 * The lists follow the shape of their tree and their members' tags (an option's owner is decided by its
	 * ancestors' tags alone).  A class, a name or a links list also follows those attributes, or href.  A form's
	 * lists also follow form owners (the form attributes and the ids of the tree), names, ids and an input's type,
	 * a fieldset's the custom elements that become controls, and a document's named members their names and ids.
	 */
	document = state->root->document;

	/* Choose the generation the kind's members follow, naming every kind so that a new one has to be placed. */
	switch (state->kind) {
	case COLLECTION_CLASS_NAME:
	case COLLECTION_ELEMENT_NAME:
	case COLLECTION_LINKS:
	case COLLECTION_CONTROLS:
	case COLLECTION_FIELDSET:
	case COLLECTION_RADIO:
	case COLLECTION_RADIO_IMAGES:
	case COLLECTION_DOCUMENT_NAMED:
	case COLLECTION_WINDOW_NAMED:
	case COLLECTION_ANCHORS:
		generation = document->listed_generation;
		break;
	case COLLECTION_CHILDREN:
	case COLLECTION_CHILD_NODES:
	case COLLECTION_TAG_NAME:
	case COLLECTION_ALL:
	case COLLECTION_OPTIONS:
	case COLLECTION_FORMS:
	case COLLECTION_IMAGES:
	case COLLECTION_SCRIPTS:
	case COLLECTION_MAP_AREAS:
	case COLLECTION_TABLE_BODIES:
	case COLLECTION_TABLE_ROWS:
	case COLLECTION_SECTION_ROWS:
	case COLLECTION_ROW_CELLS:
	case COLLECTION_NAMESPACE_NAME:
	case COLLECTION_EMBEDS:
	case COLLECTION_DATALIST:
		generation = document->shape_generation;
		break;
	case COLLECTION_EMPTY_NODE_LIST:
	case COLLECTION_STATIC:
	case COLLECTION_APPLETS:
	case COLLECTION_LABELS:
	case COLLECTION_SELECTED_OPTIONS:
		/* A label's for attribute and an option's selectedness move no generation, so these are counted each time. */
		return 0;
	}

	/* A change of what the members follow or an adoption leaves a different Document or generation. */
	if (state->cache_document != document ||
	    state->cache_generation != generation) {
		state->cache_valid = 0;
		state->cache_node = NULL;
		state->cache_document = document;
		vm_heap_barrier(document->heap, &state->cell, document);
		state->cache_generation = generation;
	}

	/* Succeeded: the remembered position belongs to the current tree. */
	return 1;
}

/* Tells whether a kind is a RadioNodeList: a form's controls or images of one name. */
static int
collection_radio(
	enum collection_kind kind)
{
	/* Both lists filter a form's members by a captured name. */
	if (kind == COLLECTION_RADIO || kind == COLLECTION_RADIO_IMAGES)
		return 1;
	return 0;
}

/*
 * Counts, up to two, a form's controls that have a name as their id or
 * name, and its images that have it, and reports the first of each.
 * Returns 0 or ENOMEM.
 */
static int
form_count(
	struct dom_element *form,
	struct vm_string *name,
	int counts[2],
	struct dom_node *first[2])
{
	struct dom_element *const *members;
	size_t count;
	size_t index;
	int matches;
	int which;
	int status;

	/* The form's controls and images. */
	counts[0] = 0;
	counts[1] = 0;
	first[0] = NULL;
	first[1] = NULL;
	status = dom_form_members(form, &members, &count);
	if (status != 0)
		return status;

	/* Two controls are enough: no image counts beside them. */
	for (index = 0; index < count && counts[0] < 2; index++) {
		which = dom_form_image_member(members[index]);
		if (counts[which] == 2)
			continue;

		/* Its id or its name is the name. */
		matches = collection_name_matches(&members[index]->node, name);
		if (!matches)
			continue;

		/* The first of its sort is kept. */
		if (counts[which] == 0)
			first[which] = &members[index]->node;
		counts[which]++;
	}

	/* Succeeded: the counts and the first of each. */
	return 0;
}

/*
 * Finds what a form's named getter gives for a name: 1 with the result, 0
 * for none, or a negative errno.  One element found is remembered in the
 * form's past names map.
 */
static int
form_named(
	struct dom_element *form,
	struct vm_string *name,
	vm_value *result)
{
	struct dom_node *firsts[2];
	struct dom_node *first;
	struct dom_element *past;
	struct vm_object *wrapper;
	enum collection_kind kind;
	int counts[2];
	int count;
	int status;

	/* The empty string is never a name. */
	if (name->length == 0)
		return 0;

	/* How many controls and images have the name. */
	status = form_count(form, name, counts, firsts);
	if (status != 0)
		return -status;

	/* Controls first, then images. */
	kind = COLLECTION_RADIO;
	count = counts[0];
	first = firsts[0];
	if (count == 0) {
		kind = COLLECTION_RADIO_IMAGES;
		count = counts[1];
		first = firsts[1];
	}

	/* More than one: a cached live list of them. */
	if (count > 1) {
		status = collection_radio_cached(&form->node, kind, name, &wrapper);
		if (status != 0)
			return -status;
		*result = vm_value_cell(wrapper);
		return 1;
	}

	/* Exactly one: it, remembered under the name. */
	if (count == 1) {
		status = bind_wrap(NULL, first, result);
		if (status != 0)
			return -status;
		status = dom_form_past_name_set(form, name, (struct dom_element *)first);
		if (status != 0)
			return -status;
		return 1;
	}

	/* None: what the name found before, while the form still owns it. */
	past = dom_form_past_name_get(form, name);
	if (past == NULL)
		return 0;
	status = bind_wrap(NULL, &past->node, result);
	if (status != 0)
		return -status;

	/* Succeeded: the past element. */
	return 1;
}

/* Tells whether a name is one of a form's supported property names: 1, 0, or a negative errno. */
static int
form_supported(
	struct dom_element *form,
	struct vm_string *name)
{
	struct dom_node *firsts[2];
	struct dom_element *past;
	int counts[2];
	int status;

	/* The empty string is never a name. */
	if (name->length == 0)
		return 0;

	/* How many controls and images have the name. */
	status = form_count(form, name, counts, firsts);
	if (status != 0)
		return -status;

	/* One of them has it, or one the name found before. */
	if (counts[0] != 0 || counts[1] != 0)
		return 1;
	past = dom_form_past_name_get(form, name);
	if (past != NULL)
		return 1;

	/* No element and no past entry has the name. */
	return 0;
}

/* Reports a form's indexed control or named member, which hides its prototype's member but not its own property. */
static int
form_get_own(
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	struct collection_state state;
	struct collection_state *controls;
	struct dom_element *form;
	struct dom_node *node;
	struct vm_property own;
	struct vm_heap *heap;
	vm_value object_value;
	uint32_t index;
	size_t mark;
	int found;
	int status;

	/* An index is a member of form.elements, or nothing; it never is a name. */
	object = vm_object_now(object);
	form = (struct dom_element *)vm_value_as_cell(object->internal);
	heap = form->node.document->heap;
	found = bind_legacy_index_key(key, &index);
	if (found) {
		/* The list form.elements gave, once there is one, remembers where the last read of it was. */
		memset(&state, 0, sizeof(state));
		state.root = &form->node;
		state.kind = COLLECTION_CONTROLS;
		controls = &state;
		if (form->controls_collection != NULL)
			controls = (struct collection_state *)vm_value_as_cell(vm_object_now(form->controls_collection)->internal);
		node = collection_index(controls, index);
		if (node == NULL)
			return 0;

		/* Keeps the form wrapper across control wrapping. */
		mark = vm_pin_enter(heap);
		object_value = vm_value_cell(object);
		vm_pin_argument(heap, &object_value);
		status = bind_wrap(NULL, node, &property->temporary);
		if (status != 0) {
			status = -status;
			return vm_pin_return(heap, mark, status);
		}
		property->holder = vm_object_of(object_value);
		property->value = &property->temporary;
		property->attributes = VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE;
		return vm_pin_return(heap, mark, 1);
	}

	/* Symbols and the form's own properties are ordinary. */
	if (!vm_value_is_string(key))
		return 0;
	found = vm_object_get_own_ordinary(object, key, &own);
	if (found != 0)
		return 0;

	/* Keeps the form wrapper across named member resolution. */
	mark = vm_pin_enter(heap);
	object_value = vm_value_cell(object);
	vm_pin_argument(heap, &object_value);
	found = form_named(form, (struct vm_string *)vm_value_as_cell(key), &property->temporary);
	if (found <= 0)
		return vm_pin_return(heap, mark, found);

	/* Succeeded: a named member, which assignment does not see. */
	property->holder = vm_object_of(object_value);
	property->value = &property->temporary;
	property->attributes = VM_PROPERTY_CONFIGURABLE | VM_PROPERTY_NAMED;
	return vm_pin_return(heap, mark, 1);
}

/* Appends a form's name that no own property hides. */
static int
form_name_key(
	struct vm_heap *heap,
	struct vm_object *object,
	struct vm_string *name,
	struct wb_vector *keys)
{
	struct vm_property own;
	vm_value key;
	int found;
	int status;

	/* The empty string is never a name. */
	if (name == NULL || name->length == 0)
		return 0;
	status = vm_key_from_string(heap, name, &key);
	if (status != 0)
		return status;
	found = vm_object_get_own_ordinary(object, key, &own);
	if (found != 0)
		return 0;

	/* Succeeded: the VM keeps the first of equal keys. */
	status = wb_vector_push(keys, &key);
	return status;
}

/* Lists a form's indices, then its names in tree order (an element's id, name, then past names, youngest first). */
static int
form_own_keys(
	struct vm_heap *heap,
	struct vm_object *object,
	struct wb_vector *keys)
{
	struct collection_state state;
	struct dom_element *form;
	struct dom_element *element;
	struct dom_node *node;
	vm_value key;
	uint32_t index;
	size_t past;
	int member;
	int status;

	/* The indices of form.elements. */
	form = (struct dom_element *)vm_value_as_cell(vm_object_now(object)->internal);
	memset(&state, 0, sizeof(state));
	state.root = &form->node;
	state.kind = COLLECTION_CONTROLS;
	index = 0;
	node = collection_next(&state, NULL);
	while (node != NULL) {
		if (collection_matches(&state, node)) {
			if (index > INT32_MAX)
				return EOVERFLOW;
			key = vm_value_int32((int32_t)index);
			status = wb_vector_push(keys, &key);
			if (status != 0)
				return status;
			index++;
		}
		node = collection_next(&state, node);
	}

	/* The names of the controls and images the form owns, and the past names of each. */
	dom_form_past_names_prune(form);
	node = collection_next(&state, NULL);
	while (node != NULL) {
		if (node->type == DOM_ELEMENT) {
			element = (struct dom_element *)node;
			member = dom_form_control_member(element);
			if (!member)
				member = element->ns == DOM_NS_HTML && element->tag == DOM_TAG_IMG && vm_string_equal_ascii(element->local_name, "img");
			if (member && dom_form_owner(element) == form) {
				status = form_name_key(heap, object, dom_attribute_ascii(element, "id"), keys);
				if (status != 0)
					return status;
				status = form_name_key(heap, object, dom_attribute_ascii(element, "name"), keys);
				if (status != 0)
					return status;
				for (past = form->past_names == NULL ? 0 : form->past_names->count; past > 0; past--) {
					if (form->past_names->entries[past - 1U].element != element)
						continue;
					status = form_name_key(heap, object, form->past_names->entries[past - 1U].name, keys);
					if (status != 0)
						return status;
				}
			}
		}
		node = collection_next(&state, node);
	}

	/* Succeeded: the VM appends the stored keys. */
	return 0;
}

/* Refuses every index and every supported name, the form having no setter. */
static int
form_define(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	const struct vm_descriptor *descriptor,
	int *handled,
	int *done)
{
	struct dom_element *form;
	uint32_t index;
	int is_index;
	int supported;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(descriptor);

	/* An index is refused whether or not a control has it. */
	*handled = 0;
	*done = 0;
	is_index = bind_legacy_index_key(key, &index);
	if (is_index) {
		*handled = 1;
		return 0;
	}

	/* A supported name is refused even over an own property, the form overriding its members. */
	if (!vm_value_is_string(key))
		return 0;
	form = (struct dom_element *)vm_value_as_cell(vm_object_now(object)->internal);
	supported = form_supported(form, (struct vm_string *)vm_value_as_cell(key));
	if (supported < 0)
		return -supported;

	/* The form refuses it. */
	if (supported != 0)
		*handled = 1;

	/* Succeeded: other keys are ordinary. */
	return 0;
}

/* Keeps a present index or a visible name, the form having no deleter. */
static int
form_delete(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	int *handled,
	int *deleted)
{
	struct collection_state state;
	struct dom_element *form;
	struct vm_property own;
	uint32_t index;
	int is_index;
	int found;
	int supported;

	UNUSED_PARAMETER(heap);

	/* A present index stays; an absent one is deleted already. */
	*handled = 1;
	*deleted = 1;
	form = (struct dom_element *)vm_value_as_cell(vm_object_now(object)->internal);
	is_index = bind_legacy_index_key(key, &index);
	if (is_index) {
		memset(&state, 0, sizeof(state));
		state.root = &form->node;
		state.kind = COLLECTION_CONTROLS;
		if (collection_index(&state, index) != NULL)
			*deleted = 0;
		return 0;
	}

	/* A name no own property hides stays. */
	if (vm_value_is_string(key)) {
		found = vm_object_get_own_ordinary(object, key, &own);
		supported = 0;
		if (found == 0)
			supported = form_supported(form, (struct vm_string *)vm_value_as_cell(key));

		/* Without memory for the form's list, nothing is deleted. */
		if (supported < 0)
			return -supported;

		/* The form's own name stays. */
		if (supported != 0) {
			*deleted = 0;
			return 0;
		}
	}

	/* Succeeded: the own storage decides. */
	*handled = 0;
	return 0;
}

/*
 * Gives the name a key of a document's object stands for: a string key
 * itself, an index key its decimal digits (a string made now; a document has
 * no indices, so they are names).  Reports 1, 0 for a key that is no name (a
 * symbol, the empty string), or a negative errno.
 */
static int
document_named_name(
	struct dom_document *document,
	vm_value key,
	struct vm_string **name)
{
	char digits[10];
	uint32_t index;
	size_t start;
	int indexed;

	/* A string is the name, unless it is empty. */
	if (vm_value_is_string(key)) {
		*name = (struct vm_string *)vm_value_as_cell(key);
		return (*name)->length != 0U;
	}

	/* An index, in decimal. */
	indexed = vm_value_is_array_index(key, &index);
	if (!indexed)
		return 0;
	start = sizeof(digits);
	do {
		start--;
		digits[start] = (char)('0' + index % 10U);
		index /= 10U;
	} while (index != 0U && start != 0U);
	*name = vm_string_fixed_latin1(document->heap, (const unsigned char *)digits + start, sizeof(digits) - start);
	if (*name == NULL)
		return -ENOMEM;
	return 1;
}

/*
 * Reports the window a document is shown in, when its frames have browsing
 * contexts: the document is the one its view shows now, and that window is
 * not detached.  NULL for a document a factory made, a template's contents, or
 * a document its window no longer shows.
 */
static struct bind_window *
document_browsing_window(
	struct dom_document *document)
{
	struct bind_window *window;

	/* Its own view, showing it. */
	if (document->view == NULL)
		return NULL;
	window = document->view;
	if (window->document != document || window->detached || window->realm == NULL)
		return NULL;
	return window;
}

/*
 * Gives the document whose names an object shows: one a window was made
 * for, even if that window is detached or shows another document now.  NULL
 * for a document that never had a window (a factory's, a parser's, a
 * template's), which shows no names, as other engines do.
 */
static struct dom_document *
document_named_owner(
	struct vm_object *object)
{
	struct dom_document *document;

	/* The object in use: the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* The object's document, with a window. */
	if (!vm_value_is_cell(object->internal))
		return NULL;
	document = (struct dom_document *)vm_value_as_cell(object->internal);
	if (document->view == NULL)
		return NULL;
	return document;
}

/* Gives what a document's name stands for: the element, its frame's window for an iframe shown in a browsing context, or a live list of several. */
static int
document_named_get_own(
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	struct dom_document *document;
	struct dom_element *element;
	struct bind_window *window;
	struct vm_function *getter;
	struct vm_accessor *accessor;
	struct vm_object *wrapper;
	struct vm_property own;
	struct vm_string *name;
	unsigned count;
	int found;
	vm_value object_value;
	size_t mark;
	int status;

	/* Only a name (a string that is not empty, or an index) of a document with a window that no own property hides. */
	document = document_named_owner(object);
	if (document == NULL)
		return 0;
	found = vm_object_get_own_ordinary(object, key, &own);
	if (found != 0)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(document->heap);
	vm_pin_argument(document->heap, &key);
	object_value = vm_value_cell(object);
	vm_pin_argument(document->heap, &object_value);

	found = document_named_name(document, key, &name);
	if (found <= 0)
		return vm_pin_return(document->heap, mark, found);

	/* The elements that have it: none (or no list to tell) means no property. */
	status = dom_document_named(document, name, &element, &count);
	if (status != 0 || count == 0U)
		return vm_pin_return(document->heap, mark, 0);

	/* Several: a live list of them, the one the document's window keeps for the name. */
	if (count > 1U) {
		window = document->view;
		status = collection_named_cached(&window->document_lists, document, COLLECTION_DOCUMENT_NAMED, key, name, &wrapper);
		if (status != 0) {
			found = -status;
			return vm_pin_return(document->heap, mark, found);
		}
		property->temporary = vm_value_cell(wrapper);
		property->holder = vm_object_of(object_value);
		property->value = &property->temporary;
		property->attributes = VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE | VM_PROPERTY_NAMED;
		return vm_pin_return(document->heap, mark, 1);
	}

	/* One iframe of a document shown in a window: its window, which may take a context made now, so an accessor gives it. */
	window = document_browsing_window(document);
	if (element->tag == DOM_TAG_IFRAME && window != NULL) {
		status = js_builtin_function(window->realm, "", 0, document_frame_get, NULL, &getter);
		if (status != 0) {
			found = -status;
			return vm_pin_return(document->heap, mark, found);
		}
		getter->data = key;
		accessor = vm_accessor_create(window->realm->heap, vm_value_cell(getter), VM_VALUE_UNDEFINED);
		if (accessor == NULL)
			return vm_pin_return(document->heap, mark, -ENOMEM);
		property->temporary = vm_value_cell(accessor);
		property->holder = vm_object_of(object_value);
		property->value = &property->temporary;
		property->attributes = VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE | VM_PROPERTY_NAMED | VM_PROPERTY_ACCESSOR;
		return vm_pin_return(document->heap, mark, 1);
	}

	/* One other element, or an iframe that has no browsing context: the element. */
	status = bind_wrap(NULL, &element->node, &property->temporary);
	if (status != 0) {
		found = -status;
		return vm_pin_return(document->heap, mark, found);
	}
	property->holder = vm_object_of(object_value);
	property->value = &property->temporary;
	property->attributes = VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE | VM_PROPERTY_NAMED;
	return vm_pin_return(document->heap, mark, 1);
}

/* The getter of a document's name that stands for one iframe: its window as the caller sees it, the element when it has none. */
static int
document_frame_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_element *element;
	struct bind_window *window;
	struct vm_object *object;
	struct vm_string *name;
	unsigned found;
	int named;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document the property was read from. */
	*result = VM_VALUE_UNDEFINED;
	if (!vm_value_is_object(receiver))
		return 0;
	object = vm_object_of(receiver);
	if (object->native_operations != &bind_document_named_native || !vm_value_is_cell(object->internal))
		return 0;
	document = (struct dom_document *)vm_value_as_cell(object->internal);

	/* The name finds its iframe again: the tree may have changed since. */
	named = document_named_name(document, js_builtin_callee(realm)->data, &name);
	if (named <= 0)
		return -named;
	status = dom_document_named(document, name, &element, &found);
	if (status != 0 || found != 1U)
		return 0;
	window = document_browsing_window(document);
	if (element->tag != DOM_TAG_IFRAME || window == NULL) {
		status = bind_wrap(NULL, &element->node, result);
		return status;
	}

	/* Its window; the element itself when it shows none. */
	status = bind_window_frame_view(realm, bind_window_of(realm), window, element, result);
	if (status != 0)
		return status;
	if (*result == VM_VALUE_NULL || *result == VM_VALUE_UNDEFINED)
		status = bind_wrap(NULL, &element->node, result);
	return status;
}

/*
 * Puts the keys a document's object listed from beginning in the order
 * other engines give: its names that are indices, then its own string keys
 * in the order they were added, then its other names.  The own keys the VM
 * appends later are then the same ones again, which it drops.  Reports 0,
 * or ENOMEM.
 */
static int
document_named_order(
	struct vm_object *object,
	struct wb_vector *keys,
	size_t beginning)
{
	vm_value *ordered;
	vm_value *shaped;
	uint32_t *slots;
	uint32_t *attributes;
	uint32_t shape_count;
	uint32_t position;
	uint32_t index;
	size_t named_end;
	size_t total;
	size_t read;
	size_t write;
	vm_value key;
	int status;

	/* The object in use: the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* The shape's keys in the order they were added. */
	named_end = keys->count;
	shape_count = vm_shape_count(object->shape);
	shaped = calloc((size_t)shape_count + 1U, sizeof(*shaped));
	slots = calloc((size_t)shape_count + 1U, sizeof(*slots));
	attributes = calloc((size_t)shape_count + 1U, sizeof(*attributes));
	status = ENOMEM;
	if (shaped == NULL || slots == NULL || attributes == NULL)
		goto out;
	vm_shape_keys(object->shape, shaped, slots, attributes);

	/* Its own string keys go after the names. */
	status = 0;
	for (index = 0; status == 0 && index < shape_count; index++) {
		key = shaped[index];
		if (!vm_value_is_string(key) || vm_key_array_index(key, &position))
			continue;
		status = wb_vector_push(keys, &key);
	}
	if (status != 0)
		goto out;

	/* The names that are indices, the own keys, then the other names; nothing here makes a cell, so the keys stay as they are. */
	total = keys->count - beginning;
	ordered = malloc((total + 1U) * sizeof(*ordered));
	status = ENOMEM;
	if (ordered == NULL)
		goto out;
	write = 0;
	for (read = beginning; read < named_end; read++) {
		key = ((vm_value *)keys->items)[read];
		if (bind_legacy_index_key(key, &position))
			ordered[write++] = key;
	}
	for (read = named_end; read < keys->count; read++)
		ordered[write++] = ((vm_value *)keys->items)[read];
	for (read = beginning; read < named_end; read++) {
		key = ((vm_value *)keys->items)[read];
		if (!bind_legacy_index_key(key, &position))
			ordered[write++] = key;
	}
	memcpy((vm_value *)keys->items + beginning, ordered, total * sizeof(*ordered));
	free(ordered);
	status = 0;

out:
	/* The shape's lists are no longer needed. */
	free(shaped);
	free(slots);
	free(attributes);
	return status;
}

/* Lists a document's names in tree order (an element's id, then its name) that no own property hides, the indices first, then its own string keys. */
static int
document_named_own_keys(
	struct vm_heap *heap,
	struct vm_object *object,
	struct wb_vector *keys)
{
	struct collection_state state;
	struct dom_document *document;
	struct dom_node *node;
	size_t beginning;
	int status;

	/* The walk of the document's tree that its named list is made by, for a document with a window. */
	document = document_named_owner(object);
	if (document == NULL || document->content != DOM_CONTENT_HTML)
		return 0;
	beginning = keys->count;
	memset(&state, 0, sizeof(state));
	state.root = &document->node;
	state.kind = COLLECTION_DOCUMENT_NAMED;
	node = collection_next(&state, NULL);
	while (node != NULL) {
		if (node->type == DOM_ELEMENT) {
			status = form_name_key(heap, object, dom_named_key((struct dom_element *)node, 1), keys);
			if (status != 0)
				return status;
			status = form_name_key(heap, object, dom_named_key((struct dom_element *)node, 0), keys);
			if (status != 0)
				return status;
		}
		node = collection_next(&state, node);
	}

	/* Succeeded: in order, before the stored keys the VM appends. */
	if (keys->count == beginning)
		return 0;
	return document_named_order(object, keys, beginning);
}

/* Tells whether a document answers to a key that no own property hides: 1, 0, or a negative errno. */
static int
document_named_has(
	struct vm_object *object,
	vm_value key)
{
	struct dom_document *document;
	struct dom_element *element;
	struct vm_property own;
	struct vm_string *name;
	unsigned count;
	int found;
	int status;

	/* Only a name of a document with a window that no own property hides. */
	document = document_named_owner(object);
	if (document == NULL)
		return 0;
	found = vm_object_get_own_ordinary(object, key, &own);
	if (found != 0)
		return 0;
	found = document_named_name(document, key, &name);
	if (found <= 0)
		return found;

	/* An element has it. */
	status = dom_document_named(document, name, &element, &count);
	return status == 0 && count != 0U;
}

/* Refuses a name the document answers to, which no own property hides: the document has no setter. */
static int
document_named_define(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	const struct vm_descriptor *descriptor,
	int *handled,
	int *done)
{
	int found;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(descriptor);

	/* Other keys are ordinary. */
	*handled = 0;
	*done = 0;
	found = document_named_has(object, key);
	if (found < 0)
		return -found;
	if (found)
		*handled = 1;
	return 0;
}

/* Keeps a name the document answers to, which no own property hides: the document has no deleter. */
static int
document_named_delete(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	int *handled,
	int *deleted)
{
	int found;

	UNUSED_PARAMETER(heap);

	/* The own storage decides, unless the name is one that stays. */
	*handled = 0;
	*deleted = 1;
	found = document_named_has(object, key);
	if (found < 0)
		return -found;
	if (found) {
		*handled = 1;
		*deleted = 0;
	}
	return 0;
}
