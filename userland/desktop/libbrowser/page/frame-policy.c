/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Whether a response may be shown in a frame: the frame-ancestors directive
 * of its Content-Security-Policy headers and its X-Frame-Options headers,
 * checked against the origins of the documents that would embed it; and
 * the sandboxing flags the sandbox directive of the Content-Security-Policy
 * headers sets on the document a response becomes.
 *
 * Nothing here touches a DOM or a VM: the headers, the response's URL and
 * the embedding origins go in, a verdict and the console's message come out.
 */

#include "page/page.h"
#include "net/net.h"

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* The largest port number. */
#define POLICY_PORT_MAX		65535L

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
static int policy_scheme_valid(const char *text, size_t length);
static int policy_scheme_match(const char *wanted, size_t wanted_length, const char *scheme);
static int policy_effective_port(const struct net_url *url);
static int policy_host_matches(const char *pattern, size_t pattern_length, const char *host);
static int policy_port_matches(const char *port, size_t port_length, const struct net_url *url);
static int policy_host_source_matches(const char *expression, size_t length, const struct net_url *url, const struct net_url *self);
static int policy_self_matches(const struct net_url *url, const struct net_url *self);
static int policy_expression_matches(const char *expression, size_t length, const struct net_url *url, const struct net_url *self);
static int policy_list_matches(const char *list, size_t length, const struct net_url *url, const struct net_url *self);
static int policy_ancestors_match(const char *list, size_t list_length, const char *ancestors, size_t ancestors_length, const struct net_url *self, int *matches);
static int policy_check_csp(const char *headers, size_t headers_length, const char *ancestors, size_t ancestors_length, const struct net_url *self, const struct wb_buffer *origin, int *verdict, int *has_ancestors, struct wb_buffer *message);
static int policy_xfo_scan(const char *headers, size_t headers_length, struct policy_xfo *scan);
static int policy_check_xfo(const char *headers, size_t headers_length, const char *ancestors, size_t ancestors_length, const struct wb_buffer *origin, int *verdict, struct wb_buffer *message);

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

/* Tells whether a text is a scheme: a letter, then letters, digits, "+", "-" or ".". */
static int
policy_scheme_valid(
	const char *text,
	size_t length)
{
	size_t index;
	int c;

	/* A scheme starts with a letter. */
	if (length == 0)
		return 0;
	c = policy_lower((unsigned char)text[0]);
	if (c < 'a' || c > 'z')
		return 0;

	/* The rest has the characters a scheme may have. */
	for (index = 1; index < length; index++) {
		c = policy_lower((unsigned char)text[index]);
		if (c >= 'a' && c <= 'z')
			continue;
		if (c >= '0' && c <= '9')
			continue;
		if (c == '+' || c == '-' || c == '.')
			continue;
		return 0;
	}

	/* Succeeded: the text is a scheme. */
	return 1;
}

/* Tells whether a scheme in a source expression covers a URL's scheme (http covers https, ws covers wss, http and https, wss covers https). */
static int
policy_scheme_match(
	const char *wanted,
	size_t wanted_length,
	const char *scheme)
{
	size_t length;

	/* The same scheme. */
	length = strlen(scheme);
	if (policy_equal_text(wanted, wanted_length, scheme, length))
		return 1;

	/* A secure scheme answers the plain one it upgrades. */
	if (policy_equal(wanted, wanted_length, "http") && policy_equal(scheme, length, "https"))
		return 1;
	if (policy_equal(wanted, wanted_length, "ws")) {
		if (policy_equal(scheme, length, "wss"))
			return 1;
		if (policy_equal(scheme, length, "http"))
			return 1;
		if (policy_equal(scheme, length, "https"))
			return 1;
	}
	if (policy_equal(wanted, wanted_length, "wss") && policy_equal(scheme, length, "https"))
		return 1;

	/* Failed: the scheme is not covered. */
	return 0;
}

