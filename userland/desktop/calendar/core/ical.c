/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Byte-preserving iCalendar reader, writer, tree editor and text helpers
 * (ical.h).
 *
 * Reading copies the input bytes once and builds a tree of ce_part and
 * ce_line nodes that point directly into that buffer.  Unclosed or
 * mismatched components still produce a readable tree with ce_ics_whole()
 * equal to 0 so intact events remain visible while mutations return ENOTSUP.
 * Untouched nodes keep their original bytes verbatim when written back.
 */

#include "userland/desktop/calendar/core/ical.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Inline room for short uppercase property and component names, with NUL. */
#define CE_NAME_INLINE		32U

/* Length of a leading UTF-8 byte order mark. */
#define CE_BOM_LENGTH		3U

/* Kind of child kept in a part's ordered child list. */
enum ce_node_kind {
	CE_NODE_LINE = 0,
	CE_NODE_PART
};

/*
 * Intrusive list header shared by ce_line and ce_part so lines and nested
 * components remain in their exact file order under their parent component.
 */
struct ce_node {
	enum ce_node_kind kind;
	struct ce_part *parent;
	struct ce_node *prev;
	struct ce_node *next;
};

/*
 * One content line (or nameless raw line) in a component.
 *
 * raw points either into ce_ics.source (owned_raw == 0) or to a heap buffer
 * owned by this line (owned_raw == 1).  name points to name_inline for short
 * names, to a heap buffer for long names, or NULL for nameless lines.
 */
struct ce_line {
	struct ce_node node;
	const char *raw;
	size_t raw_length;
	int owned_raw;
	char name_inline[CE_NAME_INLINE];
	char *name;
	char *value_cache;
	int has_value;
};

/*
 * One BEGIN ... END component, or the virtual root of a ce_ics.
 *
 * The virtual root has parent NULL, depth 0, name NULL, and zero-length
 * begin_raw and end_raw.  An unclosed parsed component has end_raw_length 0.
 */
struct ce_part {
	struct ce_node node;
	struct ce_ics *ics;
	unsigned depth;
	char name_inline[CE_NAME_INLINE];
	char *name;
	const char *begin_raw;
	size_t begin_raw_length;
	int owned_begin;
	const char *end_raw;
	size_t end_raw_length;
	int owned_end;
	struct ce_node *first_child;
	struct ce_node *last_child;
};

/*
 * One parsed iCalendar file: its owned source copy, BOM and line ending
 * flags, wholeness flag, logical line count, and embedded virtual root.
 */
struct ce_ics {
	char *source;
	size_t source_length;
	int has_bom;
	int bare_lf;
	int whole;
	size_t line_count;
	struct ce_part root;
};

/*
 * Summary of one logical line's unfolded header during ce_ics_read.
 */
struct ce_header {
	size_t name_pos;
	size_t name_length;
	size_t value_pos;
	int has_group;
	int has_params;
	int has_colon;
	int has_value;
};

/*
 * Two-pass serialization cursor for ce_ics_write.
 *
 * When out is NULL, counts bytes and checks CE_ICS_MAX; when non-NULL,
 * copies the exact bytes into out.
 */
struct ce_writer {
	char *out;
	size_t length;
	int bare_lf;
	int wrote_line;
	char last_byte;
};

static char ics_upper(char ch);
static int ics_name_equal(const char *upper, const char *query);
static int ics_next_byte(const char *raw, size_t raw_length, size_t *pos, char *out);
static int ics_read_line_span(const char *source, size_t source_length, size_t *pos, size_t *start_out, size_t *end_out);
static void ics_scan_header(const char *raw, size_t raw_length, struct ce_header *hdr);
static int ics_extract_upper(const char *raw, size_t raw_length, size_t start_pos, size_t count, char inline_buf[CE_NAME_INLINE], char **out, size_t *len_out);
static void ics_free_name(char *name, char *inline_buf);
static void ics_link_append(struct ce_part *parent, struct ce_node *node);
static void ics_free_line(struct ce_line *line);
static void ics_free_children(struct ce_part *part);
static void ics_free_part(struct ce_part *part);
static int ics_write_bytes(struct ce_writer *writer, const char *bytes, size_t length, int is_line);
static int ics_write_part(struct ce_writer *writer, const struct ce_part *part);
static int ics_write_doc(const struct ce_ics *ics, char *out, size_t *length_out);
static int ics_param_emit(char *value, size_t room, size_t *out_len, char ch);

