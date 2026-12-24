/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The two modes of BROWSER_JIT_IR_ONLY, which run the intermediate code over
 * the units that run and make no machine code.
 *
 * Mode 1 looks at a unit when its budget runs out, which goes out of reach
 * then: once, unless that runs out too.  It makes the unit's flow and the
 * graph of each entry, checks them when BROWSER_JIT_VERIFY_IR asks, counts
 * what they hold and throws them away.  A graph whose structure is wrong is
 * neither walked nor counted.  The first thing found wrong in a unit is
 * written on a line when it is found.
 *
 * Mode 2 keeps, for each loop's head, the set of the registers the liveness
 * takes for dead there, and at every pass of a head writes a mark into each
 * of them.  An instruction that still reads one changes what the program
 * does, which the tests see.
 *
 * Both are called where a unit's budget runs out.  They make no cell, so
 * they never collect, they raise nothing and they leave the run's pc as it
 * is; a failure stays inside and is counted.
 */

#include "vm/jit/ir.h"
#include "vm/jit/jit.h"
#include "vm/bytecode.h"
#include "vm/internal.h"
#include "vm/interpreter-run.h"
#include "base/base.h"
#include "base/os-file.h"
#include "base/os-system.h"
#include "base/os-time.h"
#include "base/thread.h"

#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The loops' heads whose graph is made of one unit; with more, they are taken evenly through the order. */
#define IR_MODE_LOOPS_MAX	8U

/* The most files of dumps a process writes. */
#define IR_MODE_DUMPS_MAX	16384U

/* The room of a dump's path: the directory's and a name's. */
#define IR_MODE_PATH_MAX	(VM_JIT_DUMP_MAX + 64U)

/* The value written into a dead register: an int32 a program is unlikely to hold. */
#define IR_MODE_POISON		0x5dead

/* The room of a number in the line of a violation. */
#define IR_MODE_NUMBER_MAX	12U

/* What mode 1 gathers while it looks at one unit. */
struct ir_mode_unit {
	struct vm_jit_heap *jit;
	const struct vm_code *code;
	struct vm_jit_flow flow;
	struct wb_buffer text;		/* the dump, while dumping */
	uint32_t *rows;			/* the registers alive before each instruction of a block, made when first counted */
	int dumping;
	int refused;			/* a limit refused one of its graphs: counted once */
	uint32_t violations;
	uint32_t rule;			/* the first violation */
	uint32_t entry;			/* the entry's offset of the first violation, NONE for the flow's */
	uint32_t block;
	uint32_t node;
	uint32_t pc;
};

/* The names of the rules in the order of enum vm_jit_ir_rule. */
static const char *const ir_mode_rules[] = {
	"ID", "EDGE", "BLOCK", "REPR", "DOMINATE", "STATE", "ORDER", "POINTER", "ARITY", "SHAPE", "FLOW",
	"BUILD", "PHI", "LIST", "LIVE", "ARG", "FRAME", "PATH", "CHECKS", "HELD"
};

_Static_assert(sizeof(ir_mode_rules) / sizeof(ir_mode_rules[0]) == VM_JIT_IR_RULE_COUNT,
	       "a name for each rule of the checks, in their order");

/*
 * The dumps written by the process: the number of the next file, read and
 * changed with ir_mode_lock held.  It only grows.
 */
static struct wb_static_mutex ir_mode_lock = WB_STATIC_MUTEX_INIT;
static uint32_t ir_mode_dumps;

