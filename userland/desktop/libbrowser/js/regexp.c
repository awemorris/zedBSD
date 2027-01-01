/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The regular expression engine (ws074-p027).
 *
 * A pattern is parsed (ECMAScript's grammar, with Annex B's for a pattern
 * without the u flag: literal braces and brackets, legacy octal escapes,
 * identity escapes, \c without a letter, quantified lookaheads) into a tree
 * of nodes, which is compiled into a program of 32-bit words.  The matcher
 * runs the program with backtracking over an explicit stack, never the C
 * stack: a choice point saves where to go on failing, and every change to
 * a capture or a loop's counter is logged on the same stack so that
 * failing back past it puts the old value back.  A lookaround runs its body
 * above a barrier on the stack and cuts the body's choice points when it
 * succeeds (lookarounds are atomic); a lookbehind's body is compiled to
 * match backwards.  A loop whose body always consumes and holds no capture
 * is a plain choice; another keeps a counter, the position its iteration
 * started at (an iteration that matched nothing fails once the minimum is
 * reached) and resets the captures inside at each iteration.
 *
 * Case-insensitive matching compares Canonicalize: the one-unit uppercase
 * of a character without the u flag (never from beyond ASCII into it), and
 * a simple case folding from the simple mappings with it.
 *
 * A group with modifiers ((?ims-ims:...)) turns i, m and s on or off for
 * its body: every node keeps the flags in force where it was parsed, the
 * parser builds classes by them, and the compiler picks instructions by
 * them (an instruction that would otherwise ask the program's flags carries
 * REGEXP_OP_FOLD or REGEXP_OP_MULTILINE).
 *
 * Groups in different alternatives of a disjunction may share a name (at
 * most one of them takes part in a match); a reference to such a name is
 * a sequence of references to each of them, of which all but the one that
 * took part match nothing.
 *
 * The v flag reads the pattern as u does, with a class that nests and
 * combines: a class is built as a set of code points (a union, an
 * intersection or a subtraction of its operands, the complement for [^
 * and for \D, \S, \W and \P), and under i every set holds the canonical form
 * of its members too, so that a match looks for the input's canonical
 * character in the set.  A \q{...} makes strings of code points a set
 * holds beside its characters; a class with strings becomes a node that
 * tries its strings longest first, then its characters, then the empty
 * string, leaving the shorter ways as choice points.  Under v a lone
 * \p{name} may also name a property of strings (RGI_Emoji and the kinds of
 * emoji sequence), whose strings come from the same generated table and
 * join the set like a \q's.
 *
 * Under the u and v flags \p{...} and \P{...} take a binary property, a
 * General_Category value, or Script and Script_Extensions with a value; the
 * ranges of each come from a generated table (unicode-props-table.c) and are
 * copied into the class of the escape.
 */

#include "js/internal.h"
#include "js/regexp.h"
#include "js/unicode-props.h"
#include "base/base.h"
#include "base/unicode.h"
#include "base/thread.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* An unbounded quantifier's maximum. */
#define REGEXP_INFINITY		UINT32_MAX

/*
 * How much of the C stack the nesting of groups, lookarounds and classes of
 * one pattern may use, from where its parse starts.  A literal is checked
 * inside the parse of a script, so it is part of what the script's parse and
 * the nested natives leave of the stack (WB_SCRIPT_STACK_64 and _32).
 */
#define REGEXP_STACK_MOST_64	((size_t)1024U * 1024U)
#define REGEXP_STACK_MOST_32	((size_t)256U * 1024U)

/* The most steps one match may take, and the most entries its stack may hold, before it gives up. */
#define REGEXP_STEPS_MAX	((uint64_t)400000000)
#define REGEXP_STACK_MAX	((size_t)1 << 25)

/* How many steps the matcher takes between two calls of the input's poll (the mask of a power of two). */
#define REGEXP_POLL_MASK	((uint64_t)0xFFFF)

/* What a match keeps on the C stack before it asks for memory: slot and counter words, stack entries and string set candidates. */
#define REGEXP_INLINE_WORDS	32U
#define REGEXP_INLINE_FRAMES	64U
#define REGEXP_INLINE_CANDIDATES	16U

/* How many instructions the search for a match's first characters looks at before it gives up. */
#define REGEXP_FIRST_VISITS	32U

/* The largest code point. */
#define REGEXP_CODE_POINT_MAX	0x10FFFFU

/*
 * The kinds of node of a parsed pattern.
 */
enum regexp_node_kind {
	REGEXP_NODE_EMPTY,
	REGEXP_NODE_CHAR,
	REGEXP_NODE_ANY,
	REGEXP_NODE_CLASS,
	REGEXP_NODE_SEQUENCE,
	REGEXP_NODE_ALTERNATION,
	REGEXP_NODE_GROUP,
	REGEXP_NODE_BACKREF,
	REGEXP_NODE_NAMED_BACKREF,
	REGEXP_NODE_LINE_START,
	REGEXP_NODE_LINE_END,
	REGEXP_NODE_WORD_BOUNDARY,
	REGEXP_NODE_NOT_WORD_BOUNDARY,
	REGEXP_NODE_LOOK,
	REGEXP_NODE_REPEAT,
	REGEXP_NODE_STRING_SET
};

/* The kinds of lookaround (a LOOK node's value). */
#define REGEXP_LOOK_AHEAD	0U
#define REGEXP_LOOK_NOT_AHEAD	1U
#define REGEXP_LOOK_BEHIND	2U
#define REGEXP_LOOK_NOT_BEHIND	3U

/*
 * One node of a parsed pattern, in the parser's vector (nodes refer to
 * each other by index, since the vector moves as it grows): its first
 * child and next sibling (-1 for none), its value (the character, the
 * class, the capture or the lookaround's kind), a repetition's bounds and
 * greediness with the captures its body holds, a named reference's name
 * in the parser's name units, and the flags in force where it is (the
 * pattern's, changed by the modifiers of the groups around it).
 */
struct regexp_node {
	int kind;
	unsigned flags;
	int32_t first;
	int32_t next;
	uint32_t value;
	uint32_t min;
	uint32_t max;
	int greedy;
	uint32_t capture_first;
	uint32_t capture_end;
	uint32_t name_offset;
	uint32_t name_length;
};

/* A range of code points in a class, inclusive. */
struct regexp_range {
	uint32_t first;
	uint32_t last;
};

/*
 * A character class: its sorted, merged ranges in the range table, whether
 * it is negated, and (filled in when the program is made) whether it
 * matches each code unit below 256, a bit each, as the program's case
 * rule asks.
 */
struct regexp_class {
	uint32_t range_first;
	uint32_t range_count;
	int negated;
	uint8_t narrow[32];
};

/* What a v class's contents are joined by (and what a set operation does): none yet, a union, an intersection or a subtraction. */
enum regexp_set_operation {
	REGEXP_SET_NONE,
	REGEXP_SET_UNION,
	REGEXP_SET_INTERSECT,
	REGEXP_SET_SUBTRACT
};

/*
 * A string of code points in a v class (\q{...}): where its code points
 * start in the string points, and how many there are.
 */
struct regexp_string {
	uint32_t offset;
	uint32_t length;
};

/*
 * The strings of a v class in a program: the class of its one-character
 * members, the slice of the strings in the program's table (those of two or
 * more code points, sorted by their code points), the longest of them in code
 * points, and whether the empty string is a member.
 */
struct regexp_string_set {
	uint32_t class_index;
	uint32_t string_first;
	uint32_t string_count;
	uint32_t max_length;
	uint32_t back_first;
	int has_empty;
};

/* How many properties of strings are cached for a pattern (the ones with a lower index than this). */
#define REGEXP_STRING_CACHE_MAX 16U

/*
 * What a property of strings made once in a pattern is: its sorted ranges and strings
 * (in the parser's cache tables) and whether they were made with their canonical forms
 * (under i), and, once a set of exactly those strings has been made a
 * node of, that set's slice of the program's string table with its longest string and its
 * place in the index by last code point, which another set of the same strings shares.
 */
struct regexp_string_cache {
	int made;
	int fold;
	uint32_t range_first;
	uint32_t range_count;
	uint32_t string_first;
	uint32_t string_count;
	int has_slice;
	uint32_t slice_first;
	uint32_t slice_count;
	uint32_t max_length;
	uint32_t back_first;
};

/* A string of a set by its last code point (sorted, for finding the strings that end with a code point). */
struct regexp_back_key {
	uint32_t key;
	uint32_t index;
};

/*
 * A set that the v flag's class syntax builds up: its sorted, merged ranges
 * and its strings (of no or of two or more code points, sorted by their code
 * points and without a repeat; the points they refer to are the parser's), which
 * a union, an intersection, a subtraction and a complement of two sets work on, and
 * whether the class's text could stand for a string (which the syntax asks and
 * the members do not tell).
 */
struct regexp_charset {
	struct wb_vector ranges;
	struct wb_vector strings;
	const struct wb_vector *points;
	int may_contain_strings;
};

/*
 * A named capture: its number, its name in the name units, and whether it
 * is in an earlier alternative of a disjunction still being parsed (a
 * group there cannot take part in a match with the one being parsed, so
 * may share its name).
 */
struct regexp_name {
	uint32_t capture;
	uint32_t offset;
	uint32_t length;
	int hidden;
};

/*
 * The instructions of a program.  The matching ones and BACKREF may carry
 * REGEXP_OP_BACKWARD (inside a lookbehind), which reads the character
 * before the position and moves it back.  BACKREF, STRING_SET and the word
 * boundaries carry REGEXP_OP_FOLD where case does not matter, and
 * LINE_START and LINE_END carry REGEXP_OP_MULTILINE where they see lines.
 */
enum regexp_op {
	REGEXP_OP_CHAR,			/* c */
	REGEXP_OP_CHAR_FOLD,		/* canonical c */
	REGEXP_OP_ANY,			/* - (not a line terminator) */
	REGEXP_OP_ANY_ALL,		/* - */
	REGEXP_OP_CLASS,		/* class */
	REGEXP_OP_CLASS_FOLD,		/* class */
	REGEXP_OP_LINE_START,		/* - */
	REGEXP_OP_LINE_END,		/* - */
	REGEXP_OP_WORD_BOUNDARY,	/* - */
	REGEXP_OP_NOT_WORD_BOUNDARY,	/* - */
	REGEXP_OP_SPLIT,		/* go on at, on failure at */
	REGEXP_OP_JUMP,			/* at */
	REGEXP_OP_SAVE,			/* slot */
	REGEXP_OP_BACKREF,		/* capture */
	REGEXP_OP_LOOK,			/* kind, end */
	REGEXP_OP_LOOK_END,		/* - */
	REGEXP_OP_REPEAT_INIT,		/* counter */
	REGEXP_OP_REPEAT,		/* counter, min, max, greedy, exit */
	REGEXP_OP_REPEAT_ENTER,		/* counter, first slot, end slot */
	REGEXP_OP_REPEAT_NEXT,		/* counter, min, head */
	REGEXP_OP_MATCH,		/* - */
	REGEXP_OP_STRING_SET,		/* string set */
	REGEXP_OP_STAR,			/* character instruction, its operand (0 for none) */
	REGEXP_OP_STAR_LAZY		/* character instruction, its operand (0 for none) */
};

/* The direction bit of an instruction, and the mask of its operation. */
#define REGEXP_OP_BACKWARD	0x100U
#define REGEXP_OP_FOLD		0x200U
#define REGEXP_OP_MULTILINE	0x400U
#define REGEXP_OP_MASK		0xFFU

/*
 * A compiled pattern: its flags, its code, its classes and their ranges,
 * how many captures it has (the whole match is capture 0) and loops with
 * counters, its capture names, and the code unit every match starts with
 * (-1 when there is none to look for).  When every match must start with
 * one of a few characters, first_known says so, first_set holds the code
 * units below 256 that can start a match (a bit each), and first_wide says
 * whether one of 256 or more can.  required_unit is a code unit every match
 * contains (-1 when there is none), looked for before any attempt.
 * anchored says every match starts at the input's start (the program
 * starts with a ^ without m), so only one position is tried.
 */
struct js_regexp_program {
	unsigned flags;
	uint32_t *code;
	size_t code_length;
	struct regexp_class *classes;
	size_t class_count;
	struct regexp_range *ranges;
	size_t range_count;
	uint32_t capture_count;
	uint32_t counter_count;
	struct regexp_name *names;
	size_t name_count;
	uint16_t *name_units;
	int32_t first_unit;
	struct regexp_string_set *string_sets;
	size_t string_set_count;
	struct regexp_string *strings;
	size_t string_count;
	uint32_t *string_points;
	uint32_t *string_back;
	size_t string_back_count;
	size_t bytes;
	size_t candidate_max;
	int first_known;
	int first_wide;
	uint8_t first_set[32];
	int32_t required_unit;
	int anchored;
};

/*
 * The parser of a pattern: the pattern and where it has got to, the flags
 * (unicode says whether the pattern is read as code points, as under u or v,
 * and sets whether it has the v flag's class syntax), whether the
 * pattern has a named group (Annex B's \k), the number of captures a
 * pre-scan counted and the number opened so far, where the C stack was when the parse started,
 * the nodes, classes, ranges and names made so far, and the message of a
 * syntax error.
 */
struct regexp_parser {
	const uint16_t *pattern;
	size_t length;
	size_t position;
	unsigned flags;
	int unicode;
	int sets;
	int named;
	uint32_t capture_total;
	uint32_t capture_count;
	const void *stack_start;
	struct wb_vector nodes;
	struct wb_vector classes;
	struct wb_vector ranges;
	struct wb_vector names;
	struct wb_vector string_sets;
	struct wb_vector strings;
	struct wb_vector string_points;
	struct wb_vector string_back;
	struct wb_vector cache_ranges;
	struct wb_vector cache_strings;
	struct regexp_string_cache string_cache[REGEXP_STRING_CACHE_MAX];
	struct wb_units name_units;
	const char *message;
};

/* The compiler of the parsed nodes: the parser, the code and the loops with counters so far. */
struct regexp_compiler {
	const struct regexp_parser *parser;
	struct wb_vector code;
	uint32_t counters;
};

/* A way a string set can match at the position: how many code points and code units it takes. */
struct regexp_candidate {
	uint32_t length;
	size_t units;
};

/* The kinds of entry on the matcher's stack. */
enum regexp_frame_kind {
	REGEXP_FRAME_CHOICE,
	REGEXP_FRAME_SLOT,
	REGEXP_FRAME_COUNTER,
	REGEXP_FRAME_START,
	REGEXP_FRAME_BARRIER,
	REGEXP_FRAME_STAR,
	REGEXP_FRAME_STAR_LAZY
};

/*
 * One entry on the matcher's stack: a choice point (where to go on and at
 * which position), an old value of a capture slot, a counter or a loop's
 * start (which one, and the value), or a lookaround's barrier (the kind,
 * where to go on after it and the position it started at).
 */
struct regexp_frame {
	uint32_t kind;
	uint32_t index;
	uint32_t extra;
	size_t value;
};

/*
 * The state of one match: the program and the input, the capture slots
 * (two per capture), the loops' counters and start positions, the stack
 * (which starts in the C array stack_inline points to and moves to memory
 * when it outgrows it), where the program is and the position in the input,
 * and the steps taken.
 */
struct regexp_matcher {
	const struct js_regexp_program *program;
	const struct js_regexp_input *input;
	size_t *slots;
	size_t *counters;
	size_t *starts;
	struct regexp_frame *stack;
	struct regexp_frame *stack_inline;
	struct regexp_candidate *candidates;
	size_t depth;
	size_t capacity;
	uint32_t pc;
	size_t position;
	uint64_t steps;
	uint64_t poll_at;
};

/* What one step of the matcher came to. */
enum regexp_outcome {
	REGEXP_GO,
	REGEXP_FAIL,
	REGEXP_MATCHED
};

static void regexp_prescan(struct regexp_parser *parser);
static int regexp_is_deep(const struct regexp_parser *parser);
static int regexp_fail(struct regexp_parser *parser, const char *message);
static int32_t regexp_unit(const struct regexp_parser *parser, size_t offset);
static uint32_t regexp_peek(const struct regexp_parser *parser, size_t *size);
static int regexp_node_new(struct regexp_parser *parser, int kind, int32_t *index);
static struct regexp_node *regexp_node(const struct regexp_parser *parser, int32_t index);
static int regexp_parse_disjunction(struct regexp_parser *parser, int32_t *result);
static void regexp_hide_names(struct regexp_parser *parser, size_t first, int hidden);
static int regexp_parse_alternative(struct regexp_parser *parser, int32_t *result);
static int regexp_parse_term(struct regexp_parser *parser, int32_t *result);
static int regexp_parse_quantifier(struct regexp_parser *parser, int32_t atom, uint32_t capture_first, int32_t *result);
static int regexp_parse_braces(struct regexp_parser *parser, uint32_t *min, uint32_t *max, int *valid);
static int regexp_parse_atom(struct regexp_parser *parser, int32_t *result);
static int regexp_parse_group(struct regexp_parser *parser, int32_t *result);
static int regexp_parse_look(struct regexp_parser *parser, uint32_t kind, int32_t *result);
static int regexp_parse_atom_escape(struct regexp_parser *parser, int32_t *result);
static int regexp_parse_group_name(struct regexp_parser *parser, uint32_t *offset, uint32_t *length);
static int regexp_parse_character_escape(struct regexp_parser *parser, int in_class, uint32_t *code_point);
static int regexp_parse_unicode_escape(struct regexp_parser *parser, uint32_t *code_point, int *valid);
static int regexp_parse_hex(struct regexp_parser *parser, unsigned digits, uint32_t *value);
static uint32_t regexp_parse_legacy_octal(struct regexp_parser *parser);
static int regexp_parse_class(struct regexp_parser *parser, int32_t *result);
static int regexp_parse_class_atom(struct regexp_parser *parser, uint32_t *code_point, int *set);
static int regexp_char_node(struct regexp_parser *parser, uint32_t code_point, int32_t *result);
static int regexp_set_node(struct regexp_parser *parser, int letter, int32_t *result);
static int regexp_class_node(struct regexp_parser *parser, uint32_t range_first, int32_t *result);
static int regexp_parse_property(struct regexp_parser *parser, uint32_t *code);
static int regexp_property_node(struct regexp_parser *parser, uint32_t code, int32_t *result);
static int regexp_add_atom_set(struct regexp_parser *parser, uint32_t code, int set);
static int regexp_parse_class_v(struct regexp_parser *parser, int32_t *result);
static int regexp_parse_class_sets(struct regexp_parser *parser, struct regexp_charset *set);
static int regexp_parse_class_contents(struct regexp_parser *parser, struct regexp_charset *set, struct regexp_charset *operand);
static int regexp_parse_class_operand(struct regexp_parser *parser, struct regexp_charset *set, int *single, uint32_t *code_point);
static int regexp_parse_set_character(struct regexp_parser *parser, uint32_t *code_point);
static int regexp_sets_node(struct regexp_parser *parser, int kind, uint32_t code, int32_t *result);
static int regexp_charset_node(struct regexp_parser *parser, const struct regexp_charset *set, int32_t *result);
static int regexp_charset_leaf(struct regexp_parser *parser, struct regexp_charset *set, int kind, uint32_t code);
static int regexp_charset_strings_leaf(struct regexp_parser *parser, struct regexp_charset *set, uint32_t index);
static int regexp_charset_range(struct regexp_parser *parser, struct regexp_charset *set, uint32_t first, uint32_t last);
static void regexp_charset_init(struct regexp_charset *set, const struct wb_vector *points);
static int regexp_parse_class_strings(struct regexp_parser *parser, struct regexp_charset *set);
static int regexp_charset_class(struct regexp_parser *parser, const struct regexp_charset *set, uint32_t *class_index);
static int regexp_charset_combine_ranges(struct regexp_charset *left, const struct regexp_charset *right, int operation);
static int regexp_charset_combine_strings(struct regexp_charset *left, const struct regexp_charset *right, int operation);
static int regexp_charset_add_string(struct regexp_charset *set, uint32_t offset, uint32_t length);
static int regexp_charset_normalize_strings(struct regexp_charset *set);
static int regexp_sort_strings(const uint32_t *points, struct regexp_string *items, size_t count);
static int regexp_string_compare(const uint32_t *points, const struct regexp_string *left, const struct regexp_string *right);
static void regexp_charset_release(struct regexp_charset *set);
static int regexp_charset_add(struct regexp_charset *set, uint32_t first, uint32_t last);
static void regexp_charset_normalize(struct regexp_charset *set);
static int regexp_charset_has(const struct regexp_charset *set, uint32_t code_point);
static int regexp_charset_combine(struct regexp_charset *left, const struct regexp_charset *right, int operation);
static int regexp_charset_complement(struct regexp_charset *set);
static int regexp_charset_fold(struct regexp_charset *set);
static int regexp_charset_fold_table(const struct regexp_charset *set, struct regexp_charset *extra, const struct wb_case_simple *table, size_t count);
static int regexp_is_unicode(unsigned flags);
static int regexp_add_property(struct regexp_parser *parser, uint32_t code);
static int regexp_add_range(struct regexp_parser *parser, uint32_t first, uint32_t last);
static int regexp_add_set(struct regexp_parser *parser, int letter);
static int regexp_finish_class(struct regexp_parser *parser, uint32_t range_first);
static int regexp_fold_class(struct regexp_parser *parser, uint32_t range_first, size_t held, const struct wb_case_simple *table, size_t count);
static size_t regexp_merge_ranges(struct regexp_range *ranges, size_t count);
static int regexp_compare_ranges(const void *left, const void *right);
static int regexp_resolve_names(struct regexp_parser *parser);
static int regexp_emit(struct regexp_compiler *compiler, uint32_t word);
static uint32_t regexp_here(const struct regexp_compiler *compiler);
static void regexp_patch(struct regexp_compiler *compiler, uint32_t at, uint32_t value);
static int regexp_compile_node(struct regexp_compiler *compiler, int32_t index, int backward);
static int regexp_compile_sequence(struct regexp_compiler *compiler, int32_t first, int backward);
static int regexp_compile_alternation(struct regexp_compiler *compiler, int32_t first, int backward);
static int regexp_compile_repeat(struct regexp_compiler *compiler, const struct regexp_node *node, int backward);
static int regexp_can_be_empty(const struct regexp_parser *parser, int32_t index);
static int regexp_is_word_char(const struct js_regexp_program *program, uint32_t code_point, int fold);
static int regexp_is_line_terminator(uint32_t code_point);
static uint32_t regexp_canonicalize(uint32_t code_point, int unicode);
static uint32_t regexp_simple_map(const struct wb_case_simple *table, size_t count, uint32_t code_point);
static int regexp_ranges_has(const struct regexp_range *ranges, size_t count, uint32_t code_point);
static int regexp_class_has(const struct js_regexp_program *program, uint32_t class_index, uint32_t code_point);
static int regexp_class_matches(const struct js_regexp_program *program, uint32_t class_index, uint32_t code_point, int fold);
static int regexp_class_lookup(const struct js_regexp_program *program, uint32_t class_index, uint32_t code_point, int fold);
static void regexp_class_narrow(struct js_regexp_program *program);
static void regexp_class_fill(struct js_regexp_program *program, uint32_t class_index);
static void regexp_narrow_case_make(void *argument);
static uint32_t regexp_canonicalize_slow(uint32_t code_point, int unicode);
static int regexp_takes(const struct js_regexp_program *program, const uint32_t *words, uint32_t code_point);
static size_t regexp_star_scan(const struct js_regexp_program *program, const struct js_regexp_input *input, const uint32_t *words, size_t position, size_t limit);
static int regexp_poll(struct regexp_matcher *matcher);
static uint32_t regexp_input_unit(const struct js_regexp_input *input, size_t index);
static int regexp_read(const struct regexp_matcher *matcher, int backward, uint32_t *code_point, size_t *size);
static int regexp_read_at(const struct js_regexp_program *program, const struct js_regexp_input *input, size_t position, int backward, uint32_t *code_point, size_t *size);
static int regexp_step_strings(struct regexp_matcher *matcher, const uint32_t *words, int *outcome);
static int regexp_string_match(const struct regexp_matcher *matcher, const struct regexp_string *string, int backward, int fold, size_t *units);
static int regexp_push(struct regexp_matcher *matcher, uint32_t kind, uint32_t index, uint32_t extra, size_t value);
static int regexp_set_slot(struct regexp_matcher *matcher, uint32_t slot, size_t value);
static int regexp_step(struct regexp_matcher *matcher, int *outcome);
static int regexp_step_repeat(struct regexp_matcher *matcher, const uint32_t *words, int *outcome);
static int regexp_step_backref(struct regexp_matcher *matcher, const uint32_t *words, int *outcome);
static void regexp_look_end(struct regexp_matcher *matcher, int *outcome);
static int regexp_backtrack(struct regexp_matcher *matcher);
static int regexp_attempt(struct regexp_matcher *matcher, size_t start, int *matched);
static void regexp_first_set(struct js_regexp_program *program);
static void regexp_first_add(struct js_regexp_program *program, const uint32_t *words);
static size_t regexp_first_skip(const struct js_regexp_program *program, const struct js_regexp_input *input, size_t position);
static int32_t regexp_required_unit(const struct regexp_parser *parser, int32_t index);
static size_t regexp_find_unit(const struct js_regexp_input *input, size_t position, uint32_t unit);

/* The operand counts of the instructions, in the order of enum regexp_op. */
static const unsigned regexp_operands[] = {
	1, 1, 0, 0, 1, 1, 0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 1, 5, 3, 3, 0, 1, 2, 2
};

/*
 * The canonical forms of the code units below 256, without u and with u,
 * made once by the first compile.
 */
static uint32_t regexp_narrow_case[256][2];
static struct wb_once regexp_narrow_case_once = WB_ONCE_INIT;

/* The ranges of \d. */
static const struct regexp_range regexp_digits[] = {
	{ 0x30, 0x39 }
};

/* The ranges of \s: WhiteSpace and LineTerminator. */
static const struct regexp_range regexp_spaces[] = {
	{ 0x09, 0x0D },
	{ 0x20, 0x20 },
	{ 0xA0, 0xA0 },
	{ 0x1680, 0x1680 },
	{ 0x2000, 0x200A },
	{ 0x2028, 0x2029 },
	{ 0x202F, 0x202F },
	{ 0x205F, 0x205F },
	{ 0x3000, 0x3000 },
	{ 0xFEFF, 0xFEFF }
};

/* The characters that a simple case folding maps to another though neither has a simple case mapping (sorted). */
static const struct wb_case_simple regexp_case_folding[] = {
	{ 0x1FD3U, 0x0390U },
	{ 0x1FE3U, 0x03B0U },
	{ 0xFB05U, 0xFB06U }
};

/* The number of them. */
#define REGEXP_CASE_FOLDING_COUNT	(sizeof(regexp_case_folding) / sizeof(regexp_case_folding[0]))

/* The ranges of \w (under u and i, ſ and the Kelvin sign too, which fold into it). */
static const struct regexp_range regexp_words[] = {
	{ 0x30, 0x39 },
	{ 0x41, 0x5A },
	{ 0x5F, 0x5F },
	{ 0x61, 0x7A }
};

/*
 * Reads a regular expression's flags; EINVAL for a character that is not
 * a flag, a flag given twice, or u with v.
 */
int
js_regexp_parse_flags(
	const uint16_t *text,
	size_t length,
	unsigned *flags)
{
	size_t index;
	unsigned flag;
	unsigned seen;

	/* Each character names one flag. */
	seen = 0;
	for (index = 0; index < length; index++) {
		/* Which flag the character is. */
		switch (text[index]) {
		case 'd':
			flag = JS_REGEXP_HAS_INDICES;
			break;
		case 'g':
			flag = JS_REGEXP_GLOBAL;
			break;
		case 'i':
			flag = JS_REGEXP_IGNORE_CASE;
			break;
		case 'm':
			flag = JS_REGEXP_MULTILINE;
			break;
		case 's':
			flag = JS_REGEXP_DOT_ALL;
			break;
		case 'u':
			flag = JS_REGEXP_UNICODE;
			break;
		case 'v':
			flag = JS_REGEXP_UNICODE_SETS;
			break;
		case 'y':
			flag = JS_REGEXP_STICKY;
			break;
		default:
			return EINVAL;
		}

		/* A flag may be given once. */
		if ((seen & flag) != 0)
			return EINVAL;
		seen |= flag;
	}

	/* u and v exclude each other. */
	if ((seen & JS_REGEXP_UNICODE) != 0 && (seen & JS_REGEXP_UNICODE_SETS) != 0)
		return EINVAL;

	/* Succeeded: the flags. */
	*flags = seen;
	return 0;
}

/*
 * Compiles a pattern with its flags into a program; EINVAL with a message
 * for a syntax error, ENOMEM when memory ran out.  With no place for the
 * program (NULL) the pattern is only parsed, for its syntax errors; no
 * code, class table or first set is made.
 */
int
js_regexp_compile(
	const uint16_t *pattern,
	size_t length,
	unsigned flags,
	struct js_regexp_program **program,
	const char **message)
{
	struct regexp_parser parser;
	struct regexp_compiler compiler;
	struct js_regexp_program *made;
	int32_t root;
	int32_t required;
	uint32_t *first;
	size_t index;
	int error;

	/* No message until there is an error. */
	*message = NULL;

	/* The canonical forms of the narrow units, which canonicalizing reads from here on. */
	wb_once_run(&regexp_narrow_case_once, regexp_narrow_case_make, NULL);

	/* The parser, and the captures the pattern has (a \N is a reference only when there are that many). */
	memset(&parser, 0, sizeof(parser));
	parser.pattern = pattern;
	parser.length = length;
	parser.flags = flags;
	parser.unicode = regexp_is_unicode(flags);
	if ((flags & JS_REGEXP_UNICODE_SETS) != 0)
		parser.sets = 1;
	parser.capture_count = 1;
	parser.stack_start = PORTABLE_FRAME_ADDRESS();
	wb_vector_init(&parser.nodes, sizeof(struct regexp_node));
	wb_vector_init(&parser.classes, sizeof(struct regexp_class));
	wb_vector_init(&parser.ranges, sizeof(struct regexp_range));
	wb_vector_init(&parser.names, sizeof(struct regexp_name));
	wb_vector_init(&parser.string_sets, sizeof(struct regexp_string_set));
	wb_vector_init(&parser.strings, sizeof(struct regexp_string));
	wb_vector_init(&parser.string_points, sizeof(uint32_t));
	wb_vector_init(&parser.string_back, sizeof(uint32_t));
	wb_vector_init(&parser.cache_ranges, sizeof(struct regexp_range));
	wb_vector_init(&parser.cache_strings, sizeof(struct regexp_string));
	wb_units_init(&parser.name_units);
	regexp_prescan(&parser);

	/* The whole pattern is one disjunction; a ) left over has no group to close. */
	error = regexp_parse_disjunction(&parser, &root);
	if (error == 0 && parser.position < parser.length)
		error = regexp_fail(&parser, "a ')' has no '(' before it");
	if (error == 0)
		error = regexp_resolve_names(&parser);

	/* The program (unless only the syntax is checked): the tree's code, then the end of a match. */
	memset(&compiler, 0, sizeof(compiler));
	compiler.parser = &parser;
	wb_vector_init(&compiler.code, sizeof(uint32_t));
	if (error == 0 && program != NULL)
		error = regexp_compile_node(&compiler, root, 0);
	if (error == 0 && program != NULL)
		error = regexp_emit(&compiler, REGEXP_OP_MATCH);

	/* The program takes the code, classes, ranges and names over. */
	made = NULL;
	if (error == 0 && program != NULL) {
		made = calloc(1, sizeof(*made));
		if (made == NULL)
			error = ENOMEM;
	}

	/* A failure, or a check alone, leaves nothing behind: the parser's and the compiler's state go. */
	if (error != 0 || program == NULL) {
		*message = parser.message;
		wb_vector_release(&compiler.code);
		wb_vector_release(&parser.nodes);
		wb_vector_release(&parser.classes);
		wb_vector_release(&parser.ranges);
		wb_vector_release(&parser.names);
		wb_vector_release(&parser.string_sets);
		wb_vector_release(&parser.strings);
		wb_vector_release(&parser.string_points);
		wb_vector_release(&parser.string_back);
		wb_vector_release(&parser.cache_ranges);
		wb_vector_release(&parser.cache_strings);
		wb_units_release(&parser.name_units);
		return error;
	}

	/* A code unit every match contains, found while the tree is there. */
	required = regexp_required_unit(&parser, root);

	/* Fills the program in; the parser's other state goes. */
	made->flags = flags;
	made->code = compiler.code.items;
	made->code_length = compiler.code.count;
	made->classes = parser.classes.items;
	made->class_count = parser.classes.count;
	made->ranges = parser.ranges.items;
	made->range_count = parser.ranges.count;
	made->capture_count = parser.capture_count;
	made->counter_count = compiler.counters;
	made->names = parser.names.items;
	made->name_count = parser.names.count;
	made->name_units = parser.name_units.data;
	made->string_sets = parser.string_sets.items;
	made->string_set_count = parser.string_sets.count;
	made->strings = parser.strings.items;
	made->string_count = parser.strings.count;
	made->string_points = parser.string_points.items;
	made->string_back = parser.string_back.items;
	made->string_back_count = parser.string_back.count;
	made->bytes = sizeof(*made) +
	    compiler.code.capacity * compiler.code.item_size +
	    parser.classes.capacity * parser.classes.item_size +
	    parser.ranges.capacity * parser.ranges.item_size +
	    parser.names.capacity * parser.names.item_size +
	    parser.name_units.capacity * sizeof(*made->name_units) +
	    parser.string_sets.capacity * parser.string_sets.item_size +
	    parser.strings.capacity * parser.strings.item_size +
	    parser.string_points.capacity * parser.string_points.item_size +
	    parser.string_back.capacity * parser.string_back.item_size;
	wb_vector_release(&parser.cache_ranges);
	wb_vector_release(&parser.cache_strings);
	wb_vector_release(&parser.nodes);

	/* A string set matches in at most one way for each length of its strings, with its one-character members and the empty string. */
	made->candidate_max = 0;
	for (index = 0; index < made->string_set_count; index++) {
		if ((size_t)made->string_sets[index].max_length + 2U > made->candidate_max)
			made->candidate_max = (size_t)made->string_sets[index].max_length + 2U;
	}

	/* A match that must start with one code unit (case-sensitively) is looked for by that unit. */
	made->first_unit = -1;
	first = made->code;
	if (made->code_length >= 2U && first[0] == REGEXP_OP_CHAR && first[1] <= 0xFFFFU) {
		if (!parser.unicode || first[1] < 0xD800U || first[1] > 0xDFFFU)
			made->first_unit = (int32_t)first[1];
	}

	/* Each class's answer for the code units below 256, which the matcher and the first set ask. */
	regexp_class_narrow(made);

	/* Otherwise the characters every match must start with, when the program's start tells. */
	if (made->first_unit < 0)
		regexp_first_set(made);

	/* A unit every match contains is looked for first, unless the match's first unit already is. */
	made->required_unit = -1;
	if (required != made->first_unit)
		made->required_unit = required;

	/* A ^ without m first (past the starts of captures) lets a match start only at the input's start. */
	index = 0;
	while (index + 1U < made->code_length && made->code[index] == REGEXP_OP_SAVE)
		index += 2U;
	made->anchored = index < made->code_length && made->code[index] == REGEXP_OP_LINE_START;

	/* Succeeded: the program. */
	*program = made;
	return 0;
}

/* Frees a program. */
void
js_regexp_free(
	struct js_regexp_program *program)
{
	/* Nothing to free. */
	if (program == NULL)
		return;

	/* Its tables, then itself. */
	free(program->code);
	free(program->classes);
	free(program->ranges);
	free(program->names);
	free(program->name_units);
	free(program->string_sets);
	free(program->strings);
	free(program->string_points);
	free(program->string_back);
	free(program);
}

/* Reports the bytes allocated outside the GC heap for a compiled program. */
size_t
js_regexp_bytes(
	const struct js_regexp_program *program)
{
	/* None for a missing program. */
	if (program == NULL)
		return 0U;
	return program->bytes;
}

/* Reports a program's flags. */
unsigned
js_regexp_flags(
	const struct js_regexp_program *program)
{
	/* The flags it was compiled with. */
	return program->flags;
}

/* Reports how many captures a program has, the whole match (capture 0) included. */
uint32_t
js_regexp_capture_count(
	const struct js_regexp_program *program)
{
	/* The groups and the whole match. */
	return program->capture_count;
}

/* Tells whether a program has named captures. */
int
js_regexp_has_names(
	const struct js_regexp_program *program)
{
	/* Some group has a name. */
	if (program->name_count != 0)
		return 1;

	/* None. */
	return 0;
}

/* Finds a capture's name; 0 when it has none. */
int
js_regexp_capture_name(
	const struct js_regexp_program *program,
	uint32_t capture,
	const uint16_t **name,
	size_t *length)
{
	size_t index;

	/* The names are few; each is looked at. */
	for (index = 0; index < program->name_count; index++) {
		if (program->names[index].capture != capture)
			continue;
		*name = &program->name_units[program->names[index].offset];
		*length = program->names[index].length;
		return 1;
	}

	/* The capture has no name. */
	return 0;
}

/*
 * Matches a program against an input from a position: at that position
 * only when the program is sticky, otherwise at the first position from
 * there where it matches.  The captures (two positions each, starts and
 * ends, JS_REGEXP_UNSET for a capture that did not take part) are stored
 * when it matched.  E2BIG when the match went on too long, ENOMEM when
 * memory ran out, and the status of the input's poll when it said to stop.
 */
int
js_regexp_match(
	const struct js_regexp_program *program,
	const struct js_regexp_input *input,
	size_t start,
	size_t *captures,
	int *matched)
{
	struct regexp_matcher matcher;
	size_t local_words[REGEXP_INLINE_WORDS];
	struct regexp_frame local_frames[REGEXP_INLINE_FRAMES];
	struct regexp_candidate local_candidates[REGEXP_INLINE_CANDIDATES];
	size_t *words;
	size_t position;
	size_t required_at;
	size_t slot_count;
	size_t counter_count;
	uint32_t unit;
	uint32_t next;
	int once;
	int unicode;
	int found;
	int error;

	/* A loop's start is kept in 32 bits on the stack (a string is far shorter). */
#if SIZE_MAX > UINT32_MAX
	if (input->length > UINT32_MAX)
		return E2BIG;
#endif

	/* The slots, the loops' counters and their start positions share one block, on the C stack when it is small. */
	memset(&matcher, 0, sizeof(matcher));
	matcher.program = program;
	matcher.input = input;
	matcher.poll_at = REGEXP_POLL_MASK + 1U;
	slot_count = (size_t)program->capture_count * 2U;
	counter_count = (size_t)program->counter_count + 1U;
	words = local_words;
	if (slot_count + counter_count * 2U > REGEXP_INLINE_WORDS) {
		words = malloc((slot_count + counter_count * 2U) * sizeof(*words));
		if (words == NULL)
			return ENOMEM;
	}
	matcher.slots = words;
	matcher.counters = words + slot_count;
	matcher.starts = words + slot_count + counter_count;
	memset(matcher.counters, 0, counter_count * 2U * sizeof(*words));

	/* The stack starts on the C stack and moves to memory when it outgrows it. */
	matcher.stack = local_frames;
	matcher.stack_inline = local_frames;
	matcher.capacity = REGEXP_INLINE_FRAMES;

	/* The ways a string set matches at a position (when the pattern has one). */
	if (program->candidate_max != 0) {
		matcher.candidates = local_candidates;
		if (program->candidate_max > REGEXP_INLINE_CANDIDATES) {
			matcher.candidates = malloc(program->candidate_max * sizeof(*matcher.candidates));
			if (matcher.candidates == NULL) {
				if (words != local_words)
					free(words);
				return ENOMEM;
			}
		}
	}

	/* Each position from the start, or only the start when the program is sticky or anchored. */
	*matched = 0;
	error = 0;
	found = 0;
	once = (program->flags & JS_REGEXP_STICKY) != 0 || program->anchored;
	unicode = regexp_is_unicode(program->flags);
	position = start;
	required_at = 0;

	/* Under u a start inside a surrogate pair is the pair's (the pair is one character). */
	if (unicode && position > 0 && position < input->length) {
		unit = regexp_input_unit(input, position);
		if (unit >= 0xDC00U && unit <= 0xDFFFU) {
			unit = regexp_input_unit(input, position - 1U);
			if (unit >= 0xD800U && unit <= 0xDBFFU)
				position--;
		}
	}
	while (position <= input->length) {
		/* A match that must start with one unit skips the positions without it. */
		if (!once && program->first_unit >= 0) {
			position = regexp_find_unit(input, position, (uint32_t)program->first_unit);

			/* No unit left to start a match with. */
			if (position >= input->length)
				break;
		} else if (!once && program->first_known) {
			/* A match that must start with one of a set of characters skips the positions without one. */
			position = regexp_first_skip(program, input, position);
			if (position >= input->length)
				break;
		}

		/* A match from here contains the required unit at or after here; once found, it is looked for again only when passed. */
		if (!once && program->required_unit >= 0 && position >= required_at) {
			required_at = regexp_find_unit(input, position, (uint32_t)program->required_unit);
			if (required_at >= input->length)
				break;
		}

		/* The program at this position. */
		error = regexp_attempt(&matcher, position, &found);
		if (error != 0 || found)
			break;
		if (once)
			break;

		/* The next position; under u a surrogate pair is one step. */
		next = position + 1U;
		if (unicode && position + 1U < input->length) {
			unit = regexp_input_unit(input, position);
			if (unit >= 0xD800U && unit <= 0xDBFFU) {
				unit = regexp_input_unit(input, position + 1U);
				if (unit >= 0xDC00U && unit <= 0xDFFFU)
					next = position + 2U;
			}
		}

		/* The attempt moves on. */
		position = next;
	}

	/* The captures of a match. */
	if (error == 0 && found && position <= input->length) {
		memcpy(captures, matcher.slots, slot_count * sizeof(*captures));
		*matched = 1;
	}

	/* The matcher's arrays go. */
	if (matcher.stack != matcher.stack_inline)
		free(matcher.stack);
	if (matcher.candidates != NULL && matcher.candidates != local_candidates)
		free(matcher.candidates);
	if (words != local_words)
		free(words);
	if (error != 0)
		return error;

	/* Succeeded: *matched says whether it matched. */
	return 0;
}

/*
 * Counts the captures of a pattern before it is parsed (a \N is a
 * reference only when the pattern has N groups, wherever they are) and
 * notes whether any group has a name.
 */
static void
regexp_prescan(
	struct regexp_parser *parser)
{
	size_t index;
	uint16_t unit;
	int in_class;

	/* Every ( that opens a capturing group, skipping escapes and classes. */
	in_class = 0;
	for (index = 0; index < parser->length; index++) {
		unit = parser->pattern[index];
		if (unit == '\\') {
			index++;
			continue;
		}

		/* A class holds no groups. */
		if (in_class) {
			if (unit == ']')
				in_class = 0;
			continue;
		}

		/* A class starts at its [. */
		if (unit == '[') {
			in_class = 1;
			continue;
		}

		/* Only a ( can open a group. */
		if (unit != '(')
			continue;

		/* ( without ? captures; (?< without = or ! captures with a name. */
		if (index + 1U >= parser->length || parser->pattern[index + 1U] != '?') {
			parser->capture_total++;
			continue;
		}

		/* A named group captures too. */
		if (index + 3U < parser->length && parser->pattern[index + 2U] == '<' && parser->pattern[index + 3U] != '=' &&
		    parser->pattern[index + 3U] != '!') {
			parser->capture_total++;
			parser->named = 1;
		}
	}
}

/* Tells whether the pattern nests deeper than its part of the C stack holds. */
static int
regexp_is_deep(
	const struct regexp_parser *parser)
{
	size_t used;
	size_t most;

	/* What the parse used since its start. */
	used = js_stack_used(parser->stack_start);

	/* The most for the address space. */
	most = REGEXP_STACK_MOST_64;
	if (sizeof(void *) < 8U)
		most = REGEXP_STACK_MOST_32;

	/* Deep once past it. */
	if (used > most)
		return 1;

	/* Not too deep yet. */
	return 0;
}

/* Records a syntax error. */
static int
regexp_fail(
	struct regexp_parser *parser,
	const char *message)
{
	/* The first error is the one reported. */
	if (parser->message == NULL)
		parser->message = message;

	/* A syntax error. */
	return EINVAL;
}

/* Reads the code unit at an offset from the position; -1 past the end. */
static int32_t
regexp_unit(
	const struct regexp_parser *parser,
	size_t offset)
{
	/* Past the end. */
	if (parser->position + offset >= parser->length)
		return -1;

	/* The unit. */
	return parser->pattern[parser->position + offset];
}

/* Reads the character at the position: a code unit, or under u a surrogate pair's code point. */
static uint32_t
regexp_peek(
	const struct regexp_parser *parser,
	size_t *size)
{
	uint32_t lead;
	uint32_t trail;

	/* One unit. */
	lead = parser->pattern[parser->position];
	*size = 1;
	if (!parser->unicode || lead < 0xD800U || lead > 0xDBFFU || parser->position + 1U >= parser->length)
		return lead;

	/* A pair under u is one code point. */
	trail = parser->pattern[parser->position + 1U];
	if (trail < 0xDC00U || trail > 0xDFFFU)
		return lead;
	*size = 2;
	return 0x10000U + ((lead - 0xD800U) << 10) + (trail - 0xDC00U);
}

/* Makes a node of a kind with no children. */
static int
regexp_node_new(
	struct regexp_parser *parser,
	int kind,
	int32_t *index)
{
	struct regexp_node node;
	int error;

	/* A node with nothing in it. */
	memset(&node, 0, sizeof(node));
	node.kind = kind;
	node.first = -1;
	node.next = -1;
	node.greedy = 1;
	node.flags = parser->flags;
	error = wb_vector_push(&parser->nodes, &node);
	if (error != 0)
		return error;

	/* Succeeded: its index. */
	*index = (int32_t)(parser->nodes.count - 1U);
	return 0;
}

/* Finds a node by index (good until the next node is made). */
static struct regexp_node *
regexp_node(
	const struct regexp_parser *parser,
	int32_t index)
{
	/* The node in the vector. */
	return wb_vector_at(&parser->nodes, (size_t)index);
}

/* Parses alternatives separated by |. */
static int
regexp_parse_disjunction(
	struct regexp_parser *parser,
	int32_t *result)
{
	int32_t alternation;
	int32_t alternative;
	int32_t last;
	int32_t unit;
	size_t names;
	int error;

	/* The first alternative; without a | it is the whole disjunction. */
	names = parser->names.count;
	error = regexp_parse_alternative(parser, &alternative);
	if (error != 0)
		return error;
	unit = regexp_unit(parser, 0);
	if (unit != '|') {
		*result = alternative;
		return 0;
	}

	/* The alternation of it and the others. */
	error = regexp_node_new(parser, REGEXP_NODE_ALTERNATION, &alternation);
	if (error != 0)
		return error;
	regexp_node(parser, alternation)->first = alternative;
	last = alternative;
	while (unit == '|') {
		/* The names of the alternatives before may be used again in this one. */
		regexp_hide_names(parser, names, 1);
		parser->position++;
		error = regexp_parse_alternative(parser, &alternative);
		if (error != 0)
			return error;
		regexp_node(parser, last)->next = alternative;
		last = alternative;
		unit = regexp_unit(parser, 0);
	}

	/* After the disjunction, a group may take part with any of its groups. */
	regexp_hide_names(parser, names, 0);

	/* Succeeded: the alternation. */
	*result = alternation;
	return 0;
}

/* Hides from the check for duplicate names (or shows again) the names from the first on. */
static void
regexp_hide_names(
	struct regexp_parser *parser,
	size_t first,
	int hidden)
{
	struct regexp_name *name;
	size_t index;

	/* Each of those names. */
	for (index = first; index < parser->names.count; index++) {
		name = wb_vector_at(&parser->names, index);
		name->hidden = hidden;
	}
}

/* Parses the terms of one alternative, up to a |, a ) or the end. */
static int
regexp_parse_alternative(
	struct regexp_parser *parser,
	int32_t *result)
{
	int32_t sequence;
	int32_t term;
	int32_t last;
	int32_t unit;
	int error;

	/* The sequence of the terms. */
	error = regexp_node_new(parser, REGEXP_NODE_SEQUENCE, &sequence);
	if (error != 0)
		return error;

	/* Each term in order. */
	last = -1;
	for (;;) {
		unit = regexp_unit(parser, 0);
		if (unit < 0 || unit == '|' || unit == ')')
			break;
		error = regexp_parse_term(parser, &term);
		if (error != 0)
			return error;

		/* The term after the one before. */
		if (last < 0) {
			regexp_node(parser, sequence)->first = term;
		} else {
			regexp_node(parser, last)->next = term;
		}

		/* The next term follows this one. */
		last = term;
	}

	/* Succeeded: the sequence. */
	*result = sequence;
	return 0;
}

/* Parses a term: an assertion, or an atom with an optional quantifier. */
static int
regexp_parse_term(
	struct regexp_parser *parser,
	int32_t *result)
{
	int32_t unit;
	int32_t next;
	int32_t after;
	int32_t fourth;
	int32_t atom;
	uint32_t capture_first;
	uint32_t kind;
	uint32_t min;
	uint32_t max;
	int quantifiable;
	int valid;
	int error;

	/* The assertions that take no quantifier. */
	unit = regexp_unit(parser, 0);
	next = regexp_unit(parser, 1);
	after = regexp_unit(parser, 2);
	fourth = regexp_unit(parser, 3);
	quantifiable = 1;
	capture_first = parser->capture_count;
	if (unit == '^' || unit == '$') {
		/* The start or the end of the input (or of a line under m). */
		error = regexp_node_new(parser, REGEXP_NODE_LINE_START, &atom);
		if (error != 0)
			return error;
		if (unit == '$')
			regexp_node(parser, atom)->kind = REGEXP_NODE_LINE_END;
		parser->position++;
		quantifiable = 0;
	} else if (unit == '\\' && (next == 'b' || next == 'B')) {
		/* A word boundary, or its absence. */
		error = regexp_node_new(parser, REGEXP_NODE_WORD_BOUNDARY, &atom);
		if (error != 0)
			return error;
		if (next == 'B')
			regexp_node(parser, atom)->kind = REGEXP_NODE_NOT_WORD_BOUNDARY;
		parser->position += 2U;
		quantifiable = 0;
	} else if (unit == '(' && next == '?' && (after == '=' || after == '!')) {
		/* A lookahead; Annex B lets one be quantified without u. */
		parser->position += 3U;
		kind = REGEXP_LOOK_AHEAD;
		if (after == '!')
			kind = REGEXP_LOOK_NOT_AHEAD;
		error = regexp_parse_look(parser, kind, &atom);
		if (error != 0)
			return error;
		quantifiable = !parser->unicode;
	} else if (unit == '(' && next == '?' && after == '<' && (fourth == '=' || fourth == '!')) {
		/* A lookbehind. */
		parser->position += 4U;
		kind = REGEXP_LOOK_BEHIND;
		if (fourth == '!')
			kind = REGEXP_LOOK_NOT_BEHIND;
		error = regexp_parse_look(parser, kind, &atom);
		if (error != 0)
			return error;
		quantifiable = 0;
	} else {
		/* An atom. */
		error = regexp_parse_atom(parser, &atom);
		if (error != 0)
			return error;
	}

	/* A quantifier after something that takes none is an error (without u, a { that is no quantifier is a literal). */
	unit = regexp_unit(parser, 0);
	if ((unit == '*' || unit == '+' || unit == '?' || unit == '{') && !quantifiable) {
		if (unit != '{' || parser->unicode)
			return regexp_fail(parser, "the quantifier follows nothing it can repeat");
		error = regexp_parse_braces(parser, &min, &max, &valid);
		if (error != 0)
			return error;
		if (valid)
			return regexp_fail(parser, "the quantifier follows nothing it can repeat");
	} else if (unit == '*' || unit == '+' || unit == '?' || unit == '{') {
		error = regexp_parse_quantifier(parser, atom, capture_first, &atom);
		if (error != 0)
			return error;
	}

	/* Succeeded: the term. */
	*result = atom;
	return 0;
}

/*
 * Parses the quantifier after an atom, if there is one (a { that does not
 * start a valid quantifier is left for the next term without u), and
 * makes the repetition.
 */
static int
regexp_parse_quantifier(
	struct regexp_parser *parser,
	int32_t atom,
	uint32_t capture_first,
	int32_t *result)
{
	struct regexp_node *node;
	int32_t repeat;
	int32_t unit;
	uint32_t min;
	uint32_t max;
	int valid;
	int error;

	/* The bounds of the quantifier. */
	unit = regexp_unit(parser, 0);
	min = 0;
	max = REGEXP_INFINITY;
	if (unit == '*') {
		parser->position++;
	} else if (unit == '+') {
		min = 1;
		parser->position++;
	} else if (unit == '?') {
		max = 1;
		parser->position++;
	} else {
		/* {n}, {n,} or {n,m}; anything else is a literal { without u. */
		error = regexp_parse_braces(parser, &min, &max, &valid);
		if (error != 0)
			return error;
		if (!valid && parser->unicode)
			return regexp_fail(parser, "the '{' does not begin a complete quantifier");
		if (!valid) {
			*result = atom;
			return 0;
		}
	}

	/* The repetition, lazy after a ?. */
	unit = regexp_unit(parser, 0);
	error = regexp_node_new(parser, REGEXP_NODE_REPEAT, &repeat);
	if (error != 0)
		return error;
	node = regexp_node(parser, repeat);
	node->first = atom;
	node->min = min;
	node->max = max;
	node->capture_first = capture_first;
	node->capture_end = parser->capture_count;
	if (unit == '?') {
		node->greedy = 0;
		parser->position++;
	}

	/* Another quantifier straight after is an error. */
	unit = regexp_unit(parser, 0);
	if (unit == '*' || unit == '+' || unit == '?')
		return regexp_fail(parser, "the quantifier follows nothing it can repeat");
	if (unit == '{') {
		error = regexp_parse_braces(parser, &min, &max, &valid);
		if (error != 0)
			return error;
		if (valid || parser->unicode)
			return regexp_fail(parser, "the quantifier follows nothing it can repeat");
	}

	/* Succeeded: the repetition. */
	*result = repeat;
	return 0;
}

/*
 * Parses {n}, {n,} or {n,m} at the position; *valid is 0 (and nothing is
 * read) when the brace does not start one.  Numbers too big to count are
 * as big as can be counted.
 */
static int
regexp_parse_braces(
	struct regexp_parser *parser,
	uint32_t *min,
	uint32_t *max,
	int *valid)
{
	size_t start;
	uint64_t number;
	int32_t unit;
	int digits;

	/* The {. */
	*valid = 0;
	start = parser->position;
	parser->position++;

	/* The least: at least one digit. */
	number = 0;
	digits = 0;
	for (;;) {
		unit = regexp_unit(parser, 0);
		if (unit < '0' || unit > '9')
			break;
		number = number * 10U + (uint64_t)(unit - '0');
		if (number > REGEXP_INFINITY - 1U)
			number = REGEXP_INFINITY - 1U;
		digits++;
		parser->position++;
	}

	/* A brace without a digit is no quantifier. */
	if (digits == 0) {
		parser->position = start;
		return 0;
	}

	/* One number is both bounds until a comma says otherwise. */
	*min = (uint32_t)number;
	*max = (uint32_t)number;

	/* A comma, then the most (none for no limit). */
	unit = regexp_unit(parser, 0);
	if (unit == ',') {
		parser->position++;
		number = 0;
		digits = 0;
		for (;;) {
			unit = regexp_unit(parser, 0);
			if (unit < '0' || unit > '9')
				break;
			number = number * 10U + (uint64_t)(unit - '0');
			if (number > REGEXP_INFINITY - 1U)
				number = REGEXP_INFINITY - 1U;
			digits++;
			parser->position++;
		}

		/* An empty most is no limit. */
		*max = REGEXP_INFINITY;
		if (digits != 0)
			*max = (uint32_t)number;
	}

	/* The }. */
	unit = regexp_unit(parser, 0);
	if (unit != '}') {
		parser->position = start;
		return 0;
	}

	/* The } is taken. */
	parser->position++;

	/* The bounds must be in order. */
	*valid = 1;
	if (*min > *max)
		return regexp_fail(parser, "the quantifier's minimum is larger than its maximum");

	/* Succeeded: the bounds. */
	return 0;
}

/* Parses an atom: a character, ., a class, a group or an escape. */
static int
regexp_parse_atom(
	struct regexp_parser *parser,
	int32_t *result)
{
	uint32_t code_point;
	uint32_t min;
	uint32_t max;
	size_t size;
	int32_t unit;
	int valid;
	int error;

	/* What the atom starts with. */
	unit = regexp_unit(parser, 0);
	switch (unit) {
	case '.':
		/* Any character (but a line terminator without s). */
		parser->position++;
		error = regexp_node_new(parser, REGEXP_NODE_ANY, result);
		return error;
	case '(':
		error = regexp_parse_group(parser, result);
		return error;
	case '[':
		/* The v flag's class syntax nests and has set operations. */
		if (parser->sets) {
			error = regexp_parse_class_v(parser, result);
		} else {
			error = regexp_parse_class(parser, result);
		}

		return error;
	case '\\':
		error = regexp_parse_atom_escape(parser, result);
		return error;
	case '*':
	case '+':
	case '?':
		return regexp_fail(parser, "the quantifier follows nothing it can repeat");
	case '{':
		/* A literal { without u, unless it would be a quantifier. */
		if (parser->unicode)
			return regexp_fail(parser, "a bracket stands alone and needs a '\\' before it");
		error = regexp_parse_braces(parser, &min, &max, &valid);
		if (error != 0)
			return error;
		if (valid)
			return regexp_fail(parser, "the quantifier follows nothing it can repeat");
		break;
	case '}':
	case ']':
		/* Literal without u. */
		if (parser->unicode)
			return regexp_fail(parser, "a bracket stands alone and needs a '\\' before it");
		break;
	default:
		break;
	}

	/* A pattern character. */
	code_point = regexp_peek(parser, &size);
	parser->position += size;
	error = regexp_char_node(parser, code_point, result);
	if (error != 0)
		return error;

	/* Succeeded: the character. */
	return 0;
}

/* Parses a group after its (: capturing, named or not capturing. */
static int
regexp_parse_group(
	struct regexp_parser *parser,
	int32_t *result)
{
	struct regexp_name name;
	struct regexp_name *other;
	int32_t group;
	int32_t child;
	int32_t unit;
	uint32_t capture;
	uint32_t offset;
	uint32_t length;
	size_t index;
	unsigned saved;
	unsigned added;
	unsigned removed;
	unsigned bit;
	int capturing;
	int minus;
	int same;
	int deep;
	int error;

	/* Too deep a nesting is refused rather than run out of stack. */
	deep = regexp_is_deep(parser);
	if (deep)
		return regexp_fail(parser, "the pattern is nested too deeply");

	/* (?: does not capture, (?<name> captures with a name, (?ims-ims: changes flags, ( captures. */
	parser->position++;
	capturing = 1;
	capture = 0;
	added = 0;
	removed = 0;
	unit = regexp_unit(parser, 0);
	if (unit == '?') {
		unit = regexp_unit(parser, 1);
		if (unit == ':') {
			capturing = 0;
			parser->position += 2U;
		} else if (unit == '<') {
			/* The name, unique among the groups that may take part in a match with this one. */
			parser->position += 2U;
			error = regexp_parse_group_name(parser, &offset, &length);
			if (error != 0)
				return error;
			for (index = 0; index < parser->names.count; index++) {
				other = wb_vector_at(&parser->names, index);
				if (other->hidden || other->length != length)
					continue;
				same = memcmp(&parser->name_units.data[other->offset], &parser->name_units.data[offset], length * sizeof(uint16_t));
				if (same == 0)
					return regexp_fail(parser, "two groups have the same name");
			}

			/* The name belongs to the next capture. */
			name.capture = parser->capture_count;
			name.offset = offset;
			name.length = length;
			name.hidden = 0;
			error = wb_vector_push(&parser->names, &name);
			if (error != 0)
				return error;
		} else {
			/* The flags to turn on, then after a - those to turn off: each of i, m and s at most once, and something after a lone -. */
			parser->position++;
			minus = 0;
			for (;;) {
				unit = regexp_unit(parser, 0);
				parser->position++;
				if (unit == ':')
					break;
				if (unit == '-' && !minus) {
					minus = 1;
					continue;
				}
				bit = 0;
				if (unit == 'i')
					bit = JS_REGEXP_IGNORE_CASE;
				else if (unit == 'm')
					bit = JS_REGEXP_MULTILINE;
				else if (unit == 's')
					bit = JS_REGEXP_DOT_ALL;
				if (unit == '-')
					return regexp_fail(parser, "a group's modifiers have more than one '-'");
				if (bit == 0 && ((unit >= 'a' && unit <= 'z') || (unit >= 'A' && unit <= 'Z')))
					return regexp_fail(parser, "an unknown modifier letter in a group");
				if (bit == 0)
					return regexp_fail(parser, "'(?' is not followed by a known group form");
				if (((added | removed) & bit) != 0)
					return regexp_fail(parser, "repeated flag in modifiers");
				if (minus)
					removed |= bit;
				else
					added |= bit;
			}
			if (minus && added == 0 && removed == 0)
				return regexp_fail(parser, "a group's modifiers are empty");
			capturing = 0;
		}
	}

	/* A capturing group takes the next number. */
	if (capturing) {
		capture = parser->capture_count;
		parser->capture_count++;
	}

	/* The disjunction inside, up to the ), under the group's flags. */
	saved = parser->flags;
	parser->flags = (saved | added) & ~removed;
	error = regexp_parse_disjunction(parser, &child);
	parser->flags = saved;
	if (error != 0)
		return error;
	unit = regexp_unit(parser, 0);
	if (unit != ')')
		return regexp_fail(parser, "a '(' has no ')' after it");
	parser->position++;

	/* A group that does not capture is its disjunction. */
	if (!capturing) {
		*result = child;
		return 0;
	}

	/* Succeeded: the capturing group. */
	error = regexp_node_new(parser, REGEXP_NODE_GROUP, &group);
	if (error != 0)
		return error;
	regexp_node(parser, group)->value = capture;
	regexp_node(parser, group)->first = child;
	*result = group;
	return 0;
}

/* Parses a lookaround's disjunction after its opening, up to the ). */
static int
regexp_parse_look(
	struct regexp_parser *parser,
	uint32_t kind,
	int32_t *result)
{
	int32_t look;
	int32_t child;
	int32_t unit;
	int deep;
	int error;

	/* Too deep a nesting is refused rather than run out of stack. */
	deep = regexp_is_deep(parser);
	if (deep)
		return regexp_fail(parser, "the pattern is nested too deeply");

	/* The body. */
	error = regexp_parse_disjunction(parser, &child);
	if (error != 0)
		return error;
	unit = regexp_unit(parser, 0);
	if (unit != ')')
		return regexp_fail(parser, "a '(' has no ')' after it");
	parser->position++;

	/* Succeeded: the lookaround. */
	error = regexp_node_new(parser, REGEXP_NODE_LOOK, &look);
	if (error != 0)
		return error;
	regexp_node(parser, look)->value = kind;
	regexp_node(parser, look)->first = child;
	*result = look;
	return 0;
}

/* Parses an escape that is an atom: a class escape, a back reference or a character. */
static int
regexp_parse_atom_escape(
	struct regexp_parser *parser,
	int32_t *result)
{
	uint32_t code_point;
	uint32_t number;
	uint32_t offset;
	uint32_t length;
	size_t start;
	int32_t unit;
	int32_t reference;
	int error;

	/* A \ must be followed by something. */
	parser->position++;
	unit = regexp_unit(parser, 0);
	if (unit < 0)
		return regexp_fail(parser, "the pattern ends with a '\\'");

	/* What the escape is. */
	switch (unit) {
	case 'd':
	case 'D':
	case 's':
	case 'S':
	case 'w':
	case 'W':
		/* A class escape. */
		parser->position++;
		if (parser->sets) {
			error = regexp_sets_node(parser, 1, (uint32_t)unit, result);
		} else {
			error = regexp_set_node(parser, unit, result);
		}

		return error;
	case 'p':
	case 'P':
		/* A Unicode property escape under u or v; without them they are the letters. */
		if (parser->unicode) {
			error = regexp_parse_property(parser, &number);
			if (error != 0)
				return error;
			if (parser->sets) {
				error = regexp_sets_node(parser, 2, number, result);
				return error;
			}

			return regexp_property_node(parser, number, result);
		}

		break;
	case 'k':
		/* A named reference under u or with named groups; the letter otherwise. */
		if (!parser->unicode && !parser->named)
			break;
		parser->position++;
		unit = regexp_unit(parser, 0);
		if (unit != '<')
			return regexp_fail(parser, "'\\k' needs a group name in <>");
		parser->position++;
		error = regexp_parse_group_name(parser, &offset, &length);
		if (error != 0)
			return error;
		error = regexp_node_new(parser, REGEXP_NODE_NAMED_BACKREF, &reference);
		if (error != 0)
			return error;
		regexp_node(parser, reference)->name_offset = offset;
		regexp_node(parser, reference)->name_length = length;
		*result = reference;
		return 0;
	case '0':
		/* NUL, unless digits follow (a legacy octal escape without u). */
		unit = regexp_unit(parser, 1);
		if (unit >= '0' && unit <= '9') {
			if (parser->unicode)
				return regexp_fail(parser, "a digit cannot follow '\\0'");
			code_point = regexp_parse_legacy_octal(parser);
			error = regexp_char_node(parser, code_point, result);
			return error;
		}

		/* A lone \0 is NUL. */
		parser->position++;
		error = regexp_char_node(parser, 0, result);
		return error;
	case '1':
	case '2':
	case '3':
	case '4':
	case '5':
	case '6':
	case '7':
	case '8':
	case '9':
		/* A back reference when the pattern has that many captures. */
		start = parser->position;
		number = 0;
		for (;;) {
			unit = regexp_unit(parser, 0);
			if (unit < '0' || unit > '9')
				break;
			if (number < 100000U)
				number = number * 10U + (uint32_t)(unit - '0');
			parser->position++;
		}

		/* A reference to an existing capture. */
		if (number <= parser->capture_total) {
			error = regexp_node_new(parser, REGEXP_NODE_BACKREF, &reference);
			if (error != 0)
				return error;
			regexp_node(parser, reference)->value = number;
			*result = reference;
			return 0;
		}

		/* Otherwise an error under u, a legacy octal escape or the digit (8, 9) without it. */
		if (parser->unicode)
			return regexp_fail(parser, "the number after '\\' names no group");
		parser->position = start;
		unit = regexp_unit(parser, 0);
		if (unit >= '8') {
			parser->position++;
			error = regexp_char_node(parser, (uint32_t)unit, result);
			return error;
		}

		/* A legacy octal escape. */
		code_point = regexp_parse_legacy_octal(parser);
		error = regexp_char_node(parser, code_point, result);
		return error;
	default:
		break;
	}

	/* A character escape. */
	error = regexp_parse_character_escape(parser, 0, &code_point);
	if (error != 0)
		return error;
	error = regexp_char_node(parser, code_point, result);
	if (error != 0)
		return error;

	/* Succeeded: the character. */
	return 0;
}

/*
 * Parses a group name after its <, up to and past the >, into the name
 * units: an identifier's characters (a \u escape may spell one; a surrogate
 * pair is one character).
 */
static int
regexp_parse_group_name(
	struct regexp_parser *parser,
	uint32_t *offset,
	uint32_t *length)
{
	const struct js_property *id_start;
	const struct js_property *id_continue;
	uint32_t code_point;
	uint32_t trail;
	int32_t unit;
	size_t start;
	int saved_unicode;
	int valid;
	int first;
	int allowed;
	int error;

	/* Each character up to the >. */
	start = parser->name_units.length;
	id_start = NULL;
	id_continue = NULL;
	first = 1;
	for (;;) {
		unit = regexp_unit(parser, 0);
		if (unit < 0)
			return regexp_fail(parser, "a group's name is not an identifier");
		if (unit == '>')
			break;

		/* An escape spells a character; RegExpIdentifierName always uses UnicodeMode escapes (including \u{...} and surrogate pairs). */
		if (unit == '\\') {
			parser->position++;
			unit = regexp_unit(parser, 0);
			if (unit != 'u')
				return regexp_fail(parser, "a group's name is not an identifier");
			parser->position++;
			saved_unicode = parser->unicode;
			parser->unicode = 1;
			error = regexp_parse_unicode_escape(parser, &code_point, &valid);
			parser->unicode = saved_unicode;
			if (error != 0)
				return error;
			if (!valid)
				return regexp_fail(parser, "a group's name is not an identifier");
		} else {
			code_point = (uint32_t)unit;
			parser->position++;
			if (code_point >= 0xD800U && code_point <= 0xDBFFU) {
				unit = regexp_unit(parser, 0);
				trail = (uint32_t)unit;
				if (unit >= 0xDC00 && unit <= 0xDFFF) {
					code_point = 0x10000U + ((code_point - 0xD800U) << 10) + (trail - 0xDC00U);
					parser->position++;
				}
			}
		}

		/* An identifier's character: $, _, letters (ID_Start), and after the first: digits, ZWNJ, ZWJ, or ID_Continue. */
		allowed = 0;
		if (code_point == '$' || code_point == '_') {
			allowed = 1;
		} else if ((code_point >= 'a' && code_point <= 'z') || (code_point >= 'A' && code_point <= 'Z')) {
			allowed = 1;
		} else if (!first && ((code_point >= '0' && code_point <= '9') || code_point == 0x200CU || code_point == 0x200DU)) {
			allowed = 1;
		} else if (code_point >= 0x80U) {
			if (first) {
				if (id_start == NULL)
					id_start = js_unicode_property(JS_PROPERTY_BINARY, "ID_Start");
				if (id_start != NULL)
					allowed = js_unicode_property_has(id_start, code_point);
			} else {
				if (id_continue == NULL)
					id_continue = js_unicode_property(JS_PROPERTY_BINARY, "ID_Continue");
				if (id_continue != NULL)
					allowed = js_unicode_property_has(id_continue, code_point);
			}
		}

		/* Rejects a character that cannot appear in this position of a group name. */
		if (!allowed)
			return regexp_fail(parser, "a group's name is not an identifier");
		error = wb_units_append_code_point(&parser->name_units, code_point);
		if (error != 0)
			return error;
		first = 0;
	}

	/* The > ends a name that is not empty. */
	parser->position++;
	if (first)
		return regexp_fail(parser, "a group's name is not an identifier");

	/* Succeeded: where the name is. */
	*offset = (uint32_t)start;
	*length = (uint32_t)(parser->name_units.length - start);
	return 0;
}

/*
 * Parses a character escape after its \ (in a class or not): the control
 * escapes, \c, \x, \u and the identity escapes (under u only the syntax
 * characters and /, and - in a class).
 */
static int
regexp_parse_character_escape(
	struct regexp_parser *parser,
	int in_class,
	uint32_t *code_point)
{
	const char *syntax;
	uint32_t value;
	size_t size;
	int32_t unit;
	int32_t letter;
	int valid;
	int error;

	/* The letter after the \. */
	unit = regexp_unit(parser, 0);
	switch (unit) {
	case 'f':
		parser->position++;
		*code_point = 0x0C;
		return 0;
	case 'n':
		parser->position++;
		*code_point = 0x0A;
		return 0;
	case 'r':
		parser->position++;
		*code_point = 0x0D;
		return 0;
	case 't':
		parser->position++;
		*code_point = 0x09;
		return 0;
	case 'v':
		parser->position++;
		*code_point = 0x0B;
		return 0;
	case 'c':
		/* A control letter; without u (Annex B) the \ is literal before anything else (digits and _ in a class). */
		letter = regexp_unit(parser, 1);
		if ((letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z')) {
			parser->position += 2U;
			*code_point = (uint32_t)letter % 32U;
			return 0;
		}

		/* Annex B lets a digit or _ follow \c in a class. */
		if (!parser->unicode && in_class && ((letter >= '0' && letter <= '9') || letter == '_')) {
			parser->position += 2U;
			*code_point = (uint32_t)letter % 32U;
			return 0;
		}

		/* \c followed by anything else. */
		if (parser->unicode)
			return regexp_fail(parser, "'\\c' is not followed by a letter");
		*code_point = '\\';
		return 0;
	case 'x':
		/* Two hexadecimal digits, or the letter x without u. */
		parser->position++;
		error = regexp_parse_hex(parser, 2, &value);
		if (error == 0) {
			*code_point = value;
			return 0;
		}

		/* \x without two digits. */
		if (parser->unicode)
			return regexp_fail(parser, "'\\x' is not followed by two hexadecimal digits");
		*code_point = 'x';
		return 0;
	case 'u':
		/* \uXXXX (a pair of them under u is one code point, as is \u{...}), or the letter u without u. */
		parser->position++;
		error = regexp_parse_unicode_escape(parser, &value, &valid);
		if (error != 0)
			return error;
		if (valid) {
			*code_point = value;
			return 0;
		}

		/* \u without its digits. */
		if (parser->unicode)
			return regexp_fail(parser, "'\\u' is not followed by a code point");
		*code_point = 'u';
		return 0;
	default:
		break;
	}

	/* An identity escape: under u a syntax character, /, or - in a class. */
	value = regexp_peek(parser, &size);
	if (parser->unicode) {
		valid = 0;
		syntax = NULL;
		if (value < 0x80U && value != 0)
			syntax = strchr("^$\\.*+?()[]{}|/", (int)value);
		if (syntax != NULL)
			valid = 1;
		if (in_class && value == '-')
			valid = 1;
		if (!valid)
			return regexp_fail(parser, "this character cannot follow a '\\'");
	}

	/* Succeeded: the character itself. */
	parser->position += size;
	*code_point = value;
	return 0;
}

/*
 * Parses what follows \u: four hexadecimal digits (under u a lead
 * surrogate's escape and a trail's make one code point), or under u
 * {hex digits} up to 10FFFF; *valid is 0 (and nothing is read) when
 * neither follows.
 */
static int
regexp_parse_unicode_escape(
	struct regexp_parser *parser,
	uint32_t *code_point,
	int *valid)
{
	uint32_t value;
	uint32_t trail;
	size_t start;
	int32_t unit;
	int32_t letter;
	int digits;
	int error;

	/* \u{...} under u. */
	*valid = 0;
	start = parser->position;
	unit = regexp_unit(parser, 0);
	if (unit == '{' && parser->unicode) {
		parser->position++;
		value = 0;
		digits = 0;
		for (;;) {
			unit = regexp_unit(parser, 0);
			if (unit >= '0' && unit <= '9') {
				value = value * 16U + (uint32_t)(unit - '0');
			} else if (unit >= 'a' && unit <= 'f') {
				value = value * 16U + (uint32_t)(unit - 'a' + 10);
			} else if (unit >= 'A' && unit <= 'F') {
				value = value * 16U + (uint32_t)(unit - 'A' + 10);
			} else {
				break;
			}

			/* A code point past the last is an error. */
			if (value > REGEXP_CODE_POINT_MAX)
				return regexp_fail(parser, "'\\u' is not followed by a code point");
			digits++;
			parser->position++;
		}

		/* The braces must hold digits and close. */
		if (digits == 0 || unit != '}')
			return regexp_fail(parser, "'\\u' is not followed by a code point");
		parser->position++;
		*code_point = value;
		*valid = 1;
		return 0;
	}

	/* Four digits. */
	error = regexp_parse_hex(parser, 4, &value);
	if (error != 0) {
		parser->position = start;
		return 0;
	}

	/* Under u, a lead surrogate's escape followed by a trail's is one code point. */
	if (parser->unicode && value >= 0xD800U && value <= 0xDBFFU) {
		start = parser->position;
		unit = regexp_unit(parser, 0);
		letter = regexp_unit(parser, 1);
		if (unit == '\\' && letter == 'u') {
			parser->position += 2U;
			error = regexp_parse_hex(parser, 4, &trail);
			if (error == 0 && trail >= 0xDC00U && trail <= 0xDFFFU) {
				value = 0x10000U + ((value - 0xD800U) << 10) + (trail - 0xDC00U);
			} else {
				parser->position = start;
			}
		}
	}

	/* Succeeded: the code unit or point. */
	*code_point = value;
	*valid = 1;
	return 0;
}

/* Reads a number of hexadecimal digits; EINVAL (nothing read) when they are not there. */
static int
regexp_parse_hex(
	struct regexp_parser *parser,
	unsigned digits,
	uint32_t *value)
{
	unsigned index;
	int32_t unit;
	uint32_t result;

	/* Each digit. */
	result = 0;
	for (index = 0; index < digits; index++) {
		unit = regexp_unit(parser, index);
		if (unit >= '0' && unit <= '9') {
			result = result * 16U + (uint32_t)(unit - '0');
		} else if (unit >= 'a' && unit <= 'f') {
			result = result * 16U + (uint32_t)(unit - 'a' + 10);
		} else if (unit >= 'A' && unit <= 'F') {
			result = result * 16U + (uint32_t)(unit - 'A' + 10);
		} else {
			return EINVAL;
		}
	}

	/* Succeeded: the value. */
	parser->position += digits;
	*value = result;
	return 0;
}

/* Reads a legacy octal escape's digits (Annex B): up to three, at most 0377. */
static uint32_t
regexp_parse_legacy_octal(
	struct regexp_parser *parser)
{
	uint32_t value;
	int32_t unit;
	unsigned most;
	unsigned count;

	/* A first digit of 0 to 3 allows three digits, 4 to 7 two. */
	unit = regexp_unit(parser, 0);
	value = (uint32_t)(unit - '0');
	parser->position++;
	most = 2;
	if (value <= 3U)
		most = 3;

	/* The digits that follow. */
	for (count = 1; count < most; count++) {
		unit = regexp_unit(parser, 0);
		if (unit < '0' || unit > '7')
			break;
		value = value * 8U + (uint32_t)(unit - '0');
		parser->position++;
	}

	/* The value. */
	return value;
}

/* Parses a character class after its [. */
static int
regexp_parse_class(
	struct regexp_parser *parser,
	int32_t *result)
{
	struct regexp_class made;
	uint32_t range_first;
	uint32_t low;
	uint32_t high;
	int32_t node;
	int32_t unit;
	int32_t next;
	int low_set;
	int high_set;
	int error;

	/* [^ negates the class. */
	parser->position++;
	memset(&made, 0, sizeof(made));
	unit = regexp_unit(parser, 0);
	if (unit == '^') {
		made.negated = 1;
		parser->position++;
	}

	/* The class's ranges start here in the table. */
	range_first = (uint32_t)parser->ranges.count;

	/* Each atom or range up to the ]. */
	for (;;) {
		unit = regexp_unit(parser, 0);
		if (unit < 0)
			return regexp_fail(parser, "a '[' has no ']' after it");
		if (unit == ']')
			break;
		error = regexp_parse_class_atom(parser, &low, &low_set);
		if (error != 0)
			return error;

		/* A - between two atoms (not before the ]) makes a range. */
		unit = regexp_unit(parser, 0);
		next = regexp_unit(parser, 1);
		if (unit != '-' || next == ']' || next < 0) {
			if (low_set != 0) {
				error = regexp_add_atom_set(parser, low, low_set);
			} else {
				error = regexp_add_range(parser, low, low);
			}

			/* A failure to add the atom. */
			if (error != 0)
				return error;
			continue;
		}

		/* The - is taken; the range's other end follows. */
		parser->position++;
		error = regexp_parse_class_atom(parser, &high, &high_set);
		if (error != 0)
			return error;

		/* A class escape at either end: an error under u, the parts and a - without it (Annex B). */
		if (low_set || high_set) {
			if (parser->unicode)
				return regexp_fail(parser, "a class escape cannot be the end of a range");
			if (low_set != 0) {
				error = regexp_add_atom_set(parser, low, low_set);
			} else {
				error = regexp_add_range(parser, low, low);
			}

			/* The - itself, then the other end. */
			if (error == 0)
				error = regexp_add_range(parser, '-', '-');
			if (error == 0 && high_set != 0) {
				error = regexp_add_atom_set(parser, high, high_set);
			} else if (error == 0) {
				error = regexp_add_range(parser, high, high);
			}

			/* A failure to add the parts. */
			if (error != 0)
				return error;
			continue;
		}

		/* The range's ends in order. */
		if (low > high)
			return regexp_fail(parser, "a range in a class ends before it starts");
		error = regexp_add_range(parser, low, high);
		if (error != 0)
			return error;
	}

	/* The ] ends the class; its ranges sorted and merged. */
	parser->position++;
	error = regexp_finish_class(parser, range_first);
	if (error != 0)
		return error;
	made.range_first = range_first;
	made.range_count = (uint32_t)parser->ranges.count - range_first;
	error = wb_vector_push(&parser->classes, &made);
	if (error != 0)
		return error;

	/* Succeeded: the class's node. */
	error = regexp_node_new(parser, REGEXP_NODE_CLASS, &node);
	if (error != 0)
		return error;
	regexp_node(parser, node)->value = (uint32_t)(parser->classes.count - 1U);
	*result = node;
	return 0;
}

/*
 * Parses one atom of a class: a character, or a class escape (*set is 1
 * and *code_point its letter).
 */
static int
regexp_parse_class_atom(
	struct regexp_parser *parser,
	uint32_t *code_point,
	int *set)
{
	size_t size;
	int32_t unit;
	int32_t next;
	int error;

	/* A character that is not an escape. */
	*set = 0;
	unit = regexp_unit(parser, 0);
	if (unit != '\\') {
		*code_point = regexp_peek(parser, &size);
		parser->position += size;
		return 0;
	}

	/* An escape. */
	parser->position++;
	unit = regexp_unit(parser, 0);
	if (unit < 0)
		return regexp_fail(parser, "the pattern ends with a '\\'");
	switch (unit) {
	case 'd':
	case 'D':
	case 's':
	case 'S':
	case 'w':
	case 'W':
		/* A class escape. */
		parser->position++;
		*code_point = (uint32_t)unit;
		*set = 1;
		return 0;
	case 'p':
	case 'P':
		/* A Unicode property escape under u (*set is 2 and *code_point names the property); the letters without it. */
		if (parser->unicode) {
			*set = 2;
			return regexp_parse_property(parser, code_point);
		}

		break;
	case 'b':
		/* Backspace. */
		parser->position++;
		*code_point = 0x08;
		return 0;
	case '-':
		/* A - (under u too). */
		if (parser->unicode) {
			parser->position++;
			*code_point = '-';
			return 0;
		}

		break;
	case '0':
	case '1':
	case '2':
	case '3':
	case '4':
	case '5':
	case '6':
	case '7':
	case '8':
	case '9':
		/* NUL; without u (Annex B) a legacy octal escape, or 8 or 9 themselves. */
		next = regexp_unit(parser, 1);
		if (unit == '0' && (next < '0' || next > '9')) {
			parser->position++;
			*code_point = 0;
			return 0;
		}

		/* Under u only \0 is a digit escape. */
		if (parser->unicode)
			return regexp_fail(parser, "invalid class escape");
		if (unit >= '8') {
			parser->position++;
			*code_point = (uint32_t)unit;
			return 0;
		}

		/* A legacy octal escape. */
		*code_point = regexp_parse_legacy_octal(parser);
		return 0;
	case 'k':
		/* The letter k without u. */
		if (parser->unicode)
			return regexp_fail(parser, "this character cannot follow a '\\'");
		parser->position++;
		*code_point = 'k';
		return 0;
	default:
		break;
	}

	/* A character escape. */
	error = regexp_parse_character_escape(parser, 1, code_point);
	if (error != 0)
		return error;

	/* Succeeded: the character. */
	return 0;
}

/* Makes the node of one character. */
static int
regexp_char_node(
	struct regexp_parser *parser,
	uint32_t code_point,
	int32_t *result)
{
	int error;

	/* The node. */
	error = regexp_node_new(parser, REGEXP_NODE_CHAR, result);
	if (error != 0)
		return error;

	/* Succeeded: it holds the character. */
	regexp_node(parser, *result)->value = code_point;
	return 0;
}

/* Makes the node of a class escape outside a class (\d, \D, \s, \S, \w, \W). */
static int
regexp_set_node(
	struct regexp_parser *parser,
	int letter,
	int32_t *result)
{
	uint32_t range_first;
	int error;

	/* The class of the escape's ranges. */
	range_first = (uint32_t)parser->ranges.count;
	error = regexp_add_set(parser, letter);
	if (error != 0)
		return error;

	/* Succeeded: the node. */
	return regexp_class_node(parser, range_first, result);
}

/* Makes the node of the class whose ranges (sorted and merged here) start at range_first in the table. */
static int
regexp_class_node(
	struct regexp_parser *parser,
	uint32_t range_first,
	int32_t *result)
{
	struct regexp_class made;
	int32_t node;
	int error;

	/* The class of the ranges. */
	memset(&made, 0, sizeof(made));
	error = regexp_finish_class(parser, range_first);
	if (error != 0)
		return error;
	made.range_first = range_first;
	made.range_count = (uint32_t)parser->ranges.count - range_first;
	error = wb_vector_push(&parser->classes, &made);
	if (error != 0)
		return error;

	/* Succeeded: the node. */
	error = regexp_node_new(parser, REGEXP_NODE_CLASS, &node);
	if (error != 0)
		return error;
	regexp_node(parser, node)->value = (uint32_t)(parser->classes.count - 1U);
	*result = node;
	return 0;
}

/* The bit of a property code (what regexp_parse_property gives) that says \P. */
#define REGEXP_PROPERTY_NEGATED	0x80000000U

/* The bit of a property code that says the property is one of strings (the index is in js_string_properties). */
#define REGEXP_PROPERTY_STRINGS	0x40000000U

/* The longest name or value of a property the parser reads. */
#define REGEXP_PROPERTY_NAME_MAX	48U

/* Tells whether a code unit may be in a property's name (a letter or _), or with digits, in its value. */
static int
regexp_property_char(
	int32_t unit,
	int digits)
{
	if ((unit >= 'a' && unit <= 'z') || (unit >= 'A' && unit <= 'Z') || unit == '_')
		return 1;
	if (digits && unit >= '0' && unit <= '9')
		return 1;
	return 0;
}

/*
 * Reads a property's name or value (up to the = or the }) into text.
 * Returns the length, or 0 when there is none or it is too long.
 */
static size_t
regexp_read_property_text(
	struct regexp_parser *parser,
	int digits,
	char *text)
{
	size_t length;
	int32_t unit;

	length = 0;
	for (;;) {
		unit = regexp_unit(parser, 0);
		if (unit < 0 || !regexp_property_char(unit, digits))
			break;
		if (length >= REGEXP_PROPERTY_NAME_MAX)
			return 0;
		text[length] = (char)unit;
		length++;
		parser->position++;
	}

	/* The text, ended. */
	text[length] = '\0';
	return length;
}

/*
 * Parses a property escape from the p or P after the \ (under u): sets *code to the
 * property's index in the table (with REGEXP_PROPERTY_NEGATED for \P).  Its name is a
 * binary property or a General_Category value, or General_Category, Script or Script_Extensions
 * (or their short names), an = and a value, all spelled exactly; anything else is an error.
 * Under v a lone name may also be one of a property of strings (REGEXP_PROPERTY_STRINGS is set
 * in the code, and there is no \P of it).
 */
static int
regexp_parse_property(
	struct regexp_parser *parser,
	uint32_t *code)
{
	char name[REGEXP_PROPERTY_NAME_MAX + 1U];
	char value[REGEXP_PROPERTY_NAME_MAX + 1U];
	const struct js_property *property;
	uint32_t kind;
	size_t length;
	size_t index;
	int negated;

	/* The p or P, and the { after it. */
	negated = 0;
	if (regexp_unit(parser, 0) == 'P')
		negated = 1;
	parser->position++;
	if (regexp_unit(parser, 0) != '{')
		return regexp_fail(parser, "'\\p' or '\\P' names no known property");
	parser->position++;

	/* A name (with digits, a lone value may have them; the name before an = may not). */
	length = regexp_read_property_text(parser, 1, name);
	if (length == 0)
		return regexp_fail(parser, "'\\p' or '\\P' names no known property");

	/* The name and a value, or a lone value. */
	if (regexp_unit(parser, 0) == '=') {
		parser->position++;
		if (!regexp_property_char(name[0], 0) || strpbrk(name, "0123456789") != NULL)
			return regexp_fail(parser, "'\\p' or '\\P' names no known property");
		length = regexp_read_property_text(parser, 1, value);
		if (length == 0)
			return regexp_fail(parser, "'\\p' or '\\P' names no known property");
		if (strcmp(name, "General_Category") == 0 || strcmp(name, "gc") == 0) {
			kind = JS_PROPERTY_GENERAL_CATEGORY;
		} else if (strcmp(name, "Script") == 0 || strcmp(name, "sc") == 0) {
			kind = JS_PROPERTY_SCRIPT;
		} else if (strcmp(name, "Script_Extensions") == 0 || strcmp(name, "scx") == 0) {
			kind = JS_PROPERTY_SCRIPT_EXTENSIONS;
		} else {
			return regexp_fail(parser, "'\\p' or '\\P' names no known property");
		}

		property = js_unicode_property(kind, value);
	} else {
		property = js_unicode_property(JS_PROPERTY_GENERAL_CATEGORY, name);
		if (property == NULL)
			property = js_unicode_property(JS_PROPERTY_BINARY, name);

		/* Under v, a name of a property of strings (which \P does not take). */
		if (property == NULL && parser->sets && !negated) {
			for (index = 0; index < js_string_property_count; index++) {
				if (strcmp(name, &js_string_property_names[js_string_properties[index].name]) != 0)
					continue;

				/* The }. */
				if (regexp_unit(parser, 0) != '}')
					return regexp_fail(parser, "'\\p' or '\\P' names no known property");
				parser->position++;

				/* Succeeded: the property of strings. */
				*code = (uint32_t)index | REGEXP_PROPERTY_STRINGS;
				return 0;
			}
		}
	}

	/* A name the tables do not have. */
	if (property == NULL)
		return regexp_fail(parser, "'\\p' or '\\P' names no known property");

	/* The }. */
	if (regexp_unit(parser, 0) != '}')
		return regexp_fail(parser, "'\\p' or '\\P' names no known property");
	parser->position++;

	/* Succeeded: the property. */
	*code = (uint32_t)(property - js_properties);
	if (negated)
		*code |= REGEXP_PROPERTY_NEGATED;
	return 0;
}

/* Finds a property of a kind by its exact name (a binary search of the sorted table), or NULL. */
const struct js_property *
js_unicode_property(
	uint32_t kind,
	const char *name)
{
	size_t low;
	size_t high;
	size_t middle;
	int order;

	/* The table is sorted by kind, then name. */
	low = 0;
	high = js_property_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		order = 0;
		if (kind < js_properties[middle].kind) {
			order = -1;
		} else if (kind > js_properties[middle].kind) {
			order = 1;
		} else {
			order = strcmp(name, &js_property_names[js_properties[middle].name]);
		}

		/* The half the name is in. */
		if (order < 0) {
			high = middle;
		} else if (order > 0) {
			low = middle + 1U;
		} else {
			return &js_properties[middle];
		}
	}

	/* No such name. */
	return NULL;
}

/* Tells whether a code point is in a property's set (a binary search of its sorted ranges). */
int
js_unicode_property_has(
	const struct js_property *property,
	uint32_t code_point)
{
	const struct js_property_range *range;
	size_t low;
	size_t high;
	size_t middle;

	/* The range that would hold the code point. */
	low = 0;
	high = property->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		range = &js_property_ranges[property->first + middle];
		if (code_point < range->first)
			high = middle;
		else if (code_point > range->last)
			low = middle + 1U;
		else
			return 1;
	}
	return 0;
}

