/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * System V shared memory in the kernel.
 *
 * A segment is a file of the memory file system that the kernel opens
 * itself and takes off the name space at once; the table slot holds one
 * reference to it.  An attach maps the file shared into the caller's
 * address space and the region that does so holds a reference of its own,
 * so the memory lives until the segment is removed and the last attach is
 * gone.
 *
 * The number of attaches is counted by the life of the regions: the VM
 * code calls sysv_shm_region_attached when it publishes a region that
 * starts an attach (a new attach, or the copy a fork makes) and
 * sysv_shm_region_detached when it releases one.  Those calls come with
 * VM locks held, so they take only a leaf spinlock and never sleep.
 * Detaching at exit and at exec is explicit, because an address space is
 * destroyed after the process is already gone.
 */

#include <kern/sysv-ipc.h>

#include "kern/clock.h"
#include "kern/cred.h"
#include "kern/file.h"
#include "kern/inode.h"
#include "kern/ipc-logic.h"
#include "kern/klog.h"
#include "kern/mount.h"
#include "kern/namecache.h"
#include "kern/namei.h"
#include "kern/page.h"
#include "kern/process.h"
#include "kern/random.h"
#include "kern/thread.h"
#include "kern/uaccess.h"
#include "kern/vfs.h"
#include "kern/vmspace.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/limits.h>
#include <stdint.h>

/* The directory and name prefix of the files that back the segments. */
#define SHM_NAME_PREFIX		"/dev/shm/.sysv-shm-"

/* The length of the prefix, the sixteen hexadecimal digits and the end. */
#define SHM_NAME_SIZE		(sizeof(SHM_NAME_PREFIX) + 16U)

/* How many names are tried for a new file before the call gives up. */
#define SHM_NAME_TRIES		8U

/* The mask of the bits below a page, which rounding a size up to whole pages uses. */
#define SHM_PAGE_MASK		((uintptr_t)KERN_PAGE_SIZE - 1U)

/*
 * One slot of the shared-memory table.
 *
 * An unused slot is free; a used one holds the file that is the segment's
 * memory.  nattch counts the regions that start an attach of the file.
 */
struct sysv_shm_seg {
	unsigned used;
	struct kern_sysv_perm perm;
	struct file *file;
	uint64_t segsz, nattch;
	int32_t lpid, cpid;
	int64_t atime, dtime, ctime;
};

/*
 * The shared-memory table.
 *
 * Used, file and nattch are written with sysv_ipc_lock and
 * sysv_shm_count_lock both held, and the attach-count hooks of the VM code
 * read and write them with the spinlock alone; the nattch of a description
 * is read under the spinlock as well.  Every other field is guarded by
 * sysv_ipc_lock.  A slot is free when its used flag is zero.
 */
static struct sysv_shm_seg shm_segs[KERN_SYSV_SHM_SLOTS];

/*
 * The generation the next segment created in each slot receives.
 *
 * Guarded by sysv_ipc_lock.  Zero means the slot was never used, which is
 * the same as generation one.  A removed segment leaves the slot with the
 * following generation, so the old identifier stops matching.
 */
static uint32_t shm_generation[KERN_SYSV_SHM_SLOTS];

/*
 * The leaf lock of the attach counts and of the slot's file.
 *
 * It is prepared by sysv_shm_init and lives as long as the kernel.  Code
 * holding it never sleeps and takes no other lock.
 */
static struct spinlock sysv_shm_count_lock;

/*
 * A number that makes a file name differ when the random generator has
 * no seed yet.
 *
 * It only grows; its value is of no other use.
 */
static volatile unsigned shm_name_counter;

