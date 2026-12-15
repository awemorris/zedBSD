/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure decisions of System V interprocess communication.
 *
 * Permission checks, the choice a get makes between finding and creating,
 * the identifier arithmetic of a table slot, and the all-or-nothing trial
 * of a semaphore operation list are plain functions of their arguments.
 * They touch no kernel state, so a host program can run them directly.
 */

#include <kern/ipc-logic.h>

#include <uapi/errno.h>

/*
 * Tells whether the nine mode bits allow an access.
 *
 * Only one class of bits is consulted: the owner's when the caller matches
 * the owner, otherwise the group's when it matches the group, otherwise
 * the others'.  A caller that matches the owner is never rescued by the
 * group or other bits.  The superuser is allowed regardless of the bits.
 */
unsigned
ipc_logic_mode_allows(
	uint32_t mode,
	unsigned owner_match,
	unsigned group_match,
	unsigned superuser,
	unsigned want)
{
	uint32_t bits;

	/* The superuser passes every permission check. */
	if (superuser != 0)
		return 1;

	/* Picks the one class of bits that applies to this caller. */
	if (owner_match != 0)
		bits = (mode >> 6) & 07U;
	else if (group_match != 0)
		bits = (mode >> 3) & 07U;
	else
		bits = mode & 07U;

	/* Refuses when any requested bit is missing from the class. */
	if ((bits & want) != want)
		return 0;

	/* Succeeded: every requested kind of access is allowed. */
	return 1;
}

/*
 * Checks an access to a System V object against the effective identities.
 *
 * The caller is the owner or the creator when its effective user ID is
 * either one, and in the group when its effective group ID is the owner's
 * or the creator's; supplementary groups are not consulted.
 */
int
ipc_logic_sysv_access(
	const struct kern_sysv_perm *perm,
	uint32_t euid,
	uint32_t egid,
	unsigned superuser,
	unsigned want)
{
	unsigned owner_match;
	unsigned group_match;
	unsigned allowed;

	/* Decides whether the caller is the owner or the creator. */
	owner_match = 0;
	if (euid == perm->uid)
		owner_match = 1;
	else if (euid == perm->cuid)
		owner_match = 1;

	/* Decides whether the caller's effective group is the object's. */
	group_match = 0;
	if (egid == perm->gid)
		group_match = 1;
	else if (egid == perm->cgid)
		group_match = 1;

	/* Applies the mode bits of the class the caller falls in. */
	allowed = ipc_logic_mode_allows(perm->mode, owner_match, group_match,
	    superuser, want);

	/* Refuses an access the mode bits do not grant. */
	if (allowed == 0)
		return EACCES;

	/* Succeeded: the access is permitted. */
	return 0;
}

/*
 * Decides what a get call does with a key.
 *
 * The private key always makes a new object.  Any other key finds the
 * existing object when there is one, unless creation was requested
 * exclusively, and makes a new object only when creation was requested.
 */
int
ipc_logic_get_action(
	unsigned found,
	int32_t key,
	uint32_t flags,
	unsigned *create)
{
	/* Starts from the case of using an existing object. */
	*create = 0;

	/* The private key never names an existing object. */
	if (key == KERN_IPC_PRIVATE) {
		*create = 1;

		/* Succeeded: a new object is wanted. */
		return 0;
	}

	/* An existing object is used, unless the caller demanded a new one. */
	if (found != 0) {
		if ((flags & KERN_IPC_CREAT) != 0 &&
		    (flags & KERN_IPC_EXCL) != 0)
			return EEXIST;

		/* Succeeded: the existing object is used. */
		return 0;
	}

	/* A missing object is an error unless creation was requested. */
	if ((flags & KERN_IPC_CREAT) == 0)
		return ENOENT;

	/* Succeeded: a new object is wanted. */
	*create = 1;
	return 0;
}

/*
 * Makes the identifier of a slot in a given generation.
 *
 * The generation is at least one, so an identifier is always positive and
 * a slot that was used again gets a different identifier.
 */
int
ipc_logic_id_make(
	uint32_t slot,
	uint32_t generation,
	uint32_t slots)
{
	uint32_t identifier;

	/* Places the generation above the slot number. */
	identifier = generation * slots + slot;

	/* Reports the identifier. */
	return (int)identifier;
}

/*
 * Splits an identifier into its slot and its generation.
 *
 * An identifier is positive and carries a generation of at least one;
 * anything else cannot have been handed out.
 */
