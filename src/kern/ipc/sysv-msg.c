/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * System V message queues in the kernel.
 *
 * A queue is a list of messages in arrival order, kept in one table slot
 * with its permission, its byte limit and the counts the listing tools
 * show.  The table shares the lock and the wait queue of the other System
 * V facilities, so a send or a receive that must wait sleeps on the shared
 * queue and tests its condition again after every wakeup, and checks that
 * the identifier still names the queue it started with.
 *
 * Which message a receive takes is decided by ipc_logic_msg_step alone;
 * the walk over the list here only asks that function about each message.
 *
 * A message and its text are one allocation, made before the lock is taken
 * and released outside it, because copying to or from the user's memory may
 * fault and sleep.  A send that fails frees its message at once.  A receive
 * that cannot copy the text out loses the message: the interface does not
 * say what becomes of it, and keeping it would make a faulty buffer a way
 * to hold a queue forever.
 *
 * A send whose text is larger than the queue's byte limit can never fit,
 * so it fails with EINVAL instead of waiting for ever, as Linux does.  The
 * byte limit may be set only to a positive value no larger than the
 * system-wide byte total; both are zedBSD's own choices.
 */

#include <kern/sysv-ipc.h>

#include <kern/cred.h>
#include <kern/ipc-logic.h>
#include <kern/kcrt.h>
#include <kern/kmem.h>
#include <kern/process.h>
#include <kern/thread.h>
#include <kern/uaccess.h>

#include <stddef.h>
#include <stdint.h>
#include <uapi/errno.h>

/*
 * One queued message: its type, its length and the text that follows.
 *
 * The header and the text are one allocation that lives from the send that
 * made it until a receive takes it or its queue is removed.
 */
struct sysv_msg {
	struct sysv_msg *next;
	int64_t type;
	size_t size;
	unsigned char text[];
};

/*
 * One slot of the message-queue table.
 *
 * An unused slot is free.  first and last hold the messages in arrival
 * order, qnum their number and cbytes their total text length.
 */
struct sysv_msq {
	unsigned used;
	struct kern_sysv_perm perm;
	struct sysv_msg *first, *last;
	uint64_t qnum, qbytes, cbytes;
	int32_t lspid, lrpid;
	int64_t stime, rtime, ctime;
	uint32_t send_waiters, receive_waiters;
};

/*
 * The message-queue table.
 *
 * Guarded by sysv_ipc_lock.  A slot is free when its used flag is zero.
 */
static struct sysv_msq msqs[KERN_SYSV_MSG_SLOTS];

/*
 * The generation the next queue created in each slot receives.
 *
 * Guarded by sysv_ipc_lock.  Zero means the slot was never used, which is
 * the same as generation one.  A removed queue leaves the slot with the
 * following generation, so the old identifier stops matching.
 */
static uint32_t msq_generation[KERN_SYSV_MSG_SLOTS];

/*
 * The text bytes queued in every queue together.
 *
 * Guarded by sysv_ipc_lock; a send may not pass KERN_SYSV_MSG_TOTAL_BYTES.
 */
static uint64_t msg_total_bytes;

/*
 * The messages queued in every queue together.
 *
 * Guarded by sysv_ipc_lock; a send may not pass KERN_SYSV_MSG_TOTAL_COUNT.
 */
static uint64_t msg_total_count;

static intptr_t msq_get(const uintptr_t args[6]);
static int msq_get_locked(int32_t key, uint32_t flags, int *id);
static intptr_t msq_ctl(const uintptr_t args[6]);
static intptr_t msq_ctl_stat(int id, uintptr_t address);
static int msq_stat_locked(int id, struct kern_msqid_ds *ds);
static intptr_t msq_ctl_set(int id, uintptr_t address);
static int msq_set_locked(int id, const struct kern_msqid_ds *ds);
static intptr_t msq_ctl_rmid(int id);
static int msq_rmid_locked(int id, struct sysv_msg **dead);
static intptr_t msq_stat_slot(const uintptr_t args[6]);
static int msq_stat_slot_locked(uint32_t slot, struct kern_msqid_ds *ds, int *id);
static int msq_find_locked(int id, uint32_t *slot, uint32_t *generation);
static int msq_lookup_locked(int id, unsigned want, unsigned need_owner, uint32_t *slot, uint32_t *generation);
static int msq_find_key_locked(int32_t key, uint32_t *slot);
static int msq_free_slot_locked(uint32_t *slot);
static void msq_fill_ds(const struct sysv_msq *queue, struct kern_msqid_ds *ds);
static unsigned msq_wait_flags(uint32_t control);
static int msq_wait_locked(uint32_t slot, uint32_t generation, unsigned sending, unsigned flags);
static int msq_still_present_locked(uint32_t slot, uint32_t generation);
static void msq_free_list(struct sysv_msg *list);
static intptr_t msq_send(const uintptr_t args[6]);
static int msq_send_locked(int id, const struct kern_sysv_msg_args *margs, struct sysv_msg *message);
static unsigned msq_fits_locked(const struct sysv_msq *queue, uint64_t size);
static void msq_append_locked(struct sysv_msq *queue, struct sysv_msg *message);
static intptr_t msq_receive(const uintptr_t args[6]);
static int msq_receive_locked(int id, const struct kern_sysv_msg_args *margs, struct sysv_msg **taken);
static struct sysv_msg *msq_pick_locked(const struct sysv_msq *queue, int64_t msgtyp, unsigned except);
static void msq_unlink_locked(struct sysv_msq *queue, struct sysv_msg *message);

