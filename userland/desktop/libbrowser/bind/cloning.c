/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Copies supported native node graphs with callee roots and checked iterative descent.
 */

#include "bind/internal.h"

#include <errno.h>
#include <string.h>

/* One unfinished subtree refers only to participants retained by the source and copy roots. */
struct clone_frame {
	struct dom_node *source;
	struct dom_node *copy;
	struct dom_node *destination;
	struct dom_node *next;
	/* Ordinary children are followed once by the source's separate template graph. */
	int content_pending;
	/* The source's shadow tree is followed once, after its children and its template contents. */
	int shadow_pending;
	/* What the nodes copied into destination with the null custom element registry get (NULL: nothing is passed). */
	const struct clone_registry *registry;
};

/* Fixed DOM nodes kept alive across allocations while copying a node graph. */
struct clone_roots {
	struct dom_node *source;
	struct dom_node *copy;
	struct dom_node *pending;
};

static int clone_document_addresses(struct dom_document *source, struct dom_document *copy);
static int clone_document_children(struct vm_realm *realm, struct dom_document *source, struct dom_document *copy);
static int clone_shallow(struct dom_document *document, struct dom_node *source, struct dom_node **pending, const struct clone_registry *registry, struct dom_node **created);
static void clone_element_registry(struct dom_node *source, struct dom_node *copy, const struct clone_registry *registry);
static int clone_keeps_null(const struct dom_node *source);
static int clone_descendants(struct dom_node *source, struct dom_node *copy, struct dom_node **pending, int deep, const struct clone_registry *registry);
static int clone_shadow(struct dom_node *source, struct dom_node *copy, struct dom_node **destination, struct dom_node **first);
static void clone_visit(struct vm_visitor *visitor, void *context);

/* What the descendants of an element that keeps the null registry are given: the null one.  It never changes. */
static const struct clone_registry clone_kept_null = { VM_VALUE_NULL, 1 };

/*
 * Copies a supported node and optionally its complete ordinary and template subtrees.
 * The clonable shadow tree of an element is copied whole, whether the copy is deep or not.
 *
 * The copy is made in the given document: the root there, each descendant in the document of the place it goes
 * (a template's contents are of their own).  The caller receives a native node only after every checked allocation succeeds.
 *
 * Each element keeps the custom element registry of its source, as DOM's
 * cloning steps give it: registry (NULL: none) is what those with the null
 * registry get.
 */
int
bind_clone_node(
	struct vm_realm *realm,
	struct dom_document *document,
	struct dom_node *source,
	int deep,
	const struct clone_registry *registry,
	struct dom_node **created)
{
	struct dom_node *copy;
	struct clone_roots roots;
	struct dom_element *element;
	struct clone_registry passed;
	size_t mark;
	int descend;
	int kept;
	int error;

	/* Invalid embedding arguments cannot allocate or publish a partial copy. */
	if (realm == NULL ||
	    source == NULL ||
	    created == NULL)
		return EINVAL;

	/* Copies share the source's collector. */
	if (document == NULL || source->document == NULL || source->document->heap != realm->heap || document->heap != realm->heap)
		return EINVAL;

	/* The registry object passed stays where the copy reads it, however the copy's allocations move it. */
	mark = vm_pin_enter(realm->heap);
	passed.fallback = VM_VALUE_NULL;
	passed.given = 0;
	if (registry != NULL)
		passed = *registry;
	vm_pin_argument(realm->heap, &passed.fallback);

	/* Source, linked copy and pending unlinked copy survive every native allocation. */
	roots.source = source;
	roots.copy = NULL;
	roots.pending = NULL;
	error = vm_root_add(realm->heap, clone_visit, &roots, VM_ROOT_FIXED_ONLY);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The first complete node becomes the strongly traced root of the destination graph. */
	error = clone_shallow(document, source, &roots.pending, &passed, &copy);
	if (error != 0) {
		vm_root_remove(realm->heap, clone_visit, &roots);
		return vm_pin_return(realm->heap, mark, error);
	}

	/* The top copy now traces every child linked during descent. */
	roots.copy = copy;

