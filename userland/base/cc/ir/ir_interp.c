/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The IR interpreter, the reference the tests compare the front end and the
 * code generators against.
 *
 * Memory is a sorted list of regions (globals, functions, heap blocks, stack
 * frames); every access is checked against a live region, so out-of-bounds
 * and use-after-free accesses trap instead of corrupting the host.  Floating
 * values are computed with the software arithmetic of lib/zc_float.c, so
 * the results do not depend on the host.  External calls are limited to a
 * small built-in set (putchar, exit, abort, malloc, free, memcpy, memset,
 * strlen and a subset of printf).
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "ir/ir.h"

/*
 * One region of interpreted memory: its base address, size, bytes, kind
 * (global, function, heap, stack), whether it is still live, and its owner.
 */
struct interp_region;

/*
 * One active call: the function, its registers (integer and floating), its
 * variadic argument region, and where the caller resumes.
 */
struct interp_frame;

/*
 * The state of one run: the module, the options, the result being filled,
 * the regions sorted by base, the next free addresses, and the step and
 * depth counts.
 */
struct interp;

ZC_STUB_STATIC static int interp_layout(struct interp *interp);
ZC_STUB_STATIC static struct interp_region *region_new(struct interp *interp, unsigned kind, uint64_t base, uint64_t size);
ZC_STUB_STATIC static struct interp_region *region_find(struct interp *interp, uint64_t address);
ZC_STUB_STATIC static int region_access(struct interp *interp, uint64_t address, uint64_t size, int is_write, unsigned char **bytes);
ZC_STUB_STATIC static int interp_call(struct interp *interp, const struct ir_func *func, const uint64_t *args, const struct zc_fp *fargs, const struct ir_call *call, struct interp_frame *caller, uint64_t *result, struct zc_fp *fresult);
ZC_STUB_STATIC static int interp_block(struct interp *interp, struct interp_frame *frame, uint32_t *next_block, int *returned);
ZC_STUB_STATIC static int interp_inst(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst, uint32_t *next_block, int *returned);
ZC_STUB_STATIC static int exec_int_binary(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
ZC_STUB_STATIC static int exec_float_binary(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
ZC_STUB_STATIC static int exec_compare(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
ZC_STUB_STATIC static int exec_convert(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
ZC_STUB_STATIC static int exec_load(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
ZC_STUB_STATIC static int exec_store(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
ZC_STUB_STATIC static int exec_call(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
ZC_STUB_STATIC static int exec_va(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
ZC_STUB_STATIC static int exec_stack(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
ZC_STUB_STATIC static int exec_atomic(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
ZC_STUB_STATIC static int exec_builtin(struct interp *interp, const char *name, const uint64_t *args, unsigned count, uint64_t *result);
ZC_STUB_STATIC static int builtin_printf(struct interp *interp, const uint64_t *args, unsigned count, uint64_t *result);
ZC_STUB_STATIC static uint64_t operand_value(const struct interp_frame *frame, const struct ir_module *module, const struct interp *interp, const struct ir_operand *operand, enum ir_type type);
ZC_STUB_STATIC static void operand_fvalue(const struct interp_frame *frame, const struct ir_operand *operand, struct zc_fp *value);
ZC_STUB_STATIC static int trap(struct interp *interp, const struct ir_inst *inst, const char *reason);

/*
 * Sets the default options: entry "main", no arguments, default limits.
 */
void
ir_interp_options_init(
	struct ir_interp_options *options)
{
	ZC_UNUSED_PARAMETER(options);

	ZC_STUB();
}

/*
 * Runs the module's entry in the interpreter and fills result.
 */
int
ir_interp_run(
	const struct ir_module *module,
	const struct ir_interp_options *options,
	struct ir_interp_result *result)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(result);

	ZC_STUB();
	return -1;
}

/*
 * Frees the output of a result.
 */
void
ir_interp_result_free(
	struct ir_interp_result *result)
{
	ZC_UNUSED_PARAMETER(result);

	ZC_STUB();
}

/* Functions, globals, relocs. */
ZC_STUB_STATIC static int
interp_layout(
	struct interp *interp)
{
	ZC_UNUSED_PARAMETER(interp);

	ZC_STUB();
	return 0;
}

/* Creates a memory region and inserts it in base order. */
ZC_STUB_STATIC static struct interp_region *
region_new(
	struct interp *interp,
	unsigned kind,
	uint64_t base,
	uint64_t size)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(kind);
	ZC_UNUSED_PARAMETER(base);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return NULL;
}

/* Binary search. */
ZC_STUB_STATIC static struct interp_region *
region_find(
	struct interp *interp,
	uint64_t address)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(address);

	ZC_STUB();
	return NULL;
}

/* Checks an access against a live region and returns its bytes. */
ZC_STUB_STATIC static int
region_access(
	struct interp *interp,
	uint64_t address,
	uint64_t size,
	int is_write,
	unsigned char **bytes)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(address);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(is_write);
	ZC_UNUSED_PARAMETER(bytes);

	ZC_STUB();
	return 0;
}

/* Runs one call of an IR function with its arguments. */
ZC_STUB_STATIC static int
interp_call(
	struct interp *interp,
	const struct ir_func *func,
	const uint64_t *args,
	const struct zc_fp *fargs,
	const struct ir_call *call,
	struct interp_frame *caller,
	uint64_t *result,
	struct zc_fp *fresult)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(args);
	ZC_UNUSED_PARAMETER(fargs);
	ZC_UNUSED_PARAMETER(call);
	ZC_UNUSED_PARAMETER(caller);
	ZC_UNUSED_PARAMETER(result);
	ZC_UNUSED_PARAMETER(fresult);

	ZC_STUB();
	return 0;
}

/* Runs one block up to its terminator. */
ZC_STUB_STATIC static int
interp_block(
	struct interp *interp,
	struct interp_frame *frame,
	uint32_t *next_block,
	int *returned)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(frame);
	ZC_UNUSED_PARAMETER(next_block);
	ZC_UNUSED_PARAMETER(returned);

	ZC_STUB();
	return 0;
}

/* Runs one instruction. */
ZC_STUB_STATIC static int
interp_inst(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst,
	uint32_t *next_block,
	int *returned)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(frame);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(next_block);
	ZC_UNUSED_PARAMETER(returned);

	ZC_STUB();
	return 0;
}

/* Runs an integer binary operation with its traps. */
ZC_STUB_STATIC static int
exec_int_binary(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(frame);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
	return 0;
}

/* Runs a floating binary operation in software. */
ZC_STUB_STATIC static int
exec_float_binary(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(frame);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
	return 0;
}

/* Runs an integer or floating comparison. */
ZC_STUB_STATIC static int
exec_compare(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(frame);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
	return 0;
}

/* Runs a conversion between types. */
ZC_STUB_STATIC static int
exec_convert(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(frame);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
	return 0;
}

/* Runs a checked load. */
ZC_STUB_STATIC static int
exec_load(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(frame);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
	return 0;
}

/* Runs a checked store. */
ZC_STUB_STATIC static int
exec_store(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(frame);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
	return 0;
}

/* Runs a call to an IR function or a built-in. */
ZC_STUB_STATIC static int
exec_call(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(frame);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
	return 0;
}

/* Runs va_start, va_arg, va_copy or va_end. */
ZC_STUB_STATIC static int
exec_va(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(frame);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
	return 0;
}

/* IR_STACKSAVE, IR_STACKRESTORE. */
ZC_STUB_STATIC static int
exec_stack(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(frame);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
	return 0;
}

/* The five atomic operations. */
ZC_STUB_STATIC static int
exec_atomic(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(frame);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
	return 0;
}

/* Runs one of the built-in external functions. */
ZC_STUB_STATIC static int
exec_builtin(
	struct interp *interp,
	const char *name,
	const uint64_t *args,
	unsigned count,
	uint64_t *result)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(args);
	ZC_UNUSED_PARAMETER(count);
	ZC_UNUSED_PARAMETER(result);

	ZC_STUB();
	return 0;
}

/* Runs the printf subset into the result's output. */
ZC_STUB_STATIC static int
builtin_printf(
	struct interp *interp,
	const uint64_t *args,
	unsigned count,
	uint64_t *result)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(args);
	ZC_UNUSED_PARAMETER(count);
	ZC_UNUSED_PARAMETER(result);

	ZC_STUB();
	return 0;
}

/* Returns an integer operand's value. */
ZC_STUB_STATIC static uint64_t
operand_value(
	const struct interp_frame *frame,
	const struct ir_module *module,
	const struct interp *interp,
	const struct ir_operand *operand,
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(frame);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(operand);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Returns a floating operand's value. */
ZC_STUB_STATIC static void
operand_fvalue(
	const struct interp_frame *frame,
	const struct ir_operand *operand,
	struct zc_fp *value)
{
	ZC_UNUSED_PARAMETER(frame);
	ZC_UNUSED_PARAMETER(operand);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
}

/* Ends the run with a trap message naming the instruction's location. */
ZC_STUB_STATIC static int
trap(
	struct interp *interp,
	const struct ir_inst *inst,
	const char *reason)
{
	ZC_UNUSED_PARAMETER(interp);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(reason);

	ZC_STUB();
	return 0;
}
