/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Whether a response may be shown in a frame: the frame-ancestors directive
 * of its Content-Security-Policy headers and its X-Frame-Options headers,
 * checked against the origins of the documents that would embed it; the
 * sandboxing flags the sandbox directive of the Content-Security-Policy
 * headers sets on the document a response becomes; the policies the headers
 * give the document's window; its Cross-Origin-Opener-Policy; and whether a
 * response's Cross-Origin-Resource-Policy lets an origin show it.
 *
 * Nothing here touches a DOM or a VM: the headers, the response's URL and
 * the embedding origins go in, a verdict and the console's message come out.
 */

#include "page/page.h"
#include "bind/internal.h"
#include "net/net.h"

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* What the X-Frame-Options headers of a response say, as a set of values. */
struct policy_xfo {
	/* How many values the headers give (a repeated one counts again). */
	size_t count;
	/* The first value, lowercase text in the headers. */
	const char *first;
	size_t first_length;
	/* Whether some value is not the first one: the set has more than one element. */
	int different;
	int has_deny;
	int has_allowall;
	int has_sameorigin;
	/* The values as written, joined by a comma and a space. */
	struct wb_buffer joined;
};

static int policy_lower(int c);
static int policy_is_space(int c, int wide);
static int policy_equal(const char *text, size_t length, const char *literal);
static int policy_equal_text(const char *left, size_t left_length, const char *right, size_t right_length);
static void policy_trim(const char **start, const char **end, int wide);
static int policy_header_next(const char **cursor, const char *end, const char **name, size_t *name_length, const char **value, size_t *value_length);
static int policy_ancestors_match(const char *list, size_t list_length, const char *ancestors, size_t ancestors_length, const struct net_url *self, int *matches);
static int policy_check_csp(const char *headers, size_t headers_length, const char *ancestors, size_t ancestors_length, const struct net_url *self, const struct wb_buffer *origin, int *verdict, int *has_ancestors, struct wb_buffer *message);
static int policy_xfo_scan(const char *headers, size_t headers_length, struct policy_xfo *scan);
static int policy_check_xfo(const char *headers, size_t headers_length, const char *ancestors, size_t ancestors_length, const struct wb_buffer *origin, int *verdict, struct wb_buffer *message);
static int policy_dictionary_flag(const char *at, const char *end, const char *name, int *flag);
static int policy_sf_key(const char **at, const char *end, const char **key, size_t *length);
static int policy_sf_bare(const char **at, const char *end, int *boolean);
static int policy_sf_parameters(const char **at, const char *end);
static int policy_sf_inner(const char **at, const char *end);

/*
 * Checks whether a response may be shown in a frame of the given embedders.
 *
 * headers is the response's header lines (one "Name: value" and LF each),
 * url its final URL, and ancestors the origins of the documents that embed
 * the frame, nearest first, each ended by LF.  verdict tells whether the
 * response is allowed and, if not, which header stopped it; message then
 * holds the text for the embedding window's console.  Returns 0, or ENOMEM.
 */
int
page_frame_policy_check(
	const char *headers,
	size_t headers_length,
	const char *url,
	size_t url_length,
	const char *ancestors,
	size_t ancestors_length,
	int *verdict,
	struct wb_buffer *message)
{
	struct net_url self;
	struct wb_buffer origin;
	int has_ancestors;
	int error;

	/* A response with no header, or with nothing embedding it, has nothing to check. */
	*verdict = PAGE_FRAME_ALLOWED;
	if (headers_length == 0 || ancestors_length == 0)
		return 0;

	/* The response's own origin is what the policy is about; a URL that does not parse is left alone. */
	memset(&self, 0, sizeof(self));
	error = net_url_parse(url, url_length, NULL, &self);
	if (error != 0) {
		net_url_release(&self);
		if (error == ENOMEM)
			return ENOMEM;
		return 0;
	}
	wb_buffer_init(&origin);
	error = net_url_component(&self, NET_URL_ORIGIN, &origin);
	if (error != 0)
		goto release_self;

	/* The Content-Security-Policy headers come first, as the navigation's checks run in that order. */
	has_ancestors = 0;
	error = policy_check_csp(headers, headers_length, ancestors, ancestors_length, &self, &origin, verdict, &has_ancestors, message);
	if (error != 0)
		goto release_self;
	if (*verdict != PAGE_FRAME_ALLOWED)
		goto release_self;

	/* A policy that has frame-ancestors makes X-Frame-Options ignored. */
	if (has_ancestors)
		goto release_self;
	error = policy_check_xfo(headers, headers_length, ancestors, ancestors_length, &origin, verdict, message);

release_self:
	net_url_release(&self);
	wb_buffer_release(&origin);
	if (error != 0)
		return error;

	/* Succeeded: verdict says whether the frame may show the response. */
	return 0;
}

/* Gives the ASCII lowercase of a byte. */
static int
policy_lower(
	int c)
{
	if (c >= 'A' && c <= 'Z')
		return c + ('a' - 'A');
	return c;
}

/* Tells whether a byte is white space: with wide, the ASCII white space of a policy, else a space or a tab. */
static int
policy_is_space(
	int c,
	int wide)
{
	if (c == ' ' || c == '\t')
		return 1;
	if (wide && (c == '\n' || c == '\f' || c == '\r'))
		return 1;
	return 0;
}

