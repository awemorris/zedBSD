/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The offset properties' text: path data read and written the way other browsers serialize it (as written, or with every
 * coordinate absolute), and the canonical form of a declared offset-path, offset-position and offset-anchor.
 */

#include "css/css.h"
#include "css/internal.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most arguments of one path command (an arc's). */
#define OFFSET_ARGUMENTS 7U

/*
 * Streaming cursor for reading SVG path data command-by-command, tracking the
 * current point and subpath start so relative coordinates can be converted to
 * absolute form.
 */
struct offset_path_cursor {
	const char *at;
	char letter;
	int commands;
	double x;
	double y;
	double start_x;
	double start_y;
};

static const char *offset_skip_space(const char *at);
static const char *offset_number(const char *at, double *number);
static const char *offset_after_argument(const char *at);
static int offset_command_arguments(char letter);
static struct css_length offset_pixels(double number);
static void offset_shape_command(char letter, const double *args, float scale, struct css_shape_command *command);

/* Initializes a path data cursor at the first non-whitespace character. */
static void
offset_cursor_init(
	struct offset_path_cursor *cursor,
	const char *data)
{
	cursor->at = offset_skip_space(data);
	cursor->letter = 0;
	cursor->commands = 0;
	cursor->x = 0.0;
	cursor->y = 0.0;
	cursor->start_x = 0.0;
	cursor->start_y = 0.0;
}

/*
 * Reads the next command from cursor.  Returns 1 if a command was read, 0 at
 * clean end-of-data (with at least one command), or -1 on syntax error.
 * When absolute is non-zero, coordinates are converted to absolute and
 * *shown_out is always uppercase.
 */
static int
offset_cursor_next(
	struct offset_path_cursor *cursor,
	int absolute,
	char *shown_out,
	double *args_out,
	int *need_out)
{
	const char *next;
	char letter;
	char shown;
	int need;
	int index;
	int relative;
	int moved;

	/* End of input is valid only after at least one command. */
	if (*cursor->at == '\0')
		return cursor->commands > 0 ? 0 : -1;

	/* Reads an explicit command letter or repeats the previous command. */
	need = offset_command_arguments(*cursor->at);
	if (need >= 0) {
		letter = *cursor->at;
		cursor->at = offset_skip_space(cursor->at + 1);
		if (cursor->commands == 0 && letter != 'M' && letter != 'm')
			return -1;
	} else {
		if (cursor->letter == 0 || cursor->letter == 'Z' || cursor->letter == 'z')
			return -1;
		letter = cursor->letter;
		if (letter == 'M')
			letter = 'L';
		else if (letter == 'm')
			letter = 'l';
		need = offset_command_arguments(letter);
	}
	cursor->letter = letter;

	/* Parses each numeric or arc-flag argument for the command. */
	relative = letter >= 'a';
	for (index = 0; index < need; index++) {
		if ((letter == 'A' || letter == 'a') && (index == 3 || index == 4)) {
			if (*cursor->at != '0' && *cursor->at != '1')
				return -1;
			args_out[index] = *cursor->at - '0';
			next = cursor->at + 1;
		} else {
			next = offset_number(cursor->at, &args_out[index]);
			if (next == NULL)
				return -1;
		}
		cursor->at = offset_after_argument(next);
	}
	cursor->commands++;

	/* Converts relative coordinates to absolute when requested. */
	shown = letter;
	if (letter == 'z')
		shown = 'Z';
	if (absolute && relative && need != 0) {
		shown = (char)(letter - 'a' + 'A');
		switch (shown) {
		case 'H':
			args_out[0] += cursor->x;
			break;
		case 'V':
			args_out[0] += cursor->y;
			break;
		case 'A':
			args_out[5] += cursor->x;
			args_out[6] += cursor->y;
			break;
		default:
			for (index = 0; index + 1 < need; index += 2) {
				args_out[index] += cursor->x;
				args_out[index + 1] += cursor->y;
			}
			break;
		}
	}
	moved = !relative || absolute;

	/* Advances the current point and subpath start. */
	switch (letter) {
	case 'H':
	case 'h':
		cursor->x = moved ? args_out[0] : cursor->x + args_out[0];
		break;
	case 'V':
	case 'v':
		cursor->y = moved ? args_out[0] : cursor->y + args_out[0];
		break;
	case 'Z':
	case 'z':
		cursor->x = cursor->start_x;
		cursor->y = cursor->start_y;
		break;
	default:
		cursor->x = moved ? args_out[need - 2] : cursor->x + args_out[need - 2];
		cursor->y = moved ? args_out[need - 1] : cursor->y + args_out[need - 1];
		if (letter == 'M' || letter == 'm') {
			cursor->start_x = cursor->x;
			cursor->start_y = cursor->y;
		}
		break;
	}

	*shown_out = shown;
	*need_out = need;
	return 1;
}

/* Appends ASCII text to a growable char buffer. */
static int
offset_chars_put(
	char **buf,
	size_t *length,
	size_t *capacity,
	const char *text,
	size_t text_len)
{
	char *grown;
	size_t next_cap;

	if (*length + text_len + 1U > *capacity) {
		next_cap = *capacity == 0U ? 128U : *capacity;
		while (next_cap < *length + text_len + 1U)
			next_cap *= 2U;
		grown = realloc(*buf, next_cap);
		if (grown == NULL)
			return ENOMEM;
		*buf = grown;
		*capacity = next_cap;
	}
	memcpy(*buf + *length, text, text_len);
	*length += text_len;
	(*buf)[*length] = '\0';
	return 0;
}

