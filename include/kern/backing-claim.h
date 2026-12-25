/* Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib */
#ifndef KERN_KERN_BACKING_CLAIM_H
#define KERN_KERN_BACKING_CLAIM_H

#include <stdint.h>

struct backing_claim;
struct disk;
struct file;
struct inode;

enum backing_claim_owner {
	BACKING_CLAIM_SWAP = 1,
	BACKING_CLAIM_LOOP = 2,
	BACKING_CLAIM_FORMAT = 3,
	BACKING_CLAIM_ADMIN = 4,
};

struct backing_claim_extent {
	struct disk *disk;
	uint64_t block;
	uint64_t block_count;
};

/* The stable identity of a backing file: its volume and its object number. */
struct backing_object_key {
	struct disk *leaf;
	uint64_t volume_first;
	uint64_t volume_last;
	uint64_t object;
};

/* A half-open range of blocks on one leaf device. */
struct backing_range {
	struct disk *leaf;
	uint64_t first;
	uint64_t last;
};

/*
 * A caller-owned record of one reserved mutation.  Its fields are private to
 * backing-claim.c.
 *
 * The record is itself the registry's entry: while a reservation is active,
 * the record is linked into a list that every CPU walks.  It must not be
 * moved, copied, zeroed or freed (nor must the object that holds it, such as
 * a mount, a transfer or a file transaction) until backing_mutation_end()
 * has ended the reservation, and it must not be given to a second begin
 * before that.  A begin that fails leaves the record inactive, and ending an
 * inactive record does nothing.
 *
 * active says whether the other fields are in use.  It is read without the
 * registry's lock, so it is written and read atomically, after the other
 * fields when they are cleared, and it stays the record's last field.
 */
struct backing_mutation_guard {
	struct backing_mutation_guard *next;
	struct backing_mutation_guard *previous;
	struct backing_object_key key;
	struct backing_range range;
	struct backing_range filesystem_volume;
	const struct backing_claim *owner;
	const void *execution;
	uint64_t generation;
	unsigned key_valid;
	unsigned range_valid;
	unsigned filesystem_volume_valid;
	unsigned filesystem;
	unsigned active;
};

#ifndef KERN_HEADER_DRIVER_ONLY
/* Claim and mutation calls; kernel only. */
int backing_claim_prepare_inode(struct inode *, enum backing_claim_owner,
				struct backing_claim **);
int backing_claim_finalize(struct backing_claim *,
			   const struct backing_claim_extent *, unsigned);
/* Includes optional file-owned metadata without changing the logical data map. */
int backing_claim_finalize_file(struct backing_claim *, struct file *,
	const struct backing_claim_extent *, unsigned);
int backing_claim_prepare_disk(struct disk *, uint64_t, uint64_t,
			       enum backing_claim_owner,
			       struct backing_claim **);
/* Retain an already owned claim; only final release removes its protection. */
void backing_claim_ref(const struct backing_claim *);
void backing_claim_release(struct backing_claim *);
int backing_claim_inode_matches(const struct backing_claim *, struct inode *,
				int *);

int backing_mutation_begin_inode(struct inode *,
				 struct backing_mutation_guard *);
int backing_mutation_begin_inode_claimed(struct inode *,
					 const struct backing_claim *,
					 struct backing_mutation_guard *);
int backing_mutation_begin_disk(struct disk *, uint64_t, uint64_t,
				const struct backing_claim *,
				struct backing_mutation_guard *);
int backing_mutation_begin_disk_filesystem(
	struct disk *, uint64_t, uint64_t, struct backing_mutation_guard *);
void backing_mutation_end(struct backing_mutation_guard *);
/* Serializes old-media retirement against existing and newly published claims. */
int backing_mutation_begin_retired_disk(struct disk *, struct backing_mutation_guard *);

int backing_claim_check_disk(struct disk *, uint64_t, uint64_t,
			     const struct backing_claim *);
int backing_claim_check_mount(struct disk *, unsigned);
int backing_claim_check_teardown(struct disk *);
/* Finds a claim other than one named whose published extent touches a range. */
int backing_claim_find_extent_owner(struct disk *, uint64_t, uint64_t,
				    const struct backing_claim *,
				    const struct backing_claim **);
#endif

#endif