/* Tells whether a text equals a lowercase literal, whatever its case. */
static int
policy_equal(
	const char *text,
	size_t length,
	const char *literal)
{
	size_t index;

	/* The lengths must agree before a byte is compared. */
	if (strlen(literal) != length)
		return 0;
	for (index = 0; index < length; index++) {
		if (policy_lower((unsigned char)text[index]) != (unsigned char)literal[index])
			return 0;
	}

	/* Succeeded: every byte agreed. */
	return 1;
}

/* Tells whether two texts are equal, whatever their case. */
static int
policy_equal_text(
	const char *left,
	size_t left_length,
	const char *right,
	size_t right_length)
{
	size_t index;

	/* The lengths must agree before a byte is compared. */
	if (left_length != right_length)
		return 0;
	for (index = 0; index < left_length; index++) {
		if (policy_lower((unsigned char)left[index]) != policy_lower((unsigned char)right[index]))
			return 0;
	}

	/* Succeeded: every byte agreed. */
	return 1;
}

/* Narrows a text to what is between its white space. */
static void
policy_trim(
	const char **start,
	const char **end,
	int wide)
{
	/* The white space at the front. */
	while (*start < *end && policy_is_space((unsigned char)**start, wide))
		(*start)++;

	/* The white space at the back. */
	while (*end > *start && policy_is_space((unsigned char)(*end)[-1], wide))
		(*end)--;
}

/* Reads the next header line that has a colon: its name and its value, trimmed (0 at the end of the headers). */
static int
policy_header_next(
	const char **cursor,
	const char *end,
	const char **name,
	size_t *name_length,
	const char **value,
	size_t *value_length)
{
	const char *line;
	const char *stop;
	const char *colon;
	const char *value_start;
	const char *value_end;

	/* Goes line by line until one has a name and a value. */
	while (*cursor < end) {
		line = *cursor;
		stop = memchr(line, '\n', (size_t)(end - line));
		if (stop == NULL) {
			stop = end;
			*cursor = end;
		} else {
			*cursor = stop + 1;
		}

		/* A line with no colon is no header. */
		colon = memchr(line, ':', (size_t)(stop - line));
		if (colon == NULL)
			continue;
		value_start = colon + 1;
		value_end = stop;
		policy_trim(&value_start, &value_end, 1);
		*name = line;
		*name_length = (size_t)(colon - line);
		*value = value_start;
		*value_length = (size_t)(value_end - value_start);
		return 1;
	}

	/* Succeeded: no header is left. */
	return 0;
}

/* Tells whether a source list covers every embedding origin; matches is 0 for the first that it does not. */
static int
policy_ancestors_match(
	const char *list,
	size_t list_length,
	const char *ancestors,
	size_t ancestors_length,
	const struct net_url *self,
	int *matches)
{
	struct net_url url;
	const char *cursor;
	const char *end;
	const char *line;
	const char *stop;
	int covered;
	int error;

	/* Goes through the embedders, the nearest first. */
	*matches = 1;
	cursor = ancestors;
	end = ancestors + ancestors_length;
	while (cursor < end) {
		line = cursor;
		stop = memchr(line, '\n', (size_t)(end - line));
		if (stop == NULL) {
			stop = end;
			cursor = end;
		} else {
			cursor = stop + 1;
		}
		if (stop == line)
			continue;

		/* An origin that is no URL ("null") is opaque, and no source expression covers it. */
		memset(&url, 0, sizeof(url));
		error = net_url_parse(line, (size_t)(stop - line), NULL, &url);
		if (error != 0) {
			net_url_release(&url);
			if (error == ENOMEM)
				return ENOMEM;
			*matches = 0;
			return 0;
		}
		covered = bind_csp_list_matches(list, list_length, &url, self, 0);
		net_url_release(&url);
		if (!covered) {
			*matches = 0;
			return 0;
		}
	}

	/* Succeeded: every embedder is covered. */
	return 0;
}

/* Checks the frame-ancestors of the Content-Security-Policy headers; has_ancestors tells whether any policy had one. */
static int
policy_check_csp(
	const char *headers,
	size_t headers_length,
	const char *ancestors,
	size_t ancestors_length,
	const struct net_url *self,
	const struct wb_buffer *origin,
	int *verdict,
	int *has_ancestors,
	struct wb_buffer *message)
{
	const char *cursor;
	const char *end;
	const char *name;
	const char *value;
	const char *policy;
	const char *policy_end;
	const char *directive;
	const char *directive_end;
	const char *name_end;
	const char *source;
	size_t name_length;
	size_t value_length;
	int matches;
	int error;