/*
 * Runs the message-queue system call.
 *
 * The first argument selects the operation; an operation of another
 * facility is refused.  A failure is returned as a negative error number.
 */
intptr_t
sys_sysv_msg_call(
	const uintptr_t args[6])
{
	intptr_t result;

	/* Dispatches on the operation. */
	switch ((uint32_t)args[0]) {
	case KERN_SYSV_GET:
		result = msq_get(args);
		break;
	case KERN_SYSV_CTL:
		result = msq_ctl(args);
		break;
	case KERN_SYSV_STAT_SLOT:
		result = msq_stat_slot(args);
		break;
	case KERN_SYSV_SLOT_COUNT:
		result = (intptr_t)KERN_SYSV_MSG_SLOTS;
		break;
	case KERN_SYSV_MSG_SND:
		result = msq_send(args);
		break;
	case KERN_SYSV_MSG_RCV:
		result = msq_receive(args);
		break;
	default:
		result = -EINVAL;
		break;
	}

	/* Reports the operation's result. */
	return result;
}

/*
 * Finds the queue an identifier names.
 *
 * The identifier must carry the generation the slot has now, so an
 * identifier of a removed queue never names its successor.  Caller holds
 * the lock.
 */
static int
msq_find_locked(
	int id,
	uint32_t *slot,
	uint32_t *generation)
{
	int error;

	/* Splits the identifier into slot and generation. */
	error = ipc_logic_id_split(id, KERN_SYSV_MSG_SLOTS, slot, generation);
	if (error != 0)
		return error;

	/* A free slot names nothing. */
	if (msqs[*slot].used == 0)
		return EINVAL;

	/* A slot of another generation names another queue. */
	if (msqs[*slot].perm.seq != *generation)
		return EINVAL;

	/* Succeeded: the identifier names a live queue. */
	return 0;
}

/*
 * Finds the queue an identifier names and checks the caller's right to it.
 *
 * With need_owner the caller must be the owner, the creator or the
 * superuser (EPERM otherwise); without it the caller needs the access in
 * want, if any (EACCES otherwise).  Caller holds the lock.
 */
static int
msq_lookup_locked(
	int id,
	unsigned want,
	unsigned need_owner,
	uint32_t *slot,
	uint32_t *generation)
{
	int owner;
	int error;

	/* Finds the queue. */
	error = msq_find_locked(id, slot, generation);
	if (error != 0)
		return error;

	/* A change of ownership or a removal is for the owner. */
	if (need_owner != 0) {
		owner = sysv_ipc_owner(&msqs[*slot].perm);
		if (owner == 0)
			return EPERM;

		/* Succeeded: the caller owns the queue. */
		return 0;
	}

	/* Any other use needs the access the caller asked for. */
	if (want != 0) {
		error = sysv_ipc_access(&msqs[*slot].perm, want);
		if (error != 0)
			return error;
	}

	/* Succeeded: the caller may use the queue. */
	return 0;
}

/*
 * Finds the slot of the queue with a key; EINVAL when there is none.
 */
static int
msq_find_key_locked(
	int32_t key,
	uint32_t *slot)
{
	uint32_t index;

	/* Scans the table for a used slot with this key. */
	for (index = 0; index < KERN_SYSV_MSG_SLOTS; index++) {
		/* A free slot has no key. */
		if (msqs[index].used == 0)
			continue;

		/* A queue with another key is not the one. */
		if (msqs[index].perm.key != key)
			continue;

		/* Succeeded: the slot holds the queue. */
		*slot = index;
		return 0;
	}

	/* No queue has the key. */
	return EINVAL;
}