/*
 * Parses an iCalendar byte buffer into an owned tree of components and lines.
 *
 * Keeps a copy of the input bytes.  Returns 0, EINVAL when input is empty,
 * contains NUL, or has no component, EMSGSIZE when a hard limit is exceeded,
 * or ENOMEM on allocation failure.
 */
int
ce_ics_read(
	const void *bytes,
	size_t length,
	struct ce_ics **ics)
{
	struct ce_part *stack[CE_ICS_DEPTH + 1U];
	struct ce_header hdr;
	struct ce_ics *doc;
	struct ce_part *part;
	struct ce_line *line;
	const unsigned char *raw_bytes;
	const void *nul_found;
	const char *first_lf;
	const char *line_raw;
	const char *open_name;
	char name_inline[CE_NAME_INLINE];
	char comp_inline[CE_NAME_INLINE];
	char *prop_name;
	char *comp_name;
	size_t comp_len;
	size_t pos;
	size_t line_start;
	size_t line_end;
	size_t line_len;
	size_t depth;
	size_t part_count;
	size_t match;
	int same;
	int is_begin;
	int is_end;
	int error;

	/* Validates arguments and clears output before allocating. */
	if (ics == NULL)
		return EINVAL;
	*ics = NULL;
	if (bytes == NULL || length == 0U)
		return EINVAL;
	if (length > CE_ICS_MAX)
		return EMSGSIZE;

	/* Rejects embedded NUL bytes. */
	nul_found = memchr(bytes, '\0', length);
	if (nul_found != NULL)
		return EINVAL;

	/* Allocates the document container and an owned copy of the bytes. */
	doc = calloc(1U, sizeof(*doc));
	if (doc == NULL)
		return ENOMEM;
	doc->source = malloc(length + 1U);
	if (doc->source == NULL) {
		free(doc);
		return ENOMEM;
	}

	/* Initializes the owned source buffer, wholeness flag and virtual root. */
	memcpy(doc->source, bytes, length);
	doc->source[length] = '\0';
	doc->source_length = length;
	doc->whole = 1;
	doc->root.node.kind = CE_NODE_PART;
	doc->root.ics = doc;

	/* Records and steps past a leading UTF-8 BOM without dropping it. */
	pos = 0U;
	raw_bytes = (const unsigned char *)doc->source;
	if (length >= CE_BOM_LENGTH &&
	    raw_bytes[0] == 0xefU &&
	    raw_bytes[1] == 0xbbU &&
	    raw_bytes[2] == 0xbfU) {
		doc->has_bom = 1;
		pos = CE_BOM_LENGTH;
	}

	/* Records whether the first line terminates with bare LF instead of CRLF. */
	first_lf = memchr(doc->source + pos, '\n', length - pos);
	if (first_lf != NULL) {
		if (first_lf == doc->source + pos || first_lf[-1] != '\r')
			doc->bare_lf = 1;
	}