static intptr_t shm_get(const uintptr_t args[6]);
static int shm_get_locked(int32_t key, uint64_t size, uint32_t flags, struct file **fresh, unsigned *need_file, int *id);
static int shm_find_locked(int id, uint32_t *slot, uint32_t *generation);
static int shm_lookup_locked(int id, unsigned want, unsigned need_owner, uint32_t *slot, uint32_t *generation);
static int shm_find_key_locked(int32_t key, uint32_t *slot);
static int shm_free_slot_locked(uint32_t *slot);
static void shm_fill_ds(uint32_t slot, struct kern_shmid_ds *ds);
static int shm_file_make(uint64_t size, struct file **result);
static void shm_name_make(char name[SHM_NAME_SIZE], uint64_t token);
static int shm_name_remove(const char *name);
static intptr_t shm_ctl(const uintptr_t args[6]);
static intptr_t shm_ctl_rmid(int id);
static int shm_rmid_locked(int id, struct file **file);
static intptr_t shm_ctl_set(int id, uintptr_t address);
static int shm_set_locked(int id, const struct kern_shmid_ds *ds);
static intptr_t shm_ctl_stat(int id, uintptr_t address);
static int shm_stat_locked(int id, struct kern_shmid_ds *ds);
static intptr_t shm_stat_slot(const uintptr_t args[6]);
static int shm_stat_slot_locked(uint32_t slot, struct kern_shmid_ds *ds, int *id);
static intptr_t shm_attach(const uintptr_t args[6]);
static int shm_attach_locked(struct process *process, int id, uintptr_t address, uint32_t flags, uintptr_t *mapped);
static intptr_t shm_detach(const uintptr_t args[6]);
static int shm_detach_attach(struct process *process, uintptr_t start, struct file *file);
static size_t shm_file_size(const struct file *file);

/*
 * Runs the shared-memory system call.
 *
 * The first argument selects the operation; an operation of another
 * facility is refused.  A failure is returned as a negative error number.
 */
intptr_t
sys_sysv_shm_call(
	const uintptr_t args[6])
{
	intptr_t result;

	/* Dispatches on the operation. */
	switch ((uint32_t)args[0]) {
	case KERN_SYSV_GET:
		result = shm_get(args);
		break;
	case KERN_SYSV_CTL:
		result = shm_ctl(args);
		break;
	case KERN_SYSV_STAT_SLOT:
		result = shm_stat_slot(args);
		break;
	case KERN_SYSV_SLOT_COUNT:
		result = (intptr_t)KERN_SYSV_SHM_SLOTS;
		break;
	case KERN_SYSV_SHM_AT:
		result = shm_attach(args);
		break;
	case KERN_SYSV_SHM_DT:
		result = shm_detach(args);
		break;
	default:
		result = -EINVAL;
		break;
	}

	/* Reports the operation's result. */
	return result;
}

/*
 * Prepares the lock that guards the segments' attach counts.
 */
void
sysv_shm_init(
	void)
{
	/* Prepares the leaf lock the VM code's count hooks take. */
	spin_init(&sysv_shm_count_lock, LOCK_RANK_SYSV_SHM_COUNT, "sysv shm count");
}

/*
 * Unmaps the segments attached in a process's address space.
 *
 * The caller is the process itself, at exit or at exec, so no other thread
 * maps or unmaps in the space.  The attaches are taken lowest first; a pass
 * that does not move on to a higher address has failed to remove its
 * attach, and the loop stops there so that it always ends.
 */
void
sysv_shm_process_detach(
	struct process *process)
{
	struct vmspace *space;
	struct file *file;
	uintptr_t start;
	uintptr_t previous;
	unsigned first;
	int error;

	/* A process without an address space has nothing attached. */
	space = process->vmspace;
	if (space == NULL)
		return;

	/* Detaches the lowest remaining attach until none is left. */
	first = 1;
	previous = 0;
	for (;;) {
		/* Finds the lowest attach; the end of the list is the normal way out. */
		file = NULL;
		start = 0;
		error = vmspace_sysv_shm_find(space, 0, &start, &file);
		if (error != 0)
			break;

		/* An attach at or below the last one was not removed: stops. */
		if (first == 0 && start <= previous) {
			(void)file_close(file);
			kern_logf("sysv shm: an attach could not be removed at exit\n");
			break;
		}

		/* Removes the attach and counts it as detached. */
		first = 0;
		previous = start;
		(void)shm_detach_attach(process, start, file);
	}
}

/*
 * Counts a region that maps a segment's file as one more attach.
 *
 * A file that is no longer in the table (its segment was removed) is not
 * counted.
 */
void
sysv_shm_region_attached(
	struct file *file)
{
	unsigned long irq;
	uint32_t index;

	/* Looks for the slot that holds the file and counts the attach there. */
	irq = spin_lock_irqsave(&sysv_shm_count_lock);

	for (index = 0; index < KERN_SYSV_SHM_SLOTS; index++) {
		/* A free slot holds no file. */
		if (shm_segs[index].used == 0)
			continue;

		/* A slot of another file is not the one. */
		if (shm_segs[index].file != file)
			continue;

		/* Counts the attach in the slot that holds the file. */
		shm_segs[index].nattch++;
		break;
	}

