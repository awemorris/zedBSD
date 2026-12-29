/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Parser and formatter for rdp/hosts (ssh_config-compatible Host blocks)
 * and user@host:port RDP target strings.
 */

#include "rdp-hosts.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * The most bytes one Host block takes: every string field at its full size,
 * and the keywords, indents and numbers around them (about 100 bytes).
 */
#define RDP_HOST_BLOCK_MAX	(sizeof(struct rdp_host_entry) + 256U)

static int eq_ci(const char *a, const char *b);
static void trim_span(const char *line, size_t len, const char **start, const char **end);
static void copy_field(char *dst, size_t dst_sz, const char *src, size_t src_len);
static void copy_host(char *dst, size_t dst_sz, const char *src, size_t src_len);
static int parse_u32(const char *s, size_t len, uint32_t *out);
static int field_valid(const char *field, size_t size);
static size_t format_field(char *out, size_t room, const char *keyword, const char *value, size_t size);
static int target_field(char *dst, size_t dst_sz, const char *src, size_t src_len);
static int target_port(const char *s, uint16_t *port);

/*
 * Parses rdp/hosts text into list using default_port when Port is omitted.
 */
int
rdp_hosts_parse(
	const char *text,
	size_t size,
	uint16_t default_port,
	struct rdp_host_list *list)
{
	size_t pos;
	size_t line_start;
	size_t line_len;
	const char *s;
	const char *e;
	const char *kw_end;
	const char *val;
	char kw[32];
	size_t kw_len;
	struct rdp_host_entry *cur;
	uint32_t num;
	int has_port;

	/* Validates arguments and initializes the output list. */
	if (list == NULL)
		return EINVAL;
	memset(list, 0, sizeof(*list));
	if (text == NULL || size == 0U)
		return 0;
	cur = NULL;
	has_port = 0;
	pos = 0U;

	/* Iterates line by line over the configuration text. */
	while (pos < size) {
		line_start = pos;
		while (pos < size && text[pos] != '\n' && text[pos] != '\r')
			pos++;
		line_len = pos - line_start;
		while (pos < size && (text[pos] == '\n' || text[pos] == '\r'))
			pos++;
		trim_span(text + line_start, line_len, &s, &e);
		if (s == e || *s == '#')
			continue;
		kw_end = s;
		while (kw_end < e && !isspace((unsigned char)*kw_end) &&
		       *kw_end != '=') {
			kw_end++;
		}
		kw_len = (size_t)(kw_end - s);
		if (kw_len == 0U || kw_len >= sizeof(kw))
			continue;
		memcpy(kw, s, kw_len);
		kw[kw_len] = '\0';
		val = kw_end;
		while (val < e && (isspace((unsigned char)*val) || *val == '='))
			val++;
		if (val < e && *val == '"' && e - val >= 2 && *(e - 1) == '"') {
			val++;
			e--;
		}

		/* Starts a new Host block when Host is encountered. */
		if (eq_ci(kw, "Host")) {
			if (list->count >= RDP_HOSTS_MAX) {
				list->dropped++;
				cur = NULL;
				continue;
			}
			cur = &list->entries[list->count++];
			memset(cur, 0, sizeof(*cur));
			cur->port = default_port > 0U ? default_port : 3389U;
			has_port = 0;
			copy_field(cur->name, sizeof(cur->name), val,
				   (size_t)(e - val));
			copy_host(cur->host_name, sizeof(cur->host_name), val,
				  (size_t)(e - val));
			continue;
		}
		if (cur == NULL)
			continue;
		if (eq_ci(kw, "HostName")) {
			copy_host(cur->host_name, sizeof(cur->host_name), val,
				  (size_t)(e - val));
		} else if (eq_ci(kw, "User")) {
			copy_field(cur->user, sizeof(cur->user), val,
				   (size_t)(e - val));
		} else if (eq_ci(kw, "Domain")) {
			copy_field(cur->domain, sizeof(cur->domain), val,
				   (size_t)(e - val));
		} else if (eq_ci(kw, "Port")) {
			if (parse_u32(val, (size_t)(e - val), &num) == 0 &&
			    num >= 1U && num <= 65535U) {
				cur->port = (uint16_t)num;
				has_port = 1;
			}
		} else if (eq_ci(kw, "RDPPort")) {
			if (!has_port &&
			    parse_u32(val, (size_t)(e - val), &num) == 0 &&
			    num >= 1U && num <= 65535U) {
				cur->port = (uint16_t)num;
			}
		} else if (eq_ci(kw, "Width")) {
			if (parse_u32(val, (size_t)(e - val), &num) == 0 &&
			    num >= 320U && num <= 7680U) {
				cur->width = num;
			}
		} else if (eq_ci(kw, "Height")) {
			if (parse_u32(val, (size_t)(e - val), &num) == 0 &&
			    num >= 200U && num <= 4320U) {
				cur->height = num;
			}
		}
	}

