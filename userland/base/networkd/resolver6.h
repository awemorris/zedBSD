/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The RDNSS servers and the DNSSL search domains in resolv.conf: networkd
 * puts those the Router Advertisements gave after what the file lists and
 * takes out those it put there and no longer wants, by the rule every
 * writer of the file keeps (net/resolvconf.h).  Pure: the host tests
 * build this file alone with net/resolvconf.c.
 */

#ifndef NETWORKD_RESOLVER6_H
#define NETWORKD_RESOLVER6_H

#include "userland/base/net/resolvconf.h"

#include <stddef.h>

/* The most servers resolv.conf lists, and the longest server's text (with a zone). */
#define RESOLVER6_SERVERS	RESOLVCONF_SERVERS
#define RESOLVER6_SERVER_TEXT	RESOLVCONF_SERVER_TEXT

int resolver6_update(const char *current, size_t length, const struct resolvconf_part *wanted,
    char *output, size_t capacity);
int resolver6_merge(const char *current, size_t length, const struct resolvconf_part *owned,
    const struct resolvconf_part *wanted, char *output, size_t capacity, struct resolvconf_part *now_owned);

#endif
