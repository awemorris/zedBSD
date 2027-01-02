/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The record of what changed in a document's tree.
 *
 * Every change of the tree (a node inserted or removed, characters, an
 * attribute, a control's state, a scroll position) grows the document's
 * generation, as it always did, and leaves a trace for the style and the
 * layout: bits in the node it happened to, and a summary in the document.
 * The bits say what must be computed again (DOM_CHANGED_*): a node's style,
 * its whole subtree's, its following siblings', or its layout; a *_BELOW
 * bit on every ancestor tells a walk where to look, so that finding the
 * changed nodes costs what they cost and not what the tree weighs.
 *
 * Bits are set on nodes that are reached from the document through children
 * and shadow roots: a node of a shadow tree has bits of its own, and the ones
 * above it (the shadow root, the host, and up) the *_BELOW bits.  A change of
 * what the slots of a shadow tree are given, or of its root's children, is
 * recorded on the hosts: the style of the tree's own host's whole subtree
 * (without a style engine, the outermost host's), and the layout of the
 * outermost host.  The paint bit is not set in a shadow tree (the layout bit
 * stands for it).  A change of a tree that is not in the document is not
 * recorded at all (its nodes get their bits when they are inserted).
 * A bit that is no longer needed may stay set (it only makes the next pass
 * look at more); a bit that is needed is never missing.
 *
 * Each node also counts its children that have bits (changed_style: any style
 * bit or one below; changed_layout: any layout or paint bit or one below), so
 * that a walk which has seen them all passes the rest of the siblings.  The
 * count of a node is the number of its children in the list that have a bit
 * of the kind, or more (DOM_CHANGED_UNCOUNTED: not known, every child is
 * looked at).  It is kept wherever a bit of the kinds is set or cleared
 * (change_recount) and wherever a child is linked or unlinked
 * (dom_changes_linked, dom_changes_unlinking).
 *
 * The summary: change_sheets (the set of the document's style sheets may
 * have changed), change_shadow_sheets (a shadow tree's set of sheets may
 * have: the root also gets a new stamp, its host is styled again with all
 * below it, and the outermost host is laid out again),
 * change_full_style and change_full_layout (compute everything again), and
 * change_count (how many changes are recorded; past DOM_CHANGE_LIMIT the
 * record stops telling them apart and asks for everything; a subtree that
 * goes out of the document is told to change_removed all the same).
 */

#include "dom/dom.h"
#include "base/thread.h"
#include "base/watch.h"
#include "userland/desktop/portable.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How deep the search for style and link elements goes before it says there may be one. */
#define CHANGE_SCAN_DEPTH	512U

/* Where change_has_sheet finds sheets: in the subtree's own tree, in shadow trees below it, or the subtree is too deep to tell. */
#define CHANGE_SHEET_HERE	0x1U
#define CHANGE_SHEET_BELOW	0x2U
#define CHANGE_SHEET_DEEP	0x4U

/* The bits a node's parent counts it for: the style ones, and the layout and paint ones. */
#define CHANGE_STYLE_KIND	(DOM_CHANGED_STYLE_BITS | DOM_CHANGED_STYLE_BELOW)
#define CHANGE_LAYOUT_KIND	(DOM_CHANGED_LAYOUT | DOM_CHANGED_LAYOUT_BELOW | DOM_CHANGED_PAINT | DOM_CHANGED_PAINT_BELOW)

/* How many nodes above an element the walk takes the restyle bits from are looked at for the node the document remembers. */
#define CHANGE_CHAIN_STEPS	4

/*
 * The last stamp given to a shadow root's set of sheets.  It only grows, for every heap of the process (workers have their
 * own), so a root made at the address of a dead one is never taken for it.  It is changed with atomic operations only.
 */
static uint64_t change_sheets_stamps;

static void change_textarea_selection(struct dom_node *node, enum dom_change_kind kind);
static void change_note(struct dom_node *node, enum dom_change_kind kind, struct dom_node *child, const struct vm_string *attribute, int ns, const struct vm_string *old_value);
static void change_record(struct dom_node *node, enum dom_change_kind kind, struct dom_node *child, const struct vm_string *attribute, int ns, const struct vm_string *old_value);
static void change_record_sheets(struct dom_node *node, enum dom_change_kind kind, struct dom_node *child, struct dom_node *anchor, int connected);
static void change_sheet_in(struct dom_node *node, struct dom_node *anchor, int connected);
static void change_shadow_set(struct dom_node *root, struct dom_node *anchor, int connected);
static void change_watch_count(struct dom_node *node, enum dom_change_kind kind, const struct vm_string *attribute, int marked);
static void change_watch_name(struct dom_document *document, const struct dom_node *node, const struct vm_string *attribute, const struct vm_string *property);
static size_t change_watch_append(char *out, size_t length, const struct vm_string *string);
static int change_attribute_direct(const struct dom_element *element, int ns, const struct vm_string *name);
static int change_name_is(const struct vm_string *name, const char *ascii);
static int change_is_named_kind(const struct dom_node *node);
static int change_name_has_prefix(const struct vm_string *name, const char *ascii);
static struct dom_node *change_anchor(struct dom_node *node, int *connected);
static void change_mark(struct dom_node *node, unsigned bits);
static void change_mark_content(struct dom_node *node, unsigned bits);
static void change_mark_restyle(struct dom_node *node, unsigned bits);
static struct dom_node *change_above(const struct dom_node *node);
static struct dom_node *change_shadow(const struct dom_node *node, unsigned kind);
static int change_moves_shadow(const struct dom_node *node, enum dom_change_kind kind, const struct dom_node *child, const struct vm_string *attribute);
static int change_chain_verifying(void);
static void change_chain_verify(const struct dom_document *document, const struct dom_node *chain);
static void change_mark_picture_images(struct dom_node *picture);
static int change_is_sheet(const struct dom_node *node);
static int change_is_html_style(const struct dom_node *node);
static unsigned change_has_sheet(const struct dom_node *node, unsigned depth);
static int change_has_tag(const struct dom_node *node, enum dom_tag tag, unsigned depth);
static int change_has_loader(const struct dom_node *node, unsigned depth);
static int change_loads(const struct dom_element *element);
static int change_svg_named(const struct dom_node *node);
static int change_has_svg_id(const struct dom_node *node, const struct dom_node *parent, unsigned depth);
static int change_in_svg(const struct dom_node *node);
static struct dom_node *change_svg_picture(struct dom_node *node);
static int change_has_foreign(const struct dom_node *node, unsigned depth);
static int change_may_have_foreign(const struct dom_node *node);
static int change_svg_sized_by(const struct vm_string *name);
static struct dom_node *change_svg_children_picture(struct dom_node *node);
static int change_is_inert(const struct dom_node *parent, const struct dom_node *child);
static int change_has_svg(const struct dom_node *node, unsigned depth);
static void change_clear_subtree(struct dom_node *root);
static void change_leave_top_layer(struct dom_node *root, unsigned depth);
static void change_recount(struct dom_node *node, unsigned was);
static void change_count(struct dom_node *parent, unsigned bits, int up);
static void change_count_step(uint16_t *count, int up);

/*
 * Records a change of a document's tree: the node's bits and the document's
 * summary.  The document's generation grows as it always did, except for a
 * resource that arrived (the page's own count of them tells the layout).
 * child is the node that came in or went out for DOM_CHANGE_CHILDREN (NULL
 * when it is not known), attribute the changed attribute's name for
 * DOM_CHANGE_ATTRIBUTE (it may be NULL).  A node outside the document's
 * tree only grows the generation and its quiet part.  What a change of an attribute or a state
 * restyles is the document's change_scope hook's answer (the style engine
 * knows which attributes and states its selectors look at), and everything
 * below the element without one.
 *
 * A change of an attribute leaves the layout bit alone unless the layout (or
 * the paint) itself reads the attribute or the style engine says the box is
 * made of it (change_attribute_direct): the style of the element is computed
 * again for the other attributes, and a style that comes out different marks
 * the layout of its box then (dom_changes_mark_layout).  Whoever makes the
 * layout or the paint read a new attribute must add it to that function.
 */
void
dom_note_change(
	struct dom_node *node,
	enum dom_change_kind kind,
	struct dom_node *child,
	const struct vm_string *attribute)
{
	/* The namespace of a changed attribute is not known here: it counts as one the layout reads. */
	change_note(node, kind, child, attribute, -1, NULL);
}

/* Stands for the value of an attribute the element did not have (it has no characters, and is never read as a string cell). */
static const struct vm_string change_absent_value;
const struct vm_string *const dom_attribute_absent = &change_absent_value;

/*
 * Records the change of an element's attribute with its namespace (DOM_NS_*), which tells whether the layout can read it, and the
 * value it had (dom_attribute_absent when it had none, NULL when that is not known).
 */
void
dom_note_attribute_change(
	struct dom_element *element,
	int ns,
	const struct vm_string *name,
	const struct vm_string *old_value)
{
	change_note(&element->node, DOM_CHANGE_ATTRIBUTE, NULL, name, ns, old_value);
}

/*
 * Turns states the user's doings give an element (DOM_USER_*: the pointer over it, pressed, focused) on or off, and marks for a
 * new style what the document's sheets restyle for it.  Only selectors read the states: no list, form or box depends on them, and
 * a layout is made only where a style comes out different.  The change counts (the generation grows) only when something was
 * marked.
 */
void
dom_element_set_user_state(
	struct dom_element *element,
	unsigned states,
	int on)
{
	struct dom_document *document;
	unsigned changed;
	unsigned scope;
	unsigned bits;
	int connected;

	/* Writes the states, and takes those that came or went. */
	changed = element->user_state;
	if (on)
		element->user_state = (uint8_t)(changed | states);
	else
		element->user_state = (uint8_t)(changed & ~states);
	changed ^= element->user_state;
	if (changed == 0U)
		return;

	/* No sheet of the document names one of them, or the element is not in it: no style depends on them. */
	document = element->node.document;
	if ((document->user_states & changed) == 0U)
		return;
	connected = dom_is_connected(&element->node);
	if (!connected)
		return;

	/* With no style engine told of changes, the styles are made again when the generation grew. */
	if (document->change_scope == NULL) {
		document->generation++;

		/* A change that marked nothing, for the lines of BROWSER_WATCH. */
		if (wb_watch_on()) {
			document->watch.states++;
			document->watch.unmarked++;
		}
		return;
	}

	/* Asks what the change restyles (nothing: no selector reaches anything from the element). */
	document->user_changing = changed;
	scope = document->change_scope(document->change_scope_context, element, DOM_CHANGE_USER, NULL, NULL, NULL);
	document->user_changing = 0U;
	if (scope == DOM_RESTYLE_NONE)
		return;

	/* A change of a state, for the lines of BROWSER_WATCH. */
	if (wb_watch_on())
		document->watch.states++;

	/* Something is to be computed again: the change counts, and past the limit every style is. */
	document->generation++;
	document->change_count++;
	if ((scope & DOM_RESTYLE_ALL) != 0U || document->change_count > DOM_CHANGE_LIMIT) {
		document->change_full_style = 1;
		return;
	}

	/* The element's own marks (none when only other elements were marked); the layout is marked where a style comes out different. */
	bits = 0U;
	if ((scope & DOM_RESTYLE_SUBTREE) != 0U)
		bits |= DOM_CHANGED_STYLE_SUBTREE;
	else if ((scope & DOM_RESTYLE_SELF) != 0U)
		bits |= DOM_CHANGED_STYLE;
	if ((scope & DOM_RESTYLE_SIBLINGS) != 0U)
		bits |= DOM_CHANGED_STYLE_SIBLINGS;
	if (bits != 0U)
		change_mark(&element->node, bits);
}

/*
 * Names a style property about to be written to an element's style attribute,
 * for the lines of BROWSER_WATCH; the change of the attribute that follows is
 * then not named a second time.
 */
void
dom_changes_watch_style(
	struct dom_element *element,
	const struct vm_string *property)
{
	struct dom_document *document;

	/* Only while the lines are asked for. */
	if (!wb_watch_on())
		return;

	/* The element and the property, and no value. */
	document = element->node.document;
	change_watch_name(document, &element->node, NULL, property);
	document->watch.style_named = 1;
}

/*
 * Gives what changed in a document since this was last asked (the counts and
 * names of BROWSER_WATCH), and forgets it.
 */
void
dom_changes_watch_take(
	struct dom_document *document,
	struct dom_change_watch *out)
{
	/* The counts as they are, then from nothing. */
	*out = document->watch;
	memset(&document->watch, 0, sizeof(document->watch));
}

/* Marks a node for a new style (its bits and the ancestors' that say something is below). */
void
dom_changes_mark_style(
	struct dom_node *node,
	unsigned bits)
{
	change_mark(node, bits & DOM_CHANGED_STYLE_BITS);
}

/* Tells whether a node is an HTML style element. */
static int
change_is_html_style(
	const struct dom_node *node)
{
	const struct dom_element *element;

	/* An element of HTML with the style tag. */
	if (node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)node;
	return element->ns == DOM_NS_HTML && element->tag == DOM_TAG_STYLE;
}

/* Records a change (dom_note_change), and counts it for the lines of BROWSER_WATCH when they are asked for. */
static void
change_note(
	struct dom_node *node,
	enum dom_change_kind kind,
	struct dom_node *child,
	const struct vm_string *attribute,
	int ns,
	const struct vm_string *old_value)
{
	struct dom_document *document;
	uint32_t marks;
	uint32_t sheets;
	int watching;
	int marked;

	/* Without the lines the change is recorded and no more. */
	watching = wb_watch_on();
	if (!watching) {
		change_record(node, kind, child, attribute, ns, old_value);
		return;
	}

	/* What tells afterwards whether the change marked anything. */
	document = node->document;
	marks = document->watch.marks;
	sheets = document->change_sheets + document->change_shadow_sheets;
	change_record(node, kind, child, attribute, ns, old_value);

	/* A mark, a new set of sheets, a change of the whole document, or more changes than are told apart all mark something. */
	marked = 0;
	if (document->watch.marks != marks)
		marked = 1;
	else if (document->change_sheets + document->change_shadow_sheets != sheets)
		marked = 1;
	else if (kind == DOM_CHANGE_DOCUMENT || kind == DOM_CHANGE_SHEETS || kind == DOM_CHANGE_SHADOW_SHEETS)
		marked = 1;
	else if (kind == DOM_CHANGE_RESOURCE && node->type == DOM_DOCUMENT)
		marked = 1;
	else if (document->change_count > DOM_CHANGE_LIMIT)
		marked = 1;
	change_watch_count(node, kind, attribute, marked);
}

/*
 * Keeps the selection of a textarea whose value is still its text within it,
 * after a change of its children or their characters.  Allocates nothing.
 */
static void
change_textarea_selection(
	struct dom_node *node,
	enum dom_change_kind kind)
{
	struct dom_element *element;
	struct dom_control *control;
	struct dom_node *changed;
	int textarea;
	size_t length;

	/* The element whose text changed. */
	changed = NULL;
	if (kind == DOM_CHANGE_CHILDREN)
		changed = node;
	else if (kind == DOM_CHANGE_TEXT)
		changed = node->parent;
	if (changed == NULL)
		return;
	textarea = dom_element_is(changed, DOM_NS_HTML, DOM_TAG_TEXTAREA);
	if (!textarea)
		return;

	/* A clean value with a selection past its new end comes back to the end, and stays there when the text grows again. */
	element = (struct dom_element *)changed;
	control = element->control;
	if (control == NULL || control->dirty || (control->caret == 0 && control->anchor == 0))
		return;
	length = dom_textarea_text_length(element);
	dom_control_clamp(control, length);
}

/* Records a change (dom_note_change); ns is the attribute's namespace, or -1 when it is not known. */
static void
change_record(
	struct dom_node *node,
	enum dom_change_kind kind,
	struct dom_node *child,
	const struct vm_string *attribute,
	int ns,
	const struct vm_string *old_value)
{
	struct dom_document *document;
	struct dom_node *anchor;
	struct dom_node *styled;
	struct dom_node *parent;
	struct dom_node *picture;
	unsigned scope;
	unsigned bits;
	unsigned affected;
	int connected;
	int boxless;

	/* A textarea that nobody wrote in takes its selection along as its text gets shorter. */
	change_textarea_selection(node, kind);

	/* Whether a control is valid, or a custom element is defined, is a state as any other to the selectors, but no box is made of it. */
	boxless = kind == DOM_CHANGE_VALIDITY || kind == DOM_CHANGE_DEFINED;
	if (boxless)
		kind = DOM_CHANGE_STATE;

	/* The generation, as before. */
	document = node->document;
	if (kind != DOM_CHANGE_RESOURCE)
		document->generation++;

	/* The tree may have changed shape: a node remembered for marking may no longer have every node above it marked. */
	document->restyle_chain = NULL;

	/* What the live lists hold: the shape of a tree (in the document or not), and the attributes they select by (an id or a form attribute can move a control to another form). */
	if (kind == DOM_CHANGE_ATTRIBUTE) {
		if (attribute == NULL || change_name_is(attribute, "class") || change_name_is(attribute, "name") ||
		    change_name_is(attribute, "href") || change_name_is(attribute, "id") || change_name_is(attribute, "form") ||
		    change_name_is(attribute, "type"))
			document->listed_generation++;
	} else if (kind != DOM_CHANGE_RESOURCE && kind != DOM_CHANGE_TEXT && kind != DOM_CHANGE_STATE &&
	    kind != DOM_CHANGE_SCROLL && kind != DOM_CHANGE_ANIMATION) {
		document->shape_generation++;
		document->listed_generation++;
	}

	/* A change that reaches the whole document. */
	if (kind == DOM_CHANGE_DOCUMENT) {
		document->tree_generation++;
		document->embed_generation++;
		document->named_generation++;
		document->base_generation++;
		document->loader_generation++;
		document->url_epoch++;
		document->change_count++;
		document->change_full_style = 1;
		document->change_full_layout = 1;
		return;
	}
	if (kind == DOM_CHANGE_SHEETS) {
		document->change_count++;
		document->change_sheets = 1;
		document->change_full_style = 1;
		document->change_full_layout = 1;
		return;
	}

	/* A shadow tree's set of sheets may have changed (the node is its root). */
	if (kind == DOM_CHANGE_SHADOW_SHEETS) {
		anchor = change_anchor(node, &connected);
		change_shadow_set(node, anchor, connected);

		/* Out of the document, only what is quiet is counted. */
		if (connected)
			document->change_count++;
		else
			document->quiet_generation++;

		/* Nothing else is told for a set of sheets. */
		return;
	}

	/* A resource of the document that no element is named for: every box that shows one is laid out again. */
	if (kind == DOM_CHANGE_RESOURCE && node->type == DOM_DOCUMENT) {
		document->change_count++;
		document->change_full_layout = 1;
		return;
	}

	/* What an element with a sheet takes on when it changes. */
	if (kind == DOM_CHANGE_ATTRIBUTE) {
		/* A link whose disabled, rel or crossorigin changed has a new sheet (made again when it is next read), not the one script edited. */
		if (node->type == DOM_ELEMENT && ((struct dom_element *)node)->ns == DOM_NS_HTML && ((struct dom_element *)node)->tag == DOM_TAG_LINK
		    && attribute != NULL && (vm_string_equal_ascii(attribute, "disabled") || vm_string_equal_ascii(attribute, "rel") || vm_string_equal_ascii(attribute, "crossorigin")))
			((struct dom_element *)node)->style_sheet = NULL;

		/* A link whose request attributes changed fetches and judges its resource again: its load or error event comes once more. */
		if (node->type == DOM_ELEMENT && ((struct dom_element *)node)->ns == DOM_NS_HTML && ((struct dom_element *)node)->tag == DOM_TAG_LINK
		    && attribute != NULL &&
		    (vm_string_equal_ascii(attribute, "rel") ||
		     vm_string_equal_ascii(attribute, "href") ||
		     vm_string_equal_ascii(attribute, "as") ||
		     vm_string_equal_ascii(attribute, "disabled") ||
		     vm_string_equal_ascii(attribute, "crossorigin") ||
		     vm_string_equal_ascii(attribute, "integrity") ||
		     vm_string_equal_ascii(attribute, "referrerpolicy"))) {
			node->flags &= ~(uint32_t)DOM_NODE_LINK_LOADED;
			dom_element_reset_link_judge((struct dom_element *)node);
			dom_element_reset_style_imports((struct dom_element *)node);
		}

		/* A style element whose type changed has a new sheet (or none), made from its text when it is next read. */
		if (change_is_sheet(node) && ((struct dom_element *)node)->tag == DOM_TAG_STYLE && attribute != NULL && vm_string_equal_ascii(attribute, "type")) {
			((struct dom_element *)node)->style_sheet = NULL;
			node->flags &= ~(uint32_t)DOM_NODE_LINK_LOADED;
			dom_element_reset_style_imports((struct dom_element *)node);
		}
	}

	/* A comment has no box and no style: nothing needs computing again. */
	if (kind == DOM_CHANGE_TEXT && node->type == DOM_COMMENT)
		return;

	/* A style element whose text changed has new URLs: they are resolved against the base URL of now. */
	if (kind == DOM_CHANGE_TEXT && node->parent != NULL && change_is_html_style(node->parent)) {
		((struct dom_element *)node->parent)->url_epoch = document->url_epoch;
		node->parent->flags &= ~(uint32_t)DOM_NODE_LINK_LOADED;
		dom_element_reset_style_imports((struct dom_element *)node->parent);
	} else if (kind == DOM_CHANGE_TEXT && node->parent != NULL && change_is_sheet(node->parent) &&
		   ((struct dom_element *)node->parent)->tag == DOM_TAG_STYLE) {
		dom_element_reset_style_imports((struct dom_element *)node->parent);
	} else if (kind == DOM_CHANGE_CHILDREN && change_is_html_style(node)) {
		((struct dom_element *)node)->url_epoch = document->url_epoch;
		node->flags &= ~(uint32_t)DOM_NODE_LINK_LOADED;
		dom_element_reset_style_imports((struct dom_element *)node);
	} else if (kind == DOM_CHANGE_CHILDREN && change_is_sheet(node) &&
		   ((struct dom_element *)node)->tag == DOM_TAG_STYLE) {
		dom_element_reset_style_imports((struct dom_element *)node);
	}

	/* The node, or the host a shadow tree's change is recorded on; a tree outside the document records nothing. */
	anchor = change_anchor(node, &connected);

	/* The sheets, which a tree outside the document still stamps. */
	change_record_sheets(node, kind, child, anchor, connected);
	if (!connected) {
		/* Nothing of the document changes now; going into the document records the change of the parent. */
		if (kind != DOM_CHANGE_RESOURCE)
			document->quiet_generation++;
		if (kind == DOM_CHANGE_CHILDREN && child != NULL && child->parent == NULL)
			change_clear_subtree(child);
		return;
	}

	/* The document's base URL follows the HTML base elements: a subtree with one going in or out (a child not known may have one), or one's attribute changing. */
	if (kind == DOM_CHANGE_CHILDREN) {
		if (child == NULL || change_has_tag(child, DOM_TAG_BASE, 0U)) {
			document->base_generation++;
			document->url_epoch++;
		}
	} else if (kind == DOM_CHANGE_ATTRIBUTE) {
		if (node->type == DOM_ELEMENT && ((struct dom_element *)node)->ns == DOM_NS_HTML && ((struct dom_element *)node)->tag == DOM_TAG_BASE) {
			document->base_generation++;
			document->url_epoch++;
		}
	}

	/* The elements that load a resource, which the page keeps lists of: a subtree with one going in or out (a child not known may have one). */
	if (kind == DOM_CHANGE_CHILDREN && (child == NULL || change_has_loader(child, 0U)))
		document->loader_generation++;

	/* A link in the document whose rel, href or media changed names its sheet anew, no more as the parser's: no script waits for that sheet. */
	if (kind == DOM_CHANGE_ATTRIBUTE && attribute != NULL && dom_element_is(node, DOM_NS_HTML, DOM_TAG_LINK) &&
	    (change_name_is(attribute, "rel") || change_name_is(attribute, "href") || change_name_is(attribute, "media")))
		node->flags &= ~(uint32_t)DOM_NODE_PARSER_CREATED;

	/* The document's referrer policy follows its HTML meta elements in the same way. */
	if (kind == DOM_CHANGE_CHILDREN) {
		if (child == NULL || change_has_tag(child, DOM_TAG_META, 0U))
			document->meta_generation++;
	} else if (kind == DOM_CHANGE_ATTRIBUTE) {
		if (node->type == DOM_ELEMENT && ((struct dom_element *)node)->ns == DOM_NS_HTML && ((struct dom_element *)node)->tag == DOM_TAG_META)
			document->meta_generation++;
	}

	/*
	 * What an SVG reference by id draws: an SVG element with an id going in or out (a child not known may be one), an SVG
	 * element's id changing, or a change under an SVG element with an id.  The first two also change which element an id names.
	 */
	if (kind != DOM_CHANGE_SCROLL && kind != DOM_CHANGE_RESOURCE) {
		if (kind == DOM_CHANGE_CHILDREN && (child == NULL || change_has_svg_id(child, node, 0U))) {
			document->svg_ids_generation++;
			document->svg_reference_generation++;
		} else if (kind == DOM_CHANGE_ATTRIBUTE && node->type == DOM_ELEMENT && ((struct dom_element *)node)->ns == DOM_NS_SVG &&
		    (attribute == NULL || change_name_is(attribute, "id"))) {
			document->svg_ids_generation++;
			document->svg_reference_generation++;
		} else if (change_svg_named(node)) {
			document->svg_reference_generation++;
		}
	}

	/* The markup of an inline svg: a change in or under an SVG element, or a subtree with an SVG element going in (it may have changed while it was out). */
	if (kind == DOM_CHANGE_CHILDREN || kind == DOM_CHANGE_TEXT || kind == DOM_CHANGE_ATTRIBUTE) {
		if (change_in_svg(node))
			document->svg_markup_generation++;
		else if (kind == DOM_CHANGE_CHILDREN && (child == NULL || (child->parent == node && change_has_svg(child, 0U))))
			document->svg_markup_generation++;
	}

	/* The tables of embedding elements and of ids follow the shape of the tree: a subtree with such an element going in or out (a child not known may have one), or an id that changed (an attribute not known may be one). */
	if (kind == DOM_CHANGE_CHILDREN) {
		affected = child == NULL ? DOM_LOOKUP_EMBEDDER : dom_lookup_affected_by(child);
		if ((affected & DOM_LOOKUP_EMBEDDER) != 0U)
			document->embed_generation++;
		if (child == NULL) {
			document->tree_generation++;
			document->ids_valid = 0;
		} else if ((affected & (DOM_LOOKUP_EMBEDDER | DOM_LOOKUP_ID)) != 0U) {
			/* One that came in has places for its iframes. */
			if (child->parent != NULL)
				dom_lookup_inserted(document, child);
			else
				document->tree_generation++;

			/* The table of ids follows the document's own tree (a node of a shadow tree has a host for its anchor). */
			if (anchor == node && (affected & DOM_LOOKUP_ID) != 0U)
				dom_lookup_ids_subtree(document, child, child->parent != NULL);
		}

		/* The elements the document answers to by a name: a child not known may be one or hold one. */
		if (child == NULL || (affected & DOM_LOOKUP_NAMED) != 0U) {
			document->named_generation++;
			if (child != NULL && child->parent != NULL)
				dom_lookup_named_seen(document);
		}
	} else if (kind == DOM_CHANGE_ATTRIBUTE && (attribute == NULL || change_name_is(attribute, "id"))) {
		document->tree_generation++;
		if (anchor == node && node->type == DOM_ELEMENT && (ns == DOM_NS_NONE || ns < 0))
			dom_lookup_ids_changed((struct dom_element *)node, old_value);
	}

	/* A name or an id of an element the document answers to by a name changed (an attribute not known may be one). */
	if (kind == DOM_CHANGE_ATTRIBUTE && change_is_named_kind(node) && (attribute == NULL || change_name_is(attribute, "id") || change_name_is(attribute, "name"))) {
		document->named_generation++;
		if (dom_named_key((const struct dom_element *)node, 0) != NULL || dom_named_key((const struct dom_element *)node, 1) != NULL)
			dom_lookup_named_seen(document);
	}

	/*
	 * A subtree that went out of the document leaves the top layer (popover, modal dialog, fullscreen), drops scroll offsets,
	 * and the style engine drops what it kept for it; a moving one stays in the document and keeps them.  The page takes the
	 * states of the user's doings from it: that it had some is noted for the style engine.
	 */
	document->user_left = 0U;
	if (kind == DOM_CHANGE_CHILDREN && child != NULL && child->parent == NULL && !document->moving) {
		change_leave_top_layer(child, 0U);
		if (child->type == DOM_ELEMENT)
			document->user_left = ((const struct dom_element *)child)->user_state;
		if (document->change_removed != NULL)
			document->change_removed(document->change_scope_context, child);
	}

	/* A node with no box and no part in any selector going in or out: the document's generations above are all that change. */
	if (kind == DOM_CHANGE_CHILDREN && child != NULL && change_is_inert(node, child)) {
		if (child->parent == NULL)
			change_clear_subtree(child);
		return;
	}

	/* Too many changes of the tree to tell apart: everything is computed again. */
	document->change_count++;
	if (document->change_count > DOM_CHANGE_LIMIT) {
		document->change_full_style = 1;
		document->change_full_layout = 1;
		if (kind == DOM_CHANGE_CHILDREN && child != NULL && child->parent == NULL)
			change_clear_subtree(child);
		return;
	}

	/* A change of a shadow tree itself, more than of an element in it, is one of its host's whole subtree. */
	if (anchor != node && (document->change_scope == NULL || change_moves_shadow(node, kind, child, attribute))) {
		/*
		 * A style engine finds what the slots below the tree's own host move, so that host's subtree alone is styled
		 * again.  It and the outermost host are laid out again.
		 */
		styled = anchor;
		if (document->change_scope != NULL)
			styled = &dom_shadow_of(dom_tree_root(node))->host->node;

		/* The styles and the layout that are computed again. */
		change_mark(styled, DOM_CHANGED_STYLE_SUBTREE | DOM_CHANGED_LAYOUT);
		change_mark(anchor, DOM_CHANGED_LAYOUT);
		if (kind == DOM_CHANGE_CHILDREN && child != NULL && child->parent == NULL)
			change_clear_subtree(child);
		return;
	}

	/* What the kind of change leaves to compute again. */
	switch (kind) {
	case DOM_CHANGE_CHILDREN:
		/* The parent's other children may match a different :nth-child or sibling selector now, unless the engine says no selector can. */
		scope = DOM_RESTYLE_SUBTREE | DOM_RESTYLE_SIBLINGS;
		if (document->change_scope != NULL && node->type == DOM_ELEMENT)
			scope = document->change_scope(document->change_scope_context, (struct dom_element *)node, (int)kind, NULL, child, NULL);

		/* The children of an element drawn in an inline svg's picture have no box of their own: the svg's box draws its picture again. */
		picture = change_svg_children_picture(node);
		if (picture != NULL && child != NULL && change_may_have_foreign(child))
			picture = NULL;
		bits = picture != NULL ? 0U : DOM_CHANGED_LAYOUT;
		if ((scope & DOM_RESTYLE_ALL) != 0U)
			document->change_full_style = 1;
		else if ((scope & DOM_RESTYLE_SUBTREE) != 0U)
			bits |= DOM_CHANGED_STYLE_SUBTREE;
		change_mark_content(node, bits);
		if (child != NULL) {
			if (child->parent == node)
				change_mark(child, DOM_CHANGED_STYLE_SUBTREE | (picture != NULL ? 0U : DOM_CHANGED_LAYOUT));
			else if (child->parent == NULL)
				change_clear_subtree(child);
		}
		if (picture != NULL)
			change_mark(picture, DOM_CHANGED_PAINT);

		/* The <source>s of a <picture> pick the picture of its <img>: they going in, out or moving lays the <img> out again. */
		if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_PICTURE))
			change_mark_picture_images(node);
		break;

	case DOM_CHANGE_TEXT:
		/*
		 * The text's own box, and the parent's (:empty, and the parent's inline layout).  The text of an element drawn in an
		 * inline svg's picture has no box: the svg's box draws it again.
		 */
		parent = node->parent;
		picture = parent != NULL ? change_svg_children_picture(parent) : NULL;
		if (picture == NULL)
			change_mark(node, DOM_CHANGED_LAYOUT);
		if (parent != NULL) {
			scope = DOM_RESTYLE_SUBTREE | DOM_RESTYLE_SIBLINGS;
			if (document->change_scope != NULL && parent->type == DOM_ELEMENT)
				scope = document->change_scope(document->change_scope_context, (struct dom_element *)parent, (int)kind, NULL, NULL, NULL);
			bits = picture != NULL ? 0U : DOM_CHANGED_LAYOUT;
			if ((scope & DOM_RESTYLE_ALL) != 0U)
				document->change_full_style = 1;
			else if ((scope & DOM_RESTYLE_SUBTREE) != 0U)
				bits |= DOM_CHANGED_STYLE;
			change_mark_content(parent, bits);
		}
		if (picture != NULL)
			change_mark(picture, DOM_CHANGED_PAINT);
		break;

	case DOM_CHANGE_ATTRIBUTE:
	case DOM_CHANGE_STATE:
		/*
		 * The hook is told the name alone, which it reads as the attribute of no namespace: the value an attribute of
		 * another namespace had is not that one's, so it is not told (not known).
		 */
		if (ns != DOM_NS_NONE)
			old_value = NULL;

		/* Selectors look at attributes and states of the element, its ancestors and its preceding siblings: what they can restyle, unless the engine says. */
		scope = DOM_RESTYLE_SUBTREE | DOM_RESTYLE_SIBLINGS;
		if (document->change_scope != NULL && node->type == DOM_ELEMENT)
			scope = document->change_scope(document->change_scope_context, (struct dom_element *)node, (int)kind, attribute, NULL, old_value);
		bits = 0U;
		if ((scope & DOM_RESTYLE_ALL) != 0U) {
			document->change_full_style = 1;
		} else {
			if ((scope & DOM_RESTYLE_SUBTREE) != 0U)
				bits |= DOM_CHANGED_STYLE_SUBTREE;
			else if ((scope & DOM_RESTYLE_SELF) != 0U)
				bits |= DOM_CHANGED_STYLE;
			if ((scope & DOM_RESTYLE_SIBLINGS) != 0U)
				bits |= DOM_CHANGED_STYLE_SIBLINGS;
		}

		/* The layout bit: a state a box is made of, an attribute the box is made of, or any change when no engine tells what is read. */
		if ((kind == DOM_CHANGE_STATE && !boxless) || document->change_scope == NULL || node->type != DOM_ELEMENT || (scope & DOM_RESTYLE_LAYOUT) != 0U)
			bits |= DOM_CHANGED_LAYOUT;
		else if (!boxless && (ns < 0 || attribute == NULL || change_attribute_direct((const struct dom_element *)node, ns, attribute))) {
			/* An attribute of an inline svg itself that its box is not sized by: it changes the picture, or the style (which tells then whether a new layout is needed). */
			picture = change_svg_picture(node);
			if (kind == DOM_CHANGE_ATTRIBUTE && picture == node && ns == DOM_NS_NONE && attribute != NULL && !change_svg_sized_by(attribute) &&
			    !change_name_is(attribute, "slot"))
				change_mark(node, DOM_CHANGED_PAINT);
			else
				bits |= DOM_CHANGED_LAYOUT;
		}

		/* An attribute of an element drawn in an inline svg's picture (it has no box of its own): the svg's box draws it again. */
		if (kind == DOM_CHANGE_ATTRIBUTE && (bits & DOM_CHANGED_LAYOUT) != 0U) {
			picture = change_svg_picture(node);
			if (picture != NULL && picture != node) {
				bits &= ~DOM_CHANGED_LAYOUT;
				change_mark(picture, DOM_CHANGED_PAINT);
			}
		}
		change_mark(node, bits);

		/* A <source>'s attributes pick the picture of the <img> after it in its <picture>. */
		if (kind == DOM_CHANGE_ATTRIBUTE && dom_element_is(node, DOM_NS_HTML, DOM_TAG_SOURCE) && node->parent != NULL &&
		    dom_element_is(node->parent, DOM_NS_HTML, DOM_TAG_PICTURE))
			change_mark_picture_images(node->parent);
		break;

	case DOM_CHANGE_SHADOW:
		change_mark(node, DOM_CHANGED_STYLE_SUBTREE | DOM_CHANGED_LAYOUT);
		break;

	case DOM_CHANGE_ANIMATION:
		/*
		 * The element's style alone is computed again: a value that came out different marks the box for a new layout, or only
		 * for painting (the style engine tells which), and retires the styles that inherit from it.
		 */
		change_mark(node, DOM_CHANGED_STYLE_TICK);
		break;

	case DOM_CHANGE_SCROLL:
	case DOM_CHANGE_RESOURCE:
		/* No style depends on them. */
		change_mark(node, DOM_CHANGED_LAYOUT);
		break;

	default:
		document->change_full_style = 1;
		document->change_full_layout = 1;
		break;
	}
}