/* Makes the node of a property escape outside a class. */
static int
regexp_property_node(
	struct regexp_parser *parser,
	uint32_t code,
	int32_t *result)
{
	uint32_t range_first;
	int error;

	/* The class of the property's ranges. */
	range_first = (uint32_t)parser->ranges.count;
	error = regexp_add_property(parser, code);
	if (error != 0)
		return error;

	/* Succeeded: the node. */
	return regexp_class_node(parser, range_first, result);
}

/* Adds the atom of a class (set is 1 for a \d-like escape, 2 for a property) to the class being built. */
static int
regexp_add_atom_set(
	struct regexp_parser *parser,
	uint32_t code,
	int set)
{
	if (set == 2)
		return regexp_add_property(parser, code);
	return regexp_add_set(parser, (int)code);
}

/*
 * Tells whether the flags read a pattern and its input as code points (u
 * or v) and not as code units.
 */
static int
regexp_is_unicode(
	unsigned flags)
{
	/* u. */
	if ((flags & JS_REGEXP_UNICODE) != 0)
		return 1;

	/* v. */
	if ((flags & JS_REGEXP_UNICODE_SETS) != 0)
		return 1;

	/* Neither: code units. */
	return 0;
}

/* Prepares an empty set (its strings, if any, refer to the points). */
static void
regexp_charset_init(
	struct regexp_charset *set,
	const struct wb_vector *points)
{
	/* No ranges or strings yet. */
	wb_vector_init(&set->ranges, sizeof(struct regexp_range));
	wb_vector_init(&set->strings, sizeof(struct regexp_string));
	set->points = points;
	set->may_contain_strings = 0;
}

