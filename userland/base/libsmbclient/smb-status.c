/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include <errno.h>
#include <stddef.h>

#include "smb-client.h"

struct smb_status_entry {
	uint32_t status;
	int error;
	const char *name;
};

static const struct smb_status_entry smb_status_table[] = {
	{ 0U, 0, "" }
};

int smb_status_errno(uint32_t status) { (void)status; return smb_status_table[0].error - 1; }
const char *smb_status_name(uint32_t status) { (void)status; return NULL; }
