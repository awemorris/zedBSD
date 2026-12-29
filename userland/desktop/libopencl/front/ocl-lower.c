/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * OpenCL SPIR-V function lowering to the shared scalar compute IR.
 *
 * Performs kernel argument push-data layout, local function inlining up to
 * depth 4, acyclic CFG topological sorting and predicate if-conversion,
 * built-in lowering, scalar and vector arithmetic/conversion lowering, and
 * OpenCL.std extended instruction lowering.
 */

#define OCL_FRONT_INTERNAL

#include "ocl-front.h"

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <uapi/errno.h>

/* Capacity defaults and IEEE-754 float constants used during lowering. */
#define LOWER_INIT_INSTS		128U
#define LOWER_INIT_BLOCKS		16U
#define LOWER_INIT_EDGES		4U
#define LOWER_MAX_CHAIN_INDICES		16U
#define LOWER_F32_ZERO_BITS		0x00000000U
#define LOWER_F32_TWO_POW_32_BITS	0x4F800000U
#define LOWER_F32_TWO_POW_M32_BITS	0x2F800000U
#define LOWER_SIGN_SHIFT		31U

/* DFS visitation states used for cycle detection and topological sorting. */
#define LOWER_DFS_UNVISITED		0U
#define LOWER_DFS_VISITING		1U
#define LOWER_DFS_DONE			2U

/*
 * One incoming control-flow edge to a basic block during DAG if-conversion.
 *
 * Carries the predecessor block index and label alongside the Boolean IR
 * predicate of lanes flowing along the edge.
 */
struct ocl_edge {
	uint32_t pred_block;
	uint32_t pred_label;
	uint32_t uncond;
	uint32_t pred_ir;
};

/*
 * One basic block discovered inside a SPIR-V function body.
 *
 * Stores word offsets into mod->words, resolved successor block indices and
 * incoming predicated edges accumulated in topological order.
 */
struct ocl_block {
	uint32_t label_id;
	uint32_t start_word;
	uint32_t term_word;
	uint32_t term_op;
	uint32_t cond_id;
	uint32_t succ_count;
	uint32_t succ_labels[2];
	uint32_t succ[2];
	struct ocl_edge *edges;
	uint32_t edge_count;
	uint32_t edge_cap;
};

/*
 * Iterative DFS stack frame used to detect back-edges and build post-order
 * without recursing on the C call stack.
 */
struct ocl_dfs_frame {
	uint32_t block;
	uint32_t next_succ;
};

/*
 * Shared lowering context passed across inlined function invocations.
 *
 * Tracks the parsed module, IR builder, active call stack for recursion
 * detection and caller-provided diagnostic buffer.
 */
struct ocl_lower_ctx {
	const struct ocl_module *mod;
	struct ocl_builder *builder;
	struct ocl_front_diagnostic *diag;
	uint32_t contraction_off;
	uint32_t call_stack[OCL_SPV_MAX_INLINE_DEPTH + 1U];
};

/* Forward declarations of internal lowering helpers. */
static int strings_equal(const char *left, const char *right);
static void copy_string(char *dst, size_t dst_size, const char *src);
static int layout_kernel_args(const struct ocl_module *mod, const struct ocl_entry *entry, const struct ocl_func_span *span, const struct ocl_front_limits *limits, struct ocl_front_kernel_info *info, struct ocl_front_diagnostic *diag);
static int emit_kernel_arg_loads(struct ocl_builder *builder, const struct ocl_module *mod, const struct ocl_func_span *span, const struct ocl_front_kernel_info *info, struct ocl_val *arg_vals);
static int emit_const_f32(struct ocl_builder *builder, uint32_t bits, uint32_t *out_dst);
static int emit_const_bool(struct ocl_builder *builder, int value, uint32_t *out_dst);
static int emit_load_push(struct ocl_builder *builder, uint32_t byte_offset, uint32_t *out_dst);
static int emit_load_system(struct ocl_builder *builder, uint32_t system_id, uint32_t *out_dst);
static int emit_select_bool(struct ocl_builder *builder, uint32_t cond, uint32_t true_val, uint32_t false_val, uint32_t *out_dst);
static int select_value(struct ocl_builder *builder, const struct ocl_module *mod, uint32_t cond_ir, const struct ocl_val *true_val, const struct ocl_val *false_val, struct ocl_val *out_val);
static int materialize_const(struct ocl_lower_ctx *ctx, uint32_t const_id, struct ocl_val *out_val);
static int resolve_val(struct ocl_lower_ctx *ctx, const struct ocl_val *locals, uint32_t id, struct ocl_val *out_val, uint32_t word_offset);
static int lower_load_builtin(struct ocl_lower_ctx *ctx, const struct ocl_val *ptr, uint32_t result_type, struct ocl_val *out_val, uint32_t word_offset);
static int add_block_edge(struct ocl_block *target, uint32_t pred_block, uint32_t pred_label, uint32_t uncond, uint32_t pred_ir);
static void free_blocks(struct ocl_block *blocks, uint32_t block_count);
static int scan_blocks(struct ocl_lower_ctx *ctx, const struct ocl_func_span *span, struct ocl_block **out_blocks, uint32_t *out_count);
static int topo_sort_blocks(struct ocl_lower_ctx *ctx, const struct ocl_block *blocks, uint32_t block_count, uint32_t *out_topo, uint32_t *out_topo_count);
static int compute_block_predicate(struct ocl_builder *builder, const struct ocl_block *block, int is_entry, int caller_uncond, uint32_t caller_pred_ir, int *out_uncond, uint32_t *out_pred_ir);
static int lower_phi(struct ocl_lower_ctx *ctx, const struct ocl_block *block, const struct ocl_val *locals, size_t pos, uint32_t wc, struct ocl_val *out_val);
static int lower_float_cmp(struct ocl_builder *builder, uint32_t op, uint32_t a, uint32_t b, uint32_t *out_bool);
static int lower_int_cmp32(struct ocl_builder *builder, uint32_t op, uint32_t a, uint32_t b, uint32_t *out_bool);
static int lower_f32_to_u64(struct ocl_builder *builder, uint32_t x, uint32_t *out_lo, uint32_t *out_hi);
static int lower_convert(struct ocl_lower_ctx *ctx, uint32_t op, uint32_t result_type, const struct ocl_val *src, struct ocl_val *out_val, uint32_t word_offset);
static int lower_bitcast(struct ocl_lower_ctx *ctx, uint32_t result_type, const struct ocl_val *src, struct ocl_val *out_val, uint32_t word_offset);
static int lower_opencl_std(struct ocl_lower_ctx *ctx, const struct ocl_val *locals, size_t pos, uint32_t wc, uint32_t result_type, uint32_t result_id, struct ocl_val *out_val);
static int lower_instruction(struct ocl_lower_ctx *ctx, const struct ocl_block *block, struct ocl_val *locals, size_t pos, uint32_t wc, uint32_t op, int blk_uncond, uint32_t blk_pred_ir, uint32_t depth);
static int lower_function(struct ocl_lower_ctx *ctx, const struct ocl_func_span *span, const struct ocl_val *arg_vals, uint32_t arg_count, int caller_uncond, uint32_t caller_pred_ir, struct ocl_val *out_ret, uint32_t depth);

/*
 * Lowers an OpenCL Kernel SPIR-V module entry point into the shared scalar
 * compute IR.
 *
 * Validates the module against limits (address_bits and max_push_bytes),
 * populates *out_info with the push-data argument layout, and returns a
 * heap-allocated struct drv_gpu_shader_ir with native_abi = 1 in *out_ir.
 * The caller releases *out_ir with drv_gpu_shader_ir_free().
 */
int
ocl_front_lower(
	const uint32_t *words,
	size_t word_count,
	const char *kernel_name,
	const struct ocl_front_limits *limits,
	struct drv_gpu_shader_ir **out_ir,
	struct ocl_front_kernel_info *out_info,
	struct ocl_front_diagnostic *out_diag)
{
	struct ocl_module mod;
	struct ocl_builder builder;
	struct ocl_lower_ctx ctx;
	struct ocl_front_kernel_info info;
	struct ocl_val arg_vals[OCL_FRONT_MAX_ARGS];
	struct ocl_val ret_val;
	const struct ocl_entry *entry;
	const struct ocl_func_span *span;
	uint32_t idx;
	uint32_t span_idx;
	int match;
	int error;

	/* Clears diagnostic and output pointers before validation begins. */
	if (out_diag != NULL)
		kern_memset(out_diag, 0, sizeof(*out_diag));
	if (out_ir != NULL)
		*out_ir = NULL;

	/* Validates required output pointers, kernel name and target limits. */
	if (out_ir == NULL || out_info == NULL || limits == NULL) {
		ocl_diag_set(out_diag, 0U, 0U, "invalid null argument to ocl_front_lower");
		return EINVAL;
	}

	if (kernel_name == NULL || kernel_name[0] == '\0') {
		ocl_diag_set(out_diag, 0U, 0U, "kernel name is required");
		return EINVAL;
	}

	if (limits->address_bits != 32U && limits->address_bits != 64U) {
		ocl_diag_set(out_diag, 0U, 0U, "invalid target address width");
		return EINVAL;
	}

	if (limits->max_push_bytes < OCL_FRONT_PUSH_ARGS_OFFSET || (limits->max_push_bytes & 3U) != 0U) {
		ocl_diag_set(out_diag, 0U, 0U, "invalid push data limit");
		return EINVAL;
	}

	/* Parses and validates the SPIR-V module metadata. */
	error = ocl_module_parse(words, word_count, limits->address_bits, &mod, out_diag);
	if (error != 0)
		return error;

	/* Locates the requested Kernel entry point by name. */
	entry = NULL;
	for (idx = 0U; idx < mod.entry_count; idx++) {
		match = strings_equal(mod.entries[idx].name, kernel_name);
		if (match != 0) {
			entry = &mod.entries[idx];
			break;
		}
	}

	if (entry == NULL) {
		ocl_diag_set(out_diag, OCL_OP_ENTRY_POINT, 0U, "kernel entry point not found");
		ocl_module_free(&mod);
		return ENOENT;
	}

	/* Verifies that the entry point references a defined function body. */
	span_idx = mod.func_by_id[entry->func_id];
	if (span_idx == OCL_SPV_NO_INDEX) {
		ocl_diag_set(out_diag, OCL_OP_ENTRY_POINT, 0U, "kernel entry point function is missing");
		ocl_module_free(&mod);
		return EINVAL;
	}

	span = &mod.funcs[span_idx];
	if (span->body_word == 0U) {
		ocl_diag_set(out_diag, OCL_OP_FUNCTION, span->start_word, "kernel entry point has no body");
		ocl_module_free(&mod);
		return EINVAL;
	}

	/* Lays out kernel parameters in push data after the 48-byte built-in header. */
	error = layout_kernel_args(&mod, entry, span, limits, &info, out_diag);
	if (error != 0) {
		ocl_module_free(&mod);
		return error;
	}

	/* Allocates the output scalar IR structure compatible with drv_gpu_shader_ir_free(). */
	kern_memset(&builder, 0, sizeof(builder));
	builder.ir = kern_calloc(1U, sizeof(*builder.ir));
	if (builder.ir == NULL) {
		ocl_diag_set(out_diag, 0U, 0U, "out of memory allocating shader IR");
		ocl_module_free(&mod);
		return ENOMEM;
	}

	builder.ir->stage = DRV_GPU_STAGE_COMPUTE;
	builder.ir->native_abi = 1U;
	builder.ir->push_bytes = info.push_bytes;
	builder.ir->shared_bytes = 0U;
	builder.ir->private_bytes = 0U;
	builder.ir->uses_barrier = 0U;

	/* Emits LOAD_PUSH instructions for every kernel parameter. */
	kern_memset(arg_vals, 0, sizeof(arg_vals));
	error = emit_kernel_arg_loads(&builder, &mod, span, &info, arg_vals);
	if (error != 0) {
		ocl_diag_set(out_diag, 0U, 0U, "out of memory emitting kernel argument loads");
		drv_gpu_shader_ir_free(builder.ir);
		ocl_module_free(&mod);
		return error;
	}

	/* Lowers the entry function body and any locally inlined helper functions. */
	kern_memset(&ctx, 0, sizeof(ctx));
	ctx.mod = &mod;
	ctx.builder = &builder;
	ctx.diag = out_diag;
	ctx.contraction_off = entry->contraction_off;
	kern_memset(&ret_val, 0, sizeof(ret_val));

	error = lower_function(&ctx,
			       span,
			       arg_vals,
			       span->param_count,
			       1,
			       0U,
			       &ret_val,
			       0U);
	if (error != 0) {
		drv_gpu_shader_ir_free(builder.ir);
		ocl_module_free(&mod);
		return error;
	}

	/* Releases temporary module tables and transfers the completed IR to the caller. */
	ocl_module_free(&mod);
	*out_ir = builder.ir;
	*out_info = info;

	/* Succeeded: kernel lowered to native scalar compute IR. */
	return 0;
}

/*
 * Appends one scalar IR instruction to the builder's instruction array.
 *
 * Allocates a fresh SSA value index in *out_dst when defines is nonzero.
 */