static void ir_mode_build(struct vm_heap *heap, struct vm_code *code);
static void ir_mode_look(struct ir_mode_unit *unit);
static int ir_mode_flow(struct ir_mode_unit *unit);
static void ir_mode_graphs(struct ir_mode_unit *unit);
static void ir_mode_graph(struct ir_mode_unit *unit, uint32_t pc, uint32_t kind);
static int ir_mode_check(struct ir_mode_unit *unit, const struct vm_jit_ir *graph);
static void ir_mode_count(struct ir_mode_unit *unit, const struct vm_jit_ir *graph);
static void ir_mode_span(struct ir_mode_unit *unit, const struct vm_jit_ir *graph);
static uint32_t ir_mode_span_block(struct ir_mode_unit *unit, uint32_t block);
static uint32_t ir_mode_alive(const struct vm_code *code, const uint32_t *set);
static void ir_mode_failed(struct ir_mode_unit *unit, int status, uint32_t entry);
static void ir_mode_violated(struct ir_mode_unit *unit, const struct vm_jit_ir_report *report, uint32_t entry);
static void ir_mode_complain(const struct ir_mode_unit *unit);
static const char *ir_mode_number(uint32_t value, char *text);
static void ir_mode_dump_add(struct ir_mode_unit *unit, int error);
static void ir_mode_dump_write(struct ir_mode_unit *unit);
static void ir_mode_poison(struct vm_realm *realm, struct vm_code *code, unsigned why, uint32_t pc);
static void ir_mode_prepare(struct vm_heap *heap, struct vm_code *code);
static void ir_mode_keep(struct vm_heap *heap, struct vm_code *code, const struct vm_jit_flow *flow);
static void ir_mode_write(struct vm_realm *realm, const struct vm_code *code, const struct vm_jit_ir_dead *dead, uint32_t pc);

/*
 * Runs the mode of BROWSER_JIT_IR_ONLY for a unit whose budget ran out, at a
 * function's entry or a loop's head (why, with the loop hint's offset in pc).
 * The unit's next budget is set here.
 */
void
vm_jit_ir_hot(
	struct vm_realm *realm,
	struct vm_code *code,
	unsigned why,
	uint32_t pc)
{
	/* The mode that writes into the dead registers. */
	if (realm->heap->jit.config.ir_only == 2U) {
		ir_mode_poison(realm, code, why, pc);
		return;
	}

	/* The mode that builds and checks the intermediate code. */
	ir_mode_build(realm->heap, code);
}

/* Frees the dead registers' sets of a unit that dies (NULL for none). */
void
vm_jit_ir_dead_free(
	struct vm_jit_ir_dead *dead)
{
	free(dead);
}

/* Looks at a unit: its budget goes out of reach, and what was found is counted. */
static void
ir_mode_build(
	struct vm_heap *heap,
	struct vm_code *code)
{
	struct ir_mode_unit unit;
	uint64_t start_ns;
	uint64_t end_ns;

	/* One unit looked at; not again until its budget runs out. */
	heap->jit.counts.hot++;
	heap->jit.counts.dirty = 1;
	code->jit_budget = INT32_MAX;

	/* What is gathered about it. */
	memset(&unit, 0, sizeof(unit));
	unit.jit = &heap->jit;
	unit.code = code;
	if (heap->jit.config.dump[0] != '\0')
		unit.dumping = 1;
	wb_buffer_init(&unit.text);

	/* The look, timed when asked. */
	start_ns = 0;
	if (heap->jit.config.time != 0U)
		start_ns = wb_os_monotonic_ns();
	ir_mode_look(&unit);
	if (heap->jit.config.time != 0U) {
		end_ns = wb_os_monotonic_ns();
		if (end_ns > start_ns)
			heap->jit.counts.ir_ns += end_ns - start_ns;
	}

	/* What was wrong. */
	heap->jit.counts.ir_violation += unit.violations;

	/* The dump, then what was taken. */
	ir_mode_dump_write(&unit);
	wb_buffer_release(&unit.text);
	free(unit.rows);
}

/* Makes the flow of a unit and the graphs of its entries. */
static void
ir_mode_look(
	struct ir_mode_unit *unit)
{
	uint32_t refusal;
	int made;

	/* The flow, which every unit has but a stub and one too long. */
	made = ir_mode_flow(unit);
	if (!made)
		return;

	/* A unit the optimizing compiler does not take has no graph. */
	refusal = vm_jit_ir_refusal(unit->code, unit->jit->config.opt_max_words);
	if (refusal != 0U) {
		unit->jit->counts.ir_refused++;
		vm_jit_flow_release(&unit->flow);
		return;
	}

	/* The graph of each entry. */
	ir_mode_graphs(unit);
	vm_jit_flow_release(&unit->flow);
}

/*
 * Makes a unit's flow, writes it to the dump and checks it when asked.
 * Returns 1 with the flow to release, or 0 with none: the unit is refused, no
 * memory or the flow is wrong.
 */
