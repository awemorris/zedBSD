/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Conversions between the public System V data structures and the
 * fixed-width ones the kernel exchanges.
 *
 * They call no system call, so a host program can run them directly.
 */

#ifndef LIBC_SYSV_IPC_H
#define LIBC_SYSV_IPC_H

#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <uapi/sysv-ipc.h>

/* Fills the public ownership and permission from the kernel's. */
void __sysv_perm_from_kern(struct ipc_perm *perm, const struct kern_sysv_perm *kern);

/* Fills the kernel's ownership and permission from the public one, for IPC_SET. */
void __sysv_perm_to_kern(struct kern_sysv_perm *kern, const struct ipc_perm *perm);

/* Fills a public semaphore set description from the kernel's. */
void __sysv_sem_from_kern(struct semid_ds *ds, const struct kern_semid_ds *kern);

/* Fills the kernel's semaphore set description from the public one, for IPC_SET. */
void __sysv_sem_to_kern(struct kern_semid_ds *kern, const struct semid_ds *ds);

/* Fills a public message queue description from the kernel's. */
void __sysv_msg_from_kern(struct msqid_ds *ds, const struct kern_msqid_ds *kern);

/* Fills the kernel's message queue description from the public one, for IPC_SET. */
void __sysv_msg_to_kern(struct kern_msqid_ds *kern, const struct msqid_ds *ds);

/* Fills a public shared memory segment description from the kernel's. */
void __sysv_shm_from_kern(struct shmid_ds *ds, const struct kern_shmid_ds *kern);

/* Fills the kernel's segment description from the public one, for IPC_SET. */
void __sysv_shm_to_kern(struct kern_shmid_ds *kern, const struct shmid_ds *ds);

#endif
