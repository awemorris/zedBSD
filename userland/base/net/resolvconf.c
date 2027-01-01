/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text of /etc/resolv.conf as one writer changes it: the file as it
 * is, what the writer put there before and what it gives now give the
 * text to write.  See resolvconf.h.
 */

#include "userland/base/net/resolvconf.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

/* The longest line the resolver reads; a longer one is not kept. */
#define RESOLVCONF_FILE_LINE	1024U

/* A part of the file's text: where it starts, and how long it is. */
struct resolvconf_span {
	size_t offset;
	size_t length;
};

/*
 * The file read: its first comment line, the lines kept as they are, the
 * name servers' lines with each one's server, and the words of the search
 * list the resolver takes (the last search or domain line's).
 */
struct resolvconf_file {
	int has_head;
	struct resolvconf_span head;
	struct resolvconf_span lines[RESOLVCONF_LINES];
	unsigned line_count;
	unsigned settings;
	struct resolvconf_span server_lines[RESOLVCONF_LINES];
	char servers[RESOLVCONF_LINES][RESOLVCONF_SERVER_TEXT];
	unsigned server_count;
	char search[RESOLVCONF_FILE_LINE];
};

/* The search list being made: its domains, and the length of its line so far. */
struct resolvconf_domains {
	char names[RESOLVCONF_DOMAINS][RESOLVCONF_LINE];
	int writer[RESOLVCONF_DOMAINS];
	unsigned count;
	size_t line;
};

/* The name servers being written: each one's server, its line (or none: made), and whose. */
struct resolvconf_servers {
	char text[RESOLVCONF_SERVERS][RESOLVCONF_SERVER_TEXT];
	struct resolvconf_span line[RESOLVCONF_SERVERS];
	int made[RESOLVCONF_SERVERS];
	int writer[RESOLVCONF_SERVERS];
	unsigned count;
};

static void resolvconf_read(const char *current, size_t length, struct resolvconf_file *file);
static void resolvconf_line(const char *current, struct resolvconf_span span, struct resolvconf_file *file);
static int resolvconf_keyword(const char *text, size_t length, const char *keyword, size_t *rest);
static int resolvconf_word(const char *text, size_t length, size_t *offset, struct resolvconf_span *word);
static int resolvconf_same_domain(const char *a, size_t a_length, const char *b, size_t b_length);
static int resolvconf_in_search(const char *search, const char *name, size_t length);
static int resolvconf_in_parts(const struct resolvconf_part *parts, unsigned count, const char *name, size_t length);
static int resolvconf_server_listed(const struct resolvconf_part *part, const char *text);
static int resolvconf_server_before(const struct resolvconf_change *change, const char *text);
static void resolvconf_add_domain(struct resolvconf_domains *domains, const char *name, size_t length, int writer);
static void resolvconf_add_server(struct resolvconf_servers *servers, const char *text, const struct resolvconf_span *line, int writer);
static void resolvconf_make_servers(const struct resolvconf_file *file, const struct resolvconf_change *change, struct resolvconf_servers *servers);
static void resolvconf_make_domains(const struct resolvconf_file *file, const struct resolvconf_change *change, struct resolvconf_domains *domains);
static int resolvconf_put(char *output, size_t capacity, size_t *used, const char *text, size_t length);

/*
 * Makes the text of resolv.conf after a writer's change (see struct
 * resolvconf_change): the first line, the search list, the other lines as
 * they were, then the name servers.  Returns 1 with the text in OUTPUT
 * when it differs from CURRENT, 0 when it is the same, or -1 when it does
 * not fit; RESULT says what the text holds.
 */
int
resolvconf_merge(
	const char *current,
	size_t length,
	const struct resolvconf_change *change,
	char *output,
	size_t capacity,
	struct resolvconf_result *result)
{
	struct resolvconf_file file;
	struct resolvconf_domains domains;
	struct resolvconf_servers servers;
	const char *head;
	size_t head_length;
	size_t used;
	unsigned index;
	int status;

	/* The file's lines, then the servers and the domains it is to list. */
	resolvconf_read(current, length, &file);
	resolvconf_make_servers(&file, change, &servers);
	resolvconf_make_domains(&file, change, &domains);

