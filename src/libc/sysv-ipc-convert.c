/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Converts the System V data structures between the public form and the
 * fixed-width form the kernel exchanges.
 *
 * The functions here never call the kernel.  Fields the kernel ignores in
 * an IPC_SET are left zero, and the kernel is the one that cuts the
 * permission to its nine bits.
 */

#include "sysv-ipc.h"
#include <limits.h>
#include <stdint.h>
#include <string.h>

/* The kernel stores time as a 64-bit count of seconds, which is what time_t holds. */
_Static_assert(sizeof(time_t) == sizeof(int64_t), "time_t holds the kernel's seconds");

/* Narrow a kernel count to the public type without wrapping it. */
static size_t convert_size(uint64_t value);
static unsigned long convert_long(uint64_t value);

/*
 * Fills the public ownership and permission from the kernel's.
 *
 * The generation of the slot is kept as the low 16 bits, which is all the
 * public sequence number holds.
 */
void
__sysv_perm_from_kern(
	struct ipc_perm *perm,
	const struct kern_sysv_perm *kern)
{
	/* Clears the structure so no field is left from an earlier use. */
	memset(perm, 0, sizeof(*perm));

	/* Copies the owner and the creator, both user and group. */
	perm->uid = kern->uid;
	perm->gid = kern->gid;
	perm->cuid = kern->cuid;
	perm->cgid = kern->cgid;

	/* Copies the permission bits and the key the object was made with. */
	perm->mode = kern->mode;
	perm->key = kern->key;

	/* Keeps the low 16 bits of the slot's generation as the sequence number. */
	perm->seq = (unsigned short)(kern->seq & 0xffffU);
}

/*
 * Fills the kernel's ownership and permission from the public one.
 *
 * Only the owner and the permission matter to an IPC_SET.  The mode is
 * passed as it is: the kernel keeps its low nine bits.
 */
void
__sysv_perm_to_kern(
	struct kern_sysv_perm *kern,
	const struct ipc_perm *perm)
{
	/* Clears the structure, so the fields an IPC_SET ignores are zero. */
	memset(kern, 0, sizeof(*kern));

	/* Passes the new owner and the new permission. */
	kern->uid = perm->uid;
	kern->gid = perm->gid;
	kern->mode = perm->mode;
}

/* Fills a public semaphore set description from the kernel's. */
void
__sysv_sem_from_kern(
	struct semid_ds *ds,
	const struct kern_semid_ds *kern)
{
	/* Clears the structure so no field is left from an earlier use. */
	memset(ds, 0, sizeof(*ds));

	/* Copies the ownership and the permission. */
	__sysv_perm_from_kern(&ds->sem_perm, &kern->perm);

	/* Copies the times of the last semop and of the last change. */
	ds->sem_otime = (time_t)kern->otime;
	ds->sem_ctime = (time_t)kern->ctime;

	/* Copies the number of semaphores, which the kernel limits to 256. */
	ds->sem_nsems = (unsigned short)kern->nsems;
}

/* Fills the kernel's semaphore set description from the public one. */
void
__sysv_sem_to_kern(
	struct kern_semid_ds *kern,
	const struct semid_ds *ds)
{
	/* Clears the structure, so the fields an IPC_SET ignores are zero. */
	memset(kern, 0, sizeof(*kern));

	/* Passes the new owner and the new permission. */
	__sysv_perm_to_kern(&kern->perm, &ds->sem_perm);
}

/* Fills a public message queue description from the kernel's. */
void
__sysv_msg_from_kern(
	struct msqid_ds *ds,
	const struct kern_msqid_ds *kern)
{
	/* Clears the structure so no field is left from an earlier use. */
	memset(ds, 0, sizeof(*ds));

	/* Copies the ownership and the permission. */
	__sysv_perm_from_kern(&ds->msg_perm, &kern->perm);

	/* Copies how many messages wait and how many bytes the queue may hold. */
	ds->msg_qnum = convert_size(kern->qnum);
	ds->msg_qbytes = convert_size(kern->qbytes);

	/* Copies the processes of the last send and of the last receive. */
	ds->msg_lspid = kern->lspid;
	ds->msg_lrpid = kern->lrpid;

	/* Copies the times of the last send, the last receive and the last change. */
	ds->msg_stime = (time_t)kern->stime;
	ds->msg_rtime = (time_t)kern->rtime;
	ds->msg_ctime = (time_t)kern->ctime;
}

/*
 * Fills the kernel's message queue description from the public one.
 *
 * An IPC_SET on a queue also carries the byte limit it asks for.
 */
void
__sysv_msg_to_kern(
	struct kern_msqid_ds *kern,
	const struct msqid_ds *ds)
{
	/* Clears the structure, so the fields an IPC_SET ignores are zero. */
	memset(kern, 0, sizeof(*kern));

	/* Passes the new owner and the new permission. */
	__sysv_perm_to_kern(&kern->perm, &ds->msg_perm);

	/* Passes the new limit of bytes the queue may hold. */
	kern->qbytes = (uint64_t)ds->msg_qbytes;
}

/* Fills a public shared memory segment description from the kernel's. */
void
__sysv_shm_from_kern(
	struct shmid_ds *ds,
	const struct kern_shmid_ds *kern)
{
	/* Clears the structure so no field is left from an earlier use. */
	memset(ds, 0, sizeof(*ds));

	/* Copies the ownership and the permission. */
	__sysv_perm_from_kern(&ds->shm_perm, &kern->perm);

	/* Copies the size the segment was asked for, which is not rounded to a page. */
	ds->shm_segsz = convert_size(kern->segsz);

	/* Copies how many attaches the segment has. */
	ds->shm_nattch = convert_long(kern->nattch);

	/* Copies the processes of the last attach or detach and of the creation. */
	ds->shm_lpid = kern->lpid;
	ds->shm_cpid = kern->cpid;

	/* Copies the times of the last attach, the last detach and the last change. */
	ds->shm_atime = (time_t)kern->atime;
	ds->shm_dtime = (time_t)kern->dtime;
	ds->shm_ctime = (time_t)kern->ctime;
}

/* Fills the kernel's segment description from the public one. */
void
__sysv_shm_to_kern(
	struct kern_shmid_ds *kern,
	const struct shmid_ds *ds)
{
	/* Clears the structure, so the fields an IPC_SET ignores are zero. */
	memset(kern, 0, sizeof(*kern));

	/* Passes the new owner and the new permission. */
	__sysv_perm_to_kern(&kern->perm, &ds->shm_perm);
}

/*
 * Narrows a kernel count to a size_t.
 *
 * A 32-bit platform cannot hold a larger value, so it reads as the largest
 * one.  The kernel's limits keep every real count far below that.
 */
static size_t
convert_size(
	uint64_t value)
{
	/* Reports the largest size when the value does not fit. */
	if (value > (uint64_t)SIZE_MAX)
		return SIZE_MAX;

	/* Reports the value as it is. */
	return (size_t)value;
}

/* Narrows a kernel count to an unsigned long, in the same way as convert_size. */
static unsigned long
convert_long(
	uint64_t value)
{
	/* Reports the largest value when it does not fit. */
	if (value > (uint64_t)ULONG_MAX)
		return ULONG_MAX;

	/* Reports the value as it is. */
	return (unsigned long)value;
}
