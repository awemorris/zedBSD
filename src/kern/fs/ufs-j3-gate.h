/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The batched journal's operation gate: the arithmetic of the room each
 * metadata operation reserves in the running transaction.
 *
 * Every operation that changes metadata on a volume with the batched
 * journal is begun and ended; the running transaction is closed only
 * between operations, so that a commit holds whole operations and a crash
 * never applies half of one.  An operation reserves, when it begins, the
 * most its kind can log: new sectors in the slot's payload, new ranges in
 * the descriptor, and new entries in the set of freed blocks.  A begin
 * that does not fit waits for reservations to come back, or closes the
 * transaction itself when even an empty reservation would not fit.
 *
 * Only the arithmetic is here, without locks or I/O: the journal keeps the
 * counts under its lock.  Each budget is the static worst case of the code
 * that the kind covers, written as a sum of named terms (in blocks), so
 * that a test can match each term against the shape that needs it.  Shapes
 * a test volume cannot practically build -- a directory grown into its
 * double or triple indirect blocks -- rest on the static count alone.
 *
 * Symbols: B is a block in sectors, S the superblock's summary sectors, L
 * the depth of the indirect tree.  A block term costs B sectors and two
 * ranges (a block can be written at two sizes), and every budget adds the
 * superblock once.
 *
 * A budget also counts buffer lines: the journal sets lines aside at the
 * mount, so that an operation that began never lacks one.  Each block of
 * a budget, the superblock's summaries and one block only read cost their
 * lines, one more each on a partition that does not start on a line.  The
 * reserve holds UFS_RESERVE_OPERATIONS times the lines of a rename, the
 * largest budget, on an aligned partition.
 */

#ifndef DRIVERS_FS_UFS_J3_GATE_H
#define DRIVERS_FS_UFS_J3_GATE_H

#include <stdint.h>

/* The sectors of the superblock's summaries a cylinder group's write rewrites. */
#define J3_GATE_SUPER_SECTORS	16U

/* The levels of indirect blocks above a file's data. */
#define J3_GATE_DEPTH		3U

/*
 * The most blocks one truncate step frees, indirect blocks counted: the
 * budget's freed entries come to no more than this.
 */
#define J3_GATE_TRUNC_STEP_MAX	8192U

/* The renames' worth of lines the reserve holds for operations. */
#define UFS_RESERVE_OPERATIONS	6U

/* The lines the reserve holds for a commit: a 64 KiB copy, the record, the ends. */
#define J3_GATE_COMMIT_LINES	20U


/* The kinds of operation, each with a budget of its own. */
enum ufs_j3_op_kind {
	J3_OP_INODE = 0,
	J3_OP_NAME,
	J3_OP_RENAME,
	J3_OP_XATTR,
	J3_OP_QUOTA,
	J3_OP_ALLOC,
	J3_OP_TRUNC,
	J3_OP_RECLAIM,
	J3_OP_KINDS
};

/*
 * An amount of a transaction's room: payload sectors, descriptor ranges,
 * freed blocks, and lines of the reserve.
 */
struct ufs_j3_budget {
	uint32_t sectors;
	uint32_t ranges;
	uint32_t freed;
	uint32_t lines;
};

/* The shape of a journal that the budgets are worked out from. */
struct ufs_j3_geometry {
	/* A file system block, in sectors. */
	uint32_t block_sectors;
	/* The most sectors a slot's payload holds. */
	uint32_t payload_max;
	/* The most ranges a slot's descriptor lists. */
	uint32_t ranges_max;
	/* The most blocks a transaction's set of freed blocks takes (half its slots). */
	uint32_t freed_capacity;
	/* The lines of one file system block, and of the superblock's summaries, on this partition. */
	uint32_t block_lines;
	uint32_t super_lines;
	/* The lines the reserve holds for operations. */
	uint32_t lines_max;
};

/* What a begin finds when it asks whether its budget fits. */
enum ufs_j3_admit {
	/* The budget fits beside the room used and reserved: the operation begins. */
	J3_ADMIT = 0,
	/* Nothing is reserved and the transaction is empty: it begins anyway. */
	J3_ADMIT_EMPTY,
	/* It fits once the reservations of the operations in flight come back. */
	J3_ADMIT_WAIT,
	/* Nothing is in flight and the transaction is empty, but lines of the reserve have to return first. */
	J3_ADMIT_RETURN,
	/* It does not fit even then: the transaction has to be closed first. */
	J3_ADMIT_CLOSE
};