	/* A shallow copy still descends into a shadow tree. */
	descend = deep;
	if (!descend && source->type == DOM_ELEMENT) {
		element = (struct dom_element *)source;
		descend = element->shadow_root != NULL;
	}

	/* Iterative descent cannot silently omit a deep suffix or overflow the C call stack. */
	if (descend) {
		/* The descendants of an element that keeps the null registry get the null one. */
		kept = clone_keeps_null(source);
		error = clone_descendants(source, copy, &roots.pending, deep, kept ? &clone_kept_null : &passed);
		if (error != 0) {
			vm_root_remove(realm->heap, clone_visit, &roots);
			return vm_pin_return(realm->heap, mark, error);
		}
	}

	/* Publish only the complete graph while it is still retained by this invocation. */
	*created = copy;
	vm_root_remove(realm->heap, clone_visit, &roots);

	/* Succeeded: ownership passes to the caller without an intervening allocation. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Copies a Document, as cloneNode() of one does: a document without a window of
 * the same kind, encoding, content type, URL, base URL and mode, with the
 * custom element registry of the source when that is a scoped one, and when
 * deep with copies of the source's children.
 *
 * The caller roots the source, and the copy before its next allocation.
 */
int
bind_clone_document(
	struct vm_realm *realm,
	struct dom_document *source,
	int deep,
	struct dom_document **created)
{
	struct dom_document *copy;
	struct vm_cell *held;
	int keep;
	int error;

	/* An empty document of the source's realm stands for the copy. */
	error = bind_document_windowless(realm, source, &copy);
	if (error != 0)
		return error;

	/* The copy stays alive while its strings and its nodes are made. */
	held = &copy->node.cell;
	error = vm_heap_add_root(realm->heap, &held);
	if (error != 0)
		return error;

	/* Gives the copy the source's URL and the base URL it resolves against. */
	error = clone_document_addresses(source, copy);
	if (error != 0) {
		vm_heap_remove_root(realm->heap, &held);
		return error;
	}

	/* What a document is, apart from its window and its tree, goes with it. */
	copy->content = source->content;
	copy->quirks = source->quirks;
	copy->character_set = source->character_set;
	copy->resource_mime = source->resource_mime;
	copy->xml_encoding = source->xml_encoding;
	copy->xml_standalone = source->xml_standalone;

	/* A scoped registry goes with the copy; a window's own one does not (the copy has no window). */
	if ((source->node.flags & DOM_NODE_REGISTRY_OWN) != 0U && source->registry != NULL) {
		keep = 0;
		if ((source->node.flags & DOM_NODE_REGISTRY_KEEP) != 0U)
			keep = 1;
		dom_registry_set(&copy->node, source->registry, keep);
	}

	/* A deep copy takes the doctype, the comments and the element's tree. */
	if (deep) {
		error = clone_document_children(realm, source, copy);
		if (error != 0) {
			vm_heap_remove_root(realm->heap, &held);
			return error;
		}
	}

	/* Succeeded: the caller receives the complete copy before any other allocation. */
	vm_heap_remove_root(realm->heap, &held);
	*created = copy;
	return 0;
}

/*
 * Gives a copy of a document the source's URL, and the base URL the source
 * resolves against when that is another one (a blank frame's document takes its
 * parent's).  The copy has no window, so it keeps both itself.
 */
static int
clone_document_addresses(
	struct dom_document *source,
	struct dom_document *copy)
{
	struct wb_buffer url;
	struct wb_buffer base;
	const char *url_text;
	const char *base_text;
	int differs;
	int error;

	/* What document.URL reads of the source. */
	wb_buffer_init(&url);
	wb_buffer_init(&base);
	error = bind_document_url(source, 0, &url);
	if (error != 0) {
		wb_buffer_release(&url);
		return error;
	}

	/* What the source resolves against without a base element. */
	error = bind_document_url(source, 1, &base);
	if (error != 0) {
		wb_buffer_release(&url);
		wb_buffer_release(&base);
		return error;
	}

	/* The URL the source keeps is shared; a window's own is made into a string. */
	url_text = wb_buffer_string(&url);
	copy->resource_url = source->resource_url;
	if (copy->resource_url == NULL) {
		copy->resource_url = vm_string_from_utf8(copy->heap, url_text, url.length);
		if (copy->resource_url == NULL) {
			wb_buffer_release(&url);
			wb_buffer_release(&base);
			return ENOMEM;
		}
	}

