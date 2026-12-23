/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of which relying party's ID and appid a page of a host may use
 * (bind/webauthn-rules.h).  The web engine and the system's security key
 * dialog both build this file, so it depends on nothing of the engine's.
 */

#include "bind/webauthn-rules.h"
#include "net/psl.h"

#include <string.h>

/* The longest host of an appid the rules look at, its NUL included. */
#define WEBAUTHN_APPID_HOST_SIZE	256U

/* Tells whether a relying party's ID is usable by a host. */
int
webauthn_rp_id_valid(
	const char *rp_id,
	const char *host)
{
	int domain;
	int suffix;

	/* Both are domains, not addresses. */
	domain = webauthn_host_is_domain(host);
	if (!domain)
		return 0;
	domain = webauthn_host_is_domain(rp_id);
	if (!domain)
		return 0;

	/* The ID is the host, or a registrable domain suffix of it. */
	suffix = net_psl_registrable_suffix(rp_id, host);
	if (!suffix)
		return 0;

	/* Succeeded: the host may use the ID. */
	return 1;
}

/* The registrable domain of a host. */
const char *
webauthn_registrable_domain(
	const char *host)
{
	size_t public_labels;
	size_t labels;
	size_t index;
	const char *cursor;

	/* The labels of the host's public suffix; a text that is no domain has none. */
	public_labels = net_psl_suffix_labels(host);
	if (public_labels == 0)
		return NULL;

	/* The labels of the whole host. */
	labels = 1;
	for (index = 0; host[index] != '\0'; index++) {
		if (host[index] == '.')
			labels++;
	}

	/* A public suffix has no registrable domain. */
	if (labels <= public_labels)
		return NULL;

	/* The place where the last public_labels + 1 labels start. */
	cursor = host;
	for (index = labels - (public_labels + 1U); index > 0; index--)
		cursor = strchr(cursor, '.') + 1;

	/* Succeeded: the registrable domain, in the host's own text. */
	return cursor;
}

/* Tells whether an appid is allowed for a page. */
int
webauthn_appid_allowed(
	const char *appid,
	const char *origin_host,
	const char *rp_id)
{
	static const char prefix[] = "https://";
	static const char google_origins[] = "https://www.gstatic.com/securitykey/origins.json";
	const char *host;
	const char *end;
	const char *own;
	const char *other;
	char name[WEBAUTHN_APPID_HOST_SIZE];
	size_t length;
	int differs;
	int domain;

	/* An appid is an https URL. */
	differs = strncmp(appid, prefix, sizeof(prefix) - 1U);
	if (differs != 0)
		return 0;

	/* Google's list of origins serves its own relying party. */
	differs = strcmp(appid, google_origins);
	if (differs == 0) {
		differs = strcmp(rp_id, "google.com");
		if (differs == 0)
			return 1;
	}

	/* The URL's host ends at a port, a path, a query or a fragment. */
	host = appid + sizeof(prefix) - 1U;
	end = host;
	while (*end != '\0' &&
	       *end != '/' &&
	       *end != ':' &&
	       *end != '?' &&
	       *end != '#')
		end++;
	length = (size_t)(end - host);
	if (length == 0 || length >= sizeof(name))
		return 0;
	memcpy(name, host, length);
	name[length] = '\0';

	/* The appid's host and the page's are domains. */
	domain = webauthn_host_is_domain(name);
	if (!domain)
		return 0;
	domain = webauthn_host_is_domain(origin_host);
	if (!domain)
		return 0;

	/* The page's own host. */
	differs = strcmp(name, origin_host);
	if (differs == 0)
		return 1;

	/* Otherwise the same registrable domain as the page's, which both must have. */
	own = webauthn_registrable_domain(origin_host);
	if (own == NULL)
		return 0;
	other = webauthn_registrable_domain(name);
	if (other == NULL)
		return 0;
	differs = strcmp(own, other);
	if (differs != 0)
		return 0;

	/* Succeeded: the page may use the appid. */
	return 1;
}

/* Tells whether a host is a domain. */
int
webauthn_host_is_domain(
	const char *host)
{
	const char *last;
	size_t length;
	size_t index;
	int numeric;
	char byte;

	/* A domain is some text that neither starts nor ends with a dot. */
	length = strlen(host);
	if (length == 0)
		return 0;
	if (host[0] == '.' || host[length - 1U] == '.')
		return 0;

	/* It has only the characters of a host, and no empty label. */
	for (index = 0; index < length; index++) {
		byte = host[index];
		if (!((byte >= 'a' && byte <= 'z') ||
		      (byte >= '0' && byte <= '9') ||
		      byte == '-' ||
		      byte == '.' ||
		      byte == '_'))
			return 0;
		if (byte == '.' && host[index + 1U] == '.')
			return 0;
	}

	/* The last label, after the last dot. */
	last = strrchr(host, '.');
	if (last == NULL)
		last = host;
	else
		last++;

	/* A last label of digits only makes an IPv4 address (the URL standard's "ends in a number"). */
	numeric = 1;
	for (index = 0; last[index] != '\0'; index++) {
		if (last[index] < '0' || last[index] > '9')
			numeric = 0;
	}
	if (numeric)
		return 0;

	/* Succeeded: a domain. */
	return 1;
}
