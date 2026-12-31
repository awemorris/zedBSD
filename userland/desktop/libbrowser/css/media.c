/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Media queries and @container preludes: the lists of @media rules, of @import rules and of
 * <link media> read into conditions on the viewport, and evaluated when an
 * element is styled (a sheet is parsed once and used at any size).
 *
 * A list is queries between commas.  A query is a condition, or a media
 * type (after not or only) with a condition that has no or; condition.c
 * reads the conditions, and this file reads the features in them.  A query
 * that does not read is not all; a group that is no known feature, or whose
 * value the feature does not take, is unknown, and what is unknown at the
 * top is not true.
 *
 * An @container prelude is queries between commas too, each a container's
 * name, a condition on its size (of the features a container has), or both;
 * one that does not read drops its rule.
 *
 * The browser is a screen with a fine pointer that hovers and no wish for
 * reduced motion; the features that depend only on that are decided while
 * parsing, and the width, height, aspect ratio, orientation, the
 * resolution (the document's device pixels per CSS pixel), the device's
 * size, the color scheme (light or dark, as the program set its view's) and
 * scripting (the document's) stay tests.  A length is turned into a number
 * while parsing; one that is measured against the viewport (or, in a
 * container's query, against its font) keeps its tokens and is measured at
 * each test.
 */

#include "css/internal.h"

#include <errno.h>
#include <math.h>
#include <string.h>

/* Both feature tables, for a name @media and a query container share. */
#define MEDIA_BOTH (CSS_MEDIA_FEATURES_PAGE | CSS_MEDIA_FEATURES_CONTAINER)

/* How deep a math function may nest. */
#define MEDIA_CALC_DEPTH 8

/* The name of a test that is a container's style(), which names no feature. */
#define MEDIA_NAME_STYLE (-1)

/* The features a test measures. */
enum media_feature {
	MEDIA_FEATURE_WIDTH,
	MEDIA_FEATURE_HEIGHT,
	MEDIA_FEATURE_INLINE_SIZE,
	MEDIA_FEATURE_BLOCK_SIZE,
	MEDIA_FEATURE_ASPECT_RATIO,
	MEDIA_FEATURE_ORIENTATION,
	MEDIA_FEATURE_RESOLUTION,
	MEDIA_FEATURE_PIXEL_RATIO,
	MEDIA_FEATURE_COLOR,
	MEDIA_FEATURE_MONOCHROME,
	MEDIA_FEATURE_COLOR_INDEX,
	MEDIA_FEATURE_SEGMENTS,
	MEDIA_FEATURE_GRID,
	MEDIA_FEATURE_TRANSFORM_3D,
	MEDIA_FEATURE_COLOR_SCHEME,
	MEDIA_FEATURE_DEVICE_WIDTH,
	MEDIA_FEATURE_DEVICE_HEIGHT,
	MEDIA_FEATURE_DEVICE_ASPECT_RATIO,
	MEDIA_FEATURE_SCRIPTING,
	MEDIA_FEATURE_DISPLAY_MODE,
	MEDIA_FEATURE_DISCRETE
};

/* What kind of value a feature takes; those before MEDIA_VALUE_FLAG may be compared as a range. */
enum media_value_kind {
	MEDIA_VALUE_LENGTH,
	MEDIA_VALUE_RATIO,
	MEDIA_VALUE_RESOLUTION,
	MEDIA_VALUE_NUMBER,
	MEDIA_VALUE_INTEGER,
	MEDIA_VALUE_FLAG,
	MEDIA_VALUE_IDENT
};

/* How a test compares the feature with its value. */
enum media_comparison {
	MEDIA_EQUAL,
	MEDIA_AT_LEAST,
	MEDIA_AT_MOST,
	MEDIA_MORE,
	MEDIA_LESS
};

/* How a feature is written: (name), (name: value), (name op value) or (value op name [op value]). */
enum media_form {
	MEDIA_FORM_BOOLEAN,
	MEDIA_FORM_PLAIN,
	MEDIA_FORM_NAME_FIRST,
	MEDIA_FORM_VALUE_FIRST
};

/* What a math function gives. */
enum media_calc_kind {
	MEDIA_CALC_NUMBER,
	MEDIA_CALC_LENGTH,
	MEDIA_CALC_RESOLUTION
};

/* Writes what a condition's leaf is made of. */
typedef int (*media_leaf_writer)(const void *leaf, const uint16_t *units, struct wb_units *out);

/*
 * One name a feature is written by: what it measures, the comparison its
 * min- or max- form makes, and the tables that have it.
 */
struct media_name {
	const char *name;
	int feature;
	int prefix;
	unsigned tables;
};

/*
 * A discrete feature: the value this browser has and the other values it
 * knows (NULL ends them).  Alone, the feature is true unless that value is
 * none or no-preference.
 */
struct media_discrete {
	const char *name;
	const char *current;
	const char *others[6];
};

/* One reading of a container's condition: the tables its features are of, and the axes they measure. */
struct media_container_reading {
	unsigned features;
	unsigned axes;
};

/*
 * One feature of a query: its name, the form it is written in, and up to two
 * comparisons of the feature with a value.  The comparisons are those of
 * name op value whatever side the value was written on.  A value is a number
 * decided while parsing, or one that is measured at each test from the
 * copy of its tokens.  A container's style() has no name (MEDIA_NAME_STYLE)
 * and keeps the condition of queries inside it, whose leaves are struct
 * css_style_query.
 */
struct css_media_test {
	int name;
	int form;
	int comparisons;
	int comparison[2];
	float value[2];
	int varies[2];
	const struct css_token *tokens[2];
	size_t token_count[2];
	const struct css_condition *style;
};

/* The features by the names they are written with. */
static const struct media_name media_names[] = {
    {"width", MEDIA_FEATURE_WIDTH, MEDIA_EQUAL, MEDIA_BOTH},
    {"min-width", MEDIA_FEATURE_WIDTH, MEDIA_AT_LEAST, MEDIA_BOTH},
    {"max-width", MEDIA_FEATURE_WIDTH, MEDIA_AT_MOST, MEDIA_BOTH},
    {"height", MEDIA_FEATURE_HEIGHT, MEDIA_EQUAL, MEDIA_BOTH},
    {"min-height", MEDIA_FEATURE_HEIGHT, MEDIA_AT_LEAST, MEDIA_BOTH},
    {"max-height", MEDIA_FEATURE_HEIGHT, MEDIA_AT_MOST, MEDIA_BOTH},
    {"inline-size", MEDIA_FEATURE_INLINE_SIZE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_CONTAINER},
    {"min-inline-size", MEDIA_FEATURE_INLINE_SIZE, MEDIA_AT_LEAST, CSS_MEDIA_FEATURES_CONTAINER},
    {"max-inline-size", MEDIA_FEATURE_INLINE_SIZE, MEDIA_AT_MOST, CSS_MEDIA_FEATURES_CONTAINER},
    {"block-size", MEDIA_FEATURE_BLOCK_SIZE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_CONTAINER},
    {"min-block-size", MEDIA_FEATURE_BLOCK_SIZE, MEDIA_AT_LEAST, CSS_MEDIA_FEATURES_CONTAINER},
    {"max-block-size", MEDIA_FEATURE_BLOCK_SIZE, MEDIA_AT_MOST, CSS_MEDIA_FEATURES_CONTAINER},
    {"aspect-ratio", MEDIA_FEATURE_ASPECT_RATIO, MEDIA_EQUAL, MEDIA_BOTH},
    {"min-aspect-ratio", MEDIA_FEATURE_ASPECT_RATIO, MEDIA_AT_LEAST, MEDIA_BOTH},
    {"max-aspect-ratio", MEDIA_FEATURE_ASPECT_RATIO, MEDIA_AT_MOST, MEDIA_BOTH},
    {"orientation", MEDIA_FEATURE_ORIENTATION, MEDIA_EQUAL, MEDIA_BOTH},
    {"color", MEDIA_FEATURE_COLOR, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"min-color", MEDIA_FEATURE_COLOR, MEDIA_AT_LEAST, CSS_MEDIA_FEATURES_PAGE},
    {"max-color", MEDIA_FEATURE_COLOR, MEDIA_AT_MOST, CSS_MEDIA_FEATURES_PAGE},
    {"monochrome", MEDIA_FEATURE_MONOCHROME, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"min-monochrome", MEDIA_FEATURE_MONOCHROME, MEDIA_AT_LEAST, CSS_MEDIA_FEATURES_PAGE},
    {"max-monochrome", MEDIA_FEATURE_MONOCHROME, MEDIA_AT_MOST, CSS_MEDIA_FEATURES_PAGE},
    {"color-index", MEDIA_FEATURE_COLOR_INDEX, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"min-color-index", MEDIA_FEATURE_COLOR_INDEX, MEDIA_AT_LEAST, CSS_MEDIA_FEATURES_PAGE},
    {"max-color-index", MEDIA_FEATURE_COLOR_INDEX, MEDIA_AT_MOST, CSS_MEDIA_FEATURES_PAGE},
    {"horizontal-viewport-segments", MEDIA_FEATURE_SEGMENTS, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"vertical-viewport-segments", MEDIA_FEATURE_SEGMENTS, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"grid", MEDIA_FEATURE_GRID, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"-webkit-transform-3d", MEDIA_FEATURE_TRANSFORM_3D, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"device-width", MEDIA_FEATURE_DEVICE_WIDTH, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"min-device-width", MEDIA_FEATURE_DEVICE_WIDTH, MEDIA_AT_LEAST, CSS_MEDIA_FEATURES_PAGE},
    {"max-device-width", MEDIA_FEATURE_DEVICE_WIDTH, MEDIA_AT_MOST, CSS_MEDIA_FEATURES_PAGE},
    {"device-height", MEDIA_FEATURE_DEVICE_HEIGHT, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"min-device-height", MEDIA_FEATURE_DEVICE_HEIGHT, MEDIA_AT_LEAST, CSS_MEDIA_FEATURES_PAGE},
    {"max-device-height", MEDIA_FEATURE_DEVICE_HEIGHT, MEDIA_AT_MOST, CSS_MEDIA_FEATURES_PAGE},
    {"device-aspect-ratio", MEDIA_FEATURE_DEVICE_ASPECT_RATIO, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"min-device-aspect-ratio", MEDIA_FEATURE_DEVICE_ASPECT_RATIO, MEDIA_AT_LEAST, CSS_MEDIA_FEATURES_PAGE},
    {"max-device-aspect-ratio", MEDIA_FEATURE_DEVICE_ASPECT_RATIO, MEDIA_AT_MOST, CSS_MEDIA_FEATURES_PAGE},
    {"resolution", MEDIA_FEATURE_RESOLUTION, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"min-resolution", MEDIA_FEATURE_RESOLUTION, MEDIA_AT_LEAST, CSS_MEDIA_FEATURES_PAGE},
    {"max-resolution", MEDIA_FEATURE_RESOLUTION, MEDIA_AT_MOST, CSS_MEDIA_FEATURES_PAGE},
    {"-webkit-device-pixel-ratio", MEDIA_FEATURE_PIXEL_RATIO, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"-webkit-min-device-pixel-ratio", MEDIA_FEATURE_PIXEL_RATIO, MEDIA_AT_LEAST, CSS_MEDIA_FEATURES_PAGE},
    {"-webkit-max-device-pixel-ratio", MEDIA_FEATURE_PIXEL_RATIO, MEDIA_AT_MOST, CSS_MEDIA_FEATURES_PAGE},
    {"prefers-color-scheme", MEDIA_FEATURE_COLOR_SCHEME, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"scripting", MEDIA_FEATURE_SCRIPTING, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"prefers-reduced-motion", MEDIA_FEATURE_DISCRETE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"prefers-contrast", MEDIA_FEATURE_DISCRETE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"prefers-reduced-transparency", MEDIA_FEATURE_DISCRETE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"forced-colors", MEDIA_FEATURE_DISCRETE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"hover", MEDIA_FEATURE_DISCRETE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"any-hover", MEDIA_FEATURE_DISCRETE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"pointer", MEDIA_FEATURE_DISCRETE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"any-pointer", MEDIA_FEATURE_DISCRETE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"display-mode", MEDIA_FEATURE_DISPLAY_MODE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"scan", MEDIA_FEATURE_DISCRETE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"update", MEDIA_FEATURE_DISCRETE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"color-gamut", MEDIA_FEATURE_DISCRETE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"dynamic-range", MEDIA_FEATURE_DISCRETE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"overflow-block", MEDIA_FEATURE_DISCRETE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"overflow-inline", MEDIA_FEATURE_DISCRETE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {"device-posture", MEDIA_FEATURE_DISCRETE, MEDIA_EQUAL, CSS_MEDIA_FEATURES_PAGE},
    {NULL, 0, 0, 0}};

/* The values of the discrete features. */
static const struct media_discrete media_discretes[] = {
    {"prefers-reduced-motion", "no-preference", {"reduce", NULL}},
    {"prefers-contrast", "no-preference", {"more", "less", "custom", NULL}},
    {"prefers-reduced-transparency", "no-preference", {"reduce", NULL}},
    {"forced-colors", "none", {"active", NULL}},
    {"hover", "hover", {"none", NULL}},
    {"any-hover", "hover", {"none", NULL}},
    {"pointer", "fine", {"coarse", "none", NULL}},
    {"any-pointer", "fine", {"coarse", "none", NULL}},
    {"scan", "progressive", {"interlace", NULL}},
    {"update", "fast", {"slow", "none", NULL}},
    {"color-gamut", "srgb", {"p3", "rec2020", NULL}},
    {"dynamic-range", "standard", {"high", NULL}},
    {"overflow-block", "scroll", {"none", "paged", NULL}},
    {"overflow-inline", "scroll", {"none", NULL}},
    {"device-posture", "continuous", {"folded", NULL}},
    {NULL, NULL, {NULL}}};

/* The display modes of installed applications, which the browser's window never is. */
static const char *const media_other_modes[] = {"standalone", "minimal-ui", "picture-in-picture", "window-controls-overlay"};

static int media_query(struct wb_arena *arena, const struct css_token *tokens, size_t count, unsigned features, struct css_media_query *query);
static int media_type_query(struct wb_arena *arena, const struct css_token *tokens, size_t count, size_t index, unsigned features, struct css_media_query *query);
static int media_condition_holds(struct wb_arena *arena, const struct css_token *tokens, size_t count, const struct css_media_env *env, int *holds);
static int media_leaf_read(void *context, struct wb_arena *arena, const struct css_token *tokens, size_t count, const void **leaf);
static int media_container_item(struct wb_arena *arena, const struct css_token *tokens, size_t count, const struct css_token **name, const struct css_condition **condition, unsigned *axes);
static int media_container_leaf_read(void *context, struct wb_arena *arena, const struct css_token *tokens, size_t count, const void **leaf);
static unsigned media_feature_axes(int feature);
static int media_style_read(struct wb_arena *arena, const struct css_token *tokens, size_t count, const void **leaf);
static int media_style_leaf_read(void *context, struct wb_arena *arena, const struct css_token *tokens, size_t count, const void **leaf);
static int media_style_keep(struct wb_arena *arena, const struct css_style_query *query, const void **leaf);
static int media_style_value(const struct css_token *tokens, size_t count, struct css_style_query *query);
static int media_style_range(const struct css_token *tokens, size_t count, struct css_style_query *query);
static int media_style_side(const struct css_token *tokens, size_t count, struct css_style_query *query, int side);
static int media_feature_read(struct wb_arena *arena, const struct css_token *tokens, size_t count, unsigned features, struct css_media_test *test);
static int media_value_first_read(struct wb_arena *arena, const struct css_token *tokens, size_t count, unsigned features, struct css_media_test *test);
static int media_value_set(struct wb_arena *arena, const struct css_token *tokens, size_t count, unsigned features, struct css_media_test *test, int slot);
static int media_ident_value(const struct css_token *token, int name, float *value);
static void media_alone_value(struct css_media_test *test);
static int media_name_find(const struct css_token *token, unsigned features);
static int media_kind_of(int feature);
static int media_font_unit(const struct css_token *token);
static int media_measured_unit(const struct css_token *token);
static int media_varies(const struct css_token *tokens, size_t count, unsigned features, int *varies);
static int media_value(const struct css_token *tokens, size_t count, int kind, const struct css_media_env *env, float *value);
static int media_ratio(const struct css_token *tokens, size_t count, const struct css_media_env *env, float *value);
static int media_math(const struct css_token *tokens, size_t count, const struct css_media_env *env, int kind, float *value);
static int media_operator(const struct css_token *tokens, size_t count, size_t *index, int *comparison);
static int media_flip(int comparison);
static int media_same_direction(int first, int second);
static int media_leaf_holds(void *context, const void *leaf);
static int media_test_holds(const struct css_media_test *test, const struct css_media_env *env);
static int media_style_holds(void *context, const void *leaf);
static int media_query_holds(const struct css_media_query *query, const struct css_media_env *env);
static size_t media_skip_space(const struct css_token *tokens, size_t count, size_t index);
static size_t media_close(const struct css_token *tokens, size_t count, size_t open);
static int media_depth_after(int type, int depth);
static int media_write_query(const struct css_media_query *query, const uint16_t *units, struct wb_units *out);
static int media_write_condition(const struct css_condition *condition, media_leaf_writer write, const uint16_t *units, struct wb_units *out);
static int media_write_style(const struct css_media_test *test, const uint16_t *units, struct wb_units *out);
static int media_write_style_query(const void *leaf, const uint16_t *units, struct wb_units *out);
static int media_write_test(const void *leaf, const uint16_t *units, struct wb_units *out);
static int media_write_value(const struct css_media_test *test, int slot, const uint16_t *units, struct wb_units *out);
static int media_write_part(const struct css_token *tokens, size_t count, const uint16_t *units, struct wb_units *out);
static int media_write_ascii(const char *text, struct wb_units *out);
static const char *media_operator_text(int comparison);
static void media_lower(struct wb_units *out, size_t start);
static int media_calc_atom(const struct css_token *tokens, size_t count, size_t *index, int depth, const struct css_media_env *env, float *value, int *kind);
static int media_calc_choice(const struct css_token *tokens, size_t count, size_t *index, int depth, const struct css_media_env *env, int which, float *value, int *kind);
static int media_calc_product(const struct css_token *tokens, size_t count, size_t *index, int depth, const struct css_media_env *env, float *value, int *kind);
static int media_calc_sum(const struct css_token *tokens, size_t count, size_t *index, int depth, const struct css_media_env *env, float *value, int *kind);
static int media_calc_close(const struct css_token *tokens, size_t count, size_t *index);
static float media_font_measure(const struct css_media_env *env, int measure, int root);
static int media_length_unit(const struct css_token *token, const struct css_media_env *env, float *value);
static int media_query_unit(const struct css_token *token, const struct css_media_env *env, float *size);
static int media_resolution_unit(const struct css_token *token, float *value);

/*
 * Reads a media query list into the arena.
 * The tokens come from an @media prelude, @import media or a media attribute.
 * The parent is the enclosing @media list, or NULL at the top; it must hold
 * too.  features picks the table of names.  An empty list is true; an empty
 * query between commas is not all.  Returns 0, or ENOMEM.
 */
int
css_media_parse(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	const struct css_media *parent,
	unsigned features,
	struct css_media **media)
{
	struct css_media *made;
	size_t start;
	size_t index;
	size_t commas;
	int depth;
	int error;

	/* Counts the queries, which commas outside brackets separate. */
	commas = 0;
	depth = 0;
	for (index = 0; index < count; index++) {
		depth = media_depth_after(tokens[index].type, depth);
		if (tokens[index].type == CSS_TOKEN_COMMA && depth == 0)
			commas++;
	}

	/* The list and its queries. */
	made = wb_arena_zalloc(arena, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* The arena owns the list and its separately checked query storage. */
	made->parent = parent;
	made->queries = wb_arena_zalloc(arena, (commas + 1U) * sizeof(struct css_media_query));
	if (made->queries == NULL)
		return ENOMEM;

	/* A list of white space alone has no query. */
	index = media_skip_space(tokens, count, 0);
	if (index >= count) {
		*media = made;
		return 0;
	}

	/* Reads each query between the commas. */
	start = 0;
	depth = 0;
	for (index = 0; index <= count; index++) {
		if (index < count) {
			depth = media_depth_after(tokens[index].type, depth);
			if (tokens[index].type != CSS_TOKEN_COMMA || depth != 0)
				continue;
		}

		/* The query between start and index. */
		error = media_query(arena, tokens + start, index - start, features, &made->queries[made->query_count]);
		if (error != 0)
			return error;
		made->query_count++;
		start = index + 1U;
	}

	/* Succeeded: the list is read. */
	*media = made;
	return 0;
}

/*
 * Reads an @container prelude into the parse's arena: queries between
 * commas, each a container name, a condition on the container's size, or a
 * name and a condition.  parent is the prelude it is nested in, or NULL.
 * Returns 0, EINVAL for a prelude that drops its rule, or ENOMEM.
 */
int
css_container_parse(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	const struct css_container *parent,
	struct css_container **out)
{
	struct css_container *made;
	struct css_container_query *queries;
	struct css_container_query *query;
	const struct css_token *name;
	size_t start;
	size_t index;
	size_t commas;
	int depth;
	int error;

	/* Counts the queries, which commas outside brackets separate. */
	commas = 0;
	depth = 0;
	for (index = 0; index < count; index++) {
		depth = media_depth_after(tokens[index].type, depth);
		if (tokens[index].type == CSS_TOKEN_COMMA && depth == 0)
			commas++;
	}

	/* The prelude and its queries. */
	made = wb_arena_zalloc(parse->arena, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	queries = wb_arena_zalloc(parse->arena, (commas + 1U) * sizeof(*queries));
	if (queries == NULL)
		return ENOMEM;
	made->parent = parent;
	made->queries = queries;

	/* Reads each query between the commas. */
	start = 0;
	depth = 0;
	for (index = 0; index <= count; index++) {
		if (index < count) {
			depth = media_depth_after(tokens[index].type, depth);
			if (tokens[index].type != CSS_TOKEN_COMMA || depth != 0)
				continue;
		}

		/* The query between start and index. */
		query = &queries[made->count];
		error = media_container_item(parse->arena, tokens + start, index - start, &name, &query->condition, &query->axes);
		if (error != 0)
			return error;

		/* Its name, kept as an atom. */
		if (name != NULL) {
			query->name = css_atom_from_units(parse->heap, name->text, name->length);
			if (query->name == NULL)
				return ENOMEM;
		}
		made->count++;
		start = index + 1U;
	}

	/* Succeeded: the prelude is read. */
	*out = made;
	return 0;
}

/* Tells whether a container query's condition is true of the container the environment describes. */
int
css_container_condition_holds(
	const struct css_condition *condition,
	const struct css_media_env *env)
{
	int value;

	/* Unknown is not true. */
	value = css_condition_value(condition, media_leaf_holds, (void *)env);
	return value == 1;
}

/*
 * Writes an @container prelude written as text as CSSOM serializes it (see
 * css.h).  Returns 0, or ENOMEM.
 */
int
css_container_text_canonical(
	const uint16_t *units,
	size_t length,
	struct wb_units *out,
	struct wb_vector *ends,
	int *valid)
{
	struct wb_arena arena;
	struct css_token *tokens;
	const struct css_token *name;
	const struct css_condition *condition;
	unsigned axes;
	size_t count;
	size_t start;
	size_t index;
	size_t end;
	int depth;
	int error;

	/* The tokens and the conditions live in a private arena. */
	*valid = 0;
	wb_arena_init(&arena, 1024);
	error = css_tokenize(&arena, units, length, &tokens, &count);
	if (error != 0)
		goto cleanup;

	/* The end-of-input token is not part of the prelude. */
	if (count > 0)
		count--;

	/* Each query between the commas: its name, then its condition. */
	start = 0;
	depth = 0;
	for (index = 0; index <= count; index++) {
		if (index < count) {
			depth = media_depth_after(tokens[index].type, depth);
			if (tokens[index].type != CSS_TOKEN_COMMA || depth != 0)
				continue;
		}

		/* A query that does not read drops the rule. */
		error = media_container_item(&arena, tokens + start, index - start, &name, &condition, &axes);
		if (error == EINVAL) {
			error = 0;
			goto cleanup;
		}
		if (error != 0)
			goto cleanup;

		/* The name as it was written. */
		if (name != NULL)
			error = css_serialize_ident_units(name->text, name->length, out);
		if (error != 0)
			goto cleanup;
		end = out->length;
		error = wb_vector_push(ends, &end);
		if (error == 0)
			error = media_write_ascii(", ", out);

		/* The condition. */
		if (error == 0 && condition != NULL)
			error = media_write_condition(condition, media_write_test, units, out);
		if (error != 0)
			goto cleanup;
		end = out->length;
		error = wb_vector_push(ends, &end);
		if (error == 0)
			error = media_write_ascii(", ", out);
		if (error != 0)
			goto cleanup;
		start = index + 1U;
	}

	/* Succeeded: every query read. */
	*valid = 1;

cleanup:
	wb_arena_release(&arena);
	return error;
}

/*
 * Tests a media query list and its parents against the environment:
 * the CSS viewport, the color scheme (dark nonzero for the dark one),
 * the resolution and the screen.
 * A NULL list holds at every viewport size.
 */
int
css_media_matches(
	const struct css_media *media,
	const struct css_media_env *env)
{
	const struct css_media *list;
	size_t index;
	int holds;

	/* Every list of the chain must hold. */
	for (list = media; list != NULL; list = list->parent) {
		/* A list without queries (an empty prelude) holds. */
		if (list->query_count == 0)
			continue;

		/* One of its queries must hold. */
		holds = 0;
		for (index = 0; index < list->query_count; index++) {
			holds = media_query_holds(&list->queries[index], env);
			if (holds)
				break;
		}

		/* No query held. */
		if (!holds)
			return 0;
	}

	/* Every list held. */
	return 1;
}

/*
 * Writes a media query list written as text as CSSOM serializes it: names,
 * units and keywords in lower case, one space around and, or and not, numbers
 * as style values write them, and a general group as it was written.  A query
 * that does not read is not all, and all in front of a condition is left out.
 * The queries are joined by ", "; ends (of size_t) gets where each ends in out.
 * Returns 0, or ENOMEM.
 */
int
css_media_text_canonical(
	const uint16_t *units,
	size_t length,
	struct wb_units *out,
	struct wb_vector *ends)
{
	struct wb_arena arena;
	struct css_token *tokens;
	struct css_media *parsed;
	size_t count;
	size_t index;
	size_t end;
	int error;

	/* The tokens and the list live in a private arena. */
	wb_arena_init(&arena, 1024);
	parsed = NULL;
	error = css_tokenize(&arena, units, length, &tokens, &count);
	if (error == 0) {
		/* The end-of-input token is not part of the list. */
		if (count > 0)
			count--;
		error = css_media_parse(&arena, tokens, count, NULL, CSS_MEDIA_FEATURES_PAGE, &parsed);
	}

	/* Each query, and where it ends. */
	for (index = 0; error == 0 && index < parsed->query_count; index++) {
		if (index > 0)
			error = media_write_ascii(", ", out);
		if (error == 0)
			error = media_write_query(&parsed->queries[index], units, out);
		end = out->length;
		if (error == 0)
			error = wb_vector_push(ends, &end);
	}
	wb_arena_release(&arena);

	/* Reports why the list could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: the list is written. */
	return 0;
}

/*
 * Tests a media query list written as text (what matchMedia is given)
 * against an environment; *matches is 1 when it holds.
 * An unreadable list is false.  Returns 0, or ENOMEM.
 */
int
css_media_text_matches(
	const uint16_t *units,
	size_t length,
	const struct css_media_env *env,
	int *matches)
{
	struct wb_arena arena;
	struct css_token *tokens;
	struct css_media *parsed;
	size_t count;
	int error;

	/* The tokens and the list live in a private arena. */
	*matches = 0;
	wb_arena_init(&arena, 1024);
	error = css_tokenize(&arena, units, length, &tokens, &count);
	if (error == 0) {
		/* The end-of-input token is not part of the list. */
		if (count > 0)
			count--;
		error = css_media_parse(&arena, tokens, count, NULL, CSS_MEDIA_FEATURES_PAGE, &parsed);
	}
	if (error == 0)
		*matches = css_media_matches(parsed, env);
	wb_arena_release(&arena);
	return error;
}

/*
 * Reads a sizes attribute (a list of "(media condition) length" entries
 * and a last length) written as text, and gives the width in pixels of the
 * first entry whose condition holds; with none, the viewport's width.
 * An entry that is not understood or has a negative length is skipped.
 * Returns 0, or ENOMEM.
 */
int
css_sizes_text_width(
	const uint16_t *units,
	size_t length,
	const struct css_media_env *env,
	float *width)
{
	struct wb_arena arena;
	struct css_token *tokens;
	size_t count;
	size_t start;
	size_t end;
	size_t last;
	size_t open;
	size_t media_end;
	size_t index;
	size_t scan;
	int depth;
	int error;
	int is_length;
	int found;
	int holds;
	float size;

	/* The default is the viewport. */
	*width = env->width;
	wb_arena_init(&arena, 1024);
	error = css_tokenize(&arena, units, length, &tokens, &count);
	if (error != 0) {
		wb_arena_release(&arena);
		return error;
	}
	if (count > 0)
		count--;

	/* Each entry runs to the next comma outside any group. */
	found = 0;
	start = 0;
	while (start <= count && !found) {
		depth = 0;
		end = start;
		while (end < count) {
			if (tokens[end].type == CSS_TOKEN_OPEN_PAREN || tokens[end].type == CSS_TOKEN_FUNCTION)
				depth++;
			else if (tokens[end].type == CSS_TOKEN_CLOSE_PAREN && depth > 0)
				depth--;
			else if (tokens[end].type == CSS_TOKEN_COMMA && depth == 0)
				break;
			end++;
		}

		/* The last component of the entry is its length. */
		last = end;
		while (last > start && tokens[last - 1U].type == CSS_TOKEN_WHITESPACE)
			last--;
		if (last > start) {
			open = last - 1U;
			if (tokens[open].type == CSS_TOKEN_CLOSE_PAREN) {
				depth = 0;
				scan = last;
				open = last;
				while (scan > start) {
					scan--;
					if (tokens[scan].type == CSS_TOKEN_CLOSE_PAREN) {
						depth++;
					} else if (tokens[scan].type == CSS_TOKEN_OPEN_PAREN ||
					    tokens[scan].type == CSS_TOKEN_FUNCTION) {
						depth--;
						if (depth == 0) {
							open = scan;
							break;
						}
					}
				}
			}
			size = 0;
			is_length = 0;
			if (open < last) {
				if (tokens[open].type == CSS_TOKEN_DIMENSION && open == last - 1U) {
					is_length = media_length_unit(&tokens[open], env, &size) == 0;
				} else if (tokens[open].type == CSS_TOKEN_NUMBER && open == last - 1U) {
					is_length = tokens[open].number == 0;
					size = 0;
				} else if (tokens[open].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[open], "calc")) {
					int calc_kind;

					index = open + 1U;
					calc_kind = MEDIA_CALC_NUMBER;
					is_length = media_calc_sum(tokens, last, &index, 0, env, &size, &calc_kind) == 0 &&
					    calc_kind == MEDIA_CALC_LENGTH &&
					    media_skip_space(tokens, last, index) == last - 1U;
				}
			}
			if (is_length && size < 0)
				is_length = 0;

			/* What comes before the length is the entry's condition. */
			if (is_length) {
				media_end = open;
				while (media_end > start && tokens[media_end - 1U].type == CSS_TOKEN_WHITESPACE)
					media_end--;
				index = media_skip_space(tokens, media_end, start);
				if (index >= media_end) {
					found = 1;
				} else {
					error = media_condition_holds(&arena, tokens + start, media_end - start, env, &holds);
					if (error != 0) {
						wb_arena_release(&arena);
						return error;
					}
					found = holds;
				}
				if (found)
					*width = size;
			}
		}
		start = end + 1U;
	}
	wb_arena_release(&arena);
	return 0;
}

/*
 * Converts a CSS resolution dimension token into dppx.
 *
 * Accepts x, dppx, dpi, and dpcm; returns EINVAL for any other token or unit.
 */
int
css_resolution_unit(
	const struct css_token *token,
	double *dppx)
{
	int matched;

	/* Requires a dimension token with a known resolution unit. */
	if (token == NULL || dppx == NULL || token->type != CSS_TOKEN_DIMENSION)
		return EINVAL;

	/* Converts dppx/x, dpi, and dpcm into canonical dppx. */
	matched = css_ident_equal(token, "dppx");
	if (!matched)
		matched = css_ident_equal(token, "x");
	if (matched) {
		*dppx = token->number;
		return 0;
	}
	matched = css_ident_equal(token, "dpi");
	if (matched) {
		*dppx = token->number / 96.0;
		return 0;
	}
	matched = css_ident_equal(token, "dpcm");
	if (matched) {
		*dppx = token->number * 2.54 / 96.0;
		return 0;
	}

	/* Reports an unrecognized resolution unit. */
	return EINVAL;
}

/* Writes one query of a list. */
static int
media_write_query(
	const struct css_media_query *query,
	const uint16_t *units,
	struct wb_units *out)
{
	size_t start;
	int all;
	int error;

	/* A query that did not read. */
	if (query->invalid) {
		error = media_write_ascii("not all", out);
		return error;
	}

	/* The word in front. */
	error = 0;
	if (query->restrictor == CSS_MEDIA_NOT)
		error = media_write_ascii("not ", out);
	else if (query->restrictor == CSS_MEDIA_ONLY)
		error = media_write_ascii("only ", out);
	if (error != 0)
		return error;

	/* The type, but all in front of a condition is left out when no word goes before it. */
	if (query->type != NULL) {
		all = css_ident_equal(query->type, "all");
		if (!all || query->restrictor != CSS_MEDIA_PLAIN || query->condition == NULL) {
			start = out->length;
			error = css_serialize_ident_units(query->type->text, query->type->length, out);
			if (error != 0)
				return error;
			media_lower(out, start);
			if (query->condition != NULL)
				error = media_write_ascii(" and ", out);
			if (error != 0)
				return error;
		}
	}

	/* The condition. */
	if (query->condition != NULL)
		error = media_write_condition(query->condition, media_write_test, units, out);
	return error;
}

/* Writes a condition with its parentheses as they were grouped, each leaf as write writes it. */
static int
media_write_condition(
	const struct css_condition *condition,
	media_leaf_writer write,
	const uint16_t *units,
	struct wb_units *out)
{
	const struct css_condition *child;
	const char *word;
	int error;

	/* The node's kind picks what is written. */
	switch (condition->kind) {
	case CSS_CONDITION_LEAF:
		error = write(condition->leaf, units, out);
		return error;
	case CSS_CONDITION_UNKNOWN:
		error = wb_units_append(out, units + condition->source_start, condition->source_end - condition->source_start);
		return error;
	case CSS_CONDITION_NOT:
		error = media_write_ascii("not ", out);
		if (error == 0)
			error = media_write_condition(condition->first, write, units, out);
		return error;
	case CSS_CONDITION_GROUP:
		error = media_write_ascii("(", out);
		if (error == 0)
			error = media_write_condition(condition->first, write, units, out);
		if (error == 0)
			error = media_write_ascii(")", out);
		return error;
	default:
		break;
	}

	/* An and or an or between its children. */
	word = " and ";
	if (condition->kind == CSS_CONDITION_OR)
		word = " or ";
	error = 0;
	for (child = condition->first; error == 0 && child != NULL; child = child->next) {
		if (child != condition->first)
			error = media_write_ascii(word, out);
		if (error == 0)
			error = media_write_condition(child, write, units, out);
	}
	return error;
}

/* Writes a feature in its parentheses, in the form it was written in. */
static int
media_write_test(
	const void *leaf,
	const uint16_t *units,
	struct wb_units *out)
{
	const struct css_media_test *test;
	const char *name;
	int error;

	/* A container's style() is written with its queries. */
	test = leaf;
	if (test->name == MEDIA_NAME_STYLE) {
		error = media_write_style(test, units, out);
		return error;
	}

	/* The parenthesis; a value written first comes before the name. */
	name = media_names[test->name].name;
	error = media_write_ascii("(", out);
	if (error == 0 && test->form == MEDIA_FORM_VALUE_FIRST) {
		error = media_write_value(test, 0, units, out);
		if (error == 0)
			error = media_write_ascii(media_operator_text(media_flip(test->comparison[0])), out);
	}

	/* The name. */
	if (error == 0)
		error = media_write_ascii(name, out);

	/* What follows it. */
	if (error == 0 && test->form == MEDIA_FORM_PLAIN) {
		error = media_write_ascii(": ", out);
		if (error == 0)
			error = media_write_value(test, 0, units, out);
	}
	if (error == 0 && test->form == MEDIA_FORM_NAME_FIRST) {
		error = media_write_ascii(media_operator_text(test->comparison[0]), out);
		if (error == 0)
			error = media_write_value(test, 0, units, out);
	}
	if (error == 0 && test->form == MEDIA_FORM_VALUE_FIRST && test->comparisons == 2) {
		error = media_write_ascii(media_operator_text(test->comparison[1]), out);
		if (error == 0)
			error = media_write_value(test, 1, units, out);
	}

	/* The closing parenthesis. */
	if (error == 0)
		error = media_write_ascii(")", out);
	return error;
}

/* Writes a container's style(): its condition of queries. */
static int
media_write_style(
	const struct css_media_test *test,
	const uint16_t *units,
	struct wb_units *out)
{
	int error;

	/* The function and what it holds. */
	error = media_write_ascii("style(", out);
	if (error == 0)
		error = media_write_condition(test->style, media_write_style_query, units, out);
	if (error == 0)
		error = media_write_ascii(")", out);
	return error;
}

/*
 * Writes a query inside style(): the sides as they were written, comments and
 * all, with one space after a property's colon and around each comparison.
 */
static int
media_write_style_query(
	const void *leaf,
	const uint16_t *units,
	struct wb_units *out)
{
	const struct css_style_query *query;
	const struct css_token *tokens;
	size_t count;
	int sides;
	int side;
	int error;

	/* A name, a name and a value, or the two or three values of a range. */
	query = leaf;
	sides = query->comparisons + 1;
	if (query->form == CSS_STYLE_DECLARED)
		sides = 2;
	error = 0;
	if (query->grouped)
		error = media_write_ascii("(", out);
	for (side = 0; error == 0 && side < sides; side++) {
		/* What goes before the side. */
		if (side > 0 && query->form == CSS_STYLE_DECLARED)
			error = media_write_ascii(": ", out);
		else if (side > 0)
			error = media_write_ascii(media_operator_text(query->comparison[side - 1]), out);

		/* The side's text, nothing for an empty value. */
		tokens = query->sides[side];
		count = query->counts[side];
		if (error == 0 && count != 0)
			error = wb_units_append(out, units + tokens[0].source_start, tokens[count - 1U].source_end - tokens[0].source_start);
	}

	/* The parenthesis of its own closes. */
	if (error == 0 && query->grouped)
		error = media_write_ascii(")", out);
	return error;
}

/* Writes the value of one comparison. */
static int
media_write_value(
	const struct css_media_test *test,
	int slot,
	const uint16_t *units,
	struct wb_units *out)
{
	const struct css_token *tokens;
	size_t count;
	size_t slash;
	size_t index;
	size_t before;
	size_t after;
	size_t start;
	int depth;
	int zero;
	int kind;
	int error;

	/* A keyword is its lower-case spelling. */
	tokens = test->tokens[slot];
	count = test->token_count[slot];
	kind = media_kind_of(media_names[test->name].feature);
	if (kind == MEDIA_VALUE_IDENT) {
		start = out->length;
		error = wb_units_append(out, tokens[0].text, tokens[0].length);
		if (error == 0)
			media_lower(out, start);
		return error;
	}

	/* Anything but a ratio is one value. */
	if (kind != MEDIA_VALUE_RATIO) {
		error = media_write_part(tokens, count, units, out);
		return error;
	}

	/* A ratio is a part over a part, the second 1 when it is left out. */
	depth = 0;
	for (slash = 0; slash < count; slash++) {
		depth = media_depth_after(tokens[slash].type, depth);
		if (depth == 0 && tokens[slash].type == CSS_TOKEN_DELIM && tokens[slash].delim == '/')
			break;
	}

	/* The parts without the white space around the solidus. */
	before = slash;
	while (before > 0 && tokens[before - 1U].type == CSS_TOKEN_WHITESPACE)
		before--;
	after = count;
	if (slash < count)
		after = media_skip_space(tokens, count, slash + 1U);

	/* 0 / 0 is written as the infinite ratio it is. */
	zero = 0;
	if (slash < count && before == 1U && tokens[0].type == CSS_TOKEN_NUMBER && tokens[0].number == 0 &&
	    after < count && tokens[after].type == CSS_TOKEN_NUMBER && tokens[after].number == 0)
		zero = 1;
	if (zero) {
		error = media_write_ascii("1 / 0", out);
		return error;
	}

	/* The numerator, the solidus and the denominator. */
	error = media_write_part(tokens, before, units, out);
	if (error == 0)
		error = media_write_ascii(" / ", out);
	if (error != 0)
		return error;
	if (after < count) {
		index = after;
		error = media_write_part(tokens + index, count - index, units, out);
	} else {
		error = media_write_ascii("1", out);
	}
	return error;
}

/* Writes a number or a math function as style values do, in lower case. */
static int
media_write_part(
	const struct css_token *tokens,
	size_t count,
	const uint16_t *units,
	struct wb_units *out)
{
	const uint16_t *text;
	struct wb_units numbers;
	struct wb_units math;
	size_t length;
	size_t start;
	int handled;
	int error;

	/* The text of the value. */
	text = units + tokens[0].source_start;
	length = tokens[count - 1U].source_end - tokens[0].source_start;
	wb_units_init(&numbers);
	wb_units_init(&math);
	start = out->length;

	/* Its numbers as other browsers write them. */
	handled = 0;
	error = css_number_serialize(text, length, 0, 0, &numbers, &handled);
	if (error == 0 && handled) {
		text = numbers.data;
		length = numbers.length;
	}

	/* A math function simplified. */
	if (error == 0 && tokens[0].type == CSS_TOKEN_FUNCTION) {
		error = wb_units_append(&math, text, length);
		handled = 0;
		if (error == 0)
			error = css_math_canonical(&math, out, &handled);
		if (error == 0 && !handled)
			error = wb_units_append(out, text, length);
	} else if (error == 0) {
		error = wb_units_append(out, text, length);
	}

	/* The units and function names in lower case. */
	if (error == 0)
		media_lower(out, start);
	wb_units_release(&math);
	wb_units_release(&numbers);
	return error;
}

/* Appends ASCII text. */
static int
media_write_ascii(
	const char *text,
	struct wb_units *out)
{
	uint16_t unit;
	size_t index;
	int error;

	/* One unit at a time. */
	error = 0;
	for (index = 0; error == 0 && text[index] != '\0'; index++) {
		unit = (uint16_t)(unsigned char)text[index];
		error = wb_units_append(out, &unit, 1U);
	}
	return error;
}

/* Gives a comparison as it is written, with the space around it. */
static const char *
media_operator_text(
	int comparison)
{
	/* The operator of each. */
	switch (comparison) {
	case MEDIA_AT_LEAST:
		return " >= ";
	case MEDIA_AT_MOST:
		return " <= ";
	case MEDIA_MORE:
		return " > ";
	case MEDIA_LESS:
		return " < ";
	default:
		return " = ";
	}
}

/* Folds the ASCII upper case of what was written from start on. */
static void
media_lower(
	struct wb_units *out,
	size_t start)
{
	size_t index;

	/* Each unit from there. */
	for (index = start; index < out->length; index++) {
		if (out->data[index] >= 'A' && out->data[index] <= 'Z')
			out->data[index] = (uint16_t)(out->data[index] - 'A' + 'a');
	}
}

/*
 * Reads one media query into query.  One that does not read is marked invalid
 * (it is then not all) and keeps nothing.  Returns 0, or ENOMEM.
 */
static int
media_query(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	unsigned features,
	struct css_media_query *query)
{
	const struct css_condition *condition;
	size_t index;
	size_t next;
	int typed;
	int is_not;
	int is_only;
	int error;

	/* The query starts with no word, type or condition, and true of every type. */
	memset(query, 0, sizeof(*query));
	query->restrictor = CSS_MEDIA_PLAIN;
	query->type_matches = 1;
	index = media_skip_space(tokens, count, 0);
	if (index >= count) {
		query->invalid = 1;
		return 0;
	}

	/* A query starts with a word and a type, or is a condition (which may start with not). */
	typed = tokens[index].type == CSS_TOKEN_IDENT;
	is_not = typed && css_ident_equal(&tokens[index], "not");
	is_only = typed && css_ident_equal(&tokens[index], "only");

	/* not before a type, or before a condition. */
	if (is_not) {
		next = media_skip_space(tokens, count, index + 1U);
		if (next < count && tokens[next].type == CSS_TOKEN_IDENT) {
			query->restrictor = CSS_MEDIA_NOT;
			index = next;
		} else {
			typed = 0;
		}
	}

	/* only goes before a type. */
	if (is_only) {
		next = media_skip_space(tokens, count, index + 1U);
		if (next >= count || tokens[next].type != CSS_TOKEN_IDENT) {
			query->invalid = 1;
			return 0;
		}

		/* The type follows. */
		query->restrictor = CSS_MEDIA_ONLY;
		index = next;
	}

	/* A media type and what follows it. */
	if (typed) {
		error = media_type_query(arena, tokens, count, index, features, query);
		return error;
	}

	/* A condition alone, which may join with and or or. */
	error = css_condition_parse(arena, tokens, count, 1, media_leaf_read, &features, &condition);
	if (error == EINVAL) {
		query->invalid = 1;
		return 0;
	}
	if (error != 0)
		return error;

	/* Succeeded: the query is its condition. */
	query->condition = condition;
	return 0;
}

/* Reads a media type at index and the condition that and joins to it. */
static int
media_type_query(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	size_t index,
	unsigned features,
	struct css_media_query *query)
{
	static const char *const reserved[] = {"not", "and", "or", "only", "layer"};
	const struct css_condition *condition;
	struct css_token *type;
	size_t word;
	size_t next;
	int same;
	int error;

	/* The words of the grammar are not types. */
	for (word = 0; word < sizeof(reserved) / sizeof(reserved[0]); word++) {
		same = css_ident_equal(&tokens[index], reserved[word]);
		if (same) {
			query->invalid = 1;
			return 0;
		}
	}

	/* all and screen are this browser's types; any other is not. */
	type = wb_arena_alloc(arena, sizeof(*type));
	if (type == NULL)
		return ENOMEM;
	*type = tokens[index];
	query->type = type;
	same = css_ident_equal(type, "all");
	if (!same)
		same = css_ident_equal(type, "screen");
	query->type_matches = same;

	/* Nothing after the type. */
	index = media_skip_space(tokens, count, index + 1U);
	if (index >= count)
		return 0;

	/* and, then a condition that has no or (and( is a function, not the word). */
	next = media_skip_space(tokens, count, index + 1U);
	same = 0;
	if (tokens[index].type == CSS_TOKEN_IDENT)
		same = css_ident_equal(&tokens[index], "and");
	if (!same) {
		query->invalid = 1;
		return 0;
	}
	error = css_condition_parse(arena, tokens + next, count - next, 0, media_leaf_read, &features, &condition);
	if (error == EINVAL) {
		query->invalid = 1;
		return 0;
	}
	if (error != 0)
		return error;

	/* Succeeded: the type and its condition. */
	query->condition = condition;
	return 0;
}

/*
 * Reads tokens as a condition without a media type (a sizes entry's) and
 * tells whether it holds; one that does not read does not.  Returns 0, or
 * ENOMEM.
 */
static int
media_condition_holds(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	const struct css_media_env *env,
	int *holds)
{
	const struct css_condition *condition;
	unsigned features;
	int value;
	int error;

	/* Reads it with the features of @media. */
	*holds = 0;
	features = CSS_MEDIA_FEATURES_PAGE;
	error = css_condition_parse(arena, tokens, count, 1, media_leaf_read, &features, &condition);
	if (error == EINVAL)
		return 0;
	if (error != 0)
		return error;

	/* Only a condition known to be true holds. */
	value = css_condition_value(condition, media_leaf_holds, (void *)env);
	if (value == 1)
		*holds = 1;

	/* Succeeded: the answer. */
	return 0;
}

/* Reads a parenthesized feature into a test in the arena; EINVAL for a group that is none. */
static int
media_leaf_read(
	void *context,
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	const void **leaf)
{
	struct css_media_test read;
	struct css_media_test *test;
	unsigned features;
	size_t close;
	int error;

	/* Only a parenthesized group is a feature. */
	features = *(const unsigned *)context;
	if (count == 0 || tokens[0].type != CSS_TOKEN_OPEN_PAREN)
		return EINVAL;

	/* What is between the parentheses (all the rest when it is left open). */
	close = media_close(tokens, count, 0);
	memset(&read, 0, sizeof(read));
	error = media_feature_read(arena, tokens + 1, close - 1U, features, &read);
	if (error != 0)
		return error;

	/* A read feature goes into the arena. */
	test = wb_arena_alloc(arena, sizeof(*test));
	if (test == NULL)
		return ENOMEM;
	*test = read;

	/* Succeeded: the leaf is the test. */
	*leaf = test;
	return 0;
}

/*
 * Reads one query of an @container prelude: an optional name and then an
 * optional condition, at least one of them.  Returns 0, EINVAL for a query
 * that drops its rule, or ENOMEM.
 */
static int
media_container_item(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	const struct css_token **name,
	const struct css_condition **condition,
	unsigned *axes)
{
	struct media_container_reading reading;
	size_t index;
	int negation;
	int named;
	int error;

	/* An empty query is none. */
	*name = NULL;
	*condition = NULL;
	*axes = 0U;
	index = media_skip_space(tokens, count, 0);
	if (index >= count)
		return EINVAL;

	/* A name goes first; not starts a condition. */
	if (tokens[index].type == CSS_TOKEN_IDENT) {
		negation = css_ident_equal(&tokens[index], "not");
		if (!negation) {
			named = css_container_name_word(&tokens[index]);
			if (!named)
				return EINVAL;
			*name = &tokens[index];
			index = media_skip_space(tokens, count, index + 1U);
		}
	}

	/* A name alone. */
	if (index >= count)
		return 0;

	/* The condition, whose features are a query container's. */
	reading.features = CSS_MEDIA_FEATURES_CONTAINER;
	reading.axes = 0U;
	error = css_condition_parse(arena, tokens + index, count - index, 1, media_container_leaf_read, &reading, condition);
	if (error != 0)
		return error;

	/* Succeeded: the condition and the axes it measures. */
	*axes = reading.axes;
	return 0;
}

/* Reads a feature of a container's condition, and notes the axes it measures. */
static int
media_container_leaf_read(
	void *context,
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	const void **leaf)
{
	struct media_container_reading *reading;
	const struct css_media_test *test;
	int error;

	/* A style() with a query of custom properties measures no axis; any other is not understood. */
	if (tokens[0].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[0], "style")) {
		error = media_style_read(arena, tokens + 1, media_close(tokens, count, 0) - 1U, leaf);
		return error;
	}

	/* The feature as @media reads one, from the container's table. */
	reading = context;
	error = media_leaf_read(&reading->features, arena, tokens, count, leaf);
	if (error != 0)
		return error;

	/* Succeeded: the axes of the feature are the condition's too. */
	test = *leaf;
	reading->axes |= media_feature_axes(media_names[test->name].feature);
	return 0;
}

/*
 * Reads what is inside a container condition's style() into a test in the
 * arena: a condition of queries in parentheses, or one query.  EINVAL when it
 * is neither, which leaves the whole group unknown, and CSS_CONDITION_PARTLY
 * when something in the condition is.
 */
static int
media_style_read(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	const void **leaf)
{
	const struct css_condition *condition;
	struct css_condition *node;
	struct css_media_test *test;
	struct css_style_query query;
	int error;

	/* A condition of queries; else one query, a condition of one leaf. */
	error = css_condition_parse(arena, tokens, count, 1, media_style_leaf_read, NULL, &condition);
	if (error == EINVAL) {
		error = css_style_query_read(tokens, count, &query);
		if (error != 0)
			return error;
		node = wb_arena_zalloc(arena, sizeof(*node));
		if (node == NULL)
			return ENOMEM;
		node->kind = CSS_CONDITION_LEAF;
		error = media_style_keep(arena, &query, &node->leaf);
		condition = node;
	}
	if (error != 0)
		return error;

	/* The test that holds the condition. */
	test = wb_arena_zalloc(arena, sizeof(*test));
	if (test == NULL)
		return ENOMEM;
	test->name = MEDIA_NAME_STYLE;
	test->style = condition;
	*leaf = test;

	/* Succeeded: the leaf is the test, unknown when part of it is. */
	if (condition->unknown)
		return CSS_CONDITION_PARTLY;
	return 0;
}

/* Reads a group inside style(): a query in parentheses of its own.  A function is none. */
static int
media_style_leaf_read(
	void *context,
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	const void **leaf)
{
	struct css_style_query query;
	size_t close;
	int error;

	/* Only parentheses. */
	(void)context;
	if (tokens[0].type != CSS_TOKEN_OPEN_PAREN)
		return EINVAL;

	/* The query inside them. */
	close = media_close(tokens, count, 0);
	error = css_style_query_read(tokens + 1, close - 1U, &query);
	if (error != 0)
		return error;
	query.grouped = 1;

	/* Succeeded: kept with the rule. */
	error = media_style_keep(arena, &query, leaf);
	return error;
}

/* Copies a query and its sides' tokens into the arena, which lives as long as the rule. */
static int
media_style_keep(
	struct wb_arena *arena,
	const struct css_style_query *query,
	const void **leaf)
{
	struct css_style_query *kept;
	struct css_token *copy;
	int side;

	/* The query itself. */
	kept = wb_arena_alloc(arena, sizeof(*kept));
	if (kept == NULL)
		return ENOMEM;
	*kept = *query;

	/* Each side's tokens; an empty one has none. */
	for (side = 0; side < 3; side++) {
		kept->sides[side] = NULL;
		if (query->counts[side] == 0)
			continue;
		copy = wb_arena_alloc(arena, query->counts[side] * sizeof(*copy));
		if (copy == NULL)
			return ENOMEM;
		memcpy(copy, query->sides[side], query->counts[side] * sizeof(*copy));
		kept->sides[side] = copy;
	}

	/* Succeeded: the leaf is the copy. */
	*leaf = kept;
	return 0;
}

/*
 * Reads tokens as one query inside style(): a custom property's name, the name
 * with a colon and a value (which may be empty), or a range of two or three
 * sides.  The sides point into the tokens.  Returns 0, or EINVAL when they are
 * none of these, as a property that is not custom is.
 */
int
css_style_query_read(
	const struct css_token *tokens,
	size_t count,
	struct css_style_query *query)
{
	size_t start;
	size_t index;
	int custom;
	int error;

	/* Without the spaces around it. */
	memset(query, 0, sizeof(*query));
	start = media_skip_space(tokens, count, 0);
	while (count > start && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	if (start >= count)
		return EINVAL;

	/* A custom property's name, alone or with a colon after it. */
	custom = tokens[start].type == CSS_TOKEN_IDENT && tokens[start].length >= 3U &&
	    tokens[start].text[0] == '-' && tokens[start].text[1] == '-';
	index = media_skip_space(tokens, count, start + 1U);
	if (custom && (index >= count || tokens[index].type == CSS_TOKEN_COLON)) {
		query->sides[0] = &tokens[start];
		query->counts[0] = 1U;
		query->form = CSS_STYLE_NAMED;
		if (index >= count)
			return 0;
		error = media_style_value(tokens + index + 1U, count - index - 1U, query);
		return error;
	}

	/* Anything else has to be a range. */
	error = media_style_range(tokens + start, count - start, query);
	return error;
}

/*
 * Reads the value a query declares: any tokens without a ; or a ! of their own
 * (but !important at the end), a bad string or url, or a closing bracket that
 * closes nothing.
 */
static int
media_style_value(
	const struct css_token *tokens,
	size_t count,
	struct css_style_query *query)
{
	size_t start;
	size_t index;
	size_t next;
	int important;
	int depth;
	int type;

	/* Without the spaces before it (those after it are gone already). */
	start = media_skip_space(tokens, count, 0);
	query->form = CSS_STYLE_DECLARED;
	query->sides[1] = tokens + start;
	query->counts[1] = count - start;

	/* Each token at its depth. */
	depth = 0;
	for (index = start; index < count; index++) {
		type = tokens[index].type;
		if (type == CSS_TOKEN_BAD_STRING || type == CSS_TOKEN_BAD_URL)
			return EINVAL;
		if (depth == 0 && type == CSS_TOKEN_SEMICOLON)
			return EINVAL;
		if (depth == 0 && type == CSS_TOKEN_DELIM && tokens[index].delim == '!') {
			next = media_skip_space(tokens, count, index + 1U);
			important = next + 1U == count && tokens[next].type == CSS_TOKEN_IDENT;
			if (important)
				important = css_ident_equal(&tokens[next], "important");
			if (!important)
				return EINVAL;
		}
		if (depth == 0 && (type == CSS_TOKEN_CLOSE_PAREN || type == CSS_TOKEN_CLOSE_SQUARE || type == CSS_TOKEN_CLOSE_CURLY))
			return EINVAL;
		depth = media_depth_after(type, depth);
	}

	/* Succeeded: the value is one. */
	return 0;
}

/* Reads a range: A op B, or A op B op C with both comparisons pointing the same way. */
static int
media_style_range(
	const struct css_token *tokens,
	size_t count,
	struct css_style_query *query)
{
	size_t start;
	size_t index;
	uint32_t delim;
	int depth;
	int type;
	int same;
	int error;

	/* Each side runs to a comparison outside every bracket. */
	query->form = CSS_STYLE_RANGE;
	start = 0;
	depth = 0;
	index = 0;
	while (index < count) {
		type = tokens[index].type;
		delim = type == CSS_TOKEN_DELIM ? tokens[index].delim : 0U;
		if (depth == 0 && (delim == '<' || delim == '>' || delim == '=')) {
			if (query->comparisons >= 2)
				return EINVAL;
			error = media_style_side(tokens + start, index - start, query, query->comparisons);
			if (error == 0)
				error = media_operator(tokens, count, &index, &query->comparison[query->comparisons]);
			if (error != 0)
				return error;
			query->comparisons++;
			start = index;
			continue;
		}

		/* What a side may not hold. */
		if (type == CSS_TOKEN_BAD_STRING || type == CSS_TOKEN_BAD_URL)
			return EINVAL;
		if (depth == 0 && (type == CSS_TOKEN_COLON || type == CSS_TOKEN_SEMICOLON || delim == '!' ||
		    type == CSS_TOKEN_CLOSE_PAREN || type == CSS_TOKEN_CLOSE_SQUARE || type == CSS_TOKEN_CLOSE_CURLY))
			return EINVAL;
		depth = media_depth_after(type, depth);
		index++;
	}

	/* A range compares, and two comparisons go one way. */
	if (query->comparisons == 0)
		return EINVAL;
	if (query->comparisons == 2) {
		same = media_same_direction(query->comparison[0], query->comparison[1]);
		if (!same)
			return EINVAL;
	}

	/* The last side. */
	error = media_style_side(tokens + start, count - start, query, query->comparisons);
	return error;
}

/* Puts one side of a range into the query without the spaces around it; an empty one is none. */
static int
media_style_side(
	const struct css_token *tokens,
	size_t count,
	struct css_style_query *query,
	int side)
{
	size_t start;

	/* Without the spaces. */
	start = media_skip_space(tokens, count, 0);
	while (count > start && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	if (start >= count)
		return EINVAL;

	/* Succeeded: the side. */
	query->sides[side] = tokens + start;
	query->counts[side] = count - start;
	return 0;
}

/* Tells which axes of a container a feature measures. */
static unsigned
media_feature_axes(
	int feature)
{
	/* The width and height are physical, inline-size and block-size the container's own axes; a shape needs both. */
	switch (feature) {
	case MEDIA_FEATURE_WIDTH:
		return CSS_CONTAINER_AXIS_INLINE;
	case MEDIA_FEATURE_HEIGHT:
		return CSS_CONTAINER_AXIS_BLOCK;
	case MEDIA_FEATURE_INLINE_SIZE:
		return CSS_CONTAINER_AXIS_OWN_INLINE;
	case MEDIA_FEATURE_BLOCK_SIZE:
		return CSS_CONTAINER_AXIS_OWN_BLOCK;
	default:
		return CSS_CONTAINER_AXIS_INLINE | CSS_CONTAINER_AXIS_BLOCK;
	}
}

/* Reads what is inside a feature's parentheses in any of its forms. */
static int
media_feature_read(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	unsigned features,
	struct css_media_test *test)
{
	size_t index;
	int prefix;
	int comparison;
	int kind;
	int error;

	/* A feature that starts with a value is a range. */
	index = media_skip_space(tokens, count, 0);
	if (index >= count)
		return EINVAL;
	if (tokens[index].type != CSS_TOKEN_IDENT) {
		error = media_value_first_read(arena, tokens + index, count - index, features, test);
		return error;
	}

	/* The name. */
	test->name = media_name_find(&tokens[index], features);
	if (test->name < 0)
		return EINVAL;
	prefix = media_names[test->name].prefix;
	kind = media_kind_of(media_names[test->name].feature);
	index = media_skip_space(tokens, count, index + 1U);

	/* The name alone is true unless the feature's value is zero or none; a prefixed name needs a value. */
	if (index >= count) {
		if (prefix != MEDIA_EQUAL)
			return EINVAL;
		test->form = MEDIA_FORM_BOOLEAN;
		media_alone_value(test);
		return 0;
	}

	/* A colon and a value: the prefix says how they compare. */
	if (tokens[index].type == CSS_TOKEN_COLON) {
		test->form = MEDIA_FORM_PLAIN;
		test->comparisons = 1;
		test->comparison[0] = prefix;
		error = media_value_set(arena, tokens + index + 1U, count - index - 1U, features, test, 0);
		return error;
	}

	/* Otherwise a comparison: only a range feature without a prefix takes one. */
	error = media_operator(tokens, count, &index, &comparison);
	if (error != 0)
		return error;
	if (prefix != MEDIA_EQUAL || kind >= MEDIA_VALUE_FLAG)
		return EINVAL;
	test->form = MEDIA_FORM_NAME_FIRST;
	test->comparisons = 1;
	test->comparison[0] = comparison;
	error = media_value_set(arena, tokens + index, count - index, features, test, 0);
	return error;
}

/* Reads a range that starts with a value: value op name [op value]. */
static int
media_value_first_read(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	unsigned features,
	struct css_media_test *test)
{
	size_t value_end;
	size_t index;
	int comparison;
	int second;
	int kind;
	int same;
	int error;

	/* The value runs to the comparison. */
	value_end = 0;
	while (value_end < count) {
		if (tokens[value_end].type == CSS_TOKEN_DELIM &&
		    (tokens[value_end].delim == '<' ||
		     tokens[value_end].delim == '>' ||
		     tokens[value_end].delim == '='))
			break;
		value_end++;
	}

	/* The comparison and the name after it. */
	index = value_end;
	error = media_operator(tokens, count, &index, &comparison);
	if (error != 0)
		return error;
	index = media_skip_space(tokens, count, index);
	if (index >= count || tokens[index].type != CSS_TOKEN_IDENT)
		return EINVAL;
	test->name = media_name_find(&tokens[index], features);
	if (test->name < 0)
		return EINVAL;
	kind = media_kind_of(media_names[test->name].feature);
	if (media_names[test->name].prefix != MEDIA_EQUAL || kind >= MEDIA_VALUE_FLAG)
		return EINVAL;

	/* value op name is name op' value, with the comparison turned round. */
	test->form = MEDIA_FORM_VALUE_FIRST;
	test->comparisons = 1;
	test->comparison[0] = media_flip(comparison);
	error = media_value_set(arena, tokens, value_end, features, test, 0);
	if (error != 0)
		return error;

	/* A second comparison goes the same way as the first: both below or both above. */
	index = media_skip_space(tokens, count, index + 1U);
	if (index >= count)
		return 0;
	error = media_operator(tokens, count, &index, &second);
	if (error != 0)
		return error;
	same = media_same_direction(comparison, second);
	if (!same)
		return EINVAL;
	test->comparisons = 2;
	test->comparison[1] = second;
	error = media_value_set(arena, tokens + index, count - index, features, test, 1);
	return error;
}

/* Reads the value of a comparison into its slot and keeps a copy of its tokens. */
static int
media_value_set(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	unsigned features,
	struct css_media_test *test,
	int slot)
{
	struct css_media_env probe;
	struct css_token *copy;
	size_t start;
	size_t end;
	float value;
	int kind;
	int varies;
	int error;

	/* The value without the white space around it. */
	start = media_skip_space(tokens, count, 0);
	end = count;
	while (end > start && tokens[end - 1U].type == CSS_TOKEN_WHITESPACE)
		end--;
	if (start >= end)
		return EINVAL;
	tokens += start;
	count = end - start;

	/* A keyword feature takes one identifier; any other value may be measured later. */
	varies = 0;
	kind = media_kind_of(media_names[test->name].feature);
	if (kind == MEDIA_VALUE_IDENT) {
		if (count != 1U)
			return EINVAL;
		error = media_ident_value(tokens, test->name, &value);
	} else {
		error = media_varies(tokens, count, features, &varies);
		if (error != 0)
			return error;

		/* A value measured at the test is checked against a stand-in environment now. */
		memset(&probe, 0, sizeof(probe));
		probe.width = 1.0f;
		probe.height = 1.0f;
		probe.viewport_width = 1.0f;
		probe.viewport_height = 1.0f;
		probe.em = CSS_MEDIA_EM_PIXELS;
		probe.rem = CSS_MEDIA_EM_PIXELS;
		error = media_value(tokens, count, kind, varies ? &probe : NULL, &value);
	}
	if (error != 0)
		return error;

	/* The copy lives as long as the leaf. */
	copy = wb_arena_alloc(arena, count * sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	memcpy(copy, tokens, count * sizeof(*copy));
	test->value[slot] = value;
	test->varies[slot] = varies;
	test->tokens[slot] = copy;
	test->token_count[slot] = count;

	/* Succeeded: the value is kept. */
	return 0;
}

/* Reads the keyword a feature takes as its number; EINVAL for one it does not know. */
static int
media_ident_value(
	const struct css_token *token,
	int name,
	float *value)
{
	const struct media_discrete *entry;
	const char *low;
	const char *high;
	size_t index;
	size_t choice;
	int same;
	int differs;
	int feature;

	/* Only an identifier is a keyword. */
	if (token->type != CSS_TOKEN_IDENT)
		return EINVAL;
	feature = media_names[name].feature;

	/* portrait is 0 and landscape 1; light is 0 and dark 1. */
	if (feature == MEDIA_FEATURE_ORIENTATION || feature == MEDIA_FEATURE_COLOR_SCHEME) {
		low = "light";
		high = "dark";
		if (feature == MEDIA_FEATURE_ORIENTATION) {
			low = "portrait";
			high = "landscape";
		}

		/* The first keyword. */
		same = css_ident_equal(token, low);
		if (same) {
			*value = 0;
			return 0;
		}

		/* The other. */
		same = css_ident_equal(token, high);
		if (!same)
			return EINVAL;
		*value = 1;
		return 0;
	}

	/* The window is browser (0) or fullscreen (1); the other display modes are never this browser's (2). */
	if (feature == MEDIA_FEATURE_DISPLAY_MODE) {
		same = css_ident_equal(token, "browser");
		if (same) {
			*value = 0;
			return 0;
		}

		/* The window made fullscreen. */
		same = css_ident_equal(token, "fullscreen");
		if (same) {
			*value = 1;
			return 0;
		}

		/* The modes of installed applications. */
		for (index = 0; index < sizeof(media_other_modes) / sizeof(media_other_modes[0]); index++) {
			same = css_ident_equal(token, media_other_modes[index]);
			if (same) {
				*value = 2;
				return 0;
			}
		}
		return EINVAL;
	}

	/* enabled is 1, none 0, and initial-only holds nowhere. */
	if (feature == MEDIA_FEATURE_SCRIPTING) {
		same = css_ident_equal(token, "enabled");
		if (same) {
			*value = 1;
			return 0;
		}

		/* Scripting switched off. */
		same = css_ident_equal(token, "none");
		if (same) {
			*value = 0;
			return 0;
		}

		/* Only while the page loads, which this browser never is. */
		same = css_ident_equal(token, "initial-only");
		if (!same)
			return EINVAL;
		*value = -1;
		return 0;
	}

	/* A discrete feature is true of the value this browser has and false of the others it knows. */
	for (index = 0; media_discretes[index].name != NULL; index++) {
		differs = strcmp(media_discretes[index].name, media_names[name].name);
		if (differs != 0)
			continue;
		entry = &media_discretes[index];
		same = css_ident_equal(token, entry->current);
		if (same) {
			*value = 1;
			return 0;
		}

		/* The other values of the feature. */
		for (choice = 0; choice < 6 && entry->others[choice] != NULL; choice++) {
			same = css_ident_equal(token, entry->others[choice]);
			if (same) {
				*value = 0;
				return 0;
			}
		}
		break;
	}

	/* A value the feature does not have. */
	return EINVAL;
}

/* Sets the answer of a discrete feature written alone: true unless its value is none or no-preference. */
static void
media_alone_value(
	struct css_media_test *test)
{
	size_t index;
	int differs;
	int off;

	/* The others are measured at the test. */
	if (media_names[test->name].feature != MEDIA_FEATURE_DISCRETE)
		return;

	/* The value the browser has. */
	for (index = 0; media_discretes[index].name != NULL; index++) {
		differs = strcmp(media_discretes[index].name, media_names[test->name].name);
		if (differs != 0)
			continue;
		off = 0;
		differs = strcmp(media_discretes[index].current, "none");
		if (differs == 0)
			off = 1;
		differs = strcmp(media_discretes[index].current, "no-preference");
		if (differs == 0)
			off = 1;
		if (!off)
			test->value[0] = 1;
		return;
	}
}

/* Finds a feature's name in the tables asked for; -1 when it has none. */
static int
media_name_find(
	const struct css_token *token,
	unsigned features)
{
	int index;
	int same;

	/* Compares with each name of the tables. */
	for (index = 0; media_names[index].name != NULL; index++) {
		if ((media_names[index].tables & features) == 0U)
			continue;
		same = css_ident_equal(token, media_names[index].name);
		if (same)
			return index;
	}

	/* No such feature. */
	return -1;
}

/* Tells the kind of value a feature takes. */
static int
media_kind_of(
	int feature)
{
	/* The measure of the feature picks it. */
	switch (feature) {
	case MEDIA_FEATURE_WIDTH:
	case MEDIA_FEATURE_HEIGHT:
	case MEDIA_FEATURE_INLINE_SIZE:
	case MEDIA_FEATURE_BLOCK_SIZE:
	case MEDIA_FEATURE_DEVICE_WIDTH:
	case MEDIA_FEATURE_DEVICE_HEIGHT:
		return MEDIA_VALUE_LENGTH;
	case MEDIA_FEATURE_ASPECT_RATIO:
	case MEDIA_FEATURE_DEVICE_ASPECT_RATIO:
		return MEDIA_VALUE_RATIO;
	case MEDIA_FEATURE_RESOLUTION:
		return MEDIA_VALUE_RESOLUTION;
	case MEDIA_FEATURE_PIXEL_RATIO:
		return MEDIA_VALUE_NUMBER;
	case MEDIA_FEATURE_COLOR:
	case MEDIA_FEATURE_MONOCHROME:
	case MEDIA_FEATURE_COLOR_INDEX:
	case MEDIA_FEATURE_SEGMENTS:
		return MEDIA_VALUE_INTEGER;
	case MEDIA_FEATURE_GRID:
	case MEDIA_FEATURE_TRANSFORM_3D:
		return MEDIA_VALUE_FLAG;
	default:
		return MEDIA_VALUE_IDENT;
	}
}

/* Tells whether a dimension is measured against a font (em, rem, lh and the like). */
static int
media_font_unit(
	const struct css_token *token)
{
	static const char *const units[] = {"em", "rem", "ex", "ch", "rex", "rch", "cap", "rcap", "ic", "ric", "lh", "rlh"};
	size_t index;
	int same;

	/* Compares with each unit of a font. */
	for (index = 0; index < sizeof(units) / sizeof(units[0]); index++) {
		same = css_ident_equal(token, units[index]);
		if (same)
			return 1;
	}

	/* Not one of them. */
	return 0;
}

/* Tells whether a token's unit is one a font measures (ex, ch, cap, ic and their root forms). */
static int
media_measured_unit(
	const struct css_token *token)
{
	static const char *const units[] = {"ex", "ch", "rex", "rch", "cap", "rcap", "ic", "ric"};
	size_t index;
	int same;

	/* Compares with each of them. */
	for (index = 0; index < sizeof(units) / sizeof(units[0]); index++) {
		same = css_ident_equal(token, units[index]);
		if (same)
			return 1;
	}

	/* Not one of them. */
	return 0;
}

/*
 * Tells whether a value must be measured at each test: it has a viewport
 * unit or a unit a font measures, or, in a container's query, any unit of its
 * font.
 */
static int
media_varies(
	const struct css_token *tokens,
	size_t count,
	unsigned features,
	int *varies)
{
	struct css_media_env probe;
	float ignored;
	size_t index;
	int fixed;
	int measured;
	int font;
	int measured_unit;

	/* A stand-in environment tells a viewport unit from an unknown one. */
	memset(&probe, 0, sizeof(probe));
	probe.width = 1.0f;
	probe.height = 1.0f;
	probe.viewport_width = 1.0f;
	probe.viewport_height = 1.0f;
	probe.em = CSS_MEDIA_EM_PIXELS;
	probe.rem = CSS_MEDIA_EM_PIXELS;
	*varies = 0;

	/* Looks at each dimension of the value. */
	for (index = 0; index < count; index++) {
		if (tokens[index].type != CSS_TOKEN_DIMENSION)
			continue;
		fixed = media_length_unit(&tokens[index], NULL, &ignored);
		measured = media_length_unit(&tokens[index], &probe, &ignored);
		font = media_font_unit(&tokens[index]);
		measured_unit = media_measured_unit(&tokens[index]);

		/* A viewport unit is one that only the environment gives. */
		if (fixed != 0 && measured == 0)
			*varies = 1;

		/* A font is known only when it is measured: the initial one for the units that are not ratios of its size, a container's for all. */
		if (measured_unit || (font && (features & CSS_MEDIA_FEATURES_CONTAINER) != 0U))
			*varies = 1;
	}

	/* Succeeded: the answer. */
	return 0;
}

/* Reads a numeric value of a kind (env NULL for a value that does not depend on one). */
static int
media_value(
	const struct css_token *tokens,
	size_t count,
	int kind,
	const struct css_media_env *env,
	float *value)
{
	const struct css_token *token;
	int math;
	int error;

	/* A ratio is one or two numbers. */
	token = &tokens[0];
	if (kind == MEDIA_VALUE_RATIO) {
		error = media_ratio(tokens, count, env, value);
		return error;
	}

	/* A math function of the kind. */
	math = token->type == CSS_TOKEN_FUNCTION;
	if (math) {
		if (kind == MEDIA_VALUE_LENGTH)
			error = media_math(tokens, count, env, MEDIA_CALC_LENGTH, value);
		else if (kind == MEDIA_VALUE_RESOLUTION)
			error = media_math(tokens, count, env, MEDIA_CALC_RESOLUTION, value);
		else if (kind == MEDIA_VALUE_FLAG)
			error = EINVAL;
		else
			error = media_math(tokens, count, env, MEDIA_CALC_NUMBER, value);
		return error;
	}

	/* Otherwise one token. */
	if (count != 1U)
		return EINVAL;

	/* The kind picks what the token may be. */
	switch (kind) {
	case MEDIA_VALUE_LENGTH:
		if (token->type == CSS_TOKEN_NUMBER && token->number == 0) {
			*value = 0;
			return 0;
		}

		/* Otherwise a length with a unit. */
		if (token->type != CSS_TOKEN_DIMENSION)
			return EINVAL;
		error = media_length_unit(token, env, value);
		return error;
	case MEDIA_VALUE_RESOLUTION:
		if (token->type != CSS_TOKEN_DIMENSION)
			return EINVAL;
		error = media_resolution_unit(token, value);
		return error;
	case MEDIA_VALUE_NUMBER:
		if (token->type != CSS_TOKEN_NUMBER)
			return EINVAL;
		break;
	case MEDIA_VALUE_INTEGER:
		if (token->type != CSS_TOKEN_NUMBER || !token->integer)
			return EINVAL;
		break;
	case MEDIA_VALUE_FLAG:
		if (token->type != CSS_TOKEN_NUMBER || !token->integer)
			return EINVAL;
		if (token->number != 0 && token->number != 1)
			return EINVAL;
		break;
	default:
		return EINVAL;
	}

	/* Succeeded: the number. */
	*value = (float)token->number;
	return 0;
}

/* Reads a ratio: a number, or a number / a number; dividing by zero is infinite. */
static int
media_ratio(
	const struct css_token *tokens,
	size_t count,
	const struct css_media_env *env,
	float *value)
{
	float part[2];
	size_t index;
	int side;
	int kind;
	int error;

	/* The numerator and, after a solidus, the denominator (1 when there is none). */
	part[1] = 1.0f;
	index = 0;
	for (side = 0; side < 2; side++) {
		index = media_skip_space(tokens, count, index);
		if (index >= count ||
		    (tokens[index].type != CSS_TOKEN_NUMBER && tokens[index].type != CSS_TOKEN_FUNCTION))
			return EINVAL;
		error = media_calc_atom(tokens, count, &index, 0, env, &part[side], &kind);
		if (error != 0)
			return error;
		if (kind != MEDIA_CALC_NUMBER || part[side] < 0)
			return EINVAL;

		/* The end of the value, or the solidus before the denominator. */
		index = media_skip_space(tokens, count, index);
		if (index >= count)
			break;
		if (side == 1 || tokens[index].type != CSS_TOKEN_DELIM || tokens[index].delim != '/')
			return EINVAL;
		index++;
	}

	/* Anything over zero is infinite. */
	if (part[1] == 0)
		*value = (float)HUGE_VAL;
	else
		*value = part[0] / part[1];

	/* Succeeded: the ratio is read. */
	return 0;
}

/* Reads a math function that takes the whole value and gives a kind. */
static int
media_math(
	const struct css_token *tokens,
	size_t count,
	const struct css_media_env *env,
	int kind,
	float *value)
{
	size_t index;
	int made;
	int error;

	/* The function is the whole value. */
	index = 0;
	error = media_calc_atom(tokens, count, &index, 0, env, value, &made);
	if (error != 0)
		return error;
	index = media_skip_space(tokens, count, index);
	if (index != count || made != kind)
		return EINVAL;

	/* Succeeded: the value is read. */
	return 0;
}

/* Reads a comparison operator (<, <=, >, >=, =) at *index and moves past it. */
static int
media_operator(
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	int *comparison)
{
	uint32_t first;
	int equals;

	/* The first delimiter. */
	*index = media_skip_space(tokens, count, *index);
	if (*index >= count || tokens[*index].type != CSS_TOKEN_DELIM)
		return EINVAL;
	first = tokens[*index].delim;
	(*index)++;

	/* An = straight after < or > makes it inclusive. */
	equals = 0;
	if (first != '=' &&
	    *index < count &&
	    tokens[*index].type == CSS_TOKEN_DELIM &&
	    tokens[*index].delim == '=') {
		equals = 1;
		(*index)++;
	}

	/* The operator the two make. */
	switch (first) {
	case '=':
		*comparison = MEDIA_EQUAL;
		return 0;
	case '<':
		*comparison = MEDIA_LESS;
		if (equals)
			*comparison = MEDIA_AT_MOST;
		return 0;
	case '>':
		*comparison = MEDIA_MORE;
		if (equals)
			*comparison = MEDIA_AT_LEAST;
		return 0;
	default:
		return EINVAL;
	}
}

/* Turns a comparison round, for a value written before the feature. */
static int
media_flip(
	int comparison)
{
	/* The mirror of each comparison. */
	switch (comparison) {
	case MEDIA_AT_LEAST:
		return MEDIA_AT_MOST;
	case MEDIA_AT_MOST:
		return MEDIA_AT_LEAST;
	case MEDIA_MORE:
		return MEDIA_LESS;
	case MEDIA_LESS:
		return MEDIA_MORE;
	default:
		return comparison;
	}
}

/* Tells whether two comparisons of a range point the same way (both < or <=, or both > or >=). */
static int
media_same_direction(
	int first,
	int second)
{
	/* Both below. */
	if ((first == MEDIA_LESS || first == MEDIA_AT_MOST) && (second == MEDIA_LESS || second == MEDIA_AT_MOST))
		return 1;

	/* Both above. */
	if ((first == MEDIA_MORE || first == MEDIA_AT_LEAST) && (second == MEDIA_MORE || second == MEDIA_AT_LEAST))
		return 1;

	/* An = or two ways. */
	return 0;
}

/* Tells whether left stands to right as a comparison of a range says (see internal.h). */
int
css_range_compare(
	double left,
	int comparison,
	double right)
{
	/* The comparison. */
	switch (comparison) {
	case MEDIA_AT_LEAST:
		return left >= right;
	case MEDIA_AT_MOST:
		return left <= right;
	case MEDIA_MORE:
		return left > right;
	case MEDIA_LESS:
		return left < right;
	default:
		return left == right;
	}
}

/* Answers a condition's leaf from the environment (1 or 0). */
static int
media_leaf_holds(
	void *context,
	const void *leaf)
{
	int holds;

	/* The leaf is a test of this file. */
	holds = media_test_holds(leaf, context);

	/* Reports the answer. */
	return holds;
}

/* Tells whether one test holds for the viewport. */
static int
media_test_holds(
	const struct css_media_test *test,
	const struct css_media_env *env)
{
	float width;
	float height;
	float device_width;
	float device_height;
	float actual;
	float bound;
	int feature;
	int holds;
	int slot;
	int error;

	/* A style() is the container's to answer, query by query. */
	if (test->name == MEDIA_NAME_STYLE) {
		if (env->style == NULL)
			return -1;
		holds = css_condition_value(test->style, media_style_holds, (void *)env);
		return holds;
	}

	/* Nor is a size of a container without one. */
	if (env->sizeless)
		return -1;

	/* A discrete feature was decided when it was read. */
	feature = media_names[test->name].feature;
	if (feature == MEDIA_FEATURE_DISCRETE)
		return test->value[0] != 0;

	/* The viewport, and the screen (the viewport where the screen is not known). */
	width = env->width;
	height = env->height;
	device_width = env->device_width;
	device_height = env->device_height;
	if (device_width <= 0 || device_height <= 0) {
		device_width = width;
		device_height = height;
	}

	/* The feature's value in this viewport. */
	actual = 0;
	switch (feature) {
	case MEDIA_FEATURE_WIDTH:
		actual = width;
		break;
	case MEDIA_FEATURE_HEIGHT:
		actual = height;
		break;
	case MEDIA_FEATURE_INLINE_SIZE:
		actual = env->vertical ? height : width;
		break;
	case MEDIA_FEATURE_BLOCK_SIZE:
		actual = env->vertical ? width : height;
		break;
	case MEDIA_FEATURE_ASPECT_RATIO:
		if (height > 0)
			actual = width / height;
		break;
	case MEDIA_FEATURE_DEVICE_WIDTH:
		actual = device_width;
		break;
	case MEDIA_FEATURE_DEVICE_HEIGHT:
		actual = device_height;
		break;
	case MEDIA_FEATURE_DEVICE_ASPECT_RATIO:
		if (device_height > 0)
			actual = device_width / device_height;
		break;
	case MEDIA_FEATURE_ORIENTATION:
		if (width > height)
			actual = 1;
		break;
	case MEDIA_FEATURE_COLOR:
		/* The current color output model has eight bits per component. */
		actual = 8;
		break;
	case MEDIA_FEATURE_SEGMENTS:
	case MEDIA_FEATURE_TRANSFORM_3D:
		/* The viewport is one segment, and 3d transforms are drawn. */
		actual = 1;
		break;
	case MEDIA_FEATURE_MONOCHROME:
	case MEDIA_FEATURE_COLOR_INDEX:
	case MEDIA_FEATURE_GRID:
		/* Color output, without a color table, on a screen that is no grid. */
		actual = 0;
		break;
	case MEDIA_FEATURE_RESOLUTION:
	case MEDIA_FEATURE_PIXEL_RATIO:
		/* The document's device pixels per CSS pixel. */
		actual = env->resolution;
		break;
	case MEDIA_FEATURE_COLOR_SCHEME:
		/* The view's scheme: 0 light, 1 dark. */
		if (env->dark)
			actual = 1;
		break;
	case MEDIA_FEATURE_DISPLAY_MODE:
		/* The program's window: 0 browser, 1 fullscreen. */
		if (env->fullscreen)
			actual = 1;
		break;
	case MEDIA_FEATURE_SCRIPTING:
		/* The document's scripting: 1 enabled, 0 none. */
		if (env->scripting)
			actual = 1;
		break;
	default:
		return 0;
	}

	/* Alone, the feature is true unless it is zero; either orientation and either scheme is something. */
	if (test->form == MEDIA_FORM_BOOLEAN) {
		if (feature == MEDIA_FEATURE_ORIENTATION || feature == MEDIA_FEATURE_COLOR_SCHEME || feature == MEDIA_FEATURE_DISPLAY_MODE)
			return 1;
		return actual != 0;
	}

	/* Every comparison of a range must hold. */
	for (slot = 0; slot < test->comparisons; slot++) {
		bound = test->value[slot];
		if (test->varies[slot]) {
			error = media_value(test->tokens[slot], test->token_count[slot], media_kind_of(feature), env, &bound);
			if (error != 0)
				return 0;
		}

		/* The comparison with the bound. */
		holds = css_range_compare(actual, test->comparison[slot], bound);
		if (!holds)
			return 0;
	}

	/* Every comparison held. */
	return 1;
}

/* Answers a query of a container's style() from the environment. */
static int
media_style_holds(
	void *context,
	const void *leaf)
{
	const struct css_media_env *env;
	int holds;

	/* The leaf is a query of this file. */
	env = context;
	holds = env->style(env->measure_context, leaf);
	return holds;
}

/* Tells whether one query holds: its type, its condition, then its not; unknown does not hold. */
static int
media_query_holds(
	const struct css_media_query *query,
	const struct css_media_env *env)
{
	int value;

	/* A query that did not read is not all. */
	if (query->invalid)
		return 0;

	/* A type that is not this browser's is false whatever its condition says. */
	value = 1;
	if (query->type != NULL && !query->type_matches)
		value = 0;
	else if (query->condition != NULL)
		value = css_condition_value(query->condition, media_leaf_holds, (void *)env);

	/* not turns a known answer round. */
	if (query->restrictor == CSS_MEDIA_NOT && value >= 0)
		value = !value;

	/* Only a true query holds. */
	if (value != 1)
		return 0;
	return 1;
}

/* Finds the parenthesis that closes the one at open (count when there is none). */
static size_t
media_close(
	const struct css_token *tokens,
	size_t count,
	size_t open)
{
	size_t index;
	int depth;

	/* Counts the groups opened inside. */
	depth = 1;
	for (index = open + 1U; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_OPEN_PAREN || tokens[index].type == CSS_TOKEN_FUNCTION)
			depth++;
		if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN) {
			depth--;
			if (depth == 0)
				return index;
		}
	}

	/* Never closed. */
	return count;
}

/* Gives the bracket depth after a token of a type, which a stray closer does not lower below 0. */
static int
media_depth_after(
	int type,
	int depth)
{
	/* Openers go down a level. */
	if (type == CSS_TOKEN_OPEN_PAREN || type == CSS_TOKEN_FUNCTION ||
	    type == CSS_TOKEN_OPEN_SQUARE || type == CSS_TOKEN_OPEN_CURLY)
		return depth + 1;

	/* Closers come back up. */
	if ((type == CSS_TOKEN_CLOSE_PAREN || type == CSS_TOKEN_CLOSE_SQUARE || type == CSS_TOKEN_CLOSE_CURLY) && depth > 0)
		return depth - 1;

	/* Anything else is at the same level. */
	return depth;
}

/*
 * The pixels of one font unit (measure, CSS_FONT_MEASURE_*; root: of the root's
 * font): what the environment measures, else a ratio of its em or rem, or of
 * the initial font without an environment.
 */
static float
media_font_measure(
	const struct css_media_env *env,
	int measure,
	int root)
{
	float measured;
	float size;
	float ratio;

	/* The environment's own measure, where it has a font to ask; a negative one leaves the ratio. */
	if (env != NULL && env->measure != NULL) {
		measured = env->measure(env->measure_context, measure, root);
		if (measured >= 0.0f)
			return measured;
	}

	/* The size the unit is a ratio of. */
	size = CSS_MEDIA_EM_PIXELS;
	if (env != NULL) {
		size = env->em;
		if (root)
			size = env->rem;
	}

	/* Each measure's own ratio; the digit 0 and the letter x share one. */
	switch (measure) {
	case CSS_FONT_MEASURE_CAP:
		ratio = CSS_FONT_CAP_RATIO;
		break;
	case CSS_FONT_MEASURE_IDEOGRAPH:
		ratio = CSS_FONT_IC_RATIO;
		break;
	default:
		ratio = CSS_FONT_EX_RATIO;
		break;
	}

	/* Succeeded: the ratio of the size. */
	return size * ratio;
}

/*
 * Reads a dimension token as a length in pixels: the absolute units, the units
 * of the environment's font and of the root's (ex, ch, cap, ic and rex, rch,
 * rcap, ric: measured where the environment has a font to ask, else ratios of
 * its em and rem, or of the initial font without one), and, with an
 * environment, the viewport units.  Returns EINVAL for any other unit.
 */
static int
media_length_unit(
	const struct css_token *token,
	const struct css_media_env *env,
	float *value)
{
	struct css_token rest;
	float number;
	float scale;
	float em;
	float rem;
	float line;
	float root_line;
	int error;

	/* The font sizes. */
	number = (float)token->number;
	em = CSS_MEDIA_EM_PIXELS;
	rem = CSS_MEDIA_EM_PIXELS;
	if (env != NULL) {
		em = env->em;
		rem = env->rem;
	}

	/* The line heights: those given, else a normal one of the font (1.2 times its size, as the styles take it). */
	line = em * 1.2f;
	root_line = rem * 1.2f;
	if (env != NULL && env->lh > 0.0f)
		line = env->lh;
	if (env != NULL && env->rlh > 0.0f)
		root_line = env->rlh;

	/* The units of a fixed size or of the font. */
	if (css_ident_equal(token, "px")) {
		*value = number;
		return 0;
	}
	if (css_ident_equal(token, "em")) {
		*value = number * em;
		return 0;
	}
	if (css_ident_equal(token, "rem")) {
		*value = number * rem;
		return 0;
	}
	if (css_ident_equal(token, "ex")) {
		*value = number * media_font_measure(env, CSS_FONT_MEASURE_X, 0);
		return 0;
	}
	if (css_ident_equal(token, "ch")) {
		*value = number * media_font_measure(env, CSS_FONT_MEASURE_ZERO, 0);
		return 0;
	}
	if (css_ident_equal(token, "cap")) {
		*value = number * media_font_measure(env, CSS_FONT_MEASURE_CAP, 0);
		return 0;
	}
	if (css_ident_equal(token, "ic")) {
		*value = number * media_font_measure(env, CSS_FONT_MEASURE_IDEOGRAPH, 0);
		return 0;
	}
	if (css_ident_equal(token, "rex")) {
		*value = number * media_font_measure(env, CSS_FONT_MEASURE_X, 1);
		return 0;
	}
	if (css_ident_equal(token, "rch")) {
		*value = number * media_font_measure(env, CSS_FONT_MEASURE_ZERO, 1);
		return 0;
	}
	if (css_ident_equal(token, "rcap")) {
		*value = number * media_font_measure(env, CSS_FONT_MEASURE_CAP, 1);
		return 0;
	}
	if (css_ident_equal(token, "ric")) {
		*value = number * media_font_measure(env, CSS_FONT_MEASURE_IDEOGRAPH, 1);
		return 0;
	}
	if (css_ident_equal(token, "lh")) {
		*value = number * line;
		return 0;
	}
	if (css_ident_equal(token, "rlh")) {
		*value = number * root_line;
		return 0;
	}
	if (css_ident_equal(token, "cm")) {
		*value = number * 96.0f / 2.54f;
		return 0;
	}
	if (css_ident_equal(token, "mm")) {
		*value = number * 96.0f / 25.4f;
		return 0;
	}
	if (css_ident_equal(token, "q")) {
		*value = number * 96.0f / 101.6f;
		return 0;
	}
	if (css_ident_equal(token, "in")) {
		*value = number * 96.0f;
		return 0;
	}
	if (css_ident_equal(token, "pt")) {
		*value = number * 96.0f / 72.0f;
		return 0;
	}
	if (css_ident_equal(token, "pc")) {
		*value = number * 16.0f;
		return 0;
	}

	/* The container-relative units, of the query containers around the one a condition is about, else of the viewport. */
	if (env == NULL)
		return EINVAL;
	error = media_query_unit(token, env, &scale);
	if (error == 0) {
		*value = number * scale / 100.0f;
		return 0;
	}

	/* The viewport units (with the d, s and l forms of the same size). */
	rest = *token;
	if (rest.length >= 3U && (rest.text[1] == 'v' || rest.text[1] == 'V') &&
	    (rest.text[0] == 'd' || rest.text[0] == 'D' ||
	     rest.text[0] == 's' || rest.text[0] == 'S' ||
	     rest.text[0] == 'l' || rest.text[0] == 'L')) {
		rest.text++;
		rest.length--;
	}
	if (css_ident_equal(&rest, "vw") || css_ident_equal(&rest, "vi"))
		scale = env->viewport_width;
	else if (css_ident_equal(&rest, "vh") || css_ident_equal(&rest, "vb"))
		scale = env->viewport_height;
	else if (css_ident_equal(&rest, "vmin"))
		scale = env->viewport_width < env->viewport_height ? env->viewport_width : env->viewport_height;
	else if (css_ident_equal(&rest, "vmax"))
		scale = env->viewport_width > env->viewport_height ? env->viewport_width : env->viewport_height;
	else
		return EINVAL;
	*value = number * scale / 100.0f;
	return 0;
}

/* Gives the size a container-relative unit is a hundredth of in an environment; EINVAL for any other unit. */
static int
media_query_unit(
	const struct css_token *token,
	const struct css_media_env *env,
	float *size)
{
	static const char *const units[] = {"cqw", "cqh", "cqi", "cqb", "cqmin", "cqmax"};
	float sides[2];
	size_t unit;
	int vertical;
	int same;

	/* Which of them it is. */
	for (unit = 0; unit < sizeof(units) / sizeof(units[0]); unit++) {
		same = css_ident_equal(token, units[unit]);
		if (same)
			break;
	}
	if (unit == sizeof(units) / sizeof(units[0]))
		return EINVAL;

	/* The two sizes. */
	sides[0] = env->viewport_width;
	sides[1] = env->viewport_height;
	for (vertical = 0; vertical < 2 && env->query_size != NULL; vertical++)
		sides[vertical] = env->query_size(env->measure_context, vertical);

	/* The inline and block sizes follow the writing mode of what the condition is about. */
	if (unit < 4U)
		*size = sides[unit < 2U ? unit : (unit - 2U) ^ (size_t)(env->vertical != 0)];
	else if ((unit == 4U) == (sides[0] < sides[1]))
		*size = sides[0];
	else
		*size = sides[1];

	/* Succeeded: the size. */
	return 0;
}

/* Reads a dimension token as a resolution in dppx. */
static int
media_resolution_unit(
	const struct css_token *token,
	float *value)
{
	double dppx;
	int error;

	/* Converts the resolution token using the shared CSS unit helper. */
	error = css_resolution_unit(token, &dppx);
	if (error != 0)
		return error;

	/* Stores the resolution in single precision for media evaluation. */
	*value = (float)dppx;
	return 0;
}

/* Reads a term of a math function: a number, a dimension, a parenthesized sum, or calc(), min(), max() or clamp(). */
static int
media_calc_atom(
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	int depth,
	const struct css_media_env *env,
	float *value,
	int *kind)
{
	const struct css_token *token;
	int which;
	int error;

	/* The token. */
	*index = media_skip_space(tokens, count, *index);
	if (*index >= count || depth > MEDIA_CALC_DEPTH)
		return EINVAL;
	token = &tokens[*index];

	/* A number. */
	if (token->type == CSS_TOKEN_NUMBER) {
		*value = (float)token->number;
		*kind = MEDIA_CALC_NUMBER;
		(*index)++;
		return 0;
	}

	/* A CSS math constant inside a math function. */
	if (depth > 0 && token->type == CSS_TOKEN_IDENT) {
		if (css_ident_equal(token, "e")) {
			*value = 2.71828182845904523536f;
		} else if (css_ident_equal(token, "pi")) {
			*value = 3.14159265358979323846f;
		} else if (css_ident_equal(token, "infinity")) {
			*value = INFINITY;
		} else if (css_ident_equal(token, "-infinity")) {
			*value = -INFINITY;
		} else if (css_ident_equal(token, "nan")) {
			*value = NAN;
		} else {
			return EINVAL;
		}
		*kind = MEDIA_CALC_NUMBER;
		(*index)++;
		return 0;
	}

	/* A length or a resolution. */
	if (token->type == CSS_TOKEN_DIMENSION) {
		*kind = MEDIA_CALC_LENGTH;
		error = media_length_unit(token, env, value);
		if (error != 0) {
			*kind = MEDIA_CALC_RESOLUTION;
			error = media_resolution_unit(token, value);
		}
		if (error != 0)
			return error;
		(*index)++;
		return 0;
	}

	/* A group, or a nested calc(). */
	if (token->type == CSS_TOKEN_OPEN_PAREN || (token->type == CSS_TOKEN_FUNCTION && css_ident_equal(token, "calc"))) {
		(*index)++;
		error = media_calc_sum(tokens, count, index, depth + 1, env, value, kind);
		if (error != 0)
			return error;
		error = media_calc_close(tokens, count, index);
		return error;
	}

	/* The functions that choose among their arguments. */
	which = -1;
	if (token->type == CSS_TOKEN_FUNCTION && css_ident_equal(token, "min"))
		which = 0;
	else if (token->type == CSS_TOKEN_FUNCTION && css_ident_equal(token, "max"))
		which = 1;
	else if (token->type == CSS_TOKEN_FUNCTION && css_ident_equal(token, "clamp"))
		which = 2;
	if (which < 0)
		return EINVAL;
	(*index)++;
	error = media_calc_choice(tokens, count, index, depth, env, which, value, kind);
	return error;
}

/* Reads the arguments of min() (which 0), max() (1) or clamp() (2), all of one kind, and picks the value. */
static int
media_calc_choice(
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	int depth,
	const struct css_media_env *env,
	int which,
	float *value,
	int *kind)
{
	float bounds[3];
	float item;
	float picked;
	int item_kind;
	int args;
	int error;

	/* Reads the arguments between commas. */
	args = 0;
	picked = 0;
	for (;;) {
		error = media_calc_sum(tokens, count, index, depth + 1, env, &item, &item_kind);
		if (error != 0)
			return error;
		if (args == 0)
			*kind = item_kind;
		else if (item_kind != *kind)
			return EINVAL;

		/* min() keeps the least and max() the greatest; clamp() needs all three. */
		if (args == 0 || (which == 0 && item < picked) || (which == 1 && item > picked))
			picked = item;
		if (args < 3)
			bounds[args] = item;
		args++;

		/* A comma brings another argument. */
		*index = media_skip_space(tokens, count, *index);
		if (*index >= count || tokens[*index].type != CSS_TOKEN_COMMA)
			break;
		(*index)++;
	}

	/* clamp(low, value, high) is the value held between the other two. */
	if (which == 2) {
		if (args != 3)
			return EINVAL;
		picked = bounds[1];
		if (picked > bounds[2])
			picked = bounds[2];
		if (picked < bounds[0])
			picked = bounds[0];
	}

	/* The closing parenthesis. */
	error = media_calc_close(tokens, count, index);
	if (error != 0)
		return error;

	/* Succeeded: the chosen value. */
	*value = picked;
	return 0;
}

/* Moves past a math function's closing parenthesis, which the end of the input may stand for. */
static int
media_calc_close(
	const struct css_token *tokens,
	size_t count,
	size_t *index)
{
	/* The end of the input closes it. */
	*index = media_skip_space(tokens, count, *index);
	if (*index >= count)
		return 0;

	/* Otherwise a parenthesis must. */
	if (tokens[*index].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;
	(*index)++;
	return 0;
}

/* Reads a product: terms joined by * and / (one factor of a product is a number). */
static int
media_calc_product(
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	int depth,
	const struct css_media_env *env,
	float *value,
	int *kind)
{
	float other;
	int other_kind;
	int error;
	uint32_t operator;

	/* The first term. */
	error = media_calc_atom(tokens, count, index, depth, env, value, kind);
	if (error != 0)
		return error;

	/* Each further term multiplies or divides. */
	for (;;) {
		*index = media_skip_space(tokens, count, *index);
		if (*index >= count || tokens[*index].type != CSS_TOKEN_DELIM ||
		    (tokens[*index].delim != '*' && tokens[*index].delim != '/'))
			return 0;
		operator = tokens[*index].delim;
		(*index)++;
		error = media_calc_atom(tokens, count, index, depth, env, &other, &other_kind);
		if (error != 0)
			return error;
		if (operator == '*') {
			if (*kind != MEDIA_CALC_NUMBER && other_kind != MEDIA_CALC_NUMBER)
				return EINVAL;
			*value *= other;
			if (other_kind != MEDIA_CALC_NUMBER)
				*kind = other_kind;
		} else {
			if (other_kind != MEDIA_CALC_NUMBER || other == 0)
				return EINVAL;
			*value /= other;
		}
	}
}

/* Reads a sum: products joined by + and - (all of one kind). */
static int
media_calc_sum(
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	int depth,
	const struct css_media_env *env,
	float *value,
	int *kind)
{
	float other;
	int other_kind;
	int error;
	uint32_t operator;

	/* The first product. */
	error = media_calc_product(tokens, count, index, depth, env, value, kind);
	if (error != 0)
		return error;

	/* Each further product is added or taken away. */
	for (;;) {
		*index = media_skip_space(tokens, count, *index);
		if (*index >= count || tokens[*index].type != CSS_TOKEN_DELIM ||
		    (tokens[*index].delim != '+' && tokens[*index].delim != '-'))
			return 0;
		operator = tokens[*index].delim;
		(*index)++;
		error = media_calc_product(tokens, count, index, depth, env, &other, &other_kind);
		if (error != 0)
			return error;
		if (other_kind != *kind)
			return EINVAL;
		if (operator == '+')
			*value += other;
		else
			*value -= other;
	}
}

/* Skips whitespace tokens from index; returns the first other index (or count). */
static size_t
media_skip_space(
	const struct css_token *tokens,
	size_t count,
	size_t index)
{
	/* Moves past the whitespace. */
	while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;

	/* Reports where the rest starts. */
	return index;
}
