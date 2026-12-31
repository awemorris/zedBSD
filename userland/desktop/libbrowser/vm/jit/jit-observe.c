/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the tests and the tools see of the just-in-time compilers: the files
 * of the machine code placed (BROWSER_JIT_DUMP), and by instruction the exits
 * to the step and the runs of the instructions' own functions within the
 * machine code (BROWSER_JIT_STEP_HIST).
 *
 * Nothing here runs unless its name is in the environment.  It makes no
 * cell, reads the unit's cells only while the unit is compiled, and stops
 * without a word when a file or memory is not to be had: what it observes
 * goes on as if it were not observed.
 *
 * The process dumps into one directory, the first heap's.  In it are
 *
 *   jit-PID/N.bin, jit-PID/N.txt   the N-th code's bytes, and its
 *                                  instructions' offsets
 *   perf-PID.map                   a line for each code, in perf's form
 *
 * The directory jit-PID and the map are new, or nothing is dumped: a
 * directory that others may write, such as /tmp, where perf looks for the
 * map, holds nothing the files could be led astray by.  A dump ends for the
 * whole process at its first failure and after JIT_OBSERVE_CODES_MAX codes.
 */

#include "vm/jit/baseline.h"
#include "vm/jit/opt.h"
#include "vm/bytecode.h"
#include "vm/internal.h"
#include "vm/raw.h"
#include "base/base.h"
#include "base/os-file.h"
#include "base/os-system.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room of a file's path: the directory's and a name's. */
#define JIT_OBSERVE_PATH_MAX	(VM_JIT_DUMP_MAX + 64U)

/* The most codes a process dumps, two files each: a long run's compiles after flushes would go on for ever. */
#define JIT_OBSERVE_CODES_MAX	16384U

/* What the process's dump is at. */
#define JIT_OBSERVE_NEW		0U	/* no heap dumped yet */
#define JIT_OBSERVE_OPEN	1U	/* the directory and the map are there */
#define JIT_OBSERVE_ENDED	2U	/* nothing more is dumped */

/*
 * The process's dump.  Every field is read and written with
 * jit_observe_lock held.  The map stays open until the dump ends, or the
 * process.
 */
struct jit_observe_dump {
	uint32_t state;				/* JIT_OBSERVE_NEW, _OPEN, _ENDED */
	uint32_t next;				/* the next code's number: the codes dumped */
	FILE *map;
	char asked[VM_JIT_DUMP_MAX];		/* the first heap's directory */
	char codes[VM_JIT_DUMP_MAX + 32U];	/* the codes' directory in it */
};

static struct wb_static_mutex jit_observe_lock = WB_STATIC_MUTEX_INIT;
static struct jit_observe_dump jit_observe_dump;

static int jit_observe_begin(const char *directory);
static void jit_observe_end(void);
static void jit_observe_dump_code(struct vm_heap *heap, const struct vm_code *code, const struct vm_jit_baseline *baseline, const char *name);
static int jit_observe_code(const char *directory, const struct vm_code *code, const struct vm_jit_baseline *baseline, const char *name);
static size_t jit_observe_size(const struct vm_jit_baseline *baseline);
static int jit_observe_bytes(uint32_t number, const struct vm_jit_baseline *baseline);
static int jit_observe_text(uint32_t number, const struct vm_code *code, const struct vm_jit_baseline *baseline, const char *name);
static int jit_observe_map(const struct vm_jit_baseline *baseline, const char *name);
static void jit_observe_count(struct vm_heap *heap, uint64_t **hist, uint32_t opcode);
static void jit_observe_write(const struct vm_heap *heap, const char *what, uint64_t **hist);

/*
 * Writes a unit's machine code, just placed, to the process's dump, which
 * the first heap that has a directory begins: the bytes, where each
 * instruction's begin, and a line of the map for perf.  The heap dumps
 * nothing more after a failure.
 */
void
vm_jit_observe_placed(
	struct vm_heap *heap,
	const struct vm_code *code,
	const struct vm_jit_baseline *baseline)
{
	char name[VM_JIT_OBSERVE_NAME_MAX];

	vm_jit_observe_name(code, name);
	jit_observe_dump_code(heap, code, baseline, name);
}