	spin_unlock_irqrestore(&sysv_shm_count_lock, irq);
}

/*
 * Counts one attach fewer for a region that mapped a segment's file.
 *
 * The count never goes below zero, and a file that is no longer in the
 * table is not counted.
 */
void
sysv_shm_region_detached(
	struct file *file)
{
	unsigned long irq;
	uint32_t index;

	/* Looks for the slot that holds the file and counts the detach there. */
	irq = spin_lock_irqsave(&sysv_shm_count_lock);

	for (index = 0; index < KERN_SYSV_SHM_SLOTS; index++) {
		/* A free slot holds no file. */
		if (shm_segs[index].used == 0)
			continue;

		/* A slot of another file is not the one. */
		if (shm_segs[index].file != file)
			continue;

		/* Counts the detach, keeping the count from going below zero. */
		if (shm_segs[index].nattch != 0)
			shm_segs[index].nattch--;

		/* The file is in one slot only. */
		break;
	}

	spin_unlock_irqrestore(&sysv_shm_count_lock, irq);
}

/*
 * Gets the identifier of the segment with a key, creating it if asked.
 *
 * Arguments after the operation: key, size, flags.  The file of a new
 * segment is made without the table lock, since making it sleeps; the
 * lookup is then done again.
 */
static intptr_t
shm_get(
	const uintptr_t args[6])
{
	struct file *fresh;
	uint64_t size;
	uint32_t flags;
	int32_t key;
	unsigned need_file;
	int error;
	int id;

	/* Reads the call's arguments. */
	key = (int32_t)args[1];
	size = (uint64_t)args[2];
	flags = (uint32_t)args[3];
	fresh = NULL;
	id = 0;

	/* Finds or makes the segment, making the file outside the lock when one is needed. */
	for (;;) {
		/* Asks the table under the lock. */
		need_file = 0;
		mutex_lock(&sysv_ipc_lock);

		error = shm_get_locked(key, size, flags, &fresh, &need_file, &id);

		mutex_unlock(&sysv_ipc_lock);

		/* Leaves when the call has its answer. */
		if (need_file == 0)
			break;

		/* Makes the file the new segment will hold. */
		error = shm_file_make(size, &fresh);
		if (error != 0)
			break;
	}

	/* Releases the file a segment that was not made did not take. */
	if (fresh != NULL)
		(void)file_close(fresh);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Succeeded: the identifier of the segment. */
	return (intptr_t)id;
}

/*
 * Finds the segment with a key or makes a new one; caller holds the lock.
 *
 * A new segment takes the file in *fresh and clears the pointer.  When a
 * new segment is wanted and there is no file yet, *need_file is set and
 * nothing else changes, so the caller makes the file and asks again.
 */
static int
shm_get_locked(
	int32_t key,
	uint64_t size,
	uint32_t flags,
	struct file **fresh,
	unsigned *need_file,
	int *id)
{
	struct sysv_shm_seg *seg;
	unsigned long irq;
	uint32_t slot;
	uint32_t generation;
	unsigned found;
	unsigned create;
	unsigned want;
	int error;

	/* Looks for a segment that already has the key. */
	slot = 0;
	found = 0;
	if (key != KERN_IPC_PRIVATE) {
		error = shm_find_key_locked(key, &slot);
		if (error == 0)
			found = 1;
	}

	/* Decides between using the segment that exists and making a new one. */
	create = 0;
	error = ipc_logic_get_action(found, key, flags, &create);
	if (error != 0)
		return error;

	/* Uses the segment that exists. */
	if (create == 0) {
		/* A segment that exists may not be asked to be larger. */
		error = ipc_logic_shm_size(size, 0, shm_segs[slot].segsz);
		if (error != 0)
			return error;

		/* The permission bits of the call say what access is wanted. */
		want = 0;
		if ((flags & 0444U) != 0)
			want |= IPC_LOGIC_READ;

		/* Any write bit asks for write access. */
		if ((flags & 0222U) != 0)
			want |= IPC_LOGIC_WRITE;

		/* No permission bits means no access is asked. */
		if (want != 0) {
			error = sysv_ipc_access(&shm_segs[slot].perm, want);
			if (error != 0)
				return error;
		}

		/* Succeeded: names the existing segment. */
		*id = ipc_logic_id_make(slot, shm_segs[slot].perm.seq, KERN_SYSV_SHM_SLOTS);
		return 0;
	}

	/* A new segment needs a size inside the limits. */
	error = ipc_logic_shm_size(size, 1, 0);
	if (error != 0)
		return error;

	/* A new segment needs a free slot. */
	error = shm_free_slot_locked(&slot);
	if (error != 0)
		return error;

	/* Asks the caller to make the file first, outside the lock. */
	if (*fresh == NULL) {
		*need_file = 1;
		return 0;
	}

	/* Takes the slot's generation. */
	generation = shm_generation[slot];
	if (generation == 0)
		generation = 1;

	/* Fills the description of the new segment. */
	seg = &shm_segs[slot];
	sysv_ipc_perm_init(&seg->perm, key, flags, generation);
	seg->segsz = size;
	seg->lpid = 0;
	seg->cpid = 0;
	if (curthread != NULL && curthread->proc != NULL)
		seg->cpid = (int32_t)curthread->proc->pid;

	/* Starts with no attach and no detach recorded. */
	seg->atime = 0;
	seg->dtime = 0;
	seg->ctime = sysv_ipc_now();

	/* Publishes the slot and its file, with no attach counted yet. */
	irq = spin_lock_irqsave(&sysv_shm_count_lock);

	seg->nattch = 0;
	seg->file = *fresh;
	seg->used = 1;

	spin_unlock_irqrestore(&sysv_shm_count_lock, irq);
	*fresh = NULL;

	/* Succeeded: names the new segment. */
	*id = ipc_logic_id_make(slot, generation, KERN_SYSV_SHM_SLOTS);
	return 0;
}

