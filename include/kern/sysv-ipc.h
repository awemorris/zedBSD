/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_KERN_SYSV_IPC_H
#define KERN_KERN_SYSV_IPC_H

#include <stdint.h>
#include <kern/lock.h>
#include <kern/waitq.h>
#include <uapi/sysv-ipc.h>

struct file;
struct process;

/*
 * Guards every System V table and the POSIX message-queue table, and is
 * held by a waiter until it sleeps.  Rank LOCK_RANK_SYSV_IPC.
 */
extern struct mutex sysv_ipc_lock;

/*
 * Woken whenever a semaphore value, a queue or an object changes; every
 * waiter tests its own condition again.
 */
extern struct wait_queue sysv_ipc_waitq;

/* Prepares the lock and the wait queue; called once from syscall_init. */
void sysv_ipc_init(void);

/*
 * Checks want (IPC_LOGIC_READ, IPC_LOGIC_WRITE) on perm for the calling
 * thread's credential; 0 or EACCES.
 */
int sysv_ipc_access(const struct kern_sysv_perm *perm, unsigned want);

/* Tells whether the caller is the owner, the creator, or the superuser. */
int sysv_ipc_owner(const struct kern_sysv_perm *perm);

/* Fills a new object's ownership from the caller and the low nine bits of flags. */
void sysv_ipc_perm_init(struct kern_sysv_perm *perm, int32_t key, uint32_t flags, uint32_t generation);

/* Reports the realtime clock in whole seconds, rounded down. */
int64_t sysv_ipc_now(void);

/*
 * Sleeps with sysv_ipc_lock held until sysv_ipc_waitq moves past observed,
 * deadline (scheduler ticks, 0 for none) passes, or the thread is
 * interrupted; flags are the WAITQ_ flags.  Returns 0 to test again, EINTR
 * or ETIMEDOUT.  The lock is held again on return.
 */
int sysv_ipc_sleep(uint64_t observed, uint64_t deadline, unsigned flags);

/* Undoes the process's semaphores and detaches its segments; no lock held. */
void sysv_ipc_process_exit(struct process *process);

/* Detaches the process's segments before exec replaces its image. */
void sysv_ipc_exec(struct process *process);

/* The three system calls. */
intptr_t sys_sysv_sem_call(const uintptr_t args[6]);
intptr_t sys_sysv_msg_call(const uintptr_t args[6]);
intptr_t sys_sysv_shm_call(const uintptr_t args[6]);

/* Prepares the shared-memory table's leaf lock; called by sysv_ipc_init. */
void sysv_shm_init(void);

/* Unmaps every segment attached in the process's own address space. */
void sysv_shm_process_detach(struct process *process);

/*
 * Counts a region that maps a segment's file as one attach, and one
 * attach fewer; called by the VM code, which may hold its own locks.
 * They take only a leaf spinlock and never sleep.
 */
void sysv_shm_region_attached(struct file *file);
void sysv_shm_region_detached(struct file *file);

#endif