static int
ir_mode_flow(
	struct ir_mode_unit *unit)
{
	struct vm_jit_ir_report report;
	const struct vm_code *code;
	int status;

	/* A stub, or a unit too long, has none. */
	code = unit->code;
	if ((code->flags & VM_CODE_LAZY) != 0U ||
	    code->word_count == 0U ||
	    code->word_count > unit->jit->config.max_words) {
		unit->jit->counts.ir_refused++;
		return 0;
	}

	/* The blocks and the registers alive between them. */
	status = vm_jit_flow_make(&unit->flow, code);
	if (status != 0) {
		ir_mode_failed(unit, status, VM_JIT_IR_NONE);
		return 0;
	}

	/* One more unit with a flow. */
	unit->jit->counts.ir_unit++;

	/* The code and the flow in the dump. */
	if (unit->dumping) {
		status = vm_code_dump(code, &unit->text);
		ir_mode_dump_add(unit, status);
		status = vm_jit_flow_dump(&unit->flow, &unit->text);
		ir_mode_dump_add(unit, status);
	}

	/* Done unless the sets are checked. */
	if (unit->jit->config.verify_ir == 0U)
		return 1;

	/* The sets are the fixed point the graphs' checks trust. */
	memset(&report, 0, sizeof(report));
	status = vm_jit_flow_verify(&unit->flow, &report);
	if (status != 0) {
		unit->jit->counts.ir_fail++;
		vm_jit_flow_release(&unit->flow);
		return 0;
	}

	/* A wrong flow makes no graph. */
	if (report.total != 0U) {
		ir_mode_violated(unit, &report, VM_JIT_IR_NONE);
		vm_jit_flow_release(&unit->flow);
		return 0;
	}

	/* Succeeded: the flow is made and checked. */
	return 1;
}

/*
 * Makes the graph of the first instruction and of the loops' heads in the
 * order of the flow: all of them, or IR_MODE_LOOPS_MAX of them taken evenly.
 */
static void
ir_mode_graphs(
	struct ir_mode_unit *unit)
{
	const struct vm_jit_flow *flow;
	uint32_t index;
	uint32_t block;
	uint32_t loops;
	uint32_t seen;
	uint32_t taken;
	uint32_t wanted;

	/* The first instruction, where a call enters. */
	flow = &unit->flow;
	ir_mode_graph(unit, 0, VM_JIT_IR_ENTRY_CALL);

	/* The loops' heads there are. */
	loops = 0;
	for (index = 0; index < flow->order_count; index++) {
		block = flow->order[index];
		if ((flow->blocks[block].flags & VM_JIT_FLOW_LOOP) != 0U)
			loops++;
	}

	/* Each head, or one in each eighth of them when there are more. */
	seen = 0;
	taken = 0;
	for (index = 0; index < flow->order_count && taken < IR_MODE_LOOPS_MAX; index++) {
		block = flow->order[index];
		if ((flow->blocks[block].flags & VM_JIT_FLOW_LOOP) == 0U)
			continue;
		wanted = taken;
		if (loops > IR_MODE_LOOPS_MAX)
			wanted = taken * loops / IR_MODE_LOOPS_MAX;
		if (seen == wanted) {
			ir_mode_graph(unit, flow->blocks[block].start, VM_JIT_IR_ENTRY_LOOP);
			taken++;
		}
		seen++;
	}
}

/* Makes one entry's graph, checks it when asked, counts what a sound one holds and lets it go. */
static void
ir_mode_graph(
	struct ir_mode_unit *unit,
	uint32_t pc,
	uint32_t kind)
{
	struct vm_jit_ir graph;
	int sound;
	int status;

	/* The graph. */
	status = vm_jit_ir_build(&graph, &unit->flow, pc, kind, NULL);
	if (status != 0) {
		ir_mode_failed(unit, status, pc);
		return;
	}

	/* One more graph. */
	unit->jit->counts.ir_graph++;

	/* The checks. */
	sound = 1;
	if (unit->jit->config.verify_ir != 0U)
		sound = ir_mode_check(unit, &graph);

	/* What it holds; a wrong structure's lists are not followed. */
	if (sound)
		ir_mode_count(unit, &graph);

	/* Its text in the dump. */
	if (unit->dumping) {
		status = vm_jit_ir_dump(&graph, &unit->text);
		ir_mode_dump_add(unit, status);
	}
	vm_jit_ir_release(&graph);
}