/* Appends a formatted number to a growable char buffer using %.6g with dot decimal and no -0. */
static int
offset_chars_put_number(
	char **buf,
	size_t *length,
	size_t *capacity,
	double number)
{
	char text[64];
	int written;
	int index;

	if (number == 0.0)
		number = 0.0;
	written = snprintf(text, sizeof(text), "%.6g", number);
	if (written <= 0 || (size_t)written >= sizeof(text))
		return EINVAL;
	for (index = 0; index < written; index++) {
		if (!((text[index] >= '0' && text[index] <= '9') || text[index] == 'e' || text[index] == '+' ||
		    text[index] == '-'))
			text[index] = '.';
	}
	return offset_chars_put(buf, length, capacity, text, (size_t)written);
}

/* Appends ASCII text to a unit buffer. */
static int
offset_put(
	struct wb_units *out,
	const char *text)
{
	uint16_t unit;
	int error;

	error = 0;
	while (*text != '\0' && error == 0) {
		unit = (uint16_t)(unsigned char)*text++;
		error = wb_units_append(out, &unit, 1U);
	}
	return error;
}

/* Appends a number as other browsers write one: six significant digits, a dot for the decimal point, no negative zero. */
static int
offset_put_number(
	struct wb_units *out,
	double number)
{
	char text[64];
	int written;
	int index;

	if (number == 0.0)
		number = 0.0;
	written = snprintf(text, sizeof(text), "%.6g", number);
	if (written <= 0 || (size_t)written >= sizeof(text))
		return EINVAL;
	for (index = 0; index < written; index++) {
		if (!((text[index] >= '0' && text[index] <= '9') || text[index] == 'e' || text[index] == '+' ||
		    text[index] == '-'))
			text[index] = '.';
	}
	return offset_put(out, text);
}

/* Skips the white space of path data. */
static const char *
offset_skip_space(
	const char *at)
{
	while (*at == ' ' || *at == '\t' || *at == '\n' || *at == '\r' || *at == '\f')
		at++;
	return at;
}

/* Reads a number of path data (sign, digits, a dot, an exponent); returns where it ends, or NULL for none. */
static const char *
offset_number(
	const char *at,
	double *number)
{
	char text[64];
	const char *start;
	size_t length;
	int digits;

	start = at;
	if (*at == '+' || *at == '-')
		at++;
	digits = 0;
	while (*at >= '0' && *at <= '9') {
		at++;
		digits++;
	}
	if (*at == '.') {
		at++;
		while (*at >= '0' && *at <= '9') {
			at++;
			digits++;
		}
	}
	if (digits == 0)
		return NULL;
	if ((*at == 'e' || *at == 'E') && (at[1] >= '0' && at[1] <= '9')) {
		at++;
	} else if ((*at == 'e' || *at == 'E') && (at[1] == '+' || at[1] == '-') && (at[2] >= '0' && at[2] <= '9')) {
		at += 2;
	}
	while (*at >= '0' && *at <= '9')
		at++;
	length = (size_t)(at - start);
	if (length >= sizeof(text))
		return NULL;
	memcpy(text, start, length);
	text[length] = '\0';
	*number = strtod(text, NULL);
	if (!isfinite(*number))
		return NULL;
	return at;
}

/* Skips the white space after an argument and the one comma that may follow it. */
static const char *
offset_after_argument(
	const char *at)
{
	at = offset_skip_space(at);
	if (*at == ',')
		at = offset_skip_space(at + 1);
	return at;
}

/* Tells how many arguments a path command takes (its letter in either case), or -1 for a letter that is none. */
static int
offset_command_arguments(
	char letter)
{
	switch (letter) {
	case 'M': case 'm': case 'L': case 'l': case 'T': case 't':
		return 2;
	case 'H': case 'h': case 'V': case 'v':
		return 1;
	case 'C': case 'c':
		return 6;
	case 'S': case 's': case 'Q': case 'q':
		return 4;
	case 'A': case 'a':
		return 7;
	case 'Z': case 'z':
		return 0;
	default:
		return -1;
	}
}

/*
 * Reads path data once and, unless out is NULL, writes it with a space between the letters and the numbers: as written
 * (a Z in upper case, an implicit repeat with its letter) or, with absolute, with every coordinate absolute.  Data that
 * does not start with a moveto, is empty or ends in the middle of a command is EINVAL; one comma after the last number
 * is allowed.
 */
int
css_offset_path_data_write(
	const char *data,
	int absolute,
	struct wb_units *out)
{
	struct offset_path_cursor cursor;
	double args[OFFSET_ARGUMENTS];
	char shown;
	char one[2];
	int need;
	int index;
	int written;
	int step;
	int error;