	/* Scans every logical line into the component tree. */
	stack[0] = &doc->root;
	depth = 0U;
	part_count = 0U;
	error = 0;
	while (pos < length) {
		if (doc->line_count >= CE_ICS_LINES) {
			error = EMSGSIZE;
			goto fail;
		}

		/* Reads one folded or unfolded logical line span. */
		error = ics_read_line_span(doc->source,
					   length,
					   &pos,
					   &line_start,
					   &line_end);
		if (error != 0)
			goto fail;
		doc->line_count++;

		/* Scans the line header and checks for BEGIN or END delimiters. */
		line_raw = doc->source + line_start;
		line_len = line_end - line_start;
		ics_scan_header(line_raw, line_len, &hdr);
		is_begin = 0;
		is_end = 0;
		if (hdr.has_colon != 0 &&
		    hdr.has_group == 0 &&
		    hdr.has_params == 0 &&
		    (hdr.name_length == 5U || hdr.name_length == 3U)) {
			error = ics_extract_upper(line_raw,
						  line_len,
						  hdr.name_pos,
						  hdr.name_length,
						  name_inline,
						  &prop_name,
						  NULL);
			if (error != 0)
				goto fail;
			same = strcmp(prop_name, "BEGIN");
			if (same == 0)
				is_begin = 1;
			same = strcmp(prop_name, "END");
			if (same == 0)
				is_end = 1;
			ics_free_name(prop_name, name_inline);
		}

		/* Opens a new nested component on a non-empty BEGIN line. */
		if (is_begin != 0) {
			error = ics_extract_upper(line_raw,
						  line_len,
						  hdr.value_pos,
						  0U,
						  comp_inline,
						  &comp_name,
						  &comp_len);
			if (error != 0)
				goto fail;
			if (comp_len > 0U) {
				if (depth >= CE_ICS_DEPTH) {
					ics_free_name(comp_name, comp_inline);
					error = EMSGSIZE;
					goto fail;
				}
				part = calloc(1U, sizeof(*part));
				if (part == NULL) {
					ics_free_name(comp_name, comp_inline);
					error = ENOMEM;
					goto fail;
				}
				part->node.kind = CE_NODE_PART;
				part->ics = doc;
				part->depth = (unsigned)(depth + 1U);
				if (comp_name == comp_inline) {
					memcpy(part->name_inline, comp_inline, comp_len + 1U);
					part->name = part->name_inline;
				} else {
					part->name = comp_name;
				}
				part->begin_raw = line_raw;
				part->begin_raw_length = line_len;
				ics_link_append(stack[depth], &part->node);
				depth++;
				stack[depth] = part;
				part_count++;
				continue;
			}

			/* An empty BEGIN marks the file not whole and stays as a line. */
			ics_free_name(comp_name, comp_inline);
			doc->whole = 0;
		}

		/* Closes through the innermost matching open component on END. */
		if (is_end != 0) {
			error = ics_extract_upper(line_raw,
						  line_len,
						  hdr.value_pos,
						  0U,
						  comp_inline,
						  &comp_name,
						  &comp_len);
			if (error != 0)
				goto fail;
			match = 0U;
			if (comp_len > 0U) {
				for (match = depth; match > 0U; match--) {
					open_name = ce_part_name(stack[match]);
					same = strcmp(open_name, comp_name);
					if (same == 0)
						break;
				}
			}
			ics_free_name(comp_name, comp_inline);
			if (match > 0U) {
				if (match < depth)
					doc->whole = 0;
				stack[match]->end_raw = line_raw;
				stack[match]->end_raw_length = line_len;
				depth = match - 1U;
				continue;
			}

			/* Unmatched END marks the file not whole and stays as a line. */
			doc->whole = 0;
		}

		/* Allocates and appends one content or nameless raw line node. */
		line = calloc(1U, sizeof(*line));
		if (line == NULL) {
			error = ENOMEM;
			goto fail;
		}
		line->node.kind = CE_NODE_LINE;
		line->raw = line_raw;
		line->raw_length = line_len;
		if (hdr.has_colon != 0 && hdr.name_length > 0U) {
			error = ics_extract_upper(line_raw,
						  line_len,
						  hdr.name_pos,
						  hdr.name_length,
						  line->name_inline,
						  &line->name,
						  NULL);
			if (error != 0) {
				free(line);
				goto fail;
			}
			line->has_value = hdr.has_value;
		}
		ics_link_append(stack[depth], &line->node);
	}

	/* Rejects files with no component at all. */
	if (part_count == 0U) {
		error = EINVAL;
		goto fail;
	}

	/* Unclosed components at end of file make the file not whole. */
	if (depth != 0U)
		doc->whole = 0;

	/* Succeeded: caller owns the parsed document tree. */
	*ics = doc;
	return 0;

fail:
	ce_ics_free(doc);
	return error;
}

/*
 * Reports whether every component in the file was opened and closed cleanly.
 */
int
ce_ics_whole(
	const struct ce_ics *ics)
{
	/* A NULL or malformed document is not whole. */
	if (ics == NULL || ics->whole == 0)
		return 0;

	/* Succeeded: every component closed in matching order. */
	return 1;
}

/*
 * Serializes a document into a newly allocated NUL-terminated buffer.
 *
 * Returns the original bytes unchanged when ce_ics_whole(ics) is 0.
 */
int
ce_ics_write(
	const struct ce_ics *ics,
	char **text,
	size_t *length)
{
	char *buffer;
	size_t total;
	int error;

	/* Clears outputs and validates required pointers. */
	if (text != NULL)
		*text = NULL;
	if (length != NULL)
		*length = 0U;
	if (ics == NULL || text == NULL)
		return EINVAL;

	/* Returns an exact copy of the source when the file was not whole. */
	if (ics->whole == 0) {
		buffer = malloc(ics->source_length + 1U);
		if (buffer == NULL)
			return ENOMEM;
		memcpy(buffer, ics->source, ics->source_length);
		buffer[ics->source_length] = '\0';
		*text = buffer;
		if (length != NULL)
			*length = ics->source_length;
		return 0;
	}

	/* Measures the exact output length before allocating. */
	error = ics_write_doc(ics, NULL, &total);
	if (error != 0)
		return error;
	buffer = malloc(total + 1U);
	if (buffer == NULL)
		return ENOMEM;

	/* Serializes the tree into the allocated buffer. */
	error = ics_write_doc(ics, buffer, &total);
	if (error != 0) {
		free(buffer);
		return error;
	}
	buffer[total] = '\0';
	*text = buffer;
	if (length != NULL)
		*length = total;

	/* Succeeded: caller owns the serialized buffer. */
	return 0;
}

