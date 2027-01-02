/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The DOM: the node tree the parser builds, the
 * style and layout read and, later, scripts change.
 *
 * Every node is a cell of its document's heap and lives while something
 * reaches it: the tree, a script, the parser.  Names are atoms, so they
 * compare by pointer; an element also carries the number of its tag
 * (DOM_TAG_*) so the parser and the style can switch on it.  Text lives in
 * a growable buffer outside the heap, since the parser appends to it.
 */

#ifndef KEILAND_BROWSER_DOM_H
#define KEILAND_BROWSER_DOM_H

#include "vm/vm.h"

struct paint_box;
struct paint_list;
struct img_bitmap;

/* A script already prepared by the parser or by insertion is never run again. */
#define DOM_NODE_SCRIPT_STARTED 0x0001U

/* The script's force-async state is off: its async property was set, it gained an async attribute, or a fragment parser made it. */
#define DOM_NODE_SCRIPT_ORDERED 0x0002U

/*
 * A link's (or a style element's) sheet has loaded (or failed) and its load or error event has been queued; cleared when the
 * link's rel, href or disabled changes, or the element leaves the document, so that its event comes again.
 */
#define DOM_NODE_LINK_LOADED 0x0004U

/*
 * Made by a document's parser (not a fragment's) and, for a script, not given up by it: a style sheet it links blocks the
 * parser's scripts, and insertion does not prepare such a script.  A link loses it when its rel, href or media changes, or
 * when its media did not hold as the first script of a frame asked: the sheet it names from then on blocks none.
 */
#define DOM_NODE_PARSER_CREATED 0x0008U

/* A script of a frame's parser waited for the sheet the element names, whose media held then: it waits on, whatever they do later. */
#define DOM_NODE_SHEET_AWAITED 0x400000U

/* A style element whose inline sheet was refused by its document's Content-Security-Policy (cleared when re-admitted or removed from the document). */
#define DOM_NODE_STYLE_REFUSED 0x800000U

/* A parser-created style element in a policy-governed document awaiting initial judgment when closed (cleared when judged or removed from the document). */
#define DOM_NODE_STYLE_PENDING 0x1000000U

/* A custom element whose definition has a static formAssociated of true: a control of its form, listed, labelable and able to be disabled. */
#define DOM_NODE_FORM_CUSTOM 0x2000000U

/* A custom element whose definition's static disabledFeatures holds "shadow": no declarative shadow root is attached to it. */
#define DOM_NODE_CUSTOM_NO_SHADOW 0x4000000U

/*
 * The node has a custom element registry of its own, which its registry field holds (NULL there is the null registry).
 * Without it an element or a shadow root has the registry of its document: its window's global one, or null.
 */
#define DOM_NODE_REGISTRY_OWN 0x8000000U

/* The node was given the null registry and keeps it, wherever it moves. */
#define DOM_NODE_REGISTRY_KEEP 0x10000000U

/* A script moved the node into a template's contents, or took it out of them, whose inert document it stays of until it moves out again: a script element runs no more there. */
#define DOM_NODE_TEMPLATE_INERT 0x0010U

/* The node went into its document's list of kept subtrees once (dom_keep_removed); a mark left after it was let go only keeps more. */
#define DOM_NODE_KEPT 0x0020U

/*
 * What a selector asked of an element's place among its siblings when the style engine matched it, recorded on
 * the element (never cleared, so a mark may be left that no selector needs any more): whether it is the first
 * child (:first-child, :only-child), the last (:last-child, :only-child), the first or the last of its type
 * (:first-of-type, :last-of-type, :only-of-type), which element is just before it or the one before that (+, and
 * + after another +), and anything before it (~, a third +, or its place from the start: :nth-child(),
 * :nth-of-type()).  SCAN on a node says one of its children is marked PRECEDING or TYPE_FIRST.  OF on a node says one
 * of its children was matched with an :nth-child(of S) or :nth-last-child(of S): which of the children S matches
 * decides the places of them all.  FROM_END on a node says one of its children was matched with an :nth-last-child()
 * or :nth-last-of-type(): a child coming in or going out moves the places, counted from the end, of those before it.
 */
#define DOM_NODE_PLACE_FIRST 0x0040U
#define DOM_NODE_PLACE_LAST 0x0080U
#define DOM_NODE_PLACE_TYPE_FIRST 0x0100U
#define DOM_NODE_PLACE_TYPE_LAST 0x0200U
#define DOM_NODE_PLACE_PREVIOUS 0x0400U
#define DOM_NODE_PLACE_PREVIOUS2 0x0800U
#define DOM_NODE_PLACE_PRECEDING 0x1000U
#define DOM_NODE_PLACE_SCAN 0x2000U
#define DOM_NODE_PLACE_OF 0x4000U
#define DOM_NODE_PLACE_FROM_END 0x10000U

/*
 * The style engine asked a :has() of the element when it matched a selector that could match by it (never cleared,
 * as the places are not).  A style can hang on the answer of a :has() only on an element so marked: a change below
 * an element without the mark that changes what a :has() answers there restyles nothing.
 */
#define DOM_NODE_HAS_ASKED 0x8000U

/* An XML document's meta element whose pragma awaits its initial turn in document order. */
#define DOM_NODE_META_PENDING 0x20000U

/*
 * Subtree-presence flags propagated up to ancestors on insertion: whether the
 * node or a descendant is an HTML option, an image not yet scanned on
 * insertion (shadow-including), an HTML/SVG style or HTML link element, or an
 * HTML details element.
 */
#define DOM_NODE_HAS_OPTION 0x40000U
#define DOM_NODE_IMAGE_PENDING 0x80000U
#define DOM_NODE_HAS_STYLE 0x100000U
#define DOM_NODE_HAS_DETAILS 0x200000U
#define DOM_NODE_SUBTREE_MASK (DOM_NODE_HAS_OPTION | DOM_NODE_IMAGE_PENDING | DOM_NODE_HAS_STYLE | DOM_NODE_HAS_DETAILS)

/* The DOMTokenLists an element may have: of its class, of its part, of its rel, sandbox or for attribute, and of its blocking attribute. */
#define DOM_TOKEN_LISTS	4U

/* What the user is doing with an element, which selectors ask (:hover, :active, :focus, :focus-visible, :focus-within). */
#define DOM_USER_HOVER		0x1U
#define DOM_USER_ACTIVE		0x2U
#define DOM_USER_FOCUS		0x4U
#define DOM_USER_FOCUS_VISIBLE	0x8U
#define DOM_USER_FOCUS_WITHIN	0x10U

/* How many hashes of a local name a document counts the elements that wait for a custom element definition by. */
#define DOM_CUSTOM_BUCKETS 512U

/*
 * The kinds of node, numbered as the DOM's nodeType numbers them.
 */
enum dom_node_type {
	DOM_ELEMENT = 1,
	DOM_ATTRIBUTE = 2,
	DOM_TEXT = 3,
	DOM_CDATA_SECTION = 4,
	DOM_PROCESSING_INSTRUCTION = 7,
	DOM_COMMENT = 8,
	DOM_DOCUMENT = 9,
	DOM_DOCUMENT_TYPE = 10,
	DOM_DOCUMENT_FRAGMENT = 11
};

/*
 * The namespaces an element or attribute can be in.
 */
enum dom_namespace {
	DOM_NS_NONE,
	DOM_NS_HTML,
	DOM_NS_SVG,
	DOM_NS_MATHML,
	DOM_NS_XLINK,
	DOM_NS_XML,
	DOM_NS_XMLNS,
	DOM_NS_OTHER
};

/*
 * The rendering mode a document's DOCTYPE chose.
 */
enum dom_quirks {
	DOM_NO_QUIRKS,
	DOM_QUIRKS,
	DOM_LIMITED_QUIRKS
};

/* The content kind selects document-specific naming without a browsing context. */
enum dom_document_content {
	DOM_CONTENT_HTML,
	DOM_CONTENT_XML,
	DOM_CONTENT_XHTML,
	DOM_CONTENT_SVG
};

/*
 * The element names the engine knows, sorted in byte order (the lookup is
 * a binary search over dom_tag_names).  Names are the lower case forms;
 * an SVG element's tag is that of its name folded to lower case.
 */
enum dom_tag {
	DOM_TAG_UNKNOWN,
	DOM_TAG_A,
	DOM_TAG_ABBR,
	DOM_TAG_ACRONYM,
	DOM_TAG_ADDRESS,
	DOM_TAG_ANNOTATION_XML,
	DOM_TAG_APPLET,
	DOM_TAG_AREA,
	DOM_TAG_ARTICLE,
	DOM_TAG_ASIDE,
	DOM_TAG_AUDIO,
	DOM_TAG_B,
	DOM_TAG_BASE,
	DOM_TAG_BASEFONT,
	DOM_TAG_BDI,
	DOM_TAG_BDO,
	DOM_TAG_BGSOUND,
	DOM_TAG_BIG,
	DOM_TAG_BLINK,
	DOM_TAG_BLOCKQUOTE,
	DOM_TAG_BODY,
	DOM_TAG_BR,
	DOM_TAG_BUTTON,
	DOM_TAG_CANVAS,
	DOM_TAG_CAPTION,
	DOM_TAG_CENTER,
	DOM_TAG_CITE,
	DOM_TAG_CODE,
	DOM_TAG_COL,
	DOM_TAG_COLGROUP,
	DOM_TAG_DATA,
	DOM_TAG_DATALIST,
	DOM_TAG_DD,
	DOM_TAG_DEL,
	DOM_TAG_DESC,
	DOM_TAG_DETAILS,
	DOM_TAG_DFN,
	DOM_TAG_DIALOG,
	DOM_TAG_DIR,
	DOM_TAG_DIV,
	DOM_TAG_DL,
	DOM_TAG_DT,
	DOM_TAG_EM,
	DOM_TAG_EMBED,
	DOM_TAG_FIELDSET,
	DOM_TAG_FIGCAPTION,
	DOM_TAG_FIGURE,
	DOM_TAG_FONT,
	DOM_TAG_FOOTER,
	DOM_TAG_FOREIGNOBJECT,
	DOM_TAG_FORM,
	DOM_TAG_FRAME,
	DOM_TAG_FRAMESET,
	DOM_TAG_H1,
	DOM_TAG_H2,
	DOM_TAG_H3,
	DOM_TAG_H4,
	DOM_TAG_H5,
	DOM_TAG_H6,
	DOM_TAG_HEAD,
	DOM_TAG_HEADER,
	DOM_TAG_HGROUP,
	DOM_TAG_HR,
	DOM_TAG_HTML,
	DOM_TAG_I,
	DOM_TAG_IFRAME,
	DOM_TAG_IMAGE,
	DOM_TAG_IMG,
	DOM_TAG_INPUT,
	DOM_TAG_INS,
	DOM_TAG_ISINDEX,
	DOM_TAG_KBD,
	DOM_TAG_KEYGEN,
	DOM_TAG_LABEL,
	DOM_TAG_LEGEND,
	DOM_TAG_LI,
	DOM_TAG_LINK,
	DOM_TAG_LISTING,
	DOM_TAG_MAIN,
	DOM_TAG_MALIGNMARK,
	DOM_TAG_MAP,
	DOM_TAG_MARK,
	DOM_TAG_MARQUEE,
	DOM_TAG_MATH,
	DOM_TAG_MENU,
	DOM_TAG_MENUITEM,
	DOM_TAG_META,
	DOM_TAG_METER,
	DOM_TAG_MGLYPH,
	DOM_TAG_MI,
	DOM_TAG_MN,
	DOM_TAG_MO,
	DOM_TAG_MS,
	DOM_TAG_MTEXT,
	DOM_TAG_MULTICOL,
	DOM_TAG_NAV,
	DOM_TAG_NEXTID,
	DOM_TAG_NOBR,
	DOM_TAG_NOEMBED,
	DOM_TAG_NOFRAMES,
	DOM_TAG_NOSCRIPT,
	DOM_TAG_OBJECT,
	DOM_TAG_OL,
	DOM_TAG_OPTGROUP,
	DOM_TAG_OPTION,
	DOM_TAG_OUTPUT,
	DOM_TAG_P,
	DOM_TAG_PARAM,
	DOM_TAG_PICTURE,
	DOM_TAG_PLAINTEXT,
	DOM_TAG_PRE,
	DOM_TAG_PROGRESS,
	DOM_TAG_Q,
	DOM_TAG_RB,
	DOM_TAG_RP,
	DOM_TAG_RT,
	DOM_TAG_RTC,
	DOM_TAG_RUBY,
	DOM_TAG_S,
	DOM_TAG_SAMP,
	DOM_TAG_SCRIPT,
	DOM_TAG_SEARCH,
	DOM_TAG_SECTION,
	DOM_TAG_SELECT,
	DOM_TAG_SLOT,
	DOM_TAG_SMALL,
	DOM_TAG_SOURCE,
	DOM_TAG_SPACER,
	DOM_TAG_SPAN,
	DOM_TAG_STRIKE,
	DOM_TAG_STRONG,
	DOM_TAG_STYLE,
	DOM_TAG_SUB,
	DOM_TAG_SUMMARY,
	DOM_TAG_SUP,
	DOM_TAG_SVG,
	DOM_TAG_TABLE,
	DOM_TAG_TBODY,
	DOM_TAG_TD,
	DOM_TAG_TEMPLATE,
	DOM_TAG_TEXTAREA,
	DOM_TAG_TFOOT,
	DOM_TAG_TH,
	DOM_TAG_THEAD,
	DOM_TAG_TIME,
	DOM_TAG_TITLE,
	DOM_TAG_TR,
	DOM_TAG_TRACK,
	DOM_TAG_TT,
	DOM_TAG_U,
	DOM_TAG_UL,
	DOM_TAG_VAR,
	DOM_TAG_VIDEO,
	DOM_TAG_WBR,
	DOM_TAG_XMP,
	DOM_TAG_COUNT
};

/*
 * The kinds of form control (dom_control_kind): what the element draws and
 * how it takes the user's input.
 */