int
ocl_emit_inst(
	struct ocl_builder *builder,
	enum drv_gpu_shader_ir_op op,
	uint32_t immediate,
	uint32_t location,
	uint32_t component,
	uint32_t no_contraction,
	const uint32_t *src,
	uint32_t src_count,
	int defines,
	uint32_t *out_dst)
{
	struct drv_gpu_shader_ir_inst *grown;
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t new_cap;
	uint32_t idx;

	/* Grows the instruction array when it reaches capacity. */
	if (builder->ir->instruction_count >= builder->inst_cap) {
		new_cap = builder->inst_cap;
		if (new_cap == 0U)
			new_cap = LOWER_INIT_INSTS;
		else
			new_cap *= 2U;

		grown = kern_calloc(new_cap, sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;

		if (builder->ir->instructions != NULL) {
			kern_memcpy(grown,
				    builder->ir->instructions,
				    builder->ir->instruction_count * sizeof(*grown));
			kern_free(builder->ir->instructions);
		}

		builder->ir->instructions = grown;
		builder->inst_cap = new_cap;
	}

	/* Populates the new instruction entry. */
	inst = &builder->ir->instructions[builder->ir->instruction_count];
	kern_memset(inst, 0, sizeof(*inst));
	inst->op = op;
	inst->immediate = immediate;
	inst->location = location;
	inst->component = component;
	inst->no_contraction = no_contraction;
	for (idx = 0U; idx < src_count && idx < 5U; idx++)
		inst->src[idx] = src[idx];

	/* Assigns a new SSA value ID when this instruction produces a result. */
	if (defines != 0) {
		inst->dst = builder->ir->value_count;
		builder->ir->value_count++;
		if (out_dst != NULL)
			*out_dst = inst->dst;
	}

	builder->ir->instruction_count++;

	/* Succeeded: appended the scalar IR instruction. */
	return 0;
}

/*
 * Emits a 32-bit integer constant instruction (DRV_GPU_IR_ICONST).
 */
int
ocl_emit_iconst(
	struct ocl_builder *builder,
	uint32_t value,
	uint32_t *out_dst)
{
	int error;

	/* Appends ICONST with the given 32-bit immediate bits. */
	error = ocl_emit_inst(builder,
			      DRV_GPU_IR_ICONST,
			      value,
			      0U,
			      0U,
			      0U,
			      NULL,
			      0U,
			      1,
			      out_dst);
	if (error != 0)
		return error;

	/* Succeeded: emitted integer constant. */
	return 0;
}

/*
 * Emits a single-operand scalar IR instruction.
 */
int
ocl_emit_uop(
	struct ocl_builder *builder,
	enum drv_gpu_shader_ir_op op,
	uint32_t src0,
	uint32_t *out_dst)
{
	uint32_t src[1];
	int error;

	/* Appends the unary scalar instruction. */
	src[0] = src0;
	error = ocl_emit_inst(builder, op, 0U, 0U, 0U, 0U, src, 1U, 1, out_dst);
	if (error != 0)
		return error;

	/* Succeeded: emitted unary instruction. */
	return 0;
}

/*
 * Emits a two-operand scalar IR instruction.
 */
int
ocl_emit_binop(
	struct ocl_builder *builder,
	enum drv_gpu_shader_ir_op op,
	uint32_t src0,
	uint32_t src1,
	uint32_t *out_dst)
{
	uint32_t src[2];
	int error;

	/* Appends the binary scalar instruction. */
	src[0] = src0;
	src[1] = src1;
	error = ocl_emit_inst(builder, op, 0U, 0U, 0U, 0U, src, 2U, 1, out_dst);
	if (error != 0)
		return error;

	/* Succeeded: emitted binary instruction. */
	return 0;
}

/*
 * Emits a channel-wise DRV_GPU_IR_SELECT instruction for non-Boolean values.
 */
int
ocl_emit_select(
	struct ocl_builder *builder,
	uint32_t cond,
	uint32_t true_val,
	uint32_t false_val,
	uint32_t *out_dst)
{
	uint32_t src[3];
	int error;

	/* Appends SELECT(cond, true_val, false_val). */
	src[0] = cond;
	src[1] = true_val;
	src[2] = false_val;
	error = ocl_emit_inst(builder, DRV_GPU_IR_SELECT, 0U, 0U, 0U, 0U, src, 3U, 1, out_dst);
	if (error != 0)
		return error;

	/* Succeeded: emitted select instruction. */
	return 0;
}

/* Compares two NUL-terminated ASCII strings for exact equality. */
static int
strings_equal(
	const char *left,
	const char *right)
{
	size_t idx;

	/* Compares character by character until mismatch or end of string. */
	idx = 0;
	while (left[idx] != '\0' && right[idx] != '\0') {
		if (left[idx] != right[idx])
			return 0;
		idx++;
	}

	if (left[idx] != right[idx])
		return 0;

	/* Succeeded: strings match identically. */
	return 1;
}

/* Copies a NUL-terminated string into a bounded destination buffer. */
static void
copy_string(
	char *dst,
	size_t dst_size,
	const char *src)
{
	size_t idx;

	/* Guards against zero-sized buffers. */
	if (dst_size == 0)
		return;

	if (src == NULL) {
		dst[0] = '\0';
		return;
	}

	/* Copies characters up to one byte before the buffer end. */
	idx = 0;
	while (idx + 1 < dst_size && src[idx] != '\0') {
		dst[idx] = src[idx];
		idx++;
	}
	dst[idx] = '\0';
}

/* Computes aligned push-data offsets for all kernel parameters. */
static int
layout_kernel_args(
	const struct ocl_module *mod,
	const struct ocl_entry *entry,
	const struct ocl_func_span *span,
	const struct ocl_front_limits *limits,
	struct ocl_front_kernel_info *info,
	struct ocl_front_diagnostic *diag)
{
	const struct ocl_type *fn_type;
	const struct ocl_type *param_type;
	const struct ocl_type *elem;
	const struct ocl_decor *decor;
	struct ocl_front_arg *arg;
	uint32_t offset;
	uint32_t idx;
	uint32_t pid;
	uint32_t ptype_id;

	/* Initializes the output kernel metadata record. */
	kern_memset(info, 0, sizeof(*info));
	copy_string(info->name, sizeof(info->name), entry->name);
	info->required_local_size[0] = entry->required_local_size[0];
	info->required_local_size[1] = entry->required_local_size[1];
	info->required_local_size[2] = entry->required_local_size[2];

	/* Kernel entry points must return void. */
	if (mod->types[span->result_type].kind != OCL_TYPE_VOID) {
		ocl_diag_set(diag, OCL_OP_FUNCTION, span->start_word, "kernel entry point must return void");
		return EINVAL;
	}

	/* Places each declared parameter after the built-in push header. */
	fn_type = &mod->types[span->func_type];
	offset = OCL_FRONT_PUSH_ARGS_OFFSET;
	info->arg_count = span->param_count;
	for (idx = 0U; idx < span->param_count; idx++) {
		pid = span->param_ids[idx];
		ptype_id = mod->fn_param_types[fn_type->param_offset + idx];
		param_type = &mod->types[ptype_id];
		decor = &mod->decors[pid];
		arg = &info->args[idx];

		copy_string(arg->name, sizeof(arg->name), decor->name);
		if (decor->no_write != 0U || decor->is_const != 0U)
			arg->is_const = 1U;

		/* Classifies pointers, scalars and vectors and sets their natural alignment. */
		if (param_type->kind == OCL_TYPE_POINTER) {
			if (param_type->storage_class == OCL_SC_WORKGROUP) {
				ocl_diag_set(diag, OCL_OP_FUNCTION_PARAMETER, span->start_word, "local memory is not supported yet");
				return ENOTSUP;
			}
			if (param_type->storage_class != OCL_SC_CROSS_WORKGROUP) {
				ocl_diag_set(diag, OCL_OP_FUNCTION_PARAMETER, span->start_word, "unsupported kernel pointer storage class");
				return ENOTSUP;
			}
			arg->kind = OCL_ARG_GLOBAL_PTR;
			arg->bits = limits->address_bits;
			arg->size = limits->address_bits / 8U;
			arg->align = limits->address_bits / 8U;
			arg->components = 1U;
			arg->is_float = 0U;
		} else if (param_type->kind == OCL_TYPE_INT || param_type->kind == OCL_TYPE_FLOAT) {
			arg->kind = OCL_ARG_VALUE;
			arg->bits = param_type->width;
			arg->size = param_type->width / 8U;
			arg->align = param_type->width / 8U;
			arg->components = 1U;
			if (param_type->kind == OCL_TYPE_FLOAT)
				arg->is_float = 1U;
		} else if (param_type->kind == OCL_TYPE_VECTOR) {
			elem = &mod->types[param_type->elem_type];
			if (elem->kind != OCL_TYPE_INT && elem->kind != OCL_TYPE_FLOAT) {
				ocl_diag_set(diag, OCL_OP_FUNCTION_PARAMETER, span->start_word, "unsupported kernel vector argument type");
				return ENOTSUP;
			}
			arg->kind = OCL_ARG_VALUE;
			arg->bits = elem->width;
			arg->align = elem->width / 8U;
			arg->components = param_type->count;
			if (param_type->count == 3U)
				arg->size = (elem->width / 8U) * 4U;
			else
				arg->size = (elem->width / 8U) * param_type->count;
			if (elem->kind == OCL_TYPE_FLOAT)
				arg->is_float = 1U;
		} else {
			ocl_diag_set(diag, OCL_OP_FUNCTION_PARAMETER, span->start_word, "unsupported kernel argument type");
			return ENOTSUP;
		}

		/* Aligns the argument offset and checks against the target push limit. */
		offset = (offset + arg->align - 1U) & ~(arg->align - 1U);
		arg->push_offset = offset;
		if (arg->size > limits->max_push_bytes || offset > limits->max_push_bytes - arg->size) {
			ocl_diag_set(diag, OCL_OP_FUNCTION_PARAMETER, span->start_word, "kernel arguments exceed push data limit");
			return ENOTSUP;
		}
		offset += arg->size;
	}

	/* Rounds the final push-data footprint up to a multiple of 4 bytes. */
	offset = (offset + 3U) & ~3U;
	if (offset > limits->max_push_bytes) {
		ocl_diag_set(diag, OCL_OP_FUNCTION, span->start_word, "kernel arguments exceed push data limit");
		return ENOTSUP;
	}

	info->push_bytes = offset;

	/* Succeeded: kernel argument push-data layout computed. */
	return 0;
}

/* Emits DRV_GPU_IR_LOAD_PUSH instructions to materialize every kernel parameter. */
static int
emit_kernel_arg_loads(
	struct ocl_builder *builder,
	const struct ocl_module *mod,
	const struct ocl_func_span *span,
	const struct ocl_front_kernel_info *info,
	struct ocl_val *arg_vals)
{
	const struct ocl_type *fn_type;
	const struct ocl_front_arg *arg;
	struct ocl_val *val;
	uint32_t idx;
	uint32_t comp;
	uint32_t off;
	uint32_t stride;
	int error;

	/* Loads each parameter's 32-bit or 64-bit component words from push data. */
	fn_type = &mod->types[span->func_type];
	for (idx = 0U; idx < info->arg_count; idx++) {
		arg = &info->args[idx];
		val = &arg_vals[idx];
		kern_memset(val, 0, sizeof(*val));
		val->valid = 1U;
		val->type_id = mod->fn_param_types[fn_type->param_offset + idx];
		val->count = arg->components;
		val->is_volatile = mod->decors[span->param_ids[idx]].is_volatile;

		stride = arg->bits / 8U;
		for (comp = 0U; comp < arg->components; comp++) {
			off = arg->push_offset + comp * stride;
			error = emit_load_push(builder, off, &val->lo[comp]);
			if (error != 0)
				return error;

			if (arg->bits == 64U) {
				error = emit_load_push(builder, off + 4U, &val->hi[comp]);
				if (error != 0)
					return error;
			}
		}
	}

	/* Succeeded: all kernel arguments loaded into SSA values. */
	return 0;
}

/* Emits a 32-bit floating-point constant instruction (DRV_GPU_IR_CONST). */
static int
emit_const_f32(
	struct ocl_builder *builder,
	uint32_t bits,
	uint32_t *out_dst)
{
	int error;

	/* Appends CONST with the raw IEEE-754 float bits. */
	error = ocl_emit_inst(builder, DRV_GPU_IR_CONST, bits, 0U, 0U, 0U, NULL, 0U, 1, out_dst);
	if (error != 0)
		return error;

	/* Succeeded: emitted float constant. */
	return 0;
}

/* Emits an IR Boolean constant (DRV_GPU_IR_BOOL, all-ones or zero). */
static int
emit_const_bool(
	struct ocl_builder *builder,
	int value,
	uint32_t *out_dst)
{
	uint32_t bits;
	int error;

	/* Encodes true as all ones and false as zero per IR Boolean convention. */
	bits = 0U;
	if (value != 0)
		bits = 0xFFFFFFFFU;

	error = ocl_emit_inst(builder, DRV_GPU_IR_BOOL, bits, 0U, 0U, 0U, NULL, 0U, 1, out_dst);
	if (error != 0)
		return error;

	/* Succeeded: emitted Boolean constant. */
	return 0;
}

/* Emits DRV_GPU_IR_LOAD_PUSH at byte_offset. */
static int
emit_load_push(
	struct ocl_builder *builder,
	uint32_t byte_offset,
	uint32_t *out_dst)
{
	int error;

	/* Loads one 32-bit word from the push-data buffer. */
	error = ocl_emit_inst(builder,
			      DRV_GPU_IR_LOAD_PUSH,
			      byte_offset,
			      0U,
			      0U,
			      0U,
			      NULL,
			      0U,
			      1,
			      out_dst);
	if (error != 0)
		return error;

	/* Succeeded: emitted push-data load. */
	return 0;
}

/* Emits DRV_GPU_IR_LOAD_SYSTEM for a compute invocation built-in component. */
static int
emit_load_system(
	struct ocl_builder *builder,
	uint32_t system_id,
	uint32_t *out_dst)
{
	int error;

	/* Loads the hardware compute invocation identifier. */
	error = ocl_emit_inst(builder,
			      DRV_GPU_IR_LOAD_SYSTEM,
			      0U,
			      0U,
			      system_id,
			      0U,
			      NULL,
			      0U,
			      1,
			      out_dst);
	if (error != 0)
		return error;

	/* Succeeded: emitted system built-in load. */
	return 0;
}

/* Selects between two IR Booleans using only Boolean logic ops (AND/OR/NOT). */
static int
emit_select_bool(
	struct ocl_builder *builder,
	uint32_t cond,
	uint32_t true_val,
	uint32_t false_val,
	uint32_t *out_dst)
{
	uint32_t not_cond;
	uint32_t taken;
	uint32_t fallback;
	int error;

	/* Computes (cond && true_val) || (!cond && false_val) to preserve IR Boolean typing. */
	error = ocl_emit_uop(builder, DRV_GPU_IR_NOT, cond, &not_cond);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_AND, cond, true_val, &taken);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_AND, not_cond, false_val, &fallback);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_OR, taken, fallback, out_dst);
	if (error != 0)
		return error;

	/* Succeeded: emitted Boolean selection. */
	return 0;
}

/* Selects component-wise between two lowered values of identical type. */
static int
select_value(
	struct ocl_builder *builder,
	const struct ocl_module *mod,
	uint32_t cond_ir,
	const struct ocl_val *true_val,
	const struct ocl_val *false_val,
	struct ocl_val *out_val)
{
	enum ocl_type_kind elem_kind;
	uint32_t width;
	uint32_t count;
	uint32_t comp;
	int error;