	offset_cursor_init(&cursor, data);
	written = 0;
	error = 0;
	for (;;) {
		step = offset_cursor_next(&cursor, absolute, &shown, args, &need);
		if (step < 0)
			return EINVAL;
		if (step == 0)
			break;
		if (out == NULL)
			continue;

		error = written == 0 ? 0 : offset_put(out, " ");
		if (error == 0) {
			one[0] = shown;
			one[1] = '\0';
			error = offset_put(out, one);
		}
		for (index = 0; index < need && error == 0; index++) {
			error = offset_put(out, " ");
			if (error == 0)
				error = offset_put_number(out, args[index]);
		}
		if (error != 0)
			return error;
		written++;
	}
	return 0;
}

/*
 * Makes the commands of shape() a path() is, its numbers times scale (shape() lengths are computed pixels, path() numbers
 * are not zoomed): the first move is the start, a lowercase command is by, an uppercase one is to.  The commands are the
 * caller's to free.  Returns 0; EINVAL for text that is not a path; ENOMEM.
 */
int
css_offset_path_commands(
	const char *data,
	float scale,
	struct css_length *from,
	struct css_shape_command **commands,
	unsigned *count)
{
	struct offset_path_cursor cursor;
	struct css_shape_command *list;
	struct css_shape_command *grown;
	double args[OFFSET_ARGUMENTS];
	unsigned used;
	unsigned room;
	char letter;
	int need;
	int step;

	*commands = NULL;
	*count = 0U;
	if (data == NULL)
		return EINVAL;

	/* The first command moves to the start (the cursor takes no other first one). */
	offset_cursor_init(&cursor, data);
	step = offset_cursor_next(&cursor, 0, &letter, args, &need);
	if (step <= 0)
		return EINVAL;
	from[0] = offset_pixels(args[0] * scale);
	from[1] = offset_pixels(args[1] * scale);

	/* Each command after it. */
	list = NULL;
	used = 0U;
	room = 0U;
	for (;;) {
		step = offset_cursor_next(&cursor, 0, &letter, args, &need);
		if (step < 0) {
			free(list);
			return EINVAL;
		}
		if (step == 0)
			break;
		if (used == room) {
			room = room == 0U ? 16U : room * 2U;
			grown = realloc(list, (size_t)room * sizeof(*list));
			if (grown == NULL) {
				free(list);
				return ENOMEM;
			}
			list = grown;
		}
		offset_shape_command(letter, args, scale, &list[used]);
		used++;
	}

	/* Succeeded: the caller holds the commands. */
	*commands = list;
	*count = used;
	return 0;
}

/*
 * Reports whether two path() data strings have the same command count and
 * matching command types (ignoring case) so they can be interpolated.
 */
int
css_offset_path_data_compatible(
	const char *a,
	const char *b)
{
	struct offset_path_cursor cursor_a;
	struct offset_path_cursor cursor_b;
	double args_a[OFFSET_ARGUMENTS];
	double args_b[OFFSET_ARGUMENTS];
	char cmd_a;
	char cmd_b;
	int need_a;
	int need_b;
	int step_a;
	int step_b;

	if (a == NULL || b == NULL)
		return 0;

	/* Steps both paths in lockstep and requires identical uppercase command sequences. */
	offset_cursor_init(&cursor_a, a);
	offset_cursor_init(&cursor_b, b);
	for (;;) {
		step_a = offset_cursor_next(&cursor_a, 1, &cmd_a, args_a, &need_a);
		step_b = offset_cursor_next(&cursor_b, 1, &cmd_b, args_b, &need_b);
		if (step_a < 0 || step_b < 0 || step_a != step_b)
			return 0;
		if (step_a == 0)
			return 1;
		if (cmd_a != cmd_b || need_a != need_b)
			return 0;
	}
}

/*
 * Reports whether two path() data strings are the same path: the same commands
 * with the same numbers once every coordinate is absolute, however each was
 * written.
 */
int
css_offset_path_data_same(
	const char *a,
	const char *b)
{
	struct offset_path_cursor cursor_a;
	struct offset_path_cursor cursor_b;
	double args_a[OFFSET_ARGUMENTS];
	double args_b[OFFSET_ARGUMENTS];
	char cmd_a;
	char cmd_b;
	int need_a;
	int need_b;
	int step_a;
	int step_b;
	int index;

	if (a == NULL || b == NULL)
		return 0;

	/* Steps both paths in lockstep and requires identical commands and numbers. */
	offset_cursor_init(&cursor_a, a);
	offset_cursor_init(&cursor_b, b);
	for (;;) {
		step_a = offset_cursor_next(&cursor_a, 1, &cmd_a, args_a, &need_a);
		step_b = offset_cursor_next(&cursor_b, 1, &cmd_b, args_b, &need_b);
		if (step_a < 0 || step_b < 0 || step_a != step_b)
			return 0;
		if (step_a == 0)
			return 1;
		if (cmd_a != cmd_b || need_a != need_b)
			return 0;
		for (index = 0; index < need_a; index++) {
			if (args_a[index] != args_b[index])
				return 0;
		}
	}
}

/*
 * Interpolates two compatible path() data strings at share in absolute
 * coordinates, returning a newly allocated NUL-terminated ASCII string in *out.
 */