enum dom_control_kind {
	DOM_CONTROL_NONE,
	DOM_CONTROL_TEXT,
	DOM_CONTROL_PASSWORD,
	DOM_CONTROL_BUTTON,
	DOM_CONTROL_SUBMIT,
	DOM_CONTROL_RESET,
	DOM_CONTROL_CHECKBOX,
	DOM_CONTROL_RADIO,
	DOM_CONTROL_HIDDEN,
	DOM_CONTROL_TEXTAREA,
	DOM_CONTROL_SELECT,
	DOM_CONTROL_RANGE
};

/*
 * The part every node shares: its kind, its document and its place in the
 * tree.
 *
 * wrapper is the script's object for the node once a script has seen it,
 * and listeners the cell of its event listeners once one is added (both
 * the DOM binding's; the node keeps them alive, so a script's properties
 * and listeners on a node live as long as the node).
 */
struct dom_node {
	struct vm_cell cell;
#if VM_HEAP_NEW
	/* The script wrapper tied by vm_native_tie; matches struct vm_native.object. */
	vm_value native_object;
#endif
	uint16_t type;
	uint32_t flags;	/* DOM_NODE_* */
	/* What changed under the node since the style and layout last read it (DOM_CHANGED_*, change.c). */
	uint32_t change;
	/* How many children have style bits, and how many have layout or paint bits (change.c); DOM_CHANGED_UNCOUNTED: too many to count. */
	uint16_t changed_style;
	uint16_t changed_layout;
	struct dom_document *document;
	struct dom_node *parent;
	struct dom_node *first_child;
	struct dom_node *last_child;
	struct dom_node *previous;
	struct dom_node *next;
	struct vm_object *wrapper;
	/* SameObject children survives while its actual node remains reachable. */
	struct vm_object *children_collection;
	/* SameObject childNodes survives while its actual node remains reachable. */
	struct vm_object *child_nodes_collection;
	struct vm_cell *listeners;
	/* The binding's registered observer list of this node (NULL until a mutation observer registers on it). */
	struct vm_cell *observers;
};

/*
 * One attribute of an element: its local name (an atom), its namespace and
 * prefix (for attributes of foreign content), and its value.
 * Explicit namespace_uri retains arbitrary exact identity as a traced VM edge;
 * legacy built-in attributes use NULL and their canonical namespace class.
 */
struct dom_attribute {
	struct vm_string *name;
	struct vm_string *prefix;
	struct vm_string *value;
	struct vm_string *namespace_uri;
	int ns;
	/* The Attr a script has seen for this record, or NULL (it lives as long as the element). */
	struct dom_attr *attr;
};

/*
 * An Attr node.  It has neither a parent nor children.  While owner is set,
 * the owner's record holds the value; once the attribute is taken off its
 * element (or before it is put on one), self does.  The name, prefix and
 * namespaces of self never change during the Attr's life.
 */
struct dom_attr {
	struct dom_node node;
	struct dom_element *owner;
	struct dom_attribute self;
};

/*
 * The state of a form control the user can change, kept beside its
 * element (control.c).
 *
 * One is made the first time the user or the page changes the control,
 * and lives as long as its element (the element's finalizer frees it).
 * value is the control's value once dirty says it no longer follows the
 * element's value attribute (or a textarea's text); caret is an offset
 * into the value in UTF-16 units, and anchor the selection's other end (the
 * selection runs between them, none when they are equal; backward says the
 * caret is at its start, as setSelectionRange can ask of an empty one too).  checked is a checkbox's or radio
 * button's checkedness once checked_dirty says it no longer follows the
 * checked attribute.  The text an input method composes stands in the value
 * (compose_start and compose_length, below), drawn underlined there.
 *
 * The rest is what the display list last drew (drawn says it did), in
 * layout units in the document's coordinates: the text's unscrolled origin
 * and the content box's other dimensions, how far the text was scrolled to
 * the left to keep the caret in view, where the caret goes (its left, its
 * top and its height) and its color (0xAARRGGBB).  The page draws the caret
 * and turns a click into an offset with them.
 */
struct dom_control {
	struct wb_units value;
	int dirty;
	/* A change of the type or of a range's limits can establish the current value without setting the dirty flag. */
	int value_initialized;
	/* The user edited the value since change was last told of (or not needed), and the value it had before the first such edit. */
	int edited;
	struct wb_units unedited;
	/* Whether the selection has not moved since the user's last edit was recorded for undo, so that the next edit may join it. */
	int undo_open;
	/* How many times a script, a reset or a number's step made the value another one; an undo of an edit made before leaves the value. */
	uint32_t text_serial;
	/* The number of the last time this radio button had the focus (0: never): a group with nothing checked is entered with Tab where the focus was last. */
	uint64_t radio_entered;
	size_t caret;
	size_t anchor;
	int backward;
	/* Whether the caret, which is where a line wraps, shows at the end of the line before the wrap (else at the start of the one after). */
	int line_end;
	/* Where the arrows up and down keep the caret on lines of other lengths, from the lines' start (goal_set: whether they do). */
	int32_t goal_x;
	int goal_set;
	int checked;
	int checked_dirty;
	/* Group unchecking can establish current state without changing the dirty flag. */
	int checked_initialized;
	/* Independent input presentation state, initially false and copied by cloning. */
	int indeterminate;
	/* Whether the value was last changed by the user's edit (tooLong and tooShort hold only then); a script's value and a reset clear it. */
	int user_edited;
	/* Whether the input was a password field before its type changed: what it holds may be the password, shown, and is kept from the input method. */
	int was_password;
	/* Whether setCustomValidity gave the control a message that is not empty. */
	int custom_error;
	/* The flags (DOM_VALIDITY_*) a form-associated custom element gave itself with ElementInternals.setValidity (0: it is valid). */
	unsigned internals_flags;
	/* What the page's validity check keeps of the control (its compiled pattern and its last answers), and how to free it (NULL: nothing). */
	void *check_cache;
	void (*check_cache_free)(void *cache);
	/* The text an input method composes stands in the value: compose_length units at compose_start (none: 0), its chosen part from compose_begin to compose_cursor units into it. */
	size_t compose_start;
	size_t compose_length;
	size_t compose_begin;
	size_t compose_cursor;
	/* Whether the input method's cursor shows at compose_cursor: it does not with a chosen part, and an input method may hide it. */
	int compose_caret;
	/* Whether what is composed stands bare: on no ground and with no underline, in the control's own ink (an input method's end of KA_COMPOSE_BARE). */
	int compose_bare;
	/* What it took the place of, with the selection then and whether it may join the edit before: the undo's one entry is made of them when it ends. */
	struct wb_units compose_replaced;
	size_t compose_before_start;
	size_t compose_before_end;
	int compose_before_backward;
	int compose_open;
	/*
	 * Whether the page was told that an input method composes here (compositionstart) and not yet that it ended, and the
	 * text it was last told of, which compositionend tells again.
	 */
	int composing;
	struct wb_units composed;
	/* Whether a commit of the composition is being told to the page, whose listeners may end the composition again (which then commits nothing more). */
	int compose_ending;
	int drawn;
	int32_t scroll_x;
	int32_t content_x;
	int32_t content_y;
	int32_t content_width;
	int32_t content_height;
	int32_t caret_x;
	int32_t caret_top;
	int32_t caret_height;
	uint32_t caret_color;
	/* Set by the painting: no caret is drawn, as composed text on its grounds shows a chosen part or the input method hides its cursor. */
	int caret_off;
	/* The SameObject list of the control's labels, made when a script first asks for it. */
	struct vm_object *labels_collection;
	/*
	 * What the user or a script chose in a file input: the page's FileList (NULL: none was made yet), how many files it
	 * holds, and the first one's name.
	 */
	struct vm_object *files;
	size_t file_count;
	struct wb_units file_name;
	/* The fields a date or time input shows and the user fills (datetime.c), made when first asked for; NULL until then. */
	struct dom_datetime *datetime;
};

/* One entry of a form's past names map: a name that found exactly one of its elements. */
struct dom_past_name {
	struct vm_string *name;
	struct dom_element *element;
};

/*
 * A form's past names map, oldest entry first (a malloc'd array the form
 * owns), and the elements a name of the form is looked for among: its
 * controls and its images in tree order (another malloc'd array).  They are
 * the form's while its Document is members_document and that Document's
 * listed_generation is members_generation (members_document is NULL before
 * the first list).
 */
struct dom_past_names {
	size_t count;
	size_t capacity;
	struct dom_past_name *entries;
	size_t member_count;
	size_t member_capacity;
	struct dom_element **members;
	struct dom_document *members_document;
	uint32_t members_generation;
};

/*
 * What the layouts last reported of one property of an element that has a transition: a key of its value, the pass that reported it,
 * the kind of that value for a transition (bind_computed_smooth's: 0 for auto or a keyword, which none moves), and the pass before
 * which no transition runs from (0 when none: the pass whose walk made the record, or the pass that changed the value to or from one
 * that cannot be moved, or to one of another kind), the zoom of the document the key's value was under (css_style.zoom_base;
 * the key of a length changes with it, which is no change of the value), and what the key was taken of (0: the style the layout gave;
 * 1: the style without the element's @keyframes animations, which cover the value; 2: a value such an animation gave).
 *
 * property is the number the prelude knows it by; for a ::before's or ::after's transition the pseudo-element
 * (CSS_PSEUDO_ELEMENT_*) stands above DOM_TRANSITION_PSEUDO_SHIFT, and key holds the serial of the motion's run
 * the pass before saw (0 when none ran).
 */
#define DOM_TRANSITION_PSEUDO_SHIFT	16
struct dom_transition_record {
	int32_t property;
	uint32_t pass;
	double key;
	uint32_t born;
	uint32_t smooth;
	float zoom;
	uint32_t animated;
};

/* The states of an element with content-visibility auto: not judged yet (its content is skipped), shown (near the viewport, or holding the focus), or skipped. */
#define DOM_AUTO_NEW		0U
#define DOM_AUTO_SHOWN		1U
#define DOM_AUTO_SKIPPED	2U

/*
 * An element: its name, namespace and tag number, and its attributes (a
 * malloc'd array the element owns; the strings are traced through it).
 * content is a template's contents, a dom_template_content.  created is the
 * document's generation when the element was made, which orders its
 * content attributes' event handlers among the listeners scripts added.
 * control is a form control's state once it has one (control.c; NULL
 * otherwise), which the element owns.
 */
/*
 * The ARIA attributes that reflect elements (aria-activedescendant and the lists of IDs), numbered, and the elements a
 * script set for one of them (ariaControlsElements and the like), which the attribute's next change drops (shadow.c).
 */
#define DOM_ARIA_REFERENCE_COUNT 8U
struct dom_aria_reference {
	struct dom_aria_reference *next;
	unsigned kind;
	struct dom_element **elements;
	size_t count;
};