/*
 * Writes a version's code when a dump is asked for, as a unit's baseline code
 * is, with no lines of its instructions and its instruction's offset after
 * its name.
 */
void
vm_jit_observe_opt_placed(
	struct vm_heap *heap,
	const struct vm_code *code,
	const struct vm_jit_opt *version)
{
	struct vm_jit_baseline view;
	char unit[VM_JIT_OBSERVE_NAME_MAX];
	char name[VM_JIT_OBSERVE_NAME_MAX + 24U];

	memset(&view, 0, sizeof(view));
	view.code = version->code;
	view.size = version->size;
	view.unwind = version->unwind;
	vm_jit_observe_name(code, unit);
	(void)snprintf(name, sizeof(name), "%s#opt@%" PRIu32, unit, version->pc);
	jit_observe_dump_code(heap, code, &view, name);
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
	/* One more exit. */
	jit_observe_count(heap, &heap->jit.step_hist, opcode);
}

/*
 * Counts an instruction whose own function the machine code calls: what code
 * compiled with config.step_hist set calls before it, with run->pc at the
 * instruction.
 */
void VM_JIT_ABI
vm_jit_observe_inside(
	struct interpreter *run)
{
	struct vm_heap *heap;

	/* One more run within the code, unless the counts were given up. */
	heap = run->realm->heap;
	if (heap->jit.config.step_hist != 0U)
		jit_observe_count(heap, &heap->jit.inside_hist, run->code->words[run->pc]);
}

/*
 * Writes the counts a heap made to standard error, a line for each
 * instruction that had one, and frees them: the exits to the step, then the
 * runs within the machine code of the instructions' own functions.
 */
void
vm_jit_observe_release(
	struct vm_heap *heap)
{
	/* The exits, then the runs within. */
	jit_observe_write(heap, "jit-step", &heap->jit.step_hist);
	jit_observe_write(heap, "jit-inside", &heap->jit.inside_hist);
}

/*
 * Gives a unit's name in ASCII in name, which has VM_JIT_OBSERVE_NAME_MAX
 * bytes: a longer one is cut, and a character that is not printable ASCII is
 * a question mark.
 */
void
vm_jit_observe_name(
	const struct vm_code *code,
	char *name)
{
	uint16_t unit;
	size_t length;
	size_t index;

	/* A function of WebAssembly's without a name is named by its number. */
	if ((code->flags & VM_CODE_WASM) != 0U &&
	    (code->name == NULL || code->name->length == 0U)) {
		snprintf(name, VM_JIT_OBSERVE_NAME_MAX, "wasm[%" PRIu32 "]", code->lazy_state);
		return;
	}

	/* A unit without a name (a script's, or an anonymous function's). */
	if (code->name == NULL || code->name->length == 0U) {
		snprintf(name, VM_JIT_OBSERVE_NAME_MAX, "(anonymous)");
		return;
	}

	/* As much of the name as there is room for. */
	length = code->name->length;
	if (length > VM_JIT_OBSERVE_NAME_MAX - 1U)
		length = VM_JIT_OBSERVE_NAME_MAX - 1U;

	/* Its characters. */
	for (index = 0; index < length; index++) {
		unit = vm_string_at(code->name, index);
		if (unit < 0x20U || unit > 0x7eU)
			unit = '?';
		name[index] = (char)unit;
	}
	name[length] = '\0';
}

/*
 * Begins the process's dump in a directory: makes the codes' directory and
 * the map, neither of which may be there already.  Returns 0, or -1 with the
 * dump ended.
 */