	/* A base URL of its own is kept beside the URL. */
	base_text = wb_buffer_string(&base);
	differs = strcmp(url_text, base_text);
	if (differs != 0) {
		copy->fallback_base = vm_string_from_utf8(copy->heap, base_text, base.length);
		if (copy->fallback_base == NULL) {
			wb_buffer_release(&url);
			wb_buffer_release(&base);
			return ENOMEM;
		}
	}

	/* Succeeded: the copy reports the addresses the source did. */
	wb_buffer_release(&url);
	wb_buffer_release(&base);
	return 0;
}

/* Copies each child of a document, with its whole tree, into the copy of the document. */
static int
clone_document_children(
	struct vm_realm *realm,
	struct dom_document *source,
	struct dom_document *copy)
{
	struct dom_node *child;
	struct dom_node *made;
	int error;

	/* No script runs while copying, so the source's children stay as they are. */
	for (child = source->node.first_child; child != NULL; child = child->next) {
		error = bind_clone_node(realm, copy, child, 1, NULL, &made);
		if (error != 0)
			return error;

		/* The copy holds the node before the next allocation. */
		dom_append_child(&copy->node, made);
	}

	/* Succeeded: the children are copied in their order. */
	return 0;
}

/* Copies one native node, retaining it before attribute or form-state initialization. */
static int
clone_shallow(
	struct dom_document *document,
	struct dom_node *source,
	struct dom_node **pending,
	const struct clone_registry *registry,
	struct dom_node **created)
{
	struct dom_element *element;
	struct dom_element *copy_element;
	struct dom_character_data *text;
	struct dom_doctype *doctype;
	struct dom_attribute *record;
	struct dom_attr *made;
	struct dom_node *copy;
	size_t index;
	int error;