/*
 * Finds a free slot; ENOSPC when the table is full.
 */
static int
msq_free_slot_locked(
	uint32_t *slot)
{
	uint32_t index;

	/* Scans the table for a slot that is not in use. */
	for (index = 0; index < KERN_SYSV_MSG_SLOTS; index++) {
		if (msqs[index].used != 0)
			continue;

		/* Succeeded: the slot is free. */
		*slot = index;
		return 0;
	}

	/* Every slot is in use. */
	return ENOSPC;
}

/*
 * Fills the user-visible description of a queue.
 */
static void
msq_fill_ds(
	const struct sysv_msq *queue,
	struct kern_msqid_ds *ds)
{
	/* Clears the whole structure, including its padding. */
	kern_memset(ds, 0, sizeof(*ds));

	/* Copies the queue's ownership, counts, times and waiters. */
	ds->perm = queue->perm;
	ds->qnum = queue->qnum;
	ds->qbytes = queue->qbytes;
	ds->cbytes = queue->cbytes;
	ds->lspid = queue->lspid;
	ds->lrpid = queue->lrpid;
	ds->stime = queue->stime;
	ds->rtime = queue->rtime;
	ds->ctime = queue->ctime;
	ds->send_waiters = queue->send_waiters;
	ds->receive_waiters = queue->receive_waiters;
}

/*
 * Releases a list of messages; no lock is held.
 */
static void
msq_free_list(
	struct sysv_msg *list)
{
	struct sysv_msg *next;

	/* Frees each message of the list. */
	while (list != NULL) {
		next = list->next;
		kern_free(list);
		list = next;
	}
}

/*
 * Gets the identifier of the queue with a key, creating it if asked.
 *
 * Arguments after the operation: key, flags.
 */
static intptr_t
msq_get(
	const uintptr_t args[6])
{
	uint32_t flags;
	int32_t key;
	int error;
	int id;

	/* Reads the call's arguments. */
	key = (int32_t)args[1];
	flags = (uint32_t)args[2];
	id = 0;

	/* Finds or makes the queue under the lock. */
	mutex_lock(&sysv_ipc_lock);

	error = msq_get_locked(key, flags, &id);

	mutex_unlock(&sysv_ipc_lock);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Succeeded: the identifier of the queue. */
	return (intptr_t)id;
}

/*
 * Finds the queue with a key or makes a new one; caller holds the lock.
 */
static int
msq_get_locked(
	int32_t key,
	uint32_t flags,
	int *id)
{
	uint32_t slot;
	uint32_t generation;
	unsigned found;
	unsigned create;
	unsigned want;
	int error;

	/* Looks for a queue that already has the key. */
	slot = 0;
	found = 0;
	if (key != KERN_IPC_PRIVATE) {
		error = msq_find_key_locked(key, &slot);
		if (error == 0)
			found = 1;
	}

	/* Decides between using the queue that exists and making a new one. */
	create = 0;
	error = ipc_logic_get_action(found, key, flags, &create);
	if (error != 0)
		return error;

	/* Uses the queue that exists. */
	if (create == 0) {
		/* The permission bits of the call say what access is wanted. */
		want = 0;
		if ((flags & 0444U) != 0)
			want |= IPC_LOGIC_READ;

		/* Any write bit asks for write access. */
		if ((flags & 0222U) != 0)
			want |= IPC_LOGIC_WRITE;

		/* No permission bits means no access is asked. */
		if (want != 0) {
			error = sysv_ipc_access(&msqs[slot].perm, want);
			if (error != 0)
				return error;
		}

		/* Succeeded: names the existing queue. */
		*id = ipc_logic_id_make(slot, msqs[slot].perm.seq, KERN_SYSV_MSG_SLOTS);
		return 0;
	}

	/* A new queue needs a free slot. */
	error = msq_free_slot_locked(&slot);
	if (error != 0)
		return error;

	/* Takes the slot's generation. */
	generation = msq_generation[slot];
	if (generation == 0)
		generation = 1;

	/* Takes the slot and fills in the queue. */
	kern_memset(&msqs[slot], 0, sizeof(msqs[slot]));
	msqs[slot].used = 1;
	sysv_ipc_perm_init(&msqs[slot].perm, key, flags, generation);
	msqs[slot].qbytes = KERN_SYSV_MSGMNB;
	msqs[slot].ctime = sysv_ipc_now();

	/* Succeeded: names the new queue. */
	*id = ipc_logic_id_make(slot, generation, KERN_SYSV_MSG_SLOTS);
	return 0;
}

