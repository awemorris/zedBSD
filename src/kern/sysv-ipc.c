/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The common part of System V interprocess communication and the
 * semaphores.
 *
 * Every System V table and the POSIX message-queue table share one mutex
 * and one wait queue.  A change to a value, a queue or an object wakes
 * every waiter, and each waiter tests its own condition again; speed is
 * not a goal, so there is no per-object lock or queue.
 *
 * Every blocking call has the same shape.  With the lock held it tests its
 * condition; if it must wait, it reads the wait queue's sequence, sleeps
 * with the lock released, and on wakeup checks that the object still has
 * the generation it started with (otherwise the identifier was removed)
 * before testing again.  Whoever changes a value or an object wakes the
 * queue while holding the lock.
 *
 * A semaphore operation list is tried on a copy of the values, so a list
 * that cannot finish leaves nothing changed, and it takes effect as a whole
 * or not at all.  The undo records of all processes live in one list, since
 * the process structure carries no semaphore state; a process's records are
 * applied when it ends, and survive an exec.
 *
 * Calls that copy to or from the user's memory do so outside the lock, in
 * a buffer taken before the lock, because a copy may fault and sleep.
 */

#include "kern/sysv-ipc.h"

#include "kern/clock.h"
#include "kern/cred.h"
#include "kern/ipc-logic.h"
#include "kern/kmem.h"
#include "kern/posix-mq.h"
#include "kern/process.h"
#include "kern/thread.h"
#include "kern/uaccess.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>
#include <stdint.h>

/*
 * One semaphore of a set.
 *
 * pid is the process that last changed the value, and ncnt and zcnt count
 * the threads waiting for the value to grow and to reach zero.
 */
struct sysv_sem {
	uint16_t value;
	int32_t pid;
	uint32_t ncnt, zcnt;
};

/*
 * One slot of the semaphore table.
 *
 * An unused slot is free; a used one holds a set of nsems semaphores in
 * sems, which is allocated with the set and released after the set is
 * removed.
 */
struct sysv_sem_set {
	unsigned used;
	struct kern_sysv_perm perm;
	uint32_t nsems;
	int64_t otime, ctime;
	struct sysv_sem *sems;
};

/*
 * One undo record: the adjustment a process owes one semaphore of a set.
 *
 * The record exists from the first operation done with the undo flag until
 * the process ends, or the semaphore is set, or the set is removed.
 */
struct sysv_sem_undo {
	struct sysv_sem_undo *next;
	struct process *process;
	int id;
	uint16_t num;
	int32_t adjustment;
};

/*
 * Memory a semaphore operation needs, taken before the lock is.
 *
 * sops is the caller's operation list and values the trial copy of a
 * set's values.  The pending arrays hold, per semaphore the list touches
 * with the undo flag, the record it will change (NULL when a new one is
 * needed) and the adjustment it will hold.  spare holds new records, one
 * per undoable operation, that are linked in when they are needed and
 * released otherwise.
 */
struct sysv_sem_work {
	struct kern_sembuf sops[KERN_SYSV_SEMOPM];
	uint16_t values[KERN_SYSV_SEMMSL];
	uint16_t pending_num[KERN_SYSV_SEMOPM];
	int32_t pending_adjustment[KERN_SYSV_SEMOPM];
	struct sysv_sem_undo *pending_entry[KERN_SYSV_SEMOPM];
	struct sysv_sem_undo *spare;
};

/*
 * Guards every System V table and the POSIX message-queue table.
 *
 * It is initialized once by sysv_ipc_init and lives as long as the kernel.
 * A thread that waits releases it while asleep and holds it again on wake.
 */
struct mutex sysv_ipc_lock;

/*
 * Woken whenever a semaphore value, a queue or an object changes.
 *
 * Its sequence number only grows; a waiter that sampled it under the lock
 * and finds it unchanged on sleeping has missed no wakeup.
 */
struct wait_queue sysv_ipc_waitq;

/*
 * The semaphore table.
 *
 * Guarded by sysv_ipc_lock.  A slot is free when its used flag is zero.
 */
static struct sysv_sem_set sem_sets[KERN_SYSV_SEM_SLOTS];

/*
 * The generation the next set created in each slot receives.
 *
 * Guarded by sysv_ipc_lock.  Zero means the slot was never used, which is
 * the same as generation one.  A removed set leaves the slot with the
 * following generation, so the old identifier stops matching.
 */
static uint32_t sem_generation[KERN_SYSV_SEM_SLOTS];

/*
 * Every undo record of every process, newest first.
 *
 * Guarded by sysv_ipc_lock.  A process's records are removed when it ends.
 */
static struct sysv_sem_undo *sem_undos;

/*
 * The number of records in sem_undos.
 *
 * Guarded by sysv_ipc_lock, and kept equal to the length of the list so the
 * system-wide limit on records can be checked without walking it.
 */
static unsigned sem_undo_count;

static intptr_t sem_get(const uintptr_t args[6]);
static intptr_t sem_ctl(const uintptr_t args[6]);
static intptr_t sem_stat_slot(const uintptr_t args[6]);
static intptr_t sem_op(const uintptr_t args[6]);
static int sem_find_locked(int id, uint32_t *slot, uint32_t *generation);
static int sem_lookup_locked(int id, unsigned want, unsigned need_owner, uint32_t *slot, uint32_t *generation);
static int sem_find_key_locked(int32_t key, uint32_t *slot);
static int sem_free_slot_locked(uint32_t *slot);
static void sem_fill_ds(const struct sysv_sem_set *set, struct kern_semid_ds *ds);
static int sem_get_locked(int32_t key, uint32_t nsems, uint32_t flags, struct sysv_sem **fresh, int *id);
static intptr_t sem_ctl_rmid(int id);
static int sem_rmid_locked(int id, struct sysv_sem **sems, struct sysv_sem_undo **dead);
static intptr_t sem_ctl_set(int id, uintptr_t address);
static int sem_set_locked(int id, const struct kern_semid_ds *ds);
static intptr_t sem_ctl_stat(int id, uintptr_t address);
static int sem_stat_locked(int id, struct kern_semid_ds *ds);
static intptr_t sem_ctl_getall(int id, uintptr_t address);
static int sem_getall_locked(int id, uint16_t *values, uint32_t *nsems);
static intptr_t sem_ctl_setall(int id, uintptr_t address);
static int sem_setall_size_locked(int id, uint32_t *generation, uint32_t *nsems);
static int sem_setall_locked(int id, uint32_t generation, uint32_t nsems, const uint16_t *values, struct sysv_sem_undo **dead);
static intptr_t sem_ctl_value(int id, uint32_t semnum, uint32_t command, uintptr_t argument);
static int sem_value_locked(int id, uint32_t semnum, uint32_t command, int32_t value, intptr_t *result, struct sysv_sem_undo **dead);
static int sem_stat_slot_locked(uint32_t slot, struct kern_semid_ds *ds, int *id);
static struct sysv_sem_undo *sem_undo_find_locked(const struct process *process, int id, uint16_t num);
static unsigned sem_undo_count_process_locked(const struct process *process);
static void sem_undo_discard_locked(int id, unsigned whole_set, uint16_t num, struct sysv_sem_undo **dead);
static void sem_undo_free(struct sysv_sem_undo *list);
static struct sysv_sem_undo *sem_undo_reserve(uint32_t count);
static unsigned sem_ops_need(const struct kern_sembuf *sops, uint32_t nsops, unsigned zero_ops);
static int sem_undo_plan_locked(int id, struct sysv_sem_work *work, uint32_t nsops, uint32_t *pending);
static int sem_op_commit_locked(struct sysv_sem_set *set, int id, struct sysv_sem_work *work, uint32_t nsops);
static int sem_op_locked(int id, struct sysv_sem_work *work, uint32_t nsops);
static int sem_op_wait_locked(uint32_t slot, uint32_t generation, uint32_t num, unsigned decrease);

