/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The HTML tree builder: the loop that pulls tokens from the tokenizer and
 * hands them to the insertion modes, and the algorithms the modes share
 * (the stack of open elements and its scopes, the list of active
 * formatting elements, inserting nodes with foster parenting, the adoption
 * agency, resetting the insertion mode).
 */

#include "html/parser.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The most iterations of the adoption agency's outer and inner loops. */
#define ADOPTION_OUTER_LIMIT	8
#define ADOPTION_INNER_LIMIT	3

/* The open-element count past which new nodes attach to the current node's parent. */
#define PARSER_DEPTH_LIMIT	512U

static void parser_trace(struct vm_heap *heap, void *context);
static int parser_run(struct vm_cover cover, struct html_parser *p);
static int parser_script_waits(const struct html_parser *p, const struct dom_element *script);
static void parser_run_script(struct vm_cover cover, struct html_parser *p, struct dom_element *script);
static int parser_custom_asked(struct html_parser *p, const struct tb_token *token, int ns, const struct dom_node *parent, struct vm_object **registry);
static int parser_registry_named(const struct tb_token *token);
static void parser_connect_custom(struct vm_cover cover, struct html_parser *p);
static int parser_keep_script_text(struct html_parser *p, struct dom_element *script);
static void parser_dispatch_characters(struct html_parser *p, const struct html_token *raw);
static int parser_text_kind(uint16_t unit);
static int parser_scope_boundary(const struct dom_element *element, int scope);
static int parser_is_implied(const struct dom_element *element, int thorough);
static struct dom_node *parser_insertion_parent(struct html_parser *p, struct dom_element *override, size_t depth, struct dom_node **before);
static void parser_insert_before(struct html_parser *p, struct dom_node *parent, struct dom_node *node, struct dom_node *before);
static void parser_tell_children(struct html_parser *p, struct dom_node *parent, struct dom_node *node, int removed, struct dom_node *previous, struct dom_node *next);
static struct dom_node *parser_template_contents(struct dom_node *parent);
static int parser_script_connected(struct html_parser *p, struct dom_element *script);
static void parser_style_closed(struct html_parser *p, struct dom_element *element);
static void parser_clear_open(struct html_parser *p);
static void parser_set_open(struct html_parser *p, size_t index, struct dom_element *element);
static void parser_insert_open(struct html_parser *p, size_t index, struct dom_element *element);
static void parser_set_formatting(struct html_parser *p, size_t index, struct dom_element *element);
static void parser_insert_formatting(struct html_parser *p, size_t index, struct dom_element *element);
static struct dom_element *parser_clone_element(struct html_parser *p, const struct dom_element *element, const struct dom_node *parent);
static void parser_nomem(struct html_parser *p);
static int parser_note_written(struct html_parser *p, size_t at, size_t length);
static int parser_fragment_state(const struct dom_element *context, int scripting);

/*
 * Makes a parser that builds a whole document.
 *
 * scripting says whether scripting is enabled (it changes how <noscript>
 * parses).  The parser marks what it holds for the document's heap until
 * it is destroyed; the caller keeps the document alive.
 */
int
html_parser_create(
	struct html_parser **parser,
	struct dom_document *document,
	int scripting)
{
	struct html_parser *p;
	int error;

	/* Allocates the parser's record. */
	p = calloc(1, sizeof(*p));
	if (p == NULL)
		return ENOMEM;

	/* Starts in the initial mode with empty stacks. */
	p->document = document;
	p->heap = document->heap;
	p->scripting = scripting;
	p->shadow_roots = 1;
	p->frameset_ok = 1;
	p->mode = TB_INITIAL;
	p->insertion_point = (size_t)-1;
	p->script_line = 1;
	p->script_column = 1;
	p->counted_line = 1;
	html_input_init(&p->input);
	html_tokenizer_init(&p->tokenizer, &p->input);
	wb_vector_init(&p->template_modes, sizeof(int));
	wb_vector_init(&p->open, sizeof(struct dom_element *));
	wb_vector_init(&p->formatting, sizeof(struct tb_formatting));
	wb_units_init(&p->table_text);
	wb_vector_init(&p->written, sizeof(struct tb_written));

	/* Lets the heap see the elements the stacks hold. */
	error = vm_heap_add_tracer(p->heap, parser_trace, p);
	if (error != 0) {
		html_tokenizer_release(&p->tokenizer);
		free(p);
		return error;
	}

	/* Succeeded: the parser is ready for input. */
	*parser = p;
	return 0;
}

/*
 * Makes a parser that builds a fragment in the context of an element (the
 * HTML Standard's HTML fragment parsing algorithm; ws074-p081): the
 * tokenizer starts in the state the context's content is read in, the
 * elements are built in a root html element of the context's document
 * (not inserted in it; html_parser_fragment_root finds it), the insertion
 * mode is the one the context element gives, and the form element pointer
 * is the context's nearest form.  No script runs.
 */
int
html_parser_create_fragment(
	struct html_parser **parser,
	struct dom_element *context,
	int scripting)
{
	struct html_parser *p;
	struct dom_element *root;
	struct dom_node *walk;
	int state;
	int form;
	int error;

	/* A parser of the context's document. */
	error = html_parser_create(&p, context->node.document, scripting);
	if (error != 0)
		return error;
	p->context = context;
	p->shadow_roots = 0;

	/* The tokenizer's state is the one the context's content is read in. */
	state = parser_fragment_state(context, scripting);
	html_tokenizer_set_state(&p->tokenizer, state);

	/*
	 * The tokenizer has seen no start tag: an end tag of the context's name
	 * in its raw text is text (the html5lib fragment cases, and other
	 * browsers).
	 */

	/* The root html element, the only element open. */
	root = tb_create_element_for_tag(p, DOM_TAG_HTML);
	if (root == NULL) {
		html_parser_destroy(p);
		return ENOMEM;
	}

	/* It is the fragment's root and the stack's bottom. */
	p->fragment_root = root;
	tb_push(p, root);

	/* A template context reads in template contents. */
	if (context->ns == DOM_NS_HTML && context->tag == DOM_TAG_TEMPLATE)
		tb_push_template_mode(p, TB_IN_TEMPLATE);

	/* The mode the context gives. */
	tb_reset_insertion_mode(p);

	/* The form element pointer: the context or its nearest ancestor that is a form. */
	for (walk = &context->node; walk != NULL; walk = walk->parent) {
		if (walk->type != DOM_ELEMENT)
			continue;
		form = dom_element_is(walk, DOM_NS_HTML, DOM_TAG_FORM);
		if (form) {
			p->form = (struct dom_element *)walk;
			break;
		}
	}

	/* Succeeded: the parser takes the fragment's text. */
	*parser = p;
	return 0;
}

/*
 * Gives a fragment parser's nodes the custom element registry of place, the
 * node the fragment goes into (NULL: the context), which its root takes and
 * passes on to what is built in it.  A template element's fragment (one not
 * put in its contents, which take none) has the null registry.
 */
void
html_parser_set_registry_place(
	struct html_parser *parser,
	const struct dom_node *place)
{
	int template;

	/* Only a fragment parser has a root. */
	if (parser->fragment_root == NULL)
		return;
	if (place == NULL)
		place = &parser->context->node;

	/* What is read in a template element's own context has the null registry. */
	template = dom_element_is(place, DOM_NS_HTML, DOM_TAG_TEMPLATE);
	if (template) {
		dom_registry_set(&parser->fragment_root->node, NULL, 0);
		return;
	}

	/* The root takes the registry of the place. */
	dom_registry_inherit(&parser->fragment_root->node, place);
}

/*
 * Finds the root html element a fragment parser built the fragment in
 * (its children are the fragment), or NULL for a document's parser.
 */
struct dom_element *
html_parser_fragment_root(
	const struct html_parser *p)
{
	/* The root, kept apart from the stack, which a stopped parse empties. */
	return p->fragment_root;
}

/*
 * Marks the document as one without a browsing context (DOMParser's): the
 * parser gives no control a form that is not around it.
 */
void
html_parser_set_detached(
	struct html_parser *p)
{
	/* Read as each control is inserted. */
	p->detached = 1;
}

/*
 * Sets whether a template with a shadowrootmode becomes a shadow root (the
 * default for a document's parser) or stays a template.
 */
void
html_parser_set_shadow_roots(
	struct html_parser *p,
	int allow)
{
	/* The choice is read when each template opens. */
	p->shadow_roots = allow != 0;
}

/*
 * Marks the input as written by scripts altogether, as the input of a
 * document.open stream is: no line of it belongs to a source.
 */
void
html_parser_set_written(
	struct html_parser *p)
{
	/* Read when each script's text starts. */
	p->all_written = 1;
}

/*
 * Starts a plain text document: whatever the parser is fed from here on is
 * the text of its one pre element, in which no tag (and so no script) is read.
 */
int
html_parser_begin_text(
	struct html_parser *p)
{
	static const char opening[] = "<pre style=\"word-wrap: break-word; white-space: pre-wrap;\">\n";
	uint16_t units[sizeof(opening) - 1U];
	size_t index;
	int error;

	/* The markup is the browser's own, so the page's policy is not asked of its style attribute. */
	p->document->style_admitted = NULL;
	p->document->style_elem_governed = 0;

	/* The element, with the line feed that is dropped after its tag (so that the text's own first one is kept). */
	for (index = 0; index < sizeof(units) / sizeof(units[0]); index++)
		units[index] = (unsigned char)opening[index];
	error = html_parser_feed(p, units, sizeof(units) / sizeof(units[0]));
	if (error != 0)
		return error;

	/* A text has no DOCTYPE to miss, and nothing ends it but its end. */
	p->document->quirks = DOM_NO_QUIRKS;
	html_tokenizer_set_state(&p->tokenizer, HTML_TOKENIZE_PLAINTEXT);

	/* Succeeded: the parser takes the text. */
	return 0;
}

/*
 * Sets what runs each script element when the parser reaches its end tag.
 */
void
html_parser_set_script_hook(
	struct html_parser *p,
	html_script_hook hook,
	void *context)
{
	/* The hook and what it is given. */
	p->script_hook = hook;
	p->script_context = context;
}

/*
 * Sets what starts loading the image of each img element the parser inserts.
 */
void
html_parser_set_image_hook(
	struct html_parser *p,
	html_image_hook hook,
	void *context)
{
	/* The hook and what it is given. */
	p->image_hook = hook;
	p->image_context = context;
}

/*
 * Sets what reads the pragma of each meta element the parser inserts.
 */
void
html_parser_set_meta_hook(
	struct html_parser *p,
	html_meta_hook hook,
	void *context)
{
	/* The hook and what it is given. */
	p->meta_hook = hook;
	p->meta_context = context;
}

/*
 * Sets what updates each style element when the parser closes it.
 */
void
html_parser_set_style_hook(
	struct html_parser *p,
	html_style_hook hook,
	void *context)
{
	/* The hook and what it is given. */
	p->style_hook = hook;
	p->style_context = context;
}

/*
 * Sets what is told of each element the parser closes.
 */
void
html_parser_set_close_hook(
	struct html_parser *p,
	html_close_hook hook,
	void *context)
{
	/* The hook and what it is given. */
	p->close_hook = hook;
	p->close_context = context;
}

/*
 * Tells whether an element is on the stack of open elements.
 */
int
html_parser_is_open(
	const struct html_parser *p,
	const struct dom_element *element)
{
	struct dom_element *open;
	size_t index;

	/* From the current node down, where a recent element is. */
	index = p->open.count;
	while (index != 0) {
		index--;
		open = tb_open_at(p, index);
		if (open == element)
			return 1;
	}

	/* Not open. */
	return 0;
}

/*
 * Marks the parser's input as markup the browser made itself: the style attributes its elements come with are not asked of
 * the document's policy.  What scripts set later, or another parser makes, still is.
 */
void
html_parser_set_own_markup(
	struct html_parser *p)
{
	/* Read where the parser asks about an element's style attribute. */
	p->own_markup = 1;
}

/* Transfers stack tracing to an owner that participates in the GC graph. */
void
html_parser_transfer_ownership(
	struct html_parser *p)
{
	/* A published owner must trace the parser before its independent root disappears. */
	vm_heap_remove_tracer(p->heap, parser_trace, p);

	/* Succeeded: the owner now determines parser reachability. */
	return;
}

/* Marks native parser stacks whenever their managed owner is reachable. */
void
html_parser_trace_owned(
	struct vm_heap *heap,
	struct html_parser *p)
{
	/* Windows without a script-created parser have no parser stack to mark. */
	if (p == NULL)
		return;

	/* Reuses the complete stack traversal of ordinary standalone parsers. */
	parser_trace(heap, p);

	/* Succeeded: every parser-held DOM edge is visible to this collection. */
	return;
}

/*
 * Destroys a parser (the document stays).
 */
void
html_parser_destroy(
	struct html_parser *p)
{
	/* A NULL parser is nothing to destroy. */
	if (p == NULL)
		return;

	/* Stops marking and frees the parser's memory. */
	vm_heap_remove_tracer(p->heap, parser_trace, p);
	html_tokenizer_release(&p->tokenizer);
	html_input_release(&p->input);
	wb_vector_release(&p->template_modes);
	wb_vector_release(&p->open);
	wb_vector_release(&p->formatting);
	wb_units_release(&p->table_text);
	wb_vector_release(&p->written);
	free(p);
}

/*
 * Feeds decoded text to the parser and builds as much of the tree as the
 * text allows.
 */
int
html_parser_feed(
	struct html_parser *p,
	const uint16_t *units,
	size_t length)
{
	int error;

	/* The scripts it runs get no cover from here. */
	error = html_parser_feed_covered(VM_COVER_NONE, p, units, length);
	return error;
}