/* Counts a change for the lines of BROWSER_WATCH: its kind, whether it marked anything, and a changed attribute's name. */
static void
change_watch_count(
	struct dom_node *node,
	enum dom_change_kind kind,
	const struct vm_string *attribute,
	int marked)
{
	struct dom_document *document;
	int style;

	/* The kind (a validity or a definition is a state as any other). */
	document = node->document;
	switch (kind) {
	case DOM_CHANGE_CHILDREN:
		document->watch.children++;
		break;
	case DOM_CHANGE_TEXT:
		document->watch.text++;
		break;
	case DOM_CHANGE_ATTRIBUTE:
		document->watch.attributes++;
		break;
	case DOM_CHANGE_STATE:
	case DOM_CHANGE_VALIDITY:
	case DOM_CHANGE_DEFINED:
		document->watch.states++;
		break;
	case DOM_CHANGE_SCROLL:
		document->watch.scrolls++;
		break;
	default:
		document->watch.others++;
		break;
	}
	if (!marked)
		document->watch.unmarked++;

	/* Only attributes of elements are named. */
	if (kind != DOM_CHANGE_ATTRIBUTE || node->type != DOM_ELEMENT || attribute == NULL)
		return;

	/* The style attribute a property was named for is not named again. */
	style = change_name_is(attribute, "style");
	if (style && document->watch.style_named) {
		document->watch.style_named = 0;
		return;
	}
	change_watch_name(document, node, attribute, NULL);
}

