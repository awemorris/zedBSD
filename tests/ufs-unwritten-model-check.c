/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Exhaustive state-space check of the way a read in src/kern/fs/ufs.c
 * decides, without the journal lock, that no page run of unwritten blocks
 * remains in either transaction's table (ufs_unwritten_map() and
 * ufs_unwritten_find()): the ordered_pages flag stored with release when a
 * run is added (j3_ordered_new_run()) and when the closed table is emptied
 * (j3_finish_commit()), and loaded with acquire without the lock.
 *
 * One file has two blocks.  The first has an unwritten page run in the
 * running transaction; an allocating thread may add the second's run to the
 * running transaction.  A committing thread twice closes the running
 * transaction, drops the cache lines of closed unwritten runs, writes zeroes
 * over them, and empties the closed table; it may fail once before or after
 * the zeroes and seal the same transaction again.  A reading thread reads
 * twice and may ask a read-ahead worker for blocks.  The disk starts with
 * stale bytes, and a cache line may hold them too.  No read may return stale
 * bytes instead of zeroes.
 *
 * The check runs without and with the seal's settling of the pages, which
 * takes the journal lock between the zeroes and the emptying of the table:
 * a settled run is read from the disk as soon as the lock is let go, and the
 * unlock orders the stores before it, so only the runs without settling show
 * what the flag's release store is for.
 *
 * Each runs under sequential consistency and again with stores held in each
 * writer's store buffer: stores to different places leave it in any order, a
 * release (an unlock, or the release store of ordered_pages) waits for every
 * store before it, an acquire holds nothing back, and a relaxed load of the
 * flag may come after the loads that follow it in the program.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_STATES	6000000U
#define HASH_SIZE	(1U << 23)
#define BUFFER_MAX	12

/* The shared places. */
enum place {
	DISK0,
	DISK1,
	CACHE0,
	CACHE1,
	OPEN0,
	OPEN1,
	CLOSED0,
	CLOSED1,
	OPEN_COUNT,
	CLOSED_COUNT,
	ORDERED_PAGES,
	PLACES
};

/* What the disk and a cache line hold. */
#define DISK_ZERO	0
#define DISK_STALE	1
#define LINE_NONE	0
#define LINE_ZERO	1
#define LINE_STALE	2

/* What a table says of a block's run. */
#define RUN_UNSETTLED	1
#define RUN_SETTLED	2

/* The lock holders. */
#define FREE		0
#define COMMITTER	1
#define ALLOCATOR	2
#define READER		3

/* The variants of the protocol. */
enum variant {
	CLEAN,
	COUNTS,
	CLEAR_EARLY,
	RELAXED_RELEASE,
	RELAXED_ACQUIRE,
	CLEAR_IGNORES_OPEN,
	NO_SET_ON_ADD,
	CLEAR_ON_FAILURE,
	NO_AHEAD_CHECK,
	SETTLE_EARLY,
	VARIANTS
};

/* Names of the variants, for reporting. */
static const char *const variant_name[VARIANTS] = {
	"clean",
	"two counts without the lock",
	"flag cleared before the zeroes",
	"flag stored relaxed",
	"flag loaded relaxed",
	"flag cleared ignoring running runs",
	"run added without setting flag",
	"flag cleared by a failed commit",
	"read-ahead without asking",
	"settled before the zeroes"
};

/*
 * Which variants fail without settling and with it, under sequential
 * consistency and with held stores.  SETTLE_EARLY is run only with settling.
 */
static const int fails[2][2][VARIANTS] = {
	{
		{ 0, 1, 1, 0, 0, 1, 1, 1, 1, 0 },
		{ 0, 1, 1, 1, 1, 1, 1, 1, 1, 0 }
	},
	{
		{ 0, 1, 1, 0, 0, 1, 1, 1, 1, 1 },
		{ 0, 1, 1, 0, 1, 1, 1, 1, 1, 1 }
	}
};

/* One thread's held stores, oldest first. */
struct buffer {
	uint8_t count;
	uint8_t place[BUFFER_MAX];
	uint8_t value[BUFFER_MAX];
};