/* Feeds decoded text as html_parser_feed does, for C code that has a cover (vm/gc.h). */
int
html_parser_feed_covered(
	struct vm_cover cover,
	struct html_parser *p,
	const uint16_t *units,
	size_t length)
{
	int error;

	/* Input given after an abort is thrown away. */
	if (p->aborted)
		return 0;

	/* Appends the text to the input. */
	error = html_input_append(&p->input, units, length);
	if (error != 0)
		return error;

	/* Runs the tokenizer and the tree construction until the input runs out. */
	error = parser_run(cover, p);
	if (error != 0)
		return error;

	/* Succeeded: the tree holds what the text described. */
	return 0;
}

/*
 * Notes that length units a script wrote were inserted into the input at
 * at: the written ranges after it move, and one it falls in grows.
 */
static int
parser_note_written(
	struct html_parser *p,
	size_t at,
	size_t length)
{
	struct tb_written made;
	struct tb_written *range;
	struct tb_written *previous;
	size_t index;
	int inside;
	int error;

	/* The ranges after the point move; one that holds it takes the new text in. */
	inside = 0;
	for (index = p->written_first; index < p->written.count; index++) {
		range = wb_vector_at(&p->written, index);
		if (range->start > at) {
			range->start += length;
			range->end += length;
		} else if (range->end >= at) {
			range->end += length;
			inside = 1;
		}
	}
	if (inside)
		return 0;

	/* A range of its own, kept in order. */
	made.start = at;
	made.end = at + length;
	error = wb_vector_push(&p->written, &made);
	if (error != 0)
		return error;

	/* The new range moves down past those that start after it. */
	for (index = p->written.count - 1U; index > p->written_first; index--) {
		previous = wb_vector_at(&p->written, index - 1U);
		range = wb_vector_at(&p->written, index);
		if (previous->start < range->start)
			break;
		made = *previous;
		*previous = *range;
		*range = made;
	}

	/* Succeeded: the text is not counted as the source's. */
	return 0;
}

/*
 * Inserts script-written text before the current script's input boundary.
 *
 * The unread suffix stays owned while the tokenizer runs the inserted prefix.
 * Partial tokens remain in the tokenizer for the next write or source bytes.
 * The scripts in the text run with the cover (vm/gc.h).
 */
int
html_parser_write_covered(
	struct vm_cover cover,
	struct html_parser *p,
	const uint16_t *units,
	size_t length)
{
	struct wb_units suffix;
	size_t suffix_length;
	int was_closed;
	int restore_error;
	int error;

	/* A failed parser cannot safely expose another input boundary. */
	if (p->failed)
		return ENOMEM;

	/* An aborted parser takes no more text. */
	if (p->aborted)
		return 0;

	/* Only a parser executing a script has a supported insertion point. */
	if (p->insertion_point == (size_t)-1 || p->stopped)
		return ENOTSUP;

	/* Refuses a recursive writer before it consumes the host's C stack. */
	if (p->write_depth >= 32U)
		return ELOOP;

	/* Protects the unread source, which this write must not consume. */
	wb_units_init(&suffix);
	suffix_length = p->input.units.length - p->insertion_point;
	if (suffix_length != 0) {
		error = wb_units_append(&suffix, p->input.units.data + p->insertion_point, suffix_length);
		if (error != 0) {
			p->failed = 1;
			wb_units_release(&suffix);
			return error;
		}
	}

	/* Reserves the inserted text before hiding any original source bytes. */
	error = wb_units_reserve(&p->input.units, length);
	if (error != 0) {
		p->failed = 1;
		wb_units_release(&suffix);
		return error;
	}

	/* Makes only the script's prefix available, with no synthetic EOF. */
	was_closed = p->input.closed;
	p->input.closed = 0;
	p->input.units.length = p->insertion_point;
	error = wb_units_append(&p->input.units, units, length);
	if (error == 0)
		error = parser_note_written(p, p->insertion_point, length);
	if (error == 0) {
		/* Keeps the boundary after partial tokens that await further writes. */
		p->insertion_point = p->input.units.length;
		p->write_depth++;
		error = parser_run(cover, p);
		p->write_depth--;
	}

	/* Restores the source even when parsing the inserted prefix failed. */
	restore_error = wb_units_append(&p->input.units, suffix.data, suffix.length);
	p->input.closed = was_closed;
	wb_units_release(&suffix);
	if (restore_error != 0) {
		p->failed = 1;
		return restore_error;
	}

	/* Propagates a failed insertion instead of claiming a complete parse. */
	if (error != 0) {
		p->failed = 1;
		return error;
	}

	/* Succeeded: the written prefix is parsed and the source is readable again. */
	return 0;
}

/*
 * Notes that a script element ended.  It runs once the token is processed,
 * where no function of the tree construction is left that holds a cell.
 */
void
tb_script_ended(
	struct html_parser *p,
	struct dom_element *script)
{
	/* The token loop runs it (parser_run_script). */
	p->ended_script = script;
}

/*
 * Notes where the text of a script element just inserted starts: the line
 * and column of the input's read position, right after its start tag.
 * The lines are counted from where the last count stopped.
 */
void
tb_script_started(
	struct html_parser *p)
{
	const struct tb_written *range;
	size_t index;
	size_t stop;
	size_t at;
	size_t end;
	int written;

	/* A stream of written text only: each script starts its own lines. */
	if (p->all_written) {
		p->script_line = 1;
		p->script_column = 1;
		return;
	}

	/* The source's line feeds up to the position, past the text scripts wrote. */
	end = p->input.position;
	index = p->written_first;
	written = 0;
	for (at = p->counted; at < end; at++) {
		/* The ranges that end before this unit are behind it. */
		while (index < p->written.count) {
			range = wb_vector_at(&p->written, index);
			if (range->end > at)
				break;
			index++;
		}
		if (index < p->written.count) {
			range = wb_vector_at(&p->written, index);
			if (at >= range->start) {
				/* Up to the range's end, or the position when the range holds it. */
				stop = range->end;
				if (stop >= end) {
					stop = end;
					written = 1;
				}
				p->counted_line_written += stop - at;
				at = stop - 1U;
				continue;
			}
		}
		if (p->input.units.data[at] == 0x0aU) {
			p->counted_line++;
			p->counted_line_start = at + 1U;
			p->counted_line_written = 0;
		}
	}
	if (end > p->counted)
		p->counted = end;

	/* The ranges passed are not looked at again. */
	while (p->written_first < p->written.count) {
		range = wb_vector_at(&p->written, p->written_first);
		if (range->end > p->counted)
			break;
		p->written_first++;
	}
	if (p->written_first == p->written.count) {
		wb_vector_clear(&p->written);
		p->written_first = 0;
	}

	/* A script a script wrote starts its own lines; one of the source is where it stands there. */
	p->script_line = 1;
	p->script_column = 1;
	if (!written) {
		p->script_line = p->counted_line;
		p->script_column = (uint32_t)(end - p->counted_line_start - p->counted_line_written) + 1U;
	}
}

/*
 * Makes the form of the form element pointer the owner of a control or an
 * img element just inserted, when the form is not around it (a form in a
 * table is left empty).  A fragment, a template's contents, a form attribute
 * and a form in another tree give no owner.
 */
void
tb_form_owns(
	struct html_parser *p,
	struct dom_element *element)
{
	struct vm_string *reference;
	struct dom_node *form_tree;
	struct dom_node *tree;
	int image;
	int listed;
	int template_open;

	/* A form element pointer in a document's parser. */
	if (p->form == NULL || p->context != NULL || p->detached || element->ns != DOM_NS_HTML)
		return;

	/* A built-in control, or an img; a custom element takes no form from the parser. */
	listed = dom_form_listed(element);
	if ((element->node.flags & DOM_NODE_FORM_CUSTOM) != 0U)
		listed = 0;
	image = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_IMG);
	if (!listed && !image)
		return;

	/* Template contents have no owner, and a form attribute names its own. */
	template_open = tb_template_on_stack(p);
	if (template_open)
		return;
	reference = NULL;
	if (listed)
		reference = dom_attribute_ascii(element, "form");
	if (reference != NULL)
		return;

	/* A script can have taken the form, or the place the element went, out of the tree. */
	tree = dom_tree_root(&element->node);
	form_tree = dom_tree_root(&p->form->node);
	if (tree != form_tree)
		return;
	dom_form_parser_owns(p->form, element);
}

/*
 * Tells the page of an img element the parser inserted, so that its image
 * starts loading.
 */
void
tb_image_inserted(
	struct html_parser *p,
	struct dom_element *image)
{
	/* An image in a template's contents, or under a node a script took out, is left for a later change. */
	if (p->image_hook == NULL || image == NULL || !parser_script_connected(p, image))
		return;
	if (p->image_hook(p->image_context, image) != 0)
		p->failed = 1;
}

/*
 * Tells the page of a meta element the parser inserted, so that it reads the
 * pragma the element gives.
 */
void
tb_meta_inserted(
	struct html_parser *p,
	struct dom_element *meta)
{
	struct dom_element *open_element;
	size_t index;
	int was_governed;
	int marked;

	/* A meta element in a template's contents, or under a node a script took out, gives nothing. */
	if (p->meta_hook == NULL || meta == NULL || !parser_script_connected(p, meta))
		return;
	was_governed = p->document->style_elem_governed;
	if (p->meta_hook(p->meta_context, meta) != 0)
		p->failed = 1;

	/* Any open <style> element on the stack awaits judgment once a meta introduces a style-elem policy. */
	if (!was_governed && p->document->style_elem_governed && p->open_tags[DOM_TAG_STYLE] != 0U) {
		marked = 0;
		for (index = 0; index < p->open.count; index++) {
			open_element = tb_open_at(p, index);
			if (open_element->tag == DOM_TAG_STYLE) {
				tb_style_opened(p, open_element);
				if ((open_element->node.flags & DOM_NODE_STYLE_PENDING) != 0U) {
					dom_element_reset_style_imports(open_element);
					marked = 1;
				}
			}
		}
		if (marked)
			dom_note_change(&p->document->node, DOM_CHANGE_SHEETS, NULL, NULL);
	}
}

/*
 * Marks a newly inserted parser-created <style> element as pending judgment
 * until it closes when the document is governed by a style-elem policy.
 */
void
tb_style_opened(
	struct html_parser *p,
	struct dom_element *element)
{
	int is_style;
	int connected;

	/* Policy-less documents, fragment parses, and browser-generated markup leave style elements unmarked. */
	if (p->style_hook == NULL || p->own_markup || p->context != NULL || element == NULL)
		return;
	if (!p->document->style_elem_governed)
		return;

	/* Only HTML <style> and exact-case SVG <style> elements are subject to style-elem judgment. */
	is_style = 0;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_STYLE) {
		is_style = 1;
	} else if (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_STYLE) {
		is_style = vm_string_equal_ascii(element->local_name, "style");
	}
	if (!is_style)
		return;

	/* Skips elements inserted into inert template contents or detached subtrees. */
	connected = parser_script_connected(p, element);
	if (!connected)
		return;

	/* Holds the style element out of sheets and CSSOM until parser_style_closed judges its complete text. */
	element->node.flags |= DOM_NODE_STYLE_PENDING;
}

/*
 * Ends the input and finishes the tree.
 */
int
html_parser_finish(
	struct html_parser *p)
{
	int error;

	/* An aborted parse does not take its input's end. */
	if (p->aborted)
		return 0;

	/* Closes the input and runs to end of file. */
	html_input_close(&p->input);
	error = parser_run(VM_COVER_NONE, p);
	if (error != 0)
		return error;

	/* Succeeded: parsing stopped. */
	return 0;
}

/*
 * Aborts the parse (the standard's "abort a parser"): no token is taken any
 * more, the input given later is thrown away, and the stack of open elements
 * is emptied (at once, or when the running parse returns).
 */
void
html_parser_abort(
	struct html_parser *p)
{
	/* Stops the token loop for good. */
	p->stopped = 1;
	p->aborted = 1;

	/* A parse still on the C stack empties the stack when it returns. */
	if (p->run_depth == 0)
		parser_clear_open(p);
}

/*
 * Tells whether the parse was aborted.
 */
int
html_parser_aborted(
	const struct html_parser *p)
{
	/* The flag stays set for the parser's life. */
	return p->aborted;
}

/*
 * Tells whether the parser is still active: neither stopped at the end of
 * its input nor aborted.
 */
int
html_parser_active(
	const struct html_parser *p)
{
	/* Both ways of ending set the stopped flag. */
	return !p->stopped;
}

/*
 * Reports how many parse errors the tokenizer and the tree builder found.
 */
size_t
html_parser_errors(
	const struct html_parser *p)
{
	/* Adds the two counts. */
	return p->error_count + p->tokenizer.error_count;
}

/*
 * Tells whether the parser is running a script it parsed (the standard's
 * script nesting level above zero): only then has it an insertion point.
 */
int
html_parser_running_script(
	const struct html_parser *p)
{
	/* The point is published for the script hook and withdrawn after it. */
	return p->insertion_point != (size_t)-1;
}

/*
 * Stops the token loop at the script whose hook is running, which the parser
 * waits for: the input is kept, and nothing more is parsed until the parser
 * goes on.
 */
void
html_parser_block(
	struct html_parser *p)
{
	/* The loop sees it once the hook returns. */
	p->blocked = 1;
	p->wait_point = (size_t)-1;
}

/*
 * Takes text written while the parser waits for a script by code that is not
 * a script of its own (a timer, a listener): it goes where the parser
 * stopped, after what was written there before, and is parsed when the
 * parser goes on.  Returns 0, ENOTSUP when the parser does not wait, or the
 * write's errno value.
 */
