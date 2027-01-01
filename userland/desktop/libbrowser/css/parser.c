/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CSS parser: style sheets into style rules (selectors and
 * declarations), and style attributes into declarations.
 *
 * The URLs of the @import rules before the style rules are kept for the
 * page to fetch (ws074-p068); other at-rules are skipped whole in this
 * pass.  A rule whose selector this pass cannot read is dropped, as the
 * standard drops a rule with an invalid selector.  The parsed sheet's
 * selectors are filed in its rule index (index.c).
 */

#include "css/internal.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most declarations one declaration may expand into (a shorthand's longhands). */
#define PARSER_EXPANSION_MAX	24U

/* The deepest blocks whose closing tokens are told apart (deeper ones close at any closing token). */
#define PARSER_NEST_MAX	64U

/*
 * The deepest nesting of at-rules' blocks, and of an @supports condition's
 * groups, that is read: each level is a recursion on the C stack.
 */
#define PARSER_RULES_DEPTH_MAX	256U

/* The deepest nesting of pseudo-class selector lists, and of parent selectors expanded through &, that is read. */
#define PARSER_SELECTOR_DEPTH_MAX	128U

/* The deepest nesting of style rules in one another that is read. */
#define PARSER_STYLE_DEPTH_MAX	64

/* The most simple selectors one compound holds. */
#define PARSER_SIMPLES_MAX	32U

/*
 * A run of tokens: where it starts and how many there are.
 */
struct token_range {
	const struct css_token *tokens;
	size_t count;
};

/*
 * What reading a sheet's rules gathers: the sheet (its arena), its style
 * rules, and the URLs and media lists of its @import rules.
 */
struct parser_state {
	struct vm_heap *heap;
	struct css_sheet *sheet;
	/* The text of the sheet the tokens were read from (their offsets index it); NULL if it is not kept. */
	const uint16_t *units;
	struct wb_vector rules;
	struct wb_vector imports;
	struct wb_vector import_media;
	/* The text offset of each @import's at-keyword (size_t), in step with imports. */
	struct wb_vector import_starts;
	struct wb_vector font_faces;
	/* The @font-palette-values rules (struct css_sheet_palette). */
	struct wb_vector palettes;
	/* The @view-transition rules (struct css_sheet_transition). */
	struct wb_vector transitions;
	struct wb_vector try_rules;
	struct wb_vector keyframes;
	struct wb_vector properties;
	/* The @scope whose block is being read (NULL outside one). */
	const struct css_scope *scope;
	/* The cascade layers named so far (struct css_layer), the places that name them, and the one whose block is being read (0 for none). */
	struct wb_vector layers;
	struct wb_vector layer_uses;
	int layer;
	/* The layer of each @import and how many places name one up to it. */
	struct wb_vector import_layers;
	struct wb_vector import_layer_uses;
	/* What was read that an @import may follow: nothing but @layer statements, @import rules too, or else it may not (PARSER_IMPORTS_*). */
	int imports_state;
	/* Nonzero once a rule with a block was read: no @namespace counts after it. */
	int spaces_over;
	/* The @container preludes of the block being read (NULL outside one). */
	const struct css_container *container;
	/* The style rule whose nested at-rule is being read (NULL outside one). */
	const struct parser_style *style;
	/* How deep the list of rules right in the block of an @scope nested in a style rule is (rules_depth; 0 outside one). */
	unsigned scope_depth;
	/* Nonzero while the block of an @starting-style is read. */
	int starting;
	/* How many lists of rules, and nested groups of an @supports condition, are being read around the current one. */
	unsigned rules_depth;
	unsigned supports_depth;
};

/* An @import may follow @layer statements and other @import rules, but no @layer statement after an @import. */
#define PARSER_IMPORTS_FIRST	0
#define PARSER_IMPORTS_SEEN	1
#define PARSER_IMPORTS_OVER	2

/* A style rule whose block holds an at-rule that groups rules: that at-rule's block holds more of the rule, for its selectors. */
struct parser_style {
	const struct css_selector *selectors;
	size_t selector_count;
	/* How deep the rules nested in it are (parser_style_rule). */
	int depth;
};

/*
 * One namespace an @namespace rule of the sheet being read declares: its prefix (length 0 for the default namespace), its
 * DOM_NS_* class and its URI.  It lives in the sheet's arena, and the list of them puts the later declaration first.
 */
struct parser_space {
	const uint16_t *prefix;
	size_t length;
	int space_class;
	struct vm_string *uri;
	struct parser_space *next;
};

/*
 * The selectors of the style rule whose nested rules are being read: & in a nested selector stands for them
 * (as :is() of them), with the greatest specificity among them.
 */
struct parser_nest {
	const struct css_selector *selectors;
	size_t count;
	uint32_t specificity;
};

static PORTABLE_THREAD_LOCAL const struct parser_nest *parser_nest_parent;

/* Nonzero while selector() of @supports is read: a forgiving list then fails on an argument it cannot read. */
static PORTABLE_THREAD_LOCAL int parser_strict;

/* Nesting depth inside :has(): nested :has() is disallowed by Selectors 4. */
static PORTABLE_THREAD_LOCAL int parser_in_has;

/*
 * How many pseudo-class selector argument lists are being read around the
 * current one on this thread.  Zero outside parser_pseudo_arguments(); each
 * call increments it before reading and decrements it on return, so parsing
 * refuses nesting past PARSER_SELECTOR_DEPTH_MAX before overflowing the stack.
 */
static PORTABLE_THREAD_LOCAL unsigned parser_arguments_depth;

/*
 * Nonzero while the rules of the user agent's sheet are read (parser_sheet_back): its selectors alone may name
 * :-internal-native-look.  Zero for a page's sheets, querySelector and CSS.supports, to which the name is unknown.
 */
static PORTABLE_THREAD_LOCAL int parser_user_agent;

/*
 * Nonzero while the selectors of a sheet or of a script's list of a document in quirks mode are read: their class and id
 * names are folded to ASCII lower case, as the elements' are where they are compared (cascade.c).
 */
static PORTABLE_THREAD_LOCAL int parser_fold_names;

/*
 * The namespaces the @namespace rules of the sheet being read on this thread have declared so far, which its selectors
 * name by prefix and the default one of which they take.  NULL outside parser_sheet_back, so a script's selector list and
 * CSS.supports know no prefix and have no default.
 */
static PORTABLE_THREAD_LOCAL struct parser_space *parser_spaces;

/*
 * What may follow a pseudo-element in its compound (PARSER_AFTER_*), plus one, while the arguments of a logical
 * pseudo-class after one are read: each is then one compound of what may follow it.  Zero elsewhere.
 */
static PORTABLE_THREAD_LOCAL int parser_after;

/* What may follow a pseudo-element in its compound. */
#define PARSER_AFTER_NONE 0
#define PARSER_AFTER_ACTION 1
#define PARSER_AFTER_SCROLLBAR 2
#define PARSER_AFTER_SELECTION 3
#define PARSER_AFTER_TRANSITION 4
#define PARSER_AFTER_SEARCH 5
#define PARSER_AFTER_MARKER 6
#define PARSER_AFTER_BUTTON 7
#define PARSER_AFTER_PICKER 8
#define PARSER_AFTER_PART 9
#define PARSER_AFTER_SLOTTED 10

/* How a pseudo-element is written: as a name, as a function, or either way. */
#define PARSER_FORM_NAME 1
#define PARSER_FORM_FUNCTION 2

/*
 * A pseudo-element: its name, what it is (CSS_PSEUDO_ELEMENT_*), how it is written, and what may follow it.
 */
struct parser_pseudo_element_name {
	const char *name;
	int pseudo;
	int form;
	int after;
};

/*
 * The pseudo-elements: the ones this pass draws, then the ones it reads and never draws.  Any other makes the
 * selector invalid, but an unknown -webkit- one is read and never drawn (and is not supported in selector()).
 */
static const struct parser_pseudo_element_name parser_pseudo_elements[] = {
	{ "before", CSS_PSEUDO_ELEMENT_BEFORE, PARSER_FORM_NAME, PARSER_AFTER_NONE },
	{ "after", CSS_PSEUDO_ELEMENT_AFTER, PARSER_FORM_NAME, PARSER_AFTER_NONE },
	{ "view-transition", CSS_PSEUDO_ELEMENT_VT_ROOT, PARSER_FORM_NAME, PARSER_AFTER_NONE },
	{ "view-transition-group", CSS_PSEUDO_ELEMENT_VT_GROUP, PARSER_FORM_FUNCTION, PARSER_AFTER_TRANSITION },
	{ "view-transition-image-pair", CSS_PSEUDO_ELEMENT_VT_PAIR, PARSER_FORM_FUNCTION, PARSER_AFTER_TRANSITION },
	{ "view-transition-old", CSS_PSEUDO_ELEMENT_VT_OLD, PARSER_FORM_FUNCTION, PARSER_AFTER_TRANSITION },
	{ "view-transition-new", CSS_PSEUDO_ELEMENT_VT_NEW, PARSER_FORM_FUNCTION, PARSER_AFTER_TRANSITION },
	{ "details-content", CSS_PSEUDO_ELEMENT_DETAILS_CONTENT, PARSER_FORM_NAME, PARSER_AFTER_ACTION },
	{ "first-letter", CSS_PSEUDO_ELEMENT_FIRST_LETTER, PARSER_FORM_NAME, PARSER_AFTER_NONE },
	{ "first-line", CSS_PSEUDO_ELEMENT_FIRST_LINE, PARSER_FORM_NAME, PARSER_AFTER_NONE },
	{ "marker", CSS_PSEUDO_ELEMENT_MARKER, PARSER_FORM_NAME, PARSER_AFTER_NONE },
	{ "backdrop", CSS_PSEUDO_ELEMENT_BACKDROP, PARSER_FORM_NAME, PARSER_AFTER_NONE },
	{ "placeholder", CSS_PSEUDO_ELEMENT_PLACEHOLDER, PARSER_FORM_NAME, PARSER_AFTER_NONE },
	{ "selection", CSS_PSEUDO_ELEMENT_SELECTION, PARSER_FORM_NAME, PARSER_AFTER_SELECTION },
	{ "file-selector-button", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_ACTION },
	{ "cue", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME | PARSER_FORM_FUNCTION, PARSER_AFTER_ACTION },
	{ "grammar-error", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_NONE },
	{ "spelling-error", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_NONE },
	{ "target-text", CSS_PSEUDO_ELEMENT_TARGET_TEXT, PARSER_FORM_NAME, PARSER_AFTER_NONE },
	{ "highlight", CSS_PSEUDO_ELEMENT_HIGHLIGHT, PARSER_FORM_FUNCTION, PARSER_AFTER_NONE },
	{ "picker", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_FUNCTION, PARSER_AFTER_PICKER },
	{ "picker-icon", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_NONE },
	{ "checkmark", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_NONE },
	{ "scroll-marker", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_MARKER },
	{ "scroll-marker-group", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_ACTION },
	{ "scroll-button", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_FUNCTION, PARSER_AFTER_BUTTON },
	{ "column", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_NONE },
	{ "search-text", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_SEARCH },
	{ "interest-button", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_NONE },
	{ "permission-icon", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_ACTION },
	{ "-internal-media-controls-overlay-cast-button", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_ACTION },
	{ "-webkit-scrollbar", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_SCROLLBAR },
	{ "-webkit-scrollbar-button", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_SCROLLBAR },
	{ "-webkit-scrollbar-corner", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_SCROLLBAR },
	{ "-webkit-scrollbar-thumb", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_SCROLLBAR },
	{ "-webkit-scrollbar-track", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_SCROLLBAR },
	{ "-webkit-scrollbar-track-piece", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_SCROLLBAR },
	{ "-webkit-resizer", CSS_PSEUDO_ELEMENT_OTHER, PARSER_FORM_NAME, PARSER_AFTER_SCROLLBAR },
	{ "-webkit-input-placeholder", CSS_PSEUDO_ELEMENT_PLACEHOLDER, PARSER_FORM_NAME, PARSER_AFTER_ACTION },
	{ "-webkit-calendar-picker-indicator", CSS_PSEUDO_ELEMENT_CALENDAR_PICKER, PARSER_FORM_NAME, PARSER_AFTER_ACTION },
	{ "-webkit-slider-thumb", CSS_PSEUDO_ELEMENT_SLIDER_THUMB, PARSER_FORM_NAME, PARSER_AFTER_ACTION },
	{ "-webkit-slider-runnable-track", CSS_PSEUDO_ELEMENT_SLIDER_TRACK, PARSER_FORM_NAME, PARSER_AFTER_ACTION },
	{ "-webkit-progress-inner-element", CSS_PSEUDO_ELEMENT_PROGRESS_INNER, PARSER_FORM_NAME, PARSER_AFTER_ACTION },
	{ "-webkit-progress-bar", CSS_PSEUDO_ELEMENT_PROGRESS_BAR, PARSER_FORM_NAME, PARSER_AFTER_ACTION },
	{ "-webkit-progress-value", CSS_PSEUDO_ELEMENT_PROGRESS_VALUE, PARSER_FORM_NAME, PARSER_AFTER_ACTION },
	{ "-webkit-meter-inner-element", CSS_PSEUDO_ELEMENT_METER_INNER, PARSER_FORM_NAME, PARSER_AFTER_ACTION },
	{ "-webkit-meter-bar", CSS_PSEUDO_ELEMENT_METER_BAR, PARSER_FORM_NAME, PARSER_AFTER_ACTION },
	{ "-webkit-meter-optimum-value", CSS_PSEUDO_ELEMENT_METER_OPTIMUM, PARSER_FORM_NAME, PARSER_AFTER_ACTION },
	{ "-webkit-meter-suboptimum-value", CSS_PSEUDO_ELEMENT_METER_SUBOPTIMUM, PARSER_FORM_NAME, PARSER_AFTER_ACTION },
	{ "-webkit-meter-even-less-good-value", CSS_PSEUDO_ELEMENT_METER_WORST, PARSER_FORM_NAME, PARSER_AFTER_ACTION },
	{ NULL, 0, 0, 0 }
};

/* The other -webkit- pseudo-elements of form controls and media controls that selector() supports (without -webkit-). */
static const char *const parser_webkit_elements[] = {
	"file-upload-button", "calendar-picker-indicator", "color-swatch", "color-swatch-wrapper",
	"date-and-time-value", "datetime-edit", "datetime-edit-ampm-field", "datetime-edit-day-field",
	"datetime-edit-fields-wrapper", "datetime-edit-hour-field", "datetime-edit-millisecond-field",
	"datetime-edit-minute-field", "datetime-edit-month-field", "datetime-edit-second-field", "datetime-edit-text",
	"datetime-edit-week-field", "datetime-edit-year-field", "inner-spin-button", "media-controls",
	"media-controls-current-time-display", "media-controls-enclosure", "media-controls-fullscreen-button",
	"media-controls-mute-button", "media-controls-overlay-enclosure", "media-controls-overlay-play-button",
	"media-controls-panel", "media-controls-play-button", "media-controls-timeline", "media-controls-timeline-container",
	"media-controls-time-remaining-display", "media-controls-toggle-closed-captions-button",
	"media-controls-volume-slider", "media-slider-container", "media-slider-thumb", "media-text-track-container",
	"media-text-track-display", "media-text-track-region", "media-text-track-region-container", "search-cancel-button", "slider-container",
	"textfield-decoration-container", NULL
};

/*
 * A pseudo-class name and what it is.
 */
struct parser_pseudo_name {
	const char *name;
	int pseudo;
};

/*
 * The pseudo-classes this pass reads: the ones it evaluates (the states the page gives elements, :hover and the
 * focus's, among them) and the others it never matches.  Any other name makes the selector invalid.
 */
static const struct parser_pseudo_name parser_pseudo_names[] = {
	{ "root", CSS_PSEUDO_ROOT },
	{ "first-child", CSS_PSEUDO_FIRST_CHILD },
	{ "last-child", CSS_PSEUDO_LAST_CHILD },
	{ "only-child", CSS_PSEUDO_ONLY_CHILD },
	{ "empty", CSS_PSEUDO_EMPTY },
	{ "link", CSS_PSEUDO_LINK },
	{ "visited", CSS_PSEUDO_VISITED },
	{ "any-link", CSS_PSEUDO_ANY_LINK },
	{ "-webkit-any-link", CSS_PSEUDO_ANY_LINK },
	{ "first-of-type", CSS_PSEUDO_FIRST_OF_TYPE },
	{ "last-of-type", CSS_PSEUDO_LAST_OF_TYPE },
	{ "only-of-type", CSS_PSEUDO_ONLY_OF_TYPE },
	{ "disabled", CSS_PSEUDO_DISABLED },
	{ "enabled", CSS_PSEUDO_ENABLED },
	{ "checked", CSS_PSEUDO_CHECKED },
	{ "placeholder-shown", CSS_PSEUDO_PLACEHOLDER_SHOWN },
	{ "required", CSS_PSEUDO_REQUIRED },
	{ "optional", CSS_PSEUDO_OPTIONAL },
	{ "read-write", CSS_PSEUDO_READ_WRITE },
	{ "read-only", CSS_PSEUDO_READ_ONLY },
	{ "defined", CSS_PSEUDO_DEFINED },
	{ "scope", CSS_PSEUDO_SCOPE },
	{ "target", CSS_PSEUDO_TARGET },
	{ "popover-open", CSS_PSEUDO_POPOVER_OPEN },
	{ "modal", CSS_PSEUDO_MODAL },
	{ "open", CSS_PSEUDO_OPEN },
	{ "default", CSS_PSEUDO_DEFAULT },
	{ "indeterminate", CSS_PSEUDO_INDETERMINATE },
	{ "in-range", CSS_PSEUDO_IN_RANGE },
	{ "out-of-range", CSS_PSEUDO_OUT_OF_RANGE },
	{ "valid", CSS_PSEUDO_VALID },
	{ "invalid", CSS_PSEUDO_INVALID },
	{ "user-valid", CSS_PSEUDO_USER_VALID },
	{ "user-invalid", CSS_PSEUDO_USER_INVALID },
	{ "host", CSS_PSEUDO_HOST },
	{ "active-view-transition", CSS_PSEUDO_ACTIVE_VT },
	{ "hover", CSS_PSEUDO_HOVER }, { "active", CSS_PSEUDO_ACTIVE }, { "focus", CSS_PSEUDO_FOCUS },
	{ "focus-visible", CSS_PSEUDO_FOCUS_VISIBLE }, { "focus-within", CSS_PSEUDO_FOCUS_WITHIN },
	{ "autofill", CSS_PSEUDO_NEVER }, { "-webkit-autofill", CSS_PSEUDO_NEVER },
	{ "fullscreen", CSS_PSEUDO_FULLSCREEN }, { "-webkit-full-screen", CSS_PSEUDO_FULLSCREEN },
	{ "-webkit-full-screen-ancestor", CSS_PSEUDO_NEVER }, { "-webkit-full-page-media", CSS_PSEUDO_NEVER },
	{ "-webkit-drag", CSS_PSEUDO_NEVER }, { "picture-in-picture", CSS_PSEUDO_NEVER }, { "xr-overlay", CSS_PSEUDO_NEVER },
	{ "current", CSS_PSEUDO_NEVER }, { "past", CSS_PSEUDO_NEVER }, { "future", CSS_PSEUDO_NEVER },
	{ "target-current", CSS_PSEUDO_NEVER }, { "target-before", CSS_PSEUDO_NEVER }, { "target-after", CSS_PSEUDO_NEVER },
	{ "interest-source", CSS_PSEUDO_NEVER }, { "interest-target", CSS_PSEUDO_NEVER }, { "granted", CSS_PSEUDO_NEVER },
	{ "horizontal", CSS_PSEUDO_NEVER }, { "vertical", CSS_PSEUDO_NEVER }, { "decrement", CSS_PSEUDO_NEVER },
	{ "increment", CSS_PSEUDO_NEVER }, { "start", CSS_PSEUDO_NEVER }, { "end", CSS_PSEUDO_NEVER },
	{ "double-button", CSS_PSEUDO_NEVER }, { "single-button", CSS_PSEUDO_NEVER }, { "no-button", CSS_PSEUDO_NEVER },
	{ "corner-present", CSS_PSEUDO_NEVER }, { "window-inactive", CSS_PSEUDO_NEVER },
	{ "-internal-autofill-previewed", CSS_PSEUDO_NEVER }, { "-internal-autofill-selected", CSS_PSEUDO_NEVER },
	{ "-internal-native-look", CSS_PSEUDO_NATIVE_LOOK }, { "-internal-fullscreen-ancestor", CSS_PSEUDO_FULLSCREEN_ANCESTOR },
	{ "-internal-dialog-in-top-layer", CSS_PSEUDO_NEVER }, { "-internal-popover-in-top-layer", CSS_PSEUDO_NEVER },
	{ NULL, 0 }
};

/* The at-rules parser_at_rule acts on, which the at-rule() of an @supports condition holds for. */
static const char *const parser_at_names[] = {
	"import", "media", "supports", "layer", "font-face", "scope", "container", "position-try", "keyframes", "-webkit-keyframes",
	"property", "starting-style", NULL
};

/*
 * The functional pseudo-classes by their names; any other name makes the selector invalid.
 */
static const struct parser_pseudo_name parser_pseudo_functions[] = {
	{ "not", CSS_PSEUDO_NOT },
	{ "is", CSS_PSEUDO_IS },
	{ "matches", CSS_PSEUDO_IS },
	{ "-webkit-any", CSS_PSEUDO_IS },
	{ "where", CSS_PSEUDO_IS },
	{ "has", CSS_PSEUDO_HAS },
	{ "lang", CSS_PSEUDO_LANG },
	{ "dir", CSS_PSEUDO_DIR },
	{ "host", CSS_PSEUDO_HOST_FN },
	{ "host-context", CSS_PSEUDO_HOST_CONTEXT },
	{ "active-view-transition-type", CSS_PSEUDO_ACTIVE_VT_TYPE },
	{ "nth-child", CSS_PSEUDO_NTH_CHILD },
	{ "nth-last-child", CSS_PSEUDO_NTH_LAST_CHILD },
	{ "nth-of-type", CSS_PSEUDO_NTH_OF_TYPE },
	{ "nth-last-of-type", CSS_PSEUDO_NTH_LAST_OF_TYPE },
	{ "state", CSS_PSEUDO_STATE },
	{ NULL, 0 }
};

static size_t parser_skip_block(const struct css_token *tokens, size_t count, size_t index);
static size_t parser_read_block(const struct css_token *tokens, size_t count, size_t index, size_t *inner);
static int parser_block_closer(int type);
static int parser_close_value(struct wb_arena *arena, struct token_range *value);
static int parser_declaration_value(struct token_range value, int custom);
static int parser_whole_curly_decl(const struct css_token *tokens, size_t count, size_t colon, size_t *end_out);
static int parser_var_arguments(const struct css_token *tokens, size_t count, size_t index);
static int parser_attr_arguments(const struct css_token *tokens, size_t count, size_t index);
static size_t parser_skip_at_rule(const struct css_token *tokens, size_t count, size_t index);
static int parser_rules(struct parser_state *state, const struct css_token *tokens, size_t count, const struct css_media *media);
static int parser_rules_list(struct parser_state *state, const struct css_token *tokens, size_t count, const struct css_media *media);
static int parser_group(struct parser_state *state, const struct css_token *tokens, size_t count, const struct css_media *media);
static int parser_at_rule(struct parser_state *state, const struct css_token *tokens, size_t count, const struct css_media *media);
static int parser_keep_imports(struct parser_state *state);
static int parser_supports(struct parser_state *state, const struct css_token *tokens, size_t count, int *status);
static int parser_supports_group(struct parser_state *state, const struct css_token *tokens, size_t count, int *status);
static int parser_import(struct parser_state *state, const struct css_token *tokens, size_t count, size_t start);
static int parser_namespace(struct parser_state *state, const struct css_token *tokens, size_t count, const struct css_media *media);
static const struct parser_space *parser_space_find(const uint16_t *prefix, size_t length);
static void parser_space_take(struct css_simple *simple, const struct parser_space *space);
static int parser_default_space(struct css_simple *simples, size_t *made, int nested);
static int parser_font_face(struct parser_state *state, const struct css_token *tokens, size_t count, const struct css_media *media);
static int parser_keyframe_selector(const struct css_token *tokens, size_t end, int script, size_t *at, float *offset, unsigned char *range);
static int parser_keyframe_list(const struct css_token *tokens, size_t start, size_t end, int script);
static int parser_keyframes(struct parser_state *state, const struct css_token *prelude, size_t prelude_count, const struct css_token *body, size_t body_count, const struct css_media *media);
static int parser_property(struct parser_state *state, const struct css_token *prelude, size_t prelude_count, const struct css_token *body, size_t body_count, const struct css_media *media);
static int parser_initial_computed(struct wb_arena *arena, struct css_property_rule *rule);
static int parser_resolve_property_initial(struct css_sheet *sheet, struct css_property_rule *rule, css_url_resolver resolve, void *context);
static int parser_resolve_image_set(struct css_image_set *set, css_url_resolver resolve, void *context);
static int parser_resolve_declaration(struct css_declaration *declaration, css_url_resolver resolve, void *context);
static void parser_keep_base(struct css_declaration *declaration, struct vm_string *base);
static size_t parser_component_span(const struct css_token *tokens, size_t count);
static int parser_ident_disallowed_custom(const struct css_token *token);
static int parser_color_with_current(const struct css_token *tokens, size_t count, int *matched_out);
static int parser_matches_url(const struct css_token *tokens, size_t count);
static int parser_units_exact_ascii(const uint16_t *units, size_t length, const char *ascii);
static int parser_syntax_parse(struct wb_arena *arena, const uint16_t *text, size_t length, int *kind_out, const struct css_syntax_component **components_out, size_t *count_out);
static int parser_syntax_matches_single(const struct css_syntax_component *component, const struct css_token *tokens, size_t count, int *matched_out);
static int parser_value_independent(const struct css_token *tokens, size_t count, int check_dimensions);
static int parser_descriptor_important(struct token_range value);
static const struct css_token *parser_palette_name(const struct css_token *prelude, size_t prelude_count);
static int parser_palette_parse(struct vm_heap *heap, struct wb_arena *arena, const struct css_token *name_tokens, size_t name_count, const struct css_token *body, size_t body_count, struct css_palette_rule *rule, int *valid);
static int parser_palette_families(struct vm_heap *heap, struct wb_arena *arena, struct token_range value, struct vm_string ***families, size_t *family_count, int *valid);
static int parser_palette_colors(struct wb_arena *arena, struct token_range value, struct css_palette_color **colors, size_t *color_count, int *valid);
static int parser_palette_number(const struct css_token *token, uint32_t *number);
static int parser_palette_absolute(struct token_range value);
static size_t parser_palette_comma(struct token_range value, size_t start);
static int parser_position_try(struct parser_state *state, const struct css_token *prelude, size_t prelude_count, const struct css_token *body, size_t body_count);
static int parser_font_descriptor(struct parser_state *state, const struct css_token *name, const struct css_token *tokens, size_t count, struct css_font_face *face);
static int parser_font_family(struct parser_state *state, const struct css_token *tokens, size_t count, struct vm_string **family);
static int parser_font_sources(struct parser_state *state, const struct css_token *tokens, size_t count, struct css_font_face *face);
static int parser_font_weight(const struct css_token *token, int *weight);
static int parser_font_style(const struct css_token *tokens, size_t count, int *italic);
static int parser_font_ranges(struct parser_state *state, const struct css_token *tokens, size_t count, struct css_font_face *face);
static int parser_font_format(const struct css_token *format);
static int parser_font_tech_list(const struct css_token *tokens, size_t count);
static int parser_font_local(struct parser_state *state, const struct css_token *tokens, size_t count, struct vm_string **name);
static int parser_font_percentage(const struct css_token *tokens, size_t count, int normal_allowed, float *share);
static void parser_font_stretch(struct parser_state *state, const struct css_token *tokens, size_t count, struct css_font_face *face);
static int parser_font_width(struct css_parse *parse, const struct css_token *token, float *width);
static int parser_font_variations(struct parser_state *state, const struct css_token *tokens, size_t count, struct css_font_face *face);
static int parser_keep_font_faces(struct parser_state *state);
static int parser_keep_palettes(struct parser_state *state);
static int parser_keep_transitions(struct parser_state *state);
static int parser_transition_rule(struct parser_state *state, const struct css_token *prelude, size_t prelude_count, const struct css_token *body, size_t body_count, const struct css_media *media);
static int parser_transition_parse(struct vm_heap *heap, const struct css_token *body, size_t body_count, int *navigation, struct wb_vector *types, int *has_types);
static int parser_transition_types(struct vm_heap *heap, struct token_range value, struct wb_vector *types, int *valid);
static int parser_transition_word(const struct css_token *token);
static int parser_palette_rule(struct parser_state *state, const struct css_token *name_tokens, size_t name_count, const struct css_token *body, size_t body_count, const struct css_media *media);
static int parser_add_rule(struct parser_state *state, struct token_range prelude, struct token_range block, const struct css_media *media);
static uint32_t parser_selector_depth(const struct css_selector *selector);
static int parser_selectors(struct vm_heap *heap, struct wb_arena *arena, struct token_range prelude, struct css_selector **selectors, size_t *count);
static int parser_layer_name(struct parser_state *state, int parent, struct vm_string *name, const struct css_media *media, int *layer);
static int parser_layer_path(struct parser_state *state, const struct css_token *tokens, size_t count, const struct css_media *media, int *layer);
static int parser_layer_names(struct parser_state *state, const struct css_token *tokens, size_t count, const struct css_media *media);
static int parser_keep_layers(struct parser_state *state);
static int parser_scope(struct parser_state *state, const struct css_token *prelude, size_t prelude_count, const struct css_token *body, size_t body_count, const struct css_media *media);
static int parser_scope_selectors(struct parser_state *state, struct token_range range, const struct css_selector **selectors, size_t *count);
static int parser_scoped_selectors(struct parser_state *state, struct token_range prelude, struct css_selector **selectors, size_t *count);
static int parser_names_scope(const struct css_selector *selector);
static int parser_prepend_scope(struct wb_arena *arena, struct css_selector *selector, int combinator);
static size_t parser_scope_declaration(const struct css_token *tokens, size_t count, size_t index);
static int parser_scope_self(struct parser_state *state, const struct css_token *tokens, size_t count, const struct css_media *media);
static int parser_selector(struct vm_heap *heap, struct wb_arena *arena, struct token_range tokens, struct css_selector *selector);
static int parser_compound(struct vm_heap *heap, struct wb_arena *arena, const struct css_token *tokens, size_t count, size_t *index, struct css_compound *compound, uint32_t *specificity);
static int parser_type_starts(const struct css_token *token);
static int parser_type(struct vm_heap *heap, const struct css_token *tokens, size_t count, size_t *index, struct css_simple *simple, uint32_t *specificity);
static int parser_attribute(struct vm_heap *heap, const struct css_token *tokens, size_t count, struct css_simple *simple);
static int parser_pseudo(struct vm_heap *heap, struct wb_arena *arena, const struct css_token *tokens, size_t count, size_t *index, struct css_simple *simple, uint32_t *specificity);
static int parser_pseudo_element(const struct css_token *tokens, size_t count, size_t *index, struct css_simple *simple, int *after);
static int parser_after_allows(const struct css_token *token, int after);
static int parser_holds_pseudo_element(const struct css_selector *selector);
static int parser_selector_contains_has(const struct css_selector *selector);
static int parser_nth_integer(const struct css_token *token, int sign_mode, int *value);
static int parser_nth_digits(const uint16_t *text, size_t length, int *value);
static int parser_shadow_pseudo(struct vm_heap *heap, struct wb_arena *arena, const struct css_token *tokens, size_t count, size_t *index, struct css_simple *simple, uint32_t *specificity);
static int parser_type_list(struct vm_heap *heap, struct token_range arguments, struct css_simple *simple);
static int parser_view_transition_argument(struct vm_heap *heap, const struct css_token *tokens, size_t count, size_t *index, struct css_compound *compound);
static int parser_container(struct parser_state *state, const struct css_token *prelude, size_t prelude_count, const struct css_token *body, size_t body_count, const struct css_media *media);
static int parser_style_rule(struct parser_state *state, const struct css_selector *selectors, size_t selector_count, struct token_range block, const struct css_media *media, int depth);
static int parser_nested_scope(struct parser_state *state, const struct css_selector *selectors, size_t selector_count, struct token_range prelude, struct token_range body, const struct css_media *media);
static int parser_nested_selectors(struct parser_state *state, const struct css_selector *parents, size_t parent_count, struct token_range prelude, struct css_selector **selectors, size_t *count);
static int parser_prepend_nest(struct wb_arena *arena, struct css_selector *selector, const struct parser_nest *nest, int combinator);
static int parser_pseudo_arguments(struct vm_heap *heap, struct wb_arena *arena, struct token_range arguments, int relative, int forgiving, struct css_simple *simple, uint32_t *specificity);
static int parser_arguments_read(struct vm_heap *heap, struct wb_arena *arena, struct token_range arguments, int relative, int forgiving, struct css_simple *simple, uint32_t *specificity);
static int parser_nth(struct token_range arguments, int *a, int *b);
static int parser_declarations(struct vm_heap *heap, struct wb_arena *arena, struct token_range block, int keyframe, int quirks, struct css_declaration **declarations, size_t *count);
static int parser_all(struct wb_vector *list, struct token_range value, int important);
static int parser_special(struct vm_heap *heap, struct wb_arena *arena, const struct css_token *name, struct token_range value, struct css_declaration *out, size_t *made);
static int parser_substitutes_late(struct token_range value);
static int parser_measured_math(struct css_parse *parse, struct wb_arena *arena, const struct css_token *name, struct token_range value, struct css_declaration *out, size_t *made);
static double parser_measure_as_pixels(void *context, int unit, double number);
static int parser_takes_color(const struct css_token *name);
static int parser_scheme_value(const struct css_token *name, struct token_range value);
static int parser_current_value(struct token_range value);
static int parser_current_color(struct css_parse *parse, struct wb_arena *arena, const struct css_token *name, struct token_range value, struct css_declaration *out, size_t *made, int *taken);
static int parser_if_valid(const struct css_token *tokens, size_t count);
static int parser_if_condition_valid(const struct css_token *tokens, size_t count);
static int parser_keep_pending(struct wb_arena *arena, const struct css_token *name, struct token_range value, struct css_declaration *out, size_t *made);
static int parser_keep_raw(struct wb_arena *arena, struct token_range value, struct css_declaration *out);
static struct vm_string *parser_atom(struct vm_heap *heap, const struct css_token *token, int lower);
static struct token_range parser_trim(struct token_range range);
static int parser_keep_data_names(struct css_sheet *sheet, const struct css_token *tokens, size_t count);
static int parser_data_name(const struct css_token *token);
static int parser_keep_attr_names(struct css_sheet *sheet, const struct css_token *tokens, size_t count);
static void parser_note_ordered(struct css_sheet *sheet, const struct css_token *tokens, size_t count);
static size_t parser_attr_name(const struct css_token *tokens, size_t count, size_t index);

/* A sheet whose first part was parsed (css_sheet_prepare): the sheet, its tokens, and the text they came from. */
struct css_prepared {
	struct css_sheet *sheet;
	struct css_token *tokens;
	size_t count;
	const uint16_t *units;
};

static int parser_sheet_front(const uint16_t *units, size_t length, int origin, int (*stop)(void *context), void *stop_context, struct css_sheet *sheet, struct css_token **tokens, size_t *count);
static int parser_sheet_back(struct vm_heap *heap, const uint16_t *units, struct css_sheet *sheet, struct css_token *tokens, size_t count);

/*
 * Parses a style sheet into its rules.
 */
int
css_parse_sheet(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length,
	int origin,
	int quirks,
	struct css_sheet *sheet)
{
	struct css_token *tokens;
	size_t count;
	int error;

	/* The part that touches no heap, then the part that makes atoms; the tokens are not kept. */
	error = parser_sheet_front(units, length, origin, NULL, NULL, sheet, &tokens, &count);
	if (error != 0)
		return error;
	sheet->quirks = quirks;
	error = parser_sheet_back(heap, units, sheet, tokens, count);
	wb_arena_loose_free(tokens);
	return error;
}

/*
 * The first part of a sheet's parse, which touches no heap: its tokens (a
 * loose piece the caller frees once the rest is parsed, their texts in the
 * sheet's arena) and the identifiers that name attributes.  On an error no
 * tokens are left.
 */
static int
parser_sheet_front(
	const uint16_t *units,
	size_t length,
	int origin,
	int (*stop)(void *context),
	void *stop_context,
	struct css_sheet *sheet,
	struct css_token **tokens,
	size_t *count)
{
	int error;

	/* Tokenizes the text, the texts of the tokens into the sheet's arena. */
	memset(sheet, 0, sizeof(*sheet));
	sheet->holds = 1;
	wb_arena_init(&sheet->arena, 0);
	sheet->origin = origin;
	error = css_tokenize_loose(&sheet->arena, units, length, stop, stop_context, tokens, count);
	if (error != 0)
		return error;
	if (stop != NULL && stop(stop_context))
		error = ECANCELED;

	/* The identifiers that may name a data-* attribute, wherever they are. */
	if (error == 0)
		error = parser_keep_data_names(sheet, *tokens, *count);
	if (error == 0 && stop != NULL && stop(stop_context))
		error = ECANCELED;

	/* The identifiers attr() reads attributes by, wherever they are. */
	if (error == 0)
		error = parser_keep_attr_names(sheet, *tokens, *count);
	if (error == 0)
		parser_note_ordered(sheet, *tokens, *count);
	if (error != 0) {
		wb_arena_loose_free(*tokens);
		*tokens = NULL;
	}
	return error;
}

/*
 * The rest of a sheet's parse: the rules (atoms made in the heap) and their
 * index.  Nothing it keeps points into the tokens, which stay the caller's.
 */
static int
parser_sheet_back(
	struct vm_heap *heap,
	const uint16_t *units,
	struct css_sheet *sheet,
	struct css_token *tokens,
	size_t count)
{
	struct parser_state state;
	int error;

	/* Reads the rules, the ones in @media and @supports blocks too. */
	sheet->heap = heap;
	state.heap = heap;
	state.sheet = sheet;
	state.units = units;
	state.scope = NULL;
	state.container = NULL;
	state.style = NULL;
	state.layer = 0;
	state.imports_state = PARSER_IMPORTS_FIRST;
	state.spaces_over = 0;
	state.starting = 0;
	state.rules_depth = 0;
	state.scope_depth = 0;
	state.supports_depth = 0;
	wb_vector_init(&state.layers, sizeof(struct css_layer));
	wb_vector_init(&state.layer_uses, sizeof(struct css_layer_use));
	wb_vector_init(&state.import_layers, sizeof(int));
	wb_vector_init(&state.import_layer_uses, sizeof(size_t));
	wb_vector_init(&state.rules, sizeof(struct css_rule));
	wb_vector_init(&state.imports, sizeof(struct vm_string *));
	wb_vector_init(&state.import_media, sizeof(struct css_media *));
	wb_vector_init(&state.import_starts, sizeof(size_t));
	wb_vector_init(&state.font_faces, sizeof(struct css_font_face));
	wb_vector_init(&state.palettes, sizeof(struct css_sheet_palette));
	wb_vector_init(&state.transitions, sizeof(struct css_sheet_transition));
	wb_vector_init(&state.try_rules, sizeof(struct css_try_rule));
	wb_vector_init(&state.keyframes, sizeof(struct css_keyframes_rule));
	wb_vector_init(&state.properties, sizeof(struct css_property_rule));

	/* Lets the user agent's sheet alone name the pseudo-classes that are its own. */
	parser_user_agent = 0;
	if (sheet->origin == CSS_ORIGIN_USER_AGENT)
		parser_user_agent = 1;

	/* A quirks-mode document's sheet names classes and ids without case. */
	parser_fold_names = sheet->quirks;

	/* Only the sheet's own @namespace rules declare prefixes. */
	parser_spaces = NULL;

	/* Reads them. */
	error = parser_rules(&state, tokens, count, NULL);

	/* Takes the names back: nothing read after the sheet's rules may use them. */
	parser_user_agent = 0;
	parser_fold_names = 0;
	parser_spaces = NULL;
	if (error == 0)
		error = parser_keep_imports(&state);
	if (error == 0)
		error = parser_keep_layers(&state);
	if (error == 0)
		error = parser_keep_font_faces(&state);
	if (error == 0)
		error = parser_keep_palettes(&state);
	if (error == 0)
		error = parser_keep_transitions(&state);
	if (error == 0 && state.try_rules.count != 0) {
		sheet->try_rules = wb_arena_alloc(&sheet->arena, state.try_rules.count * sizeof(struct css_try_rule));
		if (sheet->try_rules == NULL)
			error = ENOMEM;
		else
			memcpy(sheet->try_rules, state.try_rules.items, state.try_rules.count * sizeof(struct css_try_rule));
		sheet->try_rule_count = state.try_rules.count;
	}
	wb_vector_release(&state.imports);
	wb_vector_release(&state.import_media);
	wb_vector_release(&state.import_starts);
	wb_vector_release(&state.font_faces);
	wb_vector_release(&state.palettes);
	wb_vector_release(&state.transitions);
	if (error == 0 && state.keyframes.count != 0) {
		sheet->keyframes = wb_arena_alloc(&sheet->arena, state.keyframes.count * sizeof(struct css_keyframes_rule));
		if (sheet->keyframes == NULL)
			error = ENOMEM;
		else
			memcpy(sheet->keyframes, state.keyframes.items, state.keyframes.count * sizeof(struct css_keyframes_rule));
		sheet->keyframe_count = state.keyframes.count;
	}
	wb_vector_release(&state.keyframes);
	if (error == 0 && state.properties.count != 0) {
		sheet->properties = wb_arena_alloc(&sheet->arena, state.properties.count * sizeof(struct css_property_rule));
		if (sheet->properties == NULL)
			error = ENOMEM;
		else
			memcpy(sheet->properties, state.properties.items, state.properties.count * sizeof(struct css_property_rule));
		sheet->property_count = state.properties.count;
	}
	wb_vector_release(&state.properties);
	wb_vector_release(&state.try_rules);
	wb_vector_release(&state.layers);
	wb_vector_release(&state.layer_uses);
	wb_vector_release(&state.import_layers);
	wb_vector_release(&state.import_layer_uses);
	if (error != 0) {
		wb_vector_release(&state.rules);
		return error;
	}

	/* Moves the rules into the arena. */
	if (state.rules.count != 0) {
		sheet->rules = wb_arena_alloc(&sheet->arena, state.rules.count * sizeof(struct css_rule));
		if (sheet->rules == NULL) {
			wb_vector_release(&state.rules);
			return ENOMEM;
		}

		/* Copies them. */
		memcpy(sheet->rules, state.rules.items, state.rules.count * sizeof(struct css_rule));
		sheet->rule_count = state.rules.count;
	}

	/* The list is no longer needed. */
	wb_vector_release(&state.rules);

	/* Files the selectors in the rule index. */
	error = css_index_build(sheet);
	if (error != 0)
		return error;

	/* Succeeded: the sheet holds its rules. */
	return 0;
}

/*
 * Parses the declarations of a style attribute (in an arena the caller
 * owns), in standard mode.
 */
int
css_parse_declarations(
	struct vm_heap *heap,
	struct wb_arena *arena,
	const uint16_t *units,
	size_t length,
	struct css_declaration **declarations,
	size_t *count)
{
	int error;

	/* Standard mode parses without quirks token rewriting. */
	error = css_parse_declarations_quirks(heap, arena, units, length, 0, declarations, count);
	if (error != 0)
		return error;

	/* Succeeded: the declarations are in the arena. */
	return 0;
}

/*
 * Parses the declarations of a style attribute (in an arena the caller
 * owns), optionally allowing quirks-mode unitless lengths and hashless colors.
 */
int
css_parse_declarations_quirks(
	struct vm_heap *heap,
	struct wb_arena *arena,
	const uint16_t *units,
	size_t length,
	int quirks,
	struct css_declaration **declarations,
	size_t *count)
{
	struct css_token *tokens;
	struct token_range block;
	size_t token_count;
	int error;

	/* Tokenizes the text. */
	error = css_tokenize(arena, units, length, &tokens, &token_count);
	if (error != 0)
		return error;

	/* Everything but the end-of-file token is one declaration block. */
	block.tokens = tokens;
	block.count = token_count - 1U;
	error = parser_declarations(heap, arena, block, 0, quirks, declarations, count);
	if (error != 0)
		return error;

	/* Succeeded: the declarations are in the arena. */
	return 0;
}

/*
 * Frees a parsed style sheet.
 */
void
css_sheet_release(
	struct css_sheet *sheet)
{
	/* Everything the sheet holds is in its arena. */
	wb_arena_release(&sheet->arena);
	sheet->rules = NULL;
	sheet->rule_count = 0;
	sheet->has_entries = NULL;
	sheet->has_entry_count = 0;
}

/*
 * Parses an author style sheet into a sheet of its own.
 */
int
css_sheet_create(
	struct css_sheet **sheet,
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length)
{
	int error;

	/* Of a document in standards mode. */
	error = css_sheet_create_quirks(sheet, heap, units, length, 0);
	return error;
}

/*
 * Parses the keyframes of a script's animation into a sheet of its own, whose
 * keyframe selectors may be any percentage.
 */
int
css_sheet_create_script(
	struct css_sheet **sheet,
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length)
{
	struct css_sheet *made;
	struct css_token *tokens;
	size_t count;
	int error;

	/* Allocates the sheet. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Parses the text into it, as a script's once the front has set it up. */
	error = parser_sheet_front(units, length, CSS_ORIGIN_AUTHOR, NULL, NULL, made, &tokens, &count);
	if (error == 0) {
		made->script = 1;
		error = parser_sheet_back(heap, units, made, tokens, count);
		wb_arena_loose_free(tokens);
	}
	if (error != 0) {
		css_sheet_release(made);
		free(made);
		return error;
	}

	/* Succeeded: the caller owns the sheet. */
	*sheet = made;
	return 0;
}

/*
 * Parses an author style sheet of a document that is in quirks mode when
 * quirks is nonzero into a sheet of its own.
 */
int
css_sheet_create_quirks(
	struct css_sheet **sheet,
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length,
	int quirks)
{
	struct css_sheet *made;
	int error;

	/* Allocates the sheet. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Parses the text into it. */
	error = css_parse_sheet(heap, units, length, CSS_ORIGIN_AUTHOR, quirks, made);
	if (error != 0) {
		css_sheet_release(made);
		free(made);
		return error;
	}

	/* Succeeded: the caller owns the sheet. */
	*sheet = made;
	return 0;
}

/*
 * Parses the first part of an author style sheet, which touches no heap, so
 * any thread may run it.  The text must stay until css_sheet_finish (or
 * css_prepared_destroy).  stop (if not NULL) is asked now and then, and once
 * it returns non-zero the work ends with ECANCELED.  Returns 0 with the
 * prepared sheet, or an error.
 */
int
css_sheet_prepare(
	const uint16_t *units,
	size_t length,
	int (*stop)(void *context),
	void *stop_context,
	struct css_prepared **prepared)
{
	struct css_prepared *made;
	int error;

	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->sheet = calloc(1, sizeof(*made->sheet));
	if (made->sheet == NULL) {
		free(made);
		return ENOMEM;
	}
	made->units = units;
	error = parser_sheet_front(units, length, CSS_ORIGIN_AUTHOR, stop, stop_context, made->sheet, &made->tokens, &made->count);
	if (error != 0) {
		css_sheet_release(made->sheet);
		free(made->sheet);
		free(made);
		return error;
	}

	/* Succeeded: the caller finishes or destroys it. */
	*prepared = made;
	return 0;
}

/*
 * Parses the rest of a prepared sheet (on the thread of the heap) into a
 * sheet the caller owns, the same as css_sheet_create would have made.  The
 * prepared sheet is freed whatever the result.
 */
int
css_sheet_finish(
	struct css_prepared *prepared,
	struct vm_heap *heap,
	int quirks,
	struct css_sheet **sheet)
{
	int error;

	prepared->sheet->quirks = quirks;
	error = parser_sheet_back(heap, prepared->units, prepared->sheet, prepared->tokens, prepared->count);
	wb_arena_loose_free(prepared->tokens);
	if (error != 0) {
		css_sheet_release(prepared->sheet);
		free(prepared->sheet);
		free(prepared);
		return error;
	}

	/* Succeeded: the caller owns the sheet. */
	*sheet = prepared->sheet;
	free(prepared);
	return 0;
}

/* Tells whether a sheet was parsed as one of a document in quirks mode. */
int
css_sheet_is_quirks(
	const struct css_sheet *sheet)
{
	return sheet->quirks;
}

/*
 * Frees a prepared sheet that is not finished.
 */
void
css_prepared_destroy(
	struct css_prepared *prepared)
{
	if (prepared == NULL)
		return;
	wb_arena_loose_free(prepared->tokens);
	css_sheet_release(prepared->sheet);
	free(prepared->sheet);
	free(prepared);
}

/*
 * Lets one holder of a sheet made by css_sheet_create go, and frees the sheet with the last one.
 */
void
css_sheet_destroy(
	struct css_sheet *sheet)
{
	/* A NULL sheet is nothing to free. */
	if (sheet == NULL)
		return;

	/* Another holder keeps it. */
	sheet->holds--;
	if (sheet->holds != 0U)
		return;

	/* Its arena, then the sheet. */
	css_sheet_release(sheet);
	free(sheet);
}

/*
 * Adds a holder of a sheet, who lets it go with css_sheet_destroy.
 */
struct css_sheet *
css_sheet_hold(
	struct css_sheet *sheet)
{
	/* The count is only touched by the thread of the heap. */
	sheet->holds++;

	/* Succeeded: the sheet stays until the new holder lets go. */
	return sheet;
}

/*
 * Tells how many holders a sheet has.
 */
unsigned
css_sheet_holds(
	const struct css_sheet *sheet)
{
	/* Succeeded: one of them may be the caller's own. */
	return sheet->holds;
}

/*
 * Tells what of a sheet reaches past the tree it is of: rules the engine finds by name or order across all of its sheets,
 * sheets it imports, and counters and quotes, whose boxes are numbered through the whole document.
 */
unsigned
css_sheet_wide(
	const struct css_sheet *sheet)
{
	unsigned wide;

	/* Each kind of thing that reaches the whole engine. */
	wide = 0U;
	if (sheet->keyframe_count != 0)
		wide |= CSS_SHEET_WIDE_KEYFRAMES;

	/* The next kind of thing. */
	if (sheet->font_face_count != 0)
		wide |= CSS_SHEET_WIDE_FONT_FACE;

	/* The next kind of thing. */
	if (sheet->property_count != 0)
		wide |= CSS_SHEET_WIDE_PROPERTY;

	/* The next kind of thing. */
	if (sheet->layer_count != 0)
		wide |= CSS_SHEET_WIDE_LAYER;

	/* The next kind of thing. */
	if (sheet->try_rule_count != 0)
		wide |= CSS_SHEET_WIDE_POSITION_TRY;

	/* The next kind of thing. */
	if (sheet->import_count != 0)
		wide |= CSS_SHEET_WIDE_IMPORT;

	/* The next kind of thing. */
	if (sheet->orders_content != 0)
		wide |= CSS_SHEET_WIDE_COUNTERS;

	/* Succeeded: what reaches past the tree, or nothing. */
	return wide;
}

/*
 * Parses a selector list as css_query_parse_quirks does for a document in standards mode.
 */
int
css_query_parse(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length,
	struct css_query **query)
{
	int error;

	/* Names keep their case. */
	error = css_query_parse_quirks(heap, units, length, 0, query);
	if (error != 0)
		return error;

	/* Succeeded: the list is the caller's. */
	return 0;
}

/*
 * Parses a selector list a script gave (querySelector, matches and
 * closest) of a document in quirks mode when quirks is nonzero.  Returns 0
 * with a list the caller frees with css_query_destroy, EINVAL when the text
 * is not a selector list (the script's SyntaxError), or ENOMEM.
 */
int
css_query_parse_quirks(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length,
	int quirks,
	struct css_query **query)
{
	struct css_query *made;
	struct css_token *tokens;
	struct token_range range;
	size_t count;
	int error;

	/* The list, with its own arena. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	wb_arena_init(&made->arena, 1024U);

	/* The text's tokens, without the end-of-file token. */
	error = css_tokenize(&made->arena, units, length, &tokens, &count);
	if (error != 0) {
		css_query_destroy(made);
		return error;
	}

	/* The last token is the end of the file. */
	if (count > 0)
		count--;

	/* The selectors, as a rule's prelude is read; nothing but whitespace is no list. */
	range.tokens = tokens;
	range.count = count;
	range = parser_trim(range);
	if (range.count == 0) {
		css_query_destroy(made);
		return EINVAL;
	}

	/* A list that does not parse is the script's syntax error. */
	parser_fold_names = quirks;
	error = parser_selectors(heap, &made->arena, range, &made->selectors, &made->count);
	parser_fold_names = 0;
	if (error != 0) {
		css_query_destroy(made);
		return error;
	}

	/* Succeeded: the list is the caller's. */
	*query = made;
	return 0;
}

/*
 * Tells whether a declaration's text ("name: value") is one this pass
 * reads, a known property with a value it takes, or a custom property
 * (the inline style of scripts keeps only those, as other browsers keep
 * only what they read).  Reports 0 with the answer in *valid, or ENOMEM.
 */
int
css_declaration_valid(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length,
	int *valid)
{
	int error;

	/* Standard mode validates without quirks token rewriting. */
	error = css_declaration_valid_quirks(heap, units, length, 0, valid);
	if (error != 0)
		return error;

	/* Succeeded: the answer is in *valid. */
	return 0;
}

/*
 * Tells whether a declaration's text ("name: value") is one this pass
 * reads, optionally allowing quirks-mode unitless lengths and hashless colors.
 * Reports 0 with the answer in *valid, or ENOMEM.
 */
int
css_declaration_valid_quirks(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length,
	int quirks,
	int *valid)
{
	struct css_declaration *declarations;
	struct wb_arena arena;
	size_t count;
	int error;

	/* The declarations, in an arena of their own. */
	*valid = 0;
	wb_arena_init(&arena, 0);
	error = css_parse_declarations_quirks(heap, &arena, units, length, quirks, &declarations, &count);
	wb_arena_release(&arena);
	if (error == ENOMEM)
		return error;

	/* Succeeded: a declaration that parses leaves at least one behind. */
	if (error == 0 && count > 0)
		*valid = 1;
	return 0;
}

/*
 * Tells whether the condition of CSS.supports() with one argument holds:
 * the text read as an @supports condition, or else read as one
 * declaration in parentheses ("color: red").  Reports 0 with the answer
 * in *holds, or ENOMEM.
 */
int
css_supports_condition(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length,
	int *holds)
{
	struct wb_arena arena;
	struct css_token *tokens;
	size_t count;
	int error;

	/* The text's tokens, in an arena of their own, without the end-of-file token. */
	*holds = 0;
	wb_arena_init(&arena, 0);
	error = css_tokenize(&arena, units, length, &tokens, &count);
	if (error != 0) {
		wb_arena_release(&arena);
		return error == ENOMEM ? error : 0;
	}
	if (count > 0)
		count--;
	error = css_supports_tokens(heap, tokens, count, holds);
	wb_arena_release(&arena);
	return error;
}

/*
 * Tells whether tokens hold as the argument of CSS.supports() or of an if() test supports() does: an @supports
 * condition, or else one declaration in parentheses.  Reports 0 with the answer in *holds, or ENOMEM.
 */
int
css_supports_tokens(
	struct vm_heap *heap,
	const struct css_token *tokens,
	size_t count,
	int *holds)
{
	struct parser_state state;
	struct css_sheet sheet;
	struct css_token *wrapped;
	int error;

	/* A condition; what a group reads (a calculation, selectors) stays in an arena of its own. */
	*holds = 0;
	memset(&sheet, 0, sizeof(sheet));
	wb_arena_init(&sheet.arena, 0);
	memset(&state, 0, sizeof(state));
	state.heap = heap;
	state.sheet = &sheet;
	error = 0;
	*holds = parser_supports(&state, tokens, count, &error);

	/* Or the tokens in parentheses: a declaration. */
	if (error == 0 && !*holds && count > 0) {
		wrapped = wb_arena_alloc(&sheet.arena, (count + 2U) * sizeof(*wrapped));
		if (wrapped == NULL) {
			error = ENOMEM;
		} else {
			memset(&wrapped[0], 0, sizeof(wrapped[0]));
			wrapped[0].type = CSS_TOKEN_OPEN_PAREN;
			memcpy(wrapped + 1, tokens, count * sizeof(*wrapped));
			memset(&wrapped[count + 1U], 0, sizeof(wrapped[0]));
			wrapped[count + 1U].type = CSS_TOKEN_CLOSE_PAREN;
			*holds = parser_supports(&state, wrapped, count + 2U, &error);
		}
	}
	wb_arena_release(&sheet.arena);
	if (error != 0)
		*holds = 0;

	/* A condition that nests too deeply only does not hold: it is no failure of the caller's. */
	if (error == EINVAL)
		return 0;

	/* Reports a condition that could not be read. */
	if (error != 0)
		return error;

	/* Succeeded: *holds has the answer. */
	return 0;
}

/*
 * Frees a selector list made by css_query_parse.
 */
void
css_query_destroy(
	struct css_query *query)
{
	/* A NULL list is nothing to free. */
	if (query == NULL)
		return;

	/* Its arena, then the list. */
	wb_arena_release(&query->arena);
	free(query);
}

/*
 * Tells how many sheets a sheet's @import rules name.
 */
size_t
css_sheet_import_count(
	const struct css_sheet *sheet)
{
	/* The number of imports. */
	return sheet->import_count;
}

/*
 * Gives the URL (an atom, as the sheet wrote it) of one of a sheet's
 * @import rules.
 */
struct vm_string *
css_sheet_import(
	const struct css_sheet *sheet,
	size_t index)
{
	/* The import's URL. */
	return sheet->imports[index];
}

/*
 * Gives where the at-keyword of one of a sheet's @import rules is in the text
 * the sheet was parsed from (a UTF-16 offset).
 */
size_t
css_sheet_import_start(
	const struct css_sheet *sheet,
	size_t index)
{
	/* The import's place. */
	return sheet->import_starts[index];
}

/*
 * Gives the media list of one of a sheet's @import rules (NULL: none, the
 * sheet applies to every medium).
 */
const struct css_media *
css_sheet_import_media(
	const struct css_sheet *sheet,
	size_t index)
{
	/* The import's list. */
	return sheet->import_media[index];
}

/*
 * Tells how many @font-face rules a sheet holds (ws074-p070).
 */
size_t
css_sheet_font_face_count(
	const struct css_sheet *sheet)
{
	/* The number of faces. */
	return sheet->font_face_count;
}

/*
 * Gives one of a sheet's @font-face rules.
 */
const struct css_font_face *
css_sheet_font_face(
	const struct css_sheet *sheet,
	size_t index)
{
	/* The face. */
	return &sheet->font_faces[index];
}

/*
 * Tells how many style rules a sheet holds.
 */
size_t
css_sheet_rule_count(
	const struct css_sheet *sheet)
{
	/* The number of rules. */
	return sheet->rule_count;
}

/* Resolves every URL option inside a parsed image-set(). */
static int
parser_resolve_image_set(
	struct css_image_set *set,
	css_url_resolver resolve,
	void *context)
{
	struct vm_string *resolved;
	size_t option;
	int error;

	/* Resolves each candidate that names a URL in place. */
	if (set == NULL)
		return 0;
	for (option = 0; option < set->count; option++) {
		if (set->options[option].url == NULL)
			continue;
		error = resolve(context, set->options[option].url, &resolved);
		if (error == ENOMEM)
			return error;
		if (error == 0)
			set->options[option].url = resolved;
	}

	/* Succeeded. */
	return 0;
}

/* Resolves the URL a declaration names (one in each entry of a multiple background's list or a filter list); one the resolver cannot resolve stays. */
static int
parser_resolve_declaration(
	struct css_declaration *declaration,
	css_url_resolver resolve,
	void *context)
{
	struct css_value *item;
	struct css_declared_filter *filter;
	struct css_cursor_images *cursors;
	struct vm_string *resolved;
	size_t entry;
	int error;

	/* A list of a multiple background carries a URL or image-set in each of its entries. */
	if (declaration->value.kind == CSS_VALUE_LAYERS && declaration->value.layers != NULL) {
		for (entry = 0; entry < declaration->value.layers->count; entry++) {
			item = &declaration->value.layers->items[entry];
			if (item->kind == CSS_VALUE_IMAGE_SET) {
				error = parser_resolve_image_set(item->image_set, resolve, context);
				if (error != 0)
					return error;
				continue;
			}
			if (item->kind != CSS_VALUE_URL || item->url == NULL)
				continue;
			error = resolve(context, item->url, &resolved);
			if (error == ENOMEM)
				return error;
			if (error == 0)
				item->url = resolved;
		}
		return 0;
	}

	/* A content value carries a URL or image-set in each of its url() items. */
	if (declaration->value.kind == CSS_VALUE_CONTENT && declaration->value.content != NULL) {
		for (entry = 0; entry < declaration->value.content->count; entry++) {
			if (declaration->value.content->items[entry].kind != CSS_CONTENT_ITEM_URL)
				continue;
			if (declaration->value.content->items[entry].image_set != NULL) {
				error = parser_resolve_image_set((struct css_image_set *)(uintptr_t)declaration->value.content->items[entry].image_set,
								 resolve,
								 context);
				if (error != 0)
					return error;
				continue;
			}
			if (declaration->value.content->items[entry].text == NULL)
				continue;
			error = resolve(context, declaration->value.content->items[entry].text, &resolved);
			if (error == ENOMEM)
				return error;
			if (error == 0)
				declaration->value.content->items[entry].text = resolved;
		}
		return 0;
	}

	/* A cursor carries a URL for each of its images. */
	if (declaration->value.kind == CSS_VALUE_CURSOR && declaration->value.cursor_images != NULL) {
		cursors = (struct css_cursor_images *)(uintptr_t)declaration->value.cursor_images;
		for (entry = 0; entry < cursors->count && entry < CSS_CURSOR_IMAGES; entry++) {
			if (cursors->urls[entry] == NULL)
				continue;
			error = resolve(context, cursors->urls[entry], &resolved);
			if (error == ENOMEM)
				return error;
			if (error == 0)
				cursors->urls[entry] = resolved;
		}
		return 0;
	}

	/* An image-set() carries URLs in its candidate options. */
	if (declaration->value.kind == CSS_VALUE_IMAGE_SET)
		return parser_resolve_image_set(declaration->value.image_set, resolve, context);

	/* A filter list carries a URL in each reference to an SVG filter. */
	if (declaration->value.kind == CSS_VALUE_FILTERS && declaration->value.filters != NULL) {
		for (entry = 0; entry < declaration->value.filters->count; entry++) {
			filter = &declaration->value.filters->filters[entry];
			if (filter->kind != CSS_FILTER_URL || filter->url == NULL)
				continue;
			error = resolve(context, filter->url, &resolved);
			if (error == ENOMEM)
				return error;
			if (error == 0)
				filter->url = resolved;
		}
		return 0;
	}

	/* An offset-path carries the URL of a reference to an SVG shape. */
	if (declaration->value.kind == CSS_VALUE_OFFSET_PATH && declaration->value.offset_path != NULL) {
		if (declaration->value.offset_path->kind != CSS_OFFSET_URL || declaration->value.offset_path->url == NULL)
			return 0;
		error = resolve(context, declaration->value.offset_path->url, &resolved);
		if (error == ENOMEM)
			return error;
		if (error == 0)
			declaration->value.offset_path->url = resolved;
		return 0;
	}

	/* Only a URL value is resolved. */
	if (declaration->value.kind != CSS_VALUE_URL || declaration->value.url == NULL)
		return 0;

	/* The resolver's URL replaces the written one. */
	error = resolve(context, declaration->value.url, &resolved);
	if (error == ENOMEM)
		return error;
	if (error == 0)
		declaration->value.url = resolved;
	return 0;
}

/*
 * Resolves every URL the sheet's declarations name (those of its keyframes too, and its imports)
 * with the caller's resolver, so that they no longer depend on where the
 * sheet came from.  A declaration whose value is known only per element (one
 * with var(), and a custom property) keeps base for that time.
 */
int
css_sheet_resolve_urls(
	struct css_sheet *sheet,
	struct vm_string *base,
	css_url_resolver resolve,
	void *context)
{
	struct css_keyframe *frame;
	struct vm_string *resolved;
	size_t rule;
	size_t position;
	size_t entry;
	int error;

	/* The declarations of every rule. */
	for (rule = 0; rule < sheet->rule_count; rule++) {
		for (position = 0; position < sheet->rules[rule].declaration_count; position++) {
			parser_keep_base(&sheet->rules[rule].declarations[position], base);
			error = parser_resolve_declaration(&sheet->rules[rule].declarations[position], resolve, context);
			if (error != 0)
				return error;
		}
	}

	/* The declarations of every keyframe. */
	for (rule = 0; rule < sheet->keyframe_count; rule++) {
		for (entry = 0; entry < sheet->keyframes[rule].frame_count; entry++) {
			frame = &sheet->keyframes[rule].frames[entry];
			for (position = 0; position < frame->declaration_count; position++) {
				parser_keep_base(&frame->declarations[position], base);
				error = parser_resolve_declaration(&frame->declarations[position], resolve, context);
				if (error != 0)
					return error;
			}
		}
	}

	/* The imports. */
	for (position = 0; position < sheet->import_count; position++) {
		error = resolve(context, sheet->imports[position], &resolved);
		if (error == ENOMEM)
			return error;
		if (error == 0)
			sheet->imports[position] = resolved;
	}

	/* The sources of the @font-face rules (a local() source's name is no URL). */
	for (rule = 0; rule < sheet->font_face_count; rule++) {
		for (position = 0; position < sheet->font_faces[rule].source_count; position++) {
			if (sheet->font_faces[rule].formats[position] == CSS_FONT_FORMAT_LOCAL)
				continue;
			error = resolve(context, sheet->font_faces[rule].sources[position], &resolved);
			if (error == ENOMEM)
				return error;
			if (error == 0)
				sheet->font_faces[rule].sources[position] = resolved;
		}
	}

	/* The URL initial values of @property and CSS.registerProperty rules. */
	for (rule = 0; rule < sheet->property_count; rule++) {
		error = parser_resolve_property_initial(sheet, &sheet->properties[rule], resolve, context);
		if (error != 0)
			return error;
	}

	/* Succeeded: the URLs are resolved. */
	return 0;
}

/* Keeps where a declaration was written when its value is known only per element. */
static void
parser_keep_base(
	struct css_declaration *declaration,
	struct vm_string *base)
{
	/* Only a var() declaration and a custom property end with values resolved later. */
	if (declaration->property == CSS_PROP_PENDING || declaration->property == CSS_PROP_CUSTOM)
		declaration->base = base;
}

/* Resolves relative <url> and <image> tokens inside a registered property's initial value. */
static int
parser_resolve_property_initial(
	struct css_sheet *sheet,
	struct css_property_rule *rule,
	css_url_resolver resolve,
	void *context)
{
	int takes_url;

	/* Only a syntax that takes URLs has any. */
	if (sheet->heap == NULL || rule->initial == NULL || rule->initial_count == 0U)
		return 0;
	takes_url = css_property_rule_takes_url(rule);
	if (!takes_url)
		return 0;
	return css_resolve_token_urls(sheet->heap, &sheet->arena, &rule->initial, rule->initial_count, resolve, context);
}

/* Tells whether a registered property's syntax takes a URL (<url> or <image>). */
int
css_property_rule_takes_url(
	const struct css_property_rule *rule)
{
	size_t branch;

	/* The universal syntax keeps what was written. */
	if (rule->syntax == CSS_SYNTAX_ANY)
		return 0;
	if (rule->syntax == CSS_SYNTAX_URL || rule->syntax == CSS_SYNTAX_IMAGE)
		return 1;
	for (branch = 0U; branch < rule->component_count; branch++) {
		if (rule->components[branch].kind == CSS_SYNTAX_URL || rule->components[branch].kind == CSS_SYNTAX_IMAGE)
			return 1;
	}
	return 0;
}

/*
 * Makes the URLs of a list of tokens (url() tokens and url() of a string)
 * absolute with resolve: *tokens is replaced by a copy in the arena when one
 * changes, its new texts in the arena too.
 */
int
css_resolve_token_urls(
	struct vm_heap *heap,
	struct wb_arena *arena,
	const struct css_token **tokens,
	size_t count,
	css_url_resolver resolve,
	void *context)
{
	struct css_token *copy;
	struct vm_string *raw;
	struct vm_string *resolved;
	struct wb_units units;
	uint16_t *kept;
	size_t index;
	size_t target;
	int is_url_fn;
	int error;

	/* Copies the token array on demand so resolved URLs stay in the arena. */
	copy = NULL;
	for (index = 0U; index < count; index++) {
		target = count;
		is_url_fn = 0;
		if ((*tokens)[index].type == CSS_TOKEN_FUNCTION)
			is_url_fn = css_ident_equal(&(*tokens)[index], "url");
		if ((*tokens)[index].type == CSS_TOKEN_URL) {
			target = index;
		} else if (is_url_fn) {
			target = index + 1U;
			while (target < count && (*tokens)[target].type == CSS_TOKEN_WHITESPACE)
				target++;
			if (target >= count || (*tokens)[target].type != CSS_TOKEN_STRING)
				target = count;
		}
		if (target >= count)
			continue;

		/* Allocates a fixed string so a GC inside the resolver cannot relocate it. */
		raw = vm_string_fixed_units(heap, (*tokens)[target].text, (*tokens)[target].length);
		if (raw == NULL)
			return ENOMEM;
		resolved = NULL;
		error = resolve(context, raw, &resolved);
		if (error == ENOMEM)
			return error;
		if (error != 0 || resolved == NULL)
			continue;
		wb_units_init(&units);
		error = vm_string_append_units(resolved, &units);
		if (error != 0) {
			wb_units_release(&units);
			return error;
		}
		if (copy == NULL) {
			copy = wb_arena_alloc(arena, count * sizeof(*copy));
			if (copy == NULL) {
				wb_units_release(&units);
				return ENOMEM;
			}
			memcpy(copy, *tokens, count * sizeof(*copy));
			*tokens = copy;
		}
		kept = wb_arena_alloc(arena, (units.length > 0U ? units.length : 1U) * sizeof(*kept));
		if (kept == NULL) {
			wb_units_release(&units);
			return ENOMEM;
		}
		if (units.length > 0U)
			memcpy(kept, units.data, units.length * sizeof(*kept));
		copy[target].text = kept;
		copy[target].length = units.length;
		wb_units_release(&units);
	}
	return 0;
}

/*
 * Tells whether a token's text is an ASCII word, ignoring ASCII case.
 */
int
css_ident_equal(
	const struct css_token *token,
	const char *ascii)
{
	int same;

	/* Compares the text. */
	same = css_units_equal_ascii(token->text, token->length, ascii);

	/* Reports the answer. */
	return same;
}

/*
 * Tells whether UTF-16 units are an ASCII word, ignoring ASCII case.
 */
int
css_units_equal_ascii(
	const uint16_t *units,
	size_t length,
	const char *ascii)
{
	uint16_t unit;
	size_t index;

	/* Compares unit by unit, folding ASCII upper case. */
	for (index = 0; index < length; index++) {
		if (ascii[index] == '\0')
			return 0;
		unit = units[index];
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + 0x20U);
		if (unit != (unsigned char)ascii[index])
			return 0;
	}

	/* The word must end where the units do. */
	if (ascii[length] != '\0')
		return 0;

	/* The two are equal. */
	return 1;
}

/* The token that closes a block a token opens (a function, parenthesis, bracket or brace), or -1. */
static int
parser_block_closer(
	int type)
{
	if (type == CSS_TOKEN_FUNCTION || type == CSS_TOKEN_OPEN_PAREN)
		return CSS_TOKEN_CLOSE_PAREN;
	if (type == CSS_TOKEN_OPEN_SQUARE)
		return CSS_TOKEN_CLOSE_SQUARE;
	if (type == CSS_TOKEN_OPEN_CURLY)
		return CSS_TOKEN_CLOSE_CURLY;
	return -1;
}

/* Skips a block that starts at index to just past the token that closes it (parser_read_block). */
static size_t
parser_skip_block(
	const struct css_token *tokens,
	size_t count,
	size_t index)
{
	size_t inner;
	size_t end;

	/* What is inside it is not asked for. */
	end = parser_read_block(tokens, count, index, &inner);
	return end;
}

/*
 * Skips a block that starts at index (a function, parenthesis, bracket or
 * brace) to just past the token that closes it: a closing token of
 * another kind belongs to the block (blocks nested deeper than
 * PARSER_NEST_MAX close at any closing token).  inner gets the number of
 * tokens between the two: all the rest for a block the end closes, whose last
 * token belongs to it whatever it is.
 */
static size_t
parser_read_block(
	const struct css_token *tokens,
	size_t count,
	size_t index,
	size_t *inner)
{
	int closers[PARSER_NEST_MAX];
	size_t start;
	size_t depth;
	int closer;
	int type;

	/* Each block opened waits for its own closing token. */
	start = index;
	*inner = 0;
	depth = 0;
	while (index < count) {
		type = tokens[index].type;
		if (type == CSS_TOKEN_EOF)
			break;
		index++;
		closer = parser_block_closer(type);
		if (closer >= 0) {
			if (depth < PARSER_NEST_MAX)
				closers[depth] = closer;
			depth++;
		} else if (depth > PARSER_NEST_MAX) {
			/* What this block waits for was not kept: any closing token ends it. */
			if (type == CSS_TOKEN_CLOSE_PAREN || type == CSS_TOKEN_CLOSE_SQUARE || type == CSS_TOKEN_CLOSE_CURLY)
				depth--;
		} else if (depth > 0 && closers[depth - 1U] == type) {
			depth--;
		}

		/* The block is closed (a token that opens none is passed alone). */
		if (depth == 0) {
			if (index > start + 1U)
				*inner = index - start - 2U;
			return index;
		}
	}

	/* The block runs to the end. */
	if (index > start + 1U)
		*inner = index - start - 1U;
	return index;
}

/*
 * Returns the index immediately after the balanced CSS block starting at tokens[index],
 * or index + 1 when tokens[index] does not open a block.
 */
size_t
css_skip_block(
	const struct css_token *tokens,
	size_t count,
	size_t index)
{
	size_t end;

	/* Delegates to the sheet parser's balanced block scanner. */
	end = parser_skip_block(tokens, count, index);

	/* Succeeded: reports the index immediately after the block. */
	return end;
}

/*
 * Tells whether the tokens of a custom property's value (custom nonzero) or
 * of a standard property with late substitution (custom zero) are allowed:
 * no bad string or URL, no closing token that closes no block, no "!" outside
 * blocks, and for a standard property a top-level "{}" block only when that
 * block is the entire value.
 */
static int
parser_declaration_value(
	struct token_range value,
	int custom)
{
	int closers[PARSER_NEST_MAX];
	size_t depth;
	size_t index;
	size_t block_end;
	int closer;
	int type;
	int valid_var;
	int valid_attr;

	/* Inspects each token while tracking open delimiters. */
	depth = 0;
	for (index = 0; index < value.count; index++) {
		type = value.tokens[index].type;
		if (type == CSS_TOKEN_BAD_STRING || type == CSS_TOKEN_BAD_URL)
			return 0;
		if (type == CSS_TOKEN_DELIM && value.tokens[index].delim == '!' && depth == 0)
			return 0;
		if (type == CSS_TOKEN_FUNCTION && css_ident_equal(&value.tokens[index], "var")) {
			valid_var = parser_var_arguments(value.tokens, value.count, index);
			if (!valid_var)
				return 0;
		}
		if (type == CSS_TOKEN_FUNCTION && css_ident_equal(&value.tokens[index], "attr")) {
			valid_attr = parser_attr_arguments(value.tokens, value.count, index);
			if (!valid_attr)
				return 0;
		}

		/* A standard property allows a top-level brace block only as its whole value. */
		if (!custom && type == CSS_TOKEN_OPEN_CURLY && depth == 0) {
			if (index != 0)
				return 0;
			block_end = parser_skip_block(value.tokens, value.count, index);
			if (block_end < value.count)
				return 0;
		}
		closer = parser_block_closer(type);
		if (closer >= 0) {
			if (depth < PARSER_NEST_MAX)
				closers[depth] = closer;
			depth++;
		} else if (type == CSS_TOKEN_CLOSE_PAREN || type == CSS_TOKEN_CLOSE_SQUARE || type == CSS_TOKEN_CLOSE_CURLY) {
			if (depth == 0 || (depth <= PARSER_NEST_MAX && closers[depth - 1U] != type))
				return 0;
			depth--;
		}
	}

	/* Succeeded: blocks the end leaves open are closed by it. */
	return 1;
}

/* Tells whether a standard declaration whose colon is at colon has a single top-level brace block as its whole value. */
static int
parser_whole_curly_decl(
	const struct css_token *tokens,
	size_t count,
	size_t colon,
	size_t *end_out)
{
	size_t pos;
	size_t close;
	size_t bang;
	int is_important;

	/* Expects a top-level opening brace immediately after the colon and whitespace. */
	pos = colon + 1U;
	while (pos < count && tokens[pos].type == CSS_TOKEN_WHITESPACE)
		pos++;
	if (pos >= count || tokens[pos].type != CSS_TOKEN_OPEN_CURLY)
		return 0;

	/* Skips the single brace block and any trailing whitespace or !important. */
	close = parser_skip_block(tokens, count, pos);
	pos = close;
	while (pos < count && tokens[pos].type == CSS_TOKEN_WHITESPACE)
		pos++;
	if (pos < count && tokens[pos].type == CSS_TOKEN_DELIM && tokens[pos].delim == '!') {
		bang = pos + 1U;
		while (bang < count && tokens[bang].type == CSS_TOKEN_WHITESPACE)
			bang++;
		if (bang < count && tokens[bang].type == CSS_TOKEN_IDENT) {
			is_important = css_ident_equal(&tokens[bang], "important");
			if (is_important) {
				pos = bang + 1U;
				while (pos < count && tokens[pos].type == CSS_TOKEN_WHITESPACE)
					pos++;
			}
		}
	}

	/* Accepts only when nothing follows the block before the semicolon or end of block. */
	if (pos >= count) {
		*end_out = count;
		return 1;
	}
	if (tokens[pos].type == CSS_TOKEN_SEMICOLON) {
		*end_out = pos + 1U;
		return 1;
	}

	/* Other tokens follow the brace block, so this is not a whole-value block declaration. */
	return 0;
}

/*
 * Tells whether a var() function's arguments start with a custom property
 * name (-- followed by at least one character) and then end or have a comma
 * before the fallback value.
 */
static int
parser_var_arguments(
	const struct css_token *tokens,
	size_t count,
	size_t index)
{
	size_t pos;
	size_t limit;
	size_t end;

	/* Finds the closing parenthesis of this var(). */
	end = parser_skip_block(tokens, count, index);
	limit = end;
	if (end > index + 1U && tokens[end - 1U].type == CSS_TOKEN_CLOSE_PAREN)
		limit = end - 1U;

	/* Skips leading white space before the custom property name. */
	pos = index + 1U;
	while (pos < limit && tokens[pos].type == CSS_TOKEN_WHITESPACE)
		pos++;
	if (pos >= limit || tokens[pos].type != CSS_TOKEN_IDENT)
		return 0;
	if (tokens[pos].length <= 2U || tokens[pos].text[0] != '-' || tokens[pos].text[1] != '-')
		return 0;

	/* After the name, only optional white space and either the end or a comma may follow. */
	pos++;
	while (pos < limit && tokens[pos].type == CSS_TOKEN_WHITESPACE)
		pos++;
	if (pos < limit && tokens[pos].type != CSS_TOKEN_COMMA)
		return 0;

	return 1;
}

/*
 * Checks the arguments of the attr() at tokens[index]: a name, then at most
 * one of type(<syntax>), raw-string, number, a unit's name or %, then a
 * comma and a fallback or the end.  0 for another form, which makes the
 * declaration none.
 */
static int
parser_attr_arguments(
	const struct css_token *tokens,
	size_t count,
	size_t index)
{
	const struct css_syntax_component *components;
	struct wb_arena scratch;
	size_t components_count;
	size_t part;
	size_t pos;
	size_t limit;
	size_t end;
	size_t close;
	int kind;
	int error;
	int valid;

	/* Finds the closing parenthesis of this attr(). */
	end = parser_skip_block(tokens, count, index);
	limit = end;
	if (end > index + 1U && tokens[end - 1U].type == CSS_TOKEN_CLOSE_PAREN)
		limit = end - 1U;

	/* The attribute's name. */
	pos = index + 1U;
	while (pos < limit && tokens[pos].type == CSS_TOKEN_WHITESPACE)
		pos++;
	if (pos >= limit || tokens[pos].type != CSS_TOKEN_IDENT)
		return 0;
	pos++;
	while (pos < limit && tokens[pos].type == CSS_TOKEN_WHITESPACE)
		pos++;

	/* The type, which is a syntax in type() read as @property reads one (but no URL), a unit's name or %. */
	if (pos < limit && tokens[pos].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[pos], "type")) {
		close = parser_skip_block(tokens, limit, pos);
		if (close > pos + 1U && tokens[close - 1U].type == CSS_TOKEN_CLOSE_PAREN)
			close--;
		wb_arena_init(&scratch, 256U);
		error = css_syntax_parse_tokens(&scratch, tokens + pos + 1U, close - pos - 1U, &kind, &components, &components_count);
		valid = error == 0 || error == ENOMEM;
		for (part = 0; error == 0 && valid && part < components_count; part++) {
			if (components[part].kind == CSS_SYNTAX_URL)
				valid = 0;
		}
		if (error == 0 && kind == CSS_SYNTAX_URL)
			valid = 0;
		wb_arena_release(&scratch);
		if (!valid)
			return 0;
		pos = parser_skip_block(tokens, limit, pos);
	} else if (pos < limit && (tokens[pos].type == CSS_TOKEN_IDENT || (tokens[pos].type == CSS_TOKEN_DELIM && tokens[pos].delim == '%'))) {
		pos++;
	}

	/* Then the end or a comma, whatever the fallback after it is. */
	while (pos < limit && tokens[pos].type == CSS_TOKEN_WHITESPACE)
		pos++;
	return pos >= limit || tokens[pos].type == CSS_TOKEN_COMMA;
}

/* Skips an at-rule: to its semicolon, or past its block. */
static size_t
parser_skip_at_rule(
	const struct css_token *tokens,
	size_t count,
	size_t index)
{
	/* Moves past the at-keyword, then to the end of the rule. */
	index++;
	while (index < count && tokens[index].type != CSS_TOKEN_EOF) {
		if (tokens[index].type == CSS_TOKEN_SEMICOLON)
			return index + 1U;
		if (tokens[index].type == CSS_TOKEN_OPEN_CURLY)
			return parser_skip_block(tokens, count, index);
		if (tokens[index].type == CSS_TOKEN_OPEN_PAREN || tokens[index].type == CSS_TOKEN_OPEN_SQUARE ||
		    tokens[index].type == CSS_TOKEN_FUNCTION) {
			index = parser_skip_block(tokens, count, index);
			continue;
		}

		/* Anything else belongs to the rule. */
		index++;
	}

	/* The rule ran to the end. */
	return index;
}

/*
 * Reads a list of rules (a whole sheet, or the block of an @media or
 * @supports rule) into the state; media is the list the rules are nested
 * in (NULL at the top).  A rule that does not parse is dropped, and so
 * are the rules of a list nested deeper than PARSER_RULES_DEPTH_MAX.
 */
static int
parser_rules(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	const struct css_media *media)
{
	int error;

	/* Drops rules nested deeper than any sheet nests them. */
	if (state->rules_depth >= PARSER_RULES_DEPTH_MAX)
		return 0;

	/* Reads the list, one level deeper. */
	state->rules_depth++;
	error = parser_rules_list(state, tokens, count, media);
	state->rules_depth--;

	/* Propagates a failed read. */
	if (error != 0)
		return error;

	/* Succeeded: the list is read. */
	return 0;
}

/*
 * Reads the block of an at-rule that groups rules: a list of rules, or, for an at-rule nested in a style rule, more declarations
 * and nested rules of that rule.  A block nested deeper than PARSER_RULES_DEPTH_MAX is dropped.
 */
static int
parser_group(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	const struct css_media *media)
{
	const struct parser_style *style;
	struct token_range block;
	int error;

	/* A list of rules. */
	style = state->style;
	if (style == NULL) {
		error = parser_rules(state, tokens, count, media);
		return error;
	}

	/* Drops what is nested deeper than any sheet nests it. */
	if (state->rules_depth >= PARSER_RULES_DEPTH_MAX)
		return 0;

	/* More of the style rule, one level deeper. */
	block.tokens = tokens;
	block.count = count;
	state->rules_depth++;
	error = parser_style_rule(state, style->selectors, style->selector_count, block, media, style->depth);
	state->rules_depth--;
	return error;
}

/* Reads the rules of a list for parser_rules(), which counts its level. */
static int
parser_rules_list(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	const struct css_media *media)
{
	struct token_range prelude;
	struct token_range block;
	size_t index;
	size_t start;
	size_t end;
	int error;

	/* Reads rule after rule. */
	index = 0;
	while (index < count && tokens[index].type != CSS_TOKEN_EOF) {
		/* Whitespace and the HTML comment markers between rules are skipped. */
		if (tokens[index].type == CSS_TOKEN_WHITESPACE ||
		    tokens[index].type == CSS_TOKEN_CDO ||
		    tokens[index].type == CSS_TOKEN_CDC) {
			index++;
			continue;
		}

		/* An at-rule runs to its semicolon or past its block. */
		if (tokens[index].type == CSS_TOKEN_AT_KEYWORD) {
			end = parser_skip_at_rule(tokens, count, index);
			error = parser_at_rule(state, tokens + index, end - index, media);
			if (error == ENOMEM)
				return error;
			index = end;
			continue;
		}

		/* Inside @scope, a declaration (a name and a colon, ending before any block) applies to the scope's root. */
		if (state->scope != NULL) {
			end = parser_scope_declaration(tokens, count, index);
			if (end > index) {
				error = parser_scope_self(state, tokens + index, end - index, media);
				if (error == ENOMEM)
					return error;
				index = end;
				continue;
			}
		}

		/* A qualified rule: the prelude up to the block, then the block. */
		start = index;
		while (index < count && tokens[index].type != CSS_TOKEN_OPEN_CURLY && tokens[index].type != CSS_TOKEN_EOF) {
			if (tokens[index].type == CSS_TOKEN_OPEN_PAREN || tokens[index].type == CSS_TOKEN_OPEN_SQUARE ||
			    tokens[index].type == CSS_TOKEN_FUNCTION) {
				index = parser_skip_block(tokens, count, index);
				continue;
			}

			/* Anything else is part of the prelude. */
			index++;
		}

		/* A prelude without a block ends the list. */
		if (index >= count || tokens[index].type == CSS_TOKEN_EOF)
			break;
		prelude.tokens = tokens + start;
		prelude.count = index - start;
		end = parser_read_block(tokens, count, index, &block.count);
		block.tokens = tokens + index + 1U;
		index = end;

		/* Adds the rule (a rule that does not parse is dropped). */
		error = parser_add_rule(state, prelude, block, media);
		if (error == ENOMEM)
			return error;
	}

	/* Succeeded: the list's rules are read. */
	return 0;
}

/*
 * Tells whether tokens are a layer's name: identifiers joined by dots with nothing between them (whitespace may be around the
 * whole).
 */
int
css_layer_name_valid(
	const struct css_token *tokens,
	size_t count)
{
	struct token_range range;
	size_t index;

	/* The whitespace around the whole name does not count. */
	range.tokens = tokens;
	range.count = count;
	range = parser_trim(range);

	/* A name has one more word than dots: an odd number of tokens. */
	if (range.count % 2U == 0)
		return 0;

	/* The words are at the even places, the dots between them. */
	for (index = 0; index < range.count; index++) {
		/* An odd place holds a dot. */
		if (index % 2U != 0) {
			if (range.tokens[index].type != CSS_TOKEN_DELIM)
				return 0;
			if (range.tokens[index].delim != '.')
				return 0;
			continue;
		}

		/* An even place holds a word. */
		if (range.tokens[index].type != CSS_TOKEN_IDENT)
			return 0;
	}

	/* Every word and every dot is in its place. */
	return 1;
}

/*
 * Names one layer in another (parent; 0 for none): the one of the name the sheet has there, or a new one (always a new one
 * without a name), and notes the place that names it under its media list.  A layer already named under no media list has its
 * place in the order whatever names it later, so that is not noted.
 */
static int
parser_layer_name(
	struct parser_state *state,
	int parent,
	struct vm_string *name,
	const struct css_media *media,
	int *layer)
{
	struct css_layer *layers;
	struct css_layer made;
	struct css_layer_use use;
	size_t index;
	int error;

	/* The layer the sheet has there (an anonymous one is never one it has). */
	layers = state->layers.items;
	index = state->layers.count;
	if (name != NULL) {
		for (index = 0; index < state->layers.count; index++) {
			if (layers[index].parent == parent && layers[index].name == name)
				break;
		}
	}

	/* A new one is added at the end. */
	if (index == state->layers.count) {
		made.name = name;
		made.parent = parent;
		made.settled = 0;
		error = wb_vector_push(&state->layers, &made);
		if (error != 0)
			return error;
	}
	*layer = (int)index + 1;

	/* The place, unless an earlier one under no media list names it. */
	layers = state->layers.items;
	if (layers[index].settled)
		return 0;

	/* A place under no media list settles it. */
	if (media == NULL)
		layers[index].settled = 1;

	/* Notes the place. */
	use.layer = *layer;
	use.media = media;
	error = wb_vector_push(&state->layer_uses, &use);
	if (error != 0)
		return error;

	/* Succeeded: the layer is named. */
	return 0;
}

/* Names the layers of a path that is a layer's name (css_layer_name_valid), from the outermost, under the layer being read; reports the last. */
static int
parser_layer_path(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	const struct css_media *media,
	int *layer)
{
	struct vm_string *name;
	size_t index;
	int error;

	/* Each word in the layer of the one before it. */
	*layer = state->layer;
	for (index = 0; index < count; index++) {
		if (tokens[index].type != CSS_TOKEN_IDENT)
			continue;
		name = css_atom_from_units(state->heap, tokens[index].text, tokens[index].length);
		if (name == NULL)
			return ENOMEM;
		error = parser_layer_name(state, *layer, name, media, layer);
		if (error != 0)
			return error;
	}

	/* Succeeded: the path is named. */
	return 0;
}

/* Names the layers of an @layer statement (comma separated names), in the order given; one bad name drops the statement. */
static int
parser_layer_names(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	const struct css_media *media)
{
	size_t start;
	size_t at;
	int valid;
	int layer;
	int error;

	/* Without its semicolon. */
	if (count != 0 && tokens[count - 1U].type == CSS_TOKEN_SEMICOLON)
		count--;

	/* A bad name drops the whole statement, so every name is looked at before any is named. */
	start = 0;
	for (at = 0; at <= count; at++) {
		if (at < count && tokens[at].type != CSS_TOKEN_COMMA)
			continue;
		valid = css_layer_name_valid(tokens + start, at - start);
		if (!valid)
			return 0;
		start = at + 1U;
	}

	/* A statement after an @import ends the place for more. */
	if (state->imports_state == PARSER_IMPORTS_SEEN)
		state->imports_state = PARSER_IMPORTS_OVER;

	/* Names them in the order given. */
	start = 0;
	for (at = 0; at <= count; at++) {
		if (at < count && tokens[at].type != CSS_TOKEN_COMMA)
			continue;
		error = parser_layer_path(state, tokens + start, at - start, media, &layer);
		if (error != 0)
			return error;
		start = at + 1U;
	}

	/* Succeeded: the layers are named. */
	return 0;
}

/* Moves the layers, the places that name them and what the @import rules have of them into the sheet's arena. */
static int
parser_keep_layers(
	struct parser_state *state)
{
	struct css_sheet *sheet;

	/* A sheet that names no layer keeps nothing. */
	sheet = state->sheet;
	if (state->layers.count == 0)
		return 0;

	/* The layers and the places. */
	sheet->layers = wb_arena_alloc(&sheet->arena, state->layers.count * sizeof(struct css_layer));
	sheet->layer_uses = wb_arena_alloc(&sheet->arena, state->layer_uses.count * sizeof(struct css_layer_use));
	if (sheet->layers == NULL || sheet->layer_uses == NULL)
		return ENOMEM;
	memcpy(sheet->layers, state->layers.items, state->layers.count * sizeof(struct css_layer));

	/* The places are kept with them. */
	memcpy(sheet->layer_uses, state->layer_uses.items, state->layer_uses.count * sizeof(struct css_layer_use));
	sheet->layer_count = state->layers.count;
	sheet->layer_use_count = state->layer_uses.count;

	/* What each @import has of them. */
	if (state->imports.count == 0)
		return 0;
	sheet->import_layers = wb_arena_alloc(&sheet->arena, state->imports.count * sizeof(int));
	sheet->import_layer_uses = wb_arena_alloc(&sheet->arena, state->imports.count * sizeof(size_t));
	if (sheet->import_layers == NULL || sheet->import_layer_uses == NULL)
		return ENOMEM;
	memcpy(sheet->import_layers, state->import_layers.items, state->imports.count * sizeof(int));
	memcpy(sheet->import_layer_uses, state->import_layer_uses.items, state->imports.count * sizeof(size_t));

	/* Succeeded: the sheet has its layers. */
	return 0;
}

/*
 * Reads one at-rule (its tokens from the at-keyword to its semicolon or
 * the end of its block): @import before the style rules, the rules of an
 * @media block under its media list, of an @supports block whose
 * condition holds, and of an @layer block, and an @font-face rule's
 * descriptors; any other at-rule is skipped.
 */
static int
parser_at_rule(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	const struct css_media *media)
{
	struct css_media *nested;
	struct token_range prelude;
	struct token_range body;
	size_t open;
	size_t body_count;
	int layer;
	int outer_layer;
	int is_media;
	int is_supports;
	int is_layer;
	int is_import;
	int is_font_face;
	int is_scope;
	int is_container;
	int is_try;
	int is_keyframes;
	int is_property;
	int is_starting;
	int is_palette;
	int is_transition;
	int is_kept;
	int is_namespace;
	int outer_starting;
	int holds;
	int valid;
	int error;

	/* An @import counts only at the top, before the style rules and blocks and not after an @layer statement that follows an @import. */
	is_import = css_ident_equal(&tokens[0], "import");
	if (is_import) {
		if (state->rules.count != 0 ||
		    media != NULL ||
		    state->imports_state == PARSER_IMPORTS_OVER)
			return 0;
		state->imports_state = PARSER_IMPORTS_SEEN;
		error = parser_import(state, tokens + 1, count - 1U, tokens[0].source_start);
		if (error == ENOMEM)
			return error;
		return 0;
	}

	/* An @namespace declares a prefix, or the default namespace, of the selectors read after it. */
	is_namespace = css_ident_equal(&tokens[0], "namespace");
	if (is_namespace) {
		error = parser_namespace(state, tokens + 1, count - 1U, media);
		if (error == ENOMEM)
			return error;
		return 0;
	}

	/* The rest that matter have a block: its opening brace, which one in parentheses before it is not. */
	is_media = css_ident_equal(&tokens[0], "media");
	is_supports = css_ident_equal(&tokens[0], "supports");
	is_layer = css_ident_equal(&tokens[0], "layer");
	is_font_face = css_ident_equal(&tokens[0], "font-face");
	is_scope = css_ident_equal(&tokens[0], "scope");
	is_container = css_ident_equal(&tokens[0], "container");
	is_try = css_ident_equal(&tokens[0], "position-try");
	is_keyframes = css_ident_equal(&tokens[0], "keyframes") || css_ident_equal(&tokens[0], "-webkit-keyframes");
	is_property = css_ident_equal(&tokens[0], "property");
	is_starting = css_ident_equal(&tokens[0], "starting-style");
	is_palette = css_ident_equal(&tokens[0], "font-palette-values");
	is_transition = css_ident_equal(&tokens[0], "view-transition");

	/* The rules the CSSOM keeps that are not acted on here: their block ends the place of an @import all the same. */
	is_kept = css_ident_equal(&tokens[0], "page") || css_ident_equal(&tokens[0], "counter-style") ||
	    css_ident_equal(&tokens[0], "font-feature-values");
	if (!is_media && !is_supports && !is_layer && !is_font_face && !is_scope && !is_container && !is_try && !is_keyframes &&
	    !is_property && !is_starting && !is_palette && !is_transition && !is_kept)
		return 0;
	open = 1;
	while (open < count && tokens[open].type != CSS_TOKEN_OPEN_CURLY) {
		if (parser_block_closer(tokens[open].type) >= 0)
			open = parser_skip_block(tokens, count, open);
		else
			open++;
	}
	if (open >= count) {
		/* @layer a, b; names the layers, in this order (none in a style rule, which holds only blocks). */
		if (is_layer && state->style == NULL) {
			error = parser_layer_names(state, tokens + 1, count - 1U, media);
			if (error == ENOMEM)
				return error;
		}
		return 0;
	}

	/* Nothing more of a rule that only the CSSOM keeps. */
	if (is_kept) {
		state->imports_state = PARSER_IMPORTS_OVER;
		state->spaces_over = 1;
		return 0;
	}

	/* In a style rule, and right in an @scope nested in one, only the blocks that group rules count. */
	if ((state->style != NULL || state->rules_depth == state->scope_depth) && (is_font_face || is_keyframes || is_property || is_try || is_palette || is_transition))
		return 0;

	/* What is before the block.  An @layer block with a bad name is dropped, as if it were not there: an @import may still follow. */
	prelude.tokens = tokens + 1;
	prelude.count = open - 1U;
	prelude = parser_trim(prelude);
	if (is_layer && prelude.count != 0) {
		valid = css_layer_name_valid(prelude.tokens, prelude.count);
		if (!valid)
			return 0;
	}
	if (is_starting && prelude.count != 0)
		return 0;

	/* No @namespace may follow a block. */
	state->spaces_over = 1;

	/* No @import may follow a block; an @scope or @container whose prelude does not read is as if it were not there. */
	if (!is_scope && !is_container)
		state->imports_state = PARSER_IMPORTS_OVER;

	/* The block's rules, without its closing brace. */
	(void)parser_read_block(tokens, count, open, &body_count);

	/* An @font-face block's descriptors (kept with the media list it is nested in, which its users test). */
	if (is_font_face) {
		error = parser_font_face(state, tokens + open + 1U, body_count, media);
		if (error == ENOMEM)
			return error;
		return 0;
	}

	/* An @font-palette-values block's descriptors (kept with the media list it is nested in). */
	if (is_palette) {
		error = parser_palette_rule(state, tokens + 1, open - 1U, tokens + open + 1U, body_count, media);
		return error;
	}

	/* An @view-transition block's descriptors (kept with the media list it is nested in and its layer). */
	if (is_transition) {
		error = parser_transition_rule(state, tokens + 1, open - 1U, tokens + open + 1U, body_count, media);
		return error;
	}

	/* An @keyframes block's keyframes, kept under its name (with the media list it is nested in). */
	if (is_keyframes) {
		error = parser_keyframes(state, tokens + 1, open - 1U, tokens + open + 1U, body_count, media);
		return error;
	}

	/* An @property block's descriptors register the custom property it names (under the media list it is nested in). */
	if (is_property) {
		error = parser_property(state, tokens + 1, open - 1U, tokens + open + 1U, body_count, media);
		return error;
	}

	/* An @position-try block's declarations, kept under its name. */
	if (is_try) {
		error = parser_position_try(state, tokens + 1, open - 1U, tokens + open + 1U, body_count);
		return error;
	}

	/* An @scope block's rules apply in its scope, which is in the style rule's around it. */
	if (is_scope && state->style != NULL) {
		body.tokens = tokens + open + 1U;
		body.count = body_count;
		error = parser_nested_scope(state, state->style->selectors, state->style->selector_count, prelude, body, media);
		return error;
	}

	/* One outside a style rule. */
	if (is_scope) {
		error = parser_scope(state, tokens + 1, open - 1U, tokens + open + 1U, body_count, media);
		return error;
	}

	/* An @container block's rules hold while its condition does of the nearest query container. */
	if (is_container) {
		error = parser_container(state, tokens + 1, open - 1U, tokens + open + 1U, body_count, media);
		return error;
	}

	/* An @starting-style block's rules count only in the starting styles. */
	if (is_starting) {
		outer_starting = state->starting;
		state->starting = 1;
		error = parser_group(state, tokens + open + 1U, body_count, media);
		state->starting = outer_starting;
		return error;
	}

	/* An @media block's rules hold under its list and the ones it is nested in. */
	if (is_media) {
		error = css_media_parse(&state->sheet->arena, tokens + 1, open - 1U, media, CSS_MEDIA_FEATURES_PAGE, &nested);
		if (error != 0)
			return error;
		error = parser_group(state, tokens + open + 1U, body_count, nested);
		return error;
	}

	/* An @supports block counts when its condition holds (decided now: it does not depend on the page). */
	if (is_supports) {
		error = 0;
		holds = parser_supports(state, tokens + 1, open - 1U, &error);
		if (error != 0)
			return error;
		if (!holds)
			return 0;
		error = parser_group(state, tokens + open + 1U, body_count, media);
		return error;
	}

	/* An @layer block's rules are in the layer it names (or one of its own without a name). */
	if (prelude.count == 0)
		error = parser_layer_name(state, state->layer, NULL, media, &layer);
	else
		error = parser_layer_path(state, prelude.tokens, prelude.count, media, &layer);
	if (error != 0)
		return error;

	/* Reads its rules in the layer. */
	outer_layer = state->layer;
	state->layer = layer;
	error = parser_group(state, tokens + open + 1U, body_count, media);
	state->layer = outer_layer;
	if (error != 0)
		return error;

	/* Succeeded: the at-rule is read. */
	return 0;
}

/*
 * Reads the keyframe selector that begins at tokens[*at]: from, to, a percentage from 0% to 100% (any percentage in a
 * sheet of a script's animation), or a timeline range name and a percentage (with the scroll timelines on).  Leaves *at
 * past it and stores its offset and range name (CSS_RANGE_NORMAL without one).  Returns 0 when there is none.
 * https://drafts.csswg.org/scroll-animations-1/#named-range-keyframes
 */
static int
parser_keyframe_selector(
	const struct css_token *tokens,
	size_t end,
	int script,
	size_t *at,
	float *offset,
	unsigned char *range)
{
	static const struct {
		const char *word;
		unsigned char name;
	} names[] = {
		{ "cover", CSS_RANGE_COVER },
		{ "contain", CSS_RANGE_CONTAIN },
		{ "entry", CSS_RANGE_ENTRY },
		{ "exit", CSS_RANGE_EXIT },
		{ "entry-crossing", CSS_RANGE_ENTRY_CROSSING },
		{ "exit-crossing", CSS_RANGE_EXIT_CROSSING },
		{ "scroll", CSS_RANGE_SCROLL }
	};
	const struct css_token *token;
	size_t index;
	size_t next;
	int enabled;

	token = &tokens[*at];
	*range = CSS_RANGE_NORMAL;

	/* The words from and to. */
	if (token->type == CSS_TOKEN_IDENT && css_ident_equal(token, "from")) {
		*offset = 0.0f;
		*at += 1U;
		return 1;
	}
	if (token->type == CSS_TOKEN_IDENT && css_ident_equal(token, "to")) {
		*offset = 1.0f;
		*at += 1U;
		return 1;
	}

	/* A percentage of the animation's range, which a script's may be past. */
	if (token->type == CSS_TOKEN_PERCENTAGE && (script || (token->number >= 0 && token->number <= 100))) {
		*offset = (float)(token->number / 100.0);
		*at += 1U;
		return 1;
	}

	/* A timeline range name, then a percentage of that part (below 0% and past 100% too). */
	enabled = css_timelines_enabled();
	if (token->type != CSS_TOKEN_IDENT || !enabled)
		return 0;
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		if (css_ident_equal(token, names[index].word))
			break;
	}
	if (index == sizeof(names) / sizeof(names[0]))
		return 0;
	next = *at + 1U;
	while (next < end && tokens[next].type == CSS_TOKEN_WHITESPACE)
		next++;
	if (next >= end || tokens[next].type != CSS_TOKEN_PERCENTAGE)
		return 0;
	*offset = (float)(tokens[next].number / 100.0);
	*range = names[index].name;
	*at = next + 1U;
	return 1;
}

/* Whether tokens[start..end) is a list of keyframe selectors separated by commas. */
static int
parser_keyframe_list(
	const struct css_token *tokens,
	size_t start,
	size_t end,
	int script)
{
	unsigned char range;
	float offset;
	size_t at;
	int found;
	int wanted;

	/* A selector and a comma take turns, a selector first and last. */
	wanted = 1;
	at = start;
	while (at < end) {
		if (tokens[at].type == CSS_TOKEN_WHITESPACE) {
			at++;
			continue;
		}
		if (wanted) {
			found = parser_keyframe_selector(tokens, end, script, &at, &offset, &range);
			if (!found)
				return 0;
		} else {
			if (tokens[at].type != CSS_TOKEN_COMMA)
				return 0;
			at++;
		}
		wanted = !wanted;
	}
	return !wanted;
}

/*
 * Reads an @keyframes rule: its name (an identifier or a string) and its keyframes, each a list of selectors (from, to,
 * a percentage, or a timeline range name and a percentage) with the declarations of its block (one keyframe a selector).
 * A keyframe whose list holds anything else is dropped.
 */
static int
parser_keyframes(
	struct parser_state *state,
	const struct css_token *prelude,
	size_t prelude_count,
	const struct css_token *body,
	size_t body_count,
	const struct css_media *media)
{
	struct css_keyframes_rule rule;
	struct css_keyframe frame;
	struct wb_vector frames;
	struct token_range block;
	size_t index;
	size_t name;
	size_t open;
	size_t end;
	size_t at;
	int script;
	int found;
	int error;

	/* The name, alone. */
	name = prelude_count;
	for (index = 0; index < prelude_count; index++) {
		if (prelude[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (name != prelude_count || (prelude[index].type != CSS_TOKEN_IDENT && prelude[index].type != CSS_TOKEN_STRING))
			return 0;
		name = index;
	}
	if (name == prelude_count)
		return 0;
	memset(&rule, 0, sizeof(rule));
	rule.name = css_atom_from_units(state->heap, prelude[name].text, prelude[name].length);
	if (rule.name == NULL)
		return ENOMEM;
	rule.media = media;
	rule.layer = state->layer;

	/* Each keyframe rule: its offsets, then its block. */
	wb_vector_init(&frames, sizeof(struct css_keyframe));
	script = state->sheet->script;
	index = 0;
	error = 0;
	while (index < body_count && error == 0) {
		open = index;
		while (open < body_count && body[open].type != CSS_TOKEN_OPEN_CURLY)
			open++;
		if (open >= body_count)
			break;
		end = parser_read_block(body, body_count, open, &block.count);
		found = parser_keyframe_list(body, index, open, script);
		if (!found) {
			index = end;
			continue;
		}
		block.tokens = body + open + 1U;
		memset(&frame, 0, sizeof(frame));
		error = parser_declarations(state->heap, &state->sheet->arena, block, 1, state->sheet->quirks, &frame.declarations, &frame.declaration_count);
		if (error != 0)
			break;

		/* One keyframe for each selector of the list. */
		at = index;
		while (at < open && error == 0) {
			if (body[at].type == CSS_TOKEN_WHITESPACE || body[at].type == CSS_TOKEN_COMMA) {
				at++;
				continue;
			}
			found = parser_keyframe_selector(body, open, script, &at, &frame.offset, &frame.range);
			if (!found) {
				at++;
				continue;
			}
			if (frame.range != CSS_RANGE_NORMAL)
				rule.ranged = 1;
			error = wb_vector_push(&frames, &frame);
		}
		index = end;
	}
	if (error == 0 && frames.count != 0) {
		rule.frames = wb_arena_alloc(&state->sheet->arena, frames.count * sizeof(struct css_keyframe));
		if (rule.frames == NULL) {
			error = ENOMEM;
		} else {
			memcpy(rule.frames, frames.items, frames.count * sizeof(struct css_keyframe));
			rule.frame_count = frames.count;
			error = wb_vector_push(&state->keyframes, &rule);
		}
	}
	wb_vector_release(&frames);
	return error == ENOMEM ? error : 0;
}

/*
 * Reads an @position-try rule: its name (a dashed identifier) and the
 * declarations of its block, kept for the fallbacks that name it.
 * https://drafts.csswg.org/css-anchor-position-1/#fallback-rule
 */
static int
parser_position_try(
	struct parser_state *state,
	const struct css_token *prelude,
	size_t prelude_count,
	const struct css_token *body,
	size_t body_count)
{
	struct css_try_rule rule;
	struct token_range block;
	size_t index;
	size_t name;
	int error;

	/* The name, alone. */
	name = prelude_count;
	for (index = 0; index < prelude_count; index++) {
		if (prelude[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (name != prelude_count || prelude[index].type != CSS_TOKEN_IDENT || prelude[index].length < 3 ||
		    prelude[index].text[0] != '-' || prelude[index].text[1] != '-')
			return 0;
		name = index;
	}
	if (name == prelude_count)
		return 0;
	memset(&rule, 0, sizeof(rule));
	rule.layer = state->layer;
	rule.name = css_atom_from_units(state->heap, prelude[name].text, prelude[name].length);
	if (rule.name == NULL)
		return ENOMEM;

	/* The declarations. */
	block.tokens = body;
	block.count = body_count;
	error = parser_declarations(state->heap, &state->sheet->arena, block, 0, state->sheet->quirks, &rule.declarations, &rule.declaration_count);
	if (error != 0)
		return error == ENOMEM ? error : 0;

	/* Succeeded: the rule is kept. */
	return wb_vector_push(&state->try_rules, &rule);
}

/*
 * Reads an @scope rule: its prelude ((roots) and "to (limits)", both
 * optional) and the rules of its block, which apply in the scope.  A
 * prelude that does not parse drops the rule.
 */
static int
parser_scope(
	struct parser_state *state,
	const struct css_token *prelude,
	size_t prelude_count,
	const struct css_token *body,
	size_t body_count,
	const struct css_media *media)
{
	const struct css_scope *outer;
	struct css_scope *scope;
	struct token_range range;
	size_t index;
	size_t end;
	size_t limit;
	int is_to;
	int error;

	/* The scope, in the sheet's arena. */
	scope = wb_arena_zalloc(&state->sheet->arena, sizeof(*scope));
	if (scope == NULL)
		return ENOMEM;
	scope->parent = state->scope;

	/* The roots in parentheses, if any. */
	index = 0;
	while (index < prelude_count && prelude[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index < prelude_count && prelude[index].type == CSS_TOKEN_OPEN_PAREN) {
		end = parser_skip_block(prelude, prelude_count, index);
		range.tokens = prelude + index + 1U;
		range.count = end - index - 1U;
		if (end > index + 1U && prelude[end - 1U].type == CSS_TOKEN_CLOSE_PAREN)
			range.count--;
		range = parser_trim(range);
		error = parser_scope_selectors(state, range, &scope->roots, &scope->root_count);
		if (error != 0)
			return error;
		index = end;
		while (index < prelude_count && prelude[index].type == CSS_TOKEN_WHITESPACE)
			index++;
	}

	/* The limits after "to", if any. */
	if (index < prelude_count) {
		is_to = 0;
		if (prelude[index].type == CSS_TOKEN_IDENT)
			is_to = css_ident_equal(&prelude[index], "to");
		if (!is_to)
			return 0;
		index++;
		while (index < prelude_count && prelude[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		if (index >= prelude_count || prelude[index].type != CSS_TOKEN_OPEN_PAREN)
			return 0;
		end = parser_skip_block(prelude, prelude_count, index);
		range.tokens = prelude + index + 1U;
		range.count = end - index - 1U;
		if (end > index + 1U && prelude[end - 1U].type == CSS_TOKEN_CLOSE_PAREN)
			range.count--;
		range = parser_trim(range);

		/* The limits are relative to the root, like the scope's own selectors. */
		outer = state->scope;
		state->scope = scope;
		error = parser_scoped_selectors(state, range, (struct css_selector **)&scope->limits, &scope->limit_count);
		state->scope = outer;
		if (error != 0)
			return error == ENOMEM ? error : 0;
		for (limit = 0; limit < scope->limit_count; limit++) {
			if (parser_holds_pseudo_element(&scope->limits[limit]))
				return 0;
		}
		index = end;
		while (index < prelude_count && prelude[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		if (index < prelude_count)
			return 0;
	}

	/* The block's rules, read in the scope; no @import may follow it. */
	state->imports_state = PARSER_IMPORTS_OVER;
	outer = state->scope;
	state->scope = scope;
	error = parser_rules(state, body, body_count, media);
	state->scope = outer;
	if (error != 0)
		return error;

	/* Succeeded: the scope's rules are added. */
	return 0;
}

/*
 * Parses the root selectors of an @scope: plain selectors, or, nested in
 * another @scope, selectors relative to that scope's root.
 */
static int
parser_scope_selectors(
	struct parser_state *state,
	struct token_range range,
	const struct css_selector **selectors,
	size_t *count)
{
	struct css_selector *list;
	size_t index;
	int error;

	/* Nested in another scope, relative to its root; otherwise ordinary selectors. */
	if (state->scope != NULL)
		error = parser_scoped_selectors(state, range, &list, count);
	else
		error = parser_selectors(state->heap, &state->sheet->arena, range, &list, count);
	if (error != 0)
		return error;

	/* A scope's root or limit holds no pseudo-element: such an @scope is no rule. */
	for (index = 0; index < *count; index++) {
		if (parser_holds_pseudo_element(&list[index]))
			return EINVAL;
	}

	/* Succeeded: the roots are parsed. */
	*selectors = list;
	return 0;
}

/*
 * Parses a selector list inside @scope.  Each selector is relative to the
 * scope's root: one that starts with a combinator is joined to the root by
 * it, and one with neither :scope nor & anywhere in its compounds is below
 * the root.  The root adds no specificity (:where(:scope)).
 */
static int
parser_scoped_selectors(
	struct parser_state *state,
	struct token_range prelude,
	struct css_selector **selectors,
	size_t *count)
{
	struct css_selector *list;
	struct token_range one;
	size_t start;
	size_t index;
	size_t made;
	size_t commas;
	int depth;
	int combinator;
	int error;

	/* Counts the selectors (commas inside functions do not part them). */
	commas = 0;
	depth = 0;
	for (index = 0; index < prelude.count; index++) {
		if (prelude.tokens[index].type == CSS_TOKEN_FUNCTION || prelude.tokens[index].type == CSS_TOKEN_OPEN_PAREN)
			depth++;
		if (prelude.tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
			depth--;
		if (prelude.tokens[index].type == CSS_TOKEN_COMMA && depth == 0)
			commas++;
	}
	list = wb_arena_zalloc(&state->sheet->arena, (commas + 1U) * sizeof(*list));
	if (list == NULL)
		return ENOMEM;

	/* Each selector between the commas. */
	made = 0;
	start = 0;
	depth = 0;
	for (index = 0; index <= prelude.count; index++) {
		if (index < prelude.count) {
			if (prelude.tokens[index].type == CSS_TOKEN_FUNCTION || prelude.tokens[index].type == CSS_TOKEN_OPEN_PAREN)
				depth++;
			if (prelude.tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
				depth--;
			if (prelude.tokens[index].type != CSS_TOKEN_COMMA || depth != 0)
				continue;
		}
		one.tokens = prelude.tokens + start;
		one.count = index - start;
		one = parser_trim(one);
		start = index + 1U;

		/* A leading combinator relates the selector to the root. */
		combinator = CSS_COMBINATOR_NONE;
		if (one.count > 0 && one.tokens[0].type == CSS_TOKEN_DELIM) {
			if (one.tokens[0].delim == '>')
				combinator = CSS_COMBINATOR_CHILD;
			if (one.tokens[0].delim == '+')
				combinator = CSS_COMBINATOR_NEXT;
			if (one.tokens[0].delim == '~')
				combinator = CSS_COMBINATOR_SUBSEQUENT;
			if (combinator != CSS_COMBINATOR_NONE) {
				one.tokens++;
				one.count--;
				one = parser_trim(one);
			}
		}

		/* The selector itself. */
		error = parser_selector(state->heap, &state->sheet->arena, one, &list[made]);
		if (error != 0)
			return error;

		/* Below the root unless it names the root itself. */
		if (combinator == CSS_COMBINATOR_NONE && !parser_names_scope(&list[made]))
			combinator = CSS_COMBINATOR_DESCENDANT;
		if (combinator != CSS_COMBINATOR_NONE) {
			error = parser_prepend_scope(&state->sheet->arena, &list[made], combinator);
			if (error != 0)
				return error;
		}
		made++;
	}

	/* Succeeded: the list is relative to the scope's root. */
	*selectors = list;
	*count = made;
	return 0;
}

/* Tells whether a selector names the scope's root itself: :scope or & in one of its compounds. */
static int
parser_names_scope(
	const struct css_selector *selector)
{
	const struct css_compound *compound;
	size_t index;
	size_t simple;
	size_t argument;
	int named;

	/* Each simple selector of each compound. */
	for (index = 0; index < selector->count; index++) {
		compound = &selector->compounds[index];
		for (simple = 0; simple < compound->count; simple++) {
			if (compound->simples[simple].kind != CSS_SIMPLE_PSEUDO_CLASS)
				continue;
			if (compound->simples[simple].pseudo == CSS_PSEUDO_SCOPE ||
			    compound->simples[simple].pseudo == CSS_PSEUDO_SCOPE_NEST)
				return 1;

			/* Inside :is(), :where(), :not() and :has() too. */
			for (argument = 0; argument < compound->simples[simple].argument_count; argument++) {
				named = parser_names_scope(&compound->simples[simple].arguments[argument]);
				if (named)
					return 1;
			}
		}
	}

	/* No compound names the root. */
	return 0;
}

/* Puts the scope's root (:where(:scope), no specificity) before a selector, joined by a combinator. */
static int
parser_prepend_scope(
	struct wb_arena *arena,
	struct css_selector *selector,
	int combinator)
{
	struct css_compound *compounds;
	struct css_simple *simple;

	/* The root's compound: one simple selector. */
	simple = wb_arena_zalloc(arena, sizeof(*simple));
	if (simple == NULL)
		return ENOMEM;
	simple->kind = CSS_SIMPLE_PSEUDO_CLASS;
	simple->pseudo = CSS_PSEUDO_SCOPE_NEST;

	/* The compounds with the root's first. */
	compounds = wb_arena_alloc(arena, (selector->count + 1U) * sizeof(*compounds));
	if (compounds == NULL)
		return ENOMEM;
	memset(&compounds[0], 0, sizeof(compounds[0]));
	compounds[0].simples = simple;
	compounds[0].count = 1;
	compounds[0].combinator = CSS_COMBINATOR_NONE;
	compounds[0].pseudo_element = CSS_PSEUDO_ELEMENT_NONE;
	memcpy(compounds + 1, selector->compounds, selector->count * sizeof(*compounds));
	compounds[1].combinator = combinator;

	/* Succeeded: the selector starts at the root. */
	selector->compounds = compounds;
	selector->count++;
	return 0;
}

/*
 * Finds where a declaration inside an @scope block ends: a name, a colon,
 * and a value up to a semicolon (or the end) with no block before it.
 * Reports index itself when what starts there is not a declaration.
 */
static size_t
parser_scope_declaration(
	const struct css_token *tokens,
	size_t count,
	size_t index)
{
	size_t at;

	/* A name, then a colon. */
	if (tokens[index].type != CSS_TOKEN_IDENT)
		return index;
	at = index + 1U;
	while (at < count && tokens[at].type == CSS_TOKEN_WHITESPACE)
		at++;
	if (at >= count || tokens[at].type != CSS_TOKEN_COLON)
		return index;

	/* The value runs to a semicolon; a block first makes it a rule. */
	while (at < count && tokens[at].type != CSS_TOKEN_SEMICOLON && tokens[at].type != CSS_TOKEN_EOF) {
		if (tokens[at].type == CSS_TOKEN_OPEN_CURLY)
			return index;
		if (tokens[at].type == CSS_TOKEN_OPEN_PAREN || tokens[at].type == CSS_TOKEN_OPEN_SQUARE ||
		    tokens[at].type == CSS_TOKEN_FUNCTION) {
			at = parser_skip_block(tokens, count, at);
			continue;
		}
		at++;
	}

	/* Past the semicolon. */
	if (at < count && tokens[at].type == CSS_TOKEN_SEMICOLON)
		at++;
	return at;
}

/* Adds a rule for declarations written directly in an @scope block: they apply to the scope's root (:where(:scope)). */
static int
parser_scope_self(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	const struct css_media *media)
{
	struct token_range block;
	struct css_selector *selector;
	struct css_compound *compound;
	struct css_simple *simple;
	struct css_rule rule;
	int error;

	/* The selector: the root, adding no specificity. */
	simple = wb_arena_zalloc(&state->sheet->arena, sizeof(*simple));
	if (simple == NULL)
		return ENOMEM;
	simple->kind = CSS_SIMPLE_PSEUDO_CLASS;
	simple->pseudo = CSS_PSEUDO_SCOPE_NEST;
	compound = wb_arena_zalloc(&state->sheet->arena, sizeof(*compound));
	if (compound == NULL)
		return ENOMEM;
	compound->simples = simple;
	compound->count = 1;
	compound->combinator = CSS_COMBINATOR_NONE;
	compound->pseudo_element = CSS_PSEUDO_ELEMENT_NONE;
	selector = wb_arena_zalloc(&state->sheet->arena, sizeof(*selector));
	if (selector == NULL)
		return ENOMEM;
	selector->compounds = compound;
	selector->count = 1;

	/* The declarations. */
	memset(&rule, 0, sizeof(rule));
	rule.media = media;
	rule.container = state->container;
	rule.scope = state->scope;
	rule.layer = state->layer;
	rule.starting = state->starting;
	rule.selectors = selector;
	rule.selector_count = 1;
	block.tokens = tokens;
	block.count = count;
	error = parser_declarations(state->heap, &state->sheet->arena, block, 0, state->sheet->quirks, &rule.declarations, &rule.declaration_count);
	if (error != 0)
		return error;

	/* Appends the rule. */
	error = wb_vector_push(&state->rules, &rule);
	if (error != 0)
		return ENOMEM;

	/* Succeeded: the declarations apply to the root. */
	return 0;
}

/* Moves the imports' URLs and media lists into the sheet's arena. */
static int
parser_keep_imports(
	struct parser_state *state)
{
	struct css_sheet *sheet;
	size_t count;

	/* A sheet without imports keeps nothing. */
	sheet = state->sheet;
	count = state->imports.count;
	if (count == 0)
		return 0;

	/* The URLs. */
	sheet->imports = wb_arena_alloc(&sheet->arena, count * sizeof(struct vm_string *));
	if (sheet->imports == NULL)
		return ENOMEM;
	memcpy(sheet->imports, state->imports.items, count * sizeof(struct vm_string *));

	/* Their media lists. */
	sheet->import_media = wb_arena_alloc(&sheet->arena, count * sizeof(struct css_media *));
	if (sheet->import_media == NULL)
		return ENOMEM;
	memcpy(sheet->import_media, state->import_media.items, count * sizeof(struct css_media *));

	/* Where each is in the text. */
	sheet->import_starts = wb_arena_alloc(&sheet->arena, count * sizeof(size_t));
	if (sheet->import_starts == NULL)
		return ENOMEM;
	memcpy(sheet->import_starts, state->import_starts.items, count * sizeof(size_t));

	/* Succeeded: the sheet has its imports. */
	sheet->import_count = count;
	return 0;
}

/*
 * Tells whether an @supports condition holds: not, and and or over
 * groups in parentheses, each a declaration this pass reads, a nested
 * condition, selector() (of a selector list this pass reads) or
 * at-rule() (of an at-rule it acts on).
 */
static int
parser_supports(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	int *status)
{
	size_t index;
	size_t end;
	int holds;
	int group;
	int is_not;
	int is_and;
	int is_or;
	int joined_by_or;
	int joined;

	/* not in front turns round the one group after it; nothing may follow the group. */
	index = 0;
	while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index >= count)
		return 0;
	if (tokens[index].type == CSS_TOKEN_IDENT) {
		is_not = css_ident_equal(&tokens[index], "not");
		if (!is_not)
			return 0;
		index++;
		while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		if (index >= count)
			return 0;
		if (tokens[index].type != CSS_TOKEN_OPEN_PAREN && tokens[index].type != CSS_TOKEN_FUNCTION)
			return 0;
		end = parser_skip_block(tokens, count, index);
		group = parser_supports_group(state, tokens + index, end - index, status);
		if (*status != 0)
			return 0;
		while (end < count && tokens[end].type == CSS_TOKEN_WHITESPACE)
			end++;
		if (end < count)
			return 0;
		return !group;
	}

	/* Groups joined by and or by or. */
	holds = 1;
	joined_by_or = 0;
	joined = 0;
	for (;;) {
		/* One group: a parenthesis or a function to its end. */
		if (index >= count)
			return 0;
		if (tokens[index].type != CSS_TOKEN_OPEN_PAREN && tokens[index].type != CSS_TOKEN_FUNCTION)
			return 0;
		end = parser_skip_block(tokens, count, index);
		group = parser_supports_group(state, tokens + index, end - index, status);
		if (*status != 0)
			return 0;
		if (joined_by_or) {
			if (group)
				holds = 1;
		} else if (!group) {
			holds = 0;
		}

		/* The word before the next group, or the end. */
		index = end;
		while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		if (index >= count)
			break;
		if (tokens[index].type != CSS_TOKEN_IDENT)
			return 0;
		is_and = css_ident_equal(&tokens[index], "and");
		is_or = css_ident_equal(&tokens[index], "or");
		if (!is_and && !is_or)
			return 0;

		/* and and or cannot be mixed without parentheses. */
		if (joined && joined_by_or != is_or)
			return 0;
		joined = 1;

		/* An or after the first group makes the answer the first that holds. */
		if (is_or)
			joined_by_or = 1;

		/* Past the word to the next group. */
		index++;
		while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
	}

	/* Reports the answer. */
	return holds;
}

/*
 * Tells whether one group of an @supports condition holds: its tokens
 * from the opening parenthesis (or function) to the closing one.
 */
static int
parser_supports_group(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	int *status)
{
	struct css_declaration *declarations;
	struct css_selector *selectors;
	struct token_range value;
	const struct css_token *inner;
	size_t inner_count;
	size_t index;
	size_t made;
	int is_selector;
	int holds;
	int type;
	int error;

	/* The tokens inside the parentheses (or the function's arguments). */
	inner = tokens + 1;
	inner_count = count - 1U;
	if (inner_count > 0 && tokens[count - 1U].type == CSS_TOKEN_CLOSE_PAREN)
		inner_count--;

	/*
	 * at-rule() holds when this pass acts on the at-rule it names, selector() when it reads its selector list, and
	 * font-tech() and font-format() when a font of the one thing they name is read; other functions do not hold.
	 */
	if (tokens[0].type == CSS_TOKEN_FUNCTION) {
		value.tokens = inner;
		value.count = inner_count;
		value = parser_trim(value);
		if (css_ident_equal(&tokens[0], "at-rule")) {
			if (value.count != 1U || value.tokens[0].type != CSS_TOKEN_AT_KEYWORD)
				return 0;
			for (index = 0; parser_at_names[index] != NULL; index++) {
				if (css_ident_equal(&value.tokens[0], parser_at_names[index]))
					return 1;
			}
			return 0;
		}
		if (css_ident_equal(&tokens[0], "font-tech"))
			return value.count == 1U && parser_font_tech_list(value.tokens, value.count);
		if (css_ident_equal(&tokens[0], "font-format"))
			return value.count == 1U && value.tokens[0].type == CSS_TOKEN_IDENT &&
			    parser_font_format(&value.tokens[0]) != CSS_FONT_FORMAT_OTHER;
		is_selector = css_ident_equal(&tokens[0], "selector");
		if (!is_selector)
			return 0;
		if (value.count == 0)
			return 0;
		parser_strict = 1;
		error = parser_selectors(state->heap, &state->sheet->arena, value, &selectors, &made);
		parser_strict = 0;
		if (error == ENOMEM)
			*status = error;
		return error == 0;
	}
	index = 0;
	while (index < inner_count && inner[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index >= inner_count)
		return 0;

	/* A nested condition, not in front of one too. */
	if (inner[index].type != CSS_TOKEN_IDENT || css_ident_equal(&inner[index], "not")) {
		/* Nested deeper than any sheet nests it, the condition is not one this parser reads. */
		if (state->supports_depth >= PARSER_RULES_DEPTH_MAX) {
			*status = EINVAL;
			return 0;
		}

		/* Reads the condition, one level deeper. */
		state->supports_depth++;
		holds = parser_supports(state, inner, inner_count, status);
		state->supports_depth--;

		/* Reports whether it holds (a failure is in *status). */
		return holds;
	}

	/*
	 * One declaration, read as a style rule's block reads it (with
	 * !important, var() and custom properties, which sites use as the
	 * feature query for CSS variables); a semicolon makes it more than one.
	 */
	while (index < inner_count) {
		type = inner[index].type;
		if (type == CSS_TOKEN_SEMICOLON)
			return 0;
		if (type == CSS_TOKEN_OPEN_PAREN || type == CSS_TOKEN_OPEN_SQUARE || type == CSS_TOKEN_FUNCTION || type == CSS_TOKEN_OPEN_CURLY)
			index = parser_skip_block(inner, inner_count, index);
		else
			index++;
	}
	value.tokens = inner;
	value.count = inner_count;
	error = parser_declarations(state->heap, &state->sheet->arena, value, 0, state->sheet->quirks, &declarations, &made);
	if (error == ENOMEM) {
		*status = error;
		return 0;
	}

	/* An unsupported property or value simply makes the condition false. */
	return error == 0 && made > 0;
}

/*
 * Reads an @import rule (the tokens after its at-keyword): a string or
 * url() first, then optionally the layer the sheet is put in (layer, or
 * layer() with its name), a supports() condition and a media query list.
 * An @import without a URL, or whose condition does not hold, is ignored.
 */
static int
parser_import(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	size_t start)
{
	struct vm_heap *heap;
	struct vm_string *url;
	struct css_media *media;
	size_t index;
	size_t layer_start;
	size_t layer_count;
	size_t uses;
	size_t inner;
	size_t end;
	int layered;
	int layer;
	int holds;
	int is_url;
	int is_keyword;
	int is_function;
	int valid;
	int error;

	/* The atoms are the sheet's heap's. */
	heap = state->heap;

	/* Skips the whitespace before the URL. */
	index = 0;
	while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index >= count)
		return EINVAL;

	/* A string, a url token, or url("...") with a string inside. */
	url = NULL;
	if (tokens[index].type == CSS_TOKEN_STRING || tokens[index].type == CSS_TOKEN_URL) {
		url = css_atom_from_units(heap, tokens[index].text, tokens[index].length);
		if (url == NULL)
			return ENOMEM;
	} else if (tokens[index].type == CSS_TOKEN_FUNCTION) {
		is_url = css_ident_equal(&tokens[index], "url");
		index++;
		while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		if (is_url && index < count && tokens[index].type == CSS_TOKEN_STRING) {
			url = css_atom_from_units(heap, tokens[index].text, tokens[index].length);
			if (url == NULL)
				return ENOMEM;
		}

		/* Past the function's closing parenthesis. */
		while (index < count && tokens[index].type != CSS_TOKEN_CLOSE_PAREN)
			index++;
	}

	/* Anything else names no sheet. */
	if (url == NULL)
		return EINVAL;

	/* Up to the semicolon. */
	index++;
	while (count > index && (tokens[count - 1U].type == CSS_TOKEN_SEMICOLON || tokens[count - 1U].type == CSS_TOKEN_WHITESPACE))
		count--;
	while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;

	/* Whether the layer is named next: the keyword for an anonymous one, or layer() with a name. */
	is_keyword = 0;
	is_function = 0;
	if (index < count && tokens[index].type == CSS_TOKEN_IDENT)
		is_keyword = css_ident_equal(&tokens[index], "layer");
	if (index < count && tokens[index].type == CSS_TOKEN_FUNCTION)
		is_function = css_ident_equal(&tokens[index], "layer");

	/* Takes it (a layer() that holds no name is left to be read as a media query, which never holds). */
	layered = 0;
	layer_start = 0;
	layer_count = 0;
	if (is_keyword) {
		layered = 1;
		index++;
	} else if (is_function) {
		/* The name is what the parentheses hold. */
		end = parser_skip_block(tokens, count, index);
		layer_start = index + 1U;
		layer_count = end - layer_start;
		if (layer_count != 0 && tokens[end - 1U].type == CSS_TOKEN_CLOSE_PAREN)
			layer_count--;
		valid = css_layer_name_valid(tokens + layer_start, layer_count);
		if (valid) {
			layered = 1;
			index = end;
		}
	}
	while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;

	/* Whether a supports() condition is next. */
	is_function = 0;
	if (index < count && tokens[index].type == CSS_TOKEN_FUNCTION)
		is_function = css_ident_equal(&tokens[index], "supports");

	/* The condition, or a declaration in it; an @import whose condition does not hold is ignored. */
	if (is_function) {
		end = parser_skip_block(tokens, count, index);
		inner = end - index - 1U;
		if (inner != 0 && tokens[end - 1U].type == CSS_TOKEN_CLOSE_PAREN)
			inner--;
		error = css_supports_tokens(heap, tokens + index + 1U, inner, &holds);
		if (error != 0)
			return error;
		if (!holds)
			return 0;
		index = end;
		while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
	}

	/* The media list after them, when there is one. */
	media = NULL;
	if (index < count) {
		error = css_media_parse(&state->sheet->arena, tokens + index, count - index, NULL, CSS_MEDIA_FEATURES_PAGE, &media);
		if (error != 0)
			return error;
	}

	/* Keeps the URL and its media. */
	error = wb_vector_push(&state->imports, &url);
	if (error != 0)
		return ENOMEM;
	error = wb_vector_push(&state->import_media, &media);
	if (error != 0)
		return ENOMEM;

	/* Keeps where the rule is in the text. */
	error = wb_vector_push(&state->import_starts, &start);
	if (error != 0)
		return ENOMEM;

	/* Names its layer under that list (layer() has a name, the keyword none). */
	layer = 0;
	error = 0;
	if (layered && layer_count == 0)
		error = parser_layer_name(state, 0, NULL, media, &layer);
	else if (layered)
		error = parser_layer_path(state, tokens + layer_start, layer_count, media, &layer);
	if (error != 0)
		return error;

	/* Keeps which layer it is. */
	error = wb_vector_push(&state->import_layers, &layer);
	if (error != 0)
		return ENOMEM;

	/* Keeps how many places name a layer up to here. */
	uses = state->layer_uses.count;
	error = wb_vector_push(&state->import_layer_uses, &uses);
	if (error != 0)
		return ENOMEM;

	/* Succeeded: the import is recorded. */
	return 0;
}

/*
 * Reads an @namespace rule (its tokens after the at-keyword): an optional prefix, then the URI as a string or a url.  It
 * counts only at the top of a sheet, before every rule but @charset, @import, @layer statements and other @namespace
 * rules; anywhere else, and with anything more in it, it is ignored.  Reports ENOMEM, or 0.
 */
static int
parser_namespace(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	const struct css_media *media)
{
	struct token_range range;
	struct parser_space *made;
	const struct css_token *prefix;
	const struct css_token *url;
	struct vm_string *uri;
	size_t index;
	int is_url;

	/* Ignores a rule that is not at the top of the sheet, before its rules. */
	if (media != NULL ||
	    state->style != NULL ||
	    state->rules.count != 0 ||
	    state->spaces_over)
		return 0;

	/* The rule without its semicolon and the whitespace around it. */
	range.tokens = tokens;
	range.count = count;
	range = parser_trim(range);
	if (range.count != 0 && range.tokens[range.count - 1U].type == CSS_TOKEN_SEMICOLON)
		range.count--;
	range = parser_trim(range);

	/* A name before the URI is the prefix. */
	prefix = NULL;
	index = 0;
	if (index < range.count && range.tokens[index].type == CSS_TOKEN_IDENT) {
		prefix = &range.tokens[index];
		index++;
		while (index < range.count && range.tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
	}

	/* A string, a url token, or url("...") with a string inside and nothing else. */
	url = NULL;
	if (index < range.count && (range.tokens[index].type == CSS_TOKEN_STRING || range.tokens[index].type == CSS_TOKEN_URL)) {
		url = &range.tokens[index];
		index++;
	} else if (index < range.count && range.tokens[index].type == CSS_TOKEN_FUNCTION) {
		is_url = css_ident_equal(&range.tokens[index], "url");
		index++;
		while (index < range.count && range.tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		if (is_url && index < range.count && range.tokens[index].type == CSS_TOKEN_STRING) {
			url = &range.tokens[index];
			index++;
		}
		while (index < range.count && range.tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		if (index >= range.count || range.tokens[index].type != CSS_TOKEN_CLOSE_PAREN)
			return 0;
		index++;
	}

	/* A rule without a URI, or with something after it, declares nothing. */
	if (url == NULL || index != range.count)
		return 0;

	/* The declaration, in the sheet's arena. */
	uri = css_atom_from_units(state->heap, url->text, url->length);
	if (uri == NULL)
		return ENOMEM;
	made = wb_arena_alloc(&state->sheet->arena, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->prefix = NULL;
	made->length = 0;
	if (prefix != NULL) {
		made->prefix = prefix->text;
		made->length = prefix->length;
	}
	made->uri = uri;

	/* An empty URI is no namespace. */
	made->space_class = DOM_NS_NONE;
	if (uri->length != 0)
		made->space_class = dom_namespace_id(uri);

	/* The newest declaration is found first, so it wins. */
	made->next = parser_spaces;
	parser_spaces = made;

	/* Succeeded: the namespace is declared. */
	return 0;
}

/* Finds the declaration of a prefix (length 0 for the default namespace), its case kept; NULL when there is none. */
static const struct parser_space *
parser_space_find(
	const uint16_t *prefix,
	size_t length)
{
	const struct parser_space *space;
	int differs;

	/* The first of the name in the list is the latest. */
	for (space = parser_spaces; space != NULL; space = space->next) {
		if (space->length != length)
			continue;

		/* A default namespace has no characters to compare. */
		differs = 0;
		if (length != 0)
			differs = memcmp(space->prefix, prefix, length * sizeof(*prefix));
		if (!differs)
			return space;
	}

	/* No rule declares it. */
	return NULL;
}

/* Makes a simple selector ask for a declared namespace. */
static void
parser_space_take(
	struct css_simple *simple,
	const struct parser_space *space)
{
	/* The class tells the namespace, and the URI the ones the classes do not tell apart. */
	simple->space = CSS_NS_ONE;
	simple->space_class = space->space_class;
	simple->space_uri = space->uri;
}

/*
 * Gives a compound without a type or universal selector the default namespace, as a universal selector before its others.
 * It does not in the arguments of a logical pseudo-class, nor in a compound with & (nested), :host or ::slotted().  Reports
 * EINVAL when the compound has no room for it.
 */
static int
parser_default_space(
	struct css_simple *simples,
	size_t *made,
	int nested)
{
	const struct parser_space *space;
	size_t at;

	/* Without a default namespace, and in arguments, a compound is as written. */
	space = parser_space_find(NULL, 0);
	if (space == NULL || parser_arguments_depth != 0 || nested)
		return 0;

	/* A type or universal selector written first has its namespace already. */
	if (simples[0].kind == CSS_SIMPLE_TYPE || simples[0].kind == CSS_SIMPLE_UNIVERSAL)
		return 0;

	/* A compound with &, :host or ::slotted() names its element whatever the namespace. */
	for (at = 0; at < *made; at++) {
		if (simples[at].kind == CSS_SIMPLE_SLOTTED)
			return 0;
		if (simples[at].kind != CSS_SIMPLE_PSEUDO_CLASS)
			continue;
		if (simples[at].pseudo == CSS_PSEUDO_SCOPE_NEST ||
		    simples[at].pseudo == CSS_PSEUDO_HOST ||
		    simples[at].pseudo == CSS_PSEUDO_HOST_FN ||
		    simples[at].pseudo == CSS_PSEUDO_HOST_CONTEXT)
			return 0;
	}

	/* The universal selector goes first. */
	if (*made >= PARSER_SIMPLES_MAX)
		return EINVAL;
	memmove(simples + 1, simples, *made * sizeof(*simples));
	memset(&simples[0], 0, sizeof(simples[0]));
	simples[0].kind = CSS_SIMPLE_UNIVERSAL;
	parser_space_take(&simples[0], space);
	(*made)++;

	/* Succeeded: the compound asks for the default namespace. */
	return 0;
}

/* Parses one qualified rule and appends it to the list; returns EINVAL for a rule that is dropped. */
static int
parser_add_rule(
	struct parser_state *state,
	struct token_range prelude,
	struct token_range block,
	const struct css_media *media)
{
	struct css_rule rule;
	struct token_range trimmed;
	size_t colon;
	int error;

	/* Drops qualified rules whose prelude begins like a custom property declaration (--name:). */
	trimmed = parser_trim(prelude);
	if (trimmed.count >= 2U &&
	    trimmed.tokens[0].type == CSS_TOKEN_IDENT &&
	    trimmed.tokens[0].length >= 2U &&
	    trimmed.tokens[0].text[0] == '-' &&
	    trimmed.tokens[0].text[1] == '-') {
		colon = 1U;
		while (colon < trimmed.count && trimmed.tokens[colon].type == CSS_TOKEN_WHITESPACE)
			colon++;
		if (colon < trimmed.count && trimmed.tokens[colon].type == CSS_TOKEN_COLON)
			return EINVAL;
	}

	/* Reads the selectors (relative to the scope's root inside @scope); a selector list that does not parse drops the rule. */
	memset(&rule, 0, sizeof(rule));
	if (state->scope != NULL) {
		error = parser_scoped_selectors(state, prelude, &rule.selectors, &rule.selector_count);
	} else {
		error = parser_selectors(state->heap, &state->sheet->arena, prelude, &rule.selectors, &rule.selector_count);
	}
	if (error != 0)
		return error;

	/* The rule, and the rules nested in it. */
	error = parser_style_rule(state, rule.selectors, rule.selector_count, block, media, 0);
	return error;
}

/*
 * Reads an @container block: its prelude (queries of a container name, a
 * condition on its size, or both), and the rules under it.  A prelude that
 * does not read drops the block.
 */
static int
parser_container(
	struct parser_state *state,
	const struct css_token *prelude,
	size_t prelude_count,
	const struct css_token *body,
	size_t body_count,
	const struct css_media *media)
{
	struct css_container *condition;
	const struct css_container *saved;
	struct css_parse parse;
	int error;

	/* The names are the heap's atoms, and the conditions are kept in the sheet's arena. */
	parse.heap = state->heap;
	parse.arena = &state->sheet->arena;
	parse.quirks = 0;
	error = css_container_parse(&parse, prelude, prelude_count, state->container, &condition);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;

	/* No @import may follow the block. */
	state->imports_state = PARSER_IMPORTS_OVER;
	saved = state->container;
	state->container = condition;
	error = parser_group(state, body, body_count, media);
	state->container = saved;
	return error;
}

/* The most specific selector's specificity of a list. */
static uint32_t
parser_best_specificity(
	const struct css_selector *selectors,
	size_t count)
{
	uint32_t best;
	size_t index;

	best = 0;
	for (index = 0; index < count; index++) {
		if (selectors[index].specificity > best)
			best = selectors[index].specificity;
	}
	return best;
}

/* A part of a style rule's block after its first declarations (PARSER_NESTED_*); all of an at-rule and of declarations is in body. */
#define PARSER_NESTED_STYLE		0
#define PARSER_NESTED_AT		1
#define PARSER_NESTED_DECLARATIONS	2
struct parser_nested {
	int kind;
	struct token_range prelude;
	struct token_range body;
};

/*
 * Adds a style rule from its selectors and its block, and the rules nested in the block (style rules, whose
 * selectors are relative to this rule's, and at-rules that group rules, whose declarations and rules are this rule's).
 * Declarations after a nested rule keep their place: they are a rule of their own after it.
 * https://drafts.csswg.org/css-nesting-1/
 */
static int
parser_style_rule(
	struct parser_state *state,
	const struct css_selector *selectors,
	size_t selector_count,
	struct token_range block,
	const struct css_media *media,
	int depth)
{
	struct wb_vector nested;
	struct parser_nested item;
	struct parser_nested *items;
	struct parser_style style;
	const struct parser_style *outer;
	struct css_rule rule;
	struct token_range kept;
	struct css_token *kept_tokens;
	struct css_selector *list;
	size_t made;
	size_t index;
	size_t start;
	size_t end;
	size_t open;
	size_t position;
	int custom;
	int whole_curly;
	int error;

	/* Splits the block into declarations (gathered in a buffer the declarations do not point into) and nested rules. */
	wb_vector_init(&nested, sizeof(struct parser_nested));
	kept_tokens = malloc((block.count + 1U) * sizeof(struct css_token));
	kept.tokens = kept_tokens;
	if (kept_tokens == NULL) {
		wb_vector_release(&nested);
		return ENOMEM;
	}
	kept.count = 0;
	index = 0;
	while (index < block.count && depth < PARSER_STYLE_DEPTH_MAX) {
		if (block.tokens[index].type == CSS_TOKEN_WHITESPACE || block.tokens[index].type == CSS_TOKEN_SEMICOLON) {
			index++;
			continue;
		}
		start = index;

		/* A nested at-rule (parser_at_rule drops one that may not be here). */
		if (block.tokens[index].type == CSS_TOKEN_AT_KEYWORD) {
			end = parser_skip_at_rule(block.tokens, block.count, index);
			item.kind = PARSER_NESTED_AT;
			item.body.tokens = block.tokens + start;
			item.body.count = end - start;
			if (wb_vector_push(&nested, &item) != 0) {
				free(kept_tokens);
				wb_vector_release(&nested);
				return ENOMEM;
			}
			index = end;
			continue;
		}

		/* A custom property's value (after its colon) may hold braces; a standard property may hold a single whole-value brace block. */
		position = index + 1U;
		while (position < block.count && block.tokens[position].type == CSS_TOKEN_WHITESPACE)
			position++;
		custom = 0;
		end = 0U;
		whole_curly = 0;
		if (position < block.count && block.tokens[position].type == CSS_TOKEN_COLON &&
		    block.tokens[index].type == CSS_TOKEN_IDENT) {
			if (block.tokens[index].length >= 2U &&
			    block.tokens[index].text[0] == '-' && block.tokens[index].text[1] == '-') {
				custom = 1;
			} else {
				whole_curly = parser_whole_curly_decl(block.tokens, block.count, position, &end);
			}
		}
		if (whole_curly) {
			open = block.count;
			position = end > 0 && block.tokens[end - 1U].type == CSS_TOKEN_SEMICOLON ? end - 1U : end;
		} else {
			position = index;
			open = block.count;
			while (position < block.count && block.tokens[position].type != CSS_TOKEN_SEMICOLON) {
				if (block.tokens[position].type == CSS_TOKEN_OPEN_CURLY && !custom) {
					open = position;
					break;
				}
				if (block.tokens[position].type == CSS_TOKEN_OPEN_PAREN || block.tokens[position].type == CSS_TOKEN_OPEN_SQUARE ||
				    block.tokens[position].type == CSS_TOKEN_FUNCTION || block.tokens[position].type == CSS_TOKEN_OPEN_CURLY) {
					position = parser_skip_block(block.tokens, block.count, position);
					continue;
				}
				position++;
			}
		}
		if (open < block.count) {
			end = parser_read_block(block.tokens, block.count, open, &item.body.count);
			item.kind = PARSER_NESTED_STYLE;
			item.prelude.tokens = block.tokens + start;
			item.prelude.count = open - start;
			item.body.tokens = block.tokens + open + 1U;
			if (wb_vector_push(&nested, &item) != 0) {
				free(kept_tokens);
				wb_vector_release(&nested);
				return ENOMEM;
			}
			index = end;
			continue;
		}

		/* A declaration after a nested rule goes with those right before it. */
		end = position < block.count ? position + 1U : position;
		if (nested.count != 0) {
			items = nested.items;
			items += nested.count - 1U;
			if (items->kind == PARSER_NESTED_DECLARATIONS) {
				items->body.count = (size_t)(block.tokens + end - items->body.tokens);
				index = end;
				continue;
			}

			/* The first of them. */
			item.kind = PARSER_NESTED_DECLARATIONS;
			item.body.tokens = block.tokens + start;
			item.body.count = end - start;
			if (wb_vector_push(&nested, &item) != 0) {
				free(kept_tokens);
				wb_vector_release(&nested);
				return ENOMEM;
			}
			index = end;
			continue;
		}

		/* One before them is the rule's own, kept (with its semicolon). */
		memcpy(kept_tokens + kept.count, block.tokens + start, (end - start) * sizeof(struct css_token));
		kept.count += end - start;
		index = end;
	}
	if (depth >= PARSER_STYLE_DEPTH_MAX) {
		memcpy(kept_tokens, block.tokens, block.count * sizeof(struct css_token));
		kept.count = block.count;
	}

	/* The rule itself (a group's, only when it has declarations). */
	memset(&rule, 0, sizeof(rule));
	rule.media = media;
	rule.container = state->container;
	rule.scope = state->scope;
	rule.layer = state->layer;
	rule.starting = state->starting;
	rule.selectors = (struct css_selector *)selectors;
	rule.selector_count = selector_count;
	error = parser_declarations(state->heap, &state->sheet->arena, kept, 0, state->sheet->quirks, &rule.declarations, &rule.declaration_count);
	free(kept_tokens);
	if (error != 0) {
		wb_vector_release(&nested);
		return error;
	}
	if (depth == 0 || rule.declaration_count != 0) {
		error = wb_vector_push(&state->rules, &rule);
		if (error != 0) {
			wb_vector_release(&nested);
			return ENOMEM;
		}
	}

	/* Its nested at-rules hold more of it; the rules in them are nested in it once. */
	style.selectors = selectors;
	style.selector_count = selector_count;
	style.depth = depth;
	if (depth == 0)
		style.depth = 1;

	/* The nested rules and the declarations after them, in order (the later rule wins at equal specificity). */
	items = nested.items;
	for (made = 0; made < nested.count; made++) {
		if (items[made].kind == PARSER_NESTED_AT) {
			outer = state->style;
			state->style = &style;
			error = parser_at_rule(state, items[made].body.tokens, items[made].body.count, media);
			state->style = outer;
		} else if (items[made].kind == PARSER_NESTED_DECLARATIONS) {
			error = parser_style_rule(state, selectors, selector_count, items[made].body, media, depth + 1);
		} else {
			error = parser_nested_selectors(state, selectors, selector_count, items[made].prelude, &list, &position);
			if (error == ENOMEM) {
				wb_vector_release(&nested);
				return error;
			}
			if (error != 0)
				continue;
			error = parser_style_rule(state, list, position, items[made].body, media, depth + 1);
		}
		if (error == ENOMEM) {
			wb_vector_release(&nested);
			return error;
		}
	}
	wb_vector_release(&nested);

	/* Succeeded: the rule and the rules nested in it are the sheet's. */
	return 0;
}

/*
 * Reads an @scope nested in a style rule: the rule's selectors are the root of a scope the @scope's own roots (relative to
 * it) and its rules are in; one without a prelude has the rule's element as its root.
 */
static int
parser_nested_scope(
	struct parser_state *state,
	const struct css_selector *selectors,
	size_t selector_count,
	struct token_range prelude,
	struct token_range body,
	const struct css_media *media)
{
	const struct css_scope *outer;
	const struct parser_style *style;
	struct css_scope *around;
	unsigned scope_depth;
	size_t index;
	int error;

	around = wb_arena_zalloc(&state->sheet->arena, sizeof(*around));
	if (around == NULL)
		return ENOMEM;
	around->parent = state->scope;
	around->roots = selectors;
	around->root_count = selector_count;
	outer = state->scope;
	state->scope = around;

	/* Its block is a list of rules of the scope, no more of the style rule. */
	style = state->style;
	state->style = NULL;
	scope_depth = state->scope_depth;
	state->scope_depth = state->rules_depth + 1U;
	index = 0;
	while (index < prelude.count && prelude.tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index == prelude.count)
		error = parser_rules(state, body.tokens, body.count, media);
	else
		error = parser_scope(state, prelude.tokens, prelude.count, body.tokens, body.count, media);
	state->scope_depth = scope_depth;
	state->style = style;
	state->scope = outer;
	return error;
}

/*
 * Reads the selector list of a nested style rule: & stands for the parent's selectors, and a selector
 * without & (or starting with a combinator) is relative to them.
 */
static int
parser_nested_selectors(
	struct parser_state *state,
	const struct css_selector *parents,
	size_t parent_count,
	struct token_range prelude,
	struct css_selector **selectors,
	size_t *count)
{
	struct parser_nest nest;
	const struct parser_nest *saved;
	struct css_selector *list;
	struct token_range one;
	size_t commas;
	size_t made;
	size_t start;
	size_t index;
	size_t scan;
	int depth;
	int combinator;
	int has_amp;
	int error;

	/* The list's size. */
	commas = 0;
	depth = 0;
	for (index = 0; index < prelude.count; index++) {
		if (prelude.tokens[index].type == CSS_TOKEN_FUNCTION || prelude.tokens[index].type == CSS_TOKEN_OPEN_PAREN)
			depth++;
		if (prelude.tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
			depth--;
		if (prelude.tokens[index].type == CSS_TOKEN_COMMA && depth == 0)
			commas++;
	}
	list = wb_arena_zalloc(&state->sheet->arena, (commas + 1U) * sizeof(*list));
	if (list == NULL)
		return ENOMEM;

	/* & is any of the parents. */
	nest.selectors = parents;
	nest.count = parent_count;
	nest.specificity = parser_best_specificity(parents, parent_count);
	saved = parser_nest_parent;
	parser_nest_parent = &nest;

	/* Each selector between the top-level commas. */
	made = 0;
	start = 0;
	depth = 0;
	error = 0;
	for (index = 0; index <= prelude.count && error == 0; index++) {
		if (index < prelude.count) {
			if (prelude.tokens[index].type == CSS_TOKEN_FUNCTION || prelude.tokens[index].type == CSS_TOKEN_OPEN_PAREN)
				depth++;
			if (prelude.tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
				depth--;
			if (prelude.tokens[index].type != CSS_TOKEN_COMMA || depth != 0)
				continue;
		}
		one.tokens = prelude.tokens + start;
		one.count = index - start;
		one = parser_trim(one);
		start = index + 1U;

		/* A leading combinator relates the selector to &. */
		combinator = CSS_COMBINATOR_NONE;
		if (one.count > 0 && one.tokens[0].type == CSS_TOKEN_DELIM) {
			if (one.tokens[0].delim == '>')
				combinator = CSS_COMBINATOR_CHILD;
			if (one.tokens[0].delim == '+')
				combinator = CSS_COMBINATOR_NEXT;
			if (one.tokens[0].delim == '~')
				combinator = CSS_COMBINATOR_SUBSEQUENT;
			if (combinator != CSS_COMBINATOR_NONE) {
				one.tokens++;
				one.count--;
				one = parser_trim(one);
			}
		}

		/* Without & anywhere, the selector is below &. */
		has_amp = 0;
		for (scan = 0; scan < one.count; scan++) {
			if (one.tokens[scan].type == CSS_TOKEN_DELIM && one.tokens[scan].delim == '&')
				has_amp = 1;
		}
		error = parser_selector(state->heap, &state->sheet->arena, one, &list[made]);
		if (error != 0)
			break;
		if (!has_amp || combinator != CSS_COMBINATOR_NONE) {
			error = parser_prepend_nest(&state->sheet->arena, &list[made], &nest, combinator == CSS_COMBINATOR_NONE ? CSS_COMBINATOR_DESCENDANT : combinator);
			if (error != 0)
				break;
		}
		made++;
	}
	parser_nest_parent = saved;
	if (error != 0)
		return error;

	/* Succeeded: the list is relative to the parent rule. */
	*selectors = list;
	*count = made;
	return 0;
}

/* Puts & (any of the parent's selectors) before a selector, joined by a combinator. */
static int
parser_prepend_nest(
	struct wb_arena *arena,
	struct css_selector *selector,
	const struct parser_nest *nest,
	int combinator)
{
	struct css_compound *compounds;
	struct css_simple *simple;

	simple = wb_arena_zalloc(arena, sizeof(*simple));
	if (simple == NULL)
		return ENOMEM;
	simple->kind = CSS_SIMPLE_PSEUDO_CLASS;
	simple->pseudo = CSS_PSEUDO_IS;
	simple->arguments = nest->selectors;
	simple->argument_count = nest->count;
	compounds = wb_arena_alloc(arena, (selector->count + 1U) * sizeof(*compounds));
	if (compounds == NULL)
		return ENOMEM;
	memset(&compounds[0], 0, sizeof(compounds[0]));
	compounds[0].simples = simple;
	compounds[0].count = 1;
	compounds[0].combinator = CSS_COMBINATOR_NONE;
	compounds[0].pseudo_element = CSS_PSEUDO_ELEMENT_NONE;
	memcpy(compounds + 1, selector->compounds, selector->count * sizeof(*compounds));
	compounds[1].combinator = combinator;
	selector->compounds = compounds;
	selector->count++;
	selector->specificity += nest->specificity;

	/* Computes the combined nesting depth now that the parent selectors are attached. */
	selector->depth = parser_selector_depth(selector);
	if (selector->depth > PARSER_SELECTOR_DEPTH_MAX)
		return EINVAL;

	/* Succeeded: the parent selectors precede the nested selector. */
	return 0;
}

/* Computes how deeply the selector lists inside a selector's pseudo-classes nest. */
static uint32_t
parser_selector_depth(
	const struct css_selector *selector)
{
	const struct css_compound *compound;
	const struct css_simple *simple;
	uint32_t depth;
	size_t compound_index;
	size_t simple_index;
	size_t argument;

	/* Each argument's own depth is already known, so one flat pass finds the deepest level. */
	depth = 0U;
	for (compound_index = 0U; compound_index < selector->count; compound_index++) {
		compound = &selector->compounds[compound_index];

		/* Checks every simple selector of this compound. */
		for (simple_index = 0U; simple_index < compound->count; simple_index++) {
			simple = &compound->simples[simple_index];

			/* Each argument list adds one level above its deepest argument selector. */
			for (argument = 0U; argument < simple->argument_count; argument++) {
				if (simple->arguments[argument].depth >= depth)
					depth = simple->arguments[argument].depth + 1U;
			}
		}
	}

	/* Reports the maximum pseudo-class selector nesting depth of this selector. */
	return depth;
}

/* Parses a selector list (comma separated). */
static int
parser_selectors(
	struct vm_heap *heap,
	struct wb_arena *arena,
	struct token_range prelude,
	struct css_selector **selectors,
	size_t *count)
{
	struct token_range one;
	struct css_selector *list;
	size_t start;
	size_t index;
	size_t commas;
	size_t made;
	int depth;
	int error;

	/* Counts the selectors to size the list (commas inside a function's arguments do not part them). */
	commas = 0;
	depth = 0;
	for (index = 0; index < prelude.count; index++) {
		if (prelude.tokens[index].type == CSS_TOKEN_FUNCTION || prelude.tokens[index].type == CSS_TOKEN_OPEN_PAREN)
			depth++;
		if (prelude.tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
			depth--;
		if (prelude.tokens[index].type == CSS_TOKEN_COMMA && depth == 0)
			commas++;
	}

	/* Makes room for them. */
	list = wb_arena_zalloc(arena, (commas + 1U) * sizeof(*list));
	if (list == NULL)
		return ENOMEM;

	/* Parses each selector between the top-level commas. */
	made = 0;
	start = 0;
	depth = 0;
	for (index = 0; index <= prelude.count; index++) {
		if (index < prelude.count) {
			if (prelude.tokens[index].type == CSS_TOKEN_FUNCTION || prelude.tokens[index].type == CSS_TOKEN_OPEN_PAREN)
				depth++;
			if (prelude.tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
				depth--;
			if (prelude.tokens[index].type != CSS_TOKEN_COMMA || depth != 0)
				continue;
		}

		/* The selector between the last comma and this one. */
		one.tokens = prelude.tokens + start;
		one.count = index - start;
		one = parser_trim(one);
		error = parser_selector(heap, arena, one, &list[made]);
		if (error != 0)
			return error;
		made++;
		start = index + 1U;
	}

	/* Succeeded: the list holds every selector. */
	*selectors = list;
	*count = made;
	return 0;
}

/* Parses one complex selector: compounds joined by combinators. */
static int
parser_selector(
	struct vm_heap *heap,
	struct wb_arena *arena,
	struct token_range tokens,
	struct css_selector *selector)
{
	struct wb_vector compounds;
	struct css_compound compound;
	const struct css_compound *last;
	size_t position;
	size_t index;
	int last_shadow;
	int combinator;
	int separated;
	int error;

	/* An empty selector is invalid. */
	if (tokens.count == 0)
		return EINVAL;

	/* Reads compounds and the combinators between them. */
	wb_vector_init(&compounds, sizeof(struct css_compound));
	selector->specificity = 0;
	index = 0;
	combinator = CSS_COMBINATOR_NONE;
	while (index < tokens.count) {
		/* One compound. */
		error = parser_compound(heap, arena, tokens.tokens, tokens.count, &index, &compound, &selector->specificity);
		if (error != 0) {
			wb_vector_release(&compounds);
			return error;
		}

		/*
		 * A pseudo-element (::part() and ::slotted() too) is in the last compound, and an argument of a logical
		 * pseudo-class after one is a single compound.
		 */
		if (compounds.count != 0) {
			last = wb_vector_at(&compounds, compounds.count - 1U);
			last_shadow = 0;
			for (position = 0; position < last->count; position++) {
				if (last->simples[position].kind == CSS_SIMPLE_PART || last->simples[position].kind == CSS_SIMPLE_SLOTTED)
					last_shadow = 1;
			}
			if (parser_after != 0 || last->pseudo_element != CSS_PSEUDO_ELEMENT_NONE || last_shadow) {
				wb_vector_release(&compounds);
				return EINVAL;
			}
		}

		/* The combinator joins it to the compound before. */
		compound.combinator = combinator;
		error = wb_vector_push(&compounds, &compound);
		if (error != 0) {
			wb_vector_release(&compounds);
			return ENOMEM;
		}

		/* The combinator to the next compound: whitespace, or >, + or ~ with optional whitespace. */
		if (index >= tokens.count)
			break;
		combinator = CSS_COMBINATOR_DESCENDANT;
		separated = 0;
		while (index < tokens.count && tokens.tokens[index].type == CSS_TOKEN_WHITESPACE) {
			separated = 1;
			index++;
		}

		/* Recognizes an explicit combinator even without surrounding spaces. */
		if (index < tokens.count && tokens.tokens[index].type == CSS_TOKEN_DELIM) {
			if (tokens.tokens[index].delim == '>') {
				combinator = CSS_COMBINATOR_CHILD;
			} else if (tokens.tokens[index].delim == '+') {
				combinator = CSS_COMBINATOR_NEXT;
			} else if (tokens.tokens[index].delim == '~') {
				combinator = CSS_COMBINATOR_SUBSEQUENT;
			}

			/* An explicit combinator may be followed by whitespace. */
			if (combinator != CSS_COMBINATOR_DESCENDANT) {
				index++;
				while (index < tokens.count && tokens.tokens[index].type == CSS_TOKEN_WHITESPACE)
					index++;
			}
		}

		/* Adjacent type or universal tokens cannot begin another compound. */
		if (combinator == CSS_COMBINATOR_DESCENDANT && !separated) {
			wb_vector_release(&compounds);
			return EINVAL;
		}

		/* A combinator needs a compound after it. */
		if (index >= tokens.count) {
			wb_vector_release(&compounds);
			return EINVAL;
		}
	}

	/* Moves the compounds into the arena. */
	selector->compounds = wb_arena_alloc(arena, compounds.count * sizeof(struct css_compound));
	if (selector->compounds == NULL) {
		wb_vector_release(&compounds);
		return ENOMEM;
	}

	/* Copies them. */
	memcpy(selector->compounds, compounds.items, compounds.count * sizeof(struct css_compound));
	selector->count = compounds.count;
	wb_vector_release(&compounds);

	/* Records how deeply this selector's pseudo-classes nest and refuses excess depth. */
	selector->depth = parser_selector_depth(selector);
	if (selector->depth > PARSER_SELECTOR_DEPTH_MAX)
		return EINVAL;

	/* Succeeded: the selector is complete. */
	return 0;
}

/* Parses one compound selector starting at *index, adding to the specificity. */
static int
parser_compound(
	struct vm_heap *heap,
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	struct css_compound *compound,
	uint32_t *specificity)
{
	struct css_simple simples[PARSER_SIMPLES_MAX];
	struct css_simple *simple;
	struct css_selector *filtered;
	const struct css_token *token;
	const struct css_token *element;
	size_t made;
	size_t end;
	size_t kept;
	size_t parent_index;
	int allowed;
	int before;
	int saved;
	int error;
	int rule;
	int has_nested;
	int starts_type;
	int nested;

	/*
	 * Reads simple selectors until whitespace, a combinator or the end.  What may come after a pseudo-element
	 * (PARSER_AFTER_*) is its rule, -1 before one; an argument of a logical pseudo-class after one starts with it.
	 */
	made = 0;
	compound->pseudo_element = CSS_PSEUDO_ELEMENT_NONE;
	compound->pseudo_name = NULL;
	compound->pseudo_class_count = 0;
	element = NULL;
	rule = parser_after - 1;
	nested = 0;
	while (*index < count && made < PARSER_SIMPLES_MAX) {
		token = &tokens[*index];
		simple = &simples[made];
		memset(simple, 0, sizeof(*simple));
		before = rule;
		allowed = 0;

		/* A type or universal selector, with or without a namespace prefix, comes first in its compound. */
		starts_type = 0;
		if (made == 0)
			starts_type = parser_type_starts(token);

		/* Reads the simple selector by what it starts with. */
		if (starts_type) {
			error = parser_type(heap, tokens, count, index, simple, specificity);
			if (error != 0)
				return error;
		} else if (token->type == CSS_TOKEN_DELIM && token->delim == '&' && parser_nest_parent != NULL) {
			/* The nesting selector inside a style rule: any of the parent rule's selectors (filtering out :has() inside :has()). */
			simple->kind = CSS_SIMPLE_PSEUDO_CLASS;
			nested = 1;
			*specificity += parser_nest_parent->specificity;
			if (parser_in_has > 0) {
				kept = 0U;
				for (parent_index = 0U; parent_index < parser_nest_parent->count; parent_index++) {
					has_nested = parser_selector_contains_has(&parser_nest_parent->selectors[parent_index]);
					if (!has_nested)
						kept++;
				}
				if (kept == 0U) {
					simple->pseudo = CSS_PSEUDO_NEVER;
				} else if (kept == parser_nest_parent->count) {
					simple->pseudo = CSS_PSEUDO_IS;
					simple->arguments = parser_nest_parent->selectors;
					simple->argument_count = parser_nest_parent->count;
				} else {
					filtered = wb_arena_alloc(arena, kept * sizeof(*filtered));
					if (filtered == NULL)
						return ENOMEM;
					kept = 0U;
					for (parent_index = 0U; parent_index < parser_nest_parent->count; parent_index++) {
						has_nested = parser_selector_contains_has(&parser_nest_parent->selectors[parent_index]);
						if (!has_nested)
							filtered[kept++] = parser_nest_parent->selectors[parent_index];
					}
					simple->pseudo = CSS_PSEUDO_IS;
					simple->arguments = filtered;
					simple->argument_count = kept;
				}
			} else {
				simple->pseudo = CSS_PSEUDO_IS;
				simple->arguments = parser_nest_parent->selectors;
				simple->argument_count = parser_nest_parent->count;
			}
		} else if (token->type == CSS_TOKEN_DELIM && token->delim == '&') {
			/* The nesting selector: the scope's root (or the root element), adding no specificity. */
			simple->kind = CSS_SIMPLE_PSEUDO_CLASS;
			simple->pseudo = CSS_PSEUDO_SCOPE_NEST;
		} else if (token->type == CSS_TOKEN_HASH && token->hash_is_id) {
			/* An id selector. */
			simple->kind = CSS_SIMPLE_ID;
			simple->name = parser_atom(heap, token, parser_fold_names);
			if (simple->name == NULL)
				return ENOMEM;
			*specificity += 1U << 16;
		} else if (token->type == CSS_TOKEN_DELIM && token->delim == '.' &&
		    *index + 1U < count && tokens[*index + 1U].type == CSS_TOKEN_IDENT) {
			/* A class selector. */
			(*index)++;
			simple->kind = CSS_SIMPLE_CLASS;
			simple->name = parser_atom(heap, &tokens[*index], parser_fold_names);
			if (simple->name == NULL)
				return ENOMEM;
			*specificity += 1U << 8;
		} else if (token->type == CSS_TOKEN_OPEN_SQUARE) {
			/* An attribute selector up to its closing bracket. */
			end = parser_skip_block(tokens, count, *index);
			if (end <= *index + 1U || tokens[end - 1U].type != CSS_TOKEN_CLOSE_SQUARE)
				return EINVAL;
			error = parser_attribute(heap, tokens + *index + 1U, end - *index - 2U, simple);
			if (error != 0)
				return error;
			*index = end - 1U;
			*specificity += 1U << 8;
		} else if (token->type == CSS_TOKEN_COLON) {
			/* A pseudo-class, or with a second colon a pseudo-element. */
			(*index)++;
			if (*index >= count)
				return EINVAL;
			if (tokens[*index].type == CSS_TOKEN_COLON) {
				(*index)++;
				if (*index >= count)
					return EINVAL;

				/* ::part() and ::slotted() keep the subject element's own compound. */
				if (tokens[*index].type == CSS_TOKEN_FUNCTION &&
				    (css_ident_equal(&tokens[*index], "part") || css_ident_equal(&tokens[*index], "slotted"))) {
					if (before >= 0)
						return EINVAL;
					error = parser_shadow_pseudo(heap, arena, tokens, count, index, simple, specificity);
					if (error != 0)
						return error;
					rule = PARSER_AFTER_SLOTTED;
					if (simple->kind == CSS_SIMPLE_PART)
						rule = PARSER_AFTER_PART;
					made++;
					(*index)++;
					continue;
				}

				/*
				 * After another pseudo-element only ::marker of ::before or ::after, and ::scroll-marker of ::column.  The
				 * element ::part() or ::slotted() names has the pseudo-elements of any other.
				 */
				if (before == PARSER_AFTER_PART || before == PARSER_AFTER_SLOTTED) {
					if (parser_after != 0)
						return EINVAL;
					allowed = 1;
				} else if (before >= 0) {
					if (parser_after != 0 || element == NULL)
						return EINVAL;
					allowed = (compound->pseudo_element == CSS_PSEUDO_ELEMENT_BEFORE ||
					    compound->pseudo_element == CSS_PSEUDO_ELEMENT_AFTER) && css_ident_equal(&tokens[*index], "marker");
					if (!allowed)
						allowed = css_ident_equal(element, "column") && css_ident_equal(&tokens[*index], "scroll-marker");
					if (!allowed)
						return EINVAL;
				}
				element = &tokens[*index];
				error = parser_pseudo_element(tokens, count, index, simple, &rule);
				if (error != 0)
					return error;
				compound->pseudo_element = simple->pseudo;
				*specificity += 1U;

				/* A highlight's name, the argument before the closing parenthesis. */
				if (simple->pseudo == CSS_PSEUDO_ELEMENT_HIGHLIGHT) {
					size_t at;

					at = *index - 1U;
					while (at > 0 && tokens[at].type == CSS_TOKEN_WHITESPACE)
						at--;
					compound->pseudo_name = parser_atom(heap, &tokens[at], 0);
					if (compound->pseudo_name == NULL)
						return ENOMEM;
				}

				/* A view transition one reads its name; a functional pseudo-element's other arguments are skipped. */
				if (simple->pseudo >= CSS_PSEUDO_ELEMENT_VT_ROOT && simple->pseudo <= CSS_PSEUDO_ELEMENT_VT_NEW) {
					error = parser_view_transition_argument(heap, tokens, count, index, compound);
					if (error != 0)
						return error;

					/* A name counts as a type selector, and the classes together as one class selector. */
					if (compound->pseudo_name != NULL)
						*specificity += 1U;
					if (compound->pseudo_class_count != 0)
						*specificity += 1U << 8;
				}
			} else {
				/* After a pseudo-element only the pseudo-classes its rule names, and the logical ones held to it. */
				if (before >= 0) {
					allowed = parser_after_allows(&tokens[*index], before);
					if (!allowed)
						return EINVAL;
				}
				saved = parser_after;
				parser_after = before + 1;
				error = parser_pseudo(heap, arena, tokens, count, index, simple, specificity);
				parser_after = saved;
				if (error != 0)
					return error;
				if (simple->kind == CSS_SIMPLE_PSEUDO_ELEMENT) {
					compound->pseudo_element = simple->pseudo;
					element = token + 1;
					rule = PARSER_AFTER_NONE;
				}
			}
		} else {
			break;
		}

		/* The simple selector is complete (after a pseudo-element it must be one its rule allows). */
		if (before >= 0 && !allowed)
			return EINVAL;
		made++;
		(*index)++;
	}

	/* A compound needs at least one simple selector. */
	if (made == 0)
		return EINVAL;

	/* One without a type selector takes the sheet's default namespace. */
	if (parser_spaces != NULL) {
		error = parser_default_space(simples, &made, nested);
		if (error != 0)
			return error;
	}

	/* Moves the simple selectors into the arena. */
	compound->simples = wb_arena_alloc(arena, made * sizeof(struct css_simple));
	if (compound->simples == NULL)
		return ENOMEM;
	memcpy(compound->simples, simples, made * sizeof(struct css_simple));
	compound->count = made;
	compound->combinator = CSS_COMBINATOR_NONE;

	/* Succeeded: the compound is complete. */
	return 0;
}

/* Tells whether a token can start a type or universal selector: a name, *, or the | of a name in no namespace. */
static int
parser_type_starts(
	const struct css_token *token)
{
	/* A name. */
	if (token->type == CSS_TOKEN_IDENT)
		return 1;

	/* The universal selector, or the | before a name. */
	if (token->type != CSS_TOKEN_DELIM)
		return 0;
	if (token->delim == '*' || token->delim == '|')
		return 1;

	/* Anything else is another simple selector. */
	return 0;
}

/*
 * Reads a type or universal selector at *index: name, *, *|x, |x or prefix|x, x being a name or *, with nothing around the
 * |.  A prefix no @namespace declares makes the selector invalid.  *index is left on the last token of the selector.
 */
static int
parser_type(
	struct vm_heap *heap,
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	struct css_simple *simple,
	uint32_t *specificity)
{
	const struct css_token *first;
	const struct css_token *local;
	const struct parser_space *space;
	size_t at;

	/* A prefix is written when a | follows the first token, or stands first itself. */
	at = *index;
	first = &tokens[at];
	simple->space = CSS_NS_FREE;
	if (first->type == CSS_TOKEN_DELIM && first->delim == '|') {
		/* |x: no namespace. */
		simple->space = CSS_NS_NONE;
		at += 1U;
	} else if (at + 1U < count && tokens[at + 1U].type == CSS_TOKEN_DELIM && tokens[at + 1U].delim == '|') {
		/* *|x: any namespace; prefix|x: the declared one, without which the selector is invalid. */
		if (first->type == CSS_TOKEN_IDENT) {
			/* The prefix must have been declared. */
			space = parser_space_find(first->text, first->length);
			if (space == NULL)
				return EINVAL;
			parser_space_take(simple, space);
		}
		at += 2U;
	} else {
		/* x alone is in the default namespace, when one is declared. */
		space = parser_space_find(NULL, 0);

		/* Without one it asks for none. */
		if (space != NULL)
			parser_space_take(simple, space);
	}

	/* The name or * the selector asks for. */
	if (at >= count)
		return EINVAL;
	local = &tokens[at];
	if (local->type == CSS_TOKEN_DELIM && local->delim == '*') {
		simple->kind = CSS_SIMPLE_UNIVERSAL;
		*index = at;
		return 0;
	}

	/* Anything else is no selector. */
	if (local->type != CSS_TOKEN_IDENT)
		return EINVAL;

	/* A type selector: the name folded to lower case, and as written for the documents that match with case. */
	simple->kind = CSS_SIMPLE_TYPE;
	simple->name = parser_atom(heap, local, 1);
	if (simple->name == NULL)
		return ENOMEM;
	simple->exact = parser_atom(heap, local, 0);
	if (simple->exact == NULL)
		return ENOMEM;
	*specificity += 1U;
	*index = at;

	/* Succeeded: the simple selector is read. */
	return 0;
}

/* Parses the inside of an attribute selector: a name, and optionally a comparison and a value. */
static int
parser_attribute(
	struct vm_heap *heap,
	const struct css_token *tokens,
	size_t count,
	struct css_simple *simple)
{
	struct token_range range;
	const struct css_token *operator_token;
	const struct parser_space *space;
	size_t index;
	size_t first;
	int insensitive;
	int sensitive;

	/*
	 * The name comes first, after *| (any namespace), | (no namespace, as without it) or a prefix an @namespace declares,
	 * written next to it.  The default namespace is not an attribute's.
	 */
	range.tokens = tokens;
	range.count = count;
	range = parser_trim(range);
	first = 0;
	if (range.count >= 3 && range.tokens[0].type == CSS_TOKEN_DELIM && range.tokens[0].delim == '*' &&
	    range.tokens[1].type == CSS_TOKEN_DELIM && range.tokens[1].delim == '|') {
		simple->any_namespace = 1;
		first = 2;
	} else if (range.count >= 2 && range.tokens[0].type == CSS_TOKEN_DELIM && range.tokens[0].delim == '|') {
		first = 1;
	} else if (range.count >= 3 && range.tokens[0].type == CSS_TOKEN_IDENT && range.tokens[1].type == CSS_TOKEN_DELIM &&
	    range.tokens[1].delim == '|' && range.tokens[2].type == CSS_TOKEN_IDENT) {
		/* x|name; x|=value is a comparison, which the name test above leaves alone. */
		space = parser_space_find(range.tokens[0].text, range.tokens[0].length);
		if (space == NULL)
			return EINVAL;
		parser_space_take(simple, space);
		first = 2;
	}
	if (range.count <= first || range.tokens[first].type != CSS_TOKEN_IDENT)
		return EINVAL;
	simple->kind = CSS_SIMPLE_ATTRIBUTE;
	simple->match = CSS_MATCH_EXISTS;
	simple->name = parser_atom(heap, &range.tokens[first], 1);
	simple->exact = parser_atom(heap, &range.tokens[first], 0);
	if (simple->name == NULL || simple->exact == NULL)
		return ENOMEM;
	index = first + 1U;
	while (index < range.count && range.tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index >= range.count)
		return 0;

	/* The comparison: = alone, or one of ~ | ^ $ * before =. */
	operator_token = &range.tokens[index];
	if (operator_token->type != CSS_TOKEN_DELIM)
		return EINVAL;
	switch (operator_token->delim) {
	case '=':
		simple->match = CSS_MATCH_EQUAL;
		break;
	case '~':
		simple->match = CSS_MATCH_INCLUDES;
		break;
	case '|':
		simple->match = CSS_MATCH_DASH;
		break;
	case '^':
		simple->match = CSS_MATCH_PREFIX;
		break;
	case '$':
		simple->match = CSS_MATCH_SUFFIX;
		break;
	case '*':
		simple->match = CSS_MATCH_SUBSTRING;
		break;
	default:
		return EINVAL;
	}

	/* Skips whitespace after the value. */
	index++;
	if (simple->match != CSS_MATCH_EQUAL) {
		if (index >= range.count || range.tokens[index].type != CSS_TOKEN_DELIM || range.tokens[index].delim != '=')
			return EINVAL;
		index++;
	}

	/* The value: an identifier or a string, then optionally the i or s flag. */
	while (index < range.count && range.tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index >= range.count)
		return EINVAL;
	if (range.tokens[index].type != CSS_TOKEN_IDENT && range.tokens[index].type != CSS_TOKEN_STRING)
		return EINVAL;
	simple->value = parser_atom(heap, &range.tokens[index], 0);
	if (simple->value == NULL)
		return ENOMEM;
	index++;
	while (index < range.count && range.tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index < range.count) {
		if (range.tokens[index].type != CSS_TOKEN_IDENT)
			return EINVAL;
		insensitive = css_ident_equal(&range.tokens[index], "i");
		sensitive = css_ident_equal(&range.tokens[index], "s");
		if (!insensitive && !sensitive)
			return EINVAL;
		simple->case_insensitive = insensitive;
		simple->case_sensitive = sensitive;
		index++;
	}

	/* A flag must be the selector's final token. */
	if (index != range.count)
		return EINVAL;

	/* Succeeded: the attribute selector is complete. */
	return 0;
}

/*
 * Reads a pseudo-class at *index (a name, or a function to its closing
 * parenthesis, where *index is left) into a simple selector and adds its
 * specificity; one this pass does not know makes the selector invalid.
 * The legacy single-colon :before and :after are pseudo-elements.
 */
static int
parser_pseudo(
	struct vm_heap *heap,
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	struct css_simple *simple,
	uint32_t *specificity)
{
	const struct css_token *token;
	struct token_range arguments;
	size_t end;
	size_t position;
	int forgiving;
	int found;
	int same;
	int error;

	/* Only identifiers and functions name pseudo-classes. */
	token = &tokens[*index];
	if (token->type != CSS_TOKEN_IDENT && token->type != CSS_TOKEN_FUNCTION)
		return EINVAL;
	simple->kind = CSS_SIMPLE_PSEUDO_CLASS;
	simple->pseudo = CSS_PSEUDO_NEVER;

	/* A name: the legacy pseudo-elements, then the pseudo-classes this pass evaluates. */
	if (token->type == CSS_TOKEN_IDENT) {
		same = css_ident_equal(token, "before");
		if (!same)
			same = css_ident_equal(token, "after");
		if (!same)
			same = css_ident_equal(token, "first-line");
		if (!same)
			same = css_ident_equal(token, "first-letter");
		if (same) {
			*specificity += 1U;
			return parser_pseudo_element(tokens, count, index, simple, &same);
		}

		/* Looks the name up: an unknown one makes the selector invalid. */
		found = 0;
		for (position = 0; parser_pseudo_names[position].name != NULL; position++) {
			same = css_ident_equal(token, parser_pseudo_names[position].name);
			if (same) {
				simple->pseudo = parser_pseudo_names[position].pseudo;
				found = 1;
				break;
			}
		}
		if (!found)
			return EINVAL;

		/* The user agent's own pseudo-class is unknown anywhere else. */
		if ((simple->pseudo == CSS_PSEUDO_NATIVE_LOOK || simple->pseudo == CSS_PSEUDO_FULLSCREEN_ANCESTOR) && !parser_user_agent)
			return EINVAL;

		/*
		 * What a pseudo-element draws has no focus of its own, so the focus of the element it is in does not reach it
		 * (a ::part() is an element, which has).
		 */
		if (parser_after != 0 && parser_after != PARSER_AFTER_PART + 1 &&
		    (simple->pseudo == CSS_PSEUDO_FOCUS ||
		     simple->pseudo == CSS_PSEUDO_FOCUS_VISIBLE ||
		     simple->pseudo == CSS_PSEUDO_FOCUS_WITHIN))
			simple->pseudo = CSS_PSEUDO_NEVER;

		/* A pseudo-class counts as a class. */
		*specificity += 1U << 8;
		return 0;
	}

	/* A function: its arguments run to its closing parenthesis, where the index is left. */
	end = parser_skip_block(tokens, count, *index);
	if (end <= *index + 1U || tokens[end - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;
	arguments.tokens = tokens + *index + 1U;
	arguments.count = end - *index - 1U;
	if (arguments.count > 0 && tokens[end - 1U].type == CSS_TOKEN_CLOSE_PAREN)
		arguments.count--;
	arguments = parser_trim(arguments);
	*index = end - 1U;

	/* Looks the function up: an unknown one makes the selector invalid. */
	found = 0;
	for (position = 0; parser_pseudo_functions[position].name != NULL; position++) {
		same = css_ident_equal(token, parser_pseudo_functions[position].name);
		if (same) {
			simple->pseudo = parser_pseudo_functions[position].pseudo;
			found = 1;
			break;
		}
	}
	if (!found)
		return EINVAL;

	/* The kind of function picks how its arguments are read. */
	switch (simple->pseudo) {
	case CSS_PSEUDO_NOT:
	case CSS_PSEUDO_IS:
	case CSS_PSEUDO_HOST_FN:
	case CSS_PSEUDO_HOST_CONTEXT:
		/* Selectors, which :is() and :where() forgive (but not :-webkit-any()); :where() adds nothing to the specificity. */
		forgiving = simple->pseudo == CSS_PSEUDO_IS && !css_ident_equal(token, "-webkit-any");
		same = css_ident_equal(token, "where");
		if (same) {
			error = parser_pseudo_arguments(heap, arena, arguments, 0, forgiving, simple, NULL);
		} else {
			error = parser_pseudo_arguments(heap, arena, arguments, 0, forgiving, simple, specificity);
		}

		/* An argument a list that does not forgive cannot read drops the rule; one with none it can read never matches. */
		if (error == ENOMEM)
			return error;
		if (error != 0 && (!forgiving || parser_strict))
			return error;
		if (error != 0) {
			simple->pseudo = CSS_PSEUDO_NEVER;
			return 0;
		}

		/* :-webkit-any(), :host() and :host-context() take compound selectors. */
		if (!forgiving && simple->pseudo != CSS_PSEUDO_NOT) {
			for (position = 0; position < simple->argument_count; position++) {
				if (simple->arguments[position].count != 1U)
					return EINVAL;
			}
		}
		return 0;
	case CSS_PSEUDO_HAS:
		/* Relative selectors; :has() cannot be nested inside another :has(). */
		if (parser_in_has > 0)
			return EINVAL;
		parser_in_has++;
		error = parser_pseudo_arguments(heap, arena, arguments, 1, 0, simple, specificity);
		parser_in_has--;

		/* :has() is not forgiving: an argument it cannot read makes the selector invalid. */
		return error;
	case CSS_PSEUDO_LANG:
	case CSS_PSEUDO_STATE:
		/* A functional language or state selector must actually close its argument list. */
		if (tokens[end - 1U].type != CSS_TOKEN_CLOSE_PAREN)
			return EINVAL;

		/* A language or state selector takes one nonempty CSS identifier. */
		if (arguments.count != 1U)
			return EINVAL;

		/* Rejects malformed arguments rather than treating them as unknown language. */
		if (arguments.tokens[0].type != CSS_TOKEN_IDENT)
			return EINVAL;

		/* Keeps the parameter as an ordinary traced atom, with its case. */
		simple->value = parser_atom(heap, &arguments.tokens[0], 0);
		if (simple->value == NULL)
			return ENOMEM;

		/* It contributes the specificity of a pseudo-class. */
		*specificity += 1U << 8;
		return 0;
	case CSS_PSEUDO_DIR:
		/* One identifier: ltr or rtl, in any case; another word is valid and matches nothing. */
		if (arguments.count != 1U || arguments.tokens[0].type != CSS_TOKEN_IDENT)
			return EINVAL;
		simple->nth_a = CASCADE_DIR_NONE;
		if (css_ident_equal(&arguments.tokens[0], "ltr"))
			simple->nth_a = CASCADE_DIR_LTR;
		else if (css_ident_equal(&arguments.tokens[0], "rtl"))
			simple->nth_a = CASCADE_DIR_RTL;

		/* The direction contributes the specificity of a pseudo-class. */
		*specificity += 1U << 8;
		return 0;
	case CSS_PSEUDO_ACTIVE_VT_TYPE:
		/* Identifiers separated by commas, kept as one space-separated atom. */
		error = parser_type_list(heap, arguments, simple);
		if (error != 0)
			return error;
		*specificity += 1U << 8;
		return 0;
	case CSS_PSEUDO_NTH_CHILD:
	case CSS_PSEUDO_NTH_LAST_CHILD:
	case CSS_PSEUDO_NTH_OF_TYPE:
	case CSS_PSEUDO_NTH_LAST_OF_TYPE:
		/* an+b, counted as a class; :nth-child() and :nth-last-child() may go on with "of" and a selector list. */
		{
			struct token_range nth;
			size_t of;
			int nesting;

			nth = arguments;
			of = arguments.count;
			nesting = 0;
			if (simple->pseudo == CSS_PSEUDO_NTH_CHILD || simple->pseudo == CSS_PSEUDO_NTH_LAST_CHILD) {
				for (position = 0; position < arguments.count; position++) {
					if (arguments.tokens[position].type == CSS_TOKEN_FUNCTION || arguments.tokens[position].type == CSS_TOKEN_OPEN_PAREN)
						nesting++;
					if (arguments.tokens[position].type == CSS_TOKEN_CLOSE_PAREN)
						nesting--;
					if (nesting == 0 && arguments.tokens[position].type == CSS_TOKEN_IDENT &&
					    css_ident_equal(&arguments.tokens[position], "of")) {
						of = position;
						break;
					}
				}
			}
			nth.count = of;
			nth = parser_trim(nth);
			error = parser_nth(nth, &simple->nth_a, &simple->nth_b);
			if (error != 0)
				return error;
			*specificity += 1U << 8;
			if (of < arguments.count) {
				struct token_range list;

				list.tokens = arguments.tokens + of + 1U;
				list.count = arguments.count - of - 1U;
				list = parser_trim(list);
				error = parser_pseudo_arguments(heap, arena, list, 0, 0, simple, specificity);
				if (error != 0)
					return error;
			}
		}
		return 0;
	default:
		return EINVAL;
	}
}

/* Reads the identifiers of :active-view-transition-type() into one space-separated atom. */
static int
parser_type_list(
	struct vm_heap *heap,
	struct token_range arguments,
	struct css_simple *simple)
{
	uint16_t joined[256];
	size_t used;
	size_t index;
	size_t at;
	int expect_ident;

	used = 0;
	expect_ident = 1;
	for (index = 0; index < arguments.count; index++) {
		if (arguments.tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (expect_ident) {
			if (arguments.tokens[index].type != CSS_TOKEN_IDENT)
				return EINVAL;
			if (used + arguments.tokens[index].length + 1U > 256U)
				return EINVAL;
			if (used != 0)
				joined[used++] = ' ';
			for (at = 0; at < arguments.tokens[index].length; at++)
				joined[used++] = arguments.tokens[index].text[at];
			expect_ident = 0;
		} else {
			if (arguments.tokens[index].type != CSS_TOKEN_COMMA)
				return EINVAL;
			expect_ident = 1;
		}
	}
	if (used == 0 || expect_ident)
		return EINVAL;
	simple->value = css_atom_from_units(heap, joined, used);
	return simple->value == NULL ? ENOMEM : 0;
}

/* Reads ::part(ident+) or ::slotted(selector); the index is the function token and ends on its closing parenthesis. */
static int
parser_shadow_pseudo(
	struct vm_heap *heap,
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	struct css_simple *simple,
	uint32_t *specificity)
{
	struct token_range arguments;
	uint16_t joined[256];
	size_t used;
	size_t end;
	size_t position;
	size_t at;
	int part;
	int error;

	part = css_ident_equal(&tokens[*index], "part");
	end = parser_skip_block(tokens, count, *index);
	if (end <= *index + 1U || tokens[end - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;
	arguments.tokens = tokens + *index + 1U;
	arguments.count = end - *index - 2U;
	arguments = parser_trim(arguments);
	if (arguments.count == 0)
		return EINVAL;
	*index = end - 1U;
	*specificity += 1U;
	if (!part) {
		/* ::slotted() takes one compound selector. */
		simple->kind = CSS_SIMPLE_SLOTTED;
		error = parser_pseudo_arguments(heap, arena, arguments, 0, 0, simple, specificity);
		if (error == 0 && (simple->argument_count != 1U || simple->arguments[0].count != 1U))
			error = EINVAL;
		return error;
	}

	/* The part names, whitespace separated. */
	simple->kind = CSS_SIMPLE_PART;
	used = 0;
	for (position = 0; position < arguments.count; position++) {
		if (arguments.tokens[position].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (arguments.tokens[position].type != CSS_TOKEN_IDENT)
			return EINVAL;
		if (used + arguments.tokens[position].length + 1U > 256U)
			return EINVAL;
		if (used != 0)
			joined[used++] = ' ';
		for (at = 0; at < arguments.tokens[position].length; at++)
			joined[used++] = arguments.tokens[position].text[at];
	}
	simple->value = css_atom_from_units(heap, joined, used);
	error = simple->value == NULL ? ENOMEM : 0;
	return error;
}

/*
 * Reads a pseudo-element at the index, its name or function token, and what may follow it (PARSER_AFTER_*).  The ones
 * this pass styles keep what they are (::before and ::after make boxes), any other never matches.  A function other
 * than a view transition one has its argument checked and leaves the index on its closing parenthesis.  An unknown
 * name, or a name written in the wrong form, makes the selector invalid.
 */
static int
parser_pseudo_element(
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	struct css_simple *simple,
	int *after)
{
	static const char *const sides[] = {
		"up", "down", "left", "right", "block-start", "block-end", "inline-start", "inline-end", NULL
	};
	const struct css_token *token;
	struct token_range arguments;
	size_t position;
	size_t end;
	int form;
	int same;

	/* Only identifiers and functions name pseudo-elements. */
	token = &tokens[*index];
	if (token->type != CSS_TOKEN_IDENT && token->type != CSS_TOKEN_FUNCTION)
		return EINVAL;
	form = token->type == CSS_TOKEN_IDENT ? PARSER_FORM_NAME : PARSER_FORM_FUNCTION;
	simple->kind = CSS_SIMPLE_PSEUDO_ELEMENT;

	/* Looks the name up, in the form it is written. */
	for (position = 0; parser_pseudo_elements[position].name != NULL; position++) {
		same = css_ident_equal(token, parser_pseudo_elements[position].name);
		if (same)
			break;
	}
	if (parser_pseudo_elements[position].name != NULL) {
		if ((parser_pseudo_elements[position].form & form) == 0)
			return EINVAL;
		simple->pseudo = parser_pseudo_elements[position].pseudo;
		*after = parser_pseudo_elements[position].after;
	} else {
		/* Another -webkit- name is read and never drawn; selector() supports only the known ones. */
		if (form != PARSER_FORM_NAME || token->length < 8 || !css_units_equal_ascii(token->text, 8, "-webkit-"))
			return EINVAL;
		for (position = 0; parser_webkit_elements[position] != NULL; position++) {
			same = css_units_equal_ascii(token->text + 8, token->length - 8, parser_webkit_elements[position]);
			if (same)
				break;
		}
		if (parser_webkit_elements[position] == NULL && parser_strict)
			return EINVAL;
		simple->pseudo = CSS_PSEUDO_ELEMENT_OTHER;
		*after = PARSER_AFTER_ACTION;
	}

	/* A name, or a view transition function whose argument the compound reads, is complete. */
	if (form == PARSER_FORM_NAME ||
	    (simple->pseudo >= CSS_PSEUDO_ELEMENT_VT_ROOT && simple->pseudo <= CSS_PSEUDO_ELEMENT_VT_NEW))
		return 0;

	/* Another function's argument, up to its closing parenthesis. */
	end = parser_skip_block(tokens, count, *index);
	if (end <= *index + 1U || tokens[end - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;
	arguments.tokens = tokens + *index + 1U;
	arguments.count = end - *index - 2U;
	arguments = parser_trim(arguments);
	*index = end - 1U;
	if (arguments.count == 0)
		return EINVAL;

	/* ::cue() takes selectors, which this pass does not read; nothing may follow it. */
	if (css_ident_equal(token, "cue")) {
		*after = PARSER_AFTER_NONE;
		return 0;
	}

	/* ::highlight() and ::picker() take one name, ::picker() only select. */
	if (arguments.count != 1U)
		return EINVAL;
	if (css_ident_equal(token, "highlight"))
		return arguments.tokens[0].type == CSS_TOKEN_IDENT ? 0 : EINVAL;
	if (css_ident_equal(token, "picker"))
		return arguments.tokens[0].type == CSS_TOKEN_IDENT && css_ident_equal(&arguments.tokens[0], "select") ? 0 : EINVAL;

	/* ::scroll-button() takes * or a direction. */
	if (arguments.tokens[0].type == CSS_TOKEN_DELIM && arguments.tokens[0].delim == '*')
		return 0;
	if (arguments.tokens[0].type != CSS_TOKEN_IDENT)
		return EINVAL;
	for (position = 0; sides[position] != NULL; position++) {
		same = css_ident_equal(&arguments.tokens[0], sides[position]);
		if (same)
			return 0;
	}
	return EINVAL;
}

/*
 * Tells whether a pseudo-class, by its name or function token, may follow a pseudo-element whose rule is after
 * (PARSER_AFTER_*).  The logical ones may always follow it: their arguments are held to the same rule.
 */
static int
parser_after_allows(
	const struct css_token *token,
	int after)
{
	static const char *const action[] = { "hover", "active", "focus", "focus-visible", "focus-within", "-internal-native-look", NULL };
	static const char *const scrollbar[] = {
		"hover", "active", "enabled", "disabled", "window-inactive", "horizontal", "vertical", "decrement",
		"increment", "start", "end", "double-button", "single-button", "no-button", "corner-present", NULL
	};
	static const char *const marker[] = { "target-current", "target-before", "target-after", NULL };
	static const char *const button[] = { "enabled", "disabled", NULL };
	static const char *const picker[] = { "open", "popover-open", NULL };
	static const char *const tree[] = {
		"empty", "first-child", "last-child", "only-child", "first-of-type", "last-of-type", "only-of-type", "root", "scope",
		"host", "current", "horizontal", "vertical", "decrement", "increment", "start", "end", "double-button",
		"single-button", "no-button", "corner-present", NULL
	};
	const char *const *names;
	size_t position;

	/* No pseudo-class may follow ::slotted(). */
	if (after == PARSER_AFTER_SLOTTED)
		return 0;

	/* An element's own language, direction and states may be asked of a ::part() too. */
	if (after == PARSER_AFTER_PART && token->type == CSS_TOKEN_FUNCTION) {
		if (css_ident_equal(token, "lang") || css_ident_equal(token, "dir") || css_ident_equal(token, "state") ||
		    css_ident_equal(token, "active-view-transition-type"))
			return 1;
	}

	/* :is(), :where() and :not(). */
	if (token->type == CSS_TOKEN_FUNCTION)
		return css_ident_equal(token, "is") || css_ident_equal(token, "where") || css_ident_equal(token, "matches") ||
		    css_ident_equal(token, "not");
	if (token->type != CSS_TOKEN_IDENT)
		return 0;

	/* After ::part() any but the ones that tell of the element's place in its tree, or of a scrollbar. */
	if (after == PARSER_AFTER_PART) {
		for (position = 0; tree[position] != NULL; position++) {
			if (css_ident_equal(token, tree[position]))
				return 0;
		}
		return 1;
	}

	/* The few that the rule names. */
	switch (after) {
	case PARSER_AFTER_SELECTION:
		return css_ident_equal(token, "window-inactive");
	case PARSER_AFTER_TRANSITION:
		return css_ident_equal(token, "only-child");
	case PARSER_AFTER_SEARCH:
		return css_ident_equal(token, "current");
	case PARSER_AFTER_SCROLLBAR:
		names = scrollbar;
		break;
	case PARSER_AFTER_MARKER:
		names = marker;
		break;
	case PARSER_AFTER_BUTTON:
		names = button;
		break;
	case PARSER_AFTER_PICKER:
		names = picker;
		break;
	case PARSER_AFTER_ACTION:
		names = NULL;
		break;
	default:
		return 0;
	}
	if (names != NULL) {
		for (position = 0; names[position] != NULL; position++) {
			if (css_ident_equal(token, names[position]))
				return 1;
		}
		if (after == PARSER_AFTER_SCROLLBAR)
			return 0;
	}

	/* The user action pseudo-classes. */
	for (position = 0; action[position] != NULL; position++) {
		if (css_ident_equal(token, action[position]))
			return 1;
	}
	return 0;
}

/* Tells whether any compound of a selector holds a pseudo-element. */
static int
parser_holds_pseudo_element(const struct css_selector *selector)
{
	size_t index;

	for (index = 0; index < selector->count; index++) {
		if (selector->compounds[index].pseudo_element != CSS_PSEUDO_ELEMENT_NONE)
			return 1;
	}
	return 0;
}

/* Tells whether a selector or any nested functional pseudo-class within it contains :has(). */
static int
parser_selector_contains_has(
	const struct css_selector *selector)
{
	const struct css_compound *compound;
	const struct css_simple *simple;
	size_t c;
	size_t s;
	size_t a;
	int nested;

	for (c = 0U; c < selector->count; c++) {
		compound = &selector->compounds[c];
		for (s = 0U; s < compound->count; s++) {
			simple = &compound->simples[s];
			if (simple->kind != CSS_SIMPLE_PSEUDO_CLASS)
				continue;
			if (simple->pseudo == CSS_PSEUDO_HAS)
				return 1;
			for (a = 0U; a < simple->argument_count; a++) {
				nested = parser_selector_contains_has(&simple->arguments[a]);
				if (nested)
					return 1;
			}
		}
	}
	return 0;
}

/*
 * Reads the argument of a view transition pseudo-element, (name), (*), (name.class) or (.class): the name
 * (NULL for any) and up to two classes.  The index is the function token and ends on its closing parenthesis.
 * A malformed argument makes the selector invalid.
 */
static int
parser_view_transition_argument(
	struct vm_heap *heap,
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	struct css_compound *compound)
{
	size_t end;
	size_t position;
	int named;
	int disallowed;

	compound->pseudo_name = NULL;
	compound->pseudo_class_count = 0;
	if (tokens[*index].type != CSS_TOKEN_FUNCTION) {
		/* ::view-transition takes none, and the others need one. */
		return compound->pseudo_element == CSS_PSEUDO_ELEMENT_VT_ROOT ? 0 : EINVAL;
	}
	if (compound->pseudo_element == CSS_PSEUDO_ELEMENT_VT_ROOT)
		return EINVAL;
	end = parser_skip_block(tokens, count, *index);
	if (end <= *index + 1U || tokens[end - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;
	position = *index + 1U;
	while (position < end - 1U && tokens[position].type == CSS_TOKEN_WHITESPACE)
		position++;
	named = 0;
	if (position < end - 1U && tokens[position].type == CSS_TOKEN_IDENT) {
		/* The words a <custom-ident> cannot be. */
		disallowed = parser_ident_disallowed_custom(&tokens[position]);
		if (disallowed)
			return EINVAL;
		compound->pseudo_name = parser_atom(heap, &tokens[position], 0);
		if (compound->pseudo_name == NULL)
			return ENOMEM;
		position++;
		named = 1;
	} else if (position < end - 1U && tokens[position].type == CSS_TOKEN_DELIM && tokens[position].delim == '*') {
		position++;
		named = 1;
	}
	while (position + 1U < end - 1U && tokens[position].type == CSS_TOKEN_DELIM && tokens[position].delim == '.' &&
	    tokens[position + 1U].type == CSS_TOKEN_IDENT) {
		if (compound->pseudo_class_count >= 2)
			return EINVAL;
		compound->pseudo_classes[compound->pseudo_class_count] = parser_atom(heap, &tokens[position + 1U], 0);
		if (compound->pseudo_classes[compound->pseudo_class_count] == NULL)
			return ENOMEM;
		compound->pseudo_class_count++;
		position += 2U;
	}
	while (position < end - 1U && tokens[position].type == CSS_TOKEN_WHITESPACE)
		position++;
	if (position != end - 1U)
		return EINVAL;

	/* An empty argument is not one. */
	if (!named && compound->pseudo_class_count == 0)
		return EINVAL;
	*index = end - 1U;
	return 0;
}

/* Bounds recursive reading of functional pseudo-class selector lists to PARSER_SELECTOR_DEPTH_MAX. */
static int
parser_pseudo_arguments(
	struct vm_heap *heap,
	struct wb_arena *arena,
	struct token_range arguments,
	int relative,
	int forgiving,
	struct css_simple *simple,
	uint32_t *specificity)
{
	int error;

	/* Refuses selector argument lists nested past the stack-safe depth bound. */
	if (parser_arguments_depth >= PARSER_SELECTOR_DEPTH_MAX)
		return EINVAL;

	/* Tracks active argument-list recursion on this thread while reading the list. */
	parser_arguments_depth++;
	error = parser_arguments_read(heap, arena, arguments, relative, forgiving, simple, specificity);
	parser_arguments_depth--;

	/* Propagates an allocation failure or an invalid argument list. */
	if (error != 0)
		return error;

	/* Succeeded: the simple selector now holds the parsed argument selectors. */
	return 0;
}

/*
 * Reads the selector list of :not(), :is(), :where() or (relative) :has()
 * into the simple selector, and adds the most specific one's specificity
 * (none when specificity is NULL).  A relative selector may start with a
 * combinator, which relates its first compound to the element the
 * pseudo-class is on; without one it is the descendant combinator.  A
 * forgiving list leaves out a selector it cannot read, and fails only when
 * none is left (or, in selector() of @supports, at any it cannot read).
 */
static int
parser_arguments_read(
	struct vm_heap *heap,
	struct wb_arena *arena,
	struct token_range arguments,
	int relative,
	int forgiving,
	struct css_simple *simple,
	uint32_t *specificity)
{
	struct css_selector *list;
	struct token_range one;
	uint32_t best;
	size_t made;
	size_t start;
	size_t index;
	int depth;
	int combinator;
	int error;

	/* An empty list is not a list. */
	if (arguments.count == 0)
		return EINVAL;

	/* The plain selectors of :not() and of a list that does not forgive, none of which may hold a pseudo-element. */
	if (!relative && !forgiving) {
		error = parser_selectors(heap, arena, arguments, &list, &made);
		if (error != 0)
			return error;
		for (index = 0; index < made; index++) {
			if (parser_holds_pseudo_element(&list[index]))
				return EINVAL;
		}
	} else {
		/* Relative selectors, or the ones of a forgiving list: counted between the top-level commas. */
		made = 1;
		depth = 0;
		for (index = 0; index < arguments.count; index++) {
			if (arguments.tokens[index].type == CSS_TOKEN_FUNCTION || arguments.tokens[index].type == CSS_TOKEN_OPEN_PAREN)
				depth++;
			if (arguments.tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
				depth--;
			if (arguments.tokens[index].type == CSS_TOKEN_COMMA && depth == 0)
				made++;
		}

		/* Makes room for them. */
		list = wb_arena_zalloc(arena, made * sizeof(*list));
		if (list == NULL)
			return ENOMEM;

		/* Each one: an optional leading combinator, then a selector. */
		made = 0;
		start = 0;
		depth = 0;
		for (index = 0; index <= arguments.count; index++) {
			if (index < arguments.count) {
				if (arguments.tokens[index].type == CSS_TOKEN_FUNCTION || arguments.tokens[index].type == CSS_TOKEN_OPEN_PAREN)
					depth++;
				if (arguments.tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
					depth--;
				if (arguments.tokens[index].type != CSS_TOKEN_COMMA || depth != 0)
					continue;
			}

			/* The selector's tokens, and its leading combinator. */
			one.tokens = arguments.tokens + start;
			one.count = index - start;
			one = parser_trim(one);
			start = index + 1U;
			combinator = CSS_COMBINATOR_DESCENDANT;
			if (relative && one.count > 0 && one.tokens[0].type == CSS_TOKEN_DELIM) {
				if (one.tokens[0].delim == '>')
					combinator = CSS_COMBINATOR_CHILD;
				if (one.tokens[0].delim == '+')
					combinator = CSS_COMBINATOR_NEXT;
				if (one.tokens[0].delim == '~')
					combinator = CSS_COMBINATOR_SUBSEQUENT;
				if (combinator != CSS_COMBINATOR_DESCENDANT) {
					one.tokens++;
					one.count--;
					one = parser_trim(one);
				}
			}

			/* The selector, whose first compound carries the combinator to the anchor; a forgiving list leaves out a bad one. */
			error = parser_selector(heap, arena, one, &list[made]);
			if (error == 0 && parser_holds_pseudo_element(&list[made]))
				error = EINVAL;
			if (error != 0 && (error == ENOMEM || !forgiving || parser_strict))
				return error;
			if (error != 0)
				continue;
			if (relative)
				list[made].compounds[0].combinator = combinator;
			made++;
		}
		if (made == 0)
			return EINVAL;
	}

	/* The most specific argument. */
	best = 0;
	for (index = 0; index < made; index++) {
		if (list[index].specificity > best)
			best = list[index].specificity;
	}

	/* It counts toward the compound's specificity, unless the caller counts nothing. */
	if (specificity != NULL)
		*specificity += best;

	/* Succeeded: the arguments are the simple selector's. */
	simple->arguments = list;
	simple->argument_count = made;
	return 0;
}

/* Extracts an integer value from a CSS_TOKEN_NUMBER (sign_mode: 0 any, 1 signless, 2 signed). */
static int
parser_nth_integer(
	const struct css_token *token,
	int sign_mode,
	int *value)
{
	/* Requires an integer number token within the int range. */
	if (token->type != CSS_TOKEN_NUMBER || !token->integer)
		return EINVAL;
	if (!(token->number >= (double)INT_MIN && token->number <= (double)INT_MAX))
		return EINVAL;

	/* Enforces the CSS Syntax 3 <signless-integer> or <signed-integer> production. */
	if (sign_mode == 1 && token->signed_number != 0)
		return EINVAL;
	if (sign_mode == 2 && token->signed_number == 0)
		return EINVAL;

	/* Succeeded: reports the integer value. */
	*value = (int)token->number;
	return 0;
}

/* Parses an unsigned ASCII digit sequence into a non-negative int (rejecting empty or overflow). */
static int
parser_nth_digits(
	const uint16_t *text,
	size_t length,
	int *value)
{
	uint64_t total;
	uint64_t digit;
	size_t index;

	if (length == 0U)
		return EINVAL;
	total = 0U;
	for (index = 0U; index < length; index++) {
		if (text[index] < '0' || text[index] > '9')
			return EINVAL;
		digit = (uint64_t)(text[index] - '0');
		if (total > ((uint64_t)INT_MAX - digit) / 10U)
			return EINVAL;
		total = total * 10U + digit;
	}
	*value = (int)total;
	return 0;
}

/*
 * Reads the An+B microsyntax of an :nth-*() pseudo-class per CSS Syntax Level 3:
 * odd, even, <integer>, or the tokenized forms of An, An+B, An-B, +n, -n, n-B, etc.
 * Any "of <selector-list>" clause must already have been split off by the caller.
 */
static int
parser_nth(
	struct token_range arguments,
	int *a,
	int *b)
{
	const struct css_token *parts[4];
	const struct css_token *first;
	const struct css_token *ident_tok;
	const uint16_t *unit;
	size_t unit_len;
	size_t count;
	size_t index;
	size_t pos;
	int step_a;
	int offset_b;
	int sign;
	int need_unsigned_b;
	int have_b;
	int is_odd;
	int is_even;
	int error;

	/* Collects non-whitespace tokens (An+B has at most 4: e.g. '+' 'n' '+' '1'). */
	count = 0U;
	for (index = 0U; index < arguments.count; index++) {
		if (arguments.tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (count >= 4U)
			return EINVAL;
		parts[count++] = &arguments.tokens[index];
	}
	if (count == 0U)
		return EINVAL;

	*a = 0;
	*b = 0;
	first = parts[0];

	/* odd, even, or a bare <integer>. */
	if (count == 1U) {
		if (first->type == CSS_TOKEN_IDENT) {
			is_odd = css_ident_equal(first, "odd");
			if (is_odd) {
				*a = 2;
				*b = 1;
				return 0;
			}
			is_even = css_ident_equal(first, "even");
			if (is_even) {
				*a = 2;
				*b = 0;
				return 0;
			}
		} else if (first->type == CSS_TOKEN_NUMBER) {
			error = parser_nth_integer(first, 0, &offset_b);
			if (error != 0)
				return error;
			*b = offset_b;
			return 0;
		}
	}

	/* Otherwise the expression begins with a DIMENSION (<a-int>n...), an IDENT (n... or -n...), or '+' adjacent to IDENT (n...). */
	pos = 0U;
	step_a = 0;
	offset_b = 0;
	have_b = 0;
	need_unsigned_b = 0;

	if (first->type == CSS_TOKEN_DIMENSION) {
		if (!first->integer || !(first->number >= (double)INT_MIN && first->number <= (double)INT_MAX))
			return EINVAL;
		step_a = (int)first->number;
		unit = first->text;
		unit_len = first->length;
		pos = 1U;
	} else {
		sign = 1;
		if (first->type == CSS_TOKEN_DELIM && first->delim == '+') {
			/* Rejects whitespace between '+' and the ident while allowing comments between them. */
			if (count < 2U || parts[1]->type != CSS_TOKEN_IDENT || parts[1] != first + 1)
				return EINVAL;
			ident_tok = parts[1];
			pos = 2U;
		} else if (first->type == CSS_TOKEN_IDENT) {
			ident_tok = first;
			pos = 1U;
		} else {
			return EINVAL;
		}
		unit = ident_tok->text;
		unit_len = ident_tok->length;
		if (pos == 1U && unit_len > 0U && unit[0] == '-') {
			sign = -1;
			unit++;
			unit_len--;
		}
		step_a = sign;
	}

	/* The unit/ident part must be "n", "n-", or "n-<digits>" (ASCII case-insensitive 'n'). */
	if (unit_len == 0U || (unit[0] != 'n' && unit[0] != 'N'))
		return EINVAL;
	if (unit_len == 1U) {
		/* Plain "n": optionally followed by <signed-integer> or ('+' | '-') <signless-integer>. */
		have_b = 0;
	} else if (unit[1] == '-') {
		if (unit_len == 2U) {
			/* "n-": must be followed by a <signless-integer>. */
			need_unsigned_b = 1;
		} else {
			/* "n-<digits>": B is negative and no more tokens may follow. */
			error = parser_nth_digits(unit + 2U, unit_len - 2U, &offset_b);
			if (error != 0)
				return error;
			offset_b = -offset_b;
			have_b = 1;
		}
	} else {
		return EINVAL;
	}

	/* Consumes the optional/required B part after the n-token. */
	if (have_b) {
		if (pos != count)
			return EINVAL;
	} else if (need_unsigned_b) {
		if (pos + 1U != count)
			return EINVAL;
		error = parser_nth_integer(parts[pos], 1, &offset_b);
		if (error != 0)
			return error;
		offset_b = -offset_b;
	} else if (pos < count) {
		if (pos + 1U == count) {
			/* Single <signed-integer> token (e.g. 2n+1 or 2n -1). */
			if (parts[pos]->type != CSS_TOKEN_NUMBER)
				return EINVAL;
			error = parser_nth_integer(parts[pos], 2, &offset_b);
			if (error != 0)
				return error;
		} else if (pos + 2U == count) {
			/* Explicit '+' or '-' delim followed by a <signless-integer>. */
			if (parts[pos]->type != CSS_TOKEN_DELIM || (parts[pos]->delim != '+' && parts[pos]->delim != '-'))
				return EINVAL;
			sign = parts[pos]->delim == '-' ? -1 : 1;
			error = parser_nth_integer(parts[pos + 1U], 1, &offset_b);
			if (error != 0)
				return error;
			offset_b = sign * offset_b;
		} else {
			return EINVAL;
		}
	}

	*a = step_a;
	*b = offset_b;
	return 0;
}

/*
 * Parses a declaration block into declarations (shorthands expanded).  A keyframe's block (keyframe 1) drops the animation shorthand,
 * which a keyframe ignores: its animation-timing-function would otherwise count as the keyframe's.  It drops
 * animation-timeline and the animation range too (no keyframe moves them), and an !important declaration, which CSS
 * Animations has a keyframe ignore.
 */
static int
parser_declarations(
	struct vm_heap *heap,
	struct wb_arena *arena,
	struct token_range block,
	int keyframe,
	int quirks,
	struct css_declaration **declarations,
	size_t *count)
{
	struct css_declaration expanded[PARSER_EXPANSION_MAX];
	struct css_parse parse;
	struct wb_vector list;
	struct token_range value;
	const struct css_token *name;
	size_t index;
	size_t start;
	size_t end;
	size_t made;
	int taken;
	size_t item;
	int important;
	int last_important;
	int depth;
	int type;
	int error;

	/* Values are parsed with the heap's names and a calculation kept in the arena. */
	parse.heap = heap;
	parse.arena = arena;
	parse.quirks = quirks;

	/* Reads each declaration up to its semicolon. */
	wb_vector_init(&list, sizeof(struct css_declaration));
	index = 0;
	while (index < block.count) {
		/* Skips whitespace and stray semicolons. */
		if (block.tokens[index].type == CSS_TOKEN_WHITESPACE || block.tokens[index].type == CSS_TOKEN_SEMICOLON) {
			index++;
			continue;
		}

		/* The declaration runs to the next semicolon outside blocks. */
		start = index;
		while (index < block.count && block.tokens[index].type != CSS_TOKEN_SEMICOLON) {
			if (block.tokens[index].type == CSS_TOKEN_OPEN_PAREN || block.tokens[index].type == CSS_TOKEN_OPEN_SQUARE ||
			    block.tokens[index].type == CSS_TOKEN_FUNCTION || block.tokens[index].type == CSS_TOKEN_OPEN_CURLY) {
				index = parser_skip_block(block.tokens, block.count, index);
				continue;
			}

			/* Anything else belongs to the declaration. */
			index++;
		}

		/* The declaration ends here. */
		end = index;

		/* A name, a colon and a value. */
		if (block.tokens[start].type != CSS_TOKEN_IDENT)
			continue;
		name = &block.tokens[start];
		if (keyframe && (css_ident_equal(name, "animation") || css_ident_equal(name, "animation-timeline") ||
		    css_ident_equal(name, "animation-range") || css_ident_equal(name, "animation-range-start") ||
		    css_ident_equal(name, "animation-range-end")))
			continue;
		start++;
		while (start < end && block.tokens[start].type == CSS_TOKEN_WHITESPACE)
			start++;
		if (start >= end || block.tokens[start].type != CSS_TOKEN_COLON)
			continue;
		value.tokens = block.tokens + start + 1U;
		value.count = end - start - 1U;
		value = parser_trim(value);

		/* !important at the end, but not inside a block the end of the text left open. */
		important = 0;
		last_important = 0;
		if (value.count >= 2U && value.tokens[value.count - 1U].type == CSS_TOKEN_IDENT)
			last_important = css_ident_equal(&value.tokens[value.count - 1U], "important");
		depth = 0;
		for (item = 0; last_important && item < value.count; item++) {
			type = value.tokens[item].type;
			if (type == CSS_TOKEN_OPEN_PAREN || type == CSS_TOKEN_OPEN_SQUARE || type == CSS_TOKEN_FUNCTION || type == CSS_TOKEN_OPEN_CURLY)
				depth++;
			else if ((type == CSS_TOKEN_CLOSE_PAREN || type == CSS_TOKEN_CLOSE_SQUARE || type == CSS_TOKEN_CLOSE_CURLY) && depth > 0)
				depth--;
		}
		if (depth != 0)
			last_important = 0;
		if (last_important) {
			item = value.count - 2U;
			while (item > 0 && value.tokens[item].type == CSS_TOKEN_WHITESPACE)
				item--;
			if (value.tokens[item].type == CSS_TOKEN_DELIM && value.tokens[item].delim == '!') {
				important = 1;
				value.count = item;
				value = parser_trim(value);
			}
		}

		/* A keyframe ignores a declaration marked !important. */
		if (keyframe && important)
			continue;

		/* The end of the text closes what the last value leaves open (a custom property keeps its text). */
		if (end == block.count && !(name->length > 2U && name->text[0] == '-' && name->text[1] == '-')) {
			error = parser_close_value(arena, &value);
			if (error != 0) {
				wb_vector_release(&list);
				return error;
			}
		}

		/* all gives its CSS-wide keyword to every longhand (a keyframe ignores it, as it does the animation shorthand). */
		if (css_ident_equal(name, "all")) {
			if (keyframe)
				continue;
			error = parser_all(&list, value, important);
			if (error == ENOMEM) {
				wb_vector_release(&list);
				return error;
			}
			continue;
		}

		/* A custom property keeps its tokens; a value with var() waits for the element's custom properties. */
		made = 0;
		error = parser_special(heap, arena, name, value, &expanded[0], &made);
		if (error == ENOMEM) {
			wb_vector_release(&list);
			return error;
		}

		/* One whose color functions compute with the element's color (currentcolor) waits for the element. */
		taken = 0;
		if (made == 0 && error == 0)
			error = parser_current_color(&parse, arena, name, value, expanded, &made, &taken);

		/* Otherwise parses the value into one or more declarations (an invalid one is dropped). */
		if (made == 0 && error == 0 && !taken)
			error = css_parse_value(&parse, value.tokens, value.count, name, expanded, &made, PARSER_EXPANSION_MAX);

		/* One with light-dark() or a system color, which the element's color scheme decides, waits for the element too. */
		if (made > 0 && error == 0 && expanded[0].property >= 0 && parser_scheme_value(name, value))
			error = parser_keep_pending(arena, name, value, &expanded[0], &made);
		if (error == ENOMEM) {
			wb_vector_release(&list);
			return error;
		}

		/* One the parser does not take that has env() or attr() waits for the element instead. */
		if (made == 0 && error != ENOMEM && parser_substitutes_late(value))
			error = parser_keep_pending(arena, name, value, &expanded[0], &made);
		if (error == ENOMEM) {
			wb_vector_release(&list);
			return error;
		}

		/* One whose math reads once its relative lengths are known waits for the element's font size. */
		if (made == 0 && error != 0 && error != ENOMEM)
			error = parser_measured_math(&parse, arena, name, value, expanded, &made);
		if (error == ENOMEM) {
			wb_vector_release(&list);
			return error;
		}

		/* Keeps each longhand with the importance and quirks mode. */
		for (item = 0; item < made; item++) {
			expanded[item].important = important;
			expanded[item].quirks = quirks;
			error = wb_vector_push(&list, &expanded[item]);
			if (error != 0) {
				wb_vector_release(&list);
				return ENOMEM;
			}
		}
	}

	/* Moves the declarations into the arena. */
	*declarations = NULL;
	*count = list.count;
	if (list.count != 0) {
		*declarations = wb_arena_alloc(arena, list.count * sizeof(struct css_declaration));
		if (*declarations == NULL) {
			wb_vector_release(&list);
			return ENOMEM;
		}

		/* Copies them. */
		memcpy(*declarations, list.items, list.count * sizeof(struct css_declaration));
	}

	/* The list is no longer needed. */
	wb_vector_release(&list);

	/* Succeeded: the declarations are in the arena. */
	return 0;
}

/*
 * Closes the functions and blocks a value leaves open at its end, as the end of the text does: the value becomes a copy
 * in the arena with their closing tokens.  A value nested deeper than the parser reads is left as it is.  0, or ENOMEM.
 */
static int
parser_close_value(
	struct wb_arena *arena,
	struct token_range *value)
{
	int closers[PARSER_NEST_MAX];
	struct css_token *closed;
	size_t depth;
	size_t index;
	int closer;

	/* The tokens that would close what is open, the innermost last. */
	depth = 0;
	for (index = 0; index < value->count; index++) {
		closer = parser_block_closer(value->tokens[index].type);
		if (closer >= 0) {
			if (depth == PARSER_NEST_MAX)
				return 0;
			closers[depth++] = closer;
		} else if (depth > 0 && value->tokens[index].type == closers[depth - 1U]) {
			depth--;
		}
	}

	/* Most values leave nothing open. */
	if (depth == 0)
		return 0;

	/* The value with them. */
	closed = wb_arena_alloc(arena, (value->count + depth) * sizeof(*closed));
	if (closed == NULL)
		return ENOMEM;
	memcpy(closed, value->tokens, value->count * sizeof(*closed));
	memset(closed + value->count, 0, depth * sizeof(*closed));
	value->tokens = closed;
	while (depth > 0) {
		depth--;
		closed[value->count].type = closers[depth];
		value->count++;
	}

	/* Succeeded: every block of the value is closed. */
	return 0;
}

/*
 * Reads the all shorthand: one CSS-wide keyword, which every longhand but direction takes (the custom properties keep theirs).
 * Its declarations go onto the list with the importance; EINVAL drops any other value.
 */
static int
parser_all(
	struct wb_vector *list,
	struct token_range value,
	int important)
{
	struct css_declaration declaration;
	int property;

	/* The value is one CSS-wide keyword. */
	memset(&declaration, 0, sizeof(declaration));
	if (value.count != 1U || !css_wide_keyword(&value.tokens[0], &declaration.value))
		return EINVAL;
	declaration.important = important;

	/*
	 * Every longhand takes it, but direction (and unicode-bidi, which this pass does not know).  The flow-relative ones are left
	 * out: the cascade gives them a physical property, which the list has already.
	 */
	for (property = 0; property < CSS_PROP_COUNT; property++) {
		if (property == CSS_PROP_DIRECTION || property == CSS_PROP_OVERFLOW_INLINE || property == CSS_PROP_OVERFLOW_BLOCK ||
		    property == CSS_PROP_OVERSCROLL_INLINE || property == CSS_PROP_OVERSCROLL_BLOCK ||
		    (property >= CSS_PROP_MARGIN_INLINE_START && property <= CSS_PROP_MARGIN_BLOCK_END) ||
		    (property >= CSS_PROP_PADDING_INLINE_START && property <= CSS_PROP_MAX_BLOCK_SIZE) ||
		    (property >= CSS_PROP_SCROLL_MARGIN_INLINE_START && property <= CSS_PROP_SCROLL_PADDING_BLOCK_END) ||
		    (property >= CSS_PROP_CONTAIN_INTRINSIC_INLINE_SIZE && property <= CSS_PROP_CONTAIN_INTRINSIC_BLOCK_SIZE) ||
		    (property >= CSS_PROP_RADIUS_START_START_X && property <= CSS_PROP_RADIUS_END_START_Y))
			continue;
		declaration.property = property;
		if (wb_vector_push(list, &declaration) != 0)
			return ENOMEM;
	}

	/* Succeeded: the longhands are declared. */
	return 0;
}

/*
 * Makes the declarations the value parser does not: a custom property
 * (--name: tokens, kept as they are) and a declaration whose value uses
 * var() (kept as tokens for the property it names), the tokens copied into
 * the arena.  *made is 0 for an ordinary declaration; EINVAL drops a var()
 * value of an unknown property.
 */
static int
parser_special(
	struct vm_heap *heap,
	struct wb_arena *arena,
	const struct css_token *name,
	struct token_range value,
	struct css_declaration *out,
	size_t *made)
{
	size_t index;
	int is_var;
	int valid_value;

	/* A name that starts with two dashes is a custom property's. */
	*made = 0;
	memset(out, 0, sizeof(*out));
	if (name->length > 2U && name->text[0] == '-' && name->text[1] == '-') {
		valid_value = parser_declaration_value(value, 1);
		if (!valid_value)
			return EINVAL;
		out->property = CSS_PROP_CUSTOM;
		out->custom_name = css_atom_from_units(heap, name->text, name->length);
		if (out->custom_name == NULL)
			return ENOMEM;
		if (parser_keep_raw(arena, value, out) != 0)
			return ENOMEM;
		*made = 1;
		return 0;
	}

	/* Looks for var() anywhere in the value. */
	is_var = 0;
	for (index = 0; index < value.count && !is_var; index++) {
		if (value.tokens[index].type == CSS_TOKEN_FUNCTION)
			is_var = css_ident_equal(&value.tokens[index], "var") ||
			    css_ident_equal(&value.tokens[index], "sibling-index") || css_ident_equal(&value.tokens[index], "sibling-count");
	}

	/* An ordinary value. */
	if (!is_var)
		return 0;
	return parser_keep_pending(arena, name, value, out, made);
}

/* Tells whether a property takes colors: its number is one that has "color" in a name, or one of the shorthands and lists that hold them. */
static int
parser_takes_color(
	const struct css_token *name)
{
	int property;

	property = css_property_lookup(name);
	return property >= 0 && css_property_takes_color(property);
}

/*
 * Tells whether a value, which parsed, has light-dark() or (in a property that takes colors) a system color: what the element's
 * used color scheme decides, so that the value is kept as tokens for the element's cascade.
 */
static int
parser_scheme_value(
	const struct css_token *name,
	struct token_range value)
{
	size_t index;
	uint32_t color;
	int candidate;

	candidate = 0;
	for (index = 0; index < value.count; index++) {
		if (value.tokens[index].type == CSS_TOKEN_FUNCTION && css_ident_equal(&value.tokens[index], "light-dark"))
			return 1;
		if (value.tokens[index].type == CSS_TOKEN_IDENT && css_system_color(&value.tokens[index], 0, &color) == 0)
			candidate = 1;
	}
	return candidate && parser_takes_color(name);
}

/* Tells whether a value may have currentcolor inside a function: the identifier and some function are in it. */
static int
parser_current_value(
	struct token_range value)
{
	size_t index;
	int current;
	int function;
	int named;

	current = 0;
	function = 0;
	for (index = 0; index < value.count; index++) {
		if (value.tokens[index].type == CSS_TOKEN_FUNCTION) {
			function = 1;
		} else if (value.tokens[index].type == CSS_TOKEN_IDENT) {
			named = css_ident_equal(&value.tokens[index], "currentcolor");
			if (named)
				current = 1;
		}
	}
	return current && function;
}

/*
 * Keeps a declaration whose color functions compute with currentcolor (color-mix(), contrast-color() and the relative
 * colors): it is checked with black in currentcolor's place and, if it reads, its tokens wait for the element's color.
 * *taken is 1 for such a value, read or not (one that does not read is not read again); out holds PARSER_EXPANSION_MAX.
 * Returns 0, ENOMEM, or EINVAL for one that does not read.
 */
static int
parser_current_color(
	struct css_parse *parse,
	struct wb_arena *arena,
	const struct css_token *name,
	struct token_range value,
	struct css_declaration *out,
	size_t *made,
	int *taken)
{
	struct css_token *copy;
	int current;
	int found;
	int error;

	/* Nearly every value has no currentcolor in a function. */
	*taken = 0;
	current = parser_current_value(value);
	if (!current)
		return 0;

	/* A copy with black where the element's color will be. */
	copy = wb_arena_alloc(arena, value.count * sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	memcpy(copy, value.tokens, value.count * sizeof(*copy));
	error = css_current_color_tokens(arena, copy, value.count, 0xff000000U, &found);
	if (error != 0 || !found)
		return error;

	/* What reads so waits as it was written. */
	*taken = 1;
	error = css_parse_value(parse, copy, value.count, name, out, made, PARSER_EXPANSION_MAX);
	if (error != 0) {
		*made = 0;
		return error;
	}
	if (*made == 0)
		return 0;
	return parser_keep_pending(arena, name, value, out, made);
}

/*
 * Tells whether a value has env(), attr() or if(), which are substituted when the element's style is computed; a value
 * with an if() whose branches do not read is none.
 */
static int
parser_substitutes_late(
	struct token_range value)
{
	size_t index;
	size_t end;
	int late;

	late = 0;
	for (index = 0; index < value.count; index++) {
		if (value.tokens[index].type != CSS_TOKEN_FUNCTION)
			continue;
		if (css_ident_equal(&value.tokens[index], "env") || css_ident_equal(&value.tokens[index], "attr")) {
			late = 1;
		} else if (css_ident_equal(&value.tokens[index], "if")) {
			end = parser_skip_block(value.tokens, value.count, index);
			if (end == 0 || end > value.count || value.tokens[end - 1U].type != CSS_TOKEN_CLOSE_PAREN ||
			    !parser_if_valid(value.tokens + index + 1U, end - index - 2U))
				return 0;
			late = 1;
		}
	}
	return late;
}

/*
 * Keeps a declaration the parser refused as tokens when it reads with its
 * relative lengths taken as pixels: its math is worked out with the
 * element's font size.  *made is 0 (and EINVAL given) for one that is
 * invalid all the same; ENOMEM.
 */
static int
parser_measured_math(
	struct css_parse *parse,
	struct wb_arena *arena,
	const struct css_token *name,
	struct token_range value,
	struct css_declaration *out,
	size_t *made)
{
	const struct css_token *measured;
	int found;
	int error;

	/* Only a value with a length to measure can read another way. */
	*made = 0;
	error = css_math_measure(arena, value.tokens, value.count, parser_measure_as_pixels, NULL, &measured, &found);
	if (error != 0)
		return error;
	if (!found)
		return EINVAL;

	/* The trial's declarations are not kept. */
	error = css_parse_value(parse, measured, value.count, name, out, made, PARSER_EXPANSION_MAX);
	if (error == ENOMEM)
		return error;
	if (error != 0 || *made == 0) {
		*made = 0;
		return EINVAL;
	}

	/* Succeeded: the value waits as it was written. */
	return parser_keep_pending(arena, name, value, &out[0], made);
}

/* Takes a number of a relative unit as that number of pixels (a value read only to tell whether it is one). */
static double
parser_measure_as_pixels(
	void *context,
	int unit,
	double number)
{
	(void)context;
	(void)unit;
	return number;
}

/*
 * Tells whether the arguments of an if() read as its branches: conditions and values separated by semicolons (one
 * after the last branch may be left), each condition followed by a colon, and no value marked !important.
 */
static int
parser_if_valid(
	const struct css_token *tokens,
	size_t count)
{
	size_t start;
	size_t index;
	size_t colon;
	size_t after;
	size_t branches;
	int depth;
	int type;

	branches = 0;
	start = 0;
	while (start < count) {
		/* The branch's colon and its end, outside the blocks in it. */
		colon = count;
		depth = 0;
		for (index = start; index < count; index++) {
			type = tokens[index].type;
			if (type == CSS_TOKEN_FUNCTION || type == CSS_TOKEN_OPEN_PAREN || type == CSS_TOKEN_OPEN_SQUARE || type == CSS_TOKEN_OPEN_CURLY)
				depth++;
			else if ((type == CSS_TOKEN_CLOSE_PAREN || type == CSS_TOKEN_CLOSE_SQUARE || type == CSS_TOKEN_CLOSE_CURLY) && depth > 0)
				depth--;
			else if (depth == 0 && type == CSS_TOKEN_SEMICOLON)
				break;
			else if (depth == 0 && type == CSS_TOKEN_COLON && colon == count)
				colon = index;
			else if (depth == 0 && type == CSS_TOKEN_DELIM && tokens[index].delim == '!') {
				after = index + 1U;
				while (after < count && tokens[after].type == CSS_TOKEN_WHITESPACE)
					after++;
				if (after < count && tokens[after].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[after], "important"))
					return 0;
			}
		}

		/* Only whitespace after the last semicolon. */
		if (colon == count) {
			for (after = start; after < index && tokens[after].type == CSS_TOKEN_WHITESPACE; after++)
				continue;
			return after == index && index == count && branches != 0;
		}
		if (!parser_if_condition_valid(tokens + start, colon - start))
			return 0;
		branches++;
		start = index + 1U;
	}
	return branches != 0;
}

/*
 * Tells whether an if() condition reads: else, or tests (a function or a block in parentheses) joined by and or by
 * or (not both), or not and one test.
 */
static int
parser_if_condition_valid(
	const struct css_token *tokens,
	size_t count)
{
	size_t index;
	size_t tests;
	int joiner;
	int needs;
	int type;

	index = 0;
	while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	while (count > index && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	if (index >= count)
		return 0;
	if (index + 1U == count && tokens[index].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[index], "else"))
		return 1;

	/* not in front takes one test and nothing after it. */
	joiner = 0;
	if (tokens[index].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[index], "not")) {
		joiner = -1;
		index++;
	}
	tests = 0;
	needs = 1;
	while (index < count) {
		while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		type = index < count ? tokens[index].type : CSS_TOKEN_EOF;
		if (type != CSS_TOKEN_FUNCTION && type != CSS_TOKEN_OPEN_PAREN)
			return 0;
		index = parser_skip_block(tokens, count, index);
		tests++;
		needs = 0;
		while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		if (index >= count)
			break;
		if (joiner == -1 || tokens[index].type != CSS_TOKEN_IDENT)
			return 0;
		type = css_ident_equal(&tokens[index], "and") ? 1 : css_ident_equal(&tokens[index], "or") ? 2 : 0;
		if (type == 0 || (joiner != 0 && joiner != type))
			return 0;
		joiner = type;
		needs = 1;
		index++;
	}
	return tests != 0 && !needs;
}

/*
 * Keeps a declaration of a known property as its tokens (in the arena), to
 * be parsed once the element's substitutions are made.  EINVAL for a value
 * that is no declaration's or a property this pass does not know.
 */
static int
parser_keep_pending(
	struct wb_arena *arena,
	const struct css_token *name,
	struct token_range value,
	struct css_declaration *out,
	size_t *made)
{
	int property;
	int valid_value;

	*made = 0;
	memset(out, 0, sizeof(*out));
	valid_value = parser_declaration_value(value, 0);
	if (!valid_value)
		return EINVAL;

	/* The property must be one this pass knows. */
	property = css_property_lookup(name);
	if (property < 0)
		return EINVAL;

	/* The tokens wait for the element's custom properties. */
	out->property = CSS_PROP_PENDING;
	out->pending_property = property;
	out->scheme_colors = parser_takes_color(name);
	if (parser_keep_raw(arena, value, out) != 0)
		return ENOMEM;
	*made = 1;

	/* Succeeded: the declaration is kept as tokens. */
	return 0;
}

/*
 * Copies a value's tokens into the arena as the declaration's raw tokens
 * (their texts are already in it): the array they were read from may be freed
 * after the parse.  An empty value keeps no tokens.
 */
static int
parser_keep_raw(
	struct wb_arena *arena,
	struct token_range value,
	struct css_declaration *out)
{
	struct css_token *copy;

	/* Nothing to copy. */
	out->raw = NULL;
	out->raw_count = value.count;
	if (value.count == 0)
		return 0;

	/* The tokens, as they are. */
	copy = wb_arena_alloc(arena, value.count * sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	memcpy(copy, value.tokens, value.count * sizeof(*copy));
	out->raw = copy;
	return 0;
}

/* Interns a token's text as an atom, folding ASCII upper case when asked. */
static struct vm_string *
parser_atom(
	struct vm_heap *heap,
	const struct css_token *token,
	int lower)
{
	struct vm_string *atom;
	uint16_t folded[256];
	uint16_t *buffer;
	uint16_t *dynamic;
	size_t index;

	/* Names kept as they are need no case folding. */
	if (!lower) {
		atom = css_atom_from_units(heap, token->text, token->length);
		return atom;
	}

	/* Uses the small stack buffer for ordinary names and allocates for longer ones. */
	dynamic = NULL;
	buffer = folded;
	if (token->length > 256U) {
		if (token->length > SIZE_MAX / sizeof(*dynamic))
			return NULL;
		dynamic = malloc(token->length * sizeof(*dynamic));
		if (dynamic == NULL)
			return NULL;
		buffer = dynamic;
	}

	/* Folds ASCII upper case and interns the folded name. */
	for (index = 0; index < token->length; index++) {
		buffer[index] = token->text[index];
		if (buffer[index] >= 'A' && buffer[index] <= 'Z')
			buffer[index] = (uint16_t)(buffer[index] + 0x20U);
	}

	/* Interns the folded name and releases any temporary buffer. */
	atom = css_atom_from_units(heap, buffer, token->length);
	free(dynamic);

	/* Reports the atom (NULL when memory ran out). */
	return atom;
}

/* Drops the whitespace tokens at both ends of a range. */
static struct token_range
parser_trim(
	struct token_range range)
{
	/* Leading whitespace. */
	while (range.count > 0 && range.tokens[0].type == CSS_TOKEN_WHITESPACE) {
		range.tokens++;
		range.count--;
	}

	/* Trailing whitespace. */
	while (range.count > 0 && range.tokens[range.count - 1U].type == CSS_TOKEN_WHITESPACE)
		range.count--;

	/* Reports the trimmed range. */
	return range;
}

/*
 * Reads an @font-face rule's descriptors: font-family,
 * font-weight (a weight or a range), font-style, unicode-range, font-display,
 * src, the three metric overrides and size-adjust.  A face without a
 * family or a source is not kept.
 */
static int
parser_font_face(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	const struct css_media *media)
{
	struct css_font_face face;
	struct wb_units descriptors;
	uint16_t *kept;
	uint16_t separator;
	size_t start;
	size_t index;
	size_t colon;
	size_t name;
	size_t value_start;
	size_t value_end;
	size_t span_start;
	size_t span_end;
	int depth;
	int type;
	int is_src;
	int error;

	/* A face covers every weight at normal style until it says otherwise. */
	memset(&face, 0, sizeof(face));
	face.weight_min = 400;
	face.weight_max = 400;
	face.weight_auto = 1;

	/* Its measures are its file's, and its glyphs are not scaled, until a descriptor says otherwise. */
	face.ascent_override = -1.0f;
	face.descent_override = -1.0f;
	face.line_gap_override = -1.0f;
	face.size_adjust = 1.0f;

	/* The @media around the rule. */
	face.media = media;

	/* Gathers non-src descriptors as written so FontFace objects can expose them. */
	wb_units_init(&descriptors);

	/* Each descriptor runs to a top-level semicolon outside (), [] and {} blocks. */
	start = 0;
	while (start < count) {
		/* Tracks block nesting so semicolons inside unclosed blocks stay in the descriptor. */
		depth = 0;
		for (index = start; index < count; index++) {
			type = tokens[index].type;
			if (type == CSS_TOKEN_FUNCTION ||
			    type == CSS_TOKEN_OPEN_PAREN ||
			    type == CSS_TOKEN_OPEN_SQUARE ||
			    type == CSS_TOKEN_OPEN_CURLY) {
				depth++;
			} else if ((type == CSS_TOKEN_CLOSE_PAREN ||
				    type == CSS_TOKEN_CLOSE_SQUARE ||
				    type == CSS_TOKEN_CLOSE_CURLY) &&
				   depth > 0) {
				depth--;
			} else if (depth == 0 && type == CSS_TOKEN_SEMICOLON) {
				break;
			}
		}

		/* Its name, a colon, then its value. */
		name = start;
		while (name < index && tokens[name].type == CSS_TOKEN_WHITESPACE)
			name++;
		colon = name + 1U;
		while (colon < index && tokens[colon].type == CSS_TOKEN_WHITESPACE)
			colon++;
		if (name < index && tokens[name].type == CSS_TOKEN_IDENT && colon < index && tokens[colon].type == CSS_TOKEN_COLON) {
			/* Parses the descriptor into the structured face fields. */
			error = parser_font_descriptor(state, &tokens[name], tokens + colon + 1U, index - colon - 1U, &face);
			if (error == ENOMEM) {
				wb_units_release(&descriptors);
				return error;
			}

			/* Records every non-src descriptor from the sheet's source units so data: payloads are not duplicated. */
			if (state->units != NULL) {
				is_src = css_ident_equal(&tokens[name], "src");
				if (!is_src) {
					value_start = colon + 1U;
					while (value_start < index && tokens[value_start].type == CSS_TOKEN_WHITESPACE)
						value_start++;
					value_end = index;
					while (value_end > value_start && tokens[value_end - 1U].type == CSS_TOKEN_WHITESPACE)
						value_end--;
					if (value_start < value_end) {
						/* Separates consecutive descriptors with a semicolon. */
						if (descriptors.length != 0U) {
							separator = ';';
							error = wb_units_append(&descriptors, &separator, 1U);
							if (error != 0) {
								wb_units_release(&descriptors);
								return error;
							}
						}

						/* Appends the descriptor name followed by a colon. */
						error = wb_units_append(&descriptors, tokens[name].text, tokens[name].length);
						if (error != 0) {
							wb_units_release(&descriptors);
							return error;
						}

						separator = ':';
						error = wb_units_append(&descriptors, &separator, 1U);
						if (error != 0) {
							wb_units_release(&descriptors);
							return error;
						}

						/* Appends the descriptor value slice as written in the sheet text. */
						span_start = tokens[value_start].source_start;
						span_end = tokens[value_end - 1U].source_end;
						if (span_end > span_start) {
							error = wb_units_append(&descriptors, state->units + span_start, span_end - span_start);
							if (error != 0) {
								wb_units_release(&descriptors);
								return error;
							}
						}
					}
				}
			}
		}

		/* The next descriptor starts after the semicolon. */
		start = index + 1U;
	}

	/* A face without a family or a source names nothing to load. */
	if (face.family == NULL || face.source_count == 0) {
		wb_units_release(&descriptors);
		return 0;
	}

	/* Moves the collected descriptor text into the sheet's arena. */
	if (descriptors.length != 0U) {
		kept = wb_arena_alloc(&state->sheet->arena, descriptors.length * sizeof(*kept));
		if (kept == NULL) {
			wb_units_release(&descriptors);
			return ENOMEM;
		}

		memcpy(kept, descriptors.data, descriptors.length * sizeof(*kept));
		face.descriptors = kept;
		face.descriptors_length = descriptors.length;
	}

	/* Releases the temporary descriptor buffer. */
	wb_units_release(&descriptors);

	/* Keeps the face. */
	error = wb_vector_push(&state->font_faces, &face);
	if (error != 0)
		return error;

	/* Succeeded: the face is kept. */
	return 0;
}

/* Reads one descriptor of an @font-face rule into the face (one it does not know, or cannot read, is passed by). */
static int
parser_font_descriptor(
	struct parser_state *state,
	const struct css_token *name,
	const struct css_token *tokens,
	size_t count,
	struct css_font_face *face)
{
	size_t second;
	int is_family;
	int is_weight;
	int is_auto;
	int is_style;
	int is_src;
	int is_range;
	int is_ascent;
	int is_descent;
	int is_line_gap;
	int is_size;
	int italic;
	int error;

	/* The value without the whitespace around it. */
	while (count > 0 && tokens[0].type == CSS_TOKEN_WHITESPACE) {
		tokens++;
		count--;
	}
	while (count > 0 && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	if (count == 0)
		return 0;

	/* font-family: a string, or words. */
	is_family = css_ident_equal(name, "font-family");
	if (is_family) {
		error = parser_font_family(state, tokens, count, &face->family);
		return error;
	}

	/* font-weight: auto, a weight, or two for a range. */
	is_weight = css_ident_equal(name, "font-weight");
	if (is_weight) {
		is_auto = 0;
		if (tokens[0].type == CSS_TOKEN_IDENT)
			is_auto = css_ident_equal(&tokens[0], "auto");
		if (is_auto && count == 1U) {
			face->weight_auto = 1;
			face->weight_min = 400;
			face->weight_max = 400;
			return 0;
		}
		error = parser_font_weight(&tokens[0], &face->weight_min);
		if (error != 0)
			return 0;
		face->weight_auto = 0;
		face->weight_max = face->weight_min;

		/* The second weight of a range. */
		second = 1;
		while (second < count && tokens[second].type == CSS_TOKEN_WHITESPACE)
			second++;
		if (second < count)
			parser_font_weight(&tokens[second], &face->weight_max);
		if (face->weight_max < face->weight_min)
			face->weight_max = face->weight_min;
		return 0;
	}

	/* font-stretch (or font-width): auto, a width, or two for a range (one that does not read is passed by). */
	if (css_ident_equal(name, "font-stretch") || css_ident_equal(name, "font-width")) {
		parser_font_stretch(state, tokens, count, face);
		return 0;
	}

	/* font-variation-settings: normal, or the axes' values the face is set to. */
	if (css_ident_equal(name, "font-variation-settings")) {
		error = parser_font_variations(state, tokens, count, face);
		return error;
	}

	/* font-style: a style, or an oblique angle or range (one that does not read is passed by). */
	is_style = css_ident_equal(name, "font-style");
	if (is_style) {
		error = parser_font_style(tokens, count, &italic);
		if (error == 0)
			face->italic = italic;
		return 0;
	}

	/* src: the sources. */
	is_src = css_ident_equal(name, "src");
	if (is_src) {
		error = parser_font_sources(state, tokens, count, face);
		return error;
	}

	/* unicode-range: the code points the face covers. */
	is_range = css_ident_equal(name, "unicode-range");
	if (is_range) {
		error = parser_font_ranges(state, tokens, count, face);
		return error;
	}

	/* font-display: one keyword (one this pass does not know is passed by). */
	if (css_ident_equal(name, "font-display") && count == 1U && tokens[0].type == CSS_TOKEN_IDENT) {
		if (css_ident_equal(&tokens[0], "auto"))
			face->display = CSS_FONT_DISPLAY_AUTO;
		else if (css_ident_equal(&tokens[0], "block"))
			face->display = CSS_FONT_DISPLAY_BLOCK;
		else if (css_ident_equal(&tokens[0], "swap"))
			face->display = CSS_FONT_DISPLAY_SWAP;
		else if (css_ident_equal(&tokens[0], "fallback"))
			face->display = CSS_FONT_DISPLAY_FALLBACK;
		else if (css_ident_equal(&tokens[0], "optional"))
			face->display = CSS_FONT_DISPLAY_OPTIONAL;
		return 0;
	}

	/* The metric overrides: a percentage or normal (a value that does not read is passed by). */
	is_ascent = css_ident_equal(name, "ascent-override");
	if (is_ascent) {
		(void)parser_font_percentage(tokens, count, 1, &face->ascent_override);
		return 0;
	}
	is_descent = css_ident_equal(name, "descent-override");
	if (is_descent) {
		(void)parser_font_percentage(tokens, count, 1, &face->descent_override);
		return 0;
	}
	is_line_gap = css_ident_equal(name, "line-gap-override");
	if (is_line_gap) {
		(void)parser_font_percentage(tokens, count, 1, &face->line_gap_override);
		return 0;
	}

	/* size-adjust: a percentage. */
	is_size = css_ident_equal(name, "size-adjust");
	if (is_size) {
		(void)parser_font_percentage(tokens, count, 0, &face->size_adjust);
		return 0;
	}

	/* A descriptor this pass does not use. */
	return 0;
}

/*
 * Reads an @font-face font-stretch or font-width descriptor: auto (no width
 * given), one width or two for a range, whose ends are swapped when they come
 * the wrong way round.  A value that does not read leaves the face as it was.
 */
static void
parser_font_stretch(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	struct css_font_face *face)
{
	struct css_parse parse;
	size_t second;
	float low;
	float high;
	float swap;
	int error;

	/* auto: the face's widths are its font's. */
	if (count == 1U && tokens[0].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[0], "auto")) {
		face->stretch_min = 0.0f;
		face->stretch_max = 0.0f;
		return;
	}

	/* The first width, and the second of a range. */
	parse.heap = state->heap;
	parse.arena = &state->sheet->arena;
	parse.quirks = 0;
	error = parser_font_width(&parse, &tokens[0], &low);
	if (error != 0)
		return;
	high = low;
	second = 1;
	while (second < count && tokens[second].type == CSS_TOKEN_WHITESPACE)
		second++;
	if (second < count) {
		error = parser_font_width(&parse, &tokens[second], &high);
		if (error != 0 || second + 1U != count)
			return;
	}
	if (high < low) {
		swap = low;
		low = high;
		high = swap;
	}
	face->stretch_min = low;
	face->stretch_max = high;
}

/* Reads one width of a descriptor, a keyword or a percentage as font-stretch reads it; a width of 0 is kept above 0, which means none. */
static int
parser_font_width(
	struct css_parse *parse,
	const struct css_token *token,
	float *width)
{
	struct css_declaration read;
	size_t made;
	int error;

	/* The property's own reading of one token. */
	made = 0;
	error = css_parse_value_as(parse, CSS_PROP_FONT_STRETCH, token, 1U, &read, &made);
	if (error != 0)
		return error;
	*width = read.value.number;
	if (*width < 0.001f)
		*width = 0.001f;

	/* Succeeded: the width is read. */
	return 0;
}

/* Reads an @font-face font-variation-settings descriptor as the property reads it (one that does not read is passed by). */
static int
parser_font_variations(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	struct css_font_face *face)
{
	struct css_parse parse;
	struct css_declaration read;
	size_t made;
	int error;

	/* The property's own reading of the value; normal keeps no atom. */
	parse.heap = state->heap;
	parse.arena = &state->sheet->arena;
	parse.quirks = 0;
	made = 0;
	error = css_parse_value_as(&parse, CSS_PROP_FONT_VARIATION_SETTINGS, tokens, count, &read, &made);
	if (error == ENOMEM)
		return error;
	if (error == 0)
		face->variation_settings = read.value.ident;

	/* Succeeded: the descriptor is read. */
	return 0;
}

/*
 * Reads a descriptor's percentage that is not below zero as a share (1.0 for
 * 100%, held to 100.0, past any a page needs), or normal, when it is allowed,
 * as a share below zero.  EINVAL, with *share as it was, for another value.
 */
static int
parser_font_percentage(
	const struct css_token *tokens,
	size_t count,
	int normal_allowed,
	float *share)
{
	double number;
	int normal;

	/* One token is the value. */
	if (count != 1U)
		return EINVAL;

	/* normal: the face's own. */
	if (tokens[0].type == CSS_TOKEN_IDENT) {
		normal = css_ident_equal(&tokens[0], "normal");
		if (!normal || !normal_allowed)
			return EINVAL;
		*share = -1.0f;
		return 0;
	}

	/* A percentage from zero up. */
	if (tokens[0].type != CSS_TOKEN_PERCENTAGE || !(tokens[0].number >= 0.0))
		return EINVAL;
	number = tokens[0].number / 100.0;
	if (number > 100.0)
		number = 100.0;
	*share = (float)number;

	/* Succeeded: the share is read. */
	return 0;
}

/*
 * Reads an @font-face font-style descriptor, without the whitespace around it: auto, normal, italic, or oblique with
 * no angle, one angle, or two for a range (each read as font-style reads it).  The face is italic for italic, oblique
 * alone, and an oblique whose angles all lean forward (above zero); otherwise it is upright, as font-style makes text
 * upright for an angle of zero or less.  EINVAL when the value does not read.
 */
static int
parser_font_style(
	const struct css_token *tokens,
	size_t count,
	int *italic)
{
	size_t used;
	size_t taken;
	float first;
	float second;

	/* A keyword first. */
	if (tokens[0].type != CSS_TOKEN_IDENT)
		return EINVAL;
	if (count == 1U && (css_ident_equal(&tokens[0], "auto") || css_ident_equal(&tokens[0], "normal"))) {
		*italic = 0;
		return 0;
	}
	if (count == 1U && css_ident_equal(&tokens[0], "italic")) {
		*italic = 1;
		return 0;
	}
	if (!css_ident_equal(&tokens[0], "oblique"))
		return EINVAL;

	/* oblique alone leans by its default angle. */
	if (count == 1U) {
		*italic = 1;
		return 0;
	}

	/* One angle, or two for a range, and nothing after them. */
	if (css_font_oblique_angle(tokens + 1, count - 1U, &used, &first) != 0)
		return EINVAL;
	used++;
	second = first;
	if (used < count) {
		if (css_font_oblique_angle(tokens + used, count - used, &taken, &second) != 0)
			return EINVAL;
		used += taken;
		if (used < count)
			return EINVAL;
	}

	/* Italic when both ends of the range (in either order) lean forward. */
	*italic = first > 0.0f && second > 0.0f;
	return 0;
}

/*
 * Reads a unicode-range descriptor: <urange> values joined by commas.  One
 * that does not read makes the whole descriptor invalid, and it is passed
 * by (the face keeps the ranges it had).  Otherwise the ranges, sorted and
 * joined, replace the face's ranges.  Gives ENOMEM when memory runs out.
 */
static int
parser_font_ranges(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	struct css_font_face *face)
{
	struct wb_vector found;
	struct css_unicode_range range;
	struct css_unicode_range *kept;
	size_t start;
	size_t end;
	size_t last;
	size_t joined;
	size_t index;
	int error;

	/* The sheet's text is what the ranges are read from. */
	if (state->units == NULL)
		return 0;

	/* Each comma-separated group is one range. */
	wb_vector_init(&found, sizeof(struct css_unicode_range));
	start = 0;
	while (start <= count) {
		end = start;
		while (end < count && tokens[end].type != CSS_TOKEN_COMMA)
			end++;

		/* The group without the whitespace around it; it is empty or has whitespace inside when invalid. */
		last = end;
		while (start < last && tokens[start].type == CSS_TOKEN_WHITESPACE)
			start++;
		while (last > start && tokens[last - 1U].type == CSS_TOKEN_WHITESPACE)
			last--;
		if (start == last) {
			wb_vector_release(&found);
			return 0;
		}
		for (index = start; index < last; index++) {
			if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
				wb_vector_release(&found);
				return 0;
			}
		}

		/* Reads the group from the sheet's text. */
		error = css_urange_parse(state->units + tokens[start].source_start, tokens[last - 1U].source_end - tokens[start].source_start, &range.first, &range.last);
		if (error != 0) {
			wb_vector_release(&found);
			return 0;
		}
		error = wb_vector_push(&found, &range);
		if (error != 0) {
			wb_vector_release(&found);
			return error;
		}

		/* The next group starts after the comma. */
		start = end + 1U;
	}

	/* Sorts and joins them, and keeps them in the sheet's arena. */
	joined = css_urange_normalize(found.items, found.count);
	kept = wb_arena_alloc(&state->sheet->arena, joined * sizeof(struct css_unicode_range));
	if (kept == NULL) {
		wb_vector_release(&found);
		return ENOMEM;
	}
	memcpy(kept, found.items, joined * sizeof(struct css_unicode_range));
	wb_vector_release(&found);

	/* A later descriptor replaces an earlier one. */
	face->ranges = kept;
	face->range_count = joined;
	return 0;
}

/* Reads a family name: a string, or words joined by single spaces, as an atom. */
static int
parser_font_family(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	struct vm_string **family)
{
	struct wb_units units;
	uint16_t space;
	size_t index;
	int error;

	/* A string is the name. */
	if (tokens[0].type == CSS_TOKEN_STRING) {
		*family = css_atom_from_units(state->heap, tokens[0].text, tokens[0].length);
		if (*family == NULL)
			return ENOMEM;
		return 0;
	}

	/* Otherwise the words, each space between them one space. */
	wb_units_init(&units);
	space = ' ';
	error = 0;
	for (index = 0; index < count && error == 0; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			error = wb_units_append(&units, &space, 1);
			continue;
		}

		/* Only words make a name. */
		if (tokens[index].type != CSS_TOKEN_IDENT) {
			wb_units_release(&units);
			return 0;
		}

		/* The word joins the name. */
		error = wb_units_append(&units, tokens[index].text, tokens[index].length);
	}

	/* The name as an atom. */
	if (error == 0) {
		*family = css_atom_from_units(state->heap, units.data, units.length);
		if (*family == NULL)
			error = ENOMEM;
	}

	/* The name's characters are the atom's now. */
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Succeeded: the family is named. */
	return 0;
}

/*
 * Reads src: a comma-separated list of url() sources, each optionally
 * followed by format(), and local() sources naming a face; those whose format
 * this browser does not read are passed by.  A src with a source that is kept
 * replaces the sources of an earlier one (a rule may give a plain url() first
 * for old browsers and the full list after it).
 */
static int
parser_font_sources(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	struct css_font_face *face)
{
	struct vm_string *url;
	struct vm_string *local;
	struct vm_string *sources[CSS_FONT_SOURCES];
	const struct css_token *arg;
	size_t index;
	size_t inner;
	size_t close;
	size_t end;
	size_t used;
	int formats[CSS_FONT_SOURCES];
	int is_url;
	int is_local;
	int is_format;
	int is_tech;
	int format_kind;
	int seen_format;
	int seen_tech;
	int seen_local;
	int invalid;
	int error;

	/* Walks the list, one source up to each comma. */
	used = 0;
	index = 0;
	url = NULL;
	local = NULL;
	format_kind = CSS_FONT_FORMAT_UNKNOWN;
	seen_format = 0;
	seen_tech = 0;
	seen_local = 0;
	invalid = 0;
	while (index <= count) {
		/* A comma, or the end, ends the source: a valid URL is kept with its format, a local() source with its name. */
		if (index == count || tokens[index].type == CSS_TOKEN_COMMA) {
			if (!invalid && url != NULL && format_kind != CSS_FONT_FORMAT_OTHER && used < CSS_FONT_SOURCES) {
				sources[used] = url;
				formats[used] = format_kind;
				used++;
			}

			/* So is a local() source, which names a face of the system's fonts. */
			if (!invalid && local != NULL && used < CSS_FONT_SOURCES) {
				sources[used] = local;
				formats[used] = CSS_FONT_FORMAT_LOCAL;
				used++;
			}

			/* The next source starts empty. */
			url = NULL;
			local = NULL;
			format_kind = CSS_FONT_FORMAT_UNKNOWN;
			seen_format = 0;
			seen_tech = 0;
			seen_local = 0;
			invalid = 0;
			index++;
			continue;
		}

		/* Ignores white space between components. */
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}

		/* An unquoted url(...). */
		if (tokens[index].type == CSS_TOKEN_URL) {
			if (url != NULL || seen_format || seen_tech || seen_local) {
				invalid = 1;
			} else {
				url = css_atom_from_units(state->heap, tokens[index].text, tokens[index].length);
				if (url == NULL)
					return ENOMEM;
			}
			index++;
			continue;
		}

		/* Anything other than a function in a source is invalid. */
		if (tokens[index].type != CSS_TOKEN_FUNCTION) {
			invalid = 1;
			index++;
			continue;
		}

		/* Finds the function's closing parenthesis. */
		close = index + 1U;
		while (close < count && tokens[close].type != CSS_TOKEN_CLOSE_PAREN)
			close++;

		/* Classifies the function: url(), local(), format() or tech(). */
		is_url = css_ident_equal(&tokens[index], "url");
		is_local = css_ident_equal(&tokens[index], "local");
		is_format = css_ident_equal(&tokens[index], "format");
		is_tech = css_ident_equal(&tokens[index], "tech");

		if (is_url) {
			if (url != NULL || seen_format || seen_tech || seen_local) {
				invalid = 1;
			} else {
				inner = index + 1U;
				while (inner < close && tokens[inner].type == CSS_TOKEN_WHITESPACE)
					inner++;
				end = close;
				while (end > inner && tokens[end - 1U].type == CSS_TOKEN_WHITESPACE)
					end--;
				if (end == inner + 1U && tokens[inner].type == CSS_TOKEN_STRING) {
					url = css_atom_from_units(state->heap, tokens[inner].text, tokens[inner].length);
					if (url == NULL)
						return ENOMEM;
				} else {
					invalid = 1;
				}
			}
		} else if (is_local) {
			/* local() names a font as it must, or the source is invalid. */
			if (url != NULL || seen_format || seen_tech || seen_local) {
				invalid = 1;
			} else {
				seen_local = 1;
				error = parser_font_local(state, tokens + index + 1U, close - (index + 1U), &local);
				if (error != 0)
					return error;
				if (local == NULL)
					invalid = 1;
			}
		} else if (is_format) {
			if (url == NULL || seen_format || seen_tech) {
				invalid = 1;
			} else {
				seen_format = 1;
				inner = index + 1U;
				while (inner < close && tokens[inner].type == CSS_TOKEN_WHITESPACE)
					inner++;
				end = close;
				while (end > inner && tokens[end - 1U].type == CSS_TOKEN_WHITESPACE)
					end--;
				if (end == inner + 1U &&
				    (tokens[inner].type == CSS_TOKEN_STRING || tokens[inner].type == CSS_TOKEN_IDENT)) {
					arg = &tokens[inner];
					format_kind = parser_font_format(arg);
				} else {
					format_kind = CSS_FONT_FORMAT_OTHER;
				}
			}
		} else if (is_tech) {
			if (url == NULL || seen_tech) {
				invalid = 1;
			} else {
				seen_tech = 1;
				if (!parser_font_tech_list(tokens + index + 1U, close - (index + 1U)))
					format_kind = CSS_FONT_FORMAT_OTHER;
			}
		} else {
			invalid = 1;
		}

		/* Past the function's closing parenthesis. */
		index = close < count ? close + 1U : count;
	}

	/* A list with no source kept leaves what an earlier src gave. */
	if (used == 0)
		return 0;

	/* This src's sources are the face's. */
	memcpy(face->sources, sources, used * sizeof(sources[0]));
	memcpy(face->formats, formats, used * sizeof(formats[0]));
	face->source_count = used;

	/* Succeeded: the sources are read. */
	return 0;
}

/*
 * Reads local()'s argument: one string, or identifiers joined by single spaces.  *name is the name's atom, or NULL for an
 * argument that names no font.  Returns 0 or ENOMEM.
 */
static int
parser_font_local(
	struct parser_state *state,
	const struct css_token *tokens,
	size_t count,
	struct vm_string **name)
{
	struct wb_units units;
	size_t index;
	size_t strings;
	size_t identifiers;
	uint16_t space;
	int error;

	/* The strings and identifiers, the identifiers' text gathered; anything else names no font. */
	*name = NULL;
	strings = 0;
	identifiers = 0;
	space = ' ';
	error = 0;
	wb_units_init(&units);
	for (index = 0; index < count && error == 0; index++) {
		if (tokens[index].type == CSS_TOKEN_STRING) {
			strings++;
			error = wb_units_append(&units, tokens[index].text, tokens[index].length);
		} else if (tokens[index].type == CSS_TOKEN_IDENT) {
			if (identifiers != 0U)
				error = wb_units_append(&units, &space, 1U);
			identifiers++;
			if (error == 0)
				error = wb_units_append(&units, tokens[index].text, tokens[index].length);
		} else if (tokens[index].type != CSS_TOKEN_WHITESPACE) {
			wb_units_release(&units);
			return 0;
		}
	}

	/* One string alone, or identifiers alone. */
	if (error == 0 && ((strings == 1U && identifiers == 0U) || (strings == 0U && identifiers != 0U))) {
		*name = css_atom_from_units(state->heap, units.data, units.length);
		if (*name == NULL)
			error = ENOMEM;
	}
	wb_units_release(&units);
	return error;
}

/* Names the format a format() string or identifier declares. */
static int
parser_font_format(
	const struct css_token *format)
{
	int is_string;

	is_string = format->type == CSS_TOKEN_STRING;

	/* WOFF, and the legacy quoted variations form. */
	if (css_units_equal_ascii(format->text, format->length, "woff") ||
	    (is_string && css_units_equal_ascii(format->text, format->length, "woff-variations")))
		return CSS_FONT_FORMAT_WOFF;

	/* WOFF 2, and the legacy quoted variations form. */
	if (css_units_equal_ascii(format->text, format->length, "woff2") ||
	    (is_string && css_units_equal_ascii(format->text, format->length, "woff2-variations")))
		return CSS_FONT_FORMAT_WOFF2;

	/* TrueType, OpenType, collection, and the legacy quoted variations forms. */
	if (css_units_equal_ascii(format->text, format->length, "truetype") ||
	    css_units_equal_ascii(format->text, format->length, "opentype") ||
	    css_units_equal_ascii(format->text, format->length, "collection") ||
	    (is_string && css_units_equal_ascii(format->text, format->length, "truetype-variations")) ||
	    (is_string && css_units_equal_ascii(format->text, format->length, "opentype-variations")))
		return CSS_FONT_FORMAT_TRUETYPE;

	/* Any other format. */
	return CSS_FONT_FORMAT_OTHER;
}

/* Tells whether tech()'s arguments are a non-empty comma-separated list of the font technologies that are supported (not SVG glyphs, Graphite nor incremental transfer). */
static int
parser_font_tech_list(
	const struct css_token *tokens,
	size_t count)
{
	static const char *const techs[] = {
		"features-opentype", "features-aat",
		"color-colrv0", "color-colrv1", "color-sbix", "color-cbdt",
		"variations", "palettes"
	};
	size_t index;
	size_t entry;
	int expect_ident;
	int known;

	expect_ident = 1;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (expect_ident) {
			if (tokens[index].type != CSS_TOKEN_IDENT)
				return 0;
			known = 0;
			for (entry = 0; entry < sizeof(techs) / sizeof(techs[0]); entry++) {
				if (css_units_equal_ascii(tokens[index].text, tokens[index].length, techs[entry])) {
					known = 1;
					break;
				}
			}
			if (!known)
				return 0;
			expect_ident = 0;
		} else {
			if (tokens[index].type != CSS_TOKEN_COMMA)
				return 0;
			expect_ident = 1;
		}
	}
	if (expect_ident)
		return 0;

	return 1;
}

/* Reads a weight: a number from 1 to 1000, normal (400) or bold (700). */
static int
parser_font_weight(
	const struct css_token *token,
	int *weight)
{
	int is_word;

	/* A number. */
	if (token->type == CSS_TOKEN_NUMBER) {
		if (token->number < 1 || token->number > 1000)
			return EINVAL;
		*weight = (int)token->number;
		return 0;
	}

	/* normal. */
	is_word = css_ident_equal(token, "normal");
	if (is_word) {
		*weight = 400;
		return 0;
	}

	/* bold. */
	is_word = css_ident_equal(token, "bold");
	if (is_word) {
		*weight = 700;
		return 0;
	}

	/* Anything else is not a weight. */
	return EINVAL;
}

/* Moves the @font-face rules into the sheet's arena. */
static int
parser_keep_font_faces(
	struct parser_state *state)
{
	struct css_sheet *sheet;
	size_t count;

	/* A sheet without faces keeps nothing. */
	sheet = state->sheet;
	count = state->font_faces.count;
	if (count == 0)
		return 0;

	/* The faces. */
	sheet->font_faces = wb_arena_alloc(&sheet->arena, count * sizeof(struct css_font_face));
	if (sheet->font_faces == NULL)
		return ENOMEM;
	memcpy(sheet->font_faces, state->font_faces.items, count * sizeof(struct css_font_face));

	/* Succeeded: the sheet has its faces. */
	sheet->font_face_count = count;
	return 0;
}

/* Moves the @font-palette-values rules into the sheet's arena. */
static int
parser_keep_palettes(
	struct parser_state *state)
{
	struct css_sheet *sheet;
	size_t count;

	/* A sheet without rules keeps nothing. */
	sheet = state->sheet;
	count = state->palettes.count;
	if (count == 0)
		return 0;

	/* The rules. */
	sheet->palettes = wb_arena_alloc(&sheet->arena, count * sizeof(struct css_sheet_palette));
	if (sheet->palettes == NULL)
		return ENOMEM;
	memcpy(sheet->palettes, state->palettes.items, count * sizeof(struct css_sheet_palette));

	/* Succeeded: the sheet has its rules. */
	sheet->palette_count = count;
	return 0;
}

/*
 * Keeps in the sheet the identifier tokens that may name a data-*, aria-*,
 * role or tabindex attribute.  Every such name of a selector or of attr() is one of them;
 * an identifier with the same text elsewhere only makes the list longer.
 */
static int
parser_keep_data_names(
	struct css_sheet *sheet,
	const struct css_token *tokens,
	size_t count)
{
	size_t index;
	size_t found;
	int named;

	/* How many there are. */
	found = 0;
	for (index = 0; index < count; index++) {
		named = parser_data_name(&tokens[index]);
		if (named)
			found++;
	}

	/* A sheet that names none keeps nothing. */
	if (found == 0)
		return 0;

	/* The room for them in the sheet's arena. */
	sheet->data_names = wb_arena_alloc(&sheet->arena, found * sizeof(*sheet->data_names));
	if (sheet->data_names == NULL)
		return ENOMEM;

	/* Each of them, in the order of the text. */
	for (index = 0; index < count; index++) {
		named = parser_data_name(&tokens[index]);
		if (named) {
			sheet->data_names[sheet->data_name_count] = tokens[index];
			sheet->data_name_count++;
		}
	}

	/* Succeeded: the names are kept. */
	return 0;
}

/* Notes in the sheet whether it writes a counter or a quote, wherever the word is. */
static void
parser_note_ordered(
	struct css_sheet *sheet,
	const struct css_token *tokens,
	size_t count)
{
	static const char *const words[] = {
		"counter-reset", "counter-increment", "counter-set", "counter", "counters",
		"open-quote", "close-quote", "no-open-quote", "no-close-quote"
	};
	size_t index;
	size_t word;

	for (index = 0; index < count; index++) {
		if (tokens[index].type != CSS_TOKEN_IDENT && tokens[index].type != CSS_TOKEN_FUNCTION)
			continue;
		for (word = 0; word < sizeof(words) / sizeof(words[0]); word++) {
			if (css_ident_equal(&tokens[index], words[word])) {
				sheet->orders_content = 1;
				return;
			}
		}
	}
}

/*
 * Keeps in the sheet the identifier tokens that name the attribute an attr()
 * reads (any attribute), wherever the function is written: the text of
 * generated content comes from the attribute, so a change to it must make
 * the boxes again.  A name with the same text elsewhere only makes the
 * list longer.
 */
static int
parser_keep_attr_names(
	struct css_sheet *sheet,
	const struct css_token *tokens,
	size_t count)
{
	size_t index;
	size_t found;
	size_t name;

	/* How many there are. */
	found = 0;
	for (index = 0; index < count; index++) {
		name = parser_attr_name(tokens, count, index);
		if (name != 0)
			found++;
	}

	/* A sheet with no attr() keeps nothing. */
	if (found == 0)
		return 0;

	/* The room for them in the sheet's arena. */
	sheet->attr_names = wb_arena_alloc(&sheet->arena, found * sizeof(*sheet->attr_names));
	if (sheet->attr_names == NULL)
		return ENOMEM;

	/* Each of them, in the order of the text. */
	for (index = 0; index < count; index++) {
		name = parser_attr_name(tokens, count, index);
		if (name != 0) {
			sheet->attr_names[sheet->attr_name_count] = tokens[name];
			sheet->attr_name_count++;
		}
	}

	/* Succeeded: the names are kept. */
	return 0;
}

/*
 * Gives the index of the identifier that names the attribute when the token
 * at index opens an attr() (the first token after it that is not white
 * space); 0 when it does not (the first token cannot be that name).
 */
static size_t
parser_attr_name(
	const struct css_token *tokens,
	size_t count,
	size_t index)
{
	size_t name;
	int is_attribute;

	/* Only the function attr. */
	if (tokens[index].type != CSS_TOKEN_FUNCTION)
		return 0;
	is_attribute = css_ident_equal(&tokens[index], "attr");
	if (!is_attribute)
		return 0;

	/* Its first argument, past the white space, when it is an identifier. */
	name = index + 1U;
	while (name < count && tokens[name].type == CSS_TOKEN_WHITESPACE)
		name++;
	if (name >= count || tokens[name].type != CSS_TOKEN_IDENT)
		return 0;
	return name;
}

/*
 * Tells whether a token is an identifier that begins as the name of an
 * attribute that no style reads unless a sheet names it: data-* and aria-*
 * (ASCII, any case), or role or tabindex.
 */
static int
parser_data_name(
	const struct css_token *token)
{
	static const char *const prefixes[] = { "data-", "aria-" };
	static const char *const words[] = { "role", "tabindex" };
	size_t which;
	size_t index;
	size_t length;
	uint16_t unit;
	int same;

	/* Only an identifier. */
	if (token->type != CSS_TOKEN_IDENT)
		return 0;

	/* An identifier longer than one of the prefixes, with each character of the prefix folded to lower case. */
	for (which = 0; which < sizeof(prefixes) / sizeof(prefixes[0]); which++) {
		length = strlen(prefixes[which]);
		if (token->length <= length)
			continue;
		same = 1;
		for (index = 0; index < length; index++) {
			unit = token->text[index];
			if (unit >= 'A' && unit <= 'Z')
				unit = (uint16_t)(unit - 'A' + 'a');
			if (unit != (uint16_t)prefixes[which][index])
				same = 0;
		}
		if (same)
			return 1;
	}

	/* One of the words, folded the same way. */
	for (which = 0; which < sizeof(words) / sizeof(words[0]); which++) {
		length = strlen(words[which]);
		if (token->length != length)
			continue;
		same = 1;
		for (index = 0; index < length; index++) {
			unit = token->text[index];
			if (unit >= 'A' && unit <= 'Z')
				unit = (uint16_t)(unit - 'A' + 'a');
			if (unit != (uint16_t)words[which][index])
				same = 0;
		}
		if (same)
			return 1;
	}
	return 0;
}

/* Tells whether a dimension token's unit is one of a NULL-ended list of units. */
static int
parser_unit_among(
	const struct css_token *token,
	const char *const *units)
{
	size_t index;

	for (index = 0; units[index] != NULL; index++) {
		if (css_units_equal_ascii(token->text, token->length, units[index]))
			return 1;
	}
	return 0;
}

static const char *const parser_length_units[] = { "px", "cm", "mm", "q", "in", "pt", "pc", "em", "rem", "ex", "rex", "ch", "rch", "cap", "rcap",
    "ic", "ric", "lh", "rlh", "vw", "vh", "vi", "vb", "vmin", "vmax", "svw", "svh", "svi", "svb", "svmin", "svmax",
    "lvw", "lvh", "lvi", "lvb", "lvmin", "lvmax", "dvw", "dvh", "dvi", "dvb", "dvmin", "dvmax",
    "cqw", "cqh", "cqi", "cqb", "cqmin", "cqmax", NULL };
static const char *const parser_absolute_units[] = { "px", "cm", "mm", "q", "in", "pt", "pc", "deg", "rad", "grad", "turn", "s", "ms", "hz",
    "khz", "dpi", "dpcm", "dppx", "x", "vw", "vh", "vi", "vb", "vmin", "vmax", "svw", "svh", "svi", "svb", "svmin", "svmax",
    "lvw", "lvh", "lvi", "lvb", "lvmin", "lvmax", "dvw", "dvh", "dvi", "dvb", "dvmin", "dvmax", NULL };
static const char *const parser_angle_units[] = { "deg", "rad", "grad", "turn", NULL };
static const char *const parser_time_units[] = { "s", "ms", NULL };
static const char *const parser_resolution_units[] = { "dpi", "dpcm", "dppx", "x", NULL };

/* Tells whether an identifier names a unit a dimension can have (a length, angle, time, frequency, resolution or flex unit). */
int
css_unit_known(
	const struct css_token *token)
{
	return css_ident_equal(token, "fr") || parser_unit_among(token, parser_length_units) || parser_unit_among(token, parser_absolute_units);
}

/* Returns the token span of one CSS component value starting at tokens[0]. */
static size_t
parser_component_span(
	const struct css_token *tokens,
	size_t count)
{
	size_t end;

	if (count == 0U)
		return 0U;
	if (tokens[0].type == CSS_TOKEN_FUNCTION || tokens[0].type == CSS_TOKEN_OPEN_PAREN ||
	    tokens[0].type == CSS_TOKEN_OPEN_SQUARE || tokens[0].type == CSS_TOKEN_OPEN_CURLY) {
		end = parser_skip_block(tokens, count, 0U);
		return end > 0U ? end : count;
	}
	return 1U;
}

/* Tells whether an identifier is a CSS-wide keyword or "default", which <custom-ident> forbids. */
static int
parser_ident_disallowed_custom(
	const struct css_token *token)
{
	if (token->type != CSS_TOKEN_IDENT)
		return 1;
	return css_ident_equal(token, "default") || css_ident_equal(token, "initial") || css_ident_equal(token, "inherit") ||
	    css_ident_equal(token, "unset") || css_ident_equal(token, "revert") || css_ident_equal(token, "revert-layer");
}

/*
 * Tells whether a value is a color that has currentcolor where the color parser takes only a color known now (the origin of
 * a relative color, a color of color-mix()): it is read again with each currentcolor as another color, which a color
 * takes in the same places.  Sets *matched_out and returns 0 or ENOMEM.
 */
static int
parser_color_with_current(
	const struct css_token *tokens,
	size_t count,
	int *matched_out)
{
	static const uint16_t black[] = { 'b', 'l', 'a', 'c', 'k' };
	struct css_token *copy;
	uint32_t color;
	size_t index;
	int found;
	int status;

	*matched_out = 0;

	/* Looks for any currentcolor identifier before copying the token slice. */
	found = 0;
	for (index = 0; index < count && !found; index++) {
		if (tokens[index].type == CSS_TOKEN_IDENT)
			found = css_ident_equal(&tokens[index], "currentcolor");
	}
	if (!found)
		return 0;

	/* Allocates a temporary copy with currentcolor substituted by black. */
	copy = malloc(count * sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	memcpy(copy, tokens, count * sizeof(*copy));

	/* Substitutes each currentcolor token and runs the color parser. */
	for (index = 0; index < count; index++) {
		if (copy[index].type == CSS_TOKEN_IDENT && css_ident_equal(&copy[index], "currentcolor")) {
			copy[index].text = black;
			copy[index].length = sizeof(black) / sizeof(black[0]);
		}
	}
	status = css_parse_color(copy, count, &color);
	free(copy);
	if (status == 0)
		*matched_out = 1;

	/* Succeeded: reports whether the substituted tokens parsed as a color. */
	return 0;
}

/* Tells whether tokens match a CSS <url> value (a url() token or url("...") function). */
static int
parser_matches_url(
	const struct css_token *tokens,
	size_t count)
{
	size_t index;
	size_t span;
	int is_url;

	if (count == 1U && tokens[0].type == CSS_TOKEN_URL)
		return 1;
	if (count < 3U || tokens[0].type != CSS_TOKEN_FUNCTION)
		return 0;
	is_url = css_ident_equal(&tokens[0], "url");
	if (!is_url)
		return 0;
	span = parser_component_span(tokens, count);
	if (span != count || tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return 0;
	index = 1U;
	while (index < count - 1U && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index >= count - 1U || tokens[index].type != CSS_TOKEN_STRING)
		return 0;
	index++;
	while (index < count - 1U && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	return index == count - 1U;
}

/* Tells whether a trimmed token slice matches one single (unmultiplied) syntax component; returns 0 or ENOMEM. */
static int
parser_syntax_matches_single(
	const struct css_syntax_component *component,
	const struct css_token *tokens,
	size_t count,
	int *matched_out)
{
	const struct css_token *token;
	uint32_t color;
	size_t index;
	size_t span;
	size_t functions;
	int matched;
	int is_math;
	int too_deep;
	int status;
	int error;

	*matched_out = 0;

	/* A value that nests too deeply matches no syntax other than the universal one. */
	if (component->kind != CSS_SYNTAX_ANY && component->kind != CSS_SYNTAX_OTHER) {
		too_deep = css_value_nests_too_deeply(tokens, count);
		if (too_deep)
			return 0;
	}

	/* Trims leading and trailing whitespace around the single component. */
	while (count > 0U && tokens[0].type == CSS_TOKEN_WHITESPACE) {
		tokens++;
		count--;
	}
	while (count > 0U && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;

	/* Universal and opaque syntaxes accept any value. */
	if (component->kind == CSS_SYNTAX_ANY || component->kind == CSS_SYNTAX_OTHER) {
		*matched_out = 1;
		return 0;
	}

	/* Empty token sequences match no typed syntax. */
	if (count == 0U)
		return 0;

	/* Colors allow either direct parsing or currentcolor substitution. */
	if (component->kind == CSS_SYNTAX_COLOR) {
		status = css_parse_color(tokens, count, &color);
		if (status == 0) {
			*matched_out = 1;
			return 0;
		}
		error = parser_color_with_current(tokens, count, matched_out);
		if (error != 0)
			return error;
		return 0;
	}

	/* URL values accept url tokens and url("...") functions. */
	if (component->kind == CSS_SYNTAX_URL) {
		*matched_out = parser_matches_url(tokens, count);
		return 0;
	}

	/* Image values accept URLs or a recognized image function. */
	if (component->kind == CSS_SYNTAX_IMAGE) {
		matched = parser_matches_url(tokens, count);
		if (matched) {
			*matched_out = 1;
			return 0;
		}
		if (tokens[0].type != CSS_TOKEN_FUNCTION)
			return 0;
		matched = css_is_image_function(&tokens[0]);
		if (!matched)
			return 0;
		span = parser_component_span(tokens, count);
		if (span == count)
			*matched_out = 1;
		return 0;
	}

	/* Single transform function validation delegates to the transform parser. */
	if (component->kind == CSS_SYNTAX_TRANSFORM_FUNCTION) {
		error = css_transform_fn_valid(tokens, count, matched_out);
		if (error != 0)
			return error;
		return 0;
	}

	/* Transform list requires one or more valid transform functions. */
	if (component->kind == CSS_SYNTAX_TRANSFORM_LIST) {
		index = 0U;
		functions = 0U;
		while (index < count) {
			if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
				index++;
				continue;
			}
			span = parser_component_span(tokens + index, count - index);
			if (span == 0U || index + span > count)
				return 0;
			matched = 0;
			error = css_transform_fn_valid(tokens + index, span, &matched);
			if (error != 0)
				return error;
			if (!matched)
				return 0;
			functions++;
			index += span;
		}
		if (functions > 0U)
			*matched_out = 1;
		return 0;
	}

	/* Strings must be a single string token. */
	if (component->kind == CSS_SYNTAX_STRING) {
		if (count == 1U && tokens[0].type == CSS_TOKEN_STRING)
			*matched_out = 1;
		return 0;
	}

	/* Custom identifiers exclude CSS-wide keywords and default. */
	if (component->kind == CSS_SYNTAX_CUSTOM_IDENT) {
		if (count != 1U || tokens[0].type != CSS_TOKEN_IDENT)
			return 0;
		matched = parser_ident_disallowed_custom(&tokens[0]);
		if (!matched)
			*matched_out = 1;
		return 0;
	}

	/* Literal keywords match case-sensitively against the registered ident. */
	if (component->kind == CSS_SYNTAX_LITERAL) {
		if (count != 1U || tokens[0].type != CSS_TOKEN_IDENT || tokens[0].length != component->ident_length)
			return 0;
		if (component->ident_length == 0U) {
			*matched_out = 1;
			return 0;
		}
		matched = memcmp(tokens[0].text, component->ident, component->ident_length * sizeof(uint16_t)) == 0;
		if (matched)
			*matched_out = 1;
		return 0;
	}

	/* Numeric, dimension, and percentage kinds accept one token or one math function. */
	token = &tokens[0];
	is_math = css_is_math_function(token);
	if (is_math) {
		span = parser_component_span(tokens, count);
		if (span == count) {
			*matched_out = 1;
			return 0;
		}
	}
	if (count != 1U)
		return 0;

	/* Checks the single numeric or dimension token against the expected unit family. */
	switch (component->kind) {
	case CSS_SYNTAX_NUMBER:
		if (token->type == CSS_TOKEN_NUMBER)
			*matched_out = 1;
		break;
	case CSS_SYNTAX_INTEGER:
		if (token->type == CSS_TOKEN_NUMBER && token->integer)
			*matched_out = 1;
		break;
	case CSS_SYNTAX_PERCENTAGE:
		if (token->type == CSS_TOKEN_PERCENTAGE)
			*matched_out = 1;
		break;
	case CSS_SYNTAX_LENGTH_PERCENTAGE:
		if (token->type == CSS_TOKEN_PERCENTAGE) {
			*matched_out = 1;
			break;
		}
		/* FALLTHROUGH */
	case CSS_SYNTAX_LENGTH:
		if (token->type == CSS_TOKEN_NUMBER && token->number == 0.0) {
			*matched_out = 1;
		} else if (token->type == CSS_TOKEN_DIMENSION) {
			matched = parser_unit_among(token, parser_length_units);
			if (matched)
				*matched_out = 1;
		}
		break;
	case CSS_SYNTAX_ANGLE:
		if (token->type == CSS_TOKEN_DIMENSION) {
			matched = parser_unit_among(token, parser_angle_units);
			if (matched)
				*matched_out = 1;
		}
		break;
	case CSS_SYNTAX_TIME:
		if (token->type == CSS_TOKEN_DIMENSION) {
			matched = parser_unit_among(token, parser_time_units);
			if (matched)
				*matched_out = 1;
		}
		break;
	case CSS_SYNTAX_RESOLUTION:
		if (token->type == CSS_TOKEN_DIMENSION && token->number >= 0.0) {
			matched = parser_unit_among(token, parser_resolution_units);
			if (matched)
				*matched_out = 1;
		}
		break;
	default:
		*matched_out = 1;
		break;
	}

	/* Succeeded: *matched_out records whether the token matched. */
	return 0;
}

/*
 * Tells whether a token sequence matches one parsed syntax component (including + or # multipliers).
 *
 * Sets *matched_out to 0 or 1 and returns ENOMEM on allocation failure.
 */
int
css_syntax_matches_component(
	const struct css_syntax_component *component,
	const struct css_token *tokens,
	size_t count,
	int *matched_out)
{
	size_t index;
	size_t start;
	size_t span;
	size_t depth;
	size_t items;
	int matched;
	int error;

	*matched_out = 0;

	/* Trims whitespace around the token sequence. */
	while (count > 0U && tokens[0].type == CSS_TOKEN_WHITESPACE) {
		tokens++;
		count--;
	}
	while (count > 0U && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	if (count == 0U)
		return 0;

	/* Unmultiplied components check the single value directly. */
	if (component->multiplier == 0) {
		error = parser_syntax_matches_single(component, tokens, count, matched_out);
		if (error != 0)
			return error;
		return 0;
	}

	/* Space-separated list (+). */
	if (component->multiplier == '+') {
		index = 0U;
		items = 0U;
		while (index < count) {
			if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
				index++;
				continue;
			}
			span = parser_component_span(tokens + index, count - index);
			if (span == 0U || index + span > count)
				return 0;
			matched = 0;
			error = parser_syntax_matches_single(component, tokens + index, span, &matched);
			if (error != 0)
				return error;
			if (!matched)
				return 0;
			items++;
			index += span;
		}
		if (items > 0U)
			*matched_out = 1;
		return 0;
	}

	/* Comma-separated list (#). */
	start = 0U;
	depth = 0U;
	items = 0U;
	for (index = 0U; index <= count; index++) {
		if (index < count) {
			if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN ||
			    tokens[index].type == CSS_TOKEN_OPEN_SQUARE || tokens[index].type == CSS_TOKEN_OPEN_CURLY) {
				depth++;
				continue;
			}
			if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN || tokens[index].type == CSS_TOKEN_CLOSE_SQUARE ||
			    tokens[index].type == CSS_TOKEN_CLOSE_CURLY) {
				if (depth > 0U)
					depth--;
				continue;
			}
			if (depth != 0U || tokens[index].type != CSS_TOKEN_COMMA)
				continue;
		}
		matched = 0;
		error = parser_syntax_matches_single(component, tokens + start, index - start, &matched);
		if (error != 0)
			return error;
		if (!matched)
			return 0;
		items++;
		start = index + 1U;
	}
	if (items > 0U)
		*matched_out = 1;

	/* Succeeded: *matched_out records whether every list item matched. */
	return 0;
}

/*
 * Tells whether a token sequence matches a registered property rule's full syntax.
 *
 * Sets *matched_out to 0 or 1 and returns ENOMEM on allocation failure.
 */
int
css_syntax_matches_rule(
	const struct css_property_rule *rule,
	const struct css_token *tokens,
	size_t count,
	int *matched_out)
{
	size_t branch;
	int matched;
	int error;

	*matched_out = 0;

	/* Universal or absent registrations accept every value. */
	if (rule == NULL || rule->syntax == CSS_SYNTAX_ANY) {
		*matched_out = 1;
		return 0;
	}

	/* Falls back to the single syntax kind when no component table is present. */
	if (rule->component_count == 0U) {
		error = css_syntax_matches(rule->syntax, tokens, count, matched_out);
		if (error != 0)
			return error;
		return 0;
	}

	/* Tests each |-separated branch in order until one matches. */
	for (branch = 0U; branch < rule->component_count; branch++) {
		matched = 0;
		error = css_syntax_matches_component(&rule->components[branch], tokens, count, &matched);
		if (error != 0)
			return error;
		if (matched) {
			*matched_out = 1;
			return 0;
		}
	}

	/* Succeeded: no branch matched. */
	return 0;
}

/*
 * Tells whether a value (whitespace around it allowed) is one of the kind a registered custom property's syntax takes (CSS_SYNTAX_*).
 *
 * A math function stands for a value of any kind, and a syntax this does not tell apart (the universal one and CSS_SYNTAX_OTHER)
 * takes any value.  Sets *matched_out to 0 or 1 and returns ENOMEM on allocation failure.
 */
int
css_syntax_matches(
	int syntax,
	const struct css_token *tokens,
	size_t count,
	int *matched_out)
{
	struct css_syntax_component component;
	int error;

	memset(&component, 0, sizeof(component));
	component.kind = syntax;
	error = parser_syntax_matches_single(&component, tokens, count, matched_out);
	if (error != 0)
		return error;

	/* Succeeded: *matched_out records whether the syntax matched. */
	return 0;
}

/* Tells whether UTF-16 units equal an exact case-sensitive ASCII string. */
static int
parser_units_exact_ascii(
	const uint16_t *units,
	size_t length,
	const char *ascii)
{
	size_t index;

	for (index = 0U; index < length; index++) {
		if (ascii[index] == '\0' || units[index] != (uint16_t)(unsigned char)ascii[index])
			return 0;
	}
	return ascii[length] == '\0';
}

/*
 * Parses an @property syntax string into its |-separated components (allocated in arena) and summary kind (CSS_SYNTAX_*).
 * Returns 0 on success, EINVAL for an invalid syntax string, or ENOMEM.
 */
static int
parser_syntax_parse(
	struct wb_arena *arena,
	const uint16_t *text,
	size_t length,
	int *kind_out,
	const struct css_syntax_component **components_out,
	size_t *count_out)
{
	static const struct {
		const char *name;
		int kind;
	} types[] = {
		{ "<length>", CSS_SYNTAX_LENGTH },
		{ "<number>", CSS_SYNTAX_NUMBER },
		{ "<percentage>", CSS_SYNTAX_PERCENTAGE },
		{ "<length-percentage>", CSS_SYNTAX_LENGTH_PERCENTAGE },
		{ "<color>", CSS_SYNTAX_COLOR },
		{ "<image>", CSS_SYNTAX_IMAGE },
		{ "<url>", CSS_SYNTAX_URL },
		{ "<integer>", CSS_SYNTAX_INTEGER },
		{ "<angle>", CSS_SYNTAX_ANGLE },
		{ "<time>", CSS_SYNTAX_TIME },
		{ "<resolution>", CSS_SYNTAX_RESOLUTION },
		{ "<transform-function>", CSS_SYNTAX_TRANSFORM_FUNCTION },
		{ "<transform-list>", CSS_SYNTAX_TRANSFORM_LIST },
		{ "<custom-ident>", CSS_SYNTAX_CUSTOM_IDENT },
		{ "<string>", CSS_SYNTAX_STRING },
	};
	struct wb_vector list;
	struct css_syntax_component item;
	struct css_syntax_component *kept;
	struct css_token *tokens;
	struct wb_arena scratch;
	uint16_t *ident_copy;
	size_t tok_count;
	size_t start;
	size_t end;
	size_t part_len;
	size_t index;
	size_t match;
	int found;
	int exact;
	int disallowed;
	int pushed;
	int error;

	*kind_out = -1;
	*components_out = NULL;
	*count_out = 0U;

	/* Strips surrounding whitespace and handles the universal syntax "*". */
	while (length > 0U && (text[0] == ' ' || text[0] == '\t' || text[0] == '\n' || text[0] == '\r' || text[0] == '\f')) {
		text++;
		length--;
	}
	while (length > 0U && (text[length - 1U] == ' ' || text[length - 1U] == '\t' || text[length - 1U] == '\n' ||
	    text[length - 1U] == '\r' || text[length - 1U] == '\f'))
		length--;
	if (length == 0U)
		return EINVAL;
	if (length == 1U && text[0] == '*') {
		*kind_out = CSS_SYNTAX_ANY;
		return 0;
	}

	/* Splits on unescaped top-level | and validates every component. */
	wb_vector_init(&list, sizeof(struct css_syntax_component));
	error = 0;
	start = 0U;
	for (index = 0U; index <= length && error == 0; index++) {
		if (index < length && text[index] == '\\' && index + 1U < length &&
		    text[index + 1U] != '\n' && text[index + 1U] != '\r' && text[index + 1U] != '\f') {
			index++;
			continue;
		}
		if (index != length && text[index] != '|')
			continue;
		end = index;
		while (start < end && (text[start] == ' ' || text[start] == '\t' || text[start] == '\n' ||
		    text[start] == '\r' || text[start] == '\f'))
			start++;
		while (end > start && (text[end - 1U] == ' ' || text[end - 1U] == '\t' || text[end - 1U] == '\n' ||
		    text[end - 1U] == '\r' || text[end - 1U] == '\f'))
			end--;
		part_len = end - start;
		if (part_len == 0U) {
			error = EINVAL;
			break;
		}
		memset(&item, 0, sizeof(item));
		if (text[start] == '<') {
			if (part_len >= 2U && (text[end - 1U] == '+' || text[end - 1U] == '#')) {
				item.multiplier = (int)text[end - 1U];
				part_len--;
			}
			found = 0;
			for (match = 0U; match < sizeof(types) / sizeof(types[0]); match++) {
				exact = parser_units_exact_ascii(text + start, part_len, types[match].name);
				if (exact) {
					item.kind = types[match].kind;
					found = 1;
					break;
				}
			}
			if (!found || (item.kind == CSS_SYNTAX_TRANSFORM_LIST && item.multiplier != 0)) {
				error = EINVAL;
				break;
			}
		} else {
			/* Tokenizes a literal <custom-ident> with an optional adjacent + or # multiplier. */
			wb_arena_init(&scratch, 256U);
			tokens = NULL;
			tok_count = 0U;
			error = css_tokenize(&scratch, text + start, part_len, &tokens, &tok_count);
			if (error == 0) {
				if (tok_count > 0U && tokens[tok_count - 1U].type == CSS_TOKEN_EOF)
					tok_count--;
				disallowed = 1;
				if (tok_count >= 1U && tokens[0].type == CSS_TOKEN_IDENT)
					disallowed = parser_ident_disallowed_custom(&tokens[0]);
				if (tok_count == 1U && !disallowed &&
				    tokens[0].leading_comments_length == 0U &&
				    tokens[0].source_start == 0U &&
				    tokens[0].source_end == part_len) {
					item.kind = CSS_SYNTAX_LITERAL;
				} else if (tok_count == 2U && !disallowed &&
				    tokens[0].leading_comments_length == 0U &&
				    tokens[1].leading_comments_length == 0U &&
				    tokens[0].source_start == 0U &&
				    tokens[1].type == CSS_TOKEN_DELIM && (tokens[1].delim == '+' || tokens[1].delim == '#') &&
				    tokens[0].source_end == tokens[1].source_start &&
				    tokens[1].source_end == part_len) {
					item.kind = CSS_SYNTAX_LITERAL;
					item.multiplier = (int)tokens[1].delim;
				} else {
					error = EINVAL;
				}
				if (error == 0) {
					ident_copy = wb_arena_alloc(arena, (tokens[0].length > 0U ? tokens[0].length : 1U) * sizeof(*ident_copy));
					if (ident_copy == NULL) {
						error = ENOMEM;
					} else {
						if (tokens[0].length > 0U)
							memcpy(ident_copy, tokens[0].text, tokens[0].length * sizeof(*ident_copy));
						item.ident = ident_copy;
						item.ident_length = tokens[0].length;
					}
				}
			}
			wb_arena_release(&scratch);
			if (error != 0)
				break;
		}
		pushed = wb_vector_push(&list, &item);
		if (pushed != 0) {
			error = ENOMEM;
			break;
		}
		start = index + 1U;
	}
	if (error == 0 && list.count == 0U)
		error = EINVAL;
	if (error == 0) {
		kept = wb_arena_alloc(arena, list.count * sizeof(*kept));
		if (kept == NULL) {
			error = ENOMEM;
		} else {
			memcpy(kept, list.items, list.count * sizeof(*kept));
			*components_out = kept;
			*count_out = list.count;
			if (list.count == 1U && kept[0].multiplier == 0)
				*kind_out = kept[0].kind;
			else
				*kind_out = CSS_SYNTAX_OTHER;
		}
	}
	wb_vector_release(&list);
	return error;
}

/*
 * Parses a token slice inside attr(... type(...)) into syntax components using parser_syntax_parse.
 * Accepts only whitespace, identifier, and delimiter tokens. Returns 0, EINVAL, or ENOMEM.
 */
int
css_syntax_parse_tokens(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	int *kind_out,
	const struct css_syntax_component **components_out,
	size_t *count_out)
{
	uint16_t inline_buf[256];
	uint16_t *buf;
	size_t total;
	size_t pos;
	size_t index;

	*kind_out = -1;
	*components_out = NULL;
	*count_out = 0U;

	/* Computes UTF-16 length and rejects tokens outside the CSS syntax grammar. */
	total = 0U;
	for (index = 0U; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE || tokens[index].type == CSS_TOKEN_DELIM)
			total += 1U;
		else if (tokens[index].type == CSS_TOKEN_IDENT)
			total += tokens[index].length;
		else
			return EINVAL;
	}
	if (total == 0U)
		return EINVAL;

	/* Reconstructs syntax string and delegates to the @property syntax parser. */
	buf = inline_buf;
	if (total > sizeof(inline_buf) / sizeof(inline_buf[0])) {
		buf = wb_arena_alloc(arena, total * sizeof(uint16_t));
		if (buf == NULL)
			return ENOMEM;
	}
	pos = 0U;
	for (index = 0U; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			buf[pos++] = ' ';
		} else if (tokens[index].type == CSS_TOKEN_DELIM) {
			buf[pos++] = (uint16_t)tokens[index].delim;
		} else if (tokens[index].length != 0U) {
			memcpy(buf + pos, tokens[index].text, tokens[index].length * sizeof(uint16_t));
			pos += tokens[index].length;
		}
	}
	return parser_syntax_parse(arena, buf, total, kind_out, components_out, count_out);
}

/* Tells whether a value is computationally independent: no var(), env(), attr(), anchor(), and (for non-universal syntax) no relative dimensions. */
static int
parser_value_independent(
	const struct css_token *tokens,
	size_t count,
	int check_dimensions)
{
	size_t index;
	int disallowed;

	for (index = 0U; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION) {
			disallowed = css_ident_equal(&tokens[index], "var") || css_ident_equal(&tokens[index], "env") ||
			    css_ident_equal(&tokens[index], "attr") || css_ident_equal(&tokens[index], "anchor") ||
			    css_ident_equal(&tokens[index], "anchor-size");
			if (disallowed)
				return 0;
		}
		if (check_dimensions && tokens[index].type == CSS_TOKEN_DIMENSION) {
			disallowed = !parser_unit_among(&tokens[index], parser_absolute_units);
			if (disallowed)
				return 0;
		}
	}
	return 1;
}

/*
 * Gives a registration's initial value as its computed value (the tokens in the arena), where it has one that does not depend on the
 * element: a length relative to the viewport stays as written, for the cascade to compute.  Returns 0, or ENOMEM.
 */
static int
parser_initial_computed(
	struct wb_arena *arena,
	struct css_property_rule *rule)
{
	struct css_token *kept;
	size_t count;
	int converted;
	int error;

	/* Computes the initial value directly into the sheet arena when element-independent. */
	kept = NULL;
	count = 0U;
	converted = 0;
	error = css_custom_computed_rule(rule, rule->initial, rule->initial_count, NULL, arena, &kept, &count, &converted);
	if (error != 0)
		return error;
	if (!converted)
		return 0;

	/* Succeeded: keeps the computed tokens on the rule. */
	rule->initial = kept;
	rule->initial_count = count;
	return 0;
}

/*
 * Makes a sheet that holds only the registration of a custom property a script asked for (CSS.registerProperty): its name,
 * syntax string, whether it inherits and its initial value (NULL: none).  Returns EINVAL, with no sheet, when the registration
 * is not valid: a name that is no custom property's, a string that is no syntax, or an initial value that the syntax does not
 * take or that is not computationally independent (one is needed by every syntax but the universal one).
 */
int
css_sheet_create_property(
	struct css_sheet **sheet,
	struct vm_heap *heap,
	const uint16_t *name,
	size_t name_length,
	const uint16_t *syntax,
	size_t syntax_length,
	int inherits,
	const uint16_t *initial,
	size_t initial_length)
{
	struct css_property_rule *rule;
	struct token_range initial_range;
	struct css_token *tokens;
	struct css_token *kept;
	struct css_sheet *made;
	size_t count;
	size_t start;
	size_t index;
	int decl_ok;
	int match_ok;
	int indep_ok;
	int error;

	/* An empty sheet, then the rule in its arena. */
	*sheet = NULL;
	if (name_length < 3U || name[0] != '-' || name[1] != '-')
		return EINVAL;
	error = css_sheet_create(&made, heap, NULL, 0);
	if (error != 0)
		return error;
	made->heap = heap;
	rule = wb_arena_alloc(&made->arena, sizeof(*rule));
	if (rule == NULL) {
		css_sheet_destroy(made);
		return ENOMEM;
	}
	memset(rule, 0, sizeof(*rule));
	rule->inherits = inherits != 0;
	error = parser_syntax_parse(&made->arena, syntax, syntax_length, &rule->syntax, &rule->components, &rule->component_count);

	/* The initial value's tokens (their texts in the sheet's arena), without the whitespace around them; a semicolon ends no value here. */
	if (error == 0 && initial != NULL) {
		error = css_tokenize_loose(&made->arena, initial, initial_length, NULL, NULL, &tokens, &count);
		if (error == 0) {
			start = 0U;
			while (start < count && tokens[start].type == CSS_TOKEN_WHITESPACE)
				start++;
			while (count > start && (tokens[count - 1U].type == CSS_TOKEN_WHITESPACE || tokens[count - 1U].type == CSS_TOKEN_EOF))
				count--;
			for (index = start; index < count && error == 0; index++) {
				if (tokens[index].type == CSS_TOKEN_SEMICOLON || tokens[index].type == CSS_TOKEN_BAD_STRING ||
				    tokens[index].type == CSS_TOKEN_BAD_URL)
					error = EINVAL;
			}
			initial_range.tokens = tokens + start;
			initial_range.count = count - start;
			if (error == 0 && initial_range.count > 0U) {
				decl_ok = parser_declaration_value(initial_range, 1);
				if (!decl_ok)
					error = EINVAL;
			}
			if (error == 0 && count > start) {
				kept = wb_arena_alloc(&made->arena, (count - start) * sizeof(*kept));
				if (kept == NULL)
					error = ENOMEM;
				else
					memcpy(kept, tokens + start, (count - start) * sizeof(*kept));
				rule->initial = kept;
				rule->initial_count = kept == NULL ? 0U : count - start;
			}
			wb_arena_loose_free(tokens);
		}
	}
	if (error == 0 && rule->initial_count == 0U && rule->syntax != CSS_SYNTAX_ANY)
		error = EINVAL;
	if (error == 0 && rule->initial_count != 0U) {
		match_ok = 0;
		error = css_syntax_matches_rule(rule, rule->initial, rule->initial_count, &match_ok);
		if (error == 0) {
			if (!match_ok) {
				error = EINVAL;
			} else {
				indep_ok = parser_value_independent(rule->initial, rule->initial_count, rule->syntax != CSS_SYNTAX_ANY);
				if (!indep_ok)
					error = EINVAL;
			}
		}
	}
	if (error == 0 && rule->initial_count != 0U)
		error = parser_initial_computed(&made->arena, rule);
	if (error == 0) {
		rule->name = css_atom_from_units(heap, name, name_length);
		if (rule->name == NULL)
			error = ENOMEM;
	}
	if (error != 0) {
		css_sheet_destroy(made);
		return error;
	}

	/* Succeeded: the caller owns the sheet. */
	made->properties = rule;
	made->property_count = 1U;
	*sheet = made;
	return 0;
}

/* Parsed descriptors of an @property rule shared by the sheet parser, rule model, and CSSOM. */
struct parser_property_parsed {
	const struct css_token *name;
	const uint16_t *syntax_text;
	size_t syntax_length;
	struct token_range initial;
	int have_initial;
	struct css_property_rule rule;
};

/* Tells whether a descriptor value ends with top-level !important (not inside an unclosed block). */
static int
parser_descriptor_important(
	struct token_range value)
{
	size_t index;
	size_t depth;
	int type;
	int is_important;

	if (value.count < 2U)
		return 0;
	index = value.count - 1U;
	if (value.tokens[index].type != CSS_TOKEN_IDENT)
		return 0;
	is_important = css_ident_equal(&value.tokens[index], "important");
	if (!is_important)
		return 0;

	/* Ignores !important when an unclosed block leaves the trailing tokens nested. */
	depth = 0U;
	for (index = 0U; index < value.count; index++) {
		type = value.tokens[index].type;
		if (type == CSS_TOKEN_OPEN_PAREN || type == CSS_TOKEN_OPEN_SQUARE ||
		    type == CSS_TOKEN_FUNCTION || type == CSS_TOKEN_OPEN_CURLY)
			depth++;
		else if ((type == CSS_TOKEN_CLOSE_PAREN || type == CSS_TOKEN_CLOSE_SQUARE ||
		    type == CSS_TOKEN_CLOSE_CURLY) && depth > 0U)
			depth--;
	}
	if (depth != 0U)
		return 0;

	/* Checks for a preceding '!' delimiter before optional whitespace. */
	index = value.count - 1U;
	while (index > 0U && value.tokens[index - 1U].type == CSS_TOKEN_WHITESPACE)
		index--;
	if (index > 0U && value.tokens[index - 1U].type == CSS_TOKEN_DELIM && value.tokens[index - 1U].delim == '!')
		return 1;
	return 0;
}

/*
 * Parses an @property prelude and body into *parsed (allocating syntax components in arena).
 * Returns 0 with *valid_out set to 1 when valid or 0 when invalid, or ENOMEM.
 */
static int
parser_property_parse(
	struct wb_arena *arena,
	const struct css_token *prelude,
	size_t prelude_count,
	const struct css_token *body,
	size_t body_count,
	struct parser_property_parsed *parsed,
	int *valid_out)
{
	const struct css_syntax_component *components;
	struct token_range value;
	const struct css_token *name;
	size_t component_count;
	size_t start;
	size_t index;
	size_t colon;
	size_t at;
	int kind;
	int have_syntax;
	int have_inherits;
	int is_imp;
	int is_syntax;
	int is_inherits;
	int is_initial;
	int is_true;
	int is_false;
	int decl_ok;
	int match_ok;
	int indep_ok;
	int error;

	*valid_out = 0;
	memset(parsed, 0, sizeof(*parsed));

	/* The prelude must be a single <custom-property-name> identifier. */
	name = NULL;
	for (index = 0U; index < prelude_count; index++) {
		if (prelude[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (name != NULL || prelude[index].type != CSS_TOKEN_IDENT)
			return 0;
		name = &prelude[index];
	}
	if (name == NULL || name->length < 3U || name->text[0] != '-' || name->text[1] != '-')
		return 0;
	parsed->name = name;
	have_syntax = 0;
	have_inherits = 0;

	/* Reads descriptors separated by top-level semicolons; invalid descriptors are ignored without erasing earlier valid ones. */
	start = 0U;
	while (start < body_count) {
		index = start;
		while (index < body_count && body[index].type != CSS_TOKEN_SEMICOLON) {
			if (body[index].type == CSS_TOKEN_FUNCTION || body[index].type == CSS_TOKEN_OPEN_PAREN ||
			    body[index].type == CSS_TOKEN_OPEN_SQUARE || body[index].type == CSS_TOKEN_OPEN_CURLY)
				index = parser_skip_block(body, body_count, index);
			else
				index++;
		}
		at = start;
		while (at < index && body[at].type == CSS_TOKEN_WHITESPACE)
			at++;
		colon = at + 1U;
		while (colon < index && body[colon].type == CSS_TOKEN_WHITESPACE)
			colon++;
		if (at < index && body[at].type == CSS_TOKEN_IDENT && colon < index && body[colon].type == CSS_TOKEN_COLON) {
			value.tokens = body + colon + 1U;
			value.count = index - colon - 1U;
			while (value.count > 0U && value.tokens[0].type == CSS_TOKEN_WHITESPACE) {
				value.tokens++;
				value.count--;
			}
			while (value.count > 0U && value.tokens[value.count - 1U].type == CSS_TOKEN_WHITESPACE)
				value.count--;
			is_imp = parser_descriptor_important(value);
			if (!is_imp) {
				is_syntax = css_ident_equal(&body[at], "syntax");
				if (is_syntax) {
					if (value.count == 1U && value.tokens[0].type == CSS_TOKEN_STRING) {
						error = parser_syntax_parse(arena, value.tokens[0].text, value.tokens[0].length,
						    &kind, &components, &component_count);
						if (error == ENOMEM)
							return ENOMEM;
						if (error == 0) {
							parsed->rule.syntax = kind;
							parsed->rule.components = components;
							parsed->rule.component_count = component_count;
							parsed->syntax_text = value.tokens[0].text;
							parsed->syntax_length = value.tokens[0].length;
							have_syntax = 1;
						}
					}
				} else {
					is_inherits = css_ident_equal(&body[at], "inherits");
					if (is_inherits) {
						if (value.count == 1U && value.tokens[0].type == CSS_TOKEN_IDENT) {
							is_true = css_ident_equal(&value.tokens[0], "true");
							is_false = 0;
							if (!is_true)
								is_false = css_ident_equal(&value.tokens[0], "false");
							if (is_true || is_false) {
								parsed->rule.inherits = is_true;
								have_inherits = 1;
							}
						}
					} else {
						is_initial = css_ident_equal(&body[at], "initial-value");
						if (is_initial) {
							decl_ok = value.count == 0U ? 1 : parser_declaration_value(value, 1);
							if (decl_ok) {
								parsed->initial = value;
								parsed->have_initial = 1;
							}
						}
					}
				}
			}
		}
		start = index + 1U;
	}

	/* Validates required descriptors, syntax conformance, and computational independence. */
	if (!have_syntax || !have_inherits)
		return 0;
	if (parsed->rule.syntax != CSS_SYNTAX_ANY) {
		if (!parsed->have_initial || parsed->initial.count == 0U)
			return 0;
		match_ok = 0;
		error = css_syntax_matches_rule(&parsed->rule, parsed->initial.tokens, parsed->initial.count, &match_ok);
		if (error != 0)
			return error;
		if (!match_ok)
			return 0;
		indep_ok = parser_value_independent(parsed->initial.tokens, parsed->initial.count, 1);
		if (!indep_ok)
			return 0;
	} else if (parsed->have_initial && parsed->initial.count > 0U) {
		indep_ok = parser_value_independent(parsed->initial.tokens, parsed->initial.count, 0);
		if (!indep_ok)
			return 0;
	}
	*valid_out = 1;
	return 0;
}

/*
 * Reads an @property rule: the custom property it names and its syntax, inherits and initial-value descriptors.  A rule without
 * the syntax or inherits descriptor, or without an initial value that its syntax takes and that is computationally independent
 * (one is needed by every syntax but the universal one), registers nothing.
 */
static int
parser_property(
	struct parser_state *state,
	const struct css_token *prelude,
	size_t prelude_count,
	const struct css_token *body,
	size_t body_count,
	const struct css_media *media)
{
	struct parser_property_parsed parsed;
	struct css_declaration kept;
	int valid;
	int error;

	error = parser_property_parse(&state->sheet->arena, prelude, prelude_count, body, body_count, &parsed, &valid);
	if (error != 0 || !valid)
		return error;
	parsed.rule.media = media;
	parsed.rule.layer = state->layer;
	if (parsed.have_initial && parsed.initial.count > 0U) {
		error = parser_keep_raw(&state->sheet->arena, parsed.initial, &kept);
		if (error != 0)
			return ENOMEM;
		parsed.rule.initial = kept.raw;
		parsed.rule.initial_count = kept.raw_count;
		error = parser_initial_computed(&state->sheet->arena, &parsed.rule);
		if (error != 0)
			return ENOMEM;
	}
	parsed.rule.name = css_atom_from_units(state->heap, parsed.name->text, parsed.name->length);
	if (parsed.rule.name == NULL)
		return ENOMEM;
	error = wb_vector_push(&state->properties, &parsed.rule);
	if (error != 0)
		return ENOMEM;
	return 0;
}

/*
 * Parses an @property rule's prelude and body text for CSSOM: writes decoded name, syntax, inherits, and original trimmed
 * initial-value source into the output buffers.  Sets *valid_out to 0 when the rule is invalid.  Returns 0, or ENOMEM.
 */
int
css_property_rule_parse(
	struct vm_heap *heap,
	const uint16_t *prelude,
	size_t prelude_length,
	const uint16_t *body,
	size_t body_length,
	struct wb_units *name_out,
	struct wb_units *syntax_out,
	int *inherits_out,
	struct wb_units *initial_out,
	int *has_initial_out,
	int *valid_out)
{
	struct parser_property_parsed parsed;
	struct wb_arena arena;
	struct css_token *pre_tokens;
	struct css_token *body_tokens;
	size_t pre_count;
	size_t body_count;
	size_t init_start;
	size_t init_end;
	int valid;
	int error;

	(void)heap;
	*valid_out = 0;
	*inherits_out = 0;
	*has_initial_out = 0;
	wb_arena_init(&arena, 1024U);
	pre_tokens = NULL;
	body_tokens = NULL;
	pre_count = 0U;
	body_count = 0U;
	error = css_tokenize(&arena, prelude, prelude_length, &pre_tokens, &pre_count);
	if (error == 0)
		error = css_tokenize(&arena, body, body_length, &body_tokens, &body_count);
	if (error == 0) {
		if (pre_count > 0U && pre_tokens[pre_count - 1U].type == CSS_TOKEN_EOF)
			pre_count--;
		if (body_count > 0U && body_tokens[body_count - 1U].type == CSS_TOKEN_EOF)
			body_count--;
		error = parser_property_parse(&arena, pre_tokens, pre_count, body_tokens, body_count, &parsed, &valid);
		if (error == 0 && valid) {
			error = wb_units_append(name_out, parsed.name->text, parsed.name->length);
			if (error == 0)
				error = wb_units_append(syntax_out, parsed.syntax_text, parsed.syntax_length);
			if (error == 0 && parsed.have_initial) {
				*has_initial_out = 1;
				if (parsed.initial.count > 0U) {
					init_start = parsed.initial.tokens[0].source_start;
					init_end = parsed.initial.tokens[parsed.initial.count - 1U].source_end;
					if (init_end > body_length)
						init_end = body_length;
					if (init_start < init_end)
						error = wb_units_append(initial_out, body + init_start, init_end - init_start);
				}
			}
			if (error == 0) {
				*inherits_out = parsed.rule.inherits;
				*valid_out = 1;
			}
		}
	}
	wb_arena_release(&arena);
	return error == ENOMEM ? ENOMEM : 0;
}

/*
 * Validates a full "@property <name> { ... }" rule text for the CSSOM rule model.
 * Sets *valid_out to 1 when valid or 0 otherwise.  Returns 0, or ENOMEM.
 */
int
css_property_text_valid(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length,
	int *valid_out)
{
	struct parser_property_parsed parsed;
	struct wb_arena arena;
	struct css_token *tokens;
	size_t count;
	size_t index;
	size_t pre_start;
	size_t block_open;
	size_t body_count;
	int is_property;
	int valid;
	int error;

	(void)heap;
	*valid_out = 0;
	wb_arena_init(&arena, 1024U);
	tokens = NULL;
	count = 0U;
	error = css_tokenize(&arena, units, length, &tokens, &count);
	if (error == 0) {
		if (count > 0U && tokens[count - 1U].type == CSS_TOKEN_EOF)
			count--;
		index = 0U;
		while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		is_property = 0;
		if (index < count && tokens[index].type == CSS_TOKEN_AT_KEYWORD)
			is_property = css_ident_equal(&tokens[index], "property");
		if (is_property) {
			pre_start = index + 1U;
			block_open = pre_start;
			while (block_open < count && tokens[block_open].type != CSS_TOKEN_OPEN_CURLY &&
			    tokens[block_open].type != CSS_TOKEN_SEMICOLON)
				block_open++;
			if (block_open < count && tokens[block_open].type == CSS_TOKEN_OPEN_CURLY) {
				(void)parser_read_block(tokens, count, block_open, &body_count);
				error = parser_property_parse(&arena, tokens + pre_start, block_open - pre_start,
				    tokens + block_open + 1U, body_count, &parsed, &valid);
				if (error == 0 && valid)
					*valid_out = 1;
			}
		}
	}
	wb_arena_release(&arena);
	return error == ENOMEM ? ENOMEM : 0;
}

/* Reads a sheet's @font-palette-values rule, kept when its name reads. */
static int
parser_palette_rule(
	struct parser_state *state,
	const struct css_token *name_tokens,
	size_t name_count,
	const struct css_token *body,
	size_t body_count,
	const struct css_media *media)
{
	struct css_sheet_palette palette;
	int valid;
	int error;

	/* The rule, its lists in the sheet's arena. */
	error = parser_palette_parse(state->heap, &state->sheet->arena, name_tokens, name_count, body, body_count, &palette.rule, &valid);
	if (error != 0)
		return error;
	if (!valid)
		return 0;

	/* Kept with the @media around it. */
	palette.media = media;
	error = wb_vector_push(&state->palettes, &palette);
	if (error != 0)
		return ENOMEM;

	/* Succeeded: the sheet has the rule. */
	return 0;
}

/* Moves the @view-transition rules into the sheet's arena. */
static int
parser_keep_transitions(
	struct parser_state *state)
{
	struct css_sheet *sheet;
	size_t count;

	/* A sheet without rules keeps nothing. */
	sheet = state->sheet;
	count = state->transitions.count;
	if (count == 0)
		return 0;

	/* The rules. */
	sheet->transitions = wb_arena_alloc(&sheet->arena, count * sizeof(struct css_sheet_transition));
	if (sheet->transitions == NULL)
		return ENOMEM;
	memcpy(sheet->transitions, state->transitions.items, count * sizeof(struct css_sheet_transition));

	/* Succeeded: the sheet has its rules. */
	sheet->transition_count = count;
	return 0;
}

/* Reads a sheet's @view-transition rule, which a prelude drops. */
static int
parser_transition_rule(
	struct parser_state *state,
	const struct css_token *prelude,
	size_t prelude_count,
	const struct css_token *body,
	size_t body_count,
	const struct css_media *media)
{
	struct css_sheet_transition transition;
	struct token_range names;
	struct wb_vector types;
	int has_types;
	int error;

	/* The rule has no prelude. */
	names.tokens = prelude;
	names.count = prelude_count;
	names = parser_trim(names);
	if (names.count != 0U)
		return 0;

	/* What its descriptors say. */
	memset(&transition, 0, sizeof(transition));
	wb_vector_init(&types, sizeof(struct vm_string *));
	error = parser_transition_parse(state->heap, body, body_count, &transition.navigation, &types, &has_types);
	if (error == 0 && types.count != 0U) {
		transition.types = wb_arena_alloc(&state->sheet->arena, types.count * sizeof(struct vm_string *));
		if (transition.types == NULL) {
			error = ENOMEM;
		} else {
			memcpy(transition.types, types.items, types.count * sizeof(struct vm_string *));
			transition.type_count = types.count;
		}
	}
	wb_vector_release(&types);
	if (error != 0)
		return ENOMEM;

	/* Kept with the @media around it and the layer it is in. */
	transition.media = media;
	transition.layer = state->layer;
	error = wb_vector_push(&state->transitions, &transition);
	if (error != 0)
		return ENOMEM;

	/* Succeeded: the sheet has the rule. */
	return 0;
}

/*
 * Reads the descriptors of an @view-transition block: navigation (enum css_view_transition_navigation) and types (the atoms
 * pushed to types, *has_types nonzero once one reads).  A descriptor that does not read, an !important one and a nested
 * block are passed over, and the last one that reads wins.  Returns 0, or ENOMEM.
 */
static int
parser_transition_parse(
	struct vm_heap *heap,
	const struct css_token *body,
	size_t body_count,
	int *navigation,
	struct wb_vector *types,
	int *has_types)
{
	struct token_range value;
	struct wb_vector made;
	size_t start;
	size_t index;
	size_t colon;
	size_t at;
	int block;
	int is_important;
	int is_word;
	int taken;
	int error;

	/* Nothing is said until a descriptor reads. */
	*navigation = CSS_VIEW_TRANSITION_UNSET;
	*has_types = 0;

	/* Each declaration runs to a semicolon outside blocks, and a {} block (a nested rule's) ends one too. */
	start = 0U;
	while (start < body_count) {
		index = start;
		block = 0;
		while (index < body_count && body[index].type != CSS_TOKEN_SEMICOLON && !block) {
			if (body[index].type == CSS_TOKEN_OPEN_CURLY)
				block = 1;
			if (body[index].type == CSS_TOKEN_FUNCTION || body[index].type == CSS_TOKEN_OPEN_PAREN ||
			    body[index].type == CSS_TOKEN_OPEN_SQUARE || body[index].type == CSS_TOKEN_OPEN_CURLY)
				index = parser_skip_block(body, body_count, index);
			else
				index++;
		}
		at = start;
		while (at < index && body[at].type == CSS_TOKEN_WHITESPACE)
			at++;
		colon = at + 1U;
		while (colon < index && body[colon].type == CSS_TOKEN_WHITESPACE)
			colon++;

		/* The next one starts after the semicolon, or right after a block. */
		start = block ? index : index + 1U;
		if (at >= index || body[at].type != CSS_TOKEN_IDENT || colon >= index || body[colon].type != CSS_TOKEN_COLON)
			continue;

		/* Its value, without the space around it; an empty one and an !important one are not valid. */
		value.tokens = body + colon + 1U;
		value.count = index - colon - 1U;
		value = parser_trim(value);
		if (value.count == 0U)
			continue;
		is_important = parser_descriptor_important(value);
		if (is_important)
			continue;

		/* navigation: auto or none. */
		is_word = css_ident_equal(&body[at], "navigation");
		if (is_word) {
			if (value.count != 1U || value.tokens[0].type != CSS_TOKEN_IDENT)
				continue;
			is_word = css_ident_equal(&value.tokens[0], "auto");
			if (is_word) {
				*navigation = CSS_VIEW_TRANSITION_AUTO;
				continue;
			}
			is_word = css_ident_equal(&value.tokens[0], "none");
			if (is_word)
				*navigation = CSS_VIEW_TRANSITION_NONE;
			continue;
		}

		/* types: none, or names of the types. */
		is_word = css_ident_equal(&body[at], "types");
		if (!is_word)
			continue;
		wb_vector_init(&made, sizeof(struct vm_string *));
		error = parser_transition_types(heap, value, &made, &taken);
		if (error == 0 && taken) {
			wb_vector_clear(types);
			for (at = 0U; error == 0 && at < made.count; at++)
				error = wb_vector_push(types, wb_vector_at(&made, at));
			*has_types = 1;
		}
		wb_vector_release(&made);
		if (error != 0)
			return ENOMEM;
	}

	/* Succeeded: what the block says. */
	return 0;
}

/*
 * Reads types' value: none (no name), or names that are <custom-ident>s but none, default, the CSS-wide keywords and those
 * that start with -ua-.  *valid is 0 when the value does not read.  Returns 0, or ENOMEM.
 */
static int
parser_transition_types(
	struct vm_heap *heap,
	struct token_range value,
	struct wb_vector *types,
	int *valid)
{
	struct vm_string *name;
	size_t index;
	int is_none;
	int word;
	int error;

	/* none alone: no types. */
	*valid = 0;
	is_none = css_ident_equal(&value.tokens[0], "none");
	if (value.count == 1U && value.tokens[0].type == CSS_TOKEN_IDENT && is_none) {
		*valid = 1;
		return 0;
	}

	/* Names separated by spaces. */
	for (index = 0U; index < value.count; index++) {
		if (value.tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		word = parser_transition_word(&value.tokens[index]);
		if (!word)
			return 0;
		name = css_atom_from_units(heap, value.tokens[index].text, value.tokens[index].length);
		if (name == NULL)
			return ENOMEM;
		error = wb_vector_push(types, &name);
		if (error != 0)
			return ENOMEM;
	}

	/* Succeeded: the names. */
	*valid = 1;
	return 0;
}

/* Tells whether a token is a type name of a view transition. */
static int
parser_transition_word(
	const struct css_token *token)
{
	int disallowed;
	int is_none;

	/* An identifier that is no reserved word. */
	disallowed = parser_ident_disallowed_custom(token);
	if (disallowed)
		return 0;
	is_none = css_ident_equal(token, "none");
	if (is_none)
		return 0;

	/* The user agent's own names start with -ua- (only in lowercase). */
	if (token->length >= 4U && token->text[0] == '-' && token->text[1] == 'u' && token->text[2] == 'a' && token->text[3] == '-')
		return 0;

	/* Succeeded: a name a page may give. */
	return 1;
}

/* Finds the name of an @font-palette-values rule in its prelude: one <dashed-ident>, or NULL. */
static const struct css_token *
parser_palette_name(
	const struct css_token *prelude,
	size_t prelude_count)
{
	const struct css_token *name;
	size_t index;

	/* One identifier besides the space. */
	name = NULL;
	for (index = 0U; index < prelude_count; index++) {
		if (prelude[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (name != NULL || prelude[index].type != CSS_TOKEN_IDENT)
			return NULL;
		name = &prelude[index];
	}
	if (name == NULL || name->length < 2U || name->text[0] != '-' || name->text[1] != '-')
		return NULL;

	/* Succeeded: the name. */
	return name;
}

/*
 * Parses an @font-palette-values rule's prelude and body into *rule.  A descriptor that does not read is dropped, the last
 * one that reads wins, and a nested rule is passed over.
 */
static int
parser_palette_parse(
	struct vm_heap *heap,
	struct wb_arena *arena,
	const struct css_token *name_tokens,
	size_t name_count,
	const struct css_token *body,
	size_t body_count,
	struct css_palette_rule *rule,
	int *valid)
{
	const struct css_token *name;
	struct css_palette_color *colors;
	struct vm_string **families;
	struct token_range value;
	size_t family_count;
	size_t color_count;
	size_t start;
	size_t index;
	size_t colon;
	size_t at;
	uint32_t number;
	int block;
	int is_important;
	int is_word;
	int taken;
	int error;

	/* Nothing of the rule until its name reads. */
	*valid = 0;
	memset(rule, 0, sizeof(*rule));
	name = parser_palette_name(name_tokens, name_count);
	if (name == NULL)
		return 0;
	rule->name = css_atom_from_units(heap, name->text, name->length);
	if (rule->name == NULL)
		return ENOMEM;

	/* Each declaration runs to a semicolon outside blocks, and a {} block (a nested rule's) ends one too. */
	start = 0U;
	while (start < body_count) {
		index = start;
		block = 0;
		while (index < body_count && body[index].type != CSS_TOKEN_SEMICOLON && !block) {
			if (body[index].type == CSS_TOKEN_OPEN_CURLY)
				block = 1;
			if (body[index].type == CSS_TOKEN_FUNCTION || body[index].type == CSS_TOKEN_OPEN_PAREN ||
			    body[index].type == CSS_TOKEN_OPEN_SQUARE || body[index].type == CSS_TOKEN_OPEN_CURLY)
				index = parser_skip_block(body, body_count, index);
			else
				index++;
		}
		at = start;
		while (at < index && body[at].type == CSS_TOKEN_WHITESPACE)
			at++;
		colon = at + 1U;
		while (colon < index && body[colon].type == CSS_TOKEN_WHITESPACE)
			colon++;

		/* The next one starts after the semicolon, or right after a block. */
		start = block ? index : index + 1U;
		if (at >= index || body[at].type != CSS_TOKEN_IDENT || colon >= index || body[colon].type != CSS_TOKEN_COLON)
			continue;

		/* Its value, without the space around it; an empty one and an !important one are not valid. */
		value.tokens = body + colon + 1U;
		value.count = index - colon - 1U;
		value = parser_trim(value);
		if (value.count == 0U)
			continue;
		is_important = parser_descriptor_important(value);
		if (is_important)
			continue;

		/* font-family: the families whose palettes the rule makes. */
		is_word = css_ident_equal(&body[at], "font-family");
		if (is_word) {
			error = parser_palette_families(heap, arena, value, &families, &family_count, &taken);
			if (error != 0)
				return error;
			if (taken) {
				rule->families = families;
				rule->family_count = family_count;
			}
			continue;
		}

		/* base-palette: light, dark or the number of a palette. */
		is_word = css_ident_equal(&body[at], "base-palette");
		if (is_word) {
			if (value.count != 1U)
				continue;
			is_word = css_ident_equal(&value.tokens[0], "light");
			if (value.tokens[0].type == CSS_TOKEN_IDENT && is_word) {
				rule->base = CSS_FONT_PALETTE_LIGHT;
				continue;
			}
			is_word = css_ident_equal(&value.tokens[0], "dark");
			if (value.tokens[0].type == CSS_TOKEN_IDENT && is_word) {
				rule->base = CSS_FONT_PALETTE_DARK;
				continue;
			}
			taken = parser_palette_number(&value.tokens[0], &number);
			if (taken) {
				rule->base = CSS_FONT_PALETTE_NAMED;
				rule->base_index = number;
			}
			continue;
		}

		/* override-colors: the colours that take the place of entries. */
		is_word = css_ident_equal(&body[at], "override-colors");
		if (is_word) {
			error = parser_palette_colors(arena, value, &colors, &color_count, &taken);
			if (error != 0)
				return error;
			if (taken) {
				rule->colors = colors;
				rule->color_count = color_count;
			}
		}
	}

	/* Succeeded: the rule. */
	*valid = 1;
	return 0;
}

/*
 * Reads font-family's value: names separated by commas, each a string or identifiers joined by spaces that are no reserved
 * word.  *valid is 0 when any name does not read.
 */
static int
parser_palette_families(
	struct vm_heap *heap,
	struct wb_arena *arena,
	struct token_range value,
	struct vm_string ***families,
	size_t *family_count,
	int *valid)
{
	struct vm_string **made;
	struct wb_units joined;
	struct token_range part;
	uint16_t space;
	size_t start;
	size_t end;
	size_t index;
	size_t count;
	size_t idents;
	int reserved;
	int error;

	/* A list as long as the commas allow. */
	*valid = 0;
	made = wb_arena_alloc(arena, (value.count + 1U) * sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Each name between the commas. */
	space = ' ';
	count = 0U;
	for (start = 0U; start <= value.count; start = end + 1U) {
		end = parser_palette_comma(value, start);
		part.tokens = value.tokens + start;
		part.count = end - start;
		part = parser_trim(part);
		if (part.count == 0U)
			return 0;

		/* A string names itself. */
		if (part.count == 1U && part.tokens[0].type == CSS_TOKEN_STRING) {
			made[count] = css_atom_from_units(heap, part.tokens[0].text, part.tokens[0].length);
			if (made[count] == NULL)
				return ENOMEM;
			count++;
			continue;
		}

		/* Identifiers joined by a space, which none of the reserved words may be. */
		wb_units_init(&joined);
		idents = 0U;
		error = 0;
		for (index = 0U; index < part.count && error == 0; index++) {
			if (part.tokens[index].type == CSS_TOKEN_WHITESPACE)
				continue;
			if (part.tokens[index].type != CSS_TOKEN_IDENT) {
				wb_units_release(&joined);
				return 0;
			}
			if (idents != 0U)
				error = wb_units_append(&joined, &space, 1U);
			if (error == 0)
				error = wb_units_append(&joined, part.tokens[index].text, part.tokens[index].length);
			idents++;
		}
		if (error != 0) {
			wb_units_release(&joined);
			return error;
		}
		reserved = css_palette_name_reserved(joined.data, joined.length);
		if (reserved) {
			wb_units_release(&joined);
			return 0;
		}
		made[count] = css_atom_from_units(heap, joined.data, joined.length);
		wb_units_release(&joined);
		if (made[count] == NULL)
			return ENOMEM;
		count++;
	}

	/* Succeeded: the names. */
	*families = made;
	*family_count = count;
	*valid = 1;
	return 0;
}

/*
 * Reads override-colors' value: entries separated by commas, each the number of a palette entry and an absolute colour.
 * *valid is 0 when any entry does not read.
 */
static int
parser_palette_colors(
	struct wb_arena *arena,
	struct token_range value,
	struct css_palette_color **colors,
	size_t *color_count,
	int *valid)
{
	struct css_palette_color *made;
	struct token_range part;
	struct token_range color;
	size_t start;
	size_t end;
	size_t count;
	uint32_t entry;
	uint32_t word;
	int taken;
	int error;

	/* A list as long as the commas allow. */
	*valid = 0;
	made = wb_arena_alloc(arena, (value.count + 1U) * sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Each entry between the commas. */
	count = 0U;
	for (start = 0U; start <= value.count; start = end + 1U) {
		end = parser_palette_comma(value, start);
		part.tokens = value.tokens + start;
		part.count = end - start;
		part = parser_trim(part);
		if (part.count < 2U || part.tokens[1].type != CSS_TOKEN_WHITESPACE)
			return 0;
		taken = parser_palette_number(&part.tokens[0], &entry);
		if (!taken)
			return 0;

		/* The colour after the number, which may not depend on where it is used. */
		color.tokens = part.tokens + 1;
		color.count = part.count - 1U;
		color = parser_trim(color);
		taken = parser_palette_absolute(color);
		if (!taken)
			return 0;
		error = css_parse_color(color.tokens, color.count, &word);
		if (error == ENOMEM)
			return error;
		if (error != 0)
			return 0;
		made[count].entry = entry;
		made[count].color = word;
		made[count].start = color.tokens[0].source_start;
		made[count].end = color.tokens[color.count - 1U].source_end;
		count++;
	}

	/* Succeeded: the entries. */
	*colors = made;
	*color_count = count;
	*valid = 1;
	return 0;
}

/* Reads a palette's or an entry's number: an integer of 0 or more, held to 2147483647. */
static int
parser_palette_number(
	const struct css_token *token,
	uint32_t *number)
{
	if (token->type != CSS_TOKEN_NUMBER || !token->integer || token->number < 0.0)
		return 0;
	if (token->number > 2147483647.0)
		*number = 2147483647U;
	else
		*number = (uint32_t)token->number;

	/* Succeeded: the number. */
	return 1;
}

/* Tells whether a colour's tokens name no colour that depends on where it is used, at any depth. */
static int
parser_palette_absolute(
	struct token_range value)
{
	uint32_t system;
	size_t index;
	int current;
	int error;
	int function;

	/* Each identifier and function, the nested ones among them. */
	for (index = 0U; index < value.count; index++) {
		if (value.tokens[index].type == CSS_TOKEN_IDENT) {
			current = css_ident_equal(&value.tokens[index], "currentcolor");
			if (current)
				return 0;
			error = css_system_color(&value.tokens[index], 0, &system);
			if (error == 0)
				return 0;
		} else if (value.tokens[index].type == CSS_TOKEN_FUNCTION) {
			function = css_ident_equal(&value.tokens[index], "light-dark") || css_ident_equal(&value.tokens[index], "var") ||
			    css_ident_equal(&value.tokens[index], "env") || css_ident_equal(&value.tokens[index], "attr");
			if (function)
				return 0;
		}
	}

	/* The colour is the same everywhere. */
	return 1;
}

/* Finds the next comma outside blocks at or after start, or the end. */
static size_t
parser_palette_comma(
	struct token_range value,
	size_t start)
{
	size_t index;

	index = start;
	while (index < value.count && value.tokens[index].type != CSS_TOKEN_COMMA) {
		if (value.tokens[index].type == CSS_TOKEN_FUNCTION || value.tokens[index].type == CSS_TOKEN_OPEN_PAREN ||
		    value.tokens[index].type == CSS_TOKEN_OPEN_SQUARE || value.tokens[index].type == CSS_TOKEN_OPEN_CURLY)
			index = parser_skip_block(value.tokens, value.count, index);
		else
			index++;
	}

	/* Succeeded: the comma's place, or the end. */
	return index;
}

/*
 * Reads an @font-palette-values rule from its prelude and body text into *rule, whose names are atoms of heap and whose
 * lists are in arena.  *valid is 0 when the name is not one <dashed-ident>.  Returns 0, or ENOMEM.
 */
int
css_palette_rule_parse(
	struct vm_heap *heap,
	struct wb_arena *arena,
	const uint16_t *prelude,
	size_t prelude_length,
	const uint16_t *body,
	size_t body_length,
	struct css_palette_rule *rule,
	int *valid)
{
	struct css_token *pre_tokens;
	struct css_token *body_tokens;
	size_t pre_count;
	size_t body_count;
	int error;

	/* The two texts as tokens, without their ends. */
	*valid = 0;
	memset(rule, 0, sizeof(*rule));
	pre_tokens = NULL;
	body_tokens = NULL;
	pre_count = 0U;
	body_count = 0U;
	error = css_tokenize(arena, prelude, prelude_length, &pre_tokens, &pre_count);
	if (error == 0)
		error = css_tokenize(arena, body, body_length, &body_tokens, &body_count);
	if (error != 0)
		return error == ENOMEM ? ENOMEM : 0;
	if (pre_count > 0U && pre_tokens[pre_count - 1U].type == CSS_TOKEN_EOF)
		pre_count--;
	if (body_count > 0U && body_tokens[body_count - 1U].type == CSS_TOKEN_EOF)
		body_count--;

	/* The rule. */
	error = parser_palette_parse(heap, arena, pre_tokens, pre_count, body_tokens, body_count, rule, valid);
	if (error != 0)
		return error;

	/* Succeeded: *valid says whether there is one. */
	return 0;
}

/*
 * Reads an @view-transition rule from its prelude and body text for the CSSOM: its navigation, and the atoms of its types
 * (heap's), pushed to types.  *valid is 0 when the rule has a prelude; a bad descriptor is only dropped.
 * Returns 0, or ENOMEM.
 */
int
css_view_transition_rule_parse(
	struct vm_heap *heap,
	const uint16_t *prelude,
	size_t prelude_length,
	const uint16_t *body,
	size_t body_length,
	int *navigation,
	struct wb_vector *types,
	int *has_types,
	int *valid)
{
	struct wb_arena arena;
	struct css_token *pre_tokens;
	struct css_token *body_tokens;
	struct token_range names;
	size_t pre_count;
	size_t body_count;
	int error;

	/* The two texts as tokens, without their ends. */
	*navigation = CSS_VIEW_TRANSITION_UNSET;
	*has_types = 0;
	*valid = 0;
	wb_arena_init(&arena, 1024U);
	pre_tokens = NULL;
	body_tokens = NULL;
	pre_count = 0U;
	body_count = 0U;
	error = css_tokenize(&arena, prelude, prelude_length, &pre_tokens, &pre_count);
	if (error == 0)
		error = css_tokenize(&arena, body, body_length, &body_tokens, &body_count);
	if (error == 0) {
		if (pre_count > 0U && pre_tokens[pre_count - 1U].type == CSS_TOKEN_EOF)
			pre_count--;
		if (body_count > 0U && body_tokens[body_count - 1U].type == CSS_TOKEN_EOF)
			body_count--;

		/* The rule has no prelude; its descriptors. */
		names.tokens = pre_tokens;
		names.count = pre_count;
		names = parser_trim(names);
		if (names.count == 0U) {
			*valid = 1;
			error = parser_transition_parse(heap, body_tokens, body_count, navigation, types, has_types);
		}
	}
	wb_arena_release(&arena);
	if (error != 0)
		return error == ENOMEM ? ENOMEM : 0;

	/* Succeeded: *valid says whether there is one. */
	return 0;
}

/*
 * Tells whether a whole "@font-palette-values <name> { ... }" rule text makes a rule, for the CSSOM rule model: its name
 * reads and it has a block (a bad descriptor is only dropped).  Returns 0, or ENOMEM.
 */
int
css_palette_text_valid(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length,
	int *valid_out)
{
	const struct css_token *name;
	struct wb_arena arena;
	struct css_token *tokens;
	size_t count;
	size_t index;
	size_t block_open;
	int is_palette;
	int error;

	/* The rule's text as tokens. */
	(void)heap;
	*valid_out = 0;
	wb_arena_init(&arena, 1024U);
	tokens = NULL;
	count = 0U;
	error = css_tokenize(&arena, units, length, &tokens, &count);
	if (error == 0) {
		if (count > 0U && tokens[count - 1U].type == CSS_TOKEN_EOF)
			count--;
		index = 0U;
		while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		is_palette = 0;
		if (index < count && tokens[index].type == CSS_TOKEN_AT_KEYWORD)
			is_palette = css_ident_equal(&tokens[index], "font-palette-values");

		/* The name before the block that opens. */
		if (is_palette) {
			block_open = index + 1U;
			while (block_open < count && tokens[block_open].type != CSS_TOKEN_OPEN_CURLY &&
			    tokens[block_open].type != CSS_TOKEN_SEMICOLON)
				block_open++;
			if (block_open < count && tokens[block_open].type == CSS_TOKEN_OPEN_CURLY) {
				name = parser_palette_name(tokens + index + 1U, block_open - index - 1U);
				if (name != NULL)
					*valid_out = 1;
			}
		}
	}
	wb_arena_release(&arena);

	/* Succeeded unless memory ran out. */
	return error == ENOMEM ? ENOMEM : 0;
}