/*
 * Prepares the lock and the wait queue.
 *
 * The shared-memory part prepares its own lock here as well.
 */
void
sysv_ipc_init(
	void)
{
	/* Prepares the one lock every table is guarded by. */
	(void)mutex_init(&sysv_ipc_lock, LOCK_RANK_SYSV_IPC, "sysv ipc");

	/* Prepares the queue every waiter sleeps on. */
	waitq_init(&sysv_ipc_waitq, "sysv ipc");

	/* Prepares the shared-memory attach-count lock. */
	sysv_shm_init();
}

/*
 * Checks an access to an object against the calling thread's credential.
 *
 * Reports zero when the access is allowed and EACCES when it is not.
 */
int
sysv_ipc_access(
	const struct kern_sysv_perm *perm,
	unsigned want)
{
	const struct ucred *cred;
	unsigned superuser;
	int privileged;
	int error;

	/* Refuses a caller that has no credential to judge. */
	cred = cred_current();
	if (cred == NULL)
		return EACCES;

	/* Asks whether the credential is the superuser's. */
	privileged = cred_is_superuser(cred);
	superuser = 0;
	if (privileged != 0)
		superuser = 1;

	/* Applies the permission rule with the effective identities. */
	error = ipc_logic_sysv_access(perm, cred->euid, cred->egid, superuser, want);
	if (error != 0)
		return error;

	/* Succeeded: the access is allowed. */
	return 0;
}

/*
 * Tells whether the caller may change an object's ownership or remove it.
 *
 * The owner, the creator and the superuser may.
 */
int
sysv_ipc_owner(
	const struct kern_sysv_perm *perm)
{
	const struct ucred *cred;
	int privileged;

	/* A caller without a credential owns nothing. */
	cred = cred_current();
	if (cred == NULL)
		return 0;

	/* The superuser may change any object. */
	privileged = cred_is_superuser(cred);
	if (privileged != 0)
		return 1;

	/* The owner may change the object. */
	if (cred->euid == perm->uid)
		return 1;

	/* So may the creator. */
	if (cred->euid == perm->cuid)
		return 1;

	/* Anyone else may not. */
	return 0;
}

/*
 * Fills a new object's ownership and permission from the caller.
 *
 * Owner and creator both become the caller's effective identities, and the
 * low nine bits of the flags become the permission mode.
 */
void
sysv_ipc_perm_init(
	struct kern_sysv_perm *perm,
	int32_t key,
	uint32_t flags,
	uint32_t generation)
{
	const struct ucred *cred;

	/* Clears every field, including the reserved one. */
	kern_memset(perm, 0, sizeof(*perm));

	/* Takes the identities from the caller, when it has any. */
	cred = cred_current();
	if (cred != NULL) {
		perm->uid = cred->euid;
		perm->cuid = cred->euid;
		perm->gid = cred->egid;
		perm->cgid = cred->egid;
	}

	/* Records the permission, the key and the slot's generation. */
	perm->mode = flags & 0777U;
	perm->key = key;
	perm->seq = generation;
}

/*
 * Reports the real-time clock in whole seconds, rounded down.
 */
int64_t
sysv_ipc_now(
	void)
{
	time_t seconds;
	long nanoseconds;

	/* Reads the real-time clock. */
	seconds = 0;
	nanoseconds = 0;
	clock_realtime(&seconds, &nanoseconds);

	/* Reports the seconds, which never run ahead of the present. */
	return (int64_t)seconds;
}

/*
 * Sleeps with the lock held until the wait queue moves on.
 *
 * The wait also ends at the deadline or when the thread is interrupted.  A
 * sequence that already moved on is not an error: the caller tests its
 * condition again.
 */
int
sysv_ipc_sleep(
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	unsigned cancelled;
	int error;

	/* Reads whether a pthread cancel is already pending. */
	cancelled = 0;
	if ((flags & WAITQ_CANCELABLE) != 0)
		cancelled = atomic_raw_load_acquire(&curthread->cancel_pending);

	/* A cancellation that already arrived ends the wait before it starts. */
	if (cancelled != 0)
		return EINTR;

	/* Sleeps on the shared queue, giving up the lock meanwhile. */
	error = mutex_wait(&sysv_ipc_lock, &sysv_ipc_waitq, observed, deadline, flags);

	/* A sequence that moved on means a change happened: test again. */
	if (error == EAGAIN)
		return 0;

	/* Reports a wakeup, an interruption or a timeout. */
	return error;
}

/*
 * Undoes the process's semaphore operations and detaches its segments.
 *
 * No lock is held by the caller.  A process that borrows its parent's
 * address space keeps the segments, which are the parent's.
 */
void
sysv_ipc_process_exit(
	struct process *process)
{
	struct sysv_sem_undo *mine;
	struct sysv_sem_undo *record;
	struct sysv_sem_undo **link;
	struct sysv_sem_set *set;
	uint32_t slot;
	uint32_t generation;
	int error;

	/* Takes the lock the semaphore tables are guarded by. */
	mutex_lock(&sysv_ipc_lock);

	/* Moves every record the process owns off the shared list. */
	mine = NULL;
	link = &sem_undos;
	while (*link != NULL) {
		record = *link;
		if (record->process != process) {
			link = &record->next;
			continue;
		}

		/* Detaches the record and keeps it for the next step. */
		*link = record->next;
		sem_undo_count--;
		record->next = mine;
		mine = record;
	}