/*
 * Keeps the name "element.attribute", or "element.style:property" when a
 * property is given, among the distinct names of the changes of a document
 * (the first DOM_WATCH_NAMES of them).
 */
static void
change_watch_name(
	struct dom_document *document,
	const struct dom_node *node,
	const struct vm_string *attribute,
	const struct vm_string *property)
{
	const struct dom_element *element;
	const char *middle;
	char name[DOM_WATCH_NAME_MAX];
	size_t length;
	size_t index;
	uint32_t kept;

	/* The element's name, then the attribute's or the style property's. */
	element = (const struct dom_element *)node;
	length = change_watch_append(name, 0, element->local_name);
	middle = ".";
	if (property != NULL)
		middle = ".style:";
	for (index = 0; middle[index] != '\0' && length + 1U < sizeof(name); index++) {
		name[length] = middle[index];
		length++;
	}
	if (property != NULL)
		length = change_watch_append(name, length, property);
	else
		length = change_watch_append(name, length, attribute);
	name[length] = '\0';

	/* A name kept already is not kept twice. */
	for (kept = 0; kept < document->watch.name_count; kept++) {
		if (strcmp(document->watch.names[kept], name) == 0)
			return;
	}

	/* The room is for the first names only. */
	if (document->watch.name_count == DOM_WATCH_NAMES)
		return;
	memcpy(document->watch.names[document->watch.name_count], name, length + 1U);
	document->watch.name_count++;
}

