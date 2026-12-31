/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Test-only provider table linked in place of provider-table.c when building
 * accountd for host tests against accountd-stub-server.py.
 *
 * AC_TEST_PORT and AC_TEST_CA are supplied at compile time by the test script
 * after starting the loopback stub server on an ephemeral port.
 */

#include "userland/desktop/accountd/provider.h"

#include <stddef.h>

#include <keiland/keiland_online_account.h>

#ifndef AC_TEST_PORT
#define AC_TEST_PORT	443U
#endif

#ifndef AC_TEST_IMAP_PORT
#define AC_TEST_IMAP_PORT	AC_TEST_PORT
#endif

#ifndef AC_TEST_CA
#define AC_TEST_CA	NULL
#endif

/*
 * Loopback provider table mirroring provider-table.c's flags and scopes while
 * directing all token traffic to the local TLS stub server.
 */
const struct ac_provider ac_providers[] = {
	{
		KL_ONLINE_SERVICE_MICROSOFT_WORK,
		"Microsoft 365",
		{ "127.0.0.1", AC_TEST_PORT, "/ms-work/authorize", AC_TEST_CA },
		{ "127.0.0.1", AC_TEST_PORT, "/ms-work/token", AC_TEST_CA },
		{ "127.0.0.1", AC_TEST_PORT, "/ms-work/me", AC_TEST_CA },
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
		{ "127.0.0.1", AC_TEST_PORT, "/ms-personal/authorize", AC_TEST_CA },
		{ "127.0.0.1", AC_TEST_PORT, "/ms-personal/token", AC_TEST_CA },
		{ "127.0.0.1", AC_TEST_PORT, "/ms-personal/me", AC_TEST_CA },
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
		{ "127.0.0.1", AC_TEST_PORT, "/google/authorize", AC_TEST_CA },
		{ "127.0.0.1", AC_TEST_PORT, "/google/token", AC_TEST_CA },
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
 * The number of rows in the test provider table.
 */
const unsigned ac_provider_count = (unsigned)(sizeof(ac_providers) / sizeof(ac_providers[0]));

/*
 * Loopback Apple IMAP endpoint directed at accountd-stub-imap.py (or an
 * unbound port in tests that do not start an IMAP stub).
 */
const struct ac_endpoint ac_apple_imap = {
	"127.0.0.1", AC_TEST_IMAP_PORT, NULL, AC_TEST_CA
};