	/* Applies each adjustment to the semaphore it was owed to, if the set is still there. */
	for (record = mine; record != NULL; record = record->next) {
		error = ipc_logic_id_split(record->id, KERN_SYSV_SEM_SLOTS, &slot, &generation);
		if (error != 0)
			continue;

		/* A removed slot has nothing to adjust. */
		set = &sem_sets[slot];
		if (set->used == 0)
			continue;

		/* A reused slot belongs to another set. */
		if (set->perm.seq != generation)
			continue;

		/* A semaphore number the set does not have is skipped. */
		if (record->num >= set->nsems)
			continue;

		/* Adds what the process owed, clamped, leaving the last pid alone. */
		set->sems[record->num].value = ipc_logic_semadj_apply(set->sems[record->num].value, record->adjustment);
	}

	/* Wakes every waiter, since some value may have changed. */
	waitq_wake_all(&sysv_ipc_waitq);

	mutex_unlock(&sysv_ipc_lock);

	/* Releases the detached records outside the lock. */
	sem_undo_free(mine);

	/* A process on a borrowed address space owns no segments. */
	if (process->vfork_wait == NULL)
		sysv_shm_process_detach(process);

	/* Removes the process's message-queue notifications as well. */
	posix_mq_process_exit(process);
}

/*
 * Detaches the process's segments before exec replaces its image.
 *
 * The semaphore adjustments stay with the process through the exec.
 */
void
sysv_ipc_exec(
	struct process *process)
{
	/* A process on a borrowed address space owns no segments. */
	if (process->vfork_wait == NULL)
		sysv_shm_process_detach(process);
}

/*
 * Runs the semaphore system call.
 *
 * The first argument selects the operation; an operation of another
 * facility is refused.  A failure is returned as a negative error number.
 */
intptr_t
sys_sysv_sem_call(
	const uintptr_t args[6])
{
	intptr_t result;

	/* Dispatches on the operation. */
	switch ((uint32_t)args[0]) {
	case KERN_SYSV_GET:
		result = sem_get(args);
		break;
	case KERN_SYSV_CTL:
		result = sem_ctl(args);
		break;
	case KERN_SYSV_STAT_SLOT:
		result = sem_stat_slot(args);
		break;
	case KERN_SYSV_SLOT_COUNT:
		result = (intptr_t)KERN_SYSV_SEM_SLOTS;
		break;
	case KERN_SYSV_SEM_OP:
		result = sem_op(args);
		break;
	default:
		result = -EINVAL;
		break;
	}

	/* Reports the operation's result. */
	return result;
}

/*
 * Finds the set an identifier names.
 *
 * The identifier must carry the generation the slot has now, so an
 * identifier of a removed set never names its successor.  Caller holds the
 * lock.
 */
static int
sem_find_locked(
	int id,
	uint32_t *slot,
	uint32_t *generation)
{
	int error;

	/* Splits the identifier into slot and generation. */
	error = ipc_logic_id_split(id, KERN_SYSV_SEM_SLOTS, slot, generation);
	if (error != 0)
		return error;

	/* A free slot names nothing. */
	if (sem_sets[*slot].used == 0)
		return EINVAL;

	/* A slot of another generation names another set. */
	if (sem_sets[*slot].perm.seq != *generation)
		return EINVAL;

	/* Succeeded: the identifier names a live set. */
	return 0;
}

/*
 * Finds the set an identifier names and checks the caller's right to it.
 *
 * With need_owner the caller must be the owner, the creator or the
 * superuser (EPERM otherwise); without it the caller needs the access in
 * want, if any (EACCES otherwise).  Caller holds the lock.
 */
static int
sem_lookup_locked(
	int id,
	unsigned want,
	unsigned need_owner,
	uint32_t *slot,
	uint32_t *generation)
{
	int owner;
	int error;

	/* Finds the set. */
	error = sem_find_locked(id, slot, generation);
	if (error != 0)
		return error;

	/* A change of ownership or a removal is for the owner. */
	if (need_owner != 0) {
		owner = sysv_ipc_owner(&sem_sets[*slot].perm);
		if (owner == 0)
			return EPERM;

		/* Succeeded: the caller owns the set. */
		return 0;
	}

	/* Any other use needs the access the caller asked for. */
	if (want != 0) {
		error = sysv_ipc_access(&sem_sets[*slot].perm, want);
		if (error != 0)
			return error;
	}

	/* Succeeded: the caller may use the set. */
	return 0;
}

/*
 * Finds the slot of the set with a key; EINVAL when there is none.
 */
static int
sem_find_key_locked(
	int32_t key,
	uint32_t *slot)
{
	uint32_t index;

	/* Scans the table for a used slot with this key. */
	for (index = 0; index < KERN_SYSV_SEM_SLOTS; index++) {
		/* A free slot has no key. */
		if (sem_sets[index].used == 0)
			continue;

		/* A set with another key is not the one. */
		if (sem_sets[index].perm.key != key)
			continue;

		/* Succeeded: the slot holds the set. */
		*slot = index;
		return 0;
	}

	/* No set has the key. */
	return EINVAL;
}

/*
 * Finds a free slot; ENOSPC when the table is full.
 */
static int
sem_free_slot_locked(
	uint32_t *slot)
{
	uint32_t index;

	/* Scans the table for a slot that is not in use. */
	for (index = 0; index < KERN_SYSV_SEM_SLOTS; index++) {
		if (sem_sets[index].used != 0)
			continue;

		/* Succeeded: the slot is free. */
		*slot = index;
		return 0;
	}

	/* Every slot is in use. */
	return ENOSPC;
}

/*
 * Fills the user-visible description of a set.
 */
static void
sem_fill_ds(
	const struct sysv_sem_set *set,
	struct kern_semid_ds *ds)
{
	/* Clears the whole structure, including its reserved words. */
	kern_memset(ds, 0, sizeof(*ds));

	/* Copies the set's ownership, times and size. */
	ds->perm = set->perm;
	ds->otime = set->otime;
	ds->ctime = set->ctime;
	ds->nsems = set->nsems;
}

/*
 * Gets the identifier of the set with a key, creating it if asked.
 *
 * Arguments after the operation: key, number of semaphores, flags.
 */
static intptr_t
sem_get(
	const uintptr_t args[6])
{
	struct sysv_sem *fresh;
	uint32_t nsems;
	uint32_t flags;
	int32_t key;
	int error;
	int id;

	/* Reads the call's arguments. */
	key = (int32_t)args[1];
	nsems = (uint32_t)args[2];
	flags = (uint32_t)args[3];
	id = 0;

	/*
	 * Allocates the semaphores before the lock is taken, in case the set
	 * has to be created.  A size no set may have allocates nothing.
	 */
	fresh = NULL;
	if (nsems != 0 && nsems <= KERN_SYSV_SEMMSL) {
		fresh = kern_calloc(nsems, sizeof(struct sysv_sem));
		if (fresh == NULL)
			return -ENOMEM;
	}

	/* Finds or makes the set under the lock. */
	mutex_lock(&sysv_ipc_lock);

	error = sem_get_locked(key, nsems, flags, &fresh, &id);

	mutex_unlock(&sysv_ipc_lock);

	/* Releases the semaphores a set that was not made did not take. */
	if (fresh != NULL)
		kern_free(fresh);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Succeeded: the identifier of the set. */
	return (intptr_t)id;
}

