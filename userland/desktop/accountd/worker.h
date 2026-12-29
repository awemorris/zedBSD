/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One network worker of accountd: a process that does one job over one
 * socket to the store and ends (privsep.h).  The result goes back as an
 * ACP_OP_JOB_RESULT frame (protocol.h).
 */

#ifndef ACCOUNTD_WORKER_H
#define ACCOUNTD_WORKER_H

#include "protocol.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Finds one item of a checked job's body: 1 with item, 0 when it is absent. */
int ac_worker_item(const void *body, size_t length, uint16_t tag, struct acp_item *item);

/* Sends a whole frame to the store: 0 or errno. */
int ac_worker_send(int job, const unsigned char *bytes, size_t length);

int ac_worker_run(int job);	/* the worker's exit status: 0, or 1 when the result could not be given */

#ifdef __cplusplus
}
#endif

#endif
