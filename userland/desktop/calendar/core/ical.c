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
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Inline room for short uppercase property and component names, with NUL. */
#define CE_NAME_INLINE		32U

/* Length of a leading UTF-8 byte order mark. */
#define CE_BOM_LENGTH		3U

/* Maximum content octets per physical line when folding new lines. */
#define CE_FOLD_WIDTH		75U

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
static int ics_valid_name(const char *name, int allow_framing);
static int ics_valid_params(const char *parameters);
static int ics_valid_value(const char *value);
static int ics_copy_name_upper(char inline_buf[CE_NAME_INLINE], char **out, const char *name, size_t length);
static int ics_format_folded(const char *prefix, size_t prefix_len, const char *params, size_t params_len, const char *value, size_t value_len, int bare_lf, char **raw_out, size_t *raw_len_out);
static int ics_extract_prefix(const struct ce_line *line, int keep_params, char **prefix_out, size_t *len_out);
static void ics_link_before(struct ce_part *parent, struct ce_node *before, struct ce_node *node);
static void ics_link_after(struct ce_part *parent, struct ce_node *after, struct ce_node *node);
static void ics_unlink(struct ce_node *node);
static void ics_part_stats(const struct ce_part *part, unsigned *height_out, size_t *lines_out);
static int ics_clone_line(const struct ce_line *src, struct ce_line **out);
static int ics_clone_part(struct ce_ics *target_ics, unsigned depth, const struct ce_part *src, struct ce_part **out);
static int ics_utf8_step(const unsigned char *bytes, size_t *consumed);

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

/*
 * Sets one property on part: replaces the first matching line in place and
 * removes any later duplicates, or adds a new line when none exists.
 */
int
ce_part_set(
	struct ce_part *part,
	const char *name,
	const char *parameters,
	const char *value)
{
	struct ce_line *first;
	struct ce_line *dup;
	struct ce_line *next_dup;
	const char *params;
	char *new_raw;
	char *new_cache;
	char *upper_name;
	char name_inline[CE_NAME_INLINE];
	size_t name_len;
	size_t params_len;
	size_t value_len;
	size_t new_raw_len;
	int ok;
	int error;

	/* Validates arguments and ensures the document is modifiable. */
	if (part == NULL || part->ics == NULL)
		return EINVAL;
	if (part->ics->whole == 0)
		return ENOTSUP;
	ok = ics_valid_name(name, 0);
	if (ok == 0)
		return EINVAL;
	ok = ics_valid_params(parameters);
	if (ok == 0)
		return EINVAL;
	ok = ics_valid_value(value);
	if (ok == 0)
		return EINVAL;

	/* Adds a new line when no line of this name exists yet. */
	first = ce_line_next(part, name, NULL);
	if (first == NULL) {
		error = ce_part_add(part, name, parameters, value, NULL);
		if (error != 0)
			return error;
		return 0;
	}

	/* Formats the replacement line and caches its value before mutating. */
	name_len = strlen(name);
	error = ics_copy_name_upper(name_inline, &upper_name, name, name_len);
	if (error != 0)
		return error;
	params = "";
	if (parameters != NULL)
		params = parameters;
	params_len = strlen(params);
	value_len = strlen(value);
	error = ics_format_folded(upper_name,
				  name_len,
				  params,
				  params_len,
				  value,
				  value_len,
				  part->ics->bare_lf,
				  &new_raw,
				  &new_raw_len);
	ics_free_name(upper_name, name_inline);
	if (error != 0)
		return error;
	new_cache = NULL;
	if (value_len > 0U) {
		new_cache = malloc(value_len + 1U);
		if (new_cache == NULL) {
			free(new_raw);
			return ENOMEM;
		}

		memcpy(new_cache, value, value_len + 1U);
	}

	/* Commits the replacement in place and removes all later duplicates. */
	if (first->owned_raw != 0)
		free((void *)first->raw);
	free(first->value_cache);
	first->raw = new_raw;
	first->raw_length = new_raw_len;
	first->owned_raw = 1;
	first->value_cache = new_cache;
	first->has_value = 0;
	if (value_len > 0U)
		first->has_value = 1;
	dup = ce_line_next(part, name, first);
	while (dup != NULL) {
		next_dup = ce_line_next(part, name, dup);
		ce_line_remove(dup);
		dup = next_dup;
	}

	/* Succeeded: only the first matching line remains with the new value. */
	return 0;
}

/*
 * Adds a new content line to part after the last line of the same name,
 * else before the first child component, else before END.
 */
int
ce_part_add(
	struct ce_part *part,
	const char *name,
	const char *parameters,
	const char *value,
	struct ce_line **line)
{
	struct ce_line *created;
	struct ce_node *cursor;
	struct ce_node *last_same;
	struct ce_node *first_part;
	struct ce_line *existing;
	const char *existing_name;
	const char *params;
	char *new_raw;
	char *new_cache;
	size_t name_len;
	size_t params_len;
	size_t value_len;
	size_t new_raw_len;
	int ok;
	int matched;
	int error;