	/* Succeeded: rdp/hosts parsed. */
	return 0;
}

/*
 * Formats an rdp_host_list back into ssh_config-style Host blocks.  A field
 * with a control character cannot be written in this form (EINVAL, and
 * nothing is made); passwords are never written.
 */
int
rdp_hosts_format(
	const struct rdp_host_list *list,
	char **out,
	size_t *out_size)
{
	size_t cap;
	size_t len;
	char *buf;
	char *grown;
	unsigned i;
	int n;
	int valid;
	const struct rdp_host_entry *e;

	/* Refuses missing arguments and a count the list cannot hold. */
	if (list == NULL || out == NULL || out_size == NULL ||
	    list->count > RDP_HOSTS_MAX)
		return EINVAL;

	/* Refuses the whole list before anything is made, when one field cannot be written. */
	for (i = 0U; i < list->count; i++) {
		e = &list->entries[i];
		valid = field_valid(e->name, sizeof(e->name));
		if (valid == 0)
			return EINVAL;
		valid = field_valid(e->host_name, sizeof(e->host_name));
		if (valid == 0)
			return EINVAL;
		valid = field_valid(e->user, sizeof(e->user));
		if (valid == 0)
			return EINVAL;
		valid = field_valid(e->domain, sizeof(e->domain));
		if (valid == 0)
			return EINVAL;
	}

	/* Makes the first buffer of the text. */
	cap = 4096U;
	buf = (char *)malloc(cap);
	if (buf == NULL)
		return ENOMEM;
	len = 0U;
	buf[0] = '\0';

	/* Appends each Host block with its non-default settings. */
	for (i = 0U; i < list->count; i++) {
		e = &list->entries[i];

		/* Makes room for the largest block, so that none is cut short. */
		if (cap - len < RDP_HOST_BLOCK_MAX) {
			cap *= 2U;
			grown = (char *)realloc(buf, cap);
			if (grown == NULL) {
				free(buf);
				return ENOMEM;
			}
			buf = grown;
		}

		/* Writes the block's name line and its text settings. */
		len += format_field(buf + len, cap - len, "Host ", e->name, sizeof(e->name));
		if (e->host_name[0] != '\0')
			len += format_field(buf + len, cap - len, "    HostName ", e->host_name, sizeof(e->host_name));
		if (e->port != 0U && e->port != 3389U) {
			n = snprintf(buf + len, cap - len, "    Port %u\n",
				     (unsigned)e->port);
			if (n > 0)
				len += (size_t)n;
		}

		if (e->user[0] != '\0')
			len += format_field(buf + len, cap - len, "    User ", e->user, sizeof(e->user));
		if (e->domain[0] != '\0')
			len += format_field(buf + len, cap - len, "    Domain ", e->domain, sizeof(e->domain));

		/* Writes the desktop size and the blank line that ends the block. */
		if (e->width > 0U && e->height > 0U) {
			n = snprintf(buf + len, cap - len,
				     "    Width %u\n    Height %u\n",
				     e->width, e->height);
			if (n > 0)
				len += (size_t)n;
		}
		n = snprintf(buf + len, cap - len, "\n");
		if (n > 0)
			len += (size_t)n;
	}
	*out = buf;
	*out_size = len;

	/* Succeeded: host list formatted. */
	return 0;
}

/*
 * Parses [rdp://][domain\][user@]host[:port] into an rdp_host_entry.  The
 * user ends at the last '@', so that a user name may hold one.  An IPv6
 * address is taken in brackets ([::1], [::1]:3390) or, without them, whole
 * when it holds two colons or more; it is kept without brackets.  A part
 * longer than its field, or a control character, is refused with EINVAL.
 */
int
rdp_hosts_parse_target(
	const char *spec,
	uint16_t default_port,
	struct rdp_host_entry *out)
{
	const char *s;
	const char *at;
	const char *slash;
	const char *colon;
	const char *next_colon;
	const char *close;
	const char *stray;
	size_t host_length;
	uint16_t port;
	int valid;
	int error;

	/* Refuses missing arguments and starts from an empty entry. */
	if (spec == NULL || out == NULL)
		return EINVAL;
	memset(out, 0, sizeof(*out));
	out->port = default_port > 0U ? default_port : 3389U;