/* One state; bytes only, so that equal states compare equal. */
struct state {
	uint8_t memory[PLACES];
	struct buffer committer;
	struct buffer allocator;
	uint8_t lock;
	uint8_t file_lock;
	uint8_t c_pc;
	uint8_t c_round;
	uint8_t c_failed;
	uint8_t a_pc;
	uint8_t r_pc;
	uint8_t r_reads;
	uint8_t r_block;
	uint8_t r_value;
	uint8_t queued;
};

/* One node of the breadth-first search tree. */
struct node {
	struct state state;
	int32_t parent;
	const char *action;
};

/* The search table, hash index, and current run parameters. */
static struct node *nodes;
static uint32_t node_count;
static uint32_t *hash_table;
static enum variant variant;
static int weak;
static int settling;
static int violated;

static void reach(const struct state *s, int32_t parent, const char *action);
static void trace(int32_t index);
static void violation(int32_t index, const char *action);
static uint8_t view(const struct state *s, const struct buffer *b, enum place place);
static void store(struct state *s, struct buffer *b, enum place place, uint8_t value);
static void drain(const struct state *s, int32_t index, int is_committer);
static void committer(const struct state *s, int32_t index);
static void allocator(const struct state *s, int32_t index);
static int in_tables(const struct state *s, unsigned block);
static uint8_t read_line(struct state *s, unsigned block);
static void reader(const struct state *s, int32_t index);
static void ahead(const struct state *s, int32_t index);
static int explore(enum variant which, int held, int settled);

/* Runs every variant under every memory order and checks the expected outcomes. */
int
main(
	void)
{
	int settled;
	int held;
	int wrong;
	int failed;
	int which;

	/* Allocates the state table and its open-addressed hash index. */
	nodes = malloc((size_t)MAX_STATES * sizeof(*nodes));
	hash_table = malloc((size_t)HASH_SIZE * sizeof(*hash_table));
	if (nodes == NULL || hash_table == NULL) {
		fprintf(stderr, "no memory\n");
		return 2;
	}

	/* Explores every combination of settling, variant, and memory order. */
	wrong = 0;
	for (settled = 0; settled < 2; settled++) {
		for (which = 0; which < VARIANTS; which++) {
			if (which == SETTLE_EARLY && !settled)
				continue;
			for (held = 0; held < 2; held++) {
				failed = explore((enum variant)which, held, settled);
				if (failed != fails[settled][held][which]) {
					printf("FAIL: %s, %s%s, was to %s\n",
					       variant_name[which],
					       held ? "held" : "in order",
					       settled ? ", settling" : "",
					       failed ? "pass" : "be violated");
					wrong = 1;
				}
			}
		}
	}

	/* Reports the overall outcome and frees the search tables. */
	printf("ufs-unwritten-model-check: %s\n", wrong ? "FAIL" : "PASS");
	free(nodes);
	free(hash_table);

	if (wrong != 0)
		return 1;

	/* Succeeded: every clean and mutated variant matched its expectation. */
	return 0;
}

/* Adds a state unless it was seen. */
static void
reach(
	const struct state *s,
	int32_t parent,
	const char *action)
{
	const uint8_t *bytes;
	uint64_t h;
	uint32_t slot;
	size_t i;

	/* Hashes the raw state bytes into the open-addressed table. */
	bytes = (const uint8_t *)s;
	h = UINT64_C(14695981039346656037);
	for (i = 0; i < sizeof(*s); i++)
		h = (h ^ bytes[i]) * UINT64_C(1099511628211);

	/* Probes until an empty slot or an identical state is found. */
	for (slot = (uint32_t)h & (HASH_SIZE - 1U);; slot = (slot + 1U) & (HASH_SIZE - 1U)) {
		if (hash_table[slot] == 0)
			break;
		if (memcmp(&nodes[hash_table[slot] - 1U].state, s, sizeof(*s)) == 0)
			return;
	}

	/* Refuses a search that outgrew the node table. */
	if (node_count == MAX_STATES) {
		fprintf(stderr, "too many states\n");
		exit(2);
	}

	/* Records the new state and indexes it. */
	nodes[node_count].state = *s;
	nodes[node_count].parent = parent;
	nodes[node_count].action = action;
	hash_table[slot] = ++node_count;
}

