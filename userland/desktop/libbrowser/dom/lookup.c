/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a document remembers about the shape of its tree.
 *
 * A list is made by a walk of the tree and kept until what it holds may
 * change: the HTML iframe and object elements in tree order, until the
 * document's embed_generation grows (change.c grows it only when a subtree
 * going in or out holds such an element, or when the whole document
 * changes).  What asks for it (the timers of the frames, the load of a
 * frame's source) asks on every task, and the tree changes far less often
 * than that.  The walk is the one a caller made itself before: the document's
 * descendants in shadow-including tree order (a host's shadow tree comes
 * before its children).
 *
 * A table of the elements of the document's own tree by their id (shadow
 * trees not entered) is made by a walk when it is first asked, and then kept
 * up with each change: a subtree that comes in adds the ids it holds, one
 * that goes out takes them away, and an id that changes does both
 * (dom_lookup_ids_subtree, dom_lookup_ids_changed; change.c calls them).  An
 * entry is of the hash of an id: how many elements have an id of that hash,
 * and the first of them in tree order that has the id last asked, while it
 * is known.  A lookup that does not know it walks the tree and keeps what it
 * finds.  So an id one element has, and one no element has, are found without
 * a walk whatever the page changes in between.  Only the thread that has the
 * document writes the table.  While the lanes of a pass on several threads
 * search the tree, that thread's own among them, the table is held
 * (dom_lookup_ids_hold): a search then only reads it, and where it does not
 * tell, the caller walks.
 *
 * A third list holds the HTML img, form, embed, iframe and object elements
 * a document answers to by a name (dom_named_key), in tree order, with a
 * table of the hashes of those names, until its named_generation grows
 * (change.c grows it when a subtree holding one goes in or out, or the name
 * or id of one changes); named_seen records that such an element ever went
 * into the tree, so that a page that has none does not pay for the document
 * answering to names.
 *
 * The lists and the table hold elements only, never strings, and keep none of
 * them alive: an element that is in the tree stays alive with it, a list made
 * before a change is never read, and the table forgets an element as it
 * leaves the tree.
 */

#include "dom/dom.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* How many entries a table of ids starts with (a power of two). */
#define LOOKUP_IDS_MINIMUM	16U

/* How many slots a table of names starts with (a power of two). */
#define LOOKUP_NAMED_MINIMUM	16U

/* The FNV-1a offset basis and prime for 32 bits. */
#define LOOKUP_HASH_BASIS	2166136261U
#define LOOKUP_HASH_PRIME	16777619U

static struct dom_node *lookup_following(const struct dom_node *node, const struct dom_node *root);
static int lookup_is_embedder(const struct dom_node *node);
static int lookup_embedders_make(struct dom_document *document);
static int lookup_named_make(struct dom_document *document);
static void lookup_named_insert(struct dom_named_slot *slots, size_t capacity, uint32_t hash, uint32_t entry);
static int lookup_named_grow(struct dom_document *document);
static int lookup_named_add(struct dom_document *document, struct vm_string *key, uint32_t entry);
static int lookup_ids_make(struct dom_document *document);
static int lookup_ids_add(struct dom_document *document, struct dom_element *element, const struct vm_string *id, int ordered);
static void lookup_ids_take(struct dom_document *document, const struct dom_element *element, const struct vm_string *id);
static struct dom_id_slot *lookup_ids_slot(const struct dom_document *document, uint32_t hash);
static struct dom_element *lookup_ids_walk(const struct dom_node *node, const struct dom_node *root, const struct vm_string *value, size_t start, size_t end);
static int lookup_id_is(const struct dom_element *element, const struct vm_string *value, size_t start, size_t end);
static int lookup_ids_insert(struct dom_id_slot *slots, size_t capacity, uint32_t hash, struct dom_element *element, uint32_t count);
static int lookup_ids_grow(struct dom_document *document);
static uint32_t lookup_hash(const struct vm_string *string);
static uint32_t lookup_hash_part(const struct vm_string *string, size_t start, size_t end);
static int lookup_any_ids_make(struct dom_document *document);

/*
 * Reports the node after a node in tree order within root's subtree, or
 * NULL at its end.
 */
static struct dom_node *
lookup_following(
	const struct dom_node *node,
	const struct dom_node *root)
{
	const struct dom_node *walk;

	/* A node's first child comes next. */
	if (node->first_child != NULL)
		return node->first_child;

	/* Otherwise the next sibling of the node or of its nearest ancestor below root that has one. */
	for (walk = node; walk != NULL && walk != root; walk = walk->parent) {
		if (walk->next != NULL)
			return walk->next;
	}

	/* The subtree is done. */
	return NULL;
}

/* Tells whether a node is an HTML iframe or object element. */
static int
lookup_is_embedder(
	const struct dom_node *node)
{
	const struct dom_element *element;

	/* Only an element of HTML can embed. */
	if (node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)node;
	if (element->ns != DOM_NS_HTML)
		return 0;

	/* An iframe, an object or an embed. */
	return element->tag == DOM_TAG_IFRAME || element->tag == DOM_TAG_OBJECT || element->tag == DOM_TAG_EMBED;
}

