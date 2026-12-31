/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiled-in table of OAuth services and their real endpoints
 * (provider.h).
 *
 * This is the only file in the daemon that contains service host names and
 * endpoint paths.  Host tests link tests/accountd-test-table.c in its place so
 * that no test address enters the installed binary.
 */

#include "provider.h"

#include <stddef.h>

#include <keiland/keiland_online_account.h>

/*
 * Constant table of supported OAuth services, ordered by service number.
 * Microsoft personal and work accounts share the same Microsoft Graph scopes
 * and redirect path but use separate Entra ID tenants ("organizations" and
 * "consumers").  Microsoft native clients must not send a client secret.
 */
const struct ac_provider ac_providers[] = {
	{
		KL_ONLINE_SERVICE_MICROSOFT_WORK,
		"Microsoft 365",
		{ "login.microsoftonline.com", 443U, "/organizations/oauth2/v2.0/authorize", NULL },
		{ "login.microsoftonline.com", 443U, "/organizations/oauth2/v2.0/token", NULL },
		{ "graph.microsoft.com", 443U, "/v1.0/me?$select=displayName,mail,userPrincipalName", NULL },
		"localhost",
		"/microsoft",
		"openid profile offline_access User.Read",
		"Mail.ReadWrite Mail.Send",
		"Calendars.ReadWrite",
		"Files.ReadWrite",
		1,
		1,
		0,
		"query",
		"/organizations/v2.0/adminconsent"
	},
	{
		KL_ONLINE_SERVICE_MICROSOFT_PERSONAL,
		"Outlook.com",
		{ "login.microsoftonline.com", 443U, "/consumers/oauth2/v2.0/authorize", NULL },
		{ "login.microsoftonline.com", 443U, "/consumers/oauth2/v2.0/token", NULL },
		{ "graph.microsoft.com", 443U, "/v1.0/me?$select=displayName,mail,userPrincipalName", NULL },
		"localhost",
		"/microsoft",
		"openid profile offline_access User.Read",
		"Mail.ReadWrite Mail.Send",
		"Calendars.ReadWrite",
		"Files.ReadWrite",
		1,
		1,
		0,
		"query",
		NULL
	},
	{
		KL_ONLINE_SERVICE_GOOGLE,
		"Google",
		{ "accounts.google.com", 443U, "/o/oauth2/v2/auth", NULL },
		{ "oauth2.googleapis.com", 443U, "/token", NULL },
		{ NULL, 0U, NULL, NULL },
		"127.0.0.1",
		"",
		"openid email profile",
		"https://www.googleapis.com/auth/gmail.modify",
		"https://www.googleapis.com/auth/calendar.events https://www.googleapis.com/auth/calendar.calendarlist.readonly",
		"https://www.googleapis.com/auth/drive",
		0,
		0,
		1,
		NULL,
		NULL
	}
};

/*
 * The number of rows in ac_providers.
 */
const unsigned ac_provider_count = (unsigned)(sizeof(ac_providers) / sizeof(ac_providers[0]));

/*
 * The Apple iCloud IMAP endpoint used to verify app-specific passwords over TLS.
 */
const struct ac_endpoint ac_apple_imap = {
	"imap.mail.me.com", 993U, NULL, NULL
};