/*
 * Checks a graph's structure, then walks it beside its instructions when
 * nothing is wrong.  Returns 0 when the structure is wrong, else 1.
 */
static int
ir_mode_check(
	struct ir_mode_unit *unit,
	const struct vm_jit_ir *graph)
{
	struct vm_jit_ir_report report;
	struct vm_jit_counts *counts;
	int status;

	/* The structure. */
	counts = &unit->jit->counts;
	memset(&report, 0, sizeof(report));
	status = vm_jit_ir_verify(graph, &report);

	/* The walk follows the graph's ids and edges, so it needs them whole. */
	if (status == 0 && report.total != 0U) {
		ir_mode_violated(unit, &report, graph->entry_pc);
		return 0;
	}
	if (status == 0)
		status = vm_jit_ir_walk(graph, &report);

	/* A report of a check with no memory may be partial. */
	if (status != 0) {
		counts->ir_fail++;
		return 1;
	}

	/* What is wrong. */
	if (report.total != 0U)
		ir_mode_violated(unit, &report, graph->entry_pc);

	/* The edges the walk did not go along, and the graph with the most. */
	if (report.unwalked != 0U) {
		counts->ir_unwalked += report.unwalked;
		counts->ir_unwalked_graph++;
		if (report.unwalked > counts->ir_unwalked_max)
			counts->ir_unwalked_max = report.unwalked;
	}

	/* Succeeded: the structure is sound. */
	return 1;
}

/* Counts a graph's nodes, its phis, the entries of its states and the values that cross a collection. */
static void
ir_mode_count(
	struct ir_mode_unit *unit,
	const struct vm_jit_ir *graph)
{
	struct vm_jit_counts *counts;
	uint32_t id;
	uint32_t node;
	uint32_t index;

	/* The nodes in the blocks, and the phis among them. */
	counts = &unit->jit->counts;
	for (id = 0; id < graph->block_count; id++) {
		for (node = graph->blocks[id].first; node != VM_JIT_IR_NONE; node = graph->nodes[node].next) {
			counts->ir_node++;
			if (graph->nodes[node].op == VM_JIT_IR_PHI)
				counts->ir_phi++;
		}
	}

	/* The entries of the states; the blocks' ends are not counted. */
	for (index = 0; index < graph->state_count; index++)
		counts->ir_entry += graph->states[index].count;

	/* The values that cross a collection. */
	ir_mode_span(unit, graph);
}

/*
 * Counts, for each instruction of a graph's blocks that may have let a
 * collection run, the registers alive after it that it did not write: the
 * values a register allocator would have to keep across it.
 */
static void
ir_mode_span(
	struct ir_mode_unit *unit,
	const struct vm_jit_ir *graph)
{
	const struct vm_jit_flow *flow;
	size_t room;
	uint32_t id;
	uint32_t spanned;

	/* The room of the sets before a block's instructions, once for the unit. */
	flow = &unit->flow;
	if (unit->rows == NULL) {
		room = (size_t)flow->insns_most * flow->words + 1U;
		unit->rows = malloc(room * sizeof(*unit->rows));
		if (unit->rows == NULL) {
			unit->jit->counts.ir_fail++;
			return;
		}
	}

	/* Each block of the bytecode. */
	for (id = 0; id < graph->block_count; id++) {
		if (graph->blocks[id].kind != VM_JIT_IR_BLOCK_BODY)
			continue;
		spanned = ir_mode_span_block(unit, graph->blocks[id].flow);
		unit->jit->counts.ir_span += spanned;
	}
}