	/* Clears optional output and validates arguments and limits. */
	if (line != NULL)
		*line = NULL;
	if (part == NULL || part->ics == NULL)
		return EINVAL;
	if (part->ics->whole == 0)
		return ENOTSUP;
	ok = ics_valid_name(name, 0);
	if (ok == 0)
		return EINVAL;
	ok = ics_valid_params(parameters);
	if (ok == 0)
		return EINVAL;
	ok = ics_valid_value(value);
	if (ok == 0)
		return EINVAL;
	if (part->ics->line_count >= CE_ICS_LINES)
		return EMSGSIZE;

	/* Allocates the line node, its uppercase name, folded text and cache. */
	created = calloc(1U, sizeof(*created));
	if (created == NULL)
		return ENOMEM;
	created->node.kind = CE_NODE_LINE;
	name_len = strlen(name);
	error = ics_copy_name_upper(created->name_inline, &created->name, name, name_len);
	if (error != 0) {
		ics_free_line(created);
		return error;
	}

	params = "";
	if (parameters != NULL)
		params = parameters;
	params_len = strlen(params);
	value_len = strlen(value);
	error = ics_format_folded(created->name,
				  name_len,
				  params,
				  params_len,
				  value,
				  value_len,
				  part->ics->bare_lf,
				  &new_raw,
				  &new_raw_len);
	if (error != 0) {
		ics_free_line(created);
		return error;
	}

	created->raw = new_raw;
	created->raw_length = new_raw_len;
	created->owned_raw = 1;
	if (value_len > 0U) {
		new_cache = malloc(value_len + 1U);
		if (new_cache == NULL) {
			ics_free_line(created);
			return ENOMEM;
		}

		memcpy(new_cache, value, value_len + 1U);
		created->value_cache = new_cache;
		created->has_value = 1;
	}

	/* Finds the insertion point: after last same-named line, else before first child part. */
	last_same = NULL;
	first_part = NULL;
	cursor = part->first_child;
	while (cursor != NULL) {
		if (cursor->kind == CE_NODE_PART) {
			if (first_part == NULL)
				first_part = cursor;
		} else {
			existing = (struct ce_line *)cursor;
			existing_name = ce_line_name(existing);
			if (existing_name[0] != '\0') {
				matched = ics_name_equal(existing_name, created->name);
				if (matched != 0)
					last_same = cursor;
			}
		}

		cursor = cursor->next;
	}

	/* Links the new line at the chosen position and updates the line count. */
	if (last_same != NULL)
		ics_link_after(part, last_same, &created->node);
	else if (first_part != NULL)
		ics_link_before(part, first_part, &created->node);
	else
		ics_link_append(part, &created->node);
	part->ics->line_count++;
	if (line != NULL)
		*line = created;

	/* Succeeded: new content line is in place. */
	return 0;
}

/*
 * Replaces a content line's parameters and value in place.
 *
 * When parameters is NULL, keeps the line's existing parameters intact; when
 * parameters is "", removes all parameters.
 */
int
ce_line_replace(
	struct ce_line *line,
	const char *parameters,
	const char *value)
{
	struct ce_part *parent;
	const char *line_name;
	const char *params;
	char *prefix;
	char *new_raw;
	char *new_cache;
	size_t prefix_len;
	size_t params_len;
	size_t value_len;
	size_t new_raw_len;
	int keep_params;
	int ok;
	int error;

	/* Validates arguments, line identity and document wholeness. */
	if (line == NULL || line->node.parent == NULL || line->node.parent->ics == NULL)
		return EINVAL;
	parent = line->node.parent;
	if (parent->ics->whole == 0)
		return ENOTSUP;
	line_name = ce_line_name(line);
	if (line_name[0] == '\0')
		return EINVAL;
	ok = ics_valid_params(parameters);
	if (ok == 0)
		return EINVAL;
	ok = ics_valid_value(value);
	if (ok == 0)
		return EINVAL;

	/* Extracts the preserved prefix (with existing parameters when parameters is NULL). */
	keep_params = 0;
	if (parameters == NULL)
		keep_params = 1;
	error = ics_extract_prefix(line, keep_params, &prefix, &prefix_len);
	if (error != 0)
		return error;

	/* Formats the replacement line and caches its value before mutating line. */
	params = "";
	if (parameters != NULL)
		params = parameters;
	params_len = strlen(params);
	value_len = strlen(value);
	error = ics_format_folded(prefix,
				  prefix_len,
				  params,
				  params_len,
				  value,
				  value_len,
				  parent->ics->bare_lf,
				  &new_raw,
				  &new_raw_len);
	free(prefix);
	if (error != 0)
		return error;
	new_cache = NULL;
	if (value_len > 0U) {
		new_cache = malloc(value_len + 1U);
		if (new_cache == NULL) {
			free(new_raw);
			return ENOMEM;
		}

		memcpy(new_cache, value, value_len + 1U);
	}

	/* Commits the new buffers and releases the old ones. */
	if (line->owned_raw != 0)
		free((void *)line->raw);
	free(line->value_cache);
	line->raw = new_raw;
	line->raw_length = new_raw_len;
	line->owned_raw = 1;
	line->value_cache = new_cache;
	line->has_value = 0;
	if (value_len > 0U)
		line->has_value = 1;

	/* Succeeded: line updated in place. */
	return 0;
}