int
html_parser_write_waiting(
	struct vm_cover cover,
	struct html_parser *p,
	const uint16_t *units,
	size_t length)
{
	int error;

	/* Only a parser that waits, with no script of it running. */
	if (!p->blocked || p->insertion_point != (size_t)-1)
		return ENOTSUP;

	/* At the point the wait's earlier writes ended. */
	if (p->wait_point == (size_t)-1)
		p->wait_point = p->input.position;
	p->insertion_point = p->wait_point;
	error = html_parser_write_covered(cover, p, units, length);
	p->wait_point = p->insertion_point;
	p->insertion_point = (size_t)-1;

	/* Succeeded or not: the point is withdrawn. */
	return error;
}

/* Tells whether the parser waits for a script. */
int
html_parser_blocked(
	const struct html_parser *p)
{
	/* Set between the block and the unblock. */
	return p->blocked;
}

/* Tells whether the parser's whole input is written by scripts (a document.open stream). */
int
html_parser_written(
	const struct html_parser *p)
{
	/* Set when the stream's parser is made. */
	return p->all_written;
}

/*
 * Ends the wait just before the script waited for runs: it writes where the
 * parser stopped.
 */
void
html_parser_unblock(
	struct html_parser *p)
{
	/* The text kept since the block is after the point. */
	p->blocked = 0;
	p->insertion_point = p->input.position;
}

/*
 * Parses on after the script waited for ran.  A script it wrote may have
 * stopped the parser again, and then nothing is parsed.
 */
int
html_parser_resume(
	struct html_parser *p)
{
	int error;

	/* The script's insertion point goes with it. */
	p->insertion_point = (size_t)-1;

	/* The input kept while the parser waited is parsed. */
	error = parser_run(VM_COVER_NONE, p);
	if (error != 0)
		return error;

	/* Succeeded: the input is used up or waits for the next script. */
	return 0;
}

/*
 * Processes a token by the rules the standard's dispatcher picks: the
 * insertion mode's, or those for foreign content.
 */
void
tb_process(
	struct html_parser *p,
	const struct tb_token *token)
{
	int foreign;

	/* A stopped parser takes no more tokens. */
	if (p->stopped)
		return;

	/* Picks the rules. */
	foreign = tb_use_foreign_rules(p, token);
	if (foreign) {
		tb_foreign_content(p, token);
		return;
	}

	/* The insertion mode's rules. */
	tb_process_in_mode(p, p->mode, token);
}

/*
 * Processes a token by the rules of an insertion mode (the current one, or
 * another as "using the rules for" asks).
 */
void
tb_process_in_mode(
	struct html_parser *p,
	int mode,
	const struct tb_token *token)
{
	/* Runs the mode's rules. */
	switch (mode) {
	case TB_INITIAL:
		tb_mode_initial(p, token);
		break;
	case TB_BEFORE_HTML:
		tb_mode_before_html(p, token);
		break;
	case TB_BEFORE_HEAD:
		tb_mode_before_head(p, token);
		break;
	case TB_IN_HEAD:
		tb_mode_in_head(p, token);
		break;
	case TB_IN_HEAD_NOSCRIPT:
		tb_mode_in_head_noscript(p, token);
		break;
	case TB_AFTER_HEAD:
		tb_mode_after_head(p, token);
		break;
	case TB_IN_BODY:
		tb_mode_in_body(p, token);
		break;
	case TB_TEXT:
		tb_mode_text(p, token);
		break;
	case TB_IN_TABLE:
		tb_mode_in_table(p, token);
		break;
	case TB_IN_TABLE_TEXT:
		tb_mode_in_table_text(p, token);
		break;
	case TB_IN_CAPTION:
		tb_mode_in_caption(p, token);
		break;
	case TB_IN_COLUMN_GROUP:
		tb_mode_in_column_group(p, token);
		break;
	case TB_IN_TABLE_BODY:
		tb_mode_in_table_body(p, token);
		break;
	case TB_IN_ROW:
		tb_mode_in_row(p, token);
		break;
	case TB_IN_CELL:
		tb_mode_in_cell(p, token);
		break;
	case TB_IN_SELECT:
		tb_mode_in_select(p, token);
		break;
	case TB_IN_SELECT_IN_TABLE:
		tb_mode_in_select_in_table(p, token);
		break;
	case TB_IN_TEMPLATE:
		tb_mode_in_template(p, token);
		break;
	case TB_AFTER_BODY:
		tb_mode_after_body(p, token);
		break;
	case TB_IN_FRAMESET:
		tb_mode_in_frameset(p, token);
		break;
	case TB_AFTER_FRAMESET:
		tb_mode_after_frameset(p, token);
		break;
	case TB_AFTER_AFTER_BODY:
		tb_mode_after_after_body(p, token);
		break;
	case TB_AFTER_AFTER_FRAMESET:
		tb_mode_after_after_frameset(p, token);
		break;
	}
}

/*
 * Counts a parse error of the tree construction.
 */
void
tb_error(
	struct html_parser *p)
{
	/* The tree builder only counts its errors. */
	p->error_count++;
}

/*
 * Finds the current node (the bottom of the stack), or NULL when the stack
 * is empty.
 */
struct dom_element *
tb_current(
	const struct html_parser *p)
{
	/* An empty stack has no current node. */
	if (p->open.count == 0)
		return NULL;

	/* The current node is the last one pushed. */
	return tb_open_at(p, p->open.count - 1U);
}

/*
 * Finds the adjusted current node: the context element when only the root
 * is open in the fragment case, the current node otherwise.
 */
struct dom_element *
tb_adjusted_current(
	const struct html_parser *p)
{
	/* The fragment case with just the root open adjusts to the context element. */
	if (p->context != NULL && p->open.count == 1)
		return p->context;

	/* Otherwise it is the current node. */
	return tb_current(p);
}

/*
 * Finds the element at a place of the stack (0 is the top, the html
 * element).
 */
struct dom_element *
tb_open_at(
	const struct html_parser *p,
	size_t index)
{
	/* Reports the element stored there. */
	return *(struct dom_element **)wb_vector_at(&p->open, index);
}

/*
 * Reports how many elements are open.
 */
size_t
tb_open_count(
	const struct html_parser *p)
{
	/* Reports the stack's size. */
	return p->open.count;
}

/*
 * Pushes an element onto the stack of open elements.
 */
void
tb_push(
	struct html_parser *p,
	struct dom_element *element)
{
	int error;

	assert(element != NULL);
	assert(element->tag < DOM_TAG_COUNT);

	/* Pushes it; running out of memory stops the parse. */
	error = wb_vector_push(&p->open, &element);
	if (error != 0) {
		parser_nomem(p);
		return;
	}

	/* Records the open tag so scope checks skip walking the stack when none is open. */
	p->open_tags[element->tag]++;
}

/*
 * Pops the current node (nothing happens when the stack is empty).
 */
void
tb_pop(
	struct html_parser *p)
{
	struct dom_element *current;

	/* An empty stack has nothing to pop. */
	if (p->open.count == 0)
		return;

	/* Removes the current node from the stack and its per-tag open count. */
	current = tb_current(p);
	assert(current->tag < DOM_TAG_COUNT);
	assert(p->open_tags[current->tag] > 0U);
	p->open_tags[current->tag]--;
	wb_vector_pop(&p->open);

	/* Notifies the host once a document-level style element closes with its text complete. */
	parser_style_closed(p, current);

	/* Tells of the closed element of a whole document's parse. */
	if (p->close_hook != NULL && !p->own_markup && p->context == NULL)
		p->close_hook(p->close_context, current);
}

/*
 * Pops elements until an HTML element with a tag has been popped.
 */
void
tb_pop_until_tag(
	struct html_parser *p,
	int tag)
{
	struct dom_element *element;

	/* Pops, stopping after the element with the tag. */
	while (p->open.count > 0) {
		element = tb_current(p);
		tb_pop(p);
		if (element->ns == DOM_NS_HTML && element->tag == tag)
			return;
	}
}

/*
 * Pops elements until a given element has been popped.
 */
void
tb_pop_until_element(
	struct html_parser *p,
	struct dom_element *element)
{
	struct dom_element *popped;

	/* Pops, stopping after the element. */
	while (p->open.count > 0) {
		popped = tb_current(p);
		tb_pop(p);
		if (popped == element)
			return;
	}
}

/*
 * Removes an element from wherever it is in the stack.
 */
void
tb_remove_open(
	struct html_parser *p,
	struct dom_element *element)
{
	struct dom_element **items;
	size_t index;
	int found;

	/* Finds the element and closes the gap it leaves. */
	found = tb_open_index(p, element, &index);
	if (!found)
		return;

	/* Drops the element from the stack and its per-tag open count. */
	assert(element->tag < DOM_TAG_COUNT);
	assert(p->open_tags[element->tag] > 0U);
	items = p->open.items;
	memmove(&items[index], &items[index + 1U], (p->open.count - index - 1U) * sizeof(*items));
	p->open.count--;
	p->open_tags[element->tag]--;
}

/*
 * Finds the place of an element in the stack; returns 0 when it is not
 * there.
 */
int
tb_open_index(
	const struct html_parser *p,
	const struct dom_element *element,
	size_t *index)
{
	const struct dom_element *candidate;
	size_t position;

	/* Searches from the current node up. */
	position = p->open.count;
	while (position > 0) {
		position--;
		candidate = tb_open_at(p, position);
		if (candidate == element) {
			*index = position;
			return 1;
		}
	}

	/* The element is not open. */
	return 0;
}

/*
 * Tells whether the current node is an HTML element with a tag.
 */
int
tb_current_is(
	const struct html_parser *p,
	int tag)
{
	struct dom_element *current;
	int matches;

	/* Compares the current node, if any. */
	current = tb_current(p);
	if (current == NULL)
		return 0;
	matches = dom_element_is(&current->node, DOM_NS_HTML, tag);

	/* Reports the answer. */
	return matches;
}

/*
 * Tells whether the stack has an HTML element with a tag in a scope.
 */
int
tb_in_scope(
	const struct html_parser *p,
	int tag,
	int scope)
{
	struct dom_element *element;
	size_t index;
	int boundary;

	/* A tag number outside the known range cannot be on the stack. */
	if (tag < 0 || tag >= DOM_TAG_COUNT)
		return 0;

	/* Skips the walk when no open element carries the tag in any namespace. */
	if (p->open_tags[tag] == 0U)
		return 0;

	/* Walks from the current node up until the element or a boundary of the scope. */
	index = p->open.count;
	while (index > 0) {
		index--;
		element = tb_open_at(p, index);
		if (element->ns == DOM_NS_HTML && element->tag == tag)
			return 1;

		/* A boundary of the scope ends the search. */
		boundary = parser_scope_boundary(element, scope);
		if (boundary)
			return 0;
	}

	/* The html element is always a boundary, so this is not reached. */
	return 0;
}

/*
 * Tells whether the stack has a given element in a scope.
 */
int
tb_element_in_scope(
	const struct html_parser *p,
	const struct dom_element *target,
	int scope)
{
	struct dom_element *element;
	size_t index;
	int boundary;

	/* Walks from the current node up until the element or a boundary. */
	index = p->open.count;
	while (index > 0) {
		index--;
		element = tb_open_at(p, index);
		if (element == target)
			return 1;

		/* A boundary of the scope ends the search. */
		boundary = parser_scope_boundary(element, scope);
		if (boundary)
			return 0;
	}

	/* The element is not in scope. */
	return 0;
}

/*
 * Tells whether a template element is open.
 */
int
tb_template_on_stack(
	const struct html_parser *p)
{
	int is_element;
	size_t index;

	/* Looks at every open element. */
	for (index = 0; index < p->open.count; index++) {
		/* A template anywhere answers yes. */
		is_element = dom_element_is(&tb_open_at(p, index)->node, DOM_NS_HTML, DOM_TAG_TEMPLATE);
		if (is_element)
			return 1;
	}

	/* No template is open. */
	return 0;
}

/*
 * Tells whether the parser builds template contents, for the form element
 * pointer: a template is open, or a fragment's context is a template (the
 * context is not on the stack, but its contents are what is built;
 * ws074-p081, as the html5lib fragment cases have it).
 */
int
tb_template_contents(
	const struct html_parser *p)
{
	int open;
	int context_template;

	/* A template on the stack. */
	open = tb_template_on_stack(p);
	if (open)
		return 1;

	/* A fragment built in a template. */
	if (p->context == NULL)
		return 0;
	context_template = dom_element_is(&p->context->node, DOM_NS_HTML, DOM_TAG_TEMPLATE);
	if (context_template)
		return 1;

	/* Succeeded: no template contents are built. */
	return 0;
}

/*
 * Tells whether an element is in the standard's special category.
 */
