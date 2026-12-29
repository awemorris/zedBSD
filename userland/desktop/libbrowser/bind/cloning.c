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
};

static int clone_shallow(struct dom_document *document, struct dom_node *source, struct vm_cell **pending, struct dom_node **created);
static int clone_descendants(struct dom_node *source, struct dom_node *copy, struct vm_cell **pending, int deep);
static int clone_shadow(struct dom_node *source, struct dom_node *copy, struct dom_node **destination, struct dom_node **first);
static void clone_unroot(struct vm_heap *heap, struct vm_cell **roots, unsigned count);

/*
 * Copies a supported node and optionally its complete ordinary and template subtrees.
 * The clonable shadow tree of an element is copied whole, whether the copy is deep or not.
 *
 * The copy is made in the given document: the root there, each descendant in the document of the place it goes
 * (a template's contents are of their own).  The caller receives a native node only after every checked allocation succeeds.
 */
int
bind_clone_node(
	struct vm_realm *realm,
	struct dom_document *document,
	struct dom_node *source,
	int deep,
	struct dom_node **created)
{
	struct dom_node *copy;
	struct dom_element *element;
	struct vm_cell *roots[3];
	unsigned index;
	int descend;
	int error;

	/* Invalid embedding arguments cannot allocate or publish a partial copy. */
	if (realm == NULL ||
	    source == NULL ||
	    created == NULL)
		return EINVAL;

	/* Copies share the source's collector. */
	if (document == NULL || source->document == NULL || source->document->heap != realm->heap || document->heap != realm->heap)
		return EINVAL;

	/* Source, linked copy and pending unlinked copy survive every native allocation. */
	roots[0] = &source->cell;
	roots[1] = NULL;
	roots[2] = NULL;

	/* Registers each stack slot before any shallow node factory may collect. */
	for (index = 0; index < 3U; index++) {
		error = vm_heap_add_root(realm->heap, &roots[index]);
		if (error != 0) {
			clone_unroot(realm->heap, roots, index);
			return error;
		}
	}

	/* The first complete node becomes the strongly traced root of the destination graph. */
	error = clone_shallow(document, source, &roots[2], &copy);
	if (error != 0) {
		clone_unroot(realm->heap, roots, 3);
		return error;
	}

	/* The top copy now traces every child linked during descent. */
	roots[1] = &copy->cell;

	/* A shallow copy still descends into a shadow tree. */
	descend = deep;
	if (!descend && source->type == DOM_ELEMENT) {
		element = (struct dom_element *)source;
		descend = element->shadow_root != NULL;
	}

	/* Iterative descent cannot silently omit a deep suffix or overflow the C call stack. */
	if (descend) {
		error = clone_descendants(source, copy, &roots[2], deep);
		if (error != 0) {
			clone_unroot(realm->heap, roots, 3);
			return error;
		}
	}

	/* Publish only the complete graph while it is still retained by this invocation. */
	*created = copy;
	clone_unroot(realm->heap, roots, 3);

	/* Succeeded: ownership passes to the caller without an intervening allocation. */
	return 0;
}

/* Copies one native node, retaining it before attribute or form-state initialization. */
static int
clone_shallow(
	struct dom_document *document,
	struct dom_node *source,
	struct vm_cell **pending,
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
		*pending = &copy->cell;
		copy_element->namespace_uri = element->namespace_uri;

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
	*pending = &copy->cell;
	*created = copy;

	/* Succeeded: the native node has independently initialized data and control state. */
	return 0;
}

/* Descends complete subtrees with checked frames instead of a recursive depth cutoff. */
static int
clone_descendants(
	struct dom_node *source,
	struct dom_node *copy,
	struct vm_cell **pending,
	int deep)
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
	int error;

	/* The first frame owns ordinary traversal followed by any separate template contents. */
	wb_vector_init(&frames, sizeof(struct clone_frame));
	initial.source = source;
	initial.copy = copy;
	initial.destination = copy;
	initial.next = source->first_child;
	initial.content_pending = 1;
	initial.shadow_pending = 1;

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

					/* The copy element traces its newly installed template fragment. */
					frame->destination = contents;
					frame->next = element->content->first_child;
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

			/* The copy's new shadow root is filled from the source's. */
			if (shadow_destination != NULL) {
				frame->destination = shadow_destination;
				frame->next = shadow_first;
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
		error = clone_shallow(frame->destination->document, child, pending, &child_copy);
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

	/* Succeeded: the children of the source's root are to be copied into it. */
	*destination = &made->node;
	*first = root->node.first_child;
	return 0;
}

/* Releases exactly the temporary graph slots registered by this invocation. */
static void
clone_unroot(
	struct vm_heap *heap,
	struct vm_cell **roots,
	unsigned count)
{
	/* Reverse removal also covers partially registered root arrays. */
	while (count != 0) {
		count--;
		vm_heap_remove_root(heap, &roots[count]);
	}

	/* Succeeded: no temporary graph slot points into this invocation's expired stack. */
	return;
}
