/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Public Suffix List's rules (net/psl.h), searched in the table of
 * psl-table.c.  A rule's text there starts with its kind: ' ' for a plain
 * rule, '*' for a wildcard rule (the domain after the "*."), '!' for an
 * exception rule; the rules are sorted in byte order.
 *
 * The algorithm is the list's: of the rules that match a domain, an
 * exception rule prevails (its suffix is the rule less its first label),
 * else the rule with the most labels does, else the domain's last label is
 * the suffix.
 */

#include "net/psl.h"

#include <string.h>

/* The longest domain a name can be, and the room a rule's key needs (the kind and a domain). */
#define PSL_DOMAIN_MAX	253U
#define PSL_KEY_MAX	(PSL_DOMAIN_MAX + 2U)

static int psl_has_rule(char kind, const char *domain, size_t length);

/* Tells whether the table holds a rule of a kind and a domain (the domain is length bytes of the text). */
static int
psl_has_rule(
	char kind,
	const char *domain,
	size_t length)
{
	char key[PSL_KEY_MAX + 1U];
	size_t low;
	size_t high;
	size_t middle;
	int order;

	/* The key as the table writes a rule. */
	if (length > PSL_DOMAIN_MAX)
		return 0;
	key[0] = kind;
	memcpy(key + 1, domain, length);
	key[length + 1U] = '\0';

	/* A binary search over the offsets. */
	low = 0;
	high = net_psl_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		order = strcmp(key, net_psl_text + net_psl_offsets[middle]);
		if (order == 0)
			return 1;
		if (order < 0)
			high = middle;
		else
			low = middle + 1U;
	}

	/* No such rule. */
	return 0;
}

/* Counts the labels of the public suffix of a domain. */
size_t
net_psl_suffix_labels(
	const char *domain)
{
	size_t starts[PSL_DOMAIN_MAX / 2U + 2U];
	const char *rest;
	size_t length;
	size_t labels;
	size_t found;
	size_t count;
	size_t index;
	size_t from;

	/* A domain has a label at least, and none of them is empty. */
	length = strlen(domain);
	if (length == 0 || length > PSL_DOMAIN_MAX || domain[0] == '.' || domain[length - 1U] == '.')
		return 0;
	labels = 1;
	starts[0] = 0;
	for (index = 0; index < length; index++) {
		if (domain[index] != '.')
			continue;
		if (domain[index + 1U] == '.')
			return 0;
		starts[labels++] = index + 1U;
	}

	/* Each suffix of the domain, from its last label up, against the rules that could match it. */
	found = 1;
	for (count = 1; count <= labels; count++) {
		from = starts[labels - count];

		/* An exception rule prevails over every other: the suffix is one label less. */
		if (psl_has_rule('!', domain + from, length - from))
			return count - 1U;

		/* A plain rule of these labels. */
		if (count > found && psl_has_rule(' ', domain + from, length - from))
			found = count;

		/* A wildcard rule matches the suffix of the labels after its first. */
		if (count > found && count >= 2U) {
			rest = domain + starts[labels - count + 1U];
			if (psl_has_rule('*', rest, length - starts[labels - count + 1U]))
				found = count;
		}
	}
	return found;
}

/* HTML's "is a registrable domain suffix of or is equal to". */
int
net_psl_registrable_suffix(
	const char *suffix,
	const char *host)
{
	size_t suffix_length;
	size_t host_length;
	size_t host_labels;
	size_t suffix_labels;
	size_t public_labels;
	size_t index;

	/* The suffix is a domain, and it is the host itself or a suffix of it after a dot. */
	suffix_length = strlen(suffix);
	host_length = strlen(host);
	if (suffix_length == 0 || host_length == 0)
		return 0;
	if (suffix_length == host_length)
		return strcmp(suffix, host) == 0;
	if (suffix_length > host_length)
		return 0;
	if (host[host_length - suffix_length - 1U] != '.' || memcmp(host + host_length - suffix_length, suffix, suffix_length) != 0)
		return 0;

	/* It has a label more than the host's public suffix. */
	public_labels = net_psl_suffix_labels(host);
	if (public_labels == 0)
		return 0;
	suffix_labels = 1;
	for (index = 0; index < suffix_length; index++) {
		if (suffix[index] == '.')
			suffix_labels++;
	}
	host_labels = suffix_labels;
	for (index = 0; index < host_length - suffix_length; index++) {
		if (host[index] == '.')
			host_labels++;
	}
	if (host_labels < public_labels)
		return 0;
	return suffix_labels > public_labels;
}

/* The registrable domain of a domain. */
const char *
net_psl_registrable_domain(
	const char *domain)
{
	const char *cursor;
	size_t public_labels;
	size_t labels;
	size_t index;

	/* The labels of the domain, and how many the public suffix and one more make. */
	public_labels = net_psl_suffix_labels(domain);
	if (public_labels == 0)
		return NULL;
	labels = 1;
	for (index = 0; domain[index] != '\0'; index++) {
		if (domain[index] == '.')
			labels++;
	}
	if (labels <= public_labels)
		return NULL;

	/* Where the last public_labels + 1 labels start. */
	cursor = domain;
	for (index = labels - (public_labels + 1U); index > 0; index--)
		cursor = strchr(cursor, '.') + 1;
	return cursor;
}