/* Frees a set's ranges and strings. */
static void
regexp_charset_release(
	struct regexp_charset *set)
{
	/* They go; the set is empty again. */
	wb_vector_release(&set->ranges);
	wb_vector_release(&set->strings);
}

/* Adds a range at the end of a set (the set is sorted and merged again by regexp_charset_normalize). */
static int
regexp_charset_add(
	struct regexp_charset *set,
	uint32_t first,
	uint32_t last)
{
	struct regexp_range range;
	int error;

	/* The range at the end. */
	range.first = first;
	range.last = last;
	error = wb_vector_push(&set->ranges, &range);
	if (error != 0)
		return error;

	/* Succeeded: the range is added. */
	return 0;
}

/* Sorts a set's ranges and merges those that overlap or touch. */
static void
regexp_charset_normalize(
	struct regexp_charset *set)
{
	struct regexp_range *ranges;
	size_t count;

	/* Nothing to merge in fewer than two. */
	count = set->ranges.count;
	if (count < 2U)
		return;

	/* The merged ranges are the set. */
	ranges = set->ranges.items;
	set->ranges.count = regexp_merge_ranges(ranges, count);
}

/* Tells whether a set holds a code point (a binary search of its sorted ranges). */
static int
regexp_charset_has(
	const struct regexp_charset *set,
	uint32_t code_point)
{
	const struct regexp_range *ranges;
	size_t low;
	size_t high;
	size_t middle;

	/* The half of the ranges the code point can be in, again and again. */
	ranges = set->ranges.items;
	low = 0;
	high = set->ranges.count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (code_point < ranges[middle].first) {
			high = middle;
		} else if (code_point > ranges[middle].last) {
			low = middle + 1U;
		} else {
			return 1;
		}
	}

	/* In no range. */
	return 0;
}