int
tb_is_special(
	const struct dom_element *element)
{
	/* MathML's text elements and annotation-xml are special. */
	if (element->ns == DOM_NS_MATHML) {
		switch (element->tag) {
		case DOM_TAG_MI:
		case DOM_TAG_MO:
		case DOM_TAG_MN:
		case DOM_TAG_MS:
		case DOM_TAG_MTEXT:
		case DOM_TAG_ANNOTATION_XML:
			return 1;
		default:
			return 0;
		}
	}

	/* SVG's foreignObject, desc and title are special. */
	if (element->ns == DOM_NS_SVG) {
		switch (element->tag) {
		case DOM_TAG_FOREIGNOBJECT:
		case DOM_TAG_DESC:
		case DOM_TAG_TITLE:
			return 1;
		default:
			return 0;
		}
	}

	/* Only HTML elements are left. */
	if (element->ns != DOM_NS_HTML)
		return 0;

	/* The HTML elements the standard lists. */
	switch (element->tag) {
	case DOM_TAG_ADDRESS:
	case DOM_TAG_APPLET:
	case DOM_TAG_AREA:
	case DOM_TAG_ARTICLE:
	case DOM_TAG_ASIDE:
	case DOM_TAG_BASE:
	case DOM_TAG_BASEFONT:
	case DOM_TAG_BGSOUND:
	case DOM_TAG_BLOCKQUOTE:
	case DOM_TAG_BODY:
	case DOM_TAG_BR:
	case DOM_TAG_BUTTON:
	case DOM_TAG_CAPTION:
	case DOM_TAG_CENTER:
	case DOM_TAG_COL:
	case DOM_TAG_COLGROUP:
	case DOM_TAG_DD:
	case DOM_TAG_DETAILS:
	case DOM_TAG_DIR:
	case DOM_TAG_DIV:
	case DOM_TAG_DL:
	case DOM_TAG_DT:
	case DOM_TAG_EMBED:
	case DOM_TAG_FIELDSET:
	case DOM_TAG_FIGCAPTION:
	case DOM_TAG_FIGURE:
	case DOM_TAG_FOOTER:
	case DOM_TAG_FORM:
	case DOM_TAG_FRAME:
	case DOM_TAG_FRAMESET:
	case DOM_TAG_H1:
	case DOM_TAG_H2:
	case DOM_TAG_H3:
	case DOM_TAG_H4:
	case DOM_TAG_H5:
	case DOM_TAG_H6:
	case DOM_TAG_HEAD:
	case DOM_TAG_HEADER:
	case DOM_TAG_HGROUP:
	case DOM_TAG_HR:
	case DOM_TAG_HTML:
	case DOM_TAG_IFRAME:
	case DOM_TAG_IMG:
	case DOM_TAG_INPUT:
	case DOM_TAG_KEYGEN:
	case DOM_TAG_LI:
	case DOM_TAG_LINK:
	case DOM_TAG_LISTING:
	case DOM_TAG_MAIN:
	case DOM_TAG_MARQUEE:
	case DOM_TAG_MENU:
	case DOM_TAG_META:
	case DOM_TAG_NAV:
	case DOM_TAG_NOEMBED:
	case DOM_TAG_NOFRAMES:
	case DOM_TAG_NOSCRIPT:
	case DOM_TAG_OBJECT:
	case DOM_TAG_OL:
	case DOM_TAG_P:
	case DOM_TAG_PARAM:
	case DOM_TAG_PLAINTEXT:
	case DOM_TAG_PRE:
	case DOM_TAG_SCRIPT:
	case DOM_TAG_SEARCH:
	case DOM_TAG_SECTION:
	case DOM_TAG_SELECT:
	case DOM_TAG_SOURCE:
	case DOM_TAG_STYLE:
	case DOM_TAG_SUMMARY:
	case DOM_TAG_TABLE:
	case DOM_TAG_TBODY:
	case DOM_TAG_TD:
	case DOM_TAG_TEMPLATE:
	case DOM_TAG_TEXTAREA:
	case DOM_TAG_TFOOT:
	case DOM_TAG_TH:
	case DOM_TAG_THEAD:
	case DOM_TAG_TITLE:
	case DOM_TAG_TR:
	case DOM_TAG_TRACK:
	case DOM_TAG_UL:
	case DOM_TAG_WBR:
	case DOM_TAG_XMP:
		return 1;
	default:
		return 0;
	}
}

/*
 * Pops the elements whose end tags are implied (dd, dt, li, optgroup,
 * option, p, rb, rp, rt, rtc), except one with the tag except (or none when
 * except is DOM_TAG_UNKNOWN).
 */
void
tb_generate_implied_end_tags(
	struct html_parser *p,
	int except)
{
	struct dom_element *current;
	int implied;

	/* Pops while the current node's end tag is implied. */
	for (;;) {
		current = tb_current(p);
		if (current == NULL)
			return;
		implied = parser_is_implied(current, 0);
		if (!implied)
			return;
		if (except != DOM_TAG_UNKNOWN && current->tag == except)
			return;

		/* The element is closed. */
		tb_pop(p);
	}
}

/*
 * Pops the elements whose end tags are implied thoroughly (the table
 * elements as well).
 */
void
tb_generate_all_implied_end_tags(
	struct html_parser *p)
{
	struct dom_element *current;
	int implied;

	/* Pops while the current node's end tag is implied. */
	for (;;) {
		current = tb_current(p);
		if (current == NULL)
			return;
		implied = parser_is_implied(current, 1);
		if (!implied)
			return;

		/* The element is closed. */
		tb_pop(p);
	}
}

/*
 * Closes a p element: implied end tags but p's, then pops up to the p.
 */
void
tb_close_p(
	struct html_parser *p)
{
	int is_p;

	/* Generates the implied end tags except p's. */
	tb_generate_implied_end_tags(p, DOM_TAG_P);

	/* A current node other than the p is an error. */
	is_p = tb_current_is(p, DOM_TAG_P);
	if (!is_p)
		tb_error(p);

	/* Pops up to and including the p. */
	tb_pop_until_tag(p, DOM_TAG_P);
}

/*
 * Creates an element for a tag token in a namespace, with the token's
 * attributes (not foreign-adjusted; foreign.c adjusts its own).
 */
struct dom_element *
tb_create_element(
	struct html_parser *p,
	const struct tb_token *token,
	int ns)
{
	const struct html_token_attribute *attribute;
	struct dom_element *element;
	struct vm_string *local_name;
	struct vm_string *name;
	struct vm_string *value;
	struct vm_cell *element_root;
	struct vm_object *registry;
	struct dom_node *parent;
	size_t index;
	int custom;
	int error;

	/* A tag the parser made itself has only its tag number. */
	if (token->raw == NULL) {
		element = tb_create_element_for_tag(p, token->tag);
		return element;
	}

	/* Names the element after the token. */
	local_name = vm_atom_from_units(p->heap, token->raw->name.data, token->raw->name.length);
	if (local_name == NULL) {
		parser_nomem(p);
		return NULL;
	}

	/* The node the element goes under, which gives it its document and its custom element registry. */
	parent = tb_intended_parent(p);

	/* A custom element of the page's own parser is built by its definition at once, before its attributes are put on. */
	element = NULL;
	element_root = NULL;
	registry = NULL;
	custom = parser_custom_asked(p, token, ns, parent, &registry);
	if (custom) {
		error = p->document->custom_parsed(p->cover, p->document, DOM_CUSTOM_PARSE_MAKE, local_name, registry, &element);
		if (error != 0) {
			parser_nomem(p);
			return NULL;
		}
		custom = element != NULL;

		/* The element the constructor made may be held by nothing else, so it is a root before anything more is allocated. */
		if (element != NULL) {
			element_root = &element->node.cell;
			error = vm_heap_add_root(p->heap, &element_root);
			if (error != 0) {
				parser_nomem(p);
				return NULL;
			}
		}

		/* Its microtasks and constructor ran, so the place and the name are taken anew. */
		parent = tb_intended_parent(p);
		local_name = vm_atom_from_units(p->heap, token->raw->name.data, token->raw->name.length);
		if (local_name == NULL) {
			parser_nomem(p);
			if (element_root != NULL)
				vm_heap_remove_root(p->heap, &element_root);
			return NULL;
		}
	}

	/* Makes the element, of the document of the place it goes (a template's contents are of their own), with its registry. */
	if (element == NULL) {
		element = dom_element_create(parent->document, ns, local_name, NULL);
		if (element != NULL)
			tb_element_registry(element, parent, token);
	}
	if (element == NULL) {
		parser_nomem(p);
		return NULL;
	}
	if (p->context == NULL)
		element->node.flags |= DOM_NODE_PARSER_CREATED;

	/* The element is detached while its attributes and contents are allocated. */
	if (element_root == NULL) {
		element_root = &element->node.cell;
		error = vm_heap_add_root(p->heap, &element_root);
		if (error != 0) {
			parser_nomem(p);
			return NULL;
		}
	}

	/* Keeps the detached element alive while allocating its attribute values. */
	for (index = 0; index < token->raw->attribute_count; index++) {
		attribute = &token->raw->attributes[index];
		if (attribute->dropped)
			continue;

		/* Interns the name and makes the value. */
		name = vm_atom_from_units(p->heap, attribute->name.data, attribute->name.length);
		if (name == NULL) {
			parser_nomem(p);
			goto cleanup;
		}

		/* Makes the fixed value string for DOM attribute storage. */
		value = vm_string_fixed_units(p->heap, attribute->value.data, attribute->value.length);
		if (value == NULL) {
			parser_nomem(p);
			goto cleanup;
		}

		/* Adds the attribute (the tokenizer dropped the repeated names). */
		error = dom_element_add_attribute(element, DOM_NS_NONE, NULL, name, value);
		if (error != 0) {
			parser_nomem(p);
			goto cleanup;
		}
	}

	/* A template gets its contents, a fragment of its own. */
	if (ns == DOM_NS_HTML && element->tag == DOM_TAG_TEMPLATE) {
		element->content = dom_template_content_create(element);
		if (element->content == NULL)
			parser_nomem(p);
		dom_node_barrier(&element->node, element->content);
	}

	/* A details element made open tells of it (its toggle), as one opened later does. */
	for (index = 0; ns == DOM_NS_HTML && element->tag == DOM_TAG_DETAILS && index < element->attribute_count; index++) {
		if (!vm_string_equal_ascii(element->attributes[index].name, "open"))
			continue;
		error = dom_element_attribute_made(element, &element->attributes[index]);
		if (error != 0)
			parser_nomem(p);
		break;
	}

	/* The document's policy is asked of the style attribute, now that every attribute is on, but of none of the browser's own. */
	error = 0;
	if (!p->own_markup)
		error = dom_element_style_made(element);
	if (error != 0)
		parser_nomem(p);

	/* A custom element's definition hears of the attributes while the element is still out of the tree. */
	if (custom && element->attribute_count != 0U) {
		error = p->document->custom_parsed(p->cover, p->document, DOM_CUSTOM_PARSE_ATTRIBUTES, NULL, NULL, &element);
		if (error != 0)
			parser_nomem(p);
	}
	if (custom)
		p->custom = element;

cleanup:
	/* The caller takes the detached element; an attempted parse failure stays recorded. */
	vm_heap_remove_root(p->heap, &element_root);

	/* Succeeded: the element is detached. */
	return element;
}

/*
 * Creates an HTML element with a tag number and no attributes.
 */
struct dom_element *
tb_create_element_for_tag(
	struct html_parser *p,
	int tag)
{
	struct dom_element *element;
	struct vm_string *local_name;
	struct vm_cell *element_root;
	struct dom_node *parent;
	int error;

	/* Interns the tag's name. */
	local_name = vm_atom_from_ascii(p->heap, dom_tag_name(tag));
	if (local_name == NULL) {
		parser_nomem(p);
		return NULL;
	}

	/* Makes the element, of the document of the place it goes, with that place's registry. */
	parent = tb_intended_parent(p);
	element = dom_element_create(parent->document, DOM_NS_HTML, local_name, NULL);
	if (element == NULL) {
		parser_nomem(p);
		return NULL;
	}
	tb_element_registry(element, parent, NULL);
	if (p->context == NULL)
		element->node.flags |= DOM_NODE_PARSER_CREATED;

	/* The element stays live until its template fragment has been allocated. */
	element_root = &element->node.cell;
	error = vm_heap_add_root(p->heap, &element_root);
	if (error != 0) {
		parser_nomem(p);
		return NULL;
	}

	/* A template gets its contents while its detached element remains live. */
	if (tag == DOM_TAG_TEMPLATE) {
		element->content = dom_template_content_create(element);
		if (element->content == NULL)
			parser_nomem(p);
		dom_node_barrier(&element->node, element->content);
	}

	/* The caller takes the detached element. */
	vm_heap_remove_root(p->heap, &element_root);

	/* Succeeded: the element is detached. */
	return element;
}

/*
 * Inserts an element for a tag token at the appropriate place and pushes
 * it (the standard's "insert an HTML element", or a foreign one).
 */
struct dom_element *
tb_insert_element(
	struct html_parser *p,
	const struct tb_token *token,
	int ns)
{
	struct dom_element *element;
	int is_void;
	int stays_open;

	/* Creates the element. */
	element = tb_create_element(p, token, ns);
	if (element == NULL)
		return NULL;

	/* Void elements pop right after insertion, so only non-void elements count toward staying open. */
	is_void = dom_element_is_void(element);
	stays_open = 1;
	if (is_void)
		stays_open = 0;

	/* Inserts it and makes it the current node. */
	tb_insert_node(p, &element->node, NULL, stays_open);
	tb_form_owns(p, element);
	tb_style_opened(p, element);
	tb_push(p, element);

	/* An open details closes when another of its name group is open already. */
	if (ns == DOM_NS_HTML && element->tag == DOM_TAG_DETAILS && dom_details_exclusive(element, 0) != 0)
		parser_nomem(p);

	/* Succeeded: the element is the current node. */
	return element;
}

/*
 * Inserts an HTML element for a tag the parser makes itself (an implied
 * <html>, <head>, <body>, <tbody>...).
 */
struct dom_element *
tb_insert_html_tag(
	struct html_parser *p,
	int tag)
{
	struct tb_token token;
	struct dom_element *element;

	/* A tag token without a raw token stands for the bare tag. */
	memset(&token, 0, sizeof(token));
	token.type = HTML_TOKEN_START_TAG;
	token.tag = tag;
	element = tb_insert_element(p, &token, DOM_NS_HTML);

	/* Reports the element (NULL when memory ran out). */
	return element;
}