static int
jit_observe_begin(
	const char *directory)
{
	char path[JIT_OBSERVE_PATH_MAX];
	struct jit_observe_dump *dump;
	unsigned long process;
	int error;

	/* Ended until both are there. */
	dump = &jit_observe_dump;
	dump->state = JIT_OBSERVE_ENDED;
	snprintf(dump->asked, sizeof(dump->asked), "%s", directory);

	/* The codes' directory, whose files need no such care then. */
	process = wb_os_process_id();
	snprintf(dump->codes, sizeof(dump->codes), "%s/jit-%lu", directory, process);
	error = wb_os_make_private_directory(dump->codes);
	if (error != 0)
		return -1;

	/* The map: perf looks for it by this name in /tmp, not in a directory below it. */
	snprintf(path, sizeof(path), "%s/perf-%lu.map", directory, process);
	error = wb_os_file_create(path, &dump->map);
	if (error != 0)
		return -1;

	/* The codes may come. */
	dump->state = JIT_OBSERVE_OPEN;
	return 0;
}

/* Ends the process's dump: the files written stay. */
static void
jit_observe_end(void)
{
	/* The map is complete. */
	(void)fclose(jit_observe_dump.map);
	jit_observe_dump.map = NULL;
	jit_observe_dump.state = JIT_OBSERVE_ENDED;
}

/* Writes one code to the dump of a heap that asks for one, one heap's at a time. */
static void
jit_observe_dump_code(
	struct vm_heap *heap,
	const struct vm_code *code,
	const struct vm_jit_baseline *baseline,
	const char *name)
{
	char *directory;
	int error;

	/* No directory to dump into. */
	directory = heap->jit.config.dump;
	if (directory[0] == '\0')
		return;

	/* The files. */
	error = wb_static_mutex_lock(&jit_observe_lock);
	if (error == 0) {
		error = jit_observe_code(directory, code, baseline, name);
		wb_static_mutex_unlock(&jit_observe_lock);
	}

	/* A dump that ended is not looked at again. */
	if (error != 0)
		directory[0] = '\0';
}

/* Writes one code to the process's dump, begun in directory if it is not yet: 0, or -1 when the heap's dump is over. */
static int
jit_observe_code(
	const char *directory,
	const struct vm_code *code,
	const struct vm_jit_baseline *baseline,
	const char *name)
{
	struct jit_observe_dump *dump;
	uint32_t number;
	int error;

	/* The first code of the process. */
	dump = &jit_observe_dump;
	if (dump->state == JIT_OBSERVE_NEW) {
		error = jit_observe_begin(directory);
		if (error != 0)
			return -1;
	}

	/* A dump that ended, or one in another directory than this heap's. */
	if (dump->state != JIT_OBSERVE_OPEN || strcmp(dump->asked, directory) != 0)
		return -1;

	/* Enough. */
	if (dump->next == JIT_OBSERVE_CODES_MAX) {
		jit_observe_end();
		return -1;
	}

	/* The files, one after the other. */
	number = dump->next;
	dump->next++;
	error = jit_observe_bytes(number, baseline);
	if (error == 0)
		error = jit_observe_text(number, code, baseline, name);
	if (error == 0)
		error = jit_observe_map(baseline, name);

	/* A directory that does not take them is not tried again. */
	if (error != 0) {
		jit_observe_end();
		return -1;
	}

	/* Succeeded: the code is in the files. */
	return 0;
}

/* Gives the bytes of a unit's machine code, without the unwind data after it. */
static size_t
jit_observe_size(
	const struct vm_jit_baseline *baseline)
{
	/* The data begin where the code ends. */
	if (baseline->unwind != 0U)
		return baseline->unwind;

	/* All of it is code. */
	return baseline->size;
}

/* Writes the machine code's bytes to a file of its own: 0, or -1. */
static int
jit_observe_bytes(
	uint32_t number,
	const struct vm_jit_baseline *baseline)
{
	char path[JIT_OBSERVE_PATH_MAX];
	FILE *file;
	size_t written;
	size_t size;
	int error;

	/* The file. */
	snprintf(path, sizeof(path), "%s/%" PRIu32 ".bin", jit_observe_dump.codes, number);
	error = wb_os_file_create(path, &file);
	if (error != 0)
		return -1;

	/* The bytes, as they are in the region. */
	size = jit_observe_size(baseline);
	written = fwrite(baseline->code, 1U, size, file);
	error = fclose(file);
	if (written != size || error != 0)
		return -1;

	/* Succeeded: the bytes are in the file. */
	return 0;
}