/* Appends a name's characters to a buffer of DOM_WATCH_NAME_MAX bytes, any other than a letter, digit, -, _ or : as ?; gives the new length. */
static size_t
change_watch_append(
	char *out,
	size_t length,
	const struct vm_string *string)
{
	size_t index;
	uint16_t unit;
	int plain;

	/* Each character that fits, with room for the NUL. */
	for (index = 0; index < string->length && length + 1U < DOM_WATCH_NAME_MAX; index++) {
		unit = vm_string_at(string, index);
		plain = 0;
		if ((unit >= 'a' && unit <= 'z') || (unit >= 'A' && unit <= 'Z') || (unit >= '0' && unit <= '9'))
			plain = 1;
		else if (unit == '-' || unit == '_' || unit == ':')
			plain = 1;
		if (!plain)
			unit = '?';
		out[length] = (char)unit;
		length++;
	}
	return length;
}

/* Marks the <img> children of a <picture> for restyle and layout (the <source>s before them pick their picture and dimension hints). */
static void
change_mark_picture_images(
	struct dom_node *picture)
{
	struct dom_node *child;

	for (child = picture->first_child; child != NULL; child = child->next) {
		if (dom_element_is(child, DOM_NS_HTML, DOM_TAG_IMG))
			change_mark(child, DOM_CHANGED_STYLE | DOM_CHANGED_LAYOUT);
	}
}

/* Tells whether the changes since the style was last read may have changed the set of style sheets. */
int
dom_change_needs_sheets(
	const struct dom_document *document)
{
	/* Either the document's own sheets or a shadow tree's. */
	if (document->change_sheets != 0U)
		return 1;

	/* A shadow tree's. */
	if (document->change_shadow_sheets != 0U)
		return 1;

	/* Succeeded: no set of sheets changed. */
	return 0;
}

/*
 * Tells whether the document's own sheets may have changed, which makes an engine of them be made again; the shadow trees'
 * are told apart by their stamps.
 */
int
dom_change_needs_every_sheet(
	const struct dom_document *document)
{
	/* Succeeded: whether the flag stands. */
	if (document->change_sheets != 0U)
		return 1;

	/* Succeeded: the document's own set stands. */
	return 0;
}

/*
 * Gives a name for a shadow root's set of sheets, never given before in the process.
 */
uint64_t
dom_sheets_stamp_new(void)
{
	uint64_t stamp;

	/* The counter is shared by the threads of every heap. */
	stamp = portable_atomic_add_fetch(&change_sheets_stamps, 1ULL, PORTABLE_RELAXED);

	/* Succeeded: a name of its own. */
	return stamp;
}

/*
 * Visits, in tree order, the nodes that have style bits (visit gets the node
 * and the style bits it has), then clears every style bit and the summary
 * of the style changes (change_sheets, change_shadow_sheets and change_full_style) and the count,
 * and grows style_taken.
 * visit may be NULL, which only clears.  A visit that returns another value
 * than 0 is the last one called; the bits are cleared all the same, and the
 * value is returned.  A visit must not change the tree.
 */
int
dom_changes_take_style(
	struct dom_document *document,
	dom_change_visit visit,
	void *context)
{
	struct dom_node *shadow;
	struct dom_node *node;
	unsigned bits;
	int result;

	/* The tree's nodes that have style bits, and the ones above them. */
	result = 0;
	node = &document->node;
	if ((node->change & (DOM_CHANGED_STYLE_BITS | DOM_CHANGED_STYLE_BELOW)) != 0U) {
		for (;;) {
			bits = node->change;
			node->change &= ~(DOM_CHANGED_STYLE_BITS | DOM_CHANGED_STYLE_BELOW);
			change_recount(node, bits);
			if ((bits & DOM_CHANGED_STYLE_BITS) != 0U && visit != NULL && result == 0)
				result = visit(context, node, bits & DOM_CHANGED_STYLE_BITS);

			/* Below it, when a node there has bits: the shadow tree first. */
			shadow = change_shadow(node, CHANGE_STYLE_KIND);
			if (shadow != NULL) {
				node = shadow;
				continue;
			}
			if ((bits & DOM_CHANGED_STYLE_BELOW) != 0U && node->changed_style != 0U && node->first_child != NULL) {
				node = node->first_child;
				continue;
			}

			/* The next node after its subtree (none when no sibling left has bits), or the end. */
			for (;;) {
				if (node == &document->node)
					goto done;
				if (node->parent == NULL) {
					/* After a shadow tree, the host's own children. */
					node = change_above(node);
					if (node->changed_style == 0U || node->first_child == NULL)
						continue;
					node = node->first_child;
					break;
				}
				if (node->next != NULL && node->parent->changed_style != 0U) {
					node = node->next;
					break;
				}
				node = node->parent;
			}
		}
	}

done:
	/* The summary the style pass has read, and one more pass that took the bits. */
	document->change_sheets = 0U;
	document->change_shadow_sheets = 0U;
	document->change_full_style = 0U;
	document->change_count = 0U;
	document->style_taken++;
	return result;
}