/*
 * Finds the set with a key or makes a new one; caller holds the lock.
 *
 * A new set takes the memory in *fresh and clears the pointer, so the
 * caller releases only what stayed unused.
 */
static int
sem_get_locked(
	int32_t key,
	uint32_t nsems,
	uint32_t flags,
	struct sysv_sem **fresh,
	int *id)
{
	uint32_t slot;
	uint32_t generation;
	unsigned found;
	unsigned create;
	unsigned want;
	int error;

	/* Looks for a set that already has the key. */
	slot = 0;
	found = 0;
	if (key != KERN_IPC_PRIVATE) {
		error = sem_find_key_locked(key, &slot);
		if (error == 0)
			found = 1;
	}

	/* Decides between using the set that exists and making a new one. */
	create = 0;
	error = ipc_logic_get_action(found, key, flags, &create);
	if (error != 0)
		return error;

	/* Uses the set that exists. */
	if (create == 0) {
		/* A set that exists may not be asked to hold more semaphores. */
		if (nsems > sem_sets[slot].nsems)
			return EINVAL;

		/* The permission bits of the call say what access is wanted. */
		want = 0;
		if ((flags & 0444U) != 0)
			want |= IPC_LOGIC_READ;

		/* Any write bit asks for write access. */
		if ((flags & 0222U) != 0)
			want |= IPC_LOGIC_WRITE;

		/* No permission bits means no access is asked. */
		if (want != 0) {
			error = sysv_ipc_access(&sem_sets[slot].perm, want);
			if (error != 0)
				return error;
		}

		/* Succeeded: names the existing set. */
		*id = ipc_logic_id_make(slot, sem_sets[slot].perm.seq, KERN_SYSV_SEM_SLOTS);
		return 0;
	}

	/* A new set needs a valid size. */
	if (*fresh == NULL)
		return EINVAL;

	/* A new set needs a free slot. */
	error = sem_free_slot_locked(&slot);
	if (error != 0)
		return error;

	/* Fills the slot with the new set. */
	generation = sem_generation[slot];
	if (generation == 0)
		generation = 1;

	/* Takes the slot and fills in the set. */
	sem_sets[slot].used = 1;
	sysv_ipc_perm_init(&sem_sets[slot].perm, key, flags, generation);
	sem_sets[slot].nsems = nsems;
	sem_sets[slot].otime = 0;
	sem_sets[slot].ctime = sysv_ipc_now();
	sem_sets[slot].sems = *fresh;
	*fresh = NULL;

	/* Succeeded: names the new set. */
	*id = ipc_logic_id_make(slot, generation, KERN_SYSV_SEM_SLOTS);
	return 0;
}

/*
 * Runs one command on a set; the arguments after the operation are the
 * identifier, the semaphore number, the command and the argument.
 */
static intptr_t
sem_ctl(
	const uintptr_t args[6])
{
	uint32_t command;
	intptr_t result;
	int id;

	/* Reads the identifier and the command. */
	id = (int)args[1];
	command = (uint32_t)args[3];

	/* Dispatches on the command. */
	switch (command) {
	case KERN_IPC_RMID:
		result = sem_ctl_rmid(id);
		break;
	case KERN_IPC_SET:
		result = sem_ctl_set(id, args[4]);
		break;
	case KERN_IPC_STAT:
		result = sem_ctl_stat(id, args[4]);
		break;
	case KERN_SEM_GETALL:
		result = sem_ctl_getall(id, args[4]);
		break;
	case KERN_SEM_SETALL:
		result = sem_ctl_setall(id, args[4]);
		break;
	case KERN_SEM_GETPID:
	case KERN_SEM_GETVAL:
	case KERN_SEM_GETNCNT:
	case KERN_SEM_GETZCNT:
	case KERN_SEM_SETVAL:
		result = sem_ctl_value(id, (uint32_t)args[2], command, args[4]);
		break;
	default:
		result = -EINVAL;
		break;
	}

	/* Reports the command's result. */
	return result;
}

/*
 * Removes a set, waking everyone waiting on it.
 *
 * Only the owner, the creator or the superuser may remove a set.
 */
static intptr_t
sem_ctl_rmid(
	int id)
{
	struct sysv_sem_undo *dead;
	struct sysv_sem *sems;
	int error;

	/* Starts with nothing to release. */
	dead = NULL;
	sems = NULL;

	/* Removes the set under the lock. */
	mutex_lock(&sysv_ipc_lock);

	error = sem_rmid_locked(id, &sems, &dead);

	mutex_unlock(&sysv_ipc_lock);

	/* Releases the removed set's semaphores, outside the lock. */
	if (sems != NULL)
		kern_free(sems);

	/* Releases the removed set's undo records. */
	sem_undo_free(dead);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Succeeded: the set is gone. */
	return 0;
}

/*
 * Removes the set an identifier names; caller holds the lock.
 *
 * The semaphores and the undo records come back through the arguments, to
 * be released after the lock is dropped.
 */
static int
sem_rmid_locked(
	int id,
	struct sysv_sem **sems,
	struct sysv_sem_undo **dead)
{
	uint32_t slot;
	uint32_t generation;
	int error;

	/* Finds the set and checks the caller may remove it. */
	error = sem_lookup_locked(id, 0, 1, &slot, &generation);
	if (error != 0)
		return error;

	/* Drops the undo records of the set, which no longer exists. */
	sem_undo_discard_locked(id, 1, 0, dead);

	/* Frees the slot and advances its generation so the identifier dies. */
	*sems = sem_sets[slot].sems;
	sem_sets[slot].sems = NULL;
	sem_sets[slot].used = 0;
	sem_generation[slot] = ipc_logic_generation_next(generation, KERN_SYSV_SEM_SLOTS);

	/* Wakes the waiters, who will find the identifier gone. */
	waitq_wake_all(&sysv_ipc_waitq);

	/* Succeeded: the set is removed. */
	return 0;
}

/*
 * Changes a set's owner, group and permission bits from a user structure.
 *
 * Only the owner, the creator or the superuser may.
 */
static intptr_t
sem_ctl_set(
	int id,
	uintptr_t address)
{
	struct kern_semid_ds ds;
	int error;

	/* Reads the new values before the lock is taken. */
	error = copyin(address, &ds, sizeof(ds));
	if (error != 0)
		return -error;

	/* Changes the set under the lock. */
	mutex_lock(&sysv_ipc_lock);

	error = sem_set_locked(id, &ds);

	mutex_unlock(&sysv_ipc_lock);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Succeeded: the set is changed. */
	return 0;
}