/*
 * Runs one command on a queue; the arguments after the operation are the
 * identifier, the command and the address of the description.
 */
static intptr_t
msq_ctl(
	const uintptr_t args[6])
{
	uint32_t command;
	intptr_t result;
	int id;

	/* Reads the identifier and the command. */
	id = (int)args[1];
	command = (uint32_t)args[2];

	/* Dispatches on the command. */
	switch (command) {
	case KERN_IPC_RMID:
		result = msq_ctl_rmid(id);
		break;
	case KERN_IPC_SET:
		result = msq_ctl_set(id, args[3]);
		break;
	case KERN_IPC_STAT:
		result = msq_ctl_stat(id, args[3]);
		break;
	default:
		result = -EINVAL;
		break;
	}

	/* Reports the command's result. */
	return result;
}

/*
 * Copies a queue's description to the user.
 *
 * The caller needs read permission.
 */
static intptr_t
msq_ctl_stat(
	int id,
	uintptr_t address)
{
	struct kern_msqid_ds ds;
	int error;

	/* Starts from a cleared structure, so a refusal copies nothing odd. */
	kern_memset(&ds, 0, sizeof(ds));

	/* Reads the description under the lock. */
	mutex_lock(&sysv_ipc_lock);

	error = msq_stat_locked(id, &ds);

	mutex_unlock(&sysv_ipc_lock);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Copies the description out, now that the lock is released. */
	error = copyout(&ds, address, sizeof(ds));
	if (error != 0)
		return -error;

	/* Succeeded: the description is in the caller's memory. */
	return 0;
}

/*
 * Fills the description of the queue an identifier names; caller holds the
 * lock.
 */
static int
msq_stat_locked(
	int id,
	struct kern_msqid_ds *ds)
{
	uint32_t slot;
	uint32_t generation;
	int error;

	/* Finds the queue and checks the caller may read it. */
	error = msq_lookup_locked(id, IPC_LOGIC_READ, 0, &slot, &generation);
	if (error != 0)
		return error;

	/* Describes the queue. */
	msq_fill_ds(&msqs[slot], ds);

	/* Succeeded: the description is filled. */
	return 0;
}

/*
 * Changes a queue's owner, group, permission bits and byte limit from a
 * user structure.
 *
 * Only the owner, the creator or the superuser may.
 */
static intptr_t
msq_ctl_set(
	int id,
	uintptr_t address)
{
	struct kern_msqid_ds ds;
	int error;

	/* Reads the new values before the lock is taken. */
	error = copyin(address, &ds, sizeof(ds));
	if (error != 0)
		return -error;

	/* Changes the queue under the lock. */
	mutex_lock(&sysv_ipc_lock);

	error = msq_set_locked(id, &ds);

	mutex_unlock(&sysv_ipc_lock);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Succeeded: the queue is changed. */
	return 0;
}

/*
 * Applies new ownership, permission bits and byte limit to a queue; caller
 * holds the lock.
 *
 * Raising the byte limit is for the superuser alone.  A limit of zero or
 * above the system-wide byte total is refused.
 */
static int
msq_set_locked(
	int id,
	const struct kern_msqid_ds *ds)
{
	const struct ucred *cred;
	uint32_t slot;
	uint32_t generation;
	int privileged;
	int error;

	/* Finds the queue and checks the caller may change it. */
	error = msq_lookup_locked(id, 0, 1, &slot, &generation);
	if (error != 0)
		return error;

	/* A byte limit of nothing is refused. */
	if (ds->qbytes == 0)
		return EINVAL;

	/* A byte limit past the system-wide total is refused. */
	if (ds->qbytes > KERN_SYSV_MSG_TOTAL_BYTES)
		return EINVAL;

	/* Raising the limit above its present value is for the superuser. */
	if (ds->qbytes > msqs[slot].qbytes) {
		privileged = 0;
		cred = cred_current();
		if (cred != NULL)
			privileged = cred_is_superuser(cred);

		/* Anyone else may only keep or lower the limit. */
		if (privileged == 0)
			return EPERM;
	}

	/* Applies the owner, the group, the nine permission bits and the limit. */
	msqs[slot].perm.uid = ds->perm.uid;
	msqs[slot].perm.gid = ds->perm.gid;
	msqs[slot].perm.mode = ds->perm.mode & 0777U;
	msqs[slot].qbytes = ds->qbytes;
	msqs[slot].ctime = sysv_ipc_now();

	/* Succeeded: the queue carries the new settings. */
	return 0;
}

