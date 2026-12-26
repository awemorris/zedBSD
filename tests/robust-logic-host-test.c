/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the walk over a thread's robust mutex list
 * (src/kern/proc/robust-logic.c).  The list lives in a fake memory of 64 KiB;
 * reads and writes can be made to fail at chosen addresses, and the wakes
 * are recorded.  Each expected value below follows from the rules of the
 * walk, not from a run of it.
 *
 * cc -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
 *    -Iinclude tests/robust-logic-host-test.c src/kern/proc/robust-logic.c \
 *    -o <out> && <out>
 */

#include <kern/robust-logic.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The fake address space: MEMORY_SIZE bytes starting at MEMORY_BASE. */
#define MEMORY_BASE	0x10000ULL
#define MEMORY_SIZE	0x10000U

/* One entry is a lock word followed by its link; the offset leads from link to word. */
#define ENTRY_SIZE	12U
#define LOCK_OFFSET	(-4)
#define WAKE_MAX	4096U
#define FAIL_MAX	4

/*
 * The fake memory and what the walk did to it.
 *
 * The failing addresses make a read or a write return an error, one list
 * for each kind of access.
 */
struct fake {
	uint8_t memory[MEMORY_SIZE];
	uint64_t fail_head;
	uint64_t fail_link[FAIL_MAX];
	uint64_t fail_word[FAIL_MAX];
	unsigned read_head_count;
	unsigned read_link_count;
	unsigned write_count;
	unsigned wake_count;
	uint64_t woken[WAKE_MAX];
	unsigned woken_all[WAKE_MAX];
};

/* How many checks ran and how many of them failed. */
static unsigned checks;
static unsigned failures;

/* The one fake memory, which is large, so it does not live on a stack. */
static struct fake fake;

/* Forward declarations. */
static void check_u64(const char *name, uint64_t actual, uint64_t expected);
static void reset(void);
static void put32(uint64_t address, uint32_t value);
static void put64(uint64_t address, uint64_t value);
static uint32_t get32(uint64_t address);
static uint64_t entry_link(unsigned index);
static uint64_t entry_word(unsigned index);
static void build_list(unsigned count, const uint32_t *words, uint64_t head);
static int in_memory(uint64_t address, unsigned size);
static int listed(const uint64_t *list, uint64_t address);
static int fake_read_head(void *context, uint64_t address, struct kern_robust_head *head);
static int fake_read_link(void *context, uint64_t address, uint64_t *next);
static int fake_read_word(void *context, uint64_t address, uint32_t *word);
static int fake_write_word(void *context, uint64_t address, uint32_t word);
static void fake_wake(void *context, uint64_t address, unsigned wake_all);

/* The operations the walk is given. */
static const struct robust_walk_ops ops = {
	fake_read_head,
	fake_read_link,
	fake_read_word,
	fake_write_word,
	fake_wake
};

/* The head of every list lives at the start of the memory. */
#define HEAD_ADDRESS	MEMORY_BASE

/* Records one comparison. */
static void
check_u64(
	const char *name,
	uint64_t actual,
	uint64_t expected)
{
	checks++;
	if (actual != expected) {
		failures++;
		printf("FAIL %s: got 0x%llx, expected 0x%llx\n", name,
		    (unsigned long long)actual, (unsigned long long)expected);
	}
}

/* Clears the memory, the failures and the records. */
static void
reset(
	void)
{
	memset(&fake, 0, sizeof(fake));
}

/* Stores a 32-bit value into the fake memory. */
static void
put32(
	uint64_t address,
	uint32_t value)
{
	memcpy(&fake.memory[address - MEMORY_BASE], &value, sizeof(value));
}

/* Stores a 64-bit value into the fake memory. */
static void
put64(
	uint64_t address,
	uint64_t value)
{
	memcpy(&fake.memory[address - MEMORY_BASE], &value, sizeof(value));
}

/* Loads a 32-bit value from the fake memory. */
static uint32_t
get32(
	uint64_t address)
{
	uint32_t value;

	/* Copies the four bytes out. */
	memcpy(&value, &fake.memory[address - MEMORY_BASE], sizeof(value));

	/* Reports the value. */
	return value;
}

/* Gives the address of the link of entry number index; entries follow the head. */
static uint64_t
entry_link(
	unsigned index)
{
	return MEMORY_BASE + 0x100U + (uint64_t)index * ENTRY_SIZE + 4U;
}

/* Gives the address of the lock word of entry number index. */
static uint64_t
entry_word(
	unsigned index)
{
	return entry_link(index) - 4U;
}

/*
 * Builds a list of count entries holding the given lock words, in order,
 * and a head at the start of the memory that points at the first.
 */