/*
 * Removes one content line from its component; does nothing when not whole.
 */
void
ce_line_remove(
	struct ce_line *line)
{
	struct ce_ics *ics;

	/* Ignores NULL lines and documents that are not whole. */
	if (line == NULL || line->node.parent == NULL || line->node.parent->ics == NULL)
		return;
	ics = line->node.parent->ics;
	if (ics->whole == 0)
		return;

	/* Unlinks, decrements the document line count and frees the line. */
	ics_unlink(&line->node);
	if (ics->line_count > 0U)
		ics->line_count--;
	ics_free_line(line);
}

/*
 * Creates a new empty BEGIN ... END component inside parent.
 *
 * Inserts immediately before before when non-NULL, or at the end of parent
 * when before is NULL.
 */
int
ce_part_new(
	struct ce_part *parent,
	const char *name,
	struct ce_part *before,
	struct ce_part **part)
{
	struct ce_part *created;
	char *begin_raw;
	char *end_raw;
	size_t name_len;
	size_t begin_len;
	size_t end_len;
	int ok;
	int error;

	/* Clears optional output and validates arguments and limits. */
	if (part != NULL)
		*part = NULL;
	if (parent == NULL || parent->ics == NULL)
		return EINVAL;
	if (parent->ics->whole == 0)
		return ENOTSUP;
	ok = ics_valid_name(name, 1);
	if (ok == 0)
		return EINVAL;
	if (before != NULL && before->node.parent != parent)
		return EINVAL;
	if (parent->depth >= CE_ICS_DEPTH)
		return EMSGSIZE;
	if (parent->ics->line_count + 2U > CE_ICS_LINES)
		return EMSGSIZE;

	/* Allocates the component and formats its BEGIN and END framing lines. */
	created = calloc(1U, sizeof(*created));
	if (created == NULL)
		return ENOMEM;
	created->node.kind = CE_NODE_PART;
	created->ics = parent->ics;
	created->depth = parent->depth + 1U;
	name_len = strlen(name);
	error = ics_copy_name_upper(created->name_inline, &created->name, name, name_len);
	if (error != 0) {
		ics_free_part(created);
		return error;
	}

	error = ics_format_folded("BEGIN",
				  5U,
				  "",
				  0U,
				  created->name,
				  name_len,
				  parent->ics->bare_lf,
				  &begin_raw,
				  &begin_len);
	if (error != 0) {
		ics_free_part(created);
		return error;
	}

	created->begin_raw = begin_raw;
	created->begin_raw_length = begin_len;
	created->owned_begin = 1;
	error = ics_format_folded("END",
				  3U,
				  "",
				  0U,
				  created->name,
				  name_len,
				  parent->ics->bare_lf,
				  &end_raw,
				  &end_len);
	if (error != 0) {
		ics_free_part(created);
		return error;
	}

	created->end_raw = end_raw;
	created->end_raw_length = end_len;
	created->owned_end = 1;

	/* Links the new component into parent and accounts for BEGIN and END. */
	if (before != NULL)
		ics_link_before(parent, &before->node, &created->node);
	else
		ics_link_append(parent, &created->node);
	parent->ics->line_count += 2U;
	if (part != NULL)
		*part = created;

	/* Succeeded: new component is linked into parent. */
	return 0;
}

/*
 * Deep-copies a component (from the same file or another) byte for byte into
 * the end of parent.
 */
int
ce_part_copy(
	struct ce_part *parent,
	const struct ce_part *from,
	struct ce_part **part)
{
	struct ce_part *cloned;
	unsigned sub_height;
	size_t sub_lines;
	int error;

	/* Clears optional output and validates both sides. */
	if (part != NULL)
		*part = NULL;
	if (parent == NULL || parent->ics == NULL || from == NULL || from->ics == NULL)
		return EINVAL;
	if (from->node.parent == NULL)
		return EINVAL;
	if (parent->ics->whole == 0 || from->ics->whole == 0)
		return ENOTSUP;

	/* Verifies nesting depth and line count ceilings before allocating. */
	ics_part_stats(from, &sub_height, &sub_lines);
	if (parent->depth + sub_height > CE_ICS_DEPTH)
		return EMSGSIZE;
	if (sub_lines > CE_ICS_LINES - parent->ics->line_count)
		return EMSGSIZE;

