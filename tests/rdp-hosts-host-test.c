/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the RDP host list's text form: a full list with every field
 * at its longest is written whole and reads back the same.
 */

#include "apps/terminal/common/rdp-hosts.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct rdp_host_list written;
static struct rdp_host_list read_back;

static void fill(char *field, size_t size, char letter);

/*
 * Writes the longest list, reads it back and compares the two.
 */
int
main(
	void)
{
	struct rdp_host_entry *entry;
	char *text;
	size_t size;
	unsigned i;

	/* Fills every entry with its longest values. */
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