/*
 * Frees a parsed iCalendar document and all parts and lines inside it.
 */
void
ce_ics_free(
	struct ce_ics *ics)
{
	/* Allows freeing NULL safely. */
	if (ics == NULL)
		return;

	/* Releases the tree, source copy and document container. */
	ics_free_children(&ics->root);
	free(ics->source);
	free(ics);
}

/*
 * Returns the virtual root part whose children are the outermost components.
 */
struct ce_part *
ce_ics_root(
	struct ce_ics *ics)
{
	/* Returns NULL when no document is provided. */
	if (ics == NULL)
		return NULL;

	/* Returns the embedded virtual root part. */
	return &ics->root;
}

/*
 * Iterates child components of parent matching name (or any when name is NULL).
 */
struct ce_part *
ce_part_next(
	struct ce_part *parent,
	const char *name,
	struct ce_part *after)
{
	struct ce_node *cursor;
	struct ce_part *part;
	const char *part_name;
	int matched;

	/* Validates parent and resolves the starting sibling cursor. */
	if (parent == NULL)
		return NULL;
	if (after != NULL) {
		if (after->node.parent != parent)
			return NULL;
		cursor = after->node.next;
	} else {
		cursor = parent->first_child;
	}

	/* Walks sibling nodes until a matching child component is found. */
	while (cursor != NULL) {
		if (cursor->kind == CE_NODE_PART) {
			part = (struct ce_part *)cursor;
			matched = 1;
			if (name != NULL) {
				part_name = ce_part_name(part);
				matched = ics_name_equal(part_name, name);
			}
			if (matched != 0)
				return part;
		}
		cursor = cursor->next;
	}

	/* No more matching child components. */
	return NULL;
}

/*
 * Returns the uppercase component name of part, or "" for the root or NULL.
 */
const char *
ce_part_name(
	const struct ce_part *part)
{
	/* Returns empty string for NULL or the virtual root. */
	if (part == NULL || part->name == NULL)
		return "";

	/* Returns the stored uppercase component name. */
	return part->name;
}

/*
 * Iterates named content lines of part matching name (or any when name is NULL).
 */
struct ce_line *
ce_line_next(
	struct ce_part *part,
	const char *name,
	struct ce_line *after)
{
	struct ce_node *cursor;
	struct ce_line *line;
	const char *line_name;
	int matched;

	/* Validates parent and resolves the starting sibling cursor. */
	if (part == NULL)
		return NULL;
	if (after != NULL) {
		if (after->node.parent != part)
			return NULL;
		cursor = after->node.next;
	} else {
		cursor = part->first_child;
	}

	/* Walks sibling nodes, skipping child parts and nameless raw lines. */
	while (cursor != NULL) {
		if (cursor->kind == CE_NODE_LINE) {
			line = (struct ce_line *)cursor;
			line_name = ce_line_name(line);
			if (line_name[0] != '\0') {
				matched = 1;
				if (name != NULL)
					matched = ics_name_equal(line_name, name);
				if (matched != 0)
					return line;
			}
		}
		cursor = cursor->next;
	}

	/* No more matching property lines. */
	return NULL;
}

/*
 * Returns the uppercase property name of line without any group prefix.
 */
const char *
ce_line_name(
	const struct ce_line *line)
{
	/* Returns empty string for NULL or nameless raw lines. */
	if (line == NULL || line->name == NULL)
		return "";

	/* Returns the stored uppercase property name. */
	return line->name;
}

/*
 * Returns the unfolded (still escaped) value of line, "" for none, or NULL
 * on allocation failure.
 */
const char *
ce_line_value(
	struct ce_line *line)
{
	size_t pos;
	size_t value_start;
	size_t value_len;
	size_t out_at;
	char *cache;
	char ch;
	int quoted;
	int found_colon;
	int more;

	/* Returns cached or empty value immediately when possible. */
	if (line == NULL)
		return "";
	if (line->value_cache != NULL)
		return line->value_cache;
	if (line->has_value == 0)
		return "";

	/* Finds the first unquoted colon in the unfolded line bytes. */
	pos = 0U;
	quoted = 0;
	found_colon = 0;
	for (;;) {
		more = ics_next_byte(line->raw, line->raw_length, &pos, &ch);
		if (more == 0)
			break;
		if (ch == '"') {
			quoted = !quoted;
		} else if (quoted == 0 && ch == ':') {
			found_colon = 1;
			break;
		}
	}
	if (found_colon == 0)
		return "";