/*
 * Tells what the subtree of a node that went into the tree or out of it
 * holds of what the lists remember: DOM_LOOKUP_EMBEDDER for an HTML iframe
 * or object, DOM_LOOKUP_ID for an element with an id, DOM_LOOKUP_NAMED for an
 * element a document answers to by a name.  A subtree of none (0) leaves the
 * lists as they are.
 */
unsigned
dom_lookup_affected_by(
	const struct dom_node *root)
{
	const struct dom_node *walk;
	const struct vm_string *id;
	unsigned found;

	/* The subtree, the root first, until both are found. */
	found = 0U;
	walk = root;
	while (walk != NULL && found != (DOM_LOOKUP_EMBEDDER | DOM_LOOKUP_ID | DOM_LOOKUP_NAMED)) {
		if (lookup_is_embedder(walk))
			found |= DOM_LOOKUP_EMBEDDER;
		if (walk->type == DOM_ELEMENT && (found & DOM_LOOKUP_ID) == 0U) {
			id = dom_attribute_ascii((const struct dom_element *)walk, "id");
			if (id != NULL && id->length != 0U)
				found |= DOM_LOOKUP_ID;
		}
		if (walk->type == DOM_ELEMENT && (found & DOM_LOOKUP_NAMED) == 0U) {
			if (dom_named_key((const struct dom_element *)walk, 0) != NULL || dom_named_key((const struct dom_element *)walk, 1) != NULL)
				found |= DOM_LOOKUP_NAMED;
		}

		/* The next node below the root, through its shadow trees. */
		walk = dom_shadow_following(walk, root);
	}
	return found;
}

/*
 * Makes the document's list of embedding elements again.  Reports 0, or
 * ENOMEM (the list is then not valid).
 */
static int
lookup_embedders_make(
	struct dom_document *document)
{
	struct dom_element **grown;
	struct dom_node *walk;
	size_t capacity;

	/* A walk of the document's descendants in shadow-including tree order. */
	document->embedders_valid = 0;
	document->embedder_count = 0;
	for (walk = document->node.first_child; walk != NULL; walk = dom_shadow_following(walk, &document->node)) {
		if (!lookup_is_embedder(walk))
			continue;

		/* Room for one more. */
		if (document->embedder_count == document->embedder_capacity) {
			capacity = document->embedder_capacity == 0 ? 8U : document->embedder_capacity * 2U;
			grown = realloc(document->embedders, capacity * sizeof(*grown));
			if (grown == NULL)
				return ENOMEM;
			document->embedders = grown;
			document->embedder_capacity = capacity;
		}
		document->embedders[document->embedder_count] = (struct dom_element *)walk;
		document->embedder_count++;
	}

	/* Succeeded: the list is as of the tree now. */
	document->embedders_generation = document->embed_generation;
	document->embedders_valid = 1;
	return 0;
}

/*
 * Reports the name an element has for a document to answer to, or NULL.
 * which is 0 for the value of the name attribute of an HTML img, form, embed,
 * iframe or object (when it is not empty), and 1 for the id of an HTML object
 * (when it is not empty) or of an img that has a name that is not empty too.
 */
struct vm_string *
dom_named_key(
	const struct dom_element *element,
	int which)
{
	struct vm_string *key;
	const char *local;

	/* Only an element of HTML is answered to. */
	if (element->ns != DOM_NS_HTML)
		return NULL;
	switch (element->tag) {
	case DOM_TAG_IMG:
		local = "img";
		break;
	case DOM_TAG_FORM:
		local = "form";
		break;
	case DOM_TAG_EMBED:
		local = "embed";
		break;
	case DOM_TAG_IFRAME:
		local = "iframe";
		break;
	case DOM_TAG_OBJECT:
		local = "object";
		break;
	default:
		return NULL;
	}

	/* The tag is folded in XML: the local name is what tells an element of HTML. */
	if (!vm_string_equal_ascii(element->local_name, local))
		return NULL;

	/* The name. */
	if (which == 0) {
		key = dom_attribute_ascii(element, "name");
		if (key == NULL || key->length == 0U)
			return NULL;
		return key;
	}

	/* The id: an object's own, or an image's that has a name too. */
	if (element->tag != DOM_TAG_OBJECT && element->tag != DOM_TAG_IMG)
		return NULL;
	key = dom_attribute_ascii(element, "id");
	if (key == NULL || key->length == 0U)
		return NULL;
	if (element->tag == DOM_TAG_IMG && dom_named_key(element, 0) == NULL)
		return NULL;
	return key;
}

/* Puts a name's entry in a table of names (a power of two slots, never full), at the first free slot from its hash. */
static void
lookup_named_insert(
	struct dom_named_slot *slots,
	size_t capacity,
	uint32_t hash,
	uint32_t entry)
{
	size_t index;

	/* The first free slot. */
	index = hash & (capacity - 1U);
	while (slots[index].entry != DOM_NAMED_EMPTY)
		index = (index + 1U) & (capacity - 1U);
	slots[index].hash = hash;
	slots[index].entry = entry;
}

/* Makes the table of names twice as big, with what it holds.  Reports 0, or ENOMEM. */
static int
lookup_named_grow(
	struct dom_document *document)
{
	struct dom_named_slot *slots;
	size_t capacity;
	size_t index;

