/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Device-independent OpenCL SPIR-V frontend.
 *
 * Translates a Physical32 or Physical64 OpenCL kernel SPIR-V module into
 * the shared scalar compute IR (struct drv_gpu_shader_ir with native_abi = 1)
 * and reports the push-data layout expected by the OpenCL runtime.
 */

#ifndef LIBOPENCL_FRONT_OCL_FRONT_H
#define LIBOPENCL_FRONT_OCL_FRONT_H

#include "drivers/gpu/compiler/ir.h"
#include "drivers/gpu/compiler/spirv.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Fixed byte offsets of the dispatch metadata header inside push data.
 *
 * Kernel parameters start at OCL_FRONT_PUSH_ARGS_OFFSET in declaration order,
 * naturally aligned to 4 bytes (32-bit values and pointers) or 8 bytes
 * (64-bit values and pointers).
 */
#define OCL_FRONT_PUSH_LOCAL_SIZE	0U
#define OCL_FRONT_PUSH_GLOBAL_OFFSET	12U
#define OCL_FRONT_PUSH_GLOBAL_SIZE	24U
#define OCL_FRONT_PUSH_NUM_GROUPS	36U
#define OCL_FRONT_PUSH_GROUP_OFFSET	48U
#define OCL_FRONT_PUSH_ARGS_OFFSET	64U

/* Capacity bounds for kernel metadata and diagnostic messages. */
#define OCL_FRONT_MAX_ARGS		64U
#define OCL_FRONT_NAME_MAX		128U
#define OCL_FRONT_DIAG_MAX		256U

/* Classification of one kernel parameter in push data. */
enum ocl_front_arg_kind {
	OCL_ARG_VALUE = 0,
	OCL_ARG_GLOBAL_PTR = 1,
	OCL_ARG_LOCAL_PTR = 2
};

/*
 * Target-neutral device limits passed to ocl_front_lower().
 *
 * The frontend selects 32-bit or 64-bit pointer arithmetic and validates the
 * total push-data footprint strictly from these limits without inspecting any
 * GPU family identifier.
 */
struct ocl_front_limits {
	uint32_t address_bits;
	uint32_t max_push_bytes;
};

/*
 * Push-data layout and type summary of one kernel parameter.
 *
 * The OpenCL runtime uses push_offset, size and kind to stage values and
 * device buffer addresses into the dispatch push buffer.
 */
struct ocl_front_arg {
	char name[OCL_FRONT_NAME_MAX];
	enum ocl_front_arg_kind kind;
	uint32_t push_offset;
	uint32_t size;
	uint32_t align;
	uint32_t bits;
	uint32_t components;
	uint32_t is_float;
	uint32_t is_const;
};

/*
 * Metadata describing a lowered OpenCL kernel entry point.
 *
 * Owned by the caller and filled by ocl_front_lower() alongside the emitted
 * scalar IR.
 */
struct ocl_front_kernel_info {
	char name[OCL_FRONT_NAME_MAX];
	uint32_t arg_count;
	struct ocl_front_arg args[OCL_FRONT_MAX_ARGS];
	uint32_t push_bytes;
	uint32_t shared_bytes;
	uint32_t required_local_size[3];
	uint32_t uses_barrier;
};

/*
 * Structured refusal reason filled when module validation or lowering fails.
 *
 * Cleared on success; carries the failing SPIR-V opcode, word offset and
 * human-readable message on error.
 */
struct ocl_front_diagnostic {
	uint32_t opcode;
	uint32_t word_offset;
	char message[OCL_FRONT_DIAG_MAX];
};

int ocl_front_list_kernels(const uint32_t *words, size_t word_count, char names[][OCL_FRONT_NAME_MAX], uint32_t max_names, uint32_t *out_count, struct ocl_front_diagnostic *out_diag);
int ocl_front_lower(const uint32_t *words, size_t word_count, const char *kernel_name, const struct ocl_front_limits *limits, struct drv_gpu_shader_ir **out_ir, struct ocl_front_kernel_info *out_info, struct ocl_front_diagnostic *out_diag);

#ifdef OCL_FRONT_INTERNAL