	/* Counts the exact unfolded value length before allocating. */
	value_start = pos;
	value_len = 0U;
	for (;;) {
		more = ics_next_byte(line->raw, line->raw_length, &pos, &ch);
		if (more == 0)
			break;
		value_len++;
	}
	if (value_len == 0U)
		return "";

	/* Allocates and populates the unfolded value cache. */
	cache = malloc(value_len + 1U);
	if (cache == NULL)
		return NULL;
	pos = value_start;
	out_at = 0U;
	for (;;) {
		more = ics_next_byte(line->raw, line->raw_length, &pos, &ch);
		if (more == 0)
			break;
		cache[out_at] = ch;
		out_at++;
	}
	cache[out_at] = '\0';
	line->value_cache = cache;

	/* Succeeded: returns the cached unfolded value. */
	return line->value_cache;
}

/*
 * Reads one named parameter of line into value, unwrapping surrounding quotes
 * and decoding RFC 6868 caret escapes (^n, ^^, ^').
 */
int
ce_line_parameter(
	struct ce_line *line,
	const char *name,
	char *value,
	size_t room)
{
	const char *line_name;
	size_t name_len;
	size_t pos;
	size_t val_pos;
	size_t matched;
	size_t raw_len;
	size_t quotes;
	size_t seen;
	size_t out_len;
	char first_ch;
	char last_ch;
	char ch;
	char up_ch;
	char up_q;
	int quoted;
	int found_semi;
	int name_ok;
	int unwrap;
	int caret;
	int more;
	int error;

	/* Clears output and validates required arguments. */
	if (value != NULL && room > 0U)
		value[0] = '\0';
	if (line == NULL || name == NULL || name[0] == '\0' || value == NULL)
		return EINVAL;
	line_name = ce_line_name(line);
	if (line_name[0] == '\0')
		return ENOENT;

	/* Advances to the first unquoted semicolon before the unquoted colon. */
	name_len = strlen(name);
	pos = 0U;
	quoted = 0;
	found_semi = 0;
	for (;;) {
		more = ics_next_byte(line->raw, line->raw_length, &pos, &ch);
		if (more == 0)
			break;
		if (ch == '"') {
			quoted = !quoted;
		} else if (quoted == 0 && ch == ';') {
			found_semi = 1;
			break;
		} else if (quoted == 0 && ch == ':') {
			break;
		}
	}
	if (found_semi == 0)
		return ENOENT;

	/* Inspects each semicolon-delimited parameter before the colon. */
	for (;;) {
		name_ok = 1;
		matched = 0U;
		for (;;) {
			more = ics_next_byte(line->raw, line->raw_length, &pos, &ch);
			if (more == 0)
				return ENOENT;
			if (ch == '=' || ch == ';' || ch == ':')
				break;
			if (matched >= name_len) {
				name_ok = 0;
			} else {
				up_ch = ics_upper(ch);
				up_q = ics_upper(name[matched]);
				if (up_ch != up_q)
					name_ok = 0;
			}
			matched++;
		}
		if (ch == ':')
			return ENOENT;
		if (ch == ';')
			continue;

		/* Measures the raw parameter value and detects a single quoted string. */
		val_pos = pos;
		raw_len = 0U;
		quotes = 0U;
		first_ch = '\0';
		last_ch = '\0';
		quoted = 0;
		for (;;) {
			more = ics_next_byte(line->raw, line->raw_length, &pos, &ch);
			if (more == 0)
				break;
			if (quoted == 0 && (ch == ';' || ch == ':'))
				break;
			if (raw_len == 0U)
				first_ch = ch;
			last_ch = ch;
			if (ch == '"') {
				quoted = !quoted;
				quotes++;
			}
			raw_len++;
		}

		/* Decodes the matched parameter value into the caller's buffer. */
		if (name_ok != 0 && matched == name_len) {
			unwrap = 0;
			if (raw_len >= 2U && first_ch == '"' && last_ch == '"' && quotes == 2U)
				unwrap = 1;
			pos = val_pos;
			out_len = 0U;
			caret = 0;
			for (seen = 0U; seen < raw_len; seen++) {
				more = ics_next_byte(line->raw, line->raw_length, &pos, &ch);
				if (more == 0)
					break;
				if (unwrap != 0 && (seen == 0U || seen + 1U == raw_len))
					continue;
				if (caret != 0) {
					caret = 0;
					if (ch == 'n') {
						error = ics_param_emit(value, room, &out_len, '\n');
					} else if (ch == '^') {
						error = ics_param_emit(value, room, &out_len, '^');
					} else if (ch == '\'') {
						error = ics_param_emit(value, room, &out_len, '"');
					} else {
						error = ics_param_emit(value, room, &out_len, '^');
						if (error == 0)
							error = ics_param_emit(value, room, &out_len, ch);
					}
					if (error != 0)
						return error;
					continue;
				}
				if (ch == '^') {
					caret = 1;
					continue;
				}
				error = ics_param_emit(value, room, &out_len, ch);
				if (error != 0)
					return error;
			}
			if (caret != 0) {
				error = ics_param_emit(value, room, &out_len, '^');
				if (error != 0)
					return error;
			}
			if (out_len >= room) {
				if (room > 0U)
					value[0] = '\0';
				return EMSGSIZE;
			}
			value[out_len] = '\0';

			/* Succeeded: decoded parameter value is written. */
			return 0;
		}
		if (more == 0 || ch == ':')
			break;
	}

	/* Parameter name was not found on this line. */
	return ENOENT;
}