/*
 * Removes a queue, waking everyone waiting on it.
 *
 * Only the owner, the creator or the superuser may remove a queue.
 */
static intptr_t
msq_ctl_rmid(
	int id)
{
	struct sysv_msg *dead;
	int error;

	/* Starts with nothing to release. */
	dead = NULL;

	/* Removes the queue under the lock. */
	mutex_lock(&sysv_ipc_lock);

	error = msq_rmid_locked(id, &dead);

	mutex_unlock(&sysv_ipc_lock);

	/* Releases the removed queue's messages, outside the lock. */
	msq_free_list(dead);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Succeeded: the queue is gone. */
	return 0;
}

/*
 * Removes the queue an identifier names; caller holds the lock.
 *
 * The queue's messages come back through the argument, to be released
 * after the lock is dropped.
 */
static int
msq_rmid_locked(
	int id,
	struct sysv_msg **dead)
{
	uint32_t slot;
	uint32_t generation;
	int error;

	/* Finds the queue and checks the caller may remove it. */
	error = msq_lookup_locked(id, 0, 1, &slot, &generation);
	if (error != 0)
		return error;

	/* Takes the messages off the queue and out of the system-wide counts. */
	*dead = msqs[slot].first;
	msg_total_bytes -= msqs[slot].cbytes;
	msg_total_count -= msqs[slot].qnum;

	/* Frees the slot and advances its generation so the identifier dies. */
	kern_memset(&msqs[slot], 0, sizeof(msqs[slot]));
	msq_generation[slot] = ipc_logic_generation_next(generation, KERN_SYSV_MSG_SLOTS);

	/* Wakes the waiters, who will find the identifier gone. */
	waitq_wake_all(&sysv_ipc_waitq);

	/* Succeeded: the queue is removed. */
	return 0;
}

/*
 * Describes the queue in one table slot, for listing tools.
 *
 * Arguments after the operation: the slot number and the user structure.
 * Returns the queue's identifier; an empty slot is EINVAL and a queue the
 * caller may not read is EACCES.
 */
static intptr_t
msq_stat_slot(
	const uintptr_t args[6])
{
	struct kern_msqid_ds ds;
	int error;
	int id;

	/* Starts from a cleared structure, so a refusal copies nothing odd. */
	kern_memset(&ds, 0, sizeof(ds));
	id = 0;

	/* A slot past the table names nothing. */
	if (args[1] >= KERN_SYSV_MSG_SLOTS)
		return -EINVAL;

	/* Reads the slot under the lock. */
	mutex_lock(&sysv_ipc_lock);

	error = msq_stat_slot_locked((uint32_t)args[1], &ds, &id);

	mutex_unlock(&sysv_ipc_lock);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Copies the description out, now that the lock is released. */
	error = copyout(&ds, args[2], sizeof(ds));
	if (error != 0)
		return -error;

	/* Succeeded: the identifier of the queue in the slot. */
	return (intptr_t)id;
}

/*
 * Describes the queue in a slot and names it; caller holds the lock.
 */
static int
msq_stat_slot_locked(
	uint32_t slot,
	struct kern_msqid_ds *ds,
	int *id)
{
	int error;

	/* An empty slot has no queue to describe. */
	if (msqs[slot].used == 0)
		return EINVAL;

	/* The caller must be allowed to read the queue. */
	error = sysv_ipc_access(&msqs[slot].perm, IPC_LOGIC_READ);
	if (error != 0)
		return error;

	/* Describes the queue and names it. */
	msq_fill_ds(&msqs[slot], ds);
	*id = ipc_logic_id_make(slot, msqs[slot].perm.seq, KERN_SYSV_MSG_SLOTS);

	/* Succeeded: the slot's queue is described. */
	return 0;
}

/*
 * Chooses the flags a wait is made with.
 *
 * A caller that can be cancelled lets a pthread cancel end the wait; any
 * other lets only a signal end it.
 */
static unsigned
msq_wait_flags(
	uint32_t control)
{
	unsigned flags;

	/* Every wait can be ended by a signal. */
	flags = WAITQ_INTERRUPTIBLE;

	/* A cancellable caller also lets a cancel end the wait. */
	if ((control & KERN_SYSV_MSG_CANCELABLE) != 0)
		flags |= WAITQ_CANCELABLE;

	/* Reports the flags. */
	return flags;
}

/*
 * Tells whether the queue a call started with is still in its slot.
 *
 * Caller holds the lock.  1 when the slot is used and has the generation.
 */