int
css_offset_path_data_mix(
	const char *a,
	const char *b,
	float share,
	char **out,
	size_t *out_length)
{
	struct offset_path_cursor cursor_a;
	struct offset_path_cursor cursor_b;
	double args_a[OFFSET_ARGUMENTS];
	double args_b[OFFSET_ARGUMENTS];
	char *buf;
	size_t length;
	size_t capacity;
	char cmd_a;
	char cmd_b;
	char one[2];
	double value;
	int need_a;
	int need_b;
	int step_a;
	int step_b;
	int index;
	int written;
	int error;

	*out = NULL;
	if (out_length != NULL)
		*out_length = 0U;
	if (a == NULL || b == NULL)
		return EINVAL;

	/* Steps both paths in lockstep, mixing each absolute command's arguments. */
	offset_cursor_init(&cursor_a, a);
	offset_cursor_init(&cursor_b, b);
	buf = NULL;
	length = 0U;
	capacity = 0U;
	written = 0;
	error = 0;
	for (;;) {
		step_a = offset_cursor_next(&cursor_a, 1, &cmd_a, args_a, &need_a);
		step_b = offset_cursor_next(&cursor_b, 1, &cmd_b, args_b, &need_b);
		if (step_a < 0 || step_b < 0 || step_a != step_b) {
			free(buf);
			return EINVAL;
		}
		if (step_a == 0)
			break;
		if (cmd_a != cmd_b || need_a != need_b) {
			free(buf);
			return EINVAL;
		}
		if (written != 0)
			error = offset_chars_put(&buf, &length, &capacity, " ", 1U);
		if (error == 0) {
			one[0] = cmd_a;
			one[1] = '\0';
			error = offset_chars_put(&buf, &length, &capacity, one, 1U);
		}
		for (index = 0; index < need_a && error == 0; index++) {
			value = args_a[index] + (args_b[index] - args_a[index]) * (double)share;
			if (cmd_a == 'A' && (index == 3 || index == 4)) {
				/* An arc's flags: the ends' own at the ends and past them, set if either is set between them. */
				value = args_a[index] != 0.0 || args_b[index] != 0.0 ? 1.0 : 0.0;
				if (share <= 0.0f)
					value = args_a[index];
				if (share >= 1.0f)
					value = args_b[index];
			}
			error = offset_chars_put(&buf, &length, &capacity, " ", 1U);
			if (error == 0)
				error = offset_chars_put_number(&buf, &length, &capacity, value);
		}
		if (error != 0) {
			free(buf);
			return error;
		}
		written++;
	}
	if (buf == NULL)
		return EINVAL;

	/* Succeeded: caller owns the allocated path string. */
	*out = buf;
	if (out_length != NULL)
		*out_length = length;
	return 0;
}

/* Measures a component: one token, or a function with its arguments. */
static size_t
offset_component(
	const struct css_token *tokens,
	size_t count)
{
	size_t index;
	int depth;

	if (tokens[0].type != CSS_TOKEN_FUNCTION && tokens[0].type != CSS_TOKEN_OPEN_PAREN)
		return 1U;
	depth = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN)
			depth++;
		if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
			depth--;
		if (depth == 0)
			return index + 1U;
	}
	return count;
}

/* Copies an identifier in lower case into text; returns 0 when it is not ASCII or does not fit. */
static int
offset_ident(
	const struct css_token *token,
	char *text,
	size_t size)
{
	size_t index;
	uint16_t unit;

	if (token->type != CSS_TOKEN_IDENT || token->length + 1U > size)
		return 0;
	for (index = 0; index < token->length; index++) {
		unit = token->text[index];
		if (unit >= 0x80U)
			return 0;
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		text[index] = (char)unit;
	}
	text[token->length] = '\0';
	return 1;
}

/* Appends the source text of the tokens from the first to the last (a component as written). */
static int
offset_put_source(
	struct wb_units *out,
	const uint16_t *units,
	const struct css_token *first,
	const struct css_token *last)
{
	return wb_units_append(out, units + first->source_start, last->source_end - first->source_start);
}

/* The sizes of a ray, by their numbers. */
static const char *const offset_ray_sizes[] = {
	"closest-side", "closest-corner", "farthest-side", "farthest-corner", "sides",
};

/* The reference boxes of offset-path, by their numbers (0 is none written). */
static const char *const offset_boxes[] = {
	"", "border-box", "padding-box", "content-box", "fill-box", "stroke-box", "view-box",
};

/* Tells whether a token begins a position component inside ray(... at <position> ...). */
static int
offset_ray_pos_token(
	const struct css_token *token)
{
	char text[32];

	if (token->type == CSS_TOKEN_IDENT) {
		if (!offset_ident(token, text, sizeof(text)))
			return 0;
		return strcmp(text, "left") == 0 || strcmp(text, "right") == 0 ||
		    strcmp(text, "top") == 0 || strcmp(text, "bottom") == 0 ||
		    strcmp(text, "center") == 0;
	}
	if (token->type == CSS_TOKEN_PERCENTAGE)
		return 1;
	if (token->type == CSS_TOKEN_NUMBER)
		return token->number == 0.0;
	if (token->type == CSS_TOKEN_DIMENSION) {
		return !css_ident_equal(token, "deg") && !css_ident_equal(token, "rad") &&
		    !css_ident_equal(token, "grad") && !css_ident_equal(token, "turn");
	}
	if (token->type == CSS_TOKEN_FUNCTION)
		return css_ident_equal(token, "calc") || css_ident_equal(token, "min") ||
		    css_ident_equal(token, "max") || css_ident_equal(token, "clamp");
	return 0;
}