/*
 * Inserts a node at the appropriate place for inserting a node, with an
 * optional override target, applying foster parenting and the tree depth
 * limit (stays_open is nonzero when the node remains on the open stack).
 */
void
tb_insert_node(
	struct html_parser *p,
	struct dom_node *node,
	struct dom_element *override,
	int stays_open)
{
	struct dom_node *parent;
	struct dom_node *before;
	size_t depth;

	/* Counts the open elements including this node when it will stay open. */
	depth = p->open.count;
	if (stays_open)
		depth++;

	/* Finds the place and inserts there. */
	parent = parser_insertion_parent(p, override, depth, &before);
	if (parent == NULL)
		return;

	/* Links the node at the resolved position. */
	parser_insert_before(p, parent, node, before);
}

/*
 * Appends a node as the last child of parent (the root element or the
 * doctype of the document).
 */
void
tb_append(
	struct html_parser *p,
	struct dom_node *parent,
	struct dom_node *node)
{
	/* Links the node at the end. */
	parser_insert_before(p, parent, node, NULL);
}

/*
 * Takes a node out of its parent.
 */
void
tb_detach(
	struct html_parser *p,
	struct dom_node *node)
{
	struct dom_node *parent;
	struct dom_node *previous;
	struct dom_node *next;

	/* A node that has no parent is already out. */
	parent = node->parent;
	if (parent == NULL)
		return;

	/* Unlinks the node, remembering where it was for the observers. */
	previous = node->previous;
	next = node->next;
	dom_remove(node);
	parser_tell_children(p, parent, node, 1, previous, next);
}

/*
 * Inserts characters at the appropriate place, joining a text node that
 * is already there.
 */
void
tb_insert_characters(
	struct html_parser *p,
	const uint16_t *text,
	size_t length)
{
	struct dom_node *parent;
	struct dom_node *before;
	struct dom_node *previous;
	struct dom_node *node;
	int error;

	/* Nothing to insert is nothing to do. */
	if (length == 0)
		return;

	/* Finds the place; text never lifts above the current node, and a document takes no text. */
	parent = parser_insertion_parent(p, NULL, 0, &before);
	if (parent == NULL || parent->type == DOM_DOCUMENT)
		return;

	/* Text right before the place grows. */
	previous = parent->last_child;
	if (before != NULL)
		previous = before->previous;
	if (previous != NULL && previous->type == DOM_TEXT) {
		error = dom_text_append(previous, text, length);
		if (error != 0)
			parser_nomem(p);
		return;
	}

	/* Otherwise a new text node goes there. */
	node = dom_text_create(parent->document, text, length);
	if (node == NULL) {
		parser_nomem(p);
		return;
	}

	/* Puts the new text node at the place. */
	parser_insert_before(p, parent, node, before);
}

/*
 * Inserts a comment: as the last child of parent when given, at the
 * appropriate place otherwise.
 */
void
tb_insert_comment(
	struct html_parser *p,
	const struct tb_token *token,
	struct dom_node *parent)
{
	struct dom_node *comment;

	/* Makes the comment node. */
	comment = dom_comment_create(parent != NULL ? parent->document : tb_intended_document(p), token->raw->data.data, token->raw->data.length);
	if (comment == NULL) {
		parser_nomem(p);
		return;
	}

	/* Puts it where it goes; a comment never stays on the open stack. */
	if (parent != NULL) {
		parser_insert_before(p, parent, comment, NULL);
	} else {
		tb_insert_node(p, comment, NULL, 0);
	}
}

/*
 * Adds to an element the token's attributes it does not have yet (for a
 * second <html> or <body> start tag).
 */
void
tb_add_missing_attributes(
	struct html_parser *p,
	struct dom_element *element,
	const struct tb_token *token)
{
	const struct html_token_attribute *attribute;
	struct dom_attribute *existing;
	struct vm_string *name;
	struct vm_string *value;
	size_t index;
	int styled;
	int is_style;
	int connected;
	int error;

	/* A tag the parser made has no attributes. */
	if (token->raw == NULL)
		return;

	/* Adds each attribute the element lacks. */
	styled = 0;
	for (index = 0; index < token->raw->attribute_count; index++) {
		attribute = &token->raw->attributes[index];
		if (attribute->dropped)
			continue;

		/* Skips a name the element already has. */
		name = vm_atom_from_units(p->heap, attribute->name.data, attribute->name.length);
		if (name == NULL) {
			parser_nomem(p);
			return;
		}

		/* Looks for the name on the element. */
		existing = dom_element_find_attribute(element, DOM_NS_NONE, name);
		if (existing != NULL)
			continue;

		/* Makes the fixed value string for DOM attribute storage. */
		value = vm_string_fixed_units(p->heap, attribute->value.data, attribute->value.length);
		if (value == NULL) {
			parser_nomem(p);
			return;
		}

		/* Adds the attribute. */
		error = dom_element_add_attribute(element, DOM_NS_NONE, NULL, name, value);
		if (error != 0) {
			parser_nomem(p);
			return;
		}

		/* A style attribute the element did not have is one to ask the policy about. */
		is_style = vm_string_equal_ascii(name, "style");
		if (is_style)
			styled = 1;

		/* The page's watchers of an element already in the tree hear of the new attribute. */
		connected = p->context == NULL && p->document->attribute_changed != NULL && dom_is_connected(&element->node);
		if (connected) {
			error = p->document->attribute_changed(p->document, element, name, DOM_NS_NONE, NULL, NULL);
			if (error != 0) {
				parser_nomem(p);
				return;
			}
		}
	}

	/* Asks the document's policy about a style attribute this tag gave; one the element had is not asked again. */
	if (styled && !p->own_markup) {
		error = dom_element_style_made(element);
		if (error != 0)
			parser_nomem(p);
	}
}

/*
 * Finds a token's attribute by its (lower case ASCII) name.
 */
const struct html_token_attribute *
tb_token_attribute(
	const struct tb_token *token,
	const char *name)
{
	const struct html_token_attribute *attribute;
	size_t index;
	int same;

	/* A tag the parser made has none. */
	if (token->raw == NULL)
		return NULL;

	/* Compares each kept attribute's name. */
	for (index = 0; index < token->raw->attribute_count; index++) {
		attribute = &token->raw->attributes[index];
		if (attribute->dropped)
			continue;

		/* The first with the name is the attribute. */
		same = tb_units_equal_ascii(attribute->name.data, attribute->name.length, name, 0);
		if (same)
			return attribute;
	}

	/* The token has no such attribute. */
	return NULL;
}

/*
 * Pushes an element onto the list of active formatting elements, keeping
 * at most three equal ones after the last marker (the Noah's Ark clause).
 */
void
tb_push_formatting(
	struct html_parser *p,
	struct dom_element *element)
{
	struct tb_formatting *entries;
	struct tb_formatting entry;
	const struct dom_element *other;
	const struct dom_attribute *found;
	const struct dom_attribute *wanted;
	int value_same;
	size_t index;
	size_t earliest;
	size_t attribute;
	int equal_count;
	int same;
	int error;

	/* Counts the equal elements after the last marker, remembering the earliest. */
	entries = p->formatting.items;
	equal_count = 0;
	earliest = 0;
	index = p->formatting.count;
	while (index > 0) {
		index--;
		other = entries[index].element;
		if (other == NULL)
			break;

		/* Equal means the same name, namespace and attributes. */
		if (other->local_name != element->local_name || other->ns != element->ns)
			continue;
		if (other->attribute_count != element->attribute_count)
			continue;
		same = 1;
		for (attribute = 0; attribute < element->attribute_count; attribute++) {
			/* Every attribute must be on the other element with the same value (looked for where it is on this one first). */
			wanted = &element->attributes[attribute];
			found = &other->attributes[attribute];
			if (found->name != wanted->name || found->ns != wanted->ns || wanted->ns == DOM_NS_OTHER)
				found = dom_element_find_attribute(other, wanted->ns, wanted->name);
			if (found == NULL) {
				same = 0;
				break;
			}

			/* The values must be equal too. */
			value_same = vm_string_equal(found->value, wanted->value);
			if (!value_same) {
				same = 0;
				break;
			}
		}

		/* Only an equal element counts. */
		if (!same)
			continue;

		/* One more equal element; the earliest so far moves up. */
		equal_count++;
		earliest = index;
	}

	/* A fourth equal element pushes out the earliest. */
	if (equal_count >= 3) {
		memmove(&entries[earliest], &entries[earliest + 1U], (p->formatting.count - earliest - 1U) * sizeof(*entries));
		p->formatting.count--;
	}

	/* Adds the element at the end. */
	entry.element = element;
	error = wb_vector_push(&p->formatting, &entry);
	if (error != 0)
		parser_nomem(p);
}

/*
 * Pushes a marker onto the list of active formatting elements.
 */
void
tb_push_marker(
	struct html_parser *p)
{
	struct tb_formatting entry;
	int error;

	/* A marker is an entry without an element. */
	entry.element = NULL;
	error = wb_vector_push(&p->formatting, &entry);
	if (error != 0)
		parser_nomem(p);
}

/*
 * Clears the list of active formatting elements up to the last marker.
 */
void
tb_clear_formatting_to_marker(
	struct html_parser *p)
{
	struct tb_formatting *entries;
	struct dom_element *element;

	/* Removes entries until a marker has been removed. */
	entries = p->formatting.items;
	while (p->formatting.count > 0) {
		element = entries[p->formatting.count - 1U].element;
		p->formatting.count--;
		if (element == NULL)
			return;
	}
}

/*
 * Reconstructs the active formatting elements: reopens the formatting
 * elements after the last marker that were closed.
 */
void
tb_reconstruct_formatting(
	struct html_parser *p)
{
	struct tb_formatting *entries;
	struct dom_element *clone;
	size_t index;
	size_t unused;
	int open;
	int kept;

	/* Nothing to do for an empty list, or when the last entry is a marker or open. */
	if (p->formatting.count == 0)
		return;
	entries = p->formatting.items;
	index = p->formatting.count - 1U;
	if (entries[index].element == NULL)
		return;
	open = tb_open_index(p, entries[index].element, &unused);
	if (open)
		return;

	/* Rewinds to the entry after the last marker or open element. */
	while (index > 0) {
		if (entries[index - 1U].element == NULL)
			break;
		open = tb_open_index(p, entries[index - 1U].element, &unused);
		if (open)
			break;
		index--;
	}

	/* Advances, reopening each entry as a new element that replaces it. */
	for (; index < p->formatting.count; index++) {
		kept = (entries[index].element->node.flags & DOM_NODE_REGISTRY_KEEP) != 0U;
		clone = parser_clone_element(p, entries[index].element, NULL);
		if (clone == NULL)
			return;
		tb_insert_node(p, &clone->node, NULL, 1);

		/* The place it went to gives it its custom element registry. */
		if (clone->node.parent != NULL)
			dom_registry_parsed(clone, clone->node.parent, kept);
		tb_push(p, clone);
		entries = p->formatting.items;
		entries[index].element = clone;
	}
}

/*
 * Removes an element from the list of active formatting elements.
 */
void
tb_remove_formatting(
	struct html_parser *p,
	const struct dom_element *element)
{
	struct tb_formatting *entries;
	size_t index;
	int found;

	/* Finds the element and closes the gap. */
	found = tb_formatting_index(p, element, &index);
	if (!found)
		return;
	entries = p->formatting.items;
	memmove(&entries[index], &entries[index + 1U], (p->formatting.count - index - 1U) * sizeof(*entries));
	p->formatting.count--;
}

/*
 * Finds the place of an element in the list of active formatting
 * elements; returns 0 when it is not there.
 */
int
tb_formatting_index(
	const struct html_parser *p,
	const struct dom_element *element,
	size_t *index)
{
	const struct tb_formatting *entries;
	size_t position;

	/* Searches from the end. */
	entries = p->formatting.items;
	position = p->formatting.count;
	while (position > 0) {
		position--;
		if (entries[position].element == element) {
			*index = position;
			return 1;
		}
	}

	/* The element is not in the list. */
	return 0;
}

/*
 * Finds the last HTML element with a tag after the last marker of the list
 * of active formatting elements, or NULL.
 */
struct dom_element *
tb_formatting_after_marker(
	const struct html_parser *p,
	int tag)
{
	int is_element;
	const struct tb_formatting *entries;
	size_t position;

	/* Searches back to the last marker. */
	entries = p->formatting.items;
	position = p->formatting.count;
	while (position > 0) {
		position--;
		if (entries[position].element == NULL)
			return NULL;
		is_element = dom_element_is(&entries[position].element->node, DOM_NS_HTML, tag);
		if (is_element)
			return entries[position].element;
	}

	/* No such element. */
	return NULL;
}

/*
 * Runs the adoption agency algorithm for an end tag (or a start tag that
 * closes an open one).
 *
 * Returns 1 when the token must be handled as "any other end tag" instead.
 */
