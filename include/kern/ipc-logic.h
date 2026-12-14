/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_KERN_IPC_LOGIC_H
#define KERN_KERN_IPC_LOGIC_H

#include <stddef.h>
#include <stdint.h>
#include <uapi/sysv-ipc.h>

/* The two kinds of access an IPC permission check asks for. */
#define IPC_LOGIC_READ	4U
#define IPC_LOGIC_WRITE	2U

/*
 * Tells whether the nine mode bits allow want: the owner bits when
 * owner_match, else the group bits when group_match, else the other bits;
 * the superuser is always allowed.  1 or 0.
 */
unsigned ipc_logic_mode_allows(uint32_t mode, unsigned owner_match, unsigned group_match, unsigned superuser, unsigned want);

/*
 * Checks want on a System V permission with the effective IDs; the group
 * test uses the effective group ID alone.  0 or EACCES.
 */
int ipc_logic_sysv_access(const struct kern_sysv_perm *perm, uint32_t euid, uint32_t egid, unsigned superuser, unsigned want);

/*
 * Decides a get: *create is set when a new object is wanted.  0, ENOENT
 * or EEXIST.
 */
int ipc_logic_get_action(unsigned found, int32_t key, uint32_t flags, unsigned *create);

/* Makes the identifier of a slot and a generation (generation >= 1). */
int ipc_logic_id_make(uint32_t slot, uint32_t generation, uint32_t slots);

/* Splits an identifier; EINVAL when it cannot be one. */
int ipc_logic_id_split(int id, uint32_t slots, uint32_t *slot, uint32_t *generation);

/* The generation after generation, wrapping to 1 before an identifier would overflow. */
uint32_t ipc_logic_generation_next(uint32_t generation, uint32_t slots);

/*
 * Applies sops in order to values, a copy the caller owns.  0 when all
 * applied; EAGAIN when one must wait (*blocked is its index, values is
 * then meaningless); EFBIG when a number is out of range; ERANGE when a
 * value would pass KERN_SYSV_SEMVMX.
 */
int ipc_logic_sem_try(uint16_t *values, uint32_t nsems, const struct kern_sembuf *sops, uint32_t nsops, uint32_t *blocked);

/* The adjustment after an undo-recorded op; ERANGE beyond +-KERN_SYSV_SEMVMX. */
int ipc_logic_semadj_next(int32_t adjustment, int16_t op, int32_t *next);

/* Applies an adjustment at exit, kept between 0 and KERN_SYSV_SEMVMX. */
uint16_t ipc_logic_semadj_apply(uint16_t value, int32_t adjustment);

/*
 * p025: chooses the message msgtyp asks for among types (in queue order):
 * 0 the first, a positive type the first of that type (or, with except,
 * the first of another type), a negative type the first of the lowest
 * type not above its absolute value.  0 with *index, or ENOMSG.
 */
int ipc_logic_msg_select(const int64_t *types, uint32_t count, int64_t msgtyp, unsigned except, uint32_t *index);

/*
 * p025: the same rule one message at a time, for a walk along a list:
 * IPC_LOGIC_MSG_SKIP, IPC_LOGIC_MSG_BEST (the best so far; keep walking)
 * or IPC_LOGIC_MSG_TAKE (take this one and stop).  best_type is read only
 * when have_best.
 */
#define IPC_LOGIC_MSG_SKIP	0U
#define IPC_LOGIC_MSG_BEST	1U
#define IPC_LOGIC_MSG_TAKE	2U
unsigned ipc_logic_msg_step(int64_t msgtyp, unsigned except, unsigned have_best, int64_t best_type, int64_t type);

/*
 * p026: the attach address: 0 lets the kernel choose; with KERN_SHM_RND
 * it is rounded down to lba, otherwise it must be a multiple of lba.
 * 0 with *start, or EINVAL.
 */
int ipc_logic_shm_address(uintptr_t address, uint32_t flags, uintptr_t lba, uintptr_t *start);

/*
 * p026: checks a get's size against a new segment (create) or against the
 * size of the existing one; 0 or EINVAL.
 */
int ipc_logic_shm_size(uint64_t size, unsigned create, uint64_t existing);

/*
 * p026: tells whether the piece that starts at piece_start keeps the
 * attach mark when a region that starts at whole_start is split.  1 or 0.
 */
unsigned ipc_logic_shm_split_keeps(uintptr_t whole_start, uintptr_t piece_start);

/*
 * p065: checks a message-queue name as given (with its leading slash)
 * and its length; 0, EINVAL or ENAMETOOLONG.
 */
int ipc_logic_mq_name(const char *name, size_t length);

/*
 * p065: the bytes a message slot of a POSIX queue counts beyond its text
 * (its header, rounded up); the kernel's slot header must fit in it.
 */
#define IPC_LOGIC_MQ_FRAME_HEADER	32U

/*
 * p065: checks the creation attributes and reports the bytes the queue
 * reserves, maxmsg * (msgsize + IPC_LOGIC_MQ_FRAME_HEADER); 0, EINVAL
 * (not positive) or ENOSPC (past a limit of uapi/posix-mq.h).
 */
int ipc_logic_mq_attr(int64_t maxmsg, int64_t msgsize, uint64_t *reserve);

/*
 * p065: the position a message of priority goes to among priorities
 * (highest first, arrival order within one priority).
 */
uint32_t ipc_logic_mq_insert_at(const uint32_t *priorities, uint32_t count, uint32_t priority);

/*
 * p065: tells whether a send must notify: the queue was empty, a
 * registration exists and no receiver is waiting.  1 or 0.
 */
unsigned ipc_logic_mq_notify_due(uint32_t count_before, unsigned registered, uint32_t receivers_waiting);

#endif