/*
 * Finds the segment an identifier names.
 *
 * The identifier must carry the generation the slot has now, so an
 * identifier of a removed segment never names its successor.  Caller holds
 * the lock.
 */
static int
shm_find_locked(
	int id,
	uint32_t *slot,
	uint32_t *generation)
{
	int error;

	/* Splits the identifier into slot and generation. */
	error = ipc_logic_id_split(id, KERN_SYSV_SHM_SLOTS, slot, generation);
	if (error != 0)
		return error;

	/* A free slot names nothing. */
	if (shm_segs[*slot].used == 0)
		return EINVAL;

	/* A slot of another generation names another segment. */
	if (shm_segs[*slot].perm.seq != *generation)
		return EINVAL;

	/* Succeeded: the identifier names a live segment. */
	return 0;
}

/*
 * Finds the segment an identifier names and checks the caller's right to it.
 *
 * With need_owner the caller must be the owner, the creator or the
 * superuser (EPERM otherwise); without it the caller needs the access in
 * want, if any (EACCES otherwise).  Caller holds the lock.
 */
static int
shm_lookup_locked(
	int id,
	unsigned want,
	unsigned need_owner,
	uint32_t *slot,
	uint32_t *generation)
{
	int owner;
	int error;

	/* Finds the segment. */
	error = shm_find_locked(id, slot, generation);
	if (error != 0)
		return error;

	/* A change of ownership or a removal is for the owner. */
	if (need_owner != 0) {
		owner = sysv_ipc_owner(&shm_segs[*slot].perm);
		if (owner == 0)
			return EPERM;

		/* Succeeded: the caller owns the segment. */
		return 0;
	}

	/* Any other use needs the access the caller asked for. */
	if (want != 0) {
		error = sysv_ipc_access(&shm_segs[*slot].perm, want);
		if (error != 0)
			return error;
	}

	/* Succeeded: the caller may use the segment. */
	return 0;
}

/*
 * Finds the slot of the segment with a key; EINVAL when there is none.
 */
static int
shm_find_key_locked(
	int32_t key,
	uint32_t *slot)
{
	uint32_t index;

	/* Scans the table for a used slot with this key. */
	for (index = 0; index < KERN_SYSV_SHM_SLOTS; index++) {
		/* A free slot has no key. */
		if (shm_segs[index].used == 0)
			continue;

		/* A segment with another key is not the one. */
		if (shm_segs[index].perm.key != key)
			continue;

		/* Succeeded: the slot holds the segment. */
		*slot = index;
		return 0;
	}

	/* No segment has the key. */
	return EINVAL;
}

/*
 * Finds a free slot; ENOSPC when the table is full.
 */
static int
shm_free_slot_locked(
	uint32_t *slot)
{
	uint32_t index;

	/* Scans the table for a slot that is not in use. */
	for (index = 0; index < KERN_SYSV_SHM_SLOTS; index++) {
		if (shm_segs[index].used != 0)
			continue;

		/* Succeeded: the slot is free. */
		*slot = index;
		return 0;
	}

	/* Every slot is in use. */
	return ENOSPC;
}