	/* Inspects element kind and width to dispatch Boolean vs numeric SELECT. */
	if (true_val->type_id != false_val->type_id)
		return EINVAL;
	if (true_val->is_builtin_ptr != 0U || false_val->is_builtin_ptr != 0U) {
		if (true_val->is_builtin_ptr == 0U || false_val->is_builtin_ptr == 0U ||
		    true_val->builtin_kind != false_val->builtin_kind ||
		    true_val->builtin_comp != false_val->builtin_comp)
			return ENOTSUP;
		kern_memset(out_val, 0, sizeof(*out_val));
		*out_val = *true_val;
		return 0;
	}
	error = ocl_module_type_elem_info(mod, true_val->type_id, &elem_kind, &width, &count);
	if (error != 0)
		return error;

	kern_memset(out_val, 0, sizeof(*out_val));
	out_val->valid = 1U;
	out_val->type_id = true_val->type_id;
	out_val->count = count;
	out_val->is_volatile = (true_val->is_volatile != 0U || false_val->is_volatile != 0U) ? 1U : 0U;

	/* Selects each component's low word (and high word for 64-bit values). */
	for (comp = 0U; comp < count; comp++) {
		if (elem_kind == OCL_TYPE_BOOL) {
			error = emit_select_bool(builder,
						 cond_ir,
						 true_val->lo[comp],
						 false_val->lo[comp],
						 &out_val->lo[comp]);
			if (error != 0)
				return error;
		} else {
			error = ocl_emit_select(builder,
						cond_ir,
						true_val->lo[comp],
						false_val->lo[comp],
						&out_val->lo[comp]);
			if (error != 0)
				return error;

			if (width == 64U) {
				error = ocl_emit_select(builder,
							cond_ir,
							true_val->hi[comp],
							false_val->hi[comp],
							&out_val->hi[comp]);
				if (error != 0)
					return error;
			}
		}
	}

	/* Succeeded: emitted component-wise value selection. */
	return 0;
}

/* Materializes a parsed module constant or undef into scalar IR values. */
static int
materialize_const(
	struct ocl_lower_ctx *ctx,
	uint32_t const_id,
	struct ocl_val *out_val)
{
	const struct ocl_const *con;
	enum ocl_type_kind elem_kind;
	uint32_t width;
	uint32_t count;
	uint32_t comp;
	int error;

	/* Looks up the constant metadata and its element layout. */
	con = &ctx->mod->consts[const_id];
	error = ocl_module_type_elem_info(ctx->mod, con->type_id, &elem_kind, &width, &count);
	if (error != 0)
		return error;

	kern_memset(out_val, 0, sizeof(*out_val));
	out_val->valid = 1U;
	out_val->type_id = con->type_id;
	out_val->count = count;

	/* Records compile-time constant metadata for fast paths. */
	if (count == 1U && elem_kind == OCL_TYPE_INT && width == 32U) {
		out_val->is_const_u32 = 1U;
		out_val->const_u32 = con->lo[0];
	}

	if (count == 1U && elem_kind == OCL_TYPE_BOOL) {
		out_val->is_const_bool = 1U;
		if (con->lo[0] != 0U)
			out_val->const_bool = 1U;
	}

	/* Emits one or two IR constant instructions per component. */
	for (comp = 0U; comp < count; comp++) {
		if (elem_kind == OCL_TYPE_BOOL) {
			error = emit_const_bool(ctx->builder, con->lo[comp] != 0U, &out_val->lo[comp]);
			if (error != 0)
				return error;
		} else if (elem_kind == OCL_TYPE_FLOAT) {
			error = emit_const_f32(ctx->builder, con->lo[comp], &out_val->lo[comp]);
			if (error != 0)
				return error;
		} else {
			error = ocl_emit_iconst(ctx->builder, con->lo[comp], &out_val->lo[comp]);
			if (error != 0)
				return error;

			if (width == 64U) {
				error = ocl_emit_iconst(ctx->builder, con->hi[comp], &out_val->hi[comp]);
				if (error != 0)
					return error;
			}
		}
	}

	/* Succeeded: constant materialized into IR values. */
	return 0;
}

/* Resolves a SPIR-V operand ID from frame locals, built-in variables or constants. */
static int
resolve_val(
	struct ocl_lower_ctx *ctx,
	const struct ocl_val *locals,
	uint32_t id,
	struct ocl_val *out_val,
	uint32_t word_offset)
{
	int error;

	/* Rejects out-of-range SPIR-V operand IDs. */
	if (id == 0U || id >= ctx->mod->bound) {
		ocl_diag_set(ctx->diag, 0U, word_offset, "operand references invalid SPIR-V id");
		return EINVAL;
	}

	/* Returns a local SSA value defined earlier in this call frame. */
	if (locals[id].valid != 0U) {
		*out_val = locals[id];
		return 0;
	}

	/* Returns a pointer handle for a module-scope built-in Input variable. */
	if (ctx->mod->vars[id].valid != 0U) {
		kern_memset(out_val, 0, sizeof(*out_val));
		out_val->valid = 1U;
		out_val->type_id = ctx->mod->vars[id].type_id;
		out_val->count = 1U;
		out_val->is_builtin_ptr = 1U;
		out_val->builtin_kind = ctx->mod->vars[id].builtin;
		out_val->builtin_comp = -1;
		return 0;
	}

	/* Materializes a module-scope constant or undef. */
	if (ctx->mod->consts[id].kind != OCL_CONST_NONE) {
		error = materialize_const(ctx, id, out_val);
		if (error != 0)
			return error;
		return 0;
	}

	/* Rejects operands referencing undefined SPIR-V IDs. */
	ocl_diag_set(ctx->diag, 0U, word_offset, "operand references undefined SPIR-V value");
	return EINVAL;
}

/* Lowers an OpLoad from a built-in Input variable or component pointer. */
static int
lower_load_builtin(
	struct ocl_lower_ctx *ctx,
	const struct ocl_val *ptr,
	uint32_t result_type,
	struct ocl_val *out_val,
	uint32_t word_offset)
{
	enum ocl_type_kind elem_kind;
	uint32_t width;
	uint32_t count;
	uint32_t comp;
	uint32_t axis;
	uint32_t wg;
	uint32_t grp_off;
	uint32_t wg_abs;
	uint32_t lsz;
	uint32_t lid;
	uint32_t goff;
	uint32_t prod;
	uint32_t base;
	uint32_t gid;
	int error;

	/* Validates the result type shape for the built-in load. */
	error = ocl_module_type_elem_info(ctx->mod, result_type, &elem_kind, &width, &count);
	if (error != 0 || elem_kind != OCL_TYPE_INT || (width != 32U && width != 64U)) {
		ocl_diag_set(ctx->diag, OCL_OP_LOAD, word_offset, "unsupported built-in load result type");
		return ENOTSUP;
	}

	kern_memset(out_val, 0, sizeof(*out_val));
	out_val->valid = 1U;
	out_val->type_id = result_type;
	out_val->count = count;

	/* Emits each component of the built-in using LOAD_SYSTEM and LOAD_PUSH. */
	for (comp = 0U; comp < count; comp++) {
		axis = comp;
		if (ptr->builtin_comp >= 0)
			axis = (uint32_t)ptr->builtin_comp;
		if (axis >= 3U) {
			ocl_diag_set(ctx->diag, OCL_OP_LOAD, word_offset, "built-in component index out of range");
			return EINVAL;
		}

		/* Selects the IR sequence matching the SPIR-V BuiltIn enumerant. */
		switch (ptr->builtin_kind) {
		case OCL_BUILTIN_LOCAL_INVOCATION_ID:
			error = emit_load_system(ctx->builder, DRV_GPU_IR_SYSTEM_LOCAL_ID_X + axis, &out_val->lo[comp]);
			if (error != 0)
				return error;
			break;

		case OCL_BUILTIN_WORKGROUP_ID:
			error = emit_load_system(ctx->builder, DRV_GPU_IR_SYSTEM_GROUP_ID_X + axis, &wg);
			if (error != 0)
				return error;
			error = emit_load_push(ctx->builder, OCL_FRONT_PUSH_GROUP_OFFSET + 4U * axis, &grp_off);
			if (error != 0)
				return error;
			error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IADD, wg, grp_off, &out_val->lo[comp]);
			if (error != 0)
				return error;
			break;

		case OCL_BUILTIN_LOCAL_INVOCATION_INDEX:
			error = emit_load_system(ctx->builder, DRV_GPU_IR_SYSTEM_LOCAL_INDEX, &out_val->lo[comp]);
			if (error != 0)
				return error;
			break;

		case OCL_BUILTIN_WORKGROUP_SIZE:
			error = emit_load_push(ctx->builder, OCL_FRONT_PUSH_LOCAL_SIZE + 4U * axis, &out_val->lo[comp]);
			if (error != 0)
				return error;
			break;

		case OCL_BUILTIN_GLOBAL_OFFSET:
			error = emit_load_push(ctx->builder, OCL_FRONT_PUSH_GLOBAL_OFFSET + 4U * axis, &out_val->lo[comp]);
			if (error != 0)
				return error;
			break;

		case OCL_BUILTIN_GLOBAL_SIZE:
			error = emit_load_push(ctx->builder, OCL_FRONT_PUSH_GLOBAL_SIZE + 4U * axis, &out_val->lo[comp]);
			if (error != 0)
				return error;
			break;

		case OCL_BUILTIN_NUM_WORKGROUPS:
			error = emit_load_push(ctx->builder, OCL_FRONT_PUSH_NUM_GROUPS + 4U * axis, &out_val->lo[comp]);
			if (error != 0)
				return error;
			break;

		case OCL_BUILTIN_GLOBAL_INVOCATION_ID:
			error = emit_load_system(ctx->builder, DRV_GPU_IR_SYSTEM_GROUP_ID_X + axis, &wg);
			if (error != 0)
				return error;
			error = emit_load_push(ctx->builder, OCL_FRONT_PUSH_GROUP_OFFSET + 4U * axis, &grp_off);
			if (error != 0)
				return error;
			error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IADD, wg, grp_off, &wg_abs);
			if (error != 0)
				return error;
			error = emit_load_push(ctx->builder, OCL_FRONT_PUSH_LOCAL_SIZE + 4U * axis, &lsz);
			if (error != 0)
				return error;
			error = emit_load_system(ctx->builder, DRV_GPU_IR_SYSTEM_LOCAL_ID_X + axis, &lid);
			if (error != 0)
				return error;
			error = emit_load_push(ctx->builder, OCL_FRONT_PUSH_GLOBAL_OFFSET + 4U * axis, &goff);
			if (error != 0)
				return error;
			error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IMUL, wg_abs, lsz, &prod);
			if (error != 0)
				return error;
			error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IADD, prod, lid, &base);
			if (error != 0)
				return error;
			error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IADD, base, goff, &gid);
			if (error != 0)
				return error;
			out_val->lo[comp] = gid;
			break;

		default:
			ocl_diag_set(ctx->diag, OCL_OP_LOAD, word_offset, "unsupported SPIR-V BuiltIn");
			return ENOTSUP;
		}

		/* Zero-extends 32-bit hardware IDs when the SPIR-V built-in is 64-bit. */
		if (width == 64U) {
			error = ocl_emit_iconst(ctx->builder, 0U, &out_val->hi[comp]);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: built-in load lowered to IR. */
	return 0;
}