/*
 * Replaces the left set with its union with, its intersection with or its
 * difference from the right set (both sorted and merged).
 */
static int
regexp_charset_combine(
	struct regexp_charset *left,
	const struct regexp_charset *right,
	int operation)
{
	int error;

	/* The ranges, then the strings. */
	error = regexp_charset_combine_ranges(left, right, operation);
	if (error != 0)
		return error;
	error = regexp_charset_combine_strings(left, right, operation);
	if (error != 0)
		return error;

	/* Succeeded: the combined set. */
	return 0;
}

/* Combines the ranges of two sets (the left set's ranges are replaced). */
static int
regexp_charset_combine_ranges(
	struct regexp_charset *left,
	const struct regexp_charset *right,
	int operation)
{
	struct regexp_charset made;
	const struct regexp_range *a;
	const struct regexp_range *b;
	size_t a_count;
	size_t b_count;
	size_t i;
	size_t j;
	size_t k;
	uint32_t first;
	uint32_t last;
	uint32_t start;
	int error;

	/* The two sets' ranges. */
	a = left->ranges.items;
	a_count = left->ranges.count;
	b = right->ranges.items;
	b_count = right->ranges.count;

	/* A union: the right ranges join the left, and the whole is merged. */
	error = 0;
	if (operation == REGEXP_SET_UNION) {
		for (j = 0; j < b_count; j++) {
			error = regexp_charset_add(left, b[j].first, b[j].last);
			if (error != 0)
				return error;
		}

		/* Succeeded: the merged union. */
		regexp_charset_normalize(left);
		return 0;
	}

	/* An intersection: where one range of each set overlap. */
	regexp_charset_init(&made, left->points);
	if (operation == REGEXP_SET_INTERSECT) {
		i = 0;
		j = 0;
		while (error == 0 && i < a_count && j < b_count) {
			first = a[i].first;
			if (b[j].first > first)
				first = b[j].first;
			last = a[i].last;
			if (b[j].last < last)
				last = b[j].last;
			if (first <= last)
				error = regexp_charset_add(&made, first, last);

			/* The range that ends first is done with. */
			if (a[i].last < b[j].last) {
				i++;
			} else {
				j++;
			}
		}
	} else {
		/* A difference: each left range with the right ranges cut out of it. */
		j = 0;
		for (i = 0; error == 0 && i < a_count; i++) {
			start = a[i].first;
			last = a[i].last;

			/* The right ranges that end before this one starts cannot touch it. */
			while (j < b_count && b[j].last < start)
				j++;

			/* The right ranges inside it cut it into pieces. */
			for (k = j; error == 0 && k < b_count && b[k].first <= last; k++) {
				if (b[k].first > start)
					error = regexp_charset_add(&made, start, b[k].first - 1U);
				if (b[k].last >= last) {
					start = last + 1U;
					break;
				}

				/* The piece after this cut. */
				start = b[k].last + 1U;
			}

			/* What is left of the range. */
			if (error == 0 && start <= last)
				error = regexp_charset_add(&made, start, last);
		}
	}

	/* A failure to build the result. */
	if (error != 0) {
		regexp_charset_release(&made);
		return error;
	}

	/* Succeeded: the result takes the left set's ranges' place. */
	wb_vector_release(&left->ranges);
	left->ranges = made.ranges;
	wb_vector_release(&made.strings);
	return 0;
}

/* Replaces a set with the code points it does not hold (of all of them, 0 to 10FFFF). */
static int
regexp_charset_complement(
	struct regexp_charset *set)
{
	struct regexp_charset made;
	const struct regexp_range *ranges;
	size_t index;
	uint32_t next;
	int error;

	/* The gap before each range, and the gap after the last. */
	regexp_charset_init(&made, set->points);
	ranges = set->ranges.items;
	next = 0;
	error = 0;
	for (index = 0; error == 0 && index < set->ranges.count; index++) {
		if (ranges[index].first > next)
			error = regexp_charset_add(&made, next, ranges[index].first - 1U);
		next = ranges[index].last + 1U;
	}

	/* The last gap runs to the last code point. */
	if (error == 0 && next <= REGEXP_CODE_POINT_MAX)
		error = regexp_charset_add(&made, next, REGEXP_CODE_POINT_MAX);
	if (error != 0) {
		regexp_charset_release(&made);
		return error;
	}

	/* Succeeded: the gaps are the set (a complement holds no strings). */
	regexp_charset_release(set);
	*set = made;
	return 0;
}

/* Orders two strings by their code points (a string that is the start of the other comes first). */
static int
regexp_string_compare(
	const uint32_t *points,
	const struct regexp_string *left,
	const struct regexp_string *right)
{
	uint32_t length;
	uint32_t index;
	uint32_t a;
	uint32_t b;

	/* The first code point that differs. */
	length = left->length;
	if (right->length < length)
		length = right->length;
	for (index = 0; index < length; index++) {
		a = points[left->offset + index];
		b = points[right->offset + index];
		if (a < b)
			return -1;
		if (a > b)
			return 1;
	}

	/* The same start: the shorter string comes first. */
	if (left->length < right->length)
		return -1;
	if (left->length > right->length)
		return 1;
	return 0;
}

/* Sorts strings by their code points (a merge sort, which needs no state beside the points). */
static int
regexp_sort_strings(
	const uint32_t *points,
	struct regexp_string *items,
	size_t count)
{
	struct regexp_string *buffer;
	struct regexp_string *from;
	struct regexp_string *to;
	struct regexp_string *swap;
	size_t width;
	size_t low;
	size_t middle;
	size_t high;
	size_t i;
	size_t j;
	size_t k;

	/* Nothing to sort in fewer than two. */
	if (count < 2U)
		return 0;
	buffer = malloc(count * sizeof(*buffer));
	if (buffer == NULL)
		return ENOMEM;

	/* Runs of 1, 2, 4... strings, merged in pairs from one array into the other. */
	from = items;
	to = buffer;
	for (width = 1; width < count; width *= 2U) {
		for (low = 0; low < count; low += 2U * width) {
			middle = low + width;
			if (middle > count)
				middle = count;
			high = low + 2U * width;
			if (high > count)
				high = count;
			i = low;
			j = middle;
			for (k = low; k < high; k++) {
				if (i < middle && (j >= high || regexp_string_compare(points, &from[i], &from[j]) <= 0)) {
					to[k] = from[i];
					i++;
				} else {
					to[k] = from[j];
					j++;
				}
			}
		}

		/* The merged runs are the next round's input. */
		swap = from;
		from = to;
		to = swap;
	}

	/* The sorted strings are in the buffer when an odd number of rounds went. */
	if (from != items)
		memcpy(items, from, count * sizeof(*items));
	free(buffer);

	/* Succeeded: sorted. */
	return 0;
}

/* Adds a string (a slice of the points) at the end of a set's strings (regexp_charset_normalize_strings sorts them). */
static int
regexp_charset_add_string(
	struct regexp_charset *set,
	uint32_t offset,
	uint32_t length)
{
	struct regexp_string string;
	int error;

	/* The string at the end. */
	string.offset = offset;
	string.length = length;
	error = wb_vector_push(&set->strings, &string);
	if (error != 0)
		return error;

	/* Succeeded: the string is added. */
	return 0;
}

/* Sorts a set's strings and drops the repeats. */
static int
regexp_charset_normalize_strings(
	struct regexp_charset *set)
{
	const uint32_t *points;
	struct regexp_string *strings;
	size_t count;
	size_t read;
	size_t write;
	int error;

	/* Nothing to sort in fewer than two. */
	count = set->strings.count;
	if (count < 2U)
		return 0;

	/* Sorted by code points. */
	points = set->points->items;
	strings = set->strings.items;
	error = regexp_sort_strings(points, strings, count);
	if (error != 0)
		return error;

	/* A string equal to the one before it goes. */
	write = 0;
	for (read = 1; read < count; read++) {
		if (regexp_string_compare(points, &strings[write], &strings[read]) == 0)
			continue;
		write++;
		strings[write] = strings[read];
	}

	/* The distinct strings are the set's. */
	set->strings.count = write + 1U;
	return 0;
}

/* Combines the strings of two sets (the left set's strings are replaced). */
static int
regexp_charset_combine_strings(
	struct regexp_charset *left,
	const struct regexp_charset *right,
	int operation)
{
	struct wb_vector made;
	const uint32_t *points;
	const struct regexp_string *a;
	const struct regexp_string *b;
	size_t a_count;
	size_t b_count;
	size_t i;
	size_t j;
	int order;
	int keep;
	int error;

	/* No strings on either side: nothing changes. */
	a = left->strings.items;
	a_count = left->strings.count;
	b = right->strings.items;
	b_count = right->strings.count;
	if (a_count == 0 && b_count == 0)
		return 0;

	/* A subtraction or an intersection with no strings to subtract or keep needs no merge. */
	if (b_count == 0 && operation == REGEXP_SET_SUBTRACT)
		return 0;

	/* Both lists are sorted; they are walked together. */
	points = left->points->items;
	wb_vector_init(&made, sizeof(struct regexp_string));
	i = 0;
	j = 0;
	error = 0;
	while (error == 0 && (i < a_count || j < b_count)) {
		if (i >= a_count) {
			order = 1;
		} else if (j >= b_count) {
			order = -1;
		} else {
			order = regexp_string_compare(points, &a[i], &b[j]);
		}

		/* A string only on the left stays for a union and a subtraction; one only on the right joins a union; one on both stays for a union and an intersection. */
		keep = 0;
		if (order < 0 && (operation == REGEXP_SET_UNION || operation == REGEXP_SET_SUBTRACT))
			keep = 1;
		if (order > 0 && operation == REGEXP_SET_UNION)
			keep = 1;
		if (order == 0 && (operation == REGEXP_SET_UNION || operation == REGEXP_SET_INTERSECT))
			keep = 1;
		if (keep) {
			if (order > 0) {
				error = wb_vector_push(&made, &b[j]);
			} else {
				error = wb_vector_push(&made, &a[i]);
			}
		}

		/* The walk moves past the string (or both). */
		if (order <= 0)
			i++;
		if (order >= 0)
			j++;
	}

	/* A failure to build the result. */
	if (error != 0) {
		wb_vector_release(&made);
		return error;
	}

	/* Succeeded: the result takes the left set's strings' place. */
	wb_vector_release(&left->strings);
	left->strings = made;
	return 0;
}

