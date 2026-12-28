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

#ifdef __cplusplus
extern "C" {
#endif

int ac_worker_run(int job);	/* the worker's exit status: 0, or 1 when the result could not be given */

#ifdef __cplusplus
}
#endif

#endif