	/* An empty table of the new size. */
	capacity = document->named_slot_capacity == 0 ? LOOKUP_NAMED_MINIMUM : document->named_slot_capacity * 2U;
	slots = malloc(capacity * sizeof(*slots));
	if (slots == NULL)
		return ENOMEM;
	for (index = 0; index < capacity; index++)
		slots[index].entry = DOM_NAMED_EMPTY;

	/* Each entry moves by the hash it keeps. */
	for (index = 0; index < document->named_slot_capacity; index++) {
		if (document->named_slots[index].entry != DOM_NAMED_EMPTY)
			lookup_named_insert(slots, capacity, document->named_slots[index].hash, document->named_slots[index].entry);
	}
	free(document->named_slots);
	document->named_slots = slots;
	document->named_slot_capacity = capacity;
	return 0;
}

/* Adds a name of an element of the list to the table of names, which stays at most half full.  Reports 0, or ENOMEM. */
static int
lookup_named_add(
	struct dom_document *document,
	struct vm_string *key,
	uint32_t entry)
{
	int error;

	/* Room for it. */
	if (document->named_slot_capacity == 0 || (document->named_slot_used + 1U) * 2U > document->named_slot_capacity) {
		error = lookup_named_grow(document);
		if (error != 0)
			return error;
	}
	lookup_named_insert(document->named_slots, document->named_slot_capacity, vm_string_hash(key), entry);
	document->named_slot_used++;
	return 0;
}

/*
 * Makes the document's list of the elements it answers to by a name again,
 * with the table of their names.  Reports 0, or ENOMEM (the list is then not
 * valid).
 */
static int
lookup_named_make(
	struct dom_document *document)
{
	struct dom_element **grown;
	struct dom_element *element;
	struct vm_string *name;
	struct vm_string *id;
	struct dom_node *walk;
	size_t capacity;
	size_t index;
	uint32_t entry;
	int error;

	/* Empties the list and the table. */
	document->named_valid = 0;
	document->named_count = 0;
	document->named_slot_used = 0;
	for (index = 0; index < document->named_slot_capacity; index++)
		document->named_slots[index].entry = DOM_NAMED_EMPTY;

	/* A walk of the document's descendants in tree order, shadow trees not entered. */
	for (walk = document->node.first_child; walk != NULL; walk = lookup_following(walk, &document->node)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)walk;
		name = dom_named_key(element, 0);
		id = dom_named_key(element, 1);
		if (name == NULL && id == NULL)
			continue;

		/* Room for one more, whose position the table's entries can hold. */
		if (document->named_count >= (size_t)(DOM_NAMED_EMPTY / 2U))
			return ENOMEM;
		if (document->named_count == document->named_capacity) {
			capacity = document->named_capacity == 0 ? 8U : document->named_capacity * 2U;
			grown = realloc(document->named, capacity * sizeof(*grown));
			if (grown == NULL)
				return ENOMEM;
			document->named = grown;
			document->named_capacity = capacity;
		}
		document->named[document->named_count] = element;

		/* Each of its names, by its hash. */
		entry = (uint32_t)document->named_count * 2U;
		if (name != NULL) {
			error = lookup_named_add(document, name, entry);
			if (error != 0)
				return error;
		}
		if (id != NULL) {
			error = lookup_named_add(document, id, entry + 1U);
			if (error != 0)
				return error;
		}
		document->named_count++;
	}

	/* Succeeded: the list is as of the tree now. */
	document->named_list_generation = document->named_generation;
	document->named_valid = 1;
	return 0;
}

/*
 * Finds the elements a document answers to by a name: *count is how many
 * have it, up to 2, and *first the first in tree order (NULL for none).
 * An element counts once however many of its names match.  Reports 0, or
 * ENOMEM (the list could not be made: the caller takes it for none).
 */
int
dom_document_named(
	struct dom_document *document,
	struct vm_string *name,
	struct dom_element **first,
	unsigned *count)
{
	struct dom_named_slot *slot;
	struct vm_string *key;
	uint32_t position;
	uint32_t found;
	uint32_t hash;
	size_t index;
	int error;

	/* The list as of the tree now. */
	*first = NULL;
	*count = 0;
	if (name->length == 0U || document->content != DOM_CONTENT_HTML)
		return 0;
	if (!document->named_valid || document->named_list_generation != document->named_generation) {
		error = lookup_named_make(document);
		if (error != 0)
			return error;
	}
	if (document->named_slot_used == 0)
		return 0;

	/* Each entry of the name's hash whose name is the one asked: the first in the list, and whether another element has it too. */
	hash = vm_string_hash(name);
	found = 0;
	index = hash & (document->named_slot_capacity - 1U);
	for (slot = &document->named_slots[index]; slot->entry != DOM_NAMED_EMPTY; slot = &document->named_slots[index]) {
		index = (index + 1U) & (document->named_slot_capacity - 1U);
		if (slot->hash != hash)
			continue;
		position = slot->entry / 2U;
		key = dom_named_key(document->named[position], (int)(slot->entry % 2U));
		if (key == NULL || !vm_string_equal(key, name))
			continue;
		if (*count == 0U) {
			*count = 1;
			found = position;
			*first = document->named[position];
			continue;
		}
		if (position == found)
			continue;
		*count = 2;
		if (position < found) {
			found = position;
			*first = document->named[position];
		}
	}
	return 0;
}