	/* Skips leading blanks and the optional scheme. */
	s = spec;
	while (*s != '\0' && isspace((unsigned char)*s))
		s++;
	if (strncmp(s, "rdp://", 6U) == 0)
		s += 6U;
	if (*s == '\0')
		return EINVAL;

	/* Refuses a control character anywhere in the target. */
	valid = rdp_hosts_text_valid(s);
	if (valid == 0)
		return EINVAL;

	/* Splits the optional [domain\]user@ prefix at the last '@'. */
	at = strrchr(s, '@');
	if (at != NULL) {
		slash = strchr(s, '\\');
		if (slash != NULL && slash < at) {
			error = target_field(out->domain, sizeof(out->domain), s, (size_t)(slash - s));
			if (error != 0)
				return error;
			error = target_field(out->user, sizeof(out->user), slash + 1, (size_t)(at - (slash + 1)));
			if (error != 0)
				return error;
		} else {
			error = target_field(out->user, sizeof(out->user), s, (size_t)(at - s));
			if (error != 0)
				return error;
		}
		s = at + 1;
	}
	if (*s == '\0')
		return EINVAL;

	/* Takes a bracketed address, with nothing but :port after it. */
	if (*s == '[') {
		close = strchr(s + 1, ']');
		if (close == NULL)
			return EINVAL;
		s++;
		host_length = (size_t)(close - s);
		stray = (const char *)memchr(s, '[', host_length);
		if (stray != NULL)
			return EINVAL;
		if (close[1] == ':') {
			error = target_port(close + 2, &port);
			if (error != 0)
				return error;
			out->port = port;
		} else if (close[1] != '\0') {
			return EINVAL;
		}
	} else {
		/* A bracket anywhere else is not a part of a host. */
		stray = strpbrk(s, "[]");
		if (stray != NULL)
			return EINVAL;

		/* One colon is followed by the port; two or more make the whole text an address. */
		colon = strchr(s, ':');
		next_colon = NULL;
		if (colon != NULL)
			next_colon = strchr(colon + 1, ':');
		if (colon != NULL && next_colon == NULL) {
			error = target_port(colon + 1, &port);
			if (error != 0)
				return error;
			out->port = port;
			host_length = (size_t)(colon - s);
		} else {
			host_length = strlen(s);
		}
	}

	/* Keeps the host whole, and names the entry after it. */
	if (host_length == 0U)
		return EINVAL;
	error = target_field(out->host_name, sizeof(out->host_name), s, host_length);
	if (error != 0)
		return error;
	copy_field(out->name, sizeof(out->name), out->host_name,
		   strlen(out->host_name));

	/* Succeeded: target specification parsed. */
	return 0;
}

/*
 * Tells whether a text can be kept in rdp/hosts: 1 when it holds no byte
 * under 0x20 and no 0x7f.
 */
int
rdp_hosts_text_valid(
	const char *text)
{
	size_t i;
	unsigned char byte;

	/* A missing text is not one. */
	if (text == NULL)
		return 0;

	/* Refuses the first control byte. */
	for (i = 0U; text[i] != '\0'; i++) {
		byte = (unsigned char)text[i];
		if (byte < 0x20U)
			return 0;
		if (byte == 0x7fU)
			return 0;
	}

	/* Succeeded: every byte can be kept. */
	return 1;
}

/*
 * Writes a host and port as they are shown together: "host:port", or
 * "[address]:port" for a host holding a colon (an IPv6 address).  EINVAL for
 * a missing argument, ERANGE when the text does not fit.
 */
int
rdp_hosts_address_text(
	const char *host,
	uint16_t port,
	char *out,
	size_t size)
{
	const char *colon;
	int n;

	/* Refuses missing arguments. */
	if (host == NULL || out == NULL || size == 0U)
		return EINVAL;

	/* Writes the text, with an address in brackets so that its colons are not read as the port's. */
	colon = strchr(host, ':');
	if (colon != NULL) {
		n = snprintf(out, size, "[%s]:%u", host, (unsigned)port);
	} else {
		n = snprintf(out, size, "%s:%u", host, (unsigned)port);
	}

	/* A text that does not fit is not shown cut. */
	if (n < 0 || (size_t)n >= size) {
		out[0] = '\0';
		return ERANGE;
	}

	/* Succeeded: the text is written. */
	return 0;
}

/* Compares two ASCII strings case-insensitively. */
static int
eq_ci(
	const char *a,
	const char *b)
{
	while (*a != '\0' && *b != '\0') {
		if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
			return 0;
		a++;
		b++;
	}
	if (*a != '\0' || *b != '\0')
		return 0;
	return 1;
}