/*
 * Writes the arguments of ray() in order: the angle as written (a dimension in its shortest form), the size unless it
 * is closest-side, contain, then "at" and the position.  *known is cleared for anything it does not know.
 */
static int
offset_write_ray(
	struct wb_units *out,
	const uint16_t *units,
	const struct css_token *tokens,
	size_t begin,
	size_t end,
	int *known)
{
	const struct css_token *angle_first;
	const struct css_token *angle_last;
	char text[32];
	size_t index;
	size_t used;
	size_t number;
	size_t at_start;
	size_t at_end;
	size_t pos_count;
	int size;
	int contain;
	int have_size;
	int error;

	at_start = 0;
	at_end = 0;
	angle_first = NULL;
	angle_last = NULL;
	size = 0;
	contain = 0;
	have_size = 0;
	error = 0;
	index = begin;
	while (index < end && *known) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}
		if (tokens[index].type == CSS_TOKEN_IDENT) {
			if (!offset_ident(&tokens[index], text, sizeof(text))) {
				*known = 0;
				break;
			}
			if (strcmp(text, "at") == 0) {
				if (at_start != 0) {
					*known = 0;
					break;
				}
				index++;
				while (index < end && tokens[index].type == CSS_TOKEN_WHITESPACE)
					index++;
				at_start = index;
				pos_count = 0;
				while (index < end && pos_count < 4U) {
					if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
						index++;
						continue;
					}
					if (!offset_ray_pos_token(&tokens[index]))
						break;
					used = offset_component(tokens + index, end - index);
					index += used;
					at_end = index;
					pos_count++;
				}
				if (pos_count == 0) {
					*known = 0;
					break;
				}
				continue;
			}
			if (strcmp(text, "contain") == 0) {
				contain = 1;
			} else {
				for (number = 0; number < sizeof(offset_ray_sizes) / sizeof(offset_ray_sizes[0]); number++) {
					if (strcmp(text, offset_ray_sizes[number]) == 0)
						break;
				}
				if (number == sizeof(offset_ray_sizes) / sizeof(offset_ray_sizes[0]) || have_size) {
					*known = 0;
					break;
				}
				have_size = 1;
				size = (int)number;
			}
			index++;
			continue;
		}
		used = offset_component(tokens + index, end - index);
		if (angle_first != NULL || (tokens[index].type != CSS_TOKEN_DIMENSION &&
		    tokens[index].type != CSS_TOKEN_FUNCTION)) {
			*known = 0;
			break;
		}
		angle_first = &tokens[index];
		angle_last = &tokens[index + used - 1U];
		index += used;
	}
	if (!*known || angle_first == NULL)
		return 0;

	/* The angle. */
	if (angle_first->type == CSS_TOKEN_DIMENSION) {
		uint16_t unit;

		error = offset_put_number(out, angle_first->number);
		for (index = 0; index < angle_first->length && error == 0; index++) {
			unit = angle_first->text[index];
			if (unit >= 0x80U) {
				*known = 0;
				return 0;
			}
			if (unit >= 'A' && unit <= 'Z')
				unit = (uint16_t)(unit - 'A' + 'a');
			error = wb_units_append(out, &unit, 1U);
		}
	} else {
		error = offset_put_source(out, units, angle_first, angle_last);
	}
	if (error == 0 && size != 0) {
		error = offset_put(out, " ");
		if (error == 0)
			error = offset_put(out, offset_ray_sizes[size]);
	}
	if (error == 0 && contain)
		error = offset_put(out, " contain");

	/* The position after "at". */
	if (error == 0 && at_start != 0) {
		struct wb_units position;

		wb_units_init(&position);
		error = css_position_canonical(units, tokens, at_start, at_end, CSS_POSITION_PLAIN, &position, known);
		if (error == 0 && *known) {
			error = offset_put(out, " at ");
			if (error == 0)
				error = wb_units_append(out, position.data, position.length);
		}
		wb_units_release(&position);
	}
	if (error == 0 && *known)
		error = offset_put(out, ")");
	return error;
}

/* Writes offset-rotate in canonical order: [auto | reverse] before <angle>. */
static int
offset_canonical_rotate(
	const uint16_t *units,
	const struct css_token *tokens,
	size_t start,
	size_t end,
	struct wb_units *out,
	int *handled)
{
	const struct css_token *angle_first;
	const struct css_token *angle_last;
	const char *keyword;
	char text[32];
	size_t index;
	size_t used;
	int error;

	keyword = NULL;
	angle_first = NULL;
	angle_last = NULL;
	index = start;
	while (index < end) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}
		if (tokens[index].type == CSS_TOKEN_IDENT) {
			if (keyword != NULL || !offset_ident(&tokens[index], text, sizeof(text)))
				return 0;
			if (strcmp(text, "auto") == 0)
				keyword = "auto";
			else if (strcmp(text, "reverse") == 0)
				keyword = "reverse";
			else
				return 0;
			index++;
			continue;
		}
		used = offset_component(tokens + index, end - index);
		if (angle_first != NULL)
			return 0;
		angle_first = &tokens[index];
		angle_last = &tokens[index + used - 1U];
		index += used;
	}
	if (keyword == NULL && angle_first == NULL)
		return 0;
	error = 0;
	if (keyword != NULL)
		error = offset_put(out, keyword);
	if (error == 0 && angle_first != NULL) {
		if (keyword != NULL)
			error = offset_put(out, " ");
		if (error == 0)
			error = offset_put_source(out, units, angle_first, angle_last);
	}
	if (error == 0)
		*handled = 1;
	return error;
}