/*
 * The blocks and freed entries of one kind, each term named.  No kind
 * carries file content: the allocators hold back the blocks a commit not
 * yet durable freed, so content never goes into the journal.
 */
struct ufs_j3_terms {
	uint32_t blocks;
	uint32_t freed;
};

/*
 * Works out the blocks of one kind, term by term.
 *
 * NAME: the parent directory's new block, the indirect blocks that reach
 * it, the new inode's block, the parent's inode, the inode's group, the
 * groups of the directory block and its indirect blocks, the new
 * directory's first block and its group, a symbolic link's block and its
 * group; freed: the blocks a failed creation gives back.
 *
 * RENAME: the two parents' blocks, the new parent's new block, its
 * indirect blocks and their groups, the block of "..", four inodes, and
 * the replaced directory's block; the replaced target is reclaimed apart.
 *
 * XATTR: the inode, two new attribute blocks, two freed ones, and four
 * groups.  QUOTA: an XATTR on the root and the quota's two own writes.
 *
 * ALLOC: the group, the inode, the leaf, the new indirect blocks and their
 * parents; freed: an undone allocation's blocks.
 *
 * TRUNC (the least one step needs): the blocks holding the pointers of a
 * chain of indirect blocks that one freed block empties (the indirect
 * blocks and the inode's block) and their groups; freed: the chain.
 *
 * RECLAIM: the inode, its group, two attribute blocks and their groups.
 */
static inline void
j3_gate_terms(
	enum ufs_j3_op_kind kind,
	struct ufs_j3_terms *terms)
{
	uint32_t depth;

	depth = J3_GATE_DEPTH;

	/* Sums the named terms of the kind. */
	switch (kind) {
	case J3_OP_INODE:
		/* inode */
		terms->blocks = 1U;
		terms->freed = 0U;
		break;
	case J3_OP_NAME:
		/* parent block + indirect + inode block + parent inode + inode group + groups of the directory blocks + new directory block + its group + link block + its group */
		terms->blocks = 1U + depth + 1U + 1U + 1U + (depth + 1U) + 1U + 1U + 1U + 1U;
		terms->freed = depth + 3U;
		break;
	case J3_OP_RENAME:
		/* two parents' blocks + new block + indirect + their groups + ".." block + four inodes + replaced directory's block */
		terms->blocks = 2U + 1U + depth + (depth + 1U) + 1U + 4U + 1U;
		terms->freed = depth + 3U;
		break;
	case J3_OP_XATTR:
		/* inode + two new blocks + two freed blocks + four groups */
		terms->blocks = 1U + 2U + 2U + 4U;
		terms->freed = 4U;
		break;
	case J3_OP_QUOTA:
		/* an attribute change + the quota's two own writes */
		terms->blocks = (1U + 2U + 2U + 4U) + 2U;
		terms->freed = 4U;
		break;
	case J3_OP_ALLOC:
		/* group + inode + leaf + new indirect blocks + their parents */
		terms->blocks = 1U + 1U + 1U + depth + depth;
		terms->freed = depth + 1U;
		break;
	case J3_OP_TRUNC:
		/* the chain's pointer holders (indirect blocks + inode block) + their groups */
		terms->blocks = (depth + 1U) + (depth + 1U);
		terms->freed = depth + 1U;
		break;
	case J3_OP_RECLAIM:
	default:
		/* inode + group + two attribute blocks + their groups */
		terms->blocks = 1U + 1U + 2U + 2U;
		terms->freed = 2U;
		break;
	}
}

/*
 * Works out the lines a block, the superblock's summaries and the reserve
 * take.  block_bytes is a file system block, line_bytes a buffer line, and
 * aligned whether the partition starts on a line.
 */