/*
 * Parses a \q{...} string disjunction of a v class (at its \q): the strings
 * of one code point join the set's ranges, the others (and the empty string)
 * its strings, with their code points canonical when case does not matter.
 */
static int
regexp_parse_class_strings(
	struct regexp_parser *parser,
	struct regexp_charset *set)
{
	struct wb_vector *points;
	uint32_t code_point;
	uint32_t start;
	uint32_t length;
	int32_t unit;
	int fold;
	int error;

	/* The \q takes a { and a disjunction up to its }. */
	parser->position += 2U;
	unit = regexp_unit(parser, 0);
	if (unit != '{')
		return regexp_fail(parser, "'\\q' is not followed by '{'");
	parser->position++;
	fold = (parser->flags & JS_REGEXP_IGNORE_CASE) != 0;
	points = &parser->string_points;
	start = (uint32_t)points->count;
	length = 0;

	/* Each code point, up to the | or } that ends the string. */
	for (;;) {
		unit = regexp_unit(parser, 0);
		if (unit < 0)
			return regexp_fail(parser, "a '[' has no ']' after it");
		if (unit != '|' && unit != '}') {
			error = regexp_parse_set_character(parser, &code_point);
			if (error != 0)
				return error;
			if (fold)
				code_point = regexp_canonicalize(code_point, 1);
			error = wb_vector_push(points, &code_point);
			if (error != 0)
				return error;
			length++;
			continue;
		}

		/* A string of one code point is a member like any character; any other is a string of its own. */
		if (length == 1U) {
			code_point = *(const uint32_t *)wb_vector_at(points, start);
			error = regexp_charset_add(set, code_point, code_point);
			points->count = start;
		} else {
			error = regexp_charset_add_string(set, start, length);
			set->may_contain_strings = 1;
		}

		/* A failure to add it. */
		if (error != 0)
			return error;

		/* The } ends the disjunction; the | starts another string. */
		parser->position++;
		if (unit == '}')
			break;
		start = (uint32_t)points->count;
		length = 0;
	}

	/* The members, as the set's sorted ranges and strings. */
	regexp_charset_normalize(set);
	error = regexp_charset_normalize_strings(set);
	if (error != 0)
		return error;

	/* Succeeded: the set. */
	return 0;
}

/*
 * Adds, to a set, the canonical form of each member that case folding
 * changes (under v and i a class holds canonical characters, and a match
 * looks for the input's canonical character in it).  Only the characters
 * a case table maps can change, so those are the ones tried.
 */
static int
regexp_charset_fold(
	struct regexp_charset *set)
{
	struct regexp_charset extra;
	int error;

	/* An empty set has nothing to fold. */
	if (set->ranges.count == 0)
		return 0;

	/* The canonical forms of the members that change, from the tables. */
	regexp_charset_init(&extra, set->points);
	error = regexp_charset_fold_table(set, &extra, wb_case_upper, wb_case_upper_count);
	if (error == 0)
		error = regexp_charset_fold_table(set, &extra, wb_case_lower, wb_case_lower_count);
	if (error == 0)
		error = regexp_charset_fold_table(set, &extra, regexp_case_folding, REGEXP_CASE_FOLDING_COUNT);
	if (error == 0) {
		regexp_charset_normalize(&extra);
		error = regexp_charset_combine_ranges(set, &extra, REGEXP_SET_UNION);
	}

	/* The extra forms are in the set now (or the fold failed). */
	regexp_charset_release(&extra);
	if (error != 0)
		return error;

	/* Succeeded: the set holds the canonical forms too. */
	return 0;
}

/* Adds to extra the canonical form of each character of a case table that the set holds and that changes. */
static int
regexp_charset_fold_table(
	const struct regexp_charset *set,
	struct regexp_charset *extra,
	const struct wb_case_simple *table,
	size_t count)
{
	uint32_t code_point;
	uint32_t canonical;
	size_t index;
	int has;
	int error;

	/* Each character the table maps. */
	for (index = 0; index < count; index++) {
		code_point = table[index].code_point;
		has = regexp_charset_has(set, code_point);
		if (!has)
			continue;

		/* A character that is its own canonical form adds nothing. */
		canonical = regexp_canonicalize(code_point, 1);
		if (canonical == code_point)
			continue;
		error = regexp_charset_add(extra, canonical, canonical);
		if (error != 0)
			return error;
	}

	/* Succeeded: the canonical forms are in extra. */
	return 0;
}

/* Makes the set of the range first to last of a v class (with its canonical forms when case does not matter). */
static int
regexp_charset_range(
	struct regexp_parser *parser,
	struct regexp_charset *set,
	uint32_t first,
	uint32_t last)
{
	int error;

	/* The range. */
	wb_vector_clear(&set->ranges);
	error = regexp_charset_add(set, first, last);
	if (error != 0)
		return error;

	/* Its canonical forms. */
	if ((parser->flags & JS_REGEXP_IGNORE_CASE) != 0) {
		error = regexp_charset_fold(set);
		if (error != 0)
			return error;
	}

	/* Succeeded: the set. */
	return 0;
}

/* Keeps the ranges and strings of a property of strings that a set holds (the cache is not marked made when it cannot be kept whole). */
static void
regexp_charset_cache(
	struct regexp_parser *parser,
	struct regexp_string_cache *cache,
	const struct regexp_charset *set)
{
	size_t ranges_before;
	size_t strings_before;
	size_t index;
	const struct regexp_range *ranges;
	const struct regexp_string *strings;

	/* Pushed at the tables' ends; a failure takes what was pushed back. */
	ranges_before = parser->cache_ranges.count;
	strings_before = parser->cache_strings.count;
	ranges = set->ranges.items;
	for (index = 0; index < set->ranges.count; index++) {
		if (wb_vector_push(&parser->cache_ranges, &ranges[index]) != 0) {
			parser->cache_ranges.count = ranges_before;
			return;
		}
	}

	strings = set->strings.items;
	for (index = 0; index < set->strings.count; index++) {
		if (wb_vector_push(&parser->cache_strings, &strings[index]) != 0) {
			parser->cache_ranges.count = ranges_before;
			parser->cache_strings.count = strings_before;
			return;
		}
	}

	/* The cache. */
	memset(cache, 0, sizeof(*cache));
	cache->range_first = (uint32_t)ranges_before;
	cache->range_count = (uint32_t)set->ranges.count;
	cache->string_first = (uint32_t)strings_before;
	cache->string_count = (uint32_t)set->strings.count;
	cache->made = 1;
}

/* Compares two keys of the index by last code point (qsort), by the code point and then the string's index. */
static int
regexp_compare_back_keys(
	const void *left,
	const void *right)
{
	const struct regexp_back_key *a;
	const struct regexp_back_key *b;

	/* By the last code point. */
	a = left;
	b = right;
	if (a->key != b->key)
		return a->key < b->key ? -1 : 1;

	/* Then by the index. */
	if (a->index != b->index)
		return a->index < b->index ? -1 : 1;
	return 0;
}

/*
 * Adds to the index by last code point the strings of a slice of the string table: the
 * indexes (in the slice) of its strings, sorted by their last code point, which a match
 * backwards finds its strings by.  *first is where they begin in the index.
 */
static int
regexp_strings_back_index(
	struct regexp_parser *parser,
	uint32_t slice_first,
	uint32_t slice_count,
	uint32_t *first)
{
	struct regexp_back_key *keys;
	const struct regexp_string *strings;
	const uint32_t *points;
	uint32_t index;
	int error;

	/* Nothing to index in an empty slice. */
	*first = (uint32_t)parser->string_back.count;
	if (slice_count == 0)
		return 0;

	/* Each string by its last code point. */
	keys = malloc((size_t)slice_count * sizeof(*keys));
	if (keys == NULL)
		return ENOMEM;
	strings = (const struct regexp_string *)parser->strings.items + slice_first;
	points = parser->string_points.items;
	for (index = 0; index < slice_count; index++) {
		keys[index].key = points[strings[index].offset + strings[index].length - 1U];
		keys[index].index = index;
	}

	qsort(keys, slice_count, sizeof(*keys), regexp_compare_back_keys);

	/* The sorted indexes join the index. */
	for (index = 0; index < slice_count; index++) {
		error = wb_vector_push(&parser->string_back, &keys[index].index);
		if (error != 0) {
			parser->string_back.count = *first;
			free(keys);
			return error;
		}
	}

	/* Succeeded: the strings are indexed. */
	free(keys);
	return 0;
}

/*
 * Makes the set of a property of strings (an index of js_string_properties) under v: its
 * one-code-point members as ranges and its other strings (with their code points canonical
 * when case does not matter, as a \q's are).
 */
static int
regexp_charset_strings_leaf(
	struct regexp_parser *parser,
	struct regexp_charset *set,
	uint32_t index)
{
	const struct js_string_property *property;
	const struct js_property_range *range;
	struct wb_vector *points;
	struct regexp_string_cache *cache;
	const struct regexp_range *ranges;
	const struct regexp_string *strings;
	uint32_t code_point;
	uint32_t start;
	uint32_t end;
	uint32_t item;
	uint32_t number;
	int fold;
	int error;

	/* The members of one code point. */
	property = &js_string_properties[index];
	cache = index < REGEXP_STRING_CACHE_MAX ? &parser->string_cache[index] : NULL;
	fold = (parser->flags & JS_REGEXP_IGNORE_CASE) != 0;
	wb_vector_clear(&set->ranges);
	wb_vector_clear(&set->strings);

	/* Made before in the pattern with case mattering as it does here: its sorted ranges and strings again (made the other way, it is made afresh and not kept). */
	if (cache != NULL && cache->made && cache->fold != fold)
		cache = NULL;
	if (cache != NULL && cache->made) {
		ranges = parser->cache_ranges.items;
		for (item = 0; item < cache->range_count; item++) {
			error = wb_vector_push(&set->ranges, &ranges[cache->range_first + item]);
			if (error != 0)
				return error;
		}

		strings = parser->cache_strings.items;
		for (item = 0; item < cache->string_count; item++) {
			error = wb_vector_push(&set->strings, &strings[cache->string_first + item]);
			if (error != 0)
				return error;
		}

		set->may_contain_strings = 1;
		return 0;
	}

	for (item = 0; item < property->range_count; item++) {
		range = &js_property_ranges[property->range_first + item];
		error = regexp_charset_add(set, range->first, range->last);
		if (error != 0)
			return error;
	}

	/* The strings' code points join the parser's pool, and the strings the set. */
	points = &parser->string_points;
	for (number = 0; number < property->string_count; number++) {
		start = (uint32_t)points->count;
		end = js_property_string_offsets[property->string_first + number + 1U];
		for (item = js_property_string_offsets[property->string_first + number]; item < end; item++) {
			code_point = js_property_string_points[item];
			if (fold)
				code_point = regexp_canonicalize(code_point, 1);
			error = wb_vector_push(points, &code_point);
			if (error != 0)
				return error;
		}

		error = regexp_charset_add_string(set, start, (uint32_t)points->count - start);
		if (error != 0)
			return error;
	}

	/* Sorted, and with the canonical forms of the characters. */
	regexp_charset_normalize(set);
	error = regexp_charset_normalize_strings(set);
	if (error != 0)
		return error;
	if (fold) {
		error = regexp_charset_fold(set);
		if (error != 0)
			return error;
	}

	/* Kept for the next time the pattern has the property (the points it refers to only grow); a failure to keep it only means making it again. */
	if (cache != NULL) {
		regexp_charset_cache(parser, cache, set);
		cache->fold = fold;
	}

	/* Succeeded: the set, which the syntax says could hold strings. */
	set->may_contain_strings = 1;
	return 0;
}

/*
 * Makes the set of a class escape (kind 1, the code its letter) or a
 * property (kind 2, the code its index) under v.  The set is of the
 * escape's own characters with their canonical forms when case does not
 * matter, and for \D, \S, \W and \P the code points that are not in it.
 */
static int
regexp_charset_leaf(
	struct regexp_parser *parser,
	struct regexp_charset *set,
	int kind,
	uint32_t code)
{
	const struct regexp_range *range;
	uint32_t range_first;
	size_t index;
	int letter;
	int negated;
	int error;

	/* A property of strings: its characters and its strings. */
	if (kind == 2 && (code & REGEXP_PROPERTY_STRINGS) != 0)
		return regexp_charset_strings_leaf(parser, set, code & ~REGEXP_PROPERTY_STRINGS);

	/* The escape's own ranges, made at the table's end. */
	range_first = (uint32_t)parser->ranges.count;
	negated = 0;
	if (kind == 1) {
		letter = (int)code;
		if (letter == 'D' || letter == 'S' || letter == 'W') {
			negated = 1;
			letter = letter - 'A' + 'a';
		}

		error = regexp_add_set(parser, letter);
	} else {
		if ((code & REGEXP_PROPERTY_NEGATED) != 0)
			negated = 1;
		error = regexp_add_property(parser, code & ~REGEXP_PROPERTY_NEGATED);
	}

	/* A failure to make the ranges. */
	if (error != 0)
		return error;

	/* The ranges move to the set. */
	wb_vector_clear(&set->ranges);
	for (index = range_first; index < parser->ranges.count; index++) {
		range = wb_vector_at(&parser->ranges, index);
		error = regexp_charset_add(set, range->first, range->last);
		if (error != 0)
			return error;
	}

	/* The table is as it was. */
	parser->ranges.count = range_first;
	regexp_charset_normalize(set);

	/* The canonical forms are in before the complement is taken. */
	if ((parser->flags & JS_REGEXP_IGNORE_CASE) != 0) {
		error = regexp_charset_fold(set);
		if (error != 0)
			return error;
	}

	/* \D, \S, \W and \P are what the set lacks. */
	if (negated) {
		error = regexp_charset_complement(set);
		if (error != 0)
			return error;
	}

	/* Succeeded: the set. */
	return 0;
}

/* Makes the class of a set's ranges (in the table); gives its index. */
static int
regexp_charset_class(
	struct regexp_parser *parser,
	const struct regexp_charset *set,
	uint32_t *class_index)
{
	struct regexp_class made;
	const struct regexp_range *ranges;
	size_t index;
	int error;

	/* The set's ranges join the table. */
	memset(&made, 0, sizeof(made));
	made.range_first = (uint32_t)parser->ranges.count;
	ranges = set->ranges.items;
	for (index = 0; index < set->ranges.count; index++) {
		error = regexp_add_range(parser, ranges[index].first, ranges[index].last);
		if (error != 0)
			return error;
	}

	/* The class. */
	made.range_count = (uint32_t)set->ranges.count;
	error = wb_vector_push(&parser->classes, &made);
	if (error != 0)
		return error;

	/* Succeeded: the class's index. */
	*class_index = (uint32_t)(parser->classes.count - 1U);
	return 0;
}

/* Makes the node of a set: a class node, or a string set node when the set holds strings. */
static int
regexp_charset_node(
	struct regexp_parser *parser,
	const struct regexp_charset *set,
	int32_t *result)
{
	struct regexp_string_set made;
	struct regexp_string_cache *cache;
	const struct regexp_string *strings;
	const struct regexp_string *cached;
	uint32_t class_index;
	size_t index;
	int32_t node;
	int error;

	/* The class of the one-character members. */
	error = regexp_charset_class(parser, set, &class_index);
	if (error != 0)
		return error;

	/* A set without strings is a class. */
	if (set->strings.count == 0) {
		error = regexp_node_new(parser, REGEXP_NODE_CLASS, &node);
		if (error != 0)
			return error;
		regexp_node(parser, node)->value = class_index;
		*result = node;
		return 0;
	}

	/* The strings join the table (the empty one, which sorts first, is a flag), unless a set of these very strings has been made. */
	memset(&made, 0, sizeof(made));
	made.class_index = class_index;
	made.string_first = (uint32_t)parser->strings.count;
	strings = set->strings.items;
	cache = NULL;
	for (index = 0; index < REGEXP_STRING_CACHE_MAX; index++) {
		cache = &parser->string_cache[index];
		if (cache->made && cache->string_count == set->strings.count) {
			cached = (const struct regexp_string *)parser->cache_strings.items + cache->string_first;
			if (memcmp(cached, strings, set->strings.count * sizeof(*strings)) == 0)
				break;
		}

		cache = NULL;
	}

	if (cache != NULL && cache->has_slice) {
		made.has_empty = strings[0].length == 0;
		made.string_first = cache->slice_first;
		made.string_count = cache->slice_count;
		made.max_length = cache->max_length;
		made.back_first = cache->back_first;
	} else {
		for (index = 0; index < set->strings.count; index++) {
			if (strings[index].length == 0) {
				made.has_empty = 1;
				continue;
			}

			error = wb_vector_push(&parser->strings, &strings[index]);
			if (error != 0)
				return error;
			made.string_count++;
			if (strings[index].length > made.max_length)
				made.max_length = strings[index].length;
		}

		/* A match backwards finds them by their last code points. */
		error = regexp_strings_back_index(parser, made.string_first, made.string_count, &made.back_first);
		if (error != 0)
			return error;
		if (cache != NULL) {
			cache->has_slice = 1;
			cache->slice_first = made.string_first;
			cache->slice_count = made.string_count;
			cache->max_length = made.max_length;
			cache->back_first = made.back_first;
		}
	}

	/* The string set, and its node. */
	error = wb_vector_push(&parser->string_sets, &made);
	if (error != 0)
		return error;
	error = regexp_node_new(parser, REGEXP_NODE_STRING_SET, &node);
	if (error != 0)
		return error;
	regexp_node(parser, node)->value = (uint32_t)(parser->string_sets.count - 1U);

	/* Succeeded: the string set's node. */
	*result = node;
	return 0;
}

/* Makes the node of a class escape (kind 1) or a property (kind 2) outside a class under v. */
static int
regexp_sets_node(
	struct regexp_parser *parser,
	int kind,
	uint32_t code,
	int32_t *result)
{
	struct regexp_charset set;
	int error;

	/* The set of the escape, and its node. */
	regexp_charset_init(&set, &parser->string_points);
	error = regexp_charset_leaf(parser, &set, kind, code);
	if (error == 0)
		error = regexp_charset_node(parser, &set, result);
	regexp_charset_release(&set);
	if (error != 0)
		return error;

	/* Succeeded: the node. */
	return 0;
}

/* Parses a character class under v (at its [) into a node. */
static int
regexp_parse_class_v(
	struct regexp_parser *parser,
	int32_t *result)
{
	struct regexp_charset set;
	int error;

	/* The class's set, and its node. */
	regexp_charset_init(&set, &parser->string_points);
	error = regexp_parse_class_sets(parser, &set);
	if (error == 0)
		error = regexp_charset_node(parser, &set, result);
	regexp_charset_release(&set);
	if (error != 0)
		return error;

	/* Succeeded: the node. */
	return 0;
}

/*
 * Parses a class under v, from its [ to its ], into a set (nested classes
 * come through here again).  A [^ class is the set's complement.
 */
static int
regexp_parse_class_sets(
	struct regexp_parser *parser,
	struct regexp_charset *set)
{
	struct regexp_charset operand;
	int32_t unit;
	int negated;
	int deep;
	int error;

	/* Too deep a nesting is refused rather than run out of stack. */
	deep = regexp_is_deep(parser);
	if (deep)
		return regexp_fail(parser, "the pattern is nested too deeply");

	/* [^ negates the class. */
	parser->position++;
	negated = 0;
	unit = regexp_unit(parser, 0);
	if (unit == '^') {
		negated = 1;
		parser->position++;
	}

	/* What is in the class, up to the ]. */
	wb_vector_clear(&set->ranges);
	wb_vector_clear(&set->strings);
	regexp_charset_init(&operand, &parser->string_points);
	error = regexp_parse_class_contents(parser, set, &operand);
	regexp_charset_release(&operand);
	if (error != 0)
		return error;

	/* The ] ends the class. */
	parser->position++;
	if (negated) {
		/* A class that could hold strings has no complement. */
		if (set->may_contain_strings)
			return regexp_fail(parser, "a class that can match strings cannot be negated");
		error = regexp_charset_complement(set);
		if (error != 0)
			return error;
	}

	/* Succeeded: the set. */
	return 0;
}

/*
 * Parses what a v class holds, up to its ] (which stays): one run of
 * operands and ranges (a union), or operands joined by && (an
 * intersection) or by -- (a subtraction).  The two kinds of operator do
 * not mix in one class, and an operator's operands are not ranges.
 */
static int
regexp_parse_class_contents(
	struct regexp_parser *parser,
	struct regexp_charset *set,
	struct regexp_charset *operand)
{
	uint32_t code_point;
	uint32_t high;
	size_t count;
	int32_t unit;
	int32_t next;
	int operator;
	int mode;
	int first_range;
	int single;
	int may;
	int first_may;
	int union_may;
	int intersect_may;
	int error;

	/* Nothing is read yet, and no operator seen. */
	count = 0;
	mode = REGEXP_SET_NONE;
	first_range = 0;
	first_may = 0;
	union_may = 0;
	intersect_may = 1;

	/* Each operand, range or operator up to the ]. */
	for (;;) {
		unit = regexp_unit(parser, 0);
		next = regexp_unit(parser, 1);
		if (unit < 0)
			return regexp_fail(parser, "a '[' has no ']' after it");
		if (unit == ']')
			break;

		/* && and -- join operands. */
		operator = REGEXP_SET_NONE;
		if (unit == '&' && next == '&')
			operator = REGEXP_SET_INTERSECT;
		if (unit == '-' && next == '-')
			operator = REGEXP_SET_SUBTRACT;
		if (operator != REGEXP_SET_NONE) {
			/* An operator needs a first operand (not a range) and the same operator throughout. */
			if (count == 0)
				return regexp_fail(parser, "an operand is missing in a class");
			if (mode == REGEXP_SET_NONE) {
				if (count != 1U || first_range)
					return regexp_fail(parser, "misplaced operator in a class");
				mode = operator;
			} else if (mode != operator) {
				return regexp_fail(parser, "misplaced operator in a class");
			}

			/* No & may follow &&. */
			parser->position += 2U;
			unit = regexp_unit(parser, 0);
			if (operator == REGEXP_SET_INTERSECT && unit == '&')
				return regexp_fail(parser, "misplaced operator in a class");
			if (unit == ']')
				return regexp_fail(parser, "an operand is missing in a class");

			/* The right operand, which is no range. */
			error = regexp_parse_class_operand(parser, operand, &single, &code_point);
			if (error != 0)
				return error;
			if (single) {
				error = regexp_charset_range(parser, operand, code_point, code_point);
				if (error != 0)
					return error;
			}

			/* Whether the operand could hold strings, for the class's own answer. */
			may = operand->may_contain_strings;
			if (may) {
				union_may = 1;
			} else {
				intersect_may = 0;
			}

			/* The set takes the operator. */
			error = regexp_charset_combine(set, operand, operator);
			if (error != 0)
				return error;
			count++;
			continue;
		}

		/* After the operands of an operator only another operator or the ] may come. */
		if (mode == REGEXP_SET_INTERSECT || mode == REGEXP_SET_SUBTRACT)
			return regexp_fail(parser, "misplaced operator in a class");

		/* A second element makes a union. */
		if (count >= 1U)
			mode = REGEXP_SET_UNION;

		/* The element: an operand, or a range when a character is followed by a - that is no --. */
		error = regexp_parse_class_operand(parser, operand, &single, &code_point);
		if (error != 0)
			return error;
		if (single) {
			unit = regexp_unit(parser, 0);
			next = regexp_unit(parser, 1);
			if (unit == '-' && next != '-') {
				/* The - is taken; the range's other end follows. */
				parser->position++;
				error = regexp_parse_set_character(parser, &high);
				if (error != 0)
					return error;
				if (code_point > high)
					return regexp_fail(parser, "a range in a class ends before it starts");
				error = regexp_charset_range(parser, operand, code_point, high);
				if (count == 0)
					first_range = 1;
			} else {
				error = regexp_charset_range(parser, operand, code_point, code_point);
			}

			/* A failure to make the element's set. */
			if (error != 0)
				return error;
		}

		/* Whether the element could hold strings (the first one decides a subtraction). */
		may = operand->may_contain_strings;
		if (count == 0)
			first_may = may;
		if (may) {
			union_may = 1;
		} else {
			intersect_may = 0;
		}

		/* The element joins the set. */
		error = regexp_charset_combine(set, operand, REGEXP_SET_UNION);
		if (error != 0)
			return error;
		count++;
	}

	/* A union could hold strings when an element could, an intersection when all could, a subtraction when the first could. */
	if (mode == REGEXP_SET_INTERSECT) {
		set->may_contain_strings = intersect_may;
	} else if (mode == REGEXP_SET_SUBTRACT) {
		set->may_contain_strings = first_may;
	} else {
		set->may_contain_strings = union_may;
	}

	/* Succeeded: the set holds the class. */
	return 0;
}

/*
 * Parses one operand of a v class: a nested class, a class escape or a
 * \q{...} disjunction of strings (its set is made in *set), or a character (*single is 1 and *code_point the
 * character, the set left empty).
 */
static int
regexp_parse_class_operand(
	struct regexp_parser *parser,
	struct regexp_charset *set,
	int *single,
	uint32_t *code_point)
{
	uint32_t code;
	int32_t unit;
	int32_t letter;
	int error;

	/* The set starts empty, and holds no strings as far as the syntax says. */
	*single = 0;
	wb_vector_clear(&set->ranges);
	wb_vector_clear(&set->strings);
	set->may_contain_strings = 0;

	/* A nested class. */
	unit = regexp_unit(parser, 0);
	if (unit == '[') {
		error = regexp_parse_class_sets(parser, set);
		if (error != 0)
			return error;

		/* Succeeded: the nested class's set. */
		return 0;
	}

	/* A class escape or a property. */
	letter = regexp_unit(parser, 1);
	if (unit == '\\') {
		switch (letter) {
		case 'd':
		case 'D':
		case 's':
		case 'S':
		case 'w':
		case 'W':
			parser->position += 2U;
			error = regexp_charset_leaf(parser, set, 1, (uint32_t)letter);
			if (error != 0)
				return error;

			/* Succeeded: the escape's set. */
			return 0;
		case 'p':
		case 'P':
			parser->position++;
			error = regexp_parse_property(parser, &code);
			if (error != 0)
				return error;
			error = regexp_charset_leaf(parser, set, 2, code);
			if (error != 0)
				return error;

			/* Succeeded: the property's set. */
			return 0;
		case 'q':
			/* A disjunction of strings. */
			error = regexp_parse_class_strings(parser, set);
			if (error != 0)
				return error;

			/* Succeeded: the strings' set. */
			return 0;
		default:
			break;
		}
	}

	/* A character. */
	error = regexp_parse_set_character(parser, code_point);
	if (error != 0)
		return error;

	/* Succeeded: a character. */
	*single = 1;
	return 0;
}