int
tb_adoption_agency(
	struct html_parser *p,
	const struct tb_token *token)
{
	struct dom_element *formatting_element;
	struct dom_element *furthest_block;
	struct dom_element *common_ancestor;
	struct dom_element *node;
	struct dom_element *last_node;
	struct dom_element *clone;
	struct dom_element *current;
	struct dom_node *child;
	size_t formatting_open;
	size_t node_index;
	size_t bookmark;
	size_t list_index;
	size_t index;
	int outer;
	int inner;
	int found;
	int in_list;
	int is_element;

	/* The current node with the tag and not in the list is simply popped. */
	current = tb_current(p);
	is_element = 0;
	if (current != NULL)
		is_element = dom_element_is(&current->node, DOM_NS_HTML, token->tag);
	if (is_element) {
		found = tb_formatting_index(p, current, &list_index);
		if (!found) {
			tb_pop(p);
			return 0;
		}
	}

	/* The outer loop runs at most eight times. */
	for (outer = 0; outer < ADOPTION_OUTER_LIMIT; outer++) {
		/* The formatting element is the last with the tag after the last marker. */
		formatting_element = tb_formatting_after_marker(p, token->tag);
		if (formatting_element == NULL)
			return 1;

		/* It must be open, and in scope. */
		found = tb_open_index(p, formatting_element, &formatting_open);
		if (!found) {
			tb_error(p);
			tb_remove_formatting(p, formatting_element);
			return 0;
		}

		/* And in scope. */
		found = tb_element_in_scope(p, formatting_element, TB_SCOPE_DEFAULT);
		if (!found) {
			tb_error(p);
			return 0;
		}

		/* It should be the current node. */
		current = tb_current(p);
		if (formatting_element != current)
			tb_error(p);

		/* The furthest block is the topmost special element below the formatting element. */
		furthest_block = NULL;
		for (index = formatting_open + 1U; index < p->open.count; index++) {
			node = tb_open_at(p, index);
			found = tb_is_special(node);
			if (found) {
				furthest_block = node;
				break;
			}
		}

		/* Without one, the formatting element and what is below it are simply closed. */
		if (furthest_block == NULL) {
			tb_pop_until_element(p, formatting_element);
			tb_remove_formatting(p, formatting_element);
			return 0;
		}

		/* The common ancestor is right above the formatting element; the bookmark is its place. */
		common_ancestor = tb_open_at(p, formatting_open - 1U);
		tb_formatting_index(p, formatting_element, &bookmark);

		/* The inner loop walks up from the furthest block to the formatting element. */
		node = furthest_block;
		last_node = furthest_block;
		tb_open_index(p, furthest_block, &node_index);
		for (inner = 1;; inner++) {
			/* The node above (the stack may have lost the one below since). */
			node_index--;
			node = tb_open_at(p, node_index);
			if (node == formatting_element)
				break;

			/* Past three rounds a formatting node leaves the list. */
			in_list = tb_formatting_index(p, node, &list_index);
			if (inner > ADOPTION_INNER_LIMIT && in_list) {
				tb_remove_formatting(p, node);
				if (list_index < bookmark)
					bookmark--;
				in_list = 0;
			}

			/* A node not in the list leaves the stack. */
			if (!in_list) {
				tb_remove_open(p, node);
				continue;
			}

			/* The node is replaced by a new element in the list and the stack. */
			clone = parser_clone_element(p, node, &common_ancestor->node);
			if (clone == NULL)
				return 0;
			parser_set_formatting(p, list_index, clone);
			parser_set_open(p, node_index, clone);
			node = clone;

			/* The first replacement moves the bookmark after the node. */
			if (last_node == furthest_block)
				bookmark = list_index + 1U;

			/* The last node moves into the node. */
			parser_insert_before(p, &node->node, &last_node->node, NULL);
			last_node = node;
		}

		/* Detaches the last node from its parent before inserting it into the common ancestor. */
		if (last_node->node.parent != NULL)
			tb_detach(p, &last_node->node);

		/* Inserts the moved subtree into the common ancestor without lifting. */
		tb_insert_node(p, &last_node->node, common_ancestor, 1);

		/* A new formatting element takes the furthest block's children and goes into it. */
		clone = parser_clone_element(p, formatting_element, &furthest_block->node);
		if (clone == NULL)
			return 0;
		while (furthest_block->node.first_child != NULL) {
			child = furthest_block->node.first_child;
			parser_insert_before(p, &clone->node, child, NULL);
		}

		/* The new element becomes the furthest block's only child. */
		parser_insert_before(p, &furthest_block->node, &clone->node, NULL);

		/* The new element replaces the formatting element in the list, at the bookmark. */
		tb_formatting_index(p, formatting_element, &list_index);
		tb_remove_formatting(p, formatting_element);
		if (list_index < bookmark)
			bookmark--;
		parser_insert_formatting(p, bookmark, clone);

		/* And in the stack, right below the furthest block. */
		tb_remove_open(p, formatting_element);
		tb_open_index(p, furthest_block, &index);
		parser_insert_open(p, index + 1U, clone);
	}

	/* The outer loop ran out. */
	return 0;
}

/*
 * Resets the insertion mode appropriately, from the stack of open
 * elements.
 */
void
tb_reset_insertion_mode(
	struct html_parser *p)
{
	struct dom_element *node;
	size_t index;
	int last;

	/* Walks up from the current node. */
	index = p->open.count;
	while (index > 0) {
		index--;
		node = tb_open_at(p, index);
		last = 0;
		if (index == 0) {
			last = 1;
			if (p->context != NULL)
				node = p->context;
		}

		/* Only HTML elements choose a mode. */
		if (node->ns != DOM_NS_HTML) {
			if (last) {
				p->mode = TB_IN_BODY;
				return;
			}

			continue;
		}

		/* The element's mode. */
		switch (node->tag) {
		case DOM_TAG_TD:
		case DOM_TAG_TH:
			if (!last) {
				p->mode = TB_IN_CELL;
				return;
			}

			break;
		case DOM_TAG_TR:
			p->mode = TB_IN_ROW;
			return;
		case DOM_TAG_TBODY:
		case DOM_TAG_THEAD:
		case DOM_TAG_TFOOT:
			p->mode = TB_IN_TABLE_BODY;
			return;
		case DOM_TAG_CAPTION:
			p->mode = TB_IN_CAPTION;
			return;
		case DOM_TAG_COLGROUP:
			p->mode = TB_IN_COLUMN_GROUP;
			return;
		case DOM_TAG_TABLE:
			p->mode = TB_IN_TABLE;
			return;
		case DOM_TAG_TEMPLATE:
			p->mode = tb_current_template_mode(p);
			return;
		case DOM_TAG_HEAD:
			if (!last) {
				p->mode = TB_IN_HEAD;
				return;
			}

			break;
		case DOM_TAG_BODY:
			p->mode = TB_IN_BODY;
			return;
		case DOM_TAG_FRAMESET:
			p->mode = TB_IN_FRAMESET;
			return;
		case DOM_TAG_HTML:
			if (p->head == NULL) {
				p->mode = TB_BEFORE_HEAD;
			} else {
				p->mode = TB_AFTER_HEAD;
			}

			/* The mode of the root is chosen. */
			return;
		default:
			break;
		}

		/* The top of the stack without a mode of its own means in body. */
		if (last) {
			p->mode = TB_IN_BODY;
			return;
		}
	}

	/* An empty stack (not reached while parsing) is in body. */
	p->mode = TB_IN_BODY;
}

/*
 * Pushes a mode onto the stack of template insertion modes.
 */
void
tb_push_template_mode(
	struct html_parser *p,
	int mode)
{
	int error;

	/* Pushes it; running out of memory stops the parse. */
	error = wb_vector_push(&p->template_modes, &mode);
	if (error != 0)
		parser_nomem(p);
}

/*
 * Pops the current template insertion mode.
 */
void
tb_pop_template_mode(
	struct html_parser *p)
{
	/* An empty stack has nothing to pop. */
	if (p->template_modes.count == 0)
		return;

	/* Forgets the current template mode. */
	wb_vector_pop(&p->template_modes);
}

/*
 * Reports the current template insertion mode (in body when none).
 */
int
tb_current_template_mode(
	const struct html_parser *p)
{
	/* Without template modes, in body. */
	if (p->template_modes.count == 0)
		return TB_IN_BODY;

	/* The last pushed mode. */
	return *(int *)wb_vector_at(&p->template_modes, p->template_modes.count - 1U);
}

/*
 * Runs the generic raw text or RCDATA element parsing algorithm: inserts
 * the element and reads its contents as text.
 */
void
tb_generic_text(
	struct html_parser *p,
	const struct tb_token *token,
	enum html_tokenizer_start state)
{
	/* Inserts the element, switches the tokenizer and remembers the mode to return to. */
	tb_insert_element(p, token, DOM_NS_HTML);
	html_tokenizer_set_state(&p->tokenizer, state);
	p->original_mode = p->mode;
	p->mode = TB_TEXT;
}

/*
 * Stops parsing: the stack is emptied and no token is taken any more.
 */
void
tb_stop(
	struct html_parser *p)
{
	/* Closes remaining open elements on normal end-of-file so unclosed SVG style elements are judged once. */
	if (!p->aborted && !p->failed) {
		while (p->open.count > 0 && !p->aborted && !p->failed)
			tb_pop(p);
	}

	/* Pops everything and stops. */
	parser_clear_open(p);
	p->stopped = 1;
}

/*
 * Tells whether UTF-16 units spell an ASCII string, folding ASCII case
 * when asked.
 */
int
tb_units_equal_ascii(
	const uint16_t *units,
	size_t length,
	const char *ascii,
	int fold_case)
{
	uint16_t unit;
	size_t index;

	/* Compares unit by unit, including the end. */
	for (index = 0; index < length; index++) {
		if (ascii[index] == '\0')
			return 0;
		unit = units[index];
		if (fold_case && unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + 0x20U);
		if (unit != (unsigned char)ascii[index])
			return 0;
	}

	/* The ASCII string must end here too. */
	if (ascii[length] != '\0')
		return 0;

	/* The two are equal. */
	return 1;
}

/* Marks the elements the parser's stacks and pointers hold. */
static void
parser_trace(
	struct vm_heap *heap,
	void *context)
{
	struct html_parser *p;
	struct tb_formatting *entries;
	size_t index;

	/* Marks the document, the pointers and the fragment's context. */
	p = context;
	vm_heap_mark(heap, &p->document->node.cell);
	if (p->head != NULL)
		vm_heap_mark(heap, &p->head->node.cell);
	if (p->form != NULL)
		vm_heap_mark(heap, &p->form->node.cell);
	if (p->context != NULL)
		vm_heap_mark(heap, &p->context->node.cell);
	if (p->fragment_root != NULL)
		vm_heap_mark(heap, &p->fragment_root->node.cell);
	if (p->ended_script != NULL)
		vm_heap_mark(heap, &p->ended_script->node.cell);
	if (p->pending_script != NULL)
		vm_heap_mark(heap, &p->pending_script->node.cell);
	if (p->custom != NULL)
		vm_heap_mark(heap, &p->custom->node.cell);

	/* Marks the open elements and the formatting elements. */
	for (index = 0; index < p->open.count; index++)
		vm_heap_mark(heap, &tb_open_at(p, index)->node.cell);
	entries = p->formatting.items;
	for (index = 0; index < p->formatting.count; index++) {
		if (entries[index].element != NULL)
			vm_heap_mark(heap, &entries[index].element->node.cell);
	}
}

/* Pulls tokens and processes them until the tokenizer waits for input or parsing stops; the scripts they end run with the cover. */
static int
parser_run(
	struct vm_cover cover,
	struct html_parser *p)
{
	const struct html_token *raw;
	struct tb_token token;
	struct dom_element *adjusted;
	struct dom_element *script;
	struct vm_cover previous;
	enum html_token_type type;
	int waits;

	/* Counts the nesting, so an abort inside a hook waits for the outer run. */
	p->run_depth++;
	previous = p->cover;
	p->cover = cover;

	/* Takes one token after another, until a script the parser waits for stops it. */
	while (!p->stopped && !p->failed && !p->blocked) {
		/* A script that a script now over wrote runs where the parser stopped (also when the parse goes on after a wait). */
		if (p->pending_script != NULL) {
			if (p->write_depth != 0)
				break;
			script = p->pending_script;
			p->pending_script = NULL;
			parser_run_script(cover, p, script);
			continue;
		}

		/* A CDATA section may only open in foreign content. */
		adjusted = tb_adjusted_current(p);
		p->tokenizer.allow_cdata = 0;
		if (adjusted != NULL && adjusted->ns != DOM_NS_HTML)
			p->tokenizer.allow_cdata = 1;

		/* Takes the next token; none means the input ran out for now. */
		type = html_tokenizer_next(&p->tokenizer, &raw);
		if (type == HTML_TOKEN_NONE)
			break;

		/* Character runs are split by kind. */
		if (type == HTML_TOKEN_CHARACTERS) {
			parser_dispatch_characters(p, raw);
			continue;
		}

		/* Any other token loses the pending line feed skip. */
		p->skip_newline = 0;
		memset(&token, 0, sizeof(token));
		token.type = type;
		token.raw = raw;
		token.tag = DOM_TAG_UNKNOWN;
		if (type == HTML_TOKEN_START_TAG || type == HTML_TOKEN_END_TAG)
			token.tag = dom_tag_lookup(raw->name.data, raw->name.length);
		tb_process(p, &token);

		/* A custom element the token put in hears that it is in the tree, before a script the token ended runs. */
		if (p->custom != NULL)
			parser_connect_custom(cover, p);

		/* A script that ended runs, while the parser waits; one it writes ends in a run of its own. */
		script = p->ended_script;
		if (script != NULL) {
			p->ended_script = NULL;
			waits = parser_script_waits(p, script);
			if (waits)
				p->pending_script = script;
			else
				parser_run_script(cover, p, script);
		}

		/* End of file ends the run. */
		if (type == HTML_TOKEN_EOF)
			break;
	}

	/* The outermost run empties the stack of an aborted parse. */
	p->cover = previous;
	p->run_depth--;
	if (p->aborted && p->run_depth == 0)
		parser_clear_open(p);

	/* Running out of memory is the one failure. */
	if (p->failed)
		return ENOMEM;

	/* Succeeded: the input is used up. */
	return 0;
}

/*
 * Tells whether a script that ended must wait for the script that wrote it to
 * be over: a classic one with a file, which the parser alone would wait for.
 */