static inline void
j3_gate_lines_shape(
	struct ufs_j3_geometry *geometry,
	uint32_t block_bytes,
	uint32_t line_bytes,
	int aligned)
{
	struct ufs_j3_terms terms;
	uint32_t block_lines;
	uint32_t super_lines;

	/* A block is at least a line; the summaries are whole lines. */
	block_lines = block_bytes / line_bytes;
	if (block_lines == 0)
		block_lines = 1U;
	super_lines = (J3_GATE_SUPER_SECTORS * 512U + line_bytes - 1U) / line_bytes;

	/* The reserve is sized by a rename on an aligned partition. */
	j3_gate_terms(J3_OP_RENAME, &terms);
	geometry->lines_max = UFS_RESERVE_OPERATIONS * (terms.blocks * block_lines + super_lines + block_lines);

	/* A partition off a line spreads each of them over one line more. */
	if (!aligned) {
		block_lines++;
		super_lines++;
	}
	geometry->block_lines = block_lines;
	geometry->super_lines = super_lines;
}

/* Converts a count of blocks into the sectors, ranges and lines a budget holds. */
static inline void
j3_gate_blocks(
	const struct ufs_j3_geometry *geometry,
	uint32_t blocks,
	struct ufs_j3_budget *budget)
{
	/* Each block costs a block of sectors and two ranges; the superblock comes once. */
	budget->sectors = blocks * geometry->block_sectors + J3_GATE_SUPER_SECTORS;
	budget->ranges = 2U * blocks + 2U;

	/* Lines: the blocks, the summaries, and one block that is only read. */
	budget->lines = blocks * geometry->block_lines + geometry->super_lines + geometry->block_lines;
}

/* Works out the least a truncate step needs: one step with its chain. */
static inline void
j3_gate_trunc_floor(
	const struct ufs_j3_geometry *geometry,
	struct ufs_j3_budget *floor)
{
	struct ufs_j3_terms terms;

	/* The chain's terms, as blocks. */
	j3_gate_terms(J3_OP_TRUNC, &terms);
	j3_gate_blocks(geometry, terms.blocks, floor);
	floor->freed = terms.freed;
}

/* Works out the budget of one kind of operation on a journal of the given shape. */
static inline void
j3_gate_budget(
	const struct ufs_j3_geometry *geometry,
	enum ufs_j3_op_kind kind,
	struct ufs_j3_budget *budget)
{
	struct ufs_j3_terms terms;
	uint32_t upper;

	/* The named terms, as sectors and ranges. */
	j3_gate_terms(kind, &terms);
	j3_gate_blocks(geometry, terms.blocks, budget);
	budget->freed = terms.freed;

	/* A truncate step takes the larger of its floor and a share of the transaction. */
	if (kind == J3_OP_TRUNC) {
		/* A sixteenth of the descriptor, up to 128 ranges. */
		upper = geometry->ranges_max / 16U;
		if (upper > 128U)
			upper = 128U;
		if (upper > budget->ranges)
			budget->ranges = upper;

		/* A sixteenth of the payload, up to 128 blocks. */
		upper = geometry->payload_max / 16U;
		if (upper > 128U * geometry->block_sectors)
			upper = 128U * geometry->block_sectors;
		if (upper > budget->sectors)
			budget->sectors = upper;

		/* A quarter of the freed set, up to a step's most. */
		upper = geometry->freed_capacity / 4U;
		if (upper > J3_GATE_TRUNC_STEP_MAX)
			upper = J3_GATE_TRUNC_STEP_MAX;
		if (upper > budget->freed)
			budget->freed = upper;
	}
}

/* Works out the spare room no begin is admitted into, for writes past a budget or outside an operation. */
static inline void
j3_gate_spare(
	const struct ufs_j3_geometry *geometry,
	struct ufs_j3_budget *spare)
{
	/* A sixteenth of each dimension, and at least 32 ranges. */
	spare->sectors = geometry->payload_max / 16U;
	spare->ranges = geometry->ranges_max / 16U;
	if (spare->ranges < 32U)
		spare->ranges = 32U;
	spare->freed = geometry->freed_capacity / 16U;

	/* No write takes lines past a budget. */
	spare->lines = 0;
}

/* Asks whether an amount is within a limit in every dimension. */
static inline int
j3_gate_within(
	uint64_t sectors,
	uint64_t ranges,
	uint64_t freed,
	uint64_t lines,
	const struct ufs_j3_budget *limit)
{
	/* Each dimension on its own. */
	if (sectors > limit->sectors)
		return 0;
	if (ranges > limit->ranges)
		return 0;
	if (freed > limit->freed)
		return 0;
	if (lines > limit->lines)
		return 0;

	/* The amount fits. */
	return 1;
}

