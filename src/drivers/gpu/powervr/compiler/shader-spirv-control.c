/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SPIR-V reader's control flow: inlined calls (returning from
 * anywhere), structured selections, switches (broken out of from
 * anywhere inside them) and loops, the edges between blocks and their
 * phis.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "drivers/gpu/powervr/compiler/shader.h"
#include "drivers/gpu/powervr/compiler/shader-ir.h"
#include "drivers/gpu/powervr/compiler/shader-private.h"
#include "drivers/gpu/powervr/compiler/shader-spirv.h"

/*
 * The ifs a region keeps open after constructs inside which lanes
 * returned or broke out of a switch: each keeps the rest of the region
 * from the lanes whose flag is true.  A region sees at most two flags
 * (the function's return and its innermost switch's break), and keeps
 * one if open for each.
 */
struct region_guards {
	uint32_t count;
	uint32_t flags[2];
};

static int keep_returned(struct shader_spirv_reader *reader, uint32_t value);
static void guard_open(struct shader_spirv_reader *reader, struct region_guards *guards, uint32_t flag);
static void after_return(struct shader_spirv_reader *reader, struct region_guards *guards, uint32_t ends);
static uint32_t switch_breaks(struct shader_spirv_reader *reader);
static void after_break(struct shader_spirv_reader *reader, struct region_guards *guards, uint32_t ends);
static int reader_region(struct shader_spirv_reader *reader, uint32_t start, uint32_t stop, uint32_t through_first, uint32_t *returned);
static int region_walk(struct shader_spirv_reader *reader, uint32_t start, uint32_t stop, uint32_t through_first, uint32_t *returned, struct region_guards *guards, uint32_t *where);
static int reader_switch(struct shader_spirv_reader *reader, uint32_t block, const uint32_t *words, uint32_t length, uint32_t merge);
static int switch_cases(struct shader_spirv_reader *reader, uint32_t block, const uint32_t *words, uint32_t length, uint32_t merge);
static int reader_loop(struct shader_spirv_reader *reader, uint32_t header);
static int reader_arm(struct shader_spirv_reader *reader, uint32_t from, uint32_t target, uint32_t merge);
static int reader_edge(struct shader_spirv_reader *reader, uint32_t from, uint32_t target);
static int switch_exit(struct shader_spirv_reader *reader, uint32_t target, uint32_t *breaks);
static int reader_exits(struct shader_spirv_reader *reader, uint32_t target, uint32_t *exits);
static int reader_exit(struct shader_spirv_reader *reader, uint32_t target, uint32_t *exited);
static int reader_phi_moves(struct shader_spirv_reader *reader, uint32_t from, uint32_t target);
static int reader_block_body(struct shader_spirv_reader *reader, uint32_t label, uint32_t *terminator);
static int reader_kill_only(struct shader_spirv_reader *reader, uint32_t label);

/*
 * Inlines one function: its parameters are already bound; its blocks
 * are walked from the first; its return value lands in result.
 */
int
shader_spirv_reader_function(
	struct shader_spirv_reader *reader,
	uint32_t function,
	uint32_t *result)
{
	uint32_t at;
	uint32_t length;
	uint32_t opcode;
	uint32_t first_label;
	uint32_t returned;
	uint32_t saved_loops;
	uint32_t saved_base;
	uint32_t saved_flag;
	uint32_t saved_value;
	uint32_t saved_words;
	uint32_t saved_nested;
	uint32_t call_depth;
	uint32_t returns;
	uint32_t slot;
	uint32_t slot_words;
	int error;

	/* Refuses calls nested deeper than the reader allows. */
	if (reader->calls >= SHADER_SPIRV_CALLS)
		return ENOTSUP;
	if (function >= reader->bound || reader->ids[function].kind != ID_FUNCTION)
		return EINVAL;

	/* Finds the first block past the function and its parameters, and counts its returns. */
	at = reader->ids[function].word;
	first_label = 0;
	returns = 0;
	while (at < reader->count) {
		length = reader->words[at] >> 16;
		opcode = reader->words[at] & 0xffffU;
		if (length == 0)
			return EINVAL;
		if (opcode == OP_LABEL && first_label == 0)
			first_label = reader->words[at + 1];
		if (opcode == OP_RETURN || opcode == OP_RETURN_VALUE)
			returns++;
		if (opcode == OP_FUNCTION_END)
			break;
		at += length;
	}
	if (first_label == 0)
		return EINVAL;

	/*
	 * Walks the function's blocks; its loops and its returns from inside
	 * a construct are its own (the caller's constructs do not see them).
	 * A function with more than one return may return from inside a
	 * selection or a loop: its flag starts false.
	 */
	reader->calls++;
	saved_loops = reader->loop_count;
	saved_base = reader->loop_base;
	saved_flag = reader->return_flag;
	saved_value = reader->return_value;
	saved_words = reader->return_words;
	saved_nested = reader->nested_returns;
	reader->loop_base = reader->loop_count;
	reader->return_flag = 0;
	reader->return_value = 0;
	reader->return_words = 0;
	if (returns > 1) {
		struct powervr_ir_operand zero;

		reader->return_flag = shader_spirv_new_value(reader, 1);
		zero = shader_spirv_constant_operand(0);
		shader_spirv_emit(reader, POWERVR_IR_MOVE, reader->return_flag, &zero, NULL, NULL, 0, 0);
	}

	/*
	 * A call inside another function takes more of the stack than a
	 * region does: it counts as more levels while it is walked.
	 */
	call_depth = 0;
	if (reader->calls > 1U)
		call_depth = SHADER_SPIRV_CALL_DEPTH;
	reader->depth += call_depth;
	returned = 0;
	error = reader_region(reader, first_label, 0, 0, &returned);
	reader->depth -= call_depth;
	slot = reader->return_value;
	slot_words = reader->return_words;
	reader->loop_count = saved_loops;
	reader->loop_base = saved_base;
	reader->return_flag = saved_flag;
	reader->return_value = saved_value;
	reader->return_words = saved_words;
	reader->nested_returns = saved_nested;
	reader->calls--;
	if (error != 0)
		return error;

	/* Refuses a function that does not end by returning. */
	if (returned == 0)
		return ENOTSUP;

	/*
	 * Succeeded: the function's result id, if it returns a value; or,
	 * for a function that may return from inside a construct, the values
	 * every return leaves its result in.
	 */
	*result = reader->returned;
	reader->result_value = slot;
	reader->result_words = slot_words;
	return 0;
}

