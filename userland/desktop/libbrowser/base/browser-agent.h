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
 * all state the same brands and versions, so they are written once here.
 */

#ifndef BASE_BROWSER_AGENT_H
#define BASE_BROWSER_AGENT_H

/* The major version of the browser's engine, as it appears in the User-Agent. */
#define WB_AGENT_MAJOR		"153"

/* The full version of the browser's engine. */
#define WB_AGENT_FULL		"153.0.0.0"

/* The brand that keeps servers from matching on a fixed list, and its versions. */
#define WB_AGENT_GREASE_BRAND	"Not_A Brand"
#define WB_AGENT_GREASE_MAJOR	"24"
#define WB_AGENT_GREASE_FULL	"24.0.0.0"

/* The name of the operating system in the client hints. */
#if defined(_WIN32)
#define WB_AGENT_PLATFORM	"Windows"
#else
#define WB_AGENT_PLATFORM	"Linux"
#endif

/* The low entropy client hints every https request carries (Sec-CH-UA and the two that follow it). */
#define WB_AGENT_HINT_BRANDS	"\"" WB_AGENT_GREASE_BRAND "\";v=\"" WB_AGENT_GREASE_MAJOR "\", \"Chromium\";v=\"" WB_AGENT_MAJOR "\", \"Google Chrome\";v=\"" WB_AGENT_MAJOR "\""

#endif
