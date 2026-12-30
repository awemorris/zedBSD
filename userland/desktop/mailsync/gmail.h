/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Gmail, through its own interface over HTTP.
 */

#ifndef MAILSYNC_GMAIL_H
#define MAILSYNC_GMAIL_H

#include "userland/desktop/mailsync/remote.h"

/* Gmail, through its own interface over HTTP. */
const struct mail_remote *gm_remote(void);

#endif