/* Clears the layout and paint bits and the summary of the layout changes (after a layout that read them, or after the boxes of the elements painted differently took the new values). */
void
dom_changes_clear_layout(
	struct dom_document *document)
{
	struct dom_node *shadow;
	struct dom_node *node;
	unsigned bits;

	/* The tree's nodes that have layout or paint bits (a layout made the boxes of the elements painted differently again), and the ones above them. */
	node = &document->node;
	if ((node->change & (DOM_CHANGED_LAYOUT | DOM_CHANGED_LAYOUT_BELOW | DOM_CHANGED_PAINT | DOM_CHANGED_PAINT_BELOW)) != 0U) {
		for (;;) {
			bits = node->change;
			node->change &= ~(DOM_CHANGED_LAYOUT | DOM_CHANGED_BOX | DOM_CHANGED_LAYOUT_BELOW | DOM_CHANGED_PAINT | DOM_CHANGED_PAINT_BELOW);
			change_recount(node, bits);

			/* Below it, when a node there has bits: the shadow tree first. */
			shadow = change_shadow(node, CHANGE_LAYOUT_KIND);
			if (shadow != NULL) {
				node = shadow;
				continue;
			}
			if ((bits & (DOM_CHANGED_LAYOUT_BELOW | DOM_CHANGED_PAINT_BELOW)) != 0U && node->changed_layout != 0U && node->first_child != NULL) {
				node = node->first_child;
				continue;
			}

			/* The next node after its subtree (none when no sibling left has bits), or the end; every child of a parent whose last one is passed has none. */
			for (;;) {
				if (node == &document->node)
					goto done;
				if (node->parent == NULL) {
					/* After a shadow tree, the host's own children. */
					node = change_above(node);
					if (node->changed_layout == 0U || node->first_child == NULL)
						continue;
					node = node->first_child;
					break;
				}
				if (node->next == NULL)
					node->parent->changed_layout = 0U;
				if (node->next != NULL && node->parent->changed_layout != 0U) {
					node = node->next;
					break;
				}
				node = node->parent;
			}
		}
	}

done:
	/* The summary the layout has read. */
	document->change_full_layout = 0U;
	document->change_count = 0U;
}

/*
 * Marks an element whose style came out different only in what is painted
 * of its box, for the box to take the new values without a new layout.  An
 * inline svg and the elements drawn in its picture mark the svg, whose box
 * draws the picture again.  One whose box the mark cannot tell of is marked
 * for a new layout instead: one inside a shadow tree (with its host, as any
 * change there is one of the host's), and any other SVG element or one under an SVG element.
 */
void
dom_changes_mark_paint(
	struct dom_node *node)
{
	struct dom_node *anchor;
	struct dom_node *picture;
	int connected;

	/* Only a node in the document is marked. */
	anchor = change_anchor(node, &connected);
	if (!connected)
		return;

	/* One drawn in an inline svg's picture, or the svg itself. */
	if (anchor == node && node->type == DOM_ELEMENT) {
		picture = change_svg_picture(node);
		if (picture != NULL) {
			change_mark(picture, DOM_CHANGED_PAINT);
			return;
		}
	}

	/* One the paint bit cannot tell of. */
	if (anchor != node || node->type != DOM_ELEMENT || ((const struct dom_element *)node)->ns != DOM_NS_HTML || change_in_svg(node)) {
		change_mark(anchor, DOM_CHANGED_LAYOUT);
		if (anchor != node)
			change_mark(node, DOM_CHANGED_LAYOUT);
		return;
	}

	/* The element's box takes the new values. */
	change_mark(node, DOM_CHANGED_PAINT);
}

/*
 * Tells whether every change recorded for the layout is inside an element of
 * the document's tree, or of the element's children alone (its own box is made
 * of what it was): the nodes above it have no layout or paint bit of their own,
 * and no other child of theirs has a layout bit on it or below it, but one the
 * caller tells makes no box, before or now.  A change of what is only painted
 * of another child, or below it, moves no size.  An element of a shadow tree
 * is not told.
 */
int
dom_changes_within(
	const struct dom_element *element,
	int (*boxless)(void *context, const struct dom_node *node),
	void *context)
{
	const struct dom_node *child;
	const struct dom_node *other;
	const struct dom_node *up;
	unsigned left;

	/* The element's own box, and a change of everything. */
	if (element->node.document->change_full_layout != 0U || (element->node.change & DOM_CHANGED_BOX) != 0U)
		return 0;

	/* Each node above it. */
	child = &element->node;
	for (up = child->parent; up != NULL; up = up->parent) {
		if ((up->change & (DOM_CHANGED_LAYOUT | DOM_CHANGED_PAINT)) != 0U || up->changed_layout == DOM_CHANGED_UNCOUNTED)
			return 0;

		/* Its other children that have bits, until all that have some were seen. */
		left = up->changed_layout;
		if ((child->change & CHANGE_LAYOUT_KIND) != 0U && left != 0U)
			left--;
		for (other = up->first_child; other != NULL && left != 0U; other = other->next) {
			if (other == child || (other->change & CHANGE_LAYOUT_KIND) == 0U)
				continue;
			left--;
			if ((other->change & (DOM_CHANGED_LAYOUT | DOM_CHANGED_LAYOUT_BELOW)) != 0U && !boxless(context, other))
				return 0;
		}
		child = up;
	}

	/* Succeeded: whether the way up came to the document (a tree out of the document and a shadow tree end elsewhere). */
	return child == &element->node.document->node;
}

/*
 * Tells whether every change recorded for the layout is inside elements that
 * make no box, before or now: a head whose style and script elements came and
 * went.  The caller tells of an element whether it makes none now; one whose
 * own box may have changed (it came, or its style came out different) may have
 * had one.
 */
int
dom_changes_boxless(
	const struct dom_document *document,
	int (*boxless)(void *context, const struct dom_node *node),
	void *context)
{
	const struct dom_node *node;
	int none;

	/* A change of everything. */
	if (document->change_full_layout != 0U)
		return 0;

	/* Each node with a layout bit on it or below it, down to the elements without boxes. */
	node = &document->node;
	for (;;) {
		none = 1;
		if ((node->change & (DOM_CHANGED_LAYOUT | DOM_CHANGED_LAYOUT_BELOW)) != 0U && (node->change & DOM_CHANGED_BOX) == 0U)
			none = boxless(context, node);
		else if ((node->change & DOM_CHANGED_BOX) != 0U)
			return 0;
		if (!none) {
			/* A change of the box, or in the element's shadow tree. */
			if ((node->change & DOM_CHANGED_LAYOUT) != 0U || change_shadow(node, CHANGE_LAYOUT_KIND) != NULL)
				return 0;
			if (node->first_child != NULL) {
				node = node->first_child;
				continue;
			}
		}

		/* The next node after its subtree. */
		while (node->next == NULL && node->parent != NULL)
			node = node->parent;
		if (node->parent == NULL)
			return 1;
		node = node->next;
	}
}

/* Marks an element whose kept style is stale or missing (and the host of a shadow tree it is in: the walk goes through the whole of a host's tree). */
void
dom_changes_mark_restyle(
	struct dom_node *node)
{
	change_mark_restyle(node, DOM_CHANGED_RESTYLE);
}

/* Marks an element whose kept style is stale with every element below it (and the host of a shadow tree it is in). */
void
dom_changes_mark_restyle_tree(
	struct dom_node *node)
{
	change_mark_restyle(node, DOM_CHANGED_RESTYLE | DOM_CHANGED_RESTYLE_SUBTREE);
}

/* Marks the element children of a node; what is above them is marked once, for them all. */
void
dom_changes_mark_restyle_children(
	struct dom_node *node)
{
	struct dom_node *child;
	int any;

	any = 0;
	for (child = node->first_child; child != NULL; child = child->next) {
		if (child->type == DOM_ELEMENT) {
			child->change |= DOM_CHANGED_RESTYLE;
			any = 1;
		}
	}
	if (any)
		change_mark_restyle(node, DOM_CHANGED_RESTYLE_BELOW);
}

/* Marks a node for a new layout of its box; one inside a shadow tree marks its host too, as any change in it does. */
void
dom_changes_mark_layout(
	struct dom_node *node)
{
	struct dom_node *anchor;
	int connected;

	anchor = change_anchor(node, &connected);
	if (!connected)
		return;
	change_mark(anchor, DOM_CHANGED_LAYOUT);
	if (anchor != node)
		change_mark(node, DOM_CHANGED_LAYOUT);
}

/* Tells whether a node is an HTML element a document may answer to by a name (an img, form, embed, iframe or object). */
static int
change_is_named_kind(
	const struct dom_node *node)
{
	const struct dom_element *element;

	if (node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)node;
	if (element->ns != DOM_NS_HTML)
		return 0;
	return element->tag == DOM_TAG_IMG || element->tag == DOM_TAG_FORM || element->tag == DOM_TAG_EMBED ||
	    element->tag == DOM_TAG_IFRAME || element->tag == DOM_TAG_OBJECT;
}