/* Moves a returned id's words into the values the function's result is kept in (made on the first return). */
static int
keep_returned(
	struct shader_spirv_reader *reader,
	uint32_t value)
{
	struct powervr_ir_operand *operands;
	uint32_t count;
	uint32_t index;
	int error;

	/* The words, and the values for them. */
	error = shader_spirv_id_operands(reader, value, &operands, &count);
	if (error != 0)
		return error;
	if (reader->return_value == 0) {
		reader->return_value = shader_spirv_new_value(reader, 1);
		for (index = 1; index < count; index++)
			(void)shader_spirv_new_value(reader, 1);
		reader->return_words = count;
	}
	if (count != reader->return_words)
		return EINVAL;

	/* Each word moved. */
	for (index = 0; index < count; index++)
		shader_spirv_emit(reader, POWERVR_IR_MOVE, reader->return_value + index, &operands[index], NULL, NULL, 0, 0);

	/* Reports what the moves came to. */
	return reader->error;
}

/*
 * Opens a guard of a region: the rest of it runs only where the flag is
 * false.  The flag only ever turns true while the region runs, so a
 * guard already open on it is closed first and opened again (with the
 * one opened after it, if any): a region keeps one guard per flag, and
 * its ifs do not nest deeper with each construct.
 */
static void
guard_open(
	struct shader_spirv_reader *reader,
	struct region_guards *guards,
	uint32_t flag)
{
	struct powervr_ir_operand value;
	struct powervr_ir_operand all_ones;
	struct powervr_ir_operand going;
	uint32_t flags[2];
	uint32_t count;
	uint32_t index;

	/* Finds the guard already open on the flag, if any. */
	for (index = 0; index < guards->count; index++) {
		/* Stops at the flag's guard. */
		if (guards->flags[index] == flag)
			break;
	}

	/* Closes the guards from that one inward, keeping the other flags to open again. */
	count = 0;
	while (index < guards->count) {
		shader_spirv_emit(reader, POWERVR_IR_END_IF, 0, NULL, NULL, NULL, 0, 0);
		guards->count--;

		/* Another flag's guard opens again after the flag's. */
		if (guards->flags[guards->count] != flag)
			flags[count++] = guards->flags[guards->count];
	}

	/* Refuses a third flag (a region sees two at most). */
	if (guards->count + count + 1U > 2U) {
		if (reader->error == 0)
			reader->error = ENOTSUP;
		return;
	}

	/* The flag's guard, then the ones closed for it, as they were. */
	flags[count++] = flag;
	while (count != 0) {
		count--;
		value = shader_spirv_value_operand(flags[count], 0);
		all_ones = shader_spirv_constant_operand(TRUE_WORD);
		going = shader_spirv_emit_value(reader, POWERVR_IR_BIT_XOR, &value, &all_ones, NULL);
		shader_spirv_emit(reader, POWERVR_IR_IF, 0, &going, NULL, NULL, 0, 0);
		guards->flags[guards->count++] = flags[count];
	}
}

/*
 * After a construct inside which the function returned: inside one of
 * the function's loops, the lanes that returned break out of it too;
 * outside, the rest of the region runs only where the function has not
 * returned (nothing when the region ends right after the construct).
 */
