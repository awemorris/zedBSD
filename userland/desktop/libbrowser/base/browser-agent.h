/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The names the browser gives itself to servers and scripts.
 *
 * The User-Agent, the Sec-CH-UA request headers and navigator.userAgentData
 * all state the same versions, so they are written once here.  The client
 * hints state what a Chromium browser without a brand of its own does (the
 * brand list is made by net_agent_brands); the browser's own name and
 * version are the last product of the User-Agent only.
 */

#ifndef BASE_BROWSER_AGENT_H
#define BASE_BROWSER_AGENT_H

/* The browser's own name and version in the User-Agent, after the names of the browsers it is compatible with. */
#define WB_AGENT_NAME		"Mikuscape"
#define WB_AGENT_OWN_MINOR	"1.0"

/* The major version of the Chrome the engine is compatible with, as a number (the seed of the brand list) and as it appears in the User-Agent. */
#define WB_AGENT_MAJOR_NUMBER	156
#define WB_AGENT_MAJOR		"156"

/* The version the User-Agent states: that Chrome's major version with the rest reduced to zeros. */
#define WB_AGENT_FULL		"156.0.0.0"

/* The full version of that Chrome, which the client hints state: Sec-CH-UA-Full-Version, the brand Chromium of the full version list, and userAgentData. */
#define WB_AGENT_BUILD		"156.0.8078.73"

/* The version of the operating system the client hints state where the system does not tell one. */
#define WB_AGENT_PLATFORM_VERSION	"6.12.0"

/* The name of the operating system in the client hints. */
#if defined(_WIN32)
#define WB_AGENT_PLATFORM	"Windows"
#else
#define WB_AGENT_PLATFORM	"Linux"
#endif

#endif