/* Gives the count for the instructions of one block of the flow. */
static uint32_t
ir_mode_span_block(
	struct ir_mode_unit *unit,
	uint32_t block)
{
	const struct vm_jit_flow *flow;
	const struct vm_jit_flow_block *bytes;
	const struct vm_jit_ir_opcode *info;
	const struct vm_code *code;
	const uint32_t *after;
	uint32_t pc;
	uint32_t next;
	uint32_t index;
	uint32_t alive;
	uint32_t first;
	uint32_t second;
	uint32_t total;
	int held;

	/* The sets before the block's instructions. */
	flow = &unit->flow;
	code = unit->code;
	bytes = &flow->blocks[block];
	vm_jit_flow_before(flow, block, unit->rows);

	/* Instruction after instruction. */
	total = 0;
	index = 0;
	for (pc = bytes->start;
	     pc < bytes->end;
	     pc = next) {
		next = pc + 1U + vm_opcodes[code->words[pc]].operand_count;
		info = &vm_jit_ir_opcodes[code->words[pc]];
		index++;
		if ((info->marks & VM_JIT_IR_COLLECT) == 0U)
			continue;

		/* What is alive after it: before the next one, or at the block's end. */
		after = &flow->live_out[(size_t)block * flow->words];
		if (next < bytes->end)
			after = &unit->rows[(size_t)index * flow->words];
		alive = ir_mode_alive(code, after);

		/* Less what it wrote and is alive; a step of a loop writes on its edge. */
		if (info->flow != VM_JIT_FLOW_NEXT) {
			first = VM_JIT_IR_NONE;
			if (info->result != 0U) {
				first = code->words[pc + info->result];
				held = vm_jit_ir_set_has(after, first);
				if (held)
					alive--;
			}
			if (info->second != 0U) {
				second = code->words[pc + info->second];
				held = vm_jit_ir_set_has(after, second);
				if (held && second != first)
					alive--;
			}
		}
		total += alive;
	}

	/* Gives the block's count. */
	return total;
}

/* Counts the registers of a unit that are in a set. */
static uint32_t
ir_mode_alive(
	const struct vm_code *code,
	const uint32_t *set)
{
	uint32_t reg;
	uint32_t count;
	int held;

	/* Register by register. */
	count = 0;
	for (reg = 0; reg < code->register_count; reg++) {
		held = vm_jit_ir_set_has(set, reg);
		if (held)
			count++;
	}

	/* Gives their number. */
	return count;
}

/*
 * Counts what the maker of a flow or of a graph reported: a limit, no memory,
 * or a unit whose table or liveness is wrong (entry is the graph's entry, NONE
 * for the flow).
 */
static void
ir_mode_failed(
	struct ir_mode_unit *unit,
	int status,
	uint32_t entry)
{
	struct vm_jit_ir_report report;

	/* A limit: the unit is not optimized, counted once. */
	if (status == E2BIG) {
		if (unit->refused == 0) {
			unit->jit->counts.ir_refused++;
			unit->refused = 1;
		}
		return;
	}

	/* No memory now. */
	if (status == ENOMEM) {
		unit->jit->counts.ir_fail++;
		return;
	}

	/* The maker found the unit wrong. */
	memset(&report, 0, sizeof(report));
	vm_jit_ir_report_add(&report, VM_JIT_IR_RULE_BUILD, VM_JIT_IR_NONE, VM_JIT_IR_NONE, entry);
	ir_mode_violated(unit, &report, entry);
}

/* Adds a report's violations to the unit's; the first is written at once, before anything goes on with what it found. */
static void
ir_mode_violated(
	struct ir_mode_unit *unit,
	const struct vm_jit_ir_report *report,
	uint32_t entry)
{
	/* The first of the unit, and its line. */
	if (unit->violations == 0U) {
		unit->rule = report->rule;
		unit->entry = entry;
		unit->block = report->block;
		unit->node = report->node;
		unit->pc = report->pc;
		ir_mode_complain(unit);
	}

	/* All of them are counted. */
	unit->violations += report->total;
}