	/* Goes header by header; only an enforced policy counts, never a report-only one. */
	cursor = headers;
	end = headers + headers_length;
	while (policy_header_next(&cursor, end, &name, &name_length, &value, &value_length)) {
		if (!policy_equal(name, name_length, "content-security-policy"))
			continue;

		/* A header holds policies split by commas. */
		policy = value;
		while (policy <= value + value_length) {
			policy_end = memchr(policy, ',', (size_t)(value + value_length - policy));
			if (policy_end == NULL)
				policy_end = value + value_length;

			/* A policy holds directives split by semicolons; only the first frame-ancestors counts. */
			directive = policy;
			while (directive <= policy_end) {
				directive_end = memchr(directive, ';', (size_t)(policy_end - directive));
				if (directive_end == NULL)
					directive_end = policy_end;
				name = directive;
				name_end = directive_end;
				policy_trim(&name, &name_end, 1);

				/* The directive's name runs to the first white space. */
				source = name;
				while (source < name_end && !policy_is_space((unsigned char)*source, 1))
					source++;
				if (policy_equal(name, (size_t)(source - name), "frame-ancestors")) {
					*has_ancestors = 1;
					error = policy_ancestors_match(source, (size_t)(name_end - source), ancestors, ancestors_length, self, &matches);
					if (error != 0)
						return error;
					if (!matches) {
						*verdict = PAGE_FRAME_BLOCKED_CSP;
						error = wb_buffer_append_string(message, "Framing '");
						if (error == 0)
							error = wb_buffer_append(message, origin->data, origin->length);
						if (error == 0)
							error = wb_buffer_append_string(message, "/' violates the following Content Security Policy directive: \"");
						if (error == 0)
							error = wb_buffer_append(message, name, (size_t)(name_end - name));
						if (error == 0)
							error = wb_buffer_append_string(message, "\". The request has been blocked.");
						return error;
					}
					break;
				}
				directive = directive_end + 1;
			}
			policy = policy_end + 1;
		}
	}

	/* Succeeded: no policy stopped the frame. */
	return 0;
}

/*
 * Gives the sandboxing flags (BIND_SANDBOX_*) the Content-Security-Policy headers of a document's response set: the
 * flags of the first sandbox directive of each policy, joined (a flag any policy sets is set).  A report-only policy,
 * and one a meta element gives, sets none.  headers is the response's header lines (one "Name: value" and LF each).
 */
unsigned
page_policy_sandbox(
	const char *headers,
	size_t headers_length)
{
	const char *cursor;
	const char *end;
	const char *name;
	const char *value;
	const char *policy;
	const char *policy_end;
	const char *directive;
	const char *directive_end;
	const char *name_end;
	const char *tokens;
	size_t name_length;
	size_t value_length;
	unsigned flags;

	/* A response with no header sets none. */
	flags = 0;
	if (headers == NULL || headers_length == 0)
		return 0;

	/* Goes header by header; only an enforced policy counts. */
	cursor = headers;
	end = headers + headers_length;
	while (policy_header_next(&cursor, end, &name, &name_length, &value, &value_length)) {
		if (!policy_equal(name, name_length, "content-security-policy"))
			continue;

		/* A header holds policies split by commas. */
		policy = value;
		while (policy <= value + value_length) {
			policy_end = memchr(policy, ',', (size_t)(value + value_length - policy));
			if (policy_end == NULL)
				policy_end = value + value_length;

			/* A policy holds directives split by semicolons; only its first sandbox counts. */
			directive = policy;
			while (directive <= policy_end) {
				directive_end = memchr(directive, ';', (size_t)(policy_end - directive));
				if (directive_end == NULL)
					directive_end = policy_end;
				name = directive;
				name_end = directive_end;
				policy_trim(&name, &name_end, 1);

				/* The directive's name runs to the first white space; its tokens follow. */
				tokens = name;
				while (tokens < name_end && !policy_is_space((unsigned char)*tokens, 1))
					tokens++;
				if (policy_equal(name, (size_t)(tokens - name), "sandbox")) {
					flags |= bind_sandbox_tokens_flags(tokens, (size_t)(name_end - tokens));
					break;
				}
				directive = directive_end + 1;
			}
			policy = policy_end + 1;
		}
	}

	/* Succeeded: the flags every policy sets. */
	return flags;
}

/*
 * Gives the Cross-Origin-Opener-Policy a document's response headers give it.
 * Only a response from a secure context has one, and only from a single header
 * line whose value up to its first semicolon is one of the three words as they
 * are written; anything else is none.
 */
enum page_opener_policy
page_policy_opener(
	const char *headers,
	size_t headers_length,
	int secure)
{
	static const struct {
		const char *word;
		enum page_opener_policy policy;
	} words[] = {
		{ "same-origin", PAGE_OPENER_SAME_ORIGIN },
		{ "same-origin-allow-popups", PAGE_OPENER_SAME_ORIGIN_ALLOW_POPUPS },
		{ "noopener-allow-popups", PAGE_OPENER_NOOPENER_ALLOW_POPUPS }
	};
	const char *cursor;
	const char *end;
	const char *name;
	const char *value;
	const char *kept;
	const char *parameters;
	size_t name_length;
	size_t value_length;
	size_t kept_length;
	size_t word_length;
	size_t count;
	size_t index;
	int same;
	int differ;

	/* A response that is not from a secure context, or has no header, sets none. */
	if (!secure || headers == NULL || headers_length == 0)
		return PAGE_OPENER_NONE;

	/* The header's lines are counted, and the value of the last is kept. */
	count = 0;
	kept = NULL;
	kept_length = 0;
	cursor = headers;
	end = headers + headers_length;
	while (policy_header_next(&cursor, end, &name, &name_length, &value, &value_length)) {
		same = policy_equal(name, name_length, "cross-origin-opener-policy");
		if (!same)
			continue;
		kept = value;
		kept_length = value_length;
		count++;
	}

	/* No header, and a repeated one, give none. */
	if (count != 1)
		return PAGE_OPENER_NONE;

	/* Parameters after the first semicolon are left off. */
	parameters = memchr(kept, ';', kept_length);
	if (parameters != NULL)
		kept_length = (size_t)(parameters - kept);

	/* The value is one of the words, with its case. */
	for (index = 0; index < sizeof(words) / sizeof(words[0]); index++) {
		word_length = strlen(words[index].word);
		if (word_length != kept_length)
			continue;
		differ = memcmp(kept, words[index].word, word_length);
		if (differ == 0)
			return words[index].policy;
	}

	/* Succeeded: an unknown value, unsafe-none among them, is none. */
	return PAGE_OPENER_NONE;
}

