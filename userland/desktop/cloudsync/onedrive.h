/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Microsoft Graph OneDrive remote adapter implementing struct cl_remote.
 */

#ifndef CLOUDSYNC_ONEDRIVE_H
#define CLOUDSYNC_ONEDRIVE_H

#include <stdint.h>

struct cl_remote;

/*
 * Configuration passed to cl_onedrive_open.
 *
 * When base is NULL, requests target "https://graph.microsoft.com/v1.0".
 * When now_mono is NULL, the monotonic clock in milliseconds is used.
 */
struct cl_onedrive_options {
	const char *base;
	int64_t (*now_mono)(void);
};

/*
 * Opaque OneDrive service adapter context holding endpoint configuration and
 * short-lived in-memory download URL entries.
 */
struct cl_onedrive;

int cl_onedrive_open(const struct cl_onedrive_options *options, struct cl_onedrive **onedrive);
void cl_onedrive_close(struct cl_onedrive *onedrive);
const struct cl_remote *cl_onedrive_remote(void);

#endif