	/* Every supported factory completes native identity before another VM allocation. */
	switch (source->type) {
	case DOM_ELEMENT:
		element = (struct dom_element *)source;
		copy_element = dom_element_create(document, element->ns, element->local_name, element->prefix);
		if (copy_element == NULL)
			return ENOMEM;

		/* Pending ownership covers initialization before the node joins the copy graph. */
		copy = &copy_element->node;
		*pending = copy;
		copy_element->namespace_uri = element->namespace_uri;

		/* The copy takes its source's custom element registry, or the one passed. */
		clone_element_registry(source, copy, registry);

		/* A script copy keeps whether the script has started, so a copy of a run or inert script never runs. */
		if (dom_element_is(source, DOM_NS_HTML, DOM_TAG_SCRIPT) || dom_element_is(source, DOM_NS_SVG, DOM_TAG_SCRIPT)) {
			copy->flags |= source->flags & DOM_NODE_SCRIPT_STARTED;

			/* One the parser made and has not given up on is the parser's to run, so its copy never runs. */
			if ((source->flags & DOM_NODE_PARSER_CREATED) != 0)
				copy->flags |= DOM_NODE_SCRIPT_STARTED;
		}

		/* Native attributes preserve exact identity independently of script expandos. */
		for (index = 0; index < element->attribute_count; index++) {
			error = dom_element_add_attribute(
			    copy_element,
			    element->attributes[index].ns,
			    element->attributes[index].prefix,
			    element->attributes[index].name,
			    element->attributes[index].value);
			if (error != 0)
				return error;

			/* The traced copy retains the exact attribute URI before the next allocation. */
			copy_element->attributes[index].namespace_uri = element->attributes[index].namespace_uri;
			dom_node_barrier(copy, copy_element->attributes[index].namespace_uri);
		}

		/*
		 * Immutable inline declarations keep their precision; later mutations replace only the owning element's source edge.
		 * A source with no text is that of a refused style attribute (or an emptied one, whose attribute is empty as well):
		 * the copy reads its attribute, which its document admits.
		 */
		if (element->inline_style_source != NULL && element->inline_style_source->length != 0U) {
			copy_element->inline_style_source = element->inline_style_source;
			dom_node_barrier(copy, copy_element->inline_style_source);
		}

		/* A nonce its attribute does not show is the copy's too. */
		if (element->nonce != NULL) {
			copy_element->nonce = element->nonce;
			dom_node_barrier(copy, copy_element->nonce);
		}

		/* Dirty input text and caret keep their established independent-buffer semantics. */
		error = dom_input_clone_value(copy_element, element);
		if (error != 0)
			return error;

		/* Checkedness copies without touching the original radio group or option dirtiness. */
		error = dom_input_clone_checked(copy_element, element);
		if (error != 0)
			return error;

		/* The copy keeps whether the user had interacted with the control (:user-valid, :user-invalid). */
		copy_element->user_validity = element->user_validity;

		/* A details copy made open tells of it (its toggle), as one opened later does. */
		for (index = 0; dom_element_is(copy, DOM_NS_HTML, DOM_TAG_DETAILS) && index < copy_element->attribute_count; index++) {
			if (copy_element->attributes[index].ns != DOM_NS_NONE ||
			    !vm_string_equal_ascii(copy_element->attributes[index].name, "open"))
				continue;
			error = dom_element_attribute_made(copy_element, &copy_element->attributes[index]);
			if (error != 0)
				return error;
			break;
		}
		break;
	case DOM_TEXT:
		text = (struct dom_character_data *)source;
		copy = dom_text_create(document, text->data.data, text->data.length);
		break;
	case DOM_CDATA_SECTION:
		text = (struct dom_character_data *)source;
		error = dom_cdata_create(document, text->data.data, text->data.length, &copy);
		if (error != 0)
			return error;
		break;
	case DOM_PROCESSING_INSTRUCTION:
		text = (struct dom_character_data *)source;
		error = dom_pi_create(document, text->target, text->data.data, text->data.length, &copy);
		if (error != 0)
			return error;
		break;
	case DOM_COMMENT:
		text = (struct dom_character_data *)source;
		copy = dom_comment_create(document, text->data.data, text->data.length);
		break;
	case DOM_DOCUMENT_TYPE:
		doctype = (struct dom_doctype *)source;
		copy = dom_doctype_create(document, doctype->name, doctype->public_id, doctype->system_id);
		break;
	case DOM_DOCUMENT_FRAGMENT:
		copy = dom_fragment_create(document);
		break;
	case DOM_ATTRIBUTE:
		/* The copy is an Attr on no element, with the source's names and its current value. */
		record = dom_attr_record((struct dom_attr *)source);
		made = dom_attr_create(document, record->ns, record->namespace_uri, record->prefix, record->name, record->value);
		copy = NULL;
		if (made != NULL)
			copy = &made->node;
		break;
	default:
		/* Unsupported native kinds must not masquerade as empty DocumentFragments. */
		return EINVAL;
	}

	/* Failed native allocation leaves the caller's output unpublished. */
	if (copy == NULL)
		return ENOMEM;

	/* A complete shallow copy is retained before the next factory or template allocation. */
	*pending = copy;
	*created = copy;