/* Prints the steps that led to a state, oldest first. */
static void
trace(
	int32_t index)
{
	if (nodes[index].parent >= 0)
		trace(nodes[index].parent);
	printf("    %s\n", nodes[index].action);
}

/* Reports the first read of stale bytes from an unwritten block. */
static void
violation(
	int32_t index,
	const char *action)
{
	if (violated)
		return;
	violated = 1;
	printf("  counterexample: stale bytes read from an unwritten block\n");
	trace(index);
	printf("    %s\n", action);
}

/* Reads a thread's view of a place: its newest held store, or shared memory. */
static uint8_t
view(
	const struct state *s,
	const struct buffer *b,
	enum place place)
{
	int i;

	/* Searches the store buffer from newest to oldest. */
	for (i = b->count - 1; i >= 0; i--) {
		if (b->place[i] == place)
			return b->value[i];
	}

	/* Falls back to shared memory. */
	return s->memory[place];
}

/* Issues a store: buffered under weak ordering, immediate under SC. */
static void
store(
	struct state *s,
	struct buffer *b,
	enum place place,
	uint8_t value)
{
	/* Stores directly under sequential consistency. */
	if (!weak) {
		s->memory[place] = value;
		return;
	}

	/* Appends the store to the thread's buffer. */
	if (b->count == BUFFER_MAX) {
		fprintf(stderr, "a store buffer is full\n");
		exit(2);
	}
	b->place[b->count] = (uint8_t)place;
	b->value[b->count] = value;
	b->count++;
}

/* Lets one held store reach memory; stores to the same place keep their order. */
static void
drain(
	const struct state *s,
	int32_t index,
	int is_committer)
{
	const struct buffer *b;
	struct state next;
	struct buffer *nb;
	int i;
	int j;

	/* Tries draining each oldest buffered store for a given place. */
	b = is_committer ? &s->committer : &s->allocator;
	for (i = 0; i < b->count; i++) {
		for (j = 0; j < i; j++) {
			if (b->place[j] == b->place[i])
				break;
		}
		if (j < i)
			continue;
		next = *s;
		nb = is_committer ? &next.committer : &next.allocator;
		next.memory[b->place[i]] = b->value[i];
		for (j = i; j + 1 < nb->count; j++) {
			nb->place[j] = nb->place[j + 1];
			nb->value[j] = nb->value[j + 1];
		}
		nb->count--;
		nb->place[nb->count] = 0;
		nb->value[nb->count] = 0;
		reach(&next, index, is_committer ? "committer store lands" : "allocator store lands");
	}
}

