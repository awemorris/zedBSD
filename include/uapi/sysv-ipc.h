/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_UAPI_SYSV_IPC_H
#define KERN_UAPI_SYSV_IPC_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/*
 * The operation, the first argument of KERN_SYS_sysv_sem, KERN_SYS_sysv_msg
 * and KERN_SYS_sysv_shm.  GET, CTL, STAT_SLOT and SLOT_COUNT belong to all
 * three; each call refuses an operation of another facility with EINVAL.
 *
 * GET(key, nsems or 0 or size, flags) returns an identifier.
 * CTL(id, semnum, cmd, arg) for semaphores and CTL(id, cmd, ds) for the
 * other two return 0 or the value the command asks for.
 * STAT_SLOT(slot, ds) fills ds from a table slot and returns its
 * identifier; an empty slot fails with EINVAL, a slot the caller may not
 * read with EACCES.  SLOT_COUNT() returns the number of table slots.
 * SEM_OP(id, sops, nsops) returns 0.
 * MSG_SND(id, args) returns 0; MSG_RCV(id, args) returns the bytes placed
 * in the text and writes the message type back to args.
 * SHM_AT(id, address, flags) returns the attached address; SHM_DT(address)
 * returns 0.
 */
#define KERN_SYSV_GET		0U
#define KERN_SYSV_CTL		1U
#define KERN_SYSV_STAT_SLOT	2U
#define KERN_SYSV_SLOT_COUNT	3U
#define KERN_SYSV_SEM_OP	4U
#define KERN_SYSV_MSG_SND	5U
#define KERN_SYSV_MSG_RCV	6U
#define KERN_SYSV_SHM_AT	7U
#define KERN_SYSV_SHM_DT	8U

/* Flags and commands; libc keeps the public names at the same values. */
#define KERN_IPC_PRIVATE	0
#define KERN_IPC_CREAT		001000U
#define KERN_IPC_EXCL		002000U
#define KERN_IPC_NOWAIT		004000U
#define KERN_IPC_RMID		0U
#define KERN_IPC_SET		1U
#define KERN_IPC_STAT		2U
#define KERN_SEM_UNDO		010000U
#define KERN_SEM_GETPID		11U
#define KERN_SEM_GETVAL		12U
#define KERN_SEM_GETALL		13U
#define KERN_SEM_GETNCNT	14U
#define KERN_SEM_GETZCNT	15U
#define KERN_SEM_SETVAL		16U
#define KERN_SEM_SETALL		17U
#define KERN_MSG_NOERROR	010000U
#define KERN_MSG_EXCEPT		020000U
#define KERN_SHM_RDONLY		010000U
#define KERN_SHM_RND		020000U

/* MSG_SND and MSG_RCV may be ended by a pthread cancel while they wait. */
#define KERN_SYSV_MSG_CANCELABLE	0x0001U

/* Limits; each table has its own slots. */
#define KERN_SYSV_SEM_SLOTS		128U
#define KERN_SYSV_MSG_SLOTS		128U
#define KERN_SYSV_SHM_SLOTS		128U
#define KERN_SYSV_SEMMSL		256U
#define KERN_SYSV_SEMOPM		64U
#define KERN_SYSV_SEMVMX		32767
#define KERN_SYSV_SEMUME		256U
#define KERN_SYSV_SEMMNU		4096U
#define KERN_SYSV_MSGMAX		8192U
#define KERN_SYSV_MSGMNB		16384U
#define KERN_SYSV_MSG_TOTAL_BYTES	1048576U
#define KERN_SYSV_MSG_TOTAL_COUNT	8192U
#define KERN_SYSV_SHMMIN		1U
#define KERN_SYSV_SHMMAX		1073741824U

/*
 * The ownership and the permission of an object.  mode keeps the nine
 * permission bits; seq is the slot's generation.
 */
struct kern_sysv_perm {
	uint32_t uid, gid, cuid, cgid;
	uint32_t mode;
	int32_t key;
	uint32_t seq;
	uint32_t reserved;
};

struct kern_semid_ds {
	struct kern_sysv_perm perm;
	int64_t otime, ctime;
	uint32_t nsems, reserved;
};

/*
 * cbytes, send_waiters and receive_waiters are zedBSD's own, for ipcs.
 */
struct kern_msqid_ds {
	struct kern_sysv_perm perm;
	uint64_t qnum, qbytes, cbytes;
	int32_t lspid, lrpid;
	int64_t stime, rtime, ctime;
	uint32_t send_waiters, receive_waiters;
};

struct kern_shmid_ds {
	struct kern_sysv_perm perm;
	uint64_t segsz, nattch;
	int32_t lpid, cpid;
	int64_t atime, dtime, ctime;
};

struct kern_sembuf {
	uint16_t num;
	int16_t op;
	int16_t flg;
};

/*
 * text is the address of the message text, size its length; type is the
 * message type to send, or the msgtyp of a receive and the received type
 * on return.  flags holds the caller's msgflg, control the
 * KERN_SYSV_MSG_ flags.
 */
struct kern_sysv_msg_args {
	uint64_t text, size;
	int64_t type;
	uint32_t flags, control;
};

_Static_assert(sizeof(struct kern_sysv_perm) == 32U, "sysv perm ABI");
_Static_assert(sizeof(struct kern_semid_ds) == 56U, "semid ABI");
_Static_assert(sizeof(struct kern_msqid_ds) == 96U, "msqid ABI");
_Static_assert(sizeof(struct kern_shmid_ds) == 80U, "shmid ABI");
_Static_assert(sizeof(struct kern_sembuf) == 6U, "sembuf ABI");
_Static_assert(sizeof(struct kern_sysv_msg_args) == 32U, "msg args ABI");

#ifdef __cplusplus
}
#endif

#endif
