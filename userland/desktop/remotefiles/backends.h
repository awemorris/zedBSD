/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The protocols of Remote Files.
 */

#ifndef REMOTEFILES_BACKENDS_H
#define REMOTEFILES_BACKENDS_H

#include <stddef.h>

#include "userland/desktop/remotefiles/backend.h"

/* The protocols, in the order the app offers them. */
extern const struct rf_backend *const rf_backends[];
extern const size_t rf_backend_count;

const struct rf_backend *rf_backend_find(const char *scheme);	/* NULL: none */

#endif
