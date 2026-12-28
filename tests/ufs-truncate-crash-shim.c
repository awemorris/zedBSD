/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 * SPDX-License-Identifier: Zlib
 */

/*
 * The file system with the calls tests/ufs-truncate-crash-host-test.c
 * reaches inside it through.  It is built in place of ufs.c, which
 * UFS_SOURCE names.
 */

#ifndef UFS_SOURCE
#define UFS_SOURCE "ufs.c"
#endif

#include UFS_SOURCE
#include "ufs-truncate-crash-shim.h"

/* Reports the files held for the worker, whether it works on one and how many it let go. */
void
test_tails(
	struct mount *mountp,
	unsigned *count,
	unsigned *running,
	uint64_t *lost)
{
	struct ufs_mount_state *ms;

	ms = mountp->m_data;
	mutex_lock(&ms->j3.lock);
	*count = ms->j3.tail_count;
	*running = ms->j3.tail_running;
	*lost = ms->j3.stats.tail_lost;
	mutex_unlock(&ms->j3.lock);
}

/* The first sector of one of an inode's indirect blocks, 0 when it has none. */
uint64_t
test_indirect_sector(
	struct inode *inode,
	unsigned level)
{
	uint64_t fragment;

	fragment = info(inode)->indirect[level];
	return fragment << state(inode->i_mount)->super.fsbtodb;
}

/* The lock the worker reclaims its private inode under, for a scenario to commit between the steps. */
struct mutex *
test_reclaim_lock(
	struct mount *mountp)
{
	struct ufs_mount_state *ms;

	ms = mountp->m_data;
	return &ms->j3.worker->owner->inode.i_lock;
}

/* Whether the current thread is inside a journal operation of the mount. */
int
test_in_operation(
	struct mount *mountp)
{
	struct ufs_mount_state *ms;

	ms = mountp->m_data;
	return j3_op_find(&ms->j3) != NULL;
}

/* The journal's counts of the waits for room, the unlinked files reclaimed and the files finished past their ends. */
void
test_journal_counts(
	struct mount *mountp,
	uint64_t *room_waits,
	uint64_t *reclaimed,
	uint64_t *finished)
{
	struct ufs_mount_state *ms;

	ms = mountp->m_data;
	mutex_lock(&ms->j3.lock);
	*room_waits = ms->j3.stats.enospc_wait;
	*reclaimed = ms->j3.stats.reclaim_done;
	*finished = ms->j3.stats.tail_done;
	mutex_unlock(&ms->j3.lock);
}
