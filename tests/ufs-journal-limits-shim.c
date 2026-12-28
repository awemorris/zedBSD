/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 * SPDX-License-Identifier: Zlib
 */

/*
 * The file system with the calls tests/ufs-journal-limits-host-test.c
 * reaches inside it through.  It is built in place of ufs.c.
 */

#include "ufs.c"
#include "ufs-journal-limits-shim.h"

/* Reports the writer's limits, the layout and the running sequence. */
void
test_journal_limits(
	struct mount *mountp,
	struct test_journal_limits *limits)
{
	struct ufs_mount_state *ms;

	ms = mountp->m_data;
	mutex_lock(&ms->j3.lock);
	limits->ranges_max = ms->j3.geometry.ranges_max;
	limits->payload_max = ms->j3.geometry.payload_max;
	limits->slot_sectors = ms->j3.slot_sectors;
	limits->desc_sectors_max = ms->j3.desc_sectors_max;
	limits->sequence = ms->j3.sequence;
	mutex_unlock(&ms->j3.lock);
}

/* With the gate shut off, a write without room commits in place. */
void
test_journal_gate(
	struct mount *mountp,
	int gate)
{
	struct ufs_mount_state *ms;

	ms = mountp->m_data;
	mutex_lock(&ms->j3.lock);
	ms->j3.gate = gate;
	mutex_unlock(&ms->j3.lock);
}

/*
 * Writes sectors as metadata, and reports the transaction they joined.  The
 * write is made outside an operation, so the gate is shut for it: a test
 * build stops one made so with the gate open.
 */
int
test_journal_write(
	struct mount *mountp,
	uint64_t lba,
	uint32_t count,
	const void *buffer,
	uint64_t *sequence)
{
	struct ufs_mount_state *ms;
	int error;
	int gate;

	ms = mountp->m_data;
	mutex_lock(&ms->j3.lock);
	gate = ms->j3.gate;
	ms->j3.gate = 0;
	mutex_unlock(&ms->j3.lock);
	error = j3_write(ms, mountp, lba, count, buffer, NULL, 0);
	mutex_lock(&ms->j3.lock);
	ms->j3.gate = gate;
	*sequence = ms->j3.sequence;
	mutex_unlock(&ms->j3.lock);
	return error;
}

/* Closes and seals the running transaction. */
int
test_journal_commit(
	struct mount *mountp)
{
	struct ufs_mount_state *ms;
	int error;

	ms = mountp->m_data;
	mutex_lock(&ms->j3.lock);
	error = j3_commit_now(ms, mountp);
	mutex_unlock(&ms->j3.lock);
	return error;
}

#ifndef LIMITS_OTHER_KERNEL
/*
 * Makes the slots of the running journal end within a block of the disk, as
 * those of a volume of 4096-byte blocks on a disk of 4096-byte sectors do,
 * which no volume mkfs makes has: the second slot starts within a block,
 * and the commit record shares its block with what follows it.
 */
void
test_journal_unalign(
	struct mount *mountp)
{
	struct ufs_mount_state *ms;

	ms = mountp->m_data;
	mutex_lock(&ms->j3.lock);
	ms->j3.slot_sectors -= ms->j3.disk_sectors / 2U;
	j3_writer_limits(&ms->j3, &ms->j3.geometry);
	mutex_unlock(&ms->j3.lock);
}
#endif