	/* Succeeded: the native node has independently initialized data and control state. */
	return 0;
}

/*
 * Gives a copy of an element the custom element registry DOM's cloning steps
 * give it.  A scoped one, and a kept null one, go with it.  The global one is
 * the copy's document's.  An element with the null registry takes the one
 * passed; one that holds none in a document without a window (a template's
 * contents) takes it too, and without one passed stays as it is, which gives
 * it the global registry of a window document it is copied into.
 */
static void
clone_element_registry(
	struct dom_node *source,
	struct dom_node *copy,
	const struct clone_registry *registry)
{
	const struct dom_element *element;
	struct dom_document *document;
	struct vm_object *own;
	struct vm_object *fallback;
	vm_value standing;
	uint32_t flags;
	int given;
	int same;
	int is_object;

	/* The registry a copy of nothing special takes is its document's global one, or null, which element creation gave it. */
	document = copy->document;
	standing = VM_VALUE_NULL;
	if (document->registry_global && document->registry != NULL)
		standing = vm_value_cell(document->registry);
	given = registry != NULL && registry->given;
	same = 1;
	if (given)
		same = vm_same_object(registry->fallback, standing);
	flags = source->flags | document->node.flags;
	if ((flags & DOM_NODE_REGISTRY_OWN) == 0U && same)
		return;

	/* The registry passed, when it is an object. */
	fallback = NULL;
	is_object = given && vm_value_is_object(registry->fallback);
	if (is_object)
		fallback = vm_object_of(registry->fallback);

	/* A registry of the source's own: a scoped or kept null one goes with the copy. */
	element = (const struct dom_element *)source;
	if ((source->flags & DOM_NODE_REGISTRY_OWN) != 0U) {
		own = element->registry;
		if (own != NULL || (source->flags & DOM_NODE_REGISTRY_KEEP) != 0U) {
			dom_registry_set(copy, own, (source->flags & DOM_NODE_REGISTRY_KEEP) != 0U);
			return;
		}

		/* Its null registry gives way to the one passed. */
		dom_registry_set(copy, fallback, 0);
		return;
	}

	/* The global registry is the copy's document's one, never its scoped one. */
	if (source->document->registry_global) {
		if ((document->node.flags & DOM_NODE_REGISTRY_OWN) != 0U)
			dom_registry_set(copy, NULL, 0);
		return;
	}

	/* The null registry of an element of a document without a window. */
	if (given || (document->node.flags & DOM_NODE_REGISTRY_OWN) != 0U)
		dom_registry_set(copy, fallback, 0);
}

/* Reports whether an element keeps the null registry, which its copy's descendants then get too. */
static int
clone_keeps_null(
	const struct dom_node *source)
{
	/* Only an element is given the flag. */
	if (source->type != DOM_ELEMENT)
		return 0;

	/* Reports whether it has it. */
	return (source->flags & DOM_NODE_REGISTRY_KEEP) != 0U;
}

/* Descends complete subtrees with checked frames instead of a recursive depth cutoff. */
static int
clone_descendants(
	struct dom_node *source,
	struct dom_node *copy,
	struct dom_node **pending,
	int deep,
	const struct clone_registry *registry)
{
	struct wb_vector frames;
	struct clone_frame initial;
	struct clone_frame child_frame;
	struct clone_frame *frame;
	struct dom_node *child;
	struct dom_node *child_copy;
	struct dom_node *contents;
	struct dom_node *shadow_destination;
	struct dom_node *shadow_first;
	struct dom_element *element;
	int kept;
	int error;

	/* The first frame owns ordinary traversal followed by any separate template contents. */
	wb_vector_init(&frames, sizeof(struct clone_frame));
	initial.source = source;
	initial.copy = copy;
	initial.destination = copy;
	initial.next = source->first_child;
	initial.content_pending = 1;
	initial.shadow_pending = 1;
	initial.registry = registry;

	/* A shallow copy takes only the shadow tree of the node. */
	if (!deep) {
		initial.next = NULL;
		initial.content_pending = 0;
	}

	/* Publishes the first native traversal record before descending into either graph. */
	error = wb_vector_push(&frames, &initial);
	if (error != 0) {
		wb_vector_release(&frames);
		return error;
	}

	/* Linked copies and original participants remain traced even when the C vector reallocates. */
	while (frames.count != 0) {
		frame = wb_vector_at(&frames, frames.count - 1U);
		child = frame->next;

		/* Separate template fragments follow ordinary children once per element. */
		if (child == NULL && frame->content_pending) {
			frame->content_pending = 0;

			/* Other native kinds have no independent content graph. */
			if (frame->source->type == DOM_ELEMENT) {
				element = (struct dom_element *)frame->source;

				/* A lazily absent source fragment represents no content children. */
				if (element->content != NULL) {
					error = bind_template_contents((struct dom_element *)frame->copy, &contents);
					if (error != 0) {
						wb_vector_release(&frames);
						return error;
					}

					/* The copy element traces its newly installed template fragment, whose nodes are passed no registry. */
					frame->destination = contents;
					frame->next = element->content->first_child;
					frame->registry = NULL;
					continue;
				}
			}
		}

		/* The shadow tree of a clonable root follows, once per element. */
		if (child == NULL && frame->shadow_pending) {
			frame->shadow_pending = 0;
			error = clone_shadow(frame->source, frame->copy, &shadow_destination, &shadow_first);
			if (error != 0) {
				wb_vector_release(&frames);
				return error;
			}

			/* The copy's new shadow root is filled from the source's, whose nodes are passed no registry. */
			if (shadow_destination != NULL) {
				frame->destination = shadow_destination;
				frame->next = shadow_first;
				frame->registry = NULL;
				continue;
			}
		}

		/* Exhausted subtrees return to the preceding frame without C recursion. */
		if (child == NULL) {
			wb_vector_pop(&frames);
			continue;
		}

		/* Prepare the following sibling before another frame can move vector storage. */
		frame->next = child->next;
		error = clone_shallow(frame->destination->document, child, pending, frame->registry, &child_copy);
		if (error != 0) {
			wb_vector_release(&frames);
			return error;
		}

		/* The new graph retains this child before any subsequent VM allocation. */
		dom_append_child(frame->destination, child_copy);

		/* Prepares this child's independent ordinary-then-template traversal record. */
		child_frame.source = child;
		child_frame.copy = child_copy;
		child_frame.destination = child_copy;
		child_frame.next = child->first_child;
		child_frame.content_pending = 1;
		child_frame.shadow_pending = 1;
		kept = clone_keeps_null(child);
		child_frame.registry = kept ? &clone_kept_null : frame->registry;

		/* A checked push preserves every remaining subtree across vector growth. */
		error = wb_vector_push(&frames, &child_frame);
		if (error != 0) {
			wb_vector_release(&frames);
			return error;
		}
	}

	/* Release only the native traversal storage; the caller retains the complete copy. */
	wb_vector_release(&frames);

	/* Succeeded: every ordinary and separate content child has been copied in order. */
	return 0;
}

/*
 * Gives the copy of a shadow host a root like the source's when that is
 * clonable.  destination is the new root and first the first child of the
 * source's root; destination stays NULL when there is nothing to copy.
 */
static int
clone_shadow(
	struct dom_node *source,
	struct dom_node *copy,
	struct dom_node **destination,
	struct dom_node **first)
{
	struct dom_element *element;
	struct dom_shadow_root *root;
	struct dom_shadow_root *made;