/*
 * Records that an element a document answers to by a name went into its tree:
 * the object of an HTML document gets the view that shows the names once it
 * has one (the binding gives the view with the object, if the document's
 * object was made first).  Nothing is allocated.
 */
void
dom_lookup_named_seen(
	struct dom_document *document)
{
	/* Only an HTML document answers to names. */
	if (document->content != DOM_CONTENT_HTML)
		return;
	document->named_seen = 1;
#if VM_HEAP_NEW
	if (document->node.native_object != VM_VALUE_EMPTY && document->named_operations != NULL)
		vm_object_of(document->node.native_object)->native_operations = document->named_operations;
#else
	if (document->node.wrapper != NULL && document->named_operations != NULL)
		vm_object_now(document->node.wrapper)->native_operations = document->named_operations;
#endif
}

/*
 * Starts a walk over the document's embedding elements, in tree order.
 * Reports the first, or NULL when there is none.
 */
struct dom_element *
dom_embedder_first(
	struct dom_embedder_cursor *cursor,
	struct dom_document *document)
{
	struct dom_node *walk;
	int error;

	/* The list as of the tree now, unless it cannot be made. */
	cursor->document = document;
	cursor->last = NULL;
	cursor->index = 0;
	cursor->generation = document->embed_generation;
	cursor->cached = 0;
	error = 0;
	if (!document->embedders_valid || document->embedders_generation != document->embed_generation)
		error = lookup_embedders_make(document);

	/* The list holds them. */
	if (error == 0) {
		cursor->cached = 1;
		if (document->embedder_count == 0)
			return NULL;
		cursor->last = document->embedders[0];
		return cursor->last;
	}

	/* No list: the walk of the tree itself. */
	for (walk = document->node.first_child; walk != NULL; walk = dom_shadow_following(walk, &document->node)) {
		if (lookup_is_embedder(walk)) {
			cursor->last = (struct dom_element *)walk;
			return cursor->last;
		}
	}
	return NULL;
}

/*
 * Reports the embedding element after the last one reported, or NULL at the
 * end.
 */
struct dom_element *
dom_embedder_next(
	struct dom_embedder_cursor *cursor)
{
	struct dom_document *document;
	struct dom_node *walk;

	/* The end was reached. */
	if (cursor->last == NULL)
		return NULL;
	document = cursor->document;

	/* The list, while the tree is as it was when the walk started. */
	if (cursor->cached) {
		if (document->embed_generation == cursor->generation) {
			cursor->index++;
			if (cursor->index >= document->embedder_count) {
				cursor->last = NULL;
				return NULL;
			}
			cursor->last = document->embedders[cursor->index];
			return cursor->last;
		}

		/* The tree changed under the walk: it goes on from the element it was at, through the links as they are. */
		cursor->cached = 0;
	}

	/* The links themselves. */
	for (walk = dom_shadow_following(&cursor->last->node, &document->node); walk != NULL; walk = dom_shadow_following(walk, &document->node)) {
		if (lookup_is_embedder(walk)) {
			cursor->last = (struct dom_element *)walk;
			return cursor->last;
		}
	}
	cursor->last = NULL;
	return NULL;
}

/*
 * Gives the attribute an iframe, object or embed loads what it shows from:
 * an iframe's srcdoc and else its src, an embed's src, an object's data
 * (NULL when it has none).
 */
struct vm_string *
dom_embedder_source(
	const struct dom_element *element)
{
	struct vm_string *source;

	/* An iframe's srcdoc stands over its src. */
	if (element->tag == DOM_TAG_IFRAME) {
		source = dom_attribute_ascii(element, "srcdoc");
		if (source != NULL)
			return source;
		return dom_attribute_ascii(element, "src");
	}

	/* An embed names its resource as an iframe does, an object as its data. */
	if (element->tag == DOM_TAG_EMBED)
		return dom_attribute_ascii(element, "src");

	return dom_attribute_ascii(element, "data");
}

/*
 * Tells whether an attribute of that name is the one dom_embedder_source reads
 * of the element now, and the element has it.
 */
int
dom_embedder_source_named(
	const struct dom_element *element,
	const struct vm_string *name)
{
	struct vm_string *source;
	const char *local;
	int named;

	/* The attribute's name: an iframe's srcdoc stands over its src. */
	if (element->tag == DOM_TAG_IFRAME) {
		local = "src";
		source = dom_attribute_ascii(element, "srcdoc");
		if (source != NULL)
			local = "srcdoc";
	} else if (element->tag == DOM_TAG_EMBED) {
		local = "src";
	} else if (element->tag == DOM_TAG_OBJECT) {
		local = "data";
	} else {
		return 0;
	}

	/* Another name is another attribute. */
	named = vm_string_equal_ascii(name, local);
	if (!named)
		return 0;

	/* An attribute taken away is not read. */
	source = dom_attribute_ascii(element, local);
	if (source == NULL)
		return 0;

	/* Succeeded: the source was named. */
	return 1;
}

/*
 * Notes that source, the value of the element's source attribute (NULL: it has
 * none), is taken: nothing is left to load from it.
 */
void
dom_embedder_source_take(
	struct dom_element *element,
	struct vm_string *source)
{
	element->child_set = 0;
	element->child_attribute = source;
	dom_node_barrier(&element->node, source);
}