/* Gives a URL's port, its scheme's default one for a URL that has none. */
static int
policy_effective_port(
	const struct net_url *url)
{
	if (url->port != -1)
		return url->port;
	return net_url_default_port(url->scheme);
}

/* Tells whether a host matches a host expression: exactly, or by the suffix after a leading "*". */
static int
policy_host_matches(
	const char *pattern,
	size_t pattern_length,
	const char *host)
{
	size_t host_length;

	/* A URL with no host matches no host expression. */
	if (host == NULL)
		return 0;
	host_length = strlen(host);

	/* A leading "*" stands for any prefix, before a dot. */
	if (pattern_length != 0 && pattern[0] == '*') {
		pattern++;
		pattern_length--;
		if (pattern_length != 0 && pattern[0] != '.')
			return 0;
		if (host_length < pattern_length)
			return 0;
		return policy_equal_text(host + (host_length - pattern_length), pattern_length, pattern, pattern_length);
	}

	/* Otherwise the whole host is equal. */
	return policy_equal_text(host, host_length, pattern, pattern_length);
}

/* Tells whether the port part of a host expression ("*", or digits; NULL when none) covers a URL's port. */
static int
policy_port_matches(
	const char *port,
	size_t port_length,
	const struct net_url *url)
{
	long number;
	size_t index;

	/* No port in the expression means the URL has none either. */
	if (port == NULL)
		return url->port == -1;

	/* "*" is any port. */
	if (port_length == 1U && port[0] == '*')
		return 1;

	/* Digits only, and a port a URL can have. */
	if (port_length == 0)
		return 0;
	number = 0;
	for (index = 0; index < port_length; index++) {
		if (port[index] < '0' || port[index] > '9')
			return 0;
		number = number * 10L + (long)(port[index] - '0');
		if (number > POLICY_PORT_MAX)
			return 0;
	}

	/* The URL's port, or its scheme's default when it has none. */
	if (url->port == -1)
		return number == (long)net_url_default_port(url->scheme);
	return number == (long)url->port;
}

/* Tells whether a host-source expression ([scheme "://"] host [":" port] [path]) covers a URL. */
static int
policy_host_source_matches(
	const char *expression,
	size_t length,
	const struct net_url *url,
	const struct net_url *self)
{
	const char *end;
	const char *cursor;
	const char *separator;
	const char *scheme;
	const char *host;
	const char *host_end;
	const char *port;
	const char *port_end;
	size_t scheme_length;
	size_t path_length;

	/* The scheme, if the expression names one. */
	end = expression + length;
	cursor = expression;
	scheme = NULL;
	scheme_length = 0;
	separator = wb_memmem(expression, length, "://", 3U);
	if (separator != NULL) {
		scheme = expression;
		scheme_length = (size_t)(separator - expression);
		if (!policy_scheme_valid(scheme, scheme_length))
			return 0;
		cursor = separator + 3;
	}

	/* The host runs to a colon, a slash or the end. */
	host = cursor;
	host_end = cursor;
	while (host_end < end && *host_end != ':' && *host_end != '/')
		host_end++;
	if (host_end == host)
		return 0;
	cursor = host_end;

	/* The port, after a colon, runs to a slash or the end. */
	port = NULL;
	port_end = NULL;
	if (cursor < end && *cursor == ':') {
		cursor++;
		port = cursor;
		while (cursor < end && *cursor != '/')
			cursor++;
		port_end = cursor;
		if (port_end == port)
			return 0;
	}

	/* The path: a frame's embedder has the path of a bare origin, so only "/" can agree. */
	if (cursor < end) {
		path_length = (size_t)(end - cursor);
		if (path_length != 1U)
			return 0;
	}

	/* The scheme must cover the URL's (the response's own scheme, if the expression names none). */
	if (scheme == NULL) {
		if (!policy_scheme_match(self->scheme, strlen(self->scheme), url->scheme))
			return 0;
	} else {
		if (!policy_scheme_match(scheme, scheme_length, url->scheme))
			return 0;
	}

	/* The host, then the port. */
	if (!policy_host_matches(host, (size_t)(host_end - host), url->host))
		return 0;
	if (port == NULL)
		return policy_port_matches(NULL, 0, url);
	return policy_port_matches(port, (size_t)(port_end - port), url);
}