/*
 * Tells whether a response's header lines give it a Content-Disposition of
 * attachment (RFC 6266): a file to save rather than a document to show.
 */
int
page_policy_attachment(
	const char *headers,
	size_t headers_length)
{
	const char *cursor;
	const char *end;
	const char *name;
	const char *value;
	const char *type;
	const char *type_end;
	const char *parameters;
	size_t name_length;
	size_t value_length;
	int found;
	int same;

	/* A response with no header is a document. */
	if (headers == NULL || headers_length == 0)
		return 0;

	/* Goes header by header. */
	cursor = headers;
	end = headers + headers_length;
	for (;;) {
		found = policy_header_next(&cursor, end, &name, &name_length, &value, &value_length);
		if (!found)
			break;
		same = policy_equal(name, name_length, "content-disposition");
		if (!same)
			continue;

		/* The disposition is the value's first part, before its parameters. */
		type = value;
		type_end = value + value_length;
		parameters = memchr(type, ';', value_length);
		if (parameters != NULL)
			type_end = parameters;
		policy_trim(&type, &type_end, 0);
		same = policy_equal(type, (size_t)(type_end - type), "attachment");
		if (same)
			return 1;
	}

	/* No header made it a file to save. */
	return 0;
}

/*
 * Tells whether a response's header lines forbid telling its type from its bytes: the first
 * X-Content-Type-Options header whose value, up to its first comma, is nosniff.
 */
int
page_policy_nosniff(
	const char *headers,
	size_t headers_length)
{
	const char *cursor;
	const char *end;
	const char *name;
	const char *value;
	const char *token;
	const char *token_end;
	const char *comma;
	size_t name_length;
	size_t value_length;
	int found;
	int same;

	/* A response with no header forbids nothing. */
	if (headers == NULL || headers_length == 0)
		return 0;

	/* Goes header by header to the first one that says anything. */
	cursor = headers;
	end = headers + headers_length;
	for (;;) {
		found = policy_header_next(&cursor, end, &name, &name_length, &value, &value_length);
		if (!found)
			break;
		same = policy_equal(name, name_length, "x-content-type-options");
		if (!same)
			continue;

		/* The value's first part, before a comma, is the one that counts. */
		token = value;
		token_end = value + value_length;
		comma = memchr(token, ',', value_length);
		if (comma != NULL)
			token_end = comma;
		policy_trim(&token, &token_end, 0);
		same = policy_equal(token, (size_t)(token_end - token), "nosniff");

		/* Succeeded: the first such header alone decides. */
		return same;
	}

	/* No header forbade it. */
	return 0;
}

/*
 * Tells whether a response's Document-Policy headers ask for the document to
 * load at its top: the headers' values are one Structured Fields dictionary
 * (RFC 8941), whose force-load-at-top member is true.  A value that does not
 * parse as one is as none.
 */
int
page_policy_load_at_top(
	const char *headers,
	size_t headers_length)
{
	const char *cursor;
	const char *end;
	const char *name;
	const char *value;
	struct wb_buffer joined;
	size_t name_length;
	size_t value_length;
	int found;
	int same;
	int parsed;
	int flag;
	int error;

	/* A response with no header asks for nothing. */
	if (headers == NULL || headers_length == 0)
		return 0;

	/* The values of every Document-Policy header, joined. */
	wb_buffer_init(&joined);
	error = 0;
	cursor = headers;
	end = headers + headers_length;
	while (error == 0) {
		found = policy_header_next(&cursor, end, &name, &name_length, &value, &value_length);
		if (!found)
			break;
		same = policy_equal(name, name_length, "document-policy");
		if (!same)
			continue;
		if (joined.length != 0)
			error = wb_buffer_append_string(&joined, ", ");
		if (error == 0)
			error = wb_buffer_append(&joined, value, value_length);
	}

	/* The member of the dictionary they make. */
	flag = 0;
	if (error == 0 && joined.length != 0) {
		parsed = policy_dictionary_flag((const char *)joined.data, (const char *)joined.data + joined.length, "force-load-at-top", &flag);
		if (!parsed)
			flag = 0;
	}
	wb_buffer_release(&joined);

	/* Succeeded: what the headers ask. */
	return flag;
}

/*
 * Tells whether a response that forbids sniffing its type (X-Content-Type-Options: nosniff) is refused to a classic
 * script or a style sheet: one whose declared type is not a JavaScript one, or not CSS, or is none that can be read.
 * A request of another kind (a NET_FETCH_*) is never refused.  type is the whole Content-Type (type_length 0 when
 * there is none) and headers the response's header lines.  Returns 1 for a refused response, else 0.
 */
