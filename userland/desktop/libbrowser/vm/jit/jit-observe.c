/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the tests and the tools see of the just-in-time compilers: the files
 * of the machine code placed (BROWSER_JIT_DUMP) and the exits to the step by
 * instruction (BROWSER_JIT_STEP_HIST).
 *
 * Nothing here runs unless its name is in the environment.  It makes no
 * cell, reads the unit's cells only while the unit is compiled, and stops
 * without a word when a file or memory is not to be had: what it observes
 * goes on as if it were not observed.
 */

#include "vm/jit/baseline.h"
#include "vm/bytecode.h"
#include "vm/internal.h"
#include "base/os-system.h"
#include "userland/desktop/portable.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room of a file's path: the directory's and a name's. */
#define JIT_OBSERVE_PATH_MAX	(VM_JIT_DUMP_MAX + 64U)

/* The room of a function's name in the files; a longer one is cut. */
#define JIT_OBSERVE_NAME_MAX	128U

/* The number of the next code dumped, the process's (every heap's codes are in one directory). */
static uint32_t jit_observe_next;

static int jit_observe_bytes(const char *directory, unsigned long process, uint32_t number, const struct vm_jit_baseline *baseline);
static int jit_observe_text(const char *directory, unsigned long process, uint32_t number, const struct vm_code *code, const struct vm_jit_baseline *baseline, const char *name);
static int jit_observe_map(const char *directory, unsigned long process, const struct vm_jit_baseline *baseline, const char *name);
static void jit_observe_name(const struct vm_code *code, char *name);

/*
 * Writes a unit's machine code, just placed, to the heap's dump directory:
 * the bytes, where each instruction's begin, and a line of the process's map
 * for perf.  The heap dumps nothing more after a failure.
 */
void
vm_jit_observe_placed(
	struct vm_heap *heap,
	const struct vm_code *code,
	const struct vm_jit_baseline *baseline)
{
	char name[JIT_OBSERVE_NAME_MAX];
	char *directory;
	unsigned long process;
	uint32_t number;
	int error;

	/* No directory to dump into. */
	directory = heap->jit.config.dump;
	if (directory[0] == '\0')
		return;

	/* The code's name in the files. */
	process = wb_os_process_id();
	number = portable_atomic_fetch_add(&jit_observe_next, 1U, PORTABLE_RELAXED);
	jit_observe_name(code, name);

	/* The files, one after the other. */
	error = jit_observe_bytes(directory, process, number, baseline);
	if (error == 0)
		error = jit_observe_text(directory, process, number, code, baseline, name);
	if (error == 0)
		error = jit_observe_map(directory, process, baseline, name);

	/* A directory that does not take them is not tried again. */
	if (error != 0)
		directory[0] = '\0';
}

/*
 * Counts an exit to the step at an instruction.  Called only while
 * config.step_hist is set, which goes when there is no memory for the
 * counts.
 */
void
vm_jit_observe_step(
	struct vm_heap *heap,
	uint32_t opcode)
{
	/* The counts are made at the first exit. */
	if (heap->jit.step_hist == NULL) {
		heap->jit.step_hist = calloc((size_t)VM_OPCODE_COUNT, sizeof(*heap->jit.step_hist));
		if (heap->jit.step_hist == NULL) {
			heap->jit.config.step_hist = 0;
			return;
		}
	}

	/* One more (the compiler took the unit, so its words are instructions). */
	if (opcode < (uint32_t)VM_OPCODE_COUNT)
		heap->jit.step_hist[opcode]++;
}

/* Writes the exits to the step a heap counted to standard error, a line for each instruction that had one, and frees them. */
void
vm_jit_observe_release(
	struct vm_heap *heap)
{
	uint32_t opcode;

	/* Nothing was counted. */
	if (heap->jit.step_hist == NULL)
		return;

	/* The instructions, in the order of their numbers. */
	for (opcode = 0; opcode < (uint32_t)VM_OPCODE_COUNT; opcode++) {
		if (heap->jit.step_hist[opcode] == 0U)
			continue;
		fprintf(stderr, "jit-step %s %" PRIu64 "\n", vm_opcodes[opcode].name, heap->jit.step_hist[opcode]);
	}

	/* The counts go. */
	free(heap->jit.step_hist);
	heap->jit.step_hist = NULL;
}