/* Tells whether "'self'" covers a URL: the response's own origin, or the same host and port reached by a secure scheme. */
static int
policy_self_matches(
	const struct net_url *url,
	const struct net_url *self)
{
	size_t scheme_length;
	size_t host_length;

	/* A URL of no host is not of the response's origin. */
	if (url->host == NULL || self->host == NULL)
		return 0;
	scheme_length = strlen(self->scheme);
	host_length = strlen(self->host);

	/* The host and the port must be those of the response in both cases. */
	if (!policy_equal_text(url->host, strlen(url->host), self->host, host_length))
		return 0;
	if (policy_effective_port(url) != policy_effective_port(self))
		return 0;

	/* The same scheme makes the same origin. */
	if (policy_equal_text(url->scheme, strlen(url->scheme), self->scheme, scheme_length))
		return 1;

	/* A secure scheme, or a plain one reached from a plain one, is as good. */
	if (policy_equal(url->scheme, strlen(url->scheme), "https"))
		return 1;
	if (policy_equal(url->scheme, strlen(url->scheme), "wss"))
		return 1;
	if (policy_equal(self->scheme, scheme_length, "http")) {
		if (policy_equal(url->scheme, strlen(url->scheme), "http"))
			return 1;
		if (policy_equal(url->scheme, strlen(url->scheme), "ws"))
			return 1;
	}

	/* Failed: the scheme is not one that "'self'" lets in. */
	return 0;
}

/* Tells whether one source expression covers a URL; self is the response's own URL. */
static int
policy_expression_matches(
	const char *expression,
	size_t length,
	const struct net_url *url,
	const struct net_url *self)
{
	/* "*" is any network scheme, and the response's own one. */
	if (length == 1U && expression[0] == '*') {
		if (policy_equal(url->scheme, strlen(url->scheme), "http"))
			return 1;
		if (policy_equal(url->scheme, strlen(url->scheme), "https"))
			return 1;
		return policy_equal_text(url->scheme, strlen(url->scheme), self->scheme, strlen(self->scheme));
	}

	/* A quoted keyword: only "'self'" can cover an embedder (a nonce, a hash or an "unsafe" keyword cannot). */
	if (expression[0] == '\'') {
		if (policy_equal(expression, length, "'self'"))
			return policy_self_matches(url, self);
		return 0;
	}

	/* A scheme alone ends with a colon. */
	if (expression[length - 1U] == ':') {
		if (!policy_scheme_valid(expression, length - 1U))
			return 0;
		return policy_scheme_match(expression, length - 1U, url->scheme);
	}

	/* Anything else is a host expression. */
	return policy_host_source_matches(expression, length, url, self);
}

/* Tells whether a source list covers a URL: some expression of it does. */
static int
policy_list_matches(
	const char *list,
	size_t length,
	const struct net_url *url,
	const struct net_url *self)
{
	const char *cursor;
	const char *end;
	const char *token;

	/* Goes token by token, the white space between them aside. */
	cursor = list;
	end = list + length;
	while (cursor < end) {
		while (cursor < end && policy_is_space((unsigned char)*cursor, 1))
			cursor++;
		if (cursor >= end)
			break;
		token = cursor;
		while (cursor < end && !policy_is_space((unsigned char)*cursor, 1))
			cursor++;

		/* A quoted keyword other than "'self'" covers nothing, "'none'" included. */
		if (policy_expression_matches(token, (size_t)(cursor - token), url, self))
			return 1;
	}

	/* Failed: no expression covered the URL, or the list was empty. */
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
		covered = policy_list_matches(list, list_length, &url, self);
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