static void
build_list(
	unsigned count,
	const uint32_t *words,
	uint64_t pending)
{
	unsigned index;
	uint64_t first;
	uint64_t next;

	/* Writes each entry: its word, and a link to the next entry or 0. */
	for (index = 0; index < count; index++) {
		put32(entry_word(index), words[index]);
		next = 0;
		if (index + 1 < count)
			next = entry_link(index + 1);

		/* Links the entry to its successor. */
		put64(entry_link(index), next);
	}

	/* Writes the head: first entry, lock offset and pending entry. */
	first = 0;
	if (count != 0)
		first = entry_link(0);

	/* Stores the first link. */
	put64(HEAD_ADDRESS, first);
	put64(HEAD_ADDRESS + 8U, (uint64_t)(int64_t)LOCK_OFFSET);
	put64(HEAD_ADDRESS + 16U, pending);
}

/* Tells whether a range lies in the fake memory. */
static int
in_memory(
	uint64_t address,
	unsigned size)
{
	/* A range below the memory is outside it. */
	if (address < MEMORY_BASE)
		return 0;

	/* A range that runs past the end is outside it. */
	if (address + size > MEMORY_BASE + MEMORY_SIZE)
		return 0;

	/* The range is inside. */
	return 1;
}

/* Tells whether an address is in a list of failing addresses. */
static int
listed(
	const uint64_t *list,
	uint64_t address)
{
	int index;

	/* Looks the address up in the list. */
	for (index = 0; index < FAIL_MAX; index++) {
		if (list[index] == address)
			return 1;
	}

	/* The address is not in the list. */
	return 0;
}

/* Reads the head, or fails when told to. */
static int
fake_read_head(
	void *context,
	uint64_t address,
	struct kern_robust_head *head)
{
	int inside;

	/* The fake keeps its state in a global, so the context is unused. */
	(void)context;

	/* Counts the read. */
	fake.read_head_count++;

	/* Fails when this is the address told to fail. */
	if (fake.fail_head != 0 && address == fake.fail_head)
		return 14;

	/* Fails outside the memory. */
	inside = in_memory(address, sizeof(*head));
	if (!inside)
		return 14;

	/* Copies the head. */
	memcpy(head, &fake.memory[address - MEMORY_BASE], sizeof(*head));

	/* Succeeded. */
	return 0;
}

/* Reads a link, or fails when told to. */
static int
fake_read_link(
	void *context,
	uint64_t address,
	uint64_t *next)
{
	int failing;
	int inside;

	/* The fake keeps its state in a global, so the context is unused. */
	(void)context;

	/* Counts the read. */
	fake.read_link_count++;

	/* Fails when this is an address told to fail. */
	failing = listed(fake.fail_link, address);
	if (failing)
		return 14;

	/* Fails outside the memory. */
	inside = in_memory(address, sizeof(*next));
	if (!inside)
		return 14;

	/* Copies the link. */
	memcpy(next, &fake.memory[address - MEMORY_BASE], sizeof(*next));

	/* Succeeded. */
	return 0;
}

/* Reads a lock word, or fails when told to. */
static int
fake_read_word(
	void *context,
	uint64_t address,
	uint32_t *word)
{
	int failing;
	int inside;

	/* The fake keeps its state in a global, so the context is unused. */
	(void)context;

	/* Fails when this is an address told to fail. */
	failing = listed(fake.fail_word, address);
	if (failing)
		return 14;

	/* Fails outside the memory. */
	inside = in_memory(address, sizeof(*word));
	if (!inside)
		return 14;

	/* Copies the word. */
	memcpy(word, &fake.memory[address - MEMORY_BASE], sizeof(*word));

	/* Succeeded. */
	return 0;
}

/* Writes a lock word, and counts the write. */
static int
fake_write_word(
	void *context,
	uint64_t address,
	uint32_t word)
{
	int inside;

	/* The fake keeps its state in a global, so the context is unused. */
	(void)context;

	/* Fails outside the memory. */
	inside = in_memory(address, sizeof(word));
	if (!inside)
		return 14;

	/* Counts the write, then stores the word. */
	fake.write_count++;
	memcpy(&fake.memory[address - MEMORY_BASE], &word, sizeof(word));

	/* Succeeded. */
	return 0;
}

/* Records a wake. */
static void
fake_wake(
	void *context,
	uint64_t address,
	unsigned wake_all)
{
	/* The fake keeps its state in a global, so the context is unused. */
	(void)context;

	/* Records the address and mode, as far as the record goes, and counts the wake. */
	if (fake.wake_count < WAKE_MAX) {
		fake.woken[fake.wake_count] = address;
		fake.woken_all[fake.wake_count] = wake_all;
	}

	/* Counts the wake. */
	fake.wake_count++;
}