/* Works out the room a begin may be admitted into: the transaction's less its spare room. */
static inline void
j3_gate_admit_limit(
	const struct ufs_j3_geometry *geometry,
	struct ufs_j3_budget *limit)
{
	struct ufs_j3_budget spare;

	/* Each limit less its spare, never below zero. */
	j3_gate_spare(geometry, &spare);
	limit->sectors = 0;
	if (geometry->payload_max > spare.sectors)
		limit->sectors = geometry->payload_max - spare.sectors;
	limit->ranges = 0;
	if (geometry->ranges_max > spare.ranges)
		limit->ranges = geometry->ranges_max - spare.ranges;
	limit->freed = 0;
	if (geometry->freed_capacity > spare.freed)
		limit->freed = geometry->freed_capacity - spare.freed;
	limit->lines = geometry->lines_max;
}

/* Works out the physical room of a transaction: all of it. */
static inline void
j3_gate_physical_limit(
	const struct ufs_j3_geometry *geometry,
	struct ufs_j3_budget *limit)
{
	/* The payload, the descriptor and the freed set, whole. */
	limit->sectors = geometry->payload_max;
	limit->ranges = geometry->ranges_max;
	limit->freed = geometry->freed_capacity;
	limit->lines = geometry->lines_max;
}

/*
 * Asks whether a journal of the given shape fits its budgets: twice the
 * largest fixed budget (and twice a truncate step's floor) beside the
 * spare room, so that the next operation fits while the largest one is in
 * flight.  A journal that does not fit is not opened.
 */
static inline int
j3_gate_fits(
	const struct ufs_j3_geometry *geometry)
{
	struct ufs_j3_budget largest;
	struct ufs_j3_budget budget;
	struct ufs_j3_budget limit;
	unsigned kind;

	/* A shape without room for anything does not fit. */
	if (geometry->block_sectors == 0 || geometry->payload_max == 0 ||
	    geometry->ranges_max == 0 || geometry->freed_capacity == 0 ||
	    geometry->lines_max == 0)
		return 0;

	/* Finds the largest fixed budget in each dimension, the truncate step's floor among them. */
	j3_gate_trunc_floor(geometry, &largest);
	for (kind = 0; kind < J3_OP_KINDS; kind++) {
		/* A truncate step's budget grows with the journal: its floor stands for it. */
		if (kind == J3_OP_TRUNC)
			continue;
		j3_gate_budget(geometry, (enum ufs_j3_op_kind)kind, &budget);
		if (budget.sectors > largest.sectors)
			largest.sectors = budget.sectors;
		if (budget.ranges > largest.ranges)
			largest.ranges = budget.ranges;
		if (budget.freed > largest.freed)
			largest.freed = budget.freed;
		if (budget.lines > largest.lines)
			largest.lines = budget.lines;
	}

	/* Twice the largest beside the spare room. */
	j3_gate_admit_limit(geometry, &limit);
	if (!j3_gate_within(2ULL * largest.sectors, 2ULL * largest.ranges, 2ULL * largest.freed,
			    2ULL * largest.lines, &limit))
		return 0;

	/* The journal fits its budgets. */
	return 1;
}

/*
 * Decides a begin: used is the room the running transaction takes (and
 * the reserve's lines that are away), reserved what the operations in
 * flight hold back, ahead the budget of a waiter ahead of this begin (zero
 * for the first waiter), ops the operations in flight.
 */