static int
msq_still_present_locked(
	uint32_t slot,
	uint32_t generation)
{
	/* A freed slot holds no queue. */
	if (msqs[slot].used == 0)
		return 0;

	/* A slot that another queue took holds a different one. */
	if (msqs[slot].perm.seq != generation)
		return 0;

	/* Succeeded: the queue is the one the call started with. */
	return 1;
}

/*
 * Waits for the message-queue system to change, counting the caller among
 * the senders or the receivers of its queue meanwhile; caller holds the
 * lock.
 *
 * Reports 0 after a wakeup and EINTR when a signal or a cancel ended the
 * wait; the caller then tests its condition again.
 */
static int
msq_wait_locked(
	uint32_t slot,
	uint32_t generation,
	unsigned sending,
	unsigned flags)
{
	uint64_t observed;
	int present;
	int error;

	/* Counts the caller among the waiters of the queue. */
	if (sending != 0)
		msqs[slot].send_waiters++;
	else
		msqs[slot].receive_waiters++;

	/* Sleeps until any change, a signal or a cancel. */
	observed = waitq_sequence(&sysv_ipc_waitq);
	error = sysv_ipc_sleep(observed, 0, flags);

	/* The queue may have been removed meanwhile, and its slot reused. */
	present = msq_still_present_locked(slot, generation);
	if (present == 0)
		return error;

	/* Takes the caller off the count. */
	if (sending != 0) {
		if (msqs[slot].send_waiters != 0)
			msqs[slot].send_waiters--;
	} else {
		if (msqs[slot].receive_waiters != 0)
			msqs[slot].receive_waiters--;
	}

	/* Reports why the wait ended. */
	return error;
}

/*
 * Sends a message.
 *
 * Arguments after the operation: the identifier and the address of a
 * struct kern_sysv_msg_args.  The message and its text are taken before
 * the lock, so a bad text address fails with nothing queued.
 */
static intptr_t
msq_send(
	const uintptr_t args[6])
{
	struct kern_sysv_msg_args margs;
	struct sysv_msg *message;
	int error;
	int id;

	/* Reads the call's arguments. */
	id = (int)args[1];
	error = copyin(args[2], &margs, sizeof(margs));
	if (error != 0)
		return -error;

	/* A control bit this kernel does not know is refused. */
	if ((margs.control & ~KERN_SYSV_MSG_CANCELABLE) != 0)
		return -EINVAL;

	/* A message type below one is refused. */
	if (margs.type < 1)
		return -EINVAL;

	/* A text longer than any message may be is refused. */
	if (margs.size > KERN_SYSV_MSGMAX)
		return -EINVAL;

	/* Allocates the message and its text before the lock is taken. */
	message = kern_malloc(sizeof(*message) + (size_t)margs.size);
	if (message == NULL)
		return -ENOMEM;

	/* Fills the header. */
	message->next = NULL;
	message->type = margs.type;
	message->size = (size_t)margs.size;

	/* Copies the text in, while no lock is held. */
	if (margs.size != 0) {
		error = copyin((uintptr_t)margs.text, message->text, (size_t)margs.size);
		if (error != 0) {
			kern_free(message);
			return -error;
		}
	}

	/* Queues the message under the lock. */
	mutex_lock(&sysv_ipc_lock);

	error = msq_send_locked(id, &margs, message);

	mutex_unlock(&sysv_ipc_lock);

	/* A message that was not queued is released. */
	if (error != 0) {
		kern_free(message);
		return -error;
	}

	/* Succeeded: the message is queued. */
	return 0;
}

/*
 * Tells whether a message of size bytes fits in a queue and in the system
 * totals; caller holds the lock.
 */
static unsigned
msq_fits_locked(
	const struct sysv_msq *queue,
	uint64_t size)
{
	/* The queue's own byte limit. */
	if (queue->cbytes + size > queue->qbytes)
		return 0;

	/* The system-wide byte total. */
	if (msg_total_bytes + size > KERN_SYSV_MSG_TOTAL_BYTES)
		return 0;

	/* The system-wide message count. */
	if (msg_total_count + 1U > KERN_SYSV_MSG_TOTAL_COUNT)
		return 0;

	/* Succeeded: the message fits. */
	return 1;
}

/*
 * Puts a message at the end of a queue and wakes the waiters; caller holds
 * the lock.
 */
static void
msq_append_locked(
	struct sysv_msq *queue,
	struct sysv_msg *message)
{
	struct process *process;