int
page_nosniff_refuses(
	int kind,
	const char *type,
	size_t type_length,
	const char *headers,
	size_t headers_length)
{
	size_t start;
	size_t end;
	int nosniff;
	int same;
	int error;

	/* Only a classic script and a style sheet are judged. */
	if (kind != NET_FETCH_SCRIPT && kind != NET_FETCH_STYLE)
		return 0;

	/* A response that allows sniffing is not refused here. */
	nosniff = page_policy_nosniff(headers, headers_length);
	if (!nosniff)
		return 0;

	/* A type that cannot be read is neither a JavaScript one nor CSS: the response is refused. */
	error = page_mime_essence(type, type_length, &start, &end);
	if (error != 0)
		return 1;

	/* A style sheet has to be CSS, and a script one of the JavaScript types. */
	if (kind == NET_FETCH_STYLE)
		same = policy_equal(type + start, end - start, "text/css");
	else
		same = page_script_mime_javascript(type + start, end - start);
	if (same)
		return 0;

	/* Succeeded: the type is another one. */
	return 1;
}

/*
 * Judges a response as page_nosniff_refuses does, and says on a window's console why one is refused.  url is the one
 * the message names; a NULL window says nothing.  Returns 1 for a refused response, else 0.
 */
int
page_nosniff_judge(
	struct bind_window *window,
	int kind,
	const char *url,
	const char *type,
	size_t type_length,
	const char *headers,
	size_t headers_length)
{
	static const char script_line[] = "Refused to execute script from '%s' because its MIME type ('%.*s') is not executable, and strict MIME type checking is enabled.";
	static const char style_line[] = "Refused to apply style from '%s' because its MIME type ('%.*s') is not a supported stylesheet MIME type, and strict MIME checking is enabled.";
	struct wb_buffer line;
	const char *format;
	const char *declared;
	int refused;
	int error;

	/* Judges. */
	refused = page_nosniff_refuses(kind, type, type_length, headers, headers_length);
	if (!refused || window == NULL)
		return refused;

	/* The message of the kind, with the type as it was declared. */
	format = script_line;
	if (kind == NET_FETCH_STYLE)
		format = style_line;
	declared = "";
	if (type_length != 0)
		declared = type;

	/* The console's line; one there is no memory for is left out. */
	wb_buffer_init(&line);
	error = wb_buffer_printf(&line, format, url, (int)type_length, declared);
	if (error == 0)
		bind_console(window, BIND_CONSOLE_ERROR, wb_buffer_string(&line));
	wb_buffer_release(&line);

	/* Succeeded: the response is refused. */
	return 1;
}

/*
 * Gives a document's window the Content-Security-Policies its response's headers carry, the referrer policy its
 * Referrer-Policy headers give (the last known token of all of them), what its Permissions-Policy headers declare,
 * whether they forbid sniffing its type, and the declarative refresh of its first Refresh header.
 *
 * Every Content-Security-Policy header is enforced and every Content-Security-Policy-Report-Only header only reports;
 * self is the response's URL, which 'self' stands for.  It is called before the document's first script runs.
 * headers is the response's header lines (one "Name: value" and LF each).  status is the response's status code,
 * which the window keeps for its violations when self is an HTTP or HTTPS URL.  Returns 0, or ENOMEM.
 */
int
page_policy_install(
	struct bind_window *window,
	int status,
	const char *headers,
	size_t headers_length,
	const char *self)
{
	const char *cursor;
	const char *end;
	const char *name;
	const char *value;
	size_t name_length;
	size_t value_length;
	int report_only;
	struct wb_buffer declared;
	int referrer;
	int refreshed;
	int found;
	int64_t modified;
	int dated;
	int error;

	/* The status code of an HTTP response (another scheme's answer has none, though the loader may say 200). */
	if (self == NULL || (strncmp(self, "http:", 5) != 0 && strncmp(self, "https:", 6) != 0) || status < 0 || status > 65535)
		status = 0;
	bind_window_set_response_status(window, status);

	/* A response with no header has no policy. */
	if (headers == NULL || headers_length == 0)
		return 0;

	/* Whether the parser may be chosen by the bytes. */
	window->nosniff = page_policy_nosniff(headers, headers_length);

	/* Whether the document loads at its top. */
	bind_window_set_load_at_top(window, page_policy_load_at_top(headers, headers_length));

	/* Goes header by header. */
	referrer = 0;
	refreshed = 0;
	wb_buffer_init(&declared);
	error = 0;
	cursor = headers;
	end = headers + headers_length;
	while (error == 0 && policy_header_next(&cursor, end, &name, &name_length, &value, &value_length)) {
		if (policy_equal(name, name_length, "referrer-policy")) {
			found = net_referrer_policy_parse(value, value_length, NET_REFERRER_PARSE_LIST);
			if (found != 0)
				referrer = found;
			continue;
		}

		/* Of the Refresh headers only the first one is read. */
		if (policy_equal(name, name_length, "refresh")) {
			if (!refreshed) {
				refreshed = 1;
				error = bind_refresh(window, value, value_length);
			}
			continue;
		}
		if (policy_equal(name, name_length, "permissions-policy")) {
			/* The headers' values are one dictionary. */
			if (declared.length != 0)
				error = wb_buffer_append_string(&declared, ", ");
			if (error == 0)
				error = wb_buffer_append(&declared, value, value_length);
			continue;
		}
		if (policy_equal(name, name_length, "last-modified")) {
			/* A date of another form leaves the document without one. */
			dated = page_http_date(value, value_length, &modified);
			if (dated)
				bind_document_set_last_modified(window, modified);
			continue;
		}
		report_only = 0;
		if (policy_equal(name, name_length, "content-security-policy-report-only"))
			report_only = 1;
		else if (!policy_equal(name, name_length, "content-security-policy"))
			continue;

		/* The window takes the policies of the value. */
		error = bind_csp_add(window, value, value_length, report_only, 0, self);
	}

	/* What the document declares of its features. */
	if (error == 0 && declared.length != 0)
		error = bind_window_declare_policy(window, wb_buffer_string(&declared), declared.length);
	wb_buffer_release(&declared);
	if (error != 0)
		return error;

	/* The referrer policy the headers gave. */
	if (referrer != 0)
		bind_window_set_referrer_policy(window, referrer);

	/* Succeeded: the window is under the policies of its response. */
	return 0;
}

