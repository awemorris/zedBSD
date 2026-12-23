/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of a security key request before its dialog shows
 * (key-rules.h).  The origin's form is read here; whether its host may use
 * the relying party's ID and the appid is decided by the rules the web
 * engine uses too (website/webauthn-rules.c), over the Public Suffix
 * List.  The texts come from a client and are not trusted.
 */

#include "userland/desktop/wayland/key-rules.h"
#include "userland/desktop/website/webauthn-rules.h"

#include <errno.h>
#include <string.h>

static int rules_origin(const char *origin, char *host, size_t size, unsigned *https);
static int rules_shown_origin(const char *text);
static int rules_port(const char *text);
static int rules_localhost(const char *host);

/* Takes an origin apart. */
int
kwl_key_origin_host(
	const char *origin,
	char *host,
	size_t size,
	unsigned *https)
{
	int error;

	/* A refused origin leaves no host. */
	error = rules_origin(origin, host, size, https);
	if (error != 0) {
		if (size != 0)
			host[0] = '\0';
		return error;
	}

	/* Succeeded: host holds the origin's host. */
	return 0;
}

/* Reads the top origin of a frame of another origin. */
int
kwl_key_top_origin(
	const char *top_origin,
	unsigned *kind)
{
	unsigned char byte;
	size_t length;
	int origin;

	/* A refused text has no kind. */
	*kind = 0U;
	if (top_origin == NULL)
		return EINVAL;

	/* Only a control or non-ASCII byte, and a text too long, are refused (checked as they come, so that nothing is read past the limit). */
	for (length = 0; top_origin[length] != '\0'; length++) {
		if (length >= KWL_KEY_ORIGIN_SIZE - 1U)
			return EINVAL;
		byte = (unsigned char)top_origin[length];
		if (byte < 0x20U || byte >= 0x7fU)
			return EINVAL;
	}

	/* Only an origin's form is worth showing; the rest cannot be told. */
	origin = rules_shown_origin(top_origin);
	if (origin) {
		*kind = KWL_KEY_TOP_ORIGIN;
	} else {
		*kind = KWL_KEY_TOP_UNKNOWN;
	}

	/* Succeeded: the text may be taken, and its kind tells what to show. */
	return 0;
}

/* Checks a request against its client data. */
int
kwl_key_request_check(
	const struct kwl_key_client_data *client_data,
	unsigned operation,
	const char *rp_id,
	const char *appid)
{
	char host[KWL_KEY_HOST_SIZE];
	unsigned top_kind;
	unsigned https;
	size_t length;
	int valid;
	int error;

	/* An operation the dialog serves, for a relying party. */
	if (operation != KWL_KEY_GET && operation != KWL_KEY_CREATE)
		return EINVAL;
	if (rp_id == NULL)
		return EINVAL;

	/* The embedding page's origin is only shown, so it is taken loosely. */
	if (client_data->has_top_origin != 0) {
		error = kwl_key_top_origin(client_data->top_origin, &top_kind);
		if (error != 0)
			return error;
	}

	/* The page's origin, and the relying party's ID its host may use. */
	error = kwl_key_origin_host(client_data->origin, host, sizeof(host), &https);
	if (error != 0)
		return error;
	valid = webauthn_rp_id_valid(rp_id, host);
	if (!valid)
		return EINVAL;

	/* Without an appid the request is checked. */
	if (appid == NULL)
		return 0;

	/* An appid is an old credential's, for a get from an https page. */
	if (operation != KWL_KEY_GET || https == 0)
		return EINVAL;
	length = strlen(appid);
	if (length > KWL_KEY_APPID_MAX)
		return EINVAL;
	valid = webauthn_appid_allowed(appid, host, rp_id);
	if (!valid)
		return EINVAL;

	/* Succeeded: the request may show its dialog. */
	return 0;
}

