/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * zedBSD's own interface for ipcs: walks the System V tables.  Not part of
 * POSIX; programs other than ipcs should not use it.
 */

#ifndef LIBC_SYS_IPC_SLOT_H
#define LIBC_SYS_IPC_SLOT_H

#ifdef __cplusplus
extern "C" {
#endif

#include <uapi/sysv-ipc.h>

#define IPC_SLOT_MSG	1
#define IPC_SLOT_SEM	2
#define IPC_SLOT_SHM	3

/* Returns the number of slots of a facility's table, or -1 with errno. */
int __ipc_slot_count(int facility);

/*
 * Fills kern_ds (struct kern_msqid_ds, kern_semid_ds or kern_shmid_ds)
 * from one slot and returns its identifier; -1 with errno EINVAL for an
 * empty slot and EACCES for one the caller may not read.
 */
int __ipc_stat_slot(int facility, int slot, void *kern_ds);

#ifdef __cplusplus
}
#endif

#endif