static void
after_return(
	struct shader_spirv_reader *reader,
	struct region_guards *guards,
	uint32_t ends)
{
	struct powervr_ir_operand flag;

	/* Inside a loop, the lanes that returned leave it. */
	if (reader->loop_count != reader->loop_base) {
		flag = shader_spirv_value_operand(reader->return_flag, 0);
		shader_spirv_emit(reader, POWERVR_IR_IF, 0, &flag, NULL, NULL, 0, 0);
		shader_spirv_emit(reader, POWERVR_IR_BREAK, 0, NULL, NULL, NULL, 0, 0);
		shader_spirv_emit(reader, POWERVR_IR_END_IF, 0, NULL, NULL, NULL, 0, 0);
		return;
	}

	/* Outside, the rest of the region is guarded, if there is a rest. */
	if (ends == 0)
		guard_open(reader, guards, reader->return_flag);
}

/*
 * How many breaks out to the innermost switch's merge there have been
 * (0 outside a switch), so a construct can tell whether one happened
 * inside it.
 */
static uint32_t
switch_breaks(
	struct shader_spirv_reader *reader)
{
	/* Outside a switch, none. */
	if (reader->switch_count == 0)
		return 0;

	/* The innermost switch's count. */
	return reader->switches[reader->switch_count - 1U].breaks;
}

/*
 * After a construct inside which lanes broke out to the innermost
 * switch's merge: the rest of the region runs only where they did not
 * (nothing when the region ends right after the construct; it ends at
 * that merge at the latest, closing the guard).
 */
static void
after_break(
	struct shader_spirv_reader *reader,
	struct region_guards *guards,
	uint32_t ends)
{
	/* The rest of the region is guarded, if there is a rest. */
	if (ends == 0)
		guard_open(reader, guards, reader->switches[reader->switch_count - 1U].flag);
}

/*
 * Walks blocks in a straight line from start until a branch reaches
 * stop.  A loop header is walked as its whole loop; a selection as its
 * if; a branch to the innermost loop's merge or continue target, or to
 * the innermost switch's merge, that is not the stop is a break or
 * continue.  Through_first walks the first block even when it is the
 * stop (a loop whose header continues itself).
 */
static int
reader_region(
	struct shader_spirv_reader *reader,
	uint32_t start,
	uint32_t stop,
	uint32_t through_first,
	uint32_t *returned)
{
	struct region_guards guards;
	uint32_t where;
	int error;

	/*
	 * Refuses regions nested deeper than the reader allows: each one is
	 * a level of the reader's recursion, on the kernel stack.
	 */
	if (reader->depth >= SHADER_SPIRV_DEPTH)
		return ENOTSUP;

	/* The blocks, then the ends of the guards that kept the rest from lanes that returned or broke out. */
	reader->depth++;
	guards.count = 0;
	where = 0;
	error = region_walk(reader, start, stop, through_first, returned, &guards, &where);
	while (guards.count != 0) {
		shader_spirv_emit(reader, POWERVR_IR_END_IF, 0, NULL, NULL, NULL, 0, 0);
		guards.count--;
	}
	reader->depth--;

	/* A refusal no deeper region placed is the terminator of the block the walk was at. */
	if (error == ENOTSUP && reader->refused == 0)
		reader->refused = where;
	if (error != 0)
		return error;

	/* Reports what the region came to. */
	return reader->error;
}

/*
 * Walks the blocks of a region (reader_region), keeping the guards it
 * opens; where is the word of the terminator it is taking.
 */