/* Tells whether a name is the ASCII word, in any case. */
static int
change_name_is(
	const struct vm_string *name,
	const char *ascii)
{
	size_t index;
	uint16_t unit;

	for (index = 0; ascii[index] != '\0'; index++) {
		if (index >= name->length)
			return 0;
		unit = vm_string_at(name, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		if (unit != (uint16_t)ascii[index])
			return 0;
	}
	return index == name->length;
}

/* Tells whether a name starts with the ASCII word (in any case) and has more after it. */
static int
change_name_has_prefix(
	const struct vm_string *name,
	const char *ascii)
{
	size_t index;
	uint16_t unit;

	for (index = 0; ascii[index] != '\0'; index++) {
		if (index >= name->length)
			return 0;
		unit = vm_string_at(name, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		if (unit != (uint16_t)ascii[index])
			return 0;
	}
	return name->length > index;
}

/*
 * Tells whether the layout or the paint reads an attribute of an element
 * itself (not by the element's style): the box is made of it, so its change
 * is one of the layout whatever the style comes out as.  An attribute of a
 * namespace and any attribute of an element that is not HTML are, as are
 * the attributes of the elements whose boxes are made of them (images,
 * media, controls, tables' columns and so on) and the ones that other
 * elements' layout reads by name.  The ones that only style can see (class,
 * style, id, aria-*, data-*, role, title, tabindex and anything a page of
 * its own makes up) are not; their change reaches the layout through a
 * style that came out different.
 *
 * A layout or a paint that reads an attribute of its own must have it in the
 * names below (or the element in the tags).
 *
 * An HTML <img>'s src, srcset and sizes are the exception: the layout reads
 * the decoded picture its selected source names (the sources of its srcset,
 * sizes and <picture>; page_image_of), so the page tells when it changes (the
 * recorder's scope compares the pictures and densities before and after,
 * the image's load marks one decoded at once).  A layout that comes to tell
 * an image on its way, a failed one and none apart (the alt text of a
 * broken image), must change that test, or bring the names back here.
 */
static int
change_attribute_direct(
	const struct dom_element *element,
	int ns,
	const struct vm_string *name)
{
	static const char *const names[] = {
		"src", "srcset", "sizes", "width", "height", "colspan", "rowspan", "span",
		"cols", "rows", "size", "start", "reversed", "value", "type", "open", "slot",
		"dir", "lang", "alt", "poster", "data", "placeholder", "controls", "checked",
		"selected", "multiple", "disabled", "contenteditable", "inert", "popover"
	};
	size_t index;

	/* A namespaced attribute, or any of an element of SVG or MathML (whose boxes read them as they like). */
	if (ns != DOM_NS_NONE || element->ns != DOM_NS_HTML)
		return 1;

	/* What only the style (and the scripts) can see, of any element except title on img and input. */
	if (change_name_is(name, "class") || change_name_is(name, "style") || change_name_is(name, "id") ||
	    change_name_is(name, "role") || change_name_is(name, "tabindex") ||
	    change_name_has_prefix(name, "aria-") || change_name_has_prefix(name, "data-"))
		return 0;
	if (change_name_is(name, "title") && element->tag != DOM_TAG_IMG && element->tag != DOM_TAG_INPUT)
		return 0;

	/* An image's sources: the page tells when the picture its box shows changes (above). */
	if (element->tag == DOM_TAG_IMG && (change_name_is(name, "src") || change_name_is(name, "srcset") || change_name_is(name, "sizes")))
		return 0;

	/* An attribute of the names the layout and the paint read. */
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		if (change_name_is(name, names[index]))
			return 1;
	}

	/* Any other attribute of an element made of its attributes. */
	switch (element->tag) {
	case DOM_TAG_IMG:
	case DOM_TAG_PICTURE:
	case DOM_TAG_SOURCE:
	case DOM_TAG_VIDEO:
	case DOM_TAG_AUDIO:
	case DOM_TAG_TRACK:
	case DOM_TAG_CANVAS:
	case DOM_TAG_EMBED:
	case DOM_TAG_OBJECT:
	case DOM_TAG_IFRAME:
	case DOM_TAG_FRAME:
	case DOM_TAG_INPUT:
	case DOM_TAG_TEXTAREA:
	case DOM_TAG_SELECT:
	case DOM_TAG_OPTION:
	case DOM_TAG_OPTGROUP:
	case DOM_TAG_DATALIST:
	case DOM_TAG_METER:
	case DOM_TAG_PROGRESS:
	case DOM_TAG_SLOT:
	case DOM_TAG_TEMPLATE:
	case DOM_TAG_LINK:
	case DOM_TAG_STYLE:
	case DOM_TAG_META:
	case DOM_TAG_BASE:
	case DOM_TAG_SCRIPT:
	case DOM_TAG_COL:
	case DOM_TAG_COLGROUP:
	case DOM_TAG_PARAM:
		return 1;
	default:
		break;
	}
	return 0;
}

/*
 * Finds the node a change of a node is recorded on, and whether it is in
 * the document's tree: the node itself when its ancestors reach the
 * document through children, otherwise the host of the shadow tree it is in
 * (the nearest to the document when they nest).
 */
static struct dom_node *
change_anchor(
	struct dom_node *node,
	int *connected)
{
	struct dom_node *anchor;
	struct dom_node *top;
	struct dom_shadow_root *shadow;

	/* Up to the root of the tree, and through the host of a shadow root. */
	anchor = node;
	top = node;
	for (;;) {
		top = dom_tree_root_changing(top);
		shadow = dom_shadow_of(top);
		if (shadow == NULL || shadow->host == NULL)
			break;
		anchor = &shadow->host->node;
		top = anchor;
	}

	/* Connected when the root is the document itself. */
	*connected = top == &node->document->node;
	return anchor;
}

/* Sets bits on a node as change_mark_content does; a layout bit is then one of the node's own box (DOM_CHANGED_BOX). */
static void
change_mark(
	struct dom_node *node,
	unsigned bits)
{
	/* A node marked for a new layout this way may have another box of its own. */
	if ((bits & DOM_CHANGED_LAYOUT) != 0U)
		bits |= DOM_CHANGED_BOX;
	change_mark_content(node, bits);
}

/* Sets bits on a node (style bits and layout bits, as given) and the matching *_BELOW bits on the nodes above it, through the hosts of the shadow trees it is in. */
static void
change_mark_content(
	struct dom_node *node,
	unsigned bits)
{
	struct dom_node *ancestor;
	unsigned below;
	unsigned was;

	/* Every mark is counted, whether or not the node had the bits (the lines of BROWSER_WATCH tell the changes that marked none). */
	if (bits != 0U)
		node->document->watch.marks++;

	/* The node's own bits (and its parent's count of children with bits). */
	was = node->change;
	node->change |= bits;
	if (node->change != was)
		change_recount(node, was);

	/* The bits of the ancestors that say something is below, up to one that has them already (all of its ancestors do). */
	below = 0U;
	if ((bits & DOM_CHANGED_STYLE_BITS) != 0U)
		below |= DOM_CHANGED_STYLE_BELOW;
	if ((bits & DOM_CHANGED_LAYOUT) != 0U)
		below |= DOM_CHANGED_LAYOUT_BELOW;
	if ((bits & DOM_CHANGED_PAINT) != 0U)
		below |= DOM_CHANGED_PAINT_BELOW;
	for (ancestor = change_above(node); ancestor != NULL; ancestor = change_above(ancestor)) {
		if ((ancestor->change & below) == below)
			break;
		was = ancestor->change;
		ancestor->change |= below;
		change_recount(ancestor, was);
	}
}

/*
 * Sets restyle bits on a node and DOM_CHANGED_RESTYLE_BELOW on every ancestor, through the hosts of the shadow trees it
 * is in, up to the root.  Unlike change_mark it does not stop at an ancestor that has the bit already: the walk that
 * brings styles current takes an element's bit below without visiting all that is below it (an element it does not go
 * into keeps its own), so an ancestor with the bit does not tell that the ones above it have it.  It stops only at the
 * node the document remembers (restyle_chain), which has the bit with every node above it; it then remembers the lowest
 * node it gave the bit, when the climb reached the document (one out of the document is not remembered).  While the walk
 * computes an element's style (restyle_computing), a node below the element climbs no higher than the element: the walk
 * has passed the nodes above it, and goes into the element next or leaves it with its marks.  The ancestors are found as
 * they are marked (a node out of the document is marked too, which only makes a walk visit more).
 */
static void
change_mark_restyle(
	struct dom_node *node,
	unsigned bits)
{
	struct dom_shadow_root *shadow;
	struct dom_document *document;
	struct dom_node *lowest;
	struct dom_node *at;

	/* The node, and the one remembered: what is above it is marked. */
	document = node->document;
	document->watch.marks++;
	node->change |= bits;
	if (node == document->restyle_chain)
		return;

	/* The bit below on the element whose style the walk is computing: the walk takes it as it goes into the element. */
	if (node == document->restyle_computing && (bits & ~DOM_CHANGED_RESTYLE_BELOW) == 0U)
		return;

	/* Each ancestor up to the node remembered, or up to the top: at the root of a tree, on to the host when it is a shadow root. */
	lowest = (bits & DOM_CHANGED_RESTYLE_BELOW) != 0U ? node : NULL;
	at = node;
	for (;;) {
		if (at->parent != NULL) {
			at = at->parent;
		} else {
			shadow = dom_shadow_of(at);
			if (shadow == NULL || shadow->host == NULL)
				break;
			at = &shadow->host->node;
		}
		if (at == document->restyle_chain) {
			if (change_chain_verifying())
				change_chain_verify(document, at);
			if (lowest != NULL)
				document->restyle_chain = lowest;
			return;
		}
		at->change |= DOM_CHANGED_RESTYLE_BELOW;
		if (at == document->restyle_computing)
			return;
		if (lowest == NULL)
			lowest = at;
	}

	/* The whole way up to the document: the lowest node marked has every node above it marked. */
	if (at == &document->node)
		document->restyle_chain = lowest;
}

/*
 * Takes the restyle bits below an element of its document's tree that the walk goes into (or past).  When the node the
 * document remembers is the element (or its shadow root), the node above the element is remembered instead: it and
 * every node above it have the bit still.  One found a few nodes above the element stays; any other is forgotten, as the
 * element may be above it.
 */
void
dom_changes_take_restyle_below(
	struct dom_node *node)
{
	struct dom_document *document;
	struct dom_node *remembered;
	struct dom_node *at;
	int steps;

	/* The bits. */
	node->change &= ~(DOM_CHANGED_RESTYLE_BELOW | DOM_CHANGED_RESTYLE_SUBTREE);

	/* Nothing remembered. */
	document = node->document;
	remembered = document->restyle_chain;
	if (remembered == NULL)
		return;

	/* The element (or its shadow root): the node above it. */
	if (remembered == node || (node->type == DOM_ELEMENT && remembered == ((struct dom_element *)node)->shadow_root)) {
		document->restyle_chain = change_above(node);
		return;
	}

	/* A node a few above the element keeps its bit; one not found there may be below the element. */
	at = node;
	for (steps = 0; steps < CHANGE_CHAIN_STEPS; steps++) {
		at = at->parent != NULL ? at->parent : change_above(at);
		if (at == NULL)
			break;
		if (at == remembered)
			return;
	}
	document->restyle_chain = NULL;
}

/*
 * Whether each climb that stops at the node a document remembers checks the nodes above it (BROWSER_RESTYLE_CHAIN_VERIFY
 * is 1), read once for the process: 0 before it is read, then 1 for no and 2 for yes.  The marks are set on the thread
 * that runs the page alone, which reads it without the once after it is known.
 */
static struct wb_once change_verifying_once = WB_ONCE_INIT;
static int change_verifying;

/* Reads whether the environment asks for the check, once. */
static void
change_chain_verifying_read(
	void *argument)
{
	const char *value;

	UNUSED_PARAMETER(argument);
	value = getenv("BROWSER_RESTYLE_CHAIN_VERIFY");
	change_verifying = value != NULL && strcmp(value, "1") == 0 ? 2 : 1;
}

/* Tells whether a climb that stops at the node a document remembers checks the nodes above it (BROWSER_RESTYLE_CHAIN_VERIFY is 1). */
static int
change_chain_verifying(void)
{
	if (change_verifying == 0)
		wb_once_run(&change_verifying_once, change_chain_verifying_read, NULL);
	return change_verifying == 2;
}

/* Checks that the node a document remembers and every node above it have the restyle bit below, up to the document; stops when one does not. */
static void
change_chain_verify(
	const struct dom_document *document,
	const struct dom_node *chain)
{
	const struct dom_node *at;
	unsigned steps;

	steps = 0;
	for (at = chain; at != NULL; at = change_above(at)) {
		if ((at->change & DOM_CHANGED_RESTYLE_BELOW) == 0U) {
			fprintf(stderr, "restyle-chain: the node %u above the one remembered has no restyle bit below\n", steps);
			abort();
		}
		if (at == &document->node)
			return;
		steps++;
	}
	fprintf(stderr, "restyle-chain: the node remembered is out of the document\n");
	abort();
}

/* The node above a node, as the restyle bits are climbed: its parent, or at the root of a shadow tree its host (NULL at the top). */
static struct dom_node *
change_above(
	const struct dom_node *node)
{
	struct dom_shadow_root *shadow;

	if (node->parent != NULL)
		return node->parent;
	shadow = dom_shadow_of(node);
	if (shadow == NULL || shadow->host == NULL)
		return NULL;
	return &shadow->host->node;
}

/* The shadow root of a node when it has bits of a kind (CHANGE_STYLE_KIND or CHANGE_LAYOUT_KIND), or NULL. */
static struct dom_node *
change_shadow(
	const struct dom_node *node,
	unsigned kind)
{
	struct dom_node *shadow;

	if (node->type != DOM_ELEMENT)
		return NULL;
	shadow = ((const struct dom_element *)node)->shadow_root;
	return shadow != NULL && (shadow->change & kind) != 0U ? shadow : NULL;
}

/*
 * Tells whether a change inside a shadow tree is one of the tree itself: a child of its root that came or went, a child not known
 * or one with a slot in it, or a slot that changed its name (the nodes of the host may go to other slots).
 */
static int
change_moves_shadow(
	const struct dom_node *node,
	enum dom_change_kind kind,
	const struct dom_node *child,
	const struct vm_string *attribute)
{
	const struct dom_node *inside;

	/* A slot changed its name. */
	if (kind != DOM_CHANGE_CHILDREN)
		return kind == DOM_CHANGE_ATTRIBUTE && (attribute == NULL || change_name_is(attribute, "name")) && dom_element_is(node, DOM_NS_HTML, DOM_TAG_SLOT);

	/* A child of the root, or one not known. */
	if (node->type != DOM_ELEMENT || child == NULL)
		return 1;

	/* A slot in the child's own tree (those of the shadow trees in it are given the nodes of their own hosts). */
	inside = child;
	for (;;) {
		if (dom_element_is(inside, DOM_NS_HTML, DOM_TAG_SLOT))
			return 1;
		if (inside->first_child != NULL) {
			inside = inside->first_child;
			continue;
		}
		while (inside != child && inside->next == NULL)
			inside = inside->parent;
		if (inside == child)
			return 0;
		inside = inside->next;
	}
}

/* Tells whether a node is an element that brings a style sheet: an HTML style or link, or an SVG style. */
static int
change_is_sheet(
	const struct dom_node *node)
{
	const struct dom_element *element;

	if (node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)node;
	if (element->ns == DOM_NS_HTML)
		return element->tag == DOM_TAG_STYLE || element->tag == DOM_TAG_LINK;
	if (element->ns == DOM_NS_SVG)
		return element->local_name != NULL && vm_string_equal_ascii(element->local_name, "style");
	return 0;
}

/*
 * Tells where a subtree (and the shadow trees in it) brings style sheets, by elements or adopted ones: CHANGE_SHEET_HERE for
 * its own tree, CHANGE_SHEET_BELOW for the shadow trees in it, and all of them, CHANGE_SHEET_DEEP too, for one too deep to tell.
 */
static unsigned
change_has_sheet(
	const struct dom_node *node,
	unsigned depth)
{
	const struct dom_node *child;
	const struct dom_element *element;
	unsigned found;
	unsigned below;

	/* The node itself. */
	found = 0U;
	if (change_is_sheet(node))
		found = CHANGE_SHEET_HERE;
	if (depth >= CHANGE_SCAN_DEPTH)
		return CHANGE_SHEET_HERE | CHANGE_SHEET_BELOW | CHANGE_SHEET_DEEP;

	/* Its shadow tree, whose sheets are the ones it adopted and its style elements'. */
	if (node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)node;

		/* A host's shadow tree. */
		if (element->shadow_root != NULL) {
			/* The sheets it adopted. */
			if (dom_adopted_sheets(element->shadow_root) != NULL)
				found |= CHANGE_SHEET_BELOW;

			/* The sheets of its nodes, which are below this one. */
			below = change_has_sheet(element->shadow_root, depth + 1U);
			if (below != 0U)
				found |= CHANGE_SHEET_BELOW | (below & CHANGE_SHEET_DEEP);
		}
	}

	/* Its children, until both places are known to have some. */
	for (child = node->first_child; child != NULL; child = child->next) {
		/* Both are known. */
		if ((found & (CHANGE_SHEET_HERE | CHANGE_SHEET_BELOW)) == (CHANGE_SHEET_HERE | CHANGE_SHEET_BELOW))
			break;

		/* The child's. */
		found |= change_has_sheet(child, depth + 1U);
	}

	/* Succeeded: where they are. */
	return found;
}