/*
 * Gives a worker's window what the headers of its script's response say of it:
 * the Content-Security-Policies and the referrer policy.  A response's other
 * headers belong to documents and are not read.  self is the response's URL.
 * Returns 0, or ENOMEM.
 */
int
page_policy_install_worker(
	struct bind_window *window,
	const char *headers,
	size_t headers_length,
	const char *self)
{
	const char *cursor;
	const char *end;
	const char *name;
	const char *value;
	size_t name_length;
	size_t value_length;
	int report_only;
	int referrer;
	int found;
	int same;
	int more;
	int error;

	/* Goes header by header; the last referrer policy that names one wins. */
	referrer = 0;
	cursor = headers;
	end = headers + headers_length;
	for (;;) {
		more = policy_header_next(&cursor, end, &name, &name_length, &value, &value_length);
		if (!more)
			break;

		/* The referrer policy. */
		same = policy_equal(name, name_length, "referrer-policy");
		if (same) {
			found = net_referrer_policy_parse(value, value_length, NET_REFERRER_PARSE_LIST);
			if (found != 0)
				referrer = found;
			continue;
		}

		/* A policy that reports only, or one that is enforced; other headers are passed over. */
		report_only = policy_equal(name, name_length, "content-security-policy-report-only");
		same = policy_equal(name, name_length, "content-security-policy");
		if (!report_only && !same)
			continue;

		/* The window takes the policies of the value. */
		error = bind_csp_add(window, value, value_length, report_only, 0, self);
		if (error != 0)
			return error;
	}

	/* The referrer policy the headers gave. */
	if (referrer != 0)
		bind_window_set_referrer_policy(window, referrer);

	/* Succeeded: the worker's window is under the policies of its response. */
	return 0;
}

/*
 * Gives a scan of a document the Content-Security-Policies its response's headers enforce, before the page that will
 * check them is made, and what 'self' stands for in a <meta> one.
 *
 * url is the response's URL and headers its header lines.  'self' is decided as the document's own policies decide
 * it (a sandbox does not change it).  Returns 0, or ENOMEM.
 */
int
page_scan_policy(
	struct page_scan *scan,
	const char *headers,
	size_t headers_length,
	const char *url)
{
	struct bind_origin origin;
	struct net_url parsed;
	const char *cursor;
	const char *end;
	const char *name;
	const char *value;
	const char *self;
	size_t name_length;
	size_t value_length;
	int same;
	int error;

	/* 'self' of a meta policy: the origin of the response's URL, or the URL of a local file. */
	memset(&parsed, 0, sizeof(parsed));
	self = NULL;
	error = net_url_parse(url, strlen(url), NULL, &parsed);
	if (error == 0)
		error = bind_origin_of_url(&parsed, &origin);
	net_url_release(&parsed);
	if (error == ENOMEM)
		return ENOMEM;
	if (error == 0) {
		if (origin.kind == BIND_ORIGIN_TUPLE)
			self = origin.text;
		else if (origin.kind == BIND_ORIGIN_FILE)
			self = url;
	}
	if (self != NULL) {
		scan->csp_self = strdup(self);
		if (scan->csp_self == NULL)
			return ENOMEM;
	}

	/* Every header that enforces. */
	if (headers == NULL || headers_length == 0)
		return 0;
	cursor = headers;
	end = headers + headers_length;
	while (policy_header_next(&cursor, end, &name, &name_length, &value, &value_length)) {
		same = policy_equal(name, name_length, "content-security-policy");
		if (!same)
			continue;
		error = bind_csp_set_add(&scan->csp, value, value_length, 0, url);
		if (error != 0)
			return error;
	}

	/* Succeeded: the scan is under the response's policies. */
	return 0;
}

/* Reads the values of every X-Frame-Options header into a set. */
static int
policy_xfo_scan(
	const char *headers,
	size_t headers_length,
	struct policy_xfo *scan)
{
	const char *cursor;
	const char *end;
	const char *name;
	const char *value;
	const char *piece;
	const char *comma;
	const char *token;
	const char *token_end;
	const char *value_end;
	size_t name_length;
	size_t value_length;
	size_t token_length;
	int error;

	/* Starts with the empty set. */
	memset(scan, 0, sizeof(*scan));
	wb_buffer_init(&scan->joined);