static int
region_walk(
	struct shader_spirv_reader *reader,
	uint32_t start,
	uint32_t stop,
	uint32_t through_first,
	uint32_t *returned,
	struct region_guards *guards,
	uint32_t *where)
{
	const uint32_t *words;
	struct powervr_ir_operand condition;
	struct powervr_ir_operand discard;
	struct powervr_ir_operand all_ones;
	struct shader_spirv_id *label;
	uint32_t block;
	uint32_t at;
	uint32_t length;
	uint32_t opcode;
	uint32_t merge;
	uint32_t exited_true;
	uint32_t exited_false;
	uint32_t value;
	int killed_true;
	int killed_false;
	uint32_t first;
	uint32_t nested;
	uint32_t broken;
	int error;

	/* Each block in turn. */
	block = start;
	first = through_first;
	for (;;) {
		/* The region ends where a branch reaches its stop. */
		if (block == stop && first == 0)
			return 0;
		first = 0;
		if (block >= reader->bound || reader->ids[block].kind != ID_LABEL)
			return EINVAL;
		label = &reader->ids[block];

		/* A loop header not yet entered is its whole loop, after which the merge follows. */
		if ((label->flags & FLAG_LOOP) != 0 && (label->flags & FLAG_ENTERED) == 0) {
			nested = reader->nested_returns;
			error = reader_loop(reader, block);
			if (error != 0)
				return error;

			/* The lanes that returned inside the loop skip the rest. */
			if (reader->nested_returns != nested)
				after_return(reader, guards, 0);
			block = label->merge;
			continue;
		}

		/* The block's instructions up to its terminator. */
		error = reader_block_body(reader, block, &at);
		if (error != 0)
			return error;
		words = &reader->words[at];
		length = words[0] >> 16;
		opcode = words[0] & 0xffffU;
		*where = at;

		/* The terminator decides what follows. */
		if (opcode == OP_BRANCH) {
			/* An edge to the stop ends the region; an exit ends it too. */
			if (length < 2)
				return EINVAL;
			error = reader_phi_moves(reader, block, words[1]);
			if (error != 0)
				return error;
			if (words[1] == stop)
				return 0;
			error = reader_exit(reader, words[1], &exited_true);
			if (error != 0)
				return error;
			if (exited_true != 0)
				return 0;
			block = words[1];
		} else if (opcode == OP_BRANCH_CONDITIONAL) {
			/* The condition word. */
			if (length < 4)
				return EINVAL;
			error = shader_spirv_operand_word(reader, words[1], 0, &condition);
			if (error != 0)
				return error;
			merge = label->merge;
			if ((label->flags & FLAG_LOOP) != 0)
				merge = 0;

			/*
			 * A selection whose one arm only kills and whose other arm is
			 * the merge: the discard is selected, without branches (a
			 * fragment shader's alpha test, which every fragment runs).
			 */
			killed_true = 0;
			killed_false = 0;
			if (merge != 0 && reader->discard != 0 && words[3] == merge)
				killed_true = reader_kill_only(reader, words[2]);
			if (merge != 0 && reader->discard != 0 && words[2] == merge)
				killed_false = reader_kill_only(reader, words[3]);
			if (killed_true != 0 || killed_false != 0) {
				discard = shader_spirv_value_operand(reader->discard, 0);
				all_ones = shader_spirv_constant_operand(UINT32_MAX);
				if (killed_true != 0) {
					shader_spirv_emit(reader, POWERVR_IR_SELECT, reader->discard, &condition, &all_ones, &discard, 0, 0);
				} else {
					shader_spirv_emit(reader, POWERVR_IR_SELECT, reader->discard, &condition, &discard, &all_ones, 0, 0);
				}
				error = reader_phi_moves(reader, block, merge);
				if (error != 0)
					return error;
				if (merge == stop)
					return reader->error;
				block = merge;
			} else if (merge != 0) {
				/* A selection: an if over the two arms, then the merge. */
				nested = reader->nested_returns;
				broken = switch_breaks(reader);
				shader_spirv_emit(reader, POWERVR_IR_IF, 0, &condition, NULL, NULL, 0, 0);
				error = reader_arm(reader, block, words[2], merge);
				if (error != 0)
					return error;
				shader_spirv_emit(reader, POWERVR_IR_ELSE, 0, NULL, NULL, NULL, 0, 0);
				error = reader_arm(reader, block, words[3], merge);
				if (error != 0)
					return error;
				shader_spirv_emit(reader, POWERVR_IR_END_IF, 0, NULL, NULL, NULL, 0, 0);

				/* The lanes that returned or broke out inside the if skip the rest. */
				if (reader->nested_returns != nested)
					after_return(reader, guards, merge == stop);
				if (switch_breaks(reader) != broken)
					after_break(reader, guards, merge == stop);

				/* The region ends at the merge, or goes on there. */
				if (merge == stop)
					return reader->error;
				block = merge;
			} else {
				/*
				 * A conditional exit from a loop or a switch: the exiting
				 * arm in an if, the other one goes on (where no lane broke
				 * out of a switch).
				 */
				broken = switch_breaks(reader);
				error = reader_exits(reader, words[2], &exited_true);
				if (error != 0)
					return error;
				error = reader_exits(reader, words[3], &exited_false);
				if (error != 0)
					return error;

				/* Refuses a branch neither of whose targets leaves. */
				if (exited_true == 0 && exited_false == 0)
					return ENOTSUP;
				if (exited_true != 0 && exited_false != 0) {
					shader_spirv_emit(reader, POWERVR_IR_IF, 0, &condition, NULL, NULL, 0, 0);
					error = reader_edge(reader, block, words[2]);
					if (error != 0)
						return error;
					shader_spirv_emit(reader, POWERVR_IR_ELSE, 0, NULL, NULL, NULL, 0, 0);
					error = reader_edge(reader, block, words[3]);
					if (error != 0)
						return error;
					shader_spirv_emit(reader, POWERVR_IR_END_IF, 0, NULL, NULL, NULL, 0, 0);
					return reader->error;
				}
				shader_spirv_emit(reader, POWERVR_IR_IF, 0, &condition, NULL, NULL, 0, 0);
				if (exited_true != 0) {
					error = reader_edge(reader, block, words[2]);
					if (error != 0)
						return error;
					shader_spirv_emit(reader, POWERVR_IR_END_IF, 0, NULL, NULL, NULL, 0, 0);
					error = reader_phi_moves(reader, block, words[3]);
					if (error != 0)
						return error;
					block = words[3];
				} else {
					shader_spirv_emit(reader, POWERVR_IR_ELSE, 0, NULL, NULL, NULL, 0, 0);
					error = reader_edge(reader, block, words[3]);
					if (error != 0)
						return error;
					shader_spirv_emit(reader, POWERVR_IR_END_IF, 0, NULL, NULL, NULL, 0, 0);
					error = reader_phi_moves(reader, block, words[2]);
					if (error != 0)
						return error;
					block = words[2];
				}

				/* The lanes that broke out of a switch skip the rest; the region ends at the stop. */
				if (switch_breaks(reader) != broken)
					after_break(reader, guards, block == stop);
				if (block == stop)
					return reader->error;
			}
		} else if (opcode == OP_KILL || opcode == OP_TERMINATE_INVOCATION) {
			/*
			 * A kill of a fragment shader: the discard is set and the
			 * fragment goes on as a demoted one (its outputs are
			 * dropped by the feedback at the end).  Its arm ends here;
			 * at the outermost level the function returns.
			 *
			 * Procedure referenced:
			 * Mesa 26.2.5 src/imagination/pco/pco_nir.c
			 * (discard_is_demote, nir_lower_terminate_to_demote) and
			 * pco_nir_pvfio.c (lower_isp_fb: a demote stores true to
			 * the discard).
			 */
			if (reader->discard == 0 && reader->stage != POWERVR_SHADER_FRAGMENT)
				return ENOTSUP;
			if (reader->discard != 0) {
				condition = shader_spirv_constant_operand(UINT32_MAX);
				shader_spirv_emit(reader, POWERVR_IR_MOVE, reader->discard, &condition, NULL, NULL, 0, 0);
			}
			if (stop == 0 && reader->loop_count == reader->loop_base) {
				reader->returned = 0;
				*returned = 1;
			}
			return reader->error;
		} else if (opcode == OP_RETURN || opcode == OP_RETURN_VALUE) {
			/*
			 * A return from the function's outermost level ends it; one
			 * from inside a selection or a loop sets the flag (and
			 * breaks out of the loop), its result kept where every
			 * return leaves it.
			 */
			value = 0;
			if (opcode == OP_RETURN_VALUE) {
				if (length < 2)
					return EINVAL;
				value = words[1];
			}
			if ((reader->loop_count != reader->loop_base || stop != 0) && reader->return_flag == 0)
				return ENOTSUP;
			if (reader->return_flag != 0 && value != 0) {
				error = keep_returned(reader, value);
				if (error != 0)
					return error;
			}
			if (reader->loop_count != reader->loop_base || stop != 0) {
				all_ones = shader_spirv_constant_operand(TRUE_WORD);
				shader_spirv_emit(reader, POWERVR_IR_MOVE, reader->return_flag, &all_ones, NULL, NULL, 0, 0);
				if (reader->loop_count != reader->loop_base)
					shader_spirv_emit(reader, POWERVR_IR_BREAK, 0, NULL, NULL, NULL, 0, 0);
				reader->nested_returns++;
				return reader->error;
			}
			reader->returned = value;
			*returned = 1;
			return reader->error;
		} else if (opcode == OP_UNREACHABLE) {
			/* No lane gets here: the region ends (the function, at its outermost level). */
			if (stop == 0 && reader->loop_count == reader->loop_base) {
				reader->returned = 0;
				*returned = 1;
			}
			return reader->error;
		} else if (opcode == OP_SWITCH) {
			/* A switch: an if for each case, the default in the last else, then the merge (its breaks end inside it). */
			merge = label->merge;
			if (merge == 0 || (label->flags & FLAG_LOOP) != 0)
				return ENOTSUP;
			nested = reader->nested_returns;
			error = reader_switch(reader, block, words, length, merge);
			if (error != 0)
				return error;

			/* The lanes that returned inside the switch skip the rest. */
			if (reader->nested_returns != nested)
				after_return(reader, guards, merge == stop);

			/* The region ends at the merge, or goes on there. */
			if (merge == stop)
				return reader->error;
			block = merge;
		} else {
			/* Anything else is outside the subset. */
			if (reader->refused == 0)
				reader->refused = at;
			return ENOTSUP;
		}

		/* Stops on an emission error. */
		if (reader->error != 0)
			return reader->error;
	}
}