	/* Links the message at the tail. */
	message->next = NULL;
	if (queue->last != NULL)
		queue->last->next = message;
	else
		queue->first = message;

	/* Makes the message the new tail. */
	queue->last = message;

	/* Counts the message in the queue and in the system. */
	queue->qnum++;
	queue->cbytes += message->size;
	msg_total_bytes += message->size;
	msg_total_count++;

	/* Records the sender and the time. */
	process = curthread->proc;
	queue->lspid = (int32_t)process->pid;
	queue->stime = sysv_ipc_now();

	/* Wakes the receivers, and any sender that a change may let in. */
	waitq_wake_all(&sysv_ipc_waitq);
}

/*
 * Tries to queue a message until it is queued, fails or is interrupted;
 * caller holds the lock, which a wait releases and takes again.
 *
 * Reports 0 when the message is now in the queue, which owns it; any other
 * result leaves it to the caller.
 */
static int
msq_send_locked(
	int id,
	const struct kern_sysv_msg_args *margs,
	struct sysv_msg *message)
{
	uint32_t slot;
	uint32_t generation;
	unsigned waited;
	unsigned fits;
	unsigned flags;
	int present;
	int error;

	/* Finds the queue the identifier names. */
	error = msq_find_locked(id, &slot, &generation);
	if (error != 0)
		return error;

	/* Chooses how a wait may be ended. */
	flags = msq_wait_flags(margs->control);

	/* Tries to queue the message, waiting for room when it must. */
	waited = 0;
	for (;;) {
		/* After a wait the queue must still be the one the call began with. */
		if (waited != 0) {
			present = msq_still_present_locked(slot, generation);
			if (present == 0)
				return EIDRM;
		}

		/* The caller must still be allowed to write. */
		error = sysv_ipc_access(&msqs[slot].perm, IPC_LOGIC_WRITE);
		if (error != 0)
			return error;

		/* A message larger than the queue's limit can never fit. */
		if (margs->size > msqs[slot].qbytes)
			return EINVAL;

		/* Queues the message when there is room. */
		fits = msq_fits_locked(&msqs[slot], margs->size);
		if (fits != 0) {
			msq_append_locked(&msqs[slot], message);
			return 0;
		}

		/* The caller asked not to wait. */
		if ((margs->flags & KERN_IPC_NOWAIT) != 0)
			return EAGAIN;

		/* Waits for room, then tries again unless interrupted. */
		error = msq_wait_locked(slot, generation, 1, flags);
		if (error != 0)
			return error;

		/* From now on the queue must be checked against removal. */
		waited = 1;
	}
}

/*
 * Walks a queue from its head asking the rule about each message, and
 * reports the one the receive takes, or NULL.  Caller holds the lock.
 */
static struct sysv_msg *
msq_pick_locked(
	const struct sysv_msq *queue,
	int64_t msgtyp,
	unsigned except)
{
	struct sysv_msg *message;
	struct sysv_msg *best;
	unsigned verdict;
	unsigned have_best;
	int64_t best_type;

	/* Starts with no candidate. */
	best = NULL;
	have_best = 0;
	best_type = 0;

	/* Asks the rule about each message in arrival order. */
	for (message = queue->first; message != NULL; message = message->next) {
		verdict = ipc_logic_msg_step(msgtyp, except, have_best, best_type, message->type);

		/* A message the request does not want is passed over. */
		if (verdict == IPC_LOGIC_MSG_SKIP)
			continue;

		/* The message is the candidate, or the final answer. */
		best = message;
		have_best = 1;
		best_type = message->type;

		/* The rule ends the walk at this message. */
		if (verdict == IPC_LOGIC_MSG_TAKE)
			break;
	}

	/* Reports the message chosen, if any. */
	return best;
}

/*
 * Takes a message off a queue and out of the counts, and wakes the senders;
 * caller holds the lock.
 */
static void
msq_unlink_locked(
	struct sysv_msq *queue,
	struct sysv_msg *message)
{
	struct sysv_msg *previous;
	struct process *process;

	/* Finds the message the previous one points to. */
	previous = NULL;
	if (queue->first != message) {
		previous = queue->first;
		while (previous->next != message)
			previous = previous->next;
	}

	/* Unlinks the message from the list. */
	if (previous != NULL)
		previous->next = message->next;
	else
		queue->first = message->next;

	/* The tail moves back when the last message left. */
	if (queue->last == message)
		queue->last = previous;

	/* Leaves the message standing alone. */
	message->next = NULL;