struct dom_element {
	struct dom_node node;
	struct vm_string *local_name;
	struct vm_string *prefix;
	/* Script-created namespace identity is traced independently of built-in IDs. */
	struct vm_string *namespace_uri;
	uint16_t ns;
	uint16_t tag;
	uint32_t created;
	/* The pass of the transition events of the last layout that showed the element: a box for it, or one below it when it is of display: contents (0 for none since it came into the document). */
	uint32_t transition_box_pass;
	/* The pass of the transition events in which a restyle changed the element's style for its animations alone (ticked), and for anything else (touched). */
	uint32_t transition_ticked;
	uint32_t transition_touched;
	/* Whether the element went out of the document since a layout last named its animation (named again, the animation starts anew). */
	uint8_t animation_left;
	/* Whether a <video> or <audio> went out of the document since its media was last looked at (back in and out within one task is seen). */
	uint8_t media_left;
	/* Whether a script gave the element an animation (Element.animate) that the page's motions keep: its style is computed alone, with them. */
	uint8_t animation_scripted;
	/* The states of the user's doings (DOM_USER_*) the page gave it (dom_element_set_user_state). */
	uint8_t user_state;
	struct dom_attribute *attributes;
	size_t attribute_count;
	size_t attribute_capacity;
	struct dom_node *content;
	/* The element's shadow root (a dom_shadow_root), or NULL. */
	struct dom_node *shadow_root;
	/* A style element made by new CSSStyleSheet() (it has a sheet while detached). */
	int constructed_sheet;
	/* Set when a document or a shadow root first adopts the constructed sheet of the element, and never cleared. */
	int sheet_adopted;
	struct dom_control *control;
	/* Inline declaration precision survives canonical attribute serialization until an external style mutation. */
	struct vm_string *inline_style_source;
	/* The nonce a script gave through the nonce property, or the one hidden from the attribute (NULL: the nonce attribute is the nonce). */
	struct vm_string *nonce;
	/* CSSOM's updating flag prevents its own attribute commit from reparsing rounded output. */
	int inline_style_updating;
	/* The pass of the animation events that last told the animations of the element while it was of display: contents. */
	uint32_t animation_contents_pass;
	/* The binding's cache of the inline declarations (an array of its own layout), or NULL. */
	struct vm_object *inline_style_cache;
	/* The custom element registry of an element whose node flags hold DOM_NODE_REGISTRY_OWN (NULL: the null registry). */
	struct vm_object *registry;
	/* Inline CSS state is traced opaquely; only binding state finalizes its C source model. */
	struct vm_cell *style_sheet;
	/* Cached stylesheet request decision for a <link> element (owned by the page layer; NULL until judged). */
	void *link_sheet_judge;
	void (*link_sheet_judge_free)(void *judge);
	/* Cached @import entries for a <style> or CSSOM-edited <link> element (owned by the page layer; NULL until judged). */
	void *style_imports;
	void (*style_imports_free)(void *imports);
	/* The binding's records of the SVG attributes scripts have asked for (a list), or NULL. */
	struct vm_cell *svg_reflect;
	/* A canvas keeps the 2D context object a script made for it (SameObject), which owns the picture. */
	struct vm_object *canvas_context;
	/* A form retains the SameObject wrapper for its live associated controls, a fieldset that of its listed elements. */
	struct vm_object *controls_collection;
	/* A form's past names map, made when it first remembers a name (form.c). */
	struct dom_past_names *past_names;
	/* Element.attributes retains one live indexed wrapper for this element. */
	struct vm_object *attributes_collection;
	/* A select retains its SameObject live native options wrapper. */
	struct vm_object *options_collection;
	/* Option selectedness separates script-owned state from its clean default attribute. */
	int option_selected;
	int option_dirty;
	/* The selectedness when the person last pressed in its list box, which a drag gives back and the release compares with. */
	int option_pressed;
	/* The current nearest select is traced and reconciled immediately after tree mutations. */
	struct dom_node *option_select;
	/* A select remembers an option it last left selected, so a change of its list can tell it still has one without walking it. */
	struct dom_node *select_selected;
	/*
	 * Table, section and row roots retain their distinct SameObject live wrappers; a map keeps its areas and a
	 * datalist its options in cells_collection, and a select its selected options in rows_collection.
	 */
	struct vm_object *bodies_collection;
	struct vm_object *rows_collection;
	struct vm_object *cells_collection;
	/* Script click suppresses recursion until its activation and callbacks finish. */
	int click_in_progress;
	/* A details toggle task is queued; it tells of every change since the element was open (1) or closed (0). */
	int toggle_pending;
	int toggle_was_open;
	/*
	 * The user interacted with the control (it fired change for the user) or tried to submit its form; a reset
	 * clears it.  :user-valid and :user-invalid read it.
	 */
	int user_validity;
	/* The page shows the element's picker (a select's list, an input's calendar), which :open reads; picker_told while that alone changes. */
	int picker_open;
	int picker_told;
	/* Native submission events suppress same-form reentrancy until dispatch completes. */
	int firing_submission_events;
	/* A form being reset fires no other reset event and resets nothing more until the reset ends. */
	int resetting;
	/* An output's default value once a script set its value (the form's reset gives it back), or NULL: its text is its default value. */
	struct vm_string *output_default;
	/*
	 * The states of a custom element's CustomStateSet, which :state() matches: the names joined with U+0000 before, between
	 * and after them, or NULL for none.  Replaced whole by the main thread outside styling, so a style thread reads one string.
	 */
	struct vm_string *custom_states;
	/* The text of a script element that needs no judgement as a trusted value (a trusted value's, or the parser's), kept in a document whose window requires them; NULL is none. */
	struct vm_string *script_text;
	/* A form whose entry list is being constructed submits nothing and builds no other list until it ends. */
	int constructing_entry_list;
	/* An image's load is watched for its load or error event once its source is first seen (not again while a new one waits to come near the viewport). */
	int image_watched;
	/*
	 * The location (its hash, with the CORS mode) of the picture an <img> last took while no img-src policy governed its
	 * document, which a policy that comes later leaves it; 0 for none, and once the element goes to another document.
	 */
	uint32_t image_ungoverned;
	/* The picture an <img> showed last (compared with the page's pictures before it is read) and its density: it stays while a new source is on its way. */
	const void *image_shown;
	float image_shown_density;
	/*
	 * A form's number once the parser gave it a control that is not its descendant, and that number in the control (0:
	 * none).  The form is looked for in the control's tree by it, so that neither keeps the other alive.
	 */
	uint32_t parser_form;
	/* An <img> with loading=lazy that came into view once (or was told to load): it no longer waits for it. */
	int image_lazy_released;
	/* The document generation just after the element was last made to choose its picture again by a change around it (a picture's source or its own going in), so that one change does it once. */
	uint32_t image_restart_generation;
	/*
	 * Whether a change of an <img>'s source, loading mode or picture waits to be taken up (only the image's load, when it
	 * looks at the element, takes it); whether a microtask is queued to take it up at the next checkpoint (after the
	 * script that made it, as HTML's stable state), and the count of drops of the agent's queue (vm_jobs_generation) when
	 * it was queued: a queue dropped since lost it.
	 */
	int image_update_queued;
	int image_update_job_queued;
	uint64_t image_update_generation;
	/* The document's url_epoch when the element was made, when its src, data or style attribute was last set (not by CSSOM's own commit), or when a style element's text last changed.  The element's URLs are resolved against the base URL of that epoch. */
	unsigned long url_epoch;
	/* A connected iframe retains its child realm until synchronous removal. */
	struct vm_cell *child_context;
	/* What an <object> or <embed> tells of the size of the SVG document it shows, as a picture with no pixels, or NULL (page/frame-load.c makes it; the element frees it). */
	struct img_bitmap *child_shape;
	/* Last attempted source and generation invalidate stale asynchronous responses. */
	struct vm_string *child_source;
	/* The source attribute as the last scan saw it, and where a script in the child navigated it (until the attribute changes). */
	struct vm_string *child_attribute;
	struct vm_string *child_navigation;
	/* Set when the documents that navigation leaves heard beforeunload already: the scan that starts it asks them no more. */
	int child_unload_asked;
	/*
	 * An <object>'s data attribute as a fetch of it was first judged, and how many policies its window had then: the
	 * ones its picture is asked of (page/images.c).  NULL before, and once it leaves its document.
	 */
	struct vm_string *object_data;
	size_t object_policies;
	/* The origin of the window that navigated it there (the embedder's struct bind_origin, allocated; NULL: its document's window). */
	void *child_initiator;
	/* The URL of the document that navigated it there, and the referrer policy it gave (a NET_REFERRER_*; 0: none); NULL: no referrer. */
	char *child_referrer;
	int child_referrer_policy;
	/*
	 * The referrerpolicy attribute (a NET_REFERRER_*, 0: none) as the load of the document the frame shows, or is
	 * about to, began, which says what of the documents around it location.ancestorOrigins hides; and whether it was
	 * noted at the insertion for a load that has not begun.
	 */
	int child_container_policy;
	int child_container_noted;
	/* Whether that navigation is a reload, which asks the server again, not only the cache (the next load takes it). */
	int child_revalidate;
	/* The form-action rules the navigation carries, which its redirects are asked of (allocated; NULL: none). */
	char *child_rules;
	/*
	 * What a form posted to the frame (the embedder's struct bind_post, one block that free() releases), until the load
	 * of that navigation sends it; NULL for a navigation that posts nothing.
	 */
	void *child_post;
	/*
	 * The session history of the frame: its entries (each with the origin of the document that made it) and the
	 * navigation its document left for, kept by the embedder; NULL for none.  A document sees only the entries of
	 * its own origin.
	 */
	void *frame_session;
	void (*frame_session_free)(void *session);
	/* The Navigation listeners a frame's initial about:blank document kept for the document that replaces it, and its origin. */
	struct vm_cell *frame_listeners;
	struct vm_string *frame_listeners_origin;
	uint64_t child_epoch;
	/* The epoch that installed a real child; an older context is not current fallback content. */
	uint64_t child_loaded_epoch;
	/* Distinguish an unobserved source from an attempted absent or empty source. */
	int child_load_seen;
	/* The next load of the source is a whole one: the frame could not go to the fragment in place. */
	int child_whole;
	/* The source attribute was given a value since a load last took it (the same value too, which loads again). */
	int child_set;
	/* The window proxy a frame element gives for a document its parent cannot reach, kept until the element leaves its document. */
	struct vm_cell *frame_proxy;
	/*
	 * The window the element's scripts were given that follows the frame, given again while the parent cannot reach
	 * the frame's document, and kept until the element leaves its document (NULL: none).
	 */
	struct vm_cell *frame_window;
	/*
	 * The thread an iframe's browsing context runs its tasks on, the
	 * embedder's (NULL: its document's thread), and whether the embedder
	 * refused it one (it has no browsing context then, until it leaves its
	 * document).
	 */
	void *frame_thread;
	int frame_refused;
	/*
	 * A slot's assigned nodes as they were last assigned (slot elements only): weak pointers that are only
	 * compared with the nodes assigned now, never read, so that a change can be signalled (shadow.c).
	 */
	const struct dom_node **slot_nodes;
	size_t slot_node_count;
	/* The elements a script set for ARIA attributes (NULL: none). */
	struct dom_aria_reference *aria_references;
	/* The DOMTokenLists a script asked for (NULL until then): of class, part, the element's rel, sandbox or for, and blocking. */
	struct vm_object *token_lists[DOM_TOKEN_LISTS];
	/* The CSSStyleDeclaration of the style attribute and the DOMStringMap of the data-* attributes a script asked for (SameObject; NULL until then). */
	struct vm_object *style_declaration;
	struct vm_object *dataset_map;
	/*
	 * A slot's manually assigned nodes, in the order HTMLSlotElement.assign() was given them, and the slot assign()
	 * last gave the element to (NULL: none).  A shadow tree with manual slot assignment shows these (shadow.c).
	 */
	struct dom_node **manual_nodes;
	size_t manual_count;
	struct dom_element *manual_slot;
	/* The tally of the page's frames the element holds one of (NULL: none). */
	void *frame_tally;
	/* The browsing context of another agent the iframe shows (the embedder's; NULL for none), whose number the frame's window proxy names. */
	void *frame_remote;
	/* That frame is loading a document (its parent's load waits for it). */
	int frame_remote_loading;
	/* The number windows of other agents name the iframe's browsing context by while it is the view's agent's (0: none given yet); never given again. */
	uint64_t frame_number;
	/* The place of the element's frame among the frames of its document, which stand in the order they came (0: none given yet, or the element left). */
	uint64_t frame_order;
	/* The target name of the iframe's browsing context (its window.name), and whether it has been taken from the name attribute yet. */
	struct vm_string *frame_name;
	int frame_named;
	/*
	 * What the browsing context of an inserted blank iframe, made later (by a script's first look at it, or a press in
	 * it), takes from the time of its insertion, as one made then would (the embedder's struct bind_frame_blank,
	 * allocated; NULL: nothing kept).  It is for the blank document that insertion loaded only.
	 */
	void *frame_blank;
	/* The same of the document that holds an iframe as the iframe was inserted, or its src or srcdoc set, for the load that source starts (taken by the load; NULL: none waits). */
	void *frame_source;
	/* How far a scroll container's content is scrolled, in CSS pixels (the document's is the page's). */
	double scroll_x;
	double scroll_y;
	/*
	 * A marquee's motion (DOM_MARQUEE_*), and its time in the page's milliseconds: when it began while it runs, how long
	 * it had run while it is stopped.
	 */
	int marquee_state;
	double marquee_time;
	/* Whether a popover is showing (in the top layer). */
	int popover_open;
	/*
	 * The element that showed this popover: a popovertarget or commandfor button, or the source of showPopover and
	 * togglePopover.  NULL while it is not shown, or when none did.  Tab's order puts the popover after it.
	 */
	struct dom_element *popover_invoker;
	/* The place the element took last in the top layer (a larger number is above), kept while a transition holds it there after it left. */
	int top_place;
	/* Whether the element is in the top layer as a modal dialog (showModal), not as a popover. */
	int dialog_modal;
	/*
	 * Whether the element is fullscreen (requestFullscreen): 0 no, 1 yes, or 2 the document element of a document with a
	 * fullscreen element below it, whose root does not scroll.  Any but the document element holds its place in
	 * the top layer in popover_open while it is, as neither a shown popover nor a dialog can be made fullscreen.
	 */
	int fullscreen;
	/* Whether the content of the element is shown while its content-visibility is auto (DOM_AUTO_*: what the page judged last). */
	uint8_t auto_state;
	/* What the last contentvisibilityautostatechange event of the element told (DOM_AUTO_*). */
	uint8_t auto_told;
	/*
	 * Which of the element's last remembered sizes are known (bit 0 the inline size, bit 1 the block size), and them: of the
	 * content box, in the element's own CSS pixels.  auto_left is the document's remember_count as the element left the
	 * document, plus 1 (0 while it did not): an update after that forgets them.
	 */
	uint8_t auto_sized;
	float auto_size[2];
	uint32_t auto_left;
	/* What a custom element definition made of the element (DOM_CUSTOM_*); :defined reads it. */
	int custom_state;
	/* The last position-try fallback that fit (1-based, 0 for the base position) and the list it was found in. */
	int anchor_last;
	uint32_t anchor_last_key;
	/* The properties of the element's transition the last layouts reported (a native array of the binding's, freed with the element). */
	struct dom_transition_record *transitions;
	size_t transition_count;
	size_t transition_capacity;
	/*
	 * What the page's search for its largest contentful paint has found of the element, which is not a candidate
	 * again: whether its text was (as a block's), and the picture it last found of it (an image's bitmap, or the
	 * URL atom of a background), which is only compared, never read.  0 and NULL until then.
	 */
	int paint_seen_text;
	const void *paint_seen_picture;
#if VM_HEAP_NEW
	/* The <source> a media record's choice last passed, kept while this element lives, and the hook telling the record when it dies. */
	struct dom_node *media_source;
	void *media_record;
	void (*media_lost)(void *record);
	/* The layout observers watching this element, kept alive by it and told when it dies. */
	struct vm_cell **layout_observers;
	size_t layout_observer_count;
	size_t layout_observer_capacity;
	void (*layout_observer_detach)(struct vm_cell *observer, struct dom_element *element);
#endif
};

/*
 * A template element's contents: a document fragment whose host is the
 * template it belongs to.  It has no parent; the host only answers the
 * host-including ancestor question and never joins the host's tree.
 */
struct dom_template_content {
	struct dom_node node;
	struct dom_element *host;
};

/*
 * A shadow root: a document fragment that is the root of an element's
 * shadow tree.  It has no parent; host is the element it belongs to and
 * mode says whether script may reach it from the host (open) or not
 * (closed).
 */
struct dom_shadow_root {
	struct dom_node node;
	struct dom_element *host;
	int closed;
	/* Whether a focus asked of the host goes to an element of the tree (delegatesFocus). */
	int delegates_focus;
	/* Whether cloning the host clones the tree (clonable), and whether getHTML may serialize it (serializable). */
	int clonable;
	int serializable;
	/* Whether the parser made the root from a template and no attachShadow() has taken it since (declarative). */
	int declarative;
	int slot_manual;
	/* The binding's SameObject styleSheets list. */
	struct vm_object *style_sheets;
	/* The custom element registry of a shadow root whose node flags hold DOM_NODE_REGISTRY_OWN (NULL: the null registry). */
	struct vm_object *registry;
	/* The constructed sheets the root adopted (NULL: none). */
	struct dom_adopted *adopted;
	/*
	 * Names the root's set of style sheets: a number never used twice in the process, taken anew each time the set may
	 * have changed (change.c), in the document or out of it.  An engine compares it with the one it kept.
	 */
	uint64_t sheets_stamp;
};