/* Writes one line of a unit's first violation to standard error. */
static void
ir_mode_complain(
	const struct ir_mode_unit *unit)
{
	char name[VM_JIT_OBSERVE_NAME_MAX];
	char entry[IR_MODE_NUMBER_MAX];
	char pc[IR_MODE_NUMBER_MAX];
	char block[IR_MODE_NUMBER_MAX];
	char node[IR_MODE_NUMBER_MAX];
	const char *rule;
	const char *entry_text;
	const char *pc_text;
	const char *block_text;
	const char *node_text;

	/* The unit's name, and the places, a dash for one there is none of. */
	vm_jit_observe_name(unit->code, name);
	rule = "?";
	if (unit->rule < VM_JIT_IR_RULE_COUNT)
		rule = ir_mode_rules[unit->rule];
	entry_text = ir_mode_number(unit->entry, entry);
	pc_text = ir_mode_number(unit->pc, pc);
	block_text = ir_mode_number(unit->block, block);
	node_text = ir_mode_number(unit->node, node);

	/* The line. */
	fprintf(stderr, "jit-ir: violation rule=%s entry=%s pc=%s block=%s node=%s js:%s\n", rule, entry_text, pc_text,
		block_text, node_text, name);
}

/* Gives a number's text in text, or a dash for none. */
static const char *
ir_mode_number(
	uint32_t value,
	char *text)
{
	/* No place. */
	if (value == VM_JIT_IR_NONE)
		return "-";

	/* The number. */
	snprintf(text, IR_MODE_NUMBER_MAX, "%" PRIu32, value);
	return text;
}

/* Ends a unit's dump when a part of its text could not be added. */
static void
ir_mode_dump_add(
	struct ir_mode_unit *unit,
	int error)
{
	/* A dump with a part missing would mislead: none is written. */
	if (error != 0)
		unit->dumping = 0;
}

/*
 * Writes a unit's dump to a new file of the directory BROWSER_JIT_DUMP names,
 * ir-PID-N.txt.  A failure, and the limit of files, ends the heap's dumping.
 */
static void
ir_mode_dump_write(
	struct ir_mode_unit *unit)
{
	char path[IR_MODE_PATH_MAX];
	FILE *file;
	uint32_t number;
	unsigned long process;
	size_t written;
	int error;
	int closed;

	/* Nothing to write. */
	if (!unit->dumping || unit->text.length == 0U)
		return;

	/* The number of the file. */
	error = wb_static_mutex_lock(&ir_mode_lock);
	if (error != 0)
		return;
	number = ir_mode_dumps;
	if (number < IR_MODE_DUMPS_MAX)
		ir_mode_dumps++;
	wb_static_mutex_unlock(&ir_mode_lock);

	/* Enough files. */
	if (number >= IR_MODE_DUMPS_MAX) {
		unit->jit->config.dump[0] = '\0';
		return;
	}

	/* A new file, which must not be there. */
	process = wb_os_process_id();
	snprintf(path, sizeof(path), "%s/ir-%lu-%" PRIu32 ".txt", unit->jit->config.dump, process, number);
	error = wb_os_file_create(path, &file);
	if (error != 0) {
		unit->jit->config.dump[0] = '\0';
		return;
	}

	/* The text. */
	written = fwrite(unit->text.data, 1U, unit->text.length, file);
	closed = fclose(file);
	if (written != unit->text.length || closed != 0)
		unit->jit->config.dump[0] = '\0';
}

/*
 * Mode 2 at a unit whose budget ran out: its loops' dead registers are kept
 * the first time, and at a loop's head they are written over.  A unit with
 * them is looked at at every entry and head.
 */
static void
ir_mode_poison(
	struct vm_realm *realm,
	struct vm_code *code,
	unsigned why,
	uint32_t pc)
{
	/* The sets, made at the first look, whichever way the unit came. */
	if (code->jit == NULL || code->jit->dead == NULL)
		ir_mode_prepare(realm->heap, code);

	/* A unit with no loop, or one with no flow, is not looked at again. */
	if (code->jit == NULL || code->jit->dead == NULL) {
		code->jit_budget = INT32_MAX;
		return;
	}

	/* Every entry and loop head from now on. */
	code->jit_budget = 0;
	if (why == VM_JIT_HOT_LOOP)
		ir_mode_write(realm, code, code->jit->dead, pc);
}

/* Makes a unit's flow and keeps its loops' dead registers in its state. */
static void
ir_mode_prepare(
	struct vm_heap *heap,
	struct vm_code *code)
{
	struct ir_mode_unit unit;
	int made;

	/* One unit looked at. */
	heap->jit.counts.hot++;
	heap->jit.counts.dirty = 1;

	/* Wasm's registers hold raw numbers. */
	if ((code->flags & VM_CODE_RAW) != 0U) {
		heap->jit.counts.ir_refused++;
		return;
	}