	/* Goes header by header. */
	cursor = headers;
	end = headers + headers_length;
	while (policy_header_next(&cursor, end, &name, &name_length, &value, &value_length)) {
		if (!policy_equal(name, name_length, "x-frame-options"))
			continue;

		/* A header holds values split by commas, each without the space around it. */
		piece = value;
		value_end = value + value_length;
		while (piece <= value_end) {
			comma = memchr(piece, ',', (size_t)(value_end - piece));
			if (comma == NULL)
				comma = value_end;
			token = piece;
			token_end = comma;
			policy_trim(&token, &token_end, 0);
			token_length = (size_t)(token_end - token);

			/* The first value is the one a single-valued header means. */
			if (scan->count == 0) {
				scan->first = token;
				scan->first_length = token_length;
			} else {
				error = wb_buffer_append_string(&scan->joined, ", ");
				if (error != 0)
					return error;
				if (!policy_equal_text(scan->first, scan->first_length, token, token_length))
					scan->different = 1;
			}
			error = wb_buffer_append(&scan->joined, token, token_length);
			if (error != 0)
				return error;
			scan->count++;

			/* The keywords that make a mix of values a conflict. */
			if (policy_equal(token, token_length, "deny"))
				scan->has_deny = 1;
			if (policy_equal(token, token_length, "allowall"))
				scan->has_allowall = 1;
			if (policy_equal(token, token_length, "sameorigin"))
				scan->has_sameorigin = 1;
			piece = comma + 1;
		}
	}

	/* Succeeded: scan holds the set. */
	return 0;
}

/* Checks the X-Frame-Options headers against the embedding origins. */
static int
policy_check_xfo(
	const char *headers,
	size_t headers_length,
	const char *ancestors,
	size_t ancestors_length,
	const struct wb_buffer *origin,
	int *verdict,
	struct wb_buffer *message)
{
	struct policy_xfo scan;
	const char *cursor;
	const char *end;
	const char *line;
	const char *stop;
	const char *keyword;
	int blocked;
	int error;

	/* Reads the headers' values. */
	error = policy_xfo_scan(headers, headers_length, &scan);
	if (error != 0)
		goto release_scan;

	/* No header, or none that says anything, allows the frame. */
	blocked = 0;
	keyword = NULL;
	if (scan.count == 0)
		goto release_scan;

	/* Several different values: the frame is stopped when one of them is a keyword the browser knows. */
	if (scan.different) {
		if (scan.has_deny || scan.has_allowall || scan.has_sameorigin) {
			error = wb_buffer_append_string(message, "Refused to display '");
			if (error == 0)
				error = wb_buffer_append(message, origin->data, origin->length);
			if (error == 0)
				error = wb_buffer_append_string(message, "/' in a frame because it set multiple 'X-Frame-Options' headers with conflicting values ('");
			if (error == 0)
				error = wb_buffer_append(message, scan.joined.data, scan.joined.length);
			if (error == 0)
				error = wb_buffer_append_string(message, "'). Falling back to 'deny'.");
			if (error == 0)
				*verdict = PAGE_FRAME_BLOCKED_XFO;
		}
		goto release_scan;
	}

	/* One value: "deny" stops every frame. */
	if (policy_equal(scan.first, scan.first_length, "deny")) {
		blocked = 1;
		keyword = "deny";
	}

	/* "sameorigin" stops a frame some embedder of which is of another origin (an opaque one always is). */
	if (!blocked && policy_equal(scan.first, scan.first_length, "sameorigin")) {
		keyword = "sameorigin";
		cursor = ancestors;
		end = ancestors + ancestors_length;
		while (cursor < end) {
			line = cursor;
			stop = memchr(line, '\n', (size_t)(end - line));
			if (stop == NULL) {
				stop = end;
				cursor = end;
			} else {
				cursor = stop + 1;
			}
			if (stop == line)
				continue;
			if ((size_t)(stop - line) != origin->length || memcmp(line, origin->data, origin->length) != 0) {
				blocked = 1;
				break;
			}
			if ((size_t)(stop - line) == 4U && memcmp(line, "null", 4U) == 0) {
				blocked = 1;
				break;
			}
		}
	}

	/* The value is single and stops the frame: says so. */
	if (blocked) {
		error = wb_buffer_append_string(message, "Refused to display '");
		if (error == 0)
			error = wb_buffer_append(message, origin->data, origin->length);
		if (error == 0)
			error = wb_buffer_append_string(message, "/' in a frame because it set 'X-Frame-Options' to '");
		if (error == 0)
			error = wb_buffer_append_string(message, keyword);
		if (error == 0)
			error = wb_buffer_append_string(message, "'.");
		if (error == 0)
			*verdict = PAGE_FRAME_BLOCKED_XFO;
	}

release_scan:
	wb_buffer_release(&scan.joined);
	if (error != 0)
		return error;

	/* Succeeded: verdict is the answer. */
	return 0;
}

/*
 * Reads a Structured Fields dictionary and gives in *flag whether its member
 * `name` is the boolean true (the last member of a name counts).  Returns 0
 * when the text is not a dictionary.
 */