	/* Takes the message out of the queue's and the system's counts. */
	queue->qnum--;
	queue->cbytes -= message->size;
	msg_total_bytes -= message->size;
	msg_total_count--;

	/* Records the receiver and the time. */
	process = curthread->proc;
	queue->lrpid = (int32_t)process->pid;
	queue->rtime = sysv_ipc_now();

	/* Wakes the senders that waited for room. */
	waitq_wake_all(&sysv_ipc_waitq);
}

/*
 * Receives a message.
 *
 * Arguments after the operation: the identifier and the address of a
 * struct kern_sysv_msg_args, whose type is the message type asked for and
 * whose size is the room in the caller's buffer.  Returns the bytes copied
 * out and writes the received type back.  A message the caller's memory
 * cannot take is lost.
 */
static intptr_t
msq_receive(
	const uintptr_t args[6])
{
	struct kern_sysv_msg_args margs;
	struct sysv_msg *message;
	size_t copied;
	int64_t type;
	int error;
	int id;

	/* Reads the call's arguments. */
	id = (int)args[1];
	error = copyin(args[2], &margs, sizeof(margs));
	if (error != 0)
		return -error;

	/* A control bit this kernel does not know is refused. */
	if ((margs.control & ~KERN_SYSV_MSG_CANCELABLE) != 0)
		return -EINVAL;

	/* Takes the message off the queue under the lock. */
	message = NULL;
	mutex_lock(&sysv_ipc_lock);

	error = msq_receive_locked(id, &margs, &message);

	mutex_unlock(&sysv_ipc_lock);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* A message longer than the buffer is cut when the caller allowed it. */
	copied = message->size;
	if (copied > margs.size)
		copied = (size_t)margs.size;

	/* Keeps the type to write back after the message is released. */
	type = message->type;

	/* Copies the text out, while no lock is held. */
	if (copied != 0) {
		error = copyout(message->text, (uintptr_t)margs.text, copied);
		if (error != 0) {
			kern_free(message);
			return -error;
		}
	}

	/* Writes the received type back to the caller's structure. */
	error = copyout(&type, args[2] + offsetof(struct kern_sysv_msg_args, type), sizeof(type));
	kern_free(message);
	if (error != 0)
		return -error;

	/* Succeeded: the number of bytes copied. */
	return (intptr_t)copied;
}

/*
 * Tries to take a message until one is taken, the call fails or it is
 * interrupted; caller holds the lock, which a wait releases and takes
 * again.
 *
 * Reports 0 with the message, already off the queue and now the caller's,
 * or an error with no message.
 */
static int
msq_receive_locked(
	int id,
	const struct kern_sysv_msg_args *margs,
	struct sysv_msg **taken)
{
	struct sysv_msg *message;
	uint32_t slot;
	uint32_t generation;
	unsigned except;
	unsigned waited;
	unsigned flags;
	int present;
	int error;

	/* Finds the queue the identifier names. */
	error = msq_find_locked(id, &slot, &generation);
	if (error != 0)
		return error;

	/* Chooses how a wait may be ended, and whether the except flag is set. */
	flags = msq_wait_flags(margs->control);
	except = 0;
	if ((margs->flags & KERN_MSG_EXCEPT) != 0)
		except = 1;

	/* Tries to take a message, waiting for one when there is none. */
	waited = 0;
	for (;;) {
		/* After a wait the queue must still be the one the call began with. */
		if (waited != 0) {
			present = msq_still_present_locked(slot, generation);
			if (present == 0)
				return EIDRM;
		}

		/* The caller must still be allowed to read. */
		error = sysv_ipc_access(&msqs[slot].perm, IPC_LOGIC_READ);
		if (error != 0)
			return error;

		/* Asks the rule which message the request takes. */
		message = msq_pick_locked(&msqs[slot], margs->type, except);
		if (message != NULL)
			break;

		/* The caller asked not to wait. */
		if ((margs->flags & KERN_IPC_NOWAIT) != 0)
			return ENOMSG;

		/* Waits for a message, then tries again unless interrupted. */
		error = msq_wait_locked(slot, generation, 0, flags);
		if (error != 0)
			return error;

		/* From now on the queue must be checked against removal. */
		waited = 1;
	}

	/* A message too long for the buffer stays queued unless it may be cut. */
	if (message->size > margs->size) {
		if ((margs->flags & KERN_MSG_NOERROR) == 0)
			return E2BIG;
	}

	/* Takes the message off the queue. */
	msq_unlink_locked(&msqs[slot], message);
	*taken = message;

	/* Succeeded: the message is the caller's. */
	return 0;
}