/*
 * SPIR-V binary header and enumerant numbers from the public Khronos SPIR-V
 * specification (versions 1.0 through 1.6) and the Khronos OpenCL.std
 * extended instruction set specification.
 */
#define OCL_SPV_MAGIC				0x07230203U
#define OCL_SPV_HEADER_WORDS			5U
#define OCL_SPV_MAX_BOUND			65536U
#define OCL_SPV_MAX_INLINE_DEPTH		4U
#define OCL_SPV_MAX_VECTOR			4U
#define OCL_SPV_NO_INDEX			0xFFFFFFFFU

/* SPIR-V core opcodes. */
#define OCL_OP_NOP				0U
#define OCL_OP_UNDEF				1U
#define OCL_OP_SOURCE_CONTINUED			2U
#define OCL_OP_SOURCE				3U
#define OCL_OP_SOURCE_EXTENSION			4U
#define OCL_OP_NAME				5U
#define OCL_OP_MEMBER_NAME			6U
#define OCL_OP_STRING				7U
#define OCL_OP_LINE				8U
#define OCL_OP_EXTENSION			10U
#define OCL_OP_EXT_INST_IMPORT			11U
#define OCL_OP_EXT_INST				12U
#define OCL_OP_MEMORY_MODEL			14U
#define OCL_OP_ENTRY_POINT			15U
#define OCL_OP_EXECUTION_MODE			16U
#define OCL_OP_CAPABILITY			17U
#define OCL_OP_TYPE_VOID			19U
#define OCL_OP_TYPE_BOOL			20U
#define OCL_OP_TYPE_INT				21U
#define OCL_OP_TYPE_FLOAT			22U
#define OCL_OP_TYPE_VECTOR			23U
#define OCL_OP_TYPE_MATRIX			24U
#define OCL_OP_TYPE_IMAGE			25U
#define OCL_OP_TYPE_SAMPLER			26U
#define OCL_OP_TYPE_SAMPLED_IMAGE		27U
#define OCL_OP_TYPE_ARRAY			28U
#define OCL_OP_TYPE_RUNTIME_ARRAY		29U
#define OCL_OP_TYPE_STRUCT			30U
#define OCL_OP_TYPE_OPAQUE			31U
#define OCL_OP_TYPE_POINTER			32U
#define OCL_OP_TYPE_FUNCTION			33U
#define OCL_OP_CONSTANT_TRUE			41U
#define OCL_OP_CONSTANT_FALSE			42U
#define OCL_OP_CONSTANT				43U
#define OCL_OP_CONSTANT_COMPOSITE		44U
#define OCL_OP_CONSTANT_NULL			46U
#define OCL_OP_FUNCTION				54U
#define OCL_OP_FUNCTION_PARAMETER		55U
#define OCL_OP_FUNCTION_END			56U
#define OCL_OP_FUNCTION_CALL			57U
#define OCL_OP_VARIABLE				59U
#define OCL_OP_LOAD				61U
#define OCL_OP_STORE				62U
#define OCL_OP_ACCESS_CHAIN			65U
#define OCL_OP_IN_BOUNDS_ACCESS_CHAIN		66U
#define OCL_OP_PTR_ACCESS_CHAIN			67U
#define OCL_OP_IN_BOUNDS_PTR_ACCESS_CHAIN	70U
#define OCL_OP_DECORATE				71U
#define OCL_OP_MEMBER_DECORATE			72U
#define OCL_OP_VECTOR_EXTRACT_DYNAMIC		77U
#define OCL_OP_VECTOR_INSERT_DYNAMIC		78U
#define OCL_OP_VECTOR_SHUFFLE			79U
#define OCL_OP_COMPOSITE_CONSTRUCT		80U
#define OCL_OP_COMPOSITE_EXTRACT		81U
#define OCL_OP_COMPOSITE_INSERT			82U
#define OCL_OP_COPY_OBJECT			83U
#define OCL_OP_CONVERT_F_TO_U			109U
#define OCL_OP_CONVERT_F_TO_S			110U
#define OCL_OP_CONVERT_S_TO_F			111U
#define OCL_OP_CONVERT_U_TO_F			112U
#define OCL_OP_U_CONVERT			113U
#define OCL_OP_S_CONVERT			114U
#define OCL_OP_CONVERT_PTR_TO_U			117U
#define OCL_OP_CONVERT_U_TO_PTR			120U
#define OCL_OP_BITCAST				124U
#define OCL_OP_S_NEGATE				126U
#define OCL_OP_F_NEGATE				127U
#define OCL_OP_I_ADD				128U
#define OCL_OP_F_ADD				129U
#define OCL_OP_I_SUB				130U
#define OCL_OP_F_SUB				131U
#define OCL_OP_I_MUL				132U
#define OCL_OP_F_MUL				133U
#define OCL_OP_U_DIV				134U
#define OCL_OP_S_DIV				135U
#define OCL_OP_F_DIV				136U
#define OCL_OP_U_MOD				137U
#define OCL_OP_S_REM				138U
#define OCL_OP_LOGICAL_EQUAL			164U
#define OCL_OP_LOGICAL_NOT_EQUAL		165U
#define OCL_OP_LOGICAL_OR			166U
#define OCL_OP_LOGICAL_AND			167U
#define OCL_OP_LOGICAL_NOT			168U
#define OCL_OP_SELECT				169U
#define OCL_OP_I_EQUAL				170U
#define OCL_OP_I_NOT_EQUAL			171U
#define OCL_OP_U_GREATER_THAN			172U
#define OCL_OP_S_GREATER_THAN			173U
#define OCL_OP_U_GREATER_THAN_EQUAL		174U
#define OCL_OP_S_GREATER_THAN_EQUAL		175U
#define OCL_OP_U_LESS_THAN			176U
#define OCL_OP_S_LESS_THAN			177U
#define OCL_OP_U_LESS_THAN_EQUAL		178U
#define OCL_OP_S_LESS_THAN_EQUAL		179U
#define OCL_OP_F_ORD_EQUAL			180U
#define OCL_OP_F_UNORD_EQUAL			181U
#define OCL_OP_F_ORD_NOT_EQUAL			182U
#define OCL_OP_F_UNORD_NOT_EQUAL		183U
#define OCL_OP_F_ORD_LESS_THAN			184U
#define OCL_OP_F_UNORD_LESS_THAN		185U
#define OCL_OP_F_ORD_GREATER_THAN		186U
#define OCL_OP_F_UNORD_GREATER_THAN		187U
#define OCL_OP_F_ORD_LESS_THAN_EQUAL		188U
#define OCL_OP_F_UNORD_LESS_THAN_EQUAL		189U
#define OCL_OP_F_ORD_GREATER_THAN_EQUAL		190U
#define OCL_OP_F_UNORD_GREATER_THAN_EQUAL	191U
#define OCL_OP_SHIFT_RIGHT_LOGICAL		194U
#define OCL_OP_SHIFT_RIGHT_ARITHMETIC		195U
#define OCL_OP_SHIFT_LEFT_LOGICAL		196U
#define OCL_OP_BITWISE_OR			197U
#define OCL_OP_BITWISE_XOR			198U
#define OCL_OP_BITWISE_AND			199U
#define OCL_OP_NOT				200U
#define OCL_OP_CONTROL_BARRIER			224U
#define OCL_OP_MEMORY_BARRIER			225U
#define OCL_OP_PHI				245U
#define OCL_OP_LOOP_MERGE			246U
#define OCL_OP_SELECTION_MERGE			247U
#define OCL_OP_LABEL				248U
#define OCL_OP_BRANCH				249U
#define OCL_OP_BRANCH_CONDITIONAL		250U
#define OCL_OP_SWITCH				251U
#define OCL_OP_RETURN				253U
#define OCL_OP_RETURN_VALUE			254U
#define OCL_OP_UNREACHABLE			255U
#define OCL_OP_NO_LINE				317U