/* Hashes the units of a string. */
static uint32_t
lookup_hash(
	const struct vm_string *string)
{
	return lookup_hash_part(string, 0, string->length);
}

/* Hashes the units of a string from start to end. */
static uint32_t
lookup_hash_part(
	const struct vm_string *string,
	size_t start,
	size_t end)
{
	uint32_t hash;
	size_t index;

	/* Folds each unit into the hash. */
	hash = LOOKUP_HASH_BASIS;
	for (index = start; index < end; index++) {
		hash ^= vm_string_at(string, index);
		hash *= LOOKUP_HASH_PRIME;
	}

	/* The hash of the whole part. */
	return hash;
}

/*
 * Counts an element under its id in a table of the first elements (a power of two
 * entries, never full): the first element of an id is kept, and count says
 * how many have it (the element the entry keeps is not counted again).
 * Reports 1 when the id took a new entry, 0 when it only counted.
 */
static int
lookup_ids_insert(
	struct dom_id_slot *slots,
	size_t capacity,
	uint32_t hash,
	struct dom_element *element,
	uint32_t count)
{
	struct dom_id_slot *slot;
	struct vm_string *id;
	struct vm_string *other;
	size_t index;

	/* The entry that has this id, or the first free one. */
	id = dom_attribute_ascii(element, "id");
	index = hash & (capacity - 1U);
	for (;;) {
		slot = &slots[index];
		if (slot->element == NULL) {
			slot->hash = hash;
			slot->count = count;
			slot->element = element;
			return 1;
		}
		if (slot->hash == hash) {
			other = dom_attribute_ascii(slot->element, "id");
			if (other != NULL && id != NULL && vm_string_equal(other, id)) {
				if (slot->element != element)
					slot->count += count;
				return 0;
			}
		}
		index = (index + 1U) & (capacity - 1U);
	}
}

/* Finds the entry of a hash in the table of ids (which has entries), or the free one where it would go. */
static struct dom_id_slot *
lookup_ids_slot(
	const struct dom_document *document,
	uint32_t hash)
{
	size_t index;

	/* The table is never full. */
	index = hash & (document->id_capacity - 1U);
	while (document->ids[index].count != 0U && document->ids[index].hash != hash)
		index = (index + 1U) & (document->id_capacity - 1U);

	/* The entry, or the free one. */
	return &document->ids[index];
}

/* Makes the table of ids twice as big, with what it holds.  Reports 0, or ENOMEM. */
static int
lookup_ids_grow(
	struct dom_document *document)
{
	struct dom_id_slot *old;
	struct dom_id_slot *slots;
	struct dom_id_slot *slot;
	size_t count;
	size_t capacity;
	size_t index;

	/* An empty table of the new size. */
	capacity = document->id_capacity * 2U;
	if (capacity == 0U)
		capacity = LOOKUP_IDS_MINIMUM;

	/* The table of before stays when there is no memory for it. */
	slots = calloc(capacity, sizeof(*slots));
	if (slots == NULL)
		return ENOMEM;

	/* The new one takes its place. */
	old = document->ids;
	count = document->id_capacity;
	document->ids = slots;
	document->id_capacity = capacity;

	/* Each entry moves as it is. */
	for (index = 0; index < count; index++) {
		if (old[index].count == 0U)
			continue;

		/* Its place in the new table. */
		slot = lookup_ids_slot(document, old[index].hash);
		*slot = old[index];
	}

	/* Succeeded: the table of before is done with. */
	free(old);
	return 0;
}

/*
 * Counts an element of the document's tree in the table under its id, which
 * is not empty.  ordered tells that the element follows, in tree order, every
 * one the table has: the first of them stays the first.  Reports 0, or ENOMEM.
 */
static int
lookup_ids_add(
	struct dom_document *document,
	struct dom_element *element,
	const struct vm_string *id,
	int ordered)
{
	struct dom_id_slot *slot;
	uint32_t hash;
	int error;

	/* Room for it, at most half full. */
	if (document->id_capacity == 0 || (document->id_used + 1U) * 2U > document->id_capacity) {
		error = lookup_ids_grow(document);
		if (error != 0)
			return error;
	}

	/* The only element of the hash is the first; which of several is, is found when it is asked. */
	hash = lookup_hash(id);
	slot = lookup_ids_slot(document, hash);
	if (slot->count == 0U) {
		document->id_used++;
		slot->hash = hash;
		slot->element = element;
	} else if (!ordered) {
		slot->element = NULL;
	}

	/* Succeeded: the element counts. */
	slot->count++;
	slot->several = DOM_ID_UNKNOWN;
	return 0;
}

