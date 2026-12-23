/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of which relying party's ID and appid a page of a host may use
 * (webauthn-rules.c).  They need the C library and the Public Suffix List
 * (psl.h) alone, so that the web engine and the system's security key
 * dialog check with the same code.  Hosts and IDs are ASCII, in lower case,
 * as the URL parser gives a host.  Each is a function of its arguments: no
 * state is kept and no memory is taken.
 */

#ifndef KEILAND_WEBSITE_WEBAUTHN_RULES_H
#define KEILAND_WEBSITE_WEBAUTHN_RULES_H

/*
 * Tells whether a relying party's ID may be used by a page of the host: the
 * host is a domain (not an IP address), and the ID is the host or a
 * registrable domain suffix of it (psl.h).  Both are ASCII; the ID
 * must be in lower case.  Returns 1 or 0.
 */
int webauthn_rp_id_valid(const char *rp_id, const char *host);

/*
 * The registrable domain of a host (the public suffix and the label before it): a pointer into host, or NULL when the
 * host is a public suffix itself.
 */
const char *webauthn_registrable_domain(const char *host);

/*
 * Tells whether the page of an origin may use an appid (a URL): it is an https URL of a host of the origin host's
 * registrable domain, or the list of origins Google serves at https://www.gstatic.com/securitykey/origins.json for a
 * relying party google.com (the exception Chrome makes).  origin_host is the page's host, rp_id the relying party's ID.
 * Returns 1 or 0.
 */
int webauthn_appid_allowed(const char *appid, const char *origin_host, const char *rp_id);

/* Tells whether a host is a domain: not empty, not an IP address (an IPv4 address, or an IPv6 one in brackets), only the characters of a host. */
int webauthn_host_is_domain(const char *host);

#endif