/* Appends or merges an incoming predicated edge on target basic block. */
static int
add_block_edge(
	struct ocl_block *target,
	uint32_t pred_block,
	uint32_t pred_label,
	uint32_t uncond,
	uint32_t pred_ir)
{
	struct ocl_edge *grown;
	uint32_t new_cap;
	uint32_t idx;

	/* Merges duplicate edges from the same predecessor (e.g. identical branch targets). */
	for (idx = 0U; idx < target->edge_count; idx++) {
		if (target->edges[idx].pred_block == pred_block) {
			if (uncond != 0U) {
				target->edges[idx].uncond = 1U;
				target->edges[idx].pred_ir = 0U;
			}
			return 0;
		}
	}

	/* Grows the incoming edge list when needed. */
	if (target->edge_count >= target->edge_cap) {
		new_cap = target->edge_cap;
		if (new_cap == 0U)
			new_cap = LOWER_INIT_EDGES;
		else
			new_cap *= 2U;

		grown = kern_calloc(new_cap, sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;

		if (target->edges != NULL) {
			kern_memcpy(grown, target->edges, target->edge_count * sizeof(*grown));
			kern_free(target->edges);
		}

		target->edges = grown;
		target->edge_cap = new_cap;
	}

	/* Records the new incoming edge. */
	target->edges[target->edge_count].pred_block = pred_block;
	target->edges[target->edge_count].pred_label = pred_label;
	target->edges[target->edge_count].uncond = uncond;
	target->edges[target->edge_count].pred_ir = pred_ir;
	target->edge_count++;

	/* Succeeded: edge recorded on target block. */
	return 0;
}

/* Releases the basic block array and every block's incoming edge list. */
static void
free_blocks(
	struct ocl_block *blocks,
	uint32_t block_count)
{
	uint32_t idx;

	/* Ignores a null block array. */
	if (blocks == NULL)
		return;

	/* Frees each block's incoming edge array first. */
	for (idx = 0U; idx < block_count; idx++) {
		if (blocks[idx].edges != NULL)
			kern_free(blocks[idx].edges);
	}

	/* Frees the block descriptor array itself. */
	kern_free(blocks);
}

/* Scans a function body into basic blocks and resolves branch successor indices. */
static int
scan_blocks(
	struct ocl_lower_ctx *ctx,
	const struct ocl_func_span *span,
	struct ocl_block **out_blocks,
	uint32_t *out_count)
{
	struct ocl_block *blocks;
	struct ocl_block *grown;
	struct ocl_block *cur;
	size_t pos;
	uint32_t wc;
	uint32_t op;
	uint32_t count;
	uint32_t cap;
	uint32_t new_cap;
	uint32_t bi;
	uint32_t si;
	uint32_t target_idx;
	uint32_t tj;
	int in_block;

	/* Allocates the initial basic block array. */
	blocks = NULL;
	count = 0U;
	cap = 0U;
	in_block = 0;
	cur = NULL;

	/* Walks every instruction between the first OpLabel and OpFunctionEnd. */
	pos = span->body_word;
	while (pos < span->end_word) {
		wc = ctx->mod->words[pos] >> 16;
		op = ctx->mod->words[pos] & 0xFFFFU;

		/* Starts a new basic block at every OpLabel. */
		if (op == OCL_OP_LABEL) {
			if (in_block != 0 || wc != 2U) {
				ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed OpLabel or unterminated block");
				free_blocks(blocks, count);
				return EINVAL;
			}

			if (count >= cap) {
				new_cap = cap;
				if (new_cap == 0U)
					new_cap = LOWER_INIT_BLOCKS;
				else
					new_cap *= 2U;

				grown = kern_calloc(new_cap, sizeof(*grown));
				if (grown == NULL) {
					ocl_diag_set(ctx->diag, op, (uint32_t)pos, "out of memory scanning basic blocks");
					free_blocks(blocks, count);
					return ENOMEM;
				}

				if (blocks != NULL) {
					kern_memcpy(grown, blocks, count * sizeof(*grown));
					kern_free(blocks);
				}

				blocks = grown;
				cap = new_cap;
			}

			cur = &blocks[count];
			kern_memset(cur, 0, sizeof(*cur));
			cur->label_id = ctx->mod->words[pos + 1U];
			cur->start_word = (uint32_t)(pos + wc);
			count++;
			in_block = 1;
			pos += wc;
			continue;
		}

		/* Rejects instructions outside any basic block. */
		if (in_block == 0) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "instruction outside basic block");
			free_blocks(blocks, count);
			return EINVAL;
		}

		/* Rejects unsupported barriers, switches, loops and function-scope variables. */
		if (op == OCL_OP_CONTROL_BARRIER || op == OCL_OP_MEMORY_BARRIER) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "barriers are not supported yet");
			free_blocks(blocks, count);
			return ENOTSUP;
		}

		if (op == OCL_OP_LOOP_MERGE) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "loops are not supported yet");
			free_blocks(blocks, count);
			return ENOTSUP;
		}

		if (op == OCL_OP_SWITCH) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "switch is not supported yet");
			free_blocks(blocks, count);
			return ENOTSUP;
		}

		if (op == OCL_OP_VARIABLE) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "private memory is not supported yet");
			free_blocks(blocks, count);
			return ENOTSUP;
		}

		/* Records block terminators and successor labels. */
		if (op == OCL_OP_BRANCH) {
			if (wc != 2U) {
				ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed OpBranch instruction");
				free_blocks(blocks, count);
				return EINVAL;
			}
			cur->term_word = (uint32_t)pos;
			cur->term_op = op;
			cur->succ_count = 1U;
			cur->succ_labels[0] = ctx->mod->words[pos + 1U];
			in_block = 0;
		} else if (op == OCL_OP_BRANCH_CONDITIONAL) {
			if (wc < 4U) {
				ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed OpBranchConditional instruction");
				free_blocks(blocks, count);
				return EINVAL;
			}
			cur->term_word = (uint32_t)pos;
			cur->term_op = op;
			cur->cond_id = ctx->mod->words[pos + 1U];
			cur->succ_count = 2U;
			cur->succ_labels[0] = ctx->mod->words[pos + 2U];
			cur->succ_labels[1] = ctx->mod->words[pos + 3U];
			in_block = 0;
		} else if (op == OCL_OP_RETURN || op == OCL_OP_RETURN_VALUE || op == OCL_OP_UNREACHABLE) {
			cur->term_word = (uint32_t)pos;
			cur->term_op = op;
			cur->succ_count = 0U;
			in_block = 0;
		}

		pos += wc;
	}

	/* Requires at least one terminated basic block. */
	if (count == 0U || in_block != 0) {
		ocl_diag_set(ctx->diag, OCL_OP_FUNCTION, span->start_word, "malformed or unterminated basic block");
		free_blocks(blocks, count);
		return EINVAL;
	}

	/* Resolves every successor label ID to its block index. */
	for (bi = 0U; bi < count; bi++) {
		for (si = 0U; si < blocks[bi].succ_count; si++) {
			target_idx = OCL_SPV_NO_INDEX;
			for (tj = 0U; tj < count; tj++) {
				if (blocks[tj].label_id == blocks[bi].succ_labels[si]) {
					target_idx = tj;
					break;
				}
			}

			if (target_idx == OCL_SPV_NO_INDEX) {
				ocl_diag_set(ctx->diag, blocks[bi].term_op, blocks[bi].term_word, "branch target label not found");
				free_blocks(blocks, count);
				return EINVAL;
			}

			blocks[bi].succ[si] = target_idx;
		}
	}

	/* Succeeded: returns the scanned block graph. */
	*out_blocks = blocks;
	*out_count = count;
	return 0;
}

/* Performs iterative DFS to reject cycles (loops) and produce topological order. */
static int
topo_sort_blocks(
	struct ocl_lower_ctx *ctx,
	const struct ocl_block *blocks,
	uint32_t block_count,
	uint32_t *out_topo,
	uint32_t *out_topo_count)
{
	struct ocl_dfs_frame *stack;
	uint8_t *color;
	uint32_t *post;
	uint32_t sp;
	uint32_t post_count;
	uint32_t cur_blk;
	uint32_t next_idx;
	uint32_t succ_blk;
	uint32_t idx;

	/* Allocates working arrays for iterative DFS and post-order capture. */
	stack = kern_calloc(block_count, sizeof(*stack));
	if (stack == NULL) {
		ocl_diag_set(ctx->diag, 0U, 0U, "out of memory sorting CFG");
		return ENOMEM;
	}

	color = kern_calloc(block_count, sizeof(*color));
	if (color == NULL) {
		kern_free(stack);
		ocl_diag_set(ctx->diag, 0U, 0U, "out of memory sorting CFG");
		return ENOMEM;
	}

	post = kern_calloc(block_count, sizeof(*post));
	if (post == NULL) {
		kern_free(color);
		kern_free(stack);
		ocl_diag_set(ctx->diag, 0U, 0U, "out of memory sorting CFG");
		return ENOMEM;
	}

	/* Traverses reachable blocks starting from the entry block (index 0). */
	sp = 0U;
	post_count = 0U;
	color[0] = LOWER_DFS_VISITING;
	stack[sp].block = 0U;
	stack[sp].next_succ = 0U;
	sp++;

	while (sp > 0U) {
		cur_blk = stack[sp - 1U].block;
		next_idx = stack[sp - 1U].next_succ;
		if (next_idx < blocks[cur_blk].succ_count) {
			stack[sp - 1U].next_succ++;
			succ_blk = blocks[cur_blk].succ[next_idx];
			if (color[succ_blk] == LOWER_DFS_VISITING) {
				ocl_diag_set(ctx->diag, blocks[cur_blk].term_op, blocks[cur_blk].term_word, "loops are not supported yet");
				kern_free(post);
				kern_free(color);
				kern_free(stack);
				return ENOTSUP;
			}

			if (color[succ_blk] == LOWER_DFS_UNVISITED) {
				color[succ_blk] = LOWER_DFS_VISITING;
				stack[sp].block = succ_blk;
				stack[sp].next_succ = 0U;
				sp++;
			}
		} else {
			color[cur_blk] = LOWER_DFS_DONE;
			post[post_count] = cur_blk;
			post_count++;
			sp--;
		}
	}

	/* Reverses post-order into topological order so every predecessor precedes its targets. */
	for (idx = 0U; idx < post_count; idx++)
		out_topo[idx] = post[post_count - 1U - idx];

	kern_free(post);
	kern_free(color);
	kern_free(stack);

	/* Succeeded: acyclic CFG sorted in topological order. */
	*out_topo_count = post_count;
	return 0;
}

/* Computes the execution predicate of a basic block from its incoming edges. */
static int
compute_block_predicate(
	struct ocl_builder *builder,
	const struct ocl_block *block,
	int is_entry,
	int caller_uncond,
	uint32_t caller_pred_ir,
	int *out_uncond,
	uint32_t *out_pred_ir)
{
	uint32_t idx;
	uint32_t acc;
	int error;

	/* The entry block inherits the caller's execution predicate directly. */
	if (is_entry != 0) {
		*out_uncond = caller_uncond;
		*out_pred_ir = caller_pred_ir;
		return 0;
	}

	/* Any unconditional incoming edge makes this block run for every lane. */
	for (idx = 0U; idx < block->edge_count; idx++) {
		if (block->edges[idx].uncond != 0U) {
			*out_uncond = 1;
			*out_pred_ir = 0U;
			return 0;
		}
	}

	/* Combines all incoming conditional edge predicates with Boolean OR. */
	acc = block->edges[0].pred_ir;
	for (idx = 1U; idx < block->edge_count; idx++) {
		error = ocl_emit_binop(builder, DRV_GPU_IR_OR, acc, block->edges[idx].pred_ir, &acc);
		if (error != 0)
			return error;
	}

	/* Succeeded: returns the predicated block mask. */
	*out_uncond = 0;
	*out_pred_ir = acc;
	return 0;
}

/* Lowers an OpPhi instruction by chaining selections across incoming edge predicates. */
static int
lower_phi(
	struct ocl_lower_ctx *ctx,
	const struct ocl_block *block,
	const struct ocl_val *locals,
	size_t pos,
	uint32_t wc,
	struct ocl_val *out_val)
{
	struct ocl_val acc;
	struct ocl_val cand;
	struct ocl_val merged;
	uint32_t idx;
	uint32_t ei;
	uint32_t val_id;
	uint32_t pred_label;
	int found_edge;
	int has_acc;
	int error;

	/* OpPhi carries result type, result ID and (value, label) pairs. */
	if (wc < 5U || ((wc - 3U) & 1U) != 0U) {
		ocl_diag_set(ctx->diag, OCL_OP_PHI, (uint32_t)pos, "malformed OpPhi instruction");
		return EINVAL;
	}

	/* Merges every reachable incoming predecessor value using its edge predicate. */
	has_acc = 0;
	kern_memset(&acc, 0, sizeof(acc));
	for (idx = 3U; idx < wc; idx += 2U) {
		val_id = ctx->mod->words[pos + idx];
		pred_label = ctx->mod->words[pos + idx + 1U];

		found_edge = -1;
		for (ei = 0U; ei < block->edge_count; ei++) {
			if (block->edges[ei].pred_label == pred_label) {
				found_edge = (int)ei;
				break;
			}
		}

		/* Skips pairs originating from unreachable predecessor blocks. */
		if (found_edge < 0)
			continue;

		error = resolve_val(ctx, locals, val_id, &cand, (uint32_t)pos);
		if (error != 0)
			return error;

		if (has_acc == 0) {
			acc = cand;
			has_acc = 1;
		} else if (block->edges[found_edge].uncond != 0U) {
			acc = cand;
		} else {
			error = select_value(ctx->builder,
					     ctx->mod,
					     block->edges[found_edge].pred_ir,
					     &cand,
					     &acc,
					     &merged);
			if (error != 0)
				return error;
			acc = merged;
		}
	}

	/* Requires at least one reachable incoming value. */
	if (has_acc == 0) {
		ocl_diag_set(ctx->diag, OCL_OP_PHI, (uint32_t)pos, "OpPhi has no reachable predecessor");
		return EINVAL;
	}

	/* Succeeded: returns the merged SSA value. */
	*out_val = acc;
	return 0;
}