/*
 * The constructed sheets a document or shadow root adopted, as the style
 * elements that hold them, in the order they apply in.  Any number of roots
 * may have the same element, and a root may have it more than once; the
 * elements are in no tree.  A list is never changed: a root that adopts
 * other sheets is given another list.
 */
struct dom_adopted {
	struct vm_cell cell;
	size_t count;
	struct dom_element *elements[];
};

/*
 * Native Text, CDATA, Comment or PI owns a growable UTF16 character buffer.
 * Only PI has a target, traced with the node and its actual owner graph.
 */
struct dom_character_data {
	struct dom_node node;
	struct wb_units data;
	struct vm_string *target;
	/* The slot HTMLSlotElement.assign() last gave a text to (NULL: none). */
	struct dom_element *manual_slot;
};

/*
 * A DOCTYPE node: its name and identifiers (empty strings when absent).
 */
struct dom_doctype {
	struct dom_node node;
	struct vm_string *name;
	struct vm_string *public_id;
	struct vm_string *system_id;
};

/*
 * A subtree taken out of a document's trees that the document keeps, the serial it went at (dom_detach_serial), and
 * how many nodes and character units (outside the heap) it holds.
 */
struct dom_kept {
	struct dom_node *node;
	uint64_t serial;
	size_t nodes;
	size_t units;
};

/* How many distinct names of changed attributes and style properties a document keeps for the lines of BROWSER_WATCH, and their room with the NUL. */
#define DOM_WATCH_NAMES		8U
#define DOM_WATCH_NAME_MAX	80U

/*
 * What changed in a document since it was last read, for the line of
 * BROWSER_WATCH about a frame's layout (change.c counts it only while the
 * lines are asked for): how many changes of each kind, how many of them
 * marked nothing, and the names of the elements and attributes (or style
 * properties) changed.  It holds no value, text, class name, id or address.
 * The bytes go with the document.
 */
struct dom_change_watch {
	/* Every mark made (change_mark and change_mark_restyle), which tells whether a change marked anything. */
	uint32_t marks;
	uint32_t children;
	uint32_t text;
	uint32_t attributes;
	uint32_t states;
	uint32_t scrolls;
	uint32_t others;
	uint32_t unmarked;
	/* A style property was named for the next change of a style attribute, which is not named again. */
	int style_named;
	uint32_t name_count;
	char names[DOM_WATCH_NAMES][DOM_WATCH_NAME_MAX];
};

/*
 * A document: the root of a tree, the heap its nodes live in and its mode.
 *
 * generation grows with every change to a tree of the document (a node
 * inserted or removed, text or an attribute changed), so the page can tell
 * that its style and layout are out of date.  quiet_generation grows with
 * it for each change to a data-* attribute that attribute_styled (the
 * page's, called with attribute_styled_context; NULL when there is no
 * page) says neither a style sheet nor the element's own style attribute reads, for an attribute written with the
 * value it already has, and for a change of a tree that is not in the
 * document: such a change cannot change a style or a layout (a tree
 * that goes into the document is recorded then), and the page leaves
 * it out.
 *
 * compose_session grows each time the focus moves to another element and
 * each time the page itself ends what an input method was composing (a
 * click, a script's value), so the program can start its input
 * method's text input again and the input method drops its own composing.
 */
/* What the page's parser asks of the custom elements' binding (struct dom_document custom_parsed). */
enum dom_custom_parse {
	/* The element of a name, before its attributes are put on: *element is set to it, or left NULL when the name has no definition. */
	DOM_CUSTOM_PARSE_MAKE,
	/* Its attributes are on; *element is the element. */
	DOM_CUSTOM_PARSE_ATTRIBUTES,
	/* It is in the tree; *element is the element. */
	DOM_CUSTOM_PARSE_CONNECT
};

/*
 * What a scroller held in place at the end of a layout: the scroller (the container's element, or the document for a
 * frame's viewport), the element held (only compared, never read: it may be gone), its top in the content in layout units,
 * and what of the styles would make a move the page's own.
 */
struct dom_scroll_anchor {
	const struct dom_node *scroller;
	const struct dom_node *node;
	int32_t top;
	uint64_t path;
};