/*
 * Fills the user-visible description of the segment in a slot.
 *
 * Caller holds the lock and the slot is in use.  The attach count is read
 * under the spinlock, which the VM code's hooks change it under.
 */
static void
shm_fill_ds(
	uint32_t slot,
	struct kern_shmid_ds *ds)
{
	const struct sysv_shm_seg *seg;
	unsigned long irq;

	/* Clears the whole structure, including its reserved words. */
	kern_memset(ds, 0, sizeof(*ds));

	/* Copies the segment's ownership, size, processes and times. */
	seg = &shm_segs[slot];
	ds->perm = seg->perm;
	ds->segsz = seg->segsz;
	ds->lpid = seg->lpid;
	ds->cpid = seg->cpid;
	ds->atime = seg->atime;
	ds->dtime = seg->dtime;
	ds->ctime = seg->ctime;

	/* Reads the attach count the way the hooks change it. */
	irq = spin_lock_irqsave(&sysv_shm_count_lock);

	ds->nattch = seg->nattch;

	spin_unlock_irqrestore(&sysv_shm_count_lock, irq);
}

/*
 * Makes the file that holds a new segment's memory.
 *
 * The file is opened by the kernel itself, with the superuser's
 * credential and the kernel's own root and directory, so the caller's
 * working directory, root and limits do not matter.  It is made as large
 * as the size rounded up to whole pages, and its name is removed at once:
 * the open file is then the only way to the memory.  A name that is taken
 * is replaced by another, a few times.
 */
static int
shm_file_make(
	uint64_t size,
	struct file **result)
{
	char name[SHM_NAME_SIZE];
	struct ucred *cred;
	struct file *file;
	uint64_t token;
	uint64_t rounded;
	unsigned attempt;
	unsigned counter;
	int error;

	/* Takes the superuser's credential for the file the kernel makes. */
	cred = cred_alloc_root();
	if (cred == NULL)
		return ENOMEM;

	/* Opens a new file under a name nobody else has, trying a few names. */
	file = NULL;
	error = EEXIST;
	for (attempt = 0; attempt < SHM_NAME_TRIES; attempt++) {
		/* Takes the name's digits from the random generator. */
		token = 0;
		error = kern_random_read(&token, sizeof(token), KERN_RANDOM_NONBLOCK);

		/* Without a seed yet, the name comes from the process and a counter. */
		if (error != 0) {
			counter = atomic_raw_fetch_add_relaxed(&shm_name_counter, 1U);
			token = (uint64_t)counter;
			token ^= clock_ticks() << 20;
			if (curthread != NULL && curthread->proc != NULL)
				token ^= (uint64_t)curthread->proc->pid << 40;
		}

		/* Opens the file exclusively, so another file is never taken over. */
		shm_name_make(name, token);
		error = file_openat_cred(&kern_cwdinfo, cred, name, O_RDWR | O_CREAT | O_EXCL, 0600, &file);
		if (error != EEXIST)
			break;
	}

	/* The credential is no longer needed. */
	cred_release(cred);

	/* Gives up when no file could be made. */
	if (error != 0)
		return ENOMEM;

	/* Sizes the file to the whole pages the segment maps. */
	rounded = (size + SHM_PAGE_MASK) & ~(uint64_t)SHM_PAGE_MASK;
	error = inode_truncate(file->f_inode, (off_t)rounded);
	if (error != 0) {
		/* Takes the name off again and gives the file back. */
		(void)shm_name_remove(name);
		(void)file_close(file);
		return ENOMEM;
	}

	/* Takes the name off the name space, which leaves the open file alone. */
	error = shm_name_remove(name);
	if (error != 0) {
		(void)file_close(file);
		return ENOMEM;
	}

	/* Succeeded: the file that is the segment's memory. */
	*result = file;
	return 0;
}

/*
 * Writes the name of a segment's file: the prefix and the sixteen
 * hexadecimal digits of a token.
 */
static void
shm_name_make(
	char name[SHM_NAME_SIZE],
	uint64_t token)
{
	static const char digits[] = "0123456789abcdef";
	size_t prefix;
	unsigned index;

	/* Starts with the directory and the prefix. */
	prefix = sizeof(SHM_NAME_PREFIX) - 1U;
	kern_memcpy(name, SHM_NAME_PREFIX, prefix);

	/* Writes the digits, the highest first. */
	for (index = 0; index < 16U; index++)
		name[prefix + index] = digits[(token >> (60U - 4U * index)) & 0xfU];

	/* Ends the name. */
	name[prefix + 16U] = '\0';
}