	/* Clones the entire subtree before linking so failure leaves parent intact. */
	error = ics_clone_part(parent->ics, parent->depth + 1U, from, &cloned);
	if (error != 0)
		return error;
	ics_link_append(parent, &cloned->node);
	parent->ics->line_count += sub_lines;
	if (part != NULL)
		*part = cloned;

	/* Succeeded: independent byte-identical copy appended to parent. */
	return 0;
}

/*
 * Removes a component and its subtree from its parent; does nothing when not
 * whole or when called on the virtual root.
 */
void
ce_part_remove(
	struct ce_part *part)
{
	struct ce_ics *ics;
	unsigned height;
	size_t removed_lines;

	/* Ignores NULL, the virtual root and documents that are not whole. */
	if (part == NULL || part->node.parent == NULL || part->ics == NULL)
		return;
	ics = part->ics;
	if (ics->whole == 0)
		return;

	/* Accounts for every removed line, unlinks and frees the subtree. */
	ics_part_stats(part, &height, &removed_lines);
	ics_unlink(&part->node);
	if (ics->line_count >= removed_lines)
		ics->line_count -= removed_lines;
	else
		ics->line_count = 0U;
	ics_free_part(part);
}

/*
 * Decodes an iCalendar TEXT value into a newly allocated UTF-8 string.
 *
 * Undoes \\, \,, \;, \n and \N escapes and replaces any ill-formed UTF-8
 * byte sequence with U+FFFD so the returned text is always valid UTF-8.
 */
int
ce_text_read(
	const char *value,
	char **text)
{
	const unsigned char *src;
	char *out;
	size_t in_at;
	size_t out_len;
	size_t consumed;
	unsigned char byte;
	char next_ch;
	char decoded;
	int valid;
	int pass;

	/* Clears output and validates required pointers. */
	if (text != NULL)
		*text = NULL;
	if (value == NULL || text == NULL)
		return EINVAL;

	/* Pass 0 computes exact UTF-8 output length; pass 1 writes decoded bytes. */
	src = (const unsigned char *)value;
	out = NULL;
	out_len = 0U;
	for (pass = 0; pass < 2; pass++) {
		if (pass == 1) {
			out = malloc(out_len + 1U);
			if (out == NULL)
				return ENOMEM;
		}

		in_at = 0U;
		out_len = 0U;
		while (src[in_at] != 0U) {
			byte = src[in_at];

			/* Handles the five RFC 5545 TEXT escape sequences. */
			if (byte == (unsigned char)'\\') {
				next_ch = (char)src[in_at + 1U];
				decoded = '\0';
				if (next_ch == '\\' || next_ch == ',' || next_ch == ';')
					decoded = next_ch;
				else if (next_ch == 'n' || next_ch == 'N')
					decoded = '\n';
				if (decoded != '\0') {
					if (out_len >= SIZE_MAX - 1U) {
						free(out);
						return EMSGSIZE;
					}

					if (out != NULL)
						out[out_len] = decoded;
					out_len++;
					in_at += 2U;
					continue;
				}
			}

			/* Passes plain ASCII bytes directly through. */
			if (byte < 0x80U) {
				if (out_len >= SIZE_MAX - 1U) {
					free(out);
					return EMSGSIZE;
				}

				if (out != NULL)
					out[out_len] = (char)byte;
				out_len++;
				in_at++;
				continue;
			}

			/* Validates multi-byte UTF-8 and replaces ill-formed subparts with U+FFFD. */
			valid = ics_utf8_step(src + in_at, &consumed);
			if (valid != 0) {
				if (consumed > SIZE_MAX - 1U - out_len) {
					free(out);
					return EMSGSIZE;
				}

				if (out != NULL)
					memcpy(out + out_len, src + in_at, consumed);
				out_len += consumed;
			} else {
				if (3U > SIZE_MAX - 1U - out_len) {
					free(out);
					return EMSGSIZE;
				}

				if (out != NULL) {
					out[out_len + 0U] = (char)0xef;
					out[out_len + 1U] = (char)0xbf;
					out[out_len + 2U] = (char)0xbd;
				}

				out_len += 3U;
			}

			in_at += consumed;
		}

		if (out != NULL)
			out[out_len] = '\0';
	}

	*text = out;

	/* Succeeded: caller owns the decoded UTF-8 string. */
	return 0;
}

/*
 * Encodes plain text into an escaped iCalendar TEXT property value.
 *
 * Escapes backslash, comma, semicolon and LF (\n); strips CR so CRLF
 * becomes \n and the output never contains raw line breaks.
 */