struct dom_document {
	struct dom_node node;
	/* A child browsing context stays alive while any node reaches its Document. */
	struct vm_cell *context;
	/* Binding view hooks are opaque to DOM; managed context traces their owner. */
	void *view;
	/* How far a frame's document is scrolled, in its CSS pixels (the page's own document scrolls with the page). */
	double scroll_x;
	double scroll_y;
	/* The anchors of the scrolled containers of the last layout, and of a frame's viewport (malloc; layout/scroll-anchor.c). */
	struct dom_scroll_anchor *scroll_anchors;
	size_t scroll_anchor_count;
	/* Whether the page's next layout leaves its scroll as it is: an element went into or out of the flow since the last one. */
	int scroll_anchor_off;
	void (*removed)(struct dom_document *document, struct dom_node *node);
	/*
	 * Whether a modal dialog or a fullscreen element took a place in the top layer of this document since a look
	 * last found none (0: none is looked for), and the element that blocks the document, as dom_document_modal
	 * found it at the generation modal_generation (modal_known: it was looked for).  modal is read only while the
	 * generation is that one: taking an element out or changing its state grows it, so the pointer is never
	 * followed stale and the collector need not visit it.
	 */
	int modal_opened;
	struct dom_element *modal;
	uint32_t modal_generation;
	int modal_known;
	/* Whether a popover shown by an element may be in this document (0: none is looked for); a look that finds none clears it. */
	int popover_invoked;
	/*
	 * Told of a node inserted into one of the document's trees, with what is below it, once its links are complete
	 * (the page's; NULL: nobody).  It may not allocate, collect, run a script or change a tree.
	 */
	void (*inserted)(void *context, struct dom_node *node);
	void *inserted_context;
	/* Weak pre-removal registrations outlive either GC finalization order. */
	struct dom_removal_registry *removals;
	struct vm_heap *heap;
	/* Internal binding snapshots preserve script-created node realm identities. */
	struct vm_object *binding_prototypes;
	/* The cached DOMImplementation wrapper remains identical while reachable. */
	struct vm_object *implementation;
	/* SameObject links retains one live query rooted at this Document. */
	struct vm_object *links_collection;
	/* SameObject forms retains one live query rooted at this Document. */
	struct vm_object *forms_collection;
	/* SameObject images retains one live native HTML img query rooted at this Document. */
	struct vm_object *images_collection;
	/* SameObject scripts retains one live native HTML script query rooted at this Document. */
	struct vm_object *scripts_collection;
	/* SameObject all retains the live list of every element rooted at this Document. */
	struct vm_object *all_collection;
	/* SameObject anchors retains the live list of the HTML a elements that have a name. */
	struct vm_object *anchors_collection;
	/* SameObject embeds (and plugins) retains the live list of the HTML embed elements. */
	struct vm_object *embeds_collection;
	/* SameObject applets retains the empty list scripts get. */
	struct vm_object *applets_collection;
	/* The current native inline stylesheet query retains its SameObject wrapper. */
	struct vm_object *style_sheets;
	/*
	 * The custom element registry of the document, and whether it is its window's global one, which the elements and the
	 * shadow roots without a registry of their own have (none have one when it is not the global one).
	 */
	struct vm_object *registry;
	int registry_global;
	/* The constructed sheets the document adopted (NULL: none). */
	struct dom_adopted *adopted;
	/* Initial FontFaceSet.ready and its SameObject wrapper survive GC with this Document. */
	struct vm_object *font_set;
	struct vm_cell *font_ready;
	/* The function the set is told with when a face of the document begins to be fetched (NULL: the set was not asked for). */
	struct vm_cell *font_started;
	int fonts_settled;
	/* A frame's document the page laid out at least once (its fonts.ready waits for that layout). */
	int fonts_laid_out;
	/* Loaded Documents own their final URL and normalized declared MIME essence. */
	struct vm_string *resource_url;
	struct vm_string *resource_mime;
	/* The base URL a copy of a document without a window kept from the source, when not its URL (NULL: its URL). */
	struct vm_string *fallback_base;
	/* The URL of a frame's blank document when it is more than about:blank: with a query or a fragment, or another about: URL (NULL: about:blank). */
	struct vm_string *blank_url;
	/* A frame's blank document a navigation brought in place of another: it is not the frame's initial one. */
	int blank_navigated;
	/* The XML declaration's: the encoding it names (NULL: none) and standalone, and whether a script set the version of an HTML document. */
	struct vm_string *xml_encoding;
	int xml_standalone;
	int xml_version_set;
	/* What document.lastModified reads once last_modified_known: the response's Last-Modified time in milliseconds since 1970 (else the current time). */
	double last_modified;
	int last_modified_known;
	/* What document.referrer reads (NULL: the empty string): the Referer the document's request carried. */
	struct vm_string *referrer;
	/*
	 * The referrer policy of the document's requests (a NET_REFERRER_*; 0: none given): its response's
	 * Referrer-Policy header, then each valid <meta name=referrer> met.  meta_generation grows when a subtree
	 * with an HTML meta element goes in or out or a meta element's attribute changes; meta_scanned is the
	 * generation the policy was last read from the meta elements at.
	 */
	int referrer_policy;
	unsigned long meta_generation;
	unsigned long meta_scanned;
	/* The encoding the document was decoded from (a wb_encoding; 0 is UTF-8). */
	int character_set;
	/* The element the URL's fragment last named (:target), or NULL. */
	struct dom_node *target;
	enum dom_document_content content;
	enum dom_quirks quirks;
	uint32_t generation;
	uint32_t quiet_generation;
	/*
	 * shape_generation grows with every change that may change which nodes a tree holds or in what order (a node
	 * going in or out, the whole document, the adopted sheets, a subtree adopted away), in or out of the document,
	 * but not with an attribute, characters, a state, a scroll, a resource or an animation.  listed_generation grows
	 * with it and with every change of an attribute named class, name, href, id, form or type (or one not known).  The live lists remember
	 * a position as of the one their members follow (collection.c).
	 */
	uint32_t shape_generation;
	uint32_t listed_generation;
	/*
	 * Grows when an element of the document that loads a resource of its own (img, input, object, embed, iframe,
	 * video, audio, source, track, SVG image or use) may have gone in or out or moved, or the whole document changed:
	 * the page's lists of them hold while it stays.
	 */
	uint32_t loader_generation;
	/* The last number the parser gave a form of the document (0: it gave none). */
	uint32_t parser_forms;
	/*
	 * While keep_removed is set (dom_keep_removed), the subtrees taken out of the document's trees that a layout
	 * made before may hold (taken out of the document, or out of a subtree kept), oldest first: the document keeps
	 * them alive, as a layout keeps no node alive, and how many nodes and character units they hold.  kept_lost is the serial at which
	 * they were all let go and keeping stopped (too many, no memory, the heap full, or a node of the document taken
	 * to another one): a layout begun before it may hold nodes that are gone.
	 */
	struct dom_kept *kept;
	size_t kept_count;
	size_t kept_room;
	size_t kept_nodes;
	size_t kept_units;
	uint64_t kept_lost;
	int keep_removed;
	/* Grows only when what the lookup tables below hold may change: a subtree that goes in or out holds an HTML iframe or object or an element with a non-empty id, an attribute named id changes, or the whole document changes.  It is not a generation of the tree's shape in general: a child going in or out without those does not grow it. */
	uint32_t tree_generation;
	/* Grows only when which HTML iframe and object elements the trees hold, or where, may change: a subtree that goes in or out holds one, a child not known goes in or out, or the whole document changes (it grows with tree_generation, but not for an id). */
	uint32_t embed_generation;
	/* Grows when what an SVG reference by id (a <use>, a clip-path, a url(#id) paint) draws may change: an SVG element with an id goes in or out, an SVG element's id changes, or a node under an SVG element with an id changes (change.c). */
	uint32_t svg_reference_generation;
	/* Grows when which element an id names may change for an SVG reference: an SVG element with an id goes in or out, or an SVG element's id changes (change.c). */
	uint32_t svg_ids_generation;
	/* Grows when the markup an inline svg's picture is drawn from may change: a node in or under an SVG element changes, goes in or out, or a subtree with an SVG element goes into the document (change.c). */
	uint32_t svg_markup_generation;
	/* Of a frame's document: grows when a picture one of its elements shows comes or changes (page/images.c); the layout and the painting kept of the document are made again then, and no other. */
	uint32_t images_generation;
	/* Set, and never cleared, once an SVG foreignObject was made in the document, or nodes came from a document where one had (dom_adopt): without it no svg has the boxes of one. */
	int svg_foreign_seen;
	/* Set, and never cleared, once a marquee was made in the document or came into it: without it the page looks for none to move. */
	int marquee_seen;
	/*
	 * What a document that shows a PDF file holds for it (pdf/pdf-view.c; the DOM knows nothing of that module):
	 * its state and the function that lets it go (NULL: the document shows none).  pdf_release is called when the
	 * document's window is detached, when its page goes, and at last by the finalizer, so it waits for nothing and
	 * touches no cell; it clears these fields, and a second call does nothing.
	 */
	void *pdf;
	void (*pdf_release)(struct dom_document *document);
	/*
	 * Pushes into a display list what the box of the pages (pdf_box) shows, for the painting of the document, whose
	 * box place says where it is (NULL: none).  0 or an errno value.  Called while the page's thread waits for the
	 * painting; it does not wait for anything.
	 */
	int (*pdf_paint)(const struct dom_document *document, struct paint_list *list, const struct paint_box *box);
	/*
	 * Takes a fragment of the document's URL (with or without '#') as a place in the PDF: 1 when it names one, and
	 * then no element is looked for; 0 otherwise (NULL: the document shows no PDF).
	 */
	int (*pdf_fragment)(struct dom_document *document, const char *fragment, size_t length);
	/*
	 * The canvas that stands for all the pages of that document, and its natural size in layout units before the
	 * zoom, which the layout reads in place of the canvas's attributes (they cannot hold a size this large).  It is
	 * in 64 bits since a zoom below 1 lets it pass a layout_unit's range.  Only the engine writes them.  NULL: none.
	 */
	struct dom_element *pdf_box;
	int64_t pdf_box_width;
	int64_t pdf_box_height;
	/* The document's designMode: the whole of it is edited, but what a contenteditable takes out. */
	int design_mode;
	/* Set, and never cleared, once an element of the document got a form attribute, or came with one from another document (dom_adopt): without it no control names its form by an id. */
	int form_named_seen;
	/* Set, and never cleared, once an element of the document got a shadow root, or nodes came from a document where one had (dom_adopt). */
	int shadow_attached;
	/* Set, and never cleared, once a MutationObserver watched a node of the document, or one came with a watched node (dom_adopt). */
	int mutation_watched;
	/* The document a template's contents are of, made when first needed (NULL: none yet); template_inert is set in such a document, which is its own. */
	struct dom_document *template_owner;
	int template_inert;
	/*
	 * How many of the document's elements may wait for a custom element definition (HTML elements of a valid custom
	 * element name no definition has touched), by a hash of their local name (dom_custom_waiting).  An element is
	 * counted when it is made or adopted in, and no more when a definition touches it or it is adopted away, but
	 * not when it dies: a count may be too high (a definition then looks for elements it does not find), never too low.
	 */
	uint16_t custom_waiting[DOM_CUSTOM_BUCKETS];
	/* In such a document, the view of the document that made it, whose realm makes its nodes' objects (it has no view of its own); NULL: none. */
	void *template_view;
	/* Grows only when what the document's base URL is made of may change: a subtree that goes in or out holds an HTML base element, an HTML base element's attribute changes, or the whole document changes.  It stays 0 while no HTML base was ever in the document. */
	unsigned long base_generation;
	/*
	 * The first HTML base element of the tree that has an href (NULL: none), as of base_element_generation (a base_generation; 0: not
	 * found yet).  It is found again when base_generation grows, which every change that could make another element the first one, or
	 * take this one out of the tree, does.
	 */
	struct dom_element *base_element;
	unsigned long base_element_generation;
	/*
	 * Under a Content-Security-Policy of the document's window: the href of the first base element the policies were last asked
	 * about (UTF-8; NULL: none) and that element (compared only), whether they refused it (the base URL is then the document's own),
	 * and the URL of a violation still to be told on the page's thread (NULL: none).  Malloc'd; dom_lookup_release frees them.
	 */
	char *base_judged;
	const struct dom_element *base_judged_element;
	int base_refused;
	char *base_violation;
	/* Grows whenever the document's base URL may change: with base_generation, and when the page's own URL changes (pushState and replaceState). */
	unsigned long url_epoch;
	/*
	 * As a frame's document, what the page's image pass last loaded its elements against: its shape_generation, its url_epoch
	 * and the media of its window (images_frame_valid: they hold; 0 before the first pass and after one that failed or changed
	 * the tree).  While they stay, a watched <img> of the document is not loaded again (a change of its own source is taken
	 * up when it is made).
	 */
	uint32_t images_frame_shape;
	unsigned long images_frame_epoch;
	float images_frame_width;
	float images_frame_height;
	float images_frame_resolution;
	float images_frame_device_width;
	float images_frame_device_height;
	int images_frame_dark;
	int images_frame_scripting;
	int images_frame_valid;
	/* The HTML iframe and object elements of the tree, in shadow-including tree order, as of embedders_generation (an embed_generation, lookup.c). */
	struct dom_element **embedders;
	size_t embedder_count;
	size_t embedder_capacity;
	uint32_t embedders_generation;
	int embedders_valid;
	/* The last place given to a frame of the document (frame_order). */
	uint64_t frame_orders;
	/* The elements by their id, which follow every change of the tree while ids_valid is set (lookup.c). */
	struct dom_id_slot *ids;
	size_t id_capacity;
	size_t id_used;
	int ids_valid;
	/* How many passes on several threads read the table now: while it is not 0 a search does not make or write it (dom_lookup_ids_hold). */
	unsigned ids_held;
	/* The HTML img, form, embed, iframe and object elements the document answers to by a name (dom_named_key), in tree order, as of named_list_generation (a named_generation, lookup.c). */
	struct dom_element **named;
	size_t named_count;
	size_t named_capacity;
	uint32_t named_list_generation;
	int named_valid;
	/* The names of those elements by their hash, made with the list (lookup.c): each used slot gives an element of the list and which of its names (dom_named_key) has the hash. */
	struct dom_named_slot *named_slots;
	size_t named_slot_capacity;
	size_t named_slot_used;
	/* Grows when which elements the document answers to by a name, or where, may change: a subtree that goes in or out holds one, a child not known goes in or out, a name or id of such an element changes, or the whole document changes. */
	uint32_t named_generation;
	/* Set, and never cleared, once an element that has such a name went into the document's tree (an HTML document only). */
	int named_seen;
	/* The native view that shows those names as the document's own properties; the binding gives it, and it is put on the document's object once named_seen is set (lookup.c). */
	const struct vm_native_operations *named_operations;
	/* The elements of any namespace by their id, the first in tree order kept, as of any_ids_generation (a tree_generation; lookup.c): what a url(#id) names. */
	struct dom_id_slot *any_ids;
	size_t any_id_capacity;
	uint32_t any_ids_generation;
	int any_ids_valid;
	/*
	 * The number the page gave the document's web fonts (0: none), and the generation (plus one; 0: none) and number of
	 * sheets whose faces were declared for a frame's document.  font_media marks what the media that decide the
	 * document's faces answered when they were gathered (css_engine_font_media).
	 */
	uint32_t font_scope;
	uint32_t font_sheets;
	size_t font_sheet_count;
	uint64_t font_media;
	/* As a frame's document: no style element of it had an @import rule at the generation style_imports_generation. */
	int style_imports_none;
	uint32_t style_imports_generation;
	/* Whether the page judges which elements with content-visibility auto are near the viewport (else the content of all is shown). */
	uint8_t auto_judged;
	/* How many rendering updates kept the last remembered sizes of the document's elements. */
	uint32_t remember_count;
	/* The summary of the changes recorded since the style and layout last read them (change.c). */
	uint32_t change_sheets;
	/* A shadow tree's set of sheets may have changed: an engine compares the roots' stamps with those it kept. */
	uint32_t change_shadow_sheets;
	uint32_t change_full_style;
	uint32_t change_full_layout;
	uint32_t change_count;
	/* Grows each time the style pass takes the style bits (dom_changes_take_style): what was marked before it is marked no more. */
	uint32_t style_taken;
	/* What the lines of BROWSER_WATCH tell of the changes since the last layout of a frame's document (change.c). */
	struct dom_change_watch watch;
	/*
	 * A node in the document's tree that has DOM_CHANGED_RESTYLE_BELOW, as every node above it has (through the hosts of
	 * the shadow trees it is in), or NULL: marking a node for the walk that brings styles current stops climbing there
	 * (change.c).  It is forgotten at every change of the document; when the walk takes the bit from it, the node above it
	 * is remembered instead, and when the walk takes the bit from another node it stays only if it is found a few nodes
	 * above that one.  It does not keep the node alive (a node in the tree is kept by the tree).
	 */
	struct dom_node *restyle_chain;
	/*
	 * The root of the tree the node root_below is in, which the last long walk up found (dom_tree_root_changing), or both NULL.
	 * They do not keep the nodes alive: only a node that has a parent is compared with root_below, and the links that could
	 * give one of that address another root forget them.
	 */
	const struct dom_node *root_below;
	struct dom_node *root_above;
	/*
	 * The element whose style the walk that brings styles current is computing now, or NULL: a node below it that is marked
	 * for the walk then gives the bit below to the nodes up to the element, not above it (change.c).
	 */
	struct dom_node *restyle_computing;
	/*
	 * Tells what a change of an element's attribute (the name given, and the value it had: the dom_attribute_absent for one it
	 * did not have, NULL when it is not known), of its state (kind), or of its children (the child that came in or went out,
	 * NULL when it is not known) can restyle; NULL: everything below it (DOM_RESTYLE_*).  It may mark other elements for a new
	 * style (dom_changes_mark_style), and it runs before anything can be collected, so the strings it is given are good.
	 */
	unsigned (*change_scope)(void *context, struct dom_element *element, int kind, const struct vm_string *attribute, struct dom_node *child, const struct vm_string *old_value);
	void *change_scope_context;
	/* The states of the user's doings (DOM_USER_*) the sheets of its style engine name (0: none, or not told yet). */
	unsigned user_states;
	/* While a change of those states is told to change_scope: the ones that came or went. */
	unsigned user_changing;
	/* While a child's removal is told to change_scope: nonzero when it left with some of those states, which the page took from all in it before. */
	unsigned user_left;
	/* While a child's removal is recorded: the child, and the node that followed it (NULL for the last), which tell its place. */
	struct dom_node *removing;
	struct dom_node *removing_next;
	/* Nonzero while a node moves inside its tree (moveBefore): it goes out and comes in at once, and what it holds stays as it is. */
	int moving;
	/* While a change of a text's data is recorded: the text, and whether its data was empty before (which :empty asks). */
	struct dom_node *text_changing;
	int text_was_empty;
	/* Told of a node that was taken out of the document's tree (with everything below it), so the style engine drops what it kept for it; NULL: nobody. */
	void (*change_removed)(void *context, struct dom_node *node);
	/*
	 * Tells how a control stands to the :valid and :invalid of the document's sheets now: 0 when it is neither or no sheet
	 * asks, 1 valid, 2 invalid, and less than 0 when that is not known.  NULL (no style was computed yet): it is not known.
	 * It may not allocate a VM cell, collect, run a script or change a tree.
	 */
	int (*control_validity)(void *context, struct dom_element *element);
	void *control_validity_context;
	int (*attribute_styled)(void *context, const struct dom_element *element, const struct vm_string *name);
	void *attribute_styled_context;
	uint32_t compose_session;
	/* Ordinary attribute commits lend snapshots until this hook roots them before allocating. */
	int (*attribute_changed)(struct dom_document *document, struct dom_element *element, struct vm_string *name, int ns, struct vm_string *namespace_uri, struct vm_string *old_value);
	/*
	 * Asked by the page's parser to build a custom element of a hyphenated name as it reads it (DOM_CUSTOM_PARSE_*),
	 * with the cover of the parse; NULL in a document without a window, and not passed on to a template's contents.
	 * registry is the registry the element is built by (DOM_CUSTOM_PARSE_MAKE; NULL: the document's global one).
	 */
	int (*custom_parsed)(struct vm_cover cover, struct dom_document *document, int step, struct vm_string *name, struct vm_object *registry, struct dom_element **element);
	/*
	 * Told of each node the page's parser puts into the tree (removed 0) or takes out of it (removed 1), with the siblings
	 * the node had there, so that the mutation observers get their records; NULL in a document without a window.
	 */
	int (*children_parsed)(struct dom_document *document, struct dom_node *parent, struct dom_node *node, int removed, struct dom_node *previous, struct dom_node *next);
	/*
	 * Asks the content security policy of a document whether an element's style attribute may give it declarations:
	 * *admitted is 0 when it is refused.  NULL says the document is under no policy, which is the only flag there is.
	 * The binding installs it once its window holds a policy.  It may make VM cells and queues what it tells of a
	 * violation, but runs no script.
	 */
	int (*style_admitted)(struct dom_document *document, struct dom_element *element, const struct vm_string *text, int *admitted);
	/*
	 * input_type_before holds the type an input had while its type attribute is being changed.  color_sanitize writes a
	 * color field's value in its form, by CSS; the binding installs it for a document with a window (NULL: a color stays
	 * as it is).
	 */
	int input_type_before;
	int (*color_sanitize)(struct wb_units *units);
	/* Nonzero once the document's window holds a Content-Security-Policy that governs style elements. */
	int style_elem_governed;
	/* Nonzero once the document's window requires trusted values: its parsers keep the text of the scripts they leave unstarted. */
	int script_texts_kept;
	/* The empty string the nonce attributes of connected elements take, once a header gave the document a Content-Security-Policy (NULL: they stay). */
	struct vm_string *nonce_hidden;
	/* Nonzero while document-order XML script and meta execution is walking this document. */
	int xml_scripts_running;
	/*
	 * Told of a slot whose assigned nodes changed (the DOM standard's signal a slot change); NULL: nobody.  It is
	 * called in the middle of a change of the tree: it may not allocate a VM cell, collect, run a script or change a tree.
	 */
	void (*slot_changed)(struct dom_document *document, struct dom_element *slot);
	/*
	 * Told of a select that markup or a change of the tree chose an option of (a selected attribute that took effect, a
	 * chosen option that came into it, the parser's among them); NULL: nobody.  It is called in the middle of a change of
	 * the tree: it may not allocate a VM cell, collect, run a script or change a tree.
	 */
	void (*select_chosen)(struct dom_document *document, struct dom_element *select);
};

/*
 * One entry of a document's table of ids: a hash, how many elements have an
 * id of that hash (0: the entry is free) and the first of them in tree order
 * that has the id last looked for (NULL: not known).  several tells whether
 * another element has that one's id too (DOM_ID_*).  The table of the first
 * elements (any_ids) has an entry for each id, and always its first element.
 */
#define DOM_ID_UNKNOWN	0U
#define DOM_ID_SINGLE	1U
#define DOM_ID_SEVERAL	2U
struct dom_id_slot {
	uint32_t hash;
	uint32_t count;
	struct dom_element *element;
	uint32_t several;
};

/*
 * A slot of a document's table of the names it answers to: the hash of a
 * name, and the position of its element in the document's list of them
 * times two, plus which name it is (0 for the name, 1 for the id); an entry
 * of DOM_NAMED_EMPTY is a free slot.
 */
#define DOM_NAMED_EMPTY	UINT32_MAX
struct dom_named_slot {
	uint32_t hash;
	uint32_t entry;
};