/*
 * Writes an offset-path in the canonical form its specified value serializes to: path() with its data written out
 * (letters, a space between the numbers), ray() with its arguments in order and the defaults left out, a basic shape as
 * a clip-path writes it, the reference box after it unless it is border-box.  A value it does not know is not handled
 * and stays as written; none is written in lower case.
 */
static int
offset_canonical_path(
	const uint16_t *units,
	const struct css_token *tokens,
	size_t count,
	struct wb_units *out,
	int *handled)
{
	struct wb_units body;
	const struct css_token *function;
	char text[32];
	char *data;
	size_t index;
	size_t used;
	size_t box;
	size_t function_at;
	size_t function_used;
	size_t at;
	int known;
	int error;

	/* none alone. */
	known = 1;
	function = NULL;
	function_at = 0;
	function_used = 0;
	box = 0;
	index = 0;
	while (index < count && known) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}
		if (tokens[index].type == CSS_TOKEN_IDENT) {
			if (!offset_ident(&tokens[index], text, sizeof(text))) {
				known = 0;
				break;
			}
			if (strcmp(text, "none") == 0 && function == NULL && box == 0) {
				/* Only when nothing else is there. */
				for (at = index + 1U; at < count && tokens[at].type == CSS_TOKEN_WHITESPACE; at++)
					continue;
				if (at != count) {
					known = 0;
					break;
				}
				*handled = 1;
				return offset_put(out, "none");
			}
			for (used = 1; used < sizeof(offset_boxes) / sizeof(offset_boxes[0]); used++) {
				if (strcmp(text, offset_boxes[used]) == 0)
					break;
			}
			if (used == sizeof(offset_boxes) / sizeof(offset_boxes[0]) || box != 0) {
				known = 0;
				break;
			}
			box = used;
			index++;
			continue;
		}
		if (function != NULL || (tokens[index].type != CSS_TOKEN_FUNCTION && tokens[index].type != CSS_TOKEN_URL)) {
			known = 0;
			break;
		}
		used = offset_component(tokens + index, count - index);
		if (tokens[index].type == CSS_TOKEN_FUNCTION && tokens[index + used - 1U].type != CSS_TOKEN_CLOSE_PAREN) {
			known = 0;
			break;
		}
		function = &tokens[index];
		function_at = index;
		function_used = used;
		index += used;
	}
	if (!known || function == NULL)
		return 0;

	wb_units_init(&body);
	data = NULL;
	error = 0;
	if (function->type == CSS_TOKEN_URL || css_ident_equal(function, "url")) {
		/* The reference as written (the color and address step quotes it). */
		error = offset_put_source(&body, units, function, &tokens[function_at + function_used - 1U]);
	} else if (css_ident_equal(function, "path")) {
		/* One string between the parentheses. */
		size_t string;
		size_t scan;

		string = count;
		for (scan = function_at + 1U; scan + 1U < function_at + function_used; scan++) {
			if (tokens[scan].type == CSS_TOKEN_WHITESPACE)
				continue;
			if (tokens[scan].type != CSS_TOKEN_STRING || string != count) {
				known = 0;
				break;
			}
			string = scan;
		}
		if (known && string != count) {
			data = malloc(tokens[string].length + 1U);
			if (data == NULL) {
				wb_units_release(&body);
				return ENOMEM;
			}
			for (scan = 0; scan < tokens[string].length; scan++) {
				if (tokens[string].text[scan] == 0 || tokens[string].text[scan] >= 0x80U) {
					known = 0;
					break;
				}
				data[scan] = (char)tokens[string].text[scan];
			}
			data[scan] = '\0';
		} else {
			known = 0;
		}
		if (known) {
			error = offset_put(&body, "path(\"");
			if (error == 0 && css_offset_path_data_write(data, 0, &body) != 0)
				known = 0;
			if (error == 0 && known)
				error = offset_put(&body, "\")");
		}
	} else if (css_ident_equal(function, "ray")) {
		error = offset_put(&body, "ray(");
		if (error == 0)
			error = offset_write_ray(&body, units, tokens, function_at + 1U, function_at + function_used - 1U,
			    &known);
	} else {
		known = 0;
	}
	if (error == 0 && known) {
		error = wb_units_append(out, body.data, body.length);
		if (error == 0 && box > 1U) {
			error = offset_put(out, " ");
			if (error == 0)
				error = offset_put(out, offset_boxes[box]);
		}
		if (error == 0)
			*handled = 1;
	}
	free(data);
	wb_units_release(&body);
	return error;
}