/* SPIR-V capabilities. */
#define OCL_CAP_ADDRESSES			4U
#define OCL_CAP_LINKAGE				5U
#define OCL_CAP_KERNEL				6U
#define OCL_CAP_INT64				11U

/* SPIR-V addressing and memory models. */
#define OCL_ADDR_LOGICAL			0U
#define OCL_ADDR_PHYSICAL32			1U
#define OCL_ADDR_PHYSICAL64			2U
#define OCL_MEM_OPENCL				2U

/* SPIR-V execution models and execution modes. */
#define OCL_EXEC_KERNEL				6U
#define OCL_MODE_LOCAL_SIZE			17U
#define OCL_MODE_CONTRACTION_OFF		31U

/* SPIR-V storage classes. */
#define OCL_SC_UNIFORM_CONSTANT			0U
#define OCL_SC_INPUT				1U
#define OCL_SC_WORKGROUP			4U
#define OCL_SC_CROSS_WORKGROUP			5U
#define OCL_SC_PRIVATE				6U
#define OCL_SC_FUNCTION				7U
#define OCL_SC_GENERIC				8U

/* SPIR-V decorations and function parameter attributes. */
#define OCL_DEC_BUILTIN				11U
#define OCL_DEC_RESTRICT			19U
#define OCL_DEC_VOLATILE			21U
#define OCL_DEC_CONSTANT			22U
#define OCL_DEC_FUNC_PARAM_ATTR			38U
#define OCL_DEC_FP_FAST_MATH_MODE		40U
#define OCL_DEC_LINKAGE_ATTRIBUTES		41U
#define OCL_DEC_NO_CONTRACTION			42U
#define OCL_DEC_ALIGNMENT			44U
#define OCL_DEC_MAX_BYTE_OFFSET			45U
#define OCL_DEC_NO_SIGNED_WRAP			4469U
#define OCL_DEC_NO_UNSIGNED_WRAP		4470U