/*
 * Tells the change of sheets a change of a tree makes (a style or link element that changed, went in or out): in the
 * document's tree the engine is made again; in a shadow tree the tree's set is told (change_shadow_set).
 */
static void
change_record_sheets(
	struct dom_node *node,
	enum dom_change_kind kind,
	struct dom_node *child,
	struct dom_node *anchor,
	int connected)
{
	struct dom_document *document;
	unsigned found;

	/* A child came in or went out: what it brings, and a style element's own text going in or out. */
	document = node->document;
	if (kind == DOM_CHANGE_CHILDREN) {
		found = 0U;

		/* The sheets the child brings. */
		if (child != NULL)
			found = change_has_sheet(child, 0U);

		/* A style element whose own text changed. */
		if (change_is_sheet(node))
			found |= CHANGE_SHEET_HERE;

		/* The tree of the node has a change of sheets. */
		if ((found & CHANGE_SHEET_HERE) != 0U)
			change_sheet_in(node, anchor, connected);

		/* The sheets of the shadow trees below the child: its host's marks are the child's own. */
		if (connected && (found & CHANGE_SHEET_BELOW) != 0U)
			document->change_shadow_sheets = 1;

		/* Too deep to tell: every sheet is collected again. */
		if (connected && (found & CHANGE_SHEET_DEEP) != 0U)
			document->change_sheets = 1;

		/* The children are all there is to tell. */
		return;
	}

	/* The text of a style element. */
	if (kind == DOM_CHANGE_TEXT) {
		/* Only a text in an element with a sheet counts. */
		if (node->parent != NULL && change_is_sheet(node->parent))
			change_sheet_in(node->parent, anchor, connected);

		/* A text brings nothing else. */
		return;
	}

	/* Any attribute of an element with a sheet (media, type, disabled, href and the rest). */
	if (kind == DOM_CHANGE_ATTRIBUTE && change_is_sheet(node))
		change_sheet_in(node, anchor, connected);
}

/* Tells the change of the sheets of the tree a node is in (anchor and connected are the node's own). */
static void
change_sheet_in(
	struct dom_node *node,
	struct dom_node *anchor,
	int connected)
{
	struct dom_node *top;

	/* A shadow tree's set, in the document or not. */
	top = dom_tree_root(node);
	if (dom_shadow_of(top) != NULL) {
		change_shadow_set(top, anchor, connected);
		return;
	}

	/* The document's own sheets, when the node is in it. */
	if (connected)
		node->document->change_sheets = 1;
}

/*
 * A shadow tree's set of sheets may have changed: its root takes a new stamp, and in the document the engine is told to look,
 * the root's host is styled again with all below it, and the outermost host is laid out again.
 */
static void
change_shadow_set(
	struct dom_node *root,
	struct dom_node *anchor,
	int connected)
{
	struct dom_shadow_root *shadow;

	/* Taken even out of the document, so that a tree changed there and put back is noticed. */
	shadow = dom_shadow_of(root);
	shadow->sheets_stamp = dom_sheets_stamp_new();
	if (!connected)
		return;

	/* The engine compares the stamps; what the new set reaches is computed again. */
	root->document->change_shadow_sheets = 1;
	change_mark(&shadow->host->node, DOM_CHANGED_STYLE_SUBTREE);
	change_mark(anchor, DOM_CHANGED_LAYOUT);
}

/* Tells whether a subtree (and the shadow trees in it) has an HTML element of a tag (base, meta); too deep a tree says yes. */
static int
change_has_tag(
	const struct dom_node *node,
	enum dom_tag tag,
	unsigned depth)
{
	const struct dom_node *child;
	const struct dom_element *element;

	/* The node itself. */
	if (node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)node;
		if (element->ns == DOM_NS_HTML && element->tag == tag)
			return 1;
	}
	if (depth >= CHANGE_SCAN_DEPTH)
		return 1;

	/* Its shadow tree. */
	if (node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)node;
		if (element->shadow_root != NULL && change_has_tag(element->shadow_root, tag, depth + 1U))
			return 1;
	}

	/* Its children. */
	for (child = node->first_child; child != NULL; child = child->next) {
		if (change_has_tag(child, tag, depth + 1U))
			return 1;
	}
	return 0;
}

/* Tells whether a subtree (and the shadow trees in it) has an element that loads a resource of its own; too deep a tree says yes. */
static int
change_has_loader(
	const struct dom_node *node,
	unsigned depth)
{
	const struct dom_node *child;
	const struct dom_element *element;
	int loads;

	/* The node itself. */
	element = NULL;
	if (node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)node;
		loads = change_loads(element);
		if (loads)
			return 1;
	}
	if (depth >= CHANGE_SCAN_DEPTH)
		return 1;

	/* Its shadow tree. */
	if (element != NULL && element->shadow_root != NULL && change_has_loader(element->shadow_root, depth + 1U))
		return 1;

	/* Its children. */
	for (child = node->first_child; child != NULL; child = child->next) {
		if (change_has_loader(child, depth + 1U))
			return 1;
	}
	return 0;
}

/*
 * Tells whether an element loads a resource of its own: the elements the page's image list and media walk look for, and the
 * <source> and <track> children a media element or a picture chooses from.
 */
static int
change_loads(
	const struct dom_element *element)
{
	int use;

	/* The elements of HTML. */
	if (element->ns == DOM_NS_HTML) {
		return element->tag == DOM_TAG_IMG || element->tag == DOM_TAG_INPUT || element->tag == DOM_TAG_OBJECT ||
		    element->tag == DOM_TAG_EMBED || element->tag == DOM_TAG_IFRAME || element->tag == DOM_TAG_VIDEO ||
		    element->tag == DOM_TAG_AUDIO || element->tag == DOM_TAG_SOURCE || element->tag == DOM_TAG_TRACK;
	}

	/* An SVG image or use. */
	if (element->ns != DOM_NS_SVG)
		return 0;
	use = vm_string_equal_ascii(element->local_name, "use");
	return element->tag == DOM_TAG_IMAGE || use;
}

/* Tells whether a node is, or is under, an SVG element with an id (going up through SVG elements only); too deep a tree says yes. */
static int
change_svg_named(
	const struct dom_node *node)
{
	const struct dom_element *element;
	const struct vm_string *id;
	unsigned depth;

	for (depth = 0U; node != NULL; node = node->parent, depth++) {
		if (depth >= CHANGE_SCAN_DEPTH)
			return 1;
		if (node->type != DOM_ELEMENT)
			continue;
		element = (const struct dom_element *)node;
		if (element->ns != DOM_NS_SVG || node->parent == NULL || node->parent->type != DOM_ELEMENT ||
		    ((const struct dom_element *)node->parent)->ns != DOM_NS_SVG)
			return 0;
		id = dom_attribute_ascii(element, "id");
		if (id != NULL && id->length != 0U)
			return 1;
	}
	return 0;
}