/* Lowers one scalar 32-bit float comparison with IEEE-754 NaN ordering semantics. */
static int
lower_float_cmp(
	struct ocl_builder *builder,
	uint32_t op,
	uint32_t a,
	uint32_t b,
	uint32_t *out_bool)
{
	uint32_t lt_ab;
	uint32_t lt_ba;
	uint32_t tmp;
	int error;

	/* Maps each ordered and unordered SPIR-V float comparison to IR ops. */
	switch (op) {
	case OCL_OP_F_ORD_EQUAL:
		error = ocl_emit_binop(builder, DRV_GPU_IR_FEQ, a, b, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_F_ORD_NOT_EQUAL:
		error = ocl_emit_binop(builder, DRV_GPU_IR_FLT, a, b, &lt_ab);
		if (error != 0)
			return error;
		error = ocl_emit_binop(builder, DRV_GPU_IR_FLT, b, a, &lt_ba);
		if (error != 0)
			return error;
		error = ocl_emit_binop(builder, DRV_GPU_IR_OR, lt_ab, lt_ba, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_F_ORD_LESS_THAN:
		error = ocl_emit_binop(builder, DRV_GPU_IR_FLT, a, b, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_F_ORD_GREATER_THAN:
		error = ocl_emit_binop(builder, DRV_GPU_IR_FLT, b, a, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_F_ORD_GREATER_THAN_EQUAL:
		error = ocl_emit_binop(builder, DRV_GPU_IR_FGE, a, b, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_F_ORD_LESS_THAN_EQUAL:
		error = ocl_emit_binop(builder, DRV_GPU_IR_FGE, b, a, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_F_UNORD_NOT_EQUAL:
		error = ocl_emit_binop(builder, DRV_GPU_IR_FNEU, a, b, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_F_UNORD_EQUAL:
		error = ocl_emit_binop(builder, DRV_GPU_IR_FLT, a, b, &lt_ab);
		if (error != 0)
			return error;
		error = ocl_emit_binop(builder, DRV_GPU_IR_FLT, b, a, &lt_ba);
		if (error != 0)
			return error;
		error = ocl_emit_binop(builder, DRV_GPU_IR_OR, lt_ab, lt_ba, &tmp);
		if (error != 0)
			return error;
		error = ocl_emit_uop(builder, DRV_GPU_IR_NOT, tmp, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_F_UNORD_LESS_THAN:
		error = ocl_emit_binop(builder, DRV_GPU_IR_FGE, a, b, &tmp);
		if (error != 0)
			return error;
		error = ocl_emit_uop(builder, DRV_GPU_IR_NOT, tmp, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_F_UNORD_GREATER_THAN:
		error = ocl_emit_binop(builder, DRV_GPU_IR_FGE, b, a, &tmp);
		if (error != 0)
			return error;
		error = ocl_emit_uop(builder, DRV_GPU_IR_NOT, tmp, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_F_UNORD_LESS_THAN_EQUAL:
		error = ocl_emit_binop(builder, DRV_GPU_IR_FLT, b, a, &tmp);
		if (error != 0)
			return error;
		error = ocl_emit_uop(builder, DRV_GPU_IR_NOT, tmp, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_F_UNORD_GREATER_THAN_EQUAL:
		error = ocl_emit_binop(builder, DRV_GPU_IR_FLT, a, b, &tmp);
		if (error != 0)
			return error;
		error = ocl_emit_uop(builder, DRV_GPU_IR_NOT, tmp, out_bool);
		if (error != 0)
			return error;
		return 0;

	default:
		return ENOTSUP;
	}
}

/* Lowers one scalar 32-bit integer comparison into an IR Boolean. */
static int
lower_int_cmp32(
	struct ocl_builder *builder,
	uint32_t op,
	uint32_t a,
	uint32_t b,
	uint32_t *out_bool)
{
	int error;

	/* Maps each SPIR-V integer comparison directly to an IR comparison. */
	switch (op) {
	case OCL_OP_I_EQUAL:
		error = ocl_emit_binop(builder, DRV_GPU_IR_IEQ, a, b, out_bool);
		break;
	case OCL_OP_I_NOT_EQUAL:
		error = ocl_emit_binop(builder, DRV_GPU_IR_INE, a, b, out_bool);
		break;
	case OCL_OP_U_LESS_THAN:
		error = ocl_emit_binop(builder, DRV_GPU_IR_ULT, a, b, out_bool);
		break;
	case OCL_OP_U_GREATER_THAN_EQUAL:
		error = ocl_emit_binop(builder, DRV_GPU_IR_UGE, a, b, out_bool);
		break;
	case OCL_OP_U_GREATER_THAN:
		error = ocl_emit_binop(builder, DRV_GPU_IR_ULT, b, a, out_bool);
		break;
	case OCL_OP_U_LESS_THAN_EQUAL:
		error = ocl_emit_binop(builder, DRV_GPU_IR_UGE, b, a, out_bool);
		break;
	case OCL_OP_S_LESS_THAN:
		error = ocl_emit_binop(builder, DRV_GPU_IR_ILT, a, b, out_bool);
		break;
	case OCL_OP_S_GREATER_THAN_EQUAL:
		error = ocl_emit_binop(builder, DRV_GPU_IR_IGE, a, b, out_bool);
		break;
	case OCL_OP_S_GREATER_THAN:
		error = ocl_emit_binop(builder, DRV_GPU_IR_ILT, b, a, out_bool);
		break;
	case OCL_OP_S_LESS_THAN_EQUAL:
		error = ocl_emit_binop(builder, DRV_GPU_IR_IGE, b, a, out_bool);
		break;
	default:
		return ENOTSUP;
	}

	if (error != 0)
		return error;

	/* Succeeded: emitted 32-bit integer comparison. */
	return 0;
}

/* Converts a non-negative 32-bit float into an unsigned 64-bit integer pair. */
static int
lower_f32_to_u64(
	struct ocl_builder *builder,
	uint32_t x,
	uint32_t *out_lo,
	uint32_t *out_hi)
{
	uint32_t two_p32;
	uint32_t two_m32;
	uint32_t scaled;
	uint32_t hi_f;
	uint32_t hi_scaled;
	uint32_t rem_f;
	int error;

	/* Splits x into floor(x * 2^-32) for hi and the exact remainder for lo. */
	error = emit_const_f32(builder, LOWER_F32_TWO_POW_32_BITS, &two_p32);
	if (error != 0)
		return error;

	error = emit_const_f32(builder, LOWER_F32_TWO_POW_M32_BITS, &two_m32);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_FMUL, x, two_m32, &scaled);
	if (error != 0)
		return error;

	error = ocl_emit_uop(builder, DRV_GPU_IR_FLOOR, scaled, &hi_f);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_FMUL, hi_f, two_p32, &hi_scaled);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_FSUB, x, hi_scaled, &rem_f);
	if (error != 0)
		return error;

	error = ocl_emit_uop(builder, DRV_GPU_IR_F2U, rem_f, out_lo);
	if (error != 0)
		return error;

	error = ocl_emit_uop(builder, DRV_GPU_IR_F2U, hi_f, out_hi);
	if (error != 0)
		return error;

	/* Succeeded: converted float to u64 pair. */
	return 0;
}

/* Lowers integer width conversions, pointer-integer casts and int/float conversions. */
static int
lower_convert(
	struct ocl_lower_ctx *ctx,
	uint32_t op,
	uint32_t result_type,
	const struct ocl_val *src,
	struct ocl_val *out_val,
	uint32_t word_offset)
{
	enum ocl_type_kind src_kind;
	enum ocl_type_kind dst_kind;
	uint32_t src_width;
	uint32_t dst_width;
	uint32_t src_count;
	uint32_t dst_count;
	uint32_t comp;
	uint32_t c31;
	uint32_t two_p32;
	uint32_t f_hi;
	uint32_t f_lo;
	uint32_t scaled_hi;
	uint32_t zero_f;
	uint32_t is_neg;
	uint32_t abs_x;
	uint32_t u_lo;
	uint32_t u_hi;
	uint32_t neg_lo;
	uint32_t neg_hi;
	uint32_t abs_lo;
	uint32_t abs_hi;
	uint32_t mag_f;
	uint32_t neg_f;
	uint32_t zero_i;
	int error;

	/* Verifies matching component counts between source and destination types. */
	error = ocl_module_type_elem_info(ctx->mod, src->type_id, &src_kind, &src_width, &src_count);
	if (error != 0)
		return error;

	error = ocl_module_type_elem_info(ctx->mod, result_type, &dst_kind, &dst_width, &dst_count);
	if (error != 0)
		return error;

	if (src_count != dst_count) {
		ocl_diag_set(ctx->diag, op, word_offset, "conversion component count mismatch");
		return EINVAL;
	}

	kern_memset(out_val, 0, sizeof(*out_val));
	out_val->valid = 1U;
	out_val->type_id = result_type;
	out_val->count = dst_count;

	/* Lowers each component according to the SPIR-V conversion opcode. */
	for (comp = 0U; comp < dst_count; comp++) {
		switch (op) {
		case OCL_OP_U_CONVERT:
		case OCL_OP_CONVERT_PTR_TO_U:
		case OCL_OP_CONVERT_U_TO_PTR:
			out_val->lo[comp] = src->lo[comp];
			if (dst_width == 64U) {
				if (src_width == 64U) {
					out_val->hi[comp] = src->hi[comp];
				} else {
					error = ocl_emit_iconst(ctx->builder, 0U, &out_val->hi[comp]);
					if (error != 0)
						return error;
				}
			}
			break;

		case OCL_OP_S_CONVERT:
			out_val->lo[comp] = src->lo[comp];
			if (dst_width == 64U) {
				if (src_width == 64U) {
					out_val->hi[comp] = src->hi[comp];
				} else {
					error = ocl_emit_iconst(ctx->builder, LOWER_SIGN_SHIFT, &c31);
					if (error != 0)
						return error;
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_ASR, src->lo[comp], c31, &out_val->hi[comp]);
					if (error != 0)
						return error;
				}
			}
			break;

		case OCL_OP_CONVERT_S_TO_F:
			if (src_width == 32U) {
				error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_I2F, src->lo[comp], &out_val->lo[comp]);
				if (error != 0)
					return error;
			} else {
				/* Converts signed 64-bit integer via unsigned magnitude and sign restoration. */
				error = ocl_emit_iconst(ctx->builder, 0U, &zero_i);
				if (error != 0)
					return error;
				error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_ILT, src->hi[comp], zero_i, &is_neg);
				if (error != 0)
					return error;
				error = ocl_ptr_sub64(ctx->builder, zero_i, zero_i, src->lo[comp], src->hi[comp], &neg_lo, &neg_hi);
				if (error != 0)
					return error;
				error = ocl_emit_select(ctx->builder, is_neg, neg_lo, src->lo[comp], &abs_lo);
				if (error != 0)
					return error;
				error = ocl_emit_select(ctx->builder, is_neg, neg_hi, src->hi[comp], &abs_hi);
				if (error != 0)
					return error;
				error = emit_const_f32(ctx->builder, LOWER_F32_TWO_POW_32_BITS, &two_p32);
				if (error != 0)
					return error;
				error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_U2F, abs_hi, &f_hi);
				if (error != 0)
					return error;
				error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_U2F, abs_lo, &f_lo);
				if (error != 0)
					return error;
				error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_FMUL, f_hi, two_p32, &scaled_hi);
				if (error != 0)
					return error;
				error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_FADD, scaled_hi, f_lo, &mag_f);
				if (error != 0)
					return error;
				error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_FNEG, mag_f, &neg_f);
				if (error != 0)
					return error;
				error = ocl_emit_select(ctx->builder, is_neg, neg_f, mag_f, &out_val->lo[comp]);
				if (error != 0)
					return error;
			}
			break;

		case OCL_OP_CONVERT_U_TO_F:
			if (src_width == 32U) {
				error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_U2F, src->lo[comp], &out_val->lo[comp]);
				if (error != 0)
					return error;
			} else {
				error = emit_const_f32(ctx->builder, LOWER_F32_TWO_POW_32_BITS, &two_p32);
				if (error != 0)
					return error;
				error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_U2F, src->hi[comp], &f_hi);
				if (error != 0)
					return error;
				error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_U2F, src->lo[comp], &f_lo);
				if (error != 0)
					return error;
				error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_FMUL, f_hi, two_p32, &scaled_hi);
				if (error != 0)
					return error;
				error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_FADD, scaled_hi, f_lo, &out_val->lo[comp]);
				if (error != 0)
					return error;
			}
			break;

		case OCL_OP_CONVERT_F_TO_U:
			if (dst_width == 32U) {
				error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_F2U, src->lo[comp], &out_val->lo[comp]);
				if (error != 0)
					return error;
			} else {
				error = lower_f32_to_u64(ctx->builder, src->lo[comp], &out_val->lo[comp], &out_val->hi[comp]);
				if (error != 0)
					return error;
			}
			break;

		case OCL_OP_CONVERT_F_TO_S:
			if (dst_width == 32U) {
				error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_F2I, src->lo[comp], &out_val->lo[comp]);
				if (error != 0)
					return error;
			} else {
				error = emit_const_f32(ctx->builder, LOWER_F32_ZERO_BITS, &zero_f);
				if (error != 0)
					return error;
				error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_FLT, src->lo[comp], zero_f, &is_neg);
				if (error != 0)
					return error;
				error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_FABS, src->lo[comp], &abs_x);
				if (error != 0)
					return error;
				error = lower_f32_to_u64(ctx->builder, abs_x, &u_lo, &u_hi);
				if (error != 0)
					return error;
				error = ocl_emit_iconst(ctx->builder, 0U, &zero_i);
				if (error != 0)
					return error;
				error = ocl_ptr_sub64(ctx->builder, zero_i, zero_i, u_lo, u_hi, &neg_lo, &neg_hi);
				if (error != 0)
					return error;
				error = ocl_emit_select(ctx->builder, is_neg, neg_lo, u_lo, &out_val->lo[comp]);
				if (error != 0)
					return error;
				error = ocl_emit_select(ctx->builder, is_neg, neg_hi, u_hi, &out_val->hi[comp]);
				if (error != 0)
					return error;
			}
			break;

		default:
			ocl_diag_set(ctx->diag, op, word_offset, "unsupported conversion opcode");
			return ENOTSUP;
		}
	}

	/* Succeeded: emitted conversion sequence. */
	return 0;
}

/* Lowers OpBitcast between same-total-bit-width scalars, vectors or pointers. */
static int
lower_bitcast(
	struct ocl_lower_ctx *ctx,
	uint32_t result_type,
	const struct ocl_val *src,
	struct ocl_val *out_val,
	uint32_t word_offset)
{
	enum ocl_type_kind src_kind;
	enum ocl_type_kind dst_kind;
	uint32_t src_width;
	uint32_t dst_width;
	uint32_t src_count;
	uint32_t dst_count;
	uint32_t words[8];
	uint32_t src_words;
	uint32_t dst_words;
	uint32_t comp;
	uint32_t wi;
	int error;

	/* Rejects bitcasts involving Booleans or mismatched total bit widths. */
	error = ocl_module_type_elem_info(ctx->mod, src->type_id, &src_kind, &src_width, &src_count);
	if (error != 0 || src_kind == OCL_TYPE_BOOL) {
		ocl_diag_set(ctx->diag, OCL_OP_BITCAST, word_offset, "unsupported source type in OpBitcast");
		return ENOTSUP;
	}

	error = ocl_module_type_elem_info(ctx->mod, result_type, &dst_kind, &dst_width, &dst_count);
	if (error != 0 || dst_kind == OCL_TYPE_BOOL) {
		ocl_diag_set(ctx->diag, OCL_OP_BITCAST, word_offset, "unsupported destination type in OpBitcast");
		return ENOTSUP;
	}

	src_words = src_count * (src_width / 32U);
	dst_words = dst_count * (dst_width / 32U);
	if (src_words != dst_words || src_words > 8U) {
		ocl_diag_set(ctx->diag, OCL_OP_BITCAST, word_offset, "OpBitcast bit width mismatch");
		return EINVAL;
	}

	/* Flattens source words and repacks them into destination components. */
	wi = 0U;
	for (comp = 0U; comp < src_count; comp++) {
		words[wi] = src->lo[comp];
		wi++;
		if (src_width == 64U) {
			words[wi] = src->hi[comp];
			wi++;
		}
	}

	kern_memset(out_val, 0, sizeof(*out_val));
	out_val->valid = 1U;
	out_val->type_id = result_type;
	out_val->count = dst_count;
	out_val->is_volatile = src->is_volatile;

	wi = 0U;
	for (comp = 0U; comp < dst_count; comp++) {
		out_val->lo[comp] = words[wi];
		wi++;
		if (dst_width == 64U) {
			out_val->hi[comp] = words[wi];
			wi++;
		}
	}

	/* Succeeded: reinterpreted scalar words without emitting extra IR. */
	return 0;
}

/* Lowers one OpenCL.std extended instruction on 32-bit float scalars or vectors. */
static int
lower_opencl_std(
	struct ocl_lower_ctx *ctx,
	const struct ocl_val *locals,
	size_t pos,
	uint32_t wc,
	uint32_t result_type,
	uint32_t result_id,
	struct ocl_val *out_val)
{
	struct ocl_val a;
	struct ocl_val b;
	struct ocl_val c;
	enum ocl_type_kind elem_kind;
	enum drv_gpu_shader_ir_op ir_op;
	uint32_t width;
	uint32_t count;
	uint32_t set_id;
	uint32_t ext_op;
	uint32_t comp;
	uint32_t prod;
	uint32_t src2[2];
	uint32_t no_con;
	int error;

	/* OpExtInst carries result type, result ID, import set ID, ext opcode and operands. */
	if (wc < 6U) {
		ocl_diag_set(ctx->diag, OCL_OP_EXT_INST, (uint32_t)pos, "malformed OpExtInst instruction");
		return EINVAL;
	}