/* Trims leading and trailing ASCII whitespace from a line slice. */
static void
trim_span(
	const char *line,
	size_t len,
	const char **start,
	const char **end)
{
	const char *s;
	const char *e;
	s = line;
	e = line + len;
	while (s < e && isspace((unsigned char)*s))
		s++;
	while (e > s && isspace((unsigned char)*(e - 1)))
		e--;
	*start = s;
	*end = e;
}

/* Copies up to dst_sz - 1 bytes into dst and NUL-terminates it. */
static void
copy_field(
	char *dst,
	size_t dst_sz,
	const char *src,
	size_t src_len)
{
	size_t n;
	if (dst_sz == 0U)
		return;
	n = src_len;
	if (n >= dst_sz)
		n = dst_sz - 1U;
	memcpy(dst, src, n);
	dst[n] = '\0';
}

/* Copies a host into dst, without the brackets around an IPv6 address. */
static void
copy_host(
	char *dst,
	size_t dst_sz,
	const char *src,
	size_t src_len)
{
	/* Takes off the one pair of brackets the whole value is in. */
	if (src_len >= 2U && src[0] == '[' && src[src_len - 1U] == ']') {
		src++;
		src_len -= 2U;
	}

	/* Keeps the rest as any field. */
	copy_field(dst, dst_sz, src, src_len);
}

/* Parses an unsigned decimal integer from a fixed-length string slice. */
static int
parse_u32(
	const char *s,
	size_t len,
	uint32_t *out)
{
	size_t i;
	uint32_t v;
	uint32_t digit;

	/* Refuses an empty number. */
	if (len == 0U)
		return EINVAL;

	/* Adds each digit, refusing a value that does not fit 32 bits. */
	v = 0U;
	for (i = 0U; i < len; i++) {
		if (!isdigit((unsigned char)s[i]))
			return EINVAL;
		digit = (uint32_t)(s[i] - '0');
		if (v > (UINT32_MAX - digit) / 10U)
			return ERANGE;
		v = v * 10U + digit;
	}
	*out = v;

	/* Succeeded: the number is read. */
	return 0;
}

/* Tells whether a fixed field, read up to its size less the NUL, can be written. */
static int
field_valid(
	const char *field,
	size_t size)
{
	size_t i;
	unsigned char byte;

	/* Looks at the bytes that would be written. */
	for (i = 0U; i + 1U < size; i++) {
		byte = (unsigned char)field[i];
		if (byte == '\0')
			break;
		if (byte < 0x20U)
			return 0;
		if (byte == 0x7fU)
			return 0;
	}

	/* Succeeded: the field holds no control character. */
	return 1;
}

/*
 * Writes one "keyword value" line and returns its length.  A value the parser
 * would not read back as written (it starts with a blank, '"' or '=', or ends
 * with a blank) is put in quotes, of which the parser takes off one pair.
 */
static size_t
format_field(
	char *out,
	size_t room,
	const char *keyword,
	const char *value,
	size_t size)
{
	const char *quote;
	const char *end;
	size_t length;
	int n;

	/* Finds the length of the value, cut at its field's size. */
	end = (const char *)memchr(value, '\0', size - 1U);
	length = size - 1U;
	if (end != NULL)
		length = (size_t)(end - value);

	/* Chooses quotes for a value the parser would otherwise change. */
	quote = "";
	if (length > 0U) {
		if (value[0] == ' ' || value[0] == '"' || value[0] == '=')
			quote = "\"";
		else if (value[length - 1U] == ' ')
			quote = "\"";
	}

	/* Writes the line; the caller has made room for the largest block. */
	n = snprintf(out, room, "%s%s%.*s%s\n", keyword, quote, (int)length, value, quote);
	if (n < 0)
		return 0U;

	/* Succeeded: the bytes the line took. */
	return (size_t)n;
}

/* Copies a part of a target into its field, refusing one that does not fit. */
static int
target_field(
	char *dst,
	size_t dst_sz,
	const char *src,
	size_t src_len)
{
	/* A part longer than its field would be cut into another name. */
	if (src_len >= dst_sz)
		return EINVAL;

	/* Copies the whole part. */
	copy_field(dst, dst_sz, src, src_len);

	/* Succeeded: the field holds the part. */
	return 0;
}

/* Reads the port that ends a target, 1 to 65535. */
static int
target_port(
	const char *s,
	uint16_t *port)
{
	uint32_t number;
	size_t length;
	int error;

	/* Reads the whole rest of the target as the number. */
	length = strlen(s);
	error = parse_u32(s, length, &number);
	if (error != 0)
		return EINVAL;
	if (number < 1U || number > 65535U)
		return EINVAL;
	*port = (uint16_t)number;

	/* Succeeded: the port is read. */
	return 0;
}