/*
 * Walks a switch inside which branches to its merge from inside a
 * construct are breaks: each marks its lanes in the switch's flag,
 * which starts false, and the rest of every construct around the break
 * runs only where the flag is false (as after a return from inside a
 * construct, but only up to the merge).  An optimizer that merges a
 * function's returns writes an early return so: the body in a switch
 * with only a default, the return a branch to its merge.
 */
static int
reader_switch(
	struct shader_spirv_reader *reader,
	uint32_t block,
	const uint32_t *words,
	uint32_t length,
	uint32_t merge)
{
	struct shader_spirv_switch *opened;
	struct powervr_ir_operand zero;
	int error;

	/* Refuses switches nested deeper than the reader allows. */
	if (reader->switch_count >= SHADER_SPIRV_SWITCHES)
		return ENOTSUP;

	/* Opens the switch, no lane broken out of it yet. */
	opened = &reader->switches[reader->switch_count++];
	opened->merge = merge;
	opened->flag = shader_spirv_new_value(reader, 1);
	opened->loops = reader->loop_count;
	opened->breaks = 0;
	zero = shader_spirv_constant_operand(0);
	shader_spirv_emit(reader, POWERVR_IR_MOVE, opened->flag, &zero, NULL, NULL, 0, 0);

	/* The cases, then the switch closes. */
	error = switch_cases(reader, block, words, length, merge);
	reader->switch_count--;
	return error;
}

