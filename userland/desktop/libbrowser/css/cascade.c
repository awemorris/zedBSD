/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cascade: the engine that holds a document's style sheets, selector
 * matching, and the computation of an element's style from the matching
 * declarations, its style attribute and its parent's style.
 */

#include "css/internal.h"
#include "css/intern.h"
#include "base/stats.h"
#include "base/thread.h"
#include "base/os-time.h"
#include "base/unicode.h"
#include "userland/desktop/portable.h"

#include <assert.h>
#include <errno.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/*
 * The basis of a property whose percentages are measured by the layout against the containing block: a calculation of
 * min(), max() or clamp() with a percentage is kept for the layout (css_calc_keep) and, when it cannot be, is approximated
 * as a negative basis is, against the viewport's width.
 */
#define CASCADE_BASIS_LAYOUT		(-2.0f)

/* The same for a property that cannot be negative: the kept calculation is made not below zero from the start. */
#define CASCADE_BASIS_LAYOUT_NONNEGATIVE	(-3.0f)

/* How many lengths of a style cascade_style_hold looks at. */
#define CASCADE_HOLD_LENGTHS 25

/* The font size of the root before any style sets it, in pixels. */
#define CASCADE_DEFAULT_FONT_SIZE	16.0f

/*
 * The size medium stands for in the monospace family, as in Chromium: a
 * size on the keyword scale is scaled by it over the default size when the
 * family becomes monospace alone.
 */
#define CASCADE_MONOSPACE_FONT_SIZE	13.0f

/* The largest font size, in pixels before the zoom (other browsers hold a font size to this). */
#define CASCADE_FONT_SIZE_MAX		10000.0f

/*
 * The largest computed length, in pixels in the zoom: 2^25, the range of the
 * layout's fixed point (other browsers hold an absolute length to it).
 */
#define CASCADE_LENGTH_MAX		33554432.0f

/* The viewport the vw and vh units measure until the layout sets one. */
#define CASCADE_DEFAULT_VIEWPORT_WIDTH	1024.0f
#define CASCADE_DEFAULT_VIEWPORT_HEIGHT	768.0f

/* How deep var() references are followed before a cycle is assumed. */
#define CASCADE_VAR_DEPTH	16

/* How deep :has() looks below an element (the parser caps nesting too). */
#define CASCADE_HAS_DEPTH	512

/* The most ancestors looked at for an SVG element above an element that has no box (more: it is taken to have one). */
#define CASCADE_BOXLESS_DEPTH	512U

/* How many :has() the engine traces one by one (more are one change of all), how many elements of a subtree that came in or went out it looks at for the names a :has() mentions, and how many words of a class attribute it tells apart. */
#define CASCADE_HAS_ENTRIES_MAX	1024U
#define CASCADE_HAS_VISITS	4096U
#define CASCADE_HAS_WORDS	24U
#define CASCADE_HAS_RUN	32U
/* How many children of a parent that gained or lost one a :has() looks at one by one before the parent is marked instead (marking it restyles everything below it). */
#define CASCADE_HAS_CHILD_RUN	1024U
#define CASCADE_HAS_BUDGET	16384U

/* The most declarations one pending declaration expands into (a shorthand's longhands). */
#define CASCADE_EXPANSION_MAX	24U

/* The proximity of a declaration outside @scope: farther than any scope root. */
#define CASCADE_UNSCOPED	0xffffffffU

/* The slots of the table that remembers which elements are roots of which @scope, and the most it probes. */
#define CASCADE_SCOPE_MEMO	65536U
#define CASCADE_SCOPE_PROBES	32U

/*
 * One remembered answer: whether an element is a root of a scope, valid
 * while generation is the engine's (one sheet of one element's cascade).
 */
struct cascade_scope_memo {
	const struct css_scope *scope;
	const struct dom_element *element;
	uint32_t generation;
	int result;
};

/* The places of the memo of the directionality :dir() reads (a power of two), and how many elements of one walk up it keeps. */
#define CASCADE_DIR_MEMO	1024U
#define CASCADE_DIR_PATH	64U

/* One remembered directionality of an element in a document's tree, current while the document's generation is the one kept. */
struct cascade_dir_memo {
	const struct dom_element *element;
	const struct dom_document *document;
	uint32_t generation;
	int direction;
};

/* The places of the memo of the answers of forms and fieldsets to :valid and :invalid (a power of two). */
#define CASCADE_VALIDITY_MEMO	64U

/* One remembered answer (cascade_validity) of a form or fieldset in a document's tree, current while the document's generation is the one kept. */
struct cascade_validity_memo {
	const struct dom_element *element;
	const struct dom_document *document;
	uint32_t generation;
	int validity;
};

/* How deep a subtree is searched to drop its styles before every kept style is dropped instead. */
#define CASCADE_DROP_DEPTH		2000U

/*
 * How many keys of the subjects of the selectors that a change of a class or an id reaches behind a combinator are told apart,
 * and how many elements below the element and after it are looked at for them before all of those are restyled instead.
 */
#define CASCADE_NAME_SUBJECTS		32U
#define CASCADE_NAME_VISITS		8192U

/*
 * What the marking of the forms and fieldsets for :valid and :invalid carries along (cascade_validity_mark): the engine, and
 * whether the :has() they reach are more than the budget has (every style is computed again).
 */
struct cascade_validity_pass {
	struct css_engine *engine;
	int all;
};

/*
 * The keys of the subjects that a change of a class or an id reaches below the element, or after it (cascade_name_scope), and
 * which of them a sheet whose selectors reach the shadow trees gave (deep, and how many): only those are looked for there.
 */
struct cascade_name_subjects {
	struct vm_string *keys[CASCADE_NAME_SUBJECTS];
	unsigned char deep[CASCADE_NAME_SUBJECTS];
	size_t count;
	size_t deep_count;
};

/*
 * How many elements the walks of all the changes between two style passes look at before each change restyles all below the
 * element (or after it) instead, and how many of the elements walked from are remembered.
 */
#define CASCADE_NAME_PASS_VISITS	32768U
#define CASCADE_NAME_WALKS		8U

/*
 * An element a change walked from since the style pass last took the marks: the document's shape_generation then, and the keys
 * the elements below it (the element too) and after it were marked by (below_done, after_done: that walk was made whole).
 */
struct cascade_name_walk {
	const struct dom_element *element;
	uint32_t shape;
	int below_done;
	int after_done;
	struct cascade_name_subjects below;
	struct cascade_name_subjects after;
};

/* The mark of an entry of a table of styles moved aside, for an element that left the document (it has no style to change from). */
#define CASCADE_BEFORE_GONE		2

/* The precedence of a declaration by its origin and importance (higher wins). */
#define RANK_USER_AGENT		0
#define RANK_AUTHOR		1
#define RANK_AUTHOR_IMPORTANT	2
#define RANK_USER_AGENT_IMPORTANT	3

/*
 * One sheet of an engine, in cascade order: the sheet, and the same sheet
 * again in owned when the engine parsed it itself (the user agent's, and
 * text added with css_engine_add_sheet) and frees it; a sheet lent by the
 * page (css_engine_add_parsed) has owned NULL and outlives the engine.
 * media are the lists the sheet applies under (its <link>'s and its
 * @import rules'), all of which must hold.
 */
struct cascade_sheet {
	const struct css_sheet *sheet;
	struct css_sheet *owned;
	const struct css_media *media[CSS_MEDIA_CHAIN_MAX];
	size_t media_count;
	/* The element whose sheet it is (a <style>; NULL for none), whose parent an implicit @scope's root is. */
	struct dom_element *owner;
	/* The shadow root whose tree the sheet's selectors stay in (NULL for the document's). */
	struct dom_node *scope;
};

/* A value copied into the engine's arena: where it is and how many bytes it has. */
struct cascade_kept {
	const void *data;
	size_t size;
	uint64_t hash;
};

/* How many custom properties the animations of an element can give it at one time (the others are dropped). */
#define CASCADE_ANIM_CUSTOMS 16
/* The most tokens a mixed value of a registered custom property takes (rgba(r, g, b, a)). */
#define CASCADE_ANIM_MIXED_TOKENS 12
/* How many custom properties of its own an element's registered ones are given their computed values among without taking memory for the list. */
#define CASCADE_CUSTOMS_COMPUTED 64

/* An @property rule of one of the engine's sheets (the sheet by its place in the engine's list, whose media lists it is under too). */
struct cascade_registration {
	const struct css_property_rule *rule;
	size_t sheet;
};

/* The trees whose sheets can reach an element: its own and the eight around it that ::part() goes out to, the one it is the host of, and the one of its slot. */
#define CASCADE_SHEET_TREES 11U

/* How many places the memo of custom property lookups has (a power of two). */
#define CASCADE_CUSTOM_MEMO 2048U

/* One place of the memo of custom property lookups: a list of the engine's, a name (an atom), and the list's first node of the name (NULL: the list has none; list NULL: the place is free). */
struct cascade_custom_memo {
	const struct css_custom *list;
	const struct vm_string *name;
	const struct css_custom *node;
};

/* One place of the engine's table of custom property nodes: the node (NULL: the place is free) and its hash. */
struct cascade_custom_slot {
	const struct css_custom *node;
	uint32_t hash;
};

/*
 * The style sheets of a document, the atoms the matching looks up, and
 * the buffers the matching of one element reuses: the atoms of its
 * classes, the index entries that may match it, and a class name's
 * characters on their way to an atom.  The arena holds what lives as long
 * as the engine: the media lists of <link> elements and the elements'
 * custom properties, which the computed styles point at (a node of the same
 * content and the same next node is made once: custom_slots, an open
 * addressing table, finds it).  pseudo_wanted is
 * the pseudo-element being styled (CSS_PSEUDO_ELEMENT_NONE for the element
 * itself), and pseudo_seen collects, while an element is styled, the bits
 * of the pseudo-elements some rule gives it.
 */
/* A name some :has() mentions, with the run of has_refs that lists them. */
struct cascade_has_slot {
	const struct vm_string *name;
	int kind;
	uint32_t first;
	uint32_t count;
};

/* How many notes of what a selector asked of the places of children are kept while it is matched (cascade_children_note). */
#define CASCADE_CHILDREN_KEPT 16

/* How many siblings one child that came in or went out marks one by one before its parent is marked instead (marking it restyles everything below it). */
#define CASCADE_CHILDREN_MARKS 64U

/* How many runs of candidates the cascade merges (a list of more is sorted). */
#define CASCADE_MERGE_RUNS 16

/* The counters of the ancestor filter: 2 to the CASCADE_FILTER_BITS, each found by CASCADE_FILTER_BITS bits of a name's hash. */
#define CASCADE_FILTER_BITS 12
#define CASCADE_FILTER_SIZE (1U << CASCADE_FILTER_BITS)

/* An ancestor the filter holds: the element, and where the run of filter_hashes its names added starts (the run ends where the next ancestor's starts). */
struct cascade_ancestor {
	struct dom_element *element;
	size_t first;
};

/*
 * Style sharing.  An element whose key (its parent, its names and the attributes the selectors name) is the key of one
 * styled before, whose parent has the same style, and whose selectors that look at more than the key (positions, states,
 * :has() and the like) answer as they did, is given the style of that one, so that its cascade is not run.  A table of
 * entries holds the styles that may be given, and tokens (what a key stood for, kept with the style of an element) stand
 * for the parent in the keys of the elements below.  Everything it holds is dropped together when the epoch moves on: the
 * table, and every token.  Only the engine's own cascade shares: a lane neither takes a style from the table nor gives one.
 */

/* The places of the memo of attribute names (whether the selectors read it), a power of two, and the longest name it keeps by its characters. */
#define CASCADE_SHARE_MEMO		256U
#define CASCADE_SHARE_NAME_UNITS	24U

/* The sets of the table of shared styles, the entries of a set, and the words of a key. */
#define CASCADE_SHARE_SETS		16U
#define CASCADE_SHARE_WAYS		4U
#define CASCADE_SHARE_KEY_WORDS		128U

/* How many styles an engine computes with no table before it makes one (an engine that styles a few elements needs none). */
#define CASCADE_SHARE_WARMUP		64U

/* The pseudo-elements the layout computes a box's style of: each is unknown of a style kept new until it is computed (pseudo_takes). */
#define CASCADE_PSEUDO_UNKNOWN \
	((1 << CSS_PSEUDO_ELEMENT_BEFORE) | (1 << CSS_PSEUDO_ELEMENT_AFTER) | (1 << CSS_PSEUDO_ELEMENT_FIRST_LETTER) | \
	    (1 << CSS_PSEUDO_ELEMENT_FIRST_LINE) | (1 << CSS_PSEUDO_ELEMENT_DETAILS_CONTENT) | (1 << CSS_PSEUDO_ELEMENT_BACKDROP) | \
	    (1 << CSS_PSEUDO_ELEMENT_SLIDER_THUMB) | (1 << CSS_PSEUDO_ELEMENT_SLIDER_TRACK) | \
	    CASCADE_PSEUDO_PROGRESS | CASCADE_PSEUDO_METER)

/* Those of the boxes inside a <progress> and inside a <meter>, which no other element has. */
#define CASCADE_PSEUDO_PROGRESS \
	((1 << CSS_PSEUDO_ELEMENT_PROGRESS_INNER) | (1 << CSS_PSEUDO_ELEMENT_PROGRESS_BAR) | (1 << CSS_PSEUDO_ELEMENT_PROGRESS_VALUE))
#define CASCADE_PSEUDO_METER \
	((1 << CSS_PSEUDO_ELEMENT_METER_INNER) | (1 << CSS_PSEUDO_ELEMENT_METER_BAR) | (1 << CSS_PSEUDO_ELEMENT_METER_OPTIMUM) | \
	    (1 << CSS_PSEUDO_ELEMENT_METER_SUBOPTIMUM) | (1 << CSS_PSEUDO_ELEMENT_METER_WORST))

/*
 * What cascade_author_decorates notes of a property: a revert took away all the page's values of it, or (else) the
 * layer whose values a revert-layer took away.  The layers are numbered from 1; the unlayered rules and the style
 * attribute have numbers of their own, and the attributes that are presentational hints are below them all (in the
 * inner-most tree).
 */
#define CASCADE_REVERTED_ALL		0xffffffffU
#define CASCADE_LAYER_UNLAYERED		0x40000000U
#define CASCADE_LAYER_ATTRIBUTE		0x40000001U
#define CASCADE_LAYER_HINT		(-1)

/* Those of the values in them. */
#define CASCADE_PSEUDO_VALUE \
	((1 << CSS_PSEUDO_ELEMENT_PROGRESS_VALUE) | (1 << CSS_PSEUDO_ELEMENT_METER_OPTIMUM) | \
	    (1 << CSS_PSEUDO_ELEMENT_METER_SUBOPTIMUM) | (1 << CSS_PSEUDO_ELEMENT_METER_WORST))

/*
 * The most selectors a style is remembered with (the ones that looked at more than the key), the most classes of a key,
 * attributes of a key and their characters.
 */
#define CASCADE_SHARE_REPLAY		32U
#define CASCADE_SHARE_CLASSES		16U
#define CASCADE_SHARE_ATTRIBUTES	8U
#define CASCADE_SHARE_UNITS		256U

/* What a style computed met that no other element may be given it for (cascade_share_store). */
#define CASCADE_SHARE_SCOPE		0x1U
#define CASCADE_SHARE_CONTAINER		0x2U
#define CASCADE_SHARE_SIBLINGS		0x4U
#define CASCADE_SHARE_ATTRIBUTE		0x8U

/* The answer of a selector that looked at more than the key: whether it matched, and whether it matched as a selector of a pseudo-element. */
#define CASCADE_SHARE_MATCHED		0x1U
#define CASCADE_SHARE_PSEUDO		0x2U

/* One selector to be asked again of an element the style is given to: the sheet it is of, and what it answered. */
struct cascade_share_replay {
	const struct css_selector *selector;
	uint32_t sheet;
	uint32_t answer;
};

/*
 * One place of the memo of attribute names, and whether the selectors of the sheets read the attribute: of a name that is an
 * atom (name is it), or of another by its characters (name NULL, length the characters' count, 0 for a free place).
 */
struct cascade_share_memo {
	const struct vm_string *name;
	uint32_t hash;
	uint32_t length;
	uint16_t units[CASCADE_SHARE_NAME_UNITS];
	int named;
};

/* What tells elements whose styles may be shared: words, and their hash. */
struct cascade_share_key {
	uint32_t count;
	uint64_t hash;
	uint64_t words[CASCADE_SHARE_KEY_WORDS];
};

/*
 * One entry of the table of styles (has_style: in use): a key and the token it stands for, the style (before any transition) an
 * element of that key came out with, the style of its parent that went with it, and the selectors it was matched again by.
 */
struct cascade_share_entry {
	uint64_t epoch;
	uint64_t token;
	uint64_t stamp;
	int has_style;
	/* Whether the style took a value only an explicit inherit passes on (css_cascade_record). */
	int takes;
	uint32_t replay_count;
	struct cascade_share_key key;
	struct css_style parent;
	struct css_style style;
	struct cascade_share_replay replay[CASCADE_SHARE_REPLAY];
};

/* One entry of the table of the keys that stand only for a token (their elements' styles are their own): the key and its token. */
struct cascade_share_token {
	uint64_t epoch;
	uint64_t token;
	uint64_t stamp;
	struct cascade_share_key key;
};

/* What one computation of an element's style knows of sharing. */
struct cascade_share {
	/* A key was made (the element is one a token can stand for). */
	int active;
	/* The element's own style may not be given or kept for others (it reads more than the key). */
	int refused;
	/* More selectors looked at more than the key than an entry holds. */
	int overflow;
	uint64_t epoch;
	uint64_t token;
	struct cascade_share_key key;
	uint32_t replay_count;
	struct cascade_share_replay replay[CASCADE_SHARE_REPLAY];
};

/*
 * The declarations texts of one kind parse to (struct cascade_hint), each text parsed once: a table of open addressing
 * probed from the text's hash (a free place has no text), the texts and the declarations in the arena, and how many
 * characters the texts kept have.
 */
struct cascade_hints {
	struct cascade_hint *table;
	size_t capacity;
	size_t count;
	size_t units;
	struct wb_arena arena;
};

/* The kinds of the texts kept parsed: one presentational hint's declaration, and a style attribute's. */
enum cascade_hint_kind {
	CASCADE_HINT_PRESENTATIONAL,
	CASCADE_HINT_STYLE,
	CASCADE_HINT_KINDS
};

/*
 * The state of one cascade, which a lane keeps of its own: the unit sizes of the element being styled, the buffers
 * the matching of one element reuses (the atoms of its classes, the index entries that may match it, the candidates
 * in rule order, a class name's characters on their way to an atom), the ancestor filter, the pseudo-element being
 * styled and what the rules give it, the position of the matching, and what the cascade notes for the engine.
 */
struct cascade_work {
	/* The line height in pixels of the element being styled (the lh unit). */
	float line_px;
	/* The zoom of the element being styled: the product through its ancestors, and its own factor. */
	float zoom_eff;
	float zoom_rel;
	struct wb_vector class_keys;
	struct wb_vector candidates;
	/* The candidates in rule order (cascade_merge_runs). */
	struct wb_vector merged;
	struct wb_units word;
	/*
	 * The ancestor filter (cascade_filter_sync): CASCADE_FILTER_SIZE counters (NULL before the first use), two for
	 * each id, class and type of the ancestors of the element last styled, which are filter_stack (struct
	 * cascade_ancestor, the root's first) with their hashes in filter_hashes.  They hold for filter_document at
	 * filter_generation; filter_on is set while they are the ancestors of the element being styled.
	 */
	uint8_t *filter;
	struct wb_vector filter_stack;
	struct wb_vector filter_hashes;
	struct wb_vector filter_chain;
	const struct dom_document *filter_document;
	uint32_t filter_generation;
	int filter_on;
	/*
	 * The lists of the background layers of the style being computed, while
	 * its declarations are applied: they are kept by the engine once, when
	 * the last declaration is applied.  Nonzero bg_pending tells the lists
	 * here, not the style's background_more, are the style's.
	 */
	struct css_background_more bg_work;
	int bg_pending;
	/* The same for the lists of the animations (anim_pending). */
	struct css_animation_more anim_work;
	int anim_pending;
	/* The pseudo-element being styled (CSS_PSEUDO_ELEMENT_NONE for the element itself), and the bits of those some rule gives the element. */
	int pseudo_wanted;
	/* Whether the box inside a meter that is being styled has the theme's look, which :-internal-native-look asks. */
	int native_look;
	int pseudo_seen;
	/* Set while a declaration takes a value of the parent's by an explicit inherit (css_engine_compute_pseudo clears it first and reads it). */
	int pseudo_took;
	/* While an element is styled: the sum over the selectors of its pseudo-elements that match it (css_style.pseudo_rules). */
	uint32_t pseudo_rules_seen;
	/* The view transition pseudo-element being styled: its name, its classes, and whether selectors' names count. */
	const struct vm_string *vt_name;
	const struct vm_string *vt_classes[4];
	int vt_class_count;
	int vt_names;
	int vt_siblings;
	/* The seconds the view transition's animations have run for the pseudo-element being styled (negative: no clock). */
	float vt_elapsed;
	/* The element being styled. */
	struct dom_element *current;
	/* The @scope root :scope and & stand for while a scoped selector is matched (NULL: the root element). */
	struct dom_element *scope_root;
	/* The owner of the sheet whose rules are being matched (NULL for none). */
	struct dom_element *sheet_owner;
	/*
	 * The tree a sheet's selectors are matched in: the shadow root of its owner (NULL for the
	 * document's tree).  scope_any is set when every tree is matchable (the user agent's sheet,
	 * a script's query, or a page without shadow trees); scope_bypass is an element exempt from
	 * the tree check (the subject of ::part(), the host in :host()).
	 */
	struct dom_node *sheet_scope;
	int scope_any;
	/* The top of the copy being styled (css_engine_compute_copy): the selectors see no parent and no sibling of it (NULL: none). */
	const struct dom_element *copy_root;
	/*
	 * What the selector being matched for a style asked of the places of elements (cascade_children_note), kept
	 * while children_keeping is set and recorded only once the selector is known to be able to match
	 * (cascade_selector_test; a full list, or a note made when nothing is kept, is recorded at once).  optimistic
	 * matches as if every place among siblings were the one wanted; optimistic_skip takes the next compound to match.
	 */
	struct cascade_children_kept { struct dom_node *node; uint32_t flags; } children_kept[CASCADE_CHILDREN_KEPT];
	int children_kept_count;
	int children_keeping;
	int optimistic;
	int optimistic_skip;
	/* Set while a script's query is matched: no style is made from it, so nothing is recorded. */
	int children_quiet;
	const struct dom_element *scope_bypass;
	/* The shadow tree the declaration being applied came from (NULL: the document's). */
	const struct dom_node *apply_tree;
	/* While the animations are applied: the properties an !important declaration sets, by cascade_animation_key (NULL: none). */
	const unsigned char *animation_held;
	/* The custom property declarations the animations of the element being styled show now (the cascade is computed again with them), and whether that second computation runs. */
	const struct css_declaration *anim_customs[CASCADE_ANIM_CUSTOMS];
	int anim_custom_count;
	int anim_custom_again;
	/* The values the animations mix of registered custom properties, as declarations anim_customs points at (by the same place). */
	struct css_declaration anim_mixed[CASCADE_ANIM_CUSTOMS];
	struct css_token anim_mixed_tokens[CASCADE_ANIM_CUSTOMS][CASCADE_ANIM_MIXED_TOKENS];
	/*
	 * Which elements are roots of which @scope (allocated when first used;
	 * NULL before), and the generation that makes its entries current:
	 * it moves on for each sheet of each cascade, so nothing is cleared.
	 */
	struct cascade_scope_memo *scope_memo;
	uint32_t scope_generation;
	/* The directionality of the elements :dir() asked of (cascade_directionality; allocated when first used, NULL before). */
	struct cascade_dir_memo *dir_memo;
	/* The answers of forms and fieldsets to :valid and :invalid (cascade_validity_kept; allocated when first used, NULL before). */
	struct cascade_validity_memo *validity_memo;
	/* Whether the pass of a link's visited color is being made, and whether the cascade looked at a link's :link or :visited (only then can that pass give another color). */
	int visited_pass;
	int visited_looked;
	/* Nonzero on a lane: the cascade gives up what only the walk that keeps the styles may read or write (cascade_stop). */
	int ahead;
	/*
	 * On a lane: what the visited pass reads of a link's history instead of the engine's lookup (css_lane_set_visited); NULL: the
	 * cascade gives up every style that needs the history.
	 */
	int (*visited_read)(void *context, const struct dom_element *element, int *visited);
	void *visited_read_context;
	/* Where a lane's cascade leaves what it would have set outside the style (NULL while none runs). */
	struct css_cascade_record *record;
	/*
	 * Nonzero while the cascade is made again with the font size the element shows: font_shown, which the other lengths are
	 * measured from, and font_start, the one it shows without its animations, which they start from.
	 */
	int font_forced;
	float font_shown;
	float font_start;
	/* Nonzero while an element's starting style is computed: the rules inside @starting-style count, the animations do not. */
	int starting;
	/* Set when a rule inside @starting-style matched while starting was. */
	int starting_matched;
	/* Nonzero while a font size is measured from the size the parent shows, not the one it goes to (cascade_parent_font). */
	int font_parent_shown;
	/*
	 * The root whose cascade began last (NULL: none since its commit) and the engine's root values before it: a cascade of the
	 * root made again with the font size it shows is compared with them, not with the ones the first gave.
	 */
	const struct dom_element *root_kept;
	float root_kept_font;
	float root_kept_zoom;
	float root_kept_line;
	int root_kept_moved;
	/* Where the cascades add their times (NULL: none). */
	struct css_cascade_times *times;
	/*
	 * Style sharing, while the engine's own cascade computes a style: share_rec is where the selectors that look at more
	 * than the key are noted (NULL when none is, and always on a lane), share_touch counts them as they look, and share_taint
	 * tells what the computation met that keeps its style to itself.
	 */
	struct cascade_share *share_rec;
	uint32_t share_touch;
	unsigned share_taint;
	/*
	 * The engine's lock while this lane holds it: how many nested takes (cascade_lock_enter) it is inside, and how many
	 * times it took the lock in all (css_lane_locks).
	 */
	unsigned lock_depth;
	uint64_t lock_count;
	/* The memo of the names looked up in the custom property lists, which a lane keeps of its own (cascade_custom_cached; NULL before the first). */
	struct cascade_custom_memo *custom_memo;
	/*
	 * The texts the lane's cascades parsed while the engine was shared and its tables lacked them, for the lane's other
	 * elements; the engine's tables get them when the lane closes (cascade_hints_give).
	 */
	struct cascade_hints hints[CASCADE_HINT_KINDS];
};

struct css_engine {
	/* The engine whose tables the cascade writes: the engine itself, or for a lane the engine it was opened on. */
	struct css_engine *home;
	struct vm_heap *heap;
	/* Makes the URL a style attribute names absolute (NULL: they stay as written). */
	css_url_resolver url_resolve;
	void *url_context;
	/* The same by the element whose style attribute it is (used in place of url_resolve when set). */
	css_element_url_resolver element_url_resolve;
	void *element_url_context;
	struct wb_vector sheets;
	struct vm_string *atom_id;
	struct vm_string *atom_class;
	struct vm_string *atom_style;
	struct vm_string *atom_href;
	float root_font_size;
	/* The line height in pixels of the root (the rlh unit). */
	float root_line_px;
	/*
	 * Whether the root's font size, zoom or line height changed while it was styled: what every other element kept is
	 * stale then, since rem, rlh and the root's zoom are measured from the root's style alone and not inherited.  A value
	 * of the root that the engine copies for the units of other elements must be added to that test too (the writing
	 * mode, which vi and vb follow, is inherited, so it reaches them through their parents).
	 */
	int root_moved;
	/*
	 * Whether the walk that brings the styles current must visit every element: the engine is new, or something made styles
	 * stale without telling which elements (all of them dropped or retired, or one that could not be kept).  Otherwise the
	 * elements that went stale carry a mark on their nodes (dom_changes_mark_restyle), and only those are visited.
	 */
	int restyle_whole;
	/* Whether the engine marks on the nodes the elements whose kept styles go stale (css_engine_set_marks): without, restyle_whole stands always. */
	int marks;
	/* The zoom the whole document is under (a frame's zoom: the root starts from it). */
	float base_zoom;
	/* The root element's zoom, which rem units are unscaled by. */
	float root_zoom;
	float viewport_width;
	/* Whether the root element's writing mode is vertical (vi and vb follow it). */
	int root_vertical;
	float viewport_height;
	/* The screen's size in CSS pixels (device-width, device-height); 0 while not known. */
	float screen_width;
	float screen_height;
	/* Nonzero when the view's color scheme is dark (prefers-color-scheme). */
	int dark;
	/* The color scheme the document asks for (its color-scheme meta, the CSS_COLOR_SCHEME_ bits): that of the elements whose color-scheme is normal. */
	unsigned page_scheme;
	/* Nonzero when scripting is enabled for the document (the scripting media feature). */
	int scripting;
	/*
	 * The walks of the changes of a class or an id since the style pass last took the marks (cascade_name_walks): the
	 * document and its style_taken they began at (name_pass_known 0: none yet), how many more elements they may look at, and
	 * the elements last walked from, the next of them to be replaced at name_walk_next.
	 */
	const struct dom_document *name_document;
	uint32_t name_pass;
	int name_pass_known;
	size_t name_budget;
	struct cascade_name_walk name_walks[CASCADE_NAME_WALKS];
	size_t name_walk_next;
	struct wb_arena arena;
	/*
	 * The grid areas and template line names styles point to, copied into
	 * the arena (a declaration's own arena may end sooner); one copy of
	 * each distinct value.
	 */
	struct wb_vector kept_areas;
	/*
	 * Values copied into the arena (struct cascade_kept), each kept once: a
	 * table of open addressing, probed from the hash of the bytes (a free
	 * place has no data).
	 */
	struct cascade_kept *kept_table;
	size_t kept_capacity;
	size_t kept_count;
	struct wb_vector kept_names;
	/* The active view transition: whether there is one, and its types. */
	int vt_active;
	const struct vm_string *vt_types[8];
	int vt_type_count;
	struct cascade_classes *class_table;
	size_t class_capacity;
	size_t class_count;
	struct wb_vector class_atoms;
	struct wb_buffer class_text;
	/*
	 * The declarations the texts of presentational hints and of style attributes parse to, each text parsed once for
	 * the engine's life, a table for each kind (each kind fills its own).  Only the thread that uses the engine adds to
	 * them, while no lane shares the engine; the texts the lanes parsed meanwhile wait in hint_pending (one after
	 * another, each told in hint_pending_texts) until the sharing ends.
	 */
	struct cascade_hints hints[CASCADE_HINT_KINDS];
	struct wb_units hint_pending;
	struct wb_vector hint_pending_texts;
	struct cascade_cached *style_table;
	size_t style_capacity;
	size_t style_count;
	/* The shared values the kept styles' grid tracks point at (css/intern.h). */
	struct css_intern *intern;
	/* How many styles were computed and how many were given from the kept ones (css_engine_counts). */
	uint64_t stat_computed;
	uint64_t stat_hits;
	uint64_t stat_dropped;
	/*
	 * Grows each time a kept style of an SVG element may come out different (it goes stale, is dropped or changes) and
	 * each time every kept style does: css_engine_svg_epoch.  A style kept new is no change of one kept before.  An
	 * engine starts at a value no other starts at.
	 */
	uint64_t svg_epoch;
	/* How many styles css_engine_restyle found current (they are not counted in stat_hits: the layout that follows counts its own). */
	uint64_t stat_restyle_hits;
	/* The bytes the engine took from its arena for what it keeps until it goes (custom properties, kept values, grid areas and names, shapes), not counting the tables that find them: css_engine_arena_bytes. */
	uint64_t stat_arena;
	/* The nodes of custom properties made so far, by content (custom_capacity places, a power of two, none before the first node; custom_count are taken). */
	struct cascade_custom_slot *custom_slots;
	size_t custom_capacity;
	size_t custom_count;
	/* The memo of the names looked up in those lists (cascade_custom_cached; NULL before the first). */
	struct cascade_custom_memo *custom_memo;
	/* Told of an element whose style came out different from the one kept (or that had none kept): the layout must be made again for it. */
	void (*changed)(void *context, struct dom_element *element);
	void *changed_context;
	/*
	 * Told instead of changed of an element whose style came out different only in what is painted of its box (css_style_paint_only),
	 * or of one drawn in an inline svg's picture (cascade_svg_drawn): its box, or the svg's, may be painted again as it stands, with
	 * the new values (NULL: changed is told).
	 */
	void (*painted)(void *context, struct dom_element *element);
	void *painted_context;
	/* Told of the style kept before and the one that takes its place, just before it does. */
	void (*restyling)(void *context, struct dom_element *element, const struct css_style *before, const struct css_style *after, int ticked);
	void *restyling_context;
	/* The page's running transitions, which change the styles the cascade gave (NULL: none). */
	struct css_motions *motions;
	/*
	 * What a style changes from when the engine keeps it again since the last layout (css_engine_settle): the styles kept before all
	 * were dropped at once, and those of the engine this one took the place of (css_engine_set_previous).
	 */
	struct cascade_cached *before_table;
	size_t before_capacity;
	struct css_engine *previous;
	/* What the selectors of the sheets look at (CASCADE_FEATURE_*), found when first asked (features_valid) and again after a sheet is added. */
	unsigned features;
	int features_valid;
	/* The :has() of the sheets that can be traced (css_has_entry), found with the features. */
	const struct css_has_entry **has_entries;
	size_t has_entry_count;
	/* The states of the user's doings (DOM_USER_*) the sheets' selectors name, those named inside a :has() and those named in the S of an :nth-child(of S), found with the features. */
	unsigned user_states;
	unsigned has_user_states;
	unsigned nth_user_states;
	/* What the :has() mention, by name: a table of slots, each with the run of has_refs (numbers in has_entries) of the :has() that mention it, and which kinds of name there are at all (1 << CSS_HAS_*). */
	struct cascade_has_slot *has_slots;
	size_t has_slot_capacity;
	uint16_t *has_refs;
	unsigned has_kinds;
	css_container_lookup container_lookup;
	void *container_context;
	struct vm_string *atom_part;
	struct vm_string *atom_exportparts;
	/* The generic family the initial font-family names, as the UA sheet's root does. */
	struct vm_string *atom_serif;
	/* Whether the document has shadow trees, whose sheets' selectors are matched in their own tree. */
	int shadow_scopes;
	/*
	 * Whether the engine styled an element with an auto direction (a dir=auto, or a bdi without a dir of its own): until it
	 * has, no style it keeps comes from one, and a change of a text or of the children leaves nothing of the kind to mark.
	 * Set once and never cleared; a lane sets it in its engine's own field, under the lock (cascade_auto_note).
	 */
	int auto_directions;
	int container_missed;
	struct wb_vector container_uses;
	/*
	 * How many times a style computed met a query container (it counts
	 * on until the page clears it), and whether the style css_engine_compute
	 * gave last did.
	 */
	uint32_t container_lookups;
	int compute_contained;
	int (*visited_lookup)(void *, struct dom_element *);
	void *visited_context;
	/* Who judges the validity of a control that the DOM alone cannot (css_engine_set_control_check; NULL: nobody). */
	int (*control_check)(void *, struct dom_element *, unsigned *);
	void *control_context;
	/* The log of the styles given and committed (css_engine_style_log_begin): its level (0: none), how many entries and their hash. */
	int log_level;
	uint64_t log_entries;
	uint64_t log_hash;
	/*
	 * Style sharing (the engine's own cascade only; a lane reads none of it).  share_epoch moves on whenever what an entry
	 * or a token stood for may have changed.  The table of entries with styles, and the table of the keys that stand only for
	 * a token (so that neither takes the places of the other), are made once share_misses styles were computed without them.
	 * The names of the attributes the sheets' selectors read are a table of atoms by their addresses, found when first asked
	 * and again after a sheet is added, with whether any may be read and whether the values of class and id are; share_memo
	 * (CASCADE_SHARE_MEMO places, made after the table of entries) holds what it answered for the attribute names met last.
	 */
	uint64_t share_epoch;
	uint64_t share_tokens;
	uint64_t share_stamp;
	uint32_t share_misses;
	struct cascade_share_entry *share_table;
	struct cascade_share_token *share_token_table;
	const struct vm_string **share_names;
	size_t share_name_capacity;
	int share_names_valid;
	int share_names_all;
	int share_class_value;
	int share_id_value;
	struct cascade_share_memo *share_memo;
	/*
	 * While lanes on several threads share the engine (css_engine_concurrent_begin): the lock of its tables of values
	 * (NULL otherwise).  It is the same as lanes_mutex, which is made at the first sharing and kept until the engine
	 * goes (the shared part is copied into every lane and compared at its close, so it holds the pointers only, never
	 * the mutex's bytes).  A lane writes neither of them: the thread that uses the engine sets them while no lane is open.
	 */
	struct wb_mutex *lanes_lock;
	struct wb_mutex *lanes_mutex;
	/* How many styles had been dropped or invalidated (stat_dropped) when css_engine_drops_since last set the mark. */
	uint64_t drops_mark;
	/* The @property rules of the sheets, in the order of the sheets (struct cascade_registration; the last that holds of a name wins). */
	struct wb_vector registry;
	/* What the layout's computing ahead learned of this engine's styles (css_engine_ahead_memo), and how many styles the engine's own cascade took from style sharing. */
	struct css_ahead_memo ahead_memo;
	uint64_t share_hit_count;
	/* The chunks of the table of kept calculations the styles may hold (the home engine's: a lane adds to it through home, under the table's lock). */
	struct css_calc_holder calc_holder;
	/*
	 * The state of the cascade being made, which a lane keeps of its own.  Everything before it is the engine's
	 * shared part: a lane copies it from its engine (home points at it) and writes nothing there, but through home
	 * to the tables that grow (the arena, the kept values, the custom nodes, the classes).  The check a lane's close
	 * makes covers the fields only, not what they point to.  It stays the last member.
	 */
	struct cascade_work work;
};

/*
 * A lane of an engine: the view the cascades of the lane run on (the engine's shared part as it was copied, with a
 * work of its own) and a second copy of the shared part, which css_lane_close compares the view with.
 */
struct css_lane {
	struct css_engine view;
	unsigned char head[offsetof(struct css_engine, work)];
};

/* The constants of the 64-bit FNV-1a hash of the style log. */
#define CASCADE_LOG_BASIS 0xcbf29ce484222325ULL
#define CASCADE_LOG_PRIME 0x100000001b3ULL

/* What became of a style the log tells: given from the ones kept, or what committing it did. */
#define CASCADE_LOG_HIT 1
#define CASCADE_LOG_NEW 2
#define CASCADE_LOG_SAME 3
#define CASCADE_LOG_CUSTOM 4
#define CASCADE_LOG_BOXLESS 5
#define CASCADE_LOG_CHANGED 6
#define CASCADE_LOG_PAINTED 7
#define CASCADE_LOG_SUPPRESSED 8

/* The functions a commit told, as the log's bits: the restyling, changed and painted functions, and the retiring of the others by a new root size. */
#define CASCADE_LOG_CALL_RESTYLING 1U
#define CASCADE_LOG_CALL_CHANGED 2U
#define CASCADE_LOG_CALL_PAINTED 4U
#define CASCADE_LOG_CALL_ROOT 8U

/*
 * One query container whose size the engine's styles were computed with;
 * the page checks it against each new layout.
 */
struct cascade_container_use {
	const struct dom_element *element;
	float width;
	float height;
};

/*
 * One element's computed style, kept by the engine so that a
 * layout again (an image or a font arrived) does not run the cascade for
 * every element again.  The engine is made anew when the document or its
 * sheets change, and forgets the styles when the viewport changes; an
 * element's parent style is the same whenever the engine computes it (the
 * layout and the style dump walk the tree alike).  contained tells whether
 * computing it met a query container.
 */
struct cascade_cached {
	struct dom_element *element;
	struct css_style *style;
	int contained;
	/* The style took a value of the parent's that only an explicit inherit passes on (css_cascade_record). */
	int takes;
	/*
	 * The element's pseudo-elements (bits of 1 << CSS_PSEUDO_ELEMENT_*) whose styles took such a value of its style, as last
	 * computed (css_engine_compute_pseudo); CASCADE_PSEUDO_UNKNOWN's are set until each is computed of the kept style.
	 */
	int pseudo_takes;
	/* The element's styles were invalidated: the kept style is the one to compare the new one with. */
	int stale;
	/* It was invalidated only because animations or transitions moved (its own, or those of what it inherits from). */
	int ticked;
	/* What the element's key stood for when its style was computed, valid while share_epoch is the engine's (0: nothing). */
	uint64_t share_token;
	uint64_t share_epoch;
};

/*
 * One class attribute's words as atoms, which the engine
 * keeps for as long as it lives so that a class selector compares
 * pointers instead of characters.  An entry is found by the attribute's
 * characters, never by its string's address (the string may be freed or
 * moved by the heap while the entry stays): their hash and length, their
 * form, and where the engine's copy of them begins in class_text.  The run
 * of class_atoms holds the words some sheet names (a word no sheet names
 * has no atom, and no selector can name it).
 */
struct cascade_classes {
	uint32_t hash;
	uint32_t length;
	uint32_t text;
	uint32_t start;
	uint32_t count;
	uint32_t flags;
};

/* The text of one presentational hint's declaration (up to its semicolon) or of a style attribute, its hash, and what it parses to. */
struct cascade_hint {
	const uint16_t *text;
	size_t length;
	uint32_t hash;
	const struct css_declaration *declarations;
	size_t count;
};

/*
 * How many texts the engine keeps parsed at most, the longest text it keeps, and how many characters all the texts it
 * keeps may have (what a text parses to grows with its length): a text past them is parsed each time.
 */
#define CASCADE_HINT_MAX 1024U
#define CASCADE_HINT_LONGEST 512U
#define CASCADE_HINT_UNITS 65536U

/* The same for the style attributes' texts, which have a table of their own (one-time texts do not push the hints out). */
#define CASCADE_STYLE_TEXT_MAX 768U
#define CASCADE_STYLE_TEXT_UNITS 49152U

/* A text a lane gave the engine (cascade_hints_give): its length and kind. */
struct cascade_hint_pending {
	size_t length;
	enum cascade_hint_kind kind;
};

/* cascade_classes.flags: the entry is used, and its characters are UTF-16 units (else Latin-1 bytes). */
#define CASCADE_CLASSES_USED 0x1U
#define CASCADE_CLASSES_WIDE 0x2U

/*
 * One declaration that applies to the element being styled, with what
 * orders it among the others: its sheet's place in the cascade, its
 * rule's place in the sheet and its own place in the rule, packed.
 */
struct cascade_match {
	const struct css_declaration *declaration;
	int rank;
	uint32_t specificity;
	/* How many generations the element is below its @scope root (CASCADE_UNSCOPED outside @scope); nearer wins. */
	uint32_t proximity;
	/* The cascade layer's weight (a later layer is more; no layer is the most; the reverse for !important). */
	uint32_t layer;
	uint64_t order;
	/* The declaration comes from a shadow tree (its sheet's, or its element's own style): that tree's root. */
	int scoped;
	/* The number from 1 of the match before it in the list that sets the same property, 0 for none (cascade_link_properties). */
	uint32_t earlier;
	const struct dom_node *tree;
};

/* One legacy keyword and the declaration it stands for. */
struct cascade_hint_keyword {
	const char *keyword;
	const char *declaration;
};

/* The legacy align and valign keyword mappings. */
static const struct cascade_hint_keyword cascade_table_align[] = {
	{ "center", "margin-left:auto;margin-right:auto;" },
	{ "left", "float:left;" },
	{ "right", "float:right;" },
	{ NULL, NULL }
};

static const struct cascade_hint_keyword cascade_text_align[] = {
	{ "left", "text-align:left;" },
	{ "right", "text-align:right;" },
	{ "center", "text-align:center;" },
	{ "justify", "text-align:justify;" },
	{ NULL, NULL }
};

static const struct cascade_hint_keyword cascade_vertical_align[] = {
	{ "top", "vertical-align:top;" },
	{ "middle", "vertical-align:middle;" },
	{ "bottom", "vertical-align:bottom;" },
	{ "baseline", "vertical-align:baseline;" },
	{ NULL, NULL }
};

/* A MathML element's dir attribute (the user agent's [dir] rules style only HTML elements). */
static const struct cascade_hint_keyword cascade_direction[] = {
	{ "ltr", "direction:ltr;" },
	{ "rtl", "direction:rtl;" },
	{ NULL, NULL }
};

/* A <br>'s clear attribute (all and both clear both sides). */
static const struct cascade_hint_keyword cascade_clear[] = {
	{ "left", "clear:left;" },
	{ "right", "clear:right;" },
	{ "all", "clear:both;" },
	{ "both", "clear:both;" },
	{ NULL, NULL }
};

/* An SVG presentation attribute: its name (the property it sets), the name's length, and whether a bare number is in pixels. */
struct cascade_svg_hint {
	const char *name;
	size_t length;
	int svg_length;
};

/* The SVG presentation attributes, in the order their declarations are made. */
#define CASCADE_SVG_HINT(name, svg_length) { name, sizeof(name) - 1U, svg_length }
static const struct cascade_svg_hint cascade_svg_hints[] = {
	CASCADE_SVG_HINT("fill", 0), CASCADE_SVG_HINT("stroke", 0), CASCADE_SVG_HINT("color", 0), CASCADE_SVG_HINT("opacity", 0),
	CASCADE_SVG_HINT("font-size", 1), CASCADE_SVG_HINT("font-weight", 0), CASCADE_SVG_HINT("font-family", 0),
	CASCADE_SVG_HINT("visibility", 0), CASCADE_SVG_HINT("fill-opacity", 0), CASCADE_SVG_HINT("stroke-opacity", 0),
	CASCADE_SVG_HINT("stroke-width", 1), CASCADE_SVG_HINT("stroke-linecap", 0), CASCADE_SVG_HINT("stroke-linejoin", 0),
	CASCADE_SVG_HINT("stroke-miterlimit", 0), CASCADE_SVG_HINT("fill-rule", 0), CASCADE_SVG_HINT("text-anchor", 0),
	CASCADE_SVG_HINT("dominant-baseline", 0), CASCADE_SVG_HINT("stop-color", 0), CASCADE_SVG_HINT("stop-opacity", 0),
	CASCADE_SVG_HINT("flood-color", 0), CASCADE_SVG_HINT("flood-opacity", 0), CASCADE_SVG_HINT("lighting-color", 0),
	CASCADE_SVG_HINT("overflow", 0)
};
#define CASCADE_SVG_HINT_COUNT (sizeof(cascade_svg_hints) / sizeof(cascade_svg_hints[0]))

/* The SVG elements whose geometry attributes (x, y, cx, cy, r, rx and ry) are presentation attributes, and the ones each has. */
struct cascade_svg_geometry {
	const char *element;
	const char *attributes[4];
};

static const struct cascade_svg_geometry cascade_svg_geometries[] = {
	{ "svg", { "x", "y", NULL, NULL } },
	{ "rect", { "x", "y", "rx", "ry" } },
	{ "image", { "x", "y", NULL, NULL } },
	{ "use", { "x", "y", NULL, NULL } },
	{ "foreignObject", { "x", "y", NULL, NULL } },
	{ "circle", { "cx", "cy", "r", NULL } },
	{ "ellipse", { "cx", "cy", "rx", "ry" } }
};

static int cascade_collect(struct css_engine *engine, struct dom_element *element, struct wb_vector *matches, struct wb_arena *scratch);
static int cascade_resolve_url(struct css_engine *engine, struct dom_element *element, struct vm_string **url);
static int cascade_resolve_urls(struct css_engine *engine, struct dom_element *element, struct css_declaration *declarations, size_t count);
static int cascade_svg_default(struct css_engine *engine, const struct dom_element *element, struct wb_vector *matches, struct wb_arena *scratch);
static int cascade_presentational(struct css_engine *engine, struct dom_element *element, struct wb_vector *matches, struct wb_arena *scratch);
static int cascade_hint_ascii(struct wb_units *units, const char *text);
static int cascade_hint_length(struct wb_units *units, const char *property, const struct vm_string *value);
static int cascade_hint_color(struct wb_units *units, const char *property, const struct vm_string *value);
static int cascade_hint_value(struct wb_units *units, const char *property, const struct vm_string *value);
static int cascade_hint_svg_length(struct wb_units *units, const char *property, const struct vm_string *value);
static int cascade_svg_hint_of(const struct vm_string *name);
static int cascade_hint_add(struct css_engine *engine, struct wb_arena *scratch, const struct wb_units *units, struct wb_vector *matches);
static int cascade_hint_parse(struct css_engine *engine, struct wb_arena *scratch, enum cascade_hint_kind kind, const uint16_t *text, size_t length, const struct css_declaration **declarations, size_t *count);
static int cascade_names_urls(const struct css_declaration *declarations, size_t count);
static void cascade_hints_init(struct cascade_hints *hints);
static void cascade_hints_release(struct cascade_hints *hints);
static const struct cascade_hint *cascade_hints_find(const struct cascade_hints *hints, const uint16_t *text, size_t length, uint32_t hash);
static int cascade_hints_keep(struct vm_heap *heap, struct cascade_hints *hints, enum cascade_hint_kind kind, const uint16_t *text, size_t length, uint32_t hash, const struct cascade_hint **kept);
static struct cascade_hint *cascade_hints_slot(const struct cascade_hints *hints, const uint16_t *text, size_t length, uint32_t hash);
static void cascade_hints_give(struct css_engine *engine);
static void cascade_hints_take(struct css_engine *engine);
static const struct vm_string *cascade_html_attribute(const struct dom_element *element, const char *name);
static int cascade_hint_equal(const struct vm_string *value, const char *keyword);
static int cascade_hint_keywords(struct wb_units *units, const struct vm_string *value, const struct cascade_hint_keyword *keywords);
static int cascade_element_keys(struct css_engine *engine, struct dom_element *element, struct vm_string **id, struct vm_string **type);
static int cascade_name_atoms(struct css_engine *engine, struct dom_element *element, struct vm_string **id, struct vm_string **type);
static void cascade_filter_sync(struct css_engine *engine, struct dom_element *element);
static struct dom_element *cascade_filter_parent(const struct dom_element *element);
static int cascade_filter_push(struct css_engine *engine, struct dom_element *element);
static int cascade_filter_add(struct css_engine *engine, const struct vm_string *name);
static void cascade_filter_pop(struct css_engine *engine, size_t count);
static int cascade_filter_passes(const struct css_engine *engine, const struct css_index_entry *entry);
static int cascade_merge_runs(struct css_engine *engine, const struct css_index_entry **list, size_t *count);
static uint64_t cascade_entry_key(const struct css_index_entry *entry);
static int cascade_add_bucket(struct css_engine *engine, const struct css_rule_index *index, const struct css_index_bucket *bucket);
static int cascade_collect_sheet(struct css_engine *engine, struct dom_element *element, const struct css_sheet *sheet, uint64_t sheet_number, struct vm_string *id, struct vm_string *type, struct wb_vector *matches);
static int cascade_entry_compare(const void *left, const void *right);
static int cascade_add_declarations(struct wb_vector *matches, const struct css_declaration *declarations, size_t count, int origin, uint32_t specificity, uint32_t proximity, int layer, uint64_t order, const struct dom_node *tree);
static struct dom_element *cascade_scope_parent(const struct css_engine *engine, struct dom_element *element);
static int cascade_scoped_matches(struct css_engine *engine, struct dom_element *element, const struct css_scope *scope, const struct css_selector *selector, uint32_t *proximity);
static int cascade_scope_root(struct css_engine *engine, struct dom_element *root, const struct css_scope *scope);
static int cascade_scope_root_compute(struct css_engine *engine, struct dom_element *root, const struct css_scope *scope);
static int cascade_in_scope(struct css_engine *engine, struct dom_element *element, struct dom_element *root, const struct css_scope *scope);
static int cascade_compare(const void *left, const void *right);
static int cascade_customs(struct css_engine *engine, struct css_style *style, const struct cascade_match *matches, size_t count);
static int cascade_custom_declare(struct css_engine *engine, struct css_style *style, const struct css_custom *inherited, struct wb_arena *drafts, struct wb_vector *owned, struct wb_vector *made, struct vm_string *name, const struct css_token *tokens, size_t count);
static int cascade_customs_equal(const struct css_custom *left, const struct css_custom *right);
static int cascade_customs_make(struct css_engine *engine, struct css_style *style, const struct cascade_match *matches, size_t count, const struct css_custom *inherited, struct wb_arena *drafts, struct wb_vector *owned, struct wb_vector *made, struct wb_vector *tokens);
static int cascade_tokens_same(const struct css_token *left, const struct css_token *right, size_t count);
static uint32_t cascade_custom_hash(const struct css_custom *node);
static int cascade_custom_intern(struct css_engine *engine, const struct css_custom *draft, const struct css_custom **kept);
static void cascade_custom_metrics(const struct css_engine *engine, const struct css_style *style, struct css_custom_metrics *metrics);
static int cascade_tokens_alike(const struct css_token *left, size_t left_count, const struct css_token *right, size_t right_count);
static int cascade_customs_computed(struct css_engine *engine, struct css_style *style, const struct css_custom *inherited);
static int cascade_substitute(struct css_engine *engine, const struct css_custom *list, const struct css_custom *shared, const struct css_token *tokens, size_t count, int depth, struct wb_arena *texts, struct wb_vector *out);
static int cascade_substitute_env(struct css_engine *engine, const struct css_custom *list, const struct css_custom *shared, const struct css_token *tokens, size_t count, int depth, struct wb_arena *texts, struct wb_vector *out);
static int cascade_substitute_attr(struct css_engine *engine, const struct css_custom *list, const struct css_custom *shared, const struct css_token *tokens, size_t count, int depth, struct wb_arena *texts, struct wb_vector *out);
static int cascade_substitute_if(struct css_engine *engine, const struct css_custom *list, const struct css_custom *shared, const struct css_token *tokens, size_t count, int depth, struct wb_arena *texts, struct wb_vector *out);
static int cascade_if_condition(struct css_engine *engine, const struct css_custom *list, const struct css_custom *shared, const struct css_token *tokens, size_t count, int depth, struct wb_arena *texts, int style, int *error);
static int cascade_if_test(struct css_engine *engine, const struct css_custom *list, const struct css_custom *shared, const struct css_token *tokens, size_t count, int depth, struct wb_arena *texts, int style, int *error);
static int cascade_if_media(struct css_engine *engine, const struct css_token *tokens, size_t count, struct wb_arena *texts, int *error);
static int cascade_if_style(struct css_engine *engine, const struct css_custom *list, const struct css_custom *shared, const struct css_token *tokens, size_t count, int depth, struct wb_arena *texts, int *error);
static int cascade_attr_syntax(const struct css_token *tokens, size_t count, int *syntaxes, size_t *syntax_count);
static size_t cascade_function_end(const struct css_token *tokens, size_t count, size_t start);
static const struct css_custom *cascade_custom_cached(struct css_engine *engine, const struct css_custom *list, const struct css_custom *shared, const struct css_token *name);
static const struct css_custom *cascade_custom_find(const struct css_custom *list, const struct css_token *name);
static const struct css_custom *cascade_custom_lookup(const struct css_custom *list, const struct vm_string *name);
static const struct css_custom *cascade_custom_first(struct css_engine *engine, const struct css_custom *list, const struct vm_string *atom);
static int cascade_custom_keyword(const struct css_token *tokens, size_t count);
static int cascade_registry_add(struct css_engine *engine);
static int cascade_registry_base(struct css_engine *engine, const struct css_custom **base);
static void cascade_custom_unset(struct css_engine *engine, const struct css_property_rule *rule, const struct css_custom *inherited, struct css_custom *node);
static const struct css_property_rule *cascade_registration_find(const struct css_engine *engine, const struct vm_string *name);
static int cascade_write_tokens(const struct css_token *tokens, size_t count, struct wb_units *out);
static int cascade_write_ascii(struct wb_units *out, const char *ascii);
static int cascade_write_name(struct wb_units *out, const uint16_t *text, size_t length, int identifier);
static int cascade_write_number(struct wb_units *out, double value);
static int cascade_write_token(struct wb_units *out, const struct css_token *token);
static int cascade_comment_between(const struct css_token *left, const struct css_token *right);
static int cascade_keep_tokens(struct css_engine *engine, const struct css_token *tokens, size_t count, const struct css_token **kept);
static int cascade_resolve_pending(struct css_engine *engine, const struct css_style *style, struct wb_vector *list, struct wb_arena *scratch);
static int cascade_scheme_tokens(const struct css_style *style, const struct css_declaration *declaration, struct wb_arena *texts, struct wb_vector *tokens);
static int cascade_color_scheme_early(struct css_engine *engine, struct css_style *style, const struct css_style *parent, const struct cascade_match *matches, size_t count, struct wb_arena *scratch);
static struct css_length cascade_calc(struct css_engine *engine, const struct css_calc *calc, float font_size, float basis);
static float cascade_calc_pixels(struct css_engine *engine, const struct css_calc *calc, float font_size, float basis);
static float cascade_calc_percent_scale(struct css_engine *engine, float basis);
static float cascade_calc_sum_pixels(struct css_engine *engine, const struct css_calc_sum *sum, float font_size);
static int cascade_calc_layout_percent(const struct css_calc *calc);
static int cascade_calc_nested_percent(const struct css_calc *calc);
static uint32_t cascade_calc_keep(struct css_engine *engine, const struct css_calc *calc, float font_size, int nonnegative);
static struct css_length cascade_kept_length(uint32_t entry);
static struct css_length cascade_calc_top(struct css_engine *engine, const struct css_calc *calc, float font_size, float basis);
static void cascade_container(struct css_engine *engine, float *width, float *height);
static int cascade_container_holds(struct css_engine *engine, const struct css_media *conditions);
static int cascade_candidate_matches(struct css_engine *engine, struct dom_element *element, const struct css_selector *selector);
static int cascade_style_same_but_custom(const struct css_style *kept, const struct css_style *style);
static int cascade_element_root(const struct dom_element *element);
static int cascade_pseudo_boxes(const struct css_style *style, int root);
static int cascade_pseudo_moves(const struct css_engine *engine, int pseudo);
static int cascade_style_boxless(const struct dom_element *element, const struct css_style *kept, const struct css_style *style);
static int cascade_svg_drawn(const struct dom_element *element);
static int cascade_img_shown(const struct dom_element *element, const struct css_style *kept, const struct css_style *style, int root, int pseudo_takes);
static int cascade_svg_use(const struct dom_element *element);
static unsigned cascade_change_scope(struct css_engine *engine, struct dom_element *element, int kind, const struct vm_string *attribute, struct dom_node *child, const struct vm_string *old_value);
static unsigned cascade_user_change(struct css_engine *engine, struct dom_element *element, unsigned features);
static unsigned cascade_user_scope(struct css_engine *engine, struct dom_element *element, unsigned features);
static void cascade_user_run(struct css_engine *engine, struct dom_element *element, const struct css_name_positions *positions, size_t start, size_t count, int deep, unsigned *bits, struct cascade_name_subjects *below, struct cascade_name_subjects *after);
static int cascade_counted_mark(struct dom_element *element, unsigned features);
static void cascade_form_mark(struct css_engine *engine, struct dom_element *element, int kind, const struct vm_string *attribute, struct dom_node *child, const struct vm_string *old_value);
static void cascade_form_ids(struct css_engine *engine, struct cascade_validity_pass *validity, struct dom_element *element, int kind, const struct vm_string *attribute, struct dom_node *child, const struct vm_string *old_value);
static int cascade_form_id_below(struct dom_node *root, const struct vm_string *id);
static void cascade_form_peers(struct css_engine *engine, struct dom_node *root, const struct dom_element *changed, const struct dom_element *form, int any_form, const struct vm_string *name);
static void cascade_form_restyle(struct css_engine *engine, struct dom_element *element);
static void cascade_pseudos_restyle(struct css_engine *engine, struct dom_element *element, uint64_t pseudos);
static struct dom_node *cascade_form_next(struct dom_node *node, struct dom_node *root);
static void cascade_validity_mark(struct cascade_validity_pass *pass, struct dom_element *element, int kind, const struct vm_string *attribute, struct dom_node *child, const struct vm_string *old_value);
static void cascade_validity_restyle(struct cascade_validity_pass *pass, struct dom_element *element);
static void cascade_validity_owners(struct cascade_validity_pass *pass, struct dom_element *element);
static void cascade_validity_named(struct cascade_validity_pass *pass, struct dom_element *fieldset);
static void cascade_validity_group(struct cascade_validity_pass *pass, struct dom_node *root, const struct vm_string *name);
static void cascade_validity_forms(struct cascade_validity_pass *pass, struct dom_node *root);
static int cascade_validity_shaped(const struct dom_node *node);
static int cascade_validity_attribute(const struct vm_string *attribute);
static int cascade_validity(struct css_engine *engine, struct dom_element *element);
static struct cascade_validity_memo *cascade_validity_kept(struct css_engine *engine, const struct dom_element *element);
static int cascade_control_validity(struct css_engine *engine, struct dom_element *element);
static int cascade_has_index_build(struct css_engine *engine);
struct cascade_has_word;
static int cascade_name_may_match(struct css_engine *engine, const struct dom_element *element, const struct css_compound *compound, int is_class, const struct cascade_has_word *changed, size_t changed_count);
static int cascade_has_user_may(struct css_engine *engine, const struct dom_element *element, const struct css_selector *selectors, size_t count, const struct css_compound *outer, unsigned states);
static int cascade_has_mark(struct css_engine *engine, const struct css_has_entry *entry, struct dom_element *start, int children, struct dom_node *child, unsigned bits, size_t *budget);
static int cascade_has_invalidate(struct css_engine *engine, struct dom_element *element, int kind, const struct vm_string *attribute, struct dom_node *child, const struct vm_string *old_value);
static int cascade_children_mark(struct dom_element *element, struct dom_node *child, unsigned features);
static void cascade_children_changed(struct dom_node *element, unsigned *marks);
static void cascade_empty_mark(struct dom_element *element, const struct dom_node *except, unsigned siblings);
static int cascade_selector_matches(struct css_engine *engine, struct dom_element *element, const struct css_selector *selector, size_t index, struct dom_element *anchor);
static int cascade_selector_test(struct css_engine *engine, struct dom_element *element, const struct css_selector *selector);
static int cascade_anchored(struct dom_element *element, int combinator, struct dom_element *anchor);
static int cascade_language(struct dom_element *element, const struct vm_string *range);
static struct vm_string *cascade_language_declared(struct dom_element *element);
static int cascade_language_kind(const struct vm_string *language);
static int cascade_language_matches(const struct vm_string *language, const struct vm_string *range);
static int cascade_places_free(const struct css_selector *selectors, size_t count);
static int cascade_pseudo_class(struct css_engine *engine, struct dom_element *element, const struct css_simple *simple);
static int cascade_vt_type_matches(const struct css_engine *engine, const struct vm_string *list);
static int cascade_any_matches(struct css_engine *engine, struct dom_element *element, const struct css_simple *simple);
static int cascade_has(struct css_engine *engine, struct dom_element *element, const struct css_simple *simple);
static int cascade_has_look(struct css_engine *engine, struct dom_element *element, const struct css_simple *simple);
static int cascade_has_levels(const struct css_simple *simple);
static int cascade_has_below(struct css_engine *engine, struct dom_node *node, const struct css_simple *simple, struct dom_element *anchor, int depth, int reach);
static int cascade_any_relative(struct css_engine *engine, struct dom_element *element, const struct css_simple *simple, struct dom_element *anchor);
static int cascade_nth(struct css_engine *engine, struct dom_element *element, const struct css_simple *simple);
static void cascade_children_note(struct css_engine *engine, struct dom_element *element, uint32_t flags);
static void cascade_children_note_parent(struct css_engine *engine, struct dom_node *parent, uint32_t flags);
static void cascade_children_keep(struct css_engine *engine, struct dom_node *node, uint32_t flags);
static uint32_t cascade_adjacent_flags(const struct css_selector *selector, size_t index);
static int cascade_required(const struct dom_element *element, int *required);
static int cascade_disabled(const struct dom_element *element, int *disabled);
static int cascade_compute(struct css_engine *engine, struct dom_element *element, const struct css_style *parent, struct css_style *style, int pseudo);
static void cascade_gauge_size(const struct dom_element *element, struct css_style *style, const struct cascade_match *matches, size_t count);
static int cascade_decorates(int property);
static int cascade_author_decorates(const struct css_style *style, const struct cascade_match *matches, size_t count);
static int cascade_compute_painted(struct css_engine *engine, struct dom_element *element, const struct css_style *parent, struct css_style *style, int pseudo);
static void cascade_inlinify(struct css_style *style);
static int cascade_decoration_stops(const struct dom_element *element, const struct css_style *style, const struct css_style *parent, int pseudo);
static size_t cascade_sheet_trees(struct dom_element *element, const struct dom_node **trees);
static void cascade_sheet_enter(struct css_engine *engine, const struct cascade_sheet *entry);
static void cascade_sheet_leave(struct css_engine *engine);
static int cascade_share_hint_named(const struct dom_element *element, const struct dom_attribute *attribute);
static int cascade_share_inline(struct css_engine *engine, const struct dom_element *element, const struct css_declaration **declarations, size_t *count);
static void cascade_share_begin(struct css_engine *engine, struct dom_element *element, const struct css_style *parent, struct cascade_share *share);
static int cascade_share_find(struct css_engine *engine, struct dom_element *element, const struct css_style *parent, struct cascade_share *share, struct css_style *style, struct css_cascade_record *record);
static void cascade_share_store(struct css_engine *engine, const struct css_style *parent, const struct css_style *style, struct cascade_share *share, unsigned taint, int looked, int contained, int takes);
static void cascade_share_finish(struct css_engine *engine, struct dom_element *element, const struct cascade_share *share);
static int cascade_share_change_reaches(struct css_engine *engine, const struct dom_element *element, int kind, const struct vm_string *attribute);
static void cascade_share_note(struct css_engine *engine, uint32_t sheet, const struct css_selector *selector, int matched, int pseudo);
static int cascade_paint_color(struct css_engine *engine, struct dom_element *element, const struct css_style *parent, struct css_style *style, int pseudo, int looked);
static int cascade_is_link(const struct css_engine *engine, const struct dom_element *element);
static int cascade_compound_matches(struct css_engine *engine, struct dom_element *element, const struct css_compound *compound);
static int cascade_simple_matches(struct css_engine *engine, struct dom_element *element, const struct css_simple *simple);
static int cascade_attribute_matches(const struct vm_string *value, const struct css_simple *simple, int insensitive, int html_type);
static int cascade_has_class(const struct vm_string *classes, const struct vm_string *name);
static int cascade_type_folds(const struct dom_element *element);
static int cascade_names_exact(const struct dom_element *element);
static int cascade_name_folded(const struct vm_string *local_name, const struct vm_string *name);
static int cascade_attribute_folded(const struct dom_element *element, const struct css_simple *simple);
static int cascade_attribute_any(const struct dom_element *element, const struct css_simple *simple);
static int cascade_class_atoms(struct css_engine *engine, struct vm_string *classes, struct vm_string *const **atoms, size_t *count);
static int cascade_class_grow(struct css_engine *engine);
static struct cascade_classes *cascade_class_slot(struct css_engine *engine, struct vm_string *classes);
static size_t cascade_class_home(size_t capacity, uint32_t hash);
static const void *cascade_class_text(const struct vm_string *classes, size_t *bytes);
static uint32_t cascade_class_flags(const struct vm_string *classes);
static struct cascade_cached *cascade_style_slot(struct css_engine *engine, const struct dom_element *element);
static void cascade_style_keep(struct css_engine *engine, struct dom_element *element, const struct css_style *style, int contained, int takes);
static int cascade_style_grow(struct css_engine *engine);
static void cascade_style_forget(struct css_engine *engine);
static void cascade_table_free(struct cascade_cached *table, size_t capacity);
static const struct css_style *cascade_style_before(struct css_engine *engine, const struct dom_element *element);
static void cascade_before_drop(struct css_engine *engine, const struct dom_element *element);
static void cascade_before_drop_all(struct css_engine *engine);
static void cascade_media_env(const struct css_engine *engine, struct css_media_env *env);
static size_t cascade_style_home_in(size_t capacity, const struct dom_element *element);
static size_t cascade_style_home(const struct css_engine *engine, const struct dom_element *element);
static void cascade_style_drop(struct css_engine *engine, const struct dom_element *element);
static int cascade_drop_tree(struct css_engine *engine, struct dom_node *node, unsigned depth, int drop, int mark);
static void cascade_style_retire(struct css_engine *engine, struct dom_element *element, int drop, int ticked);
static void cascade_style_stale(struct css_engine *engine, const struct dom_element *element, int ticked);
static int cascade_name_scope(struct css_engine *engine, struct dom_element *element, const struct vm_string *attribute, const struct vm_string *old_value, unsigned features, unsigned *scope);
static unsigned cascade_name_finish(struct css_engine *engine, struct dom_element *element, unsigned bits, const struct cascade_name_subjects *below, const struct cascade_name_subjects *after, unsigned features);
static int cascade_attribute_scope(struct css_engine *engine, struct dom_element *element, const struct vm_string *attribute, const struct vm_string *old_value, unsigned features, unsigned *scope);
static int cascade_state_scope(struct css_engine *engine, struct dom_element *element, unsigned features, unsigned *scope);
static int cascade_pseudos_scope(struct css_engine *engine, struct dom_element *element, uint64_t pseudos, unsigned features, unsigned *scope);
static int cascade_attribute_value_matches(const struct vm_string *value, const struct css_simple *simple, int insensitive, int html_type);
static int cascade_attribute_reaches(const struct dom_element *element, const struct vm_string *attribute);
static uint64_t cascade_attribute_pseudos(const struct vm_string *attribute);
static int cascade_folded_atom(struct css_engine *engine, const struct vm_string *string, struct vm_string **atom);
static void cascade_children_retire(struct css_engine *engine, struct dom_element *element, int ticked, int takers);
static void cascade_siblings_retire(struct css_engine *engine, struct dom_node *parent, int ticked, int takers);
static int cascade_style_passes_same(const struct css_style *kept, const struct css_style *style);
static int cascade_style_passes_color(const struct css_style *kept, const struct css_style *style);
static void cascade_name_note(unsigned *bits, unsigned position, struct vm_string *subject, int deep, struct cascade_name_subjects *below, struct cascade_name_subjects *after);
static void cascade_name_walks(struct css_engine *engine, struct dom_element *element, unsigned *bits, const struct cascade_name_subjects *below, const struct cascade_name_subjects *after);
static struct cascade_name_walk *cascade_name_walk_find(struct css_engine *engine, const struct dom_element *element, uint32_t shape);
static int cascade_name_walked_above(struct css_engine *engine, const struct dom_element *element, uint32_t shape, const struct cascade_name_subjects *subjects);
static struct cascade_name_walk *cascade_name_walk_make(struct css_engine *engine, const struct dom_element *element, uint32_t shape);
static int cascade_name_known(const struct cascade_name_subjects *subjects, const struct cascade_name_subjects *walked);
static int cascade_drop_slotted(struct css_engine *engine, struct dom_node *node, unsigned scope);
static int cascade_reaches_slot(const struct dom_node *node, unsigned scope);
static int cascade_name_mark_tree(struct css_engine *engine, struct dom_node *node, int shadow, const struct cascade_name_subjects *subjects, unsigned depth, size_t *visits);
static int cascade_name_keyed(struct css_engine *engine, struct dom_element *element, const struct cascade_name_subjects *subjects, int deep_only, int *found);
static int cascade_name_covered(const struct dom_node *node);
static void cascade_retire_others(struct css_engine *engine, const struct dom_element *element, int ticked);
static unsigned cascade_features(struct css_engine *engine);
static struct dom_element *cascade_parent_element(struct dom_element *element);
static struct dom_element *cascade_selector_parent(const struct css_engine *engine, struct dom_element *element);
static struct dom_node *cascade_tree_scope(const struct dom_element *element);
static int cascade_shadow_matches(struct css_engine *engine, struct dom_element *element, const struct css_selector *selector, size_t index, struct dom_element *anchor, size_t part);
static struct dom_element *cascade_part_host(struct css_engine *engine, struct dom_element *element, const struct vm_string *requested);
static int cascade_host_matches(struct css_engine *engine, struct dom_element *element, const struct css_simple *simple);
static struct dom_element *cascade_previous_element(struct dom_element *element);
static struct dom_element *cascade_next_element(struct dom_element *element);
static void cascade_apply(struct css_engine *engine, struct css_style *style, const struct css_style *parent, const struct css_declaration *declaration);
static int cascade_margin_property(int property, int writing_mode, int direction, int sideways);
static void cascade_inherit(struct css_engine *engine, struct css_style *style, const struct css_style *parent, int property);
static void cascade_svg_target_own(const struct css_style *style, struct css_svg_target *target);
static void cascade_svg_target(struct css_style *style, const struct css_style *parent, int property);
static struct css_length cascade_flex_basis(struct css_engine *engine, const struct css_value *value, float font_size);
static struct css_length cascade_length(struct css_engine *engine, const struct css_value *value, float font_size);
static struct css_length cascade_length_on(struct css_engine *engine, const struct css_value *value, float font_size, float basis);
static struct css_length cascade_length_unheld(struct css_engine *engine, const struct css_value *value, float font_size);
static struct css_length cascade_length_resolve(struct css_engine *engine, const struct css_value *value, float font_size, float basis);
static struct css_length cascade_length_limit(struct css_length length);
static struct css_length cascade_nonnegative(struct css_length length);
static struct css_length cascade_zero_length(void);
static void cascade_shape_far(const struct css_length *a, const struct css_length *b, struct css_length *side);
static void cascade_shape_edges(int edges, struct css_length *inset);
static const struct css_shape *cascade_shape(struct css_engine *engine, const struct css_declared_shape *declared, float font_size);
static const struct css_offset_path *cascade_offset_path(struct css_engine *engine, const struct css_declared_offset_path *declared, float font_size);
static void cascade_shadows(struct css_engine *engine, struct css_style *style, const struct css_value *value);
static void cascade_filters(struct css_engine *engine, struct css_style *style, const struct css_value *value, const struct css_filter **filters, int *count);
static void cascade_transforms(struct css_engine *engine, struct css_style *style, const struct css_value *value);
static void cascade_filters_copy(struct css_filter *copy, const struct css_filter *filters, int count);
static void cascade_effects_color(struct css_engine *engine, struct css_style *style);
static const char *cascade_subgrid(struct css_engine *engine, const struct css_value *value);
static const struct css_subgrid_names *cascade_subgrid_names(struct css_engine *engine, const struct css_value *value);
static const char *cascade_declared(struct css_engine *engine, const struct css_style *style, const struct css_value *value);
static void cascade_text_shadow(struct css_engine *engine, struct css_style *style, const struct css_value *value);
static void cascade_align(struct css_style *style, unsigned bit, int *field, int keyword);
static void cascade_tracks_copy(struct css_track *copy, const struct css_track *tracks, int count);
static void cascade_tracks(struct css_engine *engine, struct css_style *style, const struct css_value *value, const struct css_track **tracks, int *count, struct css_track_repeat *repeat);
static const struct css_line_names *cascade_line_names(struct css_engine *engine, const struct css_value *value);
static void *cascade_arena_take(struct css_engine *engine, size_t size);
static void cascade_lock_enter(struct css_engine *engine);
static void cascade_lock_leave(struct css_engine *engine);
static int cascade_intern_tracks(struct css_engine *engine, const struct css_track *tracks, int count, const struct css_track **items);
static int cascade_intern_filters(struct css_engine *engine, const struct css_filter *filters, int count, const struct css_filter **items);
static int cascade_intern_transforms(struct css_engine *engine, const struct css_transform_op *ops, int count, const struct css_transform_op **items);
static int cascade_intern_shadows(struct css_engine *engine, const struct css_shadow *shadows, int count, const struct css_shadow **items);
static int cascade_motion_style_mix(struct css_engine *engine, int channel, const struct css_style *a, const struct css_style *b, float t, struct css_style *out);
static uint32_t cascade_color_mix_current(uint32_t from, uint32_t to, float share, const struct css_style *style);
static int cascade_motion_style_compose(struct css_engine *engine, int channel, int accumulate, const struct css_style *under, struct css_style *value);
static const void *cascade_keep(struct css_engine *engine, const void *data, size_t size);
static const struct css_anchor_expr *cascade_anchor_resolve(struct css_engine *engine, const struct css_style *style, const struct css_anchor_expr *expr);
static const struct css_gradient *cascade_gradient(struct css_engine *engine, const struct css_gradient *gradient, float font_size);
static const struct css_gradient *cascade_gradient_color(struct css_engine *engine, const struct css_gradient *gradient, uint32_t color);
static void cascade_gradients_color(struct css_engine *engine, struct css_style *style);
static void cascade_border_image_initial(struct css_border_image *image);
static void cascade_border_image_store(struct css_engine *engine, struct css_style *style, const struct css_border_image *image);
static void cascade_border_image(struct css_engine *engine, struct css_style *style, int property, const struct css_value *value);
static void cascade_border_image_inherit(struct css_engine *engine, struct css_style *style, const struct css_style *parent, int property);
static void cascade_background_item(struct css_engine *engine, struct css_style *style, int property, const struct css_value *value);
static void cascade_background(struct css_engine *engine, struct css_style *style, int property, const struct css_value *value);
static void cascade_background_inherit(struct css_engine *engine, struct css_style *style, const struct css_style *parent, int property);
static void cascade_background_fields(const struct css_style *style, struct css_background_more *more);
static struct css_background_more *cascade_background_work(struct css_engine *engine, const struct css_style *style);
static void cascade_background_flush(struct css_engine *engine, struct css_style *style);
static void cascade_background_copy(struct css_background_more *to, int to_slot, const struct css_background_more *from, int from_slot, int property);
static int cascade_background_list(int property);
static void cascade_animation_item(struct css_style *style, int property, const struct css_value *value);
static void cascade_animation_list_apply(struct css_engine *engine, struct css_style *style, int property, const struct css_value *value);
static void cascade_animation_inherit(struct css_engine *engine, struct css_style *style, const struct css_style *parent, int property);
static void cascade_animation_flush(struct css_engine *engine, struct css_style *style);
static void cascade_try_styles(struct css_engine *engine, struct css_style *style, const struct css_style *parent);
static void cascade_animation(struct css_engine *engine, struct dom_element *element, struct css_style *style, const struct css_style *parent, int pseudo);
static int cascade_animation_group(int property);
static int cascade_animation_key(int property);
static int cascade_animation_held_key(const struct css_style *style, int property);
static int cascade_animation_held(const struct css_engine *engine, const struct css_style *style, int property);
static void cascade_style_hold(struct css_engine *engine, const struct css_style *style);
static int cascade_length_add(struct css_calc_holder *holder, const struct css_length *below, struct css_length *length);
static const struct css_shape *cascade_animation_shape(struct css_engine *engine, const struct css_shape *a, const struct css_shape *b, float share, int add);
static int cascade_background_places_only(const struct css_background_more *kept, const struct css_background_more *more);
static int cascade_border_image_gradient_only(const struct css_border_image *kept, const struct css_border_image *image);
static int cascade_painted_reads_same(const struct css_style *kept, const struct css_style *style);

/*
 * Whether a script reads a style without the animation filters and tracks
 * (the styles the engine kept are not used or kept then).  Each thread has
 * its own: it belongs to the read the thread makes.
 */
static PORTABLE_THREAD_LOCAL int cascade_animation_suppressed;
/* How many engines were made: each starts its svg_epoch from it. */
static unsigned long long cascade_engine_serial;

/*
 * Whether the calling thread is one the engine's styles must not be computed
 * on (a thread that lays out the subtrees of a tree the style thread built:
 * the engine's tables have no lock).  Each thread has its own.
 */
static PORTABLE_THREAD_LOCAL int cascade_compute_forbidden;
static void cascade_log_word(struct css_engine *engine, uint32_t value);
static void cascade_log_entry(struct css_engine *engine, const struct dom_element *element, int outcome, unsigned calls, uint32_t retired, int contained);
static void cascade_record_start(struct css_cascade_record *record);
static int cascade_run(struct css_engine *engine, struct dom_element *element, const struct css_style *parent, struct css_style *style, struct css_cascade_record *record);
static int cascade_font_shown(struct css_engine *engine, struct dom_element *element, const struct css_style *parent, struct css_style *style, float start);
static uint64_t cascade_clock(const struct css_engine *engine);
static void cascade_stop(struct css_engine *engine, int reason);
static void cascade_node_flags(struct css_engine *engine, struct dom_node *node, uint32_t flags);
static void cascade_work_init(struct cascade_work *work);
static void cascade_work_release(struct cascade_work *work);
static const struct css_try_rule *cascade_try_rule(const struct css_engine *engine, const struct vm_string *name, const void *tree);
static void cascade_anchor(struct css_engine *engine, struct css_style *style, int property, const struct css_anchor_expr *expr);
static const struct css_grid_areas *cascade_keep_areas(struct css_engine *engine, const struct css_grid_areas *areas);
static const struct css_quotes *cascade_keep_quotes(struct css_engine *engine, const struct css_quotes *quotes);
static const struct css_counter_list *cascade_keep_counters(struct css_engine *engine, const struct css_value *value);
static const struct css_content *cascade_keep_content(struct css_engine *engine, const struct css_content *content);
static float cascade_font_size(struct css_engine *engine, const struct css_value *value, float parent_size);
static float cascade_root_font_size(struct css_engine *engine, const struct css_value *value);
static float cascade_font_size_limit(float size, float zoom);
static int cascade_font_size_keyword(const struct css_value *value, int parent_keyword);
static struct css_length *cascade_text_target_length(struct css_style *style, int group);
static float cascade_relative_weight(float parent, int bolder);
static void cascade_font_style(struct css_style *style, const struct css_value *value);
static void cascade_families(struct css_style *style, const struct css_value *value);
static int cascade_monospace_only(const struct css_style *style);
static int cascade_generic_is(const struct vm_string *family, const char *generic);
static void cascade_monospace_size(struct css_style *style, const struct css_style *parent, const struct css_declaration *font_size);
static int cascade_name_same(const struct css_token *token, const struct vm_string *name);

/* Makes the state of a cascade ready for its first one: empty buffers and the units of an element nothing is known of. */
static void
cascade_work_init(
	struct cascade_work *work)
{
	/* Starts with every field zero. */
	memset(work, 0, sizeof(*work));

	/* The unit sizes before any element has set its own. */
	work->zoom_eff = 1.0f;
	work->zoom_rel = 1.0f;
	work->line_px = CASCADE_DEFAULT_FONT_SIZE * 1.2f;

	/* Every tree is matchable until a sheet of a shadow tree says otherwise. */
	work->scope_any = 1;

	/* Makes the buffers and lists ready to grow. */
	wb_vector_init(&work->class_keys, sizeof(struct vm_string *));
	wb_vector_init(&work->candidates, sizeof(struct css_index_entry));
	wb_vector_init(&work->merged, sizeof(struct css_index_entry));
	wb_units_init(&work->word);
	wb_vector_init(&work->filter_stack, sizeof(struct cascade_ancestor));
	wb_vector_init(&work->filter_hashes, sizeof(uint32_t));
	wb_vector_init(&work->filter_chain, sizeof(struct dom_element *));
	cascade_hints_init(&work->hints[CASCADE_HINT_PRESENTATIONAL]);
	cascade_hints_init(&work->hints[CASCADE_HINT_STYLE]);
}

/* Frees what the state of a cascade holds: its buffers, the ancestor filter, the memo of @scope roots and the memo of custom property names. */
static void
cascade_work_release(
	struct cascade_work *work)
{
	/* Frees the buffers and lists. */
	wb_vector_release(&work->class_keys);
	wb_vector_release(&work->candidates);
	wb_vector_release(&work->merged);
	wb_units_release(&work->word);
	wb_vector_release(&work->filter_stack);
	wb_vector_release(&work->filter_hashes);
	wb_vector_release(&work->filter_chain);

	/* Frees what was allocated when first used. */
	free(work->filter);
	free(work->scope_memo);
	free(work->custom_memo);
	free(work->dir_memo);
	free(work->validity_memo);
	work->filter = NULL;
	work->scope_memo = NULL;
	work->dir_memo = NULL;
	work->validity_memo = NULL;
	work->custom_memo = NULL;
	cascade_hints_release(&work->hints[CASCADE_HINT_PRESENTATIONAL]);
	cascade_hints_release(&work->hints[CASCADE_HINT_STYLE]);
}

/* Reads the clock the times of a cascade's parts are taken from; 0 when no times are asked for. */
static uint64_t
cascade_clock(
	const struct css_engine *engine)
{
	/* Nothing is timed unless a place for the times was set. */
	if (engine->work.times == NULL)
		return 0U;

	/* Succeeded: the monotonic time. */
	return wb_os_monotonic_ns();
}

/* Gives up the style a lane is computing (the first reason is kept): the cascade went where only the walk that keeps the styles may. */
static void
cascade_stop(
	struct css_engine *engine,
	int reason)
{
	struct css_cascade_record *record;

	/* Only a lane's cascade with a record gives up; the first reason stays. */
	record = engine->work.record;
	if (!engine->work.ahead || record == NULL)
		return;
	if (record->stop != CSS_STOP_NONE)
		return;

	/* Why the style is not to be used. */
	record->stop = reason;
}

/*
 * Sets flags on a node's marks.  A lane does not write the document: it keeps them in its record for the commit
 * (one entry for a node, a full record gives the style up).
 */
static void
cascade_node_flags(
	struct css_engine *engine,
	struct dom_node *node,
	uint32_t flags)
{
	struct css_cascade_record *record;
	unsigned at;

	/* The engine's own cascade marks the node at once. */
	if (!engine->work.ahead) {
		node->flags |= flags;
		return;
	}

	/* A lane without a record has nowhere to leave them. */
	record = engine->work.record;
	if (record == NULL)
		return;

	/* A node the record already holds takes the flags in the same entry. */
	for (at = 0; at < record->flag_count; at++) {
		if (record->flags[at].node == node) {
			record->flags[at].flags |= flags;
			return;
		}
	}

	/* A record that is full cannot hold another node: the style is given up. */
	if (record->flag_count >= CSS_RECORD_FLAGS) {
		cascade_stop(engine, CSS_STOP_RECORD);
		return;
	}

	/* Another node. */
	record->flags[record->flag_count].node = node;
	record->flags[record->flag_count].flags = flags;
	record->flag_count++;
}

/*
 * Makes an engine with the user agent's style sheet.
 */
int
css_engine_create(
	struct css_engine **engine,
	struct vm_heap *heap)
{
	struct css_engine *created;
	struct wb_units units;
	int error;

	/* Allocates the engine and interns the attribute names it looks up. */
	created = calloc(1, sizeof(*created));
	if (created == NULL)
		return ENOMEM;
	created->home = created;
	created->heap = heap;
	created->restyle_whole = 1;
	created->root_font_size = CASCADE_DEFAULT_FONT_SIZE;
	created->base_zoom = 1.0f;
	created->root_zoom = 1.0f;
	created->scripting = 1;
	created->share_epoch = 1;
	created->svg_epoch = (uint64_t)portable_atomic_fetch_add(&cascade_engine_serial, 1ULL, PORTABLE_RELAXED) << 32;
	created->root_line_px = CASCADE_DEFAULT_FONT_SIZE * 1.2f;
	created->viewport_width = CASCADE_DEFAULT_VIEWPORT_WIDTH;
	created->viewport_height = CASCADE_DEFAULT_VIEWPORT_HEIGHT;
	wb_vector_init(&created->sheets, sizeof(struct cascade_sheet));
	wb_vector_init(&created->registry, sizeof(struct cascade_registration));
	cascade_work_init(&created->work);
	wb_vector_init(&created->class_atoms, sizeof(struct vm_string *));
	wb_buffer_init(&created->class_text);
	wb_vector_init(&created->container_uses, sizeof(struct cascade_container_use));
	wb_vector_init(&created->kept_areas, sizeof(const struct css_grid_areas *));
	wb_vector_init(&created->kept_names, sizeof(const struct css_line_names *));
	wb_arena_init(&created->arena, 0);
	cascade_hints_init(&created->hints[CASCADE_HINT_PRESENTATIONAL]);
	cascade_hints_init(&created->hints[CASCADE_HINT_STYLE]);
	wb_units_init(&created->hint_pending);
	wb_vector_init(&created->hint_pending_texts, sizeof(struct cascade_hint_pending));
	created->atom_id = css_atom_from_ascii(heap, "id");
	created->atom_class = css_atom_from_ascii(heap, "class");
	created->atom_style = css_atom_from_ascii(heap, "style");
	created->atom_href = css_atom_from_ascii(heap, "href");
	created->atom_part = css_atom_from_ascii(heap, "part");
	created->atom_exportparts = css_atom_from_ascii(heap, "exportparts");
	created->atom_serif = css_atom_from_ascii(heap, "serif");
	if (created->atom_id == NULL || created->atom_class == NULL || created->atom_style == NULL || created->atom_href == NULL ||
	    created->atom_serif == NULL) {
		free(created);
		return ENOMEM;
	}

	/* Makes the table of the shared values the computed styles point at. */
	error = css_intern_create(&created->intern);
	if (error != 0) {
		free(created);
		return error;
	}

	/* Parses the user agent's sheet as the first sheet. */
	wb_units_init(&units);
	error = wb_utf8_to_units((const unsigned char *)css_user_agent_sheet, strlen(css_user_agent_sheet), &units);
	if (error == 0)
		error = css_engine_add_sheet_origin(created, units.data, units.length, CSS_ORIGIN_USER_AGENT);
	wb_units_release(&units);
	if (error != 0) {
		css_engine_destroy(created);
		return error;
	}

	/* Succeeded: the engine is ready for the author's sheets. */
	*engine = created;
	return 0;
}

/*
 * Destroys an engine and its style sheets.
 */
void
css_engine_destroy(
	struct css_engine *engine)
{
	struct cascade_sheet *sheets;
	size_t index;

	/* A NULL engine is nothing to destroy. */
	if (engine == NULL)
		return;

	/* Frees every sheet the engine parsed itself (the lent ones are their lender's). */
	sheets = engine->sheets.items;
	for (index = 0; index < engine->sheets.count; index++)
		css_sheet_destroy(sheets[index].owned);

	/* Frees the lists, the buffers and the engine. */
	wb_vector_release(&engine->sheets);
	wb_vector_release(&engine->registry);
	cascade_work_release(&engine->work);
	wb_vector_release(&engine->home->class_atoms);
	wb_buffer_release(&engine->home->class_text);
	free(engine->home->class_table);
	cascade_hints_release(&engine->home->hints[CASCADE_HINT_PRESENTATIONAL]);
	cascade_hints_release(&engine->home->hints[CASCADE_HINT_STYLE]);
	wb_units_release(&engine->home->hint_pending);
	wb_vector_release(&engine->home->hint_pending_texts);
	free(engine->has_entries);
	free(engine->has_slots);
	free(engine->has_refs);
	free(engine->share_table);
	free(engine->share_token_table);
	free(engine->share_names);
	free(engine->share_memo);
	engine->restyling = NULL;
	cascade_style_forget(engine);
	free(engine->style_table);
	cascade_table_free(engine->before_table, engine->before_capacity);

	/* Frees the shared values after the styles that pointed at them. */
	css_intern_destroy(engine->intern);
	wb_vector_release(&engine->container_uses);
	wb_vector_release(&engine->home->kept_areas);
	free(engine->home->kept_table);
	wb_vector_release(&engine->home->kept_names);
	free(engine->home->custom_slots);
	free(engine->home->custom_memo);
	if (engine->lanes_mutex != NULL) {
		wb_mutex_destroy(engine->lanes_mutex);
		free(engine->lanes_mutex);
	}
	wb_arena_release(&engine->home->arena);
	css_calc_kept_release(&engine->home->calc_holder);
	free(engine);
}

/* Notes the @property rules of the sheet the engine added last; on an error none of them is noted. */
static int
cascade_registry_add(
	struct css_engine *engine)
{
	const struct cascade_sheet *entry;
	struct cascade_registration registration;
	size_t count;
	size_t index;
	int error;

	count = engine->registry.count;
	entry = wb_vector_at(&engine->sheets, engine->sheets.count - 1U);
	for (index = 0; entry->sheet != NULL && index < entry->sheet->property_count; index++) {
		registration.rule = &entry->sheet->properties[index];
		registration.sheet = engine->sheets.count - 1U;
		error = wb_vector_push(&engine->registry, &registration);
		if (error != 0) {
			engine->registry.count = count;
			return ENOMEM;
		}
	}
	return 0;
}

/* Tells whether a registration holds now: the media lists of its sheet and the @media it is nested in. */
static int
cascade_registration_holds(
	const struct css_engine *engine,
	const struct cascade_registration *registration)
{
	const struct cascade_sheet *entry;
	struct css_media_env env;
	size_t index;

	entry = wb_vector_at(&engine->sheets, registration->sheet);
	if (entry->media_count == 0 && registration->rule->media == NULL)
		return 1;
	cascade_media_env(engine, &env);
	for (index = 0; index < entry->media_count; index++) {
		if (!css_media_matches(entry->media[index], &env))
			return 0;
	}
	return css_media_matches(registration->rule->media, &env);
}

/* The registration of a custom property that holds now (the last of its name), NULL when it is not registered. */
static const struct css_property_rule *
cascade_registration_find(
	const struct css_engine *engine,
	const struct vm_string *name)
{
	const struct cascade_registration *registrations;
	size_t index;

	registrations = engine->registry.items;
	for (index = engine->registry.count; index > 0; index--) {
		if (registrations[index - 1U].rule->name != name && !vm_string_equal(registrations[index - 1U].rule->name, name))
			continue;
		if (cascade_registration_holds(engine, &registrations[index - 1U]))
			return registrations[index - 1U].rule;
	}
	return NULL;
}

/*
 * Adds an author style sheet (a <style> element's text), after the ones
 * added before it.
 */
int
css_engine_add_sheet(
	struct css_engine *engine,
	const uint16_t *units,
	size_t length)
{
	int error;

	/* An author sheet. */
	error = css_engine_add_sheet_origin(engine, units, length, CSS_ORIGIN_AUTHOR);
	if (error != 0)
		return error;

	/* Succeeded: the sheet takes part in the cascade. */
	return 0;
}

/*
 * Adds a style sheet of an origin.
 */
int
css_engine_add_sheet_origin(
	struct css_engine *engine,
	const uint16_t *units,
	size_t length,
	int origin)
{
	struct cascade_sheet entry;
	struct css_sheet *sheet;
	int error;

	/* Parses the sheet. */
	sheet = calloc(1, sizeof(*sheet));
	if (sheet == NULL)
		return ENOMEM;
	error = css_parse_sheet(engine->heap, units, length, origin, sheet);
	if (error != 0) {
		css_sheet_destroy(sheet);
		return error;
	}

	/* Appends it, owned by the engine, under no media list. */
	memset(&entry, 0, sizeof(entry));
	entry.sheet = sheet;
	entry.owned = sheet;
	engine->features_valid = 0;
	engine->share_names_valid = 0;
	engine->share_epoch++;
	error = wb_vector_push(&engine->sheets, &entry);
	if (error != 0) {
		css_sheet_destroy(sheet);
		return error;
	}
	error = cascade_registry_add(engine);
	if (error != 0) {
		wb_vector_pop(&engine->sheets);
		css_sheet_destroy(sheet);
		return error;
	}

	/* Succeeded: the sheet is the engine's last. */
	return 0;
}

/*
 * Adds an author sheet the caller parsed (and keeps) after the ones added
 * before it, applying under every one of media_count media lists (NULL
 * ones hold); the engine only borrows the sheet and the lists.
 */
int
css_engine_add_parsed(
	struct css_engine *engine,
	const struct css_sheet *sheet,
	const struct css_media *const *media,
	size_t media_count)
{
	struct cascade_sheet entry;
	size_t index;
	int error;

	/* The lent sheet and every applicable media list. */
	memset(&entry, 0, sizeof(entry));
	entry.sheet = sheet;
	entry.owned = NULL;
	for (index = 0; index < media_count; index++) {
		if (media[index] == NULL)
			continue;
		if (entry.media_count == CSS_MEDIA_CHAIN_MAX)
			return E2BIG;
		entry.media[entry.media_count] = media[index];
		entry.media_count++;
	}

	/* Appends it. */
	engine->features_valid = 0;
	engine->share_names_valid = 0;
	engine->share_epoch++;
	error = wb_vector_push(&engine->sheets, &entry);
	if (error != 0)
		return error;
	error = cascade_registry_add(engine);
	if (error != 0) {
		wb_vector_pop(&engine->sheets);
		return error;
	}

	/* Succeeded: the sheet takes part in the cascade. */
	return 0;
}

/*
 * Adds an author sheet the caller parsed after the ones added before it,
 * applying under every one of media_count media lists (NULL ones hold);
 * the engine takes the sheet and frees it with itself, and only borrows
 * the lists.  A sheet it did not take (an error) stays the caller's.
 */
int
css_engine_add_owned(
	struct css_engine *engine,
	struct css_sheet *sheet,
	const struct css_media *const *media,
	size_t media_count)
{
	struct cascade_sheet *sheets;
	int error;

	/* Appends it as a lent sheet. */
	error = css_engine_add_parsed(engine, sheet, media, media_count);
	if (error != 0)
		return error;

	/* The engine frees it from here. */
	sheets = engine->sheets.items;
	sheets[engine->sheets.count - 1U].owned = sheet;

	/* Succeeded: the sheet is the engine's. */
	return 0;
}

/*
 * Records the element whose sheet the engine's most recently added sheet
 * is (a <style>), whose parent is the root of the sheet's implicit @scope.
 */
void
css_engine_set_owner(
	struct css_engine *engine,
	struct dom_element *owner)
{
	struct cascade_sheet *sheets;

	/* The last sheet, if there is one. */
	if (engine->sheets.count == 0)
		return;
	sheets = engine->sheets.items;
	sheets[engine->sheets.count - 1U].owner = owner;
	sheets[engine->sheets.count - 1U].scope = owner != NULL ? cascade_tree_scope(owner) : NULL;
	engine->share_epoch++;
}

/* Reports how many sheets the engine has (the next one added has this index). */
size_t
css_engine_sheet_count(
	const struct css_engine *engine)
{
	return engine->sheets.count;
}

/* Gives one of the engine's sheets, in the order they were added. */
const struct css_sheet *
css_engine_sheet(
	const struct css_engine *engine,
	size_t index)
{
	const struct cascade_sheet *entry;

	entry = wb_vector_at(&engine->sheets, index);
	return entry->sheet;
}

/*
 * Tells whether a sheet of the engine may name an attribute: one of its
 * identifiers that may name a data-*, aria-*, role or tabindex attribute
 * has the name's text (ASCII letters in any case).  Only such names are
 * kept, so it answers 0 for another name; the caller asks only about them.
 */
int
css_engine_names_attribute(
	const struct css_engine *engine,
	const struct vm_string *name)
{
	const struct cascade_sheet *entry;
	const struct css_token *token;
	size_t sheet;
	size_t index;
	int same;

	/* Each identifier of each sheet. */
	for (sheet = 0; sheet < engine->sheets.count; sheet++) {
		entry = wb_vector_at(&engine->sheets, sheet);
		for (index = 0; index < entry->sheet->data_name_count; index++) {
			token = &entry->sheet->data_names[index];
			same = cascade_name_same(token, name);
			if (same)
				return 1;
		}
	}

	/* No sheet names it. */
	return 0;
}

/* Tells whether the style attribute of an element (or the text its inline declarations came from) has an attr(), ASCII letters in any case. */
int
css_engine_inline_reads_attributes(
	const struct css_engine *engine,
	const struct dom_element *element)
{
	const struct dom_attribute *attribute;
	const struct vm_string *source;
	size_t at;

	source = element->inline_style_source;
	if (source == NULL) {
		attribute = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_style);
		if (attribute == NULL)
			return 0;
		source = attribute->value;
	}
	for (at = 0; at + 5U <= source->length; at++) {
		if ((vm_string_at(source, at) | 0x20U) == 'a' && (vm_string_at(source, at + 1U) | 0x20U) == 't' &&
		    (vm_string_at(source, at + 2U) | 0x20U) == 't' && (vm_string_at(source, at + 3U) | 0x20U) == 'r' &&
		    vm_string_at(source, at + 4U) == '(')
			return 1;
	}
	return 0;
}

/*
 * Tells whether an attr() of one of the engine's sheets may read an
 * attribute (an identifier of attr() has the name's text, ASCII letters in
 * any case).  A NULL name is any attribute: it answers whether any sheet
 * has an attr().
 */
int
css_engine_names_generated_attribute(
	const struct css_engine *engine,
	const struct vm_string *name)
{
	const struct cascade_sheet *entry;
	const struct css_token *token;
	size_t sheet;
	size_t index;
	int same;

	/* Each identifier of each sheet. */
	for (sheet = 0; sheet < engine->sheets.count; sheet++) {
		entry = wb_vector_at(&engine->sheets, sheet);
		if (name == NULL && entry->sheet->attr_name_count != 0)
			return 1;
		for (index = 0; name != NULL && index < entry->sheet->attr_name_count; index++) {
			token = &entry->sheet->attr_names[index];
			same = cascade_name_same(token, name);
			if (same)
				return 1;
		}
	}

	/* No sheet's attr() names it. */
	return 0;
}

/* Tells whether a sheet of the author's writes a counter or a quote (the user agent's own do not count). */
int
css_engine_orders_content(
	const struct css_engine *engine)
{
	const struct cascade_sheet *entry;
	size_t sheet;

	for (sheet = 0; sheet < engine->sheets.count; sheet++) {
		entry = wb_vector_at(&engine->sheets, sheet);
		if (entry->sheet->origin != CSS_ORIGIN_USER_AGENT && entry->sheet->orders_content)
			return 1;
	}
	return 0;
}

/*
 * Records the element whose sheet the engine's sheets from an index on are (a <style> with its @imports, or
 * a <link>): the parent of the element is the root of their implicit @scope.
 */
void
css_engine_set_owner_from(
	struct css_engine *engine,
	size_t first,
	struct dom_element *owner)
{
	struct cascade_sheet *sheets;
	size_t index;

	sheets = engine->sheets.items;
	for (index = first; index < engine->sheets.count; index++) {
		sheets[index].owner = owner;
		sheets[index].scope = owner != NULL ? cascade_tree_scope(owner) : NULL;
	}
	engine->share_epoch++;
}

/* Records the shadow root whose tree the most recently added sheet belongs to (a constructed sheet a root adopted). */
void
css_engine_set_scope(
	struct css_engine *engine,
	struct dom_node *scope)
{
	struct cascade_sheet *sheets;

	if (engine->sheets.count == 0)
		return;
	sheets = engine->sheets.items;
	sheets[engine->sheets.count - 1U].scope = scope;
	engine->share_epoch++;
}

/* Records that the page has shadow trees. */
void
css_engine_set_shadow_scopes(
	struct css_engine *engine)
{
	engine->shadow_scopes = 1;
	engine->share_epoch++;
}

/*
 * Reads a media query list (a <link>'s media attribute) into the engine's
 * arena, for css_engine_add_parsed.
 */
int
css_engine_parse_media(
	struct css_engine *engine,
	const uint16_t *units,
	size_t length,
	const struct css_media **media)
{
	struct css_token *tokens;
	struct css_media *parsed;
	size_t count;
	int error;

	/* The attribute's tokens (without the end-of-file token). */
	error = css_tokenize(&engine->home->arena, units, length, &tokens, &count);
	if (error != 0)
		return error;
	if (count > 0)
		count--;

	/* The list. */
	error = css_media_parse(&engine->home->arena, tokens, count, NULL, &parsed);
	if (error != 0)
		return error;

	/* Succeeded: the list lives as long as the engine. */
	*media = parsed;
	return 0;
}

/* Tells whether any sheet has an @keyframes rule of a name (an animation of that name runs), or of any name when name is NULL. */
int
css_engine_has_keyframes(
	const struct css_engine *engine,
	const struct vm_string *name)
{
	const struct cascade_sheet *sheets;
	size_t index;
	size_t at;

	sheets = engine->sheets.items;
	for (index = 0; index < engine->sheets.count; index++) {
		if (sheets[index].sheet == NULL)
			continue;
		if (name == NULL && sheets[index].sheet->keyframe_count != 0)
			return 1;
		for (at = 0; name != NULL && at < sheets[index].sheet->keyframe_count; at++) {
			if (vm_string_equal(sheets[index].sheet->keyframes[at].name, name))
				return 1;
		}
	}
	return 0;
}

/* Tells whether any sheet has a rule inside @starting-style (a style change may start a transition of an element that had no style). */
int
css_engine_has_starting(
	const struct css_engine *engine)
{
	const struct cascade_sheet *sheets;
	size_t index;

	sheets = engine->sheets.items;
	for (index = 0; index < engine->sheets.count; index++) {
		if (sheets[index].sheet != NULL && (sheets[index].sheet->features & CASCADE_FEATURE_STARTING) != 0U)
			return 1;
	}
	return 0;
}

/*
 * Sets the zoom a whole document is under (a frame whose element is zoomed: the lengths of the document are scaled by it, and its
 * viewport in CSS pixels is the frame's size divided by it).
 */
void
css_engine_set_base_zoom(
	struct css_engine *engine,
	float zoom)
{
	if (zoom <= 0.0f)
		zoom = 1.0f;
	if (engine->base_zoom != zoom)
		cascade_style_forget(engine);
	engine->base_zoom = zoom;
}

/* Tells the zoom a document is under (see css_engine_set_base_zoom). */
float
css_engine_base_zoom(
	const struct css_engine *engine)
{
	return engine->base_zoom;
}

/*
 * Sets the viewport the vw and vh units measure.
 */
void
css_engine_set_viewport(
	struct css_engine *engine,
	float width,
	float height)
{
	/* The styles computed at another size may differ (vw, vh and the media queries). */
	if (engine->viewport_width != width || engine->viewport_height != height)
		cascade_style_forget(engine);

	/* Remembers the size. */
	engine->viewport_width = width;
	engine->viewport_height = height;
}

/*
 * Sets the screen's size in CSS pixels, which device-width and
 * device-height test (0 and 0 while it is not known: the viewport
 * stands for it).
 */
void
css_engine_set_screen(
	struct css_engine *engine,
	float width,
	float height)
{
	/* The styles computed against another screen may differ (the media queries). */
	if (engine->screen_width != width || engine->screen_height != height)
		cascade_style_forget(engine);

	/* Remembers the size. */
	engine->screen_width = width;
	engine->screen_height = height;
}

/*
 * Sets how the URLs of the style attributes the engine reads are made absolute (a document that is not the
 * page's own has its base URL).
 */
void
css_engine_set_url_resolver(
	struct css_engine *engine,
	css_url_resolver resolve,
	void *context)
{
	/* Remembers the resolver. */
	engine->url_resolve = resolve;
	engine->url_context = context;
	engine->share_epoch++;
}

/*
 * Sets how the URLs of an element's style attribute are made absolute, by the element: the base URL they belong to is the one
 * of the epoch the attribute was set in.
 */
void
css_engine_set_element_url_resolver(
	struct css_engine *engine,
	css_element_url_resolver resolve,
	void *context)
{
	/* Remembers the resolver. */
	engine->element_url_resolve = resolve;
	engine->element_url_context = context;
	engine->share_epoch++;
}

/*
 * Gives the environment the engine's media queries are tested in: the
 * viewport, the color scheme, the zoom the document is under as its
 * resolution, and the screen.
 */
static void
cascade_media_env(
	const struct css_engine *engine,
	struct css_media_env *env)
{
	env->width = engine->viewport_width;
	env->height = engine->viewport_height;
	env->dark = engine->dark;
	env->resolution = engine->base_zoom;
	env->device_width = engine->screen_width;
	env->device_height = engine->screen_height;
	env->scripting = engine->scripting;
}

/*
 * Tells whether a media list (with its parents) holds in the engine's
 * environment now; a NULL list holds everywhere.
 */
int
css_engine_media_holds(
	const struct css_engine *engine,
	const struct css_media *media)
{
	struct css_media_env env;

	/* The list against what the engine's queries are tested against. */
	cascade_media_env(engine, &env);
	return css_media_matches(media, &env);
}

/*
 * Sets the color scheme prefers-color-scheme tests (dark nonzero for the
 * dark one; an engine starts light).
 */
void
css_engine_set_color_scheme(
	struct css_engine *engine,
	int dark)
{
	int scheme;

	/* The scheme as 0 or 1. */
	scheme = 0;
	if (dark)
		scheme = 1;

	/* The styles computed in the other scheme may differ (its media queries). */
	if (engine->dark != scheme)
		cascade_style_forget(engine);

	/* Remembers the scheme. */
	engine->dark = scheme;
}

/*
 * Sets the color scheme the document asks for (the CSS_COLOR_SCHEME_ bits its
 * color-scheme meta gives, 0 for none): the styles computed under another may
 * differ.
 */
void
css_engine_set_page_color_scheme(
	struct css_engine *engine,
	unsigned bits)
{
	if (engine->page_scheme != bits)
		cascade_style_forget(engine);
	engine->page_scheme = bits;
}

/*
 * Sets whether scripting is enabled for the engine's document, which the
 * scripting media feature tests (an engine starts with it enabled).
 */
void
css_engine_set_scripting(
	struct css_engine *engine,
	int scripting)
{
	int enabled;

	/* Enabled as 0 or 1. */
	enabled = 0;
	if (scripting)
		enabled = 1;

	/* The styles computed in the other state may differ (its media queries). */
	if (engine->scripting != enabled)
		cascade_style_forget(engine);

	/* Remembers the state. */
	engine->scripting = enabled;
}

/*
 * Sets how the engine finds a query container's size for the
 * container-relative units; without one they are the
 * viewport's.
 */
void
css_engine_set_container_lookup(
	struct css_engine *engine,
	css_container_lookup lookup,
	void *context)
{
	/* The page's lookup. */
	engine->container_lookup = lookup;
	engine->container_context = context;
	engine->share_epoch++;
}

/*
 * Tells whether a container-relative unit had a query container whose size
 * the lookup did not know since the styles were last forgotten: the page
 * lays out again with the sizes it has now.
 */
int
css_engine_container_missed(
	const struct css_engine *engine)
{
	/* The count of misses, as a truth. */
	if (engine->container_missed != 0)
		return 1;

	/* Every container was known. */
	return 0;
}

/*
 * Forgets the computed styles the engine kept (they are
 * computed again with the query containers' sizes the page knows now).
 */
void
css_engine_forget_styles(
	struct css_engine *engine)
{
	/* The kept styles, the misses and the sizes used. */
	cascade_style_forget(engine);
	engine->container_missed = 0;
	wb_vector_clear(&engine->container_uses);
}

/*
 * Frees the shared values no kept style holds any more.
 *
 * It does nothing until enough values were added since the last time.  The
 * kept styles, the stale ones too (their values are what a recomputed style
 * is compared with), and the styles moved aside for what a change starts
 * from, are the only owners it marks; the layout trees keep copies of their
 * own.
 */
size_t
css_engine_sweep_values(
	struct css_engine *engine)
{
	size_t index;
	size_t freed;

	/* A missing engine, or a table that has not grown enough, is left as it is. */
	if (engine == NULL)
		return 0;
	if (!css_intern_sweep_due(engine->intern))
		return 0;

	/* Marks the values every kept style points at. */
	css_intern_mark_begin(engine->intern);
	for (index = 0; index < engine->style_capacity; index++) {
		if (engine->style_table[index].style != NULL)
			css_intern_mark_style(engine->intern, engine->style_table[index].style);
	}
	for (index = 0; engine->before_table != NULL && index < engine->before_capacity; index++) {
		if (engine->before_table[index].style != NULL)
			css_intern_mark_style(engine->intern, engine->before_table[index].style);
	}

	/* Frees the values nothing marked (a style an entry of the shared styles holds may point at one). */
	freed = css_intern_sweep(engine->intern);
	if (freed != 0)
		engine->share_epoch++;

	/* Succeeded: reports how many values were freed. */
	return freed;
}

/*
 * Sets the function the engine tells, in place of the changed one, of an
 * element whose style came out different only in what is painted of its box
 * (css_style_paint_only), or of one drawn in an inline svg's picture; with
 * none, the changed one is told.
 */
void
css_engine_set_painted(
	struct css_engine *engine,
	void (*painted)(void *context, struct dom_element *element),
	void *context)
{
	engine->painted = painted;
	engine->painted_context = context;
}

/*
 * Sets the function the engine tells of an element whose style came out
 * different from the one it kept before, or that had none kept (the page
 * lays that element's box out again).
 */
void
css_engine_set_changed(
	struct css_engine *engine,
	void (*changed)(void *context, struct dom_element *element),
	void *context)
{
	engine->changed = changed;
	engine->changed_context = context;
}

/*
 * Sets the function the engine tells of an element's kept style and the different one that takes its place, before it does (a
 * transition starts from the first, which is gone afterwards).
 */
void
css_engine_set_restyling(
	struct css_engine *engine,
	void (*restyling)(void *context, struct dom_element *element, const struct css_style *before, const struct css_style *after, int ticked),
	void *context)
{
	engine->restyling = restyling;
	engine->restyling_context = context;
}

/* Sets the page's transitions that change the computed styles of the elements (they outlive the engine). */
void
css_engine_set_motions(
	struct css_engine *engine,
	struct css_motions *motions)
{
	engine->motions = motions;
}

/* Sets the engine this one takes the place of (it outlives the setting until css_engine_settle), or none. */
void
css_engine_set_previous(
	struct css_engine *engine,
	struct css_engine *previous)
{
	engine->previous = previous;
}

/* Lets go of what the styles changed from: the layout made of the styles is done (the engine set previous may go now). */
void
css_engine_settle(
	struct css_engine *engine)
{
	engine->previous = NULL;
	cascade_table_free(engine->before_table, engine->before_capacity);
	engine->before_table = NULL;
	engine->before_capacity = 0;
}

/* Tells whether the engine is to be made again: it made many entries of the table of kept calculations while the table has few free chunks. */
int
css_engine_calc_crowded(
	const struct css_engine *engine)
{
	return css_calc_kept_crowded(&engine->home->calc_holder);
}

/* Tells how many styles the engine keeps now. */
uint64_t
css_engine_kept_styles(
	const struct css_engine *engine)
{
	return engine->style_count;
}

/* Tells how many of the styles the engine keeps are of elements that are not connected to a document (removed, and not yet dropped). */
uint64_t
css_engine_detached_styles(
	const struct css_engine *engine)
{
	uint64_t detached;
	size_t index;

	/* Looks at each kept style's element. */
	detached = 0;
	for (index = 0; index < engine->style_capacity; index++) {
		if (engine->style_table[index].element == NULL)
			continue;
		if (!dom_is_connected(&engine->style_table[index].element->node))
			detached++;
	}

	/* Succeeded: the count. */
	return detached;
}

/* Tells how many bytes the engine keeps until it goes: what it took of its arenas for computed values and parsed hints, and the tables that find them. */
uint64_t
css_engine_arena_bytes(
	const struct css_engine *engine)
{
	return engine->home->stat_arena + engine->home->kept_capacity * sizeof(*engine->home->kept_table) + engine->home->custom_capacity * sizeof(*engine->home->custom_slots) +
	    wb_arena_bytes(&engine->home->hints[CASCADE_HINT_PRESENTATIONAL].arena) + wb_arena_bytes(&engine->home->hints[CASCADE_HINT_STYLE].arena) +
	    (engine->home->hints[CASCADE_HINT_PRESENTATIONAL].capacity + engine->home->hints[CASCADE_HINT_STYLE].capacity) * sizeof(struct cascade_hint);
}

/*
 * Tells how many styles the engine computed, how many it gave from the
 * ones it kept and how many it dropped (css_engine_invalidate), since it was made.
 */
void
css_engine_counts(
	const struct css_engine *engine,
	uint64_t *computed,
	uint64_t *hits,
	uint64_t *dropped)
{
	/* The three counts. */
	*computed = engine->stat_computed;
	*hits = engine->stat_hits;
	*dropped = engine->stat_dropped;
}

/* Tells the engine's svg_epoch: while it stays, every style the engine keeps for an SVG element is the same, current one. */
uint64_t
css_engine_svg_epoch(
	const struct css_engine *engine)
{
	return engine->svg_epoch;
}

/*
 * Tells how many query containers' sizes the engine's styles were
 * computed with since the styles were last forgotten.
 */
size_t
css_engine_container_uses(
	const struct css_engine *engine)
{
	/* The number of containers used. */
	return engine->container_uses.count;
}

/*
 * Reports one query container and the size the engine's styles were
 * computed with.
 */
void
css_engine_container_use(
	const struct css_engine *engine,
	size_t index,
	const struct dom_element **container,
	float *width,
	float *height)
{
	const struct cascade_container_use *use;

	/* The recorded use. */
	use = wb_vector_at((struct wb_vector *)&engine->container_uses, index);
	*container = use->element;
	*width = use->width;
	*height = use->height;
}

/*
 * Tells how many times a style the engine computed met a query container,
 * whose size it then depends on, since the count was last cleared.
 */
uint32_t
css_engine_container_lookups(
	const struct css_engine *engine)
{
	/* The count. */
	return engine->container_lookups;
}

/* Starts the count of the times a computed style met a query container over (the page does so as a layout starts, so that it tells what the layout before it met). */
void
css_engine_container_lookups_clear(
	struct css_engine *engine)
{
	engine->container_lookups = 0U;
}

/*
 * Tells whether the style css_engine_compute gave last met a query
 * container when it was computed (a kept style tells what it met then).
 */
int
css_engine_computed_contained(
	const struct css_engine *engine)
{
	/* What the last computation recorded. */
	return engine->compute_contained;
}

/*
 * Gives an element the style the engine keeps for it when that one is
 * current (nothing was computed and no one is told).  Returns 1 with the style
 * copied, or 0 when the engine keeps none that is current.
 */
int
css_engine_kept(
	struct css_engine *engine,
	struct dom_element *element,
	struct css_style *style)
{
	struct cascade_cached *cached;

	/* Only the thread that holds the lend computes styles. */
	assert(!cascade_compute_forbidden);

	/* Nothing is kept without a table, or while the animations' values are left out. */
	if (engine->style_capacity == 0 || cascade_animation_suppressed)
		return 0;

	/* An entry that is missing or that was invalidated is not a style to give. */
	cached = cascade_style_slot(engine, element);
	if (cached->element == NULL || cached->stale)
		return 0;

	/* Gives the kept style, and counts and logs it as given. */
	*style = *cached->style;
	wb_stats_add(WB_STAT_COPY_STYLE_BYTES, (int64_t)sizeof(*style));
	engine->compute_contained = cached->contained;
	engine->stat_hits++;
	cascade_log_entry(engine, element, CASCADE_LOG_HIT, 0U, 0U, cached->contained);

	/* Succeeded: the kept style was given. */
	return 1;
}

/* Sets what a record holds at the start of a cascade: nothing noted, no reason to give up. */
static void
cascade_record_start(
	struct css_cascade_record *record)
{
	/* The marks themselves are not cleared: only flag_count of them are read. */
	record->flag_count = 0U;
	record->anchor_clear = 0;
	record->takes = 0;
	record->contained = 0;
	record->container_missed = 0;
	record->stop = CSS_STOP_NONE;
	record->em_size = 0.0f;
	record->font_inherited = 0.0f;
	record->font_animated = 0.0f;
}

/*
 * Runs the cascade for an element into style, leaving in record what it did outside the style (the marks
 * it would set on nodes, whether a query container's size went into it).  The engine is the one the cascade runs
 * on: the engine itself, or a lane's view of it.
 */
static int
cascade_run(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *style,
	struct css_cascade_record *record)
{
	uint32_t lookups;
	int missed;
	int error;

	/* What the cascade is to tell of the query containers is what changes while it runs. */
	lookups = engine->container_lookups;
	missed = engine->container_missed;
	cascade_record_start(record);

	/* The element itself, with the record where its cascade notes what it would set outside the style. */
	engine->work.record = record;
	error = cascade_compute_painted(engine, element, parent, style, CSS_PSEUDO_ELEMENT_NONE);
	engine->work.record = NULL;

	/* Whether a query container's size went into it, and whether one was not known. */
	record->contained = engine->container_lookups != lookups;
	record->container_missed = engine->container_missed != missed;

	/* Reports the cascade's own result. */
	return error;
}

/*
 * Computes an element's style from the cascade and its parent's style
 * (NULL for the root).
 */
int
css_engine_compute(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *style)
{
	struct css_cascade_record record;
	struct cascade_share share;
	struct cascade_share *outer;
	unsigned outer_taint;
	unsigned taint;
	int earlier;
	int looked;
	int given;
	int kept;
	int error;

	/* Only the thread that holds the lend computes styles. */
	assert(!cascade_compute_forbidden);

	/* A style the engine computed before for the element (one invalidated is computed again and compared with it). */
	kept = css_engine_kept(engine, element, style);
	if (kept)
		return 0;

	/* The style of an element like it, when there is one. */
	cascade_share_begin(engine, element, parent, &share);
	given = cascade_share_find(engine, element, parent, &share, style, &record);
	if (given) {
		wb_stats_add(WB_STAT_STYLE_SHARE_HIT_COUNT, 1);
		engine->share_hit_count++;
	} else {
		if (engine->style_capacity != 0 && !cascade_animation_suppressed)
			wb_stats_add(WB_STAT_STYLE_SHARE_MISS_COUNT, 1);

		/* The cascade, noting the selectors that look at more than the key and watching for what makes the style the element's own. */
		outer = engine->work.share_rec;
		outer_taint = engine->work.share_taint;
		engine->work.share_rec = share.active && !share.refused ? &share : NULL;
		engine->work.share_taint = 0U;
		earlier = engine->work.visited_looked;
		engine->work.visited_looked = 0;
		error = cascade_run(engine, element, parent, style, &record);
		looked = engine->work.visited_looked;
		taint = engine->work.share_taint;
		engine->work.visited_looked = earlier | looked;
		engine->work.share_rec = outer;
		engine->work.share_taint = outer_taint;

		/* A computation that failed is counted as one. */
		if (error != 0) {
			engine->stat_computed++;
			return error;
		}

		/* The style, as the cascade gave it, is what other elements of the key may be given. */
		cascade_share_store(engine, parent, style, &share, taint, looked, record.contained || record.container_missed, record.takes);
	}

	/* Keeps the style, compares it with the one kept before, and tells those who want to know. */
	error = css_engine_commit(engine, element, parent, style, &record);
	if (error != 0)
		return error;

	/* What the element's key stood for is kept with its style, for the keys of the elements below it. */
	cascade_share_finish(engine, element, &share);

	/* Succeeded: the style is computed. */
	return 0;
}

/*
 * Makes the cascade of an element again with the font size its style shows (an animation's or a transition's) in place of the
 * cascade's, for the lengths in font-relative units, and puts the values of the running transitions in it; its animations start
 * from start, the size it shows without them.  The style the cascade gave first stays the one the motions compared.  When the
 * cascade cannot be made again (no memory), the style is left.
 */
static int
cascade_font_shown(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *style,
	float start)
{
	struct css_cascade_record again_record;
	struct cascade_share *share_rec;
	struct css_style *again;
	unsigned share_taint;
	int visited_looked;
	int error;

	again = malloc(sizeof(*again));
	if (again == NULL)
		return 0;
	share_rec = engine->work.share_rec;
	share_taint = engine->work.share_taint;
	visited_looked = engine->work.visited_looked;
	engine->work.share_rec = NULL;
	if (engine->work.root_kept == element) {
		/* The root's values are written again from the size it shows, compared with those it had before its first cascade. */
		engine->root_font_size = engine->work.root_kept_font;
		engine->root_zoom = engine->work.root_kept_zoom;
		engine->root_line_px = engine->work.root_kept_line;
		engine->root_moved = engine->work.root_kept_moved;
	}
	engine->work.font_forced = 1;
	engine->work.font_shown = style->font_size;
	engine->work.font_start = start;
	error = cascade_run(engine, element, parent, again, &again_record);
	engine->work.font_forced = 0;
	engine->work.share_rec = share_rec;
	engine->work.share_taint = share_taint;
	engine->work.visited_looked = visited_looked;
	if (error == 0 && again_record.stop == CSS_STOP_NONE && !again_record.container_missed) {
		if (engine->motions != NULL)
			css_motions_keep_moved(engine->motions, element, style, again);
		again->font_size = style->font_size;

		/* What the text's transitions go to is measured from the size the element goes to, as the cascade gave it first. */
		again->text_target = style->text_target;
		*style = *again;
	}
	free(again);
	return error;
}

/*
 * Computes the starting style of an element that has no style to change from: the cascade again with the rules inside
 * @starting-style too, and without the element's animations (https://drafts.csswg.org/css-transitions-2/#defining-before-change-style).
 * NULL when no sheet has such a rule, none of them matched, or the cascade could not be made again (the element then starts no
 * transition).  The engine's root values, which the cascade of the root writes, are left as they were.
 */
static struct css_style *
cascade_starting_style(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_style *parent)
{
	struct css_cascade_record starting_record;
	struct cascade_share *share_rec;
	struct css_style *starting;
	const struct dom_element *root_kept;
	unsigned share_taint;
	float root_font;
	float root_zoom;
	float root_line;
	int root_moved;
	int visited_looked;
	int error;

	if (!css_engine_has_starting(engine))
		return NULL;
	starting = malloc(sizeof(*starting));
	if (starting == NULL)
		return NULL;
	share_rec = engine->work.share_rec;
	share_taint = engine->work.share_taint;
	visited_looked = engine->work.visited_looked;
	root_kept = engine->work.root_kept;
	root_font = engine->root_font_size;
	root_zoom = engine->root_zoom;
	root_line = engine->root_line_px;
	root_moved = engine->root_moved;
	engine->work.share_rec = NULL;
	engine->work.starting = 1;
	engine->work.starting_matched = 0;
	error = cascade_run(engine, element, parent, starting, &starting_record);
	engine->work.starting = 0;
	engine->work.share_rec = share_rec;
	engine->work.share_taint = share_taint;
	engine->work.visited_looked = visited_looked;
	engine->work.root_kept = root_kept;
	engine->root_font_size = root_font;
	engine->root_zoom = root_zoom;
	engine->root_line_px = root_line;
	engine->root_moved = root_moved;
	if (error != 0 || !engine->work.starting_matched || starting_record.stop != CSS_STOP_NONE || starting_record.container_missed) {
		free(starting);
		return NULL;
	}
	return starting;
}

/*
 * Shows an element that a transition of overlay keeps in the top layer as the user agent's sheet shows one there: a modal dialog
 * fixed in the viewport, with the offsets and the overflow of one, where the author's style left the dialog's own.  (The layout
 * stacks it above the page for its overlay.)
 */
static void
cascade_top_layer_held(
	const struct dom_element *element,
	struct css_style *style)
{
	int dialog;

	/* What the author's style leaves in the flow is out of it, as any element of the top layer is. */
	if (style->position != CSS_POSITION_ABSOLUTE && style->position != CSS_POSITION_FIXED) {
		style->position = CSS_POSITION_ABSOLUTE;
		return;
	}

	/* Only a dialog left absolute is shown fixed, as a modal one is. */
	dialog = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_DIALOG);
	if (!dialog || style->position != CSS_POSITION_ABSOLUTE)
		return;
	style->position = CSS_POSITION_FIXED;
	if (style->offset[CSS_TOP].unit == CSS_UNIT_AUTO && style->offset[CSS_BOTTOM].unit == CSS_UNIT_AUTO) {
		style->offset[CSS_TOP].value = 0.0f;
		style->offset[CSS_TOP].unit = CSS_UNIT_PX;
		style->offset[CSS_BOTTOM] = style->offset[CSS_TOP];
	}
	if (style->overflow_x == CSS_OVERFLOW_VISIBLE && style->overflow_y == CSS_OVERFLOW_VISIBLE) {
		style->overflow_x = CSS_OVERFLOW_AUTO;
		style->overflow_y = CSS_OVERFLOW_AUTO;
	}
}

/*
 * Makes a computed style the engine's: applies what the cascade noted (the marks on nodes, the element's anchor
 * option), lets the page's running transitions change it, keeps it or compares it with the one kept (retiring what
 * inherits from it when it differs) and tells the layout.
 */
int
css_engine_commit(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *style,
	const struct css_cascade_record *record)
{
	struct cascade_cached *cached;
	const struct css_style *before;
	struct css_style *starting;
	float em_size;
	uint64_t dropped;
	unsigned calls;
	int outcome;
	int paint_only;
	int ticked;
	int same;
	int error;
	int hidden;
	int pseudo_takes;
	size_t at;

	/* Only the thread that holds the lend computes styles. */
	assert(!cascade_compute_forbidden);
	assert(record->stop == CSS_STOP_NONE);
	hidden = style->display == CSS_DISPLAY_NONE;

	/* Whether the kept style was retired only because animations or transitions moved (a new style is not). */
	cached = engine->style_capacity != 0 && !cascade_animation_suppressed ? cascade_style_slot(engine, element) : NULL;
	ticked = cached != NULL && cached->element != NULL && cached->stale && cached->ticked;

	/* The element itself. */
	engine->stat_computed++;
	paint_only = 0;
	calls = 0U;
	dropped = engine->stat_dropped;

	/* What a cascade on a lane left unset on the nodes and on the element (the engine's own cascade has set them already). */
	for (at = 0; at < record->flag_count; at++)
		record->flags[at].node->flags |= record->flags[at].flags;
	if (record->anchor_clear)
		element->anchor_last = 0;

	/*
	 * A running transition of the element's transform, opacity or a length shows its value now in place of the cascade's.  Not when a
	 * query container's size was not known to this computation: its values are not final and the layout is made again.
	 */
	if (!cascade_animation_suppressed && engine->motions != NULL && !record->container_missed) {
		/*
		 * The style kept before (one moved aside or of the previous engine when none is kept now), which a first
		 * transition starts from.
		 */
		before = NULL;
		starting = NULL;
		if (style->transition_duration != NULL || style->transition_delay != NULL) {
			cached = engine->style_capacity != 0 ? cascade_style_slot(engine, element) : NULL;
			before = cached != NULL && cached->element != NULL ? cached->style : cascade_style_before(engine, element);

			/* One that had none (a new element, or one not displayed) changes from its starting style. */
			if ((before == NULL || before->display == CSS_DISPLAY_NONE) && style->display != CSS_DISPLAY_NONE &&
			    (parent == NULL || parent->display != CSS_DISPLAY_NONE)) {
				starting = cascade_starting_style(engine, element, parent);
				if (starting != NULL)
					before = starting;
			}
		}
		em_size = record->em_size > 0.0f ? record->em_size : style->font_size;

		/* An inherited size shows what the parent shows (the cascade's goes to what the parent goes to, which a transition compares). */
		if (record->font_inherited > 0.0f)
			style->font_size = record->font_inherited;
		error = css_motions_apply(engine->motions, engine->intern, element, CSS_PSEUDO_ELEMENT_NONE, before, style, ticked,
		    starting != NULL);
		free(starting);
		if (error != 0)
			return error;
		cascade_style_hold(engine, style);

		/* A font size the animations or the transitions moved is the one the lengths in font-relative units are measured from. */
		if (style->font_size != em_size) {
			error = cascade_font_shown(engine, element, parent, style, record->font_animated > 0.0f ? record->font_animated : style->font_size);
			if (error != 0)
				return error;
		}
	}
	engine->work.root_kept = NULL;

	/* One whose display a transition holds after the cascade gave none is inert, with what is below it. */
	if (hidden && style->display != CSS_DISPLAY_NONE)
		style->inert = 1;

	/* One a transition of overlay keeps in the top layer after it left it is shown as it was there. */
	if (style->overlay != 0 && element->popover_open == 0)
		cascade_top_layer_held(element, style);

	/* Whether a query container's size went into it. */
	engine->compute_contained = record->contained;

	/* Suppressed animations leave the engine's table as it is. */
	outcome = CASCADE_LOG_SUPPRESSED;

	/* The engine keeps it (a copy it cannot keep is only computed again); the one kept before, when it was invalidated, is compared with it. */
	if (!cascade_animation_suppressed) {
		cached = engine->style_capacity != 0 ? cascade_style_slot(engine, element) : NULL;
		if (cached != NULL && cached->element != NULL) {
			/* A list of custom properties is made once for its content, so it is the one kept already; the content is compared as well, to be sure. */
			if (style->custom != cached->style->custom && cascade_customs_equal(style->custom, cached->style->custom))
				style->custom = cached->style->custom;
			same = memcmp(cached->style, style, sizeof(*style)) == 0;
			outcome = CASCADE_LOG_SAME;
			if (!same && element->ns == DOM_NS_SVG)
				engine->svg_epoch++;
			if (!same) {
				/*
				 * The children inherit from this style, so what they kept is stale (a change of the custom
				 * properties alone reaches them too); when it differs only in what is not inherited, only the
				 * children that take such a value by an explicit inherit are.
				 */
				cascade_children_retire(engine, element, ticked, cascade_style_passes_same(cached->style, style));

				/*
				 * A style that differs only in its custom properties changes nothing a box is made of (they reach
				 * a box only through the properties that use them, which differ then): kept as it is now, without
				 * telling anyone.  A script reads the custom properties from the style the engine keeps (the
				 * host's custom_style), not from a box's copy of it.  Not for an element some rule for a
				 * pseudo-element of it matches: the pseudo-element's properties may use them.  An element
				 * that has no box before or after it (display: none) is not told of either: no box is made
				 * of its style.
				 */
				if (cascade_style_same_but_custom(cached->style, style) && cascade_pseudo_boxes(style, cascade_element_root(element)) == 0 &&
				    !cascade_svg_use(element)) {
					same = 1;
					outcome = CASCADE_LOG_CUSTOM;
				} else if (cascade_style_boxless(element, cached->style, style)) {
					same = 1;
					outcome = CASCADE_LOG_BOXLESS;
				} else {
					outcome = CASCADE_LOG_CHANGED;
					pseudo_takes = (cached->pseudo_takes & style->pseudo_elements) != 0;
					paint_only = engine->painted != NULL &&
					    (css_style_paint_only(cached->style, style, cascade_element_root(element), pseudo_takes) || cascade_svg_drawn(element) ||
					    cascade_img_shown(element, cached->style, style, cascade_element_root(element), pseudo_takes));
					if (paint_only)
						outcome = CASCADE_LOG_PAINTED;
					if (engine->restyling != NULL) {
						calls |= CASCADE_LOG_CALL_RESTYLING;
						engine->restyling(engine->restyling_context, element, cached->style, style, ticked);
					}
				}
				*cached->style = *style;
			}
			cached->contained = engine->compute_contained;
			cached->takes = record->takes;
			cached->stale = 0;
			cached->ticked = 0;

			/* What the element's key stands for is told again by css_engine_compute (a style a lane computed stands for nothing). */
			cached->share_epoch = 0;
		} else {
			/* One drawn in an inline svg's picture has no box to lay out: the svg's box draws it (as a style that changed). */
			outcome = CASCADE_LOG_NEW;
			paint_only = engine->painted != NULL && cascade_svg_drawn(element);
			if (engine->restyling != NULL) {
				before = cascade_style_before(engine, element);
				if (before != NULL) {
					calls |= CASCADE_LOG_CALL_RESTYLING;
					engine->restyling(engine->restyling_context, element, before, style, 0);
				}
			}
			/*
			 * A style kept new leaves svg_epoch as it is: no style kept before changes, and one an element had and lost
			 * moved it then (an inline svg's picture, worked out from kept styles alone, keeps its own new ones).
			 */
			cascade_style_keep(engine, element, style, engine->compute_contained, record->takes);
			cascade_children_retire(engine, element, 0, 0);
			same = 0;
		}

		/* A length in rem or rlh is measured from the root's style alone, not through the parent's, so a new root size reaches every element. */
		if (engine->root_moved) {
			engine->root_moved = 0;
			calls |= CASCADE_LOG_CALL_ROOT;
			cascade_retire_others(engine, element, ticked);
		}
		if (!same && paint_only) {
			calls |= CASCADE_LOG_CALL_PAINTED;
			engine->painted(engine->painted_context, element);
		} else if (!same && engine->changed != NULL) {
			calls |= CASCADE_LOG_CALL_CHANGED;
			engine->changed(engine->changed_context, element);
		}
	}

	/* The entry the log holds of this commit, with how many styles it retired. */
	cascade_log_entry(engine, element, outcome, calls, (uint32_t)(engine->stat_dropped - dropped), engine->compute_contained);

	/* Succeeded: the style is the engine's. */
	return 0;
}

/*
 * Tells whether a style just computed for an element may be changed by the page's motions before it is kept: the
 * element has a record in them, or the style declares a transition.  Nothing is written.
 */
int
css_engine_moves(
	const struct css_engine *engine,
	const struct dom_element *element,
	const struct css_style *style)
{
	int has;

	/* A transition the style declares may begin, whatever the motions hold now. */
	if (style->transition_duration != NULL || style->transition_delay != NULL)
		return 1;

	/* Without motions nothing moves. */
	if (engine->motions == NULL)
		return 0;

	/* A transition or an animation the element has or had. */
	has = css_motions_has(engine->motions, element);
	if (has)
		return 1;

	/* Succeeded: nothing of the motions can change the style. */
	return 0;
}

/*
 * Tells, writing nothing of the engine's, whether css_engine_commit of a style just computed for an element may
 * retire kept styles of what inherits from it (it leaves the ones the difference does not reach).  Only style is written: its list of custom properties is made the
 * kept one when the two are equal, as css_engine_commit makes it.
 */
int
css_engine_retires(
	struct css_engine *engine,
	const struct dom_element *element,
	struct css_style *style)
{
	const struct cascade_cached *cached;
	int customs_equal;
	int moves;
	int equal;

	/* Nothing is kept without a table, so everything below is new. */
	if (engine->style_capacity == 0)
		return 1;

	/* The animations' values are left out: nothing is kept. */
	if (cascade_animation_suppressed)
		return 1;

	/* The page's motions may change the style before it is compared. */
	moves = css_engine_moves(engine, element, style);
	if (moves)
		return 1;

	/* An element with no entry is new; an entry that is stale is compared, as css_engine_commit compares it. */
	cached = cascade_style_slot(engine, element);
	if (cached->element == NULL)
		return 1;

	/* A list of custom properties is made once for its content, so it is the one kept already. */
	if (style->custom != cached->style->custom) {
		customs_equal = cascade_customs_equal(style->custom, cached->style->custom);
		if (customs_equal)
			style->custom = cached->style->custom;
	}

	/* The children inherit from the style, so any difference may retire what they kept. */
	equal = memcmp(cached->style, style, sizeof(*style)) == 0;
	if (!equal)
		return 1;

	/* Succeeded: the style is the one kept. */
	return 0;
}

/*
 * Makes a style computed ahead the engine's, as css_engine_restyle does for one it computed itself: ENOENT when
 * the engine keeps no styles, otherwise the style the engine keeps for the element after it was committed.
 */
int
css_engine_restyle_commit(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *scratch,
	const struct css_cascade_record *record,
	const struct css_style **style)
{
	const struct cascade_cached *cached;
	int error;

	/* Only the thread that holds the lend computes styles. */
	assert(!cascade_compute_forbidden);

	/* Nothing is kept without a table, or while the animations' values are left out. */
	if (engine->style_capacity == 0 || cascade_animation_suppressed)
		return ENOENT;

	/* Keeps the style computed. */
	error = css_engine_commit(engine, element, parent, scratch, record);
	if (error != 0)
		return error;

	/* The style kept for it, unless the engine had no room. */
	cached = cascade_style_slot(engine, element);
	if (cached->element == NULL)
		return ENOENT;
	*style = cached->style;

	/* Succeeded: the engine keeps the style. */
	return 0;
}

/*
 * Tells whether two computed styles are the same: byte for byte, but for their lists of custom properties, which are
 * the same when their contents are.
 */
int
css_style_equal(
	const struct css_style *a,
	const struct css_style *b)
{
	size_t start;
	size_t end;
	int same;

	/* What comes before the list of custom properties. */
	start = offsetof(struct css_style, custom);
	same = memcmp(a, b, start) == 0;
	if (!same)
		return 0;

	/* The lists: the same one, or two of the same content. */
	if (a->custom != b->custom) {
		same = cascade_customs_equal(a->custom, b->custom);
		if (!same)
			return 0;
	}

	/* What comes after it, if anything does. */
	end = start + sizeof(a->custom);
	if (end < sizeof(*a)) {
		same = memcmp((const char *)a + end, (const char *)b + end, sizeof(*a) - end) == 0;
		if (!same)
			return 0;
	}

	/* Succeeded: the two styles are the same. */
	return 1;
}

/*
 * Gives a style's display as one number, with the flags a parsed display value carries.
 */
int
css_style_display(
	const struct css_style *style)
{
	int display;

	/* The display, then what its flags say. */
	display = style->display;
	if (style->display_root)
		display |= CSS_DISPLAY_ROOT;

	/* A ruby container, or an annotation. */
	if (style->ruby == CSS_RUBY_CONTAINER)
		display |= CSS_DISPLAY_RUBY;
	else if (style->ruby == CSS_RUBY_TEXT)
		display |= CSS_DISPLAY_RUBY_TEXT;

	/* The display as parsed. */
	return display;
}

/*
 * Sets a style's display from a parsed display value: the display, and what its flags say.
 */
void
css_style_display_set(
	struct css_style *style,
	int display)
{
	/* The display without the flags. */
	style->display = display & ~(CSS_DISPLAY_ROOT | CSS_DISPLAY_RUBY | CSS_DISPLAY_RUBY_TEXT);

	/* Whether its inner type is flow-root. */
	style->display_root = 0;
	if ((display & CSS_DISPLAY_ROOT) != 0)
		style->display_root = 1;

	/* Whether it is a ruby container, or an annotation. */
	style->ruby = CSS_RUBY_NONE;
	if ((display & CSS_DISPLAY_RUBY) != 0)
		style->ruby = CSS_RUBY_CONTAINER;
	else if ((display & CSS_DISPLAY_RUBY_TEXT) != 0)
		style->ruby = CSS_RUBY_TEXT;
}

/* Sets where the engine's own cascades add their times (NULL: none). */
void
css_engine_set_times(
	struct css_engine *engine,
	struct css_cascade_times *times)
{
	engine->work.times = times;
}

/* Starts logging every style the engine gives from the ones it keeps and every one it commits (level 2 also writes a line each). */
void
css_engine_style_log_begin(
	struct css_engine *engine,
	int level)
{
	/* The count and the hash start over; the hash starts from FNV-1a's offset basis. */
	engine->log_level = level;
	engine->log_entries = 0U;
	engine->log_hash = CASCADE_LOG_BASIS;
}

/* Stops the logging and gives what it logged: how many entries, and their hash. */
void
css_engine_style_log_end(
	struct css_engine *engine,
	uint64_t *entries,
	uint64_t *hash)
{
	/* What was logged. */
	*entries = engine->log_entries;
	*hash = engine->log_hash;

	/* Nothing is logged from now on. */
	engine->log_level = 0;
}

/* Mixes a 32-bit value, as four bytes (the low one first), into the hash of the log (64-bit FNV-1a). */
static void
cascade_log_word(
	struct css_engine *engine,
	uint32_t value)
{
	int byte;

	/* Each byte of the word. */
	for (byte = 0; byte < 4; byte++) {
		engine->log_hash ^= (uint64_t)(value & 0xffU);
		engine->log_hash *= CASCADE_LOG_PRIME;
		value >>= 8;
	}
}

/*
 * Logs one style given or committed: where it stood in the log, which element and what became of its style, which
 * functions were told, and how many kept styles it retired.
 */
static void
cascade_log_entry(
	struct css_engine *engine,
	const struct dom_element *element,
	int outcome,
	unsigned calls,
	uint32_t retired,
	int contained)
{
	/* Nothing is logged unless a log was begun. */
	if (engine->log_level == 0)
		return;

	/* The seven words of the entry. */
	cascade_log_word(engine, (uint32_t)engine->log_entries);
	cascade_log_word(engine, (uint32_t)element->tag);
	cascade_log_word(engine, (uint32_t)element->ns);
	cascade_log_word(engine, (uint32_t)outcome);
	cascade_log_word(engine, calls);
	cascade_log_word(engine, retired);
	cascade_log_word(engine, (uint32_t)contained);

	/* The line of the entry, for a log that is read. */
	if (engine->log_level >= 2) {
		fprintf(stderr, "css-style-commit: seq=%llu tag=%d ns=%d outcome=%d calls=%u retired=%u contained=%d\n",
		    (unsigned long long)engine->log_entries, (int)element->tag, (int)element->ns, outcome, calls, (unsigned)retired, contained);
	}
	engine->log_entries++;
}

/*
 * Opens a lane: a view of the engine whose cascades keep their state to themselves.  The engine's shared part is
 * copied twice, into the view the lane's cascades run on and into the snapshot css_lane_close compares the view with.
 */
int
css_lane_open(
	struct css_engine *engine,
	struct css_lane **lane)
{
	struct css_lane *opened;

	/* Allocates the lane. */
	opened = calloc(1, sizeof(*opened));
	if (opened == NULL)
		return ENOMEM;

	/* Copies the shared part, byte for byte: its pointers are the engine's own (home too). */
	memcpy(&opened->view, engine, offsetof(struct css_engine, work));
	memcpy(opened->head, engine, offsetof(struct css_engine, work));

	/* The lane's own state, which tells the cascade it runs on a lane. */
	cascade_work_init(&opened->view.work);
	opened->view.work.ahead = 1;

	/* Succeeded: the lane is open. */
	*lane = opened;
	return 0;
}

/*
 * Closes a lane and frees its state.  Only the fields of the shared part are compared with how they were copied: what
 * they point to is not (a write there is not seen).
 */
int
css_lane_close(
	struct css_lane *lane)
{
	size_t at;
	int written;
	int status;

	/* A NULL lane is nothing to close. */
	if (lane == NULL)
		return 0;

	/* Every take of the engine's lock was given back. */
	assert(lane->view.work.lock_depth == 0U);

	/* A field of the shared part that differs from the copy was written by the lane's cascades. */
	status = 0;
	written = memcmp(&lane->view, lane->head, sizeof(lane->head)) != 0;
	if (written) {
		for (at = 0; at < sizeof(lane->head); at++) {
			if (((const unsigned char *)&lane->view)[at] != lane->head[at])
				break;
		}
		fprintf(stderr, "css-lane: shared state written at offset %zu\n", at);
		status = EINVAL;
	}

	/* The texts the lane parsed go to the engine, then the lane's state is freed; the shared part is the engine's and is not freed. */
	cascade_hints_give(&lane->view);
	cascade_work_release(&lane->view.work);
	free(lane);

	/* Reports whether the lane left the shared part as it found it. */
	return status;
}

/* Sets where the lane's cascades add their times (NULL: none). */
void
css_lane_set_times(
	struct css_lane *lane,
	struct css_cascade_times *times)
{
	lane->view.work.times = times;
}

/* Sets what the lane's cascades read of a link's history in place of the engine's lookup. */
void
css_lane_set_visited(
	struct css_lane *lane,
	int (*read)(void *context, const struct dom_element *element, int *visited),
	void *context)
{
	lane->view.work.visited_read = read;
	lane->view.work.visited_read_context = context;
}

/*
 * Shares the engine among lanes on several threads: the lock of its tables of values is made the first time, and the
 * process's lock of the atoms is counted one more.  Only the thread that uses the engine calls it, while no lane is open.
 */
int
css_engine_concurrent_begin(
	struct css_engine *engine)
{
	struct wb_mutex *mutex;
	int error;

	/* An engine that is shared already stays as it is. */
	if (engine->lanes_lock != NULL)
		return EBUSY;

	/* The lock, made the first time and kept with the engine: the lanes copy a pointer to it, never its bytes. */
	if (engine->lanes_mutex == NULL) {
		mutex = malloc(sizeof(*mutex));
		if (mutex == NULL)
			return ENOMEM;
		error = wb_mutex_init(mutex);
		if (error != 0) {
			free(mutex);
			return ENOMEM;
		}
		engine->lanes_mutex = mutex;
	}

	/* The process's lock of the atoms. */
	error = css_atom_concurrent_begin();
	if (error != 0)
		return ENOMEM;

	/* From now on the lanes opened take the lock. */
	engine->lanes_lock = engine->lanes_mutex;

	/* Succeeded: the engine is shared. */
	return 0;
}

/*
 * Ends the sharing: every lane's cascade is over and every lane is closed.
 */
void
css_engine_concurrent_end(
	struct css_engine *engine)
{
	/* An engine that is not shared has nothing to end. */
	if (engine->lanes_lock == NULL)
		return;

	/* The lanes opened from now on take no lock; the lock itself stays for the next sharing. */
	cascade_hints_give(engine);
	engine->lanes_lock = NULL;
	css_atom_concurrent_end();

	/* The texts the lanes parsed are parsed for the engine's tables, which nothing else uses now. */
	cascade_hints_take(engine);
}

/*
 * Makes the entry of the class table an element's class attribute needs, which a lane may only read while the engine is
 * shared.
 */
int
css_engine_prepare_element(
	struct css_engine *engine,
	struct dom_element *element)
{
	struct vm_string *const *atoms;
	const struct dom_attribute *attribute;
	size_t count;
	int error;

	/* Only the thread that uses the engine makes entries, and never while the engine is shared. */
	assert(engine->lanes_lock == NULL);

	/* An element without a class attribute has no entry to make. */
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_class);
	if (attribute == NULL)
		return 0;

	/* The table's entry of the attribute's value. */
	atoms = NULL;
	count = 0;
	error = cascade_class_atoms(engine, attribute->value, &atoms, &count);
	if (error != 0)
		return error;

	/* Succeeded: the entry exists. */
	return 0;
}

/* Tells how many styles were dropped since the mark, and moves the mark when asked. */
uint64_t
css_engine_drops_since(
	struct css_engine *engine,
	int set)
{
	uint64_t since;

	/* The difference of the count of the drops and the mark. */
	since = engine->stat_dropped - engine->drops_mark;
	if (set != 0)
		engine->drops_mark = engine->stat_dropped;

	/* The drops since the mark was last set. */
	return since;
}

/* Tells how many times the lane's cascades took the engine's lock. */
uint64_t
css_lane_locks(
	const struct css_lane *lane)
{
	/* The lane's own count. */
	return lane->view.work.lock_count;
}

/* Tells the level of the engine's log of the styles. */
int
css_engine_style_log_level(
	const struct css_engine *engine)
{
	/* The level the log was begun with. */
	return engine->log_level;
}

/* Tells where the engine's own cascades add their times. */
struct css_cascade_times *
css_engine_times(
	const struct css_engine *engine)
{
	/* The place set, or NULL. */
	return engine->work.times;
}

/*
 * Computes an element's style on a lane: what css_engine_compute computes, but neither kept nor told to anyone.
 * What the cascade would set outside the style is left in record; what it cannot do on a lane sets record->stop.
 */
int
css_lane_cascade(
	struct css_lane *lane,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *style,
	struct css_cascade_record *record)
{
	int error;

	/* Animations suppressed on the thread leave values out that the styles kept would have: nothing is computed. */
	if (cascade_animation_suppressed) {
		cascade_record_start(record);
		record->stop = CSS_STOP_SUPPRESSED;
		return 0;
	}

	/* The cascade on the lane's view of the engine. */
	error = cascade_run(&lane->view, element, parent, style, record);
	if (error != 0)
		return error;

	/* Succeeded: record->stop tells whether the style is good. */
	return 0;
}

/*
 * Computes the style of an element shown in a copy of the subtree under root,
 * as css_engine_compute does but matched as if root had no parent and no
 * siblings, from the parent's style given: the style is neither taken from
 * nor kept in the engine's table, and no one is told of it.
 */
int
css_engine_compute_copy(
	struct css_engine *engine,
	struct dom_element *element,
	const struct dom_element *root,
	const struct css_style *parent,
	struct css_style *style)
{
	const struct dom_element *saved;
	size_t container_uses;
	int container_missed;
	int error;

	/* Only the thread that holds the lend computes styles. */
	assert(!cascade_compute_forbidden);

	/* The cascade and the paint color, with what they record of the element put back. */
	saved = engine->work.copy_root;
	container_uses = engine->container_uses.count;
	container_missed = engine->container_missed;
	engine->work.copy_root = root;
	error = cascade_compute_painted(engine, element, parent, style, CSS_PSEUDO_ELEMENT_NONE);
	engine->work.copy_root = saved;
	engine->container_uses.count = container_uses;
	engine->container_missed = container_missed;
	return error;
}

/* Tells whether two styles are the same in everything but the custom properties (the field is the last one, and is told apart by its offset). */
static int
cascade_style_same_but_custom(
	const struct css_style *kept,
	const struct css_style *style)
{
	size_t start;
	size_t end;

	/* Before the field. */
	start = offsetof(struct css_style, custom);
	if (memcmp(kept, style, start) != 0)
		return 0;

	/* After it, if anything is. */
	end = start + sizeof(style->custom);
	if (end < sizeof(*style) && memcmp((const char *)kept + end, (const char *)style + end, sizeof(*style) - end) != 0)
		return 0;
	return 1;
}

/*
 * Tells whether a style makes its box a stacking context without an integer
 * z-index: an opacity under one, a filter or a backdrop filter, a clip-path,
 * a transform, isolation, a blend mode, a will-change that names a property
 * that makes one, layout or paint containment (which content-visibility
 * brings) when contained tells it applies to the box, or a fixed or sticky
 * position.
 * https://drafts.csswg.org/css-color-3/#transparency
 * https://drafts.fxtf.org/filter-effects-2/#BackdropFilterProperty
 * https://drafts.fxtf.org/css-masking-1/#the-clip-path
 * https://drafts.csswg.org/css-transforms-1/#transform-rendering
 * https://drafts.fxtf.org/compositing-1/#isolation
 * https://drafts.csswg.org/css-will-change-1/#will-change
 * https://drafts.csswg.org/css-contain-2/#containment-paint
 * https://drafts.csswg.org/css-position-3/#fixed-pos
 */
int
css_style_makes_context(
	const struct css_style *style,
	int contained)
{
	/* The effects that paint the box and its content as one. */
	if (style->opacity < 1.0f || style->filter_count != 0 || style->backdrop_filter_count != 0 || style->clip_url != NULL ||
	    style->clip_shape != NULL || style->transform_set || style->transform_own != 0 || style->isolation != 0 || style->mix_blend_mode != 0 ||
	    style->perspective.unit != CSS_UNIT_NONE || (style->will_change_contains & CSS_WILL_CHANGE_CONTEXT) != 0 ||
	    style->mask_image != NULL || style->mask_gradient != NULL)
		return 1;

	/* Layout or paint containment, where it applies. */
	if (contained && ((style->contain & 6U) != 0 || style->content_visibility != 0))
		return 1;

	/* A fixed or sticky box, z-index auto or not. */
	return style->position == CSS_POSITION_FIXED || style->position == CSS_POSITION_STICKY;
}

/*
 * Tells whether two styles of an element (the one kept and the one that
 * takes its place) differ only in what is painted of the element's own box
 * and not in what any box is made of: the background color, the places and
 * sizes of the background's layers, the gradients of the layers, of the mask
 * and of the border image that have one in both (the layout reads only
 * whether there is one; they are drawn of the style each time), the border colors, the columns' rule's color, the outline,
 * the corner radii, the box shadows and the opacity, the place
 * of a replaced element's content, the text decoration's color, and the custom properties
 * with them (they reach a box only through the properties that use them);
 * and the transform of an element that has one in both (its translation moves
 * the box and what is in it after everything is laid out, which
 * layout_box_patch_paint does again, and the rest of it is painted).  An
 * element with rules for a pseudo-element that makes a box of it (whose
 * style comes from the element's) takes such a change only when that style
 * stays as it was: the element is not the document's root (root: the only
 * one a view transition's are made of), its rules are the same, nothing it
 * inherits changed, and it took nothing by an explicit inherit
 * (pseudo_takes).  When the color alone of what it inherits changed, the boxes of a ::before and an ::after take it too
 * (cascade_style_passes_color): the page computes their styles again.  Not when
 * the shadows come or go, or a background color or an outline of an element
 * that may have an inline box (an inline box's line records the
 * boxes it paints one of them for), nor when the opacity makes
 * or ends a stacking context, nor when the radii change of a box whose
 * shape-outside may be made of them (the floats' shapes are laid out).  Of
 * the properties that are inherited, the text's fill and stroke colors and
 * its shadow are among them: they are read from the text boxes when they are
 * painted, and each descendant that inherits them is told of its own new
 * style (one with no box of its own lays the page out).  So are the color
 * and, of an inline svg's picture, the fill and the stroke and what goes with
 * them: the svg's box draws its picture of them, and the page gives the
 * fragments of the lines (which record the color of the text), the marker
 * and the ellipses of a block and of the anonymous blocks in it the new color,
 * or lays out again when it cannot (a first line with a style of its own,
 * lines that are a fragment's).  The visibility is not: the boxes inside a box and its anonymous boxes inherit it.  Only an <img>'s
 * own is let go (cascade_img_shown), when no box is inside its box.
 */
int
css_style_paint_only(
	const struct css_style *kept,
	const struct css_style *style,
	int root,
	int pseudo_takes)
{
	struct css_style mixed;
	int boxes;
	int passes;

	/*
	 * Neither has a pseudo-element's rules, or both have the same ones and their boxes stay as they are: not the root's (a view
	 * transition's are made of it), nothing they inherit changed (cascade_style_passes_same), and none of them took a value of
	 * the element's by an explicit inherit (pseudo_takes).
	 */
	boxes = cascade_pseudo_boxes(kept, root) != 0 || cascade_pseudo_boxes(style, root) != 0;
	if (boxes) {
		if (root != 0 || pseudo_takes != 0 || kept->pseudo_elements != style->pseudo_elements)
			return 0;
		passes = cascade_style_passes_same(kept, style);
		if (!passes)
			passes = cascade_style_passes_color(kept, style);
		if (!passes)
			return 0;
	}

	/* What the layout reads of them, and whether the box makes a stacking context. */
	if (!cascade_painted_reads_same(kept, style))
		return 0;
	if (css_style_makes_context(kept, 1) != css_style_makes_context(style, 1))
		return 0;

	/* The new style with the kept one's values of those properties is the kept one (copied whole, so that what the fields leave between them is compared as it is). */
	memcpy(&mixed, style, sizeof(mixed));
	mixed.background_color = kept->background_color;
	memcpy(mixed.background_position, kept->background_position, sizeof(mixed.background_position));
	memcpy(mixed.background_size, kept->background_size, sizeof(mixed.background_size));
	mixed.background_size_keyword = kept->background_size_keyword;
	memcpy(mixed.object_position, kept->object_position, sizeof(mixed.object_position));
	memcpy(mixed.border_color, kept->border_color, sizeof(mixed.border_color));
	mixed.outline_width = kept->outline_width;
	mixed.outline_width_cascaded = kept->outline_width_cascaded;
	mixed.outline_style = kept->outline_style;
	mixed.outline_style_declared = kept->outline_style_declared;
	mixed.outline_color = kept->outline_color;
	mixed.outline_offset = kept->outline_offset;
	mixed.column_rule_color = kept->column_rule_color;
	mixed.current_colors = kept->current_colors;
	memcpy(mixed.radius, kept->radius, sizeof(mixed.radius));
	mixed.text_decoration_color = kept->text_decoration_color;
	mixed.text_decoration_current_color = kept->text_decoration_current_color;
	mixed.text_fill_color = kept->text_fill_color;
	mixed.text_fill_set = kept->text_fill_set;
	mixed.text_stroke_color = kept->text_stroke_color;
	mixed.text_stroke_set = kept->text_stroke_set;
	mixed.accent_color = kept->accent_color;
	mixed.accent_set = kept->accent_set;
	memcpy(mixed.text_shadows, kept->text_shadows, sizeof(mixed.text_shadows));
	mixed.text_shadow_count = kept->text_shadow_count;
	mixed.shadows = kept->shadows;
	mixed.shadow_count = kept->shadow_count;
	mixed.opacity = kept->opacity;
	mixed.custom = kept->custom;
	mixed.font_size_target = kept->font_size_target;
	mixed.color = kept->color;
	mixed.color_target = kept->color_target;
	mixed.paint_color = kept->paint_color;
	css_style_svg_paint_take(&mixed, kept);
	if (cascade_background_places_only(kept->background_more, style->background_more))
		mixed.background_more = kept->background_more;

	/* A gradient of the background's first layer, of the mask or of the border image, when both have one (a currentcolor one follows the color): the layout reads only whether there is one. */
	if (kept->background_gradient != NULL && style->background_gradient != NULL)
		mixed.background_gradient = kept->background_gradient;
	if (kept->mask_gradient != NULL && style->mask_gradient != NULL)
		mixed.mask_gradient = kept->mask_gradient;
	if (cascade_border_image_gradient_only(kept->border_image, style->border_image))
		mixed.border_image = kept->border_image;

	/* A transform that changes, when both have one (the box contains the boxes out of the flow inside it either way). */
	if (!css_style_transform_same(kept, style)) {
		if (!(kept->transform_set || kept->transform_own != 0) || !(style->transform_set || style->transform_own != 0))
			return 0;
		mixed.transform_ops = kept->transform_ops;
		mixed.transform_op_count = kept->transform_op_count;
		memcpy(mixed.transform_origin, kept->transform_origin, sizeof(mixed.transform_origin));
		mixed.transform_origin_z = kept->transform_origin_z;
		mixed.transform_set = kept->transform_set;
		memcpy(mixed.translate_own, kept->translate_own, sizeof(mixed.translate_own));
		mixed.translate_own_z = kept->translate_own_z;
		memcpy(mixed.rotate_own, kept->rotate_own, sizeof(mixed.rotate_own));
		memcpy(mixed.scale_own, kept->scale_own, sizeof(mixed.scale_own));
		mixed.transform_own = kept->transform_own;
	}
	return memcmp(&mixed, kept, sizeof(mixed)) == 0;
}

/*
 * Tells whether the layout reads the same of what is only painted in two styles: whether an inline box has a background color
 * and an outline, whether there is a shadow, and the radii a shape-outside may be made of.
 */
static int
cascade_painted_reads_same(
	const struct css_style *kept,
	const struct css_style *style)
{
	int compared;

	/* An inline box is decorated or not by its background color and its outline. */
	if (((kept->background_color >> 24) != 0) != ((style->background_color >> 24) != 0) ||
	    (kept->outline_width > 0.0f) != (style->outline_width > 0.0f)) {
		if (style->display == CSS_DISPLAY_INLINE || style->display == CSS_DISPLAY_CONTENTS)
			return 0;
	}

	/* Whether there is a shadow. */
	if ((kept->shadow_count != 0) != (style->shadow_count != 0))
		return 0;

	/* The radii, where a shape may be made of them. */
	if (style->shape_outside == NULL)
		return 1;
	compared = memcmp(kept->radius, style->radius, sizeof(style->radius));
	if (compared != 0)
		return 0;

	/* All of it is the same. */
	return 1;
}

/*
 * Tells whether the box of a pseudo-element, made of the style kept, can take a new style of it without a layout when its motions
 * move only properties that are only painted (css_motions_pseudo_moves tells it, and the values that are not painted are then the
 * same): what the layout reads of those is the same, and the background differs only in its color, in the places and sizes of its
 * layers and in the gradients of the layers that have one in both, as css_style_paint_only lets an element's.  The stacking
 * context is told of the box (layout_box_paint_patchable), as kept is a style the layout may have written.
 */
int
css_style_paint_fits(
	const struct css_style *kept,
	const struct css_style *style)
{
	int same;

	/* What the layout reads of the painted values. */
	same = cascade_painted_reads_same(kept, style);
	if (!same)
		return 0;

	/* The first layer: its image with the resolution it is shown at, and how it is drawn. */
	if (kept->background_image != style->background_image || (kept->background_gradient != NULL) != (style->background_gradient != NULL))
		return 0;
	if (kept->background_density != style->background_density)
		return 0;
	if (kept->background_repeat != style->background_repeat || kept->background_clip != style->background_clip ||
	    kept->background_attachment != style->background_attachment)
		return 0;

	/* The lists of the layers. */
	if (kept->background_more == NULL || style->background_more == NULL)
		return kept->background_more == style->background_more;
	same = cascade_background_places_only(kept->background_more, style->background_more);
	return same;
}

/*
 * Whether two lists of background layers, both there, differ at most in the places and sizes of the layers and in the
 * gradients of layers that have one in both (which only the painter reads: the layout reads only whether there is one).
 */
static int
cascade_background_places_only(
	const struct css_background_more *kept,
	const struct css_background_more *more)
{
	struct css_background_more placed;
	int list;
	int slot;

	if (kept == NULL || more == NULL || kept == more)
		return 0;
	placed = *more;
	for (list = CSS_BG_LIST_POSITION_X; list <= CSS_BG_LIST_SIZE_HEIGHT; list++)
		placed.count[list] = kept->count[list];
	memcpy(placed.position, kept->position, sizeof(placed.position));
	memcpy(placed.size_keyword, kept->size_keyword, sizeof(placed.size_keyword));
	memcpy(placed.size, kept->size, sizeof(placed.size));
	for (slot = 0; slot < CSS_BACKGROUND_LAYERS; slot++) {
		if (placed.gradient[slot] != NULL && kept->gradient[slot] != NULL)
			placed.gradient[slot] = kept->gradient[slot];
	}
	return memcmp(&placed, kept, sizeof(placed)) == 0;
}

/* Whether two border images, both there, differ only in their gradients, both there (which only the painter reads). */
static int
cascade_border_image_gradient_only(
	const struct css_border_image *kept,
	const struct css_border_image *image)
{
	struct css_border_image painted;

	if (kept == NULL || image == NULL || kept == image || kept->gradient == NULL || image->gradient == NULL)
		return 0;
	painted = *image;
	painted.gradient = kept->gradient;
	return memcmp(&painted, kept, sizeof(painted)) == 0;
}

/* A style's own values of the inherited SVG properties a transition moves, as what their transitions go to. */
static void
cascade_svg_target_own(
	const struct css_style *style,
	struct css_svg_target *target)
{
	target->fill_color = style->fill_color;
	target->stroke_color = style->stroke_color;
	target->fill_kind = style->fill_kind;
	target->stroke_kind = style->stroke_kind;
	target->fill_opacity = style->fill_opacity;
	target->stroke_opacity = style->stroke_opacity;
	target->stroke_width = style->stroke_width;
	target->stroke_miterlimit = style->stroke_miterlimit;
}

/*
 * Sets what the transitions of a property the cascade just gave a value go to, when it is one of css_svg_target's: the
 * parent's, when it took the parent's value (parent given), or else the value the style has now.
 */
static void
cascade_svg_target(
	struct css_style *style,
	const struct css_style *parent,
	int property)
{
	struct css_svg_target own;
	const struct css_svg_target *from;

	cascade_svg_target_own(style, &own);
	from = parent != NULL ? &parent->svg_target : &own;
	switch (property) {
	case CSS_PROP_FILL:
		style->svg_target.fill_color = from->fill_color;
		style->svg_target.fill_kind = from->fill_kind;
		break;
	case CSS_PROP_STROKE:
		style->svg_target.stroke_color = from->stroke_color;
		style->svg_target.stroke_kind = from->stroke_kind;
		break;
	case CSS_PROP_FILL_OPACITY:
		style->svg_target.fill_opacity = from->fill_opacity;
		break;
	case CSS_PROP_STROKE_OPACITY:
		style->svg_target.stroke_opacity = from->stroke_opacity;
		break;
	case CSS_PROP_STROKE_WIDTH:
		style->svg_target.stroke_width = from->stroke_width;
		break;
	case CSS_PROP_STROKE_MITERLIMIT:
		style->svg_target.stroke_miterlimit = from->stroke_miterlimit;
		break;
	default:
		break;
	}
}

/*
 * Gives a style another's values of what only the picture of an inline svg is drawn of: the fill and the stroke and the
 * properties that go with them (all inherited, and read by no box but the svg's, which draws its picture of them).
 */
void
css_style_svg_paint_take(
	struct css_style *style,
	const struct css_style *from)
{
	style->fill_color = from->fill_color;
	style->stroke_color = from->stroke_color;
	style->fill_kind = from->fill_kind;
	style->stroke_kind = from->stroke_kind;
	style->fill_opacity = from->fill_opacity;
	style->stroke_opacity = from->stroke_opacity;
	style->stroke_width = from->stroke_width;
	style->stroke_miterlimit = from->stroke_miterlimit;
	style->stroke_linecap = from->stroke_linecap;
	style->stroke_linejoin = from->stroke_linejoin;
	style->fill_rule = from->fill_rule;
	style->text_anchor = from->text_anchor;
	style->dominant_baseline = from->dominant_baseline;
	style->fill_url = from->fill_url;
	style->stroke_url = from->stroke_url;
	style->svg_target = from->svg_target;
	style->fill_url_fallback = from->fill_url_fallback;
	style->stroke_url_fallback = from->stroke_url_fallback;
}

/* Tells whether two styles have the same values of what an svg is drawn of (those css_style_svg_paint_take gives). */
int
css_style_svg_paint_same(
	const struct css_style *style,
	const struct css_style *from)
{
	return style->fill_color == from->fill_color && style->stroke_color == from->stroke_color && style->fill_kind == from->fill_kind &&
	    style->stroke_kind == from->stroke_kind && style->fill_opacity == from->fill_opacity && style->stroke_opacity == from->stroke_opacity &&
	    memcmp(&style->stroke_width, &from->stroke_width, sizeof(style->stroke_width)) == 0 && style->stroke_miterlimit == from->stroke_miterlimit &&
	    style->stroke_linecap == from->stroke_linecap && style->stroke_linejoin == from->stroke_linejoin && style->fill_rule == from->fill_rule &&
	    style->text_anchor == from->text_anchor && style->dominant_baseline == from->dominant_baseline && style->fill_url == from->fill_url &&
	    style->stroke_url == from->stroke_url && memcmp(&style->svg_target, &from->svg_target, sizeof(style->svg_target)) == 0 && style->fill_url_fallback == from->fill_url_fallback &&
	    style->stroke_url_fallback == from->stroke_url_fallback;
}

/*
 * Tells whether two styles have the same transform: the functions of
 * transform (by what they are: each copy has its own), its origin, and the
 * individual transform properties.
 */
int
css_style_transform_same(
	const struct css_style *kept,
	const struct css_style *style)
{
	/* The functions. */
	if (kept->transform_op_count != style->transform_op_count)
		return 0;
	if (kept->transform_ops != style->transform_ops && kept->transform_op_count > 0 &&
	    (kept->transform_ops == NULL || style->transform_ops == NULL ||
	    memcmp(kept->transform_ops, style->transform_ops, (size_t)kept->transform_op_count * sizeof(*kept->transform_ops)) != 0))
		return 0;

	/* The origin and the individual properties. */
	if (kept->transform_set != style->transform_set || kept->transform_own != style->transform_own)
		return 0;
	if (memcmp(kept->transform_origin, style->transform_origin, sizeof(kept->transform_origin)) != 0 ||
	    kept->transform_origin_z != style->transform_origin_z)
		return 0;
	if (memcmp(kept->translate_own, style->translate_own, sizeof(kept->translate_own)) != 0 || kept->translate_own_z != style->translate_own_z)
		return 0;
	if (memcmp(kept->rotate_own, style->rotate_own, sizeof(kept->rotate_own)) != 0 || memcmp(kept->scale_own, style->scale_own, sizeof(kept->scale_own)) != 0)
		return 0;
	return 1;
}

/* Tells whether an element is the document's root (its parent is the document). */
static int
cascade_element_root(
	const struct dom_element *element)
{
	return element->node.parent != NULL && element->node.parent->type == DOM_DOCUMENT;
}

/*
 * Gives the pseudo-elements of an element some rule matches that a box may
 * be made of from its style: all of them, but a view transition's for an
 * element that is not the root (they are made of the root's style alone).
 */
static int
cascade_pseudo_boxes(
	const struct css_style *style,
	int root)
{
	int transition;

	transition = (1 << CSS_PSEUDO_ELEMENT_VT_ROOT) | (1 << CSS_PSEUDO_ELEMENT_VT_GROUP) | (1 << CSS_PSEUDO_ELEMENT_VT_PAIR) |
	    (1 << CSS_PSEUDO_ELEMENT_VT_OLD) | (1 << CSS_PSEUDO_ELEMENT_VT_NEW);
	if (root)
		return style->pseudo_elements;
	return style->pseudo_elements & ~transition;
}

/*
 * Tells whether the page's motions run the transitions and animations of a pseudo-element: a ::before, an ::after or a ::backdrop,
 * whose box the layout makes, while animations are not suppressed (a view transition's run by its own clock).
 */
static int
cascade_pseudo_moves(
	const struct css_engine *engine,
	int pseudo)
{
	if (engine->motions == NULL || cascade_animation_suppressed || engine->work.vt_names)
		return 0;
	return pseudo == CSS_PSEUDO_ELEMENT_BEFORE || pseudo == CSS_PSEUDO_ELEMENT_AFTER || pseudo == CSS_PSEUDO_ELEMENT_BACKDROP;
}

/*
 * Tells whether an element is drawn in the picture of an inline svg, which
 * has no box of its own: one under an SVG element (the picture is drawn of
 * the styles of all inside it, whatever they are), but a foreignObject and what is
 * inside it, which have boxes.  Too deep a tree says no.
 */
static int
cascade_svg_drawn(
	const struct dom_element *element)
{
	const struct dom_node *node;
	unsigned depth;

	/* A foreignObject has a box of its own, and so has the HTML in it. */
	if (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_FOREIGNOBJECT)
		return 0;
	depth = 0U;
	for (node = element->node.parent; node != NULL; node = node->parent) {
		if (depth++ > CASCADE_BOXLESS_DEPTH)
			return 0;
		if (node->type == DOM_ELEMENT && ((const struct dom_element *)node)->ns == DOM_NS_SVG)
			return ((const struct dom_element *)node)->tag != DOM_TAG_FOREIGNOBJECT;
	}
	return 0;
}

/*
 * Tells whether a new style of an <img> differs from the kept one, besides what is painted of its box
 * (css_style_paint_only), only in whether the box is shown: no box inside it inherits that, and of the box only the
 * painter and the pointer read it (the boxes an anchor places read their anchor's: the page lays them out then).
 */
static int
cascade_img_shown(
	const struct dom_element *element,
	const struct css_style *kept,
	const struct css_style *style,
	int root,
	int pseudo_takes)
{
	struct css_style shown;

	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_IMG || element->shadow_root != NULL || kept->visibility == style->visibility)
		return 0;
	memcpy(&shown, style, sizeof(shown));
	shown.visibility = kept->visibility;
	return css_style_paint_only(kept, &shown, root, pseudo_takes);
}

/* Tells whether an element is an SVG use, whose copy of what it names inherits its custom properties too. */
static int
cascade_svg_use(
	const struct dom_element *element)
{
	return element->ns == DOM_NS_SVG && element->local_name != NULL && vm_string_equal_ascii(element->local_name, "use");
}

/*
 * Tells whether no box is made of an element's style, as it was or as it
 * is: display none in both (not a table column's, which a table reads),
 * for an HTML element outside any SVG element (an SVG image is drawn from
 * the styles of the elements in it, shown or not).  Too deep a tree says no.
 */
static int
cascade_style_boxless(
	const struct dom_element *element,
	const struct css_style *kept,
	const struct css_style *style)
{
	const struct dom_node *node;
	unsigned depth;

	/* display: none, before and after. */
	if (kept->display != CSS_DISPLAY_NONE || style->display != CSS_DISPLAY_NONE)
		return 0;

	/* An HTML element with no SVG element above it. */
	depth = 0U;
	for (node = &element->node; node != NULL; node = node->parent) {
		if (depth++ > CASCADE_BOXLESS_DEPTH)
			return 0;
		if (node->type == DOM_ELEMENT && ((const struct dom_element *)node)->ns != DOM_NS_HTML)
			return 0;
	}
	return 1;
}

/*
 * Gives the style the engine keeps for an element, as it is (nothing is
 * computed and no one is told), or NULL when it keeps none or the one it
 * keeps is stale.
 */
const struct css_style *
css_engine_kept_style(
	struct css_engine *engine,
	const struct dom_element *element)
{
	const struct cascade_cached *cached;

	if (engine->style_capacity == 0 || cascade_animation_suppressed)
		return NULL;
	cached = cascade_style_slot(engine, element);
	if (cached->element == NULL || cached->stale)
		return NULL;
	return cached->style;
}

/*
 * Tells whether the engine holds a style of an element that nothing has
 * invalidated since it was computed: what css_engine_compute would give the
 * element is that style, as its parent's is the one it was computed from.
 */
int
css_engine_style_current(
	struct css_engine *engine,
	const struct dom_element *element)
{
	const struct cascade_cached *cached;

	/* Nothing is kept without a table, or while the animations' values are left out. */
	if (engine->style_capacity == 0 || cascade_animation_suppressed)
		return 0;
	cached = cascade_style_slot(engine, element);
	return cached->element != NULL && !cached->stale;
}

/*
 * Brings the style the engine keeps for an element up to date, for the pass
 * that makes the styles of a document current before its boxes are made, and
 * gives the kept style itself (it stays where it is as the table grows, and is
 * the parent's style of the elements below).  A style that is current is given
 * as it is; one that is stale, or not kept yet, is computed into scratch by
 * css_engine_compute (which compares it with the kept one and tells the
 * changed function), and the style kept for it is given.  ENOENT means that
 * the engine keeps no style for the element (it keeps none at all, or has no
 * room): the pass is of no use then.
 */
int
css_engine_restyle(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *scratch,
	const struct css_style **style)
{
	const struct cascade_cached *cached;
	int error;

	/* Nothing is kept without a table, or while the animations' values are left out. */
	if (engine->style_capacity == 0 || cascade_animation_suppressed) {
		engine->restyle_whole = 1;
		return ENOENT;
	}

	/* A current style is the one to give. */
	cached = cascade_style_slot(engine, element);
	if (cached->element != NULL && !cached->stale) {
		engine->stat_restyle_hits++;
		*style = cached->style;
		return 0;
	}

	/* Otherwise it is computed now (and kept, when the engine can). */
	error = css_engine_compute(engine, element, parent, scratch);
	if (error != 0) {
		engine->restyle_whole = 1;
		return error;
	}
	cached = cascade_style_slot(engine, element);
	if (cached->element == NULL) {
		engine->restyle_whole = 1;
		return ENOENT;
	}
	*style = cached->style;
	return 0;
}

/*
 * Tells whether the walk that brings the styles current must visit every element (and takes the answer: from here on the
 * elements that go stale are the ones to find, by their marks, until something asks for the whole again).
 */
int
css_engine_restyle_begin(
	struct css_engine *engine)
{
	int whole;

	whole = engine->restyle_whole || !engine->marks;
	engine->restyle_whole = 0;
	return whole;
}

/* Sets whether the engine marks the elements whose kept styles go stale; from when it begins to, the next walk visits every element (nothing was marked before). */
void
css_engine_set_marks(
	struct css_engine *engine,
	int marks)
{
	if (marks && !engine->marks)
		engine->restyle_whole = 1;
	engine->marks = marks != 0;
}

/* The walk that brought the styles current stopped before its end: the next one visits every element. */
void
css_engine_restyle_abort(
	struct css_engine *engine)
{
	engine->restyle_whole = 1;
}

/* Tells how many styles css_engine_restyle found current since the engine was made. */
uint64_t
css_engine_restyle_hits(
	const struct css_engine *engine)
{
	return engine->stat_restyle_hits;
}

/*
 * Sets the page-local visited lookup used only for a paint-color cascade.
 * Script-visible selectors and computed styles still use the unvisited pass.
 */
void
css_engine_set_visited_lookup(
	struct css_engine *engine,
	int (*lookup)(void *, struct dom_element *),
	void *context)
{
	/* A changed lookup invalidates any previously computed styles. */
	engine->visited_lookup = lookup;
	engine->visited_context = context;
	cascade_style_forget(engine);
}

/*
 * Sets who judges the validity of a control that the DOM alone cannot (a
 * pattern or a URL), for :valid, :invalid, :user-valid and :user-invalid.
 */
void
css_engine_set_control_check(
	struct css_engine *engine,
	int (*check)(void *, struct dom_element *, unsigned *),
	void *context)
{
	/* A changed check invalidates any previously computed styles. */
	engine->control_check = check;
	engine->control_context = context;
	cascade_style_forget(engine);
}

/*
 * Tells how a control stands to the :valid, :invalid, :user-valid and
 * :user-invalid of the engine's sheets: 0 when it is not validated or no
 * selector asks, 1 when it is valid, 2 when it is invalid, and -1 when that
 * could not be found out.  It is what a change of the control is compared
 * by, so nothing is checked for a document whose sheets do not ask.
 */
int
css_engine_control_validity(
	struct css_engine *engine,
	struct dom_element *element)
{
	unsigned features;

	features = cascade_features(engine);
	if ((features & CASCADE_FEATURE_VALIDITY) == 0U)
		return 0;
	return cascade_control_validity(engine, element);
}

/* Tells whether an element is an HTML hyperlink with an href (what :link and :visited can match). */
static int
cascade_is_link(
	const struct css_engine *engine,
	const struct dom_element *element)
{
	/* Link history applies only to HTML hyperlinks with an href. */
	if (element->ns != DOM_NS_HTML || (element->tag != DOM_TAG_A && element->tag != DOM_TAG_AREA))
		return 0;
	return dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_href) != NULL;
}

/*
 * Asks the page's history of a link.  Not on a lane: the history is the page's, which a lane does not touch.
 */
int
css_engine_link_visited(
	struct css_engine *engine,
	struct dom_element *element,
	int *visited)
{
	int link;

	/* Only the thread that uses the engine asks the history. */
	assert(!engine->work.ahead);

	/* Nothing is known of an element that is not a link, or when the engine has no history. */
	if (engine->visited_lookup == NULL)
		return ENOENT;
	link = cascade_is_link(engine, element);
	if (!link)
		return ENOENT;
	*visited = engine->visited_lookup(engine->visited_context, element) != 0;
	return 0;
}

/* The memo of what the layout's computing ahead learned of the engine's styles. */
struct css_ahead_memo *
css_engine_ahead_memo(
	struct css_engine *engine)
{
	return &engine->ahead_memo;
}

/* How many styles the engine's own cascade took from style sharing. */
uint64_t
css_engine_share_hits(
	const struct css_engine *engine)
{
	return engine->share_hit_count;
}

/*
 * Computes the style of an element's ::before or ::after (pseudo) from
 * the rules for it and the element's own style, which it inherits from.
 */
int
css_engine_compute_pseudo(
	struct css_engine *engine,
	struct dom_element *element,
	int pseudo,
	const struct css_style *element_style,
	struct css_style *style)
{
	struct cascade_cached *cached;
	int error;

	/* Only the thread that holds the lend computes styles. */
	assert(!cascade_compute_forbidden);

	/* The pseudo-element's rules, and its paint color (it inherits its owner's, even if visited). */
	engine->work.pseudo_took = 0;
	error = cascade_compute_painted(engine, element, element_style, style, pseudo);
	if (error != 0)
		return error;

	/* Whether it took a value of the element's by an explicit inherit, for the element's next change (css_style_paint_only). */
	cached = engine->style_capacity != 0 ? cascade_style_slot(engine, element) : NULL;
	if (cached != NULL && cached->element == element) {
		if (engine->work.pseudo_took)
			cached->pseudo_takes |= 1 << pseudo;
		else
			cached->pseudo_takes &= ~(1 << pseudo);
	}

	/*
	 * A ::before's, an ::after's or a ::backdrop's running transitions show their values now in place of the cascade's.  One that
	 * makes no box (no content, or not in the top layer) has none: it has no style to change from when it makes one again.
	 */
	if (cascade_pseudo_moves(engine, pseudo)) {
		if (pseudo == CSS_PSEUDO_ELEMENT_BACKDROP ? element->popover_open == 0 && element_style->overlay == 0 :
		    style->content_kind == CSS_CONTENT_NONE) {
			css_motions_forget_pseudo(engine->motions, element, pseudo);
		} else {
			error = css_motions_apply(engine->motions, engine->intern, element, pseudo, NULL, style, 0, 0);
			if (error != 0)
				return error;
			cascade_style_hold(engine, style);
		}
	}

	/* Succeeded: the pseudo-element's style is computed. */
	return 0;
}

/* Tells the engine that the layout made no box of an element's pseudo-element: its transitions and animations end, and no box takes a value of the element's through it. */
void
css_engine_forget_pseudo(
	struct css_engine *engine,
	const struct dom_element *element,
	int pseudo)
{
	struct cascade_cached *cached;

	/* The element's next change is not one of the pseudo-element's (css_style_paint_only). */
	cached = NULL;
	if (engine->style_capacity != 0)
		cached = cascade_style_slot(engine, element);
	if (cached != NULL && cached->element == element)
		cached->pseudo_takes &= ~(1 << pseudo);

	/* What ran of it. */
	if (engine->motions != NULL)
		css_motions_forget_pseudo(engine->motions, element, pseudo);
}

/*
 * Applies the declarations of a text (a script animation's values for a pseudo-element) to a computed style, as
 * the last word of the cascade; the text's own parse errors drop the declaration they are in.
 */
int
css_engine_apply_text(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_style *parent,
	const char *text)
{
	struct css_declaration *declarations;
	struct wb_arena arena;
	struct wb_units units;
	size_t count;
	size_t index;
	int error;

	wb_units_init(&units);
	error = wb_utf8_to_units((const unsigned char *)text, strlen(text), &units);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}
	wb_arena_init(&arena, 0);
	declarations = NULL;
	count = 0;
	error = css_parse_declarations(engine->heap, &arena, units.data, units.length, &declarations, &count);
	if (error == 0) {
		for (index = 0; index < count; index++)
			cascade_apply(engine, style, parent, &declarations[index]);
		cascade_background_flush(engine, style);
		cascade_animation_flush(engine, style);
	}
	wb_arena_release(&arena);
	wb_units_release(&units);
	return error == ENOMEM ? error : 0;
}

/* Tells whether a space-separated list of types has one the active view transition has. */
static int
cascade_vt_type_matches(
	const struct css_engine *engine,
	const struct vm_string *list)
{
	uint16_t word[64];
	size_t length;
	size_t used;
	size_t index;
	int at;

	length = list->length;
	used = 0;
	for (index = 0; index <= length; index++) {
		if (index < length && vm_string_at(list, index) != ' ') {
			if (used < 64U)
				word[used++] = vm_string_at(list, index);
			continue;
		}
		if (used > 0) {
			for (at = 0; at < engine->vt_type_count; at++) {
				if (vm_string_equal_units(engine->vt_types[at], word, used))
					return 1;
			}
		}
		used = 0;
	}
	return 0;
}

/* Tells the engine whether a view transition is active and the types it has (the ones past eight are dropped). */
void
css_engine_set_view_transition(
	struct css_engine *engine,
	int active,
	const struct vm_string *const *types,
	int count)
{
	int index;

	engine->vt_active = active;
	engine->share_epoch++;
	engine->vt_type_count = 0;
	for (index = 0; index < count && index < 8; index++)
		engine->vt_types[engine->vt_type_count++] = types[index];
}

/*
 * Computes the style of a view transition pseudo-element of an element (the root): the rules for the pseudo-element
 * of that name (NULL for ::view-transition) whose classes the group has, and the style it inherits from.
 */
int
css_engine_compute_vt_pseudo(
	struct css_engine *engine,
	struct dom_element *element,
	int pseudo,
	const struct vm_string *name,
	const struct vm_string *classes,
	int siblings,
	float elapsed,
	const struct css_style *parent,
	struct css_style *style)
{
	uint16_t word[64];
	size_t length;
	size_t used;
	size_t index;
	int error;

	/* Only the thread that holds the lend computes styles (the engine's fields below are written before compute_pseudo asks it too). */
	assert(!cascade_compute_forbidden);

	/* The classes are the words of a list; the first four count. */
	engine->work.vt_name = name;
	engine->work.vt_siblings = siblings;
	engine->work.vt_class_count = 0;
	if (classes != NULL) {
		length = classes->length;
		used = 0;
		for (index = 0; index <= length; index++) {
			if (index < length && vm_string_at(classes, index) != ' ') {
				if (used < 64U)
					word[used++] = vm_string_at(classes, index);
				continue;
			}
			if (used > 0 && engine->work.vt_class_count < 4) {
				engine->work.vt_classes[engine->work.vt_class_count] = css_atom_from_units(engine->heap, word, used);
				if (engine->work.vt_classes[engine->work.vt_class_count] != NULL)
					engine->work.vt_class_count++;
			}
			used = 0;
		}
	}
	engine->work.vt_names = 1;
	engine->work.vt_elapsed = elapsed;
	error = css_engine_compute_pseudo(engine, element, pseudo, parent, style);
	engine->work.vt_names = 0;
	engine->work.vt_elapsed = -1.0f;
	return error;
}

/*
 * Computes the style of an element (or of its pseudo-element) from the
 * cascade, and then the color it paints with (cascade_paint_color), told
 * whether this cascade looked at a link's :link or :visited.  What a
 * computation this one is part of looked at is kept.
 */
static int
cascade_compute_painted(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *style,
	int pseudo)
{
	size_t container_uses;
	int container_missed;
	size_t flag_count;
	float root_font_size;
	float root_zoom;
	float root_line_px;
	int root_vertical;
	int root_moved;
	int animated;
	int outer;
	int looked;
	int error;

	/* What this cascade looks at, apart from what the computation around it looked at. */
	outer = engine->work.visited_looked;
	engine->work.visited_looked = 0;
	engine->work.anim_custom_count = 0;
	container_uses = engine->container_uses.count;
	container_missed = engine->container_missed;
	flag_count = engine->work.record != NULL ? engine->work.record->flag_count : 0U;
	root_font_size = engine->root_font_size;
	root_zoom = engine->root_zoom;
	root_line_px = engine->root_line_px;
	root_vertical = engine->root_vertical;
	root_moved = engine->root_moved;
	error = cascade_compute(engine, element, parent, style, pseudo);

	/*
	 * The custom properties the element's animations show now are known only after the cascade, which has taken the values the
	 * element's own list gave: it is computed again with them.  What the first computation noted of the containers and wrote of
	 * the root's values is put back, as the second notes and writes it again (so that a root whose values follow an animation is
	 * compared with the values it had before, not with the ones the first computation gave).
	 */
	animated = 0;
	if (error == 0 && engine->work.anim_custom_count > 0 &&
	    (engine->work.record == NULL || engine->work.record->stop == CSS_STOP_NONE)) {
		engine->container_uses.count = container_uses;
		engine->container_missed = container_missed;
		if (engine->work.record != NULL)
			engine->work.record->flag_count = flag_count;
		engine->root_font_size = root_font_size;
		engine->root_zoom = root_zoom;
		engine->root_line_px = root_line_px;
		engine->root_vertical = root_vertical;
		engine->root_moved = root_moved;
		engine->work.anim_custom_again = 1;
		error = cascade_compute(engine, element, parent, style, pseudo);
		engine->work.anim_custom_again = 0;
		animated = 1;
	}
	if (!animated)
		engine->work.anim_custom_count = 0;
	looked = engine->work.visited_looked;
	engine->work.visited_looked = outer | looked;

	/* overlay is the user agent's: auto in the top layer, none elsewhere (only a transition holds auto after the element left it). */
	if (error == 0)
		style->overlay = pseudo == CSS_PSEUDO_ELEMENT_NONE && element->popover_open != 0;

	/* One in the top layer is out of the flow: absolutely positioned unless it is fixed. */
	if (error == 0 && style->overlay != 0 && style->position != CSS_POSITION_FIXED)
		style->position = CSS_POSITION_ABSOLUTE;

	/* Inert below an inert element, and from an HTML element's own inert attribute. */
	if (error == 0)
		style->inert = (parent != NULL && parent->inert != 0) ||
		    (pseudo == CSS_PSEUDO_ELEMENT_NONE && element->ns == DOM_NS_HTML && dom_attribute_ascii(element, "inert") != NULL);

	/* The color it paints with, from the same custom properties of the animations as the style. */
	if (error == 0)
		error = cascade_paint_color(engine, element, parent, style, pseudo, looked);
	engine->work.anim_custom_count = 0;
	return error;
}

/*
 * Computes only the alternate color and restores all cascade bookkeeping; looked tells whether the ordinary cascade looked at a
 * link's :link or :visited.  The custom properties the element's animations show (anim_customs, kept by the caller) count as they
 * did in the ordinary cascade.
 */
static int
cascade_paint_color(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *style,
	int pseudo,
	int looked)
{
	struct css_style visited;
	struct css_style visited_parent;
	const struct css_style *alternate_parent;
	float root_font_size;
	float root_zoom;
	float root_line_px;
	size_t container_uses;
	int container_missed;
	int error;

	/* With no observed history the ordinary cascade paints unchanged. */
	style->paint_color = style->color;
	if (engine->visited_lookup == NULL)
		return 0;

	/* Nor can the alternate cascade give another color when it would match as the ordinary one did (no link's :link or :visited was looked at) from a parent that paints its own color. */
	if (!looked && (parent == NULL || parent->paint_color == parent->color))
		return 0;

	/* The alternate cascade reads the page's history: a lane reads what the walk that keeps the styles told it (visited_read), and gives the style up when it was told nothing. */
	if (engine->work.ahead && engine->work.visited_read == NULL) {
		cascade_stop(engine, CSS_STOP_VISITED);
		return 0;
	}

	/* Children inherit only the alternate color, not alternate dimensions or content. */
	alternate_parent = parent;
	if (parent != NULL) {
		visited_parent = *parent;
		visited_parent.color = parent->paint_color;
		alternate_parent = &visited_parent;
	}

	/* An alternate cascade is discarded except for color and cannot affect later layout. */
	root_font_size = engine->root_font_size;
	root_zoom = engine->root_zoom;
	root_line_px = engine->root_line_px;
	container_uses = engine->container_uses.count;
	container_missed = engine->container_missed;
	engine->work.visited_pass = 1;
	engine->work.anim_custom_again = engine->work.anim_custom_count > 0;
	error = cascade_compute(engine, element, alternate_parent, &visited, pseudo);
	engine->work.anim_custom_again = 0;
	engine->work.visited_pass = 0;
	engine->root_font_size = root_font_size;
	engine->root_zoom = root_zoom;
	engine->root_line_px = root_line_px;
	engine->container_uses.count = container_uses;
	engine->container_missed = container_missed;
	if (error != 0)
		return error;
	style->paint_color = visited.color;
	return 0;
}

/*
 * The font size of the parent a font size is measured from: the one the parent goes to (its transitions left out), or the one it
 * shows while the size the element shows is measured.  A style no commit follows (no record: a copy, a pseudo-element) runs no
 * transition of its own, so it always shows what its parent shows.
 */
static float
cascade_parent_font(
	const struct css_engine *engine,
	const struct css_style *parent)
{
	return engine->work.font_parent_shown || engine->work.record == NULL ? parent->font_size : parent->font_size_target;
}

/* The line height of a style in pixels (the lh unit): a number scales the font size, and normal is a little over one. */
static float
cascade_line_pixels(const struct css_style *style)
{
	if (style->line_height.unit == CSS_UNIT_PX)
		return style->line_height.value;
	if (style->line_height.unit == CSS_UNIT_NUMBER)
		return style->line_height.value * style->font_size;
	return style->font_size * 1.2f;
}

/*
 * The layer a declaration of the page is in, as revert-layer counts them: a later one is more, whatever the importance (the weights
 * of the important ones run the other way), and the style attribute's is above them all.
 */
static uint32_t
cascade_match_layer(
	const struct cascade_match *match)
{
	/* The style attribute. */
	if (match->specificity == 0xffffffffU)
		return CASCADE_LAYER_ATTRIBUTE;

	/* A rule's layer, the important ones' weights turned round. */
	if (match->rank == RANK_AUTHOR_IMPORTANT)
		return CASCADE_LAYER_UNLAYERED - match->layer;
	return match->layer;
}

/* Tells whether a declaration of the page is a revert or a revert-layer, whose value is that of a declaration below it. */
static int
cascade_reverts(
	const struct cascade_match *match)
{
	/* The user agent's sheet has none. */
	if (match->declaration->value.kind != CSS_VALUE_UNSET || match->declaration->value.keyword == 0)
		return 0;
	return match->rank == RANK_AUTHOR || match->rank == RANK_AUTHOR_IMPORTANT;
}

/* Tells whether a declaration is one a revert or a revert-layer goes down to: the user agent's, or for a revert-layer one of a layer below. */
static int
cascade_reverts_to(
	const struct cascade_match *match,
	const struct cascade_match *below)
{
	/* The user agent's is below all of the page's. */
	if (below->rank == RANK_USER_AGENT)
		return 1;
	if (match->declaration->value.keyword == 1)
		return 0;

	/* An inner tree's layers are below the outer one's. */
	if (below->scoped != match->scoped)
		return below->scoped;
	return cascade_match_layer(below) < cascade_match_layer(match);
}

/*
 * Links each match of a sorted list to the one before it that sets the same property, by its name or by the flow-relative one that
 * stands for it in the style's final flow.  cascade_reverted_linked then need not search the whole list for each declaration.
 */
static void
cascade_link_properties(
	const struct css_style *style,
	struct cascade_match *matches,
	size_t count)
{
	uint32_t last[CSS_PROP_COUNT];
	size_t index;
	int property;

	/* No property has been met yet. */
	memset(last, 0, sizeof(last));

	/* Links the matches in cascade order. */
	for (index = 0; index < count; index++) {
		/* Custom properties are not longhands of the list, and have no links. */
		matches[index].earlier = 0U;
		property = cascade_margin_property(matches[index].declaration->property, style->writing_mode, style->direction, style->writing_sideways);
		if (property < 0 || property >= CSS_PROP_COUNT)
			continue;

		/* The match met last for the property is the one before this. */
		matches[index].earlier = last[property];
		last[property] = (uint32_t)index + 1U;
	}
}

/* The match whose declaration is applied for a match, as cascade_reverted tells it, by the links of cascade_link_properties. */
static const struct cascade_match *
cascade_reverted_linked(
	const struct cascade_match *matches,
	size_t index)
{
	const struct cascade_match *match;
	uint32_t earlier;

	/* Nearly every declaration has a value of its own (a list with no other kind has no links). */
	match = &matches[index];
	if (!cascade_reverts(match))
		return match;

	/* Goes down the matches of the property, on from another revert-layer or revert that wins there. */
	for (earlier = match->earlier; earlier != 0U; earlier = matches[earlier - 1U].earlier) {
		if (!cascade_reverts_to(match, &matches[earlier - 1U]))
			continue;
		match = &matches[earlier - 1U];
		if (!cascade_reverts(match))
			return match;
	}

	/* Nothing below sets the property. */
	return match;
}

/*
 * The match whose declaration is applied for a match: itself, or for a revert or a revert-layer the winning one of those it goes
 * down to that set the same property, by its name or by the flow-relative one that stands for it.  With none there, the keyword is
 * left, which is applied as unset.  It searches the list, for the few properties computed before the matches are linked.
 */
static const struct cascade_match *
cascade_reverted(
	const struct css_style *style,
	const struct cascade_match *matches,
	size_t index)
{
	const struct cascade_match *match;
	int property;
	int other;

	/* Nearly every declaration has a value of its own. */
	match = &matches[index];
	if (!cascade_reverts(match))
		return match;

	/* Goes down the list, on from another revert-layer or revert that wins there. */
	property = cascade_margin_property(match->declaration->property, style->writing_mode, style->direction, style->writing_sideways);
	for (; index > 0; index--) {
		if (!cascade_reverts_to(match, &matches[index - 1U]))
			continue;

		/* The property it sets, which one that still waits for var() names apart. */
		other = matches[index - 1U].declaration->property;
		if (other == CSS_PROP_PENDING)
			other = matches[index - 1U].declaration->pending_property;
		other = cascade_margin_property(other, style->writing_mode, style->direction, style->writing_sideways);
		if (other != property)
			continue;

		/* Its value stands, unless it goes further down itself. */
		match = &matches[index - 1U];
		if (!cascade_reverts(match))
			return match;
	}

	/* Nothing below sets the property. */
	return match;
}

/*
 * Gives the value of a progress bar or a meter its size: its share of the bar along the text, and the bar's thickness.
 * They stand as a style attribute would, so that only an important declaration is before them.
 */
static void
cascade_gauge_size(
	const struct dom_element *element,
	struct css_style *style,
	const struct cascade_match *matches,
	size_t count)
{
	double share;
	float percent_width;
	float percent_height;
	int range;
	int property;
	size_t index;
	int keep_width;
	int keep_height;

	/* The share of the bar the value fills. */
	if (element->tag == DOM_TAG_PROGRESS)
		share = dom_progress_position(element);
	else
		share = dom_meter_position(element, &range);

	/* An indeterminate progress bar has none of its bar filled. */
	if (share < 0.0)
		share = 0.0;

	/* Notes the sizes an important declaration gives: those stand. */
	keep_width = 0;
	keep_height = 0;
	for (index = 0; index < count; index++) {
		if (matches[index].rank < RANK_AUTHOR_IMPORTANT)
			continue;
		property = cascade_margin_property(matches[index].declaration->property, style->writing_mode, style->direction, style->writing_sideways);
		if (property == CSS_PROP_WIDTH)
			keep_width = 1;
		else if (property == CSS_PROP_HEIGHT)
			keep_height = 1;
	}

	/* Along a horizontal line the share is the width and the whole the height; along a vertical one they change places. */
	if (style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
		percent_width = (float)(share * 100.0);
		percent_height = 100.0f;
	} else {
		percent_width = 100.0f;
		percent_height = (float)(share * 100.0);
	}

	/* Gives the width, unless an important declaration did. */
	if (!keep_width) {
		memset(&style->width, 0, sizeof(style->width));
		style->width.unit = CSS_UNIT_PERCENT;
		style->width.value = percent_width;
	}

	/* Gives the height, unless an important declaration did. */
	if (!keep_height) {
		memset(&style->height, 0, sizeof(style->height));
		style->height.unit = CSS_UNIT_PERCENT;
		style->height.value = percent_height;
	}
}

/*
 * Tells whether a property is one of the background's (but its repeat, which leaves a bar or a meter its look), the
 * borders', the corner radii's or the border image's.
 */
static int
cascade_decorates(
	int property)
{
	/* The borders' widths, styles and colors, which are together in the list. */
	if (property >= CSS_PROP_BORDER_TOP_WIDTH && property <= CSS_PROP_BORDER_LEFT_COLOR)
		return 1;

	/* The background's color. */
	if (property == CSS_PROP_BACKGROUND_COLOR)
		return 1;

	/* The background's image. */
	if (property == CSS_PROP_BACKGROUND_IMAGE)
		return 1;

	/* The rest of the background's, after its repeat in the list. */
	if (property >= CSS_PROP_BACKGROUND_ATTACHMENT && property <= CSS_PROP_BACKGROUND_SIZE_HEIGHT)
		return 1;

	/* The corner radii, the logical ones too. */
	if (property >= CSS_PROP_RADIUS_TOP_LEFT_X && property <= CSS_PROP_RADIUS_END_START_Y)
		return 1;

	/* The logical borders. */
	if (property >= CSS_PROP_BORDER_INLINE_START_WIDTH && property <= CSS_PROP_BORDER_BLOCK_END_COLOR)
		return 1;

	/* The border image's. */
	if (property >= CSS_PROP_BORDER_IMAGE_SOURCE && property <= CSS_PROP_BORDER_IMAGE_REPEAT)
		return 1;

	/* Reports any other property. */
	return 0;
}

/*
 * Tells whether the page's declarations that win give an element a background or a border: a property whose winner is
 * revert has none of them, and one whose winner is revert-layer has what the layers below give.  The list is in cascade
 * order, so it is read from the end, once.
 */
static int
cascade_author_decorates(
	const struct css_style *style,
	const struct cascade_match *matches,
	size_t count)
{
	uint32_t reverted[CSS_PROP_COUNT];
	const struct cascade_match *match;
	const struct css_value *value;
	uint32_t layer;
	size_t index;
	int property;
	int decorates;

	/* Reads the declarations from the one that wins over all. */
	memset(reverted, 0, sizeof(reverted));
	for (index = count; index > 0; index--) {
		/* Only the page's own declarations of a background or a border count. */
		match = &matches[index - 1U];
		if (match->rank != RANK_AUTHOR && match->rank != RANK_AUTHOR_IMPORTANT)
			continue;
		decorates = cascade_decorates(match->declaration->property);
		if (!decorates)
			continue;

		/* A flow-relative property is the physical one it stands for. */
		property = cascade_margin_property(match->declaration->property, style->writing_mode, style->direction, style->writing_sideways);

		/* One a revert or a revert-layer above it took away gives nothing. */
		layer = cascade_match_layer(match);
		if (reverted[property] == CASCADE_REVERTED_ALL || reverted[property] == layer)
			continue;

		/* A revert takes away all that are below it, and a revert-layer those of its layer. */
		value = &match->declaration->value;
		if (value->kind == CSS_VALUE_UNSET && value->keyword == 1) {
			reverted[property] = CASCADE_REVERTED_ALL;
			continue;
		}
		if (value->kind == CSS_VALUE_UNSET && value->keyword == 2) {
			reverted[property] = layer;
			continue;
		}

		/* Succeeded: the page gives the element this background or border. */
		return 1;
	}

	/* Reports that the page gives it none. */
	return 0;
}

/* Computes the style of an element, or of one of its pseudo-elements, in the cascade. */
static int
cascade_compute(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *style,
	int pseudo)
{
	struct css_transform_op pending;
	struct cascade_match *matches;
	const struct cascade_match *applied;
	struct wb_vector list;
	struct wb_arena scratch;
	unsigned char held[(CSS_PROP_COUNT + 7) / 8 <= CSS_STYLE_HELD_BYTES ? (CSS_PROP_COUNT + 7) / 8 : -1];
	int any_held;
	int reverts;
	int inside;
	int decorates;
	int key;
	const struct css_declaration *font_size;
	const struct css_declaration *font_family;
	const struct css_declaration *line_height;
	const struct css_custom *inherited_customs;
	struct vm_string *language;
	float font_base;
	float font_shown;
	float font_target;
	float font_start;
	int font_keyword;
	int font_compared;
	float root_font;
	float root_zoom;
	float root_line;
	float root_line_had;
	uint64_t mark;
	uint64_t now;
	size_t index;
	int is_root;
	int error;
	int side;
	int kind;
	int shadow;

	/* The whole cascade and its parts are timed when the engine was told where to add the times. */
	mark = cascade_clock(engine);

	/* The element whose container-relative units are resolved. */
	engine->work.current = element;

	/* Starts from the initial values, with the inherited ones from the parent. */
	css_initial_style(style);
	engine->work.bg_pending = 0;
	engine->work.anim_pending = 0;

	/* A view transition group begins with the UA's transform, which the author's rules may replace. */
	if (pseudo == CSS_PSEUDO_ELEMENT_VT_GROUP && engine->work.vt_names) {
		memset(&pending, 0, sizeof(pending));
		pending.kind = CSS_TRANSFORM_TRANSLATE;
		pending.length[0].unit = CSS_UNIT_PX;
		pending.length[0].value = CSS_VT_TRANSLATE_PENDING;
		pending.length[1] = pending.length[0];
		if (cascade_intern_transforms(engine, &pending, 1, &style->transform_ops) == 0) {
			style->transform_op_count = 1;
			style->transform_set = 1;
		}
	}

	/* Notes whether the element is a box inside a progress bar or a meter. */
	inside = 0;
	if (pseudo != CSS_PSEUDO_ELEMENT_NONE && ((1 << pseudo) & (CASCADE_PSEUDO_PROGRESS | CASCADE_PSEUDO_METER)) != 0)
		inside = 1;

	/* Such a box has the look of the bar it is in, which the user agent's selectors ask about (:-internal-native-look). */
	if (inside && parent != NULL)
		style->native_look = parent->native_look;
	engine->work.native_look = style->native_look;

	/* The user agent makes a slider's thumb and track border boxes. */
	if (pseudo == CSS_PSEUDO_ELEMENT_SLIDER_THUMB || pseudo == CSS_PSEUDO_ELEMENT_SLIDER_TRACK)
		style->box_sizing = CSS_BOX_SIZING_BORDER;
	if (parent != NULL) {
		style->color = parent->color;
		style->color_target = parent->color_target;
		style->paint_color = parent->paint_color;
		style->fill_color = parent->fill_color;
		style->fill_kind = parent->fill_kind;
		style->stroke_color = parent->stroke_color;
		style->stroke_kind = parent->stroke_kind;
		style->fill_url = parent->fill_url;
		style->stroke_url = parent->stroke_url;
		style->fill_url_fallback = parent->fill_url_fallback;
		style->stroke_url_fallback = parent->stroke_url_fallback;
		style->fill_opacity = parent->fill_opacity;
		style->stroke_opacity = parent->stroke_opacity;
		style->stroke_width = parent->stroke_width;
		style->stroke_miterlimit = parent->stroke_miterlimit;
		style->svg_target = parent->svg_target;
		style->stroke_linecap = parent->stroke_linecap;
		style->stroke_linejoin = parent->stroke_linejoin;
		style->fill_rule = parent->fill_rule;
		style->text_anchor = parent->text_anchor;
		style->dominant_baseline = parent->dominant_baseline;
		/* A pseudo-element runs no transition of its own: it shows the size of what its element shows. */
		style->font_size = pseudo == CSS_PSEUDO_ELEMENT_NONE ? cascade_parent_font(engine, parent) : parent->font_size;
		style->font_size_keyword = parent->font_size_keyword;
		style->font_weight = parent->font_weight;
		style->font_italic = parent->font_italic;
		style->font_style = parent->font_style;
		style->font_oblique = parent->font_oblique;
		style->generic_family = parent->generic_family;
		memcpy(style->families, parent->families, sizeof(style->families));
		style->family_count = parent->family_count;
		style->family_generics = parent->family_generics;
		style->language = parent->language;
		style->line_height = parent->line_height;
		style->text_align = parent->text_align;
		style->text_indent = parent->text_indent;
		style->letter_spacing = parent->letter_spacing;
		style->word_spacing = parent->word_spacing;
		style->text_target = parent->text_target;
		style->tab_size = parent->tab_size;
		style->direction = parent->direction;
		style->writing_mode = parent->writing_mode;
		style->writing_sideways = parent->writing_sideways;
		style->text_orientation = parent->text_orientation;
		style->border_spacing[0] = parent->border_spacing[0];
		style->border_spacing[1] = parent->border_spacing[1];
		style->border_collapse = parent->border_collapse;
		style->caption_side = parent->caption_side;
		style->ruby_position = parent->ruby_position;
		style->ruby_align = parent->ruby_align;
		style->ruby_overhang = parent->ruby_overhang;
		style->white_space = parent->white_space;
		style->text_transform = parent->text_transform;
		style->word_break = parent->word_break;
		style->overflow_wrap = parent->overflow_wrap;
		style->cursor = parent->cursor;
		style->pointer_events = parent->pointer_events;
		style->image_rendering = parent->image_rendering;
		style->color_scheme = parent->color_scheme;
		style->orphans = parent->orphans;
		style->widows = parent->widows;
		style->orphans_target = parent->orphans_target;
		style->widows_target = parent->widows_target;
		style->visibility = parent->visibility;
		style->list_style = parent->list_style;
		style->list_style_inside = parent->list_style_inside;
		style->quotes = parent->quotes;
		style->text_decoration_skip_ink = parent->text_decoration_skip_ink;
		style->text_underline_offset = parent->text_underline_offset;
		style->text_stroke_width = parent->text_stroke_width;
		style->text_fill_color = parent->text_fill_color;
		style->text_fill_set = parent->text_fill_set;
		style->text_stroke_color = parent->text_stroke_color;
		style->text_stroke_set = parent->text_stroke_set;
		style->accent_color = parent->accent_color;
		style->accent_set = parent->accent_set;
		memcpy(style->text_shadows, parent->text_shadows, sizeof(style->text_shadows));
		style->text_shadow_count = parent->text_shadow_count;
		style->custom = parent->custom;
	}

	/* The language of the text: the element's own declaration, else its parent's. */
	if (element != NULL) {
		language = cascade_language_declared(element);
		if (language != NULL)
			style->language = cascade_language_kind(language);
	}

	/* Gathers the declarations that apply, in cascade order, noting the pseudo-elements some rule gives the element. */
	wb_vector_init(&list, sizeof(struct cascade_match));
	wb_arena_init(&scratch, 0);
	engine->work.pseudo_wanted = pseudo;
	engine->work.pseudo_seen = 0;
	engine->work.pseudo_rules_seen = 0U;
	error = cascade_collect(engine, element, &list, &scratch);
	if (engine->work.times != NULL) {
		now = cascade_clock(engine);
		engine->work.times->collect_ns += now - mark;
		engine->work.times->cascades++;
		engine->work.times->matches += list.count;
		mark = now;
	}
	engine->work.pseudo_wanted = CSS_PSEUDO_ELEMENT_NONE;
	if (pseudo == CSS_PSEUDO_ELEMENT_NONE) {
		style->pseudo_elements = engine->work.pseudo_seen;
		style->pseudo_rules = engine->work.pseudo_rules_seen;
	}
	if (error != 0) {
		wb_vector_release(&list);
		wb_arena_release(&scratch);
		return error;
	}

	/* Sorts them into cascade order (an empty list has no storage to sort). */
	matches = list.items;
	if (list.count > 1)
		qsort(matches, list.count, sizeof(*matches), cascade_compare);
	if (engine->work.times != NULL) {
		now = cascade_clock(engine);
		engine->work.times->sort_ns += now - mark;
		mark = now;
	}

	/* The zoom: the winning declaration's factor, and the product with the ancestors'. */
	engine->work.zoom_rel = 1.0f;
	for (index = 0; index < list.count; index++) {
		if (matches[index].declaration->property == CSS_PROP_ZOOM &&
		    matches[index].declaration->value.kind != CSS_VALUE_INHERIT && matches[index].declaration->value.number > 0.0f)
			engine->work.zoom_rel = matches[index].declaration->value.number;
	}
	engine->work.zoom_eff = (parent != NULL ? parent->zoom_eff : engine->base_zoom) * engine->work.zoom_rel;
	style->zoom_eff = engine->work.zoom_eff;
	style->zoom_base = engine->base_zoom;

	/* The initial medium widths of the borders and the outline are lengths too: they scale with the zoom. */
	if (style->zoom_eff != 1.0f) {
		for (side = 0; side < 4; side++) {
			style->border_width[side] = 3.0f * style->zoom_eff;
			style->border_width_cascaded[side] = style->border_width[side];
		}
		style->outline_width = 3.0f * style->zoom_eff;
		style->outline_width_cascaded = style->outline_width;
		style->column_rule_width = 3.0f * style->zoom_eff;
	}
	if ((engine->work.zoom_rel != 1.0f || engine->base_zoom != 1.0f) && parent == NULL)
		style->font_size *= engine->work.zoom_rel * engine->base_zoom;
	if (engine->work.zoom_rel != 1.0f && parent != NULL) {
		/* What the element inherits is in the parent's zoom: it is scaled to its own. */
		style->font_size *= engine->work.zoom_rel;
		if (style->line_height.unit == CSS_UNIT_PX)
			style->line_height.value *= engine->work.zoom_rel;
		if (style->text_indent.unit == CSS_UNIT_PX)
			style->text_indent.value *= engine->work.zoom_rel;
		if (style->letter_spacing.unit == CSS_UNIT_PX)
			style->letter_spacing.value *= engine->work.zoom_rel;
		if (style->word_spacing.unit == CSS_UNIT_PX)
			style->word_spacing.value *= engine->work.zoom_rel;
		if (style->text_underline_offset.unit == CSS_UNIT_PX)
			style->text_underline_offset.value *= engine->work.zoom_rel;
		if (style->text_target.line_height.unit == CSS_UNIT_PX)
			style->text_target.line_height.value *= engine->work.zoom_rel;
		if (style->text_target.text_indent.unit == CSS_UNIT_PX)
			style->text_target.text_indent.value *= engine->work.zoom_rel;
		if (style->text_target.letter_spacing.unit == CSS_UNIT_PX)
			style->text_target.letter_spacing.value *= engine->work.zoom_rel;
		if (style->text_target.word_spacing.unit == CSS_UNIT_PX)
			style->text_target.word_spacing.value *= engine->work.zoom_rel;
		if (style->tab_size.unit == CSS_UNIT_PX)
			style->tab_size.value *= engine->work.zoom_rel;
		style->border_spacing[0] *= engine->work.zoom_rel;
		style->border_spacing[1] *= engine->work.zoom_rel;
		for (shadow = 0; shadow < style->text_shadow_count; shadow++) {
			style->text_shadows[shadow].x *= engine->work.zoom_rel;
			style->text_shadows[shadow].y *= engine->work.zoom_rel;
			style->text_shadows[shadow].blur *= engine->work.zoom_rel;
		}
	}

	engine->work.line_px = cascade_line_pixels(style);

	/* The element's custom properties, then the declarations that wait for them. */
	inherited_customs = style->custom;
	error = cascade_customs(engine, style, matches, list.count);
	if (error == 0)
		error = cascade_color_scheme_early(engine, style, parent, matches, list.count, &scratch);
	if (error == 0)
		error = cascade_resolve_pending(engine, style, &list, &scratch);
	if (engine->work.times != NULL) {
		now = cascade_clock(engine);
		engine->work.times->custom_ns += now - mark;
		mark = now;
	}
	if (error != 0) {
		wb_vector_release(&list);
		wb_arena_release(&scratch);
		return error;
	}

	/* The list may have been rebuilt. */
	matches = list.items;

	/*
	 * The font size and family come first: the other lengths in em depend on
	 * the size, and the monospace family rescales a size on the keyword scale.
	 * The line height follows them: the lengths in lh and rlh depend on it.
	 */
	font_size = NULL;
	font_family = NULL;
	line_height = NULL;
	font_compared = 0;
	for (index = 0; index < list.count; index++) {
		if (matches[index].declaration->property == CSS_PROP_TRANSITION_DURATION ||
		    matches[index].declaration->property == CSS_PROP_TRANSITION_DELAY)
			font_compared = 1;
		if (matches[index].declaration->property == CSS_PROP_FONT_SIZE)
			font_size = cascade_reverted(style, matches, index)->declaration;
		if (matches[index].declaration->property == CSS_PROP_FONT_FAMILY)
			font_family = cascade_reverted(style, matches, index)->declaration;
		if (matches[index].declaration->property == CSS_PROP_LINE_HEIGHT)
			line_height = cascade_reverted(style, matches, index)->declaration;
	}

	/*
	 * While the parent shows another font size than the one it goes to (a transition of its runs), the size the element shows is
	 * measured from the one the parent shows, by the same declarations (the family applied twice is the same).
	 */
	font_shown = 0.0f;
	if (pseudo == CSS_PSEUDO_ELEMENT_NONE && !engine->work.visited_pass && engine->work.record != NULL && parent != NULL &&
	    parent->font_size != parent->font_size_target) {
		font_target = style->font_size;
		font_keyword = style->font_size_keyword;
		style->font_size = engine->work.zoom_rel != 1.0f ? parent->font_size * engine->work.zoom_rel : parent->font_size;
		engine->work.font_parent_shown = 1;
		if (font_size != NULL)
			cascade_apply(engine, style, parent, font_size);
		if (font_family != NULL)
			cascade_apply(engine, style, parent, font_family);
		cascade_monospace_size(style, parent, font_size);
		engine->work.font_parent_shown = 0;
		font_shown = style->font_size;
		style->font_size = font_target;
		style->font_size_keyword = font_keyword;
	}

	/* Applies the winning font size (a pseudo-element's measured from the size its element shows). */
	engine->work.font_parent_shown = pseudo != CSS_PSEUDO_ELEMENT_NONE;
	if (font_size != NULL)
		cascade_apply(engine, style, parent, font_size);
	engine->work.font_parent_shown = 0;

	/* Applies the winning font family. */
	if (font_family != NULL)
		cascade_apply(engine, style, parent, font_family);

	/* Rescales a keyword-scale size for a change to or from the monospace family. */
	cascade_monospace_size(style, parent, font_size);

	/*
	 * The size the other lengths are measured from: the one the element shows when the cascade is made again for it (the
	 * animations then start from the cascade's own size, put back below).
	 */
	font_base = style->font_size;
	if (pseudo == CSS_PSEUDO_ELEMENT_NONE && !engine->work.visited_pass && engine->work.record != NULL) {
		engine->work.record->em_size = style->font_size;
		engine->work.record->font_inherited = font_shown;
		engine->work.record->font_animated = 0.0f;
	}
	if (engine->work.font_forced && pseudo == CSS_PSEUDO_ELEMENT_NONE)
		style->font_size = engine->work.font_shown;

	/*
	 * An element that declares no transition compares no value of its own with the size it goes to, so its other lengths are
	 * measured from the size it shows at once, and the commit that shows that size need not make the cascade again.
	 */
	if (font_shown > 0.0f && !font_compared && !engine->work.font_forced && !cascade_animation_suppressed && engine->motions != NULL) {
		engine->work.record->em_size = font_shown;
		style->font_size = font_shown;
	}

	/*
	 * The root's own lengths in rem and rlh are measured from that size and its line height too: the engine takes them, and the
	 * root's zoom, before the other declarations.  What it had is compared below (and kept for a cascade made again with the
	 * size the root shows).
	 */
	is_root = pseudo == CSS_PSEUDO_ELEMENT_NONE && element->node.parent != NULL && element->node.parent->type == DOM_DOCUMENT;
	root_font = engine->root_font_size;
	root_zoom = engine->root_zoom;
	root_line_had = engine->root_line_px;
	if (is_root && !engine->work.ahead) {
		if (!engine->work.font_forced && !engine->work.visited_pass) {
			engine->work.root_kept = element;
			engine->work.root_kept_font = root_font;
			engine->work.root_kept_zoom = root_zoom;
			engine->work.root_kept_line = engine->root_line_px;
			engine->work.root_kept_moved = engine->root_moved;
		}
		engine->root_font_size = style->font_size;
		engine->root_zoom = style->zoom_eff;
	}

	/*
	 * Applies the winning line height (a length in lh there is the parent's line height, in rem the root's size), then measures
	 * the element's own line height, which the other lengths in lh are, wherever they are declared.
	 */
	if (line_height != NULL)
		cascade_apply(engine, style, parent, line_height);
	engine->work.line_px = cascade_line_pixels(style);
	if (is_root && !engine->work.ahead)
		engine->root_line_px = engine->work.line_px;

	/* The registered custom properties the element gives a value take their computed values, now that its font size is known. */
	error = cascade_customs_computed(engine, style, inherited_customs);
	if (error != 0) {
		wb_vector_release(&list);
		wb_arena_release(&scratch);
		return error;
	}

	/*
	 * The final inherited flow determines which physical edge every logical margin uses.  The user agent's sheet sets it only for
	 * the dir attribute, which other browsers take as the page's hint: a revert passes it by, and a revert-layer does not.
	 */
	for (index = 0; index < list.count; index++) {
		if (matches[index].declaration->property != CSS_PROP_WRITING_MODE &&
		    matches[index].declaration->property != CSS_PROP_DIRECTION)
			continue;
		applied = &matches[index];
		if (applied->declaration->value.keyword != 1)
			applied = cascade_reverted(style, matches, index);
		cascade_apply(engine, style, parent, applied->declaration);
	}

	/* An animation does not move a property an !important declaration sets (those come after the animations in the cascade). */
	memset(held, 0, sizeof(held));
	any_held = 0;
	reverts = 0;
	for (index = 0; index < list.count; index++) {
		/* Notes whether some declaration takes the value of another below it. */
		if (cascade_reverts(&matches[index]))
			reverts = 1;

		/* Notes the property an !important declaration holds. */
		key = cascade_animation_held_key(style, matches[index].declaration->property);
		if (!matches[index].declaration->important || key < 0)
			continue;
		held[key / 8] |= (unsigned char)(1U << (key % 8));
		any_held = 1;
	}

	/* The declarations of a property are linked for those that go down to one below. */
	if (reverts)
		cascade_link_properties(style, matches, list.count);

	/* Then every other declaration in order, the later winning. */
	for (index = 0; index < list.count; index++) {
		if (matches[index].declaration->property == CSS_PROP_FONT_SIZE)
			continue;
		if (matches[index].declaration->property == CSS_PROP_FONT_FAMILY)
			continue;
		if (matches[index].declaration->property == CSS_PROP_LINE_HEIGHT)
			continue;
		if (matches[index].declaration->property == CSS_PROP_WRITING_MODE ||
		    matches[index].declaration->property == CSS_PROP_DIRECTION)
			continue;
		applied = cascade_reverted_linked(matches, index);
		engine->work.apply_tree = applied->tree;
		cascade_apply(engine, style, parent, applied->declaration);
		engine->work.apply_tree = NULL;

		/* View transition names and classes belong to the tree they are declared in: a shadow tree's are not the document's. */
		if (applied->scoped && applied->declaration->property == CSS_PROP_VIEW_TRANSITION_NAME)
			style->view_transition_name = NULL;
		if (applied->scoped && applied->declaration->property == CSS_PROP_VIEW_TRANSITION_CLASS)
			style->view_transition_class = NULL;
	}

	/* The style keeps the background layers the declarations made. */
	cascade_background_flush(engine, style);
	cascade_animation_flush(engine, style);
	if (engine->work.times != NULL) {
		now = cascade_clock(engine);
		engine->work.times->apply_ns += now - mark;
		mark = now;
	}

	/* A progress bar or a meter keeps the theme's look unless the page turns it off, or gives it a background or a border. */
	if (pseudo == CSS_PSEUDO_ELEMENT_NONE && element->ns == DOM_NS_HTML &&
	    (element->tag == DOM_TAG_PROGRESS || element->tag == DOM_TAG_METER)) {
		/* Takes the theme's look away from one whose appearance is none. */
		style->native_look = 0;
		if (style->appearance != CSS_APPEARANCE_NONE)
			style->native_look = 1;

		/* And from one the page's sheets give a background or a border. */
		if (style->native_look) {
			decorates = cascade_author_decorates(style, matches, list.count);
			if (decorates)
				style->native_look = 0;
		}
	}

	/* The value of a progress bar or a meter is as long as its share of the bar. */
	if (((1 << pseudo) & CASCADE_PSEUDO_VALUE) != 0)
		cascade_gauge_size(element, style, matches, list.count);

	/* The lists are no longer needed. */
	wb_vector_release(&list);
	wb_arena_release(&scratch);

	/* A side of no style (none or hidden) has no width, but inherit passes on the cascaded one. */
	for (side = 0; side < 4; side++) {
		style->border_width_cascaded[side] = style->border_width[side];
		if (style->border_style[side] == CSS_BORDER_NONE || style->border_style[side] == CSS_BORDER_HIDDEN)
			style->border_width[side] = 0;
	}

	/* An outline of no style has no width, but inherit passes on the cascaded one. */
	style->outline_width_cascaded = style->outline_width;
	if (style->outline_style == CSS_BORDER_NONE)
		style->outline_width = 0;

	/* The fallbacks of anchor positioning with their @position-try rules applied. */
	cascade_try_styles(engine, style, parent);

	/* The opacity and filters an @keyframes animation gives; the style keeps which properties the animations leave. */
	memcpy(style->animation_held, held, sizeof(held));
	engine->work.animation_held = any_held ? held : NULL;

	/*
	 * The animations start from the size the element shows without them (when the cascade is made again, the one the motions left)
	 * and measure their lengths in font-relative units from the size they give; a size of theirs is measured from the one the
	 * parent shows.
	 */
	font_start = font_shown > 0.0f ? font_shown : font_base;
	if (engine->work.font_forced && pseudo == CSS_PSEUDO_ELEMENT_NONE)
		font_start = engine->work.font_start;
	style->font_size = font_start;
	engine->work.font_parent_shown = pseudo != CSS_PSEUDO_ELEMENT_NONE || (parent != NULL && parent->font_size != parent->font_size_target);
	cascade_animation(engine, element, style, parent, pseudo);
	engine->work.font_parent_shown = 0;
	engine->work.animation_held = NULL;

	/*
	 * A size an animation gives is the one shown and the one the transitions compare (it follows the size the parent shows); without
	 * one, those are the cascade's.
	 */
	if (style->font_size == font_start)
		style->font_size = font_base;
	else if (pseudo == CSS_PSEUDO_ELEMENT_NONE && !engine->work.visited_pass && engine->work.record != NULL) {
		engine->work.record->font_inherited = 0.0f;
		engine->work.record->font_animated = font_start;
	}
	style->font_size_target = style->font_size;

	/* A checkbox or a radio button the theme draws has neither padding nor a border: the theme's box is its border box (so no animation gives it a border). */
	if (pseudo == CSS_PSEUDO_ELEMENT_NONE && style->appearance != CSS_APPEARANCE_NONE) {
		kind = dom_control_kind(element);
		if (kind == DOM_CONTROL_CHECKBOX || kind == DOM_CONTROL_RADIO) {
			for (side = 0; side < 4; side++) {
				memset(&style->padding[side], 0, sizeof(style->padding[side]));
				style->padding[side].unit = CSS_UNIT_PX;
				style->border_style[side] = CSS_BORDER_NONE;
				style->border_width[side] = 0;
			}
		}
	}

	/* currentcolor becomes the color, the one the animations left: in the border colors, the background color and the outline's color. */
	style->current_colors = 0U;
	for (side = 0; side < 4; side++) {
		if (style->border_color[side] == CSS_CURRENT_COLOR) {
			style->border_color[side] = style->color;
			style->current_colors |= 1U << side;
		}
	}
	if (style->background_color == CSS_CURRENT_COLOR) {
		style->background_color = style->color;
		style->current_colors |= 1U << 4;
	}
	if (style->outline_color == CSS_CURRENT_COLOR) {
		style->outline_color = style->color;
		style->current_colors |= 1U << 5;
	}
	if (style->column_rule_color == CSS_CURRENT_COLOR) {
		style->column_rule_color = style->color;
		style->current_colors |= 1U << 9;
	}

	/* And in a gradient stop's color and a filter primitive's flood and lighting colors. */
	if (style->stop_color == CSS_CURRENT_COLOR) {
		style->stop_color = style->color;
		style->current_colors |= 1U << 6;
	}
	if (style->flood_color == CSS_CURRENT_COLOR) {
		style->flood_color = style->color;
		style->current_colors |= 1U << 7;
	}
	if (style->lighting_color == CSS_CURRENT_COLOR) {
		style->lighting_color = style->color;
		style->current_colors |= 1U << 8;
	}

	/* And in the stops of the gradients of the background, the mask, the border image and shape-outside. */
	cascade_gradients_color(engine, style);

	/*
	 * And in the drop shadows of the filters and in the box shadows' colors.  The text shadows keep it (they are
	 * inherited, and each element's text resolves it against its own color where it is used).
	 */
	cascade_effects_color(engine, style);

	/* The writing mode of a table's row groups, rows and columns is the table's (and so is their direction in a vertical table, whose columns the table orders). */
	if (parent != NULL && (style->display == CSS_DISPLAY_TABLE_ROW || style->display == CSS_DISPLAY_TABLE_ROW_GROUP ||
	    style->display == CSS_DISPLAY_TABLE_COLUMN)) {
		style->writing_mode = parent->writing_mode;
		style->writing_sideways = parent->writing_sideways;
		if (parent->writing_mode != CSS_WRITING_HORIZONTAL_TB)
			style->direction = parent->direction;
	}

	/* An inline box whose writing mode differs from its parent's is an inline block. */
	if (parent != NULL && pseudo == CSS_PSEUDO_ELEMENT_NONE && style->display == CSS_DISPLAY_INLINE &&
	    (style->writing_mode != parent->writing_mode || style->writing_sideways != parent->writing_sideways))
		style->display = CSS_DISPLAY_INLINE_BLOCK;

	/* What is in a ruby, or in its annotation, in the flow is on its line: a block-level box there is the inline-level one of its kind. */
	if (parent != NULL && parent->ruby != CSS_RUBY_NONE && style->float_side == CSS_FLOAT_NONE &&
	    style->position != CSS_POSITION_ABSOLUTE && style->position != CSS_POSITION_FIXED)
		cascade_inlinify(style);

	/* A progress bar or a meter that would be an inline box is an inline block (unless its appearance is none), and one with no box of its own is not shown. */
	if (pseudo == CSS_PSEUDO_ELEMENT_NONE && element->ns == DOM_NS_HTML &&
	    (element->tag == DOM_TAG_PROGRESS || element->tag == DOM_TAG_METER)) {
		if (style->display == CSS_DISPLAY_INLINE && style->appearance != CSS_APPEARANCE_NONE)
			style->display = CSS_DISPLAY_INLINE_BLOCK;
		else if (style->display == CSS_DISPLAY_CONTENTS)
			style->display = CSS_DISPLAY_NONE;
	}

	/* A horizontal cell of a vertical table is not laid out in a flow of its own (the table lays its cells out in its own). */
	if (parent != NULL && style->display == CSS_DISPLAY_TABLE_CELL && style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
	    parent->writing_mode != CSS_WRITING_HORIZONTAL_TB) {
		style->writing_mode = parent->writing_mode;
		style->writing_sideways = parent->writing_sideways;
	}

	/*
	 * The lines of text decoration its text draws: its own, and those its
	 * parent carries on to it, which do not reach into a float, a box out of
	 * the flow or an atomic inline.  An element without a box of its own
	 * (display: contents) draws none of its own, only its parent's.
	 */
	if (parent != NULL) {
		if (style->display == CSS_DISPLAY_CONTENTS)
			style->underline = parent->underline;
		else if (!cascade_decoration_stops(element, style, parent, pseudo))
			style->underline |= parent->underline;
	}

	/* An element without a box forgets the position option that last fit. */
	if (pseudo == CSS_PSEUDO_ELEMENT_NONE && style->display == CSS_DISPLAY_NONE) {
		if (engine->work.ahead) {
			/* A lane leaves it to the commit. */
			if (engine->work.record != NULL)
				engine->work.record->anchor_clear = 1;
		} else {
			((struct dom_element *)element)->anchor_last = 0;
		}
	}

	/* The root's font size is what rem measures (its pseudo-elements do not change it). */
	if (is_root && engine->work.ahead) {
		/* The root's values are the engine's: a lane gives the style up before it writes them. */
		cascade_stop(engine, CSS_STOP_ROOT);
		is_root = 0;
	}
	if (is_root) {
		/*
		 * The size the root shows: the one the cascade is made again with (which a transition gives), else the style's
		 * (which an animation gives).  A line height of a number or normal is measured from it.
		 */
		font_base = style->font_size;
		if (engine->work.font_forced)
			style->font_size = engine->work.font_shown;
		root_line = cascade_line_pixels(style);

		/*
		 * A new font size, zoom or line height of the root makes what the other elements kept stale (root_moved).  A
		 * value of the root kept below for the units of other elements, and not inherited, must be compared here too.
		 */
		if (root_font != style->font_size)
			engine->root_moved = 1;
		else if (root_zoom != style->zoom_eff)
			engine->root_moved = 1;
		else if (root_line_had != root_line)
			engine->root_moved = 1;

		/* What the others were given was measured from the root's values: a root computed again, whatever its values, ends it. */
		engine->share_epoch++;

		/* Keeps the root's values that the units of the other elements are measured from. */
		engine->root_font_size = style->font_size;
		engine->root_zoom = style->zoom_eff;
		engine->root_line_px = root_line;
		engine->root_vertical = style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
		style->font_size = font_base;
	}
	if (engine->work.times != NULL) {
		now = cascade_clock(engine);
		engine->work.times->tail_ns += now - mark;
	}

	/* Succeeded: the style is computed. */
	return 0;
}

/* Turns a block-level display into the inline-level one of its kind (CSS Display 3; the parts of a table stay as they are). */
static void
cascade_inlinify(
	struct css_style *style)
{
	/* Each block-level kind has its inline-level one; the rest are left. */
	switch (style->display) {
	case CSS_DISPLAY_BLOCK:
		/* A block that is a ruby container becomes an inline one, any other block an inline block. */
		style->display = CSS_DISPLAY_INLINE_BLOCK;
		if (style->ruby == CSS_RUBY_CONTAINER)
			style->display = CSS_DISPLAY_INLINE;
		style->display_root = 0;
		break;
	case CSS_DISPLAY_LIST_ITEM:
		style->display = CSS_DISPLAY_INLINE_BLOCK;
		style->display_root = 0;
		break;
	case CSS_DISPLAY_TABLE:
		style->display = CSS_DISPLAY_INLINE_TABLE;
		break;
	case CSS_DISPLAY_FLEX:
		style->display = CSS_DISPLAY_INLINE_FLEX;
		break;
	case CSS_DISPLAY_GRID:
		style->display = CSS_DISPLAY_INLINE_GRID;
		break;
	default:
		break;
	}
}

/*
 * Tells whether the text decoration of its parent stops at an element: one
 * that floats or is out of the flow, a ruby's annotation, or an atomic
 * inline (an inline block, table, flex or grid container, or a button laid
 * out as an inline block), unless a flex or grid container makes it a block
 * item.
 */
static int
cascade_decoration_stops(
	const struct dom_element *element,
	const struct css_style *style,
	const struct css_style *parent,
	int pseudo)
{
	int atomic;

	/* A float or a box out of the flow. */
	if (style->float_side != CSS_FLOAT_NONE)
		return 1;
	if (style->position == CSS_POSITION_ABSOLUTE || style->position == CSS_POSITION_FIXED)
		return 1;

	/* A ruby's annotation: the decoration is its base's. */
	if (style->ruby == CSS_RUBY_TEXT && parent->ruby == CSS_RUBY_CONTAINER)
		return 1;

	/* An atomic inline. */
	atomic = style->display == CSS_DISPLAY_INLINE_BLOCK || style->display == CSS_DISPLAY_INLINE_TABLE ||
	    style->display == CSS_DISPLAY_INLINE_FLEX || style->display == CSS_DISPLAY_INLINE_GRID;
	if (pseudo == CSS_PSEUDO_ELEMENT_NONE && element != NULL && element->ns == DOM_NS_HTML && element->tag == DOM_TAG_BUTTON &&
	    style->display == CSS_DISPLAY_INLINE)
		atomic = 1;
	if (!atomic)
		return 0;

	/* An item of a flex or grid container is a block whatever its display. */
	if (parent->display == CSS_DISPLAY_FLEX || parent->display == CSS_DISPLAY_INLINE_FLEX ||
	    parent->display == CSS_DISPLAY_GRID || parent->display == CSS_DISPLAY_INLINE_GRID)
		return 0;
	return 1;
}

/*
 * Starts matching a script's selector lists (querySelector and the like) with an engine that outlives one styling.  The class
 * attributes split before are forgotten: a class a list names became an
 * atom only when the list was parsed, and a split made before would not
 * have it.
 */
void
css_engine_query_begin(
	struct css_engine *engine)
{
	/* No class attribute is split any more, and :scope is the root element until a query names its element. */
	if (engine->home->class_table != NULL)
		memset(engine->home->class_table, 0, engine->home->class_capacity * sizeof(*engine->home->class_table));
	engine->home->class_count = 0;
	engine->home->class_atoms.count = 0;
	wb_buffer_clear(&engine->home->class_text);
	engine->work.scope_root = NULL;
}

/*
 * Makes :scope stand for the element a query is made on (matches(),
 * closest(), an element's querySelector()), NULL for the root element.
 */
void
css_engine_query_scope(
	struct css_engine *engine,
	struct dom_element *element)
{
	/* The scoping element of the following matches. */
	engine->work.scope_root = element;
}

/*
 * Tells whether an element matches any selector of a script's list (the
 * element itself: a selector of a pseudo-element matches nothing).
 */
int
css_engine_query_matches(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_query *query)
{
	const struct css_selector *selector;
	size_t index;
	int matches;

	/* Each selector of the list, until one matches (what it asks of places makes no style). */
	engine->work.children_quiet++;
	for (index = 0; index < query->count; index++) {
		selector = &query->selectors[index];
		matches = cascade_selector_matches(engine, element, selector, selector->count - 1U, NULL);
		if (matches) {
			engine->work.children_quiet--;
			return 1;
		}
	}
	engine->work.children_quiet--;

	/* Succeeded: no selector matches. */
	return 0;
}

/*
 * Maps the specified touch-action keyword bits to the movements they leave
 * to the browser; auto (0) allows all of them and none allows none.
 */
unsigned
css_touch_action_allowed(
	unsigned specified)
{
	unsigned allowed;

	/* auto leaves everything, none leaves nothing, manipulation leaves panning and pinch zoom. */
	if (specified == 0U || (specified & CSS_TOUCH_ACTION_MANIPULATION) != 0U)
		return CSS_TOUCH_ALLOW_ALL;
	if ((specified & CSS_TOUCH_ACTION_NONE) != 0U)
		return 0U;

	/* Each pan keyword names its directions; a group that is not named allows none of its directions. */
	allowed = 0U;
	if ((specified & CSS_TOUCH_ACTION_PAN_X) != 0U)
		allowed |= CSS_TOUCH_ALLOW_PAN_LEFT | CSS_TOUCH_ALLOW_PAN_RIGHT;
	if ((specified & CSS_TOUCH_ACTION_PAN_LEFT) != 0U)
		allowed |= CSS_TOUCH_ALLOW_PAN_LEFT;
	if ((specified & CSS_TOUCH_ACTION_PAN_RIGHT) != 0U)
		allowed |= CSS_TOUCH_ALLOW_PAN_RIGHT;
	if ((specified & CSS_TOUCH_ACTION_PAN_Y) != 0U)
		allowed |= CSS_TOUCH_ALLOW_PAN_UP | CSS_TOUCH_ALLOW_PAN_DOWN;
	if ((specified & CSS_TOUCH_ACTION_PAN_UP) != 0U)
		allowed |= CSS_TOUCH_ALLOW_PAN_UP;
	if ((specified & CSS_TOUCH_ACTION_PAN_DOWN) != 0U)
		allowed |= CSS_TOUCH_ALLOW_PAN_DOWN;
	if ((specified & CSS_TOUCH_ACTION_PINCH_ZOOM) != 0U)
		allowed |= CSS_TOUCH_ALLOW_PINCH_ZOOM;

	/* Succeeded: the movements the keywords allow. */
	return allowed;
}

/*
 * Fills a style with the initial values of every property.
 */
void
css_initial_style(
	struct css_style *style)
{
	int side;

	/* Everything zero first, then the values that are not. */
	memset(style, 0, sizeof(*style));
	style->display = CSS_DISPLAY_INLINE;
	style->width.unit = CSS_UNIT_AUTO;
	style->height.unit = CSS_UNIT_AUTO;
	style->min_width.unit = CSS_UNIT_AUTO;
	style->max_width.unit = CSS_UNIT_NONE;
	style->min_height.unit = CSS_UNIT_AUTO;
	style->max_height.unit = CSS_UNIT_NONE;
	style->perspective.unit = CSS_UNIT_NONE;
	style->text_underline_offset.unit = CSS_UNIT_AUTO;
	style->contain_intrinsic[0].unit = CSS_UNIT_NONE;
	style->contain_intrinsic[1].unit = CSS_UNIT_NONE;
	for (side = 0; side < 5; side++)
		style->svg_geometry[side].unit = CSS_UNIT_PX;
	style->svg_geometry[5].unit = CSS_UNIT_AUTO;
	style->svg_geometry[6].unit = CSS_UNIT_AUTO;
	for (side = 0; side < 4; side++) {
		style->margin[side].unit = CSS_UNIT_PX;
		style->padding[side].unit = CSS_UNIT_PX;
		style->scroll_padding[side].unit = CSS_UNIT_AUTO;
		style->offset[side].unit = CSS_UNIT_AUTO;
		style->border_width[side] = 3;
		style->border_width_cascaded[side] = 3;
		style->border_style[side] = CSS_BORDER_NONE;
		style->border_color[side] = CSS_CURRENT_COLOR;
	}

	/* The initial values that are not zero. */
	style->color = 0xff000000U;
	style->color_target = style->color;
	style->paint_color = style->color;
	style->fill_color = 0xff000000U;
	style->fill_kind = CSS_PAINT_COLOR;
	style->stroke_kind = CSS_PAINT_NONE;
	style->fill_opacity = 1.0f;
	style->stroke_opacity = 1.0f;
	style->stroke_width.value = 1.0f;
	style->stroke_width.unit = CSS_UNIT_PX;
	style->stroke_miterlimit = 4.0f;
	cascade_svg_target_own(style, &style->svg_target);
	style->stop_color = 0xff000000U;
	style->stop_opacity = 1.0f;
	style->flood_color = 0xff000000U;
	style->flood_opacity = 1.0f;
	style->lighting_color = 0xffffffffU;
	style->background_color = 0;
	style->background_image = NULL;
	style->background_more = NULL;
	style->animation_more = NULL;
	style->background_density = 1.0f;
	style->background_repeat = CSS_REPEAT_BOTH;
	style->background_attachment = CSS_BACKGROUND_SCROLL;
	style->translate_own[0].unit = CSS_UNIT_PX;
	style->translate_own[1].unit = CSS_UNIT_PX;
	style->rotate_own[2] = 1.0f;
	style->scale_own[0] = 1.0f;
	style->scale_own[1] = 1.0f;
	style->scale_own[2] = 1.0f;
	style->position_area = -1;
	style->position_visibility = 2;
	style->zoom = 1.0f;
	style->animation_iterations = 1.0f;
	style->zoom_eff = 1.0f;
	style->zoom_base = 1.0f;
	style->transform_origin[0].unit = CSS_UNIT_PERCENT;
	style->transform_origin[0].value = 50.0f;
	style->transform_origin[0].offset = 0;
	style->transform_origin[1] = style->transform_origin[0];
	style->aspect_ratio = 0.0f;
	style->aspect_auto = 1;
	style->object_fit = CSS_OBJECT_FIT_FILL;
	style->object_position[0].unit = CSS_UNIT_PERCENT;
	style->object_position[0].value = 50.0f;
	style->object_position[0].offset = 0;
	style->object_position[1] = style->object_position[0];
	style->background_position[0].unit = CSS_UNIT_PERCENT;
	style->background_position[0].value = 0;
	style->background_position[1].unit = CSS_UNIT_PERCENT;
	style->background_position[1].value = 0;
	style->background_size_keyword = CSS_BACKGROUND_SIZE_LENGTHS;
	style->background_size[0].unit = CSS_UNIT_AUTO;
	style->background_size[1].unit = CSS_UNIT_AUTO;
	style->mask_density = 1.0f;
	style->mask_position[0].unit = CSS_UNIT_PERCENT;
	style->mask_position[1].unit = CSS_UNIT_PERCENT;
	style->mask_size[0].unit = CSS_UNIT_AUTO;
	style->mask_size[1].unit = CSS_UNIT_AUTO;
	style->font_size = CASCADE_DEFAULT_FONT_SIZE;
	style->font_size_target = CASCADE_DEFAULT_FONT_SIZE;
	style->font_size_keyword = 1;
	style->font_weight = 400;
	style->generic_family = CSS_FAMILY_SERIF;
	style->line_height.unit = CSS_UNIT_NORMAL;
	style->text_target.font_weight = 400;
	style->text_target.line_height.unit = CSS_UNIT_NORMAL;
	style->text_align = CSS_TEXT_ALIGN_START;
	style->white_space = CSS_WHITE_SPACE_NORMAL;
	style->text_transform = CSS_TEXT_TRANSFORM_NONE;
	style->text_overflow = CSS_TEXT_OVERFLOW_CLIP;
	style->appearance = CSS_APPEARANCE_AUTO;
	style->word_break = CSS_WORD_BREAK_NORMAL;
	style->overflow_wrap = CSS_OVERFLOW_WRAP_NORMAL;
	style->cursor = CSS_CURSOR_AUTO;
	style->list_style = CSS_LIST_DISC;
	style->z_index_auto = 1;

	/* The flexible box's initial values that are not zero. */
	style->justify_content = CSS_ALIGN_NORMAL;
	style->justify_items = CSS_ALIGN_NORMAL;
	style->align_items = CSS_ALIGN_NORMAL;
	style->align_content = CSS_ALIGN_STRETCH;
	style->align_self = CSS_ALIGN_AUTO;
	style->justify_self = CSS_ALIGN_AUTO;
	style->flex_shrink = 1;
	style->flex_basis.unit = CSS_UNIT_AUTO;
	style->auto_column_count = 1;
	style->auto_columns = &css_intern_auto_track;
	style->orphans = 2;
	style->widows = 2;
	style->orphans_target = 2;
	style->widows_target = 2;
	style->tab_size.unit = CSS_UNIT_NUMBER;
	style->tab_size.value = 8.0f;
	style->auto_row_count = 1;
	style->auto_rows = &css_intern_auto_track;

	/* The gaps are normal: none, but a subgrid takes its parent's. */
	style->row_gap.unit = CSS_UNIT_NORMAL;
	style->column_gap.unit = CSS_UNIT_NORMAL;

	/* The decoration's initial values that are not zero: opaque, a medium outline of no style in currentcolor. */
	style->opacity = 1;
	style->outline_width = 3;
	style->outline_width_cascaded = 3;
	style->outline_style = CSS_BORDER_NONE;
	style->outline_color = CSS_CURRENT_COLOR;
	style->column_rule_width = 3;
	style->column_rule_style = CSS_BORDER_NONE;
	style->column_rule_color = CSS_CURRENT_COLOR;
	style->text_decoration_current_color = 1;
}

/*
 * Tells whether a box of a style is the containing block of the fixed boxes
 * inside it: a transform, a filter or a backdrop filter (not the root's), a
 * will-change that names one of those, paint or layout containment, or a
 * content-visibility that is not visible (which contains the paint), the
 * last two when contained tells containment applies to the box.
 * https://drafts.csswg.org/css-transforms-1/#containing-block-for-all-descendants
 * https://drafts.fxtf.org/filter-effects-1/#FilterProperty
 * https://drafts.csswg.org/css-contain-2/#containment-paint
 */
int
css_style_contains_fixed(
	const struct css_style *style,
	int root,
	int contained)
{
	/* A transform or a perspective, or a will-change that names a property that makes one. */
	if (style->transform_set || style->transform_own != 0 || style->perspective.unit != CSS_UNIT_NONE ||
	    (style->will_change_contains & CSS_WILL_CHANGE_FIXED) != 0)
		return 1;

	/* A filter or a backdrop filter, except the root's. */
	if (!root && (style->filter_count != 0 || style->backdrop_filter_count != 0))
		return 1;

	/* Layout or paint containment, which content-visibility auto and hidden bring. */
	return contained && ((style->contain & 6U) != 0 || style->content_visibility != 0);
}

/* Makes one URL of a style attribute's declaration absolute with the engine's resolver; one it cannot resolve stays. */
static int
cascade_resolve_url(
	struct css_engine *engine,
	struct dom_element *element,
	struct vm_string **url)
{
	struct vm_string *resolved;
	int locked;
	int error;

	/* By the element's own base URL when the engine knows it, else the engine's; the resolver may make atoms and strings in the heap, which lanes on several threads take turns at. */
	if (engine->element_url_resolve != NULL) {
		locked = css_atom_enter();
		error = engine->element_url_resolve(engine->element_url_context, element, *url, &resolved);
		css_atom_leave(locked);
	} else {
		locked = css_atom_enter();
		error = engine->url_resolve(engine->url_context, *url, &resolved);
		css_atom_leave(locked);
	}
	if (error == ENOMEM)
		return error;
	if (error == 0)
		*url = resolved;

	/* Succeeded. */
	return 0;
}

/* Makes the URL values of an element's parsed style attribute absolute with the engine's resolver; one it cannot resolve stays. */
static int
cascade_resolve_urls(
	struct css_engine *engine,
	struct dom_element *element,
	struct css_declaration *declarations,
	size_t count)
{
	struct css_value *item;
	struct css_declared_filter *filter;
	size_t index;
	size_t entry;
	int error;

	/* Nothing to do when the engine resolves no URL. */
	if (engine->url_resolve == NULL && engine->element_url_resolve == NULL)
		return 0;

	/* Only a URL value, or one in a list of backgrounds, the items of a content or a filter list, is resolved. */
	for (index = 0; index < count; index++) {
		if (declarations[index].value.kind == CSS_VALUE_FILTERS && declarations[index].value.filters != NULL) {
			for (entry = 0; entry < declarations[index].value.filters->count; entry++) {
				filter = &declarations[index].value.filters->filters[entry];
				if (filter->kind != CSS_FILTER_URL || filter->url == NULL)
					continue;
				error = cascade_resolve_url(engine, element, &filter->url);
				if (error != 0)
					return error;
			}
			continue;
		}
		if (declarations[index].value.kind == CSS_VALUE_LAYERS && declarations[index].value.layers != NULL) {
			for (entry = 0; entry < declarations[index].value.layers->count; entry++) {
				item = &declarations[index].value.layers->items[entry];
				if (item->kind != CSS_VALUE_URL || item->url == NULL)
					continue;
				error = cascade_resolve_url(engine, element, &item->url);
				if (error != 0)
					return error;
			}
			continue;
		}
		if (declarations[index].value.kind == CSS_VALUE_CONTENT && declarations[index].value.content != NULL) {
			for (entry = 0; entry < declarations[index].value.content->count; entry++) {
				if (declarations[index].value.content->items[entry].kind != CSS_CONTENT_ITEM_URL)
					continue;
				error = cascade_resolve_url(engine, element, &declarations[index].value.content->items[entry].text);
				if (error != 0)
					return error;
			}
			continue;
		}
		if (declarations[index].value.kind == CSS_VALUE_OFFSET_PATH && declarations[index].value.offset_path != NULL) {
			if (declarations[index].value.offset_path->kind != CSS_OFFSET_URL || declarations[index].value.offset_path->url == NULL)
				continue;
			error = cascade_resolve_url(engine, element, &declarations[index].value.offset_path->url);
			if (error != 0)
				return error;
			continue;
		}
		if (declarations[index].value.kind != CSS_VALUE_URL || declarations[index].value.url == NULL)
			continue;
		error = cascade_resolve_url(engine, element, &declarations[index].value.url);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/* Tells whether declarations have a value cascade_resolve_urls resolves: a URL, or one in a list of backgrounds, the items of a content or a filter list. */
static int
cascade_names_urls(
	const struct css_declaration *declarations,
	size_t count)
{
	size_t index;
	size_t entry;

	for (index = 0; index < count; index++) {
		if (declarations[index].value.kind == CSS_VALUE_FILTERS && declarations[index].value.filters != NULL) {
			for (entry = 0; entry < declarations[index].value.filters->count; entry++) {
				if (declarations[index].value.filters->filters[entry].kind == CSS_FILTER_URL && declarations[index].value.filters->filters[entry].url != NULL)
					return 1;
			}
			continue;
		}
		if (declarations[index].value.kind == CSS_VALUE_LAYERS && declarations[index].value.layers != NULL) {
			for (entry = 0; entry < declarations[index].value.layers->count; entry++) {
				if (declarations[index].value.layers->items[entry].kind == CSS_VALUE_URL && declarations[index].value.layers->items[entry].url != NULL)
					return 1;
			}
			continue;
		}
		if (declarations[index].value.kind == CSS_VALUE_CONTENT && declarations[index].value.content != NULL) {
			for (entry = 0; entry < declarations[index].value.content->count; entry++) {
				if (declarations[index].value.content->items[entry].kind == CSS_CONTENT_ITEM_URL)
					return 1;
			}
			continue;
		}
		if (declarations[index].value.kind == CSS_VALUE_OFFSET_PATH && declarations[index].value.offset_path != NULL &&
		    declarations[index].value.offset_path->kind == CSS_OFFSET_URL && declarations[index].value.offset_path->url != NULL)
			return 1;
		if (declarations[index].value.kind == CSS_VALUE_URL && declarations[index].value.url != NULL)
			return 1;
	}
	return 0;
}

/* Gathers every declaration that applies to an element: the matching rules' and the style attribute's. */
static int
cascade_collect(
	struct css_engine *engine,
	struct dom_element *element,
	struct wb_vector *matches,
	struct wb_arena *scratch)
{
	const struct cascade_sheet *sheets;
	const struct css_declaration *parsed;
	struct css_declaration *declarations;
	struct dom_attribute *attribute;
	struct vm_string *inline_source;
	struct vm_string *id;
	struct vm_string *type;
	struct wb_units units;
	size_t declaration_count;
	size_t sheet;
	size_t index;
	const struct dom_node *trees[CASCADE_SHEET_TREES];
	size_t tree_count;
	size_t tree;
	struct css_media_env env;
	uint64_t mark;
	int holds;
	int error;

	/* The user agent's rule for an svg, and HTML's presentational hints, which precede the author's sheets at specificity zero. */
	if (engine->work.pseudo_wanted == CSS_PSEUDO_ELEMENT_NONE) {
		error = cascade_svg_default(engine, element, matches, scratch);
		if (error != 0)
			return error;
		error = cascade_presentational(engine, element, matches, scratch);
		if (error != 0)
			return error;
	}

	/* The names of the element's ancestors, which the selectors that ask for others are left out by. */
	cascade_filter_sync(engine, element);

	/* The keys the rule indexes are searched by: the element's id, classes and type. */
	error = cascade_element_keys(engine, element, &id, &type);
	if (error != 0)
		return error;

	/* Outside @scope, :scope is the root element (a query's scoping element does not reach the cascade). */
	engine->work.scope_root = NULL;

	/* The rules of every sheet whose media hold and whose selectors match, in the order of the sheets. */
	sheets = engine->sheets.items;
	tree_count = engine->shadow_scopes ? cascade_sheet_trees(element, trees) : 0;
	for (sheet = 0; sheet < engine->sheets.count; sheet++) {
		/* An author's sheet of a tree whose selectors cannot reach the element has none to try (a page has as many as its shadow trees). */
		if (engine->shadow_scopes && sheets[sheet].sheet->origin == CSS_ORIGIN_AUTHOR) {
			for (tree = 0; tree < tree_count && trees[tree] != sheets[sheet].scope; tree++)
				;
			if (tree == tree_count)
				continue;
		}

		/* Its media lists. */
		holds = 1;
		cascade_media_env(engine, &env);
		for (index = 0; index < sheets[sheet].media_count && holds; index++)
			holds = css_media_matches(sheets[sheet].media[index], &env);
		if (!holds)
			continue;

		/* The user agent's sheet is the HTML Standard's, whose rules are in the HTML namespace: an SVG or MathML element is not styled by it. */
		if (sheets[sheet].sheet->origin == CSS_ORIGIN_USER_AGENT && element->ns != DOM_NS_HTML)
			continue;

		/* The sheet's matching rules. */
		cascade_sheet_enter(engine, &sheets[sheet]);
		error = cascade_collect_sheet(engine, element, sheets[sheet].sheet, (uint64_t)sheet, id, type, matches);
		cascade_sheet_leave(engine);
		if (error != 0)
			return error;
	}

	/* The style attribute, more specific than any selector (the element's own, not its pseudo-elements'). */
	if (engine->work.pseudo_wanted != CSS_PSEUDO_ELEMENT_NONE)
		return 0;
	inline_source = element->inline_style_source;
	if (inline_source == NULL) {
		attribute = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_style);
		if (attribute == NULL)
			return 0;
		inline_source = attribute->value;
	}

	/* The native declaration source retains precision that public serialized text may round. */
	mark = cascade_clock(engine);
	wb_units_init(&units);
	error = vm_string_append_units(inline_source, &units);

	/* Parses the attribute's declarations, each text once for the engine. */
	if (error == 0)
		error = cascade_hint_parse(engine, scratch, CASCADE_HINT_STYLE, units.data, units.length, &parsed, &declaration_count);

	/*
	 * The URLs it names are resolved against the base URL of the element's own (a frame's document has another than the
	 * page's), and of the time its source was set: in declarations of the element's own, parsed again into the scratch arena.
	 */
	if (error == 0 && (engine->url_resolve != NULL || engine->element_url_resolve != NULL) && cascade_names_urls(parsed, declaration_count)) {
		error = css_parse_declarations(engine->heap, scratch, units.data, units.length, &declarations, &declaration_count);
		if (error == 0)
			error = cascade_resolve_urls(engine, element, declarations, declaration_count);
		if (error == 0)
			parsed = declarations;
	}
	wb_units_release(&units);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;

	/* They come after every sheet's rules. */
	error = cascade_add_declarations(matches, parsed, declaration_count, CSS_ORIGIN_AUTHOR, 0xffffffffU, CASCADE_UNSCOPED, 0, (uint64_t)engine->sheets.count << 44,
	    engine->shadow_scopes ? cascade_tree_scope(element) : NULL);
	if (engine->work.times != NULL)
		engine->work.times->inline_ns += cascade_clock(engine) - mark;
	if (error != 0)
		return error;

	/* Succeeded: every applying declaration is gathered. */
	return 0;
}

/*
 * Finds the trees whose sheets can have a selector that matches an element (a shadow root, or NULL for the document's): its
 * own, the one it is the host of (:host), the one of the slot it may be in (::slotted()), and those of the hosts around it
 * (::part(), which cascade_part_host follows for as many hosts).  Returns how many of CASCADE_SHEET_TREES it found.
 */
static size_t
cascade_sheet_trees(
	struct dom_element *element,
	const struct dom_node **trees)
{
	const struct dom_element *host;
	const struct dom_node *parent;
	size_t count;

	/* The tree it is the host of, and the one its parent is the host of. */
	count = 0;
	if (element->shadow_root != NULL)
		trees[count++] = element->shadow_root;
	parent = element->node.parent;
	if (parent != NULL && parent->type == DOM_ELEMENT && ((const struct dom_element *)parent)->shadow_root != NULL)
		trees[count++] = ((const struct dom_element *)parent)->shadow_root;

	/* Its own, and outward from host to host as far as the document's. */
	for (host = element; host != NULL && count < CASCADE_SHEET_TREES; host = trees[count - 1U] != NULL ? dom_shadow_host(trees[count - 1U]) : NULL)
		trees[count++] = cascade_tree_scope(host);
	return count;
}

/* Makes the engine match the selectors of one of its sheets: the element whose sheet it is, and the tree its selectors stay in. */
static void
cascade_sheet_enter(
	struct css_engine *engine,
	const struct cascade_sheet *entry)
{
	engine->work.sheet_owner = entry->owner;
	engine->work.scope_generation++;
	engine->work.sheet_scope = NULL;
	engine->work.scope_any = !engine->shadow_scopes || entry->sheet->origin != CSS_ORIGIN_AUTHOR;
	engine->work.sheet_scope = entry->scope;
}

/* Ends the matching of a sheet's selectors. */
static void
cascade_sheet_leave(
	struct css_engine *engine)
{
	engine->work.sheet_owner = NULL;
	engine->work.sheet_scope = NULL;
	engine->work.scope_any = 1;
}

/* Tells whether an element is an option of an optgroup of a list box, which its hint indents below the group's label. */
static int
cascade_option_indented(
	const struct dom_element *element)
{
	const struct dom_node *above;

	/* An HTML option whose parent is an optgroup whose parent is a select that shows rows. */
	if (!dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_OPTION))
		return 0;
	above = element->node.parent;
	if (above == NULL || !dom_element_is(above, DOM_NS_HTML, DOM_TAG_OPTGROUP))
		return 0;
	above = above->parent;
	if (above == NULL || !dom_element_is(above, DOM_NS_HTML, DOM_TAG_SELECT))
		return 0;
	return dom_select_list_rows((struct dom_element *)above) > 0;
}

/* Tells whether an attribute value is a keyword, ASCII case apart, with no whitespace trimmed (dir="auto " is not auto). */
static int
cascade_ascii_is(
	const struct vm_string *value,
	const char *keyword)
{
	size_t index;
	uint16_t unit;

	for (index = 0; keyword[index] != '\0'; index++) {
		if (index >= value->length)
			return 0;
		unit = vm_string_at(value, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		if (unit != (uint16_t)keyword[index])
			return 0;
	}
	return index == value->length;
}

/* The state of an HTML element's dir: ltr, rtl or auto when the attribute says so, auto for a bdi without a valid one, else none. */
static int
cascade_dir_state(
	const struct dom_element *element)
{
	const struct vm_string *value;

	if (element->ns != DOM_NS_HTML)
		return CASCADE_DIR_NONE;
	value = dom_attribute_ascii(element, "dir");
	if (value != NULL) {
		if (cascade_ascii_is(value, "ltr"))
			return CASCADE_DIR_LTR;
		if (cascade_ascii_is(value, "rtl"))
			return CASCADE_DIR_RTL;
		if (cascade_ascii_is(value, "auto"))
			return CASCADE_DIR_AUTO;
	}
	return element->tag == DOM_TAG_BDI ? CASCADE_DIR_AUTO : CASCADE_DIR_NONE;
}

/* Tells whether the text of an element is left out of the direction an ancestor's dir=auto takes: it has a direction of its own or shows no text. */
static int
cascade_direction_skips(
	const struct dom_element *element)
{
	if (cascade_dir_state(element) != CASCADE_DIR_NONE)
		return 1;
	return element->ns == DOM_NS_HTML && (element->tag == DOM_TAG_SCRIPT || element->tag == DOM_TAG_STYLE || element->tag == DOM_TAG_TEXTAREA);
}

/* The direction of the first strong character of a text (left or right), or none when it has no such character. */
static int
cascade_text_direction(
	const struct wb_units *text)
{
	uint32_t code_point;
	size_t offset;
	size_t used;
	int class;

	for (offset = 0; offset < text->length; offset += used) {
		used = wb_utf16_decode(text->data + offset, text->length - offset, &code_point);
		class = wb_bidi_class(code_point);
		if (class == WB_BIDI_LEFT)
			return CASCADE_DIR_LTR;
		if (class == WB_BIDI_RIGHT)
			return CASCADE_DIR_RTL;
	}
	return CASCADE_DIR_NONE;
}

/*
 * The direction an element with an auto direction takes: that of the first strong character of its text, the text of the elements
 * with a direction of their own and of the script, style and textarea elements left out; left to right when there is none.
 */
static int
cascade_auto_direction(
	const struct dom_element *element)
{
	const struct dom_node *root;
	const struct dom_node *node;
	int direction;

	root = &element->node;
	node = root->first_child;
	while (node != NULL) {
		if (node->type == DOM_TEXT || node->type == DOM_CDATA_SECTION) {
			direction = cascade_text_direction(&((const struct dom_character_data *)node)->data);
			if (direction != CASCADE_DIR_NONE)
				return direction;
		} else if (node->type == DOM_ELEMENT && node->first_child != NULL && !cascade_direction_skips((const struct dom_element *)node)) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		if (node == root)
			break;
		node = node->next;
	}
	return CASCADE_DIR_LTR;
}

/*
 * Marks the element with an auto direction that an element's change reaches (the nearest one above it, when no element between
 * has a direction of its own) for a new style; its descendants too when a selector asks for the directionality (subtree).
 */
static void
cascade_auto_direction_mark(
	struct dom_element *element,
	int subtree)
{
	struct dom_node *node;
	int state;

	for (node = &element->node; node != NULL && node->type == DOM_ELEMENT; node = node->parent) {
		state = cascade_dir_state((const struct dom_element *)node);
		if (state == CASCADE_DIR_AUTO) {
			dom_changes_mark_style(node, subtree ? DOM_CHANGED_STYLE_SUBTREE : DOM_CHANGED_STYLE);
			return;
		}
		if (cascade_direction_skips((const struct dom_element *)node))
			return;
	}
}

/*
 * Notes in the engine that it styled an element with an auto direction.  A lane reads its own copy of the field, which it
 * never writes (its close finds the copy as it was), and sets the engine's, under the lock while lanes share the engine.
 */
static void
cascade_auto_note(
	struct css_engine *engine)
{
	/* Known already, to the engine or to the lane since it was opened. */
	if (engine->auto_directions)
		return;
	cascade_lock_enter(engine);
	engine->home->auto_directions = 1;
	cascade_lock_leave(engine);
}

/*
 * The directionality :dir() reads: the element's own dir, the first strong character of its text when auto, a telephone input
 * left to right, otherwise that of its parent element (the host above a shadow tree); left to right at the top.  Every element
 * walked is remembered with the answer while the document's generation stays (each change of a tree moves it on), so that the
 * elements below ask once; only those in a document's tree, since one out of it may be dropped and another made in its place.
 */
static int
cascade_directionality(
	struct css_engine *engine,
	const struct dom_element *element)
{
	const struct dom_element *path[CASCADE_DIR_PATH];
	const struct dom_document *document;
	const struct dom_node *parent;
	const struct vm_string *type;
	struct cascade_dir_memo *slot;
	uint32_t generation;
	size_t count;
	int state;
	int kept;

	/* The table, made the first time it is needed (without one, every answer is worked out); the generation read before the walk. */
	if (engine->work.dir_memo == NULL)
		engine->work.dir_memo = calloc(CASCADE_DIR_MEMO, sizeof(*engine->work.dir_memo));
	document = element->node.document;
	generation = document->generation;
	count = 0;
	kept = 0;
	for (;;) {
		slot = engine->work.dir_memo == NULL ? NULL :
		    &engine->work.dir_memo[(((uintptr_t)element >> 4) * 2654435761U) & (CASCADE_DIR_MEMO - 1U)];
		if (slot != NULL && slot->element == element && slot->document == document && slot->generation == generation) {
			state = slot->direction;
			kept = 1;
			break;
		}
		if (count < CASCADE_DIR_PATH)
			path[count++] = element;
		state = cascade_dir_state(element);
		if (state == CASCADE_DIR_LTR || state == CASCADE_DIR_RTL)
			break;
		if (state == CASCADE_DIR_AUTO) {
			state = cascade_auto_direction(element);
			break;
		}
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_INPUT) {
			type = dom_attribute_ascii(element, "type");
			if (type != NULL && cascade_ascii_is(type, "tel")) {
				state = CASCADE_DIR_LTR;
				break;
			}
		}
		parent = element->node.parent;
		if (parent != NULL && parent->type != DOM_ELEMENT && dom_shadow_host(parent) != NULL)
			parent = &dom_shadow_host(parent)->node;
		if (parent == NULL || parent->type != DOM_ELEMENT) {
			state = CASCADE_DIR_LTR;
			break;
		}
		element = (const struct dom_element *)parent;
	}

	/* The elements walked take the answer (those below a remembered one are in the tree as it is). */
	if (count != 0 && engine->work.dir_memo != NULL && (kept || dom_is_connected(&element->node))) {
		while (count-- != 0) {
			slot = &engine->work.dir_memo[(((uintptr_t)path[count] >> 4) * 2654435761U) & (CASCADE_DIR_MEMO - 1U)];
			slot->element = path[count];
			slot->document = document;
			slot->generation = generation;
			slot->direction = state;
		}
	}
	return state;
}

/*
 * Adds the user agent's declaration for an svg that is not the document's
 * root: its overflow is hidden, so it draws nothing outside its viewport,
 * and as a flex or grid item it has no automatic minimum.
 *
 * The user agent's sheet holds the rules of the HTML namespace only and is
 * not matched with an SVG element, which gets its rule here.
 * https://www.w3.org/TR/SVG2/styling.html#UAStyleSheet
 */
static int
cascade_svg_default(
	struct css_engine *engine,
	const struct dom_element *element,
	struct wb_vector *matches,
	struct wb_arena *scratch)
{
	const struct css_declaration *declarations;
	struct wb_units units;
	size_t count;
	int error;

	/* Only an svg element, and not the root, whose overflow is the viewport's. */
	if (element->ns != DOM_NS_SVG || element->tag != DOM_TAG_SVG)
		return 0;
	if (element->node.parent != NULL && element->node.parent->type == DOM_DOCUMENT)
		return 0;

	/* Its declaration, parsed once for the engine. */
	wb_units_init(&units);
	error = cascade_hint_ascii(&units, "overflow:hidden;");
	if (error == 0)
		error = cascade_hint_parse(engine, scratch, CASCADE_HINT_PRESENTATIONAL, units.data, units.length, &declarations, &count);
	wb_units_release(&units);
	if (error == ENOMEM)
		return error;

	/* Without the declaration the svg keeps the initial value, as an element does whose hint does not parse. */
	if (error != 0)
		return 0;

	/* It ranks with the user agent's sheet, under every rule and attribute of the author's. */
	error = cascade_add_declarations(matches, declarations, count, CSS_ORIGIN_USER_AGENT, 0, CASCADE_UNSCOPED, 0, 0, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the svg has its default. */
	return 0;
}

/*
 * Adds the common HTML presentational hints as author declarations of
 * specificity zero.  They therefore win over the user agent sheet and lose
 * to an author's rule, including a universal selector later in the source.
 */
static int
cascade_presentational(
	struct css_engine *engine,
	struct dom_element *element,
	struct wb_vector *matches,
	struct wb_arena *scratch)
{
	const struct vm_string *value;
	struct wb_units units;
	int table;
	int cell;
	int row;
	int row_group;
	int text_align;
	int font;
	const struct vm_string *svg_values[CASCADE_SVG_HINT_COUNT];
	size_t index;
	int dimension;
	int hint;
	int error;

	/* Classifies the elements that accept each old HTML attribute. */
	table = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_TABLE);
	cell = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_TD) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_TH);
	row = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_TR);
	row_group = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_THEAD) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_TBODY) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_TFOOT);
	text_align = cell || row ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_DIV) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_P) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_H1) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_H2) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_H3) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_H4) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_H5) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_H6);
	font = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_FONT);

	/* The embedded content whose width and height map to the dimension properties (a canvas's are its bitmap's size). */
	dimension = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_IMG) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_VIDEO) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_IFRAME) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_EMBED) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_OBJECT);

	/* Width applies to tables, cells and embedded content. */
	wb_units_init(&units);
	error = 0;
	if (table || cell || dimension) {
		value = dom_attribute_ascii(element, "width");
		if (value != NULL)
			error = cascade_hint_length(&units, "width", value);
	}

	/* Height applies to tables, rows, cells and embedded content. */
	if (error == 0 && (table || cell || row || dimension)) {
		value = dom_attribute_ascii(element, "height");
		if (value != NULL)
			error = cascade_hint_length(&units, "height", value);
	}

	/* cellspacing becomes the table's border spacing. */
	if (error == 0 && table) {
		value = dom_attribute_ascii(element, "cellspacing");
		if (value != NULL)
			error = cascade_hint_length(&units, "border-spacing", value);
	}

	/* A table's align moves the table; the other old align attributes align text. */
	value = cascade_html_attribute(element, "align");
	if (error == 0 && table && value != NULL)
		error = cascade_hint_keywords(&units, value, cascade_table_align);
	else if (error == 0 && text_align && value != NULL)
		error = cascade_hint_keywords(&units, value, cascade_text_align);

	/* Table groups, rows and cells accept their legacy vertical alignment. */
	value = cascade_html_attribute(element, "valign");
	if (error == 0 && (cell || row || row_group) && value != NULL)
		error = cascade_hint_keywords(&units, value, cascade_vertical_align);

	/* Legacy table colors and font colors are still used by simple pages. */
	value = cascade_html_attribute(element, "bgcolor");
	if (error == 0 && (table || cell || row || row_group) && value != NULL)
		error = cascade_hint_color(&units, "background-color", value);
	value = cascade_html_attribute(element, "color");
	if (error == 0 && font && value != NULL)
		error = cascade_hint_color(&units, "color", value);

	/* An SVG element's paint, stroke, color, opacity, font, visibility, fill rule, text anchor, stop and overflow attributes are presentation attributes: declarations of specificity zero (found in one pass over its attributes, made in the table's order). */
	if (error == 0 && element->ns == DOM_NS_SVG) {
		memset(svg_values, 0, sizeof(svg_values));
		for (index = 0; index < element->attribute_count; index++) {
			if (element->attributes[index].ns != DOM_NS_NONE)
				continue;
			hint = cascade_svg_hint_of(element->attributes[index].name);
			if (hint >= 0 && svg_values[hint] == NULL)
				svg_values[hint] = element->attributes[index].value;
		}
		for (index = 0; error == 0 && index < CASCADE_SVG_HINT_COUNT; index++) {
			if (svg_values[index] == NULL)
				continue;
			if (cascade_svg_hints[index].svg_length)
				error = cascade_hint_svg_length(&units, cascade_svg_hints[index].name, svg_values[index]);
			else
				error = cascade_hint_value(&units, cascade_svg_hints[index].name, svg_values[index]);
		}
	}

	/* An svg element's width and height are presentation attributes too, so a percentage is one of the containing block. */
	if (error == 0 && element->ns == DOM_NS_SVG && element->tag == DOM_TAG_SVG) {
		value = dom_attribute_ascii(element, "width");
		if (value != NULL)
			error = cascade_hint_svg_length(&units, "width", value);
		value = dom_attribute_ascii(element, "height");
		if (error == 0 && value != NULL)
			error = cascade_hint_svg_length(&units, "height", value);
	}

	/* The geometry attributes of the SVG elements that have them (a bare number is in pixels). */
	if (error == 0 && element->ns == DOM_NS_SVG && element->local_name != NULL) {
		for (index = 0; error == 0 && index < sizeof(cascade_svg_geometries) / sizeof(cascade_svg_geometries[0]); index++) {
			if (!vm_string_equal_ascii(element->local_name, cascade_svg_geometries[index].element))
				continue;
			for (hint = 0; error == 0 && hint < 4 && cascade_svg_geometries[index].attributes[hint] != NULL; hint++) {
				value = dom_attribute_ascii(element, cascade_svg_geometries[index].attributes[hint]);
				if (value == NULL)
					continue;

				/* A radius attribute that is no length (auto too) is zero: the length that follows it replaces the zero when it is one. */
				if (cascade_svg_geometries[index].attributes[hint][0] == 'r' && cascade_svg_geometries[index].attributes[hint][1] != '\0') {
					error = cascade_hint_ascii(&units, cascade_svg_geometries[index].attributes[hint]);
					if (error == 0)
						error = cascade_hint_ascii(&units, ":0px;");
					if (error != 0 || cascade_hint_equal(value, "auto"))
						continue;
				}
				error = cascade_hint_svg_length(&units, cascade_svg_geometries[index].attributes[hint], value);
			}
		}
	}

	/* A dir=auto element, or a bdi, takes the direction of its first strong character. */
	if (error == 0 && cascade_dir_state(element) == CASCADE_DIR_AUTO) {
		cascade_auto_note(engine);
		error = cascade_hint_ascii(&units, cascade_auto_direction(element) == CASCADE_DIR_RTL ? "direction:rtl;" : "direction:ltr;");
	}

	/* A MathML element's dir attribute is a presentational hint that sets its direction. */
	if (error == 0 && element->ns == DOM_NS_MATHML) {
		value = dom_attribute_ascii(element, "dir");
		if (value != NULL)
			error = cascade_hint_keywords(&units, value, cascade_direction);
	}

	/* A line break's clear attribute clears the floats beside it. */
	value = cascade_html_attribute(element, "clear");
	if (error == 0 && value != NULL && dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_BR))
		error = cascade_hint_keywords(&units, value, cascade_clear);

	/* A cell's bare nowrap attribute preserves its spaces and lines. */
	value = cascade_html_attribute(element, "nowrap");
	if (error == 0 && cell && value != NULL)
		error = cascade_hint_ascii(&units, "white-space:nowrap;");

	/* A select its size or multiple makes a list box scrolls its rows and stands on the text's bottom, as Chromium's sheet has it. */
	if (error == 0 && dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_SELECT) && dom_select_list_rows(element) > 0)
		error = cascade_hint_ascii(&units, "overflow-x:hidden;overflow-y:scroll;vertical-align:text-bottom;white-space:nowrap;");

	/* An option of an optgroup of a list box is drawn indented below the group's label. */
	if (error == 0 && cascade_option_indented(element))
		error = cascade_hint_ascii(&units, "padding-inline-start:20px;");
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}

	/* An element without a recognized hint contributes no declaration. */
	if (units.length == 0) {
		wb_units_release(&units);
		return 0;
	}

	/* The sanitized declarations, each parsed once for the engine. */
	error = cascade_hint_add(engine, scratch, &units, matches);
	wb_units_release(&units);
	return error;
}

/*
 * Adds the declarations of the text the presentational hints made, in its order, one hint's declaration (up to its
 * semicolon) at a time.  No hint's value holds a semicolon (the makers refuse one), so each piece parses alone as it
 * does among the others.
 */
static int
cascade_hint_add(
	struct css_engine *engine,
	struct wb_arena *scratch,
	const struct wb_units *units,
	struct wb_vector *matches)
{
	const struct css_declaration *declarations;
	size_t count;
	size_t start;
	size_t end;
	uint64_t order;
	int error;

	/* Each piece's declarations follow the ones before them, as those of one block would. */
	order = 0;
	for (start = 0; start < units->length; start = end) {
		end = start;
		while (end < units->length && units->data[end] != ';')
			end++;
		if (end < units->length)
			end++;
		error = cascade_hint_parse(engine, scratch, CASCADE_HINT_PRESENTATIONAL, units->data + start, end - start, &declarations, &count);
		if (error == ENOMEM)
			return error;
		if (error != 0)
			continue;
		error = cascade_add_declarations(matches, declarations, count, CSS_ORIGIN_AUTHOR, 0, CASCADE_UNSCOPED, CASCADE_LAYER_HINT, order, NULL);
		if (error != 0)
			return error;
		order += count;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Gives the declarations a text of the kind parses to: the ones the engine keeps for the text, or else parsed and kept in
 * its table of the kind.  While lanes share the engine, a text its table lacks is kept in the lane's own table instead
 * (the engine's gets it when the sharing ends).  For an empty text or one longer than CASCADE_HINT_LONGEST, and once the
 * table is full or cannot grow, a text it lacks is parsed into the scratch arena for this element only (with no scratch arena, nothing is parsed then and ENOENT is returned).  What the engine
 * keeps is never written: one who would change a declaration changes a copy.
 */
static int
cascade_hint_parse(
	struct css_engine *engine,
	struct wb_arena *scratch,
	enum cascade_hint_kind kind,
	const uint16_t *text,
	size_t length,
	const struct css_declaration **declarations,
	size_t *count)
{
	struct cascade_hints *hints;
	const struct cascade_hint *kept;
	struct css_declaration *parsed;
	uint32_t hash;
	int error;

	/* A text met before, by the engine or by the lane while the engine is shared (a text no table keeps is not looked for). */
	kept = NULL;
	error = ENOSPC;
	if (length != 0 && length <= CASCADE_HINT_LONGEST) {
		hash = wb_hash_units(text, length);
		kept = cascade_hints_find(&engine->home->hints[kind], text, length, hash);
		/* With no scratch arena the declarations must outlive the sharing, so a lane's own table is not used. */
		if (kept == NULL && engine->lanes_lock != NULL && scratch == NULL)
			return ENOENT;
		if (kept == NULL && engine->lanes_lock != NULL)
			kept = cascade_hints_find(&engine->work.hints[kind], text, length, hash);

		/* Only the thread that uses the engine adds to its tables, and only while no lane reads them; a lane adds to its own. */
		if (kept == NULL) {
			hints = engine->lanes_lock == NULL ? &engine->home->hints[kind] : &engine->work.hints[kind];
			error = cascade_hints_keep(engine->heap, hints, kind, text, length, hash, &kept);
			if (error == ENOMEM)
				return error;
		}
	}

	/* A text no table takes: parsed for this element. */
	if (kept == NULL) {
		if (scratch == NULL)
			return ENOENT;
		error = css_parse_declarations(engine->heap, scratch, text, length, &parsed, count);
		*declarations = parsed;
		return error;
	}

	/* Succeeded: the kept declarations. */
	*declarations = kept->declarations;
	*count = kept->count;
	return 0;
}

/* Makes a table of texts empty. */
static void
cascade_hints_init(
	struct cascade_hints *hints)
{
	hints->table = NULL;
	hints->capacity = 0;
	hints->count = 0;
	hints->units = 0;
	wb_arena_init(&hints->arena, 0);
}

/* Frees a table of texts, its texts and their declarations, and makes it empty. */
static void
cascade_hints_release(
	struct cascade_hints *hints)
{
	free(hints->table);
	wb_arena_release(&hints->arena);
	cascade_hints_init(hints);
}

/* Finds the entry of a text in a table of texts (NULL: none). */
static const struct cascade_hint *
cascade_hints_find(
	const struct cascade_hints *hints,
	const uint16_t *text,
	size_t length,
	uint32_t hash)
{
	const struct cascade_hint *slot;

	/* An empty table has no entry. */
	if (hints->capacity == 0)
		return NULL;

	/* The text's place, used or free. */
	slot = cascade_hints_slot(hints, text, length, hash);
	if (slot->text == NULL)
		return NULL;
	return slot;
}

/*
 * Parses a text (not empty, at most CASCADE_HINT_LONGEST) a table of the kind lacks into the table's arena and adds its
 * entry.  Returns 0, ENOSPC (the table is full for the kind or could not grow: nothing changes), ENOMEM, or what parsing
 * the text gave.
 */
static int
cascade_hints_keep(
	struct vm_heap *heap,
	struct cascade_hints *hints,
	enum cascade_hint_kind kind,
	const uint16_t *text,
	size_t length,
	uint32_t hash,
	const struct cascade_hint **kept)
{
	struct cascade_hint *slot;
	struct cascade_hint *grown;
	struct css_declaration *parsed;
	uint16_t *copy;
	size_t capacity;
	size_t count;
	size_t index;
	int error;

	/* A table full for its kind takes no more. */
	if (kind == CASCADE_HINT_STYLE ? hints->count >= CASCADE_STYLE_TEXT_MAX || hints->units + length > CASCADE_STYLE_TEXT_UNITS :
	    hints->count >= CASCADE_HINT_MAX || hints->units + length > CASCADE_HINT_UNITS)
		return ENOSPC;

	/* Doubles the table when adding would fill more than half of it, and moves every entry by the hash it keeps. */
	if ((hints->count + 1U) * 2U > hints->capacity) {
		capacity = hints->capacity == 0 ? 64U : hints->capacity * 2U;
		grown = calloc(capacity, sizeof(*grown));
		if (grown == NULL)
			return ENOSPC;
		for (index = 0; index < hints->capacity; index++) {
			if (hints->table[index].text == NULL)
				continue;
			slot = &grown[(size_t)hints->table[index].hash & (capacity - 1U)];
			while (slot->text != NULL)
				slot = slot == &grown[capacity - 1U] ? grown : slot + 1;
			*slot = hints->table[index];
		}
		free(hints->table);
		hints->table = grown;
		hints->capacity = capacity;
	}

	/* Parses the text into the table's arena, which keeps a copy of the text too. */
	error = css_parse_declarations(heap, &hints->arena, text, length, &parsed, &count);
	if (error != 0)
		return error;
	copy = wb_arena_alloc(&hints->arena, length * sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	memcpy(copy, text, length * sizeof(*copy));

	/* The text's entry. */
	slot = cascade_hints_slot(hints, text, length, hash);
	slot->text = copy;
	slot->length = length;
	slot->hash = hash;
	slot->declarations = parsed;
	slot->count = count;
	hints->count++;
	hints->units += length;
	*kept = slot;
	return 0;
}

/* Finds the place of a table of texts a text is in, or the free one where it goes. */
static struct cascade_hint *
cascade_hints_slot(
	const struct cascade_hints *hints,
	const uint16_t *text,
	size_t length,
	uint32_t hash)
{
	struct cascade_hint *slot;
	size_t index;

	/* Probes linearly from the text's hash. */
	index = (size_t)hash & (hints->capacity - 1U);
	for (;;) {
		slot = &hints->table[index];
		if (slot->text == NULL)
			return slot;
		if (slot->hash == hash && slot->length == length && memcmp(slot->text, text, length * sizeof(*text)) == 0)
			return slot;
		index = (index + 1U) & (hints->capacity - 1U);
	}
}

/*
 * Gives the engine the texts a cascade's state kept while the engine was shared: copies of them wait in its pending
 * list (under the engine's lock) until the sharing ends, and the state's tables are emptied.  A text that cannot be
 * copied is left out: the engine parses it again when it meets it.
 */
static void
cascade_hints_give(
	struct css_engine *engine)
{
	struct cascade_hint_pending pending;
	const struct cascade_hint *entry;
	struct css_engine *home;
	size_t index;
	unsigned kind;

	/* A state that kept nothing has nothing to give. */
	if (engine->work.hints[CASCADE_HINT_PRESENTATIONAL].count == 0 && engine->work.hints[CASCADE_HINT_STYLE].count == 0)
		return;

	/* Each kept text after the ones before it, with its length and kind. */
	home = engine->home;
	cascade_lock_enter(engine);
	for (kind = 0; kind < CASCADE_HINT_KINDS; kind++) {
		for (index = 0; index < engine->work.hints[kind].capacity; index++) {
			entry = &engine->work.hints[kind].table[index];
			if (entry->text == NULL)
				continue;
			pending.length = entry->length;
			pending.kind = (enum cascade_hint_kind)kind;
			if (wb_units_append(&home->hint_pending, entry->text, entry->length) != 0)
				break;
			if (wb_vector_push(&home->hint_pending_texts, &pending) != 0) {
				home->hint_pending.length -= entry->length;
				break;
			}
		}
	}
	cascade_lock_leave(engine);

	/* The state keeps nothing more. */
	for (kind = 0; kind < CASCADE_HINT_KINDS; kind++)
		cascade_hints_release(&engine->work.hints[kind]);
}

/* Parses the texts the lanes gave into the engine's tables, which no lane shares now, and empties the pending list. */
static void
cascade_hints_take(
	struct css_engine *engine)
{
	const struct cascade_hint_pending *pending;
	const struct cascade_hint *kept;
	const uint16_t *text;
	size_t index;
	uint32_t hash;
	int error;

	/*
	 * Each text once: one the table has (another lane's, or met before) is passed over.  A table full for its kind leaves
	 * the other kind to fill; a failure of memory leaves the rest to the cascades.
	 */
	pending = engine->hint_pending_texts.items;
	text = engine->hint_pending.data;
	for (index = 0; index < engine->hint_pending_texts.count; index++) {
		hash = wb_hash_units(text, pending[index].length);
		error = 0;
		if (cascade_hints_find(&engine->hints[pending[index].kind], text, pending[index].length, hash) == NULL)
			error = cascade_hints_keep(engine->heap, &engine->hints[pending[index].kind], pending[index].kind, text, pending[index].length, hash, &kept);
		text += pending[index].length;
		if (error == ENOMEM)
			break;
	}

	/* The list is empty for the next sharing. */
	wb_units_clear(&engine->hint_pending);
	wb_vector_clear(&engine->hint_pending_texts);
}

/* Appends an ASCII fragment to a declaration being made. */
static int
cascade_hint_ascii(
	struct wb_units *units,
	const char *text)
{
	size_t index;
	int error;

	/* Copies the fragment one ASCII character at a time. */
	error = 0;
	for (index = 0; text[index] != '\0' && error == 0; index++)
		error = wb_units_append_code_point(units, (unsigned char)text[index]);
	return error;
}

/*
 * Appends an HTML dimension value as px or a percentage: digits, an optional
 * fraction and an optional percent sign right after them; what follows is
 * ignored.
 */
static int
cascade_hint_length(
	struct wb_units *units,
	const char *property,
	const struct vm_string *value)
{
	size_t first;
	size_t last;
	size_t index;
	uint16_t unit;
	int percent;
	int error;

	/* Skips the leading ASCII whitespace. */
	index = 0;
	while (index < value->length) {
		unit = vm_string_at(value, index);
		if (unit != ' ' && unit != '\t' && unit != '\n' && unit != '\r' && unit != '\f')
			break;
		index++;
	}

	/* Takes the run of decimal digits. */
	first = index;
	while (index < value->length) {
		unit = vm_string_at(value, index);
		if (unit < '0' || unit > '9')
			break;
		index++;
	}

	/* A dimension without a number is not a hint. */
	last = index;
	if (last == first)
		return 0;

	/* Takes a fraction after a full stop; a full stop without digits is not part of the number. */
	if (index < value->length && vm_string_at(value, index) == '.') {
		index++;
		while (index < value->length) {
			unit = vm_string_at(value, index);
			if (unit < '0' || unit > '9')
				break;
			index++;
		}
		if (index > last + 1U)
			last = index;
	}

	/* Takes the percent sign when one follows. */
	percent = index < value->length && vm_string_at(value, index) == '%';

	/* Writes the property, the sanitized number and its unit. */
	error = cascade_hint_ascii(units, property);
	if (error == 0)
		error = cascade_hint_ascii(units, ":");
	for (index = first; index < last && error == 0; index++)
		error = wb_units_append_code_point(units, vm_string_at(value, index));
	if (error == 0 && percent)
		error = cascade_hint_ascii(units, "%;");
	if (error == 0 && !percent)
		error = cascade_hint_ascii(units, "px;");

	/* Reports whether the declaration was written. */
	return error;
}

/* Appends a legacy named or hexadecimal color, excluding CSS punctuation. */
static int
cascade_hint_color(
	struct wb_units *units,
	const char *property,
	const struct vm_string *value)
{
	size_t first;
	size_t last;
	size_t index;
	uint16_t unit;
	int allowed;
	int error;

	/* Trims spaces around the color. */
	first = 0;
	while (first < value->length) {
		unit = vm_string_at(value, first);
		if (unit != ' ')
			break;
		first++;
	}

	/* Trims the trailing spaces. */
	last = value->length;
	while (last > first) {
		unit = vm_string_at(value, last - 1U);
		if (unit != ' ')
			break;
		last--;
	}

	/* An empty value is not a color hint. */
	if (first == last)
		return 0;

	/* Rejects punctuation which could add another declaration. */
	for (index = first; index < last; index++) {
		unit = vm_string_at(value, index);
		allowed = unit == '#' || (unit >= '0' && unit <= '9') ||
		    (unit >= 'A' && unit <= 'Z') || (unit >= 'a' && unit <= 'z');
		if (!allowed)
			return 0;
	}

	/* Writes the safe color declaration. */
	error = cascade_hint_ascii(units, property);
	if (error == 0)
		error = cascade_hint_ascii(units, ":");
	for (index = first; index < last && error == 0; index++)
		error = wb_units_append_code_point(units, vm_string_at(value, index));
	if (error == 0)
		error = cascade_hint_ascii(units, ";");

	/* Reports whether the declaration was written. */
	return error;
}

/* Appends the value of a presentation attribute as one declaration, trimmed; a value that could end it or start another (an unclosed quote among them) is not a hint. */
static int
cascade_hint_value(
	struct wb_units *units,
	const char *property,
	const struct vm_string *value)
{
	size_t first;
	size_t last;
	size_t index;
	uint16_t unit;
	uint16_t quote;
	int depth;
	int error;

	/* Trims the ASCII whitespace around the value. */
	first = 0;
	while (first < value->length) {
		unit = vm_string_at(value, first);
		if (unit != ' ' && unit != '\t' && unit != '\n' && unit != '\r' && unit != '\f')
			break;
		first++;
	}
	last = value->length;
	while (last > first) {
		unit = vm_string_at(value, last - 1U);
		if (unit != ' ' && unit != '\t' && unit != '\n' && unit != '\r' && unit != '\f')
			break;
		last--;
	}

	/* An empty value is not a hint. */
	if (first == last)
		return 0;

	/* Rejects what could end the declaration, start a block or a comment, or escape, and unbalanced parentheses. */
	depth = 0;
	quote = 0;
	for (index = first; index < last; index++) {
		unit = vm_string_at(value, index);
		if (unit == '(')
			depth++;
		if (unit == ')')
			depth--;
		if (depth < 0)
			return 0;
		if (unit == ';' || unit == '{' || unit == '}' || unit == '!' || unit == '\\' || unit < ' ')
			return 0;
		/* A quoted name (a font family's) is closed by the same quote. */
		if ((unit == '"' || unit == '\'') && quote == 0)
			quote = unit;
		else if (unit == quote)
			quote = 0;
		if (unit == '/' && index + 1U < last && vm_string_at(value, index + 1U) == '*')
			return 0;
	}
	if (depth != 0 || quote != 0)
		return 0;

	/* Writes the declaration. */
	error = cascade_hint_ascii(units, property);
	if (error == 0)
		error = cascade_hint_ascii(units, ":");
	for (index = first; index < last && error == 0; index++)
		error = wb_units_append_code_point(units, vm_string_at(value, index));
	if (error == 0)
		error = cascade_hint_ascii(units, ";");
	return error;
}

/* Appends an SVG length attribute: a bare number is in pixels, anything else is CSS text. */
static int
cascade_hint_svg_length(
	struct wb_units *units,
	const char *property,
	const struct vm_string *value)
{
	size_t first;
	size_t last;
	size_t index;
	uint16_t unit;
	int error;

	/* Trims the ASCII whitespace around the value. */
	first = 0;
	while (first < value->length) {
		unit = vm_string_at(value, first);
		if (unit != ' ' && unit != '\t' && unit != '\n' && unit != '\r' && unit != '\f')
			break;
		first++;
	}
	last = value->length;
	while (last > first) {
		unit = vm_string_at(value, last - 1U);
		if (unit != ' ' && unit != '\t' && unit != '\n' && unit != '\r' && unit != '\f')
			break;
		last--;
	}

	/* An empty value is not a hint. */
	if (first == last)
		return 0;

	/* A value with a unit, a percent sign or a keyword is given to the CSS parser as it is. */
	for (index = first; index < last; index++) {
		unit = vm_string_at(value, index);
		if ((unit < '0' || unit > '9') && unit != '.' && unit != '+' && unit != '-' && unit != 'e' && unit != 'E')
			return cascade_hint_value(units, property, value);
	}

	/* A bare number ends in a digit, and is in pixels. */
	unit = vm_string_at(value, last - 1U);
	if (unit < '0' || unit > '9')
		return 0;
	error = cascade_hint_ascii(units, property);
	if (error == 0)
		error = cascade_hint_ascii(units, ":");
	for (index = first; index < last && error == 0; index++)
		error = wb_units_append_code_point(units, vm_string_at(value, index));
	if (error == 0)
		error = cascade_hint_ascii(units, "px;");
	return error;
}

/* Finds the SVG presentation attribute of a name in cascade_svg_hints (-1: the name is none). */
static int
cascade_svg_hint_of(
	const struct vm_string *name)
{
	size_t index;

	/* The lengths tell most names apart before the characters are compared. */
	for (index = 0; index < CASCADE_SVG_HINT_COUNT; index++) {
		if (cascade_svg_hints[index].length == name->length && vm_string_equal_ascii(name, cascade_svg_hints[index].name))
			return (int)index;
	}
	return -1;
}

/* Gives the value of an HTML element's attribute in no namespace (NULL: none, or the element is not an HTML one, whose old attributes make no hint). */
static const struct vm_string *
cascade_html_attribute(
	const struct dom_element *element,
	const char *name)
{
	if (element->ns != DOM_NS_HTML)
		return NULL;
	return dom_attribute_ascii(element, name);
}

/* Compares a legacy keyword after trimming ASCII whitespace, ignoring case. */
static int
cascade_hint_equal(
	const struct vm_string *value,
	const char *keyword)
{
	size_t first;
	size_t last;
	size_t index;
	uint16_t unit;
	unsigned char expected;

	/* Trims spaces around the old keyword. */
	first = 0;
	while (first < value->length) {
		unit = vm_string_at(value, first);
		if (unit != ' ')
			break;
		first++;
	}

	/* Trims the trailing spaces. */
	last = value->length;
	while (last > first) {
		unit = vm_string_at(value, last - 1U);
		if (unit != ' ')
			break;
		last--;
	}

	/* Compares its ASCII letters without case. */
	for (index = 0; first + index < last && keyword[index] != '\0'; index++) {
		unit = vm_string_at(value, first + index);
		expected = (unsigned char)keyword[index];
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		if (unit != expected)
			return 0;
	}

	/* Both strings must end together. */
	return first + index == last && keyword[index] == '\0';
}

/* Appends the declaration of a recognized legacy keyword. */
static int
cascade_hint_keywords(
	struct wb_units *units,
	const struct vm_string *value,
	const struct cascade_hint_keyword *keywords)
{
	size_t index;
	int same;

	/* Uses the first matching keyword from the small fixed table. */
	for (index = 0; keywords[index].keyword != NULL; index++) {
		same = cascade_hint_equal(value, keywords[index].keyword);
		if (same)
			return cascade_hint_ascii(units, keywords[index].declaration);
	}

	/* An unknown value contributes no declaration. */
	return 0;
}

/*
 * Finds the atoms an element is looked up by in the rule indexes: its id
 * (NULL when it has none, or when no sheet names it), its type (the name
 * folded to lower case where type selectors match without case; NULL when
 * no sheet names it), and its classes in the engine's class_keys (the ones
 * no sheet names are left out: no atom exists for them, so no selector can
 * name them).
 */
static int
cascade_element_keys(
	struct css_engine *engine,
	struct dom_element *element,
	struct vm_string **id,
	struct vm_string **type)
{
	struct dom_attribute *attribute;
	struct vm_string *const *atoms;
	size_t count;
	size_t position;
	int error;

	/* The id's and the type's atoms. */
	wb_vector_clear(&engine->work.class_keys);
	error = cascade_name_atoms(engine, element, id, type);
	if (error != 0)
		return error;

	/* An element without classes has no class keys. */
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_class);
	if (attribute == NULL)
		return 0;

	/* The class attribute's words that some sheet named (their atoms, kept by the engine). */
	error = cascade_class_atoms(engine, attribute->value, &atoms, &count);
	if (error != 0)
		return error;

	/* Each is a key. */
	for (position = 0; position < count; position++) {
		error = wb_vector_push(&engine->work.class_keys, &atoms[position]);
		if (error != 0)
			return ENOMEM;
	}

	/* Succeeded: the element's keys are found. */
	return 0;
}

/*
 * Finds an element's id and type as atoms, without making one: NULL for an
 * id it does not have or that no sheet names, and the type's name folded
 * to lower case where type selectors match without case (NULL when no
 * sheet names it).
 */
static int
cascade_name_atoms(
	struct css_engine *engine,
	struct dom_element *element,
	struct vm_string **id,
	struct vm_string **type)
{
	struct dom_attribute *attribute;
	size_t position;
	uint16_t unit;
	int error;

	/* The id's atom, found without making one. */
	*id = NULL;
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_id);
	if (attribute != NULL) {
		wb_units_clear(&engine->work.word);
		for (position = 0; position < attribute->value->length; position++) {
			unit = vm_string_at(attribute->value, position);
			error = wb_units_append(&engine->work.word, &unit, 1);
			if (error != 0)
				return ENOMEM;
		}

		/* The atom, when a sheet made one. */
		*id = css_atom_find_units(engine->heap, engine->work.word.data, engine->work.word.length);
	}

	/* The type's atom: the name itself, or its lower case form, found without making one (the selectors' names are folded, and an XML document's match their written form after the lookup). */
	*type = element->local_name;
	if ((cascade_type_folds(element) || cascade_names_exact(element)) && element->local_name != NULL) {
		wb_units_clear(&engine->work.word);
		for (position = 0; position < element->local_name->length; position++) {
			unit = vm_string_at(element->local_name, position);
			if (unit >= 'A' && unit <= 'Z')
				unit = (uint16_t)(unit + 0x20U);
			error = wb_units_append(&engine->work.word, &unit, 1);
			if (error != 0)
				return ENOMEM;
		}
		*type = css_atom_find_units(engine->heap, engine->work.word.data, engine->work.word.length);
	}

	/* Succeeded: the atoms are found. */
	return 0;
}

/*
 * Makes the ancestor filter hold the ids, classes and types of the
 * ancestors of an element about to be styled (cascade_filter_parent's, a
 * superset of those the selectors walk through), so that a selector whose
 * ancestor compounds ask for a name none of them has is not matched: it
 * could not match, so it would record nothing either.  The ancestors kept
 * for the element styled before are reused while the document has not
 * changed: those up to the nearest one that is an ancestor of this element
 * stay, the others go, and the missing ones come.  When the filter cannot
 * be made, filter_on is cleared and every candidate is matched.
 */
static void
cascade_filter_sync(
	struct css_engine *engine,
	struct dom_element *element)
{
	const struct cascade_ancestor *stack;
	const struct dom_document *document;
	struct dom_element **chain;
	struct dom_element *parent;
	size_t place;
	size_t depth;
	int error;

	/* The counters, made the first time. */
	engine->work.filter_on = 0;
	if (engine->work.filter == NULL) {
		engine->work.filter = calloc(CASCADE_FILTER_SIZE, 1);
		if (engine->work.filter == NULL)
			return;
		engine->work.filter_document = NULL;
	}

	/* A change to the document since the filter was made (or another document) empties it. */
	document = element->node.document;
	if (document == NULL)
		return;
	if (document != engine->work.filter_document || document->generation != engine->work.filter_generation) {
		memset(engine->work.filter, 0, CASCADE_FILTER_SIZE);
		wb_vector_clear(&engine->work.filter_stack);
		wb_vector_clear(&engine->work.filter_hashes);
		engine->work.filter_document = document;
		engine->work.filter_generation = document->generation;
	}

	/* The ancestors up to the nearest one the filter holds; place is how many of those it holds stay (none when it holds no ancestor). */
	wb_vector_clear(&engine->work.filter_chain);
	stack = engine->work.filter_stack.items;
	place = 0;
	for (parent = cascade_filter_parent(element); parent != NULL; parent = cascade_filter_parent(parent)) {
		for (place = engine->work.filter_stack.count; place > 0; place--) {
			if (stack[place - 1U].element == parent)
				break;
		}
		if (place > 0)
			break;
		error = wb_vector_push(&engine->work.filter_chain, &parent);
		if (error != 0) {
			cascade_filter_pop(engine, 0);
			return;
		}
	}

	/* The ones above it go, and the missing ones come, the farthest first. */
	cascade_filter_pop(engine, place);
	chain = engine->work.filter_chain.items;
	for (depth = engine->work.filter_chain.count; depth > 0; depth--) {
		error = cascade_filter_push(engine, chain[depth - 1U]);
		if (error != 0) {
			cascade_filter_pop(engine, 0);
			return;
		}
	}

	/* Succeeded: the filter holds the element's ancestors. */
	engine->work.filter_on = 1;
}

/* Finds the ancestor the filter holds after an element: its parent element, or the host of the shadow tree it is at the top of (NULL at the top). */
static struct dom_element *
cascade_filter_parent(
	const struct dom_element *element)
{
	struct dom_node *parent;

	/* The parent, or through a shadow root to its host. */
	parent = element->node.parent;
	if (parent == NULL)
		return NULL;
	if (parent->type == DOM_ELEMENT)
		return (struct dom_element *)parent;
	return dom_shadow_host(parent);
}

/* Adds an ancestor's id, type and classes to the filter, on top of the ones it holds. */
static int
cascade_filter_push(
	struct css_engine *engine,
	struct dom_element *element)
{
	struct cascade_ancestor ancestor;
	struct dom_attribute *attribute;
	struct vm_string *const *atoms;
	struct vm_string *id;
	struct vm_string *type;
	size_t count;
	size_t position;
	int error;

	/* The ancestor goes on top first: the names it adds are taken out with it, even after a failure. */
	ancestor.element = element;
	ancestor.first = engine->work.filter_hashes.count;
	error = wb_vector_push(&engine->work.filter_stack, &ancestor);
	if (error != 0)
		return ENOMEM;

	/* The id and the type, as the index files them. */
	error = cascade_name_atoms(engine, element, &id, &type);
	if (error == 0)
		error = cascade_filter_add(engine, id);
	if (error == 0)
		error = cascade_filter_add(engine, type);

	/* The classes some sheet names. */
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_class);
	if (error == 0 && attribute != NULL) {
		error = cascade_class_atoms(engine, attribute->value, &atoms, &count);
		for (position = 0; error == 0 && position < count; position++)
			error = cascade_filter_add(engine, atoms[position]);
	}

	/* Succeeded, or failed with the names added so far in the filter. */
	return error;
}

/* Adds a name (NULL: none) to the filter's counters, which stop at their largest value. */
static int
cascade_filter_add(
	struct css_engine *engine,
	const struct vm_string *name)
{
	uint32_t hash;
	uint8_t *low;
	uint8_t *high;

	/* No name, nothing to add. */
	if (name == NULL)
		return 0;

	/* The hash, kept to be taken out again. */
	hash = css_index_name_hash(name);
	if (wb_vector_push(&engine->work.filter_hashes, &hash) != 0)
		return ENOMEM;
	low = &engine->work.filter[hash & (CASCADE_FILTER_SIZE - 1U)];
	high = &engine->work.filter[(hash >> CASCADE_FILTER_BITS) & (CASCADE_FILTER_SIZE - 1U)];
	if (*low != UINT8_MAX)
		(*low)++;
	if (*high != UINT8_MAX)
		(*high)++;

	/* Succeeded: the name is in the filter. */
	return 0;
}

/* Takes the ancestors above the first count out of the filter (a counter that reached its largest value stays there). */
static void
cascade_filter_pop(
	struct css_engine *engine,
	size_t count)
{
	const struct cascade_ancestor *stack;
	const uint32_t *hashes;
	uint8_t *low;
	uint8_t *high;
	size_t position;

	/* The names of each ancestor above them, from the top. */
	stack = engine->work.filter_stack.items;
	hashes = engine->work.filter_hashes.items;
	while (engine->work.filter_stack.count > count) {
		engine->work.filter_stack.count--;
		for (position = stack[engine->work.filter_stack.count].first; position < engine->work.filter_hashes.count; position++) {
			low = &engine->work.filter[hashes[position] & (CASCADE_FILTER_SIZE - 1U)];
			high = &engine->work.filter[(hashes[position] >> CASCADE_FILTER_BITS) & (CASCADE_FILTER_SIZE - 1U)];
			if (*low != UINT8_MAX)
				(*low)--;
			if (*high != UINT8_MAX)
				(*high)--;
		}
		engine->work.filter_hashes.count = stack[engine->work.filter_stack.count].first;
	}
}

/* Tells whether the element's ancestors may have every name a candidate's ancestor compounds ask for. */
static int
cascade_filter_passes(
	const struct css_engine *engine,
	const struct css_index_entry *entry)
{
	uint32_t hash;
	size_t position;

	/* Each name's two counters must be taken. */
	for (position = 0; position < CSS_INDEX_ANCESTORS; position++) {
		hash = entry->ancestors[position];
		if (hash == 0)
			break;
		if (engine->work.filter[hash & (CASCADE_FILTER_SIZE - 1U)] == 0 || engine->work.filter[(hash >> CASCADE_FILTER_BITS) & (CASCADE_FILTER_SIZE - 1U)] == 0)
			return 0;
	}

	/* Every name may be there. */
	return 1;
}

/* Appends the index entries of a bucket (NULL: none) to the engine's candidates. */
static int
cascade_add_bucket(
	struct css_engine *engine,
	const struct css_rule_index *index,
	const struct css_index_bucket *bucket)
{
	uint32_t position;
	int error;

	/* A key no selector is filed under adds nothing. */
	if (bucket == NULL)
		return 0;

	/* Each entry of the run whose ancestors' names the element's ancestors may have. */
	for (position = bucket->start; position < bucket->start + bucket->count; position++) {
		if (engine->work.filter_on && !cascade_filter_passes(engine, &index->entries[position]))
			continue;
		error = wb_vector_push(&engine->work.candidates, &index->entries[position]);
		if (error != 0)
			return ENOMEM;
	}

	/* Succeeded: the run is among the candidates. */
	return 0;
}

/*
 * Gathers the declarations of one sheet's rules that match an element:
 * the selectors its index files under the element's id, classes and type
 * and the universal ones, tried in rule order, each rule once with the
 * most specific of its selectors that match.
 */
static int
cascade_collect_sheet(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_sheet *sheet,
	uint64_t sheet_number,
	struct vm_string *id,
	struct vm_string *type,
	struct wb_vector *matches)
{
	const struct css_rule_index *index;
	const struct css_index_bucket *bucket;
	const struct css_index_entry *candidates;
	const struct css_rule *rule;
	const struct css_selector *selector;
	struct css_index_bucket universal;
	struct vm_string **class_keys;
	uint32_t best;
	uint32_t proximity;
	uint32_t scoped;
	uint32_t touched;
	uint32_t rules_seen;
	uint32_t rule_rules_seen;
	uint64_t order;
	size_t position;
	size_t group;
	size_t item;
	size_t count;
	int matched;
	struct css_media_env env;
	uint64_t mark;
	int holds;
	int rule_seen;
	int selector_matched;
	int error;

	/* The candidates: the runs of the id, each class, the type, and the universal run. */
	mark = cascade_clock(engine);
	index = &sheet->index;
	wb_vector_clear(&engine->work.candidates);
	bucket = css_index_find(&index->ids, id);
	error = cascade_add_bucket(engine, index, bucket);
	class_keys = engine->work.class_keys.items;
	for (position = 0; position < engine->work.class_keys.count && error == 0; position++) {
		bucket = css_index_find(&index->classes, class_keys[position]);
		error = cascade_add_bucket(engine, index, bucket);
	}

	/* The type's run. */
	if (error == 0) {
		bucket = css_index_find(&index->tags, type);
		error = cascade_add_bucket(engine, index, bucket);
	}

	/* The universal run. */
	if (error == 0) {
		universal.key = NULL;
		universal.start = index->universal_start;
		universal.count = index->universal_count;
		error = cascade_add_bucket(engine, index, &universal);
	}

	/* Memory ran out on the way. */
	if (error != 0)
		return error;

	/* Several runs are merged into rule order (each run is in rule order already). */
	error = cascade_merge_runs(engine, &candidates, &count);
	if (engine->work.times != NULL) {
		engine->work.times->candidates_ns += cascade_clock(engine) - mark;
		if (error == 0)
			engine->work.times->candidates += count;
	}
	if (error != 0)
		return error;

	/* Tries the candidates rule by rule. */
	position = 0;
	while (position < count) {
		rule = &sheet->rules[candidates[position].rule];
		matched = 0;
		best = 0;

		/* The end of the rule's candidates. */
		group = position;
		while (group < count && candidates[group].rule == candidates[position].rule)
			group++;

		/* A rule inside @starting-style applies only to a starting style, and one inside @media only while its lists hold. */
		holds = !rule->starting || engine->work.starting;
		if (holds && rule->media != NULL) {
			cascade_media_env(engine, &env);
			holds = css_media_matches(rule->media, &env);
		}

		/* Every candidate selector of the rule (in @scope, from the nearest root that it matches from). */
		proximity = CASCADE_UNSCOPED;
		rule_seen = engine->work.pseudo_seen;
		rule_rules_seen = engine->work.pseudo_rules_seen;
		for (item = position; item < group && holds; item++) {
			selector = &rule->selectors[candidates[item].selector];
			touched = engine->work.share_touch;
			rules_seen = engine->work.pseudo_rules_seen;
			if (rule->scope != NULL) {
				selector_matched = cascade_scoped_matches(engine, element, rule->scope, selector, &scoped);
				if (selector_matched && scoped < proximity)
					proximity = scoped;
			} else {
				selector_matched = cascade_candidate_matches(engine, element, selector);

				/* A selector that looked at more than the key (the places of elements, their states, what is below them) is asked again of the elements this style may be given to. */
				if (engine->work.share_rec != NULL && engine->work.share_touch != touched && !engine->work.visited_pass)
					cascade_share_note(engine, (uint32_t)sheet_number, selector, selector_matched, engine->work.pseudo_rules_seen != rules_seen);
			}
			if (selector_matched) {
				if (!matched || selector->specificity > best)
					best = selector->specificity;
				matched = 1;
			}
		}

		/*
		 * A rule inside @container applies only while its conditions hold, asked once a selector matched (for the element or
		 * for a pseudo-element of it: only then does the style depend on the container).  Its pseudo-elements are then not seen.
		 */
		if (holds && rule->container != NULL && (matched || engine->work.pseudo_rules_seen != rule_rules_seen) &&
		    !cascade_container_holds(engine, rule->container)) {
			matched = 0;
			engine->work.pseudo_seen = rule_seen;
			engine->work.pseudo_rules_seen = rule_rules_seen;
		}

		/* A rule whose selectors all failed does not apply. */
		if (matched) {
			if (rule->starting)
				engine->work.starting_matched = 1;
			order = (sheet_number << 44) | ((uint64_t)candidates[position].rule << 16);
			error = cascade_add_declarations(matches, rule->declarations, rule->declaration_count, sheet->origin, best, proximity, rule->layer, order,
			    engine->work.scope_any ? NULL : engine->work.sheet_scope);
			if (error != 0)
				return error;
		}

		/* On to the next rule. */
		position = group;
	}

	/* Succeeded: the sheet's applying declarations are gathered. */
	return 0;
}

/* Finds the parent a scope's root is looked for through: the element's, or the host of the shadow tree the element is at the top of (::part() is about a host). */
static struct dom_element *
cascade_scope_parent(
	const struct css_engine *engine,
	struct dom_element *element)
{
	struct dom_element *parent;
	struct dom_node *node;

	parent = cascade_selector_parent(engine, element);
	if (parent != NULL)
		return parent;
	node = element->node.parent;
	if (node == NULL || node->type == DOM_ELEMENT)
		return NULL;
	return dom_shadow_host(node);
}

/*
 * Tells whether an element matches a selector of an @scope rule from some
 * root of the scope it is in, and how many generations it is below the
 * nearest such root.
 */
static int
cascade_scoped_matches(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_scope *scope,
	const struct css_selector *selector,
	uint32_t *proximity)
{
	struct dom_element *root;
	struct dom_element *saved;
	uint32_t generations;
	int is_root;
	int inside;
	int matches;

	/* Where the element stands in a scope is not what a key tells: its style is its own. */
	engine->work.share_taint |= CASCADE_SHARE_SCOPE;

	/* Each ancestor (and the element itself), nearest first, as a possible root. */
	saved = engine->work.scope_root;
	generations = 0;
	for (root = element; root != NULL; root = cascade_scope_parent(engine, root)) {
		is_root = cascade_scope_root(engine, root, scope);
		if (is_root) {
			inside = cascade_in_scope(engine, element, root, scope);
			if (inside) {
				engine->work.scope_root = root;
				matches = cascade_candidate_matches(engine, element, selector);
				engine->work.scope_root = saved;
				if (matches) {
					*proximity = generations;
					return 1;
				}
			}
		}
		generations++;
	}

	/* No root of the scope gives a match. */
	return 0;
}

/* Tells whether an element is a root of a scope, remembering the answer for the rest of the sheet's cascade. */
static int
cascade_scope_root(
	struct css_engine *engine,
	struct dom_element *root,
	const struct css_scope *scope)
{
	struct cascade_scope_memo *slot;
	uintptr_t hash;
	size_t probe;
	int result;

	/* The table, made the first time it is needed (without one, every answer is worked out). */
	if (engine->work.scope_memo == NULL) {
		engine->work.scope_memo = calloc(CASCADE_SCOPE_MEMO, sizeof(*engine->work.scope_memo));
		if (engine->work.scope_memo == NULL) {
			result = cascade_scope_root_compute(engine, root, scope);
			return result;
		}
	}

	/* A current answer in one of the slots the pair hashes to. */
	hash = ((uintptr_t)root >> 4) * 31U + ((uintptr_t)scope >> 4);
	for (probe = 0; probe < CASCADE_SCOPE_PROBES; probe++) {
		slot = &engine->work.scope_memo[(hash + probe) % CASCADE_SCOPE_MEMO];
		if (slot->generation != engine->work.scope_generation)
			break;
		if (slot->scope == scope && slot->element == root)
			return slot->result;
	}

	/* Otherwise the answer, kept in a free slot when there is one. */
	result = cascade_scope_root_compute(engine, root, scope);
	for (probe = 0; probe < CASCADE_SCOPE_PROBES; probe++) {
		slot = &engine->work.scope_memo[(hash + probe) % CASCADE_SCOPE_MEMO];
		if (slot->generation == engine->work.scope_generation)
			continue;
		slot->scope = scope;
		slot->element = root;
		slot->generation = engine->work.scope_generation;
		slot->result = result;
		break;
	}

	/* Succeeded: the answer. */
	return result;
}

/*
 * Tells whether an element is a root of a scope: it matches the scope's
 * root selectors (relative to a root of the scope it is nested in, which
 * it must be in), or for an implicit scope it is the root element.
 */
static int
cascade_scope_root_compute(
	struct css_engine *engine,
	struct dom_element *root,
	const struct css_scope *scope)
{
	struct dom_element *outer;
	struct dom_element *owner;
	struct dom_element *saved;
	size_t index;
	int is_root;
	int inside;
	int matches;
	int wanted;

	/* An implicit scope's root is its sheet owner's parent element (the root element without one). */
	if (scope->roots == NULL) {
		owner = NULL;
		if (engine->work.sheet_owner != NULL)
			owner = cascade_selector_parent(engine, engine->work.sheet_owner);
		if (owner == NULL && engine->work.sheet_scope != NULL && engine->work.sheet_owner != NULL && cascade_tree_scope(engine->work.sheet_owner) != engine->work.sheet_scope)
			owner = dom_shadow_host(engine->work.sheet_scope);
		if (owner == NULL) {
			if (root->node.parent == NULL || root->node.parent->type != DOM_DOCUMENT)
				return 0;
		} else if (root != owner) {
			return 0;
		}

		/* Nested in another scope, it must be in that one too. */
		if (scope->parent == NULL)
			return 1;
		for (outer = root; outer != NULL; outer = cascade_selector_parent(engine, outer)) {
			is_root = cascade_scope_root(engine, outer, scope->parent);
			if (!is_root)
				continue;
			inside = cascade_in_scope(engine, root, outer, scope->parent);
			if (inside)
				return 1;
		}
		return 0;
	}

	/* Each outer root the element is in (or none at the top). */
	saved = engine->work.scope_root;
	for (outer = root; outer != NULL; outer = cascade_selector_parent(engine, outer)) {
		if (scope->parent != NULL) {
			is_root = cascade_scope_root(engine, outer, scope->parent);
			if (!is_root)
				continue;
			inside = cascade_in_scope(engine, root, outer, scope->parent);
			if (!inside)
				continue;
			engine->work.scope_root = outer;
		}

		/* The root selectors, relative to that outer root (an element's root is the element's, whichever pseudo-element is being styled). */
		wanted = engine->work.pseudo_wanted;
		engine->work.pseudo_wanted = CSS_PSEUDO_ELEMENT_NONE;
		for (index = 0; index < scope->root_count; index++) {
			matches = cascade_candidate_matches(engine, root, &scope->roots[index]);
			if (matches) {
				engine->work.pseudo_wanted = wanted;
				engine->work.scope_root = saved;
				return 1;
			}
		}
		engine->work.pseudo_wanted = wanted;
		engine->work.scope_root = saved;

		/* At the top there is no outer root to try. */
		if (scope->parent == NULL)
			break;
	}

	/* The element is no root of the scope. */
	return 0;
}

/*
 * Tells whether an element under (or at) a root is in the scope: neither
 * it nor any element from it up to the root matches a limit (relative to
 * the root).
 */
static int
cascade_in_scope(
	struct css_engine *engine,
	struct dom_element *element,
	struct dom_element *root,
	const struct css_scope *scope)
{
	struct dom_element *between;
	struct dom_element *saved;
	size_t index;
	int matches;
	int wanted;

	/* No limits, nothing is excluded. */
	if (scope->limit_count == 0)
		return 1;

	/* The element and its ancestors up to the root itself (a limit of :scope excludes everything). */
	saved = engine->work.scope_root;
	engine->work.scope_root = root;
	wanted = engine->work.pseudo_wanted;
	engine->work.pseudo_wanted = CSS_PSEUDO_ELEMENT_NONE;
	for (between = element; between != NULL; between = cascade_selector_parent(engine, between)) {
		for (index = 0; index < scope->limit_count; index++) {
			matches = cascade_candidate_matches(engine, between, &scope->limits[index]);
			if (matches) {
				engine->work.pseudo_wanted = wanted;
				engine->work.scope_root = saved;
				return 0;
			}
		}
		if (between == root)
			break;
	}
	engine->work.pseudo_wanted = wanted;
	engine->work.scope_root = saved;

	/* No limit cuts the element off. */
	return 1;
}

/*
 * Gives the engine's candidates in rule order, then selector order: they
 * are runs in that order already, which are merged into the engine's
 * merged list (one run is given as it is, and a list of many runs is
 * sorted instead).
 */
static int
cascade_merge_runs(
	struct css_engine *engine,
	const struct css_index_entry **list,
	size_t *count)
{
	const struct css_index_entry *items;
	const struct css_index_entry *least;
	size_t starts[CASCADE_MERGE_RUNS];
	size_t ends[CASCADE_MERGE_RUNS];
	size_t runs;
	size_t run;
	size_t chosen;
	size_t position;
	uint64_t key;
	uint64_t best;
	int error;

	/* The runs, each as long as the order holds. */
	wb_vector_clear(&engine->work.merged);
	items = engine->work.candidates.items;
	runs = 0;
	for (position = 0; position < engine->work.candidates.count; position++) {
		if (position != 0 && cascade_entry_key(&items[position]) >= cascade_entry_key(&items[position - 1U]))
			continue;
		if (runs == CASCADE_MERGE_RUNS)
			break;
		if (runs != 0)
			ends[runs - 1U] = position;
		starts[runs++] = position;
	}
	if (runs != 0)
		ends[runs - 1U] = engine->work.candidates.count;

	/* Too many runs: the list is sorted where it is; one run is in order already. */
	*list = items;
	*count = engine->work.candidates.count;
	if (position < engine->work.candidates.count) {
		qsort(engine->work.candidates.items, engine->work.candidates.count, sizeof(struct css_index_entry), cascade_entry_compare);
		return 0;
	}
	if (runs <= 1)
		return 0;

	/* The least of the runs' first entries, one after another. */
	for (;;) {
		chosen = runs;
		best = 0;
		for (run = 0; run < runs; run++) {
			if (starts[run] == ends[run])
				continue;
			key = cascade_entry_key(&items[starts[run]]);
			if (chosen == runs || key < best) {
				chosen = run;
				best = key;
			}
		}
		if (chosen == runs)
			break;
		least = &items[starts[chosen]++];
		error = wb_vector_push(&engine->work.merged, least);
		if (error != 0)
			return ENOMEM;
	}

	/* Succeeded: the merged list holds every candidate in order. */
	*list = engine->work.merged.items;
	*count = engine->work.merged.count;
	return 0;
}

/* Gives an index entry's place in rule order, then selector order. */
static uint64_t
cascade_entry_key(
	const struct css_index_entry *entry)
{
	/* The rule, then the selector. */
	return (uint64_t)entry->rule << 32 | entry->selector;
}

/* Orders two index entries by rule, then selector. */
static int
cascade_entry_compare(
	const void *left,
	const void *right)
{
	const struct css_index_entry *a;
	const struct css_index_entry *b;

	/* Compares the rule, then the selector. */
	a = left;
	b = right;
	if (a->rule < b->rule)
		return -1;
	if (a->rule > b->rule)
		return 1;
	if (a->selector < b->selector)
		return -1;
	if (a->selector > b->selector)
		return 1;

	/* The same entry. */
	return 0;
}

/* Adds a rule's declarations with their origin, specificity and order. */
static int
cascade_add_declarations(
	struct wb_vector *matches,
	const struct css_declaration *declarations,
	size_t count,
	int origin,
	uint32_t specificity,
	uint32_t proximity,
	int layer,
	uint64_t order,
	const struct dom_node *tree)
{
	struct cascade_match match;
	size_t index;
	int error;

	/* Each declaration with its rank. */
	for (index = 0; index < count; index++) {
		match.scoped = tree != NULL;
		match.earlier = 0U;
		match.tree = tree;
		match.declaration = &declarations[index];
		match.specificity = specificity;
		match.proximity = proximity;
		match.layer = layer != 0 ? (uint32_t)layer : 0x40000000U;
		if (declarations[index].important)
			match.layer = layer != 0 ? 0x40000000U - (uint32_t)layer : 0U;

		/* A hint is below all the page's rules, those of the inner trees too. */
		if (layer == CASCADE_LAYER_HINT) {
			match.scoped = 1;
			match.layer = 0U;
		}
		match.order = order + (uint64_t)index;
		if (origin == CSS_ORIGIN_USER_AGENT) {
			match.rank = RANK_USER_AGENT;
			if (declarations[index].important)
				match.rank = RANK_USER_AGENT_IMPORTANT;
		} else {
			match.rank = RANK_AUTHOR;
			if (declarations[index].important)
				match.rank = RANK_AUTHOR_IMPORTANT;
		}

		/* Adds it. */
		error = wb_vector_push(matches, &match);
		if (error != 0)
			return ENOMEM;
	}

	/* Succeeded: the declarations are gathered. */
	return 0;
}

/* The list of the initial values of the registered custom properties that have one (the custom properties of an element with no parent). */
static int
cascade_registry_base(
	struct css_engine *engine,
	const struct css_custom **base)
{
	const struct cascade_registration *registrations;
	const struct css_property_rule *rule;
	struct css_custom draft;
	const struct css_custom *kept;
	size_t index;
	int error;

	kept = NULL;
	registrations = engine->registry.items;
	for (index = 0; index < engine->registry.count; index++) {
		rule = registrations[index].rule;
		if (rule->initial_count == 0 || cascade_registration_find(engine, rule->name) != rule)
			continue;
		memset(&draft, 0, sizeof(draft));
		draft.name = rule->name;
		draft.tokens = rule->initial;
		draft.count = rule->initial_count;
		draft.next = kept;
		error = cascade_custom_intern(engine, &draft, &kept);
		if (error != 0)
			return error;
	}
	*base = kept;
	return 0;
}

/* Makes a registered custom property's node take the value it has unset: its parent's when it inherits, else its initial value. */
static void
cascade_custom_unset(
	struct css_engine *engine,
	const struct css_property_rule *rule,
	const struct css_custom *inherited,
	struct css_custom *node)
{
	const struct css_custom *parent;

	node->invalid = 0;
	node->tokens = rule->initial;
	node->count = rule->initial_count;
	if (rule->inherits) {
		parent = cascade_custom_first(engine, inherited, node->name);
		node->tokens = parent != NULL ? parent->tokens : NULL;
		node->count = parent != NULL ? parent->count : 0;
		node->invalid = parent == NULL || parent->invalid;
		return;
	}
	node->invalid = rule->initial_count == 0;
}

/*
 * Gives the element its custom properties: its parent's list, with the
 * ones it declares in front (the last declaration of a name found first),
 * each with its var() references replaced; a property whose references
 * cannot be replaced is invalid.  The element's nodes are first made in a
 * draft arena; then, one by one from the parent's list on, each is replaced
 * by the node of the engine's arena that has the same content and the same
 * next node, or made there when there is none.  An element that is styled
 * again to the same properties so gets the same list.
 */
static int
cascade_customs(
	struct css_engine *engine,
	struct css_style *style,
	const struct cascade_match *matches,
	size_t count)
{
	const struct css_custom *inherited;
	struct wb_arena drafts;
	struct wb_vector owned;
	struct wb_vector made;
	struct wb_vector tokens;
	int error;

	/* The buffers of the work; an element with no parent starts from the initial values of the registered custom properties. */
	inherited = style->custom;
	if (inherited == NULL && engine->registry.count != 0) {
		error = cascade_registry_base(engine, &inherited);
		if (error != 0)
			return error;
		style->custom = inherited;
	}
	wb_arena_init(&drafts, 0);
	wb_vector_init(&owned, sizeof(struct css_custom *));
	wb_vector_init(&made, sizeof(struct css_custom *));
	wb_vector_init(&tokens, sizeof(struct css_token));
	error = cascade_customs_make(engine, style, matches, count, inherited, &drafts, &owned, &made, &tokens);

	/* A failure leaves the parent's list, not a draft that goes with the buffers. */
	if (error != 0)
		style->custom = inherited;

	/* The buffers are no longer needed. */
	wb_vector_release(&tokens);
	wb_vector_release(&made);
	wb_vector_release(&owned);
	wb_arena_release(&drafts);
	return error;
}

/*
 * Puts a custom property declaration in front of the element's list (the node is made in the draft arena and noted in made).  A CSS-wide
 * keyword is settled here (initial makes the property invalid, the others take the parent's value); any other value is noted in owned,
 * for its var() references to be replaced.
 */
static int
cascade_custom_declare(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_custom *inherited,
	struct wb_arena *drafts,
	struct wb_vector *owned,
	struct wb_vector *made,
	struct vm_string *name,
	const struct css_token *tokens,
	size_t count)
{
	const struct css_property_rule *rule;
	const struct css_custom *parent;
	struct css_custom *node;
	int keyword;
	int error;

	/* A node for the declaration, its tokens as written for now. */
	node = wb_arena_zalloc(drafts, sizeof(*node));
	if (node == NULL)
		return ENOMEM;

	/* The node is the list's first now. */
	node->name = name;
	node->tokens = tokens;
	node->count = count;
	node->next = style->custom;
	style->custom = node;
	error = wb_vector_push(made, &node);
	if (error != 0)
		return ENOMEM;

	/* A CSS-wide keyword is no value to replace: initial makes the property invalid, the others take the parent's. */
	keyword = cascade_custom_keyword(node->tokens, node->count);
	rule = keyword != 0 && engine->registry.count != 0 ? cascade_registration_find(engine, name) : NULL;
	if (rule != NULL && (keyword == 1 || (keyword == 3 && !rule->inherits))) {
		node->invalid = rule->initial_count == 0;
		node->tokens = rule->initial;
		node->count = rule->initial_count;
		return 0;
	}
	if (keyword == 1) {
		node->invalid = 1;
		node->tokens = NULL;
		node->count = 0;
		return 0;
	}
	if (keyword == 2 || keyword == 3) {
		parent = cascade_custom_lookup(inherited, node->name);
		node->tokens = NULL;
		node->count = 0;
		if (parent != NULL && !parent->invalid) {
			node->tokens = parent->tokens;
			node->count = parent->count;
		} else {
			node->invalid = 1;
		}
		return 0;
	}
	error = wb_vector_push(owned, &node);
	if (error != 0)
		return ENOMEM;
	return 0;
}

/* Makes the element's custom properties (the work of cascade_customs, with its buffers). */
static int
cascade_customs_make(
	struct css_engine *engine,
	struct css_style *style,
	const struct cascade_match *matches,
	size_t count,
	const struct css_custom *inherited,
	struct wb_arena *drafts,
	struct wb_vector *owned,
	struct wb_vector *made,
	struct wb_vector *tokens)
{
	const struct css_custom *kept;
	struct css_custom *node;
	struct css_custom **own;
	struct css_custom **drafted;
	struct css_token *copy;
	const struct css_declaration *shown;
	const struct cascade_registration *registrations;
	const struct css_property_rule *rule;
	const struct css_custom *parent;
	size_t index;
	size_t at;
	int held;
	int error;

	/* A registered property that does not inherit takes its initial value where the parent's is another. */
	registrations = engine->registry.items;
	for (index = 0; index < engine->registry.count; index++) {
		rule = registrations[index].rule;
		if (rule->inherits || cascade_registration_find(engine, rule->name) != rule)
			continue;
		parent = cascade_custom_first(engine, inherited, rule->name);
		if (parent == NULL ? rule->initial_count == 0 :
		    (rule->initial_count == 0 ? parent->invalid :
		    !parent->invalid && parent->count == rule->initial_count && cascade_tokens_same(parent->tokens, rule->initial, rule->initial_count)))
			continue;
		node = wb_arena_zalloc(drafts, sizeof(*node));
		if (node == NULL)
			return ENOMEM;
		node->name = rule->name;
		node->tokens = rule->initial;
		node->count = rule->initial_count;
		node->invalid = rule->initial_count == 0;
		node->next = style->custom;
		style->custom = node;
		error = wb_vector_push(made, &node);
		if (error != 0)
			return ENOMEM;
	}

	/* The element's own properties go in front of the inherited list, in cascade order. */
	for (index = 0; index < count; index++) {
		if (matches[index].declaration->property != CSS_PROP_CUSTOM)
			continue;
		error = cascade_custom_declare(engine, style, inherited, drafts, owned, made, matches[index].declaration->custom_name,
		    matches[index].declaration->raw, matches[index].declaration->raw_count);
		if (error != 0)
			return error;
	}

	/* The ones the element's animations show now come last, so that they win over the declared ones (but not over an !important one). */
	for (index = 0; engine->work.anim_custom_again && index < (size_t)engine->work.anim_custom_count; index++) {
		shown = engine->work.anim_customs[index];
		held = 0;
		for (at = 0; at < count; at++) {
			if (matches[at].declaration->property == CSS_PROP_CUSTOM && matches[at].declaration->important &&
			    vm_string_equal(matches[at].declaration->custom_name, shown->custom_name))
				held = 1;
		}
		if (held)
			continue;
		error = cascade_custom_declare(engine, style, inherited, drafts, owned, made, shown->custom_name, shown->raw, shown->raw_count);
		if (error != 0)
			return error;
	}

	/* An element that declares none shares its parent's list. */
	if (style->custom == inherited)
		return 0;

	/* Each own property's tokens, with their references replaced, copied into the draft arena. */
	own = owned->items;
	for (index = 0; index < owned->count; index++) {
		node = own[index];
		wb_vector_clear(tokens);
		error = cascade_substitute(engine, style->custom, inherited, node->tokens, node->count, 0, drafts, tokens);
		if (error == ENOMEM)
			return error;

		/* A reference that cannot be replaced makes the property invalid (a registered one, or one its syntax does not take, unset). */
		rule = engine->registry.count != 0 ? cascade_registration_find(engine, node->name) : NULL;
		if (rule != NULL && (error != 0 || !css_syntax_matches(rule->syntax, tokens->items, tokens->count))) {
			cascade_custom_unset(engine, rule, inherited, node);
			continue;
		}
		if (error != 0) {
			node->invalid = 1;
			node->tokens = NULL;
			node->count = 0;
			continue;
		}

		/* The replaced tokens (their text stays in the sheet or the engine's arena). */
		copy = NULL;
		if (tokens->count != 0) {
			copy = wb_arena_alloc(drafts, tokens->count * sizeof(*copy));
			if (copy == NULL)
				return ENOMEM;
			memcpy(copy, tokens->items, tokens->count * sizeof(*copy));
		}

		/* The node holds the replaced tokens. */
		node->tokens = copy;
		node->count = tokens->count;
	}

	/* The nodes of the engine's arena, from the parent's list on: the first draft is next to it, each next is the one before. */
	drafted = made->items;
	kept = inherited;
	for (index = 0; index < made->count; index++) {
		drafted[index]->next = kept;
		error = cascade_custom_intern(engine, drafted[index], &kept);
		if (error != 0)
			return error;
	}

	/* Succeeded: the element has its custom properties. */
	style->custom = kept;
	return 0;
}

/* What the lengths of a style's values relative to it are measured from (cascade_custom_mix, cascade_customs_computed). */
static void
cascade_custom_metrics(
	const struct css_engine *engine,
	const struct css_style *style,
	struct css_custom_metrics *metrics)
{
	float zoom;

	zoom = style->zoom_eff > 0.0f ? style->zoom_eff : 1.0f;
	metrics->font_size = style->font_size / zoom;
	metrics->root_font_size = engine->root_zoom > 0.0f ? engine->root_font_size / engine->root_zoom : engine->root_font_size;
	metrics->line_height = engine->work.line_px / zoom;
	metrics->viewport_width = engine->viewport_width;
	metrics->viewport_height = engine->viewport_height;
}

/* Tells whether two values have the same tokens by what they stand for: kind, number, delimiter and text (not where they were written). */
static int
cascade_tokens_alike(
	const struct css_token *left,
	size_t left_count,
	const struct css_token *right,
	size_t right_count)
{
	size_t index;

	if (left_count != right_count)
		return 0;
	for (index = 0; index < left_count; index++) {
		if (left[index].type != right[index].type || left[index].number != right[index].number ||
		    left[index].delim != right[index].delim || left[index].length != right[index].length)
			return 0;
		if (left[index].length != 0U && left[index].text != right[index].text &&
		    memcmp(left[index].text, right[index].text, left[index].length * sizeof(uint16_t)) != 0)
			return 0;
	}
	return 1;
}

/*
 * Gives the registered custom properties an element gives a value (the nodes of its list in front of the one it inherits) their computed
 * values (css_custom_computed), with its lengths measured from the element's font size: the ones it inherits already have theirs.  The
 * list is made again from the lowest node whose value changes up, each node through the engine's table, so that an element styled
 * again gets the same list.  A page with no registered custom property, and an element that gives none a value, cost nothing.
 */
static int
cascade_customs_computed(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_custom *inherited)
{
	const struct css_custom *few[CASCADE_CUSTOMS_COMPUTED];
	const struct css_custom **nodes;
	struct css_token computed[CSS_CUSTOM_COMPUTED_TOKENS];
	struct css_custom_metrics metrics;
	const struct css_property_rule *rule;
	const struct css_custom *node;
	const struct css_custom *kept;
	struct css_custom draft;
	struct wb_arena arena;
	size_t count;
	size_t made;
	size_t index;
	int converted;
	int changed;
	int error;

	if (engine->registry.count == 0 || style->custom == inherited)
		return 0;

	/* How many nodes the element has of its own. */
	count = 0;
	for (node = style->custom; node != NULL && node != inherited; node = node->next)
		count++;
	if (node != inherited)
		return 0;

	/* The element's own nodes, from the first: in the arena when there are more than the array holds (a page's root may have hundreds). */
	wb_arena_init(&arena, 0);
	nodes = few;
	if (count > CASCADE_CUSTOMS_COMPUTED) {
		nodes = wb_arena_alloc(&arena, count * sizeof(*nodes));
		if (nodes == NULL) {
			wb_arena_release(&arena);
			return ENOMEM;
		}
	}
	index = 0;
	for (node = style->custom; node != inherited; node = node->next)
		nodes[index++] = node;

	/* From the lowest up: a node whose value changes, and every node above it, is made again. */
	cascade_custom_metrics(engine, style, &metrics);
	kept = inherited;
	changed = 0;
	error = 0;
	for (index = count; index-- > 0 && error == 0;) {
		node = nodes[index];
		rule = node->invalid ? NULL : cascade_registration_find(engine, node->name);
		made = 0;
		converted = rule != NULL && rule->syntax != CSS_SYNTAX_ANY && rule->syntax != CSS_SYNTAX_OTHER &&
		    css_custom_computed(rule->syntax, node->tokens, node->count, &metrics, &arena, computed, &made) &&
		    !cascade_tokens_alike(computed, made, node->tokens, node->count);
		if (!converted && !changed) {
			kept = node;
			continue;
		}
		draft = *node;
		draft.next = kept;
		if (converted) {
			draft.tokens = computed;
			draft.count = made;
		}
		error = cascade_custom_intern(engine, &draft, &kept);
		changed = 1;
	}
	wb_arena_release(&arena);
	if (error != 0)
		return error;

	/* Succeeded: the list with the computed values. */
	style->custom = kept;
	return 0;
}

/* Tells whether two arrays of tokens are the same: their kind, extent, text and number. */
static int
cascade_tokens_same(
	const struct css_token *left,
	const struct css_token *right,
	size_t count)
{
	size_t index;

	/* Token by token. */
	for (index = 0; index < count; index++) {
		if (left[index].type != right[index].type ||
		    left[index].source_start != right[index].source_start ||
		    left[index].source_end != right[index].source_end ||
		    left[index].length != right[index].length ||
		    left[index].number != right[index].number ||
		    left[index].integer != right[index].integer ||
		    left[index].delim != right[index].delim ||
		    left[index].hash_is_id != right[index].hash_is_id)
			return 0;
		if (left[index].length != 0U && left[index].text != right[index].text &&
		    memcmp(left[index].text, right[index].text, left[index].length * sizeof(uint16_t)) != 0)
			return 0;
	}

	/* Succeeded: the same. */
	return 1;
}

/* Hashes a node by its name, its next node, its validity and its tokens (the names are atoms, so their pointers stand for them). */
static uint32_t
cascade_custom_hash(
	const struct css_custom *node)
{
	const struct css_token *token;
	uint64_t bits;
	double number;
	uint32_t hash;
	size_t index;

	/* The name, the next node, the validity and the count. */
	hash = wb_hash_bytes(&node->name, sizeof(node->name));
	hash = hash * 31U + wb_hash_bytes(&node->next, sizeof(node->next));
	hash = hash * 31U + (uint32_t)node->invalid;
	hash = hash * 31U + (uint32_t)node->count;

	/* Each token. */
	for (index = 0; index < node->count; index++) {
		token = &node->tokens[index];
		hash = hash * 31U + (uint32_t)token->type;
		hash = hash * 31U + (uint32_t)token->source_start;
		hash = hash * 31U + (uint32_t)token->source_end;
		hash = hash * 31U + (uint32_t)token->integer;
		hash = hash * 31U + token->delim;
		hash = hash * 31U + (uint32_t)token->hash_is_id;

		/* The number, with the two zeros alike. */
		number = token->number;
		if (number == 0.0)
			number = 0.0;
		memcpy(&bits, &number, sizeof(bits));
		hash = hash * 31U + (uint32_t)(bits & 0xffffffffU) + (uint32_t)(bits >> 32);

		/* The text. */
		if (token->length != 0U)
			hash = hash * 31U + wb_hash_units(token->text, token->length);
	}

	/* Succeeded: the hash. */
	return hash;
}

/*
 * Gives the node of the engine's arena that has a draft's content and next
 * node, making it when there is none.  The lists of the nodes end in NULL, so
 * two nodes with the same content and the same next node are the same list.
 */
static int
cascade_custom_intern(
	struct css_engine *engine,
	const struct css_custom *draft,
	const struct css_custom **kept)
{
	struct cascade_custom_slot *slots;
	struct cascade_custom_slot *slot;
	struct css_custom *node;
	const struct css_custom *found;
	size_t capacity;
	size_t index;
	size_t place;
	uint32_t hash;
	int error;

	/* The table of custom property nodes is shared by the lanes of the engine: the lookup and the insert are one turn. */
	cascade_lock_enter(engine);
	error = 0;

	/* A node met before is the one kept. */
	hash = cascade_custom_hash(draft);
	if (engine->home->custom_capacity != 0U) {
		place = hash & (engine->home->custom_capacity - 1U);
		while (engine->home->custom_slots[place].node != NULL) {
			slot = &engine->home->custom_slots[place];
			found = slot->node;
			if (slot->hash == hash && found->next == draft->next &&
			    found->invalid == draft->invalid && found->count == draft->count &&
			    (found->name == draft->name || vm_string_equal(found->name, draft->name)) &&
			    cascade_tokens_same(found->tokens, draft->tokens, draft->count)) {
				*kept = found;
				goto done;
			}
			place = (place + 1U) & (engine->home->custom_capacity - 1U);
		}
	}

	/* The table grows before it is half full; its places are taken in again by their hashes. */
	if ((engine->home->custom_count + 1U) * 2U > engine->home->custom_capacity) {
		capacity = engine->home->custom_capacity == 0U ? 256U : engine->home->custom_capacity * 2U;
		slots = calloc(capacity, sizeof(*slots));
		if (slots == NULL) {
			error = ENOMEM;
			goto done;
		}
		for (index = 0; index < engine->home->custom_capacity; index++) {
			if (engine->home->custom_slots[index].node == NULL)
				continue;
			place = engine->home->custom_slots[index].hash & (capacity - 1U);
			while (slots[place].node != NULL)
				place = (place + 1U) & (capacity - 1U);
			slots[place] = engine->home->custom_slots[index];
		}
		free(engine->home->custom_slots);
		engine->home->custom_slots = slots;
		engine->home->custom_capacity = capacity;
	}

	/* The new node, in the engine's arena. */
	node = cascade_arena_take(engine, sizeof(*node));
	if (node == NULL) {
		error = ENOMEM;
		goto done;
	}
	memset(node, 0, sizeof(*node));
	node->name = draft->name;
	node->invalid = draft->invalid;
	node->next = draft->next;
	node->count = draft->count;
	error = cascade_keep_tokens(engine, draft->tokens, draft->count, &node->tokens);
	if (error != 0)
		goto done;

	/* It goes in the first free place of its hash. */
	place = hash & (engine->home->custom_capacity - 1U);
	while (engine->home->custom_slots[place].node != NULL)
		place = (place + 1U) & (engine->home->custom_capacity - 1U);
	engine->home->custom_slots[place].node = node;
	engine->home->custom_slots[place].hash = hash;
	engine->home->custom_count++;

	/* Succeeded: the node. */
	*kept = node;

done:
	cascade_lock_leave(engine);

	/* Whether the node was found or made. */
	return error;
}

/*
 * Appends tokens to a buffer with every var(--name[, fallback]) replaced
 * by the named property's tokens from a custom property list (its own
 * references replaced in turn, up to a depth that stops a cycle), or by
 * the fallback.  Returns EINVAL when a reference has neither.  With an
 * engine, the list from shared on is one of the engine's
 * (cascade_custom_intern, which stay as long as the engine), and its names
 * are looked up through the engine's memo; without one, the list is
 * walked.
 */
static int
cascade_substitute(
	struct css_engine *engine,
	const struct css_custom *list,
	const struct css_custom *shared,
	const struct css_token *tokens,
	size_t count,
	int depth,
	struct wb_arena *texts,
	struct wb_vector *out)
{
	const struct css_custom *node;
	size_t index;
	size_t end;
	size_t name_index;
	size_t fallback;
	int nesting;
	int is_var;
	int is_env;
	int is_attr;
	int is_if;
	int error;

	/* A reference too deep is a cycle. */
	if (depth > CASCADE_VAR_DEPTH)
		return EINVAL;

	/* Copies token by token, replacing each var(). */
	index = 0;
	while (index < count) {
		is_var = 0;
		is_env = 0;
		is_attr = 0;
		is_if = 0;
		if (tokens[index].type == CSS_TOKEN_FUNCTION) {
			is_var = css_ident_equal(&tokens[index], "var");
			is_env = css_ident_equal(&tokens[index], "env");
			is_attr = css_ident_equal(&tokens[index], "attr");
			is_if = css_ident_equal(&tokens[index], "if");
		}
		if (!is_var && !is_env && !is_attr && !is_if) {
			error = wb_vector_push(out, &tokens[index]);
			if (error != 0)
				return ENOMEM;
			index++;
			continue;
		}

		/* The reference's closing parenthesis. */
		end = index + 1U;
		nesting = 1;
		while (end < count) {
			if (tokens[end].type == CSS_TOKEN_FUNCTION || tokens[end].type == CSS_TOKEN_OPEN_PAREN)
				nesting++;
			if (tokens[end].type == CSS_TOKEN_CLOSE_PAREN)
				nesting--;
			if (nesting == 0)
				break;
			end++;
		}

		/* env() and attr() put in what the window or the element has, else their fallback. */
		if (is_env || is_attr || is_if) {
			if (is_env)
				error = cascade_substitute_env(engine, list, shared, tokens + index + 1U, end - index - 1U, depth, texts, out);
			else if (is_attr)
				error = cascade_substitute_attr(engine, list, shared, tokens + index + 1U, end - index - 1U, depth, texts, out);
			else
				error = cascade_substitute_if(engine, list, shared, tokens + index + 1U, end - index - 1U, depth, texts, out);
			if (error != 0)
				return error;
			index = end + 1U;
			continue;
		}

		/* The name, and the fallback after a comma. */
		name_index = index + 1U;
		while (name_index < end && tokens[name_index].type == CSS_TOKEN_WHITESPACE)
			name_index++;
		if (name_index >= end || tokens[name_index].type != CSS_TOKEN_IDENT)
			return EINVAL;
		fallback = name_index + 1U;
		while (fallback < end && tokens[fallback].type == CSS_TOKEN_WHITESPACE)
			fallback++;
		if (fallback < end && tokens[fallback].type != CSS_TOKEN_COMMA)
			return EINVAL;

		/* The named property, when the list has a valid one. */
		node = cascade_custom_cached(engine, list, shared, &tokens[name_index]);
		if (node != NULL) {
			error = cascade_substitute(engine, list, shared, node->tokens, node->count, depth + 1, texts, out);
		} else if (fallback < end) {
			error = cascade_substitute(engine, list, shared, tokens + fallback + 1U, end - fallback - 1U, depth + 1, texts, out);
		} else {
			error = EINVAL;
		}

		/* A reference that could not be replaced spoils the value. */
		if (error != 0)
			return error;

		/* Past the reference. */
		index = end + 1U;
	}

	/* Succeeded: the tokens are appended. */
	return 0;
}

/*
 * Puts in the value of an if() (its arguments, up to the closing
 * parenthesis): the value of the first branch whose condition holds, with
 * its own substitutions made.  EINVAL when no condition holds (the value is
 * then invalid, as a reference that cannot be replaced) or a branch does
 * not read.
 */
static int
cascade_substitute_if(
	struct css_engine *engine,
	const struct css_custom *list,
	const struct css_custom *shared,
	const struct css_token *tokens,
	size_t count,
	int depth,
	struct wb_arena *texts,
	struct wb_vector *out)
{
	size_t start;
	size_t index;
	size_t colon;
	size_t first;
	size_t last;
	int nesting;
	int holds;
	int error;
	int type;

	/* Branch by branch, up to the first that holds. */
	start = 0;
	while (start < count) {
		colon = count;
		nesting = 0;
		for (index = start; index < count; index++) {
			type = tokens[index].type;
			if (type == CSS_TOKEN_FUNCTION || type == CSS_TOKEN_OPEN_PAREN || type == CSS_TOKEN_OPEN_SQUARE || type == CSS_TOKEN_OPEN_CURLY)
				nesting++;
			else if ((type == CSS_TOKEN_CLOSE_PAREN || type == CSS_TOKEN_CLOSE_SQUARE || type == CSS_TOKEN_CLOSE_CURLY) && nesting > 0)
				nesting--;
			else if (nesting == 0 && type == CSS_TOKEN_SEMICOLON)
				break;
			else if (nesting == 0 && type == CSS_TOKEN_COLON && colon == count)
				colon = index;
		}

		/* Whitespace after the last semicolon ends the branches. */
		if (colon == count) {
			for (first = start; first < index && tokens[first].type == CSS_TOKEN_WHITESPACE; first++)
				continue;
			if (first != index)
				return EINVAL;
			break;
		}

		/* The condition. */
		first = start;
		last = colon;
		while (first < last && tokens[first].type == CSS_TOKEN_WHITESPACE)
			first++;
		while (last > first && tokens[last - 1U].type == CSS_TOKEN_WHITESPACE)
			last--;
		error = 0;
		if (last == first + 1U && tokens[first].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[first], "else"))
			holds = 1;
		else
			holds = cascade_if_condition(engine, list, shared, tokens + first, last - first, depth + 1, texts, 0, &error);
		if (error != 0)
			return error;

		/* The value of the branch that holds, without the whitespace at its ends. */
		if (holds == 1) {
			first = colon + 1U;
			last = index;
			while (first < last && tokens[first].type == CSS_TOKEN_WHITESPACE)
				first++;
			while (last > first && tokens[last - 1U].type == CSS_TOKEN_WHITESPACE)
				last--;
			return cascade_substitute(engine, list, shared, tokens + first, last - first, depth + 1, texts, out);
		}
		start = index + 1U;
	}

	/* No condition held. */
	return EINVAL;
}

/*
 * Evaluates an if() condition (or, with style nonzero, a condition inside
 * style()): not and one test, or tests joined by and or by or.  1 when it
 * holds, 0 when it does not, -1 when it is unknown (a test this does not
 * know, or a condition that does not read); not and the joins keep an
 * unknown as such unless the other tests decide.  *error is set only for
 * ENOMEM.
 */
static int
cascade_if_condition(
	struct css_engine *engine,
	const struct css_custom *list,
	const struct css_custom *shared,
	const struct css_token *tokens,
	size_t count,
	int depth,
	struct wb_arena *texts,
	int style,
	int *error)
{
	size_t index;
	size_t end;
	int negate;
	int joiner;
	int result;
	int test;
	int joined;

	if (depth > CASCADE_VAR_DEPTH)
		return -1;
	index = 0;
	while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	negate = 0;
	if (index < count && tokens[index].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[index], "not")) {
		negate = 1;
		index++;
	}
	joiner = 0;
	result = -1;
	joined = 0;
	for (;;) {
		/* One test: a function or a block in parentheses. */
		while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		if (index >= count || (tokens[index].type != CSS_TOKEN_FUNCTION && tokens[index].type != CSS_TOKEN_OPEN_PAREN))
			return -1;
		end = cascade_function_end(tokens, count, index);
		if (end >= count)
			return -1;
		test = cascade_if_test(engine, list, shared, tokens + index, end - index + 1U, depth, texts, style, error);
		if (*error != 0)
			return -1;

		/* Joined with the ones before (false decides an and, true an or). */
		if (!joined)
			result = test;
		else if (joiner == 1)
			result = (result == 0 || test == 0) ? 0 : (result == 1 && test == 1) ? 1 : -1;
		else
			result = (result == 1 || test == 1) ? 1 : (result == 0 && test == 0) ? 0 : -1;
		joined = 1;

		/* An and or an or (the same one each time) before the next test, or the end. */
		index = end + 1U;
		while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		if (index >= count)
			break;
		if (negate || tokens[index].type != CSS_TOKEN_IDENT)
			return -1;
		test = css_ident_equal(&tokens[index], "and") ? 1 : css_ident_equal(&tokens[index], "or") ? 2 : 0;
		if (test == 0 || (joiner != 0 && joiner != test))
			return -1;
		joiner = test;
		index++;
	}
	if (negate && result >= 0)
		result = !result;
	return result;
}

/*
 * Evaluates one test of an if() condition (the function or the block, with
 * its closing parenthesis): media(), supports() and style(), or a condition
 * in parentheses; inside style() a block is a style query.  Another
 * function is unknown (-1).
 */
static int
cascade_if_test(
	struct css_engine *engine,
	const struct css_custom *list,
	const struct css_custom *shared,
	const struct css_token *tokens,
	size_t count,
	int depth,
	struct wb_arena *texts,
	int style,
	int *error)
{
	int holds;
	int status;

	if (tokens[0].type == CSS_TOKEN_OPEN_PAREN) {
		if (style)
			return cascade_if_style(engine, list, shared, tokens + 1, count - 2U, depth + 1, texts, error);
		return cascade_if_condition(engine, list, shared, tokens + 1, count - 2U, depth + 1, texts, 0, error);
	}
	if (style)
		return -1;
	if (css_ident_equal(&tokens[0], "media"))
		return cascade_if_media(engine, tokens + 1, count - 2U, texts, error);
	if (css_ident_equal(&tokens[0], "style"))
		return cascade_if_style(engine, list, shared, tokens + 1, count - 2U, depth + 1, texts, error);
	if (css_ident_equal(&tokens[0], "supports")) {
		if (engine == NULL)
			return -1;
		holds = 0;
		status = css_supports_tokens(engine->heap, tokens + 1, count - 2U, &holds);
		if (status == ENOMEM)
			*error = ENOMEM;
		return status == 0 && holds != 0;
	}
	return -1;
}

/*
 * Evaluates the argument of media(): a media feature (put in parentheses)
 * or a media condition, in the engine's environment.  Unknown without an
 * engine; false when it does not read.
 */
static int
cascade_if_media(
	struct css_engine *engine,
	const struct css_token *tokens,
	size_t count,
	struct wb_arena *texts,
	int *error)
{
	struct css_media *media;
	struct css_token *wrapped;
	size_t first;
	int status;

	if (engine == NULL)
		return -1;
	first = 0;
	while (first < count && tokens[first].type == CSS_TOKEN_WHITESPACE)
		first++;
	if (first >= count)
		return 0;

	/* A feature without its parentheses gets them. */
	if (tokens[first].type != CSS_TOKEN_OPEN_PAREN && !(tokens[first].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[first], "not"))) {
		wrapped = wb_arena_alloc(texts, (count + 2U) * sizeof(*wrapped));
		if (wrapped == NULL) {
			*error = ENOMEM;
			return -1;
		}
		memset(&wrapped[0], 0, sizeof(wrapped[0]));
		wrapped[0].type = CSS_TOKEN_OPEN_PAREN;
		memcpy(wrapped + 1, tokens, count * sizeof(*wrapped));
		memset(&wrapped[count + 1U], 0, sizeof(wrapped[0]));
		wrapped[count + 1U].type = CSS_TOKEN_CLOSE_PAREN;
		tokens = wrapped;
		count += 2U;
	}

	/* A list without a query that reads is false here (an empty @media list would hold). */
	media = NULL;
	status = css_media_parse(texts, tokens, count, NULL, &media);
	if (status == ENOMEM) {
		*error = ENOMEM;
		return -1;
	}
	if (status != 0 || media == NULL || media->query_count == 0)
		return 0;
	return css_engine_media_holds(engine, media);
}

/*
 * Evaluates the argument of style(): a custom property's name (which holds
 * when the element has the property) or a name, a colon and a value (which
 * holds when the property's value, substituted, has the same tokens as the
 * value, substituted), or a condition of such queries in parentheses.
 */
static int
cascade_if_style(
	struct css_engine *engine,
	const struct css_custom *list,
	const struct css_custom *shared,
	const struct css_token *tokens,
	size_t count,
	int depth,
	struct wb_arena *texts,
	int *error)
{
	const struct css_custom *node;
	struct wb_vector wanted;
	struct wb_vector have;
	const struct css_token *left;
	const struct css_token *right;
	size_t name;
	size_t at;
	size_t last;
	size_t lfirst;
	size_t llast;
	size_t rfirst;
	size_t rlast;
	size_t index;
	int status;
	int holds;

	if (depth > CASCADE_VAR_DEPTH)
		return -1;
	name = 0;
	while (name < count && tokens[name].type == CSS_TOKEN_WHITESPACE)
		name++;
	last = count;
	while (last > name && tokens[last - 1U].type == CSS_TOKEN_WHITESPACE)
		last--;
	if (name >= last)
		return -1;

	/* Not a custom property's name: a condition of queries. */
	if (tokens[name].type != CSS_TOKEN_IDENT || tokens[name].length < 3U || tokens[name].text[0] != '-' || tokens[name].text[1] != '-')
		return cascade_if_condition(engine, list, shared, tokens + name, last - name, depth, texts, 1, error);

	/* The property the element has. */
	node = cascade_custom_cached(engine, list, shared, &tokens[name]);
	at = name + 1U;
	while (at < last && tokens[at].type == CSS_TOKEN_WHITESPACE)
		at++;
	if (at >= last)
		return node != NULL;
	if (tokens[at].type != CSS_TOKEN_COLON)
		return -1;
	if (node == NULL)
		return 0;

	/* Both values substituted; one that cannot be is false. */
	wb_vector_init(&wanted, sizeof(struct css_token));
	wb_vector_init(&have, sizeof(struct css_token));
	status = cascade_substitute(engine, list, shared, tokens + at + 1U, last - at - 1U, depth + 1, texts, &wanted);
	if (status == 0)
		status = cascade_substitute(engine, list, shared, node->tokens, node->count, depth + 1, texts, &have);
	holds = 0;
	if (status == 0) {
		left = wanted.items;
		right = have.items;
		lfirst = 0;
		llast = wanted.count;
		while (lfirst < llast && left[lfirst].type == CSS_TOKEN_WHITESPACE)
			lfirst++;
		while (llast > lfirst && left[llast - 1U].type == CSS_TOKEN_WHITESPACE)
			llast--;
		rfirst = 0;
		rlast = have.count;
		while (rfirst < rlast && right[rfirst].type == CSS_TOKEN_WHITESPACE)
			rfirst++;
		while (rlast > rfirst && right[rlast - 1U].type == CSS_TOKEN_WHITESPACE)
			rlast--;
		holds = cascade_tokens_alike(left + lfirst, llast - lfirst, right + rfirst, rlast - rfirst);
		for (index = 0; holds && index < llast - lfirst; index++) {
			if (left[lfirst + index].integer != right[rfirst + index].integer)
				holds = 0;
			if (left[lfirst + index].type == CSS_TOKEN_WHITESPACE &&
			    left[lfirst + index].source_end - left[lfirst + index].source_start !=
			    right[rfirst + index].source_end - right[rfirst + index].source_start)
				holds = 0;
		}
	}
	wb_vector_release(&have);
	wb_vector_release(&wanted);
	if (status == ENOMEM) {
		*error = ENOMEM;
		return -1;
	}
	return holds;
}

/*
 * Puts in the value of an env() (its arguments, up to the closing
 * parenthesis): the window has no inset of its own, so the safe areas and
 * the keyboard's inset are 0px and the text scale is 1; another name, or a
 * name with indexes, takes the fallback after the comma.  EINVAL when there
 * is none.
 */
static int
cascade_substitute_env(
	struct css_engine *engine,
	const struct css_custom *list,
	const struct css_custom *shared,
	const struct css_token *tokens,
	size_t count,
	int depth,
	struct wb_arena *texts,
	struct wb_vector *out)
{
	static const char *const zero_names[] = {
		"safe-area-inset-top", "safe-area-inset-right", "safe-area-inset-bottom", "safe-area-inset-left",
		"safe-area-max-inset-top", "safe-area-max-inset-right", "safe-area-max-inset-bottom", "safe-area-max-inset-left",
		"keyboard-inset-top", "keyboard-inset-right", "keyboard-inset-bottom", "keyboard-inset-left",
		"keyboard-inset-width", "keyboard-inset-height",
	};
	static const uint16_t px_text[] = { 'p', 'x' };
	struct css_token value;
	size_t name;
	size_t at;
	size_t which;
	size_t unit;
	int indexed;
	int known;

	/* The name, any indexes after it, and the comma before the fallback. */
	name = 0;
	while (name < count && tokens[name].type == CSS_TOKEN_WHITESPACE)
		name++;
	if (name >= count || tokens[name].type != CSS_TOKEN_IDENT)
		return EINVAL;
	at = name + 1U;
	indexed = 0;
	while (at < count && (tokens[at].type == CSS_TOKEN_WHITESPACE || (tokens[at].type == CSS_TOKEN_NUMBER && tokens[at].integer))) {
		if (tokens[at].type == CSS_TOKEN_NUMBER)
			indexed = 1;
		at++;
	}
	if (at < count && tokens[at].type != CSS_TOKEN_COMMA)
		return EINVAL;

	/* A name the window has (case-sensitive, as a custom identifier is). */
	memset(&value, 0, sizeof(value));
	known = 0;
	for (which = 0; !indexed && !known && which < sizeof(zero_names) / sizeof(zero_names[0]); which++) {
		if (strlen(zero_names[which]) != tokens[name].length)
			continue;
		for (unit = 0; unit < tokens[name].length && tokens[name].text[unit] == (uint16_t)zero_names[which][unit]; unit++)
			continue;
		if (unit == tokens[name].length) {
			known = 1;
			value.type = CSS_TOKEN_DIMENSION;
			value.text = px_text;
			value.length = 2;
			value.integer = 1;
		}
	}
	if (!indexed && !known && tokens[name].length == 20U) {
		for (unit = 0; unit < 20U && tokens[name].text[unit] == (uint16_t)"preferred-text-scale"[unit]; unit++)
			continue;
		if (unit == 20U) {
			known = 1;
			value.type = CSS_TOKEN_NUMBER;
			value.number = 1.0;
			value.integer = 1;
		}
	}
	if (known)
		return wb_vector_push(out, &value) != 0 ? ENOMEM : 0;

	/* Else the fallback, which may have substitutions of its own. */
	if (at >= count)
		return EINVAL;
	return cascade_substitute(engine, list, shared, tokens + at + 1U, count - at - 1U, depth + 1, texts, out);
}

/*
 * Puts in the value of an attr() (its arguments, up to the closing
 * parenthesis) as the element being styled has the attribute: a string
 * without a type (or with raw-string), a number with the unit given, or the
 * attribute's value parsed as the syntax of type() says.  An attribute
 * that is absent or does not parse takes the fallback after the comma; an
 * absent one without it is an empty string when it would be a string.
 * The texts made are in the arena.  EINVAL when nothing can be put in.
 */
static int
cascade_substitute_attr(
	struct css_engine *engine,
	const struct css_custom *list,
	const struct css_custom *shared,
	const struct css_token *tokens,
	size_t count,
	int depth,
	struct wb_arena *texts,
	struct wb_vector *out)
{
	const struct dom_element *element;
	const struct vm_string *found;
	const struct css_token *unit_token;
	struct css_token *parsed;
	struct css_token value;
	uint16_t *copy;
	size_t parsed_count;
	size_t name;
	size_t at;
	size_t close;
	size_t first;
	size_t last;
	size_t index;
	int syntaxes[4];
	size_t syntax_count;
	size_t which;
	int kind;
	int matched;
	int error;

	/* The name. */
	name = 0;
	while (name < count && tokens[name].type == CSS_TOKEN_WHITESPACE)
		name++;
	if (name >= count || tokens[name].type != CSS_TOKEN_IDENT)
		return EINVAL;

	/* The type: none or raw-string (0), a unit (1), or type() (2). */
	at = name + 1U;
	while (at < count && tokens[at].type == CSS_TOKEN_WHITESPACE)
		at++;
	kind = 0;
	syntax_count = 0;
	unit_token = NULL;
	if (at < count && tokens[at].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[at], "type")) {
		close = cascade_function_end(tokens, count, at);
		if (close >= count)
			return EINVAL;

		/* A syntax this cannot read gives no value, so that the fallback is used. */
		if (cascade_attr_syntax(tokens + at + 1U, close - at - 1U, syntaxes, &syntax_count) != 0)
			syntax_count = 0;
		kind = 2;
		at = close + 1U;
	} else if (at < count && tokens[at].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[at], "raw-string")) {
		at++;
	} else if (at < count && (tokens[at].type == CSS_TOKEN_IDENT || (tokens[at].type == CSS_TOKEN_DELIM && tokens[at].delim == '%'))) {
		kind = 1;
		unit_token = &tokens[at];
		at++;
	}
	while (at < count && tokens[at].type == CSS_TOKEN_WHITESPACE)
		at++;
	if (at < count && tokens[at].type != CSS_TOKEN_COMMA)
		return EINVAL;

	/* The element's attribute of no namespace by that name (ASCII letters in any case). */
	found = NULL;
	element = engine != NULL ? engine->work.current : NULL;
	if (engine != NULL)
		engine->work.share_taint |= CASCADE_SHARE_ATTRIBUTE;
	for (index = 0; element != NULL && found == NULL && index < element->attribute_count; index++) {
		if (element->attributes[index].ns == DOM_NS_NONE && cascade_name_same(&tokens[name], element->attributes[index].name))
			found = element->attributes[index].value;
	}

	/* An absent attribute without a fallback is an empty string, when a string is what it gives. */
	memset(&value, 0, sizeof(value));
	if (found == NULL && kind == 0 && at >= count) {
		value.type = CSS_TOKEN_STRING;
		return wb_vector_push(out, &value) != 0 ? ENOMEM : 0;
	}

	/* The attribute's characters, in the arena. */
	if (found != NULL) {
		copy = NULL;
		if (found->length != 0) {
			copy = wb_arena_alloc(texts, found->length * sizeof(uint16_t));
			if (copy == NULL)
				return ENOMEM;
			for (index = 0; index < found->length; index++)
				copy[index] = vm_string_at(found, index);
		}

		/* A string as it is. */
		if (kind == 0) {
			value.type = CSS_TOKEN_STRING;
			value.text = copy;
			value.length = found->length;
			return wb_vector_push(out, &value) != 0 ? ENOMEM : 0;
		}

		/* Else its tokens, without the whitespace at their ends. */
		parsed = NULL;
		parsed_count = 0;
		if (found->length != 0) {
			error = css_tokenize(texts, copy, found->length, &parsed, &parsed_count);
			if (error != 0)
				return error;
		}
		first = 0;
		last = parsed_count;
		while (first < last && parsed[first].type == CSS_TOKEN_WHITESPACE)
			first++;
		while (last > first && (parsed[last - 1U].type == CSS_TOKEN_WHITESPACE || parsed[last - 1U].type == CSS_TOKEN_EOF))
			last--;

		/* A number with the unit given. */
		if (kind == 1 && last == first + 1U && parsed[first].type == CSS_TOKEN_NUMBER &&
		    (unit_token->type == CSS_TOKEN_DELIM || css_unit_known(unit_token))) {
			value.number = parsed[first].number;
			value.integer = parsed[first].integer;
			if (unit_token->type == CSS_TOKEN_DELIM) {
				value.type = CSS_TOKEN_PERCENTAGE;
			} else {
				value.type = CSS_TOKEN_DIMENSION;
				value.text = unit_token->text;
				value.length = unit_token->length;
			}
			return wb_vector_push(out, &value) != 0 ? ENOMEM : 0;
		}

		/* A value of one of the syntaxes type() names (not one that would substitute again). */
		matched = 0;
		for (which = 0; kind == 2 && last > first && !matched && which < syntax_count; which++)
			matched = css_syntax_matches(syntaxes[which], parsed + first, last - first);
		if (matched) {
			for (index = first; index < last; index++) {
				if (parsed[index].type == CSS_TOKEN_FUNCTION &&
				    (css_ident_equal(&parsed[index], "var") || css_ident_equal(&parsed[index], "env") || css_ident_equal(&parsed[index], "attr")))
					break;
			}
			if (index == last) {
				for (index = first; index < last; index++) {
					if (wb_vector_push(out, &parsed[index]) != 0)
						return ENOMEM;
				}
				return 0;
			}
		}
	}

	/* Else the fallback, which may have substitutions of its own. */
	if (at >= count)
		return EINVAL;
	return cascade_substitute(engine, list, shared, tokens + at + 1U, count - at - 1U, depth + 1, texts, out);
}

/*
 * Reads the syntax inside type(): * or one or more <name>s of a kind a registered property can have, separated by |.
 * EINVAL for another.
 */
static int
cascade_attr_syntax(
	const struct css_token *tokens,
	size_t count,
	int *syntaxes,
	size_t *syntax_count)
{
	static const struct {
		const char *name;
		int kind;
	} names[] = {
		{ "number", CSS_SYNTAX_NUMBER }, { "integer", CSS_SYNTAX_INTEGER }, { "length", CSS_SYNTAX_LENGTH },
		{ "percentage", CSS_SYNTAX_PERCENTAGE }, { "length-percentage", CSS_SYNTAX_LENGTH_PERCENTAGE },
		{ "color", CSS_SYNTAX_COLOR }, { "angle", CSS_SYNTAX_ANGLE }, { "time", CSS_SYNTAX_TIME },
	};
	size_t first;
	size_t last;
	size_t which;
	size_t found;
	size_t at;

	*syntax_count = 0;
	first = 0;
	last = count;
	while (first < last && tokens[first].type == CSS_TOKEN_WHITESPACE)
		first++;
	while (last > first && tokens[last - 1U].type == CSS_TOKEN_WHITESPACE)
		last--;
	if (last == first + 1U && tokens[first].type == CSS_TOKEN_DELIM && tokens[first].delim == '*') {
		syntaxes[0] = CSS_SYNTAX_ANY;
		*syntax_count = 1;
		return 0;
	}

	/* <name> { | <name> }, up to as many as there is room for. */
	at = first;
	for (;;) {
		if (*syntax_count >= 4U || at + 3U > last || tokens[at].type != CSS_TOKEN_DELIM || tokens[at].delim != '<' ||
		    tokens[at + 1U].type != CSS_TOKEN_IDENT || tokens[at + 2U].type != CSS_TOKEN_DELIM || tokens[at + 2U].delim != '>')
			break;
		found = sizeof(names) / sizeof(names[0]);
		for (which = 0; which < sizeof(names) / sizeof(names[0]); which++) {
			if (css_ident_equal(&tokens[at + 1U], names[which].name))
				found = which;
		}
		if (found == sizeof(names) / sizeof(names[0]))
			break;
		syntaxes[*syntax_count] = names[found].kind;
		(*syntax_count)++;
		at += 3U;
		while (at < last && tokens[at].type == CSS_TOKEN_WHITESPACE)
			at++;
		if (at == last)
			return 0;
		if (tokens[at].type != CSS_TOKEN_DELIM || tokens[at].delim != '|')
			break;
		at++;
		while (at < last && tokens[at].type == CSS_TOKEN_WHITESPACE)
			at++;
	}
	*syntax_count = 0;
	return EINVAL;
}

/*
 * Tells whether two lists of custom properties hold the same: the same
 * names, the same validity and the same tokens (their kind, extent, text and
 * number), in the same order.  A list the two share from some node on is the
 * same from there.
 */
static int
cascade_customs_equal(
	const struct css_custom *left,
	const struct css_custom *right)
{
	/* Node by node, until the lists meet or end. */
	while (left != right) {
		if (left == NULL || right == NULL)
			return 0;
		if (left->count != right->count || left->invalid != right->invalid)
			return 0;
		if (left->name != right->name && !vm_string_equal(left->name, right->name))
			return 0;

		/* The tokens. */
		if (!cascade_tokens_same(left->tokens, right->tokens, left->count))
			return 0;
		left = left->next;
		right = right->next;
	}

	/* Both ended, or both are the same list from here. */
	return 1;
}

/* Finds the valid custom property a name token names in a list (NULL when it has none). */
static const struct css_custom *
cascade_custom_find(
	const struct css_custom *list,
	const struct css_token *name)
{
	const struct css_custom *node;
	int same;

	/* The first node of the name is the one that wins. */
	for (node = list; node != NULL; node = node->next) {
		same = vm_string_equal_units(node->name, name->text, name->length);
		if (!same)
			continue;

		/* An invalid property is as good as none. */
		if (node->invalid)
			return NULL;
		return node;
	}

	/* No property of the name. */
	return NULL;
}

/*
 * Finds a custom property by name in a list, as cascade_custom_find does,
 * by the name's atom (the names of the properties are atoms; a name no
 * atom has is no property's): the nodes before shared are walked, and
 * shared, one of the engine's lists, is looked up through the engine's
 * memo (engine NULL: the whole list is walked by the characters).  The
 * memo keeps the first node of a name a list of the engine's has, by the
 * list and the name.
 */
static const struct css_custom *
cascade_custom_cached(
	struct css_engine *engine,
	const struct css_custom *list,
	const struct css_custom *shared,
	const struct css_token *name)
{
	const struct css_custom *node;
	const struct vm_string *atom;

	/* Without the memo, the list is walked. */
	if (engine == NULL)
		return cascade_custom_find(list, name);

	/* The name's atom. */
	atom = css_atom_find_units(engine->heap, name->text, name->length);
	if (atom == NULL)
		return NULL;

	/* The nodes in front of the engine's list. */
	for (node = list; node != shared && node != NULL; node = node->next) {
		if (node->name != atom)
			continue;
		if (node->invalid)
			return NULL;
		return node;
	}

	/* The engine's list, through the memo. */
	node = cascade_custom_first(engine, shared, atom);

	/* An invalid property is as good as none. */
	if (node == NULL || node->invalid)
		return NULL;
	return node;
}

/*
 * Finds the first node of a name's atom in one of the engine's lists, valid or not (NULL when it has none), through the engine's memo
 * made the first time (a lane keeps its own: the engine's is written at every lookup).
 */
static const struct css_custom *
cascade_custom_first(
	struct css_engine *engine,
	const struct css_custom *list,
	const struct vm_string *atom)
{
	struct cascade_custom_memo **memo;
	struct cascade_custom_memo *slot;
	const struct css_custom *node;
	uint64_t hash;

	if (list == NULL)
		return NULL;
	memo = &engine->home->custom_memo;
	if (engine->work.ahead != 0)
		memo = &engine->work.custom_memo;
	if (*memo == NULL)
		*memo = calloc(CASCADE_CUSTOM_MEMO, sizeof(**memo));

	/* The node kept for the list and the name (NULL kept: the list has none). */
	slot = NULL;
	if (*memo != NULL) {
		hash = ((uint64_t)(uintptr_t)list >> 4) * 0x9e3779b97f4a7c15ULL;
		hash ^= ((uint64_t)(uintptr_t)atom >> 4) * 0xc2b2ae3d27d4eb4fULL;
		slot = &(*memo)[(hash >> 40) & (CASCADE_CUSTOM_MEMO - 1U)];
		if (slot->list == list && slot->name == atom)
			return slot->node;
	}

	/* Otherwise the list's first node of the name, kept even when there is none. */
	for (node = list; node != NULL; node = node->next) {
		if (node->name == atom)
			break;
	}
	if (slot != NULL) {
		slot->list = list;
		slot->name = atom;
		slot->node = node;
	}
	return node;
}

/* Finds the first custom property of a name in a list, valid or not (NULL when it has none). */
static const struct css_custom *
cascade_custom_lookup(
	const struct css_custom *list,
	const struct vm_string *name)
{
	const struct css_custom *node;
	int same;

	/* The first node of the name is the one that wins. */
	for (node = list; node != NULL; node = node->next) {
		same = node->name == name || vm_string_equal(node->name, name);
		if (same)
			return node;
	}

	/* No property of the name. */
	return NULL;
}

/*
 * Tells which CSS-wide keyword a custom property's value is: 1 for
 * initial, 2 for inherit, unset, revert and revert-layer (they all give the
 * parent's value for a custom property), 0 for any other value.
 */
static int
cascade_custom_keyword(
	const struct css_token *tokens,
	size_t count)
{
	const struct css_token *word;
	size_t index;

	/* The one token that is not a space. */
	word = NULL;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE || tokens[index].type == CSS_TOKEN_EOF)
			continue;
		if (word != NULL)
			return 0;
		word = &tokens[index];
	}
	if (word == NULL || word->type != CSS_TOKEN_IDENT)
		return 0;

	/* The keywords. */
	if (css_ident_equal(word, "initial"))
		return 1;
	if (css_ident_equal(word, "inherit"))
		return 2;
	if (css_ident_equal(word, "unset") || css_ident_equal(word, "revert") || css_ident_equal(word, "revert-layer"))
		return 3;

	/* An ordinary value. */
	return 0;
}

/*
 * Writes the value of a custom property of a style as a script reads it:
 * its tokens serialized.  *found is 0 when the style has no valid property
 * of the name.  The list the style points at lives as long as the engine
 * that computed it.
 */
int
css_custom_value(
	const struct css_style *style,
	const struct vm_string *name,
	struct wb_units *out,
	int *found)
{
	const struct css_custom *node;
	int error;

	/* The first node of the name decides; an invalid one is as good as none. */
	*found = 0;
	node = cascade_custom_lookup(style->custom, name);
	if (node == NULL || node->invalid)
		return 0;

	/* Its tokens. */
	error = cascade_write_tokens(node->tokens, node->count, out);
	if (error != 0)
		return error;

	/* Succeeded: the value is written. */
	*found = 1;
	return 0;
}

/*
 * Writes tokens as CSS text: leading and trailing spaces dropped, a run of
 * them one space, and a comment between two tokens that would read as one
 * token when written side by side.
 */
static int
cascade_write_tokens(
	const struct css_token *tokens,
	size_t count,
	struct wb_units *out)
{
	const struct css_token *previous;
	size_t index;
	int space;
	int error;

	/* Each token. */
	previous = NULL;
	space = 0;
	for (index = 0; index < count; index++) {
		/* A space is written only when something follows it, and not first. */
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			space = previous != NULL;
			continue;
		}

		/* A token with nothing to write. */
		if (tokens[index].type == CSS_TOKEN_EOF || tokens[index].type == CSS_TOKEN_BAD_STRING || tokens[index].type == CSS_TOKEN_BAD_URL)
			continue;

		/* The pending space, or the comment that keeps two tokens apart. */
		if (space) {
			error = cascade_write_ascii(out, " ");
			if (error != 0)
				return error;
		} else if (previous != NULL && cascade_comment_between(previous, &tokens[index])) {
			error = cascade_write_ascii(out, "/**/");
			if (error != 0)
				return error;
		}

		/* The token. */
		error = cascade_write_token(out, &tokens[index]);
		if (error != 0)
			return error;
		previous = &tokens[index];
		space = 0;
	}

	/* Succeeded: the tokens are written. */
	return 0;
}

/* Appends ASCII characters. */
static int
cascade_write_ascii(
	struct wb_units *out,
	const char *ascii)
{
	uint16_t unit;
	size_t index;
	int error;

	/* Each character as a UTF-16 unit. */
	for (index = 0; ascii[index] != '\0'; index++) {
		unit = (uint16_t)(unsigned char)ascii[index];
		error = wb_units_append(out, &unit, 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the characters are appended. */
	return 0;
}

/*
 * Writes a name as CSS serializes one: NUL becomes U+FFFD, a control
 * character is escaped as a code point, and so is a digit that starts an
 * identifier (or follows its starting hyphen), a lone hyphen is escaped,
 * and any other character that is not a name character gets a backslash.
 * A name that is not an identifier (a hash's) may start with a digit.
 */
static int
cascade_write_name(
	struct wb_units *out,
	const uint16_t *text,
	size_t length,
	int identifier)
{
	char escape[16];
	uint16_t unit;
	size_t index;
	int code_point;
	int plain;
	int error;

	/* Each character, looking back at the first. */
	for (index = 0; index < length; index++) {
		unit = text[index];

		/* NUL becomes the replacement character. */
		if (unit == 0) {
			unit = 0xfffd;
			error = wb_units_append(out, &unit, 1);
			if (error != 0)
				return error;
			continue;
		}

		/* Controls, and a digit at the start of an identifier or after its starting hyphen, are code points. */
		code_point = 0;
		if ((unit >= 0x01 && unit <= 0x1f) || unit == 0x7f)
			code_point = 1;
		else if (identifier && index == 0 && unit >= '0' && unit <= '9')
			code_point = 1;
		else if (identifier && index == 1 && text[0] == '-' && unit >= '0' && unit <= '9')
			code_point = 1;
		if (code_point) {
			snprintf(escape, sizeof(escape), "\\%x ", (unsigned)unit);
			error = cascade_write_ascii(out, escape);
			if (error != 0)
				return error;
			continue;
		}

		/* A hyphen alone is escaped. */
		if (identifier && index == 0 && unit == '-' && length == 1) {
			error = cascade_write_ascii(out, "\\-");
			if (error != 0)
				return error;
			continue;
		}

		/* Name characters stay as they are. */
		plain = 0;
		if (unit >= 0x80 || unit == '-' || unit == '_')
			plain = 1;
		else if ((unit >= '0' && unit <= '9') || (unit >= 'a' && unit <= 'z') || (unit >= 'A' && unit <= 'Z'))
			plain = 1;
		if (plain) {
			error = wb_units_append(out, &unit, 1);
			if (error != 0)
				return error;
			continue;
		}

		/* Anything else is escaped with a backslash. */
		escape[0] = '\\';
		escape[1] = (char)unit;
		escape[2] = '\0';
		error = cascade_write_ascii(out, escape);
		if (error != 0)
			return error;
	}

	/* Succeeded: the name is written. */
	return 0;
}

/* Writes a number with 15 significant digits, a point for the decimal mark and no negative zero. */
static int
cascade_write_number(
	struct wb_units *out,
	double value)
{
	char text[64];
	size_t index;

	/* The digits, whatever the locale's decimal mark is. */
	snprintf(text, sizeof(text), "%.15g", value);
	for (index = 0; text[index] != '\0'; index++) {
		if (text[index] == ',')
			text[index] = '.';
	}

	/* Zero has no sign. */
	if (strcmp(text, "-0") == 0)
		return cascade_write_ascii(out, "0");

	/* Succeeded: the text. */
	return cascade_write_ascii(out, text);
}

/* Writes one token as CSS text (a token that writes nothing is not given). */
static int
cascade_write_token(
	struct wb_units *out,
	const struct css_token *token)
{
	char escape[16];
	uint16_t unit;
	size_t index;
	int error;

	switch (token->type) {
	case CSS_TOKEN_IDENT:
		return cascade_write_name(out, token->text, token->length, 1);
	case CSS_TOKEN_FUNCTION:
		error = cascade_write_name(out, token->text, token->length, 1);
		if (error != 0)
			return error;
		return cascade_write_ascii(out, "(");
	case CSS_TOKEN_AT_KEYWORD:
		error = cascade_write_ascii(out, "@");
		if (error != 0)
			return error;
		return cascade_write_name(out, token->text, token->length, 1);
	case CSS_TOKEN_HASH:
		error = cascade_write_ascii(out, "#");
		if (error != 0)
			return error;
		return cascade_write_name(out, token->text, token->length, 0);
	case CSS_TOKEN_STRING:
		/* Quoted, with the quote and the backslash escaped. */
		error = cascade_write_ascii(out, "\"");
		if (error != 0)
			return error;
		for (index = 0; index < token->length; index++) {
			unit = token->text[index];
			if (unit == 0) {
				unit = 0xfffd;
				error = wb_units_append(out, &unit, 1);
			} else if ((unit >= 0x01 && unit <= 0x1f) || unit == 0x7f) {
				snprintf(escape, sizeof(escape), "\\%x ", (unsigned)unit);
				error = cascade_write_ascii(out, escape);
			} else if (unit == '"' || unit == '\\') {
				escape[0] = '\\';
				escape[1] = (char)unit;
				escape[2] = '\0';
				error = cascade_write_ascii(out, escape);
			} else {
				error = wb_units_append(out, &unit, 1);
			}
			if (error != 0)
				return error;
		}
		return cascade_write_ascii(out, "\"");
	case CSS_TOKEN_URL:
		/* The address, with what would end or quote it escaped. */
		error = cascade_write_ascii(out, "url(");
		if (error != 0)
			return error;
		for (index = 0; index < token->length; index++) {
			unit = token->text[index];
			if (unit == 0) {
				unit = 0xfffd;
				error = wb_units_append(out, &unit, 1);
			} else if (unit <= 0x20 || unit == 0x7f) {
				snprintf(escape, sizeof(escape), "\\%x ", (unsigned)unit);
				error = cascade_write_ascii(out, escape);
			} else if (unit == '(' || unit == ')' || unit == '"' || unit == '\'' || unit == '\\') {
				escape[0] = '\\';
				escape[1] = (char)unit;
				escape[2] = '\0';
				error = cascade_write_ascii(out, escape);
			} else {
				error = wb_units_append(out, &unit, 1);
			}
			if (error != 0)
				return error;
		}
		return cascade_write_ascii(out, ")");
	case CSS_TOKEN_DELIM:
		/* A backslash that escapes nothing is followed by a newline. */
		error = wb_units_append_code_point(out, token->delim);
		if (error != 0)
			return error;
		if (token->delim == '\\')
			return cascade_write_ascii(out, "\n");
		return 0;
	case CSS_TOKEN_NUMBER:
		return cascade_write_number(out, token->number);
	case CSS_TOKEN_PERCENTAGE:
		error = cascade_write_number(out, token->number);
		if (error != 0)
			return error;
		return cascade_write_ascii(out, "%");
	case CSS_TOKEN_DIMENSION:
		error = cascade_write_number(out, token->number);
		if (error != 0)
			return error;
		return cascade_write_name(out, token->text, token->length, 1);
	case CSS_TOKEN_WHITESPACE:
		return cascade_write_ascii(out, " ");
	case CSS_TOKEN_CDO:
		return cascade_write_ascii(out, "<!--");
	case CSS_TOKEN_CDC:
		return cascade_write_ascii(out, "-->");
	case CSS_TOKEN_COLON:
		return cascade_write_ascii(out, ":");
	case CSS_TOKEN_SEMICOLON:
		return cascade_write_ascii(out, ";");
	case CSS_TOKEN_COMMA:
		return cascade_write_ascii(out, ",");
	case CSS_TOKEN_OPEN_SQUARE:
		return cascade_write_ascii(out, "[");
	case CSS_TOKEN_CLOSE_SQUARE:
		return cascade_write_ascii(out, "]");
	case CSS_TOKEN_OPEN_PAREN:
		return cascade_write_ascii(out, "(");
	case CSS_TOKEN_CLOSE_PAREN:
		return cascade_write_ascii(out, ")");
	case CSS_TOKEN_OPEN_CURLY:
		return cascade_write_ascii(out, "{");
	case CSS_TOKEN_CLOSE_CURLY:
		return cascade_write_ascii(out, "}");
	default:
		/* The end and the bad tokens write nothing. */
		return 0;
	}
}

/*
 * Tells whether a comment must stand between two tokens written side by
 * side, so that they read back as the same two tokens (the pairs of CSS
 * Syntax Level 3, "Serialization").
 */
static int
cascade_comment_between(
	const struct css_token *left,
	const struct css_token *right)
{
	int name;
	int number;
	int minus;
	int cdc;

	/* What the right token is. */
	name = right->type == CSS_TOKEN_IDENT || right->type == CSS_TOKEN_FUNCTION || right->type == CSS_TOKEN_URL || right->type == CSS_TOKEN_BAD_URL;
	number = right->type == CSS_TOKEN_NUMBER || right->type == CSS_TOKEN_PERCENTAGE || right->type == CSS_TOKEN_DIMENSION;
	minus = right->type == CSS_TOKEN_DELIM && right->delim == '-';
	cdc = right->type == CSS_TOKEN_CDC;

	/* What the left one is. */
	switch (left->type) {
	case CSS_TOKEN_IDENT:
		return name || minus || number || cdc || right->type == CSS_TOKEN_OPEN_PAREN;
	case CSS_TOKEN_AT_KEYWORD:
	case CSS_TOKEN_HASH:
	case CSS_TOKEN_DIMENSION:
		return name || minus || number || cdc;
	case CSS_TOKEN_NUMBER:
		return name || number || (right->type == CSS_TOKEN_DELIM && right->delim == '%');
	case CSS_TOKEN_DELIM:
		if (left->delim == '#' || left->delim == '-')
			return name || minus || number || cdc;
		if (left->delim == '@')
			return name || minus || cdc;
		if (left->delim == '.' || left->delim == '+')
			return number;
		if (left->delim == '/')
			return right->type == CSS_TOKEN_DELIM && right->delim == '*';
		return 0;
	default:
		return 0;
	}
}

/* Copies tokens and their text into the engine's arena. */
static int
cascade_keep_tokens(
	struct css_engine *engine,
	const struct css_token *tokens,
	size_t count,
	const struct css_token **kept)
{
	struct css_token *copy;
	uint16_t *text;
	size_t index;

	/* An empty value keeps no tokens. */
	*kept = NULL;
	if (count == 0)
		return 0;

	/* The tokens. */
	copy = cascade_arena_take(engine, count * sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	memcpy(copy, tokens, count * sizeof(*copy));

	/* Each token's text, which may live in an arena that ends sooner. */
	for (index = 0; index < count; index++) {
		if (copy[index].text == NULL || copy[index].length == 0)
			continue;
		text = cascade_arena_take(engine, copy[index].length * sizeof(uint16_t));
		if (text == NULL)
			return ENOMEM;
		memcpy(text, copy[index].text, copy[index].length * sizeof(uint16_t));
		copy[index].text = text;
	}

	/* Succeeded: the tokens live as long as the engine. */
	*kept = copy;
	return 0;
}

/* Finds the end of the function whose name token is at an index: the index of its closing parenthesis. */
static size_t
cascade_function_end(
	const struct css_token *tokens,
	size_t count,
	size_t start)
{
	size_t depth;
	size_t index;

	depth = 0;
	for (index = start; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN)
			depth++;
		else if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN && --depth == 0)
			return index;
	}
	return count;
}

/*
 * Evaluates a sign() of a calculation (-1, 0 or 1; the length inside measured as the element's style does) and
 * sibling-index() and sibling-count() in a declaration's tokens, and puts the numbers they make in their places, so
 * that the value parser sees plain calculations.  Reports EINVAL when an argument is not a calculation.
 */
static int
cascade_dynamic_math(
	struct css_engine *engine,
	const struct css_style *style,
	struct css_parse *parse,
	struct wb_vector *tokens)
{
	static const uint16_t calc_text[] = { 'c', 'a', 'l', 'c' };
	struct css_declaration made_declaration[CASCADE_EXPANSION_MAX];
	struct wb_vector inner;
	struct css_token number;
	struct css_token *items;
	const struct dom_node *sibling;
	struct css_length length;
	size_t index;
	size_t end;
	size_t made;
	double result;
	int is_sign;
	int is_index;
	int is_count;
	int error;

	for (index = 0; index < tokens->count; index++) {
		items = tokens->items;
		if (items[index].type != CSS_TOKEN_FUNCTION)
			continue;
		is_sign = css_ident_equal(&items[index], "sign");
		is_index = css_ident_equal(&items[index], "sibling-index");
		is_count = css_ident_equal(&items[index], "sibling-count");
		if (!is_sign && !is_index && !is_count)
			continue;
		end = cascade_function_end(items, tokens->count, index);
		if (end >= tokens->count)
			return EINVAL;
		result = 0.0;
		if (is_index || is_count) {
			/* The element's place among its siblings is not what a key tells: the style is its own. */
			engine->work.share_taint |= CASCADE_SHARE_SIBLINGS;
			if (end != index + 1U || engine->work.current == NULL)
				return EINVAL;
			result = 0.0;
			if (engine->work.current->node.parent != NULL) {
				for (sibling = engine->work.current->node.parent->first_child; sibling != NULL; sibling = sibling->next) {
					if (sibling->type != DOM_ELEMENT)
						continue;
					result += 1.0;
					if (is_index && sibling == &engine->work.current->node)
						break;
				}
			}
		} else {
			/* calc(inner), parsed as a line-height (a number or a length). */
			wb_vector_init(&inner, sizeof(struct css_token));
			number = items[index];
			number.text = calc_text;
			number.length = 4;
			error = wb_vector_push(&inner, &number);
			for (made = index + 1U; error == 0 && made <= end; made++)
				error = wb_vector_push(&inner, &items[made]);
			made = 0;
			if (error == 0)
				error = css_parse_property(parse, CSS_PROP_LINE_HEIGHT, inner.items, inner.count, made_declaration, &made);
			wb_vector_release(&inner);
			if (error != 0 || made == 0)
				return EINVAL;
			if (made_declaration[0].value.kind == CSS_VALUE_NUMBER) {
				result = made_declaration[0].value.number;
			} else {
				length = cascade_length(engine, &made_declaration[0].value, style->font_size);
				result = length.value + length.offset;
			}
			result = result > 0.0 ? 1.0 : result < 0.0 ? -1.0 : 0.0;
		}

		/* The number replaces the function. */
		memset(&number, 0, sizeof(number));
		number.type = CSS_TOKEN_NUMBER;
		number.number = result;
		number.integer = 1;
		items[index] = number;
		memmove(&items[index + 1U], &items[end + 1U], (tokens->count - end - 1U) * sizeof(*items));
		tokens->count -= end - index;
	}
	return 0;
}

/*
 * Tells whether the color scheme an element is used in is dark: the one its color-scheme names (both: the view's), else the
 * document's (its color-scheme meta), else light.
 */
static int
cascade_used_dark(
	const struct css_engine *engine,
	const struct css_style *style)
{
	unsigned bits;

	bits = (unsigned)style->color_scheme & (CSS_COLOR_SCHEME_LIGHT | CSS_COLOR_SCHEME_DARK);
	if (bits == 0U)
		bits = engine->page_scheme & (CSS_COLOR_SCHEME_LIGHT | CSS_COLOR_SCHEME_DARK);
	if (bits == (CSS_COLOR_SCHEME_LIGHT | CSS_COLOR_SCHEME_DARK))
		return engine->dark;
	return bits == CSS_COLOR_SCHEME_DARK;
}

/*
 * Gives a style the color-scheme its winning declaration says (the one the later cascade applies again), and the color scheme it
 * is used in: the values that wait for the element's scheme (light-dark(), the system colors) are read in it.  A value of
 * color-scheme that waits for var() is read here too.
 */
static int
cascade_color_scheme_early(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_style *parent,
	const struct cascade_match *matches,
	size_t count,
	struct wb_arena *scratch)
{
	struct css_declaration expanded[CASCADE_EXPANSION_MAX];
	const struct css_declaration *declaration;
	struct css_parse parse;
	struct wb_vector tokens;
	size_t index;
	size_t made;
	size_t winner;
	int error;

	/* The last declaration of the property in cascade order wins. */
	winner = count;
	for (index = 0; index < count; index++) {
		declaration = matches[index].declaration;
		if (declaration->property == CSS_PROP_COLOR_SCHEME ||
		    (declaration->property == CSS_PROP_PENDING && declaration->pending_property == CSS_PROP_COLOR_SCHEME))
			winner = index;
	}
	if (winner < count) {
		declaration = cascade_reverted(style, matches, winner)->declaration;
		if (declaration->property != CSS_PROP_PENDING) {
			cascade_apply(engine, style, parent, declaration);
		} else {
			/* The value with the element's custom properties; one that is invalid then is unset (inherited). */
			parse.heap = engine->heap;
			parse.arena = scratch;
			wb_vector_init(&tokens, sizeof(struct css_token));
			made = 0;
			error = cascade_substitute(engine, style->custom, style->custom, declaration->raw, declaration->raw_count, 0, scratch, &tokens);
			if (error == 0)
				error = css_parse_property(&parse, CSS_PROP_COLOR_SCHEME, tokens.items, tokens.count, expanded, &made);
			wb_vector_release(&tokens);
			if (error == ENOMEM)
				return error;
			if (error == 0 && made > 0)
				cascade_apply(engine, style, parent, &expanded[0]);
			else
				style->color_scheme = parent != NULL ? parent->color_scheme : 0;
		}
	}
	style->scheme_dark = cascade_used_dark(engine, style);
	return 0;
}

/*
 * Reads the values that wait for an element's color scheme in the substituted tokens of a declaration: each light-dark() becomes the
 * color of the scheme the style is used in, and, in a declaration of a property that takes colors, each system color's name
 * becomes its color in that scheme (#rrggbbaa).  EINVAL for a light-dark() that is not two arguments.
 */
static int
cascade_scheme_tokens(
	const struct css_style *style,
	const struct css_declaration *declaration,
	struct wb_arena *texts,
	struct wb_vector *tokens)
{
	static const char digits[] = "0123456789abcdef";
	struct css_token *items;
	struct css_token hash;
	uint16_t *text;
	uint32_t argb;
	uint32_t channels[4];
	size_t index;
	size_t end;
	size_t comma;
	size_t first;
	size_t last;
	size_t length;
	size_t at;
	int depth;
	int type;
	int pair;

	/* light-dark(a, b): the argument of the scheme, which may hold another. */
	index = 0;
	while (index < tokens->count) {
		items = tokens->items;
		if (items[index].type != CSS_TOKEN_FUNCTION || !css_ident_equal(&items[index], "light-dark")) {
			index++;
			continue;
		}
		end = cascade_function_end(items, tokens->count, index);
		if (end >= tokens->count)
			return EINVAL;

		/* The comma between the arguments, outside any function inside them. */
		depth = 0;
		comma = end;
		for (at = index + 1U; at < end; at++) {
			type = items[at].type;
			if (type == CSS_TOKEN_FUNCTION || type == CSS_TOKEN_OPEN_PAREN)
				depth++;
			else if (type == CSS_TOKEN_CLOSE_PAREN)
				depth--;
			else if (type == CSS_TOKEN_COMMA && depth == 0) {
				comma = at;
				break;
			}
		}
		if (comma >= end)
			return EINVAL;

		/* The argument of the scheme, without the spaces around it, in the function's place. */
		first = style->scheme_dark ? comma + 1U : index + 1U;
		last = style->scheme_dark ? end : comma;
		while (first < last && items[first].type == CSS_TOKEN_WHITESPACE)
			first++;
		while (last > first && items[last - 1U].type == CSS_TOKEN_WHITESPACE)
			last--;
		if (first == last)
			return EINVAL;
		length = last - first;
		memmove(&items[index], &items[first], length * sizeof(*items));
		memmove(&items[index + length], &items[end + 1U], (tokens->count - end - 1U) * sizeof(*items));
		tokens->count -= end + 1U - index - length;
	}

	/* The system colors of a declaration that takes colors. */
	if (!declaration->scheme_colors)
		return 0;
	items = tokens->items;
	for (index = 0; index < tokens->count; index++) {
		if (items[index].type != CSS_TOKEN_IDENT || css_system_color(&items[index], style->scheme_dark, &argb) != 0)
			continue;
		text = wb_arena_alloc(texts, 8U * sizeof(*text));
		if (text == NULL)
			return ENOMEM;
		channels[0] = (argb >> 16) & 0xffU;
		channels[1] = (argb >> 8) & 0xffU;
		channels[2] = argb & 0xffU;
		channels[3] = argb >> 24;
		for (pair = 0; pair < 4; pair++) {
			text[pair * 2] = (uint16_t)digits[channels[pair] >> 4];
			text[pair * 2 + 1] = (uint16_t)digits[channels[pair] & 0xfU];
		}
		memset(&hash, 0, sizeof(hash));
		hash.type = CSS_TOKEN_HASH;
		hash.text = text;
		hash.length = 8U;
		hash.source_start = items[index].source_start;
		hash.source_end = items[index].source_end;
		items[index] = hash;
	}
	return 0;
}

/*
 * Replaces each declaration that waits for var() in a sorted list of
 * matches by the declarations its value makes once the element's custom
 * properties are substituted (in the scratch arena), in the same place of
 * the cascade; a value that cannot be substituted or parsed makes the
 * property unset.
 */
static int
cascade_resolve_pending(
	struct css_engine *engine,
	const struct css_style *style,
	struct wb_vector *list,
	struct wb_arena *scratch)
{
	struct css_declaration expanded[CASCADE_EXPANSION_MAX];
	struct css_declaration *kept;
	struct cascade_match *matches;
	struct cascade_match match;
	struct css_parse parse;
	struct css_token unset;
	struct wb_vector tokens;
	struct wb_vector resolved;
	static const uint16_t unset_text[] = { 'u', 'n', 's', 'e', 't' };
	size_t index;
	size_t item;
	size_t made;
	int pending;
	int error;

	/* Nothing to do without a pending declaration. */
	matches = list->items;
	pending = 0;
	for (index = 0; index < list->count && !pending; index++) {
		if (matches[index].declaration->property == CSS_PROP_PENDING)
			pending = 1;
	}

	/* A list without one stays as it is. */
	if (!pending)
		return 0;

	/* The value parser's context: the heap's names, calculations in the scratch arena. */
	parse.heap = engine->heap;
	parse.arena = scratch;
	memset(&unset, 0, sizeof(unset));
	unset.type = CSS_TOKEN_IDENT;
	unset.text = unset_text;
	unset.length = 5;

	/* Rebuilds the list with each pending declaration expanded in its place. */
	wb_vector_init(&tokens, sizeof(struct css_token));
	wb_vector_init(&resolved, sizeof(struct cascade_match));
	error = 0;
	for (index = 0; index < list->count && error == 0; index++) {
		if (matches[index].declaration->property != CSS_PROP_PENDING) {
			error = wb_vector_push(&resolved, &matches[index]);
			continue;
		}

		/* The value with the element's custom properties, parsed as its property. */
		wb_vector_clear(&tokens);
		made = 0;
		error = cascade_substitute(engine, style->custom, style->custom, matches[index].declaration->raw, matches[index].declaration->raw_count, 0, scratch, &tokens);
		if (error == 0)
			error = cascade_scheme_tokens(style, matches[index].declaration, scratch, &tokens);
		if (error == 0)
			error = cascade_dynamic_math(engine, style, &parse, &tokens);
		if (error == 0)
			error = css_parse_property(&parse, matches[index].declaration->pending_property, tokens.items, tokens.count, expanded, &made);
		if (error == ENOMEM)
			break;

		/* A value invalid at computed-value time is unset. */
		if (error != 0 || made == 0) {
			made = 0;
			error = css_parse_property(&parse, matches[index].declaration->pending_property, &unset, 1, expanded, &made);
			if (error != 0)
				break;
		}

		/* The declarations made, kept in the scratch arena, in the pending one's place. */
		kept = wb_arena_alloc(scratch, made * sizeof(*kept) + 1U);
		if (kept == NULL) {
			error = ENOMEM;
			break;
		}

		/* Each one takes the pending declaration's rank and order. */
		memcpy(kept, expanded, made * sizeof(*kept));
		for (item = 0; item < made && error == 0; item++) {
			kept[item].important = matches[index].declaration->important;
			match = matches[index];
			match.declaration = &kept[item];
			error = wb_vector_push(&resolved, &match);
		}
	}

	/* The substituted tokens are no longer needed. */
	wb_vector_release(&tokens);
	if (error != 0) {
		wb_vector_release(&resolved);
		return error;
	}

	/* The resolved list replaces the old one. */
	wb_vector_release(list);
	*list = resolved;

	/* Succeeded: no declaration waits any more. */
	return 0;
}

/* One term of a calculated length: its coefficient times its unit's scale, or zero for a unit the sum lacks. */
static float
cascade_calc_term(
	float coefficient,
	float scale)
{
	/* A zero coefficient is a unit the sum lacks: zero times an infinite scale is not NaN here. */
	if (coefficient == 0)
		return 0;
	return coefficient * scale;
}

/*
 * Computes a calculated length: pixels, or a percentage with pixels added.
 * min(), max() and clamp() over percentages measure them against basis
 * (pixels) when the property's percentages are known here, as a font
 * size's are; with a negative basis, against the viewport's width, as the
 * layout's containing block is not known here.
 */
static struct css_length
cascade_calc(
	struct css_engine *engine,
	const struct css_calc *calc,
	float font_size,
	float basis)
{
	struct css_length length;
	float values[CSS_CALC_ARGUMENTS];
	float percents[CSS_CALC_ARGUMENTS];
	float least;
	float nested_pixels;
	size_t index;
	int any_percent;

	/* Each argument's pixels and percentage (a calculation has one argument at least). */
	memset(values, 0, sizeof(values));
	memset(percents, 0, sizeof(percents));

	/* Computes each argument before choosing the outer operation. */
	any_percent = 0;
	for (index = 0; index < calc->count; index++) {
		/* The argument's lengths other than a percentage and a nested calculation, in pixels. */
		values[index] = cascade_calc_sum_pixels(engine, &calc->sums[index], font_size);

		/* A min(), max() or clamp() inside the sum. */
		if (calc->sums[index].nested != NULL) {
			nested_pixels = cascade_calc_pixels(engine, calc->sums[index].nested, font_size, basis);
			values[index] += calc->sums[index].nested_factor * nested_pixels;
		}

		/* Records the percentage coefficient for deferred or nonlinear resolution. */
		percents[index] = calc->sums[index].percent;
		if (percents[index] != 0)
			any_percent = 1;
	}

	/* Functions a sum holds together are the arguments of a sum, which adds them. */
	if (calc->operation == CSS_CALC_SUM) {
		for (index = 1; index < calc->count; index++) {
			values[0] += values[index];
			percents[0] += percents[index];
		}
	}

	/* A sum keeps its percentage for the layout. */
	length.value = values[0];
	length.unit = CSS_UNIT_PX;
	length.offset = 0;

	/* A linear sum can retain its containing-block dependency. */
	if (calc->operation == CSS_CALC_SUM) {
		/* Direct linear sums preserve percentage type even when arithmetic cancels its coefficient. */
		if (percents[0] != 0 ||
		    (calc->sums[0].has_percent && calc->sums[0].nested == NULL)) {
			length.unit = CSS_UNIT_PERCENT;
			length.value = percents[0];
			length.offset = values[0];
		}

		/* Succeeded: the linear length retains its computed type. */
		return length;
	}

	/* The others compare pixels: a percentage is measured against the basis, or the viewport's width without one. */
	if (any_percent) {
		for (index = 0; index < calc->count; index++)
			values[index] += cascade_calc_term(percents[index], cascade_calc_percent_scale(engine, basis));
	}

	/* min() takes the least, max() the greatest. */
	least = values[0];
	for (index = 1; index < calc->count; index++) {
		/* A minimum selects the lowest resolved argument. */
		if (calc->operation == CSS_CALC_MIN && values[index] < least)
			least = values[index];

		/* The other nonlinear operations first select the greatest argument. */
		if (calc->operation != CSS_CALC_MIN && values[index] > least)
			least = values[index];
	}

	/* clamp(low, preferred, high) is the preferred one held between the two. */
	if (calc->operation == CSS_CALC_CLAMP) {
		least = values[1];

		/* The upper bound limits the preferred length first. */
		if (least > values[2])
			least = values[2];

		/* The lower bound wins when the range is reversed. */
		if (least < values[0])
			least = values[0];
	}

	/* A NaN in any argument makes the result NaN. */
	for (index = 0; index < calc->count; index++) {
		if (isnan(values[index]))
			least = values[index];
	}

	/* Succeeded: the nonlinear expression resolves to its existing pixel approximation. */
	length.value = least;
	return length;
}

/*
 * Computes the lengths of one sum of a calculation in pixels, as the cascade knows them: the absolute and font-relative
 * units, the viewport's and the query container's.  Its percentage and its nested calculation are not in it.
 */
static float
cascade_calc_sum_pixels(
	struct css_engine *engine,
	const struct css_calc_sum *sum,
	float font_size)
{
	float container_width;
	float container_height;
	float viewport;
	float vmin;
	float vmax;
	float pixels;

	/* Chooses viewport axes for the relative length components. */
	vmin = engine->viewport_width;
	if (engine->viewport_height < vmin)
		vmin = engine->viewport_height;

	/* Chooses the larger viewport axis independently. */
	vmax = engine->viewport_width;
	if (engine->viewport_height > vmax)
		vmax = engine->viewport_height;

	/* A unit the sum lacks adds nothing, even where its scale is not finite. */
	viewport = cascade_calc_term(sum->vw, engine->viewport_width / 100.0f) +
		   cascade_calc_term(sum->vh, engine->viewport_height / 100.0f) +
		   cascade_calc_term(sum->vmin, vmin / 100.0f) +
		   cascade_calc_term(sum->vmax, vmax / 100.0f);
	pixels = cascade_calc_term(sum->px, engine->work.zoom_eff) +
		 cascade_calc_term(sum->em, font_size) +
		 cascade_calc_term(sum->ex, font_size * 0.5f) +
		 cascade_calc_term(sum->rem, engine->root_font_size / engine->root_zoom * engine->work.zoom_eff) +
		 cascade_calc_term(sum->lh, engine->work.line_px) +
		 cascade_calc_term(sum->rlh, engine->root_line_px / engine->root_zoom * engine->work.zoom_eff) +
		 cascade_calc_term(viewport, engine->work.zoom_eff);

	/* Resolves container-relative terms only when the expression needs them. */
	if (sum->cqw != 0 || sum->cqh != 0) {
		cascade_container(engine, &container_width, &container_height);
		pixels += cascade_calc_term(sum->cqw, container_width / 100.0f) +
			  cascade_calc_term(sum->cqh, container_height / 100.0f);
	}

	/* The pixels of the sum without its percentage and its nested calculation. */
	return pixels;
}

/*
 * Tells whether a min(), max() or clamp() has a percentage that only the layout can measure: one of its own arguments
 * has it, or one of the calculations nested in them does (a nested one is always a min(), max() or clamp(), whose
 * percentage is not a linear one).  A linear sum's percentage the layout handles as a percentage and an offset.
 */
static int
cascade_calc_layout_percent(
	const struct css_calc *calc)
{
	size_t index;
	int nested;

	/* The arguments of a function that is not a sum: any percentage of them is not a linear one. */
	for (index = 0; index < calc->count && calc->operation != CSS_CALC_SUM; index++) {
		if (calc->sums[index].percent != 0 || calc->sums[index].has_percent)
			return 1;
	}

	/* The calculations nested in the arguments, whose percentages are not linear ones. */
	for (index = 0; index < calc->count; index++) {
		if (calc->sums[index].nested == NULL)
			continue;
		nested = cascade_calc_nested_percent(calc->sums[index].nested);
		if (nested)
			return 1;
	}

	/* The percentages of the arguments are linear or there are none. */
	return 0;
}

/* Tells whether a calculation nested in a sum has a percentage anywhere in it: the sum compares it as pixels, so all of them are the layout's. */
static int
cascade_calc_nested_percent(
	const struct css_calc *calc)
{
	size_t index;
	int nested;

	/* Any percentage of an argument. */
	for (index = 0; index < calc->count; index++) {
		if (calc->sums[index].percent != 0 || calc->sums[index].has_percent)
			return 1;
	}

	/* Or of a calculation nested deeper. */
	for (index = 0; index < calc->count; index++) {
		if (calc->sums[index].nested == NULL)
			continue;
		nested = cascade_calc_nested_percent(calc->sums[index].nested);
		if (nested)
			return 1;
	}

	/* None. */
	return 0;
}

/*
 * Keeps a calculation for the layout to measure and gives its entry (0 when the table cannot keep it).
 *
 * The arguments' lengths other than percentages become pixels here, and a nested calculation with a percentage becomes an
 * entry of its own that the argument refers to; one without a percentage is pixels as well.
 */
static uint32_t
cascade_calc_keep(
	struct css_engine *engine,
	const struct css_calc *calc,
	float font_size,
	int nonnegative)
{
	struct css_calc_kept kept;
	uint32_t nested;
	float nested_pixels;
	size_t index;
	int has_percent;

	/* The operation and the number of arguments are the calculation's. */
	memset(&kept, 0, sizeof(kept));
	kept.operation = CSS_CALC_KEPT_SUM;
	if (calc->operation == CSS_CALC_MIN)
		kept.operation = CSS_CALC_KEPT_MIN;
	if (calc->operation == CSS_CALC_MAX)
		kept.operation = CSS_CALC_KEPT_MAX;
	if (calc->operation == CSS_CALC_CLAMP)
		kept.operation = CSS_CALC_KEPT_CLAMP;
	kept.count = (int)calc->count;
	kept.nonnegative = nonnegative;

	/* Each argument: its pixels, its percentage, and the calculation nested in it. */
	for (index = 0; index < calc->count; index++) {
		kept.px[index] = cascade_calc_sum_pixels(engine, &calc->sums[index], font_size);
		kept.percent[index] = calc->sums[index].percent;
		if (calc->sums[index].nested == NULL)
			continue;

		/* A nested calculation with a percentage is kept first; the entry it gives is then nested by this one. */
		has_percent = cascade_calc_nested_percent(calc->sums[index].nested);
		if (has_percent) {
			nested = cascade_calc_keep(engine, calc->sums[index].nested, font_size, 0);
			if (nested == 0)
				return 0;
			kept.nested[index] = nested;
			kept.factor[index] = calc->sums[index].nested_factor;
			continue;
		}

		/* One with no percentage to measure is pixels, as the cascade computes it. */
		nested_pixels = cascade_calc_pixels(engine, calc->sums[index].nested, font_size, -1.0f);
		kept.px[index] += calc->sums[index].nested_factor * nested_pixels;
	}

	/* The entry, which the engine holds. */
	return css_calc_keep(&kept, &engine->home->calc_holder);
}

/* Makes the engine hold the kept calculations a style has in the lengths that may hold one (the transitions and animations put such lengths there). */
static void
cascade_style_hold(
	struct css_engine *engine,
	const struct css_style *style)
{
	const struct css_length *lengths[CASCADE_HOLD_LENGTHS];
	size_t count;
	size_t index;
	int side;

	/* The lengths of the properties the cascade keeps a calculation for, and the edges of clip. */
	count = 0;
	lengths[count++] = &style->width;
	lengths[count++] = &style->height;
	lengths[count++] = &style->min_width;
	lengths[count++] = &style->max_width;
	lengths[count++] = &style->min_height;
	lengths[count++] = &style->max_height;
	lengths[count++] = &style->row_gap;
	lengths[count++] = &style->column_gap;
	lengths[count++] = &style->flex_basis;
	for (side = 0; side < 4; side++) {
		lengths[count++] = &style->margin[side];
		lengths[count++] = &style->padding[side];
		lengths[count++] = &style->offset[side];
		lengths[count++] = &style->clip_edges[side];
	}

	/* The ones that hold an entry. */
	for (index = 0; index < count; index++) {
		if (lengths[index]->unit == CSS_UNIT_CALC || lengths[index]->unit == CSS_UNIT_CALC_MIX)
			css_calc_kept_hold((uint32_t)lengths[index]->value, &engine->home->calc_holder);
	}
}

/* Gives the computed length that stands for a kept calculation: its entry, and the pixels it is where the percentage is zero. */
static struct css_length
cascade_kept_length(
	uint32_t entry)
{
	struct css_length length;

	/* The entry's number is exact in a float: it is below 2^24. */
	length.value = (float)entry;
	length.unit = CSS_UNIT_CALC;
	length.offset = css_calc_kept_at(entry, 0.0f);

	/* The length. */
	return length;
}

/*
 * Finds the size the container-relative units of the element being styled
 * are measured against: the content box of its nearest
 * ancestor whose style (kept by the engine) makes it a query container, as
 * the page's lookup knows it; the height only for a container of both
 * sizes.  Without a container, or its size, the viewport's (a container
 * the lookup does not know is counted as missed).
 */
static void
cascade_container(
	struct css_engine *engine,
	float *width,
	float *height)
{
	struct cascade_cached *cached;
	struct cascade_container_use use;
	struct cascade_container_use *last;
	struct dom_node *node;
	float found_width;
	float found_height;
	int known;
	int error;

	/* Whether an ancestor is a container, and its size, are not what a key tells: the style is its own. */
	engine->work.share_taint |= CASCADE_SHARE_CONTAINER;

	/* The viewport's size, unless a container says otherwise. */
	*width = engine->viewport_width * engine->work.zoom_eff;
	*height = engine->viewport_height * engine->work.zoom_eff;

	/* The container's size is the page's: a lane gives the style up before it looks, counts or notes anything. */
	if (engine->work.ahead) {
		cascade_stop(engine, CSS_STOP_CONTAINER);
		return;
	}
	if (engine->work.current == NULL || engine->style_capacity == 0)
		return;

	/* The element's ancestors, nearest first. */
	for (node = engine->work.current->node.parent; node != NULL && node->type == DOM_ELEMENT; node = node->parent) {
		cached = cascade_style_slot(engine, (struct dom_element *)node);
		if (cached->element == NULL || cached->style->container_type == CSS_CONTAINER_NORMAL)
			continue;

		/* The container: its size as the page knows it (the style now depends on it). */
		engine->container_lookups++;
		known = 0;
		if (engine->container_lookup != NULL)
			known = engine->container_lookup(engine->container_context, (struct dom_element *)node, &found_width, &found_height);
		if (!known) {
			engine->container_missed++;
			return;
		}

		/* Its width, and its height when it contains both. */
		*width = found_width;
		if (cached->style->container_type == CSS_CONTAINER_SIZE)
			*height = found_height;

		/* The size used is remembered (once for a container used again in a row). */
		use.element = (struct dom_element *)node;
		use.width = found_width;
		use.height = found_height;
		last = NULL;
		if (engine->container_uses.count != 0)
			last = wb_vector_at(&engine->container_uses, engine->container_uses.count - 1U);
		if (last == NULL || last->element != use.element) {
			error = wb_vector_push(&engine->container_uses, &use);
			if (error != 0)
				engine->container_missed++;
		}

		/* The container is found. */
		return;
	}
}

/*
 * Tells whether the @container conditions of a rule hold for the element being styled: they test the size of
 * its nearest query container (the width only for a container of the inline size), and fail without one.
 */
static int
cascade_container_holds(
	struct css_engine *engine,
	const struct css_media *conditions)
{
	struct cascade_cached *cached;
	struct dom_node *node;
	struct css_media_env env;
	float width;
	float height;
	float zoom;
	int missed;

	/* What the nearest container holds is not what a key tells: the style is its own. */
	engine->work.share_taint |= CASCADE_SHARE_CONTAINER;

	/* The container's size is the page's: a lane gives the style up before it looks at anything. */
	if (engine->work.ahead) {
		cascade_stop(engine, CSS_STOP_CONTAINER);
		return 0;
	}
	if (engine->work.current == NULL || engine->style_capacity == 0)
		return 0;
	for (node = engine->work.current->node.parent; node != NULL && node->type == DOM_ELEMENT; node = node->parent) {
		cached = cascade_style_slot(engine, (struct dom_element *)node);
		if (cached->element == NULL || cached->style->container_type == CSS_CONTAINER_NORMAL)
			continue;

		/* The container's size, as the layout (the page) knows it. */
		missed = engine->container_missed;
		cascade_container(engine, &width, &height);
		if (engine->container_missed != missed)
			return 0;
		if (cached->style->container_type != CSS_CONTAINER_SIZE)
			height = -1.0f;
		zoom = cached->style->zoom_eff > 0.0f ? cached->style->zoom_eff : 1.0f;
		env.width = width / zoom;
		env.height = height >= 0.0f ? height / zoom : height;
		env.dark = engine->dark;
		env.resolution = engine->base_zoom;
		env.device_width = 0.0f;
		env.device_height = 0.0f;
		env.scripting = engine->scripting;
		return css_media_matches(conditions, &env);
	}
	return 0;
}

/*
 * Computes a min(), max() or clamp() inside a sum in pixels:
 * a percentage it leaves is measured as the comparisons of cascade_calc
 * measure it.
 */
static float
cascade_calc_pixels(
	struct css_engine *engine,
	const struct css_calc *calc,
	float font_size,
	float basis)
{
	struct css_length length;

	/* The calculation, then its percentage in pixels. */
	length = cascade_calc(engine, calc, font_size, basis);
	if (length.unit == CSS_UNIT_PERCENT)
		return cascade_calc_term(length.value, cascade_calc_percent_scale(engine, basis)) + length.offset;

	/* The pixels. */
	return length.value;
}

/* The pixels one percent of a calculation stands for: of the basis, or of the viewport's width when it is negative. */
static float
cascade_calc_percent_scale(
	struct css_engine *engine,
	float basis)
{
	if (basis >= 0.0f)
		return basis / 100.0f;
	return engine->viewport_width * engine->base_zoom / 100.0f;
}

/*
 * Computes a whole calculated length, as its top level reads it: a NaN
 * anywhere in it is zero pixels, and an infinity the greatest finite
 * value of its sign.
 */
static struct css_length
cascade_calc_top(
	struct css_engine *engine,
	const struct css_calc *calc,
	float font_size,
	float basis)
{
	struct css_length length;

	/* The calculation, then the values that are not finite. */
	length = cascade_calc(engine, calc, font_size, basis);
	if (isnan(length.value) || isnan(length.offset)) {
		length.value = 0;
		length.unit = CSS_UNIT_PX;
		length.offset = 0;
		return length;
	}
	if (isinf(length.value))
		length.value = length.value < 0 ? -FLT_MAX : FLT_MAX;
	if (isinf(length.offset))
		length.offset = length.offset < 0 ? -FLT_MAX : FLT_MAX;
	return length;
}

/* Orders two applying declarations: rank, then specificity, then order. */
static int
cascade_compare(
	const void *left,
	const void *right)
{
	const struct cascade_match *a;
	const struct cascade_match *b;

	/* Compares field by field: a lower rank, specificity or order comes first. */
	a = left;
	b = right;
	if (a->rank < b->rank)
		return -1;
	if (a->rank > b->rank)
		return 1;

	/* Then the context: an outer tree's normal declarations win over an inner tree's, and the reverse for !important. */
	if (a->scoped != b->scoped) {
		if (a->declaration->important)
			return a->scoped ? 1 : -1;
		return a->scoped ? -1 : 1;
	}
	if (a->layer < b->layer)
		return -1;
	if (a->layer > b->layer)
		return 1;
	if (a->specificity < b->specificity)
		return -1;
	if (a->specificity > b->specificity)
		return 1;
	if (a->proximity > b->proximity)
		return -1;
	if (a->proximity < b->proximity)
		return 1;
	if (a->order < b->order)
		return -1;
	if (a->order > b->order)
		return 1;

	/* The same declaration. */
	return 0;
}

/*
 * Tells whether a candidate selector of the index applies to what is being
 * styled: the element itself, or its ::before or ::after.  While the
 * element itself is styled, a selector of its ::before or ::after that
 * matches marks the element's pseudo_seen instead.
 */
static int
cascade_candidate_matches(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_selector *selector)
{
	int pseudo;
	int matches;
	int kind;

	/* A selector for what is being styled is matched as it is. */
	pseudo = selector->compounds[selector->count - 1U].pseudo_element;
	if (pseudo == engine->work.pseudo_wanted) {
		matches = cascade_selector_test(engine, element, selector);
		return matches;
	}

	/* Only the element's own styling looks at the others, to see which pseudo-elements it has (a marker makes no box). */
	if (engine->work.pseudo_wanted != CSS_PSEUDO_ELEMENT_NONE || pseudo == CSS_PSEUDO_ELEMENT_OTHER ||
	    pseudo == CSS_PSEUDO_ELEMENT_MARKER)
		return 0;

	/* Only a slider has a thumb and a track: a rule for any element's must not mark the others. */
	if (pseudo == CSS_PSEUDO_ELEMENT_SLIDER_THUMB || pseudo == CSS_PSEUDO_ELEMENT_SLIDER_TRACK) {
		kind = dom_control_kind(element);
		if (kind != DOM_CONTROL_RANGE)
			return 0;
	}

	/* Nor do any but a progress bar and a meter have the boxes inside them. */
	if (((1 << pseudo) & CASCADE_PSEUDO_PROGRESS) != 0 && (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_PROGRESS))
		return 0;
	if (((1 << pseudo) & CASCADE_PSEUDO_METER) != 0 && (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_METER))
		return 0;

	/* A ::before or ::after selector that would match marks the element. */
	engine->work.pseudo_wanted = pseudo;
	matches = cascade_selector_test(engine, element, selector);
	engine->work.pseudo_wanted = CSS_PSEUDO_ELEMENT_NONE;
	if (matches) {
		engine->work.pseudo_seen |= 1 << pseudo;

		/* Which selector it is, added up so that the order they are met in does not matter. */
		engine->work.pseudo_rules_seen += (uint32_t)(((uintptr_t)selector >> 3) * 2654435761UL);
	}

	/* Its declarations are not the element's. */
	return 0;
}

/*
 * Tells whether an element matches a selector, for its style.  What the
 * selector asked of the places of elements among their siblings, and the
 * elements it asked a :has() of, are recorded on them (DOM_NODE_PLACE_*,
 * DOM_NODE_HAS_ASKED) only when the selector matches, or would match
 * with other places: matched again as if every place were the one wanted
 * (positional pseudo-classes, :has() and a :not() that asks of places hold,
 * and a sibling joined by + or ~ is taken to match), it fails only when no
 * place can make it match.  A :not() that asks nothing of places is matched
 * as it is: taken to hold, it would record the places a selector looked at
 * where no place can make it match (every ancestor a descendant combinator
 * passed, for one).
 * Anything else that could make it match changes the element or an
 * ancestor, and its style is computed again then.
 */
static int
cascade_selector_test(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_selector *selector)
{
	int matches;
	int could;
	int at;

	/* Inside another test (not expected), the notes are left to it. */
	if (engine->work.children_keeping)
		return cascade_selector_matches(engine, element, selector, selector->count - 1U, NULL);

	/* The notes are kept while the selector is matched. */
	engine->work.children_keeping = 1;
	engine->work.children_kept_count = 0;
	matches = cascade_selector_matches(engine, element, selector, selector->count - 1U, NULL);
	engine->work.children_keeping = 0;
	if (engine->work.children_kept_count == 0)
		return matches;

	/* A selector that did not match is matched again as if every place were the one it wants. */
	could = matches;
	if (!could) {
		engine->work.optimistic = 1;
		could = cascade_selector_matches(engine, element, selector, selector->count - 1U, NULL);
		engine->work.optimistic = 0;
		engine->work.optimistic_skip = 0;
	}

	/* What it asked is recorded when it can match. */
	for (at = 0; could && at < engine->work.children_kept_count; at++)
		cascade_node_flags(engine, engine->work.children_kept[at].node, engine->work.children_kept[at].flags);
	engine->work.children_kept_count = 0;
	return matches;
}

/*
 * Tells whether an element matches a selector's compounds up to index,
 * right to left.  With an anchor (the element a :has() is on), the first
 * compound must also stand in its combinator's relation to the anchor.
 */
static int
cascade_selector_matches(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_selector *selector,
	size_t index,
	struct dom_element *anchor)
{
	const struct css_compound *compound;
	struct dom_element *other;
	size_t part;
	int matches;

	/* While matching as if every place were wanted, a sibling's compound is taken to match (on the element, whose parent the sibling has). */
	compound = &selector->compounds[index];
	if (engine->work.optimistic_skip) {
		engine->work.optimistic_skip = 0;
	} else {
		/* ::part() and ::slotted() make the element the subject of a compound written about another element. */
		for (part = 0; part < compound->count; part++) {
			if (compound->simples[part].kind == CSS_SIMPLE_PART || compound->simples[part].kind == CSS_SIMPLE_SLOTTED)
				return cascade_shadow_matches(engine, element, selector, index, anchor, part);
		}

		/* The compound at index must match the element itself. */
		matches = cascade_compound_matches(engine, element, compound);
		if (!matches)
			return 0;
	}

	/* The first compound ends the selector, or relates it to the anchor. */
	if (index == 0) {
		if (anchor == NULL)
			return 1;
		matches = cascade_anchored(element, compound->combinator, anchor);
		return matches;
	}

	/* Then the compound on its left, through the combinator. */
	switch (compound->combinator) {
	case CSS_COMBINATOR_CHILD:
		other = cascade_selector_parent(engine, element);
		if (other == NULL || other == anchor)
			return 0;
		return cascade_selector_matches(engine, other, selector, index - 1U, anchor);
	case CSS_COMBINATOR_DESCENDANT:
		for (other = cascade_selector_parent(engine, element); other != NULL && other != anchor; other = cascade_selector_parent(engine, other)) {
			matches = cascade_selector_matches(engine, other, selector, index - 1U, anchor);
			if (matches)
				return 1;
		}

		/* Otherwise no descendant relation holds. */
		return 0;
	case CSS_COMBINATOR_NEXT:
		engine->work.share_touch++;
		if (engine->work.optimistic) {
			engine->work.optimistic_skip = 1;
			return cascade_selector_matches(engine, element, selector, index - 1U, anchor);
		}
		cascade_children_note(engine, element, cascade_adjacent_flags(selector, index));
		other = element != engine->work.copy_root ? cascade_previous_element(element) : NULL;
		if (other == NULL || other == anchor)
			return 0;
		return cascade_selector_matches(engine, other, selector, index - 1U, anchor);
	case CSS_COMBINATOR_SUBSEQUENT:
		engine->work.share_touch++;
		if (engine->work.optimistic) {
			engine->work.optimistic_skip = 1;
			return cascade_selector_matches(engine, element, selector, index - 1U, anchor);
		}
		cascade_children_note(engine, element, DOM_NODE_PLACE_PRECEDING);
		for (other = element != engine->work.copy_root ? cascade_previous_element(element) : NULL; other != NULL && other != anchor; other = cascade_previous_element(other)) {
			matches = cascade_selector_matches(engine, other, selector, index - 1U, anchor);
			if (matches)
				return 1;
		}

		/* Otherwise no earlier sibling matched. */
		return 0;
	default:
		return 0;
	}
}

/* Tells whether an element stands in a combinator's relation to an anchor (on the combinator's left). */
static int
cascade_anchored(
	struct dom_element *element,
	int combinator,
	struct dom_element *anchor)
{
	struct dom_element *other;

	/* The relation. */
	switch (combinator) {
	case CSS_COMBINATOR_CHILD:
		other = cascade_parent_element(element);
		return other == anchor;
	case CSS_COMBINATOR_NEXT:
		other = cascade_previous_element(element);
		return other == anchor;
	case CSS_COMBINATOR_SUBSEQUENT:
		for (other = cascade_previous_element(element); other != NULL; other = cascade_previous_element(other)) {
			if (other == anchor)
				return 1;
		}

		/* The anchor is not an earlier sibling. */
		return 0;
	default:
		for (other = cascade_parent_element(element); other != NULL; other = cascade_parent_element(other)) {
			if (other == anchor)
				return 1;
		}

		/* The anchor is not an ancestor. */
		return 0;
	}
}

/* Tells whether an element matches every simple selector of a compound. */
static int
cascade_compound_matches(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_compound *compound)
{
	const struct css_simple *simple;
	struct dom_node *scope;
	size_t index;
	int matches;
	int after;

	/* A selector reaches only the elements of its sheet's tree, and the host of that tree (through its simple selectors that can name it). */
	if (!engine->work.scope_any && element != engine->work.scope_bypass) {
		scope = cascade_tree_scope(element);
		if (scope != engine->work.sheet_scope && (engine->work.sheet_scope == NULL || dom_shadow_host(engine->work.sheet_scope) != element))
			return 0;
	}

	/* Every simple selector must match. */
	after = 0;
	for (index = 0; index < compound->count; index++) {
		simple = &compound->simples[index];
		if (simple->kind == CSS_SIMPLE_PSEUDO_ELEMENT)
			after = 1;

		/* After a view transition pseudo-element, the structural pseudo-classes are about its place among its siblings. */
		if (after && engine->work.vt_names && simple->kind == CSS_SIMPLE_PSEUDO_CLASS &&
		    (simple->pseudo == CSS_PSEUDO_FIRST_CHILD || simple->pseudo == CSS_PSEUDO_LAST_CHILD || simple->pseudo == CSS_PSEUDO_ONLY_CHILD)) {
			if (engine->work.pseudo_wanted == CSS_PSEUDO_ELEMENT_VT_ROOT)
				return 0;
			if (simple->pseudo == CSS_PSEUDO_FIRST_CHILD)
				matches = (engine->work.vt_siblings & CSS_VT_FIRST) != 0;
			else if (simple->pseudo == CSS_PSEUDO_LAST_CHILD)
				matches = (engine->work.vt_siblings & CSS_VT_LAST) != 0;
			else
				matches = engine->work.vt_siblings == (CSS_VT_FIRST | CSS_VT_LAST);
			if (!matches)
				return 0;
			continue;
		}
		matches = cascade_simple_matches(engine, element, simple);
		if (!matches)
			return 0;
	}

	/* A view transition pseudo-element's name and classes, while one is styled. */
	if (engine->work.vt_names && compound->pseudo_element >= CSS_PSEUDO_ELEMENT_VT_ROOT) {
		if (compound->pseudo_name != NULL &&
		    (engine->work.vt_name == NULL || !vm_string_equal(compound->pseudo_name, engine->work.vt_name)))
			return 0;
		for (index = 0; index < (size_t)compound->pseudo_class_count; index++) {
			size_t other;

			for (other = 0; other < (size_t)engine->work.vt_class_count; other++) {
				if (vm_string_equal(compound->pseudo_classes[index], engine->work.vt_classes[other]))
					break;
			}
			if (other == (size_t)engine->work.vt_class_count)
				return 0;
		}
	}

	/* The compound matches. */
	return 1;
}

/* Tells whether an element matches one simple selector. */
static int
cascade_simple_matches(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_simple *simple)
{
	struct dom_attribute *attribute;
	struct vm_string *const *atoms;
	size_t count;
	size_t position;
	int matches;
	int insensitive;
	int html_type;
	int error;

	/* The host of the sheet's tree is featureless: only :host, :scope and the lists that hold them can match it. */
	if (!engine->work.scope_any && engine->work.sheet_scope != NULL && element != engine->work.scope_bypass &&
	    dom_shadow_host(engine->work.sheet_scope) == element) {
		if (simple->kind != CSS_SIMPLE_PSEUDO_CLASS)
			return 0;
		if (simple->pseudo != CSS_PSEUDO_HOST && simple->pseudo != CSS_PSEUDO_HOST_FN && simple->pseudo != CSS_PSEUDO_HOST_CONTEXT &&
		    simple->pseudo != CSS_PSEUDO_SCOPE && simple->pseudo != CSS_PSEUDO_SCOPE_NEST && simple->pseudo != CSS_PSEUDO_IS)
			return 0;
	}

	/* The kind of selector. */
	switch (simple->kind) {
	case CSS_SIMPLE_UNIVERSAL:
		return 1;
	case CSS_SIMPLE_TYPE:
		/* An XML document's names match the selector's name as written. */
		if (cascade_names_exact(element))
			return element->local_name == (simple->exact != NULL ? simple->exact : simple->name);

		/* HTML element names match case-insensitively; theirs are lower case already, and other names of an HTML document are folded here. */
		if (element->local_name == simple->name)
			return 1;
		return cascade_type_folds(element) && cascade_name_folded(element->local_name, simple->name);
	case CSS_SIMPLE_ID:
		attribute = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_id);
		if (attribute == NULL)
			return 0;
		return vm_string_equal(attribute->value, simple->name);
	case CSS_SIMPLE_CLASS:
		attribute = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_class);
		if (attribute == NULL)
			return 0;

		/* The attribute's words as atoms (a failure to keep them falls back to comparing characters). */
		error = cascade_class_atoms(engine, attribute->value, &atoms, &count);
		if (error != 0)
			return cascade_has_class(attribute->value, simple->name);

		/* The selector's name is an atom: one of the words' atoms is it, or none is. */
		for (position = 0; position < count; position++) {
			if (atoms[position] == simple->name)
				return 1;
		}

		/* The element does not have the class. */
		return 0;
	case CSS_SIMPLE_ATTRIBUTE:
		/* A foreign element of an HTML document keeps its attribute names' case (viewBox): they match the selector's name without it. */
		if (cascade_type_folds(element))
			return cascade_attribute_folded(element, simple);

		/* With *| each attribute of the name is asked, whatever its namespace. */
		if (simple->any_namespace)
			return cascade_attribute_any(element, simple);

		/* An XML document's attribute names match the selector's name as written. */
		if (cascade_names_exact(element) && simple->exact != NULL)
			attribute = dom_element_find_attribute(element, DOM_NS_NONE, simple->exact);
		else
			attribute = dom_element_find_attribute(element, DOM_NS_NONE, simple->name);
		if (attribute == NULL)
			return 0;

		/* HTML type values match without case unless an explicit s flag overrides the host language. */
		html_type = element->ns == DOM_NS_HTML && element->node.document->content == DOM_CONTENT_HTML &&
		    vm_string_equal_ascii(simple->name, "type");
		insensitive = simple->case_insensitive;
		if (!simple->case_sensitive && html_type)
			insensitive = 1;
		return cascade_attribute_matches(attribute->value, simple, insensitive, html_type);
	case CSS_SIMPLE_PSEUDO_CLASS:
		matches = cascade_pseudo_class(engine, element, simple);
		return matches;
	case CSS_SIMPLE_PSEUDO_ELEMENT:
		/* A pseudo-element matches while its own style is computed. */
		return simple->pseudo == engine->work.pseudo_wanted;
	default:
		return 0;
	}
}

/* Finds the nearest declared HTML or namespaced XML language for this element. */
static int
cascade_language(
	struct dom_element *element,
	const struct vm_string *range)
{
	struct dom_element *ancestor;
	struct vm_string *language;
	int matches;

	/* Walks the actual element ancestry, stopping at the first declared language. */
	ancestor = element;
	while (ancestor != NULL) {
		language = cascade_language_declared(ancestor);

		/* An explicit empty language stops inheritance and matches no nonempty range. */
		if (language != NULL) {
			matches = cascade_language_matches(language, range);
			if (!matches)
				return 0;

			/* The nearest declaration matches without consulting more distant ancestors. */
			return 1;
		}

		/* Inherits only when this element has no language declaration of its own. */
		ancestor = cascade_parent_element(ancestor);
	}

	/* No document metadata or protocol language is available in this embedding. */
	return 0;
}

/* Finds the language an element itself declares (NULL for none): a namespaced XML lang before an HTML lang attribute. */
static struct vm_string *
cascade_language_declared(
	struct dom_element *element)
{
	struct dom_attribute *attribute;
	size_t index;

	/* A namespaced XML language takes precedence over an HTML lang attribute. */
	for (index = 0; index < element->attribute_count; index++) {
		attribute = &element->attributes[index];
		if (attribute->ns != DOM_NS_XML)
			continue;

		/* Only XML's lang local name defines inherited human language. */
		if (vm_string_equal_ascii(attribute->name, "lang"))
			return attribute->value;
	}

	/* HTML elements may declare language in their ordinary lang attribute. */
	if (element->ns == DOM_NS_HTML)
		return dom_attribute_ascii(element, "lang");
	return NULL;
}

/* Tells which css_language a declared language is, by its primary subtag (ASCII folded). */
static int
cascade_language_kind(
	const struct vm_string *language)
{
	uint16_t first;
	uint16_t second;

	/* Only a two-letter primary subtag names one of the languages that choose the kanji's forms. */
	if (language->length < 2 || (language->length > 2 && vm_string_at(language, 2) != '-'))
		return CSS_LANGUAGE_DEFAULT;
	first = vm_string_at(language, 0);
	second = vm_string_at(language, 1);
	if (first >= 'A' && first <= 'Z')
		first += 'a' - 'A';
	if (second >= 'A' && second <= 'Z')
		second += 'a' - 'A';

	/* Japanese, or Chinese and Korean. */
	if (first == 'j' && second == 'a')
		return CSS_LANGUAGE_JAPANESE;
	if ((first == 'z' && second == 'h') || (first == 'k' && second == 'o'))
		return CSS_LANGUAGE_OTHER_HAN;
	return CSS_LANGUAGE_DEFAULT;
}

/* Compares a language with a single range using ASCII folding and a hyphen boundary. */
static int
cascade_language_matches(
	const struct vm_string *language,
	const struct vm_string *range)
{
	size_t index;
	uint16_t actual;
	uint16_t expected;

	/* A nonempty range cannot match a shorter or explicitly unknown language. */
	if (range == NULL || range->length == 0)
		return 0;

	/* The complete range must fit before inspecting a following boundary. */
	if (language->length < range->length)
		return 0;

	/* Language-range comparison folds ASCII only, without allocating VM strings. */
	for (index = 0; index < range->length; index++) {
		actual = vm_string_at(language, index);
		expected = vm_string_at(range, index);

		/* Uppercase ASCII in the declared language has no semantic difference. */
		if (actual >= 'A' && actual <= 'Z')
			actual += 'a' - 'A';

		/* Applies the same ASCII folding to the selector's range. */
		if (expected >= 'A' && expected <= 'Z')
			expected += 'a' - 'A';

		/* A differing unit prevents both exact and hyphen-prefix matches. */
		if (actual != expected)
			return 0;
	}

	/* Exact language equality needs no suffix separator. */
	if (language->length == range->length)
		return 1;

	/* A longer language matches only at a language-subtag separator. */
	actual = vm_string_at(language, range->length);
	if (actual != '-')
		return 0;

	/* Succeeded: the selector names this language or one of its parent ranges. */
	return 1;
}

/*
 * Tells whether selectors ask nothing of places among siblings, themselves or in the selectors they hold: no
 * positional pseudo-class, no + or ~, and no :has() (which holds when matching as if every place were wanted).
 */
static int
cascade_places_free(
	const struct css_selector *selectors,
	size_t count)
{
	const struct css_compound *compound;
	const struct css_simple *simple;
	size_t selector;
	size_t index;
	size_t at;

	/* Each compound of each selector, with the combinator that joins it, and each simple selector of it. */
	for (selector = 0; selector < count; selector++) {
		for (index = 0; index < selectors[selector].count; index++) {
			compound = &selectors[selector].compounds[index];
			if (compound->combinator == CSS_COMBINATOR_NEXT || compound->combinator == CSS_COMBINATOR_SUBSEQUENT)
				return 0;
			for (at = 0; at < compound->count; at++) {
				simple = &compound->simples[at];
				if (simple->kind == CSS_SIMPLE_PSEUDO_CLASS) {
					switch (simple->pseudo) {
					case CSS_PSEUDO_FIRST_CHILD:
					case CSS_PSEUDO_LAST_CHILD:
					case CSS_PSEUDO_ONLY_CHILD:
					case CSS_PSEUDO_NTH_CHILD:
					case CSS_PSEUDO_NTH_LAST_CHILD:
					case CSS_PSEUDO_NTH_OF_TYPE:
					case CSS_PSEUDO_NTH_LAST_OF_TYPE:
					case CSS_PSEUDO_FIRST_OF_TYPE:
					case CSS_PSEUDO_LAST_OF_TYPE:
					case CSS_PSEUDO_ONLY_OF_TYPE:
					case CSS_PSEUDO_HAS:
						return 0;
					default:
						break;
					}
				}
				if (simple->argument_count != 0 && !cascade_places_free(simple->arguments, simple->argument_count))
					return 0;
			}
		}
	}
	return 1;
}

/* Tells whether an element matches a pseudo-class. */
static int
cascade_pseudo_class(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_simple *simple)
{
	struct dom_node *child;
	const struct dom_character_data *text;
	struct vm_string *attribute;
	struct wb_units value;
	struct dom_element *form;
	int kind;
	int matches;
	int disabled;
	int required;
	int error;

	/* What a pseudo-class tells is not in the key (but :not() and :is() tell it by their arguments, and the root and the view transition are the same for every element of a key). */
	switch (simple->pseudo) {
	case CSS_PSEUDO_NOT:
	case CSS_PSEUDO_IS:
	case CSS_PSEUDO_ROOT:
	case CSS_PSEUDO_NEVER:
	case CSS_PSEUDO_ACTIVE_VT:
	case CSS_PSEUDO_ACTIVE_VT_TYPE:
		break;
	case CSS_PSEUDO_SCOPE:
	case CSS_PSEUDO_SCOPE_NEST:
		if (engine->work.scope_root != NULL)
			engine->work.share_touch++;
		break;
	default:
		engine->work.share_touch++;
		break;
	}

	/* Matching as if every place were wanted: what depends on places (in :has(), and in a :not() that asks of places, too) holds. */
	if (engine->work.optimistic) {
		switch (simple->pseudo) {
		case CSS_PSEUDO_FIRST_CHILD:
		case CSS_PSEUDO_LAST_CHILD:
		case CSS_PSEUDO_ONLY_CHILD:
		case CSS_PSEUDO_NTH_CHILD:
		case CSS_PSEUDO_NTH_LAST_CHILD:
		case CSS_PSEUDO_NTH_OF_TYPE:
		case CSS_PSEUDO_NTH_LAST_OF_TYPE:
		case CSS_PSEUDO_FIRST_OF_TYPE:
		case CSS_PSEUDO_LAST_OF_TYPE:
		case CSS_PSEUDO_ONLY_OF_TYPE:
		case CSS_PSEUDO_HAS:
			return 1;
		case CSS_PSEUDO_NOT:
			if (!cascade_places_free(simple->arguments, simple->argument_count))
				return 1;
			break;
		default:
			break;
		}
	}

	/* The pseudo-class. */
	switch (simple->pseudo) {
	case CSS_PSEUDO_ROOT:
		return element->node.parent != NULL && element->node.parent->type == DOM_DOCUMENT;
	case CSS_PSEUDO_ACTIVE_VT:
		return engine->vt_active && element->node.parent != NULL && element->node.parent->type == DOM_DOCUMENT;
	case CSS_PSEUDO_ACTIVE_VT_TYPE:
		return engine->vt_active && element->node.parent != NULL && element->node.parent->type == DOM_DOCUMENT &&
		    cascade_vt_type_matches(engine, simple->value);
	case CSS_PSEUDO_SCOPE:
	case CSS_PSEUDO_SCOPE_NEST:
		/* The scope's root inside @scope, the root element elsewhere. */
		if (engine->work.scope_root != NULL)
			return element == engine->work.scope_root;
		return element->node.parent != NULL && element->node.parent->type == DOM_DOCUMENT;
	case CSS_PSEUDO_HOST:
	case CSS_PSEUDO_HOST_FN:
	case CSS_PSEUDO_HOST_CONTEXT:
		return cascade_host_matches(engine, element, simple);
	case CSS_PSEUDO_HOVER:
	case CSS_PSEUDO_ACTIVE:
	case CSS_PSEUDO_FOCUS:
	case CSS_PSEUDO_FOCUS_VISIBLE:
	case CSS_PSEUDO_FOCUS_WITHIN:
		/* The states the page gave the element. */
		return (element->user_state & css_index_user_state(simple->pseudo)) != 0U;
	case CSS_PSEUDO_FIRST_CHILD:
		if (element == engine->work.copy_root)
			return 1;
		cascade_children_note(engine, element, DOM_NODE_PLACE_FIRST);
		return cascade_previous_element(element) == NULL && element->node.parent != NULL && element->node.parent->type != DOM_DOCUMENT;
	case CSS_PSEUDO_LAST_CHILD:
		if (element == engine->work.copy_root)
			return 1;
		cascade_children_note(engine, element, DOM_NODE_PLACE_LAST);
		return cascade_next_element(element) == NULL && element->node.parent != NULL && element->node.parent->type != DOM_DOCUMENT;
	case CSS_PSEUDO_ONLY_CHILD:
		cascade_children_note(engine, element, DOM_NODE_PLACE_FIRST | DOM_NODE_PLACE_LAST);
		return element == engine->work.copy_root || (cascade_previous_element(element) == NULL && cascade_next_element(element) == NULL);
	case CSS_PSEUDO_LANG:
		/* The nearest declared language controls both this element and its descendants. */
		matches = cascade_language(element, simple->value);
		return matches;
	case CSS_PSEUDO_DIR:
		return simple->nth_a != CASCADE_DIR_NONE && cascade_directionality(engine, element) == simple->nth_a;
	case CSS_PSEUDO_EMPTY:
		/* Elements and text containing any data prevent structural emptiness. */
		for (child = element->node.first_child; child != NULL; child = child->next) {
			/* Any namespace's element is real structural content. */
			if (child->type == DOM_ELEMENT)
				return 0;

			/* Empty text nodes and comments do not contribute content. */
			if (child->type == DOM_TEXT) {
				text = (const struct dom_character_data *)child;
				if (text->data.length != 0)
					return 0;
			}
		}

		/* No element or nonempty text child prevents the match. */
		return 1;
	case CSS_PSEUDO_LINK:
	case CSS_PSEUDO_VISITED:
	case CSS_PSEUDO_ANY_LINK:
		/* Link history applies only to HTML hyperlinks with an href. */
		if (!cascade_is_link(engine, element))
			return 0;

		/* Script-visible matching is intentionally always unvisited. */
		if (simple->pseudo == CSS_PSEUDO_ANY_LINK)
			return 1;
		if (!engine->work.visited_pass) {
			/* The visited pass may match it otherwise, and give another color (cascade_paint_color). */
			engine->work.visited_looked = 1;
			return simple->pseudo == CSS_PSEUDO_LINK;
		}

		/* The visited pass uses only navigations the owning page observed. */
		if (engine->work.ahead) {
			if (engine->work.visited_read == NULL || engine->work.visited_read(engine->work.visited_read_context, element, &matches) != 0) {
				cascade_stop(engine, CSS_STOP_VISITED);
				return 0;
			}
		} else {
			matches = engine->visited_lookup(engine->visited_context, element);
		}
		if (simple->pseudo == CSS_PSEUDO_VISITED)
			return matches;
		return !matches;
	case CSS_PSEUDO_NOT:
		matches = cascade_any_matches(engine, element, simple);
		return !matches;
	case CSS_PSEUDO_IS:
		matches = cascade_any_matches(engine, element, simple);
		return matches;
	case CSS_PSEUDO_HAS:
		matches = cascade_has(engine, element, simple);
		return matches;
	case CSS_PSEUDO_NTH_CHILD:
	case CSS_PSEUDO_NTH_LAST_CHILD:
	case CSS_PSEUDO_NTH_OF_TYPE:
	case CSS_PSEUDO_NTH_LAST_OF_TYPE:
	case CSS_PSEUDO_FIRST_OF_TYPE:
	case CSS_PSEUDO_LAST_OF_TYPE:
		matches = cascade_nth(engine, element, simple);
		return matches;
	case CSS_PSEUDO_ONLY_OF_TYPE:
		matches = cascade_nth(engine, element, simple);
		return matches;
	case CSS_PSEUDO_DISABLED:
	case CSS_PSEUDO_ENABLED:
		/* Only an element that can be disabled is in either state. */
		matches = cascade_disabled(element, &disabled);
		if (!matches)
			return 0;
		if (simple->pseudo == CSS_PSEUDO_DISABLED)
			return disabled;
		return !disabled;
	case CSS_PSEUDO_CHECKED:
		/* A checked checkbox or radio button, or an option by its selectedness (what script and the person gave it, not the attribute). */
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_OPTION)
			return element->option_selected != 0;

		/* Otherwise only a checkbox or a radio button can be checked. */
		kind = dom_control_kind(element);
		if (kind != DOM_CONTROL_CHECKBOX && kind != DOM_CONTROL_RADIO)
			return 0;
		matches = dom_control_checked(element);
		return matches;
	case CSS_PSEUDO_PLACEHOLDER_SHOWN:
		/* A field with a placeholder and no value. */
		attribute = dom_attribute_ascii(element, "placeholder");
		if (attribute == NULL)
			return 0;
		wb_units_init(&value);
		error = dom_control_value(element, &value);
		matches = 0;
		if (error == 0 && value.length == 0)
			matches = 1;
		wb_units_release(&value);
		return matches;
	case CSS_PSEUDO_REQUIRED:
	case CSS_PSEUDO_OPTIONAL:
		/* Only a control that takes a value or a choice is in either state. */
		matches = cascade_required(element, &required);
		if (!matches)
			return 0;
		if (simple->pseudo == CSS_PSEUDO_REQUIRED)
			return required;
		return !required;
	case CSS_PSEUDO_READ_WRITE:
	case CSS_PSEUDO_READ_ONLY:
		/* Only an HTML element is in either state, :read-only being the one that is not read-write. */
		if (element->ns != DOM_NS_HTML)
			return 0;
		matches = dom_element_read_write(element);
		if (simple->pseudo == CSS_PSEUDO_READ_WRITE)
			return matches;
		return !matches;
	case CSS_PSEUDO_DEFINED:
		/* An element that is not a custom element waiting for its definition (or one whose upgrade failed). */
		return dom_element_defined(element);
	case CSS_PSEUDO_TARGET:
		/* The element the document's URL fragment names. */
		return element->node.document->target == &element->node;
	case CSS_PSEUDO_POPOVER_OPEN:
		/* A popover that is showing (a modal dialog is in the top layer too, but is no popover). */
		return element->popover_open != 0 && !element->dialog_modal && !element->fullscreen;
	case CSS_PSEUDO_MODAL:
		/* A dialog shown as a modal one. */
		return element->popover_open != 0 && element->dialog_modal;
	case CSS_PSEUDO_NATIVE_LOOK:
		/* The box inside a meter that is being styled. */
		return engine->work.native_look;
	case CSS_PSEUDO_FULLSCREEN:
		/* An element its document holds fullscreen. */
		return element->fullscreen == 1;
	case CSS_PSEUDO_OPEN:
		/* A details or dialog element with its open attribute (no picker of a select or an input is shown as open). */
		if (element->ns != DOM_NS_HTML || (element->tag != DOM_TAG_DETAILS && element->tag != DOM_TAG_DIALOG))
			return 0;
		return dom_attribute_ascii(element, "open") != NULL;
	case CSS_PSEUDO_DEFAULT:
		/* A checkbox or a radio button that is checked by its attribute, an option that is selected by its attribute, and the first submit button of a form. */
		if (element->ns != DOM_NS_HTML)
			return 0;
		if (element->tag == DOM_TAG_OPTION)
			return dom_attribute_ascii(element, "selected") != NULL;
		kind = dom_control_kind(element);
		if (kind == DOM_CONTROL_CHECKBOX || kind == DOM_CONTROL_RADIO)
			return dom_attribute_ascii(element, "checked") != NULL;
		if (kind != DOM_CONTROL_SUBMIT)
			return 0;
		form = dom_form_owner(element);
		if (form == NULL)
			return 0;
		return dom_form_default_button(form) == element;
	case CSS_PSEUDO_INDETERMINATE:
		/* A checkbox a script made so, a radio button of a group that has none checked, and a progress bar without a value. */
		if (element->ns != DOM_NS_HTML)
			return 0;
		if (element->tag == DOM_TAG_PROGRESS)
			return dom_attribute_ascii(element, "value") == NULL;
		kind = dom_control_kind(element);
		if (kind == DOM_CONTROL_CHECKBOX)
			return element->control != NULL && element->control->indeterminate != 0;
		if (kind == DOM_CONTROL_RADIO)
			return dom_input_checked_radio(element) == NULL;
		return 0;
	case CSS_PSEUDO_VALID:
	case CSS_PSEUDO_INVALID:
		/* A control that is validated, or a form or a fieldset by the controls of it. */
		matches = cascade_validity(engine, element);
		if (simple->pseudo == CSS_PSEUDO_VALID)
			return matches == 1;
		return matches == 2;
	case CSS_PSEUDO_USER_VALID:
	case CSS_PSEUDO_USER_INVALID:
		/* Only an element the user interacted with, or whose form the user tried to submit. */
		if (element->ns != DOM_NS_HTML || !element->user_validity)
			return 0;

		/* Only an input, a textarea and a select can match. */
		if (element->tag != DOM_TAG_INPUT && element->tag != DOM_TAG_TEXTAREA && element->tag != DOM_TAG_SELECT)
			return 0;

		/* A control that is validated answers by its validity, as :valid and :invalid do. */
		matches = cascade_validity(engine, element);
		if (simple->pseudo == CSS_PSEUDO_USER_VALID)
			return matches == 1;
		return matches == 2;
	case CSS_PSEUDO_IN_RANGE:
	case CSS_PSEUDO_OUT_OF_RANGE:
		/* The value of a control that has a range, being within it or not. */
		matches = dom_control_range(element);
		if (simple->pseudo == CSS_PSEUDO_IN_RANGE)
			return matches == 1;
		return matches == 2;
	default:
		return 0;
	}
}

/*
 * Tells how an element stands to constraint validation: 0 when it is
 * neither valid nor invalid, 1 when valid and 2 when invalid.  A control
 * that is validated answers for itself; a form for the controls it owns and
 * a fieldset for the controls below it (whether or not it is validated).
 * Every element below a form can ask it, so what it answered is remembered
 * until the document changes.
 */
static int
cascade_validity(
	struct css_engine *engine,
	struct dom_element *element)
{
	struct dom_node *root;
	struct dom_node *node;
	struct dom_element *x;
	struct dom_element *owner;
	struct cascade_validity_memo *kept;
	uint32_t generation;
	int answer;
	int known;
	int validity;

	if (element->ns != DOM_NS_HTML)
		return 0;

	/* A form and a fieldset: invalid when a validated control of theirs is. */
	if (element->tag == DOM_TAG_FORM || element->tag == DOM_TAG_FIELDSET) {
		/* What it answered since the document last changed (the generation read before the walk). */
		generation = element->node.document->generation;
		kept = cascade_validity_kept(engine, element);
		if (kept != NULL && kept->element == element && kept->document == element->node.document && kept->generation == generation)
			return kept->validity;

		/* Its controls, up to the first that is invalid; one that could not be checked is taken as valid, and the answer is not kept. */
		answer = 1;
		known = 1;
		root = &element->node;
		if (element->tag == DOM_TAG_FORM) {
			while (root->parent != NULL)
				root = root->parent;
		}
		for (node = root; node != NULL; node = cascade_form_next(node, root)) {
			if (node->type != DOM_ELEMENT)
				continue;
			x = (struct dom_element *)node;
			if (!dom_form_listed(x))
				continue;
			if (element->tag == DOM_TAG_FORM) {
				owner = dom_form_owner(x);
				if (owner != element)
					continue;
			}
			validity = cascade_control_validity(engine, x);
			if (validity < 0)
				known = 0;
			if (validity == 2) {
				answer = 2;
				known = 1;
				break;
			}
		}

		/* Only an element in a document's tree is remembered: one out of it may be dropped and another made in its place. */
		if (kept != NULL && known && dom_is_connected(&element->node)) {
			kept->element = element;
			kept->document = element->node.document;
			kept->generation = generation;
			kept->validity = answer;
		}
		return answer;
	}

	/* A control; a check that failed is taken as valid. */
	validity = cascade_control_validity(engine, element);
	if (validity < 0)
		return 1;
	return validity;
}

/*
 * Finds the place in the memo of a form's or a fieldset's answer to :valid
 * and :invalid, or NULL when none can be kept: without the memory for it, and
 * for an engine whose sheets do not ask.  A change of a control's validity
 * moves the document's generation on only when a sheet asks
 * (css_engine_control_validity), so a script's query alone is worked out.
 */
static struct cascade_validity_memo *
cascade_validity_kept(
	struct css_engine *engine,
	const struct dom_element *element)
{
	size_t place;

	if (!engine->features_valid || (engine->features & CASCADE_FEATURE_VALIDITY) == 0U)
		return NULL;
	if (engine->work.validity_memo == NULL)
		engine->work.validity_memo = calloc(CASCADE_VALIDITY_MEMO, sizeof(*engine->work.validity_memo));
	if (engine->work.validity_memo == NULL)
		return NULL;
	place = (((uintptr_t)element >> 4) * 2654435761U) & (CASCADE_VALIDITY_MEMO - 1U);
	return &engine->work.validity_memo[place];
}

/*
 * Tells whether a control is validated and valid: 0 when it is not
 * validated, 1 when it is valid, 2 when it is invalid, and -1 when that is
 * not known: memory ran out, or a lane asked.  What the DOM alone cannot say
 * (a pattern or a URL) the page is asked, which keeps what it computed with
 * the control, so a lane gives the style up instead.
 */
static int
cascade_control_validity(
	struct css_engine *engine,
	struct dom_element *element)
{
	unsigned flags;
	unsigned unknown;
	int barred;
	int error;

	/* What the document alone tells. */
	barred = dom_control_barred(element);
	if (barred)
		return 0;
	error = dom_control_validity(element, &flags, &unknown);
	if (error != 0)
		return -1;
	if (flags != 0U)
		return 2;
	if (unknown == 0U || engine->control_check == NULL)
		return 1;

	/* What only the page tells, on the thread that keeps the styles. */
	if (engine->work.ahead) {
		cascade_stop(engine, CSS_STOP_FORM);
		return -1;
	}
	flags = unknown;
	error = engine->control_check(engine->control_context, element, &flags);
	if (error != 0)
		return -1;
	if (flags != 0U)
		return 2;
	return 1;
}

/* Tells whether an element matches any selector of an :is() or :not() argument list. */
static int
cascade_any_matches(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_simple *simple)
{
	const struct css_selector *selector;
	size_t index;
	int matches;

	/* Each selector of the list, as for the element itself. */
	for (index = 0; index < simple->argument_count; index++) {
		selector = &simple->arguments[index];
		if (selector->count == 0)
			continue;
		matches = cascade_selector_matches(engine, element, selector, selector->count - 1U, NULL);
		if (matches)
			return 1;
	}

	/* None matched. */
	return 0;
}

/*
 * Tells whether an element has what a :has() argument asks for: an
 * element among its descendants, or its later siblings and theirs, that a
 * relative selector matches anchored at the element.
 */
static int
cascade_has(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_simple *simple)
{
	int matches;

	/* What is below an element is not in the key. */
	engine->work.share_touch++;

	/* The element is one a style may hang on the answer of (cascade_has_try looks for it). */
	cascade_children_note(engine, element, DOM_NODE_HAS_ASKED);

	/* What the elements it looks at ask of their places does not style them (a change among them is traced by cascade_has_invalidate). */
	engine->work.children_quiet++;
	matches = cascade_has_look(engine, element, simple);
	engine->work.children_quiet--;
	return matches;
}

/* Looks for what a :has() argument asks for (cascade_has). */
static int
cascade_has_look(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_simple *simple)
{
	struct dom_node *sibling;
	size_t index;
	int siblings;
	int matches;
	int reach;

	/* The descendants, as deep as an argument reaches. */
	reach = cascade_has_levels(simple);
	matches = cascade_has_below(engine, &element->node, simple, element, 0, reach);
	if (matches)
		return 1;

	/* The later siblings and their descendants, when a selector starts with + or ~. */
	siblings = 0;
	for (index = 0; index < simple->argument_count; index++) {
		if (simple->arguments[index].compounds[0].combinator == CSS_COMBINATOR_NEXT)
			siblings = 1;
		if (simple->arguments[index].compounds[0].combinator == CSS_COMBINATOR_SUBSEQUENT)
			siblings = 1;
	}

	/* Without one, the siblings are not looked at. */
	if (!siblings)
		return 0;

	/* Each later sibling, itself and below. */
	for (sibling = element->node.next; sibling != NULL; sibling = sibling->next) {
		if (sibling->type != DOM_ELEMENT)
			continue;
		matches = cascade_any_relative(engine, (struct dom_element *)sibling, simple, element);
		if (matches)
			return 1;
		matches = cascade_has_below(engine, sibling, simple, element, 0, reach);
		if (matches)
			return 1;
	}

	/* Nothing matched. */
	return 0;
}

/*
 * Tells how many levels below the anchor, or below a later sibling of it
 * that a + or ~ leads to, an element matching a :has() argument can lie:
 * the most child combinators of an argument, since + and ~ stay on a
 * level.  A descendant combinator reaches any depth (CASCADE_HAS_DEPTH + 1).
 */
static int
cascade_has_levels(
	const struct css_simple *simple)
{
	const struct css_selector *selector;
	size_t index;
	size_t at;
	int levels;
	int reach;

	/* The deepest argument. */
	reach = 0;
	for (index = 0; index < simple->argument_count; index++) {
		selector = &simple->arguments[index];
		levels = 0;
		for (at = 0; at < selector->count; at++) {
			switch (selector->compounds[at].combinator) {
			case CSS_COMBINATOR_CHILD:
				levels++;
				break;
			case CSS_COMBINATOR_NEXT:
			case CSS_COMBINATOR_SUBSEQUENT:
				break;
			default:
				return CASCADE_HAS_DEPTH + 1;
			}
		}
		if (levels > reach)
			reach = levels;
	}

	/* Succeeded: no argument goes deeper. */
	return reach;
}

/* Tells whether an element below a node (at most reach levels) matches a relative selector of :has() anchored at anchor. */
static int
cascade_has_below(
	struct css_engine *engine,
	struct dom_node *node,
	const struct css_simple *simple,
	struct dom_element *anchor,
	int depth,
	int reach)
{
	struct dom_node *child;
	int matches;

	/* Stops below the deepest level an argument reaches (depth is the level of node, its children one more). */
	if (depth >= reach)
		return 0;

	/* Each element child, itself then its own descendants. */
	for (child = node->first_child; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;
		matches = cascade_any_relative(engine, (struct dom_element *)child, simple, anchor);
		if (matches)
			return 1;
		matches = cascade_has_below(engine, child, simple, anchor, depth + 1, reach);
		if (matches)
			return 1;
	}

	/* Nothing below matched. */
	return 0;
}

/* Tells whether an element matches any relative selector of a :has() anchored at anchor. */
static int
cascade_any_relative(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_simple *simple,
	struct dom_element *anchor)
{
	const struct css_selector *selector;
	size_t index;
	int matches;

	/* Each relative selector. */
	for (index = 0; index < simple->argument_count; index++) {
		selector = &simple->arguments[index];
		matches = cascade_selector_matches(engine, element, selector, selector->count - 1U, anchor);
		if (matches)
			return 1;
	}

	/* None matched. */
	return 0;
}

/*
 * Tells whether an element's place among its siblings matches an
 * :nth-*() (an+b, counting from 1, of every element or of its type, from
 * the start or the end) or a :*-of-type pseudo-class.
 */
static int
cascade_nth(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_simple *simple)
{
	struct dom_node *node;
	struct dom_element *other;
	int of_type;
	int of_selector;
	int from_end;
	int place;
	int after;
	int step;

	/* What is counted, and from which end. */
	of_type = 0;
	from_end = 0;
	if (simple->pseudo == CSS_PSEUDO_NTH_OF_TYPE ||
	    simple->pseudo == CSS_PSEUDO_NTH_LAST_OF_TYPE ||
	    simple->pseudo == CSS_PSEUDO_FIRST_OF_TYPE ||
	    simple->pseudo == CSS_PSEUDO_LAST_OF_TYPE ||
	    simple->pseudo == CSS_PSEUDO_ONLY_OF_TYPE)
		of_type = 1;
	if (simple->pseudo == CSS_PSEUDO_NTH_LAST_CHILD ||
	    simple->pseudo == CSS_PSEUDO_NTH_LAST_OF_TYPE ||
	    simple->pseudo == CSS_PSEUDO_LAST_OF_TYPE)
		from_end = 1;

	/* What the place depends on (what :nth-last-*() asks of the elements before it is told to the parent). */
	if (simple->pseudo == CSS_PSEUDO_FIRST_OF_TYPE)
		cascade_children_note(engine, element, DOM_NODE_PLACE_TYPE_FIRST);
	else if (simple->pseudo == CSS_PSEUDO_LAST_OF_TYPE)
		cascade_children_note(engine, element, DOM_NODE_PLACE_TYPE_LAST);
	else if (simple->pseudo == CSS_PSEUDO_ONLY_OF_TYPE)
		cascade_children_note(engine, element, DOM_NODE_PLACE_TYPE_FIRST | DOM_NODE_PLACE_TYPE_LAST);
	else if (!from_end)
		cascade_children_note(engine, element, DOM_NODE_PLACE_PRECEDING);
	else if (element->node.parent != NULL)
		cascade_children_note_parent(engine, element->node.parent, DOM_NODE_PLACE_FROM_END);

	/* The root element, or an element in no tree, is not counted among siblings; one at the top of a shadow tree or of a fragment is. */
	if (element->node.parent == NULL || element->node.parent->type == DOM_DOCUMENT)
		return 0;

	/* An "of" selector list counts only the elements it matches, and the element must be one of them. */
	of_selector = simple->arguments != NULL && simple->argument_count > 0 &&
	    (simple->pseudo == CSS_PSEUDO_NTH_CHILD || simple->pseudo == CSS_PSEUDO_NTH_LAST_CHILD);
	if (of_selector && element->node.parent != NULL)
		cascade_children_note_parent(engine, element->node.parent, DOM_NODE_PLACE_OF);
	if (of_selector && !cascade_any_matches(engine, element, simple))
		return 0;

	/* The places before and after the element (1 for the first); the top of a copy stands alone. */
	place = 1;
	for (node = element != engine->work.copy_root ? element->node.previous : NULL; node != NULL; node = node->previous) {
		if (node->type != DOM_ELEMENT)
			continue;
		other = (struct dom_element *)node;
		if (of_selector && !cascade_any_matches(engine, other, simple))
			continue;
		if (!of_type || other->local_name == element->local_name)
			place++;
	}

	/* The places after it, counted the same way. */
	after = 1;
	for (node = element != engine->work.copy_root ? element->node.next : NULL; node != NULL; node = node->next) {
		if (node->type != DOM_ELEMENT)
			continue;
		other = (struct dom_element *)node;
		if (of_selector && !cascade_any_matches(engine, other, simple))
			continue;
		if (!of_type || other->local_name == element->local_name)
			after++;
	}

	/* The :*-of-type forms. */
	if (simple->pseudo == CSS_PSEUDO_FIRST_OF_TYPE)
		return place == 1;
	if (simple->pseudo == CSS_PSEUDO_LAST_OF_TYPE)
		return after == 1;
	if (simple->pseudo == CSS_PSEUDO_ONLY_OF_TYPE)
		return place == 1 && after == 1;

	/* an+b from the chosen end: some n >= 0 gives the place. */
	if (from_end)
		place = after;
	if (simple->nth_a == 0)
		return place == simple->nth_b;
	step = place - simple->nth_b;
	if (step % simple->nth_a != 0)
		return 0;

	/* n = step / a must not be negative. */
	return step / simple->nth_a >= 0;
}

/*
 * Tells whether an element is a control that is required or optional (an input, a select, a textarea, or a button, which
 * is always optional), and puts in *required whether it is required: by its attribute, where its input type takes it.
 */
static int
cascade_required(
	const struct dom_element *element,
	int *required)
{
	int type;

	/* The HTML controls. */
	*required = 0;
	if (element->ns != DOM_NS_HTML)
		return 0;
	if (element->tag == DOM_TAG_BUTTON)
		return 1;
	if (element->tag != DOM_TAG_INPUT && element->tag != DOM_TAG_SELECT && element->tag != DOM_TAG_TEXTAREA)
		return 0;

	/* An input that always has a value, a button and a hidden one take no required attribute. */
	if (element->tag == DOM_TAG_INPUT) {
		type = dom_input_type(element);
		if (type == DOM_INPUT_RANGE || type == DOM_INPUT_COLOR || type == DOM_INPUT_SUBMIT || type == DOM_INPUT_IMAGE ||
		    type == DOM_INPUT_RESET || type == DOM_INPUT_BUTTON || type == DOM_INPUT_HIDDEN)
			return 1;
	}

	/* Succeeded: whether the attribute is there. */
	*required = dom_attribute_ascii(element, "required") != NULL;
	return 1;
}

/*
 * Tells whether an element is an HTML element that can be disabled (one :disabled and :enabled tell apart), and puts in
 * *disabled whether it is: by its own attribute, by a disabled fieldset above it other than through that fieldset's first
 * legend, for an option by the disabled optgroup it is a child of, and for an option or an optgroup by the disabled select
 * it is in (its parent, or the parent of its optgroup).
 */
static int
cascade_disabled(
	const struct dom_element *element,
	int *disabled)
{
	const struct dom_node *parent;

	/* The HTML elements that can be disabled. */
	*disabled = 0;
	if (element->ns != DOM_NS_HTML)
		return 0;
	switch (element->tag) {
	case DOM_TAG_INPUT:
	case DOM_TAG_BUTTON:
	case DOM_TAG_SELECT:
	case DOM_TAG_TEXTAREA:
	case DOM_TAG_OPTGROUP:
	case DOM_TAG_OPTION:
	case DOM_TAG_FIELDSET:
		break;
	default:
		return 0;
	}

	/* Its own attribute, or a disabled fieldset above it. */
	*disabled = dom_element_disabled(element);
	if (*disabled)
		return 1;

	/* An option is disabled by the disabled optgroup it is a child of too. */
	parent = element->node.parent;
	if (element->tag == DOM_TAG_OPTION && parent != NULL && dom_element_is(parent, DOM_NS_HTML, DOM_TAG_OPTGROUP)) {
		*disabled = dom_attribute_ascii((const struct dom_element *)parent, "disabled") != NULL;
		if (*disabled)
			return 1;
		parent = parent->parent;
	}

	/* An option or an optgroup is disabled by the disabled select it is in. */
	if ((element->tag == DOM_TAG_OPTION || element->tag == DOM_TAG_OPTGROUP) && parent != NULL &&
	    dom_element_is(parent, DOM_NS_HTML, DOM_TAG_SELECT))
		*disabled = dom_element_disabled((const struct dom_element *)parent);
	return 1;
}

/* Compares an attribute's value with an attribute selector's. */
static int
cascade_attribute_matches(
	const struct vm_string *value,
	const struct css_simple *simple,
	int insensitive,
	int html_type)
{
	const struct vm_string *wanted;
	size_t start;
	size_t index;
	size_t length;
	uint16_t a;
	uint16_t b;

	/* Existence alone. */
	if (simple->match == CSS_MATCH_EXISTS)
		return 1;
	wanted = simple->value;

	/* Keep existing list matching for other attributes outside this HTML type change. */
	if (simple->match == CSS_MATCH_INCLUDES && !html_type)
		return cascade_has_class(value, wanted);

	/* Compares at the place the kind of match asks for. */
	length = wanted->length;
	if (simple->match == CSS_MATCH_INCLUDES && length == 0)
		return 0;
	if (simple->match == CSS_MATCH_EQUAL && value->length != length)
		return 0;
	if (value->length < length)
		return 0;
	if (simple->match == CSS_MATCH_DASH && value->length > length) {
		a = vm_string_at(value, length);
		if (a != '-')
			return 0;
	}

	/* Tries each place the value may start at. */
	for (start = 0; start + length <= value->length; start++) {
		if (simple->match == CSS_MATCH_SUFFIX && start != value->length - length)
			continue;
		if (simple->match == CSS_MATCH_INCLUDES) {
			/* A list match spans a complete CSS-whitespace-separated word. */
			if (start > 0) {
				a = vm_string_at(value, start - 1U);
				if (a != ' ' && a != '\t' && a != '\n' && a != '\f' && a != '\r')
					continue;
			}
			if (start + length < value->length) {
				a = vm_string_at(value, start + length);
				if (a != ' ' && a != '\t' && a != '\n' && a != '\f' && a != '\r')
					continue;
			}
		}
		for (index = 0; index < length; index++) {
			a = vm_string_at(value, start + index);
			b = vm_string_at(wanted, index);
			if (insensitive) {
				if (a >= 'A' && a <= 'Z')
					a = (uint16_t)(a + 0x20U);
				if (b >= 'A' && b <= 'Z')
					b = (uint16_t)(b + 0x20U);
			}

			/* The first difference ends the comparison at this place. */
			if (a != b)
				break;
		}

		/* The whole value matched here. */
		if (index == length)
			return 1;
		if (simple->match != CSS_MATCH_SUBSTRING && simple->match != CSS_MATCH_SUFFIX && simple->match != CSS_MATCH_INCLUDES)
			return 0;
	}

	/* No place matched. */
	return 0;
}

/*
 * Finds a class attribute's words as the atoms some sheet made for them
 * (in the attribute's order; words no sheet names are left out), splitting
 * the attribute the first time the engine meets its string and keeping
 * the atoms for as long as the engine lives.
 */
static int
cascade_class_atoms(
	struct css_engine *engine,
	struct vm_string *classes,
	struct vm_string *const **atoms,
	size_t *count)
{
	struct cascade_classes *slot;
	struct vm_string *atom;
	const void *characters;
	size_t bytes;
	size_t start;
	size_t end;
	uint16_t unit;
	uint32_t first;
	uint32_t flags;
	uint32_t hashed;
	int error;

	/*
	 * While lanes share the engine the table is only read (css_engine_prepare_element made the entries beforehand): a
	 * string it lacks, or whose hash is not kept yet (a lane must not write it), gives the lane's style up.
	 */
	if (engine->lanes_lock != NULL) {
		flags = classes->flags;
		hashed = flags & VM_STRING_HASHED;
		if (engine->home->class_capacity == 0U || hashed == 0U) {
			cascade_stop(engine, CSS_STOP_READONLY);
			*atoms = NULL;
			*count = 0;
			return 0;
		}
		slot = cascade_class_slot(engine, classes);
		if (slot->flags == 0U) {
			cascade_stop(engine, CSS_STOP_READONLY);
			*atoms = NULL;
			*count = 0;
			return 0;
		}

		/* The entry made beforehand gives its run, as the table does for a string met before. */
		*atoms = engine->home->class_atoms.items == NULL ? NULL : (struct vm_string *const *)engine->home->class_atoms.items + slot->start;
		*count = slot->count;
		return 0;
	}

	/* Grows the table when adding would fill more than half of it. */
	if ((engine->home->class_count + 1U) * 2U > engine->home->class_capacity) {
		error = cascade_class_grow(engine);
		if (error != 0)
			return error;
	}

	/* A string met before has its atoms. */
	slot = cascade_class_slot(engine, classes);
	if (slot->flags != 0) {
		*atoms = engine->home->class_atoms.items == NULL ? NULL : (struct vm_string *const *)engine->home->class_atoms.items + slot->start;
		*count = slot->count;
		return 0;
	}

	/* Otherwise each whitespace-separated word's atom, when a sheet made one, joins the run. */
	first = (uint32_t)engine->home->class_atoms.count;
	start = 0;
	while (start < classes->length) {
		/* Skips whitespace before the word. */
		unit = vm_string_at(classes, start);
		if (unit == ' ' || unit == '\t' || unit == '\n' || unit == '\f' || unit == '\r') {
			start++;
			continue;
		}

		/* Copies the word's characters up to the next whitespace. */
		wb_units_clear(&engine->work.word);
		end = start;
		while (end < classes->length) {
			unit = vm_string_at(classes, end);
			if (unit == ' ' || unit == '\t' || unit == '\n' || unit == '\f' || unit == '\r')
				break;
			error = wb_units_append(&engine->work.word, &unit, 1);
			if (error != 0)
				return ENOMEM;
			end++;
		}

		/* The word's atom, when some sheet named it. */
		atom = css_atom_find_units(engine->heap, engine->work.word.data, engine->work.word.length);
		if (atom != NULL) {
			error = wb_vector_push(&engine->home->class_atoms, &atom);
			if (error != 0)
				return ENOMEM;
		}

		/* On to the next word. */
		start = end;
	}

	/* The engine's copy of the characters, which later strings are compared with. */
	characters = cascade_class_text(classes, &bytes);
	if (bytes > UINT32_MAX - engine->home->class_text.length) {
		engine->home->class_atoms.count = first;
		return ENOMEM;
	}
	slot->text = (uint32_t)engine->home->class_text.length;
	error = wb_buffer_append(&engine->home->class_text, characters, bytes);
	if (error != 0) {
		engine->home->class_atoms.count = first;
		return ENOMEM;
	}

	/* The string's entry: its characters and where its run is. */
	slot->hash = vm_string_hash(classes);
	slot->length = classes->length;
	slot->flags = cascade_class_flags(classes);
	slot->start = first;
	slot->count = (uint32_t)engine->home->class_atoms.count - first;
	engine->home->class_count++;

	/* Succeeded: reports the run. */
	*atoms = engine->home->class_atoms.items == NULL ? NULL : (struct vm_string *const *)engine->home->class_atoms.items + first;
	*count = slot->count;
	return 0;
}

/* Finds a string's characters in their form and how many bytes they take. */
static const void *
cascade_class_text(
	const struct vm_string *classes,
	size_t *bytes)
{
	/* Two bytes a unit for a wide string, one for a narrow one. */
	if ((classes->flags & VM_STRING_WIDE) != 0) {
		*bytes = (size_t)classes->length * sizeof(uint16_t);
		return vm_string_units(classes);
	}
	*bytes = classes->length;
	return vm_string_latin1(classes);
}

/* The flags of a class table entry made of a string. */
static uint32_t
cascade_class_flags(
	const struct vm_string *classes)
{
	return CASCADE_CLASSES_USED | ((classes->flags & VM_STRING_WIDE) != 0 ? CASCADE_CLASSES_WIDE : 0U);
}

/* Finds the slot of the class table a hash's probe starts at. */
static size_t
cascade_class_home(
	size_t capacity,
	uint32_t hash)
{
	return (size_t)(((uint64_t)hash * 0x9e3779b97f4a7c15ULL) >> 32) & (capacity - 1U);
}

/* Finds the table slot of a class attribute's characters: the one holding them, or the empty one where they go. */
static struct cascade_classes *
cascade_class_slot(
	struct css_engine *engine,
	struct vm_string *classes)
{
	struct cascade_classes *slot;
	const void *characters;
	uint32_t flags;
	uint32_t hash;
	size_t bytes;
	size_t index;

	/* The characters in their form (a narrow and a wide string never hold the same ones, since the makers narrow). */
	characters = cascade_class_text(classes, &bytes);
	flags = cascade_class_flags(classes);

	/* Probes linearly from the characters' hash. */
	hash = vm_string_hash(classes);
	index = cascade_class_home(engine->home->class_capacity, hash);
	for (;;) {
		slot = &engine->home->class_table[index];
		if (slot->flags == 0)
			return slot;

		/* The same characters, whichever string held them. */
		if (slot->hash == hash && slot->length == classes->length && slot->flags == flags &&
		    (bytes == 0 || memcmp(engine->home->class_text.data + slot->text, characters, bytes) == 0))
			return slot;

		/* The next slot of the probe. */
		index = (index + 1U) & (engine->home->class_capacity - 1U);
	}
}

/*
 * Doubles the class table and moves every entry by the hash it keeps (no
 * string is read: the ones the entries were made from may be gone).
 */
static int
cascade_class_grow(
	struct css_engine *engine)
{
	struct cascade_classes *old;
	size_t old_capacity;
	size_t index;
	size_t home;

	/* Takes the larger, empty table. */
	old = engine->home->class_table;
	old_capacity = engine->home->class_capacity;
	engine->home->class_capacity = old_capacity * 2U;
	if (engine->home->class_capacity < 256U)
		engine->home->class_capacity = 256U;
	engine->home->class_table = calloc(engine->home->class_capacity, sizeof(*engine->home->class_table));
	if (engine->home->class_table == NULL) {
		engine->home->class_table = old;
		engine->home->class_capacity = old_capacity;
		return ENOMEM;
	}

	/* Moves the entries into the first empty slots of their probes (no two entries hold the same characters). */
	for (index = 0; index < old_capacity; index++) {
		if (old[index].flags == 0)
			continue;
		home = cascade_class_home(engine->home->class_capacity, old[index].hash);
		while (engine->home->class_table[home].flags != 0)
			home = (home + 1U) & (engine->home->class_capacity - 1U);
		engine->home->class_table[home] = old[index];
	}

	/* The old table is no longer needed. */
	free(old);

	/* Succeeded: the table has room. */
	return 0;
}

/* Finds the slot of the style table an element's probe starts at. */
static size_t
cascade_style_home_in(
	size_t capacity,
	const struct dom_element *element)
{
	uintptr_t key;

	key = (uintptr_t)element;
	return (size_t)((key >> 4) * 0x9e3779b97f4a7c15ULL >> 20) & (capacity - 1U);
}

/* Finds the slot of the engine's own style table an element's probe starts at. */
static size_t
cascade_style_home(
	const struct css_engine *engine,
	const struct dom_element *element)
{
	return cascade_style_home_in(engine->style_capacity, element);
}

/*
 * Drops the style the engine kept for an element (nothing happens when it
 * kept none).  The probes of the elements after it that went past its slot
 * are closed up, so that none of them is lost.
 */
static void
cascade_style_drop(
	struct css_engine *engine,
	const struct dom_element *element)
{
	struct cascade_cached *table;
	size_t mask;
	size_t hole;
	size_t next;
	size_t home;
	int between;

	/* An engine that kept nothing has nothing to drop. */
	if (engine->style_capacity == 0 || engine->style_count == 0)
		return;
	table = engine->style_table;
	mask = engine->style_capacity - 1U;

	/* The slot that holds it, if any. */
	hole = cascade_style_home(engine, element);
	for (;;) {
		if (table[hole].element == NULL)
			return;
		if (table[hole].element == element)
			break;
		hole = (hole + 1U) & mask;
	}

	/* Its copy goes. */
	wb_stats_memory_add(WB_MEMORY_STYLE, -(int64_t)sizeof(struct css_style));
	free(table[hole].style);
	table[hole].style = NULL;
	table[hole].element = NULL;
	engine->style_count--;
	engine->stat_dropped++;
	if (element->ns == DOM_NS_SVG)
		engine->svg_epoch++;

	/* Each element that follows in the run moves back into the hole when its probe passed it. */
	next = hole;
	for (;;) {
		next = (next + 1U) & mask;
		if (table[next].element == NULL)
			break;
		home = cascade_style_home(engine, table[next].element);
		if (hole <= next)
			between = hole < home && home <= next;
		else
			between = hole < home || home <= next;
		if (between)
			continue;
		table[hole] = table[next];
		table[next].element = NULL;
		table[next].style = NULL;
		hole = next;
	}
}

/*
 * Retires the style the engine kept for an element: dropped for good, or
 * kept to be compared with the style computed next (when asked for the
 * element, which tells the layout whether the style changed).
 */
static void
cascade_style_retire(
	struct css_engine *engine,
	struct dom_element *element,
	int drop,
	int ticked)
{
	/* For good. */
	if (drop) {
		cascade_style_drop(engine, element);
		cascade_before_drop(engine, element);
		return;
	}

	/* The walk that brings styles current finds the element by the mark, one with no entry too (it is computed there). */
	if (engine->marks)
		dom_changes_mark_restyle(&element->node);
	cascade_style_stale(engine, element, ticked);
}

/* Marks the style kept for an element stale (to be compared with the one computed next), without marking its node. */
static void
cascade_style_stale(
	struct css_engine *engine,
	const struct dom_element *element,
	int ticked)
{
	struct cascade_cached *slot;

	/* Marked, once; a reason other than the motions is kept over theirs. */
	if (engine->style_capacity == 0 || engine->style_count == 0)
		return;
	slot = cascade_style_slot(engine, element);
	if (slot->element == NULL)
		return;
	if (slot->stale) {
		if (!ticked)
			slot->ticked = 0;
		return;
	}
	slot->stale = 1;
	slot->ticked = ticked;
	engine->stat_dropped++;
	if (element->ns == DOM_NS_SVG)
		engine->svg_epoch++;
}

/*
 * Retires the styles kept for a node and for every element below it (the
 * children, and the trees of the shadow roots below them); returns 1 when
 * the tree is too deep to search, which the caller meets by dropping
 * everything.  mark says that the first element met on the way down is
 * marked for the walk that brings styles current, with all that is below it
 * (dom_changes_mark_restyle_tree): the elements below are not marked one by
 * one.
 */
static int
cascade_drop_tree(
	struct css_engine *engine,
	struct dom_node *node,
	unsigned depth,
	int drop,
	int mark)
{
	struct dom_node *child;
	struct dom_element *element;

	/* Too deep: the caller drops every style. */
	if (depth > CASCADE_DROP_DEPTH)
		return 1;

	/* The element's own. */
	if (node->type == DOM_ELEMENT) {
		element = (struct dom_element *)node;
		if (drop) {
			cascade_style_retire(engine, element, drop, 0);
		} else {
			if (mark && engine->marks)
				dom_changes_mark_restyle_tree(node);
			cascade_style_stale(engine, element, 0);
		}
		mark = 0;

		/* The tree of its shadow root. */
		if (element->shadow_root != NULL) {
			for (child = element->shadow_root->first_child; child != NULL; child = child->next) {
				if (cascade_drop_tree(engine, child, depth + 1U, drop, mark) != 0)
					return 1;
			}
		}
	}

	/* The children. */
	for (child = node->first_child; child != NULL; child = child->next) {
		if (cascade_drop_tree(engine, child, depth + 1U, drop, mark) != 0)
			return 1;
	}
	return 0;
}

/*
 * Retires the styles kept for the nodes given to the slots of the shadow tree a node is in that are in the node's tree (and, with
 * CSS_RESTYLE_SIBLINGS in the scope, in its following siblings'), and for what is below them; one that is itself a slot of an outer
 * shadow tree stands for the nodes given to it.  Returns 1 when a tree is too deep to search.
 */
static int
cascade_drop_slotted(
	struct css_engine *engine,
	struct dom_node *node,
	unsigned scope)
{
	const struct dom_node *above;
	struct dom_element *host;
	struct dom_element *slot;
	struct dom_node *child;
	int failed;
	int slots;

	/* Only a node of a shadow tree has a host whose children the slots are given. */
	host = dom_shadow_host(dom_tree_root(node));
	if (host == NULL)
		return 0;

	/* Without a slot in reach nothing is given (finding the slot of every child of the host would take far longer than the look). */
	slots = cascade_reaches_slot(node, scope);
	if (!slots)
		return 0;

	/* The children of the host, each by its slot. */
	for (child = host->node.first_child; child != NULL; child = child->next) {
		slot = child->type == DOM_ELEMENT ? dom_slot_of(child) : NULL;
		if (slot == NULL)
			continue;

		/* The slot is in the node's tree, or in a following sibling's. */
		for (above = &slot->node; above != NULL && above != node && above->parent != node->parent; above = above->parent)
			;
		if (above == NULL)
			continue;
		for (; above != NULL && above != node; above = (scope & CSS_RESTYLE_SIBLINGS) != 0U ? above->previous : NULL)
			;
		if (above == NULL)
			continue;

		/* The child with what is below it, and what it stands for. */
		failed = cascade_drop_tree(engine, child, 0U, 0, 1);
		if (failed == 0)
			failed = cascade_drop_slotted(engine, child, CSS_RESTYLE_SUBTREE);
		if (failed != 0)
			return 1;
	}
	return 0;
}

/*
 * Tells whether a node's tree holds a slot or, with CSS_RESTYLE_SIBLINGS in
 * the scope, whether a following sibling's does.  The shadow trees inside are
 * not looked at: their slots are given the children of their own hosts.
 */
static int
cascade_reaches_slot(
	const struct dom_node *node,
	unsigned scope)
{
	const struct dom_node *inside;
	int slot;

	/* Looks at every node of the tree, in tree order, and then at the following siblings' trees. */
	inside = node;
	for (;;) {
		slot = dom_element_is(inside, DOM_NS_HTML, DOM_TAG_SLOT);
		if (slot)
			return 1;

		/* Goes down to the first child, when there is one. */
		if (inside->first_child != NULL) {
			inside = inside->first_child;
			continue;
		}

		/* Else goes on after the node, or after the nearest one above it that has a next. */
		while (inside->parent != node->parent && inside->next == NULL)
			inside = inside->parent;

		/* The climb came back to the node's own level: its tree, or a sibling's, is done. */
		if (inside->parent == node->parent) {
			if ((scope & CSS_RESTYLE_SIBLINGS) == 0U || inside->next == NULL)
				break;
		}

		inside = inside->next;
	}

	/* Succeeded: no slot is in reach. */
	return 0;
}

/*
 * Retires the styles the engine kept for an element and, as the scope says,
 * for what its change can reach: with CSS_RESTYLE_SUBTREE its descendants
 * (the trees of its shadow roots too), with CSS_RESTYLE_SIBLINGS its
 * following siblings and theirs, with CSS_RESTYLE_SELF (or none of these)
 * the element alone (the elements that inherit from it are retired when its
 * style comes out different), with CSS_RESTYLE_ALL every style (dropped
 * at once), with CSS_RESTYLE_RETIRE_ALL every style (kept, to be compared).
 * A style retired is computed again when asked for and compared
 * with the one that was kept (the engine tells of one that came out
 * different); with CSS_RESTYLE_DROP it is dropped for good instead.  The
 * others are given as before.
 */
void
css_engine_invalidate(
	struct css_engine *engine,
	struct dom_element *element,
	unsigned scope)
{
	struct dom_node *sibling;
	size_t index;
	int too_deep;
	int drop;

	/* Whatever changed, the entries of the shared styles and the tokens made before may stand for nothing now. */
	engine->share_epoch++;

	/* For good (an element that left the document), or to be compared with the next. */
	drop = (scope & CSS_RESTYLE_DROP) != 0U;

	/* Every style, kept to be compared with the one computed next. */
	if ((scope & CSS_RESTYLE_RETIRE_ALL) != 0U) {
		for (index = 0; index < engine->style_capacity; index++) {
			engine->style_table[index].ticked = 0;
			if (engine->style_table[index].element == NULL || engine->style_table[index].stale)
				continue;
			engine->style_table[index].stale = 1;
			engine->stat_dropped++;
		}
		engine->svg_epoch++;
		engine->restyle_whole = 1;
		return;
	}

	/* Every style. */
	if ((scope & CSS_RESTYLE_ALL) != 0U) {
		engine->stat_dropped += engine->style_count;
		cascade_style_forget(engine);
		return;
	}

	/* The element itself, and below it when the scope says. */
	too_deep = 0;
	if ((scope & CSS_RESTYLE_SUBTREE) != 0U)
		too_deep = cascade_drop_tree(engine, &element->node, 0U, drop, 1);
	else if ((scope & ~(CSS_RESTYLE_DROP | CSS_RESTYLE_TICK)) == CSS_RESTYLE_NONE)
		return;
	else
		cascade_style_retire(engine, element, drop, (scope & ~(CSS_RESTYLE_DROP | CSS_RESTYLE_TICK)) == CSS_RESTYLE_SELF && (scope & CSS_RESTYLE_TICK) != 0U);

	/* The following siblings, each with what is below it. */
	if (!too_deep && (scope & CSS_RESTYLE_SIBLINGS) != 0U) {
		for (sibling = element->node.next; sibling != NULL && !too_deep; sibling = sibling->next)
			too_deep = cascade_drop_tree(engine, sibling, 0U, drop, 1);
	}

	/* In a shadow tree, the nodes given to the slots there too (a ::slotted() styles them by what is above the slot). */
	if (!too_deep && !drop && (scope & (CSS_RESTYLE_SUBTREE | CSS_RESTYLE_SIBLINGS)) != 0U)
		too_deep = cascade_drop_slotted(engine, &element->node, scope);

	/* A tree too deep to search: every style is dropped instead. */
	if (too_deep) {
		engine->stat_dropped += engine->style_count;
		cascade_style_forget(engine);

		/* Dropped for good: the elements out of reach have no style to change from either. */
		if (drop)
			cascade_before_drop_all(engine);
	}
}

/* Tells what the selectors of the engine's sheets (and the @scope roots and limits among them) look at: what each sheet found when it was indexed, put together once for the sheets the engine has. */
static unsigned
cascade_features(
	struct css_engine *engine)
{
	const struct cascade_sheet *entry;
	unsigned features;
	unsigned part;
	size_t sheet;
	size_t total;
	size_t at;

	/* Found already for these sheets. */
	if (engine->features_valid)
		return engine->features;

	/* The :has() of the sheets are found again. */
	free(engine->has_entries);
	engine->has_entries = NULL;
	engine->has_entry_count = 0;
	free(engine->has_slots);
	free(engine->has_refs);
	engine->has_slots = NULL;
	engine->has_refs = NULL;
	engine->has_slot_capacity = 0;
	engine->has_kinds = 0U;
	engine->user_states = 0U;
	engine->has_user_states = 0U;
	engine->nth_user_states = 0U;
	total = 0;

	/* Counts the :has() the sheets have. */
	for (sheet = 0; sheet < engine->sheets.count; sheet++) {
		entry = wb_vector_at(&engine->sheets, sheet);
		total += entry->sheet->has_entry_count;
	}

	/* What each sheet looks at. */
	features = 0U;
	for (sheet = 0; sheet < engine->sheets.count; sheet++) {
		entry = wb_vector_at(&engine->sheets, sheet);
		part = entry->sheet->features;

		/* The user agent's own counting is told apart (it is of the children of a details element only). */
		if (entry->sheet->origin == CSS_ORIGIN_USER_AGENT && (part & CASCADE_FEATURE_STRUCTURE) != 0U)
			part = (part & ~CASCADE_FEATURE_STRUCTURE) | CASCADE_FEATURE_UA_STRUCTURE;
		features |= part;

		/* The states of the user's doings it names. */
		engine->user_states |= entry->sheet->user_states;
		engine->has_user_states |= entry->sheet->has_user_states;
		engine->nth_user_states |= entry->sheet->nth_user_states;
	}

	/* Too many to trace one by one, or no room to list them: any change is a change of every :has(). */
	if (total > CASCADE_HAS_ENTRIES_MAX) {
		features |= CASCADE_FEATURE_HAS_NESTED;
	} else if (total != 0) {
		engine->has_entries = malloc(total * sizeof(*engine->has_entries));
		if (engine->has_entries == NULL) {
			features |= CASCADE_FEATURE_HAS_NESTED;
		} else {
			/* Lists the :has() of each sheet. */
			for (sheet = 0; sheet < engine->sheets.count; sheet++) {
				entry = wb_vector_at(&engine->sheets, sheet);

				/* Lists the :has() of one sheet. */
				for (at = 0; at < entry->sheet->has_entry_count; at++)
					engine->has_entries[engine->has_entry_count++] = &entry->sheet->has_entries[at];
			}

			/* The names they mention, looked up by name (without room for it, they are not traced). */
			if (cascade_has_index_build(engine) != 0)
				features |= CASCADE_FEATURE_HAS_NESTED;
		}
	}

	/* Kept for as long as the sheets stay. */
	engine->features = features;
	engine->features_valid = 1;
	return features;
}

/* The states of the user's doings (DOM_USER_*) the engine's sheets name. */
unsigned
css_engine_user_states(
	struct css_engine *engine)
{
	/* Found with the features of the sheets. */
	(void)cascade_features(engine);
	return engine->user_states;
}

/*
 * Tells what a change of an element's attribute (kind DOM_CHANGE_ATTRIBUTE,
 * the name given; NULL is any) or state (DOM_CHANGE_STATE) can restyle
 * under the engine's sheets.  An answer errs on the wide side: the element
 * and what is below it unless nothing can see the change, its following
 * siblings too when a selector joins siblings, every element when a
 * selector looks at what is below an element (:has) or counts siblings by a
 * selector (:nth-child(of S)).  A change of a class or an id is told by the
 * words that came or went and where the selectors name them: the element
 * alone (CSS_RESTYLE_SELF) when they stand in the last compound of a
 * selector only; behind a combinator, the elements below the element or
 * after it that the rule indexes look up by the key of such a selector are
 * marked for a new style instead of all of them (dom_changes_mark_style).
 * A change of another attribute restyles the element, and is told in the
 * same way by the attribute selectors that name it and the pseudo-classes
 * that read it, unless it reaches other elements than through them (lang,
 * contenteditable and so on: cascade_attribute_reaches), and so is a state
 * by the pseudo-classes that read it (cascade_state_scope).  An attribute that
 * styles nothing the sheets do not name (aria-*, data-*, role, tabindex)
 * restyles nothing.
 * With CSS_RESTYLE_LAYOUT in the answer, whatever else it says, the
 * attribute is one an attr() reads: the text of generated content is made
 * from it.
 *
 * A :has() whose arguments can be traced (css_has_entry) does not make it
 * every element: the elements it is asked of that the change can reach are
 * marked for a new style, apart from the answer (dom_changes_mark_style).
 * old_value is the attribute's value before the change (dom_attribute_absent
 * for none, NULL when it is not known), child the node that came in or went
 * out of the element for DOM_CHANGE_CHILDREN (NULL when it is not known).
 * It reads the strings and allocates none, so nothing is collected under it.
 * A change of the states of the user's doings (DOM_CHANGE_USER, those in the
 * document's user_changing) is told by the selectors that name them
 * (cascade_user_change).
 */
unsigned
css_engine_change_scope(
	struct css_engine *engine,
	struct dom_element *element,
	int kind,
	const struct vm_string *attribute,
	struct dom_node *child,
	const struct vm_string *old_value)
{
	unsigned scope;
	int generated;
	int dirsub;

	/* A change of what a key holds: the entries of the shared styles and the tokens made before may stand for nothing now. */
	if (cascade_share_change_reaches(engine, element, kind, attribute))
		engine->share_epoch++;

	/*
	 * A text or a child that changes the first strong character of an auto direction, or a dir that an element gains or loses.
	 * Not before the engine styled an element with an auto direction: one not styled yet takes its direction when it is.
	 */
	if (engine->auto_directions) {
		dirsub = (cascade_features(engine) & CASCADE_FEATURE_DIR) != 0U;
		if (kind == DOM_CHANGE_TEXT || kind == DOM_CHANGE_CHILDREN)
			cascade_auto_direction_mark(element, dirsub);
		else if (kind == DOM_CHANGE_ATTRIBUTE && (attribute == NULL || vm_string_equal_ascii(attribute, "dir")) &&
		    element->node.parent != NULL && element->node.parent->type == DOM_ELEMENT)
			cascade_auto_direction_mark((struct dom_element *)element->node.parent, dirsub);
	}

	/* Told before anything else is, so that no early answer leaves it out. */
	scope = cascade_change_scope(engine, element, kind, attribute, child, old_value);
	if (kind == DOM_CHANGE_ATTRIBUTE) {
		generated = css_engine_names_generated_attribute(engine, attribute);
		if (generated)
			scope |= CSS_RESTYLE_LAYOUT;

		/* An attr() of the element's style attribute may reach the children through a custom property. */
		if (css_engine_inline_reads_attributes(engine, element))
			scope |= CSS_RESTYLE_SUBTREE;
	}
	return scope;
}

/* What a change restyles, without what attr() adds to it (css_engine_change_scope). */
static unsigned
cascade_change_scope(
	struct css_engine *engine,
	struct dom_element *element,
	int kind,
	const struct vm_string *attribute,
	struct dom_node *child,
	const struct vm_string *old_value)
{
	static const char *const prefixes[] = { "aria-", "data-" };
	struct cascade_validity_pass validity;
	const struct dom_document *document;
	const struct dom_node *text;
	unsigned features;
	unsigned scope;
	size_t which;
	size_t index;
	size_t length;
	int counting;
	int details;
	int quiet;

	/* A state of the user's doings is told by the selectors that name it, apart from the rest. */
	features = cascade_features(engine);
	if (kind == DOM_CHANGE_USER)
		return cascade_user_change(engine, element, features);

	/* A :has() that cannot be traced can be changed by anything. */
	if ((features & CASCADE_FEATURE_HAS_NESTED) != 0U)
		return CSS_RESTYLE_ALL;

	/* The siblings of the element, when they were counted by a selector (:nth-child(of S)). */
	(void)cascade_counted_mark(element, features);

	/* What the controls of a form tell of each other (the default button, a group of radio buttons) is looked at from the elements in it. */
	if ((features & CASCADE_FEATURE_FORM) != 0U) {
		cascade_form_mark(engine, element, kind, attribute, child, old_value);
		cascade_form_ids(engine, NULL, element, kind, attribute, child, old_value);
	}

	/* What a change can make valid or invalid is looked at from the forms and the fieldsets around it, too. */
	if ((features & CASCADE_FEATURE_VALIDITY) != 0U) {
		validity.engine = engine;
		validity.all = 0;
		cascade_validity_mark(&validity, element, kind, attribute, child, old_value);
		cascade_form_ids(engine, &validity, element, kind, attribute, child, old_value);
		if (validity.all)
			return CSS_RESTYLE_ALL;
	}

	/* The elements a :has() is asked of that this change reaches are marked for a new style (more than the budget has: all of them are). */
	if (engine->has_entry_count != 0 && cascade_has_invalidate(engine, element, kind, attribute, child, old_value) != 0)
		return CSS_RESTYLE_ALL;

	/* What the children of an element, and their text, can restyle: the children when selectors count them or join siblings (the text only when one asks if there are any). */
	if (kind == DOM_CHANGE_CHILDREN || kind == DOM_CHANGE_TEXT) {
		/* A legend that comes into or goes out of a disabled fieldset can change its first legend, and so what below it is disabled. */
		if (kind == DOM_CHANGE_CHILDREN && element->ns == DOM_NS_HTML && element->tag == DOM_TAG_FIELDSET &&
		    dom_attribute_ascii(element, "disabled") != NULL && (child == NULL || dom_element_is(child, DOM_NS_HTML, DOM_TAG_LEGEND)))
			return CSS_RESTYLE_SUBTREE;

		details = (features & CASCADE_FEATURE_UA_STRUCTURE) != 0U && element->ns == DOM_NS_HTML && element->tag == DOM_TAG_DETAILS;
		counting = (features & CASCADE_FEATURE_STRUCTURE) != 0U || details;
		if (!counting && (kind != DOM_CHANGE_CHILDREN || (features & CASCADE_FEATURE_SIBLING) == 0U))
			return CSS_RESTYLE_NONE;

		/* Text whose data became empty or stopped being so may make the element empty or no longer, which the siblings after it may look at (:empty + x). */
		if (kind == DOM_CHANGE_TEXT) {
			document = element->node.document;
			text = document->text_changing;
			if ((features & CASCADE_FEATURE_SIBLING) != 0U && (text == NULL || text->parent != &element->node ||
			    (text->type == DOM_TEXT && (((const struct dom_character_data *)text)->data.length == 0) != (document->text_was_empty != 0))))
				cascade_empty_mark(element, text, DOM_CHANGED_STYLE_SIBLINGS);
			return CSS_RESTYLE_SUBTREE;
		}

		/* A child whose place is known reaches only the siblings around that place (when none of them counts from the end by a number). */
		if (!details && ((features & CASCADE_FEATURE_NTH_LAST) == 0U || (element->node.flags & DOM_NODE_PLACE_FROM_END) == 0U) &&
		    cascade_children_mark(element, child, features) == 0)
			return CSS_RESTYLE_NONE;

		/* Otherwise everything below the element, and the siblings after it when it may have been empty or be empty now. */
		if ((features & CASCADE_FEATURE_SIBLING) != 0U)
			cascade_empty_mark(element, child, DOM_CHANGED_STYLE_SIBLINGS);
		return CSS_RESTYLE_SUBTREE;
	}

	/* An attribute no style reads unless a selector or attr() names it: aria-*, data-*, role, tabindex (a state is looked at by the user agent's own sheet: :link, :popover-open). */
	if (kind != DOM_CHANGE_STATE && attribute != NULL) {
		quiet = vm_string_equal_ascii(attribute, "role") || vm_string_equal_ascii(attribute, "tabindex");
		for (which = 0; !quiet && which < sizeof(prefixes) / sizeof(prefixes[0]); which++) {
			length = strlen(prefixes[which]);
			if (attribute->length <= length)
				continue;
			quiet = 1;
			for (index = 0; index < length; index++) {
				if (vm_string_at(attribute, index) != (uint16_t)prefixes[which][index])
					quiet = 0;
			}
		}
		if (quiet && !css_engine_names_attribute(engine, attribute))
			return CSS_RESTYLE_NONE;
	}

	if (kind == DOM_CHANGE_ATTRIBUTE && attribute != NULL) {
		/* A class or an id by its words, any other attribute by the selectors that name it. */
		if (vm_string_equal_ascii(attribute, "class") || vm_string_equal_ascii(attribute, "id")) {
			if (cascade_name_scope(engine, element, attribute, old_value, features, &scope) == 0)
				return scope;
		} else if (cascade_attribute_scope(engine, element, attribute, old_value, features, &scope) == 0) {
			return scope;
		}
	}

	/* A state by the pseudo-classes that read it. */
	if (kind == DOM_CHANGE_STATE && cascade_state_scope(engine, element, features, &scope) == 0)
		return scope;

	/* The element and what is below it, and the siblings after it when a selector joins them. */
	scope = CSS_RESTYLE_SUBTREE;
	if ((features & CASCADE_FEATURE_SIBLING) != 0U)
		scope |= CSS_RESTYLE_SIBLINGS;
	return scope;
}

/*
 * Marks for a new style the siblings of an element that changed, by selectors that count by a selector (:nth-child(of S)): the
 * change can change whether S matches the element, and so the places of its siblings, when they were counted so
 * (DOM_NODE_PLACE_OF on the parent).  A change of an element above it reaches it, and them, through the subtree it restyles.
 * Returns 1 when something was marked.
 */
static int
cascade_counted_mark(
	struct dom_element *element,
	unsigned features)
{
	struct dom_node *parent;

	/* Only where the siblings were counted so. */
	parent = element->node.parent;
	if ((features & CASCADE_FEATURE_NTH_OF) == 0U || parent == NULL || (parent->flags & DOM_NODE_PLACE_OF) == 0U)
		return 0;

	/* The siblings at the top of a shadow tree are marked through its host. */
	if (dom_shadow_host(parent) != NULL)
		parent = &dom_shadow_host(parent)->node;
	if (parent->type != DOM_ELEMENT)
		return 0;

	/* Succeeded: the siblings are marked through their parent. */
	dom_changes_mark_style(parent, DOM_CHANGED_STYLE_SUBTREE);
	return 1;
}

/*
 * What a change of the states of the user's doings in the document's user_changing restyles: the siblings an element counted by
 * them moves (when the S of an :nth-child(of S) names one of them), the elements a :has() that reads them is asked of, and what
 * the selectors that name them reach.  No form, validity or direction reads them.  With CSS_RESTYLE_MARKED in the answer,
 * elements other than this one were marked.
 */
static unsigned
cascade_user_change(
	struct css_engine *engine,
	struct dom_element *element,
	unsigned features)
{
	unsigned changing;
	unsigned scope;
	int marked;
	int error;

	/* A :has() that cannot be traced and reads one of them can be changed by it anywhere. */
	changing = element->node.document->user_changing;
	if ((features & CASCADE_FEATURE_HAS_NESTED) != 0U && (engine->has_user_states & changing) != 0U)
		return CSS_RESTYLE_ALL;

	/* The siblings of the element, when they were counted by a selector (:nth-child(of S)) that reads one of them. */
	scope = CSS_RESTYLE_NONE;
	marked = 0;
	if ((engine->nth_user_states & changing) != 0U)
		marked = cascade_counted_mark(element, features);
	if (marked)
		scope |= CSS_RESTYLE_MARKED;

	/* The elements a :has() that reads them is asked of (more than the budget has: every style). */
	if (engine->has_entry_count != 0 && (engine->has_user_states & changing) != 0U) {
		error = cascade_has_invalidate(engine, element, DOM_CHANGE_USER, NULL, NULL, NULL);
		if (error != 0)
			return CSS_RESTYLE_ALL;
		scope |= CSS_RESTYLE_MARKED;
	}

	/* What the selectors that name them reach. */
	scope |= cascade_user_scope(engine, element, features);
	return scope;
}

/*
 * Marks for a new style the controls whose :default or :indeterminate a
 * change can alter, by selectors that look at the controls around one: the
 * submit buttons of a form (the first is the default one) and the radio
 * buttons that share a name (none of them is indeterminate while one is
 * checked).  Each is marked with what the selectors that ask the two of it
 * reach from it (cascade_form_restyle).
 *
 * A child that came into an element or went out of it matters when a submit
 * button or a radio button is in it; a submit button or a radio button
 * whose type, form, name or checkedness changed matters for its own form and
 * group, and for the ones it left (a form that was not kept: all of them).
 */
static void
cascade_form_mark(
	struct css_engine *engine,
	struct dom_element *element,
	int kind,
	const struct vm_string *attribute,
	struct dom_node *child,
	const struct vm_string *old_value)
{
	struct dom_node *root;
	struct dom_node *node;
	struct dom_element *x;
	struct dom_element *form;
	struct dom_element *previous_form;
	struct vm_string *name;
	struct vm_string *previous_name;
	int control;
	int inserted;
	int any;
	int by_type;
	int by_form;
	int by_name;
	int by_checked;

	/* The tree the element is in: the controls that look at each other are in it. */
	root = &element->node;
	while (root->parent != NULL)
		root = root->parent;

	/* A child that came or went: the submit buttons and the radio buttons in it. */
	if (kind == DOM_CHANGE_CHILDREN) {
		if (child == NULL || child->type != DOM_ELEMENT)
			return;
		inserted = child->parent == &element->node;

		/* The form that held a child that went out (what was in it no longer says). */
		form = NULL;
		for (node = &element->node; node != NULL; node = node->parent) {
			if (node->type == DOM_ELEMENT && ((struct dom_element *)node)->ns == DOM_NS_HTML &&
			    ((struct dom_element *)node)->tag == DOM_TAG_FORM) {
				form = (struct dom_element *)node;
				break;
			}
		}
		previous_form = NULL;
		previous_name = NULL;
		any = 0;
		for (node = child; node != NULL; node = cascade_form_next(node, child)) {
			if (node->type != DOM_ELEMENT)
				continue;
			x = (struct dom_element *)node;
			if (!dom_form_listed(x))
				continue;
			control = dom_control_kind(x);
			if (control == DOM_CONTROL_SUBMIT) {
				/* A button that came in has its form; one that went out had it by its parent, or by a form attribute that is not known now. */
				previous_form = NULL;
				if (inserted)
					previous_form = dom_form_owner(x);
				else if (dom_attribute_ascii(x, "form") != NULL)
					any = 1;
				else
					previous_form = form;
				if (previous_form != NULL)
					cascade_form_peers(engine, root, NULL, previous_form, 0, NULL);
			} else if (control == DOM_CONTROL_RADIO) {
				name = dom_attribute_ascii(x, "name");
				if (name != NULL && name != previous_name) {
					cascade_form_peers(engine, root, NULL, NULL, 0, name);
					previous_name = name;
				}
			}
		}
		if (any)
			cascade_form_peers(engine, root, NULL, NULL, 1, NULL);
		return;
	}

	/* Otherwise only a change of an input or a button, or of the checkedness of a radio button. */
	if (kind != DOM_CHANGE_ATTRIBUTE && kind != DOM_CHANGE_STATE)
		return;
	if (element->ns != DOM_NS_HTML || (element->tag != DOM_TAG_INPUT && element->tag != DOM_TAG_BUTTON))
		return;
	name = dom_attribute_ascii(element, "name");
	if (kind == DOM_CHANGE_STATE) {
		if (name != NULL)
			cascade_form_peers(engine, root, element, NULL, 0, name);
		return;
	}
	by_type = attribute == NULL || vm_string_equal_ascii(attribute, "type");
	by_form = attribute == NULL || vm_string_equal_ascii(attribute, "form");
	by_name = attribute == NULL || vm_string_equal_ascii(attribute, "name");
	by_checked = attribute != NULL && vm_string_equal_ascii(attribute, "checked");

	/* The type was one of these before or is now: both the buttons of its form and the group of its name are looked at. */
	if (by_type) {
		form = dom_form_owner(element);
		if (form != NULL)
			cascade_form_peers(engine, root, element, form, 0, name);
		else if (name != NULL)
			cascade_form_peers(engine, root, element, NULL, 0, name);
	}

	/* A form attribute that was given, changed or taken off: the form it left is not known, so every button is looked at. */
	if (by_form)
		cascade_form_peers(engine, root, element, NULL, 1, name);

	/* A radio button that left a group, and the one it joined; or whose checked attribute changed. */
	if (by_name) {
		if (name != NULL)
			cascade_form_peers(engine, root, element, NULL, 0, name);
		if (old_value != NULL)
			cascade_form_peers(engine, root, element, NULL, 0, old_value);
	}
	if (by_checked && name != NULL)
		cascade_form_peers(engine, root, element, NULL, 0, name);
}

/*
 * Marks for a new style what an id that came into a tree, went out of it or
 * changed can alter: a control that names its form by the id (its form
 * attribute) can have another form now, as the first element with the id is
 * the form.  The form it left is not known, so every submit button is looked
 * at when a submit button names the id, and the radio buttons by their name.
 * With a pass (validity) it is their :valid and :invalid that are looked at:
 * every form when any control names the id, and the radio buttons again.
 */
static void
cascade_form_ids(
	struct css_engine *engine,
	struct cascade_validity_pass *validity,
	struct dom_element *element,
	int kind,
	const struct vm_string *attribute,
	struct dom_node *child,
	const struct vm_string *old_value)
{
	struct dom_node *root;
	struct dom_node *node;
	struct dom_element *x;
	struct vm_string *reference;
	struct vm_string *name;
	struct vm_string *previous_name;
	struct vm_string *previous_reference;
	const struct vm_string *before;
	const struct vm_string *now;
	int control;
	int named;
	int previous_named;
	int submits;
	int controls;
	int unknown;

	/* No control names its form in most documents. */
	if (!element->node.document->form_named_seen)
		return;

	/* The ids: of the subtree that came or went, or the one before and the one now (not known: any id can be one of them). */
	before = NULL;
	now = NULL;
	unknown = 0;
	if (kind == DOM_CHANGE_CHILDREN) {
		if (child == NULL)
			unknown = 1;
		else if (child->type != DOM_ELEMENT || !cascade_form_id_below(child, NULL))
			return;
	} else if (kind == DOM_CHANGE_ATTRIBUTE && (attribute == NULL || vm_string_equal_ascii(attribute, "id"))) {
		now = dom_attribute_ascii(element, "id");
		if (old_value == NULL)
			unknown = 1;
		else if (old_value != dom_attribute_absent)
			before = old_value;
	} else {
		return;
	}

	/* The tree the element is in, whose controls that name one of the ids are looked at. */
	root = &element->node;
	while (root->parent != NULL)
		root = root->parent;
	submits = 0;
	controls = 0;
	previous_name = NULL;
	previous_reference = NULL;
	previous_named = 0;
	for (node = root; node != NULL; node = cascade_form_next(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;
		x = (struct dom_element *)node;
		if (!dom_form_listed(x))
			continue;
		reference = dom_attribute_ascii(x, "form");
		if (reference == NULL || reference->length == 0)
			continue;
		named = unknown;

		/* The subtree is looked through once for a run of controls that name one id. */
		if (!named && kind == DOM_CHANGE_CHILDREN) {
			if (previous_reference == NULL || !vm_string_equal(reference, previous_reference)) {
				previous_named = cascade_form_id_below(child, reference);
				previous_reference = reference;
			}
			named = previous_named;
		}
		if (!named && before != NULL)
			named = vm_string_equal(before, reference);
		if (!named && now != NULL)
			named = vm_string_equal(now, reference);
		if (!named)
			continue;

		/* A radio button's group, once for a run of buttons of one name. */
		controls = 1;
		control = dom_control_kind(x);
		if (control == DOM_CONTROL_SUBMIT)
			submits = 1;
		name = dom_attribute_ascii(x, "name");
		if (control == DOM_CONTROL_RADIO && name != NULL && (previous_name == NULL || !vm_string_equal(name, previous_name))) {
			if (validity != NULL)
				cascade_validity_group(validity, root, name);
			else
				cascade_form_peers(engine, root, NULL, NULL, 0, name);
			previous_name = name;
		}
	}
	if (controls && validity != NULL)
		cascade_validity_forms(validity, root);
	if (submits && validity == NULL)
		cascade_form_peers(engine, root, NULL, NULL, 1, NULL);
}

/* Tells whether an element of a subtree has an id (NULL: any but the empty one). */
static int
cascade_form_id_below(
	struct dom_node *root,
	const struct vm_string *id)
{
	struct dom_node *node;
	struct vm_string *own;

	for (node = root; node != NULL; node = cascade_form_next(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;
		own = dom_attribute_ascii((struct dom_element *)node, "id");
		if (own == NULL || own->length == 0)
			continue;
		if (id == NULL || vm_string_equal(own, id))
			return 1;
	}
	return 0;
}

/*
 * Marks the elements of a tree for a new style: the submit buttons that a
 * form owns (when it is given; every submit button when any_form says so),
 * and the radio buttons that have a name.  The control that changed itself
 * (NULL: it is not one) is left to what its own change restyles, which reads
 * the two pseudo-classes too (cascade_state_scope, cascade_attribute_pseudos).
 */
static void
cascade_form_peers(
	struct css_engine *engine,
	struct dom_node *root,
	const struct dom_element *changed,
	const struct dom_element *form,
	int any_form,
	const struct vm_string *name)
{
	struct dom_node *node;
	struct dom_element *x;
	struct vm_string *other;
	int control;
	int marked;

	for (node = root; node != NULL; node = cascade_form_next(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;
		x = (struct dom_element *)node;
		if (x == changed || !dom_form_listed(x))
			continue;
		control = dom_control_kind(x);
		marked = 0;
		if (control == DOM_CONTROL_SUBMIT && (any_form || (form != NULL && dom_form_owner(x) == form)))
			marked = 1;
		if (control == DOM_CONTROL_RADIO && name != NULL && name->length != 0) {
			other = dom_attribute_ascii(x, "name");
			if (other != NULL && vm_string_equal(other, name))
				marked = 1;
		}
		if (marked)
			cascade_form_restyle(engine, x);
	}
}

/*
 * Marks for a new style a control whose :default or :indeterminate the change of another one can alter, with what the selectors
 * that read the two reach from it: the elements below it and after it, its siblings when they are counted by a selector, and the
 * elements a :has() is asked of.
 */
static void
cascade_form_restyle(
	struct css_engine *engine,
	struct dom_element *element)
{
	const struct css_has_entry *entry;
	unsigned bits;
	size_t budget;
	size_t index;

	/* What the selectors that ask the two of it reach. */
	cascade_pseudos_restyle(engine, element, ((uint64_t)1 << CSS_PSEUDO_DEFAULT) | ((uint64_t)1 << CSS_PSEUDO_INDETERMINATE));

	/* The elements a :has() that reads the two is asked of (more than the budget has: every style is computed again). */
	budget = CASCADE_HAS_BUDGET;
	for (index = 0; index < engine->has_entry_count; index++) {
		entry = engine->has_entries[index];
		if ((entry->flags & CSS_HAS_PEERS) == 0U)
			continue;
		bits = DOM_CHANGED_STYLE_SUBTREE;
		if ((entry->flags & CSS_HAS_ANCHOR_ALONE) == 0U)
			bits |= DOM_CHANGED_STYLE_SIBLINGS;
		if (cascade_has_mark(engine, entry, element, 0, NULL, bits, &budget) != 0) {
			element->node.document->change_full_style = 1U;
			break;
		}
	}
}

/*
 * Marks for a new style an element whose answer to some pseudo-classes (1 << CSS_PSEUDO_*) a change can alter, with what the
 * positions of those in the selectors reach from it, and its siblings when they are counted by a selector.
 */
static void
cascade_pseudos_restyle(
	struct css_engine *engine,
	struct dom_element *element,
	uint64_t pseudos)
{
	unsigned features;
	unsigned scope;
	unsigned bits;

	/* Its siblings, counted by a selector (:nth-child(of S)). */
	features = cascade_features(engine);
	(void)cascade_counted_mark(element, features);

	/* What the positions of the pseudo-classes reach (not told: everything below it and after it). */
	if (cascade_pseudos_scope(engine, element, pseudos, features, &scope) != 0)
		scope = CSS_RESTYLE_SUBTREE | CSS_RESTYLE_SIBLINGS;
	bits = DOM_CHANGED_STYLE;
	if ((scope & CSS_RESTYLE_SUBTREE) != 0U)
		bits = DOM_CHANGED_STYLE_SUBTREE;
	if ((scope & CSS_RESTYLE_SIBLINGS) != 0U)
		bits |= DOM_CHANGED_STYLE_SIBLINGS;
	dom_changes_mark_style(&element->node, bits);
}

/*
 * Marks for a new style, with what the selectors reach from them, the forms and fieldsets whose
 * :valid or :invalid a change can alter, the select whose value it changed
 * and the radio buttons of a group, which share their answer, and what a
 * :has() around them asks.  A form whose controls moved without it being
 * known which form they left has every form of the tree marked.  An element
 * whose own attribute or state changed is restyled by what the change says;
 * a select and a textarea, whose value their children make, are marked here
 * for those (without a selector that counts children a change of them
 * restyles nothing).
 */
static void
cascade_validity_mark(
	struct cascade_validity_pass *pass,
	struct dom_element *element,
	int kind,
	const struct vm_string *attribute,
	struct dom_node *child,
	const struct vm_string *old_value)
{
	struct dom_node *root;
	struct dom_node *node;
	struct dom_element *x;
	struct dom_element *owner;
	struct vm_string *name;
	int relevant;
	int inserted;
	int any;
	int listed;
	int radio;
	int legend;

	root = &element->node;
	while (root->parent != NULL)
		root = root->parent;

	/* A child that came or went: the controls in it, and the select or textarea whose value it was part of. */
	if (kind == DOM_CHANGE_CHILDREN || kind == DOM_CHANGE_TEXT) {
		relevant = cascade_validity_shaped(&element->node);
		any = 0;
		if (kind == DOM_CHANGE_CHILDREN && child != NULL && child->type == DOM_ELEMENT) {
			inserted = child->parent == &element->node;
			for (node = child; node != NULL; node = cascade_form_next(node, child)) {
				if (node->type != DOM_ELEMENT)
					continue;
				x = (struct dom_element *)node;
				listed = dom_form_listed(x);
				if (!listed)
					continue;
				relevant = 1;

				/* A control that names its form went in there, or left one that is not known now. */
				if (dom_attribute_ascii(x, "form") != NULL) {
					if (!inserted) {
						any = 1;
					} else {
						owner = dom_form_owner(x);
						if (owner != NULL)
							cascade_validity_restyle(pass, owner);
					}
				}
				radio = dom_input_is_radio(x);
				name = dom_attribute_ascii(x, "name");
				if (radio && name != NULL)
					cascade_validity_group(pass, root, name);
			}
		}

		/* A legend that comes into or goes out of a disabled fieldset can change its first legend, whose controls are the ones not disabled. */
		legend = kind == DOM_CHANGE_CHILDREN && element->ns == DOM_NS_HTML && element->tag == DOM_TAG_FIELDSET &&
		    dom_attribute_ascii(element, "disabled") != NULL && (child == NULL || dom_element_is(child, DOM_NS_HTML, DOM_TAG_LEGEND));
		if (legend) {
			relevant = 1;
			cascade_validity_named(pass, element);
		}
		if (!relevant)
			return;
		if (element->ns == DOM_NS_HTML && (element->tag == DOM_TAG_SELECT || element->tag == DOM_TAG_TEXTAREA))
			cascade_validity_restyle(pass, element);
		cascade_validity_owners(pass, element);
		if (any)
			cascade_validity_forms(pass, root);
		return;
	}
	if (kind != DOM_CHANGE_ATTRIBUTE && kind != DOM_CHANGE_STATE)
		return;
	if (element->ns != DOM_NS_HTML)
		return;

	/* Only the elements and the attributes that a validity is read from. */
	relevant = kind == DOM_CHANGE_STATE || cascade_validity_attribute(attribute);
	switch (element->tag) {
	case DOM_TAG_INPUT:
	case DOM_TAG_BUTTON:
	case DOM_TAG_SELECT:
	case DOM_TAG_TEXTAREA:
		if (!relevant)
			return;
		break;
	case DOM_TAG_OPTION:
	case DOM_TAG_OPTGROUP:
		relevant = kind == DOM_CHANGE_STATE || attribute == NULL || vm_string_equal_ascii(attribute, "value") ||
		    vm_string_equal_ascii(attribute, "selected");
		if (!relevant)
			return;
		break;
	case DOM_TAG_FIELDSET:
		/* A fieldset's disabled keeps the controls in it out; its other attributes and states change nothing. */
		if (kind != DOM_CHANGE_ATTRIBUTE || (attribute != NULL && !vm_string_equal_ascii(attribute, "disabled")))
			return;
		cascade_validity_named(pass, element);
		break;
	default:
		/* The id of a form, which controls name it by, is looked at apart (cascade_form_ids). */
		return;
	}
	cascade_validity_owners(pass, element);

	/* A control that names another form now has left one that is not known. */
	if (kind == DOM_CHANGE_ATTRIBUTE && (attribute == NULL || vm_string_equal_ascii(attribute, "form")))
		cascade_validity_forms(pass, root);

	/* The radio buttons of the group, and those of the group the button left. */
	name = dom_attribute_ascii(element, "name");
	radio = dom_input_is_radio(element) ||
	    (kind == DOM_CHANGE_ATTRIBUTE && element->tag == DOM_TAG_INPUT && (attribute == NULL || vm_string_equal_ascii(attribute, "type")));
	if (radio && name != NULL)
		cascade_validity_group(pass, root, name);
	if (kind == DOM_CHANGE_ATTRIBUTE && element->tag == DOM_TAG_INPUT && old_value != NULL && old_value != dom_attribute_absent &&
	    (attribute == NULL || vm_string_equal_ascii(attribute, "name")))
		cascade_validity_group(pass, root, old_value);
}

/* Marks an element whose validity, or that of what it holds, a change can alter, and what a :has() around it asks. */
static void
cascade_validity_restyle(
	struct cascade_validity_pass *pass,
	struct dom_element *element)
{
	int error;

	/* What the selectors that ask it of the element reach. */
	cascade_pseudos_restyle(pass->engine, element, ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
	    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID));

	/* The elements a :has() around it is asked of. */
	if (pass->engine->has_entry_count == 0)
		return;
	error = cascade_has_invalidate(pass->engine, element, DOM_CHANGE_STATE, NULL, NULL, NULL);
	if (error != 0)
		pass->all = 1;
}

/* Marks the forms and fieldsets an element is in, the form that owns it, and a select or textarea it is part of the value of. */
static void
cascade_validity_owners(
	struct cascade_validity_pass *pass,
	struct dom_element *element)
{
	struct dom_node *node;
	struct dom_element *x;
	struct dom_element *owner;
	int listed;

	listed = dom_form_listed(element);
	if (listed) {
		owner = dom_form_owner(element);
		if (owner != NULL)
			cascade_validity_restyle(pass, owner);
	}
	for (node = &element->node; node != NULL; node = node->parent) {
		if (node->type != DOM_ELEMENT)
			continue;
		x = (struct dom_element *)node;
		if (x->ns != DOM_NS_HTML)
			continue;
		if (x->tag == DOM_TAG_FORM || x->tag == DOM_TAG_FIELDSET)
			cascade_validity_restyle(pass, x);
		if (x != element && (x->tag == DOM_TAG_SELECT || x->tag == DOM_TAG_TEXTAREA)) {
			cascade_validity_restyle(pass, x);
			owner = dom_form_owner(x);
			if (owner != NULL)
				cascade_validity_restyle(pass, owner);
		}
	}
}

/* Marks the forms that the controls in a fieldset name by their form attribute (they need not be around the fieldset). */
static void
cascade_validity_named(
	struct cascade_validity_pass *pass,
	struct dom_element *fieldset)
{
	struct dom_node *node;
	struct dom_element *x;
	struct dom_element *owner;
	int listed;

	for (node = fieldset->node.first_child; node != NULL; node = cascade_form_next(node, &fieldset->node)) {
		if (node->type != DOM_ELEMENT)
			continue;
		x = (struct dom_element *)node;
		listed = dom_form_listed(x);
		if (!listed || dom_attribute_ascii(x, "form") == NULL)
			continue;
		owner = dom_form_owner(x);
		if (owner != NULL)
			cascade_validity_restyle(pass, owner);
	}
}

/* Marks the radio buttons of a tree that have the name given (whatever their form is), and the forms and fieldsets they are in. */
static void
cascade_validity_group(
	struct cascade_validity_pass *pass,
	struct dom_node *root,
	const struct vm_string *name)
{
	struct dom_node *node;
	struct dom_element *x;
	struct vm_string *other;
	int radio;

	for (node = root; node != NULL; node = cascade_form_next(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;
		x = (struct dom_element *)node;
		radio = dom_input_is_radio(x);
		if (!radio)
			continue;
		other = dom_attribute_ascii(x, "name");
		if (other == NULL || !vm_string_equal(other, name))
			continue;
		cascade_validity_restyle(pass, x);
		cascade_validity_owners(pass, x);
	}
}

/* Marks every form of a tree. */
static void
cascade_validity_forms(
	struct cascade_validity_pass *pass,
	struct dom_node *root)
{
	struct dom_node *node;
	struct dom_element *x;

	for (node = root; node != NULL; node = cascade_form_next(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;
		x = (struct dom_element *)node;
		if (x->ns == DOM_NS_HTML && x->tag == DOM_TAG_FORM)
			cascade_validity_restyle(pass, x);
	}
}

/* Tells whether a node is in a select or a textarea, whose value its children make. */
static int
cascade_validity_shaped(
	const struct dom_node *node)
{
	const struct dom_element *element;

	for (; node != NULL; node = node->parent) {
		if (node->type != DOM_ELEMENT)
			continue;
		element = (const struct dom_element *)node;
		if (element->ns == DOM_NS_HTML && (element->tag == DOM_TAG_SELECT || element->tag == DOM_TAG_TEXTAREA))
			return 1;
	}
	return 0;
}

/* Tells whether a control's validity is read from an attribute (NULL: one that is not known). */
static int
cascade_validity_attribute(
	const struct vm_string *attribute)
{
	static const char *const names[] = { "type", "value", "required", "pattern", "minlength", "maxlength", "min", "max", "step",
	    "readonly", "disabled", "checked", "selected", "multiple", "size", "name", "form" };
	size_t at;

	if (attribute == NULL)
		return 1;
	for (at = 0; at < sizeof(names) / sizeof(names[0]); at++) {
		if (vm_string_equal_ascii(attribute, names[at]))
			return 1;
	}
	return 0;
}

/* The node after one in tree order, within the tree below a root (NULL after the last). */
static struct dom_node *
cascade_form_next(
	struct dom_node *node,
	struct dom_node *root)
{
	if (node->first_child != NULL)
		return node->first_child;
	while (node != root && node->next == NULL) {
		node = node->parent;
		if (node == NULL)
			return NULL;
	}
	if (node == root)
		return NULL;
	return node->next;
}

/*
 * Marks for a new style what a child that came into an element or went out
 * of it can change by selectors that count siblings or join them, when
 * nothing counts from the end by a number.  Of the element siblings around
 * the child's place, only those whose selectors asked of their places when
 * they were matched (DOM_NODE_PLACE_*) are marked, with what is below them:
 * after the place, the one or two whose elements before them changed (+),
 * every one that asked of all before it, the first (:first-child) and the
 * first of the child's type (:first-of-type); before it, the nearest
 * (:last-child) and the nearest of its type (:last-of-type); and after an
 * element whose place changed what was asked of it, the siblings that looked
 * at it.  The element itself is marked, with its following siblings, when it
 * may have been empty or be empty now.  When the element is marked with
 * what is below it already, or more siblings than CASCADE_CHILDREN_MARKS
 * would be marked, it is marked itself and the siblings are left.  1 says
 * the child's place is not known (nothing is marked).
 */
static int
cascade_children_mark(
	struct dom_element *element,
	struct dom_node *child,
	unsigned features)
{
	struct dom_document *document;
	struct dom_node *node;
	struct dom_node *next;
	struct dom_node *previous;
	struct dom_node *before;
	struct dom_node *same;
	struct vm_string *type;
	unsigned siblings;
	uint32_t flags;
	int first_of_type;
	int distance;
	int changed;
	int moved;
	unsigned marks;
	int structure;
	int scan;

	/* The child's place: where it is now, or, while its removal is recorded, where it was. */
	if (child == NULL)
		return 1;
	document = element->node.document;
	if (child->parent == &element->node) {
		next = child->next;
		previous = child->previous;
	} else if (child->parent == NULL && document->removing == child &&
	    (document->removing_next == NULL || document->removing_next->parent == &element->node)) {
		next = document->removing_next;
		previous = next != NULL ? next->previous : element->node.last_child;
	} else {
		return 1;
	}
	siblings = (features & CASCADE_FEATURE_SIBLING) != 0U ? DOM_CHANGED_STYLE_SIBLINGS : 0U;

	/* The element was empty, or is now (:empty). */
	cascade_empty_mark(element, child, siblings);

	/* Text or a comment is not counted among the siblings, nor joined to them. */
	if (child->type != DOM_ELEMENT)
		return 0;

	/* Every child of an element marked with what is below it is styled again anyway. */
	if ((element->node.change & DOM_CHANGED_STYLE_SUBTREE) != 0U)
		return 0;

	/* The nearest element before the place, and the nearest of the child's type (only selectors that count siblings ask where they are). */
	structure = (features & CASCADE_FEATURE_STRUCTURE) != 0U;
	type = ((struct dom_element *)child)->local_name;
	before = NULL;
	same = NULL;
	for (node = structure ? previous : NULL; node != NULL && same == NULL; node = node->previous) {
		if (node->type != DOM_ELEMENT)
			continue;
		if (before == NULL)
			before = node;
		if (((struct dom_element *)node)->local_name == type)
			same = node;
	}

	/*
	 * The elements after the place, by what their selectors asked (DOM_NODE_PLACE_*): those whose places changed
	 * what was asked of them (all before them, now the first child or no longer, now the first of the child's type
	 * or no longer), and the one or two after the place or after such an element that look at the elements before
	 * them (+).  Past those, only while a child may have asked of all before it or of its type.
	 */
	scan = (element->node.flags & DOM_NODE_PLACE_SCAN) != 0U;
	first_of_type = structure && same == NULL;
	changed = 0;
	distance = 0;
	marks = 0U;
	for (node = next; node != NULL; node = node->next) {
		if (node->type != DOM_ELEMENT)
			continue;
		distance++;
		flags = node->flags;
		moved = (flags & DOM_NODE_PLACE_PRECEDING) != 0U || (structure && distance == 1 && before == NULL && (flags & DOM_NODE_PLACE_FIRST) != 0U);
		if (first_of_type && ((struct dom_element *)node)->local_name == type) {
			first_of_type = 0;
			if ((flags & DOM_NODE_PLACE_TYPE_FIRST) != 0U)
				moved = 1;
		}
		if (moved || (distance - changed == 1 && (flags & (DOM_NODE_PLACE_PREVIOUS | DOM_NODE_PLACE_PREVIOUS2)) != 0U) ||
		    (distance - changed == 2 && (flags & DOM_NODE_PLACE_PREVIOUS2) != 0U)) {
			dom_changes_mark_style(node, DOM_CHANGED_STYLE_SUBTREE);
			if (++marks > CASCADE_CHILDREN_MARKS) {
				dom_changes_mark_style(&element->node, DOM_CHANGED_STYLE_SUBTREE);
				return 0;
			}
		}
		if (moved)
			changed = distance;
		if (!scan && distance - changed >= 2)
			break;
	}

	/* The element before the place, now the last child or no longer, and the nearest of the child's type, now the last of its type or no longer. */
	if (before != NULL && (before->flags & DOM_NODE_PLACE_LAST) != 0U) {
		for (node = next; node != NULL && node->type != DOM_ELEMENT; node = node->next)
			;
		if (node == NULL)
			cascade_children_changed(before, &marks);
	}
	if (same != NULL && (same->flags & DOM_NODE_PLACE_TYPE_LAST) != 0U) {
		for (node = next; node != NULL && (node->type != DOM_ELEMENT || ((struct dom_element *)node)->local_name != type); node = node->next)
			;
		if (node == NULL)
			cascade_children_changed(same, &marks);
	}
	if (marks > CASCADE_CHILDREN_MARKS)
		dom_changes_mark_style(&element->node, DOM_CHANGED_STYLE_SUBTREE);
	return 0;
}

/*
 * Marks an element for a new style with what is below it (and its following siblings, siblings being
 * DOM_CHANGED_STYLE_SIBLINGS) when no child of it but except is an element or text with data: whether it
 * is empty (:empty) may have changed with except.  A NULL except is a child not known, which may be any.
 */
static void
cascade_empty_mark(
	struct dom_element *element,
	const struct dom_node *except,
	unsigned siblings)
{
	const struct dom_character_data *text;
	const struct dom_node *node;

	/* Another child that is an element or text with data keeps it from being empty, before and after. */
	for (node = except != NULL ? element->node.first_child : NULL; node != NULL; node = node->next) {
		text = (const struct dom_character_data *)node;
		if (node != except && (node->type == DOM_ELEMENT || (node->type == DOM_TEXT && text->data.length != 0)))
			return;
	}
	dom_changes_mark_style(&element->node, DOM_CHANGED_STYLE_SUBTREE | siblings);
}

/*
 * Marks for a new style an element whose place among its siblings changed what a selector asked of it, with what
 * is below it and the siblings after it whose selectors looked at it: the one or two after it (+), and every one
 * that asked of all before it (when its parent says one may have).
 */
static void
cascade_children_changed(
	struct dom_node *element,
	unsigned *marks)
{
	struct dom_node *node;
	int distance;
	int scan;

	/* The element. */
	dom_changes_mark_style(element, DOM_CHANGED_STYLE_SUBTREE);
	(*marks)++;

	/* The siblings after it that looked at it. */
	scan = element->parent != NULL && (element->parent->flags & DOM_NODE_PLACE_SCAN) != 0U;
	distance = 0;
	for (node = element->next; node != NULL; node = node->next) {
		if (node->type != DOM_ELEMENT)
			continue;
		distance++;
		if ((node->flags & DOM_NODE_PLACE_PRECEDING) != 0U || (distance == 1 && (node->flags & (DOM_NODE_PLACE_PREVIOUS | DOM_NODE_PLACE_PREVIOUS2)) != 0U) ||
		    (distance == 2 && (node->flags & DOM_NODE_PLACE_PREVIOUS2) != 0U)) {
			dom_changes_mark_style(node, DOM_CHANGED_STYLE_SUBTREE);
			if (++*marks > CASCADE_CHILDREN_MARKS)
				break;
		}
		if (distance >= 2 && !scan)
			break;
	}
}

/* One word of a class attribute: its characters are the string's from start. */
struct cascade_has_word {
	const struct vm_string *string;
	uint32_t start;
	uint32_t length;
};

/* What a change is, for the :has() it may reach (cascade_has_invalidate). */
struct cascade_has_change {
	const struct vm_string *attribute;
	/* A changed class attribute: the words that were added or taken away (not known when the old value is not, or has too many words). */
	int is_class;
	int words_unknown;
	size_t word_count;
	struct cascade_has_word words[2U * CASCADE_HAS_WORDS];
	/* A changed id: the id before (NULL for none, which no name is) unless it is not known, and after (NULL for none). */
	int is_id;
	int id_unknown;
	const struct vm_string *old_id;
	const struct vm_string *new_id;
};

/* Tells whether a unit is whitespace between the words of a class attribute. */
static int
cascade_has_space(
	uint16_t unit)
{
	return unit == ' ' || unit == '\t' || unit == '\n' || unit == '\f' || unit == '\r';
}

/* Folds an ASCII upper case letter to lower case. */
static uint16_t
cascade_has_fold(
	uint16_t unit)
{
	if (unit >= 'A' && unit <= 'Z')
		return (uint16_t)(unit + ('a' - 'A'));
	return unit;
}

/* Splits a class attribute into its words; ENOSPC when there are more than the room. */
static int
cascade_has_split(
	const struct vm_string *string,
	struct cascade_has_word *words,
	size_t *count)
{
	size_t start;
	size_t end;

	*count = 0;
	start = 0;

	/* Walks the words of the attribute. */
	while (start < string->length) {
		if (cascade_has_space(vm_string_at(string, start))) {
			start++;
			continue;
		}
		end = start;

		/* Finds where the word ends. */
		while (end < string->length && !cascade_has_space(vm_string_at(string, end)))
			end++;
		if (*count == CASCADE_HAS_WORDS)
			return ENOSPC;
		words[*count].string = string;
		words[*count].start = (uint32_t)start;
		words[*count].length = (uint32_t)(end - start);
		(*count)++;
		start = end;
	}
	return 0;
}

/* Tells whether two words are the same characters. */
static int
cascade_has_word_same(
	const struct cascade_has_word *left,
	const struct cascade_has_word *right)
{
	size_t index;

	if (left->length != right->length)
		return 0;

	/* Compares the characters of the two words. */
	for (index = 0; index < left->length; index++) {
		if (vm_string_at(left->string, left->start + index) != vm_string_at(right->string, right->start + index))
			return 0;
	}
	return 1;
}

/* Adds the words of one list that the other does not have to the changed ones. */
static void
cascade_name_diff(
	const struct cascade_has_word *words,
	size_t count,
	const struct cascade_has_word *others,
	size_t other_count,
	struct cascade_has_word *changed,
	size_t *changed_count)
{
	size_t index;
	size_t at;
	int found;

	/* Takes each word of the one list in turn. */
	for (index = 0; index < count; index++) {
		/* Looks for it among the words of the other. */
		found = 0;
		for (at = 0; at < other_count && !found; at++)
			found = cascade_has_word_same(&words[index], &others[at]);

		/* Adds it when the other does not have it. */
		if (!found)
			changed[(*changed_count)++] = words[index];
	}
}

/* Hashes a name of a kind (the characters in ASCII lower case, so that names that differ in case only meet in one place). */
static uint32_t
cascade_has_hash(
	int kind,
	const struct vm_string *string,
	size_t start,
	size_t length)
{
	uint32_t hash;
	size_t index;

	hash = 2166136261U ^ (uint32_t)kind;

	/* Mixes in each character. */
	for (index = 0; index < length; index++) {
		hash ^= cascade_has_fold(vm_string_at(string, start + index));
		hash *= 16777619U;
	}
	return hash;
}

/* Tells whether a slot of the index holds a name of a kind: a tag or an attribute is told without ASCII case, a class or an id as written. */
static int
cascade_has_slot_is(
	const struct cascade_has_slot *slot,
	int kind,
	const struct vm_string *string,
	size_t start,
	size_t length)
{
	size_t index;
	uint16_t one;
	uint16_t two;
	int folded;

	if (slot->kind != kind || slot->name->length != length)
		return 0;
	folded = kind == CSS_HAS_TAG || kind == CSS_HAS_ATTRIBUTE;

	/* Compares the characters. */
	for (index = 0; index < length; index++) {
		one = vm_string_at(slot->name, index);
		two = vm_string_at(string, start + index);
		if (folded) {
			one = cascade_has_fold(one);
			two = cascade_has_fold(two);
		}
		if (one != two)
			return 0;
	}
	return 1;
}

/* Finds the slot of the index for a name of a kind (the characters of string from start), or NULL when no :has() mentions it. */
static const struct cascade_has_slot *
cascade_has_find(
	const struct css_engine *engine,
	int kind,
	const struct vm_string *string,
	size_t start,
	size_t length)
{
	const struct cascade_has_slot *slot;
	size_t index;
	int same;

	if (engine->has_slot_capacity == 0 || (engine->has_kinds & (1U << kind)) == 0U)
		return NULL;
	index = cascade_has_hash(kind, string, start, length) & (engine->has_slot_capacity - 1U);

	/* Probes from the name's home to the empty slot. */
	for (;;) {
		slot = &engine->has_slots[index];
		if (slot->name == NULL)
			return NULL;
		same = cascade_has_slot_is(slot, kind, string, start, length);
		if (same)
			return slot;
		index = (index + 1U) & (engine->has_slot_capacity - 1U);
	}
}

/* Finds the slot where a name of a kind is, or the empty one where it goes (the slots have room). */
static struct cascade_has_slot *
cascade_has_place(
	struct css_engine *engine,
	int kind,
	const struct vm_string *name)
{
	struct cascade_has_slot *slot;
	size_t index;
	int same;

	index = cascade_has_hash(kind, name, 0, name->length) & (engine->has_slot_capacity - 1U);

	/* Probes from the name's home to the slot that holds it or is empty. */
	for (;;) {
		slot = &engine->has_slots[index];
		if (slot->name == NULL)
			return slot;
		same = cascade_has_slot_is(slot, kind, name, 0, name->length);
		if (same)
			return slot;
		index = (index + 1U) & (engine->has_slot_capacity - 1U);
	}
}

/* Makes the index from the names the engine's :has() mention to the numbers of the :has() that do; ENOMEM when it has no room. */
static int
cascade_has_index_build(
	struct css_engine *engine)
{
	const struct css_has_entry *entry;
	struct cascade_has_slot *slot;
	size_t names;
	size_t index;
	size_t at;
	size_t fill;
	int pass;

	/* No index is kept from before. */
	free(engine->has_slots);
	free(engine->has_refs);
	engine->has_slots = NULL;
	engine->has_refs = NULL;
	engine->has_slot_capacity = 0;
	engine->has_kinds = 0U;

	/* Counts the names (a name of two :has() counts twice, which only makes more room). */
	names = 0;
	for (index = 0; index < engine->has_entry_count; index++)
		names += engine->has_entries[index]->name_count;
	if (names == 0)
		return 0;
	engine->has_slot_capacity = 16;

	/* Room for twice the names. */
	while (engine->has_slot_capacity < names * 2U)
		engine->has_slot_capacity *= 2U;
	engine->has_slots = calloc(engine->has_slot_capacity, sizeof(*engine->has_slots));
	engine->has_refs = malloc(names * sizeof(*engine->has_refs));
	if (engine->has_slots == NULL || engine->has_refs == NULL) {
		free(engine->has_slots);
		free(engine->has_refs);
		engine->has_slots = NULL;
		engine->has_refs = NULL;
		engine->has_slot_capacity = 0;
		return ENOMEM;
	}

	/* Pass 0 counts how many :has() mention each name, pass 1 puts their numbers in the runs the counts made. */
	for (pass = 0; pass < 2; pass++) {
		if (pass == 1) {
			fill = 0;

			/* Gives each name the run its count asks for. */
			for (index = 0; index < engine->has_slot_capacity; index++) {
				slot = &engine->has_slots[index];
				slot->first = (uint32_t)fill;
				fill += slot->count;
				slot->count = 0;
			}
		}

		/* Goes over the names of every :has(). */
		for (index = 0; index < engine->has_entry_count; index++) {
			entry = engine->has_entries[index];
			for (at = 0; at < entry->name_count; at++) {
				slot = cascade_has_place(engine, entry->names[at].kind, entry->names[at].name);
				if (pass == 0) {
					slot->name = entry->names[at].name;
					slot->kind = entry->names[at].kind;
					engine->has_kinds |= 1U << entry->names[at].kind;
				} else {
					engine->has_refs[slot->first + slot->count] = (uint16_t)index;
				}
				slot->count++;
			}
		}
	}
	return 0;
}

/* Marks the :has() a name is in as reached (those the slot lists); unresolved counts the ones not reached yet. */
static void
cascade_has_reach(
	const struct css_engine *engine,
	const struct cascade_has_slot *slot,
	unsigned char *hit,
	size_t *unresolved)
{
	size_t index;
	uint16_t number;

	if (slot == NULL)
		return;

	/* Goes over the :has() that mention the name. */
	for (index = 0; index < slot->count; index++) {
		number = engine->has_refs[slot->first + index];
		if (!hit[number]) {
			hit[number] = 1;
			if (unresolved != NULL)
				(*unresolved)--;
		}
	}
}

/* Marks the :has() that mention a name of a kind as reached when the change does not tell which name (a class or an id of a value not known, an attribute not named). */
static void
cascade_has_reach_kind(
	const struct css_engine *engine,
	int kind,
	unsigned char *hit)
{
	const struct css_has_entry *entry;
	size_t index;
	size_t at;

	/* Goes over the :has() and what each mentions. */
	for (index = 0; index < engine->has_entry_count; index++) {
		entry = engine->has_entries[index];
		for (at = 0; at < entry->name_count; at++) {
			if (entry->names[at].kind == kind)
				hit[index] = 1;
		}
	}
}

/* Marks the :has() that mention a name of one element (its tag, classes, id and attribute names) as reached; unresolved counts the ones not reached yet. */
static void
cascade_has_element(
	struct css_engine *engine,
	const struct dom_element *element,
	unsigned char *hit,
	size_t *unresolved)
{
	const struct dom_attribute *attribute;
	size_t index;
	size_t start;
	size_t end;
	uint16_t unit;

	/* The tag. */
	if (element->local_name != NULL)
		cascade_has_reach(engine, cascade_has_find(engine, CSS_HAS_TAG, element->local_name, 0, element->local_name->length), hit, unresolved);

	/* The classes, word by word. */
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_class);
	if (attribute != NULL && (engine->has_kinds & (1U << CSS_HAS_CLASS)) != 0U) {
		start = 0;

		/* Walks the words of the class attribute. */
		while (start < attribute->value->length) {
			unit = vm_string_at(attribute->value, start);
			if (cascade_has_space(unit)) {
				start++;
				continue;
			}
			end = start;

			/* Finds where the word ends. */
			while (end < attribute->value->length && !cascade_has_space(vm_string_at(attribute->value, end)))
				end++;
			cascade_has_reach(engine, cascade_has_find(engine, CSS_HAS_CLASS, attribute->value, start, end - start), hit, unresolved);
			start = end;
		}
	}

	/* The id. */
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_id);
	if (attribute != NULL)
		cascade_has_reach(engine, cascade_has_find(engine, CSS_HAS_ID, attribute->value, 0, attribute->value->length), hit, unresolved);

	/* The attributes by their local names (in any namespace, as a selector with *| looks for them). */
	if ((engine->has_kinds & (1U << CSS_HAS_ATTRIBUTE)) != 0U) {
		for (index = 0; index < element->attribute_count; index++) {
			attribute = &element->attributes[index];
			cascade_has_reach(engine, cascade_has_find(engine, CSS_HAS_ATTRIBUTE, attribute->name, 0, attribute->name->length), hit, unresolved);
		}
	}
}

/* Finds which :has() the elements of a subtree (as many as the limit) can make match or stop matching, by the names they mention; hit says each one it reaches. */
static void
cascade_has_subtree(
	struct css_engine *engine,
	const struct dom_node *top,
	unsigned char *hit)
{
	const struct dom_node *node;
	size_t visits;
	size_t unresolved;
	size_t index;

	/* What is left to find. */
	unresolved = 0;
	for (index = 0; index < engine->has_entry_count; index++) {
		if (!hit[index])
			unresolved++;
	}

	/* Walks the elements of the subtree, in tree order. */
	visits = 0;
	node = top;
	while (unresolved != 0) {
		if (node->type == DOM_ELEMENT) {
			visits++;
			if (visits > CASCADE_HAS_VISITS) {
				/* Too many to tell: all the rest are reached. */
				for (index = 0; index < engine->has_entry_count; index++)
					hit[index] = 1;
				return;
			}
			cascade_has_element(engine, (const struct dom_element *)node, hit, &unresolved);
		}

		/* The next node of the subtree, or the end. */
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}

		/* Climbs out of a subtree that was walked to its end. */
		while (node != top && node->next == NULL)
			node = node->parent;
		if (node == top)
			break;
		node = node->next;
	}
}

/*
 * Finds which of the :has() that join siblings (+ or ~) and are not yet reached (hit) the neighbours of an element that
 * came in or went out can make match or stop matching: a + is broken between the element siblings either side of the
 * place, or made between them when the child leaves.  The element siblings either side of the child's place are looked
 * at (the nearest one on each side): where it is now when it came in, or, while its removal is recorded, where it was.
 * When the place it went out of is not told, every such :has() is reached.
 */
static void
cascade_has_near(
	struct css_engine *engine,
	const struct dom_element *parent,
	const struct dom_node *child,
	unsigned char *hit)
{
	unsigned char reached[CASCADE_HAS_ENTRIES_MAX];
	const struct dom_document *document;
	const struct dom_node *previous;
	const struct dom_node *next;
	const struct dom_node *node;
	size_t unresolved;
	size_t index;
	int all;

	/* What is left to find: the :has() that join siblings and are not reached. */
	unresolved = 0;
	for (index = 0; index < engine->has_entry_count; index++) {
		reached[index] = hit[index] || (engine->has_entries[index]->flags & CSS_HAS_SIBLING) == 0U;
		if (!reached[index])
			unresolved++;
	}
	all = 0;

	/* The child's place: where it is now, or, while its removal is recorded, where it was. */
	document = parent->node.document;
	previous = NULL;
	next = NULL;
	if (child->parent == &parent->node) {
		previous = child->previous;
		next = child->next;
	} else if (child->parent == NULL && document->removing == child &&
	    (document->removing_next == NULL || document->removing_next->parent == &parent->node)) {
		next = document->removing_next;
		previous = next != NULL ? next->previous : parent->node.last_child;
	} else {
		all = 1;
	}

	/* The nearest element before and after the place. */
	if (!all) {
		for (node = previous; node != NULL && node->type != DOM_ELEMENT; node = node->previous)
			;
		if (node != NULL && unresolved != 0)
			cascade_has_element(engine, (const struct dom_element *)node, reached, &unresolved);
		for (node = next; node != NULL && node->type != DOM_ELEMENT; node = node->next)
			;
		if (node != NULL && unresolved != 0)
			cascade_has_element(engine, (const struct dom_element *)node, reached, &unresolved);
	}

	/* What they reach, of the :has() that join siblings. */
	for (index = 0; index < engine->has_entry_count; index++) {
		if ((engine->has_entries[index]->flags & CSS_HAS_SIBLING) != 0U && (all || reached[index]))
			hit[index] = 1;
	}
}

/*
 * Tells whether an element has the attribute an attribute selector names, of no namespace (of any with *|), as the
 * selectors look for one (an element whose names keep their case, and one asked with *|, is also asked with the case folded).
 */
static int
cascade_has_attribute_present(
	const struct dom_element *element,
	const struct css_simple *simple)
{
	const struct dom_attribute *attribute;
	const struct vm_string *name;
	size_t index;

	name = simple->name;
	if (dom_element_find_attribute(element, DOM_NS_NONE, name) != NULL)
		return 1;
	if (!simple->any_namespace && !cascade_type_folds(element) && !cascade_names_exact(element))
		return 0;

	/* Looks at each attribute of no namespace (of any with *|) with the name in any case. */
	for (index = 0; index < element->attribute_count; index++) {
		attribute = &element->attributes[index];
		if (attribute->ns != DOM_NS_NONE && !simple->any_namespace)
			continue;
		if (attribute->name == name || cascade_name_folded(attribute->name, name))
			return 1;
	}
	return 0;
}

/* Tells whether an element can match the compound a :has() is asked of: its tag, id, classes and attributes (what else the compound asks is taken to hold, and names are taken without ASCII case). */
static int
cascade_has_anchor_may_match(
	struct css_engine *engine,
	const struct dom_element *element,
	const struct css_compound *compound)
{
	const struct css_simple *simple;
	const struct dom_attribute *attribute;
	size_t index;
	int same;

	/* Tests each simple selector that names something. */
	for (index = 0; index < compound->count; index++) {
		simple = &compound->simples[index];

		/* Tests the simple selector by its kind. */
		switch (simple->kind) {
		case CSS_SIMPLE_TYPE:
			same = element->local_name == simple->name;
			if (!same && (cascade_type_folds(element) || cascade_names_exact(element)))
				same = cascade_name_folded(element->local_name, simple->name);
			if (!same)
				return 0;
			break;
		case CSS_SIMPLE_ID:
			attribute = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_id);
			if (attribute == NULL || !vm_string_equal(attribute->value, simple->name))
				return 0;
			break;
		case CSS_SIMPLE_CLASS:
			attribute = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_class);
			if (attribute == NULL || !cascade_has_class(attribute->value, simple->name))
				return 0;
			break;
		case CSS_SIMPLE_ATTRIBUTE:
			if (!cascade_has_attribute_present(element, simple))
				return 0;
			break;
		default:
			break;
		}
	}
	return 1;
}

/*
 * Marks an element for a new style when a :has() was asked of it for a style (DOM_NODE_HAS_ASKED) and it can match the
 * compound the :has() is asked of; the budget of the change shrinks, and ENOSPC says it is spent.  An element no :has()
 * was asked of styles nothing by the answer: what may come to ask one there (a new subject below it, a class that makes
 * a compound match) restyles those that ask, which ask it again then.
 */
static int
cascade_has_try(
	struct css_engine *engine,
	const struct css_has_entry *entry,
	struct dom_node *node,
	unsigned bits,
	size_t *budget)
{
	if (*budget == 0)
		return ENOSPC;
	(*budget)--;
	if ((node->flags & DOM_NODE_HAS_ASKED) == 0U)
		return 0;
	if (node->type == DOM_ELEMENT && cascade_has_anchor_may_match(engine, (const struct dom_element *)node, entry->anchor) &&
	    (entry->outer == NULL || cascade_has_anchor_may_match(engine, (const struct dom_element *)node, entry->outer)))
		dom_changes_mark_style(node, bits);
	return 0;
}

/*
 * Tells whether an element that did not change, the child of an element on
 * the way up from a change, can match the first compound of an argument of a
 * :has() whose arguments all begin with > (CSS_HAS_CHILD_LEAD): the element
 * above it can be the anchor only then.  An attribute compared by = is
 * compared by its value too (without case, which matches more).  Any other
 * :has(), and an element not known (NULL), can be.
 */
static int
cascade_has_lead_may_match(
	struct css_engine *engine,
	const struct css_has_entry *entry,
	const struct dom_node *node)
{
	const struct css_compound *lead;
	const struct css_simple *simple;
	const struct dom_element *element;
	const struct dom_attribute *attribute;
	size_t index;
	size_t at;
	int matches;

	/* Not traced by its arguments' first compounds, or not an element that is known. */
	if ((entry->flags & CSS_HAS_CHILD_LEAD) == 0U || node == NULL || node->type != DOM_ELEMENT)
		return 1;
	element = (const struct dom_element *)node;

	/* The first compound of each argument. */
	for (index = 0; index < entry->has->argument_count; index++) {
		lead = &entry->has->arguments[index].compounds[0];
		if (!cascade_has_anchor_may_match(engine, element, lead))
			continue;

		/* The values of the attributes it compares by = (an element whose names keep their case is taken to match). */
		matches = 1;
		for (at = 0; at < lead->count && matches && !cascade_type_folds(element) && !cascade_names_exact(element); at++) {
			simple = &lead->simples[at];
			if (simple->kind != CSS_SIMPLE_ATTRIBUTE || simple->match != CSS_MATCH_EQUAL || simple->any_namespace)
				continue;
			attribute = dom_element_find_attribute(element, DOM_NS_NONE, simple->name);
			if (attribute != NULL && !cascade_attribute_matches(attribute->value, simple, 1, 0))
				matches = 0;
		}
		if (matches)
			return 1;
	}
	return 0;
}

/*
 * Marks for a new style the elements a :has() may be asked of that a change
 * reaches: from start (the element that changed, or the parent of child, the
 * child that came in or went out, NULL when it is not an element known) up
 * through its ancestors, and the siblings before each of them when an
 * argument of the :has() begins with + or ~.  An element that changed is a
 * descendant of the one its :has() is asked of, as far down as the chain of
 * child combinators the :has() has reaches; the parent of a child is one
 * level nearer.  When every argument begins with > and joins no siblings, an
 * ancestor is asked only when its child on the way up can match a first
 * compound (but the element that changed, whose attributes were others, a
 * child that came in when the places among siblings or :empty are read, and
 * a parent that can have become :empty or stopped being it when an "of S"
 * counts by that, as the sibling whose place moved is the one that matches).
 * A run of siblings longer than the limit is not looked at one by one: their
 * parent is marked, which restyles them all.  ENOSPC says the change has
 * looked at more elements than the budget has.
 */
static int
cascade_has_mark(
	struct css_engine *engine,
	const struct css_has_entry *entry,
	struct dom_element *start,
	int children,
	struct dom_node *child,
	unsigned bits,
	size_t *budget)
{
	struct dom_node *node;
	struct dom_node *below;
	struct dom_node *path;
	struct dom_node *sibling;
	size_t distance;
	size_t lowest;
	size_t highest;
	size_t run;
	int error;

	/* The anchors lie from this far to this far above the start (a :empty makes the parent the element that matches, one level further). */
	lowest = children ? 0 : 1;
	highest = SIZE_MAX;
	if (entry->child_depth != 0U) {
		highest = (size_t)entry->child_depth;
		if (children && (entry->flags & CSS_HAS_TEXT) == 0U)
			highest--;
	}

	/* A :has() that only looks at siblings is asked of the siblings of the start (or of the children of the parent that changed), never of those of its ancestors. */
	if ((entry->flags & CSS_HAS_SIBLINGS_ONLY) != 0U)
		highest = 0;

	/* Walks the start and its ancestors (an element only: a shadow tree's root, or the document, ends it). */
	distance = 0;
	below = NULL;
	for (node = &start->node; node != NULL && node->type == DOM_ELEMENT && distance <= highest; below = node, node = node->parent, distance++) {
		if (distance >= lowest) {
			/* The node's child on the way up, unless it is the element that changed or a child whose siblings' places moved. */
			path = distance == 0 ? child : below;
			if ((distance == 1 && !children) || (distance == 0 && (entry->flags & (CSS_HAS_STRUCT | CSS_HAS_TEXT)) != 0U))
				path = NULL;
			if (distance == 1 && (entry->flags & CSS_HAS_COUNTED) != 0U && (entry->flags & CSS_HAS_TEXT) != 0U)
				path = NULL;
			if (cascade_has_lead_may_match(engine, entry, path)) {
				error = cascade_has_try(engine, entry, node, bits, budget);
				if (error != 0)
					return error;
			}
		}
		if ((entry->flags & CSS_HAS_SIBLING_LEAD) == 0U)
			continue;
		run = 0;

		/*
		 * Marks the siblings before the node, which a + or ~ reaches back from.  Not those of a parent whose children
		 * changed when the :has() looks at siblings alone and not at :empty, places or states: the parent matches as
		 * it did.
		 */
		sibling = node->previous;
		if (children && distance == 0 && (entry->flags & CSS_HAS_SIBLINGS_ONLY) != 0U &&
		    (entry->flags & (CSS_HAS_TEXT | CSS_HAS_STRUCT | CSS_HAS_STATE | CSS_HAS_ANYATTR)) == 0U)
			sibling = NULL;

		/* An element an "of S" counts moves the places of its siblings: any of them, and itself, can be before the one the + or ~ reaches. */
		if (!children && distance == 0 && (entry->flags & CSS_HAS_COUNTED) != 0U && node->parent != NULL)
			sibling = node->parent->last_child;
		for (; sibling != NULL; sibling = sibling->previous) {
			run++;
			if (run > CASCADE_HAS_RUN) {
				/* A long run: their parent is marked instead, which restyles them all (it must be an element to be marked). */
				if (node->parent == NULL || node->parent->type != DOM_ELEMENT)
					return ENOSPC;
				dom_changes_mark_style(node->parent, bits);
				break;
			}
			error = cascade_has_try(engine, entry, sibling, bits, budget);
			if (error != 0)
				return error;
		}

		/* All the children of a parent that gained or lost one (the child's place is among them). */
		if (children && distance == 0) {
			run = 0;

			/* Marks the children of the parent. */
			for (sibling = node->first_child; sibling != NULL; sibling = sibling->next) {
				run++;
				if (run > CASCADE_HAS_CHILD_RUN) {
					dom_changes_mark_style(node, bits);
					break;
				}
				error = cascade_has_try(engine, entry, sibling, bits, budget);
				if (error != 0)
					return error;
			}
		}
	}
	return 0;
}

/*
 * Marks the elements the :has() of the engine's sheets are asked of, that a
 * change of the document can make match or stop matching, for a new style
 * (their own, their descendants' and, where a selector joins siblings, their
 * following siblings').  A :has() is reached by the change when it mentions
 * what changed: the class, id or attribute (the words that differ between
 * the old class and the new), the tags, classes, ids and attributes of the
 * child that came in or went out, a state, text, or the siblings of its
 * elements.  What is not known is taken to be reached.  ENOSPC says the
 * change reached more elements than the budget has: every style is to be
 * computed again.
 */
static int
cascade_has_invalidate(
	struct css_engine *engine,
	struct dom_element *element,
	int kind,
	const struct vm_string *attribute,
	struct dom_node *child,
	const struct vm_string *old_value)
{
	struct cascade_has_word old_words[CASCADE_HAS_WORDS];
	struct cascade_has_word new_words[CASCADE_HAS_WORDS];
	unsigned char hit[CASCADE_HAS_ENTRIES_MAX];
	struct cascade_has_change change;
	const struct css_has_entry *entry;
	const struct dom_attribute *record;
	unsigned changing;
	unsigned bits;
	size_t budget;
	size_t old_count;
	size_t new_count;
	size_t index;
	int subtree;
	int siblings;
	int children;
	int child_known;
	int child_type;
	int may;
	int error;

	/* Every style is to be computed again already: no mark means more. */
	if (element->node.document->change_full_style != 0U)
		return 0;

	/* What changed. */
	memset(&change, 0, sizeof(change));
	change.attribute = attribute;
	children = kind == DOM_CHANGE_CHILDREN;

	/* A class: the words it gained and lost. */
	if (kind == DOM_CHANGE_ATTRIBUTE && attribute != NULL && vm_string_equal_ascii(attribute, "class")) {
		change.is_class = 1;
		record = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_class);
		new_count = 0;
		old_count = 0;
		change.words_unknown = old_value == NULL;
		if (!change.words_unknown && cascade_has_split(old_value, old_words, &old_count) != 0)
			change.words_unknown = 1;
		if (!change.words_unknown && record != NULL && cascade_has_split(record->value, new_words, &new_count) != 0)
			change.words_unknown = 1;

		/* Finds the words only the old class has, and those only the new one has. */
		if (!change.words_unknown) {
			cascade_name_diff(old_words, old_count, new_words, new_count, change.words, &change.word_count);
			cascade_name_diff(new_words, new_count, old_words, old_count, change.words, &change.word_count);
		}
	}

	/* An id: what it was and what it is. */
	if (kind == DOM_CHANGE_ATTRIBUTE && attribute != NULL && vm_string_equal_ascii(attribute, "id")) {
		change.is_id = 1;
		change.id_unknown = old_value == NULL;
		change.old_id = old_value == dom_attribute_absent ? NULL : old_value;
		record = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_id);
		change.new_id = record != NULL ? record->value : NULL;
	}

	/* The child that came in or went out of the element: known when it is the element's own now, or has no parent. */
	child_known = children && child != NULL && (child->parent == &element->node || child->parent == NULL);
	child_type = child_known ? (int)child->type : 0;

	/* Which :has() the change reaches, by what each looks at. */
	subtree = 0;
	siblings = 0;
	for (index = 0; index < engine->has_entry_count; index++) {
		entry = engine->has_entries[index];
		hit[index] = 0;

		/* Tells what the kind of change reaches. */
		switch (kind) {
		case DOM_CHANGE_CHILDREN:
			if (!child_known) {
				hit[index] = 1;
			} else if (child_type == DOM_COMMENT) {
				/* No selector sees a comment: neither + nor ~, nor the place among siblings, nor :empty. */
				hit[index] = 0;
			} else if (child_type == DOM_TEXT) {
				/* + and ~ and the place among siblings count elements only; text is seen by :empty alone. */
				hit[index] = (entry->flags & (CSS_HAS_TEXT | CSS_HAS_STRUCT)) != 0U;
			} else if ((entry->flags & CSS_HAS_STRUCT) != 0U || ((entry->flags & CSS_HAS_SIBLING) != 0U && child_type != DOM_ELEMENT)) {
				hit[index] = 1;
			} else if (child_type == DOM_ELEMENT) {
				/* A subtree that came in or went out: the names in it, and for a + or ~ the names of the elements beside its place. */
				if ((entry->flags & CSS_HAS_ANYELEM) != 0U) {
					hit[index] = 1;
				} else {
					subtree = 1;
					if ((entry->flags & CSS_HAS_SIBLING) != 0U)
						siblings = 1;
				}
			} else {
				hit[index] = 1;
			}
			break;
		case DOM_CHANGE_TEXT:
			hit[index] = (entry->flags & CSS_HAS_TEXT) != 0U;
			break;
		case DOM_CHANGE_STATE:
			hit[index] = (entry->flags & CSS_HAS_STATE) != 0U;
			break;
		case DOM_CHANGE_ATTRIBUTE:
			/* The pseudo-classes of it read attributes that cannot be listed. */
			hit[index] = (entry->flags & CSS_HAS_ANYATTR) != 0U;
			break;
		case DOM_CHANGE_USER:
			/* One whose arguments read a state that came or went of an element the one that changed can be. */
			changing = element->node.document->user_changing;
			if ((entry->user_states & changing) != 0U) {
				may = cascade_has_user_may(engine, element, entry->has->arguments, entry->has->argument_count, NULL, changing);
				hit[index] = (unsigned char)may;
			}
			break;
		default:
			hit[index] = 1;
			break;
		}
	}

	/* A subtree that came in or went out: the :has() that mention a name in it. */
	if (subtree)
		cascade_has_subtree(engine, child, hit);

	/* A + or ~ that is not reached yet: the elements either side of the child's place. */
	if (siblings)
		cascade_has_near(engine, element, child, hit);

	/* An attribute that changed: the :has() that mention it, its class words or its ids. */
	if (kind == DOM_CHANGE_ATTRIBUTE) {
		if (attribute == NULL) {
			cascade_has_reach_kind(engine, CSS_HAS_CLASS, hit);
			cascade_has_reach_kind(engine, CSS_HAS_ID, hit);
			cascade_has_reach_kind(engine, CSS_HAS_ATTRIBUTE, hit);
		} else {
			cascade_has_reach(engine, cascade_has_find(engine, CSS_HAS_ATTRIBUTE, attribute, 0, attribute->length), hit, NULL);
			if (change.is_class && change.words_unknown)
				cascade_has_reach_kind(engine, CSS_HAS_CLASS, hit);
			for (index = 0; change.is_class && !change.words_unknown && index < change.word_count; index++)
				cascade_has_reach(engine, cascade_has_find(engine, CSS_HAS_CLASS, change.words[index].string, change.words[index].start, change.words[index].length), hit, NULL);
			if (change.is_id && change.id_unknown)
				cascade_has_reach_kind(engine, CSS_HAS_ID, hit);
			if (change.is_id && !change.id_unknown && change.old_id != NULL)
				cascade_has_reach(engine, cascade_has_find(engine, CSS_HAS_ID, change.old_id, 0, change.old_id->length), hit, NULL);
			if (change.is_id && change.new_id != NULL)
				cascade_has_reach(engine, cascade_has_find(engine, CSS_HAS_ID, change.new_id, 0, change.new_id->length), hit, NULL);
		}
	}

	/* The elements each one reached may be asked of. */
	bits = DOM_CHANGED_STYLE_SUBTREE;
	if ((engine->features & CASCADE_FEATURE_SIBLING) != 0U)
		bits |= DOM_CHANGED_STYLE_SIBLINGS;
	budget = CASCADE_HAS_BUDGET;

	/* Marks the elements each :has() that was reached may be asked of (their following siblings only when a + or ~ follows the anchor). */
	for (index = 0; index < engine->has_entry_count; index++) {
		if (!hit[index])
			continue;
		entry = engine->has_entries[index];
		error = cascade_has_mark(engine, entry, element, children, child_known ? child : NULL,
		    (entry->flags & CSS_HAS_ANCHOR_ALONE) != 0U ? bits & ~DOM_CHANGED_STYLE_SIBLINGS : bits, &budget);
		if (error != 0)
			return error;
	}
	return 0;
}

/*
 * Tells whether a changed state of an element (states, DOM_USER_*) can change what the arguments of a :has() match: a compound
 * that names one of them, at any depth, that the element can match (for the last compound of an argument of an :is() or :not(),
 * the compound around it, outer, too).  The arguments of another pseudo-class (:nth-child(of S)) are about another element.
 */
static int
cascade_has_user_may(
	struct css_engine *engine,
	const struct dom_element *element,
	const struct css_selector *selectors,
	size_t count,
	const struct css_compound *outer,
	unsigned states)
{
	const struct css_compound *compound;
	const struct css_compound *around;
	const struct css_simple *simple;
	unsigned state;
	size_t selector;
	size_t index;
	size_t at;
	int reads;
	int may;

	/* Each compound of each argument. */
	for (selector = 0; selector < count; selector++) {
		for (index = 0; index < selectors[selector].count; index++) {
			compound = &selectors[selector].compounds[index];

			/* The states it names itself, and those its arguments name. */
			reads = 0;
			for (at = 0; at < compound->count; at++) {
				simple = &compound->simples[at];
				state = 0U;
				around = NULL;
				if (simple->kind == CSS_SIMPLE_PSEUDO_CLASS) {
					state = css_index_user_state(simple->pseudo);
					if (simple->pseudo == CSS_PSEUDO_IS || simple->pseudo == CSS_PSEUDO_NOT)
						around = compound;
				}
				if ((state & states) != 0U)
					reads = 1;

				/* An argument that reads one of them of an element this one can be. */
				if (simple->argument_count != 0) {
					may = cascade_has_user_may(engine, element, simple->arguments, simple->argument_count, around, states);
					if (may)
						return 1;
				}
			}

			/* A compound that names none of them asks nothing of the change. */
			if (!reads)
				continue;

			/* The element can be the one this compound reads it of (the last one with the compound around it). */
			may = cascade_name_may_match(engine, element, compound, 1, NULL, 0);
			if (may && outer != NULL && index + 1U == selectors[selector].count)
				may = cascade_name_may_match(engine, element, outer, 1, NULL, 0);
			if (may)
				return 1;
		}
	}
	return 0;
}

/* Finds the style table's slot of an element: the one holding it, or the empty one where it goes. */
static struct cascade_cached *
cascade_style_slot(
	struct css_engine *engine,
	const struct dom_element *element)
{
	struct cascade_cached *slot;
	size_t index;

	/* Probes linearly from the element's address. */
	index = cascade_style_home(engine, element);
	for (;;) {
		slot = &engine->style_table[index];
		if (slot->element == NULL || slot->element == element)
			return slot;

		/* The next slot of the probe. */
		index = (index + 1U) & (engine->style_capacity - 1U);
	}
}

/* Keeps a copy of an element's computed style in the engine, and whether it met a query container; running out of memory only leaves it out. */
static void
cascade_style_keep(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_style *style,
	int contained,
	int takes)
{
	struct cascade_cached *slot;
	struct css_style *copy;
	int error;

	/* Grows the table when adding would fill more than half of it. */
	if ((engine->style_count + 1U) * 2U > engine->style_capacity) {
		error = cascade_style_grow(engine);
		if (error != 0) {
			engine->restyle_whole = 1;
			return;
		}
	}

	/* The copy. */
	copy = malloc(sizeof(*copy));
	if (copy == NULL) {
		engine->restyle_whole = 1;
		return;
	}
	*copy = *style;

	/* Its slot (an element kept already keeps its first copy). */
	slot = cascade_style_slot(engine, element);
	if (slot->element != NULL) {
		free(copy);
		return;
	}

	/* The element's entry. */
	slot->element = element;
	slot->style = copy;
	slot->contained = contained;
	slot->takes = takes;
	slot->pseudo_takes = CASCADE_PSEUDO_UNKNOWN;
	slot->stale = 0;
	slot->ticked = 0;
	slot->share_token = 0;
	slot->share_epoch = 0;
	engine->style_count++;
	wb_stats_memory_add(WB_MEMORY_STYLE, (int64_t)sizeof(*copy));
}

/* Doubles the style table and moves every entry. */
static int
cascade_style_grow(
	struct css_engine *engine)
{
	struct cascade_cached *old;
	struct cascade_cached *slot;
	size_t old_capacity;
	size_t index;

	/* Takes the larger, empty table. */
	old = engine->style_table;
	old_capacity = engine->style_capacity;
	engine->style_capacity = old_capacity * 2U;
	if (engine->style_capacity < 256U)
		engine->style_capacity = 256U;
	engine->style_table = calloc(engine->style_capacity, sizeof(*engine->style_table));
	if (engine->style_table == NULL) {
		engine->style_table = old;
		engine->style_capacity = old_capacity;
		return ENOMEM;
	}

	/* Moves the entries into the slots their elements probe to. */
	for (index = 0; index < old_capacity; index++) {
		if (old[index].element == NULL)
			continue;
		slot = cascade_style_slot(engine, old[index].element);
		*slot = old[index];
	}

	/* The old table is no longer needed. */
	free(old);

	/* Succeeded: the table has room. */
	return 0;
}

/* Forgets every style the engine kept (the table stays, empty). */
static void
cascade_style_forget(
	struct css_engine *engine)
{
	struct cascade_cached *fresh;
	size_t index;

	/* The styles the entries of the shared styles stand for, and the tokens, go with them. */
	engine->share_epoch++;

	/* Nothing is kept for any element: the walk that brings styles current visits them all. */
	engine->restyle_whole = 1;
	engine->svg_epoch++;

	/* The first time since the last layout, with someone told of the changes: the styles move aside, for what they change from. */
	if (engine->restyling != NULL && engine->before_table == NULL && engine->style_count != 0) {
		fresh = calloc(engine->style_capacity, sizeof(*fresh));
		if (fresh != NULL) {
			engine->before_table = engine->style_table;
			engine->before_capacity = engine->style_capacity;
			engine->style_table = fresh;
			engine->style_count = 0;
			return;
		}
	}

	/* Frees each copy and empties its slot. */
	for (index = 0; index < engine->style_capacity; index++) {
		if (engine->style_table[index].style != NULL)
			wb_stats_memory_add(WB_MEMORY_STYLE, -(int64_t)sizeof(struct css_style));
		free(engine->style_table[index].style);
		engine->style_table[index].element = NULL;
		engine->style_table[index].style = NULL;
	}

	/* No style is kept. */
	engine->style_count = 0;
}

/*
 * Finds the attributes the sheets' selectors read, when asked after a sheet came: a table of their atoms, and whether the
 * values of class and id are among them.  A sheet that cannot tell makes every attribute one the selectors may read, class
 * and id with the others.
 */
static void
cascade_share_names_build(
	struct css_engine *engine)
{
	const struct cascade_sheet *entry;
	const struct css_name_positions *positions;
	const struct vm_string *name;
	size_t sheet;
	size_t at;
	size_t total;
	size_t capacity;
	size_t slot;

	/* Starts from none, with an empty memo. */
	free(engine->share_names);
	engine->share_names = NULL;
	engine->share_name_capacity = 0;
	engine->share_names_all = 0;
	engine->share_class_value = 0;
	engine->share_id_value = 0;
	engine->share_names_valid = 1;
	if (engine->share_memo != NULL)
		memset(engine->share_memo, 0, (size_t)CASCADE_SHARE_MEMO * sizeof(*engine->share_memo));

	/* Counts what the sheets read. */
	total = 0;
	for (sheet = 0; sheet < engine->sheets.count; sheet++) {
		entry = wb_vector_at(&engine->sheets, sheet);
		positions = &entry->sheet->positions;
		if (!positions->valid) {
			engine->share_names_all = 1;
			engine->share_class_value = 1;
			engine->share_id_value = 1;
			return;
		}
		total += positions->state_start - positions->other_start;

		/* An attribute selector on class or id reads the whole value, not the words the keys hold. */
		for (at = 0; at < positions->other_start; at++) {
			if (positions->tests[at].kind == CSS_NAME_TEST_CLASS)
				engine->share_class_value = 1;
			if (positions->tests[at].kind == CSS_NAME_TEST_ID)
				engine->share_id_value = 1;
		}
	}
	if (total == 0)
		return;

	/* The table, a power of two with room to spare. */
	capacity = 16;
	while (capacity < total * 2U + 2U)
		capacity *= 2U;
	engine->share_names = calloc(capacity, sizeof(*engine->share_names));
	if (engine->share_names == NULL) {
		engine->share_names_all = 1;
		return;
	}
	engine->share_name_capacity = capacity;

	/* The names of the attribute selectors on other attributes, each once. */
	for (sheet = 0; sheet < engine->sheets.count; sheet++) {
		entry = wb_vector_at(&engine->sheets, sheet);
		positions = &entry->sheet->positions;
		for (at = positions->other_start; at < positions->state_start; at++) {
			name = positions->tests[at].simple->name;
			slot = (size_t)((((uintptr_t)name >> 3) * 2654435761UL) >> 4) & (capacity - 1U);
			while (engine->share_names[slot] != NULL && engine->share_names[slot] != name)
				slot = (slot + 1U) & (capacity - 1U);
			engine->share_names[slot] = name;
		}
	}
}

/* Tells whether the selectors of the sheets may read an attribute of an element of no namespace by its name. */
static int
cascade_share_named(
	struct css_engine *engine,
	const struct vm_string *name)
{
	struct vm_string *atom;
	size_t slot;

	/* What the sheets read is found once. */
	if (!engine->share_names_valid)
		cascade_share_names_build(engine);
	if (engine->share_names_all)
		return 1;
	if (engine->share_name_capacity == 0)
		return 0;

	/* The name as the sheets write it (folded to lower case); none of that name exists when no sheet wrote it. */
	if (cascade_folded_atom(engine, name, &atom) != 0)
		return 1;
	if (atom == NULL)
		return 0;

	/* Probes for its atom. */
	slot = (size_t)((((uintptr_t)atom >> 3) * 2654435761UL) >> 4) & (engine->share_name_capacity - 1U);
	while (engine->share_names[slot] != NULL) {
		if (engine->share_names[slot] == atom)
			return 1;
		slot = (slot + 1U) & (engine->share_name_capacity - 1U);
	}

	/* No selector reads it. */
	return 0;
}

/*
 * Tells whether the selectors of the sheets may read an attribute of no namespace by its name, as cascade_share_named does,
 * asking it once for each name met (an atom is never freed, so its address stands for it; another name by its characters).
 */
static int
cascade_share_read(
	struct css_engine *engine,
	struct vm_string *name)
{
	struct cascade_share_memo *place;
	size_t index;
	uint32_t hash;
	int named;

	/* The names are made again when a sheet comes, and the memo with them. */
	if (!engine->share_names_valid)
		cascade_share_names_build(engine);

	/* The memo, made with the table of shared styles (an engine that styles a few elements asks the names each time). */
	if (engine->share_memo == NULL) {
		if (engine->share_table == NULL)
			return cascade_share_named(engine, name);
		engine->share_memo = calloc(CASCADE_SHARE_MEMO, sizeof(*engine->share_memo));
		if (engine->share_memo == NULL)
			return cascade_share_named(engine, name);
	}

	/* An atom. */
	if ((name->flags & VM_STRING_ATOM) != 0U) {
		place = &engine->share_memo[((uintptr_t)name >> 4) & (CASCADE_SHARE_MEMO - 1U)];
		if (place->name == name)
			return place->named;
		named = cascade_share_named(engine, name);
		memset(place, 0, sizeof(*place));
		place->name = name;
		place->named = named;
		return named;
	}

	/* A name too long to keep is asked every time. */
	if (name->length == 0 || name->length > CASCADE_SHARE_NAME_UNITS)
		return cascade_share_named(engine, name);

	/* Another name, by its characters. */
	hash = vm_string_hash(name);
	place = &engine->share_memo[hash & (CASCADE_SHARE_MEMO - 1U)];
	if (place->name == NULL && place->length == name->length && place->hash == hash && vm_string_equal_units(name, place->units, place->length))
		return place->named;
	named = cascade_share_named(engine, name);
	memset(place, 0, sizeof(*place));
	place->hash = hash;
	place->length = name->length;
	for (index = 0; index < name->length; index++)
		place->units[index] = vm_string_at(name, index);
	place->named = named;
	return named;
}

/* Adds a word to a key; 0 when it is full. */
static int
cascade_share_put(
	struct cascade_share_key *key,
	uint64_t word)
{
	if (key->count == CASCADE_SHARE_KEY_WORDS)
		return 0;
	key->words[key->count] = word;
	key->count++;
	return 1;
}

/* Adds a string's length and its characters, four to a word, to a key, within what is left of the characters a key may hold (0: it does not fit). */
static int
cascade_share_put_string(
	struct cascade_share_key *key,
	const struct vm_string *string,
	size_t *room)
{
	uint64_t word;
	size_t index;
	size_t length;

	/* The length. */
	length = string->length;
	if (length > *room)
		return 0;
	*room -= length;
	if (!cascade_share_put(key, (uint64_t)length))
		return 0;

	/* The characters. */
	word = 0;
	for (index = 0; index < length; index++) {
		word |= (uint64_t)vm_string_at(string, index) << (16U * (index & 3U));
		if ((index & 3U) == 3U || index + 1U == length) {
			if (!cascade_share_put(key, word))
				return 0;
			word = 0;
		}
	}
	return 1;
}

/* Adds the value of an attribute that may be missing to a key: a word that no length is when there is none, else the string. */
static int
cascade_share_put_value(
	struct cascade_share_key *key,
	const struct dom_attribute *attribute,
	size_t *room)
{
	if (attribute == NULL)
		return cascade_share_put(key, UINT64_MAX);
	return cascade_share_put_string(key, attribute->value, room);
}

/* Adds an attribute's name to a key: an atom by its address (the low bit set), another name as a string. */
static int
cascade_share_put_name(
	struct cascade_share_key *key,
	const struct vm_string *name,
	size_t *room)
{
	if ((name->flags & VM_STRING_ATOM) != 0U)
		return cascade_share_put(key, (uint64_t)(uintptr_t)name | 1U);
	if (!cascade_share_put(key, (uint64_t)0))
		return 0;
	return cascade_share_put_string(key, name, room);
}

/*
 * Tells whether an attribute of an element may make one of its presentational hints (what cascade_presentational reads), by
 * its name: an HTML element's old attributes, an SVG element's presentation attributes (and an <svg>'s width and height), a
 * MathML element's dir.  Such an attribute is in the element's key, so the elements of one key make the same hints (one
 * whose value makes no declaration is in it too, which only parts keys).
 */
static int
cascade_share_hint_named(
	const struct dom_element *element,
	const struct dom_attribute *attribute)
{
	static const char *const names[] = { "width", "height", "cellspacing", "align", "valign", "bgcolor", "color", "clear", "nowrap" };
	static const char *const geometry[] = { "x", "y", "cx", "cy", "r", "rx", "ry" };
	size_t at;

	/* Only an attribute in no namespace makes a hint. */
	if (attribute->ns != DOM_NS_NONE)
		return 0;
	if (element->ns == DOM_NS_SVG) {
		/* The geometry attributes are hints too (by name only: a name no element maps only splits the key). */
		for (at = 0; at < sizeof(geometry) / sizeof(geometry[0]); at++) {
			if (vm_string_equal_ascii(attribute->name, geometry[at]))
				return 1;
		}
		return cascade_svg_hint_of(attribute->name) >= 0 || (element->tag == DOM_TAG_SVG &&
		    (vm_string_equal_ascii(attribute->name, "width") || vm_string_equal_ascii(attribute->name, "height")));
	}
	if (element->ns == DOM_NS_MATHML)
		return vm_string_equal_ascii(attribute->name, "dir");
	if (element->ns != DOM_NS_HTML)
		return 0;
	for (at = 0; at < sizeof(names) / sizeof(names[0]); at++) {
		if (vm_string_equal_ascii(attribute->name, names[at]))
			return 1;
	}
	return 0;
}

/*
 * Gives the declarations of an element's style attribute (none: no declarations) for its key: those the engine keeps for
 * the text, so that one text gives one set.  Fails (and the element is refused) when the engine does not keep its text,
 * and when the declarations name a URL that is resolved against the element's own base (cascade_collect).
 */
static int
cascade_share_inline(
	struct css_engine *engine,
	const struct dom_element *element,
	const struct css_declaration **declarations,
	size_t *count)
{
	struct dom_attribute *attribute;
	struct vm_string *source;
	struct wb_units units;
	int error;

	/* The text the cascade reads: the declarations' own source, else the attribute. */
	*declarations = NULL;
	*count = 0;
	source = element->inline_style_source;
	if (source == NULL) {
		attribute = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_style);
		if (attribute == NULL)
			return 0;
		source = attribute->value;
	}

	/* The declarations the engine keeps for it (an empty text gives none). */
	wb_units_init(&units);
	error = vm_string_append_units(source, &units);
	if (error == 0 && units.length != 0)
		error = cascade_hint_parse(engine, NULL, CASCADE_HINT_STYLE, units.data, units.length, declarations, count);
	wb_units_release(&units);
	if (error != 0) {
		*declarations = NULL;
		*count = 0;
		return error;
	}

	/* A URL of the element's own. */
	if ((engine->url_resolve != NULL || engine->element_url_resolve != NULL) && cascade_names_urls(*declarations, *count))
		return EINVAL;
	return 0;
}

/*
 * Makes the key of an element, and tells whether its style may be given to others and taken from others.  Only the engine's
 * own cascade of an element itself makes one.  An element whose parent is not an element (the root, the top of a shadow tree),
 * or that has no style table to be kept in, has none.  The parent stands in the key by its token when the engine has one for
 * it, else by its address (then only its own children match).  What is left out of the key is what the style of an element
 * of this key reads of the others: the places of elements, their states and what is below them (the selectors that read them
 * are asked again, cascade_share_find), and what is on the parent's style (compared).  Its style attribute is in the key
 * by the declarations it gives (cascade_share_inline).  The attributes that make its presentational hints are in the key
 * (cascade_share_hint_named), and so is whether its hint indents it as an option of a group of a list box, which is told
 * two elements above it.  An element whose style reads more than that is refused: its language, the state of a control,
 * a shadow tree it hosts.
 */
static void
cascade_share_begin(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_style *parent,
	struct cascade_share *share)
{
	const struct cascade_cached *slot;
	struct dom_element *above;
	struct dom_attribute *attribute;
	struct dom_attribute *classes;
	const struct css_declaration *declarations;
	struct vm_string *const *atoms;
	struct vm_string *id;
	struct vm_string *type;
	uint64_t hash;
	size_t room;
	size_t declaration_count;
	size_t count;
	size_t index;
	size_t named;
	int ok;
	int error;

	/* Nothing is known yet. */
	share->active = 0;
	share->refused = 0;
	share->overflow = 0;
	share->epoch = engine->share_epoch;
	share->token = 0;
	share->key.count = 0;
	share->replay_count = 0;

	/* Only an element with a parent that is an element, whose style the engine can keep, in a cascade of its own. */
	if (parent == NULL || engine->style_capacity == 0 || cascade_animation_suppressed || engine->work.ahead)
		return;
	if (engine->work.copy_root != NULL || engine->work.pseudo_wanted != CSS_PSEUDO_ELEMENT_NONE)
		return;
	if (element->node.parent == NULL || element->node.parent->type != DOM_ELEMENT)
		return;
	above = (struct dom_element *)element->node.parent;

	/* What the sheets read of the attributes, found again after a sheet came: the key depends on it. */
	if (!engine->share_names_valid)
		cascade_share_names_build(engine);

	/* Its style attribute, by the declarations it gives. */
	if (cascade_share_inline(engine, element, &declarations, &declaration_count) != 0)
		share->refused = 1;

	/* What its style reads that no key holds: a shadow tree, the state of a control, the animations a script gave it. */
	if (element->shadow_root != NULL || element->control != NULL || element->animation_scripted)
		share->refused = 1;
	if (element->ns == DOM_NS_HTML && (element->tag == DOM_TAG_INPUT || element->tag == DOM_TAG_TEXTAREA || element->tag == DOM_TAG_SELECT ||
	    element->tag == DOM_TAG_BUTTON))
		share->refused = 1;

	/* Its own language. */
	if (!share->refused && cascade_language_declared(element) != NULL)
		share->refused = 1;

	/* Its direction follows its text, which no key holds. */
	if (!share->refused && cascade_dir_state(element) == CASCADE_DIR_AUTO)
		share->refused = 1;

	/*
	 * A parent that shows another font size than the one it goes to: the element's size is measured from both (css_engine_commit
	 * takes the one it shows from the cascade's record, which a style kept to give does not hold).
	 */
	if (!share->refused && parent->font_size != parent->font_size_target)
		share->refused = 1;

	/*
	 * The parent: its token while it stands for something, else its address.  A host of a shadow tree is always told by its
	 * address: the sheets of its tree reach its children (::slotted()), and two hosts of one token have trees of their own.
	 */
	slot = cascade_style_slot(engine, above);
	if (above->shadow_root == NULL && slot->element == above && !slot->stale && slot->share_epoch == engine->share_epoch)
		ok = cascade_share_put(&share->key, slot->share_token);
	else
		ok = cascade_share_put(&share->key, (uint64_t)(uintptr_t)above | ((uint64_t)1 << 63));

	/* The namespace, the name and the id. */
	if (ok)
		ok = cascade_share_put(&share->key, (uint64_t)element->ns);
	if (ok)
		ok = cascade_share_put(&share->key, (uint64_t)(uintptr_t)element->local_name);
	if (ok && cascade_name_atoms(engine, element, &id, &type) != 0)
		ok = 0;
	if (ok)
		ok = cascade_share_put(&share->key, (uint64_t)(uintptr_t)id);

	/* Whether it is an option its hint indents below a group of a list box (what tells it is two elements above). */
	if (ok)
		ok = cascade_share_put(&share->key, (uint64_t)cascade_option_indented(element));

	/* The declarations of its style attribute, by their count and address (an empty set by its count alone: its address tells nothing). */
	if (ok)
		ok = cascade_share_put(&share->key, (uint64_t)declaration_count);
	if (ok)
		ok = cascade_share_put(&share->key, declaration_count != 0 ? (uint64_t)(uintptr_t)declarations : (uint64_t)0);

	/* The classes some sheet names (the words that are atoms). */
	count = 0;
	atoms = NULL;
	classes = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_class);
	if (ok && classes != NULL) {
		error = cascade_class_atoms(engine, classes->value, &atoms, &count);
		if (error != 0 || count > CASCADE_SHARE_CLASSES)
			ok = 0;
	}
	if (ok)
		ok = cascade_share_put(&share->key, (uint64_t)count);
	for (index = 0; ok && index < count; index++)
		ok = cascade_share_put(&share->key, (uint64_t)(uintptr_t)atoms[index]);

	/* The whole value of class and of id, each in its own place and told apart from none, when a selector reads it so. */
	room = CASCADE_SHARE_UNITS;
	if (ok && engine->share_class_value)
		ok = cascade_share_put_value(&share->key, classes, &room);
	if (ok && engine->share_id_value)
		ok = cascade_share_put_value(&share->key, dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_id), &room);

	/* The attributes the selectors read (class and id are in the key already) and those that make its presentational hints, by name and value. */
	named = 0;
	for (index = 0; ok && index < element->attribute_count; index++) {
		attribute = &element->attributes[index];
		if (attribute->ns == DOM_NS_NONE) {
			if (vm_string_equal(attribute->name, engine->atom_class) || vm_string_equal(attribute->name, engine->atom_id))
				continue;
			if (!cascade_share_read(engine, attribute->name) && !cascade_share_hint_named(element, attribute) &&
			    (element->ns != DOM_NS_HTML || !vm_string_equal_ascii(attribute->name, "inert")))
				continue;
		}
		if (named == CASCADE_SHARE_ATTRIBUTES) {
			ok = 0;
			break;
		}
		named++;
		ok = cascade_share_put(&share->key, (uint64_t)attribute->ns);
		if (ok)
			ok = cascade_share_put_name(&share->key, attribute->name, &room);
		if (ok)
			ok = cascade_share_put_string(&share->key, attribute->value, &room);
	}
	if (ok)
		ok = cascade_share_put(&share->key, (uint64_t)named);

	/* No key: the element stands for nothing. */
	if (!ok)
		return;

	/* The hash that finds its place in the table. */
	hash = 1469598103934665603ULL;
	for (index = 0; index < share->key.count; index++) {
		hash ^= share->key.words[index];
		hash *= 1099511628211ULL;
		hash ^= hash >> 29;
	}
	share->key.hash = hash;
	share->active = 1;
}

/* Gives the set of the table a key belongs to. */
static struct cascade_share_entry *
cascade_share_set(
	struct css_engine *engine,
	const struct cascade_share *share)
{
	return &engine->share_table[(size_t)((share->key.hash >> 17) % CASCADE_SHARE_SETS) * CASCADE_SHARE_WAYS];
}

/* Tells whether an entry has the key of a computation. */
static int
cascade_share_same_key(
	const struct cascade_share_entry *entry,
	const struct cascade_share *share)
{
	if (entry->epoch != share->epoch)
		return 0;
	if (entry->key.hash != share->key.hash || entry->key.count != share->key.count)
		return 0;
	return memcmp(entry->key.words, share->key.words, share->key.count * sizeof(share->key.words[0])) == 0;
}

/* Asks the selectors an entry's style was made with, for an element, and tells whether each answers as it did then. */
static int
cascade_share_replayed(
	struct css_engine *engine,
	struct dom_element *element,
	const struct cascade_share_entry *entry)
{
	const struct cascade_sheet *sheets;
	const struct cascade_share_replay *item;
	struct dom_element *saved_root;
	uint32_t saved_rules;
	uint32_t before;
	uint32_t answer;
	uint32_t sheet;
	unsigned saved_taint;
	size_t at;
	int saved_seen;
	int saved_looked;
	int in_sheet;
	int holds;

	/* What the cascade is in the middle of is put back after. */
	saved_root = engine->work.scope_root;
	saved_seen = engine->work.pseudo_seen;
	saved_rules = engine->work.pseudo_rules_seen;
	saved_looked = engine->work.visited_looked;
	saved_taint = engine->work.share_taint;
	engine->work.scope_root = NULL;
	engine->work.pseudo_seen = 0;
	engine->work.pseudo_rules_seen = 0U;
	engine->work.share_taint = 0U;

	/* Each selector, in the sheet it was met in, as the cascade asks it. */
	sheets = engine->sheets.items;
	holds = 1;
	in_sheet = 0;
	sheet = 0;
	for (at = 0; holds && at < entry->replay_count; at++) {
		item = &entry->replay[at];
		if (!in_sheet || item->sheet != sheet) {
			if (in_sheet)
				cascade_sheet_leave(engine);
			sheet = item->sheet;
			cascade_sheet_enter(engine, &sheets[sheet]);
			in_sheet = 1;
		}
		before = engine->work.pseudo_rules_seen;
		answer = 0U;
		if (cascade_candidate_matches(engine, element, item->selector))
			answer |= CASCADE_SHARE_MATCHED;
		if (engine->work.pseudo_rules_seen != before)
			answer |= CASCADE_SHARE_PSEUDO;
		if (answer != item->answer)
			holds = 0;
	}
	if (in_sheet)
		cascade_sheet_leave(engine);

	/* Nothing may have made the style the element's own. */
	if (engine->work.share_taint != 0U)
		holds = 0;

	/* Puts back. */
	engine->work.scope_root = saved_root;
	engine->work.pseudo_seen = saved_seen;
	engine->work.pseudo_rules_seen = saved_rules;
	engine->work.visited_looked = saved_looked;
	engine->work.share_taint = saved_taint;
	return holds;
}

/*
 * Gives an element the style of one of its key whose parent had the style its parent has and whose selectors that read more
 * than the key answer as they do for it; tells whether it did.  Then style is the style the cascade gives, but for the
 * transitions, and record what the cascade would have left for the commit.
 */
static int
cascade_share_find(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_style *parent,
	struct cascade_share *share,
	struct css_style *style,
	struct css_cascade_record *record)
{
	struct cascade_share_entry *set;
	struct cascade_share_entry *entry;
	size_t way;

	/* An element that has no key, or whose style is its own, takes none. */
	if (!share->active || share->refused || engine->share_table == NULL)
		return 0;

	/* The entries of its set that have its key and a style. */
	set = cascade_share_set(engine, share);
	for (way = 0; way < CASCADE_SHARE_WAYS; way++) {
		entry = &set[way];
		if (!entry->has_style || !cascade_share_same_key(entry, share))
			continue;

		/* The parent's style is the one it was made from. */
		if (memcmp(&entry->parent, parent, sizeof(*parent)) != 0)
			continue;

		/* The selectors that read more than the key answer as they did. */
		if (!cascade_share_replayed(engine, element, entry))
			continue;

		/* The style is the entry's (the container units and the like are not in it: none was met). */
		*style = entry->style;
		entry->stamp = ++engine->share_stamp;
		share->token = entry->token;
		engine->work.current = element;

		/* What the cascade leaves for the commit: no mark, no container; an element without a box forgets the position option that last fit. */
		cascade_record_start(record);
		record->takes = entry->takes;
		if (style->display == CSS_DISPLAY_NONE)
			record->anchor_clear = 1;
		return 1;
	}

	/* None. */
	return 0;
}

/* Tells whether an entry of the table of tokens has the key of a computation. */
static int
cascade_share_token_same(
	const struct cascade_share_token *entry,
	const struct cascade_share *share)
{
	if (entry->epoch != share->epoch)
		return 0;
	if (entry->key.hash != share->key.hash || entry->key.count != share->key.count)
		return 0;
	return memcmp(entry->key.words, share->key.words, share->key.count * sizeof(share->key.words[0])) == 0;
}

/*
 * Keeps the style the cascade gave an element for the others of its key (when nothing it met makes it the element's own), and
 * finds the token its key stands for (a new one when no entry has the key).  taint tells what the cascade met that keeps the
 * style to itself, looked whether it looked at a link's state, contained whether it met a query container, takes whether an
 * explicit inherit took a value of the parent's (css_cascade_record).  An engine makes its tables only once it computed CASCADE_SHARE_WARMUP styles that could have been kept: till then each key stands for a
 * token of its own.
 */
static void
cascade_share_store(
	struct css_engine *engine,
	const struct css_style *parent,
	const struct css_style *style,
	struct cascade_share *share,
	unsigned taint,
	int looked,
	int contained,
	int takes)
{
	struct cascade_share_entry *set;
	struct cascade_share_entry *entry;
	struct cascade_share_entry *target;
	struct cascade_share_token *tokens;
	struct cascade_share_token *bare;
	struct cascade_share_token *place;
	size_t way;
	int eligible;

	/* An element without a key, or whose engine moved on while it was computed, stands for nothing. */
	if (!share->active)
		return;
	if (share->epoch != engine->share_epoch) {
		share->active = 0;
		return;
	}

	/* The tables, made when the engine has styled enough elements to want them. */
	if (engine->share_table == NULL) {
		if (engine->share_misses < CASCADE_SHARE_WARMUP) {
			engine->share_misses++;
			share->token = ++engine->share_tokens;
			return;
		}
		engine->share_table = calloc((size_t)CASCADE_SHARE_SETS * CASCADE_SHARE_WAYS, sizeof(*engine->share_table));
		engine->share_token_table = calloc((size_t)CASCADE_SHARE_SETS * CASCADE_SHARE_WAYS, sizeof(*engine->share_token_table));
		if (engine->share_table == NULL || engine->share_token_table == NULL) {
			free(engine->share_table);
			free(engine->share_token_table);
			engine->share_table = NULL;
			engine->share_token_table = NULL;
			share->active = 0;
			return;
		}
	}

	/* Whether the style is one others may be given: nothing it met reads more than the key says. */
	eligible = !share->refused && !share->overflow && taint == 0U && !looked && !contained &&
	    !css_style_animates(style) && parent->paint_color == parent->color;

	/* The token of the key: an entry's that has it, with a style or in the table of tokens, else a new one. */
	set = cascade_share_set(engine, share);
	tokens = &engine->share_token_table[(size_t)((share->key.hash >> 17) % CASCADE_SHARE_SETS) * CASCADE_SHARE_WAYS];
	share->token = 0;
	for (way = 0; share->token == 0 && way < CASCADE_SHARE_WAYS; way++) {
		if (set[way].has_style && cascade_share_same_key(&set[way], share))
			share->token = set[way].token;
	}
	bare = NULL;
	for (way = 0; bare == NULL && way < CASCADE_SHARE_WAYS; way++) {
		if (cascade_share_token_same(&tokens[way], share))
			bare = &tokens[way];
	}
	if (share->token == 0 && bare != NULL)
		share->token = bare->token;

	/* A key that only stands for a token: kept in the table of tokens (in a place of another epoch, else the one used least lately). */
	if (!eligible) {
		if (share->token != 0) {
			if (bare != NULL)
				bare->stamp = ++engine->share_stamp;
			return;
		}
		share->token = ++engine->share_tokens;
		place = NULL;
		for (way = 0; way < CASCADE_SHARE_WAYS; way++) {
			if (tokens[way].epoch != share->epoch) {
				place = &tokens[way];
				break;
			}
			if (place == NULL || tokens[way].stamp < place->stamp)
				place = &tokens[way];
		}
		place->epoch = share->epoch;
		place->token = share->token;
		place->stamp = ++engine->share_stamp;
		place->key.hash = share->key.hash;
		place->key.count = share->key.count;
		memcpy(place->key.words, share->key.words, share->key.count * sizeof(share->key.words[0]));
		return;
	}
	if (share->token == 0)
		share->token = ++engine->share_tokens;

	/* The place of the style: an entry of another epoch, else the one used least lately. */
	target = NULL;
	for (way = 0; way < CASCADE_SHARE_WAYS; way++) {
		entry = &set[way];
		if (entry->epoch != share->epoch || !entry->has_style) {
			target = entry;
			break;
		}
		if (target == NULL || entry->stamp < target->stamp)
			target = entry;
	}

	/* The key, the token, the style, the parent's it was made from and the selectors to ask again. */
	target->epoch = share->epoch;
	target->token = share->token;
	target->stamp = ++engine->share_stamp;
	target->has_style = 1;
	target->key.hash = share->key.hash;
	target->key.count = share->key.count;
	memcpy(target->key.words, share->key.words, share->key.count * sizeof(share->key.words[0]));
	target->parent = *parent;
	target->style = *style;
	target->takes = takes;
	target->replay_count = share->replay_count;
	memcpy(target->replay, share->replay, share->replay_count * sizeof(share->replay[0]));
}

/* Keeps what an element's key stood for with the style the engine keeps for it, for the keys of the elements below it. */
static void
cascade_share_finish(
	struct css_engine *engine,
	struct dom_element *element,
	const struct cascade_share *share)
{
	struct cascade_cached *slot;

	/* Nothing is kept without a table, or while the animations' values are left out. */
	if (engine->style_capacity == 0 || cascade_animation_suppressed)
		return;
	slot = cascade_style_slot(engine, element);
	if (slot->element != element)
		return;

	/* The token, while it stands for what it did; else nothing. */
	if (share->active && share->token != 0 && share->epoch == engine->share_epoch) {
		slot->share_token = share->token;
		slot->share_epoch = share->epoch;
	} else {
		slot->share_epoch = 0;
	}
}

/*
 * Tells whether a change of the document may change what a key holds, which the tokens and the entries made before stand for:
 * the class, the id or an attribute the selectors read (any attribute of an element that is not an HTML one), a shadow tree,
 * the sheets, the target.  Where the elements stand, their text and their states are asked again of each element that is
 * given a style.
 */
static int
cascade_share_change_reaches(
	struct css_engine *engine,
	const struct dom_element *element,
	int kind,
	const struct vm_string *attribute)
{
	/* What the selectors read of an element and what is around it, not of its attributes, is not in a key. */
	if (kind != DOM_CHANGE_ATTRIBUTE)
		return kind == DOM_CHANGE_SHADOW || kind == DOM_CHANGE_DOCUMENT || kind == DOM_CHANGE_SHEETS;

	/* An attribute not told, or of an element that is not an HTML one (its attributes may have a namespace the name does not tell). */
	if (attribute == NULL || element->ns != DOM_NS_HTML)
		return 1;

	/* The class and the id are in a key; so are the attributes the selectors read (the string's hash is a cache, which asking changes). */
	if (vm_string_equal(attribute, engine->atom_class) || vm_string_equal(attribute, engine->atom_id))
		return 1;
	return cascade_share_read(engine, (struct vm_string *)attribute);
}

/* Notes a selector that read more than the key while an element's style is computed, with its answer. */
static void
cascade_share_note(
	struct css_engine *engine,
	uint32_t sheet,
	const struct css_selector *selector,
	int matched,
	int pseudo)
{
	struct cascade_share *share;
	struct cascade_share_replay *item;

	/* Only so many are kept: with more the style is not shared. */
	share = engine->work.share_rec;
	if (share->replay_count == CASCADE_SHARE_REPLAY) {
		share->overflow = 1;
		return;
	}
	item = &share->replay[share->replay_count];
	share->replay_count++;
	item->selector = selector;
	item->sheet = sheet;
	item->answer = 0U;
	if (matched)
		item->answer |= CASCADE_SHARE_MATCHED;
	if (pseudo)
		item->answer |= CASCADE_SHARE_PSEUDO;
}

/*
 * Tells whether type and attribute selectors match an element's name and
 * its attributes' names without ASCII case: an SVG or other foreign element
 * of an HTML document keeps their case (linearGradient, viewBox), while the
 * selectors' names are folded to lower case.
 */
static int
cascade_type_folds(
	const struct dom_element *element)
{
	/* HTML elements have lower case names; an XML document's names keep their case. */
	return element->ns != DOM_NS_HTML && element->node.document != NULL && element->node.document->content == DOM_CONTENT_HTML;
}

/*
 * Tells whether type and attribute selectors match an element's name and its
 * attributes' names with case, as the selectors write them: the element is
 * in an XML document (an XHTML one included).
 */
static int
cascade_names_exact(
	const struct dom_element *element)
{
	/* Only an HTML document folds the selectors' names. */
	return element->node.document != NULL && element->node.document->content != DOM_CONTENT_HTML;
}

/* Tells whether an element's name folded to ASCII lower case is a (lower case) selector name. */
static int
cascade_name_folded(
	const struct vm_string *local_name,
	const struct vm_string *name)
{
	size_t position;
	uint16_t unit;

	/* Names of different lengths never match. */
	if (local_name == NULL || name == NULL || local_name->length != name->length)
		return 0;

	/* Compares unit by unit, folding the element's ASCII upper case. */
	for (position = 0; position < name->length; position++) {
		unit = vm_string_at(local_name, position);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + 0x20U);
		if (unit != vm_string_at(name, position))
			return 0;
	}

	/* Every unit matched. */
	return 1;
}

/*
 * Tells whether an attribute selector matches an element whose attribute
 * names keep their case (cascade_type_folds): an attribute of no namespace
 * (of any with *|) whose name folded to ASCII lower case is the selector's has a value that
 * matches (two names that differ only in case are both tried).
 */
static int
cascade_attribute_folded(
	const struct dom_element *element,
	const struct css_simple *simple)
{
	const struct dom_attribute *attribute;
	size_t index;
	int same;

	/* Each attribute of no namespace (of any with *|) with the name in any case. */
	for (index = 0; index < element->attribute_count; index++) {
		attribute = &element->attributes[index];
		if (attribute->ns != DOM_NS_NONE && !simple->any_namespace)
			continue;
		same = attribute->name == simple->name || cascade_name_folded(attribute->name, simple->name);
		if (!same)
			continue;

		/* A foreign element's values keep their case unless the i flag says otherwise. */
		if (cascade_attribute_matches(attribute->value, simple, simple->case_insensitive, 0))
			return 1;
	}

	/* No attribute matches. */
	return 0;
}

/*
 * Tells whether an attribute selector with *| matches an element whose
 * attribute names are compared as they are: an attribute of any namespace
 * with the name has a value that matches.
 */
static int
cascade_attribute_any(
	const struct dom_element *element,
	const struct css_simple *simple)
{
	const struct dom_attribute *attribute;
	const struct vm_string *name;
	size_t index;
	int html_type;
	int insensitive;

	/* An XML document's attribute names match the selector's name as written. */
	name = simple->name;
	if (cascade_names_exact(element) && simple->exact != NULL)
		name = simple->exact;

	/* Each attribute with the name, whatever its namespace. */
	for (index = 0; index < element->attribute_count; index++) {
		attribute = &element->attributes[index];
		if (attribute->name != name)
			continue;

		/* An HTML type of no namespace matches without case unless an explicit s flag overrides the host language. */
		html_type = attribute->ns == DOM_NS_NONE && element->ns == DOM_NS_HTML &&
		    element->node.document->content == DOM_CONTENT_HTML && vm_string_equal_ascii(simple->name, "type");
		insensitive = simple->case_insensitive;
		if (!simple->case_sensitive && html_type)
			insensitive = 1;
		if (cascade_attribute_matches(attribute->value, simple, insensitive, html_type))
			return 1;
	}

	/* No attribute matches. */
	return 0;
}

/* Tells whether a whitespace-separated list holds a word. */
static int
cascade_has_class(
	const struct vm_string *classes,
	const struct vm_string *name)
{
	const unsigned char *text;
	const unsigned char *word;
	size_t start;
	size_t end;
	size_t index;
	uint16_t unit;
	uint16_t wanted;

	/* A list shorter than the word cannot hold it. */
	if (name->length == 0 || classes->length < name->length)
		return 0;

	/* Both narrow (the usual case): walks the bytes and compares a word of the same length at once. */
	if (((classes->flags | name->flags) & VM_STRING_WIDE) == 0) {
		text = vm_string_latin1(classes);
		word = vm_string_latin1(name);
		start = 0;
		while (start < classes->length) {
			/* Skips whitespace. */
			if (cascade_has_space(text[start])) {
				start++;
				continue;
			}

			/* Finds the end of the word. */
			end = start + 1;
			while (end < classes->length && !cascade_has_space(text[end]))
				end++;

			/* A word of the same length and bytes is the class. */
			if (end - start == name->length && memcmp(text + start, word, name->length) == 0)
				return 1;
			start = end;
		}

		/* The word is not in the list. */
		return 0;
	}

	/* Walks the words. */
	start = 0;
	while (start < classes->length) {
		/* Skips whitespace, then finds the word's end. */
		unit = vm_string_at(classes, start);
		if (unit == ' ' || unit == '\t' || unit == '\n' || unit == '\f' || unit == '\r') {
			start++;
			continue;
		}

		/* Finds the end of the word. */
		end = start;
		while (end < classes->length) {
			unit = vm_string_at(classes, end);
			if (unit == ' ' || unit == '\t' || unit == '\n' || unit == '\f' || unit == '\r')
				break;
			end++;
		}

		/* A word of the same length and units is the class. */
		if (end - start == name->length) {
			for (index = 0; index < name->length; index++) {
				unit = vm_string_at(classes, start + index);
				wanted = vm_string_at(name, index);
				if (unit != wanted)
					break;
			}

			/* The whole word matched. */
			if (index == name->length)
				return 1;
		}

		/* On to the next word. */
		start = end;
	}

	/* The word is not in the list. */
	return 0;
}

/* Finds an element's parent element, or NULL. */
static struct dom_element *
cascade_parent_element(
	struct dom_element *element)
{
	/* Only an element parent counts. */
	if (element->node.parent == NULL || element->node.parent->type != DOM_ELEMENT)
		return NULL;

	/* Reports the parent. */
	return (struct dom_element *)element->node.parent;
}

/*
 * Finds the element a selector's combinator reaches from an element: its parent, and for an element at
 * the top of the sheet's own shadow tree the host (which only :host and :scope match).
 */
static struct dom_element *
cascade_selector_parent(
	const struct css_engine *engine,
	struct dom_element *element)
{
	struct dom_node *parent;

	parent = element->node.parent;
	if (parent == NULL || element == engine->work.copy_root)
		return NULL;
	if (parent->type == DOM_ELEMENT)
		return (struct dom_element *)parent;
	if (!engine->work.scope_any && engine->work.sheet_scope != NULL && parent == engine->work.sheet_scope)
		return dom_shadow_host(parent);
	return NULL;
}

/* Reports the shadow root an element is in, or NULL for any other tree. */
static struct dom_node *
cascade_tree_scope(
	const struct dom_element *element)
{
	struct dom_node *root;

	root = dom_tree_root(&element->node);
	if (dom_shadow_of(root) != NULL)
		return root;
	return NULL;
}

/* A word of an attribute (a part name), at most 63 UTF-16 units. */
struct cascade_word {
	uint16_t units[64];
	size_t length;
};

/* Splits an attribute's words (ASCII whitespace or comma separated) into at most `max` words. */
static size_t
cascade_words(
	const struct vm_string *value,
	struct cascade_word *words,
	size_t max)
{
	size_t count;
	size_t at;
	size_t length;
	uint16_t unit;

	count = 0;
	at = 0;
	length = value->length;
	while (at < length && count < max) {
		/* Skips the separators. */
		unit = vm_string_at(value, at);
		if (unit == ' ' || unit == '\t' || unit == '\n' || unit == '\r' || unit == '\f' || unit == ',') {
			at++;
			continue;
		}

		/* One word. */
		words[count].length = 0;
		while (at < length) {
			unit = vm_string_at(value, at);
			if (unit == ' ' || unit == '\t' || unit == '\n' || unit == '\r' || unit == '\f' || unit == ',')
				break;
			if (words[count].length < 64U)
				words[count].units[words[count].length++] = unit;
			at++;
		}
		count++;
	}
	return count;
}

/* Finds the host an element's part names reach in the sheet's tree, or NULL when the element is not those parts there. */
static struct dom_element *
cascade_part_host(
	struct css_engine *engine,
	struct dom_element *element,
	const struct vm_string *requested)
{
	struct cascade_word wanted[8];
	struct cascade_word visible[16];
	struct cascade_word mapped[16];
	struct cascade_word entries[16];
	const struct dom_attribute *attribute;
	struct dom_element *current;
	struct dom_element *host;
	size_t wanted_count;
	size_t visible_count;
	size_t mapped_count;
	size_t entry_count;
	size_t index;
	size_t other;
	size_t colon;
	size_t depth;
	int found;

	wanted_count = cascade_words(requested, wanted, 8);
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_part);
	if (attribute == NULL)
		return NULL;
	visible_count = cascade_words(attribute->value, visible, 16);
	current = element;
	for (depth = 0; depth < 8; depth++) {
		host = dom_shadow_host(dom_tree_root(&current->node));
		if (host == NULL)
			return NULL;

		/* The host is in the sheet's tree: the names must all be among the visible ones. */
		if (engine->work.scope_any || cascade_tree_scope(host) == engine->work.sheet_scope) {
			for (index = 0; index < wanted_count; index++) {
				found = 0;
				for (other = 0; other < visible_count; other++) {
					if (visible[other].length == wanted[index].length &&
					    memcmp(visible[other].units, wanted[index].units, wanted[index].length * sizeof(uint16_t)) == 0)
						found = 1;
				}
				if (!found)
					return NULL;
			}
			return host;
		}

		/* Otherwise the host exports some of them under its own names (name, or name:alias). */
		attribute = dom_element_find_attribute(host, DOM_NS_NONE, engine->atom_exportparts);
		if (attribute == NULL)
			return NULL;
		entry_count = cascade_words(attribute->value, entries, 16);
		mapped_count = 0;
		for (index = 0; index < entry_count; index++) {
			struct cascade_word inner;
			struct cascade_word outer;

			inner = entries[index];
			outer = entries[index];
			for (colon = 0; colon < entries[index].length; colon++) {
				if (entries[index].units[colon] == ':') {
					inner.length = colon;
					outer.length = entries[index].length - colon - 1U;
					memmove(outer.units, entries[index].units + colon + 1U, outer.length * sizeof(uint16_t));
					break;
				}
			}
			if (inner.length == 0 || outer.length == 0)
				continue;
			for (other = 0; other < visible_count; other++) {
				if (visible[other].length == inner.length &&
				    memcmp(visible[other].units, inner.units, inner.length * sizeof(uint16_t)) == 0 && mapped_count < 16U)
					mapped[mapped_count++] = outer;
			}
		}
		memcpy(visible, mapped, mapped_count * sizeof(visible[0]));
		visible_count = mapped_count;
		current = host;
	}
	return NULL;
}

/* Tells whether an element is the host :host, :host() or :host-context() stand for in the sheet's tree. */
static int
cascade_host_matches(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_simple *simple)
{
	const struct dom_element *saved;
	struct dom_element *current;
	struct dom_node *parent;
	int matches;

	/* Whether an element is a host is not in the key. */
	engine->work.share_touch++;
	if (engine->work.sheet_scope == NULL || dom_shadow_host(engine->work.sheet_scope) != element)
		return 0;
	if (simple->pseudo == CSS_PSEUDO_HOST)
		return 1;

	/* The argument is matched against the host (or, for :host-context(), against it and its ancestors, across shadow trees). */
	saved = engine->work.scope_bypass;
	matches = 0;
	current = element;
	while (current != NULL && !matches) {
		engine->work.scope_bypass = current;
		matches = cascade_any_matches(engine, current, simple);
		if (simple->pseudo == CSS_PSEUDO_HOST_FN)
			break;
		parent = current->node.parent;
		current = NULL;
		if (parent != NULL && parent->type == DOM_ELEMENT)
			current = (struct dom_element *)parent;
		else if (parent != NULL && dom_shadow_host(parent) != NULL)
			current = dom_shadow_host(parent);
	}
	engine->work.scope_bypass = saved;
	return matches;
}

/*
 * Matches a compound with ::part() or ::slotted(): the element is the subject of the pseudo-element, and
 * the simple selectors before it (and the selector's compounds before them) are about the host or slot.
 */
static int
cascade_shadow_matches(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_selector *selector,
	size_t index,
	struct dom_element *anchor,
	size_t part)
{
	const struct css_compound *compound;
	const struct css_simple *simple;
	struct css_compound copy[16];
	struct css_selector sub;
	const struct dom_element *saved;
	struct dom_node *saved_scope;
	struct dom_element *host;
	size_t at;
	size_t item;
	int matches;

	/* The host and the slot of an element are not in the key. */
	engine->work.share_touch++;

	/* The simple selectors after the pseudo-element are about the subject itself. */
	compound = &selector->compounds[index];
	simple = &compound->simples[part];
	saved = engine->work.scope_bypass;
	engine->work.scope_bypass = element;
	matches = 1;
	for (at = part + 1U; at < compound->count && matches; at++)
		matches = cascade_simple_matches(engine, element, &compound->simples[at]);
	engine->work.scope_bypass = saved;
	if (!matches || index >= 16U)
		return 0;

	/* The host the part belongs to, or the slot the element is assigned to. */
	if (simple->kind == CSS_SIMPLE_PART) {
		host = cascade_part_host(engine, element, simple->value);
	} else {
		host = dom_slot_of(&element->node);
		if (host != NULL && !engine->work.scope_any && cascade_tree_scope(host) != engine->work.sheet_scope)
			host = NULL;
		saved_scope = engine->work.sheet_scope;
		for (item = 0; host != NULL && item < simple->argument_count; item++) {
			engine->work.sheet_scope = cascade_tree_scope(element);
			matches = cascade_selector_matches(engine, element, &simple->arguments[item], simple->arguments[item].count - 1U, NULL);
			engine->work.sheet_scope = saved_scope;
			if (matches)
				break;
		}
		if (simple->argument_count != 0 && item == simple->argument_count)
			host = NULL;
	}
	if (host == NULL)
		return 0;

	/* The rest of the selector is matched with the compound cut at the pseudo-element, from the host or slot. */
	memcpy(copy, selector->compounds, (index + 1U) * sizeof(copy[0]));
	copy[index].count = part;
	sub.compounds = copy;
	sub.count = index + 1U;
	sub.specificity = selector->specificity;
	return cascade_selector_matches(engine, host, &sub, index, anchor);
}

/* Records on an element what a selector asked of its place among its siblings (DOM_NODE_PLACE_*), or that it asked a :has() of it (DOM_NODE_HAS_ASKED), or keeps it for cascade_selector_test. */
static void
cascade_children_note(
	struct css_engine *engine,
	struct dom_element *element,
	uint32_t flags)
{
	struct dom_node *parent;

	/* Nothing is recorded while matching as if every place were wanted, or for a script's query. */
	if (engine->work.optimistic || engine->work.children_quiet)
		return;
	if ((element->node.flags & flags) != flags)
		cascade_children_keep(engine, &element->node, flags);

	/* The parent it has now is told that its children must be looked through to the end. */
	parent = element->node.parent;
	if ((flags & (DOM_NODE_PLACE_PRECEDING | DOM_NODE_PLACE_TYPE_FIRST)) != 0U && parent != NULL && (parent->flags & DOM_NODE_PLACE_SCAN) == 0U)
		cascade_children_keep(engine, parent, DOM_NODE_PLACE_SCAN);
}

/* Records on a parent what a selector asked of its children as a whole (DOM_NODE_PLACE_OF), as cascade_children_note does. */
static void
cascade_children_note_parent(
	struct css_engine *engine,
	struct dom_node *parent,
	uint32_t flags)
{
	/* Nothing is recorded while matching as if every place were wanted, or for a script's query. */
	if (engine->work.optimistic || engine->work.children_quiet)
		return;
	if ((parent->flags & flags) != flags)
		cascade_children_keep(engine, parent, flags);
}

/* Sets flags on a node, or keeps them while a selector is tested (cascade_selector_test) unless the list is full. */
static void
cascade_children_keep(
	struct css_engine *engine,
	struct dom_node *node,
	uint32_t flags)
{
	if (engine->work.children_keeping && engine->work.children_kept_count < CASCADE_CHILDREN_KEPT) {
		engine->work.children_kept[engine->work.children_kept_count].node = node;
		engine->work.children_kept[engine->work.children_kept_count].flags = flags;
		engine->work.children_kept_count++;
		return;
	}
	cascade_node_flags(engine, node, flags);
}

/*
 * Tells what a + at a selector's compound index (and the combinators joined to it on its left) asks of the
 * element's place: the one element before it, the two before it, or any before it (a third +, or a ~).
 */
static uint32_t
cascade_adjacent_flags(
	const struct css_selector *selector,
	size_t index)
{
	size_t links;
	size_t at;
	int combinator;

	/* The + and ~ that join the compounds on the left, one after another. */
	links = 1;
	for (at = index; at > 0; at--) {
		combinator = selector->compounds[at - 1U].combinator;
		if (combinator == CSS_COMBINATOR_SUBSEQUENT)
			return DOM_NODE_PLACE_PRECEDING;
		if (combinator != CSS_COMBINATOR_NEXT)
			break;
		links++;
	}
	if (links > 2U)
		return DOM_NODE_PLACE_PRECEDING;
	return links == 1U ? DOM_NODE_PLACE_PREVIOUS : DOM_NODE_PLACE_PREVIOUS | DOM_NODE_PLACE_PREVIOUS2;
}

/* Finds the element sibling before an element, or NULL. */
static struct dom_element *
cascade_previous_element(
	struct dom_element *element)
{
	struct dom_node *node;

	/* Walks back over the text and comments. */
	for (node = element->node.previous; node != NULL; node = node->previous) {
		if (node->type == DOM_ELEMENT)
			return (struct dom_element *)node;
	}

	/* No element before it. */
	return NULL;
}

/* Finds the element sibling after an element, or NULL. */
static struct dom_element *
cascade_next_element(
	struct dom_element *element)
{
	struct dom_node *node;

	/* Walks forward over the text and comments. */
	for (node = element->node.next; node != NULL; node = node->next) {
		if (node->type == DOM_ELEMENT)
			return (struct dom_element *)node;
	}

	/* No element after it. */
	return NULL;
}

/*
 * Gives a logical property its physical one in a writing mode and a
 * direction: the logical sides of margins, paddings, insets and borders,
 * the logical sizes, and overflow-inline and overflow-block.  Block-start
 * is the top, the left (vertical-lr) or the right (vertical-rl); the
 * inline start is the left or the top, the right or the bottom for rtl.
 */
static int
cascade_margin_property(
	int property,
	int writing_mode,
	int direction,
	int sideways)
{
	static const int groups[][2] = {
		{ CSS_PROP_MARGIN_INLINE_START, CSS_PROP_MARGIN_TOP },
		{ CSS_PROP_PADDING_INLINE_START, CSS_PROP_PADDING_TOP },
		{ CSS_PROP_SCROLL_MARGIN_INLINE_START, CSS_PROP_SCROLL_MARGIN_TOP },
		{ CSS_PROP_SCROLL_PADDING_INLINE_START, CSS_PROP_SCROLL_PADDING_TOP },
		{ CSS_PROP_INSET_INLINE_START, CSS_PROP_TOP },
		{ CSS_PROP_BORDER_INLINE_START_WIDTH, CSS_PROP_BORDER_TOP_WIDTH },
		{ CSS_PROP_BORDER_INLINE_START_STYLE, CSS_PROP_BORDER_TOP_STYLE },
		{ CSS_PROP_BORDER_INLINE_START_COLOR, CSS_PROP_BORDER_TOP_COLOR }
	};
	size_t group;
	int vertical;
	int logical;
	int side;

	/* The axes. */
	vertical = writing_mode != CSS_WRITING_HORIZONTAL_TB;

	/* overflow-inline and overflow-block name the horizontal and vertical axes by the writing mode. */
	if (property == CSS_PROP_OVERFLOW_INLINE)
		return vertical ? CSS_PROP_OVERFLOW_Y : CSS_PROP_OVERFLOW_X;
	if (property == CSS_PROP_OVERFLOW_BLOCK)
		return vertical ? CSS_PROP_OVERFLOW_X : CSS_PROP_OVERFLOW_Y;

	/* The sizes: the inline size is the width when the lines are horizontal. */
	if (property == CSS_PROP_INLINE_SIZE)
		return vertical ? CSS_PROP_HEIGHT : CSS_PROP_WIDTH;
	if (property == CSS_PROP_BLOCK_SIZE)
		return vertical ? CSS_PROP_WIDTH : CSS_PROP_HEIGHT;
	if (property == CSS_PROP_MIN_INLINE_SIZE)
		return vertical ? CSS_PROP_MIN_HEIGHT : CSS_PROP_MIN_WIDTH;
	if (property == CSS_PROP_MAX_INLINE_SIZE)
		return vertical ? CSS_PROP_MAX_HEIGHT : CSS_PROP_MAX_WIDTH;
	if (property == CSS_PROP_MIN_BLOCK_SIZE)
		return vertical ? CSS_PROP_MIN_WIDTH : CSS_PROP_MIN_HEIGHT;
	if (property == CSS_PROP_MAX_BLOCK_SIZE)
		return vertical ? CSS_PROP_MAX_WIDTH : CSS_PROP_MAX_HEIGHT;
	if (property == CSS_PROP_CONTAIN_INTRINSIC_INLINE_SIZE)
		return vertical ? CSS_PROP_CONTAIN_INTRINSIC_HEIGHT : CSS_PROP_CONTAIN_INTRINSIC_WIDTH;
	if (property == CSS_PROP_CONTAIN_INTRINSIC_BLOCK_SIZE)
		return vertical ? CSS_PROP_CONTAIN_INTRINSIC_WIDTH : CSS_PROP_CONTAIN_INTRINSIC_HEIGHT;

	/* The flow-relative corner radii: the corner the block and inline sides name (the axes swap in a vertical mode). */
	if (property >= CSS_PROP_RADIUS_START_START_X && property <= CSS_PROP_RADIUS_END_START_Y) {
		int which;
		int block_side;
		int inline_side;
		int first;
		int second;
		int corner;

		which = (property - CSS_PROP_RADIUS_START_START_X) / 2;
		block_side = CSS_TOP;
		if (writing_mode == CSS_WRITING_VERTICAL_LR)
			block_side = CSS_LEFT;
		if (writing_mode == CSS_WRITING_VERTICAL_RL)
			block_side = CSS_RIGHT;
		inline_side = vertical ? CSS_TOP : CSS_LEFT;
		if ((direction == CSS_DIRECTION_RTL) != (vertical && sideways == 1))
			inline_side = vertical ? CSS_BOTTOM : CSS_RIGHT;

		/* start-start, start-end, end-end, end-start: the block side first, the inline side second. */
		first = which >= 2 ? (block_side + 2) % 4 : block_side;
		second = which == 1 || which == 2 ? (inline_side + 2) % 4 : inline_side;

		/* The corner is the one vertical side (top or bottom) with the one horizontal (left or right). */
		if (first == CSS_LEFT || first == CSS_RIGHT) {
			corner = first;
			first = second;
			second = corner;
		}
		if (first == CSS_TOP)
			corner = second == CSS_LEFT ? CSS_TOP_LEFT : CSS_TOP_RIGHT;
		else
			corner = second == CSS_LEFT ? CSS_BOTTOM_LEFT : CSS_BOTTOM_RIGHT;
		return CSS_PROP_RADIUS_TOP_LEFT_X + 2 * corner + (((property - CSS_PROP_RADIUS_START_START_X) % 2) ^ (vertical ? 1 : 0));
	}

	/* The logical sides: the group, then the physical side. */
	for (group = 0; group < sizeof(groups) / sizeof(groups[0]); group++) {
		if (property < groups[group][0] || property > groups[group][0] + 3)
			continue;
		logical = property - groups[group][0];

		/* Inline-start and inline-end. */
		if (logical == 0 || logical == 1) {
			side = vertical ? CSS_TOP : CSS_LEFT;
			if ((direction == CSS_DIRECTION_RTL) != (vertical && sideways == 1))
				side = vertical ? CSS_BOTTOM : CSS_RIGHT;
			if (logical == 1)
				side = (side + 2) % 4;
			return groups[group][1] + side;
		}

		/* Block-start and block-end. */
		side = CSS_TOP;
		if (writing_mode == CSS_WRITING_VERTICAL_LR)
			side = CSS_LEFT;
		if (writing_mode == CSS_WRITING_VERTICAL_RL)
			side = CSS_RIGHT;
		if (logical == 3)
			side = (side + 2) % 4;
		return groups[group][1] + side;
	}

	/* A physical property is itself. */
	return property;
}

/* A z-index: the nearest integer (a half goes toward positive infinity), held within an int. */
static int
cascade_z_index_round(double number)
{
	number = floor(number + 0.5);
	if (number >= (double)INT_MAX)
		return INT_MAX;
	if (number <= (double)INT_MIN)
		return INT_MIN;
	if (number != number)
		return 0;
	return (int)number;
}

/* A count of lines of orphans or widows: the nearest integer (a half going up), held within what the parser keeps (1 to 32767). */
static int
cascade_lines_round(double number)
{
	number = floor(number + 0.5);
	if (number != number || number < 1.0)
		return 1;
	if (number > 32767.0)
		return 32767;
	return (int)number;
}

/* A column-count of an integer: the nearest one (a half going up), held within 1 to 65535 as other browsers keep it. */
static int
cascade_column_count_round(double number)
{
	number = floor(number + 0.5);
	if (number != number || number < 1.0)
		return 1;
	if (number > 65535.0)
		return 65535;
	return (int)number;
}

/* Applies one declaration to the style being computed. */
static void
cascade_apply(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_style *parent,
	const struct css_declaration *declaration)
{
	const struct css_value *value;
	struct css_style initial;
	struct css_grid_place *place;
	struct css_length length;
	int property;
	int inherited;
	int side;
	int line;
	int span;
	struct vm_string *name;
	int parent_keyword;
	float parent_size;
	float root_line;

	/* The CSS-wide keywords. */
	value = &declaration->value;
	property = cascade_margin_property(declaration->property, style->writing_mode, style->direction, style->writing_sideways);

	/* An outline-style the declarations set, other than a revert or a revert-layer that nothing below answers, replaces the focus ring. */
	if (property == CSS_PROP_OUTLINE_STYLE && !(value->kind == CSS_VALUE_UNSET && value->keyword != 0))
		style->outline_style_declared = 1;

	if (value->kind == CSS_VALUE_INHERIT || value->kind == CSS_VALUE_UNSET) {
		/* Unset follows inheritance only for properties whose initial cascade inherits. */
		inherited = 0;
		if (property == CSS_PROP_COLOR ||
		    property == CSS_PROP_FILL ||
		    property == CSS_PROP_STROKE ||
		    property == CSS_PROP_FILL_OPACITY ||
		    property == CSS_PROP_STROKE_OPACITY ||
		    property == CSS_PROP_STROKE_WIDTH ||
		    property == CSS_PROP_STROKE_LINECAP ||
		    property == CSS_PROP_STROKE_LINEJOIN ||
		    property == CSS_PROP_STROKE_MITERLIMIT ||
		    property == CSS_PROP_FILL_RULE ||
		    property == CSS_PROP_TEXT_ANCHOR ||
		    property == CSS_PROP_DOMINANT_BASELINE ||
		    property == CSS_PROP_FONT_SIZE ||
		    property == CSS_PROP_FONT_WEIGHT ||
		    property == CSS_PROP_FONT_STYLE ||
		    property == CSS_PROP_FONT_FAMILY ||
		    property == CSS_PROP_LINE_HEIGHT ||
		    property == CSS_PROP_TEXT_ALIGN ||
		    property == CSS_PROP_TEXT_INDENT ||
		    property == CSS_PROP_LETTER_SPACING ||
		    property == CSS_PROP_WORD_SPACING ||
		    property == CSS_PROP_TAB_SIZE ||
		    property == CSS_PROP_WHITE_SPACE ||
		    property == CSS_PROP_TEXT_TRANSFORM ||
		    property == CSS_PROP_WORD_BREAK ||
		    property == CSS_PROP_OVERFLOW_WRAP ||
		    property == CSS_PROP_RUBY_POSITION ||
		    property == CSS_PROP_RUBY_ALIGN ||
		    property == CSS_PROP_RUBY_OVERHANG ||
		    property == CSS_PROP_TEXT_SHADOW ||
		    property == CSS_PROP_TEXT_FILL_COLOR ||
		    property == CSS_PROP_TEXT_STROKE_WIDTH ||
		    property == CSS_PROP_TEXT_STROKE_COLOR ||
		    property == CSS_PROP_ACCENT_COLOR ||
		    property == CSS_PROP_TEXT_DECORATION_SKIP_INK ||
		    property == CSS_PROP_TEXT_UNDERLINE_OFFSET ||
		    property == CSS_PROP_CURSOR ||
		    property == CSS_PROP_POINTER_EVENTS ||
		    property == CSS_PROP_IMAGE_RENDERING ||
		    property == CSS_PROP_COLOR_SCHEME ||
		    property == CSS_PROP_ORPHANS ||
		    property == CSS_PROP_WIDOWS ||
		    property == CSS_PROP_VISIBILITY ||
		    property == CSS_PROP_DIRECTION ||
		    property == CSS_PROP_WRITING_MODE ||
		    property == CSS_PROP_TEXT_ORIENTATION ||
		    property == CSS_PROP_BORDER_SPACING_X ||
		    property == CSS_PROP_BORDER_SPACING_Y ||
		    property == CSS_PROP_BORDER_COLLAPSE ||
		    property == CSS_PROP_CAPTION_SIDE ||
		    property == CSS_PROP_LIST_STYLE_TYPE ||
		    property == CSS_PROP_QUOTES ||
		    property == CSS_PROP_LIST_STYLE_POSITION)
			inherited = 1;

		/*
		 * content: inherit keeps the initial value, as Chrome does: an element's content, and the attr() in it, never
		 * passes to a child or to its ::before and ::after (whose text a change of the attribute would not lay out again).
		 */
		if (value->kind == CSS_VALUE_INHERIT && property == CSS_PROP_CONTENT) {
			style->content_kind = CSS_CONTENT_NONE;
			style->content = NULL;
			return;
		}

		/*
		 * A value only the explicit keyword takes: a change of the parent's reaches this style (cascade_style_passes_same).
		 * Not box-sizing's, which many sheets inherit everywhere and which is compared with the inherited values there.
		 */
		if (!inherited && value->kind == CSS_VALUE_INHERIT && property != CSS_PROP_BOX_SIZING) {
			engine->work.pseudo_took = 1;
			if (engine->work.record != NULL)
				engine->work.record->takes = 1;
		}

		/* Explicit inheritance and inherited unset take the parent value. */
		if (value->kind == CSS_VALUE_INHERIT || inherited) {
			if (parent != NULL)
				cascade_inherit(engine, style, parent, property);

			/* An inherited length is in the parent's zoom: it is scaled to the element's own. */
			if (parent != NULL && engine->work.zoom_rel != 1.0f && value->kind == CSS_VALUE_INHERIT) {
				if (property == CSS_PROP_WIDTH && style->width.unit == CSS_UNIT_PX)
					style->width.value *= engine->work.zoom_rel;
				if (property == CSS_PROP_HEIGHT && style->height.unit == CSS_UNIT_PX)
					style->height.value *= engine->work.zoom_rel;
			}
			return;
		}
	}

	/* The initial value. */
	if (value->kind == CSS_VALUE_INITIAL || value->kind == CSS_VALUE_UNSET) {
		css_initial_style(&initial);
		cascade_inherit(engine, style, &initial, property);

		/* The initial color is CanvasText, white in the dark scheme. */
		if (property == CSS_PROP_COLOR && style->scheme_dark) {
			style->color = 0xffffffffU;
			style->color_target = style->color;
		}

		/* The initial size is medium, a keyword: sized in the element's zoom like a declared medium. */
		if (property == CSS_PROP_FONT_SIZE)
			style->font_size *= engine->work.zoom_eff;

		/* The initial medium widths of the borders and the outline are lengths in the element's zoom too. */
		if (property >= CSS_PROP_BORDER_TOP_WIDTH && property <= CSS_PROP_BORDER_LEFT_WIDTH)
			style->border_width[property - CSS_PROP_BORDER_TOP_WIDTH] = 3.0f * engine->work.zoom_eff;
		if (property == CSS_PROP_OUTLINE_WIDTH)
			style->outline_width = 3.0f * engine->work.zoom_eff;
		if (property == CSS_PROP_COLUMN_RULE_WIDTH)
			style->column_rule_width = 3.0f * engine->work.zoom_eff;

		/* The initial appearance is none: that of a control is the user agent's, which only a revert brings back. */
		if (property == CSS_PROP_APPEARANCE && value->keyword == 0)
			style->appearance = CSS_APPEARANCE_NONE;

		/* The initial family is the UA's default, the serif generic. */
		if (property == CSS_PROP_FONT_FAMILY) {
			style->families[0] = engine->atom_serif;
			style->family_count = 1;
			style->family_generics = 1U;
			style->generic_family = CSS_FAMILY_SERIF;
		}
		return;
	}

	/* A sum with anchor functions goes to the property's anchor slot. */
	if (value->kind == CSS_VALUE_ANCHOR) {
		cascade_anchor(engine, style, property, value->anchor);
		style->anchor_tree = engine->work.apply_tree;
		return;
	}

	/* The property's value. */
	switch (property) {
	case CSS_PROP_TRANSFORM_SET:
		style->transform_set = value->kind == CSS_VALUE_NUMBER && value->number != 0.0f;
		break;
	case CSS_PROP_POSITION_AREA:
		style->position_area = value->kind == CSS_VALUE_NUMBER ? (int)value->number : -1;
		break;
	case CSS_PROP_POSITION_TRY_FALLBACKS:
		style->try_tree = engine->work.apply_tree;
		style->position_try = NULL;
		if (value->kind == CSS_VALUE_TRY && value->try_list != NULL)
			style->position_try = cascade_keep(engine, value->try_list, sizeof(*value->try_list));
		break;
	case CSS_PROP_POSITION_TRY_ORDER:
		style->position_try_order = (int)value->number;
		break;
	case CSS_PROP_POSITION_VISIBILITY:
		style->position_visibility = (int)value->number;
		break;
	case CSS_PROP_ANCHOR_NAME:
		style->anchor_names = NULL;
		style->anchor_names_tree = engine->work.apply_tree;
		if (value->kind == CSS_VALUE_ANCHOR_NAMES)
			style->anchor_names = cascade_keep(engine, value->anchor_names, sizeof(*value->anchor_names));
		break;
	case CSS_PROP_ANCHOR_SCOPE:
		style->anchor_scope_tree = engine->work.apply_tree;
		style->anchor_scope = NULL;
		style->anchor_scope_all = value->kind == CSS_VALUE_KEYWORD && value->keyword == 1;
		if (value->kind == CSS_VALUE_ANCHOR_NAMES)
			style->anchor_scope = cascade_keep(engine, value->anchor_names, sizeof(*value->anchor_names));
		break;
	case CSS_PROP_POSITION_ANCHOR:
		style->position_anchor = value->keyword == 1 ? value->ident : NULL;
		style->position_anchor_kind = value->keyword == 0 ? 2 : value->keyword == 3 ? 1 : 0;
		style->anchor_tree = engine->work.apply_tree;
		break;
	case CSS_PROP_VIEW_TRANSITION_NAME:
		style->view_transition_name = value->keyword == 2 ? value->ident : NULL;
		break;
	case CSS_PROP_VIEW_TRANSITION_CLASS:
		style->view_transition_class = value->keyword == 2 ? value->ident : NULL;
		break;
	case CSS_PROP_ZOOM:
		style->zoom = value->number;
		break;
	case CSS_PROP_ANIMATION_NAME:
	case CSS_PROP_ANIMATION_DURATION:
	case CSS_PROP_ANIMATION_DELAY:
	case CSS_PROP_ANIMATION_PLAY_STATE:
	case CSS_PROP_ANIMATION_TIMING_FUNCTION:
	case CSS_PROP_ANIMATION_ITERATION_COUNT:
	case CSS_PROP_ANIMATION_DIRECTION:
		/* Each of these has a value for every animation. */
		cascade_animation_list_apply(engine, style, property, value);
		break;
	case CSS_PROP_MIX_BLEND_MODE:
		style->mix_blend_mode = value->keyword;
		break;
	case CSS_PROP_ISOLATION:
		style->isolation = value->keyword;
		break;
	case CSS_PROP_TRANSITION_PROPERTY:
		style->transition_property = value->keyword == 2 ? value->ident : NULL;
		break;
	case CSS_PROP_TRANSITION_DURATION:
		style->transition_duration = value->keyword == 2 ? value->ident : NULL;
		break;
	case CSS_PROP_TRANSITION_DELAY:
		style->transition_delay = value->keyword == 2 ? value->ident : NULL;
		break;
	case CSS_PROP_TRANSITION_TIMING_FUNCTION:
		style->transition_timing = value->keyword == 2 ? value->ident : NULL;
		break;
	case CSS_PROP_TRANSITION_BEHAVIOR:
		style->transition_behavior = value->keyword == 2 ? value->ident : NULL;
		break;
	case CSS_PROP_ANIMATION_FILL_MODE:
		style->animation_fill_mode = value->keyword == 2 ? value->ident : NULL;
		break;
	case CSS_PROP_ANIMATION_COMPOSITION:
		style->animation_composition = value->keyword == 2 ? value->ident : NULL;
		break;
	case CSS_PROP_DISPLAY:
		css_style_display_set(style, value->keyword);
		break;
	case CSS_PROP_POSITION:
		style->position = value->keyword;
		break;
	case CSS_PROP_FLOAT:
		style->float_side = value->keyword;
		break;
	case CSS_PROP_CLEAR:
		style->clear = value->keyword;
		break;
	case CSS_PROP_OVERFLOW:
		style->overflow_x = value->keyword;
		style->overflow_y = value->keyword;
		break;
	case CSS_PROP_OVERFLOW_X:
		style->overflow_x = value->keyword;
		break;
	case CSS_PROP_OVERFLOW_Y:
		style->overflow_y = value->keyword;
		break;
	case CSS_PROP_VISIBILITY:
		style->visibility = value->keyword;
		break;
	case CSS_PROP_WIDTH:
		style->width = cascade_nonnegative(cascade_length_on(engine, value, style->font_size, CASCADE_BASIS_LAYOUT_NONNEGATIVE));
		break;
	case CSS_PROP_HEIGHT:
		style->height = cascade_nonnegative(cascade_length_on(engine, value, style->font_size, CASCADE_BASIS_LAYOUT_NONNEGATIVE));
		break;
	case CSS_PROP_MIN_WIDTH:
		style->min_width = cascade_nonnegative(cascade_length_on(engine, value, style->font_size, CASCADE_BASIS_LAYOUT_NONNEGATIVE));
		break;
	case CSS_PROP_MAX_WIDTH:
		style->max_width = cascade_nonnegative(cascade_length_on(engine, value, style->font_size, CASCADE_BASIS_LAYOUT_NONNEGATIVE));
		break;
	case CSS_PROP_MIN_HEIGHT:
		style->min_height = cascade_nonnegative(cascade_length_on(engine, value, style->font_size, CASCADE_BASIS_LAYOUT_NONNEGATIVE));
		break;
	case CSS_PROP_MAX_HEIGHT:
		style->max_height = cascade_nonnegative(cascade_length_on(engine, value, style->font_size, CASCADE_BASIS_LAYOUT_NONNEGATIVE));
		break;
	case CSS_PROP_MARGIN_TOP:
	case CSS_PROP_MARGIN_RIGHT:
	case CSS_PROP_MARGIN_BOTTOM:
	case CSS_PROP_MARGIN_LEFT:
		style->margin[property - CSS_PROP_MARGIN_TOP] = cascade_length_on(engine, value, style->font_size, CASCADE_BASIS_LAYOUT);
		break;
	case CSS_PROP_PADDING_TOP:
	case CSS_PROP_PADDING_RIGHT:
	case CSS_PROP_PADDING_BOTTOM:
	case CSS_PROP_PADDING_LEFT:
		style->padding[property - CSS_PROP_PADDING_TOP] = cascade_nonnegative(cascade_length_on(engine, value, style->font_size, CASCADE_BASIS_LAYOUT_NONNEGATIVE));
		break;
	case CSS_PROP_TOP:
	case CSS_PROP_RIGHT:
	case CSS_PROP_BOTTOM:
	case CSS_PROP_LEFT:
		style->offset[property - CSS_PROP_TOP] = cascade_length_on(engine, value, style->font_size, CASCADE_BASIS_LAYOUT);
		break;
	case CSS_PROP_Z_INDEX:
		style->z_index_auto = 1;
		style->z_index = 0;
		if (value->kind == CSS_VALUE_NUMBER)
			style->z_index_auto = 0;
		if (value->kind == CSS_VALUE_NUMBER)
			style->z_index = value->integer;
		break;
	case CSS_PROP_BORDER_TOP_WIDTH:
	case CSS_PROP_BORDER_RIGHT_WIDTH:
	case CSS_PROP_BORDER_BOTTOM_WIDTH:
	case CSS_PROP_BORDER_LEFT_WIDTH:
		style->border_width[property - CSS_PROP_BORDER_TOP_WIDTH] = cascade_nonnegative(cascade_length(engine, value, style->font_size)).value;
		break;
	case CSS_PROP_BORDER_TOP_STYLE:
	case CSS_PROP_BORDER_RIGHT_STYLE:
	case CSS_PROP_BORDER_BOTTOM_STYLE:
	case CSS_PROP_BORDER_LEFT_STYLE:
		style->border_style[property - CSS_PROP_BORDER_TOP_STYLE] = value->keyword;
		break;
	case CSS_PROP_BORDER_TOP_COLOR:
	case CSS_PROP_BORDER_RIGHT_COLOR:
	case CSS_PROP_BORDER_BOTTOM_COLOR:
	case CSS_PROP_BORDER_LEFT_COLOR:
		style->border_color[property - CSS_PROP_BORDER_TOP_COLOR] = value->color;
		break;
	case CSS_PROP_COLOR:
		style->color = value->color;
		style->color_target = value->color;
		if (value->color == CSS_CURRENT_COLOR) {
			/* currentcolor in color itself is the parent's color. */
			style->color = 0xff000000U;
			style->color_target = style->color;
			if (parent != NULL) {
				style->color = parent->color;
				style->color_target = parent->color_target;
			}
		}

		break;
	case CSS_PROP_BACKGROUND_COLOR:
		style->background_color = value->color;
		break;
	case CSS_PROP_BACKGROUND_IMAGE:
	case CSS_PROP_BACKGROUND_REPEAT:
	case CSS_PROP_BACKGROUND_CLIP:
	case CSS_PROP_BACKGROUND_ATTACHMENT:
	case CSS_PROP_BACKGROUND_POSITION_X:
	case CSS_PROP_BACKGROUND_POSITION_Y:
	case CSS_PROP_BACKGROUND_SIZE_WIDTH:
	case CSS_PROP_BACKGROUND_SIZE_HEIGHT:
		/* Each of these has a value for every layer of the background. */
		cascade_background(engine, style, property, value);
		break;
	case CSS_PROP_MASK_IMAGE:
		style->mask_image = NULL;
		style->mask_gradient = NULL;
		style->mask_density = 1.0f;
		if (value->kind == CSS_VALUE_URL) {
			style->mask_image = value->url;
			if (value->number > 0.0f)
				style->mask_density = value->number;
		}
		if (value->kind == CSS_VALUE_GRADIENT)
			style->mask_gradient = cascade_gradient(engine, value->gradient, style->font_size);
		break;
	case CSS_PROP_MASK_REPEAT:
		style->mask_repeat = value->keyword;
		break;
	case CSS_PROP_MASK_POSITION_X:
	case CSS_PROP_MASK_POSITION_Y:
		style->mask_position[property - CSS_PROP_MASK_POSITION_X] = cascade_length(engine, value, style->font_size);
		break;
	case CSS_PROP_MASK_SIZE_WIDTH:
		style->mask_size_keyword = CSS_BACKGROUND_SIZE_LENGTHS;
		if (value->kind == CSS_VALUE_KEYWORD && (value->keyword == CSS_BACKGROUND_SIZE_CONTAIN || value->keyword == CSS_BACKGROUND_SIZE_COVER)) {
			style->mask_size_keyword = value->keyword;
			style->mask_size[0].unit = CSS_UNIT_AUTO;
			break;
		}
		style->mask_size[0] = cascade_nonnegative(cascade_length(engine, value, style->font_size));
		break;
	case CSS_PROP_MASK_SIZE_HEIGHT:
		style->mask_size[1] = cascade_nonnegative(cascade_length(engine, value, style->font_size));
		break;
	case CSS_PROP_BORDER_IMAGE_SOURCE:
	case CSS_PROP_BORDER_IMAGE_SLICE:
	case CSS_PROP_BORDER_IMAGE_WIDTH:
	case CSS_PROP_BORDER_IMAGE_OUTSET:
	case CSS_PROP_BORDER_IMAGE_REPEAT:
		/* Each of these changes one part of the style's border image. */
		cascade_border_image(engine, style, property, value);
		break;
	case CSS_PROP_FONT_SIZE:
		/* The root measures against the default size, on the keyword scale. */
		parent_size = CASCADE_DEFAULT_FONT_SIZE * engine->base_zoom;
		parent_keyword = 1;
		if (parent != NULL) {
			parent_size = cascade_parent_font(engine, parent);
			parent_keyword = parent->font_size_keyword;
		}

		/* The size, and whether it still follows the keyword scale (the root's rem and rlh are the initial ones there). */
		if (parent != NULL)
			style->font_size = cascade_font_size(engine, value, parent_size);
		else
			style->font_size = cascade_root_font_size(engine, value);
		style->font_size = cascade_font_size_limit(style->font_size, style->zoom_eff);
		style->font_size_keyword = cascade_font_size_keyword(value, parent_keyword);
		break;
	case CSS_PROP_FONT_WEIGHT:
		/* A number keeps its fraction; bolder and lighter go from the parent's weight; another keyword is its weight. */
		if (value->kind == CSS_VALUE_NUMBER)
			style->font_weight = value->number;
		else if (value->keyword == CSS_FONT_WEIGHT_BOLDER || value->keyword == CSS_FONT_WEIGHT_LIGHTER)
			style->font_weight = cascade_relative_weight(parent != NULL ? parent->font_weight : 400.0f, value->keyword == CSS_FONT_WEIGHT_BOLDER);
		else
			style->font_weight = (float)value->keyword;

		/* What its transitions go to: bolder and lighter go from the weight the parent goes to. */
		style->text_target.font_weight = style->font_weight;
		if (parent != NULL && value->kind != CSS_VALUE_NUMBER &&
		    (value->keyword == CSS_FONT_WEIGHT_BOLDER || value->keyword == CSS_FONT_WEIGHT_LIGHTER))
			style->text_target.font_weight = cascade_relative_weight(parent->text_target.font_weight, value->keyword == CSS_FONT_WEIGHT_BOLDER);
		break;
	case CSS_PROP_FONT_STYLE:
		cascade_font_style(style, value);
		break;
	case CSS_PROP_FONT_FAMILY:
		cascade_families(style, value);
		break;
	case CSS_PROP_LINE_HEIGHT:
		if (value->kind == CSS_VALUE_NUMBER) {
			style->line_height.unit = CSS_UNIT_NUMBER;
			style->line_height.value = value->number;
		} else {
			/*
			 * The root's rlh is the line height of the initial font (in the root's zoom, which rlh is divided by), not
			 * the root's own line height: that would compound each time the root is computed again.
			 */
			root_line = engine->root_line_px;
			if (parent == NULL)
				engine->root_line_px = CASCADE_DEFAULT_FONT_SIZE * 1.2f * engine->root_zoom;
			/* The percentages are of the font size, which min(), max() and clamp() compare too. */
			style->line_height = cascade_length_on(engine, value, style->font_size, style->font_size);
			engine->root_line_px = root_line;
			if (style->line_height.unit == CSS_UNIT_PERCENT) {
				style->line_height.unit = CSS_UNIT_PX;
				style->line_height.value = style->font_size * style->line_height.value / 100.0f + style->line_height.offset;
				style->line_height.offset = 0;
			}
			style->line_height = cascade_nonnegative(style->line_height);
		}
		style->text_target.line_height = style->line_height;
		engine->work.line_px = cascade_line_pixels(style);

		break;
	case CSS_PROP_TEXT_ALIGN:
		style->text_align = value->keyword;
		break;
	case CSS_PROP_TEXT_INDENT:
		style->text_indent = cascade_length(engine, value, style->font_size);
		style->text_target.text_indent = style->text_indent;
		break;
	case CSS_PROP_LETTER_SPACING:
		style->letter_spacing = cascade_length_on(engine, value, style->font_size, style->font_size);
		style->text_target.letter_spacing = style->letter_spacing;
		break;
	case CSS_PROP_WORD_SPACING:
		style->word_spacing = cascade_length_on(engine, value, style->font_size, style->font_size);
		style->text_target.word_spacing = style->word_spacing;
		break;
	case CSS_PROP_TAB_SIZE:
		/* A number of spaces, or a length in pixels; a calculation below zero is held at zero. */
		if (value->kind == CSS_VALUE_NUMBER) {
			style->tab_size.unit = CSS_UNIT_NUMBER;
			style->tab_size.value = value->number;
			style->tab_size.offset = 0;
		} else {
			style->tab_size = cascade_length_unheld(engine, value, style->font_size);
			if (style->tab_size.unit != CSS_UNIT_PX)
				style->tab_size.value = 0;
			style->tab_size.unit = CSS_UNIT_PX;
			style->tab_size.offset = 0;
		}
		if (style->tab_size.value < 0)
			style->tab_size.value = 0;
		break;
	case CSS_PROP_DIRECTION:
		style->direction = value->keyword;
		break;
	case CSS_PROP_UNICODE_BIDI:
		style->unicode_bidi = value->keyword;
		break;
	case CSS_PROP_WRITING_MODE:
		style->writing_sideways = 0;
		style->writing_mode = value->keyword;
		if (value->keyword > CSS_WRITING_VERTICAL_RL) {
			/* sideways-lr flows its blocks like vertical-lr, sideways-rl like vertical-rl. */
			style->writing_sideways = value->keyword - CSS_WRITING_VERTICAL_RL;
			style->writing_mode = CSS_WRITING_VERTICAL_LR;
			if (style->writing_sideways == 2)
				style->writing_mode = CSS_WRITING_VERTICAL_RL;
		}
		break;
	case CSS_PROP_TEXT_ORIENTATION:
		style->text_orientation = value->keyword;
		break;
	case CSS_PROP_CONTAINER_TYPE:
		style->container_type = value->keyword;
		break;
	case CSS_PROP_BORDER_SPACING_X:
	case CSS_PROP_BORDER_SPACING_Y:
		style->border_spacing[property - CSS_PROP_BORDER_SPACING_X] = cascade_nonnegative(cascade_length(engine, value, style->font_size)).value;
		break;
	case CSS_PROP_TRANSFORM_LIST:
		cascade_transforms(engine, style, value);
		break;
	case CSS_PROP_OBJECT_FIT:
		style->object_fit = value->keyword;
		break;
	case CSS_PROP_OBJECT_POSITION_X:
	case CSS_PROP_OBJECT_POSITION_Y:
		style->object_position[property - CSS_PROP_OBJECT_POSITION_X] = cascade_length(engine, value, style->font_size);
		break;
	case CSS_PROP_ASPECT_RATIO:
		style->aspect_ratio = value->number;
		break;
	case CSS_PROP_ASPECT_AUTO:
		style->aspect_auto = value->number != 0.0f;
		break;
	case CSS_PROP_TRANSFORM_ORIGIN_X:
	case CSS_PROP_TRANSFORM_ORIGIN_Y:
		style->transform_origin[property - CSS_PROP_TRANSFORM_ORIGIN_X] = cascade_length(engine, value, style->font_size);
		break;
	case CSS_PROP_TRANSFORM_ORIGIN_Z:
		/* Only a length in pixels sets the depth. */
		style->transform_origin_z = 0.0f;
		if (value->kind != CSS_VALUE_KEYWORD) {
			length = cascade_length(engine, value, style->font_size);
			if (length.unit == CSS_UNIT_PX)
				style->transform_origin_z = length.value;
		}
		break;
	case CSS_PROP_TRANSLATE_X:
		/* none is no translation. */
		if (value->kind == CSS_VALUE_KEYWORD) {
			style->translate_own[0] = cascade_zero_length();
			style->transform_own &= ~CSS_OWN_TRANSLATE;
		} else {
			style->translate_own[0] = cascade_length(engine, value, style->font_size);
			style->transform_own |= CSS_OWN_TRANSLATE;
		}
		break;
	case CSS_PROP_TRANSLATE_Y:
		style->translate_own[1] = value->kind == CSS_VALUE_KEYWORD ? cascade_zero_length() : cascade_length(engine, value, style->font_size);
		break;
	case CSS_PROP_TRANSLATE_Z:
		/* Only a length in pixels moves in depth. */
		style->translate_own_z = 0.0f;
		if (value->kind != CSS_VALUE_KEYWORD) {
			length = cascade_length_unheld(engine, value, style->font_size);
			if (length.unit == CSS_UNIT_PX)
				style->translate_own_z = length.value;
		}
		break;
	case CSS_PROP_ROTATE_X:
	case CSS_PROP_ROTATE_Y:
	case CSS_PROP_ROTATE_Z:
		style->rotate_own[property - CSS_PROP_ROTATE_X] = value->number;
		break;
	case CSS_PROP_ROTATE_ANGLE:
		/* none is no rotation. */
		if (value->kind == CSS_VALUE_KEYWORD) {
			style->rotate_own[3] = 0.0f;
			style->transform_own &= ~CSS_OWN_ROTATE;
		} else {
			style->rotate_own[3] = value->number;
			style->transform_own |= CSS_OWN_ROTATE;
		}
		break;
	case CSS_PROP_SCALE_X:
		/* none is no scale. */
		if (value->kind == CSS_VALUE_KEYWORD) {
			style->scale_own[0] = 1.0f;
			style->transform_own &= ~CSS_OWN_SCALE;
		} else {
			style->scale_own[0] = value->number;
			style->transform_own |= CSS_OWN_SCALE;
		}
		break;
	case CSS_PROP_SCALE_Y:
	case CSS_PROP_SCALE_Z:
		style->scale_own[property - CSS_PROP_SCALE_X] = value->number;
		break;
	case CSS_PROP_BORDER_COLLAPSE:
		style->border_collapse = value->keyword;
		break;
	case CSS_PROP_CAPTION_SIDE:
		style->caption_side = value->keyword;
		break;
	case CSS_PROP_TABLE_LAYOUT:
		style->table_layout = value->keyword;
		break;
	case CSS_PROP_COLUMN_COUNT:
		style->multicol_count = (int)value->number;
		break;
	case CSS_PROP_COLUMN_WIDTH:
		{
			struct css_length width;

			width = cascade_length_unheld(engine, value, style->font_size);
			style->multicol_width = width.unit == CSS_UNIT_PX ? width.value : 0.0f;
		}
		break;
	case CSS_PROP_COLUMN_FILL:
		style->multicol_fill = value->keyword;
		break;
	case CSS_PROP_COLUMN_SPAN:
		style->multicol_span = value->keyword;
		break;
	case CSS_PROP_BREAK_BEFORE:
		style->break_before = value->keyword;
		break;
	case CSS_PROP_BREAK_AFTER:
		style->break_after = value->keyword;
		break;
	case CSS_PROP_BREAK_INSIDE:
		style->break_inside = value->keyword;
		break;
	case CSS_PROP_GRID_TEMPLATE_COLUMNS:
		cascade_tracks(engine, style, value, &style->columns, &style->column_count, &style->column_repeat);
		style->column_names = cascade_line_names(engine, value);
		style->column_subgrid = cascade_subgrid(engine, value);
		style->column_subgrid_names = cascade_subgrid_names(engine, value);
		style->column_declared = cascade_declared(engine, style, value);
		break;
	case CSS_PROP_GRID_TEMPLATE_ROWS:
		cascade_tracks(engine, style, value, &style->rows, &style->row_count, &style->row_repeat);
		style->row_names = cascade_line_names(engine, value);
		style->row_subgrid = cascade_subgrid(engine, value);
		style->row_subgrid_names = cascade_subgrid_names(engine, value);
		style->row_declared = cascade_declared(engine, style, value);
		break;
	case CSS_PROP_GRID_TEMPLATE_AREAS:
		/* The areas, in the engine's arena. */
		style->areas = NULL;
		if (value->kind == CSS_VALUE_AREAS && value->areas != NULL)
			style->areas = cascade_keep_areas(engine, value->areas);
		break;
	case CSS_PROP_GRID_AUTO_FLOW:
		style->grid_auto_flow = value->keyword;
		break;
	case CSS_PROP_GRID_AUTO_COLUMNS:
		cascade_tracks(engine, style, value, &style->auto_columns, &style->auto_column_count, NULL);
		break;
	case CSS_PROP_GRID_AUTO_ROWS:
		cascade_tracks(engine, style, value, &style->auto_rows, &style->auto_row_count, NULL);
		break;
	case CSS_PROP_GRID_COLUMN_START:
	case CSS_PROP_GRID_COLUMN_END:
	case CSS_PROP_GRID_ROW_START:
	case CSS_PROP_GRID_ROW_END:
		/* A line (0 for auto) or a span, at the start or the end of the column or the row. */
		place = &style->grid_column;
		if (property == CSS_PROP_GRID_ROW_START || property == CSS_PROP_GRID_ROW_END)
			place = &style->grid_row;
		line = 0;
		span = 0;
		name = NULL;
		if (value->kind == CSS_VALUE_GRID_LINE) {
			line = (int)value->number;
			span = value->keyword;
			name = value->ident;
		}

		/* The start's line, span and name, or the end's. */
		if (property == CSS_PROP_GRID_COLUMN_START || property == CSS_PROP_GRID_ROW_START) {
			place->start = line;
			place->start_span = span;
			place->start_name = name;
		} else {
			place->end = line;
			place->end_span = span;
			place->end_name = name;
		}

		/* The place is set. */
		break;
	case CSS_PROP_CURSOR:
		style->cursor = value->keyword;
		break;
	case CSS_PROP_POINTER_EVENTS:
		style->pointer_events = value->keyword;
		break;
	case CSS_PROP_IMAGE_RENDERING:
		style->image_rendering = value->keyword;
		break;
	case CSS_PROP_COLOR_SCHEME:
		style->color_scheme = value->keyword;
		break;
	case CSS_PROP_ORPHANS:
		style->orphans = (int)value->number;
		style->orphans_target = style->orphans;
		break;
	case CSS_PROP_WIDOWS:
		style->widows = (int)value->number;
		style->widows_target = style->widows;
		break;
	case CSS_PROP_TEXT_TRANSFORM:
		/* Retain the specified keyword without changing the underlying DOM text. */
		style->text_transform = value->keyword;
		break;
	case CSS_PROP_TEXT_OVERFLOW:
		style->text_overflow = value->keyword;
		break;
	case CSS_PROP_APPEARANCE:
		style->appearance = value->keyword;
		break;
	case CSS_PROP_WORD_BREAK:
		style->word_break = value->keyword;
		break;
	case CSS_PROP_OVERFLOW_WRAP:
		style->overflow_wrap = value->keyword;
		break;
	case CSS_PROP_RUBY_POSITION:
		style->ruby_position = value->keyword;
		break;
	case CSS_PROP_RUBY_ALIGN:
		style->ruby_align = value->keyword;
		break;
	case CSS_PROP_RUBY_OVERHANG:
		style->ruby_overhang = value->keyword;
		break;
	case CSS_PROP_WHITE_SPACE:
		style->white_space = value->keyword;
		break;
	case CSS_PROP_TEXT_DECORATION_LINE:
		style->text_decoration_line = value->keyword;
		style->underline = value->keyword & (CSS_DECORATION_UNDERLINE | CSS_DECORATION_OVERLINE | CSS_DECORATION_LINE_THROUGH);
		break;
	case CSS_PROP_TEXT_DECORATION_THICKNESS:
		if (value->kind == CSS_VALUE_LENGTH) {
			style->text_decoration_thickness_kind = 2;
			style->text_decoration_thickness = cascade_length_on(engine, value, style->font_size, style->font_size);
		} else {
			style->text_decoration_thickness_kind = value->keyword;
		}
		break;
	case CSS_PROP_TEXT_DECORATION_STYLE:
		style->text_decoration_style = value->keyword;
		break;
	case CSS_PROP_TEXT_DECORATION_SKIP_INK:
		style->text_decoration_skip_ink = value->keyword;
		break;
	case CSS_PROP_TEXT_UNDERLINE_OFFSET:
		if (value->kind == CSS_VALUE_LENGTH) {
			style->text_underline_offset = cascade_length_on(engine, value, style->font_size, style->font_size);
		} else {
			memset(&style->text_underline_offset, 0, sizeof(style->text_underline_offset));
			style->text_underline_offset.unit = CSS_UNIT_AUTO;
		}
		break;
	case CSS_PROP_TEXT_DECORATION_COLOR:
		style->text_decoration_current_color = value->color == CSS_CURRENT_COLOR;
		style->text_decoration_color = value->color;
		break;
	case CSS_PROP_LIST_STYLE_TYPE:
		style->list_style = value->keyword;
		break;
	case CSS_PROP_LIST_STYLE_POSITION:
		style->list_style_inside = value->keyword;
		break;
	case CSS_PROP_BOX_SIZING:
		style->box_sizing = value->keyword;
		break;
	case CSS_PROP_BOX_DECORATION_BREAK:
		style->box_decoration_break = value->keyword;
		break;
	case CSS_PROP_CONTENT_VISIBILITY:
		style->content_visibility = value->keyword;
		break;
	case CSS_PROP_FLEX_DIRECTION:
		style->flex_direction = value->keyword;
		break;
	case CSS_PROP_FLEX_WRAP:
		style->flex_wrap = value->keyword;
		break;
	case CSS_PROP_JUSTIFY_CONTENT:
		cascade_align(style, 1u, &style->justify_content, value->keyword);
		break;
	case CSS_PROP_JUSTIFY_ITEMS:
		cascade_align(style, 0x200u, &style->justify_items, value->keyword);
		break;
	case CSS_PROP_ALIGN_ITEMS:
		cascade_align(style, 4u, &style->align_items, value->keyword);
		break;
	case CSS_PROP_ALIGN_CONTENT:
		cascade_align(style, 2u, &style->align_content, value->keyword);
		break;
	case CSS_PROP_ALIGN_SELF:
		cascade_align(style, 8u, &style->align_self, value->keyword);
		break;
	case CSS_PROP_JUSTIFY_SELF:
		cascade_align(style, 0x100u, &style->justify_self, value->keyword);
		break;
	case CSS_PROP_ROW_GAP:
		style->row_gap = cascade_nonnegative(cascade_length_on(engine, value, style->font_size, CASCADE_BASIS_LAYOUT_NONNEGATIVE));
		if (value->kind == CSS_VALUE_LENGTH && value->unit == CSS_DUNIT_PX && value->number < 0.0f) {
			style->row_gap.unit = CSS_UNIT_NORMAL;
			style->row_gap.value = 0;
		}
		break;
	case CSS_PROP_COLUMN_GAP:
		style->column_gap = cascade_nonnegative(cascade_length_on(engine, value, style->font_size, CASCADE_BASIS_LAYOUT_NONNEGATIVE));
		if (value->kind == CSS_VALUE_LENGTH && value->unit == CSS_DUNIT_PX && value->number < 0.0f) {
			style->column_gap.unit = CSS_UNIT_NORMAL;
			style->column_gap.value = 0;
		}
		break;
	case CSS_PROP_FLEX_GROW:
		style->flex_grow = value->number;
		break;
	case CSS_PROP_FLEX_SHRINK:
		style->flex_shrink = value->number;
		break;
	case CSS_PROP_FLEX_BASIS:
		style->flex_basis = cascade_flex_basis(engine, value, style->font_size);
		break;
	case CSS_PROP_ORDER:
		style->order = value->integer;
		break;
	case CSS_PROP_RADIUS_TOP_LEFT_X:
	case CSS_PROP_RADIUS_TOP_LEFT_Y:
	case CSS_PROP_RADIUS_TOP_RIGHT_X:
	case CSS_PROP_RADIUS_TOP_RIGHT_Y:
	case CSS_PROP_RADIUS_BOTTOM_RIGHT_X:
	case CSS_PROP_RADIUS_BOTTOM_RIGHT_Y:
	case CSS_PROP_RADIUS_BOTTOM_LEFT_X:
	case CSS_PROP_RADIUS_BOTTOM_LEFT_Y:
		/* The corner is every second property, horizontal before vertical. */
		style->radius[(property - CSS_PROP_RADIUS_TOP_LEFT_X) / 2][(property - CSS_PROP_RADIUS_TOP_LEFT_X) % 2] =
		    cascade_nonnegative(cascade_length(engine, value, style->font_size));
		break;
	case CSS_PROP_OPACITY:
		style->opacity = value->number;
		break;
	case CSS_PROP_BACKDROP_FILTER:
		cascade_filters(engine, style, value, &style->backdrop_filters, &style->backdrop_filter_count);
		break;
	case CSS_PROP_FILTER:
		cascade_filters(engine, style, value, &style->filters, &style->filter_count);
		break;
	case CSS_PROP_WILL_CHANGE:
		style->will_change_contains = value->kind == CSS_VALUE_KEYWORD ? value->keyword : 0;
		style->will_change_names = value->kind == CSS_VALUE_KEYWORD ? value->ident : NULL;
		break;
	case CSS_PROP_CONTAIN:
		style->contain = value->kind == CSS_VALUE_KEYWORD ? (unsigned)value->keyword : 0U;
		break;
	case CSS_PROP_TOUCH_ACTION:
		style->touch_action = value->kind == CSS_VALUE_KEYWORD ? (unsigned)value->keyword : 0U;
		break;
	case CSS_PROP_FILL:
		/* currentcolor stays a keyword: it is resolved where the paint is used. */
		style->fill_color = value->kind == CSS_VALUE_COLOR ? value->color : 0U;
		style->fill_kind = value->kind != CSS_VALUE_COLOR ? CSS_PAINT_NONE :
		    value->color == CSS_CURRENT_COLOR ? CSS_PAINT_CURRENT : CSS_PAINT_COLOR;
		style->fill_url = NULL;
		/* A reference keeps its fallback as the color and kind. */
		if (value->kind == CSS_VALUE_URL) {
			style->fill_url = value->url;
			style->fill_url_fallback = value->number != 0.0f;
			style->fill_kind = value->keyword;
			style->fill_color = value->keyword == CSS_PAINT_NONE ? 0U : value->color;
		}
		break;
	case CSS_PROP_STROKE:
		style->stroke_color = value->kind == CSS_VALUE_COLOR ? value->color : 0U;
		style->stroke_kind = value->kind != CSS_VALUE_COLOR ? CSS_PAINT_NONE :
		    value->color == CSS_CURRENT_COLOR ? CSS_PAINT_CURRENT : CSS_PAINT_COLOR;
		style->stroke_url = NULL;
		if (value->kind == CSS_VALUE_URL) {
			style->stroke_url = value->url;
			style->stroke_url_fallback = value->number != 0.0f;
			style->stroke_kind = value->keyword;
			style->stroke_color = value->keyword == CSS_PAINT_NONE ? 0U : value->color;
		}
		break;
	case CSS_PROP_FILL_OPACITY:
		style->fill_opacity = value->number;
		break;
	case CSS_PROP_STROKE_OPACITY:
		style->stroke_opacity = value->number;
		break;
	case CSS_PROP_STROKE_MITERLIMIT:
		style->stroke_miterlimit = value->number;
		break;
	case CSS_PROP_STOP_COLOR:
		style->stop_color = value->color;
		break;
	case CSS_PROP_STOP_OPACITY:
		style->stop_opacity = value->number;
		break;
	case CSS_PROP_FLOOD_COLOR:
		style->flood_color = value->color;
		break;
	case CSS_PROP_FLOOD_OPACITY:
		style->flood_opacity = value->number;
		break;
	case CSS_PROP_LIGHTING_COLOR:
		style->lighting_color = value->color;
		break;
	case CSS_PROP_STROKE_WIDTH:
		style->stroke_width = cascade_nonnegative(cascade_length(engine, value, style->font_size));
		break;
	case CSS_PROP_STROKE_LINECAP:
		style->stroke_linecap = value->keyword;
		break;
	case CSS_PROP_STROKE_LINEJOIN:
		style->stroke_linejoin = value->keyword;
		break;
	case CSS_PROP_FILL_RULE:
		style->fill_rule = value->keyword;
		break;
	case CSS_PROP_TEXT_ANCHOR:
		style->text_anchor = value->keyword;
		break;
	case CSS_PROP_DOMINANT_BASELINE:
		style->dominant_baseline = value->keyword;
		break;
	case CSS_PROP_BOX_SHADOW:
		cascade_shadows(engine, style, value);
		break;
	case CSS_PROP_TEXT_SHADOW:
		cascade_text_shadow(engine, style, value);
		break;
	case CSS_PROP_OUTLINE_WIDTH:
		style->outline_width = cascade_nonnegative(cascade_length(engine, value, style->font_size)).value;
		break;
	case CSS_PROP_TEXT_STROKE_WIDTH:
		style->text_stroke_width = cascade_nonnegative(cascade_length_unheld(engine, value, style->font_size)).value;
		break;
	case CSS_PROP_TEXT_FILL_COLOR:
		/* currentcolor stays a keyword (inherited as one): the glyphs then take the color. */
		style->text_fill_set = value->color != CSS_CURRENT_COLOR;
		style->text_fill_color = value->color;
		break;
	case CSS_PROP_TEXT_STROKE_COLOR:
		/* currentcolor stays a keyword (inherited as one): the outline then takes the color. */
		style->text_stroke_set = value->color != CSS_CURRENT_COLOR;
		style->text_stroke_color = value->color;
		break;
	case CSS_PROP_ACCENT_COLOR:
		/* auto sets no color; currentcolor stays a keyword (inherited as one). */
		style->accent_set = 0;
		style->accent_color = 0U;
		if (value->kind == CSS_VALUE_COLOR) {
			style->accent_set = 1;
			style->accent_color = value->color;
		}
		break;
	case CSS_PROP_OUTLINE_STYLE:
		style->outline_style = value->keyword;
		break;
	case CSS_PROP_OUTLINE_COLOR:
		style->outline_color = value->color;
		break;
	case CSS_PROP_OUTLINE_OFFSET:
		style->outline_offset = cascade_length(engine, value, style->font_size).value;
		break;
	case CSS_PROP_CLIP_PATH:
		/* A reference, a shape or a box, or no clip. */
		style->clip_url = value->kind == CSS_VALUE_URL ? value->url : NULL;
		style->clip_shape = NULL;
		if (value->kind == CSS_VALUE_SHAPE && value->shape != NULL)
			style->clip_shape = cascade_shape(engine, value->shape, style->font_size);

		/* The clip is set. */
		break;
	case CSS_PROP_CLIP:
		/* rect()'s four edges, or no clip. */
		style->clip_rect = 0;
		if (value->kind == CSS_VALUE_INSET && value->inset != NULL) {
			style->clip_rect = 1;
			for (side = 0; side < 4; side++)
				style->clip_edges[side] = cascade_length(engine, &value->inset->lengths[side], style->font_size);
		}
		break;
	case CSS_PROP_SHAPE_OUTSIDE:
		/* A shape the float's lines wrap around, or none. */
		style->shape_outside = NULL;
		if (value->kind == CSS_VALUE_SHAPE && value->shape != NULL)
			style->shape_outside = cascade_shape(engine, value->shape, style->font_size);
		break;
	case CSS_PROP_SHAPE_MARGIN:
		style->shape_margin = cascade_length(engine, value, style->font_size);
		break;
	case CSS_PROP_SCROLL_MARGIN_TOP:
	case CSS_PROP_SCROLL_MARGIN_RIGHT:
	case CSS_PROP_SCROLL_MARGIN_BOTTOM:
	case CSS_PROP_SCROLL_MARGIN_LEFT:
		/* Kept as it is written: other browsers do not hold it to the range of a length. */
		length = cascade_length_unheld(engine, value, style->font_size);
		style->scroll_margin[property - CSS_PROP_SCROLL_MARGIN_TOP] = length.unit == CSS_UNIT_PX ? length.value : 0.0f;
		break;
	case CSS_PROP_SCROLL_PADDING_TOP:
	case CSS_PROP_SCROLL_PADDING_RIGHT:
	case CSS_PROP_SCROLL_PADDING_BOTTOM:
	case CSS_PROP_SCROLL_PADDING_LEFT:
		style->scroll_padding[property - CSS_PROP_SCROLL_PADDING_TOP] = cascade_nonnegative(cascade_length(engine, value, style->font_size));
		break;
	case CSS_PROP_COLUMN_RULE_WIDTH:
		/* The width with the zoom applied is held to 65535, as a border's is by other browsers; a none style does not zero it. */
		style->column_rule_width = cascade_nonnegative(cascade_length(engine, value, style->font_size)).value;
		if (style->column_rule_width > 65535.0f)
			style->column_rule_width = 65535.0f;
		break;
	case CSS_PROP_COLUMN_RULE_STYLE:
		style->column_rule_style = value->keyword;
		break;
	case CSS_PROP_COLUMN_RULE_COLOR:
		style->column_rule_color = value->color;
		break;
	case CSS_PROP_CONTAIN_INTRINSIC_WIDTH:
	case CSS_PROP_CONTAIN_INTRINSIC_HEIGHT:
		style->contain_intrinsic[property - CSS_PROP_CONTAIN_INTRINSIC_WIDTH] = cascade_nonnegative(cascade_length(engine, value, style->font_size));
		style->contain_intrinsic_auto[property - CSS_PROP_CONTAIN_INTRINSIC_WIDTH] = (uint8_t)(value->integer != 0);
		break;
	case CSS_PROP_OVERFLOW_CLIP_MARGIN:
		/* A calculation below 0 is 0. */
		length = cascade_nonnegative(cascade_length(engine, value, style->font_size));
		style->clip_margin = length.unit == CSS_UNIT_PX ? length.value : 0.0f;
		style->clip_margin_box = (uint8_t)value->integer;
		break;
	case CSS_PROP_SVG_X:
	case CSS_PROP_SVG_Y:
	case CSS_PROP_SVG_CX:
	case CSS_PROP_SVG_CY:
		style->svg_geometry[property - CSS_PROP_SVG_X] = cascade_length(engine, value, style->font_size);
		break;
	case CSS_PROP_SVG_R:
	case CSS_PROP_SVG_RX:
	case CSS_PROP_SVG_RY:
		style->svg_geometry[property - CSS_PROP_SVG_X] = cascade_nonnegative(cascade_length(engine, value, style->font_size));
		break;
	case CSS_PROP_PERSPECTIVE:
		style->perspective = cascade_nonnegative(cascade_length_unheld(engine, value, style->font_size));
		break;
	case CSS_PROP_OFFSET_ROTATE:
		/* reverse is auto turned half round. */
		style->offset_rotate_fixed = value->keyword == 0;
		style->offset_rotate = value->number + (value->keyword == 2 ? 180.0f : 0.0f);
		break;
	case CSS_PROP_OFFSET_PATH:
		/* A path, or none. */
		style->offset_path = NULL;
		if (value->kind == CSS_VALUE_OFFSET_PATH && value->offset_path != NULL)
			style->offset_path = cascade_offset_path(engine, value->offset_path, style->font_size);
		break;
	case CSS_PROP_OFFSET_DISTANCE:
		style->offset_distance = cascade_length(engine, value, style->font_size);
		break;
	case CSS_PROP_OFFSET_POSITION_X:
	case CSS_PROP_OFFSET_POSITION_Y:
		/* normal and auto are keywords of both axes; a position has a length on each. */
		if (value->kind == CSS_VALUE_KEYWORD) {
			style->offset_position_kind = value->keyword;
			memset(style->offset_position, 0, sizeof(style->offset_position));
		} else {
			style->offset_position_kind = 2;
			style->offset_position[property - CSS_PROP_OFFSET_POSITION_X] = cascade_length(engine, value, style->font_size);
		}
		break;
	case CSS_PROP_OFFSET_ANCHOR_X:
	case CSS_PROP_OFFSET_ANCHOR_Y:
		if (value->kind == CSS_VALUE_KEYWORD) {
			style->offset_anchor_set = 0;
			memset(style->offset_anchor, 0, sizeof(style->offset_anchor));
		} else {
			style->offset_anchor_set = 1;
			style->offset_anchor[property - CSS_PROP_OFFSET_ANCHOR_X] = cascade_length(engine, value, style->font_size);
		}
		break;
	case CSS_PROP_SHAPE_IMAGE_THRESHOLD:
		style->shape_threshold = value->number;
		break;
	case CSS_PROP_VERTICAL_ALIGN:
		/* A keyword, or a length that raises the box by it. */
		if (value->kind == CSS_VALUE_KEYWORD) {
			style->vertical_align = value->keyword;
		} else {
			style->vertical_align = CSS_VALIGN_LENGTH;
			/* The percentages are of the element's own line height, which min(), max() and clamp() compare too. */
			style->vertical_offset = cascade_length_on(engine, value, style->font_size, engine->work.line_px);
		}

		/* The alignment is set. */
		break;
	case CSS_PROP_CONTENT:
		/* A list of items, or none (normal and none). */
		style->content_kind = CSS_CONTENT_NONE;
		style->content = NULL;
		if (value->kind == CSS_VALUE_CONTENT) {
			/* Kept in the engine's arena: the declaration's own arena may end with this cascade. */
			style->content = cascade_keep_content(engine, value->content);
			if (style->content != NULL)
				style->content_kind = CSS_CONTENT_LIST;
		}

		/* The content is set. */
		break;
	case CSS_PROP_QUOTES:
		/* auto is NULL; none is a list without strings. */
		style->quotes = NULL;
		if (value->kind == CSS_VALUE_QUOTES && value->quotes != NULL)
			style->quotes = cascade_keep_quotes(engine, value->quotes);
		break;
	case CSS_PROP_COUNTER_RESET:
		style->counter_reset = cascade_keep_counters(engine, value);
		break;
	case CSS_PROP_COUNTER_INCREMENT:
		style->counter_increment = cascade_keep_counters(engine, value);
		break;
	case CSS_PROP_COUNTER_SET:
		style->counter_set = cascade_keep_counters(engine, value);
		break;
	default:
		break;
	}
	cascade_svg_target(style, NULL, property);
}

/*
 * Finds or adds a list of filters as a shared value, with the drop shadows whose bits are in current (the ones that were
 * currentcolor where the list came from) currentcolor again: the element resolves them against its own color.
 */
static int
cascade_inherit_filters(
	struct css_engine *engine,
	const struct css_filter *list,
	int count,
	unsigned current,
	const struct css_filter **items)
{
	struct css_filter kept[CSS_FILTERS];
	int index;

	/* A list with no such drop shadow is the value it is. */
	if (current == 0U || list == NULL)
		return cascade_intern_filters(engine, list, count, items);
	if (count > CSS_FILTERS)
		count = CSS_FILTERS;
	cascade_filters_copy(kept, list, count);
	for (index = 0; index < count; index++) {
		if ((current & (1U << index)) != 0U)
			kept[index].color = CSS_CURRENT_COLOR;
	}
	return cascade_intern_filters(engine, kept, count, items);
}

/* Finds or adds a list of box shadows the same way, with the shadows whose bits are in current currentcolor again. */
static int
cascade_inherit_shadows(
	struct css_engine *engine,
	const struct css_shadow *list,
	int count,
	unsigned current,
	const struct css_shadow **items)
{
	struct css_shadow kept[CSS_SHADOWS];
	int index;

	/* A list with no such shadow is the value it is. */
	if (current == 0U || list == NULL || count <= 0)
		return cascade_intern_shadows(engine, list, count, items);
	if (count > CSS_SHADOWS)
		count = CSS_SHADOWS;
	memset(kept, 0, sizeof(kept));
	memcpy(kept, list, (size_t)count * sizeof(kept[0]));
	for (index = 0; index < count; index++) {
		if ((current & (1U << index)) != 0U)
			kept[index].color = CSS_CURRENT_COLOR;
	}
	return cascade_intern_shadows(engine, kept, count, items);
}

/*
 * Copies one property's computed value from another style.  A color that was currentcolor there is currentcolor again
 * (the keyword is the computed value), so that the element resolves it against its own color.
 */
static void
cascade_inherit(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_style *parent,
	int property)
{
	const struct css_track *items;
	const struct css_filter *filters;
	const struct css_transform_op *transforms;
	const struct css_shadow *shadows;
	int error;

	/* The property's field or fields. */
	switch (property) {
	case CSS_PROP_DISPLAY:
		style->display = parent->display;
		style->display_root = parent->display_root;
		style->ruby = parent->ruby;
		break;
	case CSS_PROP_POSITION:
		style->position = parent->position;
		break;
	case CSS_PROP_FLOAT:
		style->float_side = parent->float_side;
		break;
	case CSS_PROP_CLEAR:
		style->clear = parent->clear;
		break;
	case CSS_PROP_OVERFLOW:
		style->overflow_x = parent->overflow_x;
		style->overflow_y = parent->overflow_y;
		break;
	case CSS_PROP_OVERFLOW_X:
		style->overflow_x = parent->overflow_x;
		break;
	case CSS_PROP_OVERFLOW_Y:
		style->overflow_y = parent->overflow_y;
		break;
	case CSS_PROP_VISIBILITY:
		style->visibility = parent->visibility;
		break;
	case CSS_PROP_BOX_SIZING:
		style->box_sizing = parent->box_sizing;
		break;
	case CSS_PROP_BOX_DECORATION_BREAK:
		style->box_decoration_break = parent->box_decoration_break;
		break;
	case CSS_PROP_CONTENT_VISIBILITY:
		style->content_visibility = parent->content_visibility;
		break;
	case CSS_PROP_CONTENT:
		style->content_kind = parent->content_kind;
		style->content = parent->content;
		break;
	case CSS_PROP_QUOTES:
		style->quotes = parent->quotes;
		break;
	case CSS_PROP_COUNTER_RESET:
		style->counter_reset = parent->counter_reset;
		break;
	case CSS_PROP_COUNTER_INCREMENT:
		style->counter_increment = parent->counter_increment;
		break;
	case CSS_PROP_COUNTER_SET:
		style->counter_set = parent->counter_set;
		break;
	case CSS_PROP_FLEX_DIRECTION:
		style->flex_direction = parent->flex_direction;
		break;
	case CSS_PROP_FLEX_WRAP:
		style->flex_wrap = parent->flex_wrap;
		break;
	case CSS_PROP_JUSTIFY_CONTENT:
		style->justify_content = parent->justify_content;
		style->flex_keywords = (style->flex_keywords & ~1u) | (parent->flex_keywords & 1u);
		break;
	case CSS_PROP_JUSTIFY_ITEMS:
		style->justify_items = parent->justify_items;
		style->flex_keywords = (style->flex_keywords & ~0u) | (parent->flex_keywords & 0u);
		break;
	case CSS_PROP_ALIGN_ITEMS:
		style->align_items = parent->align_items;
		style->flex_keywords = (style->flex_keywords & ~4u) | (parent->flex_keywords & 4u);
		style->last_baselines = (style->last_baselines & ~4u) | (parent->last_baselines & 4u);
		break;
	case CSS_PROP_ALIGN_CONTENT:
		style->align_content = parent->align_content;
		style->flex_keywords = (style->flex_keywords & ~2u) | (parent->flex_keywords & 2u);
		break;
	case CSS_PROP_ALIGN_SELF:
		style->align_self = parent->align_self;
		style->flex_keywords = (style->flex_keywords & ~8u) | (parent->flex_keywords & 8u);
		style->last_baselines = (style->last_baselines & ~8u) | (parent->last_baselines & 8u);
		break;
	case CSS_PROP_JUSTIFY_SELF:
		style->justify_self = parent->justify_self;
		style->flex_keywords = (style->flex_keywords & ~0u) | (parent->flex_keywords & 0u);
		style->last_baselines = (style->last_baselines & ~0x100u) | (parent->last_baselines & 0x100u);
		break;
	case CSS_PROP_ROW_GAP:
		style->row_gap = parent->row_gap;
		break;
	case CSS_PROP_COLUMN_GAP:
		style->column_gap = parent->column_gap;
		break;
	case CSS_PROP_FLEX_GROW:
		style->flex_grow = parent->flex_grow;
		break;
	case CSS_PROP_FLEX_SHRINK:
		style->flex_shrink = parent->flex_shrink;
		break;
	case CSS_PROP_FLEX_BASIS:
		style->flex_basis = parent->flex_basis;
		break;
	case CSS_PROP_ORDER:
		style->order = parent->order;
		break;
	case CSS_PROP_VERTICAL_ALIGN:
		style->vertical_align = parent->vertical_align;
		style->vertical_offset = parent->vertical_offset;
		break;
	case CSS_PROP_RADIUS_TOP_LEFT_X:
	case CSS_PROP_RADIUS_TOP_LEFT_Y:
	case CSS_PROP_RADIUS_TOP_RIGHT_X:
	case CSS_PROP_RADIUS_TOP_RIGHT_Y:
	case CSS_PROP_RADIUS_BOTTOM_RIGHT_X:
	case CSS_PROP_RADIUS_BOTTOM_RIGHT_Y:
	case CSS_PROP_RADIUS_BOTTOM_LEFT_X:
	case CSS_PROP_RADIUS_BOTTOM_LEFT_Y:
		style->radius[(property - CSS_PROP_RADIUS_TOP_LEFT_X) / 2][(property - CSS_PROP_RADIUS_TOP_LEFT_X) % 2] =
		    parent->radius[(property - CSS_PROP_RADIUS_TOP_LEFT_X) / 2][(property - CSS_PROP_RADIUS_TOP_LEFT_X) % 2];
		break;
	case CSS_PROP_OPACITY:
		style->opacity = parent->opacity;
		break;
	case CSS_PROP_BOX_SHADOW:
		/* The parent's value through the table: a parent that is a layout box's style has its own copy. */
		error = cascade_inherit_shadows(engine, parent->shadows, parent->shadow_count, parent->current_shadows, &shadows);
		if (error == 0) {
			style->shadows = shadows;
			style->shadow_count = parent->shadow_count;
		}
		break;
	case CSS_PROP_TEXT_SHADOW:
		memcpy(style->text_shadows, parent->text_shadows, sizeof(style->text_shadows));
		style->text_shadow_count = parent->text_shadow_count;
		break;
	case CSS_PROP_OUTLINE_WIDTH:
		style->outline_width = parent->outline_width_cascaded;
		break;
	case CSS_PROP_TEXT_STROKE_WIDTH:
		style->text_stroke_width = parent->text_stroke_width;
		break;
	case CSS_PROP_TEXT_FILL_COLOR:
		style->text_fill_color = parent->text_fill_color;
		style->text_fill_set = parent->text_fill_set;
		break;
	case CSS_PROP_ACCENT_COLOR:
		style->accent_color = parent->accent_color;
		style->accent_set = parent->accent_set;
		break;
	case CSS_PROP_TEXT_STROKE_COLOR:
		style->text_stroke_color = parent->text_stroke_color;
		style->text_stroke_set = parent->text_stroke_set;
		break;
	case CSS_PROP_OUTLINE_STYLE:
		style->outline_style = parent->outline_style;
		break;
	case CSS_PROP_OUTLINE_COLOR:
		style->outline_color = (parent->current_colors & (1U << 5)) != 0U ? CSS_CURRENT_COLOR : parent->outline_color;
		break;
	case CSS_PROP_OUTLINE_OFFSET:
		style->outline_offset = parent->outline_offset;
		break;
	case CSS_PROP_CLIP_PATH:
		style->clip_url = parent->clip_url;
		style->clip_shape = parent->clip_shape;
		break;
	case CSS_PROP_CLIP:
		style->clip_rect = parent->clip_rect;
		memcpy(style->clip_edges, parent->clip_edges, sizeof(style->clip_edges));
		break;
	case CSS_PROP_SHAPE_OUTSIDE:
		style->shape_outside = parent->shape_outside;
		break;
	case CSS_PROP_SHAPE_MARGIN:
		style->shape_margin = parent->shape_margin;
		break;
	case CSS_PROP_SCROLL_MARGIN_TOP:
	case CSS_PROP_SCROLL_MARGIN_RIGHT:
	case CSS_PROP_SCROLL_MARGIN_BOTTOM:
	case CSS_PROP_SCROLL_MARGIN_LEFT:
		style->scroll_margin[property - CSS_PROP_SCROLL_MARGIN_TOP] = parent->scroll_margin[property - CSS_PROP_SCROLL_MARGIN_TOP];
		break;
	case CSS_PROP_SCROLL_PADDING_TOP:
	case CSS_PROP_SCROLL_PADDING_RIGHT:
	case CSS_PROP_SCROLL_PADDING_BOTTOM:
	case CSS_PROP_SCROLL_PADDING_LEFT:
		style->scroll_padding[property - CSS_PROP_SCROLL_PADDING_TOP] = parent->scroll_padding[property - CSS_PROP_SCROLL_PADDING_TOP];
		break;
	case CSS_PROP_COLUMN_RULE_WIDTH:
		style->column_rule_width = parent->column_rule_width;
		break;
	case CSS_PROP_COLUMN_RULE_STYLE:
		style->column_rule_style = parent->column_rule_style;
		break;
	case CSS_PROP_COLUMN_RULE_COLOR:
		style->column_rule_color = (parent->current_colors & (1U << 9)) != 0U ? CSS_CURRENT_COLOR : parent->column_rule_color;
		break;
	case CSS_PROP_CONTAIN_INTRINSIC_WIDTH:
	case CSS_PROP_CONTAIN_INTRINSIC_HEIGHT:
		style->contain_intrinsic[property - CSS_PROP_CONTAIN_INTRINSIC_WIDTH] = parent->contain_intrinsic[property - CSS_PROP_CONTAIN_INTRINSIC_WIDTH];
		style->contain_intrinsic_auto[property - CSS_PROP_CONTAIN_INTRINSIC_WIDTH] = parent->contain_intrinsic_auto[property - CSS_PROP_CONTAIN_INTRINSIC_WIDTH];
		break;
	case CSS_PROP_OVERFLOW_CLIP_MARGIN:
		style->clip_margin = parent->clip_margin;
		style->clip_margin_box = parent->clip_margin_box;
		break;
	case CSS_PROP_SVG_X:
	case CSS_PROP_SVG_Y:
	case CSS_PROP_SVG_CX:
	case CSS_PROP_SVG_CY:
	case CSS_PROP_SVG_R:
	case CSS_PROP_SVG_RX:
	case CSS_PROP_SVG_RY:
		style->svg_geometry[property - CSS_PROP_SVG_X] = parent->svg_geometry[property - CSS_PROP_SVG_X];
		break;
	case CSS_PROP_PERSPECTIVE:
		style->perspective = parent->perspective;
		break;
	case CSS_PROP_OFFSET_ROTATE:
		style->offset_rotate = parent->offset_rotate;
		style->offset_rotate_fixed = parent->offset_rotate_fixed;
		break;
	case CSS_PROP_OFFSET_PATH:
		style->offset_path = parent->offset_path;
		break;
	case CSS_PROP_OFFSET_DISTANCE:
		style->offset_distance = parent->offset_distance;
		break;
	case CSS_PROP_OFFSET_POSITION_X:
	case CSS_PROP_OFFSET_POSITION_Y:
		style->offset_position_kind = parent->offset_position_kind;
		style->offset_position[property - CSS_PROP_OFFSET_POSITION_X] = parent->offset_position[property - CSS_PROP_OFFSET_POSITION_X];
		break;
	case CSS_PROP_OFFSET_ANCHOR_X:
	case CSS_PROP_OFFSET_ANCHOR_Y:
		style->offset_anchor_set = parent->offset_anchor_set;
		style->offset_anchor[property - CSS_PROP_OFFSET_ANCHOR_X] = parent->offset_anchor[property - CSS_PROP_OFFSET_ANCHOR_X];
		break;
	case CSS_PROP_SHAPE_IMAGE_THRESHOLD:
		style->shape_threshold = parent->shape_threshold;
		break;
	case CSS_PROP_WIDTH:
		style->width = parent->width;
		style->anchor[CSS_ANCHOR_SLOT_WIDTH] = parent->anchor[CSS_ANCHOR_SLOT_WIDTH];
		break;
	case CSS_PROP_HEIGHT:
		style->height = parent->height;
		style->anchor[CSS_ANCHOR_SLOT_HEIGHT] = parent->anchor[CSS_ANCHOR_SLOT_HEIGHT];
		break;
	case CSS_PROP_MIN_WIDTH:
		style->min_width = parent->min_width;
		style->anchor[CSS_ANCHOR_SLOT_MIN_WIDTH] = parent->anchor[CSS_ANCHOR_SLOT_MIN_WIDTH];
		break;
	case CSS_PROP_MAX_WIDTH:
		style->max_width = parent->max_width;
		style->anchor[CSS_ANCHOR_SLOT_MAX_WIDTH] = parent->anchor[CSS_ANCHOR_SLOT_MAX_WIDTH];
		break;
	case CSS_PROP_MIN_HEIGHT:
		style->min_height = parent->min_height;
		style->anchor[CSS_ANCHOR_SLOT_MIN_HEIGHT] = parent->anchor[CSS_ANCHOR_SLOT_MIN_HEIGHT];
		break;
	case CSS_PROP_MAX_HEIGHT:
		style->max_height = parent->max_height;
		style->anchor[CSS_ANCHOR_SLOT_MAX_HEIGHT] = parent->anchor[CSS_ANCHOR_SLOT_MAX_HEIGHT];
		break;
	case CSS_PROP_MARGIN_TOP:
	case CSS_PROP_MARGIN_RIGHT:
	case CSS_PROP_MARGIN_BOTTOM:
	case CSS_PROP_MARGIN_LEFT:
		style->margin[property - CSS_PROP_MARGIN_TOP] = parent->margin[property - CSS_PROP_MARGIN_TOP];
		break;
	case CSS_PROP_PADDING_TOP:
	case CSS_PROP_PADDING_RIGHT:
	case CSS_PROP_PADDING_BOTTOM:
	case CSS_PROP_PADDING_LEFT:
		style->padding[property - CSS_PROP_PADDING_TOP] = parent->padding[property - CSS_PROP_PADDING_TOP];
		break;
	case CSS_PROP_TOP:
	case CSS_PROP_RIGHT:
	case CSS_PROP_BOTTOM:
	case CSS_PROP_LEFT:
		style->offset[property - CSS_PROP_TOP] = parent->offset[property - CSS_PROP_TOP];
		style->anchor[property - CSS_PROP_TOP] = parent->anchor[property - CSS_PROP_TOP];
		break;
	case CSS_PROP_ANCHOR_NAME:
		style->anchor_names = parent->anchor_names;
		break;
	case CSS_PROP_TRANSFORM_SET:
		style->transform_set = parent->transform_set;
		break;
	case CSS_PROP_POSITION_AREA:
		style->position_area = parent->position_area;
		break;
	case CSS_PROP_POSITION_TRY_FALLBACKS:
		style->position_try = parent->position_try;
		break;
	case CSS_PROP_POSITION_TRY_ORDER:
		style->position_try_order = parent->position_try_order;
		break;
	case CSS_PROP_POSITION_VISIBILITY:
		style->position_visibility = parent->position_visibility;
		break;
	case CSS_PROP_ANCHOR_SCOPE:
		style->anchor_scope = parent->anchor_scope;
		style->anchor_scope_all = parent->anchor_scope_all;
		break;
	case CSS_PROP_POSITION_ANCHOR:
		style->position_anchor = parent->position_anchor;
		style->position_anchor_kind = parent->position_anchor_kind;
		break;
	case CSS_PROP_VIEW_TRANSITION_NAME:
		style->view_transition_name = parent->view_transition_name;
		break;
	case CSS_PROP_VIEW_TRANSITION_CLASS:
		style->view_transition_class = parent->view_transition_class;
		break;
	case CSS_PROP_ZOOM:
		style->zoom = parent->zoom;
		break;
	case CSS_PROP_ANIMATION_NAME:
		style->animation_name = parent->animation_name;
		cascade_animation_inherit(engine, style, parent, property);
		break;
	case CSS_PROP_ANIMATION_DURATION:
		style->animation_duration = parent->animation_duration;
		cascade_animation_inherit(engine, style, parent, property);
		break;
	case CSS_PROP_ANIMATION_DELAY:
		style->animation_delay = parent->animation_delay;
		cascade_animation_inherit(engine, style, parent, property);
		break;
	case CSS_PROP_ANIMATION_PLAY_STATE:
		style->animation_paused = parent->animation_paused;
		cascade_animation_inherit(engine, style, parent, property);
		break;
	case CSS_PROP_ANIMATION_TIMING_FUNCTION:
		style->animation_timing = parent->animation_timing;
		cascade_animation_inherit(engine, style, parent, property);
		break;
	case CSS_PROP_MIX_BLEND_MODE:
		style->mix_blend_mode = parent->mix_blend_mode;
		break;
	case CSS_PROP_ANIMATION_ITERATION_COUNT:
		style->animation_iterations = parent->animation_iterations;
		cascade_animation_inherit(engine, style, parent, property);
		break;
	case CSS_PROP_ANIMATION_DIRECTION:
		style->animation_direction = parent->animation_direction;
		cascade_animation_inherit(engine, style, parent, property);
		break;
	case CSS_PROP_ISOLATION:
		style->isolation = parent->isolation;
		break;
	case CSS_PROP_BACKDROP_FILTER:
		error = cascade_inherit_filters(engine, parent->backdrop_filters, parent->backdrop_filter_count, parent->current_backdrops,
		    &filters);
		if (error == 0) {
			style->backdrop_filters = filters;
			style->backdrop_filter_count = parent->backdrop_filter_count;
		}
		break;
	case CSS_PROP_FILTER:
		error = cascade_inherit_filters(engine, parent->filters, parent->filter_count, parent->current_filters, &filters);
		if (error == 0) {
			style->filters = filters;
			style->filter_count = parent->filter_count;
		}
		break;
	case CSS_PROP_TRANSITION_PROPERTY:
		style->transition_property = parent->transition_property;
		break;
	case CSS_PROP_TRANSITION_DURATION:
		style->transition_duration = parent->transition_duration;
		break;
	case CSS_PROP_TRANSITION_DELAY:
		style->transition_delay = parent->transition_delay;
		break;
	case CSS_PROP_TRANSITION_TIMING_FUNCTION:
		style->transition_timing = parent->transition_timing;
		break;
	case CSS_PROP_TRANSITION_BEHAVIOR:
		style->transition_behavior = parent->transition_behavior;
		break;
	case CSS_PROP_ANIMATION_FILL_MODE:
		style->animation_fill_mode = parent->animation_fill_mode;
		break;
	case CSS_PROP_ANIMATION_COMPOSITION:
		style->animation_composition = parent->animation_composition;
		break;
	case CSS_PROP_Z_INDEX:
		style->z_index = parent->z_index;
		style->z_index_auto = parent->z_index_auto;
		break;
	case CSS_PROP_BORDER_TOP_WIDTH:
	case CSS_PROP_BORDER_RIGHT_WIDTH:
	case CSS_PROP_BORDER_BOTTOM_WIDTH:
	case CSS_PROP_BORDER_LEFT_WIDTH:
		style->border_width[property - CSS_PROP_BORDER_TOP_WIDTH] = parent->border_width_cascaded[property - CSS_PROP_BORDER_TOP_WIDTH];
		break;
	case CSS_PROP_BORDER_TOP_STYLE:
	case CSS_PROP_BORDER_RIGHT_STYLE:
	case CSS_PROP_BORDER_BOTTOM_STYLE:
	case CSS_PROP_BORDER_LEFT_STYLE:
		style->border_style[property - CSS_PROP_BORDER_TOP_STYLE] = parent->border_style[property - CSS_PROP_BORDER_TOP_STYLE];
		break;
	case CSS_PROP_BORDER_TOP_COLOR:
	case CSS_PROP_BORDER_RIGHT_COLOR:
	case CSS_PROP_BORDER_BOTTOM_COLOR:
	case CSS_PROP_BORDER_LEFT_COLOR:
		style->border_color[property - CSS_PROP_BORDER_TOP_COLOR] =
		    (parent->current_colors & (1U << (property - CSS_PROP_BORDER_TOP_COLOR))) != 0U ? CSS_CURRENT_COLOR :
		    parent->border_color[property - CSS_PROP_BORDER_TOP_COLOR];
		break;
	case CSS_PROP_COLOR:
		style->color = parent->color;
		style->color_target = parent->color_target;
		break;
	case CSS_PROP_BACKGROUND_COLOR:
		style->background_color = (parent->current_colors & (1U << 4)) != 0U ? CSS_CURRENT_COLOR : parent->background_color;
		break;
	case CSS_PROP_BACKGROUND_IMAGE:
		style->background_image = parent->background_image;
		style->background_density = parent->background_density;
		style->background_gradient = parent->background_gradient;
		cascade_background_inherit(engine, style, parent, property);
		break;
	case CSS_PROP_BACKGROUND_REPEAT:
		style->background_repeat = parent->background_repeat;
		cascade_background_inherit(engine, style, parent, property);
		break;
	case CSS_PROP_BACKGROUND_CLIP:
		style->background_clip = parent->background_clip;
		cascade_background_inherit(engine, style, parent, property);
		break;
	case CSS_PROP_BACKGROUND_ATTACHMENT:
		style->background_attachment = parent->background_attachment;
		cascade_background_inherit(engine, style, parent, property);
		break;
	case CSS_PROP_BACKGROUND_POSITION_X:
	case CSS_PROP_BACKGROUND_POSITION_Y:
		style->background_position[property - CSS_PROP_BACKGROUND_POSITION_X] = parent->background_position[property - CSS_PROP_BACKGROUND_POSITION_X];
		cascade_background_inherit(engine, style, parent, property);
		break;
	case CSS_PROP_BACKGROUND_SIZE_WIDTH:
		style->background_size_keyword = parent->background_size_keyword;
		style->background_size[0] = parent->background_size[0];
		cascade_background_inherit(engine, style, parent, property);
		break;
	case CSS_PROP_BACKGROUND_SIZE_HEIGHT:
		style->background_size[1] = parent->background_size[1];
		cascade_background_inherit(engine, style, parent, property);
		break;
	case CSS_PROP_MASK_IMAGE:
		style->mask_image = parent->mask_image;
		style->mask_density = parent->mask_density;
		style->mask_gradient = parent->mask_gradient;
		break;
	case CSS_PROP_MASK_REPEAT:
		style->mask_repeat = parent->mask_repeat;
		break;
	case CSS_PROP_MASK_POSITION_X:
	case CSS_PROP_MASK_POSITION_Y:
		style->mask_position[property - CSS_PROP_MASK_POSITION_X] = parent->mask_position[property - CSS_PROP_MASK_POSITION_X];
		break;
	case CSS_PROP_MASK_SIZE_WIDTH:
		style->mask_size_keyword = parent->mask_size_keyword;
		style->mask_size[0] = parent->mask_size[0];
		break;
	case CSS_PROP_MASK_SIZE_HEIGHT:
		style->mask_size[1] = parent->mask_size[1];
		break;
	case CSS_PROP_BORDER_IMAGE_SOURCE:
	case CSS_PROP_BORDER_IMAGE_SLICE:
	case CSS_PROP_BORDER_IMAGE_WIDTH:
	case CSS_PROP_BORDER_IMAGE_OUTSET:
	case CSS_PROP_BORDER_IMAGE_REPEAT:
		/* One part of the parent's border image (the initial one gives the initial part). */
		cascade_border_image_inherit(engine, style, parent, property);
		break;
	case CSS_PROP_FONT_SIZE:
		style->font_size = cascade_parent_font(engine, parent);
		style->font_size_keyword = parent->font_size_keyword;
		break;
	case CSS_PROP_FONT_WEIGHT:
		style->font_weight = parent->font_weight;
		style->text_target.font_weight = parent->text_target.font_weight;
		break;
	case CSS_PROP_FONT_STYLE:
		style->font_italic = parent->font_italic;
		style->font_style = parent->font_style;
		style->font_oblique = parent->font_oblique;
		break;
	case CSS_PROP_FONT_FAMILY:
		style->generic_family = parent->generic_family;
		memcpy(style->families, parent->families, sizeof(style->families));
		style->family_count = parent->family_count;
		style->family_generics = parent->family_generics;
		break;
	case CSS_PROP_LINE_HEIGHT:
		style->line_height = parent->line_height;
		style->text_target.line_height = parent->text_target.line_height;
		break;
	case CSS_PROP_TEXT_ALIGN:
		style->text_align = parent->text_align;
		break;
	case CSS_PROP_TEXT_INDENT:
		style->text_indent = parent->text_indent;
		style->text_target.text_indent = parent->text_target.text_indent;
		break;
	case CSS_PROP_LETTER_SPACING:
		style->letter_spacing = parent->letter_spacing;
		style->text_target.letter_spacing = parent->text_target.letter_spacing;
		break;
	case CSS_PROP_WORD_SPACING:
		style->word_spacing = parent->word_spacing;
		style->text_target.word_spacing = parent->text_target.word_spacing;
		break;
	case CSS_PROP_TAB_SIZE:
		style->tab_size = parent->tab_size;
		break;
	case CSS_PROP_DIRECTION:
		style->direction = parent->direction;
		break;
	case CSS_PROP_UNICODE_BIDI:
		style->unicode_bidi = parent->unicode_bidi;
		break;
	case CSS_PROP_WRITING_MODE:
		style->writing_mode = parent->writing_mode;
		style->writing_sideways = parent->writing_sideways;
		break;
	case CSS_PROP_TEXT_ORIENTATION:
		style->text_orientation = parent->text_orientation;
		break;
	case CSS_PROP_CONTAINER_TYPE:
		style->container_type = parent->container_type;
		break;
	case CSS_PROP_TRANSFORM_LIST:
		error = cascade_intern_transforms(engine, parent->transform_ops, parent->transform_op_count, &transforms);
		if (error == 0) {
			style->transform_ops = transforms;
			style->transform_op_count = parent->transform_op_count;
		}
		break;
	case CSS_PROP_OBJECT_FIT:
		style->object_fit = parent->object_fit;
		break;
	case CSS_PROP_OBJECT_POSITION_X:
	case CSS_PROP_OBJECT_POSITION_Y:
		style->object_position[property - CSS_PROP_OBJECT_POSITION_X] = parent->object_position[property - CSS_PROP_OBJECT_POSITION_X];
		break;
	case CSS_PROP_ASPECT_RATIO:
		style->aspect_ratio = parent->aspect_ratio;
		break;
	case CSS_PROP_ASPECT_AUTO:
		style->aspect_auto = parent->aspect_auto;
		break;
	case CSS_PROP_TRANSFORM_ORIGIN_X:
	case CSS_PROP_TRANSFORM_ORIGIN_Y:
		style->transform_origin[property - CSS_PROP_TRANSFORM_ORIGIN_X] = parent->transform_origin[property - CSS_PROP_TRANSFORM_ORIGIN_X];
		break;
	case CSS_PROP_TRANSFORM_ORIGIN_Z:
		style->transform_origin_z = parent->transform_origin_z;
		break;
	case CSS_PROP_TRANSLATE_X:
	case CSS_PROP_TRANSLATE_Y:
		style->translate_own[property - CSS_PROP_TRANSLATE_X] = parent->translate_own[property - CSS_PROP_TRANSLATE_X];
		if (property == CSS_PROP_TRANSLATE_X)
			style->transform_own = (style->transform_own & ~CSS_OWN_TRANSLATE) | (parent->transform_own & CSS_OWN_TRANSLATE);
		break;
	case CSS_PROP_TRANSLATE_Z:
		style->translate_own_z = parent->translate_own_z;
		break;
	case CSS_PROP_ROTATE_X:
	case CSS_PROP_ROTATE_Y:
	case CSS_PROP_ROTATE_Z:
	case CSS_PROP_ROTATE_ANGLE:
		style->rotate_own[property - CSS_PROP_ROTATE_X] = parent->rotate_own[property - CSS_PROP_ROTATE_X];
		if (property == CSS_PROP_ROTATE_ANGLE)
			style->transform_own = (style->transform_own & ~CSS_OWN_ROTATE) | (parent->transform_own & CSS_OWN_ROTATE);
		break;
	case CSS_PROP_SCALE_X:
	case CSS_PROP_SCALE_Y:
	case CSS_PROP_SCALE_Z:
		style->scale_own[property - CSS_PROP_SCALE_X] = parent->scale_own[property - CSS_PROP_SCALE_X];
		if (property == CSS_PROP_SCALE_X)
			style->transform_own = (style->transform_own & ~CSS_OWN_SCALE) | (parent->transform_own & CSS_OWN_SCALE);
		break;
	case CSS_PROP_BORDER_SPACING_X:
	case CSS_PROP_BORDER_SPACING_Y:
		style->border_spacing[property - CSS_PROP_BORDER_SPACING_X] = parent->border_spacing[property - CSS_PROP_BORDER_SPACING_X];
		break;
	case CSS_PROP_BORDER_COLLAPSE:
		style->border_collapse = parent->border_collapse;
		break;
	case CSS_PROP_CAPTION_SIDE:
		style->caption_side = parent->caption_side;
		break;
	case CSS_PROP_TABLE_LAYOUT:
		style->table_layout = parent->table_layout;
		break;
	case CSS_PROP_COLUMN_COUNT:
		style->multicol_count = parent->multicol_count;
		break;
	case CSS_PROP_COLUMN_WIDTH:
		style->multicol_width = parent->multicol_width;
		break;
	case CSS_PROP_COLUMN_FILL:
		style->multicol_fill = parent->multicol_fill;
		break;
	case CSS_PROP_COLUMN_SPAN:
		style->multicol_span = parent->multicol_span;
		break;
	case CSS_PROP_BREAK_BEFORE:
		style->break_before = parent->break_before;
		break;
	case CSS_PROP_BREAK_AFTER:
		style->break_after = parent->break_after;
		break;
	case CSS_PROP_BREAK_INSIDE:
		style->break_inside = parent->break_inside;
		break;
	case CSS_PROP_GRID_TEMPLATE_COLUMNS:
		/*
		 * The parent's tracks as the engine's shared value (a parent that is a layout box points at its own copy,
		 * which a kept style must not).
		 */
		error = cascade_intern_tracks(engine, parent->columns, parent->column_count, &items);
		if (error == 0) {
			style->columns = items;
			style->column_count = parent->column_count;
		}
		style->column_repeat = parent->column_repeat;
		style->column_names = parent->column_names;
		style->column_subgrid = parent->column_subgrid;
		style->column_subgrid_names = parent->column_subgrid_names;
		style->column_declared = parent->column_declared;
		break;
	case CSS_PROP_GRID_TEMPLATE_ROWS:
		/* The parent's tracks as the engine's shared value. */
		error = cascade_intern_tracks(engine, parent->rows, parent->row_count, &items);
		if (error == 0) {
			style->rows = items;
			style->row_count = parent->row_count;
		}
		style->row_repeat = parent->row_repeat;
		style->row_names = parent->row_names;
		style->row_subgrid = parent->row_subgrid;
		style->row_subgrid_names = parent->row_subgrid_names;
		style->row_declared = parent->row_declared;
		break;
	case CSS_PROP_GRID_TEMPLATE_AREAS:
		style->areas = parent->areas;
		break;
	case CSS_PROP_GRID_AUTO_FLOW:
		style->grid_auto_flow = parent->grid_auto_flow;
		break;
	case CSS_PROP_GRID_AUTO_COLUMNS:
		/* The parent's implicit tracks as the engine's shared value. */
		error = cascade_intern_tracks(engine, parent->auto_columns, parent->auto_column_count, &items);
		if (error == 0) {
			style->auto_columns = items;
			style->auto_column_count = parent->auto_column_count;
		}
		break;
	case CSS_PROP_GRID_AUTO_ROWS:
		/* The parent's implicit tracks as the engine's shared value. */
		error = cascade_intern_tracks(engine, parent->auto_rows, parent->auto_row_count, &items);
		if (error == 0) {
			style->auto_rows = items;
			style->auto_row_count = parent->auto_row_count;
		}
		break;
	case CSS_PROP_GRID_COLUMN_START:
	case CSS_PROP_GRID_COLUMN_END:
		style->grid_column = parent->grid_column;
		break;
	case CSS_PROP_GRID_ROW_START:
	case CSS_PROP_GRID_ROW_END:
		style->grid_row = parent->grid_row;
		break;
	case CSS_PROP_CURSOR:
		style->cursor = parent->cursor;
		break;
	case CSS_PROP_POINTER_EVENTS:
		style->pointer_events = parent->pointer_events;
		break;
	case CSS_PROP_IMAGE_RENDERING:
		style->image_rendering = parent->image_rendering;
		break;
	case CSS_PROP_COLOR_SCHEME:
		style->color_scheme = parent->color_scheme;
		break;
	case CSS_PROP_ORPHANS:
		style->orphans = parent->orphans;
		style->orphans_target = parent->orphans_target;
		break;
	case CSS_PROP_WIDOWS:
		style->widows = parent->widows;
		style->widows_target = parent->widows_target;
		break;
	case CSS_PROP_TEXT_TRANSFORM:
		/* Explicit inheritance and initial/unset use the same native computed field. */
		style->text_transform = parent->text_transform;
		break;
	case CSS_PROP_TEXT_OVERFLOW:
		style->text_overflow = parent->text_overflow;
		break;
	case CSS_PROP_APPEARANCE:
		style->appearance = parent->appearance;
		break;
	case CSS_PROP_WORD_BREAK:
		style->word_break = parent->word_break;
		break;
	case CSS_PROP_OVERFLOW_WRAP:
		style->overflow_wrap = parent->overflow_wrap;
		break;
	case CSS_PROP_RUBY_POSITION:
		style->ruby_position = parent->ruby_position;
		break;
	case CSS_PROP_RUBY_ALIGN:
		style->ruby_align = parent->ruby_align;
		break;
	case CSS_PROP_RUBY_OVERHANG:
		style->ruby_overhang = parent->ruby_overhang;
		break;
	case CSS_PROP_WHITE_SPACE:
		style->white_space = parent->white_space;
		break;
	case CSS_PROP_TEXT_DECORATION_LINE:
		style->text_decoration_line = parent->text_decoration_line;
		style->underline = parent->underline;
		break;
	case CSS_PROP_TEXT_DECORATION_THICKNESS:
		style->text_decoration_thickness_kind = parent->text_decoration_thickness_kind;
		style->text_decoration_thickness = parent->text_decoration_thickness;
		break;
	case CSS_PROP_TEXT_DECORATION_STYLE:
		style->text_decoration_style = parent->text_decoration_style;
		break;
	case CSS_PROP_TEXT_DECORATION_SKIP_INK:
		style->text_decoration_skip_ink = parent->text_decoration_skip_ink;
		break;
	case CSS_PROP_TEXT_UNDERLINE_OFFSET:
		style->text_underline_offset = parent->text_underline_offset;
		break;
	case CSS_PROP_TEXT_DECORATION_COLOR:
		style->text_decoration_current_color = parent->text_decoration_current_color;
		style->text_decoration_color = parent->text_decoration_color;
		break;
	case CSS_PROP_LIST_STYLE_TYPE:
		style->list_style = parent->list_style;
		break;
	case CSS_PROP_LIST_STYLE_POSITION:
		style->list_style_inside = parent->list_style_inside;
		break;
	case CSS_PROP_CONTAIN:
		style->contain = parent->contain;
		break;
	case CSS_PROP_TOUCH_ACTION:
		style->touch_action = parent->touch_action;
		break;
	case CSS_PROP_FILL:
		style->fill_color = parent->fill_color;
		style->fill_kind = parent->fill_kind;
		style->fill_url = parent->fill_url;
		style->fill_url_fallback = parent->fill_url_fallback;
		break;
	case CSS_PROP_STROKE:
		style->stroke_color = parent->stroke_color;
		style->stroke_kind = parent->stroke_kind;
		style->stroke_url = parent->stroke_url;
		style->stroke_url_fallback = parent->stroke_url_fallback;
		break;
	case CSS_PROP_FILL_OPACITY:
		style->fill_opacity = parent->fill_opacity;
		break;
	case CSS_PROP_STROKE_OPACITY:
		style->stroke_opacity = parent->stroke_opacity;
		break;
	case CSS_PROP_STROKE_WIDTH:
		style->stroke_width = parent->stroke_width;
		break;
	case CSS_PROP_STROKE_LINECAP:
		style->stroke_linecap = parent->stroke_linecap;
		break;
	case CSS_PROP_STROKE_LINEJOIN:
		style->stroke_linejoin = parent->stroke_linejoin;
		break;
	case CSS_PROP_STROKE_MITERLIMIT:
		style->stroke_miterlimit = parent->stroke_miterlimit;
		break;
	case CSS_PROP_STOP_COLOR:
		style->stop_color = (parent->current_colors & (1U << 6)) != 0U ? CSS_CURRENT_COLOR : parent->stop_color;
		break;
	case CSS_PROP_STOP_OPACITY:
		style->stop_opacity = parent->stop_opacity;
		break;
	case CSS_PROP_FLOOD_COLOR:
		style->flood_color = (parent->current_colors & (1U << 7)) != 0U ? CSS_CURRENT_COLOR : parent->flood_color;
		break;
	case CSS_PROP_FLOOD_OPACITY:
		style->flood_opacity = parent->flood_opacity;
		break;
	case CSS_PROP_LIGHTING_COLOR:
		style->lighting_color = (parent->current_colors & (1U << 8)) != 0U ? CSS_CURRENT_COLOR : parent->lighting_color;
		break;
	case CSS_PROP_FILL_RULE:
		style->fill_rule = parent->fill_rule;
		break;
	case CSS_PROP_TEXT_ANCHOR:
		style->text_anchor = parent->text_anchor;
		break;
	case CSS_PROP_DOMINANT_BASELINE:
		style->dominant_baseline = parent->dominant_baseline;
		break;
	default:
		break;
	}
	cascade_svg_target(style, parent, property);
}

/* Stores an alignment keyword; flex-start and flex-end are start and end that remember how they were written. */
static void
cascade_align(
	struct css_style *style,
	unsigned bit,
	int *field,
	int keyword)
{
	style->flex_keywords &= ~(bit | (bit << 4));
	style->last_baselines &= ~bit;
	if ((keyword & 0x1000) != 0) {
		keyword &= ~0x1000;
		style->flex_keywords |= bit << 4;
	}
	if ((keyword & 0x2000) != 0) {
		keyword &= ~0x2000;
		style->last_baselines |= bit;
	}
	if (keyword == CSS_ALIGN_FLEX_START) {
		keyword = CSS_ALIGN_START;
		style->flex_keywords |= bit;
	} else if (keyword == CSS_ALIGN_FLEX_END) {
		keyword = CSS_ALIGN_END;
		style->flex_keywords |= bit;
	}
	*field = keyword;
}

/*
 * Converts a declared grid template into computed tracks:
 * lengths in pixels or percentages, fr shares, auto; none is no tracks.
 */
static void
cascade_tracks(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_value *value,
	const struct css_track **tracks,
	int *count,
	struct css_track_repeat *repeat)
{
	const struct css_declared_track *declared;
	const struct css_track *items;
	struct css_track built[CSS_TRACKS];
	struct css_track_repeat old_repeat;
	const struct css_track *old_tracks;
	size_t index;
	int old_count;
	int error;

	/* What the style held before, which stays when the shared value cannot be made. */
	old_tracks = *tracks;
	old_count = *count;
	memset(&old_repeat, 0, sizeof(old_repeat));
	if (repeat != NULL)
		old_repeat = *repeat;

	/* Anything but a list is no template. */
	memset(built, 0, sizeof(built));
	index = 0;
	if (repeat != NULL)
		memset(repeat, 0, sizeof(*repeat));

	/* Only parsed track lists can supply computed tracks. */
	if (value->kind == CSS_VALUE_TRACKS && value->tracks != NULL) {
		/* Copies the bounded auto-repeat descriptor before converting its pattern. */
		if (repeat != NULL && value->tracks->repeat_length > 0 &&
		    value->tracks->repeat_at + value->tracks->repeat_length <= CSS_TRACKS) {
			repeat->length = value->tracks->repeat_length;
			repeat->at = value->tracks->repeat_at;
			repeat->fit = value->tracks->repeat_fit;
			repeat->name_prefix = value->tracks->repeat_name_prefix;
			repeat->name_end = value->tracks->repeat_name_end;
		}

		/* Each track. */
		for (index = 0; index < value->tracks->count && index < CSS_TRACKS; index++) {
			/* Initializes one complete computed scalar track before resolving its breadths. */
			declared = &value->tracks->tracks[index];
			memset(&built[index], 0, sizeof(built[index]));
			built[index].kind = declared->kind;

			/* Preserve the explicit lower-bound rule as its individual lengths resolve below. */
			built[index].minimum_rule = declared->minimum_rule;
			built[index].maximum_rule = declared->maximum_rule;
			built[index].minimum.unit = CSS_UNIT_AUTO;

			/* Its size: an fr share, or a nonnegative resolved length. */
			if (declared->kind == CSS_TRACK_FR)
				built[index].fr = declared->size.number;

			/* Resolves the independent maximum without applying its used lower floor. */
			if (declared->kind == CSS_TRACK_LENGTH || declared->maximum_rule == CSS_TRACK_MAXIMUM_FIT_CONTENT) {
				built[index].size = cascade_length(engine, &declared->size, style->font_size);

				/* Negative computed lengths are range-clamped while intrinsic rules stay separate. */
				if (built[index].size.unit == CSS_UNIT_PX && built[index].size.value < 0)
					built[index].size.value = 0;

				/* Pure negative percentage fit limits have an immediately known nonnegative range. */
				if (declared->maximum_rule == CSS_TRACK_MAXIMUM_FIT_CONTENT &&
				    built[index].size.unit == CSS_UNIT_PERCENT &&
				    built[index].size.offset == 0 && built[index].size.value < 0)
					built[index].size.value = 0;

				/* Computed serialization retains the upper bound before native lower-floor normalization. */
				built[index].computed_maximum = built[index].size;
			}

			/* Its minimum, when minmax() gave a length, has the same range. */
			if (declared->minimum_kind == CSS_TRACK_LENGTH) {
				built[index].minimum = cascade_length(engine, &declared->minimum, style->font_size);

				/* The explicit lower length has the same nonnegative computed range. */
				if (built[index].minimum.unit == CSS_UNIT_PX && built[index].minimum.value < 0)
					built[index].minimum.value = 0;

				/* Existing native consumers retain their absolute lower-floor normalization. */
				if (declared->kind == CSS_TRACK_LENGTH &&
				    built[index].size.unit == CSS_UNIT_PX &&
				    built[index].minimum.unit == CSS_UNIT_PX &&
				    built[index].size.value < built[index].minimum.value)
					built[index].size = built[index].minimum;
			}
		}
	}

	/* The tracks as the engine's shared value; with no memory for it the style keeps what it had. */
	error = cascade_intern_tracks(engine, built, (int)index, &items);
	if (error != 0) {
		*tracks = old_tracks;
		*count = old_count;
		if (repeat != NULL)
			*repeat = old_repeat;
		return;
	}
	*tracks = items;
	*count = (int)index;
}

/*
 * The line names a declared grid template gives its lines, kept in the
 * engine's arena, or NULL when it names none (or there is no memory).
 */
static const struct css_line_names *
cascade_line_names(
	struct css_engine *engine,
	const struct css_value *value)
{
	const struct css_line_names *const *kept;
	const struct css_line_names *result;
	struct css_line_names *copy;
	size_t lines;
	size_t index;
	int error;

	/* Only a parsed track list with a name has names. */
	if (value->kind != CSS_VALUE_TRACKS || value->tracks == NULL)
		return NULL;
	if (!value->tracks->named)
		return NULL;

	/* The list of kept names is shared by the lanes of the engine: the lookup and the insert are one turn. */
	cascade_lock_enter(engine);
	result = NULL;

	/* A copy kept before with the same names. */
	lines = CSS_TRACKS + 1U;
	for (index = 0; index < engine->home->kept_names.count; index++) {
		kept = wb_vector_at(&engine->home->kept_names, index);
		if (memcmp(*kept, value->tracks->names, lines * sizeof(**kept)) == 0) {
			result = *kept;
			goto done;
		}
	}

	/* A new copy. */
	copy = cascade_arena_take(engine, lines * sizeof(*copy));
	if (copy == NULL)
		goto done;
	memcpy(copy, value->tracks->names, lines * sizeof(*copy));
	error = wb_vector_push(&engine->home->kept_names, &copy);
	if (error != 0)
		goto done;

	/* Succeeded: the names live as long as the engine. */
	result = copy;

done:
	cascade_lock_leave(engine);

	/* The names (NULL when it names none, or for no memory). */
	return result;
}

/* Whether a @position-try rule can set a property. */
static int
cascade_try_property(
	int property)
{
	return (property >= CSS_PROP_TOP && property <= CSS_PROP_LEFT) ||
	    (property >= CSS_PROP_WIDTH && property <= CSS_PROP_MAX_HEIGHT) ||
	    (property >= CSS_PROP_MARGIN_TOP && property <= CSS_PROP_MARGIN_LEFT) ||
	    property == CSS_PROP_POSITION_AREA || property == CSS_PROP_POSITION_ANCHOR ||
	    property == CSS_PROP_ALIGN_SELF || property == CSS_PROP_JUSTIFY_SELF ||
	    (property >= CSS_PROP_INSET_INLINE_START && property <= CSS_PROP_MAX_BLOCK_SIZE);
}

/*
 * Works out the styles of a style's position-try-fallbacks entries that
 * name a @position-try rule: the style with the rule's declarations of
 * the properties such a rule can set applied.
 */
static void
cascade_try_styles(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_style *parent)
{
	const struct css_try_rule *rule;
	const struct css_declaration *declaration;
	struct css_try_style result;
	struct css_style *copy;
	size_t index;
	int entry;
	int property;

	/* Only a style with fallbacks. */
	for (entry = 0; entry < CSS_TRY_ENTRIES; entry++)
		style->try_styles[entry] = NULL;
	if (style->position_try == NULL)
		return;
	copy = malloc(sizeof(*copy));
	if (copy == NULL)
		return;

	/* Each named entry. */
	for (entry = 0; entry < style->position_try->count; entry++) {
		if (style->position_try->entries[entry].name == NULL)
			continue;
		rule = cascade_try_rule(engine, style->position_try->entries[entry].name, style->try_tree);
		if (rule == NULL)
			continue;

		/* The style with the rule's declarations that a fallback can set (a value with var() takes the element's custom properties). */
		*copy = *style;
		for (index = 0; index < rule->declaration_count; index++) {
			declaration = &rule->declarations[index];
			property = declaration->property;
			if (property == CSS_PROP_PENDING) {
				struct css_declaration expanded[CASCADE_EXPANSION_MAX];
				struct css_parse parse;
				struct wb_arena scratch;
				struct wb_vector tokens;
				size_t made;
				size_t item;

				wb_arena_init(&scratch, 0);
				wb_vector_init(&tokens, sizeof(struct css_token));
				parse.heap = engine->heap;
				parse.arena = &scratch;
				made = 0;
				if (cascade_substitute(NULL, style->custom, style->custom, declaration->raw, declaration->raw_count, 0, &scratch, &tokens) == 0 &&
				    cascade_scheme_tokens(style, declaration, &scratch, &tokens) == 0 &&
				    css_parse_property(&parse, declaration->pending_property, tokens.items, tokens.count, expanded, &made) == 0) {
					for (item = 0; item < made; item++) {
						if (cascade_try_property(expanded[item].property))
							cascade_apply(engine, copy, parent, &expanded[item]);
					}
				}
				wb_vector_release(&tokens);
				wb_arena_release(&scratch);
				continue;
			}
			if (!cascade_try_property(property))
				continue;
			cascade_apply(engine, copy, parent, declaration);
		}

		/* What it sets, kept. */
		memset(&result, 0, sizeof(result));
		memcpy(result.offset, copy->offset, sizeof(result.offset));
		memcpy(result.margin, copy->margin, sizeof(result.margin));
		result.width = copy->width;
		result.height = copy->height;
		result.min_width = copy->min_width;
		result.min_height = copy->min_height;
		result.max_width = copy->max_width;
		result.max_height = copy->max_height;
		memcpy(result.anchor, copy->anchor, sizeof(result.anchor));
		result.position_area = copy->position_area;
		result.position_anchor = copy->position_anchor;
		result.justify_self = copy->justify_self;
		result.align_self = copy->align_self;
		style->try_styles[entry] = cascade_keep(engine, &result, sizeof(result));
	}
	free(copy);
}

/* A filter function of a kind that changes nothing: the amount of the identity, and a drop shadow of no offset, no blur and transparent. */
static struct css_filter
cascade_filter_neutral(
	int kind)
{
	struct css_filter neutral;

	memset(&neutral, 0, sizeof(neutral));
	neutral.kind = kind;
	if (kind == CSS_FILTER_BRIGHTNESS || kind == CSS_FILTER_CONTRAST || kind == CSS_FILTER_OPACITY ||
	    kind == CSS_FILTER_SATURATE)
		neutral.amount = 1.0f;
	return neutral;
}

/*
 * Mixes two filter lists by a share (0 to 1).  With no url, and functions of the same kinds where both lists have one, the shorter
 * list (none being the shortest) is filled with the neutral functions of the longer's kinds and each function mixes its amount, and a
 * drop shadow its offset, blur and color (currentcolor at both ends staying currentcolor); anything else switches halfway.
 */
static void
cascade_filter_mix(
	const struct css_filter *from,
	int from_count,
	const struct css_filter *to,
	int to_count,
	float share,
	const struct css_style *style,
	struct css_filter *out,
	int *count)
{
	const struct css_filter *longer;
	struct css_filter start;
	struct css_filter end;
	int shorter;
	int index;

	longer = from_count > to_count ? from : to;
	shorter = from_count < to_count ? from_count : to_count;
	*count = from_count > to_count ? from_count : to_count;
	for (index = 0; index < *count; index++) {
		if (longer[index].kind == CSS_FILTER_URL || (index < shorter && from[index].kind != to[index].kind))
			break;
	}
	if (index < *count) {
		*count = share < 0.5f ? from_count : to_count;
		for (index = 0; index < *count; index++)
			out[index] = share < 0.5f ? from[index] : to[index];
		return;
	}
	for (index = 0; index < *count; index++) {
		start = index < from_count ? from[index] : cascade_filter_neutral(to[index].kind);
		end = index < to_count ? to[index] : cascade_filter_neutral(from[index].kind);
		out[index] = start;
		out[index].amount = start.amount + (end.amount - start.amount) * share;
		if (start.kind != CSS_FILTER_DROP_SHADOW)
			continue;
		out[index].dx = start.dx + (end.dx - start.dx) * share;
		out[index].dy = start.dy + (end.dy - start.dy) * share;
		out[index].blur = start.blur + (end.blur - start.blur) * share;
		if (out[index].blur < 0.0f)
			out[index].blur = 0.0f;
		out[index].color = cascade_color_mix_current(start.color, end.color, share, style);
	}
}

void
css_animation_off(
	int off)
{
	cascade_animation_suppressed = off;
}

/*
 * The property whose bit a property (by its CSS name) has in a style's bits of the properties (css_style.animation_held, and those
 * css_engine_animated_properties gives).  A name the parser knows as a shorthand (transform, transform-origin, a corner's radius,
 * object-position, background-size) has that of its first longhand: those have no names of their own, so a keyframe declares them all
 * together (of grid-template and position-try, whose parts have names, a keyframe of a later part alone is not found).  -1 for an
 * unknown name.
 */
int
css_animation_property(
	const char *name)
{
	/* The names the engine reports that the parser does not know (the longhands of mask-position, by their prefixed names). */
	static const struct {
		const char *name;
		int property;
	} prefixed[] = {
		{ "-webkit-mask-position-x", CSS_PROP_MASK_POSITION_X },
		{ "-webkit-mask-position-y", CSS_PROP_MASK_POSITION_Y }
	};
	uint16_t units[64];
	struct css_token token;
	size_t length;
	size_t index;

	for (index = 0; index < sizeof(prefixed) / sizeof(prefixed[0]); index++) {
		if (strcmp(name, prefixed[index].name) == 0)
			return prefixed[index].property;
	}

	/* The name as the parser's token. */
	for (length = 0; name[length] != '\0'; length++) {
		if (length == sizeof(units) / sizeof(units[0]))
			return -1;
		units[length] = (uint16_t)(unsigned char)name[length];
	}
	memset(&token, 0, sizeof(token));
	token.text = units;
	token.length = length;
	return css_property_first_longhand(css_property_lookup(&token));
}

/* The bit a property (css_animation_property's) has in a style's bits of the properties: that of its group, or of the physical side a logical one names.  -1 for none. */
int
css_style_animation_key(
	const struct css_style *style,
	int property)
{
	return cascade_animation_held_key(style, property);
}

/* The bit a property (by its CSS name) has in a style's bits of the properties (css_animation_property's, css_style_animation_key's). */
int
css_style_animation_bit(
	const struct css_style *style,
	const char *name)
{
	return cascade_animation_held_key(style, css_animation_property(name));
}

/* Whether an !important declaration of the style's element sets a property (by its CSS name), which the element's animations then leave. */
int
css_style_animation_held(
	const struct css_style *style,
	const char *name)
{
	int key;

	key = css_style_animation_bit(style, name);
	if (key < 0)
		return 0;
	return (style->animation_held[key / 8] & (1U << (key % 8))) != 0;
}

int
css_animation_is_off(void)
{
	return cascade_animation_suppressed;
}

/*
 * Forbids (1) or allows (0) the calling thread to compute styles: a thread
 * that only lays out a tree's subtrees forbids it, and an assertion stops a
 * compute on it.  Reports what it was, to be put back.
 */
int
css_compute_forbid(
	int forbid)
{
	int before;

	before = cascade_compute_forbidden;
	cascade_compute_forbidden = 0;
	if (forbid)
		cascade_compute_forbidden = 1;
	return before;
}

/* Where the item of the text of a comma-separated list that an index falls on starts (the list repeats from its start; leading spaces skipped). */
static size_t
cascade_effect_item(
	const struct vm_string *text,
	int index)
{
	size_t at;
	size_t start;
	size_t items;
	size_t want;

	items = 1;
	for (at = 0; at < text->length; at++) {
		if (vm_string_at(text, at) == ',')
			items++;
	}
	want = (size_t)index % items;
	start = 0;
	for (at = 0; at < text->length && want > 0; at++) {
		if (vm_string_at(text, at) == ',') {
			want--;
			start = at + 1U;
		}
	}
	while (start < text->length && vm_string_at(text, start) == ' ')
		start++;
	return start;
}

/* How an item of the text of a comma-separated list of compositions composites: 0 replace, 1 add, 2 accumulate. */
static int
cascade_composite_item(
	const struct vm_string *text,
	int index)
{
	size_t start;

	if (text == NULL)
		return 0;
	start = cascade_effect_item(text, index);

	/* add and accumulate, without case: a longhand keeps the case it was written in. */
	if (start + 1U >= text->length || (vm_string_at(text, start) | 0x20) != 'a')
		return 0;
	return (vm_string_at(text, start + 1U) | 0x20) == 'd' ? 1 : 2;
}

/*
 * The progress through the keyframes (0 to 1) at which an animation is shown without a clock: a finite running one
 * as ended, a paused one at the start of the page's time (a running infinite one has none), with its iterations and direction.  Returns 0
 * when it has no effect there (it does not fill that way).
 */
static int
cascade_animation_settled(
	const struct css_animation *animation,
	float *progress)
{
	float at;
	long whole;
	int reverse;

	at = animation->duration > 0.0f ? -animation->delay / animation->duration : 0.0f;
	/* A running infinite one has no settled place without a clock: its start may hide what it blinks. */
	if (animation->iterations < 0.0f && !animation->paused)
		return 0;
	if (animation->iterations >= 0.0f && (!animation->paused || at >= animation->iterations)) {
		/* Ended: the end of the last iteration, or where a fractional count stops. */
		if (!animation->forwards)
			return 0;
		at = animation->iterations;
		whole = (long)at;
		at -= (float)whole;
		if (at == 0.0f && whole > 0) {
			at = 1.0f;
			whole--;
		}
	} else if (animation->duration <= 0.0f) {
		return 0;
	} else if (at < 0.0f) {
		/* Before its delay. */
		if (!animation->backwards)
			return 0;
		at = 0.0f;
		whole = 0;
	} else {
		whole = (long)at;
		at -= (float)whole;
	}
	reverse = animation->direction == 1 || (animation->direction == 2 && (whole & 1) != 0) ||
	    (animation->direction == 3 && (whole & 1) == 0);
	*progress = reverse ? 1.0f - at : at;
	return 1;
}

/*
 * The progress through the keyframes (0 to 1) of an animation that has run for some seconds by a clock of its own (a view
 * transition's, which holds a paused one at its start), with its delay, iterations, direction and fill.  Returns 0 when it has no
 * effect then.
 */
static int
cascade_animation_timed(
	const struct css_animation *animation,
	float seconds,
	float *progress)
{
	float at;
	long whole;
	int reverse;

	if (animation->paused)
		seconds = 0.0f;
	seconds -= animation->delay;
	if (seconds < 0.0f) {
		/* Before its delay. */
		if (!animation->backwards)
			return 0;
		at = 0.0f;
		whole = 0;
	} else if (animation->iterations >= 0.0f &&
	    (animation->duration <= 0.0f || seconds >= animation->duration * animation->iterations)) {
		/* Ended: the end of the last iteration, or where a fractional count stops. */
		if (!animation->forwards)
			return 0;
		at = animation->iterations;
		whole = (long)at;
		at -= (float)whole;
		if (at == 0.0f && whole > 0) {
			at = 1.0f;
			whole--;
		}
	} else if (animation->duration <= 0.0f) {
		return 0;
	} else {
		at = seconds / animation->duration;
		whole = (long)at;
		at -= (float)whole;
	}
	reverse = animation->direction == 1 || (animation->direction == 2 && (whole & 1) != 0) ||
	    (animation->direction == 3 && (whole & 1) == 0);
	*progress = reverse ? 1.0f - at : at;
	return 1;
}

/*
 * Applies the timing function of the keyframe an interval of an animation starts from to the share of the interval passed: the
 * keyframe's own animation-timing-function, else the animation's (which a missing keyframe at an end has).
 */
static float
cascade_animation_ease(
	const struct css_animation *animation,
	const struct css_keyframe *frame,
	float share)
{
	const struct css_declaration *declaration;
	const struct vm_string *timing;
	char text[96];
	size_t index;
	size_t length;

	timing = animation->timing;
	for (index = 0; frame != NULL && index < frame->declaration_count; index++) {
		declaration = &frame->declarations[index];
		if (declaration->property == CSS_PROP_ANIMATION_TIMING_FUNCTION && declaration->value.kind == CSS_VALUE_KEYWORD)
			timing = declaration->value.keyword == 2 ? declaration->value.ident : NULL;
	}
	/* A script's animation (it has no name) eases linearly between keyframes that do not say otherwise; one of the style's eases. */
	if (timing == NULL)
		return animation->name == NULL ? share : css_timing_ease(share, NULL);
	length = timing->length < sizeof(text) - 1U ? timing->length : sizeof(text) - 1U;
	for (index = 0; index < length; index++)
		text[index] = (char)vm_string_at(timing, index);
	text[length] = '\0';
	return css_timing_ease(share, text);
}

/* How a keyframe's values composite onto the value under them: its animation-composition, else the animation's (0 replace, 1 add, 2 accumulate). */
static int
cascade_animation_composite(
	const struct css_animation *animation,
	const struct css_keyframe *frame)
{
	const struct css_declaration *declaration;
	size_t index;
	int composite;

	composite = animation->composite;
	for (index = 0; frame != NULL && index < frame->declaration_count; index++) {
		declaration = &frame->declarations[index];
		if (declaration->property == CSS_PROP_ANIMATION_COMPOSITION && declaration->value.kind == CSS_VALUE_KEYWORD)
			composite = cascade_composite_item(declaration->value.keyword == 2 ? declaration->value.ident : NULL, 0);
	}
	return composite;
}

/*
 * Applies an @keyframes rule's opacity at a progress, mixed between the keyframes around it (the style's own value for a missing end).
 * Returns whether a keyframe gave the opacity (the style's own value is left when none does).
 */
static int
cascade_animation_opacity(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_style *parent,
	const struct css_keyframes_rule *rule,
	const struct css_animation *animation,
	struct css_style *scratch,
	float progress)
{
	const struct css_keyframe *frame;
	const struct css_keyframe *from_frame;
	float from;
	float to;
	float from_offset;
	float to_offset;
	float share;
	size_t index;
	size_t declaration;
	int given;

	given = 0;
	from = style->opacity;
	to = style->opacity;
	from_offset = 0.0f;
	to_offset = 1.0f;
	from_frame = NULL;
	for (index = 0; index < rule->frame_count; index++) {
		frame = &rule->frames[index];
		for (declaration = 0; declaration < frame->declaration_count; declaration++) {
			if (frame->declarations[declaration].property != CSS_PROP_OPACITY || cascade_animation_held(engine, style, CSS_PROP_OPACITY))
				continue;
			given = 1;
			*scratch = *style;
			cascade_apply(engine, scratch, parent, &frame->declarations[declaration]);
			if (cascade_animation_composite(animation, frame) != 0)
				scratch->opacity += style->opacity;
			if (frame->offset <= progress && frame->offset >= from_offset) {
				from_offset = frame->offset;
				from_frame = frame;
				from = scratch->opacity;
			}
			if (frame->offset >= progress && frame->offset <= to_offset) {
				to_offset = frame->offset;
				to = scratch->opacity;
			}
		}
	}
	share = to_offset > from_offset ? (progress - from_offset) / (to_offset - from_offset) : 0.0f;
	share = cascade_animation_ease(animation, from_frame, share);
	style->opacity = from + (to - from) * share;
	if (style->opacity < 0.0f)
		style->opacity = 0.0f;
	if (style->opacity > 1.0f)
		style->opacity = 1.0f;
	return given;
}

/* The motion channel (transform, translate or scale) an @keyframes declaration's property belongs to; -1 for any other. */
static int
cascade_animation_channel_of(
	int property)
{
	switch (property) {
	case CSS_PROP_TRANSFORM_SET:
	case CSS_PROP_TRANSFORM_LIST:
		return CSS_MOTION_TRANSFORM;
	case CSS_PROP_TRANSLATE_X:
	case CSS_PROP_TRANSLATE_Y:
	case CSS_PROP_TRANSLATE_Z:
		return CSS_MOTION_TRANSLATE;
	case CSS_PROP_SCALE_X:
	case CSS_PROP_SCALE_Y:
	case CSS_PROP_SCALE_Z:
		return CSS_MOTION_SCALE;
	default:
		return -1;
	}
}

/* The property that stands for a property's whole channel or group in the animations (the first of it); -1 for none. */
static int
cascade_animation_key(
	int property)
{
	if (property < 0 || property >= CSS_PROP_COUNT)
		return -1;
	if (property >= CSS_PROP_ROTATE_X && property <= CSS_PROP_ROTATE_ANGLE)
		return CSS_PROP_ROTATE_X;
	switch (cascade_animation_channel_of(property)) {
	case CSS_MOTION_TRANSFORM:
		return CSS_PROP_TRANSFORM_SET;
	case CSS_MOTION_TRANSLATE:
		return CSS_PROP_TRANSLATE_X;
	case CSS_MOTION_SCALE:
		return CSS_PROP_SCALE_X;
	default:
		return property;
	}
}

/* The bit of the held properties a property has in a style: a logical one that of the physical side it names in the style's writing mode. */
static int
cascade_animation_held_key(
	const struct css_style *style,
	int property)
{
	return cascade_animation_key(cascade_margin_property(property, style->writing_mode, style->direction, style->writing_sideways));
}

/* Whether an !important declaration of the element being styled sets a keyframe's property (or its channel or group; a logical property and its physical side are one): the animation leaves it. */
static int
cascade_animation_held(
	const struct css_engine *engine,
	const struct css_style *style,
	int property)
{
	int key;

	key = cascade_animation_held_key(style, property);
	if (engine->work.animation_held == NULL || key < 0)
		return 0;
	return (engine->work.animation_held[key / 8] & (1U << (key % 8))) != 0;
}

/*
 * Computes the style a keyframe gives for a channel (channel -1 is opacity): the style's own with the frame's declarations of the
 * channel applied.  Returns 0, writing nothing, for a frame that sets none of it.
 */
static int
cascade_animation_frame(
	struct css_engine *engine,
	const struct css_animation *animation,
	const struct css_style *style,
	const struct css_style *parent,
	const struct css_keyframe *frame,
	int channel,
	struct css_style *out)
{
	size_t declaration;
	int property;
	int has;
	int composite;

	has = 0;
	for (declaration = 0; declaration < frame->declaration_count; declaration++) {
		property = frame->declarations[declaration].property;
		if (channel < 0 ? property != CSS_PROP_OPACITY : cascade_animation_channel_of(property) != channel)
			continue;
		if (cascade_animation_held(engine, style, property))
			continue;
		if (!has)
			*out = *style;
		has = 1;
		cascade_apply(engine, out, parent, &frame->declarations[declaration]);
	}
	composite = has ? cascade_animation_composite(animation, frame) : 0;
	if (composite != 0 && channel < 0)
		out->opacity += style->opacity;
	else if (composite != 0)
		(void)cascade_motion_style_compose(engine, channel, composite == 2, style, out);
	return has;
}

/*
 * The part of a style's transform the layout acts on, as a matrix reduced to the translation and the scale: the scale only when
 * the matrix is a plain scale with positive factors (anything else, a turn or a flip, the layout does not use).
 */
static void
cascade_animation_effect(
	const struct css_style *style,
	float width,
	float height,
	float *out)
{
	struct css_matrix matrix;

	css_transform_own_matrix(style, width, height, &matrix);
	out[0] = matrix.e;
	out[1] = matrix.f;
	out[2] = 1.0f;
	out[3] = 1.0f;
	if (css_matrix_is_scale(&matrix) && matrix.a > 0.0f && matrix.d > 0.0f) {
		out[2] = matrix.a;
		out[3] = matrix.d;
	}
}

/*
 * Whether a channel (-1 is opacity) shows the same in two styles: for the transforms, the part of the matrix the layout acts on (the
 * translation, and the scale when it is a plain one), so that a spinner that only turns asks for frames at the lower rate of a turn
 * (2: the values differ only there; 1: they are the same).  A length in a transform may be a percentage of the box, so the two
 * styles are compared in two sizes of box.
 */
static int
cascade_animation_same(
	int channel,
	const struct css_style *a,
	const struct css_style *b)
{
	float left[4];
	float right[4];
	int index;

	if (channel < 0)
		return a->opacity == b->opacity;
	if (css_motion_style_equal(channel, a, b))
		return 1;
	cascade_animation_effect(a, 100.0f, 100.0f, left);
	cascade_animation_effect(b, 100.0f, 100.0f, right);
	for (index = 0; index < 4; index++) {
		if (left[index] != right[index])
			return 0;
	}
	cascade_animation_effect(a, 37.0f, 53.0f, left);
	cascade_animation_effect(b, 37.0f, 53.0f, right);
	for (index = 0; index < 4; index++) {
		if (left[index] != right[index])
			return 0;
	}
	return 2;
}

/*
 * Finds what an @keyframes rule makes of a channel (-1 is opacity): whether the values its keyframes give change over the animation
 * (they are not all the same, the style's own standing in for a missing 0% or 100%), and, for a channel and a progress to apply, the
 * value between the keyframes around the progress, mixed into the style by the timing function of the keyframe before it.  Returns whether a keyframe sets the channel; *moves gets
 * whether its values change (1), or change only where the layout does not look (2: they turn).  work is three styles of room.
 */
static int
cascade_animation_motion(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_style *parent,
	const struct css_keyframes_rule *rule,
	const struct css_animation *animation,
	struct css_style *work,
	struct css_style *scratch,
	int channel,
	int apply,
	float progress,
	int *moves)
{
	struct css_style *from;
	struct css_style *to;
	struct css_style *ref;
	const struct css_keyframe *frame;
	const struct css_keyframe *from_frame;
	float from_offset;
	float to_offset;
	float share;
	size_t index;
	int at_start;
	int at_end;
	int found_from;
	int found_to;
	int have_ref;
	int sets;
	int moved;
	int same;

	from = &work[0];
	to = &work[1];
	ref = &work[2];

	/* Which keyframes set it, and whether the animation's ends are among them. */
	sets = 0;
	at_start = 0;
	at_end = 0;
	for (index = 0; index < rule->frame_count; index++) {
		frame = &rule->frames[index];
		if (!cascade_animation_frame(engine, animation, style, parent, frame, channel, scratch))
			continue;
		sets = 1;
		if (frame->offset <= 0.0f)
			at_start = 1;
		if (frame->offset >= 1.0f)
			at_end = 1;
	}
	*moves = 0;
	if (!sets)
		return 0;

	/* The style's own value is the value of an end no keyframe sets. */
	have_ref = 0;
	if (!at_start || !at_end) {
		*ref = *style;
		have_ref = 1;
	}
	*from = *style;
	*to = *style;
	from_offset = 0.0f;
	to_offset = 1.0f;
	found_from = 0;
	found_to = 0;
	from_frame = NULL;
	moved = 0;
	for (index = 0; index < rule->frame_count; index++) {
		frame = &rule->frames[index];
		if (!cascade_animation_frame(engine, animation, style, parent, frame, channel, scratch))
			continue;
		if (!have_ref) {
			*ref = *scratch;
			have_ref = 1;
		} else {
			same = cascade_animation_same(channel, ref, scratch);
			if (same == 0)
				moved = 1;
			else if (same == 2 && moved == 0)
				moved = 2;
		}
		if (!apply)
			continue;
		if (frame->offset <= progress && (!found_from || frame->offset >= from_offset)) {
			from_offset = frame->offset;
			found_from = 1;
			from_frame = frame;
			*from = *scratch;
		}
		if (frame->offset >= progress && (!found_to || frame->offset < to_offset)) {
			to_offset = frame->offset;
			found_to = 1;
			*to = *scratch;
		}
	}
	*moves = moved;
	if (apply) {
		share = to_offset > from_offset ? (progress - from_offset) / (to_offset - from_offset) : 0.0f;
		if (share < 0.0f)
			share = 0.0f;
		if (share > 1.0f)
			share = 1.0f;
		share = cascade_animation_ease(animation, from_frame, share);

		/* With no memory for the shared value the style keeps its own. */
		(void)cascade_motion_style_mix(engine, channel, from, to, share, style);
	}
	return 1;
}

/*
 * Whether a keyframe of an @keyframes rule sets a filter, a backdrop-filter, grid tracks or another property the cascade mixes after
 * the clock (1), or of those only the rotate, which turns (2).
 */
static int
cascade_animation_paints(
	const struct css_keyframes_rule *rule)
{
	size_t index;
	size_t declaration;
	int property;
	int turns;

	turns = 0;
	for (index = 0; index < rule->frame_count; index++) {
		for (declaration = 0; declaration < rule->frames[index].declaration_count; declaration++) {
			property = rule->frames[index].declarations[declaration].property;
			if (property == CSS_PROP_CUSTOM || property == CSS_PROP_FILTER || property == CSS_PROP_BACKDROP_FILTER ||
			    property == CSS_PROP_GRID_TEMPLATE_COLUMNS || property == CSS_PROP_GRID_TEMPLATE_ROWS)
				return 1;
			if (cascade_animation_group(property) == CSS_PROP_ROTATE_X)
				turns = 2;
			else if (cascade_animation_group(property) >= 0)
				return 1;
		}
	}
	return turns;
}

/* The properties of the motions' table (each has a transition channel), by the names it knows them. */
static const struct {
	int property;
	const char *name;
} cascade_motion_properties[] = {
	{ CSS_PROP_WIDTH, "width" },
	{ CSS_PROP_HEIGHT, "height" },
	{ CSS_PROP_MIN_WIDTH, "min-width" },
	{ CSS_PROP_MAX_WIDTH, "max-width" },
	{ CSS_PROP_MIN_HEIGHT, "min-height" },
	{ CSS_PROP_MAX_HEIGHT, "max-height" },
	{ CSS_PROP_MARGIN_TOP, "margin-top" },
	{ CSS_PROP_MARGIN_RIGHT, "margin-right" },
	{ CSS_PROP_MARGIN_BOTTOM, "margin-bottom" },
	{ CSS_PROP_MARGIN_LEFT, "margin-left" },
	{ CSS_PROP_PADDING_TOP, "padding-top" },
	{ CSS_PROP_PADDING_RIGHT, "padding-right" },
	{ CSS_PROP_PADDING_BOTTOM, "padding-bottom" },
	{ CSS_PROP_PADDING_LEFT, "padding-left" },
	{ CSS_PROP_TOP, "top" },
	{ CSS_PROP_RIGHT, "right" },
	{ CSS_PROP_BOTTOM, "bottom" },
	{ CSS_PROP_LEFT, "left" },
	{ CSS_PROP_FLEX_BASIS, "flex-basis" },
	{ CSS_PROP_FLEX_GROW, "flex-grow" },
	{ CSS_PROP_FLEX_SHRINK, "flex-shrink" },
	{ CSS_PROP_ORDER, "order" },
	{ CSS_PROP_GRID_TEMPLATE_COLUMNS, "grid-template-columns" },
	{ CSS_PROP_GRID_TEMPLATE_ROWS, "grid-template-rows" },
	{ CSS_PROP_BORDER_TOP_WIDTH, "border-top-width" },
	{ CSS_PROP_BORDER_RIGHT_WIDTH, "border-right-width" },
	{ CSS_PROP_BORDER_BOTTOM_WIDTH, "border-bottom-width" },
	{ CSS_PROP_BORDER_LEFT_WIDTH, "border-left-width" },
	{ CSS_PROP_OUTLINE_WIDTH, "outline-width" },
	{ CSS_PROP_OUTLINE_OFFSET, "outline-offset" },
	{ CSS_PROP_BORDER_TOP_COLOR, "border-top-color" },
	{ CSS_PROP_BORDER_RIGHT_COLOR, "border-right-color" },
	{ CSS_PROP_BORDER_BOTTOM_COLOR, "border-bottom-color" },
	{ CSS_PROP_BORDER_LEFT_COLOR, "border-left-color" },
	{ CSS_PROP_OUTLINE_COLOR, "outline-color" },
	{ CSS_PROP_ROW_GAP, "row-gap" },
	{ CSS_PROP_COLUMN_GAP, "column-gap" },
	{ CSS_PROP_Z_INDEX, "z-index" },
	{ CSS_PROP_TEXT_DECORATION_COLOR, "text-decoration-color" },
	{ CSS_PROP_COLOR, "color" },
	{ CSS_PROP_BACKGROUND_COLOR, "background-color" },
	{ CSS_PROP_STROKE_WIDTH, "stroke-width" },
	{ CSS_PROP_FILL, "fill" },
	{ CSS_PROP_STROKE, "stroke" },
	{ CSS_PROP_FILL_OPACITY, "fill-opacity" },
	{ CSS_PROP_STROKE_OPACITY, "stroke-opacity" },
	{ CSS_PROP_STROKE_MITERLIMIT, "stroke-miterlimit" },
	{ CSS_PROP_STOP_COLOR, "stop-color" },
	{ CSS_PROP_STOP_OPACITY, "stop-opacity" },
	{ CSS_PROP_FLOOD_COLOR, "flood-color" },
	{ CSS_PROP_FLOOD_OPACITY, "flood-opacity" },
	{ CSS_PROP_LIGHTING_COLOR, "lighting-color" },
	{ CSS_PROP_LINE_HEIGHT, "line-height" },
	{ CSS_PROP_TEXT_INDENT, "text-indent" },
	{ CSS_PROP_LETTER_SPACING, "letter-spacing" },
	{ CSS_PROP_WORD_SPACING, "word-spacing" },
	{ CSS_PROP_PERSPECTIVE, "perspective" },
	{ CSS_PROP_FONT_SIZE, "font-size" },
	{ CSS_PROP_FONT_WEIGHT, "font-weight" },
	{ CSS_PROP_ORPHANS, "orphans" },
	{ CSS_PROP_WIDOWS, "widows" },
	{ CSS_PROP_VISIBILITY, "visibility" },
	{ CSS_PROP_BOX_SHADOW, "box-shadow" },
	{ CSS_PROP_TEXT_SHADOW, "text-shadow" },
	{ CSS_PROP_FILTER, "filter" },
	{ CSS_PROP_COLUMN_COUNT, "column-count" },
	{ CSS_PROP_SHAPE_MARGIN, "shape-margin" },
	{ CSS_PROP_CLIP, "clip" },
	{ CSS_PROP_COLUMN_WIDTH, "column-width" },
	{ CSS_PROP_RADIUS_TOP_LEFT_X, "border-top-left-radius" },
	{ CSS_PROP_RADIUS_TOP_LEFT_Y, "border-top-left-radius" },
	{ CSS_PROP_RADIUS_TOP_RIGHT_X, "border-top-right-radius" },
	{ CSS_PROP_RADIUS_TOP_RIGHT_Y, "border-top-right-radius" },
	{ CSS_PROP_RADIUS_BOTTOM_RIGHT_X, "border-bottom-right-radius" },
	{ CSS_PROP_RADIUS_BOTTOM_RIGHT_Y, "border-bottom-right-radius" },
	{ CSS_PROP_RADIUS_BOTTOM_LEFT_X, "border-bottom-left-radius" },
	{ CSS_PROP_RADIUS_BOTTOM_LEFT_Y, "border-bottom-left-radius" }
};

/*
 * Adds to a set of css_motions_animation_apply's the channels an @keyframes rule gives (a logical property by its physical side)
 * that the clock does not mark: the properties of cascade_motion_properties' table, which the cascade mixes after the clock, and
 * the opacity, transform, translate and scale an !important declaration holds, which the animation leaves.  A transition neither
 * follows them nor starts on them while it has an effect (each channel has a bit of its own).
 */
static void
cascade_animation_given_mask(
	const struct css_engine *engine,
	const struct css_style *style,
	const struct css_keyframes_rule *rule,
	struct css_motion_mask *mask)
{
	size_t index;
	size_t declaration;
	size_t at;
	int property;
	int channel;

	for (index = 0; index < rule->frame_count; index++) {
		for (declaration = 0; declaration < rule->frames[index].declaration_count; declaration++) {
			property = cascade_margin_property(rule->frames[index].declarations[declaration].property, style->writing_mode,
			    style->direction, style->writing_sideways);
			if (property == CSS_PROP_OPACITY || cascade_animation_channel_of(property) >= 0) {
				if (!cascade_animation_held(engine, style, property))
					continue;
				css_motion_mask_add(mask, property == CSS_PROP_OPACITY ? CSS_MOTION_OPACITY_CHANNEL : cascade_animation_channel_of(property));
				continue;
			}
			for (at = 0; at < sizeof(cascade_motion_properties) / sizeof(cascade_motion_properties[0]); at++) {
				if (cascade_motion_properties[at].property == property)
					break;
			}
			if (at == sizeof(cascade_motion_properties) / sizeof(cascade_motion_properties[0]))
				continue;
			channel = css_motion_channel(cascade_motion_properties[at].name);
			if (channel >= 0)
				css_motion_mask_add(mask, channel);
		}
	}
}

/* Tells whether a property a keyframe gives is one that is only painted, which a pseudo-element's box can take (css_style_paint_fits tells of the values). */
static int
cascade_animation_painted(
	int property)
{
	/* The background's layers and the corners' radii, by their places in the list of the properties. */
	if (property >= CSS_PROP_BACKGROUND_IMAGE && property <= CSS_PROP_BACKGROUND_SIZE_HEIGHT)
		return 1;
	if (property >= CSS_PROP_RADIUS_TOP_LEFT_X && property <= CSS_PROP_RADIUS_END_START_Y)
		return 1;

	/* The others. */
	switch (property) {
	case CSS_PROP_OPACITY:
	case CSS_PROP_COLOR:
	case CSS_PROP_BACKGROUND_COLOR:
	case CSS_PROP_BORDER_TOP_COLOR:
	case CSS_PROP_BORDER_RIGHT_COLOR:
	case CSS_PROP_BORDER_BOTTOM_COLOR:
	case CSS_PROP_BORDER_LEFT_COLOR:
	case CSS_PROP_BORDER_INLINE_START_COLOR:
	case CSS_PROP_BORDER_INLINE_END_COLOR:
	case CSS_PROP_BORDER_BLOCK_START_COLOR:
	case CSS_PROP_BORDER_BLOCK_END_COLOR:
	case CSS_PROP_BOX_SHADOW:
	case CSS_PROP_TEXT_SHADOW:
	case CSS_PROP_OUTLINE_WIDTH:
	case CSS_PROP_OUTLINE_STYLE:
	case CSS_PROP_OUTLINE_COLOR:
	case CSS_PROP_OUTLINE_OFFSET:
	case CSS_PROP_TEXT_DECORATION_COLOR:
		return 1;
	default:
		return 0;
	}
}

/* Tells whether an @keyframes rule sets a property that is not the transform (translate, scale, rotate) nor one that is only painted. */
static int
cascade_animation_unfollowed(
	const struct css_keyframes_rule *rule)
{
	size_t index;
	size_t declaration;
	int property;
	int channel;
	int group;
	int painted;

	/* Each declaration of each keyframe. */
	for (index = 0; index < rule->frame_count; index++) {
		for (declaration = 0; declaration < rule->frames[index].declaration_count; declaration++) {
			property = rule->frames[index].declarations[declaration].property;
			painted = cascade_animation_painted(property);
			if (painted || property == CSS_PROP_ANIMATION_TIMING_FUNCTION || property == CSS_PROP_ANIMATION_COMPOSITION)
				continue;
			channel = cascade_animation_channel_of(property);
			if (channel >= 0)
				continue;
			group = cascade_animation_group(property);
			if (group == CSS_PROP_ROTATE_X)
				continue;
			return 1;
		}
	}

	/* The transform and what is only painted alone. */
	return 0;
}

/*
 * Applies the opacity and the transform, translate and scale an @keyframes animation (the index of its name) gives by the page's
 * clock (the table of the element's motions keeps when the animation began), and tells the table whether the page is to go on asking
 * for frames.  *got gets whether the animation has an effect now and *progress where it is (for the properties the caller mixes).
 * The lengths it gives are marked to the table too, which the caller mixes, and the channels an !important declaration holds.
 * Returns 0, changing nothing, when it could not (no memory).
 */
static int
cascade_animation_clocked(
	struct css_engine *engine,
	struct dom_element *element,
	int pseudo,
	struct css_style *style,
	const struct css_style *parent,
	const struct css_keyframes_rule *rule,
	const struct css_animation *animation,
	int index,
	struct css_style *scratch,
	float *progress,
	int *got)
{
	struct css_style *work;
	int channel;
	struct css_motion_mask mask;
	int moves;
	int more;
	int unfollowed;

	/* The alternate cascade for a visited link is thrown away but its color, so it takes no part in the clock. */
	*got = 0;
	if (engine->work.visited_pass)
		return 1;
	work = malloc(3U * sizeof(*work));
	if (work == NULL)
		return 0;
	*got = css_motions_animation_progress(engine->motions, element, pseudo, index, animation, progress);

	/* Whether the opacity moves is read from the style before the keyframes change it. */
	(void)cascade_animation_motion(engine, style, parent, rule, animation, work, scratch, -1, 0, 0.0f, &moves);
	moves |= cascade_animation_paints(rule);
	memset(&mask, 0, sizeof(mask));
	for (channel = 0; channel < CSS_MOTION_CHANNELS; channel++) {
		if (cascade_animation_motion(engine, style, parent, rule, animation, work, scratch, channel, *got, *progress, &more) && *got)
			css_motion_mask_add(&mask, channel);
		moves |= more;
	}
	if (*got && cascade_animation_opacity(engine, style, parent, rule, animation, scratch, *progress))
		css_motion_mask_add(&mask, CSS_MOTION_OPACITY_CHANNEL);
	if (*got)
		cascade_animation_given_mask(engine, style, rule, &mask);
	css_motions_animation_apply(engine->motions, element, pseudo, index, &mask, (moves & 1) != 0 ? 1 : moves);

	/* A pseudo-element's box takes a new transform and what is only painted without a layout, and nothing else. */
	if (*got && pseudo != CSS_PSEUDO_ELEMENT_NONE) {
		unfollowed = cascade_animation_unfollowed(rule);
		if (unfollowed)
			css_motions_animation_unfollowed(engine->motions, element, pseudo);
	}
	free(work);
	return 1;
}

/* The last @keyframes rule of a name (NULL when there is none). */
static const struct css_keyframes_rule *
cascade_keyframes_rule(
	const struct css_engine *engine,
	const struct vm_string *name)
{
	const struct cascade_sheet *sheets;
	const struct css_keyframes_rule *rule;
	size_t index;
	size_t at;

	rule = NULL;
	sheets = engine->sheets.items;
	for (index = 0; index < engine->sheets.count; index++) {
		if (sheets[index].sheet == NULL)
			continue;
		for (at = 0; at < sheets[index].sheet->keyframe_count; at++) {
			if (vm_string_equal(sheets[index].sheet->keyframes[at].name, name))
				rule = &sheets[index].sheet->keyframes[at];
		}
	}
	return rule;
}

/*
 * Whether an element's animation (the index of its name in its style) has an effect now by its clock in the page's motions (the page's
 * time, which a style computed before the time went on may not show yet): not before its delay without backwards fill, nor after its
 * end without forwards fill.  One with no clock counts.
 */
static int
cascade_animation_in_effect(
	const struct css_engine *engine,
	const struct dom_element *element,
	int index,
	const struct css_animation *animation)
{
	double elapsed;
	double time;

	if (engine->motions == NULL || !css_motions_animation_elapsed(engine->motions, element, index, &elapsed))
		return 1;
	time = elapsed - (double)animation->delay;
	if (time < 0.0)
		return animation->backwards;
	if (animation->duration > 0.0f && (animation->iterations < 0.0f || time < (double)animation->duration * (double)animation->iterations))
		return 1;
	return animation->forwards;
}

/*
 * Adds the bits (css_style_animation_bit's) of the properties the @keyframes animations of an element's style declare: to declared
 * those of every animation that has a rule, and to bits those of the animations that have an effect now by the element's clocks.
 * Gives whether it added one.
 */
int
css_engine_animated_properties(
	const struct css_engine *engine,
	const struct dom_element *element,
	const struct css_style *style,
	unsigned char bits[CSS_STYLE_HELD_BYTES],
	unsigned char declared[CSS_STYLE_HELD_BYTES])
{
	static const uint16_t unset_text[] = { 'u', 'n', 's', 'e', 't' };
	struct css_declaration longhands[CASCADE_EXPANSION_MAX];
	const struct css_keyframes_rule *rule;
	const struct css_keyframe *frame;
	struct css_animation animation;
	struct css_parse parse;
	struct css_token unset;
	struct wb_arena arena;
	size_t at;
	size_t declaration;
	size_t made;
	size_t item;
	int count;
	int index;
	int key;
	int added;
	int effect;

	if (!css_style_animates(style) || style->display == CSS_DISPLAY_NONE)
		return 0;

	/* A declaration that waits for var() declares every longhand of its property, as unset does. */
	wb_arena_init(&arena, 0);
	parse.heap = engine->heap;
	parse.arena = &arena;
	memset(&unset, 0, sizeof(unset));
	unset.type = CSS_TOKEN_IDENT;
	unset.text = unset_text;
	unset.length = 5;
	added = 0;
	count = css_animation_count(style);
	for (index = 0; index < count; index++) {
		css_animation_at(style, index, &animation);
		rule = animation.name != NULL ? cascade_keyframes_rule(engine, animation.name) : NULL;
		if (rule == NULL)
			continue;
		effect = cascade_animation_in_effect(engine, element, index, &animation);
		for (at = 0; at < rule->frame_count; at++) {
			frame = &rule->frames[at];
			for (declaration = 0; declaration < frame->declaration_count; declaration++) {
				made = 1;
				longhands[0].property = frame->declarations[declaration].property;
				if (longhands[0].property == CSS_PROP_PENDING) {
					made = 0;
					if (css_parse_property(&parse, frame->declarations[declaration].pending_property, &unset, 1, longhands, &made) != 0)
						made = 0;
				}
				for (item = 0; item < made; item++) {
					key = cascade_animation_held_key(style, longhands[item].property);
					if (key < 0)
						continue;
					declared[key / 8] |= (unsigned char)(1U << (key % 8));
					if (effect)
						bits[key / 8] |= (unsigned char)(1U << (key % 8));
					added = 1;
				}
			}
		}
	}
	wb_arena_release(&arena);
	return added;
}

/* The group a property of the keyframes is mixed in by cascade_animation_others (the rotate longhands are one); -1 for one mixed elsewhere or that a keyframe does not move. */
static int
cascade_animation_group(
	int property)
{
	if (property < 0 || property >= CSS_PROP_COUNT)
		return -1;
	if (property >= CSS_PROP_ROTATE_X && property <= CSS_PROP_ROTATE_ANGLE)
		return CSS_PROP_ROTATE_X;
	if (cascade_animation_channel_of(property) >= 0)
		return -1;
	if (property >= CSS_PROP_TRANSITION_PROPERTY && property <= CSS_PROP_ANIMATION_COMPOSITION)
		return -1;
	switch (property) {
	case CSS_PROP_OPACITY:
	case CSS_PROP_FILTER:
	case CSS_PROP_BACKDROP_FILTER:
	case CSS_PROP_GRID_TEMPLATE_COLUMNS:
	case CSS_PROP_GRID_TEMPLATE_ROWS:
	case CSS_PROP_DISPLAY:
	case CSS_PROP_POSITION:
	case CSS_PROP_FLOAT:
	case CSS_PROP_DIRECTION:
	case CSS_PROP_WRITING_MODE:
	case CSS_PROP_CONTENT:
	case CSS_PROP_QUOTES:
	case CSS_PROP_COUNTER_RESET:
	case CSS_PROP_COUNTER_INCREMENT:
	case CSS_PROP_COUNTER_SET:
	case CSS_PROP_TEXT_ORIENTATION:
	case CSS_PROP_UNICODE_BIDI:
	case CSS_PROP_ZOOM:
	case CSS_PROP_VIEW_TRANSITION_NAME:
	case CSS_PROP_VIEW_TRANSITION_CLASS:
	case CSS_PROP_ANIMATION_NAME:
	case CSS_PROP_ANIMATION_DURATION:
	case CSS_PROP_ANIMATION_DELAY:
	case CSS_PROP_ANIMATION_PLAY_STATE:
	case CSS_PROP_ANIMATION_TIMING_FUNCTION:
	case CSS_PROP_ANIMATION_ITERATION_COUNT:
	case CSS_PROP_ANIMATION_DIRECTION:
		return -1;
	case CSS_PROP_BACKGROUND_SIZE_HEIGHT:
		/* background-size is one value of a width and a height. */
		return CSS_PROP_BACKGROUND_SIZE_WIDTH;
	default:
		return property;
	}
}

/* Whether a keyframe sets a group of cascade_animation_others; with apply, applies its declarations of it to a style. */
static int
cascade_animation_group_frame(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_style *parent,
	const struct css_keyframe *frame,
	int group,
	int apply)
{
	size_t declaration;
	int has;

	has = 0;
	for (declaration = 0; declaration < frame->declaration_count; declaration++) {
		if (cascade_animation_group(frame->declarations[declaration].property) != group)
			continue;
		has = 1;
		if (!apply)
			return 1;
		cascade_apply(engine, style, parent, &frame->declarations[declaration]);
	}
	return has;
}

/* Mixes two colors with their channels premultiplied by the alpha. */
static uint32_t
cascade_color_mix(
	uint32_t a,
	uint32_t b,
	float t)
{
	float alpha_a;
	float alpha_b;
	float alpha;
	float value;
	uint32_t out;
	int shift;

	alpha_a = (float)(a >> 24) / 255.0f;
	alpha_b = (float)(b >> 24) / 255.0f;
	alpha = alpha_a + (alpha_b - alpha_a) * t;
	if (alpha <= 0.0f)
		return 0;
	if (alpha > 1.0f)
		alpha = 1.0f;
	out = (uint32_t)(alpha * 255.0f + 0.5f) << 24;
	for (shift = 0; shift <= 16; shift += 8) {
		value = (float)((a >> shift) & 0xffU) * alpha_a;
		value = (value + ((float)((b >> shift) & 0xffU) * alpha_b - value) * t) / alpha;
		if (value < 0.0f)
			value = 0.0f;
		if (value > 255.0f)
			value = 255.0f;
		out |= (uint32_t)(value + 0.5f) << shift;
	}
	return out;
}

/* A color of a style with currentcolor resolved to the style's color. */
static uint32_t
cascade_color_resolved(
	uint32_t color,
	const struct css_style *style)
{
	return color == CSS_CURRENT_COLOR ? style->color : color;
}

/* Two colors that may be currentcolor mixed at a share; currentcolor at both ends stays currentcolor, for the color the animations end with. */
static uint32_t
cascade_color_mix_current(
	uint32_t from,
	uint32_t to,
	float share,
	const struct css_style *style)
{
	if (from == CSS_CURRENT_COLOR && to == CSS_CURRENT_COLOR)
		return CSS_CURRENT_COLOR;
	return cascade_color_mix(cascade_color_resolved(from, style), cascade_color_resolved(to, style), share);
}

/* The length a property of a group sets (NULL for one that is not a length), and whether it is never negative. */
static struct css_length *
cascade_animation_length(
	struct css_style *style,
	int group,
	int *nonnegative)
{
	*nonnegative = 1;
	switch (group) {
	case CSS_PROP_WIDTH:
		return &style->width;
	case CSS_PROP_HEIGHT:
		return &style->height;
	case CSS_PROP_MIN_WIDTH:
		return &style->min_width;
	case CSS_PROP_MAX_WIDTH:
		return &style->max_width;
	case CSS_PROP_MIN_HEIGHT:
		return &style->min_height;
	case CSS_PROP_MAX_HEIGHT:
		return &style->max_height;
	case CSS_PROP_PADDING_TOP:
	case CSS_PROP_PADDING_RIGHT:
	case CSS_PROP_PADDING_BOTTOM:
	case CSS_PROP_PADDING_LEFT:
		return &style->padding[group - CSS_PROP_PADDING_TOP];
	case CSS_PROP_MARGIN_TOP:
	case CSS_PROP_MARGIN_RIGHT:
	case CSS_PROP_MARGIN_BOTTOM:
	case CSS_PROP_MARGIN_LEFT:
		*nonnegative = 0;
		return &style->margin[group - CSS_PROP_MARGIN_TOP];
	case CSS_PROP_TOP:
	case CSS_PROP_RIGHT:
	case CSS_PROP_BOTTOM:
	case CSS_PROP_LEFT:
		*nonnegative = 0;
		return &style->offset[group - CSS_PROP_TOP];
	case CSS_PROP_RADIUS_TOP_LEFT_X:
	case CSS_PROP_RADIUS_TOP_LEFT_Y:
	case CSS_PROP_RADIUS_TOP_RIGHT_X:
	case CSS_PROP_RADIUS_TOP_RIGHT_Y:
	case CSS_PROP_RADIUS_BOTTOM_RIGHT_X:
	case CSS_PROP_RADIUS_BOTTOM_RIGHT_Y:
	case CSS_PROP_RADIUS_BOTTOM_LEFT_X:
	case CSS_PROP_RADIUS_BOTTOM_LEFT_Y:
		return &style->radius[(group - CSS_PROP_RADIUS_TOP_LEFT_X) / 2][(group - CSS_PROP_RADIUS_TOP_LEFT_X) % 2];
	case CSS_PROP_ROW_GAP:
		return &style->row_gap;
	case CSS_PROP_COLUMN_GAP:
		return &style->column_gap;
	case CSS_PROP_STROKE_WIDTH:
		return &style->stroke_width;
	case CSS_PROP_LINE_HEIGHT:
		return &style->line_height;
	case CSS_PROP_LETTER_SPACING:
		*nonnegative = 0;
		return &style->letter_spacing;
	case CSS_PROP_WORD_SPACING:
		*nonnegative = 0;
		return &style->word_spacing;
	case CSS_PROP_TEXT_INDENT:
		*nonnegative = 0;
		return &style->text_indent;
	case CSS_PROP_VERTICAL_ALIGN:
		*nonnegative = 0;
		return &style->vertical_offset;
	case CSS_PROP_OBJECT_POSITION_X:
	case CSS_PROP_OBJECT_POSITION_Y:
		*nonnegative = 0;
		return &style->object_position[group - CSS_PROP_OBJECT_POSITION_X];
	case CSS_PROP_TRANSFORM_ORIGIN_X:
	case CSS_PROP_TRANSFORM_ORIGIN_Y:
		*nonnegative = 0;
		return &style->transform_origin[group - CSS_PROP_TRANSFORM_ORIGIN_X];
	case CSS_PROP_FLEX_BASIS:
		return &style->flex_basis;
	case CSS_PROP_SHAPE_MARGIN:
		return &style->shape_margin;
	case CSS_PROP_PERSPECTIVE:
		return &style->perspective;
	default:
		return NULL;
	}
}

/* The pixels a property of a group sets (NULL for one that is not a number of pixels), and whether it is never negative. */
static float *
cascade_animation_pixels(
	struct css_style *style,
	int group,
	int *nonnegative)
{
	*nonnegative = 1;
	switch (group) {
	case CSS_PROP_BORDER_TOP_WIDTH:
	case CSS_PROP_BORDER_RIGHT_WIDTH:
	case CSS_PROP_BORDER_BOTTOM_WIDTH:
	case CSS_PROP_BORDER_LEFT_WIDTH:
		return &style->border_width[group - CSS_PROP_BORDER_TOP_WIDTH];
	case CSS_PROP_OUTLINE_WIDTH:
		return &style->outline_width;
	case CSS_PROP_FONT_SIZE:
		return &style->font_size;
	case CSS_PROP_BORDER_SPACING_X:
	case CSS_PROP_BORDER_SPACING_Y:
		return &style->border_spacing[group - CSS_PROP_BORDER_SPACING_X];
	case CSS_PROP_OUTLINE_OFFSET:
		*nonnegative = 0;
		return &style->outline_offset;
	default:
		return NULL;
	}
}

/* The plain number a property of a group sets (NULL for one that is not), with the least and the most it may be. */
static float *
cascade_animation_number(
	struct css_style *style,
	int group,
	float *least,
	float *most)
{
	*least = 0.0f;
	*most = 1.0f;
	switch (group) {
	case CSS_PROP_FILL_OPACITY:
		return &style->fill_opacity;
	case CSS_PROP_STROKE_OPACITY:
		return &style->stroke_opacity;
	case CSS_PROP_STOP_OPACITY:
		return &style->stop_opacity;
	case CSS_PROP_FLOOD_OPACITY:
		return &style->flood_opacity;
	case CSS_PROP_STROKE_MITERLIMIT:
		/* At least 1, with no most. */
		*least = 1.0f;
		*most = FLT_MAX;
		return &style->stroke_miterlimit;
	case CSS_PROP_FLEX_GROW:
		/* Never negative, with no most. */
		*most = FLT_MAX;
		return &style->flex_grow;
	case CSS_PROP_FLEX_SHRINK:
		*most = FLT_MAX;
		return &style->flex_shrink;
	default:
		return NULL;
	}
}

/* Whether a style's value of a group is the length cascade_animation_length gives and not a keyword (of vertical-align). */
static int
cascade_animation_lengths(
	const struct css_style *style,
	int group)
{
	if (group == CSS_PROP_VERTICAL_ALIGN)
		return style->vertical_align == CSS_VALIGN_LENGTH;
	return 1;
}

/* The color of a paint that is a color, or CSS_CURRENT_COLOR for currentcolor (0 for none or a reference, which do not mix). */
static int
cascade_animation_paint(
	int kind,
	const struct vm_string *url,
	uint32_t color,
	uint32_t *out)
{
	if (url != NULL || (kind != CSS_PAINT_COLOR && kind != CSS_PAINT_CURRENT))
		return 0;
	*out = kind == CSS_PAINT_CURRENT ? CSS_CURRENT_COLOR : color;
	return 1;
}

/*
 * Mixes two box shadow lists at a share into a style: the shorter is made as long with transparent shadows of no size (inset as the
 * other's), and each pair mixes its lengths and color.  Returns 0, changing nothing, for a pair of which one is inset and the other not.
 */
static int
cascade_animation_shadows(
	struct css_intern *intern,
	const struct css_style *from,
	const struct css_style *to,
	float share,
	struct css_style *style)
{
	struct css_shadow built[CSS_SHADOWS];
	struct css_shadow pad;
	const struct css_shadow *a;
	const struct css_shadow *b;
	const struct css_shadow *items;
	int count;
	int index;

	count = from->shadow_count > to->shadow_count ? from->shadow_count : to->shadow_count;
	if (count > CSS_SHADOWS)
		count = CSS_SHADOWS;
	memset(built, 0, sizeof(built));
	for (index = 0; index < count; index++) {
		a = index < from->shadow_count ? &from->shadows[index] : NULL;
		b = index < to->shadow_count ? &to->shadows[index] : NULL;
		memset(&pad, 0, sizeof(pad));
		pad.inset = a != NULL ? a->inset : b->inset;
		if (a == NULL)
			a = &pad;
		if (b == NULL)
			b = &pad;
		if (a->inset != b->inset)
			return 0;
		built[index].x = a->x + (b->x - a->x) * share;
		built[index].y = a->y + (b->y - a->y) * share;
		built[index].blur = a->blur + (b->blur - a->blur) * share;
		if (built[index].blur < 0.0f)
			built[index].blur = 0.0f;
		built[index].spread = a->spread + (b->spread - a->spread) * share;
		built[index].color = cascade_color_mix_current(a->color, b->color, share, style);
		built[index].inset = a->inset;
	}
	if (css_intern_shadows(intern, built, count, &items) != 0)
		return 0;
	style->shadows = items;
	style->shadow_count = count;
	return 1;
}

/*
 * Mixes two text shadow lists at a share into a style: the shorter list is
 * padded with transparent shadows of no size, and each pair mixes its
 * offsets, blur and color.  Returns 0, changing nothing, when neither has one.
 */
static int
cascade_animation_text_shadow(
	const struct css_style *from,
	const struct css_style *to,
	float share,
	struct css_style *style)
{
	struct css_shadow built[CSS_SHADOWS];
	struct css_shadow pad;
	const struct css_shadow *a;
	const struct css_shadow *b;
	int count;
	int index;

	count = from->text_shadow_count > to->text_shadow_count ? from->text_shadow_count : to->text_shadow_count;
	if (count <= 0)
		return 0;
	memset(built, 0, sizeof(built));
	memset(&pad, 0, sizeof(pad));
	for (index = 0; index < count; index++) {
		a = index < from->text_shadow_count ? &from->text_shadows[index] : &pad;
		b = index < to->text_shadow_count ? &to->text_shadows[index] : &pad;
		built[index].x = a->x + (b->x - a->x) * share;
		built[index].y = a->y + (b->y - a->y) * share;
		built[index].blur = a->blur + (b->blur - a->blur) * share;
		if (built[index].blur < 0.0f)
			built[index].blur = 0.0f;
		built[index].color = cascade_color_mix_current(a->color, b->color, share, style);
	}
	memcpy(style->text_shadows, built, sizeof(style->text_shadows));
	style->text_shadow_count = count;
	return 1;
}

/* Adds two colors with their channels premultiplied by the alpha (the alpha held to 1). */
static uint32_t
cascade_color_add(
	uint32_t a,
	uint32_t b)
{
	float alpha_a;
	float alpha_b;
	float alpha;
	float value;
	uint32_t out;
	int shift;

	alpha_a = (float)(a >> 24) / 255.0f;
	alpha_b = (float)(b >> 24) / 255.0f;
	alpha = alpha_a + alpha_b;
	if (alpha <= 0.0f)
		return 0;
	if (alpha > 1.0f)
		alpha = 1.0f;
	out = (uint32_t)(alpha * 255.0f + 0.5f) << 24;
	for (shift = 0; shift <= 16; shift += 8) {
		value = ((float)((a >> shift) & 0xffU) * alpha_a + (float)((b >> shift) & 0xffU) * alpha_b) / alpha;
		if (value > 255.0f)
			value = 255.0f;
		out |= (uint32_t)(value + 0.5f) << shift;
	}
	return out;
}

/*
 * Composites the value a keyframe gives a group of cascade_animation_others in a style onto the style's own (the value under it) for
 * add and accumulate: the colors and lengths summed, a rotation about the same axis turned on.  The others are replaced.
 */
static void
cascade_animation_compose(
	struct css_engine *engine,
	int group,
	struct css_style *under,
	struct css_style *value)
{
	const struct css_shape *shape;
	struct css_length *length;
	struct css_length *below;
	float *pixels;
	float *number;
	float least;
	float most;
	int nonnegative;
	int index;

	/* A logical side is its physical one. */
	group = cascade_margin_property(group, value->writing_mode, value->direction, value->writing_sideways);
	switch (group) {
	case CSS_PROP_COLOR:
		value->color = cascade_color_add(under->color, value->color);
		return;
	case CSS_PROP_Z_INDEX:
		if (!under->z_index_auto && !value->z_index_auto)
			value->z_index = cascade_z_index_round((double)value->z_index + (double)under->z_index);
		return;
	case CSS_PROP_ORDER:
		value->order = cascade_z_index_round((double)value->order + (double)under->order);
		return;
	case CSS_PROP_ORPHANS:
		value->orphans = cascade_lines_round((double)value->orphans + (double)under->orphans);
		return;
	case CSS_PROP_WIDOWS:
		value->widows = cascade_lines_round((double)value->widows + (double)under->widows);
		return;
	case CSS_PROP_COLUMN_COUNT:
		/* auto (0) is not added to. */
		if (under->multicol_count != 0 && value->multicol_count != 0)
			value->multicol_count = cascade_column_count_round((double)value->multicol_count + (double)under->multicol_count);
		return;
	case CSS_PROP_COLUMN_WIDTH:
		/* auto (0) is not added to. */
		if (under->multicol_width > 0.0f && value->multicol_width > 0.0f)
			value->multicol_width += under->multicol_width;
		return;
	case CSS_PROP_BACKGROUND_COLOR:
		value->background_color = cascade_color_add(cascade_color_resolved(under->background_color, under),
		    cascade_color_resolved(value->background_color, value));
		return;
	case CSS_PROP_BORDER_TOP_COLOR:
	case CSS_PROP_BORDER_RIGHT_COLOR:
	case CSS_PROP_BORDER_BOTTOM_COLOR:
	case CSS_PROP_BORDER_LEFT_COLOR:
		index = group - CSS_PROP_BORDER_TOP_COLOR;
		value->border_color[index] = cascade_color_add(cascade_color_resolved(under->border_color[index], under),
		    cascade_color_resolved(value->border_color[index], value));
		return;
	case CSS_PROP_OUTLINE_COLOR:
		value->outline_color = cascade_color_add(cascade_color_resolved(under->outline_color, under),
		    cascade_color_resolved(value->outline_color, value));
		return;
	case CSS_PROP_ROTATE_X:
		if ((under->transform_own & CSS_OWN_ROTATE) == 0 || (value->transform_own & CSS_OWN_ROTATE) == 0 ||
		    memcmp(under->rotate_own, value->rotate_own, 3U * sizeof(float)) != 0)
			return;
		value->rotate_own[3] += under->rotate_own[3];
		return;
	case CSS_PROP_CLIP_PATH:
		/* A basic shape adds to one of the same kind; a reference does not add. */
		if (under->clip_url == NULL && value->clip_url == NULL &&
		    (shape = cascade_animation_shape(engine, under->clip_shape, value->clip_shape, 1.0f, 1)) != NULL)
			value->clip_shape = shape;
		return;
	case CSS_PROP_SHAPE_OUTSIDE:
		if ((shape = cascade_animation_shape(engine, under->shape_outside, value->shape_outside, 1.0f, 1)) != NULL)
			value->shape_outside = shape;
		return;
	case CSS_PROP_CLIP:
		/* rect()'s edges each add, when the edges that are auto are the same. */
		if (!under->clip_rect || !value->clip_rect)
			return;
		for (index = 0; index < 4; index++) {
			if ((under->clip_edges[index].unit == CSS_UNIT_AUTO) != (value->clip_edges[index].unit == CSS_UNIT_AUTO))
				return;
		}
		for (index = 0; index < 4; index++) {
			if (value->clip_edges[index].unit != CSS_UNIT_AUTO)
				(void)cascade_length_add(&engine->home->calc_holder, &under->clip_edges[index], &value->clip_edges[index]);
		}
		return;
	default:
		break;
	}
	pixels = cascade_animation_pixels(value, group, &nonnegative);
	if (pixels != NULL) {
		*pixels += *cascade_animation_pixels(under, group, &nonnegative);
		return;
	}
	number = cascade_animation_number(value, group, &least, &most);
	if (number != NULL) {
		/* Held in range when mixed. */
		*number += *cascade_animation_number(under, group, &least, &most);
		return;
	}
	length = cascade_animation_length(value, group, &nonnegative);
	below = cascade_animation_length(under, group, &nonnegative);
	if (length == NULL || !cascade_animation_lengths(under, group) || !cascade_animation_lengths(value, group))
		return;
	(void)cascade_length_add(&engine->home->calc_holder, below, length);
}

/* Adds a length under another to it (pixels, percentages and kept calculations; a percentage keeps the pixels in its offset).  Returns 0, changing nothing, for others. */
static int
cascade_length_add(
	struct css_calc_holder *holder,
	const struct css_length *below,
	struct css_length *length)
{
	if (below->unit == CSS_UNIT_CALC || below->unit == CSS_UNIT_CALC_MIX || length->unit == CSS_UNIT_CALC || length->unit == CSS_UNIT_CALC_MIX)
		return css_length_add_kept(below, length, 0, holder);
	if ((below->unit != CSS_UNIT_PX && below->unit != CSS_UNIT_PERCENT) || (length->unit != CSS_UNIT_PX && length->unit != CSS_UNIT_PERCENT))
		return 0;
	if (below->unit == length->unit) {
		length->value += below->value;
		length->offset += below->offset;
		return 1;
	}
	if (length->unit == CSS_UNIT_PX) {
		/* A percentage under a pixel length: a percentage whose pixels are both. */
		length->offset = length->value + below->offset;
		length->value = below->value;
		length->unit = CSS_UNIT_PERCENT;
		return 1;
	}
	length->offset += below->value;
	return 1;
}

/* Mixes two lengths of pixels, percentages or kept calculations at a share (a pixel length and a percentage mix as a percentage with the pixels in the offset).  Returns 0, writing nothing, for others. */
static int
cascade_length_mix(
	struct css_calc_holder *holder,
	const struct css_length *a,
	const struct css_length *b,
	float share,
	int nonnegative,
	struct css_length *out)
{
	struct css_length mixed;
	float percent_a;
	float percent_b;
	float pixels_a;
	float pixels_b;

	if (a->unit == CSS_UNIT_CALC || a->unit == CSS_UNIT_CALC_MIX || b->unit == CSS_UNIT_CALC || b->unit == CSS_UNIT_CALC_MIX)
		return css_length_mix_kept(a, b, share, nonnegative, 0, holder, out);
	if ((a->unit != CSS_UNIT_PX && a->unit != CSS_UNIT_PERCENT) || (b->unit != CSS_UNIT_PX && b->unit != CSS_UNIT_PERCENT))
		return 0;
	if (a->unit == b->unit) {
		mixed.unit = a->unit;
		mixed.value = a->value + (b->value - a->value) * share;
		mixed.offset = a->offset + (b->offset - a->offset) * share;
	} else {
		percent_a = a->unit == CSS_UNIT_PERCENT ? a->value : 0.0f;
		percent_b = b->unit == CSS_UNIT_PERCENT ? b->value : 0.0f;
		pixels_a = a->unit == CSS_UNIT_PERCENT ? a->offset : a->value;
		pixels_b = b->unit == CSS_UNIT_PERCENT ? b->offset : b->value;
		mixed.unit = CSS_UNIT_PERCENT;
		mixed.value = percent_a + (percent_b - percent_a) * share;
		mixed.offset = pixels_a + (pixels_b - pixels_a) * share;
	}
	if (nonnegative && mixed.value < 0.0f)
		mixed.value = 0.0f;
	*out = mixed;
	return 1;
}

/* Mixes two lengths of a basic shape at a share, or with add adds the first (the one under) to the second.  Returns 0 for others. */
static int
cascade_animation_shape_length(
	struct css_calc_holder *holder,
	const struct css_length *a,
	const struct css_length *b,
	float share,
	int add,
	int nonnegative,
	struct css_length *out)
{
	if (!add)
		return cascade_length_mix(holder, a, b, share, nonnegative, out);
	*out = *b;
	return cascade_length_add(holder, a, out);
}

/*
 * Mixes two basic shapes of the same kind and reference box at a share into a shape the engine keeps: each length of
 * circle(), ellipse(), inset() or polygon() (of as many vertices) mixed, the center from the start sides, a corner that is
 * not rounded zero.  With add, the first shape (the one under) is added to the second instead.  NULL, for the nearer
 * keyframe's, for a pair that does not mix (a radius keyword among them).
 */
static const struct css_shape *
cascade_animation_shape(
	struct css_engine *engine,
	const struct css_shape *a,
	const struct css_shape *b,
	float share,
	int add)
{
	struct css_shape shape;
	struct css_length (*points)[2];
	struct css_length zero;
	struct css_length center[2];
	unsigned index;
	int ok;
	int axis;
	int side;

	if (a == NULL || b == NULL || a->kind != b->kind || a->box != b->box)
		return NULL;
	/* The first shape's bytes (its padding zero too, for the comparison of kept copies), its lengths then mixed. */
	memcpy(&shape, a, sizeof(shape));
	ok = 1;
	zero = cascade_zero_length();
	switch (a->kind) {
	case CSS_SHAPE_CIRCLE:
	case CSS_SHAPE_ELLIPSE:
		for (axis = 0; axis < (a->kind == CSS_SHAPE_CIRCLE ? 1 : 2) && ok; axis++)
			ok = a->radius_keyword[axis] == 0 && b->radius_keyword[axis] == 0 &&
			    cascade_animation_shape_length(&engine->home->calc_holder, &a->radius[axis], &b->radius[axis], share, add, 1, &shape.radius[axis]);
		for (axis = 0; axis < 2 && ok; axis++) {
			/* An offset from the end side is 100% less it. */
			for (side = 0; side < 2; side++) {
				center[side] = (side == 0 ? a : b)->at[axis];
				if (!(side == 0 ? a : b)->at_end[axis] || (center[side].unit != CSS_UNIT_PX && center[side].unit != CSS_UNIT_PERCENT))
					continue;
				center[side].offset = center[side].unit == CSS_UNIT_PX ? -center[side].value : -center[side].offset;
				center[side].value = center[side].unit == CSS_UNIT_PX ? 100.0f : 100.0f - center[side].value;
				center[side].unit = CSS_UNIT_PERCENT;
			}
			ok = cascade_animation_shape_length(&engine->home->calc_holder, &center[0], &center[1], share, add, 0, &shape.at[axis]);
			shape.at_end[axis] = 0;
		}
		/* The center is written when either shape wrote one. */
		shape.at_given = a->at_given || b->at_given;
		break;
	case CSS_SHAPE_INSET:
		shape.rounded = a->rounded || b->rounded;
		for (side = 0; side < 4 && ok; side++) {
			ok = cascade_animation_shape_length(&engine->home->calc_holder, &a->inset[side], &b->inset[side], share, add, 0, &shape.inset[side]);
			for (axis = 0; axis < 2 && ok && shape.rounded; axis++)
				ok = cascade_animation_shape_length(&engine->home->calc_holder, a->rounded ? &a->round[side][axis] : &zero, b->rounded ? &b->round[side][axis] : &zero,
				    share, add, 1, &shape.round[side][axis]);
		}
		break;
	case CSS_SHAPE_POLYGON:
		if (a->point_count == 0 || a->point_count != b->point_count)
			return NULL;
		points = calloc(a->point_count, sizeof(*points));
		if (points == NULL)
			return NULL;
		for (index = 0; index < a->point_count && ok; index++) {
			for (axis = 0; axis < 2 && ok; axis++)
				ok = cascade_animation_shape_length(&engine->home->calc_holder, &a->points[index][axis], &b->points[index][axis], share, add, 0, &points[index][axis]);
		}
		shape.points = ok ? cascade_keep(engine, points, a->point_count * sizeof(*points)) : NULL;
		free(points);
		ok = shape.points != NULL;
		break;
	default:
		return NULL;
	}
	if (!ok)
		return NULL;
	return cascade_keep(engine, &shape, sizeof(shape));
}

/*
 * Mixes the value of a group of cascade_animation_others in two styles (the style's own with a keyframe's declarations applied) at a
 * share into a style.  Returns 0, changing nothing, for a value that does not mix (the caller takes the nearer keyframe's).
 */
static int
cascade_animation_mix(
	struct css_intern *intern,
	struct css_calc_holder *holder,
	int group,
	struct css_style *from,
	struct css_style *to,
	float share,
	struct css_style *style)
{
	struct css_length edges[4];
	struct css_length *length;
	struct css_length *target;
	struct css_length *a;
	struct css_length *b;
	float *pixels;
	float *pixels_from;
	float *pixels_to;
	float *number;
	float least;
	float most;
	uint32_t paint_a;
	uint32_t paint_b;
	int nonnegative;
	int index;
	int turns_a;
	int turns_b;

	/* A logical side is its physical one. */
	group = cascade_margin_property(group, style->writing_mode, style->direction, style->writing_sideways);
	switch (group) {
	case CSS_PROP_Z_INDEX:
		/* An integer, rounded; auto does not mix. */
		if (from->z_index_auto || to->z_index_auto)
			return 0;
		style->z_index = cascade_z_index_round((double)from->z_index + ((double)to->z_index - (double)from->z_index) * share);
		style->z_index_auto = 0;
		return 1;
	case CSS_PROP_ORDER:
		/* An integer, rounded like z-index's. */
		style->order = cascade_z_index_round((double)from->order + ((double)to->order - (double)from->order) * share);
		return 1;
	case CSS_PROP_ORPHANS:
		/* An integer of 1 or more, rounded. */
		style->orphans = cascade_lines_round((double)from->orphans + ((double)to->orphans - (double)from->orphans) * share);
		style->orphans_target = style->orphans;
		return 1;
	case CSS_PROP_WIDOWS:
		style->widows = cascade_lines_round((double)from->widows + ((double)to->widows - (double)from->widows) * share);
		style->widows_target = style->widows;
		return 1;
	case CSS_PROP_COLUMN_COUNT:
		/* An integer, rounded; auto (0) does not mix. */
		if (from->multicol_count == 0 || to->multicol_count == 0)
			return 0;
		style->multicol_count = cascade_column_count_round((double)from->multicol_count +
		    ((double)to->multicol_count - (double)from->multicol_count) * share);
		return 1;
	case CSS_PROP_COLUMN_WIDTH:
		/* Pixels, never negative; auto (0) does not mix. */
		if (from->multicol_width <= 0.0f || to->multicol_width <= 0.0f)
			return 0;
		style->multicol_width = fmaxf(0.0f, from->multicol_width + (to->multicol_width - from->multicol_width) * share);
		return 1;
	case CSS_PROP_STOP_COLOR:
		style->stop_color = cascade_color_mix_current(from->stop_color, to->stop_color, share, style);
		return 1;
	case CSS_PROP_FLOOD_COLOR:
		style->flood_color = cascade_color_mix_current(from->flood_color, to->flood_color, share, style);
		return 1;
	case CSS_PROP_LIGHTING_COLOR:
		style->lighting_color = cascade_color_mix_current(from->lighting_color, to->lighting_color, share, style);
		return 1;
	case CSS_PROP_VISIBILITY:
		/* Between visible and another value it is visible, but at the ends. */
		if (from->visibility != 0 && to->visibility != 0)
			return 0;
		style->visibility = share <= 0.0f ? from->visibility : share >= 1.0f ? to->visibility : 0;
		return 1;
	case CSS_PROP_COLOR:
		style->color = cascade_color_mix(from->color, to->color, share);
		style->color_target = style->color;
		return 1;
	case CSS_PROP_BACKGROUND_COLOR:
		style->background_color = cascade_color_mix_current(from->background_color, to->background_color, share, style);
		return 1;
	case CSS_PROP_BORDER_TOP_COLOR:
	case CSS_PROP_BORDER_RIGHT_COLOR:
	case CSS_PROP_BORDER_BOTTOM_COLOR:
	case CSS_PROP_BORDER_LEFT_COLOR:
		index = group - CSS_PROP_BORDER_TOP_COLOR;
		style->border_color[index] = cascade_color_mix_current(from->border_color[index], to->border_color[index], share, style);
		return 1;
	case CSS_PROP_OUTLINE_COLOR:
		style->outline_color = cascade_color_mix_current(from->outline_color, to->outline_color, share, style);
		return 1;
	case CSS_PROP_TEXT_DECORATION_COLOR:
		if (from->text_decoration_current_color && to->text_decoration_current_color) {
			style->text_decoration_color = CSS_CURRENT_COLOR;
			style->text_decoration_current_color = 1;
			return 1;
		}
		style->text_decoration_color = cascade_color_mix(from->text_decoration_current_color ? style->color : from->text_decoration_color,
		    to->text_decoration_current_color ? style->color : to->text_decoration_color, share);
		style->text_decoration_current_color = 0;
		return 1;
	case CSS_PROP_TEXT_FILL_COLOR:
		if (!from->text_fill_set && !to->text_fill_set)
			return 0;
		style->text_fill_color = cascade_color_mix(from->text_fill_set ? from->text_fill_color : style->color,
		    to->text_fill_set ? to->text_fill_color : style->color, share);
		style->text_fill_set = 1;
		return 1;
	case CSS_PROP_ACCENT_COLOR:
		/* auto does not interpolate with a color. */
		if (!from->accent_set || !to->accent_set)
			return 0;
		style->accent_color = cascade_color_mix(from->accent_color != CSS_CURRENT_COLOR ? from->accent_color : style->color,
		    to->accent_color != CSS_CURRENT_COLOR ? to->accent_color : style->color, share);
		style->accent_set = 1;
		return 1;
	case CSS_PROP_TEXT_STROKE_COLOR:
		if (!from->text_stroke_set && !to->text_stroke_set)
			return 0;
		style->text_stroke_color = cascade_color_mix(from->text_stroke_set ? from->text_stroke_color : style->color,
		    to->text_stroke_set ? to->text_stroke_color : style->color, share);
		style->text_stroke_set = 1;
		return 1;
	case CSS_PROP_FILL:
		if (!cascade_animation_paint(from->fill_kind, from->fill_url, from->fill_color, &paint_a) ||
		    !cascade_animation_paint(to->fill_kind, to->fill_url, to->fill_color, &paint_b))
			return 0;
		style->fill_color = cascade_color_mix_current(paint_a, paint_b, share, style);
		style->fill_kind = style->fill_color == CSS_CURRENT_COLOR ? CSS_PAINT_CURRENT : CSS_PAINT_COLOR;
		style->fill_url = NULL;
		return 1;
	case CSS_PROP_STROKE:
		if (!cascade_animation_paint(from->stroke_kind, from->stroke_url, from->stroke_color, &paint_a) ||
		    !cascade_animation_paint(to->stroke_kind, to->stroke_url, to->stroke_color, &paint_b))
			return 0;
		style->stroke_color = cascade_color_mix_current(paint_a, paint_b, share, style);
		style->stroke_kind = style->stroke_color == CSS_CURRENT_COLOR ? CSS_PAINT_CURRENT : CSS_PAINT_COLOR;
		style->stroke_url = NULL;
		return 1;
	case CSS_PROP_BOX_SHADOW:
		return cascade_animation_shadows(intern, from, to, share, style);
	case CSS_PROP_TEXT_SHADOW:
		return cascade_animation_text_shadow(from, to, share, style);
	case CSS_PROP_CLIP:
		/* rect()'s edges each mix; an edge that is auto only with auto, and rect() not with auto. */
		if (!from->clip_rect || !to->clip_rect)
			return 0;
		for (index = 0; index < 4; index++) {
			if (from->clip_edges[index].unit == CSS_UNIT_AUTO || to->clip_edges[index].unit == CSS_UNIT_AUTO) {
				if (from->clip_edges[index].unit != to->clip_edges[index].unit)
					return 0;
				edges[index] = from->clip_edges[index];
			} else if (!cascade_length_mix(holder, &from->clip_edges[index], &to->clip_edges[index], share, 0, &edges[index])) {
				return 0;
			}
		}
		style->clip_rect = 1;
		memcpy(style->clip_edges, edges, sizeof(style->clip_edges));
		return 1;
	case CSS_PROP_ROTATE_X:
		turns_a = (from->transform_own & CSS_OWN_ROTATE) != 0;
		turns_b = (to->transform_own & CSS_OWN_ROTATE) != 0;
		if (!turns_a && turns_b) {
			memcpy(from->rotate_own, to->rotate_own, 3U * sizeof(float));
			from->rotate_own[3] = 0.0f;
		}
		if (turns_a && !turns_b) {
			memcpy(to->rotate_own, from->rotate_own, 3U * sizeof(float));
			to->rotate_own[3] = 0.0f;
		}
		if (memcmp(from->rotate_own, to->rotate_own, 3U * sizeof(float)) != 0)
			return 0;
		memcpy(style->rotate_own, from->rotate_own, 3U * sizeof(float));
		style->rotate_own[3] = from->rotate_own[3] + (to->rotate_own[3] - from->rotate_own[3]) * share;
		style->transform_own &= ~CSS_OWN_ROTATE;
		if (turns_a || turns_b)
			style->transform_own |= CSS_OWN_ROTATE;
		return 1;
	default:
		break;
	}
	pixels = cascade_animation_pixels(style, group, &nonnegative);
	if (pixels != NULL) {
		pixels_from = cascade_animation_pixels(from, group, &nonnegative);
		pixels_to = cascade_animation_pixels(to, group, &nonnegative);
		*pixels = *pixels_from + (*pixels_to - *pixels_from) * share;
		if (nonnegative && *pixels < 0.0f)
			*pixels = 0.0f;
		if (group == CSS_PROP_FONT_SIZE)
			style->font_size_keyword = 0;
		return 1;
	}
	number = cascade_animation_number(style, group, &least, &most);
	if (number != NULL) {
		float mixed;

		mixed = *cascade_animation_number(from, group, &least, &most);
		mixed += (*cascade_animation_number(to, group, &least, &most) - mixed) * share;
		*number = mixed < least ? least : mixed > most ? most : mixed;
		return 1;
	}
	length = cascade_animation_length(style, group, &nonnegative);
	if (length == NULL || !cascade_animation_lengths(from, group) || !cascade_animation_lengths(to, group))
		return 0;
	a = cascade_animation_length(from, group, &nonnegative);
	b = cascade_animation_length(to, group, &nonnegative);
	if (a->unit == CSS_UNIT_NUMBER && b->unit == CSS_UNIT_NUMBER) {
		/* A line height of a number mixes as one. */
		length->unit = CSS_UNIT_NUMBER;
		length->value = a->value + (b->value - a->value) * share;
		if (length->value < 0.0f)
			length->value = 0.0f;
	} else if (!cascade_length_mix(holder, a, b, share, nonnegative, length)) {
		return 0;
	}
	if (group == CSS_PROP_VERTICAL_ALIGN)
		style->vertical_align = CSS_VALIGN_LENGTH;

	/* An inherited text length the animation gives is what its transitions go to, as the cascade's is. */
	target = cascade_text_target_length(style, group);
	if (target != NULL)
		*target = *length;
	return 1;
}

/* The after-change length of an inherited text property of a group (css_text_target), or NULL for another group. */
static struct css_length *
cascade_text_target_length(
	struct css_style *style,
	int group)
{
	switch (group) {
	case CSS_PROP_LINE_HEIGHT:
		return &style->text_target.line_height;
	case CSS_PROP_TEXT_INDENT:
		return &style->text_target.text_indent;
	case CSS_PROP_LETTER_SPACING:
		return &style->text_target.letter_spacing;
	case CSS_PROP_WORD_SPACING:
		return &style->text_target.word_spacing;
	default:
		return NULL;
	}
}

/* Mixes two entries of background-size's width or height at a share: auto stays auto, lengths mix.  Returns 0 for a pair that does not mix. */
static int
cascade_animation_background_size(
	struct css_calc_holder *holder,
	const struct css_length *a,
	const struct css_length *b,
	float share,
	struct css_length *out)
{
	if (a->unit == CSS_UNIT_AUTO && b->unit == CSS_UNIT_AUTO) {
		*out = *a;
		return 1;
	}
	return cascade_length_mix(holder, a, b, share, 1, out);
}

/*
 * Mixes an entry of a background longhand's list in two sets of lists (slot a of one, slot b of the other) at a share into a slot
 * of lists.  Returns 0 for a pair that does not mix (and for the longhands that change only at once: image, repeat, attachment, clip).
 */
static int
cascade_animation_background_entry(
	struct css_calc_holder *holder,
	const struct css_background_more *from,
	int a,
	const struct css_background_more *to,
	int b,
	int group,
	float share,
	struct css_background_more *out,
	int slot)
{
	int axis;

	switch (group) {
	case CSS_PROP_BACKGROUND_POSITION_X:
	case CSS_PROP_BACKGROUND_POSITION_Y:
		axis = group - CSS_PROP_BACKGROUND_POSITION_X;
		return cascade_length_mix(holder, &from->position[axis][a], &to->position[axis][b], share, 0, &out->position[axis][slot]);
	case CSS_PROP_BACKGROUND_SIZE_WIDTH:
		/* The width and the height together; contain and cover only with the same keyword. */
		if (from->size_keyword[a] != to->size_keyword[b])
			return 0;
		out->size_keyword[slot] = from->size_keyword[a];
		if (from->size_keyword[a] != CSS_BACKGROUND_SIZE_LENGTHS) {
			out->size[0][slot] = from->size[0][a];
			out->size[1][slot] = from->size[1][a];
			return 1;
		}
		return cascade_animation_background_size(holder, &from->size[0][a], &to->size[0][b], share, &out->size[0][slot]) &&
		    cascade_animation_background_size(holder, &from->size[1][a], &to->size[1][b], share, &out->size[1][slot]);
	default:
		return 0;
	}
}

/* How many entries two lists of counts a and b mix into: the lowest common multiple of the counts, at most a list's room. */
static int
cascade_animation_background_count(
	int a,
	int b)
{
	int count;

	for (count = a > b ? a : b; count < CSS_BACKGROUND_LAYERS; count++) {
		if (count % a == 0 && count % b == 0)
			return count;
	}
	return CSS_BACKGROUND_LAYERS;
}

/* Copies the entry of a group's list (background-size's both lists) in a slot of lists to a slot of others, and sets the count of the lists to count. */
static void
cascade_animation_background_take(
	struct css_background_more *to,
	int to_slot,
	const struct css_background_more *from,
	int from_slot,
	int group,
	int count)
{
	cascade_background_copy(to, to_slot, from, from_slot, group);
	to->count[cascade_background_list(group)] = count;
	if (group != CSS_PROP_BACKGROUND_SIZE_WIDTH)
		return;
	cascade_background_copy(to, to_slot, from, from_slot, CSS_PROP_BACKGROUND_SIZE_HEIGHT);
	to->count[CSS_BG_LIST_SIZE_HEIGHT] = count;
}

/*
 * Adds a group's list of the background layers under another to it (animation-composition): each list repeated as for mixing, and each
 * entry of a position, or of a size of lengths, added; an entry that does not add, and the longhands that change only at once, are replaced.
 */
static void
cascade_animation_background_add(
	struct css_calc_holder *holder,
	const struct css_background_more *under,
	int group,
	struct css_background_more *value)
{
	struct css_background_more added;
	int list;
	int count;
	int index;
	int axis;
	int below;

	if (group < CSS_PROP_BACKGROUND_POSITION_X)
		return;
	list = cascade_background_list(group);
	count = cascade_animation_background_count(under->count[list], value->count[list]);
	added = *value;
	for (index = 0; index < count; index++) {
		cascade_animation_background_take(&added, index, value, index % value->count[list], group, count);
		below = index % under->count[list];
		if (group != CSS_PROP_BACKGROUND_SIZE_WIDTH) {
			axis = group - CSS_PROP_BACKGROUND_POSITION_X;
			(void)cascade_length_add(holder, &under->position[axis][below], &added.position[axis][index]);
			continue;
		}
		if (added.size_keyword[index] != CSS_BACKGROUND_SIZE_LENGTHS || under->size_keyword[below] != CSS_BACKGROUND_SIZE_LENGTHS)
			continue;
		(void)cascade_length_add(holder, &under->size[0][below], &added.size[0][index]);
		(void)cascade_length_add(holder, &under->size[1][below], &added.size[1][index]);
	}
	*value = added;
}

/*
 * Mixes a group's list of the background layers in two sets of lists at a share into lists (the other groups' lists are left): each
 * list repeated to the length cascade_animation_background_count gives, and each pair of entries mixed; a keyframe that adds to the
 * underlying lists (with sum) adds to under first.  A group that changes only at once, or a list with a pair that does not mix, is the
 * nearer keyframe's list whole, as written.
 */
static void
cascade_animation_background_mix(
	struct css_calc_holder *holder,
	const struct css_background_more *from,
	const struct css_background_more *to,
	const struct css_background_more *under,
	int sum_from,
	int sum_to,
	int group,
	float share,
	struct css_background_more *out)
{
	static const struct css_background_more none;
	struct css_background_more mixed;
	struct css_background_more from_sum;
	struct css_background_more to_sum;
	const struct css_background_more *nearer;
	int list;
	int count;
	int index;
	int mixes;

	from_sum = *from;
	to_sum = *to;
	if (sum_from)
		cascade_animation_background_add(holder, under, group, &from_sum);
	if (sum_to)
		cascade_animation_background_add(holder, under, group, &to_sum);
	list = cascade_background_list(group);
	count = cascade_animation_background_count(from_sum.count[list], to_sum.count[list]);
	mixed = *out;
	mixes = 1;
	for (index = 0; mixes && index < count; index++)
		mixes = cascade_animation_background_entry(holder, &from_sum, index % from_sum.count[list], &to_sum, index % to_sum.count[list], group, share, &mixed, index);
	if (!mixes) {
		nearer = share < 0.5f ? from : to;
		for (index = 0; index < CSS_BACKGROUND_LAYERS; index++)
			cascade_animation_background_take(out, index, nearer, index, group, nearer->count[list]);
		return;
	}
	for (index = count; index < CSS_BACKGROUND_LAYERS; index++)
		cascade_animation_background_take(&mixed, index, &none, 0, group, count);
	mixed.count[list] = count;
	if (group == CSS_PROP_BACKGROUND_SIZE_WIDTH)
		mixed.count[CSS_BG_LIST_SIZE_HEIGHT] = count;
	*out = mixed;
}

/*
 * The lists of the background layers a style has with a keyframe's declarations of a background longhand applied (the lists own
 * stands for when the keyframe is NULL).  work is room for the style; the lists the declarations make are taken from the engine's
 * work and not kept, so that nothing is left for the next style.
 */
static void
cascade_animation_background_frame(
	struct css_engine *engine,
	struct css_style *work,
	const struct css_style *parent,
	const struct css_keyframe *frame,
	int group,
	const struct css_background_more *own,
	struct css_background_more *out)
{
	if (frame == NULL) {
		*out = *own;
		return;
	}
	(void)cascade_animation_group_frame(engine, work, parent, frame, group, 1);
	if (engine->work.bg_pending) {
		memcpy(out, &engine->work.bg_work, sizeof(*out));
		engine->work.bg_pending = 0;
		return;
	}
	cascade_background_fields(work, out);
}

/*
 * Gives a style the lists of the background layers an animation mixed: its own fields the first entries, and the lists themselves a
 * shared value of the engine's (that a sweep frees when no style holds it) when any has more than one entry.  When memory runs out
 * the style keeps what it had.
 */
static void
cascade_animation_background_keep(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_background_more *more)
{
	const struct css_background_more *kept;
	int list;
	int several;
	int error;

	several = 0;
	for (list = 0; list < CSS_BG_LISTS; list++) {
		if (more->count[list] > 1)
			several = 1;
	}
	kept = NULL;
	if (several) {
		cascade_lock_enter(engine);
		error = css_intern_backgrounds(engine->intern, more, &kept);
		cascade_lock_leave(engine);
		if (error != 0)
			return;
	}
	style->background_more = kept;
	style->background_image = more->image[0];
	style->background_density = more->density[0];
	style->background_gradient = more->gradient[0];
	style->background_repeat = more->repeat[0];
	style->background_clip = more->clip[0];
	style->background_attachment = more->attachment[0];
	style->background_position[0] = more->position[0][0];
	style->background_position[1] = more->position[1][0];
	style->background_size_keyword = more->size_keyword[0];
	style->background_size[0] = more->size[0][0];
	style->background_size[1] = more->size[1][0];
}

/* Whether an @keyframes rule sets a property cascade_animation_others mixes. */
static int
cascade_animation_has_others(
	const struct css_keyframes_rule *rule)
{
	size_t index;
	size_t declaration;

	for (index = 0; index < rule->frame_count; index++) {
		for (declaration = 0; declaration < rule->frames[index].declaration_count; declaration++) {
			if (cascade_animation_group(rule->frames[index].declarations[declaration].property) >= 0)
				return 1;
		}
	}
	return 0;
}

/*
 * Applies the properties of an @keyframes rule the cascade mixes nowhere else (the colors, the rotate property, the lengths and pixels of the box
 * and the text, the shadows, and the others at the nearer keyframe) at a progress: each between the keyframes around the progress that set it, the style's
 * own value standing in for a missing one, by the timing function of the keyframe before it.  With colors only the color, else all
 * but the color (the color is mixed first, so that currentcolor in the other colors is the color it ends as).  work is two styles of room.
 */
static void
cascade_animation_others(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_style *parent,
	const struct css_keyframes_rule *rule,
	const struct css_animation *animation,
	struct css_style *work,
	float progress,
	int colors)
{
	unsigned char seen[(CSS_PROP_COUNT + 7) / 8];
	struct css_background_more layers;
	struct css_background_more from_layers;
	struct css_background_more to_layers;
	const struct css_keyframe *frame;
	const struct css_keyframe *from_frame;
	const struct css_keyframe *to_frame;
	const struct css_keyframe *chosen;
	const struct css_shape *shape;
	float from_offset;
	float to_offset;
	float share;
	size_t index;
	size_t at;
	size_t declaration;
	int group;
	int mixed;
	int layered;

	memset(seen, 0, sizeof(seen));
	layered = 0;
	for (index = 0; index < rule->frame_count; index++) {
		for (declaration = 0; declaration < rule->frames[index].declaration_count; declaration++) {
			group = cascade_animation_group(rule->frames[index].declarations[declaration].property);
			if (group < 0 || (group == CSS_PROP_COLOR) != (colors != 0) || (seen[group / 8] & (1U << (group % 8))) != 0 ||
			    cascade_animation_held(engine, style, group))
				continue;
			seen[group / 8] |= (unsigned char)(1U << (group % 8));

			/* The nearest keyframes before and after the progress that set it. */
			from_frame = NULL;
			to_frame = NULL;
			from_offset = 0.0f;
			to_offset = 1.0f;
			for (at = 0; at < rule->frame_count; at++) {
				frame = &rule->frames[at];
				if (!cascade_animation_group_frame(engine, NULL, parent, frame, group, 0))
					continue;
				if (frame->offset <= progress && (from_frame == NULL || frame->offset >= from_offset)) {
					from_offset = frame->offset;
					from_frame = frame;
				}
				if (frame->offset >= progress && (to_frame == NULL || frame->offset < to_offset)) {
					to_offset = frame->offset;
					to_frame = frame;
				}
			}
			share = to_offset > from_offset ? (progress - from_offset) / (to_offset - from_offset) : 0.0f;
			share = cascade_animation_ease(animation, from_frame, share);
			work[0] = *style;
			work[1] = *style;

			/* A background longhand mixes its list of the layers into the lists the animation ends with, which the style takes at the end. */
			if (group >= CSS_PROP_BACKGROUND_IMAGE && group <= CSS_PROP_BACKGROUND_SIZE_HEIGHT) {
				if (!layered) {
					if (style->background_more != NULL)
						layers = *style->background_more;
					else
						cascade_background_fields(style, &layers);
					layered = 1;
				}
				cascade_animation_background_frame(engine, &work[0], parent, from_frame, group, &layers, &from_layers);
				cascade_animation_background_frame(engine, &work[1], parent, to_frame, group, &layers, &to_layers);
				cascade_animation_background_mix(&engine->home->calc_holder, &from_layers, &to_layers, &layers, from_frame != NULL && cascade_animation_composite(animation, from_frame) != 0,
				    to_frame != NULL && cascade_animation_composite(animation, to_frame) != 0, group, share, &layers);
				continue;
			}
			if (from_frame != NULL) {
				(void)cascade_animation_group_frame(engine, &work[0], parent, from_frame, group, 1);
				if (cascade_animation_composite(animation, from_frame) != 0)
					cascade_animation_compose(engine, group, style, &work[0]);
			}
			if (to_frame != NULL) {
				(void)cascade_animation_group_frame(engine, &work[1], parent, to_frame, group, 1);
				if (cascade_animation_composite(animation, to_frame) != 0)
					cascade_animation_compose(engine, group, style, &work[1]);
			}
			/* A basic shape of clip-path or shape-outside mixes into one the engine keeps. */
			if (group == CSS_PROP_CLIP_PATH && work[0].clip_url == NULL && work[1].clip_url == NULL &&
			    (shape = cascade_animation_shape(engine, work[0].clip_shape, work[1].clip_shape, share, 0)) != NULL) {
				style->clip_shape = shape;
				style->clip_url = NULL;
				continue;
			}
			if (group == CSS_PROP_SHAPE_OUTSIDE && (shape = cascade_animation_shape(engine, work[0].shape_outside, work[1].shape_outside, share, 0)) != NULL) {
				style->shape_outside = shape;
				continue;
			}

			/* Mixing may add a list of shadows to the shared table of values, so it is done under the engine's lock. */
			cascade_lock_enter(engine);
			mixed = cascade_animation_mix(engine->intern, &engine->home->calc_holder, group, &work[0], &work[1], share, style);
			cascade_lock_leave(engine);
			if (mixed) {
				cascade_svg_target(style, NULL, group);
				continue;
			}

			/* A value that does not mix is the nearer keyframe's. */
			chosen = share < 0.5f ? from_frame : to_frame;
			if (chosen != NULL)
				(void)cascade_animation_group_frame(engine, style, parent, chosen, group, 1);
		}
	}
	if (layered)
		cascade_animation_background_keep(engine, style, &layers);
}

/*
 * Applies the opacity, transform, translate and scale of an @keyframes animation of a view transition's pseudo-element at a
 * progress; a group's transform is left while it is the UA's that the layout places.  Returns 0 when it could not (no memory).
 */
static int
cascade_animation_vt(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_style *parent,
	const struct css_keyframes_rule *rule,
	const struct css_animation *animation,
	struct css_style *scratch,
	float progress)
{
	struct css_style *work;
	int channel;
	int more;

	work = malloc(3U * sizeof(*work));
	if (work == NULL)
		return 0;
	for (channel = 0; channel < CSS_MOTION_CHANNELS; channel++) {
		if (channel == CSS_MOTION_TRANSFORM && style->transform_op_count == 1 &&
		    style->transform_ops[0].kind == CSS_TRANSFORM_TRANSLATE &&
		    style->transform_ops[0].length[0].value == CSS_VT_TRANSLATE_PENDING)
			continue;
		(void)cascade_animation_motion(engine, style, parent, rule, animation, work, scratch, channel, 1, progress, &more);
	}
	(void)cascade_animation_opacity(engine, style, parent, rule, animation, scratch, progress);
	free(work);
	return 1;
}

/*
 * Applies an @keyframes animation (the index of its name): its opacity, transform, translate and scale by the clock of the page's
 * motions (where it has them; else its opacity where the animation is shown without a clock), and its backdrop-filter, filter and
 * grid tracks at the same progress, mixed between the keyframes around it by the timing function of the keyframe before it, the
 * style's own value standing in for a missing 0% or 100%.  Its other properties (the colors, the rotate property, the lengths, the
 * pixels and the shadows) are left to the caller to mix by cascade_animation_others.  Returns whether the animation has an effect now;
 * *at gets its progress.
 */
static int
cascade_animation_one(
	struct css_engine *engine,
	struct dom_element *element,
	int pseudo,
	struct css_style *style,
	const struct css_style *parent,
	const struct css_animation *animation,
	int index_of,
	const struct css_keyframes_rule *rule,
	int clocks,
	float *at)
{
	const struct css_keyframe *frame;
	const struct css_keyframe *from_frame;
	struct css_style *scratch;
	const struct css_filter *own;
	const struct css_filter *filter_items;
	struct css_filter from[CSS_FILTERS];
	struct css_filter to[CSS_FILTERS];
	struct css_filter mixed[CSS_FILTERS];
	float from_offset;
	float to_offset;
	float progress;
	float share;
	size_t index;
	size_t declaration;
	int from_count;
	int to_count;
	int property;
	int pass;
	int found_from;
	int found_to;
	int count;
	const struct css_track *from_tracks;
	const struct css_track *to_tracks;
	const struct css_track *own_tracks;
	const struct css_track *items;
	struct css_track from_copy[CSS_TRACKS];
	struct css_track to_copy[CSS_TRACKS];
	struct css_track blended[CSS_TRACKS];
	int own_count;
	int from_tracks_count;
	int to_tracks_count;
	int blended_count;
	int track;
	int error;
	int clocked;
	int got;

	scratch = malloc(sizeof(*scratch));
	if (scratch == NULL)
		return 0;
	got = 0;
	progress = 0.0f;
	clocked = clocks && cascade_animation_clocked(engine, element, pseudo, style, parent, rule, animation, index_of, scratch, &progress, &got);
	if (!clocked && engine->work.vt_names && engine->work.vt_elapsed >= 0.0f) {
		/* A view transition's pseudo-element runs by the transition's clock (the group's UA transform is not yet known, so it is left). */
		got = cascade_animation_timed(animation, engine->work.vt_elapsed, &progress);
		if (got && !cascade_animation_vt(engine, style, parent, rule, animation, scratch, progress)) {
			free(scratch);
			return 0;
		}
	} else if (!clocked) {
		got = cascade_animation_settled(animation, &progress);
		if (got)
			(void)cascade_animation_opacity(engine, style, parent, rule, animation, scratch, progress);
	}

	/* The filters and tracks only of an animation with an effect now. */
	*at = progress;
	if (!got) {
		free(scratch);
		return 0;
	}

	/* backdrop-filter, then filter. */
	for (pass = 0; pass < 2; pass++) {
		property = pass == 0 ? CSS_PROP_BACKDROP_FILTER : CSS_PROP_FILTER;
		own = pass == 0 ? style->backdrop_filters : style->filters;
		from_offset = 0.0f;
		to_offset = 1.0f;
		found_from = 0;
		found_to = 0;
		from_frame = NULL;
		from_count = pass == 0 ? style->backdrop_filter_count : style->filter_count;
		to_count = from_count;
		cascade_filters_copy(from, own, from_count);
		cascade_filters_copy(to, own, to_count);

		/* The nearest keyframes before and after the progress that set the property. */
		for (index = 0; index < rule->frame_count; index++) {
			frame = &rule->frames[index];
			for (declaration = 0; declaration < frame->declaration_count; declaration++) {
				if (frame->declarations[declaration].property != property || cascade_animation_held(engine, style, property))
					continue;
				*scratch = *style;
				cascade_apply(engine, scratch, parent, &frame->declarations[declaration]);
				if (frame->offset <= progress && (!found_from || frame->offset >= from_offset)) {
					from_offset = frame->offset;
					found_from = 1;
					from_frame = frame;
					from_count = pass == 0 ? scratch->backdrop_filter_count : scratch->filter_count;
					cascade_filters_copy(from, pass == 0 ? scratch->backdrop_filters : scratch->filters, from_count);
				}
				if (frame->offset >= progress && (!found_to || frame->offset < to_offset)) {
					to_offset = frame->offset;
					found_to = 1;
					to_count = pass == 0 ? scratch->backdrop_filter_count : scratch->filter_count;
					cascade_filters_copy(to, pass == 0 ? scratch->backdrop_filters : scratch->filters, to_count);
				}
			}
		}
		if (!found_from && !found_to)
			continue;
		/* An easing that overshoots is held to the ends: past them a filter's amount or a track's size may have no value (a negative blur). */
		share = to_offset > from_offset ? (progress - from_offset) / (to_offset - from_offset) : 0.0f;
		share = cascade_animation_ease(animation, from_frame, share);
		if (share < 0.0f)
			share = 0.0f;
		if (share > 1.0f)
			share = 1.0f;
		memset(mixed, 0, sizeof(mixed));
		cascade_filter_mix(from, from_count, to, to_count, share, style, mixed, &count);

		/* The mixed functions as the engine's shared value; with no memory for it the style keeps its own. */
		error = cascade_intern_filters(engine, mixed, count, &filter_items);
		if (error != 0)
			continue;
		if (pass == 0) {
			style->backdrop_filters = filter_items;
			style->backdrop_filter_count = count;
		} else {
			style->filters = filter_items;
			style->filter_count = count;
		}
	}
	/* grid-template-columns and -rows: tracks of the same kind blend, the others change at the halfway point. */
	for (pass = 0; pass < 2; pass++) {
		property = pass == 0 ? CSS_PROP_GRID_TEMPLATE_COLUMNS : CSS_PROP_GRID_TEMPLATE_ROWS;
		own_tracks = pass == 0 ? style->columns : style->rows;
		own_count = pass == 0 ? style->column_count : style->row_count;
		from_offset = 0.0f;
		to_offset = 1.0f;
		found_from = 0;
		found_to = 0;
		from_frame = NULL;
		from_tracks_count = own_count;
		to_tracks_count = own_count;
		cascade_tracks_copy(from_copy, own_tracks, own_count);
		cascade_tracks_copy(to_copy, own_tracks, own_count);
		for (index = 0; index < rule->frame_count; index++) {
			frame = &rule->frames[index];
			for (declaration = 0; declaration < frame->declaration_count; declaration++) {
				if (frame->declarations[declaration].property != property || cascade_animation_held(engine, style, property))
					continue;
				*scratch = *style;
				cascade_apply(engine, scratch, parent, &frame->declarations[declaration]);
				from_tracks = pass == 0 ? scratch->columns : scratch->rows;
				to_tracks = from_tracks;
				if (frame->offset <= progress && (!found_from || frame->offset >= from_offset)) {
					from_offset = frame->offset;
					found_from = 1;
					from_frame = frame;
					from_tracks_count = pass == 0 ? scratch->column_count : scratch->row_count;
					cascade_tracks_copy(from_copy, from_tracks, from_tracks_count);
				}
				if (frame->offset >= progress && (!found_to || frame->offset < to_offset)) {
					to_offset = frame->offset;
					found_to = 1;
					to_tracks_count = pass == 0 ? scratch->column_count : scratch->row_count;
					cascade_tracks_copy(to_copy, to_tracks, to_tracks_count);
				}
			}
		}
		if (!found_from && !found_to)
			continue;
		/* An easing that overshoots is held to the ends: past them a filter's amount or a track's size may have no value (a negative blur). */
		share = to_offset > from_offset ? (progress - from_offset) / (to_offset - from_offset) : 0.0f;
		share = cascade_animation_ease(animation, from_frame, share);
		if (share < 0.0f)
			share = 0.0f;
		if (share > 1.0f)
			share = 1.0f;

		/* Lists of different lengths do not blend: the value changes at the halfway point. */
		if (from_tracks_count != to_tracks_count) {
			if (share < 0.5f) {
				memcpy(blended, from_copy, sizeof(blended));
				blended_count = from_tracks_count;
			} else {
				memcpy(blended, to_copy, sizeof(blended));
				blended_count = to_tracks_count;
			}
			error = cascade_intern_tracks(engine, blended, blended_count, &items);
			if (error != 0)
				continue;
			if (pass == 0) {
				style->columns = items;
				style->column_count = blended_count;
			} else {
				style->rows = items;
				style->row_count = blended_count;
			}
			continue;
		}
		memcpy(blended, from_copy, sizeof(blended));
		blended_count = from_tracks_count;
		for (track = 0; track < from_tracks_count && track < CSS_TRACKS; track++) {
			if (from_copy[track].kind == to_copy[track].kind && from_copy[track].kind == CSS_TRACK_LENGTH &&
			    from_copy[track].size.unit == CSS_UNIT_PX && to_copy[track].size.unit == CSS_UNIT_PX &&
			    from_copy[track].minimum_rule == to_copy[track].minimum_rule &&
			    from_copy[track].maximum_rule == to_copy[track].maximum_rule) {
				blended[track].size.value = from_copy[track].size.value +
				    (to_copy[track].size.value - from_copy[track].size.value) * share;
				if (from_copy[track].minimum.unit == CSS_UNIT_PX && to_copy[track].minimum.unit == CSS_UNIT_PX)
					blended[track].minimum.value = from_copy[track].minimum.value +
					    (to_copy[track].minimum.value - from_copy[track].minimum.value) * share;
			} else if (from_copy[track].kind == to_copy[track].kind && from_copy[track].kind == CSS_TRACK_FR) {
				blended[track].fr = from_copy[track].fr + (to_copy[track].fr - from_copy[track].fr) * share;
			} else if (share >= 0.5f) {
				blended[track] = to_copy[track];
			}
		}

		/* The blended tracks as the engine's shared value; with no memory for it the style keeps its own. */
		error = cascade_intern_tracks(engine, blended, blended_count, &items);
		if (error != 0)
			continue;
		if (pass == 0) {
			style->columns = items;
			style->column_count = blended_count;
		} else {
			style->rows = items;
			style->row_count = blended_count;
		}
	}
	free(scratch);
	return 1;
}

/* The last declaration of a custom property of a name in a keyframe (NULL when it sets none). */
static const struct css_declaration *
cascade_keyframe_custom(
	const struct css_keyframe *frame,
	const struct vm_string *name)
{
	const struct css_declaration *found;
	size_t index;

	found = NULL;
	for (index = 0; index < frame->declaration_count; index++) {
		if (frame->declarations[index].property == CSS_PROP_CUSTOM && vm_string_equal(frame->declarations[index].custom_name, name))
			found = &frame->declarations[index];
	}
	return found;
}

static const uint16_t cascade_text_px[] = { 'p', 'x' };
static const uint16_t cascade_text_deg[] = { 'd', 'e', 'g' };
static const uint16_t cascade_text_s[] = { 's' };
static const uint16_t cascade_text_rgba[] = { 'r', 'g', 'b', 'a' };

/*
 * The number a value of a registered custom property's syntax stands for, in the unit it is mixed in (pixels, degrees, seconds;
 * *percent tells a percentage of a length-percentage): 0 for a value that does not mix that way (a relative length, a math function).
 */
static int
cascade_custom_scalar(
	int syntax,
	const struct css_token *tokens,
	size_t count,
	double *value,
	int *percent)
{
	static const struct {
		const char *unit;
		int syntax;
		double scale;
	} units[] = {
		{ "px", CSS_SYNTAX_LENGTH, 1.0 }, { "in", CSS_SYNTAX_LENGTH, 96.0 }, { "cm", CSS_SYNTAX_LENGTH, 96.0 / 2.54 },
		{ "mm", CSS_SYNTAX_LENGTH, 96.0 / 25.4 }, { "q", CSS_SYNTAX_LENGTH, 96.0 / 101.6 }, { "pt", CSS_SYNTAX_LENGTH, 96.0 / 72.0 },
		{ "pc", CSS_SYNTAX_LENGTH, 16.0 }, { "deg", CSS_SYNTAX_ANGLE, 1.0 }, { "grad", CSS_SYNTAX_ANGLE, 0.9 },
		{ "rad", CSS_SYNTAX_ANGLE, 57.29577951308232 }, { "turn", CSS_SYNTAX_ANGLE, 360.0 }, { "s", CSS_SYNTAX_TIME, 1.0 },
		{ "ms", CSS_SYNTAX_TIME, 0.001 },
	};
	const struct css_token *token;
	size_t index;
	int kind;

	while (count > 0 && tokens[0].type == CSS_TOKEN_WHITESPACE) {
		tokens++;
		count--;
	}
	while (count > 0 && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	if (count != 1)
		return 0;
	token = &tokens[0];
	*percent = 0;
	kind = syntax == CSS_SYNTAX_LENGTH_PERCENTAGE ? CSS_SYNTAX_LENGTH : syntax;
	if (token->type == CSS_TOKEN_NUMBER && (syntax == CSS_SYNTAX_NUMBER || syntax == CSS_SYNTAX_INTEGER ||
	    (kind == CSS_SYNTAX_LENGTH && token->number == 0.0))) {
		*value = token->number;
		return 1;
	}
	if (token->type == CSS_TOKEN_PERCENTAGE && (syntax == CSS_SYNTAX_PERCENTAGE || syntax == CSS_SYNTAX_LENGTH_PERCENTAGE)) {
		*value = token->number;
		*percent = syntax == CSS_SYNTAX_LENGTH_PERCENTAGE;
		return 1;
	}
	if (token->type != CSS_TOKEN_DIMENSION)
		return 0;
	for (index = 0; index < sizeof(units) / sizeof(units[0]); index++) {
		if (units[index].syntax == kind && css_units_equal_ascii(token->text, token->length, units[index].unit)) {
			*value = token->number * units[index].scale;
			return 1;
		}
	}
	return 0;
}

/*
 * Rounds a number to the nearest of steps of 1/steps (half away from zero).  A number of more than 2^52 steps (or not a number)
 * has no fraction to round and is given as it is: it would not fit the integer it is rounded through.
 */
static double
cascade_round_to(
	double value,
	double steps)
{
	double scaled;

	scaled = value * steps;
	if (!(scaled <= 4503599627370496.0 && scaled >= -4503599627370496.0))
		return value;
	return (double)(long long)(scaled + (value < 0.0 ? -0.5 : 0.5)) / steps;
}

/* Makes a token of a mixed value. */
static void
cascade_mixed_token(
	struct css_token *token,
	int type,
	double number,
	const uint16_t *text,
	size_t length)
{
	memset(token, 0, sizeof(*token));
	token->type = type;
	token->number = number;
	token->text = text;
	token->length = length;
}

/*
 * Mixes two values of a registered custom property at a share (a value NULL is the element's own, the one its list had before the
 * animations), into the declaration of the place given (anim_mixed); 0 when the syntax or the values do not mix.  The mixed numbers
 * are rounded (lengths to 1/64 pixel, other numbers to 1/1000), so that an animation that runs on gives no more than so many values:
 * each is kept as a custom property node for as long as the engine lives.
 */
static int
cascade_custom_mix(
	struct css_engine *engine,
	const struct css_style *style,
	const struct css_property_rule *rule,
	struct vm_string *name,
	const struct css_declaration *from,
	const struct css_declaration *to,
	float share,
	int slot)
{
	const struct css_custom *own;
	const struct css_token *ends[2];
	struct css_token computed[2][CSS_CUSTOM_COMPUTED_TOKENS];
	struct css_custom_metrics metrics;
	struct css_declaration *out;
	struct css_token *tokens;
	struct wb_arena arena;
	size_t made;
	size_t counts[2];
	double values[2];
	double mixed;
	uint32_t colors[2];
	uint32_t color;
	int percents[2];
	int end;
	int type;
	size_t count;

	if (rule->syntax == CSS_SYNTAX_ANY || rule->syntax == CSS_SYNTAX_OTHER)
		return 0;

	/* The two values, the element's own for an end without a keyframe. */
	own = cascade_custom_first(engine, style->custom, name);
	ends[0] = from != NULL ? from->raw : NULL;
	counts[0] = from != NULL ? from->raw_count : 0;
	ends[1] = to != NULL ? to->raw : NULL;
	counts[1] = to != NULL ? to->raw_count : 0;
	for (end = 0; end < 2; end++) {
		if ((end == 0 ? from : to) != NULL)
			continue;
		if (own == NULL || own->invalid)
			return 0;
		ends[end] = own->tokens;
		counts[end] = own->count;
	}

	/* The declaration of the place. */
	out = &engine->work.anim_mixed[slot];
	tokens = engine->work.anim_mixed_tokens[slot];
	memset(out, 0, sizeof(*out));
	out->property = CSS_PROP_CUSTOM;
	out->custom_name = name;
	out->raw = tokens;
	count = 0;

	/* A color: rgb(r, g, b), or rgba() with its alpha. */
	if (rule->syntax == CSS_SYNTAX_COLOR) {
		for (end = 0; end < 2; end++) {
			if (css_parse_color(ends[end], counts[end], &colors[end]) != 0 || colors[end] == CSS_CURRENT_COLOR)
				return 0;
		}
		color = cascade_color_mix(colors[0], colors[1], share);
		cascade_mixed_token(&tokens[count++], CSS_TOKEN_FUNCTION, 0.0, cascade_text_rgba, (color >> 24) == 0xffU ? 3U : 4U);
		cascade_mixed_token(&tokens[count++], CSS_TOKEN_NUMBER, (double)((color >> 16) & 0xffU), NULL, 0);
		cascade_mixed_token(&tokens[count++], CSS_TOKEN_COMMA, 0.0, NULL, 0);
		cascade_mixed_token(&tokens[count++], CSS_TOKEN_WHITESPACE, 0.0, NULL, 0);
		cascade_mixed_token(&tokens[count++], CSS_TOKEN_NUMBER, (double)((color >> 8) & 0xffU), NULL, 0);
		cascade_mixed_token(&tokens[count++], CSS_TOKEN_COMMA, 0.0, NULL, 0);
		cascade_mixed_token(&tokens[count++], CSS_TOKEN_WHITESPACE, 0.0, NULL, 0);
		cascade_mixed_token(&tokens[count++], CSS_TOKEN_NUMBER, (double)(color & 0xffU), NULL, 0);
		if ((color >> 24) != 0xffU) {
			cascade_mixed_token(&tokens[count++], CSS_TOKEN_COMMA, 0.0, NULL, 0);
			cascade_mixed_token(&tokens[count++], CSS_TOKEN_WHITESPACE, 0.0, NULL, 0);
			cascade_mixed_token(&tokens[count++], CSS_TOKEN_NUMBER, cascade_round_to((double)(color >> 24) / 255.0, 1000.0), NULL, 0);
		}
		cascade_mixed_token(&tokens[count++], CSS_TOKEN_CLOSE_PAREN, 0.0, NULL, 0);
		out->raw_count = count;
		return 1;
	}

	/* A number of a unit: both ends in the same one, each first made its computed value (a keyframe's may be relative or calculated). */
	cascade_custom_metrics(engine, style, &metrics);
	wb_arena_init(&arena, 0);
	for (end = 0; end < 2; end++) {
		if (css_custom_computed(rule->syntax, ends[end], counts[end], &metrics, &arena, computed[end], &made)) {
			ends[end] = computed[end];
			counts[end] = made;
		}
	}
	wb_arena_release(&arena);
	for (end = 0; end < 2; end++) {
		if (!cascade_custom_scalar(rule->syntax, ends[end], counts[end], &values[end], &percents[end]))
			return 0;
	}
	if (percents[0] != percents[1])
		return 0;
	mixed = values[0] + (values[1] - values[0]) * (double)share;
	switch (rule->syntax) {
	case CSS_SYNTAX_INTEGER:
		cascade_mixed_token(&tokens[0], CSS_TOKEN_NUMBER, cascade_round_to(mixed, 1.0), NULL, 0);
		tokens[0].integer = 1;
		break;
	case CSS_SYNTAX_LENGTH:
	case CSS_SYNTAX_LENGTH_PERCENTAGE:
		if (percents[0]) {
			cascade_mixed_token(&tokens[0], CSS_TOKEN_PERCENTAGE, cascade_round_to(mixed, 1000.0), NULL, 0);
			break;
		}
		cascade_mixed_token(&tokens[0], CSS_TOKEN_DIMENSION, cascade_round_to(mixed, 64.0), cascade_text_px, 2);
		break;
	default:
		type = rule->syntax == CSS_SYNTAX_PERCENTAGE ? CSS_TOKEN_PERCENTAGE : rule->syntax == CSS_SYNTAX_NUMBER ? CSS_TOKEN_NUMBER : CSS_TOKEN_DIMENSION;
		cascade_mixed_token(&tokens[0], type, cascade_round_to(mixed, 1000.0),
		    rule->syntax == CSS_SYNTAX_ANGLE ? cascade_text_deg : rule->syntax == CSS_SYNTAX_TIME ? cascade_text_s : NULL,
		    rule->syntax == CSS_SYNTAX_ANGLE ? 3U : rule->syntax == CSS_SYNTAX_TIME ? 1U : 0U);
		break;
	}
	out->raw_count = 1;
	return 1;
}

/*
 * Notes the custom properties an @keyframes animation shows at a progress, for the cascade to be computed again with them (an
 * unregistered custom property does not mix: it takes the value of the keyframe before the progress, and of the one after it from
 * the halfway point of the two).  A name a later animation shows too takes that one's value; a name no keyframe before (or after) the
 * progress sets, where the progress asks for that one, keeps the element's value.
 */
static void
cascade_animation_customs(
	struct css_engine *engine,
	const struct css_style *style,
	const struct css_keyframes_rule *rule,
	const struct css_animation *animation,
	float progress)
{
	const struct css_keyframe *frame;
	const struct css_keyframe *from_frame;
	const struct css_keyframe *to_frame;
	const struct css_keyframe *chosen;
	const struct css_declaration *declaration;
	const struct css_declaration *earlier;
	const struct css_declaration *shown;
	const struct css_property_rule *registered;
	float from_offset;
	float to_offset;
	float share;
	size_t index;
	size_t at;
	size_t before;
	size_t seen;
	int slot;

	for (index = 0; index < rule->frame_count; index++) {
		for (at = 0; at < rule->frames[index].declaration_count; at++) {
			declaration = &rule->frames[index].declarations[at];
			if (declaration->property != CSS_PROP_CUSTOM)
				continue;

			/* Each name once: its first declaration stands for it. */
			earlier = NULL;
			for (before = 0; before <= index && earlier == NULL; before++) {
				for (seen = 0; seen < rule->frames[before].declaration_count; seen++) {
					if (before == index && seen >= at)
						break;
					if (rule->frames[before].declarations[seen].property == CSS_PROP_CUSTOM &&
					    vm_string_equal(rule->frames[before].declarations[seen].custom_name, declaration->custom_name)) {
						earlier = &rule->frames[before].declarations[seen];
						break;
					}
				}
			}
			if (earlier != NULL)
				continue;

			/* The nearest keyframes before and after the progress that set it. */
			from_frame = NULL;
			to_frame = NULL;
			from_offset = 0.0f;
			to_offset = 1.0f;
			for (before = 0; before < rule->frame_count; before++) {
				frame = &rule->frames[before];
				if (cascade_keyframe_custom(frame, declaration->custom_name) == NULL)
					continue;
				if (frame->offset <= progress && (from_frame == NULL || frame->offset >= from_offset)) {
					from_offset = frame->offset;
					from_frame = frame;
				}
				if (frame->offset >= progress && (to_frame == NULL || frame->offset < to_offset)) {
					to_offset = frame->offset;
					to_frame = frame;
				}
			}
			share = to_offset > from_offset ? (progress - from_offset) / (to_offset - from_offset) : 0.0f;
			share = cascade_animation_ease(animation, from_frame, share);

			/* The place of its value: the one an animation before this one gave, else a new one. */
			for (slot = 0; slot < engine->work.anim_custom_count; slot++) {
				if (vm_string_equal(engine->work.anim_customs[slot]->custom_name, declaration->custom_name))
					break;
			}
			if (slot >= CASCADE_ANIM_CUSTOMS)
				continue;

			/* A registered property whose syntax mixes takes the mix of the two values (the element's own where a keyframe has none). */
			registered = engine->registry.count != 0 ? cascade_registration_find(engine, declaration->custom_name) : NULL;
			if (registered != NULL && cascade_custom_mix(engine, style, registered, declaration->custom_name,
			    from_frame != NULL ? cascade_keyframe_custom(from_frame, declaration->custom_name) : NULL,
			    to_frame != NULL ? cascade_keyframe_custom(to_frame, declaration->custom_name) : NULL, share, slot)) {
				if (slot == engine->work.anim_custom_count)
					engine->work.anim_custom_count++;
				engine->work.anim_customs[slot] = &engine->work.anim_mixed[slot];
				continue;
			}

			/* Any other takes the value of the nearer keyframe. */
			chosen = share < 0.5f ? from_frame : to_frame;
			if (chosen == NULL)
				continue;
			shown = cascade_keyframe_custom(chosen, declaration->custom_name);
			if (slot == engine->work.anim_custom_count)
				engine->work.anim_custom_count++;
			engine->work.anim_customs[slot] = shown;
		}
	}
}

/*
 * An @keyframes rule with each declaration that waits for var() replaced by the declarations its value makes with a style's custom
 * properties (in an arena, as cascade_resolve_pending does for the declarations that match an element): the rule itself when none
 * waits, or when there is no memory for the copy.
 */
static const struct css_keyframes_rule *
cascade_keyframes_resolved(
	struct css_engine *engine,
	const struct css_style *style,
	const struct css_keyframes_rule *rule,
	struct wb_arena *arena)
{
	struct css_keyframes_rule *copy;
	struct css_keyframe *frames;
	struct css_declaration *declarations;
	const struct cascade_match *matches;
	struct cascade_match match;
	struct wb_vector list;
	size_t index;
	size_t at;
	int pending;

	/* Only a rule with a declaration that waits. */
	pending = 0;
	for (index = 0; index < rule->frame_count && !pending; index++) {
		for (at = 0; at < rule->frames[index].declaration_count && !pending; at++)
			pending = rule->frames[index].declarations[at].property == CSS_PROP_PENDING;
	}
	if (!pending)
		return rule;
	copy = wb_arena_alloc(arena, sizeof(*copy));
	frames = wb_arena_alloc(arena, rule->frame_count * sizeof(*frames));
	if (copy == NULL || frames == NULL)
		return rule;
	*copy = *rule;
	copy->frames = frames;

	/* Each keyframe's declarations, in order, those that waited resolved in their places. */
	wb_vector_init(&list, sizeof(struct cascade_match));
	memset(&match, 0, sizeof(match));
	for (index = 0; index < rule->frame_count; index++) {
		frames[index] = rule->frames[index];
		wb_vector_clear(&list);
		for (at = 0; at < rule->frames[index].declaration_count; at++) {
			match.declaration = &rule->frames[index].declarations[at];
			if (wb_vector_push(&list, &match) != 0)
				break;
		}
		declarations = NULL;
		if (at == rule->frames[index].declaration_count && cascade_resolve_pending(engine, style, &list, arena) == 0)
			declarations = wb_arena_alloc(arena, list.count * sizeof(*declarations) + 1U);
		if (declarations == NULL) {
			wb_vector_release(&list);
			return rule;
		}
		matches = list.items;
		for (at = 0; at < list.count; at++)
			declarations[at] = *matches[at].declaration;
		frames[index].declarations = declarations;
		frames[index].declaration_count = list.count;
	}
	wb_vector_release(&list);
	return copy;
}

/*
 * Applies the @keyframes animations of a style, each by the clock of the page's motions where it has them (the last of them over
 * the ones before it: each begins from the style the animations before it made), then the animations a script gave the element
 * (Element.animate), each as the keyframes of its sheet.
 */
static void
cascade_animation(
	struct css_engine *engine,
	struct dom_element *element,
	struct css_style *style,
	const struct css_style *parent,
	int pseudo)
{
	const struct css_keyframes_rule *rules[CSS_ANIMATIONS + CSS_SCRIPTED];
	const struct css_keyframes_rule *given[CSS_ANIMATIONS + CSS_SCRIPTED];
	struct css_animation animations[CSS_ANIMATIONS + CSS_SCRIPTED];
	const struct vm_string *names[CSS_ANIMATIONS];
	float progress[CSS_ANIMATIONS + CSS_SCRIPTED];
	int got[CSS_ANIMATIONS + CSS_SCRIPTED];
	int clock_of[CSS_ANIMATIONS + CSS_SCRIPTED];
	const struct css_sheet *sheet;
	struct css_style *others;
	struct wb_arena resolved;
	int count;
	int total;
	int scripted;
	int index;
	int found;
	int clocks;
	int pass;
	int failed;
	int side;

	/* The animations a script gave the element (Element.animate), which the page's motions keep. */
	scripted = !cascade_animation_suppressed && !engine->work.starting && pseudo == CSS_PSEUDO_ELEMENT_NONE && element != NULL &&
	    element->animation_scripted;
	if (scripted && engine->work.ahead) {
		/* Their clocks are the motions' to read: a lane gives the style up. */
		cascade_stop(engine, CSS_STOP_CLOCK);
		return;
	}
	if (scripted && engine->motions == NULL)
		scripted = 0;

	/* Only animations with a name, or the script's. */
	if (cascade_animation_suppressed || engine->work.starting || (!css_style_animates(style) && !scripted))
		return;

	/*
	 * An element of no display runs none: its style is the one without them, and no clock begins for it (one below such an element is
	 * computed with them at their start, as nothing runs its clocks there).
	 */
	if (style->display == CSS_DISPLAY_NONE)
		return;

	/* The last @keyframes rule of each name (an animation without one has no effect). */
	count = css_style_animates(style) ? css_animation_count(style) : 0;
	found = 0;
	for (index = 0; index < count; index++) {
		css_animation_at(style, index, &animations[index]);
		rules[index] = animations[index].name != NULL ? cascade_keyframes_rule(engine, animations[index].name) : NULL;
		names[index] = rules[index] != NULL ? animations[index].name : NULL;
		clock_of[index] = index;
		if (rules[index] != NULL)
			found = 1;
	}

	/* Then the script's, over them, each with the first @keyframes rule of its sheet. */
	total = count;
	if (scripted) {
		for (index = 0; index < css_motions_scripted_count(engine->motions, element) && total < CSS_ANIMATIONS + CSS_SCRIPTED; index++) {
			sheet = css_motions_scripted_at(engine->motions, element, index, &animations[total]);
			if (sheet == NULL || sheet->keyframe_count == 0U)
				continue;
			rules[total] = &sheet->keyframes[0];
			clock_of[total] = CSS_ANIMATIONS + index;
			total++;
			found = 1;
		}
	}
	if (!found)
		return;

	/* Their values with var() take the element's custom properties (the rules as written keep the custom properties they show). */
	wb_arena_init(&resolved, 0);
	for (index = 0; index < count; index++) {
		given[index] = rules[index];
		if (rules[index] != NULL)
			rules[index] = cascade_keyframes_resolved(engine, style, rules[index], &resolved);
	}
	for (index = count; index < total; index++)
		given[index] = rules[index];

	/* The clocks the element (or its ::before, ::after or ::backdrop) has for the names. */
	clocks = (pseudo == CSS_PSEUDO_ELEMENT_NONE || cascade_pseudo_moves(engine, pseudo)) && element != NULL && engine->motions != NULL;
	if (clocks && engine->work.ahead) {
		/* The page's clocks are the motions' to read and write: a lane gives the style up and goes on without them. */
		cascade_stop(engine, CSS_STOP_CLOCK);
		clocks = 0;
	}
	if (clocks && !engine->work.visited_pass && css_motions_animation_names(engine->motions, element, pseudo, names, count) != 0)
		clocks = 0;

	/* The animations mix the widths of the borders and the outline as the cascade gave them. */
	for (side = 0; side < 4; side++)
		style->border_width[side] = style->border_width_cascaded[side];
	style->outline_width = style->outline_width_cascaded;
	for (index = 0; index < total; index++) {
		got[index] = 0;
		if (rules[index] == NULL)
			continue;
		/* A script's animation has no effect without its clock. */
		if (index >= count && !clocks)
			continue;
		got[index] = cascade_animation_one(engine, element, pseudo, style, parent, &animations[index], clock_of[index], rules[index], clocks, &progress[index]);
	}

	/* The custom properties they show, which the cascade is computed again with (not in the pass of a link's visited color, which keeps the ordinary ones). */
	if (!engine->work.anim_custom_again && !engine->work.visited_pass) {
		for (index = 0; index < total; index++) {
			if (!got[index])
				continue;
			cascade_animation_customs(engine, style, given[index], &animations[index], progress[index]);
		}
	}

	/* The color of all of them, then their other properties, so that currentcolor in those is the color the animations end with. */
	others = NULL;
	failed = 0;
	for (pass = 0; !failed && pass < 2; pass++) {
		for (index = 0; index < total; index++) {
			if (!got[index] || !cascade_animation_has_others(rules[index]))
				continue;
			if (others == NULL)
				others = malloc(2U * sizeof(*others));
			if (others == NULL) {
				failed = 1;
				break;
			}
			cascade_animation_others(engine, style, parent, rules[index], &animations[index], others, progress[index], pass == 0);
		}
	}
	free(others);
	wb_arena_release(&resolved);

	/* A side or an outline of no style has no width again. */
	for (side = 0; side < 4; side++) {
		style->border_width_cascaded[side] = style->border_width[side];
		if (style->border_style[side] == CSS_BORDER_NONE || style->border_style[side] == CSS_BORDER_HIDDEN)
			style->border_width[side] = 0;
	}
	style->outline_width_cascaded = style->outline_width;
	if (style->outline_style == CSS_BORDER_NONE)
		style->outline_width = 0;

	/* The kept calculations the animations left in the style. */
	cascade_style_hold(engine, style);
}

/* Fills a full array of tracks with zeros and then the first count tracks of a run (a NULL run or a count that is too large is no tracks or CSS_TRACKS). */
static void
cascade_tracks_copy(
	struct css_track *copy,
	const struct css_track *tracks,
	int count)
{
	/* The array starts as zeros so that the tracks past the count are as they were when the style held them inline. */
	memset(copy, 0, (size_t)CSS_TRACKS * sizeof(*copy));

	/* Only a run that exists, and no more than the array holds. */
	if (tracks == NULL || count <= 0)
		return;
	if (count > CSS_TRACKS)
		count = CSS_TRACKS;
	memcpy(copy, tracks, (size_t)count * sizeof(*copy));
}

/* Fills a full array of filter functions with zeros and then the first count functions of a list (a NULL list or a count that is too large is none or CSS_FILTERS). */
static void
cascade_filters_copy(
	struct css_filter *copy,
	const struct css_filter *filters,
	int count)
{
	/* The array starts as zeros so that it is as a zeroed array that was then filled. */
	memset(copy, 0, (size_t)CSS_FILTERS * sizeof(*copy));

	/* Only a list that exists, and no more than the array holds. */
	if (filters == NULL || count <= 0)
		return;
	if (count > CSS_FILTERS)
		count = CSS_FILTERS;
	memcpy(copy, filters, (size_t)count * sizeof(*copy));
}

/* Puts the color in for currentcolor in the drop shadows of the filters and in the box shadows (each list that has one becomes a new shared value). */
static void
cascade_effects_color(
	struct css_engine *engine,
	struct css_style *style)
{
	struct css_filter fixed[CSS_FILTERS];
	struct css_shadow fixed_shadows[CSS_SHADOWS];
	const struct css_filter *list;
	const struct css_filter *filters;
	const struct css_shadow *shadows;
	int count;
	int index;
	int pass;
	unsigned wants;
	int error;

	/* The filters, then the backdrop filters (which items were currentcolor is kept). */
	style->current_filters = 0U;
	style->current_backdrops = 0U;
	style->current_shadows = 0U;
	for (pass = 0; pass < 2; pass++) {
		list = pass == 0 ? style->filters : style->backdrop_filters;
		count = pass == 0 ? style->filter_count : style->backdrop_filter_count;
		if (count > CSS_FILTERS)
			count = CSS_FILTERS;

		/* A list with no drop shadow of currentcolor stays the value it is. */
		wants = 0U;
		for (index = 0; list != NULL && index < count; index++) {
			if (list[index].kind == CSS_FILTER_DROP_SHADOW && list[index].color == CSS_CURRENT_COLOR)
				wants |= 1U << index;
		}
		if (pass == 0)
			style->current_filters = wants;
		else
			style->current_backdrops = wants;
		if (wants == 0U)
			continue;

		/* The color in, and the list as a shared value; with no memory for it the style keeps the mark. */
		cascade_filters_copy(fixed, list, count);
		for (index = 0; index < count; index++) {
			if (fixed[index].kind == CSS_FILTER_DROP_SHADOW && fixed[index].color == CSS_CURRENT_COLOR)
				fixed[index].color = style->color;
		}
		error = cascade_intern_filters(engine, fixed, count, &filters);
		if (error != 0)
			continue;
		if (pass == 0)
			style->filters = filters;
		else
			style->backdrop_filters = filters;
	}

	/* The box shadows, the same way. */
	count = style->shadow_count;
	if (count > CSS_SHADOWS)
		count = CSS_SHADOWS;
	wants = 0U;
	for (index = 0; style->shadows != NULL && index < count; index++) {
		if (style->shadows[index].color == CSS_CURRENT_COLOR)
			wants |= 1U << index;
	}
	style->current_shadows = wants;
	if (wants == 0U)
		return;
	memset(fixed_shadows, 0, sizeof(fixed_shadows));
	memcpy(fixed_shadows, style->shadows, (size_t)count * sizeof(fixed_shadows[0]));
	for (index = 0; index < count; index++) {
		if (fixed_shadows[index].color == CSS_CURRENT_COLOR)
			fixed_shadows[index].color = style->color;
	}
	error = cascade_intern_shadows(engine, fixed_shadows, count, &shadows);
	if (error == 0)
		style->shadows = shadows;
}

/* Finds the @position-try rule of a name that comes last in the sheets (NULL when there is none). */
static const struct css_try_rule *
cascade_try_rule(
	const struct css_engine *engine,
	const struct vm_string *name,
	const void *tree)
{
	const struct cascade_sheet *sheets;
	const struct css_try_rule *found;
	size_t found_sheet;
	size_t index;
	size_t rule;
	size_t media;
	struct css_media_env env;
	int holds;
	int rank;
	int best;

	/* Each sheet's rules in order: the last of the name wins. */
	found = NULL;
	found_sheet = 0;
	sheets = engine->sheets.items;
	for (index = 0; index < engine->sheets.count; index++) {
		if (sheets[index].sheet == NULL)
			continue;

		/* A rule is seen from its own tree and the trees inside it (names are tree-scoped). */
		if (engine->shadow_scopes && sheets[index].sheet->origin == CSS_ORIGIN_AUTHOR) {
			const struct dom_node *visible;
			const struct dom_element *host;
			const struct dom_node *sheet_tree;

			sheet_tree = sheets[index].scope;
			visible = tree;
			while (visible != sheet_tree) {
				host = visible != NULL ? dom_shadow_host(visible) : NULL;
				if (host == NULL) {
					visible = NULL;
					break;
				}
				visible = cascade_tree_scope(host);
			}
			if (visible != sheet_tree)
				continue;
		}

		/* A sheet whose media do not hold gives no rules. */
		holds = 1;
		cascade_media_env(engine, &env);
		for (media = 0; media < sheets[index].media_count && holds; media++)
			holds = css_media_matches(sheets[index].media[media], &env);
		if (!holds)
			continue;
		for (rule = 0; rule < sheets[index].sheet->try_rule_count; rule++) {
			if (!vm_string_equal(sheets[index].sheet->try_rules[rule].name, name))
				continue;

			/* A rule in a later layer outranks one in an earlier layer of the same sheet, and the unlayered outrank all. */
			if (found != NULL && found_sheet == index) {
				rank = sheets[index].sheet->try_rules[rule].layer == 0 ? INT_MAX : sheets[index].sheet->try_rules[rule].layer;
				best = found->layer == 0 ? INT_MAX : found->layer;
				if (rank < best)
					continue;
			}
			found = &sheets[index].sheet->try_rules[rule];
			found_sheet = index;
		}
	}
	return found;
}

/* Keeps the text of a template with a repeat() in the engine's arena, its lengths in ems turned to pixels by the font size (NULL for another template). */
static const char *
cascade_declared(
	struct css_engine *engine,
	const struct css_style *style,
	const struct css_value *value)
{
	struct wb_buffer text;
	const char *source;
	const char *kept;
	char number[40];
	size_t index;
	size_t start;
	size_t length;
	int error;

	/* Only a parsed template with a repeat() has one. */
	if (value->kind != CSS_VALUE_TRACKS || value->tracks == NULL || value->tracks->declared == NULL)
		return NULL;
	source = value->tracks->declared;
	length = strlen(source);

	/* Each number followed by em becomes pixels. */
	wb_buffer_init(&text);
	error = 0;
	for (index = 0; error == 0 && index < length; ) {
		start = index;
		if ((source[index] >= '0' && source[index] <= '9') || (source[index] == '.' && index + 1U < length)) {
			while (index < length && ((source[index] >= '0' && source[index] <= '9') || source[index] == '.'))
				index++;
			if (index + 1U < length && source[index] == 'e' && source[index + 1U] == 'm' &&
			    (index + 2U >= length || !((source[index + 2U] >= 'a' && source[index + 2U] <= 'z') || source[index + 2U] == '-'))) {
				snprintf(number, sizeof(number), "%.6gpx", atof(source + start) * (double)style->font_size);
				error = wb_buffer_append_string(&text, number);
				index += 2U;
				continue;
			}
			error = wb_buffer_append(&text, source + start, index - start);
			continue;
		}
		error = wb_buffer_append_byte(&text, source[index]);
		index++;
	}
	if (error != 0) {
		wb_buffer_release(&text);
		return NULL;
	}
	kept = cascade_keep(engine, wb_buffer_string(&text), text.length + 1U);
	wb_buffer_release(&text);
	return kept;
}

/* Keeps a subgrid template's line names in the engine's arena (NULL for another template). */
static const struct css_subgrid_names *
cascade_subgrid_names(
	struct css_engine *engine,
	const struct css_value *value)
{
	/* Only a parsed subgrid list has them. */
	if (value->kind != CSS_VALUE_TRACKS || value->tracks == NULL || value->tracks->subgrid_names == NULL)
		return NULL;
	return cascade_keep(engine, value->tracks->subgrid_names, sizeof(*value->tracks->subgrid_names));
}

/* Keeps a subgrid template's serialization in the engine's arena (NULL for another template). */
static const char *
cascade_subgrid(
	struct css_engine *engine,
	const struct css_value *value)
{
	/* Only a parsed subgrid list has one. */
	if (value->kind != CSS_VALUE_TRACKS || value->tracks == NULL || value->tracks->subgrid == NULL)
		return NULL;
	return cascade_keep(engine, value->tracks->subgrid, strlen(value->tracks->subgrid) + 1U);
}

/* Sets an inset side to 100% less two computed lengths (pixels or percentages; a percentage keeps its pixels in offset). */
static void
cascade_shape_far(
	const struct css_length *a,
	const struct css_length *b,
	struct css_length *side)
{
	const struct css_length *parts[2];
	size_t index;

	parts[0] = a;
	parts[1] = b;
	side->unit = CSS_UNIT_PERCENT;
	side->value = 100.0f;
	side->offset = 0.0f;
	for (index = 0; index < 2U; index++) {
		if (parts[index] == NULL)
			continue;
		if (parts[index]->unit == CSS_UNIT_PERCENT)
			side->value -= parts[index]->value;
		else
			side->offset -= parts[index]->value;
		side->offset -= parts[index]->offset;
	}
}

/*
 * Turns the computed edges of xywh() (x, y, width, height) or rect() (top, right, bottom, left, auto being the
 * reference box's own edge) into the sides of the inset() they compute to.
 */
static void
cascade_shape_edges(
	int edges,
	struct css_length *inset)
{
	struct css_length from[4];
	int side;

	memcpy(from, inset, sizeof(from));
	if (edges == CSS_SHAPE_EDGES_XYWH) {
		inset[CSS_TOP] = from[1];
		inset[CSS_LEFT] = from[0];
		cascade_shape_far(&from[0], &from[2], &inset[CSS_RIGHT]);
		cascade_shape_far(&from[1], &from[3], &inset[CSS_BOTTOM]);
		return;
	}
	for (side = 0; side < 4; side++) {
		if (from[side].unit == CSS_UNIT_AUTO) {
			inset[side].unit = CSS_UNIT_PERCENT;
			inset[side].value = 0.0f;
			inset[side].offset = 0.0f;
		} else if (side == CSS_RIGHT || side == CSS_BOTTOM) {
			cascade_shape_far(&from[side], NULL, &inset[side]);
		}
	}
}

/* Computes the lengths of a declared shape()'s commands and keeps them in the engine's arena; NULL when they cannot be kept. */
static const struct css_shape_command *
cascade_shape_commands(
	struct css_engine *engine,
	const struct css_declared_shape *declared,
	float font_size)
{
	const struct css_declared_shape_command *from;
	struct css_shape_command *commands;
	struct css_shape_command *to;
	const struct css_shape_command *kept;
	unsigned index;
	unsigned control;
	unsigned axis;

	/* The commands, zeroed (the padding too, for the comparison of kept copies). */
	commands = calloc(declared->command_count, sizeof(*commands));
	if (commands == NULL)
		return NULL;
	for (index = 0; index < declared->command_count; index++) {
		from = &declared->commands[index];
		to = &commands[index];
		to->kind = from->kind;
		to->by = from->by;
		to->controls = from->controls;
		to->radii = from->radii;
		to->sweep = from->sweep;
		to->large = from->large;
		to->rotate = from->rotate;

		/* The end point (hline and vline use the first length alone). */
		if (from->kind != CSS_SHAPE_CLOSE)
			to->point[0] = cascade_length(engine, &from->point[0], font_size);
		if (from->kind != CSS_SHAPE_CLOSE && from->kind != CSS_SHAPE_HLINE && from->kind != CSS_SHAPE_VLINE)
			to->point[1] = cascade_length(engine, &from->point[1], font_size);

		/* The control points and where each is from. */
		for (control = 0; control < from->controls; control++) {
			to->anchor[control] = from->anchor[control];
			for (axis = 0; axis < 2U; axis++)
				to->control[control][axis] = cascade_length(engine, &from->control[control][axis], font_size);
		}

		/* The radii of an arc. */
		for (axis = 0; axis < from->radii; axis++)
			to->radius[axis] = cascade_length(engine, &from->radius[axis], font_size);
	}
	kept = cascade_keep(engine, commands, declared->command_count * sizeof(*commands));
	free(commands);
	return kept;
}

/* Keeps a declared shape in the engine's arena with its lengths computed; the engine keeps one copy of each different shape. */
static const struct css_shape *
cascade_shape(
	struct css_engine *engine,
	const struct css_declared_shape *declared,
	float font_size)
{
	struct css_shape shape;
	struct css_shape *made;
	struct css_length (*points)[2];
	size_t index;

	/* The shape, zeroed (the padding too, for the comparison of kept copies). */
	memset(&shape, 0, sizeof(shape));
	made = &shape;
	made->kind = declared->kind;
	made->box = declared->box;
	made->rounded = declared->rounded;
	made->at_given = declared->at_given;
	made->gradient = declared->gradient == NULL ? NULL : cascade_gradient(engine, declared->gradient, font_size);
	made->point_count = declared->point_count;

	/* Radii and the center. */
	for (index = 0; index < 2U; index++) {
		made->radius_keyword[index] = declared->radius_keyword[index];
		made->at_end[index] = declared->at_end[index];
		if (declared->kind == CSS_SHAPE_CIRCLE || declared->kind == CSS_SHAPE_ELLIPSE) {
			made->radius[index] = cascade_length(engine, &declared->radius[index], font_size);
			made->at[index] = cascade_length(engine, &declared->at[index], font_size);
		}
	}

	/* The inset's sides and corners. */
	if (declared->kind == CSS_SHAPE_INSET) {
		for (index = 0; index < 4U; index++) {
			made->inset[index] = cascade_length(engine, &declared->inset[index], font_size);
			if (declared->rounded) {
				made->round[index][0] = cascade_length(engine, &declared->round[index][0], font_size);
				made->round[index][1] = cascade_length(engine, &declared->round[index][1], font_size);
			}
		}
		if (declared->edges != 0)
			cascade_shape_edges(declared->edges, made->inset);
	}

	/* The polygon's vertices, kept apart from the shape (a shape that cannot keep them is none). */
	if (declared->point_count != 0) {
		points = calloc(declared->point_count, sizeof(*points));
		if (points == NULL)
			return NULL;
		for (index = 0; index < declared->point_count; index++) {
			points[index][0] = cascade_length(engine, &declared->points[index][0], font_size);
			points[index][1] = cascade_length(engine, &declared->points[index][1], font_size);
		}
		made->points = cascade_keep(engine, points, declared->point_count * sizeof(*points));
		free(points);
		if (made->points == NULL)
			return NULL;
	}

	/* The path of shape(): its start and its commands, kept apart from the shape (a shape that cannot keep them is none). */
	if (declared->kind == CSS_SHAPE_PATH) {
		made->evenodd = declared->evenodd;
		made->from[0] = cascade_length(engine, &declared->from[0], font_size);
		made->from[1] = cascade_length(engine, &declared->from[1], font_size);
		made->command_count = declared->command_count;
		made->commands = cascade_shape_commands(engine, declared, font_size);
		if (made->commands == NULL)
			return NULL;
	}

	/* The shape is kept. */
	return cascade_keep(engine, &shape, sizeof(shape));
}

/* Keeps a declared offset-path in the engine's arena with its lengths and its shape computed; the engine keeps one copy of each different path. */
static const struct css_offset_path *
cascade_offset_path(
	struct css_engine *engine,
	const struct css_declared_offset_path *declared,
	float font_size)
{
	struct css_offset_path path;
	size_t index;

	/* The path, zeroed (the padding too, for the comparison of kept copies). */
	memset(&path, 0, sizeof(path));
	path.kind = declared->kind;
	path.box = declared->box;
	path.angle = declared->angle;
	path.size = declared->size;
	path.contain = declared->contain;
	path.at_given = declared->at_given;
	path.url = declared->url;
	if (declared->data != NULL) {
		path.data = cascade_keep(engine, declared->data, strlen(declared->data) + 1U);
		if (path.data == NULL)
			return NULL;
	}
	if (declared->at_given) {
		for (index = 0; index < 2U; index++)
			path.at[index] = cascade_length(engine, &declared->at[index], font_size);
	}
	if (declared->shape != NULL) {
		path.shape = cascade_shape(engine, declared->shape, font_size);
		if (path.shape == NULL)
			return NULL;
	}
	return cascade_keep(engine, &path, sizeof(path));
}

/*
 * Applies one entry of a background longhand's value to the style's own
 * field: the value of the first layer, which the style keeps in its
 * background_* fields.
 */
static void
cascade_background_item(
	struct css_engine *engine,
	struct css_style *style,
	int property,
	const struct css_value *value)
{
	/* The longhand's field or fields. */
	switch (property) {
	case CSS_PROP_BACKGROUND_IMAGE:
		style->background_image = NULL;
		style->background_gradient = NULL;
		style->background_density = 1.0f;
		if (value->kind == CSS_VALUE_URL) {
			style->background_image = value->url;
			if (value->number > 0.0f)
				style->background_density = value->number;
		}
		if (value->kind == CSS_VALUE_GRADIENT)
			style->background_gradient = cascade_gradient(engine, value->gradient, style->font_size);
		break;
	case CSS_PROP_BACKGROUND_REPEAT:
		style->background_repeat = value->keyword;
		break;
	case CSS_PROP_BACKGROUND_CLIP:
		style->background_clip = value->keyword;
		break;
	case CSS_PROP_BACKGROUND_ATTACHMENT:
		style->background_attachment = value->keyword;
		break;
	case CSS_PROP_BACKGROUND_POSITION_X:
	case CSS_PROP_BACKGROUND_POSITION_Y:
		style->background_position[property - CSS_PROP_BACKGROUND_POSITION_X] = cascade_length(engine, value, style->font_size);
		break;
	case CSS_PROP_BACKGROUND_SIZE_WIDTH:
		/* contain and cover size both sides; otherwise the width. */
		style->background_size_keyword = CSS_BACKGROUND_SIZE_LENGTHS;
		if (value->kind == CSS_VALUE_KEYWORD && (value->keyword == CSS_BACKGROUND_SIZE_CONTAIN || value->keyword == CSS_BACKGROUND_SIZE_COVER)) {
			style->background_size_keyword = value->keyword;
			style->background_size[0].unit = CSS_UNIT_AUTO;
			break;
		}

		/* A width of lengths. */
		style->background_size[0] = cascade_nonnegative(cascade_length(engine, value, style->font_size));
		break;
	case CSS_PROP_BACKGROUND_SIZE_HEIGHT:
		style->background_size[1] = cascade_nonnegative(cascade_length(engine, value, style->font_size));
		break;
	default:
		break;
	}
}

/* Tells which of the background's lists a longhand is. */
static int
cascade_background_list(
	int property)
{
	/* Each longhand has its own list. */
	switch (property) {
	case CSS_PROP_BACKGROUND_IMAGE:
		return CSS_BG_LIST_IMAGE;
	case CSS_PROP_BACKGROUND_REPEAT:
		return CSS_BG_LIST_REPEAT;
	case CSS_PROP_BACKGROUND_CLIP:
		return CSS_BG_LIST_CLIP;
	case CSS_PROP_BACKGROUND_ATTACHMENT:
		return CSS_BG_LIST_ATTACHMENT;
	case CSS_PROP_BACKGROUND_POSITION_X:
		return CSS_BG_LIST_POSITION_X;
	case CSS_PROP_BACKGROUND_POSITION_Y:
		return CSS_BG_LIST_POSITION_Y;
	case CSS_PROP_BACKGROUND_SIZE_WIDTH:
		return CSS_BG_LIST_SIZE_WIDTH;
	default:
		break;
	}

	/* The last one. */
	return CSS_BG_LIST_SIZE_HEIGHT;
}

/*
 * Makes lists of one entry each from a style's own background fields (what
 * the style holds for its first layer).
 */
static void
cascade_background_fields(
	const struct css_style *style,
	struct css_background_more *more)
{
	int list;

	/* One entry in every list. */
	memset(more, 0, sizeof(*more));
	for (list = 0; list < CSS_BG_LISTS; list++)
		more->count[list] = 1;
	more->image[0] = style->background_image;
	more->density[0] = style->background_density;
	more->gradient[0] = style->background_gradient;
	more->repeat[0] = style->background_repeat;
	more->clip[0] = style->background_clip;
	more->attachment[0] = style->background_attachment;
	more->position[0][0] = style->background_position[0];
	more->position[1][0] = style->background_position[1];
	more->size_keyword[0] = style->background_size_keyword;
	more->size[0][0] = style->background_size[0];
	more->size[1][0] = style->background_size[1];
}

/*
 * Copies one longhand's entry of one layer from a set of lists to another
 * (each slot is of its own list; the lists' counts are not touched).
 */
static void
cascade_background_copy(
	struct css_background_more *to,
	int to_slot,
	const struct css_background_more *from,
	int from_slot,
	int property)
{
	/* The longhand's arrays. */
	switch (property) {
	case CSS_PROP_BACKGROUND_IMAGE:
		to->image[to_slot] = from->image[from_slot];
		to->density[to_slot] = from->density[from_slot];
		to->gradient[to_slot] = from->gradient[from_slot];
		break;
	case CSS_PROP_BACKGROUND_REPEAT:
		to->repeat[to_slot] = from->repeat[from_slot];
		break;
	case CSS_PROP_BACKGROUND_CLIP:
		to->clip[to_slot] = from->clip[from_slot];
		break;
	case CSS_PROP_BACKGROUND_ATTACHMENT:
		to->attachment[to_slot] = from->attachment[from_slot];
		break;
	case CSS_PROP_BACKGROUND_POSITION_X:
		to->position[0][to_slot] = from->position[0][from_slot];
		break;
	case CSS_PROP_BACKGROUND_POSITION_Y:
		to->position[1][to_slot] = from->position[1][from_slot];
		break;
	case CSS_PROP_BACKGROUND_SIZE_WIDTH:
		to->size_keyword[to_slot] = from->size_keyword[from_slot];
		to->size[0][to_slot] = from->size[0][from_slot];
		break;
	case CSS_PROP_BACKGROUND_SIZE_HEIGHT:
		to->size[1][to_slot] = from->size[1][from_slot];
		break;
	default:
		break;
	}
}

/*
 * Makes the style keep the lists: none when every list has one entry (the
 * style's own fields hold it), otherwise the engine's copy of them (when
 * memory runs out, only the first layer is kept).
 */
static void
cascade_background_finish(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_background_more *more)
{
	int list;
	int several;

	/* Whether any list has more than one entry. */
	several = 0;
	for (list = 0; list < CSS_BG_LISTS; list++) {
		if (more->count[list] > 1)
			several = 1;
	}
	style->background_more = NULL;
	if (!several)
		return;

	/* The engine keeps one copy for each different content. */
	style->background_more = cascade_keep(engine, more, sizeof(*more));
}

/*
 * Gives the lists of the background layers of the style being computed: the
 * layers it keeps (or the one layer its own fields hold) on the first call
 * while its declarations are applied, then the same lists, which each
 * declaration changes in turn.  The style keeps them when the declarations
 * end (cascade_background_flush).
 */
static struct css_background_more *
cascade_background_work(
	struct css_engine *engine,
	const struct css_style *style)
{
	/* The first call: the lists as the style has them now. */
	if (!engine->work.bg_pending) {
		if (style->background_more != NULL)
			memcpy(&engine->work.bg_work, style->background_more, sizeof(engine->work.bg_work));
		else
			cascade_background_fields(style, &engine->work.bg_work);
		engine->work.bg_pending = 1;
	}
	return &engine->work.bg_work;
}

/* Makes the style keep the lists the declarations applied to it ended with (nothing happens when none touched them). */
static void
cascade_background_flush(
	struct css_engine *engine,
	struct css_style *style)
{
	/* No declaration needed the lists. */
	if (!engine->work.bg_pending)
		return;
	engine->work.bg_pending = 0;
	cascade_background_finish(engine, style, &engine->work.bg_work);
}

/*
 * Applies a background longhand's value, which has an entry for each layer
 * when it is a list: the style's own fields end up with the first entry,
 * and the lists with all of them.
 */
static void
cascade_background(
	struct css_engine *engine,
	struct css_style *style,
	int property,
	const struct css_value *value)
{
	struct css_background_more *more;
	struct css_background_more entry;
	static const struct css_background_more none;
	const struct css_value *item;
	int list;
	int layers;
	int index;

	/* One layer, with no list to keep: only the style's own field changes. */
	if (value->kind != CSS_VALUE_LAYERS && style->background_more == NULL && !engine->work.bg_pending) {
		cascade_background_item(engine, style, property, value);
		return;
	}

	/* The lists as they are now. */
	more = cascade_background_work(engine, style);

	/* How many entries the value has. */
	layers = 1;
	if (value->kind == CSS_VALUE_LAYERS && value->layers != NULL && value->layers->count > 1) {
		layers = (int)value->layers->count;
		if (layers > CSS_BACKGROUND_LAYERS)
			layers = CSS_BACKGROUND_LAYERS;
	}

	/* The last entry first, so that the style's fields end with the first one. */
	for (index = layers - 1; index >= 0; index--) {
		item = value;
		if (value->kind == CSS_VALUE_LAYERS && value->layers != NULL)
			item = &value->layers->items[index];
		cascade_background_item(engine, style, property, item);
		cascade_background_fields(style, &entry);
		cascade_background_copy(more, index, &entry, 0, property);
	}

	/* The slots past the entries are empty. */
	for (index = layers; index < CSS_BACKGROUND_LAYERS; index++)
		cascade_background_copy(more, index, &none, 0, property);
	list = cascade_background_list(property);
	more->count[list] = layers;
}

/*
 * Copies one background longhand's list from another style (the longhand's
 * own fields were copied already): the entries of every layer.
 */
static void
cascade_background_inherit(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_style *parent,
	int property)
{
	struct css_background_more *more;
	struct css_background_more from;
	int list;
	int index;

	/* Neither has a list to keep: the fields copied are all there is. */
	if (style->background_more == NULL && !engine->work.bg_pending && parent->background_more == NULL)
		return;

	/* Both sets of lists. */
	more = cascade_background_work(engine, style);
	if (parent->background_more != NULL)
		memcpy(&from, parent->background_more, sizeof(from));
	else
		cascade_background_fields(parent, &from);

	/* The parent's entries replace the style's. */
	list = cascade_background_list(property);
	for (index = 0; index < CSS_BACKGROUND_LAYERS; index++)
		cascade_background_copy(more, index, &from, index, property);
	more->count[list] = from.count[list];
}

/* Applies one entry of an animation longhand's value to the style's own field: the value of the first animation. */
static void
cascade_animation_item(
	struct css_style *style,
	int property,
	const struct css_value *value)
{
	/* The longhand's field. */
	switch (property) {
	case CSS_PROP_ANIMATION_NAME:
		style->animation_name = value->keyword == 2 ? value->ident : NULL;
		break;
	case CSS_PROP_ANIMATION_DURATION:
		style->animation_duration = value->number;
		break;
	case CSS_PROP_ANIMATION_DELAY:
		style->animation_delay = value->number;
		break;
	case CSS_PROP_ANIMATION_PLAY_STATE:
		style->animation_paused = value->keyword == 1;
		break;
	case CSS_PROP_ANIMATION_TIMING_FUNCTION:
		style->animation_timing = value->keyword == 2 ? value->ident : NULL;
		break;
	case CSS_PROP_ANIMATION_ITERATION_COUNT:
		style->animation_iterations = value->number;
		break;
	case CSS_PROP_ANIMATION_DIRECTION:
		style->animation_direction = value->keyword;
		break;
	default:
		break;
	}
}

/* Tells which of the animations' lists a longhand is. */
static int
cascade_animation_list(
	int property)
{
	/* Each longhand has its own list. */
	switch (property) {
	case CSS_PROP_ANIMATION_NAME:
		return CSS_ANIM_LIST_NAME;
	case CSS_PROP_ANIMATION_DURATION:
		return CSS_ANIM_LIST_DURATION;
	case CSS_PROP_ANIMATION_DELAY:
		return CSS_ANIM_LIST_DELAY;
	case CSS_PROP_ANIMATION_PLAY_STATE:
		return CSS_ANIM_LIST_PLAY_STATE;
	case CSS_PROP_ANIMATION_TIMING_FUNCTION:
		return CSS_ANIM_LIST_TIMING;
	case CSS_PROP_ANIMATION_ITERATION_COUNT:
		return CSS_ANIM_LIST_ITERATIONS;
	default:
		break;
	}

	/* The last one. */
	return CSS_ANIM_LIST_DIRECTION;
}

/* Makes lists of one entry each from a style's own animation fields (what the style holds for its first animation). */
static void
cascade_animation_fields(
	const struct css_style *style,
	struct css_animation_more *more)
{
	int list;

	/* One entry in every list. */
	memset(more, 0, sizeof(*more));
	for (list = 0; list < CSS_ANIM_LISTS; list++)
		more->count[list] = 1;
	more->name[0] = style->animation_name;
	more->duration[0] = style->animation_duration;
	more->delay[0] = style->animation_delay;
	more->paused[0] = style->animation_paused;
	more->timing[0] = style->animation_timing;
	more->iterations[0] = style->animation_iterations;
	more->direction[0] = style->animation_direction;
}

/* Copies one longhand's entry of one animation from a set of lists to another (the lists' counts are not touched). */
static void
cascade_animation_copy(
	struct css_animation_more *to,
	int to_slot,
	const struct css_animation_more *from,
	int from_slot,
	int property)
{
	/* The longhand's array. */
	switch (property) {
	case CSS_PROP_ANIMATION_NAME:
		to->name[to_slot] = from->name[from_slot];
		break;
	case CSS_PROP_ANIMATION_DURATION:
		to->duration[to_slot] = from->duration[from_slot];
		break;
	case CSS_PROP_ANIMATION_DELAY:
		to->delay[to_slot] = from->delay[from_slot];
		break;
	case CSS_PROP_ANIMATION_PLAY_STATE:
		to->paused[to_slot] = from->paused[from_slot];
		break;
	case CSS_PROP_ANIMATION_TIMING_FUNCTION:
		to->timing[to_slot] = from->timing[from_slot];
		break;
	case CSS_PROP_ANIMATION_ITERATION_COUNT:
		to->iterations[to_slot] = from->iterations[from_slot];
		break;
	case CSS_PROP_ANIMATION_DIRECTION:
		to->direction[to_slot] = from->direction[from_slot];
		break;
	default:
		break;
	}
}

/* Gives the lists of the animations of the style being computed: as the background's (cascade_background_work). */
static struct css_animation_more *
cascade_animation_work(
	struct css_engine *engine,
	const struct css_style *style)
{
	/* The first call: the lists as the style has them now. */
	if (!engine->work.anim_pending) {
		if (style->animation_more != NULL)
			memcpy(&engine->work.anim_work, style->animation_more, sizeof(engine->work.anim_work));
		else
			cascade_animation_fields(style, &engine->work.anim_work);
		engine->work.anim_pending = 1;
	}
	return &engine->work.anim_work;
}

/* Makes the style keep the lists the declarations applied to it ended with (nothing happens when none touched them). */
static void
cascade_animation_flush(
	struct css_engine *engine,
	struct css_style *style)
{
	int list;
	int several;

	/* No declaration needed the lists. */
	if (!engine->work.anim_pending)
		return;
	engine->work.anim_pending = 0;

	/* Whether any list has more than one entry. */
	several = 0;
	for (list = 0; list < CSS_ANIM_LISTS; list++) {
		if (engine->work.anim_work.count[list] > 1)
			several = 1;
	}
	style->animation_more = NULL;
	if (!several)
		return;

	/* The engine keeps one copy for each different content (when memory runs out, only the first animation is kept). */
	style->animation_more = cascade_keep(engine, &engine->work.anim_work, sizeof(engine->work.anim_work));
}

/*
 * Applies an animation longhand's value, which has an entry for each animation when it is a list: the style's own fields end up with
 * the first entry, and the lists with all of them.
 */
static void
cascade_animation_list_apply(
	struct css_engine *engine,
	struct css_style *style,
	int property,
	const struct css_value *value)
{
	struct css_animation_more *more;
	struct css_animation_more entry;
	static const struct css_animation_more none;
	const struct css_value *item;
	int layers;
	int index;

	/* One animation, with no list to keep: only the style's own field changes. */
	if (value->kind != CSS_VALUE_LAYERS && style->animation_more == NULL && !engine->work.anim_pending) {
		cascade_animation_item(style, property, value);
		return;
	}

	/* The lists as they are now. */
	more = cascade_animation_work(engine, style);

	/* How many entries the value has. */
	layers = 1;
	if (value->kind == CSS_VALUE_LAYERS && value->layers != NULL && value->layers->count > 1) {
		layers = (int)value->layers->count;
		if (layers > CSS_ANIMATIONS)
			layers = CSS_ANIMATIONS;
	}

	/* The last entry first, so that the style's fields end with the first one. */
	for (index = layers - 1; index >= 0; index--) {
		item = value;
		if (value->kind == CSS_VALUE_LAYERS && value->layers != NULL)
			item = &value->layers->items[index];
		cascade_animation_item(style, property, item);
		cascade_animation_fields(style, &entry);
		cascade_animation_copy(more, index, &entry, 0, property);
	}

	/* The slots past the entries are empty. */
	for (index = layers; index < CSS_ANIMATIONS; index++)
		cascade_animation_copy(more, index, &none, 0, property);
	more->count[cascade_animation_list(property)] = layers;
}

/* Copies one animation longhand's list from another style (the longhand's own field was copied already): the entries of every animation. */
static void
cascade_animation_inherit(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_style *parent,
	int property)
{
	struct css_animation_more *more;
	struct css_animation_more from;
	int list;
	int index;

	/* Neither has a list to keep: the field copied is all there is. */
	if (style->animation_more == NULL && !engine->work.anim_pending && parent->animation_more == NULL)
		return;

	/* Both sets of lists. */
	more = cascade_animation_work(engine, style);
	if (parent->animation_more != NULL)
		memcpy(&from, parent->animation_more, sizeof(from));
	else
		cascade_animation_fields(parent, &from);

	/* The parent's entries replace the style's. */
	list = cascade_animation_list(property);
	for (index = 0; index < CSS_ANIMATIONS; index++)
		cascade_animation_copy(more, index, &from, index, property);
	more->count[list] = from.count[list];
}

/* How many animations a style has: the entries of its name list, at most CSS_ANIMATIONS. */
int
css_animation_count(
	const struct css_style *style)
{
	/* One animation when no list has more than an entry. */
	if (style->animation_more == NULL)
		return 1;
	return style->animation_more->count[CSS_ANIM_LIST_NAME];
}

/* Whether an item of the text of a comma-separated list of fill modes (the one an animation's index falls on) makes it fill forwards or backwards. */
static void
cascade_animation_fill(
	const struct vm_string *fill,
	int index,
	int *forwards,
	int *backwards)
{
	size_t start;
	unsigned first;
	unsigned second;

	*forwards = 0;
	*backwards = 0;
	if (fill == NULL)
		return;

	start = cascade_effect_item(fill, index);

	/* The keywords are matched without case: a longhand keeps the case it was written in. */
	first = start < fill->length ? (unsigned)(vm_string_at(fill, start) | 0x20) : 0U;
	second = start + 1U < fill->length ? (unsigned)(vm_string_at(fill, start + 1U) | 0x20) : 0U;
	*backwards = first == 'b';
	*forwards = first == 'f' || (*backwards && second == 'o');
}

/* Resolves the entries of the lists for one animation: a list shorter than the names repeats from its start. */
void
css_animation_at(
	const struct css_style *style,
	int index,
	struct css_animation *out)
{
	const struct css_animation_more *more;

	/* The style's own fields: the first animation (they are the first entry of every list). */
	memset(out, 0, sizeof(*out));
	out->name = style->animation_name;
	out->duration = style->animation_duration;
	out->delay = style->animation_delay;
	out->paused = style->animation_paused;
	out->timing = style->animation_timing;
	out->iterations = style->animation_iterations;
	out->direction = style->animation_direction;
	more = style->animation_more;
	if (more != NULL && index > 0) {
		out->name = more->name[index % more->count[CSS_ANIM_LIST_NAME]];
		out->duration = more->duration[index % more->count[CSS_ANIM_LIST_DURATION]];
		out->delay = more->delay[index % more->count[CSS_ANIM_LIST_DELAY]];
		out->paused = more->paused[index % more->count[CSS_ANIM_LIST_PLAY_STATE]];
		out->timing = more->timing[index % more->count[CSS_ANIM_LIST_TIMING]];
		out->iterations = more->iterations[index % more->count[CSS_ANIM_LIST_ITERATIONS]];
		out->direction = more->direction[index % more->count[CSS_ANIM_LIST_DIRECTION]];
	}
	cascade_animation_fill(style->animation_fill_mode, index, &out->forwards, &out->backwards);
	out->composite = cascade_composite_item(style->animation_composition, index);
}

/* Whether some animation of a style has a name: it is not none. */
int
css_style_animates(
	const struct css_style *style)
{
	const struct css_animation_more *more;
	int index;

	if (style->animation_name != NULL)
		return 1;
	more = style->animation_more;
	if (more == NULL)
		return 0;
	for (index = 1; index < more->count[CSS_ANIM_LIST_NAME]; index++) {
		if (more->name[index] != NULL)
			return 1;
	}
	return 0;
}

/* How many layers a style's background has: the entries of its image list. */
int
css_background_layer_count(
	const struct css_style *style)
{
	/* One layer when no list has more than an entry. */
	if (style->background_more == NULL)
		return 1;
	return style->background_more->count[CSS_BG_LIST_IMAGE];
}

/*
 * Resolves the entries of the lists for one layer: a list shorter than the
 * image list repeats from its start, and a longer one is cut off.
 */
void
css_background_layer(
	const struct css_style *style,
	int index,
	struct css_background_layer *layer)
{
	const struct css_background_more *more;
	int slot;

	/* One layer: the style's own fields. */
	more = style->background_more;
	if (more == NULL) {
		layer->image = style->background_image;
		layer->density = style->background_density;
		layer->gradient = style->background_gradient;
		layer->repeat = style->background_repeat;
		layer->clip = style->background_clip;
		layer->attachment = style->background_attachment;
		layer->position[0] = style->background_position[0];
		layer->position[1] = style->background_position[1];
		layer->size_keyword = style->background_size_keyword;
		layer->size[0] = style->background_size[0];
		layer->size[1] = style->background_size[1];
		return;
	}

	/* The image list. */
	slot = index % more->count[CSS_BG_LIST_IMAGE];
	layer->image = more->image[slot];
	layer->density = more->density[slot];
	layer->gradient = more->gradient[slot];

	/* The other lists, each cycled over its own length. */
	layer->repeat = more->repeat[index % more->count[CSS_BG_LIST_REPEAT]];
	layer->clip = more->clip[index % more->count[CSS_BG_LIST_CLIP]];
	layer->attachment = more->attachment[index % more->count[CSS_BG_LIST_ATTACHMENT]];
	layer->position[0] = more->position[0][index % more->count[CSS_BG_LIST_POSITION_X]];
	layer->position[1] = more->position[1][index % more->count[CSS_BG_LIST_POSITION_Y]];
	slot = index % more->count[CSS_BG_LIST_SIZE_WIDTH];
	layer->size_keyword = more->size_keyword[slot];
	layer->size[0] = more->size[0][slot];
	layer->size[1] = more->size[1][index % more->count[CSS_BG_LIST_SIZE_HEIGHT]];
}

/*
 * Resolves a style's border image: the initial values when the style has none.
 */
void
css_border_image_get(
	const struct css_style *style,
	struct css_border_image *out)
{
	/* A style without one has every part initial. */
	if (style->border_image == NULL) {
		cascade_border_image_initial(out);
		return;
	}

	/* A copy of the kept one. */
	*out = *style->border_image;
}

/* Fills a border image with the initial values of its five longhands. */
static void
cascade_border_image_initial(
	struct css_border_image *image)
{
	int side;

	/* none, a slice of the whole image, a width of the border's own, no outset, stretched. */
	memset(image, 0, sizeof(*image));
	image->density = 1.0f;
	for (side = 0; side < 4; side++) {
		image->slice[side].value = 100.0f;
		image->slice[side].unit = CSS_UNIT_PERCENT;
		image->width[side].value = 1.0f;
		image->width[side].unit = CSS_UNIT_NUMBER;
		image->outset[side].value = 0.0f;
		image->outset[side].unit = CSS_UNIT_NUMBER;
	}
}

/* Sets a style's border image: none when it is the initial one, otherwise the engine's one copy of it. */
static void
cascade_border_image_store(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_border_image *image)
{
	struct css_border_image initial;

	/* The initial border image is the style's default, which takes no memory. */
	cascade_border_image_initial(&initial);
	style->border_image = NULL;
	if (memcmp(image, &initial, sizeof(initial)) == 0)
		return;

	/* One copy for every style with the same border image. */
	style->border_image = cascade_keep(engine, image, sizeof(*image));
}

/* Applies a declared value of one of the border image's longhands. */
static void
cascade_border_image(
	struct css_engine *engine,
	struct css_style *style,
	int property,
	const struct css_value *value)
{
	struct css_border_image image;
	const struct css_value *side_value;
	int side;

	/* The style's border image, of which one part changes. */
	css_border_image_get(style, &image);
	switch (property) {
	case CSS_PROP_BORDER_IMAGE_SOURCE:
		/* An image's URL, a gradient, or none. */
		image.image = NULL;
		image.gradient = NULL;
		image.density = 1.0f;
		if (value->kind == CSS_VALUE_URL) {
			image.image = value->url;
			if (value->number > 0.0f)
				image.density = value->number;
		}
		if (value->kind == CSS_VALUE_GRADIENT)
			image.gradient = cascade_gradient(engine, value->gradient, style->font_size);
		break;
	case CSS_PROP_BORDER_IMAGE_SLICE:
		/* Four numbers (the image's pixels) or percentages, and fill. */
		if (value->kind != CSS_VALUE_INSET || value->inset == NULL)
			return;
		for (side = 0; side < 4; side++) {
			side_value = &value->inset->lengths[side];
			image.slice[side].value = side_value->number;
			image.slice[side].offset = 0.0f;
			image.slice[side].unit = CSS_UNIT_PERCENT;
			if (side_value->kind == CSS_VALUE_NUMBER)
				image.slice[side].unit = CSS_UNIT_NUMBER;
		}
		image.fill = value->keyword;
		break;
	case CSS_PROP_BORDER_IMAGE_WIDTH:
		/* Four multiples of the border's width, lengths, percentages or auto. */
		if (value->kind != CSS_VALUE_INSET || value->inset == NULL)
			return;
		for (side = 0; side < 4; side++) {
			side_value = &value->inset->lengths[side];
			if (side_value->kind == CSS_VALUE_NUMBER) {
				image.width[side].value = side_value->number;
				image.width[side].offset = 0.0f;
				image.width[side].unit = CSS_UNIT_NUMBER;
			} else {
				image.width[side] = cascade_length(engine, side_value, style->font_size);
			}
		}
		break;
	case CSS_PROP_BORDER_IMAGE_OUTSET:
		/* Four multiples of the border's width, or lengths. */
		if (value->kind != CSS_VALUE_INSET || value->inset == NULL)
			return;
		for (side = 0; side < 4; side++) {
			side_value = &value->inset->lengths[side];
			if (side_value->kind == CSS_VALUE_NUMBER) {
				image.outset[side].value = side_value->number;
				image.outset[side].offset = 0.0f;
				image.outset[side].unit = CSS_UNIT_NUMBER;
			} else {
				image.outset[side] = cascade_length(engine, side_value, style->font_size);
			}
		}
		break;
	case CSS_PROP_BORDER_IMAGE_REPEAT:
		/* How the tiles repeat across (the low part) and down. */
		if (value->kind != CSS_VALUE_KEYWORD)
			return;
		image.repeat[0] = value->keyword % 4;
		image.repeat[1] = value->keyword / 4;
		break;
	default:
		return;
	}

	/* The changed border image. */
	cascade_border_image_store(engine, style, &image);
}

/* Takes one part of the parent's border image (the initial style's is the initial part). */
static void
cascade_border_image_inherit(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_style *parent,
	int property)
{
	struct css_border_image image;
	struct css_border_image theirs;

	/* The style's border image and the parent's. */
	css_border_image_get(style, &image);
	css_border_image_get(parent, &theirs);
	switch (property) {
	case CSS_PROP_BORDER_IMAGE_SOURCE:
		image.image = theirs.image;
		image.gradient = theirs.gradient;
		image.density = theirs.density;
		break;
	case CSS_PROP_BORDER_IMAGE_SLICE:
		memcpy(image.slice, theirs.slice, sizeof(image.slice));
		image.fill = theirs.fill;
		break;
	case CSS_PROP_BORDER_IMAGE_WIDTH:
		memcpy(image.width, theirs.width, sizeof(image.width));
		break;
	case CSS_PROP_BORDER_IMAGE_OUTSET:
		memcpy(image.outset, theirs.outset, sizeof(image.outset));
		break;
	case CSS_PROP_BORDER_IMAGE_REPEAT:
		memcpy(image.repeat, theirs.repeat, sizeof(image.repeat));
		break;
	default:
		return;
	}

	/* The changed border image. */
	cascade_border_image_store(engine, style, &image);
}

/*
 * Keeps a gradient in the engine's arena: its pixels scaled by the page zoom
 * as every length is, its ems turned to pixels by the font size.
 */
static const struct css_gradient *
cascade_gradient(
	struct css_engine *engine,
	const struct css_gradient *gradient,
	float font_size)
{
	struct css_gradient resolved;
	struct css_gradient_stop *stop;
	struct css_gradient_length *length;
	unsigned index;

	/* A copy, with the padding of the original so that equal gradients keep equal bytes. */
	memcpy(&resolved, gradient, sizeof(resolved));

	/* Each stop and hint position in pixels or ems. */
	for (index = 0; index < resolved.count; index++) {
		stop = &resolved.stops[index];
		if (stop->unit == CSS_GRADIENT_AT_EM) {
			stop->position *= font_size;
			stop->unit = CSS_GRADIENT_AT_PX;
		} else if (stop->unit == CSS_GRADIENT_AT_PX) {
			stop->position *= engine->work.zoom_eff;
		}
	}

	/* Each radius: the pixels scaled, the ems added as pixels. */
	for (index = 0; index < 2U; index++) {
		length = &resolved.radius[index];
		length->pixels = length->pixels * engine->work.zoom_eff + length->ems * font_size;
		length->ems = 0.0f;
	}

	/* Each coordinate of the center, the same way. */
	for (index = 0; index < 2U; index++) {
		length = &resolved.at[index];
		length->pixels = length->pixels * engine->work.zoom_eff + length->ems * font_size;
		length->ems = 0.0f;
	}

	/* The kept copy. */
	return cascade_keep(engine, &resolved, sizeof(resolved));
}

/*
 * Keeps a gradient again with the color in for currentcolor in its stops: the
 * gradient itself when no stop is currentcolor, or when memory runs out.
 */
static const struct css_gradient *
cascade_gradient_color(
	struct css_engine *engine,
	const struct css_gradient *gradient,
	uint32_t color)
{
	struct css_gradient resolved;
	const struct css_gradient *kept;
	unsigned index;
	int wants;

	/*
	 * A gradient with no stop of currentcolor stays the value it is.  A stop the parent already put its color in (an inherited
	 * gradient keeps the mark) takes this element's color, and one whose color comes out the same leaves the gradient as it is.
	 */
	if (gradient == NULL)
		return NULL;
	memcpy(&resolved, gradient, sizeof(resolved));
	wants = 0;
	for (index = 0; index < resolved.count && index < CSS_GRADIENT_STOPS; index++) {
		if (!resolved.stops[index].hint &&
		    (resolved.stops[index].color == CSS_CURRENT_COLOR || (resolved.current_stops & (1U << index)) != 0U)) {
			resolved.stops[index].color = color;
			resolved.current_stops |= 1U << index;
			wants = 1;
		}
	}
	if (!wants || memcmp(&resolved, gradient, sizeof(resolved)) == 0)
		return gradient;

	/* The copy with the color in, shared with every other style of the same gradient. */
	kept = cascade_keep(engine, &resolved, sizeof(resolved));
	return kept != NULL ? kept : gradient;
}

/* Puts the color in for currentcolor in the stops of each gradient of a style (a list that has one becomes a new shared value). */
static void
cascade_gradients_color(
	struct css_engine *engine,
	struct css_style *style)
{
	struct css_background_more more;
	struct css_border_image image;
	struct css_shape shape;
	const void *kept;
	int slot;
	int wants;

	/* The background's first layer and the mask. */
	style->background_gradient = cascade_gradient_color(engine, style->background_gradient, style->color);
	style->mask_gradient = cascade_gradient_color(engine, style->mask_gradient, style->color);

	/* The background's other layers (slot 0 is the first layer, which comes out the same copy). */
	if (style->background_more != NULL) {
		memcpy(&more, style->background_more, sizeof(more));
		wants = 0;
		for (slot = 0; slot < CSS_BACKGROUND_LAYERS; slot++) {
			kept = cascade_gradient_color(engine, more.gradient[slot], style->color);
			if (kept != more.gradient[slot]) {
				more.gradient[slot] = kept;
				wants = 1;
			}
		}
		kept = wants ? cascade_keep(engine, &more, sizeof(more)) : NULL;
		if (kept != NULL)
			style->background_more = kept;
	}

	/* The border image's. */
	if (style->border_image != NULL && style->border_image->gradient != NULL) {
		memcpy(&image, style->border_image, sizeof(image));
		image.gradient = cascade_gradient_color(engine, image.gradient, style->color);
		kept = image.gradient != style->border_image->gradient ? cascade_keep(engine, &image, sizeof(image)) : NULL;
		if (kept != NULL)
			style->border_image = kept;
	}

	/* shape-outside's (the color's transparency decides the shape). */
	if (style->shape_outside != NULL && style->shape_outside->gradient != NULL) {
		memcpy(&shape, style->shape_outside, sizeof(shape));
		shape.gradient = cascade_gradient_color(engine, shape.gradient, style->color);
		kept = shape.gradient != style->shape_outside->gradient ? cascade_keep(engine, &shape, sizeof(shape)) : NULL;
		if (kept != NULL)
			style->shape_outside = kept;
	}
}

/* Hashes the bytes of a kept value (FNV-1a). */
static uint64_t
cascade_kept_hash(
	const void *data,
	size_t size)
{
	const unsigned char *bytes;
	uint64_t hash;
	size_t index;

	bytes = data;
	hash = 0xcbf29ce484222325ULL;
	for (index = 0; index < size; index++) {
		hash ^= bytes[index];
		hash *= 0x100000001b3ULL;
	}
	return hash;
}

/* Finds the place of the table a hash probes to: the one holding the value, or the free one it would go to. */
static struct cascade_kept *
cascade_kept_slot(
	struct cascade_kept *table,
	size_t capacity,
	uint64_t hash,
	const void *data,
	size_t size)
{
	struct cascade_kept *slot;
	size_t index;

	/* Probes on until a free place or the value. */
	index = (size_t)hash & (capacity - 1U);
	for (;;) {
		slot = &table[index];
		if (slot->data == NULL)
			return slot;
		if (slot->hash == hash && slot->size == size && memcmp(slot->data, data, size) == 0)
			return slot;
		index = (index + 1U) & (capacity - 1U);
	}
}

/* Doubles the table of kept values and moves every entry to the place its hash probes to. */
static int
cascade_kept_grow(
	struct css_engine *engine)
{
	struct cascade_kept *table;
	struct cascade_kept *slot;
	size_t capacity;
	size_t index;

	/* The larger, empty table. */
	capacity = engine->home->kept_capacity * 2U;
	if (capacity < 256U)
		capacity = 256U;
	table = calloc(capacity, sizeof(*table));
	if (table == NULL)
		return ENOMEM;

	/* The entries, each to the free place it probes to. */
	for (index = 0; index < engine->home->kept_capacity; index++) {
		if (engine->home->kept_table[index].data == NULL)
			continue;
		slot = cascade_kept_slot(table, capacity, engine->home->kept_table[index].hash, engine->home->kept_table[index].data, engine->home->kept_table[index].size);
		*slot = engine->home->kept_table[index];
	}
	free(engine->home->kept_table);
	engine->home->kept_table = table;
	engine->home->kept_capacity = capacity;
	return 0;
}

/* Takes bytes of the engine's arena for a value kept until the engine goes, and counts them (css_engine_arena_bytes). */
static void *
cascade_arena_take(
	struct css_engine *engine,
	size_t size)
{
	void *piece;

	/* The arena is shared by the lanes of an engine that lanes on several threads share: they take turns. */
	cascade_lock_enter(engine);

	/* The bytes, counted only when they were given. */
	piece = wb_arena_alloc(&engine->home->arena, size);
	if (piece != NULL)
		engine->home->stat_arena += size;

	cascade_lock_leave(engine);

	/* The bytes (NULL for no memory). */
	return piece;
}

/*
 * Takes the engine's lock of its tables of values while lanes on several threads share it (css_engine_concurrent_begin),
 * once for the nested calls of the same lane (the functions that take the lock call each other).  Without sharing it does
 * nothing.  The engine's lock and the process's lock of the atoms (css_atom_enter) are never held together: nothing
 * that holds one asks for the other.
 */
static void
cascade_lock_enter(
	struct css_engine *engine)
{
	/* Nothing is shared: no lock. */
	if (engine->lanes_lock == NULL)
		return;

	/* The outermost take of this lane locks, and is counted. */
	if (engine->work.lock_depth == 0U) {
		wb_mutex_lock(engine->lanes_lock);
		engine->work.lock_count++;
	}
	engine->work.lock_depth++;
}

/* Gives back what cascade_lock_enter took: the lock itself when the outermost take ends. */
static void
cascade_lock_leave(
	struct css_engine *engine)
{
	/* Nothing is shared: nothing was taken. */
	if (engine->lanes_lock == NULL)
		return;

	/* The outermost take unlocks. */
	assert(engine->work.lock_depth > 0U);
	engine->work.lock_depth--;
	if (engine->work.lock_depth == 0U)
		wb_mutex_unlock(engine->lanes_lock);
}

/* Finds or adds the value of count tracks in the shared table of values, under the engine's lock. */
static int
cascade_intern_tracks(
	struct css_engine *engine,
	const struct css_track *tracks,
	int count,
	const struct css_track **items)
{
	int error;

	/* The table is shared by the lanes of the engine. */
	cascade_lock_enter(engine);

	error = css_intern_tracks(engine->intern, tracks, count, items);

	cascade_lock_leave(engine);

	/* What the table reported. */
	return error;
}

/* Finds or adds the value of count filters in the shared table of values, under the engine's lock. */
static int
cascade_intern_filters(
	struct css_engine *engine,
	const struct css_filter *filters,
	int count,
	const struct css_filter **items)
{
	int error;

	/* The table is shared by the lanes of the engine. */
	cascade_lock_enter(engine);

	error = css_intern_filters(engine->intern, filters, count, items);

	cascade_lock_leave(engine);

	/* What the table reported. */
	return error;
}

/* Finds or adds the value of count transform functions in the shared table of values, under the engine's lock. */
static int
cascade_intern_transforms(
	struct css_engine *engine,
	const struct css_transform_op *ops,
	int count,
	const struct css_transform_op **items)
{
	int error;

	/* The table is shared by the lanes of the engine. */
	cascade_lock_enter(engine);

	error = css_intern_transforms(engine->intern, ops, count, items);

	cascade_lock_leave(engine);

	/* What the table reported. */
	return error;
}

/* Finds or adds the value of count box shadows in the shared table of values, under the engine's lock. */
static int
cascade_intern_shadows(
	struct css_engine *engine,
	const struct css_shadow *shadows,
	int count,
	const struct css_shadow **items)
{
	int error;

	/* The table is shared by the lanes of the engine. */
	cascade_lock_enter(engine);

	error = css_intern_shadows(engine->intern, shadows, count, items);

	cascade_lock_leave(engine);

	/* What the table reported. */
	return error;
}

/* Mixes a channel's value in two styles, whose shared values come from the engine's table, under the engine's lock. */
static int
cascade_motion_style_mix(
	struct css_engine *engine,
	int channel,
	const struct css_style *a,
	const struct css_style *b,
	float t,
	struct css_style *out)
{
	int error;

	/* The mix may add to the shared table of values. */
	cascade_lock_enter(engine);

	error = css_motion_style_mix(channel, a, b, t, engine->intern, &engine->home->calc_holder, out);

	cascade_lock_leave(engine);

	/* What the mix reported. */
	return error;
}

/* Composes a channel's value over the one under it, under the engine's lock for the same reason. */
static int
cascade_motion_style_compose(
	struct css_engine *engine,
	int channel,
	int accumulate,
	const struct css_style *under,
	struct css_style *value)
{
	int error;

	/* The composition may add to the shared table of values. */
	cascade_lock_enter(engine);

	error = css_motion_style_compose(channel, accumulate, under, engine->intern, value);

	cascade_lock_leave(engine);

	/* What the composition reported. */
	return error;
}

/* Copies a value into the engine's arena, once for each different value. */
static const void *
cascade_keep(
	struct css_engine *engine,
	const void *data,
	size_t size)
{
	struct cascade_kept *slot;
	const void *kept;
	uint64_t hash;
	void *copy;
	int error;

	/* The table of kept values is shared by the lanes of the engine: the lookup and the insert are one turn. */
	cascade_lock_enter(engine);
	kept = NULL;

	/* A copy kept before with the same bytes. */
	hash = cascade_kept_hash(data, size);
	if (engine->home->kept_capacity != 0) {
		slot = cascade_kept_slot(engine->home->kept_table, engine->home->kept_capacity, hash, data, size);
		if (slot->data != NULL) {
			kept = slot->data;
			goto done;
		}
	}

	/* A new copy. */
	copy = cascade_arena_take(engine, size);
	if (copy == NULL)
		goto done;
	memcpy(copy, data, size);

	/* A place for it: the table is at most half full. */
	if ((engine->home->kept_count + 1U) * 2U > engine->home->kept_capacity) {
		error = cascade_kept_grow(engine);
		if (error != 0)
			goto done;
	}
	slot = cascade_kept_slot(engine->home->kept_table, engine->home->kept_capacity, hash, copy, size);
	slot->data = copy;
	slot->size = size;
	slot->hash = hash;
	engine->home->kept_count++;

	/* Succeeded: the copy lives as long as the engine. */
	kept = copy;

done:
	cascade_lock_leave(engine);

	/* The copy (NULL for no memory). */
	return kept;
}

/* Keeps a sum with anchor functions with its ems and rems in pixels, its fallbacks with anchor functions of their own too (NULL when memory runs out). */
static const struct css_anchor_expr *
cascade_anchor_resolve(
	struct css_engine *engine,
	const struct css_style *style,
	const struct css_anchor_expr *expr)
{
	struct css_anchor_expr resolved;
	struct css_anchor_query *query;
	float container_width;
	float container_height;
	float zoom;
	float rem;
	float vmin;
	float vmax;
	int index;

	/* Pixels and rems scale with the zoom as other lengths do; ems are of the font size, already zoomed. */
	zoom = engine->work.zoom_eff;
	rem = engine->root_font_size / engine->root_zoom * zoom;

	vmin = engine->viewport_width < engine->viewport_height ? engine->viewport_width : engine->viewport_height;
	vmax = engine->viewport_width > engine->viewport_height ? engine->viewport_width : engine->viewport_height;

	memset(&resolved, 0, sizeof(resolved));
	resolved.px = expr->px * zoom + expr->em * style->font_size + expr->ex * style->font_size * 0.5f + expr->rem * rem +
	    expr->lh * engine->work.line_px + expr->rlh * engine->root_line_px / engine->root_zoom * zoom +
	    (expr->vw * engine->viewport_width + expr->vh * engine->viewport_height + expr->vmin * vmin + expr->vmax * vmax) / 100.0f * zoom;
	if (expr->cqw != 0.0f || expr->cqh != 0.0f) {
		cascade_container(engine, &container_width, &container_height);
		resolved.px += (expr->cqw * container_width + expr->cqh * container_height) / 100.0f;
	}
	resolved.percent = expr->percent;
	resolved.has_percent = expr->has_percent;
	resolved.count = expr->count;
	for (index = 0; index < expr->count; index++) {
		query = &resolved.terms[index];
		*query = expr->terms[index];
		query->fallback_px = query->fallback_px * zoom + query->fallback_em * style->font_size + query->fallback_rem * rem;
		query->fallback_em = 0;
		query->fallback_rem = 0;
		if (query->fallback_expr != NULL) {
			query->fallback_expr = cascade_anchor_resolve(engine, style, query->fallback_expr);
			if (query->fallback_expr == NULL)
				return NULL;
		}
		if (query->math != CSS_ANCHOR_MATH_NONE) {
			struct css_anchor_expr args[CSS_ANCHOR_MATH_ARGS];
			const struct css_anchor_expr *one;
			int at;

			for (at = 0; at < query->math_count && at < CSS_ANCHOR_MATH_ARGS; at++) {
				one = cascade_anchor_resolve(engine, style, &query->math_args[at]);
				if (one == NULL)
					return NULL;
				args[at] = *one;
			}
			query->math_args = cascade_keep(engine, args, (size_t)at * sizeof(args[0]));
			if (query->math_args == NULL)
				return NULL;
		}
	}
	return cascade_keep(engine, &resolved, sizeof(resolved));
}

/*
 * Puts a sum with anchor functions in an inset's or a size's anchor slot
 * (ems and rems in pixels) and marks the property's length as anchored.
 */
static void
cascade_anchor(
	struct css_engine *engine,
	struct css_style *style,
	int property,
	const struct css_anchor_expr *expr)
{
	struct css_length *length;
	int slot;

	/* The slot and the length of the property. */
	switch (property) {
	case CSS_PROP_TOP:
	case CSS_PROP_RIGHT:
	case CSS_PROP_BOTTOM:
	case CSS_PROP_LEFT:
		slot = property - CSS_PROP_TOP;
		length = &style->offset[slot];
		break;
	case CSS_PROP_WIDTH:
		slot = CSS_ANCHOR_SLOT_WIDTH;
		length = &style->width;
		break;
	case CSS_PROP_HEIGHT:
		slot = CSS_ANCHOR_SLOT_HEIGHT;
		length = &style->height;
		break;
	case CSS_PROP_MIN_WIDTH:
		slot = CSS_ANCHOR_SLOT_MIN_WIDTH;
		length = &style->min_width;
		break;
	case CSS_PROP_MIN_HEIGHT:
		slot = CSS_ANCHOR_SLOT_MIN_HEIGHT;
		length = &style->min_height;
		break;
	case CSS_PROP_MAX_WIDTH:
		slot = CSS_ANCHOR_SLOT_MAX_WIDTH;
		length = &style->max_width;
		break;
	case CSS_PROP_MAX_HEIGHT:
		slot = CSS_ANCHOR_SLOT_MAX_HEIGHT;
		length = &style->max_height;
		break;
	case CSS_PROP_MARGIN_TOP:
	case CSS_PROP_MARGIN_RIGHT:
	case CSS_PROP_MARGIN_BOTTOM:
	case CSS_PROP_MARGIN_LEFT:
		slot = CSS_ANCHOR_SLOT_MARGIN_TOP + (property - CSS_PROP_MARGIN_TOP);
		length = &style->margin[property - CSS_PROP_MARGIN_TOP];
		break;
	default:
		return;
	}

	/* The sum in pixels, kept (its fallbacks with anchor functions too), and the length marked. */
	style->anchor[slot] = cascade_anchor_resolve(engine, style, expr);
	length->unit = CSS_UNIT_ANCHOR;
	length->value = 0;
	length->offset = 0;
	if (style->anchor[slot] == NULL)
		length->unit = CSS_UNIT_AUTO;
}

/* Keeps a content value in the engine's arena (one copy of each distinct value); NULL when there is no memory. */
static const struct css_content *
cascade_keep_content(
	struct css_engine *engine,
	const struct css_content *content)
{
	struct css_content_item items[VALUES_CONTENT_ITEMS];
	struct css_content made;
	struct css_content_item *kept_items;
	size_t index;

	/* The items are rebuilt field by field so the bytes compared for a copy kept before hold no padding. */
	memset(items, 0, sizeof(items));
	memset(&made, 0, sizeof(made));
	if (content->count > VALUES_CONTENT_ITEMS)
		return NULL;
	for (index = 0; index < content->count; index++) {
		items[index].kind = content->items[index].kind;
		items[index].counter_style = content->items[index].counter_style;
		items[index].is_alt = content->items[index].is_alt;
		items[index].text = content->items[index].text;
		items[index].separator = content->items[index].separator;
		items[index].style_name = content->items[index].style_name;
	}

	/* A value without items (url()) keeps only its list. */
	kept_items = NULL;
	if (content->count > 0) {
		kept_items = (struct css_content_item *)(uintptr_t)cascade_keep(engine, items, content->count * sizeof(items[0]));
		if (kept_items == NULL)
			return NULL;
	}
	made.items = kept_items;
	made.count = content->count;

	/* Succeeded: the list lives as long as the engine. */
	return cascade_keep(engine, &made, sizeof(made));
}

/* Keeps a quotes value in the engine's arena (one copy of each distinct value); NULL when there is no memory. */
static const struct css_quotes *
cascade_keep_quotes(
	struct css_engine *engine,
	const struct css_quotes *quotes)
{
	struct css_quotes made;
	size_t index;

	/* Rebuilt field by field so the bytes compared for a copy kept before hold no padding. */
	memset(&made, 0, sizeof(made));
	made.count = quotes->count > CSS_QUOTE_STRINGS ? CSS_QUOTE_STRINGS : quotes->count;
	for (index = 0; index < made.count; index++)
		made.strings[index] = quotes->strings[index];
	return cascade_keep(engine, &made, sizeof(made));
}

/* Keeps the counter list of a declared value (NULL for none) in the engine's arena (one copy of each distinct list). */
static const struct css_counter_list *
cascade_keep_counters(
	struct css_engine *engine,
	const struct css_value *value)
{
	struct css_counter_list made;
	size_t index;

	if (value->kind != CSS_VALUE_COUNTERS || value->counters == NULL || value->counters->count == 0)
		return NULL;

	/* Rebuilt field by field so the bytes compared for a copy kept before hold no padding. */
	memset(&made, 0, sizeof(made));
	made.count = value->counters->count > CSS_COUNTER_OPS ? CSS_COUNTER_OPS : value->counters->count;
	for (index = 0; index < made.count; index++) {
		made.ops[index].name = value->counters->ops[index].name;
		made.ops[index].value = value->counters->ops[index].value;
	}
	return cascade_keep(engine, &made, sizeof(made));
}

/* Keeps a grid-template-areas value in the engine's arena (one copy of each distinct value); NULL when there is no memory. */
static const struct css_grid_areas *
cascade_keep_areas(
	struct css_engine *engine,
	const struct css_grid_areas *areas)
{
	const struct css_grid_areas *const *kept;
	const struct css_grid_areas *result;
	struct css_grid_areas *copy;
	size_t index;
	int error;

	/* The list of kept areas is shared by the lanes of the engine: the lookup and the insert are one turn. */
	cascade_lock_enter(engine);
	result = NULL;

	/* A copy kept before with the same cells. */
	for (index = 0; index < engine->home->kept_areas.count; index++) {
		kept = wb_vector_at(&engine->home->kept_areas, index);
		if (memcmp(*kept, areas, sizeof(*areas)) == 0) {
			result = *kept;
			goto done;
		}
	}

	/* A new copy. */
	copy = cascade_arena_take(engine, sizeof(*copy));
	if (copy == NULL)
		goto done;
	memcpy(copy, areas, sizeof(*copy));
	error = wb_vector_push(&engine->home->kept_areas, &copy);
	if (error != 0)
		goto done;

	/* Succeeded: the areas live as long as the engine. */
	result = copy;

done:
	cascade_lock_leave(engine);

	/* The areas (NULL for no memory). */
	return result;
}

/*
 * Converts a declared box-shadow list into the style's shadows in pixels;
 * a percentage, which a shadow's length cannot be, is zero.
 */
static void
cascade_shadows(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_value *value)
{
	const struct css_declared_shadow *declared;
	const struct css_shadow *items;
	struct css_shadow built[CSS_SHADOWS];
	struct css_shadow *shadow;
	struct css_length length;
	float lengths[4];
	size_t index;
	size_t part;
	int count;
	int error;

	/* The shadows are built zeroed, and become the engine's shared value when they are done. */
	memset(built, 0, sizeof(built));
	count = 0;

	/* Each shadow's lengths in pixels, its color and whether it is inset (anything but a list is no shadow). */
	for (index = 0; value->kind == CSS_VALUE_SHADOWS && value->shadows != NULL && index < value->shadows->count && index < CSS_SHADOWS; index++) {
		declared = &value->shadows->shadows[index];
		for (part = 0; part < 4U; part++) {
			length = cascade_length_unheld(engine, &declared->lengths[part], style->font_size);
			lengths[part] = 0;
			if (length.unit == CSS_UNIT_PX)
				lengths[part] = length.value;
		}

		/* The shadow. */
		shadow = &built[index];
		shadow->x = lengths[0];
		shadow->y = lengths[1];
		shadow->blur = lengths[2];
		shadow->spread = lengths[3];
		shadow->color = declared->color;
		shadow->inset = declared->inset;
		count++;
	}

	/* With no memory for the shared value the style keeps what it had. */
	error = cascade_intern_shadows(engine, built, count, &items);
	if (error != 0)
		return;
	style->shadows = items;
	style->shadow_count = count;
}

/* Computes backdrop-filter: the functions with blur in pixels, hue-rotate in degrees and the others as numbers (at most one for the four that saturate). */
static void
cascade_filters(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_value *value,
	const struct css_filter **filters,
	int *count)
{
	const struct css_declared_filter *declared;
	const struct css_filter *items;
	struct css_filter built[CSS_FILTERS];
	struct css_length length;
	size_t index;
	int made;
	int error;

	/* The functions are built zeroed, and become the engine's shared value when they are done. */
	memset(built, 0, sizeof(built));
	made = 0;

	/* Anything but a list is no filter. */
	for (index = 0; value->kind == CSS_VALUE_FILTERS && value->filters != NULL && index < value->filters->count && index < CSS_FILTERS; index++) {
		declared = &value->filters->filters[index];
		built[index].kind = declared->kind;
		built[index].amount = declared->amount.number;
		built[index].dx = 0.0f;
		built[index].dy = 0.0f;
		built[index].blur = 0.0f;
		built[index].color = 0;
		built[index].url = declared->url;
		if (declared->kind == CSS_FILTER_DROP_SHADOW) {
			length = cascade_length_unheld(engine, &declared->shadow.lengths[0], style->font_size);
			built[index].dx = length.unit == CSS_UNIT_PX ? length.value : 0.0f;
			length = cascade_length_unheld(engine, &declared->shadow.lengths[1], style->font_size);
			built[index].dy = length.unit == CSS_UNIT_PX ? length.value : 0.0f;
			length = cascade_length_unheld(engine, &declared->shadow.lengths[2], style->font_size);
			built[index].blur = length.unit == CSS_UNIT_PX ? length.value : 0.0f;
			built[index].color = declared->shadow.color;
		}
		if (declared->kind == CSS_FILTER_BLUR) {
			length = cascade_length(engine, &declared->amount, style->font_size);
			built[index].amount = length.unit == CSS_UNIT_PX ? length.value : 0.0f;
		}
		made++;
	}

	/* With no memory for the shared value the style keeps what it had. */
	error = cascade_intern_filters(engine, built, made, &items);
	if (error != 0)
		return;
	*filters = items;
	*count = made;
}

/* Converts a declared text-shadow list into the style's shadows in pixels (the first CSS_SHADOWS of them; anything but a list is none). */
static void
cascade_text_shadow(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_value *value)
{
	const struct css_declared_shadow *declared;
	struct css_shadow *shadow;
	struct css_length length;
	size_t index;

	memset(style->text_shadows, 0, sizeof(style->text_shadows));
	style->text_shadow_count = 0;
	for (index = 0; value->kind == CSS_VALUE_SHADOWS && value->shadows != NULL && index < value->shadows->count && index < CSS_SHADOWS; index++) {
		declared = &value->shadows->shadows[index];
		shadow = &style->text_shadows[index];
		length = cascade_length_unheld(engine, &declared->lengths[0], style->font_size);
		shadow->x = length.unit == CSS_UNIT_PX ? length.value : 0.0f;
		length = cascade_length_unheld(engine, &declared->lengths[1], style->font_size);
		shadow->y = length.unit == CSS_UNIT_PX ? length.value : 0.0f;
		length = cascade_length_unheld(engine, &declared->lengths[2], style->font_size);
		shadow->blur = length.unit == CSS_UNIT_PX ? length.value : 0.0f;
		shadow->color = declared->color;
		style->text_shadow_count++;
	}
}

/* Clamps an absolute computed flex basis without losing percentage dependence. */
static struct css_length
cascade_flex_basis(
	struct css_engine *engine,
	const struct css_value *value,
	float font_size)
{
	struct css_length basis;

	/* Resolves absolute units while retaining the calc percentage type. */
	basis = cascade_length_on(engine, value, font_size, CASCADE_BASIS_LAYOUT_NONNEGATIVE);

	/* Absolute math results obey the nonnegative computed range. */
	if (basis.unit == CSS_UNIT_PX) {
		/* An absolute negative cannot be represented by this property. */
		if (basis.value < 0)
			basis.value = 0;
	}

	/* A pure percentage can be range-clamped without resolving its basis. */
	if (basis.unit == CSS_UNIT_PERCENT && basis.offset == 0) {
		/* No pixel term remains that could offset the negative percentage. */
		if (basis.value < 0)
			basis.value = 0;
	}

	/* Succeeded: mixed expressions defer their range check until use. */
	return basis;
}

/* Reports the length of zero pixels. */
static struct css_length
cascade_zero_length(void)
{
	struct css_length length;

	length.value = 0;
	length.unit = CSS_UNIT_PX;
	length.offset = 0;
	return length;
}

/*
 * Holds a computed length of a property that cannot be negative (a calculation can make one so) at zero: pixels at
 * once; a percentage with pixels keeps its sign until the layout measures it.
 */
static struct css_length
cascade_nonnegative(
	struct css_length length)
{
	/* A kept calculation of such a property was kept as one that is not negative (CASCADE_BASIS_LAYOUT_NONNEGATIVE). */
	if (length.unit == CSS_UNIT_CALC)
		return length;

	if (length.unit == CSS_UNIT_PX && length.value < 0.0f)
		length.value = 0.0f;
	return length;
}

/* Converts a declared length to a computed one: pixels, a percentage or a keyword. */
static struct css_length
cascade_length(
	struct css_engine *engine,
	const struct css_value *value,
	float font_size)
{
	/* The percentages are the layout's: min(), max() and clamp() cannot measure them here. */
	return cascade_length_on(engine, value, font_size, -1.0f);
}

/*
 * Converts a declared length to a computed one, as cascade_length does, for a property whose percentages are of
 * basis (pixels), which min(), max() and clamp() in a calculation measure them against.
 */
static struct css_length
cascade_length_on(
	struct css_engine *engine,
	const struct css_value *value,
	float font_size,
	float basis)
{
	return cascade_length_limit(cascade_length_resolve(engine, value, font_size, basis));
}

/*
 * Converts a declared length to a computed one, as cascade_length does, without holding pixels to the range of a
 * length: other browsers keep a shadow's, a depth's and a few other plain numbers as they are.
 */
static struct css_length
cascade_length_unheld(
	struct css_engine *engine,
	const struct css_value *value,
	float font_size)
{
	return cascade_length_resolve(engine, value, font_size, -1.0f);
}

/* Holds a computed length in pixels to the range of a length (a percentage, and pixels with one, are the layout's). */
static struct css_length
cascade_length_limit(
	struct css_length length)
{
	if (length.unit != CSS_UNIT_PX)
		return length;
	if (length.value > CASCADE_LENGTH_MAX)
		length.value = CASCADE_LENGTH_MAX;
	else if (length.value < -CASCADE_LENGTH_MAX)
		length.value = -CASCADE_LENGTH_MAX;
	return length;
}

/* Converts a declared length to pixels, a percentage or a keyword, at any size. */
static struct css_length
cascade_length_resolve(
	struct css_engine *engine,
	const struct css_value *value,
	float font_size,
	float basis)
{
	struct css_length length;
	float container_width;
	float container_height;
	uint32_t entry;

	/* Keywords keep their unit. */
	length.value = 0;
	length.unit = CSS_UNIT_PX;
	length.offset = 0;
	if (value->kind == CSS_VALUE_KEYWORD) {
		length.unit = value->keyword;
		return length;
	}

	/* A calculation. */
	if (value->unit == CSS_DUNIT_CALC && value->calc != NULL) {
		/* One with a percentage the layout measures is kept for it; when the table cannot, the approximation below stands. */
		if ((basis == CASCADE_BASIS_LAYOUT || basis == CASCADE_BASIS_LAYOUT_NONNEGATIVE) && cascade_calc_layout_percent(value->calc)) {
			entry = cascade_calc_keep(engine, value->calc, font_size, basis == CASCADE_BASIS_LAYOUT_NONNEGATIVE);
			if (entry != 0)
				return cascade_kept_length(entry);
		}

		length = cascade_calc_top(engine, value->calc, font_size, basis);
		return length;
	}

	/* Each unit's size in pixels. */
	switch (value->unit) {
	case CSS_DUNIT_PX:
		length.value = value->number * engine->work.zoom_eff;
		break;
	case CSS_DUNIT_EM:
		length.value = value->number * font_size;
		break;
	case CSS_DUNIT_REM:
		length.value = value->number * engine->root_font_size / engine->root_zoom * engine->work.zoom_eff;
		break;
	case CSS_DUNIT_EX:
		length.value = value->number * font_size * 0.5f;
		break;
	case CSS_DUNIT_LH:
		length.value = value->number * engine->work.line_px;
		break;
	case CSS_DUNIT_RLH:
		length.value = value->number * engine->root_line_px / engine->root_zoom * engine->work.zoom_eff;
		break;
	case CSS_DUNIT_PERCENT:
		length.value = value->number;
		length.unit = CSS_UNIT_PERCENT;
		break;
	case CSS_DUNIT_PT:
		length.value = value->number * 96.0f / 72.0f * engine->work.zoom_eff;
		break;
	case CSS_DUNIT_PC:
		length.value = value->number * 16.0f * engine->work.zoom_eff;
		break;
	case CSS_DUNIT_IN:
		length.value = value->number * 96.0f * engine->work.zoom_eff;
		break;
	case CSS_DUNIT_CM:
		length.value = value->number * 96.0f / 2.54f * engine->work.zoom_eff;
		break;
	case CSS_DUNIT_MM:
		length.value = value->number * 96.0f / 25.4f * engine->work.zoom_eff;
		break;
	case CSS_DUNIT_Q:
		length.value = value->number * 96.0f / 101.6f * engine->work.zoom_eff;
		break;
	case CSS_DUNIT_VW:
		length.value = value->number * engine->viewport_width / 100.0f * engine->work.zoom_eff;
		break;
	case CSS_DUNIT_CQW:
		cascade_container(engine, &container_width, &container_height);
		length.value = value->number * container_width / 100.0f;
		break;
	case CSS_DUNIT_CQH:
		cascade_container(engine, &container_width, &container_height);
		length.value = value->number * container_height / 100.0f;
		break;
	case CSS_DUNIT_VH:
		length.value = value->number * engine->viewport_height / 100.0f * engine->work.zoom_eff;
		break;
	case CSS_DUNIT_VI:
		length.value = value->number * (engine->root_vertical ? engine->viewport_height : engine->viewport_width) / 100.0f * engine->work.zoom_eff;
		break;
	case CSS_DUNIT_VB:
		length.value = value->number * (engine->root_vertical ? engine->viewport_width : engine->viewport_height) / 100.0f * engine->work.zoom_eff;
		break;
	case CSS_DUNIT_VMIN:
		length.value = value->number * engine->viewport_width / 100.0f * engine->work.zoom_eff;
		if (engine->viewport_height < engine->viewport_width)
			length.value = value->number * engine->viewport_height / 100.0f * engine->work.zoom_eff;
		break;
	case CSS_DUNIT_VMAX:
		length.value = value->number * engine->viewport_width / 100.0f * engine->work.zoom_eff;
		if (engine->viewport_height > engine->viewport_width)
			length.value = value->number * engine->viewport_height / 100.0f * engine->work.zoom_eff;
		break;
	default:
		break;
	}

	/* Reports the computed length. */
	return length;
}

/* Computes transform: the functions with their lengths in pixels (a percentage stays one), as the engine's shared value. */
static void
cascade_transforms(
	struct css_engine *engine,
	struct css_style *style,
	const struct css_value *value)
{
	const struct css_declared_transform *declared;
	struct css_transform_op built[CSS_TRANSFORMS];
	const struct css_transform_op *items;
	struct css_length length;
	size_t index;
	int made;
	int error;

	/* The functions are built zeroed, and become the engine's shared value when they are done. */
	memset(built, 0, sizeof(built));
	made = 0;
	for (index = 0; value->kind == CSS_VALUE_TRANSFORMS && value->transforms != NULL && index < value->transforms->count &&
	    index < CSS_TRANSFORMS; index++) {
		declared = &value->transforms->ops[index];
		built[index].kind = declared->kind;
		memcpy(built[index].number, declared->number, sizeof(built[index].number));
		memcpy(built[index].depth, declared->depth, sizeof(built[index].depth));
		switch (declared->kind) {
		case CSS_TRANSFORM_TRANSLATE:
			built[index].length[0] = cascade_length(engine, &declared->length[0], style->font_size);
			built[index].length[1] = cascade_length(engine, &declared->length[1], style->font_size);
			length = cascade_length_unheld(engine, &declared->length[2], style->font_size);
			built[index].number[0] = length.unit == CSS_UNIT_PX ? length.value : 0.0f;
			break;
		case CSS_TRANSFORM_PERSPECTIVE:
			built[index].number[0] = 0.0f;
			if (declared->length[0].kind != CSS_VALUE_KEYWORD) {
				/* A distance below one pixel (zero, or a negative calculation) is one pixel. */
				length = cascade_length_unheld(engine, &declared->length[0], style->font_size);
				built[index].number[0] = length.unit == CSS_UNIT_PX ? fmaxf(length.value, 1.0f) : 1.0f;
			}
			break;
		case CSS_TRANSFORM_MATRIX:
			/* The moves are zoomed as lengths, and the perspective that divides by depth the other way. */
			built[index].number[4] *= engine->work.zoom_eff;
			built[index].number[5] *= engine->work.zoom_eff;
			built[index].depth[8] *= engine->work.zoom_eff;
			built[index].depth[1] /= engine->work.zoom_eff;
			built[index].depth[3] /= engine->work.zoom_eff;
			built[index].depth[7] /= engine->work.zoom_eff;
			break;
		default:
			break;
		}
		made++;
	}

	/* With no memory for the shared value the style keeps what it had. */
	error = cascade_intern_transforms(engine, built, made, &items);
	if (error != 0)
		return;
	style->transform_ops = items;
	style->transform_op_count = made;
}

/* Computes a font size from its declared value and the parent's size. */
static float
cascade_font_size(
	struct css_engine *engine,
	const struct css_value *value,
	float parent_size)
{
	struct css_length length;
	float size;

	/* em and percentages measure the parent's size. */
	if (value->kind == CSS_VALUE_LENGTH && value->unit == CSS_DUNIT_PERCENT)
		return parent_size * value->number / 100.0f * engine->work.zoom_rel;

	/* So do a calculation's. */
	if (value->kind == CSS_VALUE_LENGTH && value->unit == CSS_DUNIT_CALC && value->calc != NULL) {
		length = cascade_calc_top(engine, value->calc, parent_size * engine->work.zoom_rel, parent_size * engine->work.zoom_rel);
		if (length.unit != CSS_UNIT_PERCENT)
			return length.value < 0.0f ? 0.0f : length.value;

		/* The percentage of a great parent size may overflow: it is held finite as the calculation is. */
		size = cascade_calc_term(length.value, parent_size * engine->work.zoom_rel / 100.0f) + length.offset;
		if (isnan(size))
			return 0;
		if (isinf(size))
			return size < 0 ? 0.0f : FLT_MAX;
		return size < 0.0f ? 0.0f : size;
	}

	/* A keyword is its size at the default size. */
	if (value->kind == CSS_VALUE_LENGTH && value->unit == CSS_DUNIT_FONT_KEYWORD)
		return value->number * engine->work.zoom_eff;

	/* Resolves every other length and accepts only a pixel result (an em is the parent's size in the element's zoom). */
	length = cascade_length(engine, value, parent_size * engine->work.zoom_rel);
	if (length.unit != CSS_UNIT_PX)
		return parent_size;

	/* Reports the size in pixels. */
	return length.value;
}

/* Holds a font size, in pixels in a zoom, from zero to the largest one (one that is not a number is zero). */
static float
cascade_font_size_limit(
	float size,
	float zoom)
{
	if (isnan(size) || size < 0.0f)
		return 0.0f;
	if (size > CASCADE_FONT_SIZE_MAX * zoom)
		return CASCADE_FONT_SIZE_MAX * zoom;
	return size;
}

/*
 * Computes the root's font size: its rem and rlh are those of the initial font, not the root's own size (which they would
 * otherwise compound with each time the root is computed again).
 */
static float
cascade_root_font_size(
	struct css_engine *engine,
	const struct css_value *value)
{
	float root_font_size;
	float root_zoom;
	float root_line_px;
	float size;

	/* The initial font, at the base zoom, stands in for the root's while the size is computed. */
	root_font_size = engine->root_font_size;
	root_zoom = engine->root_zoom;
	root_line_px = engine->root_line_px;
	engine->root_font_size = CASCADE_DEFAULT_FONT_SIZE * engine->base_zoom;
	engine->root_zoom = engine->base_zoom;
	engine->root_line_px = CASCADE_DEFAULT_FONT_SIZE * 1.2f * engine->base_zoom;
	size = cascade_font_size(engine, value, CASCADE_DEFAULT_FONT_SIZE * engine->base_zoom);
	engine->root_font_size = root_font_size;
	engine->root_zoom = root_zoom;
	engine->root_line_px = root_line_px;
	return size;
}

/*
 * Records a font-family list: the names, and the generic family whose face
 * the system draws the list with (the initial one, not the parent's, for a
 * list that names no family the system has).
 */
static void
cascade_families(
	struct css_style *style,
	const struct css_value *value)
{
	int index;

	style->family_count = value->family_count;
	style->family_generics = value->family_generics;
	style->generic_family = value->family_face;
	for (index = 0; index < value->family_count; index++)
		style->families[index] = value->families[index];
}

/* Tells whether a declared font size keeps a size on the keyword scale. */
static int
cascade_font_size_keyword(
	const struct css_value *value,
	int parent_keyword)
{
	/* A keyword is on the scale by definition. */
	if (value->kind == CSS_VALUE_LENGTH && value->unit == CSS_DUNIT_FONT_KEYWORD)
		return 1;

	/* An em or a percentage keeps the parent's scale. */
	if (value->kind == CSS_VALUE_LENGTH && value->unit == CSS_DUNIT_EM)
		return parent_keyword;
	if (value->kind == CSS_VALUE_LENGTH && value->unit == CSS_DUNIT_PERCENT)
		return parent_keyword;

	/* Any other length is absolute. */
	return 0;
}

/*
 * Sets font-style: its form, and an oblique angle held from -90deg to 90deg and cut toward zero to a quarter of a
 * degree, as Chromium keeps it.  An angle that comes to zero (or is not a number) is normal.
 */
static void
cascade_font_style(
	struct css_style *style,
	const struct css_value *value)
{
	float degrees;

	style->font_style = value->keyword;
	style->font_oblique = 0.0f;
	if (value->keyword == CSS_FONT_STYLE_OBLIQUE_ANGLE) {
		degrees = isnan(value->number) ? 0.0f : value->number;
		if (degrees < -90.0f)
			degrees = -90.0f;
		if (degrees > 90.0f)
			degrees = 90.0f;
		degrees = truncf(degrees * 4.0f) / 4.0f;
		if (degrees == 0.0f)
			style->font_style = CSS_FONT_STYLE_NORMAL;
		else
			style->font_oblique = degrees;
	}
	style->font_italic = style->font_style == CSS_FONT_STYLE_ITALIC || style->font_style == CSS_FONT_STYLE_OBLIQUE ||
	    (style->font_style == CSS_FONT_STYLE_OBLIQUE_ANGLE && style->font_oblique > 0.0f);
}

/* The weight bolder or lighter makes of the parent's weight, by the table of CSS Fonts. */
static float
cascade_relative_weight(
	float parent,
	int bolder)
{
	/* Bolder: 400 below 350, 700 below 550, 900 below 900, and a weight of 900 or more stays. */
	if (bolder) {
		if (parent < 350.0f)
			return 400.0f;
		if (parent < 550.0f)
			return 700.0f;
		if (parent < 900.0f)
			return 900.0f;
		return parent;
	}

	/* Lighter: a weight below 100 stays, 100 below 550, 400 below 750, and 700 from there. */
	if (parent < 100.0f)
		return parent;
	if (parent < 550.0f)
		return 100.0f;
	if (parent < 750.0f)
		return 400.0f;
	return 700.0f;
}

/* Tells whether a style's font family is the monospace family and nothing else. */
static int
cascade_monospace_only(
	const struct css_style *style)
{
	int monospace;

	/* Only a list of one generic family can be monospace alone (a quoted name is not one). */
	if (style->family_count != 1 || (style->family_generics & 1U) == 0)
		return 0;

	/* That name must be the generic monospace. */
	monospace = cascade_generic_is(style->families[0], "monospace");
	if (!monospace)
		return 0;

	/* The family is monospace alone. */
	return 1;
}

/* Tells whether a family name is a generic family's keyword (lowercase ASCII), which matches in any ASCII case. */
static int
cascade_generic_is(
	const struct vm_string *family,
	const char *generic)
{
	uint16_t unit;
	size_t length;
	size_t index;

	/* The lengths must agree. */
	length = strlen(generic);
	if (family->length != length)
		return 0;

	/* Each unit, an ASCII capital read as its small letter. */
	for (index = 0; index < length; index++) {
		unit = vm_string_at(family, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + 0x20U);
		if (unit != (unsigned char)generic[index])
			return 0;
	}

	/* Every unit agrees. */
	return 1;
}

/* Finds the generic family's keyword a font-family name is, which matches in any ASCII case: the keyword in small letters, or NULL. */
const char *
css_family_generic(
	const struct vm_string *family)
{
	static const char *const generics[] = { "serif", "sans-serif", "monospace", "cursive", "fantasy", "system-ui" };
	size_t index;

	for (index = 0; index < sizeof(generics) / sizeof(generics[0]); index++) {
		if (cascade_generic_is(family, generics[index]))
			return generics[index];
	}
	return NULL;
}

/*
 * Tells which generic family's face (css_generic_family) the system draws a
 * family name with, or -1 for a name it has no face for.  Besides the generic
 * families, these are the common fonts of the other systems and the free fonts
 * made to their widths, which Chromium draws with one another too.
 */
int
css_family_face(
	const uint16_t *units,
	size_t length)
{
	static const struct {
		const char *name;
		int family;
	} faces[] = {
		{ "sans-serif", CSS_FAMILY_SANS_SERIF },
		{ "monospace", CSS_FAMILY_MONOSPACE },
		{ "serif", CSS_FAMILY_SERIF },
		{ "system-ui", CSS_FAMILY_SANS_SERIF },
		{ "cursive", CSS_FAMILY_SANS_SERIF },
		{ "fantasy", CSS_FAMILY_SANS_SERIF },
		{ "arial", CSS_FAMILY_SANS_SERIF },
		{ "helvetica", CSS_FAMILY_SANS_SERIF },
		{ "arimo", CSS_FAMILY_SANS_SERIF },
		{ "liberation sans", CSS_FAMILY_SANS_SERIF },
		{ "times", CSS_FAMILY_SERIF },
		{ "times new roman", CSS_FAMILY_SERIF },
		{ "tinos", CSS_FAMILY_SERIF },
		{ "liberation serif", CSS_FAMILY_SERIF },
		{ "courier", CSS_FAMILY_MONOSPACE },
		{ "courier new", CSS_FAMILY_MONOSPACE },
		{ "cousine", CSS_FAMILY_MONOSPACE },
		{ "liberation mono", CSS_FAMILY_MONOSPACE }
	};
	size_t index;

	/* The name, in any ASCII case. */
	for (index = 0; index < sizeof(faces) / sizeof(faces[0]); index++) {
		if (css_units_equal_ascii(units, length, faces[index].name))
			return faces[index].family;
	}

	/* No face goes by the name. */
	return -1;
}

/*
 * Rescales a font size on the keyword scale when the family becomes, or
 * stops being, the monospace family alone.
 *
 * Chromium's default monospace size is 13 pixels against 16 for the other
 * families, and a size that follows the keywords follows that default: a
 * keyword declared here was sized for the other families, and an inherited
 * or relative size for the parent's family.
 */
static void
cascade_monospace_size(
	struct css_style *style,
	const struct css_style *parent,
	const struct css_declaration *font_size)
{
	int reference_monospace;
	int monospace;

	/* An absolute size is not rescaled. */
	if (!style->font_size_keyword)
		return;

	/* The family the size was measured for: the parent's, or the others' for a keyword (or initial, which is medium) declared here. */
	reference_monospace = 0;
	if (parent != NULL)
		reference_monospace = cascade_monospace_only(parent);
	if (font_size != NULL &&
	    font_size->value.kind == CSS_VALUE_LENGTH &&
	    font_size->value.unit == CSS_DUNIT_FONT_KEYWORD)
		reference_monospace = 0;
	if (font_size != NULL && font_size->value.kind == CSS_VALUE_INITIAL)
		reference_monospace = 0;

	/* Nothing changes while the family stays on the same side. */
	monospace = cascade_monospace_only(style);
	if (monospace == reference_monospace)
		return;

	/* Scales the size by the ratio of the two defaults. */
	if (monospace) {
		style->font_size = style->font_size * CASCADE_MONOSPACE_FONT_SIZE / CASCADE_DEFAULT_FONT_SIZE;
	} else {
		style->font_size = style->font_size * CASCADE_DEFAULT_FONT_SIZE / CASCADE_MONOSPACE_FONT_SIZE;
	}
	style->font_size = cascade_font_size_limit(style->font_size, style->zoom_eff);
}

/* Tells whether an identifier token has an attribute name's text, ASCII letters folded to lower case. */
static int
cascade_name_same(
	const struct css_token *token,
	const struct vm_string *name)
{
	size_t index;
	uint16_t left;
	uint16_t right;

	/* The same length. */
	if (token->length != name->length)
		return 0;

	/* Each character. */
	for (index = 0; index < token->length; index++) {
		left = token->text[index];
		right = vm_string_at(name, index);
		if (left >= 'A' && left <= 'Z')
			left = (uint16_t)(left - 'A' + 'a');
		if (right >= 'A' && right <= 'Z')
			right = (uint16_t)(right - 'A' + 'a');
		if (left != right)
			return 0;
	}
	return 1;
}

/* Frees a table of styles moved aside and the copies in it. */
static void
cascade_table_free(
	struct cascade_cached *table,
	size_t capacity)
{
	size_t index;

	for (index = 0; index < capacity; index++) {
		if (table[index].style != NULL)
			wb_stats_memory_add(WB_MEMORY_STYLE, -(int64_t)sizeof(struct css_style));
		free(table[index].style);
	}
	free(table);
}

/* Finds an element's entry in a table of styles (NULL for none). */
static struct cascade_cached *
cascade_table_find(
	struct cascade_cached *table,
	size_t capacity,
	const struct dom_element *element)
{
	size_t index;

	if (table == NULL || capacity == 0)
		return NULL;
	index = cascade_style_home_in(capacity, element);
	while (table[index].element != NULL) {
		if (table[index].element == element)
			return &table[index];
		index = (index + 1U) & (capacity - 1U);
	}
	return NULL;
}

/* Gives the style an element had at the last layout, of the ones moved aside or kept by the previous engine (the oldest first). */
static const struct css_style *
cascade_style_before(
	struct css_engine *engine,
	const struct dom_element *element)
{
	struct cascade_cached *found[3];
	const struct css_style *result;
	size_t index;

	/* The oldest table first. */
	found[0] = NULL;
	found[1] = NULL;
	if (engine->previous != NULL) {
		found[0] = cascade_table_find(engine->previous->before_table, engine->previous->before_capacity, element);
		found[1] = cascade_table_find(engine->previous->style_table, engine->previous->style_capacity, element);
	}
	found[2] = cascade_table_find(engine->before_table, engine->before_capacity, element);

	/* The first style kept after the element last left the document (a mark of that clears what came before it). */
	result = NULL;
	for (index = 0; index < 3U; index++) {
		if (found[index] == NULL)
			continue;
		if (found[index]->stale == CASCADE_BEFORE_GONE)
			result = NULL;
		else if (result == NULL)
			result = found[index]->style;
	}
	return result;
}

/* Marks an element that left the document as having no style to change from. */
static void
cascade_before_drop(
	struct css_engine *engine,
	const struct dom_element *element)
{
	struct cascade_cached *found;

	found = cascade_table_find(engine->before_table, engine->before_capacity, element);
	if (found != NULL)
		found->stale = CASCADE_BEFORE_GONE;
	if (engine->previous == NULL)
		return;
	found = cascade_table_find(engine->previous->before_table, engine->previous->before_capacity, element);
	if (found != NULL)
		found->stale = CASCADE_BEFORE_GONE;
	found = cascade_table_find(engine->previous->style_table, engine->previous->style_capacity, element);
	if (found != NULL)
		found->stale = CASCADE_BEFORE_GONE;
}

/* Marks every element the tables of styles to change from hold as having none (a tree too deep to search left the document). */
static void
cascade_before_drop_all(
	struct css_engine *engine)
{
	struct cascade_cached *tables[3];
	size_t capacities[3];
	size_t table;
	size_t index;

	tables[0] = engine->before_table;
	capacities[0] = engine->before_capacity;
	tables[1] = NULL;
	capacities[1] = 0;
	tables[2] = NULL;
	capacities[2] = 0;
	if (engine->previous != NULL) {
		tables[1] = engine->previous->before_table;
		capacities[1] = engine->previous->before_capacity;
		tables[2] = engine->previous->style_table;
		capacities[2] = engine->previous->style_capacity;
	}
	for (table = 0; table < 3U; table++) {
		if (tables[table] == NULL)
			continue;
		for (index = 0; index < capacities[table]; index++) {
			if (tables[table][index].element != NULL)
				tables[table][index].stale = CASCADE_BEFORE_GONE;
		}
	}
}

/*
 * Retires the kept styles of the elements that inherit from an element (its children, its shadow tree's, and the nodes a slot was
 * given): of all of them, or (takers) of those that took a value only an explicit inherit passes on.
 */
static void
cascade_children_retire(
	struct css_engine *engine,
	struct dom_element *element,
	int ticked,
	int takers)
{
	struct dom_element *host;
	int is_slot;

	/* Nothing is kept: nothing is stale. */
	if (engine->style_count == 0)
		return;

	/* Retires what the element's own children kept, then what the children of its shadow tree did, which inherit from the host. */
	cascade_siblings_retire(engine, &element->node, ticked, takers);
	if (element->shadow_root != NULL)
		cascade_siblings_retire(engine, element->shadow_root, ticked, takers);

	/* A slot: the host's children are the nodes it may have been given, which inherit from it. */
	is_slot = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_SLOT);
	if (!is_slot)
		return;
	host = dom_shadow_host(dom_tree_root(&element->node));
	if (host != NULL)
		cascade_siblings_retire(engine, &host->node, ticked, takers);
}

/* Retires the kept styles of the children of a node (cascade_children_retire). */
static void
cascade_siblings_retire(
	struct css_engine *engine,
	struct dom_node *parent,
	int ticked,
	int takers)
{
	const struct cascade_cached *slot;
	struct dom_node *child;

	/* All of them: their marks are set at once (where they go is looked up once). */
	if (!takers && engine->marks)
		dom_changes_mark_restyle_children(parent);
	for (child = parent->first_child; child != NULL; child = child->next) {
		/* Only an element has a style of its own. */
		if (child->type != DOM_ELEMENT)
			continue;

		/* Of the takers alone: one that took nothing keeps its style; one with no entry is marked, to be computed. */
		if (takers) {
			slot = cascade_style_slot(engine, (struct dom_element *)child);
			if (slot->element != NULL && !slot->takes)
				continue;
			if (engine->marks)
				dom_changes_mark_restyle(child);
		}
		cascade_style_stale(engine, (struct dom_element *)child, ticked);
	}
}

/*
 * Tells whether two styles of an element pass the same values on to its children: they differ only in properties that are not
 * inherited and that no part of the cascade of a child reads of its parent but an explicit inherit (which that child's record
 * tells of: css_cascade_record).  A field not named here counts as one that is passed on.
 */
static int
cascade_style_passes_same(
	const struct css_style *kept,
	const struct css_style *style)
{
	struct css_style mixed;

	/* The new style with the kept one's values of those properties is the kept one. */
	memcpy(&mixed, style, sizeof(mixed));

	/* The box. */
	mixed.position = kept->position;
	mixed.overflow_x = kept->overflow_x;
	mixed.overflow_y = kept->overflow_y;
	mixed.clip_margin = kept->clip_margin;
	mixed.clip_margin_box = kept->clip_margin_box;
	mixed.width = kept->width;
	mixed.height = kept->height;
	mixed.min_width = kept->min_width;
	mixed.max_width = kept->max_width;
	mixed.min_height = kept->min_height;
	mixed.max_height = kept->max_height;
	memcpy(mixed.margin, kept->margin, sizeof(mixed.margin));
	memcpy(mixed.padding, kept->padding, sizeof(mixed.padding));
	memcpy(mixed.offset, kept->offset, sizeof(mixed.offset));
	mixed.z_index = kept->z_index;
	mixed.z_index_auto = kept->z_index_auto;

	/* The border, the outline and the corners. */
	memcpy(mixed.border_width, kept->border_width, sizeof(mixed.border_width));
	memcpy(mixed.border_width_cascaded, kept->border_width_cascaded, sizeof(mixed.border_width_cascaded));
	memcpy(mixed.border_style, kept->border_style, sizeof(mixed.border_style));
	memcpy(mixed.border_color, kept->border_color, sizeof(mixed.border_color));
	memcpy(mixed.radius, kept->radius, sizeof(mixed.radius));
	mixed.outline_width = kept->outline_width;
	mixed.outline_width_cascaded = kept->outline_width_cascaded;
	mixed.outline_style = kept->outline_style;
	mixed.outline_color = kept->outline_color;
	mixed.outline_offset = kept->outline_offset;
	mixed.outline_style_declared = kept->outline_style_declared;
	mixed.column_rule_color = kept->column_rule_color;

	/* The background, and which colors were currentcolor. */
	mixed.background_color = kept->background_color;
	mixed.background_image = kept->background_image;
	mixed.background_density = kept->background_density;
	mixed.background_gradient = kept->background_gradient;
	mixed.background_repeat = kept->background_repeat;
	memcpy(mixed.background_position, kept->background_position, sizeof(mixed.background_position));
	mixed.background_size_keyword = kept->background_size_keyword;
	memcpy(mixed.background_size, kept->background_size, sizeof(mixed.background_size));
	mixed.background_more = kept->background_more;
	mixed.current_colors = kept->current_colors;
	mixed.current_shadows = kept->current_shadows;
	mixed.current_filters = kept->current_filters;
	mixed.current_backdrops = kept->current_backdrops;

	/* The effects. */
	mixed.opacity = kept->opacity;
	mixed.shadows = kept->shadows;
	mixed.shadow_count = kept->shadow_count;
	mixed.filters = kept->filters;
	mixed.filter_count = kept->filter_count;
	mixed.backdrop_filters = kept->backdrop_filters;
	mixed.backdrop_filter_count = kept->backdrop_filter_count;
	mixed.clip_shape = kept->clip_shape;
	mixed.will_change_contains = kept->will_change_contains;
	mixed.will_change_names = kept->will_change_names;

	/* The transform. */
	mixed.transform_ops = kept->transform_ops;
	mixed.transform_op_count = kept->transform_op_count;
	memcpy(mixed.transform_origin, kept->transform_origin, sizeof(mixed.transform_origin));
	mixed.transform_origin_z = kept->transform_origin_z;
	mixed.transform_set = kept->transform_set;
	memcpy(mixed.translate_own, kept->translate_own, sizeof(mixed.translate_own));
	mixed.translate_own_z = kept->translate_own_z;
	memcpy(mixed.rotate_own, kept->rotate_own, sizeof(mixed.rotate_own));
	memcpy(mixed.scale_own, kept->scale_own, sizeof(mixed.scale_own));
	mixed.transform_own = kept->transform_own;

	/* The transitions and the animation (what they show is in the values above). */
	mixed.transition_property = kept->transition_property;
	mixed.transition_duration = kept->transition_duration;
	mixed.transition_delay = kept->transition_delay;
	mixed.transition_timing = kept->transition_timing;
	mixed.transition_behavior = kept->transition_behavior;
	mixed.animation_name = kept->animation_name;
	mixed.animation_duration = kept->animation_duration;
	mixed.animation_delay = kept->animation_delay;
	mixed.animation_paused = kept->animation_paused;
	mixed.animation_timing = kept->animation_timing;
	mixed.animation_iterations = kept->animation_iterations;
	mixed.animation_direction = kept->animation_direction;
	mixed.animation_fill_mode = kept->animation_fill_mode;
	memcpy(mixed.animation_held, kept->animation_held, sizeof(mixed.animation_held));
	return memcmp(&mixed, kept, sizeof(mixed)) == 0;
}

/*
 * Tells whether two styles of an element pass the same values on to its pseudo-elements but for the color, and those that make a
 * box of it are at most its ::before and ::after: the page finds the boxes of those two under the element's and gives them the
 * color (page_paint_patch_pseudos).  An element of display: contents has no box to find them under.
 */
static int
cascade_style_passes_color(
	const struct css_style *kept,
	const struct css_style *style)
{
	struct css_style mixed;
	int boxes;
	int same;

	/* A ::before and an ::after alone, of an element with a box. */
	boxes = cascade_pseudo_boxes(style, 0);
	if ((boxes & ~((1 << CSS_PSEUDO_ELEMENT_BEFORE) | (1 << CSS_PSEUDO_ELEMENT_AFTER))) != 0)
		return 0;
	if (style->display == CSS_DISPLAY_CONTENTS)
		return 0;

	/* The new style with the kept one's color passes on what the kept one does. */
	memcpy(&mixed, style, sizeof(mixed));
	mixed.color = kept->color;
	mixed.color_target = kept->color_target;
	mixed.paint_color = kept->paint_color;
	same = cascade_style_passes_same(kept, &mixed);
	return same;
}

/*
 * Retires every kept style but an element's (the root's font size, which rem measures, changed).  The svg epoch moves
 * only when another style was kept: with none (the first root an engine computes), no style kept before comes out
 * different, and what is laid out of the epoch read before stays right.
 */
static void
cascade_retire_others(
	struct css_engine *engine,
	const struct dom_element *element,
	int ticked)
{
	size_t index;
	int others;

	others = 0;
	for (index = 0; index < engine->style_capacity; index++) {
		if (engine->style_table[index].element == NULL || engine->style_table[index].element == element)
			continue;
		cascade_style_stale(engine, engine->style_table[index].element, ticked);
		others = 1;
	}
	if (others)
		engine->svg_epoch++;
	engine->restyle_whole = 1;
}

/*
 * Tells whether an element can match a compound before or after a change of its class (or id): the classes that changed (or the
 * id) are taken to match, and so is everything but tags, ids, classes, attributes and an :is() none of whose arguments it can
 * match.  With is_class and no changed class, the element is taken as it is (a change of its states).
 */
static int
cascade_name_may_match(
	struct css_engine *engine,
	const struct dom_element *element,
	const struct css_compound *compound,
	int is_class,
	const struct cascade_has_word *changed,
	size_t changed_count)
{
	const struct css_simple *simple;
	const struct css_selector *argument;
	const struct dom_attribute *attribute;
	size_t index;
	size_t at;
	size_t k;
	int same;
	int other;

	/* Tests each simple selector of the compound: one the element cannot match rules it out. */
	other = 0;
	for (index = 0; index < compound->count; index++) {
		simple = &compound->simples[index];

		/* Tells the simple selector apart by what it looks at. */
		switch (simple->kind) {
		case CSS_SIMPLE_TYPE:
			/* The tag does not change: it matches as it does (with its case folded where the names are compared so). */
			same = element->local_name == simple->name;
			if (!same && cascade_type_folds(element))
				same = cascade_name_folded(element->local_name, simple->name);
			else if (!same && cascade_names_exact(element))
				same = cascade_name_folded(element->local_name, simple->name);

			/* Another tag rules the element out. */
			if (!same)
				return 0;
			break;
		case CSS_SIMPLE_ID:
			/* The id changed: any id is taken to match. */
			if (!is_class)
				break;

			/* The class changed: the id does not, and matches as it does. */
			attribute = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_id);
			if (attribute == NULL)
				return 0;
			if (!vm_string_equal(attribute->value, simple->name))
				return 0;
			break;
		case CSS_SIMPLE_CLASS:
			/* The id changed: the class does not, and matches as it does. */
			if (!is_class) {
				attribute = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_class);
				if (attribute == NULL)
					return 0;
				if (!cascade_has_class(attribute->value, simple->name))
					return 0;
				break;
			}

			/* Looks for the class among the words that changed, which are taken to match. */
			same = 0;
			for (at = 0; at < changed_count && !same; at++) {
				/* A word of another length is not the class. */
				if (changed[at].length != simple->name->length)
					continue;

				/* Compares the characters of the word and the class. */
				same = 1;
				for (k = 0; k < changed[at].length && same; k++)
					same = vm_string_at(changed[at].string, changed[at].start + k) == vm_string_at(simple->name, k);
			}
			if (same)
				break;

			/* A class that did not change matches as it does. */
			attribute = dom_element_find_attribute(element, DOM_NS_NONE, engine->atom_class);
			if (attribute == NULL)
				return 0;
			if (!cascade_has_class(attribute->value, simple->name))
				return 0;
			break;
		case CSS_SIMPLE_ATTRIBUTE:
			/* The attribute that changed is taken to match (its tests are told apart by the sheet's list of them). */
			if (vm_string_equal_ascii(simple->name, is_class ? "class" : "id"))
				break;

			/* Another attribute does not change: the element must have it. */
			if (!cascade_has_attribute_present(element, simple))
				return 0;
			break;
		case CSS_SIMPLE_PART:
		case CSS_SIMPLE_SLOTTED:
			/* What follows in the compound is asked of the part or slotted element, not of this one. */
			other = 1;
			break;
		case CSS_SIMPLE_PSEUDO_CLASS:
			/* An :is() (:where(), a nested &) is matched only when one of its arguments is, by its last compound. */
			if (other || simple->pseudo != CSS_PSEUDO_IS || simple->argument_count == 0)
				break;
			same = 0;
			for (at = 0; at < simple->argument_count && !same; at++) {
				/* An argument without compounds is taken to match. */
				argument = &simple->arguments[at];
				same = 1;
				if (argument->count != 0)
					same = cascade_name_may_match(engine, element, &argument->compounds[argument->count - 1U], is_class, changed, changed_count);
			}
			if (!same)
				return 0;
			break;
		default:
			/* Everything else is taken to match. */
			break;
		}
	}

	/* No simple selector rules the element out. */
	return 1;
}

/* The atom of a word, when one exists (none: no selector names it); 1 when the word is too long to look up. */
static int
cascade_word_atom(
	struct css_engine *engine,
	const struct vm_string *string,
	size_t start,
	size_t length,
	struct vm_string **atom)
{
	uint16_t units[128];
	size_t index;

	if (length > sizeof(units) / sizeof(units[0]))
		return 1;
	for (index = 0; index < length; index++)
		units[index] = vm_string_at(string, start + index);
	*atom = css_atom_find_units(engine->heap, units, length);
	return 0;
}

/*
 * What a change of an element's class or id restyles, by where the selectors name the words that came or went (or the
 * ids before and after): 0 with the scope, or 1 when it cannot be told that way.  Where a selector names one behind a
 * combinator and its subject is filed under a key (an id, a class or a type), the elements below the element (and the element)
 * or after it that are looked up by that key are marked for a new style, and the scope leaves the rest out.
 */
static int
cascade_name_scope(
	struct css_engine *engine,
	struct dom_element *element,
	const struct vm_string *attribute,
	const struct vm_string *old_value,
	unsigned features,
	unsigned *scope)
{
	struct cascade_has_word old_words[CASCADE_HAS_WORDS];
	struct cascade_has_word new_words[CASCADE_HAS_WORDS];
	struct cascade_has_word changed[2U * CASCADE_HAS_WORDS];
	const struct dom_attribute *record;
	const struct cascade_sheet *entry;
	const struct css_name_test *test;
	const struct css_index_bucket *bucket;
	const struct css_name_use *use;
	struct cascade_name_subjects below;
	struct cascade_name_subjects after;
	struct vm_string *atom;
	unsigned bits;
	size_t old_count;
	size_t new_count;
	size_t changed_count;
	size_t sheet;
	size_t at;
	size_t word;
	int is_class;
	int sense;
	int before;
	int now;
	int may;
	int deep;

	/* A value before the change that is not known cannot be compared with the one after. */
	if (old_value == NULL)
		return 1;

	/* Only a class or an id is told by its words. */
	is_class = vm_string_equal_ascii(attribute, "class");
	if (!is_class && !vm_string_equal_ascii(attribute, "id"))
		return 1;

	/* The attribute after the change (none: it was taken away). */
	record = dom_element_find_attribute(element, DOM_NS_NONE, is_class ? engine->atom_class : engine->atom_id);
	old_count = 0;
	new_count = 0;

	/* The words of the class before and after (too many to tell apart: not told so). */
	if (is_class) {
		if (cascade_has_split(old_value, old_words, &old_count) != 0)
			return 1;
		if (record != NULL) {
			if (cascade_has_split(record->value, new_words, &new_count) != 0)
				return 1;
		}
	} else {
		/* The id before, as one word (none: it had none). */
		if (old_value != dom_attribute_absent) {
			old_words[0].string = old_value;
			old_words[0].start = 0;
			old_words[0].length = (uint32_t)old_value->length;
			old_count = 1;
		}

		/* The id after, as one word (none: it has none). */
		if (record != NULL) {
			new_words[0].string = record->value;
			new_words[0].start = 0;
			new_words[0].length = (uint32_t)record->value->length;
			new_count = 1;
		}
	}

	/* The words that came or went. */
	changed_count = 0;
	cascade_name_diff(old_words, old_count, new_words, new_count, changed, &changed_count);
	cascade_name_diff(new_words, new_count, old_words, old_count, changed, &changed_count);

	/* Adds up the positions each sheet names the change at, and the keys of the subjects behind a combinator. */
	bits = 0U;
	below.count = 0;
	below.deep_count = 0;
	after.count = 0;
	after.deep_count = 0;
	for (sheet = 0; sheet < engine->sheets.count; sheet++) {
		/* A sheet without its tables of positions cannot tell. */
		entry = wb_vector_at(&engine->sheets, sheet);
		if (!entry->sheet->positions.valid)
			return 1;

		/*
		 * Its selectors reach the shadow trees, unless it is an author's sheet of the document's tree on a page whose
		 * sheets are kept to their trees (cascade_compound_matches).
		 */
		deep = 1;
		if (engine->shadow_scopes &&
		    entry->sheet->origin == CSS_ORIGIN_AUTHOR &&
		    entry->scope == NULL)
			deep = 0;

		/* The attribute selectors on the attribute: those whose answer changed. */
		for (at = 0; at < entry->sheet->positions.other_start; at++) {
			/* One on the other attribute is not asked. */
			test = &entry->sheet->positions.tests[at];
			if ((test->kind == CSS_NAME_TEST_CLASS) != is_class)
				continue;

			/* One at positions already counted adds nothing. */
			if ((bits & test->position) == test->position)
				continue;

			/* Compares its answer before and after, with and without the case of the letters. */
			for (sense = 0; sense < 2; sense++) {
				/* Its answer before (none: the attribute was not there). */
				before = 0;
				if (old_value != dom_attribute_absent && cascade_attribute_matches(old_value, test->simple, sense, 0))
					before = 1;

				/* Its answer after (none: the attribute is not there). */
				now = 0;
				if (record != NULL && cascade_attribute_matches(record->value, test->simple, sense, 0))
					now = 1;

				/* An answer that changed counts at its position. */
				if (before != now)
					cascade_name_note(&bits, test->position, test->subject, deep, &below, &after);
			}
		}

		/* The uses of each word that changed, where the element can match the compound they are in. */
		for (word = 0; word < changed_count; word++) {
			/* A word too long to look up cannot be told; one no selector names has no uses. */
			if (cascade_word_atom(engine, changed[word].string, changed[word].start, changed[word].length, &atom) != 0)
				return 1;
			if (atom == NULL)
				continue;

			/* Tests each use of the word in the sheet. */
			bucket = css_index_find(is_class ? &entry->sheet->positions.classes : &entry->sheet->positions.ids, atom);
			for (at = 0; bucket != NULL && at < bucket->count; at++) {
				/* One at positions already counted adds nothing. */
				use = &entry->sheet->positions.uses[bucket->start + at];
				if ((bits & use->position) == use->position)
					continue;

				/* One in a compound the element cannot match (or the one around the :is() or :not() it is in) does not count. */
				if (use->compound != NULL) {
					may = cascade_name_may_match(engine, element, use->compound, is_class, changed, changed_count);
					if (may && use->outer != NULL)
						may = cascade_name_may_match(engine, element, use->outer, is_class, changed, changed_count);
					if (!may)
						continue;
				}

				/* The use counts at its position. */
				cascade_name_note(&bits, use->position, use->subject, deep, &below, &after);
			}
		}
	}

	/* The scope of the positions. */
	*scope = cascade_name_finish(engine, element, bits, &below, &after, features);
	return 0;
}

/*
 * The scope of the positions a change of an element's attribute counts at (CSS_POSITION_*), after the elements below the element
 * and after it that are looked up by the keys of the subjects reached there are marked for a new style.
 */
static unsigned
cascade_name_finish(
	struct css_engine *engine,
	struct dom_element *element,
	unsigned bits,
	const struct cascade_name_subjects *below,
	const struct cascade_name_subjects *after,
	unsigned features)
{
	unsigned scope;

	/* Below the element and after it, the elements looked up by a key of a subject reached there are marked for a new style. */
	cascade_name_walks(engine, element, &bits, below, after);

	/* A wide position restyles what is below the element, and the siblings after it when a selector joins siblings. */
	scope = CSS_RESTYLE_NONE;
	if ((bits & CSS_POSITION_WIDE) != 0U) {
		scope = CSS_RESTYLE_SUBTREE;
		if ((features & CASCADE_FEATURE_SIBLING) != 0U)
			scope |= CSS_RESTYLE_SIBLINGS;
	}

	/* The element's own position restyles it alone. */
	if ((bits & CSS_POSITION_SELF) != 0U)
		scope |= CSS_RESTYLE_SELF;

	/* A position above another element restyles what is below the element. */
	if ((bits & CSS_POSITION_SUBTREE) != 0U)
		scope |= CSS_RESTYLE_SUBTREE;

	/* A position before another element restyles the siblings after it. */
	if ((bits & CSS_POSITION_SIBLINGS) != 0U)
		scope |= CSS_RESTYLE_SIBLINGS;
	return scope;
}

/*
 * What a change of an element's attribute other than class and id restyles: 0 with the scope, or 1 when it cannot be told so.
 * The element itself always (the style attribute, the presentational hints and attr() read it), and the positions of the
 * attribute selectors on the attribute whose answer changed, and of the pseudo-classes that read it (cascade_attribute_pseudos); behind a
 * combinator, the elements looked up by the key of the selector's subject (cascade_name_scope).  An attribute whose change
 * reaches other elements than by their selectors (lang, contenteditable, the disabled of a fieldset, slot assignment, exported
 * parts) is not told so.
 */
static int
cascade_attribute_scope(
	struct css_engine *engine,
	struct dom_element *element,
	const struct vm_string *attribute,
	const struct vm_string *old_value,
	unsigned features,
	unsigned *scope)
{
	const struct dom_attribute *record;
	const struct cascade_sheet *entry;
	const struct css_name_test *test;
	const struct css_index_bucket *bucket;
	const struct vm_string *now_value;
	struct cascade_name_subjects below;
	struct cascade_name_subjects after;
	struct vm_string *name;
	uint64_t pseudos;
	unsigned bits;
	size_t sheet;
	size_t at;
	size_t index;
	int deep;
	int sense;
	int html_type;
	int changed;

	/* What reaches other elements than by their selectors. */
	if (cascade_attribute_reaches(element, attribute))
		return 1;

	/* The directionality :dir() reads goes down from a dir attribute. */
	if ((features & CASCADE_FEATURE_DIR) != 0U && vm_string_equal_ascii(attribute, "dir"))
		return 1;

	/* The attribute's name as the selectors have it (folded); none: no attribute selector names it. */
	if (cascade_folded_atom(engine, attribute, &name) != 0)
		return 1;

	/* class and id named in another case (on a foreign element): their selectors are not indexed with the other attributes. */
	if (name != NULL && (name == engine->atom_class || name == engine->atom_id))
		return 1;

	/* Its value now (NULL: it was taken away), compared with the one before when that is known. */
	now_value = NULL;
	for (index = 0; index < element->attribute_count; index++) {
		record = &element->attributes[index];
		if (record->ns == DOM_NS_NONE && vm_string_equal(record->name, attribute)) {
			now_value = record->value;
			break;
		}
	}

	/* The element itself, and the positions each sheet names the change at. */
	pseudos = cascade_attribute_pseudos(attribute);
	bits = CSS_POSITION_SELF;
	below.count = 0;
	below.deep_count = 0;
	after.count = 0;
	after.deep_count = 0;
	for (sheet = 0; sheet < engine->sheets.count; sheet++) {
		/* A sheet without its tables of positions cannot tell. */
		entry = wb_vector_at(&engine->sheets, sheet);
		if (!entry->sheet->positions.valid)
			return 1;

		/* Whether its selectors reach the shadow trees (cascade_name_scope). */
		deep = 1;
		if (engine->shadow_scopes &&
		    entry->sheet->origin == CSS_ORIGIN_AUTHOR &&
		    entry->scope == NULL)
			deep = 0;

		/* The attribute selectors on the attribute whose answer changed (any, when the value before is not known). */
		bucket = NULL;
		if (name != NULL)
			bucket = css_index_find(&entry->sheet->positions.attributes, name);
		for (at = 0; bucket != NULL && at < bucket->count; at++) {
			test = &entry->sheet->positions.tests[bucket->start + at];
			changed = old_value == NULL;
			for (sense = 0; !changed && sense < 4; sense++) {
				html_type = sense >> 1;
				if (cascade_attribute_value_matches(old_value, test->simple, sense & 1, html_type) !=
				    cascade_attribute_value_matches(now_value, test->simple, sense & 1, html_type))
					changed = 1;
			}
			if (changed)
				cascade_name_note(&bits, test->position, test->subject, deep, &below, &after);
		}

		/* The pseudo-classes that read the attribute. */
		for (at = entry->sheet->positions.state_start; pseudos != 0U && at < entry->sheet->positions.user_start; at++) {
			test = &entry->sheet->positions.tests[at];
			if ((pseudos & ((uint64_t)1 << test->simple->pseudo)) != 0U)
				cascade_name_note(&bits, test->position, test->subject, deep, &below, &after);
		}
	}

	/* Succeeded: the scope of the positions. */
	*scope = cascade_name_finish(engine, element, bits, &below, &after, features);
	return 0;
}

/*
 * What a change of an element's state restyles (whether it is defined or shown in the top layer, the checkedness, the value or
 * the indeterminate state of an input or a textarea, whether a control is valid): 0 with the scope, or 1 when it cannot be told
 * so.  The element itself always, and the positions of the pseudo-classes that read such a state, as for an attribute
 * (cascade_attribute_scope).  Which of the states changed is not known, so each one the element has counts.  A select's stands
 * for the selectedness of its options, which are below it, and so it is not told so.
 */
static int
cascade_state_scope(
	struct css_engine *engine,
	struct dom_element *element,
	unsigned features,
	unsigned *scope)
{
	uint64_t pseudos;

	/* The states of any element, then those of a control and of an option. */
	pseudos = ((uint64_t)1 << CSS_PSEUDO_DEFINED) | ((uint64_t)1 << CSS_PSEUDO_POPOVER_OPEN) | ((uint64_t)1 << CSS_PSEUDO_MODAL) |
	    ((uint64_t)1 << CSS_PSEUDO_FULLSCREEN);
	if (element->ns == DOM_NS_HTML) {
		if (element->tag == DOM_TAG_SELECT)
			return 1;
		if (element->tag == DOM_TAG_INPUT || element->tag == DOM_TAG_TEXTAREA)
			pseudos |= ((uint64_t)1 << CSS_PSEUDO_CHECKED) | ((uint64_t)1 << CSS_PSEUDO_INDETERMINATE) |
			    ((uint64_t)1 << CSS_PSEUDO_PLACEHOLDER_SHOWN) | ((uint64_t)1 << CSS_PSEUDO_DIR) |
			    ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
			    ((uint64_t)1 << CSS_PSEUDO_IN_RANGE) | ((uint64_t)1 << CSS_PSEUDO_OUT_OF_RANGE) |
			    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID);
		if (element->tag == DOM_TAG_OPTION)
			pseudos |= (uint64_t)1 << CSS_PSEUDO_CHECKED;
		if (element->tag == DOM_TAG_BUTTON)
			pseudos |= ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID);
	}
	return cascade_pseudos_scope(engine, element, pseudos, features, scope);
}

/*
 * What a change of the answers of pseudo-classes (1 << CSS_PSEUDO_*) for an element restyles: 0 with the scope, or 1 when it cannot
 * be told so.  The element itself always, and the positions of the pseudo-classes in the selectors.
 */
static int
cascade_pseudos_scope(
	struct css_engine *engine,
	struct dom_element *element,
	uint64_t pseudos,
	unsigned features,
	unsigned *scope)
{
	const struct cascade_sheet *entry;
	const struct css_name_test *test;
	struct cascade_name_subjects below;
	struct cascade_name_subjects after;
	unsigned bits;
	size_t sheet;
	size_t at;
	int deep;

	/* The element itself, and the positions each sheet has them at. */
	bits = CSS_POSITION_SELF;
	below.count = 0;
	below.deep_count = 0;
	after.count = 0;
	after.deep_count = 0;
	for (sheet = 0; sheet < engine->sheets.count; sheet++) {
		/* A sheet without its tables of positions cannot tell. */
		entry = wb_vector_at(&engine->sheets, sheet);
		if (!entry->sheet->positions.valid)
			return 1;

		/* Whether its selectors reach the shadow trees (cascade_name_scope). */
		deep = 1;
		if (engine->shadow_scopes &&
		    entry->sheet->origin == CSS_ORIGIN_AUTHOR &&
		    entry->scope == NULL)
			deep = 0;

		/* The pseudo-classes that read the states. */
		for (at = entry->sheet->positions.state_start; at < entry->sheet->positions.user_start; at++) {
			test = &entry->sheet->positions.tests[at];
			if ((pseudos & ((uint64_t)1 << test->simple->pseudo)) != 0U)
				cascade_name_note(&bits, test->position, test->subject, deep, &below, &after);
		}
	}

	/* Succeeded: the scope of the positions. */
	*scope = cascade_name_finish(engine, element, bits, &below, &after, features);
	return 0;
}

/*
 * What a change of the states of the user's doings in the document's user_changing restyles by the selectors that name them: the
 * tests of the sheets that ask one of them of an element that may be this one, their positions taken as a change of a class would
 * (cascade_name_scope).  A sheet files each test under a name an element must have to match it, so only those of this element's
 * id, type and classes are looked at, and those without one.
 */
static unsigned
cascade_user_scope(
	struct css_engine *engine,
	struct dom_element *element,
	unsigned features)
{
	const struct cascade_sheet *entry;
	const struct css_name_positions *positions;
	const struct css_index_bucket *bucket;
	struct cascade_name_subjects below;
	struct cascade_name_subjects after;
	struct vm_string *const *classes;
	struct vm_string *id;
	struct vm_string *type;
	unsigned bits;
	unsigned scope;
	size_t class_count;
	size_t sheet;
	size_t at;
	int all;
	int deep;
	int error;

	/* The names the element has, under which the tests are filed; all of them for one whose names are compared otherwise. */
	all = element->ns != DOM_NS_HTML || cascade_names_exact(element);
	id = NULL;
	type = NULL;
	classes = NULL;
	class_count = 0;
	if (!all) {
		error = cascade_element_keys(engine, element, &id, &type);
		if (error != 0)
			return CSS_RESTYLE_ALL;
		classes = engine->work.class_keys.items;
		class_count = engine->work.class_keys.count;
	}

	/* The positions of the tests each sheet has, and the keys of the subjects behind a combinator. */
	bits = 0U;
	below.count = 0;
	below.deep_count = 0;
	after.count = 0;
	after.deep_count = 0;
	for (sheet = 0; sheet < engine->sheets.count; sheet++) {
		/* A sheet without its tables of positions cannot tell. */
		entry = wb_vector_at(&engine->sheets, sheet);
		positions = &entry->sheet->positions;
		if (!positions->valid)
			return CSS_RESTYLE_ALL;

		/* Whether its selectors reach the shadow trees (cascade_name_scope). */
		deep = 1;
		if (engine->shadow_scopes &&
		    entry->sheet->origin == CSS_ORIGIN_AUTHOR &&
		    entry->scope == NULL)
			deep = 0;

		/* Every test of the user's doings. */
		if (all) {
			cascade_user_run(engine, element, positions, positions->user_start, positions->test_count - positions->user_start, deep, &bits, &below, &after);
			continue;
		}

		/* Those without a name, then those filed under the element's id, type and classes. */
		cascade_user_run(engine, element, positions, positions->user_start, positions->user_keyless, deep, &bits, &below, &after);
		bucket = css_index_find(&positions->users, id);
		if (bucket != NULL)
			cascade_user_run(engine, element, positions, bucket->start, bucket->count, deep, &bits, &below, &after);
		bucket = css_index_find(&positions->users, type);
		if (bucket != NULL)
			cascade_user_run(engine, element, positions, bucket->start, bucket->count, deep, &bits, &below, &after);

		/* Those of each class. */
		for (at = 0; at < class_count; at++) {
			bucket = css_index_find(&positions->users, classes[at]);
			if (bucket != NULL)
				cascade_user_run(engine, element, positions, bucket->start, bucket->count, deep, &bits, &below, &after);
		}
	}

	/* The scope of the positions, told as marking other elements when some below or after it are looked up by a key. */
	scope = cascade_name_finish(engine, element, bits, &below, &after, features);
	if (below.count != 0 || after.count != 0)
		scope |= CSS_RESTYLE_MARKED;
	return scope;
}

/*
 * Notes where the tests of one run of a sheet's that ask a state that came or went stand, leaving out those of an element that
 * cannot be this one (by the compound it is in, and the one around the :is() or :not() it is in).
 */
static void
cascade_user_run(
	struct css_engine *engine,
	struct dom_element *element,
	const struct css_name_positions *positions,
	size_t start,
	size_t count,
	int deep,
	unsigned *bits,
	struct cascade_name_subjects *below,
	struct cascade_name_subjects *after)
{
	const struct css_name_test *test;
	unsigned changing;
	unsigned state;
	size_t at;
	int may;

	/* Each test of the run. */
	changing = element->node.document->user_changing;
	for (at = start; at < start + count; at++) {
		/* One of a state that did not change. */
		test = &positions->tests[at];
		state = css_index_user_state(test->simple->pseudo);
		if ((state & changing) == 0U)
			continue;

		/* Whether the element can be the one the test asks. */
		may = 1;
		if (test->compound != NULL)
			may = cascade_name_may_match(engine, element, test->compound, 1, NULL, 0);
		if (may && test->outer != NULL)
			may = cascade_name_may_match(engine, element, test->outer, 1, NULL, 0);
		if (may)
			cascade_name_note(bits, test->position, test->subject, deep, below, after);
	}
}

/* Whether a value (NULL or dom_attribute_absent: none) matches an attribute selector. */
static int
cascade_attribute_value_matches(
	const struct vm_string *value,
	const struct css_simple *simple,
	int insensitive,
	int html_type)
{
	if (value == NULL || value == dom_attribute_absent)
		return 0;
	return cascade_attribute_matches(value, simple, insensitive, html_type);
}

/*
 * Tells whether a change of an element's attribute reaches other elements than through the selectors that name it, or the
 * style the element passes on: the language (:lang of the elements below), contenteditable and a fieldset's disabled (their
 * :read-write, and with an optgroup's or a select's disabled their :disabled), the slot an element is given to and a slot's name, the parts a host exports to its shadow tree, and a select's
 * size and multiple (the hints of the options of its groups when it is a list box).
 */
static int
cascade_attribute_reaches(
	const struct dom_element *element,
	const struct vm_string *attribute)
{
	if (vm_string_equal_ascii(attribute, "lang") || vm_string_equal_ascii(attribute, "contenteditable") ||
	    vm_string_equal_ascii(attribute, "inert") || vm_string_equal_ascii(attribute, "slot") || vm_string_equal_ascii(attribute, "exportparts"))
		return 1;
	if (element->ns != DOM_NS_HTML)
		return 0;
	if ((element->tag == DOM_TAG_FIELDSET || element->tag == DOM_TAG_OPTGROUP || element->tag == DOM_TAG_SELECT) &&
	    vm_string_equal_ascii(attribute, "disabled"))
		return 1;
	if (element->tag == DOM_TAG_SLOT && vm_string_equal_ascii(attribute, "name"))
		return 1;
	if (element->tag == DOM_TAG_SELECT && (vm_string_equal_ascii(attribute, "size") || vm_string_equal_ascii(attribute, "multiple")))
		return 1;
	return 0;
}

/* The pseudo-classes (1 << CSS_PSEUDO_*) whose answer for an element reads one of its attributes (cascade_pseudo_class). */
static uint64_t
cascade_attribute_pseudos(
	const struct vm_string *attribute)
{
	static const struct {
		const char *name;
		uint64_t pseudos;
	} reads[] = {
		{ "href", ((uint64_t)1 << CSS_PSEUDO_LINK) | ((uint64_t)1 << CSS_PSEUDO_VISITED) | ((uint64_t)1 << CSS_PSEUDO_ANY_LINK) },
		{ "disabled", ((uint64_t)1 << CSS_PSEUDO_DISABLED) | ((uint64_t)1 << CSS_PSEUDO_ENABLED) |
		    ((uint64_t)1 << CSS_PSEUDO_READ_WRITE) | ((uint64_t)1 << CSS_PSEUDO_READ_ONLY) |
		    ((uint64_t)1 << CSS_PSEUDO_IN_RANGE) | ((uint64_t)1 << CSS_PSEUDO_OUT_OF_RANGE) |
		    ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
		    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID) },
		{ "selected", ((uint64_t)1 << CSS_PSEUDO_CHECKED) | ((uint64_t)1 << CSS_PSEUDO_DEFAULT) |
		    ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
		    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID) },
		{ "checked", ((uint64_t)1 << CSS_PSEUDO_CHECKED) | ((uint64_t)1 << CSS_PSEUDO_DEFAULT) |
		    ((uint64_t)1 << CSS_PSEUDO_INDETERMINATE) |
		    ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
		    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID) },
		{ "type", ((uint64_t)1 << CSS_PSEUDO_CHECKED) | ((uint64_t)1 << CSS_PSEUDO_PLACEHOLDER_SHOWN) |
		    ((uint64_t)1 << CSS_PSEUDO_REQUIRED) | ((uint64_t)1 << CSS_PSEUDO_OPTIONAL) |
		    ((uint64_t)1 << CSS_PSEUDO_READ_WRITE) | ((uint64_t)1 << CSS_PSEUDO_READ_ONLY) | ((uint64_t)1 << CSS_PSEUDO_DIR) |
		    ((uint64_t)1 << CSS_PSEUDO_DEFAULT) | ((uint64_t)1 << CSS_PSEUDO_INDETERMINATE) |
		    ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
		    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID) |
		    ((uint64_t)1 << CSS_PSEUDO_IN_RANGE) | ((uint64_t)1 << CSS_PSEUDO_OUT_OF_RANGE) },
		{ "placeholder", (uint64_t)1 << CSS_PSEUDO_PLACEHOLDER_SHOWN },
		{ "value", ((uint64_t)1 << CSS_PSEUDO_PLACEHOLDER_SHOWN) | ((uint64_t)1 << CSS_PSEUDO_INDETERMINATE) |
		    ((uint64_t)1 << CSS_PSEUDO_IN_RANGE) | ((uint64_t)1 << CSS_PSEUDO_OUT_OF_RANGE) |
		    ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
		    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID) },
		{ "min", ((uint64_t)1 << CSS_PSEUDO_IN_RANGE) | ((uint64_t)1 << CSS_PSEUDO_OUT_OF_RANGE) |
		    ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
		    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID) },
		{ "max", ((uint64_t)1 << CSS_PSEUDO_IN_RANGE) | ((uint64_t)1 << CSS_PSEUDO_OUT_OF_RANGE) |
		    ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
		    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID) },
		{ "step", ((uint64_t)1 << CSS_PSEUDO_IN_RANGE) | ((uint64_t)1 << CSS_PSEUDO_OUT_OF_RANGE) |
		    ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
		    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID) },
		{ "pattern", ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
		    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID) },
		{ "minlength", ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
		    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID) },
		{ "maxlength", ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
		    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID) },
		{ "multiple", ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
		    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID) },
		{ "name", ((uint64_t)1 << CSS_PSEUDO_DEFAULT) | ((uint64_t)1 << CSS_PSEUDO_INDETERMINATE) |
		    ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
		    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID) },
		{ "form", ((uint64_t)1 << CSS_PSEUDO_DEFAULT) | ((uint64_t)1 << CSS_PSEUDO_INDETERMINATE) |
		    ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
		    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID) },
		{ "required", ((uint64_t)1 << CSS_PSEUDO_REQUIRED) | ((uint64_t)1 << CSS_PSEUDO_OPTIONAL) |
		    ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
		    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID) },
		{ "readonly", ((uint64_t)1 << CSS_PSEUDO_READ_WRITE) | ((uint64_t)1 << CSS_PSEUDO_READ_ONLY) |
		    ((uint64_t)1 << CSS_PSEUDO_IN_RANGE) | ((uint64_t)1 << CSS_PSEUDO_OUT_OF_RANGE) |
		    ((uint64_t)1 << CSS_PSEUDO_VALID) | ((uint64_t)1 << CSS_PSEUDO_INVALID) |
		    ((uint64_t)1 << CSS_PSEUDO_USER_VALID) | ((uint64_t)1 << CSS_PSEUDO_USER_INVALID) },
		{ "open", (uint64_t)1 << CSS_PSEUDO_OPEN }
	};
	size_t at;

	for (at = 0; at < sizeof(reads) / sizeof(reads[0]); at++) {
		if (vm_string_equal_ascii(attribute, reads[at].name))
			return reads[at].pseudos;
	}
	return 0U;
}

/* The atom of a name folded to lower case (NULL: none exists); 1 when it is too long to look up. */
static int
cascade_folded_atom(
	struct css_engine *engine,
	const struct vm_string *string,
	struct vm_string **atom)
{
	uint16_t units[128];
	size_t index;
	uint16_t unit;

	if (string->length > sizeof(units) / sizeof(units[0]))
		return 1;
	for (index = 0; index < string->length; index++) {
		unit = vm_string_at(string, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + 0x20U);
		units[index] = unit;
	}
	*atom = css_atom_find_units(engine->heap, units, string->length);
	return 0;
}

/*
 * Notes where a use of a changed word (or an attribute selector whose answer changed) stands: the element's own position and a
 * wide one go to the bits; behind a combinator, the key of its selector's subject goes to the keys of the elements below the
 * element or after it, looked for in the shadow trees too when its sheet's selectors reach them (deep).  With no key, or no room
 * for one, the position goes to the bits (everything there is restyled).
 */
static void
cascade_name_note(
	unsigned *bits,
	unsigned position,
	struct vm_string *subject,
	int deep,
	struct cascade_name_subjects *below,
	struct cascade_name_subjects *after)
{
	struct cascade_name_subjects *subjects;
	unsigned where;
	size_t at;

	/* The element's own position, and one not known. */
	*bits |= position & (CSS_POSITION_SELF | CSS_POSITION_WIDE);
	if (subject == NULL) {
		*bits |= position;
		return;
	}
	if ((position & CSS_POSITION_WIDE) != 0U) {
		*bits |= position;
		return;
	}

	/* Below the element, then after it. */
	for (where = CSS_POSITION_SUBTREE; where <= CSS_POSITION_SIBLINGS; where <<= 1) {
		/* A position the use is not at, or one where everything is restyled already. */
		if ((position & where) == 0U)
			continue;
		if ((*bits & where) != 0U)
			continue;

		/* The keys of the elements there. */
		if (where == CSS_POSITION_SUBTREE)
			subjects = below;
		else
			subjects = after;

		/* Looks for the key among those noted. */
		for (at = 0; at < subjects->count; at++) {
			if (subjects->keys[at] == subject)
				break;
		}

		/* A key noted already, looked for in the shadow trees too when this sheet reaches them. */
		if (at < subjects->count) {
			if (deep && subjects->deep[at] == 0U) {
				subjects->deep[at] = 1U;
				subjects->deep_count++;
			}
			continue;
		}

		/* No room for another: everything there is restyled. */
		if (subjects->count == CASCADE_NAME_SUBJECTS) {
			*bits |= where;
			continue;
		}

		/* Noted. */
		subjects->keys[subjects->count] = subject;
		subjects->deep[subjects->count] = 0U;
		if (deep) {
			subjects->deep[subjects->count] = 1U;
			subjects->deep_count++;
		}
		subjects->count++;
	}
}

/*
 * Marks for a new style the elements below an element (the element too) and after it that are looked up by the keys of the subjects
 * a change of its class or id reached there (cascade_name_scope), or adds to the bits the position where everything is restyled
 * instead: all there is to be restyled already, the walks since the style pass last took the marks used up what they may look at
 * together, or the tree is too deep or too large.  A walk again from the same element before the style pass, with the tree in the
 * same shape, marks nothing when its keys are among those the first one marked by (those marks are there still), and restyles all
 * there otherwise: walking the same elements again and again would cost more than restyling them once.  A walk whose keys a walk
 * from an element above marked by marks nothing either: what it would look at was looked at then.
 */
static void
cascade_name_walks(
	struct css_engine *engine,
	struct dom_element *element,
	unsigned *bits,
	const struct cascade_name_subjects *below,
	const struct cascade_name_subjects *after)
{
	struct dom_document *document;
	struct cascade_name_walk *walk;
	struct dom_node *sibling;
	uint32_t shape;
	size_t visits;
	size_t start;
	size_t at;
	int covered;
	int known;
	int failed;

	/* A style pass took the marks since the last walk (or none was made): the walks begin again, with all they may look at. */
	document = element->node.document;
	if (!engine->name_pass_known ||
	    engine->name_document != document ||
	    engine->name_pass != document->style_taken) {
		engine->name_document = document;
		engine->name_pass = document->style_taken;
		engine->name_pass_known = 1;
		engine->name_budget = CASCADE_NAME_PASS_VISITS;
		for (at = 0; at < CASCADE_NAME_WALKS; at++)
			engine->name_walks[at].element = NULL;
		engine->name_walk_next = 0;
	}

	/* What this change's walks may look at: as much as one change may, and no more than the pass has left. */
	visits = CASCADE_NAME_VISITS;
	if (engine->name_budget < visits)
		visits = engine->name_budget;
	start = visits;

	/* The walks made from the element before in this pass, with the tree in the same shape (NULL: none). */
	shape = document->shape_generation;
	walk = cascade_name_walk_find(engine, element, shape);

	/* Below the element (the element too), unless everything there is restyled already. */
	if ((*bits & (CSS_POSITION_WIDE | CSS_POSITION_SUBTREE)) == 0U && below->count != 0) {
		/* Whether all of it is to be restyled already, and whether a walk from the element marked by these keys already. */
		covered = cascade_name_covered(&element->node);
		known = 0;
		if (walk != NULL && walk->below_done)
			known = cascade_name_known(below, &walk->below);

		/* A walk from above that marked by these keys leaves nothing to do either. */
		if (!covered && !known)
			known = cascade_name_walked_above(engine, element, shape, below);

		if (covered) {
			/* All of it is to be restyled already. */
			*bits |= CSS_POSITION_SUBTREE;
		} else if (walk != NULL && walk->below_done && !known) {
			/* Walked from before by other keys: all of it is restyled. */
			*bits |= CSS_POSITION_SUBTREE;
		} else if (!known) {
			/* The first walk from it in this pass (all of it is restyled when the walk is cut short). */
			failed = cascade_name_mark_tree(engine, &element->node, 0, below, 0U, &visits);
			if (failed != 0) {
				*bits |= CSS_POSITION_SUBTREE;
			} else {
				/* Remembered with its keys. */
				if (walk == NULL)
					walk = cascade_name_walk_make(engine, element, shape);
				walk->below = *below;
				walk->below_done = 1;
			}
		}
	}

	/* After the element, in the same way: the siblings after it and what is below them. */
	if ((*bits & (CSS_POSITION_WIDE | CSS_POSITION_SIBLINGS)) == 0U && after->count != 0) {
		/* Whether all of it is to be restyled already (the parent is, with all below it), and whether a walk marked by these keys already. */
		covered = 0;
		if (element->node.parent != NULL)
			covered = cascade_name_covered(element->node.parent);
		known = 0;
		if (walk != NULL && walk->after_done)
			known = cascade_name_known(after, &walk->after);

		/* What is after it is below an element above it, whose walk may have marked by these keys. */
		if (!covered && !known)
			known = cascade_name_walked_above(engine, element, shape, after);

		if (covered) {
			/* All of it is to be restyled already. */
			*bits |= CSS_POSITION_SIBLINGS;
		} else if (walk != NULL && walk->after_done && !known) {
			/* Walked from before by other keys: all of it is restyled. */
			*bits |= CSS_POSITION_SIBLINGS;
		} else if (!known) {
			/* The first walk after it in this pass, sibling by sibling (all of it is restyled when the walk is cut short). */
			failed = 0;
			for (sibling = element->node.next; sibling != NULL; sibling = sibling->next) {
				failed = cascade_name_mark_tree(engine, sibling, 0, after, 0U, &visits);
				if (failed != 0)
					break;
			}
			if (failed != 0) {
				*bits |= CSS_POSITION_SIBLINGS;
			} else {
				/* Remembered with its keys. */
				if (walk == NULL)
					walk = cascade_name_walk_make(engine, element, shape);
				walk->after = *after;
				walk->after_done = 1;
			}
		}
	}

	/* What the walks looked at is the pass's no more. */
	engine->name_budget -= start - visits;
}

/* Finds the walks made from an element since the style pass last took the marks, with the tree in this shape; NULL: none. */
static struct cascade_name_walk *
cascade_name_walk_find(
	struct css_engine *engine,
	const struct dom_element *element,
	uint32_t shape)
{
	struct cascade_name_walk *walk;
	size_t at;

	/* Each one remembered. */
	for (at = 0; at < CASCADE_NAME_WALKS; at++) {
		walk = &engine->name_walks[at];
		if (walk->element == element && walk->shape == shape)
			return walk;
	}
	return NULL;
}

/*
 * Tells whether a walk from an element above, made since the style pass last took the marks with the tree in this shape, marked
 * by these keys already: it looked at what is below the element and after it then.  Through the root of a shadow tree, the keys
 * must have been looked for in the shadow trees by that walk.
 */
static int
cascade_name_walked_above(
	struct css_engine *engine,
	const struct dom_element *element,
	uint32_t shape,
	const struct cascade_name_subjects *subjects)
{
	struct cascade_name_subjects need;
	struct cascade_name_walk *walk;
	const struct dom_element *host;
	const struct dom_node *node;
	size_t key;
	int known;

	/* Each element above, through the hosts of the shadow trees. */
	need = *subjects;
	node = &element->node;
	for (;;) {
		/* The parent, or else the host of the shadow tree the node is the root of. */
		if (node->parent != NULL) {
			node = node->parent;
		} else {
			host = dom_shadow_host(node);
			if (host == NULL)
				break;
			node = &host->node;

			/* Below the host, the keys are looked for in its shadow tree. */
			for (key = 0; key < need.count; key++)
				need.deep[key] = 1U;
		}

		/* Walks begin at elements only. */
		if (node->type != DOM_ELEMENT)
			continue;

		/* A walk from it that marked by all of them. */
		walk = cascade_name_walk_find(engine, (const struct dom_element *)node, shape);
		if (walk == NULL || !walk->below_done)
			continue;
		known = cascade_name_known(&need, &walk->below);
		if (known)
			return 1;
	}
	return 0;
}

/* Remembers an element walked from with the tree in this shape, in place of its walks in another shape or of the oldest one, with no walk made whole yet. */
static struct cascade_name_walk *
cascade_name_walk_make(
	struct css_engine *engine,
	const struct dom_element *element,
	uint32_t shape)
{
	struct cascade_name_walk *walk;
	size_t at;

	/* The element's own place, when it has one. */
	for (at = 0; at < CASCADE_NAME_WALKS; at++) {
		walk = &engine->name_walks[at];
		if (walk->element == element)
			break;
	}

	/* Otherwise the oldest place. */
	if (at == CASCADE_NAME_WALKS) {
		walk = &engine->name_walks[engine->name_walk_next];
		engine->name_walk_next = (engine->name_walk_next + 1U) % CASCADE_NAME_WALKS;
	}

	/* No walk made whole yet. */
	walk->element = element;
	walk->shape = shape;
	walk->below_done = 0;
	walk->after_done = 0;
	walk->below.count = 0;
	walk->below.deep_count = 0;
	walk->after.count = 0;
	walk->after.deep_count = 0;
	return walk;
}

/*
 * Tells whether each key is among those a walk marked by, and was looked for in the shadow trees then too when it is to be now:
 * then every element it looks up was marked already.
 */
static int
cascade_name_known(
	const struct cascade_name_subjects *subjects,
	const struct cascade_name_subjects *walked)
{
	size_t key;
	size_t at;

	/* Each key. */
	for (key = 0; key < subjects->count; key++) {
		/* Looks for it among the walk's. */
		for (at = 0; at < walked->count; at++) {
			if (walked->keys[at] == subjects->keys[key])
				break;
		}

		/* Not marked by. */
		if (at == walked->count)
			return 0;

		/* Not looked for in the shadow trees then. */
		if (subjects->deep[key] != 0U && walked->deep[at] == 0U)
			return 0;
	}
	return 1;
}

/*
 * Marks for a new style the elements of a tree (the node, what is below it, and the trees of the shadow roots there) that the rule
 * indexes look up by one of the keys; in a shadow tree, only by a key looked for there (deep), and no shadow tree is walked when there
 * is none (shadow says that the node is in one).  A node marked with all below it already is passed over.  Returns 1 when the tree is too deep
 * or has too many elements to look at, or memory ran out, which the caller meets by restyling all of it.
 */
static int
cascade_name_mark_tree(
	struct css_engine *engine,
	struct dom_node *node,
	int shadow,
	const struct cascade_name_subjects *subjects,
	unsigned depth,
	size_t *visits)
{
	struct dom_element *element;
	struct dom_node *child;
	int found;
	int error;

	/* Too deep to look at. */
	if (depth > CASCADE_DROP_DEPTH)
		return 1;

	/* Restyled with all below it already. */
	if ((node->change & DOM_CHANGED_STYLE_SUBTREE) != 0U)
		return 0;

	/* An element: looked up by one of the keys or not (too many elements: all of them are restyled). */
	if (node->type == DOM_ELEMENT) {
		if (*visits == 0)
			return 1;
		(*visits)--;
		element = (struct dom_element *)node;
		error = cascade_name_keyed(engine, element, subjects, shadow, &found);
		if (error != 0)
			return 1;

		/* The element alone (what inherits from it follows when its style comes out different). */
		if (found)
			dom_changes_mark_style(node, DOM_CHANGED_STYLE);

		/* The tree of its shadow root, when a key is looked for there. */
		if (element->shadow_root != NULL && subjects->deep_count != 0) {
			for (child = element->shadow_root->first_child; child != NULL; child = child->next) {
				error = cascade_name_mark_tree(engine, child, 1, subjects, depth + 1U, visits);
				if (error != 0)
					return 1;
			}
		}
	}

	/* The children. */
	for (child = node->first_child; child != NULL; child = child->next) {
		error = cascade_name_mark_tree(engine, child, shadow, subjects, depth + 1U, visits);
		if (error != 0)
			return 1;
	}

	/* Succeeded: the tree is marked. */
	return 0;
}

/*
 * Tells whether the rule indexes look an element up by one of the keys (only those looked for in the shadow trees when deep_only is
 * set): its id, a class or its type, as the cascade finds them.  Returns 1 when memory ran out.
 */
static int
cascade_name_keyed(
	struct css_engine *engine,
	struct dom_element *element,
	const struct cascade_name_subjects *subjects,
	int deep_only,
	int *found)
{
	struct vm_string *const *classes;
	struct vm_string *id;
	struct vm_string *type;
	size_t key;
	size_t at;
	int error;

	/* The keys the element is looked up by. */
	*found = 0;
	error = cascade_element_keys(engine, element, &id, &type);
	if (error != 0)
		return 1;
	classes = engine->work.class_keys.items;

	/* Compares each key with the id, the type and each class. */
	for (key = 0; key < subjects->count; key++) {
		/* One not looked for here. */
		if (deep_only && subjects->deep[key] == 0U)
			continue;

		/* The id or the type (an element without one has NULL there, which no key is). */
		if (subjects->keys[key] == id || subjects->keys[key] == type) {
			*found = 1;
			return 0;
		}

		/* A class. */
		for (at = 0; at < engine->work.class_keys.count; at++) {
			if (subjects->keys[key] == classes[at]) {
				*found = 1;
				return 0;
			}
		}
	}
	return 0;
}

/* Tells whether everything below a node is to be restyled already: the node or a node above it is marked with all below it, or the whole document is to be restyled. */
static int
cascade_name_covered(
	const struct dom_node *node)
{
	const struct dom_element *host;
	const struct dom_node *above;

	/* The whole document. */
	if (node->document != NULL && node->document->change_full_style != 0U)
		return 1;

	/* The node or a node above it (through the hosts of the shadow trees it is in), with all below it. */
	above = node;
	while (above != NULL) {
		if ((above->change & DOM_CHANGED_STYLE_SUBTREE) != 0U)
			return 1;
		host = above->parent == NULL ? dom_shadow_host(above) : NULL;
		above = host != NULL ? &host->node : above->parent;
	}
	return 0;
}