/* Writes where the machine code of each instruction begins to a file beside the bytes': 0, or -1. */
static int
jit_observe_text(
	uint32_t number,
	const struct vm_code *code,
	const struct vm_jit_baseline *baseline,
	const char *name)
{
	char path[JIT_OBSERVE_PATH_MAX];
	const char *operation;
	const char *mark;
	FILE *file;
	size_t size;
	uint32_t entry;
	uint32_t pc;
	int failed;
	int error;

	/* The file. */
	snprintf(path, sizeof(path), "%s/%" PRIu32 ".txt", jit_observe_dump.codes, number);
	error = wb_os_file_create(path, &file);
	if (error != 0)
		return -1;

	/* The unit, and the names of the columns. */
	size = jit_observe_size(baseline);
	fprintf(file, "# js:%s\n", name);
	fprintf(file, "# address %" PRIxPTR " bytes %zu words %" PRIu32 "\n", (uintptr_t)baseline->code, size, baseline->word_count);
	fprintf(file, "# pc opcode offset\n");

	/* A line for each instruction (the map has an entry at an instruction's head only), marked when the code leaves it to the step. */
	for (pc = 0; pc < baseline->word_count; pc++) {
		entry = baseline->pcmap[pc];
		if (entry == 0U)
			continue;
		mark = "";
		if ((entry & VM_JIT_PC_STEP) != 0U)
			mark = " step";
		/* The instruction's name, from the table of the kind of unit it is. */
		if ((code->flags & VM_CODE_WASM) != 0U)
			operation = vm_raw_ops[code->words[pc] & 0xFFFFU].name;
		else
			operation = vm_opcodes[code->words[pc]].name;
		fprintf(file, "%" PRIu32 " %s %" PRIu32 "%s\n", pc, operation, entry >> VM_JIT_PC_SHIFT, mark);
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
	const struct vm_jit_baseline *baseline,
	const char *name)
{
	FILE *map;
	size_t size;
	int failed;
	int error;

	/* The address and the size without a prefix, then the name; out at once, for the process may end by a signal. */
	map = jit_observe_dump.map;
	size = jit_observe_size(baseline);
	fprintf(map, "%" PRIxPTR " %zx js:%s\n", (uintptr_t)baseline->code, size, name);
	error = fflush(map);
	failed = ferror(map);
	if (failed != 0 || error != 0)
		return -1;

	/* Succeeded: the line is in the file. */
	return 0;
}

/*
 * Counts an instruction in one of a heap's histograms, made at its first
 * count.  Without memory for it the counting ends (config.step_hist).
 */
static void
jit_observe_count(
	struct vm_heap *heap,
	uint64_t **hist,
	uint32_t opcode)
{
	/* The counts are made at the first one. */
	if (*hist == NULL) {
		*hist = calloc((size_t)VM_OPCODE_COUNT, sizeof(**hist));
		if (*hist == NULL) {
			heap->jit.config.step_hist = 0;
			return;
		}
	}

	/* One more (the compiler took the unit, so its words are instructions). */
	if (opcode < (uint32_t)VM_OPCODE_COUNT)
		(*hist)[opcode]++;
}

/*
 * Writes one histogram's lines, in the order of the instructions' numbers,
 * and frees it.  A line begins with what is counted and the heap's number,
 * for a page's workers have heaps of their own.
 */
static void
jit_observe_write(
	const struct vm_heap *heap,
	const char *what,
	uint64_t **hist)
{
	uint32_t opcode;

	/* Nothing was counted. */
	if (*hist == NULL)
		return;

	/* The instructions that have a count. */
	for (opcode = 0; opcode < (uint32_t)VM_OPCODE_COUNT; opcode++) {
		if ((*hist)[opcode] == 0U)
			continue;
		fprintf(stderr, "%s %" PRIu32 " %s %" PRIu64 "\n", what, heap->jit.number, vm_opcodes[opcode].name, (*hist)[opcode]);
	}

	/* The counts go. */
	free(*hist);
	*hist = NULL;
}