static int
parser_script_waits(
	const struct html_parser *p,
	const struct dom_element *script)
{
	const struct vm_string *type;
	const struct vm_string *source;
	const struct vm_string *async;
	const struct vm_string *defer;
	const struct vm_string *nomodule;
	int classic;

	/* Only within a write, and only one with a file. */
	if (p->write_depth == 0)
		return 0;
	source = dom_script_source(script);
	if (source == NULL)
		return 0;

	/* One that is async, deferred or not for this browser makes no one wait. */
	async = dom_attribute_ascii(script, "async");
	defer = dom_attribute_ascii(script, "defer");
	nomodule = dom_attribute_ascii(script, "nomodule");
	if (async != NULL || defer != NULL || nomodule != NULL)
		return 0;

	/* A module, or a type that is no script, does not either. */
	type = dom_attribute_ascii(script, "type");
	if (type == NULL || type->length == 0)
		return 1;
	classic = vm_string_equal_ascii(type, "text/javascript");
	if (!classic)
		classic = vm_string_equal_ascii(type, "application/javascript");

	/* Succeeded: whether it is one that runs. */
	return classic;
}

/*
 * Whether a custom element definition is asked to build the element of a tag: an HTML element of a hyphenated name, of the
 * page's own parser, that goes under parent in the page's document and is given a registry.  registry receives the one
 * it is given when that is a scoped one of the place (NULL: the document's global one).
 */
static int
parser_custom_asked(
	struct html_parser *p,
	const struct tb_token *token,
	int ns,
	const struct dom_node *parent,
	struct vm_object **registry)
{
	size_t index;
	int named;

	/* The cheap answers first: the namespace, the parser and the name. */
	if (ns != DOM_NS_HTML || p->context != NULL || p->document->custom_parsed == NULL)
		return 0;
	for (index = 0; index < token->raw->name.length; index++) {
		if (token->raw->name.data[index] == '-')
			break;
	}
	if (index == token->raw->name.length)
		return 0;

	/* A template's contents are of another document. */
	if (parent->document != p->document)
		return 0;

	/* The null registry of the place, or of the tag, has no definition. */
	*registry = NULL;
	if ((parent->flags & DOM_NODE_REGISTRY_OWN) != 0U) {
		*registry = dom_registry_of(parent);
		if (*registry == NULL)
			return 0;
	}
	named = parser_registry_named(token);
	if (named)
		return 0;

	/* Succeeded: the definition is asked. */
	return 1;
}

/* Tells the custom element the token put in that it is in the tree. */
static void
parser_connect_custom(
	struct vm_cover cover,
	struct html_parser *p)
{
	struct dom_element *element;
	struct vm_cell *root;
	int error;

	/* Taken before the call: a nested run (a written one) has its own. */
	element = p->custom;
	p->custom = NULL;
	root = &element->node.cell;
	error = vm_heap_add_root(p->heap, &root);
	if (error != 0) {
		p->failed = 1;
		return;
	}
	error = p->document->custom_parsed(cover, p->document, DOM_CUSTOM_PARSE_CONNECT, NULL, NULL, &element);
	if (error != 0)
		p->failed = 1;
	vm_heap_remove_root(p->heap, &root);
}

/* Runs a script with its insertion point and restores the enclosing writer's. */
static void
parser_run_script(
	struct vm_cover cover,
	struct html_parser *p,
	struct dom_element *script)
{
	struct vm_cell *root;
	size_t previous_point;
	size_t previous_length;
	int connected;
	int kept;
	int error;

	/* A parser without script execution needs no insertion scope. */
	if (p->script_hook == NULL) {
		error = parser_keep_script_text(p, script);
		if (error != 0)
			p->failed = 1;
		return;
	}

	/* A script outside the document's tree (in a template's contents, or under a removed node) is left for a later insertion. */
	connected = parser_script_connected(p, script);
	if (!connected) {
		script->node.flags &= ~(uint32_t)DOM_NODE_PARSER_CREATED;
		error = parser_keep_script_text(p, script);
		if (error != 0)
			p->failed = 1;
		return;
	}

	/* The script's run may take the element away, and its text is looked at afterwards. */
	kept = p->document->script_texts_kept;
	root = &script->node.cell;
	if (kept) {
		error = vm_heap_add_root(p->heap, &root);
		if (error != 0) {
			p->failed = 1;
			return;
		}
	}

	/* Publishes the point immediately after this script's end tag. */
	previous_point = p->insertion_point;
	previous_length = p->input.units.length;
	p->insertion_point = p->input.position;
	error = p->script_hook(cover, p->script_context, script, p->script_line, p->script_column);
	if (error != 0)
		p->failed = 1;

	/* A script the hook did not start keeps its text. */
	if (kept) {
		error = parser_keep_script_text(p, script);
		if (error != 0)
			p->failed = 1;
		vm_heap_remove_root(p->heap, &root);
	}

	/* Nested text shifted the outer script's still-unread boundary. */
	if (previous_point != (size_t)-1 && !p->failed)
		previous_point += p->input.units.length - previous_length;

	/* The outer writer, or normal source parser, owns the input again. */
	p->insertion_point = previous_point;
}

/* Keeps the text of a script the parser leaves unstarted, which a document requiring trusted values then does not judge (0 or ENOMEM). */
static int
parser_keep_script_text(
	struct html_parser *p,
	struct dom_element *script)
{
	const struct dom_character_data *data;
	const struct dom_node *child;
	struct wb_units units;
	struct vm_string *text;
	int error;

	/* Only a document that requires trusted values keeps one, and only for a script that has not started. */
	if (!p->document->script_texts_kept)
		return 0;
	if ((script->node.flags & DOM_NODE_SCRIPT_STARTED) != 0U)
		return 0;

	/* The text of the script's children. */
	wb_units_init(&units);
	error = 0;
	for (child = script->node.first_child; error == 0 && child != NULL; child = child->next) {
		if (child->type != DOM_TEXT && child->type != DOM_CDATA_SECTION)
			continue;
		data = (const struct dom_character_data *)child;
		error = wb_units_append(&units, data->data.data, data->data.length);
	}
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}

	/* A string that never moves, which the element holds. */
	text = vm_string_fixed_units(p->heap, units.data, units.length);
	wb_units_release(&units);
	if (text == NULL)
		return ENOMEM;
	script->script_text = text;
	dom_node_barrier(&script->node, text);

	/* Succeeded: the element keeps its text. */
	return 0;
}

/* Splits a character run into runs of one kind (whitespace, NULs, others) and processes each. */
static void
parser_dispatch_characters(
	struct html_parser *p,
	const struct html_token *raw)
{
	struct tb_token token;
	const uint16_t *text;
	size_t length;
	size_t start;
	size_t end;
	int next_kind;
	int kind;

	/* A line feed right after <pre>, <listing> or <textarea> is dropped. */
	text = raw->data.data;
	length = raw->data.length;
	if (p->skip_newline) {
		p->skip_newline = 0;
		if (length > 0 && text[0] == 0x0aU) {
			text++;
			length--;
		}
	}

	/* Processes each run of characters of one kind. */
	start = 0;
	while (start < length && !p->stopped) {
		kind = parser_text_kind(text[start]);
		end = start + 1U;
		while (end < length) {
			/* The run ends at the first character of another kind. */
			next_kind = parser_text_kind(text[end]);
			if (next_kind != kind)
				break;

			/* The character belongs to the run. */
			end++;
		}

		/* The run goes through the dispatcher as one token. */
		memset(&token, 0, sizeof(token));
		token.type = HTML_TOKEN_CHARACTERS;
		token.tag = kind;
		token.raw = raw;
		token.text = text + start;
		token.length = end - start;
		tb_process(p, &token);
		start = end;
	}
}

/* Classifies a character for the modes: whitespace, NUL or other. */
static int
parser_text_kind(
	uint16_t unit)
{
	/* The tree builder's whitespace: tab, line feed, form feed, carriage return and space. */
	if (unit == 0x09U || unit == 0x0aU || unit == 0x0cU || unit == 0x0dU || unit == 0x20U)
		return TB_TEXT_WHITESPACE;

	/* The NUL character. */
	if (unit == 0)
		return TB_TEXT_NULL;

	/* Anything else. */
	return TB_TEXT_OTHER;
}

/* Tells whether an element bounds a scope (ends the search for an element in it). */
static int
parser_scope_boundary(
	const struct dom_element *element,
	int scope)
{
	/* The select scope is bounded by everything but optgroup and option. */
	if (scope == TB_SCOPE_SELECT) {
		if (element->ns == DOM_NS_HTML && (element->tag == DOM_TAG_OPTGROUP || element->tag == DOM_TAG_OPTION))
			return 0;
		return 1;
	}

	/* The table scope is bounded by html, table and template. */
	if (scope == TB_SCOPE_TABLE) {
		if (element->ns != DOM_NS_HTML)
			return 0;
		if (element->tag == DOM_TAG_HTML || element->tag == DOM_TAG_TABLE || element->tag == DOM_TAG_TEMPLATE)
			return 1;
		return 0;
	}

	/* The list item and button scopes add their elements to the default ones. */
	if (element->ns == DOM_NS_HTML) {
		if (scope == TB_SCOPE_LIST_ITEM && (element->tag == DOM_TAG_OL || element->tag == DOM_TAG_UL))
			return 1;
		if (scope == TB_SCOPE_BUTTON && element->tag == DOM_TAG_BUTTON)
			return 1;
	}

	/* The default scope's boundaries. */
	if (element->ns == DOM_NS_HTML) {
		switch (element->tag) {
		case DOM_TAG_APPLET:
		case DOM_TAG_CAPTION:
		case DOM_TAG_HTML:
		case DOM_TAG_TABLE:
		case DOM_TAG_TD:
		case DOM_TAG_TH:
		case DOM_TAG_MARQUEE:
		case DOM_TAG_OBJECT:
		case DOM_TAG_SELECT:
		case DOM_TAG_TEMPLATE:
			return 1;
		default:
			return 0;
		}
	}

	/* MathML's text elements and annotation-xml bound the default scopes. */
	if (element->ns == DOM_NS_MATHML) {
		switch (element->tag) {
		case DOM_TAG_MI:
		case DOM_TAG_MO:
		case DOM_TAG_MN:
		case DOM_TAG_MS:
		case DOM_TAG_MTEXT:
		case DOM_TAG_ANNOTATION_XML:
			return 1;
		default:
			return 0;
		}
	}

	/* SVG's foreignObject, desc and title bound them too. */
	if (element->ns == DOM_NS_SVG) {
		switch (element->tag) {
		case DOM_TAG_FOREIGNOBJECT:
		case DOM_TAG_DESC:
		case DOM_TAG_TITLE:
			return 1;
		default:
			return 0;
		}
	}

	/* Anything else is inside the scope. */
	return 0;
}

/* Tells whether an element's end tag is implied (thoroughly: the table elements too). */
static int
parser_is_implied(
	const struct dom_element *element,
	int thorough)
{
	/* Only HTML elements have implied end tags. */
	if (element->ns != DOM_NS_HTML)
		return 0;

	/* The elements whose end tags are always implied. */
	switch (element->tag) {
	case DOM_TAG_DD:
	case DOM_TAG_DT:
	case DOM_TAG_LI:
	case DOM_TAG_OPTGROUP:
	case DOM_TAG_OPTION:
	case DOM_TAG_P:
	case DOM_TAG_RB:
	case DOM_TAG_RP:
	case DOM_TAG_RT:
	case DOM_TAG_RTC:
		return 1;
	case DOM_TAG_CAPTION:
	case DOM_TAG_COLGROUP:
	case DOM_TAG_TBODY:
	case DOM_TAG_TD:
	case DOM_TAG_TFOOT:
	case DOM_TAG_TH:
	case DOM_TAG_THEAD:
	case DOM_TAG_TR:
		return thorough;
	default:
		return 0;
	}
}

/*
 * Finds the appropriate place for inserting a node: the parent, and the
 * child to insert before (NULL for the end).  Applies foster parenting,
 * lifts nodes past the depth limit to the current node's parent, and
 * redirects a template to its contents.
 */
static struct dom_node *
parser_insertion_parent(
	struct html_parser *p,
	struct dom_element *override,
	size_t depth,
	struct dom_node **before)
{
	int is_element;
	struct dom_element *target;
	struct dom_element *last_template;
	struct dom_element *last_table;
	struct dom_element *element;
	struct dom_node *parent;
	size_t template_index;
	size_t table_index;
	size_t index;
	int foster;

	/* The target is the override, or the current node. */
	target = override;
	if (target == NULL)
		target = tb_current(p);
	*before = NULL;
	if (target == NULL)
		return &p->document->node;

	/* Foster parenting applies to table elements while it is on. */
	foster = 0;
	if (p->foster_parenting && target->ns == DOM_NS_HTML) {
		switch (target->tag) {
		case DOM_TAG_TABLE:
		case DOM_TAG_TBODY:
		case DOM_TAG_TFOOT:
		case DOM_TAG_THEAD:
		case DOM_TAG_TR:
			foster = 1;
			break;
		default:
			break;
		}
	}

	/* Without foster parenting the target takes the node at its end, or its parent does past the depth limit. */
	if (!foster) {
		/* Lifts deep non-override insertions to the target's parent (never NULL or a Document). */
		if (override == NULL &&
		    depth > PARSER_DEPTH_LIMIT + 1U &&
		    target->node.parent != NULL &&
		    target->node.parent->type != DOM_DOCUMENT)
			return target->node.parent;

		/* Redirects a template target to its contents fragment. */
		parent = parser_template_contents(&target->node);
		return parent;
	}