int
ce_text_write(
	const char *text,
	char **value)
{
	char *out;
	size_t in_at;
	size_t out_len;
	char ch;
	int pass;

	/* Clears output and validates required pointers. */
	if (value != NULL)
		*value = NULL;
	if (text == NULL || value == NULL)
		return EINVAL;

	/* Pass 0 measures escaped length; pass 1 writes the escaped value. */
	out = NULL;
	out_len = 0U;
	for (pass = 0; pass < 2; pass++) {
		if (pass == 1) {
			out = malloc(out_len + 1U);
			if (out == NULL)
				return ENOMEM;
		}

		out_len = 0U;
		for (in_at = 0U; text[in_at] != '\0'; in_at++) {
			ch = text[in_at];
			if (ch == '\r')
				continue;
			if (ch == '\n') {
				if (2U > SIZE_MAX - 1U - out_len) {
					free(out);
					return EMSGSIZE;
				}

				if (out != NULL) {
					out[out_len + 0U] = '\\';
					out[out_len + 1U] = 'n';
				}

				out_len += 2U;
				continue;
			}

			if (ch == '\\' || ch == ',' || ch == ';') {
				if (2U > SIZE_MAX - 1U - out_len) {
					free(out);
					return EMSGSIZE;
				}

				if (out != NULL) {
					out[out_len + 0U] = '\\';
					out[out_len + 1U] = ch;
				}

				out_len += 2U;
				continue;
			}

			if (out_len >= SIZE_MAX - 1U) {
				free(out);
				return EMSGSIZE;
			}

			if (out != NULL)
				out[out_len] = ch;
			out_len++;
		}

		if (out != NULL)
			out[out_len] = '\0';
	}

	*value = out;

	/* Succeeded: caller owns the escaped property value. */
	return 0;
}

/*
 * Splits value on separator outside double quotes one item at a time.
 *
 * Start with at == 0.  Sets *item and *length for the current item and
 * returns the next position to pass in, or sets *item to NULL and returns 0
 * after the last item (and on an empty string).
 */