	/* The flow alone, checked when asked, with no dump. */
	memset(&unit, 0, sizeof(unit));
	unit.jit = &heap->jit;
	unit.code = code;
	made = ir_mode_flow(&unit);
	if (made) {
		ir_mode_keep(heap, code, &unit.flow);
		vm_jit_flow_release(&unit.flow);
	}

	/* What the flow's maker found wrong. */
	heap->jit.counts.ir_violation += unit.violations;
}

/* Keeps, for each loop's head of a flow, the registers dead before it (nothing with no loop). */
static void
ir_mode_keep(
	struct vm_heap *heap,
	struct vm_code *code,
	const struct vm_jit_flow *flow)
{
	struct vm_jit_ir_dead *dead;
	struct vm_jit_code *state;
	const uint32_t *live;
	uint32_t *set;
	uint32_t index;
	uint32_t block;
	uint32_t count;
	uint32_t kept;
	uint32_t reg;
	int held;

	/* The loops' heads. */
	count = 0;
	for (index = 0; index < flow->order_count; index++) {
		block = flow->order[index];
		if ((flow->blocks[block].flags & VM_JIT_FLOW_LOOP) != 0U)
			count++;
	}

	/* A unit with none has nothing to write. */
	if (count == 0U)
		return;

	/* One block of memory for the offsets and the sets. */
	dead = calloc(1, sizeof(*dead) + ((size_t)count + (size_t)count * flow->words) * sizeof(dead->data[0]));
	if (dead == NULL) {
		heap->jit.counts.ir_fail++;
		return;
	}
	dead->count = count;
	dead->words = flow->words;

	/* Each head's offset, and the registers its block's start does not keep alive. */
	kept = 0;
	for (index = 0; index < flow->order_count; index++) {
		block = flow->order[index];
		if ((flow->blocks[block].flags & VM_JIT_FLOW_LOOP) == 0U)
			continue;
		dead->data[kept] = flow->blocks[block].start;
		live = &flow->live_in[(size_t)block * flow->words];
		set = &dead->data[(size_t)count + (size_t)kept * flow->words];
		for (reg = 0; reg < code->register_count; reg++) {
			held = vm_jit_ir_set_has(live, reg);
			if (!held)
				set[reg / 32U] |= 1U << (reg % 32U);
		}
		kept++;
	}

	/* The unit's state holds them. */
	state = vm_jit_code_get(heap, code);
	if (state == NULL) {
		heap->jit.counts.ir_fail++;
		free(dead);
		return;
	}
	state->dead = dead;
}

/*
 * Writes the mark into each register dead at the head at pc, in the frame that
 * is running it, and counts them; a head with no set, or in another frame,
 * is counted as missed.
 */
static void
ir_mode_write(
	struct vm_realm *realm,
	const struct vm_code *code,
	const struct vm_jit_ir_dead *dead,
	uint32_t pc)
{
	struct vm_jit_counts *counts;
	const struct interpreter *run;
	const uint32_t *set;
	vm_value *registers;
	uint32_t index;
	uint32_t reg;
	int held;

	/* What is counted is added to the process's at the run's end. */
	counts = &realm->heap->jit.counts;
	counts->dirty = 1;

	/* Only the frame that reached the head; a code cell never moves, so its address names the unit. */
	run = realm->running;
	if (run == NULL || run->code != code || run->pc != pc) {
		counts->ir_poison_miss++;
		return;
	}

	/* The head's set. */
	for (index = 0; index < dead->count; index++) {
		/* Another head's. */
		if (dead->data[index] != pc)
			continue;

		/* Each register dead there. */
		set = &dead->data[(size_t)dead->count + (size_t)index * dead->words];
		registers = &realm->stack[run->base + FRAME_HEADER];
		for (reg = 0; reg < code->register_count; reg++) {
			held = vm_jit_ir_set_has(set, reg);
			if (!held)
				continue;
			registers[reg] = vm_value_int32(IR_MODE_POISON);
			counts->ir_poison++;
		}
		return;
	}

	/* A head the flow did not reach: the flow and the run do not agree. */
	counts->ir_poison_miss++;
}