/*
 * Walks a switch's cases: for each case target in turn an if of the
 * selector equal to any of its literals, the target's blocks to the
 * merge in it (a case that falls through walks the next one's blocks
 * too), and the default in the last else.  Only 32-bit selectors.
 */
static int
switch_cases(
	struct shader_spirv_reader *reader,
	uint32_t block,
	const uint32_t *words,
	uint32_t length,
	uint32_t merge)
{
	struct powervr_ir_operand selector;
	struct powervr_ir_operand condition;
	struct powervr_ir_operand test;
	struct powervr_ir_operand literal;
	uint32_t target;
	uint32_t pair;
	uint32_t other;
	uint32_t seen;
	uint32_t ifs;
	int error;

	/* The selector, and the pairs of a literal and a target after the default. */
	if (length < 3 || (length - 3U) % 2U != 0)
		return ENOTSUP;
	error = shader_spirv_operand_word(reader, words[1], 0, &selector);
	if (error != 0)
		return error;
	selector = shader_spirv_plain(reader, selector);

	/* Each target that is not the default, the first time it comes. */
	ifs = 0;
	for (pair = 3; pair + 1U < length; pair += 2) {
		target = words[pair + 1U];
		if (target == words[2])
			continue;
		seen = 0;
		for (other = 3; other < pair; other += 2) {
			if (words[other + 1U] == target)
				seen = 1;
		}
		if (seen != 0)
			continue;

		/* Its literals' tests, joined. */
		condition = shader_spirv_constant_operand(0);
		for (other = pair; other + 1U < length; other += 2) {
			if (words[other + 1U] != target)
				continue;
			literal = shader_spirv_constant_operand(words[other]);
			test = shader_spirv_emit_value(reader, POWERVR_IR_INTEGER_EQUAL, &selector, &literal, NULL);
			condition = shader_spirv_emit_value(reader, POWERVR_IR_BIT_OR, &condition, &test, NULL);
		}

		/* The case in an if, the rest in its else. */
		shader_spirv_emit(reader, POWERVR_IR_IF, 0, &condition, NULL, NULL, 0, 0);
		error = reader_arm(reader, block, target, merge);
		if (error != 0)
			return error;
		shader_spirv_emit(reader, POWERVR_IR_ELSE, 0, NULL, NULL, NULL, 0, 0);
		ifs++;
	}

	/* The default, then the ends of the ifs. */
	error = reader_arm(reader, block, words[2], merge);
	if (error != 0)
		return error;
	while (ifs != 0) {
		shader_spirv_emit(reader, POWERVR_IR_END_IF, 0, NULL, NULL, NULL, 0, 0);
		ifs--;
	}

	/* Reports what the switch came to. */
	return reader->error;
}

/*
 * Walks one loop from its header: the body to the continue target, the
 * continue construct back to the header, between the loop markers.
 */
static int
reader_loop(
	struct shader_spirv_reader *reader,
	uint32_t header)
{
	struct shader_spirv_loop *loop;
	struct shader_spirv_id *label;
	uint32_t returned;
	int error;

	/* Refuses loops nested deeper than the reader allows. */
	if (reader->loop_count >= SHADER_SPIRV_LOOPS)
		return ENOTSUP;
	label = &reader->ids[header];

	/* Opens the loop. */
	shader_spirv_emit(reader, POWERVR_IR_LOOP, 0, NULL, NULL, NULL, 0, 0);
	loop = &reader->loops[reader->loop_count++];
	loop->header = header;
	loop->merge = label->merge;
	loop->continue_target = label->continue_target;
	loop->ifs = 0;
	label->flags |= FLAG_ENTERED;

	/* The body, then the continue construct back to the header. */
	returned = 0;
	if (loop->continue_target == header) {
		error = reader_region(reader, header, header, 1, &returned);
	} else {
		error = reader_region(reader, header, loop->continue_target, 0, &returned);
		if (error == 0) {
			/* The continued lanes come back where the continue construct starts. */
			shader_spirv_emit(reader, POWERVR_IR_LOOP_CONTINUE, 0, NULL, NULL, NULL, 0, 0);
			error = reader_region(reader, loop->continue_target, header, 0, &returned);
		}
	}
	label->flags &= (uint8_t)~FLAG_ENTERED;
	reader->loop_count--;
	if (error != 0)
		return error;

	/* Closes the loop. */
	shader_spirv_emit(reader, POWERVR_IR_END_LOOP, 0, NULL, NULL, NULL, 0, 0);
	return reader->error;
}