/*
 * A walk over the HTML iframe and object elements of a document in shadow-including tree
 * order.  It reads the document's list of them while the tree is not
 * changed, and follows the live links, as a walk of the tree does, from the
 * moment it is (or when no list could be made).
 */
struct dom_embedder_cursor {
	struct dom_document *document;
	struct dom_element *last;
	size_t index;
	uint32_t generation;
	int cached;
};

/* Separately allocated weak subscriptions own a token, never their GC context. */
struct dom_removal_subscription;

/* Callbacks repair C state only: no allocation, GC, tree mutation or registry changes. */
int dom_removal_subscribe(struct dom_document *document, void *context, void (*notify)(void *context, struct dom_node *node), struct dom_removal_subscription **subscription);
void dom_removal_unsubscribe(struct dom_removal_subscription *subscription);
void dom_removal_set_root(struct dom_removal_subscription *subscription, struct dom_node *root);
int dom_removal_matches_document(const struct dom_removal_subscription *subscription, const struct dom_document *document);
void dom_removal_rebind_root(struct dom_removal_subscription *subscription, struct dom_node *root);
int dom_removal_prepare(struct dom_document *document);
int dom_removal_move_root(struct dom_node *root, struct dom_document *document);
void dom_removal_notify(struct dom_document *document, struct dom_node *node);
void dom_removal_set_updates(struct dom_removal_subscription *subscription, void (*inserted)(void *context, struct dom_node *node), void (*data)(void *context, struct dom_node *node, size_t offset, size_t removed, size_t added));
void dom_insertion_notify(struct dom_document *document, struct dom_node *node);
void dom_data_notify(struct dom_document *document, struct dom_node *node, size_t offset, size_t removed, size_t added);
void dom_removal_set_split(struct dom_removal_subscription *subscription, void (*split)(void *context, struct dom_node *node, struct dom_node *created, uint32_t offset));
void dom_split_notify(struct dom_document *document, struct dom_node *node, struct dom_node *created, uint32_t offset);
void dom_removal_set_merge(struct dom_removal_subscription *subscription, void (*merge)(void *context, struct dom_node *node, struct dom_node *merged, size_t offset));
void dom_merge_notify(struct dom_document *document, struct dom_node *node, struct dom_node *merged, size_t offset);
void dom_removal_release(struct dom_document *document);

/* The lookups the tree's shape allows to remember (lookup.c). */
struct dom_element *dom_embedder_first(struct dom_embedder_cursor *cursor, struct dom_document *document);
struct dom_element *dom_embedder_next(struct dom_embedder_cursor *cursor);
struct vm_string *dom_embedder_source(const struct dom_element *element);
/* Whether an attribute of that name is the one dom_embedder_source reads now, and is there. */
int dom_embedder_source_named(const struct dom_element *element, const struct vm_string *name);
/* Notes that source, the element's source attribute, is taken: nothing is left to load from it. */
void dom_embedder_source_take(struct dom_element *element, struct vm_string *source);
int dom_document_named_id(struct dom_document *document, const struct vm_string *name, struct dom_element **first, unsigned *count);
/* What dom_lookup_affected_by finds in a subtree: an HTML iframe or object, an element with an id, an element a document answers to by a name. */
#define DOM_LOOKUP_EMBEDDER	0x1U
#define DOM_LOOKUP_ID		0x2U
#define DOM_LOOKUP_NAMED	0x4U
unsigned dom_lookup_affected_by(const struct dom_node *root);
void dom_lookup_inserted(struct dom_document *document, struct dom_node *child);
/* The table of ids: what a subtree that came in or went out, or an id that changed, makes of it (change.c calls them), and the first element below a node with an id. */
void dom_lookup_ids_subtree(struct dom_document *document, struct dom_node *child, int in);
void dom_lookup_ids_changed(struct dom_element *element, const struct vm_string *old_value);
/* Keeps the table of ids of a node's document from being made or written by a search while several threads read the tree, and lets it be again. */
void dom_lookup_ids_hold(const struct dom_node *node);
void dom_lookup_ids_release(const struct dom_node *node);
int dom_lookup_id_below(const struct dom_node *root, const struct vm_string *value, size_t start, size_t end, struct dom_element **first, int *several);
struct vm_string *dom_named_key(const struct dom_element *element, int which);
int dom_document_named(struct dom_document *document, struct vm_string *name, struct dom_element **first, unsigned *count);
void dom_lookup_named_seen(struct dom_document *document);
int dom_document_first_id(struct dom_document *document, const char *name, struct dom_element **element);
void dom_lookup_release(struct dom_document *document);

/*
 * The shadow trees getHTML() writes as declarative shadow roots: every serializable one when serializable is set,
 * and those named.
 */
struct dom_serialize_shadows {
	int serializable;
	struct dom_node *const *roots;
	size_t root_count;
};

/* The HTML serialization of nodes (serialize.c). */
int dom_serialize_children(const struct dom_node *node, int scripting, struct wb_units *out);
int dom_serialize_node(const struct dom_node *node, int scripting, struct wb_units *out);
int dom_serialize_html(const struct dom_node *node, int scripting, const struct dom_serialize_shadows *shadows, struct wb_units *out);
int dom_element_is_void(const struct dom_element *element);

/* The XML serialization of a node, or with self 0 of its children (serialize-xml.c). */
int dom_serialize_xml(const struct dom_node *node, int self, struct wb_units *out);

/* Documents and nodes (node.c). */
struct dom_document *dom_document_create(struct vm_heap *heap);
struct dom_element *dom_element_create(struct dom_document *document, int ns, struct vm_string *local_name, struct vm_string *prefix);
struct dom_node *dom_text_create(struct dom_document *document, const uint16_t *units, size_t length);
struct dom_node *dom_comment_create(struct dom_document *document, const uint16_t *units, size_t length);

/* Native XML factories copy caller-owned C data and root the actual Document and optional PI target. */
int dom_cdata_create(struct dom_document *document, const uint16_t *units, size_t length, struct dom_node **created);
int dom_pi_create(struct dom_document *document, struct vm_string *target, const uint16_t *units, size_t length, struct dom_node **created);
int dom_is_character_data(const struct dom_node *node);
int dom_is_text(const struct dom_node *node);
struct dom_node *dom_doctype_create(struct dom_document *document, struct vm_string *name, struct vm_string *public_id, struct vm_string *system_id);
struct dom_node *dom_fragment_create(struct dom_document *document);
struct dom_node *dom_template_content_create(struct dom_element *host);
struct dom_document *dom_template_owner(struct dom_document *document);
void dom_document_hooks_follow(struct dom_document *document);

/* The style attribute of an element the parser made is asked of the document's policy, and the declarations an element has are read. */
int dom_element_style_made(struct dom_element *element);
void dom_element_reset_link_judge(struct dom_element *element);
void dom_element_reset_style_imports(struct dom_element *element);
const struct vm_string *dom_element_style_text(const struct dom_element *element);
struct dom_element *dom_fragment_host(const struct dom_node *node);

/* The bits of a node's change (change.c): STYLE is the node's own style, SUBTREE its descendants' as well. */
#define DOM_CHANGED_STYLE		0x01U
#define DOM_CHANGED_STYLE_SUBTREE	0x02U
#define DOM_CHANGED_STYLE_SIBLINGS	0x04U
#define DOM_CHANGED_STYLE_BELOW		0x08U
#define DOM_CHANGED_LAYOUT		0x10U
#define DOM_CHANGED_LAYOUT_BELOW	0x20U
/* The element's style came out different only in what is painted of its box: the box may stand, with the new values (and the bit below it). */
#define DOM_CHANGED_PAINT		0x40U
#define DOM_CHANGED_PAINT_BELOW		0x80U
/* The element's kept style is stale or not kept yet: the walk that brings styles current computes it (it is not a style bit: the style pass leaves it). The BELOW bit says there is one below. */
#define DOM_CHANGED_RESTYLE		0x100U
#define DOM_CHANGED_RESTYLE_BELOW	0x200U
/* Every element below the node may have a stale kept style without a mark of its own: the walk goes to all of them (the node itself may be current before the walk, a style read earlier having computed it, so what is computed on the way down is not enough to reach them). */
#define DOM_CHANGED_RESTYLE_SUBTREE	0x400U
/* The element's style alone is computed again because its animations or transitions moved (a style bit, apart from STYLE). */
#define DOM_CHANGED_STYLE_TICK		0x800U
/* Goes with the LAYOUT bit when the node's own box may be another one (its style, its attributes or its state changed, or it came in), not only what is in it (its children or its text). */
#define DOM_CHANGED_BOX			0x1000U
/* What a selector asked below the element may have another answer (a style bit): the style engine asks it again, and marks what hangs on it when it has. */
#define DOM_CHANGED_STYLE_DOUBT		0x2000U

/* The bits a style pass takes (and the ones that mean a node itself needs its style computed again). */
#define DOM_CHANGED_STYLE_BITS		(DOM_CHANGED_STYLE | DOM_CHANGED_STYLE_SUBTREE | DOM_CHANGED_STYLE_SIBLINGS | DOM_CHANGED_STYLE_TICK | DOM_CHANGED_STYLE_DOUBT)

/* A node's count of children with bits that went past what it holds: the children are all looked at. */
#define DOM_CHANGED_UNCOUNTED		0xFFFFU

/* A marquee's motion (struct dom_element marquee_state): it begins with the next frame, runs, or was stopped by a script. */
#define DOM_MARQUEE_WAITING	0
#define DOM_MARQUEE_RUNNING	1
#define DOM_MARQUEE_STOPPED	2

/* How many changes a document records before it stops telling them apart and asks for a full style and layout. */
#define DOM_CHANGE_LIMIT		10000U

/*
 * What a custom element definition made of an element: nothing yet (it is
 * defined unless it is an HTML element of a valid custom element name),
 * an element its constructor built, or one whose upgrade failed (or is
 * running).
 */
enum dom_custom_state {
	DOM_CUSTOM_NONE,
	DOM_CUSTOM_BUILT,
	DOM_CUSTOM_FAILED
};

/* What changed. */
enum dom_change_kind {
	/* The node's list of children changed; child is the node that came in or went out (NULL: unknown). */
	DOM_CHANGE_CHILDREN,
	/* The characters of the Text, CDATA or Comment node changed. */
	DOM_CHANGE_TEXT,
	/* The element's attribute (the name given) was added, changed or removed. */
	DOM_CHANGE_ATTRIBUTE,
	/* The element's state that is not an attribute (a control's value or checkedness, a popover's opening) changed. */
	DOM_CHANGE_STATE,
	/* A custom element's definition changed whether the element is :defined, which only its style (and that of others) reads. */
	DOM_CHANGE_DEFINED,
	/* Whether a control is valid changed (:valid, :invalid), which only styles read: a state that no box is made of. */
	DOM_CHANGE_VALIDITY,
	/* The element's scroll position changed. */
	DOM_CHANGE_SCROLL,
	/* A resource the element (or, on the document node, any element) shows arrived or changed; the generation does not grow. */
	DOM_CHANGE_RESOURCE,
	/* The host got a shadow root. */
	DOM_CHANGE_SHADOW,
	/* The change reaches the whole document (the :target element). */
	DOM_CHANGE_DOCUMENT,
	/* The adopted sheets or the rules of a sheet changed: the style engine is made again. */
	DOM_CHANGE_SHEETS,
	/* A shadow tree's set of sheets may have changed; the node is the shadow root, in the document or not. */
	DOM_CHANGE_SHADOW_SHEETS,
	/* The element's animated style (a running transition) is to be computed again for the next frame. */
	DOM_CHANGE_ANIMATION,
	/* The states of the user's doings the element has changed (the document's user_changing); told to change_scope alone, never to dom_note_change. */
	DOM_CHANGE_USER
};

/*
 * What a change of an element's attribute or state can restyle (the answer of a document's change_scope hook, which the
 * style engine gives): nothing, the element alone, the element and its descendants, its following siblings and theirs, or every
 * element.
 */
#define DOM_RESTYLE_NONE	0x0U
#define DOM_RESTYLE_SUBTREE	0x1U
#define DOM_RESTYLE_SIBLINGS	0x2U
#define DOM_RESTYLE_ALL		0x4U
/* With the others: the change reaches what a box is made of apart from its style (the text of an attr(), for one). */
#define DOM_RESTYLE_LAYOUT	0x8U
/* The element itself, not what is below it (the elements that inherit from it are reached if its style comes out different). */
#define DOM_RESTYLE_SELF	0x40U
/* With the others: elements other than the one that changed were marked (what a change of the user's doings answers). */
#define DOM_RESTYLE_MARKED	0x100U

/* Called by dom_changes_take_style for a node with style bits: returns 0 to go on, or another value to stop (which is returned). */
typedef int (*dom_change_visit)(void *context, struct dom_node *node, unsigned bits);

