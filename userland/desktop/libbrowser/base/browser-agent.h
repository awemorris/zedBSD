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
 * all state the same brands and versions, so they are written once here (the
 * brand list itself is made by net_agent_brands).
 */

#ifndef BASE_BROWSER_AGENT_H
#define BASE_BROWSER_AGENT_H

/* The major version of the browser's engine, as a number (the seed of the brand list) and as it appears in the User-Agent. */
#define WB_AGENT_MAJOR_NUMBER	156
#define WB_AGENT_MAJOR		"156"

/* The version the User-Agent states: the engine's major version with the rest reduced to zeros. */
#define WB_AGENT_FULL		"156.0.0.0"

/* The full version of the engine, which the client hints Sec-CH-UA-Full-Version(-List) and userAgentData state. */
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
