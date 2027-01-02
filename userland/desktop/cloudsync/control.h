/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the windows ask of cloudsync over its control socket: the rows of
 * files not at the service yet or that could not be, the marks of a folder,
 * the service's trash, downloading and freeing, and trying again.
 */

#ifndef CLOUDSYNC_CONTROL_H
#define CLOUDSYNC_CONTROL_H

#include "userland/desktop/libonline/control.h"

/* The kind's operations (docs/architecture/cloud-storage.md). */
#define CL_OP_FILES		(OL_OP_KIND_BASE + 0U)
#define CL_OP_MARKS		(OL_OP_KIND_BASE + 1U)
#define CL_OP_MOUNTS		(OL_OP_KIND_BASE + 2U)
#define CL_OP_TRASH		(OL_OP_KIND_BASE + 3U)
#define CL_OP_RENAME		(OL_OP_KIND_BASE + 4U)
#define CL_OP_MOVE_LOCAL	(OL_OP_KIND_BASE + 5U)
#define CL_OP_DOWNLOAD		(OL_OP_KIND_BASE + 6U)
#define CL_OP_FREE		(OL_OP_KIND_BASE + 7U)
#define CL_OP_AGAIN		(OL_OP_KIND_BASE + 8U)
#define CL_OP_DROP		(OL_OP_KIND_BASE + 9U)

struct mj_value;
struct ol_worker;

/*
 * The answer to one of the operations above but MOUNTS and those of
 * cl_control_command, on the daemon's main thread and never waiting for the
 * network.  Returns 0 with *answer set, or the errno value answered; ENOTSUP
 * for another operation.
 */
int cl_control(struct ol_worker *worker, unsigned op, struct mj_value *json, struct mj_value **answer);

/*
 * The answer to DOWNLOAD, FREE and MOVE_LOCAL, which look at many files, let
 * them go or copy them and so run on the daemon's thread for commands, one at a
 * time in the order they came.  ENOTSUP for the rest.
 */
int cl_control_command(unsigned op, struct mj_value *json, struct mj_value **answer);

#endif