/* The record of the changes of a document's tree (change.c). */
void dom_note_change(struct dom_node *node, enum dom_change_kind kind, struct dom_node *child, const struct vm_string *attribute);
/* The change of an element's attribute, with the attribute's namespace (DOM_NS_*): the layout bit is set only for one the layout reads (change.c). */
void dom_note_attribute_change(struct dom_element *element, int ns, const struct vm_string *name, const struct vm_string *old_value);
/* Stands for the value of an attribute the element did not have, for old_value (it has no characters). */
extern const struct vm_string *const dom_attribute_absent;
/* Turns states the user gives an element (DOM_USER_*) on or off, and marks what the document's sheets restyle for it. */
void dom_element_set_user_state(struct dom_element *element, unsigned states, int on);
/* Names a style property about to be written to an element's style attribute, for the lines of BROWSER_WATCH (nothing when they are not asked for). */
void dom_changes_watch_style(struct dom_element *element, const struct vm_string *property);
/* Gives what changed in a document since this was last asked, and forgets it (BROWSER_WATCH). */
void dom_changes_watch_take(struct dom_document *document, struct dom_change_watch *out);
/* Tells whether every change recorded for the layout is inside an element of the document's tree, or of its children alone (change.c). */
int dom_changes_within(const struct dom_element *element, int (*boxless)(void *context, const struct dom_node *node), void *context);
/* Tells whether every change recorded for the layout is inside elements that make no box and had none, as the caller tells of each (change.c). */
int dom_changes_boxless(const struct dom_document *document, int (*boxless)(void *context, const struct dom_node *node), void *context);
/* Marks a node (an element a :has() is asked of) for a new style: bits are DOM_CHANGED_STYLE_BITS. */
void dom_changes_mark_style(struct dom_node *node, unsigned bits);
int dom_change_needs_sheets(const struct dom_document *document);
int dom_change_needs_every_sheet(const struct dom_document *document);
/* A new name for a shadow root's set of sheets (struct dom_shadow_root sheets_stamp). */
uint64_t dom_sheets_stamp_new(void);
int dom_changes_take_style(struct dom_document *document, dom_change_visit visit, void *context);
void dom_changes_clear_layout(struct dom_document *document);
/* Marks a node for a new layout of its box (its style came out different: the style engine says so while the layout builds its boxes). */
void dom_changes_mark_layout(struct dom_node *node);
/* Marks an element whose style came out different only in what is painted of its box; one the mark cannot tell of (in a shadow tree or an SVG element) is marked for a new layout. */
void dom_changes_mark_paint(struct dom_node *node);
/* Marks an element whose kept style went stale (or was never kept) for the walk that brings styles current, and every ancestor up to the root (through the host of a shadow tree it is in). */
void dom_changes_mark_restyle(struct dom_node *node);
/* Marks an element whose kept style went stale with every element below it (the elements below are not marked one by one). */
void dom_changes_mark_restyle_tree(struct dom_node *node);
/* Marks the element children of a node (an element, a shadow root, or a shadow host's light tree), and the ancestors above them once. */
void dom_changes_mark_restyle_children(struct dom_node *node);
/* Takes DOM_CHANGED_RESTYLE_BELOW and DOM_CHANGED_RESTYLE_SUBTREE from an element of its document's tree that the walk that brings styles current goes into (or past). */
void dom_changes_take_restyle_below(struct dom_node *node);
/* Counts a child just linked under its parent in the parent's counts of children with bits, or takes one about to be unlinked out of them (change.c). */
void dom_changes_linked(struct dom_node *child);
void dom_changes_unlinking(struct dom_node *child);

/* Shadow trees (shadow.c). */
struct dom_shadow_root *dom_shadow_attach(struct dom_element *host, int closed, int delegates_focus);
struct dom_shadow_root *dom_shadow_of(const struct dom_node *node);
struct dom_element *dom_shadow_host(const struct dom_node *node);
struct dom_node *dom_tree_root(const struct dom_node *node);
struct dom_node *dom_tree_root_changing(const struct dom_node *node);
void dom_tree_root_forget(struct dom_document *document, const struct dom_node *child);
int dom_details_exclusive(struct dom_element *details, int others);
int dom_template_inert(const struct dom_node *node);
int dom_can_attach_shadow(const struct dom_element *element);
struct dom_element *dom_slot_first(const struct dom_node *shadow, const struct vm_string *name, const struct dom_node *skip);
struct dom_element *dom_slot_of(const struct dom_node *node);
const struct vm_string *dom_slot_name(const struct dom_node *node);
int dom_slot_is_first(const struct dom_element *slot);
int dom_slot_assignable(const struct dom_element *slot, const struct dom_node *node);
struct dom_node *dom_flat_parent(const struct dom_node *node);
struct dom_node *dom_flat_parent_assigned(const struct dom_node *node);
/* The modal dialog, or else the fullscreen element, on top of the top layer that blocks the rest of the document (NULL: none), and what is blocked (shadow.c). */
struct dom_element *dom_document_modal(struct dom_document *document);
int dom_element_top_modal(const struct dom_element *element);
int dom_element_inert(const struct dom_element *element);
struct dom_node *dom_event_parent(const struct dom_node *node, const struct dom_node *origin, int composed);
int dom_shadow_including_ancestor(const struct dom_node *a, const struct dom_node *b);
struct dom_node *dom_retarget(struct dom_node *a, const struct dom_node *b);
int dom_is_connected(const struct dom_node *node);
int dom_nonces_hide(struct dom_document *document);
struct vm_string *dom_element_nonce(const struct dom_element *element);
int dom_is_connected_changing(const struct dom_node *node);
struct dom_node *dom_shadow_following(const struct dom_node *node, const struct dom_node *root);
const struct dom_adopted *dom_adopted_sheets(const struct dom_node *root);
int dom_adopted_set(struct dom_node *root, struct dom_element *const *elements, size_t count);
int dom_assigned_to(const struct dom_element *slot, const struct dom_node *node);
struct dom_node *dom_slot_next_assigned(const struct dom_element *slot, const struct dom_node *after);
int dom_slot_assign(struct dom_element *slot, struct dom_node *const *nodes, size_t count);
const char *dom_aria_attribute(unsigned kind);
const struct dom_aria_reference *dom_aria_reference_of(const struct dom_element *element, unsigned kind);
int dom_aria_reference_set(struct dom_element *element, unsigned kind, struct dom_element *const *elements, size_t count);
void dom_aria_reference_drop(struct dom_element *element, unsigned kind);
void dom_aria_attribute_changed(struct dom_element *element, int ns, const struct vm_string *name);
int dom_aria_visible(const struct dom_element *element, const struct dom_element *target);
struct dom_element *dom_tree_element_by_id(const struct dom_node *root, const struct vm_string *value, size_t start, size_t end);
void dom_slots_inserted(struct dom_node *parent, struct dom_node *child);
void dom_slots_removed(struct dom_node *parent, struct dom_node *child);
void dom_slots_attribute_changed(struct dom_element *element, int ns, const struct vm_string *name);
int dom_adopt(struct dom_document *document, struct dom_node *node);
void dom_append_child(struct dom_node *parent, struct dom_node *child);
void dom_insert_before(struct dom_node *parent, struct dom_node *child, struct dom_node *reference);
void dom_move_before(struct dom_node *parent, struct dom_node *child, struct dom_node *reference);
void dom_node_propagate_flags(struct dom_node *node, uint32_t bits);
void dom_remove(struct dom_node *child);
uint64_t dom_detach_serial(void);
void dom_keep_removed(struct dom_document *document, int on);
void dom_kept_release(struct dom_document *document, uint64_t serial);
void dom_kept_lose(struct dom_document *document);
int dom_text_append(struct dom_node *node, const uint16_t *units, size_t length);
int dom_element_add_attribute(struct dom_element *element, int ns, struct vm_string *prefix, struct vm_string *name, struct vm_string *value);
struct dom_attribute *dom_element_find_attribute(const struct dom_element *element, int ns, const struct vm_string *name);

/* Exact URI helpers preserve custom expanded names; inputs are already validated native strings. */
int dom_element_add_attribute_uri(struct dom_element *element, struct vm_string *uri, struct vm_string *prefix, struct vm_string *name, struct vm_string *value);
struct dom_attribute *dom_element_find_attribute_uri(const struct dom_element *element, const struct vm_string *uri, const struct vm_string *name);
int dom_element_is(const struct dom_node *node, int ns, int tag);
int dom_is_node(const struct vm_cell *cell);
#if VM_HEAP_NEW
extern const struct vm_native_class dom_node_class;
int dom_element_watch_layout(struct dom_element *element, struct vm_cell *observer,
    void (*detach)(struct vm_cell *observer, struct dom_element *element));
void dom_element_unwatch_layout(struct dom_element *element, const struct vm_cell *observer);
#endif
int dom_element_set_attribute(struct dom_element *element, struct vm_string *name, struct vm_string *value);
int dom_element_set_style_attribute(struct dom_element *element, struct vm_string *source, struct vm_string *value);
int dom_element_remove_attribute(struct dom_element *element, struct vm_string *name);
int dom_element_attribute_made(struct dom_element *element, struct dom_attribute *record);

/* Attr nodes, and attributes of any namespace (node.c, attribute.c). */
struct dom_attr *dom_attr_create(struct dom_document *document, int ns, struct vm_string *namespace_uri, struct vm_string *prefix, struct vm_string *name, struct vm_string *value);
int dom_element_change_attribute(struct dom_element *element, struct dom_attribute *record, struct vm_string *value);
int dom_element_remove_attribute_record(struct dom_element *element, struct dom_attribute *record);
int dom_element_attach_attr(struct dom_element *element, struct dom_attr *attr, struct dom_attr **replaced);
int dom_element_set_attribute_uri(struct dom_element *element, struct vm_string *uri, struct vm_string *prefix, struct vm_string *name, struct vm_string *value);
int dom_element_remove_attribute_uri(struct dom_element *element, struct vm_string *uri, struct vm_string *name);
int dom_namespace_id(const struct vm_string *uri);
const char *dom_namespace_uri_ascii(int ns);
struct dom_attribute *dom_attr_record(struct dom_attr *attr);
int dom_attr_of(struct dom_element *element, struct dom_attribute *record, struct dom_attr **attr);
int dom_attr_set_value(struct dom_attr *attr, struct vm_string *value);
int dom_attribute_prefix(const struct dom_attribute *attribute, struct vm_string **prefix, const char **fixed);
struct dom_attribute *dom_element_find_attribute_qualified(const struct dom_element *element, const struct vm_string *qualified, int fold);
struct dom_attribute *dom_element_find_attribute_same(const struct dom_element *element, const struct dom_attribute *identity);
int dom_text_set(struct dom_node *node, const uint16_t *units, size_t length);
int dom_text_truncate(struct dom_node *node, size_t length);
int dom_text_replace(struct dom_node *node, size_t offset, size_t count, const uint16_t *units, size_t length);
int dom_is_inclusive_ancestor(const struct dom_node *ancestor, const struct dom_node *node);
int dom_is_host_including_inclusive_ancestor(const struct dom_node *ancestor, const struct dom_node *node);

/* Ordinary-tree ownership/categories; parser-special associations are not cached (form.c). */
int dom_form_listed(const struct dom_element *element);
int dom_form_control_member(const struct dom_element *element);
struct dom_element *dom_form_owner(const struct dom_element *element);
/* Makes a form the owner of a control the parser put elsewhere (form.c). */
void dom_form_parser_owns(struct dom_element *form, struct dom_element *control);
/* Ends what the parser said of the controls under root whose form is not under it too. */
void dom_form_parser_leaves(struct dom_node *root);
struct dom_element *dom_form_reported_owner(const struct dom_element *element);
struct dom_element *dom_label_control(const struct dom_element *label);
int dom_form_labelable(const struct dom_element *element);
int dom_form_past_name_set(struct dom_element *form, struct vm_string *name, struct dom_element *element);
struct dom_element *dom_form_past_name_get(struct dom_element *form, const struct vm_string *name);
void dom_form_past_names_prune(struct dom_element *form);
int dom_form_members(struct dom_element *form, struct dom_element *const **members, size_t *count);
int dom_form_image_member(const struct dom_element *element);
int dom_form_encoding(const struct dom_element *form);
int dom_form_reset(struct dom_element *form);
void dom_control_set_user_validity(struct dom_element *element, int value);
void dom_form_set_user_validity(struct dom_element *form);

/* Whether an iframe's scrolling attribute keeps the person from scrolling its document (form.c). */
int dom_iframe_still(const struct dom_element *element);

/* Editing hosts, disabling and :read-write (form.c). */
int dom_element_editable(const struct dom_element *element);
int dom_element_edited(const struct dom_element *element);
int dom_element_editing_host(const struct dom_element *element);
int dom_element_editing_plain(const struct dom_element *element);
struct dom_element *dom_editing_host_of(const struct dom_element *element);
int dom_element_disabled(const struct dom_element *element);
int dom_element_read_write(const struct dom_element *element);

/* The types of an input (dom_input_type), in the order of its names in validity.c. */
enum dom_input_type {
	DOM_INPUT_TEXT,
	DOM_INPUT_SEARCH,
	DOM_INPUT_URL,
	DOM_INPUT_TEL,
	DOM_INPUT_EMAIL,
	DOM_INPUT_PASSWORD,
	DOM_INPUT_DATE,
	DOM_INPUT_MONTH,
	DOM_INPUT_WEEK,
	DOM_INPUT_TIME,
	DOM_INPUT_DATETIME_LOCAL,
	DOM_INPUT_NUMBER,
	DOM_INPUT_RANGE,
	DOM_INPUT_COLOR,
	DOM_INPUT_CHECKBOX,
	DOM_INPUT_RADIO,
	DOM_INPUT_FILE,
	DOM_INPUT_SUBMIT,
	DOM_INPUT_IMAGE,
	DOM_INPUT_RESET,
	DOM_INPUT_BUTTON,
	DOM_INPUT_HIDDEN
};

/* What the style engine asks of a control; these only read the document (validity.c). */
int dom_input_type(const struct dom_element *element);
int dom_input_number(int type, const uint16_t *units, size_t length, double *out);
int dom_input_attribute_number(const struct dom_element *element, int type, const char *name, double *out);
int dom_control_barred(const struct dom_element *element);
int dom_control_range(const struct dom_element *element);

/* The number view of an input's value, its text from a number and its steps (validity.c). */
#define DOM_STEP_VALUE		0
#define DOM_STEP_NOTHING	1
#define DOM_STEP_NOT_STEPPABLE	2
#define DOM_STEP_ANY		3
int dom_input_number_text(int type, double number, struct wb_units *out);
double dom_input_month_ms(double months);
double dom_input_ms_month(double ms);
int dom_input_step(const struct dom_element *element, const struct wb_units *value, int32_t count, int up, struct wb_units *out, int *outcome);

/* Whether min, max and step allow a number of an input's number view, or any number from one to another. */
int dom_input_number_fits(const struct dom_element *element, double number);
int dom_input_span_fits(const struct dom_element *element, double from, double to);

/* The days of the Gregorian calendar, counted from January 1, 1970 (weekday 0 is Sunday). */
double dom_date_days(long year, long month, long day);
int dom_date_weekday(double days);
void dom_date_civil(double days, long *year, long *month, long *day);
long dom_date_month_days(long year, long month);