/* Walks one arm of a selection from its first block to the merge. */
static int
reader_arm(
	struct shader_spirv_reader *reader,
	uint32_t from,
	uint32_t target,
	uint32_t merge)
{
	uint32_t exited;
	uint32_t returned;
	int error;

	/* An arm straight to the merge only moves the merge's phis. */
	if (target == merge) {
		error = reader_phi_moves(reader, from, target);
		if (error != 0)
			return error;

		/* Succeeded: the merge's phis are moved. */
		return 0;
	}

	/* An arm that leaves the loop. */
	error = reader_phi_moves(reader, from, target);
	if (error != 0)
		return error;
	error = reader_exit(reader, target, &exited);
	if (error != 0)
		return error;
	if (exited != 0)
		return 0;

	/* Otherwise the blocks up to the merge. */
	returned = 0;
	error = reader_region(reader, target, merge, 0, &returned);
	if (error != 0)
		return error;

	/* Succeeded: the arm's blocks are read. */
	return 0;
}

/* Takes an edge that must leave the innermost loop: its phis, then the break or continue. */
static int
reader_edge(
	struct shader_spirv_reader *reader,
	uint32_t from,
	uint32_t target)
{
	uint32_t exited;
	int error;

	/* The target's phis on this edge. */
	error = reader_phi_moves(reader, from, target);
	if (error != 0)
		return error;

	/* The exit itself. */
	error = reader_exit(reader, target, &exited);
	if (error != 0)
		return error;
	if (exited == 0)
		return ENOTSUP;

	/* Succeeded: the edge is taken. */
	return 0;
}

/*
 * Reports whether a branch target breaks out of the innermost switch:
 * its merge, with no loop begun inside the switch since.  A branch to
 * the merge of a switch further out, or to the innermost one's from a
 * loop begun inside it, is not a structured exit and is refused.
 */
static int
switch_exit(
	struct shader_spirv_reader *reader,
	uint32_t target,
	uint32_t *breaks)
{
	struct shader_spirv_switch *inner;
	uint32_t index;

	/* Outside a switch, nothing breaks out of one. */
	*breaks = 0;
	if (reader->switch_count == 0)
		return 0;

	/* The innermost switch's merge: a break, unless a loop begun inside the switch is in between. */
	inner = &reader->switches[reader->switch_count - 1U];
	if (target == inner->merge) {
		/* Refuses a break out of a loop begun inside the switch. */
		if (inner->loops != reader->loop_count)
			return ENOTSUP;

		/* Succeeded: a break. */
		*breaks = 1;
		return 0;
	}

	/* Refuses the merge of a switch further out. */
	for (index = 0; index + 1U < reader->switch_count; index++) {
		/* The switch's merge is not a structured exit from here. */
		if (target == reader->switches[index].merge)
			return ENOTSUP;
	}

	/* Succeeded: the target does not leave a switch. */
	return 0;
}

/*
 * Reports whether a conditional branch's target leaves a construct: the
 * innermost switch's merge (switch_exit), or the innermost loop's merge
 * or continue target.
 */
static int
reader_exits(
	struct shader_spirv_reader *reader,
	uint32_t target,
	uint32_t *exits)
{
	struct shader_spirv_loop *loop;
	int error;

	/* A break out of the innermost switch, or a refused one. */
	error = switch_exit(reader, target, exits);
	if (error != 0 || *exits != 0)
		return error;

	/* Outside a loop, nothing else exits. */
	if (reader->loop_count == 0)
		return 0;
	loop = &reader->loops[reader->loop_count - 1U];

	/* The loop's merge or continue target. */
	if (target == loop->merge || target == loop->continue_target)
		*exits = 1;

	/* Succeeded: the target is classified. */
	return 0;
}

/*
 * Writes a break or continue when a branch target leaves the innermost
 * loop, or marks the lanes that break out to the innermost switch's
 * merge.
 */
static int
reader_exit(
	struct shader_spirv_reader *reader,
	uint32_t target,
	uint32_t *exited)
{
	struct shader_spirv_switch *inner;
	struct shader_spirv_loop *loop;
	struct powervr_ir_operand all_ones;
	uint32_t breaks;
	int error;

	/* A break out of the innermost switch, or a refused one. */
	*exited = 0;
	error = switch_exit(reader, target, &breaks);
	if (error != 0)
		return error;

	/* A break sets the switch's flag in the lanes that take it. */
	if (breaks != 0) {
		inner = &reader->switches[reader->switch_count - 1U];
		all_ones = shader_spirv_constant_operand(TRUE_WORD);
		shader_spirv_emit(reader, POWERVR_IR_MOVE, inner->flag, &all_ones, NULL, NULL, 0, 0);
		inner->breaks++;
		*exited = 1;
		return reader->error;
	}

	/* Outside a loop, nothing else exits. */
	if (reader->loop_count == 0)
		return 0;
	loop = &reader->loops[reader->loop_count - 1U];

	/* The merge is a break, the continue target a continue. */
	if (target == loop->merge) {
		shader_spirv_emit(reader, POWERVR_IR_BREAK, 0, NULL, NULL, NULL, 0, 0);
		*exited = 1;
	} else if (target == loop->continue_target && target != loop->header) {
		shader_spirv_emit(reader, POWERVR_IR_CONTINUE, 0, NULL, NULL, NULL, 0, 0);
		*exited = 1;
	}

	/* Reports what the exit came to. */
	return reader->error;
}