	/* Which of them are the writer's. */
	memset(result, 0, sizeof(*result));
	for (index = 0; index < servers.count; index++) {
		if (servers.writer[index]) {
			(void)snprintf(result->owned.servers[result->owned.server_count++],
				       RESOLVCONF_SERVER_TEXT, "%s", servers.text[index]);
		}
	}

	for (index = 0; index < domains.count; index++) {
		if (!domains.writer[index])
			continue;

		if (result->owned.search[0] != '\0')
			(void)strcat(result->owned.search, " ");
		(void)strcat(result->owned.search, domains.names[index]);
	}

	result->empty = 0;
	if (servers.count == 0U && domains.count == 0U && file.settings == 0U)
		result->empty = 1;

	/* The first line: the writer's, the file's, or the one a file without one is given. */
	head = NULL;
	head_length = 0;
	if (change->head != NULL) {
		head = change->head;
		head_length = strlen(head);
	} else if (file.has_head) {
		head = current + file.head.offset;
		head_length = file.head.length;
	} else if (change->default_head != NULL) {
		head = change->default_head;
		head_length = strlen(head);
	}

	/* Needs room for at least the terminating NUL. */
	used = 0;
	status = 0;
	if (capacity == 0U)
		return -1;
	output[0] = '\0';

	/* Writes the first comment line when there is one. */
	if (head != NULL) {
		status = resolvconf_put(output, capacity, &used, head, head_length);
		if (status == 0)
			status = resolvconf_put(output, capacity, &used, "\n", 1U);
	}

	/* Writes the search list line when there is at least one domain. */
	if (status == 0 && domains.count != 0U)
		status = resolvconf_put(output, capacity, &used, "search", 6U);
	for (index = 0; index < domains.count && status == 0; index++) {
		status = resolvconf_put(output, capacity, &used, " ", 1U);
		if (status == 0) {
			status = resolvconf_put(output,
						capacity,
						&used,
						domains.names[index],
						strlen(domains.names[index]));
		}
	}
	if (status == 0 && domains.count != 0U)
		status = resolvconf_put(output, capacity, &used, "\n", 1U);

	/* Keeps the file's other lines in their original order. */
	for (index = 0; index < file.line_count && status == 0; index++) {
		status = resolvconf_put(output,
					capacity,
					&used,
					current + file.lines[index].offset,
					file.lines[index].length);
		if (status == 0)
			status = resolvconf_put(output, capacity, &used, "\n", 1U);
	}

	/* Writes the name servers, keeping existing lines verbatim. */
	for (index = 0; index < servers.count && status == 0; index++) {
		if (servers.made[index]) {
			status = resolvconf_put(output, capacity, &used, "nameserver ", 11U);
			if (status == 0) {
				status = resolvconf_put(output,
							capacity,
							&used,
							servers.text[index],
							strlen(servers.text[index]));
			}
		} else {
			status = resolvconf_put(output,
						capacity,
						&used,
						current + servers.line[index].offset,
						servers.line[index].length);
		}
		if (status == 0)
			status = resolvconf_put(output, capacity, &used, "\n", 1U);
	}

	/* It did not fit. */
	if (status != 0)
		return -1;

	/* Succeeded: reports 0 when the text is unchanged. */
	if (used == length && memcmp(output, current, length) == 0)
		return 0;

	/* Succeeded: the file changed. */
	return 1;
}

/*
 * Takes the servers and domains of an interface's DHCPv4 lease (PART) out
 * of the file's text, when the first line says that the file carries that
 * interface's lease; the other sources' entries and the other lines stay.
 * Returns 1 with the text to write in OUTPUT, or with EMPTY set when the
 * file says nothing more and is to be removed; 0 when the file is another's
 * or the part gives nothing; or -1 when the text does not fit.
 */
