/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The optimizing compiler's versions of a unit: when one is made, where it is
 * entered and what its exits do to it.
 *
 * A unit whose baseline code may run counts down its budget on.  Each time it
 * runs out, the instruction it ran out at (the unit's first one at a call, a
 * loop's head) gets a row, at most VM_JIT_OPT_ENTRIES_MAX of them, the first
 * ones that came; what the unit counted since the last time is taken from the
 * row, and a row with nothing left has its version made: the graph of that
 * instruction, specialized, its plan and its machine code, placed in the
 * region with the baseline compiler's.  A unit has one version at a row.
 * The dispatcher (baseline.c) enters a row's version once it is sealed, at
 * calls, loop heads and returns alike.  The machine code goes into versions by
 * itself too, a loop's head into the one linked to it and a call's entrance
 * into the first instruction's, but only once the unit's budget ran out after
 * the seal and the links were made (opt_run_refresh); until then the entrance
 * goes into the baseline code.  Every other instruction and every exit of a
 * version runs on in the baseline code and the step.
 *
 * A version whose operations would not take their operands too often is given
 * up and made again, with a longer wait each time; after
 * VM_JIT_OPT_REBUILDS_MAX of them one more is made without types, which no
 * operation leaves.  A unit the compiler does not take is never looked
 * at again; a row whose graph is too large is refused; one that found no
 * memory waits, longer each time.
 *
 * A version given up, or one whose row the region's flush takes, is only
 * freed with the machine code of the region (vm_jit_opt_dropped) or with the
 * unit: a frame outside may still run in it.
 *
 * A version is specialized by a copy of the unit's type record (feedback.h)
 * taken when its graph is built.  An operation that exits without being forced
 * leaves in the record a kind the copy lacked: the step records its operands,
 * and the exit itself records a result of int32s that was no int32.  So a
 * version made again differs from the one that left, and one instruction goes
 * from int32s to doubles to the generic form and stops.  With
 * BROWSER_JIT_VERIFY_IR, an exit that added nothing is counted.
 *
 * The budget every path of a hot sets is at least 1.  With it, a loop's head
 * the step runs after an exit passes its instruction without another hot,
 * so a run that leaves a version always goes on, even when the version's
 * first loop head asks to end again and again.  A loop's version needs no
 * budget: the head reads the version it is linked to (opt_run_refresh) and
 * jumps there, and the link is taken back when the version is given up, so the
 * budget is left to count the other instructions.  Only under the stress,
 * which links nothing, a unit with a loop's version to enter is given a budget
 * of 1, so that a hot at the head goes into it.
 *
 * The steps of the rows' states and of the budget write no machine code and
 * read no heap; the tests call them alone.
 */

#include "vm/jit/count.h"
#include "vm/jit/opt.h"
#include "vm/jit/baseline.h"
#include "vm/jit/feedback.h"
#include "vm/jit/ir.h"
#include "vm/jit/jit.h"
#include "vm/jit/masm.h"
#include "vm/bytecode.h"
#include "vm/internal.h"
#include "vm/interpreter-run.h"
#include "base/base.h"
#include "base/os-system.h"
#include "base/stats.h"

#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The alignment of a version's code in the region, the baseline compiler's. */
#define OPT_RUN_ALIGN		16U

/*
 * The multiplier and the shift that mix what picks the stress's nodes: any
 * mixing that moves every bit does.
 */
#define OPT_RUN_MIX		31U
#define OPT_RUN_SHIFT		16U

static void opt_run_give_back(struct vm_jit_opt *first);
static void opt_run_refresh(const struct vm_jit_heap *jit, struct vm_jit_code *state);
static void opt_run_budget(const struct vm_jit_heap *jit, struct vm_code *code, struct vm_jit_code *state);
static void opt_run_abandon(struct vm_jit_heap *jit, struct vm_jit_code *state, const struct vm_jit_opt *version);
static void opt_run_check_record(struct interpreter *run, struct vm_jit_heap *jit, const struct vm_jit_opt_exit *record);
static void opt_run_note_exit(struct vm_jit_counts *counts, int outcome, int stress);

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

static void opt_run_make(struct vm_heap *heap, struct vm_code *code, struct vm_jit_code *state, const struct vm_jit_opt_rules *rules,
			 struct vm_jit_opt_entry *row, unsigned why);
static int opt_run_build(struct vm_heap *heap, struct vm_code *code, struct vm_jit_code *state, const struct vm_jit_opt_entry *row,
			 unsigned why, struct vm_jit_opt **made);
static int opt_run_lower(struct vm_heap *heap, struct vm_code *code, const struct vm_jit_opt_entry *row, struct vm_jit_opt_code *lowered,
			 uint8_t *stress);
static int opt_run_graph(struct vm_jit_heap *jit, struct vm_jit_flow *flow, const struct vm_jit_opt_entry *row, struct vm_jit_ir *graph);
static int opt_run_install(struct vm_heap *heap, struct vm_code *code, struct vm_jit_code *state, struct vm_jit_opt_code *lowered,
			   uint32_t pc, unsigned why, struct vm_jit_opt **made);
static int opt_run_failed(const struct vm_jit_heap *jit, int error);
static int opt_run_check_flow(struct vm_jit_heap *jit, const struct vm_jit_flow *flow);
static int opt_run_check_entry(struct vm_jit_heap *jit, struct vm_jit_flow *flow, uint32_t pc, uint32_t kind);
static int opt_run_check_graph(struct vm_jit_heap *jit, const struct vm_jit_ir *graph);
static void opt_run_violated(struct vm_jit_heap *jit, const struct vm_jit_ir_report *report, uint32_t pc);
static void opt_run_note_seen(const struct vm_code *code, struct vm_jit_opt_plan *plan);
static void opt_run_stress(const struct vm_jit_config *config, const struct vm_jit_ir *graph, struct vm_jit_opt_plan *plan,
			   const struct vm_jit_opt_entry *row, uint8_t *stress);
static uint32_t opt_run_mix(uint32_t seed, uint32_t pc, uint32_t op, uint32_t builds);
static void opt_run_await_seal(struct vm_heap *heap, struct vm_jit_versions *versions, uint32_t pc, unsigned why);

#endif

/* Takes from a heap's configuration the numbers the states go by. */
void
vm_jit_opt_rules_make(
	struct vm_jit_opt_rules *rules,
	const struct vm_jit_heap *jit)
{
	int64_t base;

	/* What a row counts before its version: at most a budget that still runs out. */
	base = (int64_t)jit->config.opt_calls * (int64_t)jit->call_weight;
	if (base > INT32_MAX - 1)
		base = INT32_MAX - 1;

	rules->base = base;
	rules->weight = jit->call_weight;
	rules->deopt_max = jit->config.deopt_max;
	rules->stressed = 0;
	if (jit->config.stress_exit != 0U)
		rules->stressed = 1;
}

/* Gives the row of the instruction at pc, or NULL. */
struct vm_jit_opt_entry *
vm_jit_opt_find(
	struct vm_jit_versions *versions,
	uint32_t pc)
{
	uint32_t index;

	/* At most VM_JIT_OPT_ENTRIES_MAX rows. */
	for (index = 0; index < versions->count; index++) {
		if (versions->entries[index].pc == pc)
			return &versions->entries[index];
	}

	return NULL;
}

/*
 * Counts a hot of the instruction at pc: a row is made for it when there is
 * none and room for one, and what the unit counted since its last hot (its
 * budget and the one count that ran it out; a call's weight at least at a
 * call) is taken from the row.  Returns the row whose version is to be made
 * now, or NULL.
 */
struct vm_jit_opt_entry *
vm_jit_opt_count(
	const struct vm_jit_opt_rules *rules,
	struct vm_jit_versions *versions,
	uint32_t pc,
	unsigned why)
{
	struct vm_jit_opt_entry *row;
	int64_t taken;

	/* The instruction's row, the first ones that came keeping theirs. */
	row = vm_jit_opt_find(versions, pc);
	if (row == NULL) {
		if (versions->count >= VM_JIT_OPT_ENTRIES_MAX)
			return NULL;
		row = &versions->entries[versions->count];
		versions->count++;
		memset(row, 0, sizeof(*row));
		row->pc = pc;
		row->state = VM_JIT_OPT_COUNTING;
		row->left = rules->base;
	}

	/* A row with a version, and a refused one, count nothing. */
	if (row->state != VM_JIT_OPT_COUNTING)
		return NULL;

	/* What the unit counted since the budget was given. */
	taken = (int64_t)versions->given + 1;
	if (why == VM_JIT_HOT_CALL && taken < rules->weight)
		taken = rules->weight;
	row->left -= taken;
	if (row->left > 0)
		return NULL;

	/* Succeeded: the row's version is due. */
	return row;
}

/* Takes what the making of a row's version gave. */
void
vm_jit_opt_built(
	const struct vm_jit_opt_rules *rules,
	struct vm_jit_opt_entry *row,
	uint32_t *flags,
	int how,
	struct vm_jit_opt *version)
{
	switch (how) {
	case VM_JIT_OPT_BUILT:
		row->state = VM_JIT_OPT_READY;
		row->version = version;
		row->shortages = 0;
		break;
	case VM_JIT_OPT_BUILT_UNIT:
		*flags |= VM_JIT_OPT_DISABLED;
		break;
	case VM_JIT_OPT_BUILT_SIZE:
	case VM_JIT_OPT_BUILT_BUG:
		row->state = VM_JIT_OPT_REFUSED;
		row->version = NULL;
		break;
	case VM_JIT_OPT_BUILT_SHORT:
		/* The wait is counted, not timed, and doubles with each shortage in a row. */
		row->left = rules->base << row->shortages;
		if (row->shortages < VM_JIT_OPT_SHORTAGES_MAX)
			row->shortages++;
		break;
	default:
		break;
	}
}

/*
 * Takes an exit of a version by its record: the version's own counts, and its
 * row when it is the one the row enters and has exited too often.  Returns
 * what it did (VM_JIT_OPT_EXIT_*).
 */
int
vm_jit_opt_exited(
	const struct vm_jit_opt_rules *rules,
	struct vm_jit_versions *versions,
	struct vm_jit_opt *version,
	const struct vm_jit_opt_exit *record)
{
	struct vm_jit_opt_entry *row;
	int stress;

	/* An exit a test forced is no observation of the code, and a loop's head no failure of it. */
	stress = record->why == VM_JIT_OPT_WHY_STRESS;
	if (record->forced != 0U && !stress)
		return VM_JIT_OPT_EXIT_TEST;
	if (record->why == VM_JIT_OPT_WHY_LOOP)
		return VM_JIT_OPT_EXIT_LOOP;

	/* A version given up, which a frame outside was still in. */
	row = vm_jit_opt_find(versions, version->pc);
	if (row == NULL || row->state != VM_JIT_OPT_READY || row->version != version)
		return VM_JIT_OPT_EXIT_OLD;

	/* The stress's exits are counted apart: the version is made again to leave elsewhere. */
	if (stress) {
		version->stress_deopts++;
		if (version->stress_deopts < rules->deopt_max)
			return VM_JIT_OPT_EXIT_COUNTED;
		if (row->stress_builds < UINT8_MAX)
			row->stress_builds++;
		row->state = VM_JIT_OPT_COUNTING;
		row->left = rules->base;
		row->version = NULL;
		return VM_JIT_OPT_EXIT_REBUILD;
	}

	/* The code's own: made again after a longer wait. */
	version->deopts++;
	if (version->deopts < rules->deopt_max)
		return VM_JIT_OPT_EXIT_COUNTED;
	row->version = NULL;
	if (row->rebuilds < VM_JIT_OPT_REBUILDS_MAX) {
		row->rebuilds++;
		row->state = VM_JIT_OPT_COUNTING;
		row->left = rules->base << row->rebuilds;
		return VM_JIT_OPT_EXIT_REBUILD;
	}

	/*
	 * The rebuilds are spent: one more version, made without types, which
	 * no operation leaves, so that instructions widening at different
	 * times still leave the row a version.
	 */
	if (row->plain == 0U) {
		row->plain = 1;
		row->state = VM_JIT_OPT_COUNTING;
		row->left = rules->base << row->rebuilds;
		return VM_JIT_OPT_EXIT_REBUILD;
	}
	row->state = VM_JIT_OPT_REFUSED;
	return VM_JIT_OPT_EXIT_REFUSED;
}

/*
 * Gives the budget of a unit by the state of its versions (NULL for none
 * yet), its flags and the heap's mode: the one place a budget of a unit with
 * versions comes from, and at least 1 on every path.
 */
int32_t
vm_jit_opt_budget(
	const struct vm_jit_opt_rules *rules,
	const struct vm_jit_versions *versions,
	uint32_t flags,
	uint32_t mode)
{
	const struct vm_jit_opt_entry *row;
	uint32_t index;
	int counting;
	int waiting;
	int ready;

	/* Nothing is made of the unit any more. */
	if (mode != VM_JIT_MODE_OPT || (flags & VM_JIT_OPT_DISABLED) != 0U)
		return INT32_MAX;

	if (versions != NULL) {
		/*
		 * A loop's version is linked into its head and a call's is
		 * entered by the dispatcher and the calls' entrance, so neither
		 * asks for a hot; under the stress nothing is linked and a loop's
		 * asks for one soon.  One not yet sealed is looked at after a
		 * call's budget.
		 */
		counting = 0;
		waiting = 0;
		ready = 0;
		for (index = 0; index < versions->count; index++) {
			row = &versions->entries[index];
			if (row->state == VM_JIT_OPT_COUNTING)
				counting = 1;
			if (row->state != VM_JIT_OPT_READY)
				continue;
			ready = 1;

			/* Not yet sealed. */
			if (row->version->sealed == 0U) {
				waiting = 1;
				continue;
			}

			/* A loop's, not a call's at the first instruction, that no head is linked to. */
			if (row->pc != 0U && rules->stressed != 0)
				return 1;
		}
		if (waiting) {
			if (rules->weight > 1)
				return rules->weight;
			return 1;
		}

		/* Every row refused and no room for another. */
		if (versions->count >= VM_JIT_OPT_ENTRIES_MAX && !counting && !ready)
			return INT32_MAX;
	}

	/* What a row counts, less the one count that runs it out. */
	if (rules->base > 1)
		return (int32_t)(rules->base - 1);
	return 1;
}

/*
 * Frees every version, whose machine code is gone, and has the rows that had
 * one counted again.  A refused row and the counts of rebuilds stay.
 */
void
vm_jit_opt_dropped(
	const struct vm_jit_opt_rules *rules,
	struct vm_jit_versions *versions)
{
	struct vm_jit_opt_entry *row;
	uint32_t index;

	opt_run_give_back(versions->all);
	versions->all = NULL;
	versions->called = NULL;
	for (index = 0; index < versions->count; index++) {
		row = &versions->entries[index];
		if (row->state != VM_JIT_OPT_READY)
			continue;
		row->state = VM_JIT_OPT_COUNTING;
		row->left = rules->base;
		row->version = NULL;
	}
	versions->given = 0;
}

/* Frees a unit's versions and what holds them (NULL for none). */
void
vm_jit_opt_versions_free(
	struct vm_jit_versions *versions)
{
	if (versions == NULL)
		return;

	opt_run_give_back(versions->all);
	free(versions);
}

/*
 * Gives the version the dispatcher enters at pc: the one of pc's row, sealed,
 * or NULL.  It changes nothing.
 */
struct vm_jit_opt *
vm_jit_opt_entered(
	const struct vm_jit_region *region,
	const struct vm_jit_versions *versions,
	uint32_t pc)
{
	const struct vm_jit_opt_entry *row;
	struct vm_jit_opt *version;
	uint32_t index;
	int sealed;

	for (index = 0; index < versions->count; index++) {
		row = &versions->entries[index];
		if (row->pc != pc)
			continue;
		if (row->state != VM_JIT_OPT_READY)
			return NULL;

		/* Code not yet sealed cannot run. */
		version = row->version;
		if (version->sealed == 0U) {
			sealed = vm_jit_region_sealed(region, version->code, version->size);
			if (!sealed)
				return NULL;
		}
		return version;
	}

	return NULL;
}

/*
 * Takes an exit of a version of the running frame's unit: vm_jit_leave calls
 * it once the frame is whole.  It frees nothing, makes nothing and runs no
 * compiler; a version given up leaves its bytes to the region's dead ones.
 */
void
vm_jit_opt_left(
	struct interpreter *run,
	struct vm_jit_opt *version,
	uint32_t exit)
{
	struct vm_jit_opt_rules rules;
	struct vm_jit_code *state;
	struct vm_jit_heap *jit;
	const struct vm_jit_opt_exit *record;
	int outcome;

	/* A unit with no row of versions, as a test's version of its own. */
	state = run->code->jit;
	if (state == NULL || state->versions == NULL)
		return;

	/* The exit's record. */
	jit = &run->realm->heap->jit;
	record = &version->exits[exit];

	/* With the graphs checked, an exit of an operation is to have added to the type record. */
	if (jit->config.verify_ir != 0U)
		opt_run_check_record(run, jit, record);

	/* What the exit does to the rows. */
	vm_jit_opt_rules_make(&rules, jit);
	outcome = vm_jit_opt_exited(&rules, state->versions, version, record);
	opt_run_note_exit(&jit->counts, outcome, record->why == VM_JIT_OPT_WHY_STRESS);
	JSB(jsb_deopt[run->code->words[record->pc]][record->why == VM_JIT_OPT_WHY_LOOP ? 2 : record->note != 0 ? 1 : 0]++);
	JSB(outcome == VM_JIT_OPT_EXIT_REBUILD || outcome == VM_JIT_OPT_EXIT_REFUSED ? jsb_deopt[run->code->words[record->pc]][3]++ : 0);

	/* A version given up: its code is dead, and the unit's budget follows the rows. */
	if (outcome != VM_JIT_OPT_EXIT_REBUILD && outcome != VM_JIT_OPT_EXIT_REFUSED)
		return;
	opt_run_abandon(jit, state, version);
	opt_run_budget(jit, run->code, state);
}

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

/*
 * Takes a hot of a unit whose baseline code may run, at the instruction pc
 * (why: VM_JIT_HOT_*): the unit's first gives it a budget alone, a later one
 * counts its row and makes the version due.  It sets the unit's budget; it
 * makes no cell and runs no script.
 */
void
vm_jit_opt_hot(
	struct vm_heap *heap,
	struct vm_code *code,
	struct vm_jit_code *state,
	unsigned why,
	uint32_t pc)
{
	struct vm_jit_opt_rules rules;
	struct vm_jit_versions *versions;
	struct vm_jit_opt_entry *row;
	struct vm_jit_heap *jit;

	/* The first hot after the baseline code could run counts nothing. */
	jit = &heap->jit;
	if ((state->flags & VM_JIT_OPT_ARMED) == 0U) {
		state->flags |= VM_JIT_OPT_ARMED;
		opt_run_budget(jit, code, state);
		return;
	}

	/* A unit nothing is made of any more. */
	if (jit->mode != VM_JIT_MODE_OPT || (state->flags & VM_JIT_OPT_DISABLED) != 0U) {
		code->jit_budget = INT32_MAX;
		return;
	}

	/* The rows, made at the second hot; without memory for them the unit is looked at again later. */
	vm_jit_opt_rules_make(&rules, jit);
	versions = state->versions;
	if (versions == NULL) {
		versions = calloc(1, sizeof(*versions));
		if (versions == NULL) {
			opt_run_budget(jit, code, state);
			return;
		}
		versions->given = vm_jit_opt_budget(&rules, NULL, state->flags, jit->mode);
		state->versions = versions;
	}

	/* The row's count, its version when due, and the seal a version that is placed waits for. */
	row = vm_jit_opt_count(&rules, versions, pc, why);
	if (row != NULL)
		opt_run_make(heap, code, state, &rules, row, why);
	else
		opt_run_await_seal(heap, versions, pc, why);
	opt_run_budget(jit, code, state);
}

#endif

/* Frees a list of versions. */
static void
opt_run_give_back(
	struct vm_jit_opt *first)
{
	struct vm_jit_opt *version;
	struct vm_jit_opt *next;

	for (version = first; version != NULL; version = next) {
		next = version->next;
		wb_stats_add(WB_STAT_JS_JIT_OPT_HELD_BYTES, -(int64_t)version->size);
		vm_jit_opt_free(version);
	}
}

/*
 * Notes in the rows' versions the seals that came since they were placed, and
 * links the sealed versions to the code that goes into them by itself: a
 * loop's version to its head in the unit's baseline code, the first
 * instruction's version to the calls' entrance.  Under the stress nothing is
 * linked.
 */
static void
opt_run_refresh(
	const struct vm_jit_heap *jit,
	struct vm_jit_code *state)
{
	struct vm_jit_versions *versions;
	struct vm_jit_opt *version;
	uint32_t index;
	int sealed;

	/* Each row's version that the code does not go into yet. */
	versions = state->versions;
	for (index = 0; index < versions->count; index++) {
		if (versions->entries[index].state != VM_JIT_OPT_READY)
			continue;
		version = versions->entries[index].version;
		if (version->linked != 0U)
			continue;

		/* Code not yet sealed cannot run; the dispatcher may have seen its seal first. */
		if (version->sealed == 0U) {
			sealed = vm_jit_region_sealed(&jit->region, version->code, version->size);
			if (!sealed)
				continue;
			version->sealed = 1;
		}

		/* The stress refuses entries, which a link or the entrance's short way would go around. */
		if (jit->config.stress_exit != 0U)
			continue;

		/* A call's version is the entrance's, and a loop's is its head's. */
		if (version->pc == 0U)
			versions->called = version;
		else
			vm_jit_baseline_link(state->baseline, version->pc, version);
		version->linked = 1;
	}
}

/* Sets a unit's budget by the state of its versions, and notes what was given. */
static void
opt_run_budget(
	const struct vm_jit_heap *jit,
	struct vm_code *code,
	struct vm_jit_code *state)
{
	struct vm_jit_opt_rules rules;
	int32_t budget;

	vm_jit_opt_rules_make(&rules, jit);
	if (state->versions != NULL)
		opt_run_refresh(jit, state);
	budget = vm_jit_opt_budget(&rules, state->versions, state->flags, jit->mode);
	code->jit_budget = budget;
	if (state->versions != NULL)
		state->versions->given = budget;
}

/* Counts the code of a version given up as the region's dead. */
static void
opt_run_abandon(
	struct vm_jit_heap *jit,
	struct vm_jit_code *state,
	const struct vm_jit_opt *version)
{
	/* The head that jumped into it goes by its budget again, in old code too, and no call's entrance goes into it. */
	vm_jit_baseline_link(state->baseline, version->pc, NULL);
	if (state->versions->called == version)
		state->versions->called = NULL;

	/* Code of an old generation is gone with it. */
	if (state->generation != jit->region.generation)
		return;

	/* The unit's bytes hold every version of it: less is a fault of the making. */
	if (state->code_bytes < version->size) {
		jit->counts.opt_fault_bytes++;
		jit->counts.dirty = 1;
		return;
	}

	state->code_bytes -= version->size;
	vm_jit_region_note_dead(&jit->region, version->size);
}

/* Counts what an exit of a version did. */
static void
opt_run_note_exit(
	struct vm_jit_counts *counts,
	int outcome,
	int stress)
{
	switch (outcome) {
	case VM_JIT_OPT_EXIT_TEST:
		return;
	case VM_JIT_OPT_EXIT_LOOP:
		counts->opt_loop_exit++;
		break;
	default:
		if (stress)
			counts->opt_deopt_stress++;
		else
			counts->opt_deopt++;
		if (outcome == VM_JIT_OPT_EXIT_REBUILD && stress)
			counts->opt_rebuild_stress++;
		else if (outcome == VM_JIT_OPT_EXIT_REBUILD)
			counts->opt_rebuild++;
		else if (outcome == VM_JIT_OPT_EXIT_REFUSED)
			counts->opt_refuse_exits++;
		break;
	}
	counts->dirty = 1;
}

/*
 * BROWSER_JIT_VERIFY_IR: counts an exit of an operation that adds nothing to
 * the record the version's copy was taken from, for a version made again
 * from such a record would be the one that left.  The operands are recorded
 * now, as the step records them next.
 */
static void
opt_run_check_record(
	struct interpreter *run,
	struct vm_jit_heap *jit,
	const struct vm_jit_opt_exit *record)
{
	uint32_t seen;

	/* Only an operation that left of itself: not a forced one, nor a loop's head. */
	if (record->why != VM_JIT_OPT_WHY_OPERATION)
		return;
	if (record->forced != 0U)
		return;

	/* What the record of the instruction has once the step's note is made. */
	vm_jit_feedback_note(run);
	seen = vm_jit_feedback_bits(run->code->jit->feedback, record->pc);
	if ((seen & ~(uint32_t)record->seen) != 0U)
		return;

	/* The version made again would be typed as before. */
	jit->counts.opt_stale++;
	jit->counts.dirty = 1;
}

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

/* Makes a row's version and takes what came of it. */
static void
opt_run_make(
	struct vm_heap *heap,
	struct vm_code *code,
	struct vm_jit_code *state,
	const struct vm_jit_opt_rules *rules,
	struct vm_jit_opt_entry *row,
	unsigned why)
{
	struct vm_jit_opt *version;
	struct vm_jit_counts *counts;
	int how;

	version = NULL;
	how = opt_run_build(heap, code, state, row, why, &version);
	vm_jit_opt_built(rules, row, &state->flags, how, version);

	counts = &heap->jit.counts;
	counts->dirty = 1;
	switch (how) {
	case VM_JIT_OPT_BUILT:
		if (version->stress != 0U)
			counts->opt_version_stress++;
		else
			counts->opt_version++;
		break;
	case VM_JIT_OPT_BUILT_UNIT:
		counts->opt_refuse_unit++;
		break;
	case VM_JIT_OPT_BUILT_SIZE:
		counts->opt_refuse_size++;
		break;
	case VM_JIT_OPT_BUILT_BUG:
		counts->opt_refuse_bug++;
		break;
	case VM_JIT_OPT_BUILT_SHORT:
		counts->opt_retry++;
		break;
	default:
		break;
	}
}

/*
 * Makes and places the version of a row's instruction: VM_JIT_OPT_BUILT with
 * *made set, or how the making ended.
 */
static int
opt_run_build(
	struct vm_heap *heap,
	struct vm_code *code,
	struct vm_jit_code *state,
	const struct vm_jit_opt_entry *row,
	unsigned why,
	struct vm_jit_opt **made)
{
	struct vm_jit_opt_code lowered;
	struct vm_jit_heap *jit;
	uint32_t refusal;
	uint8_t stress;
	int may;
	int how;

	/* A region that takes no code now is not compiled for. */
	jit = &heap->jit;
	may = vm_jit_may_place(heap);
	if (!may) {
		if (jit->mode == VM_JIT_MODE_OFF)
			return VM_JIT_OPT_BUILT_OFF;
		return VM_JIT_OPT_BUILT_SHORT;
	}

	/* A unit the optimizing compiler takes at no instruction. */
	refusal = vm_jit_ir_refusal(code, jit->config.opt_max_words);
	if (refusal != 0U) {
		JSB(jsb_refuse[refusal]++);
#ifdef JSB_COUNT
		{
			uint32_t at;

			for (at = 0; refusal == VM_JIT_IR_REFUSE_OPCODE && at < code->word_count; at += 1U + vm_opcodes[code->words[at]].operand_count) {
				if ((vm_jit_ir_opcodes[code->words[at]].marks & VM_JIT_IR_REFUSED) != 0U) {
					jsb_refuse_op[code->words[at]]++;
					break;
				}
			}
		}
#endif
		return VM_JIT_OPT_BUILT_UNIT;
	}

	/* The machine code, then its place in the region. */
	memset(&lowered, 0, sizeof(lowered));
	stress = 0;
	how = opt_run_lower(heap, code, row, &lowered, &stress);
	if (how != VM_JIT_OPT_BUILT)
		return how;
	lowered.version->stress = stress;
	how = opt_run_install(heap, code, state, &lowered, row->pc, why, made);
	vm_jit_opt_code_release(&lowered);
	return how;
}

/*
 * Lowers the specialized graph of a row's instruction into lowered, with the
 * stress's forced exits when the stress is on: VM_JIT_OPT_BUILT, or how the
 * making ended.
 */
static int
opt_run_lower(
	struct vm_heap *heap,
	struct vm_code *code,
	const struct vm_jit_opt_entry *row,
	struct vm_jit_opt_code *lowered,
	uint8_t *stress)
{
	struct vm_jit_flow flow;
	struct vm_jit_ir graph;
	struct vm_jit_opt_plan plan;
	struct vm_jit_heap *jit;
	int sound;
	int how;
	int error;

	/* The blocks and the registers alive between them. */
	jit = &heap->jit;
	error = vm_jit_flow_make(&flow, code);
	if (error != 0)
		return opt_run_failed(jit, error);

	/* The specialized graph, checked when asked. */
	sound = opt_run_check_flow(jit, &flow);
	if (!sound) {
		vm_jit_flow_release(&flow);
		return VM_JIT_OPT_BUILT_BUG;
	}
	how = opt_run_graph(jit, &flow, row, &graph);
	if (how != VM_JIT_OPT_BUILT) {
		vm_jit_flow_release(&flow);
		return how;
	}

	/* The plan; ENOTSUP here is a unit the refusal above should have taken, and counted as a fault. */
	error = vm_jit_opt_plan_make(&plan, &graph);
	if (error != 0) {
		vm_jit_ir_release(&graph);
		vm_jit_flow_release(&flow);
		return opt_run_failed(jit, error);
	}

	/* What each exit's instruction had in the record, for the check of the exits. */
	if (jit->config.verify_ir != 0U)
		opt_run_note_seen(code, &plan);

	/* The exits the stress forces, then the machine code. */
	opt_run_stress(&jit->config, &graph, &plan, row, stress);
	error = vm_jit_opt_lower(heap, code, &graph, &plan, lowered);
	vm_jit_opt_plan_release(&plan);
	vm_jit_ir_release(&graph);
	vm_jit_flow_release(&flow);
	if (error != 0)
		return opt_run_failed(jit, error);

	/* Succeeded: the code waits for its place. */
	return VM_JIT_OPT_BUILT;
}

/*
 * Builds the graph of a row's instruction, specialized by what the unit's type
 * record says and, for an instruction with none, by the assumption of the
 * configuration, or by neither for a plain row: a call's at the first
 * instruction, else a loop's.  With the
 * checks on, the graph as the builder makes it without types is checked and
 * walked first, then the specialized one is checked.  VM_JIT_OPT_BUILT with
 * graph to release, or how the making ended.
 */
static int
opt_run_graph(
	struct vm_jit_heap *jit,
	struct vm_jit_flow *flow,
	const struct vm_jit_opt_entry *row,
	struct vm_jit_ir *graph)
{
	struct vm_jit_ir_types types;
	const struct vm_jit_code *state;
	uint8_t *seen;
	uint32_t kind;
	int sound;
	int error;

	/* Where the version is entered. */
	kind = VM_JIT_IR_ENTRY_LOOP;
	if (row->pc == 0U)
		kind = VM_JIT_IR_ENTRY_CALL;

	/* The graph without types, which the walk goes along. */
	sound = opt_run_check_entry(jit, flow, row->pc, kind);
	if (!sound)
		return VM_JIT_OPT_BUILT_BUG;

	/*
	 * A copy of the unit's type record, so that one graph is made from one
	 * reading of it, whatever the record takes while the graph is made.
	 */
	state = flow->code->jit;
	seen = NULL;
	if (row->plain == 0U && state != NULL && state->feedback != NULL) {
		assert(state->feedback->word_count > 0U);
		seen = malloc(state->feedback->word_count);
		if (seen == NULL)
			return opt_run_failed(jit, ENOMEM);
		vm_jit_feedback_seen(state->feedback, seen);
	}

	/* The specialized one, which only reads the copy and keeps no pointer to it. */
	types.seen = seen;
	types.assume = jit->config.opt_assume;

	/* A plain row's version is typed by nothing. */
	if (row->plain != 0U)
		types.assume = VM_JIT_IR_ASSUME_NONE;
	error = vm_jit_ir_build(graph, flow, row->pc, kind, &types);
	free(seen);
	if (error != 0)
		return opt_run_failed(jit, error);
	sound = opt_run_check_graph(jit, graph);
	if (!sound) {
		vm_jit_ir_release(graph);
		return VM_JIT_OPT_BUILT_BUG;
	}

	/* Succeeded: the graph is made. */
	return VM_JIT_OPT_BUILT;
}

/*
 * Places lowered code in the region and makes it the unit's version of pc:
 * VM_JIT_OPT_BUILT with *made set, or how the making ended.  lowered keeps
 * what the version does not take, for the caller to release.
 */
static int
opt_run_install(
	struct vm_heap *heap,
	struct vm_code *code,
	struct vm_jit_code *state,
	struct vm_jit_opt_code *lowered,
	uint32_t pc,
	unsigned why,
	struct vm_jit_opt **made)
{
	struct vm_jit_calls calls;
	struct vm_jit_heap *jit;
	struct vm_jit_opt *version;
	uint64_t addresses[VM_JIT_C_COUNT];
	uint32_t number;
	void *place;
	int error;

	/* The functions the code calls, as the baseline compiler's are given. */
	jit = &heap->jit;
	for (number = 0; number < VM_JIT_C_COUNT; number++)
		addresses[number] = vm_jit_bl_callee(number);
	calls.sites = lowered->sites;
	calls.site_count = lowered->site_count;
	calls.addresses = addresses;
	calls.address_count = VM_JIT_C_COUNT;
	calls.far_call = 0;
	if (jit->config.call_far != 0U)
		calls.far_call = 1;

	/* Its place, with the calls linked to it and its unwind data told to the system. */
	error = vm_jit_place(heap, lowered->bytes, lowered->size, OPT_RUN_ALIGN, &calls, lowered->unwind, &place);
	if (error != 0)
		return opt_run_failed(jit, error);

	/* What runs the code, which the version keeps with what its exits read. */
	version = lowered->version;
	lowered->version = NULL;
	version->code = place;
	version->size = lowered->size;
	version->entry = lowered->entry;
	version->unwind = lowered->unwind;
	version->enter = (vm_jit_entry)wb_os_code_entry(place);
	version->target = version->code + version->entry;
	version->consts = lowered->consts;
	lowered->consts = NULL;
	version->pc = pc;
	version->next = state->versions->all;
	state->versions->all = version;
	state->code_bytes += version->size;
	jit->counts.opt_bytes += version->size;
	wb_stats_add(WB_STAT_JS_JIT_OPT_HELD_BYTES, (int64_t)version->size);

	/* Its seal: of the whole region for a loop's head, which waits for it. */
	(void)vm_jit_seal(heap, why == VM_JIT_HOT_LOOP);

	/* What the tools see of it, and the calls placed. */
	vm_jit_observe_opt_placed(heap, code, version);
	jit->counts.call_near += calls.site_count;
	jit->counts.call_far += lowered->far_calls;

	/* Succeeded: the version is placed. */
	*made = version;
	return VM_JIT_OPT_BUILT;
}

/* Says how a making ended that a function failed with an error. */
static int
opt_run_failed(
	const struct vm_jit_heap *jit,
	int error)
{
	/* The region failed for good and the compilers are off. */
	if (jit->mode == VM_JIT_MODE_OFF)
		return VM_JIT_OPT_BUILT_OFF;

	switch (error) {
	case ENOMEM:
	case ENOSPC:
	case EAGAIN:
		return VM_JIT_OPT_BUILT_SHORT;
	case E2BIG:
	case EFBIG:
		return VM_JIT_OPT_BUILT_SIZE;
	default:
		return VM_JIT_OPT_BUILT_BUG;
	}
}

/*
 * Checks a flow when the configuration asks.  Returns 0 when something is
 * wrong, else 1: a check without memory is counted and goes on.
 */
static int
opt_run_check_flow(
	struct vm_jit_heap *jit,
	const struct vm_jit_flow *flow)
{
	struct vm_jit_ir_report report;
	int error;

	if (jit->config.verify_ir == 0U)
		return 1;

	memset(&report, 0, sizeof(report));
	error = vm_jit_flow_verify(flow, &report);
	if (error != 0) {
		jit->counts.ir_fail++;
		return 1;
	}
	if (report.total == 0U)
		return 1;

	opt_run_violated(jit, &report, VM_JIT_IR_NONE);
	return 0;
}

/*
 * Checks and walks the graph the builder makes of an instruction without
 * types when the configuration asks, and throws it away.  Returns 0 when
 * something is wrong, else 1: a graph it cannot make is left to the
 * specialized build, and a check without memory is counted and goes on.
 */
static int
opt_run_check_entry(
	struct vm_jit_heap *jit,
	struct vm_jit_flow *flow,
	uint32_t pc,
	uint32_t kind)
{
	struct vm_jit_ir graph;
	struct vm_jit_ir_report report;
	struct vm_jit_counts *counts;
	int error;

	if (jit->config.verify_ir == 0U)
		return 1;
	error = vm_jit_ir_build(&graph, flow, pc, kind, NULL);
	if (error != 0)
		return 1;

	/* The structure, then the walk, which needs it whole. */
	counts = &jit->counts;
	memset(&report, 0, sizeof(report));
	error = vm_jit_ir_verify(&graph, &report);
	if (error == 0 && report.total == 0U)
		error = vm_jit_ir_walk(&graph, &report);
	vm_jit_ir_release(&graph);
	if (error != 0) {
		counts->ir_fail++;
		return 1;
	}

	/* The edges the walk did not go along, and the graph with the most. */
	if (report.unwalked != 0U) {
		counts->ir_unwalked += report.unwalked;
		counts->ir_unwalked_graph++;
		if (report.unwalked > counts->ir_unwalked_max)
			counts->ir_unwalked_max = report.unwalked;
	}

	if (report.total == 0U)
		return 1;
	opt_run_violated(jit, &report, pc);
	return 0;
}

/*
 * Checks a specialized graph when the configuration asks: 0 when it is wrong,
 * else 1.  It is checked by its structure only, not walked: the walk follows
 * the instructions beside the builder's plain graph, each register's value
 * being the node the builder made, while specialization adds conversions and
 * typed operations, so the walk would fault a right graph.  The plain graph
 * of the same entry is walked before (opt_run_check_entry).
 */
static int
opt_run_check_graph(
	struct vm_jit_heap *jit,
	const struct vm_jit_ir *graph)
{
	struct vm_jit_ir_report report;
	int error;

	if (jit->config.verify_ir == 0U)
		return 1;

	memset(&report, 0, sizeof(report));
	error = vm_jit_ir_verify(graph, &report);
	if (error != 0) {
		jit->counts.ir_fail++;
		return 1;
	}
	if (report.total == 0U)
		return 1;

	opt_run_violated(jit, &report, graph->entry_pc);
	return 0;
}

/* Counts what the checks found wrong and says the first of it. */
static void
opt_run_violated(
	struct vm_jit_heap *jit,
	const struct vm_jit_ir_report *report,
	uint32_t pc)
{
	jit->counts.ir_violation += report->total;
	jit->counts.dirty = 1;
	(void)fprintf(stderr, "js: jit: wrong graph of entry %u: rule %u at block %u node %u pc %u\n", (unsigned)pc,
		      (unsigned)report->rule, (unsigned)report->block, (unsigned)report->node, (unsigned)report->pc);
}

/*
 * Puts into each exit of a plan what the unit's record of its instruction has
 * now, which is what the graph's copy of the record had: nothing has run in
 * between.
 */
static void
opt_run_note_seen(
	const struct vm_code *code,
	struct vm_jit_opt_plan *plan)
{
	const struct vm_jit_feedback *feedback;
	struct vm_jit_opt_exit *record;
	uint32_t exit;

	/* A unit with no record had nothing seen. */
	feedback = NULL;
	if (code->jit != NULL)
		feedback = code->jit->feedback;

	/* Each exit's instruction. */
	for (exit = 0; exit < plan->exits.count; exit++) {
		record = wb_vector_at(&plan->exits, exit);
		record->seen = (uint8_t)vm_jit_feedback_bits(feedback, record->pc);
	}
}

/*
 * Marks one in BROWSER_JIT_STRESS_EXIT's N of a plan's exits of operations as
 * forced, chosen by the seed, the exit's instruction, the node's op and the
 * number of the row's version; none after VM_JIT_OPT_STRESS_BUILDS_MAX of
 * them, so that some versions run without the stress.
 */
static void
opt_run_stress(
	const struct vm_jit_config *config,
	const struct vm_jit_ir *graph,
	struct vm_jit_opt_plan *plan,
	const struct vm_jit_opt_entry *row,
	uint8_t *stress)
{
	struct vm_jit_opt_exit *record;
	uint32_t builds;
	uint32_t node;
	uint32_t exit;
	uint32_t mixed;

	if (config->stress_exit == 0U || row->stress_builds >= VM_JIT_OPT_STRESS_BUILDS_MAX)
		return;

	builds = (uint32_t)row->rebuilds + (uint32_t)row->stress_builds;
	for (node = 0; node < plan->node_count; node++) {
		exit = plan->nodes[node].exit;
		if (exit == VM_JIT_OPT_NONE)
			continue;
		record = wb_vector_at(&plan->exits, exit);
		if (record->why != VM_JIT_OPT_WHY_OPERATION)
			continue;
		mixed = opt_run_mix(config->stress_seed, record->pc, graph->nodes[node].op, builds);
		if (mixed % config->stress_exit != 0U)
			continue;
		record->forced = 1;
		record->why = VM_JIT_OPT_WHY_STRESS;
		*stress = 1;
	}
}

/* Mixes what picks the stress's nodes. */
static uint32_t
opt_run_mix(
	uint32_t seed,
	uint32_t pc,
	uint32_t op,
	uint32_t builds)
{
	uint32_t mixed;

	mixed = seed * OPT_RUN_MIX + pc;
	mixed ^= mixed >> OPT_RUN_SHIFT;
	mixed = mixed * OPT_RUN_MIX + op;
	mixed ^= mixed >> OPT_RUN_SHIFT;
	return mixed * OPT_RUN_MIX + builds;
}

/*
 * Looks after the seal of the version pc's row waits for.  A loop's head has
 * the region sealed whole at once.  A hot at a call counts a miss of unsealed
 * code, as the dispatcher counts one for baseline code (enough of them seal
 * the region): a function with no loop would else not enter its version
 * before the region is sealed for another reason.
 */
static void
opt_run_await_seal(
	struct vm_heap *heap,
	struct vm_jit_versions *versions,
	uint32_t pc,
	unsigned why)
{
	struct vm_jit_opt_entry *row;
	int sealed;

	row = vm_jit_opt_find(versions, pc);
	if (row == NULL || row->state != VM_JIT_OPT_READY || row->version->sealed != 0U)
		return;
	sealed = vm_jit_region_sealed(&heap->jit.region, row->version->code, row->version->size);
	if (sealed)
		return;

	/* At once for a loop, which waits in the interpreter; counted else. */
	if (why == VM_JIT_HOT_LOOP)
		(void)vm_jit_seal(heap, 1);
	else
		vm_jit_note_unsealed(heap);
}

#endif