	set_id = ctx->mod->words[pos + 3U];
	ext_op = ctx->mod->words[pos + 4U];
	if (set_id == 0U || set_id != ctx->mod->opencl_std_id) {
		ocl_diag_set(ctx->diag, OCL_OP_EXT_INST, (uint32_t)pos, "unsupported extended instruction set");
		return ENOTSUP;
	}

	/* Verifies that the result type is a 32-bit float scalar or vector. */
	error = ocl_module_type_elem_info(ctx->mod, result_type, &elem_kind, &width, &count);
	if (error != 0 || elem_kind != OCL_TYPE_FLOAT || width != 32U) {
		ocl_diag_set(ctx->diag, OCL_OP_EXT_INST, (uint32_t)pos, "unsupported OpenCL.std instruction");
		return ENOTSUP;
	}

	kern_memset(out_val, 0, sizeof(*out_val));
	out_val->valid = 1U;
	out_val->type_id = result_type;
	out_val->count = count;

	no_con = 0U;
	if (ctx->contraction_off != 0U || ctx->mod->decors[result_id].no_contraction != 0U)
		no_con = 1U;

	/* Lowers the supported OpenCL.std math operations component-wise. */
	switch (ext_op) {
	case OCL_STD_FMA:
		ocl_diag_set(ctx->diag, OCL_OP_EXT_INST, (uint32_t)pos, "OpenCL.std fma requires a single-rounding FMA instruction");
		return ENOTSUP;

	case OCL_STD_MAD:
		if (wc != 8U) {
			ocl_diag_set(ctx->diag, OCL_OP_EXT_INST, (uint32_t)pos, "malformed mad OpenCL.std instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 5U], &a, (uint32_t)pos);
		if (error != 0)
			return error;
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 6U], &b, (uint32_t)pos);
		if (error != 0)
			return error;
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 7U], &c, (uint32_t)pos);
		if (error != 0)
			return error;

		for (comp = 0U; comp < count; comp++) {
			src2[0] = a.lo[comp];
			src2[1] = b.lo[comp];
			error = ocl_emit_inst(ctx->builder, DRV_GPU_IR_FMUL, 0U, 0U, 0U, no_con, src2, 2U, 1, &prod);
			if (error != 0)
				return error;
			src2[0] = prod;
			src2[1] = c.lo[comp];
			error = ocl_emit_inst(ctx->builder, DRV_GPU_IR_FADD, 0U, 0U, 0U, no_con, src2, 2U, 1, &out_val->lo[comp]);
			if (error != 0)
				return error;
		}
		return 0;

	case OCL_STD_FABS:
	case OCL_STD_SQRT:
	case OCL_STD_RSQRT:
	case OCL_STD_FLOOR:
	case OCL_STD_TRUNC:
		if (wc != 6U) {
			ocl_diag_set(ctx->diag, OCL_OP_EXT_INST, (uint32_t)pos, "malformed unary OpenCL.std instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 5U], &a, (uint32_t)pos);
		if (error != 0)
			return error;

		for (comp = 0U; comp < count; comp++) {
			ir_op = DRV_GPU_IR_FABS;
			if (ext_op == OCL_STD_SQRT)
				ir_op = DRV_GPU_IR_SQRT;
			else if (ext_op == OCL_STD_RSQRT)
				ir_op = DRV_GPU_IR_RSQ;
			else if (ext_op == OCL_STD_FLOOR)
				ir_op = DRV_GPU_IR_FLOOR;
			else if (ext_op == OCL_STD_TRUNC)
				ir_op = DRV_GPU_IR_FTRUNC;

			error = ocl_emit_uop(ctx->builder, ir_op, a.lo[comp], &out_val->lo[comp]);
			if (error != 0)
				return error;
		}
		return 0;

	case OCL_STD_FMIN:
	case OCL_STD_FMAX:
		if (wc != 7U) {
			ocl_diag_set(ctx->diag, OCL_OP_EXT_INST, (uint32_t)pos, "malformed binary OpenCL.std instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 5U], &a, (uint32_t)pos);
		if (error != 0)
			return error;
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 6U], &b, (uint32_t)pos);
		if (error != 0)
			return error;

		for (comp = 0U; comp < count; comp++) {
			if (ext_op == OCL_STD_FMIN)
				error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_FMIN, a.lo[comp], b.lo[comp], &out_val->lo[comp]);
			else
				error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_FMAX, a.lo[comp], b.lo[comp], &out_val->lo[comp]);
			if (error != 0)
				return error;
		}
		return 0;

	default:
		ocl_diag_set(ctx->diag, OCL_OP_EXT_INST, (uint32_t)pos, "unsupported OpenCL.std instruction");
		return ENOTSUP;
	}
}