/*
 * Applies new ownership and permission bits to a set; caller holds the lock.
 */
static int
sem_set_locked(
	int id,
	const struct kern_semid_ds *ds)
{
	uint32_t slot;
	uint32_t generation;
	int error;

	/* Finds the set and checks the caller may change it. */
	error = sem_lookup_locked(id, 0, 1, &slot, &generation);
	if (error != 0)
		return error;

	/* Applies the owner, the group and the nine permission bits. */
	sem_sets[slot].perm.uid = ds->perm.uid;
	sem_sets[slot].perm.gid = ds->perm.gid;
	sem_sets[slot].perm.mode = ds->perm.mode & 0777U;
	sem_sets[slot].ctime = sysv_ipc_now();

	/* Succeeded: the set carries the new ownership. */
	return 0;
}

/*
 * Copies a set's description to the user.
 *
 * The caller needs read permission.
 */
static intptr_t
sem_ctl_stat(
	int id,
	uintptr_t address)
{
	struct kern_semid_ds ds;
	int error;

	/* Starts from a cleared structure, so a refusal copies nothing odd. */
	kern_memset(&ds, 0, sizeof(ds));

	/* Reads the description under the lock. */
	mutex_lock(&sysv_ipc_lock);

	error = sem_stat_locked(id, &ds);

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
 * Fills the description of the set an identifier names; caller holds the lock.
 */
static int
sem_stat_locked(
	int id,
	struct kern_semid_ds *ds)
{
	uint32_t slot;
	uint32_t generation;
	int error;

	/* Finds the set and checks the caller may read it. */
	error = sem_lookup_locked(id, IPC_LOGIC_READ, 0, &slot, &generation);
	if (error != 0)
		return error;

	/* Describes the set. */
	sem_fill_ds(&sem_sets[slot], ds);

	/* Succeeded: the description is filled. */
	return 0;
}

/*
 * Copies every value of a set to the user.
 *
 * The caller needs read permission.
 */
static intptr_t
sem_ctl_getall(
	int id,
	uintptr_t address)
{
	uint16_t *values;
	uint32_t nsems;
	int error;

	/* Allocates the kernel copy before the lock is taken. */
	values = kern_calloc(KERN_SYSV_SEMMSL, sizeof(uint16_t));
	if (values == NULL)
		return -ENOMEM;

	/* Copies the values while they cannot change. */
	nsems = 0;
	mutex_lock(&sysv_ipc_lock);

	error = sem_getall_locked(id, values, &nsems);

	mutex_unlock(&sysv_ipc_lock);

	/* Copies the values out, now that the lock is released. */
	if (error == 0)
		error = copyout(values, address, nsems * sizeof(uint16_t));

	/* Releases the kernel copy. */
	kern_free(values);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Succeeded: the values are in the caller's memory. */
	return 0;
}

/*
 * Reads the values of the set an identifier names; caller holds the lock.
 */
static int
sem_getall_locked(
	int id,
	uint16_t *values,
	uint32_t *nsems)
{
	uint32_t slot;
	uint32_t generation;
	uint32_t index;
	int error;

	/* Finds the set and checks the caller may read it. */
	error = sem_lookup_locked(id, IPC_LOGIC_READ, 0, &slot, &generation);
	if (error != 0)
		return error;

	/* Copies each value. */
	*nsems = sem_sets[slot].nsems;
	for (index = 0; index < *nsems; index++)
		values[index] = sem_sets[slot].sems[index].value;

	/* Succeeded: the values are copied. */
	return 0;
}

/*
 * Sets every value of a set from the user.
 *
 * The set's size is read first, so the user's array can be copied in
 * without the lock; the set is then found again and must be the same.
 * The caller needs write permission.  Every undo adjustment of the set is
 * cleared.
 */
static intptr_t
sem_ctl_setall(
	int id,
	uintptr_t address)
{
	struct sysv_sem_undo *dead;
	uint16_t *values;
	uint32_t generation;
	uint32_t nsems;
	uint32_t index;
	int error;

	/* Starts with nothing to release. */
	dead = NULL;

	/* Allocates the kernel copy before the lock is taken. */
	values = kern_calloc(KERN_SYSV_SEMMSL, sizeof(uint16_t));
	if (values == NULL)
		return -ENOMEM;

	/* Learns the set's size and generation under the lock. */
	generation = 0;
	nsems = 0;
	mutex_lock(&sysv_ipc_lock);

	error = sem_setall_size_locked(id, &generation, &nsems);

	mutex_unlock(&sysv_ipc_lock);

	/* Reads the user's array without the lock. */
	if (error == 0)
		error = copyin(address, values, nsems * sizeof(uint16_t));

	/* A value past the maximum is out of range. */
	for (index = 0; error == 0 && index < nsems; index++) {
		if (values[index] > KERN_SYSV_SEMVMX)
			error = ERANGE;
	}

	/* Stores the values under the lock, if the set is still the same. */
	if (error == 0) {
		mutex_lock(&sysv_ipc_lock);

		error = sem_setall_locked(id, generation, nsems, values, &dead);

		mutex_unlock(&sysv_ipc_lock);
	}

	/* Releases what the command held, outside the lock. */
	kern_free(values);
	sem_undo_free(dead);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Succeeded: every value is set. */
	return 0;
}

/*
 * Reads the generation and size of a set the caller may write; caller
 * holds the lock.
 */
static int
sem_setall_size_locked(
	int id,
	uint32_t *generation,
	uint32_t *nsems)
{
	uint32_t slot;
	int error;

	/* Finds the set and checks the caller may write it. */
	error = sem_lookup_locked(id, IPC_LOGIC_WRITE, 0, &slot, generation);
	if (error != 0)
		return error;

	/* Reports the size the user's array must have. */
	*nsems = sem_sets[slot].nsems;

	/* Succeeded: the size is known. */
	return 0;
}

/*
 * Stores a set's values, provided the set is the one whose size was read;
 * caller holds the lock.
 */
static int
sem_setall_locked(
	int id,
	uint32_t generation,
	uint32_t nsems,
	const uint16_t *values,
	struct sysv_sem_undo **dead)
{
	uint32_t slot;
	uint32_t found_generation;
	uint32_t index;
	int error;

	/* Finds the set once more and checks the caller may write it. */
	error = sem_lookup_locked(id, IPC_LOGIC_WRITE, 0, &slot, &found_generation);
	if (error != 0)
		return error;

	/* The set must be the one whose size the array was read for. */
	if (found_generation != generation)
		return EINVAL;

	/* And it must still be the same size. */
	if (sem_sets[slot].nsems != nsems)
		return EINVAL;

	/* Stores the values. */
	for (index = 0; index < nsems; index++)
		sem_sets[slot].sems[index].value = values[index];

	/* The set changed now. */
	sem_sets[slot].ctime = sysv_ipc_now();

	/* The adjustments owed to the old values no longer apply. */
	sem_undo_discard_locked(id, 1, 0, dead);

	/* Wakes the waiters, since values changed. */
	waitq_wake_all(&sysv_ipc_waitq);

	/* Succeeded: every value is set. */
	return 0;
}

/*
 * Reads or sets the value, pid or waiter counts of one semaphore.
 *
 * Reads need read permission and a set needs write permission.  Setting
 * clears the adjustments owed to that semaphore.
 */
static intptr_t
sem_ctl_value(
	int id,
	uint32_t semnum,
	uint32_t command,
	uintptr_t argument)
{
	struct sysv_sem_undo *dead;
	intptr_t result;
	int32_t value;
	int error;

	/* Starts with nothing to release and a zero answer. */
	dead = NULL;
	result = 0;
	value = (int32_t)argument;

	/* A new value must be representable before anything is touched. */
	if (command == KERN_SEM_SETVAL && value < 0)
		return -ERANGE;

	/* The same holds above the maximum. */
	if (command == KERN_SEM_SETVAL && value > KERN_SYSV_SEMVMX)
		return -ERANGE;

	/* Runs the command under the lock. */
	mutex_lock(&sysv_ipc_lock);

	error = sem_value_locked(id, semnum, command, value, &result, &dead);

	mutex_unlock(&sysv_ipc_lock);

	/* Releases the discarded records, outside the lock. */
	sem_undo_free(dead);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Succeeded: the value the command asks for, or zero. */
	return result;
}

/*
 * Runs a one-semaphore command on the set an identifier names; caller holds
 * the lock.
 */
static int
sem_value_locked(
	int id,
	uint32_t semnum,
	uint32_t command,
	int32_t value,
	intptr_t *result,
	struct sysv_sem_undo **dead)
{
	unsigned want;
	uint32_t slot;
	uint32_t generation;
	int error;

	/* Setting needs write permission; every other command needs read. */
	want = IPC_LOGIC_READ;
	if (command == KERN_SEM_SETVAL)
		want = IPC_LOGIC_WRITE;

	/* Finds the set and checks the caller's access. */
	error = sem_lookup_locked(id, want, 0, &slot, &generation);
	if (error != 0)
		return error;

	/* The semaphore number must name one of the set's. */
	if (semnum >= sem_sets[slot].nsems)
		return EINVAL;

	/* Performs the command on the one semaphore. */
	switch (command) {
	case KERN_SEM_GETVAL:
		*result = (intptr_t)sem_sets[slot].sems[semnum].value;
		break;
	case KERN_SEM_GETPID:
		*result = (intptr_t)sem_sets[slot].sems[semnum].pid;
		break;
	case KERN_SEM_GETNCNT:
		*result = (intptr_t)sem_sets[slot].sems[semnum].ncnt;
		break;
	case KERN_SEM_GETZCNT:
		*result = (intptr_t)sem_sets[slot].sems[semnum].zcnt;
		break;
	default:
		/* Sets the value and forgets what was owed to the old one. */
		sem_sets[slot].sems[semnum].value = (uint16_t)value;
		sem_sets[slot].ctime = sysv_ipc_now();
		sem_undo_discard_locked(id, 0, (uint16_t)semnum, dead);
		waitq_wake_all(&sysv_ipc_waitq);
		break;
	}

	/* Succeeded: the command is done. */
	return 0;
}

/*
 * Describes the set in one table slot, for listing tools.
 *
 * Arguments after the operation: the slot number and the user structure.
 * Returns the set's identifier; an empty slot is EINVAL and a set the
 * caller may not read is EACCES.
 */
static intptr_t
sem_stat_slot(
	const uintptr_t args[6])
{
	struct kern_semid_ds ds;
	int error;
	int id;

	/* Starts from a cleared structure, so a refusal copies nothing odd. */
	kern_memset(&ds, 0, sizeof(ds));
	id = 0;

	/* A slot past the table names nothing. */
	if (args[1] >= KERN_SYSV_SEM_SLOTS)
		return -EINVAL;

	/* Reads the slot under the lock. */
	mutex_lock(&sysv_ipc_lock);

	error = sem_stat_slot_locked((uint32_t)args[1], &ds, &id);

	mutex_unlock(&sysv_ipc_lock);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Copies the description out, now that the lock is released. */
	error = copyout(&ds, args[2], sizeof(ds));
	if (error != 0)
		return -error;

	/* Succeeded: the identifier of the set in the slot. */
	return (intptr_t)id;
}

/*
 * Describes the set in a slot and names it; caller holds the lock.
 */
static int
sem_stat_slot_locked(
	uint32_t slot,
	struct kern_semid_ds *ds,
	int *id)
{
	int error;

	/* An empty slot has no set to describe. */
	if (sem_sets[slot].used == 0)
		return EINVAL;

	/* The caller must be allowed to read the set. */
	error = sysv_ipc_access(&sem_sets[slot].perm, IPC_LOGIC_READ);
	if (error != 0)
		return error;

	/* Describes the set and names it. */
	sem_fill_ds(&sem_sets[slot], ds);
	*id = ipc_logic_id_make(slot, sem_sets[slot].perm.seq, KERN_SYSV_SEM_SLOTS);

	/* Succeeded: the slot's set is described. */
	return 0;
}

/*
 * Finds the undo record a process holds for one semaphore of a set.
 *
 * Caller holds the lock; NULL when there is none.
 */
static struct sysv_sem_undo *
sem_undo_find_locked(
	const struct process *process,
	int id,
	uint16_t num)
{
	struct sysv_sem_undo *record;

	/* Scans the shared list for the record. */
	for (record = sem_undos; record != NULL; record = record->next) {
		/* A record of another process is not the caller's. */
		if (record->process != process)
			continue;

		/* A record of another set is not the one. */
		if (record->id != id)
			continue;

		/* A record of another semaphore is not the one. */
		if (record->num != num)
			continue;

		/* Succeeded: this is the record. */
		return record;
	}

	/* The process has none yet. */
	return NULL;
}

/*
 * Counts the undo records a process holds.
 *
 * Caller holds the lock.
 */
static unsigned
sem_undo_count_process_locked(
	const struct process *process)
{
	struct sysv_sem_undo *record;
	unsigned count;

	/* Counts the records the process owns. */
	count = 0;
	for (record = sem_undos; record != NULL; record = record->next) {
		if (record->process == process)
			count++;
	}

	/* Reports the count. */
	return count;
}

/*
 * Moves the undo records of a set, or of one semaphore of it, off the list.
 *
 * The removed records are pushed on *dead for the caller to release after
 * the lock is dropped.  Caller holds the lock.
 */
static void
sem_undo_discard_locked(
	int id,
	unsigned whole_set,
	uint16_t num,
	struct sysv_sem_undo **dead)
{
	struct sysv_sem_undo *record;
	struct sysv_sem_undo **link;

	/* Walks the list, unlinking each matching record. */
	link = &sem_undos;
	while (*link != NULL) {
		record = *link;
		/* A record of another set stays. */
		if (record->id != id) {
			link = &record->next;
			continue;
		}

		/* With one semaphore chosen, records of the others stay. */
		if (whole_set == 0 && record->num != num) {
			link = &record->next;
			continue;
		}

		/* Unlinks the record and hands it to the caller's list. */
		*link = record->next;
		sem_undo_count--;
		record->next = *dead;
		*dead = record;
	}
}

/*
 * Releases a list of undo records.
 */
static void
sem_undo_free(
	struct sysv_sem_undo *list)
{
	struct sysv_sem_undo *next;

	/* Frees each record of the list. */
	while (list != NULL) {
		next = list->next;
		kern_free(list);
		list = next;
	}
}

/*
 * Allocates a list of undo records, one at a time.
 *
 * Returns the list, or NULL with nothing left allocated when memory runs
 * out; a count of zero also returns NULL.
 */
static struct sysv_sem_undo *
sem_undo_reserve(
	uint32_t count)
{
	struct sysv_sem_undo *list;
	struct sysv_sem_undo *record;
	uint32_t index;

	/* Allocates each record and checks it before the next. */
	list = NULL;
	for (index = 0; index < count; index++) {
		record = kern_calloc(1, sizeof(*record));
		if (record == NULL) {
			sem_undo_free(list);
			return NULL;
		}

		/* Adds the record to the list. */
		record->next = list;
		list = record;
	}

	/* Succeeded: the records are ready to be linked in. */
	return list;
}

/*
 * Counts the operations that change a value, or that wait for zero.
 *
 * With zero_ops set it counts the zero-wait operations; otherwise the ones
 * with a nonzero value.
 */
static unsigned
sem_ops_need(
	const struct kern_sembuf *sops,
	uint32_t nsops,
	unsigned zero_ops)
{
	uint32_t index;
	unsigned count;

	/* Counts the operations of the wanted kind. */
	count = 0;
	for (index = 0; index < nsops; index++) {
		if (zero_ops != 0 && sops[index].op == 0)
			count++;
		else if (zero_ops == 0 && sops[index].op != 0)
			count++;
	}

	/* Reports the count. */
	return count;
}

/*
 * Works out the undo records an operation list will change, without
 * changing any.
 *
 * Operations with the undo flag move the adjustment of their semaphore
 * against the operation.  The plan is kept in the work area and *pending
 * receives the number of semaphores it covers.  ERANGE reports an
 * adjustment out of range, EINVAL a process past its limit of records and
 * ENOSPC the system past its limit.  Caller holds the lock.
 */
static int
sem_undo_plan_locked(
	int id,
	struct sysv_sem_work *work,
	uint32_t nsops,
	uint32_t *pending)
{
	struct process *process;
	uint32_t index;
	uint32_t count;
	uint32_t slot;
	unsigned fresh;
	unsigned held;
	int32_t next;
	int error;

	/* Starts with no semaphore planned. */
	process = curthread->proc;
	count = 0;

	/* Folds each undoable operation into the pending adjustment of its semaphore. */
	for (index = 0; index < nsops; index++) {
		/* An operation without the undo flag leaves nothing owed. */
		if ((work->sops[index].flg & KERN_SEM_UNDO) == 0)
			continue;

		/* A zero operation changes nothing, so owes nothing. */
		if (work->sops[index].op == 0)
			continue;

		/* Finds the semaphore among those already pending. */
		for (slot = 0; slot < count; slot++) {
			if (work->pending_num[slot] == work->sops[index].num)
				break;
		}

		/* A semaphore met for the first time starts from its record, if any. */
		if (slot == count) {
			work->pending_num[slot] = work->sops[index].num;
			work->pending_entry[slot] = sem_undo_find_locked(process, id, work->sops[index].num);
			work->pending_adjustment[slot] = 0;
			if (work->pending_entry[slot] != NULL)
				work->pending_adjustment[slot] = work->pending_entry[slot]->adjustment;

			/* The semaphore is now part of the plan. */
			count++;
		}

		/* Moves the adjustment against the operation. */
		error = ipc_logic_semadj_next(work->pending_adjustment[slot], work->sops[index].op, &next);
		if (error != 0)
			return error;

		/* Keeps the moved adjustment in the plan. */
		work->pending_adjustment[slot] = next;
	}

	/* Counts the records that must be created. */
	fresh = 0;
	for (slot = 0; slot < count; slot++) {
		if (work->pending_entry[slot] == NULL)
			fresh++;
	}

	/* A process may hold records for only so many semaphores. */
	held = sem_undo_count_process_locked(process);
	if (held + fresh > KERN_SYSV_SEMUME)
		return EINVAL;

	/* The system may hold only so many records. */
	if (sem_undo_count + fresh > KERN_SYSV_SEMMNU)
		return ENOSPC;

	/* Succeeded: the plan fits within every limit and covers count semaphores. */
	*pending = count;
	return 0;
}

/*
 * Applies a successful operation list: the values, the undo records, the
 * last pid and time, and the wakeup.
 *
 * Nothing is changed unless every limit holds.  Caller holds the lock.
 */
static int
sem_op_commit_locked(
	struct sysv_sem_set *set,
	int id,
	struct sysv_sem_work *work,
	uint32_t nsops)
{
	struct process *process;
	struct sysv_sem_undo *record;
	uint32_t index;
	uint32_t slot;
	uint32_t pending;
	int error;

	/* Plans the undo records, refusing before anything changes. */
	process = curthread->proc;
	pending = 0;
	error = sem_undo_plan_locked(id, work, nsops, &pending);
	if (error != 0)
		return error;

	/* Stores the adjustments, linking a spare record in where none exists. */
	for (slot = 0; slot < pending; slot++) {
		record = work->pending_entry[slot];
		if (record == NULL) {
			record = work->spare;
			work->spare = record->next;
			record->process = process;
			record->id = id;
			record->num = work->pending_num[slot];
			record->next = sem_undos;
			sem_undos = record;
			sem_undo_count++;
		}

		/* Records what the process now owes the semaphore. */
		record->adjustment = work->pending_adjustment[slot];
	}

	/* Publishes the values the trial computed. */
	for (index = 0; index < set->nsems; index++)
		set->sems[index].value = work->values[index];

	/* Records the caller on every semaphore the list touched. */
	for (index = 0; index < nsops; index++)
		set->sems[work->sops[index].num].pid = (int32_t)process->pid;

	/* Records the time of the operation. */
	set->otime = sysv_ipc_now();

	/* Wakes the waiters, since values changed. */
	waitq_wake_all(&sysv_ipc_waitq);

	/* Succeeded: the list took effect as a whole. */
	return 0;
}

/*
 * Waits for the semaphore system to change, counting the caller among the
 * waiters of one semaphore meanwhile; caller holds the lock.
 *
 * A wait in a semaphore operation is not a cancellation point that must be
 * honored, so a pthread cancel does not end it.  Reports 0 after a wakeup
 * and EINTR when a signal ended the wait.
 */
static int
sem_op_wait_locked(
	uint32_t slot,
	uint32_t generation,
	uint32_t num,
	unsigned decrease)
{
	struct sysv_sem_set *set;
	struct sysv_sem *waiting;
	uint64_t observed;
	int error;

	/* Counts the caller among the waiters of the semaphore. */
	set = &sem_sets[slot];
	waiting = &set->sems[num];
	if (decrease != 0)
		waiting->ncnt++;
	else
		waiting->zcnt++;

	/* Sleeps until any change, an interruption or a signal. */
	observed = waitq_sequence(&sysv_ipc_waitq);
	error = sysv_ipc_sleep(observed, 0, WAITQ_INTERRUPTIBLE);

	/* The set may have been removed meanwhile, and its slot reused. */
	if (set->used == 0)
		return error;

	/* A slot reused by another set is not the caller's to adjust. */
	if (set->perm.seq != generation)
		return error;

	/* Takes the caller off the count. */
	waiting = &set->sems[num];
	if (decrease != 0) {
		if (waiting->ncnt != 0)
			waiting->ncnt--;
	} else {
		if (waiting->zcnt != 0)
			waiting->zcnt--;
	}

	/* Reports why the wait ended. */
	return error;
}

/*
 * Applies a list of semaphore operations, waiting if one cannot proceed.
 *
 * Arguments after the operation: the identifier, the user's operation
 * list and its length.  The list takes effect completely or not at all.
 */
static intptr_t
sem_op(
	const uintptr_t args[6])
{
	struct sysv_sem_work *work;
	uint32_t nsops;
	uint32_t index;
	uint32_t undoable;
	int id;
	int error;

	/* Reads the call's arguments. */
	id = (int)args[1];
	nsops = (uint32_t)args[3];

	/* An empty list does nothing a caller could have meant. */
	if (nsops == 0)
		return -EINVAL;

	/* A list past the limit is refused. */
	if (nsops > KERN_SYSV_SEMOPM)
		return -E2BIG;

	/* Allocates the work area before the lock is taken. */
	work = kern_calloc(1, sizeof(*work));
	if (work == NULL)
		return -ENOMEM;

	/* Reads the operation list without the lock. */
	error = copyin(args[2], work->sops, nsops * sizeof(struct kern_sembuf));
	if (error != 0) {
		kern_free(work);
		return -error;
	}

	/* Counts the operations that will need an undo record. */
	undoable = 0;
	for (index = 0; index < nsops; index++) {
		/* An operation without the undo flag needs no record. */
		if ((work->sops[index].flg & KERN_SEM_UNDO) == 0)
			continue;

		/* A zero operation changes nothing, so needs no record. */
		if (work->sops[index].op == 0)
			continue;

		/* The operation needs one record, at most. */
		undoable++;
	}

	/* Allocates the records an undoable list may need, before the lock. */
	work->spare = sem_undo_reserve(undoable);
	if (undoable != 0 && work->spare == NULL) {
		kern_free(work);
		return -ENOMEM;
	}

	/* Runs the list under the lock. */
	mutex_lock(&sysv_ipc_lock);

	error = sem_op_locked(id, work, nsops);

	mutex_unlock(&sysv_ipc_lock);

	/* Releases the records the call did not use, outside the lock. */
	sem_undo_free(work->spare);
	kern_free(work);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Succeeded: the operation list took effect. */
	return 0;
}

/*
 * Tries the operation list until it succeeds, fails or is interrupted;
 * caller holds the lock, which a wait releases and takes again.
 */
static int
sem_op_locked(
	int id,
	struct sysv_sem_work *work,
	uint32_t nsops)
{
	struct sysv_sem_set *set;
	uint32_t slot;
	uint32_t generation;
	uint32_t index;
	uint32_t blocked;
	unsigned waited;
	unsigned want;
	unsigned writes;
	unsigned reads;
	unsigned decrease;
	int error;

	/* Finds the set the identifier names. */
	error = sem_find_locked(id, &slot, &generation);
	if (error != 0)
		return error;

	/* Changing a value needs write permission; waiting for zero needs read. */
	writes = sem_ops_need(work->sops, nsops, 0);
	reads = sem_ops_need(work->sops, nsops, 1);
	want = 0;
	if (writes != 0)
		want |= IPC_LOGIC_WRITE;

	/* A zero wait only reads. */
	if (reads != 0)
		want |= IPC_LOGIC_READ;

	/* Tries the list, waiting for it to become possible when it must. */
	waited = 0;
	for (;;) {
		/* After a wait the set must still be the one the call began with. */
		set = &sem_sets[slot];
		if (waited != 0 && set->used == 0) {
			error = EIDRM;
			break;
		}

		/* A slot taken by another set means the identifier was removed. */
		if (waited != 0 && set->perm.seq != generation) {
			error = EIDRM;
			break;
		}

		/* The caller must still be allowed the access. */
		error = sysv_ipc_access(&set->perm, want);
		if (error != 0)
			break;

		/* Tries the whole list on a copy of the values. */
		for (index = 0; index < set->nsems; index++)
			work->values[index] = set->sems[index].value;

		/* Asks whether the whole list can go through. */
		error = ipc_logic_sem_try(work->values, set->nsems, work->sops, nsops, &blocked);

		/* A list that went through takes effect. */
		if (error == 0) {
			error = sem_op_commit_locked(set, id, work, nsops);
			break;
		}

		/* Anything but a wait is a final answer. */
		if (error != EAGAIN)
			break;

		/* The caller asked not to wait. */
		if ((work->sops[blocked].flg & KERN_IPC_NOWAIT) != 0)
			break;

		/* Waits for a change, then tries again unless interrupted. */
		decrease = 0;
		if (work->sops[blocked].op < 0)
			decrease = 1;

		/* Sleeps until something changes. */
		error = sem_op_wait_locked(slot, generation, work->sops[blocked].num, decrease);
		if (error != 0)
			break;

		/* From now on the set must be checked against removal. */
		waited = 1;
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded: the operation list took effect. */
	return 0;
}