int
resolvconf_withdraw(
	const char *current,
	size_t length,
	const char *interface,
	const struct resolvconf_part *part,
	char *output,
	size_t capacity,
	int *empty)
{
	struct resolvconf_change change;
	struct resolvconf_result result;
	char owner[RESOLVCONF_SERVER_TEXT];
	int status;
	int differs;

	/* Nothing to take out. */
	*empty = 0;
	status = resolvconf_part_empty(part);
	if (status)
		return 0;

	/* The file carries another interface's lease, or none. */
	status = resolvconf_dhcp_owner(current, length, owner, sizeof(owner));
	if (status == 0)
		return 0;
	differs = strcmp(owner, interface);
	if (differs != 0)
		return 0;

	/* The lease's entries go, and the first line names no interface any more. */
	memset(&change, 0, sizeof(change));
	change.before = part;
	change.before_count = 1U;
	change.place = RESOLVCONF_FIRST;
	change.head = RESOLVCONF_DHCP_NO_LEASE;
	status = resolvconf_merge(current, length, &change, output, capacity, &result);
	if (status < 0)
		return -1;

	/* Succeeded: says whether anything is left to write. */
	*empty = result.empty;
	return status;
}

/*
 * Tells which interface's DHCPv4 lease the file's first servers are, as
 * its first line says.  Returns 1 with the name in INTERFACE, or 0 when
 * the first line does not name one.
 */
int
resolvconf_dhcp_owner(
	const char *current,
	size_t length,
	char *interface,
	size_t capacity)
{
	const char *end;
	size_t prefix;
	size_t size;

	/* The first line, after dhcpc's words. */
	prefix = strlen(RESOLVCONF_DHCP_HEAD);
	if (length <= prefix || memcmp(current, RESOLVCONF_DHCP_HEAD, prefix) != 0)
		return 0;
	end = memchr(current + prefix, '\n', length - prefix);
	size = length - prefix;
	if (end != NULL)
		size = (size_t)(end - (current + prefix));

	/* One word that fits without spaces or control characters. */
	if (size == 0U || size >= capacity ||
	    memchr(current + prefix, ' ', size) != NULL ||
	    memchr(current + prefix, '\t', size) != NULL ||
	    memchr(current + prefix, '\r', size) != NULL)
		return 0;
	memcpy(interface, current + prefix, size);
	interface[size] = '\0';

	/* Succeeded. */
	return 1;
}

/* Makes the part of an IPv4 lease: its servers (each once, 0.0.0.0 left out) and its search list. */
void
resolvconf_part_ipv4(
	struct resolvconf_part *part,
	const uint32_t *servers,
	unsigned count,
	const char *search)
{
	struct in_addr value;
	char text[INET_ADDRSTRLEN];
	unsigned index;
	unsigned prior;
	int same;

	/* Nothing yet. */
	memset(part, 0, sizeof(*part));

	/* Each server once. */
	for (index = 0; index < count && part->server_count < RESOLVCONF_SERVERS; index++) {
		if (servers[index] == 0U)
			continue;

		value.s_addr = servers[index];
		if (inet_ntop(AF_INET, &value, text, sizeof(text)) == NULL)
			continue;

		same = 0;
		for (prior = 0; prior < part->server_count; prior++) {
			if (strcmp(part->servers[prior], text) == 0)
				same = 1;
		}
		if (!same) {
			(void)snprintf(part->servers[part->server_count++],
				       RESOLVCONF_SERVER_TEXT, "%s", text);
		}
	}

	/* The search list. */
	if (search != NULL)
		(void)snprintf(part->search, sizeof(part->search), "%s", search);
}

/*
 * Adds another source's servers and search domains after a part's own:
 * each once, and only while there is room.
 */