/* The flags of a control's constraint validation (dom_control_validity), one for each of ValidityState's, in its order. */
#define DOM_VALIDITY_VALUE_MISSING	0x001U
#define DOM_VALIDITY_TYPE_MISMATCH	0x002U
#define DOM_VALIDITY_PATTERN_MISMATCH	0x004U
#define DOM_VALIDITY_TOO_LONG		0x008U
#define DOM_VALIDITY_TOO_SHORT		0x010U
#define DOM_VALIDITY_RANGE_UNDERFLOW	0x020U
#define DOM_VALIDITY_RANGE_OVERFLOW	0x040U
#define DOM_VALIDITY_STEP_MISMATCH	0x080U
#define DOM_VALIDITY_BAD_INPUT		0x100U
#define DOM_VALIDITY_CUSTOM_ERROR	0x200U

int dom_control_validity(const struct dom_element *element, unsigned *flags, unsigned *unknown);
int dom_control_value_validity(const struct dom_element *element, const struct wb_units *value, unsigned *flags, unsigned *unknown);
int dom_control_validation_value(const struct dom_element *element, struct wb_units *out);
int dom_control_value_listed(const struct dom_element *element);
int dom_control_value_item(const struct dom_element *element, const struct wb_units *value, size_t *at, size_t *start, size_t *length);
struct dom_element *dom_form_default_button(const struct dom_element *form);

/* The value sanitization of an input by its type, all but that of a color (sanitize.c). */
int dom_input_sanitize(const struct dom_element *element, struct wb_units *units);
void dom_input_number_typed(struct wb_units *units);

/* What a range input's value moves in: its ends (the maximum never below the minimum), its step (0: any) and the number its steps are counted from. */
struct dom_range {
	double minimum;
	double maximum;
	double step;
	double base;
};
int dom_input_range(const struct dom_element *element, struct dom_range *range);
int dom_input_range_ratio(struct dom_element *element, double *ratio);

/* What <progress> and <meter> show (gauge.c): how good the part of a meter's gauge its value is in is. */
#define DOM_METER_OPTIMUM	0
#define DOM_METER_SUBOPTIMUM	1
#define DOM_METER_WORST		2
double dom_progress_position(const struct dom_element *element);
double dom_meter_position(const struct dom_element *element, int *range);

/*
 * The fields of a date or time input (datetime.c): the year, month, day and so on that its box shows and the user
 * types into, apart from the input's value, which holds a text only when every field is filled and they name a date.
 */
enum dom_datetime_kind {
	DOM_DATETIME_YEAR,
	DOM_DATETIME_MONTH,
	DOM_DATETIME_DAY,
	DOM_DATETIME_WEEK,
	DOM_DATETIME_HOUR,
	DOM_DATETIME_MINUTE,
	DOM_DATETIME_SECOND,
	DOM_DATETIME_MILLISECOND,
	DOM_DATETIME_MERIDIEM
};

/* The most fields an input has, and the most fields and separators its box shows. */
#define DOM_DATETIME_FIELD_MAX		8
#define DOM_DATETIME_PIECE_MAX		17

/* The optional fields of a time: its seconds and its milliseconds. */
#define DOM_DATETIME_WITH_SECONDS	1U
#define DOM_DATETIME_WITH_MILLISECONDS	2U

/* One field: its kind, and the number typed into it when has says one was (below the least of the kind, it shows as 0 and counts as empty). */
struct dom_datetime_field {
	unsigned char kind;
	unsigned char has;
	int value;
};

/*
 * The state of one date or time input's fields, owned by its control and freed with it.  fields is in the order of
 * enum dom_datetime_kind (the language's pattern gives the order they show in); current is the field the keys go to
 * (-1: none; count: the indicator); typed is how many digits were typed into it in a row (0: the next digit starts
 * anew).  The hour of a 12 hour language is 1 to 12 beside a meridiem (0 AM, 1 PM).
 */
struct dom_datetime {
	struct dom_datetime_field fields[DOM_DATETIME_FIELD_MAX];
	int count;
	int current;
	int typed;
	/* The input type (enum dom_input_type) and the language (an index of datetime.c's table) the fields were made for. */
	int type;
	unsigned long language;
	/* The optional fields the input has (DOM_DATETIME_WITH_*), and those the value last read asked for. */
	unsigned parts;
	unsigned value_parts;
	/* What the input's attributes make of the keys: the digits of a year, the one year of min and max (0: more than one), the months they span and the minute step. */
	int year_digits;
	int year_fixed;
	int month_low;
	int month_high;
	int minute_step;
	/* This year, which an empty year takes from the arrows. */
	long this_year;
	/* The letters typed to choose a month by its name. */
	char letters[12];
	size_t letter_count;
};

/* One thing a box shows: the field of this index, or (-1) a separator's text. */
struct dom_datetime_piece {
	int field;
	char literal[12];
};

/* The names and words of a language that a calendar shows (datetime.c's table). */
struct dom_datetime_words {
	const char *const *months;	/* 12 */
	const char *const *weekdays;	/* 7, Sunday first */
	const char *month_pattern;	/* %M month, %Y year */
	int month_numeric;
	int week_start;			/* 0 Sunday, 1 Monday */
	const char *today;
	const char *clear;
	const char *now;
	const char *other;
};

void dom_datetime_words(unsigned long language, struct dom_datetime_words *words);
void dom_datetime_month_title(unsigned long language, long year, int month, char *text, size_t size);

/* The fields of an input as they are now, made or remade from its value as needed; NULL for another type, or without memory. */
struct dom_datetime *dom_datetime_of(struct dom_element *element);
/* Fills the fields from the value again, after a script, a reset or a change of type set it. */
void dom_datetime_read(struct dom_element *element);
/* The text the filled fields make, empty when one is empty or they name no date.  0 or ENOMEM. */
int dom_datetime_value(struct dom_element *element, struct wb_units *out);
/* Whether a field is filled while the fields make no value (the input's bad input); only reads. */
int dom_datetime_partial(const struct dom_element *element);
unsigned long dom_datetime_language(const char *tag);
void dom_datetime_build(struct dom_datetime *datetime, int type, unsigned long language, unsigned parts);
void dom_datetime_load(struct dom_datetime *datetime, const uint16_t *units, size_t length);
int dom_datetime_text(const struct dom_datetime *datetime, char *text, size_t size);
int dom_datetime_pieces(const struct dom_datetime *datetime, struct dom_datetime_piece *pieces, int limit);
void dom_datetime_field_text(const struct dom_datetime *datetime, int field, char *text, size_t size);
int dom_datetime_find(const struct dom_datetime *datetime, int kind);
int dom_datetime_order(const struct dom_datetime *datetime, int *order, int limit);
void dom_datetime_digit(struct dom_datetime *datetime, int digit);
void dom_datetime_letter(struct dom_datetime *datetime, int letter);
void dom_datetime_step(struct dom_datetime *datetime, int up);
void dom_datetime_clear(struct dom_datetime *datetime);
void dom_datetime_finish(struct dom_datetime *datetime);
int dom_datetime_move(struct dom_datetime *datetime, int direction);

/* Form controls (control.c). */
int dom_control_kind(const struct dom_element *element);
struct dom_control *dom_control_of(struct dom_element *element);
int dom_control_value(struct dom_element *element, struct wb_units *out);
size_t dom_textarea_text_length(const struct dom_element *element);

/* Native input text prepares owned storage before changing dirty value state. */
int dom_input_set_value(struct dom_element *element, const uint16_t *units, size_t length);
/* Finishes a change of an input's type (old_type: the DOM_INPUT_* it was): its value, its checkedness and its selection follow the new one. */
int dom_input_type_changed(struct dom_element *element, int old_type);
/* Whether the selection API serves the type (text, search, url, tel and password). */
int dom_input_type_selects(int type);
int dom_input_clone_value(struct dom_element *destination, const struct dom_element *source);
int dom_input_range_before_attribute(struct dom_element *element, const struct vm_string *name);
void dom_input_range_after_attribute(struct dom_element *element, const struct vm_string *name);

/*
 * The files of a file input (control.c).  dom_input_set_files keeps a list of count files, whose first is named by the
 * units (count 0: none), and has the styles and the layout that show them made again when what they show changed; an
 * element that is no file input is left alone.  dom_input_file_value writes the value a script reads: empty, or
 * "C:\fakepath\" and the first file's name.  Both return 0 or ENOMEM.
 */
int dom_input_set_files(struct dom_element *element, struct vm_object *files, size_t count, const uint16_t *name, size_t length);
int dom_input_file_value(const struct dom_element *element, struct wb_units *out);

/*
 * What a file input shows, in the user's language: its button's label, and what is chosen (none: nothing chosen yet; else as
 * it is: the one file's name, or how many there are).  Each writes into cleared output storage and returns 0 or ENOMEM.
 */
int dom_input_file_button(const struct dom_element *element, struct wb_units *out);
int dom_input_file_shown(const struct dom_element *element, int none, struct wb_units *out);
int dom_control_set_value(struct dom_element *element, const uint16_t *units, size_t length);
int dom_control_take_edit(struct dom_element *element, struct wb_units *before);
int dom_control_set_custom_error(struct dom_element *element, int custom);
int dom_control_set_internals(struct dom_element *element, unsigned flags);
void dom_control_select(struct dom_control *control, size_t start, size_t end, int backward);
void dom_control_collapse(struct dom_control *control, size_t offset);
void dom_control_clamp(struct dom_control *control, size_t length);
void dom_control_selection(const struct dom_control *control, size_t length, size_t *start, size_t *end, int *backward);
int dom_control_composed(const struct dom_control *control, size_t length, size_t *start, size_t *end);
int dom_control_label(const struct dom_element *element, struct wb_units *out);
int dom_option_text(const struct dom_element *option, struct wb_units *out);
int dom_option_value(const struct dom_element *option, struct wb_units *out);
struct dom_element *dom_input_datalist(const struct dom_element *input);
int dom_range_ticks(const struct dom_element *input, double *ratios, size_t max, size_t *count);
int dom_input_suggests(const struct dom_element *input);
struct dom_element *dom_select_chosen(struct dom_element *select);
int dom_select_list_rows(struct dom_element *select);
struct dom_node *dom_select_row_next(struct dom_node *select, struct dom_node *previous, int *nested);
int dom_optgroup_label(const struct dom_element *optgroup, struct wb_units *out);
#define DOM_SELECT_ONLY		0
#define DOM_SELECT_TOGGLE	1
#define DOM_SELECT_RANGE	2
int dom_select_choose(struct dom_element *select, struct dom_element *option, struct dom_element *anchor, int how);
long dom_select_row_count(struct dom_node *select);
void dom_select_remember(struct dom_element *select);
int dom_select_changed_since(struct dom_element *select);
int dom_select_drag(struct dom_element *select, struct dom_element *anchor, struct dom_element *end, int state, int keep);

/* Explicit native setters use current radio membership without automatic mutation hooks. */
int dom_input_is_radio(const struct dom_element *element);
struct dom_element *dom_input_checked_radio(struct dom_element *element);
int dom_input_same_radio_group(struct dom_element *first, struct dom_element *second);
int dom_input_set_checked(struct dom_element *element, int checked, int dirty);
int dom_input_clone_checked(struct dom_element *destination, const struct dom_element *source);
int dom_control_checked(const struct dom_element *element);
void dom_control_free(struct dom_element *element);
struct vm_string *dom_attribute_ascii(const struct dom_element *element, const char *name);
/* The file a script element names: an HTML one's src, an SVG one's href (or xlink:href); NULL for none. */
struct vm_string *dom_script_source(const struct dom_element *script);

/* Owned selection and current ordinary select option membership (select.c). */
void dom_select_reset(struct dom_node *select);
void dom_option_set_selected(struct dom_element *option, int selected, int dirty);
void dom_select_tree_changed(struct dom_node *root);
void dom_select_attribute_changed(struct dom_element *element, struct vm_string *name, int before, int after);
struct dom_node *dom_option_select(struct dom_node *option);
struct dom_node *dom_select_option_next(struct dom_node *select, struct dom_node *previous);

/* Names (names.c). */
int dom_tag_lookup(const uint16_t *units, size_t length);
const char *dom_tag_name(int tag);
int dom_custom_name(const struct vm_string *name);
int dom_element_defined(const struct dom_element *element);
void dom_element_set_custom_state(struct dom_element *element, int state);
int dom_element_has_custom_state(const struct dom_element *element, const struct vm_string *name);
void dom_custom_count(struct dom_element *element, struct dom_document *document, int add);
int dom_custom_waiting(const struct dom_document *document, struct vm_string *name);

/* The custom element registries of nodes (registry.c). */
struct vm_object *dom_registry_of(const struct dom_node *node);
void dom_registry_set(struct dom_node *node, struct vm_object *registry, int keep);
void dom_registry_adopt(struct dom_node *node);
void dom_registry_inherit(struct dom_node *node, const struct dom_node *parent);
void dom_registry_parsed(struct dom_element *element, const struct dom_node *parent, int named);

/* The write barrier after a cell pointer (or NULL) was stored in a node: the node's heap remembers the node. */
static __inline void
dom_node_barrier(
	struct dom_node *node,
	const void *cell)
{
	/* The heap of the node's document. */
	vm_heap_barrier(node->document->heap, &node->cell, cell);
}

/* The write barrier after a value was stored in a node. */
static __inline void
dom_node_barrier_value(
	struct dom_node *node,
	vm_value value)
{
	/* The heap of the node's document. */
	vm_heap_barrier_value(node->document->heap, &node->cell, value);
}

/*
 * The write barrier after an attribute record's strings and Attr were stored in the node that holds the record (an
 * element, or an Attr's own record), with no allocation since.
 */
static __inline void
dom_attribute_barrier(
	struct dom_node *node,
	const struct dom_attribute *record)
{
	/* Each string the record refers to, and its Attr. */
	dom_node_barrier(node, record->name);
	dom_node_barrier(node, record->prefix);
	dom_node_barrier(node, record->value);
	dom_node_barrier(node, record->namespace_uri);
	dom_node_barrier(node, record->attr);
}

#endif
