/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Google Drive v3 remote adapter implementing struct cl_remote: listing,
 * reading, and sending new folders and files, new bytes, renames, moves and
 * removals into the service's trash.
 */

#ifndef CLOUDSYNC_GDRIVE_H
#define CLOUDSYNC_GDRIVE_H

#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/cloudsync/remote.h"

#define CL_GDRIVE_BASE		"https://www.googleapis.com"
#define CL_GDRIVE_BUDGET	65000U

/*
 * Configuration passed to cl_gdrive_open.
 */
struct cl_gdrive_options {
	const char *base;
	const char *const *hosts;
	size_t host_count;
	int64_t (*now_mono)(void);
};

/*
 * Opaque Google Drive adapter instance holding endpoint configuration,
 * incomplete-search retry backoff state and ids taken for new things.
 */
struct cl_gdrive;

int cl_gdrive_open(const struct cl_gdrive_options *options, struct cl_gdrive **gdrive_out);
void cl_gdrive_close(struct cl_gdrive *gdrive);
const struct cl_remote *cl_gdrive_remote(const struct cl_gdrive *gdrive);

#endif