void
resolvconf_part_add(
	struct resolvconf_part *part,
	const struct resolvconf_part *more)
{
	struct resolvconf_span word;
	size_t offset;
	size_t used;
	size_t size;
	unsigned index;
	int listed;

	/* Each server not listed yet. */
	for (index = 0; index < more->server_count; index++) {
		listed = resolvconf_server_listed(part, more->servers[index]);
		if (listed || part->server_count >= RESOLVCONF_SERVERS)
			continue;
		(void)snprintf(part->servers[part->server_count++],
			       RESOLVCONF_SERVER_TEXT, "%s", more->servers[index]);
	}

	/* Each domain not listed yet, a space before all but the first. */
	offset = 0;
	size = strlen(more->search);
	for (;;) {
		listed = resolvconf_word(more->search, size, &offset, &word);
		if (!listed)
			break;
		listed = resolvconf_in_search(part->search, more->search + word.offset, word.length);
		used = strlen(part->search);
		if (listed || used + 1U + word.length + 1U > sizeof(part->search))
			continue;

		/* Its place at the end. */
		if (used != 0U)
			part->search[used++] = ' ';
		memcpy(part->search + used, more->search + word.offset, word.length);
		part->search[used + word.length] = '\0';
	}
}

/*
 * Writes a part as the lines of a lease record: "dns SERVER" for each
 * server, then "search DOMAIN...".  Returns 0, or -1 when the text does not
 * fit.
 */
