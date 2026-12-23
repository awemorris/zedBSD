/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of a security key request that come before its dialog shows
 * (key-rules.c): the origin's form, and whether the relying party's ID and
 * the appid are ones its host may use (website/webauthn-rules.h, which
 * the web engine checks with too).  A request that does not pass ends as
 * invalid, with nothing shown.
 */

#ifndef KWL_KEY_RULES_H
#define KWL_KEY_RULES_H

#include "userland/desktop/wayland/key-client-data.h"

#include <stddef.h>

/* The room of a host, its NUL included (a domain has at most 253 bytes). */
#define KWL_KEY_HOST_SIZE		254U

/* The most bytes of an appid. */
#define KWL_KEY_APPID_MAX		1024U

/*
 * Takes an origin apart: "https://host" or "https://host:port" ("http" for
 * localhost and *.localhost only), the host a domain in lower case ASCII (no
 * IP address, no trailing dot), and nothing else: no user, path, query or
 * fragment.  Returns 0 with the host in host (size bytes) and, when https is
 * not NULL, *https set to 1 for https and 0 for http; EINVAL for another
 * text or a host that does not fit.
 */
int kwl_key_origin_host(const char *origin, char *host, size_t size, unsigned *https);

/*
 * Checks a request of an operation (KWL_KEY_GET or KWL_KEY_CREATE) against
 * its client data: the origin, and the top origin when there is one, are
 * origins; rp_id is the origin's host or a registrable domain suffix of it;
 * an appid (NULL: none) comes with a get, from an https origin, and is one
 * that origin may use.  Returns 0 or EINVAL.
 */
int kwl_key_request_check(const struct kwl_key_client_data *client_data, unsigned operation, const char *rp_id, const char *appid);

#endif
