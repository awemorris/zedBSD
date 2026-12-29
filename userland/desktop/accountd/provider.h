/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Online account providers and their local client identifiers.
 *
 * The endpoints and scopes of each service live in a single constant table
 * (provider-table.c in the daemon, or a test table in host tests); no setting
 * file, command-line option or environment variable replaces a service's host
 * or path.  The setting file (account-providers.conf(5)) holds only the
 * client identifiers and Google's client secret.
 */

#ifndef ACCOUNTD_PROVIDER_H
#define ACCOUNTD_PROVIDER_H

#include "userland/desktop/paths.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The default path of the providers' setting file. */
#define AC_PROVIDERS_CONF	KEILAND_SYSCONFDIR "/keiland/account-providers.conf"

/* The prefix a Microsoft Graph scope is written with when fully qualified. */
#define AC_MS_GRAPH_PREFIX	"https://graph.microsoft.com/"

/* The longest client identifier or client secret value accepted from the file. */
#define AC_CLIENT_VALUE_MAX	256U

/*
 * One HTTPS endpoint of a service.  When ca_file is NULL the system's default
 * trust store is used; host tests set ca_file to their own CA file.
 */
struct ac_endpoint {
	const char *host;
	unsigned port;
	const char *path;
	const char *ca_file;
};

/*
 * Constant settings for one OAuth service.  profile.host is NULL when the
 * user's address and name come from the id_token alone.  send_secret is 1 only
 * for services that accept a client secret on native-application token
 * requests.
 */
struct ac_provider {
	unsigned service;
	const char *display;
	struct ac_endpoint authorize;
	struct ac_endpoint token;
	struct ac_endpoint profile;	/* profile.host NULL: from the id_token */
	const char *redirect_host;
	const char *redirect_path;	/* "localhost", "/microsoft"; "127.0.0.1", "" */
	const char *scope_always;
	const char *scope_mail;
	const char *scope_calendar;
	const char *scope_storage;
	int scope_in_refresh;
	int select_account;
	int send_secret;
	const char *response_mode;	/* "query", or NULL when the service has no such parameter */
	const char *admin_path;		/* where an administrator approves the program, or NULL */
};

/* The table of providers compiled into the program (provider-table.c or a test table). */
extern const struct ac_provider ac_providers[];
extern const unsigned ac_provider_count;

/* The Apple IMAP endpoint used to verify app-specific passwords (provider-table.c or a test table). */
extern const struct ac_endpoint ac_apple_imap;

/*
 * The local client identifier (and optional client secret) read from
 * account-providers.conf for one service.  Wiped by the caller after use.
 */
struct ac_client {
	char id[257];
	char secret[257];
};

/* Sets the providers' setting file path from the daemon's -P option (NULL keeps the default). */
void ac_providers_set_path(const char *path);

/* Returns the configured providers' setting file path. */
const char *ac_providers_path(void);

/* Finds a provider entry by KL_ONLINE_SERVICE_* number, or returns NULL. */
const struct ac_provider *ac_provider_find(unsigned service);

/* Returns the bitmask of KL_ONLINE_USE_* uses completely covered by scopes for provider. */
unsigned ac_uses_of_scopes(const struct ac_provider *provider, const char *scopes);

/* Reads the client identifier (and secret when used) for a service: 0, ENOENT when not set up, or errno. */
int ac_client_read(const char *path, unsigned service, struct ac_client *client);

#ifdef __cplusplus
}
#endif

#endif