/* Converts one ASCII lowercase letter to uppercase without locale dependence. */
static char
ics_upper(
	char ch)
{
	/* Maps only ASCII 'a'..'z'. */
	if (ch >= 'a' && ch <= 'z')
		return (char)(ch - ('a' - 'A'));

	/* Returns every other byte unchanged. */
	return ch;
}

/* Compares an uppercase ASCII name against query case-insensitively. */
static int
ics_name_equal(
	const char *upper,
	const char *query)
{
	size_t index;
	char up_q;

	/* Compares byte by byte until either string ends. */
	index = 0U;
	while (upper[index] != '\0' && query[index] != '\0') {
		up_q = ics_upper(query[index]);
		if (upper[index] != up_q)
			return 0;
		index++;
	}

	/* Both strings must end together. */
	if (upper[index] == '\0' && query[index] == '\0')
		return 1;

	/* Lengths differed. */
	return 0;
}

/* Yields the next unfolded byte from a logical line's raw bytes. */
static int
ics_next_byte(
	const char *raw,
	size_t raw_length,
	size_t *pos,
	char *out)
{
	size_t at;

	/* Skips fold sequences (CRLF or LF followed by SPACE or HTAB). */
	at = *pos;
	while (at < raw_length) {
		if (raw[at] == '\r' && at + 1U < raw_length && raw[at + 1U] == '\n') {
			if (at + 2U < raw_length && (raw[at + 2U] == ' ' || raw[at + 2U] == '\t')) {
				at += 3U;
				continue;
			}
			*pos = raw_length;
			return 0;
		}
		if (raw[at] == '\n') {
			if (at + 1U < raw_length && (raw[at + 1U] == ' ' || raw[at + 1U] == '\t')) {
				at += 2U;
				continue;
			}
			*pos = raw_length;
			return 0;
		}
		*out = raw[at];
		*pos = at + 1U;
		return 1;
	}

	/* Reached the end of the raw line bytes. */
	*pos = at;
	return 0;
}

/* Reads one logical line span and enforces CE_ICS_LINE_MAX on its unfolded length. */
static int
ics_read_line_span(
	const char *source,
	size_t source_length,
	size_t *pos,
	size_t *start_out,
	size_t *end_out)
{
	size_t start;
	size_t at;
	size_t content_end;
	size_t cont_start;
	size_t cont_end;
	size_t unfolded;

	/* Scans the first physical line up to LF or EOF. */
	start = *pos;
	at = start;
	while (at < source_length && source[at] != '\n')
		at++;
	content_end = at;
	if (at < source_length && at > start && source[at - 1U] == '\r')
		content_end = at - 1U;
	if (at < source_length)
		at++;

	/* Blank lines stand alone and do not swallow indented lines after them. */
	unfolded = content_end - start;
	if (unfolded == 0U) {
		*start_out = start;
		*end_out = at;
		*pos = at;
		return 0;
	}
	if (unfolded > CE_ICS_LINE_MAX)
		return EMSGSIZE;

	/* Absorbs every following fold continuation line. */
	while (at < source_length && (source[at] == ' ' || source[at] == '\t')) {
		cont_start = at + 1U;
		at = cont_start;
		while (at < source_length && source[at] != '\n')
			at++;
		cont_end = at;
		if (at < source_length && at > cont_start && source[at - 1U] == '\r')
			cont_end = at - 1U;
		if (at < source_length)
			at++;
		if (cont_end - cont_start > CE_ICS_LINE_MAX - unfolded)
			return EMSGSIZE;
		unfolded += cont_end - cont_start;
	}

	/* Succeeded: reports the full raw span of the logical line. */
	*start_out = start;
	*end_out = at;
	*pos = at;
	return 0;
}