/*
 * Removes a file's name from the memory file system.
 *
 * The file stays as long as it is open or mapped.
 */
static int
shm_name_remove(
	const char *name)
{
	char storage[NAME_MAX + 1U];
	struct componentname last;
	struct path parent;
	int error;

	/* Finds the directory and the last name. */
	path_init(&parent);
	error = namei_parent_path_at(&kern_cwdinfo, name, &parent, &last, storage);
	if (error == 0) {
		/* Removes the name under the directory's transaction. */
		mount_vfs_transaction_enter(parent.p_mount);
		error = inode_unlink(parent.p_inode, &last);
		mount_vfs_transaction_leave(parent.p_mount);

		/* Forgets the name in the name cache. */
		if (error == 0)
			namecache_remove(parent.p_inode, &last);
	}

	/* Releases the directory. */
	path_release(&parent);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded: the name is gone. */
	return 0;
}

/*
 * Runs one command on a segment; the arguments after the operation are the
 * identifier, the command and the description's address.
 */
static intptr_t
shm_ctl(
	const uintptr_t args[6])
{
	intptr_t result;
	int id;

	/* Reads the identifier. */
	id = (int)args[1];

	/* Dispatches on the command. */
	switch ((uint32_t)args[2]) {
	case KERN_IPC_RMID:
		result = shm_ctl_rmid(id);
		break;
	case KERN_IPC_SET:
		result = shm_ctl_set(id, args[3]);
		break;
	case KERN_IPC_STAT:
		result = shm_ctl_stat(id, args[3]);
		break;
	default:
		result = -EINVAL;
		break;
	}

	/* Reports the command's result. */
	return result;
}

/*
 * Removes a segment.
 *
 * Only the owner, the creator or the superuser may.  The table's reference
 * to the memory is given up; each attach holds its own, so the memory is
 * released when the last attach is gone.
 */
static intptr_t
shm_ctl_rmid(
	int id)
{
	struct file *file;
	int error;

	/* Removes the segment under the lock. */
	file = NULL;
	mutex_lock(&sysv_ipc_lock);

	error = shm_rmid_locked(id, &file);

	mutex_unlock(&sysv_ipc_lock);

	/* Gives the table's reference up, outside the lock. */
	if (file != NULL)
		(void)file_close(file);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Succeeded: the segment is removed. */
	return 0;
}

/*
 * Removes the segment an identifier names; caller holds the lock.
 *
 * The table's file comes back through the argument, to be released after
 * the lock is dropped.
 */
static int
shm_rmid_locked(
	int id,
	struct file **file)
{
	unsigned long irq;
	uint32_t slot;
	uint32_t generation;
	int error;

	/* Finds the segment and checks the caller may remove it. */
	error = shm_lookup_locked(id, 0, 1, &slot, &generation);
	if (error != 0)
		return error;

	/* Frees the slot; the attach-count hooks no longer find the file. */
	irq = spin_lock_irqsave(&sysv_shm_count_lock);

	*file = shm_segs[slot].file;
	shm_segs[slot].file = NULL;
	shm_segs[slot].used = 0;

	spin_unlock_irqrestore(&sysv_shm_count_lock, irq);

	/* Advances the slot's generation so the identifier dies. */
	shm_generation[slot] = ipc_logic_generation_next(generation, KERN_SYSV_SHM_SLOTS);

	/* Succeeded: the segment is removed. */
	return 0;
}

/*
 * Changes a segment's owner, group and permission bits from a user structure.
 *
 * Only the owner, the creator or the superuser may.
 */
static intptr_t
shm_ctl_set(
	int id,
	uintptr_t address)
{
	struct kern_shmid_ds ds;
	int error;

	/* Reads the new values before the lock is taken. */
	error = copyin(address, &ds, sizeof(ds));
	if (error != 0)
		return -error;

	/* Changes the segment under the lock. */
	mutex_lock(&sysv_ipc_lock);

	error = shm_set_locked(id, &ds);

	mutex_unlock(&sysv_ipc_lock);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Succeeded: the segment is changed. */
	return 0;
}

/*
 * Applies new ownership and permission bits to a segment; caller holds the
 * lock.
 */