int
main(
	void)
{
	static uint32_t many[KERN_ROBUST_LIST_MAX + 1U];
	uint32_t words[3];
	unsigned marked;
	unsigned count;
	unsigned index;
	uint32_t word;

	/* Case 1: the owner field is cleared and the owner-died flag set. */
	word = robust_logic_died_word(0x00000007U, 7U, &marked);
	check_u64("1 word", word, 0x80000000U);
	check_u64("1 marked", marked, 1);

	/* Case 2: the waiter flag stays. */
	word = robust_logic_died_word(0x40000007U, 7U, &marked);
	check_u64("2 word", word, 0xc0000000U);
	check_u64("2 marked", marked, 1);

	/* Case 3: another owner's word is left alone. */
	word = robust_logic_died_word(0x00000008U, 7U, &marked);
	check_u64("3 word", word, 0x00000008U);
	check_u64("3 marked", marked, 0);

	/* Case 4: the unrecoverable word is not changed. */
	word = robust_logic_died_word(0x3fffffffU, 0x3fffffffU, &marked);
	check_u64("4 word", word, 0x3fffffffU);
	check_u64("4 marked", marked, 0);

	/* Case 4b: thread ID 0 owns nothing, even an unowned word. */
	word = robust_logic_died_word(0x00000000U, 0U, &marked);
	check_u64("4b word", word, 0x00000000U);
	check_u64("4b marked", marked, 0);

	/* Case 5: the walk marks the words of thread 7 and no other. */
	reset();
	words[0] = 7U;
	words[1] = 8U;
	words[2] = 7U;
	build_list(3, words, 0);
	count = robust_logic_walk(&ops, NULL, HEAD_ADDRESS, 7U);
	check_u64("5 count", count, 2);
	check_u64("5 word0", get32(entry_word(0)), 0x80000000U);
	check_u64("5 word1", get32(entry_word(1)), 8U);
	check_u64("5 word2", get32(entry_word(2)), 0x80000000U);
	check_u64("5 wakes", fake.wake_count, 2);
	check_u64("5 wake0", fake.woken[0], entry_word(0));
	check_u64("5 wake1", fake.woken[1], entry_word(2));

	/* Case 6: a pending entry that the list does not hold is marked. */
	reset();
	words[0] = 7U;
	build_list(1, words, 0);
	put64(HEAD_ADDRESS, 0);
	put64(HEAD_ADDRESS + 16U, entry_link(0));
	count = robust_logic_walk(&ops, NULL, HEAD_ADDRESS, 7U);
	check_u64("6 count", count, 1);
	check_u64("6 word", get32(entry_word(0)), 0x80000000U);

	/* Case 7: an entry both pending and listed is marked once. */
	reset();
	words[0] = 7U;
	build_list(1, words, entry_link(0));
	count = robust_logic_walk(&ops, NULL, HEAD_ADDRESS, 7U);
	check_u64("7 count", count, 1);
	check_u64("7 wakes", fake.wake_count, 1);

	/* Case 8: a link that points at itself ends at the bound. */
	reset();
	words[0] = 7U;
	build_list(1, words, 0);
	put64(entry_link(0), entry_link(0));
	count = robust_logic_walk(&ops, NULL, HEAD_ADDRESS, 7U);
	check_u64("8 count", count, 1);
	check_u64("8 links read", fake.read_link_count, KERN_ROBUST_LIST_MAX);

	/* Case 9: a link that cannot be read ends the walk after its entry. */
	reset();
	words[0] = 7U;
	words[1] = 8U;
	words[2] = 7U;
	build_list(3, words, 0);
	fake.fail_link[0] = entry_link(1);
	count = robust_logic_walk(&ops, NULL, HEAD_ADDRESS, 7U);
	check_u64("9 count", count, 1);
	check_u64("9 word0", get32(entry_word(0)), 0x80000000U);
	check_u64("9 word2", get32(entry_word(2)), 7U);

	/* Case 10: a head that cannot be read ends the walk before any write. */
	reset();
	words[0] = 7U;
	build_list(1, words, 0);
	fake.fail_head = HEAD_ADDRESS;
	count = robust_logic_walk(&ops, NULL, HEAD_ADDRESS, 7U);
	check_u64("10 count", count, 0);
	check_u64("10 writes", fake.write_count, 0);
	check_u64("10 word", get32(entry_word(0)), 7U);

	/* Case 11: a list one entry past the bound is walked to the bound. */
	reset();
	for (index = 0; index < KERN_ROBUST_LIST_MAX + 1U; index++)
		many[index] = 7U;

	/* Builds the list and walks it. */
	build_list(KERN_ROBUST_LIST_MAX + 1U, many, 0);
	count = robust_logic_walk(&ops, NULL, HEAD_ADDRESS, 7U);
	check_u64("11 count", count, KERN_ROBUST_LIST_MAX);
	check_u64("11 last", get32(entry_word(KERN_ROBUST_LIST_MAX)), 7U);

	/* Case 12: a word that cannot be read is skipped, the list goes on. */
	reset();
	words[0] = 7U;
	words[1] = 7U;
	build_list(2, words, 0);
	fake.fail_word[0] = entry_word(0);
	count = robust_logic_walk(&ops, NULL, HEAD_ADDRESS, 7U);
	check_u64("12 count", count, 1);
	check_u64("12 word1", get32(entry_word(1)), 0x80000000U);

	/* Case 13: pending entry with word 0 wakes one waiter without rewriting the word. */
	reset();
	words[0] = 0U;
	build_list(1, words, 0);
	put64(HEAD_ADDRESS, 0);
	put64(HEAD_ADDRESS + 16U, entry_link(0));
	count = robust_logic_walk(&ops, NULL, HEAD_ADDRESS, 7U);
	check_u64("13 count", count, 0);
	check_u64("13 writes", fake.write_count, 0);
	check_u64("13 word", get32(entry_word(0)), 0U);
	check_u64("13 wakes", fake.wake_count, 1);
	check_u64("13 woken", fake.woken[0], entry_word(0));
	check_u64("13 wake_all", fake.woken_all[0], 0);

	/* Case 14: pending entry owned by another thread wakes one waiter without rewriting. */
	reset();
	words[0] = 8U | KERN_ROBUST_WAITERS;
	build_list(1, words, 0);
	put64(HEAD_ADDRESS, 0);
	put64(HEAD_ADDRESS + 16U, entry_link(0));
	count = robust_logic_walk(&ops, NULL, HEAD_ADDRESS, 7U);
	check_u64("14 count", count, 0);
	check_u64("14 writes", fake.write_count, 0);
	check_u64("14 word", get32(entry_word(0)), 8U | KERN_ROBUST_WAITERS);
	check_u64("14 wakes", fake.wake_count, 1);
	check_u64("14 woken", fake.woken[0], entry_word(0));
	check_u64("14 wake_all", fake.woken_all[0], 0);

	/* Case 15: pending entry marked NOTRECOVERABLE wakes all waiters without rewriting. */
	reset();
	words[0] = KERN_ROBUST_NOTRECOVERABLE;
	build_list(1, words, 0);
	put64(HEAD_ADDRESS, 0);
	put64(HEAD_ADDRESS + 16U, entry_link(0));
	count = robust_logic_walk(&ops, NULL, HEAD_ADDRESS, 7U);
	check_u64("15 count", count, 0);
	check_u64("15 writes", fake.write_count, 0);
	check_u64("15 word", get32(entry_word(0)), KERN_ROBUST_NOTRECOVERABLE);
	check_u64("15 wakes", fake.wake_count, 1);
	check_u64("15 woken", fake.woken[0], entry_word(0));
	check_u64("15 wake_all", fake.woken_all[0], 1);

	/* Case 16: woken waiter killed before taking the free word still wakes the next waiter. */
	reset();
	words[0] = 0U;
	build_list(1, words, 0);
	put64(HEAD_ADDRESS, 0);
	put64(HEAD_ADDRESS + 16U, entry_link(0));
	count = robust_logic_walk(&ops, NULL, HEAD_ADDRESS, 9U);
	check_u64("16 count", count, 0);
	check_u64("16 writes", fake.write_count, 0);
	check_u64("16 word", get32(entry_word(0)), 0U);
	check_u64("16 wakes", fake.wake_count, 1);
	check_u64("16 woken", fake.woken[0], entry_word(0));
	check_u64("16 wake_all", fake.woken_all[0], 0);

	/* Case 17: normal list entries not owned by tid do not wake anyone. */
	reset();
	words[0] = 0U;
	words[1] = 8U | KERN_ROBUST_WAITERS;
	words[2] = KERN_ROBUST_NOTRECOVERABLE;
	build_list(3, words, 0);
	count = robust_logic_walk(&ops, NULL, HEAD_ADDRESS, 7U);
	check_u64("17 count", count, 0);
	check_u64("17 writes", fake.write_count, 0);
	check_u64("17 wakes", fake.wake_count, 0);

	/* Reports the outcome on the last line. */
	if (failures != 0) {
		printf("robust-logic-host-test: FAIL %u/%u\n", failures, checks);
		return 1;
	}

	/* Every check held. */
	printf("robust-logic-host-test: PASS %u\n", checks);
	return 0;
}