/*
 * Parses one character of a v class (a ClassSetCharacter): one that is no
 * syntax character and does not start a doubled punctuator, or an escape
 * (a character escape, \b, or a backslash and a reserved punctuator).
 */
static int
regexp_parse_set_character(
	struct regexp_parser *parser,
	uint32_t *code_point)
{
	size_t size;
	int32_t unit;
	int32_t next;
	int error;

	/* The character, or the \ of an escape. */
	unit = regexp_unit(parser, 0);
	if (unit < 0)
		return regexp_fail(parser, "a '[' has no ']' after it");
	if (unit != '\\') {
		/* These characters have a meaning of their own in a class. */
		if (unit != 0 && unit < 0x80 && strchr("()[]{}/-\\|", unit) != NULL)
			return regexp_fail(parser, "this character needs a '\\' in a class");

		/* A punctuation character may not be doubled. */
		next = regexp_unit(parser, 1);
		if (unit != 0 && unit < 0x80 && next == unit && strchr("&!#$%*+,.:;<=>?@^`~", unit) != NULL)
			return regexp_fail(parser, "misplaced operator in a class");

		/* The character, a surrogate pair being one. */
		*code_point = regexp_peek(parser, &size);
		parser->position += size;

		/* Succeeded: the character. */
		return 0;
	}

	/* An escape. */
	parser->position++;
	unit = regexp_unit(parser, 0);
	if (unit < 0)
		return regexp_fail(parser, "the pattern ends with a '\\'");

	/* Backspace. */
	if (unit == 'b') {
		parser->position++;
		*code_point = 0x08;

		/* Succeeded: backspace. */
		return 0;
	}

	/* A punctuation character that may be escaped. */
	if (unit != 0 && unit < 0x80 && strchr("&-!#%,:;<=>@`~", unit) != NULL) {
		parser->position++;
		*code_point = (uint32_t)unit;

		/* Succeeded: the punctuation character. */
		return 0;
	}

	/* A digit: only \0 not followed by another digit is an escape. */
	if (unit >= '0' && unit <= '9') {
		next = regexp_unit(parser, 1);
		if (unit != '0' || (next >= '0' && next <= '9'))
			return regexp_fail(parser, "invalid class escape");
		parser->position++;
		*code_point = 0;

		/* Succeeded: NUL. */
		return 0;
	}

	/* Any other character escape. */
	error = regexp_parse_character_escape(parser, 1, code_point);
	if (error != 0)
		return error;

	/* Succeeded: the escaped character. */
	return 0;
}

/* Adds a property's ranges to the class being built, or for \P the ranges between them. */
static int
regexp_add_property(
	struct regexp_parser *parser,
	uint32_t code)
{
	const struct js_property *property;
	const struct js_property_range *range;
	uint32_t next;
	uint32_t index;
	int error;

	/* The property's slice of the table. */
	property = &js_properties[code & ~REGEXP_PROPERTY_NEGATED];
	next = 0;
	for (index = 0; index < property->count; index++) {
		range = &js_property_ranges[property->first + index];
		if ((code & REGEXP_PROPERTY_NEGATED) == 0) {
			error = regexp_add_range(parser, range->first, range->last);
			if (error != 0)
				return error;
			continue;
		}

		/* \P: the gap before this range. */
		if (range->first > next) {
			error = regexp_add_range(parser, next, range->first - 1U);
			if (error != 0)
				return error;
		}

		/* The next gap starts after this range. */
		next = range->last + 1U;
	}

	/* \P: the last gap runs to the last code point. */
	if ((code & REGEXP_PROPERTY_NEGATED) != 0 && next <= REGEXP_CODE_POINT_MAX) {
		error = regexp_add_range(parser, next, REGEXP_CODE_POINT_MAX);
		if (error != 0)
			return error;
	}

	/* Succeeded: the ranges are added. */
	return 0;
}

/* Adds a range to the class being built. */
static int
regexp_add_range(
	struct regexp_parser *parser,
	uint32_t first,
	uint32_t last)
{
	struct regexp_range range;
	int error;

	/* The range at the table's end. */
	range.first = first;
	range.last = last;
	error = wb_vector_push(&parser->ranges, &range);
	if (error != 0)
		return error;

	/* Succeeded: the range is added. */
	return 0;
}

/*
 * Adds a class escape's ranges to the class being built: \d, \s, \w, or
 * the ranges between them for \D, \S, \W.
 */
static int
regexp_add_set(
	struct regexp_parser *parser,
	int letter)
{
	struct regexp_range extra[2];
	const struct regexp_range *table;
	struct regexp_range sorted[16];
	size_t count;
	size_t index;
	uint32_t next;
	int negated;
	int error;

	/* The escape's own ranges (under u and i, \w takes ſ and the Kelvin sign too). */
	negated = 0;
	if (letter == 'D' || letter == 'S' || letter == 'W')
		negated = 1;
	count = 0;
	table = NULL;
	switch (letter) {
	case 'd':
	case 'D':
		table = regexp_digits;
		count = sizeof(regexp_digits) / sizeof(regexp_digits[0]);
		break;
	case 's':
	case 'S':
		table = regexp_spaces;
		count = sizeof(regexp_spaces) / sizeof(regexp_spaces[0]);
		break;
	default:
		table = regexp_words;
		count = sizeof(regexp_words) / sizeof(regexp_words[0]);
		break;
	}

	/* A copy that the Kelvin sign and long s can join. */
	memcpy(sorted, table, count * sizeof(sorted[0]));
	if ((letter == 'w' || letter == 'W') && parser->unicode && (parser->flags & JS_REGEXP_IGNORE_CASE) != 0) {
		extra[0].first = 0x017FU;
		extra[0].last = 0x017FU;
		extra[1].first = 0x212AU;
		extra[1].last = 0x212AU;
		sorted[count] = extra[0];
		sorted[count + 1U] = extra[1];
		count += 2U;
	}

	/* The escape itself: its ranges. */
	if (!negated) {
		for (index = 0; index < count; index++) {
			error = regexp_add_range(parser, sorted[index].first, sorted[index].last);
			if (error != 0)
				return error;
		}

		/* The escape's ranges are added. */
		return 0;
	}

	/* The negated one: the gaps between them (the ranges are sorted). */
	next = 0;
	for (index = 0; index < count; index++) {
		if (sorted[index].first > next) {
			error = regexp_add_range(parser, next, sorted[index].first - 1U);
			if (error != 0)
				return error;
		}

		/* The next gap starts after this range. */
		next = sorted[index].last + 1U;
	}

	/* The last gap runs to the last code point. */
	error = regexp_add_range(parser, next, REGEXP_CODE_POINT_MAX);
	if (error != 0)
		return error;

	/* Succeeded: the ranges are added. */
	return 0;
}

/*
 * Sorts and merges the ranges of the class being built (those from
 * range_first on).  When case does not matter the class takes the
 * canonical form of each member too, and a match looks for the input
 * character or its canonical form in it: two characters match when their
 * canonical forms are the same, and a canonical form is its own.
 */
static int
regexp_finish_class(
	struct regexp_parser *parser,
	uint32_t range_first)
{
	struct regexp_range *ranges;
	size_t count;
	int error;

	/* An empty class has nothing to sort or fold. */
	count = parser->ranges.count - range_first;
	if (count == 0)
		return 0;

	/* Sorted and merged. */
	ranges = wb_vector_at(&parser->ranges, range_first);
	parser->ranges.count = range_first + regexp_merge_ranges(ranges, count);
	if ((parser->flags & JS_REGEXP_IGNORE_CASE) == 0)
		return 0;

	/* The canonical forms (only a character a case table maps can change; without u, only by its uppercase), sorted in. */
	count = parser->ranges.count - range_first;
	error = regexp_fold_class(parser, range_first, count, wb_case_upper, wb_case_upper_count);
	if (error == 0 && parser->unicode)
		error = regexp_fold_class(parser, range_first, count, wb_case_lower, wb_case_lower_count);
	if (error == 0)
		error = regexp_fold_class(parser, range_first, count, regexp_case_folding, REGEXP_CASE_FOLDING_COUNT);
	if (error != 0)
		return error;
	ranges = wb_vector_at(&parser->ranges, range_first);
	parser->ranges.count = range_first + regexp_merge_ranges(ranges, parser->ranges.count - range_first);
	return 0;
}

/*
 * Adds, at the table's end, the canonical form of each character of a case
 * table that the class's first held (merged) ranges hold and that changes.
 * A character whose mapping is held needs nothing: without u its canonical
 * form is itself or that mapping, and under u it is the mapping's (but for
 * the dotted and dotless i), which is added when the mapping is reached.
 */