/* Takes an element that had an id, which is not empty, out of the table of ids. */
static void
lookup_ids_take(
	struct dom_document *document,
	const struct dom_element *element,
	const struct vm_string *id)
{
	struct dom_id_slot *slot;
	uint32_t hash;
	size_t mask;
	size_t hole;
	size_t index;
	size_t home;

	/* An empty table does not know the element: it is made again when it is next asked. */
	if (document->id_used == 0) {
		document->ids_valid = 0;
		return;
	}

	/* Nor does one without an entry of the hash. */
	hash = lookup_hash(id);
	slot = lookup_ids_slot(document, hash);
	if (slot->count == 0U) {
		document->ids_valid = 0;
		return;
	}

	/* Others have an id of the hash: the first stays, unless it is the one that goes. */
	slot->count--;
	slot->several = DOM_ID_UNKNOWN;
	if (slot->element == element)
		slot->element = NULL;

	/* They keep the entry. */
	if (slot->count != 0U)
		return;

	/* The entry is free, and those after it that looked past it move up, so that each is found from its own place. */
	document->id_used--;
	mask = document->id_capacity - 1U;
	hole = (size_t)(slot - document->ids);
	for (index = (hole + 1U) & mask; document->ids[index].count != 0U; index = (index + 1U) & mask) {
		home = document->ids[index].hash & mask;
		if (((index - home) & mask) < ((index - hole) & mask))
			continue;

		/* It looked past the free entry. */
		document->ids[hole] = document->ids[index];
		hole = index;
	}

	/* The last one left is free. */
	document->ids[hole].count = 0U;
	document->ids[hole].element = NULL;
}

/*
 * Makes the table of ids again: one walk, counting the elements of any
 * namespace that have an id that is not empty.  Reports 0, or ENOMEM (the
 * table is then not valid).
 */
static int
lookup_ids_make(
	struct dom_document *document)
{
	struct dom_node *walk;
	struct dom_element *element;
	struct vm_string *id;
	int error;

	/* Empties the table. */
	document->ids_valid = 0;
	document->id_used = 0;
	if (document->id_capacity != 0)
		memset(document->ids, 0, document->id_capacity * sizeof(*document->ids));