/* Lowers one non-terminator instruction inside a basic block. */
static int
lower_instruction(
	struct ocl_lower_ctx *ctx,
	const struct ocl_block *block,
	struct ocl_val *locals,
	size_t pos,
	uint32_t wc,
	uint32_t op,
	int blk_uncond,
	uint32_t blk_pred_ir,
	uint32_t depth)
{
	struct ocl_val lhs;
	struct ocl_val rhs;
	struct ocl_val cond_val;
	struct ocl_val res;
	struct ocl_val chain_indices[LOWER_MAX_CHAIN_INDICES];
	struct ocl_val call_args[OCL_FRONT_MAX_ARGS];
	enum ocl_type_kind elem_kind;
	const struct ocl_func_span *callee;
	uint32_t result_type;
	uint32_t result_id;
	uint32_t width;
	uint32_t count;
	uint32_t comp;
	uint32_t idx;
	uint32_t mem_access;
	uint32_t src2[2];
	uint32_t no_con;
	uint32_t rcp_val;
	uint32_t zero_i;
	uint32_t not_a;
	uint32_t not_b;
	uint32_t term1;
	uint32_t term2;
	uint32_t callee_id;
	uint32_t callee_idx;
	uint32_t call_argc;
	uint32_t cond_ir;
	uint32_t c_idx;
	uint32_t eq_idx;
	uint32_t sel_idx;
	int is_volatile;
	int has_element;
	int predicated;
	int error;

	/* Ignores debug metadata and structured selection merge hints. */
	if (op == OCL_OP_NOP ||
	    op == OCL_OP_LINE ||
	    op == OCL_OP_NO_LINE ||
	    op == OCL_OP_SELECTION_MERGE)
		return 0;

	predicated = 0;
	if (blk_uncond == 0)
		predicated = 1;

	/* Handles OpStore separately because it defines no result ID. */
	if (op == OCL_OP_STORE) {
		if (wc < 3U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed OpStore instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 1U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		if (lhs.is_builtin_ptr != 0U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "cannot store to Input built-in variable");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 2U], &rhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = ocl_ptr_store_global(ctx->builder,
					     ctx->mod,
					     &lhs,
					     &rhs,
					     predicated,
					     blk_pred_ir,
					     (uint32_t)pos,
					     ctx->diag);
		if (error != 0)
			return error;
		return 0;
	}

	/* All remaining supported body instructions produce a typed Result ID. */
	if (wc < 3U) {
		ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed SPIR-V instruction");
		return EINVAL;
	}

	result_type = ctx->mod->words[pos + 1U];
	result_id = ctx->mod->words[pos + 2U];
	if (result_type == 0U || result_type >= ctx->mod->bound || result_id == 0U || result_id >= ctx->mod->bound) {
		ocl_diag_set(ctx->diag, op, (uint32_t)pos, "invalid result type or result id");
		return EINVAL;
	}

	kern_memset(&res, 0, sizeof(res));
	no_con = 0U;
	if (ctx->contraction_off != 0U || ctx->mod->decors[result_id].no_contraction != 0U)
		no_con = 1U;

	/* Dispatches each supported SPIR-V body opcode. */
	switch (op) {
	case OCL_OP_PHI:
		error = lower_phi(ctx, block, locals, pos, wc, &res);
		if (error != 0)
			return error;
		break;

	case OCL_OP_UNDEF:
		error = ocl_module_type_elem_info(ctx->mod, result_type, &elem_kind, &width, &count);
		if (error != 0) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "unsupported OpUndef type");
			return error;
		}
		res.valid = 1U;
		res.type_id = result_type;
		res.count = count;
		for (comp = 0U; comp < count; comp++) {
			if (elem_kind == OCL_TYPE_BOOL)
				error = emit_const_bool(ctx->builder, 0, &res.lo[comp]);
			else if (elem_kind == OCL_TYPE_FLOAT)
				error = emit_const_f32(ctx->builder, 0U, &res.lo[comp]);
			else
				error = ocl_emit_iconst(ctx->builder, 0U, &res.lo[comp]);
			if (error != 0)
				return error;
			if (width == 64U) {
				error = ocl_emit_iconst(ctx->builder, 0U, &res.hi[comp]);
				if (error != 0)
					return error;
			}
		}
		break;

	case OCL_OP_COPY_OBJECT:
		if (wc != 4U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed OpCopyObject instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &res, (uint32_t)pos);
		if (error != 0)
			return error;
		break;

	case OCL_OP_LOAD:
		if (wc < 4U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed OpLoad instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;

		if (lhs.is_builtin_ptr != 0U) {
			error = lower_load_builtin(ctx, &lhs, result_type, &res, (uint32_t)pos);
			if (error != 0)
				return error;
		} else {
			is_volatile = 0;
			if (wc >= 5U) {
				mem_access = ctx->mod->words[pos + 4U];
				if ((mem_access & OCL_MEMACCESS_VOLATILE) != 0U)
					is_volatile = 1;
			}
			error = ocl_ptr_load_global(ctx->builder,
						    ctx->mod,
						    &lhs,
						    result_type,
						    is_volatile,
						    predicated,
						    blk_pred_ir,
						    &res,
						    (uint32_t)pos,
						    ctx->diag);
			if (error != 0)
				return error;
		}
		break;

	case OCL_OP_PTR_ACCESS_CHAIN:
	case OCL_OP_IN_BOUNDS_PTR_ACCESS_CHAIN:
	case OCL_OP_ACCESS_CHAIN:
	case OCL_OP_IN_BOUNDS_ACCESS_CHAIN:
		if (wc < 4U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed access chain instruction");
			return EINVAL;
		}
		if (wc - 4U > LOWER_MAX_CHAIN_INDICES) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "access chain index count exceeds limit");
			return ENOTSUP;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		for (idx = 0U; idx < wc - 4U; idx++) {
			error = resolve_val(ctx, locals, ctx->mod->words[pos + 4U + idx], &chain_indices[idx], (uint32_t)pos);
			if (error != 0)
				return error;
		}
		has_element = 0;
		if (op == OCL_OP_PTR_ACCESS_CHAIN || op == OCL_OP_IN_BOUNDS_PTR_ACCESS_CHAIN)
			has_element = 1;
		error = ocl_ptr_access_chain(ctx->builder,
					     ctx->mod,
					     &lhs,
					     result_type,
					     chain_indices,
					     wc - 4U,
					     has_element,
					     &res,
					     (uint32_t)pos,
					     ctx->diag);
		if (error != 0)
			return error;
		break;

	case OCL_OP_FUNCTION_CALL:
		if (wc < 4U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed OpFunctionCall instruction");
			return EINVAL;
		}
		callee_id = ctx->mod->words[pos + 3U];
		call_argc = wc - 4U;
		if (callee_id == 0U || callee_id >= ctx->mod->bound) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "function calls beyond local inlining are not supported");
			return ENOTSUP;
		}
		callee_idx = ctx->mod->func_by_id[callee_id];
		if (callee_idx == OCL_SPV_NO_INDEX) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "function calls beyond local inlining are not supported");
			return ENOTSUP;
		}
		callee = &ctx->mod->funcs[callee_idx];
		if (callee->body_word == 0U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "function calls beyond local inlining are not supported");
			return ENOTSUP;
		}
		if (call_argc != callee->param_count || call_argc > OCL_FRONT_MAX_ARGS) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "OpFunctionCall argument count mismatch");
			return EINVAL;
		}
		for (idx = 0U; idx < call_argc; idx++) {
			error = resolve_val(ctx, locals, ctx->mod->words[pos + 4U + idx], &call_args[idx], (uint32_t)pos);
			if (error != 0)
				return error;
		}
		error = lower_function(ctx,
				       callee,
				       call_args,
				       call_argc,
				       blk_uncond,
				       blk_pred_ir,
				       &res,
				       depth + 1U);
		if (error != 0)
			return error;
		if (ctx->mod->types[result_type].kind == OCL_TYPE_VOID)
			return 0;
		break;

	case OCL_OP_VECTOR_EXTRACT_DYNAMIC:
		if (wc != 5U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed OpVectorExtractDynamic instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 4U], &rhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = ocl_module_type_elem_info(ctx->mod, result_type, &elem_kind, &width, &count);
		if (error != 0 || count != 1U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "invalid OpVectorExtractDynamic result type");
			return EINVAL;
		}
		res.valid = 1U;
		res.type_id = result_type;
		res.count = 1U;
		if (rhs.is_const_u32 != 0U) {
			if (rhs.const_u32 >= lhs.count) {
				ocl_diag_set(ctx->diag, op, (uint32_t)pos, "OpVectorExtractDynamic index out of range");
				return EINVAL;
			}
			res.lo[0] = lhs.lo[rhs.const_u32];
			res.hi[0] = lhs.hi[rhs.const_u32];
			break;
		}
		res.lo[0] = lhs.lo[0];
		res.hi[0] = lhs.hi[0];
		for (comp = 1U; comp < lhs.count; comp++) {
			error = ocl_emit_iconst(ctx->builder, comp, &c_idx);
			if (error != 0)
				return error;
			error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IEQ, rhs.lo[0], c_idx, &eq_idx);
			if (error != 0)
				return error;
			if (elem_kind == OCL_TYPE_BOOL) {
				error = emit_select_bool(ctx->builder, eq_idx, lhs.lo[comp], res.lo[0], &res.lo[0]);
				if (error != 0)
					return error;
			} else {
				error = ocl_emit_select(ctx->builder, eq_idx, lhs.lo[comp], res.lo[0], &res.lo[0]);
				if (error != 0)
					return error;
				if (width == 64U) {
					error = ocl_emit_select(ctx->builder, eq_idx, lhs.hi[comp], res.hi[0], &res.hi[0]);
					if (error != 0)
						return error;
				}
			}
		}
		break;

	case OCL_OP_VECTOR_INSERT_DYNAMIC:
		if (wc != 6U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed OpVectorInsertDynamic instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 4U], &rhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 5U], &cond_val, (uint32_t)pos);
		if (error != 0)
			return error;
		error = ocl_module_type_elem_info(ctx->mod, result_type, &elem_kind, &width, &count);
		if (error != 0 || count != lhs.count) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "invalid OpVectorInsertDynamic result type");
			return EINVAL;
		}
		res = lhs;
		res.type_id = result_type;
		if (cond_val.is_const_u32 != 0U) {
			if (cond_val.const_u32 >= count) {
				ocl_diag_set(ctx->diag, op, (uint32_t)pos, "OpVectorInsertDynamic index out of range");
				return EINVAL;
			}
			res.lo[cond_val.const_u32] = rhs.lo[0];
			res.hi[cond_val.const_u32] = rhs.hi[0];
			break;
		}
		for (comp = 0U; comp < count; comp++) {
			error = ocl_emit_iconst(ctx->builder, comp, &c_idx);
			if (error != 0)
				return error;
			error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IEQ, cond_val.lo[0], c_idx, &eq_idx);
			if (error != 0)
				return error;
			if (elem_kind == OCL_TYPE_BOOL) {
				error = emit_select_bool(ctx->builder, eq_idx, rhs.lo[0], lhs.lo[comp], &res.lo[comp]);
				if (error != 0)
					return error;
			} else {
				error = ocl_emit_select(ctx->builder, eq_idx, rhs.lo[0], lhs.lo[comp], &res.lo[comp]);
				if (error != 0)
					return error;
				if (width == 64U) {
					error = ocl_emit_select(ctx->builder, eq_idx, rhs.hi[0], lhs.hi[comp], &res.hi[comp]);
					if (error != 0)
						return error;
				}
			}
		}
		break;

	case OCL_OP_VECTOR_SHUFFLE:
		if (wc < 6U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed OpVectorShuffle instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 4U], &rhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = ocl_module_type_elem_info(ctx->mod, result_type, &elem_kind, &width, &count);
		if (error != 0 || wc != 5U + count) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "OpVectorShuffle component count mismatch");
			return EINVAL;
		}
		res.valid = 1U;
		res.type_id = result_type;
		res.count = count;
		for (comp = 0U; comp < count; comp++) {
			sel_idx = ctx->mod->words[pos + 5U + comp];
			if (sel_idx == 0xFFFFFFFFU) {
				if (elem_kind == OCL_TYPE_BOOL)
					error = emit_const_bool(ctx->builder, 0, &res.lo[comp]);
				else if (elem_kind == OCL_TYPE_FLOAT)
					error = emit_const_f32(ctx->builder, 0U, &res.lo[comp]);
				else
					error = ocl_emit_iconst(ctx->builder, 0U, &res.lo[comp]);
				if (error != 0)
					return error;
				if (width == 64U) {
					error = ocl_emit_iconst(ctx->builder, 0U, &res.hi[comp]);
					if (error != 0)
						return error;
				}
			} else if (sel_idx < lhs.count) {
				res.lo[comp] = lhs.lo[sel_idx];
				res.hi[comp] = lhs.hi[sel_idx];
			} else if (sel_idx < lhs.count + rhs.count) {
				res.lo[comp] = rhs.lo[sel_idx - lhs.count];
				res.hi[comp] = rhs.hi[sel_idx - lhs.count];
			} else {
				ocl_diag_set(ctx->diag, op, (uint32_t)pos, "OpVectorShuffle index out of range");
				return EINVAL;
			}
		}
		break;

	case OCL_OP_COMPOSITE_EXTRACT:
		if (wc != 5U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "unsupported OpCompositeExtract depth");
			return ENOTSUP;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		idx = ctx->mod->words[pos + 4U];
		if (idx >= lhs.count) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "OpCompositeExtract index out of range");
			return EINVAL;
		}
		res.valid = 1U;
		res.type_id = result_type;
		res.count = 1U;
		res.lo[0] = lhs.lo[idx];
		res.hi[0] = lhs.hi[idx];
		break;

	case OCL_OP_COMPOSITE_CONSTRUCT:
		error = ocl_module_type_elem_info(ctx->mod, result_type, &elem_kind, &width, &count);
		if (error != 0 || wc < 4U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed OpCompositeConstruct instruction");
			return EINVAL;
		}
		res.valid = 1U;
		res.type_id = result_type;
		res.count = count;
		comp = 0U;
		for (idx = 3U; idx < wc; idx++) {
			error = resolve_val(ctx, locals, ctx->mod->words[pos + idx], &lhs, (uint32_t)pos);
			if (error != 0)
				return error;
			for (callee_idx = 0U; callee_idx < lhs.count; callee_idx++) {
				if (comp >= count) {
					ocl_diag_set(ctx->diag, op, (uint32_t)pos, "OpCompositeConstruct overflows vector width");
					return EINVAL;
				}
				res.lo[comp] = lhs.lo[callee_idx];
				res.hi[comp] = lhs.hi[callee_idx];
				comp++;
			}
		}
		if (comp != count) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "OpCompositeConstruct component count mismatch");
			return EINVAL;
		}
		break;

	case OCL_OP_COMPOSITE_INSERT:
		if (wc != 6U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "unsupported OpCompositeInsert depth");
			return ENOTSUP;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 4U], &rhs, (uint32_t)pos);
		if (error != 0)
			return error;
		idx = ctx->mod->words[pos + 5U];
		if (idx >= rhs.count || lhs.count != 1U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "OpCompositeInsert index out of range");
			return EINVAL;
		}
		res = rhs;
		res.type_id = result_type;
		res.lo[idx] = lhs.lo[0];
		res.hi[idx] = lhs.hi[0];
		break;

	case OCL_OP_SELECT:
		if (wc != 6U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed OpSelect instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &cond_val, (uint32_t)pos);
		if (error != 0)
			return error;
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 4U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 5U], &rhs, (uint32_t)pos);
		if (error != 0)
			return error;
		if (cond_val.is_const_bool != 0U) {
			if (cond_val.const_bool != 0U)
				res = lhs;
			else
				res = rhs;
			break;
		}
		error = ocl_module_type_elem_info(ctx->mod, result_type, &elem_kind, &width, &count);
		if (error != 0)
			return error;
		if (cond_val.count != 1U && cond_val.count != count) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "OpSelect condition width mismatch");
			return EINVAL;
		}
		res.valid = 1U;
		res.type_id = result_type;
		res.count = count;
		for (comp = 0U; comp < count; comp++) {
			cond_ir = cond_val.lo[0];
			if (cond_val.count > 1U)
				cond_ir = cond_val.lo[comp];

			if (elem_kind == OCL_TYPE_BOOL) {
				error = emit_select_bool(ctx->builder, cond_ir, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
				if (error != 0)
					return error;
			} else {
				error = ocl_emit_select(ctx->builder, cond_ir, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
				if (error != 0)
					return error;
				if (width == 64U) {
					error = ocl_emit_select(ctx->builder, cond_ir, lhs.hi[comp], rhs.hi[comp], &res.hi[comp]);
					if (error != 0)
						return error;
				}
			}
		}
		break;

	case OCL_OP_F_ADD:
	case OCL_OP_F_SUB:
	case OCL_OP_F_MUL:
	case OCL_OP_F_DIV:
		if (wc != 5U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed floating-point binary instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 4U], &rhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = ocl_module_type_elem_info(ctx->mod, result_type, &elem_kind, &width, &count);
		if (error != 0 || elem_kind != OCL_TYPE_FLOAT || width != 32U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "unsupported floating-point operand width");
			return ENOTSUP;
		}
		res.valid = 1U;
		res.type_id = result_type;
		res.count = count;
		for (comp = 0U; comp < count; comp++) {
			if (op == OCL_OP_F_DIV) {
				error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_RCP, rhs.lo[comp], &rcp_val);
				if (error != 0)
					return error;
				src2[0] = lhs.lo[comp];
				src2[1] = rcp_val;
				error = ocl_emit_inst(ctx->builder, DRV_GPU_IR_FMUL, 0U, 0U, 0U, no_con, src2, 2U, 1, &res.lo[comp]);
			} else if (op == OCL_OP_F_ADD) {
				src2[0] = lhs.lo[comp];
				src2[1] = rhs.lo[comp];
				error = ocl_emit_inst(ctx->builder, DRV_GPU_IR_FADD, 0U, 0U, 0U, no_con, src2, 2U, 1, &res.lo[comp]);
			} else if (op == OCL_OP_F_SUB) {
				src2[0] = lhs.lo[comp];
				src2[1] = rhs.lo[comp];
				error = ocl_emit_inst(ctx->builder, DRV_GPU_IR_FSUB, 0U, 0U, 0U, no_con, src2, 2U, 1, &res.lo[comp]);
			} else {
				src2[0] = lhs.lo[comp];
				src2[1] = rhs.lo[comp];
				error = ocl_emit_inst(ctx->builder, DRV_GPU_IR_FMUL, 0U, 0U, 0U, no_con, src2, 2U, 1, &res.lo[comp]);
			}
			if (error != 0)
				return error;
		}
		break;

	case OCL_OP_F_NEGATE:
		if (wc != 4U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed OpFNegate instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		res.valid = 1U;
		res.type_id = result_type;
		res.count = lhs.count;
		for (comp = 0U; comp < lhs.count; comp++) {
			error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_FNEG, lhs.lo[comp], &res.lo[comp]);
			if (error != 0)
				return error;
		}
		break;

	case OCL_OP_I_ADD:
	case OCL_OP_I_SUB:
	case OCL_OP_I_MUL:
	case OCL_OP_BITWISE_AND:
	case OCL_OP_BITWISE_OR:
	case OCL_OP_BITWISE_XOR:
	case OCL_OP_SHIFT_LEFT_LOGICAL:
	case OCL_OP_SHIFT_RIGHT_LOGICAL:
	case OCL_OP_SHIFT_RIGHT_ARITHMETIC:
	case OCL_OP_U_DIV:
	case OCL_OP_S_DIV:
	case OCL_OP_U_MOD:
	case OCL_OP_S_REM:
		if (wc != 5U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed integer binary instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 4U], &rhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = ocl_module_type_elem_info(ctx->mod, result_type, &elem_kind, &width, &count);
		if (error != 0 || elem_kind != OCL_TYPE_INT) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "unsupported integer instruction type");
			return ENOTSUP;
		}
		res.valid = 1U;
		res.type_id = result_type;
		res.count = count;
		for (comp = 0U; comp < count; comp++) {
			if (width == 32U) {
				if (op == OCL_OP_I_ADD)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IADD, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
				else if (op == OCL_OP_I_SUB)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_ISUB, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
				else if (op == OCL_OP_I_MUL)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IMUL, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
				else if (op == OCL_OP_BITWISE_AND)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IAND, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
				else if (op == OCL_OP_BITWISE_OR)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IOR, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
				else if (op == OCL_OP_BITWISE_XOR)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IXOR, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
				else if (op == OCL_OP_SHIFT_LEFT_LOGICAL)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_SHL, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
				else if (op == OCL_OP_SHIFT_RIGHT_LOGICAL)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_SHR, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
				else if (op == OCL_OP_SHIFT_RIGHT_ARITHMETIC)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_ASR, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
				else if (op == OCL_OP_U_DIV)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_UDIV, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
				else if (op == OCL_OP_S_DIV)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IDIV, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
				else if (op == OCL_OP_U_MOD)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_UMOD, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
				else
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IREM, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
				if (error != 0)
					return error;
			} else {
				if (op == OCL_OP_I_ADD) {
					error = ocl_ptr_add64(ctx->builder, lhs.lo[comp], lhs.hi[comp], rhs.lo[comp], rhs.hi[comp], &res.lo[comp], &res.hi[comp]);
				} else if (op == OCL_OP_I_SUB) {
					error = ocl_ptr_sub64(ctx->builder, lhs.lo[comp], lhs.hi[comp], rhs.lo[comp], rhs.hi[comp], &res.lo[comp], &res.hi[comp]);
				} else if (op == OCL_OP_I_MUL) {
					error = ocl_ptr_mul64(ctx->builder, lhs.lo[comp], lhs.hi[comp], rhs.lo[comp], rhs.hi[comp], &res.lo[comp], &res.hi[comp]);
				} else if (op == OCL_OP_BITWISE_AND) {
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IAND, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
					if (error == 0)
						error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IAND, lhs.hi[comp], rhs.hi[comp], &res.hi[comp]);
				} else if (op == OCL_OP_BITWISE_OR) {
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IOR, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
					if (error == 0)
						error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IOR, lhs.hi[comp], rhs.hi[comp], &res.hi[comp]);
				} else if (op == OCL_OP_BITWISE_XOR) {
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IXOR, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
					if (error == 0)
						error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_IXOR, lhs.hi[comp], rhs.hi[comp], &res.hi[comp]);
				} else if (op == OCL_OP_SHIFT_LEFT_LOGICAL) {
					error = ocl_ptr_shl64(ctx->builder, lhs.lo[comp], lhs.hi[comp], rhs.lo[comp], &res.lo[comp], &res.hi[comp]);
				} else if (op == OCL_OP_SHIFT_RIGHT_LOGICAL) {
					error = ocl_ptr_shr64(ctx->builder, lhs.lo[comp], lhs.hi[comp], rhs.lo[comp], 0, &res.lo[comp], &res.hi[comp]);
				} else if (op == OCL_OP_SHIFT_RIGHT_ARITHMETIC) {
					error = ocl_ptr_shr64(ctx->builder, lhs.lo[comp], lhs.hi[comp], rhs.lo[comp], 1, &res.lo[comp], &res.hi[comp]);
				} else {
					ocl_diag_set(ctx->diag, op, (uint32_t)pos, "64-bit integer division is not supported yet");
					return ENOTSUP;
				}
				if (error != 0)
					return error;
			}
		}
		break;

	case OCL_OP_S_NEGATE:
	case OCL_OP_NOT:
		if (wc != 4U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed integer unary instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = ocl_module_type_elem_info(ctx->mod, result_type, &elem_kind, &width, &count);
		if (error != 0 || elem_kind != OCL_TYPE_INT) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "unsupported integer unary type");
			return ENOTSUP;
		}
		res.valid = 1U;
		res.type_id = result_type;
		res.count = count;
		for (comp = 0U; comp < count; comp++) {
			if (op == OCL_OP_NOT) {
				error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_INOT, lhs.lo[comp], &res.lo[comp]);
				if (error != 0)
					return error;
				if (width == 64U) {
					error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_INOT, lhs.hi[comp], &res.hi[comp]);
					if (error != 0)
						return error;
				}
			} else if (width == 32U) {
				error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_INEG, lhs.lo[comp], &res.lo[comp]);
				if (error != 0)
					return error;
			} else {
				error = ocl_emit_iconst(ctx->builder, 0U, &zero_i);
				if (error != 0)
					return error;
				error = ocl_ptr_sub64(ctx->builder, zero_i, zero_i, lhs.lo[comp], lhs.hi[comp], &res.lo[comp], &res.hi[comp]);
				if (error != 0)
					return error;
			}
		}
		break;

	case OCL_OP_F_ORD_EQUAL:
	case OCL_OP_F_ORD_NOT_EQUAL:
	case OCL_OP_F_ORD_LESS_THAN:
	case OCL_OP_F_ORD_LESS_THAN_EQUAL:
	case OCL_OP_F_ORD_GREATER_THAN:
	case OCL_OP_F_ORD_GREATER_THAN_EQUAL:
	case OCL_OP_F_UNORD_EQUAL:
	case OCL_OP_F_UNORD_NOT_EQUAL:
	case OCL_OP_F_UNORD_LESS_THAN:
	case OCL_OP_F_UNORD_LESS_THAN_EQUAL:
	case OCL_OP_F_UNORD_GREATER_THAN:
	case OCL_OP_F_UNORD_GREATER_THAN_EQUAL:
		if (wc != 5U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed float comparison instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 4U], &rhs, (uint32_t)pos);
		if (error != 0)
			return error;
		res.valid = 1U;
		res.type_id = result_type;
		res.count = lhs.count;
		for (comp = 0U; comp < lhs.count; comp++) {
			error = lower_float_cmp(ctx->builder, op, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
			if (error != 0)
				return error;
		}
		break;

	case OCL_OP_I_EQUAL:
	case OCL_OP_I_NOT_EQUAL:
	case OCL_OP_U_LESS_THAN:
	case OCL_OP_U_LESS_THAN_EQUAL:
	case OCL_OP_U_GREATER_THAN:
	case OCL_OP_U_GREATER_THAN_EQUAL:
	case OCL_OP_S_LESS_THAN:
	case OCL_OP_S_LESS_THAN_EQUAL:
	case OCL_OP_S_GREATER_THAN:
	case OCL_OP_S_GREATER_THAN_EQUAL:
		if (wc != 5U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed integer comparison instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 4U], &rhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = ocl_module_type_elem_info(ctx->mod, lhs.type_id, &elem_kind, &width, &count);
		if (error != 0)
			return error;
		res.valid = 1U;
		res.type_id = result_type;
		res.count = count;
		for (comp = 0U; comp < count; comp++) {
			if (width == 32U)
				error = lower_int_cmp32(ctx->builder, op, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
			else
				error = ocl_ptr_cmp64(ctx->builder, op, lhs.lo[comp], lhs.hi[comp], rhs.lo[comp], rhs.hi[comp], &res.lo[comp]);
			if (error != 0)
				return error;
		}
		break;

	case OCL_OP_LOGICAL_AND:
	case OCL_OP_LOGICAL_OR:
	case OCL_OP_LOGICAL_EQUAL:
	case OCL_OP_LOGICAL_NOT_EQUAL:
		if (wc != 5U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed logical binary instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 4U], &rhs, (uint32_t)pos);
		if (error != 0)
			return error;
		res.valid = 1U;
		res.type_id = result_type;
		res.count = lhs.count;
		for (comp = 0U; comp < lhs.count; comp++) {
			if (op == OCL_OP_LOGICAL_AND) {
				error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_AND, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
			} else if (op == OCL_OP_LOGICAL_OR) {
				error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_OR, lhs.lo[comp], rhs.lo[comp], &res.lo[comp]);
			} else if (op == OCL_OP_LOGICAL_NOT_EQUAL) {
				error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_NOT, lhs.lo[comp], &not_a);
				if (error == 0)
					error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_NOT, rhs.lo[comp], &not_b);
				if (error == 0)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_AND, lhs.lo[comp], not_b, &term1);
				if (error == 0)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_AND, not_a, rhs.lo[comp], &term2);
				if (error == 0)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_OR, term1, term2, &res.lo[comp]);
			} else {
				error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_NOT, lhs.lo[comp], &not_a);
				if (error == 0)
					error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_NOT, rhs.lo[comp], &not_b);
				if (error == 0)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_AND, lhs.lo[comp], rhs.lo[comp], &term1);
				if (error == 0)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_AND, not_a, not_b, &term2);
				if (error == 0)
					error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_OR, term1, term2, &res.lo[comp]);
			}
			if (error != 0)
				return error;
		}
		break;

	case OCL_OP_LOGICAL_NOT:
		if (wc != 4U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed OpLogicalNot instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		res.valid = 1U;
		res.type_id = result_type;
		res.count = lhs.count;
		for (comp = 0U; comp < lhs.count; comp++) {
			error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_NOT, lhs.lo[comp], &res.lo[comp]);
			if (error != 0)
				return error;
		}
		break;

	case OCL_OP_U_CONVERT:
	case OCL_OP_S_CONVERT:
	case OCL_OP_CONVERT_S_TO_F:
	case OCL_OP_CONVERT_U_TO_F:
	case OCL_OP_CONVERT_F_TO_S:
	case OCL_OP_CONVERT_F_TO_U:
	case OCL_OP_CONVERT_PTR_TO_U:
	case OCL_OP_CONVERT_U_TO_PTR:
		if (wc != 4U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed conversion instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = lower_convert(ctx, op, result_type, &lhs, &res, (uint32_t)pos);
		if (error != 0)
			return error;
		break;

	case OCL_OP_BITCAST:
		if (wc != 4U) {
			ocl_diag_set(ctx->diag, op, (uint32_t)pos, "malformed OpBitcast instruction");
			return EINVAL;
		}
		error = resolve_val(ctx, locals, ctx->mod->words[pos + 3U], &lhs, (uint32_t)pos);
		if (error != 0)
			return error;
		error = lower_bitcast(ctx, result_type, &lhs, &res, (uint32_t)pos);
		if (error != 0)
			return error;
		break;

	case OCL_OP_EXT_INST:
		error = lower_opencl_std(ctx, locals, pos, wc, result_type, result_id, &res);
		if (error != 0)
			return error;
		break;

	default:
		ocl_diag_set(ctx->diag, op, (uint32_t)pos, "unsupported SPIR-V instruction");
		return ENOTSUP;
	}

	/* Records the lowered value in the current call frame's SSA map. */
	locals[result_id] = res;

	/* Succeeded: instruction lowered. */
	return 0;
}