	/* Only an element with a clonable root has one to copy. */
	*destination = NULL;
	if (source->type != DOM_ELEMENT)
		return 0;
	element = (struct dom_element *)source;
	if (element->shadow_root == NULL)
		return 0;
	root = dom_shadow_of(element->shadow_root);
	if (!root->clonable)
		return 0;

	/* The copy's root, which the copy holds. */
	made = dom_shadow_attach((struct dom_element *)copy, root->closed, root->delegates_focus);
	if (made == NULL)
		return ENOMEM;

	/* The settings go with it; the listeners, the adopted style sheets and the assigned nodes do not. */
	made->clonable = 1;
	made->serializable = root->serializable;
	made->slot_manual = root->slot_manual;
	made->declarative = root->declarative;

	/*
	 * A scoped or null registry of the source's root goes with it.  A global one is the copy's document's global one,
	 * never that document's scoped one, which the new root was given: it is null there.  A template's declarative root
	 * holds none: by the standard its copy would have the null registry, but it is left with its document's global one
	 * here, so that the parts in it work.
	 */
	if ((root->node.flags & DOM_NODE_REGISTRY_OWN) != 0U)
		dom_registry_set(&made->node, root->registry, (root->node.flags & DOM_NODE_REGISTRY_KEEP) != 0U);
	else if ((made->node.document->node.flags & DOM_NODE_REGISTRY_OWN) != 0U)
		dom_registry_set(&made->node, NULL, 0);

	/* Succeeded: the children of the source's root are to be copied into it. */
	*destination = &made->node;
	*first = root->node.first_child;
	return 0;
}

/* Visits the fixed DOM nodes retained while copying a node graph. */
static void
clone_visit(
	struct vm_visitor *visitor,
	void *context)
{
	struct clone_roots *roots;

	/* Every slot holds either NULL or a fixed DOM node. */
	roots = context;
	vm_visit_fixed(visitor, roots->source);
	vm_visit_fixed(visitor, roots->copy);
	vm_visit_fixed(visitor, roots->pending);
}