#define OCL_FPA_ZEXT				0U
#define OCL_FPA_SEXT				1U
#define OCL_FPA_BYVAL				2U
#define OCL_FPA_SRET				3U
#define OCL_FPA_NOALIAS				4U
#define OCL_FPA_NOCAPTURE			5U
#define OCL_FPA_NOWRITE				6U
#define OCL_FPA_NOREADWRITE			7U

/* SPIR-V built-in enumerants for compute kernels. */
#define OCL_BUILTIN_NUM_WORKGROUPS		24U
#define OCL_BUILTIN_WORKGROUP_SIZE		25U
#define OCL_BUILTIN_WORKGROUP_ID		26U
#define OCL_BUILTIN_LOCAL_INVOCATION_ID		27U
#define OCL_BUILTIN_GLOBAL_INVOCATION_ID	28U
#define OCL_BUILTIN_LOCAL_INVOCATION_INDEX	29U
#define OCL_BUILTIN_GLOBAL_SIZE			31U
#define OCL_BUILTIN_GLOBAL_OFFSET		33U

/* SPIR-V memory access mask bits. */
#define OCL_MEMACCESS_VOLATILE			0x01U
#define OCL_MEMACCESS_ALIGNED			0x02U
#define OCL_MEMACCESS_NONTEMPORAL		0x04U

/* Khronos OpenCL.std extended instruction numbers. */
#define OCL_STD_FABS				23U
#define OCL_STD_FLOOR				25U
#define OCL_STD_FMA				26U
#define OCL_STD_FMAX				27U
#define OCL_STD_FMIN				28U
#define OCL_STD_MAD				42U
#define OCL_STD_RSQRT				56U
#define OCL_STD_SQRT				61U
#define OCL_STD_TRUNC				66U

/* Discriminator for parsed SPIR-V type records. */
enum ocl_type_kind {
	OCL_TYPE_NONE = 0,
	OCL_TYPE_VOID = 1,
	OCL_TYPE_BOOL = 2,
	OCL_TYPE_INT = 3,
	OCL_TYPE_FLOAT = 4,
	OCL_TYPE_VECTOR = 5,
	OCL_TYPE_POINTER = 6,
	OCL_TYPE_FUNCTION = 7
};

/* Discriminator for parsed SPIR-V constant records. */
enum ocl_const_kind {
	OCL_CONST_NONE = 0,
	OCL_CONST_BOOL = 1,
	OCL_CONST_SCALAR = 2,
	OCL_CONST_NULL = 3,
	OCL_CONST_COMPOSITE = 4,
	OCL_CONST_UNDEF = 5
};

/*
 * Parsed representation of one SPIR-V type definition indexed by its result ID.
 *
 * Lives for the duration of one ocl_front_lower() call inside struct ocl_module.
 */