static inline enum ufs_j3_admit
j3_gate_decide(
	const struct ufs_j3_geometry *geometry,
	const struct ufs_j3_budget *used,
	const struct ufs_j3_budget *reserved,
	const struct ufs_j3_budget *ahead,
	const struct ufs_j3_budget *budget,
	unsigned ops)
{
	struct ufs_j3_budget limit;
	int fits;
	int empty;

	/* The room a begin may take. */
	j3_gate_admit_limit(geometry, &limit);

	/* Fits beside everything used and held back. */
	fits = j3_gate_within((uint64_t)used->sectors + reserved->sectors + ahead->sectors + budget->sectors,
			      (uint64_t)used->ranges + reserved->ranges + ahead->ranges + budget->ranges,
			      (uint64_t)used->freed + reserved->freed + ahead->freed + budget->freed,
			      (uint64_t)used->lines + reserved->lines + ahead->lines + budget->lines,
			      &limit);
	if (fits)
		return J3_ADMIT;

	/*
	 * An empty transaction with nothing held back admits any room, so
	 * nothing waits forever, but it cannot make lines: those that are
	 * away return on their own.
	 */
	empty = 0;
	if (used->sectors == 0 && used->ranges == 0 && used->freed == 0)
		empty = 1;
	if (ops == 0 && empty) {
		if ((uint64_t)used->lines + budget->lines > limit.lines)
			return J3_ADMIT_RETURN;
		return J3_ADMIT_EMPTY;
	}

	/* Fits once the operations in flight give their reservations back. */
	fits = j3_gate_within((uint64_t)used->sectors + budget->sectors,
			      (uint64_t)used->ranges + budget->ranges,
			      (uint64_t)used->freed + budget->freed,
			      (uint64_t)used->lines + budget->lines,
			      &limit);
	if (fits && ops != 0)
		return J3_ADMIT_WAIT;

	/* The transaction has to be closed before the begin fits. */
	return J3_ADMIT_CLOSE;
}

/*
 * Charges one dimension of a write: need comes from what the operation
 * has left (left), and what it lacks from the spare room.  *taken and
 * *extra report the two parts; the call reports 0 when the write would
 * take the transaction past its physical room, else 1.
 */
static inline int
j3_gate_charge(
	uint32_t left,
	uint32_t need,
	uint64_t used,
	uint64_t reserved,
	uint32_t physical,
	uint32_t *taken,
	uint32_t *extra)
{
	/* Takes what the operation has left first. */
	*taken = need;
	if (*taken > left)
		*taken = left;
	*extra = need - *taken;

	/* What the operation lacks must fit beside everything used and held back. */
	if (*extra != 0 && used + reserved + *extra > physical)
		return 0;

	/* The write fits. */
	return 1;
}

/*
 * Asks whether a truncate step stops before its next block: once it has
 * freed its most, or once what its operation has left could not carry one
 * more block with the chain of indirect blocks that block may empty.
 */
static inline int
j3_gate_trunc_stop(
	const struct ufs_j3_geometry *geometry,
	const struct ufs_j3_budget *left,
	uint32_t freed_in_step)
{
	struct ufs_j3_budget floor;

	/* A step frees no more than its most, indirect blocks counted. */
	if (freed_in_step >= J3_GATE_TRUNC_STEP_MAX)
		return 1;

	/* The next block and its chain must fit in what is left. */
	j3_gate_trunc_floor(geometry, &floor);
	if (left->sectors < floor.sectors)
		return 1;
	if (left->ranges < floor.ranges)
		return 1;
	if (left->freed < floor.freed)
		return 1;

	/* The step goes on. */
	return 0;
}

/*
 * Asks whether a truncate step takes its next block: the blocks the
 * release writes that the running transaction does not hold yet
 * (new_blocks: the block's pointer holder and group, and those of the
 * chain of indirect blocks it may empty) and the entries it frees (freed:
 * the block and that chain), beside the superblock's summaries and the
 * inode's write at the step's end, must fit in what the operation has
 * left, and the step frees no more than its most.
 */
static inline int
j3_gate_trunc_next_fits(
	const struct ufs_j3_geometry *geometry,
	const struct ufs_j3_budget *left,
	uint32_t freed_in_step,
	uint32_t new_blocks,
	uint32_t freed)
{
	uint64_t sectors;
	uint64_t ranges;

	/* A step frees no more than its most, indirect blocks counted. */
	if ((uint64_t)freed_in_step + freed > J3_GATE_TRUNC_STEP_MAX)
		return 0;

	/* The new blocks, the summaries, and the inode's block at the end. */
	sectors = (uint64_t)(new_blocks + 1U) * geometry->block_sectors + J3_GATE_SUPER_SECTORS;
	ranges = 2ULL * (new_blocks + 1U) + 2U;

	/* Fits in what is left, in every dimension; lines are held to the end. */
	return j3_gate_within(sectors, ranges, freed, 0, left);
}

#endif