/* Advances the committing thread by one step. */
static void
committer(
	const struct state *s,
	int32_t index)
{
	struct state n;
	struct buffer *b;
	uint8_t next_flag;
	unsigned p;

	n = *s;
	b = &n.committer;

	/* Dispatches on the committer's program counter. */
	switch (s->c_pc) {
	case 0:
		if (s->lock != FREE)
			return;
		n.lock = COMMITTER;
		n.c_pc = 1;
		reach(&n, index, "commit: locks to close");
		return;
	case 1:
		store(&n, b, CLOSED0, view(&n, b, OPEN0));
		store(&n, b, CLOSED1, view(&n, b, OPEN1));
		store(&n, b, CLOSED_COUNT, view(&n, b, OPEN_COUNT));
		store(&n, b, OPEN0, 0);
		store(&n, b, OPEN1, 0);
		store(&n, b, OPEN_COUNT, 0);
		n.c_pc = 2;
		reach(&n, index, "commit: closes the transaction");
		return;
	case 2:
		if (b->count != 0)
			return;
		n.lock = FREE;
		n.c_pc = 3;
		reach(&n, index, "commit: unlocks");
		return;
	case 3:
		/* The commit may fail before the zeroes. */
		if (!s->c_failed) {
			n.c_pc = 10;
			reach(&n, index, "commit: fails before the zeroes");
			n = *s;
		}
		if (variant == CLEAR_EARLY) {
			if (b->count != 0)
				return;
			n.memory[ORDERED_PAGES] = 0;
		}
		for (p = 0; p < 2U; p++) {
			if (view(&n, b, (enum place)(CLOSED0 + p)) == RUN_UNSETTLED)
				n.memory[CACHE0 + p] = LINE_NONE;
		}
		n.c_pc = variant == SETTLE_EARLY ? 12 : 4;
		reach(&n, index, "commit: drops cache lines of closed runs");
		return;
	case 4:
		for (p = 0; p < 2U; p++) {
			if (view(&n, b, (enum place)(CLOSED0 + p)) != 0)
				store(&n, b, (enum place)(DISK0 + p), DISK_ZERO);
		}
		n.c_pc = settling && variant != SETTLE_EARLY ? 12 : 5;
		reach(&n, index, "commit: writes zeroes");
		return;
	case 5:
		if (!s->c_failed) {
			n.c_pc = 10;
			reach(&n, index, "commit: fails after the zeroes");
			n = *s;
		}
		if (s->lock != FREE)
			return;
		n.lock = COMMITTER;
		n.c_pc = 6;
		reach(&n, index, "commit: locks to finish");
		return;
	case 6:
		store(&n, b, CLOSED0, 0);
		store(&n, b, CLOSED1, 0);
		store(&n, b, CLOSED_COUNT, 0);
		n.c_pc = 7;
		reach(&n, index, "commit: empties closed table");
		return;
	case 7:
		if (variant == CLEAR_EARLY) {
			n.c_pc = 8;
			reach(&n, index, "commit: flag already cleared");
			return;
		}
		next_flag = 0;
		if (variant != CLEAR_IGNORES_OPEN && view(&n, b, OPEN_COUNT) != 0)
			next_flag = 1;
		if (variant == RELAXED_RELEASE) {
			store(&n, b, ORDERED_PAGES, next_flag);
		} else {
			if (b->count != 0)
				return;
			n.memory[ORDERED_PAGES] = next_flag;
		}
		n.c_pc = 8;
		reach(&n, index, "commit: updates ordered_pages");
		return;
	case 8:
		if (b->count != 0)
			return;
		n.lock = FREE;
		n.c_round = (uint8_t)(s->c_round + 1U);
		n.c_pc = n.c_round < 2 ? 0 : 20;
		reach(&n, index, "commit: unlocks");
		return;
	case 12:
		/* Zero writes finished before taking the lock back. */
		if (s->lock != FREE || b->count != 0)
			return;
		n.lock = COMMITTER;
		n.c_pc = 13;
		reach(&n, index, "commit: locks to settle");
		return;
	case 13:
		for (p = 0; p < 2U; p++) {
			if (view(&n, b, (enum place)(CLOSED0 + p)) != 0)
				store(&n, b, (enum place)(CLOSED0 + p), RUN_SETTLED);
		}
		n.c_pc = 14;
		reach(&n, index, "commit: settles pages");
		return;
	case 14:
		if (b->count != 0)
			return;
		n.lock = FREE;
		n.c_pc = variant == SETTLE_EARLY ? 4 : 5;
		reach(&n, index, "commit: unlocks after settling");
		return;
	case 10:
		if (s->lock != FREE || b->count != 0)
			return;
		n.lock = COMMITTER;
		n.c_pc = 11;
		reach(&n, index, "failed commit: locks");
		return;
	case 11:
		if (variant == CLEAR_ON_FAILURE)
			n.memory[ORDERED_PAGES] = 0;
		n.lock = FREE;
		n.c_failed = 1;
		n.c_pc = 3;
		reach(&n, index, "failed commit: unlocks to seal again");
		return;
	default:
		return;
	}
}