/*
 * Tells whether a subtree going into a parent or taken out of it (which has no parent then) has an SVG element with an
 * id; too deep a tree says yes.
 */
static int
change_has_svg_id(
	const struct dom_node *node,
	const struct dom_node *parent,
	unsigned depth)
{
	const struct dom_node *child;
	const struct dom_element *element;
	const struct vm_string *id;

	if (node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)node;
		if (element->ns == DOM_NS_SVG && parent != NULL && parent->type == DOM_ELEMENT &&
		    ((const struct dom_element *)parent)->ns == DOM_NS_SVG) {
			id = dom_attribute_ascii(element, "id");
			if (id != NULL && id->length != 0U)
				return 1;
		}
	}
	if (depth >= CHANGE_SCAN_DEPTH)
		return 1;
	for (child = node->first_child; child != NULL; child = child->next) {
		if (change_has_svg_id(child, node, depth + 1U))
			return 1;
	}
	return 0;
}

/*
 * Tells whether a child going in or out of a parent changes neither a box nor
 * a style: a comment, a processing instruction, or text with no data.  No box
 * is made for them, :empty does not count them, and sibling selectors look at
 * elements only.  Text of a shadow host is not one of them (it is assigned to
 * a slot, which then shows no fallback), and nothing under an SVG element is
 * (the picture of the markup is made when the boxes are).
 */
static int
change_is_inert(
	const struct dom_node *parent,
	const struct dom_node *child)
{
	if (child->type == DOM_TEXT || child->type == DOM_CDATA_SECTION) {
		if (((const struct dom_character_data *)child)->data.length != 0)
			return 0;
		if (child->type == DOM_TEXT && parent->type == DOM_ELEMENT && ((const struct dom_element *)parent)->shadow_root != NULL)
			return 0;
	} else if (child->type != DOM_COMMENT && child->type != DOM_PROCESSING_INSTRUCTION) {
		return 0;
	}
	return !change_in_svg(parent);
}

/* Tells whether a node is, or is under, an SVG element that draws it in a picture (not the HTML inside a foreignObject); too deep a tree says yes. */
static int
change_in_svg(
	const struct dom_node *node)
{
	const struct dom_node *start;
	unsigned depth;

	/* The HTML inside a foreignObject has boxes of its own: it is not drawn in the picture (the foreignObject itself is). */
	start = node;
	for (depth = 0U; node != NULL; node = node->parent, depth++) {
		if (depth >= CHANGE_SCAN_DEPTH)
			return 1;
		if (node->type == DOM_ELEMENT && ((const struct dom_element *)node)->ns == DOM_NS_SVG)
			return node == start || ((const struct dom_element *)node)->tag != DOM_TAG_FOREIGNOBJECT;
	}
	return 0;
}

/*
 * Finds the inline svg whose picture draws a node: the outermost SVG element
 * at or above it, when that is an svg (its box is the picture of all inside
 * it).  NULL for a node under no SVG element, under one that is not an svg,
 * in too deep a tree, or in a shadow tree (where the paint bit is not set).
 */
static struct dom_node *
change_svg_picture(
	struct dom_node *node)
{
	struct dom_node *outermost;
	struct dom_node *start;
	unsigned depth;

	/* The walk up stops at a foreignObject: what is in it has boxes of its own, and is not drawn in the picture of the svg above. */
	start = node;
	outermost = NULL;
	for (depth = 0U; node != NULL; node = node->parent, depth++) {
		if (depth >= CHANGE_SCAN_DEPTH)
			return NULL;
		if (node->type == DOM_ELEMENT && ((const struct dom_element *)node)->ns == DOM_NS_SVG) {
			if (((const struct dom_element *)node)->tag == DOM_TAG_FOREIGNOBJECT)
				break;
			outermost = node;

			/* A switch with a foreignObject below it chooses among its children by their attributes: the choice is the svg's layout. */
			if (vm_string_equal_ascii(((const struct dom_element *)node)->local_name, "switch") && change_may_have_foreign(node))
				return NULL;
		}
	}
	if (outermost == NULL || ((const struct dom_element *)outermost)->tag != DOM_TAG_SVG || dom_shadow_of(dom_tree_root(outermost)) != NULL)
		return NULL;

	/* An SVG element with a foreignObject below it places the boxes of that: a change of it is one of the svg's layout. */
	if (start->type == DOM_ELEMENT && ((const struct dom_element *)start)->ns == DOM_NS_SVG && change_may_have_foreign(start))
		return NULL;
	return outermost;
}

/* Tells whether a subtree may have a foreignObject of the SVG namespace: not when the document never had one. */
static int
change_may_have_foreign(
	const struct dom_node *node)
{
	if (node->document == NULL || !node->document->svg_foreign_seen)
		return 0;
	return change_has_foreign(node, 0U);
}

/* Tells whether a subtree has a foreignObject of the SVG namespace; too deep a tree says yes. */
static int
change_has_foreign(
	const struct dom_node *node,
	unsigned depth)
{
	const struct dom_node *child;

	if (node->type == DOM_ELEMENT && ((const struct dom_element *)node)->ns == DOM_NS_SVG &&
	    ((const struct dom_element *)node)->tag == DOM_TAG_FOREIGNOBJECT)
		return 1;
	if (depth >= CHANGE_SCAN_DEPTH)
		return 1;
	for (child = node->first_child; child != NULL; child = child->next) {
		if (change_has_foreign(child, depth + 1U))
			return 1;
	}
	return 0;
}

/*
 * Tells whether an attribute of an inline svg is one its box is sized by: its width and height (the style has them too, as
 * presentation attributes) and its viewBox (the natural ratio).  Any other attribute of it changes only its picture, or its
 * style (which tells then whether a new layout is needed).
 */
static int
change_svg_sized_by(
	const struct vm_string *name)
{
	return change_name_is(name, "width") || change_name_is(name, "height") || change_name_is(name, "viewbox");
}

/*
 * Finds the inline svg whose picture draws the children of a node: the
 * svg change_svg_picture finds for an SVG element.  NULL for any other node
 * (the children of an HTML element have boxes, in a foreignObject too).
 */
static struct dom_node *
change_svg_children_picture(
	struct dom_node *node)
{
	if (node->type != DOM_ELEMENT || ((const struct dom_element *)node)->ns != DOM_NS_SVG)
		return NULL;
	return change_svg_picture(node);
}

/* Tells whether a subtree (and the shadow trees in it) has an SVG element; too deep a tree says yes. */
static int
change_has_svg(
	const struct dom_node *node,
	unsigned depth)
{
	const struct dom_node *child;

	if (node->type == DOM_ELEMENT && ((const struct dom_element *)node)->ns == DOM_NS_SVG)
		return 1;
	if (depth >= CHANGE_SCAN_DEPTH)
		return 1;
	if (node->type == DOM_ELEMENT && ((const struct dom_element *)node)->shadow_root != NULL &&
	    change_has_svg(((const struct dom_element *)node)->shadow_root, depth + 1U))
		return 1;
	for (child = node->first_child; child != NULL; child = child->next) {
		if (change_has_svg(child, depth + 1U))
			return 1;
	}
	return 0;
}

/* Clears the bits of a node that is out of the tree (and of what has bits below it, in the shadow trees there too). */
static void
change_clear_subtree(
	struct dom_node *root)
{
	struct dom_node *shadow;
	struct dom_node *node;
	unsigned bits;

	node = root;
	for (;;) {
		bits = node->change;
		node->change = 0U;
		change_recount(node, bits);

		/* Its shadow tree. */
		shadow = change_shadow(node, ~0U);
		if (shadow != NULL)
			change_clear_subtree(shadow);

		/* Below it, when something there has bits. */
		if ((bits & (DOM_CHANGED_STYLE_BELOW | DOM_CHANGED_LAYOUT_BELOW | DOM_CHANGED_PAINT_BELOW | DOM_CHANGED_RESTYLE_BELOW)) != 0U && node->first_child != NULL) {
			/* Its children's bits all go: so do its counts of them. */
			node->changed_style = 0U;
			node->changed_layout = 0U;
			node = node->first_child;
			continue;
		}

		/* The next node of the subtree, or the end. */
		for (;;) {
			if (node == root)
				return;
			if (node->next != NULL) {
				node = node->next;
				break;
			}
			node = node->parent;
		}
	}
}

/* Counts a child just linked under its parent (it may come with bits) in the parent's counts of children with bits. */
void
dom_changes_linked(
	struct dom_node *child)
{
	change_count(child->parent, child->change, 1);
}

/* Takes a child about to be unlinked from its parent out of the parent's counts of children with bits. */
void
dom_changes_unlinking(
	struct dom_node *child)
{
	change_count(child->parent, child->change, 0);
}

/* Tells a node's parent that the node came to have bits of a kind (style, or layout and paint) or lost them, from was to what it has now. */
static void
change_recount(
	struct dom_node *node,
	unsigned was)
{
	unsigned now;

	now = node->change;
	if (((was & CHANGE_STYLE_KIND) != 0U) != ((now & CHANGE_STYLE_KIND) != 0U))
		change_count(node->parent, CHANGE_STYLE_KIND, (now & CHANGE_STYLE_KIND) != 0U);
	if (((was & CHANGE_LAYOUT_KIND) != 0U) != ((now & CHANGE_LAYOUT_KIND) != 0U))
		change_count(node->parent, CHANGE_LAYOUT_KIND, (now & CHANGE_LAYOUT_KIND) != 0U);
}

/* Counts a child with bits (of the kinds in bits) in its parent's counts, or takes it out of them. */
static void
change_count(
	struct dom_node *parent,
	unsigned bits,
	int up)
{
	if (parent == NULL)
		return;
	if ((bits & CHANGE_STYLE_KIND) != 0U)
		change_count_step(&parent->changed_style, up);
	if ((bits & CHANGE_LAYOUT_KIND) != 0U)
		change_count_step(&parent->changed_layout, up);
}

/* One more child with bits, or one fewer; a count that reached DOM_CHANGED_UNCOUNTED stays there. */
static void
change_count_step(
	uint16_t *count,
	int up)
{
	if (*count == DOM_CHANGED_UNCOUNTED)
		return;
	if (up)
		(*count)++;
	else if (*count != 0U)
		(*count)--;
}

/*
 * Clears top-layer state (popover, modal dialog, fullscreen) and scroll offsets for a subtree removed from its document,
 * including shadow trees, and marks when the elements with a remembered size left it.
 */
static void
change_leave_top_layer(
	struct dom_node *root,
	unsigned depth)
{
	struct dom_element *element;
	struct dom_node *node;

	/* Walks every element in the removed subtree and recurses into shadow roots. */
	node = root;
	while (node != NULL) {
		if (node->type == DOM_ELEMENT) {
			element = (struct dom_element *)node;
			element->popover_open = 0;
			element->popover_invoker = NULL;
			element->dialog_modal = 0;
			element->fullscreen = 0;
			element->scroll_x = 0.0;
			element->scroll_y = 0.0;
			if (element->auto_sized != 0U)
				element->auto_left = node->document->remember_count + 1U;
			if (element->control != NULL)
				element->control->scroll_x = 0;
			if (element->shadow_root != NULL && depth < 64U)
				change_leave_top_layer(element->shadow_root, depth + 1U);
		}
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		if (node == root)
			node = NULL;
		else
			node = node->next;
	}
}
