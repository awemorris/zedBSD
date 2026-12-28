/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 * SPDX-License-Identifier: Zlib
 */

/*
 * What tests/ufs-truncate-crash-host-test.c reaches inside the file system
 * through (tests/ufs-truncate-crash-shim.c): the files whose blocks past
 * their ends the reclaim worker is to free.
 */

#include <stdint.h>

struct mount;

/* Reports the files held for the worker, whether it works on one and how many it let go. */
void test_tails(struct mount *mountp, unsigned *count, unsigned *running, uint64_t *lost);

struct inode;

/* The first sector of one of an inode's indirect blocks, 0 when it has none. */
uint64_t test_indirect_sector(struct inode *inode, unsigned level);

/* The lock the worker reclaims its private inode under, for a scenario to commit between the steps. */
struct mutex *test_reclaim_lock(struct mount *mountp);

/* Whether the current thread is inside a journal operation of the mount. */
int test_in_operation(struct mount *mountp);

/* The journal's counts of the waits for room, the unlinked files reclaimed and the files finished past their ends. */
void test_journal_counts(struct mount *mountp, uint64_t *room_waits, uint64_t *reclaimed, uint64_t *finished);