/*
 * Writes the value of offset-path, offset-position, offset-anchor, object-position, transform-origin,
 * background-position or mask-position in its canonical form: the keywords in lower case, a position with both its
 * parts (a transform-origin's depth after them, each layer of a background's or a mask's list), an offset-path as offset_canonical_path says (a basic shape or a box alone as a clip-path writes it).  Another
 * property's value, one with a substitution function and one it does not know are not handled, and the caller keeps
 * them as written.
 */
int
css_offset_canonical(
	const struct vm_string *name,
	const struct vm_string *value,
	struct wb_units *out,
	int *handled)
{
	struct wb_arena arena;
	struct wb_units units;
	struct css_token *tokens;
	size_t count;
	size_t index;
	size_t first;
	size_t last;
	char text[32];
	int path;
	int rotate;
	int offset;
	int origin;
	int layers;
	int third;
	int known;
	int error;

	*handled = 0;
	path = vm_string_equal_ascii(name, "offset-path");
	rotate = vm_string_equal_ascii(name, "offset-rotate");
	offset = vm_string_equal_ascii(name, "offset-position") || vm_string_equal_ascii(name, "offset-anchor");
	origin = vm_string_equal_ascii(name, "transform-origin") || vm_string_equal_ascii(name, "-webkit-transform-origin");
	layers = vm_string_equal_ascii(name, "background-position") || vm_string_equal_ascii(name, "mask-position") ||
	    vm_string_equal_ascii(name, "-webkit-mask-position");
	if (!path && !rotate && !offset && !origin && !layers && !vm_string_equal_ascii(name, "object-position"))
		return 0;

	wb_units_init(&units);
	wb_arena_init(&arena, 0);
	error = vm_string_append_units(value, &units);
	if (error == 0)
		error = css_tokenize(&arena, units.data, units.length, &tokens, &count);
	if (error != 0)
		goto done;
	if (count != 0U && tokens[count - 1U].type == CSS_TOKEN_EOF)
		count--;

	/* A substitution function anywhere leaves the value as written. */
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION &&
		    (css_ident_equal(&tokens[index], "var") || css_ident_equal(&tokens[index], "env") ||
		    css_ident_equal(&tokens[index], "attr") || css_ident_equal(&tokens[index], "if")))
			goto done;
	}

	if (path) {
		/* A basic shape or a box alone is a clip-path's. */
		error = offset_canonical_path(units.data, tokens, count, out, handled);
		if (error == 0 && !*handled)
			error = css_offset_shape_canonical(units.data, units.length, out, handled);
		goto done;
	}
	if (rotate) {
		error = offset_canonical_rotate(units.data, tokens, 0, count, out, handled);
		goto done;
	}

	/* The first and last token that are not white space. */
	first = 0;
	while (first < count && tokens[first].type == CSS_TOKEN_WHITESPACE)
		first++;
	last = count;
	while (last > first && tokens[last - 1U].type == CSS_TOKEN_WHITESPACE)
		last--;
	if (first == last)
		goto done;

	/* normal and auto, which only the offset properties take. */
	if (offset && last - first == 1U && offset_ident(&tokens[first], text, sizeof(text)) &&
	    (strcmp(text, "auto") == 0 || (strcmp(text, "normal") == 0 && vm_string_equal_ascii(name, "offset-position")))) {
		error = offset_put(out, text);
		if (error == 0)
			*handled = 1;
		goto done;
	}

	/* A position, with a depth after it for transform-origin, or a list of them for a background's or a mask's. */
	third = CSS_POSITION_PLAIN;
	if (origin)
		third = CSS_POSITION_DEPTH;
	if (layers)
		third = CSS_POSITION_LAYERS;
	known = 1;
	error = css_position_canonical(units.data, tokens, first, last, third, out, &known);
	if (error == 0 && known)
		*handled = 1;

done:
	wb_arena_release(&arena);
	wb_units_release(&units);
	return error;
}

/* Appends the source text of the tokens in a range (a component as written, the white space between them too). */
static int
offset_put_range(
	struct wb_units *out,
	const uint16_t *units,
	const struct css_token *tokens,
	size_t start,
	size_t end)
{
	return offset_put_source(out, units, &tokens[start], &tokens[end - 1U]);
}

/*
 * Writes the value a offset declaration gives one of its longhands (found 0 when it does not parse): the longhand's
 * canonical form when the shorthand wrote it, else its initial value.
 */