/* Advances the allocating thread: adds a run for block 1 and sets ordered_pages. */
static void
allocator(
	const struct state *s,
	int32_t index)
{
	struct state n;
	struct buffer *b;

	n = *s;
	b = &n.allocator;

	/* Dispatches on the allocator's program counter. */
	switch (s->a_pc) {
	case 0:
		if (s->file_lock != FREE)
			return;
		n.file_lock = ALLOCATOR;
		n.a_pc = 1;
		reach(&n, index, "allocate: takes file lock");
		return;
	case 1:
		if (s->lock != FREE)
			return;
		n.lock = ALLOCATOR;
		n.a_pc = 2;
		reach(&n, index, "allocate: locks journal");
		return;
	case 2:
		store(&n, b, OPEN1, RUN_UNSETTLED);
		store(&n, b, OPEN_COUNT, (uint8_t)(view(&n, b, OPEN_COUNT) + 1U));
		n.a_pc = 3;
		reach(&n, index, "allocate: adds second block run");
		return;
	case 3:
		if (variant != NO_SET_ON_ADD) {
			if (variant == RELAXED_RELEASE) {
				store(&n, b, ORDERED_PAGES, 1);
			} else {
				if (b->count != 0)
					return;
				n.memory[ORDERED_PAGES] = 1;
			}
		}
		n.a_pc = 4;
		reach(&n, index, "allocate: sets ordered_pages");
		return;
	case 4:
		if (b->count != 0)
			return;
		n.lock = FREE;
		n.file_lock = FREE;
		n.a_pc = 5;
		reach(&n, index, "allocate: unlocks");
		return;
	default:
		return;
	}
}

/* Reports whether either table still marks the block as unsettled. */
static int
in_tables(
	const struct state *s,
	unsigned block)
{
	if (s->memory[CLOSED0 + block] == RUN_UNSETTLED)
		return 1;
	if (s->memory[OPEN0 + block] == RUN_UNSETTLED)
		return 1;

	/* Both tables show the block settled or absent. */
	return 0;
}

/* Reads a block through the cache, filling a missing line from disk. */
static uint8_t
read_line(
	struct state *s,
	unsigned block)
{
	if (s->memory[CACHE0 + block] == LINE_NONE) {
		if (s->memory[DISK0 + block] == DISK_STALE)
			s->memory[CACHE0 + block] = LINE_STALE;
		else
			s->memory[CACHE0 + block] = LINE_ZERO;
	}

	/* Returns what the cache line holds. */
	return s->memory[CACHE0 + block];
}

/* Advances the reading thread by one step. */
static void
reader(
	const struct state *s,
	int32_t index)
{
	struct state n;
	unsigned blocks;
	unsigned p;
	int unwritten;

	n = *s;
	blocks = s->a_pc == 5 ? 2U : 1U;

	/* Dispatches on the reader's program counter. */
	switch (s->r_pc) {
	case 0:
		if (s->file_lock != FREE)
			return;
		n.file_lock = READER;
		n.r_pc = 2;
		reach(&n, index, "read: takes file lock");
		return;
	case 2:
		for (p = 0; p < blocks; p++) {
			n = *s;
			n.r_block = (uint8_t)p;
			n.r_pc = 3;
			reach(&n, index, p == 0 ? "read: chooses first block" : "read: chooses second block");
		}
		return;
	case 3:
		if (variant == COUNTS) {
			n.r_value = s->memory[CLOSED_COUNT];
			n.r_pc = 9;
			reach(&n, index, "read: loads closed count");
			return;
		}
		if (variant == RELAXED_ACQUIRE && weak) {
			n.r_value = read_line(&n, s->r_block);
			n.r_pc = 8;
			reach(&n, index, "read: loads block ahead of ordered_pages");
			n = *s;
		}
		n.r_pc = s->memory[ORDERED_PAGES] == 0 ? 5 : 4;
		reach(&n, index, "read: loads ordered_pages");
		return;
	case 9:
		n.r_pc = s->r_value == 0 && s->memory[OPEN_COUNT] == 0 ? 5 : 4;
		n.r_value = 0;
		reach(&n, index, "read: loads running count");
		return;
	case 8:
		if (s->memory[ORDERED_PAGES] == 0) {
			if (s->r_value == LINE_STALE) {
				violation(index, "read: ordered_pages is zero; early load returned");
				return;
			}
			n.r_pc = 6;
		} else {
			n.r_pc = 4;
		}
		n.r_value = 0;
		reach(&n, index, "read: checks ordered_pages after early load");
		return;
	case 4:
		if (s->lock != FREE)
			return;
		n.r_pc = in_tables(s, s->r_block) ? 6 : 5;
		reach(&n, index, n.r_pc == 6 ? "read: tables say unwritten, zeroes" : "read: tables say written");
		return;
	case 5:
		if (read_line(&n, s->r_block) == LINE_STALE) {
			violation(index, "read: reads block");
			return;
		}
		n.r_pc = 6;
		reach(&n, index, "read: reads block");
		return;
	case 6:
		n.r_pc = 7;
		reach(&n, index, "read: asks for nothing ahead");
		if (s->lock != FREE)
			return;
		for (p = 0; p < blocks; p++) {
			unwritten = s->memory[ORDERED_PAGES] != 0 && in_tables(s, p);
			if (unwritten && variant != NO_AHEAD_CHECK)
				continue;
			n = *s;
			n.r_pc = 7;
			n.queued = (uint8_t)(s->queued | (1U << p));
			reach(&n, index, p == 0 ? "read: asks ahead for first block" : "read: asks ahead for second block");
		}
		return;
	case 7:
		n.file_lock = FREE;
		n.r_reads = (uint8_t)(s->r_reads + 1U);
		n.r_pc = n.r_reads < 2 ? 0 : 20;
		n.r_block = 0;
		reach(&n, index, "read: unlocks");
		return;
	default:
		return;
	}
}

