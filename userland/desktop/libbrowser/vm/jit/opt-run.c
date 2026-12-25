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
 * calls, loop heads and returns alike; every other instruction and every exit
 * of a version runs on in the baseline code and the step.
 *
 * A version whose operations would not take their operands too often is given
 * up and made again, with a longer wait each time and no more after
 * VM_JIT_OPT_REBUILDS_MAX.  A unit the compiler does not take is never looked
 * at again; a row whose graph is too large is refused; one that found no
 * memory waits, longer each time.
 *
 * A version given up, or one whose row the region's flush takes, is only
 * freed with the machine code of the region (vm_jit_opt_dropped) or with the
 * unit: a frame outside may still run in it.
 *
 * The budget every path of a hot sets is at least 1.  With it, a loop's head
 * the step runs after an exit passes its instruction without another hot,
 * so a run that leaves a version always goes on, even when the version's
 * first loop head asks to end again and again.
 *
 * The steps of the rows' states and of the budget write no machine code and
 * read no heap; the tests call them alone.
 */

#include "vm/jit/opt.h"
#include "vm/jit/baseline.h"
#include "vm/jit/ir.h"
#include "vm/jit/jit.h"
#include "vm/jit/masm.h"
#include "vm/bytecode.h"
#include "vm/internal.h"
#include "vm/interpreter-run.h"
#include "base/base.h"
#include "base/os-system.h"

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
static void opt_run_refresh(const struct vm_jit_region *region, struct vm_jit_versions *versions);
static void opt_run_budget(const struct vm_jit_heap *jit, struct vm_code *code, struct vm_jit_code *state);
static void opt_run_abandon(struct vm_jit_heap *jit, struct vm_jit_code *state, const struct vm_jit_opt *version);
static void opt_run_note_exit(struct vm_jit_counts *counts, int outcome, int stress);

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

	/* The code's own: made again after a longer wait, then never. */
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

	/* Nothing is made of the unit any more. */
	if (mode != VM_JIT_MODE_OPT || (flags & VM_JIT_OPT_DISABLED) != 0U)
		return INT32_MAX;

	if (versions != NULL) {
		/* A version to enter is looked for soon; one not yet sealed after a call's budget. */
		counting = 0;
		waiting = 0;
		for (index = 0; index < versions->count; index++) {
			row = &versions->entries[index];
			if (row->state == VM_JIT_OPT_COUNTING)
				counting = 1;
			if (row->state != VM_JIT_OPT_READY)
				continue;
			if (row->version->sealed != 0U)
				return 1;
			waiting = 1;
		}
		if (waiting) {
			if (rules->weight > 1)
				return rules->weight;
			return 1;
		}

		/* Every row refused and no room for another. */
		if (versions->count >= VM_JIT_OPT_ENTRIES_MAX && !counting)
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

	/* What the exit does to the rows. */
	jit = &run->realm->heap->jit;
	record = &version->exits[exit];
	vm_jit_opt_rules_make(&rules, jit);
	outcome = vm_jit_opt_exited(&rules, state->versions, version, record);
	opt_run_note_exit(&jit->counts, outcome, record->why == VM_JIT_OPT_WHY_STRESS);

	/* A version given up: its code is dead, and the unit's budget follows the rows. */
	if (outcome != VM_JIT_OPT_EXIT_REBUILD && outcome != VM_JIT_OPT_EXIT_REFUSED)
		return;
	opt_run_abandon(jit, state, version);
	opt_run_budget(jit, run->code, state);
}

/* Frees a list of versions. */
static void
opt_run_give_back(
	struct vm_jit_opt *first)
{
	struct vm_jit_opt *version;
	struct vm_jit_opt *next;

	for (version = first; version != NULL; version = next) {
		next = version->next;
		vm_jit_opt_free(version);
	}
}

/* Notes in the rows' versions the seals that came since they were placed. */
static void
opt_run_refresh(
	const struct vm_jit_region *region,
	struct vm_jit_versions *versions)
{
	struct vm_jit_opt *version;
	uint32_t index;
	int sealed;

	for (index = 0; index < versions->count; index++) {
		if (versions->entries[index].state != VM_JIT_OPT_READY)
			continue;
		version = versions->entries[index].version;
		if (version->sealed != 0U)
			continue;
		sealed = vm_jit_region_sealed(region, version->code, version->size);
		if (sealed)
			version->sealed = 1;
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
		opt_run_refresh(&jit->region, state->versions);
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
	/* Code of an old generation is gone with it. */
	if (state->generation != jit->region.generation || state->code_bytes < version->size)
		return;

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