/* Writes the machine code's bytes to a file of its own: 0, or -1. */
static int
jit_observe_bytes(
	const char *directory,
	unsigned long process,
	uint32_t number,
	const struct vm_jit_baseline *baseline)
{
	char path[JIT_OBSERVE_PATH_MAX];
	FILE *file;
	size_t written;
	int error;

	/* The file. */
	snprintf(path, sizeof(path), "%s/jit-%lu-%" PRIu32 ".bin", directory, process, number);
	file = fopen(path, "wb");
	if (file == NULL)
		return -1;

	/* The bytes, as they are in the region. */
	written = fwrite(baseline->code, 1U, baseline->size, file);
	error = fclose(file);
	if (written != baseline->size || error != 0)
		return -1;

	/* Succeeded: the bytes are in the file. */
	return 0;
}

/* Writes where the machine code of each instruction begins to a file beside the bytes': 0, or -1. */
static int
jit_observe_text(
	const char *directory,
	unsigned long process,
	uint32_t number,
	const struct vm_code *code,
	const struct vm_jit_baseline *baseline,
	const char *name)
{
	char path[JIT_OBSERVE_PATH_MAX];
	const char *mark;
	FILE *file;
	uint32_t entry;
	uint32_t pc;
	int failed;
	int error;

	/* The file. */
	snprintf(path, sizeof(path), "%s/jit-%lu-%" PRIu32 ".txt", directory, process, number);
	file = fopen(path, "w");
	if (file == NULL)
		return -1;

	/* The unit, and the names of the columns. */
	fprintf(file, "# js:%s\n", name);
	fprintf(file, "# address %" PRIxPTR " bytes %zu words %" PRIu32 "\n", (uintptr_t)baseline->code, baseline->size, baseline->word_count);
	fprintf(file, "# pc opcode offset\n");

	/* A line for each instruction (the map has an entry at an instruction's head only), marked when the code leaves it to the step. */
	for (pc = 0; pc < baseline->word_count; pc++) {
		entry = baseline->pcmap[pc];
		if (entry == 0U)
			continue;
		mark = "";
		if ((entry & VM_JIT_PC_STEP) != 0U)
			mark = " step";
		fprintf(file, "%" PRIu32 " %s %" PRIu32 "%s\n", pc, vm_opcodes[code->words[pc]].name, entry >> VM_JIT_PC_SHIFT, mark);
	}

	/* What was written is on its way. */
	failed = ferror(file);
	error = fclose(file);
	if (failed != 0 || error != 0)
		return -1;

	/* Succeeded: the lines are in the file. */
	return 0;
}

/* Adds the machine code's line to the process's map, in the form perf reads: 0, or -1. */
static int
jit_observe_map(
	const char *directory,
	unsigned long process,
	const struct vm_jit_baseline *baseline,
	const char *name)
{
	char path[JIT_OBSERVE_PATH_MAX];
	FILE *file;
	int failed;
	int error;

	/* The file, added to by every heap (a line at a time, so that lines do not mix). */
	snprintf(path, sizeof(path), "%s/perf-%lu.map", directory, process);
	file = fopen(path, "a");
	if (file == NULL)
		return -1;

	/* The address and the size without a prefix, then the name. */
	fprintf(file, "%" PRIxPTR " %zx js:%s\n", (uintptr_t)baseline->code, baseline->size, name);
	failed = ferror(file);
	error = fclose(file);
	if (failed != 0 || error != 0)
		return -1;

	/* Succeeded: the line is in the file. */
	return 0;
}

/* Gives a unit's name in ASCII, cut to JIT_OBSERVE_NAME_MAX: a character that is not printable ASCII is a question mark. */
static void
jit_observe_name(
	const struct vm_code *code,
	char *name)
{
	uint16_t unit;
	size_t length;
	size_t index;

	/* A unit without a name (a script's, or an anonymous function's). */
	if (code->name == NULL || code->name->length == 0U) {
		snprintf(name, JIT_OBSERVE_NAME_MAX, "(anonymous)");
		return;
	}

	/* As much of the name as there is room for. */
	length = code->name->length;
	if (length > JIT_OBSERVE_NAME_MAX - 1U)
		length = JIT_OBSERVE_NAME_MAX - 1U;

	/* Its characters. */
	for (index = 0; index < length; index++) {
		unit = vm_string_at(code->name, index);
		if (unit < 0x20U || unit > 0x7eU)
			unit = '?';
		name[index] = (char)unit;
	}
	name[length] = '\0';
}