/* Advances the read-ahead worker, filling a queued block into the cache. */
static void
ahead(
	const struct state *s,
	int32_t index)
{
	struct state n;
	unsigned p;

	/* Processes any queued read-ahead block. */
	for (p = 0; p < 2U; p++) {
		if ((s->queued & (1U << p)) == 0)
			continue;
		n = *s;
		(void)read_line(&n, p);
		n.queued = (uint8_t)(s->queued & ~(1U << p));
		reach(&n, index, p == 0 ? "read-ahead reads first block" : "read-ahead reads second block");
	}
}

/* Explores one variant under one memory order, with or without settling. */
static int
explore(
	enum variant which,
	int held,
	int settled)
{
	struct state s;
	uint32_t head;
	unsigned lines;

	variant = which;
	weak = held;
	settling = settled;
	violated = 0;
	node_count = 0;
	memset(hash_table, 0, HASH_SIZE * sizeof(*hash_table));

	/* Starts with block 0 unsettled in the running transaction and optional stale cache lines. */
	for (lines = 0; lines < 4U; lines++) {
		memset(&s, 0, sizeof(s));
		s.memory[DISK0] = DISK_STALE;
		s.memory[DISK1] = DISK_STALE;
		s.memory[CACHE0] = (lines & 1U) != 0 ? LINE_STALE : LINE_NONE;
		s.memory[CACHE1] = (lines & 2U) != 0 ? LINE_STALE : LINE_NONE;
		s.memory[OPEN0] = RUN_UNSETTLED;
		s.memory[OPEN_COUNT] = 1;
		s.memory[ORDERED_PAGES] = 1;
		reach(&s, -1, "start");
	}

	/* Explores all reachable interleavings until exhausted or violated. */
	for (head = 0; head < node_count && !violated; head++) {
		s = nodes[head].state;
		committer(&s, (int32_t)head);
		allocator(&s, (int32_t)head);
		reader(&s, (int32_t)head);
		ahead(&s, (int32_t)head);
		drain(&s, (int32_t)head, 1);
		drain(&s, (int32_t)head, 0);
	}

	printf("%-40s %-10s %-10s %8u states, %s\n",
	       variant_name[which],
	       held ? "held" : "in order",
	       settled ? "settling" : "",
	       node_count,
	       violated ? "violated" : "no violation");

	/* Reports whether any violation was found. */
	return violated;
}