/* Scans a logical line's header to find its name span, delimiters and value start. */
static void
ics_scan_header(
	const char *raw,
	size_t raw_length,
	struct ce_header *hdr)
{
	size_t pos;
	char ch;
	int quoted;
	int in_name;
	int more;

	/* Walks unfolded bytes until the first unquoted colon or end of line. */
	memset(hdr, 0, sizeof(*hdr));
	pos = 0U;
	quoted = 0;
	in_name = 1;
	for (;;) {
		more = ics_next_byte(raw, raw_length, &pos, &ch);
		if (more == 0)
			break;
		if (ch == '"') {
			quoted = !quoted;
			if (in_name != 0)
				hdr->name_length++;
			continue;
		}
		if (quoted == 0 && ch == ':') {
			hdr->has_colon = 1;
			hdr->value_pos = pos;
			break;
		}
		if (quoted == 0 && in_name != 0 && ch == ';') {
			hdr->has_params = 1;
			in_name = 0;
			continue;
		}
		if (in_name != 0) {
			if (ch == '.') {
				hdr->has_group = 1;
				hdr->name_pos = pos;
				hdr->name_length = 0U;
			} else {
				hdr->name_length++;
			}
		}
	}

	/* Notes whether at least one unfolded byte follows the colon. */
	if (hdr->has_colon != 0) {
		more = ics_next_byte(raw, raw_length, &pos, &ch);
		if (more != 0)
			hdr->has_value = 1;
	}
}

/* Extracts count unfolded bytes (or to EOL when count is 0) in ASCII uppercase. */
static int
ics_extract_upper(
	const char *raw,
	size_t raw_length,
	size_t start_pos,
	size_t count,
	char inline_buf[CE_NAME_INLINE],
	char **out,
	size_t *len_out)
{
	size_t pos;
	size_t length;
	size_t index;
	char *dest;
	char ch;
	int more;

	/* Measures unfolded length to EOL when count is not specified. */
	length = count;
	if (length == 0U) {
		pos = start_pos;
		for (;;) {
			more = ics_next_byte(raw, raw_length, &pos, &ch);
			if (more == 0)
				break;
			length++;
		}
	}

	/* Uses inline_buf for short names and malloc for unusually long ones. */
	if (length < CE_NAME_INLINE) {
		dest = inline_buf;
	} else {
		dest = malloc(length + 1U);
		if (dest == NULL)
			return ENOMEM;
	}

	/* Copies each unfolded byte in ASCII uppercase. */
	pos = start_pos;
	index = 0U;
	while (index < length) {
		more = ics_next_byte(raw, raw_length, &pos, &ch);
		if (more == 0)
			break;
		dest[index] = ics_upper(ch);
		index++;
	}
	dest[index] = '\0';
	*out = dest;
	if (len_out != NULL)
		*len_out = index;

	/* Succeeded: uppercase string is ready. */
	return 0;
}

/* Frees name when it was heap-allocated rather than pointing at inline_buf. */
static void
ics_free_name(
	char *name,
	char *inline_buf)
{
	/* Only frees out-of-line heap allocations. */
	if (name != NULL && name != inline_buf)
		free(name);
}

/* Appends a line or component node at the end of parent's child list. */
static void
ics_link_append(
	struct ce_part *parent,
	struct ce_node *node)
{
	/* Links node after parent's current last child. */
	node->parent = parent;
	node->prev = parent->last_child;
	node->next = NULL;
	if (parent->last_child != NULL)
		parent->last_child->next = node;
	else
		parent->first_child = node;
	parent->last_child = node;
}

/* Frees one content line node and any heap buffers it owns. */
static void
ics_free_line(
	struct ce_line *line)
{
	/* Releases owned raw text, long name, value cache and the node itself. */
	if (line->owned_raw != 0)
		free((void *)line->raw);
	ics_free_name(line->name, line->name_inline);
	free(line->value_cache);
	free(line);
}

/* Frees all child nodes of part without freeing part itself. */
static void
ics_free_children(
	struct ce_part *part)
{
	struct ce_node *cursor;
	struct ce_node *next;

	/* Releases every child line and nested component in order. */
	cursor = part->first_child;
	while (cursor != NULL) {
		next = cursor->next;
		if (cursor->kind == CE_NODE_PART)
			ics_free_part((struct ce_part *)cursor);
		else
			ics_free_line((struct ce_line *)cursor);
		cursor = next;
	}
	part->first_child = NULL;
	part->last_child = NULL;
}