/* Reads an origin's scheme, host and port; only the whole of the form is taken. */
static int
rules_origin(
	const char *origin,
	char *host,
	size_t size,
	unsigned *https)
{
	const char *rest;
	size_t length;
	unsigned secure;
	int differs;
	int valid;
	int error;

	/* The scheme, in lower case as an origin is serialized. */
	if (origin == NULL)
		return EINVAL;
	secure = 0;
	rest = NULL;
	differs = strncmp(origin, "https://", 8U);
	if (differs == 0) {
		secure = 1U;
		rest = origin + 8;
	} else {
		differs = strncmp(origin, "http://", 7U);
		if (differs == 0)
			rest = origin + 7;
	}
	if (rest == NULL)
		return EINVAL;

	/* The host runs up to a port or the end. */
	length = strcspn(rest, ":");
	if (length == 0 || length >= size || length >= KWL_KEY_HOST_SIZE)
		return EINVAL;
	memcpy(host, rest, length);
	host[length] = '\0';

	/* A domain: a user, a path, a query, an upper case or non-ASCII letter or an address is none of its characters. */
	valid = webauthn_host_is_domain(host);
	if (!valid)
		return EINVAL;

	/* Nothing but a port may follow. */
	if (rest[length] == ':') {
		error = rules_port(rest + length + 1U);
		if (error != 0)
			return error;
	}

	/* Without TLS only the machine's own names are secure. */
	if (secure == 0) {
		valid = rules_localhost(host);
		if (!valid)
			return EINVAL;
	}

	/* Succeeded: the host, and whether the page came over TLS. */
	if (https != NULL)
		*https = secure;
	return 0;
}

/* Tells whether a text is "scheme://host[:port]", the host a domain, an IPv4 address or a bracketed IPv6 one. */
static int
rules_shown_origin(
	const char *text)
{
	const char *rest;
	size_t scheme;
	size_t host;
	int differs;
	int error;

	/* A scheme in lower case, starting with a letter, then "://". */
	if (text[0] < 'a' || text[0] > 'z')
		return 0;
	scheme = strspn(text, "abcdefghijklmnopqrstuvwxyz0123456789+-.");
	differs = strncmp(text + scheme, "://", 3U);
	if (differs != 0)
		return 0;
	rest = text + scheme + 3U;

	/* The host: an IPv6 address in brackets, or the characters of a domain or an IPv4 address. */
	if (rest[0] == '[') {
		host = strspn(rest + 1, "0123456789abcdef:.");
		if (host == 0 || rest[host + 1U] != ']')
			return 0;
		host += 2U;
	} else {
		host = strspn(rest, "abcdefghijklmnopqrstuvwxyz0123456789-._");
		if (host == 0)
			return 0;
	}

	/* Nothing but a port may follow. */
	if (rest[host] != '\0') {
		if (rest[host] != ':')
			return 0;
		error = rules_port(rest + host + 1U);
		if (error != 0)
			return 0;
	}

	/* Succeeded: an origin. */
	return 1;
}

/* Reads a port: a number up to 65535 written without a leading zero, and nothing after it. */
static int
rules_port(
	const char *text)
{
	unsigned long port;
	size_t index;

	/* A digit at least, and no leading zero before others. */
	if (text[0] == '\0')
		return EINVAL;
	if (text[0] == '0' && text[1] != '\0')
		return EINVAL;

	/* Digits only, within a port's range (checked as they come, so that nothing overflows). */
	port = 0;
	for (index = 0; text[index] != '\0'; index++) {
		if (text[index] < '0' || text[index] > '9')
			return EINVAL;
		port = port * 10UL + (unsigned long)(text[index] - '0');
		if (port > 65535UL)
			return EINVAL;
	}

	/* Succeeded: a port. */
	return 0;
}

/* Tells whether a host names the machine itself: localhost, or a name under it. */
static int
rules_localhost(
	const char *host)
{
	static const char suffix[] = ".localhost";
	size_t length;
	int differs;

	/* The name itself. */
	differs = strcmp(host, "localhost");
	if (differs == 0)
		return 1;

	/* A name that ends with .localhost. */
	length = strlen(host);
	if (length <= sizeof(suffix) - 1U)
		return 0;
	differs = strcmp(host + length - (sizeof(suffix) - 1U), suffix);
	if (differs != 0)
		return 0;

	/* A subdomain of the machine's own name. */
	return 1;
}