	/* A walk of the document's descendants in tree order. */
	for (walk = document->node.first_child; walk != NULL; walk = lookup_following(walk, &document->node)) {
		if (walk->type != DOM_ELEMENT)
			continue;

		/* An element without an id, or with an empty one, is not in the table. */
		element = (struct dom_element *)walk;
		id = dom_attribute_ascii(element, "id");
		if (id == NULL || id->length == 0U)
			continue;

		/* It follows those the walk found before. */
		error = lookup_ids_add(document, element, id, 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the table is as of the tree now, and follows it. */
	document->ids_valid = 1;
	return 0;
}

/* Tells whether an element's id is the units of a string from start to end (which are not none). */
static int
lookup_id_is(
	const struct dom_element *element,
	const struct vm_string *value,
	size_t start,
	size_t end)
{
	const struct vm_string *id;
	size_t index;
	uint16_t unit;
	uint16_t wanted;

	/* An id of another length is another id. */
	id = dom_attribute_ascii(element, "id");
	if (id == NULL || id->length != end - start)
		return 0;

	/* Each unit. */
	for (index = 0; index < id->length; index++) {
		unit = vm_string_at(id, index);
		wanted = vm_string_at(value, start + index);
		if (unit != wanted)
			return 0;
	}

	/* Succeeded: the units are the same. */
	return 1;
}

/* Finds the first element after a node, in tree order within root's subtree, whose id is a part of a string; or NULL. */
static struct dom_element *
lookup_ids_walk(
	const struct dom_node *node,
	const struct dom_node *root,
	const struct vm_string *value,
	size_t start,
	size_t end)
{
	struct dom_node *walk;
	int same;

	/* The rest of the subtree. */
	for (walk = lookup_following(node, root); walk != NULL; walk = lookup_following(walk, root)) {
		if (walk->type != DOM_ELEMENT)
			continue;

		/* The first that has it. */
		same = lookup_id_is((struct dom_element *)walk, value, start, end);
		if (same)
			return (struct dom_element *)walk;
	}

	/* None has it. */
	return NULL;
}

/*
 * Follows a subtree that came into the document's own tree (in: child is in
 * it), or went out of it, in the table of ids.  A table that was never asked
 * for, or that memory runs out for, is made when it is next asked.
 */
void
dom_lookup_ids_subtree(
	struct dom_document *document,
	struct dom_node *child,
	int in)
{
	struct dom_node *walk;
	struct dom_element *element;
	struct vm_string *id;
	int error;

	/* The subtree's elements with an id that is not empty, the child first. */
	for (walk = child; walk != NULL && document->ids_valid; walk = lookup_following(walk, child)) {
		if (walk->type != DOM_ELEMENT)
			continue;

		/* An element without an id, or with an empty one, is not in the table. */
		element = (struct dom_element *)walk;
		id = dom_attribute_ascii(element, "id");
		if (id == NULL || id->length == 0U)
			continue;

		/* One that went out. */
		if (!in) {
			lookup_ids_take(document, element, id);
			continue;
		}

		/* One that came in. */
		error = lookup_ids_add(document, element, id, 0);
		if (error != 0)
			document->ids_valid = 0;
	}
}

/*
 * Follows a changed id of an element of the document's own tree in the table
 * of ids.  old_value is the one it had (dom_attribute_absent for none, NULL
 * when it is not known: the table is then made again when it is next asked).
 */
void
dom_lookup_ids_changed(
	struct dom_element *element,
	const struct vm_string *old_value)
{
	struct dom_document *document;
	struct vm_string *id;
	int error;

	/* A table that does not know which id went is of no use. */
	document = element->node.document;
	if (old_value == NULL)
		document->ids_valid = 0;

	/* A table that is not made has nothing to follow. */
	if (!document->ids_valid)
		return;

	/* The id it had goes. */
	if (old_value != dom_attribute_absent && old_value->length != 0U)
		lookup_ids_take(document, element, old_value);

	/* The one it has comes, if it has one. */
	id = dom_attribute_ascii(element, "id");
	if (!document->ids_valid || id == NULL || id->length == 0U)
		return;

	/* It is counted, or the table is made again when it is next asked. */
	error = lookup_ids_add(document, element, id, 0);
	if (error != 0)
		document->ids_valid = 0;
}

/*
 * Keeps the table of ids of a node's document as it is: until as many calls
 * of dom_lookup_ids_release, a search only reads it.  Called by the thread
 * that has the document, before the others that search its tree begin.
 */
void
dom_lookup_ids_hold(
	const struct dom_node *node)
{
	node->document->ids_held++;
}

/* Ends one dom_lookup_ids_hold, after the other threads are done. */
void
dom_lookup_ids_release(
	const struct dom_node *node)
{
	node->document->ids_held--;
}

/*
 * Finds the first element below root, in tree order (shadow trees not
 * entered), whose id is the units of value from start to end.  Reports 1 with
 * *first (NULL: none has it) and *several (0: no other element of the
 * document has it, else one may), or 0 when the table of ids does not tell:
 * root is in another tree than the document's, or several have the id and the
 * first of all is not below root, or the table is held and what it has does
 * not answer, or memory ran out.  The caller then walks root's subtree.
 */
int
dom_lookup_id_below(
	const struct dom_node *root,
	const struct vm_string *value,
	size_t start,
	size_t end,
	struct dom_element **first,
	int *several)
{
	struct dom_document *document;
	struct dom_id_slot *slot;
	const struct dom_node *top;
	uint32_t hash;
	int error;
	int same;

	/* An empty id is no element's. */
	*first = NULL;
	*several = 0;
	if (start >= end)
		return 1;

	/* The table is made for the document; an element's own query, and one while the table is held, only read one that is there. */
	document = root->document;
	if (!document->ids_valid) {
		if (root != &document->node || document->ids_held != 0U)
			return 0;

		/* Without memory for it the caller walks. */
		error = lookup_ids_make(document);
		if (error != 0)
			return 0;
	}

	/* The root of the tree root is in, which is the document's for a tree of the table. */
	for (top = root; top->parent != NULL; top = top->parent)
		continue;

	/* Another tree is not in the table. */
	if (top != &document->node)
		return 0;

	/* No element has an id. */
	if (document->id_used == 0)
		return 1;

	/* No element has one of the hash. */
	hash = lookup_hash_part(value, start, end);
	slot = lookup_ids_slot(document, hash);
	if (slot->count == 0U)
		return 1;

	/* The one that is known has the id, or is the only one of the hash and has another. */
	same = 0;
	if (slot->element != NULL) {
		same = lookup_id_is(slot->element, value, start, end);
		if (!same && slot->count == 1U)
			return 1;
	}

	/* Which one is the first is not known: a walk of the document tells.  Below an element, its own walk is the shorter; what is held is not written. */
	if (!same) {
		if (root != &document->node || document->ids_held != 0U)
			return 0;

		/* None has it: the others have another id of the hash. */
		*first = lookup_ids_walk(root, root, value, start, end);
		if (*first == NULL)
			return 1;

		/* It is known from now on. */
		slot->element = *first;
		slot->several = DOM_ID_UNKNOWN;
	}

	/* Whether another may have it. */
	if (slot->count > 1U)
		*several = 1;

	/* Whether it is below root. */
	for (top = slot->element->node.parent; top != NULL && top != root; top = top->parent)
		continue;

	/* The first of the document is the first below root if it is there. */
	if (top != NULL) {
		*first = slot->element;
		return 1;
	}

	/* It is not: another one may be. */
	if (*several)
		return 0;

	/* Succeeded: the only one is not below root. */
	return 1;
}

/*
 * Records that a subtree came into the document (child, whose parent is in
 * the document): the lists may change (tree_generation grows), and the
 * iframes it holds get their places among the document's frames.
 */
void
dom_lookup_inserted(
	struct dom_document *document,
	struct dom_node *child)
{
	struct dom_node *walk;
	struct dom_element *element;

	/* The iframes that came in stand after the frames the document has. */
	for (walk = child; walk != NULL; walk = dom_shadow_following(walk, child)) {
		if (!dom_element_is(walk, DOM_NS_HTML, DOM_TAG_IFRAME))
			continue;
		element = (struct dom_element *)walk;
		if (element->frame_order == 0)
			element->frame_order = ++document->frame_orders;
	}

	/* The lists may change. */
	document->tree_generation++;
}

/*
 * Finds the elements of any namespace whose id is name (the elements of the
 * document's tree, shadow trees not entered): *count is how many have it, up
 * to 2, and *first the first in tree order (NULL for none).  Reports 0, or
 * ENOMEM (the table could not be made: the caller walks the tree itself).
 */
int
dom_document_named_id(
	struct dom_document *document,
	const struct vm_string *name,
	struct dom_element **first,
	unsigned *count)
{
	struct dom_id_slot *slot;
	struct dom_element *second;
	uint32_t hash;
	int several;
	int told;

	/* The first of them. */
	*count = 0;
	told = dom_lookup_id_below(&document->node, name, 0, name->length, first, &several);
	if (!told)
		return ENOMEM;

	/* None has it. */
	if (*first == NULL)
		return 0;

	/* It is the only one of its hash. */
	*count = 1;
	if (!several)
		return 0;

	/* Others have an id of the hash: whether it is this one is found once, and kept with the entry. */
	hash = lookup_hash(name);
	slot = lookup_ids_slot(document, hash);
	if (slot->several == DOM_ID_UNKNOWN) {
		second = lookup_ids_walk(&(*first)->node, &document->node, name, 0, name->length);
		slot->several = DOM_ID_SINGLE;
		if (second != NULL)
			slot->several = DOM_ID_SEVERAL;
	}

	/* Another one has it too. */
	if (slot->several == DOM_ID_SEVERAL)
		*count = 2;

	/* Succeeded: the count is as of the tree. */
	return 0;
}

/*
 * Makes the table of the ids of the document's elements of any namespace
 * again: one walk counts them, a second keeps each id's first element in
 * tree order.  Reports 0, or ENOMEM (the table is then not valid).
 */
static int
lookup_any_ids_make(
	struct dom_document *document)
{
	struct dom_node *walk;
	struct dom_element *element;
	struct vm_string *id;
	size_t count;
	size_t capacity;

	/* How many elements have an id that is not empty. */
	document->any_ids_valid = 0;
	count = 0;
	for (walk = document->node.first_child; walk != NULL; walk = lookup_following(walk, &document->node)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		id = dom_attribute_ascii((struct dom_element *)walk, "id");
		if (id != NULL && id->length != 0U)
			count++;
	}

	/* A table at most half full. */
	capacity = LOOKUP_IDS_MINIMUM;
	while (capacity < count * 2U)
		capacity *= 2U;
	if (capacity != document->any_id_capacity) {
		free(document->any_ids);
		document->any_id_capacity = 0;
		document->any_ids = calloc(capacity, sizeof(*document->any_ids));
		if (document->any_ids == NULL)
			return ENOMEM;
		document->any_id_capacity = capacity;
	} else {
		memset(document->any_ids, 0, capacity * sizeof(*document->any_ids));
	}

	/* Each id's first element in tree order. */
	for (walk = document->node.first_child; walk != NULL; walk = lookup_following(walk, &document->node)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)walk;
		id = dom_attribute_ascii(element, "id");
		if (id != NULL && id->length != 0U)
			(void)lookup_ids_insert(document->any_ids, capacity, lookup_hash(id), element, 1U);
	}

	/* Succeeded: the table is as of the tree now. */
	document->any_ids_generation = document->tree_generation;
	document->any_ids_valid = 1;
	return 0;
}

/*
 * Finds the first element in tree order of any namespace whose id is the
 * ASCII name (the document's tree, shadow trees not entered); *element is
 * NULL when none has it.  Reports 0, or ENOMEM (the table could not be made:
 * the caller walks the tree itself).
 */
int
dom_document_first_id(
	struct dom_document *document,
	const char *name,
	struct dom_element **element)
{
	struct dom_id_slot *slot;
	struct vm_string *id;
	uint32_t hash;
	size_t index;
	int error;