int
ipc_logic_id_split(
	int id,
	uint32_t slots,
	uint32_t *slot,
	uint32_t *generation)
{
	uint32_t whole;

	/* Refuses a number that is not a positive identifier. */
	if (id <= 0)
		return EINVAL;

	/* Refuses a table with no slots. */
	if (slots == 0)
		return EINVAL;

	/* Separates the generation from the slot number. */
	whole = (uint32_t)id;
	if (whole / slots == 0)
		return EINVAL;

	/* Reports the two parts. */
	*generation = whole / slots;
	*slot = whole % slots;

	/* Succeeded: the identifier names a slot in a generation. */
	return 0;
}

/*
 * Computes the generation that follows one.
 *
 * It wraps to one before the largest identifier of any slot would pass
 * the range of a positive int.
 */
uint32_t
ipc_logic_generation_next(
	uint32_t generation,
	uint32_t slots)
{
	uint32_t limit;

	/* A table with no slots has nothing to keep in range. */
	if (slots == 0)
		return 1;

	/* Wraps instead of letting an identifier overflow. */
	limit = (uint32_t)INT32_MAX / slots;
	if (generation >= limit)
		return 1;

	/* Reports the next generation. */
	return generation + 1;
}

/*
 * Tries a list of semaphore operations on a copy of the values.
 *
 * Every operation is range-checked first, then applied in order.  The
 * values are only a trial copy: when one operation has to wait, the caller
 * discards the copy, so the list takes effect completely or not at all.
 */
int
ipc_logic_sem_try(
	uint16_t *values,
	uint32_t nsems,
	const struct kern_sembuf *sops,
	uint32_t nsops,
	uint32_t *blocked)
{
	uint32_t index;
	int32_t sum;

	/* Refuses a list that names a semaphore the set does not have. */
	for (index = 0; index < nsops; index++) {
		if (sops[index].num >= nsems)
			return EFBIG;
	}

	/* Applies the operations in array order, stopping at the first that waits. */
	for (index = 0; index < nsops; index++) {
		if (sops[index].op > 0) {
			/* An increase may not carry a value past the maximum. */
			sum = (int32_t)values[sops[index].num] + sops[index].op;
			if (sum > KERN_SYSV_SEMVMX)
				return ERANGE;

			/* Stores the increased value in the trial copy. */
			values[sops[index].num] = (uint16_t)sum;
		} else if (sops[index].op < 0) {
			/* A decrease waits until the value can absorb it. */
			sum = (int32_t)values[sops[index].num] + sops[index].op;
			if (sum < 0) {
				*blocked = index;
				return EAGAIN;
			}

			/* Stores the decreased value in the trial copy. */
			values[sops[index].num] = (uint16_t)sum;
		} else {
			/* A zero operation waits until the value is zero. */
			if (values[sops[index].num] != 0) {
				*blocked = index;
				return EAGAIN;
			}
		}
	}

	/* Succeeded: every operation was applied to the copy. */
	return 0;
}

/*
 * Computes a semaphore's adjustment after an operation recorded for undo.
 *
 * An undo reverses the operation, so the adjustment moves by the opposite
 * of the operation's value.  The result must stay within the semaphore
 * maximum in either direction.
 */
int
ipc_logic_semadj_next(
	int32_t adjustment,
	int16_t op,
	int32_t *next)
{
	int64_t wide;

	/* Moves the adjustment against the operation. */
	wide = (int64_t)adjustment - (int64_t)op;

	/* Refuses an adjustment past the semaphore maximum either way. */
	if (wide > KERN_SYSV_SEMVMX)
		return ERANGE;

	/* The same bound applies below zero. */
	if (wide < -KERN_SYSV_SEMVMX)
		return ERANGE;

	/* Succeeded: the new adjustment is in range. */
	*next = (int32_t)wide;
	return 0;
}

/*
 * Applies an adjustment to a semaphore when its process ends.
 *
 * The sum is kept between zero and the semaphore maximum rather than
 * failing, because the process is already gone.
 */
uint16_t
ipc_logic_semadj_apply(
	uint16_t value,
	int32_t adjustment)
{
	int64_t wide;

	/* Adds the adjustment in a width that cannot overflow. */
	wide = (int64_t)value + (int64_t)adjustment;

	/* Clamps to the range a semaphore can hold. */
	if (wide < 0)
		wide = 0;

	/* The upper bound is the semaphore maximum. */
	if (wide > KERN_SYSV_SEMVMX)
		wide = KERN_SYSV_SEMVMX;

	/* Reports the adjusted value. */
	return (uint16_t)wide;
}