	/* Finds the last template and the last table in the stack. */
	last_template = NULL;
	last_table = NULL;
	template_index = 0;
	table_index = 0;
	for (index = 0; index < p->open.count; index++) {
		element = tb_open_at(p, index);
		is_element = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_TEMPLATE);
		if (is_element) {
			last_template = element;
			template_index = index;
		}

		/* And the last table. */
		is_element = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_TABLE);
		if (is_element) {
			last_table = element;
			table_index = index;
		}
	}

	/* A template lower than the last table takes the node at the end of its contents. */
	if (last_template != NULL &&
	    (last_table == NULL ||
	     template_index > table_index)) {
		parent = parser_template_contents(&last_template->node);
		return parent;
	}

	/* Without a table (the fragment case) the html element takes it. */
	if (last_table == NULL) {
		parent = parser_template_contents(&tb_open_at(p, 0)->node);
		return parent;
	}

	/* A table with a parent: the node goes right before the table. */
	if (last_table->node.parent != NULL) {
		*before = &last_table->node;
		return last_table->node.parent;
	}

	/* Otherwise the element above the table takes it at its end. */
	parent = parser_template_contents(&tb_open_at(p, table_index - 1U)->node);

	/* Reports the place. */
	return parent;
}

/* Reports the appropriate place for inserting a node (the intended parent); the document when there is none. */
struct dom_node *
tb_intended_parent(
	struct html_parser *p)
{
	struct dom_node *parent;
	struct dom_node *before;

	/* Resolves the intended parent without depth lifting. */
	parent = parser_insertion_parent(p, NULL, 0, &before);
	if (parent == NULL)
		return &p->document->node;

	/* Succeeded: the intended parent. */
	return parent;
}

/* Reports the document of the appropriate place for inserting a node (the intended parent's). */
struct dom_document *
tb_intended_document(
	struct html_parser *p)
{
	const struct dom_node *parent;

	/* The intended parent picks the owner document. */
	parent = tb_intended_parent(p);
	return parent->document;
}

/*
 * Gives an element the parser made the custom element registry of parent, the
 * node it is built under; one of a tag with the customelementregistry
 * attribute (token, NULL for a tag the parser made itself) has the null one.
 */
void
tb_element_registry(
	struct dom_element *element,
	const struct dom_node *parent,
	const struct tb_token *token)
{
	int named;

	/* Only an HTML element's tag is looked at for the attribute. */
	named = 0;
	if (token != NULL && element->ns == DOM_NS_HTML)
		named = parser_registry_named(token);

	/* The registry of the place, unless the attribute names the null one. */
	dom_registry_parsed(element, parent, named);
}

/* Whether a tag has the customelementregistry attribute, which gives its element the null custom element registry. */
static int
parser_registry_named(
	const struct tb_token *token)
{
	const struct html_token_attribute *attribute;

	/* A tag without attributes is the common case. */
	if (token->raw == NULL || token->raw->attribute_count == 0)
		return 0;

	/* Looks for the attribute. */
	attribute = tb_token_attribute(token, "customelementregistry");
	return attribute != NULL;
}

/* Redirects an insertion into a template to the template's contents. */
static struct dom_node *
parser_template_contents(
	struct dom_node *parent)
{
	struct dom_element *element;
	int is_template;

	/* A template's children go into its contents. */
	is_template = dom_element_is(parent, DOM_NS_HTML, DOM_TAG_TEMPLATE);
	if (is_template) {
		element = (struct dom_element *)parent;
		if (element->content != NULL)
			return element->content;
	}

	/* Anything else takes the node itself. */
	return parent;
}

/* Notifies the host when a document-level HTML/SVG <style> closes or a policy-governed <link> is inserted. */
static void
parser_style_closed(
	struct html_parser *p,
	struct dom_element *element)
{
	int is_style;
	int is_link;
	int connected;
	int error;

	/* Only whole-document parses of untrusted markup notify on <style> close or governed <link> insert. */
	if (p->style_hook == NULL || p->own_markup || p->context != NULL || element == NULL)
		return;

	/* Checks whether the popped element is an HTML/SVG <style> or a policy-governed HTML <link>. */
	is_style = 0;
	is_link = 0;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_STYLE) {
		is_style = 1;
	} else if (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_STYLE) {
		is_style = vm_string_equal_ascii(element->local_name, "style");
	} else if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_LINK && p->document->style_elem_governed) {
		is_link = 1;
	}
	if (!is_style && !is_link)
		return;

	/* Skips elements inside templates or detached by an earlier script. */
	connected = parser_script_connected(p, element);
	if (!connected)
		return;

	/* Runs the host's style-block or link-judgment hook (never runs user script). */
	error = p->style_hook(p->style_context, element);
	if (error != 0)
		parser_nomem(p);
}

/* Empties the stack of open elements and zeroes its per-tag counts. */
static void
parser_clear_open(
	struct html_parser *p)
{
	/* Clears both the stack and the per-tag counts that shadow it. */
	wb_vector_clear(&p->open);
	memset(p->open_tags, 0, sizeof(p->open_tags));
}

/* Replaces the element at a place of the stack. */
static void
parser_set_open(
	struct html_parser *p,
	size_t index,
	struct dom_element *element)
{
	struct dom_element *previous;

	assert(element != NULL);
	assert(element->tag < DOM_TAG_COUNT);

	/* Moves the per-tag open count from the replaced element to the new one. */
	previous = tb_open_at(p, index);
	assert(previous->tag < DOM_TAG_COUNT);
	assert(p->open_tags[previous->tag] > 0U);
	p->open_tags[previous->tag]--;
	p->open_tags[element->tag]++;

	/* Stores the element there. */
	*(struct dom_element **)wb_vector_at(&p->open, index) = element;
}

/* Inserts an element into the stack at a place, moving the ones below down. */
static void
parser_insert_open(
	struct html_parser *p,
	size_t index,
	struct dom_element *element)
{
	struct dom_element **items;
	int error;

	assert(element != NULL);
	assert(element->tag < DOM_TAG_COUNT);

	/* Grows the stack by one, then shifts and stores. */
	error = wb_vector_push(&p->open, &element);
	if (error != 0) {
		parser_nomem(p);
		return;
	}

	/* Shifts the elements below the place down, stores the element and records its open tag. */
	items = p->open.items;
	memmove(&items[index + 1U], &items[index], (p->open.count - index - 1U) * sizeof(*items));
	items[index] = element;
	p->open_tags[element->tag]++;
}

/* Replaces the element at a place of the list of active formatting elements. */
static void
parser_set_formatting(
	struct html_parser *p,
	size_t index,
	struct dom_element *element)
{
	struct tb_formatting *entries;

	/* Stores the element there. */
	entries = p->formatting.items;
	entries[index].element = element;
}

/* Inserts an element into the list of active formatting elements at a place. */
static void
parser_insert_formatting(
	struct html_parser *p,
	size_t index,
	struct dom_element *element)
{
	struct tb_formatting *entries;
	struct tb_formatting entry;
	int error;

	/* Grows the list by one, then shifts and stores. */
	entry.element = element;
	error = wb_vector_push(&p->formatting, &entry);
	if (error != 0) {
		parser_nomem(p);
		return;
	}

	/* Shifts the entries after the place and stores the new one. */
	entries = p->formatting.items;
	memmove(&entries[index + 1U], &entries[index], (p->formatting.count - index - 1U) * sizeof(*entries));
	entries[index] = entry;
}

/*
 * Creates a new element like an existing one (for the token it was created for), built under parent, whose custom
 * element registry it takes (NULL: the caller gives it once it is in).
 */
static struct dom_element *
parser_clone_element(
	struct html_parser *p,
	const struct dom_element *element,
	const struct dom_node *parent)
{
	struct dom_element *clone;
	struct vm_cell *clone_root;
	size_t index;
	int error;

	/* Makes an element of the same name and namespace. */
	clone = dom_element_create(element->node.document, element->ns, element->local_name, element->prefix);
	if (clone == NULL) {
		parser_nomem(p);
		return NULL;
	}
	if (p->context == NULL)
		clone->node.flags |= DOM_NODE_PARSER_CREATED;
	if (parent != NULL)
		dom_registry_parsed(clone, parent, (element->node.flags & DOM_NODE_REGISTRY_KEEP) != 0U);

	/* The clone is detached while its attributes are copied and the policy is asked. */
	clone_root = &clone->node.cell;
	error = vm_heap_add_root(p->heap, &clone_root);
	if (error != 0) {
		parser_nomem(p);
		return NULL;
	}

	/* Copies the attributes. */
	for (index = 0; index < element->attribute_count; index++) {
		error = dom_element_add_attribute(clone, element->attributes[index].ns, element->attributes[index].prefix,
		    element->attributes[index].name, element->attributes[index].value);
		if (error != 0) {
			parser_nomem(p);
			clone = NULL;
			goto cleanup;
		}

		/* Attribute namespace identity survives copying before another parser allocation. */
		clone->attributes[index].namespace_uri = element->attributes[index].namespace_uri;
		dom_node_barrier(&clone->node, clone->attributes[index].namespace_uri);
	}

	/* The copy asks the document's policy about its style attribute again, but for the browser's own markup. */
	error = 0;
	if (!p->own_markup)
		error = dom_element_style_made(clone);
	if (error != 0)
		parser_nomem(p);

cleanup:
	/* The caller takes the detached clone; a failure stays recorded. */
	vm_heap_remove_root(p->heap, &clone_root);

	/* Succeeded: the clone is detached (NULL after a failed attribute). */
	return clone;
}

/* Records that memory ran out: the parse stops. */
static void
parser_nomem(
	struct html_parser *p)
{
	/* The run loop reports the failure. */
	p->failed = 1;
	p->stopped = 1;
}

/*
 * Chooses the tokenizer's state for a fragment's context: RCDATA in title
 * and textarea, RAWTEXT in style, xmp, iframe, noembed and noframes (and
 * noscript when scripting), script data in script, PLAINTEXT in plaintext,
 * and data anywhere else (a context of another namespace too).
 */
static int
parser_fragment_state(
	const struct dom_element *context,
	int scripting)
{
	/* Only HTML elements change the state. */
	if (context->ns != DOM_NS_HTML)
		return HTML_TOKENIZE_DATA;

	/* Chooses by the element. */
	switch (context->tag) {
	case DOM_TAG_TITLE:
	case DOM_TAG_TEXTAREA:
		return HTML_TOKENIZE_RCDATA;
	case DOM_TAG_STYLE:
	case DOM_TAG_XMP:
	case DOM_TAG_IFRAME:
	case DOM_TAG_NOEMBED:
	case DOM_TAG_NOFRAMES:
		return HTML_TOKENIZE_RAWTEXT;
	case DOM_TAG_NOSCRIPT:
		if (scripting)
			return HTML_TOKENIZE_RAWTEXT;
		return HTML_TOKENIZE_DATA;
	case DOM_TAG_SCRIPT:
		return HTML_TOKENIZE_SCRIPT_DATA;
	case DOM_TAG_PLAINTEXT:
		return HTML_TOKENIZE_PLAINTEXT;
	default:
		break;
	}

	/* Any other element. */
	return HTML_TOKENIZE_DATA;
}

/*
 * Tells whether the script is in the parser's document, a shadow tree
 * counting as the tree of its host.
 */
static int
parser_script_connected(
	struct html_parser *p,
	struct dom_element *script)
{
	struct dom_node *node;
	struct dom_shadow_root *shadow;

	node = &script->node;
	for (;;) {
		while (node->parent != NULL)
			node = node->parent;
		if (node->type == DOM_DOCUMENT)
			return node == &p->document->node;

		/* A shadow root continues to its host. */
		shadow = dom_shadow_of(node);
		if (shadow == NULL)
			return 0;
		node = &shadow->host->node;
	}
}

/* Inserts a node under parent before a sibling, refusing to create an ancestor cycle. */
static void
parser_insert_before(
	struct html_parser *p,
	struct dom_node *parent,
	struct dom_node *node,
	struct dom_node *before)
{
	const struct dom_node *ancestor;

	/* Refuses self-insertion immediately. */
	if (parent == node)
		return;

	/* A newly created childless node cannot be an ancestor of another node. */
	if (node->first_child != NULL) {
		/* Walks parent's ancestors to refuse inserting an inclusive ancestor of parent. */
		for (ancestor = parent; ancestor != NULL; ancestor = ancestor->parent) {
			if (ancestor == node)
				return;
		}
	}

	/* A node that has a parent leaves it first. */
	tb_detach(p, node);

	/* Inserts the node into parent, and the observers hear of it with the siblings it got. */
	dom_insert_before(parent, node, before);
	if (node->parent == parent)
		parser_tell_children(p, parent, node, 0, node->previous, node->next);
}

/*
 * Tells the document of a node the page's parser put into or took out of a parent (struct dom_document
 * children_parsed); a fragment's parser and a node of another document, a template's contents, tell nothing.
 */
static void
parser_tell_children(
	struct html_parser *p,
	struct dom_node *parent,
	struct dom_node *node,
	int removed,
	struct dom_node *previous,
	struct dom_node *next)
{
	struct vm_cell *roots[2];
	size_t registered;
	int status;

	/* Only the page's own tree is watched. */
	if (p->context != NULL || parent->document != p->document || p->document->children_parsed == NULL)
		return;

	/* A node the parser took out may be held by nothing else while the records are made. */
	roots[0] = &parent->cell;
	roots[1] = &node->cell;
	status = 0;
	for (registered = 0; registered < 2U; registered++) {
		status = vm_heap_add_root(p->heap, &roots[registered]);
		if (status != 0)
			break;
	}

	/* The records are queued; no script runs here. */
	if (status == 0)
		status = p->document->children_parsed(p->document, parent, node, removed, previous, next);
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(p->heap, &roots[registered]);
	}
	if (status != 0)
		parser_nomem(p);
}