int
resolvconf_part_format(
	const struct resolvconf_part *part,
	char *text,
	size_t capacity)
{
	size_t used;
	unsigned index;
	int count;

	/* Nothing yet. */
	if (capacity == 0U)
		return -1;
	text[0] = '\0';
	used = 0;

	/* Each server. */
	for (index = 0; index < part->server_count; index++) {
		count = snprintf(text + used, capacity - used, "dns %s\n", part->servers[index]);
		if (count < 0 || (size_t)count >= capacity - used)
			return -1;
		used += (size_t)count;
	}

	/* The search list. */
	if (part->search[0] != '\0') {
		count = snprintf(text + used, capacity - used, "search %s\n", part->search);
		if (count < 0 || (size_t)count >= capacity - used)
			return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Adds what one line of a lease record (without its newline) gives the
 * resolver to a part; a line that is neither "dns" nor "search", and a
 * value that is empty or too long, changes nothing.
 */
void
resolvconf_part_line(
	struct resolvconf_part *part,
	const char *line)
{
	size_t length;
	int differs;

	/* A server, while there is room. */
	differs = strncmp(line, "dns ", 4);
	if (differs == 0) {
		length = strlen(line + 4);
		if (length == 0U || length >= RESOLVCONF_SERVER_TEXT)
			return;
		if (part->server_count >= RESOLVCONF_SERVERS)
			return;

		memcpy(part->servers[part->server_count], line + 4, length + 1U);
		part->server_count++;
		return;
	}

	/* The search list. */
	differs = strncmp(line, "search ", 7);
	if (differs != 0)
		return;
	length = strlen(line + 7);
	if (length < sizeof(part->search))
		memcpy(part->search, line + 7, length + 1U);
}

/* Tells whether a part gives nothing: no server and no search domain. */
int
resolvconf_part_empty(
	const struct resolvconf_part *part)
{
	/* Empty only when both servers and search are absent. */
	if (part->server_count == 0U && part->search[0] == '\0')
		return 1;

	/* Non-empty. */
	return 0;
}

/* Reads the file's text line by line into its parts. */
static void
resolvconf_read(
	const char *current,
	size_t length,
	struct resolvconf_file *file)
{
	struct resolvconf_span span;
	const char *end;
	size_t offset;
	unsigned number;

	/* Nothing yet. */
	memset(file, 0, sizeof(*file));

	/* Each line. */
	offset = 0;
	number = 0;
	while (offset < length) {
		end = memchr(current + offset, '\n', length - offset);
		span.offset = offset;
		span.length = length - offset;
		if (end != NULL)
			span.length = (size_t)(end - (current + offset));
		offset += span.length + 1U;

		/* A line longer than the resolver reads is not kept. */
		if (span.length >= RESOLVCONF_FILE_LINE) {
			number++;
			continue;
		}

		/* The first line's comment. */
		if (number == 0U && span.length != 0U && current[span.offset] == '#') {
			file->has_head = 1;
			file->head = span;
			number++;
			continue;
		}

		resolvconf_line(current, span, file);
		number++;
	}
}

/* Sorts one line: a name server, a search or domain line (whose words the last one gives), or another. */
static void
resolvconf_line(
	const char *current,
	struct resolvconf_span span,
	struct resolvconf_file *file)
{
	struct resolvconf_span word;
	const char *text;
	size_t rest;
	size_t used;
	size_t offset;
	int domain;
	int found;
	unsigned index;

	/* A name server: its first word. */
	text = current + span.offset;
	found = resolvconf_keyword(text, span.length, "nameserver", &rest);
	if (found) {
		offset = rest;
		if (!resolvconf_word(text, span.length, &offset, &word) ||
		    word.length >= RESOLVCONF_SERVER_TEXT)
			return;
		if (file->server_count >= RESOLVCONF_LINES)
			return;

		/* Once: a repeated server's line goes. */
		for (index = 0; index < file->server_count; index++) {
			if (strlen(file->servers[index]) == word.length &&
			    memcmp(file->servers[index], text + word.offset, word.length) == 0)
				return;
		}

		memcpy(file->servers[file->server_count], text + word.offset, word.length);
		file->servers[file->server_count][word.length] = '\0';
		file->server_lines[file->server_count++] = span;
		return;
	}

	/* A search or domain line: the last one is the list, and none of them is kept. */
	domain = resolvconf_keyword(text, span.length, "domain", &rest);
	found = domain || resolvconf_keyword(text, span.length, "search", &rest);
	if (found) {
		file->search[0] = '\0';
		used = 0;
		offset = rest;
		while (resolvconf_word(text, span.length, &offset, &word)) {
			if (used + (used != 0U ? 1U : 0U) + word.length >= sizeof(file->search))
				break;
			if (used != 0U)
				file->search[used++] = ' ';
			memcpy(file->search + used, text + word.offset, word.length);
			used += word.length;
			file->search[used] = '\0';
			if (domain)
				break;
		}
		return;
	}

	/* Any other line stays, and says something unless it is blank or a comment. */
	if (file->line_count >= RESOLVCONF_LINES)
		return;
	file->lines[file->line_count++] = span;

	offset = 0;
	while (offset < span.length && (text[offset] == ' ' || text[offset] == '\t'))
		offset++;
	if (offset < span.length && text[offset] != '#' && text[offset] != ';' && text[offset] != '\r')
		file->settings++;
}

/* Tells whether a line starts with a keyword and a blank (or ends there); REST is where its words start. */
static int
resolvconf_keyword(
	const char *text,
	size_t length,
	const char *keyword,
	size_t *rest)
{
	size_t offset;
	size_t size;

	/* Blanks before it. */
	offset = 0;
	while (offset < length && (text[offset] == ' ' || text[offset] == '\t'))
		offset++;

	/* The keyword, then a blank or the end. */
	size = strlen(keyword);
	if (length - offset < size || memcmp(text + offset, keyword, size) != 0)
		return 0;
	offset += size;
	if (offset < length && text[offset] != ' ' && text[offset] != '\t' && text[offset] != '\r')
		return 0;

	/* Succeeded. */
	*rest = offset;
	return 1;
}

/* Gives the next word of a line from OFFSET, up to a blank or a comment; 0 when there is none. */
static int
resolvconf_word(
	const char *text,
	size_t length,
	size_t *offset,
	struct resolvconf_span *word)
{
	size_t start;

	/* Blanks before it. */
	start = *offset;
	while (start < length && (text[start] == ' ' || text[start] == '\t' || text[start] == '\r'))
		start++;

	/* None: the end, or a comment. */
	if (start >= length || text[start] == '#' || text[start] == ';')
		return 0;

	/* The word. */
	word->offset = start;
	while (start < length && text[start] != ' ' && text[start] != '\t' && text[start] != '\r' &&
	    text[start] != '#')
		start++;
	word->length = start - word->offset;
	*offset = start;

	/* Succeeded. */
	return 1;
}

/* Tells whether two domains are the same: letters' case and one ending dot aside. */
static int
resolvconf_same_domain(
	const char *a,
	size_t a_length,
	const char *b,
	size_t b_length)
{
	/* Without an ending dot. */
	if (a_length != 0U && a[a_length - 1U] == '.')
		a_length--;
	if (b_length != 0U && b[b_length - 1U] == '.')
		b_length--;

	/* The same letters. */
	if (a_length == b_length && strncasecmp(a, b, a_length) == 0)
		return 1;

	/* Different domains. */
	return 0;
}

/* Tells whether a domain is one of a search list's. */
static int
resolvconf_in_search(
	const char *search,
	const char *name,
	size_t length)
{
	struct resolvconf_span word;
	size_t offset;
	size_t size;

	/* Each word. */
	offset = 0;
	size = strlen(search);
	while (resolvconf_word(search, size, &offset, &word)) {
		if (resolvconf_same_domain(search + word.offset, word.length, name, length))
			return 1;
	}

	/* Not there. */
	return 0;
}

/* Tells whether a domain is in any of the parts' search lists. */
static int
resolvconf_in_parts(
	const struct resolvconf_part *parts,
	unsigned count,
	const char *name,
	size_t length)
{
	unsigned index;

	/* Each part. */
	for (index = 0; index < count; index++) {
		if (resolvconf_in_search(parts[index].search, name, length))
			return 1;
	}

	/* None. */
	return 0;
}

/* Tells whether a server is one of a part's. */
static int
resolvconf_server_listed(
	const struct resolvconf_part *part,
	const char *text)
{
	unsigned index;

	/* None in no part. */
	if (part == NULL)
		return 0;

	/* Each. */
	for (index = 0; index < part->server_count; index++) {
		if (strcmp(part->servers[index], text) == 0)
			return 1;
	}

	/* Not there. */
	return 0;
}

/* Tells whether a server is one the writer put there before. */
static int
resolvconf_server_before(
	const struct resolvconf_change *change,
	const char *text)
{
	unsigned index;

	/* Each part. */
	for (index = 0; index < change->before_count; index++) {
		if (resolvconf_server_listed(&change->before[index], text))
			return 1;
	}

	/* None. */
	return 0;
}

/*
 * Adds a domain to the search list unless it is there, contains control
 * characters or whitespace, the list has six, or the line would be longer
 * than RESOLVCONF_LINE with its newline.
 */
static void
resolvconf_add_domain(
	struct resolvconf_domains *domains,
	const char *name,
	size_t length,
	int writer)
{
	unsigned index;
	size_t pos;
	unsigned char character;
	int same;

	/* Without an ending dot. */
	if (length != 0U && name[length - 1U] == '.')
		length--;
	if (length == 0U)
		return;

	/* Rejects whitespace or control characters that could break the line format. */
	for (pos = 0; pos < length; pos++) {
		character = (unsigned char)name[pos];
		if (character <= 0x20U || character == 0x7fU)
			return;
	}

	/* Once. */
	for (index = 0; index < domains->count; index++) {
		same = resolvconf_same_domain(domains->names[index],
					      strlen(domains->names[index]),
					      name,
					      length);
		if (same)
			return;
	}

	/* Six at most, and only one that fits the line. */
	if (domains->count >= RESOLVCONF_DOMAINS)
		return;
	if (domains->line + 1U + length + 1U > RESOLVCONF_LINE)
		return;

	/* Added. */
	memcpy(domains->names[domains->count], name, length);
	domains->names[domains->count][length] = '\0';
	domains->writer[domains->count] = writer;
	domains->count++;
	domains->line += 1U + length;
}

/* Adds a server unless it is invalid, already there, or three are listed. */
static void
resolvconf_add_server(
	struct resolvconf_servers *servers,
	const char *text,
	const struct resolvconf_span *line,
	int writer)
{
	unsigned index;
	size_t pos;
	unsigned char character;

	/* Rejects empty or malformed server text when building a new line. */
	if (line == NULL) {
		if (text[0] == '\0')
			return;

		for (pos = 0; text[pos] != '\0'; pos++) {
			character = (unsigned char)text[pos];
			if (character <= 0x20U || character == 0x7fU)
				return;
		}
	}

	/* Once, three at most. */
	for (index = 0; index < servers->count; index++) {
		if (strcmp(servers->text[index], text) == 0)
			return;
	}
	if (servers->count >= RESOLVCONF_SERVERS)
		return;

	/* Its own line, or one made for it. */
	(void)snprintf(servers->text[servers->count], RESOLVCONF_SERVER_TEXT, "%s", text);
	servers->made[servers->count] = line == NULL;
	if (line != NULL)
		servers->line[servers->count] = *line;
	servers->writer[servers->count] = writer;
	servers->count++;
}

/*
 * The servers to write: the file's, without the writer's of before that it
 * does not give now, and the writer's now, before them (FIRST) or after.
 */
static void
resolvconf_make_servers(
	const struct resolvconf_file *file,
	const struct resolvconf_change *change,
	struct resolvconf_servers *servers)
{
	const struct resolvconf_part *after;
	unsigned index;
	unsigned prior;
	int given;
	int before;
	int listed;

	/* Nothing yet. */
	memset(servers, 0, sizeof(*servers));
	after = change->after;

	/* The writer's first. */
	if (change->place == RESOLVCONF_FIRST && after != NULL) {
		for (index = 0; index < after->server_count; index++)
			resolvconf_add_server(servers, after->servers[index], NULL, 1);
	}

	/* The file's: one the writer gave before and does not give now goes; one it gives stays its own. */
	for (index = 0; index < file->server_count; index++) {
		given = resolvconf_server_listed(after, file->servers[index]);
		before = resolvconf_server_before(change, file->servers[index]);
		if (before && !given)
			continue;

		resolvconf_add_server(servers,
				      file->servers[index],
				      &file->server_lines[index],
				      given && before);
	}

	/* The writer's after them: those the file does not list. */
	if (change->place == RESOLVCONF_AFTER && after != NULL) {
		for (index = 0; index < after->server_count; index++) {
			listed = 0;
			for (prior = 0; prior < file->server_count; prior++) {
				if (strcmp(file->servers[prior], after->servers[index]) == 0)
					listed = 1;
			}
			if (!listed)
				resolvconf_add_server(servers, after->servers[index], NULL, 1);
		}
	}
}

/*
 * The search list to write: the file's, without the writer's domains of
 * before that it does not give now, and the writer's now, before them
 * (FIRST) or after.
 */
static void
resolvconf_make_domains(
	const struct resolvconf_file *file,
	const struct resolvconf_change *change,
	struct resolvconf_domains *domains)
{
	struct resolvconf_span word;
	const char *search;
	const char *name;
	size_t offset;
	size_t size;
	int given;
	int before;

	/* Nothing yet: the line has its keyword and its newline. */
	memset(domains, 0, sizeof(*domains));
	domains->line = 6U;
	search = change->after != NULL ? change->after->search : "";

	/* The writer's first. */
	offset = 0;
	size = strlen(search);
	while (change->place == RESOLVCONF_FIRST && resolvconf_word(search, size, &offset, &word))
		resolvconf_add_domain(domains, search + word.offset, word.length, 1);

	/* The file's: one the writer gave before and does not give now goes; one it gives stays its own. */
	offset = 0;
	size = strlen(file->search);
	while (resolvconf_word(file->search, size, &offset, &word)) {
		name = file->search + word.offset;
		given = resolvconf_in_search(search, name, word.length);
		before = resolvconf_in_parts(change->before, change->before_count, name, word.length);
		if (before && !given)
			continue;

		resolvconf_add_domain(domains, name, word.length, given && before);
	}

	/* The writer's after them: those the file does not list. */
	offset = 0;
	size = strlen(search);
	while (change->place == RESOLVCONF_AFTER && resolvconf_word(search, size, &offset, &word)) {
		if (!resolvconf_in_search(file->search, search + word.offset, word.length))
			resolvconf_add_domain(domains, search + word.offset, word.length, 1);
	}
}

/* Puts text at the end of the output; 0, or -1 when it does not fit. */
static int
resolvconf_put(
	char *output,
	size_t capacity,
	size_t *used,
	const char *text,
	size_t length)
{
	/* Room for it and the ending NUL. */
	if (length >= capacity - *used)
		return -1;

	memcpy(output + *used, text, length);
	*used += length;
	output[*used] = '\0';

	/* Succeeded. */
	return 0;
}
