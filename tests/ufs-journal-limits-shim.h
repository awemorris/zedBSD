/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 * SPDX-License-Identifier: Zlib
 */

/*
 * What tests/ufs-journal-limits-host-test.c reaches inside the file system
 * through (tests/ufs-journal-limits-shim.c): writes of metadata straight
 * into the running transaction, a commit of it, and the journal's limits.
 */

/* The journal's limits and where it stands. */
struct test_journal_limits {
	uint32_t ranges_max;
	uint32_t payload_max;
	uint32_t slot_sectors;
	uint32_t desc_sectors_max;
	uint64_t sequence;
};

void test_journal_limits(struct mount *mountp, struct test_journal_limits *limits);
void test_journal_gate(struct mount *mountp, int gate);
int test_journal_write(struct mount *mountp, uint64_t lba, uint32_t count, const void *buffer, uint64_t *sequence);
int test_journal_commit(struct mount *mountp);
void test_journal_unalign(struct mount *mountp);