/* Lowers one SPIR-V function body (entry kernel or locally inlined helper). */
static int
lower_function(
	struct ocl_lower_ctx *ctx,
	const struct ocl_func_span *span,
	const struct ocl_val *arg_vals,
	uint32_t arg_count,
	int caller_uncond,
	uint32_t caller_pred_ir,
	struct ocl_val *out_ret,
	uint32_t depth)
{
	struct ocl_block *blocks;
	struct ocl_val *locals;
	struct ocl_val cond_val;
	struct ocl_val ret_cand;
	struct ocl_val ret_merged;
	uint32_t *topo;
	uint32_t block_count;
	uint32_t topo_count;
	uint32_t idx;
	uint32_t bi;
	uint32_t blk_pred_ir;
	uint32_t not_cond;
	uint32_t true_pred;
	uint32_t false_pred;
	size_t pos;
	uint32_t wc;
	uint32_t op;
	int blk_uncond;
	int has_ret;
	int error;

	/* Enforces the local inlining depth limit and rejects direct or mutual recursion. */
	if (depth > OCL_SPV_MAX_INLINE_DEPTH || span->body_word == 0U) {
		ocl_diag_set(ctx->diag, OCL_OP_FUNCTION_CALL, span->start_word, "function calls beyond local inlining are not supported");
		return ENOTSUP;
	}

	for (idx = 0U; idx < depth; idx++) {
		if (ctx->call_stack[idx] == span->func_id) {
			ocl_diag_set(ctx->diag, OCL_OP_FUNCTION_CALL, span->start_word, "function calls beyond local inlining are not supported");
			return ENOTSUP;
		}
	}

	ctx->call_stack[depth] = span->func_id;

	/* Scans the function's basic block graph. */
	blocks = NULL;
	block_count = 0U;
	error = scan_blocks(ctx, span, &blocks, &block_count);
	if (error != 0)
		return error;

	/* Computes a topological order and rejects any cycle (loop). */
	topo = kern_calloc(block_count, sizeof(*topo));
	if (topo == NULL) {
		free_blocks(blocks, block_count);
		ocl_diag_set(ctx->diag, 0U, 0U, "out of memory sorting basic blocks");
		return ENOMEM;
	}

	topo_count = 0U;
	error = topo_sort_blocks(ctx, blocks, block_count, topo, &topo_count);
	if (error != 0) {
		kern_free(topo);
		free_blocks(blocks, block_count);
		return error;
	}

	/* Allocates the per-call-frame SSA value table and binds parameters. */
	locals = kern_calloc(ctx->mod->bound, sizeof(*locals));
	if (locals == NULL) {
		kern_free(topo);
		free_blocks(blocks, block_count);
		ocl_diag_set(ctx->diag, 0U, 0U, "out of memory allocating frame value table");
		return ENOMEM;
	}

	for (idx = 0U; idx < arg_count; idx++) {
		locals[span->param_ids[idx]] = arg_vals[idx];
		if (ctx->mod->decors[span->param_ids[idx]].is_volatile != 0U)
			locals[span->param_ids[idx]].is_volatile = 1U;
	}

	/* Lowers every reachable basic block in topological order. */
	has_ret = 0;
	kern_memset(out_ret, 0, sizeof(*out_ret));
	for (idx = 0U; idx < topo_count; idx++) {
		bi = topo[idx];
		error = compute_block_predicate(ctx->builder,
						&blocks[bi],
						bi == 0U,
						caller_uncond,
						caller_pred_ir,
						&blk_uncond,
						&blk_pred_ir);
		if (error != 0) {
			kern_free(locals);
			kern_free(topo);
			free_blocks(blocks, block_count);
			return error;
		}

		/* Lowers each body instruction prior to the block terminator. */
		pos = blocks[bi].start_word;
		while (pos < blocks[bi].term_word) {
			wc = ctx->mod->words[pos] >> 16;
			op = ctx->mod->words[pos] & 0xFFFFU;
			error = lower_instruction(ctx,
						  &blocks[bi],
						  locals,
						  pos,
						  wc,
						  op,
						  blk_uncond,
						  blk_pred_ir,
						  depth);
			if (error != 0) {
				kern_free(locals);
				kern_free(topo);
				free_blocks(blocks, block_count);
				return error;
			}
			pos += wc;
		}

		/* Propagates predicated control flow out of the block terminator. */
		if (blocks[bi].term_op == OCL_OP_BRANCH) {
			error = add_block_edge(&blocks[blocks[bi].succ[0]],
					       bi,
					       blocks[bi].label_id,
					       (uint32_t)blk_uncond,
					       blk_pred_ir);
			if (error != 0) {
				kern_free(locals);
				kern_free(topo);
				free_blocks(blocks, block_count);
				return error;
			}
		} else if (blocks[bi].term_op == OCL_OP_BRANCH_CONDITIONAL) {
			if (blocks[bi].succ[0] == blocks[bi].succ[1]) {
				error = add_block_edge(&blocks[blocks[bi].succ[0]],
						       bi,
						       blocks[bi].label_id,
						       (uint32_t)blk_uncond,
						       blk_pred_ir);
				if (error != 0) {
					kern_free(locals);
					kern_free(topo);
					free_blocks(blocks, block_count);
					return error;
				}
				continue;
			}

			error = resolve_val(ctx, locals, blocks[bi].cond_id, &cond_val, blocks[bi].term_word);
			if (error != 0) {
				kern_free(locals);
				kern_free(topo);
				free_blocks(blocks, block_count);
				return error;
			}

			error = ocl_emit_uop(ctx->builder, DRV_GPU_IR_NOT, cond_val.lo[0], &not_cond);
			if (error != 0) {
				kern_free(locals);
				kern_free(topo);
				free_blocks(blocks, block_count);
				return error;
			}

			if (blk_uncond != 0) {
				true_pred = cond_val.lo[0];
				false_pred = not_cond;
			} else {
				error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_AND, blk_pred_ir, cond_val.lo[0], &true_pred);
				if (error != 0) {
					kern_free(locals);
					kern_free(topo);
					free_blocks(blocks, block_count);
					return error;
				}
				error = ocl_emit_binop(ctx->builder, DRV_GPU_IR_AND, blk_pred_ir, not_cond, &false_pred);
				if (error != 0) {
					kern_free(locals);
					kern_free(topo);
					free_blocks(blocks, block_count);
					return error;
				}
			}

			error = add_block_edge(&blocks[blocks[bi].succ[0]],
					       bi,
					       blocks[bi].label_id,
					       0U,
					       true_pred);
			if (error != 0) {
				kern_free(locals);
				kern_free(topo);
				free_blocks(blocks, block_count);
				return error;
			}

			error = add_block_edge(&blocks[blocks[bi].succ[1]],
					       bi,
					       blocks[bi].label_id,
					       0U,
					       false_pred);
			if (error != 0) {
				kern_free(locals);
				kern_free(topo);
				free_blocks(blocks, block_count);
				return error;
			}
		} else if (blocks[bi].term_op == OCL_OP_RETURN_VALUE) {
			error = resolve_val(ctx, locals, ctx->mod->words[blocks[bi].term_word + 1U], &ret_cand, blocks[bi].term_word);
			if (error != 0) {
				kern_free(locals);
				kern_free(topo);
				free_blocks(blocks, block_count);
				return error;
			}

			if (has_ret == 0 || blk_uncond != 0) {
				*out_ret = ret_cand;
				has_ret = 1;
			} else {
				error = select_value(ctx->builder, ctx->mod, blk_pred_ir, &ret_cand, out_ret, &ret_merged);
				if (error != 0) {
					kern_free(locals);
					kern_free(topo);
					free_blocks(blocks, block_count);
					return error;
				}
				*out_ret = ret_merged;
			}
		}
	}

	/* Releases per-frame temporary tables. */
	kern_free(locals);
	kern_free(topo);
	free_blocks(blocks, block_count);

	/* Succeeded: lowered all reachable basic blocks of the function. */
	return 0;
}