int
css_offset_shorthand_part(
	struct vm_heap *heap,
	const struct vm_string *value,
	const char *longhand,
	struct wb_units *out,
	int *found)
{
	static const char *const names[] = {
		"offset-position", "offset-path", "offset-distance", "offset-rotate", "offset-anchor",
	};
	static const char *const initial[] = { "normal", "none", "0px", "auto", "auto" };
	struct css_offset_ranges ranges;
	struct css_parse parse;
	struct css_token *tokens;
	struct wb_units text;
	struct wb_arena arena;
	char word[32];
	size_t count;
	size_t which;
	int handled;
	int known;
	int error;

	*found = 0;
	wb_units_init(&text);
	wb_arena_init(&arena, 0);
	error = vm_string_append_units(value, &text);
	if (error == 0)
		error = css_tokenize(&arena, text.data, text.length, &tokens, &count);
	if (error != 0)
		goto cleanup;
	while (count > 0 && (tokens[count - 1U].type == CSS_TOKEN_EOF || tokens[count - 1U].type == CSS_TOKEN_WHITESPACE))
		count--;
	parse.heap = heap;
	parse.arena = &arena;
	parse.quirks = 0;
	if (css_offset_split(&parse, tokens, count, &ranges) != 0)
		goto cleanup;
	for (which = 0; which < 5U; which++) {
		if (strcmp(names[which], longhand) == 0)
			break;
	}
	if (which == 5U)
		goto cleanup;

	/* A longhand the value does not write is initial. */
	if (!ranges.present[which]) {
		error = offset_put(out, initial[which]);
		*found = error == 0;
		goto cleanup;
	}
	handled = 0;
	known = 1;
	if (which == 0U || which == 4U) {
		if (ranges.end[which] - ranges.start[which] == 1U &&
		    offset_ident(&tokens[ranges.start[which]], word, sizeof(word)) &&
		    (strcmp(word, "auto") == 0 || strcmp(word, "normal") == 0)) {
			error = offset_put(out, word);
			handled = 1;
		} else {
			error = css_position_canonical(text.data, tokens, ranges.start[which], ranges.end[which], CSS_POSITION_PLAIN, out,
			    &known);
			handled = known;
		}
	} else if (which == 1U) {
		error = offset_canonical_path(text.data, tokens + ranges.start[which], ranges.end[which] - ranges.start[which], out,
		    &handled);
		if (error == 0 && !handled) {
			size_t first = tokens[ranges.start[which]].source_start;
			size_t last = tokens[ranges.end[which] - 1U].source_end;

			error = css_offset_shape_canonical(text.data + first, last - first, out, &handled);
		}
	} else if (which == 3U) {
		error = offset_canonical_rotate(text.data, tokens, ranges.start[which], ranges.end[which], out, &handled);
	}
	if (error == 0 && !handled) {
		out->length = 0;
		error = offset_put_range(out, text.data, tokens, ranges.start[which], ranges.end[which]);
	}
	*found = error == 0;

cleanup:
	wb_arena_release(&arena);
	wb_units_release(&text);
	return error;
}

/* A length of so many pixels. */
static struct css_length
offset_pixels(
	double number)
{
	struct css_length length;

	length.value = (float)number;
	length.unit = CSS_UNIT_PX;
	length.offset = 0.0f;
	return length;
}

/*
 * Makes one command of shape() of a path's command letter and its arguments, its lengths times scale.  A control point is
 * relative to what shape() takes it from when it writes none: the start of a by command, the origin of a to one.
 */
static void
offset_shape_command(
	char letter,
	const double *args,
	float scale,
	struct css_shape_command *command)
{
	const double *point;
	unsigned control;

	/* Zeroed first, for the comparison of kept commands. */
	memset(command, 0, sizeof(*command));
	command->by = letter >= 'a';

	/* The command's kind, its control points and where its end point is. */
	point = args;
	switch (letter) {
	case 'M':
	case 'm':
		command->kind = CSS_SHAPE_MOVE;
		break;
	case 'L':
	case 'l':
		command->kind = CSS_SHAPE_LINE;
		break;
	case 'H':
	case 'h':
		command->kind = CSS_SHAPE_HLINE;
		command->point[0] = offset_pixels(args[0] * scale);
		return;
	case 'V':
	case 'v':
		command->kind = CSS_SHAPE_VLINE;
		command->point[0] = offset_pixels(args[0] * scale);
		return;
	case 'C':
	case 'c':
		command->kind = CSS_SHAPE_CURVE;
		command->controls = 2U;
		point = args + 4;
		break;
	case 'S':
	case 's':
		command->kind = CSS_SHAPE_SMOOTH;
		command->controls = 1U;
		point = args + 2;
		break;
	case 'Q':
	case 'q':
		command->kind = CSS_SHAPE_CURVE;
		command->controls = 1U;
		point = args + 2;
		break;
	case 'T':
	case 't':
		command->kind = CSS_SHAPE_SMOOTH;
		break;
	case 'A':
	case 'a':
		/* rx, ry, the x-axis rotation, the large-arc and sweep flags, then the end. */
		command->kind = CSS_SHAPE_ARC;
		command->radii = 2U;
		command->radius[0] = offset_pixels(args[0] * scale);
		command->radius[1] = offset_pixels(args[1] * scale);
		command->rotate = (float)args[2];
		command->large = args[3] != 0.0;
		command->sweep = args[4] != 0.0;
		point = args + 5;
		break;
	default:
		command->kind = CSS_SHAPE_CLOSE;
		return;
	}

	/* The control points, which come first among the arguments, and the end point. */
	for (control = 0U; control < command->controls; control++) {
		command->control[control][0] = offset_pixels(args[control * 2U] * scale);
		command->control[control][1] = offset_pixels(args[control * 2U + 1U] * scale);
		command->anchor[control] = command->by ? CSS_SHAPE_FROM_START : CSS_SHAPE_FROM_ORIGIN;
	}
	command->point[0] = offset_pixels(point[0] * scale);
	command->point[1] = offset_pixels(point[1] * scale);
}
