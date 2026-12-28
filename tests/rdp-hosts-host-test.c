/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the RDP host list's text form: a full list of long fields is
 * written whole and reads back the same.
 */

#include "apps/terminal/common/rdp-hosts.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct rdp_host_list written;
static struct rdp_host_list read_back;

static int round_trip(size_t first_length);
static int unended(void);
static int same_entry(const struct rdp_host_entry *a, const struct rdp_host_entry *b);
static void fill(char *field, size_t size, char letter);

/*
 * Writes long lists of many total sizes, and one that is refused.
 */
int
main(
	void)
{
	size_t length;
	char *text;
	size_t size;

	/* Each length of the first host name shifts where the later blocks start. */
	for (length = 1U; length < sizeof(written.entries[0].host_name); length++) {
		if (round_trip(length) != 0)
			return 1;
	}

	/* Fields without an end are cut at their size: the text is that of the longest list. */
	if (unended() != 0)
		return 1;

	/* A list that claims more entries than it holds is refused. */
	written.count = RDP_HOSTS_MAX + 1U;
	if (rdp_hosts_format(&written, &text, &size) != EINVAL) {
		fprintf(stderr, "rdp-hosts: an impossible count was taken\n");
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("rdp-hosts: PASS\n");
	return 0;
}

/* Writes a full list whose first host name has the length, and reads it back. */
static int
round_trip(
	size_t first_length)
{
	struct rdp_host_entry *entry;
	char *text;
	size_t size;
	unsigned i;

	/* Fills every entry with its longest values. */
	memset(&written, 0, sizeof(written));
	written.count = RDP_HOSTS_MAX;
	for (i = 0U; i < RDP_HOSTS_MAX; i++) {
		entry = &written.entries[i];
		fill(entry->name, sizeof(entry->name), (char)('a' + (int)(i % 26U)));
		fill(entry->host_name, sizeof(entry->host_name), 'h');
		fill(entry->user, sizeof(entry->user), 'u');
		fill(entry->domain, sizeof(entry->domain), 'd');
		entry->port = 65535U;
		entry->width = 7680U;
		entry->height = 4320U;
	}
	memset(written.entries[0].host_name + first_length, 0,
	       sizeof(written.entries[0].host_name) - first_length);

	/* Writes the list; the size is that of the text. */
	text = NULL;
	size = 0U;
	if (rdp_hosts_format(&written, &text, &size) != 0 ||
	    strlen(text) != size) {
		fprintf(stderr, "rdp-hosts: the list was not written whole\n");
		return 1;
	}

	/* The text reads back as the same list. */
	if (rdp_hosts_parse(text, size, 3389U, &read_back) != 0 ||
	    read_back.count != written.count) {
		fprintf(stderr, "rdp-hosts: the list was not read back whole\n");
		return 1;
	}
	for (i = 0U; i < RDP_HOSTS_MAX; i++) {
		if (!same_entry(&written.entries[i], &read_back.entries[i])) {
			fprintf(stderr, "rdp-hosts: entry %u read back differs\n", i);
			return 1;
		}
	}
	free(text);

	/* Succeeded: the list survived the trip. */
	return 0;
}

/* Writes a list whose fields have no terminating NUL, and reads it back. */
static int
unended(
	void)
{
	struct rdp_host_entry *entry;
	char *text;
	size_t size;
	unsigned i;

	/* Every byte of every field is a letter. */
	for (i = 0U; i < RDP_HOSTS_MAX; i++) {
		entry = &written.entries[i];
		memset(entry->name, 'n', sizeof(entry->name));
		memset(entry->host_name, 'h', sizeof(entry->host_name));
		memset(entry->user, 'u', sizeof(entry->user));
		memset(entry->domain, 'd', sizeof(entry->domain));
	}

	/* The text ends each field one byte before its size. */
	text = NULL;
	size = 0U;
	if (rdp_hosts_format(&written, &text, &size) != 0 ||
	    rdp_hosts_parse(text, size, 3389U, &read_back) != 0 ||
	    read_back.count != RDP_HOSTS_MAX) {
		fprintf(stderr, "rdp-hosts: a list without ends was not written\n");
		return 1;
	}
	free(text);
	for (i = 0U; i < RDP_HOSTS_MAX; i++) {
		entry = &read_back.entries[i];
		if (strlen(entry->name) != sizeof(entry->name) - 1U ||
		    strlen(entry->host_name) != sizeof(entry->host_name) - 1U ||
		    strlen(entry->user) != sizeof(entry->user) - 1U ||
		    strlen(entry->domain) != sizeof(entry->domain) - 1U) {
			fprintf(stderr, "rdp-hosts: a field without an end was not cut\n");
			return 1;
		}
	}

	/* Succeeded: every field was cut at its size. */
	return 0;
}

/* Returns whether two entries hold the same settings. */
static int
same_entry(
	const struct rdp_host_entry *a,
	const struct rdp_host_entry *b)
{
	return strcmp(a->name, b->name) == 0 &&
	       strcmp(a->host_name, b->host_name) == 0 &&
	       strcmp(a->user, b->user) == 0 &&
	       strcmp(a->domain, b->domain) == 0 && a->port == b->port &&
	       a->width == b->width && a->height == b->height;
}

/* Fills a string field to its full size with one letter. */
static void
fill(
	char *field,
	size_t size,
	char letter)
{
	memset(field, letter, size - 1U);
	field[size - 1U] = '\0';
}
