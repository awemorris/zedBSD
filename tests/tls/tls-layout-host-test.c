/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the static TLS placement in uapi/tls.h against the
 * offsets a linker really compiled into executables.
 *
 * Each line of the standard input describes one variable of one linked
 * executable: the processor, the PT_TLS segment's p_vaddr, p_align and
 * p_memsz, the variable's st_value and the offset from the thread pointer
 * that the linker put into the local-exec access (all in hexadecimal, the
 * offset signed).  The check places the thread's mapping with
 * kern_tls_static_distance() and kern_tls_static_layout() the way exec
 * and the C library do, finds where the variable then lies from the
 * processor's thread pointer and compares that with the linker's offset.
 * It also checks that the block keeps the segment's place modulo its
 * alignment and that the mapping holds the block and the control block
 * without overlap.  tls-layout-lld.py links the executables and writes
 * the lines.
 *
 * cc -std=c99 -Wall -Wextra -Werror -Iinclude \
 *    tests/tls/tls-layout-host-test.c -o <out>
 * python3 -I tests/tls/tls-layout-lld.py --llvm build/llvm/bin <out>
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <uapi/tls.h>

/* The page size the mapping is rounded to. */
#define TEST_PAGE_SIZE	4096U

/* How far past the PowerPC TLS block's start its thread pointer lies. */
#define TEST_POWERPC_TP_BIAS	0x7000U

/*
 * One processor's TLS convention.
 *
 * The placement variant and gap are the values uapi/tls.h selects when
 * it is compiled for that processor; pointer_offset is how far past the
 * control block the processor's thread pointer lies.
 */
struct test_processor {
	const char *name;
	int variant;
	size_t gap;
	uint64_t pointer_offset;
	int needs_aligned_address;
};

/* The processors the linker lines can name. */
static const struct test_processor test_processors[] = {
	{ "aarch64", KERN_TLS_VARIANT_I, 16, KERN_TLS_TCB_RESERVE, 0 },
	{ "riscv64", KERN_TLS_VARIANT_I, 0, KERN_TLS_TCB_RESERVE, 0 },
	{ "ppc64", KERN_TLS_VARIANT_I, 0, KERN_TLS_TCB_RESERVE + TEST_POWERPC_TP_BIAS, 1 },
	{ "x86_64", KERN_TLS_VARIANT_II, 0, 0, 0 },
};

/* How many lines were checked and how many of them failed. */
static unsigned test_lines;
static unsigned test_failures;

static const struct test_processor *find_processor(const char *name);
static void check_line(const char *line);
static void report(const char *line, const char *what);

/*
 * Runs every line of the standard input through the placement check.
 */
int
main(
	void)
{
	char line[512];
	char *read_line;

	/* Checks each line the linker script wrote. */
	for (;;) {
		read_line = fgets(line, sizeof(line), stdin);
		if (read_line == NULL)
			break;

		/* Skips a comment and an empty line. */
		if (line[0] == '#' || line[0] == '\n')
			continue;

		check_line(line);
	}

	/* An empty input proves nothing. */
	if (test_lines == 0) {
		printf("tls-layout-host-test: FAIL no input\n");
		return 1;
	}

	/* Reports the failures. */
	if (test_failures != 0) {
		printf("tls-layout-host-test: FAIL %u of %u\n", test_failures, test_lines);
		return 1;
	}

	/* Succeeded: every offset agrees with the linker's. */
	printf("tls-layout-host-test: PASS %u\n", test_lines);
	return 0;
}

/* Finds the convention of a processor named in a line. */
static const struct test_processor *
find_processor(
	const char *name)
{
	size_t i;
	int differs;

	/* Looks the name up in the table. */
	for (i = 0; i < sizeof(test_processors) / sizeof(test_processors[0]); i++) {
		differs = strcmp(test_processors[i].name, name);
		if (differs == 0)
			return &test_processors[i];
	}

	/* An unknown processor. */
	return NULL;
}

/* Checks the placement of one variable of one linked executable. */
static void
check_line(
	const char *line)
{
	const struct test_processor *processor;
	struct kern_tls_static_layout layout;
	char name[32];
	uint64_t address;
	uint64_t alignment;
	uint64_t memory_size;
	uint64_t symbol_value;
	int64_t linked_offset;
	int64_t placed_offset;
	uint64_t thread_pointer;
	size_t distance;
	int fields;

	test_lines++;

	/* Reads the line's fields. */
	fields = sscanf(line, "%31s %" SCNx64 " %" SCNx64 " %" SCNx64 " %" SCNx64 " %" SCNd64,
			name, &address, &alignment, &memory_size, &symbol_value, &linked_offset);
	if (fields != 6) {
		report(line, "unreadable line");
		return;
	}

	/* Finds the processor's convention. */
	processor = find_processor(name);
	if (processor == NULL) {
		report(line, "unknown processor");
		return;
	}

	/* Exec refuses a PowerPC segment placed off its alignment; nothing to place. */
	if (alignment == 0)
		alignment = 1;
	if (processor->needs_aligned_address && (address & (alignment - 1U)) != 0) {
		report(line, "segment off its alignment on a processor that needs it");
		return;
	}

	/* Places the mapping the way exec and the C library do. */
	distance = kern_tls_static_distance(address, memory_size, (size_t)alignment,
					    processor->gap, processor->variant);
	kern_tls_static_layout(distance, (size_t)memory_size, TEST_PAGE_SIZE,
			       processor->variant, &layout);

	/* The block keeps the segment's place modulo its alignment. */
	if (((uint64_t)layout.block_offset - address) & (alignment - 1U)) {
		report(line, "block off the segment's alignment");
		return;
	}

	/* The block lies inside the mapping, clear of the control block. */
	if (layout.block_offset + memory_size > layout.mapping_size) {
		report(line, "block past the mapping's end");
		return;
	}
	if (processor->variant == KERN_TLS_VARIANT_I &&
	    layout.block_offset < layout.control_offset + KERN_TLS_TCB_RESERVE + processor->gap) {
		report(line, "block inside the control block's reserve or the gap");
		return;
	}
	if (processor->variant == KERN_TLS_VARIANT_II &&
	    layout.block_offset + memory_size > layout.control_offset) {
		report(line, "block over the control block");
		return;
	}

	/* The thread pointer keeps every alignment the area may need. */
	thread_pointer = (uint64_t)layout.control_offset + processor->pointer_offset;
	if (processor->variant == KERN_TLS_VARIANT_I &&
	    ((thread_pointer - processor->pointer_offset + KERN_TLS_TCB_RESERVE) & (TEST_PAGE_SIZE - 1U)) != 0) {
		report(line, "area after the reserve off a page boundary");
		return;
	}

	/* Where the variable lies from the thread pointer. */
	placed_offset = (int64_t)(layout.block_offset + symbol_value) - (int64_t)thread_pointer;
	if (placed_offset != linked_offset) {
		report(line, "offset differs from the linker's");
		printf("    placed %" PRId64 " linked %" PRId64 " distance %zu block %zu\n",
		       placed_offset, linked_offset, distance, layout.block_offset);
		return;
	}
}

/* Reports one failed line. */
static void
report(
	const char *line,
	const char *what)
{
	test_failures++;
	printf("FAIL %s: %s", what, line);
}