	/* The table as of the tree now. */
	*element = NULL;
	if (!document->any_ids_valid || document->any_ids_generation != document->tree_generation) {
		error = lookup_any_ids_make(document);
		if (error != 0)
			return error;
	}
	if (name[0] == '\0')
		return 0;

	/* The hash of the name's units, as lookup_hash folds a string's. */
	hash = LOOKUP_HASH_BASIS;
	for (index = 0; name[index] != '\0'; index++) {
		hash ^= (unsigned char)name[index];
		hash *= LOOKUP_HASH_PRIME;
	}

	/* The entry of this id, or a free one. */
	index = hash & (document->any_id_capacity - 1U);
	for (;;) {
		slot = &document->any_ids[index];
		if (slot->element == NULL)
			return 0;
		if (slot->hash == hash) {
			id = dom_attribute_ascii(slot->element, "id");
			if (id != NULL && vm_string_equal_ascii(id, name)) {
				*element = slot->element;
				return 0;
			}
		}
		index = (index + 1U) & (document->any_id_capacity - 1U);
	}
}

/* Frees what a document remembers (the document is going away). */
void
dom_lookup_release(
	struct dom_document *document)
{
	/* The lists were made with malloc. */
	free(document->scroll_anchors);
	document->scroll_anchors = NULL;
	document->scroll_anchor_count = 0;
	free(document->embedders);
	document->embedders = NULL;
	document->embedder_count = 0;
	document->embedder_capacity = 0;
	document->embedders_valid = 0;
	free(document->ids);
	document->ids = NULL;
	document->id_capacity = 0;
	document->id_used = 0;
	document->ids_valid = 0;
	free(document->any_ids);
	document->any_ids = NULL;
	document->any_id_capacity = 0;
	document->any_ids_valid = 0;
	free(document->named);
	document->named = NULL;
	document->named_count = 0;
	document->named_capacity = 0;
	document->named_valid = 0;
	free(document->named_slots);
	document->named_slots = NULL;
	document->named_slot_capacity = 0;
	document->named_slot_used = 0;
	free(document->base_judged);
	document->base_judged = NULL;
	free(document->base_violation);
	document->base_violation = NULL;
}
