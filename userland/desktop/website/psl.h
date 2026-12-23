/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Public Suffix List (psl.c): which part of a domain is a public suffix
 * ("com", "co.uk", "github.io"), the part below which anyone may register
 * a name.  The rules are the committed table of psl-table.c, made from
 * Mozilla's list by gen-psl.py.  The browser's engine and the system's
 * security key dialog both build these files.
 *
 * A domain is ASCII, in lower case, without a trailing dot (as the URL
 * parser gives a host).
 */

#ifndef KEILAND_WEBSITE_PSL_H
#define KEILAND_WEBSITE_PSL_H

#include <stddef.h>
#include <stdint.h>

/* The rules of the list (psl-table.c): the text of them, the offset of each in it, and how many there are. */
extern const char *const net_psl_text;
extern const uint32_t net_psl_offsets[];
extern const size_t net_psl_count;

/*
 * Counts the labels of the public suffix of a domain ("example.co.uk" has
 * 2, "www.ck" has 1 as an exception of "*.ck", and a name no rule knows has
 * 1: its last label).  Returns 0 for a text that is no domain (empty, with
 * an empty label, or longer than 253 bytes).
 */
size_t net_psl_suffix_labels(const char *domain);

/*
 * HTML's "is a registrable domain suffix of or is equal to": returns 1
 * when suffix is the domain host itself, or a suffix of it that starts
 * after a dot and has a label more than the public suffix of host (so the
 * suffix is not a public suffix and is not shorter than the registrable
 * domain), and 0 otherwise.  Both are ASCII domains.
 */
int net_psl_registrable_suffix(const char *suffix, const char *host);

/*
 * The registrable domain of a domain (its public suffix and the label
 * before it): a pointer into domain, or NULL when the domain is a public
 * suffix itself or no domain.
 */
const char *net_psl_registrable_domain(const char *domain);

#endif