static int
policy_dictionary_flag(
	const char *at,
	const char *end,
	const char *name,
	int *flag)
{
	const char *key;
	size_t length;
	int boolean;
	int good;
	int same;

	/* Spaces around the whole are no part of it. */
	*flag = 0;
	policy_trim(&at, &end, 0);

	/* Member by member, parted by commas. */
	while (at < end) {
		good = policy_sf_key(&at, end, &key, &length);
		if (!good)
			return 0;

		/* A member without a value is true; one with a value is that value, a list none of the two booleans. */
		boolean = 1;
		if (at < end && *at == '=') {
			at++;
			boolean = -1;
			if (at < end && *at == '(')
				good = policy_sf_inner(&at, end);
			else
				good = policy_sf_bare(&at, end, &boolean);
			if (!good)
				return 0;
		}
		good = policy_sf_parameters(&at, end);
		if (!good)
			return 0;

		/* A member of the name asked for. */
		same = length == strlen(name) && memcmp(key, name, length) == 0;
		if (same)
			*flag = boolean == 1;

		/* The end, or a comma with a member after it. */
		while (at < end && (*at == ' ' || *at == '\t'))
			at++;
		if (at == end)
			break;
		if (*at != ',')
			return 0;
		at++;
		while (at < end && (*at == ' ' || *at == '\t'))
			at++;
		if (at == end)
			return 0;
	}

	/* Succeeded: the text is a dictionary. */
	return 1;
}

/* Reads a key of a dictionary or of parameters (0: none is here). */
static int
policy_sf_key(
	const char **at,
	const char *end,
	const char **key,
	size_t *length)
{
	const char *next;

	/* A small letter or "*" begins it. */
	next = *at;
	if (next >= end || !((*next >= 'a' && *next <= 'z') || *next == '*'))
		return 0;

	/* Then small letters, digits and a few marks. */
	while (next < end && ((*next >= 'a' && *next <= 'z') || (*next >= '0' && *next <= '9') || *next == '_' || *next == '-' || *next == '.' || *next == '*'))
		next++;
	*key = *at;
	*length = (size_t)(next - *at);
	*at = next;

	/* Succeeded: a key. */
	return 1;
}

/* Reads one bare item; *boolean is 0 or 1 for a boolean, else -1 (0: none is here). */
static int
policy_sf_bare(
	const char **at,
	const char *end,
	int *boolean)
{
	const char *next;
	const char *digits;
	int first;

	*boolean = -1;
	next = *at;
	if (next >= end)
		return 0;
	first = (unsigned char)*next;

	/* A boolean: "?0" or "?1". */
	if (first == '?') {
		if (end - next < 2 || (next[1] != '0' && next[1] != '1'))
			return 0;
		*boolean = next[1] == '1';
		*at = next + 2;
		return 1;
	}

	/* A string, with "\\" before a quote or a backslash in it. */
	if (first == '"') {
		for (next++; next < end && *next != '"'; next++) {
			if (*next == '\\') {
				next++;
				if (next >= end || (*next != '"' && *next != '\\'))
					return 0;
			} else if ((unsigned char)*next < 0x20 || (unsigned char)*next > 0x7e) {
				return 0;
			}
		}
		if (next >= end)
			return 0;
		*at = next + 1;
		return 1;
	}

	/* A byte sequence, between colons. */
	if (first == ':') {
		next = memchr(next + 1, ':', (size_t)(end - next - 1));
		if (next == NULL)
			return 0;
		*at = next + 1;
		return 1;
	}

	/* An integer, a decimal, or a date ("@" and an integer). */
	if (first == '@' || first == '-' || (first >= '0' && first <= '9')) {
		if (first == '@')
			next++;
		if (next < end && *next == '-')
			next++;
		digits = next;
		while (next < end && *next >= '0' && *next <= '9')
			next++;
		if (next == digits)
			return 0;
		if (first != '@' && next < end && *next == '.') {
			next++;
			digits = next;
			while (next < end && *next >= '0' && *next <= '9')
				next++;
			if (next == digits)
				return 0;
		}
		*at = next;
		return 1;
	}

	/* A token: a letter or "*" and then the characters of a header's token, ":" and "/". */
	if (!((policy_lower(first) >= 'a' && policy_lower(first) <= 'z') || first == '*'))
		return 0;
	for (next++; next < end; next++) {
		first = (unsigned char)*next;
		if (first <= 0x20 || first >= 0x7f || strchr("\"(),;<=>?@[\\]{}", first) != NULL)
			break;
	}
	*at = next;

	/* Succeeded: an item. */
	return 1;
}

/* Reads the parameters that follow an item or an inner list, which may be none (0: they do not parse). */
static int
policy_sf_parameters(
	const char **at,
	const char *end)
{
	const char *key;
	size_t length;
	int boolean;
	int good;

	/* Each begins with ";". */
	while (*at < end && **at == ';') {
		(*at)++;
		while (*at < end && **at == ' ')
			(*at)++;
		good = policy_sf_key(at, end, &key, &length);
		if (!good)
			return 0;
		if (*at < end && **at == '=') {
			(*at)++;
			good = policy_sf_bare(at, end, &boolean);
			if (!good)
				return 0;
		}
	}

	/* Succeeded: no more. */
	return 1;
}

/* Reads an inner list, from its "(" to its ")" (0: it does not parse). */
static int
policy_sf_inner(
	const char **at,
	const char *end)
{
	int boolean;
	int good;

	/* Items parted by spaces. */
	(*at)++;
	for (;;) {
		while (*at < end && **at == ' ')
			(*at)++;
		if (*at >= end)
			return 0;
		if (**at == ')')
			break;
		good = policy_sf_bare(at, end, &boolean);
		if (good)
			good = policy_sf_parameters(at, end);
		if (!good || *at >= end || (**at != ' ' && **at != ')'))
			return 0;
	}
	(*at)++;

	/* Succeeded: the list is read. */
	return 1;
}