struct ocl_type {
	enum ocl_type_kind kind;
	uint32_t width;
	uint32_t is_signed;
	uint32_t elem_type;
	uint32_t count;
	uint32_t storage_class;
	uint32_t param_offset;
};

/*
 * Parsed representation of one SPIR-V constant or undef indexed by its result ID.
 *
 * Stores up to four 32-bit or 64-bit component words directly in host bit layout.
 */
struct ocl_const {
	enum ocl_const_kind kind;
	uint32_t type_id;
	uint32_t count;
	uint32_t lo[OCL_SPV_MAX_VECTOR];
	uint32_t hi[OCL_SPV_MAX_VECTOR];
};

/*
 * Parsed representation of a module-scope OpVariable.
 *
 * Only Input storage class variables decorated with a known compute BuiltIn
 * are admitted.
 */
struct ocl_var {
	uint32_t valid;
	uint32_t type_id;
	uint32_t storage_class;
	uint32_t builtin;
};

/*
 * Aggregated decorations and debug name recorded for one SPIR-V ID.
 *
 * Populated during the module header and annotation scan before function
 * lowering starts.
 */
struct ocl_decor {
	uint32_t has_builtin;
	uint32_t builtin;
	uint32_t alignment;
	uint32_t is_const;
	uint32_t is_volatile;
	uint32_t is_restrict;
	uint32_t no_write;
	uint32_t no_contraction;
	char name[OCL_FRONT_NAME_MAX];
};

/*
 * One Kernel OpEntryPoint and its associated execution modes.
 */
struct ocl_entry {
	uint32_t func_id;
	char name[OCL_FRONT_NAME_MAX];
	uint32_t has_local_size;
	uint32_t required_local_size[3];
	uint32_t contraction_off;
};

/*
 * Byte-word span and parameter signature of one OpFunction in the module.
 *
 * body_word is zero for forward declarations without basic blocks.
 */
struct ocl_func_span {
	uint32_t func_id;
	uint32_t result_type;
	uint32_t func_type;
	uint32_t start_word;
	uint32_t body_word;
	uint32_t end_word;
	uint32_t param_count;
	uint32_t param_ids[OCL_FRONT_MAX_ARGS];
};

/*
 * Complete parsed metadata of an OpenCL SPIR-V module.
 *
 * Allocated by ocl_module_parse() and released by ocl_module_free().
 */
struct ocl_module {
	const uint32_t *words;
	size_t word_count;
	uint32_t bound;
	uint32_t address_bits;
	uint32_t opencl_std_id;
	struct ocl_type *types;
	struct ocl_const *consts;
	struct ocl_var *vars;
	struct ocl_decor *decors;
	uint32_t *fn_param_types;
	uint32_t fn_param_count;
	uint32_t fn_param_cap;
	struct ocl_entry *entries;
	uint32_t entry_count;
	uint32_t entry_cap;
	struct ocl_func_span *funcs;
	uint32_t func_count;
	uint32_t func_cap;
	uint32_t *func_by_id;
};

/*
 * Lowered SSA value corresponding to a SPIR-V result ID during function lowering.
 *
 * 32-bit values and 32-bit pointers use lo[]; 64-bit integers and 64-bit
 * pointers use both lo[] and hi[].  Vectors hold up to four components.
 */
struct ocl_val {
	uint32_t valid;
	uint32_t type_id;
	uint32_t count;
	uint32_t lo[OCL_SPV_MAX_VECTOR];
	uint32_t hi[OCL_SPV_MAX_VECTOR];
	uint32_t is_builtin_ptr;
	uint32_t builtin_kind;
	int32_t builtin_comp;
	uint32_t is_volatile;
	uint32_t is_const_u32;
	uint32_t const_u32;
	uint32_t is_const_bool;
	uint32_t const_bool;
};

/*
 * Dynamic scalar IR instruction builder owned by ocl_front_lower().
 *
 * Grows ir->instructions on demand; on success ownership of ir transfers to
 * the caller, who frees it with drv_gpu_shader_ir_free().
 */
struct ocl_builder {
	struct drv_gpu_shader_ir *ir;
	uint32_t inst_cap;
};