size_t
ce_list_next(
	const char *value,
	size_t at,
	char separator,
	const char **item,
	size_t *length)
{
	size_t pos;
	int quoted;

	/* Clears outputs and validates required pointers. */
	if (item != NULL)
		*item = NULL;
	if (length != NULL)
		*length = 0U;
	if (value == NULL || item == NULL || length == NULL || separator == '\0')
		return 0U;

	/* Stops on an empty string at start or once the prior call reached NUL. */
	if (at == 0U) {
		if (value[0] == '\0')
			return 0U;
	} else {
		if (value[at - 1U] == '\0')
			return 0U;
	}

	/* Advances until separator outside double quotes or end of string. */
	pos = at;
	quoted = 0;
	while (value[pos] != '\0') {
		if (value[pos] == '"') {
			quoted = !quoted;
		} else if (quoted == 0 && value[pos] == separator) {
			break;
		}

		pos++;
	}

	/* Publishes the item slice and the cursor for the next call. */
	*item = value + at;
	*length = pos - at;
	return pos + 1U;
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

/* Reports whether name is a valid ASCII identifier for a property or part. */
static int
ics_valid_name(
	const char *name,
	int allow_framing)
{
	size_t index;
	char ch;
	int is_begin;
	int is_end;

	/* Rejects NULL and empty names. */
	if (name == NULL || name[0] == '\0')
		return 0;

	/* Permits only ASCII letters, digits, hyphens and underscores. */
	for (index = 0U; name[index] != '\0'; index++) {
		ch = name[index];
		if ((ch >= 'A' && ch <= 'Z') ||
		    (ch >= 'a' && ch <= 'z') ||
		    (ch >= '0' && ch <= '9') ||
		    ch == '-' ||
		    ch == '_')
			continue;
		return 0;
	}

	/* Blocks injecting raw BEGIN or END lines via property mutators. */
	if (allow_framing == 0) {
		is_begin = ics_name_equal("BEGIN", name);
		if (is_begin != 0)
			return 0;
		is_end = ics_name_equal("END", name);
		if (is_end != 0)
			return 0;
	}

	/* Name is syntactically valid. */
	return 1;
}

/* Reports whether parameters is NULL, empty, or a valid ";..." parameter string. */
static int
ics_valid_params(
	const char *parameters)
{
	size_t index;
	char ch;
	int quoted;

	/* NULL and empty string mean no parameters. */
	if (parameters == NULL || parameters[0] == '\0')
		return 1;
	if (parameters[0] != ';')
		return 0;

	/* Rejects CR, LF, unquoted colons and unclosed quotes. */
	quoted = 0;
	for (index = 0U; parameters[index] != '\0'; index++) {
		ch = parameters[index];
		if (ch == '\r' || ch == '\n')
			return 0;
		if (ch == '"') {
			quoted = !quoted;
		} else if (quoted == 0 && ch == ':') {
			return 0;
		}
	}

	if (quoted != 0)
		return 0;

	/* Parameter string is valid. */
	return 1;
}

/* Reports whether value is non-NULL and free of raw CR and LF bytes. */
static int
ics_valid_value(
	const char *value)
{
	const char *bad;

	/* Rejects NULL or unescaped line breaks. */
	if (value == NULL)
		return 0;
	bad = strchr(value, '\r');
	if (bad != NULL)
		return 0;
	bad = strchr(value, '\n');
	if (bad != NULL)
		return 0;

	/* Value is valid. */
	return 1;
}

/* Copies name in ASCII uppercase into inline_buf or a new heap buffer. */
static int
ics_copy_name_upper(
	char inline_buf[CE_NAME_INLINE],
	char **out,
	const char *name,
	size_t length)
{
	char *dest;
	size_t index;

	/* Uses inline storage when short to avoid extra allocations. */
	if (length < CE_NAME_INLINE) {
		dest = inline_buf;
	} else {
		dest = malloc(length + 1U);
		if (dest == NULL)
			return ENOMEM;
	}

	for (index = 0U; index < length; index++)
		dest[index] = ics_upper(name[index]);
	dest[length] = '\0';
	*out = dest;

	/* Succeeded: uppercase name copied. */
	return 0;
}

/* Formats prefix + params + ':' + value folded at 75 octets without splitting UTF-8. */
static int
ics_format_folded(
	const char *prefix,
	size_t prefix_len,
	const char *params,
	size_t params_len,
	const char *value,
	size_t value_len,
	int bare_lf,
	char **raw_out,
	size_t *raw_len_out)
{
	const char *eol;
	char *unfolded;
	char *folded;
	size_t total;
	size_t eol_len;
	size_t done;
	size_t room;
	size_t chunk;
	size_t out_len;
	unsigned char byte;
	int pass;

	/* Enforces CE_ICS_LINE_MAX on the unfolded content line before allocating. */
	if (prefix_len > CE_ICS_LINE_MAX || params_len > CE_ICS_LINE_MAX - prefix_len)
		return EMSGSIZE;
	total = prefix_len + params_len;
	if (1U > CE_ICS_LINE_MAX - total)
		return EMSGSIZE;
	total += 1U;
	if (value_len > CE_ICS_LINE_MAX - total)
		return EMSGSIZE;
	total += value_len;

	/* Assembles the contiguous unfolded line for clean UTF-8 boundary folding. */
	unfolded = malloc(total + 1U);
	if (unfolded == NULL)
		return ENOMEM;
	memcpy(unfolded, prefix, prefix_len);
	memcpy(unfolded + prefix_len, params, params_len);
	unfolded[prefix_len + params_len] = ':';
	memcpy(unfolded + prefix_len + params_len + 1U, value, value_len);
	unfolded[total] = '\0';

	/* Selects the file's line ending style for folds and the line's end. */
	eol = "\r\n";
	eol_len = 2U;
	if (bare_lf != 0) {
		eol = "\n";
		eol_len = 1U;
	}

	/* Pass 0 measures exact folded size; pass 1 writes the folded bytes. */
	folded = NULL;
	out_len = 0U;
	for (pass = 0; pass < 2; pass++) {
		if (pass == 1) {
			folded = malloc(out_len + 1U);
			if (folded == NULL) {
				free(unfolded);
				return ENOMEM;
			}
		}

		done = 0U;
		room = CE_FOLD_WIDTH;
		out_len = 0U;
		while (done < total) {
			chunk = total - done;
			if (chunk > room) {
				chunk = room;
				while (chunk > 0U) {
					byte = (unsigned char)unfolded[done + chunk];
					if ((byte & 0xc0U) != 0x80U)
						break;
					chunk--;
				}

				if (chunk == 0U)
					chunk = room;
			}

			if (folded != NULL)
				memcpy(folded + out_len, unfolded + done, chunk);
			out_len += chunk;
			done += chunk;
			if (done < total) {
				if (folded != NULL) {
					memcpy(folded + out_len, eol, eol_len);
					folded[out_len + eol_len] = ' ';
				}

				out_len += eol_len + 1U;
				room = CE_FOLD_WIDTH - 1U;
			}
		}

		if (folded != NULL) {
			memcpy(folded + out_len, eol, eol_len);
			folded[out_len + eol_len] = '\0';
		}

		out_len += eol_len;
	}

	/* Releases scratch unfolded line and publishes the folded bytes. */
	free(unfolded);
	*raw_out = folded;
	*raw_len_out = out_len;

	/* Succeeded: folded line is ready. */
	return 0;
}

/* Extracts the unfolded prefix of line before ':' (or before ';' if !keep_params). */
static int
ics_extract_prefix(
	const struct ce_line *line,
	int keep_params,
	char **prefix_out,
	size_t *len_out)
{
	char *buf;
	size_t pos;
	size_t length;
	size_t index;
	char ch;
	int quoted;
	int more;

	/* Measures the unfolded prefix length up to the stopping delimiter. */
	pos = 0U;
	length = 0U;
	quoted = 0;
	for (;;) {
		more = ics_next_byte(line->raw, line->raw_length, &pos, &ch);
		if (more == 0)
			break;
		if (ch == '"') {
			quoted = !quoted;
		} else if (quoted == 0 && ch == ':') {
			break;
		} else if (quoted == 0 && keep_params == 0 && ch == ';') {
			break;
		}

		length++;
	}

	/* Allocates and copies the unfolded prefix bytes. */
	buf = malloc(length + 1U);
	if (buf == NULL)
		return ENOMEM;
	pos = 0U;
	index = 0U;
	while (index < length) {
		more = ics_next_byte(line->raw, line->raw_length, &pos, &ch);
		if (more == 0)
			break;
		buf[index] = ch;
		index++;
	}

	buf[index] = '\0';
	*prefix_out = buf;
	*len_out = index;

	/* Succeeded: prefix extracted. */
	return 0;
}

/* Inserts node immediately before existing child before in parent's child list. */
static void
ics_link_before(
	struct ce_part *parent,
	struct ce_node *before,
	struct ce_node *node)
{
	/* Wires node between before->prev and before. */
	node->parent = parent;
	node->prev = before->prev;
	node->next = before;
	if (before->prev != NULL)
		before->prev->next = node;
	else
		parent->first_child = node;
	before->prev = node;
}

/* Inserts node immediately after existing child after in parent's child list. */
static void
ics_link_after(
	struct ce_part *parent,
	struct ce_node *after,
	struct ce_node *node)
{
	/* Wires node between after and after->next. */
	node->parent = parent;
	node->prev = after;
	node->next = after->next;
	if (after->next != NULL)
		after->next->prev = node;
	else
		parent->last_child = node;
	after->next = node;
}

/* Unlinks node from its parent's doubly-linked child list. */
static void
ics_unlink(
	struct ce_node *node)
{
	struct ce_part *parent;

	/* Updates neighboring links and parent endpoints. */
	parent = node->parent;
	if (node->prev != NULL)
		node->prev->next = node->next;
	else
		parent->first_child = node->next;
	if (node->next != NULL)
		node->next->prev = node->prev;
	else
		parent->last_child = node->prev;
	node->parent = NULL;
	node->prev = NULL;
	node->next = NULL;
}

/* Computes subtree height (at least 1) and total logical line count of part. */
static void
ics_part_stats(
	const struct ce_part *part,
	unsigned *height_out,
	size_t *lines_out)
{
	const struct ce_node *cursor;
	unsigned max_child;
	unsigned child_height;
	size_t total_lines;
	size_t child_lines;

	/* Counts the part's own BEGIN and END lines plus all descendants. */
	max_child = 0U;
	total_lines = 0U;
	if (part->begin_raw_length > 0U)
		total_lines++;
	if (part->end_raw_length > 0U)
		total_lines++;
	cursor = part->first_child;
	while (cursor != NULL) {
		if (cursor->kind == CE_NODE_PART) {
			ics_part_stats((const struct ce_part *)cursor, &child_height, &child_lines);
			if (child_height > max_child)
				max_child = child_height;
			total_lines += child_lines;
		} else {
			total_lines++;
		}

		cursor = cursor->next;
	}

	*height_out = max_child + 1U;
	*lines_out = total_lines;
}

/* Allocates an independent byte-identical copy of one content line node. */
static int
ics_clone_line(
	const struct ce_line *src,
	struct ce_line **out)
{
	struct ce_line *copy;
	const char *src_name;
	char *raw_copy;
	size_t name_len;
	int error;

	/* Allocates the line container and copies its exact raw bytes. */
	copy = calloc(1U, sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	copy->node.kind = CE_NODE_LINE;
	if (src->raw_length > 0U) {
		raw_copy = malloc(src->raw_length + 1U);
		if (raw_copy == NULL) {
			free(copy);
			return ENOMEM;
		}

		memcpy(raw_copy, src->raw, src->raw_length);
		raw_copy[src->raw_length] = '\0';
		copy->raw = raw_copy;
		copy->raw_length = src->raw_length;
		copy->owned_raw = 1;
	}

	/* Copies the uppercase name and value presence flag. */
	src_name = ce_line_name(src);
	name_len = strlen(src_name);
	if (name_len > 0U) {
		error = ics_copy_name_upper(copy->name_inline, &copy->name, src_name, name_len);
		if (error != 0) {
			ics_free_line(copy);
			return error;
		}
	}

	copy->has_value = src->has_value;
	*out = copy;

	/* Succeeded: cloned line owns its own byte buffer. */
	return 0;
}

/* Recursively clones a component subtree into independent owned memory. */
static int
ics_clone_part(
	struct ce_ics *target_ics,
	unsigned depth,
	const struct ce_part *src,
	struct ce_part **out)
{
	struct ce_part *copy;
	struct ce_part *child_part;
	struct ce_line *child_line;
	const struct ce_node *cursor;
	const char *src_name;
	char *raw_copy;
	size_t name_len;
	int error;

	/* Allocates the component container, name and framing lines. */
	copy = calloc(1U, sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	copy->node.kind = CE_NODE_PART;
	copy->ics = target_ics;
	copy->depth = depth;
	src_name = ce_part_name(src);
	name_len = strlen(src_name);
	if (name_len > 0U) {
		error = ics_copy_name_upper(copy->name_inline, &copy->name, src_name, name_len);
		if (error != 0) {
			ics_free_part(copy);
			return error;
		}
	}

	if (src->begin_raw_length > 0U) {
		raw_copy = malloc(src->begin_raw_length + 1U);
		if (raw_copy == NULL) {
			ics_free_part(copy);
			return ENOMEM;
		}

		memcpy(raw_copy, src->begin_raw, src->begin_raw_length);
		raw_copy[src->begin_raw_length] = '\0';
		copy->begin_raw = raw_copy;
		copy->begin_raw_length = src->begin_raw_length;
		copy->owned_begin = 1;
	}

	if (src->end_raw_length > 0U) {
		raw_copy = malloc(src->end_raw_length + 1U);
		if (raw_copy == NULL) {
			ics_free_part(copy);
			return ENOMEM;
		}

		memcpy(raw_copy, src->end_raw, src->end_raw_length);
		raw_copy[src->end_raw_length] = '\0';
		copy->end_raw = raw_copy;
		copy->end_raw_length = src->end_raw_length;
		copy->owned_end = 1;
	}

	/* Clones every child line and nested component in document order. */
	cursor = src->first_child;
	while (cursor != NULL) {
		if (cursor->kind == CE_NODE_PART) {
			error = ics_clone_part(target_ics,
					       depth + 1U,
					       (const struct ce_part *)cursor,
					       &child_part);
			if (error != 0) {
				ics_free_part(copy);
				return error;
			}

			ics_link_append(copy, &child_part->node);
		} else {
			error = ics_clone_line((const struct ce_line *)cursor, &child_line);
			if (error != 0) {
				ics_free_part(copy);
				return error;
			}

			ics_link_append(copy, &child_line->node);
		}

		cursor = cursor->next;
	}

	*out = copy;

	/* Succeeded: full component subtree cloned. */
	return 0;
}

/* Validates one multi-byte UTF-8 sequence and reports its maximal subpart length. */
static int
ics_utf8_step(
	const unsigned char *bytes,
	size_t *consumed)
{
	unsigned char b0;
	unsigned char b1;
	unsigned char b2;
	unsigned char b3;
	unsigned char lo;
	unsigned char hi;

	/* Inspects the lead byte according to RFC 3629 UTF-8 byte ranges. */
	b0 = bytes[0];
	if (b0 >= 0xc2U && b0 <= 0xdfU) {
		b1 = bytes[1];
		if ((b1 & 0xc0U) == 0x80U) {
			*consumed = 2U;
			return 1;
		}

		*consumed = 1U;
		return 0;
	}

	/* Three-byte sequences exclude overlong U+0000..U+07FF and UTF-16 surrogates. */
	if (b0 >= 0xe0U && b0 <= 0xefU) {
		lo = 0x80U;
		hi = 0xbfU;
		if (b0 == 0xe0U)
			lo = 0xa0U;
		else if (b0 == 0xedU)
			hi = 0x9fU;
		b1 = bytes[1];
		if (b1 < lo || b1 > hi) {
			*consumed = 1U;
			return 0;
		}

		b2 = bytes[2];
		if ((b2 & 0xc0U) == 0x80U) {
			*consumed = 3U;
			return 1;
		}

		*consumed = 2U;
		return 0;
	}

	/* Four-byte sequences exclude overlong encodings and code points above U+10FFFF. */
	if (b0 >= 0xf0U && b0 <= 0xf4U) {
		lo = 0x80U;
		hi = 0xbfU;
		if (b0 == 0xf0U)
			lo = 0x90U;
		else if (b0 == 0xf4U)
			hi = 0x8fU;
		b1 = bytes[1];
		if (b1 < lo || b1 > hi) {
			*consumed = 1U;
			return 0;
		}

		b2 = bytes[2];
		if ((b2 & 0xc0U) != 0x80U) {
			*consumed = 2U;
			return 0;
		}

		b3 = bytes[3];
		if ((b3 & 0xc0U) == 0x80U) {
			*consumed = 4U;
			return 1;
		}

		*consumed = 3U;
		return 0;
	}

	/* Stray continuation byte or out-of-range lead byte. */
	*consumed = 1U;
	return 0;
}