/*
 * Moves the incoming values of target's phis on the edge from a block,
 * through copies so phis that read each other see the old values.
 */
static int
reader_phi_moves(
	struct shader_spirv_reader *reader,
	uint32_t from,
	uint32_t target)
{
	struct powervr_ir_operand staged[COMPOSITE_MAX * 4U];
	struct powervr_ir_operand *operands;
	struct powervr_ir_operand *incoming;
	uint32_t staged_count;
	uint32_t moved;
	uint32_t pass;
	uint32_t at;
	uint32_t length;
	uint32_t pair;
	uint32_t count;
	uint32_t phi_count;
	uint32_t word;
	int error;

	/* Two passes over the target's leading phis: stage the values, then move them in. */
	staged_count = 0;
	moved = 0;
	for (pass = 0; pass < 2; pass++) {
		error = shader_spirv_find_block(reader, target, &at);
		if (error != 0)
			return error;
		at += reader->words[at] >> 16;

		/* Each phi at the block's top. */
		while (at < reader->count && (reader->words[at] & 0xffffU) == OP_PHI) {
			length = reader->words[at] >> 16;
			if (length < 3 || at + length > reader->count || reader->words[at + 2] >= reader->bound)
				return EINVAL;

			/* The phi's own values, made on first sight. */
			if (reader->ids[reader->words[at + 2]].kind != ID_VALUE) {
				count = shader_spirv_scalar_count(reader, reader->words[at + 1]);
				if (count == 0 || count > COMPOSITE_MAX)
					return ENOTSUP;
				error = shader_spirv_result_begin(reader, reader->words[at + 2], reader->words[at + 1], count, &operands);
				if (error != 0)
					return error;
				for (word = 0; word < count; word++)
					operands[word] = shader_spirv_value_operand(shader_spirv_new_value(reader, 1), 0);
			}
			error = shader_spirv_id_operands(reader, reader->words[at + 2], &operands, &phi_count);
			if (error != 0)
				return error;

			/* The incoming value on this edge. */
			for (pair = 3; pair + 1 < length; pair += 2) {
				if (reader->words[at + pair + 1] != from)
					continue;
				error = shader_spirv_id_operands(reader, reader->words[at + pair], &incoming, &count);
				if (error != 0)
					return error;
				if (count != phi_count || staged_count + count > COMPOSITE_MAX * 4U)
					return ENOTSUP;
				for (word = 0; word < count; word++) {
					if (pass == 0) {
						staged[staged_count++] = shader_spirv_emit_value(reader, POWERVR_IR_MOVE, &incoming[word], NULL, NULL);
					} else {
						shader_spirv_emit(reader, POWERVR_IR_MOVE, operands[word].value, &staged[moved++], NULL, NULL, 0, 0);
					}
				}
				break;
			}
			at += length;
		}
	}

	/* Reports what the moves came to. */
	return reader->error;
}

/*
 * Reads one block's instructions up to its terminator, whose position
 * is reported.
 */
static int
reader_block_body(
	struct shader_spirv_reader *reader,
	uint32_t label,
	uint32_t *terminator)
{
	uint32_t at;
	uint32_t length;
	uint32_t opcode;
	int error;

	/* Starts after the label. */
	error = shader_spirv_find_block(reader, label, &at);
	if (error != 0)
		return error;
	at += reader->words[at] >> 16;

	/* Each instruction until a branch or return. */
	while (at < reader->count) {
		length = reader->words[at] >> 16;
		opcode = reader->words[at] & 0xffffU;
		if (length == 0 || at + length > reader->count)
			return EINVAL;
		if (opcode == OP_BRANCH ||
		    opcode == OP_BRANCH_CONDITIONAL ||
		    opcode == OP_RETURN ||
		    opcode == OP_RETURN_VALUE ||
		    (opcode >= 251U && opcode <= 255U)) {
			*terminator = at;
			return 0;
		}
		error = shader_spirv_reader_instruction(reader, &reader->words[at], length);
		if (error != 0) {
			if (reader->refused == 0)
				reader->refused = at;
			return error;
		}
		at += length;
	}

	/* A block without a terminator. */
	return EINVAL;
}

/*
 * Reports whether a block holds nothing but a kill (OpKill or
 * OpTerminateInvocation right after its label).
 */
static int
reader_kill_only(
	struct shader_spirv_reader *reader,
	uint32_t label)
{
	uint32_t at;
	uint32_t opcode;
	int error;

	/* The instruction after the label. */
	error = shader_spirv_find_block(reader, label, &at);
	if (error != 0)
		return 0;
	at += reader->words[at] >> 16;
	if (at >= reader->count)
		return 0;

	/* A kill there ends the block at once. */
	opcode = reader->words[at] & 0xffffU;
	if (opcode == OP_KILL || opcode == OP_TERMINATE_INVOCATION)
		return 1;

	/* Anything else: not a kill-only block. */
	return 0;
}