/* Module parsing helpers (front/ocl-module.c). */
void ocl_diag_set(struct ocl_front_diagnostic *diag, uint32_t opcode, uint32_t word_offset, const char *message);
int ocl_module_parse(const uint32_t *words, size_t word_count, uint32_t address_bits, struct ocl_module *mod, struct ocl_front_diagnostic *diag);
void ocl_module_free(struct ocl_module *mod);
int ocl_module_type_bytes(const struct ocl_module *mod, uint32_t type_id, uint32_t *out_bytes);
int ocl_module_type_elem_info(const struct ocl_module *mod, uint32_t type_id, enum ocl_type_kind *out_elem_kind, uint32_t *out_width, uint32_t *out_count);

/* Scalar IR emission helpers (front/ocl-lower.c). */
int ocl_emit_inst(struct ocl_builder *builder, enum drv_gpu_shader_ir_op op, uint32_t immediate, uint32_t location, uint32_t component, uint32_t no_contraction, const uint32_t *src, uint32_t src_count, int defines, uint32_t *out_dst);
int ocl_emit_iconst(struct ocl_builder *builder, uint32_t value, uint32_t *out_dst);
int ocl_emit_uop(struct ocl_builder *builder, enum drv_gpu_shader_ir_op op, uint32_t src0, uint32_t *out_dst);
int ocl_emit_binop(struct ocl_builder *builder, enum drv_gpu_shader_ir_op op, uint32_t src0, uint32_t src1, uint32_t *out_dst);
int ocl_emit_select(struct ocl_builder *builder, uint32_t cond, uint32_t true_val, uint32_t false_val, uint32_t *out_dst);

/* 64-bit integer and pointer lowering helpers (front/ocl-pointer.c). */
int ocl_ptr_add64(struct ocl_builder *builder, uint32_t a_lo, uint32_t a_hi, uint32_t b_lo, uint32_t b_hi, uint32_t *out_lo, uint32_t *out_hi);
int ocl_ptr_sub64(struct ocl_builder *builder, uint32_t a_lo, uint32_t a_hi, uint32_t b_lo, uint32_t b_hi, uint32_t *out_lo, uint32_t *out_hi);
int ocl_ptr_mul64(struct ocl_builder *builder, uint32_t a_lo, uint32_t a_hi, uint32_t b_lo, uint32_t b_hi, uint32_t *out_lo, uint32_t *out_hi);
int ocl_ptr_shl64_const(struct ocl_builder *builder, uint32_t a_lo, uint32_t a_hi, uint32_t shift, uint32_t *out_lo, uint32_t *out_hi);
int ocl_ptr_shl64(struct ocl_builder *builder, uint32_t a_lo, uint32_t a_hi, uint32_t shift_lo, uint32_t *out_lo, uint32_t *out_hi);
int ocl_ptr_shr64(struct ocl_builder *builder, uint32_t a_lo, uint32_t a_hi, uint32_t shift_lo, int arithmetic, uint32_t *out_lo, uint32_t *out_hi);
int ocl_ptr_cmp64(struct ocl_builder *builder, uint32_t spirv_op, uint32_t a_lo, uint32_t a_hi, uint32_t b_lo, uint32_t b_hi, uint32_t *out_bool);
int ocl_ptr_access_chain(struct ocl_builder *builder, const struct ocl_module *mod, const struct ocl_val *base, uint32_t result_type, const struct ocl_val *indices, uint32_t index_count, int has_element, struct ocl_val *out_ptr, uint32_t word_offset, struct ocl_front_diagnostic *diag);
int ocl_ptr_load_global(struct ocl_builder *builder, const struct ocl_module *mod, const struct ocl_val *ptr, uint32_t result_type, int is_volatile, int predicated, uint32_t pred_ir, struct ocl_val *out_val, uint32_t word_offset, struct ocl_front_diagnostic *diag);
int ocl_ptr_store_global(struct ocl_builder *builder, const struct ocl_module *mod, const struct ocl_val *ptr, const struct ocl_val *val, int predicated, uint32_t pred_ir, uint32_t word_offset, struct ocl_front_diagnostic *diag);

#endif /* OCL_FRONT_INTERNAL */

#endif /* LIBOPENCL_FRONT_OCL_FRONT_H */