static int
shm_set_locked(
	int id,
	const struct kern_shmid_ds *ds)
{
	uint32_t slot;
	uint32_t generation;
	int error;

	/* Finds the segment and checks the caller may change it. */
	error = shm_lookup_locked(id, 0, 1, &slot, &generation);
	if (error != 0)
		return error;

	/* Applies the owner, the group and the nine permission bits. */
	shm_segs[slot].perm.uid = ds->perm.uid;
	shm_segs[slot].perm.gid = ds->perm.gid;
	shm_segs[slot].perm.mode = ds->perm.mode & 0777U;
	shm_segs[slot].ctime = sysv_ipc_now();

	/* Succeeded: the segment carries the new ownership. */
	return 0;
}

/*
 * Copies a segment's description to the user.
 *
 * The caller needs read permission.
 */
static intptr_t
shm_ctl_stat(
	int id,
	uintptr_t address)
{
	struct kern_shmid_ds ds;
	int error;

	/* Starts from a cleared structure, so a refusal copies nothing odd. */
	kern_memset(&ds, 0, sizeof(ds));

	/* Reads the description under the lock. */
	mutex_lock(&sysv_ipc_lock);

	error = shm_stat_locked(id, &ds);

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
 * Fills the description of the segment an identifier names; caller holds
 * the lock.
 */
static int
shm_stat_locked(
	int id,
	struct kern_shmid_ds *ds)
{
	uint32_t slot;
	uint32_t generation;
	int error;

	/* Finds the segment and checks the caller may read it. */
	error = shm_lookup_locked(id, IPC_LOGIC_READ, 0, &slot, &generation);
	if (error != 0)
		return error;

	/* Describes the segment. */
	shm_fill_ds(slot, ds);

	/* Succeeded: the description is filled. */
	return 0;
}

/*
 * Describes the segment in a table slot and names it.
 *
 * Arguments after the operation: the slot and the description's address.
 */
static intptr_t
shm_stat_slot(
	const uintptr_t args[6])
{
	struct kern_shmid_ds ds;
	int error;
	int id;

	/* Starts from a cleared structure, so a refusal copies nothing odd. */
	kern_memset(&ds, 0, sizeof(ds));
	id = 0;

	/* A slot past the table names nothing. */
	if (args[1] >= KERN_SYSV_SHM_SLOTS)
		return -EINVAL;

	/* Reads the slot under the lock. */
	mutex_lock(&sysv_ipc_lock);

	error = shm_stat_slot_locked((uint32_t)args[1], &ds, &id);

	mutex_unlock(&sysv_ipc_lock);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Copies the description out, now that the lock is released. */
	error = copyout(&ds, args[2], sizeof(ds));
	if (error != 0)
		return -error;

	/* Succeeded: the identifier of the segment in the slot. */
	return (intptr_t)id;
}

/*
 * Fills the description of the segment in a slot; caller holds the lock.
 */
static int
shm_stat_slot_locked(
	uint32_t slot,
	struct kern_shmid_ds *ds,
	int *id)
{
	int error;

	/* An empty slot has no segment to describe. */
	if (shm_segs[slot].used == 0)
		return EINVAL;

	/* The caller must be allowed to read the segment. */
	error = sysv_ipc_access(&shm_segs[slot].perm, IPC_LOGIC_READ);
	if (error != 0)
		return error;

	/* Describes the segment and names it. */
	shm_fill_ds(slot, ds);
	*id = ipc_logic_id_make(slot, shm_segs[slot].perm.seq, KERN_SYSV_SHM_SLOTS);

	/* Succeeded: the slot's segment is described. */
	return 0;
}

/*
 * Attaches a segment to the caller's address space.
 *
 * Arguments after the operation: the identifier, the address and the
 * flags.  The attached address is returned.
 */
static intptr_t
shm_attach(
	const uintptr_t args[6])
{
	struct process *process;
	uintptr_t mapped;
	int error;

	/* Refuses a call outside a process. */
	process = NULL;
	if (curthread != NULL) {
		process = curthread->proc;
	}

	/* A thread of no process has no address space to attach to. */
	if (process == NULL)
		return -EINVAL;

	/* Attaches the segment under the lock, so a removal cannot race it. */
	mapped = 0;
	mutex_lock(&sysv_ipc_lock);

	error = shm_attach_locked(process, (int)args[1], args[2], (uint32_t)args[3], &mapped);

	mutex_unlock(&sysv_ipc_lock);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Succeeded: the address the segment is attached at. */
	return (intptr_t)mapped;
}

/*
 * Attaches the segment an identifier names; caller holds the lock.
 *
 * The lock stays held across the mapping, which is ordered before the VM
 * locks, so a removal cannot take the file away in between.
 */
static int
shm_attach_locked(
	struct process *process,
	int id,
	uintptr_t address,
	uint32_t flags,
	uintptr_t *mapped)
{
	uintptr_t start;
	uintptr_t length;
	uint32_t slot;
	uint32_t generation;
	unsigned want;
	unsigned readonly;
	int error;

	/* A read-only attach needs read access; any other needs read and write. */
	want = IPC_LOGIC_READ | IPC_LOGIC_WRITE;
	readonly = 0;
	if ((flags & KERN_SHM_RDONLY) != 0) {
		want = IPC_LOGIC_READ;
		readonly = 1;
	}

	/* Finds the segment and checks the caller may use it that way. */
	error = shm_lookup_locked(id, want, 0, &slot, &generation);
	if (error != 0)
		return error;

	/* Decides the address the segment goes at. */
	error = ipc_logic_shm_address(address, flags, KERN_PAGE_SIZE, &start);
	if (error != 0)
		return error;

	/* Maps the segment's file, in whole pages. */
	length = ((uintptr_t)shm_segs[slot].segsz + SHM_PAGE_MASK) & ~SHM_PAGE_MASK;
	error = vmspace_map_sysv_shm(process->vmspace, start, length, readonly, shm_segs[slot].file, mapped);
	if (error != 0)
		return error;

	/* Records the last attach. */
	shm_segs[slot].lpid = (int32_t)process->pid;
	shm_segs[slot].atime = sysv_ipc_now();

	/* Succeeded: the segment is attached. */
	return 0;
}

/*
 * Detaches the attach that starts at an address.
 *
 * The one argument after the operation is the address.
 */
static intptr_t
shm_detach(
	const uintptr_t args[6])
{
	struct process *process;
	struct file *file;
	uintptr_t start;
	int error;

	/* Refuses a call outside a process. */
	process = NULL;
	if (curthread != NULL) {
		process = curthread->proc;
	}

	/* A thread of no process has no address space to attach to. */
	if (process == NULL)
		return -EINVAL;

	/* An address of zero names no attach. */
	if (args[1] == 0)
		return -EINVAL;

	/* Finds the attach that starts at the address. */
	file = NULL;
	start = 0;
	error = vmspace_sysv_shm_find(process->vmspace, args[1], &start, &file);
	if (error != 0)
		return -error;

	/* Removes the attach and gives the file back. */
	error = shm_detach_attach(process, start, file);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Succeeded: the attach is gone. */
	return 0;
}

/*
 * Unmaps one attach and releases the file reference the search took.
 *
 * The attach's size is the file's, which was made as large as the whole
 * pages of the segment and does not change afterwards.  The segment's last
 * detach process and time are recorded when the segment is still there.
 */
static int
shm_detach_attach(
	struct process *process,
	uintptr_t start,
	struct file *file)
{
	size_t length;
	uint32_t index;
	int error;

	/* Records the detach in the segment that holds the file, if any. */
	mutex_lock(&sysv_ipc_lock);

	for (index = 0; index < KERN_SYSV_SHM_SLOTS; index++) {
		/* A free slot holds no file. */
		if (shm_segs[index].used == 0)
			continue;

		/* A slot of another file is not the one. */
		if (shm_segs[index].file != file)
			continue;

		/* Notes who detached last, and when. */
		shm_segs[index].lpid = (int32_t)process->pid;
		shm_segs[index].dtime = sysv_ipc_now();
		break;
	}

	mutex_unlock(&sysv_ipc_lock);

	/* Unmaps the attach's range; the region's release counts it. */
	length = shm_file_size(file);
	error = EINVAL;
	if (length != 0)
		error = vmspace_unmap(process->vmspace, start, length);

	/* Gives back the reference the search took. */
	(void)file_close(file);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded: the attach is unmapped. */
	return 0;
}

/*
 * Reports the size of a segment's file in bytes, or zero when it has none.
 */
static size_t
shm_file_size(
	const struct file *file)
{
	off_t size;

	/* A file without an inode has no size. */
	if (file->f_inode == NULL)
		return 0;

	/* A size that is not positive is no size. */
	size = file->f_inode->i_size;
	if (size <= 0)
		return 0;

	/* Succeeded: the file's size. */
	return (size_t)size;
}