static int
regexp_fold_class(
	struct regexp_parser *parser,
	uint32_t range_first,
	size_t held,
	const struct wb_case_simple *table,
	size_t count)
{
	const struct regexp_range *ranges;
	uint32_t code_point;
	uint32_t mapping;
	uint32_t canonical;
	uint32_t last;
	size_t range;
	size_t index;
	int error;

	/* The table's characters in each range (both are sorted). */
	index = 0;
	for (range = 0; range < held; range++) {
		ranges = wb_vector_at(&parser->ranges, range_first);
		while (index < count && table[index].code_point < ranges[range].first)
			index++;
		last = ranges[range].last;
		for (; index < count && table[index].code_point <= last; index++) {
			/* A held mapping, or a canonical form that is the character or is held, adds nothing. */
			code_point = table[index].code_point;
			mapping = table[index].mapping;
			ranges = wb_vector_at(&parser->ranges, range_first);
			if (code_point != 0x0130U && code_point != 0x0131U && regexp_ranges_has(ranges, held, mapping))
				continue;
			canonical = regexp_canonicalize(code_point, parser->unicode);
			if (canonical == code_point || regexp_ranges_has(ranges, held, canonical))
				continue;
			error = regexp_add_range(parser, canonical, canonical);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the canonical forms are at the table's end. */
	return 0;
}

/* Sorts ranges by their first code point and merges those that overlap or touch; returns how many are left. */
static size_t
regexp_merge_ranges(
	struct regexp_range *ranges,
	size_t count)
{
	size_t read;
	size_t write;

	/* Sorted by their first code point. */
	qsort(ranges, count, sizeof(*ranges), regexp_compare_ranges);

	/* Overlapping and adjacent ranges become one. */
	write = 0;
	for (read = 1; read < count; read++) {
		if (ranges[read].first <= ranges[write].last + 1U) {
			if (ranges[read].last > ranges[write].last)
				ranges[write].last = ranges[read].last;
			continue;
		}

		/* A range that does not touch the last starts a new one. */
		write++;
		ranges[write] = ranges[read];
	}

	/* The merged ranges. */
	return write + 1U;
}

/* Orders two ranges by their first code point (qsort). */
static int
regexp_compare_ranges(
	const void *left,
	const void *right)
{
	const struct regexp_range *a;
	const struct regexp_range *b;

	/* The first code points. */
	a = left;
	b = right;
	if (a->first < b->first)
		return -1;
	if (a->first > b->first)
		return 1;

	/* The same start. */
	return 0;
}

/*
 * Resolves each named reference to its group's number, or to a sequence of
 * references to each group of a name several share; a name no group has is
 * an error.
 */
static int
regexp_resolve_names(
	struct regexp_parser *parser)
{
	struct regexp_name *name;
	int32_t reference;
	int32_t last;
	uint32_t capture;
	size_t index;
	size_t other;
	size_t found;
	int same;
	int error;

	/* Each named reference. */
	capture = 0;
	last = -1;
	for (index = 0; index < parser->nodes.count; index++) {
		if (regexp_node(parser, (int32_t)index)->kind != REGEXP_NODE_NAMED_BACKREF)
			continue;

		/* The groups of that name. */
		found = 0;
		for (other = 0; other < parser->names.count; other++) {
			name = wb_vector_at(&parser->names, other);
			if (name->length != regexp_node(parser, (int32_t)index)->name_length)
				continue;
			same = memcmp(&parser->name_units.data[name->offset],
			    &parser->name_units.data[regexp_node(parser, (int32_t)index)->name_offset], name->length * sizeof(uint16_t));
			if (same != 0)
				continue;
			found++;
			if (found == 1) {
				capture = name->capture;
				continue;
			}

			/* A second group: the reference becomes a sequence, starting with the first group's. */
			if (found == 2) {
				error = regexp_node_new(parser, REGEXP_NODE_BACKREF, &reference);
				if (error != 0)
					return error;
				regexp_node(parser, reference)->value = capture;
				regexp_node(parser, reference)->flags = regexp_node(parser, (int32_t)index)->flags;
				regexp_node(parser, (int32_t)index)->kind = REGEXP_NODE_SEQUENCE;
				regexp_node(parser, (int32_t)index)->first = reference;
				last = reference;
			}

			/* This group's reference ends the sequence. */
			error = regexp_node_new(parser, REGEXP_NODE_BACKREF, &reference);
			if (error != 0)
				return error;
			regexp_node(parser, reference)->value = name->capture;
			regexp_node(parser, reference)->flags = regexp_node(parser, (int32_t)index)->flags;
			regexp_node(parser, last)->next = reference;
			last = reference;
		}

		/* A reference to a name no group has, or to the one group of its name. */
		if (found == 0)
			return regexp_fail(parser, "'\\k' names a group that does not exist");
		if (found == 1) {
			regexp_node(parser, (int32_t)index)->kind = REGEXP_NODE_BACKREF;
			regexp_node(parser, (int32_t)index)->value = capture;
		}
	}

	/* Succeeded: every reference has its groups. */
	return 0;
}

/* Adds a word to the program being compiled. */
static int
regexp_emit(
	struct regexp_compiler *compiler,
	uint32_t word)
{
	int error;

	/* The word at the code's end. */
	error = wb_vector_push(&compiler->code, &word);
	if (error != 0)
		return error;

	/* Succeeded: the word is added. */
	return 0;
}

/* Reports where the next word of the program goes. */
static uint32_t
regexp_here(
	const struct regexp_compiler *compiler)
{
	/* The code's length. */
	return (uint32_t)compiler->code.count;
}

/* Fills a word emitted earlier in (a jump's target). */
static void
regexp_patch(
	struct regexp_compiler *compiler,
	uint32_t at,
	uint32_t value)
{
	uint32_t *word;

	/* The word in place. */
	word = wb_vector_at(&compiler->code, at);
	*word = value;
}

/* Compiles a node, forwards or (inside a lookbehind) backwards. */
static int
regexp_compile_node(
	struct regexp_compiler *compiler,
	int32_t index,
	int backward)
{
	const struct regexp_parser *parser;
	struct regexp_node node;
	uint32_t direction;
	uint32_t fold;
	uint32_t folding;
	uint32_t lines;
	uint32_t at;
	int error;

	/* The node's own copy (the vector does not move while compiling, but the copy is plain). */
	parser = compiler->parser;
	node = *regexp_node(parser, index);
	direction = 0;
	if (backward)
		direction = REGEXP_OP_BACKWARD;
	/* The flags where the node is: whether case matters, and whether ^ and $ see lines. */
	fold = 0;
	folding = 0;
	if ((node.flags & JS_REGEXP_IGNORE_CASE) != 0) {
		fold = 1;
		folding = REGEXP_OP_FOLD;
	}
	lines = 0;
	if ((node.flags & JS_REGEXP_MULTILINE) != 0)
		lines = REGEXP_OP_MULTILINE;

	/* Each kind of node. */
	error = 0;
	switch (node.kind) {
	case REGEXP_NODE_EMPTY:
		break;
	case REGEXP_NODE_CHAR:
		/* The character, canonical when case does not matter. */
		if (fold) {
			error = regexp_emit(compiler, REGEXP_OP_CHAR_FOLD | direction);
			if (error == 0)
				error = regexp_emit(compiler, regexp_canonicalize(node.value, parser->unicode));
		} else {
			error = regexp_emit(compiler, REGEXP_OP_CHAR | direction);
			if (error == 0)
				error = regexp_emit(compiler, node.value);
		}

		break;
	case REGEXP_NODE_ANY:
		/* Any character; under s line terminators too. */
		if ((node.flags & JS_REGEXP_DOT_ALL) != 0) {
			error = regexp_emit(compiler, REGEXP_OP_ANY_ALL | direction);
		} else {
			error = regexp_emit(compiler, REGEXP_OP_ANY | direction);
		}

		break;
	case REGEXP_NODE_CLASS:
		if (fold) {
			error = regexp_emit(compiler, REGEXP_OP_CLASS_FOLD | direction);
		} else {
			error = regexp_emit(compiler, REGEXP_OP_CLASS | direction);
		}

		/* The class it matches. */
		if (error == 0)
			error = regexp_emit(compiler, node.value);
		break;
	case REGEXP_NODE_STRING_SET:
		/* The strings of a set, or a character of it, or nothing. */
		error = regexp_emit(compiler, REGEXP_OP_STRING_SET | direction | folding);
		if (error == 0)
			error = regexp_emit(compiler, node.value);
		break;
	case REGEXP_NODE_SEQUENCE:
		error = regexp_compile_sequence(compiler, node.first, backward);
		break;
	case REGEXP_NODE_ALTERNATION:
		error = regexp_compile_alternation(compiler, node.first, backward);
		break;
	case REGEXP_NODE_GROUP:
		/* The capture's start and end around its body (the end first backwards). */
		error = regexp_emit(compiler, REGEXP_OP_SAVE);
		if (error == 0)
			error = regexp_emit(compiler, node.value * 2U + (uint32_t)backward);
		if (error == 0)
			error = regexp_compile_node(compiler, node.first, backward);
		if (error == 0)
			error = regexp_emit(compiler, REGEXP_OP_SAVE);
		if (error == 0)
			error = regexp_emit(compiler, node.value * 2U + (uint32_t)!backward);
		break;
	case REGEXP_NODE_BACKREF:
		error = regexp_emit(compiler, REGEXP_OP_BACKREF | direction | folding);
		if (error == 0)
			error = regexp_emit(compiler, node.value);
		break;
	case REGEXP_NODE_LINE_START:
		error = regexp_emit(compiler, REGEXP_OP_LINE_START | lines);
		break;
	case REGEXP_NODE_LINE_END:
		error = regexp_emit(compiler, REGEXP_OP_LINE_END | lines);
		break;
	case REGEXP_NODE_WORD_BOUNDARY:
		error = regexp_emit(compiler, REGEXP_OP_WORD_BOUNDARY | folding);
		break;
	case REGEXP_NODE_NOT_WORD_BOUNDARY:
		error = regexp_emit(compiler, REGEXP_OP_NOT_WORD_BOUNDARY | folding);
		break;
	case REGEXP_NODE_LOOK:
		/* The body between the lookaround and its end; a lookbehind's body matches backwards. */
		error = regexp_emit(compiler, REGEXP_OP_LOOK);
		if (error == 0)
			error = regexp_emit(compiler, node.value);
		at = regexp_here(compiler);
		if (error == 0)
			error = regexp_emit(compiler, 0);
		if (error == 0) {
			error = regexp_compile_node(
				compiler,
				node.first,
				node.value == REGEXP_LOOK_BEHIND || node.value == REGEXP_LOOK_NOT_BEHIND);
		}

		/* The lookaround's end, where its barrier sends a success. */
		if (error == 0)
			error = regexp_emit(compiler, REGEXP_OP_LOOK_END);
		if (error == 0)
			regexp_patch(compiler, at, regexp_here(compiler));
		break;
	case REGEXP_NODE_REPEAT:
		error = regexp_compile_repeat(compiler, &node, backward);
		break;
	default:
		error = EINVAL;
		break;
	}

	/* Reports a node that could not be compiled. */
	if (error != 0)
		return error;

	/* Succeeded: the node's code is emitted. */
	return 0;
}

/* Compiles a sequence's terms in order (backwards in reverse order). */
static int
regexp_compile_sequence(
	struct regexp_compiler *compiler,
	int32_t first,
	int backward)
{
	struct wb_vector terms;
	int32_t index;
	int32_t *term;
	size_t count;
	int error;

	/* Forwards: each term in order. */
	if (!backward) {
		for (index = first; index >= 0; index = regexp_node(compiler->parser, index)->next) {
			error = regexp_compile_node(compiler, index, 0);
			if (error != 0)
				return error;
		}

		/* The terms' code is emitted. */
		return 0;
	}

	/* Backwards: the terms gathered, then compiled from the last. */
	wb_vector_init(&terms, sizeof(int32_t));
	for (index = first; index >= 0; index = regexp_node(compiler->parser, index)->next) {
		error = wb_vector_push(&terms, &index);
		if (error != 0) {
			wb_vector_release(&terms);
			return error;
		}
	}

	/* The gathered terms from the last. */
	error = 0;
	for (count = terms.count; count > 0 && error == 0; count--) {
		term = wb_vector_at(&terms, count - 1U);
		error = regexp_compile_node(compiler, *term, 1);
	}

	/* The list goes. */
	wb_vector_release(&terms);
	if (error != 0)
		return error;

	/* Succeeded: the terms' code is emitted. */
	return 0;
}

/*
 * Compiles an alternation: each alternative but the last tried with a
 * choice to fall to the next, each jumping past the others when it
 * matched.
 */
static int
regexp_compile_alternation(
	struct regexp_compiler *compiler,
	int32_t first,
	int backward)
{
	struct wb_vector jumps;
	uint32_t *jump;
	uint32_t split;
	uint32_t end;
	int32_t index;
	int32_t next;
	size_t count;
	int error;

	/* Each alternative. */
	wb_vector_init(&jumps, sizeof(uint32_t));
	error = 0;
	for (index = first; index >= 0 && error == 0; index = next) {
		next = regexp_node(compiler->parser, index)->next;

		/* The last alternative has no choice after it. */
		if (next < 0) {
			error = regexp_compile_node(compiler, index, backward);
			break;
		}

		/* SPLIT here, next alternative; the alternative; a jump past the rest. */
		error = regexp_emit(compiler, REGEXP_OP_SPLIT);
		if (error == 0)
			error = regexp_emit(compiler, regexp_here(compiler) + 2U);
		split = regexp_here(compiler);
		if (error == 0)
			error = regexp_emit(compiler, 0);
		if (error == 0)
			error = regexp_compile_node(compiler, index, backward);
		if (error == 0)
			error = regexp_emit(compiler, REGEXP_OP_JUMP);
		end = regexp_here(compiler);
		if (error == 0)
			error = regexp_emit(compiler, 0);
		if (error == 0)
			error = wb_vector_push(&jumps, &end);
		if (error == 0)
			regexp_patch(compiler, split, regexp_here(compiler));
	}

	/* The jumps land after the last alternative. */
	for (count = 0; count < jumps.count && error == 0; count++) {
		jump = wb_vector_at(&jumps, count);
		regexp_patch(compiler, *jump, regexp_here(compiler));
	}

	/* The list goes. */
	wb_vector_release(&jumps);
	if (error != 0)
		return error;

	/* Succeeded: the alternation's code is emitted. */
	return 0;
}

/*
 * Compiles a repetition: a body that always consumes and holds no capture
 * as plain choices (?, *, +), any other with a counter (the body's
 * captures reset at each iteration, an empty iteration past the minimum
 * failing).
 */
static int
regexp_compile_repeat(
	struct regexp_compiler *compiler,
	const struct regexp_node *node,
	int backward)
{
	uint32_t head;
	uint32_t split;
	uint32_t exit;
	uint32_t counter;
	int empty;
	int simple;
	int kind;
	int error;

	/* No repetition at all matches nothing. */
	if (node->max == 0)
		return 0;

	/* The plain forms. */
	empty = regexp_can_be_empty(compiler->parser, node->first);
	simple = 0;
	if (!empty && node->capture_first == node->capture_end)
		simple = 1;
	if (simple && node->min == 0 && node->max == 1) {
		/* x?: the body or not, in the order greediness says. */
		error = regexp_emit(compiler, REGEXP_OP_SPLIT);
		split = regexp_here(compiler);
		if (error == 0)
			error = regexp_emit(compiler, 0);
		if (error == 0)
			error = regexp_emit(compiler, 0);
		if (error == 0)
			error = regexp_compile_node(compiler, node->first, backward);
		if (error != 0)
			return error;
		exit = regexp_here(compiler);
		if (node->greedy) {
			regexp_patch(compiler, split, split + 2U);
			regexp_patch(compiler, split + 1U, exit);
		} else {
			regexp_patch(compiler, split, exit);
			regexp_patch(compiler, split + 1U, split + 2U);
		}

		/* The optional body's code is emitted. */
		return 0;
	}

	/* x* and x+. */
	if (simple && node->max == REGEXP_INFINITY && node->min <= 1U) {
		/* x+ is x then x*; x* is a choice at the head of a loop. */
		error = 0;
		if (node->min == 1U)
			error = regexp_compile_node(compiler, node->first, backward);

		/* Forwards, x* of one character is one instruction that takes as many as it can (or, lazily, as few) at once. */
		kind = regexp_node(compiler->parser, node->first)->kind;
		if (error == 0 && !backward && (kind == REGEXP_NODE_CHAR || kind == REGEXP_NODE_ANY || kind == REGEXP_NODE_CLASS)) {
			if (node->greedy) {
				error = regexp_emit(compiler, REGEXP_OP_STAR);
			} else {
				error = regexp_emit(compiler, REGEXP_OP_STAR_LAZY);
			}
			head = regexp_here(compiler);
			if (error == 0)
				error = regexp_compile_node(compiler, node->first, 0);
			if (error == 0 && regexp_here(compiler) == head + 1U)
				error = regexp_emit(compiler, 0);
			return error;
		}

		head = regexp_here(compiler);
		if (error == 0)
			error = regexp_emit(compiler, REGEXP_OP_SPLIT);
		if (error == 0)
			error = regexp_emit(compiler, 0);
		if (error == 0)
			error = regexp_emit(compiler, 0);
		if (error == 0)
			error = regexp_compile_node(compiler, node->first, backward);
		if (error == 0)
			error = regexp_emit(compiler, REGEXP_OP_JUMP);
		if (error == 0)
			error = regexp_emit(compiler, head);
		if (error != 0)
			return error;
		exit = regexp_here(compiler);
		if (node->greedy) {
			regexp_patch(compiler, head + 1U, head + 3U);
			regexp_patch(compiler, head + 2U, exit);
		} else {
			regexp_patch(compiler, head + 1U, exit);
			regexp_patch(compiler, head + 2U, head + 3U);
		}

		/* The loop's code is emitted. */
		return 0;
	}

	/* The counted loop: INIT, then at its head REPEAT decides, ENTER starts an iteration, NEXT ends it. */
	counter = compiler->counters;
	compiler->counters++;
	error = regexp_emit(compiler, REGEXP_OP_REPEAT_INIT);
	if (error == 0)
		error = regexp_emit(compiler, counter);
	head = regexp_here(compiler);
	if (error == 0)
		error = regexp_emit(compiler, REGEXP_OP_REPEAT);
	if (error == 0)
		error = regexp_emit(compiler, counter);
	if (error == 0)
		error = regexp_emit(compiler, node->min);
	if (error == 0)
		error = regexp_emit(compiler, node->max);
	if (error == 0)
		error = regexp_emit(compiler, (uint32_t)node->greedy);
	if (error == 0)
		error = regexp_emit(compiler, 0);
	if (error == 0)
		error = regexp_emit(compiler, REGEXP_OP_REPEAT_ENTER);
	if (error == 0)
		error = regexp_emit(compiler, counter);
	if (error == 0)
		error = regexp_emit(compiler, node->capture_first * 2U);
	if (error == 0)
		error = regexp_emit(compiler, node->capture_end * 2U);
	if (error == 0)
		error = regexp_compile_node(compiler, node->first, backward);
	if (error == 0)
		error = regexp_emit(compiler, REGEXP_OP_REPEAT_NEXT);
	if (error == 0)
		error = regexp_emit(compiler, counter);
	if (error == 0)
		error = regexp_emit(compiler, node->min);
	if (error == 0)
		error = regexp_emit(compiler, head);
	if (error != 0)
		return error;

	/* Succeeded: REPEAT's exit is after the loop. */
	regexp_patch(compiler, head + 5U, regexp_here(compiler));
	return 0;
}

/* Tells whether a node can match without consuming a character. */
static int
regexp_can_be_empty(
	const struct regexp_parser *parser,
	int32_t index)
{
	const struct regexp_node *node;
	const struct regexp_string_set *set;
	int32_t child;
	int empty;

	/* Each kind of node. */
	node = regexp_node(parser, index);
	switch (node->kind) {
	case REGEXP_NODE_CHAR:
	case REGEXP_NODE_ANY:
	case REGEXP_NODE_CLASS:
		return 0;
	case REGEXP_NODE_SEQUENCE:
		/* Empty only when every term can be. */
		for (child = node->first; child >= 0; child = regexp_node(parser, child)->next) {
			empty = regexp_can_be_empty(parser, child);
			if (!empty)
				return 0;
		}

		/* Every term can match nothing. */
		return 1;
	case REGEXP_NODE_ALTERNATION:
		/* Empty when any alternative can be. */
		for (child = node->first; child >= 0; child = regexp_node(parser, child)->next) {
			empty = regexp_can_be_empty(parser, child);
			if (empty)
				return 1;
		}

		/* No alternative can match nothing. */
		return 0;
	case REGEXP_NODE_GROUP:
		empty = regexp_can_be_empty(parser, node->first);
		return empty;
	case REGEXP_NODE_REPEAT:
		if (node->min == 0)
			return 1;
		empty = regexp_can_be_empty(parser, node->first);
		return empty;
	case REGEXP_NODE_STRING_SET:
		/* Only when the empty string is a member. */
		set = wb_vector_at(&parser->string_sets, node->value);
		return set->has_empty;
	default:
		break;
	}

	/* Assertions, lookarounds, references and the empty node. */
	return 1;
}

/*
 * Finds a code unit every match must contain at or after where it starts
 * (-1 for none): a character outside alternatives, optional parts and
 * lookarounds (a lookbehind reads before the start).  Under i only an
 * ASCII character that is not a letter is taken, as no other character
 * folds to one.  Of a sequence's, the one least common in text is taken
 * (the last of equals).
 */
static int32_t
regexp_required_unit(
	const struct regexp_parser *parser,
	int32_t index)
{
	const struct regexp_node *node;
	int32_t child;
	int32_t found;
	int32_t unit;
	int found_rank;
	int rank;

	/* Each kind of node that holds a character for certain. */
	node = regexp_node(parser, index);
	switch (node->kind) {
	case REGEXP_NODE_CHAR:
		if (node->value > 0xFFFFU)
			return -1;
		if ((node->flags & JS_REGEXP_IGNORE_CASE) != 0) {
			if (node->value >= 0x80U || ((node->value | 0x20U) >= 'a' && (node->value | 0x20U) <= 'z'))
				return -1;
		}
		return (int32_t)node->value;
	case REGEXP_NODE_SEQUENCE:
		/* Letters, digits and spaces rank lowest, common punctuation next. */
		found = -1;
		found_rank = -1;
		for (child = node->first; child >= 0; child = regexp_node(parser, child)->next) {
			unit = regexp_required_unit(parser, child);
			if (unit < 0)
				continue;
			rank = 2;
			if (unit == ' ' || (unit >= '0' && unit <= '9') || ((unit | 0x20) >= 'a' && (unit | 0x20) <= 'z'))
				rank = 0;
			else if (unit > 0 && unit < 0x80 && strchr(".,-_/:;'\"()", (int)unit) != NULL)
				rank = 1;
			if (rank >= found_rank) {
				found = unit;
				found_rank = rank;
			}
		}
		return found;
	case REGEXP_NODE_GROUP:
		return regexp_required_unit(parser, node->first);
	case REGEXP_NODE_REPEAT:
		if (node->min == 0)
			return -1;
		return regexp_required_unit(parser, node->first);
	default:
		break;
	}

	/* Alternatives, optional parts, classes, lookarounds and the rest. */
	return -1;
}

/* Tells whether a character is a word character for \b and \B. */
static int
regexp_is_word_char(
	const struct js_regexp_program *program,
	uint32_t code_point,
	int fold)
{
	/* The ASCII letters, digits and _. */
	if ((code_point >= 'a' && code_point <= 'z') || (code_point >= 'A' && code_point <= 'Z'))
		return 1;
	if ((code_point >= '0' && code_point <= '9') || code_point == '_')
		return 1;

	/* Under u or v and i, ſ and the Kelvin sign, which fold into them. */
	if (regexp_is_unicode(program->flags) && fold) {
		if (code_point == 0x017FU || code_point == 0x212AU)
			return 1;
	}

	/* Anything else. */
	return 0;
}

/* Tells whether a character ends a line (., ^ and $ under m). */
static int
regexp_is_line_terminator(
	uint32_t code_point)
{
	/* LF, CR, LS and PS. */
	if (code_point == 0x0AU || code_point == 0x0DU)
		return 1;
	if (code_point == 0x2028U || code_point == 0x2029U)
		return 1;

	/* Anything else. */
	return 0;
}

/*
 * Canonicalizes a character for case-insensitive matching: under u a
 * simple case folding (the simple lowercase of the simple uppercase; the
 * dotted and dotless i fold to nothing else, and three characters without a
 * simple case mapping fold to another), otherwise the one-unit
 * uppercase (never from beyond ASCII into it).
 */
static uint32_t
regexp_canonicalize(
	uint32_t code_point,
	int unicode)
{
	uint32_t canonical;

	/* A unit below 256 from the table. */
	if (code_point < 256U)
		return regexp_narrow_case[code_point][unicode != 0];

	/* Any other worked out. */
	canonical = regexp_canonicalize_slow(code_point, unicode);
	return canonical;
}

/* Canonicalizes a character as regexp_canonicalize does, from the case tables. */
static uint32_t
regexp_canonicalize_slow(
	uint32_t code_point,
	int unicode)
{
	uint32_t mapped[WB_CASE_MAX];
	uint32_t upper;
	unsigned count;

	/* Under u: the simple folding. */
	if (unicode) {
		if (code_point == 0x0130U || code_point == 0x0131U)
			return code_point;
		code_point = regexp_simple_map(regexp_case_folding, REGEXP_CASE_FOLDING_COUNT, code_point);
		upper = regexp_simple_map(wb_case_upper, wb_case_upper_count, code_point);
		upper = regexp_simple_map(wb_case_lower, wb_case_lower_count, upper);
		return upper;
	}

	/* Otherwise the uppercase, when it is one unit and does not fall into ASCII from beyond it. */
	count = wb_case_map(code_point, 1, mapped);
	if (count != 1U || mapped[0] > 0xFFFFU)
		return code_point;
	if (code_point >= 0x80U && mapped[0] < 0x80U)
		return code_point;

	/* The uppercase. */
	return mapped[0];
}

/* Maps a code point by a table of simple case mappings (itself when the table has none). */
static uint32_t
regexp_simple_map(
	const struct wb_case_simple *table,
	size_t count,
	uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	/* A binary search of the sorted table. */
	low = 0;
	high = count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (table[middle].code_point == code_point)
			return table[middle].mapping;
		if (table[middle].code_point < code_point) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	/* No mapping. */
	return code_point;
}

/* Tells whether a class's ranges hold a code point (negation aside). */
static int
regexp_class_has(
	const struct js_regexp_program *program,
	uint32_t class_index,
	uint32_t code_point)
{
	const struct regexp_class *class;
	int has;

	/* A class without ranges holds nothing; a program of such classes alone has no table to point into. */
	class = &program->classes[class_index];
	if (class->range_count == 0)
		return 0;

	/* The class's sorted ranges. */
	has = regexp_ranges_has(&program->ranges[class->range_first], class->range_count, code_point);
	return has;
}

/* Tells whether sorted, merged ranges hold a code point. */
static int
regexp_ranges_has(
	const struct regexp_range *ranges,
	size_t count,
	uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	/* A binary search of the ranges. */
	low = 0;
	high = count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (code_point < ranges[middle].first) {
			high = middle;
		} else if (code_point > ranges[middle].last) {
			low = middle + 1U;
		} else {
			return 1;
		}
	}

	/* In no range. */
	return 0;
}

/*
 * Tells whether a class matches a character: when case does not matter,
 * the character or its canonical form in the ranges (which hold their
 * members' canonical forms too) counts.
 */
static int
regexp_class_matches(
	const struct js_regexp_program *program,
	uint32_t class_index,
	uint32_t code_point,
	int fold)
{
	const uint8_t *narrow;
	int has;

	/* A code unit below 256 is looked up in the class's table, made with the program's case rule. */
	if (code_point < 256U && fold == ((program->flags & JS_REGEXP_IGNORE_CASE) != 0)) {
		narrow = program->classes[class_index].narrow;
		return (narrow[code_point >> 3] >> (code_point & 7U)) & 1U;
	}

	/* Any other through the ranges. */
	has = regexp_class_lookup(program, class_index, code_point, fold);
	return has;
}

/* Tells whether a class matches a character, as regexp_class_matches does, through its ranges. */
static int
regexp_class_lookup(
	const struct js_regexp_program *program,
	uint32_t class_index,
	uint32_t code_point,
	int fold)
{
	uint32_t other;
	int has;

	/* Under v and i a class holds canonical characters only: the character's canonical form is the one to look for. */
	if (fold && (program->flags & JS_REGEXP_UNICODE_SETS) != 0) {
		other = regexp_canonicalize(code_point, 1);
		has = regexp_class_has(program, class_index, other);
		if (program->classes[class_index].negated) {
			if (has)
				return 0;
			return 1;
		}

		/* The set's answer. */
		return has;
	}

	/* The character itself, or its canonical form when case does not matter. */
	has = regexp_class_has(program, class_index, code_point);
	if (!has && fold) {
		other = regexp_canonicalize(code_point, regexp_is_unicode(program->flags));
		has = regexp_class_has(program, class_index, other);
	}

	/* A negated class matches what the ranges do not hold. */
	if (program->classes[class_index].negated) {
		if (has)
			return 0;
		return 1;
	}

	/* The ranges' answer. */
	return has;
}

/* Makes the table of the canonical forms of the code units below 256. */
static void
regexp_narrow_case_make(
	void *argument)
{
	uint32_t unit;

	/* Each unit's forms. */
	(void)argument;
	for (unit = 0; unit < 256U; unit++) {
		regexp_narrow_case[unit][0] = regexp_canonicalize_slow(unit, 0);
		regexp_narrow_case[unit][1] = regexp_canonicalize_slow(unit, 1);
	}
}

/* Fills every class's table of the code units below 256 it matches. */
static void
regexp_class_narrow(
	struct js_regexp_program *program)
{
	size_t index;

	/* Each class. */
	for (index = 0; index < program->class_count; index++)
		regexp_class_fill(program, (uint32_t)index);
}

/*
 * Fills a class's table of the code units below 256 it matches, as the
 * program's case rule asks: when case does not matter each unit is asked,
 * otherwise the ranges set the bits straight.  A class with no ranges
 * matches nothing (or, negated, everything) without its ranges being
 * looked at.
 */
static void
regexp_class_fill(
	struct js_regexp_program *program,
	uint32_t class_index)
{
	struct regexp_class *class;
	const struct regexp_range *range;
	uint32_t unit;
	uint32_t last;

	/* Nothing yet; a class with no ranges is never looked up. */
	class = &program->classes[class_index];
	memset(class->narrow, 0, sizeof(class->narrow));
	if (class->range_count == 0) {
		if (class->negated)
			memset(class->narrow, 0xFF, sizeof(class->narrow));
		return;
	}

	/* Case matters not: each unit asked. */
	if ((program->flags & JS_REGEXP_IGNORE_CASE) != 0) {
		for (unit = 0; unit < 256U; unit++) {
			if (regexp_class_lookup(program, class_index, unit, 1))
				class->narrow[unit >> 3] |= (uint8_t)(1U << (unit & 7U));
		}
		return;
	}

	/* Case matters: the ranges below 256. */
	for (range = &program->ranges[class->range_first]; range < &program->ranges[class->range_first + class->range_count]; range++) {
		if (range->first >= 256U)
			break;
		last = range->last;
		if (last > 255U)
			last = 255U;
		for (unit = range->first; unit <= last; unit++)
			class->narrow[unit >> 3] |= (uint8_t)(1U << (unit & 7U));
	}

	/* A negated class matches the others. */
	if (class->negated) {
		for (unit = 0; unit < 32U; unit++)
			class->narrow[unit] = (uint8_t)~class->narrow[unit];
	}
}

/* Tells whether an instruction that takes one character (CHAR to CLASS_FOLD) takes a character. */
static int
regexp_takes(
	const struct js_regexp_program *program,
	const uint32_t *words,
	uint32_t code_point)
{
	int present;

	/* What the instruction wants. */
	switch (words[0] & REGEXP_OP_MASK) {
	case REGEXP_OP_CHAR:
		return code_point == words[1];
	case REGEXP_OP_CHAR_FOLD:
		return regexp_canonicalize(code_point, regexp_is_unicode(program->flags)) == words[1];
	case REGEXP_OP_ANY:
		present = regexp_is_line_terminator(code_point);
		return !present;
	case REGEXP_OP_ANY_ALL:
		return 1;
	case REGEXP_OP_CLASS:
		present = regexp_class_matches(program, words[1], code_point, 0);
		return present;
	default:
		present = regexp_class_matches(program, words[1], code_point, 1);
		return present;
	}
}

/*
 * Takes as many characters as a character instruction takes, forwards from
 * a position and not past a limit (a pair of units that starts before it is
 * taken whole), and reports the position after them.  Latin-1 input is one
 * character a unit, so the common instructions are a plain loop over it.
 */
static size_t
regexp_star_scan(
	const struct js_regexp_program *program,
	const struct js_regexp_input *input,
	const uint32_t *words,
	size_t position,
	size_t limit)
{
	const unsigned char *latin1;
	const uint8_t *narrow;
	uint32_t code_point;
	uint32_t operation;
	size_t size;
	int present;

	/* Latin-1 units straight. */
	operation = words[0] & REGEXP_OP_MASK;
	if (limit > input->length)
		limit = input->length;
	if (input->units == NULL) {
		latin1 = input->latin1;
		switch (operation) {
		case REGEXP_OP_CHAR:
			while (position < limit && latin1[position] == words[1])
				position++;
			return position;
		case REGEXP_OP_ANY:
			while (position < limit && latin1[position] != 0x0AU && latin1[position] != 0x0DU)
				position++;
			return position;
		case REGEXP_OP_ANY_ALL:
			return limit;
		case REGEXP_OP_CLASS:
		case REGEXP_OP_CLASS_FOLD:
			/* The table was made with the program's case rule; an instruction with the other rule asks the ranges. */
			if ((operation == REGEXP_OP_CLASS_FOLD) != ((program->flags & JS_REGEXP_IGNORE_CASE) != 0))
				break;
			narrow = program->classes[words[1]].narrow;
			while (position < limit && ((narrow[latin1[position] >> 3] >> (latin1[position] & 7U)) & 1U) != 0)
				position++;
			return position;
		default:
			break;
		}
	}

	/* Each character as the matcher reads it. */
	while (position < limit) {
		present = regexp_read_at(program, input, position, 0, &code_point, &size);
		if (!present)
			break;
		present = regexp_takes(program, words, code_point);
		if (!present)
			break;
		position += size;
	}

	/* The position after the characters taken. */
	return position;
}

/* Reads a code unit of the input. */
static uint32_t
regexp_input_unit(
	const struct js_regexp_input *input,
	size_t index)
{
	/* UTF-16 or Latin-1. */
	if (input->units != NULL)
		return input->units[index];

	/* A Latin-1 byte is its code unit. */
	return input->latin1[index];
}

/*
 * Reads the character after the position (or before it, backwards): a
 * code unit, or under u a surrogate pair's code point; 0 at the input's
 * end (or start).
 */
static int
regexp_read(
	const struct regexp_matcher *matcher,
	int backward,
	uint32_t *code_point,
	size_t *size)
{
	int present;

	/* The character next to the matcher's position. */
	present = regexp_read_at(matcher->program, matcher->input, matcher->position, backward, code_point, size);
	return present;
}

/* Reads the character after a position of the input (or before it, backwards), as regexp_read does. */
static int
regexp_read_at(
	const struct js_regexp_program *program,
	const struct js_regexp_input *input,
	size_t position,
	int backward,
	uint32_t *code_point,
	size_t *size)
{
	uint32_t unit;
	uint32_t other;
	int unicode;

	/* The unit next to the position. */
	unicode = regexp_is_unicode(program->flags);
	if (!backward) {
		if (position >= input->length)
			return 0;
		unit = regexp_input_unit(input, position);
		*code_point = unit;
		*size = 1;

		/* Under u a lead surrogate and its trail are one character. */
		if (unicode && unit >= 0xD800U && unit <= 0xDBFFU && position + 1U < input->length) {
			other = regexp_input_unit(input, position + 1U);
			if (other >= 0xDC00U && other <= 0xDFFFU) {
				*code_point = 0x10000U + ((unit - 0xD800U) << 10) + (other - 0xDC00U);
				*size = 2;
			}
		}

		/* A character is there. */
		return 1;
	}

	/* Backwards: the unit before the position. */
	if (position == 0)
		return 0;
	unit = regexp_input_unit(input, position - 1U);
	*code_point = unit;
	*size = 1;

	/* Under u a trail surrogate after its lead is one character. */
	if (unicode && unit >= 0xDC00U && unit <= 0xDFFFU && position >= 2U) {
		other = regexp_input_unit(input, position - 2U);
		if (other >= 0xD800U && other <= 0xDBFFU) {
			*code_point = 0x10000U + ((other - 0xD800U) << 10) + (unit - 0xDC00U);
			*size = 2;
		}
	}

	/* A character is there. */
	return 1;
}

/* Pushes an entry on the matcher's stack, growing it; E2BIG past its limit. */
static int
regexp_push(
	struct regexp_matcher *matcher,
	uint32_t kind,
	uint32_t index,
	uint32_t extra,
	size_t value)
{
	struct regexp_frame *grown;
	size_t capacity;

	/* Room for one more. */
	if (matcher->depth == matcher->capacity) {
		if (matcher->capacity >= REGEXP_STACK_MAX)
			return E2BIG;
		capacity = matcher->capacity * 2U;
		if (matcher->stack == matcher->stack_inline) {
			grown = malloc(capacity * sizeof(*grown));
			if (grown == NULL)
				return ENOMEM;
			memcpy(grown, matcher->stack, matcher->depth * sizeof(*grown));
		} else {
			grown = realloc(matcher->stack, capacity * sizeof(*grown));
			if (grown == NULL)
				return ENOMEM;
		}
		matcher->stack = grown;
		matcher->capacity = capacity;
	}

	/* Succeeded: the entry is on top. */
	matcher->stack[matcher->depth].kind = kind;
	matcher->stack[matcher->depth].index = index;
	matcher->stack[matcher->depth].extra = extra;
	matcher->stack[matcher->depth].value = value;
	matcher->depth++;
	return 0;
}

/* Sets a capture slot, logging its old value for backtracking. */
static int
regexp_set_slot(
	struct regexp_matcher *matcher,
	uint32_t slot,
	size_t value)
{
	int error;

	/* The old value, then the new. */
	error = regexp_push(matcher, REGEXP_FRAME_SLOT, slot, 0, matcher->slots[slot]);
	if (error != 0)
		return error;

	/* Succeeded: the slot holds the value. */
	matcher->slots[slot] = value;
	return 0;
}

/* Runs one instruction; *outcome says whether to go on, fail back or stop with a match. */
static int
regexp_step(
	struct regexp_matcher *matcher,
	int *outcome)
{
	const struct js_regexp_program *program;
	const uint32_t *words;
	uint32_t operation;
	uint32_t code_point;
	uint32_t before;
	size_t before_position;
	size_t limit;
	size_t size;
	int backward;
	int present;
	int word_before;
	int word_after;
	int error;

	/* The instruction and its direction. */
	program = matcher->program;
	words = &program->code[matcher->pc];
	operation = words[0] & REGEXP_OP_MASK;
	backward = (words[0] & REGEXP_OP_BACKWARD) != 0;
	*outcome = REGEXP_GO;

	/* What the instruction does. */
	switch (operation) {
	case REGEXP_OP_CHAR:
	case REGEXP_OP_CHAR_FOLD:
	case REGEXP_OP_ANY:
	case REGEXP_OP_ANY_ALL:
	case REGEXP_OP_CLASS:
	case REGEXP_OP_CLASS_FOLD:
		/* A character must be there, and be what the instruction wants. */
		present = regexp_read(matcher, backward, &code_point, &size);
		if (present && operation == REGEXP_OP_CHAR) {
			present = code_point == words[1];
		} else if (present) {
			present = regexp_takes(program, words, code_point);
		}
		if (!present) {
			*outcome = REGEXP_FAIL;
			return 0;
		}

		/* The character is taken. */
		if (backward) {
			matcher->position -= size;
		} else {
			matcher->position += size;
		}

		/* The next instruction. */
		matcher->pc += 1U + regexp_operands[operation];
		return 0;
	case REGEXP_OP_LINE_START:
		/* The input's start, or under m after a line terminator. */
		if (matcher->position != 0) {
			if ((words[0] & REGEXP_OP_MULTILINE) == 0) {
				*outcome = REGEXP_FAIL;
				return 0;
			}

			/* Under m, the unit before must end a line. */
			before = regexp_input_unit(matcher->input, matcher->position - 1U);
			present = regexp_is_line_terminator(before);
			if (!present) {
				*outcome = REGEXP_FAIL;
				return 0;
			}
		}

		/* The next instruction. */
		matcher->pc++;
		return 0;
	case REGEXP_OP_LINE_END:
		/* The input's end, or under m before a line terminator. */
		if (matcher->position != matcher->input->length) {
			if ((words[0] & REGEXP_OP_MULTILINE) == 0) {
				*outcome = REGEXP_FAIL;
				return 0;
			}

			/* Under m, the unit after must end a line. */
			before = regexp_input_unit(matcher->input, matcher->position);
			present = regexp_is_line_terminator(before);
			if (!present) {
				*outcome = REGEXP_FAIL;
				return 0;
			}
		}

		/* The next instruction. */
		matcher->pc++;
		return 0;
	case REGEXP_OP_WORD_BOUNDARY:
	case REGEXP_OP_NOT_WORD_BOUNDARY:
		/* Whether a word character is on each side. */
		word_before = 0;
		if (matcher->position != 0) {
			before = regexp_input_unit(matcher->input, matcher->position - 1U);
			word_before = regexp_is_word_char(program, before, (words[0] & REGEXP_OP_FOLD) != 0);
		}

		/* The unit after the position. */
		word_after = 0;
		if (matcher->position < matcher->input->length) {
			before = regexp_input_unit(matcher->input, matcher->position);
			word_after = regexp_is_word_char(program, before, (words[0] & REGEXP_OP_FOLD) != 0);
		}

		/* A boundary is where the two sides differ. */
		if ((word_before != word_after) != (operation == REGEXP_OP_WORD_BOUNDARY)) {
			*outcome = REGEXP_FAIL;
			return 0;
		}

		/* The next instruction. */
		matcher->pc++;
		return 0;
	case REGEXP_OP_SPLIT:
		/* The first way now, the second on failure. */
		error = regexp_push(matcher, REGEXP_FRAME_CHOICE, words[2], 0, matcher->position);
		if (error != 0)
			return error;
		matcher->pc = words[1];
		return 0;
	case REGEXP_OP_JUMP:
		matcher->pc = words[1];
		return 0;
	case REGEXP_OP_SAVE:
		error = regexp_set_slot(matcher, words[1], matcher->position);
		if (error != 0)
			return error;
		matcher->pc += 2U;
		return 0;
	case REGEXP_OP_BACKREF:
		error = regexp_step_backref(matcher, words, outcome);
		return error;
	case REGEXP_OP_LOOK:
		/* The body runs above a barrier that remembers the position and where the lookaround ends. */
		error = regexp_push(matcher, REGEXP_FRAME_BARRIER, words[2], words[1], matcher->position);
		if (error != 0)
			return error;
		matcher->pc += 3U;
		return 0;
	case REGEXP_OP_LOOK_END:
		regexp_look_end(matcher, outcome);
		return 0;
	case REGEXP_OP_REPEAT_INIT:
	case REGEXP_OP_REPEAT:
	case REGEXP_OP_REPEAT_ENTER:
	case REGEXP_OP_REPEAT_NEXT:
		error = regexp_step_repeat(matcher, words, outcome);
		return error;
	case REGEXP_OP_MATCH:
		*outcome = REGEXP_MATCHED;
		return 0;
	case REGEXP_OP_STRING_SET:
		error = regexp_step_strings(matcher, words, outcome);
		return error;
	case REGEXP_OP_STAR:
		/* As many characters as are taken now; a failure gives them back one by one. */
		before_position = matcher->position;
		for (;;) {
			limit = matcher->position + (size_t)REGEXP_POLL_MASK + 1U;
			if (limit < matcher->position)
				limit = SIZE_MAX;
			size = regexp_star_scan(program, matcher->input, &words[1], matcher->position, limit);
			matcher->steps += size - matcher->position;
			matcher->position = size;

			/* A long run is cut so that the step limit and the poll still come now and then. */
			if (size < limit)
				break;
			if (matcher->steps > REGEXP_STEPS_MAX)
				return E2BIG;
			error = regexp_poll(matcher);
			if (error != 0)
				return error;
		}
		if (matcher->position != before_position) {
			error = regexp_push(matcher, REGEXP_FRAME_STAR, matcher->pc, (uint32_t)before_position, matcher->position);
			if (error != 0)
				return error;
		}
		matcher->pc += 3U;
		return 0;
	case REGEXP_OP_STAR_LAZY:
		/* None now; a failure takes one more. */
		error = regexp_push(matcher, REGEXP_FRAME_STAR_LAZY, matcher->pc, 0, matcher->position);
		if (error != 0)
			return error;
		matcher->pc += 3U;
		return 0;
	default:
		break;
	}

	/* An instruction the compiler never makes. */
	return EINVAL;
}

/*
 * Tells whether a string of a set is next to the position (before it,
 * backwards), its code points being the input's characters (canonically
 * when case does not matter); *units is how many code units it takes.
 */
static int
regexp_string_match(
	const struct regexp_matcher *matcher,
	const struct regexp_string *string,
	int backward,
	int fold,
	size_t *units)
{
	const struct js_regexp_program *program;
	size_t position;
	size_t size;
	uint32_t index;
	uint32_t want;
	uint32_t code_point;
	int present;

	/* Each code point, from the near end of the string in the direction of the match. */
	program = matcher->program;
	position = matcher->position;
	for (index = 0; index < string->length; index++) {
		if (backward) {
			want = program->string_points[string->offset + string->length - 1U - index];
		} else {
			want = program->string_points[string->offset + index];
		}

		/* The input's character must be it. */
		present = regexp_read_at(program, matcher->input, position, backward, &code_point, &size);
		if (!present)
			return 0;
		if (fold)
			code_point = regexp_canonicalize(code_point, 1);
		if (code_point != want)
			return 0;

		/* The next character. */
		if (backward) {
			position -= size;
		} else {
			position += size;
		}
	}

	/* Succeeded: the string is there. */
	if (backward) {
		*units = matcher->position - position;
	} else {
		*units = position - matcher->position;
	}

	return 1;
}

/* The code point a string of a set is found by: its first (by its position in the sorted strings), or, through the index by last code point, its last. */
static uint32_t
regexp_string_edge(
	const struct js_regexp_program *program,
	const struct regexp_string *strings,
	const uint32_t *back,
	size_t index)
{
	const struct regexp_string *string;

	/* Forwards the first code point of the index'th string. */
	if (back == NULL)
		return program->string_points[strings[index].offset];

	/* Backwards the last code point of the string the index'th entry names. */
	string = &strings[back[index]];
	return program->string_points[string->offset + string->length - 1U];
}

/*
 * Matches a set of strings: each string next to the position, the longest
 * first, then a character of the set's class, then the empty string.  The
 * longest that matches is taken, and the others are left as choice points
 * (the next longest on top).
 */
static int
regexp_step_strings(
	struct regexp_matcher *matcher,
	const uint32_t *words,
	int *outcome)
{
	const struct js_regexp_program *program;
	const struct regexp_string_set *set;
	const struct regexp_string *strings;
	const uint32_t *back;
	struct regexp_candidate *candidates;
	struct regexp_candidate swap;
	uint32_t code_point;
	uint32_t first;
	size_t count;
	size_t units;
	size_t size;
	size_t low;
	size_t high;
	size_t middle;
	size_t index;
	size_t other;
	size_t next;
	int backward;
	int fold;
	int present;
	int found;
	int error;

	/* The set, and the ways it matches, collected from the shortest. */
	program = matcher->program;
	set = &program->string_sets[words[1]];

	/* A set of the empty string alone has no strings, and the program may then have no table to point into. */
	strings = NULL;
	if (set->string_count != 0)
		strings = &program->strings[set->string_first];
	candidates = matcher->candidates;
	backward = (words[0] & REGEXP_OP_BACKWARD) != 0;
	fold = (words[0] & REGEXP_OP_FOLD) != 0;
	count = 0;

	/* The empty string. */
	if (set->has_empty) {
		candidates[count].length = 0;
		candidates[count].units = 0;
		count++;
	}

	/* A character of the class. */
	present = regexp_read(matcher, backward, &code_point, &size);
	if (present) {
		found = regexp_class_matches(program, set->class_index, code_point, fold);
		if (found) {
			candidates[count].length = 1;
			candidates[count].units = size;
			count++;
		}
	}

	/*
	 * The strings that start with the character (that end with it, backwards) are those of one
	 * run: forwards the strings are sorted by their code points, backwards the index by last code
	 * point is.
	 */
	low = 0;
	high = set->string_count;
	back = NULL;
	if (backward && set->string_count != 0)
		back = &program->string_back[set->back_first];
	if (!present || set->string_count == 0) {
		high = 0;
	} else {
		first = code_point;
		if (fold)
			first = regexp_canonicalize(code_point, 1);
		while (low < high) {
			middle = low + (high - low) / 2U;
			if (regexp_string_edge(program, strings, back, middle) < first) {
				low = middle + 1U;
			} else {
				high = middle;
			}
		}

		/* The run ends after the strings that start (end) with it. */
		high = low;
		while (high < set->string_count && regexp_string_edge(program, strings, back, high) == first)
			high++;
	}

	/* Each string to try that is there. */
	for (index = low; index < high; index++) {
		other = back != NULL ? back[index] : index;
		found = regexp_string_match(matcher, &strings[other], backward, fold, &units);
		if (!found)
			continue;
		candidates[count].length = strings[other].length;
		candidates[count].units = units;
		count++;
	}

	/* The candidates by their length, the shortest first. */
	for (index = 1; index < count; index++) {
		other = index;
		while (other > 0 && candidates[other - 1U].length > candidates[other].length) {
			swap = candidates[other - 1U];
			candidates[other - 1U] = candidates[other];
			candidates[other] = swap;
			other--;
		}
	}

	/* None matches. */
	if (count == 0) {
		*outcome = REGEXP_FAIL;
		return 0;
	}

	/* The shorter ones wait as choice points, the next longest on top. */
	for (index = 0; index + 1U < count; index++) {
		if (backward) {
			next = matcher->position - candidates[index].units;
		} else {
			next = matcher->position + candidates[index].units;
		}

		error = regexp_push(matcher, REGEXP_FRAME_CHOICE, matcher->pc + 2U, 0, next);
		if (error != 0)
			return error;
	}

	/* The longest is taken. */
	if (backward) {
		matcher->position -= candidates[count - 1U].units;
	} else {
		matcher->position += candidates[count - 1U].units;
	}

	/* The next instruction. */
	matcher->pc += 2U;
	return 0;
}

/* Runs the instructions of a counted loop. */
static int
regexp_step_repeat(
	struct regexp_matcher *matcher,
	const uint32_t *words,
	int *outcome)
{
	uint32_t counter;
	uint32_t slot;
	size_t count;
	int error;

	/* Which loop. */
	counter = words[1];
	count = matcher->counters[counter];

	/* What the instruction does. */
	switch (words[0] & REGEXP_OP_MASK) {
	case REGEXP_OP_REPEAT_INIT:
		/* No iteration yet. */
		error = regexp_push(matcher, REGEXP_FRAME_COUNTER, counter, 0, count);
		if (error != 0)
			return error;
		matcher->counters[counter] = 0;
		matcher->pc += 2U;
		return 0;
	case REGEXP_OP_REPEAT:
		/* Below the minimum another iteration must come; at the maximum none may; between, greediness chooses. */
		if (count < words[2]) {
			matcher->pc += 6U;
			return 0;
		}

		/* At the maximum the loop ends. */
		if (words[3] != REGEXP_INFINITY && count >= words[3]) {
			matcher->pc = words[5];
			return 0;
		}

		/* A greedy loop tries another iteration first. */
		if (words[4] != 0) {
			error = regexp_push(matcher, REGEXP_FRAME_CHOICE, words[5], 0, matcher->position);
			if (error != 0)
				return error;
			matcher->pc += 6U;
			return 0;
		}

		/* A lazy loop tries what follows first. */
		error = regexp_push(matcher, REGEXP_FRAME_CHOICE, matcher->pc + 6U, 0, matcher->position);
		if (error != 0)
			return error;
		matcher->pc = words[5];
		return 0;
	case REGEXP_OP_REPEAT_ENTER:
		/* The iteration's start, and the body's captures cleared. */
		error = regexp_push(matcher, REGEXP_FRAME_START, counter, 0, matcher->starts[counter]);
		if (error != 0)
			return error;
		matcher->starts[counter] = matcher->position;
		for (slot = words[2]; slot < words[3]; slot++) {
			if (matcher->slots[slot] == JS_REGEXP_UNSET)
				continue;
			error = regexp_set_slot(matcher, slot, JS_REGEXP_UNSET);
			if (error != 0)
				return error;
		}

		/* The body follows. */
		matcher->pc += 4U;
		return 0;
	case REGEXP_OP_REPEAT_NEXT:
		/* An iteration that matched nothing fails once the minimum is reached; otherwise it counts. */
		if (count >= words[2] && matcher->position == matcher->starts[counter]) {
			*outcome = REGEXP_FAIL;
			return 0;
		}

		/* The iteration counts; the loop's head decides again. */
		error = regexp_push(matcher, REGEXP_FRAME_COUNTER, counter, 0, count);
		if (error != 0)
			return error;
		matcher->counters[counter] = count + 1U;
		matcher->pc = words[3];
		return 0;
	default:
		break;
	}

	/* Not a loop's instruction. */
	return EINVAL;
}

/*
 * Matches a back reference: what the capture matched, again at the
 * position (before it, backwards); a capture that did not take part
 * matches nothing.
 */
static int
regexp_step_backref(
	struct regexp_matcher *matcher,
	const uint32_t *words,
	int *outcome)
{
	const struct js_regexp_input *input;
	size_t start;
	size_t end;
	size_t length;
	size_t at;
	size_t index;
	uint32_t left;
	uint32_t right;
	int backward;
	int fold;
	int unicode;

	/* The capture's text. */
	input = matcher->input;
	start = matcher->slots[words[1] * 2U];
	end = matcher->slots[words[1] * 2U + 1U];
	matcher->pc += 2U;
	if (start == JS_REGEXP_UNSET || end == JS_REGEXP_UNSET || end < start)
		return 0;
	length = end - start;

	/* The same units next to the position (canonically equal when case does not matter). */
	backward = (words[0] & REGEXP_OP_BACKWARD) != 0;
	fold = (words[0] & REGEXP_OP_FOLD) != 0;
	unicode = regexp_is_unicode(matcher->program->flags);
	if (backward) {
		if (matcher->position < length) {
			*outcome = REGEXP_FAIL;
			return 0;
		}

		/* The reference ends at the position. */
		at = matcher->position - length;
	} else {
		if (input->length - matcher->position < length) {
			*outcome = REGEXP_FAIL;
			return 0;
		}

		/* The reference starts at the position. */
		at = matcher->position;
	}

	/* Each unit must be the capture's. */
	for (index = 0; index < length; index++) {
		left = regexp_input_unit(input, start + index);
		right = regexp_input_unit(input, at + index);
		if (left == right)
			continue;
		if (fold) {
			left = regexp_canonicalize(left, unicode);
			right = regexp_canonicalize(right, unicode);
			if (left == right)
				continue;
		}

		/* A unit that differs. */
		*outcome = REGEXP_FAIL;
		return 0;
	}

	/* The position moves past the text (before it, backwards). */
	if (backward) {
		matcher->position = at;
	} else {
		matcher->position = at + length;
	}

	/* Succeeded: the text is taken. */
	return 0;
}

/*
 * Ends a lookaround's body, which matched: a positive lookaround keeps
 * the captures its body made but not its choice points (it is atomic) and
 * goes on at its start position after it; a negative one fails, its
 * body's captures undone.
 */
static void
regexp_look_end(
	struct regexp_matcher *matcher,
	int *outcome)
{
	struct regexp_frame barrier;
	struct regexp_frame *frame;
	uint32_t kind;
	size_t index;
	size_t read;
	size_t write;

	/* The barrier of this lookaround is the nearest one. */
	index = matcher->depth;
	while (index > 0) {
		index--;
		if (matcher->stack[index].kind == REGEXP_FRAME_BARRIER)
			break;
	}

	/* The barrier's saved position and end. */
	barrier = matcher->stack[index];

	/* A negative lookaround: its body matched, so it fails; the body's changes are undone first. */
	if (barrier.extra == REGEXP_LOOK_NOT_AHEAD || barrier.extra == REGEXP_LOOK_NOT_BEHIND) {
		while (matcher->depth > index + 1U) {
			matcher->depth--;
			frame = &matcher->stack[matcher->depth];
			if (frame->kind == REGEXP_FRAME_SLOT)
				matcher->slots[frame->index] = frame->value;
			else if (frame->kind == REGEXP_FRAME_COUNTER)
				matcher->counters[frame->index] = frame->value;
			else if (frame->kind == REGEXP_FRAME_START)
				matcher->starts[frame->index] = frame->value;
		}

		/* The barrier goes too. */
		matcher->depth = index;
		*outcome = REGEXP_FAIL;
		return;
	}

	/* A positive one: the logged changes stay (for later failures to undo), the choices and the barrier go. */
	write = index;
	for (read = index + 1U; read < matcher->depth; read++) {
		kind = matcher->stack[read].kind;
		if (kind == REGEXP_FRAME_CHOICE || kind == REGEXP_FRAME_BARRIER || kind == REGEXP_FRAME_STAR || kind == REGEXP_FRAME_STAR_LAZY)
			continue;
		matcher->stack[write] = matcher->stack[read];
		write++;
	}

	/* The stack ends after what stays. */
	matcher->depth = write;
	matcher->position = barrier.value;
	matcher->pc = barrier.index;
}

/*
 * Fails back to the latest choice point, undoing the logged changes on
 * the way; 0 when there is none left.  A negative lookaround's barrier
 * reached this way means its body could not match: the lookaround holds.
 */
static int
regexp_backtrack(
	struct regexp_matcher *matcher)
{
	struct regexp_frame *frame;
	uint32_t code_point;
	size_t position;
	size_t size;
	int present;

	/* Each entry from the top. */
	while (matcher->depth > 0) {
		matcher->depth--;
		frame = &matcher->stack[matcher->depth];

		/* What the entry is. */
		switch (frame->kind) {
		case REGEXP_FRAME_SLOT:
			matcher->slots[frame->index] = frame->value;
			break;
		case REGEXP_FRAME_COUNTER:
			matcher->counters[frame->index] = frame->value;
			break;
		case REGEXP_FRAME_START:
			matcher->starts[frame->index] = frame->value;
			break;
		case REGEXP_FRAME_CHOICE:
			/* The other way from here. */
			matcher->pc = frame->index;
			matcher->position = frame->value;
			return 1;
		case REGEXP_FRAME_STAR:
			/* The loop gives its last character back (a pair under u, unless its lead is before the loop's start). */
			position = frame->value;
			regexp_read_at(matcher->program, matcher->input, position, 1, &code_point, &size);
			if (position - size < (size_t)frame->extra)
				size = 1;
			position -= size;
			matcher->pc = frame->index + 3U;
			matcher->position = position;
			if (position > (size_t)frame->extra) {
				frame->value = position;
				matcher->depth++;
			}
			return 1;
		case REGEXP_FRAME_STAR_LAZY:
			/* The loop takes one more character, if it can. */
			present = regexp_read_at(matcher->program, matcher->input, frame->value, 0, &code_point, &size);
			if (present)
				present = regexp_takes(matcher->program, &matcher->program->code[frame->index + 1U], code_point);
			if (!present)
				break;
			frame->value += size;
			matcher->pc = frame->index + 3U;
			matcher->position = frame->value;
			matcher->depth++;
			return 1;
		default:
			/* A negative lookaround whose body failed holds; a positive one fails further back. */
			if (frame->extra == REGEXP_LOOK_NOT_AHEAD || frame->extra == REGEXP_LOOK_NOT_BEHIND) {
				matcher->pc = frame->index;
				matcher->position = frame->value;
				return 1;
			}

			break;
		}
	}

	/* No choice left. */
	return 0;
}

/* Now and then, the input's owner says whether the match goes on; nonzero if it does not. */
static int
regexp_poll(
	struct regexp_matcher *matcher)
{
	int error;

	/* Not yet. */
	if (matcher->steps < matcher->poll_at)
		return 0;

	/* The next time is a stretch of steps on. */
	matcher->poll_at = matcher->steps + REGEXP_POLL_MASK + 1U;
	if (matcher->input->poll == NULL)
		return 0;
	error = matcher->input->poll(matcher->input->poll_context);
	return error;
}

/* Runs the program from one position; *matched says whether it matched (the slots then hold the captures). */
static int
regexp_attempt(
	struct regexp_matcher *matcher,
	size_t start,
	int *matched)
{
	size_t slot;
	int outcome;
	int resumed;
	int error;

	/* No capture yet, an empty stack, the program's start. */
	for (slot = 0; slot < (size_t)matcher->program->capture_count * 2U; slot++)
		matcher->slots[slot] = JS_REGEXP_UNSET;
	matcher->depth = 0;
	matcher->pc = 0;
	matcher->position = start;
	*matched = 0;

	/* Steps until a match or no choice is left. */
	for (;;) {
		matcher->steps++;
		if (matcher->steps > REGEXP_STEPS_MAX)
			return E2BIG;

		/* Now and then, the input's owner says whether the match goes on. */
		error = regexp_poll(matcher);
		if (error != 0)
			return error;

		/* One step of the program. */
		error = regexp_step(matcher, &outcome);
		if (error != 0)
			return error;
		if (outcome == REGEXP_MATCHED)
			break;
		if (outcome == REGEXP_FAIL) {
			resumed = regexp_backtrack(matcher);
			if (!resumed)
				return 0;
		}
	}

	/* Succeeded: the whole match is capture 0. */
	matcher->slots[0] = start;
	matcher->slots[1] = matcher->position;
	*matched = 1;
	return 0;
}

/*
 * Works out the characters every match must start with, from the
 * instructions at the program's start: each way through the choices and
 * jumps, past captures and zero-width assertions, must reach an
 * instruction that takes a character.  first_set then holds the code units
 * below 256 such an instruction takes, and first_wide whether one of 256
 * or more might start a match.  When some way reaches anything else
 * (the match's end, a lookaround, a counted loop, a reference, a string
 * set), or there are too many ways, first_known stays 0.
 */
static void
regexp_first_set(
	struct js_regexp_program *program)
{
	uint32_t pending[REGEXP_FIRST_VISITS];
	uint32_t seen[REGEXP_FIRST_VISITS];
	const uint32_t *words;
	size_t pending_count;
	size_t seen_count;
	size_t index;
	uint32_t operation;
	uint32_t pc;

	/* Each way from the start. */
	memset(program->first_set, 0, sizeof(program->first_set));
	program->first_wide = 0;
	program->first_known = 0;
	pending[0] = 0;
	pending_count = 1;
	seen_count = 0;
	while (pending_count > 0) {
		pc = pending[--pending_count];
		for (;;) {
			/* An instruction already looked at adds nothing; too many give up. */
			for (index = 0; index < seen_count; index++) {
				if (seen[index] == pc)
					break;
			}
			if (index < seen_count)
				break;
			if (seen_count == REGEXP_FIRST_VISITS || pc >= program->code_length)
				return;
			seen[seen_count++] = pc;

			/* What the instruction does; one that reads backwards cannot start a match. */
			words = &program->code[pc];
			if ((words[0] & REGEXP_OP_BACKWARD) != 0)
				return;
			operation = words[0] & REGEXP_OP_MASK;
			switch (operation) {
			case REGEXP_OP_CHAR:
			case REGEXP_OP_CHAR_FOLD:
			case REGEXP_OP_ANY:
			case REGEXP_OP_ANY_ALL:
			case REGEXP_OP_CLASS:
			case REGEXP_OP_CLASS_FOLD:
				regexp_first_add(program, words);
				break;
			case REGEXP_OP_SAVE:
				pc += 2U;
				continue;
			case REGEXP_OP_STAR:
			case REGEXP_OP_STAR_LAZY:
				/* The loop's character, or (none taken) what follows. */
				regexp_first_add(program, &words[1]);
				pc += 3U;
				continue;
			case REGEXP_OP_LINE_START:
			case REGEXP_OP_LINE_END:
			case REGEXP_OP_WORD_BOUNDARY:
			case REGEXP_OP_NOT_WORD_BOUNDARY:
				pc++;
				continue;
			case REGEXP_OP_JUMP:
				pc = words[1];
				continue;
			case REGEXP_OP_SPLIT:
				if (pending_count == REGEXP_FIRST_VISITS)
					return;
				pending[pending_count++] = words[2];
				pc = words[1];
				continue;
			default:
				return;
			}

			/* This way takes a character here. */
			break;
		}
	}

	/* Every way takes a character first. */
	program->first_known = 1;
}

/*
 * Adds the characters an instruction that takes one takes, at the start of
 * a match, to the program's first characters.  A code unit below 256 is a
 * whole character even under u (it is never a surrogate), so the
 * instruction is asked about it exactly as the matcher would ask.
 */
static void
regexp_first_add(
	struct js_regexp_program *program,
	const uint32_t *words)
{
	const struct regexp_class *class;
	const struct regexp_range *last;
	uint32_t operation;
	uint32_t unit;
	int unicode;
	int takes;
	int fold;

	/* A class with no ranges takes nothing, or (negated) everything, without the matcher's lookup being asked. */
	operation = words[0] & REGEXP_OP_MASK;
	class = NULL;
	if (operation == REGEXP_OP_CLASS || operation == REGEXP_OP_CLASS_FOLD) {
		class = &program->classes[words[1]];
		if (class->range_count == 0) {
			if (class->negated) {
				memset(program->first_set, 0xFF, sizeof(program->first_set));
				program->first_wide = 1;
			}
			return;
		}
	}

	/* Each code unit below 256. */
	unicode = regexp_is_unicode(program->flags);
	fold = operation == REGEXP_OP_CLASS_FOLD;
	for (unit = 0; unit < 256U; unit++) {
		switch (operation) {
		case REGEXP_OP_CHAR:
			takes = unit == words[1];
			break;
		case REGEXP_OP_CHAR_FOLD:
			takes = regexp_canonicalize(unit, unicode) == words[1];
			break;
		case REGEXP_OP_ANY:
			takes = !regexp_is_line_terminator(unit);
			break;
		case REGEXP_OP_ANY_ALL:
			takes = 1;
			break;
		default:
			takes = regexp_class_matches(program, words[1], unit, fold);
			break;
		}
		if (takes)
			program->first_set[unit >> 3] |= (uint8_t)(1U << (unit & 7U));
	}

	/*
	 * A wider unit (or a surrogate starting a pair) might start a match,
	 * unless the instruction plainly takes only narrow characters.  A
	 * folding instruction, a negated class and the any-character ones
	 * are taken to start with wide units too, as some wide characters
	 * fold to narrow ones.
	 */
	if (operation == REGEXP_OP_CHAR) {
		if (words[1] >= 256U)
			program->first_wide = 1;
	} else if (operation == REGEXP_OP_CLASS && !class->negated) {
		last = &program->ranges[class->range_first + class->range_count - 1U];
		if (last->last >= 256U)
			program->first_wide = 1;
	} else {
		program->first_wide = 1;
	}
}

/* Finds the first position from one where a character a match may start with is; the input's length when there is none. */
static size_t
regexp_first_skip(
	const struct js_regexp_program *program,
	const struct js_regexp_input *input,
	size_t position)
{
	const unsigned char *latin1;
	const uint16_t *units;
	const uint8_t *set;
	size_t length;
	uint32_t unit;

	/* Latin-1 bytes are looked up in the set. */
	set = program->first_set;
	length = input->length;
	if (input->units == NULL) {
		latin1 = input->latin1;
		while (position < length) {
			unit = latin1[position];
			if ((set[unit >> 3] & (1U << (unit & 7U))) != 0)
				break;
			position++;
		}
		return position;
	}

	/* UTF-16 units: a wide one is a start when the set says wide ones may be. */
	units = input->units;
	while (position < length) {
		unit = units[position];
		if (unit >= 256U) {
			if (program->first_wide)
				break;
		} else if ((set[unit >> 3] & (1U << (unit & 7U))) != 0) {
			break;
		}
		position++;
	}
	return position;
}

/* Finds a code unit in the input from a position; the input's length when it is not there. */
static size_t
regexp_find_unit(
	const struct js_regexp_input *input,
	size_t position,
	uint32_t unit)
{
	const unsigned char *found;

	/* Nothing left to look in. */
	if (position >= input->length)
		return input->length;

	/* Latin-1 bytes hold no wide unit; memchr looks for a narrow one. */
	if (input->units == NULL) {
		if (unit >= 256U)
			return input->length;
		found = memchr(input->latin1 + position, (int)unit, input->length - position);
		if (found == NULL)
			return input->length;
		return (size_t)(found - input->latin1);
	}

	/* UTF-16 units, one by one. */
	while (position < input->length && input->units[position] != unit)
		position++;
	return position;
}