/* Frees one heap-allocated component node and its subtree. */
static void
ics_free_part(
	struct ce_part *part)
{
	/* Releases descendants, owned framing lines, long name and part itself. */
	ics_free_children(part);
	if (part->owned_begin != 0)
		free((void *)part->begin_raw);
	if (part->owned_end != 0)
		free((void *)part->end_raw);
	ics_free_name(part->name, part->name_inline);
	free(part);
}

/* Measures or writes one byte range, separating lines if a prior line lacked LF. */
static int
ics_write_bytes(
	struct ce_writer *writer,
	const char *bytes,
	size_t length,
	int is_line)
{
	const char *eol;
	size_t eol_len;

	/* Ignores empty spans such as an absent END line. */
	if (length == 0U)
		return 0;

	/* Inserts a line break if a new line follows one lacking a trailing LF. */
	if (is_line != 0 && writer->wrote_line != 0 && writer->last_byte != '\n') {
		eol = "\r\n";
		eol_len = 2U;
		if (writer->bare_lf != 0) {
			eol = "\n";
			eol_len = 1U;
		}
		if (eol_len > CE_ICS_MAX - writer->length)
			return EMSGSIZE;
		if (writer->out != NULL)
			memcpy(writer->out + writer->length, eol, eol_len);
		writer->length += eol_len;
		writer->last_byte = '\n';
	}

	/* Enforces CE_ICS_MAX and copies when writing into an output buffer. */
	if (length > CE_ICS_MAX - writer->length)
		return EMSGSIZE;
	if (writer->out != NULL)
		memcpy(writer->out + writer->length, bytes, length);
	writer->length += length;
	if (is_line != 0) {
		writer->wrote_line = 1;
		writer->last_byte = bytes[length - 1U];
	}

	/* Succeeded: byte span accounted for. */
	return 0;
}

/* Recursively measures or serializes one component and its children. */
static int
ics_write_part(
	struct ce_writer *writer,
	const struct ce_part *part)
{
	const struct ce_node *cursor;
	const struct ce_line *line;
	const struct ce_part *child;
	int error;

	/* Writes the opening BEGIN line of a non-root component. */
	error = ics_write_bytes(writer, part->begin_raw, part->begin_raw_length, 1);
	if (error != 0)
		return error;

	/* Writes every child line and child component in order. */
	cursor = part->first_child;
	while (cursor != NULL) {
		if (cursor->kind == CE_NODE_PART) {
			child = (const struct ce_part *)cursor;
			error = ics_write_part(writer, child);
		} else {
			line = (const struct ce_line *)cursor;
			error = ics_write_bytes(writer, line->raw, line->raw_length, 1);
		}
		if (error != 0)
			return error;
		cursor = cursor->next;
	}

	/* Writes the closing END line when present. */
	error = ics_write_bytes(writer, part->end_raw, part->end_raw_length, 1);
	if (error != 0)
		return error;

	/* Succeeded: component serialized. */
	return 0;
}

/* Runs one full measure or emit pass over ics including its optional BOM. */
static int
ics_write_doc(
	const struct ce_ics *ics,
	char *out,
	size_t *length_out)
{
	static const unsigned char bom[CE_BOM_LENGTH] = { 0xefU, 0xbbU, 0xbfU };
	struct ce_writer writer;
	int error;

	/* Emits the preserved BOM first when the source started with one. */
	memset(&writer, 0, sizeof(writer));
	writer.out = out;
	writer.bare_lf = ics->bare_lf;
	if (ics->has_bom != 0) {
		error = ics_write_bytes(&writer, (const char *)bom, CE_BOM_LENGTH, 0);
		if (error != 0)
			return error;
	}

	/* Emits the root subtree in document order. */
	error = ics_write_part(&writer, &ics->root);
	if (error != 0)
		return error;
	*length_out = writer.length;

	/* Succeeded: pass finished within CE_ICS_MAX. */
	return 0;
}

/* Appends one decoded parameter byte into value if room leaves space for NUL. */
static int
ics_param_emit(
	char *value,
	size_t room,
	size_t *out_len,
	char ch)
{
	/* Rejects writes that would overflow room. */
	if (room == 0U || *out_len + 1U >= room) {
		if (room > 0U)
			value[0] = '\0';
		return EMSGSIZE;
	}

	/* Appends the decoded byte. */
	value[*out_len] = ch;
	(*out_len)++;

	/* Succeeded: byte written. */
	return 0;
}
