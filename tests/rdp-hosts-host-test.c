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
	    memcmp(&written, &read_back, sizeof(written)) != 0) {
		fprintf(stderr, "rdp-hosts: the list read back differs\n");
		return 1;
	}
	free(text);

	/* Succeeded: the list survived the trip. */
	return 0;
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
