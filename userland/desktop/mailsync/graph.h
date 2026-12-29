/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Mail kept by Microsoft Graph.
 */

#ifndef MAILSYNC_GRAPH_H
#define MAILSYNC_GRAPH_H

#include "userland/desktop/mailsync/remote.h"

/* Microsoft Graph, for accounts of a company or a school and for personal ones. */
const struct mail_remote *mg_remote(void);

#endif
